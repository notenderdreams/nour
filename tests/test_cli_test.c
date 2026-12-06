#include "test.h"
#include "support.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* `nour test` from the outside: exit codes, output and flags, on a project
 * with an app, a data directory, one test file that passes when given the
 * argument "x y", and one that always fails. */

static void write_project(const char *dir)
{
	write_test_file(
		dir, "project.nour",
		"Executable app = {\n    .root = \"src/main.c\",\n    .sources = { \"src/*.c\" },\n};\n"
		"Test unit = {\n    .sources = { \"tests/*.c\" },\n    .deps = { &app },\n"
		"    .data = \"data\",\n};\n"
		"Project T = {\n    .targets = { &app },\n    .tests = { &unit },\n};\n"
	);
	write_test_file(dir, "src/twice.c", "int twice(int x) { return 2 * x; }\n");
	write_test_file(dir, "src/main.c", "int twice(int x); int main(void) { return twice(0); }\n");
	write_test_file(dir, "data/note.txt", "hi\n");
	write_test_file(
		dir, "tests/a_math.c",
		"#include <nour/test.h>\n"
		"int twice(int x);\n"
		"TEST(math, twice) { ASSERT_EQ(twice(2), 4); }\n"
		"TEST(math, data) {\n"
		"    char *t = test_read_file(\"note.txt\");\n"
		"    ASSERT_STR_EQ(t, \"hi\\n\");\n"
		"    free(t);\n"
		"}\n"
		"TEST(math, args) {\n"
		"    ASSERT_EQ(nour_test_argc(), 1);\n"
		"    ASSERT_STR_EQ(nour_test_argv()[0], \"x y\");\n"
		"}\n"
	);
	write_test_file(
		dir, "tests/b_broken.c",
		"#include <nour/test.h>\nTEST(broken, fails) { EXPECT_EQ(1, 2); }\n"
	);
}

#define TEST_PROJECT(td) \
	TMPDIR_AUTO(td);     \
	write_project(td.path)

TEST(CLITest, help)
{
	CliOutput out;
	ASSERT_TRUE(run_cli(NULL, "test --help", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "test — Builds every Test");
	ASSERT_STR_CONTAINS(out.stdout_str, "--fail-fast");
}

TEST(CLITest, failure_exits_1_and_shows_where)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -- 'x y'", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "3 passed, 1 failed");
	ASSERT_STR_CONTAINS(out.stdout_str, "tests/b_broken.c:2  expected 1 == 2");
	// Piped output carries no color codes.
	ASSERT_NULL(strchr(out.stdout_str, '\033'));
}

TEST(CLITest, filter_args_and_named_test)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -f 'math.t*'", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "1 test: 1 passed");

	ASSERT_TRUE(run_cli(td.path, "test -f 'math.*' -- 'x y'", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "3 passed");

	// Without the argument, math.args fails.
	ASSERT_TRUE(run_cli(td.path, "test -f 'math.*'", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "2 passed, 1 failed");

	ASSERT_TRUE(run_cli(td.path, "test unit -f 'math.data'", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "1 passed");

	ASSERT_TRUE(run_cli(td.path, "test -f nope", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "no test matched 'nope'");
}

TEST(CLITest, list_and_fail_fast)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test --list", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "math.args");
	ASSERT_STR_CONTAINS(out.stdout_str, "broken.fails");

	ASSERT_TRUE(run_cli(td.path, "test -j 1 --fail-fast -f 'broken.*'", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "1 failed");
}

TEST(CLITest, build_and_manifest_errors_exit_2)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test nope", &out));
	ASSERT_EQ(out.exit_code, 2);
	ASSERT_STR_CONTAINS(out.stderr_str, "'nope' not found");

	write_test_file(td.path, "tests/c_bad.c", "int x = ;\n");
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 2);
	ASSERT_STR_CONTAINS(out.stderr_str, "error:");

	write_test_file(
		td.path, "project.nour",
		"Executable app = { .root = \"src/main.c\" };\nProject T = { .targets = { &app } };\n"
	);
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 2);
	ASSERT_STR_CONTAINS(out.stderr_str, "declares no tests");
}

TEST(CLITest, release_and_dir_flags)
{
	TEST_PROJECT(td);
	CliOutput out;
	// From anywhere, pointed at the project with -C.
	char args[600];
	snprintf(args, sizeof(args), "test -C '%s' -r -f 'math.twice'", td.path);
	ASSERT_TRUE(run_cli(NULL, args, &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "[release]");
	ASSERT_STR_CONTAINS(out.stdout_str, "1 passed");

	char bin[600];
	snprintf(bin, sizeof(bin), "%s/build/release/tests/unit/a_math", td.path);
	ASSERT_TRUE(access(bin, X_OK) == 0);
}

TEST(CLITest, bad_jobs_is_a_usage_error)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test --jobs=-1", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "'--jobs' must be 0 or more");

	ASSERT_TRUE(run_cli(td.path, "test -j many", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "expects integer");
}

TEST(CLITest, crash_is_reported_with_its_signal)
{
	TEST_PROJECT(td);
	write_test_file(
		td.path, "tests/c_crash.c",
		"#include <nour/test.h>\n#include <stdlib.h>\nTEST(crash, now) { abort(); }\n"
	);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -f 'crash.*'", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "crash.now  CRASHED (SIGABRT)");
	ASSERT_STR_CONTAINS(out.stdout_str, "1 crashed");
}
