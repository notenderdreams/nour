#include "test.h"
#include "support.h"
#include "arena.h"
#include "fs.h"
#include "json.h"
#include "lsp.h"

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
