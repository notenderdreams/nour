#include "loader.h"
#include "nour.h"
#include "arena.h"
#include "fs.h"
#include "imports.h"
#include "parser.h"
#include "toolchain.h"
#include "utils.h"

#ifdef _WIN32
#include "cache.h"
#include "hash.h"
#include "proc.h"
#include "win_utf.h"
#else
#include <dlfcn.h>
#endif
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
static Result open_snapshot(const char *path, void **out_handle, Project **out_project);

static void remove_intermediate(const char *path)
{
	Result removed = fs_remove_file(path);
	result_free(&removed);
}

// Serialize the cache key and binary as a pair. The loaded module is independent.
static void unlock_manifest(void *lock)
{
	CloseHandle(lock);
}

static Result lock_manifest(Arena *a, const char *path, HANDLE *out)
{
	const wchar_t *name = win_wide(a, rnstr_sprintf(a, "%s.lock", path));
	for (usize retry = 0; retry < 600; ++retry) {
		*out =
			CreateFileW(name, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
		if (*out != INVALID_HANDLE_VALUE) {
			return Ok(NULL);
		}
		if (GetLastError() != ERROR_SHARING_VIOLATION && GetLastError() != ERROR_ACCESS_DENIED) {
			break;
		}
		Sleep(25);
	}
	return Err("cannot lock manifest '%s' (Windows error %lu)", path, GetLastError());
}
#endif

static void *g_loader_handle = NULL;
static Arena g_loader_arena; // what loading added to the manifest, while g_loader_handle is set

typedef Project *(*NourGetProjectFn)(void);

static Result
finish_open(void *handle, NourGetProjectFn get_project, void **out_handle, Project **out_project)
{
	Project *project = get_project();
	if (!project) {
		loader_close(handle);
		return Err(ERR_NULL_PROJECT);
	}
	*out_handle	 = handle;
	*out_project = project;
	return Ok(NULL);
}

// What the compiler says goes to `log`, or to our stderr when it is NULL.
static Result compile_to(const char *cc, const char *src, const char *dest, const char *log)
{
	arena_scratch(a, 512);
#ifdef __APPLE__
	/* macOS ships a `cc` that fails until the Command Line Tools are installed. Its
	 * words are held back until we know whether that is why, so the message about
	 * the tools can replace them instead of following them. */
	const char *held = log ? NULL : rnstr_sprintf(&a, "%s.log", dest);
	const char *sink = log ? log : held;
#else
	const char *sink = log;
#endif

#ifdef _WIN32
	i32 ret = 0;
	if (toolchain_is_msvc(cc)) {
		const char *obj = rnstr_sprintf(&a, "%s.obj", dest);
		defer(remove_intermediate, obj);
		// LINK can write an export file even when it suppresses the import library.
		const char *lib = rnstr_sprintf(&a, "%s.lib", dest);
		defer(remove_intermediate, lib);
		const char *exp = rnstr_sprintf(&a, "%s.exp", dest);
		defer(remove_intermediate, exp);
		const char *cmd = rnstr_sprintf(
			&a, "%s /nologo /LD /std:c17 /utf-8 /TC %s /Fo%s /link /NOIMPLIB /IMPLIB:%s /OUT:%s",
			cc, sh_quote(&a, src), sh_quote(&a, obj), sh_quote(&a, lib), sh_quote(&a, dest)
		);
		Try(proc_run(cmd, sink, &ret));
	} else {
		const char *cmd = rnstr_sprintf(
			&a, "%s -shared -x c %s -o %s", cc, sh_quote(&a, src), sh_quote(&a, dest)
		);
		Try(proc_run(cmd, sink, &ret));
	}
#else
	// Not sh_quote'd: NOUR_CC may carry arguments, such as `zig cc`. It is the user's own
	// environment, so there is nothing to defend against.
	const char *cmd =
		rnstr_sprintf(&a, "%s -shared -fPIC %s -o %s", cc, sh_quote(&a, src), sh_quote(&a, dest));

	if (sink) {
		cmd = rnstr_sprintf(&a, "%s 2>%s", cmd, sh_quote(&a, sink));
	}

	i32 ret = system(cmd);
#endif
#ifdef __APPLE__
	if (held) {
		char *said = NULL;
		Result read = fs_read_file(&a, held, &said);
		result_free(&read);
		Result removed = fs_remove_file(held);
		result_free(&removed);
		held = ret && said ? said : NULL;
	}
#endif
	if (ret) {
#ifdef _WIN32
		if (!log) {
			fprintf(
				stderr,
				"Manifest compiler %s failed. Check your MinGW installation or open an x64 Developer Prompt with the Windows SDK.\n",
				cc
			);
		}
#endif
#ifdef __APPLE__
		if (system("xcode-select -p >/dev/null 2>&1") != 0) {
			if (log) {
				Result cleared = fs_write_file(log, "");
				result_free(&cleared);
			}
			return Err(ERR_HOST_CC_BROKEN, host_cc_hint(&a));
		}
		if (held) {
			fputs(held, stderr);
		}
#endif
		return Err(ERR_COMPILE_FAIL, src);
	}
	return Ok(NULL);
}

Result compile_manifest(const char *src, const char *dest)
{
	arena_scratch(a, 512);
	const char *cc = NULL;
	Try(host_cc(&a, &cc));
	return compile_to(cc, src, dest, NULL);
}

static Result build_manifest(
	Arena *a, const char *source, const char *c_path, const char *so_path, const char *log,
	void **out_handle, Project **out_project
) {
	/* First, so a machine without a compiler stops every command here, even one
	 * whose manifest is already compiled: the build after it needs one too. */
	const char *cc = NULL;
	Try(host_cc(a, &cc));

	char *generated = NULL;
	Try(preprocess_file(source, &generated));
	defer(free, generated);

#ifdef _WIN32
	const char *compiler_id;
	Try(cache_compiler_id(a, cc, &compiler_id));
	// The embedded manifest header is part of generated, including its ABI.
	Hasher hash;
	hasher_init(&hash);
	hasher_feed_str(&hash, "compiler", compiler_id);
	hasher_feed_str(&hash, "manifest", generated);
	const char *key = hasher_hex(a, &hash);
	const char *stamp = rnstr_sprintf(a, "%s.key", so_path);
	HANDLE lock;
	Try(lock_manifest(a, so_path, &lock));
	defer(unlock_manifest, lock);
	char *last = NULL;
	Result read = fs_read_file(a, stamp, &last);
	result_free(&read);
	if (last && strcmp(key, last) == 0 && fs_file_exists(so_path)) {
		return out_handle ? open_snapshot(so_path, out_handle, out_project) : Ok(NULL);
	}

	// Compile from a private snapshot, since another invocation can edit the manifest.
	const char *src = fs_temp_path(a, c_path);
	const char *dll = fs_temp_path(a, so_path);
	Try(fs_write_file(src, generated));
	defer(remove_intermediate, src);
	defer(remove_intermediate, dll);
	Try(compile_to(cc, src, dll, log));
	// A failed publication must never mark different bytes as a cache hit.
	Try(fs_remove_file(stamp));
	Try(fs_rename(dll, so_path));
	Try(fs_write_file_atomic(a, c_path, generated));
	Try(fs_write_file_atomic(a, stamp, key));
	return out_handle ? open_snapshot(so_path, out_handle, out_project) : Ok(NULL);
#else
	char *existing = NULL;
	Result read = fs_read_file(a, c_path, &existing);
	result_free(&read); // a missing file is simply written
	bool changed = !read.ok || strcmp(existing, generated) != 0;
	if (changed) {
		Try(fs_write_file_atomic(a, c_path, generated));
	}
	if (changed || !fs_is_up_to_date(so_path, c_path)) {
		Try(compile_to(cc, c_path, so_path, log));
	}
	return out_handle ? loader_open(so_path, out_handle, out_project) : Ok(NULL);
#endif
}

Result
loader_build(Arena *a, const char *source, const char *c_path, const char *so_path, const char *log)
{
	return build_manifest(a, source, c_path, so_path, log, NULL, NULL);
}

Result loader_build_open(
	Arena *a, const char *source, const char *c_path, const char *so_path, const char *log,
	void **out_handle, Project **out_project
) {
	return build_manifest(a, source, c_path, so_path, log, out_handle, out_project);
}

#ifdef _WIN32
static Result open_snapshot(const char *path, void **out_handle, Project **out_project)
{
	// A mapped DLL cannot be replaced. Only map a private copy, including for imports.
	arena_scratch(a, 1024);
	const char *copy = rnstr_sprintf(
		&a, "%s.%llu.dll", fs_temp_path(&a, path), (unsigned long long)GetTickCount64()
	);
	wchar_t *wide = win_wide(&a, copy);
	if (!CopyFileW(win_wide(&a, path), wide, TRUE)) {
		return Err("cannot copy manifest '%s' (Windows error %lu)", path, GetLastError());
	}
	HMODULE handle = LoadLibraryW(wide);
	if (!handle) {
		DWORD code = GetLastError();
		DeleteFileW(wide);
		return Err("cannot load manifest '%s' (Windows error %lu)", path, code);
	}
	NourGetProjectFn get_project =
		(NourGetProjectFn)(void *)GetProcAddress(handle, "nour_get_project");
	if (!get_project) {
		loader_close(handle);
		return Err(ERR_DLSYM, "missing nour_get_project");
	}
	return finish_open(handle, get_project, out_handle, out_project);
}
#endif

Result loader_open(const char *path, void **out_handle, Project **out_project)
{
#ifdef _WIN32
	arena_scratch(a, 512);
	HANDLE lock;
	Try(lock_manifest(&a, path, &lock));
	defer(unlock_manifest, lock);
	return open_snapshot(path, out_handle, out_project);
#else
	// Local: manifests declare the same names, and none may see another's.
	void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	if (!handle) {
		return Err(ERR_DLOPEN, dlerror());
	}

	NourGetProjectFn get_project = (NourGetProjectFn)dlsym(handle, "nour_get_project");
	if (!get_project) {
		Result r = Err(ERR_DLSYM, dlerror());
		dlclose(handle);
		return r;
	}

	return finish_open(handle, get_project, out_handle, out_project);
#endif
}

void loader_close(void *handle)
{
	if (handle) {
#ifdef _WIN32
		wchar_t path[32768];
		DWORD	length = GetModuleFileNameW(handle, path, 32768);
		if (FreeLibrary(handle) && length && length < 32768) {
			DeleteFileW(path);
		}
#else
		dlclose(handle);
#endif
	}
}

static void attach_manifest(Project *proj)
{
	g_loader_arena = arena_new(0);
	imports_list_targets(&g_loader_arena, proj);
}

Result load_manifest(const char *path)
{
	unload_manifest();
	Project *project = NULL;
	Try(loader_open(path, &g_loader_handle, &project));
	attach_manifest(project);
	return Ok(project);
}

// The Test a project gets when it declares none and `tests/` holds C files.
static void add_default_test(Project *proj, const char *project_dir)
{
	if (proj->tests && proj->tests[0]) {
		return;
	}
	Arena *a = &g_loader_arena;
	const char **found = NULL;
	usize count = 0;
	const char	*pattern = rnstr_path(a, fs_glob_escape(a, project_dir), "tests", "*.c", NULL);
	Result r = fs_glob(a, pattern, &found, &count);
	result_free(&r); // no tests/ folder: no default Test
	if (!r.ok || !count) {
		return;
	}
	const char **sources = arena_alloc(a, 2 * sizeof(*sources));
	sources[0] = "tests/*.c";
	sources[1] = NULL;
	Test *test = arena_alloc(a, sizeof(*test));
	*test				 = (Test){
					   .kind	= T_TEST,
					   .name	= "tests",
					   .sources = sources,
					   .deps	= proj->targets, // an Executable gives its sources, without its main
	   };
	void **tests = arena_alloc(a, 2 * sizeof(*tests));
	tests[0] = test;
	tests[1] = NULL;
	proj->tests = tests;
}

Result load_project(
	Arena *a, const char *source, const char *c_path, const char *so_path, const char *project_dir
) {
	unload_manifest();
	Project *proj = NULL;
	Try(loader_build_open(a, source, c_path, so_path, NULL, &g_loader_handle, &proj));
	attach_manifest(proj);
	add_default_test(proj, project_dir);
	return Ok(proj);
}

void unload_manifest(void)
{
	imports_release(); // they hang off the manifest being unloaded
	if (g_loader_handle) {
		arena_destroy(&g_loader_arena);
	}
	loader_close(g_loader_handle);
	g_loader_handle = NULL;
}
