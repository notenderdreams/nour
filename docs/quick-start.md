# Quick start

From an empty folder to a running program.

<div class="steps">

### Create a project

```sh
nour new hello
cd hello
```

Use `nour init` to set up the current directory instead.

### Look at the manifest

`project.nour`:

```nour
Executable hello = {
    .root     = "src/main.c",
    .sources  = { "src/*.c" },
    .includes = { "include" },
    .cflags   = { "-O2", "-Wall" },
};

Project hello_project = {
    .version   = "0.1.0",
    .build_dir = "build",
    .targets   = { &hello },
};
```

### Build and run

```sh
nour run
```

```text
nour build  hello_project 0.1.0 · debug · 10 jobs

  ok        hello            1 compiled, 0 reused, linked (0.1s)
Hello, hello!
```

The program is written to `build/debug/`. Add `-r` for the release profile.

</div>
