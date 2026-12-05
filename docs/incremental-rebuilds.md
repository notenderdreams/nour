# Incremental Rebuilds for Nour

This document is the implementation plan for incremental rebuilds in the Nour
build system: subsequent `nour build` runs should touch only what actually
changed, both within a target (object-level) and across targets (skip
re-archiving and re-linking unchanged libraries and executables).

## 0. Locked decisions

- **Scheme**: full content-addressed store with hash-in-path (Thompson's
  scheme; the concrete function is **vendored BLAKE3**, §3). Dirtiness is
  computed from keys, never stored — no dirty-bit database (§5.4).
- **Verbosity**: `nour build` prints a per-target status line on every run
  (e.g. `✓ libmath: 12/12 objects reused`).
- **Garbage collection**: deferred to phase 5; earlier phases allow the
  store to grow unbounded between runs.
- **Non-goals for this milestone**: parallel builds (`-j`), remote cache,
  C++ modules.

---

## 1. Current State (problems)

`builder.c` compiles **everything, every time**:

1. **Executables** — one giant `cc -o bin/app src1.c ... srcN.c` per build. No
   intermediate objects exist at all, so no incremental story is even possible
   without introducing them.
2. **Static libraries** — objects go to `.nour/obj/<libname>/` as
   `s%zu_<basename>.o` and are removed with `rm -f *.o` right after archiving.
   The mangled names exist only to dodge basename collisions inside a single
   temporary directory; nothing survives the build.
3. **Shared libraries** — sources compile straight into the `.so`, again all
   at once, every time.

The dependency plan (`deps_resolve`) orders targets correctly and the
config-header generator already does a *no-rewrite-if-identical* check — that
is our existing "incremental" behavior, and it is only 1 file deep.

## 2. Design Decision: content hashes over mtime + depfile *dirty-marking*

Classic make uses mtimes plus `.d` depfiles. That is fragile here for two
reasons:

- **mtimes lie** (git checkouts, generated files, rsync) → useless full
  rebuilds or, worse, missed rebuilds.
- **depfile-as-staleness-database grows tuple-consistency logic**: you would
  recompile `x.c` whenever (its content) × (each header's content) × (each
  flag value) changes, and keeping that tuple-lattice consistent across
  targets and profiles is where make implementations grow their scariest
  bugs.

We use **content-addressed caching** instead (Ken Thompson's scheme: file
paths carry a hash of their inputs, so cache lookup is a cheap existence
check and *nothing can ever go stale*). We still *use* depfiles — but only
as the frozen record of which headers a source consumed, feeding key
computation (§5.4); dirtiness is never stored or marked anywhere.

```
<build_dir>/<profile>/<kind>-<target>/<input-hash>.<ext>
```

`<input-hash>` is a rolling hash over everything that semantically feeds the
output: input file contents, header contents, flag strings, defines, the
config header, the compiler identity. If you touch any of those, you get a
new name and a fresh build next run. Nobody re-checks dependency chains —
**any change propagates upward naturally.**

## 3. Hash Function

We use **BLAKE3** (vendored, the official CC0-licensed C implementation under
`third_party/blake3/`). In a content-addressed store a cache hit means
"reuse these bytes without inspecting them," so the hash is the *entire*
correctness guarantee; Buck2, Nix, and Bazel's shared caches all standardize
on cryptographic hashes for exactly this reason, and since changing the
algorithm later re-keys the whole cache, we pick the permanent one now.

- **Vendoring footprint**: first third-party dependency in the repo —
  `blake3.c`, `blake3.h`, plus dispatch/portable sources copied under
  `third_party/blake3/` (CC0). Portable-only build first (no SIMD files);
  enabling SSE4.1/NEON paths later is a dispatch flag, not a redesign.
- **Scale**: keep the full 256-bit digest internally; serialize the **first
  16 bytes → 32 hex chars** in cache keys (at 10⁶ keys, birthday bound
  ~7×10⁻²⁵ — the truncation is free margin, and keys stay filename-friendly).
- **Streaming** for large sources in 64 KiB chunks via the standard
  `blake3_hasher_init/update/final` API — no load-whole-file.

```c
// nour-core/hash.h/.c (new) — thin nour-flavored wrapper over vendored BLAKE3
typedef struct { blake3_hasher h; } Hasher;

Result hasher_init(Hasher *h);
Result hasher_feed(Hasher *h, const char *label, const void *data, usize len);
Result hasher_feed_path(Hasher *h, const char *label, const char *path); // streams chunks
char  *hasher_hex(Arena *a, Hasher h); // -> 32 hex chars (128 bits of the digest)
```

### 3.1 Domain separation (mandatory)

BLAKE3 over concatenated fields splices: hashing `(flags="a", defines="bc")`
raw equals hashing `(flags="ab", defines="c")`. Every logical field is
therefore fed as a labelled, length-tagged record:

```
hasher_feed(h, "label", data, len)
  → bytes("label") || u64(len) || data
```

Two different field tuples can no longer collide by re-slicing.

### 3.2 Collision math

Keys carry the first 128 bits of the 256-bit digest (32 hex chars). At ~1M
distinct keys the birthday bound is ~7×10⁻²⁵ — a content-addressed hit is
de-facto irreversible proof the bytes below it are the ones that were asked
for. Nothing in the pipeline re-verifies colliding content, and none needs to.

## 4. Cache layout

```
.nour/cache/<profile>/<kind>-<name>/
	objects/<stem>.<ihash>.o
	archives/<prefix><name>.<mhash>.a
	links/<name>.<lhash>
	shared/<prefix><name>.<lhash>.so
	deps/<stem>.<src-hash>.d        ← compiler depfile, keyed by *source content only* (§5.4)
bin/<profile>/
	<name>  →  .nour/cache/<profile>/<kind>-<name>/links/<name>.<lhash>        (symlink)
	<lib>.a →  .nour/cache/<profile>/<kind>-<libname>/archives/<lib>.<mhash>.a  (symlink)
	<lib>.so → .nour/cache/<profile>/<kind>-<libname>/shared/<lib>.<lhash>.so   (symlink)
```

- **Symlinks** always, from a stable link name to the content-addressed
  store artifact. Nothing ever overwrites a store entry once written.
- `objects/` entries are plain `o` files; depfiles live separately under
  `deps/` (§5.4) — they are *data fed into* the hash, never a staleness
  database.
- One directory per target per profile, giving us free garbage-collection
  scoping (§9) and per-profile isolation for the same reason the existing
  `bin/<profile>` layout is per-profile.

### 4.1 What the hashes mean

| hash   | covers                                                                                                       |
| ------ | ------------------------------------------------------------------------------------------------------------ |
| ihash  | source content + **depfile-closed header contents** (§5.4) + config-header content + all compile flags/includes/defines + profile name |
| mhash  | hash of the **sorted list** of member `ihash`es of the archive, plus lib name and lib kind                    |
| lhash  | hash of every link input **key** (see below) + link flags + ldflags + the concrete archived member hashes     |
| dynaim | `calc_dynamic_hash("executable", "<name>")`                                                                  |

Notes:

- `ihash` includes **`config.h`'s content hash** — changing the project
  version in `project.nour` therefore invalidates every object that includes
  the generated header. No special-old-case needed.
- `ihash` includes **`nour.h`'s content** — the full `xxd -i` result.
  Which is why `hash_cmd_for_target` must feed the *path to* `nour_header.h`
  and then its content (it is the one generated file with meaningful
  content independent of inputs).
- **Archive `mhash` looks only at the member-hash list, not file mtimes.**
  Two builds that produce the same object set but in swapped order produce
  the same archive bytes and must reuse the cache.
- `lhash` is fed **resolved links** — `readlink`-style target names, not the
  current on-disk paths. The `p Links` symlink to the archive exists
  precisely so the dependent's `lhash` can include the *concrete* archive
  hash rather than the symlink's current value; if lib `utils` is rebuilt
  with different contents, its `mhash` changes, the link lhash of its
  dependent changes, and the dependent relinks. If lib `utils` does *not*
  change, nothing downstream is touched — this is cross-target skipping.

## 5. Pipeline changes

### 5.1 `build_library` — compile objects into the cache

Replace the current `cd .nour/obj/<name> && cc -c ... && ar rcs && rm -f *.o`
with:

1. Collect sources exactly as today (already refactored into `StrList` +
   `collect_module_sources`) into a **StrList**; sort it
   (`GLOB_NOSORT` is *not* set, so the existing glob results are already
   deterministic and sorted — assert this in a test).
2. For each source, compute the depfile-closed `ihash` per §5.4
   (source contents + closure of listed headers + config.h contents +
   compile-flags string; depfile keyed by source content alone).
3. `obj = objects/<base>.<ihash>.o`.
   If the store file exists → **hit**, nothing to run.
   Else run `cc <flags> -c src.c -o obj.tmp && mv obj.tmp obj` (temp file in
   the same store dir, so `mv` is atomic; temp names are per-target +
   PID-scoped so two concurrent builds never collide).
4. Deduplicate: if two sources in the target have the *same* `ihash` they
   are byte-identical for our purposes; keep one member.
5. `mhash = hash(sorted member base-names...)`; archive key
   `archives/lib<name>.<mhash>.a`.
   If it exists → hit. Else `ar rcs archives/lib<name>.<mhash>.a <members>
   && mv tmp final` (again atomic rename).
6. Update the target's symlink `p Links/<profile>/<kind>-<name>/lib<name>.a`
   → the store path.

**Staleness check before archiving** (subtle but important): if the symlink
for the archive already exists and its stored `mhash` differs from the
current one, re-verify member `ihash`es are all present before trusting a
hit (they were just verified in step 3, so this only matters if someone
deleted store objects mid-flight — in that case the missing `mhash` entry
falls out of step 5's existence check naturally).

### 5.2 `build_executable` — objects per source, then link

Same object-store treatment as 5.1 but object *members* are hashed into the
**executable's** `lhash` directly (no intermediate archive):

1. Per-source objects from the object store (shared with libraries — the
   store is content-addressed, so `core/util.c` compiled for `libmath` is
   reusable by `app` with identical flags; free cross-target win).
2. `lhash` = hash of (sorted member object paths, all transitive *concrete*
   archive member hashes via their own `mhash`, link flags, ldflags,
   config.h content, profile).
3. Link key `links/<name>.<lhash>`. Hit → update symlink → done.
   Miss → `cc -o <name>.tmp <objs> <archives> <flags>` + atomic rename.

### 5.3 `build_library` (SHARED) — same as executable link

The `.so` is a single link of sources+ldflags, so treat it exactly like 5.2:
objects from the store, `lhash` over members + link flags, atomic rename.

### 5.4 Header dependency closure — how "dirty" propagates (no dirty-bit database)

**The question.** If one file goes dirty, everything that depends on it must
be rebuilt. Do we keep a key-value map of `file → dependents` and mark
that map dirty on every build? **No.** We keep the dependency *records*
and propagate dirtiness by **key arithmetic**, not by marking.

#### Why not a dirty-marking KV database

A design where we scan files, mark `dirty=1` into a DB, then walk the graph
weaving up-dependent downward (tup-style, or classic IDE model). Rejected because:

- **Extra mutable state that can lie.** A dirty bit that fails = a stale
  binary. Nour's whole current correctness story is "nothing overwritten
  once written"; a marking DB reintroduces write-in-place semantics.
- **Crash windows.** Killed mid-marking = half-propagated graph = stale
  build. Key computation, by contrast, is derived from *content and is
  crash-recoverable by definition (stateless)*.
- **It recalculates anyway.** A marking pass needs to visit the same set of
  edges *plus* store results, plus sync-on-exit, and to stay correct it
  caches directories of mtimes/sizes and invalidates per snapshot; we get
  propagation for free from hash chaining instead.

The scheme keeps the same information — *which files include which* — but
stored as content instead of state.

#### The dependency records we do keep (one level: `source → headers`)

Compile every object with `-MD -MF`, i.e. let the compiler write the
"which headers were consumed" **depfile** for us. For a source `util.c`
store it under

```
.nour/cache/<profile>/<kind>-<name>/deps/util.<src-hash>.d
```

**Critical detail — keyed by source content alone.** Depfile lookup cannot
depend on the object's `ihash`, since ihash is computed *from* the closure
using the depfile (chicken-and-egg). Source-hash keying breaks that cycle:
if `util.c` changed, we recompile unconditionally anyway (and refresh the
depfile); if `util.c` is unchanged, `src-hash` is unchanged and we can *find*
the previous closure and hash the *headers it names* (only those that still
exist on disk).

#### The propagation pipeline per object (checked on every build)

```
1. src-hash = BLAKE3(util.c)
2. old.d    = deps/util.<src-hash>.d        (readable ⇒ we know last closure)
3. new-ihash = BLAKE3( util.c contents
                     , closed-set-of-header contents listed in old.d
                     , config.h contents
                     , compile flags, defines, profile )
4. obj = objects/util.<new-ihash>.o   → hit? store: done. (top of cascade)
     new-ihash changes naturally when ANY of the above changed.
5. miss ⇒ cc -c util.c -o obj.tmp -MD -MF deps/util.<src-hash>.d.tmp
     (compile once; atomically rename the freshly discovered closure
      plus the object)
```

When a header in the closure changes, `new-ihash` changes, so the object
compiles fresh, so the correct closure grows if the change introduced a new
include — the *next* depfile sees the deeper chain. We do not pre-authorize
transitive header traversal by hand. Note directories are not feeds, and we
limit the graph walk to `#include "..."` non-quoted forms; absolute-path
and angle-bracket system headers (`<...>`, numerically empty) are ignored
(system headers don't change and are not part of the project tree; the
compiler still sees `-I` flags on the rebuild from step 4).

#### Lib → dependents, exe → profile output: zero map, pure chaining

Dependents compute their key *through* the dependency's mhash, so a lib
rebuild automatically invalidates every dependent with no propagation logic
or graph walk to run:

```
libmath rebuild ⇒ different archive bytes ⇒ different mhash ⇒ dependent's
lhash = hash(..., mhash of every dep, ...) ⇒ dependent relinks
```

Dirtiness of a dependent is never *stored*; it's computed at lookup time:
**`computed-key ≠ symlink target ⇒ dirty ⇒ rebuild`** — a per-target
comparison, O(1), no bookkeeping.

#### Summary of the propagation model

| change | propagates via | mechanism |
| ------ | -------------- | --------- |
| `.c` edited | source content → ihash change | object content key |
| header edited | closure (= listed depfile) → ihash | depfile-keyed closure |
| source gains a *new* include | source recompiles anyway | content key of that source changed |
| header gains new deeper includes | header change already dirtied includer in earlier run | chain infection |
| object changes | member list → mhash | archive content key |
| lib changes | mhash → dependents' lhash | chained keys, no walk |
| flags/`config.h` change | folded into every ihash/lhash | content key again |

**Everything is keyed; nothing is *marked*.** Debuggability bonus: a
rebuild is explainable from the filename alone — `util.a3f9c1...o` "this
exact closure content was never compiled into this exact object before."

## 6. `deps.c` stays untouched

`deps_resolve` already gives correct build order — that is all we need. The
staleness logic lives entirely in hash arithmetic: the dependent's `lhash`
is fed the dependency's **concrete** `mhash` (not its symlink name), so if a
lib is rebuilt with different contents the `mhash` changes and every
dependent's `lhash` changes with no recursive dirty-checking anywhere. The
only wiring note: `build_target` must pass the *readlink-resolved* store
path into `lhash` rather than the symlink name, so what gets hashed is the
artifact version, not the always-stable link name.


## 7. Failure / rescue semantics

- **Any cache miss anywhere is a full local rebuild for that target** —
  never partial, never stale. That invariant falls out of content hashing.
- **A missing or corrupt object in the store** → its `ihash` lookup simply
  misses and recompiles. No invalidation logic.
- **A build crash mid-`cc`** leaves `obj.tmp` garbage; the next build
  overwrites it (per-target + pid names make that safe). Optionally, `nour
  gc` can sweep stray `*.tmp` files.
- **Two nour processes concurrently** building the same project: atomic
  renames mean the winner's bytes land in the store; the symlink always
  ends up pointing at a valid, consistent artifact. Not wire-perfect
  mutual exclusion, but no corruption.

## 8. CLI/surface changes

- `nour build` gains a per-target status line:
  `✓ libmath: 12/12 objects reused, reused archive` / `✓ app: linked`,
  emitted from `builder.c` (stdout, matching the existing message style;
  keep it terse — this is a timesaver, not chatter).
- `nour clean` **continues to remove the whole `.nour` dir**, unchanged.
- New (phase 5): `nour gc` — walks the store, removes artifacts not
  referenced by any target's symlink for that profile, plus stray `*.tmp`.

## 9. Garbage collection policy (deferred — phase 5)

Store entries accumulate as code evolves. Cheapest correct policy: after a
successful full-project build, delete entries in a target's store directory
that are **not** the readlink-resolved target of that target's symlink.
Cross-target sharing means we can only GC per-target directories (never a
global sweep). Objects shared across targets are never deleted unless the
owning target's build removed them.

## 10. Phases & tests

| Phase | Content | Tests |
| ----- | ------- | ----- |
| 1 | vendored `third_party/blake3/` + `hash.h/.c` wrapper | `tests/test_hash.c`: official BLAKE3 known test vectors (e.g. the empty input / 1-byte / patterned-input vectors from the repo's `test vectors.json`), long-input streaming ("abc" × 1M in 64 KiB chunks), and the domain-separation property: feeding `(A="ab", B="c")` must not equal `(A="a", B="bc")` |
| 2 | object store + depfile closure (`-MD -MF` into `deps/`) + reused objects in `build_library` (STATIC) & `build_executable` | sandbox fixture: second build invokes fakecc 0 times; edit a *header* fixture only → next build recompiles exactly its includers, not the tree; delete a listed header → recompile (not silent hit) |
| 3 | archive cache (`mhash`) + symlink swap | modify one `.c` fixture → expect recompile count 1, archive reused |
| 4 | `lhash` link cache for exes + shared libs | modify lib source → dependent exe relinks; touch unrelated exe's own source → other exe not touched |
| 5 | `nour gc` + `*.tmp` sweep | fixture with stale store entry → gone after `nour gc`, valid symlink unaffected |
| 6 | concurrency/perf polish: `GLOB_NOSORT` assertion, `-j` is *not* attempted yet | stress test: same build run twice in tight loop, no corruption |

Test harness note: the existing `tests/test_main.c` harness and
`FIXTURES_DIR` flag are already set up in `justfile`; `test_cache.c` will
follow the same fixture-copy pattern `test_snapshots.c` uses. `test_cli.sh`
gets one end-to-end case: `build; touch a file; build` and asserts on stdin
of `nour build` output line counts.

## 11. Explicit non-goals (this iteration)

- **Parallel compilation** (`-j`): the command-string model makes this a
  separate, larger chunk of work. Do not mix it into caching.
- **Distributed/remote cache**: hashes are local-content; plumbing to a
  shared HTTP cache is a future layer on top of the same keys.
- **C++ dependencies / modules**: C-source granularity is the unit. Header
  granularity comes from the depfile closure (§5.4), which is content-keyed
  and therefore correct for C; C++ module files (`*.pcm`) need their own
  cache rules and stay out of scope.

## 12. Risks

| risk | mitigation |
| ---- | ---------- |
| Hash collisions | 128-bit keys (first half of the BLAKE3 digest) → birthday bound ~7×10⁻²⁵ at a million keys; content addressing is byte-exact by design, nothing downstream compares "equal-ish" values |
| Symlink stability on `copyUnchecked` clones / rsync syncs | always `readlink` before trusting a link; a dangling or retargeted link is simply a cache miss |
| perf: hashing large vendored sources every build | stream in 64 KiB chunks; measured cost is microseconds/MB, dwarfed by even one `cc` invocation |
| depfile parsing oddities (GNU vs clang output, escapes in paths) | parse only the minimally sufficient shape: the `target: file file…` line, split on whitespace with backslash-escape unescaping; unit-test against clang and gcc fixture outputs |
| depfile lists a header that no longer exists | treat as content change → recompile (never silently ignore); the fresh `-MD` run replaces the closure |
| system-header noise in depfiles (`/usr/include`, SDK paths) | hash only closures entries resolved under the project dir + `-I` include paths; ignore absolute paths outside the tree — they are not project state |

---

**Bottom line:** vendor `third_party/blake3/`, introduce `hash.c` (nour's
BLAKE3 wrapper) + `cache.c`, rewire the three `build_*` paths to write
content-addressed artifacts and swap symlinks, and let `lhash` arithmetic do
all the cross-target staleness math. Header-level dirtiness propagates via
compiler depfiles keyed by source content (§5.4) — records, not a
dirty-marking database. `deps.c` stays untouched, target ordering is
already correct, and the existing `bin/<profile>` layout stays untouched.
