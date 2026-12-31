#pragma once

/* Nour's own test helpers, on top of the <nour/test.h> that Nour ships: the
 * suites run under `nour test`, like any other project's. */

#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <nour/test.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "types.h"
#include "arena.h"
#include "fs.h"

#define ASSERT_RESULT_OK(res_expr)                                             \
	do {                                                                       \
		Result _r __attribute__((cleanup(result_free))) = (res_expr);          \
		if (!_r.ok) {                                                          \
			TEST_FAIL("Result is Err: %s", _r.error ? _r.error : "(unknown)"); \
		}                                                                      \
	} while (0)

#define ASSERT_RESULT_ERR(res_expr)                                   \
	do {                                                              \
		Result _r __attribute__((cleanup(result_free))) = (res_expr); \
		if (_r.ok) {                                                  \
			TEST_FAIL("expected Result to be Err, but got Ok");       \
		}                                                             \
	} while (0)

#define ASSERT_RESULT_ERR_CONTAINS(res_expr, needle)                  \
	do {                                                              \
		Result _r __attribute__((cleanup(result_free))) = (res_expr); \
		if (_r.ok) {                                                  \
			TEST_FAIL("expected Result to be Err, but got Ok");       \
		}                                                             \
		ASSERT_STR_CONTAINS(_r.error, (needle));                      \
	} while (0)

static inline void tf_free_str(char **p)
{
	if (*p) {
		free(*p);
		*p = NULL;
	}
}

// Removes `#line` markers in place: assertions about the code
// itself must not depend on which manifest lines it maps to.
static inline void drop_line_markers(char *s)
{
	char *out = s;
	for (char *line = s; *line;) {
		char *nl = strchr(line, '\n');
		usize len = nl ? (usize)(nl - line) + 1 : strlen(line);
		if (strncmp(line, "#line ", 6) != 0) {
			memmove(out, line, len);
			out += len;
		}
		line += len;
	}
	*out = '\0';
}

#define ASSERT_PREPROCESS(input_code, ...)                       \
	do {                                                         \
		char *_out __attribute__((cleanup(tf_free_str))) = NULL; \
		ASSERT_RESULT_OK(preprocess_str((input_code), &_out));   \
		ASSERT_NOT_NULL(_out);                                   \
		drop_line_markers(_out);                                 \
		const char *_needles[] = {__VA_ARGS__, NULL};            \
		for (i32 _i = 0; _needles[_i]; ++_i) {                   \
			ASSERT_STR_CONTAINS(_out, _needles[_i]);             \
		}                                                        \
	} while (0)

#define ASSERT_PREPROCESS_ERR(input_code)                        \
	do {                                                         \
		char *_out __attribute__((cleanup(tf_free_str))) = NULL; \
		ASSERT_RESULT_ERR(preprocess_str((input_code), &_out));  \
		ASSERT_NULL(_out);                                       \
	} while (0)

static inline bool test_tmpdir_make(char *buf, usize cap)
{
	arena_scratch(a, 512);
	const char *dir = NULL;
	Result r = fs_make_temp_dir(&a, "nour_test_", &dir);
	if (!r.ok || strlen(dir) >= cap) {
		if (r.ok) {
			Result cleanup = fs_remove_dir(dir);
			result_free(&cleanup);
		}
		result_free(&r);
		buf[0] = '\0';
		return false;
	}
	memcpy(buf, dir, strlen(dir) + 1);
	return true;
}

static inline void test_tmpdir_cleanup(const char *path)
{
	if (!path || !path[0])
		return;
	Result r = fs_remove_dir(path);
	result_free(&r);
}

typedef struct {
#ifdef _WIN32
	char path[4096];
#else
	char path[256];
#endif
} TmpDir;

static inline void tmpdir_drop(TmpDir *t)
{
	if (t->path[0]) {
		test_tmpdir_cleanup(t->path);
		t->path[0] = '\0';
	}
}

#define TMPDIR_AUTO(n)                                      \
	TmpDir n __attribute__((cleanup(tmpdir_drop))) = {{0}}; \
	test_tmpdir_make(n.path, sizeof(n.path))

void unload_manifest(void);
#define LOADER_AUTO defer(unload_manifest)

#define TEST_SILENT(...)                          \
	do {                                          \
		i32 _saved = dup(fileno(stderr));         \
		i32 _null  = open("/dev/null", O_WRONLY); \
		if (_null >= 0) {                         \
			dup2(_null, fileno(stderr));          \
			close(_null);                         \
		}                                         \
		__VA_ARGS__;                              \
		if (_saved >= 0) {                        \
			dup2(_saved, fileno(stderr));         \
			close(_saved);                        \
		}                                         \
	} while (0)
