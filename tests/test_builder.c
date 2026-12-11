#include "test.h"
#include "support.h"
#include "builder.h"
#include "cache.h"
#include "fs.h"
#include "nour.h"
#include "types.h"

#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(Builder, executable_compiles_one_object_per_source_then_links)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "src/main.c", "int calc(void); int main(void) { return calc(); }\n");
	write_test_file(td.path, "src/calc.c", "int calc(void) { return 0; }\n");

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "app",
		.sources = (const char *[]){"src/*.c", NULL},
	};
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	ASSERT_RESULT_OK(build_project(&proj, td.path));

	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 2);
	ASSERT_EQ(c.links, 1);
}

TEST(Builder, build_executable_with_explicit_root)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "src/entry.c", "int calc(void); int main(void) { return calc(); }\n");
	write_test_file(td.path, "src/calc.c", "int calc(void) { return 0; }\n");

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "my_app",
		.root	 = "src/entry.c",
		.sources = (const char *[]){"src/calc.c", NULL},
	};
	Project proj = {
		.name	   = "AppProject",
		.build_dir = "build",
		.targets   = (void *[]){&exe, NULL},
	};

	Result res = build_project(&proj, td.path);
	ASSERT_RESULT_OK(res);

	char bin_path[512];
	snprintf(bin_path, sizeof(bin_path), "%s/build/debug/my_app", td.path);
	ASSERT_TRUE(access(bin_path, F_OK) == 0);

	char run_cmd[600];
	snprintf(run_cmd, sizeof(run_cmd), "\"%s\"", bin_path);
	ASSERT_EQ(system(run_cmd), 0);
}

TEST(Builder, build_executable_default_root_fallback)
{
	TMPDIR_AUTO(td);

	write_test_file(
		td.path, "src/main.c", "int helper(void); int main(void) { return helper(); }\n"
	);
	write_test_file(td.path, "src/helper.c", "int helper(void) { return 0; }\n");

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "fallback_app",
		.root	 = NULL,
		.sources = (const char *[]){"src/helper.c", NULL},
	};
	Project proj = {
		.name	   = "FallbackProject",
		.build_dir = "out",
		.targets   = (void *[]){&exe, NULL},
	};

	Result res = build_project(&proj, td.path);
	ASSERT_RESULT_OK(res);

	char bin_path[512];
	snprintf(bin_path, sizeof(bin_path), "%s/out/debug/fallback_app", td.path);
	ASSERT_TRUE(access(bin_path, F_OK) == 0);

	char run_cmd[600];
	snprintf(run_cmd, sizeof(run_cmd), "\"%s\"", bin_path);
	ASSERT_EQ(system(run_cmd), 0);
}

TEST(Builder, build_executable_root_in_sources_dedup)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "src/main.c", "int extra(void); int main(void) { return extra(); }\n");
	write_test_file(td.path, "src/extra.c", "int extra(void) { return 0; }\n");

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "dedup_app",
		.root	 = "src/main.c",
		.sources = (const char *[]){"src/*.c", NULL},
	};
	Project proj = {
		.name	   = "DedupProject",
		.build_dir = "bin",
		.targets   = (void *[]){&exe, NULL},
	};

	Result res = build_project(&proj, td.path);
	ASSERT_RESULT_OK(res);

	char bin_path[512];
	snprintf(bin_path, sizeof(bin_path), "%s/bin/debug/dedup_app", td.path);
	ASSERT_TRUE(access(bin_path, F_OK) == 0);

	char run_cmd[600];
	snprintf(run_cmd, sizeof(run_cmd), "\"%s\"", bin_path);
	ASSERT_EQ(system(run_cmd), 0);
}

TEST(Builder, build_executable_missing_root_error)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "src/foo.c", "int foo(void) { return 0; }\n");

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "missing_root_app",
		.root	 = "src/non_existent.c",
		.sources = (const char *[]){"src/foo.c", NULL},
	};
	Project proj = {
		.name	 = "BadRootProject",
		.targets = (void *[]){&exe, NULL},
	};

	ASSERT_RESULT_ERR_CONTAINS(
		build_project(&proj, td.path), "root file 'src/non_existent.c' not found"
	);
}

TEST(Builder, build_executable_no_sources_or_root_error)
{
	TMPDIR_AUTO(td);

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "empty_app",
		.root	 = NULL,
		.sources = NULL,
	};
	Project proj = {
		.name	 = "EmptyProject",
		.targets = (void *[]){&exe, NULL},
	};

	ASSERT_RESULT_ERR_CONTAINS(build_project(&proj, td.path), "has no sources specified");
}

TEST(Builder, build_executable_glob_no_match_error)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "bad_glob_app",
		.root	 = "src/main.c",
		.sources = (const char *[]){"src/missing_*.c", NULL},
	};
	Project proj = {
		.name	 = "BadGlobProject",
		.targets = (void *[]){&exe, NULL},
	};

	ASSERT_RESULT_ERR_CONTAINS(
		build_project(&proj, td.path), "no files found matching 'src/missing_*.c'"
	);
}

TEST(Builder, build_executable_compilation_failure)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "src/main.c", "int main(void) { this is totally broken syntax }\n");

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "broken_app",
		.root	 = "src/main.c",
		.sources = NULL,
	};
	Project proj = {
		.name	 = "BrokenProject",
		.cc		 = "cc 2>/dev/null",
		.targets = (void *[]){&exe, NULL},
	};

	ASSERT_RESULT_ERR_CONTAINS(
		build_project(&proj, td.path), "Build failed for target 'broken_app'"
	);
}

TEST(Builder, build_static_library)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "src/add.c", "int add(int a, int b) { return a + b; }\n");
	write_test_file(td.path, "src/sub.c", "int sub(int a, int b) { return a - b; }\n");

	Library lib = {
		.kind	 = T_LIBRARY,
		.name	 = "calc",
		.type	 = STATIC,
		.sources = (const char *[]){"src/*.c", NULL},
	};
	Project proj = {
		.name	   = "CalcLibProj",
		.build_dir = "build",
		.targets   = (void *[]){&lib, NULL},
	};

	Result res = build_project(&proj, td.path);
	ASSERT_RESULT_OK(res);

	char lib_path[512];
	snprintf(lib_path, sizeof(lib_path), "%s/build/debug/libcalc.a", td.path);
	ASSERT_TRUE(access(lib_path, F_OK) == 0);

	// Test linking against the produced archive
	write_test_file(
		td.path, "src/main.c",
		"int add(int, int); int sub(int, int);\n"
		"int main(void) { return (add(2, 3) == 5 && sub(5, 3) == 2) ? 0 : 1; }\n"
	);
	char compile_cmd[1024];
	snprintf(
		compile_cmd, sizeof(compile_cmd),
		"cc \"%s/src/main.c\" \"%s\" -o \"%s/build/debug/test_app\"", td.path, lib_path, td.path
	);
	ASSERT_EQ(system(compile_cmd), 0);

	char run_cmd[512];
	snprintf(run_cmd, sizeof(run_cmd), "\"%s/build/debug/test_app\"", td.path);
	ASSERT_EQ(system(run_cmd), 0);
}

TEST(Builder, build_shared_library)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "src/ops.c", "int multiply(int a, int b) { return a * b; }\n");

	Library lib = {
		.kind	 = T_LIBRARY,
		.name	 = "ops",
		.type	 = SHARED,
		.sources = (const char *[]){"src/ops.c", NULL},
	};
	Project proj = {
		.name	   = "OpsLibProj",
		.build_dir = "build",
		.targets   = (void *[]){&lib, NULL},
	};

	Result res = build_project(&proj, td.path);
	ASSERT_RESULT_OK(res);

	char lib_path[512];
	snprintf(lib_path, sizeof(lib_path), "%s/build/debug/libops.so", td.path);
	ASSERT_TRUE(access(lib_path, F_OK) == 0);

	// Load shared library and call its function
	void *h = dlopen(lib_path, RTLD_NOW);
	ASSERT_TRUE(h != NULL);
	typedef int (*OpsMulFn)(int, int);
	OpsMulFn mul = (OpsMulFn)dlsym(h, "multiply");
	ASSERT_TRUE(mul != NULL);
	ASSERT_EQ(mul(6, 7), 42);
	dlclose(h);
}

TEST(Builder, build_library_with_modules)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "core/core.c", "int core_fn(void) { return 42; }\n");
	write_test_file(
		td.path, "src/api.c", "int core_fn(void); int api_fn(void) { return core_fn(); }\n"
	);

	Module core_mod = {
		.name	 = "core",
		.sources = (const char *[]){"core/*.c", NULL},
	};
	Library lib = {
		.kind	 = T_LIBRARY,
		.name	 = "mylib",
		.type	 = STATIC,
		.sources = (const char *[]){"src/api.c", NULL},
		.mods	 = (Module *[]){&core_mod, NULL},
	};
	Project proj = {
		.name	   = "ModLibProj",
		.build_dir = "build",
		.targets   = (void *[]){&lib, NULL},
	};

	Result res = build_project(&proj, td.path);
	ASSERT_RESULT_OK(res);

	char lib_path[512];
	snprintf(lib_path, sizeof(lib_path), "%s/build/debug/libmylib.a", td.path);
	ASSERT_TRUE(access(lib_path, F_OK) == 0);

	// Test linking against archive and calling module-dependent function
	write_test_file(
		td.path, "src/main.c",
		"int api_fn(void);\n"
		"int main(void) { return (api_fn() == 42) ? 0 : 1; }\n"
	);
	char compile_cmd[1024];
	snprintf(
		compile_cmd, sizeof(compile_cmd),
		"cc \"%s/src/main.c\" \"%s\" -o \"%s/build/debug/test_app\"", td.path, lib_path, td.path
	);
	ASSERT_EQ(system(compile_cmd), 0);

	char run_cmd[512];
	snprintf(run_cmd, sizeof(run_cmd), "\"%s/build/debug/test_app\"", td.path);
	ASSERT_EQ(system(run_cmd), 0);
}

TEST(Builder, generated_config_header_and_profiles)
{
	TMPDIR_AUTO(td);

	const char *main_c =
		"#include <nour/config.h>\n"
		"#include <string.h>\n"
		"int main(void) {\n"
		"    if (strcmp(NOUR_PKG_NAME, \"ConfigApp\") != 0) return 1;\n"
		"    if (strcmp(NOUR_PKG_VERSION, \"2.3.4\") != 0) return 2;\n"
		"    if (NOUR_PKG_VERSION_MAJOR != 2 || NOUR_PKG_VERSION_MINOR != 3\n"
		"        || NOUR_PKG_VERSION_PATCH != 4) return 3;\n"
		"    if (strcmp(NOUR_TARGET_NAME, \"config_bin\") != 0) return 4;\n"
		"#ifndef NOUR_PROFILE_STAGING\n"
		"    return 6;\n"
		"#endif\n"
		"    return 0;\n"
		"}\n";

	write_test_file(td.path, "src/main.c", main_c);

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "config_bin",
		.root	 = "src/main.c",
		.sources = NULL,
	};
	Project proj = {
		.name	   = "ConfigApp",
		.version   = "2.3.4",
		.build_dir = "build",
		.targets   = (void *[]){&exe, NULL},
	};

	Result res = build_target(&proj, td.path, "config_bin", "staging");
	ASSERT_RESULT_OK(res);

	// Verify header was generated on disk
	char header_path[512];
	snprintf(
		header_path, sizeof(header_path), "%s/.nour/config/staging/config_bin/nour/config.h",
		td.path
	);
	ASSERT_TRUE(access(header_path, F_OK) == 0);

	// Verify compiled binary runs and all assertions in main() passed
	char bin_path[512];
	snprintf(bin_path, sizeof(bin_path), "%s/build/staging/config_bin", td.path);
	ASSERT_TRUE(access(bin_path, F_OK) == 0);

	char run_cmd[600];
	snprintf(run_cmd, sizeof(run_cmd), "\"%s\"", bin_path);
	ASSERT_EQ(system(run_cmd), 0);
}

TEST(Builder, compile_commands_merge_every_built_target)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "src/one.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "src/two.c", "int main(void) { return 0; }\n");

	Executable one = {.kind = T_EXECUTABLE, .name = "one", .root = "src/one.c"};
	Executable two = {.kind = T_EXECUTABLE, .name = "two", .root = "src/two.c"};
	Project proj = {
		   .name	  = "Db",
		   .build_dir = "build",
		   .targets	  = (void *[]){&one, &two, NULL},
	   };

	arena_scratch(a, 4096);
	const char *db = rnstr_path(&a, td.path, "compile_commands.json", NULL);
	char *text = NULL;

	// One target built: only its sources are listed, so editors lose nothing else.
	ASSERT_RESULT_OK(build_target(&proj, td.path, "one", "debug"));
	ASSERT_RESULT_OK(fs_read_file(&a, db, &text));
	ASSERT_TRUE(strstr(text, "src/one.c") != NULL);
	ASSERT_TRUE(strstr(text, "src/two.c") == NULL);
	ASSERT_TRUE(strstr(text, ".nour/config/debug/one") != NULL);

	// Building the other adds its entries and keeps the first's.
	ASSERT_RESULT_OK(build_target(&proj, td.path, "two", "debug"));
	ASSERT_RESULT_OK(fs_read_file(&a, db, &text));
	ASSERT_TRUE(strstr(text, "src/one.c") != NULL);
	ASSERT_TRUE(strstr(text, "src/two.c") != NULL);
}

// A compiler that logs "start" and "end" around a pause, so overlap shows in the log.
static void write_slow_cc(const char *dir, char *cc, usize cap, char *log, usize log_cap)
{
	snprintf(cc, cap, "%s/slowcc.sh", dir);
	snprintf(log, log_cap, "%s/slow.log", dir);
	char script[1024];
	snprintf(
		script, sizeof(script),
		"#!/bin/sh\n"
		"if [ \"$1\" = --version ]; then echo slowcc; exit 0; fi\n"
		"echo start >> \"%s\"; sleep 0.3; echo end >> \"%s\"\n"
		"exec cc \"$@\"\n",
		log, log
	);
	write_test_file(dir, "slowcc.sh", script);
	chmod(cc, 0755);
}

static bool log_has_overlap(Arena *a, const char *log)
{
	char *text = NULL;
	Result r = fs_read_file(a, log, &text);
	result_free(&r);
	return text && strstr(text, "start\nstart\n") != NULL;
}

// The most compiles the log shows running at once.
static usize log_max_running(Arena *a, const char *log)
{
	char *text = NULL;
	Result r = fs_read_file(a, log, &text);
	result_free(&r);
	usize running = 0, most = 0;
	for (const char *line = text; line && *line; line = strchr(line, '\n') + 1) {
		if (strncmp(line, "start", 5) == 0) {
			most = ++running > most ? running : most;
		} else {
			running--;
		}
	}
	return most;
}

static void write_four_sources(const char *dir)
{
	write_test_file(
		dir, "src/main.c",
		"int b(void); int c(void); int d(void);\nint main(void) { return b() + c() + d(); }\n"
	);
	write_test_file(dir, "src/b.c", "int b(void) { return 0; }\n");
	write_test_file(dir, "src/c.c", "int c(void) { return 0; }\n");
	write_test_file(dir, "src/d.c", "int d(void) { return 0; }\n");
}

TEST(Builder, sources_compile_in_parallel_up_to_jobs)
{
	arena_scratch(a, 4096);
	char cc[512], log[512];

	for (u32 jobs = 1; jobs <= 4; jobs += 3) {
		TMPDIR_AUTO(td);
		write_four_sources(td.path);
		write_slow_cc(td.path, cc, sizeof(cc), log, sizeof(log));

		Executable exe = {
			.kind	 = T_EXECUTABLE,
			.name	 = "app",
			.root	 = "src/main.c",
			.sources = (const char *[]){"src/*.c", NULL},
		};
		Project proj = {
			.name	   = "Par",
			.cc		   = cc,
			.build_dir = "build",
			.targets   = (void *[]){&exe, NULL},
		};

		build_set_jobs(jobs);
		Result r = build_target(&proj, td.path, "app", "debug");
		build_set_jobs(0);
		ASSERT_RESULT_OK(r);

		// One at a time never overlaps; four at once does.
		ASSERT_EQ(log_has_overlap(&a, log), jobs > 1);
		char run[600];
		snprintf(run, sizeof(run), "\"%s/build/debug/app\"", td.path);
		ASSERT_EQ(system(run), 0);
	}
}

TEST(Builder, one_failing_source_lets_the_others_finish_and_be_kept)
{
	TMPDIR_AUTO(td);
	write_four_sources(td.path);
	write_test_file(td.path, "src/c.c", "int c(void) { return oops; }\n");

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "app",
		.root	 = "src/main.c",
		.sources = (const char *[]){"src/*.c", NULL},
	};
	Project proj = {.name = "Par", .build_dir = "build", .targets = (void *[]){&exe, NULL}};

	build_set_jobs(4);
	Result bad = build_target(&proj, td.path, "app", "debug");
	ASSERT_FALSE(bad.ok);
	result_free(&bad);

	// The sources that compiled were stored, so fixing one file rebuilds only it.
	write_test_file(td.path, "src/c.c", "int c(void) { return 0; }\n");
	Result good = build_target(&proj, td.path, "app", "debug");
	build_set_jobs(0);
	ASSERT_RESULT_OK(good);

	char run[600];
	snprintf(run, sizeof(run), "\"%s/build/debug/app\"", td.path);
	ASSERT_EQ(system(run), 0);
}

// Two static libraries and an app using both, one source each.
#define THREE_TARGETS(dir, cc_)                                                         \
	write_test_file((dir), "one/one.c", "int one(void) { return 1; }\n");               \
	write_test_file((dir), "two/two.c", "int two(void) { return 2; }\n");               \
	write_test_file(                                                                    \
		(dir), "src/main.c",                                                            \
		"int one(void); int two(void);\nint main(void) { return one() + two() - 3; }\n" \
	);                                                                                  \
	Library one = {                                                                     \
		.kind	 = T_LIBRARY,                                                           \
		.name	 = "one",                                                               \
		.type	 = STATIC,                                                              \
		.sources = (const char *[]){"one/*.c", NULL},                                   \
	};                                                                                  \
	Library two = {                                                                     \
		.kind	 = T_LIBRARY,                                                           \
		.name	 = "two",                                                               \
		.type	 = STATIC,                                                              \
		.sources = (const char *[]){"two/*.c", NULL},                                   \
	};                                                                                  \
	Executable app = {                                                                  \
		.kind = T_EXECUTABLE,                                                           \
		.name = "app",                                                                  \
		.root = "src/main.c",                                                           \
		.deps = (void *[]){&one, &two, NULL},                                           \
	};                                                                                  \
	Project proj = {                                                                    \
		.name	   = "Pool",                                                            \
		.cc		   = (cc_),                                                             \
		.build_dir = "build",                                                           \
		.targets   = (void *[]){&one, &two, &app, NULL},                                \
	}

TEST(Builder, compiles_of_different_targets_share_the_job_limit)
{
	arena_scratch(a, 4096);
	char cc[512], log[512];

	for (u32 jobs = 1; jobs <= 4; jobs += 3) {
		TMPDIR_AUTO(td);
		write_slow_cc(td.path, cc, sizeof(cc), log, sizeof(log));
		THREE_TARGETS(td.path, cc);

		build_set_jobs(jobs);
		Result r = build_target(&proj, td.path, "app", "debug");
		build_set_jobs(0);
		ASSERT_RESULT_OK(r);

		// Each target has one source, so only compiles across targets can overlap.
		ASSERT_EQ(log_has_overlap(&a, log), jobs > 1);
		ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
	}
}

TEST(Builder, job_limit_holds_across_targets)
{
	arena_scratch(a, 4096);
	TMPDIR_AUTO(td);
	char cc[512], log[512];
	write_slow_cc(td.path, cc, sizeof(cc), log, sizeof(log));
	THREE_TARGETS(td.path, cc);
	write_test_file(td.path, "one/one_b.c", "int one_b(void) { return 0; }\n");
	write_test_file(td.path, "two/two_b.c", "int two_b(void) { return 0; }\n");

	build_set_jobs(3);
	Result r = build_target(&proj, td.path, "app", "debug");
	build_set_jobs(0);
	ASSERT_RESULT_OK(r);

	// Five sources, no target with three of its own: the limit is filled, never passed.
	ASSERT_EQ(log_max_running(&a, log), 3);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}

static usize one_status_lines;

static void count_one(const char *target, usize compiled, usize reused, const char *outcome)
{
	(void)compiled, (void)reused, (void)outcome;
	one_status_lines += strcmp(target, "one") == 0;
}

TEST(Builder, tests_and_their_library_compile_from_one_pool)
{
	arena_scratch(a, 4096);
	char cc[512], log[512];

	for (u32 jobs = 1; jobs <= 4; jobs += 3) {
		TMPDIR_AUTO(td);
		write_slow_cc(td.path, cc, sizeof(cc), log, sizeof(log));
		THREE_TARGETS(td.path, cc);
		write_test_file(
			td.path, "tests/test_a.c",
			"#include <nour/test.h>\nint one(void);\nTEST(a, one) { ASSERT_EQ(one(), 1); }\n"
		);
		write_test_file(
			td.path, "tests/test_b.c",
			"#include <nour/test.h>\nint one(void);\nTEST(b, one) { ASSERT_EQ(one(), 1); }\n"
		);
		Test ta = {
			.kind	 = T_TEST,
			.name	 = "ta",
			.sources = (const char *[]){"tests/test_a.c", NULL},
			.deps	 = (void *[]){&one, NULL},
		};
		Test tb = {
			.kind	 = T_TEST,
			.name	 = "tb",
			.sources = (const char *[]){"tests/test_b.c", NULL},
			.deps	 = (void *[]){&one, NULL},
		};
		proj.tests = (void *[]){&ta, &tb, NULL};

		one_status_lines = 0;
		BuildEvents events = {.target_end = count_one};
		build_set_events(&events);
		build_set_jobs(jobs);
		TestBinaries bins = {0};
		Result r = build_tests(&proj, td.path, NULL, "debug", &a, &bins);
		build_set_jobs(0);
		build_set_events(NULL);
		ASSERT_RESULT_OK(r);

		// Five compiles: the library's source, and each test's runner and file.
		// No target has more than two, so filling -j4 takes compiles of all three.
		ASSERT_EQ(log_max_running(&a, log), jobs);
		ASSERT_EQ(one_status_lines, 1);
		ASSERT_EQ(bins.count, 2);
		ASSERT_EQ(run_built(td.path, "build/debug/tests/ta/test_a"), 0);
		ASSERT_EQ(run_built(td.path, "build/debug/tests/tb/test_b"), 0);
	}
}

TEST(Builder, compile_error_in_one_target_links_nothing_and_keeps_the_rest)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	THREE_TARGETS(td.path, w.cc);
	write_test_file(td.path, "one/one.c", "int one(void) { return oops; }\n");

	build_set_jobs(4);
	Result	bad;
	CcCalls failed = build_calls(&proj, td.path, &w, &bad);
	ASSERT_FALSE(bad.ok);
	result_free(&bad);
	ASSERT_EQ(failed.links, 0);

	// Every other target's source was compiled and stored, so the fix rebuilds one file.
	write_test_file(td.path, "one/one.c", "int one(void) { return 1; }\n");
	Result	good;
	CcCalls fixed = build_calls(&proj, td.path, &w, &good);
	build_set_jobs(0);
	ASSERT_RESULT_OK(good);
	ASSERT_EQ(fixed.compiles, 1);
	ASSERT_EQ(fixed.links, 1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}

TEST(Builder, sources_sharing_a_stem_compile_together)
{
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "src/main.c",
		"int one(void); int two(void);\nint main(void) { return one() + two(); }\n"
	);
	write_test_file(td.path, "src/a/util.c", "int one(void) { return 0; }\n");
	write_test_file(td.path, "src/b/util.c", "int two(void) { return 0; }\n");

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "app",
		.root	 = "src/main.c",
		.sources = (const char *[]){"src/a/*.c", "src/b/*.c", NULL},
	};
	Project proj = {.name = "Par", .build_dir = "build", .targets = (void *[]){&exe, NULL}};

	build_set_jobs(4);
	Result r = build_target(&proj, td.path, "app", "debug");
	build_set_jobs(0);
	ASSERT_RESULT_OK(r);

	char run[600];
	snprintf(run, sizeof(run), "\"%s/build/debug/app\"", td.path);
	ASSERT_EQ(system(run), 0);
}

TEST(Builder, build_executable_with_static_library_dep)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "core/include/core.h", "int core_calc(int);\n");
	write_test_file(
		td.path, "core/core.c", "#include \"core.h\"\nint core_calc(int x) { return x * 2; }\n"
	);
	// app includes core.h with NO own -I; it must come from core's public_includes
	write_test_file(
		td.path, "src/main.c",
		"#include <core.h>\nint main(void) { return (core_calc(5) == 10) ? 0 : 1; }\n"
	);

	Library core = {
		.kind			 = T_LIBRARY,
		.name			 = "core",
		.type			 = STATIC,
		.sources		 = (const char *[]){"core/core.c", NULL},
		.public_includes = (const char *[]){"core/include", NULL},
	};
	Executable app = {
		.kind = T_EXECUTABLE,
		.name = "dep_app",
		.root = "src/main.c",
		.deps = (void *[]){&core, NULL},
	};
	Project proj = {
		.name	   = "DepProject",
		.build_dir = "build",
		.targets   = (void *[]){&app, &core, NULL},
	};

	Result res = build_project(&proj, td.path);
	ASSERT_RESULT_OK(res);

	char bin_path[512];
	snprintf(bin_path, sizeof(bin_path), "%s/build/debug/dep_app", td.path);
	ASSERT_TRUE(access(bin_path, F_OK) == 0);
	ASSERT_EQ(system(bin_path), 0);
}

TEST(Builder, build_executable_transitive_static_deps)
{
	TMPDIR_AUTO(td);

	// libbeta exposes public header; libalpha depends on libbeta and its code
	// includes <beta.h>; app depends on libalpha and includes <alpha.h>. The
	// app must pick up BOTH public include dirs transitively and link both
	// archives with alpha before beta.
	write_test_file(td.path, "beta/include/beta.h", "int beta_val(void);\n");
	write_test_file(
		td.path, "beta/beta.c", "#include \"beta.h\"\nint beta_val(void) { return 40; }\n"
	);
	write_test_file(td.path, "alpha/include/alpha.h", "int alpha_val(void);\n");
	write_test_file(
		td.path, "alpha/alpha.c",
		"#include <alpha.h>\n#include <beta.h>\nint alpha_val(void) { return beta_val() + 1; }\n"
	);
	write_test_file(
		td.path, "src/main.c",
		"#include <alpha.h>\nint main(void) { return (alpha_val() == 41) ? 0 : 1; }\n"
	);

	Library beta = {
		.kind			 = T_LIBRARY,
		.name			 = "beta",
		.type			 = STATIC,
		.sources		 = (const char *[]){"beta/beta.c", NULL},
		.public_includes = (const char *[]){"beta/include", NULL},
	};
	Library alpha = {
		.kind			 = T_LIBRARY,
		.name			 = "alpha",
		.type			 = STATIC,
		.sources		 = (const char *[]){"alpha/alpha.c", NULL},
		.public_includes = (const char *[]){"alpha/include", NULL},
		.deps			 = (void *[]){&beta, NULL},
	};
	Executable app = {
		.kind = T_EXECUTABLE,
		.name = "chain_app",
		.root = "src/main.c",
		.deps = (void *[]){&alpha, NULL},
	};
	Project proj = {
		.name	   = "ChainProject",
		.build_dir = "build",
		.targets   = (void *[]){&app, &alpha, &beta, NULL},
	};

	Result res = build_project(&proj, td.path);
	ASSERT_RESULT_OK(res);

	char bin_path[512];
	snprintf(bin_path, sizeof(bin_path), "%s/build/debug/chain_app", td.path);
	ASSERT_TRUE(access(bin_path, F_OK) == 0);
	ASSERT_EQ(system(bin_path), 0);
}

TEST(Builder, build_executable_with_shared_library_dep)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "m/include/m.h", "int m_double(int);\n");
	write_test_file(td.path, "m/m.c", "#include \"m.h\"\nint m_double(int x) { return x * 2; }\n");
	write_test_file(
		td.path, "src/main.c",
		"#include <m.h>\nint main(void) { return (m_double(21) == 42) ? 0 : 1; }\n"
	);

	Library math = {
		.kind			 = T_LIBRARY,
		.name			 = "math",
		.type			 = SHARED,
		.sources		 = (const char *[]){"m/m.c", NULL},
		.public_includes = (const char *[]){"m/include", NULL},
	};
	Executable app = {
		.kind = T_EXECUTABLE,
		.name = "shared_app",
		.root = "src/main.c",
		.deps = (void *[]){&math, NULL},
	};
	Project proj = {
		.name	   = "SharedProject",
		.build_dir = "build",
		.targets   = (void *[]){&app, &math, NULL},
	};

	Result res = build_project(&proj, td.path);
	ASSERT_RESULT_OK(res);

	char bin_path[512];
	snprintf(bin_path, sizeof(bin_path), "%s/build/debug/shared_app", td.path);
	ASSERT_TRUE(access(bin_path, F_OK) == 0);
	ASSERT_EQ(system(bin_path), 0);
}

// "lib" is the whole name, not a prefix: stripping it would leave `-l` nothing.
TEST(Builder, a_shared_library_named_lib_links)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, "l.c", "int answer(void) { return 42; }\n");
	write_test_file(
		td.path, "main.c", "int answer(void);\nint main(void) { return answer() != 42; }\n"
	);

	Library lib = {
		.kind	 = T_LIBRARY,
		.name	 = "lib",
		.type	 = SHARED,
		.sources = (const char *[]){"l.c", NULL},
	};
	Executable app = EXE("app", "main.c");
	app.deps = (void *[]){&lib, NULL};
	Project proj = {.name = "P", .build_dir = "build", .targets = (void *[]){&app, &lib, NULL}};

	ASSERT_RESULT_OK(build_project(&proj, td.path));
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}

TEST(Builder, circular_dependency_fails)
{
	TMPDIR_AUTO(td);

	// Deliberately left without sources: resolution must fail before any compile.
	Library lib_a = {.kind = T_LIBRARY, .name = "la", .type = STATIC};
	Library lib_b = {.kind = T_LIBRARY, .name = "lb", .type = STATIC};
	lib_b.deps = (void *[]){&lib_a, NULL};
	lib_a.deps = (void *[]){&lib_b, NULL};

	Executable app = {
		.kind = T_EXECUTABLE,
		.name = "cycle_app",
	};
	app.deps = (void *[]){&lib_a, NULL};

	Project proj = {
		.name	 = "CycleBuildProject",
		.targets = (void *[]){&app, &lib_a, &lib_b, NULL},
	};

	ASSERT_RESULT_ERR_CONTAINS(build_project(&proj, td.path), "circular dependency detected");
}

TEST(Builder, build_selective_target_with_deps)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "lib1/lib1.c", "int lib1_val(void) { return 7; }\n");
	write_test_file(td.path, "src/main1.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "src/main2.c", "int main(void) { return 0; }\n");

	Library lib1 = {
		.kind	 = T_LIBRARY,
		.name	 = "lib1",
		.type	 = STATIC,
		.sources = (const char *[]){"lib1/lib1.c", NULL},
	};
	Executable target1 = {
		.kind = T_EXECUTABLE,
		.name = "target1",
		.root = "src/main1.c",
		.deps = (void *[]){&lib1, NULL},
	};
	Executable target2 = {
		.kind = T_EXECUTABLE,
		.name = "target2",
		.root = "src/main2.c",
	};
	Project proj = {
		.name	   = "SelectiveProject",
		.build_dir = "build",
		.targets   = (void *[]){&target1, &target2, &lib1, NULL},
	};

	Result res = build_target(&proj, td.path, "target1", "debug");
	ASSERT_RESULT_OK(res);

	// target1 and its dependency lib1 are built...
	char t1_path[512];
	snprintf(t1_path, sizeof(t1_path), "%s/build/debug/target1", td.path);
	ASSERT_TRUE(access(t1_path, F_OK) == 0);
	// lib1's name already starts with "lib", so no extra prefix is applied
	char lib1_path[512];
	snprintf(lib1_path, sizeof(lib1_path), "%s/build/debug/lib1.a", td.path);
	ASSERT_TRUE(access(lib1_path, F_OK) == 0);

	// ...but unrelated target2 must NOT be built
	char t2_path[512];
	snprintf(t2_path, sizeof(t2_path), "%s/build/debug/target2", td.path);
	ASSERT_TRUE(access(t2_path, F_OK) != 0);
}

TEST(Builder, static_library_basename_collision)
{
	TMPDIR_AUTO(td);

	// Two sources with identical basenames in different directories: the
	// object files must not silently overwrite each other, which used to
	// make the archive lose one of the two functions.
	write_test_file(td.path, "liba/dup.c", "int dup_a(void) { return 11; }\n");
	write_test_file(td.path, "libb/dup.c", "int dup_b(void) { return 31; }\n");
	write_test_file(
		td.path, "src/main.c",
		"int dup_a(void);\nint dup_b(void);\n"
		"int main(void) { return (dup_a() + dup_b() == 42) ? 0 : 1; }\n"
	);

	Library lib = {
		.kind	 = T_LIBRARY,
		.name	 = "collide",
		.type	 = STATIC,
		.sources = (const char *[]){"liba/dup.c", "libb/dup.c", NULL},
	};
	Executable app = {
		.kind = T_EXECUTABLE,
		.name = "collide_app",
		.root = "src/main.c",
		.deps = (void *[]){&lib, NULL},
	};
	Project proj = {
		.name	   = "CollisionProject",
		.build_dir = "build",
		.targets   = (void *[]){&app, &lib, NULL},
	};

	Result res = build_project(&proj, td.path);
	ASSERT_RESULT_OK(res);

	char bin_path[512];
	snprintf(bin_path, sizeof(bin_path), "%s/build/debug/collide_app", td.path);
	ASSERT_TRUE(access(bin_path, F_OK) == 0);
	ASSERT_EQ(system(bin_path), 0);
}

TEST(Builder, release_profile_compiles_and_runs)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");

	Executable exe = {
		.kind = T_EXECUTABLE,
		.name = "rel_app",
		.root = "src/main.c",
	};
	Project proj = {
		.name	   = "ReleaseProject",
		.build_dir = "build",
		.targets   = (void *[]){&exe, NULL},
	};

	Result res = build_target(&proj, td.path, NULL, "release");
	ASSERT_RESULT_OK(res);

	char bin_path[512];
	snprintf(bin_path, sizeof(bin_path), "%s/build/release/rel_app", td.path);
	ASSERT_TRUE(access(bin_path, F_OK) == 0);
	ASSERT_EQ(system(bin_path), 0);

	// Same for debug profile — must land in build/debug, NOT clobber release
	res = build_target(&proj, td.path, NULL, "debug");
	ASSERT_RESULT_OK(res);
	ASSERT_TRUE(access(bin_path, F_OK) == 0); // release binary untouched

	char dbg_path[512];
	snprintf(dbg_path, sizeof(dbg_path), "%s/build/debug/rel_app", td.path);
	ASSERT_TRUE(access(dbg_path, F_OK) == 0);
}

TEST(Builder, build_executable_with_modules)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "nested/deep.h", "int deep_val(void);\n");
	write_test_file(
		td.path, "nested/deep.c", "#include \"deep.h\"\nint deep_val(void) { return 40; }\n"
	);

	write_test_file(td.path, "sub/calc.h", "int add(int a, int b);\n");
	write_test_file(
		td.path, "sub/calc.c", "#include \"calc.h\"\nint add(int a, int b) { return a + b; }\n"
	);

	write_test_file(
		td.path, "src/main.c",
		"#include \"calc.h\"\n"
		"#include \"deep.h\"\n"
		"int main(void) {\n"
		"    return (add(1, 1) + deep_val() == 42) ? 0 : 1;\n"
		"}\n"
	);

	Module deep_mod = {
		.name	  = "deep_mod",
		.sources  = (const char *[]){"nested/*.c", NULL},
		.includes = (const char *[]){"nested", NULL},
	};

	Module calc_mod = {
		.name	  = "calc_mod",
		.sources  = (const char *[]){"sub/*.c", NULL},
		.includes = (const char *[]){"sub", NULL},
		.mods	  = (Module *[]){&deep_mod, NULL},
	};

	Executable exe = {
		.kind = T_EXECUTABLE,
		.name = "mod_app",
		.root = "src/main.c",
		.mods = (Module *[]){&calc_mod, NULL},
	};

	Project proj = {
		.name	   = "ModProject",
		.build_dir = "bin",
		.targets   = (void *[]){&exe, NULL},
	};

	Result res = build_project(&proj, td.path);
	ASSERT_RESULT_OK(res);

	char bin_path[512];
	snprintf(bin_path, sizeof(bin_path), "%s/bin/debug/mod_app", td.path);
	ASSERT_TRUE(access(bin_path, F_OK) == 0);

	char run_cmd[600];
	snprintf(run_cmd, sizeof(run_cmd), "\"%s\"", bin_path);
	ASSERT_EQ(system(run_cmd), 0);
}

// `nour` itself: cli and lsp both use core, and core must link once.
TEST(Builder, module_reached_twice_is_compiled_once)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "core/core.c", "int core(void) { return 1; }\n");
	write_test_file(td.path, "lsp/lsp.c", "int core(void);\nint lsp(void) { return core(); }\n");
	write_test_file(td.path, "main.c", "int lsp(void);\nint main(void) { return lsp() - 1; }\n");

	Module core_mod = {.name = "core", .sources = (const char *[]){"core/*.c", NULL}};
	Module lsp_mod = {
		 .name	  = "lsp",
		 .sources = (const char *[]){"lsp/*.c", NULL},
		 .mods	  = (Module *[]){&core_mod, NULL},
	 };
	Executable exe = {
		.kind = T_EXECUTABLE,
		.name = "app",
		.root = "main.c",
		.mods = (Module *[]){&core_mod, &lsp_mod, NULL},
	};
	Project proj = {.name = "P", .build_dir = "bin", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT_CALLS(3, 1);
	ASSERT_EQ(run_built(td.path, "bin/debug/app"), 0);
}

TEST(Builder, archive_drops_members_of_removed_sources)
{
	TMPDIR_AUTO(td);

	write_test_file(td.path, "src/keep.c", "int keep(void) { return 1; }\n");
	write_test_file(td.path, "src/gone.c", "int gone(void) { return 2; }\n");

	Library lib = {
		.kind	 = T_LIBRARY,
		.name	 = "thing",
		.type	 = STATIC,
		.sources = (const char *[]){"src/*.c", NULL},
	};
	Project proj = {.name = "P", .targets = (void *[]){&lib, NULL}};

	ASSERT_RESULT_OK(build_project(&proj, td.path));

	char path[600];
	snprintf(path, sizeof(path), "%s/src/gone.c", td.path);
	ASSERT_EQ(remove(path), 0);
	ASSERT_RESULT_OK(build_project(&proj, td.path));

	char cmd[700];
	snprintf(cmd, sizeof(cmd), "ar t \"%s/build/debug/libthing.a\" | grep -q gone", td.path);
	ASSERT_NE(system(cmd), 0);
}

TEST(Builder, shared_library_depending_on_static_library)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "base/base.c", "int base(void) { return 40; }\n");
	write_test_file(
		td.path, "plug/plug.c", "int base(void); int plug(void) { return base() + 2; }\n"
	);
	write_test_file(
		td.path, "app/main.c", "int plug(void); int main(void) { return plug() == 42 ? 0 : 1; }\n"
	);

	Library base = {
		.kind	 = T_LIBRARY,
		.name	 = "base",
		.type	 = STATIC,
		.sources = (const char *[]){"base/*.c", NULL},
	};
	Library plug = {
		.kind	 = T_LIBRARY,
		.name	 = "plug",
		.type	 = SHARED,
		.sources = (const char *[]){"plug/*.c", NULL},
		.deps	 = (void *[]){&base, NULL},
	};

	// Library only first, so the last logged link is the shared one.
	Project lib_proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&base, &plug, NULL}};
	ASSERT_RESULT_OK(build_project(&lib_proj, td.path));

	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles, 2);
	ASSERT_EQ(c.pic_compiles, 2);
	ASSERT_EQ(c.links, 1);
	const char *obj = strstr(c.link, "objects/plug.");
	const char *archive = strstr(c.link, "libbase.a");
	ASSERT_TRUE(obj != NULL && archive != NULL && obj < archive);

	Executable app = {
		.kind	 = T_EXECUTABLE,
		.name	 = "app",
		.sources = (const char *[]){"app/*.c", NULL},
		.deps	 = (void *[]){&plug, NULL},
	};
	Project proj = {.name = "P", .targets = (void *[]){&base, &plug, &app, NULL}};
	ASSERT_RESULT_OK(build_project(&proj, td.path));

	char cmd[700];
	snprintf(cmd, sizeof(cmd), "\"%s/build/debug/app\"", td.path);
	ASSERT_EQ(system(cmd), 0);
}

// Byte-identical sources with the same file name must each be compiled against
// the header sitting next to them.
TEST(Builder, identical_sources_in_different_directories_both_linked)
{
	TMPDIR_AUTO(td);

	const char *impl = "#include \"val.h\"\nint NAME(void) { return VAL; }\n";
	write_test_file(td.path, "a/impl.c", impl);
	write_test_file(td.path, "a/val.h", "#define NAME first\n#define VAL 1\n");
	write_test_file(td.path, "b/impl.c", impl);
	write_test_file(td.path, "b/val.h", "#define NAME second\n#define VAL 2\n");
	write_test_file(
		td.path, "main.c",
		"int first(void); int second(void);\n"
		"int main(void) { return first() == 1 && second() == 2 ? 0 : 1; }\n"
	);

	Executable exe = {
		.kind	 = T_EXECUTABLE,
		.name	 = "app",
		.sources = (const char *[]){"a/impl.c", "b/impl.c", NULL},
	};
	Project proj = {.name = "P", .targets = (void *[]){&exe, NULL}};
	ASSERT_RESULT_OK(build_project(&proj, td.path));

	char cmd[700];
	snprintf(cmd, sizeof(cmd), "\"%s/build/debug/app\"", td.path);
	ASSERT_EQ(system(cmd), 0);
}
