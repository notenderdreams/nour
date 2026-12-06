#include "test.h"
#include "builder.h"
#include "cache.h"
#include "nour.h"
#include "types.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>

static void write_test_file(const char *dir, const char *relpath, const char *content)
{
	char full[512];
	snprintf(full, sizeof(full), "%s/%s", dir, relpath);

	char *slash = strrchr(full, '/');
	if (slash) {
		*slash = '\0';
		char mkdir_cmd[600];
		snprintf(mkdir_cmd, sizeof(mkdir_cmd), "mkdir -p \"%s\"", full);
		(void)system(mkdir_cmd);
		*slash = '/';
	}

	FILE *f = fopen(full, "w");
	if (!f)
		abort();
	defer(fclose, f);
	fputs(content, f);
}

/* Compiler wrapper for the build seam: logs each call, then runs the real cc. */
typedef struct {
	char cc[600];
	char log[600];
} LoggingCc;

static LoggingCc logging_cc(const char *dir)
{
	LoggingCc w;
	snprintf(w.cc, sizeof(w.cc), "%s/logcc.sh", dir);
	snprintf(w.log, sizeof(w.log), "%s/cc.log", dir);

	// `--version` is the identity probe: answered from ccver, never logged.
	char script[3600];
	snprintf(
		script, sizeof(script),
		"#!/bin/sh\n"
		"if [ \"$1\" = --version ]; then cat \"%s/ccver\"; exit 0; fi\n"
		"echo \"$*\" >> \"%s\"\n"
		"[ -n \"$NOUR_TEST_SLEEP\" ] && sleep \"$NOUR_TEST_SLEEP\"\n"
		"cc \"$@\" || exit 1\n"
		// Hooks for failure tests, active only while the variables are set.
		"case \" $* \" in *\" -c \"*)\n"
		"  [ -n \"$NOUR_TEST_APPEND\" ] && echo '/* edited */' >> \"$NOUR_TEST_APPEND\"\n"
		"  [ -n \"$NOUR_TEST_KILL\" ] && kill -9 \"$NOUR_TEST_KILL\"\n"
		"esac\n"
		"exit 0\n",
		dir, w.log
	);
	write_test_file(dir, "ccver", "fakecc 1.0\n");
	write_test_file(dir, "logcc.sh", script);
	if (chmod(w.cc, 0755))
		abort();
	return w;
}

/* Reads logged calls, split into compiles (`-c`) and everything else (links). */
typedef struct {
	usize compiles;
	usize links;
	usize pic_compiles;
	char  link[4096]; // last link call
} CcCalls;

static CcCalls cc_calls(const LoggingCc *w)
{
	CcCalls c = {0};
	FILE *f = fopen(w->log, "r");
	if (!f)
		return c;
	defer(fclose, f);

	char line[4096];
	while (fgets(line, sizeof(line), f)) {
		if (strstr(line, " -c ") || strncmp(line, "-c ", 3) == 0) {
			c.compiles++;
			if (strstr(line, "-fPIC"))
				c.pic_compiles++;
		} else {
			c.links++;
			snprintf(c.link, sizeof(c.link), "%s", line);
		}
	}
	return c;
}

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
		"    if (strcmp(NOUR_PROJECT_NAME, \"ConfigApp\") != 0) return 1;\n"
		"    if (strcmp(NOUR_PROJECT_VERSION, \"2.3.4\") != 0) return 2;\n"
		"    if (NOUR_VERSION_MAJOR != 2 || NOUR_VERSION_MINOR != 3 || NOUR_VERSION_PATCH != 4) return 3;\n"
		"    if (strcmp(NOUR_TARGET_NAME, \"config_bin\") != 0) return 4;\n"
		"    if (strcmp(NOUR_BUILD_PROFILE, \"staging\") != 0) return 5;\n"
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

/* Builds once and reports only the compiler calls made by that build. */
static CcCalls build_calls(const Project *proj, const char *dir, const LoggingCc *w, Result *res)
{
	remove(w->log);
	*res = build_project(proj, dir);
	return cc_calls(w);
}

#define BUILD_EXPECT(n_compiles)                         \
	do {                                                 \
		Result	r;                                       \
		CcCalls c = build_calls(&proj, td.path, &w, &r); \
		ASSERT_RESULT_OK(r);                             \
		ASSERT_EQ(c.compiles, (n_compiles));             \
	} while (0)

static i32 run_built(const char *dir, const char *relpath)
{
	char cmd[700];
	snprintf(cmd, sizeof(cmd), "\"%s/%s\"", dir, relpath);
	i32 status = system(cmd);
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

TEST(Cache, unchanged_rebuild_compiles_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "src/main.c", "int calc(void); int main(void) { return calc(); }\n");
	write_test_file(td.path, "src/calc.c", "int calc(void) { return 0; }\n");

	Executable exe = {
		.kind = T_EXECUTABLE, .name = "app", .sources = (const char *[]){"src/*.c", NULL}
	};
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(2);
	BUILD_EXPECT(0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}

static bool run_sh(const char *fmt, const char *dir)
{
	char cmd[1200];
	snprintf(cmd, sizeof(cmd), fmt, dir);
	return system(cmd) == 0;
}

#define EXE(name_, ...)                                                    \
	{                                                                      \
		.kind = T_EXECUTABLE, .name = (name_), .sources = (const char *[]) \
		{                                                                  \
			__VA_ARGS__, NULL                                              \
		}                                                                  \
	}

TEST(Cache, source_edit_recompiles_only_it_and_touch_or_revert_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	const char *original = "int calc(void) { return 0; }\n";
	write_test_file(td.path, "src/main.c", "int calc(void); int main(void) { return calc(); }\n");
	write_test_file(td.path, "src/calc.c", original);
	Executable exe = EXE("app", "src/*.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(2);
	write_test_file(td.path, "src/calc.c", "int calc(void) { return 7; }\n");
	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 7);

	ASSERT_TRUE(run_sh("touch \"%s/src/main.c\"", td.path));
	BUILD_EXPECT(0);
	write_test_file(td.path, "src/calc.c", original);
	BUILD_EXPECT(0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}

TEST(Cache, header_changes_recompile_exactly_the_includers)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "src/deep.h", "#define VAL 1\n");
	write_test_file(td.path, "src/mid.h", "#include \"deep.h\"\n");
	write_test_file(
		td.path, "src/direct.c", "#include \"deep.h\"\nint direct(void) { return VAL; }\n"
	);
	write_test_file(
		td.path, "src/trans.c", "#include \"mid.h\"\nint trans(void) { return VAL; }\n"
	);
	write_test_file(
		td.path, "src/main.c",
		"int direct(void); int trans(void); int main(void) { return direct() + trans(); }\n"
	);
	Executable exe = EXE("app", "src/*.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(3);
	write_test_file(td.path, "src/deep.h", "#define VAL 2\n");
	BUILD_EXPECT(2);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 4);

	// A header newly reached through another header, tracked from this build on.
	write_test_file(td.path, "src/extra.h", "#define EXTRA 3\n");
	write_test_file(td.path, "src/mid.h", "#include \"extra.h\"\n#include \"deep.h\"\n");
	BUILD_EXPECT(1);
	BUILD_EXPECT(0);
	write_test_file(td.path, "src/extra.h", "#define EXTRA 4\n");
	BUILD_EXPECT(1);

	// A deleted header is a real compiler error, not a silent hit.
	ASSERT_TRUE(run_sh("rm \"%s/src/extra.h\"", td.path));
	Result	r;
	CcCalls c = build_calls(&proj, td.path, &w, &r);
	ASSERT_RESULT_ERR_CONTAINS(r, "Build failed for target 'app'");
	ASSERT_EQ(c.compiles, 1);
}

TEST(Cache, failed_compile_leaves_no_entry)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "main.c", "int main(void) { broken }\n");
	Executable exe = EXE("app", "main.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	Result r;
	build_calls(&proj, td.path, &w, &r);
	ASSERT_FALSE(r.ok);
	result_free(&r);
	ASSERT_TRUE(run_sh("test -z \"$(find \"%s/.nour/cache\" -type f)\"", td.path));
	CcCalls c = build_calls(&proj, td.path, &w, &r);
	ASSERT_EQ(c.compiles, 1);
	result_free(&r);

	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	BUILD_EXPECT(1);
	ASSERT_TRUE(run_sh("test -z \"$(find \"%s/.nour/cache\" -name '*.tmp.*')\"", td.path));
}

TEST(Cache, configuration_changes_miss_and_earlier_ones_hit_again)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(
		td.path, "ver.c", "#include <nour/config.h>\nint ver(void) { return NOUR_VERSION_MAJOR; }\n"
	);
	write_test_file(td.path, "main.c", "int ver(void); int main(void) { return ver(); }\n");
	write_test_file(td.path, "inc/unused.h", "\n");

	Executable exe = EXE("app", "*.c");
	Project proj = {.name = "P", .version = "1.0.0", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(2);

	// Only the source that includes the generated header sees the version.
	proj.version = "2.0.0";
	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 2);

	exe.defines = (const char *[]){"EXTRA", NULL};
	BUILD_EXPECT(2);
	exe.defines = NULL;
	BUILD_EXPECT(0);

	exe.includes = (const char *[]){"inc", NULL};
	BUILD_EXPECT(2);
	exe.cflags = (const char *[]){"-Wall", NULL};
	BUILD_EXPECT(2);

	exe.ldflags = (const char *[]){"-lm", NULL};
	BUILD_EXPECT(0);

	Result r = build_target(&proj, td.path, NULL, "release");
	ASSERT_RESULT_OK(r);
	remove(w.log);
	BUILD_EXPECT(0); // debug objects survived the release build
	remove(w.log);
	ASSERT_RESULT_OK(build_target(&proj, td.path, NULL, "release"));
	ASSERT_EQ(cc_calls(&w).compiles, 0);

	write_test_file(td.path, "ccver", "fakecc 2.0\n");
	BUILD_EXPECT(2);

	// Same version output, different command.
	char other[700];
	snprintf(other, sizeof(other), "%s -pipe", w.cc);
	proj.cc = other;
	BUILD_EXPECT(2);
}

TEST(Cache, identical_sources_stay_independent_across_header_edits)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	const char *impl = "#include \"val.h\"\nint NAME(void) { return VAL; }\n";
	write_test_file(td.path, "a/impl.c", impl);
	write_test_file(td.path, "a/val.h", "#define NAME first\n#define VAL 1\n");
	write_test_file(td.path, "b/impl.c", impl);
	write_test_file(td.path, "b/val.h", "#define NAME second\n#define VAL 2\n");
	write_test_file(
		td.path, "main.c",
		"int first(void); int second(void); int main(void) { return first() * 10 + second(); }\n"
	);
	Executable exe = EXE("app", "a/impl.c", "b/impl.c", "main.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(3);
	write_test_file(td.path, "b/val.h", "#define NAME second\n#define VAL 5\n");
	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 15);
}

TEST(Cache, depfile_paths_with_spaces_are_tracked)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char root[600];
	snprintf(root, sizeof(root), "%s/my project", td.path);

	// Enough long names that the compiler wraps the rule over several lines.
	write_test_file(root, "inc dir/a_rather_long_header_name_number_one.h", "#define ONE 1\n");
	write_test_file(root, "inc dir/a_rather_long_header_name_number_two.h", "#define TWO 2\n");
	write_test_file(
		root, "main.c",
		"#include \"a_rather_long_header_name_number_one.h\"\n"
		"#include \"a_rather_long_header_name_number_two.h\"\n"
		"int main(void) { return ONE + TWO; }\n"
	);
	Executable exe = EXE("app", "main.c");
	exe.includes = (const char *[]){"inc dir", NULL};
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	Result r;
	ASSERT_EQ(build_calls(&proj, root, &w, &r).compiles, 1);
	ASSERT_RESULT_OK(r);
	ASSERT_EQ(build_calls(&proj, root, &w, &r).compiles, 0);
	ASSERT_RESULT_OK(r);
	write_test_file(root, "inc dir/a_rather_long_header_name_number_two.h", "#define TWO 7\n");
	ASSERT_EQ(build_calls(&proj, root, &w, &r).compiles, 1);
	ASSERT_RESULT_OK(r);
	ASSERT_EQ(run_built(root, "build/debug/app"), 8);
}

// GNU-shaped rule: tab continuations, CRLF, `$$`, and an escaped space.
TEST(Cache, gnu_style_depfile_is_understood)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	// Made directly: the helper's shell `mkdir` would expand the `$`.
	char dollar[600];
	snprintf(dollar, sizeof(dollar), "%s/d$r", td.path);
	ASSERT_EQ(mkdir(dollar, 0755), 0);
	write_test_file(td.path, "d$r/one two.h", "#define ONE 1\n");
	write_test_file(td.path, "plain.h", "#define TWO 2\n");
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	// After compiling, replace the depfile with a hand-written one.
	char script[2400];
	snprintf(
		script, sizeof(script),
		"#!/bin/sh\n"
		"if [ \"$1\" = --version ]; then echo gnu; exit 0; fi\n"
		"echo \"$*\" >> '%s'\n"
		"cc \"$@\" || exit 1\n"
		"prev=\n"
		"for arg; do\n"
		"  [ \"$prev\" = -MF ] && printf '%%s' 'x.o: %s/main.c \\\n\t%s/d$$r/one\\ two.h \\\r\n %s/plain.h\n' > \"$arg\"\n"
		"  prev=$arg\n"
		"done\n",
		w.log, td.path, td.path, td.path
	);
	write_test_file(td.path, "logcc.sh", script);

	Executable exe = EXE("app", "main.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(1);
	BUILD_EXPECT(0);
	write_test_file(td.path, "d$r/one two.h", "#define ONE 9\n");
	BUILD_EXPECT(1);
	write_test_file(td.path, "plain.h", "#define TWO 9\n");
	BUILD_EXPECT(1);
}

/* Where an output link points and which file is there: a rebuilt artifact gets
 * a new inode even under the same name. */
typedef struct {
	char  target[1024];
	ino_t inode;
} Linked;

static Linked linked(const char *dir, const char *relpath)
{
	char path[700];
	snprintf(path, sizeof(path), "%s/%s", dir, relpath);

	Linked l = {0};
	struct stat st;
	if (readlink(path, l.target, sizeof(l.target) - 1) > 0 && stat(path, &st) == 0) {
		l.inode = st.st_ino;
	}
	return l;
}

TEST(Cache, static_archive_is_reused_until_a_member_changes)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	const char *original = "int one(void) { return 1; }\n";
	write_test_file(td.path, "lib/one.c", original);
	write_test_file(td.path, "lib/two.c", "int two(void) { return 2; }\n");
	write_test_file(
		td.path, "main.c",
		"int one(void); int two(void); int main(void) { return one() + two(); }\n"
	);
	Library lib = {
		.kind	 = T_LIBRARY,
		.name	 = "nums",
		.type	 = STATIC,
		.sources = (const char *[]){"lib/*.c", NULL},
	};
	Executable exe = EXE("app", "main.c");
	exe.deps = (void *[]){&lib, NULL};
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}};

	const char *out = "build/debug/libnums.a";
	BUILD_EXPECT(3);
	Linked first = linked(td.path, out);
	ASSERT_TRUE(first.inode != 0);

	BUILD_EXPECT(0);
	Linked again = linked(td.path, out);
	ASSERT_STR_EQ(again.target, first.target);
	ASSERT_EQ(again.inode, first.inode);

	write_test_file(td.path, "lib/one.c", "int one(void) { return 10; }\n");
	BUILD_EXPECT(1);
	Linked edited = linked(td.path, out);
	ASSERT_TRUE(strcmp(edited.target, first.target) != 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 12);

	write_test_file(td.path, "lib/one.c", original);
	BUILD_EXPECT(0);
	Linked reverted = linked(td.path, out);
	ASSERT_STR_EQ(reverted.target, first.target);
	ASSERT_EQ(reverted.inode, first.inode);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);

	write_test_file(td.path, "lib/three.c", "int three(void) { return 3; }\n");
	BUILD_EXPECT(1);
	ASSERT_TRUE(run_sh("ar t \"%s/build/debug/libnums.a\" | grep -q three", td.path));

	// Retargeted link, then a dangling one: both end up correct again.
	Linked current = linked(td.path, out);
	ASSERT_TRUE(run_sh("ln -sf /nonexistent \"%s/build/debug/libnums.a\"", td.path));
	BUILD_EXPECT(0);
	Linked repointed = linked(td.path, out);
	ASSERT_STR_EQ(repointed.target, current.target);

	ASSERT_TRUE(run_sh("rm \"$(readlink \"%s/build/debug/libnums.a\")\"", td.path));
	BUILD_EXPECT(0);
	Linked rebuilt = linked(td.path, out);
	ASSERT_TRUE(rebuilt.inode != 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);
}

static bool is_link(const char *dir, const char *relpath)
{
	return linked(dir, relpath).inode != 0;
}

#define BUILD_EXPECT_CALLS(n_compiles, n_links)          \
	do {                                                 \
		Result	r;                                       \
		CcCalls c = build_calls(&proj, td.path, &w, &r); \
		ASSERT_RESULT_OK(r);                             \
		ASSERT_EQ(c.compiles, (n_compiles));             \
		ASSERT_EQ(c.links, (n_links));                   \
	} while (0)

TEST(Cache, links_are_reused_and_library_changes_propagate)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	const char *original = "int base(void) { return 40; }\n";
	write_test_file(td.path, "base/base.c", original);
	write_test_file(
		td.path, "plug/plug.c", "int base(void); int plug(void) { return base() + 2; }\n"
	);
	write_test_file(td.path, "app/main.c", "int plug(void); int main(void) { return plug(); }\n");
	write_test_file(td.path, "other/main.c", "int main(void) { return 0; }\n");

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
	Executable app = EXE("app", "app/*.c");
	app.deps = (void *[]){&plug, NULL};
	Executable other = EXE("other", "other/*.c");
	Project proj = {
			.name = "P", .cc = w.cc, .targets = (void *[]){&base, &plug, &app, &other, NULL}
	};

	BUILD_EXPECT_CALLS(4, 3);
	ASSERT_TRUE(is_link(td.path, "build/debug/app"));
	ASSERT_TRUE(is_link(td.path, "build/debug/libplug.so"));
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 42);

	BUILD_EXPECT_CALLS(0, 0);

	// base changes: its shared dependent and that one's dependent relink.
	write_test_file(td.path, "base/base.c", "int base(void) { return 50; }\n");
	BUILD_EXPECT_CALLS(1, 2);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 52);

	write_test_file(td.path, "base/base.c", original);
	BUILD_EXPECT_CALLS(0, 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 42);

	other.ldflags = (const char *[]){"-lm", NULL};
	BUILD_EXPECT_CALLS(0, 1);
	other.ldflags = (const char *[]){"-lm", "-lc", NULL};
	BUILD_EXPECT_CALLS(0, 1);
	other.ldflags = (const char *[]){"-lc", "-lm", NULL}; // order counts
	BUILD_EXPECT_CALLS(0, 1);
}

TEST(Cache, static_chain_and_prebuilt_ldflag_inputs_relink)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "low/low.c", "int low(void) { return 1; }\n");
	write_test_file(td.path, "mid/mid.c", "int low(void); int mid(void) { return low() + 1; }\n");
	write_test_file(td.path, "vendor.c", "int vendor(void) { return 10; }\n");
	write_test_file(
		td.path, "main.c",
		"int mid(void); int vendor(void); int main(void) { return mid() + vendor(); }\n"
	);
	ASSERT_TRUE(run_sh("cd \"%s\" && cc -c vendor.c -o v.o && ar rcs vendor.a v.o", td.path));

	Library low = {
		.kind	 = T_LIBRARY,
		.name	 = "low",
		.type	 = STATIC,
		.sources = (const char *[]){"low/*.c", NULL},
	};
	Library mid = {
		.kind	 = T_LIBRARY,
		.name	 = "mid",
		.type	 = STATIC,
		.sources = (const char *[]){"mid/*.c", NULL},
		.deps	 = (void *[]){&low, NULL},
	};
	char vendor[600];
	snprintf(vendor, sizeof(vendor), "%s/vendor.a", td.path);
	Executable app = EXE("app", "main.c");
	app.deps = (void *[]){&mid, NULL};
	app.ldflags = (const char *[]){vendor, NULL};
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&low, &mid, &app, NULL}};

	BUILD_EXPECT_CALLS(3, 1);
	write_test_file(td.path, "low/low.c", "int low(void) { return 2; }\n");
	BUILD_EXPECT_CALLS(1, 1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 13);

	// A prebuilt library named in ldflags is a link input too.
	write_test_file(td.path, "vendor.c", "int vendor(void) { return 20; }\n");
	ASSERT_TRUE(
		run_sh("cd \"%s\" && cc -c vendor.c -o v.o && rm vendor.a && ar rcs vendor.a v.o", td.path)
	);
	BUILD_EXPECT_CALLS(0, 1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 23);
}

// Declares `lib` and `exe` in the caller's scope: their arrays must outlive the helper.
#define TWO_TARGETS(dir)                                                                   \
	write_test_file(                                                                       \
		(dir), "lib/lib.c",                                                                \
		"#include <nour/config.h>\nint ver(void) { return NOUR_VERSION_MAJOR; }\n"         \
	);                                                                                     \
	write_test_file((dir), "main.c", "int ver(void); int main(void) { return ver(); }\n"); \
	Library lib = {                                                                        \
		.kind	 = T_LIBRARY,                                                              \
		.name	 = "ver",                                                                  \
		.type	 = STATIC,                                                                 \
		.sources = (const char *[]){"lib/*.c", NULL},                                      \
	};                                                                                     \
	Executable exe = EXE("app", "main.c");                                                 \
	exe.deps	   = (void *[])                                                            \
	{                                                                                      \
		&lib, NULL                                                                         \
	}

TEST(Cache, damaged_store_entries_are_rebuilt)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

	BUILD_EXPECT(2);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);

	// Emptied object: recompiled.
	ASSERT_TRUE(
		run_sh("find \"%s/.nour/cache\" -name 'main.*.o' -exec sh -c ': > \"$0\"' {} \\;", td.path)
	);
	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);

	// Emptied archive and executable: rebuilt in place.
	ASSERT_TRUE(run_sh(": > \"%s/build/debug/libver.a\"", td.path));
	ASSERT_TRUE(run_sh(": > \"%s/build/debug/app\"", td.path));
	BUILD_EXPECT_CALLS(0, 1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);

	// A dependency record that is not one: treated as a miss, not an error.
	ASSERT_TRUE(run_sh(
		"find \"%s/.nour/cache\" -name '*.d' -exec sh -c 'echo garbage > \"$0\"' {} \\;", td.path
	));
	BUILD_EXPECT(2);
	BUILD_EXPECT(0);
}

TEST(Cache, interrupted_build_is_rerunnable_despite_leftovers)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

	// A build killed right after a compile finished, before it was stored.
	pid_t child = fork();
	ASSERT_TRUE(child >= 0);
	if (child == 0) {
		char pid[32];
		snprintf(pid, sizeof(pid), "%ld", (long)getpid());
		setenv("NOUR_TEST_KILL", pid, 1);
		Result r = build_project(&proj, td.path);
		_exit(r.ok ? 0 : 1);
	}
	i32 status = 0;
	ASSERT_EQ(waitpid(child, &status, 0), child);
	ASSERT_TRUE(WIFSIGNALED(status));
	ASSERT_TRUE(run_sh("test -n \"$(find \"%s/.nour/cache\" -name '*.tmp.*')\"", td.path));

	BUILD_EXPECT(2);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);
	BUILD_EXPECT_CALLS(0, 0);
}

TEST(Cache, edit_during_compile_is_not_stored_and_is_reported)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "h.h", "#define VAL 1\n");
	write_test_file(td.path, "main.c", "#include \"h.h\"\nint main(void) { return VAL; }\n");
	Executable exe = EXE("app", "main.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	// First build: nothing is known about this source's headers yet.
	char header[600];
	snprintf(header, sizeof(header), "%s/h.h", td.path);
	setenv("NOUR_TEST_APPEND", header, 1);
	Result r;
	build_calls(&proj, td.path, &w, &r);
	ASSERT_RESULT_ERR_CONTAINS(r, "h.h' changed while compiling");
	unsetenv("NOUR_TEST_APPEND");
	ASSERT_TRUE(
		run_sh("test -z \"$(find \"%s/.nour/cache\" -name '*.o' -o -name '*.d')\"", td.path)
	);

	BUILD_EXPECT(1);
	BUILD_EXPECT(0);

	// Known source edited during its recompile.
	write_test_file(td.path, "h.h", "#define VAL 2\n");
	char source[600];
	snprintf(source, sizeof(source), "%s/main.c", td.path);
	setenv("NOUR_TEST_APPEND", source, 1);
	build_calls(&proj, td.path, &w, &r);
	ASSERT_RESULT_ERR_CONTAINS(r, "main.c' changed while compiling");
	unsetenv("NOUR_TEST_APPEND");

	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 2);
}

TEST(Cache, concurrent_builds_leave_valid_outputs)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Executable second = EXE("second", "main.c");
	second.deps = (void *[]){&lib, NULL};
	Project proj = {
			 .name	  = "P",
			 .version = "3.0.0",
			 .cc	  = w.cc,
			 .targets = (void *[]){&lib, &exe, &second, NULL},
	 };

	for (i32 round = 0; round < 3; ++round) {
		ASSERT_TRUE(run_sh("cd \"%s\" && rm -rf .nour build", td.path));
		pid_t kids[4];
		for (usize i = 0; i < 4; ++i) {
			kids[i] = fork();
			ASSERT_TRUE(kids[i] >= 0);
			if (kids[i] == 0) {
				Result r = build_project(&proj, td.path);
				_exit(r.ok ? 0 : 1);
			}
		}
		for (usize i = 0; i < 4; ++i) {
			i32 status = 0;
			ASSERT_EQ(waitpid(kids[i], &status, 0), kids[i]);
			ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
		}
		ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);
		ASSERT_EQ(run_built(td.path, "build/debug/second"), 3);
		BUILD_EXPECT_CALLS(0, 0);
	}
}

TEST(Cache, repeated_builds_stay_noops_and_sources_keep_a_fixed_order)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	// Created out of order on purpose.
	write_test_file(td.path, "src/z.c", "int z(void) { return 0; }\n");
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "src/a.c", "int a(void) { return 0; }\n");
	write_test_file(td.path, "src/m.c", "int m(void) { return 0; }\n");
	Executable exe = EXE("app", "src/*.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT_CALLS(4, 1);

	FILE *f = fopen(w.log, "r");
	ASSERT_TRUE(f != NULL);
	char log[8192] = {0};
	usize n = fread(log, 1, sizeof(log) - 1, f);
	fclose(f);
	log[n] = '\0';
	const char *pa = strstr(log, "src/a.c"), *pm = strstr(log, "src/m.c");
	const char *pmain = strstr(log, "src/main.c"), *pz = strstr(log, "src/z.c");
	ASSERT_TRUE(pa && pm && pmain && pz && pa < pm && pm < pmain && pmain < pz);

	for (i32 i = 0; i < 15; ++i) {
		BUILD_EXPECT_CALLS(0, 0);
	}
}

static usize cache_files(const char *dir)
{
	char cmd[700];
	snprintf(cmd, sizeof(cmd), "find \"%s/.nour/cache\" -type f | wc -l", dir);
	FILE *p = popen(cmd, "r");
	usize n = 0;
	if (p) {
		if (fscanf(p, "%zu", &n) != 1)
			n = 0;
		pclose(p);
	}
	return n;
}

TEST(Gc, removes_stale_entries_and_costs_no_rebuild)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

	BUILD_EXPECT(2);
	ASSERT_RESULT_OK(build_target(&proj, td.path, NULL, "release"));
	usize current = cache_files(td.path);
	ASSERT_TRUE(current > 0);

	// Nothing is stale yet.
	usize removed = 99;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_EQ(removed, 0);
	ASSERT_EQ(cache_files(td.path), current);

	// Editing leaves the previous object, dependency record, archive and link behind.
	write_test_file(
		td.path, "lib/lib.c", "#include <nour/config.h>\nint ver(void) { return 4; }\n"
	);
	BUILD_EXPECT(1);
	ASSERT_RESULT_OK(build_target(&proj, td.path, NULL, "release"));
	ASSERT_TRUE(cache_files(td.path) > current);

	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_TRUE(removed > 0);
	ASSERT_EQ(cache_files(td.path), current);

	// Both profiles keep working without redoing anything.
	BUILD_EXPECT_CALLS(0, 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 4);
	remove(w.log);
	ASSERT_RESULT_OK(build_target(&proj, td.path, NULL, "release"));
	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles + c.links, 0);
	ASSERT_EQ(run_built(td.path, "build/release/app"), 4);
}

TEST(Gc, sweeps_leftover_temporaries_but_not_a_running_builds)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

	pid_t child = fork();
	ASSERT_TRUE(child >= 0);
	if (child == 0) {
		char pid[32];
		snprintf(pid, sizeof(pid), "%ld", (long)getpid());
		setenv("NOUR_TEST_KILL", pid, 1);
		Result r = build_project(&proj, td.path);
		_exit(r.ok ? 0 : 1);
	}
	i32 status = 0;
	ASSERT_EQ(waitpid(child, &status, 0), child);
	ASSERT_TRUE(WIFSIGNALED(status));
	ASSERT_TRUE(run_sh("test -n \"$(find \"%s/.nour/cache\" -name '*.tmp.*')\"", td.path));

	// A temporary belonging to a live process (this one) must survive.
	char mine[800];
	snprintf(
		mine, sizeof(mine), "%s/.nour/cache/debug/lib-ver/objects/x.tmp.%ld.o", td.path,
		(long)getpid()
	);
	write_test_file(td.path, ".nour/cache/debug/lib-ver/objects/placeholder", "");
	FILE *f = fopen(mine, "w");
	ASSERT_TRUE(f != NULL);
	fclose(f);

	usize removed = 0;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_TRUE(removed > 0);
	ASSERT_TRUE(
		run_sh("test -z \"$(find \"%s/.nour/cache\" -name '*.tmp.*' ! -name 'x.tmp.*')\"", td.path)
	);
	ASSERT_EQ(access(mine, F_OK), 0);
	remove(mine);

	BUILD_EXPECT(2);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);
}

TEST(Gc, leaves_targets_without_a_live_list_alone)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

	BUILD_EXPECT(2);
	write_test_file(
		td.path, "lib/lib.c", "#include <nour/config.h>\nint ver(void) { return 4; }\n"
	);
	BUILD_EXPECT(1);
	ASSERT_TRUE(run_sh("find \"%s/.nour/cache\" -name live -delete", td.path));
	usize before = cache_files(td.path);

	// Without a record of what is current, deleting entries could cost a rebuild.
	usize removed = 99;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_EQ(removed, 0);
	ASSERT_EQ(cache_files(td.path), before);
	BUILD_EXPECT_CALLS(0, 0);
}

TEST(Gc, removes_the_legacy_object_directory)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, ".nour/obj/old/s0_a.o", "x");

	usize removed = 0;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_TRUE(removed > 0);
	ASSERT_NE(access(td.path, F_OK), -1);
	ASSERT_TRUE(run_sh("test ! -e \"%s/.nour/obj\"", td.path));
}

TEST(Cache, reverting_a_header_that_changed_the_includes_reuses_the_object)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	const char *original = "#define VAL 1\n";
	write_test_file(td.path, "h.h", original);
	write_test_file(td.path, "extra.h", "#define EXTRA 5\n");
	write_test_file(td.path, "main.c", "#include \"h.h\"\nint main(void) { return VAL; }\n");
	Executable exe = EXE("app", "main.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(1);
	write_test_file(td.path, "h.h", "#include \"extra.h\"\n#define VAL EXTRA\n");
	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 5);

	write_test_file(td.path, "h.h", original);
	BUILD_EXPECT_CALLS(0, 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 1);

	// And forward again, without compiling.
	write_test_file(td.path, "h.h", "#include \"extra.h\"\n#define VAL EXTRA\n");
	BUILD_EXPECT_CALLS(0, 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 5);
}

/* Runs a build and returns what it printed to stdout. */
static const char *build_output(const Project *proj, const char *dir, char *buf, usize cap)
{
	char path[700];
	snprintf(path, sizeof(path), "%s/stdout.txt", dir);
	fflush(stdout);
	i32 saved = dup(fileno(stdout));
	FILE *f = freopen(path, "w", stdout);
	if (!f)
		abort();
	Result r = build_project(proj, dir);
	result_free(&r);
	fflush(stdout);
	dup2(saved, fileno(stdout));
	close(saved);

	usize n = 0;
	FILE *in = fopen(path, "r");
	if (in) {
		n = fread(buf, 1, cap - 1, in);
		fclose(in);
	}
	buf[n] = '\0';
	return buf;
}

TEST(Cache, a_repaired_output_link_is_reported_as_a_miss)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "one.c", "int one(void) { return 1; }\n");
	write_test_file(td.path, "main.c", "int one(void); int main(void) { return one(); }\n");
	Library lib = {
		.kind	 = T_LIBRARY,
		.name	 = "nums",
		.type	 = STATIC,
		.sources = (const char *[]){"one.c", NULL},
	};
	Executable exe = EXE("app", "main.c");
	exe.deps = (void *[]){&lib, NULL};
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}};

	char out[4096];
	ASSERT_TRUE(
		strstr(
			build_output(&proj, td.path, out, sizeof(out)), "nums: 1/1 objects reused, archived"
		) == NULL
	);
	ASSERT_TRUE(
		strstr(
			build_output(&proj, td.path, out, sizeof(out)),
			"nums: 1/1 objects reused, reused archive"
		) != NULL
	);

	ASSERT_TRUE(run_sh("ln -sf /nonexistent \"%s/build/debug/libnums.a\"", td.path));
	build_output(&proj, td.path, out, sizeof(out));
	ASSERT_TRUE(strstr(out, "reused archive") == NULL);
	ASSERT_TRUE(strstr(out, "nums: 1/1 objects reused, archived") != NULL);
	ASSERT_TRUE(strstr(build_output(&proj, td.path, out, sizeof(out)), "reused archive") != NULL);
}

TEST(Gc, refuses_while_a_build_is_running)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

	pid_t child = fork();
	ASSERT_TRUE(child >= 0);
	if (child == 0) {
		setenv("NOUR_TEST_SLEEP", "2", 1);
		Result r = build_project(&proj, td.path);
		_exit(r.ok ? 0 : 1);
	}

	usleep(700 * 1000); // the child is inside its first compile by now
	usize removed = 0;
	ASSERT_RESULT_ERR_CONTAINS(cache_gc(td.path, &removed), "a build is running");

	i32 status = 0;
	ASSERT_EQ(waitpid(child, &status, 0), child);
	ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	BUILD_EXPECT_CALLS(0, 0);
}

TEST(Gc, does_nothing_where_nothing_was_built)
{
	TMPDIR_AUTO(td);
	usize removed = 9;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_EQ(removed, 0);
	ASSERT_TRUE(run_sh("test ! -e \"%s/.nour\"", td.path));
}

TEST(Gc, sweeps_generated_header_leftovers_of_dead_processes)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};
	BUILD_EXPECT(2);

	// Left by a process that died between writing and renaming.
	write_test_file(td.path, ".nour/config/debug/app/nour/config.h.tmp.99999999", "x");
	write_test_file(td.path, ".nour/cache/debug/exe-app/app.tmp.99999999", "x");

	usize removed = 0;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_EQ(removed, 2);
	ASSERT_TRUE(run_sh("test -z \"$(find \"%s/.nour\" -name '*.tmp.*')\"", td.path));
	BUILD_EXPECT_CALLS(0, 0);
}
