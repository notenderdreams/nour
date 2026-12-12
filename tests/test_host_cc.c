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

/* The install hint: parsed from an os-release file, which a test can write itself. */

static const char *hint_for(Arena *a, const char *dir, const char *os_release)
{
	if (os_release) {
		write_test_file(dir, "os-release", os_release);
	}
	return host_cc_hint_from(a, rnstr_path(a, dir, "os-release", NULL));
}

TEST(HostCcHint, ubuntu_installs_build_essential)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	ASSERT_STR_EQ(
		hint_for(&a, td.path, "NAME=\"Ubuntu\"\nID=ubuntu\nID_LIKE=debian\n"),
		"sudo apt install build-essential"
	);
}

TEST(HostCcHint, a_debian_derivative_is_found_through_id_like)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	ASSERT_STR_EQ(
		hint_for(&a, td.path, "ID=linuxmint\nID_LIKE=\"ubuntu debian\"\n"),
		"sudo apt install build-essential"
	);
}

TEST(HostCcHint, fedora_installs_gcc_with_dnf)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	ASSERT_STR_EQ(hint_for(&a, td.path, "ID=fedora\n"), "sudo dnf install gcc");
}

TEST(HostCcHint, arch_installs_base_devel)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	ASSERT_STR_EQ(hint_for(&a, td.path, "ID=arch\n"), "sudo pacman -S base-devel");
}

TEST(HostCcHint, alpine_installs_build_base)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	ASSERT_STR_EQ(hint_for(&a, td.path, "ID=alpine\n"), "apk add build-base");
}

TEST(HostCcHint, an_unknown_distribution_gets_the_generic_hint)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	ASSERT_STR_EQ(hint_for(&a, td.path, "ID=plan9\nID_LIKE=inferno\n"), "gcc or clang");
}

TEST(HostCcHint, a_missing_file_gets_the_generic_hint)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	ASSERT_STR_EQ(hint_for(&a, td.path, NULL), "gcc or clang");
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
