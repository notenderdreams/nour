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
	const char *cmd =
		rnstr_sprintf(&a, "%s -shared -fPIC %s -o %s", cc, sh_quote(&a, src), sh_quote(&a, dest));

	if (log) {
		cmd = rnstr_sprintf(&a, "%s 2>%s", cmd, sh_quote(&a, log));
	}

	i32 ret = system(cmd);
	if (ret) {
#ifdef __APPLE__
		// macOS ships a `cc` that fails until the Command Line Tools are installed.
		if (system("xcode-select -p >/dev/null 2>&1") != 0) {
			return Err(ERR_HOST_CC_BROKEN);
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

void unload_manifest(void)
{
	imports_release(); // they hang off the manifest being unloaded
	if (g_loader_handle) {
		arena_destroy(&g_loader_arena);
	}
	loader_close(g_loader_handle);
	g_loader_handle = NULL;
}
