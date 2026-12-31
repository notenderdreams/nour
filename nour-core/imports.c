#include "imports.h"
#include "arena.h"
#include "error.h"
#include "fs.h"
#include "gits.h"
#include "loader.h"
#include "utils.h"

#include <string.h>

// Imports that only lead to each other; past this many it is a loop.
#define MAX_ALIASES 64

// A repository checked out for this manifest. There is one per url.
typedef struct Repo Repo;

struct Repo {
	Repo	   *next;
	const char *url; // normalized
	const char *rev; // as asked for
	const char *name; // its nour.lock name: "foo", or "foo/zlib"
	const char *asker; // who first asked for it, for a rev conflict
	const char *own; // the name of the user's Git for it, or NULL
	const char *dir; // the checkout, relative to the project
	Project	   *proj; // its manifest, once something is imported from it
	void	   *handle;
};

// Which of our Libraries stands for one declared in a repository's manifest.
typedef struct Binding Binding;

struct Binding {
	Binding		  *next;
	const Library *theirs;
	Library		  *ours;
	bool		   declared; // `ours` is an import() in the user's manifest
	bool		   filled;
};

typedef struct {
	Arena			   arena;
	Project			  *root;
	const char		  *project_dir;
	const BuildEvents *events;
	Repo			  *repos;
	Binding			  *bindings;
	Library			 **added; // Libraries not yet in root->targets
	usize			   added_count;
	usize			   added_cap;
} Imports;

// One per loaded manifest, so a build inside a build sees what the outer one added.
static Imports state;

void imports_release(void)
{
	for (Repo *r = state.repos; r; r = r->next) {
		loader_close(r->handle);
	}
	if (state.root) {
		arena_destroy(&state.arena);
	}
	state = (Imports){0};
}

static bool is_library(const void *t)
{
	return ((const Target *)t)->kind == T_LIBRARY;
}

static bool listed(void *const *list, const void *item)
{
	for (; list && *list; ++list) {
		if (*list == item) {
			return true;
		}
	}
	return false;
}

Result imports_check_exports(const Project *proj)
{
	for (void **e = proj->exports; e && *e; ++e) {
		if (!is_library(*e) || !listed(proj->targets, *e)) {
			return Err(ERR_EXPORT_INVALID, proj->name, ((const Target *)*e)->name);
		}
	}
	return Ok(NULL);
}

static Binding *find_binding(const Library *theirs)
{
	for (Binding *b = state.bindings; b; b = b->next) {
		if (b->theirs == theirs) {
			return b;
		}
	}
	return NULL;
}

static Binding *bind(const Library *theirs, Library *ours, bool declared)
{
	Binding *b = arena_alloc(&state.arena, sizeof(*b));
	*b = (Binding){.next = state.bindings, .theirs = theirs, .ours = ours, .declared = declared};
	state.bindings = b;
	return b;
}

void imports_list_targets(Arena *a, Project *proj)
{
	usize n = 0, imports = 0;
	while (proj->targets && proj->targets[n]) {
		n++;
	}
	for (Library **l = proj->libraries; l && *l; ++l) {
		imports += (*l)->import && !listed(proj->targets, *l);
	}
	if (!imports) {
		return;
	}
	void **targets = arena_alloc(a, (n + imports + 1) * sizeof(*targets));
	if (n) {
		memcpy(targets, proj->targets, n * sizeof(*targets));
	}
	for (Library **l = proj->libraries; *l; ++l) {
		if ((*l)->import && !listed(proj->targets, *l)) {
			targets[n++] = *l;
		}
	}
	targets[n] = NULL;
	proj->targets = targets;
}

// An import() Library of the user's that is still to be filled.
static bool is_pending(const Library *lib)
{
	return lib->import && lib->from;
}

static Result check_no_fields(const Library *lib)
{
	if (lib->type != STATIC || lib->path || lib->sources || lib->includes || lib->mods ||
		lib->public_includes || lib->defines || lib->public_defines || lib->std || lib->warnings ||
		lib->cflags || lib->ldflags || lib->system || lib->deps || lib->before || lib->after) {
		return Err(ERR_IMPORT_FIELDS, lib->name, lib->name);
	}
	return Ok(NULL);
}

/* The Git of the user's manifest for `url`, or NULL. Their own choice of rev
 * settles what the repositories they use ask for, so they may make only one. */
static Result user_git(const char *url, const Git **out)
{
	arena_scratch(a, 1024);
	*out = NULL;
	for (Git **g = state.root->gits; g && *g; ++g) {
		if (strcmp(gits_url_key(&a, (*g)->url), url) != 0) {
			continue;
		}
		if (*out && strcmp((*out)->rev ? (*out)->rev : "", (*g)->rev ? (*g)->rev : "") != 0) {
			return Err(ERR_IMPORT_TWO_GITS, (*out)->name, (*g)->name, url);
		}
		*out = *g;
	}
	return Ok(NULL);
}

/* The line nour.lock already has for `url` at `rev` on some repository's
 * behalf, so one shared by several keeps one pin whichever of them asks first. */
static Result shared_pin(const char *url, const char *rev, const GitLockEntry **out)
{
	Arena *a = &state.arena;
	*out		= NULL;
	char *text = NULL;
	Result read = fs_read_file(a, rnstr_path(a, state.project_dir, "nour.lock", NULL), &text);
	result_free(&read); // no lock yet
	GitLock *lock = arena_alloc(a, sizeof(*lock));
	*lock		  = (GitLock){0};
	Try(gits_lock_parse(a, read.ok ? text : "", lock));
	for (usize i = 0; i < lock->count && !*out; ++i) {
		const GitLockEntry *e = &lock->items[i];
		if (strchr(e->name, '/') && strcmp(e->rev, rev) == 0 &&
			strcmp(gits_url_key(a, e->url), url) == 0) {
			*out = e;
		}
	}
	return Ok(NULL);
}

/* The checkout of `g`, which `from`'s manifest declares; the user's own when
 * `from` is NULL. */
static Result repo_for(const Repo *from, const Git *g, Repo **out)
{
	Arena *a = &state.arena;
	const char *url = gits_url_key(a, g->url);
	if (from) {
		const Git *own = NULL;
		Try(user_git(url, &own));
		if (own) {
			const char *line = rnstr_sprintf(a, "%s/%s", from->name, g->name);
			Try(gits_forget(a, state.root, state.project_dir, line));
			g = own;
			from = NULL;
		}
	}
	const char *rev = g->rev ? g->rev : "";
	const char *asker = from ? rnstr_sprintf(a, "Git '%s'", from->name) :
							   rnstr_sprintf(a, "your Git '%s'", g->name);

	for (Repo *r = state.repos; r; r = r->next) {
		if (strcmp(r->url, url) != 0) {
			continue;
		}
		if (strcmp(r->rev, rev) != 0) {
			if (!from && r->own) {
				return Err(ERR_IMPORT_TWO_GITS, r->own, g->name, url);
			}
			return Err(ERR_IMPORT_REV, url, r->asker, r->rev, asker, rev, g->name, g->url, r->rev);
		}
		*out = r;
		return Ok(NULL);
	}

	Git git = *g;
	if (from) {
		git.name = rnstr_sprintf(a, "%s/%s", from->name, g->name);
		const GitLockEntry *pin = NULL;
		Try(shared_pin(url, rev, &pin));
		if (pin) {
			git.name = pin->name;
			git.url = pin->url; // as locked, or the pin would look stale
		}
	}
	Repo *r = arena_alloc(a, sizeof(*r));
	*r		= (Repo){
			 .url	= url,
			 .rev	= rnstr_dup(a, rev),
			 .name	= rnstr_dup(a, git.name),
			 .asker = asker,
			 .own	= from ? NULL : rnstr_dup(a, g->name),
	 };
	Try(gits_checkout(a, state.root, state.project_dir, &git, r->name, state.events, &r->dir));
	r->next = state.repos;
	state.repos = r;
	*out		= r;
	return Ok(NULL);
}

// What `r` offers: its .exports, or else its targets, of which only Libraries count.
static void **export_list(const Repo *r)
{
	return r->proj->exports ? r->proj->exports : r->proj->targets;
}

// The Library `r` exports as `name`, or NULL.
static Library *find_export(const Repo *r, const char *name)
{
	for (void **list = export_list(r); list && *list; ++list) {
		if (is_library(*list) && strcmp(((Target *)*list)->name, name) == 0) {
			return *list;
		}
	}
	return NULL;
}

static const char *export_names(const Repo *r)
{
	strbuf_open(&state.arena);
	bool any = false;
	for (void **list = export_list(r); list && *list; ++list) {
		if (is_library(*list)) {
			strbuf_printf(&state.arena, "%s%s", any ? ", " : "", ((Target *)*list)->name);
			any = true;
		}
	}
	const char *names = strbuf_finish(&state.arena);
	return any ? names : "none";
}

static Result
find_origin(const Repo *from, const Git *git, const char *name, Repo **out_repo, Library **out);

/* Every import() of the user's that names an export of `r` stands for it from
 * now on, so what depends on that export uses the user's Library, not a copy. */
static Result bind_declared(Repo *r)
{
	arena_scratch(a, 1024);
	for (void **t = state.root->targets; t && *t; ++t) {
		Library *lib = *t;
		if (!is_library(lib) || !is_pending(lib) || !lib->from->rev ||
			strcmp(lib->from->rev, r->rev) != 0 ||
			strcmp(gits_url_key(&a, lib->from->url), r->url) != 0) {
			continue;
		}
		Library *theirs = find_export(r, lib->import);
		// A missing export is reported when something needs it.
		if (!theirs) {
			continue;
		}
		Repo *origin = r;
		if (is_pending(theirs)) {
			Try(find_origin(r, theirs->from, theirs->import, &origin, &theirs));
		}
		const Binding *b = find_binding(theirs);
		if (b && b->ours != lib) {
			return Err(ERR_IMPORT_TWICE, b->ours->name, lib->name, theirs->name, origin->name);
		}
		if (!b) {
			bind(theirs, lib, true);
		}
	}
	return Ok(NULL);
}

// Compiles and loads the manifest of `r`, once.
static Result load_repo(Repo *r)
{
	if (r->proj) {
		return Ok(NULL);
	}
	Arena *a = &state.arena;
	const char *source = rnstr_path(a, r->dir, "project.nour", NULL);
	if (!fs_file_exists(source)) {
		return Err(ERR_IMPORT_NO_MANIFEST, r->name);
	}
	// Beside the checkout, not in it: a fetch replaces the checkout whole.
	const char *base = rnstr_path(a, ".nour", "imports", NULL);
	const char *dir = rnstr_path(a, base, path_basename(r->dir), NULL);
	Try(fs_create_dir(base));
	Try(fs_create_dir(dir));
	const char *so = rnstr_path(a, dir, "manifest" MANIFEST_EXT, NULL);
	// What its compiler says goes through the caller, which may be drawing.
	const char *log = rnstr_path(a, dir, "manifest.log", NULL);
	Result built = loader_build(a, source, rnstr_path(a, dir, "manifest.c", NULL), so, log);
	char *said = NULL;
	Result read = fs_read_file(a, log, &said);
	result_free(&read); // nothing was compiled
	Result removed = fs_remove_file(log);
	result_free(&removed);
	if (said && said[0]) {
		if (state.events && state.events->compiler_output) {
			state.events->compiler_output(said);
		} else {
			fputs(said, stderr);
		}
	}
	Try(built);
	Try(loader_open(so, &r->handle, &r->proj));
	imports_list_targets(a, r->proj);
	Try(imports_check_exports(r->proj));
	Try(gits_prune(a, state.root, state.project_dir, r->name, r->proj->gits));
	return bind_declared(r);
}

/* The Library an import of `name` from `git` comes down to, following exports
 * that are imports themselves. */
static Result
find_origin(const Repo *from, const Git *git, const char *name, Repo **out_repo, Library **out)
{
	for (usize i = 0; i < MAX_ALIASES; ++i) {
		Repo *r = NULL;
		Try(repo_for(from, git, &r));
		Try(load_repo(r));
		Library *lib = find_export(r, name);
		if (!lib) {
			return Err(ERR_IMPORT_UNKNOWN, r->name, name, export_names(r));
		}
		if (!is_pending(lib)) {
			*out_repo = r;
			*out	  = lib;
			return Ok(NULL);
		}
		from = r;
		git = lib->from;
		name = lib->import;
	}
	return Err(ERR_CIRCULAR_DEP, name);
}

static Module **copy_modules(const char *base, Module **mods, usize depth)
{
	if (!mods || depth > 16) {
		return NULL;
	}
	Arena *a = &state.arena;
	usize n = 0;
	while (mods[n]) {
		n++;
	}
	Module **out = arena_alloc(a, (n + 1) * sizeof(*out));
	for (usize i = 0; i < n; ++i) {
		out[i] = arena_alloc(a, sizeof(Module));
		*out[i]			 = *mods[i];
		out[i]->sources = gits_rebase_all(a, base, mods[i]->sources);
		out[i]->includes = gits_rebase_all(a, base, mods[i]->includes);
		out[i]->mods = copy_modules(base, mods[i]->mods, depth + 1);
	}
	out[n] = NULL;
	return out;
}

static void add_target(Library *lib)
{
	if (state.added_count == state.added_cap) {
		state.added_cap = state.added_cap ? state.added_cap * 2 : 8;
		Library **grown = arena_alloc(&state.arena, state.added_cap * sizeof(*grown));
		if (state.added_count) {
			memcpy(grown, state.added, state.added_count * sizeof(*grown));
		}
		state.added = grown;
	}
	state.added[state.added_count++] = lib;
}

/* Makes our Library for `theirs`, declared in `r`'s manifest, and for all it
 * depends on. `*out` is the user's own when they import it by name. */
static Result fill(Repo *r, const Library *theirs, Library **out)
{
	Arena	*a = &state.arena;
	Binding *b = find_binding(theirs);
	if (!b) {
		Library *ours = arena_alloc(a, sizeof(*ours));
		char	*name = rnstr_sprintf(a, "%s_%s", r->name, theirs->name);
		for (char *p = name; *p; ++p) {
			if (*p == '/') {
				*p = '_';
			}
		}
		*ours = (Library){.kind = T_LIBRARY, .name = name};
		add_target(ours);
		b = bind(theirs, ours, false);
	}
	*out = b->ours;
	if (b->filled) {
		return Ok(NULL); // also ends a cycle, which planning then reports
	}
	b->filled = true;

	if ((theirs->before && theirs->before[0]) || (theirs->after && theirs->after[0])) {
		return Err(ERR_IMPORT_ACTIONS, theirs->name, r->name);
	}

	const char *base = r->dir;
	if (theirs->from) { // sources it fetches for itself
		if (theirs->mods && theirs->mods[0]) {
			return Err(ERR_GIT_FROM_MODS, theirs->name);
		}
		Repo *sources = NULL;
		Try(repo_for(r, theirs->from, &sources));
		base = sources->dir;
	}

	Library lib = *theirs;
	lib.name = b->ours->name;
	lib.import = b->ours->import; // still marks the user's as an import
	lib.from = NULL;
	lib.sources = gits_rebase_all(a, base, theirs->sources);
	lib.includes = gits_rebase_all(a, base, theirs->includes);
	lib.public_includes = gits_rebase_all(a, base, theirs->public_includes);
	lib.path = theirs->path ? gits_rebase(a, base, theirs->path) : NULL;
	lib.mods = copy_modules(base, theirs->mods, 0);
	// "" asks for the compiler's default, not the user's Project.std.
	lib.warnings = theirs->warnings ? theirs->warnings : r->proj->warnings;
	lib.std = theirs->std ? theirs->std : r->proj->std ? r->proj->std : "";
	lib.package = r->proj;
	lib.package_target = theirs->name;

	usize n = 0;
	while (theirs->deps && theirs->deps[n]) {
		n++;
	}
	void **deps = n ? arena_alloc(a, (n + 1) * sizeof(*deps)) : NULL;
	for (usize i = 0; i < n; ++i) {
		const Library *dep = theirs->deps[i];
		if (!is_library(dep)) {
			return Err(ERR_IMPORT_NOT_LIBRARY, theirs->name, r->name, ((const Target *)dep)->name);
		}
		Repo	*dep_repo = r;
		Library *origin = theirs->deps[i];
		if (is_pending(dep)) {
			Try(find_origin(r, dep->from, dep->import, &dep_repo, &origin));
		}
		Library *ours = NULL;
		Try(fill(dep_repo, origin, &ours));
		deps[i] = ours;
	}
	if (n) {
		deps[n] = NULL;
	}
	lib.deps = deps;
	*b->ours = lib;
	return Ok(NULL);
}

typedef struct {
	const void **items;
	usize		 count;
	usize		 cap;
} Seen;

static bool visit(Arena *a, Seen *seen, const void *t)
{
	for (usize i = 0; i < seen->count; ++i) {
		if (seen->items[i] == t) {
			return false;
		}
	}
	if (seen->count == seen->cap) {
		seen->cap = seen->cap ? seen->cap * 2 : 32;
		const void **grown = arena_alloc(a, seen->cap * sizeof(*grown));
		if (seen->count) {
			memcpy(grown, seen->items, seen->count * sizeof(*grown));
		}
		seen->items = grown;
	}
	seen->items[seen->count++] = t;
	return true;
}

// `t` and all it depends on into `seen`, the pending imports among them into `found`.
static void find_reached(Arena *a, const Target *t, Seen *seen, Seen *found)
{
	if (!t || !visit(a, seen, t)) {
		return;
	}
	void **deps = NULL;
	if (t->kind == T_EXECUTABLE) {
		deps = ((const Executable *)t)->deps;
	} else if (t->kind == T_TEST) {
		deps = ((const Test *)t)->deps;
	} else if (t->kind == T_LIBRARY) {
		const Library *lib = (const Library *)t;
		if (is_pending(lib)) {
			visit(a, found, lib);
		}
		deps = lib->deps;
	}
	for (; deps && *deps; ++deps) {
		find_reached(a, *deps, seen, found);
	}
}

// Appends the Libraries that came along to the Project's targets.
static void publish_added(void)
{
	if (!state.added_count) {
		return;
	}
	usize n = 0;
	while (state.root->targets && state.root->targets[n]) {
		n++;
	}
	void **targets = arena_alloc(&state.arena, (n + state.added_count + 1) * sizeof(*targets));
	if (n) {
		memcpy(targets, state.root->targets, n * sizeof(*targets));
	}
	memcpy(targets + n, state.added, state.added_count * sizeof(*targets));
	targets[n + state.added_count] = NULL;
	state.root->targets = targets;
	state.added_count = 0;
}

static const char *record_path(Arena *a, const char *project_dir, const char *name)
{
	// '-' is in no Git's name, so this never meets a repository's directory.
	const char *file = rnstr_sprintf(a, "%s-brought", name);
	return rnstr_path(a, project_dir, ".nour", "imports", file, NULL);
}

const char *imports_brought(Arena *a, const char *project_dir, const char *name)
{
	char *text = NULL;
	Result read = fs_read_file(a, record_path(a, project_dir, name), &text);
	result_free(&read); // never resolved
	return read.ok ? text : "";
}

// Writes down what came with each import of the user's that has been filled.
static Result record_brought(void)
{
	for (const Binding *b = state.bindings; b; b = b->next) {
		if (!b->declared || !b->filled) {
			continue;
		}
		arena_scratch(a, 4096);
		Seen seen = {0}, found = {0};
		find_reached(&a, (const Target *)b->ours, &seen, &found);
		strbuf_open(&a);
		for (usize i = 0; i < seen.count; ++i) {
			if (seen.items[i] != b->ours) {
				strbuf_printf(&a, "%s\n", ((const Target *)seen.items[i])->name);
			}
		}
		const char *text = strbuf_finish(&a);
		const char *path = record_path(&a, state.project_dir, b->ours->name);
		Try(fs_write_if_changed(&a, path, text));
	}
	return Ok(NULL);
}

Result imports_exports(
	Arena *a, Project *proj, const char *project_dir, const Git *g, const BuildEvents *events,
	const char ***out
) {
	*out = NULL;
	imports_release();
	state = (Imports){.arena = arena_new(0), .root = proj};
	state.project_dir = rnstr_dup(&state.arena, project_dir);
	state.events = events;

	Repo *r = NULL;
	Try(repo_for(NULL, g, &r));
	if (!fs_file_exists(rnstr_path(&state.arena, r->dir, "project.nour", NULL))) {
		return Ok(NULL);
	}
	Try(load_repo(r));
	usize n = 0;
	for (void **list = export_list(r); list && *list; ++list) {
		n++;
	}
	const char **names = arena_alloc(a, (n + 1) * sizeof(*names));
	n = 0;
	for (void **list = export_list(r); list && *list; ++list) {
		if (is_library(*list)) {
			names[n++] = rnstr_dup(a, ((const Target *)*list)->name);
		}
	}
	names[n] = NULL;
	*out	 = names;
	return Ok(NULL);
}

Result imports_resolve(
	Project *proj, const char *project_dir, Target *const *roots, usize count,
	const BuildEvents *events
) {
	Try(imports_check_exports(proj));
	arena_scratch(a, 4096);
	Seen seen = {0}, found = {0};
	for (usize i = 0; i < count; ++i) {
		find_reached(&a, roots[i], &seen, &found);
	}
	if (!found.count) {
		return Ok(NULL);
	}
	if (state.root != proj) {
		imports_release();
		state = (Imports){.arena = arena_new(0), .root = proj};
	}
	state.project_dir = rnstr_dup(&state.arena, project_dir);
	state.events = events;

	// Everything these roots fetch, so even a plain `.from` shows as waiting.
	const Git **wanted = arena_alloc(&a, seen.count * sizeof(*wanted));
	usize num_wanted = 0;
	for (usize i = 0; i < seen.count; ++i) {
		const Library *lib = seen.items[i];
		if (((const Target *)lib)->kind == T_LIBRARY && lib->from) {
			wanted[num_wanted++] = lib->from;
		}
	}
	gits_queue(state.project_dir, wanted, num_wanted, events);

	// All origins first, so each Library the user names is bound before any is filled.
	Repo	**repos = arena_alloc(&a, found.count * sizeof(*repos));
	Library **origins = arena_alloc(&a, found.count * sizeof(*origins));
	for (usize i = 0; i < found.count; ++i) {
		Library *lib = (Library *)found.items[i];
		Try(check_no_fields(lib));
		Try(find_origin(NULL, lib->from, lib->import, &repos[i], &origins[i]));
		const Binding *b = find_binding(origins[i]);
		if (!b) {
			bind(origins[i], lib, true);
		} else if (b->ours != lib) {
			return Err(
				ERR_IMPORT_TWICE, b->ours->name, lib->name, origins[i]->name, repos[i]->name
			);
		}
	}
	for (usize i = 0; i < found.count; ++i) {
		Library *ours = NULL;
		Try(fill(repos[i], origins[i], &ours));
	}
	publish_added();
	return record_brought();
}
