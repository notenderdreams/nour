#pragma once

#include "arena.h"
#include "events.h"
#include "nour.h"
#include "types.h"

// A Library's path fields as the manifest wrote them, before a build pointed them at its Git.
typedef struct {
	Library		*lib;
	const char **sources;
	const char **includes;
	const char **public_includes;
	const char	*path;
} GitLibrary;

// Zero-initialized by the caller; one GitPaths may gather several gits_prepare calls.
typedef struct {
	GitLibrary *items;
	usize		count;
	usize		cap;
} GitPaths;

/* Checks out each Git that a Library among `targets` builds from in
 * <project_dir>/.nour/deps/<name>, at the commit nour.lock pins it to, then
 * points those Libraries' relative paths into it. A Git with no lock line, or
 * one for another url or rev, is fetched at its rev and its line rewritten.
 * Lines of Gits `proj` no longer declares are dropped. A Library already in
 * `paths` is left as it is. The new paths live in `a`: put the old ones back
 * with gits_restore before `a` goes. */
Result gits_prepare(
	Arena *a, const Project *proj, const char *project_dir, Target **targets, usize count,
	const BuildEvents *events, GitPaths *paths
);
void gits_restore(GitPaths *paths);

/* Checks `g` out as gits_prepare does, under the nour.lock name `name`: its own,
 * or `<parent>/<name>` for one fetched on behalf of another. `*out_dir` is the
 * checkout, relative to the project. */
Result gits_checkout(
	Arena *a, const Project *proj, const char *project_dir, const Git *g, const char *name,
	const BuildEvents *events, const char **out_dir
);
/* Locks `g` at the commit checked out for it, ahead of the manifest declaring
 * it, so what comes next need not fetch it again. A build drops the line if the
 * manifest never does. */
Result gits_keep(Arena *a, const char *project_dir, const Git *g);
// Drops the line of `name`.
Result gits_forget(Arena *a, const Project *proj, const char *project_dir, const char *name);
// `url` without a trailing '/' or ".git", so one repository has one spelling.
const char *gits_url_key(Arena *a, const char *url);
/* The highest version tag of the repository at `url`, such as "v1.10.0", or its
 * default branch when it has none. */
Result gits_newest_rev(
	Arena *a, const char *project_dir, const char *url, const char *name, const BuildEvents *events,
	const char **out
);
/* Tells `events` which of `gits` are about to be fetched: those whose checkout is
 * not at what nour.lock holds. */
void gits_queue(
	const char *project_dir, const Git *const *gits, usize count, const BuildEvents *events
);
// Updates `status` from what git printed while fetching.
void gits_read_progress(const char *output, FetchStatus *status);
/* The rev nour.lock holds for the repository at `url` under any name, such as
 * one another repository asked for; NULL when it holds none. */
Result gits_locked_rev(Arena *a, const char *project_dir, const char *url, const char **out);
// Where the Git locked as `name` is checked out, relative to the project.
const char *gits_dir(Arena *a, const char *name);
// `path` under `base`, unless it is absolute or there already.
const char	*gits_rebase(Arena *a, const char *base, const char *path);
const char **gits_rebase_all(Arena *a, const char *base, const char **paths);
// Drops the lines `<parent>/<name>` for names not among `gits`, which `parent` declares.
Result gits_prune(
	Arena *a, const Project *proj, const char *project_dir, const char *parent, Git *const *gits
);

/* Fetches every Git `proj` declares, or only the one named, at its rev again,
 * and rewrites their nour.lock lines with the commits it found. */
Result gits_update(
	const Project *proj, const char *project_dir, const char *name, const BuildEvents *events
);

// One line of nour.lock: `<name> <url> <rev> <commit>`.
typedef struct {
	const char *name;
	const char *url;
	const char *rev;
	const char *commit;
} GitLockEntry;

typedef struct {
	GitLockEntry *items;
	usize		  count;
	usize		  cap;
} GitLock;

// Blank lines and lines starting with '#' are skipped.
Result		  gits_lock_parse(Arena *a, const char *text, GitLock *out);
GitLockEntry *gits_lock_find(const GitLock *lock, const char *name);
// Adds `entry`, or replaces the one of its name.
void gits_lock_set(Arena *a, GitLock *lock, const GitLockEntry *entry);
// The file's text, sorted by name.
const char *gits_lock_format(Arena *a, const GitLock *lock);
