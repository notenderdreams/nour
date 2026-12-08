#define _DEFAULT_SOURCE 1 // realpath on glibc, hidden by _POSIX_C_SOURCE
#include "actions.h"
#include "builder.h"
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

/* `{exe:name}`: builds the Executable `name` and appends its path to the
 * builder open on `a`. */
static Result
put_exe_path(Arena *a, const Action *action, const ActionScope *scope, StrView name, bool quote)
{
	arena_scratch(tmp, 1024);
	const char *exe = rnstr_sv_dup(&tmp, name);
	const Target *found = NULL;
	for (void **it = scope->proj ? scope->proj->targets : NULL; it && *it && !found; ++it) {
		const Target *t = *it;
		if (t->kind == T_EXECUTABLE && strcmp(t->name, exe) == 0) {
			found = t;
		}
	}
	if (!found) {
		return Err(ERR_EXE_UNKNOWN, action_label(action), exe);
	}
	Try(build_target(scope->proj, scope->project_dir, exe, scope->profile));
	const char *path = rnstr_path(&tmp, scope->out_dir, exe, NULL);
	strbuf_append(a, quote ? sh_quote(&tmp, path) : path);
	return Ok(NULL);
}

// The name in the `{exe:name}` that opens at `p`, or an empty view.
static StrView exe_placeholder(const char *p)
{
	if (strncmp(p, "{exe:", 5) != 0) {
		return sv_new(p, 0);
	}
	const char *q = p + 5;
	while (*q == '_' || isalnum((unsigned char)*q)) {
		q++;
	}
	return (*q == '}' && q > p + 5) ? sv_new(p + 5, (usize)(q - p - 5)) : sv_new(p, 0);
}

/* `text` with each known `{name}` replaced by its value, quoted for sh when
 * `quote`. Anything else in braces is the body's own, and so is `${name}`: a
 * shell variable. */
static Result
substitute(Arena *a, const Action *action, const ActionScope *scope, const char *text, bool quote)
{
	Placeholder known[5];
	usize num_known = placeholders(scope, known);

	strbuf_open(a);
	for (const char *p = text; *p;) {
		bool	shell_var = p > text && p[-1] == '$';
		StrView exe = shell_var ? sv_new(p, 0) : exe_placeholder(p);
		if (!sv_empty(exe)) {
			Result r = put_exe_path(a, action, scope, exe, quote);
			if (!r.ok) {
				strbuf_finish(a);
				return r;
			}
			p = exe.data + exe.len + 1;
			continue;
		}
		const char *close = NULL;
		if (*p == '{' && !shell_var) {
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

/* The placeholders again, as NOUR_* variables, then the action's `env:` with
 * its placeholders filled in; NULL-terminated. */
static Result action_env(Arena *a, const Action *action, const ActionScope *scope)
{
	usize count = 0;
	for (const char **it = action->env; it && *it; ++it) {
		count++;
	}
	const char **env = arena_alloc(a, (6 + count) * sizeof(*env));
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
	for (const char **it = action->env; it && *it; ++it) {
		env[n++] = Unwrap(substitute(a, action, scope, *it, false));
	}
	env[n] = NULL;
	return Ok((void *)env);
}

// The folder an action runs in: the project root, or its `in:` under it.
static const char *action_cwd(Arena *a, const Action *action, const ActionScope *scope)
{
	if (!action->in || !action->in[0]) {
		return scope->project_dir;
	}
	return rnstr_path(a, scope->project_dir, action->in, NULL);
}

/* ─── Running ─── */

// What follows `#!` on a body's first line, or an empty view for a sh body.
static StrView shebang(const char *body)
{
	if (strncmp(body, "#!", 2) != 0) {
		return sv_new(body, 0);
	}
	const char *nl = strchr(body, '\n');
	return sv_trim(sv_new(body + 2, nl ? (usize)(nl - body - 2) : strlen(body + 2)));
}

/* The command that runs `script`: `sh -eu`, or the program `line` names (a
 * `#!` line's text) with that line's arguments. */
static Result
action_argv(Arena *a, const Action *action, StrView line, const char *script, const char ***out)
{
	const char **argv = arena_alloc(a, (line.len / 2 + 4) * sizeof(*argv));
	usize n = 0;
	if (sv_empty(line)) {
		argv[n++] = "/bin/sh";
		argv[n++] = "-eu";
	}
	for (StrView rest = line; !sv_empty(rest = sv_trim(rest));) {
		usize len = 0;
		while (len < rest.len && rest.data[len] != ' ' && rest.data[len] != '\t') {
			len++;
		}
		argv[n++] = rnstr_sv_dup(a, sv_new(rest.data, len));
		rest = sv_sub(rest, len, rest.len - len);
	}
	if (!sv_empty(line)) {
		const char *program = fs_find_program(a, argv[0]);
		if (!program) {
			return Err(ERR_INTERPRETER_NOT_FOUND, action_label(action), argv[0]);
		}
		argv[0] = program;
	}
	argv[n++] = script;
	argv[n] = NULL;
	*out	  = argv;
	return Ok(NULL);
}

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
	const char *run = action->run ? action->run : "";
	StrView interpreter = shebang(run);
	// A `#!` body is not sh, so its placeholders go in as they are.
	const char *body = Unwrap(substitute(&a, action, scope, run, sv_empty(interpreter)));

	// Named by content, so a build and `nour <name>` running at once share a file only if equal.
	const char *dir = rnstr_path(&a, scope->project_dir, ".nour", "actions", NULL);
	Try(fs_create_dir(dir));
	Hasher h;
	hasher_init(&h);
	hasher_feed_str(&h, "body", body);
	const char *stem = rnstr_sprintf(&a, "%s-%s", label, hasher_hex(&a, &h));
	const char *script = rnstr_path(
		&a, dir, rnstr_sprintf(&a, "%s%s", stem, sv_empty(interpreter) ? ".sh" : ""), NULL
	);
	const char *log = rnstr_path(&a, dir, rnstr_sprintf(&a, "%s.log", stem), NULL);
	Try(fs_write_file_atomic(&a, script, body));

	const char	*cwd = action_cwd(&a, action, scope);
	const char **argv = NULL;
	Try(action_argv(&a, action, interpreter, script, &argv));
	ProcSpec spec = {
		.argv	  = argv,
		.cwd	  = cwd,
		.env	  = Unwrap(action_env(&a, action, scope)),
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

	arena_scratch(a, 4096);
	char out_dir[PATH_MAX];
	project_out_dir(out_dir, sizeof(out_dir), proj, profile_name(profile));
	ActionScope scope = {
		.proj		 = proj,
		.project_dir = abs_dir,
		.profile	 = profile_name(profile),
		.out_dir	 = rnstr_path(&a, abs_dir, out_dir, NULL),
	};
	ActionQueue queue = {0};
	Try(action_queue_push(&a, &queue, action, &scope));
	ActionOptions opts = {.any_profile = true, .live = true};
	return action_queue_run(&queue, &opts);
}

/* ─── Queue ─── */

static bool queue_holds(const ActionQueue *q, const Action *action)
{
	for (usize i = 0; i < q->count; ++i) {
		if (q->actions[i] == action) {
			return true;
		}
	}
	return false;
}

static Result queue_append(Arena *a, ActionQueue *q, const Action *action, const ActionScope *scope)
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

// The actions being queued, innermost first: an action met twice on it is a cycle.
typedef struct Waiting {
	const Action		 *action;
	const struct Waiting *next;
} Waiting;

// `a -> b -> a` for the cycle `waiting` closes on `action`.
static const char *cycle_names(Arena *a, const Waiting *waiting, const Action *action)
{
	const char *names = action_label(action);
	for (const Waiting *w = waiting; w; w = w->next) {
		names = rnstr_sprintf(a, "%s -> %s", action_label(w->action), names);
		if (w->action == action) {
			break;
		}
	}
	return names;
}

static Result queue_chain(
	Arena *a, ActionQueue *q, const Action *action, const ActionScope *scope, const Waiting *waiting
) {
	for (const Waiting *w = waiting; w; w = w->next) {
		if (w->action == action) {
			return Err(ERR_ACTION_CYCLE, cycle_names(a, waiting, action));
		}
	}
	if (queue_holds(q, action)) {
		return Ok(NULL);
	}
	Waiting self = {.action = action, .next = waiting};
	for (Action **it = action->after; it && *it; ++it) {
		Try(queue_chain(a, q, *it, scope, &self));
	}
	return queue_append(a, q, action, scope);
}

Result action_queue_push(Arena *a, ActionQueue *q, const Action *action, const ActionScope *scope)
{
	return queue_chain(a, q, action, scope, NULL);
}

Result action_queue_run(ActionQueue *q, const ActionOptions *opts)
{
	while (q->ran < q->count) {
		usize i = q->ran++;
		Try(action_run(q->actions[i], &q->scopes[i], opts));
	}
	return Ok(NULL);
}
