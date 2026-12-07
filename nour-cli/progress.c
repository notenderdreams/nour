#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1 // TIOCGWINSZ, hidden by _POSIX_C_SOURCE
#else
#define _DEFAULT_SOURCE 1
#endif

#include "progress.h"
#include "theme.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MAX_DEPTH 16

static ProgressTotals totals;
static f64			  target_started;
static usize		  drawn; // lines the live area occupies

static void clear_live(void)
{
	if (drawn) {
		printf("\033[%zuA\033[J", drawn);
		drawn = 0;
	}
	fflush(stdout);
}

static void target_begin(void)
{
	target_started = time_ms();
}

// The live area must fit on screen, or the cursor cannot get back to its top.
static usize max_lines(void)
{
	struct winsize w;
	usize rows = (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_row) ? w.ws_row : 24;
	return rows > 8 ? rows - 4 : 4;
}

static i32 by_path(const void *a, const void *b)
{
	return strcmp(((const ActiveCompile *)a)->path, ((const ActiveCompile *)b)->path);
}

// Whether no later path has another entry in the directory `path[0..off]`.
static bool is_last_entry(const ActiveCompile *active, usize count, usize i, usize off, usize len)
{
	const char *path = active[i].path;
	for (usize j = i + 1; j < count; ++j) {
		const char *other = active[j].path;
		if (strncmp(other, path, off)) {
			continue;
		}
		bool same = !strncmp(other + off, path + off, len) &&
					(other[off + len] == '/' || !other[off + len]);
		if (!same) {
			return false;
		}
	}
	return true;
}

static void draw_tree(ActiveCompile *active, usize count)
{
	qsort(active, count, sizeof(*active), by_path);

	usize limit = max_lines();
	bool last[MAX_DEPTH] = {0};
	const char *prev = "";
	for (usize i = 0; i < count; ++i) {
		const char *path = active[i].path;
		usize off = 0;
		for (usize depth = 0; depth < MAX_DEPTH; ++depth) {
			const char *slash = depth + 1 < MAX_DEPTH ? strchr(path + off, '/') : NULL;
			usize len = slash ? (usize)(slash - (path + off)) : strlen(path + off);
			// A directory the previous path already opened is not repeated.
			if (!slash || strncmp(prev, path, off + len + 1)) {
				if (drawn >= limit) {
					printf("    %s+%zu more%s\n", th.dim, count - i, th.reset);
					drawn++;
					return;
				}
				last[depth] = is_last_entry(active, count, i, off, len);
				printf("    %s", th.dim);
				for (usize k = 0; k < depth; ++k) {
					fputs(last[k] ? "   " : "│  ", stdout);
				}
				printf("%s%s ", last[depth] ? "└─" : "├─", th.reset);
				if (slash) {
					printf("%s%.*s/%s\n", th.dim, (int)len, path + off, th.reset);
				} else {
					printf(
						"%-16s %s%.1fs%s\n", path + off, th.dim,
						(time_ms() - active[i].started) / 1000.0, th.reset
					);
				}
				drawn++;
			}
			if (!slash) {
				break;
			}
			off += len + 1;
		}
		prev = path;
	}
}

static void compiling(usize done, usize total, ActiveCompile *active, usize count)
{
	// Each target is a top directory of the tree, so equal paths of two targets stay apart.
	arena_scratch(a, 4096);
	for (usize i = 0; i < count; ++i) {
		active[i].path = rnstr_sprintf(&a, "%s/%s", active[i].target, active[i].path);
	}

	clear_live();
	printf("\033[?7l"); // long lines are cut, not wrapped, so `drawn` stays true
	// The header already ends in a blank line.
	if (totals.targets) {
		putchar('\n');
		drawn++;
	}
	printf(
		"  %s%-16s%s %s%zu/%zu  %.1fs%s\n", th.bold, "compiling", th.reset, th.dim, done, total,
		(time_ms() - target_started) / 1000.0, th.reset
	);
	drawn++;
	draw_tree(active, count);
	printf("\033[?7h");
	fflush(stdout);
}

static void compiler_output(const char *text)
{
	for (const char *w = text; (w = strstr(w, "warning:")); ++w) {
		totals.warnings++;
	}
	clear_live();
	fputs(text, stderr);
	fflush(stderr);
}

static void target_end(const char *target, usize compiled, usize reused, const char *outcome)
{
	clear_live();
	totals.targets++;
	totals.compiled += compiled;
	totals.reused += reused;

	if (!outcome && !compiled) {
		printf("  %scached    %-16s %zu reused%s\n", th.dim, target, reused, th.reset);
	} else {
		printf(
			"  %sok%s        %-16s %s%zu compiled, %zu reused%s%s (%.1fs)%s\n", th.emerald,
			th.reset, target, th.dim, compiled, reused, outcome ? ", " : "", outcome ? outcome : "",
			(time_ms() - target_started) / 1000.0, th.reset
		);
	}
	fflush(stdout); // keep order with compiler and linker output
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
	};
	totals = (ProgressTotals){0};
	drawn = 0;
	return &events;
}

ProgressTotals progress_totals(void)
{
	return totals;
}
