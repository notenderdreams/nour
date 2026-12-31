#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1 // _SC_NPROCESSORS_ONLN, hidden by _POSIX_C_SOURCE
#else
#define _DEFAULT_SOURCE 1
#endif

#include "proc.h"

#ifdef _WIN32
#include "proc_win.h"
#else
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// Only async-signal-safe calls between fork and exec; any failure exits 127.
static void exec_child(const ProcSpec *spec)
{
	if (spec->cwd && chdir(spec->cwd) != 0) {
		_exit(127);
	}
	for (const char *const *u = spec->unset; u && *u; ++u) {
		unsetenv(*u);
	}
	for (const char *const *e = spec->env; e && *e; ++e) {
		const char *eq = strchr(*e, '=');
		if (eq) {
			char key[256];
			usize n = (usize)(eq - *e);
			if (n >= sizeof(key)) {
				_exit(127);
			}
			memcpy(key, *e, n);
			key[n] = '\0';
			setenv(key, eq + 1, 1);
		}
	}
	if (spec->out_path) {
		i32 fd = open(spec->out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) {
			_exit(127);
		}
		close(fd);
	}
	if (spec->err_path) {
		i32 fd = open(spec->err_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd < 0 || dup2(fd, STDERR_FILENO) < 0) {
			_exit(127);
		}
		close(fd);
	}
	if (spec->report_path) {
		i32 fd = open(spec->report_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd < 0 || dup2(fd, PROC_REPORT_FD) < 0) {
			_exit(127);
		}
		if (fd != PROC_REPORT_FD) {
			close(fd);
		}
	}
	if (spec->command) {
		execl("/bin/sh", "sh", "-c", spec->command, (char *)NULL);
	} else {
		execv(spec->argv[0], (char *const *)spec->argv);
	}
	_exit(127);
}

Result proc_spawn(const ProcSpec *spec, i32 *out_pid)
{
	pid_t pid = fork();
	if (pid < 0) {
		return Err(ERR_PROC_SPAWN, spec->command ? spec->command : spec->argv[0], strerror(errno));
	}
	if (pid == 0) {
		exec_child(spec);
	}
	*out_pid = (i32)pid;
	return Ok(NULL);
}

static Result wait_child(i32 pid, int options, i32 *out_pid, ProcExit *out)
{
	int status = 0;
	pid_t done;
	do {
		done = waitpid((pid_t)pid, &status, options);
	} while (done < 0 && errno == EINTR);
	if (done < 0) {
		return Err(ERR_PROC_WAIT, strerror(errno));
	}

	*out_pid = (i32)done;
	*out	 = (ProcExit){
			.signaled = WIFSIGNALED(status),
			.code	  = WIFEXITED(status) ? WEXITSTATUS(status) : 0,
			.signal	  = WIFSIGNALED(status) ? WTERMSIG(status) : 0,
	};
	return Ok(NULL);
}

Result proc_wait(i32 pid, i32 *out_pid, ProcExit *out)
{
	return wait_child(pid, 0, out_pid, out);
}

Result proc_poll(i32 *out_pid, ProcExit *out)
{
	return wait_child(-1, WNOHANG, out_pid, out);
}

Result proc_check(i32 pid, i32 *out_pid, ProcExit *out)
{
	return wait_child(pid, WNOHANG, out_pid, out);
}

void proc_sleep_ms(u32 ms)
{
	struct timespec left = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000};
	while (nanosleep(&left, &left) != 0 && errno == EINTR) {
	}
}

u32 proc_cpu_count(void)
{
	long n = sysconf(_SC_NPROCESSORS_ONLN);
	return n > 0 ? (u32)n : 1;
}

#endif

Result proc_run(const char *command, const char *log_path, i32 *status)
{
	ProcSpec spec = {.command = command, .out_path = log_path};
	i32 pid;
	ProcExit exit;
	Try(proc_spawn(&spec, &pid));
	Try(proc_wait(pid, &pid, &exit));
#ifdef _WIN32
	*status = exit.code;
#else
	*status = exit.signaled ? 128 + exit.signal : exit.code;
#endif
	return Ok(NULL);
}
