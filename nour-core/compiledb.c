#include "build_internal.h"
#include "arena.h"
#include "fs.h"
#include "imports.h"
#include "utils.h"

#include <string.h>

static const char *json_escape(Arena *a, const char *s)
{
	strbuf_open(a);
	for (; *s; ++s) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') {
			strbuf_printf(a, "\\%c", c);
		} else if (c < 0x20) {
			strbuf_printf(a, "\\u%04x", c);
		} else {
			strbuf_printf(a, "%c", c);
		}
	}
	return strbuf_finish(a);
}

static const char *
compile_entries_path(Arena *a, const char *project_dir, const char *profile, const char *target)
{
	return rnstr_path(
		a, build_config_include_dir(a, project_dir, profile, target), "compile_entries.json", NULL
	);
}

// Merges every target's entries into <project>/compile_commands.json, for
// editors and clangd. Each target keeps its own entries, so building one
// target never drops the others'. Targets not built yet under this profile
// are absent until they are.
static Result write_compile_database(Arena *a, const Project *proj, const BuildEnv *env)
{
	StrList names = {0};
	void **lists[] = {deps_targets(a, proj, proj->tests), proj->tests};
	for (usize l = 0; l < 2; ++l) {
		for (void **t = lists[l]; t && *t; ++t) {
			Try(build_strlist_push(a, &names, ((const Target *)*t)->name));
		}
	}
	// What came with an import is among the targets only in a run that reaches it.
	for (void **t = proj->targets; t && *t; ++t) {
		const Library *lib = *t;
		if (lib->kind != T_LIBRARY || !lib->import) {
			continue;
		}
		StrView rest = sv_fromc(imports_brought(a, env->project_dir, lib->name));
		while (!sv_empty(rest)) {
			StrView line;
			sv_split(rest, '\n', &line, &rest);
			const char *name = rnstr_sv_dup(a, line);
			if (name[0] && !build_strlist_contains(&names, name)) {
				Try(build_strlist_push(a, &names, name));
			}
		}
	}

	const char **parts = arena_alloc(a, (names.count ? names.count : 1) * sizeof(*parts));
	usize n = 0;
	for (usize i = 0; i < names.count; ++i) {
		const char *path = compile_entries_path(a, env->project_dir, env->profile, names.items[i]);
		char *entries = NULL;
		Result read = fs_read_file(a, path, &entries);
		result_free(&read); // not built yet
		if (read.ok && entries[0]) {
			parts[n++] = entries;
		}
	}

	strbuf_open(a);
	strbuf_printf(a, "[\n");
	for (usize i = 0; i < n; ++i) {
		strbuf_printf(a, "%s%s", i ? ",\n" : "", parts[i]);
	}
	strbuf_printf(a, "\n]\n");
	const char *content = strbuf_finish(a);
	return fs_write_if_changed(
		a, rnstr_path(a, env->project_dir, "compile_commands.json", NULL), content
	);
}

// Saves how each source of a target compiles, then refreshes the database.
Result compiledb_record(
	const Project *proj, const BuildEnv *env, const CacheScope *scope, const char *flags,
	const StrList *srcs
) {
	const char *target = scope->target;
	arena_scratch(a, 16 * 1024);

	const char **entries = arena_alloc(&a, (srcs->count ? srcs->count : 1) * sizeof(*entries));
	const char	*dir = json_escape(&a, env->project_dir);
	for (usize i = 0; i < srcs->count; ++i) {
		const char *src = srcs->items[i];
		const char *command = rnstr_sprintf(
			&a, "%s -c %s%s%s", env->cc, sh_quote(&a, src), cache_standard_flag(&a, scope, src),
			flags
		);
		entries[i] = rnstr_sprintf(
			&a, "  {\"directory\": \"%s\", \"file\": \"%s\", \"command\": \"%s\"}", dir,
			json_escape(&a, src), json_escape(&a, command)
		);
	}

	strbuf_open(&a);
	for (usize i = 0; i < srcs->count; ++i) {
		strbuf_printf(&a, "%s%s", i ? ",\n" : "", entries[i]);
	}
	const char *content = strbuf_finish(&a);

	const char *path = compile_entries_path(&a, env->project_dir, env->profile, target);
	Try(fs_write_if_changed(&a, path, content));
	// The name it had before: in an `-I` folder, where clangd took it for a database.
	Try(fs_remove_file(rnstr_path(
		&a, build_config_include_dir(&a, env->project_dir, env->profile, target),
		"compile_commands.json", NULL
	)));
	return write_compile_database(&a, proj, env);
}
