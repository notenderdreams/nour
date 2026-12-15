#include "recipes.h"
#include "cache_internal.h"
#include "error.h"
#include "fs.h"
#include "gits.h"
#include "hash.h"
#include "proc.h"
#include "str.h"
#include "utils.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static Result check_fields(const Library *lib)
{
	const Recipe *r = lib->recipe;
	if (!lib->from) {
		return Err(ERR_RECIPE_NO_FROM, lib->name);
	}
	const char *clash = NULL;
	if (lib->sources && lib->sources[0]) {
		clash = ".sources";
	} else if (lib->mods && lib->mods[0]) {
		clash = ".mods";
	} else if (lib->includes && lib->includes[0]) {
		clash = ".includes";
	} else if (lib->import) {
		clash = ".import";
	}
	if (clash) {
		return Err(ERR_RECIPE_FIELDS, lib->name, clash);
	}
	(void)r;
	return Ok(NULL);
}

// The commit checked out in `dir`, else the rev the Git names.
static const char *checked_out(Arena *a, const char *dir, const Git *g)
{
	char *head = NULL;
	Result r = fs_read_file(a, rnstr_path(a, dir, ".git", "HEAD", NULL), &head);
	result_free(&r);
	StrView sv = sv_trim(sv_fromc(r.ok ? head : ""));
	return sv_empty(sv) || sv_starts(sv, SV("ref:")) ? g->rev : rnstr_sv_dup(a, sv);
}

static const char *cache_key(Arena *a, const BuildEnv *env, const Library *lib, const char *commit)
{
	Hasher h;
	hasher_init(&h);
	hasher_feed_str(&h, "commit", commit);
	hasher_feed_str(&h, "lib", lib->recipe->lib);
	for (const char **o = lib->recipe->options; o && *o; ++o) {
		hasher_feed_str(&h, "option", *o);
	}
	hasher_feed_str(&h, "type", lib->type == SHARED ? "shared" : "static");
	hasher_feed_str(&h, "profile", env->profile);
	hasher_feed_str(&h, "cc", env->cc);
	hasher_feed_str(&h, "compiler", env->compiler_id);
	hasher_feed_str(&h, "toolchain", env->toolchain ? env->toolchain : "");
	if (env->tc) {
		const Toolchain *t = env->tc;
		hasher_feed_str(&h, "tc.cc", t->cc ? t->cc : "");
		hasher_feed_str(&h, "tc.ar", t->ar ? t->ar : "");
		hasher_feed_str(&h, "tc.target", t->target ? t->target : "");
		hasher_feed_str(&h, "tc.sysroot", t->sysroot ? t->sysroot : "");
		for (const char **f = t->cflags; f && *f; ++f) {
			hasher_feed_str(&h, "tc.cflag", *f);
		}
		for (const char **f = t->ldflags; f && *f; ++f) {
			hasher_feed_str(&h, "tc.ldflag", *f);
		}
	}
	return hasher_hex(a, &h);
}

// `s` as a CMake quoted argument.
static void put_string(FILE *f, const char *s)
{
	fputc('"', f);
	for (; *s; ++s) {
		if (*s == '"' || *s == '\\') {
			fputc('\\', f);
		}
		fputc(*s, f);
	}
	fputc('"', f);
}

static void put_words(FILE *f, const char **words)
{
	fputc('"', f);
	for (const char **w = words; w && *w; ++w) {
		fprintf(f, "%s%s", w == words ? "" : " ", *w);
	}
	fputc('"', f);
}

// CMake asks for the target machine in a file: what Nour knows of the Toolchain.
static Result write_toolchain_file(Arena *a, const BuildEnv *env, const char *path)
{
	const Toolchain *t = env->tc;
	FILE *f = fopen(path, "w");
	if (!f) {
		return Err(ERR_FILE_OPEN, path, strerror(errno));
	}
	defer(fclose, f);

	const char *sys = env->os == OS_LINUX	? "Linux" :
					  env->os == OS_MACOS	? "Darwin" :
					  env->os == OS_WINDOWS ? "Windows" :
											  NULL;
	if (sys) {
		fprintf(f, "set(CMAKE_SYSTEM_NAME %s)\n", sys);
	}
	fputs("set(CMAKE_C_COMPILER ", f);
	put_string(f, env->cc);
	fputs(")\n", f);
	if (t && t->ar) {
		fputs("set(CMAKE_AR ", f);
		put_string(f, t->ar);
		fputs(")\n", f);
	}
	if (t && t->target) {
		fputs("set(CMAKE_C_COMPILER_TARGET ", f);
		put_string(f, t->target);
		fputs(")\n", f);
	}
	if (t && t->sysroot) {
		fputs("set(CMAKE_SYSROOT ", f);
		put_string(f, rnstr_path(a, env->project_dir, t->sysroot, NULL));
		fputs(")\n", f);
	}
	if (t && t->cflags && t->cflags[0]) {
		fputs("set(CMAKE_C_FLAGS_INIT ", f);
		put_words(f, t->cflags);
		fputs(")\n", f);
	}
	if (t && t->ldflags && t->ldflags[0]) {
		fputs("set(CMAKE_EXE_LINKER_FLAGS_INIT ", f);
		put_words(f, t->ldflags);
		fputs(")\nset(CMAKE_SHARED_LINKER_FLAGS_INIT ", f);
		put_words(f, t->ldflags);
		fputs(")\n", f);
	}
	return Ok(NULL);
}

// Runs `argv` with its output in `log`; a failure is the step's name and what it printed.
static Result
run_step(Arena *a, const char *lib, const char *step, const char *const *argv, const char *log)
{
	ProcSpec spec = {.argv = argv, .out_path = log};
	i32 pid = 0, done = 0;
	ProcExit exit = {0};
	Try(proc_spawn(&spec, &pid));
	Try(proc_wait(pid, &done, &exit));
	if (!exit.signaled && exit.code == 0) {
		return Ok(NULL);
	}
	char *text = NULL;
	Result r = fs_read_file(a, log, &text);
	result_free(&r);
	return Err(ERR_RECIPE_STEP, lib, step, r.ok ? text : "(no output)");
}

static Result
build_cmake(Arena *a, const BuildEnv *env, const Library *lib, const char *src, const char *key_dir)
{
	const Recipe *rec = lib->recipe;
	const char *cmake = fs_find_program(a, "cmake");
	if (!cmake) {
		return Err(ERR_RECIPE_NO_CMAKE, lib->name);
	}

	const char *build = rnstr_path(a, key_dir, "build", NULL);
	const char *out = rnstr_path(a, key_dir, "out", NULL);
	const char *log = rnstr_path(a, key_dir, "log", NULL);
	Try(fs_create_dir(build));

	usize num_opts = 0;
	for (const char **o = rec->options; o && *o; ++o) {
		num_opts++;
	}
	const char **cfg = arena_alloc(a, (num_opts + 16) * sizeof(*cfg));
	usize n = 0;
	cfg[n++] = cmake;
	cfg[n++] = "-S";
	cfg[n++] = src;
	cfg[n++] = "-B";
	cfg[n++] = build;
	cfg[n++] = rnstr_sprintf(a, "-DCMAKE_INSTALL_PREFIX=%s", out);
	cfg[n++] = strcmp(env->profile, "release") == 0 ? "-DCMAKE_BUILD_TYPE=Release" :
															  "-DCMAKE_BUILD_TYPE=Debug";
	cfg[n++] = lib->type == SHARED ? "-DBUILD_SHARED_LIBS=ON" : "-DBUILD_SHARED_LIBS=OFF";
	if (env->tc) {
		const char *file = rnstr_path(a, key_dir, "toolchain.cmake", NULL);
		Try(write_toolchain_file(a, env, file));
		cfg[n++] = rnstr_sprintf(a, "-DCMAKE_TOOLCHAIN_FILE=%s", file);
	} else {
		cfg[n++] = rnstr_sprintf(a, "-DCMAKE_C_COMPILER=%s", env->cc);
	}
	// Last, so the user's options override Nour's.
	for (const char **o = rec->options; o && *o; ++o) {
		cfg[n++] = *o;
	}
	cfg[n] = NULL;
	Try(run_step(a, lib->name, "configure", cfg, log));

	const char *jobs = rnstr_sprintf(a, "%u", build_job_count());
	const char *compile[] = {cmake, "--build", build, "--parallel", jobs, NULL};
	Try(run_step(a, lib->name, "build", compile, log));

	const char *install[] = {cmake, "--install", build, NULL};
	return run_step(a, lib->name, "install", install, log);
}

static bool is_library_file(const char *name)
{
	return strncmp(name, "lib", 3) == 0 &&
		   (strstr(name, ".a") || strstr(name, ".so") || strstr(name, ".dylib"));
}

// The file `lib` stands for in the install, or an error listing what is there.
static Result find_file(Arena *a, const Library *lib, const char *out, const char **found)
{
	const char *dirs[] = {"lib", "lib64"};
	const char *want[3];
	usize num = 0;
	if (lib->type == SHARED) {
		want[num++] = rnstr_sprintf(a, "lib%s.dylib", lib->recipe->lib);
		want[num++] = rnstr_sprintf(a, "lib%s.so", lib->recipe->lib);
	} else {
		want[num++] = rnstr_sprintf(a, "lib%s.a", lib->recipe->lib);
	}

	strbuf_open(a);
	bool any = false;
	for (usize d = 0; d < 2; ++d) {
		const char *dir = rnstr_path(a, out, dirs[d], NULL);
		for (usize w = 0; w < num; ++w) {
			const char *file = rnstr_path(a, dir, want[w], NULL);
			if (fs_file_exists(file)) {
				strbuf_finish(a);
				*found = file;
				return Ok(NULL);
			}
		}
		const char **names = NULL;
		usize count = 0;
		Result r = fs_list_dir(a, dir, &names, &count);
		result_free(&r);
		for (usize i = 0; r.ok && i < count; ++i) {
			if (is_library_file(names[i])) {
				strbuf_printf(a, "%s%s/%s", any ? ", " : "", dirs[d], names[i]);
				any = true;
			}
		}
	}
	const char *listing = strbuf_finish(a);
	return Err(ERR_RECIPE_NO_LIB, lib->name, lib->recipe->lib, any ? listing : "no libraries");
}

// Tells gc this build still uses `key`, so it keeps that install.
static Result record_live(Arena *a, const BuildEnv *env, const Library *lib, const char *key)
{
	const char *dir = rnstr_path(a, env->project_dir, CMAKE_DIR, CMAKE_LIVE_DIR, NULL);
	Try(fs_create_dir(dir));
	char *name = rnstr_sprintf(a, "%s.%s", env->key, lib->name);
	for (char *c = name; *c; ++c) {
		*c = (*c == '/') ? '+' : *c;
	}
	return fs_write_file_atomic(a, rnstr_path(a, dir, name, NULL), key);
}

static Result resolve_one(Arena *a, const BuildEnv *env, Library *lib)
{
	Try(check_fields(lib));
	const Git *g = lib->from;

	const char *src = rnstr_path(a, env->project_dir, gits_dir(a, g->name), NULL);
	const char *key = cache_key(a, env, lib, checked_out(a, src, g));
	const char *key_dir = rnstr_path(a, env->project_dir, CMAKE_DIR, key, NULL);
	const char *done = rnstr_path(a, key_dir, "done", NULL);

	if (!fs_file_exists(done)) {
		// A run that never finished left a half-installed tree: start over.
		if (fs_dir_exists(key_dir)) {
			Try(fs_remove_dir(key_dir));
		}
		Try(fs_create_dir(key_dir));
		Try(build_cmake(a, env, lib, src, key_dir));
	}

	const char *out = rnstr_path(a, key_dir, "out", NULL);
	// Relative to the project, like every other path, so the rest of the build is unchanged.
	const char *out_rel = rnstr_path(a, CMAKE_DIR, key, "out", NULL);
	const char *file = NULL;
	Try(find_file(a, lib, out, &file));
	file = rnstr_path(a, out_rel, file + strlen(out) + 1, NULL);
	// Written once the file is known to be there, so a wrong name never looks built.
	if (!fs_file_exists(done)) {
		Try(fs_write_file(done, ""));
	}

	const char **includes = arena_alloc(a, 2 * sizeof(*includes));
	includes[0] = rnstr_path(a, out_rel, "include", NULL);
	includes[1] = NULL;
	Try(record_live(a, env, lib, key));
	lib->path = file;
	lib->public_includes = includes;
	return Ok(NULL);
}

Result recipes_resolve(Arena *a, const BuildEnv *env, Target **targets, usize count)
{
	for (usize i = 0; i < count; ++i) {
		if (targets[i]->kind != T_LIBRARY || !((Library *)targets[i])->recipe) {
			continue;
		}
		Try(resolve_one(a, env, (Library *)targets[i]));
	}
	return Ok(NULL);
}
