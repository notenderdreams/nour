# Add dependencies

Choose the declaration that matches where the library comes from.

| Where it lives | Use |
| --- | --- |
| Your source tree, including vendored code | [A Library with `.sources`](#local-sources-and-prebuilt-files) |
| A library file you already have | [A Library with `.path`](#local-sources-and-prebuilt-files) |
| The host's package manager | [`.system` and pkg-config](#system-libraries) |
| A Git repository with C sources | [`Git` and `.from`](#from-a-git) |
| A Git repository with a Nour manifest | [`import()` or `nour add`](#import-a-nour-library) |
| A Git repository that installs with CMake | [`cmake()`](#from-cmake) |
| The vcpkg package collection | [`vcpkg()`](#from-vcpkg) |

Add a [Library](manifest.md#library) to a consumer's `.deps` to link it.
Its public includes and defines reach that consumer and those that depend
on it. For example, with a `Library zlib_lib` already declared:

```nour
Executable app = {
	.root = "src/main.c",
	.deps = { &zlib_lib },
};

Project demo = { .targets = { &app } };
```

## Local sources and prebuilt files

Point `.sources` at code in your tree. Use `.public_includes` for directories
consumers need. Omit `.sources` for a header-only library.

```nour
Library mathlib = {
	.sources         = { "vendor/math/*.c" },
	.public_includes = { "vendor/math/include" },
};

Library blas = {
	.path            = "vendor/blas/libblas.a",
	.public_includes = { "vendor/blas/include" },
};
```

Use `.type = SHARED` for a prebuilt shared library. The default type is
`STATIC`.

## System libraries

Use `.system` on a target to ask `pkg-config` for an installed library's
compiler and linker flags. Install the library's development package and
put `pkg-config` on PATH. The name is the pkg-config module name.

```nour
Executable app = {
	.root = "src/main.c",
	.system = { "zlib >= 1.2" },
};
```

## From a Git

Declare the repository and a tag, branch or full commit ID. A Library with
`.from` resolves sources, includes and prebuilt paths inside that checkout.

```nour
Git cjson = github("DaveGamble/cJSON", "v1.7.18");

Library json = {
	.from            = &cjson,
	.sources         = { "cJSON.c" },
	.public_includes = { "." },
};
```

Use `git("https://example.com/owner/repo.git", "rev")` for other hosts.
Nour needs the `git` command and fetches each used Git once.

### Pin and update Git dependencies

The first build writes each resolved commit to `nour.lock`. Commit that file
so a fresh checkout builds with the same revisions. Run `nour update` to
move the pins, or `nour update cjson` for one Git. Editing a Git URL or
revision causes the next build to resolve that entry again. `nour clean`
removes the local checkouts and preserves the lockfile.

## Import a Nour library

Use `import()` when the dependency's `project.nour` exports a Library.
The first argument names the Git and the second names the export:

```nour
Git foo = github("owner/foo", "v1.0");
Library core = import(foo, "core");
```

A library author can use `Project.exports` to choose which libraries users
can import. By default all libraries in `.targets` are exported.

You can also run `nour add owner/foo core --rev v1.0` to generate the
declarations in `dependency.nour`. Add the resulting library to your
target's `.deps`. Without `--rev`, Nour picks the highest version tag or
the default branch. Edit the existing Git declaration to change its rev.

Nour compiles and runs the imported manifest on your machine, so import
manifests you trust. Imported libraries keep their original project
metadata and bring their own dependencies. Those Git revisions are pinned
in `nour.lock` as well. If two imports ask for different revisions of the
same repository, declare that repository in your own manifest to choose
the revision for both. Use `.from` with `.sources` when all you need is to
compile files from the checkout. Imported libraries with build actions
are currently unsupported.

## From CMake

Install `cmake`. The upstream CMake project must install its library and
headers. Give `cmake()` the Git and the base name of the installed library,
such as `"z"` for `libz.a`.

```nour
Git zlib = github("madler/zlib", "v1.3.1");

Library zlib_lib = cmake(zlib, "z",
	.options = { "-DZLIB_BUILD_EXAMPLES=OFF" },
);
```

Add the library to the consumer's `.deps`.
Nour pins the Git revision, builds and installs the library on the first
build, and reuses the install for the same inputs. `.options` adds configure
arguments. Use `.type = SHARED` if you want a shared library and the
upstream project installs one.

For a cross-build, Nour writes a CMake toolchain file from the selected
[Toolchain](toolchains.md).

## From vcpkg

Install `vcpkg` and `pkg-config` and put them on PATH.

```nour
Library png = vcpkg("libpng");
```

Add the library to the consumer's `.deps`.
Nour installs a static library and its dependencies under `.nour/vcpkg/`.
The version comes from your vcpkg checkout. Use `.features` to enable package
features or `.pc` to select the pkg-config module when it is ambiguous.

Cross-builds need a [Toolchain](toolchains.md) whose target maps to a
supported vcpkg triplet. Use `nour gc` to remove CMake or vcpkg installs
that no build uses.
