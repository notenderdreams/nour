#pragma once

#include "arena.h"
#include "events.h"
#include "nour.h"
#include "types.h"

// Where `nour add` writes; project.nour includes it.
#define ADD_FILE "dependency.nour"

typedef struct {
	const char		  *repo; // `owner/name` on GitHub, or any url git can fetch
	const char		  *rev; // NULL: the newest version tag, else the default branch
	const char *const *exports; // which Libraries; none picks the only one
	usize			   export_count;
} AddRequest;

typedef struct {
	const char	*rev;
	const char **added; // Libraries now declared, by the names to use in .deps
	usize		 added_count;
	const char **present; // those asked for that were declared before
	usize		 present_count;
} AddReport;

/* Declares imports of `req` in <project_dir>/dependency.nour and includes that
 * from project.nour, unless they are declared already. `proj` is the loaded
 * manifest. A manifest that would not compile is left as it was. What `out`
 * holds lives in `a`. */
Result add_dependency(
	Arena *a, Project *proj, const char *project_dir, const AddRequest *req,
	const BuildEvents *events, AddReport *out
);
