#include "navigate.h"
#include "embedded.h"
#include "index.h"
#include "utils.h"

#include <ctype.h>

static void write_location(JsonWriter *w, const IndexFile *f, Span span, bool utf8)
{
	json_obj_begin(w);
	json_key(w, "uri");
	json_str(w, f->uri);
	json_key(w, "range");
	index_write_range(w, f->text, span, utf8);
	json_obj_end(w);
}

/* Indexes the project of the request's document into `idx` and returns the
 * symbol at its position, or NULL; `out_file` gets the symbol's file. */
static Result cursor_symbol(
	const LspSession *s, Arena *a, const JsonValue *params, Index *idx, const IndexFile **out_file,
	const Symbol **out
) {
	*out			= NULL;
	const char *uri = json_path_str(params, "textDocument.uri");
	if (!uri) {
		return Err("missing string 'textDocument.uri' in params");
	}
	if (!lsp_document(s, uri)) {
		return Ok(NULL);
	}

	*idx			   = index_build(a, s, uri);
	const IndexFile *f = index_file(idx, uri);
	if (!f) {
		return Ok(NULL);
	}
	const JsonValue *line = json_path(params, "position.line");
	const JsonValue *col = json_path(params, "position.character");
	usize offset = index_offset_at(
		   f->text, json_is(line, JSON_NUMBER) ? (i64)line->num : 0,
		   json_is(col, JSON_NUMBER) ? (i64)col->num : 0, s->utf8
	   );
	*out_file = f;
	*out	  = index_symbol_at(f, offset);
	return Ok(NULL);
}

Result lsp_definition(const LspSession *s, Arena *a, const JsonValue *params)
{
	Index idx;
	const IndexFile *f;
	const Symbol	*sym;
	Try(cursor_symbol(s, a, params, &idx, &f, &sym));
	if (!sym) {
		return Ok((void *)"null");
	}

	const IndexFile *target = NULL;
	Span span = {0, 0};
	if (sym->role == SYM_INCLUDE && sym->file >= 0) {
		target = &idx.files[sym->file];
	} else if (sym->role != SYM_INCLUDE) {
		const Symbol *decl = index_declaration(&idx, sym->name, &target);
		if (decl) {
			span = decl->span;
		}
	}
	if (!target) {
		return Ok((void *)"null");
	}

	JsonWriter w = json_writer_open(a);
	write_location(&w, target, span, s->utf8);
	return Ok((void *)json_writer_finish(&w));
}

// A declared name or a `&name`: what references and rename work on.
static bool is_name(const Symbol *sym)
{
	return sym && (sym->role == SYM_DECLARATION || sym->role == SYM_REFERENCE);
}

// Whether `sym` is a use of `name` that references (or rename, with the declaration) covers.
static bool is_use(const Symbol *sym, StrView name, bool with_declaration)
{
	bool role_ok = sym->role == SYM_REFERENCE || (with_declaration && sym->role == SYM_DECLARATION);
	return role_ok && sv_eq(sym->name, name);
}

Result lsp_references(const LspSession *s, Arena *a, const JsonValue *params)
{
	Index idx;
	const IndexFile *f;
	const Symbol	*sym;
	Try(cursor_symbol(s, a, params, &idx, &f, &sym));
	if (!is_name(sym)) {
		return Ok((void *)"[]");
	}

	const JsonValue *decl = json_path(params, "context.includeDeclaration");
	bool with_declaration = json_is(decl, JSON_BOOL) && decl->b;
	JsonWriter w = json_writer_open(a);
	json_arr_begin(&w);
	for (usize i = 0; i < idx.n_files; i++) {
		const IndexFile *file = &idx.files[i];
		for (usize k = 0; k < file->n_syms; k++) {
			if (is_use(&file->syms[k], sym->name, with_declaration)) {
				write_location(&w, file, file->syms[k].span, s->utf8);
			}
		}
	}
	json_arr_end(&w);
	return Ok((void *)json_writer_finish(&w));
}

Result lsp_prepare_rename(const LspSession *s, Arena *a, const JsonValue *params)
{
	Index idx;
	const IndexFile *f;
	const Symbol	*sym;
	Try(cursor_symbol(s, a, params, &idx, &f, &sym));
	if (!is_name(sym)) {
		return Ok((void *)"null");
	}

	JsonWriter w = json_writer_open(a);
	json_obj_begin(&w);
	json_key(&w, "range");
	index_write_range(&w, f->text, sym->span, s->utf8);
	json_key(&w, "placeholder");
	json_strsv(&w, sym->name);
	json_obj_end(&w);
	return Ok((void *)json_writer_finish(&w));
}

// The manifest is C: a name must be an identifier, and a keyword, C23's included, is none.
static bool is_c_identifier(StrView name)
{
	static const char *const keywords[] = {
		"auto",		  "break",		"case",			  "char",
		"const",	  "continue",	"default",		  "do",
		"double",	  "else",		"enum",			  "extern",
		"float",	  "for",		"goto",			  "if",
		"inline",	  "int",		"long",			  "register",
		"restrict",	  "return",		"short",		  "signed",
		"sizeof",	  "static",		"struct",		  "switch",
		"typedef",	  "union",		"unsigned",		  "void",
		"volatile",	  "while",		"_Alignas",		  "_Alignof",
		"_Atomic",	  "_Bool",		"_Complex",		  "_Generic",
		"_Imaginary", "_Noreturn",	"_Static_assert", "_Thread_local",
		"alignas",	  "alignof",	"bool",			  "constexpr",
		"false",	  "nullptr",	"static_assert",  "thread_local",
		"true",		  "typeof",		"typeof_unqual",  "_BitInt",
		"_Decimal32", "_Decimal64", "_Decimal128",	  "asm",
	};
	char *cname = sv_dup(name);
	bool valid = cname && is_valid_name(cname);
	free(cname);
	if (!valid) {
		return false;
	}
	for (usize i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++) {
		if (sv_eq_cstr(name, keywords[i])) {
			return false;
		}
	}
	return true;
}

/* Whether the generated manifest already gives `name` a meaning: anything
 * nour.h declares (types, enum constants, functions, macros), what the headers
 * it includes bring in, and what the preprocessor adds. Struct members are
 * left out: a variable may share a field's name. */
static bool is_reserved(StrView name)
{
	static const char *const others[] = {
		"NULL",		"size_t",		 "ptrdiff_t",		 "wchar_t", "max_align_t",
		"offsetof", "nour_profiles", "nour_get_project", "main",
	};
	for (usize i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
		if (sv_eq_cstr(name, others[i])) {
			return true;
		}
	}

	StrView h = embedded_nour_h();
	i32 depth = 0;
	i32 struct_depth = -1; // the depth of the struct body being skipped, or -1
	bool	after_struct = false;
	for (usize i = 0; i < h.len;) {
		char ch = h.data[i];
		char next = i + 1 < h.len ? h.data[i + 1] : '\0';
		if ((ch == '/' && next == '/') ||
			(ch == '#' && sv_starts(sv_sub(h, i, h.len - i), SV("#include")))) {
			while (i < h.len && h.data[i] != '\n') {
				i++;
			}
		} else if (ch == '/' && next == '*') {
			for (i += 2; i + 1 < h.len && !(h.data[i] == '*' && h.data[i + 1] == '/'); i++) {
			}
			i += 2;
		} else if (is_ident_char(ch) && !isdigit((u8)ch)) {
			usize start = i;
			while (i < h.len && is_ident_char(h.data[i])) {
				i++;
			}
			StrView word = sv_sub(h, start, i - start);
			if (sv_eq_cstr(word, "struct") || sv_eq_cstr(word, "union")) {
				after_struct = true;
			} else if (struct_depth < 0 && sv_eq(word, name)) {
				return true;
			}
		} else {
			if (ch == '{') {
				depth++;
				if (after_struct && struct_depth < 0) {
					struct_depth = depth;
				}
			} else if (ch == '}') {
				if (depth == struct_depth) {
					struct_depth = -1;
				}
				depth--;
			}
			if (ch == '{' || ch == ';') {
				after_struct = false;
			}
			i++;
		}
	}
	return false;
}

Result lsp_rename(const LspSession *s, Arena *a, const JsonValue *params)
{
	const JsonValue *new_name = json_get(params, "newName");
	if (!json_is(new_name, JSON_STRING)) {
		return Err("missing string 'newName' in params");
	}
	Index idx;
	const IndexFile *f;
	const Symbol	*sym;
	Try(cursor_symbol(s, a, params, &idx, &f, &sym));
	if (!is_name(sym)) {
		return Err("only a declared name or a &reference can be renamed");
	}
	StrView name = new_name->str;
	if (!is_c_identifier(name)) {
		return Err("'%.*s' is not a valid C identifier", (int)name.len, name.data);
	}
	if (is_reserved(name)) {
		return Err(
			"'%.*s' is reserved: the manifest's C already uses it", (int)name.len, name.data
		);
	}
	if (index_declaration(&idx, name, NULL)) {
		return Err("'%.*s' is already declared", (int)name.len, name.data);
	}

	JsonWriter w = json_writer_open(a);
	json_obj_begin(&w);
	json_key(&w, "changes");
	json_obj_begin(&w);
	for (usize i = 0; i < idx.n_files; i++) {
		const IndexFile *file = &idx.files[i];
		bool open = false;
		for (usize k = 0; k < file->n_syms; k++) {
			if (!is_use(&file->syms[k], sym->name, true)) {
				continue;
			}
			if (!open) {
				json_key(&w, file->uri);
				json_arr_begin(&w);
				open = true;
			}
			json_obj_begin(&w);
			json_key(&w, "range");
			index_write_range(&w, file->text, file->syms[k].span, s->utf8);
			json_key(&w, "newText");
			json_strsv(&w, new_name->str);
			json_obj_end(&w);
		}
		if (open) {
			json_arr_end(&w);
		}
	}
	json_obj_end(&w);
	json_obj_end(&w);
	return Ok((void *)json_writer_finish(&w));
}

// LSP's SymbolKind for a declaration of `kind`.
static i32 symbol_kind(const SchemaKind *kind)
{
	enum { SYMBOL_MODULE = 2, SYMBOL_PACKAGE = 4, SYMBOL_CLASS = 5, SYMBOL_OBJECT = 19 };
	StrView name = sv_fromc(kind->name);
	if (sv_eq_cstr(name, "Module")) {
		return SYMBOL_MODULE;
	}
	if (sv_eq_cstr(name, "Project")) {
		return SYMBOL_PACKAGE;
	}
	if (sv_eq_cstr(name, "Profile") || sv_eq_cstr(name, "Toolchain")) {
		return SYMBOL_OBJECT;
	}
	return SYMBOL_CLASS;
}

Result lsp_document_symbol(const LspSession *s, Arena *a, const JsonValue *params)
{
	const char *uri = json_path_str(params, "textDocument.uri");
	if (!uri) {
		return Err("missing string 'textDocument.uri' in params");
	}
	const LspDocument *d = lsp_document(s, uri);
	if (!d) {
		return Ok((void *)"[]");
	}

	// The outline needs this file only, not its includes.
	IndexFile f = index_scan(a, sv_new(d->text, d->text_len));
	JsonWriter w = json_writer_open(a);
	json_arr_begin(&w);
	for (usize i = 0; i < f.n_syms; i++) {
		const Symbol *sym = &f.syms[i];
		if (sym->role != SYM_DECLARATION) {
			continue;
		}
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
