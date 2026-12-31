# Build and run

Run these commands from the directory containing `project.nour`. Use
`-C <dir>` to work on a different directory.

```sh
nour build                    # build the project's targets
nour run -t calc              # build and run a named executable
nour run -t calc -- input.txt # pass arguments to the program
nour build -r                 # build with the release profile
```

A native build writes to `build/<profile>/` by default, so the example above
produces `build/debug/calc` and `build/release/calc`. Set `Project.build_dir`
in the manifest to change the output directory. For a cross-build, see
[Cross-compile](toolchains.md).

## Profiles

The default profile is `debug`. Use `-r` for `release` or `-p <name>` to select
another profile. Add a [Profile](manifest.md#profile) declaration to give it
compiler flags or defines. A declaration named `debug` or `release` replaces
the built-in flags of that profile.

## Rebuilds and parallel jobs

Run `nour build` twice without edits and the second build can reuse the first.
After a source or header changes, Nour recompiles the sources affected by
that change and links the outputs that need it.

Use `-j4` to allow four compiles across the whole build. The default is one
job per CPU. Links run in dependency order. Use `-k` to keep compiling after
errors so you can see more failures in one run.

For the details, see [Incremental rebuilds and caching](incremental-rebuilds.md)
and [Parallel builds](parallel-builds.md).

## Clean your build

Use `nour clean` to remove build output and local build state.
`nour gc` removes cache entries no longer used by a build.
The [CLI reference](cli.md) lists the available switches.
