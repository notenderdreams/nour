#pragma once

#include "arena.h"
#include "types.h"

/* The prerequisites of the rule in a compiler's make-style dependency file (GNU
 * and clang output), unescaped. */
Result depfile_read(Arena *a, const char *path, const char ***out_deps, usize *out_count);
