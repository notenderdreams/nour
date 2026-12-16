#pragma once

#include "types.h"

#include <stddef.h>

typedef struct {
	const char *target;
	const char *path; // relative to the project
	f64			started; // from time_ms()
} ActiveCompile;

typedef enum {
	ACTION_RAN,
	ACTION_SKIPPED,
	ACTION_FAILED,
} ActionOutcome;

typedef struct {
	const char	 *name; // "script" for one written inline in a hook
	bool		  after; // an after hook, run once its target linked
	ActionOutcome outcome;
	const char	 *reason; // why it was skipped
	const char	 *output; // what it printed, when it failed and its output was captured
	f64			  ms;
} ActionEnd;

// A repository on its way. Its strings last only for the call.
typedef struct {
	const char *name; // as nour.lock names it
	const char *rev; // "" while it is still being looked up
	const char *url;
	const char *phase; // "connecting", "downloading", ...
	i32			percent; // -1 until git says
	char		size[24]; // received so far, as git prints it, such as "1.20 MiB"; ""
	char		rate[24]; // such as "600.00 KiB/s"; ""
	f64			ms; // since it started
	f64			quiet_ms; // since git last said anything
} FetchStatus;

typedef struct {
	const char *name;
	const char *rev;
	bool		ok;
	u64			bytes; // of what was fetched
	f64			ms;
} FetchEnd;

// One step of a CMake build on its way. Its strings last only for the call.
typedef struct {
	const char *name; // the Library
	const char *step; // "configure", "build" or "install"
	i32			percent; // CMake's own count while it builds; -1 when it has not said
	char		file[64]; // what it is building, such as "inflate.c"; ""
	bool		done; // the step ended: `ms` is its whole time
	f64			ms; // since the step began
} RecipeStatus;

/* What a build tells its caller as it goes. Core draws nothing itself; the one
 * default is that compiler output goes to stderr when nobody takes it. Every
 * member may be NULL. */
typedef struct {
	void (*target_begin)(void);
	/* Called repeatedly while compiles run. `done` and `total` count the sources
	 * of every target compiling together, stored ones included. May reorder `active`. */
	void (*compiling)(usize done, usize total, ActiveCompile *active, usize count);
	void (*compiler_output)(const char *text);
	void (*compiles_end)(void);
	// `outcome` is what was done to the artifact, or NULL when the stored one was kept.
	void (*target_end)(const char *target, usize compiled, usize reused, const char *outcome);
	void (*action_begin)(const char *name, bool after);
	void (*action_end)(const ActionEnd *end);
	// A repository that will be fetched, so it can be shown waiting.
	void (*fetch_queued)(const char *name, const char *rev);
	void (*fetch_begin)(const char *name, const char *rev);
	/* Called repeatedly while git runs. Taking it asks for git's progress, and
	 * keeps git from prompting under what the caller draws. */
	void (*fetching)(const FetchStatus *status);
	void (*fetch_end)(const FetchEnd *end);
	// No more fetches for now: something else may print.
	void (*fetches_end)(void);
	// A Library's CMake build starts, then reports each step; recipe_step is repeated while one runs.
	void (*recipe_begin)(const char *name, const char *tool); // "cmake" or "vcpkg"
	void (*recipe_step)(const RecipeStatus *status);
	void (*recipe_end)(const char *name, bool ok, f64 ms);
} BuildEvents;

// Run at scope exit by what fetches, so an error is never printed under a view of fetches.
static inline void events_end_fetches(const BuildEvents *events)
{
	if (events && events->fetches_end) {
		events->fetches_end();
	}
}

typedef enum {
	CASE_PASSED,
	CASE_FAILED,
	CASE_SKIPPED,
	CASE_CRASHED, // the binary died while this case ran
	CASE_NOT_RUN, // the binary died, or stopped, before reaching it
} CaseStatus;

/* What a test run tells its caller as it goes, from each binary's report as
 * the lines arrive. Every member may be NULL. A case that was running when its
 * binary died gets a case_done with CASE_CRASHED when the binary is reaped;
 * cases it never reached get nothing. file_done comes after all of a file's
 * other events. `id` is suite.name. `tick` lets a view redraw its clock. `total` comes once, before the first
 * binary starts, with the number of cases that will be run. */
typedef struct {
	void (*total)(usize cases);
	void (*tick)(void); // about every 50 ms while binaries run, events or not
	void (*case_start)(const char *id);
	void (*case_done)(const char *id, CaseStatus status, f64 ms);
	void (*case_failure)(const char *id, const char *where, const char *message);
	void (*file_done)(const char *path);
} TestEvents;
