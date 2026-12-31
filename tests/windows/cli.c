// From the repository root in PowerShell with x64 MinGW-w64 GCC on PATH:
//   python scripts/bootstrap-windows.py
//   gcc -std=c11 -Wall -Wextra -Iinclude -Itests -Inour-core tests/windows/cli.c tests/support.c `
//     nour-core/arena.c nour-core/str.c nour-core/utils.c nour-core/proc.c nour-core/fs.c `
//     nour-core/fs_win.c -o bin/windows-cli.exe
//   ./bin/windows-cli.exe

#define NOUR_TEST_MAIN
#include "support.h"

TEST(WindowsCLI, run_preserves_arguments_environment_and_exit_status)
{
	TMPDIR_AUTO(td);
	ASSERT_TRUE(td.path[0]);
	arena_scratch(a);
	const char *dir = rnstr_path(&a, td.path, "project with spaces β", NULL);
	write_test_file(
		dir, "project.nour",
		"Executable app = { .root = \"src/main.c\" };\n"
		"Project Demo = { .targets = { &app } };\n"
	);
	write_test_file(
		dir, "src/main.c",
		"#include <stdio.h>\n"
		"#include <stdlib.h>\n"
		"int main(int argc, char **argv) {\n"
		"    if (argc != 2) return 3;\n"
		"    const char *v = getenv(\"NOUR_SMOKE_VALUE\");\n"
		"    printf(\"received [%s]\", argv[1]);\n"
		"    fprintf(stderr, \"env [%s]\", v ? v : \"unset\");\n"
		"    return v ? 0 : 1;\n"
		"}\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(dir, "build", &out));
	if (out.exit_code)
		TEST_FAIL("build failed: %s\n%s", out.stdout_str, out.stderr_str);
	ASSERT_TRUE(run_cli_env(dir, "NOUR_SMOKE_VALUE", "one two", "run -- \"a & b\"", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "received [a & b]");
	ASSERT_STR_CONTAINS(out.stderr_str, "env [one two]");
	ASSERT_TRUE(run_cli_env(dir, "NOUR_SMOKE_VALUE", NULL, "run -- \"\"", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stdout_str, "received []");
	ASSERT_STR_CONTAINS(out.stderr_str, "env [unset]");
}
