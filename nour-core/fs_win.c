#ifdef _WIN32

#include "fs.h"
#include "utils.h"
#include "win_utf.h"

#include <errno.h>
#include <io.h>
#include <fcntl.h>
#include <string.h>

static char *slash_path(Arena *a, const wchar_t *path)
{
	char *s = win_utf8(a, path);
	for (char *p = s; *p; ++p) {
		if (*p == '\\') {
			*p = '/';
		}
	}
	return s;
}

static DWORD attributes(const char *path)
{
	arena_scratch(a, 512);
	return GetFileAttributesW(win_wide(&a, path));
}

static bool missing(DWORD error)
{
	return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

bool fs_dir_exists(const char *path)
{
	DWORD attr = attributes(path);
	return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

bool fs_file_exists(const char *path)
{
	DWORD attr = attributes(path);
	return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

bool fs_is_executable(const char *path)
{
	return fs_file_exists(path);
}

const char *fs_find_program(Arena *a, const char *name)
{
	if (strpbrk(name, "/\\:")) {
		if (fs_file_exists(name)) {
			return name;
		}
		const char *exe = rnstr_sprintf(a, "%s.exe", name);
		return fs_file_exists(exe) ? exe : NULL;
	}
	const wchar_t *path = _wgetenv(L"PATH");
	if (!path) {
		return NULL;
	}
	StrView rest = sv_fromc(win_utf8(a, path));
	while (rest.len) {
		StrView dir;
		sv_split(rest, ';', &dir, &rest);
		if (dir.len >= 2 && dir.data[0] == '"' && dir.data[dir.len - 1] == '"') {
			dir = sv_sub(dir, 1, dir.len - 2);
		}
		if (!dir.len) {
			continue;
		}
		const char *file = rnstr_path(a, rnstr_sv_dup(a, dir), name, NULL);
		if (!strrchr(name, '.')) {
			file = rnstr_sprintf(a, "%s.exe", file);
		}
		if (fs_file_exists(file)) {
			return file;
		}
	}
	return NULL;
}

bool fs_absolute(const char *path, char *out)
{
	arena_scratch(a, 512);
	wchar_t buf[PATH_MAX];
	const wchar_t *src = win_wide(&a, path);
	if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) {
		return false;
	}
	DWORD len = GetFullPathNameW(src, PATH_MAX, buf, NULL);
	if (!len || len >= PATH_MAX) {
		return false;
	}
	const char *full = slash_path(&a, buf);
	if (strlen(full) >= PATH_MAX) {
		return false;
	}
	strcpy(out, full);
	return true;
}

Result fs_enter_dir(const char *dir, FsHome *home)
{
	arena_scratch(a, 512);
	if (!fs_absolute(".", home->path) || !SetCurrentDirectoryW(win_wide(&a, dir))) {
		return Err(ERR_FILE_NOT_FOUND, dir);
	}
	return Ok(NULL);
}

void fs_leave_dir(FsHome *home)
{
	arena_scratch(a, 512);
	if (home->path[0] && !SetCurrentDirectoryW(win_wide(&a, home->path))) {
		home->path[0] = '\0';
	}
}

FILE *fs_open(const char *path, const char *mode)
{
	arena_scratch(a, 512);
	const wchar_t *wide = win_wide(&a, path);
	if (strcmp(mode, "rb") != 0) {
		return _wfopen(wide, win_wide(&a, mode));
	}
	// Readers of a cached generation must allow another process to rename its replacement.
	HANDLE file = CreateFileW(
		wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL
	);
	if (file == INVALID_HANDLE_VALUE) {
		errno = missing(GetLastError()) ? ENOENT : EACCES;
		return NULL;
	}
	i32 fd = _open_osfhandle((intptr_t)file, _O_RDONLY | _O_BINARY | _O_NOINHERIT);
	if (fd == -1) {
		CloseHandle(file);
		return NULL;
	}
	FILE *stream = _fdopen(fd, mode);
	if (!stream) {
		_close(fd);
	}
	return stream;
}

Result fs_create_dir(const char *path)
{
	if (fs_dir_exists(path)) {
		return Ok(NULL);
	}
	arena_scratch(a, 512);
	wchar_t *dir = win_wide(&a, path);
	for (wchar_t *p = dir;; ++p) {
		if (*p && *p != '/' && *p != '\\') {
			continue;
		}
		wchar_t sep = *p;
		*p			= 0;
		if (p > dir && p[-1] != ':' && !CreateDirectoryW(dir, NULL) &&
			GetLastError() != ERROR_ALREADY_EXISTS) {
			return Err(ERR_DIR_CREATE, path);
		}
		*p = sep;
		if (!sep) {
			break;
		}
	}
	return fs_dir_exists(path) ? Ok(NULL) : Err(ERR_DIR_CREATE, path);
}

Result fs_remove_dir(const char *path)
{
	arena_scratch(a, 2048);
	DWORD attr = attributes(path);
	if (attr == INVALID_FILE_ATTRIBUTES) {
		return missing(GetLastError()) ? Ok(NULL) : Err(ERR_FILE_REMOVE, path, "access denied");
	}
	if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
		return Err(ERR_FILE_REMOVE, path, "expected a directory");
	}
	// A junction is a directory entry. Never descend into its destination during clean.
	if (!(attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
		const char **names;
		usize count;
		Try(fs_list_dir(&a, path, &names, &count));
		for (usize i = 0; i < count; ++i) {
			const char *child = rnstr_path(&a, path, names[i], NULL);
			if (fs_dir_exists(child)) {
				Try(fs_remove_dir(child));
			} else {
				Try(fs_remove_file(child));
			}
		}
	}
	if (!RemoveDirectoryW(win_wide(&a, path)) && !missing(GetLastError())) {
		return Err(ERR_FILE_REMOVE, path, "directory is locked or not empty");
	}
	return Ok(NULL);
}

Result fs_make_temp_dir(Arena *a, const char *prefix, const char **out)
{
	wchar_t tmp[PATH_MAX];
	DWORD	n = GetTempPathW(PATH_MAX, tmp);
	if (!n || n >= PATH_MAX) {
		return Err(ERR_TEMP_DIR_CREATE, prefix, "cannot locate the temporary directory");
	}
	const char *dir = slash_path(a, tmp);
	for (u32 i = 0; i < 128; ++i) {
		const char *path = rnstr_sprintf(
			a, "%s%s%lu-%lu-%u", dir, prefix, GetCurrentProcessId(), GetTickCount(), i
		);
		if (CreateDirectoryW(win_wide(a, path), NULL)) {
			*out = path;
			return Ok(NULL);
		}
		if (GetLastError() != ERROR_ALREADY_EXISTS) {
			break;
		}
	}
	return Err(ERR_TEMP_DIR_CREATE, dir, "cannot create a private directory");
}

typedef struct {
	const char **items;
	usize		 count;
	usize		 cap;
} Paths;

static void append_path(Arena *a, Paths *paths, const char *s)
{
	if (paths->count == paths->cap) {
		paths->cap = paths->cap ? paths->cap * 2 : 16;
		const char **grown = arena_alloc(a, paths->cap * sizeof(*grown));
		if (paths->count) {
			memcpy(grown, paths->items, paths->count * sizeof(*grown));
		}
		paths->items = grown;
	}
	paths->items[paths->count++] = s;
}

static int by_name(const void *x, const void *y)
{
	return strcmp(*(const char *const *)x, *(const char *const *)y);
}

Result fs_list_dir(Arena *a, const char *path, const char ***out_names, usize *out_count)
{
	*out_count = 0;
	*out_names = NULL;
	WIN32_FIND_DATAW data;
	HANDLE search = FindFirstFileW(win_wide(a, rnstr_path(a, path, "*", NULL)), &data);
	if (search == INVALID_HANDLE_VALUE) {
		return missing(GetLastError()) ? Ok(NULL) :
										 Err(ERR_FILE_READ, path, "cannot list directory");
	}
	defer(FindClose, search);
	Paths names = {0};
	do {
		if (wcscmp(data.cFileName, L".") && wcscmp(data.cFileName, L"..")) {
			append_path(a, &names, win_utf8(a, data.cFileName));
		}
	} while (FindNextFileW(search, &data));
	if (GetLastError() != ERROR_NO_MORE_FILES) {
		return Err(ERR_FILE_READ, path, "directory enumeration failed");
	}
	if (names.count) {
		qsort(names.items, names.count, sizeof(*names.items), by_name);
	}
	*out_names = names.items;
	*out_count = names.count;
	return Ok(NULL);
}

// FindFirstFile applies DOS extension and short-name rules. Match each long
// name ourselves, carrying a single retry point for the most recent star.
static bool matches(const wchar_t *pat, const wchar_t *name)
{
	if (*name == '.' && *pat != '.') {
		return false;
	}
	const wchar_t *star = NULL;
	const wchar_t *retry = NULL;
	while (*name) {
		if (*pat == '*') {
			star = ++pat;
			retry = name;
			continue;
		}
		bool match;
		if (*pat == '[' && wcschr(pat + 1, ']')) {
			++pat;
			bool negate = *pat == '!';
			pat += negate;
			bool in_set = false;
			while (*pat != ']') {
				wchar_t lo = *pat++;
				wchar_t hi = lo;
				if (*pat == '-' && pat[1] != ']') {
					++pat;
					hi = *pat++;
				}
				in_set |= *name >= lo && *name <= hi;
			}
			++pat;
			match = in_set != negate;
		} else {
			if (*pat == '\\' && pat[1]) {
				++pat;
			}
			match = *pat == '?' || CompareStringOrdinal(pat, 1, name, 1, TRUE) == CSTR_EQUAL;
			if (match) {
				++pat;
			}
		}
		if (match) {
			++name;
		} else if (star) {
			pat = star;
			name = ++retry;
		} else {
			return false;
		}
	}
	while (*pat == '*') {
		++pat;
	}
	return !*pat;
}

static Result collect_paths(Arena *a, const char *base, const char *rest, Paths *paths)
{
	arena_scratch(scratch, 2048);
	StrView part, tail;
	bool more = sv_split(sv_fromc(rest), '/', &part, &tail);
	const char *dir = rnstr_sv_dup(&scratch, part);
	if (!strpbrk(dir, "*?[\\")) {
		const char *path = rnstr_path(a, base, dir, NULL);
		if (more) {
			return collect_paths(a, path, tail.data, paths);
		}
		if (fs_file_exists(path) || fs_dir_exists(path)) {
			append_path(a, paths, path);
		}
		return Ok(NULL);
	}
	const char **names;
	usize count;
	Try(fs_list_dir(&scratch, *base ? base : ".", &names, &count));
	const wchar_t *wide = win_wide(&scratch, dir);
	for (usize i = 0; i < count; ++i) {
		if (!matches(wide, win_wide(&scratch, names[i]))) {
			continue;
		}
		const char *path = rnstr_path(a, base, names[i], NULL);
		if (!more) {
			append_path(a, paths, path);
		} else if (fs_dir_exists(path)) {
			Try(collect_paths(a, path, tail.data, paths));
		}
	}
	return Ok(NULL);
}

Result fs_glob(Arena *a, const char *pattern, const char ***out_paths, usize *out_count)
{
	Paths paths = {0};
	const char *base = "";
	if (pattern[0] && pattern[1] == ':' && pattern[2] == '/') {
		base = rnstr_sprintf(a, "%.3s", pattern);
		pattern += 3;
	} else if (pattern[0] == '/') {
		base = pattern[1] == '/' ? "//" : "/";
		pattern += strlen(base);
	}
	Try(collect_paths(a, base, pattern, &paths));
	if (paths.count) {
		qsort(paths.items, paths.count, sizeof(*paths.items), by_name);
	}
	*out_paths = paths.items;
	*out_count = paths.count;
	return Ok(NULL);
}

static bool info(const char *path, WIN32_FILE_ATTRIBUTE_DATA *data)
{
	arena_scratch(a, 512);
	return GetFileAttributesExW(win_wide(&a, path), GetFileExInfoStandard, data);
}

bool fs_file_nonempty(const char *path)
{
	WIN32_FILE_ATTRIBUTE_DATA data;
	return info(path, &data) && !(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
		   (data.nFileSizeHigh || data.nFileSizeLow);
}

bool fs_mtime(const char *path, struct timespec *out)
{
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!info(path, &data)) {
		return false;
	}
	// FILETIME counts 100 ns ticks from 1601.
	u64 ticks =
		((u64)data.ftLastWriteTime.dwHighDateTime << 32) | data.ftLastWriteTime.dwLowDateTime;
	out->tv_sec = (time_t)(ticks / 10000000) - 11644473600LL;
	out->tv_nsec = (long)(ticks % 10000000) * 100;
	return true;
}

Result fs_remove_file(const char *path)
{
	arena_scratch(a, 512);
	if (!DeleteFileW(win_wide(&a, path)) && !missing(GetLastError())) {
		return Err(ERR_FILE_REMOVE, path, "file is locked or access denied");
	}
	return Ok(NULL);
}

Result fs_rename(const char *from, const char *to)
{
	arena_scratch(a, 512);
	if (!MoveFileExW(win_wide(&a, from), win_wide(&a, to), MOVEFILE_REPLACE_EXISTING)) {
		return Err(ERR_FILE_RENAME, from, to, "check permissions and close any running executable");
	}
	return Ok(NULL);
}

const char *fs_temp_path(Arena *a, const char *final_path)
{
	// cl and link use the suffix to decide whether to append a default extension.
	const char *ext = strrchr(path_basename(final_path), '.');
	return rnstr_sprintf(a, "%s.tmp.%lu%s", final_path, GetCurrentProcessId(), ext ? ext : "");
}

bool fs_is_stale_temp(const char *name)
{
	const char *marker = strstr(name, ".tmp.");
	if (!marker) {
		return false;
	}
	DWORD pid = strtoul(marker + strlen(".tmp."), NULL, 10);
	HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
	if (!process) {
		return GetLastError() == ERROR_INVALID_PARAMETER;
	}
	defer(CloseHandle, process);
	return WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
}

// A copy works on ordinary Windows accounts without the symbolic link privilege.
Result fs_swap_link(
	Arena *a, const char *target, const char *link_path, const char *tmp, bool *out_changed
) {
	(void)tmp;
	return fs_copy_file(a, target, link_path, out_changed);
}

Result fs_read_link(Arena *a, const char *path, const char **out)
{
	if (!fs_file_exists(path)) {
		return Err(ERR_FILE_NOT_FOUND, path);
	}
	*out = rnstr_dup(a, path);
	return Ok(NULL);
}

#endif
