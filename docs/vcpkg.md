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

1. The first build runs `vcpkg install` with every folder it writes (install,
   build trees, packages, downloads) under `.nour/vcpkg/<key>/`, and its binary
   cache off, so nothing lands in your home directory.
2. Nour asks pkg-config, using only that install's `.pc` files, for the module
   named like the package. Its compile flags reach your compiles, and its link
   flags your link, with the package's own dependencies in the order its `.pc`
   files give: `libpng` links `libpng16.a` and `libz.a`.
3. The next build runs nothing. A different `.features`, profile, compiler or
   host installs again under another key.

## Fields

- `.features`: optional parts of the package, as in `vcpkg install curl[ssl]`.
- `.pc`: the pkg-config module, when it is not the package's name.
- `.defines`, `.ldflags` and the like stay on the Library, as for `cmake()`.
- `.sources`, `.mods`, `.includes`, `.import` and `.from` are errors: vcpkg decides
  what is installed.

## Limits

- `--toolchain` with a vcpkg Library stops the build. Cross builds are not done yet.
- No version pinning: you get what your vcpkg offers.
- A package with no `.pc` file fails, listing the modules that were installed.
- Static libraries only.

`nour gc` removes installs no build uses. `nour clean` removes them with `.nour/`.
