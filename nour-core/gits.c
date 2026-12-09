#include "gits.h"
#include "fs.h"
#include "proc.h"
#include "utils.h"

#include <string.h>

static const char *deps_dir(Arena *a, const char *project_dir)
{
	return rnstr_path(a, project_dir, ".nour", "deps", NULL);
}

// The first non-empty line of `text`, or "" when it has none.
static const char *first_line(Arena *a, const char *text)
{
	StrView rest = sv_fromc(text ? text : "");
	while (!sv_empty(rest)) {
		StrView line;
		sv_split(rest, '\n', &line, &rest);
		line = sv_trim(line);
		if (!sv_empty(line)) {
			return rnstr_sv_dup(a, line);
		}
	}
	return "";
}

// Runs git with `args`, its output appended to `log`; the exit code in *out_code.
static Result run_git(const char *const *argv, const char *log, i32 *out_code)
{
	ProcSpec spec = {.argv = argv, .out_path = log};
	i32 pid = 0;
	ProcExit exit = {0};
	Try(proc_spawn(&spec, &pid));
	Try(proc_wait(pid, &pid, &exit));
	*out_code = exit.signaled ? 128 + exit.signal : exit.code;
	return Ok(NULL);
}

/* Fetches `g` at its rev into `dir` through a temporary directory, so a fetch
 * that fails leaves nothing a later build would take for a checkout. */
static Result fetch_into(Arena *a, const Git *g, const char *dir, const char **out_error)
{
	*out_error		= NULL;
	const char *git = fs_find_program(a, "git");
	if (!git) {
		return Err(ERR_GIT_NOT_FOUND, g->name);
	}
	const char *tmp = fs_temp_path(a, dir);
	const char *log = rnstr_sprintf(a, "%s.log", tmp);
	Result removed = fs_remove_dir(tmp);
	result_free(&removed); // nothing left from an earlier run

	const char *const steps[][12] = {
		{git, "init", "-q", tmp, NULL},
		{git, "-C", tmp, "fetch", "-q", "--depth", "1", g->url, g->rev, NULL},
		{git, "-C", tmp, "-c", "advice.detachedHead=false", "checkout", "-q", "--detach",
		 "FETCH_HEAD", NULL},
	};
	i32 code = 0;
	for (usize i = 0; i < sizeof(steps) / sizeof(steps[0]) && code == 0; ++i) {
		Try(run_git(steps[i], log, &code));
	}
	char *output = NULL;
	Result read = fs_read_file(a, log, &output);
	result_free(&read); // git printed nothing
	Result r = fs_remove_file(log);
	result_free(&r);
	if (code != 0) {
		r = fs_remove_dir(tmp);
		result_free(&r);
		const char *why = first_line(a, output);
		*out_error		= why[0] ? why : rnstr_sprintf(a, "git exited with status %d", code);
		return Ok(NULL);
	}
	return fs_rename(tmp, dir);
}

static Result fetch(Arena *a, const char *project_dir, const Git *g, const BuildEvents *events)
{
	const char *dir = rnstr_path(a, deps_dir(a, project_dir), g->name, NULL);
	if (fs_dir_exists(dir)) {
		return Ok(NULL);
	}
	if (!g->url || !g->url[0] || !g->rev || !g->rev[0]) {
		return Err(ERR_GIT_INCOMPLETE, g->name);
	}
	Try(fs_create_dir(deps_dir(a, project_dir)));

	const char *label = rnstr_sprintf(a, "fetch %s", g->name);
	if (events && events->action_begin) {
		events->action_begin(label, false);
	}
	f64 start = time_ms();
	const char *error = NULL;
	Try(fetch_into(a, g, dir, &error));
	ActionEnd end = {
		.name	 = label,
		.outcome = error ? ACTION_FAILED : ACTION_RAN,
		.ms		 = time_ms() - start,
	};
	if (events && events->action_end) {
		events->action_end(&end);
	}
	if (error) {
		return Err(ERR_GIT_FETCH, g->name, g->url, g->rev, error);
	}
	return Ok(NULL);
}

// `paths` with each relative one under `base`; NULL stays NULL.
static const char **rebase_all(Arena *a, const char *base, const char **paths)
{
	if (!paths) {
		return NULL;
	}
	usize n = 0;
	while (paths[n]) {
		n++;
	}
	const char **out = arena_alloc(a, (n + 1) * sizeof(*out));
	for (usize i = 0; i < n; ++i) {
		out[i] = paths[i][0] == '/' ? paths[i] : rnstr_path(a, base, paths[i], NULL);
	}
	out[n] = NULL;
	return out;
}

static bool rebased_already(const GitPaths *paths, const Library *lib)
{
	for (usize i = 0; i < paths->count; ++i) {
		if (paths->items[i].lib == lib) {
			return true;
		}
	}
	return false;
}

static void remember(Arena *a, GitPaths *paths, Library *lib)
{
	if (paths->count == paths->cap) {
		paths->cap = paths->cap ? paths->cap * 2 : 8;
		GitLibrary *grown = arena_alloc(a, paths->cap * sizeof(*grown));
		if (paths->count) {
			memcpy(grown, paths->items, paths->count * sizeof(*grown));
		}
		paths->items = grown;
	}
	paths->items[paths->count++] = (GitLibrary){
		.lib			 = lib,
		.sources		 = lib->sources,
		.includes		 = lib->includes,
		.public_includes = lib->public_includes,
		.path			 = lib->path,
	};
}

Result gits_prepare(
	Arena *a, const char *project_dir, Target **targets, usize count, const BuildEvents *events,
	GitPaths *paths
) {
	for (usize i = 0; i < count; ++i) {
		Library *lib = targets[i]->kind == T_LIBRARY ? (Library *)targets[i] : NULL;
		if (!lib || !lib->from || rebased_already(paths, lib)) {
			continue;
		}
		Try(fetch(a, project_dir, lib->from, events));

		remember(a, paths, lib);
		// Relative to the project, like every other path, so the rest of the build is unchanged.
		const char *base = rnstr_path(a, ".nour", "deps", lib->from->name, NULL);
		lib->sources = rebase_all(a, base, lib->sources);
		lib->includes = rebase_all(a, base, lib->includes);
		lib->public_includes = rebase_all(a, base, lib->public_includes);
		if (lib->path && lib->path[0] != '/') {
			lib->path = rnstr_path(a, base, lib->path, NULL);
		}
	}
	return Ok(NULL);
}

void gits_restore(GitPaths *paths)
{
	for (usize i = 0; i < paths->count; ++i) {
		GitLibrary *saved = &paths->items[i];
		saved->lib->sources = saved->sources;
		saved->lib->includes = saved->includes;
		saved->lib->public_includes = saved->public_includes;
		saved->lib->path = saved->path;
	}
	paths->count = 0;
}
