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

/* ─── after:, in:, env:, #! and {exe:} ─── */

TEST(Actions, after_chain_runs_first_and_a_shared_action_runs_once)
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
	ASSERT_STR_EQ(marker(&a, td.path), "fetch\ngen\ndocs\n");

	// By name, the chain runs too.
	ASSERT_TRUE(run_cli(td.path, "docs", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_EQ(marker(&a, td.path), "fetch\ngen\ndocs\nfetch\ngen\ndocs\n");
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
		"Executable app = {\n\t.root = \"main.c\",\n\t.before = { &gen },\n"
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
	arena_scratch(a);
	ASSERT_STR_EQ(marker(&a, td.path), "perl debug\npython app\n");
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
