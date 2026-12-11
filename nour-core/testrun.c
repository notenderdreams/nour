#define _DEFAULT_SOURCE 1 // realpath on glibc, hidden by _POSIX_C_SOURCE
#include "testrun.h"
#include "fs.h"
#include "str.h"
#include "utils.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Runs test binaries in two steps. `--list` first names the cases a binary
 * will run, so a crash can be pinned on the case that was running and the
 * cases after it reported as not run; a file with no matching case is not run
 * at all. Then the binary runs with NOUR_TEST_REPORT pointing at a file it
 * writes one event per line to (see <nour/test.h>). */

typedef struct {
	const char		  *dir; // absolute project directory
	const char		  *runs_dir; // where each binary's output and report land
	const TestOptions *opts;
} RunEnv;

static const char *run_file(Arena *a, const RunEnv *env, const TestBinary *bin, const char *ext)
{
	return rnstr_path(
		a, env->runs_dir,
		rnstr_sprintf(a, "%s.%s.%s", bin->test->name, path_basename(bin->path), ext), NULL
	);
}

static const char *const *run_argv(Arena *a, const RunEnv *env, const TestBinary *bin, bool list)
{
	usize n_args = 0;
	while (env->opts->args && env->opts->args[n_args]) {
		n_args++;
	}

	const char **argv = arena_alloc(a, (n_args + 6) * sizeof(*argv));
	usize k = 0;
	argv[k++] = bin->path;
	if (list) {
		argv[k++] = "--list";
	}
	if (env->opts->filter && env->opts->filter[0]) {
		argv[k++] = "--filter";
		argv[k++] = env->opts->filter;
	}
	if (!list && n_args) {
		argv[k++] = "--";
		for (usize i = 0; i < n_args; ++i) {
			argv[k++] = env->opts->args[i];
		}
	}
	argv[k] = NULL;
	return argv;
}

static ProcSpec run_spec(Arena *a, const RunEnv *env, const TestBinary *bin, bool list)
{
	// A Test with `.data` runs inside it, and also finds it through NOUR_TEST_DATA.
	const char	*data = bin->test->data ? rnstr_path(a, env->dir, bin->test->data, NULL) : NULL;
	const char **vars = arena_alloc(a, 4 * sizeof(*vars));
	usize k = 0;
	if (!list) {
		vars[k++] = rnstr_sprintf(a, "NOUR_TEST_REPORT=%d", PROC_REPORT_FD);
	}
	// Set even without `.data`: an empty value hides one inherited from an outer run.
	vars[k++] = rnstr_sprintf(a, "NOUR_TEST_DATA=%s", data ? data : "");
	vars[k++] = rnstr_sprintf(a, "NOUR_MANIFEST_DIR=%s", env->dir);
	vars[k] = NULL;

	return (ProcSpec){
		.argv		 = run_argv(a, env, bin, list),
		.cwd		 = data ? data : env->dir,
		.env		 = vars,
		.out_path	 = run_file(a, env, bin, list ? "list" : "out"),
		.report_path = list ? NULL : run_file(a, env, bin, "report"),
	};
}

static char *read_or_empty(Arena *a, const char *path)
{
	char *text = NULL;
	Result r = fs_read_file(a, path, &text);
	result_free(&r);
	return text ? text : "";
}

static usize count_lines(const char *text)
{
	usize n = 0;
	for (; *text; ++text) {
		n += (*text == '\n');
	}
	return n;
}

// The cases `--list` names, all not run until the report says otherwise.
static Result list_cases(Arena *a, const RunEnv *env, FileResult *file)
{
	ProcSpec spec = run_spec(a, env, file->bin, true);
	i32 pid = 0;
	Try(proc_spawn(&spec, &pid));
	Try(proc_wait(pid, &pid, &file->exit));

	char *text = read_or_empty(a, spec.out_path);
	if (file->exit.signaled || file->exit.code != 0) {
		// It died before any case ran, such as in a constructor.
		file->status = FILE_CRASHED;
		file->output = text;
		return Ok(NULL);
	}

	file->cases = arena_alloc(a, (count_lines(text) + 1) * sizeof(*file->cases));
	for (char *line = text, *end; (end = strchr(line, '\n')); line = end + 1) {
		*end = '\0';
		if (line[0]) {
			file->cases[file->num_cases++] = (CaseResult){.id = line, .status = CASE_NOT_RUN};
		}
	}
	return Ok(NULL);
}

static CaseResult *find_case(FileResult *file, StrView id)
{
	for (usize i = 0; i < file->num_cases; ++i) {
		if (sv_eq(sv_fromc(file->cases[i].id), id)) {
			return &file->cases[i];
		}
	}
	return NULL;
}

// Up to `max` tab-separated fields of `line`; the last one keeps any rest.
static usize split_fields(char *line, char **fields, usize max)
{
	usize n = 0;
	fields[n++] = line;
	for (char *p = line; *p && n < max; ++p) {
		if (*p == '\t') {
			*p			= '\0';
			fields[n++] = p + 1;
		}
	}
	return n;
}

static void add_failure(Arena *a, CaseResult *c, const char *where, const char *message)
{
	CaseFailure *grown = arena_alloc(a, (c->num_failures + 1) * sizeof(*grown));
	if (c->num_failures) {
		memcpy(grown, c->failures, c->num_failures * sizeof(*grown));
	}
	grown[c->num_failures++] = (CaseFailure){.where = where, .message = message};
	c->failures = grown;
}

static void read_report(Arena *a, const char *text, FileResult *file)
{
	char *copy = rnstr_dup(a, text);
	CaseResult *running = NULL;
	for (char *line = copy, *end; (end = strchr(line, '\n')); line = end + 1) {
		*end			 = '\0';
		char *f[4] = {0};
		usize n = split_fields(line, f, 4);
		CaseResult *c = n >= 2 ? find_case(file, sv_fromc(f[1])) : NULL;
		if (!c) {
			continue;
		}

		if (strcmp(f[0], "start") == 0) {
			running = c;
			c->status = CASE_CRASHED; // until a result arrives
		} else if (strcmp(f[0], "failure") == 0 && n == 4) {
			add_failure(a, c, f[2], f[3]);
		} else if ((strcmp(f[0], "pass") == 0 || strcmp(f[0], "fail") == 0) && n >= 3) {
			c->status = (strcmp(f[0], "pass") == 0) ? CASE_PASSED : CASE_FAILED;
			c->ms = strtod(f[2], NULL);
			running = (running == c) ? NULL : running;
		} else if (strcmp(f[0], "skip") == 0) {
			c->status = CASE_SKIPPED;
			c->skip_reason = n >= 3 ? f[2] : "";
		}
	}

	bool any_failed = false;
	for (usize i = 0; i < file->num_cases; ++i) {
		any_failed |= file->cases[i].status == CASE_FAILED;
	}

	bool died = file->exit.signaled || running;
	if (died) {
		file->status = FILE_CRASHED;
	} else if (any_failed || file->exit.code != 0) {
		// A clean report with a failing exit, such as a leak found at exit.
		file->status = FILE_FAILED;
	} else {
		file->status = FILE_PASSED;
	}
}

/* ─── Scheduling ─── */

typedef struct {
	i32	  pid;
	usize file;
} Running;

static Result start_file(Arena *a, const RunEnv *env, TestSummary *s, usize i, Running *slot)
{
	ProcSpec spec = run_spec(a, env, s->files[i].bin, false);
	slot->file = i;
	return proc_spawn(&spec, &slot->pid);
}

static Result finish_one(Arena *a, const RunEnv *env, TestSummary *s, Running *running, usize *n)
{
	i32 pid = 0;
	ProcExit exit = {0};
	Try(proc_wait(-1, &pid, &exit));
	for (usize r = 0; r < *n; ++r) {
		if (running[r].pid != pid) {
			continue;
		}
		FileResult *file = &s->files[running[r].file];
		file->exit = exit;
		file->output = read_or_empty(a, run_file(a, env, file->bin, "out"));
		read_report(a, read_or_empty(a, run_file(a, env, file->bin, "report")), file);
		running[r] = running[--*n];
		break;
	}
	return Ok(NULL);
}

static Result run_files(Arena *a, const RunEnv *env, TestSummary *s)
{
	u32 jobs = env->opts->jobs ? env->opts->jobs : proc_cpu_count();
	Running *running = arena_alloc(a, jobs * sizeof(*running));
	usize num_running = 0;
	bool stop = false;

	for (usize i = 0; i < s->num_files; ++i) {
		FileResult *file = &s->files[i];
		if (file->status != FILE_PASSED) {
			continue; // crashed while listing, or filtered out
		}
		while (num_running == jobs) {
			Try(finish_one(a, env, s, running, &num_running));
		}
		for (usize k = 0; k < i && env->opts->fail_fast; ++k) {
			stop |= s->files[k].status == FILE_FAILED || s->files[k].status == FILE_CRASHED;
		}
		if (stop) {
			file->status = FILE_NOT_RUN;
			continue;
		}
		Try(start_file(a, env, s, i, &running[num_running++]));
	}
	while (num_running) {
		Try(finish_one(a, env, s, running, &num_running));
	}
	return Ok(NULL);
}

static void count(TestSummary *s)
{
	for (usize i = 0; i < s->num_files; ++i) {
		const FileResult *file = &s->files[i];
		// It died before naming its cases: the file is the crash.
		usize before = s->failed + s->crashed;
		s->crashed += file->status == FILE_CRASHED && !file->num_cases;
		for (usize c = 0; c < file->num_cases; ++c) {
			switch (file->cases[c].status) {
			case CASE_PASSED:
				s->passed++;
				break;
			case CASE_FAILED:
				s->failed++;
				break;
			case CASE_SKIPPED:
				s->skipped++;
				break;
			case CASE_CRASHED:
				s->crashed++;
				break;
			case CASE_NOT_RUN:
				s->not_run += file->status != FILE_FILTERED_OUT;
				break;
			}
		}
		// A failure no case carries must still fail the run.
		bool bad = file->status == FILE_FAILED || file->status == FILE_CRASHED;
		s->broken += bad && s->failed + s->crashed == before;
	}
}

Result testrun(
	const Project *proj, const char *project_dir, const TestOptions *opts, Arena *a,
	TestSummary *out
) {
	*out = (TestSummary){0};

	TestBinaries bins = {0};
	Try(build_tests(proj, project_dir, opts->test_name, opts->profile, a, &bins));

	char abs_dir[PATH_MAX];
	if (!realpath(project_dir, abs_dir)) {
		return Err(ERR_FILE_NOT_FOUND, project_dir);
	}
	RunEnv env = {
		.dir	  = rnstr_dup(a, abs_dir),
		.runs_dir = rnstr_path(a, abs_dir, ".nour", "test-runs", profile_name(opts->profile), NULL),
		.opts	  = opts,
	};
	Try(fs_create_dir(env.runs_dir));

	out->num_files = bins.count;
	out->files = arena_alloc(a, (bins.count ? bins.count : 1) * sizeof(*out->files));
	bool filtered = opts->filter && opts->filter[0];
	for (void **t = proj->tests; *t; ++t) {
		const Test *test = *t;
		bool selected = !opts->test_name || !opts->test_name[0] ||
						(test->name && strcmp(test->name, opts->test_name) == 0);
		if (selected && test->data && !fs_dir_exists(rnstr_path(a, env.dir, test->data, NULL))) {
			return Err(ERR_TEST_NO_DATA, test->name, test->data);
		}
	}
	for (usize i = 0; i < bins.count; ++i) {
		FileResult *file = &out->files[i];
		*file			 = (FileResult){.bin = &bins.items[i], .status = FILE_PASSED};
		Try(list_cases(a, &env, file));
		if (file->status == FILE_PASSED && filtered && !file->num_cases) {
			file->status = FILE_FILTERED_OUT;
		}
	}

	if (opts->list) {
		return Ok(NULL);
	}
	Try(run_files(a, &env, out));
	count(out);
	return Ok(NULL);
}
