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
#ifndef _WIN32
#include <sys/ioctl.h>
#endif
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
#ifdef _WIN32
	return 20;
#else
	struct winsize w;
	usize rows = (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_row) ? w.ws_row : 24;
	return rows > 8 ? rows - 4 : 4;
#endif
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

/* A Library's CMake build: one line per step, the build's with a bar of CMake's
 * own count. Drawn as one write over the last frame, so it does not flicker. */
enum { STEP_CONFIGURE, STEP_BUILD, STEP_INSTALL, STEP_COUNT };
#define BAR_W 24
static const char *const step_names[STEP_COUNT] = {"configure", "build", "install"};
typedef struct {
	char  name[64];
	char  tool[16];
	usize first; // the first step the tool has: vcpkg only installs
	f64	  began;
	f64	  ms[STEP_COUNT]; // of each step, once it ended
	bool  done[STEP_COUNT];
	i32	  current;
	i32	  percent;
	char  file[64];
	f64	  step_ms;
} RecipeView;
static RecipeView recipe;

static usize recipe_line(char *out, usize cap, usize step, f64 now)
{
	const char *name = step_names[step];
	if (recipe.done[step]) {
		return (usize)snprintf(
			out, cap, "    %s%-9s  done  %.1fs%s", th.dim, name, recipe.ms[step] / 1000.0, th.reset
		);
	}
	if ((i32)step != recipe.current) {
		return (usize)snprintf(out, cap, "    %s%-9s  waiting%s", th.dim, name, th.reset);
	}
	if (step != STEP_BUILD) {
		return (usize)snprintf(
			out, cap, "    %-9s  %srunning  %.1fs%s", name, th.dim, recipe.step_ms / 1000.0,
			th.reset
		);
	}
	i32 pct = recipe.percent < 0 ? 0 : recipe.percent;
	i32 filled = pct * BAR_W / 100;
	char eta[24] = "";
	if (pct >= 10 && pct < 100) {
		snprintf(eta, sizeof(eta), "~%.0fs left", recipe.step_ms * (100 - pct) / pct / 1000.0);
	}
	(void)now;
	return (usize)snprintf(
		out, cap, "    %-9s  [%.*s%s%.*s%s] %s%3d%%%s  %s%-24s %s%s", name, filled,
		"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx", th.dim, BAR_W - filled,
		"................................", th.reset, th.bold, pct, th.reset, th.dim, recipe.file,
		eta, th.reset
	);
}

static void recipe_draw(void)
{
	char frame[1024];
	usize n = 0;
	if (drawn) {
		n += (usize)snprintf(frame + n, sizeof(frame) - n, "\033[%zuA", drawn);
	}
	f64 now = time_ms();
	n += (usize)snprintf(
		frame + n, sizeof(frame) - n, "  %s%s %s%s  %s%.1fs%s\033[K\n", th.bold, recipe.tool,
		recipe.name, th.reset, th.dim, (now - recipe.began) / 1000.0, th.reset
	);
	for (usize i = recipe.first; i < STEP_COUNT; ++i) {
		n += recipe_line(frame + n, sizeof(frame) - n, i, now);
		n += (usize)snprintf(frame + n, sizeof(frame) - n, "\033[K\n");
	}
	drawn = 1 + STEP_COUNT - recipe.first;
	fputs("\033[?7l", stdout); // long lines are cut, not wrapped, so `drawn` stays true
	fputs(frame, stdout);
	fputs("\033[?7h", stdout);
	fflush(stdout);
}

static void recipe_begin(const char *name, const char *tool)
{
	fetchview_finish();
	clear_live();
	bool vcpkg = strcmp(tool, "vcpkg") == 0;
	recipe = (RecipeView){
			.began	 = time_ms(),
			.current = vcpkg ? STEP_INSTALL : STEP_CONFIGURE,
			.percent = -1,
			.first	 = vcpkg ? STEP_INSTALL : STEP_CONFIGURE,
	};
	snprintf(recipe.name, sizeof(recipe.name), "%s", name);
	snprintf(recipe.tool, sizeof(recipe.tool), "%s", tool);
}

static void recipe_step(const RecipeStatus *st)
{
	usize step = 0;
	while (step + 1 < STEP_COUNT && strcmp(st->step, step_names[step]) != 0) {
		step++;
	}
	recipe.current = (i32)step;
	recipe.step_ms = st->ms;
	if (st->done) {
		recipe.done[step] = true;
		recipe.ms[step] = st->ms;
		recipe.current = (i32)step + 1;
		recipe.step_ms = 0; // the next step has not begun
	} else if (step == STEP_BUILD) {
		recipe.percent = st->percent;
		snprintf(recipe.file, sizeof(recipe.file), "%s", st->file);
	}
	if (theme_has_color()) {
		fetchview_finish();
		recipe_draw();
	}
}

static void recipe_end(const char *name, bool ok, f64 ms)
{
	clear_live();
	if (!ok) {
		return; // the error says what failed
	}
	if (recipe.first == STEP_INSTALL) {
		printf(
			"  %sok%s        %-16s %sinstall %.1fs (%s)%s\n", th.emerald, th.reset, name, th.dim,
			recipe.ms[STEP_INSTALL] / 1000.0, recipe.tool, th.reset
		);
	} else {
		printf(
			"  %sok%s        %-16s %sconfigure %.1fs, build %.1fs, install %.1fs (%.1fs)%s\n",
			th.emerald, th.reset, name, th.dim, recipe.ms[STEP_CONFIGURE] / 1000.0,
			recipe.ms[STEP_BUILD] / 1000.0, recipe.ms[STEP_INSTALL] / 1000.0, ms / 1000.0, th.reset
		);
	}
	fflush(stdout);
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
		.recipe_begin	 = recipe_begin,
		.recipe_step	 = recipe_step,
		.recipe_end		 = recipe_end,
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
