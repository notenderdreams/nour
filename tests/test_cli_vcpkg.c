#include "test.h"
#include "arena.h"
#include "fs.h"
#include "support.h"
#include "utils.h"

#include <stdio.h>
#include <string.h>

/* `vcpkg()` Libraries from the outside. A stand-in `vcpkg` on PATH writes the install the
 * real one does (checked by hand against vcpkg 2026-11-30), so these need no network. The
 * install is read through pkg-config, which they need for real and end early without. */

static bool have_pkg_config(void)
{
	arena_scratch(a, 1024);
	return fs_find_program(&a, "pkg-config") != NULL;
}

static void write_app(const char *dir, const char *cc, const char *greet_decl)
{
	arena_scratch(a, 2048);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"%s\nExecutable app = {\n    .root = \"main.c\",\n    .deps = { &greet },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &greet, &app },\n};\n",
			greet_decl, cc
		)
	);
	write_test_file(
		dir, "main.c",
		"#include <stdio.h>\n#include <greet.h>\n"
		"int main(void) { printf(\"greet=%d\\n\", greet()); return 0; }\n"
	);
}

// The installs vcpkg has made, by key: the entries of .nour/vcpkg other than `live/` and `downloads/`.
static usize kept_installs(const char *dir)
{
	arena_scratch(a, 2048);
	const char **names = NULL;
	usize count = 0;
	Result r = fs_list_dir(&a, rnstr_path(&a, dir, ".nour/vcpkg", NULL), &names, &count);
	result_free(&r);
	usize kept = 0;
	for (usize i = 0; r.ok && i < count; ++i) {
		kept += strcmp(names[i], "live") != 0 && strcmp(names[i], "downloads") != 0;
	}
	return kept;
}

static char *vcpkg_log(Arena *a, const FakeVcpkg *v)
{
	char *text = NULL;
	Result r = fs_read_file(a, v->log, &text);
	result_free(&r);
	return r.ok ? text : "";
}

TEST(CliVcpkg, a_package_installs_links_and_runs_and_a_second_build_installs_nothing)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "greet=7");
	ASSERT_EQ(fake_vcpkg_calls(&v), 1);
	ASSERT_EQ(kept_installs(td.path), 1);

	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "greet=7");
	ASSERT_EQ(fake_vcpkg_calls(&v), 1);
}

TEST(CliVcpkg, everything_vcpkg_writes_goes_under_nour_and_its_cache_is_off)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);

	arena_scratch(a, 4096);
	const char *log = vcpkg_log(&a, &v);
	const char *under = rnstr_path(&a, fs_real_path(&a, td.path), ".nour/vcpkg/", NULL);
	ASSERT_STR_CONTAINS(log, "install greet ");
	ASSERT_STR_CONTAINS(log, rnstr_sprintf(&a, "--x-install-root=%s", under));
	ASSERT_STR_CONTAINS(log, rnstr_sprintf(&a, "--x-buildtrees-root=%s", under));
	ASSERT_STR_CONTAINS(log, rnstr_sprintf(&a, "--x-packages-root=%s", under));
	// Its tools are hundreds of MB: one folder for every install, not one each.
	ASSERT_STR_CONTAINS(log, rnstr_sprintf(&a, "--downloads-root=%sdownloads ", under));
	ASSERT_STR_CONTAINS(log, "--clean-after-build");
	ASSERT_STR_CONTAINS(log, "--classic"); // a vcpkg.json above the project must not matter
	ASSERT_STR_CONTAINS(log, "--binarysource=clear");
	ASSERT_STR_CONTAINS(log, "--disable-metrics");
}

TEST(CliVcpkg, features_reach_the_install_and_change_the_key)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");
	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);

	write_app(
		td.path, w.cc, "Library greet = vcpkg(\"greet\", .features = { \"loud\", \"fast\" });"
	);
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(fake_vcpkg_calls(&v), 2);
	ASSERT_EQ(kept_installs(td.path), 2);
	arena_scratch(a, 4096);
	ASSERT_STR_CONTAINS(vcpkg_log(&a, &v), "install greet[loud,fast] ");
}

TEST(CliVcpkg, a_failing_install_shows_its_output_and_names_the_library)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");

	setenv("NOUR_TEST_VCPKG_FAIL", "1", 1);
	CliOutput out;
	bool ran = run_cli_env(td.path, "PATH", v.path, "build", &out);
	unsetenv("NOUR_TEST_VCPKG_FAIL");
	ASSERT_TRUE(ran);
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Library 'greet'");
	ASSERT_STR_CONTAINS(out.stderr_str, "vcpkg install failed");
	ASSERT_STR_CONTAINS(out.stderr_str, "boom");
}

TEST(CliVcpkg, a_wrong_module_name_fails_listing_the_installed_modules)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\", .pc = \"hello\");");

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "no pkg-config module 'hello'");
	ASSERT_STR_CONTAINS(out.stderr_str, "greet");
}

TEST(CliVcpkg, a_missing_vcpkg_fails_naming_the_library)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");
	char bin[512];
	snprintf(bin, sizeof(bin), "%s/tools", td.path);
	tool_dir(
		bin, (const char *const[]){"sh", "cat", "cc", "ar", "mkdir", "rm", "as", "ld", "pkg-config",
								   NULL}
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", bin, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Library 'greet' is installed with vcpkg");
	ASSERT_STR_CONTAINS(out.stderr_str, "not on your PATH");
}

// A Toolchain `x` for `target`, named by the compiler of the test, and the Library `greet`.
static void write_cross_app(const char *dir, const char *cc, const char *target)
{
	arena_scratch(a, 1024);
	write_app(
		dir, cc,
		rnstr_sprintf(
			&a,
			"Toolchain x = { .cc = \"%s\", .target = \"%s\" };\nLibrary greet = vcpkg(\"greet\");",
			cc, target
		)
	);
}

// The triple of this machine, so a cross build that links can run here.
static const char *host_target(void)
{
#if defined(__APPLE__)
#if defined(__aarch64__) || defined(__arm64__)
	return "arm64-apple-darwin";
#else
	return "x86_64-apple-darwin";
#endif
#elif defined(__aarch64__)
	return "aarch64-linux-gnu";
#else
	return "x86_64-linux-gnu";
#endif
}

TEST(CliVcpkg, a_toolchain_gives_vcpkg_a_triplet_and_the_build_still_links)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_cross_app(td.path, w.cc, host_target());

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "run --toolchain x", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "greet=7");
	arena_scratch(a, 1024);
	const char *log = vcpkg_log(&a, &v);
	ASSERT_STR_CONTAINS(log, "--triplet=nour");
	ASSERT_STR_CONTAINS(log, "--overlay-triplets=");
	ASSERT_STR_CONTAINS(log, "VCPKG_CHAINLOAD_TOOLCHAIN_FILE");
	ASSERT_STR_CONTAINS(log, "VCPKG_LIBRARY_LINKAGE static");
}

TEST(CliVcpkg, without_a_toolchain_vcpkg_picks_its_own_triplet)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_cross_app(td.path, w.cc, host_target());

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 1024);
	ASSERT_NULL(strstr(vcpkg_log(&a, &v), "--triplet"));
	ASSERT_NULL(strstr(vcpkg_log(&a, &v), "--overlay-triplets"));
}

TEST(CliVcpkg, the_triplet_names_the_targets_cpu_and_system)
{
	if (!have_pkg_config()) {
		return;
	}
	static const struct {
		const char *target, *arch, *system, *extra;
	} cases[] = {
		{"aarch64-linux-gnu", "arm64", "Linux", NULL},
		{"x86_64-apple-darwin", "x64", "Darwin", "VCPKG_OSX_ARCHITECTURES x86_64"},
		{"arm64-apple-darwin", "arm64", "Darwin", "VCPKG_OSX_ARCHITECTURES arm64"},
		{"x86_64-w64-mingw32", "x64", "MinGW", NULL},
		{"riscv64-linux-gnu", "riscv64", "Linux", NULL},
		{"i686-linux-gnu", "x86", "Linux", NULL},
	};
	for (usize i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		TMPDIR_AUTO(td);
		LoggingCc w = logging_cc(td.path);
		FakeVcpkg v = fake_vcpkg(td.path);
		write_cross_app(td.path, w.cc, cases[i].target);

		// It may fail to link for another machine: only what vcpkg was given is read here.
		CliOutput out;
		ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build --toolchain x", &out));
		arena_scratch(a, 1024);
		const char *log = vcpkg_log(&a, &v);
		ASSERT_STR_CONTAINS(log, rnstr_sprintf(&a, "VCPKG_TARGET_ARCHITECTURE %s)", cases[i].arch));
		ASSERT_STR_CONTAINS(log, rnstr_sprintf(&a, "VCPKG_CMAKE_SYSTEM_NAME %s)", cases[i].system));
		if (cases[i].extra) {
			ASSERT_STR_CONTAINS(log, cases[i].extra);
		}
	}
}

TEST(CliVcpkg, a_target_vcpkg_has_no_triplet_for_stops_the_build_naming_the_library)
{
	if (!have_pkg_config()) {
		return;
	}
	static const char *const targets[] = {"arm-none-eabi", "wasm32-unknown-emscripten"};
	for (usize i = 0; i < sizeof(targets) / sizeof(targets[0]); ++i) {
		TMPDIR_AUTO(td);
		LoggingCc w = logging_cc(td.path);
		FakeVcpkg v = fake_vcpkg(td.path);
		write_cross_app(td.path, w.cc, targets[i]);

		CliOutput out;
		ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build --toolchain x", &out));
		ASSERT_NE(out.exit_code, 0);
		ASSERT_STR_CONTAINS(out.stderr_str, "Library 'greet'");
		ASSERT_STR_CONTAINS(out.stderr_str, "no triplet");
		ASSERT_STR_CONTAINS(out.stderr_str, targets[i]);
		ASSERT_EQ(fake_vcpkg_calls(&v), 0);
	}
}

TEST(CliVcpkg, a_toolchain_without_a_target_has_no_triplet_either)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Toolchain x = { .cc = \"cc\" };\nLibrary greet = vcpkg(\"greet\");");

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build --toolchain x", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "no triplet for the Toolchain's target '(none)'");
	ASSERT_EQ(fake_vcpkg_calls(&v), 0);
}

TEST(CliVcpkg, each_toolchain_installs_once_and_clean_toolchain_removes_only_its_own)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	arena_scratch(a, 2048);
	write_app(
		td.path, w.cc,
		rnstr_sprintf(
			&a,
			"Toolchain x = { .cc = \"%s\", .target = \"%s\" };\n"
			"Toolchain y = { .cc = \"%s\", .target = \"%s\", .cflags = { \"-O1\" } };\n"
			"Library greet = vcpkg(\"greet\");",
			w.cc, host_target(), w.cc, host_target()
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build", &out));
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build --toolchain x", &out));
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build --toolchain x", &out));
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build --toolchain y", &out));
	ASSERT_EQ(fake_vcpkg_calls(&v), 3); // none, x and y; the second x reuses its install
	ASSERT_EQ(kept_installs(td.path), 3);

	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "clean --toolchain x", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(kept_installs(td.path), 2);
}

TEST(CliVcpkg, a_vcpkg_library_with_its_own_sources_is_an_error)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\", .sources = { \"greet.c\" });");

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "takes no .sources");
	ASSERT_EQ(fake_vcpkg_calls(&v), 0);
}

// Counts the words equal to `word` in each logged call and returns the most in one call.
static usize most_in_a_call(const char *log, const char *word)
{
	usize most = 0, here = 0, len = strlen(word);
	for (const char *p = log; *p; ++p) {
		here += strncmp(p, word, len) == 0 && (p == log || p[-1] == ' ') &&
				(p[len] == ' ' || p[len] == '\n' || p[len] == '\0');
		if (*p == '\n') {
			most = here > most ? here : most;
			here = 0;
		}
	}
	return here > most ? here : most;
}

static char *read_text(Arena *a, const char *path)
{
	char *text = NULL;
	Result r = fs_read_file(a, path, &text);
	result_free(&r);
	return r.ok ? text : "";
}

TEST(CliVcpkg, tests_sharing_a_library_do_not_add_its_flags_twice)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library greet = vcpkg(\"greet\");\n"
			"Test ta = { .sources = { \"ta/*.c\" }, .deps = { &greet } };\n"
			"Test tb = { .sources = { \"tb/*.c\" }, .deps = { &greet } };\n"
			"Project P = { .cc = \"%s\", .targets = { &greet }, .tests = { &ta, &tb } };\n",
			w.cc
		)
	);
	write_test_file(
		td.path, "ta/a.c",
		"#include <nour/test.h>\n#include <greet.h>\nTEST(a, greet) { ASSERT_EQ(greet(), 7); }\n"
	);
	write_test_file(
		td.path, "tb/b.c",
		"#include <nour/test.h>\n#include <greet.h>\nTEST(b, greet) { ASSERT_EQ(greet(), 7); }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  2 total");
	// The stand-in's .pc names -pthread once; each link carries it once, however many Tests ask.
	const char *log = read_text(&a, w.log);
	ASSERT_STR_CONTAINS(log, "-pthread");
	ASSERT_EQ(most_in_a_call(log, "-pthread"), 1);
}

TEST(CliVcpkg, pkg_config_may_carry_arguments)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");

	setenv("PKG_CONFIG", "pkg-config --silence-errors", 1);
	CliOutput out;
	bool ran = run_cli_env(td.path, "PATH", v.path, "run", &out);
	unsetenv("PKG_CONFIG");
	ASSERT_TRUE(ran);
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "greet=7");
}

TEST(CliVcpkg, a_pkg_config_path_of_the_users_does_not_win_over_the_install)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");
	// A module of the same name elsewhere, that would not link.
	write_test_file(
		td.path, "other/greet.pc",
		"Name: greet\nDescription: not the install's\nVersion: 9\nLibs: -lnot_greet\n"
	);
	arena_scratch(a, 1024);
	setenv("PKG_CONFIG_PATH", rnstr_path(&a, td.path, "other", NULL), 1);
	CliOutput out;
	bool ran = run_cli_env(td.path, "PATH", v.path, "run", &out);
	unsetenv("PKG_CONFIG_PATH");
	ASSERT_TRUE(ran);
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "greet=7");
}

TEST(CliVcpkg, a_wrong_module_name_does_not_cost_the_install_again)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\", .pc = \"hello\");");
	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);

	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\", .pc = \"greet\");");
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "greet=7");
	ASSERT_EQ(fake_vcpkg_calls(&v), 1);
}

TEST(CliVcpkg, a_profile_does_not_install_again)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");
	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build --release", &out));
	ASSERT_EQ(out.exit_code, 0);
	// vcpkg is told nothing of the profile, so one install serves both.
	ASSERT_EQ(fake_vcpkg_calls(&v), 1);
	ASSERT_EQ(kept_installs(td.path), 1);
}

TEST(CliVcpkg, a_different_vcpkg_checkout_installs_again)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");
	// A vcpkg root with a Git checkout whose commit we can move, as `git pull` does.
	char root[600];
	snprintf(root, sizeof(root), "%s/vroot", td.path);
	write_test_file(root, ".git/HEAD", "ref: refs/heads/master\n");
	write_test_file(root, ".git/refs/heads/master", "1111111111111111111111111111111111111111\n");
	setenv("VCPKG_ROOT", root, 1);
	CliOutput out;
	bool first = run_cli_env(td.path, "PATH", v.path, "build", &out);
	bool again = first && out.exit_code == 0 && run_cli_env(td.path, "PATH", v.path, "build", &out);
	usize after_two = fake_vcpkg_calls(&v);
	write_test_file(root, ".git/refs/heads/master", "2222222222222222222222222222222222222222\n");
	bool moved = run_cli_env(td.path, "PATH", v.path, "build", &out);
	unsetenv("VCPKG_ROOT");
	ASSERT_TRUE(first);
	ASSERT_TRUE(again);
	ASSERT_EQ(after_two, 1);
	ASSERT_TRUE(moved);
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(fake_vcpkg_calls(&v), 2);
}

TEST(CliVcpkg, gc_removes_installs_no_build_uses_any_more)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");
	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\", .features = { \"loud\" });");
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(kept_installs(td.path), 2);

	ASSERT_TRUE(run_cli(td.path, "gc", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(kept_installs(td.path), 1);
}

// Runs `build`, then the program, with the stand-in writing the modules `modules` names.
static void run_with_modules(
	const char *dir, const FakeVcpkg *v, const char *modules, const char *cmd, CliOutput *out
) {
	setenv("NOUR_TEST_VCPKG_MODULE", modules, 1);
	bool ran = run_cli_env(dir, "PATH", v->path, cmd, out);
	unsetenv("NOUR_TEST_VCPKG_MODULE");
	ASSERT_TRUE(ran);
}

TEST(CliVcpkg, a_module_named_a_little_differently_is_found_without_naming_it)
{
	if (!have_pkg_config()) {
		return;
	}
	// libuv installs `libuv-static`, libjpeg-turbo `libjpeg`, curl `libcurl`: all hold one name
	// in the other, and are the only module that does.
	static const char *const modules[] = {"greet-static", "libgreet", "greet2"};
	for (usize i = 0; i < sizeof(modules) / sizeof(modules[0]); ++i) {
		TMPDIR_AUTO(td);
		LoggingCc w = logging_cc(td.path);
		FakeVcpkg v = fake_vcpkg(td.path);
		write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");
		CliOutput out;
		run_with_modules(td.path, &v, modules[i], "run", &out);
		ASSERT_EQ(out.exit_code, 0);
		ASSERT_STR_CONTAINS(out.stdout_str, "greet=7");
	}
}

TEST(CliVcpkg, an_ambiguous_module_is_an_error_listing_the_choices)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");
	CliOutput out;
	run_with_modules(td.path, &v, "greet-static greet-shared", "build", &out);
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "no pkg-config module 'greet'");
	ASSERT_STR_CONTAINS(out.stderr_str, "greet-static");
	ASSERT_STR_CONTAINS(out.stderr_str, "greet-shared");

	// Naming one settles it.
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\", .pc = \"greet-shared\");");
	run_with_modules(td.path, &v, "greet-static greet-shared", "run", &out);
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "greet=7");
	ASSERT_EQ(fake_vcpkg_calls(&v), 1);
}

TEST(CliVcpkg, a_package_with_no_pc_file_links_from_its_lib_folder)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");
	CliOutput out;
	run_with_modules(td.path, &v, "", "run", &out); // lua installs no .pc at all
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "greet=7");
}

TEST(CliVcpkg, a_module_asking_for_gnus_dash_l_colon_file_still_links)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(td.path, w.cc, "Library greet = vcpkg(\"greet\");");
	// vcpkg's libuv-static says `-l:libuv.a`, which macOS's linker does not read.
	setenv("NOUR_TEST_VCPKG_LIBS", "-l:libgreet.a", 1);
	CliOutput out;
	bool ran = run_cli_env(td.path, "PATH", v.path, "run", &out);
	unsetenv("NOUR_TEST_VCPKG_LIBS");
	ASSERT_TRUE(ran);
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "greet=7");
}
