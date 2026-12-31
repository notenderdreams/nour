#include "recipes.h"
#include "cache_internal.h"
#include "deps.h"
#include "error.h"
#include "fs.h"
#include "gits.h"
#include "hash.h"
#include "proc.h"
#include "str.h"
#include "utils.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *tool_name(const Recipe *r)
{
	return r->tool == R_VCPKG ? "vcpkg" : "cmake";
}

static Result check_fields(const Library *lib)
{
	const Recipe *r = lib->recipe;
	if (r->tool == R_CMAKE && !lib->from) {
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
	} else if (r->tool == R_VCPKG && lib->from) {
		clash = ".from"; // a package comes from vcpkg, not from a Git
	}
	if (clash) {
		return Err(ERR_RECIPE_FIELDS, lib->name, tool_name(r), clash);
	}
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

// What a Toolchain changes about a build, for a cache key.
static void feed_toolchain(Hasher *h, const BuildEnv *env)
{
	hasher_feed_str(h, "toolchain", env->toolchain ? env->toolchain : "");
	if (!env->tc) {
		return;
	}
	const Toolchain *t = env->tc;
	hasher_feed_str(h, "tc.cc", t->cc ? t->cc : "");
	hasher_feed_str(h, "tc.ar", t->ar ? t->ar : "");
	hasher_feed_str(h, "tc.target", t->target ? t->target : "");
	hasher_feed_str(h, "tc.sysroot", t->sysroot ? t->sysroot : "");
	for (const char **f = t->cflags; f && *f; ++f) {
		hasher_feed_str(h, "tc.cflag", *f);
	}
	for (const char **f = t->ldflags; f && *f; ++f) {
		hasher_feed_str(h, "tc.ldflag", *f);
	}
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
	feed_toolchain(&h, env);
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
	FILE *f = fs_open(path, "w");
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

void recipes_read_progress(const char *output, RecipeStatus *status)
{
	// The last line that opens with a count says where the build is now.
	const char *line = NULL;
	for (const char *p = output; p && *p; ++p) {
		if (*p == '[' && (p == output || p[-1] == '\n')) {
			line = p;
		}
	}
	if (!line) {
		return;
	}
	char *end = NULL;
	long a = strtol(line + 1, &end, 10);
	if (end == line + 1) {
		return;
	}
	if (*end == '%') {
		status->percent = (i32)a;
	} else if (*end == '/') {
		long total = strtol(end + 1, NULL, 10);
		status->percent = total > 0 ? (i32)(a * 100 / total) : -1;
	} else {
		return;
	}

	// "... Building C object CMakeFiles/z.dir/inflate.c.o"
	const char *obj = strstr(line, "object ");
	const char *eol = strpbrk(line, "\r\n");
	if (!obj || (eol && obj > eol)) {
		status->file[0] = '\0';
		return;
	}
	StrView path = sv_trim(sv_fromc(obj + 7));
	if (eol && (usize)(eol - path.data) < path.len) {
		path.len = (usize)(eol - path.data);
	}
	for (usize i = 0; i < path.len; ++i) {
		if (path.data[i] == '/') {
			path.data += i + 1;
			path.len -= i + 1;
			i = (usize)-1;
		}
	}
	if (path.len > 2 && memcmp(path.data + path.len - 2, ".o", 2) == 0) {
		path.len -= 2;
	}
	snprintf(status->file, sizeof(status->file), "%.*s", (int)path.len, path.data);
}

static void report(const BuildEvents *events, RecipeStatus *st, const char *log, f64 began)
{
	if (strcmp(st->step, "build") == 0 && !st->done) {
		arena_scratch(a, 4096);
		char *output = NULL;
		Result r = fs_read_file(&a, log, &output);
		result_free(&r); // not created yet
		recipes_read_progress(output, st);
	}
	st->ms = time_ms() - began;
	events->recipe_step(st);
}

/* Runs `argv` with its output in `log`; a failure is the step's name and what it printed.
 * With `events`, the caller is told how the step goes while it runs. */
static Result run_step(
	Arena *a, const BuildEvents *events, const Recipe *recipe, const char *lib, const char *step,
	const char *const *argv, const char *const *env, const char *log
) {
	bool watch = events && events->recipe_step;
	ProcSpec spec = {.argv = argv, .env = env, .out_path = log};
	i32 pid = 0, done = 0;
	ProcExit exit = {0};
	f64 began = time_ms();
	RecipeStatus st = {.name = lib, .step = step, .percent = -1};
	Try(proc_spawn(&spec, &pid));
	if (!watch) {
		Try(proc_wait(pid, &done, &exit));
	}
	while (watch && !done) {
		Try(proc_check(pid, &done, &exit));
		if (!done) {
			report(events, &st, log, began);
			proc_sleep_ms(80);
		}
	}
	bool ok = !exit.signaled && exit.code == 0;
	if (watch && ok) {
		st.done = true;
		report(events, &st, log, began);
	}
	if (ok) {
		return Ok(NULL);
	}
	char *text = NULL;
	Result r = fs_read_file(a, log, &text);
	result_free(&r);
	return Err(ERR_RECIPE_STEP, lib, tool_name(recipe), step, r.ok ? text : "(no output)");
}

static Result build_cmake(
	Arena *a, const BuildEnv *env, const BuildEvents *events, const Library *lib, const char *src,
	const char *key_dir
) {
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
	Try(run_step(a, events, rec, lib->name, "configure", cfg, NULL, log));

	const char *jobs = rnstr_sprintf(a, "%u", build_job_count());
	const char *compile[] = {cmake, "--build", build, "--parallel", jobs, NULL};
	Try(run_step(a, events, rec, lib->name, "build", compile, NULL, log));

	const char *install[] = {cmake, "--install", build, NULL};
	return run_step(a, events, rec, lib->name, "install", install, NULL, log);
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
static Result
record_live(Arena *a, const BuildEnv *env, const char *base, const Library *lib, const char *key)
{
	const char *dir = rnstr_path(a, env->project_dir, base, CMAKE_LIVE_DIR, NULL);
	Try(fs_create_dir(dir));
	char *name = rnstr_sprintf(a, "%s.%s", env->key, lib->name);
	for (char *c = name; *c; ++c) {
		*c = (*c == '/') ? '+' : *c;
	}
	return fs_write_file_atomic(a, rnstr_path(a, dir, name, NULL), key);
}

/* ─── vcpkg() ─── */

// Stands in for the triplet in a cache key: vcpkg's choice is not known before it installs.
static const char *host_name(void)
{
#if defined(__APPLE__)
#define HOST_OS "macos"
#elif defined(__linux__)
#define HOST_OS "linux"
#else
#define HOST_OS "other"
#endif
#if defined(__aarch64__) || defined(__arm64__)
	return HOST_OS "-arm64";
#else
	return HOST_OS "-x64";
#endif
}

/* The checkout vcpkg's ports come from: its HEAD, and the ref that names. Without a Git
 * checkout (a release archive) the folder stands for itself. */
static const char *vcpkg_checkout(Arena *a, const char *root)
{
	char *head = NULL;
	Result r = fs_read_file(a, rnstr_path(a, root, ".git", "HEAD", NULL), &head);
	result_free(&r);
	if (!r.ok) {
		return "";
	}
	StrView sv = sv_trim(sv_fromc(head));
	if (!sv_starts(sv, SV("ref:"))) {
		return rnstr_sv_dup(a, sv);
	}
	StrView ref = sv_trim(sv_new(sv.data + 4, sv.len - 4));
	char *commit = NULL;
	r = fs_read_file(a, rnstr_path(a, root, ".git", rnstr_sv_dup(a, ref), NULL), &commit);
	result_free(&r);
	return r.ok ? rnstr_sv_dup(a, sv_trim(sv_fromc(commit))) : rnstr_sv_dup(a, sv);
}

/* What decides what vcpkg installs: the package, its features, and the vcpkg it runs, by
 * checkout and by the triplet it will pick, which a Toolchain decides. The profile and
 * compiler never reach vcpkg, so they are not here. */
static const char *vcpkg_key(Arena *a, const BuildEnv *env, const Library *lib, const char *root)
{
	Hasher h;
	hasher_init(&h);
	hasher_feed_str(&h, "vcpkg", lib->recipe->lib);
	for (const char **f = lib->recipe->features; f && *f; ++f) {
		hasher_feed_str(&h, "feature", *f);
	}
	const char *triplet = getenv("VCPKG_DEFAULT_TRIPLET");
	hasher_feed_str(&h, "root", root);
	hasher_feed_str(&h, "checkout", vcpkg_checkout(a, root));
	hasher_feed_str(&h, "triplet", triplet ? triplet : "");
	hasher_feed_str(&h, "host", host_name());
	feed_toolchain(&h, env);
	return hasher_hex(a, &h);
}

// The folder holding vcpkg's `scripts/`: $VCPKG_ROOT, else where the program really lives.
static const char *vcpkg_root(Arena *a, const char *program)
{
	const char *chosen = getenv("VCPKG_ROOT");
	if (chosen && chosen[0]) {
		return chosen;
	}
	const char *real = fs_real_path(a, program);
	const char *slash = strrchr(real, '/');
	return slash ? rnstr_sprintf(a, "%.*s", (int)(slash - real), real) : ".";
}

// vcpkg's name for the CPU in a target triple, or NULL for one it has none for.
static const char *vcpkg_arch(const char *target)
{
	static const struct {
		const char *prefix, *arch;
	} cpus[] = {
		{"x86_64", "x64"},
		{"amd64", "x64"},
		{"aarch64", "arm64"},
		{"arm64", "arm64"},
		{"i386", "x86"},
		{"i486", "x86"},
		{"i586", "x86"},
		{"i686", "x86"},
		{"riscv64", "riscv64"},
		{"riscv32", "riscv32"},
		{"powerpc64le", "ppc64le"},
		{"ppc64le", "ppc64le"},
		{"s390x", "s390x"},
		{"arm", "arm"},
	};
	usize len = strcspn(target, "-");
	for (usize i = 0; i < sizeof(cpus) / sizeof(cpus[0]); ++i) {
		if (strlen(cpus[i].prefix) == len && strncmp(target, cpus[i].prefix, len) == 0) {
			return cpus[i].arch;
		}
	}
	return NULL;
}

/* The triplet vcpkg builds a Toolchain's machine with: a file of its own in `key_dir`, which
 * chainloads the CMake toolchain file Nour writes for cmake(). Static libraries only. */
static Result write_triplet(Arena *a, const BuildEnv *env, const Library *lib, const char *key_dir)
{
	const Toolchain *t = env->tc;
	const char *arch = t->target ? vcpkg_arch(t->target) : NULL;
	const char *sys = env->os == OS_LINUX	  ? "Linux" :
							env->os == OS_MACOS	  ? "Darwin" :
							env->os == OS_WINDOWS ? "MinGW" :
													NULL;
	if (!arch || !sys) {
		return Err(ERR_RECIPE_VCPKG_TOOLCHAIN, lib->name, t->target ? t->target : "(none)");
	}
	const char *file = rnstr_path(a, key_dir, "toolchain.cmake", NULL);
	Try(write_toolchain_file(a, env, file));
	strbuf_open(a);
	strbuf_printf(a, "set(VCPKG_TARGET_ARCHITECTURE %s)\n", arch);
	strbuf_printf(a, "set(VCPKG_CRT_LINKAGE dynamic)\nset(VCPKG_LIBRARY_LINKAGE static)\n");
	strbuf_printf(a, "set(VCPKG_CMAKE_SYSTEM_NAME %s)\n", sys);
	if (env->os == OS_MACOS) {
		strbuf_printf(
			a, "set(VCPKG_OSX_ARCHITECTURES %s)\n", strcmp(arch, "x64") == 0 ? "x86_64" : arch
		);
	}
	strbuf_printf(a, "set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE \"%s\")\n", file);
	const char *text = strbuf_finish(a);
	const char *dir = rnstr_path(a, key_dir, "triplets", NULL);
	Try(fs_create_dir(dir));
	return fs_write_file(rnstr_path(a, dir, "nour.cmake", NULL), text);
}

// Installs the package and what it needs into `key_dir`, and nowhere else.
static Result install_vcpkg(
	Arena *a, const BuildEnv *build, const BuildEvents *events, const Library *lib,
	const char *program, const char *key_dir
) {
	const char *project_dir = build->project_dir;
	const Recipe *rec = lib->recipe;
	strbuf_open(a);
	strbuf_printf(a, "%s", rec->lib);
	for (const char **f = rec->features; f && *f; ++f) {
		strbuf_printf(a, "%s%s", f == rec->features ? "[" : ",", *f);
		if (!f[1]) {
			strbuf_printf(a, "]");
		}
	}
	const char *spec = strbuf_finish(a);

	// Its tools (CMake, Ninja) are downloaded here, hundreds of MB: one folder for every key.
	const char *downloads = rnstr_path(a, project_dir, VCPKG_DIR, "downloads", NULL);
	Try(fs_create_dir(downloads));
	const char *argv[16] = {
		program,
		"install",
		spec,
		"--classic", // a vcpkg.json in this folder or above would turn package arguments into errors
		"--clean-after-build", // only `installed/` is read afterwards
		rnstr_sprintf(a, "--x-install-root=%s/installed", key_dir),
		rnstr_sprintf(a, "--x-buildtrees-root=%s/buildtrees", key_dir),
		rnstr_sprintf(a, "--x-packages-root=%s/packages", key_dir),
		rnstr_sprintf(a, "--downloads-root=%s", downloads),
		"--binarysource=clear", // the default cache is in the home directory
		"--disable-metrics",
	};
	usize n = 11;
	if (build->tc) {
		Try(write_triplet(a, build, lib, key_dir));
		argv[n++] = rnstr_sprintf(a, "--overlay-triplets=%s/triplets", key_dir);
		argv[n++] = "--triplet=nour";
	}
	argv[n] = NULL;
	const char *env[] = {rnstr_sprintf(a, "VCPKG_ROOT=%s", vcpkg_root(a, program)), NULL};
	return run_step(
		a, events, rec, lib->name, "install", argv, env, rnstr_path(a, key_dir, "log", NULL)
	);
}

// The names of the `.pc` files in `dirs`, without the extension; NULL-terminated.
static const char **module_names(Arena *a, const char *const *dirs)
{
	usize cap = 16, n = 0;
	const char **found = arena_alloc(a, cap * sizeof(*found));
	for (; *dirs; ++dirs) {
		const char **names = NULL;
		usize count = 0;
		Result r = fs_list_dir(a, *dirs, &names, &count);
		result_free(&r);
		for (usize i = 0; r.ok && i < count; ++i) {
			usize len = strlen(names[i]);
			if (len > 3 && strcmp(names[i] + len - 3, ".pc") == 0) {
				if (n + 1 == cap) {
					const char **grown = arena_alloc(a, 2 * cap * sizeof(*grown));
					memcpy(grown, found, n * sizeof(*grown));
					found = grown;
					cap *= 2;
				}
				found[n++] = rnstr_sprintf(a, "%.*s", (int)len - 3, names[i]);
			}
		}
	}
	found[n] = NULL;
	return found;
}

// The module names, comma separated, for an error.
static const char *pc_modules(Arena *a, const char *const *dirs)
{
	strbuf_open(a);
	const char **names = module_names(a, dirs);
	for (usize i = 0; names[i]; ++i) {
		strbuf_printf(a, "%s%s", i ? ", " : "", names[i]);
	}
	const char *text = strbuf_finish(a);
	return names[0] ? text : "no modules";
}

/* The module that stands for `package` when the manifest names none. A package is rarely
 * named as its module is: libuv installs `libuv-static`, curl `libcurl`, freetype
 * `freetype2`, libjpeg-turbo `libjpeg`. The exact name wins; else the only module whose name
 * holds the package's or is held by it. NULL when that is not one module. */
static const char *module_for(Arena *a, const char *const *dirs, const char *package)
{
	const char **names = module_names(a, dirs);
	const char	*only = NULL;
	usize like = 0;
	for (usize i = 0; names[i]; ++i) {
		if (strcmp(names[i], package) == 0) {
			return names[i];
		}
		if (strstr(names[i], package) || strstr(package, names[i])) {
			only = names[i];
			like++;
		}
	}
	return like == 1 ? only : NULL;
}

// What pkg-config says of `module` in the install's own `.pc` files, and nobody else's.
static Result read_module(
	Arena *a, const char *const *command, const char *triplet_dir, const Library *lib,
	const char *module, const char *log, const char ***words
) {
	const char *dirs[] = {
		rnstr_path(a, triplet_dir, "lib", "pkgconfig", NULL),
		rnstr_path(a, triplet_dir, "share", "pkgconfig", NULL),
		NULL,
	};
	// $PKG_CONFIG may carry arguments ("pkgconf --define-prefix"), as for system libraries.
	usize n = 0;
	while (command[n]) {
		n++;
	}
	const char **argv = arena_alloc(a, (n + 4) * sizeof(*argv));
	memcpy(argv, command, n * sizeof(*argv));
	argv[n] = "--cflags";
	argv[n + 1] = "--libs";
	argv[n + 2] = module;
	argv[n + 3] = NULL;

	const char *env[] = {rnstr_sprintf(a, "PKG_CONFIG_LIBDIR=%s:%s", dirs[0], dirs[1]), NULL};
	// These would put the user's own libraries, or a sysroot, in front of the install's.
	const char *unset[] = {"PKG_CONFIG_PATH", "PKG_CONFIG_SYSROOT_DIR", NULL};
	// Its stderr is kept apart: a warning there must not be read as a flag.
	ProcSpec spec = {
		.argv	  = argv,
		.env	  = env,
		.unset	  = unset,
		.out_path = log,
		.err_path = rnstr_sprintf(a, "%s.err", log),
	};
	i32 pid = 0, done = 0;
	ProcExit exit = {0};
	Try(proc_spawn(&spec, &pid));
	Try(proc_wait(pid, &done, &exit));
	if (exit.signaled || exit.code != 0) {
		return Err(ERR_RECIPE_NO_PC, lib->name, module, pc_modules(a, dirs));
	}
	char *text = NULL;
	Try(fs_read_file(a, log, &text));
	*words = deps_split_words(a, text);
	return Ok(NULL);
}

static usize count_words(const char **w)
{
	usize n = 0;
	while (w && w[n]) {
		n++;
	}
	return n;
}

/* Turns pkg-config's answer into what a prebuilt Library holds: the first -l is the
 * Library's own file, found in the -L folders; the rest go to the link line in order. */
// `path` relative to `project_dir` when it lies inside, as the rest of the build expects.
static const char *project_relative(const char *project_dir, const char *path)
{
	usize len = strlen(project_dir);
	return strncmp(path, project_dir, len) == 0 && path[len] == '/' ? path + len + 1 : path;
}

static void apply_module(Arena *a, const char *project_dir, Library *lib, const char **words)
{
	usize n = count_words(words), have_ld = count_words(lib->ldflags);
	usize have_inc = count_words(lib->public_includes), have_def = count_words(lib->public_defines);
	const char **ld = arena_alloc(a, (have_ld + n + 1) * sizeof(*ld));
	const char **inc = arena_alloc(a, (have_inc + n + 1) * sizeof(*inc));
	const char **def = arena_alloc(a, (have_def + n + 1) * sizeof(*def));
	const char **dirs = arena_alloc(a, (n + 1) * sizeof(*dirs));
	usize nl = 0, ni = 0, nd = 0, ndirs = 0;
	for (usize i = 0; i < have_ld; ++i) {
		ld[nl++] = lib->ldflags[i];
	}
	for (usize i = 0; i < have_inc; ++i) {
		inc[ni++] = lib->public_includes[i];
	}
	for (usize i = 0; i < have_def; ++i) {
		def[nd++] = lib->public_defines[i];
	}

	const char *own = NULL, *own_file = NULL;
	for (usize i = 0; i < n; ++i) {
		const char *w = words[i];
		if (strncmp(w, "-I", 2) == 0 && w[2]) {
			inc[ni++] = project_relative(project_dir, w + 2);
		} else if (strncmp(w, "-D", 2) == 0 && w[2]) {
			def[nd++] = w + 2;
		} else if (strncmp(w, "-L", 2) == 0 && w[2]) {
			dirs[ndirs++] = w + 2;
			ld[nl++] = w;
		} else if (strncmp(w, "-l:", 3) == 0 && w[3] && !own && !own_file) {
			own_file = w + 3; // GNU's "this exact file", which other linkers do not know
		} else if (strncmp(w, "-l", 2) == 0 && w[2] && !own && !own_file) {
			own = w + 2;
		} else if (strncmp(w, "-I", 2) != 0 && strncmp(w, "-D", 2) != 0) {
			ld[nl++] = w;
		}
	}
	ld[nl] = NULL;
	inc[ni] = NULL;
	def[nd] = NULL;
	lib->ldflags = ld;
	lib->public_includes = inc;
	lib->public_defines = def;
	for (usize d = 0; (own || own_file) && d < ndirs && !lib->path; ++d) {
		const char *file = own_file ? rnstr_sprintf(a, "%s/%s", dirs[d], own_file) :
									  rnstr_sprintf(a, "%s/lib%s.a", dirs[d], own);
		if (fs_file_exists(file)) {
			lib->path = project_relative(project_dir, file);
		}
	}
	if (own && !lib->path) {
		// Not a file of the install, such as a system library: leave it to the link.
		ld[nl++] = rnstr_sprintf(a, "-l%s", own);
		ld[nl] = NULL;
	}
}

/* A package that installs no `.pc` file at all (lua): its headers are `include/`, and its
 * libraries the `lib*.a` files of `lib/`, the first being the Library's own. */
static Result apply_files(Arena *a, const char *project_dir, Library *lib, const char *triplet_dir)
{
	const char	*lib_dir = rnstr_path(a, triplet_dir, "lib", NULL);
	const char **names = NULL;
	usize count = 0;
	Result r = fs_list_dir(a, lib_dir, &names, &count);
	result_free(&r);
	const char **ld = arena_alloc(a, (count + 2 + count_words(lib->ldflags)) * sizeof(*ld));
	usize nl = 0;
	for (usize i = 0; lib->ldflags && lib->ldflags[i]; ++i) {
		ld[nl++] = lib->ldflags[i];
	}
	bool any = false;
	for (usize i = 0; r.ok && i < count; ++i) {
		usize len = strlen(names[i]);
		if (len < 6 || strncmp(names[i], "lib", 3) != 0 || strcmp(names[i] + len - 2, ".a") != 0) {
			continue;
		}
		if (!lib->path) {
			lib->path = project_relative(project_dir, rnstr_path(a, lib_dir, names[i], NULL));
		} else {
			if (!any) {
				ld[nl++] = rnstr_sprintf(a, "-L%s", lib_dir);
			}
			ld[nl++] = rnstr_sprintf(a, "-l%.*s", (int)len - 5, names[i] + 3);
		}
		any = true;
	}
	ld[nl] = NULL;
	lib->ldflags = ld;
	if (!lib->path) {
		return Err(ERR_RECIPE_NO_PC, lib->name, lib->recipe->lib, "no modules and no libraries");
	}
	const char **inc = arena_alloc(a, (count_words(lib->public_includes) + 2) * sizeof(*inc));
	usize ni = 0;
	for (usize i = 0; lib->public_includes && lib->public_includes[i]; ++i) {
		inc[ni++] = lib->public_includes[i];
	}
	inc[ni++] = project_relative(project_dir, rnstr_path(a, triplet_dir, "include", NULL));
	inc[ni] = NULL;
	lib->public_includes = inc;
	return Ok(NULL);
}

static Result resolve_vcpkg(Arena *a, const BuildEnv *env, const BuildEvents *events, Library *lib)
{
	// Each Test that uses the Library resolves it again; its flags must not be added twice.
	if (lib->recipe->resolved) {
		return Ok(NULL);
	}
	const char *program = fs_find_program(a, "vcpkg");
	if (!program) {
		return Err(ERR_RECIPE_NO_VCPKG, lib->name);
	}
	const char	*chosen = getenv("PKG_CONFIG");
	const char **command = deps_split_words(a, chosen && chosen[0] ? chosen : "pkg-config");
	const char	*pkg_config = command[0] ? fs_find_program(a, command[0]) : NULL;
	if (!pkg_config) {
		return Err(ERR_RECIPE_NO_PKG_CONFIG, lib->name);
	}
	command[0] = pkg_config;

	const char *root = vcpkg_root(a, program);
	const char *key = vcpkg_key(a, env, lib, root);
	const char *key_dir = rnstr_path(a, env->project_dir, VCPKG_DIR, key, NULL);
	const char *done = rnstr_path(a, key_dir, "done", NULL);
	if (!fs_file_exists(done)) {
		// A run that never finished left a half-installed tree: start over.
		if (fs_dir_exists(key_dir)) {
			Try(fs_remove_dir(key_dir));
		}
		Try(fs_create_dir(key_dir));
		Try(fs_write_file(
			rnstr_path(a, key_dir, TOOLCHAIN_MARK, NULL), env->toolchain ? env->toolchain : ""
		));
		f64 began = time_ms();
		if (events && events->recipe_begin) {
			events->recipe_begin(lib->name, "vcpkg");
		}
		Result built = install_vcpkg(a, env, events, lib, program, key_dir);
		if (events && events->recipe_end) {
			events->recipe_end(lib->name, built.ok, time_ms() - began);
		}
		Try(built);
		// Written once vcpkg has finished, not once the module is read: a wrong `.pc` must not
		// cost the install again.
		Try(fs_write_file(done, ""));
	}

	// The install holds one folder named for its triplet, besides vcpkg's own `vcpkg/`.
	const char	*installed = rnstr_path(a, key_dir, "installed", NULL);
	const char **names = NULL;
	usize count = 0;
	Try(fs_list_dir(a, installed, &names, &count));
	const char *triplet_dir = NULL;
	for (usize i = 0; i < count; ++i) {
		const char *path = rnstr_path(a, installed, names[i], NULL);
		if (strcmp(names[i], "vcpkg") != 0 && fs_dir_exists(path)) {
			triplet_dir = path;
		}
	}
	const char *module = lib->recipe->pc ? lib->recipe->pc : lib->recipe->lib;
	if (!triplet_dir) {
		return Err(ERR_RECIPE_NO_PC, lib->name, module, "no modules");
	}
	const char *dirs[] = {
		rnstr_path(a, triplet_dir, "lib", "pkgconfig", NULL),
		rnstr_path(a, triplet_dir, "share", "pkgconfig", NULL),
		NULL,
	};
	if (!lib->recipe->pc) {
		if (!module_names(a, dirs)[0]) {
			Try(apply_files(a, env->project_dir, lib, triplet_dir));
			lib->recipe->resolved = true;
			return record_live(a, env, VCPKG_DIR, lib, key);
		}
		const char *chosen_module = module_for(a, dirs, lib->recipe->lib);
		module = chosen_module ? chosen_module : module;
	}
	const char **words = NULL;
	Try(read_module(
		a, command, triplet_dir, lib, module, rnstr_path(a, key_dir, "pc.log", NULL), &words
	));
	apply_module(a, env->project_dir, lib, words);
	lib->recipe->resolved = true;
	return record_live(a, env, VCPKG_DIR, lib, key);
}

static Result resolve_one(Arena *a, const BuildEnv *env, const BuildEvents *events, Library *lib)
{
	Try(check_fields(lib));
	if (lib->recipe->tool == R_VCPKG) {
		return resolve_vcpkg(a, env, events, lib);
	}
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
		// The key is a hash, so clean --toolchain learns whose install this is from here.
		Try(fs_write_file(
			rnstr_path(a, key_dir, TOOLCHAIN_MARK, NULL), env->toolchain ? env->toolchain : ""
		));
		f64 began = time_ms();
		if (events && events->recipe_begin) {
			events->recipe_begin(lib->name, tool_name(lib->recipe));
		}
		Result built = build_cmake(a, env, events, lib, src, key_dir);
		if (events && events->recipe_end) {
			events->recipe_end(lib->name, built.ok, time_ms() - began);
		}
		Try(built);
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
	Try(record_live(a, env, CMAKE_DIR, lib, key));
	lib->path = file;
	lib->public_includes = includes;
	return Ok(NULL);
}

Result recipes_resolve(
	Arena *a, const BuildEnv *env, Target **targets, usize count, const BuildEvents *events
) {
	for (usize i = 0; i < count; ++i) {
		if (targets[i]->kind != T_LIBRARY || !((Library *)targets[i])->recipe) {
			continue;
		}
		Try(resolve_one(a, env, events, (Library *)targets[i]));
	}
	return Ok(NULL);
}
