#include <nour/test.h>
#include <stdlib.h>

TEST(exits, fine_before) { ASSERT_TRUE(1); }
TEST(exits, calls_exit_in_the_test) { exit(3); }
TEST(exits, fine_after) { ASSERT_TRUE(1); }
