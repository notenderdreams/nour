#include "lsp.h"
#include "assist.h"
#include "error.h"
#include "json.h"
#include "navigate.h"
#include "uri.h"

#include <nour/config.h>
#include <string.h>

// JSON-RPC and LSP error codes.
enum {
	RPC_PARSE_ERROR			   = -32700,
	RPC_INVALID_REQUEST		   = -32600,
	RPC_METHOD_NOT_FOUND	   = -32601,
	RPC_INVALID_PARAMS		   = -32602,
	LSP_SERVER_NOT_INITIALIZED = -32002,
};

// LSP's TextDocumentSyncKind.Full: every change carries the whole text.
#define SYNC_FULL 1
// LSP's MessageType.Error, for window/logMessage.
#define LOG_ERROR 1

typedef struct {
	LspSession		*s;
	Arena			*a;
	const JsonValue *params;
	LspReplies		*out;
} Call;

/* A request handler returns its result as JSON text in Ok, or fails with a
 * message that becomes the error response. A notification handler returns
 * Ok(NULL) or fails with a message that is logged to the client. */
typedef Result (*Handler)(Call *c);

/* ─── Session ─── */

void lsp_session_init(LspSession *s)
{
	memset(s, 0, sizeof(*s));
	s->exit_code = 1;
}

static void doc_free(LspDocument *d)
{
	free(d->uri);
	free(d->text);
}

void lsp_session_free(LspSession *s)
{
	for (usize i = 0; i < s->n_docs; i++) {
		doc_free(&s->docs[i]);
	}
	free(s->docs);
	lsp_published_free(s);
	memset(s, 0, sizeof(*s));
}

static LspDocument *doc_find(const LspSession *s, const char *uri)
{
	for (usize i = 0; i < s->n_docs; i++) {
		if (strcmp(s->docs[i].uri, uri) == 0) {
			return &s->docs[i];
		}
	}
	return NULL;
}

const LspDocument *lsp_document(const LspSession *s, const char *uri)
{
	return doc_find(s, uri);
}

const LspDocument *lsp_document_at(const LspSession *s, const char *path)
{
	for (usize i = 0; i < s->n_docs; i++) {
		if (lsp_uri_names(s->docs[i].uri, path)) {
			return &s->docs[i];
		}
	}
	return NULL;
}

static Result doc_set_text(LspDocument *d, StrView text, i64 version)
{
	char *copy = sv_dup(text);
	if (!copy) {
		return Err(ERR_OUT_OF_MEMORY, (int)(text.len + 1));
	}
	free(d->text);
	d->text = copy;
	d->text_len = text.len;
	d->version = version;
	d->check_pending = true;
	return Ok(NULL);
}

static Result doc_open(LspSession *s, const char *uri, StrView text, i64 version)
{
	LspDocument *d = doc_find(s, uri);
	if (!d) {
		if (s->n_docs == s->cap_docs) {
			usize cap = s->cap_docs ? s->cap_docs * 2 : 8;
			LspDocument *grown = realloc(s->docs, cap * sizeof(*grown));
			if (!grown) {
				return Err(ERR_OUT_OF_MEMORY, (int)(cap * sizeof(*grown)));
			}
			s->docs = grown;
			s->cap_docs = cap;
		}
		d = &s->docs[s->n_docs];
		*d = (LspDocument){.uri = sv_dup(sv_fromc(uri))};
		if (!d->uri) {
			return Err(ERR_OUT_OF_MEMORY, (int)(strlen(uri) + 1));
		}
		s->n_docs++;
	}
	return doc_set_text(d, text, version);
}

static void doc_close(LspSession *s, const char *uri)
{
	LspDocument *d = doc_find(s, uri);
	if (!d) {
		return;
	}
	doc_free(d);
	*d = s->docs[--s->n_docs];
}

/* ─── Replies ─── */

static void push_reply(Arena *a, LspReplies *out, const char *msg)
{
	if (out->len == out->cap) {
		usize cap = out->cap ? out->cap * 2 : 4;
		const char **grown = arena_alloc(a, cap * sizeof(*grown));
		if (out->len) {
			memcpy(grown, out->items, out->len * sizeof(*grown));
		}
		out->items = grown;
		out->cap = cap;
	}
	out->items[out->len++] = msg;
}

void lsp_replies_push(Arena *a, LspReplies *out, const char *msg)
{
	push_reply(a, out, msg);
}

static void reply_result(Arena *a, LspReplies *out, const JsonValue *id, const char *result)
{
	JsonWriter w = json_writer_open(a);
	json_obj_begin(&w);
	json_key(&w, "jsonrpc");
	json_str(&w, "2.0");
	json_key(&w, "id");
	json_value(&w, id);
	json_key(&w, "result");
	json_raw(&w, result);
	json_obj_end(&w);
	push_reply(a, out, json_writer_finish(&w));
}

static void
reply_error(Arena *a, LspReplies *out, const JsonValue *id, i32 code, const char *message)
{
	JsonWriter w = json_writer_open(a);
	json_obj_begin(&w);
	json_key(&w, "jsonrpc");
	json_str(&w, "2.0");
	json_key(&w, "id");
	json_value(&w, id);
	json_key(&w, "error");
	json_obj_begin(&w);
	json_key(&w, "code");
	json_num(&w, code);
	json_key(&w, "message");
	json_str(&w, message);
	json_obj_end(&w);
	json_obj_end(&w);
	push_reply(a, out, json_writer_finish(&w));
}

static void log_message(Arena *a, LspReplies *out, i32 type, const char *message)
{
	JsonWriter w = json_writer_open(a);
	json_obj_begin(&w);
	json_key(&w, "jsonrpc");
	json_str(&w, "2.0");
	json_key(&w, "method");
	json_str(&w, "window/logMessage");
	json_key(&w, "params");
	json_obj_begin(&w);
	json_key(&w, "type");
	json_num(&w, type);
	json_key(&w, "message");
	json_str(&w, message);
	json_obj_end(&w);
	json_obj_end(&w);
	push_reply(a, out, json_writer_finish(&w));
}

/* ─── Params ─── */

static Result param_str(const Call *c, const char *path, const char **out)
{
	*out = json_path_str(c->params, path);
	if (!*out) {
		return Err("missing string '%s' in params", path);
	}
	return Ok(NULL);
}

static Result param_text(const JsonValue *v, const char *path, StrView *out)
{
	const JsonValue *t = json_path(v, path);
	if (!json_is(t, JSON_STRING)) {
		return Err("missing string '%s' in params", path);
	}
	*out = t->str;
	return Ok(NULL);
}

static i64 param_version(const Call *c, const char *path)
{
	const JsonValue *v = json_path(c->params, path);
	return json_is(v, JSON_NUMBER) ? (i64)v->num : 0;
}

/* ─── Lifecycle ─── */

// Prefers UTF-8 positions when the client offers them, so columns need no conversion.
static bool client_offers_utf8(const JsonValue *params)
{
	const JsonValue *encs = json_path(params, "capabilities.general.positionEncodings");
	if (!json_is(encs, JSON_ARRAY)) {
		return false;
	}
	for (usize i = 0; i < encs->arr.len; i++) {
		const JsonValue *e = encs->arr.items[i];
		if (json_is(e, JSON_STRING) && sv_eq_cstr(e->str, "utf-8")) {
			return true;
		}
	}
	return false;
}

static Result on_initialize(Call *c)
{
	LspSession *s = c->s;
	s->utf8 = client_offers_utf8(c->params);
	const JsonValue *snippets =
		json_path(c->params, "capabilities.textDocument.completion.completionItem.snippetSupport");
	s->snippets = json_is(snippets, JSON_BOOL) && snippets->b;
	s->initialized = true;

	JsonWriter w = json_writer_open(c->a);
	json_obj_begin(&w);
	json_key(&w, "capabilities");
	json_obj_begin(&w);
	json_key(&w, "positionEncoding");
	json_str(&w, s->utf8 ? "utf-8" : "utf-16");
	json_key(&w, "textDocumentSync");
	json_obj_begin(&w);
	json_key(&w, "openClose");
	json_bool(&w, true);
	json_key(&w, "change");
	json_num(&w, SYNC_FULL);
	json_key(&w, "save");
	json_obj_begin(&w);
	json_key(&w, "includeText");
	json_bool(&w, true);
	json_obj_end(&w);
	json_obj_end(&w);
	json_key(&w, "completionProvider");
	json_obj_begin(&w);
	json_key(&w, "triggerCharacters");
	json_raw(&w, "[\".\",\"\\\"\",\"/\",\"&\"]");
	json_obj_end(&w);
	json_key(&w, "hoverProvider");
	json_bool(&w, true);
	json_key(&w, "definitionProvider");
	json_bool(&w, true);
	json_key(&w, "documentSymbolProvider");
	json_bool(&w, true);
	json_key(&w, "referencesProvider");
	json_bool(&w, true);
	json_key(&w, "renameProvider");
	json_raw(&w, "{\"prepareProvider\":true}");
	json_obj_end(&w);
	json_key(&w, "serverInfo");
	json_obj_begin(&w);
	json_key(&w, "name");
	json_str(&w, "nour");
	json_key(&w, "version");
	json_str(&w, NOUR_PKG_VERSION);
	json_obj_end(&w);
	json_obj_end(&w);
	return Ok((void *)json_writer_finish(&w));
}

static Result on_initialized(Call *c)
{
	(void)c;
	return Ok(NULL);
}

static Result on_shutdown(Call *c)
{
	c->s->shutdown = true;
	return Ok((void *)"null");
}

static Result on_exit(Call *c)
{
	c->s->exited = true;
	c->s->exit_code = c->s->shutdown ? 0 : 1;
	return Ok(NULL);
}

/* ─── Document sync ─── */

static Result on_did_open(Call *c)
{
	const char *uri;
	StrView text = {0};
	Try(param_str(c, "textDocument.uri", &uri));
	Try(param_text(c->params, "textDocument.text", &text));
	return doc_open(c->s, uri, text, param_version(c, "textDocument.version"));
}

static Result on_did_change(Call *c)
{
	const char *uri;
	Try(param_str(c, "textDocument.uri", &uri));
	LspDocument *d = doc_find(c->s, uri);
	if (!d) {
		return Err("didChange for a document that is not open: %s", uri);
	}

	const JsonValue *changes = json_get(c->params, "contentChanges");
	if (!json_is(changes, JSON_ARRAY) || changes->arr.len == 0) {
		return Err("missing 'contentChanges' in params");
	}
	// Full sync: the last change holds the whole document.
	StrView text = {0};
	Try(param_text(changes->arr.items[changes->arr.len - 1], "text", &text));
	return doc_set_text(d, text, param_version(c, "textDocument.version"));
}

static Result on_did_save(Call *c)
{
	const char *uri;
	Try(param_str(c, "textDocument.uri", &uri));
	LspDocument *d = doc_find(c->s, uri);
	const JsonValue *text = json_get(c->params, "text");
	if (d && json_is(text, JSON_STRING)) {
		return doc_set_text(d, text->str, d->version);
	}
	if (d) {
		d->check_pending = true;
	}
	return Ok(NULL);
}

static Result on_did_close(Call *c)
{
	const char *uri;
	Try(param_str(c, "textDocument.uri", &uri));
	doc_close(c->s, uri);
	lsp_clear_diagnostics(c->s, c->a, c->out, uri);
	return Ok(NULL);
}

/* ─── Completion and hover ─── */

static Result on_completion(Call *c)
{
	return lsp_completion(c->s, c->a, c->params);
}

static Result on_hover(Call *c)
{
	return lsp_hover(c->s, c->a, c->params);
}

static Result on_definition(Call *c)
{
	return lsp_definition(c->s, c->a, c->params);
}

static Result on_references(Call *c)
{
	return lsp_references(c->s, c->a, c->params);
}

static Result on_prepare_rename(Call *c)
{
	return lsp_prepare_rename(c->s, c->a, c->params);
}

static Result on_rename(Call *c)
{
	return lsp_rename(c->s, c->a, c->params);
}

static Result on_document_symbol(Call *c)
{
	return lsp_document_symbol(c->s, c->a, c->params);
}

/* ─── Dispatch ─── */

typedef struct {
	const char *method;
	Handler		fn;
} Route;

static const Route requests[] = {
	{"initialize", on_initialize},
	{"shutdown", on_shutdown},
	{"textDocument/completion", on_completion},
	{"textDocument/hover", on_hover},
	{"textDocument/definition", on_definition},
	{"textDocument/documentSymbol", on_document_symbol},
	{"textDocument/references", on_references},
	{"textDocument/prepareRename", on_prepare_rename},
	{"textDocument/rename", on_rename},
};

static const Route notifications[] = {
	{"initialized", on_initialized},	   {"exit", on_exit},
	{"textDocument/didOpen", on_did_open}, {"textDocument/didChange", on_did_change},
	{"textDocument/didSave", on_did_save}, {"textDocument/didClose", on_did_close},
};

static Handler find_route(const Route *routes, usize n, StrView method)
{
	for (usize i = 0; i < n; i++) {
		if (sv_eq_cstr(method, routes[i].method)) {
			return routes[i].fn;
		}
	}
	return NULL;
}

static void handle_request(Call *c, const JsonValue *id, StrView method)
{
	Handler fn = find_route(requests, sizeof(requests) / sizeof(requests[0]), method);
	if (!fn) {
		const char *msg =
			rnstr_sprintf(c->a, "method not found: %.*s", (int)method.len, method.data);
		reply_error(c->a, c->out, id, RPC_METHOD_NOT_FOUND, msg);
		return;
	}
	if (!c->s->initialized && fn != on_initialize) {
		reply_error(c->a, c->out, id, LSP_SERVER_NOT_INITIALIZED, "server not initialized");
		return;
	}
	if (c->s->shutdown) {
		reply_error(c->a, c->out, id, RPC_INVALID_REQUEST, "server is shutting down");
		return;
	}

	Result r = fn(c);
	defer(result_free, &r);
	if (!r.ok) {
		reply_error(c->a, c->out, id, RPC_INVALID_PARAMS, r.error);
		return;
	}
	reply_result(c->a, c->out, id, r.value);
}

static void handle_notification(Call *c, StrView method)
{
	Handler fn =
		find_route(notifications, sizeof(notifications) / sizeof(notifications[0]), method);
	// Unknown notifications, `$/` ones included, are ignored as the protocol asks.
	if (!fn) {
		return;
	}
	if (!c->s->initialized && fn != on_exit) {
		return;
	}

	Result r = fn(c);
	defer(result_free, &r);
	if (!r.ok) {
		log_message(c->a, c->out, LOG_ERROR, r.error);
	}
}

LspReplies lsp_handle(LspSession *s, Arena *a, StrView message)
{
	LspReplies out = {0};
	JsonValue null_id = {.kind = JSON_NULL};

	Result parsed = json_parse(a, message);
	defer(result_free, &parsed);
	if (!parsed.ok) {
		const char *msg = rnstr_sprintf(a, "parse error: %s", parsed.error);
		reply_error(a, &out, &null_id, RPC_PARSE_ERROR, msg);
		return out;
	}

	const JsonValue *msg = parsed.value;
	const JsonValue *id = json_get(msg, "id");
	const JsonValue *method = json_get(msg, "method");
	if (!json_is(msg, JSON_OBJECT) || (method && !json_is(method, JSON_STRING))) {
		reply_error(a, &out, id ? id : &null_id, RPC_INVALID_REQUEST, "invalid request");
		return out;
	}
	// A response to a request the server sent; the server sends none yet.
	if (!method) {
		return out;
	}

	Call c = {.s = s, .a = a, .params = json_get(msg, "params"), .out = &out};
	if (id) {
		handle_request(&c, id, method->str);
	} else {
		handle_notification(&c, method->str);
	}
	return out;
}
