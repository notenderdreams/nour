#include "test.h"
#include "testfmt.h"
#include "theme.h"

#include <string.h>

/* How a failure's message is laid out: `expected X, got Y` becomes two aligned lines. */

static const char *fmt(const char *indent, const char *message)
{
	static char buf[512];
	testfmt_message(buf, sizeof(buf), indent, message);
	return buf;
}

TEST(TestFmt, expected_and_got_are_aligned_on_two_lines)
{
	theme_init(); // stdout is not a terminal here, so the plain theme
	ASSERT_STR_EQ(
		fmt("  ", "expected 1 == 2, got 1 and 2"), "  expected  1 == 2\n  got       1 and 2\n"
	);
}

TEST(TestFmt, another_message_keeps_to_its_own_lines)
{
	theme_init();
	ASSERT_STR_EQ(fmt("  ", "boom"), "  boom\n");
	ASSERT_STR_EQ(fmt("  ", "expected a thing"), "  expected a thing\n");
	ASSERT_STR_EQ(fmt("  ", "first\nsecond"), "  first\n  second\n");
}

TEST(TestFmt, the_first_got_splits_so_a_value_may_hold_one)
{
	theme_init();
	ASSERT_STR_EQ(
		fmt("", "expected a == b, got \"x, got y\" and \"z\""),
		"expected  a == b\ngot       \"x, got y\" and \"z\"\n"
	);
}

TEST(TestFmt, lines_after_the_first_follow_the_pair)
{
	theme_init();
	ASSERT_STR_EQ(
		fmt("  ", "expected 1 == 2, got 1 and 2\nnote: retry"),
		"  expected  1 == 2\n  got       1 and 2\n  note: retry\n"
	);
}

TEST(TestFmt, a_full_buffer_ends_on_a_whole_line)
{
	theme_init();
	char buf[16];
	usize n = testfmt_message(buf, sizeof(buf), "", "one\ntwo\nthree\nfour");
	ASSERT_EQ(n, strlen(buf));
	ASSERT_STR_EQ(buf, "one\ntwo\nthree\n");
}
