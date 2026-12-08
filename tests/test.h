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

#define ASSERT_PREPROCESS(input_code, ...)                       \
	do {                                                         \
		char *_out __attribute__((cleanup(tf_free_str))) = NULL; \
		ASSERT_RESULT_OK(preprocess_str((input_code), &_out));   \
		ASSERT_NOT_NULL(_out);                                   \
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
	const char *tmp = getenv("TMPDIR");
	if (!tmp || !*tmp)
		tmp = "/tmp";
	// macOS's TMPDIR ends in a slash; a path with `//` would not match one the LSP index normalized.
	usize len = strlen(tmp);
	while (len > 1 && tmp[len - 1] == '/')
		len--;
	snprintf(buf, cap, "%.*s/nour_test_XXXXXX", (int)len, tmp);
	if (!mkdtemp(buf)) {
		buf[0] = '\0';
		return false;
	}
	return true;
}

static inline void test_tmpdir_cleanup(const char *path)
{
	if (!path || !path[0])
		return;
	char cmd[1024];
	snprintf(cmd, sizeof(cmd), "rm -rf \"%s\"", path);
	system(cmd);
}

typedef struct {
	char path[256];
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
