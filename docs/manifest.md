# Manifest

Everything `project.nour` can declare.

A manifest is a list of C declarations. Refer to another declaration with `&name`, and split large projects with `#include`.

## Project

| Field | Meaning |
| --- | --- |
| `.version` | The project version. |
| `.cc` | The compiler. |
| `.std` | The C standard for every target that sets none: see [C standard](c-standard.md). |
| `.build_dir` | Where outputs go, under `<build_dir>/<profile>`. Defaults to `build`. |
| `.targets` | Executables and Libraries to build by default, along with their dependencies. |
| `.exports` | The Libraries others may [import](dependencies.md). Every Library in `.targets` when unset. |
| `.tests` | Tests run by `nour test`. Set by Nour to every Test declared. |

## Targets

| Declaration | What it is |
| --- | --- |
| [`Executable`](executable.md) | A program. |
| [`Library`](library.md) | Code others link: yours, prebuilt, or from [Git, CMake or vcpkg](dependencies.md). |
| [`Module`](module.md) | Sources and includes shared by several targets. |
| [`Test`](testing.md) | Test files, each built into its own binary. |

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

## Git

A repository that Libraries build from. See [Dependencies](dependencies.md#from-a-git).

```nour
Git fmt = github("fmtlib/fmt", "11.0.2");
```

## Toolchain

A machine to build for, chosen with `--toolchain <name>`. See [Toolchains](toolchains.md).

```nour
Toolchain arm = { .target = "aarch64-linux-gnu", .sysroot = "sysroots/arm64" };
```
