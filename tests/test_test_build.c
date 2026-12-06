#include "test.h"
#include "support.h"
#include "arena.h"
#include "builder.h"
#include "cache.h"
#include "fs.h"
#include "nour.h"
#include "types.h"

#include <string.h>
#include <unistd.h>

/* An app whose main would clash with a test's, a library it uses, and two test
 * files that call into both. Each binary exits non-zero if a check fails. */
#define APP_WITH_TESTS(dir)                                                                         \
	write_test_file((dir), "lib/vec.c", "int vec_len(void) { return 3; }\n");                       \
	write_test_file((dir), "lib/vec.h", "int vec_len(void);\n");                                    \
	write_test_file((dir), "src/main.c", "int calc(void); int main(void) { return calc(); }\n");    \
	write_test_file(                                                                                \
		(dir), "src/calc.c", "#include \"vec.h\"\nint calc(void) { return vec_len(); }\n"           \
	);                                                                                              \
	write_test_file(                                                                                \
		(dir), "tests/test_calc.c",                                                                 \
		"#include <nour/test.h>\nint calc(void);\nTEST(calc, three) { ASSERT_EQ(calc(), 3); }\n"    \
	);                                                                                              \
	write_test_file(                                                                                \
		(dir), "tests/test_vec.c",                                                                  \
		"#include <nour/test.h>\n#include \"vec.h\"\nTEST(vec, len) { ASSERT_EQ(vec_len(), 3); }\n" \
	);                                                                                              \
	Library vec = {                                                                                 \
		.kind			 = T_LIBRARY,                                                               \
		.name			 = "vec",                                                                   \
		.type			 = STATIC,                                                                  \
		.sources		 = (const char *[]){"lib/*.c", NULL},                                       \
		.public_includes = (const char *[]){"lib", NULL},                                           \
	};                                                                                              \
	Executable app = {                                                                              \
		.kind	 = T_EXECUTABLE,                                                                    \
		.name	 = "app",                                                                           \
		.root	 = "src/main.c",                                                                    \
		.sources = (const char *[]){"src/*.c", NULL},                                               \
		.deps	 = (void *[]){&vec, NULL},                                                          \
	};                                                                                              \
	Test unit = {                                                                                   \
		.kind	 = T_TEST,                                                                          \
		.name	 = "unit",                                                                          \
		.sources = (const char *[]){"tests/test_*.c", NULL},                                        \
		.deps	 = (void *[]){&app, NULL},                                                          \
	}

static Result build_unit(const Project *proj, const char *dir, TestBinaries *bins, Arena *a)
{
	Result r;
	TEST_SILENT(r = build_tests(proj, dir, NULL, "debug", a, bins));
	return r;
}

TEST(TestBuild, one_binary_per_test_file_without_the_app_root)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	APP_WITH_TESTS(td.path);
	Project proj = {
		.name	 = "P",
		.cc		 = w.cc,
		.targets = (void *[]){&vec, &app, NULL},
		.tests	 = (void *[]){&unit, NULL},
	};

	arena_scratch(a, 4096);
	TestBinaries bins = {0};
	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));

	ASSERT_EQ(bins.count, 2);
	ASSERT_TRUE(bins.items[0].test == &unit);
	ASSERT_STR_CONTAINS(bins.items[0].path, "build/debug/tests/unit/test_calc");
	ASSERT_STR_CONTAINS(bins.items[1].path, "build/debug/tests/unit/test_vec");
	ASSERT_EQ(run_built(td.path, "build/debug/tests/unit/test_calc"), 0);
	ASSERT_EQ(run_built(td.path, "build/debug/tests/unit/test_vec"), 0);

	// vec.c for the archive; calc.c and the runner once for both binaries, and each
	// test file.
	// The app's main.c is never compiled and the app itself is never linked.
	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 5);
	ASSERT_EQ(c.links, 2);
	ASSERT_FALSE(access(rnstr_path(&a, td.path, "build/debug/app", NULL), F_OK) == 0);
}

TEST(TestBuild, unchanged_tests_rebuild_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	APP_WITH_TESTS(td.path);
	Project proj = {
		.name	 = "P",
		.cc		 = w.cc,
		.targets = (void *[]){&vec, &app, NULL},
		.tests	 = (void *[]){&unit, NULL},
	};

	arena_scratch(a, 4096);
	TestBinaries bins = {0};
	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));
	CcCalls first = cc_calls(&w);

	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));
	CcCalls second = cc_calls(&w);
	ASSERT_EQ(second.compiles, first.compiles);
	ASSERT_EQ(second.links, first.links);

	// Touching one test file recompiles and relinks only that binary.
	write_test_file(
		td.path, "tests/test_vec.c",
		"#include <nour/test.h>\n#include \"vec.h\"\nTEST(vec, len) { EXPECT_EQ(vec_len(), 3); }\n"
	);
	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));
	CcCalls third = cc_calls(&w);
	ASSERT_EQ(third.compiles, first.compiles + 1);
	ASSERT_EQ(third.links, first.links + 1);
}

TEST(TestBuild, tests_are_not_part_of_a_normal_build)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	APP_WITH_TESTS(td.path);
	Project proj = {
		.name	 = "P",
		.cc		 = w.cc,
		.targets = (void *[]){&vec, &app, NULL},
		.tests	 = (void *[]){&unit, NULL},
	};

	Result r;
	TEST_SILENT(r = build_project(&proj, td.path));
	ASSERT_RESULT_OK(r);
	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 3); // vec.c, main.c, calc.c
	ASSERT_EQ(c.links, 1);
}

TEST(TestBuild, named_test_and_errors)
{
	TMPDIR_AUTO(td);
	APP_WITH_TESTS(td.path);
	Project proj = {
		.name	 = "P",
		.targets = (void *[]){&vec, &app, NULL},
		.tests	 = (void *[]){&unit, NULL},
	};
	arena_scratch(a, 4096);
	TestBinaries bins = {0};

	Result r = build_tests(&proj, td.path, "nope", "debug", &a, &bins);
	ASSERT_FALSE(r.ok);
	ASSERT_STR_CONTAINS(r.error, "'nope' not found");
	result_free(&r);

	Project bare = {.name = "Bare", .targets = (void *[]){&vec, NULL}};
	r = build_tests(&bare, td.path, NULL, "debug", &a, &bins);
	ASSERT_FALSE(r.ok);
	ASSERT_STR_CONTAINS(r.error, "declares no tests");
	result_free(&r);

	// Two files that would link to the same binary name.
	write_test_file(td.path, "more/test_calc.c", "#include <nour/test.h>\n");
	unit.sources = (const char *[]){"tests/test_*.c", "more/*.c", NULL};
	TEST_SILENT(r = build_tests(&proj, td.path, "unit", "debug", &a, &bins));
	ASSERT_FALSE(r.ok);
	ASSERT_STR_CONTAINS(r.error, "two test files are named 'test_calc'");
	result_free(&r);
}

/* ─── The shipped runner, driven through a built binary ─── */

static const char *const CASES_SRC =
	"#include <nour/test.h>\n"
	"#include <stdio.h>\n"
	"SETUP(cases) { printf(\"setup\\n\"); }\n"
	"TEARDOWN(cases) { printf(\"teardown\\n\"); }\n"
	"TEST(cases, ok) { ASSERT_STR_EQ(\"a\", \"a\"); }\n"
	"TEST(cases, expect) {\n"
	"    EXPECT_EQ(1, 2);\n"
	"    EXPECT_STR_CONTAINS(\"abc\", \"x\");\n"
	"    printf(\"after expect\\n\");\n"
	"}\n"
	"TEST(cases, assert) {\n"
	"    ASSERT_TRUE(0);\n"
	"    printf(\"after assert\\n\");\n"
	"}\n"
	"TEST_SKIP(cases, later, \"not yet\")\n"
	"TEST(cases, args) { ASSERT_EQ(nour_test_argc(), 0); }\n";

static void build_cases(const char *dir)
{
	write_test_file(dir, "tests/test_cases.c", CASES_SRC);
	Test unit = {
		.kind	 = T_TEST,
		.name	 = "unit",
		.sources = (const char *[]){"tests/test_*.c", NULL},
	};
	Project proj = {.name = "P", .tests = (void *[]){&unit, NULL}};
	arena_scratch(a, 4096);
	TestBinaries bins = {0};
	ASSERT_RESULT_OK(build_unit(&proj, dir, &bins, &a));
}

static char *read_back(Arena *a, const char *dir, const char *name)
{
	char *text = NULL;
	Result r = fs_read_file(a, rnstr_path(a, dir, name, NULL), &text);
	result_free(&r);
	return text;
}

TEST(Runner, reports_each_case_to_nour)
{
	TMPDIR_AUTO(td);
	build_cases(td.path);

	ASSERT_TRUE(run_sh(
		"cd '%s' && NOUR_TEST_REPORT=3 build/debug/tests/unit/test_cases 3>report >out; true",
		td.path
	));
	arena_scratch(a, 4096);
	const char *report = read_back(&a, td.path, "report");
	ASSERT_NOT_NULL(report);

	ASSERT_STR_CONTAINS(report, "start\tcases.ok\npass\tcases.ok\t");
	// EXPECT_* records each failure and lets the case finish.
	ASSERT_STR_CONTAINS(report, "failure\tcases.expect\t");
	ASSERT_STR_CONTAINS(report, "expected 1 == 2, got 1 and 2");
	ASSERT_STR_CONTAINS(report, "expected \"abc\" to contain \"x\"");
	ASSERT_STR_CONTAINS(report, "fail\tcases.expect\t");
	ASSERT_STR_CONTAINS(report, "fail\tcases.assert\t");
	ASSERT_STR_CONTAINS(report, "skip\tcases.later\tnot yet\n");
	ASSERT_STR_CONTAINS(report, "pass\tcases.args\t");

	// ASSERT_* ends the case, but its teardown still runs.
	const char *out = read_back(&a, td.path, "out");
	ASSERT_STR_CONTAINS(out, "after expect");
	ASSERT_FALSE(strstr(out, "after assert"));
	ASSERT_STR_CONTAINS(out, "setup\nteardown\nsetup\nafter expect\nteardown\nsetup\nteardown\n");
}

TEST(Runner, runs_alone_and_filters)
{
	TMPDIR_AUTO(td);
	build_cases(td.path);

	// Run by hand: readable output, and a failing exit code.
	ASSERT_FALSE(run_sh("cd '%s' && build/debug/tests/unit/test_cases >out", td.path));
	arena_scratch(a, 4096);
	const char *out = read_back(&a, td.path, "out");
	ASSERT_STR_CONTAINS(out, "FAIL cases.assert");
	ASSERT_STR_CONTAINS(out, "2 passed, 2 failed, 1 skipped");

	ASSERT_TRUE(run_sh(
		"cd '%s' && build/debug/tests/unit/test_cases --list --filter 'cases.a*' >list", td.path
	));
	ASSERT_STR_EQ(read_back(&a, td.path, "list"), "cases.assert\ncases.args\n");

	// A filter that skips the failures passes; arguments after `--` reach the tests.
	ASSERT_TRUE(
		run_sh("cd '%s' && build/debug/tests/unit/test_cases --filter cases.ok >out", td.path)
	);
	ASSERT_TRUE(
		run_sh("cd '%s' && build/debug/tests/unit/test_cases --filter cases.args >out", td.path)
	);
	ASSERT_FALSE(run_sh(
		"cd '%s' && build/debug/tests/unit/test_cases --filter cases.args -- x >out", td.path
	));
}

/* ─── Build edge cases ─── */

#define PROJECT_WITH(...)                         \
	Project proj = {                              \
		.name	 = "P",                           \
		.cc		 = w.cc,                          \
		.targets = (void *[]){&vec, &app, NULL},  \
		.tests	 = (void *[]){__VA_ARGS__, NULL}, \
	}

TEST(TestBuild, shared_library_dependency_runs_from_the_tests_dir)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "lib/val.c", "int val(void) { return 7; }\n");
	write_test_file(
		td.path, "tests/test_val.c",
		"#include <nour/test.h>\nint val(void);\nTEST(val, seven) { ASSERT_EQ(val(), 7); }\n"
	);
	Library val = {
		.kind	 = T_LIBRARY,
		.name	 = "val",
		.type	 = SHARED,
		.sources = (const char *[]){"lib/*.c", NULL},
	};
	Test unit = {
		.kind	 = T_TEST,
		.name	 = "unit",
		.sources = (const char *[]){"tests/test_*.c", NULL},
		.deps	 = (void *[]){&val, NULL},
	};
	Project proj = {
		.name = "P", .targets = (void *[]){&val, NULL}, .tests = (void *[]){&unit, NULL}
	};

	arena_scratch(a, 4096);
	TestBinaries bins = {0};
	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));
	// One directory deeper than the library: found through the rpath.
	ASSERT_TRUE(run_sh("cd '%s' && build/debug/tests/unit/test_val >/dev/null", td.path));
}

TEST(TestBuild, helper_modules_and_default_root)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	// No .root: src/main.c is the conventional one, and is left out of the tests.
	write_test_file(
		td.path, "src/main.c", "#include \"calc.h\"\nint main(void) { return calc(); }\n"
	);
	write_test_file(td.path, "src/calc.h", "int calc(void);\n");
	write_test_file(td.path, "src/calc.c", "#include \"calc.h\"\nint calc(void) { return 0; }\n");
	write_test_file(td.path, "helpers/help.h", "int helper(void);\n");
	write_test_file(td.path, "helpers/help.c", "int helper(void) { return 1; }\n");
	for (i32 i = 0; i < 2; ++i) {
		char name[32];
		snprintf(name, sizeof(name), "tests/test_%d.c", i);
		// calc.h comes from the app's private includes, help.h from the module's.
		write_test_file(
			td.path, name,
			"#include <nour/test.h>\n#include \"calc.h\"\n#include \"help.h\"\n"
			"TEST(mix, both) { ASSERT_EQ(calc() + helper(), 1); }\n"
		);
	}
	Module helpers = {
		.name	  = "helpers",
		.sources  = (const char *[]){"helpers/*.c", NULL},
		.includes = (const char *[]){"helpers", NULL},
	};
	Executable app = {
		.kind	  = T_EXECUTABLE,
		.name	  = "app",
		.sources  = (const char *[]){"src/*.c", NULL},
		.includes = (const char *[]){"src", NULL},
	};
	Test unit = {
		.kind	 = T_TEST,
		.name	 = "unit",
		.sources = (const char *[]){"tests/test_*.c", NULL},
		.mods	 = (Module *[]){&helpers, NULL},
		.deps	 = (void *[]){&app, NULL},
	};
	Project proj = {
		.name	 = "P",
		.cc		 = w.cc,
		.targets = (void *[]){&app, NULL},
		.tests	 = (void *[]){&unit, NULL},
	};

	arena_scratch(a, 4096);
	TestBinaries bins = {0};
	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));
	ASSERT_EQ(run_built(td.path, "build/debug/tests/unit/test_0"), 0);
	ASSERT_EQ(run_built(td.path, "build/debug/tests/unit/test_1"), 0);

	// help.c, calc.c and the runner once, plus each test file; main.c never.
	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 5);
	ASSERT_EQ(c.links, 2);
}

TEST(TestBuild, header_edit_and_new_file_rebuild_only_what_they_touch)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	APP_WITH_TESTS(td.path);
	PROJECT_WITH(&unit);
	arena_scratch(a, 4096);
	TestBinaries bins = {0};
	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));
	CcCalls first = cc_calls(&w);

	// vec.h is included by calc.c (shared by both binaries) and test_vec.c.
	write_test_file(td.path, "lib/vec.h", "// edited\nint vec_len(void);\n");
	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));
	CcCalls second = cc_calls(&w);
	ASSERT_EQ(second.compiles, first.compiles + 2);
	ASSERT_EQ(second.links, first.links + 2);

	write_test_file(
		td.path, "tests/test_new.c", "#include <nour/test.h>\nTEST(new, one) { ASSERT_TRUE(1); }\n"
	);
	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));
	CcCalls third = cc_calls(&w);
	ASSERT_EQ(bins.count, 3);
	ASSERT_EQ(third.compiles, second.compiles + 1);
	ASSERT_EQ(third.links, second.links + 1);
}

TEST(TestBuild, release_profile_builds_apart)
{
	TMPDIR_AUTO(td);
	APP_WITH_TESTS(td.path);
	Project proj = {
		.name	 = "P",
		.targets = (void *[]){&vec, &app, NULL},
		.tests	 = (void *[]){&unit, NULL},
	};
	arena_scratch(a, 4096);
	TestBinaries bins = {0};
	Result r;
	TEST_SILENT(r = build_tests(&proj, td.path, NULL, "release", &a, &bins));
	ASSERT_RESULT_OK(r);
	ASSERT_STR_CONTAINS(bins.items[0].path, "build/release/tests/unit/test_calc");
	ASSERT_EQ(run_built(td.path, "build/release/tests/unit/test_calc"), 0);
	ASSERT_FALSE(access(rnstr_path(&a, td.path, "build/debug", NULL), F_OK) == 0);
}

TEST(TestBuild, gc_keeps_what_the_last_test_build_used)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	APP_WITH_TESTS(td.path);
	PROJECT_WITH(&unit);
	arena_scratch(a, 4096);
	TestBinaries bins = {0};
	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));
	write_test_file(
		td.path, "tests/test_vec.c",
		"#include <nour/test.h>\n#include \"vec.h\"\nTEST(vec, len) { EXPECT_GT(vec_len(), 0); }\n"
	);
	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));
	CcCalls before = cc_calls(&w);

	// The old test_vec object and link are gone; everything current is kept.
	usize removed = 0;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_GT(removed, 0);
	ASSERT_RESULT_OK(build_unit(&proj, td.path, &bins, &a));
	CcCalls after = cc_calls(&w);
	ASSERT_EQ(after.compiles, before.compiles);
	ASSERT_EQ(after.links, before.links);
	ASSERT_EQ(run_built(td.path, "build/debug/tests/unit/test_vec"), 0);
}

TEST(TestBuild, only_the_named_test_is_built)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	APP_WITH_TESTS(td.path);
	Test calc_only = {
		.kind	 = T_TEST,
		.name	 = "calc_only",
		.sources = (const char *[]){"tests/test_calc.c", NULL},
		.deps	 = (void *[]){&app, NULL},
	};
	PROJECT_WITH(&unit, &calc_only);
	arena_scratch(a, 4096);
	TestBinaries bins = {0};
	Result r;
	TEST_SILENT(r = build_tests(&proj, td.path, "calc_only", "debug", &a, &bins));
	ASSERT_RESULT_OK(r);
	ASSERT_EQ(bins.count, 1);
	ASSERT_TRUE(bins.items[0].test == &calc_only);
	ASSERT_EQ(cc_calls(&w).links, 1);
	ASSERT_FALSE(access(rnstr_path(&a, td.path, "build/debug/tests/unit", NULL), F_OK) == 0);
}

TEST(TestBuild, missing_or_unmatched_sources_are_errors)
{
	TMPDIR_AUTO(td);
	Test	none = {.kind = T_TEST, .name = "none"};
	Project proj = {.name = "P", .tests = (void *[]){&none, NULL}};
	arena_scratch(a, 4096);
	TestBinaries bins = {0};

	Result r;
	TEST_SILENT(r = build_tests(&proj, td.path, NULL, "debug", &a, &bins));
	ASSERT_FALSE(r.ok);
	ASSERT_STR_CONTAINS(r.error, "'none' has no sources specified");
	result_free(&r);

	none.sources = (const char *[]){"tests/*.c", NULL};
	TEST_SILENT(r = build_tests(&proj, td.path, NULL, "debug", &a, &bins));
	ASSERT_FALSE(r.ok);
	ASSERT_STR_CONTAINS(r.error, "no files found matching 'tests/*.c'");
	result_free(&r);
}
