# Parallel builds

`nour build` compiles many files at once. How many is `-j <n>` (`--jobs`); the
default, `0`, is one per CPU.

```
nour build            # one compile per CPU
nour build -j1        # one at a time, for a readable log or a small machine
nour build -j4
```

## What runs at once

- **Compiles.** Every source of every target waits in one pool, so the limit
  holds for the whole build, not per target. A target's compiles need not
  finish before another target's begin.
- **Not links and archives.** After the compiles, each static library, shared
  library and executable is archived or linked one at a time, in dependency
  order, since a link needs the outputs before it.
- **`nour test`.** `-j` limits test files running at once, and compiles too.
- **`cmake()` Libraries.** CMake's build step gets `--parallel <n>` from the
  same number. `vcpkg()` runs vcpkg's own scheduling.

A negative `-j` is an error.

## After an error

By default no new compile starts after one fails; the running ones finish and
are stored. `-k` (`--keep-going`) starts the rest anyway, so every error shows
in one build, and says how many compiles failed.

## What to expect

Measured on a 10-CPU Apple-silicon Mac, building Nour itself from an empty cache
(47 compiles, 3 runs each, the spread under 0.1 s):

| `-j` | time | speedup |
| ---: | ---: | ---: |
| 1 | 5.2 s | 1.0× |
| 2 | 2.8 s | 1.9× |
| 4 | 1.6 s | 3.3× |
| 10 | 1.2 s | 4.3× |
| default | 1.2 s | 4.3× |

Each extra job helps less: 1 to 4 jobs saves 3.6 s, 4 to 10 saves 0.4 s. Work that
does not run in parallel (linking, and the slowest single file) is what is left. On
a build with few sources, `-j` changes little.

A build that finds everything in `.nour/cache` compiles nothing, so `-j` does
not matter for it. See [Incremental rebuilds and caching](incremental-rebuilds.md).
