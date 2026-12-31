#pragma once

/* Nour's test header. A test file includes it and declares cases; Nour links a
 * runner main into every test binary, so the file needs no main of its own.
 *
 *     TEST(parse, integer) { EXPECT_EQ(parse("42"), 42); }
 *
 * ASSERT_* ends the case on failure; EXPECT_* records it and goes on. */

#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void (*NourTestFn)(void);

typedef struct NourTestCase {
	const char			*suite;
	const char			*name;
	NourTestFn			 fn;
	const char			*skip; // reason, for TEST_SKIP
	struct NourTestCase *next;
} NourTestCase;

typedef struct NourTestHook {
	const char			*suite;
	NourTestFn			 fn;
	bool				 teardown;
	struct NourTestHook *next;
} NourTestHook;

void nour_test_register(NourTestCase *c);
void nour_test_register_hook(NourTestHook *h);
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 4, 5)))
#endif
void nour_test_fail(const char *file, int line, bool fatal, const char *fmt, ...);

// Arguments given after `--` to `nour test`.
int	   nour_test_argc(void);
char **nour_test_argv(void);

// `name` under the Test's `.data` directory (NOUR_TEST_DATA). The result is
// valid until the next call.
const char *test_data_path(const char *name);
// The whole file under `.data`, NUL-terminated and malloc'd, or NULL.
char *test_read_file(const char *name);

/* ─── Declarations ─── */

#define NOUR_TEST_ID_(kind, suite, name) nour_##kind##_##suite##_##name

#if defined(_MSC_VER) && !defined(__clang__)
// The CRT calls pointers from this section before main.
#pragma section(".CRT$XCU", read)
#define NOUR_REGISTER_(id)                                                                  \
	static void __cdecl id(void);                                                           \
	__declspec(allocate(".CRT$XCU")) void(__cdecl *const nour_init_##id)(void) = id; \
	static void __cdecl id(void)
#else
#define NOUR_REGISTER_(id) __attribute__((constructor)) static void id(void)
#endif
#define NOUR_REGISTER_ID_(id) NOUR_REGISTER_(id)

#define TEST(suite, name)                                         \
	static void			NOUR_TEST_ID_(fn, suite, name)(void);     \
	static NourTestCase NOUR_TEST_ID_(case, suite, name) = {      \
		#suite, #name, NOUR_TEST_ID_(fn, suite, name), NULL, NULL \
	};                                                            \
	NOUR_REGISTER_ID_(NOUR_TEST_ID_(reg, suite, name))            \
	{                                                             \
		nour_test_register(&NOUR_TEST_ID_(case, suite, name));    \
	}                                                             \
	static void NOUR_TEST_ID_(fn, suite, name)(void)

#define TEST_SKIP(suite, name, reason)                                                          \
	static NourTestCase NOUR_TEST_ID_(case, suite, name) = {#suite, #name, NULL, reason, NULL}; \
	NOUR_REGISTER_ID_(NOUR_TEST_ID_(reg, suite, name))                                          \
	{                                                                                           \
		nour_test_register(&NOUR_TEST_ID_(case, suite, name));                                  \
	}

#define NOUR_TEST_HOOK_(kind, suite, is_teardown)                   \
	static void			NOUR_TEST_ID_(kind, suite, fn)(void);       \
	static NourTestHook NOUR_TEST_ID_(kind, suite, hook) = {        \
		#suite, NOUR_TEST_ID_(kind, suite, fn), is_teardown, NULL   \
	};                                                              \
	NOUR_REGISTER_ID_(NOUR_TEST_ID_(kind, suite, reg))              \
	{                                                               \
		nour_test_register_hook(&NOUR_TEST_ID_(kind, suite, hook)); \
	}                                                               \
	static void NOUR_TEST_ID_(kind, suite, fn)(void)

// Runs before / after every case of `suite`; a teardown runs even when an ASSERT_* failed.
#define SETUP(suite)	NOUR_TEST_HOOK_(setup, suite, false)
#define TEARDOWN(suite) NOUR_TEST_HOOK_(teardown, suite, true)

/* ─── Checks ─── */

#define NOUR_CHECK_(fatal, cond, ...)                               \
	do {                                                            \
		if (!(cond)) {                                              \
			nour_test_fail(__FILE__, __LINE__, fatal, __VA_ARGS__); \
		}                                                           \
	} while (0)

#define NOUR_CMP_(fatal, a, op, b)                                                          \
	do {                                                                                    \
		long long nour_a_ = (long long)(a), nour_b_ = (long long)(b);                       \
		NOUR_CHECK_(                                                                        \
			fatal, nour_a_ op nour_b_, "expected %s %s %s, got %lld and %lld", #a, #op, #b, \
			nour_a_, nour_b_                                                                \
		);                                                                                  \
	} while (0)

#define NOUR_STR_EQ_(fatal, a, b, want)                                                          \
	do {                                                                                         \
		const char *nour_a_ = (a), *nour_b_ = (b);                                               \
		bool nour_eq_ = nour_a_ && nour_b_ ? strcmp(nour_a_, nour_b_) == 0 : nour_a_ == nour_b_; \
		NOUR_CHECK_(                                                                             \
			fatal, nour_eq_ == (want), "expected %s %s %s, got \"%s\" and \"%s\"", #a,           \
			(want) ? "==" : "!=", #b, nour_a_ ? nour_a_ : "(null)", nour_b_ ? nour_b_ : "(null)" \
		);                                                                                       \
	} while (0)

#define NOUR_STR_CONTAINS_(fatal, s, part)                                                 \
	do {                                                                                   \
		const char *nour_s_ = (s), *nour_p_ = (part);                                      \
		NOUR_CHECK_(                                                                       \
			fatal, nour_s_ && nour_p_ && strstr(nour_s_, nour_p_),                         \
			"expected %s to contain \"%s\", got \"%s\"", #s, nour_p_ ? nour_p_ : "(null)", \
			nour_s_ ? nour_s_ : "(null)"                                                   \
		);                                                                                 \
	} while (0)

#define NOUR_PTR_(fatal, a, op, b)                                                               \
	do {                                                                                         \
		const void *nour_a_ = (const void *)(a), *nour_b_ = (const void *)(b);                   \
		NOUR_CHECK_(                                                                             \
			fatal, nour_a_ op nour_b_, "expected %s %s %s, got %p and %p", #a, #op, #b, nour_a_, \
			nour_b_                                                                              \
		);                                                                                       \
	} while (0)

#define NOUR_MEM_EQ_(fatal, a, b, len)                                                            \
	NOUR_CHECK_(                                                                                  \
		fatal, memcmp((a), (b), (len)) == 0, "expected %s and %s to match over %s bytes", #a, #b, \
		#len                                                                                      \
	)

#define ASSERT_TRUE(c)			  NOUR_CHECK_(true, (c), "expected %s", #c)
#define ASSERT_FALSE(c)			  NOUR_CHECK_(true, !(c), "expected !(%s)", #c)
#define ASSERT_EQ(a, b)			  NOUR_CMP_(true, a, ==, b)
#define ASSERT_NE(a, b)			  NOUR_CMP_(true, a, !=, b)
#define ASSERT_LT(a, b)			  NOUR_CMP_(true, a, <, b)
#define ASSERT_LE(a, b)			  NOUR_CMP_(true, a, <=, b)
#define ASSERT_GT(a, b)			  NOUR_CMP_(true, a, >, b)
#define ASSERT_GE(a, b)			  NOUR_CMP_(true, a, >=, b)
#define ASSERT_STR_EQ(a, b)		  NOUR_STR_EQ_(true, a, b, true)
#define ASSERT_STR_NE(a, b)		  NOUR_STR_EQ_(true, a, b, false)
#define ASSERT_STR_CONTAINS(s, p) NOUR_STR_CONTAINS_(true, s, p)
#define ASSERT_PTR_EQ(a, b)		  NOUR_PTR_(true, a, ==, b)
#define ASSERT_NULL(p)			  NOUR_PTR_(true, p, ==, NULL)
#define ASSERT_NOT_NULL(p)		  NOUR_PTR_(true, p, !=, NULL)
#define ASSERT_MEM_EQ(a, b, len)  NOUR_MEM_EQ_(true, a, b, len)

#define EXPECT_TRUE(c)			  NOUR_CHECK_(false, (c), "expected %s", #c)
#define EXPECT_FALSE(c)			  NOUR_CHECK_(false, !(c), "expected !(%s)", #c)
#define EXPECT_EQ(a, b)			  NOUR_CMP_(false, a, ==, b)
#define EXPECT_NE(a, b)			  NOUR_CMP_(false, a, !=, b)
#define EXPECT_LT(a, b)			  NOUR_CMP_(false, a, <, b)
#define EXPECT_LE(a, b)			  NOUR_CMP_(false, a, <=, b)
#define EXPECT_GT(a, b)			  NOUR_CMP_(false, a, >, b)
#define EXPECT_GE(a, b)			  NOUR_CMP_(false, a, >=, b)
#define EXPECT_STR_EQ(a, b)		  NOUR_STR_EQ_(false, a, b, true)
#define EXPECT_STR_NE(a, b)		  NOUR_STR_EQ_(false, a, b, false)
#define EXPECT_STR_CONTAINS(s, p) NOUR_STR_CONTAINS_(false, s, p)
#define EXPECT_PTR_EQ(a, b)		  NOUR_PTR_(false, a, ==, b)
#define EXPECT_NULL(p)			  NOUR_PTR_(false, p, ==, NULL)
#define EXPECT_NOT_NULL(p)		  NOUR_PTR_(false, p, !=, NULL)
#define EXPECT_MEM_EQ(a, b, len)  NOUR_MEM_EQ_(false, a, b, len)

// Fails the case with a printf-style message and ends it.
#define TEST_FAIL(...) nour_test_fail(__FILE__, __LINE__, true, __VA_ARGS__)

/* ─── Runner ───
 * Compiled once per test binary by Nour, in a file that defines NOUR_TEST_MAIN.
 *
 * With NOUR_TEST_REPORT=<fd or Windows path>, it writes one tab-separated event per line there
 * for `nour test` to read:
 *     start <case> | failure <case> <file:line> <message> | pass <case> <ms>
 *     fail <case> <ms> | skip <case> <reason>
 * A `start` with no result after it marks where the binary crashed. Without it,
 * results are printed for a person and the exit code is 1 on any failure. */

#ifdef NOUR_TEST_MAIN

#ifdef _WIN32
#include <wchar.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <fnmatch.h>
#endif
#include <stdarg.h>
#include <time.h>

static NourTestCase *nour_cases_;
static NourTestHook *nour_hooks_;
static int			 nour_argc_;
static char		   **nour_argv_;
static FILE			*nour_report_;
static const char	*nour_current_;
static bool			 nour_failed_;
static jmp_buf		 nour_jump_;

// Appended at the end, so cases run in declaration order within a file.
void nour_test_register(NourTestCase *c)
{
	NourTestCase **at = &nour_cases_;
	while (*at) {
		at = &(*at)->next;
	}
	*at = c;
}

void nour_test_register_hook(NourTestHook *h)
{
	h->next = nour_hooks_;
	nour_hooks_ = h;
}

int nour_test_argc(void)
{
	return nour_argc_;
}

char **nour_test_argv(void)
{
	return nour_argv_;
}

const char *test_data_path(const char *name)
{
	static char buf[4096];
	const char *dir = getenv("NOUR_TEST_DATA");
	if (!dir || !dir[0] || name[0] == '/') {
		return name;
	}
	snprintf(buf, sizeof(buf), "%s/%s", dir, name);
	return buf;
}

char *test_read_file(const char *name)
{
#ifdef _WIN32
	wchar_t path[4096];
	const wchar_t *dir = _wgetenv(L"NOUR_TEST_DATA");
	size_t n = 0;
	if (dir && *dir && *name != '/' && *name != '\\' && !(name[0] && name[1] == ':')) {
		n = wcslen(dir);
		if (n + 1 >= 4096)
			return NULL;
		memcpy(path, dir, n * sizeof(*path));
		path[n++] = L'/';
	}
	if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, path + n, (int)(4096 - n)))
		return NULL;
	FILE *f = _wfopen(path, L"rb");
#else
	FILE *f = fopen(test_data_path(name), "rb");
#endif
	if (!f) {
		return NULL;
	}
	char *text = NULL;
	size_t len = 0;
	if (fseek(f, 0, SEEK_END) == 0) {
		long end = ftell(f);
		if (end >= 0 && fseek(f, 0, SEEK_SET) == 0) {
			text = malloc((size_t)end + 1);
			len = text ? fread(text, 1, (size_t)end, f) : 0;
		}
	}
	fclose(f);
	if (text) {
		text[len] = '\0';
	}
	return text;
}

// Report fields are tab-separated lines: tabs and newlines in a message become spaces.
static void nour_report_field_(const char *s)
{
	for (; *s; ++s) {
		fputc((*s == '\t' || *s == '\n' || *s == '\r') ? ' ' : *s, nour_report_);
	}
}

void nour_test_fail(const char *file, int line, bool fatal, const char *fmt, ...)
{
	char	msg[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);

	nour_failed_ = true;
	if (nour_report_) {
		fprintf(nour_report_, "failure\t%s\t%s:%d\t", nour_current_, file, line);
		nour_report_field_(msg);
		fputc('\n', nour_report_);
		fflush(nour_report_);
	} else {
		printf("    %s:%d: %s\n", file, line, msg);
	}
	if (fatal) {
		longjmp(nour_jump_, 1);
	}
}

static double nour_now_ms_(void)
{
#ifdef _WIN32
	LARGE_INTEGER freq, tick;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&tick);
	return (double)tick.QuadPart * 1000.0 / (double)freq.QuadPart;
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
#endif
}

static void nour_run_hooks_(const char *suite, bool teardown)
{
	for (NourTestHook *h = nour_hooks_; h; h = h->next) {
		if (h->teardown == teardown && strcmp(h->suite, suite) == 0) {
			h->fn();
		}
	}
}

// setjmp in its own frame: a fatal check returns here and the caller goes on.
static void nour_guarded_(NourTestFn fn)
{
	if (setjmp(nour_jump_) == 0) {
		fn();
	}
}

static void nour_guarded_hooks_(const char *suite, bool teardown)
{
	if (setjmp(nour_jump_) == 0) {
		nour_run_hooks_(suite, teardown);
	}
}

#ifdef _WIN32
// Match one glob against an ASCII suite.case identifier. Only the most recent
// star needs backtracking because it can absorb all earlier unmatched input.
static bool nour_match_(const char *pat, const char *id)
{
	const char *star = NULL, *retry = NULL;
	while (*id) {
		if (*pat == '*') {
			star = ++pat;
			retry = id;
			continue;
		}
		bool match = *pat == '?' || *pat == *id;
		if (*pat == '[' && strchr(pat + 1, ']')) {
			const char *p = pat + 1;
			bool negate = *p == '!' || *p == '^';
			p += negate;
			bool found = false;
			while (*p != ']') {
				char first = *p++, last = first;
				if (*p == '-' && p[1] != ']') {
					last = p[1];
					p += 2;
				}
				found |= first <= *id && *id <= last;
			}
			match = found != negate;
			pat = p;
		}
		if (match) {
			pat++;
			id++;
		} else if (star) {
			pat = star;
			id = ++retry;
		} else {
			return false;
		}
	}
	while (*pat == '*')
		pat++;
	return !*pat;
}
#else
static bool nour_match_(const char *pat, const char *id)
{
	return fnmatch(pat, id, 0) == 0;
}
#endif

// A case matches when any of the colon-separated globs matches.
static bool nour_filter_match_(const char *filter, const char *id)
{
	char pat[256];
	for (const char *p = filter; *p;) {
		const char *end = strchr(p, ':');
		size_t len = end ? (size_t)(end - p) : strlen(p);
		if (len < sizeof(pat)) {
			memcpy(pat, p, len);
			pat[len] = '\0';
			if (nour_match_(pat, id)) {
				return true;
			}
		}
		p += len + (end ? 1 : 0);
	}
	return false;
}

int main(int argc, char **argv)
{
	// Preserve output from a case even if it crashes before returning.
#ifdef _WIN32
	setvbuf(stdout, NULL, _IONBF, 0);
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#else
	setvbuf(stdout, NULL, _IOLBF, 0);
#endif

	const char *filter = NULL;
	bool list = false;
	int i = 1;
	for (; i < argc; ++i) {
		if (strcmp(argv[i], "--") == 0) {
			++i;
			break;
		} else if (strcmp(argv[i], "--list") == 0) {
			list = true;
		} else if (strcmp(argv[i], "--filter") == 0 && i + 1 < argc) {
			filter = argv[++i];
		} else {
			break;
		}
	}
	nour_argc_ = argc - i;
	nour_argv_ = argv + i;

	// Keep this binary's report private from any nested test runs.
#ifdef _WIN32
	const wchar_t *path = _wgetenv(L"NOUR_TEST_REPORT");
	if (path && path[0]) {
		nour_report_ = _wfopen(path, L"wbN");
		_wputenv_s(L"NOUR_TEST_REPORT", L"");
		if (!nour_report_) {
			fprintf(stderr, "cannot open test report\n");
			return 2;
		}
	}
#else
	const char *fd = getenv("NOUR_TEST_REPORT");
	if (fd && fd[0]) {
		int report_fd = atoi(fd);
		fcntl(report_fd, F_SETFD, FD_CLOEXEC);
		nour_report_ = fdopen(report_fd, "w");
		unsetenv("NOUR_TEST_REPORT");
	}
#endif

	int passed = 0, failed = 0, skipped = 0;
	for (NourTestCase *c = nour_cases_; c; c = c->next) {
		char id[256];
		snprintf(id, sizeof(id), "%s.%s", c->suite, c->name);
		if (filter && !nour_filter_match_(filter, id)) {
			continue;
		}
		if (list) {
			printf("%s\n", id);
			continue;
		}

		nour_current_ = id;
		if (c->skip) {
			skipped++;
			if (nour_report_) {
				fprintf(nour_report_, "skip\t%s\t", id);
				nour_report_field_(c->skip);
				fputc('\n', nour_report_);
			} else {
				printf("  - %s  skipped: %s\n", id, c->skip);
			}
			continue;
		}

		if (nour_report_) {
			fprintf(nour_report_, "start\t%s\n", id);
			fflush(nour_report_);
		}
		fflush(stdout);

		nour_failed_ = false;
		double start = nour_now_ms_();
		nour_guarded_hooks_(c->suite, false);
		if (!nour_failed_) {
			nour_guarded_(c->fn);
		}
		nour_guarded_hooks_(c->suite, true);
		double ms = nour_now_ms_() - start;
		fflush(stdout);
		fflush(stderr);

		nour_failed_ ? failed++ : passed++;
		if (nour_report_) {
			fprintf(nour_report_, "%s\t%s\t%.3f\n", nour_failed_ ? "fail" : "pass", id, ms);
			fflush(nour_report_);
		} else {
			printf("  %s %s  %.2f ms\n", nour_failed_ ? "FAIL" : "ok  ", id, ms);
		}
	}

	if (!nour_report_ && !list) {
		printf("%d passed, %d failed, %d skipped\n", passed, failed, skipped);
	}
	if (nour_report_) {
		fclose(nour_report_);
	}
	return failed ? 1 : 0;
}

#endif
