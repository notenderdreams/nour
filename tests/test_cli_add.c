#include "support.h"
#include "arena.h"
#include "fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* `nour add`, through the built CLI. Every repository is a local bare one. */

static void repo_file(const char *dir, const char *name, const char *relpath, const char *content)
{
	arena_scratch(a, 1024);
	write_test_file(rnstr_path(&a, dir, "remote", name, NULL), relpath, content);
}

// A repository `name` exporting a Library for each of `exports`; each returns `value`.
static void publish_lib(
	const char *dir, const char *name, const char *const *exports, i32 value, const char *tag,
	char *url, usize cap
) {
	arena_scratch(a, 4096);
	const char *libs = "", *targets = "";
	for (const char *const *e = exports; *e; ++e) {
		libs =
			rnstr_sprintf(&a, "%sLibrary %s = {\n    .sources = { \"%s.c\" },\n};\n", libs, *e, *e);
		targets = rnstr_sprintf(&a, "%s&%s, ", targets, *e);
		repo_file(
			dir, name, rnstr_sprintf(&a, "%s.c", *e),
			rnstr_sprintf(&a, "int %s_value(void) { return %d; }\n", *e, (int)value)
		);
	}
	repo_file(
		dir, name, "project.nour",
		rnstr_sprintf(&a, "%sProject %s_p = {\n    .targets = { %s},\n};\n", libs, name, targets)
	);
	git_publish(dir, name, tag, url, cap);
}

static const char *const ONE[] = {"core", NULL};
static const char *const TWO[] = {"core", "simd", NULL};

#define APP_PLAIN "// The app.\nExecutable app = {\n    .root = \"main.c\",\n};\n"

// A project with an Executable `app`, which prints nothing and returns `main_c`'s result.
static void write_project(const char *dir, const char *cc)
{
	arena_scratch(a, 1024);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a, APP_PLAIN "Project P = {\n    .cc = \"%s\",\n    .targets = { &app },\n};\n", cc
		)
	);
	write_test_file(dir, "main.c", "int main(void) { return 0; }\n");
}

static const char *text_of(Arena *a, const char *dir, const char *file)
{
	char *text = NULL;
	Result r = fs_read_file(a, rnstr_path(a, dir, file, NULL), &text);
	result_free(&r);
	return r.ok ? text : "";
}

static bool add(const char *dir, const char *args, CliOutput *out)
{
	arena_scratch(a, 2048);
	return run_cli(dir, rnstr_sprintf(&a, "add %s", args), out);
}

TEST(CliAdd, writes_the_newest_version_to_dependency_nour)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_lib(td.path, "foo", ONE, 9, "v1.9.0", url, sizeof(url));
	publish_lib(td.path, "foo", ONE, 10, "v1.10.0", url, sizeof(url));
	publish_lib(td.path, "foo", ONE, 2, "v1.2.0", url, sizeof(url));
	write_project(td.path, w.cc);

	CliOutput out;
	ASSERT_TRUE(add(td.path, url, &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "&core");

	arena_scratch(a, 4096);
	const char *deps = text_of(&a, td.path, "dependency.nour");
	ASSERT_STR_CONTAINS(deps, "Git foo = git(");
	ASSERT_STR_CONTAINS(deps, "\"v1.10.0\");");
	ASSERT_STR_CONTAINS(deps, "Library core = import(foo, \"core\");");
	const char *project = text_of(&a, td.path, "project.nour");
	ASSERT_STR_CONTAINS(project, "#include \"dependency.nour\"\n\n// The app.");

	// The user's one edit: using it.
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"#include \"dependency.nour\"\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &core },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &app },\n};\n",
			w.cc
		)
	);
	write_test_file(
		td.path, "main.c", "int core_value(void);\nint main(void) { return core_value() != 10; }\n"
	);
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
}

// Both files as they were, so a refused add can be shown to change nothing.
#define EXPECT_UNCHANGED(before_project, before_deps)                        \
	do {                                                                     \
		ASSERT_STR_EQ(text_of(&a, td.path, "project.nour"), before_project); \
		ASSERT_STR_EQ(text_of(&a, td.path, "dependency.nour"), before_deps); \
	} while (0)

TEST(CliAdd, adding_again_says_so_and_changes_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_lib(td.path, "foo", ONE, 1, "v1.0.0", url, sizeof(url));
	write_project(td.path, w.cc);

	CliOutput out;
	ASSERT_TRUE(add(td.path, url, &out));
	arena_scratch(a, 4096);
	const char *project = text_of(&a, td.path, "project.nour");
	const char *deps = text_of(&a, td.path, "dependency.nour");

	ASSERT_TRUE(add(td.path, url, &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "core is already added");
	EXPECT_UNCHANGED(project, deps);
}

TEST(CliAdd, several_exports_must_be_named_and_a_second_one_reuses_the_git)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_lib(td.path, "foo", TWO, 1, "v1.0.0", url, sizeof(url));
	write_project(td.path, w.cc);
	arena_scratch(a, 4096);
	const char *project = text_of(&a, td.path, "project.nour");

	CliOutput out;
	ASSERT_TRUE(add(td.path, url, &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "exports core, simd");
	EXPECT_UNCHANGED(project, "");

	ASSERT_TRUE(add(td.path, rnstr_sprintf(&a, "%s core", url), &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(add(td.path, rnstr_sprintf(&a, "%s simd", url), &out));
	ASSERT_EQ(out.exit_code, 0);
	const char *deps = text_of(&a, td.path, "dependency.nour");
	ASSERT_STR_CONTAINS(deps, "Library simd = import(foo, \"simd\");");
	ASSERT_NULL(strstr(strstr(deps, "Git ") + 1, "Git "));

	ASSERT_TRUE(add(td.path, rnstr_sprintf(&a, "%s nope", url), &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "exports no Library 'nope'");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliAdd, another_rev_of_a_declared_repository_is_refused)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_lib(td.path, "foo", ONE, 1, "v1.0.0", url, sizeof(url));
	publish_lib(td.path, "foo", ONE, 2, "v2.0.0", url, sizeof(url));
	write_project(td.path, w.cc);

	CliOutput out;
	arena_scratch(a, 4096);
	ASSERT_TRUE(add(td.path, rnstr_sprintf(&a, "%s --rev v1.0.0", url), &out));
	ASSERT_EQ(out.exit_code, 0);
	const char *project = text_of(&a, td.path, "project.nour");
	const char *deps = text_of(&a, td.path, "dependency.nour");
	ASSERT_STR_CONTAINS(deps, "\"v1.0.0\");");

	ASSERT_TRUE(add(td.path, rnstr_sprintf(&a, "%s --rev v2.0.0", url), &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "already declared at 'v1.0.0' by Git 'foo'");
	EXPECT_UNCHANGED(project, deps);
}

TEST(CliAdd, a_repository_without_a_manifest_gets_a_starter_and_changes_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_project(td.path, w.cc);
	arena_scratch(a, 4096);
	const char *project = text_of(&a, td.path, "project.nour");

	CliOutput out;
	ASSERT_TRUE(add(td.path, url, &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Library hello_lib = { .from = &hello");
	EXPECT_UNCHANGED(project, "");
}

TEST(CliAdd, taken_names_are_worked_around)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	// The export is named like the repository, and `app` like our Executable.
	static const char *const NAMES[] = {"foo", "app", NULL};
	publish_lib(td.path, "foo", NAMES, 1, "v1.0.0", url, sizeof(url));
	write_project(td.path, w.cc);

	CliOutput out;
	arena_scratch(a, 4096);
	ASSERT_TRUE(add(td.path, rnstr_sprintf(&a, "%s foo app", url), &out));
	ASSERT_EQ(out.exit_code, 0);
	const char *deps = text_of(&a, td.path, "dependency.nour");
	ASSERT_STR_CONTAINS(deps, "Git foo_repo = git(");
	ASSERT_STR_CONTAINS(deps, "Library foo = import(foo_repo, \"foo\");");
	ASSERT_STR_CONTAINS(deps, "Library foo_app = import(foo_repo, \"app\");");
}

TEST(CliAdd, lines_that_do_not_compile_are_taken_back)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_lib(td.path, "foo", ONE, 1, "v1.0.0", url, sizeof(url));
	arena_scratch(a, 4096);
	// A Module is in no list `nour add` can see, so its name collides.
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"// Header.\n\nModule core = {\n    .sources = { \"x.c\" },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n};\n",
			w.cc
		)
	);
	const char *project = text_of(&a, td.path, "project.nour");

	CliOutput out;
	ASSERT_TRUE(add(td.path, url, &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "nothing was changed");
	EXPECT_UNCHANGED(project, "");
}

TEST(CliAdd, owner_slash_name_is_github_and_no_tags_means_the_default_branch)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_lib(td.path, "foo", ONE, 1, "scratch", url, sizeof(url)); // not a version tag
	write_project(td.path, w.cc);
	arena_scratch(a, 4096);
	// git rewrites the GitHub url to the local repository.
	ASSERT_TRUE(run_sh("cd '%s' && mkdir -p hub/x && cp -R remote/foo.git hub/x/foo.git", td.path));
	setenv("GIT_CONFIG_COUNT", "1", 1);
	setenv("GIT_CONFIG_KEY_0", rnstr_sprintf(&a, "url.file://%s/hub/.insteadOf", td.path), 1);
	setenv("GIT_CONFIG_VALUE_0", "https://github.com/", 1);

	CliOutput out;
	bool ran = add(td.path, "x/foo", &out);
	unsetenv("GIT_CONFIG_COUNT");
	unsetenv("GIT_CONFIG_KEY_0");
	unsetenv("GIT_CONFIG_VALUE_0");
	ASSERT_TRUE(ran);
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(
		text_of(&a, td.path, "dependency.nour"), "Git foo = github(\"x/foo\", \"main\");"
	);
}

TEST(CliAdd, a_value_that_would_break_out_of_a_string_is_refused)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	write_project(td.path, w.cc);

	CliOutput out;
	ASSERT_TRUE(add(td.path, "x/foo --rev 'v1\"); int x = (\"'", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "cannot go in a manifest");
}

TEST(CliAdd, a_repository_already_built_with_through_another_keeps_its_rev)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char base[700], mid[700];
	publish_lib(td.path, "base", ONE, 1, "v1.0.0", base, sizeof(base));
	arena_scratch(a, 4096);
	repo_file(
		td.path, "mid", "project.nour",
		rnstr_sprintf(
			&a,
			"Git b = git(\"%s\", \"v1.0.0\");\nLibrary core = import(b, \"core\");\n"
			"Library api = {\n    .sources = { \"api.c\" },\n    .deps = { &core },\n};\n"
			"Project mid_p = {\n    .targets = { &api },\n};\n",
			base
		)
	);
	repo_file(td.path, "mid", "api.c", "int api(void) { return 0; }\n");
	git_publish(td.path, "mid", "v1.0.0", mid, sizeof(mid));
	publish_lib(td.path, "base", ONE, 2, "v2.0.0", base, sizeof(base));
	write_project(td.path, w.cc);

	CliOutput out;
	ASSERT_TRUE(add(td.path, rnstr_sprintf(&a, "%s api", mid), &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);

	ASSERT_TRUE(add(td.path, base, &out));
	ASSERT_EQ(out.exit_code, 0);
	const char *deps = text_of(&a, td.path, "dependency.nour");
	ASSERT_STR_CONTAINS(deps, "Git base = git(");
	ASSERT_NULL(strstr(deps, "v2.0.0"));
}

// Takes the remote away, so that anything fetched afterwards fails.
static bool hide_remote(const char *dir)
{
	return run_sh("cd '%s' && mv remote gone", dir);
}

TEST(CliAdd, the_build_after_an_add_fetches_nothing_again)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_lib(td.path, "foo", ONE, 1, "v1.0.0", url, sizeof(url));
	write_project(td.path, w.cc);

	CliOutput out;
	ASSERT_TRUE(add(td.path, url, &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 4096);
	ASSERT_STR_CONTAINS(lock_text(&a, td.path), "foo ");

	ASSERT_TRUE(hide_remote(td.path));
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_NULL(strstr(out.stdout_str, "fetch foo"));
}

TEST(CliAdd, naming_an_export_after_seeing_the_list_fetches_nothing_again)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_lib(td.path, "foo", TWO, 1, "v1.0.0", url, sizeof(url));
	write_project(td.path, w.cc);

	CliOutput out;
	ASSERT_TRUE(add(td.path, url, &out));
	ASSERT_NE(out.exit_code, 0);

	ASSERT_TRUE(hide_remote(td.path));
	arena_scratch(a, 2048);
	ASSERT_TRUE(add(td.path, rnstr_sprintf(&a, "%s core", url), &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
}
