# Incremental rebuilds

`nour build` redoes only the work whose inputs changed. Every artifact (object,
static archive, executable, shared library) is stored under a name that carries
the hash of everything that feeds it. If that name exists it is reused;
otherwise it is built. Staleness is computed on each run from content. Nothing
records "dirty", and file modification times are never compared to decide
what to rebuild.

This describes the system as built. The requirements are in
`.scratch/incremental-rebuilds/spec.md` (local, gitignored).

## Layout

```
.nour/cache/<profile>/<kind>-<target>/      kind is "exe" or "lib"
	objects/<stem>.<key>.o
	deps/<stem>.<dkey>.d          compiler depfile: the headers a source consumed
	archives/lib<name>.<key>.a    static libraries
	links/<name>.<key>            executables
	shared/lib<name>.<key>.so     shared libraries
	live                          what the target's last successful build used
.nour/config/<profile>/<target>/nour/config.h    generated header, per target
<build_dir>/<profile>/<name>                     symlink into the store
```

Store entries are written under a process-unique temporary name and renamed
into place, so an entry that exists is complete. Outputs under
`<build_dir>/<profile>/` are symlinks to the current entry, swapped atomically.
Objects are not shared between targets.

## Hashing

BLAKE3 (vendored under `third_party/blake3`, portable implementation only),
first 128 bits as 32 hex characters. Each field is fed as `label`, NUL, a
64-bit little-endian length, then the data, so re-slicing fields cannot
collide. Implemented in `nour-core/hash.c`; the cache is `nour-core/cache.c`.

## Keys

| Key | Covers |
| --- | --- |
| compiler identity | the configured compiler command and its `--version` output |
| object | compiler identity, profile, compile flags in order, project-relative source path, source content, and the path and content of every header in the source's depfile |
| depfile | the same, without the headers (the headers are what it records) |
| archive | target name, kind, and the sorted names of the member objects |
| link | compiler identity, profile, driver options, compile flags, link arguments in order, object names in order, the stored artifact of every library linked, and the content of any ldflag that names a file |

A library's artifact name carries its key, so a change in a library changes the
link key of everything that links it, and so on transitively. No dependency
graph is walked and nothing is marked.

## Building an object

1. Hash the source and flags, giving the depfile key. If a depfile exists,
   hash the headers it lists and check for an object under the resulting key.
   A listed header that no longer exists is a miss, so the compiler reports it.
2. On a miss, compile with `-MMD -MF` to temporary names. `-MMD` leaves out
   system headers.
3. Compute the object key from the depfile this compile produced, never the
   old one. Rename the object and the depfile into place.

A header that gains an include is therefore tracked from the same build. A
first build has no depfile and is always a miss. Which headers count is the compiler's
call: every header it lists is hashed, including ones found through `-I` outside
the project, except those it treats as system headers.

## Failure behaviour

- A compile that fails stores nothing.
- Every target compiles from one pool before anything is archived or linked, so
  one failed compile leaves every target unarchived and unlinked; the objects
  that did compile are stored and reused by the next build.
- A source or header modified between the start and end of its own compile is
  reported (`'x.h' changed while compiling; run the build again`) and not
  stored.
- An emptied entry, or a depfile that does not parse, counts as a miss.
- A build killed mid-way leaves only temporary files; the next build ignores
  them and `nour gc` removes them.
- Concurrent builds are safe: temporary names include the process id, renames
  are atomic, and each target and profile has its own generated header.

## Output

One line per target:

```
✓ libmath: 12/12 objects reused, reused archive
✓ app: 1/3 objects reused, linked
```

The last word is `reused archive`, `archived`, `reused link` or `linked`.

## `nour gc`

After each successful target build, `live` lists the objects, depfiles and
artifact that build used. `nour gc` deletes entries not listed, temporary files
of processes that no longer run, and the old `.nour/obj` directory. A target
without a `live` file is left alone. The list never decides what to rebuild.
`nour clean` still removes the whole `.nour` directory. Do not run `nour gc`
during a build.

## Platform details

- Outputs are symlinks, so `$ORIGIN` resolves into the store when a program
  runs through one. Dependents list the output directory as an rpath as well.
- Shared libraries get an explicit install name on macOS, since they are linked
  to a temporary path first.
- All library objects are compiled with `-fPIC`, so a static library can be
  linked into a shared one.

## Known limits

- A new header that shadows an earlier one on the include path is not
  detected, and neither is a change to system or SDK headers without a compiler
  version change. `nour clean` fixes both.
- A change to a system library found through `-l`/`-L` does not relink.
  A library named as a file path in `ldflags` is tracked.
- Edit detection uses modification times, so a filesystem with coarse
  timestamps can miss an edit.
- Only emptied entries count as damaged.
- Cache directories of targets removed from the project are not pruned by
  `nour gc`.
- A program that looks up its own executable path now sees the store location.
- Not verified on Linux or with GNU `gcc` output (GNU depfiles are covered by a
  hand-written fixture only).
- Parallel compilation, remote caches and C++ modules are not part of this.

## Tests

Builds run through the public build calls on temporary projects, with the
project's compiler set to a wrapper that logs each call, so tests assert which
compiles and links happened. Hash vectors are in `tests/test_hash.c`; cache
behaviour, failure modes and `nour gc` are in `tests/test_builder.c`; the
status lines and `nour gc` are also in `tests/test_cli.c`.
