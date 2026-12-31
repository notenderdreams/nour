#include "test.h"
#include "support.h"
#include "builder.h"
#include "cache.h"
#include "depfile.h"
#include "nour.h"
#include "types.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(Cache, unchanged_rebuild_compiles_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "src/main.c", "int calc(void); int main(void) { return calc(); }\n");
	write_test_file(td.path, "src/calc.c", "int calc(void) { return 0; }\n");

	Executable exe = {
		.kind = T_EXECUTABLE, .name = "app", .sources = (const char *[]){"src/*.c", NULL}
	};
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(2);
	BUILD_EXPECT(0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}

TEST(Cache, source_edit_recompiles_only_it_and_touch_or_revert_nothing)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	const char *original = "int calc(void) { return 0; }\n";
	write_test_file(td.path, "src/main.c", "int calc(void); int main(void) { return calc(); }\n");
	write_test_file(td.path, "src/calc.c", original);
	Executable exe = EXE("app", "src/*.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(2);
	write_test_file(td.path, "src/calc.c", "int calc(void) { return 7; }\n");
	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 7);

	ASSERT_TRUE(run_sh("touch \"%s/src/main.c\"", td.path));
	BUILD_EXPECT(0);
	write_test_file(td.path, "src/calc.c", original);
	BUILD_EXPECT(0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 0);
}

TEST(Cache, header_changes_recompile_exactly_the_includers)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "src/deep.h", "#define VAL 1\n");
	write_test_file(td.path, "src/mid.h", "#include \"deep.h\"\n");
	write_test_file(
		td.path, "src/direct.c", "#include \"deep.h\"\nint direct(void) { return VAL; }\n"
	);
	write_test_file(
		td.path, "src/trans.c", "#include \"mid.h\"\nint trans(void) { return VAL; }\n"
	);
	write_test_file(
		td.path, "src/main.c",
		"int direct(void); int trans(void); int main(void) { return direct() + trans(); }\n"
	);
	Executable exe = EXE("app", "src/*.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(3);
	write_test_file(td.path, "src/deep.h", "#define VAL 2\n");
	BUILD_EXPECT(2);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 4);

	// A header newly reached through another header, tracked from this build on.
	write_test_file(td.path, "src/extra.h", "#define EXTRA 3\n");
	write_test_file(td.path, "src/mid.h", "#include \"extra.h\"\n#include \"deep.h\"\n");
	BUILD_EXPECT(1);
	BUILD_EXPECT(0);
	write_test_file(td.path, "src/extra.h", "#define EXTRA 4\n");
	BUILD_EXPECT(1);

	// A deleted header is a real compiler error, not a silent hit.
	ASSERT_TRUE(run_sh("rm \"%s/src/extra.h\"", td.path));
	Result	r;
	CcCalls c = build_calls(&proj, td.path, &w, &r);
	ASSERT_RESULT_ERR_CONTAINS(r, "Build failed for target 'app'");
	ASSERT_EQ(c.compiles, 1);
}

TEST(Cache, failed_compile_leaves_no_entry)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "main.c", "int main(void) { broken }\n");
	Executable exe = EXE("app", "main.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	Result r;
	build_calls(&proj, td.path, &w, &r);
	ASSERT_FALSE(r.ok);
	result_free(&r);
	ASSERT_TRUE(run_sh("test -z \"$(find \"%s/.nour/cache\" -type f)\"", td.path));
	CcCalls c = build_calls(&proj, td.path, &w, &r);
	ASSERT_EQ(c.compiles, 1);
	result_free(&r);

	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");
	BUILD_EXPECT(1);
	ASSERT_TRUE(run_sh("test -z \"$(find \"%s/.nour/cache\" -name '*.tmp.*')\"", td.path));
}

TEST(Cache, configuration_changes_miss_and_earlier_ones_hit_again)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(
		td.path, "ver.c",
		"#include <nour/config.h>\nint ver(void) { return NOUR_PKG_VERSION_MAJOR; }\n"
	);
	write_test_file(td.path, "main.c", "int ver(void); int main(void) { return ver(); }\n");
	write_test_file(td.path, "inc/unused.h", "\n");

	Executable exe = EXE("app", "*.c");
	Project proj = {.name = "P", .version = "1.0.0", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(2);

	// Only the source that includes the generated header sees the version.
	proj.version = "2.0.0";
	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 2);

	exe.defines = (const char *[]){"EXTRA", NULL};
	BUILD_EXPECT(2);
	exe.defines = NULL;
	BUILD_EXPECT(0);

	exe.includes = (const char *[]){"inc", NULL};
	BUILD_EXPECT(2);
	exe.cflags = (const char *[]){"-Wall", NULL};
	BUILD_EXPECT(2);

	exe.ldflags = (const char *[]){"-lm", NULL};
	BUILD_EXPECT(0);

	Result r = build_target(&proj, td.path, NULL, "release");
	ASSERT_RESULT_OK(r);
	remove(w.log);
	BUILD_EXPECT(0); // debug objects survived the release build
	remove(w.log);
	ASSERT_RESULT_OK(build_target(&proj, td.path, NULL, "release"));
	ASSERT_EQ(cc_calls(&w).compiles, 0);

	write_test_file(td.path, "ccver", "fakecc 2.0\n");
	BUILD_EXPECT(2);

	// Same version output, different command.
	char other[700];
	snprintf(other, sizeof(other), "%s -pipe", w.cc);
	proj.cc = other;
	BUILD_EXPECT(2);
}

TEST(Cache, identical_sources_stay_independent_across_header_edits)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	const char *impl = "#include \"val.h\"\nint NAME(void) { return VAL; }\n";
	write_test_file(td.path, "a/impl.c", impl);
	write_test_file(td.path, "a/val.h", "#define NAME first\n#define VAL 1\n");
	write_test_file(td.path, "b/impl.c", impl);
	write_test_file(td.path, "b/val.h", "#define NAME second\n#define VAL 2\n");
	write_test_file(
		td.path, "main.c",
		"int first(void); int second(void); int main(void) { return first() * 10 + second(); }\n"
	);
	Executable exe = EXE("app", "a/impl.c", "b/impl.c", "main.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(3);
	write_test_file(td.path, "b/val.h", "#define NAME second\n#define VAL 5\n");
	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 15);
}

TEST(Cache, depfile_paths_with_spaces_are_tracked)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	char root[600];
	snprintf(root, sizeof(root), "%s/my project", td.path);

	// Enough long names that the compiler wraps the rule over several lines.
	write_test_file(root, "inc dir/a_rather_long_header_name_number_one.h", "#define ONE 1\n");
	write_test_file(root, "inc dir/a_rather_long_header_name_number_two.h", "#define TWO 2\n");
	write_test_file(
		root, "main.c",
		"#include \"a_rather_long_header_name_number_one.h\"\n"
		"#include \"a_rather_long_header_name_number_two.h\"\n"
		"int main(void) { return ONE + TWO; }\n"
	);
	Executable exe = EXE("app", "main.c");
	exe.includes = (const char *[]){"inc dir", NULL};
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	Result r;
	ASSERT_EQ(build_calls(&proj, root, &w, &r).compiles, 1);
	ASSERT_RESULT_OK(r);
	ASSERT_EQ(build_calls(&proj, root, &w, &r).compiles, 0);
	ASSERT_RESULT_OK(r);
	write_test_file(root, "inc dir/a_rather_long_header_name_number_two.h", "#define TWO 7\n");
	ASSERT_EQ(build_calls(&proj, root, &w, &r).compiles, 1);
	ASSERT_RESULT_OK(r);
	ASSERT_EQ(run_built(root, "build/debug/app"), 8);
}

// GNU-shaped rule: tab continuations, CRLF, `$$`, and an escaped space.
TEST(Cache, gnu_style_depfile_is_understood)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	// Made directly: the helper's shell `mkdir` would expand the `$`.
	char dollar[600];
	snprintf(dollar, sizeof(dollar), "%s/d$r", td.path);
	ASSERT_EQ(mkdir(dollar, 0755), 0);
	write_test_file(td.path, "d$r/one two.h", "#define ONE 1\n");
	write_test_file(td.path, "plain.h", "#define TWO 2\n");
	write_test_file(td.path, "main.c", "int main(void) { return 0; }\n");

	// After compiling, replace the depfile with a hand-written one.
	char script[2400];
	snprintf(
		script, sizeof(script),
		"#!/bin/sh\n"
		"if [ \"$1\" = --version ]; then echo gnu; exit 0; fi\n"
		"echo \"$*\" >> '%s'\n"
		"cc \"$@\" || exit 1\n"
		"prev=\n"
		"for arg; do\n"
		"  [ \"$prev\" = -MF ] && printf '%%s' 'x.o: %s/main.c \\\n\t%s/d$$r/one\\ two.h \\\r\n %s/plain.h\n' > \"$arg\"\n"
		"  prev=$arg\n"
		"done\n",
		w.log, td.path, td.path, td.path
	);
	write_test_file(td.path, "logcc.sh", script);

	Executable exe = EXE("app", "main.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(1);
	BUILD_EXPECT(0);
	write_test_file(td.path, "d$r/one two.h", "#define ONE 9\n");
	BUILD_EXPECT(1);
	write_test_file(td.path, "plain.h", "#define TWO 9\n");
	BUILD_EXPECT(1);
}

TEST(Cache, static_archive_is_reused_until_a_member_changes)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	const char *original = "int one(void) { return 1; }\n";
	write_test_file(td.path, "lib/one.c", original);
	write_test_file(td.path, "lib/two.c", "int two(void) { return 2; }\n");
	write_test_file(
		td.path, "main.c",
		"int one(void); int two(void); int main(void) { return one() + two(); }\n"
	);
	Library lib = {
		.kind	 = T_LIBRARY,
		.name	 = "nums",
		.type	 = STATIC,
		.sources = (const char *[]){"lib/*.c", NULL},
	};
	Executable exe = EXE("app", "main.c");
	exe.deps = (void *[]){&lib, NULL};
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}};

	const char *out = "build/debug/libnums.a";
	BUILD_EXPECT(3);
	Linked first = linked(td.path, out);
	ASSERT_TRUE(first.inode != 0);

	BUILD_EXPECT(0);
	Linked again = linked(td.path, out);
	ASSERT_STR_EQ(again.target, first.target);
	ASSERT_EQ(again.inode, first.inode);

	write_test_file(td.path, "lib/one.c", "int one(void) { return 10; }\n");
	BUILD_EXPECT(1);
	Linked edited = linked(td.path, out);
	ASSERT_TRUE(strcmp(edited.target, first.target) != 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 12);

	write_test_file(td.path, "lib/one.c", original);
	BUILD_EXPECT(0);
	Linked reverted = linked(td.path, out);
	ASSERT_STR_EQ(reverted.target, first.target);
	ASSERT_EQ(reverted.inode, first.inode);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);

	write_test_file(td.path, "lib/three.c", "int three(void) { return 3; }\n");
	BUILD_EXPECT(1);
	ASSERT_TRUE(run_sh("ar t \"%s/build/debug/libnums.a\" | grep -q three", td.path));

	// Retargeted link, then a dangling one: both end up correct again.
	Linked current = linked(td.path, out);
	ASSERT_TRUE(run_sh("ln -sf /nonexistent \"%s/build/debug/libnums.a\"", td.path));
	BUILD_EXPECT(0);
	Linked repointed = linked(td.path, out);
	ASSERT_STR_EQ(repointed.target, current.target);

	ASSERT_TRUE(run_sh("rm \"$(readlink \"%s/build/debug/libnums.a\")\"", td.path));
	BUILD_EXPECT(0);
	Linked rebuilt = linked(td.path, out);
	ASSERT_TRUE(rebuilt.inode != 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);
}

TEST(Cache, links_are_reused_and_library_changes_propagate)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	const char *original = "int base(void) { return 40; }\n";
	write_test_file(td.path, "base/base.c", original);
	write_test_file(
		td.path, "plug/plug.c", "int base(void); int plug(void) { return base() + 2; }\n"
	);
	write_test_file(td.path, "app/main.c", "int plug(void); int main(void) { return plug(); }\n");
	write_test_file(td.path, "other/main.c", "int main(void) { return 0; }\n");

	Library base = {
		.kind	 = T_LIBRARY,
		.name	 = "base",
		.type	 = STATIC,
		.sources = (const char *[]){"base/*.c", NULL},
	};
	Library plug = {
		.kind	 = T_LIBRARY,
		.name	 = "plug",
		.type	 = SHARED,
		.sources = (const char *[]){"plug/*.c", NULL},
		.deps	 = (void *[]){&base, NULL},
	};
	Executable app = EXE("app", "app/*.c");
	app.deps = (void *[]){&plug, NULL};
	Executable other = EXE("other", "other/*.c");
	Project proj = {
			.name = "P", .cc = w.cc, .targets = (void *[]){&base, &plug, &app, &other, NULL}
	};

	BUILD_EXPECT_CALLS(4, 3);
	ASSERT_TRUE(is_link(td.path, "build/debug/app"));
	ASSERT_TRUE(is_link(td.path, "build/debug/libplug.so"));
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 42);

	BUILD_EXPECT_CALLS(0, 0);

	// base changes: its shared dependent and that one's dependent relink.
	write_test_file(td.path, "base/base.c", "int base(void) { return 50; }\n");
	BUILD_EXPECT_CALLS(1, 2);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 52);

	write_test_file(td.path, "base/base.c", original);
	BUILD_EXPECT_CALLS(0, 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 42);

	other.ldflags = (const char *[]){"-lm", NULL};
	BUILD_EXPECT_CALLS(0, 1);
	other.ldflags = (const char *[]){"-lm", "-lc", NULL};
	BUILD_EXPECT_CALLS(0, 1);
	other.ldflags = (const char *[]){"-lc", "-lm", NULL}; // order counts
	BUILD_EXPECT_CALLS(0, 1);
}

TEST(Cache, static_chain_and_prebuilt_ldflag_inputs_relink)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "low/low.c", "int low(void) { return 1; }\n");
	write_test_file(td.path, "mid/mid.c", "int low(void); int mid(void) { return low() + 1; }\n");
	write_test_file(td.path, "vendor.c", "int vendor(void) { return 10; }\n");
	write_test_file(
		td.path, "main.c",
		"int mid(void); int vendor(void); int main(void) { return mid() + vendor(); }\n"
	);
	ASSERT_TRUE(run_sh("cd \"%s\" && cc -c vendor.c -o v.o && ar rcs vendor.a v.o", td.path));

	Library low = {
		.kind	 = T_LIBRARY,
		.name	 = "low",
		.type	 = STATIC,
		.sources = (const char *[]){"low/*.c", NULL},
	};
	Library mid = {
		.kind	 = T_LIBRARY,
		.name	 = "mid",
		.type	 = STATIC,
		.sources = (const char *[]){"mid/*.c", NULL},
		.deps	 = (void *[]){&low, NULL},
	};
	char vendor[600];
	snprintf(vendor, sizeof(vendor), "%s/vendor.a", td.path);
	Executable app = EXE("app", "main.c");
	app.deps = (void *[]){&mid, NULL};
	app.ldflags = (const char *[]){vendor, NULL};
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&low, &mid, &app, NULL}};

	BUILD_EXPECT_CALLS(3, 1);
	write_test_file(td.path, "low/low.c", "int low(void) { return 2; }\n");
	BUILD_EXPECT_CALLS(1, 1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 13);

	// A prebuilt library named in ldflags is a link input too.
	write_test_file(td.path, "vendor.c", "int vendor(void) { return 20; }\n");
	ASSERT_TRUE(
		run_sh("cd \"%s\" && cc -c vendor.c -o v.o && rm vendor.a && ar rcs vendor.a v.o", td.path)
	);
	BUILD_EXPECT_CALLS(0, 1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 23);
}

TEST(Cache, damaged_store_entries_are_rebuilt)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

	BUILD_EXPECT(2);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);

	// Emptied object: recompiled.
	ASSERT_TRUE(
		run_sh("find \"%s/.nour/cache\" -name 'main.*.o' -exec sh -c ': > \"$0\"' {} \\;", td.path)
	);
	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);

	// Emptied archive and executable: rebuilt in place.
	ASSERT_TRUE(run_sh(": > \"%s/build/debug/libver.a\"", td.path));
	ASSERT_TRUE(run_sh(": > \"%s/build/debug/app\"", td.path));
	BUILD_EXPECT_CALLS(0, 1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);

	// A dependency record that is not one: treated as a miss, not an error.
	ASSERT_TRUE(run_sh(
		"find \"%s/.nour/cache\" -name '*.d' -exec sh -c 'echo garbage > \"$0\"' {} \\;", td.path
	));
	BUILD_EXPECT(2);
	BUILD_EXPECT(0);
}

TEST(Cache, interrupted_build_is_rerunnable_despite_leftovers)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

	// A build killed right after a compile finished, before it was stored.
	pid_t child = fork();
	ASSERT_TRUE(child >= 0);
	if (child == 0) {
		char pid[32];
		snprintf(pid, sizeof(pid), "%ld", (long)getpid());
		setenv("NOUR_TEST_KILL", pid, 1);
		// One compile at a time: a sibling still running when the build is killed would
		// outlive it and could write its temporary after the test has looked.
		build_set_jobs(1);
		Result r = build_project(&proj, td.path);
		_exit(r.ok ? 0 : 1);
	}
	i32 status = 0;
	ASSERT_EQ(waitpid(child, &status, 0), child);
	ASSERT_TRUE(WIFSIGNALED(status));
	ASSERT_TRUE(run_sh("test -n \"$(find \"%s/.nour/cache\" -name '*.tmp.*')\"", td.path));

	BUILD_EXPECT(2);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);
	BUILD_EXPECT_CALLS(0, 0);
}

TEST(Cache, edit_during_compile_is_not_stored_and_is_reported)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "h.h", "#define VAL 1\n");
	write_test_file(td.path, "main.c", "#include \"h.h\"\nint main(void) { return VAL; }\n");
	Executable exe = EXE("app", "main.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	// First build: nothing is known about this source's headers yet.
	char header[600];
	snprintf(header, sizeof(header), "%s/h.h", td.path);
	setenv("NOUR_TEST_APPEND", header, 1);
	Result r;
	build_calls(&proj, td.path, &w, &r);
	ASSERT_RESULT_ERR_CONTAINS(r, "h.h' changed while compiling");
	unsetenv("NOUR_TEST_APPEND");
	ASSERT_TRUE(
		run_sh("test -z \"$(find \"%s/.nour/cache\" -name '*.o' -o -name '*.d')\"", td.path)
	);

	BUILD_EXPECT(1);
	BUILD_EXPECT(0);

	// Known source edited during its recompile.
	write_test_file(td.path, "h.h", "#define VAL 2\n");
	char source[600];
	snprintf(source, sizeof(source), "%s/main.c", td.path);
	setenv("NOUR_TEST_APPEND", source, 1);
	build_calls(&proj, td.path, &w, &r);
	ASSERT_RESULT_ERR_CONTAINS(r, "main.c' changed while compiling");
	unsetenv("NOUR_TEST_APPEND");

	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 2);
}

TEST(Cache, concurrent_builds_leave_valid_outputs)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Executable second = EXE("second", "main.c");
	second.deps = (void *[]){&lib, NULL};
	Project proj = {
			 .name	  = "P",
			 .version = "3.0.0",
			 .cc	  = w.cc,
			 .targets = (void *[]){&lib, &exe, &second, NULL},
	 };

	for (i32 round = 0; round < 3; ++round) {
		ASSERT_TRUE(run_sh("cd \"%s\" && rm -rf .nour build", td.path));
		pid_t kids[4];
		for (usize i = 0; i < 4; ++i) {
			kids[i] = fork();
			ASSERT_TRUE(kids[i] >= 0);
			if (kids[i] == 0) {
				Result r = build_project(&proj, td.path);
				_exit(r.ok ? 0 : 1);
			}
		}
		for (usize i = 0; i < 4; ++i) {
			i32 status = 0;
			ASSERT_EQ(waitpid(kids[i], &status, 0), kids[i]);
			ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
		}
		ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);
		ASSERT_EQ(run_built(td.path, "build/debug/second"), 3);
		BUILD_EXPECT_CALLS(0, 0);
	}
}

TEST(Cache, repeated_builds_stay_noops_and_sources_keep_a_fixed_order)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	// Created out of order on purpose.
	write_test_file(td.path, "src/z.c", "int z(void) { return 0; }\n");
	write_test_file(td.path, "src/main.c", "int main(void) { return 0; }\n");
	write_test_file(td.path, "src/a.c", "int a(void) { return 0; }\n");
	write_test_file(td.path, "src/m.c", "int m(void) { return 0; }\n");
	Executable exe = EXE("app", "src/*.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	Result	r;
	CcCalls c = build_calls(&proj, td.path, &w, &r);
	ASSERT_RESULT_OK(r);
	ASSERT_EQ(c.compiles, 4);
	ASSERT_EQ(c.links, 1);

	// Compiles run in parallel and log in any order; the link fixes the order.
	const char *pa = strstr(c.link, "/a."), *pm = strstr(c.link, "/m.");
	const char *pmain = strstr(c.link, "/main."), *pz = strstr(c.link, "/z.");
	ASSERT_TRUE(pa && pm && pmain && pz && pa < pm && pm < pmain && pmain < pz);

	for (i32 i = 0; i < 15; ++i) {
		BUILD_EXPECT_CALLS(0, 0);
	}
}

TEST(Cache, reverting_a_header_that_changed_the_includes_reuses_the_object)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	const char *original = "#define VAL 1\n";
	write_test_file(td.path, "h.h", original);
	write_test_file(td.path, "extra.h", "#define EXTRA 5\n");
	write_test_file(td.path, "main.c", "#include \"h.h\"\nint main(void) { return VAL; }\n");
	Executable exe = EXE("app", "main.c");
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&exe, NULL}};

	BUILD_EXPECT(1);
	write_test_file(td.path, "h.h", "#include \"extra.h\"\n#define VAL EXTRA\n");
	BUILD_EXPECT(1);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 5);

	write_test_file(td.path, "h.h", original);
	BUILD_EXPECT_CALLS(0, 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 1);

	// And forward again, without compiling.
	write_test_file(td.path, "h.h", "#include \"extra.h\"\n#define VAL EXTRA\n");
	BUILD_EXPECT_CALLS(0, 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 5);
}

TEST(Cache, a_repaired_output_link_is_reported_as_a_miss)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);

	write_test_file(td.path, "one.c", "int one(void) { return 1; }\n");
	write_test_file(td.path, "main.c", "int one(void); int main(void) { return one(); }\n");
	Library lib = {
		.kind	 = T_LIBRARY,
		.name	 = "nums",
		.type	 = STATIC,
		.sources = (const char *[]){"one.c", NULL},
	};
	Executable exe = EXE("app", "main.c");
	exe.deps = (void *[]){&lib, NULL};
	Project proj = {.name = "P", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}};

	char out[4096];
	ASSERT_TRUE(
		strstr(
			build_output(&proj, td.path, out, sizeof(out)),
			"nums             0 compiled, 1 reused, archived"
		) == NULL
	);
	ASSERT_TRUE(
		strstr(
			build_output(&proj, td.path, out, sizeof(out)), "cached    nums             1 reused"
		) != NULL
	);

	ASSERT_TRUE(run_sh("ln -sf /nonexistent \"%s/build/debug/libnums.a\"", td.path));
	build_output(&proj, td.path, out, sizeof(out));
	ASSERT_TRUE(strstr(out, "cached    nums") == NULL);
	ASSERT_TRUE(strstr(out, "nums             0 compiled, 1 reused, archived") != NULL);
	ASSERT_TRUE(strstr(build_output(&proj, td.path, out, sizeof(out)), "cached    nums") != NULL);
}

TEST(Cache, msvc_and_gcc_track_windows_headers_in_directories_with_spaces)
{
	TMPDIR_AUTO(td);
	arena_scratch(a, 4096);
	const char *path = rnstr_path(&a, td.path, "headers.d", NULL);
	const char *reports[] = {
		"\xef\xbb\xbf{\r\n\"Data\":{\"Source\":\"C:\\\\src\\\\app.c\","
		"\"Includes\":[\"C:\\\\SDK 11\\\\test.h\"]}}",
		"C:\\obj\\app.o: C:\\src\\app.c C:\\SDK\\ 11\\test.h\r\n"
	};
	for (usize i = 0; i < 2; ++i) {
		ASSERT_RESULT_OK(fs_write_file(path, reports[i]));
		const char **deps;
		usize count;
		ASSERT_RESULT_OK(depfile_read(&a, path, &deps, &count));
		ASSERT_EQ(count, 2);
		ASSERT_STR_EQ(deps[0], "C:\\src\\app.c");
		ASSERT_STR_EQ(deps[1], "C:\\SDK 11\\test.h");
	}
}
