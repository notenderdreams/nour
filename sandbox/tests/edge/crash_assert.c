#include <nour/test.h>
#include <assert.h>

TEST(assert_abort, c_assert_fires) { assert(1 == 2 && "invariant broken"); }
TEST(assert_abort, after_it) { ASSERT_TRUE(1); }
