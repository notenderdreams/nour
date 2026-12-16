# Module

A `Module` is a group of sources and include directories shared by several targets. A target
lists it in `.mods` and gets everything in it compiled in.

```c
Module test_support = {
	.sources  = { "tests/support.c" },
	.includes = { "tests" },
};

Executable app = {
	.sources = { "src/*.c" },
	.mods    = { &test_support },
};
```

## Fields

| Field | Meaning |
| --- | --- |
| `.sources` | Source files to compile. Globs such as `"src/*.c"` match many. |
| `.includes` | Include directories, given to every target that uses the Module. |
| `.mods` | Further Modules compiled in with this one. |

## Module or Library?

| | Module | Library |
| --- | --- | --- |
| Built as | sources added to each target that lists it | its own archive or shared file |
| Has `.deps` | no | yes |
| Has `.public_includes` | no: `.includes` already reaches users | yes |
| Use it for | a few shared files, test helpers | code with its own boundary |

A Module is the lighter choice: it has no archive and no dependencies of its own. Reach for a
Library when the code has its own flags, dependencies or public headers.

A [Test](testing.md) takes Modules in `.mods` the same way, which is how test helpers reach every
test binary.
