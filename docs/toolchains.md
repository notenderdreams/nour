# Cross-compile

Declare a `Toolchain` and select it with `nour build --toolchain <name>`.
You need a compiler and linker that can target the other machine. Some
targets also require a sysroot with their headers and libraries.

## Declare and select a toolchain

```c
Toolchain pi = {
	.target  = "aarch64-linux-gnu",
	.sysroot = "sysroots/pi",
};

Toolchain windows = {
	.cc     = "x86_64-w64-mingw32-gcc",
	.ar     = "x86_64-w64-mingw32-ar",
	.target = "x86_64-w64-mingw32",
};

Toolchain stm32 = {
	.cc      = "arm-none-eabi-gcc",
	.ar      = "arm-none-eabi-ar",
	.target  = "arm-none-eabi",
	.cflags  = { "-mcpu=cortex-m4", "-mthumb", "-ffreestanding" },
	.ldflags = { "-T", "board/stm32.ld", "-nostartfiles" },
};
```

```sh
nour build --toolchain pi
```

A Toolchain needs a `.target` or a `.cc`. It is not listed in the Project, and
it may be declared anywhere, including in an included file.

| Field | Meaning |
| --- | --- |
| `.target` | The machine, as a triple. |
| `.cc` | The compiler. Without it: the Project's `.cc`, else `clang` when `.target` is set, else `cc`. |
| `.ar` | The archiver for static libraries. Defaults to `ar`. |
| `.sysroot` | The target system's headers and libraries. Relative to the project, or absolute. |
| `.cflags` | Flags for every compile and link, ahead of each target's own. |
| `.ldflags` | Flags for every link. |

`--target=<target>` is passed to the compiler unless `.cc` names one that is
not clang (by its name or its `--version`), since a gcc cross compiler already
knows its target. So name a gcc cross compiler in the Toolchain, not in the
Project's `.cc`: gcc rejects `--target`, and `nour` stops before compiling.
`--sysroot` is passed to either.

A compiler that is not passed `--target` is asked what it builds for
(`-dumpmachine`). If that is plainly another CPU or OS than `.target`, `nour`
stops before compiling. Variants one compiler reaches with a flag, such as `-m32`
or `-march=rv32imac`, are not told apart.

## Linux targets from a Mac

Apple's linker cannot produce Linux programs, and Apple's `ar` accepts Linux
objects but writes an empty symbol index. So the `pi` example above needs
LLVM's linker and archiver on `PATH`:

```c
Toolchain pi = {
	.target  = "aarch64-linux-gnu",
	.sysroot = "sysroots/pi",
	.ar      = "llvm-ar",
	.ldflags = { "-fuse-ld=lld" },
};
```

`zig` brings its own linker and Linux headers, so it needs no sysroot:

```c
Toolchain pi = {
	.cc     = "zig cc",
	.ar     = "zig ar",
	.target = "aarch64-linux-gnu",
};
```

`zig cc --version`, which Nour runs to identify the compiler, leaves an empty
`a.o` in the project directory.

## Flags

Flags are passed as written. A path inside one, such as the linker script above,
is read from the project directory.

## Commands

| Command | What it does |
| --- | --- |
| `nour build --toolchain pi` | Builds for `pi`. Combines with `--profile` and `--release`. |
| `nour run --toolchain pi` | Builds and runs, only when `pi` is for this OS and CPU. |
| `nour test --toolchain pi` | The same for tests. |
| `nour clean --toolchain pi` | Removes only the outputs and caches of `pi`. |

For another OS or CPU, `run` and `test` stop before compiling. Emulation such as
Rosetta is not assumed. A Toolchain with only `.cc` is judged by what
`<cc> -dumpmachine` prints.

An unknown name fails and lists the declared Toolchains. A compiler or archiver
that is not on `PATH` fails before anything compiles.

## Where things go

```
nour build                       →  build/debug/app
nour build --toolchain pi        →  build/pi/debug/app
nour build --toolchain windows   →  build/windows/debug/app.exe
```

Each Toolchain has its own outputs and cache, so switching back and forth
recompiles nothing. Files under `build/` are regular copies on Windows and links
into `.nour/cache` on macOS and Linux. Follow those links with `cp -L` or `rsync -L`
when copying to another machine. Git dependencies are shared. Do not name a
Toolchain after a profile, as they share folders. `nour clean --toolchain` refuses
a name that holds a profile's builds. A tracked action runs again when the
Toolchain changes.

`compile_commands.json` describes the last build, so after a toolchain build an
editor sees the target's flags and headers.

## Names and libraries

Under `--toolchain`, names follow the target, not the machine you build on:

| Target | Executable | Shared library |
| --- | --- | --- |
| Linux | `app` | `libx.so`, found through an `$ORIGIN` rpath |
| macOS | `app` | `libx.dylib`, with an install name |
| Windows | `app.exe` | not supported: a `SHARED` Library is an error |

## System libraries

With a `.sysroot`, pkg-config is asked about `.system` libraries with
`PKG_CONFIG_SYSROOT_DIR=<sysroot>` and
`PKG_CONFIG_LIBDIR=<sysroot>/usr/lib/pkgconfig:<sysroot>/usr/share/pkgconfig`.
Either variable that you set yourself is kept.

Without a `.sysroot`, pkg-config would answer with this machine's libraries. So
for another OS or CPU, a target with `.system` libraries stops before compiling,
unless you set `PKG_CONFIG` or `PKG_CONFIG_LIBDIR` to answer for the target.

A multiarch sysroot keeps `.pc` files in `usr/lib/<triple>/pkgconfig`: set
`PKG_CONFIG_LIBDIR` yourself for it. A `PKG_CONFIG_PATH` in your environment is
still searched, so unset it if it points at host libraries.

## Actions

`{exe:name}` builds its Executable for this machine, into `build/<profile>/`,
because it runs during the build.

## Windows x64

Use the same project in a MinGW-w64 shell or an x64 Developer Prompt with
the Visual Studio C tools and Windows SDK configured. Put compiler commands
on PATH. A project with one configured compiler can use `nour build`, `nour run`
and `nour test` directly. To keep builds from both compilers, declare them
once and select one by name.

```c
Toolchain mingw = { .cc = "gcc", .ar = "ar" };
Toolchain msvc = { .cc = "cl", .ar = "lib.exe" };

Executable hello = { .root = "main.c" };
Test unit = { .sources = { "tests/*.c" } };
Project Hello = {
    .std = "c17",
    .warnings = 2,
    .targets = { &hello },
    .tests = { &unit },
};
```

Save `int main(void) { return 0; }` in `main.c` and put this test in `tests/hello.c`.

```c
#include <nour/test.h>

TEST(hello, arithmetic) { EXPECT_EQ(2 + 2, 4); }
```

In a Developer Prompt with MinGW-w64 on PATH, use PowerShell to run

```powershell
$env:NOUR_CC = "gcc"
nour run --toolchain mingw
nour run --toolchain msvc
nour test --toolchain mingw
nour test --toolchain msvc
nour clean --toolchain mingw
```

`NOUR_CC` selects the compiler Nour uses to load the manifest as a host DLL.
With no override, Nour tries `cc`, `clang`, `gcc` and `cl` in order. A named
Toolchain takes precedence over `Project.cc` for the targets. A project that
sets neither uses the host compiler. MSVC needs a recent Visual Studio 2022
toolset with C17 and structured source dependencies. Use `cl` with `lib.exe`
and `link.exe` from that environment. If a tool or Windows header is missing,
check `where.exe cl`, `where.exe lib` and `where.exe link` in the prompt.

Use `.std`, `.warnings`, includes and defines for common settings. Put GCC-only
options such as `-fno-common` in the MinGW Toolchain's `.cflags`. Nour passes
raw flags through. C11 and C17 work with both drivers. GNU dialects require
GCC. The built-in MSVC debug profile places a `.pdb` next to each executable.
Build executables and static libraries on Windows. Close running programs
before replacing them. Project shared libraries and automatic Visual Studio
discovery are outside the current Windows support. Script actions still
require the shell and commands used by the script.
