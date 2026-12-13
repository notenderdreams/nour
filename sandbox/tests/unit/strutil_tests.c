#include <nour/test.h>

#include "strutil.h"

TEST(strutil, empty_string) {
	char out[8] = "xxxxxxx";
	str_upper(out, sizeof(out), "");
	ASSERT_STR_EQ(out, "");
}
TEST(strutil, digits_are_unchanged) {
	char out[16];
	str_upper(out, sizeof(out), "12345");
	ASSERT_STR_EQ(out, "12345");
}
TEST(strutil, output_is_cut_to_the_capacity) {
	char out[4];
	str_upper(out, sizeof(out), "1234567");
	ASSERT_STR_EQ(out, "123");
}

// Fails on purpose, and for real: str_upper lowercases.
TEST(strutil, upper_cases_letters) {
	char out[16];
	str_upper(out, sizeof(out), "hello");
	ASSERT_STR_EQ(out, "HELLO");
}
TEST(strutil, upper_cases_a_sentence) {
	char out[32];
	str_upper(out, sizeof(out), "Nour builds C, fast");
	ASSERT_STR_EQ(out, "NOUR BUILDS C, FAST");
}
TEST(strutil, mixed_with_digits) {
	char out[16];
	str_upper(out, sizeof(out), "abc123");
	ASSERT_STR_CONTAINS(out, "ABC");
}
