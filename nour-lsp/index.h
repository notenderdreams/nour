#pragma once

/* The symbol index: what each manifest declares (`Kind name = {`), refers to
 * (`&name`) and includes, merged across the include graph of the project the
 * document belongs to. The scan is line-oriented and tolerates errors: a
 * declaration line starts a new block even when the one before it was never
 * closed. */

#include "json.h"
#include "lsp.h"
#include "schema.h"

typedef enum {
	SYM_DECLARATION,
	SYM_REFERENCE,
	SYM_INCLUDE,
} SymbolRole;

// A range of a file's text, as byte offsets.
typedef struct {
	usize start;
	usize end;
} Span;

typedef struct {
	SymbolRole role;
	StrView name; // the declared or referenced name, or the include path as written
	Span span; // of the name, or of the path inside the quotes
	// Declarations only.
	const SchemaKind *kind;
	Span block; // from the kind to the closing brace, or to the next declaration
	// Includes only: the file index of the included manifest, or -1 when it cannot be read.
	i32 file;
} Symbol;

typedef struct {
	const char *uri;
	const char *path; // NULL for a document that is not a file
	StrView text;
	Symbol *syms;
	usize n_syms;
} IndexFile;

typedef struct {
	IndexFile *files;
	usize n_files;
	const char *root_dir; // of the project's root manifest, or NULL when the file stands alone
} Index;

/* What the cursor is in, from a scan of `text` up to `offset`. `decl` is the
 * declaration whose block holds the offset, or NULL at the top level. */
typedef struct {
	const Symbol *decl;
	i32 depth; // braces open in the current block
	bool in_string;
	bool in_comment;
	bool in_script; // in a script's options or body
} IndexContext;

/* Indexes the document at `uri` and every manifest reachable from its project's
 * root `project.nour` (the nearest one above it). Open documents are read from
 * the session, other files from disk. Safe to call while a JsonWriter is open
 * in `a`. */
Index index_build(Arena *a, const LspSession *s, const char *uri);

/* The `project.nour` that `path` belongs to: the nearest one at or above its
 * directory, open or on disk, or NULL outside any project. */
const char *index_project_of(Arena *a, const LspSession *s, const char *path);

// Scans one manifest's text, with no URI or path and no includes followed.
IndexFile index_scan(Arena *a, StrView text);

// The file of the index at `uri`, or NULL.
const IndexFile *index_file(const Index *idx, const char *uri);

// The symbol of `f` whose span holds `offset` (ends included), or NULL.
const Symbol *index_symbol_at(const IndexFile *f, usize offset);

// The declaration of `name` in any file, or NULL; `out_file` gets its file.
const Symbol *index_declaration(const Index *idx, StrView name, const IndexFile **out_file);

IndexContext index_context_at(Arena *a, StrView text, usize offset);

// The byte offset of an LSP position in `text`, clamped to its line.
usize index_offset_at(StrView text, i64 line, i64 character, bool utf8);

// Writes `{"start":…,"end":…}` for `span` of `text`.
void index_write_range(JsonWriter *w, StrView text, Span span, bool utf8);
