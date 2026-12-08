#include "test.h"
#include "parser.h"
#include "types.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef FIXTURES_DIR
#define FIXTURES_DIR "tests/fixtures"
#endif

static char *read_file_to_string(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	defer(fclose, f);

	fseek(f, 0, SEEK_END);
	i64 size = ftell(f);
	fseek(f, 0, SEEK_SET);

	if (size < 0) {
		return NULL;
	}

	char *buf = malloc(size + 1);
	if (!buf) {
		return NULL;
	}

	usize read_bytes = fread(buf, 1, size, f);
	buf[read_bytes] = '\0';
	return buf;
}

static i32 compare_strings(const void *a, const void *b)
{
	const char *const *sa = a;
	const char *const *sb = b;
	return strcmp(*sa, *sb);
}

static void first_diff(const char *a, const char *b, char *out, usize cap)
{
	i32 line = 1;
	while (*a && *a == *b) {
		if (*a == '\n')
			++line;
		++a;
		++b;
	}
	snprintf(out, cap, "differs from expected.c at line %d (bless: make test-bless)", line);
}

// Each fixture dir holds input.nour and the expected.c it preprocesses to.
// NOUR_TEST_BLESS=1 rewrites expected.c instead of comparing.
TEST(Snapshots, fixtures)
{
	const char *fixtures_dir = getenv("NOUR_TEST_DATA");
	if (!fixtures_dir || !fixtures_dir[0]) {
		fixtures_dir = FIXTURES_DIR;
	}
	DIR *dir = opendir(fixtures_dir);
	if (!dir) {
		TEST_FAIL("fixtures directory '%s' not found", fixtures_dir);
	}
	defer(closedir, dir);

	char *names[256];
	i32 name_count = 0;
	struct dirent *entry;
	while ((entry = readdir(dir)) != NULL && name_count < 256) {
		if (entry->d_name[0] == '.')
			continue;

		char subpath[512];
		snprintf(subpath, sizeof(subpath), "%s/%s", fixtures_dir, entry->d_name);
		struct stat st;
		if (stat(subpath, &st) == 0 && S_ISDIR(st.st_mode)) {
			names[name_count++] = strdup(entry->d_name);
		}
	}
	qsort(names, name_count, sizeof(char *), compare_strings);
	ASSERT_GT(name_count, 0);

	const char *bless_env = getenv("NOUR_TEST_BLESS");
	bool bless_mode =
		(bless_env && (strcmp(bless_env, "1") == 0 || strcmp(bless_env, "true") == 0));

	const char *tmp = getenv("TMPDIR");
	if (!tmp || !*tmp)
		tmp = "/tmp";

	for (i32 i = 0; i < name_count; ++i) {
		const char *fixture_name = names[i];
		char expected_path[512], actual_path[512];
		snprintf(
			expected_path, sizeof(expected_path), "%s/%s/expected.c", fixtures_dir, fixture_name
		);
		snprintf(
			actual_path, sizeof(actual_path), "%s/nour_snap_%s_%d_actual.c", tmp, fixture_name,
			getpid()
		);

		char err_buf[256] = {0};
		// Relative to the fixtures dir: `#line` markers in expected.c then hold
		// the same path on every machine.
		char rel_input[512], cwd[1024];
		snprintf(rel_input, sizeof(rel_input), "%s/input.nour", fixture_name);
		ASSERT_TRUE(getcwd(cwd, sizeof(cwd)) != NULL);
		ASSERT_EQ(chdir(fixtures_dir), 0);
		Result res = preprocess(rel_input, actual_path);
		ASSERT_EQ(chdir(cwd), 0);
		if (!res.ok) {
			snprintf(
				err_buf, sizeof(err_buf), "preprocess failed: %s",
				res.error ? res.error : "(unknown)"
			);
			result_free(&res);
		} else {
			char *actual_content = read_file_to_string(actual_path);
			defer(free, actual_content);
			char *expected_content = read_file_to_string(expected_path);
			defer(free, expected_content);

			if (!actual_content) {
				snprintf(err_buf, sizeof(err_buf), "cannot read generated output file");
			} else if (bless_mode) {
				if (!expected_content || strcmp(actual_content, expected_content) != 0) {
					FILE *exp = fopen(expected_path, "wb");
					if (exp) {
						defer(fclose, exp);
						fputs(actual_content, exp);
					}
				}
			} else if (!expected_content) {
				snprintf(err_buf, sizeof(err_buf), "missing expected.c (bless: make test-bless)");
			} else if (strcmp(actual_content, expected_content) != 0) {
				first_diff(actual_content, expected_content, err_buf, sizeof(err_buf));
			}
			remove(actual_path);
		}

		// Every fixture is checked: one failing does not hide the others.
		if (err_buf[0]) {
			nour_test_fail(expected_path, 1, false, "%s: %s", fixture_name, err_buf);
		}
		free(names[i]);
	}
}
