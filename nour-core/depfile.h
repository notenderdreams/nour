#pragma once

#include "arena.h"
#include "types.h"

// Sources and headers in a make depfile or an MSVC /sourceDependencies report.
Result depfile_read(Arena *a, const char *path, const char ***out_deps, usize *out_count);
