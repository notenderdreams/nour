# Git dependencies

A manifest names a git repository with `Git`, and a `Library` builds from it
with `.from`. Nour fetches the repository and pins the exact commit in
`nour.lock`.

The requirements are in `.scratch/git-deps/spec.md` and `.scratch/imports/spec.md`
(local, gitignored).

## Declaring one

```c
Git fmt = github("fmtlib/fmt", "11.0.2");          // owner/repo on GitHub
Git foo = git("https://gitlab.com/x/foo.git", "main"); // any url git can fetch

Library fmt_lib = {
	.from            = &fmt,
	.sources         = { "src/*.cc" },  // relative to the fetched repository
	.public_includes = { "include" },
};

Executable app = {
	.sources = { "src/*.c" },
	.deps    = { &fmt_lib },
};
```

- The second argument is a tag, branch or full 40-character commit. An
  abbreviated commit cannot be fetched.
- The url and rev may not contain whitespace or start with `-`.
- `.sources`, `.includes`, `.public_includes` and `.path` of a Library with
  `.from` are relative to the repository. Absolute paths stay as written.
- Several Libraries may build from one Git. It is fetched once.
- A Git may be declared below the Library that uses it.

## Importing from a repository's own manifest

When the repository has a `project.nour`, import a Library from it instead of
listing its files:

```c
Git foo = github("x/foo", "v1.0");

Library core = import(foo, "core"); // the Library `core` that foo exports
// `nour(foo, "core")` is the same call, named for the build system beside `cmake()`.

Executable app = {
	.sources = { "src/*.c" },
	.deps    = { &core },
};

Project app_project = { .targets = { &app } }; // an import need not be listed
```

The author says what is public:

```c
Project foo = {
	.targets = { &core, &simd, &bench_helper },
	.exports = { &core, &simd }, // without .exports, every Library in .targets
};
```

- The name you declare (`core` above) is yours. It names the output file, and an
  import takes no other fields.
- What the export depends on comes along, named after the Git: `foo_util`.
- Their sources, Modules, includes, defines, flags, standard and system
  libraries apply. So does `<nour/config.h>` with their name and version.
- Your compiler, profile and toolchain apply. Their Tests, Executables,
  profiles and toolchains are ignored.
- Their manifest is compiled and run on your machine. `.from` with `.sources`
  runs none of it.

### Their dependencies

A repository's own Gits are fetched too, and pinned in `nour.lock` as
`<parent>/<name>`. One that several need has a single line, under whichever asked
first, and `nour update` of that parent moves it.

- There is one copy per url (a trailing `/` or `.git` is ignored).
- Revs are compared as written. Two different ones stop the build. Declare a
  `Git` for that url in your manifest and everyone uses yours.
- `nour update` drops these lines for the Gits it moves; the next build fetches
  them at their rev again.

## `nour add`

```sh
nour add x/foo               # owner/name is a GitHub repository
nour add x/foo core simd     # which Libraries, when it exports several
nour add x/foo --rev v1.0    # a tag, branch or commit
nour add https://gitlab.com/x/foo.git core
```

It appends the `Git` and `import()` lines to `dependency.nour`, and the first
time adds `#include "dependency.nour"` to `project.nour`. You write `.deps`.

- Without `--rev` it takes the highest version tag, or the default branch. A
  repository you already declare, or that `nour.lock` holds because another
  repository needs it, keeps its rev.
- What is declared already, in any file, is not added again. `nour add` never
  changes a version: edit the `Git` line for that.
- A name your manifest uses is prefixed, as in `foo_core`.
- The build that follows uses what `nour add` fetched, as does adding an export
  after it listed them.
- A repository without `project.nour` gets a printed starter instead.
- If the manifest would not compile, both files are left as they were.

## What a build does

Before anything compiles, each Git a planned Library uses is checked out under
`.nour/deps/<name>/`. The fetch is shallow and needs the `git` program.

On a terminal each running fetch shows its phase, percent, size and speed, with
a tree when there are several; after 10 seconds without data it says so and
shows the url. When they are done, each leaves a line:

```
  ✓ fetch raylib  6.2                     48.6 MiB                25.9s
```

Piped, as in CI, a fetch prints a line when it starts and one when it ends. If
git has to ask for a password or about a host key, the view comes down first so
the question stays readable.

- **First build:** fetches the rev and writes `<name> <url> <rev> <commit>` to
  `nour.lock`. Commit this file.
- **Later builds:** check out the locked commit, so every machine builds the
  same code. A checkout already at that commit uses no network.
- **Changed url or rev in the manifest:** that Git is fetched again and its
  lock line rewritten. No `nour update` is needed.
- **Removed Git:** its lock line is dropped.

Fetched sources are cached like your own: a new commit recompiles only the files
that changed.

## Commands

| Command | Does |
|---|---|
| `nour update` | Fetches every Git at its rev again and moves `nour.lock` to the commits found. |
| `nour update <name>` | The same for one Git. |
| `nour clean` | Also removes `.nour/deps/`, and says how much space that freed. `nour.lock` stays, so the next build fetches the same commits. |

## Not yet

- Archive URLs with checksums.
- Actions in an imported Library (an error).
- Relative paths inside an imported Library's `cflags` or `ldflags` are not
  rewritten into the checkout.
- `.from` on Executable, Test or Module, and `.mods` on a Library with `.from`
  (an error).
- Locked commits are fetched by hash, which a server must allow. GitHub,
  GitLab and any server speaking git's protocol v2 do; an old or dumb-HTTP
  server may not.
- `nour update` and a build in the same project at once can both replace a
  checkout.
- A `.from` Library declared in an included `.nour` file in a subdirectory: the
  preprocessor rewrites its paths to that subdirectory first.
