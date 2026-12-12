#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1 // TIOCGWINSZ, hidden by _POSIX_C_SOURCE
#else
#define _DEFAULT_SOURCE 1
#endif

#include "testview.h"
#include "theme.h"
#include "utils.h"

#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define SLOW_MS		  3000.0
#define REDRAW_MS	  100.0
#define LOCATION_COL  76
#define MAX_ACTIVE	  128
#define ACTIVE_ID_LEN 96

// String literals, so the SIGINT handler can concatenate them into a static buffer.
#define ESC_CLEAR_LINE	"\r\033[K"
#define ESC_HIDE_CURSOR "\033[?25l"
#define ESC_SHOW_CURSOR "\033[?25h"

/* ─── Line ─── */

typedef struct {
	char *buf;
	usize cap, len, cols, max_cols;
} LineBuf;

/* Escapes cost no columns; text is cut where the line would pass `max_cols`. A styled segment
 * carries its own reset and goes in whole or not at all, so a color never stays on. */
static void put(LineBuf *b, const char *style, const char *text)
{
	usize room = b->max_cols - b->cols;
	usize bytes = 0, cols = 0;
	for (; text[bytes]; ++bytes) {
		// A continuation byte adds no column, so a cut never leaves half a character.
		if (((u8)text[bytes] & 0xC0) != 0x80) {
			if (cols == room) {
				break;
			}
			++cols;
		}
	}
	const char *reset = style[0] ? th.reset : "";
	if (b->len + strlen(style) + bytes + strlen(reset) + 1 >= b->cap) {
		return;
	}
	b->len += (usize)snprintf(
		b->buf + b->len, b->cap - b->len, "%s%.*s%s", style, (int)bytes, text, reset
	);
	b->cols += cols;
}

static void put_fmt(LineBuf *b, const char *style, const char *fmt, ...) PRINTF_FMT(3, 4);
static void put_fmt(LineBuf *b, const char *style, const char *fmt, ...)
{
	char	tmp[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(tmp, sizeof(tmp), fmt, ap);
	va_end(ap);
	put(b, style, tmp);
}

usize testview_line(char *buf, usize cap, const TestLine *l, usize width)
{
	LineBuf b = {.buf = buf, .cap = cap, .max_cols = width};
	buf[0] = '\0';
	put(&b, "", "  ");
	put(&b, th.bold, "Running");
	put_fmt(&b, "", " %zu/%zu", l->done, l->total);
	if (l->crashed || l->failed || l->skipped) {
		put(&b, "", " (");
		const char *sep = "";
		if (l->crashed) {
			put_fmt(&b, th.red, "%zu crashed", l->crashed);
			sep = ", ";
		}
		if (l->failed) {
			put(&b, "", sep);
			put_fmt(&b, th.red, "%zu failed", l->failed);
			sep = ", ";
		}
		if (l->skipped) {
			put(&b, "", sep);
			put_fmt(&b, th.yellow, "%zu skipped", l->skipped);
		}
		put(&b, "", ")");
	}
	put_fmt(&b, th.dim, "  %.1fs", l->elapsed_ms / 1000.0);
	if (l->slow_id && l->slow_ms >= SLOW_MS) {
		put_fmt(&b, th.yellow, "  · slow: %s %.1fs", l->slow_id, l->slow_ms / 1000.0);
	}
	return b.len;
}

/* ─── View ─── */

typedef struct {
	char id[ACTIVE_ID_LEN];
	f64	 started;
} ActiveCase;

static struct {
	bool live; // a terminal: the status line redraws
	bool drawn; // a status line is on screen
	bool running; // started and not finished
	char dir[PATH_MAX];
	TestLine line;
	f64 began, last_draw;
	ActiveCase active[MAX_ACTIVE];
	usize num_active;
	struct sigaction old_int;
} view;

static usize term_width(void)
{
	struct winsize w;
	return (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col > 1) ? w.ws_col - 1u : 79u;
}

static void clear_line(void)
{
	if (view.drawn) {
		fputs(ESC_CLEAR_LINE, stdout);
		view.drawn = false;
	}
}

static void draw(bool force)
{
	f64 now = time_ms();
	if (!view.live || (!force && now - view.last_draw < REDRAW_MS)) {
		return;
	}
	view.last_draw = now;
	view.line.elapsed_ms = now - view.began;
	view.line.slow_id = NULL;
	view.line.slow_ms = 0;
	for (usize i = 0; i < view.num_active; ++i) {
		f64 age = now - view.active[i].started;
		if (age > view.line.slow_ms) {
			view.line.slow_ms = age;
			view.line.slow_id = view.active[i].id;
		}
	}
	char text[1024];
	testview_line(text, sizeof(text), &view.line, term_width());
	fputs(ESC_CLEAR_LINE, stdout);
	fputs(text, stdout);
	fflush(stdout);
	view.drawn = true;
}

static void on_total(usize cases)
{
	view.line.total = cases;
	view.began = time_ms();
	if (view.live) {
		fputs(ESC_HIDE_CURSOR, stdout);
	}
	draw(true);
}

static void on_start(const char *id)
{
	// Past MAX_ACTIVE starts go untracked: only the "slow:" hint can miss them.
	if (view.num_active < MAX_ACTIVE) {
		ActiveCase *c = &view.active[view.num_active++];
		snprintf(c->id, sizeof(c->id), "%s", id);
		c->started = time_ms();
	}
	draw(false);
}

// Two lines above the status line: the case and where it failed, then why.
static void print_block(const char *id, const char *where, const char *message)
{
	clear_line();
	const char *loc = where;
	usize n = strlen(view.dir);
	if (strncmp(where, view.dir, n) == 0 && where[n] == '/') {
		loc = where + n + 1;
	}
	int pad = LOCATION_COL - 4 - (int)strlen(id) - (int)strlen(loc);
	printf(
		"  %s✗ %s%s%*s%s%s%s\n", th.red, id, th.reset, pad > 2 ? pad : 2, "", th.dim, loc, th.reset
	);
	for (const char *l = message; *l;) {
		const char *end = strchr(l, '\n');
		usize len = end ? (usize)(end - l) : strlen(l);
		printf("      %.*s\n", (int)len, l);
		l += len + (end != NULL);
	}
	fflush(stdout);
	draw(true);
}

static void on_failure(const char *id, const char *where, const char *message)
{
	print_block(id, where, message);
}

static void on_done(const char *id, CaseStatus status, f64 ms)
{
	(void)ms;
	for (usize i = 0; i < view.num_active; ++i) {
		if (strcmp(view.active[i].id, id) == 0) {
			view.active[i] = view.active[--view.num_active];
			break;
		}
	}
	view.line.done++;
	switch (status) {
	case CASE_FAILED:
		view.line.failed++;
		break;
	case CASE_CRASHED:
		view.line.crashed++;
		// The binary is gone, so no signal reaches here; the final section names it.
		print_block(id, "CRASHED", "the test program died while it ran this test");
		return;
	case CASE_SKIPPED:
		view.line.skipped++;
		break;
	case CASE_PASSED:
	case CASE_NOT_RUN:
		break;
	}
	draw(false);
}

static void on_tick(void)
{
	draw(false);
}

// The cursor must not stay hidden when Ctrl-C ends the run.
static void on_sigint(int sig)
{
	static const char restore[] = ESC_CLEAR_LINE ESC_SHOW_CURSOR;
	(void)!write(STDOUT_FILENO, restore, sizeof(restore) - 1);
	signal(sig, SIG_DFL);
	raise(sig);
}

const TestEvents *testview_start(const char *dir)
{
	static const TestEvents events = {
		.total		  = on_total,
		.tick		  = on_tick,
		.case_start	  = on_start,
		.case_done	  = on_done,
		.case_failure = on_failure,
	};
	testview_finish();
	memset(&view, 0, sizeof(view));
	if (!realpath(dir, view.dir)) {
		snprintf(view.dir, sizeof(view.dir), "%s", dir);
	}
	const char *term = getenv("TERM");
	view.live = isatty(STDOUT_FILENO) && !(term && strcmp(term, "dumb") == 0);
	view.running = true;
	if (view.live) {
		sigaction(SIGINT, &(struct sigaction){.sa_handler = on_sigint}, &view.old_int);
	}
	return &events;
}

void testview_finish(void)
{
	if (!view.running) {
		return;
	}
	view.running = false;
	if (view.live) {
		clear_line();
		fputs(ESC_CLEAR_LINE ESC_SHOW_CURSOR, stdout);
		fflush(stdout);
		sigaction(SIGINT, &view.old_int, NULL);
	}
}
