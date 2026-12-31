#include "deps.h"
#include "arena.h"
#include "error.h"
#include "fs.h"
#include "proc.h"
#include "utils.h"

#include <stdlib.h>
#include <string.h>

/* Safety valve for pathological graphs; recursion is bounded above by graph
 * depth, so this also bounds stack usage cleanly with a diagnostic. */
#define DEP_MAX_DEPTH 4096

typedef struct DepNode DepNode;

struct DepNode {
	Target	 *target;
	DepNode **deps;
	usize	  dep_count;
	enum {
		DEP_STATE_UNVISITED = 0,
		DEP_STATE_VISITING,
		DEP_STATE_VISITED,
	} state;
};

typedef struct {
	DepNode **nodes;
	usize	  count;
} DepGraph;

static void **get_target_deps(const Target *t)
{
	if (!t)
		return NULL;
	if (t->kind == T_EXECUTABLE) {
		return ((Executable *)t)->deps;
	} else if (t->kind == T_LIBRARY) {
		return ((Library *)t)->deps;
	}
	return NULL;
}

static DepNode *find_node(const DepGraph *graph, const Target *target)
{
	if (!target)
		return NULL;
	for (usize i = 0; i < graph->count; ++i) {
		if (graph->nodes[i]->target == target) {
			return graph->nodes[i];
		}
		if (graph->nodes[i]->target->name && target->name &&
			strcmp(graph->nodes[i]->target->name, target->name) == 0) {
			return graph->nodes[i];
		}
	}
	return NULL;
}

typedef struct {
	void **items;
	usize  count;
	usize  cap;
} TargetList;

static void append_target(Arena *a, TargetList *list, void *target)
{
	if (list->count + 1 >= list->cap) {
		list->cap = list->cap ? list->cap * 2 : 16;
		void **items = arena_alloc(a, list->cap * sizeof(*items));
		if (list->count) {
			memcpy(items, list->items, list->count * sizeof(*items));
		}
		list->items = items;
	}
	list->items[list->count++] = target;
	list->items[list->count] = NULL;
}

static void add_libraries(Arena *a, TargetList *list, void **deps)
{
	for (; deps && *deps; ++deps) {
		if (((Target *)*deps)->kind != T_LIBRARY)
			continue;
		usize i = 0;
		while (i < list->count && list->items[i] != *deps)
			++i;
		if (i == list->count)
			append_target(a, list, *deps);
	}
}

void **deps_targets(Arena *a, const Project *proj, void **tests)
{
	TargetList list = {0};
	// Keep explicit duplicates for validation. Only dependency edges are deduplicated.
	for (void **t = proj->targets; t && *t; ++t)
		append_target(a, &list, *t);
	for (; tests && *tests; ++tests) {
		const Test *test = *tests;
		if (test->kind == T_TEST)
			add_libraries(a, &list, test->deps);
	}

	// Walk the growing list iteratively so cycles reach dfs_sort for diagnostics.
	for (usize i = 0; i < list.count; ++i)
		add_libraries(a, &list, get_target_deps(list.items[i]));
	return list.items;
}

static Result build_graph(const Project *proj, const Test *test, Arena *a, DepGraph *out_graph)
{
	void **targets = deps_targets(a, proj, (void *[]){(void *)test, NULL});
	usize total_targets = 0;
	while (targets && targets[total_targets])
		total_targets++;

	out_graph->count = total_targets;
	out_graph->nodes = arena_alloc(a, total_targets * sizeof(DepNode *));

	// First pass: create all DepNode entries
	for (usize i = 0; i < total_targets; ++i) {
		DepNode *node = arena_alloc(a, sizeof(DepNode));
		node->target = targets[i];
		node->deps = NULL;
		node->dep_count = 0;
		node->state = DEP_STATE_UNVISITED;
		out_graph->nodes[i] = node;
	}

	// Validate names: required for lookup by name and must be unique.
	for (usize i = 0; i < total_targets; ++i) {
		const char *ni = out_graph->nodes[i]->target->name;
		if (!ni)
			return Err(ERR_TARGET_UNNAMED, i);
		if (out_graph->nodes[i]->target->kind == T_TEST)
			return Err(ERR_TEST_IN_TARGETS, ni);
		for (usize j = i + 1; j < total_targets; ++j) {
			const char *nj = out_graph->nodes[j]->target->name;
			if (nj && strcmp(ni, nj) == 0) {
				return Err(ERR_DUPLICATE_TARGET, ni);
			}
		}
	}

	// Second pass: connect dependencies
	for (usize i = 0; i < total_targets; ++i) {
		DepNode *node = out_graph->nodes[i];
		void **raw_deps = get_target_deps(node->target);
		if (!raw_deps)
			continue;

		usize n_deps = 0;
		while (raw_deps[n_deps])
			n_deps++;

		node->dep_count = n_deps;
		node->deps = arena_alloc(a, n_deps * sizeof(DepNode *));

		for (usize j = 0; j < n_deps; ++j) {
			Target	*dep_t = (Target *)raw_deps[j];
			DepNode *dep_node = find_node(out_graph, dep_t);
			if (!dep_node) {
				const char *dep_name = (dep_t && dep_t->name) ? dep_t->name : "unknown";
				return Err(ERR_INVALID_DEP, node->target->name, dep_name, dep_name);
			}
			node->deps[j] = dep_node;
		}
	}

	return Ok(NULL);
}

typedef struct {
	DepNode **stack;
	usize	  len;
	usize	  cap;
} VisitStack;

static Result
dfs_sort(DepNode *node, VisitStack *vstack, Target **order, usize *order_len, usize depth, Arena *a)
{
	if (depth > DEP_MAX_DEPTH) {
		return Err(ERR_DEP_DEPTH, (int)DEP_MAX_DEPTH, node->target->name);
	}

	if (node->state == DEP_STATE_VISITED) {
		return Ok(NULL);
	}

	if (node->state == DEP_STATE_VISITING) {
		// Circular dependency detected!
		usize start_idx = 0;
		for (usize i = 0; i < vstack->len; ++i) {
			if (vstack->stack[i] == node) {
				start_idx = i;
				break;
			}
		}

		strbuf_open(a);
		for (usize i = start_idx; i < vstack->len; ++i) {
			strbuf_printf(a, "%s -> ", vstack->stack[i]->target->name);
		}
		strbuf_printf(a, "%s", node->target->name);
		const char *cycle_path = strbuf_finish(a);

		return Err(ERR_CIRCULAR_DEP, cycle_path);
	}

	node->state = DEP_STATE_VISITING;
	vstack->stack[vstack->len++] = node;

	for (usize i = 0; i < node->dep_count; ++i) {
		Try(dfs_sort(node->deps[i], vstack, order, order_len, depth + 1, a));
	}

	vstack->len--;
	node->state = DEP_STATE_VISITED;
	order[(*order_len)++] = node->target;

	return Ok(NULL);
}

// The same depth limit as module source collection, which a cycle would otherwise defeat.
static bool mods_have_sources(Module *const *mods, usize depth)
{
	if (!mods || depth > 16) {
		return false;
	}
	for (usize i = 0; mods[i]; ++i) {
		if ((mods[i]->sources && mods[i]->sources[0]) ||
			mods_have_sources(mods[i]->mods, depth + 1)) {
			return true;
		}
	}
	return false;
}

bool deps_header_only(const Library *lib)
{
	return !lib->path && (!lib->sources || !lib->sources[0]) && !mods_have_sources(lib->mods, 0);
}

Result deps_resolve(const Project *proj, const char *target_name, Arena *a, DepPlan *out_plan)
{
	DepGraph graph = {0};
	Try(build_graph(proj, NULL, a, &graph));

	Target **order = arena_alloc(a, graph.count * sizeof(Target *));
	usize order_len = 0;

	DepNode **stack_mem = arena_alloc(a, (graph.count + 1) * sizeof(DepNode *));
	VisitStack vstack = {.stack = stack_mem, .len = 0, .cap = graph.count + 1};

	if (target_name && target_name[0]) {
		DepNode *root = NULL;
		for (usize i = 0; i < graph.count; ++i) {
			if (graph.nodes[i]->target->name &&
				strcmp(graph.nodes[i]->target->name, target_name) == 0) {
				root = graph.nodes[i];
				break;
			}
		}
		if (!root) {
			return Err(ERR_TARGET_NOT_FOUND, target_name, proj->name);
		}

		Try(dfs_sort(root, &vstack, order, &order_len, 1, a));
	} else {
		for (usize i = 0; i < graph.count; ++i) {
			if (graph.nodes[i]->state == DEP_STATE_UNVISITED) {
				Try(dfs_sort(graph.nodes[i], &vstack, order, &order_len, 1, a));
			}
		}
	}

	out_plan->targets = order;
	out_plan->count = order_len;
	return Ok(NULL);
}

Result deps_resolve_test(const Project *proj, const Test *test, Arena *a, DepPlan *out_plan)
{
	if (test->kind != T_TEST) {
		return Err(ERR_NOT_A_TEST, test->name ? test->name : "unnamed");
	}

	if (!test->name) {
		return Err(ERR_TARGET_UNNAMED, (usize)0);
	}

	DepGraph graph = {0};
	Try(build_graph(proj, test, a, &graph));

	// Names pick output and generated-header directories, so a Test shares a
	// name with no target and no other Test.
	if (find_node(&graph, (const Target *)test)) {
		return Err(ERR_DUPLICATE_TARGET, test->name);
	}
	for (void **t = proj->tests; t && *t; ++t) {
		const Target *other = *t;
		if (other != (const Target *)test && other->name && strcmp(other->name, test->name) == 0) {
			return Err(ERR_DUPLICATE_TARGET, test->name);
		}
	}

	Target **order = arena_alloc(a, (graph.count + 1) * sizeof(Target *));
	usize order_len = 0;
	DepNode **stack_mem = arena_alloc(a, (graph.count + 1) * sizeof(DepNode *));
	VisitStack vstack = {.stack = stack_mem, .len = 0, .cap = graph.count + 1};

	// A Test is never a dependency, so it stays outside the graph: only its
	// deps are sorted, and a cycle cannot pass through it.
	for (void **d = test->deps; d && *d; ++d) {
		Target	*dep_t = *d;
		DepNode *dep_node = find_node(&graph, dep_t);
		if (!dep_node) {
			const char *dep_name = (dep_t && dep_t->name) ? dep_t->name : "unknown";
			return Err(ERR_INVALID_DEP, test->name, dep_name, dep_name);
		}
		Try(dfs_sort(dep_node, &vstack, order, &order_len, 1, a));
	}

	out_plan->targets = order;
	out_plan->count = order_len;
	return Ok(NULL);
}

/* An Executable a Test depends on directly: the Test compiles its code, so it
 * also takes the private includes and defines that code needs. */
static bool is_tested_exe(const Target *consumer, const Target *t)
{
	if (consumer->kind != T_TEST || t->kind != T_EXECUTABLE)
		return false;
	for (void **d = ((const Test *)consumer)->deps; d && *d; ++d) {
		if (*d == t)
			return true;
	}
	return false;
}

static bool str_list_contains(const char **list, usize count, const char *val)
{
	if (!val)
		return false;
	for (usize i = 0; i < count; ++i) {
		if (!list[i])
			continue;
		if (strcmp(list[i], val) == 0)
			return true;
	}
	return false;
}

static bool lib_list_contains(const Library **list, usize count, const Library *lib)
{
	if (!lib)
		return false;
	for (usize i = 0; i < count; ++i) {
		if (!list[i])
			continue;
		if (list[i] == lib || (list[i]->name && lib->name && strcmp(list[i]->name, lib->name) == 0))
			return true;
	}
	return false;
}

// `.so.1`, `.so.1.2.3`: digits between the dots.
static bool is_so_version(StrView v)
{
	if (v.len == 0 || v.data[0] == '.' || v.data[v.len - 1] == '.')
		return false;
	for (usize i = 0; i < v.len; ++i) {
		char c = v.data[i];
		if (!(c >= '0' && c <= '9') && !(c == '.' && v.data[i - 1] != '.'))
			return false;
	}
	return true;
}

LibLink deps_lib_link(const Library *lib)
{
	if (deps_header_only(lib)) {
		return LIB_LINK_NONE; // builds nothing, so there is nothing to link
	}
	if (!lib->path) {
		switch (lib->type) {
		case STATIC:
			return LIB_LINK_STATIC;
		case SHARED:
			return LIB_LINK_SHARED;
		default:
			return LIB_LINK_NONE;
		}
	}

	StrView name = sv_fromc(path_basename(lib->path));
	if (sv_ends(name, SV(".a")) || sv_ends(name, SV(".lib"))) {
		return LIB_LINK_STATIC;
	}
	if (sv_ends(name, SV(".so")) || sv_ends(name, SV(".dylib"))) {
		return LIB_LINK_SHARED;
	}
	for (usize i = 0; i + 4 < name.len; ++i) {
		if (memcmp(name.data + i, ".so.", 4) == 0 &&
			is_so_version(sv_sub(name, i + 4, name.len - i - 4))) {
			return LIB_LINK_SHARED;
		}
	}
	return LIB_LINK_NONE;
}

static void add_unique(const char **list, usize *count, const char **items)
{
	for (const char **it = items; it && *it; ++it) {
		if (!str_list_contains(list, *count, *it)) {
			list[(*count)++] = *it;
		}
	}
}

/* Appends linker words, leaving out only a repeated -l or -L, which stands alone.
 * A word of a pair, such as -framework or -Xlinker, repeats and must stay. */
static void add_ldflags(const char **list, usize *count, const char **words)
{
	for (const char **it = words; it && *it; ++it) {
		const char *w = *it;
		bool alone = w[0] == '-' && (w[1] == 'l' || w[1] == 'L') && w[2];
		if (!alone || !str_list_contains(list, *count, w)) {
			list[(*count)++] = w;
		}
	}
}

static usize count_cstr_list(const char **list)
{
	usize n = 0;
	if (list) {
		for (usize i = 0; list[i]; ++i)
			++n;
	}
	return n;
}

Result deps_collect_transitive(
	const Project *proj, const Target *target, Arena *a, DepTransitive *out_trans
) {
	memset(out_trans, 0, sizeof(*out_trans));
	if (!target)
		return Ok(NULL);

	// Resolve target's full sub-graph
	DepPlan sub_plan = {0};
	if (target->kind == T_TEST) {
		Try(deps_resolve_test(proj, (const Test *)target, a, &sub_plan));
	} else if (target->kind == T_LIBRARY) {
		// A library may be reachable only through a Test.
		Project sub = {.name = proj->name, .targets = (void *[]){(void *)target, NULL}};
		Try(deps_resolve(&sub, NULL, a, &sub_plan));
	} else {
		Try(deps_resolve(proj, target->name, a, &sub_plan));
	}

	// Pass 1: count exact upper bounds (no dedup, so these never under-size).
	usize inc_cap = 0, def_cap = 0, ld_cap = 0, st_cap = 0, sh_cap = 0, exe_cap = 0, sys_cap = 0;
	for (usize idx = sub_plan.count; idx > 0; --idx) {
		Target *t = sub_plan.targets[idx - 1];
		if (t == target)
			continue; // Do not collect own public flags as transitive flags

		if (t->kind == T_LIBRARY) {
			const Library *lib = (const Library *)t;
			inc_cap += count_cstr_list(lib->public_includes);
			def_cap += count_cstr_list(lib->public_defines);
			ld_cap += count_cstr_list(lib->ldflags);
			sys_cap += count_cstr_list(lib->system);
			LibLink link = deps_lib_link(lib);
			if (link == LIB_LINK_STATIC)
				st_cap++;
			else if (link == LIB_LINK_SHARED)
				sh_cap++;
		} else if (t->kind == T_EXECUTABLE) {
			const Executable *exe = (const Executable *)t;
			ld_cap += count_cstr_list(exe->ldflags);
			if (is_tested_exe(target, t)) {
				inc_cap += count_cstr_list(exe->includes);
				def_cap += count_cstr_list(exe->defines);
				sys_cap += count_cstr_list(exe->system);
				exe_cap++;
			}
		}
	}

	out_trans->public_includes = arena_alloc(a, (inc_cap ? inc_cap : 1) * sizeof(const char *));
	out_trans->public_defines = arena_alloc(a, (def_cap ? def_cap : 1) * sizeof(const char *));
	out_trans->static_libs = arena_alloc(a, (st_cap ? st_cap : 1) * sizeof(const Library *));
	out_trans->shared_libs = arena_alloc(a, (sh_cap ? sh_cap : 1) * sizeof(const Library *));
	out_trans->ldflags = arena_alloc(a, (ld_cap ? ld_cap : 1) * sizeof(const char *));
	out_trans->tested_exes = arena_alloc(a, (exe_cap ? exe_cap : 1) * sizeof(const Executable *));
	out_trans->system = arena_alloc(a, (sys_cap ? sys_cap : 1) * sizeof(const char *));

	// Pass 2: collect includes, defines, ldflags, and libraries in reverse
	// topological order (dependents before dependencies).
	for (usize idx = sub_plan.count; idx > 0; --idx) {
		Target *t = sub_plan.targets[idx - 1];
		if (t == target)
			continue; // Do not collect own public flags as transitive flags

		if (t->kind == T_LIBRARY) {
			const Library *lib = (const Library *)t;
			if (lib->public_includes) {
				for (const char **inc = lib->public_includes; *inc; ++inc) {
					if (!str_list_contains(
							out_trans->public_includes, out_trans->num_includes, *inc
						)) {
						out_trans->public_includes[out_trans->num_includes++] = *inc;
					}
				}
			}
			if (lib->public_defines) {
				for (const char **d = lib->public_defines; *d; ++d) {
					if (!str_list_contains(out_trans->public_defines, out_trans->num_defines, *d)) {
						out_trans->public_defines[out_trans->num_defines++] = *d;
					}
				}
			}
			add_ldflags(out_trans->ldflags, &out_trans->num_ldflags, lib->ldflags);
			add_unique(out_trans->system, &out_trans->num_system, lib->system);
			LibLink link = deps_lib_link(lib);
			if (link == LIB_LINK_STATIC) {
				if (!lib_list_contains(out_trans->static_libs, out_trans->num_static_libs, lib)) {
					out_trans->static_libs[out_trans->num_static_libs++] = lib;
				}
			} else if (link == LIB_LINK_SHARED) {
				if (!lib_list_contains(out_trans->shared_libs, out_trans->num_shared_libs, lib)) {
					out_trans->shared_libs[out_trans->num_shared_libs++] = lib;
				}
			}
		} else if (t->kind == T_EXECUTABLE) {
			const Executable *exe = (const Executable *)t;
			add_ldflags(out_trans->ldflags, &out_trans->num_ldflags, exe->ldflags);
			if (is_tested_exe(target, t)) {
				add_unique(out_trans->public_includes, &out_trans->num_includes, exe->includes);
				add_unique(out_trans->public_defines, &out_trans->num_defines, exe->defines);
				add_unique(out_trans->system, &out_trans->num_system, exe->system);
				out_trans->tested_exes[out_trans->num_tested_exes++] = exe;
			}
		}
	}

	return Ok(NULL);
}

/* ─── System libraries ─── */

// pkg-config escapes its output for a shell (`-I/My\ Libs`, `-DNAME=\"x\"`), so
// it is split as a shell would: backslash escapes, single and double quotes.
const char **deps_split_words(Arena *a, const char *text)
{
	// Each word takes at least one byte of text and its end one more, so these
	// bound the words and the bytes they need.
	usize len = strlen(text);
	const char **words = arena_alloc(a, (len / 2 + 2) * sizeof(*words));
	char *buf = arena_alloc(a, len + 1);
	usize n = 0;

	for (const char *p = text;;) {
		p += strspn(p, " \t\r\n");
		if (!*p) {
			break;
		}
		words[n++] = buf;
		char quote = 0;
		for (; *p && (quote || !strchr(" \t\r\n", *p)); ++p) {
			if (quote == '\'') {
				if (*p == '\'') {
					quote = 0;
				} else {
					*buf++ = *p;
				}
			} else if (*p == '\\' && p[1] && (!quote || strchr("\"\\$`", p[1]))) {
				*buf++ = *++p;
			} else if (quote && *p == quote) {
				quote = 0;
			} else if (!quote && (*p == '\'' || *p == '"')) {
				quote = *p;
			} else {
				*buf++ = *p;
			}
		}
		*buf++ = '\0';
	}
	words[n] = NULL;
	return words;
}

static char *read_and_remove(Arena *a, const char *path)
{
	char *text = NULL;
	Result r = fs_read_file(a, path, &text);
	result_free(&r);
	r = fs_remove_file(path);
	result_free(&r);
	return text ? text : rnstr_dup(a, "");
}

// One pkg-config call: `flag` is --cflags or --libs.
static Result pkg_config(
	SystemLibs *libs, const char *target, const char *module, const char *flag, const char ***out
) {
	Arena *a = libs->arena;
	const char *env_program = getenv("PKG_CONFIG");
	const char *name = (env_program && env_program[0]) ? env_program : "pkg-config";
	// Cross setups put arguments in PKG_CONFIG, such as "pkgconf --define-prefix".
	const char **command = deps_split_words(a, name);
	const char	*program = command[0] ? fs_find_program(a, command[0]) : NULL;
	if (!program) {
		return Err(ERR_PKG_CONFIG_START, name, module, target);
	}

	usize n = count_cstr_list(command);
	const char **argv = arena_alloc(a, (n + 3) * sizeof(*argv));
	argv[0] = program;
	for (usize i = 1; i < n; ++i) {
		argv[i] = command[i];
	}
	argv[n] = flag;
	argv[n + 1] = module;
	argv[n + 2] = NULL;

	Try(fs_create_dir(libs->work_dir));
	// A sysroot makes pkg-config answer from the target's copies, unless the
	// user pointed it somewhere already.
	const char *env[3] = {NULL, NULL, NULL};
	if (libs->sysroot) {
		usize k = 0;
		if (!getenv("PKG_CONFIG_SYSROOT_DIR")) {
			env[k++] = rnstr_sprintf(a, "PKG_CONFIG_SYSROOT_DIR=%s", libs->sysroot);
		}
		if (!getenv("PKG_CONFIG_LIBDIR")) {
			env[k++] = rnstr_sprintf(
				a, "PKG_CONFIG_LIBDIR=%s/usr/lib/pkgconfig:%s/usr/share/pkgconfig", libs->sysroot,
				libs->sysroot
			);
		}
	}
	ProcSpec spec = {
		.argv	  = argv,
		.env	  = env[0] ? env : NULL,
		.out_path = fs_temp_path(a, rnstr_path(a, libs->work_dir, "pkg-config.out", NULL)),
		.err_path = fs_temp_path(a, rnstr_path(a, libs->work_dir, "pkg-config.err", NULL)),
	};
	i32 pid = 0;
	ProcExit exit = {0};
	Try(proc_spawn(&spec, &pid));
	Try(proc_wait(pid, &pid, &exit));
	char *text = read_and_remove(a, spec.out_path);
	char *err = read_and_remove(a, spec.err_path);

	if (exit.signaled) {
		return Err(
			ERR_SYSTEM_LIB, module, target, rnstr_sprintf(a, "killed by signal %d", exit.signal)
		);
	}
	if (exit.code == 127) {
		return Err(ERR_PKG_CONFIG_START, name, module, target);
	}
	if (exit.code != 0) {
		err[strcspn(err, "\n")] = '\0';
		if (!err[0]) {
			err = rnstr_sprintf(a, "exited with status %d", exit.code);
		}
		return Err(ERR_SYSTEM_LIB, module, target, err);
	}
	*out = deps_split_words(a, text);
	return Ok(NULL);
}

Result
deps_system_lib(SystemLibs *libs, const char *target, const char *module, const SystemLib **out)
{
	for (usize i = 0; i < libs->count; ++i) {
		if (strcmp(libs->items[i].module, module) == 0) {
			*out = &libs->items[i];
			return Ok(NULL);
		}
	}

	SystemLib lib = {.module = rnstr_dup(libs->arena, module)};
	Try(pkg_config(libs, target, module, "--cflags", &lib.cflags));
	Try(pkg_config(libs, target, module, "--libs", &lib.libs));

	if (libs->count == libs->cap) {
		usize cap = libs->cap ? libs->cap * 2 : 8;
		SystemLib *items = arena_alloc(libs->arena, cap * sizeof(*items));
		if (!items) {
			return Err(ERR_OUT_OF_MEMORY, (int)(cap * sizeof(*items)));
		}
		if (libs->count) {
			memcpy(items, libs->items, libs->count * sizeof(*items));
		}
		libs->items = items;
		libs->cap = cap;
	}
	libs->items[libs->count] = lib;
	*out					 = &libs->items[libs->count++];
	return Ok(NULL);
}
