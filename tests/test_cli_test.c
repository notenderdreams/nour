#include "test.h"
#include "support.h"
#include "arena.h"
#include "fs.h"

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
	ASSERT_STR_CONTAINS(out.stdout_str, "FAILED:  4 total   3 passed   1 failed");
	ASSERT_STR_CONTAINS(out.stdout_str, "Failures (1)");
	ASSERT_STR_CONTAINS(out.stdout_str, "1) broken.fails");
	ASSERT_STR_CONTAINS(out.stdout_str, "tests/b_broken.c:2");
	ASSERT_STR_CONTAINS(out.stdout_str, "expected  1 == 2");
	ASSERT_STR_CONTAINS(out.stdout_str, "got       1 and 2");
	// The failing line, marked, with the line before it; passing cases stay unlisted.
	ASSERT_STR_CONTAINS(out.stdout_str, "1 │ #include <nour/test.h>");
	ASSERT_STR_CONTAINS(out.stdout_str, "> ");
	ASSERT_STR_CONTAINS(out.stdout_str, "2 │ TEST(broken, fails)");
	// Piped output carries no color codes.
	ASSERT_NULL(strchr(out.stdout_str, '\033'));
}

TEST(CLITest, a_failure_prints_while_the_tests_run_and_without_a_status_line)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -- 'x y'", &out));
	// The live block comes first; the Failures section repeats the failure after it.
	const char *live = strstr(out.stdout_str, "fail    broken.fails");
	const char *section = strstr(out.stdout_str, "Failures (1)");
	ASSERT_NOT_NULL(live);
	ASSERT_NOT_NULL(section);
	ASSERT_TRUE(live < section);
	ASSERT_STR_CONTAINS(live, "tests/b_broken.c:2");
	// The place on its own line, then the pair aligned under it.
	ASSERT_STR_CONTAINS(
		live,
		"          tests/b_broken.c:2\n          expected  1 == 2\n          got       1 and 2\n"
	);
	// No live line in a pipe: no redraws, no cursor codes, and no "Running 4/4".
	ASSERT_NULL(strchr(out.stdout_str, '\033'));
	ASSERT_NULL(strchr(out.stdout_str, '\r'));
	ASSERT_NULL(strstr(out.stdout_str, "Running 4/4"));
}

TEST(CLITest, filter_args_and_named_test)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -f 'math.t*'", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  1 total");

	ASSERT_TRUE(run_cli(td.path, "test -f 'math.*' -- 'x y'", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  3 total   3 passed");

	// Without the argument, math.args fails.
	ASSERT_TRUE(run_cli(td.path, "test -f 'math.*'", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "FAILED:  3 total   2 passed   1 failed");

	ASSERT_TRUE(run_cli(td.path, "test unit -f 'math.data'", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  1 total");

	ASSERT_TRUE(run_cli(td.path, "test -f nope", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "no test matched 'nope'");
	// A green verdict beside the error would contradict it.
	ASSERT_NULL(strstr(out.stdout_str, "PASSED"));
	ASSERT_NULL(strstr(out.stdout_str, "FAILED"));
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
	ASSERT_STR_CONTAINS(out.stdout_str, "FAILED:  1 total   0 passed   1 failed");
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

	// No Test, and nothing in tests/ for the default one to find.
	ASSERT_TRUE(run_sh("rm -rf '%s/tests'", td.path));
	write_test_file(
		td.path, "project.nour",
		"Executable app = { .root = \"src/main.c\" };\nProject T = { .targets = { &app } };\n"
	);
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 2);
	ASSERT_STR_CONTAINS(out.stderr_str, "has no tests: add a file such as tests/example.c");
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
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  1 total");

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

TEST(CLITest, failed_reruns_only_what_failed_last_time)
{
	TEST_PROJECT(td);
	CliOutput out;
	// math.args fails without its argument, and broken.fails always does.
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 1);

	ASSERT_TRUE(run_cli(td.path, "test --failed", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "FAILED:  2 total   0 passed   2 failed");

	ASSERT_TRUE(run_cli(td.path, "test --failed -- 'x y'", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "FAILED:  2 total   1 passed   1 failed");

	// math.args passed, so only broken.fails is left.
	write_test_file(
		td.path, "tests/b_broken.c", "#include <nour/test.h>\nTEST(broken, fails) { }\n"
	);
	ASSERT_TRUE(run_cli(td.path, "test --failed", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  1 total");

	ASSERT_TRUE(run_cli(td.path, "test --failed", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "no failed tests");
	ASSERT_NULL(strstr(out.stdout_str, "PASSED"));
}

TEST(CLITest, failed_includes_a_crash)
{
	TEST_PROJECT(td);
	write_test_file(
		td.path, "tests/c_crash.c",
		"#include <nour/test.h>\n#include <stdlib.h>\nTEST(crash, now) { abort(); }\n"
	);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -f 'crash.*'", &out));
	ASSERT_TRUE(run_cli(td.path, "test --failed", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "FAILED:  1 total   0 passed   1 crashed");
}

TEST(CLITest, a_run_of_a_subset_keeps_the_other_failures)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out)); // math.args and broken.fails fail
	ASSERT_TRUE(run_cli(td.path, "test -f 'math.*' -- 'x y'", &out)); // math.args passes
	ASSERT_EQ(out.exit_code, 0);

	ASSERT_TRUE(run_cli(td.path, "test --failed", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "FAILED:  1 total   0 passed   1 failed");
	ASSERT_STR_CONTAINS(out.stdout_str, "broken.fails");
}

TEST(CLITest, failed_needs_a_previous_run_and_excludes_filter)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test --failed", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "no previous run");

	ASSERT_TRUE(run_cli(td.path, "test --failed -f 'math.*'", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "'--failed' and '--filter' cannot be combined");
}

TEST(CLITest, modules_of_several_tests_sit_under_each_tests_name)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Test unit = { .sources = { \"tests/*.c\" } };\n"
		"Test extra = { .sources = { \"more/*.c\" } };\n"
		"Project T = { .tests = { &unit, &extra } };\n"
	);
	write_test_file(td.path, "tests/a.c", "#include <nour/test.h>\nTEST(a, ok) { }\n");
	write_test_file(
		td.path, "tests/b.c", "#include <nour/test.h>\nTEST(b, bad) { EXPECT_EQ(1, 2); }\n"
	);
	write_test_file(
		td.path, "more/c.c", "#include <nour/test.h>\nTEST(c, bad) { EXPECT_EQ(1, 2); }\n"
	);
	write_test_file(
		td.path, "more/d.c", "#include <nour/test.h>\nTEST(d, ok) { }\nTEST(d, ok2) { }\n"
	);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 1);
	const char *modules = strstr(out.stdout_str, "Modules  2 of 4 passed everything");
	ASSERT_NOT_NULL(modules);
	const char *unit = strstr(modules, "unit  1 of 2 passed everything");
	const char *extra = strstr(modules, "extra  1 of 2 passed everything");
	ASSERT_NOT_NULL(unit);
	ASSERT_NOT_NULL(extra);
	ASSERT_TRUE(unit < extra);
	// Each file's row sits under its own Test.
	ASSERT_TRUE(strstr(modules, "tests/b.c") > unit && strstr(modules, "tests/b.c") < extra);
	ASSERT_TRUE(strstr(modules, "more/c.c") > extra);
	ASSERT_TRUE(strstr(modules, "pass  tests/a.c 1") < extra);
	ASSERT_TRUE(strstr(extra, "pass  more/d.c 2") != NULL);
}

TEST(CLITest, a_file_that_dies_at_startup_is_a_crashed_module)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "t.c",
		"#include <nour/test.h>\n#include <stdlib.h>\n"
		"__attribute__((constructor)) static void boom(void) { abort(); }\n"
		"TEST(a, never) { }\n"
	);
	write_test_file(
		td.path, "project.nour",
		"Test unit = { .sources = { \"t.c\" } };\nProject P = { .tests = { &unit } };\n"
	);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "fail  t.c");
	ASSERT_STR_CONTAINS(out.stdout_str, "crashed before any test ran");
}

TEST(CLITest, a_single_test_needs_no_group_name)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -- 'x y'", &out));
	ASSERT_NULL(strstr(out.stdout_str, "unit  1 of"));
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
	ASSERT_STR_CONTAINS(out.stdout_str, "1) crash.now");
	ASSERT_STR_CONTAINS(out.stdout_str, "CRASHED");
	ASSERT_STR_CONTAINS(out.stdout_str, "SIGABRT: the test started and never finished");
	ASSERT_STR_CONTAINS(out.stdout_str, "FAILED:  1 total   0 passed   1 crashed");
}

static usize occurrences(const char *text, const char *needle)
{
	usize n = 0;
	for (const char *p = strstr(text, needle); p; p = strstr(p + 1, needle)) {
		n++;
	}
	return n;
}

TEST(CLITest, library_of_two_tests_is_built_once_and_a_second_run_compiles_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char manifest[1024];
	snprintf(
		manifest, sizeof(manifest),
		"Library one = {\n    .sources = { \"one/*.c\" },\n};\n"
		"Test ta = {\n    .sources = { \"ta/*.c\" },\n    .deps = { &one },\n};\n"
		"Test tb = {\n    .sources = { \"tb/*.c\" },\n    .deps = { &one },\n};\n"
		"Project P = {\n    .cc = \"%s\",\n    .targets = { &one },\n    .tests = { &ta, &tb },\n};\n",
		w.cc
	);
	write_test_file(td.path, "project.nour", manifest);
	write_test_file(td.path, "one/one.c", "int one(void) { return 1; }\n");
	write_test_file(
		td.path, "ta/a.c",
		"#include <nour/test.h>\nint one(void);\nTEST(a, one) { ASSERT_EQ(one(), 1); }\n"
	);
	write_test_file(
		td.path, "tb/b.c",
		"#include <nour/test.h>\nint one(void);\nTEST(b, one) { ASSERT_EQ(one(), 1); }\n"
	);

	// The library, and each test's runner and file.
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -j4", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  2 total");
	ASSERT_EQ(occurrences(out.stdout_str, " one              "), 1);
	ASSERT_EQ(cc_calls(&w).compiles, 5);

	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "test -j4", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  2 total");
	ASSERT_EQ(occurrences(out.stdout_str, " one              "), 1);
	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 0);
	ASSERT_EQ(c.links, 0);
}

TEST(CLITest, a_failure_after_the_cases_passed_exits_1)
{
	TMPDIR_AUTO(td);
	// Like a leak checker: every case passes, then the program fails on exit.
	write_test_file(
		td.path, "t.c",
		"#include <nour/test.h>\n#include <stdlib.h>\n#include <unistd.h>\n"
		"static void die(void) { _exit(5); }\n"
		"TEST(a, passes) { atexit(die); }\n"
	);
	write_test_file(
		td.path, "project.nour",
		"Test unit = { .sources = { \"t.c\" } };\nProject P = { .tests = { &unit } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "FAILED:  1 total   1 passed   1 outside tests");
	ASSERT_STR_CONTAINS(out.stdout_str, "Failures (1)");
	ASSERT_STR_CONTAINS(out.stdout_str, "exited with code 5 after its tests");

	// No case failed, yet --failed must not call that a clean run.
	ASSERT_TRUE(run_cli(td.path, "test --failed", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "outside tests");
}

TEST(CLITest, naming_a_test_ignores_another_tests_missing_data)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "t.c", "#include <nour/test.h>\nTEST(a, b) { }\n");
	write_test_file(
		td.path, "project.nour",
		"Test unit = { .sources = { \"t.c\" } };\n"
		"Test other = { .sources = { \"t.c\" }, .data = \"missing\" };\n"
		"Project P = { .tests = { &unit, &other } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test unit", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CLITest, a_skipped_case_is_counted_on_the_passed_line)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "t.c",
		"#include <nour/test.h>\nTEST(a, ok) { }\nTEST_SKIP(a, later, \"not yet\");\n"
	);
	write_test_file(
		td.path, "project.nour",
		"Test unit = { .sources = { \"t.c\" } };\nProject P = { .tests = { &unit } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  2 total   1 passed   1 skipped");
	ASSERT_NULL(strstr(out.stdout_str, "Failures"));
}

TEST(CLITest, verbose_lists_every_case_before_the_failures)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -v -- 'x y'", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "pass    math.twice");
	ASSERT_TRUE(
		strstr(out.stdout_str, "pass    math.twice") < strstr(out.stdout_str, "Failures (1)")
	);
}

TEST(CLITest, every_case_is_named_as_it_finishes_in_words)
{
	TEST_PROJECT(td);
	write_test_file(
		td.path, "tests/c_skip.c", "#include <nour/test.h>\nTEST_SKIP(later, one, \"not yet\")\n"
	);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -- 'x y'", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "pass    math.twice");
	ASSERT_STR_CONTAINS(out.stdout_str, "pass    math.args");
	ASSERT_STR_CONTAINS(out.stdout_str, "fail    broken.fails");
	ASSERT_STR_CONTAINS(out.stdout_str, "skip    later.one");
	ASSERT_NULL(strstr(out.stdout_str, "\xe2\x9c"));
}

TEST(CLITest, modules_that_passed_everything_are_told_apart_from_the_rest)
{
	TEST_PROJECT(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -- 'x y'", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "Modules  1 of 2 passed everything");
	ASSERT_STR_CONTAINS(out.stdout_str, "fail  tests/b_broken.c");
	ASSERT_STR_CONTAINS(out.stdout_str, "0/1");
	ASSERT_STR_CONTAINS(out.stdout_str, "1 failed");
	ASSERT_STR_CONTAINS(out.stdout_str, "pass  tests/a_math.c 3");
	// Before the verdict, after the failures.
	ASSERT_TRUE(strstr(out.stdout_str, "Failures (1)") < strstr(out.stdout_str, "Modules"));
	ASSERT_TRUE(strstr(out.stdout_str, "Modules") < strstr(out.stdout_str, "FAILED:"));

	// A clean run keeps to one verdict line.
	ASSERT_TRUE(run_cli(td.path, "test -f 'math.t*'", &out));
	ASSERT_NULL(strstr(out.stdout_str, "Modules"));
}

TEST(CLITest, a_failure_shows_no_source_when_the_file_is_gone)
{
	TEST_PROJECT(td);
	// The test binary keeps the path it was built from; the source can vanish after.
	write_test_file(
		td.path, "tests/c_gone.c",
		"#include <nour/test.h>\n#include <unistd.h>\n"
		"TEST(gone, fails) { unlink(__FILE__); EXPECT_EQ(1, 2); }\n"
	);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -f 'gone.*'", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "1) gone.fails");
	ASSERT_STR_CONTAINS(out.stdout_str, "expected  1 == 2");
	ASSERT_NULL(strstr(out.stdout_str, "│"));
}

TEST(CLITest, keep_going_shows_the_errors_of_every_broken_test_file)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char manifest[512];
	snprintf(
		manifest, sizeof(manifest),
		"Test unit = { .sources = { \"t/*.c\" } };\n"
		"Project P = { .cc = \"%s\", .tests = { &unit } };\n",
		w.cc
	);
	write_test_file(td.path, "project.nour", manifest);
	write_test_file(td.path, "t/a.c", "#include <nour/test.h>\nTEST(a, x) { ASSERT_EQ(1, ( }\n");
	write_test_file(td.path, "t/b.c", "#include <nour/test.h>\nTEST(b, x) { ASSERT_EQ(1, ( }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test -j1", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 2); // the runner, then a.c, which fails; b.c never starts

	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "test -j1 -k", &out));
	ASSERT_NE(out.exit_code, 0);
	// The runner is stored from before: a.c and b.c are the two compiles, and both fail.
	ASSERT_EQ(cc_calls(&w).compiles, 2);
	ASSERT_STR_CONTAINS(out.stderr_str, "2 compiles failed");
}

// Not declared, not listed: what is in tests/ is tested, against the app's own code.
TEST(CLITest, tests_in_the_tests_folder_run_with_no_test_declared)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = { .root = \"src/main.c\", .sources = { \"src/*.c\" } };\n"
		"Project T = { .targets = { &app } };\n"
	);
	write_test_file(
		td.path, "src/main.c", "int twice(int);\nint main(void) { return twice(0); }\n"
	);
	write_test_file(td.path, "src/util.c", "int twice(int x) { return 2 * x; }\n");
	write_test_file(
		td.path, "tests/util.c",
		"#include <nour/test.h>\nint twice(int);\nTEST(util, twice) { EXPECT_EQ(twice(4), 8); }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "util.twice");
	ASSERT_STR_CONTAINS(out.stdout_str, "1 passed");
}

TEST(CLITest, a_declared_test_turns_the_tests_folder_default_off)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = { .root = \"src/main.c\" };\n"
		"Test mine = { .sources = { \"checks/*.c\" } };\n"
		"Project T = { .targets = { &app } };\n"
	);
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "checks/a.c", "#include <nour/test.h>\nTEST(mine, ok) { EXPECT_EQ(1, 1); }\n"
	);
	write_test_file(
		td.path, "tests/b.c", "#include <nour/test.h>\nTEST(other, never) { EXPECT_EQ(1, 2); }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "mine.ok");
	ASSERT_NULL(strstr(out.stdout_str, "other.never"));
}

/* An editor reads compile_commands.json: after a build, which compiles no test, it already
 * lists the test files with the folder that holds <nour/test.h>. */
TEST(CLITest, a_build_tells_editors_about_tests_without_compiling_them)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Executable app = { .root = \"src/main.c\" };\nProject T = { .cc = \"%s\", .targets = "
			"{ &app } };\n",
			w.cc
		)
	);
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "tests/a.c", "#include <nour/test.h>\nTEST(a, ok) { EXPECT_EQ(1, 1); }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	char *log = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, w.log, &log));
	ASSERT_NULL(strstr(log, "tests/a.c"));

	char *db = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, rnstr_path(&a, td.path, "compile_commands.json", NULL), &db));
	ASSERT_STR_CONTAINS(db, "tests/a.c");
	ASSERT_STR_CONTAINS(db, ".nour/config/debug/tests");
	ASSERT_TRUE(
		fs_file_exists(rnstr_path(&a, td.path, ".nour/config/debug/tests/nour/test.h", NULL))
	);
	// Only the database at the root: one in an -I folder is one clangd tries to read.
	ASSERT_TRUE(run_sh("test -z \"$(find '%s/.nour' -name compile_commands.json)\"", td.path));
}

TEST(CLITest, a_build_leaves_out_a_test_whose_library_it_did_not_install)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library greet = vcpkg(\"greet\");\n"
			"Executable app = { .root = \"src/main.c\" };\n"
			"Test unit = { .sources = { \"tests/*.c\" }, .deps = { &greet } };\n"
			"Project T = { .cc = \"%s\", .targets = { &greet, &app } };\n",
			w.cc
		)
	);
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "tests/a.c", "#include <nour/test.h>\nTEST(a, ok) { EXPECT_EQ(1, 1); }\n"
	);

	// Only `app` is built, so `greet` is not installed.
	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build -t app", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(fake_vcpkg_calls(&v), 0);
	// Without the install its flags are unknown: `nour test` records them, not a guess now.
	char *db = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, rnstr_path(&a, td.path, "compile_commands.json", NULL), &db));
	ASSERT_NULL(strstr(db, "tests/a.c"));
}

TEST(CLITest, a_new_project_has_a_passing_example_test)
{
	TMPDIR_AUTO(td);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "new demo", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 1024);
	const char *dir = rnstr_path(&a, td.path, "demo", NULL);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, dir, "tests/example.c", NULL)));
	ASSERT_TRUE(run_cli(dir, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "example.adds");
}
