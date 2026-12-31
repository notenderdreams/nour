#include "test.h"
#include "arena.h"
#include "fs.h"
#include "support.h"
#include "utils.h"

#include <stdio.h>
#include <string.h>

/* `.std` from the outside: a source that only compiles under the standard it
 * was meant to get, so the test does not depend on how the flag is spelled. */

#define NEEDS_C99 "#if __STDC_VERSION__ != 199901L\n#error not c99\n#endif\n"
#define NEEDS_C11 "#if __STDC_VERSION__ != 201112L\n#error not c11\n#endif\n"

TEST(CliStandard, a_target_compiles_with_its_standard)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "main.c", NEEDS_C99 "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "project.nour",
		"Executable app = { .root = \"main.c\", .std = \"c99\" };\n"
		"Project P = { .targets = { &app } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 4096);
	char *db = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, rnstr_path(&a, td.path, "compile_commands.json", NULL), &db));
	ASSERT_STR_CONTAINS(db, "-std=");
}

TEST(CliStandard, the_projects_standard_applies_where_a_target_sets_none)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "main.c", NEEDS_C11 "int main(void) { return 0; }\n");
	write_test_file(td.path, "lib.c", NEEDS_C99 "int f(void) { return 0; }\n");
	// The library keeps its own, whatever the program that links it uses.
	write_test_file(
		td.path, "project.nour",
		"Library l = { .sources = { \"lib.c\" }, .std = \"c99\" };\n"
		"Executable app = { .root = \"main.c\", .deps = { &l } };\n"
		"Project P = { .std = \"c11\", .targets = { &l, &app } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliStandard, a_std_in_cflags_wins)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "main.c", NEEDS_C11 "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "project.nour",
		"Executable app = { .root = \"main.c\", .std = \"c99\",\n"
		"    .cflags = { \"-std=c11\" } };\n"
		"Project P = { .targets = { &app } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliStandard, sources_that_are_not_c_are_left_alone)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "x.cc", "extern \"C\" int x(void) { return 0; }\n");
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Executable app = { .root = \"main.c\", .sources = { \"x.cc\" }, .std = \"c11\" };\n"
			"Project P = { .cc = \"%s\", .targets = { &app } };\n",
			w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliStandard, changing_the_standard_compiles_again)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	arena_scratch(a, 4096);
	const char *manifest =
		"Executable app = { .root = \"main.c\", .std = \"%s\" };\n"
		"Project P = { .cc = \"%s\", .targets = { &app } };\n";
	write_test_file(td.path, "project.nour", rnstr_sprintf(&a, manifest, "c99", w.cc));

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	remove(w.log);
	write_test_file(td.path, "project.nour", rnstr_sprintf(&a, manifest, "c11", w.cc));
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 1);
}

// A Test compiles the sources of the executable it tests, which need its standard.
TEST(CliStandard, a_test_takes_the_standard_of_the_executable_it_tests)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "main.c", "int v(void);\nint main(void) { return v(); }\n");
	write_test_file(td.path, "v.c", NEEDS_C99 "int v(void) { return 0; }\n");
	write_test_file(td.path, "t.c", "#include <nour/test.h>\n" NEEDS_C99 "TEST(a, b) { }\n");
	write_test_file(
		td.path, "project.nour",
		"Executable app = { .root = \"main.c\", .sources = { \"v.c\" }, .std = \"c99\" };\n"
		"Test unit = { .sources = { \"t.c\" }, .deps = { &app } };\n"
		"Project P = { .std = \"c11\", .targets = { &app }, .tests = { &unit } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliStandard, a_tests_own_standard_wins)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "t.c", "#include <nour/test.h>\n" NEEDS_C11 "TEST(a, b) { }\n");
	write_test_file(
		td.path, "project.nour",
		"Test unit = { .sources = { \"t.c\" }, .std = \"c11\" };\n"
		"Project P = { .std = \"c99\", .tests = { &unit } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliStandard, targets_inherit_or_override_the_projects_warning_level)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "lib.c", "int f(void) { return 0; }\n");
	write_test_file(
		td.path, "project.nour",
		"Library l = { .sources = { \"lib.c\" }, .warnings = 3 };\n"
		"Executable app = { .root = \"main.c\", .deps = { &l } };\n"
		"Project P = { .warnings = 1, .targets = { &l, &app } };\n"
	);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 4096);
	char *db = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, rnstr_path(&a, td.path, "compile_commands.json", NULL), &db));
	ASSERT_STR_CONTAINS(db, "-Wall -Wextra -Wpedantic");
	ASSERT_STR_CONTAINS(db, "-Wall -I");
}

TEST(CliStandard, an_invalid_warning_level_is_rejected)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "project.nour",
		"Executable app = { .root = \"main.c\", .warnings = 4 };\n"
		"Project P = { .targets = { &app } };\n"
	);
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, ".warnings");
}
