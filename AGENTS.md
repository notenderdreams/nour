## Agent skills

### Issue tracker

Agent specs and tickets live as markdown under `.scratch/` (gitignored). GitHub Issues are for humans only. See `docs/agents/issue-tracker.md`.

### Triage labels

Default five-role vocabulary. See `docs/agents/triage-labels.md`.

### Domain docs

Single-context: `GLOSSARY.md` and `docs/adr/` at the repo root. See `docs/agents/domain.md`.

## Code style

C11. Match the surrounding code. `nour-core/types.h` is the base vocabulary: read it before writing C here.

### Types

- Use the aliases from `types.h`: `i8`, `u8`, `i32`, `u32`, `i64`, `u64`, `f32`, `f64`, `usize`. Use `bool` for flags. Plain `int` only where a C API demands it, such as the `%.*s` length: `(int)sv.len`.
- Types are `PascalCase` (`Result`, `StrView`, `DepPlan`). Functions and variables are `snake_case`. Macros and constants are `UPPER_CASE`.
- Functions carry a module prefix (`fs_`, `sv_`, `arena_`, `rnstr_`, `strbuf_`, `deps_`, `ui_`). File-local functions are `static`.
- Headers use `#pragma once`.

### Result and errors

Fallible functions return `Result` (`ok`, `value`, `error`).

- Succeed with `Ok(value)` or `Ok(NULL)`.
- Fail with `Err(...)`. Prefer an error code: `Err(ERR_FILE_OPEN, path, strerror(errno))`. A format string also works: `Err("invalid profile name '%s'", profile)`.
- A new error code needs both an `ErrorCode` entry before `ERR_MAX` and a message in `messages[]` in `error.h`. Arguments must match the message's format specifiers; the compiler does not check them.
- `Try(expr)` returns early on failure. `Unwrap(expr)` does the same and yields `value`.
- The error string is heap-allocated. Whoever handles a failed `Result` instead of returning it calls `result_free(&r)`.
- The CLI layer prints errors with `ui_error`. Core code returns them. A build tells the CLI what it is doing through `BuildEvents` (`events.h`); `nour-cli/progress.c` draws it.
- Add `PRINTF_FMT(fmt, args)` to new printf-like functions.

```c
Result fs_write_file(const char *path, const char *content)
{
	FILE *f = fopen(path, "w");
	if (!f) {
		return Err(ERR_FILE_OPEN, path, strerror(errno));
	}
	defer(fclose, f);

	if (content && fputs(content, f) == EOF) {
		return Err(ERR_FILE_WRITE, path);
	}
	return Ok(NULL);
}
```

### Cleanup

- `defer(fn)` or `defer(fn, arg)` runs at scope exit, in reverse order, including early returns from `Try`. Register it right after acquiring the resource. One `defer` per source line.
- For a stack struct that owns memory, use `__attribute__((cleanup(fn)))` on the declaration.

### Memory and strings

- Allocate temporaries from a scoped arena: `arena_scratch(a)` or `arena_scratch(a, 4096)`. It is destroyed at scope exit, so nothing allocated in it may outlive the scope.
- Format with `rnstr_sprintf`, copy with `rnstr_dup`, join paths with `rnstr_path(&a, dir, name, NULL)` (the `NULL` terminator is required).
- Build long strings with `strbuf_open`, `strbuf_printf`, `strbuf_finish`. One open builder per arena.
- Use `StrView` and the `sv_*` helpers for non-owning slices.

### System access

- Use the `fs_*` helpers for files, directories and links (read, remove, rename, list, atomic write). Add one to `fs.c` rather than calling `opendir`, `rename` or `stat` directly.
- Quote every path or user-supplied value that reaches a shell command with `sh_quote`.

### Formatting

- Tabs (width 4), 100 columns. Function braces on their own line; control-statement braces on the same line.
- Run `make fmt` (`clang-format` plus `scripts/fmt.py`) before committing.
- Comments explain why, not what.

## Build and test

- `make` bootstraps `bin/nour`. `make self` makes Nour build itself.
- `make test` runs the unit tests through `nour test` (the `unit` Test in `project.nour`), with ASan and UBSan. The CLI is tested from C too (`tests/test_cli*.c`, through `run_cli` in `tests/support.c`), so this is the whole suite. `bin/nour test -f 'Suite.*'` runs one suite.
- Each `tests/test_*.c` builds into its own binary from nour's sources, minus `nour-cli/main.c`. A new core `.c` file is picked up with no extra step.
- Unit tests include `tests/test.h`: the shipped `<nour/test.h>` (`TEST(Suite, name)`, `ASSERT_*`, `EXPECT_*`) plus Nour's helpers (`TMPDIR_AUTO(td)`, `ASSERT_RESULT_OK`, `TEST_SILENT`). A failing `ASSERT_*` leaves the case with `longjmp`, so cleanups in that case do not run.
- Snapshot fixtures live in `tests/fixtures/`. `make test-bless` rewrites their `expected.c`.
- How `Test`, `<nour/test.h>` and `nour test` work: `docs/testing.md`.
- Build, cache, gc and CLI tests share `tests/support.{h,c}`: a compiler wrapper that logs each call (`logging_cc`, `cc_calls`, `BUILD_EXPECT`), `write_test_file` and `run_built`. Add helpers there rather than to a suite.

## Commits

`<prefix>: <summary>`, with a body explaining why when it is not obvious.

| Prefix | Use for |
| --- | --- |
| `feat` | Add a new feature |
| `fix` | Fix a bug |
| `docs` | Documentation changes |
| `style` | Code style / formatting |
| `refactor` | Refactor code |
| `perf` | Performance improvement |
| `test` | Add or update tests |
| `build` | Build system changes |
| `ci` | CI/CD changes |
| `chore` | Maintenance / chores |
| `revert` | Revert a commit |
| `wip` | Work in progress |
| (none) | No category prefix |
