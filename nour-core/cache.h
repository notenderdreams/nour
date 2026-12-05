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
// missing. `out_objs` receives `count` paths; `out_reused` the number of hits.
Result cache_objects(
	Arena *a, const CacheScope *scope, const char *flags, const char **srcs, usize count,
	const char **out_objs, usize *out_reused
);

/* Points `out_path` at a stored static archive of `objs`, creating it only when
 * no archive of exactly these members exists. */
Result cache_archive(
	Arena *a, const CacheScope *scope, const char *archive_name, const char **objs, usize count,
	const char *out_path, bool *out_reused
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
	Arena *a, const CacheScope *scope, const LinkJob *job, const char *out_path, bool *out_reused
);
