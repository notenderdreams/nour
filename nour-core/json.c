#include "json.h"
#include "utils.h"

#include <string.h>

// LSP messages nest a few levels; this bounds recursion on hostile input.
#define JSON_MAX_DEPTH 64

typedef struct {
	Arena	   *a;
	const char *p;
	const char *end;
	u32			depth;
} Parser;

static void skip_ws(Parser *ps)
{
	while (ps->p < ps->end &&
		   (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r')) {
		ps->p++;
	}
}

static usize offset(const Parser *ps, const char *start)
{
	return (usize)(ps->p - start);
}

static JsonValue *new_value(Parser *ps, JsonKind kind)
{
	JsonValue *v = arena_alloc(ps->a, sizeof(*v));
	memset(v, 0, sizeof(*v));
	v->kind = kind;
	return v;
}

static Result parse_value(Parser *ps, const char *start);

static bool match_word(Parser *ps, const char *word)
{
	usize n = strlen(word);
	if ((usize)(ps->end - ps->p) < n || memcmp(ps->p, word, n) != 0) {
		return false;
	}
	ps->p += n;
	return true;
}

static bool read_hex4(Parser *ps, u32 *out)
{
	if (ps->end - ps->p < 4) {
		return false;
	}
	u32 v = 0;
	for (i32 i = 0; i < 4; i++) {
		i32 d = hex_value(ps->p[i]);
		if (d < 0) {
			return false;
		}
		v = (v << 4) | (u32)d;
	}
	ps->p += 4;
	*out = v;
	return true;
}

static void put_utf8(Arena *a, u32 cp)
{
	if (cp < 0x80) {
		strbuf_putc(a, (char)cp);
	} else if (cp < 0x800) {
		strbuf_putc(a, (char)(0xC0 | (cp >> 6)));
		strbuf_putc(a, (char)(0x80 | (cp & 0x3F)));
	} else if (cp < 0x10000) {
		strbuf_putc(a, (char)(0xE0 | (cp >> 12)));
		strbuf_putc(a, (char)(0x80 | ((cp >> 6) & 0x3F)));
		strbuf_putc(a, (char)(0x80 | (cp & 0x3F)));
	} else {
		strbuf_putc(a, (char)(0xF0 | (cp >> 18)));
		strbuf_putc(a, (char)(0x80 | ((cp >> 12) & 0x3F)));
		strbuf_putc(a, (char)(0x80 | ((cp >> 6) & 0x3F)));
		strbuf_putc(a, (char)(0x80 | (cp & 0x3F)));
	}
}

// \uXXXX, with a following \uXXXX when the first is a high surrogate.
static bool parse_unicode_escape(Parser *ps, u32 *cp)
{
	if (!read_hex4(ps, cp)) {
		return false;
	}
	if (*cp >= 0xD800 && *cp <= 0xDBFF) {
		u32 low = 0;
		if (ps->end - ps->p < 2 || ps->p[0] != '\\' || ps->p[1] != 'u') {
			return false;
		}
		ps->p += 2;
		if (!read_hex4(ps, &low) || low < 0xDC00 || low > 0xDFFF) {
			return false;
		}
		*cp = 0x10000 + ((*cp - 0xD800) << 10) + (low - 0xDC00);
	} else if (*cp >= 0xDC00 && *cp <= 0xDFFF) {
		return false;
	}
	return true;
}

// The string at ps->p, past its opening quote. Decoded into one strbuf.
static Result parse_string_body(Parser *ps, const char *start, StrView *out)
{
	strbuf_open(ps->a);
	Result err = Ok(NULL);
	while (ps->p < ps->end && *ps->p != '"') {
		char c = *ps->p++;
		if ((u8)c < 0x20) {
			err = Err("control character in string at offset %zu", offset(ps, start));
			break;
		}
		if (c != '\\') {
			strbuf_putc(ps->a, c);
			continue;
		}
		if (ps->p >= ps->end) {
			break;
		}
		char e = *ps->p++;
		u32 cp = 0;
		switch (e) {
		case '"':
		case '\\':
		case '/':
			strbuf_putc(ps->a, e);
			break;
		case 'b':
			strbuf_putc(ps->a, '\b');
			break;
		case 'f':
			strbuf_putc(ps->a, '\f');
			break;
		case 'n':
			strbuf_putc(ps->a, '\n');
			break;
		case 'r':
			strbuf_putc(ps->a, '\r');
			break;
		case 't':
			strbuf_putc(ps->a, '\t');
			break;
		case 'u':
			if (!parse_unicode_escape(ps, &cp)) {
				err = Err("invalid \\u escape at offset %zu", offset(ps, start));
				break;
			}
			put_utf8(ps->a, cp);
			break;
		default:
			err = Err("invalid escape '\\%c' at offset %zu", e, offset(ps, start));
			break;
		}
		if (!err.ok) {
			break;
		}
	}
	// The length counts what was decoded, before strbuf_finish ends the string.
	usize len = ps->a->str_len;
	const char *s = strbuf_finish(ps->a);
	if (!err.ok) {
		return err;
	}
	if (ps->p >= ps->end) {
		return Err("unterminated string at offset %zu", offset(ps, start));
	}
	ps->p++;
	*out = sv_new(s ? s : "", s ? len : 0);
	return Ok(NULL);
}

static Result parse_number(Parser *ps, const char *start)
{
	const char *b = ps->p;
	if (ps->p < ps->end && *ps->p == '-') {
		ps->p++;
	}
	usize digits = 0;
	while (ps->p < ps->end && *ps->p >= '0' && *ps->p <= '9') {
		ps->p++;
		digits++;
	}
	if (digits == 0) {
		return Err("invalid number at offset %zu", (usize)(b - start));
	}
	if (ps->p < ps->end && *ps->p == '.') {
		ps->p++;
		while (ps->p < ps->end && *ps->p >= '0' && *ps->p <= '9') {
			ps->p++;
		}
	}
	if (ps->p < ps->end && (*ps->p == 'e' || *ps->p == 'E')) {
		ps->p++;
		if (ps->p < ps->end && (*ps->p == '+' || *ps->p == '-')) {
			ps->p++;
		}
		while (ps->p < ps->end && *ps->p >= '0' && *ps->p <= '9') {
			ps->p++;
		}
	}
	char *text = rnstr_sv_dup(ps->a, sv_new(b, (usize)(ps->p - b)));
	char *stop = NULL;
	f64 n = strtod(text, &stop);
	if (!stop || *stop) {
		return Err("invalid number at offset %zu", (usize)(b - start));
	}

	JsonValue *v = new_value(ps, JSON_NUMBER);
	v->num = n;
	return Ok(v);
}

static Result parse_array(Parser *ps, const char *start)
{
	JsonValue *v = new_value(ps, JSON_ARRAY);
	usize cap = 0;
	skip_ws(ps);
	if (ps->p < ps->end && *ps->p == ']') {
		ps->p++;
		return Ok(v);
	}
	for (;;) {
		JsonValue *item = Unwrap(parse_value(ps, start));
		if (v->arr.len == cap) {
			cap = cap ? cap * 2 : 4;
			JsonValue **grown = arena_alloc(ps->a, cap * sizeof(*grown));
			if (v->arr.len) {
				memcpy(grown, v->arr.items, v->arr.len * sizeof(*grown));
			}
			v->arr.items = grown;
		}
		v->arr.items[v->arr.len++] = item;
		skip_ws(ps);
		if (ps->p < ps->end && *ps->p == ',') {
			ps->p++;
			continue;
		}
		if (ps->p < ps->end && *ps->p == ']') {
			ps->p++;
			return Ok(v);
		}
		return Err("expected ',' or ']' at offset %zu", offset(ps, start));
	}
}

static Result parse_object(Parser *ps, const char *start)
{
	JsonValue *v = new_value(ps, JSON_OBJECT);
	usize cap = 0;
	skip_ws(ps);
	if (ps->p < ps->end && *ps->p == '}') {
		ps->p++;
		return Ok(v);
	}
	for (;;) {
		skip_ws(ps);
		if (ps->p >= ps->end || *ps->p != '"') {
			return Err("expected a key at offset %zu", offset(ps, start));
		}
		ps->p++;
		StrView key;
		Try(parse_string_body(ps, start, &key));
		skip_ws(ps);
		if (ps->p >= ps->end || *ps->p != ':') {
			return Err("expected ':' at offset %zu", offset(ps, start));
		}
		ps->p++;
		JsonValue *value = Unwrap(parse_value(ps, start));
		if (v->obj.len == cap) {
			cap = cap ? cap * 2 : 4;
			JsonMember *grown = arena_alloc(ps->a, cap * sizeof(*grown));
			if (v->obj.len) {
				memcpy(grown, v->obj.members, v->obj.len * sizeof(*grown));
			}
			v->obj.members = grown;
		}
		v->obj.members[v->obj.len++] = (JsonMember){.key = key, .value = value};
		skip_ws(ps);
		if (ps->p < ps->end && *ps->p == ',') {
			ps->p++;
			continue;
		}
		if (ps->p < ps->end && *ps->p == '}') {
			ps->p++;
			return Ok(v);
		}
		return Err("expected ',' or '}' at offset %zu", offset(ps, start));
	}
}

static Result parse_value(Parser *ps, const char *start)
{
	skip_ws(ps);
	if (ps->p >= ps->end) {
		return Err("unexpected end of JSON");
	}
	if (ps->depth >= JSON_MAX_DEPTH) {
		return Err("JSON nested deeper than %d levels", JSON_MAX_DEPTH);
	}

	char c = *ps->p;
	if (c == '{' || c == '[') {
		ps->p++;
		ps->depth++;
		Result r = c == '{' ? parse_object(ps, start) : parse_array(ps, start);
		ps->depth--;
		return r;
	}
	if (c == '"') {
		ps->p++;
		JsonValue *v = new_value(ps, JSON_STRING);
		Try(parse_string_body(ps, start, &v->str));
		return Ok(v);
	}
	if (c == '-' || (c >= '0' && c <= '9')) {
		return parse_number(ps, start);
	}
	bool is_true = match_word(ps, "true");
	if (is_true || match_word(ps, "false")) {
		JsonValue *v = new_value(ps, JSON_BOOL);
		v->b = is_true;
		return Ok(v);
	}
	if (match_word(ps, "null")) {
		return Ok(new_value(ps, JSON_NULL));
	}
	return Err("unexpected '%c' at offset %zu", c, offset(ps, start));
}

Result json_parse(Arena *a, StrView text)
{
	Parser ps = {.a = a, .p = text.data, .end = text.data + text.len};
	JsonValue *v = Unwrap(parse_value(&ps, text.data));
	skip_ws(&ps);
	if (ps.p != ps.end) {
		return Err("trailing characters at offset %zu", offset(&ps, text.data));
	}
	return Ok(v);
}

bool json_is(const JsonValue *v, JsonKind kind)
{
	return v && v->kind == kind;
}

const JsonValue *json_get(const JsonValue *obj, const char *key)
{
	if (!json_is(obj, JSON_OBJECT)) {
		return NULL;
	}
	for (usize i = 0; i < obj->obj.len; i++) {
		if (sv_eq_cstr(obj->obj.members[i].key, key)) {
			return obj->obj.members[i].value;
		}
	}
	return NULL;
}

const JsonValue *json_path(const JsonValue *v, const char *path)
{
	StrView rest = sv_fromc(path);
	while (v && !sv_empty(rest)) {
		StrView key, tail;
		if (!sv_split(rest, '.', &key, &tail)) {
			key = rest;
			tail = sv_new(rest.data + rest.len, 0);
		}
		const JsonValue *next = NULL;
		if (json_is(v, JSON_OBJECT)) {
			for (usize i = 0; i < v->obj.len; i++) {
				if (sv_eq(v->obj.members[i].key, key)) {
					next = v->obj.members[i].value;
					break;
				}
			}
		}
		v = next;
		rest = tail;
	}
	return v;
}

const char *json_path_str(const JsonValue *v, const char *path)
{
	const JsonValue *s = json_path(v, path);
	return json_is(s, JSON_STRING) ? s->str.data : NULL;
}

/* ─── Writer ─── */

JsonWriter json_writer_open(Arena *a)
{
	strbuf_open(a);
	JsonWriter w = {.a = a, .depth = 0};
	w.first[0] = true;
	return w;
}

const char *json_writer_finish(JsonWriter *w)
{
	const char *s = strbuf_finish(w->a);
	return s ? s : "";
}

// The separator before a value: none after a key, a comma between entries.
static void before_value(JsonWriter *w)
{
	if (w->after_key) {
		w->after_key = false;
		return;
	}
	if (!w->first[w->depth]) {
		strbuf_putc(w->a, ',');
	}
	w->first[w->depth] = false;
}

static void open_container(JsonWriter *w, char c)
{
	before_value(w);
	strbuf_putc(w->a, c);
	if (w->depth + 1 < sizeof(w->first) / sizeof(w->first[0])) {
		w->depth++;
	}
	w->first[w->depth] = true;
}

static void close_container(JsonWriter *w, char c)
{
	strbuf_putc(w->a, c);
	if (w->depth > 0) {
		w->depth--;
	}
}

void json_obj_begin(JsonWriter *w)
{
	open_container(w, '{');
}

void json_obj_end(JsonWriter *w)
{
	close_container(w, '}');
}

void json_arr_begin(JsonWriter *w)
{
	open_container(w, '[');
}

void json_arr_end(JsonWriter *w)
{
	close_container(w, ']');
}

static void write_string(Arena *a, StrView s)
{
	strbuf_putc(a, '"');
	for (usize i = 0; i < s.len; i++) {
		char c = s.data[i];
		switch (c) {
		case '"':
			strbuf_append(a, "\\\"");
			break;
		case '\\':
			strbuf_append(a, "\\\\");
			break;
		case '\n':
			strbuf_append(a, "\\n");
			break;
		case '\r':
			strbuf_append(a, "\\r");
			break;
		case '\t':
			strbuf_append(a, "\\t");
			break;
		case '\b':
			strbuf_append(a, "\\b");
			break;
		case '\f':
			strbuf_append(a, "\\f");
			break;
		default:
			if ((u8)c < 0x20) {
				strbuf_printf(a, "\\u%04x", (u8)c);
			} else {
				strbuf_putc(a, c);
			}
		}
	}
	strbuf_putc(a, '"');
}

void json_key(JsonWriter *w, const char *key)
{
	before_value(w);
	write_string(w->a, sv_fromc(key));
	strbuf_putc(w->a, ':');
	w->after_key = true;
}

void json_strsv(JsonWriter *w, StrView s)
{
	before_value(w);
	write_string(w->a, s);
}

void json_str(JsonWriter *w, const char *s)
{
	if (!s) {
		json_null(w);
		return;
	}
	json_strsv(w, sv_fromc(s));
}

void json_num(JsonWriter *w, f64 n)
{
	before_value(w);
	// NaN and the infinities fail this; JSON has no spelling for them.
	if (!(n - n == 0)) {
		strbuf_append(w->a, "null");
		return;
	}
	// Whole numbers, such as request ids, print without a fraction.
	if (n > -9007199254740992.0 && n < 9007199254740992.0 && n == (f64)(i64)n) {
		strbuf_printf(w->a, "%lld", (long long)n);
		return;
	}
	// The shortest form that reads back as the same double.
	char buf[32];
	for (i32 prec = 1; prec <= 17; prec++) {
		snprintf(buf, sizeof(buf), "%.*g", prec, n);
		if (strtod(buf, NULL) == n) {
			break;
		}
	}
	strbuf_append(w->a, buf);
}

void json_bool(JsonWriter *w, bool b)
{
	before_value(w);
	strbuf_append(w->a, b ? "true" : "false");
}

void json_null(JsonWriter *w)
{
	before_value(w);
	strbuf_append(w->a, "null");
}

void json_raw(JsonWriter *w, const char *json)
{
	before_value(w);
	strbuf_append(w->a, json);
}

void json_value(JsonWriter *w, const JsonValue *v)
{
	if (!v) {
		json_null(w);
		return;
	}
	switch (v->kind) {
	case JSON_NULL:
		json_null(w);
		break;
	case JSON_BOOL:
		json_bool(w, v->b);
		break;
	case JSON_NUMBER:
		json_num(w, v->num);
		break;
	case JSON_STRING:
		json_strsv(w, v->str);
		break;
	case JSON_ARRAY:
		json_arr_begin(w);
		for (usize i = 0; i < v->arr.len; i++) {
			json_value(w, v->arr.items[i]);
		}
		json_arr_end(w);
		break;
	case JSON_OBJECT:
		json_obj_begin(w);
		for (usize i = 0; i < v->obj.len; i++) {
			before_value(w);
			write_string(w->a, v->obj.members[i].key);
			strbuf_putc(w->a, ':');
			w->after_key = true;
			json_value(w, v->obj.members[i].value);
		}
		json_obj_end(w);
		break;
	}
}

const char *json_write(Arena *a, const JsonValue *v)
{
	JsonWriter w = json_writer_open(a);
	json_value(&w, v);
	return json_writer_finish(&w);
}
