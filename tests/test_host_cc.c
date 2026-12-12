#include "test.h"
#include "arena.h"
#include "support.h"
#include "toolchain.h"

#include <stdlib.h>

/* The host compiler lookup, against a PATH of stand-in compilers that are never
 * run, only found. */

static void fake_compilers(const char *dir, const char *const *names)
{
	for (const char *const *it = names; *it; ++it) {
		char rel[64];
		snprintf(rel, sizeof(rel), "bin/%s", *it);
		write_test_script(dir, rel, "#!/bin/sh\nexit 0\n");
	}
}

static void set_or_unset(const char *name, const char *value)
{
	if (value) {
		setenv(name, value, 1);
	} else {
		unsetenv(name);
	}
}

// host_cc with PATH and NOUR_CC (NULL unsets) as given, both restored after.
static Result lookup(Arena *a, const char *path, const char *nour_cc, const char **out)
{
	const char *old_path = rnstr_dup(a, getenv("PATH"));
	const char *old_cc = getenv("NOUR_CC");
	old_cc = old_cc ? rnstr_dup(a, old_cc) : NULL;
	setenv("PATH", path, 1);
	set_or_unset("NOUR_CC", nour_cc);
	host_cc_reset();

	Result r = host_cc(a, out);
	if (r.ok) {
		*out = rnstr_dup(a, *out); // the reset below clears what it points at
	}

	setenv("PATH", old_path, 1);
	set_or_unset("NOUR_CC", old_cc);
	host_cc_reset();
	return r;
}

TEST(HostCc, cc_comes_first)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	fake_compilers(td.path, (const char *[]){"gcc", "clang", "cc", NULL});
	const char *cc = NULL;
	ASSERT_RESULT_OK(lookup(&a, rnstr_path(&a, td.path, "bin", NULL), NULL, &cc));
	ASSERT_STR_EQ(cc, "cc");
}

TEST(HostCc, clang_without_cc)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	fake_compilers(td.path, (const char *[]){"gcc", "clang", NULL});
	const char *cc = NULL;
	ASSERT_RESULT_OK(lookup(&a, rnstr_path(&a, td.path, "bin", NULL), NULL, &cc));
	ASSERT_STR_EQ(cc, "clang");
}

TEST(HostCc, gcc_alone)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	fake_compilers(td.path, (const char *[]){"gcc", NULL});
	const char *cc = NULL;
	ASSERT_RESULT_OK(lookup(&a, rnstr_path(&a, td.path, "bin", NULL), NULL, &cc));
	ASSERT_STR_EQ(cc, "gcc");
}

TEST(HostCc, none_found_says_what_was_tried)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	fake_compilers(td.path, (const char *[]){"tcc", NULL});
	const char *cc = NULL;
	ASSERT_RESULT_ERR_CONTAINS(
		lookup(&a, rnstr_path(&a, td.path, "bin", NULL), NULL, &cc), "no C compiler found"
	);
	ASSERT_RESULT_ERR_CONTAINS(
		lookup(&a, rnstr_path(&a, td.path, "bin", NULL), NULL, &cc),
		"tried: $NOUR_CC (unset), cc, clang, gcc"
	);
}

TEST(HostCc, nour_cc_wins_over_path)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	fake_compilers(td.path, (const char *[]){"cc", "my-clang", NULL});
	const char *cc = NULL;
	ASSERT_RESULT_OK(lookup(&a, rnstr_path(&a, td.path, "bin", NULL), "my-clang", &cc));
	ASSERT_STR_EQ(cc, "my-clang");
}

TEST(HostCc, nour_cc_may_be_a_path_with_arguments)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	fake_compilers(td.path, (const char *[]){"cc", "zig", NULL});
	const char *zig_cc = rnstr_sprintf(&a, "%s/bin/zig cc", td.path);
	const char *cc = NULL;
	ASSERT_RESULT_OK(lookup(&a, rnstr_path(&a, td.path, "bin", NULL), zig_cc, &cc));
	ASSERT_STR_EQ(cc, zig_cc);
}

TEST(HostCc, a_missing_nour_cc_fails_naming_it_without_falling_back)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	fake_compilers(td.path, (const char *[]){"cc", NULL});
	const char *cc = NULL;
	ASSERT_RESULT_ERR_CONTAINS(
		lookup(&a, rnstr_path(&a, td.path, "bin", NULL), "no-such-cc", &cc),
		"NOUR_CC names the compiler 'no-such-cc', which is not on PATH"
	);
}

TEST(HostCc, an_empty_nour_cc_counts_as_unset)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	fake_compilers(td.path, (const char *[]){"clang", NULL});
	const char *cc = NULL;
	ASSERT_RESULT_OK(lookup(&a, rnstr_path(&a, td.path, "bin", NULL), "", &cc));
	ASSERT_STR_EQ(cc, "clang");
}
