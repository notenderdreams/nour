#include "test.h"
#include "arena.h"
#include "fs.h"
#include "utils.h"

#include <errno.h>
#include <string.h>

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
