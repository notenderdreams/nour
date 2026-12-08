#pragma once

#include "types.h"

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
} BuildEvents;
