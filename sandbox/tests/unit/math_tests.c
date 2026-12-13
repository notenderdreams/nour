#include <nour/test.h>
#include <limits.h>

#include "math_ops.h"
#include "advanced_ops.h"

TEST(math, add_small_numbers) { ASSERT_EQ(add(2, 3), 5); }
TEST(math, add_negative) { ASSERT_EQ(add(-4, 1), -3); }
TEST(math, multiply_by_zero) { ASSERT_EQ(multiply(7, 0), 0); }
TEST(math, multiply_negatives) { ASSERT_EQ(multiply(-3, -4), 12); }
TEST(math, power_of_two) { ASSERT_EQ(power(2, 10), 1024); }
TEST(math, power_zero_exponent) { ASSERT_EQ(power(9, 0), 1); }

// Fails on purpose: signed overflow wraps instead of saturating.
TEST(math, add_saturates_at_int_max) { ASSERT_EQ(add(INT_MAX, 1), INT_MAX); }
// Fails on purpose: power() has no negative-exponent case and returns 1.
TEST(math, power_with_a_negative_exponent) { ASSERT_EQ(power(2, -1), 0); }
// Fails on purpose: 2^31 does not fit an int.
TEST(math, power_overflow_is_positive) { ASSERT_GT(power(2, 31), 0); }
// Two failures in one case: EXPECT_* goes on after the first.
TEST(math, several_wrong_in_one_case) {
	EXPECT_EQ(add(1, 1), 3);
	EXPECT_EQ(multiply(2, 2), 5);
	EXPECT_EQ(power(3, 2), 6);
}
TEST_SKIP(math, big_numbers, "needs a 64-bit add")
