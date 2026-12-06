#include "cmd.h"
#include "arena.h"
#include "builder.h"
#include "cache.h"
#include "fs.h"
#include "loader.h"
#include "parser.h"
#include "str.h"
#include "templates.h"
#include "theme.h"
#include "ui.h"
#include "utils.h"

#include <nour/config.h>
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BUILD_FLAGS                                                                             \
	{                                                                                           \
		{"dir", 'C', FLAG_STR, .val.s = ".", "project directory", "<path>"},                    \
		{"target", 't', FLAG_STR, .val.s = "", "specific build target", "<name>"},              \
		{"profile", 'p', FLAG_STR, .val.s = "", "build profile (e.g. debug, release, staging)", \
		 "<name>"},                                                                             \
		{"release", 'r', FLAG_BOOL, .val.b = false, "shorthand for --profile release"},         \
		FLAG_END,                                                                               \
	}

Command new_cmd = {
	.name	= "new",
	.alias	= "n",
	.usage	= "Create a new project directory",
	.action = cmd_new,
};

Command init_cmd = {
	.name	= "init",
	.alias	= "i",
	.usage	= "Initialize current directory as a project",
	.action = cmd_init,
};

Command build_cmd = {
	.name	= "build",
	.alias	= "b",
	.usage	= "Compile the project",
	.action = cmd_build,
	.flags	= BUILD_FLAGS,
};

Command run_cmd = {
	.name  = "run",
	.alias = "r",
	.usage = "Build and run the executable binary",
	.description =
		"Builds then runs the target binary.\nPass '--' to forward arguments to the executable.",
	.action = cmd_run,
	.flags	= BUILD_FLAGS,
};

Command gc_cmd = {
	.name	= "gc",
	.usage	= "Remove unused build cache entries",
	.action = cmd_gc,
	.flags	= {
		 {"dir", 'C', FLAG_STR, .val.s = ".", "project directory", "<path>"},
		 FLAG_END,
	 },
};

Command clean_cmd = {
	.name	= "clean",
	.usage	= "Remove build artifacts and build directory",
	.action = cmd_clean,
	.flags	= {
		 {"dir", 'C', FLAG_STR, .val.s = ".", "project directory", "<path>"},
		 FLAG_END,
	 },
};

static Result scaffold_project(const char *name, const char *base_dir)
{
	arena_scratch(a, 4096);

	const char *src_dir = rnstr_sprintf(&a, "%s/src", base_dir);
	const char *nour_file = rnstr_sprintf(&a, "%s/project.nour", base_dir);
	const char *main_file = rnstr_sprintf(&a, "%s/src/main.c", base_dir);
	const char *gitignore_file = rnstr_sprintf(&a, "%s/.gitignore", base_dir);

	Try(fs_create_dir(src_dir));
	ui_created(src_dir);

	const char *manifest = rnstr_sprintf(&a, MANIFEST_TEMPLATE, name, name, name);
	Try(fs_write_file(nour_file, manifest));
	ui_created(nour_file);

	const char *main_src = rnstr_sprintf(&a, MAIN_TEMPLATE, name);
	Try(fs_write_file(main_file, main_src));
	ui_created(main_file);

	Try(fs_write_file(gitignore_file, GITIGNORE_TEMPLATE));
	ui_created(gitignore_file);

	return Ok(NULL);
}

Result cmd_new(Context *ctx)
{
	if (ctx->n_args < 1) {
		return Err(ERR_MISSING_NAME, "new", ctx->cli->name, "new");
	}

	const char *project_name = ctx->args[0];
	if (!is_valid_name(project_name)) {
		return Err(ERR_INVALID_NAME, project_name);
	}

	if (fs_dir_exists(project_name)) {
		return Err(ERR_DIR_EXISTS, project_name);
	}

	Try(fs_create_dir(project_name));
	ui_created(project_name);

	Try(scaffold_project(project_name, project_name));
	printf("\n");
	ui_success("Project '%s' created successfully!", project_name);
	ui_next_steps(project_name, "nour run");
	return Ok(NULL);
}

Result cmd_init(Context *ctx)
{
	char cwd[PATH_MAX];
	if (!getcwd(cwd, sizeof(cwd)))
		return Err(ERR_GETCWD);

	char *project_name = strrchr(cwd, '/');
	project_name = project_name ? project_name + 1 : cwd;

	if (ctx->n_args > 0) {
		project_name = (char *)ctx->args[0];
	}

	if (!is_valid_name(project_name)) {
		return Err(ERR_INVALID_NAME, project_name);
	}

	if (fs_file_exists("project.nour")) {
		return Err(ERR_FILE_EXISTS, "project.nour");
	}

	Try(scaffold_project(project_name, "."));
	printf("\n");
	ui_success("Initialized Nour project in current directory.");
	ui_next_steps(NULL, "nour run");
	return Ok(NULL);
}

static f64 time_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (f64)ts.tv_sec * 1000.0 + (f64)ts.tv_nsec / 1000000.0;
}

static const char *resolve_profile(Context *ctx)
{
	const char *p = flag(ctx, "profile", "");
	if (p && p[0])
		return p;

	bool is_release = flag(ctx, "release", false);
	return is_release ? "release" : "debug";
}

typedef struct {
	f64 preprocess_ms;
	f64 load_ms;
} ManifestTiming;

/* Preprocesses project.nour into .nour/project.nour.c and compiles that into
 * .nour/libnour.so. Each is rewritten only when it changes, so repeated
 * commands keep the shared object and skip the compile. */
static Result
prepare_manifest(Arena *a, const char *project_dir, ManifestTiming *timing, const char **out_so)
{
	const char *nour_path = rnstr_path(a, project_dir, "project.nour", NULL);
	if (!fs_file_exists(nour_path)) {
		return Err(ERR_FILE_NOT_FOUND, nour_path);
	}
	const char *dot_nour = rnstr_path(a, project_dir, ".nour", NULL);
	const char *c_path = rnstr_path(a, dot_nour, "project.nour.c", NULL);
	const char *so_path = rnstr_path(a, dot_nour, "libnour.so", NULL);
	Try(fs_create_dir(dot_nour));

	f64 start = time_ms();
	char *generated = NULL;
	Try(preprocess_file(nour_path, &generated));
	defer(free, generated);

	char *existing = NULL;
	Result read = fs_read_file(a, c_path, &existing);
	result_free(&read); // a missing file is simply written
	bool changed = !read.ok || strcmp(existing, generated) != 0;
	if (changed) {
		Try(fs_write_file_atomic(a, c_path, generated));
	}
	timing->preprocess_ms = time_ms() - start;

	start = time_ms();
	if (changed || !fs_is_up_to_date(so_path, c_path)) {
		Try(compile_manifest(c_path, so_path));
	}
	timing->load_ms = time_ms() - start;

	*out_so = so_path;
	return Ok(NULL);
}

// The target named `name`; `*out` stays NULL when no name is given.
static Result find_target(const Project *proj, const char *name, Target **out)
{
	*out = NULL;
	if (!name || !name[0]) {
		return Ok(NULL);
	}
	for (void **t = proj->targets; t && *t; ++t) {
		if (strcmp(((Target *)*t)->name, name) == 0) {
			*out = (Target *)*t;
			return Ok(NULL);
		}
	}
	return Err(ERR_TARGET_NOT_FOUND, name, proj->name);
}

// What `nour clean` removes besides .nour itself. Best effort: a build is not
// failed for it.
static void record_clean_list(Arena *a, const char *project_dir, const Project *proj)
{
	const char *path = rnstr_path(a, project_dir, ".nour", "clean", NULL);
	Result r = fs_write_file(path, rnstr_sprintf(a, "%s\n.nour\n", project_build_dir(proj)));
	result_free(&r);
}

/* The executable `nour run` starts: the named target, or the project's only
 * executable. `*out_bin` stays NULL when there is none. */
static Result run_target_path(
	Arena *a, const Project *proj, const char *project_dir, const char *profile,
	const Target *named, const char **out_bin
) {
	*out_bin		   = NULL;
	const char *target = named ? named->name : NULL;
	if (!target) {
		usize executables = 0;
		for (void **t = proj->targets; t && *t; ++t) {
			if (((Target *)*t)->kind == T_EXECUTABLE) {
				executables++;
				target = ((Target *)*t)->name;
			}
		}
		if (executables > 1) {
			return Err(ERR_AMBIGUOUS_EXEC, proj->name);
		}
	}
	if (target) {
		char out_dir[128];
		project_out_dir(out_dir, sizeof(out_dir), proj, profile);
		*out_bin = rnstr_path(a, project_dir, out_dir, target, NULL);
	}
	return Ok(NULL);
}

/* Builds the project. With `out_bin`, also resolves the executable to run, held
 * in `a`. */
static Result execute_project_build(
	Arena *a, const char *project_dir, const char *target_name, const char *profile,
	const char **out_bin
) {
	f64 total_start = time_ms();

	ManifestTiming timing;
	const char *so_path = NULL;
	Try(prepare_manifest(a, project_dir, &timing, &so_path));

	Project *proj = Unwrap(load_manifest(so_path));
	defer(unload_manifest);

	Target *named = NULL;
	Try(find_target(proj, target_name, &named));
	if (named && out_bin && named->kind != T_EXECUTABLE) {
		return Err(ERR_NOT_EXECUTABLE, target_name);
	}

	printf(
		"\n  %s%sBuilding%s %s%s%s v%s [%s]\n", th.bold, th.teal, th.reset, th.white, proj->name,
		th.reset, proj->version ? proj->version : NOUR_VERSION, profile_name(profile)
	);
	ui_tree_step(false, "preprocess manifest", timing.preprocess_ms);
	ui_tree_step(false, "load manifest [libnour.so]", timing.load_ms);

	f64 start = time_ms();
	Try(build_target(proj, project_dir, target_name, profile));
	ui_tree_step(true, "compile targets", time_ms() - start);

	char duration[32];
	ui_format_duration(duration, sizeof(duration), time_ms() - total_start);
	printf("\n");
	ui_success("Finished build in %s", duration);

	record_clean_list(a, project_dir, proj);
	if (out_bin) {
		Try(run_target_path(a, proj, project_dir, profile, named, out_bin));
	}
	return Ok(NULL);
}

Result cmd_build(Context *ctx)
{
	const char *project_dir = flag(ctx, "dir", ".");
	const char *target_name = flag(ctx, "target", "");
	const char *profile = resolve_profile(ctx);
	if (ctx->n_args > 0)
		project_dir = ctx->args[0];

	arena_scratch(a, 4096);
	return execute_project_build(
		&a, project_dir, (target_name && target_name[0]) ? target_name : NULL, profile, NULL
	);
}

Result cmd_run(Context *ctx)
{
	const char *project_dir = flag(ctx, "dir", ".");
	const char *target_name = flag(ctx, "target", "");
	const char *profile = resolve_profile(ctx);

	if (strcmp(project_dir, ".") == 0 && ctx->n_args > 0) {
		project_dir = ctx->args[0];
	}

	arena_scratch(a, 4096);
	const char *bin_path = NULL;
	Try(execute_project_build(&a, project_dir, target_name, profile, &bin_path));
	if (!bin_path) {
		return Err(ERR_NO_EXE_TARGET, project_dir);
	}

	strbuf_open(&a);
	strbuf_append(&a, sh_quote(&a, bin_path));
	for (u32 i = 0; i < ctx->n_forwarded; ++i) {
		strbuf_printf(&a, " %s", sh_quote(&a, ctx->forwarded_args[i]));
	}
	const char *cmd_line = strbuf_finish(&a);
	ui_running(cmd_line);
	i32 ret = system(cmd_line);

	if (ret != 0) {
		i32 code = WIFEXITED(ret) ? WEXITSTATUS(ret) : WIFSIGNALED(ret) ? 128 + WTERMSIG(ret) : ret;
		return Err(ERR_TARGET_EXIT, bin_path, code);
	}

	return Ok(NULL);
}

// Refuse paths that could escape the project directory during clean.
static bool is_safe_rel_path(const char *rel)
{
	if (!rel || !rel[0] || rel[0] == '/')
		return false;
	if (strcmp(rel, ".") == 0)
		return false;

	const char *p = rel;
	while (*p) {
		const char *e = strchr(p, '/');
		usize clen = e ? (usize)(e - p) : strlen(p);
		if (clen == 0 && e)
			return false; // '//' — suspicious
		if (clen == 2 && p[0] == '.' && p[1] == '.')
			return false; // parent traversal
		p = e ? e + 1 : p + clen;
	}
	return true;
}

// Removes `path` and reports it. A failure is counted, not fatal: one locked
// file must not stop the rest of the clean.
static void remove_reported(const char *path, usize *failures)
{
	bool is_dir = fs_dir_exists(path);
	Result r = is_dir ? fs_remove_dir(path) : fs_remove_file(path);
	if (r.ok) {
		ui_status("Removed", "%s%s", path, is_dir ? "/" : "");
	} else {
		(*failures)++;
		result_free(&r);
	}
}

Result cmd_clean(Context *ctx)
{
	const char *project_dir = flag(ctx, "dir", ".");
	if (ctx->n_args > 0)
		project_dir = ctx->args[0];

	arena_scratch(a, 4096);
	usize failures = 0;

	// The build directories the last build recorded.
	char *listed = NULL;
	Result read = fs_read_file(&a, rnstr_path(&a, project_dir, ".nour", "clean", NULL), &listed);
	result_free(&read); // nothing recorded: nothing listed to remove
	StrView rest = sv_fromc(read.ok ? listed : "");
	while (!sv_empty(rest)) {
		StrView line;
		sv_split(rest, '\n', &line, &rest);
		line = sv_trim(line);
		if (sv_empty(line)) {
			continue;
		}

		const char *rel = rnstr_sv_dup(&a, line);
		if (!is_safe_rel_path(rel)) {
			return Err(ERR_UNSAFE_PATH, rel, ".nour/clean");
		}
		const char *path = rnstr_path(&a, project_dir, rel, NULL);
		if (fs_dir_exists(path) || fs_file_exists(path)) {
			remove_reported(path, &failures);
		}
	}

	static const char *const ALWAYS[] = {".nour", "build"};
	for (usize i = 0; i < sizeof(ALWAYS) / sizeof(ALWAYS[0]); ++i) {
		const char *path = rnstr_path(&a, project_dir, ALWAYS[i], NULL);
		if (fs_dir_exists(path)) {
			remove_reported(path, &failures);
		}
	}

	if (failures) {
		return Err(ERR_CLEAN_FAILED, failures);
	}
	return Ok(NULL);
}

Result cmd_gc(Context *ctx)
{
	const char *project_dir = flag(ctx, "dir", ".");
	if (ctx->n_args > 0)
		project_dir = ctx->args[0];

	usize removed = 0;
	Try(cache_gc(project_dir, &removed));

	if (removed)
		ui_status("Removed", "%zu unused cache entries", removed);
	else
		ui_info("Nothing to remove");
	return Ok(NULL);
}
