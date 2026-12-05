#include "hash.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define HASH_READ_CHUNK (64 * 1024)
#define HASH_KEY_BYTES	16

static void feed_frame(Hasher *h, const char *label, u64 len)
{
	u8 le[8];
	for (usize i = 0; i < sizeof(le); ++i) {
		le[i] = (u8)(len >> (8 * i));
	}
	blake3_hasher_update(&h->h, label, strlen(label) + 1);
	blake3_hasher_update(&h->h, le, sizeof(le));
}

void hasher_init(Hasher *h)
{
	blake3_hasher_init(&h->h);
}

void hasher_feed(Hasher *h, const char *label, const void *data, usize len)
{
	feed_frame(h, label, len);
	blake3_hasher_update(&h->h, data, len);
}

Result hasher_feed_path(Hasher *h, const char *label, const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		return Err(ERR_FILE_OPEN, path, strerror(errno));
	}
	defer(fclose, f);

	struct stat st;
	if (fstat(fileno(f), &st)) {
		return Err(ERR_FILE_READ, path, strerror(errno));
	}
	feed_frame(h, label, (u64)st.st_size);

	u8	buf[HASH_READ_CHUNK];
	u64 total = 0;
	for (usize n; (n = fread(buf, 1, sizeof(buf), f)) > 0; total += n) {
		blake3_hasher_update(&h->h, buf, n);
	}
	if (ferror(f)) {
		return Err(ERR_FILE_READ, path, strerror(errno));
	}
	// The length is already fed: a file that changed size would be misframed.
	if (total != (u64)st.st_size) {
		return Err(ERR_FILE_READ, path, "size changed while reading");
	}
	return Ok(NULL);
}

const char *hasher_hex(Arena *a, const Hasher *h)
{
	u8 out[HASH_KEY_BYTES];
	blake3_hasher_finalize(&h->h, out, sizeof(out));

	char *hex = arena_alloc(a, 2 * sizeof(out) + 1);
	for (usize i = 0; i < sizeof(out); ++i) {
		snprintf(hex + 2 * i, 3, "%02x", out[i]);
	}
	return hex;
}
