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

/* ─── clean, {exe:}, Git, compile_commands.json, pkg-config ─── */

static bool file_has(const char *dir, const char *relpath, const char *needle)
{
	arena_scratch(a, 4096);
	char *text = NULL;
	Result r = fs_read_file(&a, rnstr_path(&a, dir, relpath, NULL), &text);
	result_free(&r);
	return r.ok && strstr(text, needle);
}

TEST(CliToolchain, clean_with_a_toolchain_removes_only_its_directories)
{
	TMPDIR_AUTO(td);
	write_pi_app(td.path, false);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi", &out));
	ASSERT_TRUE(run_cli(td.path, "clean --toolchain pi", &out));
	ASSERT_EQ(out.exit_code, 0);

	arena_scratch(a, 1024);
	ASSERT_FALSE(fs_dir_exists(rnstr_path(&a, td.path, "build/pi", NULL)));
	ASSERT_FALSE(fs_dir_exists(rnstr_path(&a, td.path, ".nour/cache/pi", NULL)));
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/debug/app", NULL)));
	ASSERT_TRUE(fs_dir_exists(rnstr_path(&a, td.path, ".nour/cache/debug", NULL)));
}

TEST(CliToolchain, clean_naming_an_unsafe_toolchain_is_refused)
{
	TMPDIR_AUTO(td);
	write_pi_app(td.path, false);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "clean --toolchain ../..", &out));
	ASSERT_NE(out.exit_code, 0);
}

TEST(CliToolchain, an_exe_placeholder_builds_its_tool_without_the_toolchain)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain pi = { .target = \"%s\", .cflags = { \"-DFROM_TOOLCHAIN\" } };\n"
			"Action gen = script {\n\t{exe:tool} >> marker\n};\n"
			"Executable tool = { .root = \"tool.c\" };\n"
			"Executable app = { .root = \"main.c\", .before = { &gen } };\n"
			"Project P = { .cc = \"%s\", .targets = { &app, &tool } };\n",
			host_triple(&a), w.cc
		)
	);
	write_test_file(
		td.path, "tool.c", "#include <stdio.h>\nint main(void) { puts(\"made\"); return 0; }\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build -t app --toolchain pi", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(file_has(td.path, "marker", "made"));
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/debug/tool", NULL)));
	ASSERT_FALSE(fs_file_exists(rnstr_path(&a, td.path, "build/pi/debug/tool", NULL)));
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/pi/debug/app", NULL)));
}

TEST(CliToolchain, a_second_toolchain_build_does_not_fetch_a_git_again)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");
	arena_scratch(a, 1024);
	FILE *f = fopen(rnstr_path(&a, td.path, "project.nour", NULL), "a");
	ASSERT_NOT_NULL(f);
	fprintf(f, "Toolchain pi = { .target = \"%s\" };\n", host_triple(&a));
	fclose(f);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_NULL(strstr(out.stdout_str, "fetch hello"));
}

TEST(CliToolchain, compile_commands_carry_the_toolchains_flags_and_stay_apart)
{
	TMPDIR_AUTO(td);
	write_pi_app(td.path, false);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(file_has(td.path, "compile_commands.json", "-DFROM_TOOLCHAIN"));

	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_FALSE(file_has(td.path, "compile_commands.json", "-DFROM_TOOLCHAIN"));
	ASSERT_TRUE(
		file_has(td.path, ".nour/config/pi/debug/app/compile_commands.json", "-DFROM_TOOLCHAIN")
	);
}

// An app that names the system library `greet`, built for a toolchain with a sysroot.
static FakePkgConfig write_sysroot_app(const char *dir)
{
	LoggingCc w = logging_cc(dir);
	FakePkgConfig p = fake_pkg_config(dir);
	fake_pkg_module(&p, "greet", "", "");
	arena_scratch(a, 2048);
	write_test_file(dir, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain pi = { .target = \"aarch64-linux-gnu\", .sysroot = \"sysroots/pi\" };\n"
			"Executable app = { .sources = { \"src/main.c\" }, .system = { \"greet\" } };\n"
			"Project P = { .cc = \"%s\", .targets = { &app } };\n",
			w.cc
		)
	);
	return p;
}

TEST(CliToolchain, pkg_config_answers_from_the_sysroot)
{
	TMPDIR_AUTO(td);
	FakePkgConfig p = write_sysroot_app(td.path);

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "build --toolchain pi", &out));
	arena_scratch(a, 1024);
	ASSERT_TRUE(file_has(td.path, "pkg-config.log.env", "sysroots/pi|"));
	ASSERT_TRUE(file_has(td.path, "pkg-config.log.env", "sysroots/pi/usr/lib/pkgconfig:"));
	ASSERT_TRUE(file_has(td.path, "pkg-config.log.env", "sysroots/pi/usr/share/pkgconfig"));
}

TEST(CliToolchain, pkg_config_variables_the_user_set_are_kept)
{
	TMPDIR_AUTO(td);
	FakePkgConfig p = write_sysroot_app(td.path);

	setenv("PKG_CONFIG_SYSROOT_DIR", "/mine", 1);
	setenv("PKG_CONFIG_LIBDIR", "/mine/pc", 1);
	CliOutput out;
	bool ran = run_cli_pkg(td.path, p.path, "build --toolchain pi", &out);
	unsetenv("PKG_CONFIG_SYSROOT_DIR");
	unsetenv("PKG_CONFIG_LIBDIR");
	ASSERT_TRUE(ran);
	ASSERT_TRUE(file_has(td.path, "pkg-config.log.env", "/mine|/mine/pc"));
}

TEST(CliToolchain, pkg_config_without_a_toolchain_gets_no_sysroot)
{
	TMPDIR_AUTO(td);
	FakePkgConfig p = write_sysroot_app(td.path);

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "build", &out));
	ASSERT_TRUE(file_has(td.path, "pkg-config.log.env", "|\n"));
}

TEST(CliToolchain, gc_collects_a_toolchains_stale_entries_and_keeps_its_live_ones)
{
	TMPDIR_AUTO(td);
	LoggingCc w = write_pi_app(td.path, false);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi", &out));
	write_test_file(td.path, "src/main.c", "int main(void) { return 1; }\n");
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi", &out));
	ASSERT_EQ(out.exit_code, 0);

	ASSERT_TRUE(run_cli(td.path, "gc", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Removed");

	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliToolchain, clean_finds_the_toolchain_under_a_custom_build_dir)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 2048);
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain pi = { .target = \"%s\" };\n"
			"Executable app = { .sources = { \"src/main.c\" } };\n"
			"Project P = { .cc = \"%s\", .build_dir = \"out\", .targets = { &app } };\n",
			host_triple(&a), w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain pi", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "out/pi/debug/app", NULL)));
	ASSERT_TRUE(run_cli(td.path, "clean --toolchain pi", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_FALSE(fs_dir_exists(rnstr_path(&a, td.path, "out/pi", NULL)));
}

/* ─── run and test ─── */

// An app that prints "hi" and a Toolchain `far` for a machine no host is.
static LoggingCc write_far_app(const char *dir)
{
	LoggingCc w = logging_cc(dir);
	arena_scratch(a, 2048);
	write_test_file(
		dir, "src/main.c", "#include <stdio.h>\nint main(void) { puts(\"hi\"); return 0; }\n"
	);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain far = { .target = \"wasm32-unknown-wasi\" };\n"
			"Toolchain near = { .target = \"%s\" };\n"
			"Executable app = { .sources = { \"src/main.c\" } };\n"
			"Project P = { .cc = \"%s\", .targets = { &app } };\n",
			host_triple(&a), w.cc
		)
	);
	return w;
}

TEST(CliToolchain, run_for_another_machine_refuses_and_builds_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = write_far_app(td.path);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run --toolchain far", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "far");
	ASSERT_STR_CONTAINS(out.stderr_str, "wasm32-unknown-wasi");
	ASSERT_NULL(strstr(out.stdout_str, "hi\n"));
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliToolchain, test_for_another_machine_refuses_and_builds_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = write_far_app(td.path);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test --toolchain far", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "far");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliToolchain, run_for_this_machine_builds_in_the_toolchain_directory_and_runs)
{
	TMPDIR_AUTO(td);
	write_far_app(td.path);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run --toolchain near", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hi\n");
	arena_scratch(a, 1024);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/near/debug/app", NULL)));
}

TEST(CliToolchain, run_refuses_a_compiler_only_toolchain_whose_compiler_targets_another_machine)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	write_test_script(
		td.path, "foreign-cc.sh",
		"#!/bin/sh\n[ \"$1\" = -dumpmachine ] && echo wasm32-unknown-wasi\nexit 0\n"
	);
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain far = { .cc = \"%s/foreign-cc.sh\" };\n"
			"Executable app = { .sources = { \"src/main.c\" } };\n"
			"Project P = { .targets = { &app } };\n",
			td.path
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run --toolchain far", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "wasm32-unknown-wasi");
}

/* ─── archiver and target OS ─── */

// A Library `plug` of the given type and an app that uses it, built with the
// logging compiler under a Toolchain `t` made of `fields`.
static LoggingCc write_lib_app(const char *dir, const char *type, const char *fields)
{
	LoggingCc w = logging_cc(dir);
	arena_scratch(a, 2048);
	write_test_file(dir, "plug.c", "int plug(void) { return 3; }\n");
	write_test_file(dir, "main.c", "int plug(void);\nint main(void) { return plug() - 3; }\n");
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain t = { %s };\n"
			"Library plug = { .type = %s, .sources = { \"plug.c\" } };\n"
			"Executable app = { .root = \"main.c\", .deps = { &plug } };\n"
			"Project P = { .cc = \"%s\", .targets = { &plug, &app } };\n",
			fields, type, w.cc
		)
	);
	return w;
}

static bool log_has(const char *path, const char *needle)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		return false;
	}
	char line[4096];
	bool found = false;
	while (!found && fgets(line, sizeof(line), f)) {
		found = strstr(line, needle) != NULL;
	}
	fclose(f);
	return found;
}

// Toolchain fields for the target `triple`, built by the logging compiler: it is not
// clang, so no --target reaches the host compiler, whatever the triple says.
static const char *fields_for(Arena *a, const LoggingCc *w, const char *triple)
{
	return rnstr_sprintf(a, ".cc = \"%s\", .target = \"%s\"", w->cc, triple);
}

TEST(CliToolchain, the_toolchains_archiver_makes_static_libraries)
{
	TMPDIR_AUTO(td);
	LoggingCc ar = logging_ar(td.path);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 1024);
	write_lib_app(
		td.path, "STATIC",
		rnstr_sprintf(&a, "%s, .ar = \"%s\"", fields_for(&a, &w, host_triple(&a)), ar.cc)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(log_has(ar.log, "rcs"));
	ASSERT_TRUE(log_has(ar.log, "plug"));
}

TEST(CliToolchain, a_missing_archiver_fails_before_any_compile_naming_both)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 1024);
	write_lib_app(
		td.path, "STATIC",
		rnstr_sprintf(&a, "%s, .ar = \"no-such-cross-ar\"", fields_for(&a, &w, "x86_64-linux-gnu"))
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "no-such-cross-ar");
	ASSERT_STR_CONTAINS(out.stderr_str, "'t'");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliToolchain, a_windows_target_names_executables_with_exe)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 2048);
	write_lib_app(td.path, "STATIC", fields_for(&a, &w, "x86_64-w64-mingw32"));

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/t/debug/app.exe", NULL)));
	ASSERT_FALSE(fs_file_exists(rnstr_path(&a, td.path, "build/t/debug/app", NULL)));
}

TEST(CliToolchain, a_shared_library_for_windows_is_an_error_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 2048);
	write_lib_app(td.path, "SHARED", fields_for(&a, &w, "x86_64-w64-mingw32"));

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "plug");
	ASSERT_STR_CONTAINS(out.stderr_str, "Windows");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliToolchain, a_linux_target_names_shared_libraries_so_and_gives_them_a_soname)
{
	TMPDIR_AUTO(td);
	// Logs like an ELF compiler, then drops -soname, which a Mac's linker rejects.
	arena_scratch(a, 4096);
	LoggingCc elf;
	snprintf(elf.cc, sizeof(elf.cc), "%s/elf-cc.sh", td.path);
	snprintf(elf.log, sizeof(elf.log), "%s/elf.log", td.path);
	write_test_script(
		td.path, "elf-cc.sh",
		rnstr_sprintf(
			&a,
			"#!/bin/sh\n"
			"[ \"$1\" = --version ] && { echo fakecc; exit 0; }\n"
			"[ \"$1\" = -dumpmachine ] && { echo x86_64-linux-gnu; exit 0; }\n"
			"echo \"$*\" >> \"%s\"\n"
			"exec cc $(echo \"$*\" | sed 's/-Xlinker -soname -Xlinker [^ ]*//')\n",
			elf.log
		)
	);
	write_lib_app(td.path, "SHARED", fields_for(&a, &elf, "x86_64-linux-gnu"));

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/t/debug/libplug.so", NULL)));
	ASSERT_FALSE(log_has(elf.log, "-install_name"));
	ASSERT_TRUE(log_has(elf.log, "$ORIGIN"));
	// Without a soname, some linkers record the build machine's path to the library.
	ASSERT_TRUE(log_has(elf.log, "-soname -Xlinker libplug.so"));
}

TEST(CliToolchain, a_macos_target_names_shared_libraries_dylib_with_an_install_name)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 2048);
	write_lib_app(td.path, "SHARED", fields_for(&a, &w, "x86_64-apple-macos11"));

	// Whether the host linker takes it is not the point: the commands are.
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_TRUE(log_has(w.log, "-install_name"));
	ASSERT_TRUE(log_has(w.log, "libplug.dylib"));
}

TEST(CliToolchain, a_compiler_only_toolchain_takes_its_target_os_from_the_compiler)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	write_test_script(
		td.path, "mingw-cc.sh",
		"#!/bin/sh\n[ \"$1\" = -dumpmachine ] && { echo x86_64-w64-mingw32; exit 0; }\nexec cc \"$@\"\n"
	);
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain win = { .cc = \"%s/mingw-cc.sh\" };\n"
			"Executable app = { .sources = { \"src/main.c\" } };\n"
			"Project P = { .targets = { &app } };\n",
			td.path
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain win", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/win/debug/app.exe", NULL)));
}

/* ─── a real cross compile ─── */

// The one machine where a cross compiler and its SDK are sure to be installed.
#if defined(__APPLE__) && defined(__aarch64__)
TEST(CliToolchain, cross_compiles_an_x86_64_program_on_an_arm_mac)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "src/main.c", "#include <stdio.h>\nint main(void) { puts(\"hi\"); return 0; }\n"
	);
	write_test_file(
		td.path, "project.nour",
		"Toolchain intel = { .target = \"x86_64-apple-macos11\" };\n"
		"Executable app = { .sources = { \"src/main.c\" } };\n"
		"Project P = { .targets = { &app } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain intel", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_sh("file '%s/build/intel/debug/app' | grep -q x86_64", td.path));
}
#else
TEST_SKIP(CliToolchain, cross_compiles_an_x86_64_program_on_an_arm_mac, "needs an ARM Mac");
#endif

/* ─── found in review ─── */

TEST(CliToolchain, a_clang_under_another_name_still_gets_the_target)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 2048);
	write_lib_app(td.path, "STATIC", fields_for(&a, &w, host_triple(&a)));
	write_test_file(td.path, "ccver", "Apple clang version 17.0.0\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_TRUE(every_call_has(&w, true, "--target="));
}

TEST(CliToolchain, a_tracked_action_runs_again_for_another_toolchain)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 2048);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "VERSION", "1\n");
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain near = { .target = \"%s\" };\n"
			"Action stamp = script(needs: \"VERSION\", makes: \"made\") {\n"
			"\techo run >> marker\n\ttouch made\n};\n"
			"Executable app = { .root = \"main.c\", .after = { &stamp } };\n"
			"Project P = { .cc = \"%s\", .targets = { &app } };\n",
			host_triple(&a), w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_TRUE(run_cli(td.path, "build --toolchain near", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(file_has(td.path, "marker", "run\nrun\n"));
}

TEST(CliToolchain, gc_still_collects_a_profile_whose_name_looks_like_a_target)
{
	TMPDIR_AUTO(td);
	write_pi_app(td.path, false);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build -p test-asan", &out));
	write_test_file(td.path, "src/main.c", "int main(void) { return 1; }\n");
	ASSERT_TRUE(run_cli(td.path, "build -p test-asan", &out));
	ASSERT_EQ(out.exit_code, 0);

	ASSERT_TRUE(run_cli(td.path, "gc", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Removed");
}

TEST(CliToolchain, clean_will_not_remove_a_profiles_builds_as_a_toolchains)
{
	TMPDIR_AUTO(td);
	write_pi_app(td.path, false);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_TRUE(run_cli(td.path, "clean --toolchain debug", &out));
	ASSERT_NE(out.exit_code, 0);
	arena_scratch(a, 1024);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/debug/app", NULL)));
}

TEST(CliToolchain, an_archiver_may_carry_arguments)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 2048);
	write_lib_app(
		td.path, "STATIC",
		rnstr_sprintf(&a, "%s, .ar = \"env ar\"", fields_for(&a, &w, host_triple(&a)))
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliToolchain, a_wrong_path_to_a_tool_fails_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 2048);
	write_lib_app(
		td.path, "STATIC",
		rnstr_sprintf(&a, "%s, .ar = \"/no/such/ar\"", fields_for(&a, &w, host_triple(&a)))
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "/no/such/ar");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

/* ─── system libraries in a cross build ─── */

// An app that names the system library `greet`, with a Toolchain `t` for `triple` and no sysroot.
static LoggingCc write_system_app(const char *dir, const char *triple)
{
	LoggingCc w = logging_cc(dir);
	arena_scratch(a, 2048);
	write_test_file(dir, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain t = { .target = \"%s\" };\n"
			"Executable app = { .sources = { \"src/main.c\" }, .system = { \"greet\" } };\n"
			"Project P = { .cc = \"%s\", .targets = { &app } };\n",
			triple, w.cc
		)
	);
	// What the person running the tests has set must not decide them.
	unsetenv("PKG_CONFIG");
	unsetenv("PKG_CONFIG_LIBDIR");
	return w;
}

// Runs the CLI with a fake `pkg-config` that knows `greet` first on PATH. Unlike
// run_cli_pkg this leaves PKG_CONFIG unset, so Nour still sees nothing chosen.
static bool run_cli_path_pkg(const char *dir, const char *args, CliOutput *out)
{
	FakePkgConfig p = fake_pkg_config(dir);
	fake_pkg_module(&p, "greet", "", "");
	arena_scratch(a, 8192);
	write_test_script(
		dir, "bin/pkg-config", rnstr_sprintf(&a, "#!/bin/sh\nexec \"%s\" \"$@\"\n", p.path)
	);
	const char *path = rnstr_dup(&a, getenv("PATH"));
	setenv("PATH", rnstr_sprintf(&a, "%s/bin:%s", dir, path), 1);
	bool ran = run_cli(dir, args, out);
	setenv("PATH", path, 1);
	return ran;
}

TEST(CliToolchain, a_system_library_without_a_sysroot_stops_a_cross_build)
{
	TMPDIR_AUTO(td);
	LoggingCc w = write_system_app(td.path, "wasm32-unknown-wasi");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "'greet'");
	ASSERT_STR_CONTAINS(out.stderr_str, "Toolchain 't' builds for another machine");
	ASSERT_STR_CONTAINS(out.stderr_str, ".sysroot");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliToolchain, a_cross_build_trusts_a_pkg_config_the_user_chose)
{
	TMPDIR_AUTO(td);
	write_system_app(td.path, "wasm32-unknown-wasi");
	FakePkgConfig p = fake_pkg_config(td.path);
	fake_pkg_module(&p, "greet", "", "");

	CliOutput out;
	ASSERT_TRUE(run_cli_pkg(td.path, p.path, "build --toolchain t", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliToolchain, a_cross_build_trusts_a_pkg_config_libdir_the_user_chose)
{
	TMPDIR_AUTO(td);
	write_system_app(td.path, "wasm32-unknown-wasi");

	setenv("PKG_CONFIG_LIBDIR", td.path, 1);
	CliOutput out;
	bool ran = run_cli_path_pkg(td.path, "build --toolchain t", &out);
	unsetenv("PKG_CONFIG_LIBDIR");
	ASSERT_TRUE(ran);
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliToolchain, a_toolchain_for_this_machine_may_use_its_system_libraries)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 256);
	write_system_app(td.path, host_triple(&a));

	CliOutput out;
	ASSERT_TRUE(run_cli_path_pkg(td.path, "build --toolchain t", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliToolchain, a_cross_build_with_a_sysroot_may_use_system_libraries)
{
	TMPDIR_AUTO(td);
	write_sysroot_app(td.path);

	CliOutput out;
	ASSERT_TRUE(run_cli_path_pkg(td.path, "build --toolchain pi", &out));
	ASSERT_NULL(strstr(out.stderr_str, "another machine"));
	ASSERT_TRUE(file_has(td.path, "pkg-config.log.env", "sysroots/pi|"));
}

TEST(CliToolchain, a_compiler_only_cross_toolchain_stops_on_a_system_library)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	write_test_script(
		td.path, "foreign-cc.sh",
		"#!/bin/sh\n[ \"$1\" = -dumpmachine ] && echo wasm32-unknown-wasi\nexit 0\n"
	);
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain far = { .cc = \"%s/foreign-cc.sh\" };\n"
			"Executable app = { .sources = { \"src/main.c\" }, .system = { \"greet\" } };\n"
			"Project P = { .targets = { &app } };\n",
			td.path
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_path_pkg(td.path, "build --toolchain far", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Toolchain 'far' builds for another machine");
}

/* ─── a Project compiler that rejects --target ─── */

// An app whose Project compiler answers --target the way gcc does, even with
// --version: an error, and success. `toolchain` is the body of Toolchain `t`.
static void write_gcc_app(const char *dir, const char *toolchain)
{
	write_test_script(
		dir, "fake-gcc.sh",
		"#!/bin/sh\n"
		"[ \"$*\" = --version ] && { echo 'gcc (fake) 1.0'; exit 0; }\n"
		"[ \"$*\" = -dumpmachine ] && { echo aarch64-linux-gnu; exit 0; }\n"
		"for a in \"$@\"; do case $a in --target=*)\n"
		"  echo \"gcc: error: unrecognized command-line option '$a'\" >&2\n"
		"  [ \"$1\" = --version ] && exit 0; exit 1 ;;\n"
		"esac; done\n"
		"exec cc \"$@\"\n"
	);
	arena_scratch(a, 2048);
	write_test_file(dir, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain t = { %s };\n"
			"Executable app = { .sources = { \"src/main.c\" } };\n"
			"Project P = { .cc = \"%s/fake-gcc.sh\", .targets = { &app } };\n",
			toolchain, dir
		)
	);
}

TEST(CliToolchain, a_project_compiler_that_rejects_target_stops_with_what_to_set)
{
	TMPDIR_AUTO(td);
	write_gcc_app(td.path, ".target = \"aarch64-linux-gnu\"");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "fake-gcc.sh' does not accept --target");
	ASSERT_STR_CONTAINS(out.stderr_str, "Toolchain's .cc");
	ASSERT_NULL(strstr(out.stderr_str, "unrecognized"));
}

TEST(CliToolchain, a_compiler_in_the_toolchain_replaces_one_that_rejects_target)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 2048);
	write_gcc_app(td.path, rnstr_sprintf(&a, ".cc = \"%s\"", w.cc));

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_EQ(out.exit_code, 0);
}

// A cross gcc named in the Toolchain knows its machine and is never handed --target.
TEST(CliToolchain, a_gcc_named_in_the_toolchain_is_not_stopped)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 2048);
	write_gcc_app(
		td.path,
		rnstr_sprintf(&a, ".cc = \"%s/fake-gcc.sh\", .target = \"aarch64-linux-gnu\"", td.path)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_EQ(out.exit_code, 0);
}

// gcc is the real one on Linux; on a Mac it is clang under that name.
#if defined(__linux__)
TEST(CliToolchain, real_gcc_with_a_target_only_toolchain_stops_with_what_to_set)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "project.nour",
		"Toolchain t = { .target = \"aarch64-linux-gnu\" };\n"
		"Executable app = { .sources = { \"src/main.c\" } };\n"
		"Project P = { .cc = \"gcc\", .targets = { &app } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain t", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "'gcc' does not accept --target");
}
#else
TEST_SKIP(CliToolchain, real_gcc_with_a_target_only_toolchain_stops_with_what_to_set, "needs gcc");
#endif

/* ─── a Toolchain compiler for the wrong machine ─── */

// Builds an app with Toolchain `t` for `target`, whose compiler introduces itself
// as `version` and says it builds for `machine`. It really compiles for this one.
static bool build_with_machine(
	const char *dir, const char *version, const char *machine, const char *target, CliOutput *out
) {
	arena_scratch(a, 4096);
	write_test_script(
		dir, "machine-cc.sh",
		rnstr_sprintf(
			&a,
			"#!/bin/sh\n"
			"[ \"$*\" = --version ] && { echo '%s'; exit 0; }\n"
			"[ \"$*\" = -dumpmachine ] && { echo '%s'; exit 0; }\n"
			"for a in \"$@\"; do shift; case $a in --target=*) ;; *) set -- \"$@\" \"$a\" ;; esac; done\n"
			"exec cc \"$@\"\n",
			version, machine
		)
	);
	write_test_file(dir, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Toolchain t = { .cc = \"%s/machine-cc.sh\", .target = \"%s\" };\n"
			"Executable app = { .sources = { \"src/main.c\" } };\n"
			"Project P = { .targets = { &app } };\n",
			dir, target
		)
	);
	return run_cli(dir, "build --toolchain t", out);
}

TEST(CliToolchain, a_compiler_for_another_cpu_than_the_target_stops_the_build)
{
	TMPDIR_AUTO(td);
	CliOutput out;
	ASSERT_TRUE(
		build_with_machine(td.path, "gcc 1.0", "x86_64-linux-gnu", "aarch64-linux-gnu", &out)
	);
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "targets 'aarch64-linux-gnu'");
	ASSERT_STR_CONTAINS(out.stderr_str, "builds for 'x86_64-linux-gnu'");
}

TEST(CliToolchain, a_compiler_for_another_os_than_the_target_stops_the_build)
{
	TMPDIR_AUTO(td);
	CliOutput out;
	ASSERT_TRUE(
		build_with_machine(td.path, "gcc 1.0", "x86_64-linux-gnu", "x86_64-w64-mingw32", &out)
	);
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "builds for 'x86_64-linux-gnu'");
}

TEST(CliToolchain, a_compiler_for_a_variant_of_the_target_is_not_stopped)
{
	// {what the compiler reports, .target}: the same machine spelled differently,
	// or one the compiler reaches with a flag such as -m32 or -march.
	static const char *const pairs[][2] = {
		{"aarch64-none-linux-gnu", "aarch64-linux-gnu"},
		{"arm-linux-gnueabihf", "armv7-linux-gnueabihf"},
		{"riscv64-unknown-elf", "riscv32-unknown-elf"},
		{"x86_64-linux-gnu", "i686-linux-gnu"},
		{"aarch64-linux-gnu", "aarch64-none-elf"},
		{"", "aarch64-linux-gnu"}, // cannot say
	};
	for (usize i = 0; i < sizeof(pairs) / sizeof(pairs[0]); ++i) {
		TMPDIR_AUTO(td);
		CliOutput out;
		ASSERT_TRUE(build_with_machine(td.path, "gcc 1.0", pairs[i][0], pairs[i][1], &out));
		EXPECT_EQ(out.exit_code, 0);
	}
}

TEST(CliToolchain, a_clang_is_not_asked_what_it_builds_for)
{
	TMPDIR_AUTO(td);
	CliOutput out;
	ASSERT_TRUE(build_with_machine(
		td.path, "clang version 1.0", "x86_64-linux-gnu", "aarch64-linux-gnu", &out
	));
	ASSERT_EQ(out.exit_code, 0);
}
