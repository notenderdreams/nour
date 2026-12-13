#pragma once

#include "events.h"

typedef struct {
	usize		total;
	usize		done;
	usize		crashed, failed, skipped;
	f64			elapsed_ms;
	const char *slow_id; // the case that has run longest, or NULL
	f64			slow_ms;
	const char *active; // the cases running now, `a.x, b.y`, or NULL
} TestLine;

/* The live status line, `  Running 3/10 (1 failed)  1.2s`, cut to `width`
 * columns. The parentheses appear only when something is not zero. The cases
 * running now follow the clock, and the slow case is named once it has run for 3 s. Returns the length written to `buf`. */
usize testview_line(char *buf, usize cap, const TestLine *line, usize width);

/* Shows a test run as it happens. A failure prints as a two-line block the
 * moment it is reported. On a terminal a status line redraws below the blocks
 * (cursor hidden, restored on SIGINT); in a pipe there is only the blocks.
 * `dir` is the project directory, so locations print relative to it. */
const TestEvents *testview_start(const char *dir);

/* Clears the status line and shows the cursor again. Call it before printing
 * anything else, and on every way out; it does nothing the second time. */
void testview_finish(void);
