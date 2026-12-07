#include "assist.h"
#include "fs.h"
#include "schema.h"

#include <ctype.h>
#include <string.h>

// LSP's CompletionItemKind values used here.
#define ITEM_FIELD	5
#define ITEM_CLASS	7
#define ITEM_FILE	17
#define ITEM_FOLDER 19

/* ─── Positions ─── */

typedef struct {
	StrView text;
	usize	offset; // byte offset of the position
	usize	line_start; // byte offset of its line
	bool	utf8; // columns count UTF-8 bytes, else UTF-16 units
} Cursor;

// UTF-16 units taken by the UTF-8 sequence that starts with `lead`.
static usize utf16_units(u8 lead)
{
	return lead >= 0xF0 ? 2 : 1;
}

static usize utf8_len(u8 lead)
{
	if (lead >= 0xF0)
		return 4;
	if (lead >= 0xE0)
		return 3;
	if (lead >= 0xC0)
		return 2;
	return 1;
}

// The cursor at a request's `position`, clamped to the text.
static Cursor cursor_at(const LspDocument *d, bool utf8, const JsonValue *params)
{
	Cursor c = {.text = sv_new(d->text, d->text_len), .utf8 = utf8};
	const JsonValue *line = json_path(params, "position.line");
	const JsonValue *col = json_path(params, "position.character");
	i64 want_line = json_is(line, JSON_NUMBER) ? (i64)line->num : 0;
	i64 want_col = json_is(col, JSON_NUMBER) ? (i64)col->num : 0;

	usize i = 0;
	for (i64 l = 0; l < want_line && i < c.text.len; i++) {
		if (c.text.data[i] == '\n')
			l++;
	}
	c.line_start = i;
	for (i64 units = 0; units < want_col && i < c.text.len && c.text.data[i] != '\n';) {
		u8 lead = (u8)c.text.data[i];
		units += utf8 ? 1 : (i64)utf16_units(lead);
		i += utf8 ? 1 : utf8_len(lead);
	}
	c.offset = i < c.text.len ? i : c.text.len;
	return c;
}

// The column of byte `offset` on the cursor's line, in the session's units.
static usize column_of(const Cursor *c, usize offset)
{
	if (c->utf8)
		return offset - c->line_start;
	usize units = 0;
	for (usize i = c->line_start; i < offset; i += utf8_len((u8)c->text.data[i]))
		units += utf16_units((u8)c->text.data[i]);
	return units;
}

/* ─── Enclosing block ─── */

typedef struct {
	const SchemaKind *kind; // of the block the position is in, or NULL
	i32				  depth; // braces open at the position
	bool			  in_string;
	bool			  in_comment;
} Context;

// The kind a `Kind name = {` line declares, as the preprocessor recognizes one.
static const SchemaKind *declaration_kind(StrView line)
{
	StrView sv = sv_trim(line);
	usize	n = 0;
	while (n < sv.len && (isalnum((u8)sv.data[n]) || sv.data[n] == '_'))
		n++;
	if (n == sv.len || !isspace((u8)sv.data[n]))
		return NULL;
	StrView name, rest;
	if (!sv_split(sv_sub(sv, n, sv.len - n), '=', &name, &rest))
		return NULL;
	if (sv_empty(sv_trim(name)) || !sv_starts(sv_trim(rest), SV("{")))
		return NULL;
	return schema_kind(sv_sub(sv, 0, n));
}

/* Scans `text` up to `end` for the block it ends in. A declaration line starts
 * a new block even when the one before it was never closed, so one missing
 * brace does not blind the rest of the file. */
static Context context_at(StrView text, usize end)
{
	Context ctx = {0};
	bool	line_comment = false;
	for (usize i = 0; i < end; i++) {
		char ch = text.data[i];
		if (i == 0 || text.data[i - 1] == '\n') {
			line_comment = false;
			ctx.in_string = false;
			usize eol = i;
			while (eol < text.len && text.data[eol] != '\n')
				eol++;
			const SchemaKind *k =
				ctx.in_comment ? NULL : declaration_kind(sv_sub(text, i, eol - i));
			if (k) {
				ctx.kind = k;
				ctx.depth = 0;
			}
		}
		if (line_comment)
			continue;
		if (ctx.in_comment) {
			if (ch == '*' && i + 1 < end && text.data[i + 1] == '/') {
				ctx.in_comment = false;
				i++;
			}
			continue;
		}
		if (ctx.in_string) {
			if (ch == '\\')
				i++;
			else if (ch == '"')
				ctx.in_string = false;
			continue;
		}
		if (ch == '"') {
			ctx.in_string = true;
		} else if (ch == '/' && i + 1 < end && text.data[i + 1] == '/') {
			line_comment = true;
		} else if (ch == '/' && i + 1 < end && text.data[i + 1] == '*') {
			ctx.in_comment = true;
			i++;
		} else if (ch == '{') {
			ctx.depth++;
		} else if (ch == '}' && ctx.depth > 0 && --ctx.depth == 0) {
			ctx.kind = NULL;
		}
	}
	ctx.in_comment = ctx.in_comment || line_comment;
	return ctx;
}

static bool is_ident(char ch)
{
	return isalnum((u8)ch) || ch == '_';
}

/* ─── Paths ─── */

static i32 hex_digit(char ch)
{
	if (ch >= '0' && ch <= '9')
		return ch - '0';
	ch = (char)tolower((u8)ch);
	return (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10 : -1;
}

// The path of a file:// URI, percent-decoded, or NULL for any other scheme.
static char *uri_path(Arena *a, const char *uri)
{
	const char *prefix = "file://";
	if (strncmp(uri, prefix, strlen(prefix)) != 0)
		return NULL;
	const char *p = uri + strlen(prefix);
	char *out = arena_alloc(a, strlen(p) + 1);
	usize n = 0;
	for (; *p; p++) {
		i32 hi, lo;
		if (*p == '%' && (hi = hex_digit(p[1])) >= 0 && (lo = hex_digit(p[2])) >= 0) {
			out[n++] = (char)(hi * 16 + lo);
			p += 2;
		} else {
			out[n++] = *p;
		}
	}
	out[n] = '\0';
	return out;
}

/* ─── Completion ─── */

static void
completion_item(JsonWriter *w, const char *label, i32 kind, const char *detail, const char *doc)
{
	json_obj_begin(w);
	json_key(w, "label");
	json_str(w, label);
	json_key(w, "kind");
	json_num(w, kind);
	if (detail) {
		json_key(w, "detail");
		json_str(w, detail);
	}
	if (doc) {
		json_key(w, "documentation");
		json_str(w, doc);
	}
	json_obj_end(w);
}

// Subdirectories and other `.nour` files where the typed include path points.
static void complete_include(JsonWriter *w, Arena *a, const char *doc_uri, StrView typed)
{
	const char *doc_path = uri_path(a, doc_uri);
	if (!doc_path)
		return;
	const char *slash = strrchr(doc_path, '/');
	const char *doc_dir =
		slash ? rnstr_sv_dup(a, sv_new(doc_path, (usize)(slash - doc_path))) : ".";

	usize dir_len = typed.len;
	while (dir_len > 0 && typed.data[dir_len - 1] != '/')
		dir_len--;
	const char *dir = dir_len ?
						  rnstr_path(a, doc_dir, rnstr_sv_dup(a, sv_sub(typed, 0, dir_len)), NULL) :
						  doc_dir;

	const char **names;
	usize count;
	Result r = fs_list_dir(a, dir, &names, &count);
	if (!r.ok) {
		result_free(&r);
		return;
	}
	for (usize i = 0; i < count; i++) {
		if (names[i][0] == '.')
			continue;
		const char *path = rnstr_path(a, dir, names[i], NULL);
		if (fs_dir_exists(path))
			completion_item(w, rnstr_sprintf(a, "%s/", names[i]), ITEM_FOLDER, NULL, NULL);
		else if (sv_ends(sv_fromc(names[i]), SV(".nour")) && strcmp(path, doc_path) != 0)
			completion_item(w, names[i], ITEM_FILE, NULL, NULL);
	}
}

static void complete_kinds(JsonWriter *w)
{
	usize n;
	const SchemaKind *kinds = schema_kinds(&n);
	for (usize i = 0; i < n; i++)
		completion_item(w, kinds[i].name, ITEM_CLASS, "kind", kinds[i].doc);
}

static void complete_fields(JsonWriter *w, const SchemaKind *kind)
{
	for (usize i = 0; i < kind->n_fields; i++) {
		const SchemaField *f = &kind->fields[i];
		completion_item(w, f->name, ITEM_FIELD, f->type, f->doc);
	}
}

// The text typed after the opening quote of an `#include "`, if the cursor is there.
static bool include_prefix(const Cursor *c, StrView *typed)
{
	StrView line = sv_trim(sv_sub(c->text, c->line_start, c->offset - c->line_start));
	if (!sv_starts(line, SV("#include")))
		return false;
	StrView before, after;
	if (!sv_split(line, '"', &before, &after) || memchr(after.data, '"', after.len))
		return false;
	*typed = after;
	return true;
}

static void complete_at(JsonWriter *w, Arena *a, const char *uri, const Cursor *c)
{
	StrView typed;
	if (include_prefix(c, &typed)) {
		complete_include(w, a, uri, typed);
		return;
	}

	Context ctx = context_at(c->text, c->offset);
	if (ctx.in_string || ctx.in_comment)
		return;
	usize word = c->offset;
	while (word > c->line_start && is_ident(c->text.data[word - 1]))
		word--;

	if (ctx.depth == 1 && ctx.kind && word > c->line_start && c->text.data[word - 1] == '.') {
		complete_fields(w, ctx.kind);
		return;
	}
	if (ctx.depth == 0 && sv_empty(sv_trim(sv_sub(c->text, c->line_start, word - c->line_start))))
		complete_kinds(w);
}

Result lsp_completion(const LspSession *s, Arena *a, const JsonValue *params)
{
	const char *uri = json_path_str(params, "textDocument.uri");
	if (!uri)
		return Err("missing string 'textDocument.uri' in params");

	JsonWriter w = json_writer_open(a);
	json_arr_begin(&w);
	const LspDocument *d = lsp_document(s, uri);
	if (d) {
		Cursor c = cursor_at(d, s->utf8, params);
		complete_at(&w, a, uri, &c);
	}
	json_arr_end(&w);
	return Ok((void *)json_writer_finish(&w));
}

/* ─── Hover ─── */

// Markdown describing the word at [start, end), or NULL when it names no kind or field.
static const char *hover_text(Arena *a, const Cursor *c, usize start, usize end)
{
	StrView word = sv_sub(c->text, start, end - start);
	Context ctx = context_at(c->text, start);
	if (ctx.in_string || ctx.in_comment)
		return NULL;

	const SchemaKind *kind = schema_kind(word);
	if (kind && ctx.depth == 0)
		return rnstr_sprintf(a, "**%s**\n\n%s", kind->name, kind->doc);

	if (ctx.depth == 1 && start > c->line_start && c->text.data[start - 1] == '.') {
		const SchemaField *f = schema_field(ctx.kind, word);
		if (f)
			return rnstr_sprintf(a, "**.%s**: %s\n\n%s", f->name, f->type, f->doc);
	}
	return NULL;
}

static void write_position(JsonWriter *w, const Cursor *c, usize offset)
{
	json_obj_begin(w);
	json_key(w, "line");
	usize line = 0;
	for (usize i = 0; i < c->line_start; i++)
		line += c->text.data[i] == '\n';
	json_num(w, (f64)line);
	json_key(w, "character");
	json_num(w, (f64)column_of(c, offset));
	json_obj_end(w);
}

Result lsp_hover(const LspSession *s, Arena *a, const JsonValue *params)
{
	const char *uri = json_path_str(params, "textDocument.uri");
	if (!uri)
		return Err("missing string 'textDocument.uri' in params");
	const LspDocument *d = lsp_document(s, uri);
	if (!d)
		return Ok((void *)"null");

	Cursor c = cursor_at(d, s->utf8, params);
	usize start = c.offset, end = c.offset;
	while (start > c.line_start && is_ident(c.text.data[start - 1]))
		start--;
	while (end < c.text.len && is_ident(c.text.data[end]))
		end++;
	const char *text = start < end ? hover_text(a, &c, start, end) : NULL;
	if (!text)
		return Ok((void *)"null");

	JsonWriter w = json_writer_open(a);
	json_obj_begin(&w);
	json_key(&w, "contents");
	json_obj_begin(&w);
	json_key(&w, "kind");
	json_str(&w, "markdown");
	json_key(&w, "value");
	json_str(&w, text);
	json_obj_end(&w);
	json_key(&w, "range");
	json_obj_begin(&w);
	json_key(&w, "start");
	write_position(&w, &c, start);
	json_key(&w, "end");
	write_position(&w, &c, end);
	json_obj_end(&w);
	json_obj_end(&w);
	return Ok((void *)json_writer_finish(&w));
}
