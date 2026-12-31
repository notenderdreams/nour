#pragma once

#include "arena.h"
#include "nour.h"
#include "types.h"

typedef struct {
	Target **targets;
	usize	 count;
} DepPlan;

typedef struct {
	const char	  **public_includes;
	usize			num_includes;
	const char	  **public_defines;
	usize			num_defines;
	const Library **static_libs;
	usize			num_static_libs;
	const Library **shared_libs;
	usize			num_shared_libs;
	const char	  **ldflags;
	usize			num_ldflags;
	// pkg-config modules of the Libraries depended on, and of the Executables a Test tests.
	const char **system;
	usize		 num_system;
	// Executables a Test depends on directly: their code, minus root, goes into the Test.
	const Executable **tested_exes;
	usize			   num_tested_exes;
} DepTransitive;

/* A Library with no path, no sources and no module with sources: it builds nothing and joins
 * no link list, but its public flags and deps reach its dependents. */
bool deps_header_only(const Library *lib);

// How a Library reaches what depends on it.
typedef enum {
	LIB_LINK_NONE,
	LIB_LINK_STATIC,
	LIB_LINK_SHARED,
} LibLink;

/* A header-only Library is NONE. A built one goes by its type. A prebuilt one
 * by the name of its `path`: `.a` is static; `.so`, `.so.<version>` and `.dylib`
 * are shared; anything else is NONE. */
LibLink deps_lib_link(const Library *lib);

// Project targets and libraries reached through them or the supplied Tests, NULL-terminated.
void **deps_targets(Arena *a, const Project *proj, void **tests);

Result deps_resolve(const Project *proj, const char *target_name, Arena *a, DepPlan *out_plan);
// The targets a Test depends on, dependencies first. The Test itself is not in the plan.
Result deps_resolve_test(const Project *proj, const Test *test, Arena *a, DepPlan *out_plan);
Result deps_collect_transitive(
	const Project *proj, const Target *target, Arena *a, DepTransitive *out_trans
);

// What pkg-config says one module needs, split on whitespace. Both lists are NULL-terminated.
typedef struct {
	const char	*module;
	const char **cflags;
	const char **libs;
} SystemLib;

/* pkg-config's answers for one build, so each module is asked once. Set
 * `arena`, which holds the answers, and `work_dir`, where pkg-config's output
 * is kept while it runs; zero the rest. */
typedef struct {
	Arena	   *arena;
	const char *work_dir;
	const char *sysroot; // absolute, or NULL: pkg-config answers from it
	SystemLib  *items;
	usize		count;
	usize		cap;
} SystemLibs;

/* The flags of `module`, a system library `target` names. pkg-config runs
 * without a shell: $PKG_CONFIG when set (split into words, so it may carry
 * arguments), else `pkg-config` from PATH. */
Result
deps_system_lib(SystemLibs *libs, const char *target, const char *module, const SystemLib **out);

// `text` as a shell would split it: backslash escapes, single and double quotes. NULL-terminated.
const char **deps_split_words(Arena *a, const char *text);
