# Git dependencies

A manifest names a git repository with `Git`, and a `Library` builds from it
with `.from`. Nour fetches the repository and pins the exact commit in
`nour.lock`.

The requirements are in `.scratch/git-deps/spec.md` (local, gitignored).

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

## What a build does

Before anything compiles, each Git a planned Library uses is checked out under
`.nour/deps/<name>/`, drawn as a `▸ fetch <name>` line. The fetch is shallow
and needs the `git` program.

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
| `nour clean` | Also removes `.nour/deps/`. `nour.lock` stays, so the next build fetches the same commits. |

## Not yet

- Archive URLs with checksums.
- Including a fetched repository's own `.nour` manifest.
- `.from` on Executable, Test or Module, and `.mods` on a Library with `.from`
  (an error).
- Locked commits are fetched by hash, which a server must allow. GitHub,
  GitLab and any server speaking git's protocol v2 do; an old or dumb-HTTP
  server may not.
- `nour update` and a build in the same project at once can both replace a
  checkout.
- A `.from` Library declared in an included `.nour` file in a subdirectory: the
  preprocessor rewrites its paths to that subdirectory first.
