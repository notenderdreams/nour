#include "test.h"
#include "support.h"
#include "arena.h"
#include "fs.h"
#include "nour.h"
#include "testrun.h"
#include "types.h"
#include "utils.h"

#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Builds and runs a one-Test project whose test files are given as
 * name/source pairs. */
static Result run_files_with_data(
	const char *dir, const char *data, const char *const *files, const TestOptions *opts,
	const TestEvents *events, Arena *a, TestSummary *out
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
	TEST_SILENT(r = testrun(&proj, dir, opts, events, a, out));
	return r;
}

static Result run_files_of(
	const char *dir, const char *const *files, const TestOptions *opts, Arena *a, TestSummary *out
) {
	return run_files_with_data(dir, NULL, files, opts, NULL, a, out);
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

TEST(TestRun, filter_takes_several_globs_separated_by_colons)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug", .filter = "good.one:bad.eq"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, MIXED, &opts, &a, &s));

	ASSERT_EQ(file_named(&s, "good")->num_cases, 1);
	ASSERT_EQ(s.passed, 1);
	ASSERT_EQ(s.failed, 1);
	ASSERT_EQ(case_named(file_named(&s, "bad"), "bad.eq")->status, CASE_FAILED);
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
	ASSERT_RESULT_OK(run_files_with_data(td.path, "fixtures", files, &opts, NULL, &a, &s));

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
	Result r = run_files_with_data(td.path, "fixtures", MIXED, &opts, NULL, &a, &s);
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

TEST(TestRun, manifest_dir_is_the_project_root)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/env.c",
		H
		"#include <stdlib.h>\n"
		"#include <string.h>\n"
		"#include <unistd.h>\n"
		"TEST(env, root) {\n"
		"  const char *d = getenv(\"NOUR_MANIFEST_DIR\");\n"
		"  ASSERT_TRUE(d != NULL);\n"
		"  char here[4096];\n"
		"  ASSERT_TRUE(chdir(d) == 0 && getcwd(here, sizeof here));\n"
		"  ASSERT_TRUE(access(\"tests/env.c\", F_OK) == 0);\n"
		"}\n",
		NULL,
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, files, &opts, &a, &s));
	ASSERT_EQ(s.passed, 1);
}

/* ─── Edge cases ─── */

TEST(TestRun, crash_keeps_output_printed_without_a_flush)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/crash.c",
		H
		"#include <stdio.h>\n"
		"TEST(crash, segv) { printf(\"last words\\n\"); volatile int *p = 0; *p = 1; }\n",
		NULL,
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, files, &opts, &a, &s));
	ASSERT_EQ(s.crashed, 1);
	ASSERT_STR_CONTAINS(s.files[0].output, "last words");
}

TEST(TestRun, abort_and_exit_inside_a_case_are_crashes)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/aborts.c",
		H "#include <stdlib.h>\nTEST(aborts, now) { abort(); }\n",
		"tests/exits.c",
		H "#include <stdlib.h>\nTEST(exits, early) { exit(3); }\nTEST(exits, after) { }\n",
		NULL,
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, files, &opts, &a, &s));

	const FileResult *aborts = file_named(&s, "aborts");
	ASSERT_EQ(aborts->status, FILE_CRASHED);
	ASSERT_TRUE(aborts->exit.signaled);
	ASSERT_EQ(aborts->exit.signal, SIGABRT);

	// Not a signal: the case that was running is still where it ended.
	const FileResult *exits = file_named(&s, "exits");
	ASSERT_EQ(exits->status, FILE_CRASHED);
	ASSERT_FALSE(exits->exit.signaled);
	ASSERT_EQ(exits->exit.code, 3);
	ASSERT_EQ(case_named(exits, "exits.early")->status, CASE_CRASHED);
	ASSERT_EQ(case_named(exits, "exits.after")->status, CASE_NOT_RUN);
	ASSERT_EQ(s.crashed, 2);
	ASSERT_EQ(s.not_run, 1);
}

TEST(TestRun, crash_before_any_case_counts_the_file)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/boom.c",
		H
		"#include <stdlib.h>\n"
		"__attribute__((constructor)) static void boom(void) { abort(); }\n"
		"TEST(boom, never) { }\n",
		NULL,
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, files, &opts, &a, &s));
	ASSERT_EQ(s.files[0].status, FILE_CRASHED);
	ASSERT_EQ(s.files[0].num_cases, 0);
	ASSERT_EQ(s.crashed, 1);
	ASSERT_EQ(s.passed, 0);
}

TEST(TestRun, failing_exit_after_passing_cases_fails_the_file)
{
	TMPDIR_AUTO(td);
	// Like a leak checker that runs at exit: only once a case has run, so
	// listing the cases still succeeds.
	const char *const files[] = {
		"tests/leaky.c",
		H
		"#include <stdlib.h>\n#include <unistd.h>\n"
		"static int ran;\n"
		"static void at_exit(void) { if (ran) _exit(5); }\n"
		"__attribute__((constructor)) static void hook(void) { atexit(at_exit); }\n"
		"TEST(leaky, ok) { ran = 1; }\n",
		NULL,
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, files, &opts, &a, &s));
	ASSERT_EQ(s.passed, 1);
	ASSERT_EQ(s.files[0].status, FILE_FAILED);
	ASSERT_EQ(s.files[0].exit.code, 5);
}

TEST(TestRun, file_without_cases_passes)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {"tests/empty.c", H, NULL};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, files, &opts, &a, &s));
	ASSERT_EQ(s.files[0].status, FILE_PASSED);
	ASSERT_EQ(s.files[0].num_cases, 0);
	ASSERT_EQ(s.passed + s.failed + s.skipped + s.crashed + s.not_run, 0);
}

TEST(TestRun, failed_setup_skips_the_body_but_not_the_teardown)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/hooks.c",
		H
		"#include <stdio.h>\n"
		"SETUP(hooks) { ASSERT_TRUE(0); }\n"
		"TEARDOWN(hooks) { printf(\"teardown\\n\"); }\n"
		"TEST(hooks, body) { printf(\"body\\n\"); }\n"
		"TEST(other, untouched) { printf(\"other\\n\"); }\n",
		NULL,
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, files, &opts, &a, &s));

	const FileResult *f = &s.files[0];
	ASSERT_EQ(case_named(f, "hooks.body")->status, CASE_FAILED);
	ASSERT_EQ(case_named(f, "other.untouched")->status, CASE_PASSED);
	ASSERT_FALSE(strstr(f->output, "body"));
	// Hooks belong to their suite: the teardown ran once, for hooks.body.
	const char *first = strstr(f->output, "teardown");
	ASSERT_NOT_NULL(first);
	ASSERT_NULL(strstr(first + 1, "teardown"));
	ASSERT_STR_CONTAINS(f->output, "other");
}

TEST(TestRun, every_check_passes_and_fails_as_documented)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/chk.c",
		H
		"TEST(chk, str_null_eq) { EXPECT_STR_EQ(NULL, NULL); }\n"
		"TEST(chk, str_null_vs_value) { const char *n = NULL; EXPECT_STR_EQ(n, \"a\"); }\n"
		"TEST(chk, str_ne) { EXPECT_STR_NE(\"a\", \"b\"); }\n"
		"TEST(chk, str_ne_fail) { EXPECT_STR_NE(\"a\", \"a\"); }\n"
		"TEST(chk, contains_null) { const char *n = NULL; EXPECT_STR_CONTAINS(n, \"a\"); }\n"
		"TEST(chk, mem) { EXPECT_MEM_EQ(\"abc\", \"abd\", 2); }\n"
		"TEST(chk, mem_fail) { EXPECT_MEM_EQ(\"abc\", \"abd\", 3); }\n"
		"TEST(chk, order) {\n"
		"    EXPECT_LT(1, 2); EXPECT_LE(2, 2); EXPECT_GT(3, 2); EXPECT_GE(3, 3); EXPECT_NE(1, 2);\n"
		"}\n"
		"TEST(chk, order_fail) { EXPECT_GT(1, 2); }\n"
		"TEST(chk, ptr) { int x = 0; EXPECT_PTR_EQ(&x, &x); EXPECT_NOT_NULL(&x); EXPECT_NULL(NULL); }\n"
		"TEST(chk, ptr_fail) { int x = 0; EXPECT_NULL(&x); }\n"
		"TEST(chk, false_fail) { EXPECT_FALSE(1); }\n"
		"TEST(chk, fail_msg) { TEST_FAIL(\"value %d\", 42); }\n"
		"TEST(chk, escaped) { TEST_FAIL(\"a\\tb\\nc\"); }\n",
		NULL,
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, files, &opts, &a, &s));
	const FileResult *f = &s.files[0];

	static const char *const PASSING[] = {
		"chk.str_null_eq", "chk.str_ne", "chk.mem", "chk.order", "chk.ptr"
	};
	for (usize i = 0; i < sizeof(PASSING) / sizeof(PASSING[0]); ++i) {
		const CaseResult *c = case_named(f, PASSING[i]);
		ASSERT_NOT_NULL(c);
		EXPECT_EQ(c->status, CASE_PASSED);
	}
	ASSERT_EQ(s.passed, 5);
	ASSERT_EQ(s.failed, 9);

	ASSERT_STR_EQ(case_named(f, "chk.fail_msg")->failures[0].message, "value 42");
	// Tabs and newlines would break the report's lines; they arrive as spaces.
	ASSERT_STR_EQ(case_named(f, "chk.escaped")->failures[0].message, "a b c");
	ASSERT_STR_CONTAINS(case_named(f, "chk.str_null_vs_value")->failures[0].message, "(null)");
}

TEST(TestRun, cases_keep_declaration_order)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/order.c", H "TEST(order, z) { }\nTEST(order, m) { }\nTEST(order, a) { }\n", NULL
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, files, &opts, &a, &s));
	ASSERT_EQ(s.files[0].num_cases, 3);
	ASSERT_STR_EQ(s.files[0].cases[0].id, "order.z");
	ASSERT_STR_EQ(s.files[0].cases[1].id, "order.m");
	ASSERT_STR_EQ(s.files[0].cases[2].id, "order.a");
}

TEST(TestRun, parallel_files_keep_their_own_results)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 16 * 1024);
	const char *files[2 * 6 + 1];
	for (i32 i = 0; i < 6; ++i) {
		files[2 * i] = rnstr_sprintf(&a, "tests/f%d.c", i);
		// Odd files fail, so a mix-up between files would show.
		files[2 * i + 1] =
			rnstr_sprintf(&a, H "TEST(f%d, only) { ASSERT_EQ(%d %% 2, 0); }\n", i, i);
	}
	files[12] = NULL;
	TestOptions opts = {.profile = "debug", .jobs = 3};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, files, &opts, &a, &s));

	ASSERT_EQ(s.num_files, 6);
	ASSERT_EQ(s.passed, 3);
	ASSERT_EQ(s.failed, 3);
	for (usize i = 0; i < s.num_files; ++i) {
		const FileResult *f = &s.files[i];
		const char *stem = path_basename(f->bin->path);
		ASSERT_EQ(f->num_cases, 1);
		ASSERT_STR_EQ(f->cases[0].id, rnstr_sprintf(&a, "%s.only", stem));
		i32 n = atoi(stem + 1);
		EXPECT_EQ(f->cases[0].status, n % 2 ? CASE_FAILED : CASE_PASSED);
	}
}

TEST(TestRun, args_that_look_like_runner_flags_reach_the_tests)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/args.c",
		H
		"TEST(args, raw) {\n"
		"    ASSERT_EQ(nour_test_argc(), 3);\n"
		"    ASSERT_STR_EQ(nour_test_argv()[0], \"--list\");\n"
		"    ASSERT_STR_EQ(nour_test_argv()[1], \"--filter\");\n"
		"    ASSERT_STR_EQ(nour_test_argv()[2], \"--\");\n"
		"}\n",
		NULL,
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {
		.profile = "debug",
		.args	 = (const char *const[]){"--list", "--filter", "--", NULL},
	};
	TestSummary s;
	ASSERT_RESULT_OK(run_files_of(td.path, files, &opts, &a, &s));
	ASSERT_EQ(s.passed, 1);
}

/* ─── Events ─── */

// The callbacks carry no context, so the recording lives in file scope.
static char	 rec[128][192];
static usize rec_n;

static void record(const char *fmt, ...) PRINTF_FMT(1, 2);
static void record(const char *fmt, ...)
{
	if (rec_n == sizeof(rec) / sizeof(rec[0])) {
		return;
	}
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(rec[rec_n++], sizeof(rec[0]), fmt, ap);
	va_end(ap);
}

static void rec_start(const char *id)
{
	record("start %s", id);
}

static void rec_done(const char *id, CaseStatus status, f64 ms)
{
	(void)ms;
	record("done %s %d", id, (int)status);
}

static void rec_failure(const char *id, const char *where, const char *message)
{
	record("failure %s %s | %s", id, where, message);
}

static void rec_file(const char *path)
{
	record("file %s", path_basename(path));
}

static void rec_total(usize n)
{
	record("total %zu", n);
}

static const TestEvents RECORDER = {
	.total		  = rec_total,
	.case_start	  = rec_start,
	.case_done	  = rec_done,
	.case_failure = rec_failure,
	.file_done	  = rec_file,
};

// Index of the first record starting with `prefix`, or -1.
static int rec_find(const char *prefix)
{
	for (usize i = 0; i < rec_n; ++i) {
		if (strncmp(rec[i], prefix, strlen(prefix)) == 0) {
			return (int)i;
		}
	}
	return -1;
}

static usize rec_count_done(CaseStatus status)
{
	char want[16];
	snprintf(want, sizeof(want), " %d", (int)status);
	usize n = 0;
	for (usize i = 0; i < rec_n; ++i) {
		usize len = strlen(rec[i]);
		n += strncmp(rec[i], "done ", 5) == 0 && len >= strlen(want) &&
			 strcmp(rec[i] + len - strlen(want), want) == 0;
	}
	return n;
}

TEST(TestRun, events_come_in_order_and_match_the_summary)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug", .jobs = 1};
	TestSummary s;
	rec_n = 0;
	ASSERT_RESULT_OK(run_files_with_data(td.path, NULL, MIXED, &opts, &RECORDER, &a, &s));

	int start = rec_find("start bad.eq");
	int fail = rec_find("failure bad.eq");
	int done = rec_find("done bad.eq");
	int file = rec_find("file bad");
	ASSERT_TRUE(start >= 0);
	ASSERT_TRUE(start < fail);
	ASSERT_TRUE(fail < done);
	ASSERT_TRUE(done < file); // the failure is delivered before the file closes
	ASSERT_STR_CONTAINS(rec[fail], "bad.c:2 | expected 1 == 2");

	// The case that never finished is reported done as crashed; the ones after are silent.
	ASSERT_TRUE(rec_find("start crash.segv") >= 0);
	ASSERT_TRUE(rec_find("done crash.segv") >= 0);
	ASSERT_EQ(rec_find("start crash.after"), -1);
	ASSERT_TRUE(rec_find("done crash.segv") < rec_find("file crash"));

	ASSERT_EQ(rec_count_done(CASE_PASSED), s.passed);
	ASSERT_EQ(rec_count_done(CASE_FAILED), s.failed);
	ASSERT_EQ(rec_count_done(CASE_SKIPPED), s.skipped);
	ASSERT_EQ(rec_count_done(CASE_CRASHED), s.crashed);
	ASSERT_TRUE(rec_find("file good") >= 0);
}

TEST(TestRun, the_total_comes_first_and_counts_every_case_that_will_run)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug", .jobs = 1};
	TestSummary s;
	rec_n = 0;
	ASSERT_RESULT_OK(run_files_with_data(td.path, NULL, MIXED, &opts, &RECORDER, &a, &s));
	ASSERT_EQ(rec_find("total "), 0);
	usize want = s.passed + s.failed + s.skipped + s.crashed + s.not_run;
	char line[32];
	snprintf(line, sizeof(line), "total %zu", want);
	ASSERT_STR_EQ(rec[0], line);
}

static usize ticks;

static void count_tick(void)
{
	ticks++;
}

TEST(TestRun, a_slow_case_still_ticks_while_it_runs)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/slow.c",
		H
		"#include <unistd.h>\n"
		"TEST(slow, nap) { usleep(400000); }\n",
		NULL,
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	static const TestEvents ticker = {.tick = count_tick};
	ticks = 0;
	ASSERT_RESULT_OK(run_files_with_data(td.path, NULL, files, &opts, &ticker, &a, &s));
	ASSERT_TRUE(ticks >= 3);
}

TEST(TestRun, a_failing_exit_outside_the_cases_still_ends_the_file)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/leak.c",
		H
		"#include <stdlib.h>\n#include <unistd.h>\n"
		"static int ran;\n"
		"static void at_exit(void) { if (ran) _exit(5); }\n"
		"__attribute__((constructor)) static void hook(void) { atexit(at_exit); }\n"
		"TEST(leak, fine) { ran = 1; }\n",
		NULL,
	};
	arena_scratch(a, 16 * 1024);
	TestOptions opts = {.profile = "debug"};
	TestSummary s;
	rec_n = 0;
	ASSERT_RESULT_OK(run_files_with_data(td.path, NULL, files, &opts, &RECORDER, &a, &s));
	ASSERT_EQ(s.files[0].status, FILE_FAILED);
	ASSERT_EQ(rec_count_done(CASE_PASSED), 1);
	ASSERT_TRUE(rec_find("file leak") > rec_find("done leak.fine"));
}

TEST(TestRun, a_report_left_by_an_earlier_run_is_not_read_as_this_one)
{
	TMPDIR_AUTO(td);
	const char *const files[] = {
		"tests/fresh.c",
		H "TEST(fresh, one) { }\nTEST(fresh, two) { }\n",
		NULL,
	};
	arena_scratch(a, 64 * 1024);
	TestOptions opts = {.profile = "debug", .jobs = 1};
	TestSummary s;
	static const TestEvents ticker = {.tick = count_tick};
	ASSERT_RESULT_OK(run_files_with_data(td.path, NULL, files, &opts, &ticker, &a, &s));
	ASSERT_EQ(s.passed, 2);

	// The poller looks at a binary right after it is forked, before the binary has
	// emptied its report. Longer than a fresh report, the old text would put the
	// read offset past all of it.
	char *report = rnstr_path(&a, td.path, ".nour/test-runs/debug/unit.fresh.report", NULL);
	char *old = arena_alloc(&a, 8192);
	memset(old, 'x', 8191);
	for (usize i = 79; i < 8191; i += 80) {
		old[i] = '\n';
	}
	old[8191] = '\0';
	for (int round = 0; round < 10; ++round) {
		ASSERT_RESULT_OK(fs_write_file(report, old));
		ASSERT_RESULT_OK(run_files_with_data(td.path, NULL, files, &opts, &ticker, &a, &s));
		ASSERT_EQ(s.passed, 2);
		ASSERT_EQ(s.not_run, 0);
	}
}
