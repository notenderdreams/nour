#define _DEFAULT_SOURCE 1 // realpath on glibc, hidden by _POSIX_C_SOURCE
#include "add.h"
#include "error.h"
#include "fs.h"
#include "gits.h"
#include "imports.h"
#include "loader.h"
#include "utils.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

// What goes into the manifest becomes C that runs, so nothing may end a string.
static Result check_value(const char *s)
{
	if (!s || !s[0] || s[0] == '-' || strpbrk(s, " \t\r\n\"\\")) {
		return Err(ERR_ADD_BAD_VALUE, s ? s : "");
	}
	return Ok(NULL);
}

// `owner/name`, which github() takes.
static bool is_github_name(const char *repo)
{
	const char *slash = strchr(repo, '/');
	return slash && slash != repo && slash[1] && !strchr(slash + 1, '/') && !strchr(repo, ':') &&
		   repo[0] != '.';
}

// A Git's name from the last part of `url`, as a C identifier.
static const char *base_name(Arena *a, const char *url)
{
	const char *key = gits_url_key(a, url);
	const char *end = key + strlen(key);
	const char *start = end;
	while (start > key && start[-1] != '/' && start[-1] != ':') {
		start--;
	}
	char *name =
		rnstr_sprintf(a, "%s%.*s", isdigit((u8)*start) ? "r_" : "", (int)(end - start), start);
	for (char *p = name; *p; ++p) {
		if (!isalnum((u8)*p)) {
			*p = '_';
		}
	}
	return name[0] ? name : "dep";
}

static bool named(void *const *list, const char *name)
{
	for (; list && *list; ++list) {
		// Every kind but a target keeps its name first.
		if (strcmp(((const Git *)*list)->name, name) == 0) {
			return true;
		}
	}
	return false;
}

// Whether the manifest, or a line about to be added, already uses `name`.
static bool taken(const Project *proj, const AddReport *report, const char *name)
{
	for (void **t = proj->targets; t && *t; ++t) {
		if (strcmp(((const Target *)*t)->name, name) == 0) {
			return true;
		}
	}
	for (void **t = proj->tests; t && *t; ++t) {
		if (strcmp(((const Target *)*t)->name, name) == 0) {
			return true;
		}
	}
	for (usize i = 0; i < report->added_count; ++i) {
		if (strcmp(report->added[i], name) == 0) {
			return true;
		}
	}
	return named((void **)proj->gits, name) || named((void **)proj->profiles, name) ||
		   named((void **)proj->actions, name) || named((void **)proj->toolchains, name) ||
		   (proj->name && strcmp(proj->name, name) == 0);
}

// `name`, or the first of `name_2`, `name_3`, ... that is free.
static const char *
free_name(Arena *a, const Project *proj, const AddReport *report, const char *name)
{
	const char *candidate = name;
	for (u32 i = 2; taken(proj, report, candidate); ++i) {
		candidate = rnstr_sprintf(a, "%s_%u", name, i);
	}
	return candidate;
}

// The Git of the manifest for `url`, preferring one at `rev`; NULL when none.
static const Git *declared_git(Arena *a, const Project *proj, const char *url, const char *rev)
{
	const char *key = gits_url_key(a, url);
	const Git *found = NULL;
	for (Git **g = proj->gits; g && *g; ++g) {
		if (!(*g)->url || strcmp(gits_url_key(a, (*g)->url), key) != 0) {
			continue;
		}
		if (!found || (rev && (*g)->rev && strcmp((*g)->rev, rev) == 0)) {
			found = *g;
		}
	}
	return found;
}

// The Library that already imports `export` from `url`, or NULL.
static const Library *
declared_import(Arena *a, const Project *proj, const char *url, const char *export)
{
	const char *key = gits_url_key(a, url);
	for (Library **l = proj->libraries; l && *l; ++l) {
		const Library *lib = *l;
		if (lib->import && lib->from && lib->from->url && strcmp(lib->import, export) == 0 &&
			strcmp(gits_url_key(a, lib->from->url), key) == 0) {
			return lib;
		}
	}
	return NULL;
}

static const char *joined(Arena *a, const char *const *names)
{
	const char *out = "";
	for (; *names; ++names) {
		out = rnstr_sprintf(a, "%s%s%s", out, out[0] ? ", " : "", *names);
	}
	return out;
}

/* The exports asked for, checked against what the repository offers; the only
 * one when none was named. */
static Result
choose(Arena *a, const AddRequest *req, const char *const *offered, const char ***out, usize *count)
{
	usize n = 0;
	while (offered[n]) {
		n++;
	}
	if (!n) {
		return Err(ERR_ADD_NOTHING, req->repo);
	}
	if (!req->export_count) {
		if (n > 1) {
			return Err(ERR_ADD_CHOOSE, req->repo, joined(a, offered), req->repo, offered[0]);
		}
		*out	  = arena_alloc(a, sizeof(**out));
		(*out)[0] = offered[0];
		*count	  = 1;
		return Ok(NULL);
	}
	const char **chosen = arena_alloc(a, req->export_count * sizeof(*chosen));
	usize m = 0;
	for (usize i = 0; i < req->export_count; ++i) {
		const char *want = req->exports[i];
		usize j = 0;
		while (j < n && strcmp(offered[j], want) != 0) {
			j++;
		}
		if (j == n) {
			return Err(ERR_ADD_UNKNOWN, req->repo, want, joined(a, offered));
		}
		usize seen = 0;
		while (seen < m && strcmp(chosen[seen], want) != 0) {
			seen++;
		}
		if (seen == m) {
			chosen[m++] = want;
		}
	}
	*out   = chosen;
	*count = m;
	return Ok(NULL);
}

static bool includes_add_file(Arena *a, const char *text)
{
	for (StrView rest = sv_fromc(text); !sv_empty(rest);) {
		StrView line;
		sv_split(rest, '\n', &line, &rest);
		line = sv_trim(line);
		if (sv_starts(line, SV("#include")) && strstr(rnstr_sv_dup(a, line), "\"" ADD_FILE "\"")) {
			return true;
		}
	}
	return false;
}

/* `text` with the include added: at the top, or after an opening comment that a
 * blank line sets apart, so every declaration comes after it. */
static const char *with_include(Arena *a, const char *text)
{
	const char *p = text;
	while (p[0] == '/' && p[1] == '/' && strchr(p, '\n')) {
		p = strchr(p, '\n') + 1;
	}
	usize header = p > text && *p == '\n' ? (usize)(p + 1 - text) : 0;
	return rnstr_sprintf(
		a, "%.*s#include \"" ADD_FILE "\"\n\n%s", (int)header, text, text + header
	);
}

/* Appends `lines` to dependency.nour and includes it, then compiles the result.
 * Run inside the project. */
static Result write_lines(Arena *a, const char *lines)
{
	char *project = NULL;
	Try(fs_read_file(a, "project.nour", &project));
	char *old = NULL;
	Result read = fs_read_file(a, ADD_FILE, &old);
	bool had = read.ok;
	result_free(&read); // not written yet

	const char *added = had ? rnstr_sprintf(a, "%s%s", old, lines) : lines;
	Try(fs_write_file_atomic(a, ADD_FILE, added));
	bool include = !includes_add_file(a, project);
	if (include) {
		Try(fs_write_file_atomic(a, "project.nour", with_include(a, project)));
	}

	// Beside the loaded manifest's files, which must not change under it.
	Try(fs_create_dir(".nour"));
	Result built = loader_build(a, "project.nour", ".nour/add.c", ".nour/add" MANIFEST_EXT, NULL);
	if (built.ok) {
		return Ok(NULL);
	}
	result_free(&built); // the compiler has said what is wrong
	if (include) {
		Try(fs_write_file_atomic(a, "project.nour", project));
	}
	Try(had ? fs_write_file_atomic(a, ADD_FILE, old) : fs_remove_file(ADD_FILE));
	return Err(ERR_ADD_BROKE, lines);
}

Result add_dependency(
	Arena *a, Project *proj, const char *project_dir, const AddRequest *req,
	const BuildEvents *events, AddReport *out
) {
	*out = (AddReport){0};
	Try(check_value(req->repo));
	if (req->rev) {
		Try(check_value(req->rev));
	}
	bool github = is_github_name(req->repo);
	const char *url = github ? rnstr_sprintf(a, "https://github.com/%s.git", req->repo) : req->repo;

	const Git *existing = declared_git(a, proj, url, req->rev);
	if (existing && req->rev && existing->rev && strcmp(existing->rev, req->rev) != 0) {
		return Err(ERR_ADD_OTHER_REV, req->repo, existing->rev, existing->name);
	}

	char abs_dir[PATH_MAX];
	if (!fs_absolute(project_dir, abs_dir)) {
		return Err(ERR_FILE_NOT_FOUND, project_dir);
	}
	FsHome home = {0};
	Try(fs_enter_dir(abs_dir, &home));
	defer(fs_leave_dir, &home);

	defer(events_end_fetches, events);
	Git git = {0};
	if (existing) {
		git = *existing;
	} else {
		const char *name = free_name(a, proj, out, base_name(a, url));
		const char *rev = req->rev;
		// What a dependency already builds with it: a newer one would move that too.
		if (!rev) {
			Try(gits_locked_rev(a, abs_dir, url, &rev));
		}
		if (!rev) {
			Try(gits_newest_rev(a, abs_dir, url, name, events, &rev));
		}
		Try(check_value(rev));
		git = (Git){name, url, rev};
	}
	out->rev = rnstr_dup(a, git.rev);

	const char **offered = NULL;
	Result listed = imports_exports(a, proj, abs_dir, &git, events, &offered);
	imports_release(); // `offered` is a copy
	events_end_fetches(events); // a compiler may print from here on
	Try(listed);
	if (!offered) {
		const char *name = base_name(a, url);
		return Err(ERR_ADD_NO_MANIFEST, req->repo, name, url, git.rev, name, name);
	}
	const char **chosen = NULL;
	usize count = 0;
	Result picked = choose(a, req, offered, &chosen, &count);
	if (!picked.ok) {
		// The next try, with a name, finds it already here.
		if (!existing) {
			Result kept = gits_keep(a, abs_dir, &git);
			result_free(&kept); // the choice is what to report
		}
		return picked;
	}

	out->added = arena_alloc(a, count * sizeof(*out->added));
	out->present = arena_alloc(a, count * sizeof(*out->present));
	const char **wanted = arena_alloc(a, count * sizeof(*wanted));
	usize num_wanted = 0;
	for (usize i = 0; i < count; ++i) {
		// It becomes an identifier of the manifest, and theirs could have set any name.
		if (!is_valid_name(chosen[i])) {
			return Err(ERR_ADD_BAD_VALUE, chosen[i]);
		}
		const Library *have = declared_import(a, proj, url, chosen[i]);
		if (have) {
			out->present[out->present_count++] = rnstr_dup(a, have->name);
		} else {
			wanted[num_wanted++] = chosen[i];
		}
	}
	if (!num_wanted) {
		return Ok(NULL);
	}

	// Library names first: .deps shows them, so they stay closest to theirs.
	for (usize i = 0; i < num_wanted; ++i) {
		const char *name = wanted[i];
		if (taken(proj, out, name)) {
			name = free_name(a, proj, out, rnstr_sprintf(a, "%s_%s", git.name, name));
		}
		out->added[out->added_count++] = name;
	}
	if (!existing && taken(proj, out, git.name)) {
		git.name = free_name(a, proj, out, rnstr_sprintf(a, "%s_repo", git.name));
	}

	strbuf_open(a);
	if (!existing && github) {
		strbuf_printf(a, "Git %s = github(\"%s\", \"%s\");\n", git.name, req->repo, git.rev);
	} else if (!existing) {
		strbuf_printf(a, "Git %s = git(\"%s\", \"%s\");\n", git.name, url, git.rev);
	}
	for (usize i = 0; i < num_wanted; ++i) {
		strbuf_printf(a, "Library %s = import(%s, \"%s\");\n", out->added[i], git.name, wanted[i]);
	}
	Try(write_lines(a, strbuf_finish(a)));
	return existing ? Ok(NULL) : gits_keep(a, abs_dir, &git);
}
