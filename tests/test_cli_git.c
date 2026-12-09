#include "test.h"
#include "arena.h"
#include "fs.h"
#include "support.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Git dependencies from the outside: `nour build` on a temporary project whose
 * Git is a local bare repository, so no test needs the network. */

TEST(CliGit, library_from_a_git_builds_into_the_app)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=7");
	ASSERT_STR_CONTAINS(out.stdout_str, "fetch hello");
	ASSERT_TRUE(every_call_has(&w, true, ".nour/deps/hello/include"));

	arena_scratch(a, 1024);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, ".nour/deps/hello/src/hello.c", NULL)));
}

TEST(CliGit, a_second_build_fetches_and_compiles_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);

	remove(w.log);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_NULL(strstr(out.stdout_str, "fetch hello"));
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliGit, two_libraries_from_one_git_fetch_it_once)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git hello = git(\"%s\", \"v7\");\n"
			"Library headers = {\n    .from = &hello,\n    .public_includes = { \"include\" },\n};\n"
			"Library code = {\n    .from = &hello,\n    .sources = { \"src/*.c\" },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &headers, &code },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &headers, &code, &app },\n};\n",
			url, w.cc
		)
	);
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\n#include <hello.h>\n"
		"int main(void) { printf(\"hello=%d\\n\", hello()); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=7");
	const char *first = strstr(out.stdout_str, "fetch hello");
	ASSERT_NOT_NULL(first);
	ASSERT_NULL(strstr(first + 1, "fetch hello"));
}

TEST(CliGit, a_bad_url_fails_before_any_compile_naming_the_git)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 1024);
	write_git_app(td.path, w.cc, rnstr_sprintf(&a, "file://%s/remote/nope.git", td.path), "main");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Git 'hello'");
	ASSERT_STR_CONTAINS(out.stderr_str, "nope.git");
	// A failed fetch leaves nothing a later build would take for a checkout.
	ASSERT_FALSE(fs_dir_exists(rnstr_path(&a, td.path, ".nour/deps/hello", NULL)));
}

TEST(CliGit, a_typo_in_from_is_a_manifest_error)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");
	arena_scratch(a, 4096);
	char *text = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, rnstr_path(&a, td.path, "project.nour", NULL), &text));
	char *at = strstr(text, "&hello,");
	ASSERT_NOT_NULL(at);
	memcpy(at, "&hellp,", 7);
	write_test_file(td.path, "project.nour", text);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "hellp");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliGit, github_and_a_git_declared_below_its_library_compile)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Library fmt_lib = {\n    .from = &fmt,\n    .public_includes = { \"include\" },\n};\n"
		"Git fmt = github(\"fmtlib/fmt\", \"11.0.2\");\n"
		"Project P = {\n    .targets = { &fmt_lib },\n};\n"
	);

	// Lists actions: loads the manifest without building, so nothing is fetched.
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "actions", &out));
	ASSERT_EQ(out.exit_code, 0);
}
