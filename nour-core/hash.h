#pragma once

#include "arena.h"
#include "types.h"

#include <stdalign.h>
#include <stddef.h>

// Room for the vendored hasher's state; hash.c checks it is enough.
#define HASHER_STATE_SIZE 2048

/* BLAKE3 over labelled fields. Each field is fed as label (with its NUL),
 * u64 little-endian length, data, so re-slicing fields changes the hash. */
typedef struct {
	_Alignas(max_align_t) u8 state[HASHER_STATE_SIZE];
} Hasher;

void hasher_init(Hasher *h);
void hasher_feed(Hasher *h, const char *label, const void *data, usize len);
void hasher_feed_str(Hasher *h, const char *label, const char *s);
// Streams the file. On error the hasher is partially fed: discard it.
Result hasher_feed_path(Hasher *h, const char *label, const char *path);
// First 128 bits of the digest as 32 hex characters.
const char *hasher_hex(Arena *a, const Hasher *h);
