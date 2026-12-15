#include "test.h"
#include "arena.h"
#include "fs.h"
#include "support.h"

#include <string.h>

/* The host compiler from the outside: which one builds project.nour, and what
 * `nour` says when there is none. A restricted PATH is a directory of symlinks
 * from tool_dir, so the system's own compilers stay out of reach. */

// The tools a build runs besides the compiler.
#define BUILD_TOOLS "mkdir", "rm"

// What a compiler driver runs itself: GCC, which `clang=cc` is on Linux, finds them on PATH.
#define DRIVER_TOOLS "as", "ld"

// An app with no compiler named anywhere, so the host's builds it.
static void write_plain_app(const char *dir)
{
	write_test_file(dir, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		dir, "project.nour",
		"Executable app = { .sources = { \"src/main.c\" } };\n"
		"Project p = { .targets = { &app } };\n"
	);
}

TEST(CliHostCc, a_path_with_only_clang_builds)
{
	TMPDIR_AUTO(td);
	write_plain_app(td.path);
	arena_scratch(a, 1024);
	const char *bin = rnstr_path(&a, td.path, "bin", NULL);
	tool_dir(bin, (const char *[]){BUILD_TOOLS, DRIVER_TOOLS, "clang=cc", NULL});

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", bin, "build", &out));
	NOUR_CHECK_(true, out.exit_code == 0, "build failed:\n%s%s", out.stdout_str, out.stderr_str);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/debug/app", NULL)));
}

TEST(CliHostCc, a_path_without_a_compiler_fails_before_compiling_anything)
{
	TMPDIR_AUTO(td);
	write_plain_app(td.path);
	arena_scratch(a, 1024);
	const char *bin = rnstr_path(&a, td.path, "bin", NULL);
	tool_dir(bin, (const char *[]){BUILD_TOOLS, NULL});

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", bin, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "no C compiler found");
	ASSERT_STR_CONTAINS(out.stderr_str, "tried: $NOUR_CC (unset), cc, clang, gcc");
	ASSERT_STR_CONTAINS(out.stderr_str, "install: ");
#ifdef __APPLE__
	ASSERT_STR_CONTAINS(out.stderr_str, "install: xcode-select --install");
#endif
	ASSERT_NULL(strstr(out.stderr_str, "command not found"));
	ASSERT_FALSE(fs_file_exists(rnstr_path(&a, td.path, ".nour/project.nour.c", NULL)));
	ASSERT_FALSE(fs_dir_exists(rnstr_path(&a, td.path, "build", NULL)));
}

TEST(CliHostCc, nour_cc_compiles_the_manifest_and_the_code)
{
	TMPDIR_AUTO(td);
	write_plain_app(td.path);
	LoggingCc w = logging_cc(td.path);

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "NOUR_CC", w.cc, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 1024);
	char *log = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, w.log, &log));
	ASSERT_STR_CONTAINS(log, "-shared -fPIC");
	ASSERT_STR_CONTAINS(log, "project.nour.c");
	ASSERT_EQ(cc_calls(&w).compiles, 1);
}

TEST(CliHostCc, a_missing_nour_cc_fails_naming_it)
{
	TMPDIR_AUTO(td);
	write_plain_app(td.path);

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "NOUR_CC", "no-such-cc-for-nour", "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(
		out.stderr_str, "NOUR_CC names the compiler 'no-such-cc-for-nour', which is not on PATH"
	);
}

TEST(CliHostCc, a_mistake_in_the_manifest_still_shows_the_compiler_message)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "project.nour", "Project p = { .targets = { &nowhere } };\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "nowhere");
	ASSERT_STR_CONTAINS(out.stderr_str, "Failed to compile");
}

#ifdef __APPLE__
/* macOS ships `cc` as a placeholder that fails until the Command Line Tools are
 * installed. A fake `cc` that fails stands in for it; a fake `xcode-select` says
 * whether the tools are set up. */
static void run_with_failing_cc(const char *dir, const char *xcode_status, CliOutput *out)
{
	write_plain_app(dir);
	arena_scratch(a, 1024);
	const char *bin = rnstr_path(&a, dir, "bin", NULL);
	tool_dir(bin, (const char *[]){BUILD_TOOLS, NULL});
	write_test_script(dir, "bin/cc", "#!/bin/sh\necho 'fake cc: no developer tools' >&2\nexit 1\n");
	write_test_script(
		dir, "bin/xcode-select", rnstr_sprintf(&a, "#!/bin/sh\nexit %s\n", xcode_status)
	);
	ASSERT_TRUE(run_cli_env(dir, "PATH", bin, "build", out));
}

TEST(CliHostCc, a_failing_compile_without_command_line_tools_says_to_install_them)
{
	TMPDIR_AUTO(td);
	CliOutput out;
	run_with_failing_cc(td.path, "2", &out);
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Command Line Tools missing");
	ASSERT_STR_CONTAINS(out.stderr_str, "xcode-select --install");
	ASSERT_NULL(strstr(out.stderr_str, "fake cc"));
}

TEST(CliHostCc, a_failing_compile_with_command_line_tools_keeps_the_compile_error)
{
	TMPDIR_AUTO(td);
	CliOutput out;
	run_with_failing_cc(td.path, "0", &out);
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Failed to compile");
	ASSERT_STR_CONTAINS(out.stderr_str, "fake cc: no developer tools");
	ASSERT_NULL(strstr(out.stderr_str, "Command Line Tools"));
}
#endif
