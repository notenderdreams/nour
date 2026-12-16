# Testing with `nour test`

A project declares its tests in `project.nour`, writes cases against the
`<nour/test.h>` header that Nour ships, and runs them with `nour test`. Nour's
own suite runs this way (the `unit` Test in this repo's `project.nour`).

## Your first test

1. Write `tests/example.c` (`nour new` writes this one for you):

   ```c
   #include <nour/test.h>

   TEST(example, adds)
   {
   	EXPECT_EQ(1 + 1, 2);
   }
   ```

2. Run `nour test`.

No manifest change is needed. A project that declares no `Test` gets one for the `.c`
files in `tests/`, as if it had written:

```c
Test tests = {
	.sources = { "tests/*.c" },
	.deps    = { /* every target in the Project's .targets */ },
};
```

So a test can call the app's and the libraries' code; an Executable gives its sources
without its `.root`, so its `main` does not clash. Declaring any `Test` turns this off.
With several Executables that define the same function, declare a Test with the `.deps`
it needs.

### In the editor

clangd finds `<nour/test.h>` through `compile_commands.json`. Every `nour build`,
`nour run` and `nour test` lists the test files there, with the folder holding the
header, without compiling them. So after a fresh clone, or a first test written by
hand, run any of them once. A `nour build` leaves out a Test whose libraries it did not
build itself, such as a `vcpkg()` Library only the tests use; `nour test` adds it.

## Declaring tests

```c
Library vec = {
	.type            = STATIC,
	.sources         = { "lib/*.c" },
	.public_includes = { "lib" },
};

Executable calc = {
	.root    = "src/main.c",
	.sources = { "src/*.c" },
	.deps    = { &vec },
};

Test unit = {
	.sources = { "tests/test_*.c" },   // one binary per matched file
	.mods    = { &helpers },           // compiled into every binary of this Test
	.deps    = { &calc },              // libraries, or executables to test
	.data    = "tests/fixtures",       // working directory, and NOUR_TEST_DATA
	.cflags  = { "-fsanitize=address,undefined" },
	.ldflags = { "-fsanitize=address,undefined" },
};

Project Calc = {
	.targets = { &vec, &calc },
};
```

`Test` takes the same `sources`, `includes`, `defines`, `mods`, `cflags`,
`ldflags` and `deps` as `Executable`, plus `data`. Nour finds every `Test`, so there is
no list to keep. Never put one in `.targets`: `nour build` does not compile Tests.
Set `.tests` only to run a subset.

- **A Library dep** links as it would into an Executable.
- **An Executable dep** gives the Test that executable's sources and modules,
  minus its `.root`, so its `main` does not clash with the test runner's. The
  Test also gets the executable's private `includes` and `defines`, and links
  its library deps. The executable itself is not linked.
- **Each test file** becomes its own binary,
  `<build_dir>/<profile>/tests/<test>/<file stem>`. A crash fails only that
  file, and files run in parallel. Code shared by the files is compiled once
  per Test, through the same cache as `nour build`. Two test files with the
  same stem are rejected.

## Writing tests

```c
#include <nour/test.h>
#include "calc.h"

TEST(calc, doubles)
{
	ASSERT_EQ(calc_double(3), 6);   // stops the case on failure
	EXPECT_STR_EQ(name(), "calc");  // records the failure and goes on
}

SETUP(calc)    { reset_state(); }    // before each case of the suite
TEARDOWN(calc) { free_state(); }     // after each, even when an ASSERT failed

TEST_SKIP(calc, unicode, "not implemented yet")

TEST(calc, fixture)
{
	char *src = test_read_file("exprs.txt");   // under .data
	ASSERT_NOT_NULL(src);
	free(src);
}
```

A test file has no `main`. Cases register themselves, and Nour links a runner
compiled from the same header into each binary.

| Check | `ASSERT_*` and `EXPECT_*` forms |
| --- | --- |
| condition | `_TRUE(c)`, `_FALSE(c)` |
| integers | `_EQ`, `_NE`, `_LT`, `_LE`, `_GT`, `_GE` |
| strings | `_STR_EQ`, `_STR_NE`, `_STR_CONTAINS(s, part)` |
| pointers | `_PTR_EQ`, `_NULL`, `_NOT_NULL` |
| memory | `_MEM_EQ(a, b, len)` |

`TEST_FAIL(fmt, ...)` fails the case with a message. `nour_test_argc()` and
`nour_test_argv()` give the arguments passed after `--`.

`ASSERT_*` leaves the case with `longjmp`. Teardowns still run, but cleanups
inside the case (`defer`, `__attribute__((cleanup))`) do not run once a case
has failed.

## Running

```
nour test                  every Test declared
nour test unit             one Test
nour test -f 'calc.*'      cases whose suite.name matches the glob
nour test -f 'a.x:b.*'     several globs, separated by ':'
nour test --failed         only the cases that failed or crashed last time
nour test --list           name the cases, run nothing
nour test -j 1             one test file at a time (default: every CPU)
nour test --fail-fast      start no new file after one fails
nour test -k               after a compile error, still build and run the rest
nour test -v               also list every case that ran, passing ones too
nour test -C <dir>         run the project in another folder
nour test --toolchain <n>  build the tests for a declared Toolchain
nour test -r               release profile; -p <name> for others
nour test -- --verbose     arguments for the tests
```

Exit codes: 0 when everything passed, 1 when a case failed or crashed (or a
filter matched nothing), and 2 when the tests could not be built.

Each case prints one line as it finishes, in completion order and across files
(`pass`, `fail`, `skip`, `crash`, then `suite.name` and its time). A failure's
place sits under its line, then the message: `expected X, got Y` shows as two
aligned lines (`expected  X`, `got       Y`), anything else as it was written. On a terminal a status line below them
names the cases running now. After the failures, `Modules` gives a row for each
file that failed, and one line naming the files that passed everything. A
project with several Tests groups them under each Test's name. A run where
every file passed prints neither.

For a failing or crashing file, the output shows each failure's file, line and
message, the signal that ended the binary, and everything the binary printed.

## How a run works

1. `build_tests` (`nour-core/builder.c`) builds the Test's libraries, then
   compiles and links one binary per test file. The header and the runner
   source are written to `.nour/config/<profile>/<test>/nour/`.
2. `testrun` (`nour-core/testrun.c`) runs each binary with `--list` to learn
   its cases. A binary with no case matching the filter is not run.
3. Each binary then runs inside `.data`, with `NOUR_TEST_REPORT` naming fd 3
   and `NOUR_MANIFEST_DIR` set to the absolute project directory. `nour run`
   sets `NOUR_MANIFEST_DIR` too.
   The runner writes one tab-separated event per line to that fd:

   ```
   start   <suite.name>
   failure <suite.name> <file:line> <message>
   pass    <suite.name> <ms>
   fail    <suite.name> <ms>
   skip    <suite.name> <reason>
   ```

   A `start` with no result after it marks the case that was running when the
   binary died. Cases listed but never started are reported as not run. Output
   and reports are kept in `.nour/test-runs/<profile>/`.

After each run, the cases still failing are written to
`.nour/test-runs/<profile>/last-failed`, one `suite.name` per line, for
`--failed`. A run of a subset (`-f`, or one Test) keeps the failures it did not
run; a run of everything drops a failure whose case is gone. `--failed` cannot
be combined with `-f`. A file that does not build has no cases to record: fix
the build first.

A test binary run by hand, without `NOUR_TEST_REPORT`, prints its own results
and exits 1 on failure, which helps under a debugger.
