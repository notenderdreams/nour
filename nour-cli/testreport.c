#include "testreport.h"
#include "testfmt.h"
#include "fs.h"
#include "str.h"
#include "theme.h"
#include "ui.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>

static const char *signal_name(Arena *a, i32 sig)
{
	switch (sig) {
	case SIGSEGV:
		return "SIGSEGV";
	case SIGABRT:
		return "SIGABRT";
#ifdef SIGBUS
	case SIGBUS:
		return "SIGBUS";
#endif
	case SIGFPE:
		return "SIGFPE";
	case SIGILL:
		return "SIGILL";
#ifdef SIGKILL
	case SIGKILL:
		return "SIGKILL";
#endif
	case SIGTERM:
		return "SIGTERM";
	default:
		return rnstr_sprintf(a, "signal %d", sig);
	}
}

// `path` relative to `dir` when it lies inside it.
static const char *relative_path(const char *dir, const char *path)
{
	usize n = strlen(dir);
	return (strncmp(path, dir, n) == 0 && path[n] == '/') ? path + n + 1 : path;
}

static void print_output(const char *output)
{
	if (!output || !output[0]) {
		return;
	}
	printf("      %s── output ──%s\n", th.gray, th.reset);
	for (const char *line = output; *line;) {
		const char *end = strchr(line, '\n');
		usize len = end ? (usize)(end - line) : strlen(line);
		printf("      %s%.*s%s\n", th.gray, (int)len, line, th.reset);
		line += len + (end ? 1 : 0);
	}
}

static void print_case(Arena *a, const char *dir, const FileResult *file, const CaseResult *c)
{
	switch (c->status) {
	case CASE_PASSED:
		printf(
			"  %spass%s    %-40s %s%7.2f ms%s\n", th.green, th.reset, c->id, th.gray, c->ms,
			th.reset
		);
		break;
	case CASE_FAILED:
		printf(
			"  %sfail%s    %-40s %s%7.2f ms%s\n", th.red, th.reset, c->id, th.gray, c->ms, th.reset
		);
		break;
	case CASE_SKIPPED:
		printf("  %sskip    %s  skipped: %s%s\n", th.yellow, c->id, c->skip_reason, th.reset);
		break;
	case CASE_CRASHED:
		printf(
			"  %scrash   %s  CRASHED (%s)%s\n", th.red, c->id,
			file->exit.signaled ? signal_name(a, file->exit.signal) :
								  rnstr_sprintf(a, "exit code %d", file->exit.code),
			th.reset
		);
		break;
	case CASE_NOT_RUN:
		printf("  %snot run %s%s\n", th.gray, c->id, th.reset);
		break;
	}
	for (usize f = 0; f < c->num_failures; ++f) {
		printf(
			"      %s%s%s  %s\n", th.bold, relative_path(dir, c->failures[f].where), th.reset,
			c->failures[f].message
		);
	}
}

static void print_file(Arena *a, const char *dir, const FileResult *file, bool list)
{
	if (file->status == FILE_FILTERED_OUT || (file->status == FILE_NOT_RUN && !list)) {
		return;
	}
	printf(
		"\n  %s%sRunning%s %s\n", th.bold, th.teal, th.reset, relative_path(dir, file->bin->source)
	);
	for (usize i = 0; i < file->num_cases; ++i) {
		if (list) {
			printf("  %s\n", file->cases[i].id);
		} else {
			print_case(a, dir, file, &file->cases[i]);
		}
	}
	if (list) {
		return;
	}
	if (file->status == FILE_CRASHED && !file->num_cases) {
		printf(
			"  %scrash   crashed before any test ran (%s)%s\n", th.red,
			file->exit.signaled ? signal_name(a, file->exit.signal) :
								  rnstr_sprintf(a, "exit code %d", file->exit.code),
			th.reset
		);
	} else if (file->status == FILE_FAILED && !file->exit.signaled && file->exit.code != 0) {
		bool any_failed = false;
		for (usize i = 0; i < file->num_cases; ++i) {
			any_failed |= file->cases[i].status == CASE_FAILED;
		}
		if (!any_failed) {
			printf(
				"  %sfail    exited with code %d after its tests%s\n", th.red, file->exit.code,
				th.reset
			);
		}
	}
	if (file->status == FILE_FAILED || file->status == FILE_CRASHED) {
		print_output(file->output);
	}
}

void testreport_cases(Arena *a, const char *dir, const TestSummary *s, bool list)
{
	for (usize i = 0; i < s->num_files; ++i) {
		print_file(a, dir, &s->files[i], list);
	}
}

/* ─── Failures ─── */

#define BLOCK_WIDTH	  68
#define CONTEXT_LINES 2

// Splits "path:line". False when `where` carries no line.
static bool split_where(Arena *a, const char *where, const char **path, i32 *line)
{
	const char *colon = strrchr(where, ':');
	if (!colon || !colon[1]) {
		return false;
	}
	i32 n = 0;
	for (const char *p = colon + 1; *p; ++p) {
		if (*p < '0' || *p > '9') {
			return false;
		}
		n = n * 10 + (*p - '0');
	}
	*path = rnstr_sprintf(a, "%.*s", (int)(colon - where), where);
	*line = n;
	return n > 0;
}

// The failing line and the ones before it, read from the source. Quietly nothing when the
// file is gone: the location and the message are what matter.
static void print_excerpt(Arena *a, const char *dir, const char *path, i32 line)
{
	char *text = NULL;
	Result r = fs_read_file(a, path[0] == '/' ? path : rnstr_path(a, dir, path, NULL), &text);
	if (!r.ok) {
		result_free(&r);
		r = fs_read_file(a, path, &text);
		if (!r.ok) {
			result_free(&r);
			return;
		}
	}
	i32 first = line > CONTEXT_LINES ? line - CONTEXT_LINES : 1;
	i32 n = 1;
	bool any = false;
	for (const char *p = text; *p && n <= line; ++n) {
		const char *end = strchr(p, '\n');
		usize len = end ? (usize)(end - p) : strlen(p);
		if (n >= first) {
			bool at = n == line;
			printf("%s     %s %4d │ ", at ? th.red : "", at ? ">" : " ", n);
			for (usize k = 0; k < len; ++k) {
				if (p[k] == '\t') {
					printf("    ");
				} else if (p[k] != '\r') {
					putchar(p[k]);
				}
			}
			printf("%s\n", at ? th.reset : "");
			any = true;
		}
		p += len + (end ? 1 : 0);
	}
	if (any) {
		putchar('\n');
	}
}

// `n) label` at the left, `right` at the edge of the block.
static void print_header(usize n, const char *label, const char *right_color, const char *right)
{
	char num[24];
	snprintf(num, sizeof(num), "%zu) ", n);
	i32 pad = BLOCK_WIDTH - 2 - (i32)strlen(num) - (i32)strlen(label) - (i32)strlen(right);
	printf(
		"  %s%s%s%s%*s%s%s%s\n", th.bold, num, label, th.reset, pad > 2 ? pad : 2, "", right_color,
		right, th.reset
	);
}

static void print_message(const char *message)
{
	char text[4096];
	testfmt_message(text, sizeof(text), "     ", message);
	fputs(text, stdout);
}

static void print_failure(Arena *a, const char *dir, const CaseFailure *f)
{
	const char *path = NULL;
	i32 line = 0;
	printf("     %s%s%s\n\n", th.bold, relative_path(dir, f->where), th.reset);
	if (split_where(a, f->where, &path, &line)) {
		print_excerpt(a, dir, path, line);
	}
	print_message(f->message);
}

static const char *exit_reason(Arena *a, const FileResult *file)
{
	return file->exit.signaled ? signal_name(a, file->exit.signal) :
								 rnstr_sprintf(a, "exit code %d", file->exit.code);
}

static void
print_case_block(Arena *a, const char *dir, const FileResult *file, const CaseResult *c, usize n)
{
	if (c->status == CASE_CRASHED) {
		print_header(n, c->id, th.red, "CRASHED");
		printf("     %s%s%s\n\n", th.bold, relative_path(dir, file->bin->source), th.reset);
		printf("     %s: the test started and never finished\n", exit_reason(a, file));
		return;
	}
	char ms[32];
	ui_format_duration(ms, sizeof(ms), c->ms);
	print_header(n, c->id, th.gray, ms);
	if (!c->num_failures) {
		return;
	}
	for (usize f = 0; f < c->num_failures; ++f) {
		if (f) {
			putchar('\n');
		}
		print_failure(a, dir, &c->failures[f]);
	}
}

static bool has_bad_case(const FileResult *file)
{
	for (usize i = 0; i < file->num_cases; ++i) {
		if (file->cases[i].status == CASE_FAILED || file->cases[i].status == CASE_CRASHED) {
			return true;
		}
	}
	return false;
}

// The file as a whole failed, with no case to blame: counted the way testrun counts it.
static bool failed_outside_cases(const FileResult *file)
{
	bool bad = file->status == FILE_FAILED || file->status == FILE_CRASHED;
	return bad && !has_bad_case(file);
}

void testreport_failures(Arena *a, const char *dir, const TestSummary *s)
{
	usize total = 0;
	for (usize i = 0; i < s->num_files; ++i) {
		const FileResult *file = &s->files[i];
		for (usize c = 0; c < file->num_cases; ++c) {
			total += file->cases[c].status == CASE_FAILED || file->cases[c].status == CASE_CRASHED;
		}
		total += failed_outside_cases(file);
	}
	if (!total) {
		return;
	}

	printf("\n  %sFailures (%zu)%s\n", th.bold, total, th.reset);
	usize n = 0;
	for (usize i = 0; i < s->num_files; ++i) {
		const FileResult *file = &s->files[i];
		for (usize c = 0; c < file->num_cases; ++c) {
			const CaseResult *cr = &file->cases[c];
			if (cr->status == CASE_FAILED || cr->status == CASE_CRASHED) {
				putchar('\n');
				print_case_block(a, dir, file, cr, ++n);
			}
		}
		if (failed_outside_cases(file)) {
			const char *name = relative_path(dir, file->bin->source);
			putchar('\n');
			if (file->status == FILE_CRASHED) {
				print_header(++n, name, th.red, "CRASHED");
				printf("     %s: crashed before any test ran\n", exit_reason(a, file));
			} else {
				print_header(++n, name, th.red, "outside tests");
				printf(
					"     %s after its tests\n",
					file->exit.signaled ?
						rnstr_sprintf(a, "killed by %s", signal_name(a, file->exit.signal)) :
						rnstr_sprintf(a, "exited with code %d", file->exit.code)
				);
			}
		}
		if (file->status == FILE_FAILED || file->status == FILE_CRASHED) {
			putchar('\n');
			print_output(file->output);
		}
	}
}

/* ─── Modules ─── */

typedef struct {
	usize passed, failed, crashed, skipped, not_run, total;
	f64	  ms;
} ModuleCounts;

static bool module_ran(const FileResult *file)
{
	return file->status != FILE_FILTERED_OUT && file->status != FILE_NOT_RUN;
}

static ModuleCounts count_module(const FileResult *file)
{
	ModuleCounts m = {.total = file->num_cases};
	for (usize i = 0; i < file->num_cases; ++i) {
		const CaseResult *c = &file->cases[i];
		m.ms += c->ms;
		switch (c->status) {
		case CASE_PASSED:
			m.passed++;
			break;
		case CASE_FAILED:
			m.failed++;
			break;
		case CASE_CRASHED:
			m.crashed++;
			break;
		case CASE_SKIPPED:
			m.skipped++;
			break;
		case CASE_NOT_RUN:
			m.not_run++;
			break;
		}
	}
	return m;
}

// `2 failed, 1 skipped`: only what is not zero.
static void print_module_detail(const FileResult *file, const ModuleCounts *m)
{
	const char *sep = "";
	const struct {
		usize n;
		const char *what;
	} parts[] = {
		{m->failed, "failed"},
		{m->crashed, "crashed"},
		{m->not_run, "not run"},
		{m->skipped, "skipped"}
	};
	for (usize i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
		if (parts[i].n) {
			printf("%s%zu %s", sep, parts[i].n, parts[i].what);
			sep = ", ";
		}
	}
	if (!m->failed && !m->crashed && file->status != FILE_PASSED) {
		printf(
			"%s%s", sep,
			file->status == FILE_CRASHED ? "crashed before any test ran" :
										   "failed outside its tests"
		);
	}
}

static bool module_bad(const FileResult *file)
{
	return file->status == FILE_FAILED || file->status == FILE_CRASHED;
}

// `tests/parser.c` with the directory plain, a dim `/` and the file name in bold; returns the
// columns used.
static usize print_module_name(const char *path)
{
	const char *slash = strrchr(path, '/');
	if (!slash) {
		printf("%s%s%s", th.bold, path, th.reset);
		return strlen(path);
	}
	printf(
		"%.*s%s/%s%s%s%s", (int)(slash - path), path, th.dim, th.reset, th.bold, slash + 1, th.reset
	);
	return strlen(path);
}

static usize digits(usize n)
{
	usize d = 1;
	for (; n >= 10; n /= 10) {
		d++;
	}
	return d;
}

static bool same_test(const FileResult *a, const FileResult *b)
{
	return a->bin->test == b->bin->test;
}

// A Test's files, in order: a row for each that failed, then one line of those that passed.
static void print_test_modules(
	const char *dir, const TestSummary *s, usize first, usize width, usize wr, usize wm, bool indent
) {
	const char *pad = indent ? "  " : "";
	bool any_bad = false;
	for (usize i = first; i < s->num_files; ++i) {
		const FileResult *file = &s->files[i];
		if (!same_test(file, &s->files[first]) || !module_ran(file) || !module_bad(file)) {
			continue;
		}
		ModuleCounts m = count_module(file);
		const char	*path = relative_path(dir, file->bin->source);
		printf("%s  %s%sfail%s  ", pad, th.red, th.bold, th.reset);
		usize used = print_module_name(path);
		printf(
			"%*s  %*zu/%-*zu  %s%*.0f ms%s  ", (int)(width - used), "", (int)wr, m.passed, (int)wr,
			m.total, th.gray, (int)wm, m.ms, th.reset
		);
		print_module_detail(file, &m);
		putchar('\n');
		any_bad = true;
	}
	bool first_pass = true;
	for (usize i = first; i < s->num_files; ++i) {
		const FileResult *file = &s->files[i];
		if (!same_test(file, &s->files[first]) || !module_ran(file) || module_bad(file)) {
			continue;
		}
		if (first_pass) {
			printf("%s%s  %spass%s  ", any_bad ? "\n" : "", pad, th.green, th.reset);
			first_pass = false;
		} else {
			printf("   ");
		}
		print_module_name(relative_path(dir, file->bin->source));
		printf(" %s%zu%s", th.gray, file->num_cases, th.reset);
	}
	if (!first_pass) {
		putchar('\n');
	}
}

void testreport_modules(Arena *a, const char *dir, const TestSummary *s)
{
	(void)a;
	usize ran = 0, bad = 0, width = 0, wr = 1, wm = 1;
	usize tests = 0;
	for (usize i = 0; i < s->num_files; ++i) {
		const FileResult *file = &s->files[i];
		if (!module_ran(file)) {
			continue;
		}
		ran++;
		bad += module_bad(file);
		ModuleCounts m = count_module(file);
		usize len = strlen(relative_path(dir, file->bin->source));
		width = len > width ? len : width;
		wr = digits(m.total) > wr ? digits(m.total) : wr;
		wm = digits((usize)m.ms) > wm ? digits((usize)m.ms) : wm;
		bool first_of_test = true;
		for (usize j = 0; j < i; ++j) {
			first_of_test &= !(module_ran(&s->files[j]) && same_test(&s->files[j], file));
		}
		tests += first_of_test;
	}
	if (!bad) {
		return;
	}

	printf("\n  %sModules%s  %zu of %zu passed everything\n", th.bold, th.reset, ran - bad, ran);
	for (usize i = 0; i < s->num_files; ++i) {
		const FileResult *file = &s->files[i];
		bool first_of_test = module_ran(file);
		for (usize j = 0; j < i; ++j) {
			first_of_test &= !(module_ran(&s->files[j]) && same_test(&s->files[j], file));
		}
		if (!first_of_test) {
			continue;
		}
		usize count = 0, wrong = 0;
		for (usize j = i; j < s->num_files; ++j) {
			if (module_ran(&s->files[j]) && same_test(&s->files[j], file)) {
				count++;
				wrong += module_bad(&s->files[j]);
			}
		}
		if (tests > 1) {
			printf(
				"\n  %s%s%s  %s%zu of %zu passed everything%s\n", th.bold, file->bin->test->name,
				th.reset, th.gray, count - wrong, count, th.reset
			);
		} else {
			putchar('\n');
		}
		print_test_modules(dir, s, i, width, wr, wm, tests > 1);
	}
}

/* ─── Verdict ─── */

static void print_count(const char *color, usize n, const char *what)
{
	if (n) {
		printf("   %s%zu %s%s", color, n, what, th.reset);
	}
}

void testreport_verdict(const TestSummary *s, f64 ms)
{
	usize total = s->passed + s->failed + s->skipped + s->crashed + s->not_run;
	bool ok = !s->failed && !s->crashed && !s->broken;
	char duration[32];
	ui_format_duration(duration, sizeof(duration), ms);

	printf(
		"\n  %s%s%s%s  %zu total", th.bold, ok ? th.green : th.red,
		ok ? "PASSED:" : "FAILED:", th.reset, total
	);
	printf(
		"   %s%zu passed%s", th.green, s->passed, th.reset
	); // even 0: the total is not the whole story
	print_count(th.red, s->crashed, "crashed");
	print_count(th.red, s->failed, "failed");
	print_count(th.yellow, s->skipped, "skipped");
	print_count(th.yellow, s->not_run, "not run");
	print_count(th.red, s->broken, "outside tests");
	printf("     %s%s%s\n", th.gray, duration, th.reset);
}
