# Testing

Write C cases with `<nour/test.h>` and run them with `nour test`. This page
covers setup, editor completion, test declarations and the C testing API.

## Set up testing

### New projects

```sh
nour new calc
cd calc
nour test
```

`nour new` creates `tests/example.c` automatically. There is no extra testing
flag to pass. The example includes `<nour/test.h>` and has a passing test.

To initialize a directory that does not yet have `project.nour`, run
`nour init` from that directory. It also creates the example when there is
no `tests/` directory; an existing `tests/` directory is left as it is.
`nour init` refuses to replace an existing `project.nour`.

### Existing Nour projects

If you already have `project.nour`, add a test file yourself. There is no
`nour add test` command: `nour add` imports library dependencies, not tests.

Create the directory:

```sh
mkdir -p tests
```

Save this as `tests/example.c`:

```c
#include <nour/test.h>

TEST(example, adds)
{
	EXPECT_EQ(1 + 1, 2);
}
```

Then run:

```sh
nour test
```

A test file needs no `main` function and no separately installed test
framework. Nour provides the header and links its runner into each test
binary.

## Find test headers in your editor

On a fresh project, completion for `TEST`, `EXPECT_*` and `ASSERT_*` may not
work yet, and the editor may mark `<nour/test.h>` as missing. The generated
header and compiler include paths are not available until Nour prepares
the build.

After adding your first test, run `nour test` once. This generates the
header and `compile_commands.json` entries clangd needs, as well as building
and running the test. If diagnostics remain stale, reload the file or
restart clangd.

You can also run `nour build` or `nour run` to generate the test compilation
entries without running tests. A `nour build` leaves out a Test whose
libraries it did not build itself, such as a `vcpkg()` Library only the
tests use; use `nour test` for those.

Run Nour again after adding more test files to refresh the compilation
database. See [Set up your editor](editors.md) for editor configuration.

## Automatic test discovery

No manifest change is needed for the default layout. A project that
declares no `Test` gets one for `tests/*.c`, with every target in
`Project.targets` available as a dependency.

Tests can call both app and library code. An Executable contributes its
sources without its `.root`, so its `main` does not clash with the runner.
Keep the app's entry point in `.root`.

Declaring any `Test` turns off this automatic declaration. Use an explicit
Test for a different file pattern, selected dependencies, fixtures or
sanitizers. With several Executables that define the same function, give
each Test only the dependencies it needs.

## Declaring tests

```nour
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
	.deps    = { &calc },              // libraries, or executables to test
	.data    = "tests/fixtures",       // working directory, and NOUR_TEST_DATA
	.cflags  = { "-fsanitize=address,undefined" },
	.ldflags = { "-fsanitize=address,undefined" },
};

Project Calc = {
	.targets = { &calc },
};
```

`Test` takes the same `sources`, `includes`, `defines`, `mods`, `cflags`,
`ldflags`, `std`, `system` and `deps` as `Executable`, plus `data`.
Use `.mods` to compile a shared helper Module into the tests.
Nour finds every `Test`, so there is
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

## Run tests

The [starter project](quick-start.md) includes the case `example.adds`.
Use `nour test unit` with the explicit `Test unit` declaration above.

```sh
nour test                       # build and run every Test
nour test unit                  # run the Test declaration named unit
nour test -f 'example.*'        # run matching cases
nour test -f 'example.*:vec.*'  # match either suite
nour test --failed              # rerun cases that failed or crashed last time
nour test --list                # list cases without running them
nour test --fail-fast           # stop starting files after one fails
nour test -v                    # show passing cases too
```

Filters match `suite.name`. Separate multiple patterns with `:`.

| Option | Meaning |
| --- | --- |
| `-C, --dir <path>` | Run in another project directory. |
| `-p, --profile <name>` | Choose the build profile. |
| `-r, --release` | Use the release profile. |
| `-j, --jobs <n>` | Limit test files and compiles running at once; default is one per CPU. |
| `-k, --keep-going` | Continue compiling after a build error. |
| `--toolchain <name>` | Build with a declared Toolchain. The resulting test binaries must still be runnable on the host. |
| `-f, --filter <glob>` | Select cases by `suite.name`. |
| `--failed` | Rerun cases that failed or crashed on the previous run. |
| `--list` | List cases without running them. |
| `--fail-fast` | Stop starting new test files after one fails. |
| `-v, --verbose` | Include passing cases in the output. |

A failure prints its file, line and message. A crash also reports the signal
and preserves the test binary's output. Fix build errors before retrying
failed cases. Exit codes are `0` when all tests pass, `1` for a failed or
crashed case and `2` when tests cannot be built.

## Cases and assertions

`TEST(suite, name)` declares a case. Both names are C identifiers; the
runner displays them as `suite.name`.

```c
#include <nour/test.h>

TEST(arithmetic, adds)
{
	ASSERT_EQ(2 + 3, 5);
	EXPECT_TRUE(3 > 2);
	EXPECT_STR_EQ("hello", "hello");
}
```

`ASSERT_*` stops the current case on failure. Use it when continuing would
be unsafe, such as before dereferencing a pointer. `EXPECT_*` records a
failure and continues the case, so you can see several failed checks.

Every check below has both an `ASSERT_` and an `EXPECT_` form:

| Check | Macros |
| --- | --- |
| Condition | `ASSERT_TRUE(c)`, `ASSERT_FALSE(c)` |
| Integer equality | `ASSERT_EQ(a, b)`, `ASSERT_NE(a, b)` |
| Integer ordering | `ASSERT_LT(a, b)`, `ASSERT_LE(a, b)`, `ASSERT_GT(a, b)`, `ASSERT_GE(a, b)` |
| String equality | `ASSERT_STR_EQ(a, b)`, `ASSERT_STR_NE(a, b)` |
| String substring | `ASSERT_STR_CONTAINS(s, part)` |
| Pointer equality | `ASSERT_PTR_EQ(a, b)` |
| Null checks | `ASSERT_NULL(p)`, `ASSERT_NOT_NULL(p)` |
| Memory contents | `ASSERT_MEM_EQ(a, b, len)` |

For example, the continuing form of `ASSERT_MEM_EQ` is `EXPECT_MEM_EQ`.
Integer checks compare values as integers, not floating-point values.
String checks compare contents; pointer checks compare addresses.

`TEST_FAIL(fmt, ...)` stops a case with a printf-style failure message:

```c
TEST(parser, reports_error)
{
	TEST_FAIL("parser returned an unexpected result: %d", 42);
}
```

This example deliberately fails; use it only when a condition in your test
should be reported as an error.

## Setup and teardown

`SETUP(suite)` runs before each non-skipped case in that suite.
`TEARDOWN(suite)` runs after each case, including one stopped by an
`ASSERT_*` or `TEST_FAIL`.

```c
#include <nour/test.h>

static char *message;

SETUP(buffer)
{
	message = malloc(16);
}

TEARDOWN(buffer)
{
	free(message);
	message = NULL;
}

TEST(buffer, writes)
{
	ASSERT_NOT_NULL(message);
	strcpy(message, "hello");
	EXPECT_STR_EQ(message, "hello");
}
```

`ASSERT_*` leaves the case with `longjmp`. Scope cleanups inside the case
(`defer`, `__attribute__((cleanup))`) do not run after a fatal failure.
Use teardown for resources that must be released even when an assertion
fails. A process crash cannot run teardown.

## Skip a case

```c
TEST_SKIP(parser, unicode, "not implemented yet")
```

This registers a skipped case with a reason and no case body.

## Fixture files

Set a Test's `.data` to the fixture directory, such as
`"tests/fixtures"` in the declaration above. Nour runs the test binary with
that working directory and sets `NOUR_TEST_DATA`.

```c
#include <nour/test.h>

TEST(fixtures, reads_message)
{
	char *text = test_read_file("message.txt");
	ASSERT_NOT_NULL(text);
	EXPECT_STR_EQ(text, "hello\n");
	free(text);
}
```

For this example, save `hello` followed by a newline in
`tests/fixtures/message.txt`.

- `test_read_file(name)` reads a file under `.data` and returns
  heap-allocated, NUL-terminated text, or `NULL` on failure. Free it when
  finished.
- `test_data_path(name)` returns the path to a fixture for your own file
  operations. Its returned storage is valid until the next call; do not
  free it.

## Pass arguments to tests

Arguments after `--` go to each test binary:

```sh
nour test -- sample-input
```

Read them with `nour_test_argc()` and `nour_test_argv()`:

```c
#include <nour/test.h>

TEST(arguments, receives_input)
{
	ASSERT_EQ(nour_test_argc(), 1);
	EXPECT_STR_EQ(nour_test_argv()[0], "sample-input");
}
```

These helpers expose only the forwarded arguments, not the test binary's
name. Run this example with the argument shown above.
