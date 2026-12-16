#include "parser.h"
#include "index.h"
#include "fs.h"
#include "uri.h"
#include "utils.h"

#include <ctype.h>
#include <string.h>

/* ─── Positions ─── */

// UTF-16 units taken by the UTF-8 sequence that starts with `lead`.
static usize utf16_units(u8 lead)
{
	return lead >= 0xF0 ? 2 : 1;
}

static usize utf8_len(u8 lead)
{
	if (lead >= 0xF0) {
		return 4;
	}
	if (lead >= 0xE0) {
		return 3;
	}
	if (lead >= 0xC0) {
		return 2;
	}
	return 1;
}

usize index_offset_at(StrView text, i64 line, i64 character, bool utf8)
{
	usize i = 0;
	for (i64 l = 0; l < line && i < text.len; i++) {
		if (text.data[i] == '\n') {
			l++;
		}
	}
	for (i64 units = 0; units < character && i < text.len && text.data[i] != '\n';) {
		u8 lead = (u8)text.data[i];
		units += utf8 ? 1 : (i64)utf16_units(lead);
		i += utf8 ? 1 : utf8_len(lead);
	}
	return i < text.len ? i : text.len;
}

static void write_position(JsonWriter *w, StrView text, usize offset, bool utf8)
{
	usize line = 0, line_start = 0;
	for (usize i = 0; i < offset && i < text.len; i++) {
		if (text.data[i] == '\n') {
			line++;
			line_start = i + 1;
		}
	}
	usize col = 0;
	if (utf8) {
		col = offset - line_start;
	} else {
		for (usize i = line_start; i < offset; i += utf8_len((u8)text.data[i])) {
			col += utf16_units((u8)text.data[i]);
		}
	}
	json_obj_begin(w);
	json_key(w, "line");
	json_num(w, (f64)line);
	json_key(w, "character");
	json_num(w, (f64)col);
	json_obj_end(w);
}

void index_write_range(JsonWriter *w, StrView text, Span span, bool utf8)
{
	json_obj_begin(w);
	json_key(w, "start");
	write_position(w, text, span.start, utf8);
	json_key(w, "end");
	write_position(w, text, span.end, utf8);
	json_obj_end(w);
}

/* ─── Scanning one file ─── */

typedef struct {
	Arena  *a;
	Symbol *items;
	usize	len;
	usize	cap;
} SymList;

static usize push_symbol(SymList *l, Symbol sym)
{
	if (l->len == l->cap) {
		usize	cap = l->cap ? l->cap * 2 : 16;
		Symbol *grown = arena_alloc(l->a, cap * sizeof(*grown));
		if (l->len) {
			memcpy(grown, l->items, l->len * sizeof(*grown));
		}
		l->items = grown;
		l->cap = cap;
	}
	l->items[l->len] = sym;
	return l->len++;
}

static usize skip_spaces(StrView text, usize i, usize end)
{
	while (i < end && (text.data[i] == ' ' || text.data[i] == '\t')) {
		i++;
	}
	return i;
}

static usize skip_ident(StrView text, usize i, usize end)
{
	while (i < end && is_ident_char(text.data[i])) {
		i++;
	}
	return i;
}

/* A call that stands for a block: `github(` or `git(` of a Git, `import(`, `nour(` or
 * `cmake(` or `vcpkg(` of a Library. */
static bool is_call(const SchemaKind *kind, StrView value)
{
	if (sv_eq_cstr(sv_fromc(kind->name), "Library")) {
		return sv_starts(value, SV("import(")) || sv_starts(value, SV("nour(")) ||
			   sv_starts(value, SV("cmake(")) || sv_starts(value, SV("vcpkg("));
	}
	return sv_eq_cstr(sv_fromc(kind->name), "Git") &&
		   (sv_starts(value, SV("github(")) || sv_starts(value, SV("git(")));
}

/* `Kind name = {` on the line [start, end), as the preprocessor recognizes a
 * declaration. */
static bool scan_declaration(StrView text, usize start, usize end, Symbol *out)
{
	usize kind_start = skip_spaces(text, start, end);
	usize kind_end = skip_ident(text, kind_start, end);
	const SchemaKind *kind = schema_kind(sv_sub(text, kind_start, kind_end - kind_start));
	if (!kind || kind_end == end || !isspace((u8)text.data[kind_end])) {
		return false;
	}
	usize name_start = skip_spaces(text, kind_end, end);
	usize name_end = skip_ident(text, name_start, end);
	usize eq = skip_spaces(text, name_end, end);
	if (name_end == name_start || eq == end || text.data[eq] != '=') {
		return false;
	}
	usize	brace = skip_spaces(text, eq + 1, end);
	StrView value = sv_sub(text, brace, end - brace);
	bool	script = sv_eq_cstr(sv_fromc(kind->name), "Action") && sv_starts(value, SV("script"));
	if (brace == end || (text.data[brace] != '{' && !script && !is_call(kind, value))) {
		return false;
	}
	*out = (Symbol){
		.role  = SYM_DECLARATION,
		.name  = sv_sub(text, name_start, name_end - name_start),
		.span  = {name_start, name_end},
		.kind  = kind,
		.block = {kind_start, end},
		.file  = -1,
	};
	return true;
}

// `#include "path.nour"` on the line [start, end): includes of C headers are not manifests.
static bool scan_include(StrView text, usize start, usize end, Symbol *out)
{
	usize i = skip_spaces(text, start, end);
	if (!sv_starts(sv_sub(text, i, end - i), SV("#include"))) {
		return false;
	}
	i = skip_spaces(text, i + 8, end);
	if (i == end || text.data[i] != '"') {
		return false;
	}
	const char *close = memchr(text.data + i + 1, '"', end - i - 1);
	if (!close) {
		return false;
	}
	usize	path_end = (usize)(close - text.data);
	StrView path = sv_sub(text, i + 1, path_end - i - 1);
	if (!sv_ends(path, SV(".nour"))) {
		return false;
	}
	*out = (Symbol){.role = SYM_INCLUDE, .name = path, .span = {i + 1, path_end}, .file = -1};
	return true;
}

typedef struct {
	SymList syms;
	usize stop;
	bool captured;
	IndexContext ctx;
	i64 ctx_decl; // the index of ctx.decl, or -1
	i64 open; // the declaration whose block is open, or -1
	i32 depth;
	bool in_comment;
	// A `script(options) { body }` block, which is not manifest text.
	bool in_options; // between its `(` and `)`
	bool in_after; // ... in the names of `after:`
	bool want_body; // its `{` is still to come
	bool in_body; // a body of whole lines, until its closing line
	usize indent; // of the line holding `script`
} Scan;

static void capture(Scan *sc, usize at, bool in_string, bool line_comment)
{
	if (sc->captured || at < sc->stop) {
		return;
	}
	sc->captured = true;
	sc->ctx_decl = sc->open;
	sc->ctx = (IndexContext){
			 .depth		 = sc->depth,
			 .in_string	 = in_string,
			 .in_comment = sc->in_comment || line_comment,
			 .in_script	 = sc->in_options || sc->want_body || sc->in_body,
	 };
}

static void close_block(Scan *sc, usize end)
{
	if (sc->open >= 0) {
		sc->syms.items[sc->open].block.end = end;
	}
	sc->open = -1;
}

static void push_reference(Scan *sc, StrView text, usize start, usize end)
{
	push_symbol(
		&sc->syms, (Symbol){.role = SYM_REFERENCE,
							.name = sv_sub(text, start, end - start),
							.span = {start, end},
							.file = -1}
	);
}

// The one thing in a body that names a declaration is `{exe:name}`.
static void scan_body(Scan *sc, StrView text, usize start, usize end)
{
	for (usize i = start; i + 5 < end; i++) {
		if (sv_starts(sv_sub(text, i, end - i), SV("{exe:"))) {
			usize name_end = skip_ident(text, i + 5, end);
			if (name_end > i + 5 && name_end < end && text.data[name_end] == '}') {
				push_reference(sc, text, i + 5, name_end);
			}
		}
	}
}

// The script ends: so does the declaration of an Action that is one.
static void end_script(Scan *sc, usize at)
{
	if (sc->depth == 0) {
		close_block(sc, at);
	}
}

/* The options between `(` and `)`, then the body's `{`, from `i`. Returns where
 * the manifest's own text goes on, or `end` when the line is used up. */
static usize scan_script(Scan *sc, StrView text, usize i, usize end)
{
	while (i < end && (sc->in_options || sc->want_body)) {
		char ch = text.data[i];
		if (sc->in_options && ch == '"') {
			for (i++; i < end && text.data[i] != '"'; i++) {
			}
			i++;
		} else if (sc->in_options && is_ident_char(ch)) {
			usize word_end = skip_ident(text, i, end);
			if (word_end < end && text.data[word_end] == ':') {
				sc->in_after = sv_eq_cstr(sv_sub(text, i, word_end - i), "after");
				word_end++;
			} else if (sc->in_after) {
				push_reference(sc, text, i, word_end);
			}
			i = word_end;
		} else if (sc->in_options) {
			if (ch == ')') {
				sc->in_options = false;
				sc->want_body = true;
			}
			i++;
		} else if (ch == '{') {
			sc->want_body = false;
			usize rest = skip_spaces(text, i + 1, end);
			if (rest == end) {
				sc->in_body = true;
				return end;
			}
			usize depth = 1, close = i + 1;
			for (; close < end; close++) {
				if (text.data[close] == '{') {
					depth++;
				} else if (text.data[close] == '}' && --depth == 0) {
					break;
				}
			}
			scan_body(sc, text, i + 1, close);
			i = close < end ? close + 1 : end;
			end_script(sc, i);
		} else if (ch == ' ' || ch == '\t') {
			i++;
		} else {
			sc->want_body = false; // not a script block after all
		}
	}
	return i;
}

// Whether the word `script` that opens a block starts at `i`.
static bool starts_script(StrView text, usize start, usize i, usize end)
{
	if (!sv_starts(sv_sub(text, i, end - i), SV("script")) ||
		(i > start && is_ident_char(text.data[i - 1]))) {
		return false;
	}
	usize after = skip_spaces(text, i + 6, end);
	return after < end && (text.data[after] == '(' || text.data[after] == '{');
}

static void scan_line(Scan *sc, StrView text, usize start, usize end)
{
	capture(sc, start, false, false);
	if (sc->in_body) {
		StrView line = sv_trim(sv_sub(text, start, end - start));
		if (!script_closing_line(line) || script_indent(text.data + start) > sc->indent) {
			scan_body(sc, text, start, end);
			capture(sc, end, true, false); // nothing to complete inside a body
			return;
		}
		sc->in_body = false;
		start = (usize)(line.data - text.data) + 1;
		end_script(sc, start);
	}
	Symbol sym;
	bool code = !sc->in_comment && !sc->in_options && !sc->want_body;
	if (code && scan_declaration(text, start, end, &sym)) {
		// A missing brace above must not swallow this declaration.
		close_block(sc, start > 0 ? start - 1 : 0);
		sc->open = (i64)push_symbol(&sc->syms, sym);
		sc->depth = 0;
		usize value = skip_spaces(text, skip_spaces(text, sym.span.end, end) + 1, end); // past `=`
		if (is_call(sym.kind, sv_sub(text, value, end - value))) {
			close_block(sc, end); // it ends on its own line
		}
	} else if (code && scan_include(text, start, end, &sym)) {
		push_symbol(&sc->syms, sym);
	}

	bool in_string = false;
	usize from = sc->in_options || sc->want_body ? scan_script(sc, text, start, end) : start;
	for (usize i = from; i < end; i++) {
		capture(sc, i, in_string, false);
		char ch = text.data[i];
		char next = i + 1 < end ? text.data[i + 1] : '\0';
		if (sc->in_comment) {
			if (ch == '*' && next == '/') {
				sc->in_comment = false;
				i++;
			}
		} else if (in_string) {
			if (ch == '\\') {
				i++;
			} else if (ch == '"') {
				in_string = false;
			}
		} else if (ch == '"') {
			in_string = true;
		} else if (ch == '/' && next == '/') {
			capture(sc, sc->stop < end ? sc->stop : end, false, true);
			return;
		} else if (ch == '/' && next == '*') {
			sc->in_comment = true;
			i++;
		} else if (ch == 's' && starts_script(text, start, i, end)) {
			usize after = skip_spaces(text, i + 6, end);
			sc->in_options = text.data[after] == '(';
			sc->want_body = !sc->in_options;
			sc->in_after = false;
			sc->indent = script_indent(text.data + start);
			i = scan_script(sc, text, after + (sc->in_options ? 1 : 0), end) - 1;
		} else if (ch == '&' && (isalpha((u8)next) || next == '_')) {
			usize name_end = skip_ident(text, i + 1, end);
			push_symbol(
				&sc->syms, (Symbol){.role = SYM_REFERENCE,
									.name = sv_sub(text, i + 1, name_end - i - 1),
									.span = {i + 1, name_end},
									.file = -1}
			);
			i = name_end - 1;
		} else if (ch == '{') {
			sc->depth++;
		} else if (ch == '}' && sc->depth > 0 && --sc->depth == 0) {
			close_block(sc, i + 1);
		}
	}
	capture(sc, end, in_string, false);
}

// Scans all of `text`, keeping the context at `stop`.
static Scan scan_text(Arena *a, StrView text, usize stop)
{
	Scan sc = {.syms = {.a = a}, .stop = stop, .ctx_decl = -1, .open = -1};
	usize start = 0;
	while (start <= text.len) {
		const char *nl = memchr(text.data + start, '\n', text.len - start);
		usize end = nl ? (usize)(nl - text.data) : text.len;
		scan_line(&sc, text, start, end);
		if (!nl) {
			break;
		}
		start = end + 1;
	}
	close_block(&sc, text.len);
	sc.ctx.decl = sc.ctx_decl >= 0 ? &sc.syms.items[sc.ctx_decl] : NULL;
	return sc;
}

IndexContext index_context_at(Arena *a, StrView text, usize offset)
{
	return scan_text(a, text, offset).ctx;
}

IndexFile index_scan(Arena *a, StrView text)
{
	Scan sc = scan_text(a, text, text.len);
	return (IndexFile){.text = text, .syms = sc.syms.items, .n_syms = sc.syms.len};
}

const Symbol *index_symbol_at(const IndexFile *f, usize offset)
{
	for (usize i = 0; i < f->n_syms; i++) {
		if (f->syms[i].span.start <= offset && offset <= f->syms[i].span.end) {
			return &f->syms[i];
		}
	}
	return NULL;
}

const Symbol *index_declaration(const Index *idx, StrView name, const IndexFile **out_file)
{
	for (usize i = 0; i < idx->n_files; i++) {
		const IndexFile *f = &idx->files[i];
		for (usize k = 0; k < f->n_syms; k++) {
			if (f->syms[k].role == SYM_DECLARATION && sv_eq(f->syms[k].name, name)) {
				if (out_file) {
					*out_file = f;
				}
				return &f->syms[k];
			}
		}
	}
	return NULL;
}

/* ─── The include graph ─── */

typedef struct {
	Arena *a;
	const LspSession *s;
	IndexFile *items;
	usize len;
	usize cap;
} FileList;

static bool file_is(const IndexFile *f, const char *uri)
{
	return strcmp(f->uri, uri) == 0 || (f->path && lsp_uri_names(uri, f->path));
}

static i64 find_file(const IndexFile *files, usize n, const char *uri)
{
	for (usize i = 0; i < n; i++) {
		if (file_is(&files[i], uri)) {
			return (i64)i;
		}
	}
	return -1;
}

/* Adds the manifest at `uri` (at `path` when it is a file), read from the
 * session or the disk, and returns its index, or -1 when it cannot be read. */
static i64 add_file(FileList *l, const char *uri, const char *path)
{
	i64 found = find_file(l->items, l->len, uri);
	if (found >= 0) {
		return found;
	}

	const LspDocument *d = path ? lsp_document_at(l->s, path) : lsp_document(l->s, uri);
	StrView text;
	if (d) {
		uri = d->uri;
		text = sv_new(d->text, d->text_len);
	} else {
		if (!path) {
			return -1;
		}
		char *content;
		Result r = fs_read_file(l->a, path, &content);
		if (!r.ok) {
			result_free(&r);
			return -1;
		}
		text = sv_fromc(content);
	}

	if (l->len == l->cap) {
		usize cap = l->cap ? l->cap * 2 : 8;
		IndexFile *grown = arena_alloc(l->a, cap * sizeof(*grown));
		if (l->len) {
			memcpy(grown, l->items, l->len * sizeof(*grown));
		}
		l->items = grown;
		l->cap = cap;
	}
	IndexFile f = index_scan(l->a, text);
	f.uri = uri;
	f.path = path;
	l->items[l->len] = f;
	return (i64)l->len++;
}

// Adds the manifests included by file `first` and the ones after it, transitively.
static void add_includes(FileList *l, usize first)
{
	for (usize i = first; i < l->len; i++) {
		const char *from = l->items[i].path;
		for (usize k = 0; from && k < l->items[i].n_syms; k++) {
			if (l->items[i].syms[k].role != SYM_INCLUDE) {
				continue;
			}
			// As the preprocessor resolves it: relative to the including file.
			const char *rel_path = rnstr_sv_dup(l->a, l->items[i].syms[k].name);
			const char *path = path_normalize(
				l->a, rel_path[0] == '/' ?
							  rel_path :
							  rnstr_path(l->a, path_dirname(l->a, from), rel_path, NULL)
			);
			i64 to = add_file(l, lsp_path_to_uri(l->a, path), path);
			// Index again: add_file may have moved the array.
			l->items[i].syms[k].file = (i32)to;
		}
	}
}

const char *index_project_of(Arena *a, const LspSession *s, const char *path)
{
	const char *dir = path_dirname(a, path);
	for (;;) {
		const char *candidate = rnstr_path(a, dir, "project.nour", NULL);
		if (strcmp(candidate, path) == 0 || lsp_document_at(s, candidate) ||
			fs_file_exists(candidate)) {
			return candidate;
		}
		if (strcmp(dir, "/") == 0 || strcmp(dir, ".") == 0) {
			return NULL;
		}
		dir = path_dirname(a, dir);
	}
}

Index index_build(Arena *a, const LspSession *s, const char *uri)
{
	FileList	l = {.a = a, .s = s};
	Index idx = {0};
	const char *path = lsp_uri_to_path(a, uri);
	const char *root = path ? index_project_of(a, s, path) : NULL;
	if (root && add_file(&l, lsp_path_to_uri(a, root), root) >= 0) {
		idx.root_dir = path_dirname(a, root);
		add_includes(&l, 0);
	}
	// A manifest its project does not include is indexed on its own.
	if (find_file(l.items, l.len, uri) < 0) {
		usize first = l.len;
		if (add_file(&l, uri, path) >= 0) {
			add_includes(&l, first);
		}
	}
	idx.files = l.items;
	idx.n_files = l.len;
	return idx;
}

const IndexFile *index_file(const Index *idx, const char *uri)
{
	i64 i = find_file(idx->files, idx->n_files, uri);
	return i >= 0 ? &idx->files[i] : NULL;
}
