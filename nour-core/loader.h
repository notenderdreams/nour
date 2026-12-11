#pragma once

#include "arena.h"
#include "nour.h"
#include "types.h"

// The compiler that builds manifests; `nour lsp` checks them with the same one.
#define MANIFEST_CC "cc"

Result compile_manifest(const char *src, const char *dest);

/* Preprocesses the manifest at `source` into `c_path` and compiles that into
 * `so_path`. Each is rewritten only when it changes, so repeated commands keep
 * the shared object and skip the compile. */
Result loader_build(Arena *a, const char *source, const char *c_path, const char *so_path);

// Loads a compiled manifest beside any already loaded; close with close_manifest.
Result open_manifest(const char *path, void **out_handle, Project **out_project);
void   close_manifest(void *handle);

Result load_manifest(const char *path);

void unload_manifest(void);
