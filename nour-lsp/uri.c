#include "uri.h"

#include <ctype.h>
#include <string.h>

/* Neither function uses a strbuf: callers may be midway through a JSON reply
 * built in the same arena. */

static i32 hex_value(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	c = (char)tolower((u8)c);
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

const char *lsp_uri_to_path(Arena *a, const char *uri)
{
	const char *prefix = "file://";
	if (strncmp(uri, prefix, strlen(prefix)) != 0)
		return NULL;
	const char *p = uri + strlen(prefix);
	// The authority is empty or `localhost`; the path starts at its first slash.
	p = strchr(p, '/');
	if (!p)
		return NULL;

	char *out = arena_alloc(a, strlen(p) + 1);
	usize n = 0;
	for (; *p; ++p) {
		i32 hi = (*p == '%' && p[1]) ? hex_value(p[1]) : -1;
		i32 lo = (hi >= 0 && p[2]) ? hex_value(p[2]) : -1;
		if (lo >= 0) {
			out[n++] = (char)(hi * 16 + lo);
			p += 2;
		} else {
			out[n++] = *p;
		}
	}
	out[n] = '\0';
	return out;
}

const char *lsp_path_to_uri(Arena *a, const char *path)
{
	static const char hex[] = "0123456789ABCDEF";
	const char *prefix = "file://";
	usize prefix_len = strlen(prefix);
	char *out = arena_alloc(a, prefix_len + strlen(path) * 3 + 1);
	memcpy(out, prefix, prefix_len);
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
