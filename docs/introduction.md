# Overview

Nour is a C build system. Describe your project's executables, libraries and
tests in `project.nour`, then use `nour build`, `nour run` and `nour test`.
Nour invokes your C compiler; you do not write a separate build script for
each source file.

## A project in a few lines

For a program whose `main` is in `src/main.c`:

```nour
Executable app = {
	.root = "src/main.c",
};

Project demo = {
	.version = "0.1.0",
	.targets = { &app },
};
```

Run `nour run` from the directory containing this manifest. Nour builds the
program and runs it. The default debug output is `build/debug/app`.

A manifest uses C declarations. An `Executable` builds a program, a `Library`
builds code other targets can link, and `Project.targets` selects what a
regular build produces. A target's `.deps` lists the libraries it needs.
Nour also discovers C tests under `tests/` when you do not declare a `Test`.

## Start here

1. [Install Nour](installation.md) and put it on your PATH.
2. [Build your first project](quick-start.md): create a program, run it and
   check the generated test.
3. [Build and run](build-and-run.md) your own targets with debug or release
   profiles.

## Find what you need

| You want to… | Read |
| --- | --- |
| Split an app into reusable pieces | [Organize your project](organize-your-project.md) |
| Use an existing library | [Add dependencies](dependencies.md) |
| Test your C code | [Testing](testing.md) |
| Generate a header or run a build step | [Actions](actions.md) |
| Build for another platform | [Cross-compile](toolchains.md) |
| Configure completion and diagnostics | [Set up your editor](editors.md) |
| Understand what rebuilds and why | [Incremental rebuilds and caching](incremental-rebuilds.md) |
| Understand job scheduling | [Parallel builds](parallel-builds.md) |

The guides explain how to complete a task. Use the [Manifest](manifest.md)
and [CLI](cli.md) references to look up fields and commands. [Testing](testing.md)
includes the complete C testing API alongside setup and usage.
