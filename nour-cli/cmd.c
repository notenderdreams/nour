#define _DEFAULT_SOURCE 1 // realpath on glibc, hidden by _POSIX_C_SOURCE
#include "cmd.h"
#include "actions.h"
#include "add.h"
#include "arena.h"
#include "builder.h"
#include "progress.h"
#include "cache.h"
#include "fs.h"
#include "loader.h"
#include "lsp.h"
#include "parser.h"
#include "str.h"
#include "templates.h"
#include "gits.h"
#include "testrun.h"
#include "testview.h"
#include "theme.h"
#include "ui.h"
#include "utils.h"

#include <nour/config.h>
#include <ctype.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BUILD_FLAGS_BASE                                                                        \
	{"dir", 'C', FLAG_STR, .val.s = ".", "project directory", "<path>"},                        \
		{"target", 't', FLAG_STR, .val.s = "", "specific build target", "<name>"},              \
		{"profile", 'p', FLAG_STR, .val.s = "", "build profile (e.g. debug, release, staging)", \
		 "<name>"},                                                                             \
		{"release", 'r', FLAG_BOOL, .val.b = false, "shorthand for --profile release"},         \
		{"jobs", 'j', FLAG_INT, .val.i = 0, "compiles at once (default: every CPU)", "<n>"},

#define TOOLCHAIN_FLAG \
	{"toolchain", NO_SHORT, FLAG_STR, .val.s = "", "build for a declared Toolchain", "<name>"},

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
	.flags	= {BUILD_FLAGS_BASE TOOLCHAIN_FLAG FLAG_END},
};

Command run_cmd = {
	.name  = "run",
	.alias = "r",
	.usage = "Build and run the executable binary",
	.description =
		"Builds then runs the target binary.\nPass '--' to forward arguments to the executable.",
	.action = cmd_run,
	.flags	= {BUILD_FLAGS_BASE TOOLCHAIN_FLAG FLAG_END},
};

Command test_cmd = {
	.name  = "test",
	.alias = "t",
	.usage = "Build and run the project's tests",
	.description =
		"Builds every Test in the manifest's .tests, or the one named, and runs each test file.\n"
		"Pass '--' to forward arguments to the tests. Exits 1 when a test fails and 2 when the\n"
		"tests cannot be built.",
	.action = cmd_test,
	.flags	= {
		 {"dir", 'C', FLAG_STR, .val.s = ".", "project directory", "<path>"},
		 {"profile", 'p', FLAG_STR, .val.s = "", "build profile (e.g. debug, release)", "<name>"},
		 {"release", 'r', FLAG_BOOL, .val.b = false, "shorthand for --profile release"},
		 {"filter", 'f', FLAG_STR, .val.s = "", "run only cases matching a suite.name glob",
		  "<glob>"},
		 {"jobs", 'j', FLAG_INT, .val.i = 0, "test files and compiles at once (default: every CPU)",
		  "<n>"},
		 TOOLCHAIN_FLAG{
			 "list", NO_SHORT, FLAG_BOOL, .val.b = false, "list the cases without running them"
		 },
		 {"fail-fast", NO_SHORT, FLAG_BOOL, .val.b = false, "stop after the first failing file"},
		 FLAG_END,
	 },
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

Command lsp_cmd = {
	.name	= "lsp",
	.usage	= "Run the language server for .nour manifests on stdin and stdout",
	.action = cmd_lsp,
};

Command clean_cmd = {
	.name	= "clean",
	.usage	= "Remove build artifacts and build directory",
	.action = cmd_clean,
	.flags	= {
		 {"dir", 'C', FLAG_STR, .val.s = ".", "project directory", "<path>"},
		 {"toolchain", NO_SHORT, FLAG_STR, .val.s = "", "remove only this Toolchain's builds",
		  "<name>"},
		 FLAG_END,
	 },
};

Command actions_cmd = {
	.name	= "actions",
	.usage	= "List the project's actions",
	.action = cmd_actions,
	.flags	= {
		 {"dir", 'C', FLAG_STR, .val.s = ".", "project directory", "<path>"},
		 FLAG_END,
	 },
};

Command update_cmd = {
	.name		 = "update",
	.usage		 = "Move nour.lock to the newest commit of each Git, or of the one named",
	.description = "Fetches each Git at its rev again and pins the commit found in nour.lock.",
	.action		 = cmd_update,
	.flags		 = {
		  {"dir", 'C', FLAG_STR, .val.s = ".", "project directory", "<path>"},
		  FLAG_END,
	  },
};

Command add_cmd = {
	.name		 = "add",
	.usage		 = "Import a Library from a repository into " ADD_FILE,
	.description = "nour add <repository> [library...]. Without --rev, takes the newest version.",
	.action		 = cmd_add,
	.flags		 = {
		  {"dir", 'C', FLAG_STR, .val.s = ".", "project directory", "<path>"},
		  {"rev", NO_SHORT, FLAG_STR, .val.s = "", "tag, branch or commit to use", "<rev>"},
		  FLAG_END,
	  },
};

Command action_cmd = {
	.name		 = "<action>",
	.usage		 = "Run an action of the manifest",
	.description = "Runs the action of that name, whatever its 'only:' says.",
	.action		 = cmd_action,
	.flags		 = {
		  {"dir", 'C', FLAG_STR, .val.s = ".", "project directory", "<path>"},
		  {"profile", 'p', FLAG_STR, .val.s = "", "build profile (e.g. debug, release)", "<name>"},
		  {"release", 'r', FLAG_BOOL, .val.b = false, "shorthand for --profile release"},
		  FLAG_END,
	  },
};

// Writes a scaffold file, unless something of the user's is already there.
static Result scaffold_file(const char *path, const char *content, bool *kept)
{
	*kept = fs_file_exists(path);
	if (*kept) {
		ui_kept(path);
		return Ok(NULL);
	}
	Try(fs_write_file(path, content));
	ui_created(path);
	return Ok(NULL);
}

static Result scaffold_project(const char *name, const char *base_dir)
{
	arena_scratch(a, 4096);

	const char *src_dir = rnstr_sprintf(&a, "%s/src", base_dir);
	const char *nour_file = rnstr_sprintf(&a, "%s/project.nour", base_dir);
	const char *main_file = rnstr_sprintf(&a, "%s/src/main.c", base_dir);
	const char *gitignore_file = rnstr_sprintf(&a, "%s/.gitignore", base_dir);

	bool had_src = fs_dir_exists(src_dir);
	Try(fs_create_dir(src_dir));
	if (!had_src) {
		ui_created(src_dir);
	}

	bool kept = false;
	Try(scaffold_file(nour_file, rnstr_sprintf(&a, MANIFEST_TEMPLATE, name, name, name), &kept));
	Try(scaffold_file(main_file, rnstr_sprintf(&a, MAIN_TEMPLATE, name), &kept));
	Try(scaffold_file(gitignore_file, GITIGNORE_TEMPLATE, &kept));
	if (kept) {
		char *ignored = NULL;
		Try(fs_read_file(&a, gitignore_file, &ignored));
		if (!strstr(ignored, ".nour")) {
			printf("  %s has no entry for Nour: add .nour/ and build/ to it\n", gitignore_file);
		}
	}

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

static const char *resolve_profile(Context *ctx)
{
	const char *p = flag(ctx, "profile", "");
	if (p && p[0])
		return p;

	bool is_release = flag(ctx, "release", false);
	return is_release ? "release" : "debug";
}

/* Builds .nour/libnour.so from project.nour. */
static Result prepare_manifest(Arena *a, const char *project_dir, const char **out_so)
{
	const char *nour_path = rnstr_path(a, project_dir, "project.nour", NULL);
	if (!fs_file_exists(nour_path)) {
		return Err(ERR_FILE_NOT_FOUND, nour_path);
	}
	const char *dot_nour = rnstr_path(a, project_dir, ".nour", NULL);
	Try(fs_create_dir(dot_nour));
	*out_so = rnstr_path(a, dot_nour, "libnour.so", NULL);
	return loader_build(
		a, nour_path, rnstr_path(a, dot_nour, "project.nour.c", NULL), *out_so, NULL
	);
}

/* `nour <name>` must always mean the command, so no action may take its name;
 * and every hook must be one that can run. */
static Result check_actions(const CLI *cli, const Project *proj)
{
	for (Action **it = proj->actions; it && *it; ++it) {
		const char *name = (*it)->name;
		if (dispatch_is_builtin(name)) {
			return Err(ERR_ACTION_NAME_TAKEN, name);
		}
		for (i32 i = 0; i < DISPATCH_MAX_COMMANDS && cli->commands[i]; ++i) {
			const Command *cmd = cli->commands[i];
			if (strcmp(cmd->name, name) == 0 || (cmd->alias && strcmp(cmd->alias, name) == 0)) {
				return Err(ERR_ACTION_NAME_TAKEN, name);
			}
		}
	}
	return actions_check(proj);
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

/* What `nour clean` removes besides .nour and build/: the build directory and
 * every action's outputs. One that could reach outside the project is left out. */
static void record_clean_list(Arena *a, const char *project_dir, const Project *proj)
{
	const char **made = NULL;
	Result r = actions_outputs(a, proj, &made);
	result_free(&r); // out of memory: clean what we can

	strbuf_open(a);
	strbuf_printf(a, "%s\n.nour\n", project_build_dir(proj));
	for (; made && *made; ++made) {
		if (is_safe_rel_path(*made) && !strchr(*made, '\n')) {
			strbuf_printf(a, "%s\n", *made);
		}
	}
	const char *path = rnstr_path(a, project_dir, ".nour", "clean", NULL);
	r = fs_write_file(path, strbuf_finish(a));
	result_free(&r);
}

// The --toolchain of this run, for the output directory it prints and runs from.
static const char *selected_toolchain = "";

// Where this run's build outputs live: <build_dir>/[<toolchain>/]<profile>.
static void selected_out_dir(char *dst, usize cap, const Project *proj, const char *profile)
{
	char key[128];
	snprintf(
		key, sizeof(key), "%s%s%s", selected_toolchain, selected_toolchain[0] ? "/" : "",
		profile_name(profile)
	);
	project_out_dir(dst, cap, proj, key);
}

static void apply_toolchain(Context *ctx)
{
	selected_toolchain = flag(ctx, "toolchain", "");
	build_set_toolchain(selected_toolchain);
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
		char out_dir[PATH_MAX];
		selected_out_dir(out_dir, sizeof(out_dir), proj, profile);
		*out_bin = rnstr_path(a, project_dir, out_dir, target, NULL);
	}
	return Ok(NULL);
}

/* Builds the project. With `out_bin`, also resolves the executable to run, held
 * in `a`. */
static Result execute_project_build(
	Arena *a, const CLI *cli, const char *project_dir, const char *target_name, const char *profile,
	const char **out_bin
) {
	f64 total_start = time_ms();

	const char *so_path = NULL;
	Try(prepare_manifest(a, project_dir, &so_path));

	Project *proj = Unwrap(load_manifest(so_path));
	defer(unload_manifest);
	Try(check_actions(cli, proj));
	if (out_bin) {
		Try(build_check_runnable(proj)); // before anything compiles
	}

	Target *named = NULL;
	Try(find_target(proj, target_name, &named));
	if (named && out_bin && named->kind != T_EXECUTABLE) {
		return Err(ERR_NOT_EXECUTABLE, target_name);
	}

	printf(
		"\n%snour build%s  %s%s %s · %s · %u jobs%s\n\n", th.bold, th.reset, th.dim, proj->name,
		proj->version ? proj->version : NOUR_PKG_VERSION, profile_name(profile), build_job_count(),
		th.reset
	);
	fflush(stdout); // before any compiler output
	build_set_events(progress_start());

	// Before building: a build that fails may already have run actions that made files.
	record_clean_list(a, project_dir, proj);
	Try(build_target(proj, project_dir, target_name, profile));

	char duration[32];
	ui_format_duration(duration, sizeof(duration), time_ms() - total_start);
	ProgressTotals totals = progress_totals();
	char out_dir[PATH_MAX];
	selected_out_dir(out_dir, sizeof(out_dir), proj, profile);
	printf(
		"\n%s%sBuilt in %s%s %s(%zu target%s, %zu compiled, %zu reused, %zu warnings)%s\n", th.bold,
		th.emerald, duration, th.reset, th.dim, totals.targets, totals.targets == 1 ? "" : "s",
		totals.compiled, totals.reused, totals.warnings, th.reset
	);
	printf("%s  %s/%s\n", th.dim, out_dir, th.reset);

	if (out_bin) {
		Try(run_target_path(a, proj, project_dir, profile, named, out_bin));
	}
	return Ok(NULL);
}

// Compiles at once, from --jobs.
static Result apply_jobs(Context *ctx)
{
	i32 jobs = flag(ctx, "jobs", 0);
	if (jobs < 0) {
		return Err("'--jobs' must be 0 or more, got %d", jobs);
	}
	build_set_jobs((u32)jobs);
	return Ok(NULL);
}

Result cmd_build(Context *ctx)
{
	Try(apply_jobs(ctx));
	apply_toolchain(ctx);
	const char *project_dir = flag(ctx, "dir", ".");
	const char *target_name = flag(ctx, "target", "");
	const char *profile = resolve_profile(ctx);
	if (ctx->n_args > 0)
		project_dir = ctx->args[0];

	arena_scratch(a, 4096);
	return execute_project_build(
		&a, ctx->cli, project_dir, (target_name && target_name[0]) ? target_name : NULL, profile,
		NULL
	);
}

Result cmd_run(Context *ctx)
{
	Try(apply_jobs(ctx));
	apply_toolchain(ctx);
	const char *project_dir = flag(ctx, "dir", ".");
	const char *target_name = flag(ctx, "target", "");
	const char *profile = resolve_profile(ctx);

	if (strcmp(project_dir, ".") == 0 && ctx->n_args > 0) {
		project_dir = ctx->args[0];
	}

	arena_scratch(a, 4096);
	const char *bin_path = NULL;
	Try(execute_project_build(&a, ctx->cli, project_dir, target_name, profile, &bin_path));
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

	// So the program can find files relative to the project, whatever its cwd.
	char abs_dir[PATH_MAX];
	if (realpath(project_dir, abs_dir)) {
		setenv("NOUR_MANIFEST_DIR", abs_dir, 1);
	}
	i32 ret = system(cmd_line);

	if (ret != 0) {
		i32 code = WIFEXITED(ret) ? WEXITSTATUS(ret) : WIFSIGNALED(ret) ? 128 + WTERMSIG(ret) : ret;
		return Err(ERR_TARGET_EXIT, bin_path, code);
	}

	return Ok(NULL);
}

/* ─── nour test ─── */

static const char *signal_name(Arena *a, i32 sig)
{
	switch (sig) {
	case SIGSEGV:
		return "SIGSEGV";
	case SIGABRT:
		return "SIGABRT";
	case SIGBUS:
		return "SIGBUS";
	case SIGFPE:
		return "SIGFPE";
	case SIGILL:
		return "SIGILL";
	case SIGKILL:
		return "SIGKILL";
	case SIGTERM:
		return "SIGTERM";
	default:
		return rnstr_sprintf(a, "signal %d", sig);
	}
}

// `path` relative to `dir` when it lies inside it.
static const char *relative_path(const char *dir, const char *path)
{
	usize n = strlen(dir);
	return (strncmp(path, dir, n) == 0 && path[n] == '/') ? path + n + 1 : path;
}

static void print_output(const char *output)
{
	if (!output || !output[0]) {
		return;
	}
	printf("      %s── output ──%s\n", th.gray, th.reset);
	for (const char *line = output; *line;) {
		const char *end = strchr(line, '\n');
		usize len = end ? (usize)(end - line) : strlen(line);
		printf("      %s%.*s%s\n", th.gray, (int)len, line, th.reset);
		line += len + (end ? 1 : 0);
	}
}

static void print_case(Arena *a, const char *dir, const FileResult *file, const CaseResult *c)
{
	switch (c->status) {
	case CASE_PASSED:
		printf("  %s✓%s %-40s %s%7.2f ms%s\n", th.green, th.reset, c->id, th.gray, c->ms, th.reset);
		break;
	case CASE_FAILED:
		printf("  %s✗%s %-40s %s%7.2f ms%s\n", th.red, th.reset, c->id, th.gray, c->ms, th.reset);
		break;
	case CASE_SKIPPED:
		printf("  %s- %s  skipped: %s%s\n", th.yellow, c->id, c->skip_reason, th.reset);
		break;
	case CASE_CRASHED:
		printf(
			"  %s✗ %s  CRASHED (%s)%s\n", th.red, c->id,
			file->exit.signaled ? signal_name(a, file->exit.signal) :
								  rnstr_sprintf(a, "exit code %d", file->exit.code),
			th.reset
		);
		break;
	case CASE_NOT_RUN:
		printf("  %s· %s  not run%s\n", th.gray, c->id, th.reset);
		break;
	}
	for (usize f = 0; f < c->num_failures; ++f) {
		printf(
			"      %s%s%s  %s\n", th.bold, relative_path(dir, c->failures[f].where), th.reset,
			c->failures[f].message
		);
	}
}

static void print_file(Arena *a, const char *dir, const FileResult *file, bool list)
{
	if (file->status == FILE_FILTERED_OUT || (file->status == FILE_NOT_RUN && !list)) {
		return;
	}
	printf(
		"\n  %s%sRunning%s %s\n", th.bold, th.teal, th.reset, relative_path(dir, file->bin->source)
	);
	for (usize i = 0; i < file->num_cases; ++i) {
		if (list) {
			printf("  %s\n", file->cases[i].id);
		} else {
			print_case(a, dir, file, &file->cases[i]);
		}
	}
	if (list) {
		return;
	}
	if (file->status == FILE_CRASHED && !file->num_cases) {
		printf(
			"  %s✗ crashed before any test ran (%s)%s\n", th.red,
			file->exit.signaled ? signal_name(a, file->exit.signal) :
								  rnstr_sprintf(a, "exit code %d", file->exit.code),
			th.reset
		);
	} else if (file->status == FILE_FAILED && !file->exit.signaled && file->exit.code != 0) {
		bool any_failed = false;
		for (usize i = 0; i < file->num_cases; ++i) {
			any_failed |= file->cases[i].status == CASE_FAILED;
		}
		if (!any_failed) {
			printf(
				"  %s✗ exited with code %d after its tests%s\n", th.red, file->exit.code, th.reset
			);
		}
	}
	if (file->status == FILE_FAILED || file->status == FILE_CRASHED) {
		print_output(file->output);
	}
}

static void print_summary(const TestSummary *s, f64 ms)
{
	usize total = s->passed + s->failed + s->skipped + s->crashed + s->not_run;
	char duration[32];
	ui_format_duration(duration, sizeof(duration), ms);
	bool ok = !s->failed && !s->crashed && !s->broken;
	printf(
		"\n  %s%s %zu test%s:%s %zu passed, %zu failed, %zu skipped", ok ? th.green : th.red,
		ok ? "✓" : "✗", total, total == 1 ? "" : "s", th.reset, s->passed, s->failed, s->skipped
	);
	if (s->crashed) {
		printf(", %zu crashed", s->crashed);
	}
	if (s->not_run) {
		printf(", %zu not run", s->not_run);
	}
	if (s->broken) {
		printf(
			", %zu test program%s failed outside its tests", s->broken, s->broken == 1 ? "" : "s"
		);
	}
	printf("   %s%s%s\n", th.gray, duration, th.reset);
}

Result cmd_test(Context *ctx)
{
	const char *project_dir = flag(ctx, "dir", ".");
	i32 jobs = flag(ctx, "jobs", 0);
	if (jobs < 0) {
		return Err("'--jobs' must be 0 or more, got %d", jobs);
	}
	build_set_jobs((u32)jobs);
	apply_toolchain(ctx);
	TestOptions opts = {
		.test_name = ctx->n_args > 0 ? ctx->args[0] : NULL,
		.profile   = resolve_profile(ctx),
		.filter	   = flag(ctx, "filter", ""),
		.jobs	   = (u32)jobs,
		.fail_fast = flag(ctx, "fail-fast", false),
		.list	   = flag(ctx, "list", false),
	};

	f64 start = time_ms();
	arena_scratch(a, 64 * 1024);

	const char **args = arena_alloc(&a, (ctx->n_forwarded + 1) * sizeof(*args));
	for (u32 i = 0; i < ctx->n_forwarded; ++i) {
		args[i] = ctx->forwarded_args[i];
	}
	args[ctx->n_forwarded] = NULL;
	opts.args = args;

	// Until the tests run, any failure is a build or manifest error.
	ctx->exit_code = 2;
	const char *so_path = NULL;
	Try(prepare_manifest(&a, project_dir, &so_path));
	Project *proj = Unwrap(load_manifest(so_path));
	defer(unload_manifest);
	Try(check_actions(ctx->cli, proj));
	Try(build_check_runnable(proj));

	printf(
		"\n  %s%sTesting%s %s%s%s v%s [%s]\n", th.bold, th.teal, th.reset, th.white, proj->name,
		th.reset, proj->version ? proj->version : NOUR_PKG_VERSION, profile_name(opts.profile)
	);
	fflush(stdout); // before any compiler output
	build_set_events(progress_start());
	TestSummary s;
	// Before building: a build that fails may already have run actions that made files.
	record_clean_list(&a, project_dir, proj);
	defer(testview_finish);
	Result ran =
		testrun(proj, project_dir, &opts, opts.list ? NULL : testview_start(project_dir), &a, &s);
	testview_finish();
	Try(ran);
	ctx->exit_code = 0;

	char abs_dir[PATH_MAX];
	const char *dir = realpath(project_dir, abs_dir) ? abs_dir : project_dir;
	for (usize i = 0; i < s.num_files; ++i) {
		print_file(&a, dir, &s.files[i], opts.list);
	}
	if (opts.list) {
		return Ok(NULL);
	}

	print_summary(&s, time_ms() - start);
	if (s.passed + s.failed + s.skipped + s.crashed + s.not_run == 0 && opts.filter[0]) {
		ctx->exit_code = 1;
		return Err("no test matched '%s'", opts.filter);
	}
	ctx->exit_code = (s.failed || s.crashed || s.broken) ? 1 : 0;
	return Ok(NULL);
}

/* ─── Actions ─── */

Result cmd_actions(Context *ctx)
{
	const char *project_dir = flag(ctx, "dir", ".");
	if (ctx->n_args > 0)
		project_dir = ctx->args[0];

	arena_scratch(a, 4096);
	const char *so_path = NULL;
	Try(prepare_manifest(&a, project_dir, &so_path));
	Project *proj = Unwrap(load_manifest(so_path));
	defer(unload_manifest);
	Try(check_actions(ctx->cli, proj));

	if (!proj->actions || !proj->actions[0]) {
		ui_info("No actions declared");
		return Ok(NULL);
	}
	i32 width = 0;
	for (Action **it = proj->actions; *it; ++it) {
		i32 len = (i32)strlen((*it)->name);
		width = len > width ? len : width;
	}
	for (Action **it = proj->actions; *it; ++it) {
		printf("  %s%-*s%s", th.teal, width, (*it)->name, th.reset);
		// A doc of several lines keeps its lines under the first.
		const char *doc = (*it)->doc ? (*it)->doc : "";
		for (const char *line = doc; *line;) {
			const char *end = strchr(line, '\n');
			usize len = end ? (usize)(end - line) : strlen(line);
			printf("%*s%.*s", line == doc ? 3 : width + 5, "", (int)len, line);
			line += len + (end ? 1 : 0);
			if (*line) {
				printf("\n");
			}
		}
		printf("\n");
	}
	return Ok(NULL);
}

Result cmd_update(Context *ctx)
{
	const char *project_dir = flag(ctx, "dir", ".");
	const char *name = ctx->n_args > 0 ? ctx->args[0] : NULL;
	if (ctx->n_args > 1) {
		return Err("'nour update' takes at most one Git name");
	}

	arena_scratch(a, 4096);
	const char *so_path = NULL;
	Try(prepare_manifest(&a, project_dir, &so_path));
	Project *proj = Unwrap(load_manifest(so_path));
	defer(unload_manifest);
	if (!name && (!proj->gits || !proj->gits[0])) {
		ui_info("No Gits declared");
		return Ok(NULL);
	}
	Try(gits_update(proj, project_dir, name, progress_start()));
	ui_info("nour.lock is up to date");
	return Ok(NULL);
}

Result cmd_add(Context *ctx)
{
	if (ctx->n_args < 1) {
		return Err("'nour add' needs a repository, such as owner/name or a url");
	}
	const char *project_dir = flag(ctx, "dir", ".");
	const char *rev = flag(ctx, "rev", "");
	AddRequest	req = {
				 .repo		   = ctx->args[0],
				 .rev		   = rev[0] ? rev : NULL,
				 .exports	   = ctx->args + 1,
				 .export_count = (usize)(ctx->n_args - 1),
	 };

	arena_scratch(a, 4096);
	const char *so_path = NULL;
	Try(prepare_manifest(&a, project_dir, &so_path));
	Project *proj = Unwrap(load_manifest(so_path));
	defer(unload_manifest);
	AddReport report;
	Try(add_dependency(&a, proj, project_dir, &req, progress_start(), &report));

	for (usize i = 0; i < report.present_count; ++i) {
		ui_info("%s is already added", report.present[i]);
	}
	for (usize i = 0; i < report.added_count; ++i) {
		ui_status("Added", "%s from %s %s to " ADD_FILE, report.added[i], req.repo, report.rev);
	}
	if (report.added_count) {
		ui_info("Now put &%s in the .deps of what uses it", report.added[0]);
	}
	return Ok(NULL);
}

Result cmd_action(Context *ctx)
{
	const char *name = ctx->args[0];
	const char *project_dir = flag(ctx, "dir", ".");
	arena_scratch(a, 4096);
	// Outside a project no action can be meant.
	if (!fs_file_exists(rnstr_path(&a, project_dir, "project.nour", NULL))) {
		ctx->unknown_command = true;
		return Ok(NULL);
	}

	const char *so_path = NULL;
	Try(prepare_manifest(&a, project_dir, &so_path));
	Project *proj = Unwrap(load_manifest(so_path));
	defer(unload_manifest);
	Try(check_actions(ctx->cli, proj));

	const Action *action = actions_find(proj, name);
	if (!action) {
		ctx->unknown_command = true;
		return Ok(NULL);
	}
	if (ctx->n_args > 1) {
		return Err("action '%s' takes no arguments", name);
	}
	record_clean_list(&a, project_dir, proj);
	fflush(stdout); // before the action's own output
	return action_run_named(proj, project_dir, action, resolve_profile(ctx));
}

// Removes `path` and reports it. A failure is counted, not fatal: one locked
// file must not stop the rest of the clean.
typedef struct {
	u64	  bytes; // freed, dependencies included
	usize removed;
	usize failures;
} Cleaned;

static void remove_counted(const char *path, Cleaned *cleaned)
{
	u64 before = fs_tree_size(path);
	Result r = fs_dir_exists(path) ? fs_remove_dir(path) : fs_remove_file(path);
	if (r.ok) {
		cleaned->removed++;
	} else {
		cleaned->failures++;
		result_free(&r);
	}
	// A removal that failed part way still freed what it got to.
	u64 after = r.ok ? 0 : fs_tree_size(path);
	cleaned->bytes += before > after ? before - after : 0;
}

static void print_freed(const char *what, u64 bytes)
{
	char size[24];
	ui_format_size(size, sizeof(size), bytes);
	printf("  %s✓%s %-14s%12s\n", th.emerald, th.reset, what, size);
}

// `deps` is how much of what was freed had been downloaded.
static Result report_cleaned(const Cleaned *cleaned, u64 deps)
{
	if (cleaned->removed) {
		if (cleaned->bytes > deps) {
			print_freed("build cache", cleaned->bytes - deps);
		}
		if (deps) {
			print_freed("dependencies", deps);
		}
		char total[24];
		ui_format_size(total, sizeof(total), cleaned->bytes);
		printf("\n  %sCleaned %s%s\n", th.bold, total, th.reset);
	} else if (!cleaned->failures) {
		ui_info("Nothing to clean");
	}
	return cleaned->failures ? Err(ERR_CLEAN_FAILED, cleaned->failures) : Ok(NULL);
}

Result cmd_clean(Context *ctx)
{
	const char *project_dir = flag(ctx, "dir", ".");
	if (ctx->n_args > 0)
		project_dir = ctx->args[0];

	arena_scratch(a, 4096);
	Cleaned cleaned = {0};

	const char *toolchain = flag(ctx, "toolchain", "");
	if (toolchain[0]) {
		// A name goes into paths: one directory below build/, .nour/cache and .nour/config.
		if (strchr(toolchain, '/') || !is_safe_rel_path(toolchain)) {
			return Err(ERR_UNSAFE_PATH, toolchain, "--toolchain");
		}
		// Toolchains and profiles share these folders: never take one for the other.
		if (cache_is_profile(project_dir, toolchain)) {
			return Err(ERR_CLEAN_PROFILE, toolchain);
		}
		// The last build recorded its build directory on the first line of the list.
		const char *build_dir = "build";
		char *recorded = NULL;
		Result listed_r =
			fs_read_file(&a, rnstr_path(&a, project_dir, ".nour", "clean", NULL), &recorded);
		result_free(&listed_r);
		if (listed_r.ok) {
			StrView first;
			sv_split(sv_fromc(recorded), '\n', &first, &(StrView){0});
			const char *dir = rnstr_sv_dup(&a, sv_trim(first));
			build_dir = (dir[0] && is_safe_rel_path(dir)) ? dir : build_dir;
		}
		const char *DIRS[] = {build_dir, ".nour/cache", ".nour/config"};
		for (usize i = 0; i < sizeof(DIRS) / sizeof(DIRS[0]); ++i) {
			const char *path = rnstr_path(&a, project_dir, DIRS[i], toolchain, NULL);
			if (fs_dir_exists(path)) {
				remove_counted(path, &cleaned);
			}
		}
		return report_cleaned(&cleaned, 0);
	}

	const char *deps_dir = rnstr_path(&a, project_dir, ".nour", "deps", NULL);
	u64 deps = fs_tree_size(deps_dir);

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
			remove_counted(path, &cleaned);
		}
	}

	static const char *const ALWAYS[] = {".nour", "build"};
	for (usize i = 0; i < sizeof(ALWAYS) / sizeof(ALWAYS[0]); ++i) {
		const char *path = rnstr_path(&a, project_dir, ALWAYS[i], NULL);
		if (fs_dir_exists(path)) {
			remove_counted(path, &cleaned);
		}
	}

	return report_cleaned(&cleaned, deps - fs_tree_size(deps_dir));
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

Result cmd_lsp(Context *ctx)
{
	ctx->exit_code = lsp_run(stdin, stdout);
	return Ok(NULL);
}
