#pragma once

/* The JSON that LSP messages use: objects, arrays, strings with escapes,
 * numbers, booleans and null. Everything lives in the caller's arena. */

#include "arena.h"
#include "str.h"
#include "types.h"

typedef enum {
	JSON_NULL,
	JSON_BOOL,
	JSON_NUMBER,
	JSON_STRING,
	JSON_ARRAY,
	JSON_OBJECT,
} JsonKind;

typedef struct JsonValue  JsonValue;
typedef struct JsonMember JsonMember;

struct JsonValue {
	JsonKind kind;
	union {
		bool	b;
		f64		num;
		StrView str; // decoded, NUL-terminated, may hold NUL bytes
		struct {
			JsonValue **items;
			usize		len;
		} arr;
		struct {
			JsonMember *members;
			usize		len;
		} obj;
	};
};

struct JsonMember {
	StrView	   key;
	JsonValue *value;
};

// value is a JsonValue *.
Result json_parse(Arena *a, StrView text);

// The member `key` of an object, or NULL when absent or `obj` is no object.
const JsonValue *json_get(const JsonValue *obj, const char *key);
// Follows a dotted path of object keys, such as "params.textDocument.uri".
const JsonValue *json_path(const JsonValue *v, const char *path);
// The string at `path`, or NULL when absent or not a string.
const char *json_path_str(const JsonValue *v, const char *path);
bool		json_is(const JsonValue *v, JsonKind kind);

/* Writes JSON text into one strbuf of its arena: open, add values, finish.
 * Members and items are comma-separated by the writer. */
typedef struct {
	Arena *a;
	u32	   depth;
	bool   first[64]; // whether the container at each depth has no entry yet
	bool   after_key;
} JsonWriter;

JsonWriter	json_writer_open(Arena *a);
const char *json_writer_finish(JsonWriter *w);

void json_obj_begin(JsonWriter *w);
void json_obj_end(JsonWriter *w);
void json_arr_begin(JsonWriter *w);
void json_arr_end(JsonWriter *w);
void json_key(JsonWriter *w, const char *key);
void json_str(JsonWriter *w, const char *s);
void json_strsv(JsonWriter *w, StrView s);
void json_num(JsonWriter *w, f64 n);
void json_bool(JsonWriter *w, bool b);
void json_null(JsonWriter *w);
// Already-encoded JSON text, such as a result built by another writer.
void json_raw(JsonWriter *w, const char *json);
void json_value(JsonWriter *w, const JsonValue *v);

// `v` written as compact JSON text.
const char *json_write(Arena *a, const JsonValue *v);
