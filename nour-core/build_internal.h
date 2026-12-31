// What the files that make up a build share. Nothing outside them includes this.
#pragma once

#include "builder.h"
#include "cache.h"
#include "deps.h"
#include "toolchain.h"

// Resolved source paths of one target, held in the build's arena.
typedef struct {
	const char **items;
	usize		 count;
	usize		 cap;
} StrList;

typedef struct {
	const Project	*proj;
	const char		*cc;
	const char		*ar; // the toolchain's archiver, or NULL for `ar`
	TargetOs		 os; // what the toolchain targets; this machine without one
	const char		*compiler_id;
	const char		*project_dir; // absolute
	const char		*profile; // never empty
	const Profile	*declared; // the manifest's profile of that name, or NULL
	const char		*toolchain; // the name asked for, or NULL
	const Toolchain *tc; // the manifest's toolchain of that name, or NULL
	char key[96]; // `<toolchain>/<profile>`, or the profile alone: what outputs and caches nest by
	SystemLibs *system; // pkg-config's answers so far in this build
	char		out_dir[128]; // <build_dir>/<key>, relative to project_dir
} BuildEnv;

// What a target contributes to its compile command. Executables have no public parts.
typedef struct {
	i32			 warnings;
	const char **cflags;
	const char **includes;
	const char **public_includes;
	const char **defines;
	const char **public_defines;
	Module	   **mods;
	const char **system_cflags; // of its and its dependencies' system libraries
} CompileInputs;

// What a target's system libraries add, each list NULL-terminated.
typedef struct {
	const char **cflags;
	const char **libs;
} SystemFlags;

typedef struct {
	LinkKind	 kind;
	const char	*out_name;
	const char	*out_path; // absolute; NULL puts the output at <out_dir>/<out_name>
	const char	*driver_args;
	const char	*flags;
	const char **ldflags; // the target's own
	const char **system_libs; // link flags of its and its dependencies' system libraries
} LinkRequest;

/* A target of the build, planned: its sources are looked up and the missing ones
 * queued in the build's compile pool. What its link needs is kept until then. */
typedef struct {
	const Target *target;
	bool		  skipped; // Nour builds nothing for it
	DepTransitive trans;
	CacheScope	  scope;
	const char	 *flags;
	SystemFlags	  sys;
	CachedObjects objects;
	// A Test's: its files, one binary each, follow the sources all of them share.
	StrList		 files;
	const char **stems;
	usize		 num_shared;
} PlannedTarget;

// builder.c
const char *build_config_include_dir(
	Arena *a, const char *project_dir, const char *profile, const char *target
);
Result build_strlist_push(Arena *a, StrList *l, const char *s);
bool   build_strlist_contains(const StrList *l, const char *s);
Result build_collect_sources(
	Arena *a, const char *target, const char **sources, Module **mods, const char *project_dir,
	StrList *src_list
);
const char *build_executable_root(const Executable *exe, const char *project_dir);
usize		build_count_strings(const char **list);
Result		build_compile_flags(
		 Arena *a, const BuildEnv *env, const char *target, const CompileInputs *in,
		 const DepTransitive *trans, bool position_independent, const char **out
	 );
Result build_system_flags(
	Arena *a, const BuildEnv *env, const char *target, const char **modules,
	const DepTransitive *trans, SystemFlags *out
);
CacheScope build_cache_scope(const BuildEnv *env, CacheKind kind, const char *target);
void	   build_report_begin(void);
void	   build_report_end(const char *target, const CachedObjects *objects, const char *outcome);
Result	   build_link(
		Arena *a, const BuildEnv *env, const CacheScope *scope, const LinkRequest *req,
		const CachedObjects *objects, const DepTransitive *trans, CachedArtifact *out
	);

// compiledb.c: saves how each source of a target compiles, then refreshes the database.
Result compiledb_record(
	const Project *proj, const BuildEnv *env, const CacheScope *scope, const char *flags,
	const StrList *srcs
);

// buildtest.c
Result build_plan_test(
	Arena *a, const Project *proj, const BuildEnv *env, CompilePool *pool, PlannedTarget *pt
);
/* Records how a Test's files compile, for editors, and writes <nour/test.h>, without
 * compiling anything. */
Result build_record_test(Arena *a, const Project *proj, const BuildEnv *env, Target *test);
Result build_finish_test(
	Arena *a, const BuildEnv *env, const PlannedTarget *pt, Arena *out_arena, TestBinaries *out
);
