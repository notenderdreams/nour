#pragma once

#include "events.h"

typedef struct {
	usize targets;
	usize compiled;
	usize reused;
	usize warnings;
} ProgressTotals;

// Zeroes the totals and returns the handlers to give the build.
const BuildEvents *progress_start(void);
ProgressTotals	   progress_totals(void);
