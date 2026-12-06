#include "arena.h"
#include "cache_internal.h"
#include "fs.h"
#include "utils.h"

#include <stdlib.h>
#include <string.h>

#define LIVE_FILE "live"

/* The live list holds paths relative to the target's store directory, one per line. */

static const char *relative_to(const char *dir, const char *path)
{
	usize n = strlen(dir);
	return (strncmp(path, dir, n) == 0 && path[n] == '/') ? path + n + 1 : NULL;
}

static void append_live(Arena *a, const char *dir, const char *path)
{
	const char *rel = relative_to(dir, path);
	if (rel) {
		strbuf_printf(a, "%s\n", rel);
	}
}

Result cache_commit(
	Arena *a, const CacheScope *scope, const CachedObjects *objects,
	const CachedArtifact *artifacts, usize num_artifacts
) {
	const char *dir = cache_target_dir(a, scope);

	strbuf_open(a);
	for (usize i = 0; i < num_artifacts; ++i) {
		append_live(a, dir, artifacts[i].entry);
	}
	for (usize i = 0; i < objects->count; ++i) {
		append_live(a, dir, objects->objects[i]);
		append_live(a, dir, objects->depfiles[i]);
	}
	return fs_write_file_atomic(a, rnstr_path(a, dir, LIVE_FILE, NULL), strbuf_finish(a));
}

/* ─── gc ─── */

typedef struct {
	const char **paths; // sorted
	usize		 count;
	bool		 known; // false when the target has no list
} LiveList;

static int by_string(const void *x, const void *y)
{
	return strcmp(*(const char *const *)x, *(const char *const *)y);
}

static LiveList read_live(Arena *a, const char *dir)
{
	LiveList live = {0};

	char *text = NULL;
	Result read = fs_read_file(a, rnstr_path(a, dir, LIVE_FILE, NULL), &text);
	result_free(&read); // a missing list is expected, not an error
	if (!read.ok) {
		return live;
	}

	usize lines = 0;
	for (const char *c = text; *c; ++c) {
		lines += (*c == '\n');
	}
	live.known = true;
	live.paths = arena_alloc(a, (lines + 1) * sizeof(*live.paths));
	for (char *line = text, *end; (end = strchr(line, '\n')); line = end + 1) {
		*end					 = '\0';
		live.paths[live.count++] = line;
	}
	qsort(live.paths, live.count, sizeof(*live.paths), by_string);
	return live;
}

static bool is_live(const LiveList *live, const char *rel)
{
	return bsearch(&rel, live->paths, live->count, sizeof(*live->paths), by_string) != NULL;
}

static Result remove_counted(const char *path, usize *removed)
{
	Try(fs_remove_file(path));
	(*removed)++;
	return Ok(NULL);
}

static Result gc_target(Arena *a, const char *dir, usize *removed)
{
	static const char *const SUBDIRS[] = {"objects", "deps", "archives", "links", "shared"};

	// None: nothing is known to be unused, so only temporaries are swept.
	LiveList live = read_live(a, dir);

	const char **names = NULL;
	usize count = 0;
	Try(fs_list_dir(a, dir, &names, &count));
	for (usize i = 0; i < count; ++i) {
		if (fs_is_stale_temp(names[i])) {
			Try(remove_counted(rnstr_path(a, dir, names[i], NULL), removed));
		}
	}

	for (usize s = 0; s < sizeof(SUBDIRS) / sizeof(SUBDIRS[0]); ++s) {
		const char *sub = rnstr_path(a, dir, SUBDIRS[s], NULL);
		Try(fs_list_dir(a, sub, &names, &count));
		for (usize i = 0; i < count; ++i) {
			const char *rel = rnstr_path(a, SUBDIRS[s], names[i], NULL);
			bool stale = fs_is_temp(names[i]) ? fs_is_stale_temp(names[i]) :
													   (live.known && !is_live(&live, rel));
			if (stale) {
				Try(remove_counted(rnstr_path(a, sub, names[i], NULL), removed));
			}
		}
	}
	return Ok(NULL);
}

// Temporary files of dead processes anywhere below `dir`.
static Result sweep_temporaries(Arena *a, const char *dir, usize depth, usize *removed)
{
	const char **names = NULL;
	usize count = 0;
	Try(fs_list_dir(a, dir, &names, &count));
	for (usize i = 0; i < count; ++i) {
		const char *path = rnstr_path(a, dir, names[i], NULL);
		if (fs_dir_exists(path)) {
			if (depth > 0) {
				Try(sweep_temporaries(a, path, depth - 1, removed));
			}
		} else if (fs_is_stale_temp(names[i])) {
			Try(remove_counted(path, removed));
		}
	}
	return Ok(NULL);
}

Result cache_gc(const char *project_dir, usize *out_removed)
{
	arena_scratch(a, 16 * 1024);
	*out_removed = 0;

	// Nothing was ever built here: leave the directory as it is.
	const char *dot_nour = rnstr_path(&a, project_dir, ".nour", NULL);
	if (!fs_dir_exists(dot_nour)) {
		return Ok(NULL);
	}

	CacheLock lock __attribute__((cleanup(cache_unlock))) = CACHE_LOCK_NONE;
	Try(cache_lock_exclusive(project_dir, &lock));

	// Left by builds from before objects were stored in the cache.
	const char *legacy = rnstr_path(&a, dot_nour, "obj", NULL);
	if (fs_dir_exists(legacy)) {
		Try(fs_remove_dir(legacy));
		(*out_removed)++;
	}

	// <profile>/<target>/nour holds the generated headers.
	Try(sweep_temporaries(&a, rnstr_path(&a, dot_nour, "config", NULL), 3, out_removed));

	const char	*root = rnstr_path(&a, dot_nour, "cache", NULL);
	const char **profiles = NULL;
	usize num_profiles = 0;
	Try(fs_list_dir(&a, root, &profiles, &num_profiles));
	for (usize p = 0; p < num_profiles; ++p) {
		const char	*profile_dir = rnstr_path(&a, root, profiles[p], NULL);
		const char **targets = NULL;
		usize num_targets = 0;
		Try(fs_list_dir(&a, profile_dir, &targets, &num_targets));
		for (usize t = 0; t < num_targets; ++t) {
			const char *dir = rnstr_path(&a, profile_dir, targets[t], NULL);
			if (fs_dir_exists(dir)) {
				Try(gc_target(&a, dir, out_removed));
			}
		}
	}
	return Ok(NULL);
}
