# Executable

An `Executable` is a program: its sources compiled and linked with its dependencies.
`nour build` builds it, and `nour run` builds and runs it.

```c
Executable app = {
	.root   = "src/main.c",
	.sources = { "src/*.c" },
	.deps   = { &mathlib },
	.system = { "zlib >= 1.2" }, // pkg-config modules
};

Project p = { .targets = { &mathlib, &app } };
```

## Fields

| Field | Meaning |
| --- | --- |
| `.root` | The file with `main()`. Defaults to `src/main.c`, then `main.c`. |
| `.sources` | Source files to compile. Globs such as `"src/*.c"` match many. |
| `.includes` | Include directories for its sources. |
| `.defines` | Preprocessor definitions, such as `"NAME"` or `"NAME=value"`. |
| `.mods` | [Modules](module.md) compiled in. |
| `.deps` | [Libraries](library.md) to link. |
| `.std` | The C standard of its `.c` sources. Defaults to the Project's: [C standard](c-standard.md). |
| `.cflags` | Extra compiler flags. |
| `.ldflags` | Extra linker flags. |
| `.system` | pkg-config modules, such as `"zlib >= 1.2"`. |
| `.before` | [Actions](manifest.md#action) run before it builds. |
| `.after` | Actions run after it links. |

## Why `.root` is separate

`.root` holds `main()`. Keeping it apart from `.sources` lets a [Test](testing.md) compile the
rest of an Executable's code without its `main`, so tests can call the program's functions.

## Running

```sh
nour run                 # build and run
nour run -t app          # a named target
nour run -r              # the release profile
```

Where the program lands: `<build_dir>/<profile>/<name>`, or
`<build_dir>/<toolchain>/<profile>/<name>` with `--toolchain`.
