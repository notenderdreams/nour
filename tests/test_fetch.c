#include "support.h"
#include "arena.h"
#include "fs.h"
#include "gits.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What fetching tells whoever draws it. Repositories are local bare ones; a
 * stand-in `git` on PATH plays a slow or a password-protected server. */

static FetchStatus read_progress(const char *output)
{
	FetchStatus s = {.phase = "connecting", .percent = -1};
	gits_read_progress(output, &s);
	return s;
}

TEST(Fetch, reads_phase_percent_size_and_rate_from_git)
{
	FetchStatus s = read_progress(
		"remote: Enumerating objects: 9, done.\n"
		"Receiving objects:  12% (1/9)\r"
		"Receiving objects:  45% (45/100), 1.20 MiB | 600.00 KiB/s\r"
	);
	ASSERT_STR_EQ(s.phase, "downloading");
	ASSERT_EQ(s.percent, 45);
	ASSERT_STR_EQ(s.size, "1.20 MiB");
	ASSERT_STR_EQ(s.rate, "600.00 KiB/s");

	s = read_progress(
		"Receiving objects: 100% (9/9), 29.50 MiB | 3.30 MiB/s, done.\n"
		"Resolving deltas:  81% (30/37)\r"
	);
	ASSERT_STR_EQ(s.phase, "unpacking");
	ASSERT_EQ(s.percent, 81);
	ASSERT_STR_EQ(s.size, "29.50 MiB"); // what arrived stays known
	ASSERT_STR_EQ(s.rate, ""); // nothing is arriving any more

	s = read_progress("From file:///x\n * branch main -> FETCH_HEAD\n");
	ASSERT_STR_EQ(s.phase, "connecting");
	ASSERT_EQ(s.percent, -1);
}

/* What the events were told, one word each, and the last status seen. */
static char		   told[2048];
static FetchStatus last_status;
static u64		   fetched_bytes;
static bool		   fetched_ok;

static void say(const char *what, const char *name)
{
	usize n = strlen(told);
	snprintf(told + n, sizeof(told) - n, "%s:%s ", what, name);
}

static void queued(const char *name, const char *rev)
{
	(void)rev;
	say("queued", name);
}

static void begin(const char *name, const char *rev)
{
	(void)rev;
	say("begin", name);
}

static void fetching(const FetchStatus *s)
{
	// Once per phase, not once per tick.
	if (strcmp(s->phase, last_status.phase ? last_status.phase : "") != 0) {
		say("phase", s->phase);
	}
	last_status = *s;
}

static void end(const FetchEnd *e)
{
	fetched_bytes = e->bytes;
	fetched_ok = e->ok;
	say(e->ok ? "ok" : "failed", e->name);
}

static void finished(void)
{
	say("finished", "");
}

static const BuildEvents RECORD = {
	.fetch_queued = queued,
	.fetch_begin  = begin,
	.fetching	  = fetching,
	.fetch_end	  = end,
	.fetches_end  = finished,
};

// A `git` that runs `before` ahead of every fetch, then the real one.
static void fake_git(const char *dir, const char *before)
{
	arena_scratch(a, 4096);
	const char *real = fs_find_program(&a, "git");
	write_test_script(
		dir, "bin/git",
		rnstr_sprintf(
			&a, "#!/bin/sh\ncase \" $* \" in *' fetch '*)\n%s\n;; esac\nexec '%s' \"$@\"\n", before,
			real
		)
	);
}

// Checks out `url` at `rev` into <dir>/app as the Git `hello`, with `events`.
static Result checkout(const char *dir, const char *url, const char *rev, bool fake)
{
	arena_scratch(a, 8192);
	Git g = {.name = "hello", .url = url, .rev = rev};
	Git *gits[] = {&g, NULL};
	Project proj = {.name = "p", .gits = gits};
	const char *app = rnstr_path(&a, dir, "app", NULL);
	Result made = fs_create_dir(app);
	if (!made.ok) {
		return made;
	}
	made = fs_create_dir(rnstr_path(&a, app, ".nour", NULL));
	if (!made.ok) {
		return made;
	}

	const char *path = rnstr_dup(&a, getenv("PATH"));
	if (fake) {
		setenv("PATH", rnstr_sprintf(&a, "%s/bin:%s", dir, path), 1);
	}
	told[0] = '\0';
	last_status = (FetchStatus){0};
	fetched_bytes = 0;
	const char *out = NULL;
	Result r = gits_checkout(&a, &proj, app, &g, g.name, &RECORD, &out);
	setenv("PATH", path, 1);
	return r;
}

TEST(Fetch, tells_the_start_the_progress_and_the_end)
{
	TMPDIR_AUTO(td);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	fake_git(
		td.path,
		"printf 'Receiving objects:  45%% (45/100), 1.20 MiB | 600.00 KiB/s\\r' >&2\n"
		"sleep 0.5"
	);

	Result r = checkout(td.path, url, "v7", true);
	ASSERT_RESULT_OK(r);
	ASSERT_STR_CONTAINS(told, "begin:hello phase:connecting ");
	ASSERT_STR_CONTAINS(told, "phase:checking out ok:hello ");
	ASSERT_TRUE(fetched_ok);
	ASSERT_TRUE(fetched_bytes > 0);

	// Already there: nothing is fetched, so nothing is told.
	r = checkout(td.path, url, "v7", false);
	ASSERT_RESULT_OK(r);
	ASSERT_STR_EQ(told, "");
}

TEST(Fetch, git_that_must_ask_runs_again_with_the_view_down)
{
	TMPDIR_AUTO(td);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	// Like a server wanting a password: it fails while git may not prompt.
	fake_git(
		td.path,
		"if [ \"$GIT_TERMINAL_PROMPT\" = 0 ]; then\n"
		"  echo \"fatal: could not read Username: terminal prompts disabled\" >&2\n"
		"  exit 128\nfi"
	);

	Result r = checkout(td.path, url, "v7", true);
	ASSERT_RESULT_OK(r);
	const char *down = strstr(told, "finished:");
	ASSERT_NOT_NULL(down);
	ASSERT_NOT_NULL(strstr(down, "ok:hello"));
}

TEST(Fetch, a_failure_is_told_and_its_reason_is_not_a_progress_line)
{
	TMPDIR_AUTO(td);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	fake_git(td.path, "echo 'remote: Enumerating objects: 3, done.' >&2");

	Result r = checkout(td.path, url, "nope", true);
	ASSERT_FALSE(r.ok);
	ASSERT_STR_CONTAINS(r.error, "couldn't find remote ref nope");
	ASSERT_NULL(strstr(r.error, "Enumerating"));
	result_free(&r);
	ASSERT_STR_CONTAINS(told, "failed:hello");
}

TEST(Fetch, a_pipe_gets_a_line_at_each_end_and_a_summary_for_several)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char url[700];
	git_hello(td.path, 7, url, sizeof(url));
	write_git_app(td.path, w.cc, url, "v7");

	CliOutput out;
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "  fetch hello v7 ...\n");
	ASSERT_STR_CONTAINS(out.stdout_str, "✓ fetch hello  v7");
	ASSERT_NULL(strstr(out.stdout_str, "Fetched ")); // one needs no total
	ASSERT_NULL(strstr(out.stdout_str, "\033"));

	// Two repositories get a total.
	arena_scratch(a, 4096);
	write_test_file(
		td.path, "project.nour",
		rnstr_sprintf(
			&a,
			"Git one = git(\"%s\", \"v7\");\nGit two = git(\"%s\", \"main\");\n"
			"Library a = {\n    .from = &one,\n    .public_includes = { \"include\" },\n};\n"
			"Library b = {\n    .from = &two,\n    .public_includes = { \"include\" },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &a, &b },\n};\n",
			url, url, w.cc
		)
	);
	ASSERT_TRUE(run_cli(td.path, "build", &out));
	ASSERT_EQ(out.exit_code, 0);
	ASSERT_STR_CONTAINS(out.stdout_str, "Fetched 2 repositories, ");
}
