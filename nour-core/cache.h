#pragma once

#include "arena.h"
#include "types.h"

/* Content-addressed object store under .nour/cache/<profile>/<kind>-<target>/.
 * An artifact's name carries the hash of its inputs, so an entry that exists is
 * current. Nothing records staleness. */

typedef struct {
	const char *cc; // compiler command as configured
	const char *compiler_id; // from cache_compiler_id
	const char *project_dir; // absolute
	const char *profile;
	const char *kind; // "exe" or "lib"
	const char *target;
} CacheScope;

// Hash of the compiler command and its `--version` output.
Result cache_compiler_id(Arena *a, const char *cc, const char **out_id);

// Yields a stored object for each source, compiling only those whose key is
// missing. `out_objs` and `out_deps` (its dependency record) receive `count`
// paths; `out_reused` the number of hits.
Result cache_objects(
	Arena *a, const CacheScope *scope, const char *flags, const char **srcs, usize count,
	const char **out_objs, const char **out_deps, usize *out_reused
);

/* Points `out_path` at a stored static archive of `objs`, creating it only when
 * no archive of exactly these members exists. `out_entry` is the stored file. */
Result cache_archive(
	Arena *a, const CacheScope *scope, const char *archive_name, const char **objs, usize count,
	const char *out_path, bool *out_reused, const char **out_entry
);

typedef struct {
	const char	*out_name; // file name of the output, e.g. "app" or "libx.so"
	const char	*mode; // extra driver options, e.g. " -shared"
	const char	*flags; // compile flags, which the driver also sees when linking
	const char **objs;
	usize		 num_objs;
	const char	*args; // ldflags and dependency arguments, placed after the objects
	const char **ldflags; // the target's and propagated ldflags, to hash named files
	usize		 num_ldflags;
	const char **dep_outputs; // output links of every library linked against
	usize		 num_dep_outputs;
} LinkJob;

/* Points `out_path` at a stored executable or shared library, linking only when
 * none was built from exactly these inputs. */
Result cache_link(
	Arena *a, const CacheScope *scope, const LinkJob *job, const char *out_path, bool *out_reused,
	const char **out_entry
);

/* Records what a successful build of the target used: its objects, their
 * dependency records and the final artifact. Only `cache_gc` reads this; it
 * never decides what needs rebuilding. */
Result cache_commit(
	Arena *a, const CacheScope *scope, const char **objs, const char **deps, usize count,
	const char *artifact
);

/* Builds hold this shared while they write to the cache; `cache_gc` takes it
 * exclusively, so it never deletes what a running build has stored but not yet
 * recorded. Release by letting a `CacheLock` go out of scope. */
typedef struct {
	i32 fd;
} CacheLock;

#define CACHE_LOCK_NONE ((CacheLock){.fd = -1})

Result cache_lock_build(const char *project_dir, CacheLock *out_lock);
void   cache_unlock(CacheLock *lock);

/* Deletes cache entries no target's last successful build used, temporary files
 * of dead processes, and the pre-cache object directory. Targets without a
 * record are left alone. Do not run it during a build. */
Result cache_gc(const char *project_dir, usize *out_removed);
