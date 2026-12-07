#pragma once

/* What a manifest may declare: each kind with its fields, as completion and
 * hover show them. Written by hand from include/nour.h; tests/test_lsp.c checks
 * it against the structs there. */

#include "str.h"
#include "types.h"

typedef struct {
	const char *name;
	const char *type; // as a manifest writes it, such as "string list"
	const char *doc;
	usize		offset; // offsetof the field in its kind's struct
} SchemaField;

typedef struct {
	const char		  *name;
	const char		  *doc;
	const SchemaField *fields;
	usize			   n_fields;
} SchemaKind;

const SchemaKind *schema_kinds(usize *out_count);
// The kind called `name`, or NULL.
const SchemaKind *schema_kind(StrView name);
// The field `name` of `kind`, or NULL.
const SchemaField *schema_field(const SchemaKind *kind, StrView name);
