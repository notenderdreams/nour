#include "test.h"
#include "arena.h"
#include "fs.h"
#include "support.h"
#include "utils.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Actions from the outside: `nour build`, `nour <action>` and `nour actions`
 * on a temporary project. Actions append to a marker file so a test can count
 * their runs. */

// The project's marker file, or "" when no action wrote it.
static const char *marker(Arena *a, const char *dir)
{
	char *text = NULL;
	Result r = fs_read_file(a, rnstr_path(a, dir, "marker", NULL), &text);
	result_free(&r);
	return r.ok ? text : "";
}

// `dir` as the build sees it, with symlinks such as /var -> /private/var resolved.
static const char *real_dir(Arena *a, const char *dir)
{
	char buf[PATH_MAX];
	return rnstr_dup(a, realpath(dir, buf) ? buf : dir);
}

static usize count_lines(const char *text, const char *line)
{
	usize n = 0;
	usize len = strlen(line);
	for (const char *at = text; (at = strstr(at, line)); at += len) {
		if ((at == text || at[-1] == '\n') && at[len] == '\n') {
			n++;
		}
	}
	return n;
}

static bool appears_before(const char *text, const char *first, const char *second)
{
	const char *at = strstr(text, first);
	return at && strstr(at + strlen(first), second);
}

TEST(Actions, shell_body_runs_unchanged)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script {\n"
		"\tX=\"it's\"\n"
		"\techo \"say ${X} $(echo 'hi there')\" | tr a-z A-Z >> marker\n"
		"\tcat >> marker <<EOF\n"
		"\theredoc ${X}\n"
		"\tEOF\n"
		"};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "SAY IT'S HI THERE\nheredoc it's\n");
}

TEST(Actions, failing_line_fails_the_build_before_any_compile)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Action gen = script {\n"
			"\techo first >> marker\n"
			"\techo 'gen broke here' >&2\n"
			"\tfalse\n"
			"\techo second >> marker\n"
			"};\n"
			"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n};\n"
			"Project P = {\n\t.cc = \"%s\",\n\t.targets = { &app },\n};\n",
			w.cc
		)
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "first\n");
	ASSERT_STR_CONTAINS(out.stderr_str, "action 'gen' failed");
	ASSERT_STR_CONTAINS(out.stderr_str, "gen broke here");
	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 0);
	ASSERT_EQ(c.links, 0);
}

TEST(Actions, unset_variable_fails_the_action)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n\t.root = \"main.c\",\n"
		"\t.before = { script { echo \"${NOT_SET_ANYWHERE}\" >> marker } },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "action 'script' failed");
	ASSERT_STR_CONTAINS(out.stderr_str, "NOT_SET_ANYWHERE");
}

TEST(Actions, generated_source_matched_by_a_pattern_is_compiled)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script {\n"
		"\tmkdir -p src/gen\n"
		"\techo 'int answer(void) { return 42; }' > src/gen/answer.c\n"
		"};\n"
		"Executable app = {\n\t.sources = { \"src/*.c\", \"src/gen/*.c\" },\n"
		"\t.before = { &gen },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(
		td.path, "src/main.c", "int answer(void);\nint main(void) { return answer(); }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 42);
}

TEST(Actions, after_action_runs_on_a_link_with_out_and_not_on_a_cached_build)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n\t.root = \"main.c\",\n"
		"\t.after = {\n"
		"\t\tscript {\n"
		"\t\t\t{out}\n"
		"\t\t\techo {out} >> marker\n"
		"\t\t\techo \"$NOUR_OUT\" {target} {profile} >> marker\n"
		"\t\t},\n"
		"\t},\n};\n"
		"Project P = {\n\t.build_dir = \"my build\",\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	const char *out_path = rnstr_path(&a, real_dir(&a, td.path), "my build", "debug", "app", NULL);
	ASSERT_STR_EQ(marker(&a, td.path), rnstr_sprintf(&a, "%s\n%s app debug\n", out_path, out_path));

	// Nothing to link: the after action stays quiet.
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(count_lines(marker(&a, td.path), out_path), 1);

	// A change relinks, and the action runs again.
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n// changed\n");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_EQ(count_lines(marker(&a, td.path), out_path), 2);
}

TEST(Actions, failed_after_action_runs_again_on_the_next_build)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n\t.root = \"main.c\",\n"
		"\t.after = { script { echo ran >> marker; test -f ok } },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\n");

	// Nothing in the sources changed, but the hook has not succeeded yet.
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\n");

	write_test_file(td.path, "ok", "");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\nran\n");

	// Once it has, a cached build leaves it alone.
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\nran\n");
}

TEST(Actions, placeholder_works_with_and_without_double_quotes)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n\t.root = \"main.c\",\n"
		"\t.after = {\n"
		"\t\tscript {\n"
		"\t\t\tmkdir -p dist\n"
		"\t\t\tcp \"{out}\" \"dist/{target}-{profile}\"\n"
		"\t\t\techo \"at {out}\" {out} >> marker\n"
		"\t\t\techo 'it''s' \"{target}\" >> marker\n"
		"\t\t},\n"
		"\t},\n};\n"
		"Project P = {\n\t.build_dir = \"my build\",\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "dist", "app-debug", NULL)));
	const char *out_path = rnstr_path(&a, real_dir(&a, td.path), "my build", "debug", "app", NULL);
	ASSERT_STR_EQ(
		marker(&a, td.path), rnstr_sprintf(&a, "at %s %s\nits app\n", out_path, out_path)
	);
}

TEST(Actions, only_release_runs_under_release_and_not_in_debug)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action sign = script(only: release) {\n\techo signed {profile} >> marker\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &sign },\n"
		"\t.after = { script(only: release) { echo stripped >> marker } },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "");

	ASSERT_TRUE(run_cli(td.path, "build --release", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "signed release\nstripped\n");
}

static void write_task_project(const char *dir)
{
	write_test_file(
		dir, "project.nour",
		"/// Format the sources\n"
		"Action fmt = script(only: release) {\n"
		"\techo formatting {profile}\n"
		"\techo ran \"$NOUR_PROFILE\" >> marker\n"
		"};\n"
		"/// Say where the output goes\n"
		"Action where = script {\n\techo {out_dir}\n};\n"
		"Action quiet = script {\n\ttrue\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(dir, "main.c", "int main(void) { return 0; }\n");
}

TEST(Actions, action_runs_by_name_with_its_output_shown_live)
{
	TMPDIR_AUTO(td);
	write_task_project(td.path);

	// `only:` does not stop an action the user asked for by name.
	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "fmt", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "formatting debug");
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "ran debug\n");
	ASSERT_FALSE(fs_dir_exists(rnstr_path(&a, td.path, "build", NULL)));

	ASSERT_TRUE(run_cli(td.path, "fmt --release", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "ran debug\nran release\n");
}

TEST(Actions, out_dir_outside_a_hook_is_an_error)
{
	TMPDIR_AUTO(td);
	write_task_project(td.path);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "where", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "action 'where': {out_dir} is only available");
}

TEST(Actions, unknown_command_outside_the_actions_is_still_unknown)
{
	TMPDIR_AUTO(td);
	write_task_project(td.path);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "biuld", &out));
	ASSERT_EQ(out.exit_code, 1);
	ASSERT_STR_CONTAINS(out.stderr_str, "unknown command 'biuld'");
	ASSERT_STR_CONTAINS(out.stdout_str, "Did you mean 'build'?");
}

TEST(Actions, actions_command_lists_names_and_docs)
{
	TMPDIR_AUTO(td);
	write_task_project(td.path);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "actions", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "fmt");
	ASSERT_STR_CONTAINS(out.stdout_str, "Format the sources");
	ASSERT_STR_CONTAINS(out.stdout_str, "Say where the output goes");
	ASSERT_STR_CONTAINS(out.stdout_str, "quiet");
	ASSERT_TRUE(appears_before(out.stdout_str, "fmt", "where"));
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "");
}

TEST(Actions, action_named_like_a_command_fails_at_load)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action build = script {\n\techo ran >> marker\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "action 'build' has the name of a nour command");
	arena_scratch(a);
	ASSERT_FALSE(fs_dir_exists(rnstr_path(&a, td.path, "build", NULL)));
	ASSERT_STR_EQ(marker(&a, td.path), "");
}

TEST(Actions, action_named_help_fails_at_load)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action help = script {\n\techo ran >> marker\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "action 'help' has the name of a nour command");
}

TEST(Actions, after_on_a_library_nour_builds_nothing_for_fails_at_load)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Library headers = {\n\t.public_includes = { \"include\" },\n"
		"\t.after = { script { echo after >> marker } },\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.deps = { &headers },\n};\n"
		"Project P = {\n\t.targets = { &headers, &app },\n};\n"
	);
	write_test_file(td.path, "include/h.h", "#pragma once\n");
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(
		out.stderr_str, "Library 'headers' has .after, but Nour builds nothing for it"
	);

	write_test_file(
		td.path, "project.nour",
		"Library pre = {\n\t.path = \"libpre.a\",\n"
		"\t.after = { script { echo after >> marker } },\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.deps = { &pre },\n};\n"
		"Project P = {\n\t.targets = { &pre, &app },\n};\n"
	);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "Library 'pre' has .after, but Nour builds nothing for it");
}

TEST(Actions, build_shows_before_actions_then_the_target_then_its_after_actions)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script {\n\techo noisy\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n"
		"\t.after = { script { echo noisy too } },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "\n  ▸ gen ");
	ASSERT_STR_CONTAINS(out.stdout_str, "\n      ▸ script ");
	ASSERT_TRUE(appears_before(out.stdout_str, "▸ gen", "ok        app"));
	ASSERT_TRUE(appears_before(out.stdout_str, "ok        app", "▸ script"));
	// Output is shown only when an action fails.
	ASSERT_TRUE(strstr(out.stdout_str, "noisy") == NULL);
	ASSERT_TRUE(strstr(out.stderr_str, "noisy") == NULL);
}

TEST(Actions, action_from_an_included_file_runs_as_a_hook_and_by_name)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "tools/actions.nour",
		"/// Fetch the data\nAction fetch = script {\n\techo fetched >> marker\n};\n"
	);
	write_test_file(
		td.path, "project.nour",
		"#include \"tools/actions.nour\"\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &fetch },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "fetch", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "fetched\nfetched\n");
	ASSERT_TRUE(run_cli(td.path, "actions", &out));
	ASSERT_STR_CONTAINS(out.stdout_str, "Fetch the data");
}

TEST(Actions, test_runs_before_actions_of_its_libraries_and_no_after_actions)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Library calc = {\n\t.sources = { \"lib/*.c\" },\n"
		"\t.before = {\n"
		"\t\tscript {\n"
		"\t\t\techo 'int answer(void) { return 42; }' > lib/answer.c\n"
		"\t\t\techo before >> marker\n"
		"\t\t},\n"
		"\t},\n"
		"\t.after = { script { echo after >> marker } },\n};\n"
		"Test unit = {\n\t.sources = { \"tests/*.c\" },\n\t.deps = { &calc },\n};\n"
		"Project P = {\n\t.targets = { &calc },\n\t.tests = { &unit },\n};\n"
	);
	write_test_file(td.path, "lib/.keep", "");
	write_test_file(
		td.path, "tests/answer.c",
		"#include <nour/test.h>\nint answer(void);\nTEST(calc, answer) { ASSERT_EQ(answer(), 42); }\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "before\n");
}

TEST(Actions, project_without_actions_shows_no_action_lines)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n\t.root = \"main.c\",\n};\nProject P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(strstr(out.stdout_str, "▸") == NULL);
	arena_scratch(a);
	ASSERT_FALSE(fs_dir_exists(rnstr_path(&a, td.path, ".nour", "actions", NULL)));
}

/* ─── Skipping ─── */

// A project whose `gen` action declares `options`, appends to the marker, then runs `body`.
static void write_tracked_project(const char *dir, const char *options, const char *body)
{
	arena_scratch(a);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Action gen = script(%s) {\n"
			"\techo ran >> marker\n"
			"%s"
			"};\n"
			"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n};\n"
			"Project P = {\n\t.targets = { &app },\n};\n",
			options, body
		)
	);
	write_test_file(dir, "main.c", "int main(void) { return 0; }\n");
}

TEST(Actions, unchanged_needs_skip_and_a_changed_one_reruns)
{
	TMPDIR_AUTO(td);
	write_tracked_project(td.path, "needs: \"schema.txt\"", "");
	write_test_file(td.path, "schema.txt", "one\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\n");

	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\n");
	ASSERT_STR_CONTAINS(out.stdout_str, "skipped (inputs unchanged)");

	write_test_file(td.path, "schema.txt", "two\n");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\n");
}

TEST(Actions, files_under_a_needed_pattern_and_directory_are_tracked)
{
	TMPDIR_AUTO(td);
	write_tracked_project(td.path, "needs: \"schema/*.json\", \"assets\"", "");
	write_test_file(td.path, "schema/a.json", "{}\n");
	write_test_file(td.path, "assets/deep/logo.txt", "logo\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\n");

	// A file the pattern now matches.
	write_test_file(td.path, "schema/b.json", "{}\n");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\n");

	// A file the pattern does not match.
	write_test_file(td.path, "schema/notes.txt", "x\n");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\n");

	// A changed file deep in the directory.
	write_test_file(td.path, "assets/deep/logo.txt", "new logo\n");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\nran\n");
}

TEST(Actions, needed_pattern_matches_in_a_project_whose_path_has_glob_characters)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	const char *dir = rnstr_path(&a, td.path, "app [old]", NULL);
	write_tracked_project(dir, "needs: \"schema/*.json\"", "");
	write_test_file(dir, "schema/a.json", "{}\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(dir, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(dir, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, dir), "ran\n");

	write_test_file(dir, "schema/a.json", "{\"changed\": 1}\n");
	ASSERT_TRUE(run_cli(dir, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, dir), "ran\nran\n");
}

TEST(Actions, deleted_output_reruns_and_present_outputs_skip)
{
	TMPDIR_AUTO(td);
	write_tracked_project(
		td.path, "makes: \"gen/out.txt\"", "\tmkdir -p gen\n\techo made > gen/out.txt\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "skipped (outputs present)");
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\n");

	ASSERT_RESULT_OK(fs_remove_file(rnstr_path(&a, td.path, "gen", "out.txt", NULL)));
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\n");
}

TEST(Actions, declared_output_that_was_not_made_fails_the_build)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	arena_scratch(a);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Action gen = script(makes: \"gen/out.txt\") {\n\techo ran >> marker\n};\n"
			"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n};\n"
			"Project P = {\n\t.cc = \"%s\",\n\t.targets = { &app },\n};\n",
			w.cc
		)
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "action 'gen' ran but did not make 'gen/out.txt'");
	ASSERT_EQ(cc_calls(&w).compiles, 0);

	// No stamp vouches for it: the next build runs it again.
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\n");
}

TEST(Actions, editing_the_body_reruns)
{
	TMPDIR_AUTO(td);
	write_tracked_project(td.path, "needs: \"schema.txt\"", "");
	write_test_file(td.path, "schema.txt", "one\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);

	write_tracked_project(td.path, "needs: \"schema.txt\"", "\techo edited >> marker\n");
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\nedited\n");
}

TEST(Actions, after_action_with_an_output_reruns_on_a_cached_build_once_it_is_gone)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n\t.root = \"main.c\",\n"
		"\t.after = {\n"
		"\t\tscript(makes: \"dist/app\") {\n"
		"\t\t\techo ran >> marker\n"
		"\t\t\tmkdir -p dist\n"
		"\t\t\tcp {out} dist/app\n"
		"\t\t},\n"
		"\t},\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\n");

	ASSERT_RESULT_OK(fs_remove_dir(rnstr_path(&a, td.path, "dist", NULL)));
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\n");
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "dist", "app", NULL)));
}

TEST(Actions, clean_removes_declared_outputs)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script(makes: \"gen/out.txt\", \"schema/\") {\n"
		"\tmkdir -p gen schema\n\techo made > gen/out.txt\n\techo s > schema/a.json\n"
		"};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n"
		"\t.after = { script(makes: \"dist.txt\") { echo d > dist.txt } },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "gen", "out.txt", NULL)));

	ASSERT_TRUE(run_cli(td.path, "clean", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_FALSE(fs_file_exists(rnstr_path(&a, td.path, "gen", "out.txt", NULL)));
	ASSERT_FALSE(fs_dir_exists(rnstr_path(&a, td.path, "schema", NULL)));
	ASSERT_FALSE(fs_file_exists(rnstr_path(&a, td.path, "dist.txt", NULL)));
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "main.c", NULL)));
}

TEST(Actions, running_by_name_ignores_the_stamp)
{
	TMPDIR_AUTO(td);
	write_tracked_project(td.path, "needs: \"schema.txt\"", "");
	write_test_file(td.path, "schema.txt", "one\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "gen", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\n");
}

/* ─── after:, in:, env:, #! and {exe:} ─── */

TEST(Actions, after_chain_runs_first_and_an_action_waited_for_runs_once)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action fetch = script {\n\techo fetch >> marker\n};\n"
		"Action gen = script(after: fetch) {\n\techo gen >> marker\n};\n"
		"Action docs = script(after: fetch, gen) {\n\techo docs >> marker\n};\n"
		"Library lib = {\n\t.sources = { \"lib.c\" },\n\t.before = { &gen },\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.deps = { &lib },\n"
		"\t.before = { &docs, &gen },\n};\n"
		"Project P = {\n\t.targets = { &lib, &app },\n};\n"
	);
	write_test_file(td.path, "lib.c", "int lib(void) { return 0; }\n");
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	// `docs` finds `gen` done by lib's hook; app's own `gen` hook still runs.
	ASSERT_STR_EQ(marker(&a, td.path), "fetch\ngen\ndocs\ngen\n");

	// By name, the chain runs too.
	ASSERT_TRUE(run_cli(td.path, "docs", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "fetch\ngen\ndocs\ngen\nfetch\ngen\ndocs\n");
}

TEST(Actions, action_used_as_a_hook_on_two_targets_runs_for_each)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action fetch = script {\n\techo fetch >> marker\n};\n"
		"Action note = script(after: fetch) {\n\techo {target} {out} >> marker\n};\n"
		"Executable a = {\n\t.root = \"a.c\",\n\t.before = { &note },\n\t.after = { &note },\n};\n"
		"Executable b = {\n\t.root = \"b.c\",\n\t.before = { &note },\n\t.after = { &note },\n};\n"
		"Project P = {\n\t.build_dir = \"out\",\n\t.targets = { &a, &b },\n};\n"
	);
	write_test_file(td.path, "a.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "b.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	const char *dir = rnstr_path(&a, real_dir(&a, td.path), "out", "debug", NULL);
	// The chain it waits for has no target, so it runs once.
	ASSERT_STR_EQ(
		marker(&a, td.path),
		rnstr_sprintf(&a, "fetch\na %s/a\nb %s/b\na %s/a\nb %s/b\n", dir, dir, dir, dir)
	);
}

TEST(Actions, cycle_in_after_fails_naming_its_actions)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action fetch = script(after: gen) {\n\techo fetch >> marker\n};\n"
		"Action gen = script(after: fetch) {\n\techo gen >> marker\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "cycle: gen -> fetch -> gen");
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "");
}

TEST(Actions, unknown_action_in_after_fails_naming_it)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script(after: fecth) {\n\techo gen >> marker\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "line 1: 'after: fecth' names no action");
}

TEST(Actions, in_and_env_apply_to_their_action_alone)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script(in: \"tools\", env: \"GREETING=hi {profile}\", \"EMPTY=\") {\n"
		"\techo \"$(basename \"$PWD\") $GREETING [$EMPTY]\" >> ../marker\n"
		"};\n"
		"Action next = script(after: gen) {\n"
		"\techo \"$(basename \"$PWD\") ${GREETING:-unset}\" >> marker\n"
		"};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &next },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "tools/README", "tools\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	const char *project = path_basename(real_dir(&a, td.path));
	ASSERT_STR_EQ(marker(&a, td.path), rnstr_sprintf(&a, "tools hi debug []\n%s unset\n", project));
}

TEST(Actions, shebang_line_runs_the_body_with_that_interpreter)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script {\n"
		"\t#!perl\n"
		"\tmy $profile = \"{profile}\";\n"
		"\topen(my $f, '>>', 'marker') or die;\n"
		"\tprint $f \"perl $profile\\n\";\n"
		"};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "perl debug\n");
}

TEST(Actions, shebang_line_through_env_runs_an_after_action)
{
	arena_scratch(a);
	if (!fs_find_program(&a, "python3")) {
		return; // not every machine has it, and perl covers the `#!` path above
	}
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n\t.root = \"main.c\",\n"
		"\t.after = {\n"
		"\t\tscript {\n"
		"\t\t\t#!/usr/bin/env python3\n"
		"\t\t\twith open('marker', 'a') as f: f.write('python {target}\\n')\n"
		"\t\t},\n"
		"\t},\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "python app\n");
}

TEST(Actions, missing_interpreter_fails_naming_it)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script {\n\t#!no-such-interpreter-for-nour -x\n\tprint 1\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(
		out.stderr_str,
		"action 'gen': interpreter 'no-such-interpreter-for-nour' from its '#!' line is not on PATH"
	);
}

TEST(Actions, exe_placeholder_builds_the_tool_first_and_runs_it)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script {\n\t{exe:tool} made >> marker\n};\n"
		"Executable tool = {\n\t.root = \"tool.c\",\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n};\n"
		"Project P = {\n\t.build_dir = \"my build\",\n\t.targets = { &app, &tool },\n};\n"
	);
	write_test_file(
		td.path, "tool.c",
		"#include <stdio.h>\nint main(int argc, char **argv) { puts(argc > 1 ? argv[1] : \"\"); "
		"return 0; }\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build -t app", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "made\n");

	// By name, too, and the tool is reused rather than rebuilt.
	ASSERT_TRUE(run_cli(td.path, "gen", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "made\nmade\n");
}

TEST(Actions, exe_placeholder_naming_no_executable_fails)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script {\n\t{exe:tol} made >> marker\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "action 'gen': {exe:tol} names no Executable");
}

TEST(Actions, exe_placeholder_that_needs_itself_fails_naming_the_chain)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Executable tool = {\n\t.root = \"main.c\",\n"
		"\t.before = { script { {exe:tool} --version } },\n};\n"
		"Project P = {\n\t.targets = { &tool },\n};\n"
	);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "{exe:} builds go round in a cycle: tool -> tool");

	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n\t.root = \"main.c\",\n"
		"\t.before = { script { {exe:tool} >> marker } },\n};\n"
		"Executable tool = {\n\t.root = \"main.c\",\n"
		"\t.before = { script { {exe:app} >> marker } },\n};\n"
		"Project P = {\n\t.targets = { &app, &tool },\n};\n"
	);
	ASSERT_TRUE(run_cli(td.path, "build -t app", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stderr_str, "{exe:} builds go round in a cycle: tool -> app -> tool");
}

TEST(Actions, env_value_that_changes_with_the_profile_reruns_a_tracked_action)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script(needs: \"schema.txt\", env: \"MODE={profile}\") {\n"
		"\techo \"$MODE\" >> marker\n"
		"};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);
	write_test_file(td.path, "schema.txt", "v1\n");
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "debug\n");

	ASSERT_TRUE(run_cli(td.path, "build --release", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "debug\nrelease\n");
}

TEST(Actions, tracked_after_action_runs_again_for_another_profile)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "asset.txt", "a\n");
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n\t.root = \"main.c\",\n"
		"\t.after = { script(needs: \"asset.txt\") { cp asset.txt \"$NOUR_OUT_DIR\"/ } },\n};\n"
		"Project P = {\n\t.targets = { &app },\n};\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_TRUE(run_cli(td.path, "build --release", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_TRUE(fs_file_exists(rnstr_path(&a, td.path, "build/release/asset.txt", NULL)));
}

TEST(Actions, after_actions_left_out_by_a_test_build_run_on_the_next_build)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "v.c", "int v(void) { return 1; }\n");
	write_test_file(td.path, "t.c", "#include <nour/test.h>\nTEST(a, b) { }\n");
	write_test_file(
		td.path, "project.nour",
		"Library vl = {\n\t.sources = { \"v.c\" },\n"
		"\t.after = { script { echo ran >> marker } },\n};\n"
		"Executable app = {\n\t.root = \"main.c\",\n\t.deps = { &vl },\n};\n"
		"Test unit = {\n\t.sources = { \"t.c\" },\n\t.deps = { &vl },\n};\n"
		"Project P = {\n\t.targets = { &vl, &app },\n\t.tests = { &unit },\n};\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	write_test_file(td.path, "v.c", "int v(void) { return 2; }\n");
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\n"); // not during the tests
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\n");
	// And once only.
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_STR_EQ(marker(&a, td.path), "ran\nran\n");
}

TEST(Actions, a_placeholder_stays_quoted_after_quotes_comments_and_heredocs)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	write_test_file(
		td.path, "project.nour",
		"Executable app = {\n\t.root = \"main.c\",\n"
		"\t.after = { script {\n"
		"\t\tprintf '[%s]\n' {out} > marker\n" // a quote that closes on the next line
		"\t\t# it's a comment\n"
		"\t\techo {out} >> marker\n"
		"cat <<'EOF' >> marker\n"
		"it's a heredoc\n"
		"EOF\n"
		"\t\techo {out} >> marker\n"
		"\t} },\n};\n"
		"Project P = {\n\t.build_dir = \"my  build\",\n\t.targets = { &app },\n};\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	arena_scratch(a);
	const char *app = rnstr_path(&a, real_dir(&a, td.path), "my  build", "debug", "app", NULL);
	ASSERT_STR_EQ(
		marker(&a, td.path), rnstr_sprintf(&a, "[%s]\n%s\nit's a heredoc\n%s\n", app, app, app)
	);
}

TEST(Actions, clean_removes_what_an_action_made_during_a_failed_test)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "v.c", "int v(void) { return 0; }\n");
	write_test_file(td.path, "t.c", "this does not compile\n");
	write_test_file(
		td.path, "project.nour",
		"Library vl = { .sources = { \"v.c\" },\n"
		"    .before = { script(makes: \"made.txt\") { touch made.txt } } };\n"
		"Test unit = { .sources = { \"t.c\" }, .deps = { &vl } };\n"
		"Project P = { .targets = { &vl }, .tests = { &unit } };\n"
	);

	arena_scratch(a, 1024);
	const char *made = rnstr_path(&a, td.path, "made.txt", NULL);
	CliOutput	out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_NE(out.exit_code, 0);
	ASSERT_TRUE(fs_file_exists(made));
	ASSERT_TRUE(run_cli(td.path, "clean", &out));
	ASSERT_FALSE(fs_file_exists(made));
}

TEST(Actions, test_runs_the_before_actions_of_an_executable_it_tests)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "main.c", "int v(void);\nint main(void) { return v(); }\n");
	write_test_file(
		td.path, "t.c", "#include <nour/test.h>\nint v(void);\nTEST(a, b) { ASSERT_EQ(v(), 0); }\n"
	);
	write_test_file(
		td.path, "project.nour",
		"Action gen = script {\n\tmkdir -p gen\n\techo 'int v(void) { return 0; }' > gen/v.c\n};\n"
		"Executable app = { .root = \"main.c\", .sources = { \"gen/*.c\" }, .before = { &gen } };\n"
		"Test unit = { .sources = { \"t.c\" }, .deps = { &app } };\n"
		"Project P = { .targets = { &app }, .tests = { &unit } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
}

TEST(Actions, test_looks_for_a_prebuilt_library_after_the_before_actions)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "pre.c", "int pre(void) { return 0; }\n");
	write_test_file(td.path, "w.c", "int pre(void);\nint w(void) { return pre(); }\n");
	write_test_file(
		td.path, "t.c", "#include <nour/test.h>\nint w(void);\nTEST(a, b) { ASSERT_EQ(w(), 0); }\n"
	);
	write_test_file(
		td.path, "project.nour",
		"Action make_pre = script {\n\tcc -c pre.c -o pre.o\n\tar rcs libpre.a pre.o\n};\n"
		"Library pre = { .path = \"libpre.a\" };\n"
		"Library wrap = { .sources = { \"w.c\" }, .deps = { &pre }, .before = { &make_pre } };\n"
		"Test unit = { .sources = { \"t.c\" }, .deps = { &wrap } };\n"
		"Project P = { .targets = { &pre, &wrap }, .tests = { &unit } };\n"
	);

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "test", &out));
	ASSERT_EQ(out.exit_code, 0);
}
