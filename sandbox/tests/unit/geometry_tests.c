#include <nour/test.h>
#include <math.h>

#include "geometry.h"

TEST(geometry, hypotenuse_of_3_4_is_5) { ASSERT_TRUE(fabs(geo_hypotenuse(3, 4) - 5.0) < 1e-9); }
TEST(geometry, hypotenuse_of_zero_sides) { ASSERT_TRUE(geo_hypotenuse(0, 0) == 0.0); }
TEST(geometry, unit_circle_area_is_pi) { ASSERT_TRUE(fabs(geo_circle_area(1) - M_PI) < 1e-9); }
TEST(geometry, circle_area_scales_with_the_square) {
	ASSERT_TRUE(fabs(geo_circle_area(2) - 4 * geo_circle_area(1)) < 1e-9);
}

// Fails on purpose: a wrong expectation, as when a spec and the code disagree.
TEST(geometry, circle_area_of_radius_10_is_300) {
	ASSERT_EQ((int)geo_circle_area(10), 300);
}
// Fails on purpose: a negative radius has no area, but the formula squares it away.
TEST(geometry, negative_radius_is_rejected) { ASSERT_TRUE(geo_circle_area(-1) < 0); }
