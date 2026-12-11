#include "gits.h"
#include "fs.h"
#include "proc.h"
#include "utils.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static const char *deps_dir(Arena *a, const char *project_dir)
{
	return rnstr_path(a, project_dir, ".nour", "deps", NULL);
}

// Flat, so one checkout never sits inside another: Git names have no '.'.
const char *gits_dir(Arena *a, const char *name)
{
	char *dir = rnstr_dup(a, name);
	for (char *p = dir; *p; ++p) {
		if (*p == '/') {
			*p = '.';
		}
	}
	return rnstr_path(a, ".nour", "deps", dir, NULL);
}

// What is known of a fetch that someone is watching.
typedef struct {
	const BuildEvents *events;
	FetchStatus		   status;
	f64				   started;
	f64				   heard; // when git last said something new
	usize			   seen; // how much it had said by then
} Watch;

// Whether the line `s` is git reporting how far it is, or what it did.
static bool is_progress_line(StrView s)
{
	static const char *const prefixes[] = {
		"remote: Enumerating",
		"remote: Counting",
		"remote: Compressing",
		"remote: Total",
		"Receiving objects",
		"Unpacking objects",
		"Resolving deltas",
		"Updating files",
		"From ",
		"* ",
		"HEAD is now",
		NULL,
	};
	for (const char *const *p = prefixes; *p; ++p) {
		if (sv_starts(s, sv_fromc(*p))) {
			return true;
		}
	}
	return false;
}

// The next line of git's output, which ends a progress line with '\r'.
static StrView next_line(StrView *rest)
{
	usize n = 0;
	while (n < rest->len && rest->data[n] != '\n' && rest->data[n] != '\r') {
		n++;
	}
	StrView line = sv_sub(*rest, 0, n);
	usize	past = n < rest->len ? n + 1 : n;
	*rest		 = sv_sub(*rest, past, rest->len - past);
	return sv_trim(line);
}

// The first thing git said that is not progress, or "" when there is none.
static const char *git_reason(Arena *a, const char *output)
{
	for (StrView rest = sv_fromc(output ? output : ""); !sv_empty(rest);) {
		StrView line = next_line(&rest);
		if (!sv_empty(line) && !is_progress_line(line)) {
			return rnstr_sv_dup(a, line);
		}
	}
	return "";
}

static void copy_word(char *to, usize cap, const char *from, const char *end)
{
	snprintf(to, cap, "%.*s", (int)(end - from), from);
}

void gits_read_progress(const char *output, FetchStatus *status)
{
	static const struct {
		const char *prefix;
		const char *phase;
	} phases[] = {
		{"remote: Enumerating", "preparing"}, {"remote: Counting", "preparing"},
		{"remote: Compressing", "preparing"}, {"Receiving objects", "downloading"},
		{"Unpacking objects", "downloading"}, {"Resolving deltas", "unpacking"},
		{"Updating files", "checking out"},
	};
	for (StrView rest = sv_fromc(output ? output : ""); !sv_empty(rest);) {
		StrView line = next_line(&rest);
		usize	i = 0, count = sizeof(phases) / sizeof(phases[0]);
		while (i < count && !sv_starts(line, sv_fromc(phases[i].prefix))) {
			i++;
		}
		if (i == count) {
			continue;
		}
		char text[160];
		snprintf(text, sizeof(text), "%.*s", (int)line.len, line.data);
		status->phase = phases[i].phase;
		status->percent = -1;
		status->rate[0] = '\0';
		const char *sign = strchr(text, '%');
		if (sign) {
			const char *digits = sign;
			while (digits > text && isdigit((unsigned char)digits[-1])) {
				digits--;
			}
			status->percent = (i32)strtol(digits, NULL, 10);
		}
		// "... (45/100), 1.20 MiB | 600.00 KiB/s, done."
		const char *size = strstr(text, "), ");
		const char *bar = size ? strstr(size, " | ") : NULL;
		if (!bar) {
			continue;
		}
		copy_word(status->size, sizeof(status->size), size + 3, bar);
		const char *rate = bar + 3;
		const char *end = strchr(rate, ',');
		copy_word(status->rate, sizeof(status->rate), rate, end ? end : rate + strlen(rate));
	}
}

static void watch_tick(Watch *w, const char *log)
{
	arena_scratch(a, 4096);
	char *output = NULL;
	Result r = fs_read_file(&a, log, &output);
	result_free(&r); // not created yet
	f64 now = time_ms();
	usize len = output ? strlen(output) : 0;
	if (len != w->seen) {
		w->seen = len;
		w->heard = now;
		gits_read_progress(output, &w->status);
	}
	w->status.ms = now - w->started;
	w->status.quiet_ms = now - w->heard;
	w->events->fetching(&w->status);
}

/* Runs git with `argv`, its output written to `log`; the exit code in *out_code.
 * `env` is set for it; with `watch`, the caller is told how it is going. */
static Result spawn_git(
	const char *const *argv, const char *log, const char *const *env, Watch *watch, i32 *out_code
) {
	/* A git hook exports these to name its own repository. They override -C, so a
	 * fetch would check the dependency out over the user's HEAD. */
	static const char *const repository[] = {
		"GIT_DIR",
		"GIT_WORK_TREE",
		"GIT_INDEX_FILE",
		"GIT_OBJECT_DIRECTORY",
		"GIT_COMMON_DIR",
		"GIT_NAMESPACE",
		NULL,
	};
	ProcSpec spec = {.argv = argv, .env = env, .out_path = log, .unset = repository};
	i32 pid = 0, done = 0;
	ProcExit exit = {0};
	Try(proc_spawn(&spec, &pid));
	if (!watch) {
		Try(proc_wait(pid, &done, &exit));
	}
	while (watch && !done) {
		Try(proc_check(pid, &done, &exit));
		watch_tick(watch, log);
		if (!done) {
			proc_sleep_ms(80);
		}
	}
	*out_code = exit.signaled ? 128 + exit.signal : exit.code;
	return Ok(NULL);
}

// Whether git failed because it was not allowed to ask for something.
static bool needs_prompt(const char *log)
{
	static const char *const signs[] = {
		"terminal prompts disabled",
		"could not read Username",
		"could not read Password",
		"Permission denied (",
		"Host key verification failed",
		"Authentication failed",
		NULL,
	};
	arena_scratch(a, 4096);
	char *output = NULL;
	Result r = fs_read_file(&a, log, &output);
	result_free(&r);
	for (const char *const *s = signs; output && *s; ++s) {
		if (strstr(output, *s)) {
			return true;
		}
	}
	return false;
}

/* spawn_git, in a way fit for a view that redraws. A password or host question
 * would be drawn over, so git is first kept from asking; when it had to, the
 * view comes down and it runs again as if nobody watched. */
static Result run_git(const char *const *argv, const char *log, Watch *watch, i32 *out_code)
{
	if (!watch) {
		return spawn_git(argv, log, NULL, NULL, out_code);
	}
	static const char *const quiet[] = {
		"LC_ALL=C", // its progress is read
		"GIT_TERMINAL_PROMPT=0",
		"SSH_ASKPASS=false",
		"SSH_ASKPASS_REQUIRE=force",
		NULL,
	};
	Try(spawn_git(argv, log, quiet, watch, out_code));
	if (*out_code == 0 || !needs_prompt(log)) {
		return Ok(NULL);
	}
	events_end_fetches(watch->events);
	return spawn_git(argv, log, NULL, NULL, out_code);
}

// A watch of `name`, or NULL when the caller does not draw fetches as they go.
static Watch *watch_start(
	Watch *w, const BuildEvents *events, const char *name, const char *rev, const char *url,
	const char *phase
) {
	if (!events || !events->fetching) {
		return NULL;
	}
	*w = (Watch){
		.events	 = events,
		.status	 = {.name = name, .rev = rev, .url = url, .phase = phase, .percent = -1},
		.started = time_ms(),
	};
	w->heard = w->started;
	events->fetching(&w->status);
	return w;
}

// A url, rev or commit git cannot misread: no whitespace, which would split a
// nour.lock line, and no leading '-', which git would take for an option.
static bool plain_value(const char *s)
{
	if (s[0] == '-') {
		return false;
	}
	for (; *s; ++s) {
		if (isspace((unsigned char)*s)) {
			return false;
		}
	}
	return true;
}

const char *gits_url_key(Arena *a, const char *url)
{
	StrView s = sv_fromc(url ? url : "");
	while (sv_ends(s, SV("/"))) {
		s = sv_sub(s, 0, s.len - 1);
	}
	if (sv_ends(s, SV(".git"))) {
		s = sv_sub(s, 0, s.len - 4);
	}
	return rnstr_sv_dup(a, s);
}

// Whether `tag` is a version: numbers joined by dots, with an optional leading 'v'.
static bool is_version_tag(const char *tag)
{
	const char *p = tag + (*tag == 'v');
	for (;;) {
		if (!isdigit((u8)*p)) {
			return false;
		}
		while (isdigit((u8)*p)) {
			p++;
		}
		if (*p != '.') {
			return !*p;
		}
		p++;
	}
}

// Whether version tag `a` is later than `b`, number by number.
static bool later(const char *a, const char *b)
{
	a += *a == 'v';
	b += *b == 'v';
	while (*a || *b) {
		char *a_end = (char *)a, *b_end = (char *)b;
		unsigned long x = *a ? strtoul(a, &a_end, 10) : 0;
		unsigned long y = *b ? strtoul(b, &b_end, 10) : 0;
		if (x != y) {
			return x > y;
		}
		a = a_end + (*a_end == '.');
		b = b_end + (*b_end == '.');
	}
	return false;
}

// What `git ls-remote <option> <url> [<ref>]` prints.
static Result ls_remote(
	Arena *a, const char *project_dir, const char *url, const char *option, const char *ref,
	Watch *watch, char **out
) {
	const char *git = fs_find_program(a, "git");
	if (!git) {
		return Err(ERR_GIT_NOT_FOUND, url);
	}
	Try(fs_create_dir(rnstr_path(a, project_dir, ".nour", NULL)));
	Try(fs_create_dir(deps_dir(a, project_dir)));
	const char *log = fs_temp_path(a, rnstr_path(a, deps_dir(a, project_dir), "ls-remote", NULL));
	const char *const argv[] = {git, "ls-remote", option, url, ref, NULL};
	i32 code = 0;
	Try(run_git(argv, log, watch, &code));
	*out		= NULL;
	Result read = fs_read_file(a, log, out);
	result_free(&read); // git printed nothing
	read = fs_remove_file(log);
	result_free(&read);
	if (code != 0) {
		return Err(ERR_ADD_UNREACHABLE, url, git_reason(a, *out));
	}
	return Ok(NULL);
}

Result gits_newest_rev(
	Arena *a, const char *project_dir, const char *url, const char *name, const BuildEvents *events,
	const char **out
) {
	Watch storage;
	Watch *watch = watch_start(&storage, events, name, "", url, "finding versions");
	*out		 = NULL;
	char *text = NULL;
	Try(ls_remote(a, project_dir, url, "--tags", NULL, watch, &text));
	static const StrView TAGS = {"refs/tags/", 10};
	for (StrView rest = sv_fromc(text ? text : ""); !sv_empty(rest);) {
		StrView line, sha, ref;
		sv_split(rest, '\n', &line, &rest);
		if (!sv_split(line, '\t', &sha, &ref) || !sv_starts(ref, TAGS)) {
			continue;
		}
		const char *tag = rnstr_sv_dup(a, sv_sub(ref, TAGS.len, ref.len - TAGS.len));
		if (is_version_tag(tag) && (!*out || later(tag, *out))) {
			*out = tag;
		}
	}
	if (*out) {
		return Ok(NULL);
	}

	// No versions: the branch HEAD points at, from "ref: refs/heads/main\tHEAD".
	Try(ls_remote(a, project_dir, url, "--symref", "HEAD", watch, &text));
	static const StrView HEADS = {"ref: refs/heads/", 16};
	for (StrView rest = sv_fromc(text ? text : ""); !sv_empty(rest);) {
		StrView line, ref, name;
		sv_split(rest, '\n', &line, &rest);
		if (sv_starts(line, HEADS) && sv_split(line, '\t', &ref, &name)) {
			*out = rnstr_sv_dup(a, sv_sub(ref, HEADS.len, ref.len - HEADS.len));
			return Ok(NULL);
		}
	}
	return Err(ERR_ADD_NO_REV, url);
}

// The commit a checkout is at, read from its detached HEAD without running git; NULL when none.
static const char *checkout_commit(Arena *a, const char *dir)
{
	char *text = NULL;
	Result r = fs_read_file(a, rnstr_path(a, dir, ".git", "HEAD", NULL), &text);
	result_free(&r);
	StrView head = sv_trim(sv_fromc(r.ok ? text : ""));
	return sv_empty(head) || sv_starts(head, SV("ref:")) ? NULL : rnstr_sv_dup(a, head);
}

/* Fetches `what`, a rev or commit of `g`, into `dir` through a temporary
 * directory, so a fetch that fails leaves the old checkout, or nothing, behind. */
static Result fetch_into(
	Arena *a, const char *git, const Git *g, const char *what, const char *dir, Watch *watch,
	u64 *out_bytes, const char **out_error
) {
	*out_error		= NULL;
	const char *tmp = fs_temp_path(a, dir);
	const char *log = rnstr_sprintf(a, "%s.log", tmp);
	Result r = fs_remove_dir(tmp);
	result_free(&r); // nothing left from an earlier run

	// Progress when someone reads it, silence otherwise.
	const char *talk = watch ? "--progress" : "-q";
	const char *const steps[][12] = {
		{git, "init", "-q", tmp, NULL},
		{git, "-C", tmp, "fetch", talk, "--depth", "1", g->url, what, NULL},
		{git, "-C", tmp, "-c", "advice.detachedHead=false", "checkout", talk, "--detach",
		 "FETCH_HEAD", NULL},
	};
	i32 code = 0;
	for (usize i = 0; i < sizeof(steps) / sizeof(steps[0]) && code == 0; ++i) {
		if (watch && i == 2) {
			watch->status.phase = "checking out";
			watch->status.percent = -1;
			watch->status.rate[0] = '\0';
		}
		Try(run_git(steps[i], log, i ? watch : NULL, &code));
	}
	char *output = NULL;
	r = fs_read_file(a, log, &output);
	result_free(&r); // git printed nothing
	r = fs_remove_file(log);
	result_free(&r);
	if (code != 0) {
		r = fs_remove_dir(tmp);
		result_free(&r);
		const char *why = git_reason(a, output);
		*out_error		= why[0] ? why : rnstr_sprintf(a, "git exited with status %d", code);
		return Ok(NULL);
	}
	*out_bytes = fs_tree_size(rnstr_path(a, tmp, ".git", "objects", NULL));
	Try(fs_remove_dir(dir));
	return fs_rename(tmp, dir);
}

/* Makes the checkout of `g` hold `want`, the locked commit, or its rev when
 * nothing is locked. A checkout already at `want` is used with no network. */
static Result fetch(
	Arena *a, const char *project_dir, const Git *g, const char *want, const BuildEvents *events,
	const char **out_commit
) {
	const char *dir = rnstr_path(a, project_dir, gits_dir(a, g->name), NULL);
	const char *at = checkout_commit(a, dir);
	if (want && at && strcmp(at, want) == 0) {
		*out_commit = want;
		return Ok(NULL);
	}
	if (!g->url || !g->url[0] || !g->rev || !g->rev[0]) {
		return Err(ERR_GIT_INCOMPLETE, g->name);
	}
	if (!plain_value(g->url)) {
		return Err(ERR_GIT_BAD_VALUE, g->name, "url", g->url);
	}
	if (!plain_value(g->rev)) {
		return Err(ERR_GIT_BAD_VALUE, g->name, "rev", g->rev);
	}
	// Looked up before the fetch line is drawn, so a missing git leaves no line running.
	const char *git = fs_find_program(a, "git");
	if (!git) {
		return Err(ERR_GIT_NOT_FOUND, g->name);
	}
	Try(fs_create_dir(deps_dir(a, project_dir)));

	if (events && events->fetch_begin) {
		events->fetch_begin(g->name, g->rev);
	}
	f64 start = time_ms();
	const char *what = want ? want : g->rev;
	const char *error = NULL;
	Watch storage;
	Watch *watch = watch_start(&storage, events, g->name, g->rev, g->url, "connecting");
	u64 bytes = 0;
	Try(fetch_into(a, git, g, what, dir, watch, &bytes, &error));
	*out_commit = error ? NULL : checkout_commit(a, dir);
	if (!error && !*out_commit) {
		error = "no commit was checked out";
	}
	if (events && events->fetch_end) {
		events->fetch_end(&(FetchEnd){g->name, g->rev, !error, bytes, time_ms() - start});
	}
	if (error) {
		return Err(ERR_GIT_FETCH, g->name, g->url, what, error);
	}
	return Ok(NULL);
}

/* ─── nour.lock ─── */

static const char LOCK_HEADER[] = "# Generated by nour. Do not edit.\n";

static bool is_hex(const char *s)
{
	for (; *s; ++s) {
		if (!isxdigit((unsigned char)*s)) {
			return false;
		}
	}
	return true;
}

Result gits_lock_parse(Arena *a, const char *text, GitLock *out)
{
	*out		= (GitLock){0};
	i32 line_no = 0;
	for (StrView rest = sv_fromc(text ? text : ""); !sv_empty(rest);) {
		StrView line;
		sv_split(rest, '\n', &line, &rest);
		line_no++;
		line = sv_trim(line);
		if (sv_empty(line) || line.data[0] == '#') {
			continue;
		}
		const char *words[5] = {0};
		usize n = 0;
		for (StrView w = line; !sv_empty(w = sv_trim(w));) {
			usize len = 0;
			while (len < w.len && w.data[len] != ' ' && w.data[len] != '\t') {
				len++;
			}
			if (n < 5) {
				words[n] = rnstr_sv_dup(a, sv_new(w.data, len));
			}
			n++;
			w = sv_sub(w, len, w.len - len);
		}
		if (n != 4 || !is_hex(words[3])) {
			return Err(ERR_GIT_LOCK_LINE, line_no);
		}
		gits_lock_set(a, out, &(GitLockEntry){words[0], words[1], words[2], words[3]});
	}
	return Ok(NULL);
}

GitLockEntry *gits_lock_find(const GitLock *lock, const char *name)
{
	for (usize i = 0; i < lock->count; ++i) {
		if (strcmp(lock->items[i].name, name) == 0) {
			return &lock->items[i];
		}
	}
	return NULL;
}

void gits_lock_set(Arena *a, GitLock *lock, const GitLockEntry *entry)
{
	GitLockEntry *found = gits_lock_find(lock, entry->name);
	if (found) {
		*found = *entry;
		return;
	}
	if (lock->count == lock->cap) {
		lock->cap = lock->cap ? lock->cap * 2 : 8;
		GitLockEntry *grown = arena_alloc(a, lock->cap * sizeof(*grown));
		if (lock->count) {
			memcpy(grown, lock->items, lock->count * sizeof(*grown));
		}
		lock->items = grown;
	}
	lock->items[lock->count++] = *entry;
}

static i32 by_name(const void *l, const void *r)
{
	return strcmp(((const GitLockEntry *)l)->name, ((const GitLockEntry *)r)->name);
}

const char *gits_lock_format(Arena *a, const GitLock *lock)
{
	GitLockEntry *sorted = arena_alloc(a, (lock->count ? lock->count : 1) * sizeof(*sorted));
	if (lock->count) {
		memcpy(sorted, lock->items, lock->count * sizeof(*sorted));
		qsort(sorted, lock->count, sizeof(*sorted), by_name);
	}
	strbuf_open(a);
	strbuf_append(a, LOCK_HEADER);
	for (usize i = 0; i < lock->count; ++i) {
		const GitLockEntry *e = &sorted[i];
		strbuf_printf(a, "%s %s %s %s\n", e->name, e->url, e->rev, e->commit);
	}
	return strbuf_finish(a);
}

// Whether `name` is a Git of `proj`, or was fetched on behalf of one.
static bool declared(const Project *proj, const char *name)
{
	usize n = strcspn(name, "/");
	for (Git **g = proj->gits; g && *g; ++g) {
		if (strncmp((*g)->name, name, n) == 0 && !(*g)->name[n]) {
			return true;
		}
	}
	return false;
}

/* Writes `lock` when it changed from `old`, without the lines of Gits the
 * manifest no longer declares; with no line left, removes the file. */
static Result
write_lock(Arena *a, const Project *proj, const char *path, const char *old, GitLock *lock)
{
	usize kept = 0;
	for (usize i = 0; i < lock->count; ++i) {
		if (declared(proj, lock->items[i].name)) {
			lock->items[kept++] = lock->items[i];
		}
	}
	lock->count = kept;
	if (!kept) {
		return old[0] ? fs_remove_file(path) : Ok(NULL);
	}
	const char *text = gits_lock_format(a, lock);
	return strcmp(text, old) == 0 ? Ok(NULL) : fs_write_file_atomic(a, path, text);
}

/* Locks the Gits fetched before `failed`, whose checkouts were already
 * replaced, so the next build does not fetch them again; returns `failed`. */
static Result keep_fetched(
	Arena *a, const Project *proj, const char *path, const char *old, GitLock *lock, Result failed
) {
	Result r = write_lock(a, proj, path, old, lock);
	result_free(&r); // the fetch error is the one to report
	return failed;
}

/* `path` under `base`, unless it is absolute or there already: a build inside a
 * build, as for {exe:}, meets the same library again. */
const char *gits_rebase(Arena *a, const char *base, const char *path)
{
	usize n = strlen(base);
	if (path[0] == '/' || (strncmp(path, base, n) == 0 && path[n] == '/')) {
		return path;
	}
	return rnstr_path(a, base, path, NULL);
}

// `paths` with each relative one under `base`; NULL stays NULL.
const char **gits_rebase_all(Arena *a, const char *base, const char **paths)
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
		out[i] = gits_rebase(a, base, paths[i]);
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

// Drops every `<parent>/...` line.
static void drop_nested(GitLock *lock, const char *parent)
{
	usize n = strlen(parent), kept = 0;
	for (usize i = 0; i < lock->count; ++i) {
		const char *name = lock->items[i].name;
		if (strncmp(name, parent, n) != 0 || name[n] != '/') {
			lock->items[kept++] = lock->items[i];
		}
	}
	lock->count = kept;
}

// nour.lock as it is on disk: `*old` is its text, "" when there is none.
static Result
read_lock(Arena *a, const char *project_dir, const char **path, const char **old, GitLock *lock)
{
	*path		= rnstr_path(a, project_dir, "nour.lock", NULL);
	char *text = NULL;
	Result read = fs_read_file(a, *path, &text);
	result_free(&read); // no lock yet
	*old = read.ok ? text : "";
	return gits_lock_parse(a, *old, lock);
}

/* Checks `g` out under `name` at its locked commit, or at its rev when the line
 * is missing or stale, and records the commit in `lock`. */
static Result checkout_locked(
	Arena *a, const char *project_dir, const Git *g, const char *name, GitLock *lock,
	const BuildEvents *events
) {
	Git named = {name, g->url, g->rev};
	const GitLockEntry *entry = gits_lock_find(lock, name);
	// A lock line for another url or rev is stale: the manifest was edited.
	bool current = entry && g->url && g->rev && strcmp(entry->url, g->url) == 0 &&
				   strcmp(entry->rev, g->rev) == 0;
	const char *commit = NULL;
	Try(fetch(a, project_dir, &named, current ? entry->commit : NULL, events, &commit));
	gits_lock_set(a, lock, &(GitLockEntry){name, g->url, g->rev, commit});
	return Ok(NULL);
}

Result gits_checkout(
	Arena *a, const Project *proj, const char *project_dir, const Git *g, const char *name,
	const BuildEvents *events, const char **out_dir
) {
	const char *lock_path, *old;
	GitLock lock = {0};
	Try(read_lock(a, project_dir, &lock_path, &old, &lock));
	Try(checkout_locked(a, project_dir, g, name, &lock, events));
	*out_dir = gits_dir(a, name);
	return write_lock(a, proj, lock_path, old, &lock);
}

Result gits_keep(Arena *a, const char *project_dir, const Git *g)
{
	const char *dir = rnstr_path(a, project_dir, gits_dir(a, g->name), NULL);
	const char *commit = checkout_commit(a, dir);
	if (!commit) {
		return Ok(NULL);
	}
	const char *lock_path, *old;
	GitLock lock = {0};
	Try(read_lock(a, project_dir, &lock_path, &old, &lock));
	gits_lock_set(a, &lock, &(GitLockEntry){g->name, g->url, g->rev, commit});
	return fs_write_file_atomic(a, lock_path, gits_lock_format(a, &lock));
}

Result gits_prune(
	Arena *a, const Project *proj, const char *project_dir, const char *parent, Git *const *gits
) {
	const char *lock_path, *old;
	GitLock lock = {0};
	Try(read_lock(a, project_dir, &lock_path, &old, &lock));
	usize n = strlen(parent), kept = 0;
	for (usize i = 0; i < lock.count; ++i) {
		const char *name = lock.items[i].name;
		bool keep = strncmp(name, parent, n) != 0 || name[n] != '/';
		for (Git *const *g = gits; !keep && g && *g; ++g) {
			usize len = strlen((*g)->name);
			keep = strncmp(name + n + 1, (*g)->name, len) == 0 &&
				   (!name[n + 1 + len] || name[n + 1 + len] == '/');
		}
		if (keep) {
			lock.items[kept++] = lock.items[i];
		}
	}
	lock.count = kept;
	return write_lock(a, proj, lock_path, old, &lock);
}

Result gits_forget(Arena *a, const Project *proj, const char *project_dir, const char *name)
{
	const char *lock_path, *old;
	GitLock lock = {0};
	Try(read_lock(a, project_dir, &lock_path, &old, &lock));
	usize kept = 0;
	for (usize i = 0; i < lock.count; ++i) {
		if (strcmp(lock.items[i].name, name) != 0) {
			lock.items[kept++] = lock.items[i];
		}
	}
	lock.count = kept;
	return write_lock(a, proj, lock_path, old, &lock);
}

Result gits_locked_rev(Arena *a, const char *project_dir, const char *url, const char **out)
{
	*out = NULL;
	const char *lock_path, *old;
	GitLock lock = {0};
	Try(read_lock(a, project_dir, &lock_path, &old, &lock));
	const char *key = gits_url_key(a, url);
	for (usize i = 0; i < lock.count; ++i) {
		if (strcmp(gits_url_key(a, lock.items[i].url), key) == 0) {
			*out = lock.items[i].rev;
			break;
		}
	}
	return Ok(NULL);
}

void gits_queue(
	const char *project_dir, const Git *const *gits, usize count, const BuildEvents *events
) {
	if (!events || !events->fetch_queued) {
		return;
	}
	arena_scratch(a, 4096);
	const char *lock_path, *old;
	GitLock lock = {0};
	Result r = read_lock(&a, project_dir, &lock_path, &old, &lock);
	if (!r.ok) {
		result_free(&r); // the fetch will report it
		return;
	}
	for (usize i = 0; i < count; ++i) {
		const Git *g = gits[i];
		usize seen = 0;
		while (seen < i && gits[seen] != g) {
			seen++;
		}
		if (seen < i || !g->name || !g->url || !g->rev) {
			continue;
		}
		const GitLockEntry *e = gits_lock_find(&lock, g->name);
		const char *dir = rnstr_path(&a, project_dir, gits_dir(&a, g->name), NULL);
		const char *at = checkout_commit(&a, dir);
		if (!e || !at || strcmp(e->commit, at) != 0 || strcmp(e->url, g->url) != 0 ||
			strcmp(e->rev, g->rev) != 0) {
			events->fetch_queued(g->name, g->rev);
		}
	}
}

Result gits_prepare(
	Arena *a, const Project *proj, const char *project_dir, Target **targets, usize count,
	const BuildEvents *events, GitPaths *paths
) {
	const char *lock_path, *old;
	GitLock lock = {0};
	Try(read_lock(a, project_dir, &lock_path, &old, &lock));

	const Git **wanted = arena_alloc(a, (count ? count : 1) * sizeof(*wanted));
	usize num_wanted = 0;
	for (usize i = 0; i < count; ++i) {
		Library *lib = targets[i]->kind == T_LIBRARY ? (Library *)targets[i] : NULL;
		if (lib && lib->from && !rebased_already(paths, lib)) {
			wanted[num_wanted++] = lib->from;
		}
	}
	gits_queue(project_dir, wanted, num_wanted, events);

	for (usize i = 0; i < count; ++i) {
		Library *lib = targets[i]->kind == T_LIBRARY ? (Library *)targets[i] : NULL;
		if (!lib || !lib->from || rebased_already(paths, lib)) {
			continue;
		}
		if (lib->mods && lib->mods[0]) {
			return Err(ERR_GIT_FROM_MODS, lib->name);
		}
		const Git *g = lib->from;
		Result r = checkout_locked(a, project_dir, g, g->name, &lock, events);
		if (!r.ok) {
			return keep_fetched(a, proj, lock_path, old, &lock, r);
		}

		remember(a, paths, lib);
		// Relative to the project, like every other path, so the rest of the build is unchanged.
		const char *base = gits_dir(a, g->name);
		lib->sources = gits_rebase_all(a, base, lib->sources);
		lib->includes = gits_rebase_all(a, base, lib->includes);
		lib->public_includes = gits_rebase_all(a, base, lib->public_includes);
		if (lib->path) {
			lib->path = gits_rebase(a, base, lib->path);
		}
	}
	return write_lock(a, proj, lock_path, old, &lock);
}

// "a, b" for every Git `proj` declares, or "none".
static const char *declared_names(Arena *a, const Project *proj)
{
	const char *names = "";
	for (Git **g = proj->gits; g && *g; ++g) {
		names = rnstr_sprintf(a, "%s%s%s", names, names[0] ? ", " : "", (*g)->name);
	}
	return names[0] ? names : "none";
}

Result gits_update(
	const Project *proj, const char *project_dir, const char *name, const BuildEvents *events
) {
	arena_scratch(a, 4096);
	bool found = !name;
	for (Git **g = proj->gits; g && *g && !found; ++g) {
		found = strcmp((*g)->name, name) == 0;
	}
	if (!found) {
		return Err(ERR_GIT_UNKNOWN, name, declared_names(&a, proj));
	}

	const char *lock_path, *old;
	GitLock lock = {0};
	Try(read_lock(&a, project_dir, &lock_path, &old, &lock));
	for (Git **g = proj->gits; g && *g; ++g) {
		if ((!name || strcmp((*g)->name, name) == 0) && events && events->fetch_queued &&
			(*g)->rev) {
			events->fetch_queued((*g)->name, (*g)->rev);
		}
	}
	defer(events_end_fetches, events);
	for (Git **g = proj->gits; g && *g; ++g) {
		if (name && strcmp((*g)->name, name) != 0) {
			continue;
		}
		const char *commit = NULL;
		Result r = fetch(&a, project_dir, *g, NULL, events, &commit);
		if (!r.ok) {
			return keep_fetched(&a, proj, lock_path, old, &lock, r);
		}
		gits_lock_set(&a, &lock, &(GitLockEntry){(*g)->name, (*g)->url, (*g)->rev, commit});
		// What it fetches for its own manifest moves with it, at the next build.
		drop_nested(&lock, (*g)->name);
	}
	return write_lock(&a, proj, lock_path, old, &lock);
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
