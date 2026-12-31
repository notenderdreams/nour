#pragma once

#include "arena.h"
#include "types.h"

#include <time.h>

// Resolves an existing path into a PATH_MAX byte buffer.
bool fs_absolute(const char *path, char *out);
// Opens a UTF-8 file name. The caller closes it.
FILE *fs_open(const char *path, const char *mode);

// Where the process was before fs_enter_dir.
typedef struct {
	char path[4096];
} FsHome;

// Makes `dir` the working directory until fs_leave_dir(home).
Result fs_enter_dir(const char *dir, FsHome *home);
void   fs_leave_dir(FsHome *home);

bool fs_file_exists(const char *path);
bool fs_dir_exists(const char *path);
// A regular file we may run.
bool fs_is_executable(const char *path);
// `name` looked up on PATH as a shell would, or as given when it holds a '/'; NULL if not found.
const char *fs_find_program(Arena *a, const char *name);
// `path` with symlinks and `..` resolved; as given when it cannot be.
const char *fs_real_path(Arena *a, const char *path);
Result		fs_create_dir(const char *path);
Result		fs_write_file(const char *path, const char *content);
Result		fs_remove_dir(const char *path);

bool fs_file_nonempty(const char *path);
bool fs_mtime(const char *path, struct timespec *out);
// True when `output` exists and was modified no earlier than `input`.
bool   fs_is_up_to_date(const char *output, const char *input);
Result fs_read_file(Arena *a, const char *path, char **out);
// fs_read_file, also giving the number of bytes read: binary data may hold '\0'.
Result fs_read_bytes(Arena *a, const char *path, char **out, usize *out_len);
// The bytes of `path` from `offset` to its end, '\0'-terminated; empty when `offset` is past it.
Result fs_read_from(Arena *a, const char *path, usize offset, char **out, usize *out_len);
Result fs_remove_file(const char *path); // a missing file is fine
Result fs_rename(const char *from, const char *to);
Result fs_read_link(Arena *a, const char *path, const char **out);

// Writes through a temporary name and renames, so a reader never sees half a file.
Result fs_write_file_atomic(Arena *a, const char *path, const char *content);
// For generated files that sources include or compile: one left unchanged keeps its timestamp.
Result fs_write_if_changed(Arena *a, const char *path, const char *content);

/* Copies `from` to `to` through a temporary name and renames, keeping its mode.
 * When `to` already holds the same bytes nothing is written and `*out_changed`
 * (if given) is false. */
Result fs_copy_file(Arena *a, const char *from, const char *to, bool *out_changed);

/* Points the symlink `link_path` at `target` in one step, creating it at `tmp`
 * first. `*out_changed` is false when it already pointed there. When `tmp` is on
 * another filesystem, the link is made beside `link_path` instead. */
Result fs_swap_link(
	Arena *a, const char *target, const char *link_path, const char *tmp, bool *out_changed
);

/* Temporary files are named `<final path>.tmp.<pid>` of the process writing
 * them. A stale one belongs to a process that no longer runs. */
const char *fs_temp_path(Arena *a, const char *final_path);
bool		fs_is_temp(const char *name);
bool		fs_is_stale_temp(const char *name);

// A new empty directory `<prefix>XXXXXX` under $TMPDIR (or /tmp); the caller removes it.
Result fs_make_temp_dir(Arena *a, const char *prefix, const char **out);

/* The bytes of the file at `path`, or of every file under it, without following
 * links; 0 when it cannot be read. */
u64 fs_tree_size(const char *path);

// Names in a directory, sorted, without "." and "..". A missing directory is empty.
Result fs_list_dir(Arena *a, const char *path, const char ***out_names, usize *out_count);
// Paths matching a shell pattern, sorted. No match is empty.
Result fs_glob(Arena *a, const char *pattern, const char ***out_paths, usize *out_count);
// `path` as a pattern for fs_glob that matches only itself.
const char *fs_glob_escape(Arena *a, const char *path);
