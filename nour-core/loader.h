#pragma once

#include "types.h"

// The compiler that builds manifests; `nour lsp` checks them with the same one.
#define MANIFEST_CC "cc"

Result compile_manifest(const char *src, const char *dest);

Result load_manifest(const char *path);

void unload_manifest(void);
