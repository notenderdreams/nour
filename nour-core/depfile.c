#include "depfile.h"
#include "fs.h"

#include <string.h>

static usize continuation_len(const char *s)
{
	if (s[0] != '\\') {
		return 0;
	}
	if (s[1] == '\n') {
		return 2;
	}
	return (s[1] == '\r' && s[2] == '\n') ? 3 : 0;
}

static bool is_blank(char c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

/* Next prerequisite, unescaped in place; NULL at the end of the rule. */
static const char *next_prerequisite(char **cursor)
{
	char *r = *cursor;
	for (usize n; (n = continuation_len(r)) || is_blank(*r);) {
		r += n ? n : 1;
	}
	if (*r == '\0' || *r == '\n') {
		return NULL;
	}

	char *start = r;
	char *w = r;
	while (*r && *r != '\n' && !is_blank(*r) && !continuation_len(r)) {
		bool escaped = (r[0] == '\\' && (r[1] == ' ' || r[1] == '#' || r[1] == '\\')) ||
					   (r[0] == '$' && r[1] == '$');
		r += escaped;
		*w++ = *r++;
	}

	// Consume the separator before terminating, since `w` may equal `r`. A
	// newline is left alone: it (or the NUL replacing it) ends the rule.
	usize n = continuation_len(r);
	r += n ? n : (is_blank(*r) ? 1 : 0);
	*cursor = r;
	*w		= '\0';
	return start;
}

Result depfile_read(Arena *a, const char *path, const char ***out_deps, usize *out_count)
{
	char *text = NULL;
	Try(fs_read_file(a, path, &text));

	// The rule's target ends at the first ':' followed by a separator.
	char *cursor = text;
	while (*cursor && !(*cursor == ':' && (cursor[1] == '\0' || strchr(" \t\r\n\\", cursor[1])))) {
		cursor++;
	}
	if (!*cursor) {
		return Err(ERR_FILE_READ, path, "not a dependency file");
	}
	cursor++;

	// No more entries than separators in the text.
	const char **deps = arena_alloc(a, (strlen(cursor) / 2 + 1) * sizeof(*deps));
	usize count = 0;
	for (const char *dep; (dep = next_prerequisite(&cursor));) {
		deps[count++] = dep;
	}

	*out_deps  = deps;
	*out_count = count;
	return Ok(NULL);
}
