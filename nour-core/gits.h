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

/* Fetches each Git that a Library among `targets` builds from into
 * <project_dir>/.nour/deps/<name>, unless it is there, then points those
 * Libraries' relative paths into it. A Library already in `paths` is left as it
 * is. The new paths live in `a`: put the old ones back with gits_restore before
 * `a` goes. */
Result gits_prepare(
	Arena *a, const char *project_dir, Target **targets, usize count, const BuildEvents *events,
	GitPaths *paths
);
void gits_restore(GitPaths *paths);
