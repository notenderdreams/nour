#include "test.h"
#include "arena.h"
#include "blake3.h"
#include "hash.h"

#include <stdio.h>
#include <string.h>

#define VECTOR_MAX 102400

/* Official BLAKE3 test vectors: input byte i is i % 251. */
static const struct {
	usize len;
	const char *hex;
} VECTORS[] = {
	{0, "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262"},
	{1, "2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213"},
	{1023, "10108970eeda3eb932baac1428c7a2163b0e924c9a9e25b35bba72b28f70bd11"},
	{1024, "42214739f095a406f3fc83deb889744ac00df831c10daa55189b5d121c855af7"},
	{1025, "d00278ae47eb27b34faecf67b4fe263f82d5412916c1ffd97c8cb7fb814b8444"},
	{VECTOR_MAX, "bc3e3d41a1146b069abffad3c0d44860cf664390afce4d9661f7902e7943e085"},
};

static void fill_pattern(u8 *buf, usize len)
{
	for (usize i = 0; i < len; ++i) {
		buf[i] = (u8)(i % 251);
	}
}

static void to_hex(const u8 *in, usize len, char *out)
{
	for (usize i = 0; i < len; ++i) {
		snprintf(out + 2 * i, 3, "%02x", in[i]);
	}
}

TEST(Hash, vendored_blake3_matches_official_vectors_when_streamed)
{
	static u8 input[VECTOR_MAX];
	fill_pattern(input, sizeof(input));

	for (usize v = 0; v < sizeof(VECTORS) / sizeof(VECTORS[0]); ++v) {
		blake3_hasher h;
		blake3_hasher_init(&h);
		// Uneven pieces so block and chunk boundaries are crossed mid-update.
		for (usize off = 0; off < VECTORS[v].len; off += 777) {
			usize n = VECTORS[v].len - off < 777 ? VECTORS[v].len - off : 777;
			blake3_hasher_update(&h, input + off, n);
		}
		u8 out[BLAKE3_OUT_LEN];
		char hex[2 * BLAKE3_OUT_LEN + 1];
		blake3_hasher_finalize(&h, out, sizeof(out));
		to_hex(out, sizeof(out), hex);
		ASSERT_STR_EQ(hex, VECTORS[v].hex);
	}
}

TEST(Hash, field_is_framed_by_label_and_length)
{
	arena_scratch(a);

	Hasher h;
	hasher_init(&h);
	hasher_feed(&h, "src", "abc", 3);

	// label, NUL, u64 little-endian length, data
	const u8 record[] = {'s', 'r', 'c', 0, 3, 0, 0, 0, 0, 0, 0, 0, 'a', 'b', 'c'};
	blake3_hasher raw;
	blake3_hasher_init(&raw);
	blake3_hasher_update(&raw, record, sizeof(record));
	u8 out[16];
	char expected[33];
	blake3_hasher_finalize(&raw, out, sizeof(out));
	to_hex(out, sizeof(out), expected);

	ASSERT_STR_EQ(hasher_hex(&a, &h), expected);
}

static const char *
hash_two(Arena *a, const char *l1, const char *d1, const char *l2, const char *d2)
{
	Hasher h;
	hasher_init(&h);
	hasher_feed(&h, l1, d1, strlen(d1));
	hasher_feed(&h, l2, d2, strlen(d2));
	return hasher_hex(a, &h);
}

TEST(Hash, resliced_fields_hash_differently)
{
	arena_scratch(a);
	const char *base = hash_two(&a, "flags", "ab", "defines", "c");

	ASSERT_EQ(strlen(base), 32);
	ASSERT_STR_EQ(hash_two(&a, "flags", "ab", "defines", "c"), base);
	ASSERT_TRUE(strcmp(hash_two(&a, "flags", "a", "defines", "bc"), base) != 0);
	ASSERT_TRUE(strcmp(hash_two(&a, "flags", "ab", "includes", "c"), base) != 0);
}

TEST(Hash, file_hashes_like_the_same_bytes_in_memory)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);

	static u8 input[200000]; // spans several read chunks
	fill_pattern(input, sizeof(input));
	const char *path = rnstr_sprintf(&a, "%s/big.bin", td.path);
	FILE *f = fopen(path, "wb");
	ASSERT_TRUE(f != NULL);
	usize written = fwrite(input, 1, sizeof(input), f);
	fclose(f);
	ASSERT_EQ(written, sizeof(input));

	Hasher from_file, from_memory;
	hasher_init(&from_file);
	hasher_init(&from_memory);
	ASSERT_RESULT_OK(hasher_feed_path(&from_file, "src", path));
	hasher_feed(&from_memory, "src", input, sizeof(input));

	ASSERT_STR_EQ(hasher_hex(&a, &from_file), hasher_hex(&a, &from_memory));
}

TEST(Hash, missing_file_is_an_error)
{
	Hasher h;
	hasher_init(&h);
	ASSERT_RESULT_ERR_CONTAINS(hasher_feed_path(&h, "src", "/nonexistent/x.c"), "x.c");
}
