#pragma once

#include "arena.h"
#include "nour.h"
#include "types.h"

Result generate_config_header(
	const Project *proj, const Target *target, const char *project_dir, const char *profile
);
// How many compiles run at once in later builds; 0 uses every CPU.
void   build_set_jobs(u32 jobs);
Result build_project(const Project *proj, const char *project_dir);
Result build_target(
	const Project *proj, const char *project_dir, const char *target_name, const char *profile
);

typedef struct {
	const Test *test;
	const char *source; // the test file, absolute
	const char *path; // the linked binary, absolute
} TestBinary;

typedef struct {
	TestBinary *items;
	usize		count;
} TestBinaries;

/* Builds every Test in proj->tests, or only the one named, with the libraries
 * they depend on: one binary per test file. The list lives in `out_arena`. */
Result build_tests(
	const Project *proj, const char *project_dir, const char *test_name, const char *profile,
	Arena *out_arena, TestBinaries *out
);
