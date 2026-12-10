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

TEST(CliGit, a_url_with_a_space_or_a_rev_like_an_option_is_rejected)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));

	CliOutput out;
	write_git_app(td.path, w.cc, "file:///my repos/hello.git", "main");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "url 'file:///my repos/hello.git' must not");

	write_git_app(td.path, w.cc, url, "--upload-pack=touch");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "rev '--upload-pack=touch' must not");
	ASSERT_EQ(cc_calls(&w).compiles, 0);
}

TEST(CliGit, mods_on_a_library_from_a_git_is_an_error)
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
			"Git hello = git(\"%s\", \"main\");\n"
			"Module extra = {\n    .sources = { \"src/*.c\" },\n};\n"
			"Library hello_lib = {\n    .from = &hello,\n    .mods = { &extra },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &hello_lib },\n};\n",
			url, w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Library 'hello_lib': .mods cannot be used with .from");
}

TEST(CliGit, a_failed_fetch_still_locks_the_gits_fetched_before_it)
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
			"Git good = git(\"%s\", \"main\");\n"
			"Git bad = git(\"file://%s/remote/nope.git\", \"main\");\n"
			"Library good_lib = {\n    .from = &good,\n    .sources = { \"src/*.c\" },\n};\n"
			"Library bad_lib = {\n    .from = &bad,\n    .sources = { \"src/*.c\" },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &good_lib, &bad_lib },\n};\n",
			url, td.path, w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	char *lock = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, rnstr_path(&a, td.path, "nour.lock", NULL), &lock));
	ASSERT_STR_CONTAINS(lock, "good ");
	ASSERT_NULL(strstr(lock, "bad "));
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

// The commit `ref` names in the test's remote, or "" when git cannot say.
static const char *remote_commit(Arena *a, const char *dir, const char *ref)
{
	char cmd[1024];
	snprintf(cmd, sizeof(cmd), "git -C '%s/remote/hello.git' rev-parse '%s'", dir, ref);
	FILE *p = popen(cmd, "r");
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

static const char *lock_text(Arena *a, const char *dir)
{
	char *text = NULL;
	Result r = fs_read_file(a, rnstr_path(a, dir, "nour.lock", NULL), &text);
	result_free(&r);
	return r.ok ? text : "";
}

TEST(CliGit, the_first_build_writes_the_commit_to_the_lock)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 4096);
	const char *line =
		rnstr_sprintf(&a, "hello %s main %s\n", url, remote_commit(&a, td.path, "main"));
	ASSERT_STR_CONTAINS(lock_text(&a, td.path), line);
}

TEST(CliGit, with_the_checkout_at_the_locked_commit_no_remote_is_needed)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_sh("rm -rf '%s/remote'", td.path));
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=7");
}

TEST(CliGit, a_new_commit_on_the_branch_is_not_used_until_the_lock_moves)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	git_hello(td.path, 8, url, sizeof(url));
	// Without a checkout, the fetch must go by the lock, not the branch.
	ASSERT_TRUE(run_sh("rm -rf '%s/.nour/deps'", td.path));
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "fetch hello");
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=7");
}

TEST(CliGit, changing_the_rev_fetches_it_and_rewrites_the_lock)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	git_hello(td.path, 8, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "v7");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=7");

	write_git_app(td.path, w.cc, url, "v8");
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=8");
	arena_scratch(a, 4096);
	const char *lock = lock_text(&a, td.path);
	ASSERT_STR_CONTAINS(lock, rnstr_sprintf(&a, " v8 %s\n", remote_commit(&a, td.path, "v8")));
	ASSERT_NULL(strstr(lock, " v7 "));
}

TEST(CliGit, removing_a_git_drops_its_lock_line)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Executable app = {\n    .root = \"main.c\",\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &app },\n};\n",
			w.cc
		)
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_NULL(strstr(lock_text(&a, td.path), "hello"));
}

TEST(CliGit, update_moves_the_lock_and_the_next_build_uses_it)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	git_hello(td.path, 8, url, sizeof(url));
	ASSERT_TRUE(run_cli(td.path, "update", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 4096);
	ASSERT_STR_CONTAINS(
		lock_text(&a, td.path), rnstr_sprintf(&a, " main %s\n", remote_commit(&a, td.path, "main"))
	);

	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=8");
}

TEST(CliGit, update_with_a_name_moves_only_that_git)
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
			"Git hello = git(\"%s\", \"main\");\n"
			"Git other = git(\"%s\", \"main\");\n"
			"Library code = {\n    .from = &hello,\n    .sources = { \"src/*.c\" },\n};\n"
			"Library headers = {\n    .from = &other,\n    .public_includes = { \"include\" },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &headers, &code },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &headers, &code, &app },\n};\n",
			url, url, w.cc
		)
	);
	write_test_file(
		td.path, "main.c", "#include <hello.h>\nint main(void) { return hello() == 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	const char *first = remote_commit(&a, td.path, "main");
	git_hello(td.path, 8, url, sizeof(url));
	ASSERT_TRUE(run_cli(td.path, "update hello", &out));
	ASSERT_EQ(out.exit_code, 0);
	const char *lock = lock_text(&a, td.path);
	ASSERT_STR_CONTAINS(
		lock, rnstr_sprintf(&a, "hello %s main %s\n", url, remote_commit(&a, td.path, "main"))
	);
	ASSERT_STR_CONTAINS(lock, rnstr_sprintf(&a, "other %s main %s\n", url, first));
}

TEST(CliGit, update_with_an_unknown_name_fails_naming_the_declared_gits)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "update nope", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "'nope'");
	ASSERT_STR_CONTAINS(out.stderr_str, "hello");
}

TEST(CliGit, clean_removes_checkouts_and_keeps_the_lock)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	git_hello(td.path, 8, url, sizeof(url));
	ASSERT_TRUE(run_cli(td.path, "clean", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 4096);
	ASSERT_FALSE(fs_dir_exists(rnstr_path(&a, td.path, ".nour/deps", NULL)));
	ASSERT_STR_CONTAINS(lock_text(&a, td.path), "hello ");

	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "fetch hello");
	ASSERT_STR_CONTAINS(out.stdout_str, "hello=7");
}

TEST(CliGit, a_fetch_leaves_the_repository_in_git_dir_alone)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "main");
	// A repository of the user's, named as git names it to its own hooks.
	arena_scratch(a, 8192);
	const char *mine = rnstr_path(&a, td.path, "mine", NULL);
	const char *make_mine = rnstr_sprintf(
		&a,
		"git init -q -b main %s && "
		"git -C %s -c user.name=t -c user.email=t@t commit -q --allow-empty -m mine",
		sh_quote(&a, mine), sh_quote(&a, mine)
	);
	ASSERT_EQ(system(make_mine), 0);

	setenv("GIT_DIR", rnstr_path(&a, mine, ".git", NULL), 1);
	CliOutput out;
	bool ran = run_cli(td.path, "build", &out);
	unsetenv("GIT_DIR");
	ASSERT_TRUE(ran);
	EXPECT_EQ(out.exit_code, 0);

	const char *unmoved = rnstr_sprintf(
		&a, "test \"$(git -C %s log -1 --format=%%s%%d)\" = 'mine (HEAD -> main)'",
		sh_quote(&a, mine)
	);
	ASSERT_EQ(system(unmoved), 0);
}

TEST(CliGit, an_exe_placeholder_may_share_a_git_library_with_the_build)
{
	TMPDIR_AUTO(td);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_test_file(td.path, "gen.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git hello = git(\"%s\", \"main\");\n"
			"Library hello_lib = { .from = &hello, .sources = { \"src/*.c\" },\n"
			"    .public_includes = { \"include\" } };\n"
			"Executable gen = { .root = \"gen.c\", .deps = { &hello_lib } };\n"
			"Executable app = { .root = \"main.c\", .deps = { &hello_lib },\n"
			"    .before = { script { {exe:gen} } } };\n"
			"Project P = { .targets = { &hello_lib, &app, &gen } };\n",
			url
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
}
