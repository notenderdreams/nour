#include "uri.h"

#include <ctype.h>
#include <string.h>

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

	strbuf_open(a);
	for (; *p; ++p) {
		i32 hi = (*p == '%' && p[1]) ? hex_value(p[1]) : -1;
		i32 lo = (hi >= 0 && p[2]) ? hex_value(p[2]) : -1;
		if (lo >= 0) {
			strbuf_putc(a, (char)(hi * 16 + lo));
			p += 2;
		} else {
			strbuf_putc(a, *p);
		}
	}
	return strbuf_finish(a);
}

const char *lsp_path_to_uri(Arena *a, const char *path)
{
	strbuf_open(a);
	strbuf_append(a, "file://");
	for (const u8 *p = (const u8 *)path; *p; ++p) {
		if (isalnum(*p) || strchr("/-._~", *p))
			strbuf_putc(a, (char)*p);
		else
			strbuf_printf(a, "%%%02X", *p);
	}
	return strbuf_finish(a);
}
