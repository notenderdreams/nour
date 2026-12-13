#include <nour/test.h>
#include <stdlib.h>

// Each way a process can end sits in its own file: the first crash hides the cases after it.
TEST(crash, runs_before_it) { ASSERT_TRUE(1); }
TEST(crash, null_dereference) {
	volatile int *p = NULL;
	*p = 1;
}
TEST(crash, never_reached) { ASSERT_TRUE(1); }
TEST(crash, also_never_reached) { ASSERT_TRUE(1); }
