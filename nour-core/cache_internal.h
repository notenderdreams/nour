#pragma once

#include "cache.h"

// Shared by the cache*.c files.

/* The installs of cmake() Libraries: a directory per cache key, and in `live/` a file per
 * build and Library holding the key it last used. gc keeps the keys some file names. */
#define CMAKE_DIR	   ".nour/cmake"
#define CMAKE_LIVE_DIR "live"
#define VCPKG_DIR	   ".nour/vcpkg" // laid out as CMAKE_DIR is
#define TOOLCHAIN_MARK "toolchain" // in an install: the Toolchain that built it, or empty

const char *cache_target_dir(Arena *a, const CacheScope *scope);
Result		cache_lock_exclusive(const char *project_dir, CacheLock *out_lock);

#ifdef _WIN32
Result cache_lock_link(const char *dir, CacheLock *out_lock);
#endif
