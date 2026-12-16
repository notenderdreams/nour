# Introduction

A fast, zero-dependency C build system. You describe your project in C.

<div class="demo">

```terminal
$ nour run
nour build  hello_project 0.1.0 · debug · 10 jobs

  ok        hello            1 compiled, 0 reused, linked (0.1s)
Hello, hello!
```

</div>

Nour reads `project.nour`, a manifest written with C declarations, then compiles, links, tests and caches your project.

```nour
Executable app = {
	.root    = "src/main.c",
	.sources = { "src/*.c" },
	.cflags  = { "-O2", "-Wall" },
};

Project demo = {
	.version = "0.1.0",
	.targets = { &app },
};
```

## What you get

<div class="cards">

- **Incremental rebuilds** Only what changed is compiled again. [Incremental rebuilds](incremental-rebuilds.md)
- **Tests built in** `nour test` builds and runs each test file. [Testing](testing.md)
- **Dependencies** From Git, CMake or vcpkg, pinned in `nour.lock`. [Dependencies](dependencies.md)
- **Cross builds** Declare a `Toolchain` and pass `--toolchain`. [Toolchains](toolchains.md)
- **Editor support** `nour lsp` ships in the binary. [Editor support](editors.md)

</div>

## Next

[Install Nour](installation.md), then follow the [Quick start](quick-start.md).
