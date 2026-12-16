# Manifest

Everything `project.nour` can declare.

A manifest is a list of C declarations. Refer to another declaration with `&name`, and split large projects with `#include`.

## Project

| Field | Meaning |
| --- | --- |
| `.version` | The project version. |
| `.cc` | The compiler. |
| `.build_dir` | Where outputs go. |
| `.targets` | Executables and Libraries to build. |
| `.tests` | Tests run by `nour test`. |

## Executable

```nour
Executable app = {
	.root   = "src/main.c",
	.deps   = { &mathlib },
	.system = { "zlib >= 1.2" }, // pkg-config modules
};
```

Other fields: `.sources`, `.includes`, `.defines`, `.mods`, `.cflags`, `.ldflags`, `.before`, `.after`.

## Library

```nour
Library mathlib = {
	.type            = STATIC, // or SHARED
	.sources         = { "math/*.c" },
	.public_includes = { "math" },
	.public_defines  = { "MATH_LIB=1" },
};
```

`public_includes` and `public_defines` reach every target that depends on the library. `.path` names a prebuilt library to use instead of building one, and `.from` builds from a [Git dependency](git-dependencies.md).

## Module

A group of sources shared by targets, listed in their `.mods`.

```nour
Module test_support = {
	.sources  = { "tests/support.c" },
	.includes = { "tests" },
};
```

## Profile

Flags for a whole build, chosen with `--profile`. A profile named `debug` or `release` replaces the built-in flags for that name.

```nour
Profile staging = {
	.cflags  = { "-O2", "-g" },
	.defines = { "STAGING=1" },
};
```

## Action

A step of shell, or of the program named by a `#!` first line.

```nour
/// Generate the embedded header
Action embed = script(
	needs: "include/app.h",
	makes: "src/app_header.h"
) {
	xxd -i include/app.h > src/app_header.h
};
```

| Option | Meaning |
| --- | --- |
| `needs` | Files it reads: it reruns when they change. |
| `makes` | Files it writes: it reruns when one is missing. |
| `only` | Profiles it runs in. |
| `after` | Actions that run first. |
| `in` | Folder it runs in. |
| `env` | `NAME=value` pairs set for it alone. |

Run one by name with `nour embed`, or list them with `nour actions`.
