# C standard

`.std` names the C standard that `.c` sources are compiled as.

```c
Library parser = {
	.sources = { "parser/*.c" },
	.std     = "gnu11",
};

Executable app = {
	.sources = { "src/*.c" },
	.deps    = { &parser },
};

Project p = {
	.std     = "c17", // every target that does not set its own
	.targets = { &parser, &app },
};
```

It is passed to the compiler as `-std=<value>`, so any value your compiler knows
works: `c99`, `c11`, `c17`, `c23`, `gnu11` and so on. Unset, the compiler uses
its own default.

- `Project`, `Executable`, `Library` and `Test` take it. A target's value wins over
  the Project's.
- A dependency uses its own value or the Project's, never its dependent's.
- A `Test` compiles the sources of the executables it tests, so with no value of
  its own it takes theirs, then the Project's.
- Only `.c` files get it. C++ and assembly sources are compiled as before.
- A `-std=` in `.cflags` comes later on the command line, so it wins.

The `c` standards hide POSIX functions on Linux. Use the matching `gnu` one, or
define `_POSIX_C_SOURCE`, if your code needs them.
