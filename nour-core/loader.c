#include "loader.h"
#include "nour.h"
#include "arena.h"
#include "fs.h"
#include "imports.h"
#include "parser.h"
#include "toolchain.h"
#include "utils.h"

#include <dlfcn.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *g_loader_handle = NULL;
static Arena g_loader_arena; // what loading added to the manifest, while g_loader_handle is set

typedef Project *(*NourGetProjectFn)(void);

// What the compiler says goes to `log`, or to our stderr when it is NULL.
static Result compile_to(const char *cc, const char *src, const char *dest, const char *log)
{
	arena_scratch(a, 512);
#ifdef __APPLE__
	/* macOS ships a `cc` that fails until the Command Line Tools are installed. Its
	 * words are held back until we know whether that is why, so the message about
	 * the tools can replace them instead of following them. */
	const char *held = log ? NULL : rnstr_sprintf(&a, "%s.log", dest);
	const char *sink = log ? log : held;
#else
	const char *sink = log;
#endif

	// Not sh_quote'd: NOUR_CC may carry arguments, such as `zig cc`. It is the user's own
	// environment, so there is nothing to defend against.
	const char *cmd =
		rnstr_sprintf(&a, "%s -shared -fPIC %s -o %s", cc, sh_quote(&a, src), sh_quote(&a, dest));

	if (sink) {
		cmd = rnstr_sprintf(&a, "%s 2>%s", cmd, sh_quote(&a, sink));
	}

	i32 ret = system(cmd);
#ifdef __APPLE__
	if (held) {
		char *said = NULL;
		Result read = fs_read_file(&a, held, &said);
		result_free(&read);
		Result removed = fs_remove_file(held);
		result_free(&removed);
		held = ret && said ? said : NULL;
	}
#endif
	if (ret) {
#ifdef __APPLE__
		if (system("xcode-select -p >/dev/null 2>&1") != 0) {
			if (log) {
				Result cleared = fs_write_file(log, "");
				result_free(&cleared);
			}
			return Err(ERR_HOST_CC_BROKEN, host_cc_hint(&a));
		}
		if (held) {
			fputs(held, stderr);
		}
#endif
		return Err(ERR_COMPILE_FAIL, src);
	}
	return Ok(NULL);
}

Result compile_manifest(const char *src, const char *dest)
{
	arena_scratch(a, 512);
	const char *cc = NULL;
	Try(host_cc(&a, &cc));
	return compile_to(cc, src, dest, NULL);
}

Result
loader_build(Arena *a, const char *source, const char *c_path, const char *so_path, const char *log)
{
	/* First, so a machine without a compiler stops every command here, even one
	 * whose manifest is already compiled: the build after it needs one too. */
	const char *cc = NULL;
	Try(host_cc(a, &cc));

	char *generated = NULL;
	Try(preprocess_file(source, &generated));
	defer(free, generated);

	char *existing = NULL;
	Result read = fs_read_file(a, c_path, &existing);
	result_free(&read); // a missing file is simply written
	bool changed = !read.ok || strcmp(existing, generated) != 0;
	if (changed) {
		Try(fs_write_file_atomic(a, c_path, generated));
	}
	if (changed || !fs_is_up_to_date(so_path, c_path)) {
		Try(compile_to(cc, c_path, so_path, log));
	}
	return Ok(NULL);
}

Result loader_open(const char *path, void **out_handle, Project **out_project)
{
	// Local: manifests declare the same names, and none may see another's.
	void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	if (!handle) {
		return Err(ERR_DLOPEN, dlerror());
	}

	NourGetProjectFn get_project = (NourGetProjectFn)dlsym(handle, "nour_get_project");
	if (!get_project) {
		Result r = Err(ERR_DLSYM, dlerror());
		dlclose(handle);
		return r;
	}

	Project *project = get_project();
	if (!project) {
		dlclose(handle);
		return Err(ERR_NULL_PROJECT);
	}

	*out_handle	 = handle;
	*out_project = project;
	return Ok(NULL);
}

void loader_close(void *handle)
{
	if (handle) {
		dlclose(handle);
	}
}

Result load_manifest(const char *path)
{
	unload_manifest();
	Project *project = NULL;
	Try(loader_open(path, &g_loader_handle, &project));
	g_loader_arena = arena_new(0);
	imports_list_targets(&g_loader_arena, project);
	return Ok(project);
}

// The Test a project gets when it declares none and `tests/` holds C files.
static void add_default_test(Project *proj, const char *project_dir)
{
	if (proj->tests && proj->tests[0]) {
		return;
	}
	Arena *a = &g_loader_arena;
	const char **found = NULL;
	usize count = 0;
	const char	*pattern = rnstr_path(a, fs_glob_escape(a, project_dir), "tests", "*.c", NULL);
	Result r = fs_glob(a, pattern, &found, &count);
	result_free(&r); // no tests/ folder: no default Test
	if (!r.ok || !count) {
		return;
	}
	const char **sources = arena_alloc(a, 2 * sizeof(*sources));
	sources[0] = "tests/*.c";
	sources[1] = NULL;
	Test *test = arena_alloc(a, sizeof(*test));
	*test				 = (Test){
					   .kind	= T_TEST,
					   .name	= "tests",
					   .sources = sources,
					   .deps	= proj->targets, // an Executable gives its sources, without its main
	   };
	void **tests = arena_alloc(a, 2 * sizeof(*tests));
	tests[0] = test;
	tests[1] = NULL;
	proj->tests = tests;
}

Result load_project(const char *path, const char *project_dir)
{
	Project *proj = Unwrap(load_manifest(path));
	add_default_test(proj, project_dir);
	return Ok(proj);
}

void unload_manifest(void)
{
	imports_release(); // they hang off the manifest being unloaded
	if (g_loader_handle) {
		arena_destroy(&g_loader_arena);
	}
	loader_close(g_loader_handle);
	g_loader_handle = NULL;
}
