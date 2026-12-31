#include "test.h"
#include "arena.h"
#include "fs.h"
#include "utils.h"

#include <errno.h>
#include <string.h>

#ifdef _WIN32
TEST(Utils, windows_argument_quoting)
{
	arena_scratch(a);
	EXPECT_STR_EQ(sh_quote(&a, ""), "\"\"");
	EXPECT_STR_EQ(sh_quote(&a, "one \\"), "\"one \\\\\"");
	EXPECT_STR_EQ(sh_quote(&a, "a\\\"b"), "\"a\\\\\\\"b\"");
}

TEST(Utils, windows_drive_roots)
{
	arena_scratch(a);
	EXPECT_STR_EQ(path_normalize(&a, "D:\\src/../a.c"), "D:/a.c");
	EXPECT_STR_EQ(path_normalize(&a, "D:/../../"), "D:/");
	EXPECT_STR_EQ(path_dirname(&a, "D:/a.c"), "D:/");
	EXPECT_STR_EQ(path_basename("D:/src\\a.c"), "a.c");
}
#else
TEST(Utils, sh_quote_plain)
{
	arena_scratch(a, 256);
	ASSERT_STR_EQ(sh_quote(&a, "hello"), "'hello'");
	ASSERT_STR_EQ(sh_quote(&a, "a/b c"), "'a/b c'");
	// '$' and friends must never be expanded by the shell
	ASSERT_STR_EQ(sh_quote(&a, "$(touch /tmp/pwned)"), "'$(touch /tmp/pwned)'");
}

TEST(Utils, sh_quote_embedded_quote)
{
	arena_scratch(a, 256);
	ASSERT_STR_EQ(sh_quote(&a, "it's"), "'it'\\''s'");
}

TEST(Utils, sh_quote_null_and_empty)
{
	arena_scratch(a, 256);
	ASSERT_STR_EQ(sh_quote(&a, NULL), "''");
	ASSERT_STR_EQ(sh_quote(&a, ""), "''");
}
#endif

TEST(Utils, project_build_dir_default)
{
	Project p = {0};
	ASSERT_STR_EQ(project_build_dir(&p), "build");
}

TEST(Utils, path_dirname_and_normalize)
{
	arena_scratch(a);
	EXPECT_STR_EQ(path_dirname(&a, "/a/b.nour"), "/a");
	EXPECT_STR_EQ(path_dirname(&a, "/b.nour"), "/");
	EXPECT_STR_EQ(path_dirname(&a, "b.nour"), ".");
	EXPECT_STR_EQ(path_normalize(&a, "/p/core/../other//./mod.nour"), "/p/other/mod.nour");
	EXPECT_STR_EQ(path_normalize(&a, "/../x"), "/x");
	EXPECT_STR_EQ(path_normalize(&a, "../a/./b"), "../a/b");
}

// fs_make_temp_dir under `tmpdir`, with TMPDIR restored after.
static Result make_temp_dir_in(Arena *a, const char *tmpdir, const char **out)
{
	const char *saved = getenv("TMPDIR");
	char *old = saved ? strdup(saved) : NULL;
	setenv("TMPDIR", tmpdir, 1);
	Result r = fs_make_temp_dir(a, "x", out);
	if (old) {
		setenv("TMPDIR", old, 1);
	} else {
		unsetenv("TMPDIR");
	}
	free(old);
	return r;
}

TEST(Fs, make_temp_dir_drops_the_trailing_slashes_of_tmpdir)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	const char *dir = NULL;
	ASSERT_RESULT_OK(make_temp_dir_in(&a, rnstr_sprintf(&a, "%s//", td.path), &dir));
	EXPECT_NULL(strstr(dir, "//"));
	EXPECT_TRUE(strncmp(dir, td.path, strlen(td.path)) == 0);
}

TEST(Fs, read_from_gives_only_the_bytes_past_the_offset)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	const char *path = rnstr_path(&a, td.path, "f", NULL);
	ASSERT_RESULT_OK(fs_write_file(path, "hello\nworld\n"));

	char *text = NULL;
	usize len = 0;
	ASSERT_RESULT_OK(fs_read_from(&a, path, 6, &text, &len));
	EXPECT_EQ(len, 6);
	EXPECT_STR_EQ(text, "world\n");

	ASSERT_RESULT_OK(fs_read_from(&a, path, 12, &text, &len));
	EXPECT_EQ(len, 0);
	EXPECT_STR_EQ(text, "");
}

TEST(Fs, read_from_past_the_end_is_empty)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	const char *path = rnstr_path(&a, td.path, "f", NULL);
	ASSERT_RESULT_OK(fs_write_file(path, "abc"));
	char *text = NULL;
	usize len = 7;
	ASSERT_RESULT_OK(fs_read_from(&a, path, 99, &text, &len));
	EXPECT_EQ(len, 0);
}

TEST(Fs, read_from_says_why_it_failed)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	char *text = NULL;
	usize len = 0;
	Result r = fs_read_from(&a, rnstr_path(&a, td.path, "missing", NULL), 0, &text, &len);
	ASSERT_FALSE(r.ok);
	result_free(&r);
}

TEST(Fs, make_temp_dir_says_why_it_failed)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	const char *dir = NULL;
	Result r = make_temp_dir_in(&a, rnstr_sprintf(&a, "%s/missing", td.path), &dir);
	ASSERT_FALSE(r.ok);
	EXPECT_STR_CONTAINS(r.error, strerror(ENOENT));
	result_free(&r);
}
