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
	const char *prof = (profile && profile[0]) ? profile : "debug";
	return rnstr_path(a, project_dir, ".nour", "config", prof, target, NULL);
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
	const char *prof_str = (profile && profile[0]) ? profile : "debug";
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
	const char *tmp = rnstr_sprintf(&a, "%s.tmp.%ld", header_path, (long)getpid());
	Try(fs_write_file(tmp, content));
	defer(remove, tmp);
	if (rename(tmp, header_path)) {
		return Err(ERR_FILE_WRITE, header_path);
	}
	return Ok(NULL);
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
	const char *p = (profile && profile[0]) ? profile : "debug";
	if (strcmp(p, "debug") == 0) {
		strbuf_printf(a, " -g");
	} else if (strcmp(p, "release") == 0) {
		strbuf_printf(a, " -O2 -DNDEBUG");
	}
	// Named custom profiles carry no implicit toolchain flags; they surface
	// through NOUR_BUILD_PROFILE / NOUR_PROFILE_<NAME> macros only.
}

static void
append_lib_compile_flags(Arena *a, const Library *lib, const char *project_dir, const char *profile)
{
	if (lib->cflags) {
		for (const char **f = lib->cflags; *f; ++f) {
			strbuf_printf(a, " %s", *f);
		}
	}

	strbuf_printf(a, " -I%s", sh_quote(a, config_include_dir(a, project_dir, profile, lib->name)));

	if (lib->includes) {
		for (const char **inc = lib->includes; *inc; ++inc) {
			strbuf_printf(a, " -I%s", sh_quote(a, rnstr_path(a, project_dir, *inc, NULL)));
		}
	}

	if (lib->public_includes) {
		for (const char **inc = lib->public_includes; *inc; ++inc) {
			strbuf_printf(a, " -I%s", sh_quote(a, rnstr_path(a, project_dir, *inc, NULL)));
		}
	}

	if (lib->mods) {
		for (usize i = 0; lib->mods[i]; ++i) {
			collect_module_includes(a, lib->mods[i], project_dir, 0);
		}
	}

	if (lib->defines) {
		for (const char **d = lib->defines; *d; ++d) {
			strbuf_printf(a, " -D%s", sh_quote(a, *d));
		}
	}

	if (lib->public_defines) {
		for (const char **d = lib->public_defines; *d; ++d) {
			strbuf_printf(a, " -D%s", sh_quote(a, *d));
		}
	}
}

static const char *lib_archive_prefix(const char *name)
{
	return (strncmp(name, "lib", 3) == 0) ? "" : "lib";
}

static void append_public_flags(Arena *a, const DepTransitive *trans, const char *project_dir)
{
	for (usize i = 0; i < trans->num_includes; ++i) {
		strbuf_printf(
			a, " -I%s", sh_quote(a, rnstr_path(a, project_dir, trans->public_includes[i], NULL))
		);
	}
	for (usize i = 0; i < trans->num_defines; ++i) {
		strbuf_printf(a, " -D%s", sh_quote(a, trans->public_defines[i]));
	}
}

static const char *
lib_out_path(Arena *a, const Library *l, const char *project_dir, const char *build_dir)
{
	const char *name = rnstr_sprintf(
		a, "%s%s%s", lib_archive_prefix(l->name), l->name, (l->type == STATIC) ? ".a" : ".so"
	);
	return rnstr_path(a, project_dir, build_dir, name, NULL);
}

static void append_dep_linkargs(
	Arena *a, const DepTransitive *trans, const char *project_dir, const char *build_dir
) {
	// Static archives: dependents before dependencies (trans order).
	for (usize i = 0; i < trans->num_static_libs; ++i) {
		strbuf_printf(
			a, " %s", sh_quote(a, lib_out_path(a, trans->static_libs[i], project_dir, build_dir))
		);
	}

	// Shared libraries: -L + -l, with $ORIGIN rpath for sibling runtime layout.
	if (trans->num_shared_libs > 0) {
		strbuf_printf(a, " -L%s", sh_quote(a, rnstr_path(a, project_dir, build_dir, NULL)));
		for (usize i = 0; i < trans->num_shared_libs; ++i) {
			const Library *l = trans->shared_libs[i];
			const char *lname = (strncmp(l->name, "lib", 3) == 0) ? l->name + 3 : l->name;
			strbuf_printf(a, " -l%s", lname);
		}
		// $ORIGIN serves copies of the outputs. Run through the output symlink it
		// resolves into the store, so the output directory is listed too.
		strbuf_printf(
			a, " -Wl,-rpath,'$ORIGIN' -Xlinker -rpath -Xlinker %s",
			sh_quote(a, rnstr_path(a, project_dir, build_dir, NULL))
		);
	}

	for (usize i = 0; i < trans->num_ldflags; ++i) {
		strbuf_printf(a, " %s", trans->ldflags[i]);
	}
}

typedef struct {
	const char **paths;
	const char **deps; // each object's dependency record
	const char	*quoted; // shell-quoted and space-separated, with a leading space
	usize		 count;
	usize		 reused;
} Objects;

// Fetches one stored object per source.
static Result compile_objects(
	Arena *a, const CacheScope *scope, const StrList *srcs, const char *flags, Objects *out
) {
	out->count = srcs->count;
	out->paths = arena_alloc(a, srcs->count * sizeof(*out->paths));
	out->deps = arena_alloc(a, srcs->count * sizeof(*out->deps));
	Try(cache_objects(
		a, scope, flags, srcs->items, srcs->count, out->paths, out->deps, &out->reused
	));

	strbuf_open(a);
	for (usize k = 0; k < out->count; ++k) {
		strbuf_printf(a, " %s", sh_quote(a, out->paths[k]));
	}
	out->quoted = strbuf_finish(a);
	return Ok(NULL);
}

static void report_target(const char *target, const Objects *objs, const char *outcome)
{
	printf("✓ %s: %zu/%zu objects reused, %s\n", target, objs->reused, objs->count, outcome);
	fflush(stdout); // keep order with compiler and linker output
}

// Links a target, or reuses the stored result of an identical link.
static Result link_target(
	Arena *a, const CacheScope *scope, const char *out_name, const char *mode, const char *flags,
	const Objects *objs, const char **ldflags, const DepTransitive *trans, const char *build_dir
) {
	const char *project_dir = scope->project_dir;

	strbuf_open(a);
	if (ldflags) {
		for (const char **ld = ldflags; *ld; ++ld) {
			strbuf_printf(a, " %s", *ld);
		}
	}
	// Dependency archives / shared libs / propagated ldflags go after the
	// objects that reference them (GNU ld resolves left to right).
	append_dep_linkargs(a, trans, project_dir, build_dir);
	const char *args = strbuf_finish(a);

	usize own = 0;
	while (ldflags && ldflags[own]) {
		own++;
	}
	const char **all_ldflags = arena_alloc(a, (own + trans->num_ldflags) * sizeof(*all_ldflags));
	for (usize i = 0; i < own; ++i) {
		all_ldflags[i] = ldflags[i];
	}
	for (usize i = 0; i < trans->num_ldflags; ++i) {
		all_ldflags[own + i] = trans->ldflags[i];
	}

	usize num_deps = trans->num_static_libs + trans->num_shared_libs;
	const char **deps = arena_alloc(a, num_deps * sizeof(*deps));
	for (usize i = 0; i < num_deps; ++i) {
		const Library *l = (i < trans->num_static_libs) ?
							   trans->static_libs[i] :
							   trans->shared_libs[i - trans->num_static_libs];
		deps[i] = lib_out_path(a, l, project_dir, build_dir);
	}

	const char *out_path = rnstr_path(a, project_dir, build_dir, out_name, NULL);
	LinkJob job = {
				 .out_name		  = out_name,
				 .mode			  = mode,
				 .flags			  = flags,
				 .objs			  = objs->paths,
				 .num_objs		  = objs->count,
				 .args			  = args,
				 .ldflags		  = all_ldflags,
				 .num_ldflags	  = own + trans->num_ldflags,
				 .dep_outputs	  = deps,
				 .num_dep_outputs = num_deps,
	 };
	bool reused = false;
	const char *entry = NULL;
	Try(cache_link(a, scope, &job, out_path, &reused, &entry));
	Try(cache_commit(a, scope, objs->paths, objs->deps, objs->count, entry));
	report_target(scope->target, objs, reused ? "reused link" : "linked");
	return Ok(NULL);
}

static Result build_library(
	const Library *lib, const Project *proj, const char *project_dir, const char *profile,
	const DepTransitive *trans, const char *compiler_id
) {
	const char *cc = (proj->cc && proj->cc[0]) ? proj->cc : "cc";

	// Outputs live under <build_dir>/<profile> so profiles never collide.
	char out_dir_buf[96];
	project_out_dir(out_dir_buf, sizeof(out_dir_buf), proj, profile);
	const char *build_dir = out_dir_buf;

	Try(generate_config_header(proj, (const Target *)lib, project_dir, profile));

	if ((!lib->sources || !lib->sources[0]) && (!lib->mods || !lib->mods[0])) {
		return Err(ERR_TARGET_NO_SOURCES, lib->name);
	}
	if (lib->type != STATIC && lib->type != SHARED) {
		return Err(ERR_UNKNOWN_TARGET, lib->name);
	}

	arena_scratch(a, 16 * 1024);

	const char *ext = (lib->type == STATIC) ? ".a" : ".so";
	const char *out_name =
		rnstr_sprintf(&a, "%s%s%s", lib_archive_prefix(lib->name), lib->name, ext);
	const char *out_path = rnstr_path(&a, project_dir, build_dir, out_name, NULL);

	StrList srcs __attribute__((cleanup(strlist_free))) = {0};
	Try(collect_target_sources(&a, lib->name, lib->sources, lib->mods, project_dir, &srcs));
	if (!srcs.count) {
		return Err(ERR_TARGET_ZERO_SOURCES, lib->name);
	}

	// -fPIC for static libraries too: they may be linked into a shared one.
	strbuf_open(&a);
	append_lib_compile_flags(&a, lib, project_dir, profile);
	append_public_flags(&a, trans, project_dir);
	append_profile_flags(&a, profile);
	strbuf_printf(&a, " -fPIC");
	const char *flags = strbuf_finish(&a);

	CacheScope scope = {
		.cc			 = cc,
		.compiler_id = compiler_id,
		.project_dir = project_dir,
		.profile	 = (profile && profile[0]) ? profile : "debug",
		.kind		 = "lib",
		.target		 = lib->name,
	};
	Objects objs = {0};
	Try(compile_objects(&a, &scope, &srcs, flags, &objs));

	if (lib->type == SHARED) {
		const char *mode = " -shared";
#ifdef __APPLE__
		// The install name defaults to the -o path, which is a temporary one.
		mode = rnstr_sprintf(
			&a, " -shared -Xlinker -install_name -Xlinker %s", sh_quote(&a, out_path)
		);
#endif
		return link_target(
			&a, &scope, out_name, mode, flags, &objs, lib->ldflags, trans, build_dir
		);
	}

	// Static archives defer their own deps to the final executable link.
	bool reused = false;
	const char *entry = NULL;
	Try(cache_archive(&a, &scope, out_name, objs.paths, objs.count, out_path, &reused, &entry));
	Try(cache_commit(&a, &scope, objs.paths, objs.deps, objs.count, entry));
	report_target(lib->name, &objs, reused ? "reused archive" : "archived");
	return Ok(NULL);
}

static Result build_executable(
	const Executable *exe, const Project *proj, const char *project_dir, const char *profile,
	const DepTransitive *trans, const char *compiler_id
) {
	const char *cc = (proj->cc && proj->cc[0]) ? proj->cc : "cc";

	// Outputs live under <build_dir>/<profile> so profiles never collide.
	char out_dir_buf[96];
	project_out_dir(out_dir_buf, sizeof(out_dir_buf), proj, profile);
	const char *build_dir = out_dir_buf;

	Try(generate_config_header(proj, (const Target *)exe, project_dir, profile));

	const char *root = resolve_executable_root(exe, project_dir);
	if (exe->root && !root) {
		return Err(ERR_TARGET_NO_ROOT, exe->name, exe->root);
	}

	if ((!exe->sources || !exe->sources[0]) && !root && (!exe->mods || !exe->mods[0])) {
		return Err(ERR_TARGET_NO_SOURCES, exe->name);
	}

	arena_scratch(a, 16 * 1024);

	StrList srcs __attribute__((cleanup(strlist_free))) = {0};
	Try(collect_target_sources(&a, exe->name, exe->sources, exe->mods, project_dir, &srcs));

	// If the root wasn't already matched by a glob, append it.
	if (root) {
		const char *full_root_path = rnstr_sprintf(&a, "%s/%s", project_dir, root);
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

	strbuf_open(&a);

	// Cflags
	if (exe->cflags) {
		for (const char **f = exe->cflags; *f; ++f) {
			strbuf_printf(&a, " %s", *f);
		}
	}

	// Generated header include path
	strbuf_printf(
		&a, " -I%s", sh_quote(&a, config_include_dir(&a, project_dir, profile, exe->name))
	);

	// Includes
	if (exe->includes) {
		for (const char **inc = exe->includes; *inc; ++inc) {
			strbuf_printf(&a, " -I%s", sh_quote(&a, rnstr_path(&a, project_dir, *inc, NULL)));
		}
	}

	// Module includes
	if (exe->mods) {
		for (usize i = 0; exe->mods[i]; ++i) {
			collect_module_includes(&a, exe->mods[i], project_dir, 0);
		}
	}

	// Defines
	if (exe->defines) {
		for (const char **d = exe->defines; *d; ++d) {
			strbuf_printf(&a, " -D%s", sh_quote(&a, *d));
		}
	}

	// Transitive include dirs / defines from dependencies.
	append_public_flags(&a, trans, project_dir);

	// Profile flags (debug -> -g, release -> -O2 -DNDEBUG).
	append_profile_flags(&a, profile);
	const char *flags = strbuf_finish(&a);

	CacheScope scope = {
		.cc			 = cc,
		.compiler_id = compiler_id,
		.project_dir = project_dir,
		.profile	 = (profile && profile[0]) ? profile : "debug",
		.kind		 = "exe",
		.target		 = exe->name,
	};
	Objects objs = {0};
	Try(compile_objects(&a, &scope, &srcs, flags, &objs));

	return link_target(&a, &scope, exe->name, "", flags, &objs, exe->ldflags, trans, build_dir);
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

	char prof_buf[96];
	project_out_dir(prof_buf, sizeof(prof_buf), proj, profile);

	const char *build_dir = prof_buf;
	arena_scratch(a, 256);
	const char *build_path = rnstr_sprintf(&a, "%s/%s", project_dir, build_dir);
	Result r = fs_create_dir(build_path);
	Try(r);

	DepPlan plan = {0};
	Try(deps_resolve(proj, target_name, &a, &plan));

	const char *cc = (proj->cc && proj->cc[0]) ? proj->cc : "cc";
	const char *compiler_id = NULL;
	Try(cache_compiler_id(&a, cc, &compiler_id));

	for (usize i = 0; i < plan.count; ++i) {
		Target *target = plan.targets[i];
		{
			// ta owns the transitive flag data for this build; it must
			// outlive the build_c call below.
			arena_scratch(ta, 4096);
			DepTransitive trans = {0};
			Try(deps_collect_transitive(proj, target, &ta, &trans));

			if (target->kind == T_EXECUTABLE) {
				Try(build_executable(
					(Executable *)target, proj, project_dir, profile, &trans, compiler_id
				));
			} else if (target->kind == T_LIBRARY) {
				Try(build_library(
					(Library *)target, proj, project_dir, profile, &trans, compiler_id
				));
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
