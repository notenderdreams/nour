#pragma once

#include "cache.h"

// Shared by the cache*.c files.

const char *cache_target_dir(Arena *a, const CacheScope *scope);
Result		cache_lock_exclusive(const char *project_dir, CacheLock *out_lock);
