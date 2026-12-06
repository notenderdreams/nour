#include "test.h"
#include "support.h"
#include "builder.h"
#include "nour.h"
#include "types.h"

#include <string.h>
#include <unistd.h>

/* An app whose main would clash with a test's, a library it uses, and two test
 * files that call into both. Each test exits with the code of its checks. */
#define APP_WITH_TESTS(dir)                                                                      \
	write_test_file((dir), "lib/vec.c", "int vec_len(void) { return 3; }\n");                    \
	write_test_file((dir), "lib/vec.h", "int vec_len(void);\n");                                 \
	write_test_file((dir), "src/main.c", "int calc(void); int main(void) { return calc(); }\n"); \
	write_test_file(                                                                             \
		(dir), "src/calc.c", "#include \"vec.h\"\nint calc(void) { return vec_len(); }\n"        \
	);                                                                                           \
	write_test_file(                                                                             \
		(dir), "tests/test_calc.c", "int calc(void); int main(void) { return calc() != 3; }\n"   \
	);                                                                                           \
	write_test_file(                                                                             \
		(dir), "tests/test_vec.c",                                                               \
		"#include \"vec.h\"\nint main(void) { return vec_len() != 3; }\n"                        \
	);                                                                                           \
	Library vec = {                                                                              \
		.kind			 = T_LIBRARY,                                                            \
		.name			 = "vec",                                                                \
		.type			 = STATIC,                                                               \
		.sources		 = (const char *[]){"lib/*.c", NULL},                                    \
		.public_includes = (const char *[]){"lib", NULL},                                        \
	};                                                                                           \
	Executable app = {                                                                           \
		.kind	 = T_EXECUTABLE,                                                                 \
		.name	 = "app",                                                                        \
		.root	 = "src/main.c",                                                                 \
		.sources = (const char *[]){"src/*.c", NULL},                                            \
		.deps	 = (void *[]){&vec, NULL},                                                       \
	};                                                                                           \
	Test unit = {                                                                                \
		.kind	 = T_TEST,                                                                       \
		.name	 = "unit",                                                                       \
		.sources = (const char *[]){"tests/test_*.c", NULL},                                     \
		.deps	 = (void *[]){&app, NULL},                                                       \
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

	// vec.c for the archive; calc.c once for both binaries, and each test file.
	// The app's main.c is never compiled and the app itself is never linked.
	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 4);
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
		"#include \"vec.h\"\nint main(void) { return vec_len() - 3; }\n"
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
	write_test_file(td.path, "more/test_calc.c", "int main(void) { return 0; }\n");
	unit.sources = (const char *[]){"tests/test_*.c", "more/*.c", NULL};
	TEST_SILENT(r = build_tests(&proj, td.path, "unit", "debug", &a, &bins));
	ASSERT_FALSE(r.ok);
	ASSERT_STR_CONTAINS(r.error, "two test files are named 'test_calc'");
	result_free(&r);
}
