#pragma once

#include "proc.h"
#include "utils.h"
#include "win_utf.h"

#include <wchar.h>
#include <windows.h>

// The scheduler launches and reaps from a single thread. Retain process handles
// until consumed, since a process ID alone can be reused after a quick exit.
typedef struct WinChild {
	HANDLE			 handle;
	i32				 pid;
	struct WinChild *next;
} WinChild;

static WinChild *children;

static usize key_length(const wchar_t *pair)
{
	// Windows also supplies hidden "=C:=..." drive working directories.
	const wchar_t *eq = wcschr(pair + (pair[0] == '='), '=');
	return eq ? (usize)(eq - pair) : wcslen(pair);
}

static int compare_env(const void *a, const void *b)
{
	return _wcsicmp(*(const wchar_t *const *)a, *(const wchar_t *const *)b);
}

static void free_environment(void *base)
{
	FreeEnvironmentStringsW(base);
}

static wchar_t *child_environment(Arena *a, const ProcSpec *spec)
{
	if (!spec->env && !spec->unset)
		return NULL;
	wchar_t *base = GetEnvironmentStringsW();
	if (!base)
		return NULL;
	defer(free_environment, base);
	usize capacity = 0;
	for (const wchar_t *p = base; *p; p += wcslen(p) + 1)
		capacity++;
	for (const char *const *e = spec->env; e && *e; ++e)
		capacity++;

	const wchar_t **pairs = arena_alloc(a, capacity * sizeof(*pairs));
	usize count = 0;
	for (const wchar_t *p = base; *p; p += wcslen(p) + 1)
		pairs[count++] = p;

	for (i32 set = 0; set <= 1; ++set) {
		for (const char *const *it = set ? spec->env : spec->unset; it && *it; ++it) {
			const wchar_t *entry = win_wide(a, *it);
			if (!entry[0])
				return NULL;
			usize len = key_length(entry);
			for (usize i = 0; i < count; ++i) {
				if (key_length(pairs[i]) == len && !_wcsnicmp(pairs[i], entry, len)) {
					pairs[i] = pairs[--count];
					break;
				}
			}
			if (set && entry[len] == '=')
				pairs[count++] = entry;
		}
	}

	qsort(pairs, count, sizeof(*pairs), compare_env);
	usize size = 2;
	for (usize i = 0; i < count; ++i)
		size += wcslen(pairs[i]) + 1;
	wchar_t *block = arena_alloc(a, size * sizeof(*block));
	wchar_t *p = block;
	for (usize i = 0; i < count; ++i) {
		usize n = wcslen(pairs[i]) + 1;
		memcpy(p, pairs[i], n * sizeof(*p));
		p += n;
	}
	if (!count)
		*p++ = 0;
	*p = 0;
	return block;
}

static HANDLE redirect_file(Arena *a, const char *path)
{
	if (!path)
		return NULL;
	SECURITY_ATTRIBUTES sa = {.nLength = sizeof(sa), .bInheritHandle = TRUE};
	return CreateFileW(
		win_wide(a, path), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, NULL
	);
}

static void close_redirect(HANDLE handle)
{
	if (handle)
		CloseHandle(handle);
}

static Result spawn_error(const char *program)
{
	return Err("cannot start '%s' (Windows error %lu)", program, GetLastError());
}

Result proc_spawn(const ProcSpec *spec, i32 *out_pid)
{
	arena_scratch(a);
	const char *cmd = spec->command;
	if (!cmd) {
		strbuf_open(&a);
		for (const char *const *arg = spec->argv; *arg; ++arg) {
			if (arg != spec->argv)
				strbuf_putc(&a, ' ');
			strbuf_append(&a, sh_quote(&a, *arg));
		}
		cmd = strbuf_finish(&a);
	}

	wchar_t *line = win_wide(&a, cmd);
	wchar_t *cwd = spec->cwd ? win_wide(&a, spec->cwd) : NULL;
	wchar_t *env = child_environment(&a, spec);
	if (!line[0] || (spec->cwd && !cwd[0]) || ((spec->env || spec->unset) && !env))
		return spawn_error(cmd);

	HANDLE output = redirect_file(&a, spec->out_path);
	if (output == INVALID_HANDLE_VALUE)
		return spawn_error(cmd);
	defer(close_redirect, output);
	HANDLE error = redirect_file(&a, spec->err_path);
	if (error == INVALID_HANDLE_VALUE)
		return spawn_error(cmd);
	defer(close_redirect, error);
	STARTUPINFOW si = {.cb = sizeof(si), .dwFlags = STARTF_USESTDHANDLES};
	si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
	si.hStdOutput = output ? output : GetStdHandle(STD_OUTPUT_HANDLE);
	si.hStdError = error ? error : output ? output : GetStdHandle(STD_ERROR_HANDLE);
	PROCESS_INFORMATION pi;
	WinChild *child = malloc(sizeof(*child));
	if (!child)
		return Err("out of memory starting '%s'", cmd);
	if (!CreateProcessW(
			NULL, line, NULL, NULL, TRUE, CREATE_UNICODE_ENVIRONMENT, env, cwd, &si, &pi
		)) {
		Result r = spawn_error(cmd);
		free(child);
		return r;
	}
	CloseHandle(pi.hThread);
	*child	 = (WinChild){.handle = pi.hProcess, .pid = (i32)pi.dwProcessId, .next = children};
	children = child;
	*out_pid = child->pid;
	return Ok(NULL);
}

static Result wait_child(i32 pid, bool block, i32 *out_pid, ProcExit *out)
{
	*out_pid = 0;
	// Scanning avoids WaitForMultipleObjects' 64-handle limit for parallel builds.
	do {
		bool found = false;
		for (WinChild **link = &children; *link; link = &(*link)->next) {
			WinChild *child = *link;
			if (pid != -1 && child->pid != pid)
				continue;
			found = true;
			DWORD wait = WaitForSingleObject(child->handle, block && pid != -1 ? INFINITE : 0);
			if (wait == WAIT_TIMEOUT)
				continue;
			DWORD code;
			if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(child->handle, &code))
				return Err(
					"waiting for a child process failed (Windows error %lu)", GetLastError()
				);
			*out_pid = child->pid;
			// NTSTATUS exceptions such as access violations identify abnormal exits.
			*out  = (ProcExit){.code	 = (i32)code,
							   .signaled = (code & 0xc0000000u) == 0xc0000000u,
							   .signal	 = (i32)code};
			*link = child->next;
			CloseHandle(child->handle);
			free(child);
			return Ok(NULL);
		}
		if (!found)
			return Err(ERR_PROC_WAIT, "no matching child");
		if (block)
			Sleep(1);
	} while (block);
	return Ok(NULL);
}

Result proc_wait(i32 pid, i32 *out_pid, ProcExit *out)
{
	return wait_child(pid, true, out_pid, out);
}

Result proc_poll(i32 *out_pid, ProcExit *out)
{
	return wait_child(-1, false, out_pid, out);
}

Result proc_check(i32 pid, i32 *out_pid, ProcExit *out)
{
	return wait_child(pid, false, out_pid, out);
}

void proc_sleep_ms(u32 ms)
{
	Sleep(ms);
}

u32 proc_cpu_count(void)
{
	SYSTEM_INFO info;
	GetSystemInfo(&info);
	return info.dwNumberOfProcessors ? info.dwNumberOfProcessors : 1;
}
