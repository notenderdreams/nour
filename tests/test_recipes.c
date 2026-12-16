#include "test.h"
#include "recipes.h"

#include <string.h>

static RecipeStatus read_progress(const char *output)
{
	RecipeStatus s = {.percent = -1};
	recipes_read_progress(output, &s);
	return s;
}

TEST(Recipes, reads_percent_and_file_from_makefile_output)
{
	RecipeStatus s = read_progress(
		"[ 25%] Building C object CMakeFiles/z.dir/adler32.c.o\n"
		"[ 54%] Building C object CMakeFiles/z.dir/src/inflate.c.o\n"
	);
	ASSERT_EQ(s.percent, 54);
	ASSERT_STR_EQ(s.file, "inflate.c");
}

TEST(Recipes, reads_a_count_from_ninja_output)
{
	RecipeStatus s = read_progress("[3/12] Building C object CMakeFiles/z.dir/crc32.c.o\n");
	ASSERT_EQ(s.percent, 25);
	ASSERT_STR_EQ(s.file, "crc32.c");
}

TEST(Recipes, a_line_that_builds_no_object_has_no_file)
{
	RecipeStatus s = read_progress("[100%] Linking C static library libz.a\n");
	ASSERT_EQ(s.percent, 100);
	ASSERT_STR_EQ(s.file, "");
}

TEST(Recipes, output_without_a_count_changes_nothing)
{
	RecipeStatus s = read_progress("-- Configuring done\n");
	ASSERT_EQ(s.percent, -1);
	ASSERT_STR_EQ(s.file, "");
	s = read_progress(NULL);
	ASSERT_EQ(s.percent, -1);
}
