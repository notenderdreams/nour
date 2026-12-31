#include "cache.h"
#include "cache_internal.h"
#include "depfile.h"
#include "fs.h"
#include "hash.h"
#include "proc.h"
#include "toolchain.h"
#include "utils.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

Result cache_compiler_id(Arena *a, const char *cc, const char **out_id)
{
#ifdef _WIN32
	char *version;
	Try(toolchain_probe(a, cc, toolchain_is_msvc(cc) ? "/?" : "--version", &version));
	usize len = strlen(version);
#else
	// The command may carry arguments, so it is not quoted.
	FILE *p = popen(rnstr_sprintf(a, "%s --version", cc), "r");
	if (!p) {
		return Err(ERR_COMPILER_ID, cc, strerror(errno));
	}

	char version[4096];
	usize len = fread(version, 1, sizeof(version), p);
	while (fgetc(p) != EOF) {
		// drain so the child never sees a broken pipe
	}
	if (pclose(p)) {
		return Err(ERR_COMPILER_ID, cc, "'--version' failed");
	}
#endif
	Hasher h;
	hasher_init(&h);
	hasher_feed_str(&h, "cc", cc);
#ifdef _WIN32
	// Keep two installations of the same compiler version separate.
	const char *program = toolchain_program_path(a, cc);
	if (program) {
		hasher_feed_str(&h, "path", program);
	}
	// The Developer Prompt selects the target and system headers via the environment.
	static const char *const vars[] = {
		"INCLUDE", "LIB", "CL", "_CL_", "VSCMD_ARG_TGT_ARCH", "WindowsSDKVersion"
	};
	for (usize i = 0; i < sizeof(vars) / sizeof(vars[0]); ++i) {
		const char *value = getenv(vars[i]);
		if (value) {
			hasher_feed_str(&h, vars[i], value);
		}
	}
#endif
	hasher_feed(&h, "cc-version", version, len);
	*out_id = hasher_hex(a, &h);
	return Ok(NULL);
}

const char *cache_target_dir(Arena *a, const CacheScope *scope)
{
	static const char *const KINDS[] = {
		[CACHE_EXECUTABLE] = "exe",
		[CACHE_LIBRARY] = "lib",
		[CACHE_TEST] = "test",
	};
	const char *kind = KINDS[scope->kind];
	return rnstr_path(
		a, scope->project_dir, ".nour", "cache", scope->profile,
		rnstr_sprintf(a, "%s-%s", kind, scope->target), NULL
	);
}

// Entries are renamed into place whole, so an empty one was damaged afterwards.
static bool entry_is_intact(const char *path)
{
	return fs_file_nonempty(path);
}

static bool is_later(const struct timespec *t, const struct timespec *than)
{
	return t->tv_sec > than->tv_sec || (t->tv_sec == than->tv_sec && t->tv_nsec >= than->tv_nsec);
}

/* ─── Objects ─── */

typedef struct {
	const char *object_key; // NULL when a listed dependency no longer exists
	const char *closure_id; // identifies the set of dependencies alone
} DependencyKeys;

/* The object key: `base` plus every dependency the depfile lists.
 *
 * With `compile_start`, a dependency modified since then is an error: the
 * compiler may have read it either side of the edit, so the object cannot be
 * trusted to match its key. The check runs after every dependency is hashed. An
 * edit before that point is caught here; one after it leaves the key describing
 * what the compiler read, which is still correct. */
static Result dependency_keys(
	Arena *a, Hasher base, const char *depfile, const struct timespec *compile_start,
	DependencyKeys *out
) {
	*out = (DependencyKeys){0};

	const char **deps = NULL;
	usize count = 0;
	Try(depfile_read(a, depfile, &deps, &count));

	Hasher closure;
	hasher_init(&closure);
	for (usize i = 0; i < count; ++i) {
		if (!fs_file_exists(deps[i])) {
			return Ok(NULL);
		}
		hasher_feed_str(&base, "dep-path", deps[i]);
		Try(hasher_feed_path(&base, "dep", deps[i]));
		hasher_feed_str(&closure, "dep-path", deps[i]);
	}

	if (compile_start) {
		struct timespec end;
		timespec_get(&end, TIME_UTC);
		for (usize i = 0; i < count; ++i) {
			struct timespec modified;
			// A timestamp beyond `end` is a skewed clock, not an edit we raced with.
			if (fs_mtime(deps[i], &modified) && is_later(&modified, compile_start) &&
				is_later(&end, &modified)) {
				return Err(ERR_DEP_CHANGED, deps[i]);
			}
		}
	}

	out->object_key = hasher_hex(a, &base);
	out->closure_id = hasher_hex(a, &closure);
	return Ok(NULL);
}

// Plain assembly is not preprocessed, so the compiler writes no depfile for it.
static bool is_unpreprocessed_assembly(const char *path)
{
	usize n = strlen(path);
	return n > 2 && strcmp(path + n - 2, ".s") == 0;
}

static const char *file_stem(Arena *a, const char *path)
{
	const char *name = path_basename(path);
	const char *dot = strrchr(name, '.');
	return rnstr_sprintf(a, "%.*s", (int)(dot ? (usize)(dot - name) : strlen(name)), name);
}

static const char *project_relative(const CacheScope *scope, const char *path)
{
	usize root_len = strlen(scope->project_dir);
	bool inside = strncmp(path, scope->project_dir, root_len) == 0 && path[root_len] == '/';
	return inside ? path + root_len + 1 : path;
}

typedef struct {
	const char	*object_ext;
	const char	*objects; // directories of the target's store
	const char	*deps;
	const char **dep_names; // what `deps` held when the build started
	usize		 num_dep_names;
} StoreDirs;

typedef struct {
	const char *object;
	const char *depfile;
	bool		reused;
} ObjectEntry;

static const char *object_path(Arena *a, const StoreDirs *store, const char *stem, const char *key)
{
	return rnstr_path(
		a, store->objects, rnstr_sprintf(a, "%s.%s%s", stem, key, store->object_ext), NULL
	);
}

// A source whose object is not stored yet: everything needed to compile it, and
// to file the result once the compiler is done.
struct CompileJob {
	const CacheScope *scope;
	const StoreDirs	 *store;
	CachedObjects	 *out;
	const char		 *src;
	const char		 *stem;
	const char		 *depfile_prefix;
	const char		 *tmp_object;
	const char		 *tmp_depfile;
	const char		 *tmp_output; // the compiler's stdout and stderr, shown when it ends
	const char		 *cmd;
	Hasher			  base;
	struct timespec	  start;
	f64				  started; // for the progress display
	bool			  finished;
	usize			  slot; // where the result goes in `out`
	i32				  pid;
};

// A standard applies to C sources only. Explicit flags follow it, so they win.
static const char *cache_standard_flag(Arena *a, const CacheScope *scope, const char *src)
{
	const char *ext = strrchr(src, '.');
	if (!scope->std || !scope->std[0] || !ext || strcmp(ext, ".c") != 0) {
		return "";
	}
	if (toolchain_is_msvc(scope->cc)) {
		return rnstr_sprintf(a, " /std:%s", sh_quote(a, scope->std));
	}
	return rnstr_sprintf(a, " -std=%s", sh_quote(a, scope->std));
}

// The compilation database omits only the temporary outputs and dependency reports.
Result cache_compile_command(
	Arena *a, const CacheScope *scope, const char *src, const char *flags, const char *object,
	const char *depfile
) {
	bool msvc = toolchain_is_msvc(scope->cc);
	const char *standard = cache_standard_flag(a, scope, src);
	if (msvc && standard[0] && strcmp(scope->std, "c11") && strcmp(scope->std, "c17")) {
		return Err(
			"target '%s': cl supports .std values c11 and c17, got '%s'", scope->target, scope->std
		);
	}
	const char *outputs = "";
	if (object) {
		outputs = rnstr_sprintf(
			a, msvc ? " /Fo%s /sourceDependencies %s" : " -o %s -MMD -MF %s",
			sh_quote(a, toolchain_path(scope->project_dir, object)),
			sh_quote(a, toolchain_path(scope->project_dir, depfile))
		);
	}
	const char *mode = msvc ? "/nologo /utf-8 /c" : "-c";
	return Ok(rnstr_sprintf(
		a, "%s %s %s%s%s%s", scope->cc, mode, sh_quote(a, toolchain_path(scope->project_dir, src)),
		outputs, standard, flags
	));
}

/* Finds the stored object for src. On a miss job->cmd is set and the caller
 * compiles it; out is filled only on a hit. */
static Result find_object(
	Arena *a, const CacheScope *scope, const StoreDirs *store, const char *flags, const char *src,
	usize slot, ObjectEntry *out, CompileJob *job
) {
	const char *stem = file_stem(a, src);

	Hasher base;
	hasher_init(&base);
	hasher_feed_str(&base, "compiler", scope->compiler_id);
	hasher_feed_str(&base, "profile", scope->profile);
	hasher_feed_str(&base, "flags", flags);
	// Fed only when set, so a project without one keeps its cache.
	const char *standard = cache_standard_flag(a, scope, src);
	if (standard[0]) {
		hasher_feed_str(&base, "standard", standard);
	}
	hasher_feed_str(&base, "source-path", project_relative(scope, src));
	Try(hasher_feed_path(&base, "source", src));

	// Depfiles are named by what is known before compiling, then by the header
	// set they record. One source can have several, so undoing an edit that
	// changed its includes finds the older one.
	const char *depfile_prefix = rnstr_sprintf(a, "%s.%s.", stem, hasher_hex(a, &base));
	for (usize i = 0; i < store->num_dep_names; ++i) {
		const char *name = store->dep_names[i];
		if (strncmp(name, depfile_prefix, strlen(depfile_prefix)) || fs_is_temp(name)) {
			continue;
		}

		const char *depfile = rnstr_path(a, store->deps, name, NULL);
		DependencyKeys keys;
		Result known = dependency_keys(a, base, depfile, NULL, &keys);
		if (!known.ok) {
			result_free(&known); // unreadable or malformed record: ignore it
			continue;
		}
		if (keys.object_key) {
			const char *object = object_path(a, store, stem, keys.object_key);
			if (entry_is_intact(object)) {
				*out	 = (ObjectEntry){.object = object, .depfile = depfile, .reused = true};
				job->cmd = NULL;
				return Ok(NULL);
			}
		}
	}

	// Named by slot too: two sources can share a stem, and compile together.
	const char *unique = rnstr_sprintf(a, "%s.%zu", stem, slot);
	bool msvc = toolchain_is_msvc(scope->cc);
	const char *object_name = msvc ? rnstr_sprintf(a, "%s.obj", unique) : unique;
	const char *tmp_object = fs_temp_path(a, rnstr_path(a, store->objects, object_name, NULL));
	const char *dep_name = msvc ? rnstr_sprintf(a, "%s.json", unique) : unique;
	const char *tmp_depfile = fs_temp_path(a, rnstr_path(a, store->deps, dep_name, NULL));
	const char *tmp_output =
		fs_temp_path(a, rnstr_path(a, store->deps, rnstr_sprintf(a, "%s.log", unique), NULL));

	// The command may carry arguments, so `cc` is not quoted.
	*job = (CompileJob){
		.src			= src,
		.stem			= stem,
		.depfile_prefix = depfile_prefix,
		.tmp_object		= tmp_object,
		.tmp_depfile	= tmp_depfile,
		.tmp_output		= tmp_output,
		.cmd   = Unwrap(cache_compile_command(a, scope, src, flags, tmp_object, tmp_depfile)),
		.scope = scope,
		.store = store,
		.base  = base,
		.slot  = slot,
	};
	return Ok(NULL);
}

// Files a finished compile under its key, from the closure this compile saw,
// never the previous one.
static Result file_object(Arena *a, CompileJob *job, ObjectEntry *out)
{
	const StoreDirs *store = job->store;
	if (!fs_file_exists(job->tmp_depfile) && is_unpreprocessed_assembly(job->src)) {
		Try(fs_write_file(job->tmp_depfile, "asm:\n"));
	}

	DependencyKeys keys;
	Try(dependency_keys(a, job->base, job->tmp_depfile, &job->start, &keys));
	if (!keys.object_key) {
		return Err(ERR_DEP_VANISHED, job->src);
	}

	const char *object = object_path(a, store, job->stem, keys.object_key);
	const char *depfile = rnstr_path(
		a, store->deps, rnstr_sprintf(a, "%s%s.d", job->depfile_prefix, keys.closure_id), NULL
	);
	Try(fs_rename(job->tmp_object, object));
	Try(fs_rename(job->tmp_depfile, depfile));

	*out = (ObjectEntry){.object = object, .depfile = depfile, .reused = false};
	return Ok(NULL);
}

// A compile's output is held back and shown whole, so parallel compiles do not interleave.
static void show_output(Arena *a, const BuildEvents *events, const char *path)
{
	char *text = NULL;
	Result r = fs_read_file(a, path, &text);
	result_free(&r);
	if (text && text[0]) {
		if (events && events->compiler_output) {
			events->compiler_output(text);
		} else {
			fputs(text, stderr);
			fflush(stderr);
		}
	}
}

// proc_wait for any child, reporting the running compiles while it waits.
static Result wait_compile(
	const CompilePool *pool, usize started, usize done, ActiveCompile *active, i32 *out_pid,
	ProcExit *out
) {
	if (!pool->events || !pool->events->compiling) {
		return proc_wait(-1, out_pid, out);
	}
	// Poll often so a free slot is refilled at once; redraw far less often.
	f64 redraw_at = 0;
	for (;;) {
		Try(proc_poll(out_pid, out));
		if (*out_pid) {
			return Ok(NULL);
		}
		if (time_ms() >= redraw_at) {
			usize n = 0;
			for (usize i = 0; i < started; ++i) {
				const CompileJob *job = &pool->items[i];
				if (!job->finished) {
					active[n++] = (ActiveCompile){
						.target	 = job->scope->target,
						.path	 = project_relative(job->scope, job->src),
						.started = job->started,
					};
				}
			}
			pool->events->compiling(done, pool->sources, active, n);
			redraw_at = time_ms() + 80;
		}
		proc_sleep_ms(2);
	}
}

// Keeps the first failure; later ones are only freed.
static void keep_first(Result *kept, Result next)
{
	if (kept->ok) {
		*kept = next;
	} else {
		result_free(&next);
	}
}

static Result run_jobs(Arena *a, CompilePool *pool)
{
	CompileJob *jobs = pool->items;
	usize count = pool->count;
	usize limit = pool->jobs ? pool->jobs : proc_cpu_count();
	usize next = 0;
	usize running = 0;
	Result failure = Ok(NULL);
	usize failed = 0; // compiles that ran and did not succeed
	ActiveCompile *active = arena_alloc(a, (count ? count : 1) * sizeof(*active));

	while (next < count || running) {
		while (next < count && running < limit && (failure.ok || pool->keep_going)) {
			CompileJob *job = &jobs[next++];
			timespec_get(&job->start, TIME_UTC);
			job->started = time_ms();
			job->finished = false;
			ProcSpec spec = {.command = job->cmd, .out_path = job->tmp_output};
			Result started = proc_spawn(&spec, &job->pid);
			if (!started.ok) {
				// It never ran: neither listed as running nor counted as done.
				next--;
				keep_first(&failure, started);
				break;
			}
			running++;
		}
		if (!running) {
			break;
		}

		i32 pid = 0;
		ProcExit exit = {0};
		Result waited =
			wait_compile(pool, next, pool->reused + next - running, active, &pid, &exit);
		if (!waited.ok) {
			keep_first(&failure, waited);
			break; // nothing to wait on reliably; the leftovers are swept by `nour gc`
		}

		CompileJob *done = NULL;
		for (usize i = 0; i < next && !done; ++i) {
			done = (jobs[i].pid == pid) ? &jobs[i] : NULL;
		}
		if (!done) {
			continue; // not one of ours
		}
		running--;
		done->finished = true;
		show_output(a, pool->events, done->tmp_output);

		if (exit.signaled || exit.code != 0) {
			failed++;
			keep_first(&failure, Err(ERR_BUILD_FAILED, done->scope->target));
			continue;
		}
		ObjectEntry entry = {0};
		Result filed = file_object(a, done, &entry);
		if (!filed.ok) {
			keep_first(&failure, filed);
			continue;
		}
		done->out->objects[done->slot] = entry.object;
		done->out->depfiles[done->slot] = entry.depfile;
	}
	if (pool->events && pool->events->compiles_end) {
		pool->events->compiles_end();
	}
	if (pool->keep_going && failed > 1) {
		result_free(&failure);
		return Err(ERR_BUILD_FAILED_MANY, failed);
	}
	return failure;
}

Result cache_compile(Arena *a, CompilePool *pool)
{
	Result compiled = run_jobs(a, pool);
	// After a rename these are gone; after a failure they are what is left behind.
	for (usize i = 0; i < pool->count; ++i) {
		const char *tmps[] = {
			pool->items[i].tmp_object, pool->items[i].tmp_depfile, pool->items[i].tmp_output
		};
		for (usize k = 0; k < sizeof(tmps) / sizeof(tmps[0]); ++k) {
			Result removed = fs_remove_file(tmps[k]);
			result_free(&removed); // a leftover is swept by `nour gc`
		}
	}
	return compiled;
}

// Jobs move when the array grows, so nothing may keep a pointer into `pool->items` across this.
static void pool_reserve(Arena *a, CompilePool *pool, usize more)
{
	if (pool->count + more <= pool->cap) {
		return;
	}
	usize cap = pool->cap ? pool->cap * 2 : 16;
	while (cap < pool->count + more) {
		cap *= 2;
	}
	CompileJob *items = arena_alloc(a, cap * sizeof(*items));
	if (pool->count) {
		memcpy(items, pool->items, pool->count * sizeof(*items));
	}
	pool->items = items;
	pool->cap = cap;
}

Result cache_find_objects(
	Arena *a, const CacheScope *scope, const char *flags, const char **srcs, usize count,
	CompilePool *pool, CachedObjects *out
) {
	const char *dir = cache_target_dir(a, scope);
	StoreDirs *store = arena_alloc(a, sizeof(*store));
	*store			  = (StoreDirs){
				   .object_ext = toolchain_is_msvc(scope->cc) ? ".obj" : ".o",
				   .objects	   = rnstr_path(a, dir, "objects", NULL),
				   .deps	   = rnstr_path(a, dir, "deps", NULL),
	   };
	Try(fs_create_dir(store->objects));
	Try(fs_create_dir(store->deps));
	Try(fs_list_dir(a, store->deps, &store->dep_names, &store->num_dep_names));

	*out = (CachedObjects){
		.objects  = arena_alloc(a, (count ? count : 1) * sizeof(*out->objects)),
		.depfiles = arena_alloc(a, (count ? count : 1) * sizeof(*out->depfiles)),
		.count	  = count,
	};

	pool_reserve(a, pool, count);
	for (usize i = 0; i < count; ++i) {
		ObjectEntry entry = {0};
		CompileJob	job;
		Try(find_object(a, scope, store, flags, srcs[i], i, &entry, &job));
		if (job.cmd) {
			job.out = out;
			pool->items[pool->count++] = job;
			continue;
		}
		out->objects[i] = entry.object;
		out->depfiles[i] = entry.depfile;
		out->reused++;
	}
	pool->sources += count;
	pool->reused += out->reused;
	return Ok(NULL);
}

/* ─── Archives and links ─── */

typedef struct {
	const char *subdir; // within the target's store
	const char *out_name; // file name of the output, which the entry's name derives from
	const char *key;
	const char *command; // runs up to the file being made
	const char *operands; // follows it
	bool		joined_output; // /OUT: takes its value in the same argument
	bool		debug_symbols;
} Publication;

static void cache_remove_temp(const char *path)
{
	if (path) {
		Result removed = fs_remove_file(path);
		result_free(&removed);
	}
}

static const char *
cache_quote_paths(Arena *a, const CacheScope *scope, const char **paths, usize count)
{
	strbuf_open(a);
	for (usize i = 0; i < count; ++i) {
		strbuf_printf(a, " %s", sh_quote(a, toolchain_path(scope->project_dir, paths[i])));
	}
	return strbuf_finish(a);
}

/* Ensures <target dir>/<subdir>/<stem>.<key><ext> exists, built by `command
 * <temporary path> operands`, and points `out_path` at it. */
static Result publish_artifact(
	Arena *a, const CacheScope *scope, const Publication *pub, const char *out_path,
	CachedArtifact *out
) {
	const char *dir = rnstr_path(a, cache_target_dir(a, scope), pub->subdir, NULL);
	Try(fs_create_dir(dir));

	const char *ext = strrchr(pub->out_name, '.');
	ext = ext ? ext : "";
	const char *stem =
		rnstr_sprintf(a, "%.*s", (int)(strlen(pub->out_name) - strlen(ext)), pub->out_name);
	const char *entry = rnstr_path(a, dir, rnstr_sprintf(a, "%s.%s%s", stem, pub->key, ext), NULL);

	const char *symbols = NULL;
	const char *symbol_name = NULL;
#ifdef _WIN32
	CacheLock lock = {.fd = -1};
	defer(cache_unlock, &lock);
	if (pub->debug_symbols) {
		// The executable and its PDB must come from the same linker invocation.
		Try(cache_lock_link(cache_target_dir(a, scope), &lock));
		symbol_name = rnstr_sprintf(a, "%s.pdb", stem);
		symbols = rnstr_path(a, dir, rnstr_sprintf(a, "%s.%s.pdb", stem, pub->key), NULL);
	}
#endif

	bool existed = entry_is_intact(entry) && (!symbols || fs_file_exists(symbols));
	if (!existed) {
		const char *tmp = fs_temp_path(a, entry);
		// `ar rcs` updates in place: a leftover would donate stale members.
		Try(fs_remove_file(tmp));
		defer(cache_remove_temp, tmp);

		const char *tmp_symbols = symbols ? fs_temp_path(a, symbols) : NULL;
		defer(cache_remove_temp, tmp_symbols);
		const char *debug = "";
		if (tmp_symbols) {
			Try(fs_remove_file(tmp_symbols));
			debug = rnstr_sprintf(
				a, " /DEBUG:FULL /PDB:%s /PDBALTPATH:%s",
				sh_quote(a, toolchain_path(scope->project_dir, tmp_symbols)),
				sh_quote(a, symbol_name)
			);
		}
		const char *cmd = rnstr_sprintf(
			a, "%s%s%s%s%s", pub->command, pub->joined_output ? "" : " ",
			sh_quote(a, toolchain_path(scope->project_dir, tmp)), debug, pub->operands
		);
		i32 status;
		Try(proc_run(cmd, NULL, &status));
		if (status) {
#ifdef _WIN32
			return Err(
				"target '%s': %s failed. Check PATH and the toolchain environment: %s",
				scope->target, pub->command, host_cc_hint(a)
			);
#else
			return Err(ERR_BUILD_FAILED, scope->target);
#endif
		}
		if (tmp_symbols) {
			// A raw linker flag may disable the PDB or send it to a user-chosen path.
			if (!fs_file_exists(tmp_symbols)) {
				Try(fs_write_file(tmp_symbols, ""));
			}
			// An interrupted rebuild must never pair the previous executable with a new PDB.
			Try(fs_remove_file(entry));
			Try(fs_rename(tmp_symbols, symbols));
		}
		Try(fs_rename(tmp, entry));
	}

	// The link is made in the cache, where `nour gc` sweeps leftovers.
	const char *tmp_link =
		fs_temp_path(a, rnstr_path(a, cache_target_dir(a, scope), path_basename(out_path), NULL));
	bool link_changed = false;
	Try(fs_swap_link(a, entry, out_path, tmp_link, &link_changed));
	bool symbols_changed = false;
	if (symbols && fs_file_nonempty(symbols)) {
		const char *out_symbols = rnstr_path(a, path_dirname(a, out_path), symbol_name, NULL);
		Try(fs_copy_file(a, symbols, out_symbols, &symbols_changed));
	}

	// An output that had to be repaired is a miss, though nothing was rebuilt.
	*out = (CachedArtifact){
		.entry	 = entry,
		.symbols = symbols,
		.reused	 = existed && !link_changed && !symbols_changed,
	};
	return Ok(NULL);
}

static int by_base_name(const void *x, const void *y)
{
	return strcmp(path_basename(*(const char *const *)x), path_basename(*(const char *const *)y));
}

Result cache_archive(
	Arena *a, const CacheScope *scope, const char *archive_name, const CachedObjects *objects,
	const char *out_path, CachedArtifact *out
) {
	// Object names carry their keys, so the sorted names identify the members.
	const char **members = arena_alloc(a, objects->count * sizeof(*members));
	memcpy(members, objects->objects, objects->count * sizeof(*members));
	qsort(members, objects->count, sizeof(*members), by_base_name);

	Hasher h;
	hasher_init(&h);
	hasher_feed_str(&h, "kind", "static");
	const char *archiver = scope->ar ? scope->ar : "ar";
#ifdef _WIN32
	if ((!scope->ar || strcmp(archiver, "lib.exe") == 0) && !fs_find_program(a, archiver)) {
		return Err(
			"cannot archive '%s': put '%s' on PATH (%s)", scope->target, archiver, host_cc_hint(a)
		);
	}
#endif
	bool librarian = toolchain_is_librarian(archiver);
	hasher_feed_str(&h, "ar", archiver);
	hasher_feed_str(&h, "name", scope->target);
	for (usize i = 0; i < objects->count; ++i) {
		hasher_feed_str(&h, "member", path_basename(members[i]));
	}

	Publication pub = {
		.subdir		   = "archives",
		.out_name	   = archive_name,
		.key		   = hasher_hex(a, &h),
		.command	   = rnstr_sprintf(a, "%s %s", archiver, librarian ? "/NOLOGO /OUT:" : "rcs"),
		.joined_output = librarian,
		.operands	   = cache_quote_paths(a, scope, members, objects->count),
	};
	return publish_artifact(a, scope, &pub, out_path, out);
}

Result cache_link(
	Arena *a, const CacheScope *scope, const LinkJob *job, const char *out_path, CachedArtifact *out
) {
	Hasher h;
	hasher_init(&h);
	hasher_feed_str(&h, "compiler", scope->compiler_id);
	hasher_feed_str(&h, "profile", scope->profile);
	hasher_feed_str(&h, "kind", (job->kind == LINK_SHARED) ? "shared" : "executable");
	hasher_feed_str(&h, "driver-args", job->driver_args);
	hasher_feed_str(&h, "flags", job->flags);
	hasher_feed_str(&h, "args", job->args);
#ifdef _WIN32
	if (job->debug_symbols) {
		hasher_feed_str(&h, "debug-symbols", "msvc-pdb");
	}
#endif
	for (usize i = 0; i < job->objects->count; ++i) {
		hasher_feed_str(&h, "object", path_basename(job->objects->objects[i]));
	}

	// A dependency's output links to a name carrying its key.
	for (usize i = 0; i < job->num_dep_outputs; ++i) {
#ifdef _WIN32
		// Windows publishes copies without symlink privileges.
		Try(hasher_feed_path(&h, "dependency", job->dep_outputs[i]));
#else
		const char *artifact = NULL;
		Try(fs_read_link(a, job->dep_outputs[i], &artifact));
		hasher_feed_str(&h, "dependency", path_basename(artifact));
#endif
	}

	// A prebuilt file has no key of its own: replacing it in place must relink.
	for (usize i = 0; i < job->num_prebuilt; ++i) {
		Try(hasher_feed_path(&h, "prebuilt", job->prebuilt[i]));
	}

	// Files handed to the linker by name, such as a prebuilt archive.
	for (usize i = 0; i < job->num_ldflags; ++i) {
		if (fs_file_exists(job->ldflags[i])) {
			Try(hasher_feed_path(&h, "ldflag-file", job->ldflags[i]));
		}
	}

	// The command may carry arguments, so `cc` is not quoted.
	Publication pub = {
		.subdir		   = (job->kind == LINK_SHARED) ? "shared" : "links",
		.out_name	   = job->out_name,
		.key		   = hasher_hex(a, &h),
		.command	   = toolchain_is_msvc(scope->cc) ?
							 "link.exe /NOLOGO /INCREMENTAL:NO /OUT:" :
							 rnstr_sprintf(a, "%s %s %s -o", scope->cc, job->driver_args, job->flags),
		.joined_output = toolchain_is_msvc(scope->cc),
		.debug_symbols = job->debug_symbols,
		.operands	   = rnstr_sprintf(
			 a, "%s%s", cache_quote_paths(a, scope, job->objects->objects, job->objects->count),
			 job->args
		 ),
	};
	return publish_artifact(a, scope, &pub, out_path, out);
}
