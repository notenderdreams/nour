#pragma once

#include "events.h"
#include "arena.h"
#include "types.h"

/* Content-addressed store under .nour/cache/<profile>/<kind>-<target>/. An
 * artifact's name carries the hash of its inputs, so an entry that exists is
 * current. Nothing records staleness. */

typedef enum {
	CACHE_EXECUTABLE,
	CACHE_LIBRARY,
	CACHE_TEST,
} CacheKind;

typedef struct {
	const char *cc; // compiler command as configured
	const char *ar; // archiver command; NULL for `ar`
	const char *std; // what C sources are compiled as; NULL for the compiler's own
	const char *compiler_id; // from cache_compiler_id
	const char *project_dir; // absolute
	const char *profile;
	CacheKind	kind;
	const char *target;
} CacheScope;

// Build the editor command when object and depfile are both NULL.
Result cache_compile_command(
	Arena *a, const CacheScope *scope, const char *src, const char *flags, const char *object,
	const char *depfile
);

// Hash of the compiler command and its `--version` output.
Result cache_compiler_id(Arena *a, const char *cc, const char **out_id);

typedef struct {
	const char **objects; // a stored object per source
	const char **depfiles; // the dependency record of each
	usize		 count;
	usize		 reused; // how many of them were already stored
} CachedObjects;

typedef struct CompileJob CompileJob;

/* Compiles gathered from any number of targets and run together, so the job
 * limit holds for the whole build. Start one with `{.jobs = ..., .events = ...}`. */
typedef struct {
	u32				   jobs; // compiles at once; 0 uses every CPU
	bool			   keep_going; // after a failure, start the rest anyway
	const BuildEvents *events; // may be NULL
	CompileJob		  *items;
	usize			   count;
	usize			   cap;
	usize			   sources; // every source looked up, for progress
	usize			   reused;
} CompilePool;

/* Yields a stored object for each source. Those not stored yet are queued in
 * `pool`, and their entries of `out` are filled when it runs. `scope` and `out`
 * must outlive the pool's run, and so must what `a` holds. */
Result cache_find_objects(
	Arena *a, const CacheScope *scope, const char *flags, const char **srcs, usize count,
	CompilePool *pool, CachedObjects *out
);

/* Compiles everything queued, up to the pool's `jobs` at a time. After a
 * failure nothing new starts, the running compiles finish and are stored, and
 * the first failure is returned. With `keep_going` the rest start anyway, so every
 * compile that can succeed is stored, and the failure says how many did not. */
Result cache_compile(Arena *a, CompilePool *pool);

typedef struct {
	const char *entry; // the stored file
	const char *symbols; // optional MSVC symbol file or marker
	bool		reused; // it existed, and the output link already pointed at it
} CachedArtifact;

/* Points `out_path` at a stored static archive of `objects`, creating it only
 * when none with exactly these members exists. */
Result cache_archive(
	Arena *a, const CacheScope *scope, const char *archive_name, const CachedObjects *objects,
	const char *out_path, CachedArtifact *out
);

typedef enum {
	LINK_EXECUTABLE,
	LINK_SHARED,
} LinkKind;

typedef struct {
	LinkKind			 kind;
	bool				 debug_symbols; // built-in MSVC debug profile
	const char			*out_name; // file name of the output, e.g. "app" or "libx.so"
	const char			*driver_args; // options for the compiler driver, e.g. "-shared"
	const char			*flags; // compile flags, which the driver also sees when linking
	const char			*args; // ldflags and dependency arguments, placed after the objects
	const CachedObjects *objects;
	const char		   **ldflags; // every ldflag in `args`, to hash the files they name
	usize				 num_ldflags;
	const char		   **dep_outputs; // output links of every library linked against
	usize				 num_dep_outputs;
	const char		   **prebuilt; // prebuilt library files linked against, hashed by content
	usize				 num_prebuilt;
} LinkJob;

/* Points `out_path` at a stored executable or shared library, linking only when
 * none was built from exactly these inputs. */
Result cache_link(
	Arena *a, const CacheScope *scope, const LinkJob *job, const char *out_path, CachedArtifact *out
);

/* Records what a successful build of the target used. Only `cache_gc` reads
 * this; it never decides what needs rebuilding. A Test has one artifact per
 * test file. */
Result cache_commit(
	Arena *a, const CacheScope *scope, const CachedObjects *objects,
	const CachedArtifact *artifacts, usize num_artifacts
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
 * record are left alone. Fails while a build is running. */
Result cache_gc(const char *project_dir, usize *out_removed);
// Whether `name` in the cache is a profile of this machine's builds, not a toolchain.
bool cache_is_profile(const char *project_dir, const char *name);

/* The cmake() and vcpkg() installs `toolchain` built, as paths under `project_dir`. An
 * install made before Nour recorded its Toolchain is not listed. */
Result cache_installs_of(
	Arena *a, const char *project_dir, const char *toolchain, const char ***out, usize *count
);
