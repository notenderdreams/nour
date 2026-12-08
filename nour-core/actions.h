#pragma once

#include "arena.h"
#include "events.h"
#include "nour.h"
#include "types.h"

// Where an action runs, and what its placeholders stand for.
typedef struct {
	const Project *proj; // whose Executables {exe:name} builds
	const char	  *project_dir; // absolute
	const char	  *profile; // never empty
	const char	  *out_dir; // the profile's output directory, absolute
	const char	  *target; // whose hook it is; NULL outside a target's hooks
	const char	  *out; // the target's artifact, absolute; NULL when there is none
	bool		   after; // an after hook
} ActionScope;

typedef struct {
	const BuildEvents *events; // NULL for nobody
	bool			   any_profile; // run despite `only:`, as `nour <name>` does
	bool			   live; // output straight to ours, not captured and shown on failure
	bool			   force; // run despite an up-to-date stamp, as `nour <name>` does
} ActionOptions;

/* The actions a build runs, each with its scope, in order, after its `after:`
 * chain: a hook once per target and side, an action waited for once. */
typedef struct {
	const Action **actions;
	ActionScope	  *scopes;
	usize		   count;
	usize		   cap;
	usize		   ran; // how many of them action_queue_run has run
} ActionQueue;

// "script" for an action written inline in a hook.
const char *action_label(const Action *action);
// An action with `needs:` or `makes:`, skipped while its stamp is current.
bool action_is_tracked(const Action *action);
/* Every `makes:` path of the declared actions and the targets' hooks, once
 * each, relative to the project; NULL-terminated. */
Result actions_outputs(Arena *a, const Project *proj, const char ***out_paths);
/* Fails for hooks that could never run: `.after` on a Library Nour builds
 * nothing for, header-only or prebuilt. */
Result actions_check(const Project *proj);
// The declared action named `name`, or NULL.
const Action *actions_find(const Project *proj, const char *name);

Result action_run(const Action *action, const ActionScope *scope, const ActionOptions *opts);

/* Runs `action` and its `after:` chain as `nour <name>` does: with their output
 * shown as it comes and whatever their `only:` says. */
Result action_run_named(
	const Project *proj, const char *project_dir, const Action *action, const char *profile
);

/* Queues `action` to run in `scope`, after the actions its `after:` chain names,
 * which run with no target, unless the queue holds it in that scope already.
 * The scope's strings must outlive the queue. */
Result action_queue_push(Arena *a, ActionQueue *q, const Action *action, const ActionScope *scope);
// Runs what was queued since it last ran, stopping at the first failure.
Result action_queue_run(ActionQueue *q, const ActionOptions *opts);
