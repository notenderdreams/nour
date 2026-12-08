#include "uri.h"
#include "utils.h"

#include <ctype.h>
#include <string.h>

/* Neither function that allocates uses a strbuf: callers may be midway through
 * a JSON reply built in the same arena. */

static const char *const FILE_SCHEME = "file://";

// The start of the path of a `file://` URI, or NULL for any other URI.
static const char *uri_path_start(const char *uri)
{
	usize prefix = strlen(FILE_SCHEME);
	if (strncmp(uri, FILE_SCHEME, prefix) != 0) {
		return NULL;
	}
	// The authority is empty or `localhost`; the path starts at its first slash.
	return strchr(uri + prefix, '/');
}

/* Decodes the next byte of a URI's path at `*p`, advancing past it. Returns -1
 * at the end. */
static i32 uri_next(const char **p)
{
	const char *c = *p;
	if (!*c) {
		return -1;
	}
	i32 hi, lo;
	if (*c == '%' && (hi = hex_value(c[1])) >= 0 && (lo = hex_value(c[2])) >= 0) {
		*p += 3;
		return hi * 16 + lo;
	}
	*p += 1;
	return (u8)*c;
}

const char *lsp_uri_to_path(Arena *a, const char *uri)
{
	const char *p = uri_path_start(uri);
	if (!p) {
		return NULL;
	}
	char *out = arena_alloc(a, strlen(p) + 1);
	usize n = 0;
	for (i32 ch; (ch = uri_next(&p)) >= 0;) {
		out[n++] = (char)ch;
	}
	out[n] = '\0';
	return out;
}

bool lsp_uri_names(const char *uri, const char *path)
{
	const char *p = uri_path_start(uri);
	if (!p) {
		return false;
	}
	for (;; path++) {
		i32 ch = uri_next(&p);
		if (ch < 0 || !*path) {
			return ch < 0 && !*path;
		}
		if (ch != (u8)*path) {
			return false;
		}
	}
}

const char *lsp_path_to_uri(Arena *a, const char *path)
{
	static const char hex[] = "0123456789ABCDEF";
	usize prefix_len = strlen(FILE_SCHEME);
	char *out = arena_alloc(a, prefix_len + strlen(path) * 3 + 1);
	memcpy(out, FILE_SCHEME, prefix_len);
	usize n = prefix_len;
	for (const u8 *p = (const u8 *)path; *p; ++p) {
		if (isalnum(*p) || strchr("/-._~", *p)) {
			out[n++] = (char)*p;
		} else {
			out[n++] = '%';
			out[n++] = hex[*p >> 4];
			out[n++] = hex[*p & 0xF];
		}
	}
	out[n] = '\0';
	return out;
}
