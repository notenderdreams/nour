# Library

A `Library` is code that other targets link: your own sources, a prebuilt file, or code
that [comes from elsewhere](dependencies.md). An `Executable` or another Library names it in
`.deps`.

```c
Library mathlib = {
	.type            = STATIC,
	.sources         = { "math/*.c" },
	.public_includes = { "math" },
	.public_defines  = { "MATH_LIB=1" },
};

Executable app = {
	.root = "main.c",
	.deps = { &mathlib },
};

Project p = { .targets = { &app } };
```

Nour follows `.deps` through the entire chain and builds each shared dependency once.
List a library in `Project.targets` when you want to build it on its own or
export it for other projects to import.

## Kinds

| Kind | What sets it |
| --- | --- |
| Built from sources | `.sources` |
| Header-only | no `.sources`: it builds nothing and passes its includes and defines on |
| Prebuilt | `.path`: a `.a`, `.so`, `.so.<version>` or `.dylib`, used instead of building |
| From a Git's files | `.from` with `.sources` |
| Imported | `import(git, "name")`: the Library a repository's own manifest exports |
| CMake | `cmake(git, "name")` |
| vcpkg | `vcpkg("package")` |

The last four are described in [Dependencies](dependencies.md).

## Fields

| Field | Meaning |
| --- | --- |
| `.type` | `STATIC` (default) or `SHARED`. |
| `.sources` | Source files to compile. Globs such as `"src/*.c"` match many. |
| `.includes` | Include directories for this Library's own sources. |
| `.public_includes` | Include directories also given to every target that depends on it. |
| `.defines` | Preprocessor definitions, such as `"NAME"` or `"NAME=value"`. |
| `.public_defines` | Definitions also given to every target that depends on it. |
| `.mods` | [Modules](module.md) compiled in. |
| `.deps` | Libraries this one depends on. |
| `.std` | The C standard of its `.c` sources. Defaults to the Project's: [C standard](c-standard.md). |
| `.cflags` | Extra compiler flags. |
| `.ldflags` | Extra linker flags. |
| `.system` | pkg-config modules, such as `"zlib >= 1.2"`. |
| `.before`, `.after` | [Actions](manifest.md#action) run before it builds, and after it links. |
| `.path` | A prebuilt file to use instead of building. |
| `.from` | The [Git](dependencies.md#from-a-git) its sources, includes and path are relative to. |
| `.import` | The export of `.from`'s own `project.nour` this stands for. Set by `import()`. |

## Public and private

A plain field applies to the Library alone. A `public_` field also applies to everything that
depends on it, through `.deps`, however far down.

```c
Library vec = {
	.sources         = { "vec/*.c" },
	.includes        = { "vec/internal" },  // only vec's own files see this
	.public_includes = { "vec/include" },   // vec's users see this too
};
```

## Static and shared

```c
Library plugin = { .type = SHARED, .sources = { "plugin/*.c" } };
```

`STATIC` builds an archive (`.a`) that the program links in. `SHARED` builds a `.so` or `.dylib`.
