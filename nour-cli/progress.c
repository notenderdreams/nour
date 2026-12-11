#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1 // TIOCGWINSZ, hidden by _POSIX_C_SOURCE
#else
#define _DEFAULT_SOURCE 1
#endif

#include "progress.h"
#include "fetchview.h"
#include "theme.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static ProgressTotals totals;
/* When the time on the next status line starts: the build's first target_begin,
 * then each status line. Targets compile together, so one target's own compile
 * time is unknown; this way the status lines add up to the build's time. */
static f64	 since;
static bool	 timing;
static usize drawn; // lines the live area occupies
// Columns only widen during a build, so times do not jump sideways between frames.
static i32 target_w, path_w;

static void clear_live(void)
{
	if (drawn) {
		printf("\033[%zuA\033[J", drawn);
		drawn = 0;
	}
	fflush(stdout);
}

// Every target begins while the build is planned, before anything compiles.
static void target_begin(void)
{
	fetchview_finish();
	if (!timing) {
		since = time_ms();
		timing = true;
	}
}

// The live area must fit on screen, or the cursor cannot get back to its top.
static usize max_lines(void)
{
	struct winsize w;
	usize rows = (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_row) ? w.ws_row : 24;
	return rows > 8 ? rows - 4 : 4;
}

static i32 by_target_then_path(const void *a, const void *b)
{
	const ActiveCompile *x = a, *y = b;
	i32 c = strcmp(x->target, y->target);
	return c ? c : strcmp(x->path, y->path);
}

static void widen(i32 *w, const char *text, i32 cap)
{
	i32 len = (i32)strlen(text);
	len = len < cap ? len : cap;
	*w		= len > *w ? len : *w;
}

// One line per running file with its target before it, so equal paths of two targets stay apart.
static void draw_files(ActiveCompile *active, usize count)
{
	qsort(active, count, sizeof(*active), by_target_then_path);

	usize limit = max_lines();
	for (usize i = 0; i < count; ++i) {
		widen(&target_w, active[i].target, 24);
		widen(&path_w, active[i].path, 48);
	}
	for (usize i = 0; i < count; ++i) {
		if (drawn >= limit) {
			printf("    %s+%zu more%s\n", th.dim, count - i, th.reset);
			drawn++;
			return;
		}
		printf(
			"    %s%s %-*.*s%s  %-*.*s  %s%.1fs%s\n", th.dim, i + 1 == count ? "└─" : "├─",
			target_w, target_w, active[i].target, th.reset, path_w, path_w, active[i].path, th.dim,
			(time_ms() - active[i].started) / 1000.0, th.reset
		);
		drawn++;
	}
}

static void compiling(usize done, usize total, ActiveCompile *active, usize count)
{
	fetchview_finish();
	clear_live();
	printf("\033[?7l"); // long lines are cut, not wrapped, so `drawn` stays true
	printf(
		"  %s%-16s%s %s%zu/%zu  %.1fs%s\n", th.bold, "compiling", th.reset, th.dim, done, total,
		(time_ms() - since) / 1000.0, th.reset
	);
	drawn++;
	draw_files(active, count);
	printf("\033[?7h");
	fflush(stdout);
}

static void compiler_output(const char *text)
{
	fetchview_finish();
	for (const char *w = text; (w = strstr(w, "warning:")); ++w) {
		totals.warnings++;
	}
	clear_live();
	fputs(text, stderr);
	fflush(stderr);
}

static void target_end(const char *target, usize compiled, usize reused, const char *outcome)
{
	fetchview_finish();
	clear_live();
	totals.targets++;
	totals.compiled += compiled;
	totals.reused += reused;

	f64 now = time_ms();
	if (!outcome && !compiled) {
		printf("  %scached    %-16s %zu reused%s\n", th.dim, target, reused, th.reset);
	} else {
		printf(
			"  %sok%s        %-16s %s%zu compiled, %zu reused%s%s (%.1fs)%s\n", th.emerald,
			th.reset, target, th.dim, compiled, reused, outcome ? ", " : "", outcome ? outcome : "",
			(now - since) / 1000.0, th.reset
		);
	}
	since = now;
	fflush(stdout); // keep order with compiler and linker output
}

// After actions sit under their target's status line.
static const char *action_indent(bool after)
{
	return after ? "      " : "  ";
}

// Only a terminal shows the action that is running; a log gets its line when it ends.
static void action_begin(const char *name, bool after)
{
	fetchview_finish();
	clear_live();
	printf("%s%s▸ %-18s running%s\n", action_indent(after), th.dim, name, th.reset);
	drawn++;
	fflush(stdout);
}

static void action_end(const ActionEnd *end)
{
	fetchview_finish();
	clear_live();
	const char *indent = action_indent(end->after);
	switch (end->outcome) {
	case ACTION_RAN:
		printf(
			"%s%s▸%s %-18s %s%.1fs%s\n", indent, th.emerald, th.reset, end->name, th.dim,
			end->ms / 1000.0, th.reset
		);
		break;
	case ACTION_SKIPPED:
		printf(
			"%s%s▸ %-18s skipped (%s)%s\n", indent, th.dim, end->name,
			end->reason ? end->reason : "up to date", th.reset
		);
		break;
	case ACTION_FAILED:
		printf(
			"%s%s✗%s %-18s %sfailed (%.1fs)%s\n", indent, th.red, th.reset, end->name, th.red,
			end->ms / 1000.0, th.reset
		);
		break;
	}
	fflush(stdout);
	if (end->output && end->output[0]) {
		fputs(end->output, stderr);
		fflush(stderr);
	}
	// An after action's time is not the next target's.
	if (timing) {
		since = time_ms();
	}
}

const BuildEvents *progress_start(void)
{
	static BuildEvents events;
	events = (BuildEvents){
		.target_begin = target_begin,
		// Only a terminal can be redrawn.
		.compiling		 = theme_has_color() ? compiling : NULL,
		.compiler_output = compiler_output,
		.compiles_end	 = clear_live,
		.target_end		 = target_end,
		.action_begin	 = theme_has_color() ? action_begin : NULL,
		.action_end		 = action_end,
		.fetch_queued	 = theme_has_color() ? fetchview_queued : NULL,
		.fetch_begin	 = fetchview_begin,
		.fetching		 = theme_has_color() ? fetchview_fetching : NULL,
		.fetch_end		 = fetchview_end,
		.fetches_end	 = fetchview_finish,
	};
	totals = (ProgressTotals){0};
	timing = false;
	drawn = 0;
	target_w = path_w = 0;
	return &events;
}

ProgressTotals progress_totals(void)
{
	return totals;
}
