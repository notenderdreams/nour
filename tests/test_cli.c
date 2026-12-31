#include "test.h"
#include "support.h"
#include "arena.h"
#include "fs.h"
#include "json.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(CLI, help_flag)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "--help", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "nour v0.1.0");
	ASSERT_STR_CONTAINS(out.stdout_str, "USAGE");
	ASSERT_STR_CONTAINS(out.stdout_str, "COMMANDS");
	ASSERT_STR_CONTAINS(out.stdout_str, "new");
	ASSERT_STR_CONTAINS(out.stdout_str, "build");
	ASSERT_STR_CONTAINS(out.stdout_str, "run");
	ASSERT_STR_CONTAINS(out.stdout_str, "clean");

	CliOutput out_short;
	ASSERT_TRUE(run_cli(NULL, "-h", &out_short));
	ASSERT_EQ(out_short.exit_code, 0);
	ASSERT_STR_CONTAINS(out_short.stdout_str, "USAGE");
}

TEST(CLI, help_lists_lsp)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "--help", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "lsp");
	ASSERT_STR_CONTAINS(out.stdout_str, "language server");
}

// Appends one LSP message, framed with its Content-Length header.
static void frame(char *buf, usize cap, const char *body)
{
	usize used = strlen(buf);
	snprintf(buf + used, cap - used, "Content-Length: %zu\r\n\r\n%s", strlen(body), body);
}

TEST(CLI, lsp_answers_initialize_and_exits_cleanly)
{
	TMPDIR_AUTO(td);
	char in[2048] = {0};
	frame(
		in, sizeof(in),
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"capabilities\":{}}}"
	);
	frame(in, sizeof(in), "{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}");
	frame(in, sizeof(in), "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"shutdown\"}");
	frame(in, sizeof(in), "{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}");
	write_test_file(td.path, "in.lsp", in);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "lsp < in.lsp", &out));
	ASSERT_EQ(out.exit_code, 0);

	// stdout holds exactly the two framed responses and nothing else.
	arena_scratch(a);
	const char *p = out.stdout_str;
	for (i32 id = 1; id <= 2; id++) {
		usize len = 0;
		i32 hdr = 0;
		ASSERT_EQ(sscanf(p, "Content-Length: %zu\r\n\r\n%n", &len, &hdr), 1);
		ASSERT_GT(hdr, 0);
		p += hdr;
		Result r = json_parse(&a, sv_new(p, len));
		ASSERT_TRUE(r.ok);
		const JsonValue *msg = r.value;
		ASSERT_EQ(json_get(msg, "id")->num, id);
		if (id == 1) {
			ASSERT_STR_EQ(json_path_str(msg, "result.capabilities.positionEncoding"), "utf-16");
			ASSERT_STR_EQ(json_path_str(msg, "result.serverInfo.name"), "nour");
		} else {
			ASSERT_TRUE(json_is(json_get(msg, "result"), JSON_NULL));
		}
		p += len;
	}
	ASSERT_STR_EQ(p, "");
}

TEST(CLI, version_flag)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "--version", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "nour v0.1.0");

	CliOutput out_short;
	ASSERT_TRUE(run_cli(NULL, "-V", &out_short));
	ASSERT_EQ(out_short.exit_code, 0);
	ASSERT_STR_CONTAINS(out_short.stdout_str, "nour v0.1.0");
	ASSERT_TRUE(run_cli(NULL, "-v", &out_short));
	ASSERT_EQ(out_short.exit_code, 0);
	ASSERT_STR_CONTAINS(out_short.stdout_str, "nour v0.1.0");
}

TEST(CLI, command_help)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "build --help", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "build — Compile the project");
	ASSERT_STR_CONTAINS(out.stdout_str, "--dir");
	ASSERT_STR_CONTAINS(out.stdout_str, "--target");

	ASSERT_TRUE(run_cli(NULL, "run --help", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "run — Builds then runs");

	ASSERT_TRUE(run_cli(NULL, "clean --help", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "clean — Remove build artifacts");

	ASSERT_TRUE(run_cli(NULL, "gc --help", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "gc — ");

	ASSERT_TRUE(run_cli(NULL, "new --help", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "new — Create a new project directory");
}

TEST(CLI, unknown_command)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "not_a_real_command", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "error: unknown command 'not_a_real_command'");
	ASSERT_STR_CONTAINS(out.stdout_str, "info: Run 'nour --help'");
}

TEST(CLI, unknown_flag)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "build --nonexistent-flag", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "error: unknown flag '--nonexistent-flag'");
}

// The compiler reports a manifest mistake at the `.nour` file and line it is
// on, never at a line of the generated C.
TEST(CLI, manifest_error_names_the_nour_file_and_line)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "core/mod.nour",
		"// helpers\n"
		"Module core = { .srcs = { \"*.c\" } };\n"
	);
	write_test_file(
		td.path, "project.nour",
		"#include \"core/mod.nour\"\n"
		"\n"
		"Executable app = {\n"
		"    .root = \"main.c\",\n"
		"    .mods = { &core },\n"
		"    .bogus = 1,\n"
		"};\n"
		"\n"
		"Project P = { .targets = { &app } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "core/mod.nour:2:");
	ASSERT_STR_CONTAINS(out.stderr_str, "project.nour:6:");
	ASSERT_TRUE(strstr(out.stderr_str, "project.nour.c:") == NULL);
}

TEST(CLI, new_requires_name)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "new", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "error: 'new' requires a project name");
}

TEST(CLI, new_rejects_invalid_identifier)
{
	TMPDIR_AUTO(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "new 123-invalid", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "invalid project name '123-invalid'");
}

TEST(CLI, new_scaffolds_project)
{
	TMPDIR_AUTO(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "new my_sample_app", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Project 'my_sample_app' created successfully!");

	char manifest_path[512], main_path[512], gitignore_path[512];
	snprintf(manifest_path, sizeof(manifest_path), "%s/my_sample_app/project.nour", td.path);
	snprintf(main_path, sizeof(main_path), "%s/my_sample_app/src/main.c", td.path);
	snprintf(gitignore_path, sizeof(gitignore_path), "%s/my_sample_app/.gitignore", td.path);

	ASSERT_TRUE(access(manifest_path, F_OK) == 0);
	ASSERT_TRUE(access(main_path, F_OK) == 0);
	ASSERT_TRUE(access(gitignore_path, F_OK) == 0);
	arena_scratch(a, 4096);
	char *gitignore = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, gitignore_path, &gitignore));
	ASSERT_STR_CONTAINS(gitignore, ".nour/");

	// Running new with the same name again should fail with an error
	CliOutput out_duplicate;
	ASSERT_TRUE(run_cli(td.path, "new my_sample_app", &out_duplicate));
	ASSERT_EQ(out_duplicate.exit_code, 1);
	ASSERT_STR_CONTAINS(out_duplicate.stderr_str, "already exists");
}

TEST(CLI, init_scaffolds_current_directory)
{
	TMPDIR_AUTO(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "init my_curr_project", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Initialized Nour project");

	char manifest_path[512], main_path[512], gitignore_path[512];
	snprintf(manifest_path, sizeof(manifest_path), "%s/project.nour", td.path);
	snprintf(main_path, sizeof(main_path), "%s/src/main.c", td.path);
	snprintf(gitignore_path, sizeof(gitignore_path), "%s/.gitignore", td.path);

	ASSERT_TRUE(access(manifest_path, F_OK) == 0);
	ASSERT_TRUE(access(main_path, F_OK) == 0);
	ASSERT_TRUE(access(gitignore_path, F_OK) == 0);

	// Running init again in the same directory should fail
	CliOutput out_duplicate;
	ASSERT_TRUE(run_cli(td.path, "init", &out_duplicate));
	ASSERT_EQ(out_duplicate.exit_code, 1);
	ASSERT_STR_CONTAINS(out_duplicate.stderr_str, "already exists in current directory");
}

TEST(CLI, build_run_and_clean_workflow)
{
	TMPDIR_AUTO(td);
	CliOutput out;

	// 1. Scaffold
	ASSERT_TRUE(run_cli(td.path, "new calc_app", &out));
	ASSERT_EQ(out.exit_code, 0);

	// 2. Build
	char project_dir[512];
	snprintf(project_dir, sizeof(project_dir), "%s/calc_app", td.path);
	ASSERT_TRUE(run_cli(td.path, "build calc_app", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "nour build");
	ASSERT_STR_CONTAINS(out.stdout_str, "Built in");

	char bin_file[512];
	snprintf(bin_file, sizeof(bin_file), "%s/calc_app/build/debug/calc_app", td.path);
	ASSERT_TRUE(access(bin_file, X_OK) == 0);

	char so_file[512];
	snprintf(so_file, sizeof(so_file), "%s/calc_app/.nour/libnour.so", td.path);
	ASSERT_TRUE(access(so_file, F_OK) == 0);

	ASSERT_TRUE(run_cli(td.path, "build calc_app", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "1 reused");

	// 3. Run
	ASSERT_TRUE(run_cli(td.path, "run calc_app", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Running");
	ASSERT_STR_CONTAINS(out.stdout_str, "Hello, calc_app!");

	// 4. Clean
	ASSERT_TRUE(run_cli(td.path, "clean calc_app", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Cleaned");

	char build_dir[512];
	snprintf(build_dir, sizeof(build_dir), "%s/calc_app/build", td.path);
	ASSERT_TRUE(access(build_dir, F_OK) != 0);

	char dot_nour_dir[512];
	snprintf(dot_nour_dir, sizeof(dot_nour_dir), "%s/calc_app/.nour", td.path);
	ASSERT_TRUE(access(dot_nour_dir, F_OK) != 0);
}

TEST(CLI, run_forwards_arguments)
{
	TMPDIR_AUTO(td);
	CliOutput out;

	ASSERT_TRUE(run_cli(td.path, "new arg_tester", &out));
	ASSERT_EQ(out.exit_code, 0);

	// Overwrite main.c with a program that prints its arguments
	char main_file[512];
	snprintf(main_file, sizeof(main_file), "%s/arg_tester/src/main.c", td.path);
	{
		FILE *f = fopen(main_file, "w");
		ASSERT_TRUE(f != NULL);
		defer(fclose, f);
		fputs(
			"#include <stdio.h>\n"
			"int main(int argc, char *argv[]) {\n"
			"    for (int i = 1; i < argc; ++i) printf(\"ARG[%d]: %s\\n\", i, argv[i]);\n"
			"    return 0;\n"
			"}\n",
			f
		);
	}

	// Run with forwarded arguments after --
	ASSERT_TRUE(run_cli(td.path, "run arg_tester -- apple banana \"cherry pie\"", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "ARG[1]: apple");
	ASSERT_STR_CONTAINS(out.stdout_str, "ARG[2]: banana");
	ASSERT_STR_CONTAINS(out.stdout_str, "ARG[3]: cherry pie");
}

TEST(CLI, target_validation)
{
	TMPDIR_AUTO(td);
	CliOutput out;

	ASSERT_TRUE(run_cli(td.path, "new target_app", &out));
	ASSERT_EQ(out.exit_code, 0);

	// Attempt to build nonexistent target
	ASSERT_TRUE(run_cli(td.path, "build target_app --target nonexistent", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "Target 'nonexistent' not found in project");

	// Attempt to run nonexistent target
	ASSERT_TRUE(run_cli(td.path, "run target_app --target nonexistent", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "Target 'nonexistent' not found in project");
}

TEST(CLI, run_forwards_existing_directory_name)
{
	TMPDIR_AUTO(td);
	CliOutput out;

	ASSERT_TRUE(run_cli(td.path, "new dir_arg_app", &out));
	ASSERT_EQ(out.exit_code, 0);

	char project_dir[PATH_MAX];
	snprintf(project_dir, sizeof(project_dir), "%s/dir_arg_app", td.path);

	// Create a subfolder inside the project named 'dummy_dir'
	char dummy_dir[PATH_MAX];
	snprintf(dummy_dir, sizeof(dummy_dir), "%s/dir_arg_app/dummy_dir", td.path);
	mkdir(dummy_dir, 0755);

	// Overwrite main.c to print argument
	char main_file[PATH_MAX];
	snprintf(main_file, sizeof(main_file), "%s/dir_arg_app/src/main.c", td.path);
	{
		FILE *f = fopen(main_file, "w");
		ASSERT_TRUE(f != NULL);
		defer(fclose, f);
		fputs(
			"#include <stdio.h>\n"
			"int main(int argc, char *argv[]) {\n"
			"    if (argc > 1) printf(\"ARG: %s\\n\", argv[1]);\n"
			"    return 0;\n"
			"}\n",
			f
		);
	}

	// Run from inside dir_arg_app forwarding 'dummy_dir'
	ASSERT_TRUE(run_cli(project_dir, "run -- dummy_dir", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "ARG: dummy_dir");
}

TEST(CLI, clean_manifest_custom_build_dir)
{
	TMPDIR_AUTO(td);
	CliOutput out;

	ASSERT_TRUE(run_cli(td.path, "new custom_clean_app", &out));
	ASSERT_EQ(out.exit_code, 0);

	// Change build_dir in project.nour to "custom_bin"
	char manifest[PATH_MAX];
	snprintf(manifest, sizeof(manifest), "%s/custom_clean_app/project.nour", td.path);
	{
		FILE *f = fopen(manifest, "w");
		ASSERT_TRUE(f != NULL);
		defer(fclose, f);
		fputs(
			"Executable custom_clean_app = {\n"
			"    .root = \"src/main.c\",\n"
			"    .sources = { \"src/*.c\" },\n"
			"};\n\n"
			"Project custom_clean_app_project = {\n"
			"    .version = \"0.1.0\",\n"
			"    .build_dir = \"custom_bin\",\n"
			"    .targets = { &custom_clean_app },\n"
			"};\n",
			f
		);
	}

	// Build project
	ASSERT_TRUE(run_cli(td.path, "build custom_clean_app", &out));
	ASSERT_EQ(out.exit_code, 0);

	char custom_bin[PATH_MAX];
	snprintf(custom_bin, sizeof(custom_bin), "%s/custom_clean_app/custom_bin", td.path);
	ASSERT_TRUE(access(custom_bin, F_OK) == 0);

	// Clean project and verify custom_bin is cleaned
	ASSERT_TRUE(run_cli(td.path, "clean custom_clean_app", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(access(custom_bin, F_OK) != 0);
}

TEST(CLI, help_subcommand)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "help", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "USAGE");

	ASSERT_TRUE(run_cli(NULL, "help build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "build — Compile the project");
}

TEST(CLI, did_you_mean_command)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "bulid", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "error: unknown command 'bulid'");
	ASSERT_STR_CONTAINS(out.stdout_str, "Did you mean 'build'?");

	CliOutput out_rn;
	ASSERT_TRUE(run_cli(NULL, "rn", &out_rn));
	ASSERT_EQ(out_rn.exit_code, 1);
	ASSERT_STR_CONTAINS(out_rn.stderr_str, "error: unknown command 'rn'");
	ASSERT_STR_CONTAINS(out_rn.stdout_str, "Did you mean 'run'?");
}

TEST(CLI, did_you_mean_flag)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "build --releas", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "error: unknown flag '--releas'");
	ASSERT_STR_CONTAINS(out.stdout_str, "Did you mean '--release'?");
}

TEST(CLI, next_steps_guidance)
{
	TMPDIR_AUTO(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "new guide_app", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Next steps:");
	ASSERT_STR_CONTAINS(out.stdout_str, "cd guide_app");
	ASSERT_STR_CONTAINS(out.stdout_str, "nour run");
}

TEST(CLI, flag_hints_in_help)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "build --help", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "-C, --dir <path>");
	ASSERT_STR_CONTAINS(out.stdout_str, "-t, --target <name>");
	ASSERT_STR_CONTAINS(out.stdout_str, "-p, --profile <name>");
	ASSERT_STR_CONTAINS(out.stdout_str, "-r, --release");
}

TEST(CLI, build_and_run_nested_modules)
{
	TMPDIR_AUTO(td);
	CliOutput out;

	ASSERT_TRUE(run_cli(td.path, "new nested_cli_app", &out));
	ASSERT_EQ(out.exit_code, 0);

	char prj_dir[512], math_dir[512], adv_dir[512];
	snprintf(prj_dir, sizeof(prj_dir), "%s/nested_cli_app", td.path);
	snprintf(math_dir, sizeof(math_dir), "%s/nested_cli_app/math", td.path);
	snprintf(adv_dir, sizeof(adv_dir), "%s/nested_cli_app/math/advanced", td.path);
	mkdir(math_dir, 0755);
	mkdir(adv_dir, 0755);

	// math/advanced/mod.nour
	char adv_mod[512];
	snprintf(adv_mod, sizeof(adv_mod), "%s/mod.nour", adv_dir);
	{
		FILE *f = fopen(adv_mod, "w");
		ASSERT_NOT_NULL(f);
		defer(fclose, f);
		fputs(
			"Module advanced = {\n"
			"    .sources = { \"*.c\" },\n"
			"    .includes = { \".\" },\n"
			"};\n",
			f
		);
	}

	// math/advanced/adv.h
	char adv_h[512];
	snprintf(adv_h, sizeof(adv_h), "%s/adv.h", adv_dir);
	{
		FILE *f = fopen(adv_h, "w");
		ASSERT_NOT_NULL(f);
		defer(fclose, f);
		fputs("int cube(int x);\n", f);
	}

	// math/advanced/adv.c
	char adv_c[512];
	snprintf(adv_c, sizeof(adv_c), "%s/adv.c", adv_dir);
	{
		FILE *f = fopen(adv_c, "w");
		ASSERT_NOT_NULL(f);
		defer(fclose, f);
		fputs("#include \"adv.h\"\nint cube(int x) { return x * x * x; }\n", f);
	}

	// math/mod.nour
	char math_mod[512];
	snprintf(math_mod, sizeof(math_mod), "%s/mod.nour", math_dir);
	{
		FILE *f = fopen(math_mod, "w");
		ASSERT_NOT_NULL(f);
		defer(fclose, f);
		fputs(
			"#include \"advanced/mod.nour\"\n"
			"Module math = {\n"
			"    .sources = { \"*.c\" },\n"
			"    .includes = { \".\" },\n"
			"    .mods = { &advanced },\n"
			"};\n",
			f
		);
	}

	// math/math.h
	char math_h[512];
	snprintf(math_h, sizeof(math_h), "%s/math.h", math_dir);
	{
		FILE *f = fopen(math_h, "w");
		ASSERT_NOT_NULL(f);
		defer(fclose, f);
		fputs("int double_val(int x);\n", f);
	}

	// math/math.c
	char math_c[512];
	snprintf(math_c, sizeof(math_c), "%s/math.c", math_dir);
	{
		FILE *f = fopen(math_c, "w");
		ASSERT_NOT_NULL(f);
		defer(fclose, f);
		fputs("#include \"math.h\"\nint double_val(int x) { return x * 2; }\n", f);
	}

	// Overwrite project.nour
	char prj_nour[512];
	snprintf(prj_nour, sizeof(prj_nour), "%s/project.nour", prj_dir);
	{
		FILE *f = fopen(prj_nour, "w");
		ASSERT_NOT_NULL(f);
		defer(fclose, f);
		fputs(
			"#include \"math/mod.nour\"\n"
			"Executable nested_cli_app = {\n"
			"    .root = \"src/main.c\",\n"
			"    .mods = { &math },\n"
			"};\n"
			"Project NestedCliProj = {\n"
			"    .version = \"0.1.0\",\n"
			"    .targets = { &nested_cli_app },\n"
			"};\n",
			f
		);
	}

	// Overwrite src/main.c
	char main_c[512];
	snprintf(main_c, sizeof(main_c), "%s/src/main.c", prj_dir);
	{
		FILE *f = fopen(main_c, "w");
		ASSERT_NOT_NULL(f);
		defer(fclose, f);
		fputs(
			"#include <stdio.h>\n"
			"#include \"math.h\"\n"
			"#include \"adv.h\"\n"
			"int main(void) {\n"
			"    printf(\"RESULT: %d\\n\", double_val(5) + cube(3));\n"
			"    return 0;\n"
			"}\n",
			f
		);
	}

	// Run through CLI
	ASSERT_TRUE(run_cli(td.path, "run nested_cli_app", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "RESULT: 37");
}

TEST(CLI, static_library_archive_is_reused)
{
	TMPDIR_AUTO(td);
	// Declarations written on one line.
	write_test_file(
		td.path, "project.nour",
		"Library nums = { .type = STATIC, .sources = { \"src/*.c\" } };\n"
		"Project LibCLI = { .targets = { &nums } };\n"
	);
	write_test_file(td.path, "src/one.c", "int one(void) { return 1; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "1 compiled, 0 reused, archived");

	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "1 reused");
}

TEST(CLI, shared_library_edit_relinks_dependent_and_gc)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Library val = {\n    .type = SHARED,\n    .sources = { \"lib/*.c\" },\n};\n"
		"Executable app = {\n    .root = \"src/main.c\",\n    .deps = { &val },\n};\n"
		"Library unused = { .sources = { \"missing.c\" } };\n"
		"Project Chain = {\n    .targets = { &app },\n};\n"
	);
	write_test_file(td.path, "lib/val.c", "int val(void) { return 1; }\n");
	write_test_file(
		td.path, "src/main.c",
		"#include <stdio.h>\nint val(void);\n"
		"int main(void) { printf(\"VAL=%d\\n\", val()); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "app              1 compiled, 0 reused, linked");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "cached    app              1 reused");

	// The app's own object is reused, but it links against the new library.
	write_test_file(td.path, "lib/val.c", "int val(void) { return 2; }\n");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "app              0 compiled, 1 reused, linked");
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "VAL=2");

	ASSERT_TRUE(run_cli(td.path, "gc", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Removed");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "cached    app              1 reused");
	ASSERT_TRUE(run_cli(td.path, "gc", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "Nothing to remove");
}

TEST(CLITest, run_sets_manifest_dir)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n    .root = \"src/main.c\",\n};\n"
		"Project P = {\n    .targets = { &app },\n};\n"
	);
	write_test_file(
		td.path, "src/main.c",
		"#include <stdio.h>\n#include <stdlib.h>\n"
		"int main(void) { printf(\"ROOT=%s\\n\", getenv(\"NOUR_MANIFEST_DIR\")); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "ROOT=/");
}

// A shared library and an app that prints what the profile defined for each.
// `profiles` holds the Profile declarations, which Nour finds without a list.
static void write_profile_project(const char *dir, const char *cc, const char *profiles)
{
	arena_scratch(a, 4096);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"%s"
			"Library val = {\n    .type = SHARED,\n    .sources = { \"lib/*.c\" },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &val },\n};\n"
			"Project Prof = {\n    .cc = \"%s\",\n    .targets = { &val, &app },\n"
			"};\n",
			profiles, cc
		)
	);
	write_test_file(
		dir, "lib/val.c",
		"#ifndef LEVEL\n#define LEVEL 0\n#endif\nint val(void) { return LEVEL; }\n"
	);
	write_test_file(
		dir, "main.c",
		"#include <stdio.h>\nint val(void);\n"
		"int main(void) {\n#ifdef NDEBUG\n  printf(\"ndebug \");\n#endif\n"
		"#ifdef FROM_CFLAGS\n  printf(\"cflags \");\n#endif\n"
		"  printf(\"LEVEL=%d\\n\", val()); return 0; }\n"
	);
}

#define FAST_PROFILE(level)                                    \
	"Profile fast = {\n    .cflags = { \"-DFROM_CFLAGS\" },\n" \
	"    .ldflags = { \"-L.\" },\n"                            \
	"    .defines = { \"LEVEL=" level "\" },\n};\n"

TEST(CLI, declared_profile_reaches_every_compile_and_link)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_profile_project(td.path, w.cc, FAST_PROFILE("3"));

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run -p fast", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "cflags LEVEL=3");
	ASSERT_TRUE(every_call_has(&w, true, "-DFROM_CFLAGS"));
	// Both the shared library and the app link with the profile's ldflags.
	ASSERT_EQ(cc_calls(&w).links, 2);
	ASSERT_TRUE(every_call_has(&w, false, "-L."));
}

TEST(CLI, declared_release_replaces_the_built_in_flags)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_profile_project(
		td.path, w.cc, "Profile release = {\n    .defines = { \"LEVEL=9\" },\n};\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run --release", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "LEVEL=9");
	ASSERT_TRUE(strstr(out.stdout_str, "ndebug") == NULL);

	arena_scratch(a);
	char *log = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, w.log, &log));
	ASSERT_TRUE(strstr(log, "-O2") == NULL);
}

TEST(CLI, editing_a_profile_recompiles_and_switching_back_does_not)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_profile_project(td.path, w.cc, FAST_PROFILE("3"));

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build -p fast", &out));
	ASSERT_EQ(out.exit_code, 0);

	write_profile_project(td.path, w.cc, FAST_PROFILE("4"));
	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "run -p fast", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "LEVEL=4");
	ASSERT_EQ(cc_calls(&w).compiles, 2);

	// Both earlier builds are cached, so switching between them compiles nothing.
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	write_profile_project(td.path, w.cc, FAST_PROFILE("3"));
	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "run -p fast", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "LEVEL=3");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CLI, unknown_profile_fails_only_when_profiles_are_declared)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_profile_project(
		td.path, w.cc,
		FAST_PROFILE("3") "Profile release = {\n    .defines = { \"LEVEL=9\" },\n};\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build -p fsat", &out));
	ASSERT_TRUE(out.exit_code != 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "unknown profile 'fsat'");
	ASSERT_STR_CONTAINS(out.stderr_str, "debug, release, fast");
	ASSERT_EQ(cc_calls(&w).compiles, 0);

	write_profile_project(td.path, w.cc, "");
	ASSERT_TRUE(run_cli(td.path, "build -p fsat", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CLI, nour_test_applies_the_profile)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Profile fast = {\n    .defines = { \"LEVEL=3\" },\n};\n"
		"Test unit = {\n    .sources = { \"t.c\" },\n};\n"
		"Project Prof = {\n    .tests = { &unit },\n};\n"
	);
	write_test_file(
		td.path, "t.c", "#include <nour/test.h>\nTEST(Level, is_set) { ASSERT_EQ(LEVEL, 3); }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -p fast", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  1 total");
}

TEST(CLI, unknown_profile_fails_in_a_project_without_targets)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Profile fast = {\n    .defines = { \"LEVEL=3\" },\n};\n"
		"Test unit = {\n    .sources = { \"t.c\" },\n};\n"
		"Project Prof = {\n    .tests = { &unit },\n};\n"
	);
	write_test_file(td.path, "t.c", "#include <nour/test.h>\nTEST(A, b) {}\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build -p fsat", &out));
	ASSERT_TRUE(out.exit_code != 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "unknown profile 'fsat'");
}

TEST(CLI, profile_in_an_included_file_is_found)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "profiles.nour", "Profile fast = {\n    .defines = { \"LEVEL=3\" },\n};\n"
	);
	write_test_file(
		td.path, "project.nour",
		"#include \"profiles.nour\"\n"
		"Executable app = {\n    .root = \"main.c\",\n};\n"
		"Project Prof = {\n    .targets = { &app },\n};\n"
	);
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\nint main(void) { printf(\"LEVEL=%d\\n\", LEVEL); }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run -p fast", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "LEVEL=3");
}

TEST(CLI, malformed_script_header_fails_naming_its_line)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = { .root = \"main.c\" };\n"
		"Action gen = script(neds: \"a.json\") {\n"
		"\ttrue\n"
		"};\n"
		"Project P = { .targets = { &app } };\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_TRUE(out.exit_code != 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "project.nour' at line 2: unknown option 'neds'");
}

TEST(CLI, system_library_flags_reach_every_compile_and_the_link)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakePkgConfig p = install_greet(td.path, "-DHAS_GREET");
	write_greet_app(td.path, w.cc);

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "greet=84");
	ASSERT_EQ(cc_calls(&w).compiles, 2);
	ASSERT_TRUE(every_call_has(&w, true, "-DHAS_GREET"));
	ASSERT_TRUE(every_call_has(&w, false, "-lgreet"));
}

TEST(CLI, system_library_named_by_two_targets_is_queried_once)
{
	TMPDIR_AUTO(td);
	FakePkgConfig p = install_greet(td.path, "");
	write_test_file(
		td.path, "project.nour",
		"Library wrap = {\n    .type = SHARED,\n    .sources = { \"lib/*.c\" },\n"
		"    .system = { \"greet\" },\n};\n"
		"Executable app = {\n    .root = \"main.c\",\n    .deps = { &wrap },\n"
		"    .system = { \"greet\" },\n};\n"
		"Project P = {\n    .targets = { &wrap, &app },\n};\n"
	);
	write_test_file(
		td.path, "lib/wrap.c", "#include <greet.h>\nint wrap(void) { return greet() + 1; }\n"
	);
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\n#include <greet.h>\nint wrap(void);\n"
		"int main(void) { printf(\"sum=%d\\n\", wrap() + greet()); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "sum=85");
	ASSERT_EQ(fake_pkg_calls(&p, "--cflags greet"), 1);
	ASSERT_EQ(fake_pkg_calls(&p, "--libs greet"), 1);
}

TEST(CLI, project_without_system_libraries_never_runs_pkg_config)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n    .root = \"main.c\",\n};\n"
		"Project P = {\n    .targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, "/nonexistent/pkg-config", "build", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CLI, system_library_answer_change_recompiles_and_unchanged_does_not)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakePkgConfig p = install_greet(td.path, "-DLEVEL=1");
	write_greet_app(td.path, w.cc);

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);

	remove(w.log);
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_EQ(cc_calls(&w).links, 0);

	arena_scratch(a, 4096);
	fake_pkg_module(
		&p, "greet", rnstr_sprintf(&a, "-I%s/sys -DLEVEL=2\n", td.path),
		rnstr_sprintf(&a, "-L%s/sys -lgreet\n", td.path)
	);
	remove(w.log);
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 2);
	ASSERT_TRUE(every_call_has(&w, true, "-DLEVEL=2"));
}

TEST(CLI, test_target_builds_against_its_system_library)
{
	TMPDIR_AUTO(td);
	FakePkgConfig p = install_greet(td.path, "");
	write_test_file(
		td.path, "project.nour",
		"Test unit = {\n    .sources = { \"t.c\" },\n    .system = { \"greet\" },\n};\n"
		"Project P = {\n    .tests = { &unit },\n};\n"
	);
	write_test_file(
		td.path, "t.c",
		"#include <nour/test.h>\n#include <greet.h>\nTEST(Greet, answers) { ASSERT_EQ(greet(), 42); }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  1 total");
}

TEST(CLI, missing_system_library_fails_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakePkgConfig p = install_greet(td.path, "");
	write_app_needing(td.path, w.cc, "nosuchlib");

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "'nosuchlib'");
	ASSERT_STR_CONTAINS(out.stderr_str, "'app'");
	ASSERT_STR_CONTAINS(
		out.stderr_str, "Package nosuchlib was not found in the pkg-config search path."
	);
}

TEST(CLI, missing_system_library_of_a_test_fails_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakePkgConfig p = install_greet(td.path, "");
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library base = {\n    .sources = { \"lib/*.c\" },\n};\n"
			"Test unit = {\n    .sources = { \"t.c\" },\n    .deps = { &base },\n"
			"    .system = { \"nosuchlib\" },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &base },\n"
			"    .tests = { &unit },\n};\n",
			w.cc
		)
	);
	write_test_file(td.path, "lib/base.c", "int base(void) { return 1; }\n");
	write_test_file(td.path, "t.c", "#include <nour/test.h>\nTEST(Base, ok) { }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "test", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "system library 'nosuchlib' of 'unit'");
}

TEST(CLI, system_library_without_pkg_config_says_it_is_needed)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_app_needing(td.path, w.cc, "greet");

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, "/nonexistent/pkg-config", "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_STR_CONTAINS(
		out.stderr_str,
		"cannot run '/nonexistent/pkg-config', needed for system library 'greet' of 'app'"
	);
}

TEST(CLI, missing_system_library_of_a_target_not_built_does_not_fail)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakePkgConfig p = install_greet(td.path, "");
	write_app_needing(td.path, w.cc, "nosuchlib");

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "build -t base", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 1);
}

TEST(CLI, library_system_library_reaches_dependents_through_another_library)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakePkgConfig p = install_greet(td.path, "-DHAS_GREET");
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library wrap = {\n    .sources = { \"wrap.c\" },\n    .system = { \"greet\" },\n};\n"
			"Library mid = {\n    .sources = { \"mid.c\" },\n    .deps = { &wrap },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &mid },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &wrap, &mid, &app },\n};\n",
			w.cc
		)
	);
	write_test_file(
		td.path, "wrap.c", "#include <greet.h>\nint wrap(void) { return greet() + 1; }\n"
	);
	write_test_file(
		td.path, "mid.c",
		"#include <greet.h>\nint wrap(void);\nint mid(void) { return wrap() + 1; }\n"
	);
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\n#include <greet.h>\nint mid(void);\n"
		"int main(void) { printf(\"sum=%d\\n\", mid() + greet()); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "sum=86");
	ASSERT_EQ(cc_calls(&w).compiles, 3);
	ASSERT_TRUE(every_call_has(&w, true, "-DHAS_GREET"));
	ASSERT_TRUE(every_call_has(&w, false, "-lgreet"));

	// GNU ld resolves left to right: the library must follow the archive that uses it.
	CcCalls c = cc_calls(&w);
	const char *archive = strstr(c.link, "libwrap.a");
	const char *lib = strstr(c.link, "-lgreet");
	ASSERT_TRUE(archive && lib && archive < lib);
}

TEST(CLI, executable_system_library_reaches_the_test_of_it)
{
	TMPDIR_AUTO(td);
	FakePkgConfig p = install_greet(td.path, "");
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n    .sources = { \"src/*.c\" },\n    .system = { \"greet\" },\n};\n"
		"Test unit = {\n    .sources = { \"t.c\" },\n    .deps = { &app },\n};\n"
		"Project P = {\n    .targets = { &app },\n    .tests = { &unit },\n};\n"
	);
	write_test_file(
		td.path, "src/main.c", "int twice(void);\nint main(void) { return twice(); }\n"
	);
	write_test_file(
		td.path, "src/twice.c", "#include <greet.h>\nint twice(void) { return 2 * greet(); }\n"
	);
	write_test_file(
		td.path, "t.c",
		"#include <nour/test.h>\nint twice(void);\n"
		"TEST(Twice, doubles) { ASSERT_EQ(twice(), 84); }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  1 total");
}

TEST(CLI, system_library_named_by_a_library_and_its_app_is_linked_once)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakePkgConfig p = install_greet(td.path, "");
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library wrap = {\n    .sources = { \"wrap.c\" },\n    .system = { \"greet\" },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &wrap },\n"
			"    .system = { \"greet\" },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &wrap, &app },\n};\n",
			w.cc
		)
	);
	write_test_file(
		td.path, "wrap.c", "#include <greet.h>\nint wrap(void) { return greet() + 1; }\n"
	);
	write_test_file(
		td.path, "main.c",
		"#include <greet.h>\nint wrap(void);\nint main(void) { return wrap() - greet() - 1; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(link_arg_count(&w, "-lgreet"), 1);
}

TEST(CLI, system_library_flags_are_split_as_a_shell_would)
{
	TMPDIR_AUTO(td);
	FakePkgConfig p = install_greet(td.path, "");
	ASSERT_TRUE(run_sh("cd \"%s\" && mv sys \"My Libs\"", td.path));
	arena_scratch(a, 4096);
	// pkg-config escapes a space in a path and the quotes of a define.
	fake_pkg_module(
		&p, "greet",
		rnstr_sprintf(&a, "-I%s/My\\ Libs -DWHO=\\\"world\\\" '-DTAG=\"a b\"'\n", td.path),
		rnstr_sprintf(&a, "-L%s/My\\ Libs -lgreet\n", td.path)
	);
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n    .root = \"main.c\",\n    .system = { \"greet\" },\n};\n"
		"Project P = {\n    .targets = { &app },\n};\n"
	);
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\n#include <greet.h>\n"
		"int main(void) { printf(\"%s %s %d\\n\", WHO, TAG, greet()); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "world a b 42");
}

TEST(CLI, pkg_config_killed_by_a_signal_says_so)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_app_needing(td.path, w.cc, "greet");
	write_test_script(td.path, "crash.sh", "#!/bin/sh\nkill -9 $$\n");

	arena_scratch(a, 4096);
	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, rnstr_path(&a, td.path, "crash.sh", NULL), "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "system library 'greet' of 'app': killed by signal 9");
}

TEST(CLI, pkg_config_not_on_path_is_not_run_from_the_current_directory)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_app_needing(td.path, w.cc, "greet");
	write_test_script(td.path, "pc-here", "#!/bin/sh\ntouch ran-here\n");

	arena_scratch(a, 4096);
	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, "pc-here", "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "cannot run 'pc-here'");
	ASSERT_FALSE(fs_file_exists(rnstr_path(&a, td.path, "ran-here", NULL)));
}

TEST(CLI, pkg_config_variable_may_carry_arguments)
{
	TMPDIR_AUTO(td);
	FakePkgConfig p = install_greet(td.path, "");
	write_greet_app(td.path, "cc");

	arena_scratch(a, 4096);
	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, rnstr_sprintf(&a, "/bin/sh '%s'", p.path), "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "greet=84");
}

// Whether `first` appears in `text`, and `second` after it.
static bool appears_before(const char *text, const char *first, const char *second)
{
	const char *at = strstr(text, first);
	return at && strstr(at + strlen(first), second);
}

TEST(CLI, targets_compiling_together_keep_one_status_line_each_in_plan_order)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library one = {\n    .sources = { \"one/*.c\" },\n};\n"
			"Library two = {\n    .type = SHARED,\n    .sources = { \"two/*.c\" },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &one, &two },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &one, &two, &app },\n};\n",
			w.cc
		)
	);
	write_test_file(td.path, "one/one.c", "int one(void) { return 1; }\n");
	write_test_file(td.path, "one/uno.c", "int uno(void) { return 1; }\n");
	write_test_file(td.path, "two/two.c", "int two(void) { return 2; }\n");
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\nint one(void); int two(void);\n"
		"int main(void) { printf(\"sum=%d\\n\", one() + two()); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run -j4", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "sum=3");
	ASSERT_STR_CONTAINS(out.stdout_str, "one              2 compiled, 0 reused, archived");
	ASSERT_STR_CONTAINS(out.stdout_str, "two              1 compiled, 0 reused, linked");
	ASSERT_STR_CONTAINS(out.stdout_str, "app              1 compiled, 0 reused, linked");
	ASSERT_TRUE(appears_before(out.stdout_str, "ok        one", "ok        two"));
	ASSERT_TRUE(appears_before(out.stdout_str, "ok        two", "ok        app"));
	ASSERT_STR_CONTAINS(out.stdout_str, "(3 targets, 4 compiled, 0 reused, 0 warnings)");

	// Nothing changed: nothing compiles or links.
	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "build -j4", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(appears_before(out.stdout_str, "cached    one", "cached    two"));
	ASSERT_TRUE(appears_before(out.stdout_str, "cached    two", "cached    app"));
	ASSERT_STR_CONTAINS(out.stdout_str, "(3 targets, 0 compiled, 4 reused, 0 warnings)");
	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 0);
	ASSERT_EQ(c.links, 0);
}

TEST(CLI, a_failed_compile_leaves_every_target_unfinished)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library one = {\n    .sources = { \"one/*.c\" },\n};\n"
			"Executable app = {\n    .sources = { \"app/*.c\" },\n    .deps = { &one },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &one, &app },\n};\n",
			w.cc
		)
	);
	write_test_file(td.path, "one/one.c", "int one(void) { return 1; }\n");
	write_test_file(td.path, "app/main.c", "int one(void);\nint main(void) { return one( }\n");

	// `one` compiled fine, but nothing is archived or linked once any compile fails.
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build -j4", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_TRUE(strstr(out.stdout_str, "ok        one") == NULL);
	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 2);
	ASSERT_EQ(c.links, 0);
	ASSERT_TRUE(run_sh("test -z \"$(find \"%s/build\" -name 'libone*' 2>/dev/null)\"", td.path));

	// Fixed: `one` is reused from the cache, so only the broken file compiles.
	write_test_file(td.path, "app/main.c", "int one(void);\nint main(void) { return one(); }\n");
	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "build -j4", &out));
	ASSERT_EQ(out.exit_code, 0);
	c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 1);
	ASSERT_EQ(c.links, 1);
	ASSERT_TRUE(run_sh("test -n \"$(find \"%s/build\" -name 'libone*')\"", td.path));
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 1);
}

// Four sources: a.c and c.c are broken, b.c and d.c are fine. One job, so they run in order.
static void write_two_broken(const char *dir, const LoggingCc *w)
{
	arena_scratch(a, 2048);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Executable app = {\n    .sources = { \"src/*.c\" },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &app },\n};\n",
			w->cc
		)
	);
	write_test_file(dir, "src/a.c", "int a(void) { return ( }\n");
	write_test_file(dir, "src/b.c", "int b(void) { return 2; }\n");
	write_test_file(dir, "src/c.c", "int c(void) { return ( }\n");
	write_test_file(dir, "src/d.c", "int d(void) { return 4; }\nint main(void) { return 0; }\n");
}

TEST(CLI, a_failed_compile_stops_new_ones_unless_keep_going)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_two_broken(td.path, &w);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build -j1", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Build failed for target 'app'");
	ASSERT_EQ(cc_calls(&w).compiles, 1); // a.c failed, so b.c, c.c and d.c never started
}

TEST(CLI, keep_going_compiles_the_rest_and_says_how_many_failed)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_two_broken(td.path, &w);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build -j1 --keep-going", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 4);
	// Both broken files show their errors, and nothing links.
	ASSERT_STR_CONTAINS(out.stderr_str, "a.c");
	ASSERT_STR_CONTAINS(out.stderr_str, "c.c");
	ASSERT_STR_CONTAINS(out.stderr_str, "2 compiles failed");
	ASSERT_EQ(cc_calls(&w).links, 0);

	// Fixed, only the two that failed compile again: the others were stored.
	write_test_file(td.path, "src/a.c", "int a(void) { return 1; }\n");
	write_test_file(td.path, "src/c.c", "int c(void) { return 3; }\n");
	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "build -j1", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 2);
}

TEST(CLI, keep_going_with_one_failure_reports_it_as_usual)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_two_broken(td.path, &w);
	write_test_file(td.path, "src/c.c", "int c(void) { return 3; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build -j1 -k", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 4);
	ASSERT_STR_CONTAINS(out.stderr_str, "Build failed for target 'app'");
	ASSERT_NULL(strstr(out.stderr_str, "compiles failed"));
}

TEST(CLI, header_only_library_reaches_the_app_and_builds_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library stb = {\n    .public_includes = { \"vendor/stb\" },\n"
			"    .public_defines = { \"STB_LEVEL=7\" },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &stb },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &stb, &app },\n};\n",
			w.cc
		)
	);
	write_test_file(
		td.path, "vendor/stb/stb.h", "static inline int stb(void) { return STB_LEVEL * 6; }\n"
	);
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\n#include \"stb.h\"\n"
		"int main(void) { printf(\"stb=%d\\n\", stb()); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "stb=42");
	// No status line for the library, and it is not counted as a target.
	ASSERT_STR_CONTAINS(out.stdout_str, "(1 target,");
	ASSERT_TRUE(strstr(out.stdout_str, "  stb") == NULL);
	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 1);
	ASSERT_EQ(c.links, 1);
	ASSERT_TRUE(strstr(c.link, "libstb") == NULL);
}

TEST(CLI, header_only_library_passes_on_its_own_dependency)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library nums = {\n    .sources = { \"nums/*.c\" },\n"
			"    .public_includes = { \"nums\" },\n};\n"
			"Library wrap = {\n    .public_includes = { \"wrap\" },\n    .deps = { &nums },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &wrap },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &nums, &wrap, &app },\n};\n",
			w.cc
		)
	);
	write_test_file(td.path, "nums/nums.h", "int nums(void);\n");
	write_test_file(td.path, "nums/nums.c", "int nums(void) { return 40; }\n");
	write_test_file(
		td.path, "wrap/wrap.h",
		"#include \"nums.h\"\nstatic inline int wrap(void) { return nums() + 2; }\n"
	);
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\n#include \"wrap.h\"\n"
		"int main(void) { printf(\"wrap=%d\\n\", wrap()); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "wrap=42");
	ASSERT_STR_CONTAINS(out.stdout_str, "(2 targets,");
	ASSERT_TRUE(strstr(cc_calls(&w).link, "libnums.a") != NULL);
}

TEST(CLI, library_whose_modules_have_no_sources_is_header_only)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Module inner = {\n    .includes = { \"vendor/stb\" },\n};\n"
			"Module outer = {\n    .mods = { &inner },\n};\n"
			"Library stb = {\n    .mods = { &outer },\n"
			"    .public_includes = { \"vendor/stb\" },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &stb },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &stb, &app },\n};\n",
			w.cc
		)
	);
	write_test_file(td.path, "vendor/stb/stb.h", "static inline int stb(void) { return 42; }\n");
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\n#include \"stb.h\"\n"
		"int main(void) { printf(\"stb=%d\\n\", stb()); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "stb=42");
	ASSERT_STR_CONTAINS(out.stdout_str, "(1 target,");
	ASSERT_EQ(cc_calls(&w).compiles, 1);
}

TEST(CLI, library_sources_matching_nothing_is_not_header_only)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Library stb = {\n    .sources = { \"src/*.c\" },\n"
		"    .public_includes = { \"vendor/stb\" },\n};\n"
		"Executable app = {\n    .root = \"main.c\",\n    .deps = { &stb },\n};\n"
		"Project P = {\n    .targets = { &stb, &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Target 'stb': no files found matching 'src/*.c'");
}

TEST(CLI, prebuilt_static_library_reaches_the_app_through_another_library)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello(td.path, 7);
	write_prebuilt_app(td.path, w.cc, "vendor/hello/libhello.a");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=7 mid=8");
	// Only mid and app compile; the prebuilt archive is linked from where it is.
	ASSERT_EQ(cc_calls(&w).compiles, 2);
	ASSERT_TRUE(every_call_has(&w, true, "vendor/hello/include"));

	// GNU ld resolves left to right: the prebuilt archive follows the one that uses it.
	CcCalls c = cc_calls(&w);
	const char *mid = strstr(c.link, "libmid.a");
	const char *hello = strstr(c.link, "vendor/hello/libhello.a");
	ASSERT_TRUE(mid && hello && mid < hello);
}

TEST(CLI, replacing_a_prebuilt_static_library_relinks_and_unchanged_does_not)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello(td.path, 7);
	write_prebuilt_app(td.path, w.cc, "vendor/hello/libhello.a");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	// Nour built nothing for it, so it gets no status line.
	ASSERT_NULL(strstr(out.stdout_str, "hello"));

	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_EQ(cc_calls(&w).links, 0);

	vendor_hello(td.path, 9);
	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=9 mid=10");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_EQ(cc_calls(&w).links, 1);
}

TEST(CLI, prebuilt_library_with_an_absolute_path_is_used_from_there)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello(td.path, 7);
	arena_scratch(a, 1024);
	write_prebuilt_app(td.path, w.cc, rnstr_path(&a, td.path, "vendor/hello/libhello.a", NULL));

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=7 mid=8");
}

TEST(CLI, missing_prebuilt_library_fails_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello(td.path, 7);
	write_prebuilt_app(td.path, w.cc, "vendor/nope/libnope.a");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "'hello'");
	ASSERT_STR_CONTAINS(out.stderr_str, "'vendor/nope/libnope.a'");
}

TEST(CLI, prebuilt_library_with_an_unknown_extension_fails_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello(td.path, 7);
	write_test_file(td.path, "vendor/hello/hello.lib", "not a library\n");
	write_prebuilt_app(td.path, w.cc, "vendor/hello/hello.lib");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "'hello'");
	ASSERT_STR_CONTAINS(out.stderr_str, ".a, .so, .so.<version> or .dylib");
}

TEST(CLI, prebuilt_library_with_sources_fails_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello(td.path, 7);
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library hello = {\n    .path = \"vendor/hello/libhello.a\",\n"
			"    .sources = { \"vendor/hello/hello.c\" },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &hello },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &hello, &app },\n};\n",
			w.cc
		)
	);
	write_test_file(
		td.path, "main.c", "int hello(void);\nint main(void) { return hello() - 7; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "'hello'");
	ASSERT_STR_CONTAINS(out.stderr_str, ".path");
}

TEST(CLI, prebuilt_archive_declared_shared_fails_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello(td.path, 7);
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library hello = {\n    .type = SHARED,\n    .path = \"vendor/hello/libhello.a\",\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &hello },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &hello, &app },\n};\n",
			w.cc
		)
	);
	write_test_file(
		td.path, "main.c", "int hello(void);\nint main(void) { return hello() - 7; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "'hello'");
	ASSERT_STR_CONTAINS(out.stderr_str, "SHARED");
}

#ifdef __APPLE__
#define SHARED_HELLO "libhello.dylib"
#else
#define SHARED_HELLO "libhello.so"
#endif

TEST(CLI, prebuilt_shared_library_is_copied_next_to_the_program)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello_shared(td.path, 7, SHARED_HELLO, SHARED_HELLO);
	write_prebuilt_app(td.path, w.cc, "vendor/hello/" SHARED_HELLO);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=7 mid=8");
	ASSERT_EQ(cc_calls(&w).compiles, 2);
	ASSERT_NULL(strstr(out.stdout_str, "hello "));

	// The output directory runs on its own: the program loads the copy.
	arena_scratch(a, 1024);
	ASSERT_RESULT_OK(fs_rename(
		rnstr_path(&a, td.path, "vendor/hello", NULL), rnstr_path(&a, td.path, "vendor/gone", NULL)
	));
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}

#ifdef __APPLE__
#define VERSIONED_HELLO "libhello.1.dylib"
#else
#define VERSIONED_HELLO "libhello.so.1"
#endif

TEST(CLI, prebuilt_shared_library_is_copied_under_the_name_the_loader_looks_for)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello_shared(td.path, 7, SHARED_HELLO, VERSIONED_HELLO);
	write_prebuilt_app(td.path, w.cc, "vendor/hello/" SHARED_HELLO);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);

	arena_scratch(a, 1024);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/debug", VERSIONED_HELLO, NULL)));
	ASSERT_RESULT_OK(fs_rename(
		rnstr_path(&a, td.path, "vendor/hello", NULL), rnstr_path(&a, td.path, "vendor/gone", NULL)
	));
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}

#ifndef __APPLE__
TEST(CLI, prebuilt_shared_library_without_a_soname_is_found_next_to_the_program)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello_shared(td.path, 7, "libhello.so", NULL);
	write_prebuilt_app(td.path, w.cc, "vendor/hello/libhello.so");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);

	// Linked by name: by path, the program would record the copy's absolute path.
	ASSERT_NOT_NULL(strstr(cc_calls(&w).link, "-l:libhello.so"));
	arena_scratch(a, 1024);
	ASSERT_RESULT_OK(fs_rename(
		rnstr_path(&a, td.path, "vendor/hello", NULL), rnstr_path(&a, td.path, "vendor/gone", NULL)
	));
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}
#endif

TEST(CLI, replacing_a_prebuilt_shared_library_relinks_and_unchanged_does_not)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello_shared(td.path, 7, SHARED_HELLO, SHARED_HELLO);
	write_prebuilt_app(td.path, w.cc, "vendor/hello/" SHARED_HELLO);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);

	arena_scratch(a, 1024);
	const char *copy = rnstr_path(&a, td.path, "build/debug", SHARED_HELLO, NULL);
	struct stat before;
	ASSERT_EQ(stat(copy, &before), 0);

	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).links, 0);
	// An unchanged file is not copied again.
	struct stat after;
	ASSERT_EQ(stat(copy, &after), 0);
	ASSERT_EQ(after.st_ino, before.st_ino);

	vendor_hello_shared(td.path, 9, SHARED_HELLO, SHARED_HELLO);
	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=9 mid=10");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	// mid is a static archive, so only the app links.
	ASSERT_EQ(cc_calls(&w).links, 1);
}

TEST(CLI, prebuilt_shared_library_with_a_version_suffix_is_linked_and_runs)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello_shared(td.path, 7, "libhello.so.1", "libhello.so.1");
	write_prebuilt_app(td.path, w.cc, "vendor/hello/libhello.so.1");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	CcCalls c = cc_calls(&w);
#ifdef __APPLE__
	ASSERT_NOT_NULL(strstr(c.link, "build/debug/libhello.so.1"));
#else
	ASSERT_NOT_NULL(strstr(c.link, "-l:libhello.so.1"));
#endif

	arena_scratch(a, 1024);
	ASSERT_RESULT_OK(fs_rename(
		rnstr_path(&a, td.path, "vendor/hello", NULL), rnstr_path(&a, td.path, "vendor/gone", NULL)
	));
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}

TEST(CLI, two_prebuilt_shared_libraries_copied_under_one_name_fail_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello_shared(td.path, 7, "libhello.so", "libhello.so");
	arena_scratch(a, 4096);
	ASSERT_RESULT_OK(fs_copy_file(
		&a, rnstr_path(&a, td.path, "vendor/hello/libhello.so", NULL),
		rnstr_path(&a, td.path, "vendor/libhello.so", NULL), NULL
	));
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library hello = {\n    .path = \"vendor/hello/libhello.so\",\n};\n"
			"Library other = {\n    .path = \"vendor/libhello.so\",\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &hello, &other },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &hello, &other, &app },\n};\n",
			w.cc
		)
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "'hello'");
	ASSERT_STR_CONTAINS(out.stderr_str, "'other'");
	ASSERT_STR_CONTAINS(out.stderr_str, "'libhello.so'");
}

TEST(CLI, prebuilt_shared_library_copied_over_a_built_one_fails_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	vendor_hello_shared(td.path, 7, "libhello.so", "libhello.so");
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library vendored = {\n    .path = \"vendor/hello/libhello.so\",\n};\n"
			"Library hello = {\n    .type = SHARED,\n    .sources = { \"hello.c\" },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &vendored, &hello },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &vendored, &hello, &app },\n};\n",
			w.cc
		)
	);
	write_test_file(td.path, "hello.c", "int built(void) { return 1; }\n");
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "'vendored'");
	ASSERT_STR_CONTAINS(out.stderr_str, "'libhello.so'");
}

TEST(CLI, prebuilt_library_path_in_an_included_file_is_relative_to_it)
{
	TMPDIR_AUTO(td);
	vendor_hello(td.path, 7);
	write_test_file(
		td.path, "vendor/hello/hello.nour",
		"Library hello = {\n    .path = \"libhello.a\",\n"
		"    .public_includes = { \"include\" },\n};\n"
	);
	write_test_file(
		td.path, "project.nour",
		"#include \"vendor/hello/hello.nour\"\n"
		"Executable app = {\n    .root = \"main.c\",\n    .deps = { &hello },\n};\n"
		"Project P = {\n    .targets = { &hello, &app },\n};\n"
	);
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\n#include <hello.h>\n"
		"int main(void) { printf(\"hello=%d\\n\", hello()); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=7");
}

TEST(CLI, init_keeps_the_files_already_there)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "src/main.c", "int main(void) { return 7; }\n");
	write_test_file(td.path, ".gitignore", "secrets.txt\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "init demo", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Kept");
	ASSERT_STR_CONTAINS(out.stdout_str, "add .nour/ and build/ to it");

	arena_scratch(a, 4096);
	char *text = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, rnstr_path(&a, td.path, "src/main.c", NULL), &text));
	ASSERT_STR_EQ(text, "int main(void) { return 7; }\n");
	ASSERT_RESULT_OK(fs_read_file(&a, rnstr_path(&a, td.path, ".gitignore", NULL), &text));
	ASSERT_STR_EQ(text, "secrets.txt\n");
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "project.nour", NULL)));
}

TEST(CLI, linker_flags_that_repeat_a_word_reach_a_dependents_link_whole)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_test_file(td.path, "a.c", "int a(void) { return 0; }\n");
	write_test_file(td.path, "b.c", "int b(void) { return 0; }\n");
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library one = { .sources = { \"a.c\" }, .ldflags = { \"-lm\",\n"
			"    \"-Xlinker\", \"-rpath\", \"-Xlinker\", \"/one\",\n"
			"    \"-Xlinker\", \"-rpath\", \"-Xlinker\", \"/two\" } };\n"
			"Library two = { .sources = { \"b.c\" }, .ldflags = { \"-lm\" } };\n"
			"Executable app = { .root = \"main.c\", .deps = { &one, &two } };\n"
			"Project P = { .cc = \"%s\", .targets = { &one, &two, &app } };\n",
			w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	CcCalls calls = cc_calls(&w);
	const char *link = calls.link;
	ASSERT_STR_CONTAINS(link, "-Xlinker -rpath -Xlinker /one -Xlinker -rpath -Xlinker /two");
	// A library both name is still passed once.
	const char *first = strstr(link, "-lm");
	ASSERT_TRUE(first != NULL);
	ASSERT_NULL(strstr(first + 1, "-lm"));
}

TEST(CLI, relative_flags_are_read_from_the_project_with_dash_C)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "proj/vendor/include/v.h", "#define V 0\n");
	write_test_file(td.path, "proj/main.c", "#include \"v.h\"\nint main(void) { return V; }\n");
	write_test_file(
		td.path, "proj/project.nour",
		"Executable app = { .root = \"main.c\", .cflags = { \"-Ivendor/include\" } };\n"
		"Project P = { .targets = { &app } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build -C proj", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 1024);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "proj/build/debug/app", NULL)));
}

TEST(CLI, a_project_folder_with_glob_characters_finds_its_sources)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "app [old]/src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "app [old]/project.nour",
		"Executable app = { .sources = { \"src/*.c\" } };\nProject P = { .targets = { &app } };\n"
	);

	arena_scratch(a, 1024);
	CliOutput out;
	ASSERT_TRUE(run_cli(rnstr_path(&a, td.path, "app [old]", NULL), "build", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CLI, every_argument_after_the_dashes_reaches_the_program)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\nint main(int argc, char **argv) {\n"
		"    printf(\"args=%d last=%s\\n\", argc - 1, argv[argc - 1]);\n    return 0;\n}\n"
	);
	write_test_file(
		td.path, "project.nour",
		"Executable app = { .root = \"main.c\" };\nProject P = { .targets = { &app } };\n"
	);

	arena_scratch(a, 4096);
	strbuf_open(&a);
	strbuf_append(&a, "run --");
	for (i32 i = 1; i <= 70; ++i) {
		strbuf_printf(&a, " a%d", i);
	}
	const char *args = strbuf_finish(&a);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, args, &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "args=70 last=a70");
}

TEST(CLI, two_static_libraries_with_one_file_name_are_an_error)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "a.c", "int a(void) { return 0; }\n");
	write_test_file(td.path, "b.c", "int b(void) { return 0; }\n");
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "project.nour",
		"Library foo = { .sources = { \"a.c\" } };\n"
		"Library libfoo = { .sources = { \"b.c\" } };\n"
		"Executable app = { .root = \"main.c\", .deps = { &foo, &libfoo } };\n"
		"Project P = { .targets = { &foo, &libfoo, &app } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "both put 'libfoo.a'");
}

TEST(CLI, libraries_of_different_tests_with_one_file_name_are_an_error)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "a.c", "int a(void) { return 0; }\n");
	write_test_file(td.path, "b.c", "int b(void) { return 0; }\n");
	write_test_file(td.path, "t1.c", "#include <nour/test.h>\nTEST(one, ok) { EXPECT_TRUE(1); }\n");
	write_test_file(td.path, "t2.c", "#include <nour/test.h>\nTEST(two, ok) { EXPECT_TRUE(1); }\n");
	write_test_file(
		td.path, "project.nour",
		"Library foo = { .sources = { \"a.c\" } };\n"
		"Library libfoo = { .sources = { \"b.c\" } };\n"
		"Test one = { .sources = { \"t1.c\" }, .deps = { &foo } };\n"
		"Test two = { .sources = { \"t2.c\" }, .deps = { &libfoo } };\n"
		"Project P = { .targets = { &foo, &libfoo }, .tests = { &one, &two } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "both put 'libfoo.a'");
}

TEST(CLI, clean_says_how_much_it_freed)
{
	TMPDIR_AUTO(td);
	// 2 MiB of build output and 3 MiB of downloaded repository.
	ASSERT_TRUE(run_sh(
		"cd '%s' && mkdir -p build .nour/deps/foo && "
		"dd if=/dev/zero of=build/blob bs=1024 count=2048 2>/dev/null && "
		"dd if=/dev/zero of=.nour/deps/foo/blob bs=1024 count=3072 2>/dev/null",
		td.path
	));

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "clean", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "build cache");
	ASSERT_STR_CONTAINS(out.stdout_str, "2.0 MiB");
	ASSERT_STR_CONTAINS(out.stdout_str, "dependencies");
	ASSERT_STR_CONTAINS(out.stdout_str, "3.0 MiB");
	ASSERT_STR_CONTAINS(out.stdout_str, "Cleaned 5.0 MiB");

	ASSERT_TRUE(run_cli(td.path, "clean", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Nothing to clean");
	ASSERT_NULL(strstr(out.stdout_str, "Cleaned"));
}
