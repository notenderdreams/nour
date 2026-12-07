#pragma once

/* `file://` URIs, as LSP names documents, and the paths they stand for. */

#include "arena.h"

// The path a `file://` URI names, or NULL for any other URI.
const char *lsp_uri_to_path(Arena *a, const char *uri);
// The `file://` URI of an absolute path.
const char *lsp_path_to_uri(Arena *a, const char *path);
