// Which machine a Toolchain's compiler builds for, found by asking the compiler.
#pragma once

#include "arena.h"
#include "nour.h"
#include "types.h"

// The operating system a build is for, which decides names and link flags.
typedef enum { OS_OTHER, OS_LINUX, OS_MACOS, OS_WINDOWS } TargetOs;

#ifdef _WIN32
// Capture both streams because Visual C++ writes the compiler banner to stderr.
Result		toolchain_probe(Arena *a, const char *cc, const char *args, char **text);
const char *toolchain_program_path(Arena *a, const char *command);
#endif

// Whether this compiler command uses the Visual C++ command line.
bool		toolchain_is_msvc(const char *cc);
bool		toolchain_is_librarian(const char *ar);
const char *toolchain_path(const char *project_dir, const char *path);

/* The C compiler of this machine, which builds manifests and the user's code when
 * nothing names one: $NOUR_CC when set, else the first of cc, clang and gcc on
 * PATH. `*out` is the name as found, such as "clang", and lives for the process.
 * Looked up once; host_cc_reset forgets it, for tests that change the environment. */
Result host_cc(Arena *a, const char **out);
void   host_cc_reset(void);
// What to run to get a compiler on this OS, such as "xcode-select --install".
const char *host_cc_hint(Arena *a);
// The Linux half of host_cc_hint, reading the os-release file at `path`.
const char *host_cc_hint_from(Arena *a, const char *os_release_path);

// The manifest's toolchain of that name, or NULL.
const Toolchain *toolchain_find(const Project *proj, const char *name);
// What `tc` targets; this machine's OS without one, or when it cannot be told.
TargetOs toolchain_os(const Toolchain *tc);
// Whether the toolchain's compiler takes --target: one the user did not name, or a
// clang, which may go by another name, such as `cc` on macOS or `zig cc`.
bool toolchain_takes_target_flag(const Toolchain *tc);
/* The triple `tc` builds for when that is another OS or CPU than this machine's,
 * else NULL, also when it cannot be told. */
const char *toolchain_foreign_triple(Arena *a, const Project *proj, const Toolchain *tc);
/* Fails unless `name`, when given, names a machine and its tools exist. `tc` is
 * what the manifest declares under that name, and `cc` the compiler it comes to. */
Result toolchain_check(
	Arena *a, const Project *proj, const char *name, const Toolchain *tc, const char *cc
);
