# Organize your project

Start with one executable. Introduce a library when code needs a reusable
interface or its own build settings. Use a module when you only need to
group sources compiled as part of another target.

## Choose a building block

| Declaration | Use it for | Connect it with |
| --- | --- | --- |
| `Executable` | A program with a `main` function | `Project.targets` |
| `Library` | Code with its own linked output, flags or dependencies | A consumer's `.deps` |
| `Module` | Sources compiled using each consumer's settings | A consumer's `.mods` |
| `Test` | Test files with their own runners | Discovered separately from `Project.targets` |

## Separate the app from its library

Suppose `src/main.c` calls functions declared in `lib/calc.h` and defined in
`lib/calc.c`. Give the arithmetic code its own library in `project.nour`.

```nour
Library arithmetic = {
	.sources         = { "lib/*.c" },
	.public_includes = { "lib" },
};

Executable calc = {
	.root = "src/main.c",
	.deps = { &arithmetic },
};

Project calc_project = {
	.targets = { &calc },
};
```

`nour build` builds the library and the app. The app gets the library's
public include directory through `.deps`, so it can include `"calc.h"`.
Keep `main` in `.root`; a Test that depends on an executable compiles its
other sources without that entry point.

### Public and private settings

- Use `.includes` for headers only the library's own sources need.
- Use `.public_includes` for headers its consumers need too.
- Use `.defines` for private preprocessor definitions and `.public_defines`
  for definitions consumers must share.

Public settings propagate through the library dependency chain. Consumers
should not have to repeat a library's public include paths.

## Group sources with a module

For helpers that should compile with each consumer's flags:

```nour
Module helpers = {
	.sources  = { "common/*.c" },
	.includes = { "common" },
};

Executable app = {
	.root = "src/main.c",
	.mods = { &helpers },
};

Project demo = {
	.targets = { &app },
};
```

A Module has no separate library output and does not belong in
`Project.targets`. Its sources and include directories become part of each
target that uses it. Choose a Library instead if the code needs its own
compiler flags, dependencies or a static/shared library output.

## Split a larger manifest

Use `#include` to keep declarations near the code they describe:

```nour
#include "lib/targets.nour"

Executable calc = {
	.root = "src/main.c",
	.deps = { &arithmetic },
};

Project calc_project = {
	.targets = { &calc },
};
```

Save this as `lib/targets.nour`:

```nour
Library arithmetic = {
	.sources         = { "*.c" },
	.public_includes = { "." },
};
```

Source and include paths in an included file are relative to that file's
directory. The `"*.c"` pattern above therefore selects `lib/*.c`, and `"."`
exposes the `lib/` headers. Adjust these paths when moving declarations out
of the root manifest.

For the complete field lists, see the [Manifest reference](manifest.md).
Continue with [Add dependencies](dependencies.md) for external libraries or
[Testing](testing.md) to test your targets.
