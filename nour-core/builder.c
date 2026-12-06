#include "builder.h"
#include "arena.h"
#include "cache.h"
#include "deps.h"
#include "fs.h"
#include "templates.h"
#include "utils.h"

#include <glob.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Each target and profile gets its own generated header, so building one never
// rewrites what another is compiling against.
static const char *
config_include_dir(Arena *a, const char *project_dir, const char *profile, const char *target)
{
	return rnstr_path(a, project_dir, ".nour", "config", profile_name(profile), target, NULL);
}

Result generate_config_header(
	const Project *proj, const Target *target, const char *project_dir, const char *profile
) {
	arena_scratch(a, 4096);

	const char *proj_name = (proj->name && proj->name[0]) ? proj->name : "app";
	const char *tgt_name = (target && target->name) ? target->name : proj_name;
	const char *include_dir = config_include_dir(&a, project_dir, profile, tgt_name);
	Try(fs_create_dir(rnstr_path(&a, include_dir, "nour", NULL)));
	const char *header_path = rnstr_path(&a, include_dir, "nour", "config.h", NULL);

	const char *proj_ver = (proj->version && proj->version[0]) ? proj->version : "0.1.0";
	char od_buf[96];
	project_out_dir(od_buf, sizeof(od_buf), proj, profile);
	const char *build_dir = od_buf;
	const char *tgt_kind = (target && target->kind == T_LIBRARY) ? "library" : "executable";

	// Resolve profile and sanitize to uppercase macro
	const char *prof_str = profile_name(profile);
	char prof_upper[64];
	sanitize_macro_name(prof_str, prof_upper, sizeof(prof_upper));

	// Mode tier resolution
	bool is_debug = (strcmp(prof_str, "debug") == 0);
	bool is_release = (strcmp(prof_str, "release") == 0);
	i32 nour_debug = is_debug ? 1 : 0;
	i32 nour_release = is_release ? 1 : 0;

	i32 major = 0, minor = 0, patch = 0;
	parse_semver(proj_ver, &major, &minor, &patch);

	// Format template
	const char *content = rnstr_sprintf(
		&a, CONFIG_HEADER_TEMPLATE, proj_name, proj_ver, build_dir, major, minor, patch, tgt_name,
		tgt_kind, prof_str, prof_upper, nour_debug, nour_release
	);

	FILE *existing = fopen(header_path, "r");
	if (existing) {
		defer(fclose, existing);
		char existing_buf[2048];
		usize n = fread(existing_buf, 1, sizeof(existing_buf) - 1, existing);
		existing_buf[n] = '\0';
		if (n == strlen(content) && strcmp(existing_buf, content) == 0) {
			return Ok(NULL);
		}
	}

	// Renamed into place so a concurrent build never reads a half-written header.
	return fs_write_file_atomic(&a, header_path, content);
}

static const char *resolve_executable_root(const Executable *exe, const char *project_dir)
{
	arena_scratch(a, 512);

	if (exe->root && exe->root[0]) {
		const char *path = rnstr_sprintf(&a, "%s/%s", project_dir, exe->root);
		if (!fs_file_exists(path))
			return NULL;
		return exe->root;
	}

	const char *src_main = rnstr_sprintf(&a, "%s/src/main.c", project_dir);
	if (fs_file_exists(src_main))
		return "src/main.c";

	const char *main_c = rnstr_sprintf(&a, "%s/main.c", project_dir);
	if (fs_file_exists(main_c))
		return "main.c";

	return NULL;
}

static void
collect_module_includes(Arena *a, const Module *mod, const char *project_dir, usize depth)
{
	if (!mod || depth > 16)
		return;

	if (mod->includes) {
		for (const char **inc = mod->includes; *inc; ++inc) {
			strbuf_printf(a, " -I%s", sh_quote(a, rnstr_path(a, project_dir, *inc, NULL)));
		}
	}

	if (mod->mods) {
		for (usize i = 0; mod->mods[i]; ++i) {
			collect_module_includes(a, mod->mods[i], project_dir, depth + 1);
		}
	}
}

// Resolved source paths of one target.
typedef struct {
	const char **items;
	usize		 count;
	usize		 cap;
} StrList;

static void strlist_free(StrList *l)
{
	free(l->items);
	l->items = NULL;
	l->count = 0;
	l->cap = 0;
}

static bool strlist_push(Arena *a, StrList *l, const char *s)
{
	if (l->count == l->cap) {
		usize ncap = l->cap ? l->cap * 2 : 32;
		const char **ni = realloc(l->items, ncap * sizeof(const char *));
		if (!ni)
			return false;
		l->items = ni;
		l->cap = ncap;
	}
	l->items[l->count++] = rnstr_dup(a, s);
	return true;
}

static Result collect_glob(
	Arena *a, const char *project_dir, const char *src, ErrorCode no_match, const char *owner,
	StrList *src_list
) {
	char pattern[PATH_MAX];
	snprintf(pattern, sizeof(pattern), "%s/%s", project_dir, src);

	glob_t g;
	if (glob(pattern, 0, NULL, &g)) {
		return Err(no_match, owner, src);
	}
	defer(globfree, &g);

	for (usize k = 0; k < (usize)g.gl_pathc; ++k) {
		if (!strlist_push(a, src_list, g.gl_pathv[k])) {
			return Err(ERR_OUT_OF_MEMORY, (int)sizeof(char *));
		}
	}
	return Ok(NULL);
}

static Result collect_module_sources(
	Arena *a, const Module *mod, const char *project_dir, usize depth, StrList *src_list
) {
	if (!mod || depth > 16)
		return Ok(NULL);

	if (mod->sources) {
		for (const char **src = mod->sources; *src; ++src) {
			const char *mod_name = mod->name ? mod->name : "anonymous";
			Try(collect_glob(a, project_dir, *src, ERR_MODULE_NO_MATCH, mod_name, src_list));
		}
	}

	if (mod->mods) {
		for (usize i = 0; mod->mods[i]; ++i) {
			Try(collect_module_sources(a, mod->mods[i], project_dir, depth + 1, src_list));
		}
	}

	return Ok(NULL);
}

// A target's own source globs first, then its modules'.
static Result collect_target_sources(
	Arena *a, const char *target, const char **sources, Module **mods, const char *project_dir,
	StrList *src_list
) {
	if (sources) {
		for (const char **src = sources; *src; ++src) {
			Try(collect_glob(a, project_dir, *src, ERR_TARGET_NO_MATCH, target, src_list));
		}
	}

	if (mods) {
		for (usize i = 0; mods[i]; ++i) {
			Try(collect_module_sources(a, mods[i], project_dir, 0, src_list));
		}
	}

	return Ok(NULL);
}

static void append_profile_flags(Arena *a, const char *profile)
{
	const char *p = profile_name(profile);
	if (strcmp(p, "debug") == 0) {
		strbuf_printf(a, " -g");
	} else if (strcmp(p, "release") == 0) {
		strbuf_printf(a, " -O2 -DNDEBUG");
	}
	// Named custom profiles carry no implicit toolchain flags; they surface
	// through NOUR_BUILD_PROFILE / NOUR_PROFILE_<NAME> macros only.
}

/* ─── Per-build context ─── */

typedef struct {
	const char *cc;
	const char *compiler_id;
	const char *project_dir; // absolute
	const char *profile; // never empty
	char		out_dir[96]; // <build_dir>/<profile>, relative to project_dir
} BuildEnv;

static void build_env_init(
	BuildEnv *env, const Project *proj, const char *project_dir, const char *profile,
	const char *compiler_id
) {
	env->cc = (proj->cc && proj->cc[0]) ? proj->cc : "cc";
	env->compiler_id = compiler_id;
	env->project_dir = project_dir;
	env->profile = profile_name(profile);
	// Outputs live under <build_dir>/<profile> so profiles never collide.
	project_out_dir(env->out_dir, sizeof(env->out_dir), proj, env->profile);
}

static CacheScope cache_scope(const BuildEnv *env, CacheKind kind, const char *target)
{
	return (CacheScope){
		.cc			 = env->cc,
		.compiler_id = env->compiler_id,
		.project_dir = env->project_dir,
		.profile	 = env->profile,
		.kind		 = kind,
		.target		 = target,
	};
}

/* ─── Compile flags ─── */

// What a target contributes to its compile command. Executables have no public parts.
typedef struct {
	const char **cflags;
	const char **includes;
	const char **public_includes;
	const char **defines;
	const char **public_defines;
	Module	   **mods;
} CompileInputs;

static void append_each(Arena *a, const char *format, const char **list)
{
	for (; list && *list; ++list) {
		strbuf_printf(a, format, *list);
	}
}

static usize count_strings(const char **list)
{
	usize n = 0;
	while (list && list[n]) {
		n++;
	}
	return n;
}

static void append_includes(Arena *a, const char *project_dir, const char **dirs, usize count)
{
	for (usize i = 0; i < count; ++i) {
		strbuf_printf(a, " -I%s", sh_quote(a, rnstr_path(a, project_dir, dirs[i], NULL)));
	}
}

static void append_defines(Arena *a, const char **defines, usize count)
{
	for (usize i = 0; i < count; ++i) {
		strbuf_printf(a, " -D%s", sh_quote(a, defines[i]));
	}
}

static const char *compile_flags(
	Arena *a, const BuildEnv *env, const char *target, const CompileInputs *in,
	const DepTransitive *trans, bool position_independent
) {
	const char *project_dir = env->project_dir;

	strbuf_open(a);
	append_each(a, " %s", in->cflags);
	strbuf_printf(
		a, " -I%s", sh_quote(a, config_include_dir(a, project_dir, env->profile, target))
	);
	append_includes(a, project_dir, in->includes, count_strings(in->includes));
	append_includes(a, project_dir, in->public_includes, count_strings(in->public_includes));
	for (usize i = 0; in->mods && in->mods[i]; ++i) {
		collect_module_includes(a, in->mods[i], project_dir, 0);
	}
	append_defines(a, in->defines, count_strings(in->defines));
	append_defines(a, in->public_defines, count_strings(in->public_defines));

	// Transitive include dirs / defines from dependencies.
	for (usize i = 0; i < trans->num_includes; ++i) {
		append_includes(a, project_dir, &trans->public_includes[i], 1);
	}
	for (usize i = 0; i < trans->num_defines; ++i) {
		append_defines(a, &trans->public_defines[i], 1);
	}
	append_profile_flags(a, env->profile);
	if (position_independent) {
		strbuf_printf(a, " -fPIC");
	}
	return strbuf_finish(a);
}

/* ─── Linking ─── */

static const char *lib_archive_prefix(const char *name)
{
	return (strncmp(name, "lib", 3) == 0) ? "" : "lib";
}

static const char *lib_file_name(Arena *a, const Library *l)
{
	return rnstr_sprintf(
		a, "%s%s%s", lib_archive_prefix(l->name), l->name, (l->type == STATIC) ? ".a" : ".so"
	);
}

static const char *lib_out_path(Arena *a, const BuildEnv *env, const Library *l)
{
	return rnstr_path(a, env->project_dir, env->out_dir, lib_file_name(a, l), NULL);
}

static void append_dep_linkargs(Arena *a, const BuildEnv *env, const DepTransitive *trans)
{
	// Static archives: dependents before dependencies (trans order).
	for (usize i = 0; i < trans->num_static_libs; ++i) {
		strbuf_printf(a, " %s", sh_quote(a, lib_out_path(a, env, trans->static_libs[i])));
	}

	// Shared libraries: -L + -l, with $ORIGIN rpath for sibling runtime layout.
	if (trans->num_shared_libs > 0) {
		const char *out_dir = sh_quote(a, rnstr_path(a, env->project_dir, env->out_dir, NULL));
		strbuf_printf(a, " -L%s", out_dir);
		for (usize i = 0; i < trans->num_shared_libs; ++i) {
			const char *name = trans->shared_libs[i]->name;
			strbuf_printf(a, " -l%s", (strncmp(name, "lib", 3) == 0) ? name + 3 : name);
		}
		// $ORIGIN serves copies of the outputs. Run through the output symlink it
		// resolves into the store, so the output directory is listed too.
		strbuf_printf(a, " -Wl,-rpath,'$ORIGIN' -Xlinker -rpath -Xlinker %s", out_dir);
	}

	for (usize i = 0; i < trans->num_ldflags; ++i) {
		strbuf_printf(a, " %s", trans->ldflags[i]);
	}
}

// One line per target, from the build itself rather than the CLI.
static void report_target(const char *target, const CachedObjects *objects, const char *outcome)
{
	printf("✓ %s: %zu/%zu objects reused, %s\n", target, objects->reused, objects->count, outcome);
	fflush(stdout); // keep order with compiler and linker output
}

typedef struct {
	LinkKind	 kind;
	const char	*out_name;
	const char	*driver_args;
	const char	*flags;
	const char **ldflags; // the target's own
} LinkRequest;

// Links a target, or reuses the stored result of an identical link.
static Result link_target(
	Arena *a, const BuildEnv *env, const CacheScope *scope, const LinkRequest *req,
	const CachedObjects *objects, const DepTransitive *trans
) {
	// Dependency archives / shared libs / propagated ldflags go after the
	// objects that reference them (GNU ld resolves left to right).
	strbuf_open(a);
	append_each(a, " %s", req->ldflags);
	append_dep_linkargs(a, env, trans);
	const char *args = strbuf_finish(a);

	usize own = count_strings(req->ldflags);
	usize num_ldflags = own + trans->num_ldflags;
	const char **ldflags = arena_alloc(a, num_ldflags * sizeof(*ldflags));
	for (usize i = 0; i < num_ldflags; ++i) {
		ldflags[i] = (i < own) ? req->ldflags[i] : trans->ldflags[i - own];
	}

	usize num_deps = trans->num_static_libs + trans->num_shared_libs;
	const char **dep_outputs = arena_alloc(a, num_deps * sizeof(*dep_outputs));
	for (usize i = 0; i < num_deps; ++i) {
		bool is_static = i < trans->num_static_libs;
		const Library *l =
			is_static ? trans->static_libs[i] : trans->shared_libs[i - trans->num_static_libs];
		dep_outputs[i] = lib_out_path(a, env, l);
	}

	LinkJob job = {
		.kind			 = req->kind,
		.out_name		 = req->out_name,
		.driver_args	 = req->driver_args,
		.flags			 = req->flags,
		.args			 = args,
		.objects		 = objects,
		.ldflags		 = ldflags,
		.num_ldflags	 = num_ldflags,
		.dep_outputs	 = dep_outputs,
		.num_dep_outputs = num_deps,
	};
	const char *out_path = rnstr_path(a, env->project_dir, env->out_dir, req->out_name, NULL);
	CachedArtifact artifact;
	Try(cache_link(a, scope, &job, out_path, &artifact));
	Try(cache_commit(a, scope, objects, &artifact));
	report_target(scope->target, objects, artifact.reused ? "reused link" : "linked");
	return Ok(NULL);
}

/* ─── Targets ─── */

static Result build_library(
	const Library *lib, const Project *proj, const BuildEnv *env, const DepTransitive *trans
) {
	Try(generate_config_header(proj, (const Target *)lib, env->project_dir, env->profile));

	if ((!lib->sources || !lib->sources[0]) && (!lib->mods || !lib->mods[0])) {
		return Err(ERR_TARGET_NO_SOURCES, lib->name);
	}
	if (lib->type != STATIC && lib->type != SHARED) {
		return Err(ERR_UNKNOWN_TARGET, lib->name);
	}

	arena_scratch(a, 16 * 1024);

	StrList srcs __attribute__((cleanup(strlist_free))) = {0};
	Try(collect_target_sources(&a, lib->name, lib->sources, lib->mods, env->project_dir, &srcs));
	if (!srcs.count) {
		return Err(ERR_TARGET_ZERO_SOURCES, lib->name);
	}

	CompileInputs inputs = {
		.cflags			 = lib->cflags,
		.includes		 = lib->includes,
		.public_includes = lib->public_includes,
		.defines		 = lib->defines,
		.public_defines	 = lib->public_defines,
		.mods			 = lib->mods,
	};
	// -fPIC for static libraries too: they may be linked into a shared one.
	const char *flags = compile_flags(&a, env, lib->name, &inputs, trans, true);

	CacheScope scope = cache_scope(env, CACHE_LIBRARY, lib->name);
	CachedObjects objects;
	Try(cache_objects(&a, &scope, flags, srcs.items, srcs.count, &objects));

	const char *out_name = lib_file_name(&a, lib);
	if (lib->type == SHARED) {
		const char *driver_args = "-shared";
#ifdef __APPLE__
		// The install name defaults to the -o path, which is a temporary one.
		driver_args = rnstr_sprintf(
			&a, "-shared -Xlinker -install_name -Xlinker %s",
			sh_quote(&a, rnstr_path(&a, env->project_dir, env->out_dir, out_name, NULL))
		);
#endif
		LinkRequest req = {
			.kind		 = LINK_SHARED,
			.out_name	 = out_name,
			.driver_args = driver_args,
			.flags		 = flags,
			.ldflags	 = lib->ldflags,
		};
		return link_target(&a, env, &scope, &req, &objects, trans);
	}

	// Static archives defer their own deps to the final executable link.
	CachedArtifact artifact;
	Try(cache_archive(&a, &scope, out_name, &objects, lib_out_path(&a, env, lib), &artifact));
	Try(cache_commit(&a, &scope, &objects, &artifact));
	report_target(lib->name, &objects, artifact.reused ? "reused archive" : "archived");
	return Ok(NULL);
}

static Result build_executable(
	const Executable *exe, const Project *proj, const BuildEnv *env, const DepTransitive *trans
) {
	Try(generate_config_header(proj, (const Target *)exe, env->project_dir, env->profile));

	const char *root = resolve_executable_root(exe, env->project_dir);
	if (exe->root && !root) {
		return Err(ERR_TARGET_NO_ROOT, exe->name, exe->root);
	}

	if ((!exe->sources || !exe->sources[0]) && !root && (!exe->mods || !exe->mods[0])) {
		return Err(ERR_TARGET_NO_SOURCES, exe->name);
	}

	arena_scratch(a, 16 * 1024);

	StrList srcs __attribute__((cleanup(strlist_free))) = {0};
	Try(collect_target_sources(&a, exe->name, exe->sources, exe->mods, env->project_dir, &srcs));

	// If the root wasn't already matched by a glob, append it.
	if (root) {
		const char *full_root_path = rnstr_path(&a, env->project_dir, root, NULL);
		bool found = false;
		for (usize k = 0; k < srcs.count && !found; ++k) {
			found = strcmp(srcs.items[k], full_root_path) == 0;
		}
		if (!found && !strlist_push(&a, &srcs, full_root_path)) {
			return Err(ERR_OUT_OF_MEMORY, (int)sizeof(char *));
		}
	}

	if (!srcs.count) {
		return Err(ERR_TARGET_ZERO_SOURCES, exe->name);
	}

	CompileInputs inputs = {
		.cflags	  = exe->cflags,
		.includes = exe->includes,
		.defines  = exe->defines,
		.mods	  = exe->mods,
	};
	const char *flags = compile_flags(&a, env, exe->name, &inputs, trans, false);

	CacheScope scope = cache_scope(env, CACHE_EXECUTABLE, exe->name);
	CachedObjects objects;
	Try(cache_objects(&a, &scope, flags, srcs.items, srcs.count, &objects));

	LinkRequest req = {
		.kind		 = LINK_EXECUTABLE,
		.out_name	 = exe->name,
		.driver_args = "",
		.flags		 = flags,
		.ldflags	 = exe->ldflags,
	};
	return link_target(&a, env, &scope, &req, &objects, trans);
}

Result build_target(
	const Project *proj, const char *project_dir, const char *target_name, const char *profile
) {
	if (!proj->targets) {
		return Ok(NULL);
	}

	// Profiles label directories and shell commands — forbid anything
	// that could inject into either.
	if (profile && profile[0] && !is_valid_profile(profile)) {
		return Err("invalid profile name '%s'", profile);
	}

	// Normalize to an absolute path so source, object and output paths do not
	// depend on the working directory.
	char abs_dir[PATH_MAX];
	char resolved[PATH_MAX];
	if (realpath(project_dir, resolved)) {
		project_dir = resolved;
	} else if (snprintf(abs_dir, sizeof(abs_dir), "%s", project_dir) >= 0) {
		project_dir = abs_dir; // keep original if the dir vanished mid-run
	}

	// Held for the whole build so `nour gc` cannot run under it.
	CacheLock lock __attribute__((cleanup(cache_unlock))) = CACHE_LOCK_NONE;
	Try(cache_lock_build(project_dir, &lock));

	arena_scratch(a, 1024);

	// The compiler is identified once for the whole build.
	BuildEnv env;
	build_env_init(&env, proj, project_dir, profile, NULL);
	const char *compiler_id = NULL;
	Try(cache_compiler_id(&a, env.cc, &compiler_id));
	env.compiler_id = compiler_id;

	Try(fs_create_dir(rnstr_path(&a, project_dir, env.out_dir, NULL)));

	DepPlan plan = {0};
	Try(deps_resolve(proj, target_name, &a, &plan));

	for (usize i = 0; i < plan.count; ++i) {
		Target *target = plan.targets[i];
		{
			// ta owns the transitive flag data for this build; it must
			// outlive the build_c call below.
			arena_scratch(ta, 4096);
			DepTransitive trans = {0};
			Try(deps_collect_transitive(proj, target, &ta, &trans));

			if (target->kind == T_EXECUTABLE) {
				Try(build_executable((Executable *)target, proj, &env, &trans));
			} else if (target->kind == T_LIBRARY) {
				Try(build_library((Library *)target, proj, &env, &trans));
			} else {
				return Err(ERR_UNKNOWN_TARGET, target->name);
			}
		}
	}

	return Ok(NULL);
}

Result build_project(const Project *proj, const char *project_dir)
{
	return build_target(proj, project_dir, NULL, "debug");
}
