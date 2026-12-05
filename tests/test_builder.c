#include "test.h"
#include "builder.h"
#include "nour.h"
#include "types.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

	char script[1400];
	snprintf(script, sizeof(script), "#!/bin/sh\necho \"$*\" >> \"%s\"\nexec cc \"$@\"\n", w.log);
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
	snprintf(header_path, sizeof(header_path), "%s/.nour/nour/config.h", td.path);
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
	const char *obj = strstr(c.link, "plug.c.o");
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
