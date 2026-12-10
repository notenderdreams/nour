#pragma once

#include "arena.h"
#include "builder.h"
#include "nour.h"
#include "proc.h"
#include "types.h"

typedef enum {
	CASE_PASSED,
	CASE_FAILED,
	CASE_SKIPPED,
	CASE_CRASHED, // the binary died while this case ran
	CASE_NOT_RUN, // the binary died, or stopped, before reaching it
} CaseStatus;

typedef struct {
	const char *where; // file:line
	const char *message;
} CaseFailure;

typedef struct {
	const char	*id; // suite.name
	CaseStatus	 status;
	f64			 ms;
	const char	*skip_reason;
	CaseFailure *failures;
	usize		 num_failures;
} CaseResult;

typedef enum {
	FILE_PASSED,
	FILE_FAILED, // a case failed, or the binary exited non-zero after its cases
	FILE_CRASHED,
	FILE_FILTERED_OUT, // no case matched the filter, so it was not run
	FILE_NOT_RUN, // skipped by --fail-fast
} FileStatus;

typedef struct {
	const TestBinary *bin;
	FileStatus		  status;
	ProcExit		  exit;
	const char		 *output; // what the binary printed
	CaseResult		 *cases;
	usize			  num_cases;
} FileResult;

typedef struct {
	FileResult *files;
	usize		num_files;
	usize		passed, failed, skipped, crashed, not_run;
	usize		broken; // programs that failed outside every case, such as at exit
} TestSummary;

typedef struct {
	const char		  *test_name; // NULL runs every Test
	const char		  *profile;
	const char		  *filter; // glob over suite.name
	u32				   jobs; // 0 uses every CPU
	bool			   fail_fast;
	bool			   list; // only name the cases: nothing runs
	const char *const *args; // passed after `--`; NULL-terminated, or NULL
} TestOptions;

/* Builds the Tests, then runs each test binary, up to `jobs` at a time. A
 * failing test is a result, not an error: Err means the tests could not be
 * built or started. Results live in `a`. */
Result testrun(
	const Project *proj, const char *project_dir, const TestOptions *opts, Arena *a,
	TestSummary *out
);
