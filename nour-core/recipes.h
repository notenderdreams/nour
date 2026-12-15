#pragma once

#include "arena.h"
#include "build_internal.h"
#include "types.h"

/* `Library x = cmake(git, "file", ...)` carries a Recipe: an external build of
 * its Git. Resolving runs it, or finds it already built, and points the
 * Library's `.path` and `.public_includes` at the install, so the rest of the
 * build sees an ordinary prebuilt Library. Only the recipes of `targets` run,
 * after their Gits are checked out.
 *
 * Run inside `env->project_dir`. The new paths live in `a`; a Library whose
 * paths gits_prepare saved gets them back from gits_restore. Running again for
 * the same Library is cheap: the install is kept under .nour/cmake/<key>. */
Result recipes_resolve(Arena *a, const BuildEnv *env, Target **targets, usize count);
