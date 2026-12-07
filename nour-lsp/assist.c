#include "assist.h"
#include "fs.h"
#include "index.h"
#include "schema.h"
#include "uri.h"

#include <ctype.h>
#include <string.h>

// LSP's CompletionItemKind values used here.
#define ITEM_FIELD	   5
#define ITEM_CLASS	   7
#define ITEM_FILE	   17
#define ITEM_REFERENCE 18
#define ITEM_FOLDER	   19

/* ─── Positions ─── */

typedef struct {
	const LspSession *s;
	const char		 *uri;
	StrView			  text;
	usize			  offset; // byte offset of the position
	usize			  line_start; // byte offset of its line
} Cursor;

// The cursor at a request's `position`, clamped to the text.
static Cursor
cursor_at(const LspSession *s, const LspDocument *d, const char *uri, const JsonValue *params)
{
	Cursor c = {.s = s, .uri = uri, .text = sv_new(d->text, d->text_len)};
	const JsonValue *line = json_path(params, "position.line");
	const JsonValue *col = json_path(params, "position.character");
	i64 want_line = json_is(line, JSON_NUMBER) ? (i64)line->num : 0;
	i64 want_col = json_is(col, JSON_NUMBER) ? (i64)col->num : 0;
	c.offset = index_offset_at(c.text, want_line, want_col, s->utf8);
	c.line_start = index_offset_at(c.text, want_line, 0, s->utf8);
	return c;
}

static const SchemaKind *context_kind(const IndexContext *ctx)
{
	return ctx->decl ? ctx->decl->kind : NULL;
}

static bool is_ident(char ch)
{
	return isalnum((u8)ch) || ch == '_';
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
	const char *doc_path = lsp_uri_to_path(a, doc_uri);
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

// Every name declared across the include graph, each once.
static void complete_names(JsonWriter *w, Arena *a, const Cursor *c)
{
	Index idx = index_build(a, c->s, c->uri);
	for (usize i = 0; i < idx.n_files; i++) {
		const IndexFile *f = &idx.files[i];
		for (usize k = 0; k < f->n_syms; k++) {
			const Symbol *sym = &f->syms[k];
			if (sym->role != SYM_DECLARATION)
				continue;
			if (index_declaration(&idx, sym->name, NULL) != sym)
				continue;
			completion_item(w, rnstr_sv_dup(a, sym->name), ITEM_REFERENCE, sym->kind->name, NULL);
		}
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

static void complete_at(JsonWriter *w, Arena *a, const Cursor *c)
{
	StrView typed;
	if (include_prefix(c, &typed)) {
		complete_include(w, a, c->uri, typed);
		return;
	}

	IndexContext ctx = index_context_at(a, c->text, c->offset);
	if (ctx.in_string || ctx.in_comment)
		return;
	usize word = c->offset;
	while (word > c->line_start && is_ident(c->text.data[word - 1]))
		word--;
	char before = word > c->line_start ? c->text.data[word - 1] : '\0';

	if (before == '&') {
		complete_names(w, a, c);
		return;
	}
	if (ctx.depth == 1 && context_kind(&ctx) && before == '.') {
		complete_fields(w, context_kind(&ctx));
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
		Cursor c = cursor_at(s, d, uri, params);
		complete_at(&w, a, &c);
	}
	json_arr_end(&w);
	return Ok((void *)json_writer_finish(&w));
}

/* ─── Hover ─── */

// Markdown naming the kind and file of what `&name` refers to, or NULL when nothing declares it.
static const char *reference_text(Arena *a, const Cursor *c, StrView name)
{
	Index idx = index_build(a, c->s, c->uri);
	const IndexFile *f;
	const Symbol	*decl = index_declaration(&idx, name, &f);
	if (!decl)
		return NULL;
	const char *where = f->path ? f->path : f->uri;
	usize root_len = idx.root_dir ? strlen(idx.root_dir) : 0;
	if (root_len && strncmp(where, idx.root_dir, root_len) == 0 && where[root_len] == '/')
		where += root_len + 1;
	return rnstr_sprintf(
		a, "**%s** `%.*s`\n\nDeclared in `%s`", decl->kind->name, (int)name.len, name.data, where
	);
}

// Markdown describing the word at [start, end), or NULL when it names no kind or field.
static const char *hover_text(Arena *a, const Cursor *c, usize start, usize end)
{
	StrView word = sv_sub(c->text, start, end - start);
	IndexContext ctx = index_context_at(a, c->text, start);
	if (ctx.in_string || ctx.in_comment)
		return NULL;

	if (start > c->line_start && c->text.data[start - 1] == '&')
		return reference_text(a, c, word);

	const SchemaKind *kind = schema_kind(word);
	if (kind && ctx.depth == 0)
		return rnstr_sprintf(a, "**%s**\n\n%s", kind->name, kind->doc);

	if (ctx.depth == 1 && start > c->line_start && c->text.data[start - 1] == '.') {
		const SchemaField *f = schema_field(context_kind(&ctx), word);
		if (f)
			return rnstr_sprintf(a, "**.%s**: %s\n\n%s", f->name, f->type, f->doc);
	}
	return NULL;
}

Result lsp_hover(const LspSession *s, Arena *a, const JsonValue *params)
{
	const char *uri = json_path_str(params, "textDocument.uri");
	if (!uri)
		return Err("missing string 'textDocument.uri' in params");
	const LspDocument *d = lsp_document(s, uri);
	if (!d)
		return Ok((void *)"null");

	Cursor c = cursor_at(s, d, uri, params);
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
	index_write_range(&w, c.text, (Span){start, end}, s->utf8);
	json_obj_end(&w);
	return Ok((void *)json_writer_finish(&w));
}
