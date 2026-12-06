#include "test.h"
#include "support.h"
#include "arena.h"
#include "nour.h"
#include "testrun.h"
#include "types.h"
#include "utils.h"

#include <signal.h>
#include <string.h>

/* Builds and runs a one-Test project whose test files are given as
 * name/source pairs. */
static Result run_files_with_data(
	const char *dir, const char *data, const char *const *files, const TestOptions *opts, Arena *a,
	TestSummary *out
) {
	for (usize i = 0; files[i]; i += 2) {
		write_test_file(dir, files[i], files[i + 1]);
	}
	static Test unit;
	unit = (Test){
		.kind	 = T_TEST,
		.name	 = "unit",
		.sources = (const char *[]){"tests/*.c", NULL},
		.data	 = data,
	};
	static Project proj;
	proj = (Project){.name = "P", .tests = (void *[]){&unit, NULL}};

	Result r;
	TEST_SILENT(r = testrun(&proj, dir, opts, a, out));
	return r;
}

static Result run_files_of(
	const char *dir, const char *const *files, const TestOptions *opts, Arena *a, TestSummary *out
) {
	return run_files_with_data(dir, NULL, files, opts, a, out);
}

static const FileResult *file_named(const TestSummary *s, const char *stem)
{
	for (usize i = 0; i < s->num_files; ++i) {
		if (strcmp(path_basename(s->files[i].bin->path), stem) == 0) {
			return &s->files[i];
		}
	}
	return NULL;
}

static const CaseResult *case_named(const FileResult *f, const char *id)
{
	for (usize i = 0; f && i < f->num_cases; ++i) {
		if (strcmp(f->cases[i].id, id) == 0) {
			return &f->cases[i];
		}
	}
	return NULL;
}

#define H "#include <nour/test.h>\n"

static const char *const MIXED[] = {
	"tests/good.c",
	H "TEST(good, one) { ASSERT_TRUE(1); }\nTEST(good, two) { EXPECT_EQ(2, 2); }\n",
	"tests/bad.c",
	H
	"TEST(bad, eq) { EXPECT_EQ(1, 2); EXPECT_STR_EQ(\"a\", \"b\"); }\n"
	"TEST_SKIP(bad, later, \"not yet\")\n",
	"tests/crash.c",
	H
	"TEST(crash, before) { }\n"
	"TEST(crash, segv) { volatile int *p = 0; *p = 1; }\n"
	"TEST(crash, after) { }\n",
	NULL,
};

TEST(TestRun, results_for_passing_failing_and_crashing_files)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, MIXED, &opts, &a, &s));

	ASSERT_EQ(s.num_files, 3);
	ASSERT_EQ(s.passed, 3); // good.one, good.two, crash.before
	ASSERT_EQ(s.failed, 1);
	ASSERT_EQ(s.skipped, 1);
	ASSERT_EQ(s.crashed, 1);
	ASSERT_EQ(s.not_run, 1);

	const FileResult *good = file_named(&s, "good");
	ASSERT_EQ(good->status, FILE_PASSED);
	ASSERT_EQ(good->num_cases, 2);

	const FileResult *bad = file_named(&s, "bad");
	ASSERT_EQ(bad->status, FILE_FAILED);
	const CaseResult *eq = case_named(bad, "bad.eq");
	ASSERT_EQ(eq->status, CASE_FAILED);
	ASSERT_EQ(eq->num_failures, 2); // EXPECT_* goes on after the first
	ASSERT_STR_CONTAINS(eq->failures[0].where, "bad.c:2");
	ASSERT_STR_CONTAINS(eq->failures[0].message, "expected 1 == 2");
	ASSERT_STR_EQ(case_named(bad, "bad.later")->skip_reason, "not yet");

	const FileResult *crash = file_named(&s, "crash");
	ASSERT_EQ(crash->status, FILE_CRASHED);
	ASSERT_TRUE(crash->exit.signaled);
	ASSERT_EQ(crash->exit.signal, SIGSEGV);
	ASSERT_EQ(case_named(crash, "crash.before")->status, CASE_PASSED);
	ASSERT_EQ(case_named(crash, "crash.segv")->status, CASE_CRASHED);
	ASSERT_EQ(case_named(crash, "crash.after")->status, CASE_NOT_RUN);
}

TEST(TestRun, filter_skips_files_without_a_match)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug", .filter = "good.t*"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, MIXED, &opts, &a, &s));

	ASSERT_EQ(s.passed, 1);
	ASSERT_EQ(s.failed + s.crashed + s.not_run + s.skipped, 0);
	ASSERT_EQ(file_named(&s, "good")->num_cases, 1);
	ASSERT_EQ(file_named(&s, "bad")->status, FILE_FILTERED_OUT);
	ASSERT_EQ(file_named(&s, "crash")->status, FILE_FILTERED_OUT);
}

TEST(TestRun, fail_fast_stops_launching_files)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 16 * 1024);
	// One at a time and in name order: bad fails before crash and good start.
	TestOptions opts = {.profile = "debug", .jobs = 1, .fail_fast = true};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, MIXED, &opts, &a, &s));

	ASSERT_EQ(file_named(&s, "bad")->status, FILE_FAILED);
	ASSERT_EQ(file_named(&s, "crash")->status, FILE_NOT_RUN);
	ASSERT_EQ(file_named(&s, "good")->status, FILE_NOT_RUN);
	ASSERT_EQ(s.passed, 0);
	ASSERT_EQ(s.not_run, 5);
}

TEST(TestRun, data_dir_args_and_output)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "fixtures/input.txt", "hello\n");
	const char *const files[] = {
		"tests/env.c",
		H
		"#include <stdio.h>\n#include <stdlib.h>\n"
		"TEST(env, data) {\n"
		"    char *text = test_read_file(\"input.txt\");\n"
		"    ASSERT_STR_EQ(text, \"hello\\n\");\n"
		"    free(text);\n"
		"    FILE *f = fopen(\"input.txt\", \"r\");\n" // the working directory is .data
		"    ASSERT_NOT_NULL(f);\n"
		"    fclose(f);\n"
		"}\n"
		"TEST(env, args) {\n"
		"    printf(\"argc=%d\\n\", nour_test_argc());\n"
		"    ASSERT_EQ(nour_test_argc(), 2);\n"
		"    ASSERT_STR_EQ(nour_test_argv()[1], \"two words\");\n"
		"}\n",
		NULL,
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {
		.profile = "debug",
		.args	 = (const char *const[]){"--verbose", "two words", NULL},
	};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_with_data(td.path, "fixtures", files, &opts, &a, &s));

	ASSERT_EQ(s.passed, 2);
	ASSERT_EQ(s.failed, 0);
	ASSERT_STR_CONTAINS(s.files[0].output, "argc=2");
}

TEST(TestRun, build_failure_is_an_error)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {"tests/broken.c", H "TEST(x, y) { nope(); }\n", NULL};
	arena_scratch(a, 4096);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	Result r = run_files_of(td.path, files, &opts, &a, &s);
	ASSERT_FALSE(r.ok);
	result_free(&r);
}

TEST(TestRun, missing_data_dir_is_an_error)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	Result r = run_files_with_data(td.path, "fixtures", MIXED, &opts, &a, &s);
	ASSERT_FALSE(r.ok);
	ASSERT_STR_CONTAINS(r.error, "data directory 'fixtures' not found");
	result_free(&r);
}

TEST(TestRun, data_is_cleared_without_a_data_dir)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/env.c",
		H
		"#include <stdlib.h>\n"
		"TEST(env, unset) { const char *d = getenv(\"NOUR_TEST_DATA\"); ASSERT_TRUE(!d || !d[0]); }\n",
		NULL,
	};
	// As if this were a test inside another project's `nour test`.
	const char *saved = getenv("NOUR_TEST_DATA");
	char *restore = saved ? strdup(saved) : NULL;
	setenv("NOUR_TEST_DATA", "/from/an/outer/run", 1);
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	Result r = run_files_of(td.path, files, &opts, &a, &s);
	 restore ? setenv("NOUR_TEST_DATA", restore, 1) : unsetenv("NOUR_TEST_DATA");
	free(restore);
	ASSERT_RESULT_OK(r);
	ASSERT_EQ(s.passed, 1);
}
