#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1 // TIOCGWINSZ, hidden by _POSIX_C_SOURCE
#else
#define _DEFAULT_SOURCE 1
#endif

#include "fetchview.h"
#include "theme.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define SHOW_AFTER_MS  300 // a quicker fetch only flickers
#define QUIET_AFTER_MS 10000
#define FOLD_ABOVE	   6

typedef enum { WAITING, ACTIVE, DONE, FAILED } State;

typedef struct {
	char		name[64];
	char		rev[24];
	char		url[256];
	State		state;
	FetchStatus status; // of an active one; `phase` is its only pointer still good
	u64			bytes;
	f64			ms;
} Item;

static Item *items;
static usize count, cap;
static usize drawn; // lines the live view occupies
static f64	 started, ended;
static i32	 name_w, rev_w; // only widen, so nothing jumps sideways

// Empty while versions are looked up, so it is set again once the fetch begins.
static void set_rev(Item *it, const char *rev)
{
	// A commit hash would push every column off the screen.
	snprintf(it->rev, sizeof(it->rev), "%.*s", strlen(rev) == 40 ? 12 : 23, rev);
	rev_w = (i32)strlen(it->rev) > rev_w ? (i32)strlen(it->rev) : rev_w;
}

static Item *item(const char *name, const char *rev)
{
	for (usize i = 0; i < count; ++i) {
		if (strcmp(items[i].name, name) == 0) {
			return &items[i];
		}
	}
	if (count == cap) {
		cap = cap ? cap * 2 : 16;
		items = realloc(items, cap * sizeof(*items));
		if (!items) {
			abort();
		}
	}
	Item *it = &items[count++];
	*it		 = (Item){0};
	snprintf(it->name, sizeof(it->name), "%s", name);
	set_rev(it, rev);
	name_w = (i32)strlen(it->name) > name_w ? (i32)strlen(it->name) : name_w;
	return it;
}

static void format_size(char *out, usize cap_, u64 bytes)
{
	if (bytes >= 1024 * 1024) {
		snprintf(out, cap_, "%.1f MiB", (f64)bytes / (1024 * 1024));
	} else {
		snprintf(out, cap_, "%llu KiB", (unsigned long long)((bytes + 1023) / 1024));
	}
}

static void terminal_size(usize *columns, usize *rows)
{
	struct winsize w;
	bool known = ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0;
	*columns			 = known && w.ws_col ? w.ws_col : 80;
	*rows				 = known && w.ws_row ? w.ws_row : 24;
}

/* What follows the symbol. Live and finished lines share it, so the columns stay
 * where they are when the view comes down. */
static void print_body(
	const Item *it, const char *phase, const char *percent, const char *size, const char *rate,
	bool warn, f64 ms
) {
	usize columns, rows;
	terminal_size(&columns, &rows);
	// A narrow terminal loses speed first, then size, so a line never wraps.
	i32 speed_w = 13, size_w = 11;
	i32 fixed = 10 + name_w + 2 + rev_w + 2 + 11 + 5 + 8; // the first 10: "  ✓ fetch "
	if (fixed + size_w + speed_w > (i32)columns && !warn) {
		rate = "";
		speed_w = 0;
	}
	if (fixed + size_w + speed_w > (i32)columns) {
		size = "";
		size_w = 0;
	}
	printf(
		"%-*s  %s%-*s%s  %-11s%5s%*s%s%*s%s%s%7.1fs%s\n", name_w, it->name, th.dim, rev_w, it->rev,
		th.reset, phase, percent, size_w, size, warn ? th.amber : th.dim, speed_w, rate, th.reset,
		th.dim, ms / 1000.0, th.reset
	);
	drawn++;
}

// "waiting" has no time to show.
static void print_waiting(const Item *it)
{
	printf("%-*s  %s%-*s  waiting%s\n", name_w, it->name, th.dim, rev_w, it->rev, th.reset);
	drawn++;
}

static void print_live(const Item *it)
{
	const FetchStatus *s = &it->status;
	bool warn = s->quiet_ms >= QUIET_AFTER_MS;
	char percent[16] = "", rate[40] = ""; // GCC sizes %d for any int
	if (s->percent >= 0) {
		snprintf(percent, sizeof(percent), "%d%%", (int)s->percent);
	}
	if (warn) {
		snprintf(rate, sizeof(rate), "no data %.0fs", s->quiet_ms / 1000.0);
	} else {
		snprintf(rate, sizeof(rate), "%s", s->rate);
	}
	print_body(it, s->phase, percent, s->size, rate, warn, s->ms);
}

static void print_finished(const Item *it)
{
	if (it->state == FAILED) {
		printf(
			"  %s✗%s fetch %-*s  %s%-*s%s  %sfailed (%.1fs)%s\n", th.red, th.reset, name_w,
			it->name, th.dim, rev_w, it->rev, th.reset, th.red, it->ms / 1000.0, th.reset
		);
		return;
	}
	char size[24];
	format_size(size, sizeof(size), it->bytes);
	printf("  %s✓%s fetch ", th.emerald, th.reset);
	print_body(it, "", "", size, "", false, it->ms);
}

static const char *spinner(void)
{
	static const char *const frames[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
	return frames[(u64)(time_ms() / 80) % 10];
}

static void print_hint(const Item *it, const char *indent)
{
	if (it->status.quiet_ms >= QUIET_AFTER_MS) {
		printf("%s%s%s · Ctrl-C to stop%s\n", indent, th.dim, it->url, th.reset);
		drawn++;
	}
}

static void clear_live(void)
{
	if (drawn) {
		printf("\033[%zuA\033[J", drawn);
		drawn = 0;
	}
}

static void draw_tree(void)
{
	usize done = 0, waiting = 0, active = 0;
	u64 bytes = 0;
	for (usize i = 0; i < count; ++i) {
		done += items[i].state == DONE;
		waiting += items[i].state == WAITING;
		active += items[i].state == ACTIVE;
		bytes += items[i].bytes;
	}
	usize columns, rows;
	terminal_size(&columns, &rows);
	// The view must fit on screen, or the cursor cannot get back to its top.
	bool folded = count > FOLD_ABOVE || count + 4 > rows;

	printf(
		"  %s%-16s%s %s%zu/%zu  %.1fs%s\n", th.bold, "fetching", th.reset, th.dim, done, count,
		(time_ms() - started) / 1000.0, th.reset
	);
	drawn++;
	usize left = folded ? active + (done > 0) + (waiting > 0) : count;
	if (folded && done) {
		char size[24];
		format_size(size, sizeof(size), bytes);
		printf(
			"     %s%s%s %s✓%s %zu done  %s%s%s\n", th.dim, --left ? th.branch : th.corner,
			th.reset, th.emerald, th.reset, done, th.dim, size, th.reset
		);
		drawn++;
	}
	for (usize i = 0; i < count; ++i) {
		const Item *it = &items[i];
		if (folded && it->state != ACTIVE) {
			continue;
		}
		bool last = --left == 0;
		printf("     %s%s%s ", th.dim, last ? th.corner : th.branch, th.reset);
		if (it->state == WAITING) {
			printf("%s·%s ", th.dim, th.reset);
			print_waiting(it);
		} else if (it->state == ACTIVE) {
			printf("%s ", spinner());
			print_live(it);
			print_hint(it, last ? "          " : "     │    ");
		} else {
			char size[24];
			format_size(size, sizeof(size), it->bytes);
			bool ok = it->state == DONE;
			printf("%s%s%s ", ok ? th.emerald : th.red, ok ? "✓" : "✗", th.reset);
			print_body(it, "", "", ok ? size : "", "", false, it->ms);
		}
	}
	if (folded && waiting) {
		printf("     %s%s · %zu waiting%s\n", th.dim, th.corner, waiting, th.reset);
		drawn++;
	}
}

static void draw(void)
{
	clear_live();
	printf("\033[?7l"); // long lines are cut, not wrapped, so `drawn` stays true
	// One repository needs no tree.
	if (count == 1) {
		if (items[0].state == ACTIVE) {
			printf("  %s fetch ", spinner());
			print_live(&items[0]);
			print_hint(&items[0], "          ");
		}
	} else {
		draw_tree();
	}
	printf("\033[?7h");
	fflush(stdout);
}

void fetchview_queued(const char *name, const char *rev)
{
	item(name, rev);
}

void fetchview_begin(const char *name, const char *rev)
{
	if (!started) {
		started = time_ms();
	}
	Item *it = item(name, rev);
	set_rev(it, rev);
	it->state = ACTIVE;
	it->status = (FetchStatus){.percent = -1, .phase = "connecting"};
	if (!theme_has_color()) {
		printf("  fetch %s %s ...\n", it->name, it->rev);
		fflush(stdout);
	}
}

void fetchview_fetching(const FetchStatus *status)
{
	if (!started) {
		started = time_ms();
	}
	Item *it = item(status->name, status->rev);
	it->state = ACTIVE;
	it->status = *status;
	snprintf(it->url, sizeof(it->url), "%s", status->url);
	if (drawn || status->ms >= SHOW_AFTER_MS) {
		draw();
	}
}

void fetchview_end(const FetchEnd *end)
{
	ended = time_ms();
	if (!started) {
		started = ended - end->ms;
	}
	Item *it = item(end->name, end->rev);
	set_rev(it, end->rev);
	it->state = end->ok ? DONE : FAILED;
	it->bytes = end->bytes;
	it->ms = end->ms;
	if (!theme_has_color()) {
		print_finished(it);
		drawn = 0;
		fflush(stdout);
	} else if (drawn) {
		draw();
	}
}

void fetchview_finish(void)
{
	if (!count) {
		return;
	}
	clear_live();
	usize done = 0, failed = 0;
	u64 bytes = 0;
	for (usize i = 0; i < count; ++i) {
		done += items[i].state == DONE;
		failed += items[i].state == FAILED;
		bytes += items[i].bytes;
		// A pipe already has these lines; what never ran is left out.
		if (theme_has_color() && (items[i].state == DONE || items[i].state == FAILED)) {
			print_finished(&items[i]);
		}
	}
	// One repository's own line already says it all.
	if (done > 1 && !failed) {
		char size[24];
		format_size(size, sizeof(size), bytes);
		printf(
			"\n  %sFetched %zu repositories, %s, in %.1fs%s\n\n", th.dim, done, size,
			(ended - started) / 1000.0, th.reset
		);
	}
	fflush(stdout);
	count = drawn = 0;
	started = ended = 0;
	name_w = rev_w = 0;
}
