# Nour

<p align="center"><img src="assets/logo.svg" alt="Nour" width="560"></p>
<p align="center">A fast, zero-dependency C build system. You describe your project in C.</p>
<p align="center"><strong><a href="https://nour.enderdreams.me">Docs</a></strong> · <a href="https://github.com/notenderdreams/nour/releases/latest">Releases</a></p>

Nour describes your project's executables, libraries and tests in `project.nour`
using C declarations, then invokes your C compiler for you. No build scripts
per source file, no external dependencies.

## Install

```sh
curl -fsSL https://nour.enderdreams.me/install.sh | sh
```

The installer puts Nour in `~/.nour/bin` and sets up PATH. Nour runs on macOS
arm64 and Linux x86_64/arm64; you still need a C compiler to build your
projects. See the [installation guide](docs/installation.md) for manual
installs and building from source.

## Your first project

```sh
nour new calc
cd calc
nour run
nour test -v
```

You can also run `nour init` inside an existing C directory. A project manifest
looks like this:

```nour
Executable app = {
	.root = "src/main.c",
};

Project demo = {
	.version = "0.1.0",
	.targets = { &app },
};
```

Then use `nour build`, `nour run`, and `nour test`. See the
[quick start](docs/quick-start.md) for a guided walkthrough.

## Features

- Incremental rebuilds with content-based caching — only rebuilds what changed.
- Parallel builds with job scheduling.
- Project manifest written in C syntax (`Executable`, `Library`, `Test`, `Action`).
- Dependencies from git or local paths.
- Built-in C testing framework (`<nour/test.h>`) with automatic discovery under `tests/`.
- Actions for code generation and header steps.
- Cross-compilation toolchains and editor integration (LSP).
- Zero dependencies: single binary, system C compiler only.

## Documentation

Full guides and reference live at **<https://nour.enderdreams.me>**; the source
is in [`docs/`](docs/) and the site is built by
[nour-docs](https://github.com/notenderdreams/nour-docs).

Highlights:

| Topic | Docs |
| --- | --- |
| Install | [installation.md](docs/installation.md) |
| First project | [quick-start.md](docs/quick-start.md) |
| Manifest and CLI reference | [manifest.md](docs/manifest.md), [cli.md](docs/cli.md) |
| Dependencies | [dependencies.md](docs/dependencies.md) |
| Testing | [testing.md](docs/testing.md) |
| Actions | [actions.md](docs/actions.md) |
| Cross-compiling | [toolchains.md](docs/toolchains.md) |
| Internals | [incremental-rebuilds.md](docs/incremental-rebuilds.md), [parallel-builds.md](docs/parallel-builds.md) |

## Build from source

Requirements: C11 compiler, `make`, `xxd`, and `git`.

```sh
git clone --depth 1 https://github.com/notenderdreams/nour.git
cd nour
make        # bootstraps bin/nour with the system compiler
make self   # Nour builds itself with Nour
make test   # runs the test suite
```

Add `bin/` from the checkout to your PATH to use `nour`:

```sh
export PATH="$PWD/bin:$PATH"
nour --version
```

## Project layout

| Path | What |
| --- | --- |
| `nour-core/` | Core build engine, parser, caching, scheduler, toolchains, test runner |
| `nour-cli/` | Command-line interface |
| `nour-lsp/` | Language server for editors |
| `include/` | Shipped headers (`nour.h`, `nour/test.h`) |
| `installer/` | Release installer scripts |
| `docs/` | Documentation source |
| `tests/` | C test suites and fixtures |

## License

Nour is licensed under the [MIT License](LICENSE). Vendored BLAKE3 is covered by
its [own license](third_party/blake3/LICENSE).
