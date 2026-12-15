#include "support.h"
#include "arena.h"
#include "fs.h"

#include <stdio.h>
#include <string.h>

/* Importing a Library from a repository's own project.nour, through the built
 * CLI. Every repository is a local bare one, so no test needs the network. */

// A file of the repository `name`, before it is published.
static void repo_file(const char *dir, const char *name, const char *relpath, const char *content)
{
	arena_scratch(a, 1024);
	write_test_file(rnstr_path(&a, dir, "remote", name, NULL), relpath, content);
}

/* A repository `foo`: an exported Library `core` that uses an internal `util`
 * and passes on a define. core() returns 40 + util(). */
static void publish_foo(const char *dir, char *url, usize cap)
{
	repo_file(
		dir, "foo", "project.nour",
		"Library util = {\n    .sources = { \"util/*.c\" },\n"
		"    .public_includes = { \"util\" },\n};\n"
		"Library core = {\n    .sources = { \"core/*.c\" },\n"
		"    .public_includes = { \"include\" },\n    .public_defines = { \"FOO=1\" },\n"
		"    .deps = { &util },\n};\n"
		"Project foo = {\n    .version = \"2.3.4\",\n    .targets = { &util, &core },\n"
		"    .exports = { &core },\n};\n"
	);
	repo_file(dir, "foo", "util/util.h", "int util(void);\n");
	repo_file(dir, "foo", "util/util.c", "int util(void) { return 2; }\n");
	repo_file(dir, "foo", "include/core.h", "int core(void);\n");
	repo_file(
		dir, "foo", "core/core.c",
		"#include <core.h>\n#include <util.h>\nint core(void) { return 40 + util(); }\n"
	);
	git_publish(dir, "foo", "v1", url, cap);
}

// An app that imports `export` from `url` as `dep` and prints what `main_c` says.
static void write_import_app(const char *dir, const char *cc, const char *url, const char *export)
{
	arena_scratch(a, 4096);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Git foo = git(\"%s\", \"v1\");\n"
			"Library dep = import(foo, \"%s\");\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &dep },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &dep, &app },\n};\n",
			url, export, cc
		)
	);
	write_test_file(
		dir, "main.c",
		"#include <stdio.h>\n#include <core.h>\n"
		"int main(void) { printf(\"core=%d define=%d\\n\", core(), FOO); return 0; }\n"
	);
}

TEST(CliImport, an_export_links_into_the_app_with_what_it_needs)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_foo(td.path, url, sizeof(url));
	write_import_app(td.path, w.cc, url, "core");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "core=42 define=1");
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliImport, a_second_build_needs_no_remote_and_compiles_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_foo(td.path, url, sizeof(url));
	write_import_app(td.path, w.cc, url, "core");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	usize compiles = cc_calls(&w).compiles;
	ASSERT_TRUE(run_sh("rm -rf '%s/remote'", td.path));

	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(cc_calls(&w).compiles, compiles);
}

TEST(CliImport, a_name_that_is_not_exported_lists_the_exports)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_foo(td.path, url, sizeof(url));
	write_import_app(td.path, w.cc, url, "util");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "exports no Library 'util'; it exports: core");
	ASSERT_EQ(cc_calls(&w).compiles, 0u);
}

TEST(CliImport, without_exports_every_library_can_be_imported)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	repo_file(
		td.path, "foo", "project.nour",
		"Library core = {\n    .sources = { \"core.c\" },\n    .public_includes = { \".\" },\n"
		"    .public_defines = { \"FOO=7\" },\n};\n"
		"Project foo = {\n    .targets = { &core },\n};\n"
	);
	repo_file(td.path, "foo", "core.h", "int core(void);\n");
	repo_file(td.path, "foo", "core.c", "int core(void) { return 5; }\n");
	git_publish(td.path, "foo", "v1", url, sizeof(url));
	write_import_app(td.path, w.cc, url, "core");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "core=5 define=7");
}

TEST(CliImport, a_repository_without_a_manifest_says_to_use_from)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git foo = git(\"%s\", \"v7\");\nLibrary lib = import(foo, \"core\");\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &lib },\n};\n",
			url, w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "no project.nour");
	ASSERT_STR_CONTAINS(out.stderr_str, ".from with .sources");
}

TEST(CliImport, an_imported_library_with_an_action_fails_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	repo_file(
		td.path, "foo", "project.nour",
		"Action gen = script() {\n    echo hi\n};\n"
		"Library core = {\n    .sources = { \"core.c\" },\n    .before = { &gen },\n};\n"
		"Project foo = {\n    .targets = { &core },\n};\n"
	);
	repo_file(td.path, "foo", "core.c", "int core(void) { return 5; }\n");
	git_publish(td.path, "foo", "v1", url, sizeof(url));
	write_import_app(td.path, w.cc, url, "core");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "has actions");
	ASSERT_EQ(cc_calls(&w).compiles, 0u);
}

/* ─── Every kind of Library ─── */

TEST(CliImport, subdirectory_manifests_modules_headers_standard_and_config_header_come_along)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	repo_file(
		td.path, "foo", "project.nour",
		"#include \"sub/mod.nour\"\n"
		"Library core = {\n    .sources = { \"core.c\" },\n    .public_includes = { \"include\" },\n"
		"    .mods = { &extra },\n    .deps = { &headers },\n"
		"    .public_defines = { \"FOO=1\" },\n};\n"
		"Project foo = {\n    .version = \"2.3.4\",\n    .std = \"c99\",\n"
		"    .targets = { &headers, &core },\n    .exports = { &core },\n};\n"
	);
	repo_file(
		td.path, "foo", "sub/mod.nour",
		"Module extra = {\n    .sources = { \"extra.c\" },\n    .includes = { \".\" },\n};\n"
		"Library headers = {\n    .public_includes = { \"only\" },\n};\n"
	);
	repo_file(td.path, "foo", "sub/extra.h", "int extra(void);\n");
	repo_file(td.path, "foo", "sub/extra.c", "int extra(void) { return 100; }\n");
	repo_file(td.path, "foo", "sub/only/only.h", "#define ONLY 1000\n");
	repo_file(td.path, "foo", "include/core.h", "int core(void);\n");
	// 2000 for its own major version, plus its standard being C99.
	repo_file(
		td.path, "foo", "core.c",
		"#include <extra.h>\n#include <only.h>\n#include <string.h>\n#include <nour/config.h>\n"
		"int core(void) {\n"
		"    int own = strcmp(NOUR_PKG_NAME, \"foo\") == 0 && strcmp(NOUR_TARGET_NAME, \"core\") == 0;\n"
		"    return extra() + ONLY + 1000 * NOUR_PKG_VERSION_MAJOR + own\n"
		"        + (__STDC_VERSION__ == 199901L ? 10000 : 0);\n}\n"
	);
	git_publish(td.path, "foo", "v1", url, sizeof(url));
	write_import_app(td.path, w.cc, url, "core");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "core=13101 define=1");
}

TEST(CliImport, a_test_can_depend_on_an_import)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_foo(td.path, url, sizeof(url));
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git foo = git(\"%s\", \"v1\");\nLibrary lib = import(foo, \"core\");\n"
			"Test t = {\n    .sources = { \"t.c\" },\n    .deps = { &lib },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &lib },\n    .tests = { &t },\n};\n",
			url, w.cc
		)
	);
	write_test_file(
		td.path, "t.c",
		"#include <nour/test.h>\n#include <core.h>\nTEST(Core, answer) { ASSERT_EQ(core(), 42); }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "PASSED:  1 total");
}

/* ─── Names and exports ─── */

// A repository `name` whose exported Library `<name>_api` uses an internal `utils`.
static void publish_with_utils(const char *dir, const char *name, i32 value, char *url, usize cap)
{
	arena_scratch(a, 4096);
	repo_file(
		dir, name, "project.nour",
		rnstr_sprintf(
			&a,
			"Library utils = {\n    .sources = { \"utils.c\" },\n};\n"
			"Library api = {\n    .sources = { \"api.c\" },\n    .deps = { &utils },\n};\n"
			"Project %s = {\n    .targets = { &utils, &api },\n    .exports = { &api },\n};\n",
			name
		)
	);
	repo_file(
		dir, name, "utils.c",
		rnstr_sprintf(&a, "int %s_utils(void) { return %d; }\n", name, (int)value)
	);
	repo_file(
		dir, name, "api.c",
		rnstr_sprintf(
			&a, "int %s_utils(void);\nint %s_api(void) { return %s_utils(); }\n", name, name, name
		)
	);
	git_publish(dir, name, "v1", url, cap);
}

TEST(CliImport, two_repositories_with_a_utils_build_together)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char one[700], two[700];
	publish_with_utils(td.path, "one", 1, one, sizeof(one));
	publish_with_utils(td.path, "two", 20, two, sizeof(two));
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git one = git(\"%s\", \"v1\");\nGit two = git(\"%s\", \"v1\");\n"
			"Library a = import(one, \"api\");\nLibrary b = import(two, \"api\");\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &a, &b },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &a, &b, &app },\n};\n",
			one, two, w.cc
		)
	);
	write_test_file(
		td.path, "main.c",
		"#include <stdio.h>\nint one_api(void);\nint two_api(void);\n"
		"int main(void) { printf(\"sum=%d\\n\", one_api() + two_api()); return 0; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "sum=21");
}

TEST(CliImport, one_export_cannot_be_imported_twice)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_foo(td.path, url, sizeof(url));
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git foo = git(\"%s\", \"v1\");\n"
			"Library x = import(foo, \"core\");\nLibrary y = import(foo, \"core\");\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &x, &y },\n};\n",
			url, w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "import the same Library 'core'");
}

TEST(CliImport, an_export_outside_targets_fails_the_authors_own_build)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Library lost = {\n    .sources = { \"x.c\" },\n};\n"
			"Library x = {\n    .sources = { \"x.c\" },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &x },\n    .exports = { &lost },\n};\n",
			w.cc
		)
	);
	write_test_file(td.path, "x.c", "int x(void) { return 1; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, ".exports holds 'lost'");
}

/* ─── Their Git dependencies ─── */

/* A repository `name` whose Library `api` imports `base` from the repository
 * `zlib` at `rev`; <name>() returns base(). */
static void publish_user_of_base(
	const char *dir, const char *name, const char *zlib, const char *rev, char *url, usize cap
) {
	arena_scratch(a, 4096);
	repo_file(
		dir, name, "project.nour",
		rnstr_sprintf(
			&a,
			"Git z = git(\"%s\", \"%s\");\nLibrary base = import(z, \"base\");\n"
			"Library api = {\n    .sources = { \"api.c\" },\n    .deps = { &base },\n};\n"
			"Project %s = {\n    .targets = { &base, &api },\n    .exports = { &api },\n};\n",
			zlib, rev, name
		)
	);
	repo_file(
		dir, name, "api.c",
		rnstr_sprintf(&a, "int base(void);\nint %s(void) { return base(); }\n", name)
	);
	git_publish(dir, name, "v1", url, cap);
}

static void publish_base(const char *dir, i32 value, const char *tag, char *url, usize cap)
{
	arena_scratch(a, 1024);
	repo_file(
		dir, "base", "project.nour",
		"Library base = {\n    .sources = { \"base.c\" },\n};\n"
		"Project base_p = {\n    .targets = { &base },\n};\n"
	);
	repo_file(
		dir, "base", "base.c", rnstr_sprintf(&a, "int base(void) { return %d; }\n", (int)value)
	);
	git_publish(dir, "base", tag, url, cap);
}

// An app that imports `api` from `one` and `two` and prints their sum.
static void write_two_users_app(
	const char *dir, const char *cc, const char *one, const char *two, const char *extra
) {
	arena_scratch(a, 4096);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"%sGit one = git(\"%s\", \"v1\");\nGit two = git(\"%s\", \"v1\");\n"
			"Library a = import(one, \"api\");\nLibrary b = import(two, \"api\");\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &a, &b },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &a, &b, &app },\n};\n",
			extra, one, two, cc
		)
	);
	write_test_file(
		dir, "main.c",
		"#include <stdio.h>\nint one(void);\nint two(void);\n"
		"int main(void) { printf(\"sum=%d\\n\", one() + two()); return 0; }\n"
	);
}

TEST(CliImport, a_repository_two_imports_need_is_built_once_and_locked)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char base[700], one[700], two[700];
	publish_base(td.path, 3, "v1", base, sizeof(base));
	publish_user_of_base(td.path, "one", base, "main", one, sizeof(one));
	publish_user_of_base(td.path, "two", base, "main", two, sizeof(two));
	write_two_users_app(td.path, w.cc, one, two, "");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "sum=6");
	ASSERT_EQ(cc_calls(&w).compiles, 4u); // main.c, two api.c and one base.c
	arena_scratch(a, 4096);
	ASSERT_STR_CONTAINS(lock_text(&a, td.path), "one/z ");
	ASSERT_NULL(strstr(lock_text(&a, td.path), "two/z "));

	// A new commit of the shared repository is used only after an update.
	publish_base(td.path, 5, "v2", base, sizeof(base));
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "sum=6");
	ASSERT_TRUE(run_cli(td.path, "update", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "sum=10");
}

TEST(CliImport, two_revs_of_one_repository_stop_the_build_until_you_choose)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char base[700], one[700], two[700];
	publish_base(td.path, 3, "v1", base, sizeof(base));
	publish_base(td.path, 5, "v2", base, sizeof(base));
	publish_user_of_base(td.path, "one", base, "v1", one, sizeof(one));
	publish_user_of_base(td.path, "two", base, "v2", two, sizeof(two));
	write_two_users_app(td.path, w.cc, one, two, "");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Git 'one' asks for 'v1'");
	ASSERT_STR_CONTAINS(out.stderr_str, "Git 'two' asks for 'v2'");
	ASSERT_STR_CONTAINS(out.stderr_str, "declare `Git z = git(");
	ASSERT_EQ(cc_calls(&w).compiles, 0u);

	arena_scratch(a, 1024);
	write_two_users_app(
		td.path, w.cc, one, two, rnstr_sprintf(&a, "Git mine = git(\"%s\", \"v2\");\n", base)
	);
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "sum=10");
	ASSERT_NULL(strstr(lock_text(&a, td.path), "/z "));
}

TEST(CliImport, repositories_that_need_each_other_are_a_cycle)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a, 4096);
	const char *one = rnstr_sprintf(&a, "file://%s/remote/one.git", td.path);
	const char *two = rnstr_sprintf(&a, "file://%s/remote/two.git", td.path);
	const char *names[] = {"one", "two"};
	const char *others[] = {two, one};
	char url[700];
	for (usize i = 0; i < 2; ++i) {
		repo_file(
			td.path, names[i], "project.nour",
			rnstr_sprintf(
				&a,
				"Git other = git(\"%s\", \"v1\");\nLibrary theirs = import(other, \"api\");\n"
				"Library api = {\n    .sources = { \"api.c\" },\n    .deps = { &theirs },\n};\n"
				"Project %s_p = {\n    .targets = { &theirs, &api },\n    .exports = { &api },\n};\n",
				others[i], names[i]
			)
		);
		repo_file(td.path, names[i], "api.c", "int api(void) { return 0; }\n");
		git_publish(td.path, names[i], "v1", url, sizeof(url));
	}
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git one = git(\"%s\", \"v1\");\nLibrary lib = import(one, \"api\");\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &lib },\n};\n",
			one, w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "circular dependency");
}

TEST(CliImport, partial_builds_pin_a_shared_repository_once)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char base[700], one[700], two[700];
	publish_base(td.path, 3, "v1", base, sizeof(base));
	publish_user_of_base(td.path, "one", base, "main", one, sizeof(one));
	publish_user_of_base(td.path, "two", base, "main", two, sizeof(two));
	write_two_users_app(td.path, w.cc, one, two, "");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --target a", &out));
	ASSERT_EQ(out.exit_code, 0);
	publish_base(td.path, 5, "v2", base, sizeof(base));
	ASSERT_TRUE(run_cli(td.path, "build --target b", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a, 4096);
	ASSERT_NULL(strstr(lock_text(&a, td.path), "two/z "));
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "sum=6");
}

TEST(CliImport, a_failed_update_keeps_the_pins_of_what_did_not_move)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char base[700], one[700], two[700];
	publish_base(td.path, 3, "v1", base, sizeof(base));
	publish_user_of_base(td.path, "one", base, "main", one, sizeof(one));
	publish_user_of_base(td.path, "two", base, "main", two, sizeof(two));
	write_two_users_app(td.path, w.cc, one, two, "");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_TRUE(run_sh("rm -rf '%s/remote/one.git'", td.path));
	ASSERT_TRUE(run_cli(td.path, "update", &out));
	ASSERT_NE(out.exit_code, 0);
	arena_scratch(a, 4096);
	ASSERT_STR_CONTAINS(lock_text(&a, td.path), "one/z ");
}

TEST(CliImport, two_of_your_gits_for_one_url_are_reported_in_either_order)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char base[700], one[700], two[700];
	publish_base(td.path, 3, "v1", base, sizeof(base));
	publish_base(td.path, 5, "v2", base, sizeof(base));
	publish_user_of_base(td.path, "one", base, "v1", one, sizeof(one));
	publish_user_of_base(td.path, "two", base, "v1", two, sizeof(two));

	arena_scratch(a, 2048);
	const char *revs[][2] = {{"v1", "v2"}, {"v2", "v1"}};
	for (usize i = 0; i < 2; ++i) {
		write_two_users_app(
			td.path, w.cc, one, two,
			rnstr_sprintf(
				&a, "Git x = git(\"%s\", \"%s\");\nGit y = git(\"%s\", \"%s\");\n", base,
				revs[i][0], base, revs[i][1]
			)
		);
		CliOutput out;
		ASSERT_TRUE(run_cli(td.path, "build", &out));
		ASSERT_NE(out.exit_code, 0);
		ASSERT_STR_CONTAINS(out.stderr_str, "your Gits 'x' and 'y'");
	}
}

TEST(CliImport, a_build_inside_an_action_keeps_the_name_you_gave_a_passed_on_export)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char base[700], bar[700];
	publish_base(td.path, 3, "v1", base, sizeof(base));
	arena_scratch(a, 4096);
	repo_file(
		td.path, "bar", "project.nour",
		rnstr_sprintf(
			&a,
			"Git z = git(\"%s\", \"v1\");\nLibrary base = import(z, \"base\");\n"
			"Library api = {\n    .sources = { \"api.c\" },\n    .deps = { &base },\n};\n"
			"Project bar_p = {\n    .targets = { &base, &api },\n};\n",
			base
		)
	);
	repo_file(td.path, "bar", "api.c", "int base(void);\nint api(void) { return base(); }\n");
	git_publish(td.path, "bar", "v1", bar, sizeof(bar));
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git bar = git(\"%s\", \"v1\");\nLibrary api = import(bar, \"api\");\n"
			"Library mine = import(bar, \"base\");\n"
			"Executable one = {\n    .root = \"one.c\",\n    .deps = { &api },\n};\n"
			"Executable two = {\n    .root = \"two.c\",\n    .deps = { &mine },\n};\n"
			"Action both = script {\n\t{exe:one}\n\t{exe:two}\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &api, &mine, &one, &two },\n};\n",
			bar, w.cc
		)
	);
	write_test_file(td.path, "one.c", "int api(void);\nint main(void) { return api() != 3; }\n");
	write_test_file(td.path, "two.c", "int base(void);\nint main(void) { return base() != 3; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "both", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(CliImport, an_import_takes_no_type)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_foo(td.path, url, sizeof(url));
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git foo = git(\"%s\", \"v1\");\n"
			"Library lib = { .from = &foo, .import = \"core\", .type = SHARED };\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &lib },\n};\n",
			url, w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "takes no other fields");
}

TEST(CliImport, a_shared_library_imports_and_the_app_runs)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	repo_file(
		td.path, "foo", "project.nour",
		"Library core = {\n    .type = SHARED,\n    .sources = { \"core.c\" },\n"
		"    .public_includes = { \".\" },\n    .public_defines = { \"FOO=1\" },\n};\n"
		"Project foo = {\n    .targets = { &core },\n};\n"
	);
	repo_file(td.path, "foo", "core.h", "int core(void);\n");
	repo_file(td.path, "foo", "core.c", "int core(void) { return 9; }\n");
	git_publish(td.path, "foo", "v1", url, sizeof(url));
	write_import_app(td.path, w.cc, url, "core");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "core=9 define=1");
	// Found through the rpath, so it runs without being started by nour.
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}

TEST(CliImport, a_prebuilt_library_imports)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	repo_file(
		td.path, "foo", "project.nour",
		"Library core = {\n    .path = \"lib/libcore.a\",\n"
		"    .public_includes = { \"include\" },\n    .public_defines = { \"FOO=1\" },\n};\n"
		"Project foo = {\n    .targets = { &core },\n};\n"
	);
	repo_file(td.path, "foo", "include/core.h", "int core(void);\n");
	repo_file(td.path, "foo", "lib/core.c", "int core(void) { return 11; }\n");
	ASSERT_TRUE(
		run_sh("cd '%s/remote/foo/lib' && cc -c core.c && ar rcs libcore.a core.o", td.path)
	);
	git_publish(td.path, "foo", "v1", url, sizeof(url));
	write_import_app(td.path, w.cc, url, "core");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "core=11 define=1");
	ASSERT_EQ(cc_calls(&w).compiles, 1u); // main.c alone
}

TEST(CliImport, what_their_library_builds_from_a_git_comes_along)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char raw[700], url[700];
	git_hello(td.path, 7, raw, sizeof(raw)); // no project.nour
	arena_scratch(a, 4096);
	repo_file(
		td.path, "foo", "project.nour",
		rnstr_sprintf(
			&a,
			"Git raw = git(\"%s\", \"v7\");\n"
			"Library hello = {\n    .from = &raw,\n    .sources = { \"src/*.c\" },\n"
			"    .public_includes = { \"include\" },\n};\n"
			"Library core = {\n    .sources = { \"core.c\" },\n    .public_includes = { \".\" },\n"
			"    .public_defines = { \"FOO=1\" },\n    .deps = { &hello },\n};\n"
			"Project foo = {\n    .targets = { &hello, &core },\n    .exports = { &core },\n};\n",
			raw
		)
	);
	repo_file(td.path, "foo", "core.h", "int core(void);\n");
	repo_file(
		td.path, "foo", "core.c", "#include <hello.h>\nint core(void) { return 30 + hello(); }\n"
	);
	git_publish(td.path, "foo", "v1", url, sizeof(url));
	write_import_app(td.path, w.cc, url, "core");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "core=37 define=1");
	ASSERT_STR_CONTAINS(lock_text(&a, td.path), "foo/raw ");
}

/* A fresh copy of the project, and one cleaned, build the commits nour.lock
 * holds although every branch has moved on. */
TEST(CliImport, the_lock_gives_a_fresh_copy_and_a_cleaned_one_the_same_code)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char base[700], one[700], two[700];
	publish_base(td.path, 3, "v1", base, sizeof(base));
	publish_user_of_base(td.path, "one", base, "main", one, sizeof(one));
	publish_user_of_base(td.path, "two", base, "main", two, sizeof(two));
	write_two_users_app(td.path, w.cc, one, two, "");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	publish_base(td.path, 5, "v2", base, sizeof(base));

	ASSERT_TRUE(run_sh("cd '%s' && mkdir copy && cp project.nour main.c nour.lock copy/", td.path));
	arena_scratch(a, 1024);
	ASSERT_TRUE(run_cli(rnstr_path(&a, td.path, "copy", NULL), "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "sum=6");

	ASSERT_TRUE(run_cli(td.path, "clean", &out));
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "fetch one/z");
	ASSERT_STR_CONTAINS(out.stdout_str, "sum=6");
}

TEST(CliImport, an_import_is_a_target_without_being_listed)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_foo(td.path, url, sizeof(url));
	arena_scratch(a, 2048);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git foo = git(\"%s\", \"v1\");\nLibrary lib = import(foo, \"core\");\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &lib },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &app },\n};\n",
			url, w.cc
		)
	);
	write_test_file(
		td.path, "main.c", "#include <core.h>\nint main(void) { return core() != 42; }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build --target lib", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_EQ(out.exit_code, 0);
}

// What came with an import stays in the database until the import is gone.
TEST(CliImport, building_one_target_keeps_the_database_entries_an_import_brought)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_foo(td.path, url, sizeof(url));
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "main.c", "#include <core.h>\nint main(void) { return core() != 42; }\n"
	);
	write_test_file(td.path, "plain.c", "int main(void) { return 0; }\n");
	const char *plain = "Executable plain = {\n    .root = \"plain.c\",\n};\n";
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git foo = git(\"%s\", \"v1\");\nLibrary dep = import(foo, \"core\");\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &dep },\n};\n%s"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &dep, &app, &plain },\n};\n",
			url, plain, w.cc
		)
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_sh("grep -q util/util.c '%s/compile_commands.json'", td.path));
	ASSERT_TRUE(run_cli(td.path, "build --target plain", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_sh("grep -q util/util.c '%s/compile_commands.json'", td.path));
	ASSERT_TRUE(run_sh("grep -q core/core.c '%s/compile_commands.json'", td.path));

	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a, "%sProject P = {\n    .cc = \"%s\",\n    .targets = { &plain },\n};\n", plain, w.cc
		)
	);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_FALSE(run_sh("grep -q util/util.c '%s/compile_commands.json'", td.path));
}

TEST(CliImport, nour_is_import_under_another_name)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	publish_foo(td.path, url, sizeof(url));
	write_import_app(td.path, w.cc, url, "core");
	// The same manifest, with the call renamed.
	arena_scratch(a, 4096);
	char *text = NULL;
	ASSERT_RESULT_OK(fs_read_file(&a, rnstr_path(&a, td.path, "project.nour", NULL), &text));
	char *call = strstr(text, "import(");
	ASSERT_NOT_NULL(call);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(&a, "%.*snour(%s", (int)(call - text), text, call + strlen("import("))
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "run", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "core=42 define=1");
	ASSERT_EQ(out.exit_code, 0);
}
