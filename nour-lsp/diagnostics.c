/* Diagnostics: a manifest is preprocessed as `nour build` does, with open
 * documents read before the disk, and the C compiler checks the result in a
 * temporary directory. Its `file:line:col: severity: message` lines, which the
 * preprocessor's `#line` markers point at the `.nour` files, are published per
 * file. */

#include "lsp.h"
#include "fs.h"
#include "index.h"
#include "json.h"
#include "parser.h"
#include "proc.h"
#include "toolchain.h"
#include "uri.h"
#include "utils.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

// LSP's DiagnosticSeverity.
#define SEVERITY_ERROR	 1
#define SEVERITY_WARNING 2
#define NO_MEMBER		 "has no member named"

// A file whose last published diagnostics were not empty, and the check that found them.
struct LspPublished {
	char *root;
	char *uri;
};

typedef struct {
	const char *path;
	const char *text;
} CheckedFile;

typedef struct {
	const char *path;
	u32			line; // zero-based
	u32			col; // zero-based, in bytes
	i32			severity;
	const char *message;
	bool		whole_line; // no column in the manifest line could be found
} Diag;

// One run of the compiler over the manifest at `root` and what it includes.
typedef struct {
	LspSession	*s;
	Arena		*a;
	const char	*root;
	bool		 preprocessed;
	CheckedFile *files;
	usize		 n_files;
	usize		 cap_files;
	Diag		*diags;
	usize		 n_diags;
	usize		 cap_diags;
} Check;

static void *grow(Arena *a, void *items, usize len, usize *cap, usize size)
{
	if (len < *cap) {
		return items;
	}
	usize n = *cap ? *cap * 2 : 8;
	void *grown = arena_alloc(a, n * size);
	if (len) {
		memcpy(grown, items, len * size);
	}
	*cap = n;
	return grown;
}

static const CheckedFile *find_file(const Check *c, const char *path);

// A file included twice is published once.
static void add_file(Check *c, const char *path, const char *text)
{
	if (find_file(c, path)) {
		return;
	}
	c->files = grow(c->a, c->files, c->n_files, &c->cap_files, sizeof(*c->files));
	c->files[c->n_files++] = (CheckedFile){.path = path, .text = text};
}

static const CheckedFile *find_file(const Check *c, const char *path)
{
	for (usize i = 0; i < c->n_files; i++) {
		if (strcmp(c->files[i].path, path) == 0) {
			return &c->files[i];
		}
	}
	return NULL;
}

static void
add_diag(Check *c, const char *path, u32 line, u32 col, i32 severity, const char *message)
{
	c->diags = grow(c->a, c->diags, c->n_diags, &c->cap_diags, sizeof(*c->diags));
	c->diags[c->n_diags++] = (Diag){.path = path_normalize(c->a, path),
									.line	  = line,
									.col	  = col,
									.severity = severity,
									.message  = message};
}

/* ─── Reading manifests ─── */

/* The preprocessor's reader: the editor's unsaved text wins over the disk. The
 * preprocessor joins include paths as written, so `core/../other/mod.nour`
 * is the open `other/mod.nour`. */
static Result read_manifest(void *ctx, const char *path, const char **out)
{
	Check *c = ctx;
	path = path_normalize(c->a, path);
	const LspDocument *d = lsp_document_at(c->s, path);
	if (d) {
		*out = d->text;
	} else {
		char *text = NULL;
		Try(fs_read_file(c->a, path, &text));
		*out = text;
	}
	add_file(c, path, *out);
	return Ok(NULL);
}

/* ─── Compiler output ─── */

static bool parse_u32(StrView sv, u32 *out)
{
	if (sv.len == 0 || sv.len > 9) {
		return false;
	}
	u32 n = 0;
	for (usize i = 0; i < sv.len; i++) {
		if (!isdigit((u8)sv.data[i])) {
			return false;
		}
		n = n * 10 + (u32)(sv.data[i] - '0');
	}
	*out = n;
	return true;
}

// Splits `sv` at its last `:`.
static bool split_last_colon(StrView sv, StrView *left, StrView *right)
{
	for (usize i = sv.len; i > 0; i--) {
		if (sv.data[i - 1] == ':') {
			*left  = sv_sub(sv, 0, i - 1);
			*right = sv_sub(sv, i, sv.len - i);
			return true;
		}
	}
	return false;
}

/* One `path:line:col: severity: message` line. Notes and the compiler's source
 * excerpts are skipped. */
static void parse_output_line(Check *c, StrView line)
{
	static const struct {
		const char *marker;
		i32 severity;
	} kinds[] = {
		{": fatal error: ", SEVERITY_ERROR},
		{": error: ", SEVERITY_ERROR},
		{": warning: ", SEVERITY_WARNING},
	};

	const char *text = rnstr_sv_dup(c->a, line);
	for (usize k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
		const char *at = strstr(text, kinds[k].marker);
		if (!at) {
			continue;
		}

		// `path:line:col`, or `path:line` from a compiler that gives no column.
		StrView path, last, head, prev;
		u32 line_no = 0, col = 1;
		if (!split_last_colon(sv_new(text, (usize)(at - text)), &path, &last) ||
			!parse_u32(last, &line_no)) {
			return;
		}
		if (split_last_colon(path, &head, &prev) && parse_u32(prev, &line_no)) {
			parse_u32(last, &col);
			path = head;
		}
		const char *message = at + strlen(kinds[k].marker);
		add_diag(
			c, rnstr_sv_dup(c->a, path), line_no ? line_no - 1 : 0, col ? col - 1 : 0,
			kinds[k].severity, message
		);
		return;
	}
}

static void remove_temp_dir(const char *dir)
{
	Result r = fs_remove_dir(dir);
	result_free(&r);
}

// Line `*line` of `text`; past the end, its last line, and `*line` says which.
static StrView line_of(const char *text, u32 *line)
{
	const char *start = text;
	u32 i = 0;
	for (; i < *line; i++) {
		const char *nl = strchr(start, '\n');
		if (!nl || !nl[1]) {
			break;
		}
		start = nl + 1;
	}
	*line		   = i;
	const char *nl = strchr(start, '\n');
	return sv_new(start, nl ? (usize)(nl - start) : strlen(start));
}

/* ─── Columns ─── */

/* The preprocessor adds text inside manifest lines (array casts, terminators,
 * rewritten paths), so the compiler's column counts the generated line. The
 * `#line` markers say which generated line came from which manifest line. */

// `#line N "path"` as the preprocessor writes it.
static bool parse_line_marker(Arena *a, StrView line, u32 *line_no, const char **path)
{
	if (!sv_starts(line, SV("#line "))) {
		return false;
	}
	usize i = strlen("#line ");
	u32 n = 0;
	for (; i < line.len && isdigit((u8)line.data[i]); i++) {
		n = n * 10 + (u32)(line.data[i] - '0');
	}
	if (i + 1 >= line.len || line.data[i] != ' ' || line.data[i + 1] != '"') {
		return false;
	}
	strbuf_open(a);
	for (i += 2; i < line.len && line.data[i] != '"'; i++) {
		if (line.data[i] == '\\' && i + 1 < line.len) {
			i++;
		}
		strbuf_putc(a, line.data[i]);
	}
	*path	 = path_normalize(a, strbuf_finish(a));
	*line_no = n;
	return true;
}

/* Byte `col` of `gen`, which is `src` with text inserted, as a byte of `src`:
 * a column inside inserted text moves to the source text after it. Says
 * whether `gen` holds all of `src` in order, so the answer can be trusted. */
static bool source_col(StrView gen, StrView src, u32 col, u32 *out)
{
	usize j = 0;
	u32 at = 0;
	for (usize i = 0; i < gen.len; i++) {
		if (i == col) {
			at = (u32)j;
		}
		if (j < src.len && gen.data[i] == src.data[j]) {
			j++;
		}
	}
	if (col >= gen.len) {
		at = (u32)j;
	}
	*out = at;
	return j == src.len;
}

// The identifier of `text` that holds byte `col`, empty when none does.
static StrView word_at(StrView text, usize col, usize *start)
{
	*start = col;
	if (col >= text.len || !is_ident_char(text.data[col])) {
		return sv_new(text.data, 0);
	}
	usize end = col;
	while (*start > 0 && is_ident_char(text.data[*start - 1])) {
		(*start)--;
	}
	while (end < text.len && is_ident_char(text.data[end])) {
		end++;
	}
	return sv_sub(text, *start, end - *start);
}

// Whether `word` stands as a whole identifier exactly once in `text`, and where.
static bool find_word_once(StrView text, StrView word, usize *at)
{
	usize found = 0;
	for (usize i = 0; i + word.len <= text.len; i++) {
		bool whole = (i == 0 || !is_ident_char(text.data[i - 1])) &&
					 (i + word.len == text.len || !is_ident_char(text.data[i + word.len]));
		if (whole && memcmp(text.data + i, word.data, word.len) == 0) {
			*at = i;
			found++;
		}
	}
	return found == 1;
}

/* Where `message` quotes `word` as `'word'`, or its length when it does not.
 * Compilers quote the name an error is about first. */
static usize quoted_at(const char *message, StrView word)
{
	for (const char *p = message; word.len && (p = strchr(p, '\'')); p++) {
		if (strncmp(p + 1, word.data, word.len) == 0 && p[word.len + 1] == '\'') {
			return (usize)(p - message);
		}
	}
	return strlen(message);
}

/* Maps `d->col`, which the compiler counts on a generated line it read as
 * `d->line` of `d->path`, to a byte of `src`, that manifest line. Lines the
 * preprocessor added count as that line until a `#line` marker corrects the
 * count, and a one-line declaration becomes one generated line per field, so
 * several generated lines can claim the column. One that holds all of `src`
 * maps it by position; a field cut from `src` maps it by the identifier there,
 * when `src` holds that identifier once. The line whose identifier the message
 * quotes first is the one meant; when that is no single line, or its column
 * cannot be mapped, no column is trusted. */
static bool map_column(Arena *a, const char *generated, const Diag *d, StrView src, u32 *col)
{
	const char *at_path = NULL;
	u32 at_line = 0; // one-based, as the compiler counts
	bool found = false, trusted = false;
	u32 best = 0;
	usize best_quote = 0;
	for (const char *p = generated; *p;) {
		const char *nl = strchr(p, '\n');
		StrView l = sv_new(p, nl ? (usize)(nl - p) : strlen(p));
		p += l.len + (nl ? 1 : 0);
		if (parse_line_marker(a, l, &at_line, &at_path)) {
			continue;
		}
		bool claims = at_path && at_line == d->line + 1 && strcmp(at_path, d->path) == 0;
		at_line++;
		if (!claims) {
			continue;
		}

		u32 mapped;
		usize	word_start, src_at;
		StrView word = word_at(l, d->col, &word_start);
		bool	ok = source_col(l, src, d->col, &mapped);
		if (!ok && word.len && find_word_once(src, word, &src_at)) {
			mapped = (u32)(src_at + (d->col - word_start));
			ok = true;
		}
		// gcc quotes the type before the field it has no member for.
		const char *field = strstr(d->message, NO_MEMBER);
		usize quote = quoted_at(field ? field : d->message, word);
		if (!found || quote < best_quote) {
			best = mapped;
			best_quote = quote;
			trusted = ok;
		} else if (quote == best_quote && (!ok || mapped != best)) {
			trusted = false;
		}
		found = true;
	}
	if (!trusted) {
		return false;
	}
	*col = best;
	return true;
}

/* After a field the struct lacks, gcc takes its value for the next field and
 * warns about the type. Those warnings go, leaving the mistake itself. */
static void drop_followups(Check *c)
{
	usize kept = 0;
	for (usize i = 0; i < c->n_diags; i++) {
		Diag d = c->diags[i];
		bool followup = false;
		for (usize j = 0; d.severity == SEVERITY_WARNING && j < c->n_diags; j++) {
			const Diag *e = &c->diags[j];
			followup |=
				e->line == d.line && strstr(e->message, NO_MEMBER) && strcmp(e->path, d.path) == 0;
		}
		if (!followup) {
			c->diags[kept++] = d;
		}
	}
	c->n_diags = kept;
}

static void map_columns(Check *c, const char *generated)
{
	for (usize i = 0; i < c->n_diags; i++) {
		Diag *d = &c->diags[i];
		const CheckedFile *file = find_file(c, d->path);
		if (!file) {
			continue;
		}
		u32 line = d->line;
		StrView src = line_of(file->text, &line);
		if (line != d->line || !map_column(c->a, generated, d, src, &d->col)) {
			d->whole_line = true;
		}
	}
}

// Runs the compiler over `generated` in a temporary directory, never the project's.
static Result compile_check(Check *c, const char *generated)
{
	const char *dir;
	Try(fs_make_temp_dir(c->a, "nour-lsp-", &dir));
	defer(remove_temp_dir, dir);

	const char *src = rnstr_path(c->a, dir, "manifest.c", NULL);
	const char *log = rnstr_path(c->a, dir, "cc.log", NULL);
	Try(fs_write_file(src, generated));

	// stdin is the editor's channel: the compiler must not read from it. The C
	// locale keeps its messages in English with plain quotes, and a tab stop of one
	// makes gcc count a tab as one column, as clang does.
	const char *cc = NULL;
	Try(host_cc(c->a, &cc));
#ifdef _WIN32
	const char *cmd = rnstr_sprintf(
		c->a, "%s %s %s", cc,
		toolchain_is_msvc(cc) ? "/nologo /std:c11 /Zs" : "-fsyntax-only -ftabstop=1 -x c",
		sh_quote(c->a, src)
	);
	i32 status;
	Try(proc_run(cmd, log, &status));
#else
	const char *cmd = rnstr_sprintf(
		c->a, "LC_ALL=C %s -fsyntax-only -ftabstop=1 -x c %s > %s 2>&1 < /dev/null", cc,
		sh_quote(c->a, src), sh_quote(c->a, log)
	);
	i32 status = system(cmd);
#endif

	char *output = NULL;
	Try(fs_read_file(c->a, log, &output));
	usize before = c->n_diags;
	for (const char *p = output; *p;) {
		const char *nl = strchr(p, '\n');
		usize len = nl ? (usize)(nl - p) : strlen(p);
		parse_output_line(c, sv_new(p, len));
		p += len + (nl ? 1 : 0);
	}
	// A compiler that failed without a word we understand still has to be heard.
	if (status != 0 && c->n_diags == before) {
		const char *nl = strchr(output, '\n');
		const char *first = nl ? rnstr_sprintf(c->a, "%.*s", (int)(nl - output), output) : output;
		return Err("manifest check failed: %s", *first ? first : "compiler exited with an error");
	}
	return Ok(NULL);
}

static void run_check(Check *c, bool lone)
{
	const char *text = NULL;
	Result r = read_manifest(c, c->root, &text);
	if (!r.ok) {
		add_file(c, c->root, "");
		add_diag(c, c->root, 0, 0, SEVERITY_ERROR, rnstr_dup(c->a, r.error));
		result_free(&r);
		return;
	}

	PreprocessOptions opt = {
		.read				   = read_manifest,
		.ctx				   = c,
		.project_optional	   = lone,
		.include_errors_inline = true,
	};
	char *generated = NULL;
	r = preprocess_manifest(c->root, text, &opt, &generated);
	if (r.ok) {
		c->preprocessed = true;
		r = compile_check(c, generated);
		drop_followups(c);
		map_columns(c, generated);
		free(generated);
	}
	if (!r.ok) {
		add_diag(c, c->root, 0, 0, SEVERITY_ERROR, rnstr_dup(c->a, r.error));
		result_free(&r);
	}
}

/* ─── Publishing ─── */

// Byte `col` of `line` in the client's units: UTF-8 bytes, or UTF-16 code units.
static u32 to_client_col(const LspSession *s, StrView line, usize col)
{
	if (s->utf8) {
		return (u32)col;
	}
	u32 units = 0;
	for (usize i = 0; i < col && i < line.len; i++) {
		u8 ch = (u8)line.data[i];
		if ((ch & 0xC0) == 0x80) {
			continue; // continuation byte
		}
		units += (ch >= 0xF0) ? 2 : 1;
	}
	return units;
}

static void write_position(JsonWriter *w, u32 line, u32 character)
{
	json_obj_begin(w);
	json_key(w, "line");
	json_num(w, line);
	json_key(w, "character");
	json_num(w, character);
	json_obj_end(w);
}

/* The compiler names one point; the range covers the word that starts there,
 * such as a mistyped field, or one character. */
static void write_diag(const Check *c, JsonWriter *w, const Diag *d, const char *text)
{
	u32 line_no = d->line;
	StrView line = line_of(text, &line_no);
	usize	start = d->col < line.len ? d->col : line.len;
	usize	end = start;
	if (d->whole_line || line_no != d->line) {
		StrView t = sv_trim(line);
		start = t.len ? (usize)(t.data - line.data) : 0;
		end = start + t.len;
	}
	while (end < line.len && is_ident_char(line.data[end])) {
		end++;
	}
	if (end == start && end < line.len) {
		end++;
	}

	json_obj_begin(w);
	json_key(w, "range");
	json_obj_begin(w);
	json_key(w, "start");
	write_position(w, line_no, to_client_col(c->s, line, start));
	json_key(w, "end");
	write_position(w, line_no, to_client_col(c->s, line, end));
	json_obj_end(w);
	json_key(w, "severity");
	json_num(w, d->severity);
	json_key(w, "source");
	json_str(w, "nour");
	json_key(w, "message");
	json_str(w, d->message);
	json_obj_end(w);
}

// The URI the editor knows `path` by: an open document's own, else one made from it.
static const char *uri_of(const Check *c, const char *path)
{
	const LspDocument *d = lsp_document_at(c->s, path);
	return d ? d->uri : lsp_path_to_uri(c->a, path);
}

static usize publish(const Check *c, LspReplies *out, const char *uri, const CheckedFile *file)
{
	const char *path = file ? file->path : NULL;
	const LspDocument *d = path ? lsp_document_at(c->s, path) : lsp_document(c->s, uri);
	usize count = 0;

	JsonWriter w = json_writer_open(c->a);
	json_obj_begin(&w);
	json_key(&w, "jsonrpc");
	json_str(&w, "2.0");
	json_key(&w, "method");
	json_str(&w, "textDocument/publishDiagnostics");
	json_key(&w, "params");
	json_obj_begin(&w);
	json_key(&w, "uri");
	json_str(&w, uri);
	if (d) {
		json_key(&w, "version");
		json_num(&w, (f64)d->version);
	}
	json_key(&w, "diagnostics");
	json_arr_begin(&w);
	for (usize i = 0; file && i < c->n_diags; i++) {
		const Diag *diag = &c->diags[i];
		// Lines the compiler places outside every manifest belong to the root.
		const CheckedFile *owner = find_file(c, diag->path);
		if (owner == file) {
			write_diag(c, &w, diag, file->text);
			count++;
		} else if (!owner && file->path == c->files[0].path) {
			Diag at_top = *diag;
			at_top.line = 0;
			at_top.col = 0;
			write_diag(c, &w, &at_top, file->text);
			count++;
		}
	}
	json_arr_end(&w);
	json_obj_end(&w);
	json_obj_end(&w);
	lsp_replies_push(c->a, out, json_writer_finish(&w));
	return count;
}

static bool find_published(const LspSession *s, const char *root, const char *uri, usize *at)
{
	for (usize i = 0; i < s->n_published; i++) {
		if (strcmp(s->published[i].root, root) == 0 && strcmp(s->published[i].uri, uri) == 0) {
			*at = i;
			return true;
		}
	}
	return false;
}

static void forget_published(LspSession *s, usize i)
{
	free(s->published[i].root);
	free(s->published[i].uri);
	s->published[i] = s->published[--s->n_published];
}

static void remember_published(LspSession *s, const char *root, const char *uri)
{
	usize at;
	if (find_published(s, root, uri, &at)) {
		return;
	}
	if (s->n_published == s->cap_published) {
		usize cap = s->cap_published ? s->cap_published * 2 : 8;
		LspPublished *grown = realloc(s->published, cap * sizeof(*grown));
		if (!grown) {
			return;
		}
		s->published = grown;
		s->cap_published = cap;
	}
	LspPublished p = {.root = sv_dup(sv_fromc(root)), .uri = sv_dup(sv_fromc(uri))};
	if (!p.root || !p.uri) {
		free(p.root);
		free(p.uri);
		return;
	}
	s->published[s->n_published++] = p;
}

/* Publishes every file the check read, empty lists included so fixed errors
 * clear, and clears files this root reported on before but no longer reads. */
static void publish_check(const Check *c, LspReplies *out)
{
	LspSession	*s = c->s;
	const char **uris = arena_alloc(c->a, (c->n_files + 1) * sizeof(*uris));
	for (usize i = 0; i < c->n_files; i++) {
		uris[i] = uri_of(c, c->files[i].path);
		if (publish(c, out, uris[i], &c->files[i])) {
			remember_published(s, c->root, uris[i]);
		} else {
			usize at;
			if (find_published(s, c->root, uris[i], &at)) {
				forget_published(s, at);
			}
		}
	}
	for (usize i = s->n_published; i > 0; i--) {
		const LspPublished *p = &s->published[i - 1];
		if (strcmp(p->root, c->root) != 0) {
			continue;
		}
		bool read = false;
		for (usize j = 0; j < c->n_files && !read; j++) {
			read = strcmp(uris[j], p->uri) == 0;
		}
		if (!read) {
			publish(c, out, p->uri, NULL);
			forget_published(s, i - 1);
		}
	}
}

void lsp_clear_diagnostics(LspSession *s, Arena *a, LspReplies *out, const char *uri)
{
	JsonWriter w = json_writer_open(a);
	json_obj_begin(&w);
	json_key(&w, "jsonrpc");
	json_str(&w, "2.0");
	json_key(&w, "method");
	json_str(&w, "textDocument/publishDiagnostics");
	json_key(&w, "params");
	json_obj_begin(&w);
	json_key(&w, "uri");
	json_str(&w, uri);
	json_key(&w, "diagnostics");
	json_raw(&w, "[]");
	json_obj_end(&w);
	json_obj_end(&w);
	lsp_replies_push(a, out, json_writer_finish(&w));

	for (usize i = s->n_published; i > 0; i--) {
		if (strcmp(s->published[i - 1].uri, uri) == 0) {
			forget_published(s, i - 1);
		}
	}
}

void lsp_published_free(LspSession *s)
{
	while (s->n_published) {
		forget_published(s, s->n_published - 1);
	}
	free(s->published);
	s->published = NULL;
	s->cap_published = 0;
}

/* ─── Idle ─── */

bool lsp_checks_pending(const LspSession *s)
{
	for (usize i = 0; i < s->n_docs; i++) {
		if (s->docs[i].check_pending) {
			return true;
		}
	}
	return false;
}

static Check *checked(Check **checks, usize n, const char *root)
{
	for (usize i = 0; i < n; i++) {
		if (strcmp(checks[i]->root, root) == 0) {
			return checks[i];
		}
	}
	return NULL;
}

static Check *check(LspSession *s, Arena *a, LspReplies *out, const char *root, bool lone)
{
	Check *c = arena_alloc(a, sizeof(*c));
	*c		 = (Check){.s = s, .a = a, .root = root};
	run_check(c, lone);
	publish_check(c, out);
	return c;
}

LspReplies lsp_idle(LspSession *s, Arena *a)
{
	LspReplies out = {0};
	Check **checks = arena_alloc(a, (s->n_docs * 2 + 1) * sizeof(*checks));
	usize n_checks = 0;

	for (usize i = 0; i < s->n_docs; i++) {
		if (!s->docs[i].check_pending) {
			continue;
		}
		s->docs[i].check_pending = false;
		const char *path = lsp_uri_to_path(a, s->docs[i].uri);
		if (!path) {
			continue;
		}

		/* A file is checked as part of its project; one the project does not
		 * include, or one outside any project, is checked on its own. */
		const char *root = index_project_of(a, s, path);
		if (root) {
			Check *c = checked(checks, n_checks, root);
			if (!c) {
				c = checks[n_checks++] = check(s, a, &out, root, false);
			}
			if (!c->preprocessed || find_file(c, path)) {
				continue;
			}
		}
		if (!checked(checks, n_checks, path)) {
			checks[n_checks++] = check(s, a, &out, path, true);
		}
	}
	return out;
}
