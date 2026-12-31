# CLI

Every `nour` command. Click one to see it run.

<!-- terminal -->
| Command | Alias | Does |
| --- | --- | --- |
| `nour new` | `n` | Create a new project directory |
| `nour init` | `i` | Initialize the current directory as a project |
| `nour build` | `b` | Compile the project |
| `nour run` | `r` | Build and run the executable |
| `nour test` | `t` | Build and run the tests |
| `nour clean` | | Remove build artifacts and the build directory |
| `nour gc` | | Remove unused build cache entries |
| `nour lsp` | | Run the language server for manifests |
| `nour actions` | | List the project's actions |
| `nour update` | | Move `nour.lock` to the newest commits |
| `nour add` | | Import a Library from a repository into `dependency.nour` |
| `nour <action>` | | Run an action of the manifest |

## Every command

| Flag | Meaning |
| --- | --- |
| `-C, --dir <path>` | Project directory (default: the current one). Not on `new`, `init` or `lsp`. |
| `-h, --help` | Show help for the command. |
| `-V, --version` | Print the version. |

## Build flags

These apply to `build` and `run`.

| Flag | Meaning |
| --- | --- |
| `-t, --target <name>` | Build one target |
| `-p, --profile <name>` | Build profile |
| `-r, --release` | Same as `--profile release` |
| `-j, --jobs <n>` | Compiles at once (default: every CPU). See [Build and run](build-and-run.md#rebuilds-and-parallel-jobs) |
| `-k, --keep-going` | After a compile error, keep compiling so every error shows |
| `--toolchain <name>` | Build for a declared [Toolchain](toolchains.md) |

## Test flags

`nour test [name]` takes `-C`, `-p`, `-r`, `-j`, `-k` and `--toolchain` like a build, and these.
`name` runs one Test. Arguments after `--` go to the test binaries. See [Testing](testing.md).

| Flag | Meaning |
| --- | --- |
| `-f, --filter <glob>` | Cases whose `suite.name` matches. Globs are separated by `:` |
| `--failed` | Only the cases that failed or crashed last time |
| `--list` | Name the cases, run nothing |
| `--fail-fast` | Start no new file after one fails |
| `-v, --verbose` | Also list every case that ran, passing ones too |

```sh
nour test -f 'example.*'  # cases whose suite.name matches
nour test --failed        # what broke last time
nour test --list          # name the cases, run nothing
nour test --fail-fast     # stop after the first failing file
```

Exit codes: `0` all passed, `1` a case failed or crashed, `2` the tests could not be built.

## Other flags

| Command | Flag | Meaning |
| --- | --- | --- |
| `nour clean` | `--toolchain <name>` | Remove only that Toolchain's builds, including its `cmake()` and `vcpkg()` installs |
| `nour add <repo> [library...]` | `--rev <rev>` | Tag, branch or commit to use. Without it: the highest version tag, or the default branch |
| `nour update [name]` | | Move `nour.lock` for every Git, or for the one named |
| `nour <action>` | `-p, --profile <name>` | Profile the action runs under. Runs the action whatever its `only` says |

## Related

- `nour gc` removes cache entries and `cmake()` / `vcpkg()` installs that no build uses:
  [Clean your build](build-and-run.md#clean-your-build).
- `nour lsp` serves manifests to editors: [Editor support](editors.md).
- `nour add` and `nour update` manage [Git dependencies](dependencies.md).
