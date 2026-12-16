#pragma once

#include "types.h"

/* Error codes */
typedef enum {
	ERR_OK = 0,
	ERR_UNKNOWN,
	ERR_FAILED,
	ERR_TARGET_EXIT,
	ERR_PROC_EXIT,
	ERR_CMD_STATUS,
	ERR_OUT_OF_MEMORY,
	ERR_INDEX_BOUNDS,
	ERR_TIMEOUT,
	ERR_DIR_CREATE,
	ERR_FILE_OPEN,
	ERR_FILE_WRITE,
	ERR_FILE_REMOVE,
	ERR_FILE_NOT_FOUND,
	ERR_FILE_READ,
	ERR_NO_PROJECT,
	ERR_UNCLOSED_ARRAY,
	ERR_DEPTH_LIMIT,
	ERR_PARSE_LINE,
	ERR_COMPILE_FAIL,
	ERR_DLOPEN,
	ERR_DLSYM,
	ERR_NULL_PROJECT,
	ERR_TARGET_NOT_FOUND,
	ERR_TARGET_NO_SOURCES,
	ERR_TARGET_NO_ROOT,
	ERR_TARGET_NO_MATCH,
	ERR_TARGET_ZERO_SOURCES,
	ERR_BUILD_FAILED,
	ERR_BUILD_FAILED_MANY,
	ERR_LIB_UNIMPLEMENTED,
	ERR_UNKNOWN_TARGET,
	ERR_NOT_EXECUTABLE,
	ERR_NO_EXE_TARGET,
	ERR_MODULE_NO_MATCH,
	ERR_UNKNOWN_FLAG,
	ERR_FLAG_REQUIRES_VAL,
	ERR_FLAG_EXPECTS_INT,
	ERR_UNKNOWN_SHORT_FLAG,
	ERR_SHORT_REQUIRES_VAL,
	ERR_SHORT_EXPECTS_INT,
	ERR_TOO_MANY_ARGS,
	ERR_MISSING_REQ_FLAG,
	ERR_INVALID_NAME,
	ERR_DIR_EXISTS,
	ERR_FILE_EXISTS,
	ERR_GETCWD,
	ERR_CIRCULAR_DEP,
	ERR_INVALID_DEP,
	ERR_INVALID_DECL,
	ERR_DUPLICATE_TARGET,
	ERR_DEP_DEPTH,
	ERR_AMBIGUOUS_EXEC,
	ERR_BUILD_RUNNING,
	ERR_FILE_RENAME,
	ERR_COMPILER_ID,
	ERR_DEP_CHANGED,
	ERR_DEP_VANISHED,
	ERR_INVALID_PROFILE,
	ERR_TARGET_UNNAMED,
	ERR_NULL_ARG,
	ERR_MEMORY_STREAM,
	ERR_MISSING_NAME,
	ERR_UNSAFE_PATH,
	ERR_CLEAN_FAILED,
	ERR_TEST_IN_TARGETS,
	ERR_NOT_A_TEST,
	ERR_NO_TESTS,
	ERR_TEST_DUPLICATE_FILE,
	ERR_PROC_SPAWN,
	ERR_PROC_WAIT,
	ERR_TEST_NO_DATA,
	ERR_UNKNOWN_PROFILE,
	ERR_PKG_CONFIG_START,
	ERR_SYSTEM_LIB,
	ERR_PREBUILT_MISSING,
	ERR_PREBUILT_EXTENSION,
	ERR_PREBUILT_WITH_SOURCES,
	ERR_PREBUILT_TYPE,
	ERR_OUTPUT_NAME_CLASH,
	ERR_TEMP_DIR_CREATE,
	ERR_ACTION_FAILED,
	ERR_ACTION_NO_OUTPUT,
	ERR_ACTION_NAME_TAKEN,
	ERR_PLACEHOLDER_UNAVAILABLE,
	ERR_ACTION_CYCLE,
	ERR_ACTION_UNKNOWN,
	ERR_INTERPRETER_NOT_FOUND,
	ERR_EXE_UNKNOWN,
	ERR_EXE_CYCLE,
	ERR_AFTER_NOTHING_BUILT,
	ERR_GIT_NOT_FOUND,
	ERR_GIT_INCOMPLETE,
	ERR_GIT_FETCH,
	ERR_GIT_LOCK_LINE,
	ERR_GIT_UNKNOWN,
	ERR_GIT_BAD_VALUE,
	ERR_TOOLCHAIN_UNKNOWN,
	ERR_TOOLCHAIN_INCOMPLETE,
	ERR_TOOLCHAIN_CC_NOT_FOUND,
	ERR_TOOLCHAIN_NOT_RUNNABLE,
	ERR_TOOLCHAIN_AR_NOT_FOUND,
	ERR_TOOLCHAIN_WINDOWS_SHARED,
	ERR_CLEAN_PROFILE,
	ERR_TOOLCHAIN_HOST_LIBS,
	ERR_TOOLCHAIN_CC_NO_TARGET,
	ERR_TOOLCHAIN_CC_WRONG_MACHINE,
	ERR_GIT_FROM_MODS,
	ERR_IMPORT_NO_MANIFEST,
	ERR_IMPORT_UNKNOWN,
	ERR_IMPORT_FIELDS,
	ERR_IMPORT_ACTIONS,
	ERR_IMPORT_TWICE,
	ERR_IMPORT_NOT_LIBRARY,
	ERR_IMPORT_REV,
	ERR_IMPORT_TWO_GITS,
	ERR_EXPORT_INVALID,
	ERR_ADD_BAD_VALUE,
	ERR_ADD_OTHER_REV,
	ERR_ADD_CHOOSE,
	ERR_ADD_NOTHING,
	ERR_ADD_NO_MANIFEST,
	ERR_ADD_NO_REV,
	ERR_ADD_BROKE,
	ERR_ADD_UNREACHABLE,
	ERR_ADD_UNKNOWN,
	ERR_NO_HOST_CC,
	ERR_NOUR_CC_NOT_FOUND,
	ERR_HOST_CC_BROKEN,
	ERR_RECIPE_FIELDS,
	ERR_RECIPE_NO_FROM,
	ERR_RECIPE_NO_CMAKE,
	ERR_RECIPE_STEP,
	ERR_RECIPE_NO_LIB,
	ERR_RECIPE_NO_VCPKG,
	ERR_RECIPE_NO_PKG_CONFIG,
	ERR_RECIPE_NO_PC,
	ERR_RECIPE_VCPKG_TOOLCHAIN,
	ERR_MAX,
} ErrorCode;

/* Error messages array (indexed by error code) */
// Shared by the two host compiler messages.
#define HOST_CC_NEEDED "         Nour needs one to read project.nour and to build your code.\n"

__attribute__((unused)) static const char *const messages[] = {
	[ERR_OK] = "success",
	[ERR_UNKNOWN] = "something went wrong: %s",
	[ERR_FAILED] = "%s",
	[ERR_TARGET_EXIT] = "target '%s' exited with code %d",
	[ERR_PROC_EXIT] = "process '%s' exited with code %d",
	[ERR_CMD_STATUS] = "command failed with exit status %d",
	[ERR_ACTION_NO_OUTPUT] = "action '%s' ran but did not make '%s', which its makes: lists",
	[ERR_OUT_OF_MEMORY] = "out of memory: failed to allocate %d bytes",
	[ERR_INDEX_BOUNDS] = "index %d out of bounds (max %d)",
	[ERR_TIMEOUT] = "operation timed out after %d ms",
	[ERR_DIR_CREATE] = "failed to create directory '%s'",
	[ERR_FILE_OPEN] = "failed to open file '%s': %s",
	[ERR_FILE_WRITE] = "failed to write content to '%s'",
	[ERR_FILE_REMOVE] = "failed to remove '%s': %s",
	[ERR_FILE_NOT_FOUND] = "could not find '%s'",
	[ERR_FILE_READ] = "failed to read file '%s': %s",
	[ERR_NO_PROJECT] = "No Project declaration found in '%s'",
	[ERR_UNCLOSED_ARRAY] = "Unclosed array in '%s'",
	[ERR_DEPTH_LIMIT] = "Include depth limit exceeded (max %d) while processing '%s'",
	[ERR_PARSE_LINE] = "syntax error in '%s' at line %d: %s",
	[ERR_COMPILE_FAIL] = "Failed to compile '%s' into shared library",
	[ERR_DLOPEN] = "dlopen failed: %s",
	[ERR_DLSYM] = "dlsym failed: %s",
	[ERR_NULL_PROJECT] = "nour_get_project returned NULL",
	[ERR_TARGET_NOT_FOUND] = "Target '%s' not found in project '%s'",
	[ERR_TARGET_NO_SOURCES] = "Target '%s' has no sources specified",
	[ERR_TARGET_NO_ROOT] = "Target '%s': root file '%s' not found",
	[ERR_TARGET_NO_MATCH] = "Target '%s': no files found matching '%s'",
	[ERR_TARGET_ZERO_SOURCES] = "Target '%s': zero source files resolved",
	[ERR_BUILD_FAILED] = "Build failed for target '%s'",
	[ERR_BUILD_FAILED_MANY] = "%zu compiles failed",
	[ERR_LIB_UNIMPLEMENTED] = "Target '%s': library builds are not yet implemented",
	[ERR_UNKNOWN_TARGET] = "Target '%s': unknown target kind",
	[ERR_NOT_EXECUTABLE] = "target '%s' is not an executable",
	[ERR_NO_EXE_TARGET] = "no executable target found to run in project '%s'",
	[ERR_MODULE_NO_MATCH] = "Module '%s': no files found matching '%s'",
	[ERR_UNKNOWN_FLAG] = "unknown flag '--%.*s'",
	[ERR_FLAG_REQUIRES_VAL] = "'--%.*s' requires a value",
	[ERR_FLAG_EXPECTS_INT] = "'--%.*s' expects integer",
	[ERR_UNKNOWN_SHORT_FLAG] = "unknown flag '-%c'",
	[ERR_SHORT_REQUIRES_VAL] = "'-%c' requires a value",
	[ERR_SHORT_EXPECTS_INT] = "'-%c' expects integer",
	[ERR_TOO_MANY_ARGS] = "too many arguments",
	[ERR_MISSING_REQ_FLAG] = "required flag '--%s' not provided",
	[ERR_INVALID_NAME] = "invalid project name '%s'. Must be a valid C identifier",
	[ERR_DIR_EXISTS] = "directory '%s' already exists",
	[ERR_FILE_EXISTS] = "'%s' already exists in current directory",
	[ERR_GETCWD] = "failed to get current working directory",
	[ERR_CIRCULAR_DEP] = "circular dependency detected: %s",
	[ERR_INVALID_DEP] = "target '%s' depends on '%s', which is not listed: add &%s to .targets",
	[ERR_INVALID_DECL] = "invalid declaration name '%s': must be a valid C identifier",
	[ERR_DUPLICATE_TARGET] = "duplicate target name '%s'",
	[ERR_DEP_DEPTH] = "dependency depth limit exceeded (max %d) at target '%s'",
	[ERR_AMBIGUOUS_EXEC] = "multiple executable targets in project '%s'; specify one with --target",
	[ERR_BUILD_RUNNING] = "a build is running in '%s'; try again when it finishes",
	[ERR_FILE_RENAME] = "failed to move '%s' to '%s': %s",
	[ERR_COMPILER_ID] = "cannot identify compiler '%s': %s",
	[ERR_DEP_CHANGED] = "'%s' changed while compiling; run the build again",
	[ERR_DEP_VANISHED] = "a dependency of '%s' disappeared while compiling",
	[ERR_INVALID_PROFILE] = "invalid profile name '%s'",
	[ERR_TARGET_UNNAMED] = "target declaration at index %zu has no name",
	[ERR_NULL_ARG] = "null argument passed to %s",
	[ERR_MEMORY_STREAM] = "cannot open an in-memory stream: %s",
	[ERR_MISSING_NAME] = "'%s' requires a project name. Usage: %s %s <name>",
	[ERR_UNSAFE_PATH] = "refusing to remove unsafe path '%s' listed in %s",
	[ERR_CLEAN_FAILED] = "failed to remove %zu directories during clean",
	[ERR_TEST_IN_TARGETS] = "'%s' is a Test: Tests are found, not listed in .targets",
	[ERR_NOT_A_TEST] = "'%s' in .tests is not a Test",
	[ERR_NO_TESTS] =
		"project '%s' has no tests: add a file such as tests/example.c, or declare a Test",
	[ERR_TEST_DUPLICATE_FILE] = "Test '%s': two test files are named '%s'",
	[ERR_PROC_SPAWN] = "cannot start '%s': %s",
	[ERR_PROC_WAIT] = "waiting for a child process failed: %s",
	[ERR_TEST_NO_DATA] = "Test '%s': data directory '%s' not found",
	[ERR_UNKNOWN_PROFILE] = "unknown profile '%s'; valid profiles: %s",
	[ERR_PKG_CONFIG_START] =
		"cannot run '%s', needed for system library '%s' of '%s'; install pkg-config or set PKG_CONFIG",
	[ERR_SYSTEM_LIB] = "system library '%s' of '%s': %s",
	[ERR_PREBUILT_MISSING] = "Library '%s': prebuilt library '%s' not found",
	[ERR_PREBUILT_EXTENSION] =
		"Library '%s': '%s' is not a library file; .path takes .a, .so, .so.<version> or .dylib",
	[ERR_PREBUILT_WITH_SOURCES] =
		"Library '%s' has .path and .sources or .mods; a prebuilt library is not compiled",
	[ERR_PREBUILT_TYPE] = "Library '%s' has .type = SHARED but '%s' is a static archive",
	[ERR_OUTPUT_NAME_CLASH] = "Library '%s' and Library '%s' both put '%s' in the output directory",
	[ERR_TEMP_DIR_CREATE] = "failed to create temporary directory '%s': %s",
	[ERR_ACTION_FAILED] = "action '%s' failed in '%s' with exit status %d",
	[ERR_ACTION_NAME_TAKEN] = "action '%s' has the name of a nour command; rename it",
	[ERR_PLACEHOLDER_UNAVAILABLE] =
		"action '%s': {%s} is only available in a target's before and after hooks",
	[ERR_ACTION_CYCLE] = "actions wait for each other in a cycle: %s",
	[ERR_ACTION_UNKNOWN] = "in '%s' at line %d: 'after: %s' names no action",
	[ERR_INTERPRETER_NOT_FOUND] = "action '%s': interpreter '%s' from its '#!' line is not on PATH",
	[ERR_EXE_UNKNOWN] = "action '%s': {exe:%s} names no Executable",
	[ERR_EXE_CYCLE] = "{exe:} builds go round in a cycle: %s",
	[ERR_AFTER_NOTHING_BUILT] =
		"Library '%s' has .after, but Nour builds nothing for it (header-only or prebuilt)",
	[ERR_GIT_NOT_FOUND] = "Git '%s': the 'git' program is not on PATH",
	[ERR_GIT_INCOMPLETE] = "Git '%s' needs a url and a rev",
	[ERR_GIT_FETCH] = "Git '%s': fetching '%s' at '%s' failed: %s",
	[ERR_GIT_LOCK_LINE] = "nour.lock line %d: expected '<name> <url> <rev> <commit>'",
	[ERR_GIT_UNKNOWN] = "no Git named '%s'; the manifest declares: %s",
	[ERR_GIT_BAD_VALUE] = "Git '%s': %s '%s' must not contain whitespace or start with '-'",
	[ERR_TOOLCHAIN_UNKNOWN] = "no Toolchain named '%s'; the manifest declares: %s",
	[ERR_TOOLCHAIN_INCOMPLETE] =
		"Toolchain '%s' needs a target or a cc: it would build for this machine",
	[ERR_TOOLCHAIN_CC_NOT_FOUND] = "Toolchain '%s': the compiler '%s' is not on PATH",
	[ERR_TOOLCHAIN_NOT_RUNNABLE] =
		"Toolchain '%s' builds for '%s', which this machine cannot run; use 'nour build'",
	[ERR_TOOLCHAIN_AR_NOT_FOUND] = "Toolchain '%s': the archiver '%s' is not on PATH",
	[ERR_TOOLCHAIN_HOST_LIBS] =
		"target '%s' needs system library '%s', but Toolchain '%s' builds for another machine and "
		"has no sysroot: set .sysroot, or point PKG_CONFIG or PKG_CONFIG_LIBDIR at the target's "
		"libraries",
	[ERR_TOOLCHAIN_CC_NO_TARGET] =
		"Toolchain '%s' sets no .cc, and the Project's compiler '%s' does not accept --target: "
		"set the Toolchain's .cc to clang "
		"or to the target's own compiler",
	[ERR_TOOLCHAIN_CC_WRONG_MACHINE] =
		"Toolchain '%s' targets '%s', but its compiler '%s' builds for '%s': "
		"set .cc to a compiler "
		"for that target, or to clang",
	[ERR_CLEAN_PROFILE] = "'%s' holds a profile's builds, not a Toolchain's: nothing removed",
	[ERR_TOOLCHAIN_WINDOWS_SHARED] =
		"Library '%s': Toolchain '%s' builds for Windows, which has no shared libraries in Nour",
	[ERR_GIT_FROM_MODS] = "Library '%s': .mods cannot be used with .from",
	[ERR_IMPORT_NO_MANIFEST] =
		"Git '%s' has no project.nour to import from: use .from with .sources instead",
	[ERR_IMPORT_UNKNOWN] = "Git '%s' exports no Library '%s'; it exports: %s",
	[ERR_IMPORT_FIELDS] =
		"Library '%s': an import takes no other fields; write `Library %s = import(git, \"name\");`",
	[ERR_IMPORT_ACTIONS] =
		"Library '%s' of Git '%s' has actions, which an import does not support yet",
	[ERR_IMPORT_TWICE] = "Libraries '%s' and '%s' import the same Library '%s' of Git '%s'",
	[ERR_IMPORT_NOT_LIBRARY] = "Library '%s' of Git '%s' depends on '%s', which is not a Library",
	[ERR_IMPORT_REV] = ("two revs of %s: %s asks for '%s' and %s asks for '%s'; to choose one for "
						"all, declare `Git %s = git(\"%s\", \"%s\");` in project.nour"),
	[ERR_IMPORT_TWO_GITS] =
		"your Gits '%s' and '%s' name %s at different revs, but an import needs one: keep one",
	[ERR_ADD_BAD_VALUE] = ("'%s' cannot go in a manifest: no spaces, quotes or backslashes, and no "
						   "leading '-'"),
	[ERR_ADD_OTHER_REV] = "%s is already declared at '%s' by Git '%s': change the rev there",
	[ERR_ADD_CHOOSE] = "%s exports %s; name the ones you want, as in `nour add %s %s`",
	[ERR_ADD_NOTHING] = "%s exports no Library",
	[ERR_ADD_NO_MANIFEST] =
		("%s has no project.nour, so nothing was added. Describe its Library yourself:\n\n"
		 "Git %s = git(\"%s\", \"%s\");\n"
		 "Library %s_lib = { .from = &%s, .sources = { \"src/*.c\" }, "
		 ".public_includes = { \"include\" } };"),
	[ERR_ADD_NO_REV] = "%s has no version tag and no default branch: name one with --rev",
	[ERR_ADD_BROKE] =
		"the manifest does not compile with these lines, so nothing was changed:\n\n%s",
	[ERR_ADD_UNKNOWN] = "%s exports no Library '%s'; it exports: %s",
	[ERR_ADD_UNREACHABLE] = "cannot reach %s: %s",
	[ERR_EXPORT_INVALID] = "Project '%s': .exports holds '%s', which is not a Library in .targets",
	// Continuation lines line up under the message, after ui_error's "  error: ".
	[ERR_NO_HOST_CC] = "no C compiler found\n" HOST_CC_NEEDED
					   "         tried: $NOUR_CC (unset), cc, clang, gcc\n"
					   "         install: %s",
	[ERR_NOUR_CC_NOT_FOUND] =
		"NOUR_CC names the compiler '%s', which is not on PATH; unset it to use cc, clang or gcc",
	[ERR_HOST_CC_BROKEN] =
		"the C compiler is not set up (Command Line Tools missing)\n" HOST_CC_NEEDED
		"         install: %s",
	[ERR_RECIPE_FIELDS] =
		"Library '%s': a %s() Library builds from its own recipe: it takes no %s of its own",
	[ERR_RECIPE_NO_FROM] = "Library '%s': a recipe needs a Git to build from (.from)",
	[ERR_RECIPE_NO_CMAKE] = "Library '%s' is built with CMake, which is not on your PATH",
	[ERR_RECIPE_STEP] = "Library '%s': %s %s failed:\n%s",
	[ERR_RECIPE_NO_LIB] = "Library '%s': CMake installed no library '%s'; the install holds: %s",
	[ERR_RECIPE_NO_VCPKG] = "Library '%s' is installed with vcpkg, which is not on your PATH",
	[ERR_RECIPE_NO_PKG_CONFIG] =
		"Library '%s' is installed with vcpkg and read through pkg-config, which is not on your PATH",
	[ERR_RECIPE_NO_PC] =
		"Library '%s': vcpkg installed no pkg-config module '%s'; the install holds: %s",
	[ERR_RECIPE_VCPKG_TOOLCHAIN] =
		"Library '%s': vcpkg has no triplet for the Toolchain's target '%s'; it builds for Linux, "
		"macOS and Windows on x86, x64, arm, arm64, riscv32, riscv64, ppc64le and s390x",
};

#define error_messages messages

static inline Result _err_code(int code, ...)
{
	char fallback[64];
	const char *fmt = NULL;
	if (code < 0 || (size_t)code >= sizeof(messages) / sizeof(messages[0]) || !messages[code]) {
		snprintf(
			fallback, sizeof(fallback), "something went wrong: unknown error occurred (%d)", code
		);
		fmt = fallback;
	} else {
		fmt = messages[code];
	}

	va_list args;
	va_start(args, code);
	Result res = _vresult_err(fmt, args);
	va_end(args);
	return res;
}

#define Err(first, ...)                                                              \
	_Generic((first), char *: _err_fmt, const char *: _err_fmt, default: _err_code)( \
		first, ##__VA_ARGS__                                                         \
	)

#define err(...) Err(__VA_ARGS__)
