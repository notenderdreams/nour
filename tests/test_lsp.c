#include "test.h"
#include "arena.h"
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
