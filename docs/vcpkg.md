# vcpkg libraries

A Library can be a vcpkg package. Nour installs it under `.nour/vcpkg/` and links
it like a prebuilt library.

```c
Library zlib = vcpkg("zlib");
Library png  = vcpkg("libpng", .features = { "tools" });

Executable app = {
	.root = "main.c",
	.deps = { &png },
};

Project P = { .targets = { &png, &app } };
```

## What you need

- `vcpkg` on `PATH`. Nour does not fetch or build it. It sets `VCPKG_ROOT` to the
  folder the program lives in, unless you have set it.
- `pkg-config` (or the program `PKG_CONFIG` names). The install is read through
  the `.pc` files vcpkg writes.

## What happens

1. The first build runs `vcpkg install --classic` (so a `vcpkg.json` in or above
   the project does not matter) with the folders it writes under `.nour/vcpkg/`:
   the install, build trees and packages under `<key>/`, and its downloads, which
   hold vcpkg's own tools and are large, in one folder shared by every key. Its
   binary cache is off, so nothing lands in your home directory. Build trees and
   packages are cleaned after each build; only `<key>/installed/` is kept.
2. Nour asks pkg-config, using only that install's `.pc` files, for the module
   that stands for the package: the one named like it, else the only module whose
   name holds the package's or is held by it (`curl` installs `libcurl`, `libuv`
   installs `libuv-static`, `freetype` installs `freetype2`, `libjpeg-turbo`
   installs `libjpeg`). Name it with `.pc` when that is not one module. Its compile flags reach your compiles, and its link
   flags your link, with the package's own dependencies in the order its `.pc`
   files give: `libpng` links `libpng16.a` and `libz.a`. `PKG_CONFIG_PATH` and
   `PKG_CONFIG_SYSROOT_DIR` are ignored for this, so a library of yours cannot
   stand in for the install's.
3. The next build runs nothing. A different `.features`, host, `VCPKG_ROOT` or
   `VCPKG_DEFAULT_TRIPLET`, or a new commit in your vcpkg checkout, installs again
   under another key. The profile and compiler do not: vcpkg is told of neither.
   A failed pkg-config lookup (a wrong `.pc`) does not cost the install again.

## Fields

- `.features`: optional parts of the package, as in `vcpkg install curl[ssl]`.
- `.pc`: the pkg-config module, when Nour cannot tell which one stands for the package.
- `.defines`, `.ldflags` and the like stay on the Library, as for `cmake()`.
- `.sources`, `.mods`, `.includes`, `.import` and `.from` are errors: vcpkg decides
  what is installed.

## Limits

- A Toolchain needs a `.target` vcpkg has a triplet for: Linux, macOS or Windows (MinGW) on
  x86, x64, arm, arm64, riscv32, riscv64, ppc64le or s390x. Bare metal, Android, iOS and
  WebAssembly stop the build, naming the Library and the target.
- No version pinning: you get what your vcpkg offers.
- A package that installs no `.pc` file at all (lua) is linked from its `include/` and
  `lib/*.a` files: the first library is the Library's own, the rest are linked after it.
  One that installs modules, none of which fits, fails and lists them.
- Static libraries only.

`nour gc` removes installs no build uses. `nour clean` removes them with `.nour/`.

## Building for another machine

`nour build --toolchain intel` builds a vcpkg Library for that Toolchain:

```c
Toolchain intel = { .cc = "clang", .target = "x86_64-apple-darwin" };
Library png = vcpkg("libpng");
```

Nour writes a triplet for the target into the install's folder, `.nour/vcpkg/<key>/triplets/nour.cmake`,
and gives it to vcpkg with `--overlay-triplets` and `--triplet=nour`:

- The CPU comes from `.target`, the system from what Nour already works out for the Toolchain.
- The Toolchain's compiler, archiver, sysroot and flags reach vcpkg's build through the same CMake toolchain
  file `cmake()` uses, as `VCPKG_CHAINLOAD_TOOLCHAIN_FILE`.
- Libraries are static, as without a Toolchain.
- Each Toolchain has its own install, so a native build and a cross build do not touch each other.
  `nour clean --toolchain intel` removes that Toolchain's `cmake()` and `vcpkg()` installs.

Checked on an arm64 Mac with `x86_64-apple-darwin`: libpng and its program are x86_64 (`lipo -info`),
and the program runs under Rosetta. A Linux or Windows target needs its sysroot and linker, as in `toolchains.md`.
