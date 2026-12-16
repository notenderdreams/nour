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

// The installs vcpkg has made, by key: the entries of .nour/vcpkg other than `live/`.
static usize kept_installs(const char *dir)
{
	arena_scratch(a, 2048);
	const char **names = NULL;
	usize count = 0;
	Result r = fs_list_dir(&a, rnstr_path(&a, dir, ".nour/vcpkg", NULL), &names, &count);
	result_free(&r);
	usize kept = 0;
	for (usize i = 0; r.ok && i < count; ++i) {
		kept += strcmp(names[i], "live") != 0;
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
	ASSERT_STR_CONTAINS(log, rnstr_sprintf(&a, "--downloads-root=%s", under));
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
		bin, (const char *const[]){"sh", "cat", "cc", "ar", "mkdir", "rm", "pkg-config", NULL}
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", bin, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Library 'greet' is installed with vcpkg");
	ASSERT_STR_CONTAINS(out.stderr_str, "not on your PATH");
}

TEST(CliVcpkg, a_toolchain_stops_the_build_naming_the_library)
{
	if (!have_pkg_config()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	FakeVcpkg v = fake_vcpkg(td.path);
	write_app(
		td.path, w.cc, "Toolchain host = { .cc = \"cc\" };\nLibrary greet = vcpkg(\"greet\");"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli_env(td.path, "PATH", v.path, "build --toolchain host", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Library 'greet'");
	ASSERT_STR_CONTAINS(out.stderr_str, "cannot be built for a Toolchain");
	ASSERT_EQ(fake_vcpkg_calls(&v), 0);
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
