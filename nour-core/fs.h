#pragma once

#include "arena.h"
#include "types.h"

bool   fs_file_exists(const char *path);
bool   fs_dir_exists(const char *path);
Result fs_create_dir(const char *path);
Result fs_write_file(const char *path, const char *content);
Result fs_remove_dir(const char *path);

// Names in a directory, sorted, without "." and "..". A missing directory is empty.
Result fs_list_dir(Arena *a, const char *path, const char ***out_names, usize *out_count);
