#define _DEFAULT_SOURCE 1 // realpath on glibc, hidden by _POSIX_C_SOURCE
#include "actions.h"
#include "fs.h"
#include "hash.h"
#include "proc.h"
#include "utils.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

const char *action_label(const Action *action)
{
	return action->name ? action->name : "script";
}

const Action *actions_find(const Project *proj, const char *name)
{
	for (Action **it = proj->actions; it && *it; ++it) {
		if ((*it)->name && strcmp((*it)->name, name) == 0) {
			return *it;
		}
	}
	return NULL;
}

static bool runs_in_profile(const Action *action, const char *profile)
{
	if (!action->only) {
		return true;
	}
	for (const char **p = action->only; *p; ++p) {
		if (strcmp(*p, profile) == 0) {
			return true;
		}
	}
	return false;
}

/* ─── Placeholders ─── */

typedef struct {
	const char *name;
	const char *value; // NULL where it is not available
} Placeholder;

static usize placeholders(const ActionScope *scope, Placeholder out[5])
{
	out[0] = (Placeholder){"out", scope->out};
	out[1] = (Placeholder){"out_dir", scope->target ? scope->out_dir : NULL};
	out[2] = (Placeholder){"target", scope->target};
	out[3] = (Placeholder){"profile", scope->profile};
	out[4] = (Placeholder){"project", scope->project_dir};
	return 5;
}

/* The body with each known `{name}` replaced by its value, quoted for sh when
 * `quote`. Anything else in braces is the body's own, and so is `${name}`: a
 * shell variable. */
static Result substitute(Arena *a, const Action *action, const ActionScope *scope, bool quote)
{
	Placeholder known[5];
	usize num_known = placeholders(scope, known);

	strbuf_open(a);
	for (const char *p = action->run ? action->run : ""; *p;) {
		const char *close = NULL;
		if (*p == '{' && !(p > action->run && p[-1] == '$')) {
			const char *q = p + 1;
			while (*q == '_' || islower((unsigned char)*q)) {
				q++;
			}
			close = (*q == '}' && q > p + 1) ? q : NULL;
		}
		const Placeholder *match = NULL;
		for (usize i = 0; close && i < num_known && !match; ++i) {
			usize len = strlen(known[i].name);
			if ((usize)(close - p - 1) == len && strncmp(p + 1, known[i].name, len) == 0) {
				match = &known[i];
			}
		}
		if (!match) {
			strbuf_putc(a, *p++);
			continue;
		}
		if (!match->value) {
			strbuf_finish(a);
			return Err(ERR_PLACEHOLDER_UNAVAILABLE, action_label(action), match->name);
		}
		strbuf_append(a, quote ? sh_quote(a, match->value) : match->value);
		p = close + 1;
	}
	return Ok((void *)strbuf_finish(a));
}

// The placeholders again, as NOUR_* variables; NULL-terminated.
static const char **placeholder_env(Arena *a, const ActionScope *scope)
{
	const char **env = arena_alloc(a, 6 * sizeof(*env));
	usize n = 0;
	env[n++] = rnstr_sprintf(a, "NOUR_PROJECT_DIR=%s", scope->project_dir);
	env[n++] = rnstr_sprintf(a, "NOUR_PROFILE=%s", scope->profile);
	if (scope->target) {
		env[n++] = rnstr_sprintf(a, "NOUR_TARGET=%s", scope->target);
		env[n++] = rnstr_sprintf(a, "NOUR_OUT_DIR=%s", scope->out_dir);
	}
	if (scope->out) {
		env[n++] = rnstr_sprintf(a, "NOUR_OUT=%s", scope->out);
	}
	env[n] = NULL;
	return env;
}

/* ─── Running ─── */

static void action_begin(const ActionOptions *opts, const char *label, bool after)
{
	if (opts->events && opts->events->action_begin) {
		opts->events->action_begin(label, after);
	}
}

static void action_end(const ActionOptions *opts, const ActionEnd *end)
{
	if (opts->events && opts->events->action_end) {
		opts->events->action_end(end);
	} else if (end->output && end->output[0]) {
		fputs(end->output, stderr);
		fflush(stderr);
	}
}

Result action_run(const Action *action, const ActionScope *scope, const ActionOptions *opts)
{
	if (!opts->any_profile && !runs_in_profile(action, scope->profile)) {
		return Ok(NULL);
	}

	arena_scratch(a, 4096);
	const char *label = action_label(action);
	const char *body = Unwrap(substitute(&a, action, scope, true));

	// Named by content, so a build and `nour <name>` running at once share a file only if equal.
	const char *dir = rnstr_path(&a, scope->project_dir, ".nour", "actions", NULL);
	Try(fs_create_dir(dir));
	Hasher h;
	hasher_init(&h);
	hasher_feed_str(&h, "body", body);
	const char *stem = rnstr_sprintf(&a, "%s-%s", label, hasher_hex(&a, &h));
	const char *script = rnstr_path(&a, dir, rnstr_sprintf(&a, "%s.sh", stem), NULL);
	const char *log = rnstr_path(&a, dir, rnstr_sprintf(&a, "%s.log", stem), NULL);
	Try(fs_write_file_atomic(&a, script, body));

	const char *cwd = scope->project_dir;
	const char *argv[] = {"/bin/sh", "-eu", script, NULL};
	ProcSpec	spec = {
			 .argv	   = argv,
			 .cwd	   = cwd,
			 .env	   = placeholder_env(&a, scope),
			 .out_path = opts->live ? NULL : log,
	 };

	action_begin(opts, label, scope->after);
	f64 start = time_ms();
	i32 pid = 0;
	Try(proc_spawn(&spec, &pid));
	ProcExit exit;
	Try(proc_wait(pid, &pid, &exit));
	ActionEnd end = {
		.name	 = label,
		.after	 = scope->after,
		.outcome = ACTION_RAN,
		.ms		 = time_ms() - start,
	};

	if (exit.signaled || exit.code != 0) {
		char *output = NULL;
		if (!opts->live) {
			Result read = fs_read_file(&a, log, &output);
			result_free(&read); // nothing to show
		}
		end.outcome = ACTION_FAILED;
		end.output = output;
		action_end(opts, &end);
		return Err(ERR_ACTION_FAILED, label, cwd, exit.signaled ? 128 + exit.signal : exit.code);
	}
	action_end(opts, &end);
	return Ok(NULL);
}

Result actions_run_hook(Action **hook, const ActionScope *scope, const ActionOptions *opts)
{
	for (; hook && *hook; ++hook) {
		Try(action_run(*hook, scope, opts));
	}
	return Ok(NULL);
}

Result action_run_named(
	const Project *proj, const char *project_dir, const Action *action, const char *profile
) {
	if (profile && profile[0] && !is_valid_profile(profile)) {
		return Err(ERR_INVALID_PROFILE, profile);
	}
	char abs_dir[PATH_MAX];
	if (!realpath(project_dir, abs_dir)) {
		return Err(ERR_FILE_NOT_FOUND, project_dir);
	}

	arena_scratch(a, 1024);
	char out_dir[PATH_MAX];
	project_out_dir(out_dir, sizeof(out_dir), proj, profile_name(profile));
	ActionScope scope = {
		.project_dir = abs_dir,
		.profile	 = profile_name(profile),
		.out_dir	 = rnstr_path(&a, abs_dir, out_dir, NULL),
	};
	ActionOptions opts = {.any_profile = true, .live = true};
	return action_run(action, &scope, &opts);
}

/* ─── Queue ─── */

Result action_queue_push(Arena *a, ActionQueue *q, const Action *action, const ActionScope *scope)
{
	if (q->count == q->cap) {
		usize cap = q->cap ? q->cap * 2 : 8;
		const Action **actions = arena_alloc(a, cap * sizeof(*actions));
		ActionScope *scopes = arena_alloc(a, cap * sizeof(*scopes));
		if (!actions || !scopes) {
			return Err(ERR_OUT_OF_MEMORY, (int)(cap * sizeof(*scopes)));
		}
		if (q->count) {
			memcpy(actions, q->actions, q->count * sizeof(*actions));
			memcpy(scopes, q->scopes, q->count * sizeof(*scopes));
		}
		q->actions = actions;
		q->scopes = scopes;
		q->cap = cap;
	}
	q->actions[q->count] = action;
	q->scopes[q->count++] = *scope;
	return Ok(NULL);
}

Result action_queue_run(const ActionQueue *q, const ActionOptions *opts)
{
	for (usize i = 0; i < q->count; ++i) {
		Try(action_run(q->actions[i], &q->scopes[i], opts));
	}
	return Ok(NULL);
}
