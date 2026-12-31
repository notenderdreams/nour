#define _DEFAULT_SOURCE 1 // realpath on glibc, hidden by _POSIX_C_SOURCE
#include "actions.h"
#include "builder.h"
#include "deps.h"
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

Result actions_check(const Project *proj)
{
	arena_scratch(a, 1024);
	for (void **it = deps_targets(&a, proj, proj->tests); it && *it; ++it) {
		const Library *lib = *it;
		if (lib->kind != T_LIBRARY || !lib->after || !lib->after[0]) {
			continue;
		}
		if (lib->path || deps_header_only(lib)) {
			return Err(ERR_AFTER_NOTHING_BUILT, lib->name);
		}
	}
	return Ok(NULL);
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

// The Executables `{exe:}` is building, innermost first.
typedef struct ExeBuild {
	const char			  *name;
	const struct ExeBuild *next;
} ExeBuild;

/* Each `{exe:}` build runs the hooks of its target, which may hold `{exe:}`
 * again: a target met twice on the way would recurse without end. */
static const ExeBuild *exe_builds;

// `a -> b -> a` for the cycle that building `name` again closes.
static const char *exe_cycle_names(Arena *a, const char *name)
{
	const char *names = name;
	for (const ExeBuild *b = exe_builds; b; b = b->next) {
		names = rnstr_sprintf(a, "%s -> %s", b->name, names);
		if (strcmp(b->name, name) == 0) {
			break;
		}
	}
	return names;
}

static Result build_exe(const ActionScope *scope, const char *name)
{
	for (const ExeBuild *b = exe_builds; b; b = b->next) {
		if (strcmp(b->name, name) == 0) {
			arena_scratch(a, 1024);
			return Err(ERR_EXE_CYCLE, exe_cycle_names(&a, name));
		}
	}
	ExeBuild self = {.name = name, .next = exe_builds};
	exe_builds = &self;
	// Its output runs on this machine during the build, whatever is being built for.
	const char *toolchain = build_get_toolchain();
	build_set_toolchain(NULL);
	Result r = build_target(scope->proj, scope->project_dir, name, scope->profile);
	build_set_toolchain(toolchain);
	exe_builds = self.next;
	return r;
}

/* How a placeholder's value goes into the body: as it is (a `#!` body or an
 * `env:` value), or for sh as a word of its own, or inside '…' or "…". */
typedef enum {
	PUT_AS_IS,
	PUT_SH_WORD,
	PUT_SH_SINGLE,
	PUT_SH_DOUBLE,
} Quoting;

// Appends `value` to the builder open on `a`, escaped for where it goes.
static void put_value(Arena *a, const char *value, Quoting quoting)
{
	if (quoting == PUT_SH_WORD) {
		// An action body is interpreted by sh even on a Windows host.
		strbuf_putc(a, '\'');
		put_value(a, value, PUT_SH_SINGLE);
		strbuf_putc(a, '\'');
		return;
	}
	for (const char *p = value; *p; ++p) {
		if (quoting == PUT_SH_SINGLE && *p == '\'') {
			strbuf_append(a, "'\\''");
			continue;
		}
		if (quoting == PUT_SH_DOUBLE && strchr("$`\"\\", *p)) {
			strbuf_putc(a, '\\');
		}
		strbuf_putc(a, *p);
	}
}

/* As much of sh's reading of a body as quoting a placeholder takes. */
typedef struct {
	Quoting quoting;
	bool	escaped;
	bool	comment;
	bool	in_heredoc;
	char	delimiter[64]; // of the heredoc being opened or read, or empty
} ShState;

// The word that will end the heredoc whose `<<` is at `p`; leaves `out` empty when it is none.
static void heredoc_delimiter(const char *p, char *out, usize cap)
{
	p += 2;
	p += *p == '-';
	while (*p == ' ' || *p == '\t') {
		p++;
	}
	p += *p == '\'' || *p == '"' || *p == '\\';
	// A name, so the shift in $((1 << 2)) is not taken for a heredoc.
	if (*p != '_' && !isalpha((unsigned char)*p)) {
		return;
	}
	usize n = 0;
	while (n + 1 < cap && (*p == '_' || isalnum((unsigned char)*p))) {
		out[n++] = *p++;
	}
	out[n] = '\0';
}

// Whether the line of `text` that ends at the newline `end` is `word`, tabs aside.
static bool line_is(const char *text, const char *end, const char *word)
{
	const char *start = end;
	while (start > text && start[-1] != '\n') {
		start--;
	}
	while (*start == '\t') {
		start++;
	}
	usize len = strlen(word);
	return (usize)(end - start) == len && strncmp(start, word, len) == 0;
}

static void quote_step(ShState *s, const char *p)
{
	if (s->quoting == PUT_SH_SINGLE) {
		s->quoting = *p == '\'' ? PUT_SH_WORD : PUT_SH_SINGLE;
	} else if (s->escaped) {
		s->escaped = false;
	} else if (*p == '\\') {
		s->escaped = true;
	} else if (*p == '\'' && s->quoting == PUT_SH_WORD) {
		s->quoting = PUT_SH_SINGLE;
	} else if (*p == '"') {
		s->quoting = s->quoting == PUT_SH_DOUBLE ? PUT_SH_WORD : PUT_SH_DOUBLE;
	}
}

/* Moves `s` past the character at `p` of `text`. A quote carries over to the next
 * line, but not out of a comment or a heredoc, where it opens nothing. */
static void sh_advance(ShState *s, const char *text, const char *p)
{
	if (*p == '\n') {
		s->escaped = false;
		s->comment = false;
		if (s->in_heredoc) {
			s->quoting = PUT_SH_WORD;
			if (line_is(text, p, s->delimiter)) {
				s->in_heredoc = false;
				s->delimiter[0] = '\0';
			}
		} else if (s->delimiter[0] && s->quoting == PUT_SH_WORD) {
			s->in_heredoc = true;
		}
		return;
	}
	if (s->comment) {
		return;
	}
	if (!s->in_heredoc && s->quoting == PUT_SH_WORD && !s->escaped) {
		if (*p == '#' && (p == text || strchr(" \t\n;|&(", p[-1]))) {
			s->comment = true;
			return;
		}
		if (p[0] == '<' && p[1] == '<' && p[2] != '<' && (p == text || p[-1] != '<')) {
			heredoc_delimiter(p, s->delimiter, sizeof(s->delimiter));
		}
	}
	quote_step(s, p);
}

/* `{exe:name}`: builds the Executable `name` and appends its path to the
 * builder open on `a`. */
static Result put_exe_path(
	Arena *a, const Action *action, const ActionScope *scope, StrView name, Quoting quoting
) {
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
	Try(build_exe(scope, exe));
	// Built for this machine, so it lives in the host's directory, not the toolchain's.
	char host_dir[PATH_MAX];
	project_out_dir(host_dir, sizeof(host_dir), scope->proj, scope->profile);
	const char *path = rnstr_path(&tmp, scope->project_dir, host_dir, exe, NULL);
#ifdef _WIN32
	path = rnstr_sprintf(&tmp, "%s.exe", path);
#endif
	put_value(a, path, quoting);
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

/* `text` with each known `{name}` replaced by its value, escaped for sh when
 * `quote`: as a word of its own, or for the '…' or "…" it stands in, so
 * `"{out}"` and `{out}` both work. Anything else in braces is the body's own,
 * and so is `${name}`: a shell variable. */
static Result
substitute(Arena *a, const Action *action, const ActionScope *scope, const char *text, bool quote)
{
	Placeholder known[5];
	usize num_known = placeholders(scope, known);

	ShState sh = {.quoting = quote ? PUT_SH_WORD : PUT_AS_IS};
	strbuf_open(a);
	for (const char *p = text; *p;) {
		bool	shell_var = p > text && p[-1] == '$';
		StrView exe = shell_var ? sv_new(p, 0) : exe_placeholder(p);
		if (!sv_empty(exe)) {
			Result r = put_exe_path(a, action, scope, exe, sh.quoting);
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
			if (quote) {
				sh_advance(&sh, text, p);
			}
			strbuf_putc(a, *p++);
			continue;
		}
		if (!match->value) {
			strbuf_finish(a);
			return Err(ERR_PLACEHOLDER_UNAVAILABLE, action_label(action), match->name);
		}
		put_value(a, match->value, sh.quoting);
		p = close + 1;
	}
	return Ok((void *)strbuf_finish(a));
}

// The action's `env:` with its placeholders filled in; NULL-terminated.
static Result env_values(Arena *a, const Action *action, const ActionScope *scope)
{
	usize count = 0;
	for (const char **it = action->env; it && *it; ++it) {
		count++;
	}
	const char **values = arena_alloc(a, (count + 1) * sizeof(*values));
	for (usize i = 0; i < count; ++i) {
		values[i] = Unwrap(substitute(a, action, scope, action->env[i], false));
	}
	values[count] = NULL;
	return Ok((void *)values);
}

// The placeholders again, as NOUR_* variables, then `values`; NULL-terminated.
static const char **action_env(Arena *a, const ActionScope *scope, const char **values)
{
	usize count = 0;
	for (const char **it = values; *it; ++it) {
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
	for (const char **it = values; *it; ++it) {
		env[n++] = *it;
	}
	env[n] = NULL;
	return env;
}

// The folder an action runs in: the project root, or its `in:` under it.
static const char *action_cwd(Arena *a, const Action *action, const ActionScope *scope)
{
	if (!action->in || !action->in[0]) {
		return scope->project_dir;
	}
	return rnstr_path(a, scope->project_dir, action->in, NULL);
}

/* ─── Skipping ─── */

bool action_is_tracked(const Action *action)
{
	return (action->needs && action->needs[0]) || (action->makes && action->makes[0]);
}

typedef struct {
	const char **items;
	usize		 count;
	usize		 cap;
} PathList;

static Result path_list_push(Arena *a, PathList *l, const char *path)
{
	if (l->count == l->cap) {
		usize cap = l->cap ? l->cap * 2 : 16;
		const char **items = arena_alloc(a, cap * sizeof(*items));
		if (!items) {
			return Err(ERR_OUT_OF_MEMORY, (int)(cap * sizeof(*items)));
		}
		if (l->count) {
			memcpy(items, l->items, l->count * sizeof(*items));
		}
		l->items = items;
		l->cap = cap;
	}
	l->items[l->count++] = path;
	return Ok(NULL);
}

// `rel` and, when it is a directory, every file under it, relative to `root`.
static Result add_need(Arena *a, const char *root, const char *rel, usize depth, PathList *out)
{
	const char *path = rnstr_path(a, root, rel, NULL);
	if (!fs_dir_exists(path)) {
		return path_list_push(a, out, rel);
	}
	if (depth > 32) { // a link loop, most likely
		return Ok(NULL);
	}
	const char **names;
	usize count;
	Try(fs_list_dir(a, path, &names, &count));
	for (usize i = 0; i < count; ++i) {
		Try(add_need(a, root, rnstr_path(a, rel, names[i], NULL), depth + 1, out));
	}
	return Ok(NULL);
}

static int by_path(const void *x, const void *y)
{
	return strcmp(*(const char *const *)x, *(const char *const *)y);
}

// Every file `needs:` names, relative to the project: patterns and directories expanded, sorted.
static Result expand_needs(Arena *a, const Action *action, const char *project_dir, PathList *out)
{
	usize root_len = strlen(project_dir);
	for (const char **need = action->needs; need && *need; ++need) {
		if (!strpbrk(*need, "*?[")) {
			Try(add_need(a, project_dir, *need, 0, out));
			continue;
		}
		const char **matches;
		usize count;
		// The project's own path is matched as it is, though it holds `[` or `*`.
		const char *pattern = rnstr_path(a, fs_glob_escape(a, project_dir), *need, NULL);
		Try(fs_glob(a, pattern, &matches, &count));
		for (usize i = 0; i < count; ++i) {
			const char *rel = matches[i] + root_len;
			while (*rel == '/') {
				rel++;
			}
			Try(add_need(a, project_dir, rel, 0, out));
		}
	}
	if (out->count) {
		qsort(out->items, out->count, sizeof(*out->items), by_path);
	}
	return Ok(NULL);
}

static void feed_list(Hasher *h, const char *label, const char **items)
{
	for (; items && *items; ++items) {
		hasher_feed_str(h, label, *items);
	}
}

/* Where the stamp of `action` in `scope` lives, and what it must hold for the
 * action to be skipped: a hash of its body, options and every needed file. */
typedef struct {
	const char *path;
	const char *value;
} Stamp;

static Result action_stamp(
	Arena *a, const Action *action, const ActionScope *scope, const char *body, const char **env,
	Stamp *out
) {
	// Keyed by what tells one action from another, so an edited body replaces its stamp.
	Hasher key;
	hasher_init(&key);
	hasher_feed_str(&key, "target", scope->target ? scope->target : "");
	hasher_feed_str(&key, "after", scope->after ? "1" : "0");
	feed_list(&key, "needs", action->needs);
	feed_list(&key, "makes", action->makes);
	const char *dir = rnstr_path(a, scope->project_dir, ".nour", "actions", NULL);
	const char *name = rnstr_sprintf(a, "%s-%s.stamp", action_label(action), hasher_hex(a, &key));
	out->path = rnstr_path(a, dir, name, NULL);

	Hasher h;
	hasher_init(&h);
	hasher_feed_str(&h, "body", body);
	feed_list(&h, "needs", action->needs);
	feed_list(&h, "makes", action->makes);
	hasher_feed_str(&h, "in", action->in ? action->in : "");
	feed_list(&h, "env", env); // filled in: `{profile}` in one makes it rerun per profile
	// A hook may read $NOUR_OUT_DIR or $NOUR_PROFILE, and the folder differs per profile.
	if (scope->target) {
		hasher_feed_str(&h, "out_dir", scope->out_dir);
	}
	// What it reads may be another machine's build. Unset, host stamps stay as they were.
	if (build_get_toolchain()) {
		hasher_feed_str(&h, "toolchain", build_get_toolchain());
	}
	PathList files = {0};
	Try(expand_needs(a, action, scope->project_dir, &files));
	for (usize i = 0; i < files.count; ++i) {
		const char *path = rnstr_path(a, scope->project_dir, files.items[i], NULL);
		if (fs_file_exists(path)) {
			Try(hasher_feed_path(&h, files.items[i], path));
		} else {
			// Once it appears, the action reruns.
			hasher_feed_str(&h, "missing", files.items[i]);
		}
	}
	out->value = hasher_hex(a, &h);
	return Ok(NULL);
}

// The first `makes:` path that does not exist, or NULL.
static const char *missing_output(Arena *a, const Action *action, const char *project_dir)
{
	for (const char **made = action->makes; made && *made; ++made) {
		const char *path = rnstr_path(a, project_dir, *made, NULL);
		if (!fs_file_exists(path) && !fs_dir_exists(path)) {
			return *made;
		}
	}
	return NULL;
}

// Why `action` need not run, or NULL when it must.
static const char *
skip_reason(Arena *a, const Action *action, const ActionScope *scope, const Stamp *stamp)
{
	char *held = NULL;
	Result read = fs_read_file(a, stamp->path, &held);
	result_free(&read); // no stamp: it never ran
	if (!read.ok || strcmp(held, stamp->value) != 0 ||
		missing_output(a, action, scope->project_dir)) {
		return NULL;
	}
	return action->needs && action->needs[0] ? "inputs unchanged" : "outputs present";
}

static Result push_outputs(Arena *a, Action **actions, PathList *out)
{
	for (; actions && *actions; ++actions) {
		for (const char **made = (*actions)->makes; made && *made; ++made) {
			bool seen = false;
			for (usize i = 0; i < out->count && !seen; ++i) {
				seen = strcmp(out->items[i], *made) == 0;
			}
			if (!seen) {
				Try(path_list_push(a, out, *made));
			}
		}
	}
	return Ok(NULL);
}

Result actions_outputs(Arena *a, const Project *proj, const char ***out_paths)
{
	PathList made = {0};
	Try(push_outputs(a, proj->actions, &made));
	for (void **it = deps_targets(a, proj, proj->tests); it && *it; ++it) {
		const Target *t = *it;
		if (t->kind == T_EXECUTABLE) {
			Try(push_outputs(a, ((const Executable *)t)->before, &made));
			Try(push_outputs(a, ((const Executable *)t)->after, &made));
		} else if (t->kind == T_LIBRARY) {
			Try(push_outputs(a, ((const Library *)t)->before, &made));
			Try(push_outputs(a, ((const Library *)t)->after, &made));
		}
	}
	Try(path_list_push(a, &made, NULL));
	*out_paths = made.items;
	return Ok(NULL);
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
#ifdef _WIN32
		const char *shell = fs_find_program(a, "sh");
		if (!shell)
			return Err(ERR_INTERPRETER_NOT_FOUND, action_label(action), "sh");
		argv[n++] = shell;
#else
		argv[n++] = "/bin/sh";
#endif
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

/* Whether a tracked action is up to date, and if so says it skipped. Otherwise
 * `stamp` is what to write once it ran; its path stays NULL for an untracked one. */
static Result check_stamp(
	Arena *a, const Action *action, const ActionScope *scope, const ActionOptions *opts,
	const char *body, const char **env, Stamp *stamp, bool *skipped
) {
	*skipped = false;
	if (!action_is_tracked(action)) {
		return Ok(NULL);
	}
	Try(action_stamp(a, action, scope, body, env, stamp));
	const char *reason = opts->force ? NULL : skip_reason(a, action, scope, stamp);
	if (reason) {
		ActionEnd end = {
			.name	 = action_label(action),
			.after	 = scope->after,
			.outcome = ACTION_SKIPPED,
			.reason	 = reason,
		};
		action_end(opts, &end);
		*skipped = true;
		return Ok(NULL);
	}
	// A run that stops part way must not leave the old stamp vouching for its outputs.
	return fs_remove_file(stamp->path);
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
	Stamp stamp = {0};
	bool skipped = false;
	const char **env = Unwrap(env_values(&a, action, scope));
	Try(check_stamp(&a, action, scope, opts, body, env, &stamp, &skipped));
	if (skipped) {
		return Ok(NULL);
	}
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
		.env	  = action_env(&a, scope, env),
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

	bool failed = exit.signaled || exit.code != 0;
	const char *missing = failed ? NULL : missing_output(&a, action, scope->project_dir);
	if (failed || missing) {
		char *output = NULL;
		if (!opts->live) {
			Result read = fs_read_file(&a, log, &output);
			result_free(&read); // nothing to show
		}
		end.outcome = ACTION_FAILED;
		end.output = output;
		action_end(opts, &end);
		if (missing) {
			return Err(ERR_ACTION_NO_OUTPUT, label, missing);
		}
		return Err(ERR_ACTION_FAILED, label, cwd, exit.signaled ? 128 + exit.signal : exit.code);
	}
	if (stamp.path) {
		Try(fs_write_file_atomic(&a, stamp.path, stamp.value));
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
	if (!fs_absolute(project_dir, abs_dir)) {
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
	// The chain skips what is up to date, as in a build; the action asked for runs.
	queue.count--;
	ActionOptions opts = {.any_profile = true, .live = true};
	Try(action_queue_run(&queue, &opts));
	opts.force = true;
	return action_run(action, &scope, &opts);
}

/* ─── Queue ─── */

static bool same_target(const char *x, const char *y)
{
	return x == y || (x && y && strcmp(x, y) == 0);
}

/* Whether `action` is queued in `scope`. A hook runs once per target and side;
 * an action `after:` pulls in has no target (`scope->target` is NULL), and once
 * queued in any scope it has done what waiting for it asks. */
static bool queue_holds(const ActionQueue *q, const Action *action, const ActionScope *scope)
{
	for (usize i = 0; i < q->count; ++i) {
		if (q->actions[i] != action) {
			continue;
		}
		if (!scope->target || (same_target(q->scopes[i].target, scope->target) &&
							   q->scopes[i].after == scope->after)) {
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
	if (queue_holds(q, action, scope)) {
		return Ok(NULL);
	}
	// What an action waits for is shared by every target, so it runs outside any.
	ActionScope shared = *scope;
	shared.target = NULL;
	shared.out = NULL;
	Waiting self = {.action = action, .next = waiting};
	for (Action **it = action->after; it && *it; ++it) {
		Try(queue_chain(a, q, *it, &shared, &self));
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
