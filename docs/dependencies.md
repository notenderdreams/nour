# Dependencies

A target depends on `Library` declarations. A Library can come from several places. Pick by where the code lives and how it builds. The fields of a Library itself are on its [own page](library.md).

| Source | Declare it with | Use it when |
| --- | --- | --- |
| Your project | `.sources` | The code is yours. |
| A prebuilt file | `.path` | You already have the `.a`, `.so` or `.dylib`. |
| A Git, from its files | `.from` and `.sources` | A plain C repository with no manifest. |
| A Git, from its manifest | `import()` | The repository has a `project.nour` that exports Libraries. |
| A Git, built by CMake | `cmake()` | The repository builds with CMake. |
| A vcpkg package | `vcpkg()` | vcpkg already ships it. |

## Using one

Every kind is used the same way:

```c
Executable app = {
	.root = "main.c",
	.deps = { &png, &greet, &core },
};

Project P = { .targets = { &png, &greet, &app } };
```

`public_includes` and `public_defines` reach every target that depends on the Library.

## Your own

Sources in your project, or a prebuilt file:

```c
Library mathlib = {
	.type            = STATIC,
	.sources         = { "math/*.c" },
	.public_includes = { "math" },
};

Library blas = { .path = "vendor/libblas.a" };
```

See [Library](library.md) for every field.

## From a Git

A manifest names a git repository with `Git`, and a `Library` builds from it
with `.from`. Nour fetches the repository and pins the exact commit in
`nour.lock`.

### Declaring one

```c
Git fmt = github("fmtlib/fmt", "11.0.2");          // owner/repo on GitHub
Git foo = git("https://gitlab.com/x/foo.git", "main"); // any url git can fetch

Library fmt_lib = {
	.from            = &fmt,
	.sources         = { "src/*.cc" },  // relative to the fetched repository
	.public_includes = { "include" },
};

Executable app = {
	.sources = { "src/*.c" },
	.deps    = { &fmt_lib },
};
```

- The second argument is a tag, branch or full 40-character commit. An
  abbreviated commit cannot be fetched.
- The url and rev may not contain whitespace or start with `-`.
- `.sources`, `.includes`, `.public_includes` and `.path` of a Library with
  `.from` are relative to the repository. Absolute paths stay as written.
- Several Libraries may build from one Git. It is fetched once.
- A Git may be declared below the Library that uses it.

### Importing from a repository's own manifest

When the repository has a `project.nour`, import a Library from it instead of
listing its files:

```c
Git foo = github("x/foo", "v1.0");

Library core = import(foo, "core"); // the Library `core` that foo exports
// `nour(foo, "core")` is the same call, named for the build system beside `cmake()`.

Executable app = {
	.sources = { "src/*.c" },
	.deps    = { &core },
};

Project app_project = { .targets = { &app } }; // an import need not be listed
```

The author says what is public:

```c
Project foo = {
	.targets = { &core, &simd, &bench_helper },
	.exports = { &core, &simd }, // without .exports, every Library in .targets
};
```

- The name you declare (`core` above) is yours. It names the output file, and an
  import takes no other fields.
- What the export depends on comes along, named after the Git: `foo_util`.
- Their sources, Modules, includes, defines, flags, standard and system
  libraries apply. So does `<nour/config.h>` with their name and version.
- Your compiler, profile and toolchain apply. Their Tests, Executables,
  profiles and toolchains are ignored.
- Their manifest is compiled and run on your machine. `.from` with `.sources`
  runs none of it.

#### Their dependencies

A repository's own Gits are fetched too, and pinned in `nour.lock` as
`<parent>/<name>`. One that several need has a single line, under whichever asked
first, and `nour update` of that parent moves it.

- There is one copy per url (a trailing `/` or `.git` is ignored).
- Revs are compared as written. Two different ones stop the build. Declare a
  `Git` for that url in your manifest and everyone uses yours.
- `nour update` drops these lines for the Gits it moves; the next build fetches
  them at their rev again.

### `nour add`

```sh
nour add x/foo               # owner/name is a GitHub repository
nour add x/foo core simd     # which Libraries, when it exports several
nour add x/foo --rev v1.0    # a tag, branch or commit
nour add https://gitlab.com/x/foo.git core
```

It appends the `Git` and `import()` lines to `dependency.nour`, and the first
time adds `#include "dependency.nour"` to `project.nour`. You write `.deps`.

- Without `--rev` it takes the highest version tag, or the default branch. A
  repository you already declare, or that `nour.lock` holds because another
  repository needs it, keeps its rev.
- What is declared already, in any file, is not added again. `nour add` never
  changes a version: edit the `Git` line for that.
- A name your manifest uses is prefixed, as in `foo_core`.
- The build that follows uses what `nour add` fetched, as does adding an export
  after it listed them.
- A repository without `project.nour` gets a printed starter instead.
- If the manifest would not compile, both files are left as they were.

### What a build does

Before anything compiles, each Git a planned Library uses is checked out under
`.nour/deps/<name>/`. The fetch is shallow and needs the `git` program.

On a terminal each running fetch shows its phase, percent, size and speed, with
a tree when there are several; after 10 seconds without data it says so and
shows the url. When they are done, each leaves a line:

```
  ✓ fetch raylib  6.2                     48.6 MiB                25.9s
```

Piped, as in CI, a fetch prints a line when it starts and one when it ends. If
git has to ask for a password or about a host key, the view comes down first so
the question stays readable.

- **First build:** fetches the rev and writes `<name> <url> <rev> <commit>` to
  `nour.lock`. Commit this file.
- **Later builds:** check out the locked commit, so every machine builds the
  same code. A checkout already at that commit uses no network.
- **Changed url or rev in the manifest:** that Git is fetched again and its
  lock line rewritten. No `nour update` is needed.
- **Removed Git:** its lock line is dropped.

Fetched sources are cached like your own: a new commit recompiles only the files
that changed.

### Commands

| Command | Does |
|---|---|
| `nour update` | Fetches every Git at its rev again and moves `nour.lock` to the commits found. |
| `nour update <name>` | The same for one Git. |
| `nour clean` | Also removes `.nour/deps/`, and says how much space that freed. `nour.lock` stays, so the next build fetches the same commits. |

### Not yet

- Archive URLs with checksums.
- Actions in an imported Library (an error).
- Relative paths inside an imported Library's `cflags` or `ldflags` are not
  rewritten into the checkout.
- `.from` on Executable, Test or Module, and `.mods` on a Library with `.from`
  (an error).
- Locked commits are fetched by hash, which a server must allow. GitHub,
  GitLab and any server speaking git's protocol v2 do; an old or dumb-HTTP
  server may not.
- `nour update` and a build in the same project at once can both replace a
  checkout.
- A `.from` Library declared in an included `.nour` file in a subdirectory: the
  preprocessor rewrites its paths to that subdirectory first.

## From CMake
A Library can be built by CMake from a [Git](#from-a-git). Nour configures,
builds and installs it under `.nour/cmake/`, then links the install like a prebuilt
library.

```c
Git greet_git = github("x/greet", "v1.0");

Library greet = cmake(greet_git, "greet");

Executable app = {
	.root = "main.c",
	.deps = { &greet },
};

Project P = { .targets = { &greet, &app } };
```

The second argument is the library's name in the install: `"greet"` stands for
`libgreet.a`, or for `libgreet.so` / `libgreet.dylib` when the Library is `SHARED`.
List the Library in `.targets`: only the targets are built, and so only their
CMake builds run.

### What you need

- `cmake` on `PATH`.
- The project must `install()` its library and headers. Nour links what the install
  holds and adds its `include/` to your compiles.

### What happens

1. The Git is checked out like any other, and pinned in `nour.lock`.
2. The first build runs `cmake` to configure, build and install, with:
   - `-DCMAKE_BUILD_TYPE=Release` for `--release`, else `Debug`
   - `-DBUILD_SHARED_LIBS=ON` for a `SHARED` Library, else `OFF`
   - your compiler as `CMAKE_C_COMPILER`, or a generated toolchain file under
     `--toolchain`
3. The next build runs nothing: the install is kept under a key made from the commit,
   the options, the type and the build settings. A change to any of them builds again
   under another key.

The build step gets `--parallel <n>` from `-j`. See [Parallel builds](parallel-builds.md).

While it runs, a terminal shows the phase (configure, build, install) and CMake's own
progress. If a step fails, the error carries its output. A name that matches no
installed file lists what the install does hold.

### Fields

- `.options`: arguments for the configure step, such as `-DGREET_LOUD=ON`. They come
  last, so they override Nour's.
- `.type`: `STATIC` (default) or `SHARED`.
- `.defines`, `.ldflags` and the like stay on the Library and apply to its users.
- `.sources`, `.includes` and `.import` are errors: CMake decides what is built.

```c
Library greet = cmake(greet_git, "greet",
	.options = { "-DGREET_LOUD=ON", "-DGREET_TESTS=OFF" },
);
```

### Toolchains

`nour build --toolchain arm` builds the Library for that [Toolchain](toolchains.md):
Nour writes a CMake toolchain file with its compiler, archiver, target, sysroot and flags.
`nour clean --toolchain arm` removes that Toolchain's installs.

### Cleaning

`nour gc` removes installs that no build uses any more.

## From vcpkg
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

### What you need

- `vcpkg` on `PATH`. Nour does not fetch or build it. It sets `VCPKG_ROOT` to the
  folder the program lives in, unless you have set it.
- `pkg-config` (or the program `PKG_CONFIG` names). The install is read through
  the `.pc` files vcpkg writes.

### What happens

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

### Fields

- `.features`: optional parts of the package, as in `vcpkg install curl[ssl]`.
- `.pc`: the pkg-config module, when Nour cannot tell which one stands for the package.
- `.defines`, `.ldflags` and the like stay on the Library, as for `cmake()`.
- `.sources`, `.mods`, `.includes`, `.import` and `.from` are errors: vcpkg decides
  what is installed.

### Limits

- A Toolchain needs a `.target` vcpkg has a triplet for: Linux, macOS or Windows (MinGW) on
  x86, x64, arm, arm64, riscv32, riscv64, ppc64le or s390x. Bare metal, Android, iOS and
  WebAssembly stop the build, naming the Library and the target.
- No version pinning: you get what your vcpkg offers.
- A package that installs no `.pc` file at all (lua) is linked from its `include/` and
  `lib/*.a` files: the first library is the Library's own, the rest are linked after it.
  One that installs modules, none of which fits, fails and lists them.
- Static libraries only.

`nour gc` removes installs no build uses. `nour clean` removes them with `.nour/`.

### Building for another machine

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
and the program runs under Rosetta. A Linux or Windows target needs its sysroot and linker, as in [Toolchains](toolchains.md).

## What they share

- **`nour.lock`** pins every Git by commit. Commit it. `nour update` moves it.
- **`.nour/`** holds the checkouts (`deps/`), CMake installs (`cmake/`) and vcpkg installs
  (`vcpkg/`). `nour clean` removes the checkouts, which the next build fetches again at the
  commits in `nour.lock`. `nour gc` removes CMake and vcpkg installs no build uses.
- **Toolchains** apply to all of them: `--toolchain <name>` builds each Library for that machine.
- **Parallel builds** use one `-j` for compiles, CMake's `--parallel` and test files. See
  [Parallel builds](parallel-builds.md).
