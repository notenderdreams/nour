#include <nour/test.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

TEST(slow, half_a_second) { usleep(500000); ASSERT_TRUE(1); }
TEST(slow, two_seconds) { sleep(2); ASSERT_TRUE(1); }
TEST(slow, four_seconds_is_named_on_the_status_line) { sleep(4); ASSERT_TRUE(1); }

TEST(output, chatty_pass) {
	for (int i = 0; i < 20; i++) {
		printf("progress %d\n", i);
	}
	ASSERT_TRUE(1);
}
TEST(output, chatty_fail) {
	fprintf(stderr, "warning: about to fail\n");
	printf("state dump\n");
	ASSERT_EQ(1, 2);
}

TEST(messages, multi_line) { TEST_FAIL("first line\nsecond line\n    indented third"); }
TEST(messages, with_format) { TEST_FAIL("cannot open %s: %s", "/etc/nope", "No such file"); }
TEST(messages, strings_that_differ) {
	ASSERT_STR_EQ("the quick brown fox", "the quick brown dog");
}
TEST(messages, pointer_is_null) { ASSERT_NOT_NULL(NULL); }
TEST(messages, memory_differs) { ASSERT_MEM_EQ("abcd", "abce", 4); }

TEST_SKIP(skips, not_ready, "waiting on the new parser")
TEST_SKIP(skips, windows_only, "needs a Windows host")

// Every case passes, then the program fails on exit: a leak checker, a flushed log.
static void die(void) { _exit(5); }
TEST(exit, passes_then_the_program_fails) { atexit(die); }
