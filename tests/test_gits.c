#include "test.h"
#include "arena.h"
#include "gits.h"

#include <string.h>

TEST(GitLock, parse_and_format_round_trip_sorted_by_name)
{
	arena_scratch(a, 4096);
	GitLock lock = {0};
	ASSERT_RESULT_OK(gits_lock_parse(
		&a,
		"# comment\n\n"
		"zlib https://x/zlib.git v1 aaaa\n"
		"fmt https://x/fmt.git 11.0.2 bbbb\n",
		&lock
	));
	ASSERT_EQ(lock.count, 2);
	ASSERT_STR_EQ(lock.items[1].commit, "bbbb");

	const char *text = gits_lock_format(&a, &lock);
	ASSERT_STR_CONTAINS(
		text, "fmt https://x/fmt.git 11.0.2 bbbb\nzlib https://x/zlib.git v1 aaaa\n"
	);

	GitLock again = {0};
	ASSERT_RESULT_OK(gits_lock_parse(&a, text, &again));
	ASSERT_STR_EQ(gits_lock_format(&a, &again), text);
}

TEST(GitLock, a_line_without_four_words_is_an_error_naming_its_line)
{
	arena_scratch(a, 4096);
	GitLock lock = {0};
	ASSERT_RESULT_ERR_CONTAINS(
		gits_lock_parse(&a, "fmt https://x/fmt.git 11.0.2 bbbb\nbroken line\n", &lock), "line 2"
	);
}

TEST(GitLock, a_commit_that_is_not_hex_is_an_error)
{
	arena_scratch(a, 4096);
	GitLock lock = {0};
	ASSERT_RESULT_ERR_CONTAINS(
		gits_lock_parse(&a, "fmt https://x/fmt.git v1 --upload-pack=x\n", &lock), "line 1"
	);
}
