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

/* A Library with no sources and no modules: it builds nothing and joins no link
 * list, but its public flags and deps reach its dependents. */
bool deps_header_only(const Library *lib);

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
	SystemLib  *items;
	usize		count;
	usize		cap;
} SystemLibs;

/* The flags of `module`, a system library `target` names. pkg-config runs
 * without a shell: $PKG_CONFIG when set (split into words, so it may carry
 * arguments), else `pkg-config` from PATH. */
Result
deps_system_lib(SystemLibs *libs, const char *target, const char *module, const SystemLib **out);
