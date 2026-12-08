#pragma once

/* Completion and hover for kinds, fields and `#include` paths, read from the
 * schema table, and for `&name` references, read from the symbol index. */

#include "json.h"
#include "lsp.h"

/* Each takes a request's params and returns its result as JSON text in Ok.
 * A document that is not open gets an empty result, not an error. */
Result lsp_completion(const LspSession *s, Arena *a, const JsonValue *params);
Result lsp_hover(const LspSession *s, Arena *a, const JsonValue *params);
