#include "testfmt.h"
#include "theme.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// The first ", got " of the line: the left side is source text, while the values on the right
// are run-time data that may hold the same words.
static const char *find_got(const char *line, usize len)
{
	for (const char *p = line; p + 6 <= line + len; ++p) {
		if (memcmp(p, ", got ", 6) == 0) {
			return p;
		}
	}
	return NULL;
}

static bool put_line(char *buf, usize cap, usize *len, const char *fmt, ...) PRINTF_FMT(4, 5);
static bool put_line(char *buf, usize cap, usize *len, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf + *len, cap - *len, fmt, ap);
	va_end(ap);
	if (n < 0 || (usize)n >= cap - *len) {
		buf[*len] = '\0'; // no room: leave what was whole
		return false;
	}
	*len += (usize)n;
	return true;
}

usize testfmt_message(char *buf, usize cap, const char *indent, const char *message)
{
	usize len = 0;
	if (cap) {
		buf[0] = '\0';
	}
	for (const char *l = message; *l && cap;) {
		const char *end = strchr(l, '\n');
		usize n = end ? (usize)(end - l) : strlen(l);
		const char *got = l == message && strncmp(l, "expected ", 9) == 0 ? find_got(l, n) : NULL;
		bool ok;
		if (got) {
			ok = put_line(
					 buf, cap, &len, "%s%sexpected%s  %.*s\n", indent, th.dim, th.reset,
					 (int)(got - (l + 9)), l + 9
				 ) &&
				 put_line(
					 buf, cap, &len, "%s%sgot%s       %s%.*s%s\n", indent, th.dim, th.reset, th.red,
					 (int)(n - (usize)(got + 6 - l)), got + 6, th.reset
				 );
		} else {
			ok = put_line(buf, cap, &len, "%s%.*s\n", indent, (int)n, l);
		}
		if (!ok) {
			break;
		}
		l += n + (end != NULL);
	}
	return len;
}
