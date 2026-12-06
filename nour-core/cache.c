#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1 // struct stat nanosecond timestamps, hidden by _POSIX_C_SOURCE
#endif

#include "cache.h"
#include "fs.h"
#include "hash.h"
#include "utils.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void feed_str(Hasher *h, const char *label, const char *s)
{
	hasher_feed(h, label, s, strlen(s));
}

Result cache_compiler_id(Arena *a, const char *cc, const char **out_id)
{
	FILE *p = popen(rnstr_sprintf(a, "%s --version", cc), "r");
	if (!p) {
		return Err("cannot identify compiler '%s': %s", cc, strerror(errno));
	}

	char version[4096];
	usize len = fread(version, 1, sizeof(version), p);
	while (fgetc(p) != EOF) {
		// drain so the child never sees a broken pipe
	}
	if (pclose(p)) {
		return Err("cannot identify compiler '%s': '--version' failed", cc);
	}

	Hasher h;
	hasher_init(&h);
	feed_str(&h, "cc", cc);
	hasher_feed(&h, "cc-version", version, len);
	*out_id = hasher_hex(a, &h);
	return Ok(NULL);
}

static Result read_text(Arena *a, const char *path, char **out)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		return Err(ERR_FILE_OPEN, path, strerror(errno));
	}
	defer(fclose, f);

	long size = -1;
	if (fseek(f, 0, SEEK_END) || (size = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) {
		return Err(ERR_FILE_READ, path, strerror(errno));
	}
	char *buf = arena_alloc(a, (usize)size + 1);
	if (fread(buf, 1, (usize)size, f) != (usize)size) {
		return Err(ERR_FILE_READ, path, "short read");
	}
	buf[size] = '\0';
	*out	  = buf;
	return Ok(NULL);
}

static usize continuation_len(const char *s)
{
	if (s[0] != '\\')
		return 0;
	if (s[1] == '\n')
		return 2;
	return (s[1] == '\r' && s[2] == '\n') ? 3 : 0;
}

static bool is_blank(char c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

/* Next prerequisite of a make-style rule (GNU and clang depfiles), unescaped in
 * place. NULL at the end of the rule. */
static const char *depfile_next(char **cursor)
{
	char *r = *cursor;
	for (usize n; (n = continuation_len(r)) || is_blank(*r);) {
		r += n ? n : 1;
	}
	if (*r == '\0' || *r == '\n') {
		return NULL;
	}

	char *start = r;
	char *w = r;
	while (*r && *r != '\n' && !is_blank(*r) && !continuation_len(r)) {
		bool escaped = (r[0] == '\\' && (r[1] == ' ' || r[1] == '#' || r[1] == '\\')) ||
					   (r[0] == '$' && r[1] == '$');
		r += escaped;
		*w++ = *r++;
	}

	// Consume the separator before terminating, since `w` may equal `r`. A
	// newline is left alone: it (or the NUL replacing it) ends the rule.
	usize n = continuation_len(r);
	r += n ? n : (is_blank(*r) ? 1 : 0);
	*cursor = r;
	*w		= '\0';
	return start;
}

static bool
modified_between(const char *path, const struct timespec *start, const struct timespec *end)
{
	struct stat st;
	if (stat(path, &st)) {
		return false;
	}
#ifdef __APPLE__
	struct timespec m = st.st_mtimespec;
#else
	struct timespec m = st.st_mtim;
#endif
	bool after_start =
		m.tv_sec > start->tv_sec || (m.tv_sec == start->tv_sec && m.tv_nsec >= start->tv_nsec);
	bool before_end =
		m.tv_sec < end->tv_sec || (m.tv_sec == end->tv_sec && m.tv_nsec <= end->tv_nsec);
	// A timestamp beyond `end` is a skewed clock, not an edit we raced with.
	return after_start && before_end;
}

/* Object key: the base fields plus every dependency the depfile lists. `*out_key`
 * stays NULL when a listed dependency no longer exists.
 *
 * With `compile_start`, a dependency modified since then is an error: the
 * compiler may have read it either side of the edit, so the object cannot be
 * trusted to match its key. The check runs after every dependency is hashed. An
 * edit before that point is caught here; one after it leaves the key describing
 * what the compiler read, which is still correct. */
static Result dependency_key(
	Arena *a, Hasher base, const char *depfile, const struct timespec *compile_start,
	const char **out_key, const char **out_closure_id
) {
	*out_key = NULL;
	Hasher closure;
	hasher_init(&closure);

	char *text = NULL;
	Try(read_text(a, depfile, &text));

	// Skip the rule target: it ends at the first ':' followed by a separator.
	char *cur = text;
	while (*cur && !(*cur == ':' && (cur[1] == '\0' || strchr(" \t\r\n\\", cur[1])))) {
		cur++;
	}
	if (!*cur) {
		return Err(ERR_FILE_READ, depfile, "not a dependency file");
	}
	cur++;

	// No more entries than separators in the text.
	const char **deps = arena_alloc(a, (strlen(cur) / 2 + 1) * sizeof(*deps));
	usize count = 0;
	for (const char *dep; (dep = depfile_next(&cur));) {
		if (!fs_file_exists(dep)) {
			return Ok(NULL);
		}
		feed_str(&base, "dep-path", dep);
		Try(hasher_feed_path(&base, "dep", dep));
		feed_str(&closure, "dep-path", dep);
		deps[count++] = dep;
	}

	if (compile_start) {
		struct timespec end;
		clock_gettime(CLOCK_REALTIME, &end);
		for (usize i = 0; i < count; ++i) {
			if (modified_between(deps[i], compile_start, &end)) {
				return Err("'%s' changed while compiling; run the build again", deps[i]);
			}
		}
	}

	*out_key = hasher_hex(a, &base);
	if (out_closure_id) {
		*out_closure_id = hasher_hex(a, &closure);
	}
	return Ok(NULL);
}

// Entries are renamed into place whole, so an empty one was damaged afterwards.
static bool entry_ok(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

static bool is_plain_assembly(const char *path)
{
	usize n = strlen(path);
	return n > 2 && strcmp(path + n - 2, ".s") == 0;
}

typedef struct {
	const char	*objects; // directories of the target's store
	const char	*deps;
	const char **dep_names; // what `deps` held when the build started
	usize		 num_dep_names;
} Store;

static Result cached_object(
	Arena *a, const CacheScope *scope, const Store *store, const char *flags, const char *src,
	const char **out_obj, const char **out_dep, bool *out_hit
) {
	usize root_len = strlen(scope->project_dir);
	const char *rel = (strncmp(src, scope->project_dir, root_len) == 0 && src[root_len] == '/') ?
						  src + root_len + 1 :
						  src;
	const char *base_name = strrchr(src, '/');
	base_name = base_name ? base_name + 1 : src;
	const char *dot = strrchr(base_name, '.');
	const char *stem = rnstr_sprintf(
		 a, "%.*s", (int)(dot ? (usize)(dot - base_name) : strlen(base_name)), base_name
	 );

	Hasher base;
	hasher_init(&base);
	feed_str(&base, "compiler", scope->compiler_id);
	feed_str(&base, "profile", scope->profile);
	feed_str(&base, "flags", flags);
	feed_str(&base, "source-path", rel);
	Try(hasher_feed_path(&base, "source", src));

	// Depfiles are named by what is known before compiling, then by the header
	// set they record. One source can have several, so undoing an edit that
	// changed its includes finds the older one.
	const char *depfile_prefix = rnstr_sprintf(a, "%s.%s.", stem, hasher_hex(a, &base));
	for (usize i = 0; i < store->num_dep_names; ++i) {
		const char *name = store->dep_names[i];
		if (strncmp(name, depfile_prefix, strlen(depfile_prefix)) || strstr(name, ".tmp.")) {
			continue;
		}
		const char *depfile = rnstr_path(a, store->deps, name, NULL);
		const char *key = NULL;
		Result known = dependency_key(a, base, depfile, NULL, &key, NULL);
		if (!known.ok) {
			result_free(&known); // unreadable or malformed record: ignore it
			continue;
		}
		const char *obj = key ? rnstr_sprintf(a, "%s/%s.%s.o", store->objects, stem, key) : NULL;
		if (obj && entry_ok(obj)) {
			*out_obj = obj;
			*out_dep = depfile;
			*out_hit = true;
			return Ok(NULL);
		}
	}

	const char *tmp_obj = rnstr_sprintf(a, "%s/%s.tmp.%ld.o", store->objects, stem, (long)getpid());
	const char *tmp_dep = rnstr_sprintf(a, "%s/%s.tmp.%ld.d", store->deps, stem, (long)getpid());
	// Whatever a failed step leaves behind; after the renames these are gone.
	defer(remove, tmp_obj);
	defer(remove, tmp_dep);

	const char *cmd = rnstr_sprintf(
		a, "%s -c %s -o %s -MMD -MF %s %s", scope->cc, sh_quote(a, src), sh_quote(a, tmp_obj),
		sh_quote(a, tmp_dep), flags
	);
	struct timespec compile_start;
	clock_gettime(CLOCK_REALTIME, &compile_start);
	if (system(cmd)) {
		return Err(ERR_BUILD_FAILED, scope->target);
	}

	// Plain assembly is not preprocessed, so the compiler writes no depfile.
	if (!fs_file_exists(tmp_dep) && is_plain_assembly(src)) {
		Try(fs_write_file(tmp_dep, "asm:\n"));
	}

	// Key from the closure this compile saw, never the previous one.
	const char *key = NULL;
	const char *closure_id = NULL;
	Try(dependency_key(a, base, tmp_dep, &compile_start, &key, &closure_id));
	if (!key) {
		return Err("a dependency of '%s' disappeared while compiling", src);
	}
	const char *depfile = rnstr_sprintf(a, "%s/%s%s.d", store->deps, depfile_prefix, closure_id);
	const char *obj = rnstr_sprintf(a, "%s/%s.%s.o", store->objects, stem, key);
	if (rename(tmp_obj, obj)) {
		return Err(ERR_FILE_WRITE, obj);
	}
	if (rename(tmp_dep, depfile)) {
		return Err(ERR_FILE_WRITE, depfile);
	}

	*out_obj = obj;
	*out_dep = depfile;
	*out_hit = false;
	return Ok(NULL);
}

static const char *target_dir(Arena *a, const CacheScope *scope)
{
	return rnstr_sprintf(
		a, "%s/.nour/cache/%s/%s-%s", scope->project_dir, scope->profile, scope->kind, scope->target
	);
}

Result cache_objects(
	Arena *a, const CacheScope *scope, const char *flags, const char **srcs, usize count,
	const char **out_objs, const char **out_deps, usize *out_reused
) {
	const char *dir = target_dir(a, scope);
	Store store = {
			  .objects = rnstr_path(a, dir, "objects", NULL),
			  .deps	   = rnstr_path(a, dir, "deps", NULL),
	  };
	Try(fs_create_dir(store.objects));
	Try(fs_create_dir(store.deps));
	Try(fs_list_dir(a, store.deps, &store.dep_names, &store.num_dep_names));

	*out_reused = 0;
	for (usize i = 0; i < count; ++i) {
		bool hit = false;
		Try(cached_object(a, scope, &store, flags, srcs[i], &out_objs[i], &out_deps[i], &hit));
		*out_reused += hit;
	}
	return Ok(NULL);
}

// Swaps `link_path` to point at `target` in one step; a no-op if it already does.
// True when `link_path` is a symlink to `target`.
static bool link_points_to(const char *link_path, const char *target)
{
	char	current[PATH_MAX];
	ssize_t n = readlink(link_path, current, sizeof(current) - 1);
	if (n <= 0) {
		return false;
	}
	current[n] = '\0';
	return strcmp(current, target) == 0;
}

// Swaps `link_path` to point at `target` in one step. `*out_changed` is false
// when it already did. The new link is made at `tmp` first: inside the cache,
// where `nour gc` sweeps leftovers, unless the output directory is on another
// filesystem and the rename cannot cross to it.
static Result publish_link(
	Arena *a, const char *target, const char *link_path, const char *tmp, bool *out_changed
) {
	*out_changed = !link_points_to(link_path, target);
	if (!*out_changed) {
		return Ok(NULL);
	}

	remove(tmp);
	if (symlink(target, tmp) || rename(tmp, link_path)) {
		bool crossing = errno == EXDEV;
		remove(tmp);
		if (crossing) {
			tmp = rnstr_sprintf(a, "%s.tmp.%ld", link_path, (long)getpid());
			remove(tmp);
		}
		if (!crossing || symlink(target, tmp) || rename(tmp, link_path)) {
			remove(tmp);
			return Err(ERR_FILE_WRITE, link_path);
		}
	}
	if (!link_points_to(link_path, target)) {
		return Err(ERR_FILE_WRITE, link_path);
	}
	return Ok(NULL);
}

static const char *path_base(const char *path)
{
	const char *slash = strrchr(path, '/');
	return slash ? slash + 1 : path;
}

/* Ensures <target dir>/<subdir>/<stem>.<key><ext> exists and points `out_path`
 * at it. A missing entry is built by `<before> <temporary path><after>`. */
static Result publish_artifact(
	Arena *a, const CacheScope *scope, const char *subdir, const char *out_name, const char *key,
	const char *before, const char *after, const char *out_path, bool *out_reused,
	const char **out_entry
) {
	const char *dir = rnstr_path(a, target_dir(a, scope), subdir, NULL);
	Try(fs_create_dir(dir));

	const char *dot = strrchr(out_name, '.');
	const char *ext = dot ? dot : "";
	const char *stem = rnstr_sprintf(a, "%.*s", (int)(strlen(out_name) - strlen(ext)), out_name);
	const char *entry = rnstr_sprintf(a, "%s/%s.%s%s", dir, stem, key, ext);

	*out_reused = entry_ok(entry);
	if (!*out_reused) {
		const char *tmp = rnstr_sprintf(a, "%s/%s.tmp.%ld%s", dir, stem, (long)getpid(), ext);
		// `ar rcs` updates in place: a leftover would donate stale members.
		if (remove(tmp) && errno != ENOENT) {
			return Err(ERR_FILE_WRITE, tmp);
		}
		defer(remove, tmp);

		if (system(rnstr_sprintf(a, "%s %s%s", before, sh_quote(a, tmp), after))) {
			return Err(ERR_BUILD_FAILED, scope->target);
		}
		if (rename(tmp, entry)) {
			return Err(ERR_FILE_WRITE, entry);
		}
	}

	*out_entry = entry;

	// A link that had to be repaired is a miss, though nothing was rebuilt.
	bool link_changed = false;
	const char *tmp_link =
		rnstr_sprintf(a, "%s/%s.tmp.%ld", target_dir(a, scope), out_name, (long)getpid());
	Try(publish_link(a, entry, out_path, tmp_link, &link_changed));
	*out_reused = *out_reused && !link_changed;
	return Ok(NULL);
}

static int by_base_name(const void *a, const void *b)
{
	return strcmp(path_base(*(const char *const *)a), path_base(*(const char *const *)b));
}

Result cache_archive(
	Arena *a, const CacheScope *scope, const char *archive_name, const char **objs, usize count,
	const char *out_path, bool *out_reused, const char **out_entry
) {
	// Object names carry their keys, so the sorted names identify the members.
	const char **members = arena_alloc(a, count * sizeof(*members));
	memcpy(members, objs, count * sizeof(*members));
	qsort(members, count, sizeof(*members), by_base_name);

	Hasher h;
	hasher_init(&h);
	feed_str(&h, "kind", "static");
	feed_str(&h, "name", scope->target);
	for (usize i = 0; i < count; ++i) {
		feed_str(&h, "member", path_base(members[i]));
	}
	strbuf_open(a);
	for (usize i = 0; i < count; ++i) {
		strbuf_printf(a, " %s", sh_quote(a, members[i]));
	}
	const char *member_args = strbuf_finish(a);

	return publish_artifact(
		a, scope, "archives", archive_name, hasher_hex(a, &h), "ar rcs", member_args, out_path,
		out_reused, out_entry
	);
}

Result cache_link(
	Arena *a, const CacheScope *scope, const LinkJob *job, const char *out_path, bool *out_reused,
	const char **out_entry
) {
	Hasher h;
	hasher_init(&h);
	feed_str(&h, "compiler", scope->compiler_id);
	feed_str(&h, "profile", scope->profile);
	feed_str(&h, "mode", job->mode);
	feed_str(&h, "flags", job->flags);
	feed_str(&h, "args", job->args);
	for (usize i = 0; i < job->num_objs; ++i) {
		feed_str(&h, "object", path_base(job->objs[i]));
	}

	// A dependency's output links to a name carrying its key.
	for (usize i = 0; i < job->num_dep_outputs; ++i) {
		char	artifact[PATH_MAX];
		ssize_t n = readlink(job->dep_outputs[i], artifact, sizeof(artifact) - 1);
		if (n <= 0) {
			return Err(ERR_FILE_READ, job->dep_outputs[i], "dependency output is not a link");
		}
		artifact[n] = '\0';
		feed_str(&h, "dependency", path_base(artifact));
	}

	// Files handed to the linker by name, such as a prebuilt archive.
	for (usize i = 0; i < job->num_ldflags; ++i) {
		if (fs_file_exists(job->ldflags[i])) {
			Try(hasher_feed_path(&h, "ldflag-file", job->ldflags[i]));
		}
	}

	strbuf_open(a);
	for (usize i = 0; i < job->num_objs; ++i) {
		strbuf_printf(a, " %s", sh_quote(a, job->objs[i]));
	}
	strbuf_append(a, job->args);
	const char *after = strbuf_finish(a);
	const char *before = rnstr_sprintf(a, "%s%s %s -o", scope->cc, job->mode, job->flags);

	const char *subdir = job->mode[0] ? "shared" : "links";
	return publish_artifact(
		a, scope, subdir, job->out_name, hasher_hex(a, &h), before, after, out_path, out_reused,
		out_entry
	);
}

#define LIVE_FILE "live"

static Result lock_project(const char *project_dir, i32 operation, CacheLock *out_lock)
{
	arena_scratch(a, 512);
	const char *dot_nour = rnstr_path(&a, project_dir, ".nour", NULL);
	Try(fs_create_dir(dot_nour));

	const char *path = rnstr_path(&a, dot_nour, "lock", NULL);
	i32 fd = open(path, O_RDWR | O_CREAT, 0644);
	if (fd < 0) {
		return Err(ERR_FILE_OPEN, path, strerror(errno));
	}
	if (flock(fd, operation)) {
		close(fd);
		return Err(ERR_BUILD_RUNNING, project_dir);
	}
	out_lock->fd = fd;
	return Ok(NULL);
}

Result cache_lock_build(const char *project_dir, CacheLock *out_lock)
{
	return lock_project(project_dir, LOCK_SH, out_lock);
}

void cache_unlock(CacheLock *lock)
{
	if (lock->fd >= 0) {
		close(lock->fd); // closing drops the lock
		lock->fd = -1;
	}
}

static const char *relative_to(const char *dir, const char *path)
{
	usize n = strlen(dir);
	return (strncmp(path, dir, n) == 0 && path[n] == '/') ? path + n + 1 : NULL;
}

Result cache_commit(
	Arena *a, const CacheScope *scope, const char **objs, const char **deps, usize count,
	const char *artifact
) {
	const char *dir = target_dir(a, scope);

	strbuf_open(a);
	const char *rel = relative_to(dir, artifact);
	if (rel) {
		strbuf_printf(a, "%s\n", rel);
	}
	for (usize i = 0; i < count; ++i) {
		for (usize k = 0; k < 2; ++k) {
			rel = relative_to(dir, k ? deps[i] : objs[i]);
			if (rel) {
				strbuf_printf(a, "%s\n", rel);
			}
		}
	}
	const char *text = strbuf_finish(a);

	// Renamed into place: a reader never sees half a list.
	const char *live = rnstr_sprintf(a, "%s/%s", dir, LIVE_FILE);
	const char *tmp = rnstr_sprintf(a, "%s.tmp.%ld", live, (long)getpid());
	Try(fs_write_file(tmp, text));
	defer(remove, tmp);
	if (rename(tmp, live)) {
		return Err(ERR_FILE_WRITE, live);
	}
	return Ok(NULL);
}

static int by_string(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

// Names `<stem>.tmp.<pid>[.ext]`: stale when no such process runs.
static bool is_dead_temporary(const char *name)
{
	const char *t = strstr(name, ".tmp.");
	if (!t) {
		return false;
	}
	long pid = strtol(t + 5, NULL, 10);
	if (pid <= 0) {
		return true;
	}
	return kill((pid_t)pid, 0) != 0 && errno == ESRCH;
}

static bool has_temporary_marker(const char *name)
{
	return strstr(name, ".tmp.") != NULL;
}

static Result remove_entry(const char *path, usize *removed)
{
	if (remove(path)) {
		return Err("cannot remove '%s': %s", path, strerror(errno));
	}
	(*removed)++;
	return Ok(NULL);
}

static Result gc_target(Arena *a, const char *dir, usize *removed)
{
	static const char *const SUBDIRS[] = {"objects", "deps", "archives", "links", "shared"};

	// The last successful build's list, sorted for lookup. None: nothing is
	// known to be unused, so only temporaries are swept.
	char *text = NULL;
	const char **live = NULL;
	usize num_live = 0;
	bool have_live = false;
	Result read = read_text(a, rnstr_sprintf(a, "%s/%s", dir, LIVE_FILE), &text);
	result_free(&read); // a missing list is expected, not an error
	if (read.ok) {
		have_live = true;
		for (char *line = text; *line;) {
			char *end = strchr(line, '\n');
			if (!end) {
				break;
			}
			*end			 = '\0';
			live = realloc(live, (num_live + 1) * sizeof(*live));
			live[num_live++] = line;
			line = end + 1;
		}
		qsort(live, num_live, sizeof(*live), by_string);
	}

	Result result = Ok(NULL);
	DIR *top = opendir(dir);
	for (struct dirent *e; top && result.ok && (e = readdir(top));) {
		if (has_temporary_marker(e->d_name) && is_dead_temporary(e->d_name)) {
			result = remove_entry(rnstr_sprintf(a, "%s/%s", dir, e->d_name), removed);
		}
	}
	if (top) {
		closedir(top);
	}

	for (usize s = 0; s < sizeof(SUBDIRS) / sizeof(SUBDIRS[0]) && result.ok; ++s) {
		const char *sub = rnstr_sprintf(a, "%s/%s", dir, SUBDIRS[s]);
		DIR *d = opendir(sub);
		for (struct dirent *e; d && result.ok && (e = readdir(d));) {
			if (e->d_name[0] == '.') {
				continue;
			}
			const char *rel = rnstr_sprintf(a, "%s/%s", SUBDIRS[s], e->d_name);
			bool stale;
			if (has_temporary_marker(e->d_name)) {
				stale = is_dead_temporary(e->d_name);
			} else {
				stale = have_live && !bsearch(&rel, live, num_live, sizeof(*live), by_string);
			}
			if (stale) {
				result = remove_entry(rnstr_sprintf(a, "%s/%s", dir, rel), removed);
			}
		}
		if (d) {
			closedir(d);
		}
	}

	free(live);
	return result;
}

// Temporary files of dead builds in .nour/config/<profile>/<target>/nour.
static Result gc_generated_headers(Arena *a, const char *project_dir, usize *removed)
{
	const char *root = rnstr_path(a, project_dir, ".nour", "config", NULL);

	const char **profiles = NULL;
	usize num_profiles = 0;
	Try(fs_list_dir(a, root, &profiles, &num_profiles));
	for (usize p = 0; p < num_profiles; ++p) {
		const char	*profile_dir = rnstr_path(a, root, profiles[p], NULL);
		const char **targets = NULL;
		usize num_targets = 0;
		Try(fs_list_dir(a, profile_dir, &targets, &num_targets));
		for (usize t = 0; t < num_targets; ++t) {
			const char	*dir = rnstr_path(a, profile_dir, targets[t], "nour", NULL);
			const char **names = NULL;
			usize num_names = 0;
			Try(fs_list_dir(a, dir, &names, &num_names));
			for (usize n = 0; n < num_names; ++n) {
				if (is_dead_temporary(names[n])) {
					Try(remove_entry(rnstr_path(a, dir, names[n], NULL), removed));
				}
			}
		}
	}
	return Ok(NULL);
}

Result cache_gc(const char *project_dir, usize *out_removed)
{
	arena_scratch(a, 16 * 1024);
	*out_removed = 0;

	// Nothing was ever built here: leave the directory as it is.
	if (!fs_dir_exists(rnstr_path(&a, project_dir, ".nour", NULL))) {
		return Ok(NULL);
	}

	CacheLock lock __attribute__((cleanup(cache_unlock))) = CACHE_LOCK_NONE;
	Try(lock_project(project_dir, LOCK_EX | LOCK_NB, &lock));

	// Left by builds from before objects were stored in the cache.
	const char *legacy = rnstr_sprintf(&a, "%s/.nour/obj", project_dir);
	if (fs_dir_exists(legacy)) {
		Try(fs_remove_dir(legacy));
		(*out_removed)++;
	}

	Try(gc_generated_headers(&a, project_dir, out_removed));

	const char *root = rnstr_sprintf(&a, "%s/.nour/cache", project_dir);
	DIR *profiles = opendir(root);
	for (struct dirent *p; profiles && (p = readdir(profiles));) {
		if (p->d_name[0] == '.') {
			continue;
		}
		const char *profile_dir = rnstr_sprintf(&a, "%s/%s", root, p->d_name);
		DIR *targets = opendir(profile_dir);
		for (struct dirent *t; targets && (t = readdir(targets));) {
			if (t->d_name[0] == '.') {
				continue;
			}
			Result r =
				gc_target(&a, rnstr_sprintf(&a, "%s/%s", profile_dir, t->d_name), out_removed);
			if (!r.ok) {
				closedir(targets);
				closedir(profiles);
				return r;
			}
		}
		if (targets) {
			closedir(targets);
		}
	}
	if (profiles) {
		closedir(profiles);
	}
	return Ok(NULL);
}
