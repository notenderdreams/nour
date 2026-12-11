#define _DEFAULT_SOURCE 1 // realpath on glibc, hidden by _POSIX_C_SOURCE
#include "proc.h"
#include "builder.h"
#include "actions.h"
#include "arena.h"
#include "cache.h"
#include "deps.h"
#include "embedded.h"
#include "fs.h"
#include "gits.h"
#include "libname.h"
#include "templates.h"
#include "utils.h"

#include <glob.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
static const char *
config_include_dir(Arena *a, const char *project_dir, const char *profile, const char *target)
{
	char key[96];
	toolchain_key(key, sizeof(key), profile);
	return rnstr_path(a, project_dir, ".nour", "config", key, target, NULL);
}

// For generated files that sources include or compile.
static Result write_if_changed(Arena *a, const char *path, const char *content)
{
	// Left alone when unchanged, so its timestamp does not move.
	char *existing = NULL;
	Result read = fs_read_file(a, path, &existing);
	result_free(&read); // a missing file is simply written
	if (read.ok && strcmp(existing, content) == 0) {
		return Ok(NULL);
	}

	// Renamed into place so a concurrent build never reads a half-written file.
	return fs_write_file_atomic(a, path, content);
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
	i32 major = 0, minor = 0, patch = 0;
	parse_semver(proj_ver, &major, &minor, &patch);

	char prof_upper[64];
	sanitize_macro_name(profile_name(profile), prof_upper, sizeof(prof_upper));

	const char *content = rnstr_sprintf(
		&a, CONFIG_HEADER_TEMPLATE, proj_name, proj_ver, major, minor, patch, tgt_name, prof_upper
	);

	return write_if_changed(&a, header_path, content);
}

static const char *resolve_executable_root(const Executable *exe, const char *project_dir)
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
			strbuf_printf(a, " -I%s", sh_quote(a, rnstr_path(a, project_dir, *inc, NULL)));
		}
	}

	if (mod->mods) {
		for (usize i = 0; mod->mods[i]; ++i) {
			collect_module_includes(a, mod->mods[i], project_dir, depth + 1);
		}
	}
}

// Resolved source paths of one target, held in the build's arena.
typedef struct {
	const char **items;
	usize		 count;
	usize		 cap;
} StrList;

static Result strlist_push(Arena *a, StrList *l, const char *s)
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

static bool strlist_contains(const StrList *l, const char *s)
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
	glob_t g;
	if (glob(rnstr_path(a, fs_glob_escape(a, project_dir), src, NULL), 0, NULL, &g)) {
		return Err(no_match, owner, src);
	}
	defer(globfree, &g);

	// A module reached through two others, or overlapping globs, still compile each file once.
	for (usize k = 0; k < (usize)g.gl_pathc; ++k) {
		if (!strlist_contains(src_list, g.gl_pathv[k])) {
			Try(strlist_push(a, src_list, g.gl_pathv[k]));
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

/* ─── Per-build context ─── */

static const BuildEvents *build_events;
static u32				  build_jobs;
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

u32 build_job_count(void)
{
	return build_jobs ? build_jobs : proc_cpu_count();
}

void build_set_events(const BuildEvents *events)
{
	build_events = events;
}

static void target_begin(void)
{
	if (build_events && build_events->target_begin) {
		build_events->target_begin();
	}
}

static void target_end(const char *target, const CachedObjects *objects, const char *outcome)
{
	if (build_events && build_events->target_end) {
		build_events->target_end(
			target, objects->count - objects->reused, objects->reused, outcome
		);
	}
}

// The operating system a build is for, which decides names and link flags.
typedef enum { OS_OTHER, OS_LINUX, OS_MACOS, OS_WINDOWS } TargetOs;

static TargetOs triple_os(const char *triple)
{
	if (strstr(triple, "android")) {
		return OS_OTHER; // bionic, not this machine's libc
	}
	if (strstr(triple, "linux")) {
		return OS_LINUX;
	}
	if (strstr(triple, "darwin") || strstr(triple, "macos")) {
		return OS_MACOS;
	}
	if (strstr(triple, "windows") || strstr(triple, "mingw") || strstr(triple, "win32")) {
		return OS_WINDOWS;
	}
	return OS_OTHER; // bare metal, wasm: nothing here runs it
}

// The machine a compiler builds for, by asking it; false when it cannot say.
static bool compiler_triple(Arena *a, const char *cc, const char **out)
{
	FILE *p = popen(rnstr_sprintf(a, "%s -dumpmachine 2>/dev/null", cc), "r");
	char line[128] = "";
	if (p) {
		if (!fgets(line, sizeof(line), p)) {
			line[0] = '\0';
		}
		pclose(p);
	}
	line[strcspn(line, "\n")] = '\0';
	*out					  = line[0] ? rnstr_dup(a, line) : NULL;
	return *out != NULL;
}

// The CPU of a triple, by one name each.
static const char *triple_cpu(Arena *a, const char *triple)
{
	const char *cpu = rnstr_sv_dup(a, sv_new(triple, strcspn(triple, "-")));
	if (strcmp(cpu, "amd64") == 0) {
		return "x86_64";
	}
	return strcmp(cpu, "arm64") == 0 ? "aarch64" : cpu;
}

// CPUs one compiler can often switch between with a flag, such as -m32 or -march.
static const char *cpu_family(Arena *a, const char *triple)
{
	const char *cpu = triple_cpu(a, triple);
	if (strcmp(cpu, "x86_64") == 0 ||
		(strlen(cpu) == 4 && cpu[0] == 'i' && strcmp(cpu + 2, "86") == 0)) {
		return "x86";
	}
	static const char *const families[] = {"arm", "riscv", "mips", "powerpc"};
	for (usize i = 0; i < sizeof(families) / sizeof(families[0]); ++i) {
		if (strncmp(cpu, families[i], strlen(families[i])) == 0) {
			return families[i];
		}
	}
	return strncmp(cpu, "thumb", 5) == 0 ? "arm" : cpu;
}

// Whether two triples are plainly different machines, however each is spelled.
static bool other_machine(Arena *a, const char *x, const char *y)
{
	if (strcmp(cpu_family(a, x), cpu_family(a, y)) != 0) {
		return true;
	}
	// Bare metal and the like are left alone: a hosted compiler may build for them.
	TargetOs xos = triple_os(x);
	TargetOs yos = triple_os(y);
	return xos != OS_OTHER && yos != OS_OTHER && xos != yos;
}

static TargetOs host_os(void)
{
#if defined(__APPLE__)
	return OS_MACOS;
#elif defined(__linux__)
	return OS_LINUX;
#else
	return OS_OTHER;
#endif
}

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

// Whether the toolchain's compiler takes --target: one the user did not name, or a
// clang, which may go by another name, such as `cc` on macOS or `zig cc`.
static bool takes_target_flag(const Toolchain *tc)
{
	if (!tc->cc || strstr(path_basename(tc->cc), "clang")) {
		return true;
	}
	arena_scratch(a, 512);
	FILE *p = popen(rnstr_sprintf(&a, "%s --version 2>/dev/null", tc->cc), "r");
	if (!p) {
		return false;
	}
	bool clang = false;
	char line[256];
	while (fgets(line, sizeof(line), p)) {
		clang = clang || strstr(line, "clang");
	}
	pclose(p);
	return clang;
}

static void build_env_init(
	BuildEnv *env, const Project *proj, const char *project_dir, const char *profile,
	const char *compiler_id
) {
	env->proj = proj;
	env->toolchain = build_toolchain;
	env->tc = NULL;
	for (Toolchain **it = proj->toolchains; env->toolchain && it && *it; ++it) {
		if (strcmp((*it)->name, env->toolchain) == 0) {
			env->tc = *it;
		}
	}
	// A clang reaches other machines by --target; gcc does not accept it.
	const char *fallback = (proj->cc && proj->cc[0])	? proj->cc :
						   (env->tc && env->tc->target) ? "clang" :
														  "cc";
	env->cc = (env->tc && env->tc->cc) ? env->tc->cc : fallback;
	env->ar = env->tc ? env->tc->ar : NULL;
	env->os = host_os();
	if (env->tc) {
		// A compiler alone, such as a gcc cross compiler, knows its own machine.
		arena_scratch(a, 512);
		const char *triple = env->tc->target;
		if (triple || (env->tc->cc && compiler_triple(&a, env->tc->cc, &triple))) {
			env->os = triple_os(triple);
		}
	}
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
}

static CacheScope cache_scope(const BuildEnv *env, CacheKind kind, const char *target)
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
	return (CompilePool){.jobs = build_jobs, .events = build_events};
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
	const char **system_cflags; // of its and its dependencies' system libraries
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

static void append_profile_flags(Arena *a, const BuildEnv *env)
{
	// A declared profile replaces the built-in flags of the same name.
	if (env->declared) {
		append_each(a, " %s", env->declared->cflags);
		append_defines(a, env->declared->defines, count_strings(env->declared->defines));
	} else if (strcmp(env->profile, "debug") == 0) {
		strbuf_printf(a, " -g");
	} else if (strcmp(env->profile, "release") == 0) {
		strbuf_printf(a, " -O2 -DNDEBUG");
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
	if (env->tc->sysroot[0] == '/') {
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
	if (tc->target && takes_target_flag(tc)) {
		strbuf_printf(a, " --target=%s", sh_quote(a, tc->target));
	}
	const char *root = toolchain_sysroot(a, env);
	if (root) {
		strbuf_printf(a, " --sysroot=%s", sh_quote(a, root));
	}
	append_each(a, " %s", tc->cflags);
}

static const char *compile_flags(
	Arena *a, const BuildEnv *env, const char *target, const CompileInputs *in,
	const DepTransitive *trans, bool position_independent
) {
	const char *project_dir = env->project_dir;

	strbuf_open(a);
	append_toolchain_flags(a, env);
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
	for (const char **f = in->system_cflags; f && *f; ++f) {
		strbuf_printf(a, " %s", sh_quote(a, *f));
	}
	append_profile_flags(a, env);
	if (position_independent) {
		strbuf_printf(a, " -fPIC");
	}
	return strbuf_finish(a);
}

/* ─── System libraries ─── */

// What a target's system libraries add, each list NULL-terminated.
typedef struct {
	const char **cflags;
	const char **libs;
} SystemFlags;

static void copy_words(const char **dst, usize *n, const char **words)
{
	for (; words && *words; ++words) {
		dst[(*n)++] = *words;
	}
}

/* The target's own modules, then those its dependencies pass on. A module
 * named twice is added once, where it first appears. */
static Result system_flags(
	Arena *a, const BuildEnv *env, const char *target, const char **modules,
	const DepTransitive *trans, SystemFlags *out
) {
	usize own = count_strings(modules);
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
			num_cflags += count_strings(lib->cflags);
			num_link += count_strings(lib->libs);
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

/* The triple `tc` builds for when that is another OS or CPU than this machine's,
 * else NULL, also when it cannot be told. */
static const char *foreign_triple(Arena *a, const Project *proj, const Toolchain *tc)
{
	// A compiler alone, such as a gcc cross compiler, knows its own machine.
	const char *triple = tc->target;
	if (!triple) {
		const char *cc = tc->cc ? tc->cc : (proj->cc && proj->cc[0]) ? proj->cc : "cc";
		compiler_triple(a, cc, &triple);
	}
	if (!triple) {
		return NULL;
	}
#if defined(__x86_64__)
	const char *host_cpu = "x86_64";
#elif defined(__aarch64__)
	const char *host_cpu = "aarch64";
#else
	const char *host_cpu = "";
#endif
	bool here = strcmp(triple_cpu(a, triple), host_cpu) == 0 && triple_os(triple) == host_os();
	return here ? NULL : triple;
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
	return foreign_triple(&a, env->proj, env->tc) != NULL;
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
	return l->path[0] == '/' ? l->path : rnstr_path(a, env->project_dir, l->path, NULL);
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
	for (usize i = 0; env->toolchain && env->os == OS_WINDOWS && i < count; ++i) {
		const Library *lib = (const Library *)targets[i];
		if (targets[i]->kind == T_LIBRARY && lib->type == SHARED && !lib->path) {
			return Err(ERR_TOOLCHAIN_WINDOWS_SHARED, lib->name, env->toolchain);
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
		if (link == LIB_LINK_NONE) {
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

/* ─── Compilation database ─── */

static const char *json_escape(Arena *a, const char *s)
{
	strbuf_open(a);
	for (; *s; ++s) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') {
			strbuf_printf(a, "\\%c", c);
		} else if (c < 0x20) {
			strbuf_printf(a, "\\u%04x", c);
		} else {
			strbuf_printf(a, "%c", c);
		}
	}
	return strbuf_finish(a);
}

static const char *
compile_entries_path(Arena *a, const char *project_dir, const char *profile, const char *target)
{
	return rnstr_path(
		a, config_include_dir(a, project_dir, profile, target), "compile_commands.json", NULL
	);
}

// Merges every target's entries into <project>/compile_commands.json, for
// editors and clangd. Each target keeps its own entries, so building one
// target never drops the others'. Targets not built yet under this profile
// are absent until they are.
static Result write_compile_database(Arena *a, const Project *proj, const BuildEnv *env)
{
	usize count =
		count_strings((const char **)proj->targets) + count_strings((const char **)proj->tests);
	const char **parts = arena_alloc(a, (count ? count : 1) * sizeof(*parts));
	usize n = 0;

	void **lists[] = {proj->targets, proj->tests};
	for (usize l = 0; l < 2; ++l) {
		for (void **t = lists[l]; t && *t; ++t) {
			const Target *target = *t;
			const char *path =
				compile_entries_path(a, env->project_dir, env->profile, target->name);
			char *entries = NULL;
			Result read = fs_read_file(a, path, &entries);
			result_free(&read); // not built yet
			if (read.ok && entries[0]) {
				parts[n++] = entries;
			}
		}
	}

	strbuf_open(a);
	strbuf_printf(a, "[\n");
	for (usize i = 0; i < n; ++i) {
		strbuf_printf(a, "%s%s", i ? ",\n" : "", parts[i]);
	}
	strbuf_printf(a, "\n]\n");
	const char *content = strbuf_finish(a);
	return write_if_changed(
		a, rnstr_path(a, env->project_dir, "compile_commands.json", NULL), content
	);
}

// Saves how each source of a target compiles, then refreshes the database.
static Result record_compile_commands(
	const Project *proj, const BuildEnv *env, const CacheScope *scope, const char *flags,
	const StrList *srcs
) {
	const char *target = scope->target;
	arena_scratch(a, 16 * 1024);

	const char **entries = arena_alloc(&a, (srcs->count ? srcs->count : 1) * sizeof(*entries));
	const char	*dir = json_escape(&a, env->project_dir);
	for (usize i = 0; i < srcs->count; ++i) {
		const char *src = srcs->items[i];
		const char *command = rnstr_sprintf(
			&a, "%s -c %s%s%s", env->cc, sh_quote(&a, src), cache_standard_flag(&a, scope, src),
			flags
		);
		entries[i] = rnstr_sprintf(
			&a, "  {\"directory\": \"%s\", \"file\": \"%s\", \"command\": \"%s\"}", dir,
			json_escape(&a, src), json_escape(&a, command)
		);
	}

	strbuf_open(&a);
	for (usize i = 0; i < srcs->count; ++i) {
		strbuf_printf(&a, "%s%s", i ? ",\n" : "", entries[i]);
	}
	const char *content = strbuf_finish(&a);

	const char *path = compile_entries_path(&a, env->project_dir, env->profile, target);
	Try(write_if_changed(&a, path, content));
	return write_compile_database(&a, proj, env);
}

/* ─── Linking ─── */

static const char *lib_archive_prefix(const char *name)
{
	return (strncmp(name, "lib", 3) == 0) ? "" : "lib";
}

/* The host keeps its own names; a toolchain names shared libraries as its
 * target OS does. */
static const char *lib_file_name(Arena *a, const BuildEnv *env, const Library *l)
{
	const char *ext = ".a";
	if (l->type != STATIC) {
		ext = (env->toolchain && env->os == OS_MACOS) ? ".dylib" : ".so";
	}
	return rnstr_sprintf(a, "%s%s%s", lib_archive_prefix(l->name), l->name, ext);
}

// An executable's file name: Windows programs end in .exe.
static const char *exe_file_name(Arena *a, const BuildEnv *env, const char *name)
{
	return (env->toolchain && env->os == OS_WINDOWS) ? rnstr_sprintf(a, "%s.exe", name) : name;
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
		strbuf_printf(a, " %s", sh_quote(a, static_lib_path(a, env, trans->static_libs[i])));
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
			strbuf_printf(a, " -l%s", (strncmp(name, "lib", 3) == 0) ? name + 3 : name);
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

typedef struct {
	LinkKind	 kind;
	const char	*out_name;
	const char	*out_path; // absolute; NULL puts the output at <out_dir>/<out_name>
	const char	*driver_args;
	const char	*flags;
	const char **ldflags; // the target's own
	const char **system_libs; // link flags of its and its dependencies' system libraries
} LinkRequest;

// Links a target, or reuses the stored result of an identical link.
static Result link_target(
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
	usize num_ldflags = count_strings(req->ldflags) + count_strings(req->system_libs) +
						trans->num_ldflags + count_strings(tc_ldflags) +
						count_strings(profile_ldflags);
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
	Try(link_target(a, env, scope, req, objects, trans, &artifact));
	Try(cache_commit(a, scope, objects, &artifact, 1));
	*out_linked = !artifact.reused;
	target_end(scope->target, objects, artifact.reused ? NULL : "linked");
	return Ok(NULL);
}

/* ─── Targets ─── */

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

// A target's `.std`, or the Project's.
static const char *target_standard(const Project *proj, const char *own)
{
	return own ? own : proj->std;
}

/* A Test compiles the sources of the executables it tests, so with none of its own
 * it takes theirs. */
static const char *test_standard(const Project *proj, const Test *test, const DepTransitive *trans)
{
	if (test->std) {
		return test->std;
	}
	for (usize i = 0; i < trans->num_tested_exes; ++i) {
		if (trans->tested_exes[i]->std) {
			return trans->tested_exes[i]->std;
		}
	}
	return proj->std;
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

	target_begin();
	Try(generate_config_header(proj, (const Target *)lib, env->project_dir, env->profile));

	if (lib->type != STATIC && lib->type != SHARED) {
		return Err(ERR_UNKNOWN_TARGET, lib->name);
	}

	StrList srcs = {0};
	Try(collect_target_sources(a, lib->name, lib->sources, lib->mods, env->project_dir, &srcs));
	if (!srcs.count) {
		return Err(ERR_TARGET_ZERO_SOURCES, lib->name);
	}

	Try(system_flags(a, env, lib->name, lib->system, &pt->trans, &pt->sys));
	CompileInputs inputs = {
		.cflags			 = lib->cflags,
		.includes		 = lib->includes,
		.public_includes = lib->public_includes,
		.defines		 = lib->defines,
		.public_defines	 = lib->public_defines,
		.mods			 = lib->mods,
		.system_cflags	 = pt->sys.cflags,
	};
	// -fPIC for static libraries too: they may be linked into a shared one.
	pt->flags = compile_flags(a, env, lib->name, &inputs, &pt->trans, true);
	pt->scope = cache_scope(env, CACHE_LIBRARY, lib->name);
	pt->scope.std = target_standard(proj, lib->std);
	Try(record_compile_commands(proj, env, &pt->scope, pt->flags, &srcs));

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
	target_end(lib->name, &pt->objects, artifact.reused ? NULL : "archived");
	return Ok(NULL);
}

static Result plan_executable(
	Arena *a, const Project *proj, const BuildEnv *env, CompilePool *pool, PlannedTarget *pt
) {
	const Executable *exe = (const Executable *)pt->target;
	target_begin();
	Try(generate_config_header(proj, (const Target *)exe, env->project_dir, env->profile));

	const char *root = resolve_executable_root(exe, env->project_dir);
	if (exe->root && !root) {
		return Err(ERR_TARGET_NO_ROOT, exe->name, exe->root);
	}

	if ((!exe->sources || !exe->sources[0]) && !root && (!exe->mods || !exe->mods[0])) {
		return Err(ERR_TARGET_NO_SOURCES, exe->name);
	}

	StrList srcs = {0};
	Try(collect_target_sources(a, exe->name, exe->sources, exe->mods, env->project_dir, &srcs));

	// If the root wasn't already matched by a glob, append it.
	if (root) {
		const char *full_root_path = rnstr_path(a, env->project_dir, root, NULL);
		bool found = false;
		for (usize k = 0; k < srcs.count && !found; ++k) {
			found = strcmp(srcs.items[k], full_root_path) == 0;
		}
		if (!found) {
			Try(strlist_push(a, &srcs, full_root_path));
		}
	}

	if (!srcs.count) {
		return Err(ERR_TARGET_ZERO_SOURCES, exe->name);
	}

	Try(system_flags(a, env, exe->name, exe->system, &pt->trans, &pt->sys));
	CompileInputs inputs = {
		.cflags		   = exe->cflags,
		.includes	   = exe->includes,
		.defines	   = exe->defines,
		.mods		   = exe->mods,
		.system_cflags = pt->sys.cflags,
	};
	pt->flags = compile_flags(a, env, exe->name, &inputs, &pt->trans, false);
	pt->scope = cache_scope(env, CACHE_EXECUTABLE, exe->name);
	pt->scope.std = target_standard(proj, exe->std);
	Try(record_compile_commands(proj, env, &pt->scope, pt->flags, &srcs));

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

/* ─── Tests ─── */

static const char *source_stem(Arena *a, const char *path)
{
	const char *base = path_basename(path);
	const char *dot = strrchr(base, '.');
	return dot ? rnstr_sprintf(a, "%.*s", (int)(dot - base), base) : rnstr_dup(a, base);
}

// The Test's own modules, then those of each executable it tests.
static Module **test_mods(Arena *a, const Test *test, const DepTransitive *trans)
{
	usize n = 0;
	for (usize i = 0; test->mods && test->mods[i]; ++i) {
		n++;
	}
	for (usize e = 0; e < trans->num_tested_exes; ++e) {
		for (Module **m = trans->tested_exes[e]->mods; m && *m; ++m) {
			n++;
		}
	}

	Module **mods = arena_alloc(a, (n + 1) * sizeof(*mods));
	usize k = 0;
	for (usize i = 0; test->mods && test->mods[i]; ++i) {
		mods[k++] = test->mods[i];
	}
	for (usize e = 0; e < trans->num_tested_exes; ++e) {
		for (Module **m = trans->tested_exes[e]->mods; m && *m; ++m) {
			mods[k++] = *m;
		}
	}
	mods[k] = NULL;
	return mods;
}

/* Code every test file of the Test links: its modules, and each tested
 * executable's sources and modules without the root, whose main would clash
 * with the test's own. */
static Result collect_shared_sources(
	Arena *a, const Test *test, const DepTransitive *trans, const char *project_dir,
	const StrList *test_files, StrList *out
) {
	StrList all = {0};
	Try(collect_target_sources(a, test->name, NULL, test->mods, project_dir, &all));
	for (usize e = 0; e < trans->num_tested_exes; ++e) {
		const Executable *exe = trans->tested_exes[e];
		StrList exe_srcs = {0};
		Try(collect_target_sources(a, exe->name, exe->sources, exe->mods, project_dir, &exe_srcs));
		const char *root = resolve_executable_root(exe, project_dir);
		const char *root_path = root ? rnstr_path(a, project_dir, root, NULL) : NULL;
		for (usize i = 0; i < exe_srcs.count; ++i) {
			if (!root_path || strcmp(exe_srcs.items[i], root_path) != 0) {
				Try(strlist_push(a, &all, exe_srcs.items[i]));
			}
		}
	}

	for (usize i = 0; i < all.count; ++i) {
		if (!strlist_contains(test_files, all.items[i]) && !strlist_contains(out, all.items[i])) {
			Try(strlist_push(a, out, all.items[i]));
		}
	}
	return Ok(NULL);
}

/* Puts <nour/test.h> beside the Test's config header, and the runner main
 * compiled from it into every test binary. Yields the runner's path. */
static Result write_test_runner(Arena *a, const BuildEnv *env, const char *test)
{
	const char *dir =
		rnstr_path(a, config_include_dir(a, env->project_dir, env->profile, test), "nour", NULL);
	Try(
		write_if_changed(a, rnstr_path(a, dir, "test.h", NULL), rnstr_sv_dup(a, embedded_test_h()))
	);

	const char *runner_path = rnstr_path(a, dir, "test_main.c", NULL);
	Try(write_if_changed(
		a, runner_path,
		"// Auto-generated by Nour. DO NOT EDIT.\n"
		"#ifndef _POSIX_C_SOURCE\n"
		"#define _POSIX_C_SOURCE 200809L\n"
		"#endif\n"
		"#define NOUR_TEST_MAIN\n"
		"#include <nour/test.h>\n"
	));
	return Ok((void *)runner_path);
}

static Result
plan_test(Arena *a, const Project *proj, const BuildEnv *env, CompilePool *pool, PlannedTarget *pt)
{
	const Test *test = (const Test *)pt->target;
	target_begin();
	Try(generate_config_header(proj, pt->target, env->project_dir, env->profile));

	if (!test->sources || !test->sources[0]) {
		return Err(ERR_TARGET_NO_SOURCES, test->name);
	}

	Try(collect_target_sources(a, test->name, test->sources, NULL, env->project_dir, &pt->files));
	if (!pt->files.count) {
		return Err(ERR_TARGET_ZERO_SOURCES, test->name);
	}

	pt->stems = arena_alloc(a, pt->files.count * sizeof(*pt->stems));
	for (usize i = 0; i < pt->files.count; ++i) {
		pt->stems[i] = source_stem(a, pt->files.items[i]);
		for (usize j = 0; j < i; ++j) {
			if (strcmp(pt->stems[i], pt->stems[j]) == 0) {
				return Err(ERR_TEST_DUPLICATE_FILE, test->name, pt->stems[i]);
			}
		}
	}

	StrList srcs = {0};
	Try(collect_shared_sources(a, test, &pt->trans, env->project_dir, &pt->files, &srcs));
	const char *runner = Unwrap(write_test_runner(a, env, test->name));
	Try(strlist_push(a, &srcs, runner));
	pt->num_shared = srcs.count;
	for (usize i = 0; i < pt->files.count; ++i) {
		Try(strlist_push(a, &srcs, pt->files.items[i]));
	}

	Try(system_flags(a, env, test->name, test->system, &pt->trans, &pt->sys));
	CompileInputs inputs = {
		.cflags		   = test->cflags,
		.includes	   = test->includes,
		.defines	   = test->defines,
		.mods		   = test_mods(a, test, &pt->trans),
		.system_cflags = pt->sys.cflags,
	};
	pt->flags = compile_flags(a, env, test->name, &inputs, &pt->trans, false);
	pt->scope = cache_scope(env, CACHE_TEST, test->name);
	pt->scope.std = test_standard(proj, test, &pt->trans);
	Try(record_compile_commands(proj, env, &pt->scope, pt->flags, &srcs));

	return cache_find_objects(a, &pt->scope, pt->flags, srcs.items, srcs.count, pool, &pt->objects);
}

static Result finish_test(
	Arena *a, const BuildEnv *env, const PlannedTarget *pt, Arena *out_arena, TestBinaries *out
) {
	const Test *test = (const Test *)pt->target;
	const char *bin_dir = rnstr_path(a, env->project_dir, env->out_dir, "tests", test->name, NULL);
	Try(fs_create_dir(bin_dir));

	usize nfiles = pt->files.count;
	usize num_shared = pt->num_shared;
	TestBinary *items = arena_alloc(out_arena, (out->count + nfiles) * sizeof(*items));
	if (out->count) {
		memcpy(items, out->items, out->count * sizeof(*items));
	}
	out->items = items;

	// Each binary links the shared objects plus its own file's object.
	const char **objs = arena_alloc(a, (num_shared + 1) * sizeof(*objs));
	const char **deps = arena_alloc(a, (num_shared + 1) * sizeof(*deps));
	memcpy(objs, pt->objects.objects, num_shared * sizeof(*objs));
	memcpy(deps, pt->objects.depfiles, num_shared * sizeof(*deps));

	CachedArtifact *artifacts = arena_alloc(a, nfiles * sizeof(*artifacts));
	usize reused = 0;
	for (usize i = 0; i < nfiles; ++i) {
		objs[num_shared] = pt->objects.objects[num_shared + i];
		deps[num_shared] = pt->objects.depfiles[num_shared + i];
		CachedObjects one = {.objects = objs, .depfiles = deps, .count = num_shared + 1};

		const char *path = rnstr_path(out_arena, bin_dir, pt->stems[i], NULL);
		LinkRequest req = {
			 .kind		  = LINK_EXECUTABLE,
			 .out_name	  = pt->stems[i],
			 .out_path	  = path,
			 .driver_args = "",
			 .flags		  = pt->flags,
			 .ldflags	  = test->ldflags,
			 .system_libs = pt->sys.libs,
		 };
		Try(link_target(a, env, &pt->scope, &req, &one, &pt->trans, &artifacts[i]));
		reused += artifacts[i].reused;

		out->items[out->count++] = (TestBinary){
			.test	= test,
			.source = rnstr_dup(out_arena, pt->files.items[i]),
			.path	= path,
		};
	}

	Try(cache_commit(a, &pt->scope, &pt->objects, artifacts, nfiles));
	target_end(
		test->name, &pt->objects, rnstr_sprintf(a, "%zu/%zu test links reused", reused, nfiles)
	);
	return Ok(NULL);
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
	const Toolchain *tc = NULL;
	for (Toolchain **it = proj->toolchains; build_toolchain && it && *it; ++it) {
		if (strcmp((*it)->name, build_toolchain) == 0) {
			tc = *it;
		}
	}
	// Unknown names fail in the build.
	if (!tc) {
		return Ok(NULL);
	}
	arena_scratch(a, 1024);
	const char *triple = foreign_triple(&a, proj, tc);
	if (!triple) {
		return Ok(NULL);
	}
	return Err(ERR_TOOLCHAIN_NOT_RUNNABLE, tc->name, triple);
}

// Whether the program a command starts with exists: the command may carry arguments.
static bool tool_exists(Arena *a, const char *command, const char **program)
{
	*program = rnstr_sv_dup(a, sv_new(command, strcspn(command, " \t")));
	// A path is taken as given; fs_find_program does not check that it is there.
	return strchr(*program, '/') ? fs_is_executable(*program) :
								   fs_find_program(a, *program) != NULL;
}

/* Whether `cc` turns down --target, as gcc does. Read from what it says: with
 * --version, gcc complains and still succeeds. */
static bool rejects_target_flag(Arena *a, const char *cc, const char *target)
{
	const char *command =
		rnstr_sprintf(a, "%s --version --target=%s 2>&1 >/dev/null", cc, sh_quote(a, target));
	FILE *p = popen(command, "r");
	if (!p) {
		return false;
	}
	bool rejected = false;
	char line[512];
	while (fgets(line, sizeof(line), p)) {
		rejected = rejected || strstr(line, "--target");
	}
	pclose(p);
	return rejected;
}

// A toolchain that names a machine, and whose compiler exists, before anything compiles.
static Result check_toolchain(Arena *a, const Project *proj, const BuildEnv *env)
{
	if (!env->toolchain) {
		return Ok(NULL);
	}
	if (!env->tc) {
		const char *names = "";
		for (Toolchain **it = proj->toolchains; it && *it; ++it) {
			names = rnstr_sprintf(a, "%s%s%s", names, names[0] ? ", " : "", (*it)->name);
		}
		return Err(ERR_TOOLCHAIN_UNKNOWN, env->toolchain, names[0] ? names : "none");
	}
	if (!env->tc->target && !env->tc->cc) {
		return Err(ERR_TOOLCHAIN_INCOMPLETE, env->toolchain);
	}
	const char *program = NULL;
	if (env->tc->ar && !tool_exists(a, env->tc->ar, &program)) {
		return Err(ERR_TOOLCHAIN_AR_NOT_FOUND, env->toolchain, program);
	}
	if (!tool_exists(a, env->cc, &program)) {
		return Err(ERR_TOOLCHAIN_CC_NOT_FOUND, env->toolchain, program);
	}
	// A compiler not handed --target builds for its own machine, whatever .target says.
	const char *machine = NULL;
	if (env->tc->target && env->tc->cc && !takes_target_flag(env->tc) &&
		compiler_triple(a, env->cc, &machine) && other_machine(a, machine, env->tc->target)) {
		return Err(
			ERR_TOOLCHAIN_CC_WRONG_MACHINE, env->toolchain, env->tc->target, env->cc, machine
		);
	}
	// With no .cc of its own, the Project's compiler is handed --target.
	if (env->tc->target && !env->tc->cc && rejects_target_flag(a, env->cc, env->tc->target)) {
		return Err(ERR_TOOLCHAIN_CC_NO_TARGET, env->toolchain, env->cc);
	}
	return Ok(NULL);
}

/* What every build shares: a checked profile, an absolute project directory, the
 * cache lock and the identified compiler. `abs_dir` holds the directory. */
static Result begin_build(
	Arena *a, const Project *proj, const char *project_dir, const char *profile,
	char abs_dir[PATH_MAX], CacheLock *lock, BuildEnv *env, FsHome *home
) {
	// Profiles label directories and shell commands — forbid anything
	// that could inject into either.
	if (profile && profile[0] && !is_valid_profile(profile)) {
		return Err(ERR_INVALID_PROFILE, profile);
	}

	// Normalize to an absolute path so source, object and output paths do not
	// depend on the working directory. Keep the original if it vanished mid-run.
	if (!realpath(project_dir, abs_dir)) {
		snprintf(abs_dir, PATH_MAX, "%s", project_dir);
	}
	// A relative path in a flag or a compiler's name means one in the project,
	// wherever `nour` was started from.
	Try(fs_enter_dir(abs_dir, home));

	build_env_init(env, proj, abs_dir, profile, NULL);
	Try(check_profile(a, proj, env));
	Try(check_toolchain(a, proj, env));

	// Held for the whole build so `nour gc` cannot run under it.
	Try(cache_lock_build(abs_dir, lock));

	// The compiler is identified once for the whole build.
	Try(cache_compiler_id(a, env->cc, &env->compiler_id));
	return fs_create_dir(rnstr_path(a, abs_dir, env->out_dir, NULL));
}

/* Plans each of `count` targets into `planned`, queueing what is missing in `pool`. */
static Result plan_targets(
	Arena *a, const Project *proj, const BuildEnv *env, CompilePool *pool, Target **targets,
	usize count, PlannedTarget *planned
) {
	for (usize i = 0; i < count; ++i) {
		PlannedTarget *pt = &planned[i];
		*pt				  = (PlannedTarget){.target = targets[i]};
		Try(deps_collect_transitive(proj, pt->target, a, &pt->trans));

		if (pt->target->kind == T_EXECUTABLE) {
			Try(plan_executable(a, proj, env, pool, pt));
		} else if (pt->target->kind == T_LIBRARY) {
			Try(plan_library(a, proj, env, pool, pt));
		} else if (pt->target->kind == T_TEST) {
			Try(plan_test(a, proj, env, pool, pt));
		} else {
			return Err(ERR_UNKNOWN_TARGET, pt->target->name);
		}
	}
	return Ok(NULL);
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

Result build_target(
	const Project *proj, const char *project_dir, const char *target_name, const char *profile
) {
	arena_scratch(a, 64 * 1024);
	if (!proj->targets) {
		// Nothing to build, but a mistyped profile is still an error.
		BuildEnv env;
		build_env_init(&env, proj, project_dir, profile, NULL);
		return check_profile(&a, proj, &env);
	}

	char abs_dir[PATH_MAX];
	CacheLock lock __attribute__((cleanup(cache_unlock))) = CACHE_LOCK_NONE;
	BuildEnv env;
	FsHome home __attribute__((cleanup(fs_leave_dir))) = {0};
	Try(begin_build(&a, proj, project_dir, profile, abs_dir, &lock, &env, &home));
	SystemLibs system = {
		.arena	  = &a,
		.work_dir = rnstr_path(&a, abs_dir, ".nour", NULL),
		.sysroot  = toolchain_sysroot(&a, &env),
	};
	env.system = &system;

	DepPlan plan = {0};
	Try(deps_resolve(proj, target_name, &a, &plan));
	GitPaths gits __attribute__((cleanup(gits_restore))) = {0};
	Try(gits_prepare(&a, proj, env.project_dir, plan.targets, plan.count, build_events, &gits));
	ActionQueue actions = {0};
	Try(run_before_actions(&a, &env, plan.targets, plan.count, &actions));
	Try(check_prebuilt(&env, plan.targets, plan.count));
	Try(check_target_os(&env, plan.targets, plan.count));
	Try(resolve_system(&env, plan.targets, plan.count));

	// Every compile first, from one pool; then archives and links in plan order,
	// so each link finds the outputs of the targets before it.
	PlannedTarget *planned = arena_alloc(&a, (plan.count ? plan.count : 1) * sizeof(*planned));
	CompilePool pool = compile_pool();
	Try(plan_targets(&a, proj, &env, &pool, plan.targets, plan.count, planned));
	Try(cache_compile(&a, &pool));
	return finish_targets(&a, &env, planned, plan.count, &actions);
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
	char abs_dir[PATH_MAX];
	CacheLock lock __attribute__((cleanup(cache_unlock))) = CACHE_LOCK_NONE;
	BuildEnv env;
	FsHome home __attribute__((cleanup(fs_leave_dir))) = {0};
	Try(begin_build(&a, proj, project_dir, profile, abs_dir, &lock, &env, &home));
	SystemLibs system = {
		.arena	  = &a,
		.work_dir = rnstr_path(&a, abs_dir, ".nour", NULL),
		.sysroot  = toolchain_sysroot(&a, &env),
	};
	env.system = &system;

	usize num_tests = 0;
	for (void **t = proj->tests; *t; ++t) {
		num_tests++;
	}
	DepPlan *plans = arena_alloc(&a, num_tests * sizeof(*plans));
	GitPaths gits __attribute__((cleanup(gits_restore))) = {0};
	Target **tests = arena_alloc(&a, num_tests * sizeof(*tests));
	usize num_selected = 0, num_deps = 0;
	for (void **t = proj->tests; *t; ++t) {
		Test *test = *t;
		if (test_name && test_name[0] && (!test->name || strcmp(test->name, test_name) != 0)) {
			continue;
		}
		DepPlan *plan = &plans[num_selected];
		*plan		  = (DepPlan){0};
		Try(deps_resolve_test(proj, test, &a, plan));
		Try(
			gits_prepare(&a, proj, env.project_dir, plan->targets, plan->count, build_events, &gits)
		);
		tests[num_selected++] = (Target *)test;
		num_deps += plan->count;
	}
	if (!num_selected) {
		return Err(ERR_TARGET_NOT_FOUND, test_name, proj->name);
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
	ActionQueue actions = {0};
	Try(run_before_actions(&a, &env, parts, num_parts, &actions));
	for (usize s = 0; s < num_selected; ++s) {
		Try(check_prebuilt(&env, plans[s].targets, plans[s].count));
		Try(check_target_os(&env, plans[s].targets, plans[s].count));
		Try(resolve_system(&env, plans[s].targets, plans[s].count));
	}
	Try(resolve_system(&env, tests, num_selected));

	Target **order = arena_alloc(&a, (num_parts + num_selected) * sizeof(*order));
	usize num_libs = 0;
	for (usize i = 0; i < num_parts; ++i) {
		if (parts[i]->kind == T_LIBRARY) {
			order[num_libs++] = parts[i];
		}
	}
	memcpy(order + num_libs, tests, num_selected * sizeof(*order));
	usize count = num_libs + num_selected;

	PlannedTarget *planned = arena_alloc(&a, count * sizeof(*planned));
	CompilePool pool = compile_pool();
	Try(plan_targets(&a, proj, &env, &pool, order, count, planned));
	Try(cache_compile(&a, &pool));
	Try(finish_targets(&a, &env, planned, num_libs, NULL));
	for (usize i = num_libs; i < count; ++i) {
		Try(finish_test(&a, &env, &planned[i], out_arena, out));
	}
	return Ok(NULL);
}

Result build_project(const Project *proj, const char *project_dir)
{
	return build_target(proj, project_dir, NULL, "debug");
}
