#include "test.h"
#include "arena.h"
#include "fs.h"
#include "support.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Toolchains from the outside: `nour build --toolchain` on a temporary project
 * whose Toolchain names the logging compiler as `.cc`, so no cross compiler is
 * needed. */

// The triple of the compiler on this machine, so a toolchain can name a target the
// build links for real.
static const char *host_triple(Arena *a)
{
	FILE *p = popen("cc -dumpmachine", "r");
	char line[128] = "";
	if (p) {
		if (!fgets(line, sizeof(line), p)) {
			line[0] = '\0';
		}
		pclose(p);
	}
	line[strcspn(line, "\n")] = '\0';
	return rnstr_dup(a, line);
}

/* An app plus a Toolchain `pi` that builds with the logging compiler. A sysroot
 * would stop the link here, so only `with_sysroot` sets one, and then for another
 * machine's triple that cannot link either: those tests read the commands. */
static LoggingCc write_pi_app(const char *dir, bool with_sysroot)
{
	LoggingCc w = logging_cc(dir);
	arena_scratch(a, 4096);
	write_test_file(dir, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain pi = {\n"
			"\t.target = \"%s\",\n"
			"%s"
			"\t.cflags = { \"-DFROM_TOOLCHAIN\" },\n"
			"\t.ldflags = { \"-Wl,-w\" },\n"
			"};\n"
			"Executable app = { .sources = { \"src/main.c\" } };\n"
			"Project p = { .cc = \"%s\", .targets = { &app } };\n",
			with_sysroot ? "aarch64-linux-gnu" : host_triple(&a),
			with_sysroot ? "\t.sysroot = \"sysroots/pi\",\n" : "", w.cc
		)
	);
	return w;
}

TEST(CliToolchain, build_passes_target_sysroot_and_flags_to_compile_and_link)
{
	TMPDIR_AUTO(td);
	LoggingCc w = write_pi_app(td.path, true);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi", &out));
	ASSERT_TRUE(every_call_has(&w, true, "--target=aarch64-linux-gnu"));
	ASSERT_TRUE(every_call_has(&w, true, "--sysroot="));
	ASSERT_TRUE(every_call_has(&w, true, "sysroots/pi"));
	ASSERT_TRUE(every_call_has(&w, true, "-DFROM_TOOLCHAIN"));
	ASSERT_TRUE(every_call_has(&w, false, "-Wl,-w"));
	ASSERT_TRUE(every_call_has(&w, false, "--sysroot="));
}

TEST(CliToolchain, build_writes_to_the_toolchains_own_directory)
{
	TMPDIR_AUTO(td);
	write_pi_app(td.path, false);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 1024);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/pi/debug/app", NULL)));
	ASSERT_FALSE(fs_file_exists(rnstr_path(&a, td.path, "build/debug/app", NULL)));
}

TEST(CliToolchain, a_build_without_a_toolchain_carries_none_of_its_flags)
{
	TMPDIR_AUTO(td);
	LoggingCc w = write_pi_app(td.path, false);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 1);
	ASSERT_FALSE(every_call_has(&w, true, "--sysroot="));
	ASSERT_FALSE(every_call_has(&w, true, "--target="));
	ASSERT_FALSE(every_call_has(&w, true, "-DFROM_TOOLCHAIN"));
	arena_scratch(a, 1024);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/debug/app", NULL)));
}

TEST(CliToolchain, alternating_toolchains_compile_nothing_the_second_time)
{
	TMPDIR_AUTO(td);
	LoggingCc w = write_pi_app(td.path, false);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi", &out));
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);

	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi", &out));
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliToolchain, a_toolchain_combines_with_a_profile)
{
	TMPDIR_AUTO(td);
	write_pi_app(td.path, false);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi --release", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 1024);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/pi/release/app", NULL)));
}

TEST(CliToolchain, an_unknown_name_fails_and_lists_the_declared_ones)
{
	TMPDIR_AUTO(td);
	LoggingCc w = write_pi_app(td.path, false);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pie", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "pie");
	ASSERT_STR_CONTAINS(out.stderr_str, "pi");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliToolchain, a_missing_compiler_fails_before_any_compile_naming_both)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain far = { .cc = \"no-such-cross-gcc\" };\n"
			"Executable app = { .sources = { \"src/main.c\" } };\n"
			"Project p = { .cc = \"%s\", .targets = { &app } };\n",
			w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain far", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "far");
	ASSERT_STR_CONTAINS(out.stderr_str, "no-such-cross-gcc");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliToolchain, a_toolchain_with_neither_target_nor_compiler_is_an_error)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "project.nour",
		"Toolchain same = { .cflags = { \"-O1\" } };\n"
		"Executable app = { .sources = { \"src/main.c\" } };\n"
		"Project p = { .targets = { &app } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain same", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "same");
}
