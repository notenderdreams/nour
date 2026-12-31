#include "arena.h"
#include "cache_internal.h"
#include "fs.h"
#include "str.h"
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
		if (artifacts[i].symbols) {
			append_live(a, dir, artifacts[i].symbols);
		}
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

static const char *const SUBDIRS[] = {"objects", "deps", "archives", "links", "shared"};

static Result gc_target(Arena *a, const char *dir, usize *removed)
{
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

// Whether `name` is shaped like a target's cache: <kind>-<target>, as cache_target_dir names it.
static bool is_kind_name(const char *name)
{
	return strncmp(name, "exe-", 4) == 0 || strncmp(name, "lib-", 4) == 0 ||
		   strncmp(name, "test-", 5) == 0;
}

/* Whether `dir` is one target's cache. A profile may be named like one, such as
 * `test-asan`, but holds targets' caches, which a target's cache never does. */
static bool is_target_cache(Arena *a, const char *dir)
{
	if (!is_kind_name(path_basename(dir))) {
		return false;
	}
	const char **names = NULL;
	usize count = 0;
	Result r = fs_list_dir(a, dir, &names, &count);
	result_free(&r); // unreadable: gc_target reports it
	for (usize i = 0; i < count; ++i) {
		if (is_kind_name(names[i]) && fs_dir_exists(rnstr_path(a, dir, names[i], NULL))) {
			return false;
		}
	}
	return true;
}

bool cache_is_profile(const char *project_dir, const char *name)
{
	arena_scratch(a, 16 * 1024);
	const char	*dir = rnstr_path(&a, project_dir, ".nour", "cache", name, NULL);
	const char **names = NULL;
	usize count = 0;
	Result r = fs_list_dir(&a, dir, &names, &count);
	result_free(&r); // no cache: no profile to protect
	for (usize i = 0; i < count; ++i) {
		const char *path = rnstr_path(&a, dir, names[i], NULL);
		if (fs_dir_exists(path) && is_target_cache(&a, path)) {
			return true;
		}
	}
	return false;
}

/* The targets' caches below `dir`: <profile>/<target> for this machine and
 * <toolchain>/<profile>/<target> for a toolchain, so one folder level may nest. */
static Result gc_caches(Arena *a, const char *dir, usize depth, usize *removed)
{
	const char **names = NULL;
	usize count = 0;
	Try(fs_list_dir(a, dir, &names, &count));
	for (usize i = 0; i < count; ++i) {
		const char *path = rnstr_path(a, dir, names[i], NULL);
		if (!fs_dir_exists(path)) {
			continue;
		}
		if (is_target_cache(a, path)) {
			Try(gc_target(a, path, removed));
		} else if (depth > 0) {
			Try(gc_caches(a, path, depth - 1, removed));
		}
	}
	return Ok(NULL);
}

// A cmake() install's directory name: the 32 hex characters of its key.
static bool is_cmake_key(const char *name)
{
	usize n = 0;
	for (; name[n]; ++n) {
		if (hex_value(name[n]) < 0) {
			return false;
		}
	}
	return n == 32;
}

/* Removes the installs of cmake() and vcpkg() Libraries that no build's live file names. Without a
 * live directory nothing is known to be unused, as for a target without a list. */
static Result gc_installs(Arena *a, const char *dot_nour, const char *kind, usize *removed)
{
	const char *dir = rnstr_path(a, dot_nour, kind, NULL);
	const char *live = rnstr_path(a, dir, CMAKE_LIVE_DIR, NULL);
	if (!fs_dir_exists(live)) {
		return Ok(NULL);
	}

	const char **files = NULL;
	usize num_files = 0;
	Try(fs_list_dir(a, live, &files, &num_files));
	const char **keys = arena_alloc(a, (num_files + 1) * sizeof(*keys));
	usize num_keys = 0;
	for (usize i = 0; i < num_files; ++i) {
		char *text = NULL;
		Result r = fs_read_file(a, rnstr_path(a, live, files[i], NULL), &text);
		result_free(&r); // gone since it was listed: it names nothing
		if (r.ok) {
			keys[num_keys++] = rnstr_sv_dup(a, sv_trim(sv_fromc(text)));
		}
	}

	const char **names = NULL;
	usize count = 0;
	Try(fs_list_dir(a, dir, &names, &count));
	for (usize i = 0; i < count; ++i) {
		bool used = false;
		for (usize k = 0; k < num_keys && !used; ++k) {
			used = strcmp(keys[k], names[i]) == 0;
		}
		const char *path = rnstr_path(a, dir, names[i], NULL);
		if (!used && is_cmake_key(names[i]) && fs_dir_exists(path)) {
			Try(fs_remove_dir(path));
			(*removed)++;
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

	// [<toolchain>/]<profile>/<target>/nour holds the generated headers.
	Try(sweep_temporaries(&a, rnstr_path(&a, dot_nour, "config", NULL), 4, out_removed));

	// A folder of profiles holds folders of targets; a toolchain adds one more level.
	Try(gc_caches(&a, rnstr_path(&a, dot_nour, "cache", NULL), 2, out_removed));
	Try(gc_installs(&a, dot_nour, "cmake", out_removed));
	return gc_installs(&a, dot_nour, "vcpkg", out_removed);
}

// Appends the installs in `dir` that `toolchain` built; `*cap` is what `*found` has room for.
static Result installs_in(
	Arena *a, const char *dir, const char *toolchain, const char ***found, usize *count, usize *cap
) {
	if (!fs_dir_exists(dir)) {
		return Ok(NULL);
	}
	const char **names = NULL;
	usize num = 0;
	Try(fs_list_dir(a, dir, &names, &num));
	for (usize i = 0; i < num; ++i) {
		const char *key_dir = rnstr_path(a, dir, names[i], NULL);
		char *mark = NULL;
		Result r = fs_read_file(a, rnstr_path(a, key_dir, TOOLCHAIN_MARK, NULL), &mark);
		result_free(&r); // `live`, or an install from before the mark: not known to be anyone's
		if (r.ok && strcmp(rnstr_sv_dup(a, sv_trim(sv_fromc(mark))), toolchain) == 0) {
			if (*count == *cap) {
				const char **grown = arena_alloc(a, 2 * *cap * sizeof(*grown));
				memcpy(grown, *found, *count * sizeof(*grown));
				*found = grown;
				*cap *= 2;
			}
			(*found)[(*count)++] = key_dir;
		}
	}
	return Ok(NULL);
}

Result cache_installs_of(
	Arena *a, const char *project_dir, const char *toolchain, const char ***out, usize *count
) {
	usize cap = 16;
	const char **found = arena_alloc(a, cap * sizeof(*found));
	*count			   = 0;
	Try(
		installs_in(a, rnstr_path(a, project_dir, CMAKE_DIR, NULL), toolchain, &found, count, &cap)
	);
	Try(
		installs_in(a, rnstr_path(a, project_dir, VCPKG_DIR, NULL), toolchain, &found, count, &cap)
	);
	*out = found;
	return Ok(NULL);
}
