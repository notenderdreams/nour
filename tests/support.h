#pragma once

/* Shared by the build, cache and gc suites: temporary projects built through the
 * public build calls with a compiler wrapper that logs each call. */

#include "test.h"
#include "arena.h"
#include "nour.h"
#include "types.h"

#include <sys/types.h>

void write_test_file(const char *dir, const char *relpath, const char *content);
#ifndef _WIN32
// As write_test_file, then made executable.
void write_test_script(const char *dir, const char *relpath, const char *content);

/* Compiler wrapper for the build seam: logs each call, then runs the real cc. */
typedef struct {
	char cc[600];
	char log[600];
} LoggingCc;

LoggingCc logging_cc(const char *dir);

/* Reads logged calls, split into compiles (`-c`) and everything else (links). */
typedef struct {
	usize compiles;
	usize links;
	usize pic_compiles;
	char  link[4096]; // last link call
} CcCalls;

CcCalls cc_calls(const LoggingCc *w);

/* An archiver wrapper for a Toolchain's .ar: logs each call, then runs the real
 * ar. `cc` holds its path. */
LoggingCc logging_ar(const char *dir);

/* A pkg-config stand-in, chosen through PKG_CONFIG: logs each call as
 * "<flag> <module>" and answers from files that fake_pkg_module writes. A
 * module with no answer fails as pkg-config does. */
typedef struct {
	char path[600];
	char log[600];
	char dir[600];
} FakePkgConfig;

FakePkgConfig fake_pkg_config(const char *dir);
void		  fake_pkg_module(
			 const FakePkgConfig *p, const char *module, const char *cflags, const char *libs
		 );
// How many logged calls were exactly `call`, such as "--libs greet".
usize fake_pkg_calls(const FakePkgConfig *p, const char *call);

/* Whether at least one compile (or link, with `compiles` false) was logged and
 * every one of them carries `flag`. */
bool every_call_has(const LoggingCc *w, bool compiles, const char *flag);
// How many times `arg`, a whole word, appears across all logged links.
usize link_arg_count(const LoggingCc *w, const char *arg);

/* A system library `greet` under <dir>/sys, as an installed one would be: a
 * header and an archive, with flags the returned fake pkg-config hands out. */
FakePkgConfig install_greet(const char *dir, const char *extra_cflag);
// An app of two sources that both include <greet.h> and names `greet`.
void write_greet_app(const char *dir, const char *cc);
/* A prebuilt static library under <dir>/vendor/hello, as a vendored one would
 * be: include/hello.h and libhello.a, whose hello() returns `value`. */
void vendor_hello(const char *dir, i32 value);
/* A prebuilt shared library at <dir>/vendor/hello/<file>, with include/hello.h,
 * whose hello() returns `value`. The loader finds it through the rpath as `name`:
 * its install name is @rpath/<name> (@rpath/<file> when `name` is NULL), its
 * soname is `name` (none when NULL). */
void vendor_hello_shared(const char *dir, i32 value, const char *file, const char *name);
/* A Library `hello` prebuilt from `path`, a Library `mid` that uses it, and an
 * app that uses mid and includes <hello.h>. It prints "hello=<hello()> mid=<mid()>". */
void write_prebuilt_app(const char *dir, const char *cc, const char *path);
// nour.lock's text in `a`, or "" when there is none.
const char *lock_text(Arena *a, const char *dir);
/* Commits what is in <dir>/remote/<name> on `main`, tags it `tag` and pushes to
 * the bare <dir>/remote/<name>.git, whose url goes in `url` as file://. */
void git_publish(const char *dir, const char *name, const char *tag, char *url, usize cap);
/* A git repository <dir>/remote/hello.git, holding include/hello.h and
 * src/hello.c whose hello() returns `value`. Each call commits on `main` and
 * tags the commit `v<value>`. The url goes in `url`, as file://. */
void git_hello(const char *dir, i32 value, char *url, usize cap);
/* A project whose Git `hello` fetches `url` at `rev`, a Library `hello_lib` built
 * from it, and an app that prints "hello=<hello()>". */
void write_git_app(const char *dir, const char *cc, const char *url, const char *rev);
// A Library with no system libraries, and an app that uses it and names `module`.
void write_app_needing(const char *dir, const char *cc, const char *module);

/* Builds once and reports only the compiler calls made by that build. */
CcCalls build_calls(const Project *proj, const char *dir, const LoggingCc *w, Result *res);

#define BUILD_EXPECT(n_compiles)                         \
	do {                                                 \
		Result	r;                                       \
		CcCalls c = build_calls(&proj, td.path, &w, &r); \
		ASSERT_RESULT_OK(r);                             \
		ASSERT_EQ(c.compiles, (n_compiles));             \
	} while (0)

i32 run_built(const char *dir, const char *relpath);

bool run_sh(const char *fmt, const char *dir);

#define EXE(name_, ...)                                                    \
	{                                                                      \
		.kind = T_EXECUTABLE, .name = (name_), .sources = (const char *[]) \
		{                                                                  \
			__VA_ARGS__, NULL                                              \
		}                                                                  \
	}

/* Where an output link points and which file is there: a rebuilt artifact gets
 * a new inode even under the same name. */
typedef struct {
	char  target[1024];
	ino_t inode;
} Linked;

Linked linked(const char *dir, const char *relpath);

bool is_link(const char *dir, const char *relpath);

#define BUILD_EXPECT_CALLS(n_compiles, n_links)          \
	do {                                                 \
		Result	r;                                       \
		CcCalls c = build_calls(&proj, td.path, &w, &r); \
		ASSERT_RESULT_OK(r);                             \
		ASSERT_EQ(c.compiles, (n_compiles));             \
		ASSERT_EQ(c.links, (n_links));                   \
	} while (0)

// Declares `lib` and `exe` in the caller's scope: their arrays must outlive the helper.
#define TWO_TARGETS(dir)                                                                   \
	write_test_file(                                                                       \
		(dir), "lib/lib.c",                                                                \
		"#include <nour/config.h>\nint ver(void) { return NOUR_PKG_VERSION_MAJOR; }\n"     \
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

usize cache_files(const char *dir);

/* Runs a build and returns what it printed to stdout. */
const char *build_output(const Project *proj, const char *dir, char *buf, usize cap);

#endif

/* Run the built CLI in cwd (NULL keeps ours). Args is a Windows command tail
 * or a POSIX shell fragment. False when lookup, launch or capture fails. */
typedef struct {
	i32	 exit_code;
	char stdout_str[16384];
	char stderr_str[8192];
} CliOutput;

bool run_cli(const char *cwd, const char *args, CliOutput *out);

/* run_cli with the environment variable `name` set to `value`, or unset when
 * `value` is NULL, for that run only. */
bool run_cli_env(
	const char *cwd, const char *name, const char *value, const char *args, CliOutput *out
);

/* run_cli with PKG_CONFIG set to `pkg_config` for that run only, so a failing
 * ASSERT afterwards cannot leak it into later tests. */
bool run_cli_pkg(const char *cwd, const char *pkg_config, const char *args, CliOutput *out);

#ifndef _WIN32
/* Makes `dir` a directory to stand as the whole of PATH: a symlink for each of
 * `tools`, NULL-terminated, to the program of that name on the current PATH. An
 * entry "clang=cc" links the name clang to the program cc. Never a system directory
 * such as /bin: on merged-/usr Linux that is /usr/bin, which holds a compiler. */
void tool_dir(const char *dir, const char *const *tools);

/* A vcpkg stand-in on PATH: logs each call (its arguments, then VCPKG_ROOT) and writes the
 * install vcpkg writes, for a package whose module is `greet`: `<root>/arm64-osx/` with
 * include/greet.h, lib/libgreet.a (greet() returns 7) and lib/pkgconfig/greet.pc, plus
 * vcpkg's own `<root>/vcpkg/`. Fails with "boom" while NOUR_TEST_VCPKG_FAIL is set. While
 * NOUR_TEST_VCPKG_MODULE is set, the module(s) it names, space apart, are written in place of
 * `greet`, and none when it is empty. NOUR_TEST_VCPKG_LIBS replaces `-lgreet` in the module. */
typedef struct {
	char log[512];
	char path[4096]; // a PATH to run with: the stand-in first, then the current one
} FakeVcpkg;

FakeVcpkg fake_vcpkg(const char *dir);
// The number of times the stand-in was run.
usize fake_vcpkg_calls(const FakeVcpkg *v);
#endif
