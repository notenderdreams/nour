#pragma once

#include "arena.h"
#include "types.h"

/* The name a shared library records for the loader to find it by: the install
 * name of a Mach-O dylib (LC_ID_DYLIB), the soname of an ELF object (DT_SONAME).
 * `*out` is NULL when it records none or is not a 64-bit little-endian Mach-O or
 * ELF file. Fails only when the file cannot be read. */
Result libname_read(Arena *a, const char *path, const char **out);
