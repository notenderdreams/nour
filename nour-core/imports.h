#pragma once

#include "arena.h"
#include "events.h"
#include "nour.h"
#include "types.h"

/* `Library name = import(git, "export");` stands for a Library that the Git's
 * own project.nour exports. Resolving turns it into an ordinary Library, so
 * nothing past this point knows about imports. */

/* Resolves each import that `roots` reach: checks its Git out, loads that
 * manifest and fills the Library from the export, with paths into the checkout.
 * What the export depends on is added to `proj->targets`. Run inside
 * `project_dir`. Calling again for the same manifest adds only what is new.
 * Everything added lives until imports_release. */
Result imports_resolve(
	Project *proj, const char *project_dir, Target *const *roots, usize count,
	const BuildEvents *events
);
void imports_release(void);

/* The names of what the repository of `g` exports, in `a`; NULL when it has no
 * project.nour. Checks it out; run inside `project_dir`, then imports_release. */
Result imports_exports(
	Arena *a, Project *proj, const char *project_dir, const Git *g, const BuildEvents *events,
	const char ***out
);

/* The names of the Libraries that came with the import Library `name`, one per
 * line, as last resolved; "" when it never was. Kept on disk for a run that
 * does not reach it, such as a build of another target. */
const char *imports_brought(Arena *a, const char *project_dir, const char *name);

/* Adds each import() the manifest declares to its targets, so none has to be
 * listed. The new list lives in `a`. */
void imports_list_targets(Arena *a, Project *proj);

// Each entry of `.exports` must be a Library in `.targets`.
Result imports_check_exports(const Project *proj);
