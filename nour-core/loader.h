#pragma once

#include "arena.h"
#include "nour.h"
#include "types.h"

#ifdef _WIN32
#define MANIFEST_EXT ".dll"
#else
#define MANIFEST_EXT ".so"
#endif

// Compiled with host_cc; `nour lsp` checks manifests with the same compiler.
Result compile_manifest(const char *src, const char *dest);

/* Preprocesses the manifest at `source` into `c_path` and compiles that into
 * `so_path`. Each is rewritten only when it changes, so repeated commands keep
 * the shared object and skip the compile. What the compiler says goes to `log`,
 * or to stderr when it is NULL. */
Result loader_build(
	Arena *a, const char *source, const char *c_path, const char *so_path, const char *log
);

// Builds and opens the same manifest generation. Close with loader_close.
Result loader_build_open(
	Arena *a, const char *source, const char *c_path, const char *so_path, const char *log,
	void **out_handle, Project **out_project
);

// Loads a compiled manifest beside any already loaded; close with loader_close.
Result loader_open(const char *path, void **out_handle, Project **out_project);
void   loader_close(void *handle);

Result load_manifest(const char *path);

// Builds and opens the project. A project without Tests gets a default Test covering
// `<project_dir>/tests/*.c` and depending on every target.
Result load_project(
	Arena *a, const char *source, const char *c_path, const char *so_path, const char *project_dir
);

void unload_manifest(void);
