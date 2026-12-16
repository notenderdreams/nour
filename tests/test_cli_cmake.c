#include "test.h"
#include "arena.h"
#include "fs.h"
#include "support.h"
#include "utils.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

/* `cmake()` Libraries from the outside: a project whose Git is a local bare
 * repository of a tiny CMake project. The tests need a real `cmake` and end
 * early where there is none; CI installs it. */

static bool have_cmake(void)
{
	arena_scratch(a, 1024);
	return fs_find_program(&a, "cmake") != NULL;
}

// A CMake project installing libgreet.a and greet.h, loud when GREET_LOUD is ON.
static void git_greet(const char *dir, const char *cmakelists, char *url, usize cap)
{
	arena_scratch(a, 4096);
	const char *work = rnstr_path(&a, dir, "remote", "greet", NULL);
	write_test_file(work, "CMakeLists.txt", cmakelists);
	write_test_file(work, "greet.h", "const char *greet(void);\n");
	write_test_file(
		work, "greet.c",
		"#include \"greet.h\"\n"
		"const char *greet(void)\n{\n#ifdef LOUD\n\treturn \"HELLO\";\n#else\n"
		"\treturn \"hello\";\n#endif\n}\n"
	);
	git_publish(dir, "greet", "v1", url, cap);
}

static const char *const GREET_CMAKELISTS =
	"cmake_minimum_required(VERSION 3.10)\n"
	"project(greet C)\n"
	"option(GREET_LOUD \"loud\" OFF)\n"
	"add_library(greet greet.c)\n"
	"if(GREET_LOUD)\n  target_compile_definitions(greet PRIVATE LOUD=1)\nendif()\n"
	"install(TARGETS greet ARCHIVE DESTINATION lib)\n"
	"install(FILES greet.h DESTINATION include)\n";

static void write_app(const char *dir, const char *cc, const char *url, const char *greet_decl)
{
	arena_scratch(a, 4096);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Git greet_git = git(\"%s\", \"v1\");\n%s\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &greet },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &greet, &app },\n};\n",
			url, greet_decl, cc
		)
	);
	write_test_file(
		dir, "main.c",
		"#include <stdio.h>\n#include <greet.h>\n"
		"int main(void) { puts(greet()); return 0; }\n"
	);
}

// The installs CMake has kept, by key: the entries of .nour/cmake other than `live/`.
static usize installs(Arena *a, const char *dir, const char ***out)
{
	const char **names = NULL;
	usize count = 0;
	Result r = fs_list_dir(a, rnstr_path(a, dir, ".nour/cmake", NULL), &names, &count);
	result_free(&r);
	usize kept = 0;
	for (usize i = 0; r.ok && i < count; ++i) {
		if (strcmp(names[i], "live") != 0) {
			names[kept++] = names[i];
		}
	}
	if (out) {
		*out = names;
	}
	return kept;
}

static usize kept_builds(const char *dir)
{
	arena_scratch(a, 1024);
	return installs(&a, dir, NULL);
}

TEST(CliCmake, a_cmake_library_builds_links_and_runs)
{
	if (!have_cmake()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_greet(td.path, GREET_CMAKELISTS, url, sizeof(url));
	write_app(td.path, w.cc, url, "Library greet = cmake(greet_git, \"greet\");");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello");
	ASSERT_EQ(kept_builds(td.path), 1);
}

TEST(CliCmake, options_reach_cmake_across_lines_and_comments)
{
	if (!have_cmake()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_greet(td.path, GREET_CMAKELISTS, url, sizeof(url));
	write_app(
		td.path, w.cc, url,
		"Library greet = cmake(greet_git, \"greet\",\n"
		"    // loud, so the build shows the option arrived\n"
		"    .options = { \"-DGREET_LOUD=ON\" },\n"
		"    .ldflags = {},\n"
		");"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "HELLO");
}

TEST(CliCmake, a_second_build_does_not_run_cmake_again)
{
	if (!have_cmake()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_greet(td.path, GREET_CMAKELISTS, url, sizeof(url));
	write_app(td.path, w.cc, url, "Library greet = cmake(greet_git, \"greet\");");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	// CMake's build tree is gone, so a rerun would recreate it.
	arena_scratch(a, 2048);
	const char **names = NULL;
	usize count = installs(&a, td.path, &names);
	ASSERT_EQ(count, 1);
	const char *build = rnstr_path(&a, td.path, ".nour/cmake", names[0], "build", NULL);
	ASSERT_RESULT_OK(fs_remove_dir(build));

	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_FALSE(fs_dir_exists(build));
}

TEST(CliCmake, changing_the_options_builds_again_under_a_new_key)
{
	if (!have_cmake()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_greet(td.path, GREET_CMAKELISTS, url, sizeof(url));
	write_app(td.path, w.cc, url, "Library greet = cmake(greet_git, \"greet\");");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "hello");

	write_app(
		td.path, w.cc, url,
		"Library greet = cmake(greet_git, \"greet\", .options = { \"-DGREET_LOUD=ON\" });"
	);
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "HELLO");
	ASSERT_EQ(kept_builds(td.path), 2);
}

TEST(CliCmake, a_wrong_library_name_lists_what_was_installed)
{
	if (!have_cmake()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_greet(td.path, GREET_CMAKELISTS, url, sizeof(url));
	write_app(td.path, w.cc, url, "Library greet = cmake(greet_git, \"greeting\");");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "greeting");
	ASSERT_STR_CONTAINS(out.stderr_str, "lib/libgreet.a");
}

TEST(CliCmake, a_failing_cmake_shows_its_output_and_names_the_library)
{
	if (!have_cmake()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_greet(td.path, "this is not a CMakeLists\n", url, sizeof(url));
	write_app(td.path, w.cc, url, "Library greet = cmake(greet_git, \"greet\");");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Library 'greet'");
	ASSERT_STR_CONTAINS(out.stderr_str, "configure failed");
}

TEST(CliCmake, a_cmake_library_with_its_own_sources_is_an_error)
{
	if (!have_cmake()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_greet(td.path, GREET_CMAKELISTS, url, sizeof(url));
	write_app(
		td.path, w.cc, url,
		"Library greet = cmake(greet_git, \"greet\", .sources = { \"greet.c\" });"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "takes no .sources");
}

TEST(CliCmake, a_toolchain_reaches_cmake_as_a_well_formed_file)
{
	if (!have_cmake()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_greet(td.path, GREET_CMAKELISTS, url, sizeof(url));
	write_app(
		td.path, w.cc, url,
		"Toolchain host = { .cc = \"cc\", .cflags = { \"-DFROM_TOOLCHAIN\", \"-O1\" } };\n"
		"Library greet = cmake(greet_git, \"greet\");"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --toolchain host", &out));
	ASSERT_EQ(out.exit_code, 0);

	arena_scratch(a, 2048);
	const char **names = NULL;
	usize count = installs(&a, td.path, &names);
	ASSERT_EQ(count, 1);
	char *file = NULL;
	ASSERT_RESULT_OK(fs_read_file(
		&a, rnstr_path(&a, td.path, ".nour/cmake", names[0], "toolchain.cmake", NULL), &file
	));
	ASSERT_STR_CONTAINS(file, "set(CMAKE_C_COMPILER \"cc\")\n");
	ASSERT_STR_CONTAINS(file, "set(CMAKE_C_FLAGS_INIT \"-DFROM_TOOLCHAIN -O1\")\n");
}

TEST(CliCmake, clean_toolchain_removes_that_toolchains_installs_only)
{
	if (!have_cmake()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_greet(td.path, GREET_CMAKELISTS, url, sizeof(url));
	write_app(
		td.path, w.cc, url,
		"Toolchain host = { .cc = \"cc\" };\n"
		"Library greet = cmake(greet_git, \"greet\");"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "build --toolchain host", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(kept_builds(td.path), 2);

	ASSERT_TRUE(run_cli(td.path, "clean --toolchain host", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(kept_builds(td.path), 1);
}

TEST(CliCmake, gc_removes_installs_no_build_uses_any_more)
{
	if (!have_cmake()) {
		return;
	}
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_greet(td.path, GREET_CMAKELISTS, url, sizeof(url));
	write_app(td.path, w.cc, url, "Library greet = cmake(greet_git, \"greet\");");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);

	// Nothing is stale while the one build is the latest.
	ASSERT_TRUE(run_cli(td.path, "gc", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(kept_builds(td.path), 1);

	write_app(
		td.path, w.cc, url,
		"Library greet = cmake(greet_git, \"greet\", .options = { \"-DGREET_LOUD=ON\" });"
	);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(kept_builds(td.path), 2);

	ASSERT_TRUE(run_cli(td.path, "gc", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Removed");
	ASSERT_EQ(kept_builds(td.path), 1);

	// What stayed is the install the build uses: it runs without CMake again.
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "HELLO");
}
