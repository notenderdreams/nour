#pragma once

#include "arena.h"
#include "testrun.h"
#include "types.h"

/* What `nour test` prints once the tests are done. `dir` is the absolute
 * project directory, which paths are shown relative to. */

// One block per file: every case with its status, and what a failing binary printed.
void testreport_cases(Arena *a, const char *dir, const TestSummary *s, bool list);

// `Failures (N)`: a numbered block per failed or crashed case, and per program that failed
// outside its cases. Nothing when all passed.
void testreport_failures(Arena *a, const char *dir, const TestSummary *s);

// `Modules`: which test files passed everything. A row for each file with a failure, a crash or
// a program failure outside its cases, then one line naming the clean ones. Nothing when
// every file is clean, so a passing run stays one line.
void testreport_modules(Arena *a, const char *dir, const TestSummary *s);

// The one-line verdict: PASSED or FAILED, then the counts and `ms`.
void testreport_verdict(const TestSummary *s, f64 ms);
