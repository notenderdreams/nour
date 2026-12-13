#include "test.h"
#include "testview.h"
#include "theme.h"

#include <string.h>

static const char *line_of(const TestLine *l, usize width)
{
	static char buf[512];
	testview_line(buf, sizeof(buf), l, width);
	return buf;
}

TEST(TestView, no_parentheses_while_nothing_is_wrong)
{
	theme_init(); // stdout is not a terminal here, so the plain theme
	TestLine l = {.total = 537, .done = 374, .elapsed_ms = 7500};
	ASSERT_STR_EQ(line_of(&l, 80), "  Running 374/537  7.5s");
}

TEST(TestView, crashed_failed_and_skipped_come_in_that_order)
{
	theme_init();
	TestLine l = {
		.total = 10, .done = 4, .crashed = 1, .failed = 2, .skipped = 1, .elapsed_ms = 100
	};
	ASSERT_STR_EQ(line_of(&l, 80), "  Running 4/10 (1 crashed, 2 failed, 1 skipped)  0.1s");
	l.crashed = 0;
	ASSERT_STR_EQ(line_of(&l, 80), "  Running 4/10 (2 failed, 1 skipped)  0.1s");
	l.failed = 0;
	ASSERT_STR_EQ(line_of(&l, 80), "  Running 4/10 (1 skipped)  0.1s");
}

TEST(TestView, the_slow_case_is_named_after_three_seconds)
{
	theme_init();
	TestLine l = {
		.total = 5, .done = 1, .elapsed_ms = 7500, .slow_id = "Cache.case_314", .slow_ms = 2900
	};
	ASSERT_STR_EQ(line_of(&l, 80), "  Running 1/5  7.5s");
	l.slow_ms = 5800;
	ASSERT_STR_EQ(line_of(&l, 80), "  Running 1/5  7.5s  · slow: Cache.case_314 5.8s");
}

TEST(TestView, the_running_cases_are_named_after_the_clock)
{
	theme_init();
	TestLine l = {.total = 5, .done = 1, .elapsed_ms = 7500, .active = "parser.empty, slow.one"};
	ASSERT_STR_EQ(line_of(&l, 80), "  Running 1/5  7.5s  parser.empty, slow.one");
	ASSERT_STR_EQ(line_of(&l, 30), "  Running 1/5  7.5s  parser.em");
}

TEST(TestView, a_line_is_cut_to_the_width_without_splitting_a_character)
{
	theme_init();
	TestLine l = {
		.total = 5, .done = 1, .elapsed_ms = 7500, .slow_id = "Cache.case_314", .slow_ms = 5800
	};
	ASSERT_STR_EQ(line_of(&l, 20), "  Running 1/5  7.5s ");
	// The middle dot is two bytes and one column.
	ASSERT_STR_EQ(line_of(&l, 24), "  Running 1/5  7.5s  · s");
}

TEST(TestView, a_full_buffer_never_leaves_a_color_on)
{
	theme_init();
	Theme saved = th;
	th.bold = "\033[1m";
	th.reset = "\033[0m";
	TestLine l = {.total = 5, .done = 1, .elapsed_ms = 7500};
	char buf[17]; // room for the style and the text, not the reset after them
	testview_line(buf, sizeof(buf), &l, 80);
	EXPECT_NULL(strstr(buf, "\033[1m"));
	th = saved;
}

TEST(TestView, escapes_cost_no_columns)
{
	theme_init();
	Theme saved = th;
	th.bold = "\033[1m";
	th.reset = "\033[0m";
	TestLine l = {.total = 5, .done = 1, .elapsed_ms = 7500};
	ASSERT_STR_EQ(line_of(&l, 80), "  \033[1mRunning\033[0m 1/5  7.5s");
	ASSERT_STR_EQ(line_of(&l, 9), "  \033[1mRunning\033[0m");
	th = saved;
}
