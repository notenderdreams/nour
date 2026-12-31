# Manifest

Everything `project.nour` can declare.

A manifest is a list of C declarations. Refer to another declaration with `&name`, and split large projects with `#include`.

New to manifests? Start with [Your first project](quick-start.md). For help
choosing between a Library and a Module, see
[Organize your project](organize-your-project.md).

## Project

| Field | Meaning |
| --- | --- |
| `.version` | The project version. |
| `.cc` | The compiler. |
| `.std` | The C standard for every target that sets none: see [C standard](#c-standard). |
| `.warnings` | Portable [warning level](#warning-levels) from 1 to 3. |
| `.build_dir` | Where outputs go, under `<build_dir>/<profile>`. Defaults to `build`. |
| `.targets` | Executables and Libraries to build by default, along with their dependencies. |
| `.exports` | The Libraries others may [import](dependencies.md). Every Library in `.targets` when unset. |
| `.tests` | Tests run by `nour test`. Set by Nour to every Test declared. |

### Project metadata in C

To use the manifest version in your program, include `<nour/config.h>` where
you need it. For example, a `--version` handler can print `NOUR_PKG_VERSION`.

| Macro | Value |
| --- | --- |
| `NOUR_PKG_NAME` | The project name as a string. |
| `NOUR_PKG_VERSION` | The project version as a string. Defaults to `"0.1.0"`. |
| `NOUR_PKG_VERSION_MAJOR`, `NOUR_PKG_VERSION_MINOR`, `NOUR_PKG_VERSION_PATCH` | The numeric parts of the version. |
| `NOUR_TARGET_NAME` | The target name as a string. |
| `NOUR_PROFILE_<NAME>` | A macro set to `1` for the selected profile, such as `NOUR_PROFILE_RELEASE` or `NOUR_PROFILE_STAGING`. |

Nour generates the header under `.nour/` and adds its include directory to the
compiler flags. When only the version changes, Nour recompiles only sources
that include the header directly or indirectly.

## Executable

An executable builds a program. Keep the file that contains `main` in
`.root` so [tests](testing.md) can compile the other sources with their own
test runner.

| Field | Meaning |
| --- | --- |
| `.root` | The file with `main()`. Defaults to `src/main.c`, then `main.c`. |
| `.sources` | Source files to compile. Globs such as `"src/*.c"` match many. |
| `.includes` | Include directories for its sources. |
| `.defines` | Preprocessor definitions, such as `"NAME"` or `"NAME=value"`. |
| `.mods` | [Modules](#module) compiled in. |
| `.deps` | [Libraries](#library) to link. |
| `.std` | The C standard of its `.c` sources. Defaults to the Project's: [C standard](#c-standard). |
| `.warnings` | Portable [warning level](#warning-levels) from 1 to 3. |
| `.cflags` | Extra compiler flags. |
| `.ldflags` | Extra linker flags. |
| `.system` | pkg-config modules, such as `"zlib >= 1.2"`. |
| `.before` | [Actions](#action) run before it builds. |
| `.after` | Actions run after it links. |

## Library

A library has its own output. A target that needs it names it in `.deps`.
Nour follows `.deps` through the entire chain. If several targets depend on the
same library, Nour builds it once.
List a library in `Project.targets` when you want to build it on its own or
export it for other projects to import.
Public includes and defines reach consumers through each link in the
dependency chain. Private includes and defines apply to the library alone.

| Field | Meaning |
| --- | --- |
| `.type` | `STATIC` (default) or `SHARED`. |
| `.sources` | Source files to compile. Globs such as `"src/*.c"` match many. |
| `.includes` | Include directories for this Library's own sources. |
| `.public_includes` | Include directories also given to every target that depends on it. |
| `.defines` | Preprocessor definitions, such as `"NAME"` or `"NAME=value"`. |
| `.public_defines` | Definitions also given to every target that depends on it. |
| `.mods` | [Modules](#module) compiled in. |
| `.deps` | Libraries this one depends on. |
| `.std` | The C standard of its `.c` sources. Defaults to the Project's: [C standard](#c-standard). |
| `.warnings` | Portable [warning level](#warning-levels) from 1 to 3. |
| `.cflags` | Extra compiler flags. |
| `.ldflags` | Extra linker flags. |
| `.system` | pkg-config modules, such as `"zlib >= 1.2"`. |
| `.before`, `.after` | [Actions](#action) run before it builds, and after it links. |
| `.path` | A prebuilt file to use instead of building. |
| `.from` | The [Git](dependencies.md#from-a-git) its sources, includes and path are relative to. |
| `.import` | The export of `.from`'s own `project.nour` this stands for. Set by `import()`. |

See [Add dependencies](dependencies.md) for header-only and prebuilt libraries,
Git sources, imports, CMake and vcpkg.

## Module

A module groups sources compiled into every target that lists it under
`.mods`. Use a library when code needs its own build flags, dependencies or
linked output.

| Field | Meaning |
| --- | --- |
| `.sources` | Source files to compile. Globs such as `"src/*.c"` match many. |
| `.includes` | Include directories, given to every target that uses the Module. |
| `.mods` | Further Modules compiled in with this one. |

## Test

A Test builds one test binary per source matched by `.sources`. It accepts
`.sources`, `.includes`, `.defines`, `.mods`, `.std`, `.warnings`, `.cflags`, `.ldflags`,
`.system` and `.deps` as described under [Executable](#executable), plus
`.data` for fixtures.

- `.deps` accepts libraries to link and executables whose sources to test.
- `.data` sets the test working directory and `NOUR_TEST_DATA`.
- With no explicit Test, Nour uses the C files in `tests/` and the project's targets.

See [Testing](testing.md) for setup, examples and the C testing API.

## Profile

A profile supplies `.cflags`, `.ldflags` and `.defines` across a build. Select it with
`--profile`. A declaration named `debug` or `release` replaces the built-in flags.

```nour
Profile staging = {
	.cflags  = { "-O2", "-g" },
	.defines = { "STAGING=1" },
};
```

## Action

A step of shell, or of the program named by a `#!` first line.
For a complete example, see [Actions](actions.md).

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
Git cjson = github("DaveGamble/cJSON", "v1.7.18");
```

## Toolchain

A machine to build for, chosen with `--toolchain <name>`. See [Toolchains](toolchains.md).

```nour
Toolchain arm = { .target = "aarch64-linux-gnu", .sysroot = "sysroots/arm64" };
```

A Toolchain requires `.target` or `.cc`. It also accepts `.ar`, `.sysroot`,
`.cflags` and `.ldflags`. See [Cross-compile](toolchains.md) for their defaults
and examples.

## Warning levels

Set `.warnings` on a Project, Executable, Library or Test. A target inherits
the Project level when set to zero or omitted. A Project with zero or no
setting keeps the compiler default.

| Level | GCC and Clang | MSVC |
| --- | --- | --- |
| 1 | `-Wall` | `/W2` |
| 2 | `-Wall -Wextra` | `/W3` |
| 3 | `-Wall -Wextra -Wpedantic` | `/W4` |

The diagnostics differ across compilers. Put extra driver-specific flags
in a Toolchain's `.cflags`.

## C standard

`.std` applies to `.c` sources. `Project.std` sets the default for targets.
A target can override it, and each dependency uses its own setting. A Test
that compiles an executable's code uses the Test's standard, the executable's
standard, or the Project's standard, in that order. With no setting, the
compiler uses its default.

Use a value your compiler accepts, such as `c11`, `c17` or `gnu11`. An explicit
`-std=` in `.cflags` takes precedence. Strict C modes may hide POSIX declarations
on Linux. For code that needs them, select the appropriate feature-test macros
or GNU dialect.
