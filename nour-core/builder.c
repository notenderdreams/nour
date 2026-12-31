#include "proc.h"
#include "builder.h"
#include "actions.h"
#include "build_internal.h"
#include "arena.h"
#include "cache.h"
#include "deps.h"
#include "fs.h"
#include "gits.h"
#include "recipes.h"
#include "imports.h"
#include "libname.h"
#include "templates.h"
#include "utils.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *build_toolchain; // --toolchain of later builds, or NULL

// What outputs, caches and generated files nest by: `<toolchain>/<profile>`, or
// the profile alone for this machine.
static void toolchain_key(char *dst, usize cap, const char *profile)
{
	snprintf(
		dst, cap, "%s%s%s", build_toolchain ? build_toolchain : "", build_toolchain ? "/" : "",
		profile_name(profile)
	);
}

// Each target, profile and toolchain gets its own generated header and compile
// entries, so building one never rewrites what another is compiling against.
const char *
build_config_include_dir(Arena *a, const char *project_dir, const char *profile, const char *target)
{
	char key[96];
	toolchain_key(key, sizeof(key), profile);
	return rnstr_path(a, project_dir, ".nour", "config", key, target, NULL);
}

Result generate_config_header(
	const Project *proj, const Target *target, const char *project_dir, const char *profile
) {
	arena_scratch(a, 4096);

	// An imported Library's code was written against its own project's names.
	const Library *lib = target && target->kind == T_LIBRARY ? (const Library *)target : NULL;
	const Project *package = lib && lib->package ? lib->package : proj;
	const char *proj_name = (package->name && package->name[0]) ? package->name : "app";
	const char *tgt_name = (target && target->name) ? target->name : proj_name;
	const char *include_dir = build_config_include_dir(&a, project_dir, profile, tgt_name);
	Try(fs_create_dir(rnstr_path(&a, include_dir, "nour", NULL)));
	const char *header_path = rnstr_path(&a, include_dir, "nour", "config.h", NULL);

	const char *proj_ver = (package->version && package->version[0]) ? package->version : "0.1.0";
	i32 major = 0, minor = 0, patch = 0;
	parse_semver(proj_ver, &major, &minor, &patch);

	char prof_upper[64];
	sanitize_macro_name(profile_name(profile), prof_upper, sizeof(prof_upper));

	const char *content = rnstr_sprintf(
		&a, CONFIG_HEADER_TEMPLATE, proj_name, proj_ver, major, minor, patch,
		lib && lib->package ? lib->package_target : tgt_name, prof_upper
	);

	return fs_write_if_changed(&a, header_path, content);
}

const char *build_executable_root(const Executable *exe, const char *project_dir)
{
	arena_scratch(a, 512);

	if (exe->root && exe->root[0]) {
		return fs_file_exists(rnstr_path(&a, project_dir, exe->root, NULL)) ? exe->root : NULL;
	}

	// Without one, the conventional entry points, in order.
	static const char *const DEFAULT_ROOTS[] = {"src/main.c", "main.c"};
	for (usize i = 0; i < sizeof(DEFAULT_ROOTS) / sizeof(DEFAULT_ROOTS[0]); ++i) {
		if (fs_file_exists(rnstr_path(&a, project_dir, DEFAULT_ROOTS[i], NULL))) {
			return DEFAULT_ROOTS[i];
		}
	}
	return NULL;
}

static void
collect_module_includes(Arena *a, const Module *mod, const char *project_dir, usize depth)
{
	if (!mod || depth > 16)
		return;

	if (mod->includes) {
		for (const char **inc = mod->includes; *inc; ++inc) {
			const char *path = rnstr_path(a, project_dir, *inc, NULL);
			strbuf_printf(a, " -I%s", sh_quote(a, toolchain_path(project_dir, path)));
		}
	}

	if (mod->mods) {
		for (usize i = 0; mod->mods[i]; ++i) {
			collect_module_includes(a, mod->mods[i], project_dir, depth + 1);
		}
	}
}

Result build_strlist_push(Arena *a, StrList *l, const char *s)
{
	if (l->count == l->cap) {
		usize cap = l->cap ? l->cap * 2 : 32;
		const char **items = arena_alloc(a, cap * sizeof(*items));
		if (!items) {
			return Err(ERR_OUT_OF_MEMORY, (int)(cap * sizeof(*items)));
		}
		if (l->count) {
			memcpy(items, l->items, l->count * sizeof(*items));
		}
		l->items = items;
		l->cap = cap;
	}
	l->items[l->count++] = rnstr_dup(a, s);
	return Ok(NULL);
}

bool build_strlist_contains(const StrList *l, const char *s)
{
	for (usize i = 0; i < l->count; ++i) {
		if (strcmp(l->items[i], s) == 0) {
			return true;
		}
	}
	return false;
}

static Result collect_glob(
	Arena *a, const char *project_dir, const char *src, ErrorCode no_match, const char *owner,
	StrList *src_list
) {
	const char **paths;
	usize count;
	Try(fs_glob(a, rnstr_path(a, fs_glob_escape(a, project_dir), src, NULL), &paths, &count));
	if (!count) {
		return Err(no_match, owner, src);
	}

	// A module reached through two others, or overlapping globs, still compile each file once.
	for (usize k = 0; k < count; ++k) {
		if (!build_strlist_contains(src_list, paths[k])) {
			Try(build_strlist_push(a, src_list, paths[k]));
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
Result build_collect_sources(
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

/* ─── Per-build context ─── */

static const BuildEvents *build_events;
static u32				  build_jobs;
static bool				  build_keep_going;
void					  build_set_toolchain(const char *name)
{
	build_toolchain = (name && name[0]) ? name : NULL;
}

const char *build_get_toolchain(void)
{
	return build_toolchain;
}

void build_set_jobs(u32 jobs)
{
	build_jobs = jobs;
}

void build_set_keep_going(bool keep_going)
{
	build_keep_going = keep_going;
}

u32 build_job_count(void)
{
	return build_jobs ? build_jobs : proc_cpu_count();
}

void build_set_events(const BuildEvents *events)
{
	build_events = events;
}

void build_report_begin(void)
{
	if (build_events && build_events->target_begin) {
		build_events->target_begin();
	}
}

void build_report_end(const char *target, const CachedObjects *objects, const char *outcome)
{
	if (build_events && build_events->target_end) {
		build_events->target_end(
			target, objects->count - objects->reused, objects->reused, outcome
		);
	}
}

static Result build_env_init(
	Arena *a, BuildEnv *env, const Project *proj, const char *project_dir, const char *profile,
	const char *compiler_id
) {
	env->proj = proj;
	env->toolchain = build_toolchain;
	env->tc = toolchain_find(proj, env->toolchain);
	if (env->tc && env->tc->cc) {
		env->cc = env->tc->cc;
	} else if (proj->cc && proj->cc[0]) {
		env->cc = proj->cc;
	} else if (env->tc && env->tc->target) {
		env->cc = "clang"; // a clang reaches other machines by --target; gcc does not accept it
	} else {
		Try(host_cc(a, &env->cc));
	}
	env->ar = env->tc ? env->tc->ar : NULL;
	if (!env->ar && toolchain_is_msvc(env->cc)) {
		env->ar = "lib.exe";
	}
	env->os = toolchain_os(env->tc);
	env->compiler_id = compiler_id;
	env->project_dir = project_dir;
	env->profile = profile_name(profile);
	env->declared = NULL;
	env->system = NULL;
	for (Profile **it = proj->profiles; it && *it; ++it) {
		if (strcmp((*it)->name, env->profile) == 0) {
			env->declared = *it;
			break;
		}
	}
	toolchain_key(env->key, sizeof(env->key), env->profile);
	// Outputs live under <build_dir>/<key> so profiles and toolchains never collide.
	project_out_dir(env->out_dir, sizeof(env->out_dir), proj, env->key);
	return Ok(NULL);
}

CacheScope build_cache_scope(const BuildEnv *env, CacheKind kind, const char *target)
{
	return (CacheScope){
		.cc			 = env->cc,
		.ar			 = env->ar,
		.compiler_id = env->compiler_id,
		.project_dir = env->project_dir,
		.profile	 = env->key,
		.kind		 = kind,
		.target		 = target,
	};
}

static CompilePool compile_pool(void)
{
	return (CompilePool){.jobs = build_jobs,
						 .keep_going = build_keep_going,
						 .events	 = build_events};
}

/* ─── Compile flags ─── */

static void append_each(Arena *a, const char *format, const char **list)
{
	for (; list && *list; ++list) {
		strbuf_printf(a, format, *list);
	}
}

usize build_count_strings(const char **list)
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
		const char *path = rnstr_path(a, project_dir, dirs[i], NULL);
		strbuf_printf(a, " -I%s", sh_quote(a, toolchain_path(project_dir, path)));
	}
}

static void append_defines(Arena *a, const char **defines, usize count)
{
	for (usize i = 0; i < count; ++i) {
		strbuf_printf(a, " -D%s", sh_quote(a, defines[i]));
	}
}

static void append_profile_flags(Arena *a, const BuildEnv *env)
{
	// A declared profile replaces the built-in flags of the same name.
	if (env->declared) {
		append_each(a, " %s", env->declared->cflags);
		append_defines(a, env->declared->defines, build_count_strings(env->declared->defines));
	} else if (strcmp(env->profile, "debug") == 0) {
		strbuf_printf(a, "%s", toolchain_is_msvc(env->cc) ? " /Z7 /Od" : " -g");
	} else if (strcmp(env->profile, "release") == 0) {
		strbuf_printf(a, "%s", toolchain_is_msvc(env->cc) ? " /O2 /DNDEBUG" : " -O2 -DNDEBUG");
	}
	// Undeclared custom profiles carry no flags; they surface only through the
	// NOUR_PROFILE_<NAME> macro in <nour/config.h>.
}

// The toolchain's sysroot as an absolute path, or NULL when it has none.
static const char *toolchain_sysroot(Arena *a, const BuildEnv *env)
{
	if (!env->tc || !env->tc->sysroot) {
		return NULL;
	}
	if (env->tc->sysroot[0] == '/' || (env->tc->sysroot[0] && env->tc->sysroot[1] == ':')) {
		return env->tc->sysroot;
	}
	return rnstr_path(a, env->project_dir, env->tc->sysroot, NULL);
}

// The machine to build for, ahead of every other flag; a link carries the same flags.
static void append_toolchain_flags(Arena *a, const BuildEnv *env)
{
	const Toolchain *tc = env->tc;
	if (!tc) {
		return;
	}
	if (tc->target && !toolchain_is_msvc(env->cc) && toolchain_takes_target_flag(tc)) {
		strbuf_printf(a, " --target=%s", sh_quote(a, tc->target));
	}
	const char *root = toolchain_sysroot(a, env);
	if (root) {
		strbuf_printf(a, " --sysroot=%s", sh_quote(a, root));
	}
	append_each(a, " %s", tc->cflags);
}

Result build_compile_flags(
	Arena *a, const BuildEnv *env, const char *target, const CompileInputs *in,
	const DepTransitive *trans, bool position_independent, const char **out
) {
	const char *project_dir = env->project_dir;

	bool msvc = toolchain_is_msvc(env->cc);
	i32 warnings = in->warnings ? in->warnings : env->proj->warnings;
	if (env->proj->warnings < 0 || env->proj->warnings > 3) {
		return Err("Project '%s': .warnings must be between 0 and 3", env->proj->name);
	}
	if (warnings < 0 || warnings > 3) {
		return Err("target '%s': .warnings must be between 0 and 3", target);
	}
	strbuf_open(a);
	if (msvc && warnings) {
		strbuf_printf(a, " /W%d", warnings + 1);
	} else if (warnings) {
		static const char *const levels[] = {
			"", " -Wall", " -Wall -Wextra", " -Wall -Wextra -Wpedantic"
		};
		strbuf_append(a, levels[warnings]);
	}
	append_toolchain_flags(a, env);
	append_each(a, " %s", in->cflags);
	const char *config = build_config_include_dir(a, project_dir, env->profile, target);
	strbuf_printf(a, " -I%s", sh_quote(a, toolchain_path(project_dir, config)));
	append_includes(a, project_dir, in->includes, build_count_strings(in->includes));
	append_includes(a, project_dir, in->public_includes, build_count_strings(in->public_includes));
	for (usize i = 0; in->mods && in->mods[i]; ++i) {
		collect_module_includes(a, in->mods[i], project_dir, 0);
	}
	append_defines(a, in->defines, build_count_strings(in->defines));
	append_defines(a, in->public_defines, build_count_strings(in->public_defines));

	// Transitive include dirs / defines from dependencies.
	for (usize i = 0; i < trans->num_includes; ++i) {
		append_includes(a, project_dir, &trans->public_includes[i], 1);
	}
	for (usize i = 0; i < trans->num_defines; ++i) {
		append_defines(a, &trans->public_defines[i], 1);
	}
	for (const char **f = in->system_cflags; f && *f; ++f) {
		strbuf_printf(a, " %s", sh_quote(a, *f));
	}
	append_profile_flags(a, env);
	if (position_independent && env->os != OS_WINDOWS) {
		strbuf_printf(a, " -fPIC");
	}
	*out = strbuf_finish(a);
	return Ok(NULL);
}

/* ─── System libraries ─── */

static void copy_words(const char **dst, usize *n, const char **words)
{
	for (; words && *words; ++words) {
		dst[(*n)++] = *words;
	}
}

/* The target's own modules, then those its dependencies pass on. A module
 * named twice is added once, where it first appears. */
Result build_system_flags(
	Arena *a, const BuildEnv *env, const char *target, const char **modules,
	const DepTransitive *trans, SystemFlags *out
) {
	usize own = build_count_strings(modules);
	usize count = own + trans->num_system;
	const SystemLib **libs = arena_alloc(a, (count ? count : 1) * sizeof(*libs));
	usize num_libs = 0, num_cflags = 0, num_link = 0;
	for (usize i = 0; i < count; ++i) {
		const char *module = i < own ? modules[i] : trans->system[i - own];
		const SystemLib *lib = NULL;
		Try(deps_system_lib(env->system, target, module, &lib));
		bool seen = false;
		for (usize j = 0; j < num_libs && !seen; ++j) {
			seen = libs[j] == lib;
		}
		if (!seen) {
			libs[num_libs++] = lib;
			num_cflags += build_count_strings(lib->cflags);
			num_link += build_count_strings(lib->libs);
		}
	}

	out->cflags = arena_alloc(a, (num_cflags + 1) * sizeof(*out->cflags));
	out->libs = arena_alloc(a, (num_link + 1) * sizeof(*out->libs));
	usize nc = 0, nl = 0;
	for (usize i = 0; i < num_libs; ++i) {
		copy_words(out->cflags, &nc, libs[i]->cflags);
		copy_words(out->libs, &nl, libs[i]->libs);
	}
	out->cflags[nc] = NULL;
	out->libs[nl] = NULL;
	return Ok(NULL);
}

static const char **target_system(const Target *t)
{
	switch (t->kind) {
	case T_EXECUTABLE:
		return ((const Executable *)t)->system;
	case T_LIBRARY:
		return ((const Library *)t)->system;
	case T_TEST:
		return ((const Test *)t)->system;
	default:
		return NULL;
	}
}

/* Whether pkg-config would answer a cross build with this machine's libraries:
 * no sysroot to answer from, and none the user pointed it at. */
static bool answers_for_host(const BuildEnv *env)
{
	const char *chosen = getenv("PKG_CONFIG");
	if (!env->tc || env->tc->sysroot || (chosen && chosen[0]) || getenv("PKG_CONFIG_LIBDIR")) {
		return false;
	}
	arena_scratch(a, 1024);
	return toolchain_foreign_triple(&a, env->proj, env->tc) != NULL;
}

/* Asks pkg-config about every module `targets` name, so a missing library
 * fails the build before anything compiles. The answers are kept in env->system. */
static Result resolve_system(const BuildEnv *env, Target *const *targets, usize count)
{
	for (usize i = 0; i < count; ++i) {
		for (const char **m = target_system(targets[i]); m && *m; ++m) {
			if (answers_for_host(env)) {
				return Err(ERR_TOOLCHAIN_HOST_LIBS, targets[i]->name, *m, env->toolchain);
			}
			const SystemLib *lib = NULL;
			Try(deps_system_lib(env->system, targets[i]->name, *m, &lib));
		}
	}
	return Ok(NULL);
}

/* ─── Prebuilt libraries ─── */

// A prebuilt library's file: an absolute .path as it is, a relative one under the project.
static const char *prebuilt_file(Arena *a, const BuildEnv *env, const Library *l)
{
	return (l->path[0] == '/' || (l->path[0] && l->path[1] == ':')) ?
			   l->path :
			   rnstr_path(a, env->project_dir, l->path, NULL);
}

static const char *lib_file_name(Arena *a, const BuildEnv *env, const Library *l);

/* The name a prebuilt shared library is copied under: the one the loader looks
 * for. That is its soname, or the rest of an @rpath/ install name. An absolute
 * install name loads from there, and a library without a name is found by its
 * file name, so either keeps the file name. */
static Result prebuilt_copy_name(Arena *a, const BuildEnv *env, const Library *l, const char **out)
{
	*out = path_basename(l->path);
	arena_scratch(s, 4096);
	const char *name;
	Try(libname_read(&s, prebuilt_file(&s, env, l), &name));
	if (name && strncmp(name, "@rpath/", 7) == 0) {
		name += 7;
	}
	if (name && name[0] && name[0] != '@' && !strchr(name, '/')) {
		*out = rnstr_dup(a, name);
	}
	return Ok(NULL);
}

static Result prebuilt_copy_path(Arena *a, const BuildEnv *env, const Library *l, const char **out)
{
	const char *name;
	Try(prebuilt_copy_name(a, env, l, &name));
	*out = rnstr_path(a, env->project_dir, env->out_dir, name, NULL);
	return Ok(NULL);
}

/* Two libraries that put the same file name in the output directory would
 * overwrite each other, and their dependents would link whichever came last. */
static Result check_output_names(const BuildEnv *env, Target *const *targets, usize count)
{
	arena_scratch(a, 1024);
	const char **names = arena_alloc(&a, (count ? count : 1) * sizeof(*names));
	const Library **owner = arena_alloc(&a, (count ? count : 1) * sizeof(*owner));
	usize num = 0;
	for (usize i = 0; i < count; ++i) {
		if (targets[i]->kind != T_LIBRARY) {
			continue;
		}
		const Library *lib = (const Library *)targets[i];
		// Header-only libraries and prebuilt static ones put nothing there.
		LibLink link = deps_lib_link(lib);
		if (link == LIB_LINK_NONE || (link == LIB_LINK_STATIC && lib->path)) {
			continue;
		}
		const char *name = lib_file_name(&a, env, lib);
		if (lib->path) {
			Try(prebuilt_copy_name(&a, env, lib, &name));
		}
		for (usize j = 0; j < num; ++j) {
			if (strcmp(names[j], name) == 0) {
				return Err(ERR_OUTPUT_NAME_CLASH, owner[j]->name, lib->name, name);
			}
		}
		names[num] = name;
		owner[num++] = lib;
	}
	return Ok(NULL);
}

// Windows toolchains build executables and static libraries, not .dll files.
static Result check_target_os(const BuildEnv *env, Target *const *targets, usize count)
{
	for (usize i = 0; env->os == OS_WINDOWS && i < count; ++i) {
		const Library *lib = (const Library *)targets[i];
		if (targets[i]->kind == T_LIBRARY && lib->type == SHARED && !lib->path) {
			return Err(
				ERR_TOOLCHAIN_WINDOWS_SHARED, lib->name, env->toolchain ? env->toolchain : "native"
			);
		}
	}
	return Ok(NULL);
}

/* Checks every prebuilt library in `targets`, so a wrong .path fails the build
 * before anything compiles. */
static Result check_prebuilt(const BuildEnv *env, Target *const *targets, usize count)
{
	arena_scratch(a, 1024);
	for (usize i = 0; i < count; ++i) {
		if (targets[i]->kind != T_LIBRARY) {
			continue;
		}
		const Library *lib = (const Library *)targets[i];
		if (!lib->path) {
			continue;
		}
		if ((lib->sources && lib->sources[0]) || (lib->mods && lib->mods[0])) {
			return Err(ERR_PREBUILT_WITH_SOURCES, lib->name);
		}
		LibLink link = deps_lib_link(lib);
		if (link == LIB_LINK_NONE ||
			(env->os != OS_WINDOWS && sv_ends(sv_fromc(lib->path), SV(".lib")))) {
			return Err(ERR_PREBUILT_EXTENSION, lib->name, lib->path);
		}
		// STATIC is also what an unset .type reads as, so only SHARED can disagree.
		if (lib->type == SHARED && link == LIB_LINK_STATIC) {
			return Err(ERR_PREBUILT_TYPE, lib->name, lib->path);
		}
		if (!fs_file_exists(prebuilt_file(&a, env, lib))) {
			return Err(ERR_PREBUILT_MISSING, lib->name, lib->path);
		}
	}
	return check_output_names(env, targets, count);
}

/* ─── Linking ─── */

// `libfoo` already carries the prefix; `lib` alone is a name like any other.
static bool has_lib_prefix(const char *name)
{
	return strncmp(name, "lib", 3) == 0 && name[3];
}

/* The host keeps its own names; a toolchain names shared libraries as its
 * target OS does. */
static const char *lib_file_name(Arena *a, const BuildEnv *env, const Library *l)
{
	if (toolchain_is_msvc(env->cc)) {
		return rnstr_sprintf(a, "%s.lib", l->name);
	}
	const char *ext = ".a";
	if (l->type != STATIC) {
		ext = (env->toolchain && env->os == OS_MACOS) ? ".dylib" : ".so";
	}
	return rnstr_sprintf(a, "%s%s%s", has_lib_prefix(l->name) ? "" : "lib", l->name, ext);
}

// An executable's file name: Windows programs end in .exe.
static const char *exe_file_name(Arena *a, const BuildEnv *env, const char *name)
{
	return (env->os == OS_WINDOWS) ? rnstr_sprintf(a, "%s.exe", name) : name;
}

static const char *lib_out_path(Arena *a, const BuildEnv *env, const Library *l)
{
	return rnstr_path(a, env->project_dir, env->out_dir, lib_file_name(a, env, l), NULL);
}

// A prebuilt static library is linked from where it is.
static const char *static_lib_path(Arena *a, const BuildEnv *env, const Library *l)
{
	return l->path ? prebuilt_file(a, env, l) : lib_out_path(a, env, l);
}

static Result append_dep_linkargs(Arena *a, const BuildEnv *env, const DepTransitive *trans)
{
	// Static archives: dependents before dependencies (trans order).
	for (usize i = 0; i < trans->num_static_libs; ++i) {
		const char *path = static_lib_path(a, env, trans->static_libs[i]);
		strbuf_printf(a, " %s", sh_quote(a, toolchain_path(env->project_dir, path)));
	}

	// Shared libraries: -L + -l, with $ORIGIN rpath for sibling runtime layout.
	if (trans->num_shared_libs > 0) {
		const char *out_dir = sh_quote(a, rnstr_path(a, env->project_dir, env->out_dir, NULL));
		strbuf_printf(a, " -L%s", out_dir);
		for (usize i = 0; i < trans->num_shared_libs; ++i) {
			const Library *l = trans->shared_libs[i];
			if (l->path) {
				const char *name;
				Try(prebuilt_copy_name(a, env, l, &name));
				if (env->os == OS_MACOS) {
					// The program records the install name, wherever the file was linked from.
					strbuf_printf(
						a, " %s",
						sh_quote(a, rnstr_path(a, env->project_dir, env->out_dir, name, NULL))
					);
				} else {
					/* By name, since -l finds no .so.<version>: by path, a library
					 * without a soname would be recorded under that absolute path. */
					strbuf_printf(a, " %s", sh_quote(a, rnstr_sprintf(a, "-l:%s", name)));
				}
				continue;
			}
			const char *name = l->name;
			strbuf_printf(a, " -l%s", has_lib_prefix(name) ? name + 3 : name);
		}
		// $ORIGIN serves copies of the outputs. Run through the output symlink it
		// resolves into the store, so the output directory is listed too.
		strbuf_printf(a, " -Wl,-rpath,'$ORIGIN' -Xlinker -rpath -Xlinker %s", out_dir);
	}

	for (usize i = 0; i < trans->num_ldflags; ++i) {
		strbuf_printf(a, " %s", trans->ldflags[i]);
	}
	return Ok(NULL);
}

// Links a target, or reuses the stored result of an identical link.
Result build_link(
	Arena *a, const BuildEnv *env, const CacheScope *scope, const LinkRequest *req,
	const CachedObjects *objects, const DepTransitive *trans, CachedArtifact *out
) {
	// Dependency archives / shared libs / propagated ldflags go after the
	// objects that reference them (GNU ld resolves left to right). System
	// libraries come last, since the archives may use them too.
	strbuf_open(a);
	append_each(a, " %s", req->ldflags);
	Try(append_dep_linkargs(a, env, trans));
	for (const char **f = req->system_libs; f && *f; ++f) {
		strbuf_printf(a, " %s", sh_quote(a, *f));
	}
	const char **tc_ldflags = env->tc ? env->tc->ldflags : NULL;
	append_each(a, " %s", tc_ldflags);
	const char **profile_ldflags = env->declared ? env->declared->ldflags : NULL;
	append_each(a, " %s", profile_ldflags);
	const char *args = strbuf_finish(a);

	// Every ldflag, in command order, so files they name are hashed.
	usize num_ldflags = build_count_strings(req->ldflags) + build_count_strings(req->system_libs) +
						trans->num_ldflags + build_count_strings(tc_ldflags) +
						build_count_strings(profile_ldflags);
	const char **ldflags = arena_alloc(a, (num_ldflags ? num_ldflags : 1) * sizeof(*ldflags));
	usize n = 0;
	copy_words(ldflags, &n, req->ldflags);
	for (usize i = 0; i < trans->num_ldflags; ++i) {
		ldflags[n++] = trans->ldflags[i];
	}
	copy_words(ldflags, &n, req->system_libs);
	copy_words(ldflags, &n, tc_ldflags);
	copy_words(ldflags, &n, profile_ldflags);

	// Built libraries are keyed by their output link, prebuilt ones by their file.
	usize num_libs = trans->num_static_libs + trans->num_shared_libs;
	const char **dep_outputs = arena_alloc(a, (num_libs ? num_libs : 1) * sizeof(*dep_outputs));
	const char **prebuilt = arena_alloc(a, (num_libs ? num_libs : 1) * sizeof(*prebuilt));
	usize num_deps = 0, num_prebuilt = 0;
	for (usize i = 0; i < num_libs; ++i) {
		bool is_static = i < trans->num_static_libs;
		const Library *l =
			is_static ? trans->static_libs[i] : trans->shared_libs[i - trans->num_static_libs];
		if (l->path) {
			prebuilt[num_prebuilt++] = prebuilt_file(a, env, l);
		} else {
			dep_outputs[num_deps++] = lib_out_path(a, env, l);
		}
	}

	LinkJob job = {
		.kind = req->kind,
		.debug_symbols =
			!env->declared && strcmp(env->profile, "debug") == 0 && toolchain_is_msvc(env->cc),
		.out_name		 = req->out_name,
		.driver_args	 = req->driver_args,
		.flags			 = req->flags,
		.args			 = args,
		.objects		 = objects,
		.ldflags		 = ldflags,
		.num_ldflags	 = num_ldflags,
		.dep_outputs	 = dep_outputs,
		.num_dep_outputs = num_deps,
		.prebuilt		 = prebuilt,
		.num_prebuilt	 = num_prebuilt,
	};
	const char *out_path = req->out_path ?
							   req->out_path :
							   rnstr_path(a, env->project_dir, env->out_dir, req->out_name, NULL);
	return cache_link(a, scope, &job, out_path, out);
}

// `*out_linked` is false when the stored artifact was kept.
static Result link_and_commit(
	Arena *a, const BuildEnv *env, const CacheScope *scope, const LinkRequest *req,
	const CachedObjects *objects, const DepTransitive *trans, bool *out_linked
) {
	CachedArtifact artifact;
	Try(build_link(a, env, scope, req, objects, trans, &artifact));
	Try(cache_commit(a, scope, objects, &artifact, 1));
	*out_linked = !artifact.reused;
	build_report_end(scope->target, objects, artifact.reused ? NULL : "linked");
	return Ok(NULL);
}

/* ─── Targets ─── */

// A target's `.std`, or the Project's.
static const char *target_standard(const Project *proj, const char *own)
{
	return own ? own : proj->std;
}

static Result plan_library(
	Arena *a, const Project *proj, const BuildEnv *env, CompilePool *pool, PlannedTarget *pt
) {
	const Library *lib = (const Library *)pt->target;
	// Header-only, or prebuilt static and linked from where it is. Its dependents
	// get its flags through dependency collection; Nour builds nothing for it, so
	// it has no status line either. Neither has a prebuilt shared one.
	if (deps_header_only(lib) || (lib->path && deps_lib_link(lib) == LIB_LINK_STATIC)) {
		pt->skipped = true;
		return Ok(NULL);
	}
	// Prebuilt shared: copied next to the program so the output directory runs
	// on its own. Dependents' link keys hash the file, so this needs no cache entry.
	if (lib->path) {
		pt->skipped = true;
		const char *copy;
		Try(prebuilt_copy_path(a, env, lib, &copy));
		return fs_copy_file(a, prebuilt_file(a, env, lib), copy, NULL);
	}

	build_report_begin();
	Try(generate_config_header(proj, (const Target *)lib, env->project_dir, env->profile));

	if (lib->type != STATIC && lib->type != SHARED) {
		return Err(ERR_UNKNOWN_TARGET, lib->name);
	}

	StrList srcs = {0};
	Try(build_collect_sources(a, lib->name, lib->sources, lib->mods, env->project_dir, &srcs));
	if (!srcs.count) {
		return Err(ERR_TARGET_ZERO_SOURCES, lib->name);
	}

	Try(build_system_flags(a, env, lib->name, lib->system, &pt->trans, &pt->sys));
	CompileInputs inputs = {
		.warnings		 = lib->warnings,
		.cflags			 = lib->cflags,
		.includes		 = lib->includes,
		.public_includes = lib->public_includes,
		.defines		 = lib->defines,
		.public_defines	 = lib->public_defines,
		.mods			 = lib->mods,
		.system_cflags	 = pt->sys.cflags,
	};
	// -fPIC for static libraries too: they may be linked into a shared one.
	Try(build_compile_flags(a, env, lib->name, &inputs, &pt->trans, true, &pt->flags));
	pt->scope = build_cache_scope(env, CACHE_LIBRARY, lib->name);
	pt->scope.std = target_standard(proj, lib->std);
	Try(compiledb_record(proj, env, &pt->scope, pt->flags, &srcs));

	return cache_find_objects(a, &pt->scope, pt->flags, srcs.items, srcs.count, pool, &pt->objects);
}

static Result finish_library(Arena *a, const BuildEnv *env, PlannedTarget *pt, bool *out_built)
{
	const Library *lib = (const Library *)pt->target;
	const char *out_name = lib_file_name(a, env, lib);
	if (lib->type == SHARED) {
		const char *driver_args = "-shared";
		if (env->toolchain && env->os == OS_LINUX) {
			// Without a soname a linker such as zig's records the path it linked from,
			// which does not exist on the target.
			driver_args = rnstr_sprintf(a, "-shared -Xlinker -soname -Xlinker %s", out_name);
		}
		if (env->os == OS_MACOS) {
			// The install name defaults to the -o path, which is a temporary one.
			driver_args = rnstr_sprintf(
				a, "-shared -Xlinker -install_name -Xlinker %s",
				sh_quote(a, rnstr_path(a, env->project_dir, env->out_dir, out_name, NULL))
			);
		}
		LinkRequest req = {
			.kind		 = LINK_SHARED,
			.out_name	 = out_name,
			.driver_args = driver_args,
			.flags		 = pt->flags,
			.ldflags	 = lib->ldflags,
			.system_libs = pt->sys.libs,
		};
		return link_and_commit(a, env, &pt->scope, &req, &pt->objects, &pt->trans, out_built);
	}

	// Static archives defer their own deps to the final executable link.
	const char *out_path = lib_out_path(a, env, lib);
	CachedArtifact artifact;
	Try(cache_archive(a, &pt->scope, out_name, &pt->objects, out_path, &artifact));
	Try(cache_commit(a, &pt->scope, &pt->objects, &artifact, 1));
	*out_built = !artifact.reused;
	build_report_end(lib->name, &pt->objects, artifact.reused ? NULL : "archived");
	return Ok(NULL);
}

static Result plan_executable(
	Arena *a, const Project *proj, const BuildEnv *env, CompilePool *pool, PlannedTarget *pt
) {
	const Executable *exe = (const Executable *)pt->target;
	build_report_begin();
	Try(generate_config_header(proj, (const Target *)exe, env->project_dir, env->profile));

	const char *root = build_executable_root(exe, env->project_dir);
	if (exe->root && !root) {
		return Err(ERR_TARGET_NO_ROOT, exe->name, exe->root);
	}

	if ((!exe->sources || !exe->sources[0]) && !root && (!exe->mods || !exe->mods[0])) {
		return Err(ERR_TARGET_NO_SOURCES, exe->name);
	}

	StrList srcs = {0};
	Try(build_collect_sources(a, exe->name, exe->sources, exe->mods, env->project_dir, &srcs));

	// If the root wasn't already matched by a glob, append it.
	if (root) {
		const char *full_root_path = rnstr_path(a, env->project_dir, root, NULL);
		bool found = false;
		for (usize k = 0; k < srcs.count && !found; ++k) {
			found = strcmp(srcs.items[k], full_root_path) == 0;
		}
		if (!found) {
			Try(build_strlist_push(a, &srcs, full_root_path));
		}
	}

	if (!srcs.count) {
		return Err(ERR_TARGET_ZERO_SOURCES, exe->name);
	}

	Try(build_system_flags(a, env, exe->name, exe->system, &pt->trans, &pt->sys));
	CompileInputs inputs = {
		.warnings	   = exe->warnings,
		.cflags		   = exe->cflags,
		.includes	   = exe->includes,
		.defines	   = exe->defines,
		.mods		   = exe->mods,
		.system_cflags = pt->sys.cflags,
	};
	Try(build_compile_flags(a, env, exe->name, &inputs, &pt->trans, false, &pt->flags));
	pt->scope = build_cache_scope(env, CACHE_EXECUTABLE, exe->name);
	pt->scope.std = target_standard(proj, exe->std);
	Try(compiledb_record(proj, env, &pt->scope, pt->flags, &srcs));

	return cache_find_objects(a, &pt->scope, pt->flags, srcs.items, srcs.count, pool, &pt->objects);
}

static Result finish_executable(Arena *a, const BuildEnv *env, PlannedTarget *pt, bool *out_built)
{
	const Executable *exe = (const Executable *)pt->target;
	LinkRequest req = {
			  .kind		   = LINK_EXECUTABLE,
			  .out_name	   = exe_file_name(a, env, exe->name),
			  .driver_args = "",
			  .flags	   = pt->flags,
			  .ldflags	   = exe->ldflags,
			  .system_libs = pt->sys.libs,
	  };
	return link_and_commit(a, env, &pt->scope, &req, &pt->objects, &pt->trans, out_built);
}

/* ─── Actions ─── */

static void target_hooks(const Target *t, Action ***before, Action ***after)
{
	*before = *after = NULL;
	if (t->kind == T_EXECUTABLE) {
		*before = ((const Executable *)t)->before;
		*after	= ((const Executable *)t)->after;
	} else if (t->kind == T_LIBRARY) {
		*before = ((const Library *)t)->before;
		*after	= ((const Library *)t)->after;
	}
}

// The file a target builds, or NULL when Nour builds none for it.
static const char *target_artifact(Arena *a, const BuildEnv *env, const Target *t)
{
	if (t->kind == T_EXECUTABLE) {
		return rnstr_path(a, env->project_dir, env->out_dir, exe_file_name(a, env, t->name), NULL);
	}
	const Library *lib = (const Library *)t;
	if (t->kind != T_LIBRARY || lib->path || deps_header_only(lib)) {
		return NULL;
	}
	return lib_out_path(a, env, lib);
}

static ActionScope action_scope(Arena *a, const BuildEnv *env, const Target *t, bool after)
{
	return (ActionScope){
		.proj		 = env->proj,
		.project_dir = env->project_dir,
		.profile	 = env->profile,
		.out_dir	 = rnstr_path(a, env->project_dir, env->out_dir, NULL),
		.target		 = t->name,
		.out		 = target_artifact(a, env, t),
		.after		 = after,
	};
}

static ActionOptions action_options(void)
{
	return (ActionOptions){.events = build_events};
}

/* Runs the before actions of every target in `targets`, in plan order, before
 * anything is planned: sources they generate exist when sources are looked up.
 * `queue` remembers them, so each action runs once in the build. */
static Result run_before_actions(
	Arena *a, const BuildEnv *env, Target *const *targets, usize count, ActionQueue *queue
) {
	for (usize i = 0; i < count; ++i) {
		Action **before, **after;
		target_hooks(targets[i], &before, &after);
		ActionScope scope = action_scope(a, env, targets[i], false);
		for (; before && *before; ++before) {
			Try(action_queue_push(a, queue, *before, &scope));
		}
	}
	ActionOptions opts = action_options();
	return action_queue_run(queue, &opts);
}

// The note that `target` was built with its after actions left out, as for a Test.
static const char *owed_path(Arena *a, const BuildEnv *env, const char *target)
{
	return rnstr_path(a, env->project_dir, ".nour", "owed", env->key, target, NULL);
}

static Result owe_after_actions(Arena *a, const BuildEnv *env, const Target *t)
{
	Action **before, **after;
	target_hooks(t, &before, &after);
	if (!after || !*after) {
		return Ok(NULL);
	}
	Try(fs_create_dir(rnstr_path(a, env->project_dir, ".nour", "owed", env->key, NULL)));
	return fs_write_file(owed_path(a, env, t->name), "");
}

/* A target's after actions. When its artifact was kept rather than `built`, only
 * those with `needs:` or `makes:`, which skip themselves while up to date. */
static Result
run_after_actions(Arena *a, const BuildEnv *env, const Target *t, bool built, ActionQueue *queue)
{
	Action **before, **after;
	target_hooks(t, &before, &after);
	ActionScope scope = action_scope(a, env, t, true);
	const char *owed = owed_path(a, env, t->name);
	built = built || fs_file_exists(owed);
	for (; after && *after; ++after) {
		if (built || action_is_tracked(*after)) {
			Try(action_queue_push(a, queue, *after, &scope));
		}
	}
	ActionOptions opts = action_options();
	Result r = action_queue_run(queue, &opts);
	if (!r.ok && scope.out) {
		/* Without its output link the next build relinks the target, which counts
		 * as built, so the hooks that did not finish run again. */
		Result removed = fs_remove_file(scope.out);
		result_free(&removed); // the hook's error is the one to report
	}
	if (r.ok && fs_file_exists(owed)) {
		Try(fs_remove_file(owed));
	}
	return r;
}

/* ─── Entry points ─── */

/* A project that declares profiles has named every one it means, so any other
 * name is a typo. */
static Result check_profile(Arena *a, const Project *proj, const BuildEnv *env)
{
	if (!proj->profiles || !proj->profiles[0] || env->declared ||
		strcmp(env->profile, "debug") == 0 || strcmp(env->profile, "release") == 0) {
		return Ok(NULL);
	}

	strbuf_open(a);
	strbuf_printf(a, "debug, release");
	for (Profile **it = proj->profiles; *it; ++it) {
		if (strcmp((*it)->name, "debug") && strcmp((*it)->name, "release")) {
			strbuf_printf(a, ", %s", (*it)->name);
		}
	}
	return Err(ERR_UNKNOWN_PROFILE, env->profile, strbuf_finish(a));
}

Result build_check_runnable(const Project *proj)
{
	const Toolchain *tc = toolchain_find(proj, build_toolchain);
	// Unknown names fail in the build.
	if (!tc) {
		return Ok(NULL);
	}
	arena_scratch(a, 1024);
	const char *triple = toolchain_foreign_triple(&a, proj, tc);
	if (!triple) {
		return Ok(NULL);
	}
	return Err(ERR_TOOLCHAIN_NOT_RUNNABLE, tc->name, triple);
}

/* One build in progress, holding what end_build gives back. */
typedef struct {
	char		abs_dir[PATH_MAX];
	CacheLock	lock;
	FsHome		home;
	BuildEnv	env;
	SystemLibs	system;
	GitPaths	gits;
	ActionQueue actions;
} Build;

static void end_build(Build *b)
{
	gits_restore(&b->gits);
	fs_leave_dir(&b->home);
	cache_unlock(&b->lock);
}

/* What every build shares: a checked profile, an absolute project directory, the
 * cache lock and the identified compiler. */
static Result
begin_build(Arena *a, const Project *proj, const char *project_dir, const char *profile, Build *b)
{
	// Profiles label directories and shell commands — forbid anything
	// that could inject into either.
	if (profile && profile[0] && !is_valid_profile(profile)) {
		return Err(ERR_INVALID_PROFILE, profile);
	}

	// Normalize to an absolute path so source, object and output paths do not
	// depend on the working directory. Keep the original if it vanished mid-run.
	if (!fs_absolute(project_dir, b->abs_dir)) {
		snprintf(b->abs_dir, PATH_MAX, "%s", project_dir);
	}
	// A relative path in a flag or a compiler's name means one in the project,
	// wherever `nour` was started from.
	Try(fs_enter_dir(b->abs_dir, &b->home));

	BuildEnv *env = &b->env;
	Try(build_env_init(a, env, proj, b->abs_dir, profile, NULL));
	Try(check_profile(a, proj, env));
	Try(toolchain_check(a, proj, env->toolchain, env->tc, env->cc));

	// Held for the whole build so `nour gc` cannot run under it.
	Try(cache_lock_build(b->abs_dir, &b->lock));

	// The compiler is identified once for the whole build.
	Try(cache_compiler_id(a, env->cc, &env->compiler_id));
	b->system = (SystemLibs){
		.arena	  = a,
		.work_dir = rnstr_path(a, b->abs_dir, ".nour", NULL),
		.sysroot  = toolchain_sysroot(a, env),
	};
	env->system = &b->system;
	return fs_create_dir(rnstr_path(a, b->abs_dir, env->out_dir, NULL));
}

// What would fail the build of `targets` before anything of theirs compiles.
static Result check_targets(const BuildEnv *env, Target *const *targets, usize count)
{
	Try(check_prebuilt(env, targets, count));
	Try(check_target_os(env, targets, count));
	return resolve_system(env, targets, count);
}

/* Plans each of `count` targets into `*out` and compiles what they miss, all from
 * one pool, so that linking can follow in order. */
static Result compile_targets(
	Arena *a, const Project *proj, const BuildEnv *env, Target **targets, usize count,
	PlannedTarget **out
) {
	PlannedTarget *planned = arena_alloc(a, (count ? count : 1) * sizeof(*planned));
	CompilePool pool = compile_pool();
	for (usize i = 0; i < count; ++i) {
		PlannedTarget *pt = &planned[i];
		*pt				  = (PlannedTarget){.target = targets[i]};
		Try(deps_collect_transitive(proj, pt->target, a, &pt->trans));

		if (pt->target->kind == T_EXECUTABLE) {
			Try(plan_executable(a, proj, env, &pool, pt));
		} else if (pt->target->kind == T_LIBRARY) {
			Try(plan_library(a, proj, env, &pool, pt));
		} else if (pt->target->kind == T_TEST) {
			Try(build_plan_test(a, proj, env, &pool, pt));
		} else {
			return Err(ERR_UNKNOWN_TARGET, pt->target->name);
		}
	}
	*out = planned;
	return cache_compile(a, &pool);
}

/* Archives and links planned executables and libraries, in order, each
 * followed by its after actions when `actions` is given. */
static Result finish_targets(
	Arena *a, const BuildEnv *env, PlannedTarget *planned, usize count, ActionQueue *actions
) {
	for (usize i = 0; i < count; ++i) {
		PlannedTarget *pt = &planned[i];
		if (pt->skipped) {
			continue;
		}
		bool built = false;
		if (pt->target->kind == T_EXECUTABLE) {
			Try(finish_executable(a, env, pt, &built));
		} else {
			Try(finish_library(a, env, pt, &built));
		}
		if (actions) {
			Try(run_after_actions(a, env, pt->target, built, actions));
		} else if (built) {
			Try(owe_after_actions(a, env, pt->target));
		}
	}
	return Ok(NULL);
}

static bool targets_contain(Target **targets, usize count, const Target *t)
{
	for (usize i = 0; i < count; ++i) {
		if (targets[i] == t) {
			return true;
		}
	}
	return false;
}

// Turns the imports `name` needs, or every target's, into ordinary Libraries.
static Result
resolve_imports(Arena *a, const Project *proj, const char *project_dir, const char *name)
{
	usize n = 0;
	Target **roots =
		arena_alloc(a, (build_count_strings((const char **)proj->targets) + 1) * sizeof(*roots));
	for (void **t = proj->targets; *t; ++t) {
		if (!name || !name[0] || strcmp(((Target *)*t)->name, name) == 0) {
			roots[n++] = *t;
		}
	}
	// The manifest's own struct: resolving only adds to it.
	return imports_resolve((Project *)proj, project_dir, roots, n, build_events);
}

/* Tests are not built by a build, but an editor needs their flags and <nour/test.h>.
 * Only for a Test made of what this build already resolved: a build never fetches or
 * installs for a Test. Whatever goes wrong here is left for `nour test` to say. */
static void record_tests_for_editors(
	Arena *a, const Project *proj, const BuildEnv *env, Target **planned, usize count
) {
	for (void **t = proj->tests; t && *t; ++t) {
		DepPlan plan = {0};
		Result	r = deps_resolve_test(proj, (const Test *)*t, a, &plan);
		bool	known = r.ok;
		result_free(&r);
		for (usize i = 0; known && i < plan.count; ++i) {
			known =
				plan.targets[i]->kind == T_TEST || targets_contain(planned, count, plan.targets[i]);
		}
		if (known) {
			r = build_record_test(a, proj, env, (Target *)*t);
			result_free(&r);
		}
	}
}

Result build_target(
	const Project *proj, const char *project_dir, const char *target_name, const char *profile
) {
	arena_scratch(a, 64 * 1024);
	if (!proj->targets) {
		// Nothing to build, but a mistyped profile is still an error.
		BuildEnv env;
		Try(build_env_init(&a, &env, proj, project_dir, profile, NULL));
		return check_profile(&a, proj, &env);
	}

	Build b __attribute__((cleanup(end_build))) = {.lock = CACHE_LOCK_NONE};
	Try(begin_build(&a, proj, project_dir, profile, &b));

	defer(events_end_fetches, build_events);
	Try(resolve_imports(&a, proj, b.env.project_dir, target_name));
	DepPlan plan = {0};
	Try(deps_resolve(proj, target_name, &a, &plan));
	Try(gits_prepare(&a, proj, b.env.project_dir, plan.targets, plan.count, build_events, &b.gits));
	Try(recipes_resolve(&a, &b.env, plan.targets, plan.count, build_events));
	Try(run_before_actions(&a, &b.env, plan.targets, plan.count, &b.actions));
	Try(check_targets(&b.env, plan.targets, plan.count));
	record_tests_for_editors(&a, proj, &b.env, plan.targets, plan.count);

	// Archives and links in plan order, so each link finds the outputs before it.
	PlannedTarget *planned;
	Try(compile_targets(&a, proj, &b.env, plan.targets, plan.count, &planned));
	return finish_targets(&a, &b.env, planned, plan.count, &b.actions);
}

Result build_tests(
	const Project *proj, const char *project_dir, const char *test_name, const char *profile,
	Arena *out_arena, TestBinaries *out
) {
	*out = (TestBinaries){0};
	if (!proj->tests || !proj->tests[0]) {
		return Err(ERR_NO_TESTS, proj->name);
	}

	arena_scratch(a, 64 * 1024);
	Build b __attribute__((cleanup(end_build))) = {.lock = CACHE_LOCK_NONE};
	Try(begin_build(&a, proj, project_dir, profile, &b));
	usize num_tests = build_count_strings((const char **)proj->tests);
	DepPlan *plans = arena_alloc(&a, num_tests * sizeof(*plans));
	Target **tests = arena_alloc(&a, num_tests * sizeof(*tests));
	usize num_selected = 0, num_deps = 0;
	for (void **t = proj->tests; *t; ++t) {
		Test *test = *t;
		if (!test_name || !test_name[0] || (test->name && strcmp(test->name, test_name) == 0)) {
			tests[num_selected++] = (Target *)test;
		}
	}
	if (!num_selected) {
		return Err(ERR_TARGET_NOT_FOUND, test_name, proj->name);
	}
	defer(events_end_fetches, build_events);
	// As in resolve_imports, this adds to the manifest's own struct.
	Try(imports_resolve((Project *)proj, b.env.project_dir, tests, num_selected, build_events));
	for (usize s = 0; s < num_selected; ++s) {
		DepPlan *plan = &plans[s];
		*plan		  = (DepPlan){0};
		Try(deps_resolve_test(proj, (const Test *)tests[s], &a, plan));
		Try(gits_prepare(
			&a, proj, b.env.project_dir, plan->targets, plan->count, build_events, &b.gits
		));
		Try(recipes_resolve(&a, &b.env, plan->targets, plan->count, build_events));
		num_deps += plan->count;
	}

	// Everything the selected tests are made of, each once and dependencies first:
	// a target's dependencies come before it in its test's plan, so they are
	// already listed when it is.
	Target **parts = arena_alloc(&a, (num_deps ? num_deps : 1) * sizeof(*parts));
	usize num_parts = 0;
	for (usize s = 0; s < num_selected; ++s) {
		for (usize i = 0; i < plans[s].count; ++i) {
			Target *t = plans[s].targets[i];
			if (t->kind != T_TEST && !targets_contain(parts, num_parts, t)) {
				parts[num_parts++] = t;
			}
		}
	}
	// A tested executable is not built, but its sources go into the test binaries,
	// so what makes them must run too.
	Try(run_before_actions(&a, &b.env, parts, num_parts, &b.actions));
	// All at once: the libraries of every Test share one output directory.
	Try(check_targets(&b.env, parts, num_parts));
	Try(resolve_system(&b.env, tests, num_selected));

	Target **order = arena_alloc(&a, (num_parts + num_selected) * sizeof(*order));
	usize num_libs = 0;
	for (usize i = 0; i < num_parts; ++i) {
		if (parts[i]->kind == T_LIBRARY) {
			order[num_libs++] = parts[i];
		}
	}
	memcpy(order + num_libs, tests, num_selected * sizeof(*order));
	usize count = num_libs + num_selected;

	PlannedTarget *planned;
	Try(compile_targets(&a, proj, &b.env, order, count, &planned));
	Try(finish_targets(&a, &b.env, planned, num_libs, NULL));
	for (usize i = num_libs; i < count; ++i) {
		Try(build_finish_test(&a, &b.env, &planned[i], out_arena, out));
	}
	return Ok(NULL);
}

Result build_project(const Project *proj, const char *project_dir)
{
	return build_target(proj, project_dir, NULL, "debug");
}
