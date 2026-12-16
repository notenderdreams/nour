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

## Build flags

These apply to `build` and `run`.

| Flag | Meaning |
| --- | --- |
| `-C, --dir <path>` | Project directory |
| `-t, --target <name>` | Build one target |
| `-p, --profile <name>` | Build profile |
| `-r, --release` | Same as `--profile release` |
| `-j, --jobs <n>` | Compiles at once (default: every CPU) |
| `--toolchain <name>` | Build for a declared Toolchain |

## Test flags

```sh
nour test -f 'calc.*'   # cases whose suite.name matches
nour test --list        # name the cases, run nothing
nour test --fail-fast   # stop after the first failing file
```
