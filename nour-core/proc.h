#pragma once

#include "types.h"

// A child to start without a shell: no quoting, and its exit is seen directly.
typedef struct {
	const char *const *argv; // argv[0] is the program path; NULL-terminated
	const char		  *cwd; // NULL keeps ours
	const char *const *env; // "KEY=VALUE" pairs set in the child; NULL-terminated, or NULL
	const char *const *unset; // variables removed in the child; NULL-terminated, or NULL
	const char		  *out_path; // stdout, and stderr too unless err_path is set
	const char		  *err_path; // stderr, when it is wanted apart
	const char		  *report_path; // opened as fd PROC_REPORT_FD when set
} ProcSpec;

#define PROC_REPORT_FD 3

typedef struct {
	bool signaled;
	i32	 code; // exit code, when not signaled
	i32	 signal; // the signal that ended it, when signaled
} ProcExit;

Result proc_spawn(const ProcSpec *spec, i32 *out_pid);
// Waits for `pid`, or for any child when pid is -1. *out_pid says which ended.
Result proc_wait(i32 pid, i32 *out_pid, ProcExit *out);
// As proc_wait for any child, without blocking: *out_pid is 0 when none has ended.
Result proc_poll(i32 *out_pid, ProcExit *out);
// As proc_wait for `pid`, without blocking: *out_pid is 0 while it runs.
Result proc_check(i32 pid, i32 *out_pid, ProcExit *out);
void   proc_sleep_ms(u32 ms);
u32	   proc_cpu_count(void);
