#include "test.h"
#include "support.h"
#include "arena.h"
#include "fs.h"
#include "json.h"
#include "lsp.h"
#include "schema.h"
#include "index.h"

#include "toolchain.h"

#include <stdlib.h>
#include <stddef.h>
#include <string.h>

// Sends one message and returns the parsed reply at `index`, or NULL.
static const JsonValue *
reply_at(LspSession *s, Arena *a, const char *message, usize index, usize *count)
{
	LspReplies r = lsp_handle(s, a, sv_fromc(message));
	if (count)
		*count = r.len;
	if (index >= r.len)
		return NULL;
	Result p = json_parse(a, sv_fromc(r.items[index]));
	if (!p.ok) {
		result_free(&p);
		return NULL;
	}
	return p.value;
}

static const JsonValue *send(LspSession *s, Arena *a, const char *message)
{
	return reply_at(s, a, message, 0, NULL);
}

static usize reply_count(LspSession *s, Arena *a, const char *message)
{
	usize n = 0;
	reply_at(s, a, message, 0, &n);
	return n;
}

#define INITIALIZE                                                                    \
	"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{"            \
	"\"rootUri\":\"file:///p\",\"capabilities\":{\"general\":{\"positionEncodings\":" \
	"[\"utf-16\",\"utf-8\"]}}}}"

static void session_up(LspSession *s, Arena *a)
{
	send(s, a, INITIALIZE);
	send(s, a, "{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}");
}

TEST(Lsp, initialize_returns_capabilities)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);

	const JsonValue *r = send(&s, &a, INITIALIZE);
	ASSERT_NOT_NULL(r);
	ASSERT_STR_EQ(json_path_str(r, "jsonrpc"), "2.0");
	ASSERT_EQ(json_get(r, "id")->num, 1);
	ASSERT_STR_EQ(json_path_str(r, "result.capabilities.positionEncoding"), "utf-8");
	ASSERT_EQ(json_path(r, "result.capabilities.textDocumentSync.change")->num, 1);
	ASSERT_TRUE(json_path(r, "result.capabilities.textDocumentSync.openClose")->b);
	ASSERT_STR_EQ(json_path_str(r, "result.serverInfo.name"), "nour");
}

TEST(Lsp, shutdown_then_exit_ends_the_session)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const JsonValue *r = send(&s, &a, "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"shutdown\"}");
	ASSERT_NOT_NULL(r);
	ASSERT_EQ(json_get(r, "id")->num, 7);
	ASSERT_TRUE(json_is(json_get(r, "result"), JSON_NULL));
	ASSERT_NULL(json_get(r, "error"));
	ASSERT_FALSE(s.exited);

	ASSERT_EQ(reply_count(&s, &a, "{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}"), 0);
	ASSERT_TRUE(s.exited);
	ASSERT_EQ(s.exit_code, 0);
}

TEST(Lsp, exit_without_shutdown_is_an_error_exit)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	send(&s, &a, "{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}");
	ASSERT_TRUE(s.exited);
	ASSERT_EQ(s.exit_code, 1);
}

TEST(Lsp, unknown_method_gets_method_not_found)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const JsonValue *r =
		send(&s, &a, "{\"jsonrpc\":\"2.0\",\"id\":\"x\",\"method\":\"textDocument/nope\"}");
	ASSERT_NOT_NULL(r);
	ASSERT_STR_EQ(json_path_str(r, "id"), "x");
	ASSERT_EQ(json_path(r, "error.code")->num, -32601);
	ASSERT_NULL(json_get(r, "result"));
}

TEST(Lsp, unknown_notification_is_ignored)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	ASSERT_EQ(reply_count(&s, &a, "{\"jsonrpc\":\"2.0\",\"method\":\"$/setTrace\"}"), 0);
}

TEST(Lsp, request_before_initialize_is_refused)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);

	const JsonValue *r = send(&s, &a, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"shutdown\"}");
	ASSERT_EQ(json_path(r, "error.code")->num, -32002);
}

TEST(Lsp, malformed_message_gets_an_error_and_the_session_continues)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);

	const JsonValue *r = send(&s, &a, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":");
	ASSERT_NOT_NULL(r);
	ASSERT_EQ(json_path(r, "error.code")->num, -32700);
	ASSERT_TRUE(json_is(json_get(r, "id"), JSON_NULL));

	r = send(&s, &a, "[1,2]");
	ASSERT_EQ(json_path(r, "error.code")->num, -32600);

	r = send(&s, &a, INITIALIZE);
	ASSERT_NOT_NULL(json_path(r, "result.capabilities"));
}

TEST(Lsp, failing_notification_is_logged_and_the_session_continues)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const JsonValue *r = send(
		&s, &a,
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":"
		"{\"textDocument\":{\"uri\":\"file:///p/project.nour\"}}}"
	);
	ASSERT_STR_EQ(json_path_str(r, "method"), "window/logMessage");
	ASSERT_STR_CONTAINS(json_path_str(r, "params.message"), "textDocument.text");
	ASSERT_NULL(lsp_document(&s, "file:///p/project.nour"));

	r = send(&s, &a, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"shutdown\"}");
	ASSERT_TRUE(json_is(json_get(r, "result"), JSON_NULL));
}

#define DID_OPEN(uri, version, text)                                                       \
	"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":"                 \
	"{\"textDocument\":{\"uri\":\"" uri "\",\"languageId\":\"nour\",\"version\":" #version \
	",\"text\":\"" text "\"}}}"

TEST(Lsp, did_open_then_did_change_keeps_the_latest_text_and_version)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	ASSERT_EQ(
		reply_count(&s, &a, DID_OPEN("file:///p/project.nour", 1, "Module core = {};\\n")), 0
	);
	const LspDocument *d = lsp_document(&s, "file:///p/project.nour");
	ASSERT_NOT_NULL(d);
	ASSERT_STR_EQ(d->text, "Module core = {};\n");
	ASSERT_EQ(d->version, 1);

	send(
		&s, &a,
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":"
		"{\"textDocument\":{\"uri\":\"file:///p/project.nour\",\"version\":3},"
		"\"contentChanges\":[{\"text\":\"first\"},{\"text\":\"Module lsp = {};\"}]}}"
	);
	d = lsp_document(&s, "file:///p/project.nour");
	ASSERT_STR_EQ(d->text, "Module lsp = {};");
	ASSERT_EQ(d->version, 3);
}

TEST(Lsp, did_save_with_text_and_did_close)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	send(&s, &a, DID_OPEN("file:///p/a.nour", 1, "one"));
	send(&s, &a, DID_OPEN("file:///p/b.nour", 1, "two"));
	send(
		&s, &a,
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didSave\",\"params\":"
		"{\"textDocument\":{\"uri\":\"file:///p/b.nour\"},\"text\":\"saved\"}}"
	);
	ASSERT_STR_EQ(lsp_document(&s, "file:///p/b.nour")->text, "saved");

	send(
		&s, &a,
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didClose\",\"params\":"
		"{\"textDocument\":{\"uri\":\"file:///p/a.nour\"}}}"
	);
	ASSERT_NULL(lsp_document(&s, "file:///p/a.nour"));
	ASSERT_STR_EQ(lsp_document(&s, "file:///p/b.nour")->text, "saved");
}

// Parses `in` and writes it back compactly.
static const char *roundtrip(Arena *a, const char *in)
{
	Result r = json_parse(a, sv_fromc(in));
	if (!r.ok) {
		result_free(&r);
		return NULL;
	}
	return json_write(a, r.value);
}

TEST(Json, round_trips_escapes)
{
	arena_scratch(a);
	ASSERT_STR_EQ(
		roundtrip(&a, "\"q\\\"b\\\\s\\/n\\n\\t\\r\\b\\f\\u0001\""),
		"\"q\\\"b\\\\s/n\\n\\t\\r\\b\\f\\u0001\""
	);
	// \u escapes decode to UTF-8, a surrogate pair to one code point.
	ASSERT_STR_EQ(roundtrip(&a, "\"\\u00e9\\ud83d\\ude00\""), "\"\xc3\xa9\xf0\x9f\x98\x80\"");

	Result r = json_parse(&a, sv_fromc("\"a\\u0000b\""));
	ASSERT_TRUE(r.ok);
	ASSERT_EQ(((JsonValue *)r.value)->str.len, 3);
}

TEST(Json, round_trips_nested_arrays_and_objects)
{
	arena_scratch(a);
	ASSERT_STR_EQ(
		roundtrip(
			&a, " { \"a\" : [ 1 , [ ] , { } , { \"b\" : [ true , false ] } ] , \"c\" : { } } "
		),
		"{\"a\":[1,[],{},{\"b\":[true,false]}],\"c\":{}}"
	);
}

TEST(Json, round_trips_numbers_and_null)
{
	arena_scratch(a);
	ASSERT_STR_EQ(
		roundtrip(&a, "[0,-7,2.5,-3e2,1E-3,0.1,12345678901,null]"),
		"[0,-7,2.5,-300,0.001,0.1,12345678901,null]"
	);
}

TEST(Json, rejects_malformed_text)
{
	arena_scratch(a);
	ASSERT_RESULT_ERR(json_parse(&a, sv_fromc("{\"a\":1,}")));
	ASSERT_RESULT_ERR(json_parse(&a, sv_fromc("[1 2]")));
	ASSERT_RESULT_ERR(json_parse(&a, sv_fromc("\"open")));
	ASSERT_RESULT_ERR(json_parse(&a, sv_fromc("\"\\x\"")));
	ASSERT_RESULT_ERR(json_parse(&a, sv_fromc("\"\\ud83d\"")));
	ASSERT_RESULT_ERR(json_parse(&a, sv_fromc("tru")));
	ASSERT_RESULT_ERR(json_parse(&a, sv_fromc("1 2")));
	ASSERT_RESULT_ERR(json_parse(&a, sv_fromc("")));
}

/* ─── Diagnostics ─── */

static const char *file_uri(Arena *a, const char *dir, const char *rel)
{
	return rnstr_sprintf(a, "file://%s/%s", dir, rel);
}

static void notify_doc(
	LspSession *s, Arena *a, const char *method, const char *uri, i64 version, const char *text
) {
	bool open = strcmp(method, "textDocument/didOpen") == 0;
	JsonWriter w = json_writer_open(a);
	json_obj_begin(&w);
	json_key(&w, "jsonrpc");
	json_str(&w, "2.0");
	json_key(&w, "method");
	json_str(&w, method);
	json_key(&w, "params");
	json_obj_begin(&w);
	json_key(&w, "textDocument");
	json_obj_begin(&w);
	json_key(&w, "uri");
	json_str(&w, uri);
	json_key(&w, "version");
	json_num(&w, (f64)version);
	if (open) {
		json_key(&w, "languageId");
		json_str(&w, "nour");
		json_key(&w, "text");
		json_str(&w, text);
	}
	json_obj_end(&w);
	if (!open) {
		json_key(&w, "contentChanges");
		json_arr_begin(&w);
		json_obj_begin(&w);
		json_key(&w, "text");
		json_str(&w, text);
		json_obj_end(&w);
		json_arr_end(&w);
	}
	json_obj_end(&w);
	json_obj_end(&w);
	lsp_handle(s, a, sv_fromc(json_writer_finish(&w)));
}

static void open_doc(LspSession *s, Arena *a, const char *uri, i64 version, const char *text)
{
	notify_doc(s, a, "textDocument/didOpen", uri, version, text);
}

static void change_doc(LspSession *s, Arena *a, const char *uri, i64 version, const char *text)
{
	notify_doc(s, a, "textDocument/didChange", uri, version, text);
}

typedef struct {
	const JsonValue *items[16]; // params of each publishDiagnostics
	usize			 len;
} Published;

// Lets the session run its pending checks and collects what it publishes.
static Published idle(LspSession *s, Arena *a)
{
	Published p = {0};
	LspReplies r = lsp_idle(s, a);
	for (usize i = 0; i < r.len && p.len < 16; i++) {
		Result m = json_parse(a, sv_fromc(r.items[i]));
		if (!m.ok) {
			result_free(&m);
			continue;
		}
		const char *method = json_path_str(m.value, "method");
		if (method && strcmp(method, "textDocument/publishDiagnostics") == 0)
			p.items[p.len++] = json_get(m.value, "params");
	}
	return p;
}

// The diagnostics last published for `uri`, or NULL when none were.
static const JsonValue *diagnostics_for(const Published *p, const char *uri)
{
	const JsonValue *found = NULL;
	for (usize i = 0; i < p->len; i++) {
		const char *u = json_path_str(p->items[i], "uri");
		if (u && strcmp(u, uri) == 0)
			found = json_get(p->items[i], "diagnostics");
	}
	return found;
}

static f64 diag_num(const JsonValue *diags, usize i, const char *path)
{
	const JsonValue *v = json_path(diags->arr.items[i], path);
	return v ? v->num : -1;
}

#define APP_PROJECT            \
	"Project P = {\n"          \
	"\t.targets = { &app },\n" \
	"};\n"

TEST(LspDiagnostics, field_typo_is_an_error_at_its_line_and_column)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(&s, &a, uri, 1, "Executable app = {\n\t.srcs = { \"main.c\" },\n};\n" APP_PROJECT);
	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, uri);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 1);
	ASSERT_EQ(diag_num(d, 0, "severity"), 1);
	ASSERT_EQ(diag_num(d, 0, "range.start.line"), 1);
	ASSERT_EQ(diag_num(d, 0, "range.start.character"), 2);
	ASSERT_EQ(diag_num(d, 0, "range.end.character"), 6);
	ASSERT_STR_CONTAINS(json_path_str(d->arr.items[0], "message"), "srcs");
}

TEST(LspDiagnostics, a_missing_host_compiler_is_reported_on_the_manifest)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *old_path = rnstr_dup(&a, getenv("PATH"));
	const char *old_cc = getenv("NOUR_CC");
	old_cc = old_cc ? rnstr_dup(&a, old_cc) : NULL;
	setenv("PATH", td.path, 1); // a directory with no compiler in it
	unsetenv("NOUR_CC");
	host_cc_reset();

	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(&s, &a, uri, 1, "Executable app = {};\n" APP_PROJECT);
	Published p = idle(&s, &a);

	setenv("PATH", old_path, 1);
	if (old_cc) {
		setenv("NOUR_CC", old_cc, 1);
	}
	host_cc_reset();

	const JsonValue *d = diagnostics_for(&p, uri);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 1);
	ASSERT_EQ(diag_num(d, 0, "severity"), 1);
	ASSERT_STR_CONTAINS(json_path_str(d->arr.items[0], "message"), "no C compiler found");
}

TEST(LspDiagnostics, field_typo_in_a_one_line_declaration_underlines_that_field)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(
		&s, &a, uri, 1, "Executable app = { .root = \"m.c\", .srcs = { \"a.c\" } };\n" APP_PROJECT
	);
	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, uri);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 1);
	ASSERT_EQ(diag_num(d, 0, "range.start.line"), 0);
	ASSERT_EQ(diag_num(d, 0, "range.start.character"), 35);
	ASSERT_EQ(diag_num(d, 0, "range.end.character"), 39);
}

TEST(LspDiagnostics, an_ambiguous_one_line_error_underlines_the_whole_line)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	// `srcs` is both the name and the mistyped field: no column can be told apart.
	const char *line = "Executable srcs = { .srcs = { \"a.c\" } };";
	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(
		&s, &a, uri, 1, rnstr_sprintf(&a, "%s\nProject P = {\n\t.targets = { &srcs },\n};\n", line)
	);
	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, uri);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 1);
	ASSERT_EQ(diag_num(d, 0, "range.start.line"), 0);
	ASSERT_EQ(diag_num(d, 0, "range.start.character"), 0);
	ASSERT_EQ(diag_num(d, 0, "range.end.character"), strlen(line));
}

TEST(LspDiagnostics, reference_to_a_missing_target_is_an_error_on_its_line)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(
		&s, &a, uri, 1,
		"Executable app = {\n"
		"\t.sources = { \"main.c\" },\n"
		"\t.deps = { &missing },\n"
		"};\n" APP_PROJECT
	);
	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, uri);
	ASSERT_NOT_NULL(d);
	ASSERT_GE(d->arr.len, 1);
	ASSERT_EQ(diag_num(d, 0, "range.start.line"), 2);
	ASSERT_EQ(diag_num(d, 0, "range.start.character"), 12);
	ASSERT_STR_CONTAINS(json_path_str(d->arr.items[0], "message"), "missing");
}

TEST(LspDiagnostics, missing_comma_is_an_error)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(
		&s, &a, uri, 1,
		"Executable app = {\n"
		"\t.sources = { \"main.c\" }\n"
		"\t.defines = { \"X\" },\n"
		"};\n" APP_PROJECT
	);
	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, uri);
	ASSERT_NOT_NULL(d);
	ASSERT_GE(d->arr.len, 1);
	ASSERT_EQ(diag_num(d, 0, "severity"), 1);
	ASSERT_GE(diag_num(d, 0, "range.start.line"), 1);
	ASSERT_LE(diag_num(d, 0, "range.start.line"), 2);
}

TEST(LspDiagnostics, error_in_an_unsaved_included_file_is_published_for_that_file)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	write_test_file(td.path, "project.nour", "#include \"lib/mod.nour\"\n" APP_PROJECT);
	write_test_file(td.path, "lib/mod.nour", "Executable app = {\n\t.sources = { \"m.c\" },\n};\n");

	const char *root = file_uri(&a, td.path, "project.nour");
	const char *mod = file_uri(&a, td.path, "lib/mod.nour");
	// The typo exists only in the editor; the copy on disk is fine.
	open_doc(&s, &a, mod, 4, "Executable app = {\n\t.srcs = { \"m.c\" },\n};\n");

	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, mod);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 1);
	ASSERT_EQ(diag_num(d, 0, "range.start.line"), 1);
	ASSERT_EQ(diag_num(d, 0, "range.start.character"), 2);
	const JsonValue *rd = diagnostics_for(&p, root);
	ASSERT_TRUE(!rd || rd->arr.len == 0);
}

static usize publish_count(const Published *p, const char *uri)
{
	usize n = 0;
	for (usize i = 0; i < p->len; i++) {
		const char *u = json_path_str(p->items[i], "uri");
		if (u && strcmp(u, uri) == 0) {
			n++;
		}
	}
	return n;
}

TEST(LspDiagnostics, an_unsaved_file_reached_through_dot_dot_is_checked_once_as_open)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	write_test_file(td.path, "project.nour", "#include \"core/mod.nour\"\n" APP_PROJECT);
	write_test_file(td.path, "core/mod.nour", "#include \"../other/mod.nour\"\n");
	write_test_file(
		td.path, "other/mod.nour", "Executable app = {\n\t.sources = { \"m.c\" },\n};\n"
	);

	const char *other = file_uri(&a, td.path, "other/mod.nour");
	open_doc(&s, &a, other, 2, "Executable app = {\n\t.srcs = { \"m.c\" },\n};\n");

	Published p = idle(&s, &a);
	for (usize i = 0; i < p.len; i++) {
		EXPECT_NULL(strstr(json_path_str(p.items[i], "uri"), ".."));
	}
	EXPECT_EQ(publish_count(&p, other), 1);
	const JsonValue *d = diagnostics_for(&p, other);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 1);
	ASSERT_EQ(diag_num(d, 0, "range.start.line"), 1);
	ASSERT_EQ(diag_num(d, 0, "range.start.character"), 2);
}

TEST(LspDiagnostics, a_module_beside_a_project_at_the_filesystem_root_is_checked_with_it)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	// Both files exist only in the editor; on its own, mod.nour's `&lib` is undeclared.
	const char *root = "file:///project.nour";
	const char *mod = "file:///mod.nour";
	open_doc(
		&s, &a, root, 1,
		"Library lib = {};\n#include \"mod.nour\"\nProject P = {\n\t.targets = { &app },\n};\n"
	);
	open_doc(&s, &a, mod, 1, "Executable app = {\n\t.deps = { &lib },\n};\n");

	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, mod);
	ASSERT_NOT_NULL(d);
	EXPECT_EQ(d->arr.len, 0);
	EXPECT_EQ(publish_count(&p, mod), 1);
}

TEST(LspDiagnostics, closing_a_document_clears_its_diagnostics)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(&s, &a, uri, 1, "Executable app = {\n\t.srcs = { \"m.c\" },\n};\n" APP_PROJECT);
	Published p = idle(&s, &a);
	ASSERT_EQ(diagnostics_for(&p, uri)->arr.len, 1);

	const char *close = rnstr_sprintf(
		&a,
		"{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didClose\","
		"\"params\":{\"textDocument\":{\"uri\":\"%s\"}}}",
		uri
	);
	LspReplies r = lsp_handle(&s, &a, sv_fromc(close));
	ASSERT_EQ(r.len, 1);
	const JsonValue *msg = json_parse(&a, sv_fromc(r.items[0])).value;
	ASSERT_STR_EQ(json_path_str(msg, "method"), "textDocument/publishDiagnostics");
	ASSERT_STR_EQ(json_path_str(msg, "params.uri"), uri);
	ASSERT_EQ(json_path(msg, "params.diagnostics")->arr.len, 0);
	EXPECT_EQ(s.n_published, 0);
}

TEST(LspDiagnostics, fixing_the_text_publishes_an_empty_list)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(&s, &a, uri, 1, "Executable app = {\n\t.srcs = { \"m.c\" },\n};\n" APP_PROJECT);
	Published p = idle(&s, &a);
	ASSERT_EQ(diagnostics_for(&p, uri)->arr.len, 1);

	change_doc(&s, &a, uri, 2, "Executable app = {\n\t.sources = { \"m.c\" },\n};\n" APP_PROJECT);
	p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, uri);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 0);
}

TEST(LspDiagnostics, include_removed_clears_the_file_it_reported_on)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	write_test_file(td.path, "mod.nour", "Executable app = {\n\t.srcs = { \"m.c\" },\n};\n");
	const char *root = file_uri(&a, td.path, "project.nour");
	const char *mod = file_uri(&a, td.path, "mod.nour");
	open_doc(&s, &a, root, 1, "#include \"mod.nour\"\n" APP_PROJECT);
	Published p = idle(&s, &a);
	ASSERT_EQ(diagnostics_for(&p, mod)->arr.len, 1);

	change_doc(&s, &a, root, 2, "Executable app = {};\n" APP_PROJECT);
	p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, mod);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 0);
}

TEST(LspDiagnostics, a_burst_of_changes_is_checked_once_at_its_latest_version)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(&s, &a, uri, 1, "Executable app = {\n\t.srcs = { \"m.c\" },\n};\n" APP_PROJECT);
	change_doc(&s, &a, uri, 2, "Executable app = {\n\t.srcz = { \"m.c\" },\n};\n" APP_PROJECT);
	change_doc(&s, &a, uri, 3, "Executable app = {\n\t.sources = { \"m.c\" },\n};\n" APP_PROJECT);

	Published p = idle(&s, &a);
	ASSERT_EQ(p.len, 1);
	ASSERT_EQ(json_path(p.items[0], "version")->num, 3);
	ASSERT_EQ(diagnostics_for(&p, uri)->arr.len, 0);

	// Nothing changed since, so nothing more is checked.
	p = idle(&s, &a);
	ASSERT_EQ(p.len, 0);
}

TEST(LspDiagnostics, missing_include_is_an_error_on_the_include_line)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(&s, &a, uri, 1, "// top\n#include \"gone/mod.nour\"\nProject P = {};\n");
	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, uri);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 1);
	ASSERT_EQ(diag_num(d, 0, "range.start.line"), 1);
	ASSERT_STR_CONTAINS(json_path_str(d->arr.items[0], "message"), "gone/mod.nour");
}

/* `mod` is included by the project; the preprocessor rejects it at `line`,
 * which the error published for mod.nour must point at. */
static void expect_preprocessor_error(const char *mod, i32 line, const char *says)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	write_test_file(td.path, "lib/mod.nour", mod);
	const char *root = file_uri(&a, td.path, "project.nour");
	const char *mod_uri = file_uri(&a, td.path, "lib/mod.nour");
	open_doc(&s, &a, root, 1, "// top\n#include \"lib/mod.nour\"\nProject P = {};\n");
	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, mod_uri);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 1);
	EXPECT_EQ(diag_num(d, 0, "range.start.line"), line);
	EXPECT_STR_CONTAINS(json_path_str(d->arr.items[0], "message"), says);
	const JsonValue *rd = diagnostics_for(&p, root);
	EXPECT_TRUE(!rd || rd->arr.len == 0);
}

TEST(LspDiagnostics, an_invalid_name_is_an_error_at_its_file_and_line)
{
	expect_preprocessor_error("// lib\nModule 9lives = {\n};\n", 1, "invalid declaration name");
}

TEST(LspDiagnostics, an_unclosed_array_is_an_error_where_it_opens)
{
	expect_preprocessor_error(
		"// lib\nModule m = {\n\t.sources = { \"a.c\",\n", 2, "Unclosed array"
	);
}

TEST(LspDiagnostics, an_include_cycle_is_an_error_at_the_include)
{
	expect_preprocessor_error("// lib\n#include \"mod.nour\"\n", 1, "Include depth limit");
}

TEST(LspDiagnostics, warning_stays_a_warning)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(&s, &a, uri, 1, "#warning \"careful\"\nProject P = {};\n");
	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, uri);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 1);
	ASSERT_EQ(diag_num(d, 0, "severity"), 2);
	ASSERT_EQ(diag_num(d, 0, "range.start.line"), 0);
}

TEST(LspDiagnostics, lone_module_outside_a_project_is_checked_on_its_own)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = file_uri(&a, td.path, "mod.nour");
	open_doc(&s, &a, uri, 1, "Module util = {\n\t.sources = { \"*.c\" },\n};\n");
	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, uri);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 0);

	change_doc(&s, &a, uri, 2, "Module util = {\n\t.srcs = { \"*.c\" },\n};\n");
	p = idle(&s, &a);
	d = diagnostics_for(&p, uri);
	ASSERT_EQ(d->arr.len, 1);
	ASSERT_EQ(diag_num(d, 0, "range.start.line"), 1);
}

TEST(LspDiagnostics, checking_writes_nothing_under_the_project)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	{
		LspSession s __attribute__((cleanup(lsp_session_free)));
		lsp_session_init(&s);
		session_up(&s, &a);

		write_test_file(td.path, "project.nour", "Executable app = {};\n" APP_PROJECT);
		const char *uri = file_uri(&a, td.path, "project.nour");
		open_doc(&s, &a, uri, 1, "Executable app = {};\n" APP_PROJECT);
		ASSERT_EQ(idle(&s, &a).len, 1);
	}
	const char **names = NULL;
	usize n = 0;
	ASSERT_RESULT_OK(fs_list_dir(&a, td.path, &names, &n));
	ASSERT_EQ(n, 1);
	ASSERT_STR_EQ(names[0], "project.nour");
	ASSERT_FALSE(fs_dir_exists(rnstr_path(&a, td.path, ".nour", NULL)));
}

/* ─── Completion and hover ─── */

// Opens `text` at `uri`. A `|` in `text` marks the cursor and is removed; its
// line and column go to `line` and `col`.
static void
open_at_cursor(LspSession *s, Arena *a, const char *uri, const char *text, i32 *line, i32 *col)
{
	char *clean = arena_alloc(a, strlen(text) + 1);
	usize n = 0;
	i32 l = 0, c = 0;
	*line = 0;
	*col  = 0;
	for (const char *p = text; *p; p++) {
		if (*p == '|') {
			*line = l;
			*col  = c;
			continue;
		}
		clean[n++] = *p;
		if (*p == '\n') {
			l++;
			c = 0;
		} else {
			c++;
		}
	}
	clean[n] = '\0';

	JsonWriter w = json_writer_open(a);
	json_obj_begin(&w);
	json_key(&w, "jsonrpc");
	json_str(&w, "2.0");
	json_key(&w, "method");
	json_str(&w, "textDocument/didOpen");
	json_key(&w, "params");
	json_obj_begin(&w);
	json_key(&w, "textDocument");
	json_obj_begin(&w);
	json_key(&w, "uri");
	json_str(&w, uri);
	json_key(&w, "version");
	json_num(&w, 1);
	json_key(&w, "text");
	json_str(&w, clean);
	json_obj_end(&w);
	json_obj_end(&w);
	json_obj_end(&w);
	send(s, a, json_writer_finish(&w));
}

/* Sends `method` at a position of `uri`, with `extra` (`,"key":value…` or "")
 * added to its params, and returns the response. */
static const JsonValue *request_at(
	LspSession *s, Arena *a, const char *method, const char *uri, i32 line, i32 col,
	const char *extra
) {
	const char *msg = rnstr_sprintf(
		a,
		"{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"%s\",\"params\":{\"textDocument\":"
		"{\"uri\":\"%s\"},\"position\":{\"line\":%d,\"character\":%d}%s}}",
		method, uri, line, col, extra
	);
	return send(s, a, msg);
}

// Sends `method` at a position of `uri` and returns the response's result.
static const JsonValue *
at_position(LspSession *s, Arena *a, const char *method, const char *uri, i32 line, i32 col)
{
	return json_get(request_at(s, a, method, uri, line, col, ""), "result");
}

// Completion at the `|` of `text`, opened as `uri`.
static const JsonValue *complete(LspSession *s, Arena *a, const char *uri, const char *text)
{
	i32 line, col;
	open_at_cursor(s, a, uri, text, &line, &col);
	return at_position(s, a, "textDocument/completion", uri, line, col);
}

// Hover at the `|` of `text`, opened as `uri`.
static const JsonValue *hover(LspSession *s, Arena *a, const char *uri, const char *text)
{
	i32 line, col;
	open_at_cursor(s, a, uri, text, &line, &col);
	return at_position(s, a, "textDocument/hover", uri, line, col);
}

static const JsonValue *completion_items(const JsonValue *result)
{
	const JsonValue *items = json_is(result, JSON_OBJECT) ? json_get(result, "items") : result;
	return json_is(items, JSON_ARRAY) ? items : NULL;
}

// The completion item labelled `label`, or NULL.
static const JsonValue *item(const JsonValue *result, const char *label)
{
	const JsonValue *items = completion_items(result);
	for (usize i = 0; items && i < items->arr.len; i++) {
		const char *l = json_path_str(items->arr.items[i], "label");
		if (l && strcmp(l, label) == 0)
			return items->arr.items[i];
	}
	return NULL;
}

static usize item_count(const JsonValue *result)
{
	const JsonValue *items = completion_items(result);
	return items ? items->arr.len : 0;
}

TEST(Lsp, initialize_advertises_completion_and_hover)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);

	const JsonValue *r = send(&s, &a, INITIALIZE);
	ASSERT_NOT_NULL(json_path(r, "result.capabilities.completionProvider"));
	ASSERT_TRUE(json_path(r, "result.capabilities.hoverProvider")->b);
	ASSERT_TRUE(json_path(r, "result.capabilities.definitionProvider")->b);
	ASSERT_TRUE(json_path(r, "result.capabilities.documentSymbolProvider")->b);
	ASSERT_TRUE(json_path(r, "result.capabilities.referencesProvider")->b);
	ASSERT_TRUE(json_path(r, "result.capabilities.renameProvider.prepareProvider")->b);
}

TEST(Lsp, completes_kinds_at_the_top_level)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const JsonValue *r = complete(&s, &a, "file:///p/project.nour", "Module core = {\n};\n\nExe|");
	ASSERT_EQ(item_count(r), 9);
	ASSERT_NOT_NULL(item(r, "Executable"));
	ASSERT_NOT_NULL(item(r, "Library"));
	ASSERT_NOT_NULL(item(r, "Module"));
	ASSERT_NOT_NULL(item(r, "Test"));
	ASSERT_NOT_NULL(item(r, "Profile"));
	ASSERT_NOT_NULL(item(r, "Project"));
	ASSERT_NOT_NULL(item(r, "Git"));
	ASSERT_NOT_NULL(item(r, "Toolchain"));
}

TEST(Lsp, completes_only_the_fields_of_the_enclosing_kind)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = "file:///p/project.nour";
	const JsonValue *r = complete(
		  &s, &a, uri,
		  "Test t = {\n\t.data = \"x\",\n};\n\nExecutable x = {\n\t.sources = { \"a.c\" },\n\t.|\n};\n"
	  );
	ASSERT_NOT_NULL(item(r, "root"));
	ASSERT_NOT_NULL(item(r, "sources"));
	ASSERT_NOT_NULL(item(r, "deps"));
	ASSERT_NULL(item(r, "data"));
	ASSERT_NULL(item(r, "public_includes"));
	ASSERT_NULL(item(r, "kind"));
	ASSERT_NULL(item(r, "name"));
	ASSERT_STR_EQ(json_path_str(item(r, "sources"), "detail"), "string list");
	ASSERT_STR_CONTAINS(json_path_str(item(r, "sources"), "documentation"), "Source files");

	r = complete(&s, &a, uri, "Executable x = {\n\t.root = \"m.c\",\n};\n\nTest t = {\n\t.so|\n");
	ASSERT_NOT_NULL(item(r, "data"));
	ASSERT_NOT_NULL(item(r, "sources"));
	ASSERT_NULL(item(r, "root"));
}

TEST(Lsp, offers_nothing_inside_strings_lists_and_comments)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = "file:///p/project.nour";
	ASSERT_EQ(
		item_count(complete(&s, &a, uri, "Module m = {\n\t.sources = { \"src/.|\" },\n};\n")), 0
	);
	ASSERT_EQ(item_count(complete(&s, &a, uri, "Module m = {\n\t.sources = { .| },\n};\n")), 0);
	ASSERT_EQ(item_count(complete(&s, &a, uri, "// see Module m.|\n")), 0);
}

TEST(Lsp, completes_nour_files_inside_an_include)
{
	arena_scratch(a);
	TMPDIR_AUTO(td);
	write_test_file(td.path, "project.nour", "");
	write_test_file(td.path, "extra.nour", "");
	write_test_file(td.path, "main.c", "");
	write_test_file(td.path, "core/mod.nour", "");
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = rnstr_sprintf(&a, "file://%s/project.nour", td.path);
	const JsonValue *r = complete(&s, &a, uri, "#include \"|\n");
	ASSERT_NOT_NULL(item(r, "extra.nour"));
	ASSERT_NOT_NULL(item(r, "core/"));
	ASSERT_NULL(item(r, "main.c"));
	ASSERT_NULL(item(r, "project.nour"));

	r = complete(&s, &a, uri, "#include \"core/|\n");
	ASSERT_EQ(item_count(r), 1);
	ASSERT_NOT_NULL(item(r, "mod.nour"));
}

TEST(Lsp, hover_describes_a_field_and_a_kind)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = "file:///p/project.nour";
	const JsonValue *r = hover(&s, &a, uri, "Module core = {\n\t.sou|rces = { \"*.c\" },\n};\n");
	const char *text = json_path_str(r, "contents.value");
	ASSERT_NOT_NULL(text);
	ASSERT_STR_CONTAINS(text, "string list");
	ASSERT_STR_CONTAINS(text, "Source files");
	ASSERT_EQ(json_path(r, "range.start.line")->num, 1);
	ASSERT_EQ(json_path(r, "range.start.character")->num, 2);
	ASSERT_EQ(json_path(r, "range.end.character")->num, 9);

	r = hover(&s, &a, uri, "Mod|ule core = {\n};\n");
	ASSERT_STR_CONTAINS(json_path_str(r, "contents.value"), "sources and include directories");

	r = hover(&s, &a, uri, "Module core = {\n\t.da|ta = \"x\",\n};\n");
	ASSERT_TRUE(json_is(r, JSON_NULL));
}

/* ─── Schema table ─── */

/* The fields a manifest writes, per struct of include/nour.h. `kind` and `name`
 * are left out: the preprocessor generates them, and Nour sets
 * `Project.profiles`. A field added to a struct belongs here and in the table. */
typedef struct {
	const char *name;
	usize		offset;
} PublicField;

#define PF(Kind, field) {#field, offsetof(Kind, field)}

static const PublicField executable_public[] = {
	PF(Executable, root),	 PF(Executable, sources),  PF(Executable, includes),
	PF(Executable, defines), PF(Executable, mods),	   PF(Executable, cflags),
	PF(Executable, std),	 PF(Executable, warnings), PF(Executable, ldflags),
	PF(Executable, system),	 PF(Executable, deps),	   PF(Executable, before),
	PF(Executable, after),
};
static const PublicField library_public[] = {
	PF(Library, from),	  PF(Library, import),
	PF(Library, type),	  PF(Library, path),
	PF(Library, sources), PF(Library, includes),
	PF(Library, mods),	  PF(Library, public_includes),
	PF(Library, defines), PF(Library, public_defines),
	PF(Library, std),	  PF(Library, warnings),
	PF(Library, cflags),  PF(Library, ldflags),
	PF(Library, system),  PF(Library, deps),
	PF(Library, before),  PF(Library, after),
};
static const PublicField module_public[] = {
	PF(Module, sources),
	PF(Module, includes),
	PF(Module, mods),
};
static const PublicField test_public[] = {
	PF(Test, sources), PF(Test, includes), PF(Test, defines), PF(Test, mods),
	PF(Test, std),	   PF(Test, warnings), PF(Test, cflags),  PF(Test, ldflags),
	PF(Test, system),  PF(Test, deps),	   PF(Test, data),
};
static const PublicField profile_public[] = {
	PF(Profile, cflags),
	PF(Profile, ldflags),
	PF(Profile, defines),
};
static const PublicField git_public[] = {
	PF(Git, url),
	PF(Git, rev),
};
static const PublicField toolchain_public[] = {
	PF(Toolchain, cc),		PF(Toolchain, ar),	   PF(Toolchain, target),
	PF(Toolchain, sysroot), PF(Toolchain, cflags), PF(Toolchain, ldflags),
};
static const PublicField project_public[] = {
	PF(Project, version), PF(Project, cc),	PF(Project, build_dir), PF(Project, targets),
	PF(Project, tests),	  PF(Project, std), PF(Project, warnings),	PF(Project, exports),
};

typedef struct {
	const char		  *kind;
	const PublicField *fields;
	usize			   n;
} PublicKind;

#define PK(Kind, arr) {#Kind, arr, sizeof(arr) / sizeof(arr[0])}

static const PublicKind public_kinds[] = {
	PK(Executable, executable_public),
	PK(Library, library_public),
	PK(Module, module_public),
	PK(Test, test_public),
	PK(Profile, profile_public),
	PK(Project, project_public),
	PK(Git, git_public),
	PK(Toolchain, toolchain_public),
	{"Action", NULL, 0}, // written as script(), not as fields
};

TEST(Lsp, schema_table_matches_include_nour_h)
{
	usize n_kinds;
	schema_kinds(&n_kinds);
	ASSERT_EQ(n_kinds, sizeof(public_kinds) / sizeof(public_kinds[0]));

	for (usize k = 0; k < n_kinds; k++) {
		const PublicKind *pk = &public_kinds[k];
		const SchemaKind *sk = schema_kind(sv_fromc(pk->kind));
		ASSERT_NOT_NULL(sk);
		EXPECT_EQ(sk->n_fields, pk->n);

		// Every table entry names a real field of its struct...
		for (usize i = 0; i < sk->n_fields; i++) {
			const PublicField *match = NULL;
			for (usize j = 0; j < pk->n; j++) {
				if (strcmp(pk->fields[j].name, sk->fields[i].name) == 0)
					match = &pk->fields[j];
			}
			ASSERT_NOT_NULL(match);
			EXPECT_EQ(sk->fields[i].offset, match->offset);
			ASSERT_NOT_NULL(sk->fields[i].type);
			ASSERT_NOT_NULL(sk->fields[i].doc);
		}
		// ...and every public field has an entry.
		for (usize j = 0; j < pk->n; j++)
			ASSERT_NOT_NULL(schema_field(sk, sv_fromc(pk->fields[j].name)));
	}
}

/* ─── Symbols and navigation ─── */

// Sends `method` at the `|` of `text`, opened as `uri`.
static const JsonValue *
at_cursor(LspSession *s, Arena *a, const char *method, const char *uri, const char *text)
{
	i32 line, col;
	open_at_cursor(s, a, uri, text, &line, &col);
	return at_position(s, a, method, uri, line, col);
}

static void
expect_location(const JsonValue *loc, const char *uri, i32 line, i32 start_col, i32 end_col)
{
	ASSERT_NOT_NULL(loc);
	ASSERT_STR_EQ(json_path_str(loc, "uri"), uri);
	EXPECT_EQ(json_path(loc, "range.start.line")->num, line);
	EXPECT_EQ(json_path(loc, "range.start.character")->num, start_col);
	EXPECT_EQ(json_path(loc, "range.end.line")->num, line);
	EXPECT_EQ(json_path(loc, "range.end.character")->num, end_col);
}

TEST(Lsp, definition_jumps_from_a_reference_to_its_declaration_in_an_included_file)
{
	arena_scratch(a);
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "core/mod.nour", "// core\nModule core = {\n\t.sources = { \"*.c\" },\n};\n"
	);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = rnstr_sprintf(&a, "file://%s/project.nour", td.path);
	const JsonValue *r = at_cursor(
		  &s, &a, "textDocument/definition", uri,
		  "#include \"core/mod.nour\"\n\nExecutable app = {\n\t.mods = { &co|re },\n};\n"
	  );
	expect_location(r, rnstr_sprintf(&a, "file://%s/core/mod.nour", td.path), 1, 7, 11);
}

TEST(Lsp, definition_on_an_include_path_opens_that_file)
{
	arena_scratch(a);
	TMPDIR_AUTO(td);
	write_test_file(td.path, "core/mod.nour", "Module core = {\n};\n");
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = rnstr_sprintf(&a, "file://%s/project.nour", td.path);
	const JsonValue *r =
		at_cursor(&s, &a, "textDocument/definition", uri, "#include \"./core/m|od.nour\"\n");
	expect_location(r, rnstr_sprintf(&a, "file://%s/core/mod.nour", td.path), 0, 0, 0);

	r = at_cursor(&s, &a, "textDocument/definition", uri, "#include \"core/no|ne.nour\"\n");
	ASSERT_TRUE(json_is(r, JSON_NULL));
}

TEST(Lsp, completes_names_declared_in_included_files_after_an_ampersand)
{
	arena_scratch(a);
	TMPDIR_AUTO(td);
	write_test_file(
		td.path, "core/mod.nour", "#include \"../util/mod.nour\"\nModule core = {\n};\n"
	);
	write_test_file(td.path, "util/mod.nour", "Module util = {\n};\n");
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = rnstr_sprintf(&a, "file://%s/project.nour", td.path);
	const JsonValue *r = complete(
		  &s, &a, uri,
		  "#include \"core/mod.nour\"\n\nModule local = {\n};\n\nExecutable app = {\n"
		  "\t.mods = { &local, &| },\n};\n"
	  );
	ASSERT_EQ(item_count(r), 3);
	ASSERT_NOT_NULL(item(r, "core"));
	ASSERT_NOT_NULL(item(r, "util"));
	ASSERT_NOT_NULL(item(r, "local"));
	ASSERT_NULL(item(r, "app")); // .mods takes only modules
	ASSERT_STR_EQ(json_path_str(item(r, "util"), "detail"), "Module");
}

TEST(Lsp, hover_on_a_reference_shows_its_kind_and_declaring_file)
{
	arena_scratch(a);
	TMPDIR_AUTO(td);
	write_test_file(td.path, "core/mod.nour", "Module core = {\n};\n");
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = rnstr_sprintf(&a, "file://%s/project.nour", td.path);
	const JsonValue *r = hover(
		  &s, &a, uri,
		  "#include \"core/mod.nour\"\nExecutable app = {\n\t.mods = { &co|re, &gone },\n};\n"
	  );
	const char *text = json_path_str(r, "contents.value");
	ASSERT_NOT_NULL(text);
	ASSERT_STR_CONTAINS(text, "Module");
	ASSERT_STR_CONTAINS(text, "core/mod.nour");
	ASSERT_EQ(json_path(r, "range.start.character")->num, 12);
	ASSERT_EQ(json_path(r, "range.end.character")->num, 16);

	r = hover(
		&s, &a, uri,
		"#include \"core/mod.nour\"\nExecutable app = {\n\t.mods = { &core, &go|ne },\n};\n"
	);
	ASSERT_TRUE(json_is(r, JSON_NULL));
}

TEST(Lsp, outline_lists_every_declaration_with_its_kind)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = "file:///p/project.nour";
	const JsonValue *r = at_cursor(
		  &s, &a, "textDocument/documentSymbol", uri,
		  "Module core = {\n\t.sources = { \"*.c\" },\n};\n"
		  "// Library old = {\n"
		  "Library util = { .type = STATIC };\n"
		  "Executable app = {\n\t.mods = { &core },\n};\n"
		  "Project P = {\n\t.targets = { &app },\n};\n|"
	  );
	ASSERT_TRUE(json_is(r, JSON_ARRAY));
	ASSERT_EQ(r->arr.len, 4);

	static const char *const names[] = {"core", "util", "app", "P"};
	static const char *const kinds[] = {"Module", "Library", "Executable", "Project"};
	static const i32 lines[] = {0, 4, 5, 8};
	for (usize i = 0; i < 4; i++) {
		const JsonValue *sym = r->arr.items[i];
		EXPECT_STR_EQ(json_path_str(sym, "name"), names[i]);
		EXPECT_STR_EQ(json_path_str(sym, "detail"), kinds[i]);
		EXPECT_NOT_NULL(json_path(sym, "kind"));
		EXPECT_EQ(json_path(sym, "selectionRange.start.line")->num, lines[i]);
		EXPECT_EQ(json_path(sym, "range.start.line")->num, lines[i]);
		EXPECT_EQ(json_path(sym, "range.start.character")->num, 0);
	}
	EXPECT_EQ(json_path(r->arr.items[0], "range.end.line")->num, 2);
	EXPECT_EQ(json_path(r->arr.items[0], "range.end.character")->num, 1);
	EXPECT_EQ(json_path(r->arr.items[0], "selectionRange.start.character")->num, 7);
	EXPECT_EQ(json_path(r->arr.items[0], "selectionRange.end.character")->num, 11);
}

TEST(Lsp, an_unterminated_block_does_not_stop_navigation_below_it)
{
	arena_scratch(a);
	TMPDIR_AUTO(td);
	write_test_file(td.path, "core/mod.nour", "Module core = {\n};\n");
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = rnstr_sprintf(&a, "file://%s/project.nour", td.path);
	const char *broken =
		"#include \"core/mod.nour\"\n"
		"Module half = {\n"
		"\t.sources = { \"a.c\",\n"
		"\t.includes = { \"oops },\n";
	const JsonValue *r = at_cursor(
		&s, &a, "textDocument/definition", uri,
		rnstr_sprintf(&a, "%sExecutable app = {\n\t.mods = { &c|ore },\n};\n", broken)
	);
	expect_location(r, rnstr_sprintf(&a, "file://%s/core/mod.nour", td.path), 0, 7, 11);

	r = complete(
		&s, &a, uri, rnstr_sprintf(&a, "%sExecutable app = {\n\t.mods = { &| },\n};\n", broken)
	);
	ASSERT_NOT_NULL(item(r, "core"));
	ASSERT_NOT_NULL(item(r, "half"));
}

/* ─── References and rename ─── */

// `core` is declared in core/mod.nour and used in both files.
static const char *const CORE_MOD =
	"Module core = {\n};\nExecutable tool = {\n\t.mods = { &core },\n};\n";
static const char *const USES_CORE =
	"#include \"core/mod.nour\"\nExecutable app = {\n\t.mods = { &co|re },\n};\n";

// References at the `|` of `text`, opened as `uri`.
static const JsonValue *
references(LspSession *s, Arena *a, const char *uri, const char *text, bool with_declaration)
{
	i32 line, col;
	open_at_cursor(s, a, uri, text, &line, &col);
	const char *extra = rnstr_sprintf(
		a, ",\"context\":{\"includeDeclaration\":%s}", with_declaration ? "true" : "false"
	);
	return json_get(request_at(s, a, "textDocument/references", uri, line, col, extra), "result");
}

TEST(Lsp, references_list_each_use_of_a_name_across_files)
{
	arena_scratch(a);
	TMPDIR_AUTO(td);
	write_test_file(td.path, "core/mod.nour", CORE_MOD);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = rnstr_sprintf(&a, "file://%s/project.nour", td.path);
	const char *mod = rnstr_sprintf(&a, "file://%s/core/mod.nour", td.path);
	const JsonValue *r = references(&s, &a, uri, USES_CORE, false);
	ASSERT_TRUE(json_is(r, JSON_ARRAY));
	ASSERT_EQ(r->arr.len, 2);
	expect_location(r->arr.items[0], uri, 2, 12, 16);
	expect_location(r->arr.items[1], mod, 3, 12, 16);

	r = references(&s, &a, uri, USES_CORE, true);
	ASSERT_EQ(r->arr.len, 3);
	expect_location(r->arr.items[1], mod, 0, 7, 11);
}

// Rename at the `|` of `text`, opened as `uri`; returns the whole response.
static const JsonValue *
rename_to(LspSession *s, Arena *a, const char *uri, const char *text, const char *new_name)
{
	i32 line, col;
	open_at_cursor(s, a, uri, text, &line, &col);
	const char *extra = rnstr_sprintf(a, ",\"newName\":\"%s\"", new_name);
	return request_at(s, a, "textDocument/rename", uri, line, col, extra);
}

// The edits of a WorkspaceEdit for `uri`, or NULL.
static const JsonValue *edits_for(const JsonValue *edit, const char *uri)
{
	const JsonValue *changes = json_get(edit, "changes");
	if (!json_is(changes, JSON_OBJECT))
		return NULL;
	for (usize i = 0; i < changes->obj.len; i++) {
		if (sv_eq_cstr(changes->obj.members[i].key, uri))
			return changes->obj.members[i].value;
	}
	return NULL;
}

static void expect_edit(const JsonValue *edit, i32 line, i32 start_col, i32 end_col)
{
	ASSERT_NOT_NULL(edit);
	EXPECT_STR_EQ(json_path_str(edit, "newText"), "base");
	EXPECT_EQ(json_path(edit, "range.start.line")->num, line);
	EXPECT_EQ(json_path(edit, "range.start.character")->num, start_col);
	EXPECT_EQ(json_path(edit, "range.end.character")->num, end_col);
}

TEST(Lsp, rename_edits_the_declaration_and_every_reference)
{
	arena_scratch(a);
	TMPDIR_AUTO(td);
	write_test_file(td.path, "core/mod.nour", CORE_MOD);
	write_test_file(td.path, "util/mod.nour", "Library util = {\n\t.type = STATIC,\n};\n");
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = rnstr_sprintf(&a, "file://%s/project.nour", td.path);
	const char *mod = rnstr_sprintf(&a, "file://%s/core/mod.nour", td.path);
	const JsonValue *r = json_get(
		  rename_to(
			  &s, &a, uri,
			  "#include \"core/mod.nour\"\n#include \"util/mod.nour\"\n"
			  "Executable app = {\n\t.mods = { &co|re },\n\t// &core\n};\n",
			  "base"
		  ),
		  "result"
	  );
	const JsonValue *changes = json_get(r, "changes");
	ASSERT_TRUE(json_is(changes, JSON_OBJECT));
	ASSERT_EQ(changes->obj.len, 2);

	const JsonValue *here = edits_for(r, uri);
	ASSERT_TRUE(json_is(here, JSON_ARRAY));
	ASSERT_EQ(here->arr.len, 1);
	expect_edit(here->arr.items[0], 3, 12, 16);

	const JsonValue *there = edits_for(r, mod);
	ASSERT_TRUE(json_is(there, JSON_ARRAY));
	ASSERT_EQ(there->arr.len, 2);
	expect_edit(there->arr.items[0], 0, 7, 11);
	expect_edit(there->arr.items[1], 3, 12, 16);
}

TEST(Lsp, rename_refuses_an_invalid_or_taken_name_with_a_message)
{
	arena_scratch(a);
	TMPDIR_AUTO(td);
	write_test_file(td.path, "core/mod.nour", CORE_MOD);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = rnstr_sprintf(&a, "file://%s/project.nour", td.path);
	static const char *const bad[] = {"9x", "a-b", "", "int", "tool", "app"};
	static const char *const says[] = {
		"not a valid C identifier", "not a valid C identifier", "not a valid C identifier",
		"not a valid C identifier", "already declared",			"already declared",
	};
	for (usize i = 0; i < 6; i++) {
		const JsonValue *r = rename_to(&s, &a, uri, USES_CORE, bad[i]);
		EXPECT_NULL(json_get(r, "result"));
		const char *msg = json_path_str(r, "error.message");
		ASSERT_NOT_NULL(msg);
		EXPECT_STR_CONTAINS(msg, says[i]);
	}
}

TEST(Lsp, rename_refuses_c23_keywords_and_names_nour_h_declares)
{
	arena_scratch(a);
	TMPDIR_AUTO(td);
	write_test_file(td.path, "core/mod.nour", CORE_MOD);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = rnstr_sprintf(&a, "file://%s/project.nour", td.path);
	static const char *const keywords[] = {"bool", "true", "false", "nullptr", "typeof"};
	for (usize i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++) {
		const JsonValue *r = rename_to(&s, &a, uri, USES_CORE, keywords[i]);
		EXPECT_NULL(json_get(r, "result"));
		EXPECT_STR_CONTAINS(json_path_str(r, "error.message"), "not a valid C identifier");
	}
	static const char *const declared[] = {
		"Executable",  "Target", "STATIC", "T_TEST",
		"LibraryType", "NULL",	 "size_t", "nour_get_project",
	};
	for (usize i = 0; i < sizeof(declared) / sizeof(declared[0]); i++) {
		const JsonValue *r = rename_to(&s, &a, uri, USES_CORE, declared[i]);
		EXPECT_NULL(json_get(r, "result"));
		EXPECT_STR_CONTAINS(json_path_str(r, "error.message"), "reserved");
	}
	// A field name is no C name of its own: a target may take it.
	const JsonValue *r = rename_to(&s, &a, uri, USES_CORE, "sources");
	EXPECT_NOT_NULL(json_get(r, "result"));
}

TEST(Lsp, prepare_rename_allows_names_and_refuses_kinds_fields_strings_and_comments)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = "file:///p/project.nour";
	static const char *const allowed[] = {
		"Module co|re = {\n};\n",
		"Module core = {\n};\nExecutable app = {\n\t.mods = { &co|re },\n};\n",
	};
	for (usize i = 0; i < 2; i++) {
		const JsonValue *r = at_cursor(&s, &a, "textDocument/prepareRename", uri, allowed[i]);
		ASSERT_STR_EQ(json_path_str(r, "placeholder"), "core");
	}
	static const char *const refused[] = {
		"Execu|table app = {\n};\n",
		"Executable app = {\n\t.sou|rces = { \"*.c\" },\n};\n",
		"Executable app = {\n\t.sources = { \"co|re.c\" },\n};\n",
		"Executable app = {\n\t// uses &co|re\n};\n",
	};
	for (usize i = 0; i < 4; i++) {
		const JsonValue *r = at_cursor(&s, &a, "textDocument/prepareRename", uri, refused[i]);
		EXPECT_TRUE(json_is(r, JSON_NULL));
	}
}

TEST(Lsp, a_file_included_by_two_spellings_is_counted_once)
{
	arena_scratch(a);
	TMPDIR_AUTO(td);
	write_test_file(td.path, "core/mod.nour", CORE_MOD);
	write_test_file(td.path, "util/mod.nour", "#include \"./../core/mod.nour\"\n");
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = rnstr_sprintf(&a, "file://%s/project.nour", td.path);
	const char *text =
		"#include \"util/mod.nour\"\n#include \"core/mod.nour\"\n"
		"Executable app = {\n\t.mods = { &co|re },\n};\n";
	const JsonValue *r = references(&s, &a, uri, text, true);
	ASSERT_TRUE(json_is(r, JSON_ARRAY));
	EXPECT_EQ(r->arr.len, 3);
	for (usize i = 0; i < r->arr.len; i++)
		EXPECT_NULL(strstr(json_path_str(r->arr.items[i], "uri"), ".."));

	const JsonValue *edit = json_get(rename_to(&s, &a, uri, text, "base"), "result");
	const JsonValue *changes = json_get(edit, "changes");
	ASSERT_TRUE(json_is(changes, JSON_OBJECT));
	EXPECT_EQ(changes->obj.len, 2);
	const JsonValue *there = edits_for(edit, rnstr_sprintf(&a, "file://%s/core/mod.nour", td.path));
	ASSERT_TRUE(json_is(there, JSON_ARRAY));
	EXPECT_EQ(there->arr.len, 2);
}

/* ─── Actions ─── */

#define SCRIPTS                             \
	"Action fetch = script {\n"             \
	"\ttrue && echo \"{\" &bg\n"            \
	"};\n"                                  \
	"Action gen = script(after: fetch) {\n" \
	"\tcp {exe:app} out/\n"                 \
	"};\n"                                  \
	"Executable app = {\n"                  \
	"\t.before = { &fetch },\n"             \
	"\t.after = { script { strip x } },\n"  \
	"};\n"

// Shell text is not manifest text: only `after:` and `{exe:}` in it name anything.
TEST(Lsp, script_blocks_are_indexed_for_their_names_only)
{
	arena_scratch(a);
	IndexFile f = index_scan(&a, sv_fromc(SCRIPTS "Project P = { .targets = { &app } };\n"));

	StrView got = sv_fromc("");
	strbuf_open(&a);
	for (usize i = 0; i < f.n_syms; i++) {
		strbuf_printf(
			&a, "%c%.*s ", f.syms[i].role == SYM_DECLARATION ? '+' : '&', (int)f.syms[i].name.len,
			f.syms[i].name.data
		);
	}
	got = sv_fromc(strbuf_finish(&a));
	ASSERT_STR_EQ(got.data, "+fetch +gen &fetch &app +app &fetch +P &app ");
}

TEST(LspDiagnostics, an_error_after_a_script_block_is_on_its_own_line)
{
	TMPDIR_AUTO(td);
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);
	const char *uri = file_uri(&a, td.path, "project.nour");
	open_doc(
		&s, &a, uri, 1,
		"Action gen = script {\n\techo one\n\techo two\n};\n"
		"Executable app = {\n\t.srcs = { \"m.c\" },\n\t.after = {\n\t\tscript {\n\t\t\techo\n"
		"\t\t},\n\t},\n\t.bogus = 1,\n};\n" APP_PROJECT
	);

	Published p = idle(&s, &a);
	const JsonValue *d = diagnostics_for(&p, uri);
	ASSERT_NOT_NULL(d);
	ASSERT_EQ(d->arr.len, 2);
	ASSERT_EQ(diag_num(d, 0, "range.start.line"), 5);
	ASSERT_EQ(diag_num(d, 1, "range.start.line"), 11);
}

TEST(LspDiagnostics, a_script_mistake_is_reported_on_its_line_alone)
{
	expect_preprocessor_error(
		"Executable app = {\n};\nAction a = script(bad: x) {\n\techo\n};\n", 2, "unknown option"
	);
	expect_preprocessor_error(
		"Executable app = {\n};\nAction a = script(after: nope) {\n\techo\n};\n", 2, "nope"
	);
}

#define INITIALIZE_SNIPPETS                                                   \
	"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{"    \
	"\"capabilities\":{\"textDocument\":{\"completion\":{\"completionItem\":" \
	"{\"snippetSupport\":true}}}}}}"

static void snippet_session_up(LspSession *s, Arena *a)
{
	send(s, a, INITIALIZE_SNIPPETS);
	send(s, a, "{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}");
}

static const char *inserted(const JsonValue *result, const char *label)
{
	const JsonValue *i = item(result, label);
	return i ? json_path_str(i, "insertText") : NULL;
}

TEST(Lsp, kinds_insert_a_declaration_with_empty_blanks)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	snippet_session_up(&s, &a);

	const char *uri = "file:///p/project.nour";
	const JsonValue *r = complete(&s, &a, uri, "Exe|\n");
	ASSERT_STR_EQ(
		inserted(r, "Executable"),
		"Executable $1 = {\n\t.root = \"$2\",\n\t.sources = { \"$3\" },\n"
		"\t.includes = { \"$4\" },$0\n};"
	);
	ASSERT_EQ((i32)json_path(item(r, "Executable"), "insertTextFormat")->num, 2);
	ASSERT_NOT_NULL(inserted(r, "Action with needs and makes"));
	ASSERT_NOT_NULL(inserted(r, "starter"));
	// A whole starter file only makes sense in an empty one.
	r = complete(&s, &a, uri, "Module m = {\n};\n\nExe|\n");
	ASSERT_NULL(item(r, "starter"));
}

TEST(Lsp, a_client_without_snippet_support_gets_bare_names)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const JsonValue *r = complete(&s, &a, "file:///p/project.nour", "Exe|\n");
	ASSERT_EQ(item_count(r), 9);
	ASSERT_NULL(inserted(r, "Executable"));
}

TEST(Lsp, fields_insert_the_shape_of_their_value)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	snippet_session_up(&s, &a);

	const char *uri = "file:///p/project.nour";
	const JsonValue *r = complete(&s, &a, uri, "Executable x = {\n\t.|\n};\n");
	ASSERT_STR_EQ(inserted(r, "root"), "root = \"$1\",$0");
	ASSERT_STR_EQ(inserted(r, "sources"), "sources = { \"$1\" },$0");
	ASSERT_STR_EQ(inserted(r, "deps"), "deps = { &$1 },$0");
	ASSERT_STR_EQ(inserted(r, "after"), "after = { &$1 },$0");
	ASSERT_STR_EQ(inserted(r, "after script"), "after = { script { $1 } },$0");

	r = complete(&s, &a, uri, "Library x = {\n\t.|\n};\n");
	ASSERT_STR_EQ(inserted(r, "type"), "type = ${1|STATIC,SHARED|},$0");

	// Renaming a field that already has its value inserts the name alone.
	r = complete(&s, &a, uri, "Executable x = {\n\t.so| = { \"a.c\" },\n};\n");
	ASSERT_NULL(inserted(r, "sources"));
}

TEST(Lsp, references_are_limited_to_what_the_field_takes)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

#define DECLS "Module m = {\n};\nLibrary l = {\n};\nTest t = {\n};\n"
	const char *uri = "file:///p/project.nour";
	const JsonValue *r = complete(&s, &a, uri, DECLS "Executable x = {\n\t.mods = { &| },\n};\n");
	ASSERT_EQ(item_count(r), 1);
	ASSERT_NOT_NULL(item(r, "m"));
	r = complete(&s, &a, uri, DECLS "Project p = {\n\t.targets = {\n\t\t&|\n\t},\n};\n");
	ASSERT_EQ(item_count(r), 1);
	ASSERT_NOT_NULL(item(r, "l"));
	r = complete(&s, &a, uri, DECLS "Project p = {\n\t.tests = { &| },\n};\n");
	ASSERT_NOT_NULL(item(r, "t"));
	ASSERT_NULL(item(r, "l"));
#undef DECLS
}

TEST(Lsp, offers_nothing_inside_a_script)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	snippet_session_up(&s, &a);

	const char *uri = "file:///p/project.nour";
	ASSERT_EQ(item_count(complete(&s, &a, uri, "Action x = script {\n\tec|\n};\n")), 0);
	ASSERT_EQ(item_count(complete(&s, &a, uri, "Action x = script {\n|\n};\n")), 0);
	ASSERT_EQ(item_count(complete(&s, &a, uri, "Action x = script {\n\ta &|\n};\n")), 0);
	ASSERT_EQ(item_count(complete(&s, &a, uri, "Action x = script(\n\tne|\n) {\n};\n")), 0);
}

TEST(Lsp, completes_the_include_directive)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	snippet_session_up(&s, &a);

	const JsonValue *r = complete(&s, &a, "file:///p/project.nour", "#inc|\n");
	ASSERT_STR_EQ(inserted(r, "include"), "include \"$1\"$0");
}

/* ─── Git and .from ─── */

#define GIT_FMT "Git fmt = github(\"fmtlib/fmt\", \"11.0.2\");\n"

TEST(Lsp, git_kind_inserts_a_github_declaration)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	snippet_session_up(&s, &a);

	const JsonValue *r = complete(&s, &a, "file:///p/project.nour", "Module m = {\n};\nGi|\n");
	ASSERT_STR_EQ(inserted(r, "Git"), "Git $1 = github(\"$2\", \"$3\");$0");
}

TEST(Lsp, toolchain_kind_inserts_a_target_declaration)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	snippet_session_up(&s, &a);

	const JsonValue *r = complete(&s, &a, "file:///p/project.nour", "Module m = {\n};\nToo|\n");
	ASSERT_STR_EQ(
		inserted(r, "Toolchain"),
		"Toolchain $1 = {\n\t.target = \"$2\",\n\t.sysroot = \"$3\",$0\n};"
	);
}

TEST(Lsp, only_a_library_offers_from_with_a_reference_blank)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	snippet_session_up(&s, &a);

	const char *uri = "file:///p/project.nour";
	const JsonValue *r = complete(&s, &a, uri, "Library x = {\n\t.|\n};\n");
	ASSERT_STR_EQ(inserted(r, "from"), "from = &$1,$0");
	ASSERT_STR_EQ(json_path_str(item(r, "from"), "detail"), "Git");
	r = complete(&s, &a, uri, "Executable x = {\n\t.|\n};\n");
	ASSERT_NULL(item(r, "from"));
}

TEST(Lsp, from_completes_only_gits)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const JsonValue *r = complete(
		&s, &a, "file:///p/project.nour",
		"Module m = {\n};\nLibrary l = {\n};\n" GIT_FMT
		"Git raw = git(\"file:///x.git\", \"main\");\n"
		"Library x = {\n\t.from = &|,\n};\n"
	);
	ASSERT_EQ(item_count(r), 2);
	ASSERT_NOT_NULL(item(r, "fmt"));
	ASSERT_NOT_NULL(item(r, "raw"));
	ASSERT_STR_EQ(json_path_str(item(r, "fmt"), "detail"), "Git");
}

TEST(Lsp, definition_and_hover_reach_a_one_line_git_declared_below)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = "file:///p/project.nour";
	const char *text = "Library x = {\n\t.from = &f|mt,\n};\n" GIT_FMT;
	expect_location(at_cursor(&s, &a, "textDocument/definition", uri, text), uri, 3, 4, 7);

	const char *shown = json_path_str(hover(&s, &a, uri, text), "contents.value");
	ASSERT_NOT_NULL(shown);
	ASSERT_STR_CONTAINS(shown, "Git");
}

TEST(Lsp, rename_a_git_edits_its_declaration_and_from)
{
	arena_scratch(a);
	LspSession s __attribute__((cleanup(lsp_session_free)));
	lsp_session_init(&s);
	session_up(&s, &a);

	const char *uri = "file:///p/project.nour";
	const JsonValue *r = json_get(
		  rename_to(&s, &a, uri, GIT_FMT "Library x = {\n\t.from = &f|mt,\n};\n", "base"), "result"
	  );
	const JsonValue *here = edits_for(r, uri);
	ASSERT_TRUE(json_is(here, JSON_ARRAY));
	ASSERT_EQ(here->arr.len, 2);
	expect_edit(here->arr.items[0], 0, 4, 7);
	expect_edit(here->arr.items[1], 2, 10, 13);
}
#undef GIT_FMT
