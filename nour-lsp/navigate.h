#pragma once

/* Go-to-definition and the outline, answered from the symbol index. */

#include "json.h"
#include "lsp.h"

/* Each takes a request's params and returns its result as JSON text in Ok.
 * A document that is not open gets an empty result, not an error. */
Result lsp_definition(const LspSession *s, Arena *a, const JsonValue *params);
Result lsp_references(const LspSession *s, Arena *a, const JsonValue *params);
Result lsp_prepare_rename(const LspSession *s, Arena *a, const JsonValue *params);
// A refused rename is an error whose message says why.
Result lsp_rename(const LspSession *s, Arena *a, const JsonValue *params);
Result lsp_document_symbol(const LspSession *s, Arena *a, const JsonValue *params);
