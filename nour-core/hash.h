#pragma once

#include "arena.h"
#include "blake3.h"
#include "types.h"

/* BLAKE3 over labelled fields. Each field is fed as label (with its NUL),
 * u64 little-endian length, data, so re-slicing fields changes the hash. */
typedef struct {
	blake3_hasher h;
} Hasher;

void hasher_init(Hasher *h);
void hasher_feed(Hasher *h, const char *label, const void *data, usize len);
// Streams the file. On error the hasher is partially fed: discard it.
Result hasher_feed_path(Hasher *h, const char *label, const char *path);
// First 128 bits of the digest as 32 hex characters.
const char *hasher_hex(Arena *a, const Hasher *h);
