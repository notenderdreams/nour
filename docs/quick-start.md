# Your first project

With [Nour on your PATH](installation.md), open a terminal in the directory
where you want to create `calc/`.

## Create, run and test

```sh
nour new calc
cd calc
nour run
nour test -v
```

The program prints `Hello, calc!` and the test runner reports a pass for
`example.adds`. The `-v` flag shows the name of each passing test.
Nour writes the executable to `build/debug/calc`.

If you already have a directory with C sources, run `nour init` inside it
to create `project.nour`.

## Explore the generated files

| File | What to look for |
| --- | --- |
| `project.nour` | The `Executable calc` declaration points to `src/main.c`. The Project lists `&calc` in `.targets`. |
| `src/main.c` | The `main` function prints the greeting. |
| `tests/example.c` | The `example.adds` test checks that `1 + 1` equals `2`. |

Change the greeting in `src/main.c`, save it and run `nour run` again.
Nour rebuilds the program and prints your new greeting.

Next, [build and run](build-and-run.md) with different profiles or
[run selected tests](testing.md#run-tests).
