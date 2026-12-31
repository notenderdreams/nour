#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1 // struct stat nanosecond timestamps, hidden by _POSIX_C_SOURCE
#else
#define _XOPEN_SOURCE 700 // realpath, hidden by _POSIX_C_SOURCE alone
#endif

#include "fs.h"
#include "arena.h"
#include "utils.h"

#include <errno.h>
#include <string.h>
#ifdef _WIN32
#include "win_utf.h"
#endif

#define TEMP_MARKER ".tmp."

#ifndef _WIN32
#include <dirent.h>
#include <glob.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

bool fs_file_exists(const char *path)
{
	struct stat st;
	return (stat(path, &st) == 0 && S_ISREG(st.st_mode));
}

bool fs_is_executable(const char *path)
{
	return fs_file_exists(path) && access(path, X_OK) == 0;
}

// execv does not search PATH, so a bare name is looked up here. NULL when it is
// not found: execv would otherwise run a file of that name in the current directory.
const char *fs_find_program(Arena *a, const char *name)
{
	if (strchr(name, '/')) {
		return name;
	}
	const char *path = getenv("PATH");
	if (!path) {
		return NULL;
	}
	StrView rest = sv_fromc(path);
	for (bool more = true; more;) {
		StrView dir;
		more = sv_split(rest, ':', &dir, &rest);
		const char *candidate = rnstr_path(a, dir.len ? rnstr_sv_dup(a, dir) : ".", name, NULL);
		if (fs_is_executable(candidate)) {
			return candidate;
		}
	}
	return NULL;
}

bool fs_dir_exists(const char *path)
{
	struct stat st;
	return (stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

Result fs_enter_dir(const char *dir, FsHome *home)
{
	if (!getcwd(home->path, sizeof(home->path))) {
		home->path[0] = '\0'; // nowhere to return to
	}
	if (chdir(dir) != 0) {
		return Err(ERR_FILE_NOT_FOUND, dir);
	}
	return Ok(NULL);
}

void fs_leave_dir(FsHome *home)
{
	if (home->path[0] && chdir(home->path) != 0) {
		home->path[0] = '\0'; // it was removed meanwhile: stay
	}
}

Result fs_create_dir(const char *path)
{
	if (fs_dir_exists(path))
		return Ok(NULL);

	arena_scratch(a, 256);
	const char *cmd = rnstr_sprintf(&a, "mkdir -p %s", sh_quote(&a, path));
	i32 ret = system(cmd);

	if (ret != 0) {
		return Err(ERR_DIR_CREATE, path);
	}
	return Ok(NULL);
}

#endif

Result fs_write_file(const char *path, const char *content)
{
	FILE *f = fs_open(path, "wb");
	if (!f) {
		return Err(ERR_FILE_OPEN, path, strerror(errno));
	}
	bool failed = content && fputs(content, f) == EOF;
	if (fclose(f) || failed) {
		return Err(ERR_FILE_WRITE, path);
	}
	return Ok(NULL);
}

#ifndef _WIN32
Result fs_remove_dir(const char *path)
{
	if (!fs_dir_exists(path))
		return Ok(NULL);

	arena_scratch(a, 256);
	const char *cmd = rnstr_sprintf(&a, "rm -rf %s", sh_quote(&a, path));
	i32 ret = system(cmd);

	if (ret != 0) {
		return Err(ERR_FILE_REMOVE, path, "rm -rf failed");
	}
	return Ok(NULL);
}

Result fs_make_temp_dir(Arena *a, const char *prefix, const char **out)
{
	const char *tmp = getenv("TMPDIR");
	if (!tmp || !*tmp) {
		tmp = "/tmp";
	}
	// macOS's TMPDIR ends in a slash; a path with `//` would not match a normalized one.
	usize len = strlen(tmp);
	while (len > 1 && tmp[len - 1] == '/') {
		len--;
	}
	char *path = rnstr_sprintf(a, "%.*s/%sXXXXXX", (int)len, tmp, prefix);
	if (!mkdtemp(path)) {
		return Err(ERR_TEMP_DIR_CREATE, path, strerror(errno));
	}
	*out = path;
	return Ok(NULL);
}

static int by_name(const void *x, const void *y)
{
	return strcmp(*(const char *const *)x, *(const char *const *)y);
}

Result fs_list_dir(Arena *a, const char *path, const char ***out_names, usize *out_count)
{
	*out_names = NULL;
	*out_count = 0;

	DIR *d = opendir(path);
	if (!d) {
		return (errno == ENOENT) ? Ok(NULL) : Err(ERR_FILE_READ, path, strerror(errno));
	}

	usize cap = 16;
	const char **names = arena_alloc(a, cap * sizeof(*names));
	usize count = 0;
	for (struct dirent *e; (e = readdir(d));) {
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
			continue;
		}
		if (count == cap) {
			const char **grown = arena_alloc(a, cap * 2 * sizeof(*grown));
			memcpy(grown, names, count * sizeof(*names));
			names = grown;
			cap *= 2;
		}
		names[count++] = rnstr_dup(a, e->d_name);
	}
	closedir(d);

	qsort(names, count, sizeof(*names), by_name);
	*out_names = names;
	*out_count = count;
	return Ok(NULL);
}

#endif

#ifdef _WIN32
static bool fs_tree_dir(const char *path, u64 *size)
{
	arena_scratch(a, 512);
	WIN32_FILE_ATTRIBUTE_DATA data;
	*size = 0;
	if (!GetFileAttributesExW(win_wide(&a, path), GetFileExInfoStandard, &data) ||
		(data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
		return false;
	}
	*size = ((u64)data.nFileSizeHigh << 32) | data.nFileSizeLow;
	return (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}
#endif

u64 fs_tree_size(const char *path)
{
#ifdef _WIN32
	u64 size;
	if (!fs_tree_dir(path, &size)) {
		return size;
	}
#else
	struct stat st;
	if (lstat(path, &st) != 0) {
		return 0;
	}
	if (!S_ISDIR(st.st_mode)) {
		return (u64)st.st_size;
	}
#endif

	arena_scratch(a, 4096);
	const char **names = NULL;
	usize count = 0;
	Result r = fs_list_dir(&a, path, &names, &count);
	if (!r.ok) {
		result_free(&r);
		return 0;
	}
	u64 total = 0;
	for (usize i = 0; i < count; ++i) {
		total += fs_tree_size(rnstr_path(&a, path, names[i], NULL));
	}
	return total;
}

const char *fs_glob_escape(Arena *a, const char *path)
{
	strbuf_open(a);
	for (const char *p = path; *p; ++p) {
#ifdef _WIN32
		if (*p == '\\') {
			strbuf_putc(a, '/');
			continue;
		}
#endif
		if (strchr("*?[]\\", *p)) {
			strbuf_putc(a, '\\');
		}
		strbuf_putc(a, *p);
	}
	return strbuf_finish(a);
}

#ifndef _WIN32
Result fs_glob(Arena *a, const char *pattern, const char ***out_paths, usize *out_count)
{
	*out_paths = NULL;
	*out_count = 0;

	glob_t g;
	i32 rc = glob(pattern, 0, NULL, &g);
	if (rc == GLOB_NOMATCH) {
		return Ok(NULL);
	}
	if (rc != 0) {
		return Err(ERR_FILE_READ, pattern, rc == GLOB_NOSPACE ? "out of memory" : "read error");
	}
	defer(globfree, &g);

	const char **paths = arena_alloc(a, ((usize)g.gl_pathc + 1) * sizeof(*paths));
	if (!paths) {
		return Err(ERR_OUT_OF_MEMORY, (int)(((usize)g.gl_pathc + 1) * sizeof(*paths)));
	}
	for (usize i = 0; i < (usize)g.gl_pathc; ++i) {
		paths[i] = rnstr_dup(a, g.gl_pathv[i]);
	}
	*out_paths = paths;
	*out_count = (usize)g.gl_pathc;
	return Ok(NULL);
}

bool fs_file_nonempty(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

bool fs_mtime(const char *path, struct timespec *out)
{
	struct stat st;
	if (stat(path, &st)) {
		return false;
	}
#ifdef __APPLE__
	*out = st.st_mtimespec;
#else
	*out = st.st_mtim;
#endif
	return true;
}

bool fs_absolute(const char *path, char *out)
{
	return realpath(path, out) != NULL;
}

FILE *fs_open(const char *path, const char *mode)
{
	return fopen(path, mode);
}
#endif

bool fs_is_up_to_date(const char *output, const char *input)
{
	struct timespec out, in;
	if (!fs_mtime(output, &out) || !fs_mtime(input, &in)) {
		return false;
	}
	return out.tv_sec > in.tv_sec || (out.tv_sec == in.tv_sec && out.tv_nsec >= in.tv_nsec);
}

Result fs_read_file(Arena *a, const char *path, char **out)
{
	usize len;
	return fs_read_bytes(a, path, out, &len);
}

Result fs_read_bytes(Arena *a, const char *path, char **out, usize *out_len)
{
	FILE *f = fs_open(path, "rb");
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
	*out_len  = (usize)size;
	return Ok(NULL);
}

Result fs_read_from(Arena *a, const char *path, usize offset, char **out, usize *out_len)
{
	FILE *f = fs_open(path, "rb");
	if (!f) {
		return Err(ERR_FILE_OPEN, path, strerror(errno));
	}
	defer(fclose, f);

	long size = -1;
	if (fseek(f, 0, SEEK_END) || (size = ftell(f)) < 0) {
		return Err(ERR_FILE_READ, path, strerror(errno));
	}
	usize len = (usize)size > offset ? (usize)size - offset : 0;
	if (len && fseek(f, (long)offset, SEEK_SET)) {
		return Err(ERR_FILE_READ, path, strerror(errno));
	}
	char *buf = arena_alloc(a, len + 1);
	if (fread(buf, 1, len, f) != len) {
		return Err(ERR_FILE_READ, path, "short read");
	}
	buf[len] = '\0';
	*out	 = buf;
	*out_len = len;
	return Ok(NULL);
}

#ifndef _WIN32
Result fs_remove_file(const char *path)
{
	if (remove(path) && errno != ENOENT) {
		return Err(ERR_FILE_REMOVE, path, strerror(errno));
	}
	return Ok(NULL);
}

Result fs_rename(const char *from, const char *to)
{
	if (rename(from, to)) {
		return Err(ERR_FILE_RENAME, from, to, strerror(errno));
	}
	return Ok(NULL);
}

const char *fs_temp_path(Arena *a, const char *final_path)
{
	return rnstr_sprintf(a, "%s" TEMP_MARKER "%ld", final_path, (long)getpid());
}

bool fs_is_stale_temp(const char *name)
{
	const char *marker = strstr(name, TEMP_MARKER);
	if (!marker) {
		return false;
	}
	long pid = strtol(marker + strlen(TEMP_MARKER), NULL, 10);
	if (pid <= 0) {
		return true;
	}
	return kill((pid_t)pid, 0) != 0 && errno == ESRCH;
}

#endif

bool fs_is_temp(const char *name)
{
	return strstr(name, TEMP_MARKER) != NULL;
}

static void discard_file(const char *path)
{
	Result r = fs_remove_file(path);
	result_free(&r);
}

Result fs_write_file_atomic(Arena *a, const char *path, const char *content)
{
	const char *tmp = fs_temp_path(a, path);
	defer(discard_file, tmp);
	Try(fs_write_file(tmp, content));
	return fs_rename(tmp, path);
}

static bool same_bytes(Arena *a, const char *path, const char *data, usize size)
{
#ifdef _WIN32
	if (!fs_file_exists(path)) {
		return false;
	}
#else
	struct stat st;
	if (stat(path, &st) || !S_ISREG(st.st_mode) || (usize)st.st_size != size) {
		return false;
	}
#endif
	char *other;
	usize other_len;
	Result r = fs_read_bytes(a, path, &other, &other_len);
	if (!r.ok) {
		result_free(&r);
		return false;
	}
	return other_len == size && memcmp(data, other, size) == 0;
}

static Result write_bytes(const char *path, const char *data, usize size, u32 mode)
{
	FILE *f = fs_open(path, "wb");
	if (!f) {
		return Err(ERR_FILE_OPEN, path, strerror(errno));
	}
	bool ok = fwrite(data, 1, size, f) == size;
	ok = (fclose(f) == 0) && ok;
#ifdef _WIN32
	(void)mode;
#else
	ok = ok && !chmod(path, mode);
#endif
	if (!ok) {
		return Err(ERR_FILE_WRITE, path);
	}
	return Ok(NULL);
}

Result fs_copy_file(Arena *a, const char *from, const char *to, bool *out_changed)
{
	u32 mode = 0;
#ifndef _WIN32
	// The stat gives only the mode: the file may change size before it is read.
	struct stat st;
	if (stat(from, &st)) {
		return Err(ERR_FILE_READ, from, strerror(errno));
	}
	mode = st.st_mode & 07777;
#endif
	char *data;
	usize size;
	Try(fs_read_bytes(a, from, &data, &size));

	bool changed = !same_bytes(a, to, data, size);
	if (out_changed) {
		*out_changed = changed;
	}
	if (!changed) {
		return Ok(NULL);
	}

	const char *tmp = fs_temp_path(a, to);
	defer(discard_file, tmp);
	Try(write_bytes(tmp, data, size, mode));
	return fs_rename(tmp, to);
}

#ifndef _WIN32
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

Result fs_swap_link(
	Arena *a, const char *target, const char *link_path, const char *tmp, bool *out_changed
) {
	*out_changed = !link_points_to(link_path, target);
	if (!*out_changed) {
		return Ok(NULL);
	}

	Try(fs_remove_file(tmp));
	bool made = symlink(target, tmp) == 0 && rename(tmp, link_path) == 0;
	if (!made && errno == EXDEV) {
		Try(fs_remove_file(tmp));
		tmp = fs_temp_path(a, link_path);
		Try(fs_remove_file(tmp));
		made = symlink(target, tmp) == 0 && rename(tmp, link_path) == 0;
	}
	if (!made) {
		Result r = Err(ERR_FILE_WRITE, link_path);
		remove(tmp);
		return r;
	}
	if (!link_points_to(link_path, target)) {
		return Err(ERR_FILE_WRITE, link_path);
	}
	return Ok(NULL);
}

Result fs_read_link(Arena *a, const char *path, const char **out)
{
	char	target[PATH_MAX];
	ssize_t n = readlink(path, target, sizeof(target) - 1);
	if (n <= 0) {
		return Err(ERR_FILE_READ, path, "not a symbolic link");
	}
	target[n] = '\0';
	*out	  = rnstr_dup(a, target);
	return Ok(NULL);
}

#endif

Result fs_write_if_changed(Arena *a, const char *path, const char *content)
{
	// Left alone when unchanged, so its timestamp does not move.
	char *existing = NULL;
	Result read = fs_read_file(a, path, &existing);
	result_free(&read); // a missing file is simply written
	if (read.ok && strcmp(existing, content) == 0) {
		return Ok(NULL);
	}

	// Renamed into place so a concurrent build never reads a half-written file.
	return fs_write_file_atomic(a, path, content);
}

const char *fs_real_path(Arena *a, const char *path)
{
	char buf[PATH_MAX];
	return fs_absolute(path, buf) ? rnstr_dup(a, buf) : path;
}
