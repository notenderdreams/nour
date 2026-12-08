#include "test.h"
#include "support.h"
#include "builder.h"
#include "cache.h"
#include "nour.h"
#include "types.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(Gc, removes_stale_entries_and_costs_no_rebuild)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

	BUILD_EXPECT(2);
	ASSERT_RESULT_OK(build_target(&proj, td.path, NULL, "release"));
	usize current = cache_files(td.path);
	ASSERT_TRUE(current > 0);

	// Nothing is stale yet.
	usize removed = 99;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_EQ(removed, 0);
	ASSERT_EQ(cache_files(td.path), current);

	// Editing leaves the previous object, dependency record, archive and link behind.
	write_test_file(
		td.path, "lib/lib.c", "#include <nour/config.h>\nint ver(void) { return 4; }\n"
	);
	BUILD_EXPECT(1);
	ASSERT_RESULT_OK(build_target(&proj, td.path, NULL, "release"));
	ASSERT_TRUE(cache_files(td.path) > current);

	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_TRUE(removed > 0);
	ASSERT_EQ(cache_files(td.path), current);

	// Both profiles keep working without redoing anything.
	BUILD_EXPECT_CALLS(0, 0);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 4);
	remove(w.log);
	ASSERT_RESULT_OK(build_target(&proj, td.path, NULL, "release"));
	CcCalls c = cc_calls(&w);
	ASSERT_EQ(c.compiles + c.links, 0);
	ASSERT_EQ(run_built(td.path, "build/release/app"), 4);
}

TEST(Gc, sweeps_leftover_temporaries_but_not_a_running_builds)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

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

	// A temporary belonging to a live process (this one) must survive.
	char mine[800];
	snprintf(
		mine, sizeof(mine), "%s/.nour/cache/debug/lib-ver/objects/x.tmp.%ld.o", td.path,
		(long)getpid()
	);
	write_test_file(td.path, ".nour/cache/debug/lib-ver/objects/placeholder", "");
	FILE *f = fopen(mine, "w");
	ASSERT_TRUE(f != NULL);
	fclose(f);

	usize removed = 0;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_TRUE(removed > 0);
	ASSERT_TRUE(
		run_sh("test -z \"$(find \"%s/.nour/cache\" -name '*.tmp.*' ! -name 'x.tmp.*')\"", td.path)
	);
	ASSERT_EQ(access(mine, F_OK), 0);
	remove(mine);

	BUILD_EXPECT(2);
	ASSERT_EQ(run_built(td.path, "build/debug/app"), 3);
}

TEST(Gc, leaves_targets_without_a_live_list_alone)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

	BUILD_EXPECT(2);
	write_test_file(
		td.path, "lib/lib.c", "#include <nour/config.h>\nint ver(void) { return 4; }\n"
	);
	BUILD_EXPECT(1);
	ASSERT_TRUE(run_sh("find \"%s/.nour/cache\" -name live -delete", td.path));
	usize before = cache_files(td.path);

	// Without a record of what is current, deleting entries could cost a rebuild.
	usize removed = 99;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_EQ(removed, 0);
	ASSERT_EQ(cache_files(td.path), before);
	BUILD_EXPECT_CALLS(0, 0);
}

TEST(Gc, removes_the_legacy_object_directory)
{
	TMPDIR_AUTO(td);
	write_test_file(td.path, ".nour/obj/old/s0_a.o", "x");

	usize removed = 0;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_TRUE(removed > 0);
	ASSERT_NE(access(td.path, F_OK), -1);
	ASSERT_TRUE(run_sh("test ! -e \"%s/.nour/obj\"", td.path));
}

TEST(Gc, refuses_while_a_build_is_running)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};

	pid_t child = fork();
	ASSERT_TRUE(child >= 0);
	if (child == 0) {
		setenv("NOUR_TEST_SLEEP", "2", 1);
		Result r = build_project(&proj, td.path);
		_exit(r.ok ? 0 : 1);
	}

	usleep(700 * 1000); // the child is inside its first compile by now
	usize removed = 0;
	ASSERT_RESULT_ERR_CONTAINS(cache_gc(td.path, &removed), "a build is running");

	i32 status = 0;
	ASSERT_EQ(waitpid(child, &status, 0), child);
	ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	BUILD_EXPECT_CALLS(0, 0);
}

TEST(Gc, does_nothing_where_nothing_was_built)
{
	TMPDIR_AUTO(td);
	usize removed = 9;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_EQ(removed, 0);
	ASSERT_TRUE(run_sh("test ! -e \"%s/.nour\"", td.path));
}

TEST(Gc, sweeps_generated_header_leftovers_of_dead_processes)
{
	TMPDIR_AUTO(td);
	LoggingCc w = logging_cc(td.path);
	TWO_TARGETS(td.path);
	Project proj = {
		.name = "P", .version = "3.0.0", .cc = w.cc, .targets = (void *[]){&lib, &exe, NULL}
	};
	BUILD_EXPECT(2);

	// Left by a process that died between writing and renaming.
	write_test_file(td.path, ".nour/config/debug/app/nour/config.h.tmp.99999999", "x");
	write_test_file(td.path, ".nour/cache/debug/exe-app/app.tmp.99999999", "x");

	usize removed = 0;
	ASSERT_RESULT_OK(cache_gc(td.path, &removed));
	ASSERT_EQ(removed, 2);
	ASSERT_TRUE(run_sh("test -z \"$(find \"%s/.nour\" -name '*.tmp.*')\"", td.path));
	BUILD_EXPECT_CALLS(0, 0);
}
