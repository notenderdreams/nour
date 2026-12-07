#include "navigate.h"
#include "index.h"

static void write_location(JsonWriter *w, const IndexFile *f, Span span, bool utf8)
{
	json_obj_begin(w);
	json_key(w, "uri");
	json_str(w, f->uri);
	json_key(w, "range");
	index_write_range(w, f->text, span, utf8);
	json_obj_end(w);
}

Result lsp_definition(const LspSession *s, Arena *a, const JsonValue *params)
{
	const char *uri = json_path_str(params, "textDocument.uri");
	if (!uri)
		return Err("missing string 'textDocument.uri' in params");
	if (!lsp_document(s, uri))
		return Ok((void *)"null");

	Index idx = index_build(a, s, uri);
	const IndexFile *f = index_file(&idx, uri);
	if (!f)
		return Ok((void *)"null");
	const JsonValue *line = json_path(params, "position.line");
	const JsonValue *col = json_path(params, "position.character");
	usize offset = index_offset_at(
		   f->text, json_is(line, JSON_NUMBER) ? (i64)line->num : 0,
		   json_is(col, JSON_NUMBER) ? (i64)col->num : 0, s->utf8
	   );
	const Symbol *sym = index_symbol_at(f, offset);
	if (!sym)
		return Ok((void *)"null");

	const IndexFile *target = NULL;
	Span span = {0, 0};
	if (sym->role == SYM_INCLUDE && sym->file >= 0) {
		target = &idx.files[sym->file];
	} else if (sym->role != SYM_INCLUDE) {
		const Symbol *decl = index_declaration(&idx, sym->name, &target);
		if (decl)
			span = decl->span;
	}
	if (!target)
		return Ok((void *)"null");

	JsonWriter w = json_writer_open(a);
	write_location(&w, target, span, s->utf8);
	return Ok((void *)json_writer_finish(&w));
}

// LSP's SymbolKind for a declaration of `kind`.
static i32 symbol_kind(const SchemaKind *kind)
{
	enum { SYMBOL_MODULE = 2, SYMBOL_PACKAGE = 4, SYMBOL_CLASS = 5, SYMBOL_OBJECT = 19 };
	StrView name = sv_fromc(kind->name);
	if (sv_eq_cstr(name, "Module"))
		return SYMBOL_MODULE;
	if (sv_eq_cstr(name, "Project"))
		return SYMBOL_PACKAGE;
	if (sv_eq_cstr(name, "Profile"))
		return SYMBOL_OBJECT;
	return SYMBOL_CLASS;
}

Result lsp_document_symbol(const LspSession *s, Arena *a, const JsonValue *params)
{
	const char *uri = json_path_str(params, "textDocument.uri");
	if (!uri)
		return Err("missing string 'textDocument.uri' in params");
	const LspDocument *d = lsp_document(s, uri);
	if (!d)
		return Ok((void *)"[]");

	// The outline needs this file only, not its includes.
	IndexFile f = index_scan(a, sv_new(d->text, d->text_len));
	JsonWriter w = json_writer_open(a);
	json_arr_begin(&w);
	for (usize i = 0; i < f.n_syms; i++) {
		const Symbol *sym = &f.syms[i];
		if (sym->role != SYM_DECLARATION)
			continue;
		json_obj_begin(&w);
		json_key(&w, "name");
		json_strsv(&w, sym->name);
		json_key(&w, "detail");
		json_str(&w, sym->kind->name);
		json_key(&w, "kind");
		json_num(&w, symbol_kind(sym->kind));
		json_key(&w, "range");
		index_write_range(&w, f.text, sym->block, s->utf8);
		json_key(&w, "selectionRange");
		index_write_range(&w, f.text, sym->span, s->utf8);
		json_obj_end(&w);
	}
	json_arr_end(&w);
	return Ok((void *)json_writer_finish(&w));
}
