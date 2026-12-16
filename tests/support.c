#include "progress.h"
#include "theme.h"
#include "support.h"
#include "builder.h"
#include "arena.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <limits.h>
#include <sys/wait.h>
#include <unistd.h>

void write_test_file(const char *dir, const char *relpath, const char *content)
{
	char full[512];
	snprintf(full, sizeof(full), "%s/%s", dir, relpath);

	char *slash = strrchr(full, '/');
	if (slash) {
		*slash = '\0';
		char mkdir_cmd[600];
		snprintf(mkdir_cmd, sizeof(mkdir_cmd), "mkdir -p \"%s\"", full);
		(void)system(mkdir_cmd);
		*slash = '/';
	}

	FILE *f = fopen(full, "w");
	if (!f)
		abort();
	defer(fclose, f);
	fputs(content, f);
}

void write_test_script(const char *dir, const char *relpath, const char *content)
{
	write_test_file(dir, relpath, content);
	char full[512];
	snprintf(full, sizeof(full), "%s/%s", dir, relpath);
	if (chmod(full, 0755))
		abort();
}

LoggingCc logging_ar(const char *dir)
{
	LoggingCc w;
	snprintf(w.cc, sizeof(w.cc), "%s/logar.sh", dir);
	snprintf(w.log, sizeof(w.log), "%s/ar.log", dir);
	char script[1200];
	snprintf(script, sizeof(script), "#!/bin/sh\necho \"$*\" >> \"%s\"\nexec ar \"$@\"\n", w.log);
	write_test_script(dir, "logar.sh", script);
	return w;
}

LoggingCc logging_cc(const char *dir)
{
	LoggingCc w;
	snprintf(w.cc, sizeof(w.cc), "%s/logcc.sh", dir);
	snprintf(w.log, sizeof(w.log), "%s/cc.log", dir);

	// `--version` is the identity probe: answered from ccver, never logged.
	char script[3600];
	snprintf(
		script, sizeof(script),
		"#!/bin/sh\n"
		"if [ \"$1\" = --version ]; then cat \"%s/ccver\"; exit 0; fi\n"
		// It stands for no particular machine, so asking is not logged either.
		"[ \"$1\" = -dumpmachine ] && exit 0\n"
		"echo \"$*\" >> \"%s\"\n"
		"[ -n \"$NOUR_TEST_SLEEP\" ] && sleep \"$NOUR_TEST_SLEEP\"\n"
		// A toolchain's --target is for the log only: the host's cc may be gcc,
		// which rejects it.
		"n=$#\n"
		"while [ $n -gt 0 ]; do\n"
		"  a=$1; shift; n=$((n-1))\n"
		"  case $a in --target=*) ;; *) set -- \"$@\" \"$a\" ;; esac\n"
		"done\n"
		"cc \"$@\" || exit 1\n"
		// Hooks for failure tests, active only while the variables are set.
		"case \" $* \" in *\" -c \"*)\n"
		"  [ -n \"$NOUR_TEST_APPEND\" ] && echo '/* edited */' >> \"$NOUR_TEST_APPEND\"\n"
		"  [ -n \"$NOUR_TEST_KILL\" ] && kill -9 \"$NOUR_TEST_KILL\"\n"
		"esac\n"
		"exit 0\n",
		dir, w.log
	);
	write_test_file(dir, "ccver", "fakecc 1.0\n");
	write_test_file(dir, "logcc.sh", script);
	if (chmod(w.cc, 0755))
		abort();
	return w;
}

FakePkgConfig fake_pkg_config(const char *dir)
{
	FakePkgConfig p;
	snprintf(p.path, sizeof(p.path), "%s/fake-pkg-config.sh", dir);
	snprintf(p.log, sizeof(p.log), "%s/pkg-config.log", dir);
	snprintf(p.dir, sizeof(p.dir), "%s/pc", dir);

	// The module name is the first word, so "greet >= 1.0" answers as greet.
	char script[3600];
	snprintf(
		script, sizeof(script),
		"#!/bin/sh\n"
		"echo \"$*\" >> \"%s\"\n"
		"echo \"$PKG_CONFIG_SYSROOT_DIR|$PKG_CONFIG_LIBDIR\" >> \"%s.env\"\n"
		"mod=${2%%%% *}\n"
		"f=\"%s/$mod.${1#--}\"\n"
		"if [ -f \"$f\" ]; then cat \"$f\"; exit 0; fi\n"
		"echo \"Package $mod was not found in the pkg-config search path.\" >&2\n"
		"exit 1\n",
		p.log, p.log, p.dir
	);
	write_test_script(dir, "fake-pkg-config.sh", script);
	return p;
}

void fake_pkg_module(
	const FakePkgConfig *p, const char *module, const char *cflags, const char *libs
) {
	char name[300];
	snprintf(name, sizeof(name), "%s.cflags", module);
	write_test_file(p->dir, name, cflags);
	snprintf(name, sizeof(name), "%s.libs", module);
	write_test_file(p->dir, name, libs);
}

usize fake_pkg_calls(const FakePkgConfig *p, const char *call)
{
	FILE *f = fopen(p->log, "r");
	if (!f)
		return 0;
	defer(fclose, f);

	usize n = 0;
	char line[1024];
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = '\0';
		n += strcmp(line, call) == 0;
	}
	return n;
}

CcCalls cc_calls(const LoggingCc *w)
{
	CcCalls c = {0};
	FILE *f = fopen(w->log, "r");
	if (!f)
		return c;
	defer(fclose, f);

	char line[4096];
	while (fgets(line, sizeof(line), f)) {
		if (strstr(line, " -c ") || strncmp(line, "-c ", 3) == 0) {
			c.compiles++;
			if (strstr(line, "-fPIC"))
				c.pic_compiles++;
		} else {
			c.links++;
			snprintf(c.link, sizeof(c.link), "%s", line);
		}
	}
	return c;
}

bool every_call_has(const LoggingCc *w, bool compiles, const char *flag)
{
	FILE *f = fopen(w->log, "r");
	if (!f)
		return false;
	defer(fclose, f);

	usize seen = 0;
	char line[4096];
	while (fgets(line, sizeof(line), f)) {
		bool is_compile = strstr(line, " -c ") || strncmp(line, "-c ", 3) == 0;
		if (is_compile != compiles)
			continue;
		if (!strstr(line, flag))
			return false;
		seen++;
	}
	return seen > 0;
}

usize link_arg_count(const LoggingCc *w, const char *arg)
{
	FILE *f = fopen(w->log, "r");
	if (!f)
		return 0;
	defer(fclose, f);

	usize n = 0;
	char *line = NULL;
	size_t cap = 0;
	while (getline(&line, &cap, f) != -1) {
		if (strstr(line, " -c ") || strncmp(line, "-c ", 3) == 0)
			continue;
		for (char *word = strtok(line, " \n"); word; word = strtok(NULL, " \n")) {
			n += strcmp(word, arg) == 0;
		}
	}
	free(line); // getline may move it, so defer would free a stale pointer
	return n;
}

FakePkgConfig install_greet(const char *dir, const char *extra_cflag)
{
	write_test_file(dir, "sys/greet.h", "int greet(void);\n");
	write_test_file(dir, "sys/greet.c", "int greet(void) { return 42; }\n");
	if (!run_sh("cd \"%s/sys\" && cc -c greet.c && ar rcs libgreet.a greet.o", dir))
		abort();

	arena_scratch(a, 4096);
	FakePkgConfig p = fake_pkg_config(dir);
	fake_pkg_module(
		&p, "greet", rnstr_sprintf(&a, "-I%s/sys %s\n", dir, extra_cflag),
		rnstr_sprintf(&a, "-L%s/sys -lgreet\n", dir)
	);
	return p;
}

void write_greet_app(const char *dir, const char *cc)
{
	arena_scratch(a, 4096);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Executable app = {\n    .sources = { \"src/*.c\" },\n"
			"    .system = { \"greet\" },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &app },\n};\n",
			cc
		)
	);
	write_test_file(
		dir, "src/main.c",
		"#include <stdio.h>\n#include <greet.h>\nint twice(void);\n"
		"int main(void) { printf(\"greet=%d\\n\", twice()); return 0; }\n"
	);
	write_test_file(
		dir, "src/twice.c", "#include <greet.h>\nint twice(void) { return 2 * greet(); }\n"
	);
}

// Runs `cmd` in a shell: every value in it must already be quoted with sh_quote.
static bool run_quoted(const char *cmd)
{
	return system(cmd) == 0;
}

static void write_hello_source(const char *dir, i32 value)
{
	arena_scratch(a, 1024);
	write_test_file(dir, "vendor/hello/include/hello.h", "int hello(void);\n");
	write_test_file(
		dir, "vendor/hello/hello.c",
		rnstr_sprintf(&a, "int hello(void) { return %d; }\n", (int)value)
	);
}

void vendor_hello(const char *dir, i32 value)
{
	arena_scratch(a, 4096);
	write_hello_source(dir, value);
	const char *cmd = rnstr_sprintf(
		&a, "cd %s && cc -c hello.c && rm -f libhello.a && ar rcs libhello.a hello.o",
		sh_quote(&a, rnstr_path(&a, dir, "vendor/hello", NULL))
	);
	if (!run_quoted(cmd))
		abort();
}

void vendor_hello_shared(const char *dir, i32 value, const char *file, const char *name)
{
	arena_scratch(a, 4096);
	write_hello_source(dir, value);
	// Found through the rpath, as the copy next to the program must be.
#ifdef __APPLE__
	const char *install = rnstr_sprintf(&a, "@rpath/%s", name ? name : file);
	const char *shared = rnstr_sprintf(&a, "-dynamiclib -install_name %s", sh_quote(&a, install));
#else
	const char *shared =
		name ? rnstr_sprintf(
				   &a, "-shared -fPIC %s", sh_quote(&a, rnstr_sprintf(&a, "-Wl,-soname,%s", name))
			   ) :
			   "-shared -fPIC";
#endif
	const char *q = sh_quote(&a, file);
	const char *cmd = rnstr_sprintf(
		&a, "cd %s && rm -f %s && cc %s -o %s hello.c",
		sh_quote(&a, rnstr_path(&a, dir, "vendor/hello", NULL)), q, shared, q
	);
	if (!run_quoted(cmd))
		abort();
}

void write_prebuilt_app(const char *dir, const char *cc, const char *path)
{
	arena_scratch(a, 4096);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Library hello = {\n    .path = \"%s\",\n"
			"    .public_includes = { \"vendor/hello/include\" },\n};\n"
			"Library mid = {\n    .sources = { \"mid.c\" },\n    .deps = { &hello },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &mid },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &hello, &mid, &app },\n};\n",
			path, cc
		)
	);
	write_test_file(dir, "mid.c", "#include <hello.h>\nint mid(void) { return hello() + 1; }\n");
	write_test_file(
		dir, "main.c",
		"#include <stdio.h>\n#include <hello.h>\nint mid(void);\n"
		"int main(void) { printf(\"hello=%d mid=%d\\n\", hello(), mid()); return 0; }\n"
	);
}

const char *lock_text(Arena *a, const char *dir)
{
	char *text = NULL;
	Result r = fs_read_file(a, rnstr_path(a, dir, "nour.lock", NULL), &text);
	result_free(&r);
	return r.ok ? text : "";
}

void git_publish(const char *dir, const char *name, const char *tag, char *url, usize cap)
{
	arena_scratch(a, 4096);
	const char *remote = rnstr_path(&a, dir, "remote", NULL);
	const char *work = rnstr_path(&a, remote, name, NULL);
	const char *bare = rnstr_path(&a, remote, rnstr_sprintf(&a, "%s.git", name), NULL);
	const char *cmd = rnstr_sprintf(
		   &a,
		   "cd %s && { [ -d %s ] || git init -q --bare -b main %s; } && "
		   "{ [ -d .git ] || git init -q -b main; } && git add -A && "
		   "git -c user.name=t -c user.email=t@t commit -q --allow-empty -m %s && "
		   "git tag -f %s >/dev/null && git push -q -f %s main %s",
		   sh_quote(&a, work), sh_quote(&a, bare), sh_quote(&a, bare), sh_quote(&a, tag),
		   sh_quote(&a, tag), sh_quote(&a, bare), sh_quote(&a, tag)
	   );
	if (system(cmd) != 0) {
		abort();
	}
	snprintf(url, cap, "file://%s", bare);
}

void git_hello(const char *dir, i32 value, char *url, usize cap)
{
	arena_scratch(a, 4096);
	const char *work = rnstr_path(&a, dir, "remote", "hello", NULL);
	write_test_file(work, "include/hello.h", "int hello(void);\n");
	write_test_file(
		work, "src/hello.c", rnstr_sprintf(&a, "int hello(void) { return %d; }\n", value)
	);
	git_publish(dir, "hello", rnstr_sprintf(&a, "v%d", value), url, cap);
}

void write_git_app(const char *dir, const char *cc, const char *url, const char *rev)
{
	arena_scratch(a, 4096);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Git hello = git(\"%s\", \"%s\");\n"
			"Library hello_lib = {\n    .from = &hello,\n    .sources = { \"src/*.c\" },\n"
			"    .public_includes = { \"include\" },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &hello_lib },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &hello_lib, &app },\n};\n",
			url, rev, cc
		)
	);
	write_test_file(
		dir, "main.c",
		"#include <stdio.h>\n#include <hello.h>\n"
		"int main(void) { printf(\"hello=%d\\n\", hello()); return 0; }\n"
	);
}

void write_app_needing(const char *dir, const char *cc, const char *module)
{
	arena_scratch(a, 4096);
	write_test_file(
		dir, "project.nour",
		rnstr_sprintf(
			&a,
			"Library base = {\n    .sources = { \"lib/*.c\" },\n};\n"
			"Executable app = {\n    .root = \"main.c\",\n    .deps = { &base },\n"
			"    .system = { \"%s\" },\n};\n"
			"Project P = {\n    .cc = \"%s\",\n    .targets = { &base, &app },\n};\n",
			module, cc
		)
	);
	write_test_file(dir, "lib/base.c", "int base(void) { return 1; }\n");
	write_test_file(dir, "main.c", "int base(void);\nint main(void) { return base() - 1; }\n");
}

/* Builds once and reports only the compiler calls made by that build. */
CcCalls build_calls(const Project *proj, const char *dir, const LoggingCc *w, Result *res)
{
	remove(w->log);
	*res = build_project(proj, dir);
	return cc_calls(w);
}

i32 run_built(const char *dir, const char *relpath)
{
	char cmd[700];
	snprintf(cmd, sizeof(cmd), "\"%s/%s\"", dir, relpath);
	i32 status = system(cmd);
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool run_sh(const char *fmt, const char *dir)
{
	char cmd[1200];
	snprintf(cmd, sizeof(cmd), fmt, dir);
	return system(cmd) == 0;
}

Linked linked(const char *dir, const char *relpath)
{
	char path[700];
	snprintf(path, sizeof(path), "%s/%s", dir, relpath);

	Linked l = {0};
	struct stat st;
	if (readlink(path, l.target, sizeof(l.target) - 1) > 0 && stat(path, &st) == 0) {
		l.inode = st.st_ino;
	}
	return l;
}

bool is_link(const char *dir, const char *relpath)
{
	return linked(dir, relpath).inode != 0;
}

usize cache_files(const char *dir)
{
	char cmd[700];
	snprintf(cmd, sizeof(cmd), "find \"%s/.nour/cache\" -type f | wc -l", dir);
	FILE *p = popen(cmd, "r");
	usize n = 0;
	if (p) {
		if (fscanf(p, "%zu", &n) != 1)
			n = 0;
		pclose(p);
	}
	return n;
}

/* Runs a build and returns what it printed to stdout. */
const char *build_output(const Project *proj, const char *dir, char *buf, usize cap)
{
	char path[700];
	snprintf(path, sizeof(path), "%s/stdout.txt", dir);
	fflush(stdout);
	i32 saved = dup(fileno(stdout));
	FILE *f = freopen(path, "w", stdout);
	if (!f)
		abort();
	theme_init(); // stdout is a file here, so the plain theme
	build_set_events(progress_start());
	Result r = build_project(proj, dir);
	build_set_events(NULL);
	result_free(&r);
	fflush(stdout);
	dup2(saved, fileno(stdout));
	close(saved);

	usize n = 0;
	FILE *in = fopen(path, "r");
	if (in) {
		n = fread(buf, 1, cap - 1, in);
		fclose(in);
	}
	buf[n] = '\0';
	return buf;
}

// bin/nour, looked up from the repo root or from tests/fixtures, where `nour test` runs.
static bool get_nour_bin(char *buf)
{
	if (realpath("bin/nour", buf))
		return true;
	if (realpath("./nour", buf))
		return true;
	if (realpath("../bin/nour", buf))
		return true;
	if (realpath("../../bin/nour", buf))
		return true;
	return false;
}

bool run_cli(const char *cwd, const char *args, CliOutput *out)
{
	char nour_bin[PATH_MAX];
	if (!get_nour_bin(nour_bin)) {
		return false;
	}

	char out_file[PATH_MAX], err_file[PATH_MAX];
	snprintf(out_file, sizeof(out_file), "/tmp/nour_out_%d.txt", getpid());
	snprintf(err_file, sizeof(err_file), "/tmp/nour_err_%d.txt", getpid());

	char cmd[4096];
	if (cwd && cwd[0]) {
		snprintf(
			cmd, sizeof(cmd), "cd \"%s\" && \"%s\" %s > \"%s\" 2> \"%s\"", cwd, nour_bin,
			args ? args : "", out_file, err_file
		);
	} else {
		snprintf(
			cmd, sizeof(cmd), "\"%s\" %s > \"%s\" 2> \"%s\"", nour_bin, args ? args : "", out_file,
			err_file
		);
	}

	i32 status = system(cmd);
	if (WIFEXITED(status)) {
		out->exit_code = WEXITSTATUS(status);
	} else {
		out->exit_code = -1;
	}

	out->stdout_str[0] = '\0';
	out->stderr_str[0] = '\0';

	FILE *f = fopen(out_file, "r");
	if (f) {
		defer(fclose, f);
		usize n = fread(out->stdout_str, 1, sizeof(out->stdout_str) - 1, f);
		out->stdout_str[n] = '\0';
	}
	unlink(out_file);

	f = fopen(err_file, "r");
	if (f) {
		defer(fclose, f);
		usize n = fread(out->stderr_str, 1, sizeof(out->stderr_str) - 1, f);
		out->stderr_str[n] = '\0';
	}
	unlink(err_file);

	return true;
}

bool run_cli_pkg(const char *cwd, const char *pkg_config, const char *args, CliOutput *out)
{
	setenv("PKG_CONFIG", pkg_config, 1);
	bool ran = run_cli(cwd, args, out);
	unsetenv("PKG_CONFIG");
	return ran;
}

bool run_cli_env(
	const char *cwd, const char *name, const char *value, const char *args, CliOutput *out
) {
	arena_scratch(a, 8192);
	const char *old = getenv(name);
	old = old ? rnstr_dup(&a, old) : NULL;
	if (value) {
		setenv(name, value, 1);
	} else {
		unsetenv(name);
	}
	bool ran = run_cli(cwd, args, out);
	if (old) {
		setenv(name, old, 1);
	} else {
		unsetenv(name);
	}
	return ran;
}

void tool_dir(const char *dir, const char *const *tools)
{
	arena_scratch(a, 8192);
	if (!fs_dir_exists(dir) && mkdir(dir, 0755)) {
		abort();
	}
	for (const char *const *it = tools; *it; ++it) {
		const char *eq = strchr(*it, '=');
		const char *name = eq ? rnstr_sv_dup(&a, sv_new(*it, (usize)(eq - *it))) : *it;
		const char *program = fs_find_program(&a, eq ? eq + 1 : *it);
		if (!program || symlink(program, rnstr_path(&a, dir, name, NULL))) {
			abort();
		}
	}
}

FakeVcpkg fake_vcpkg(const char *dir)
{
	FakeVcpkg v;
	char bin[512];
	snprintf(bin, sizeof(bin), "%s/vcpkg-bin", dir);
	snprintf(v.log, sizeof(v.log), "%s/vcpkg.log", dir);
	snprintf(v.path, sizeof(v.path), "%s:%s", bin, getenv("PATH") ? getenv("PATH") : "");

	char script[3600];
	snprintf(
		script, sizeof(script),
		"#!/bin/sh\n"
		"echo \"$*\" >> \"%s\"\n"
		"echo \"VCPKG_ROOT=$VCPKG_ROOT\" >> \"%s\"\n"
		"if [ -n \"$NOUR_TEST_VCPKG_FAIL\" ]; then echo boom; exit 1; fi\n"
		"root=\n"
		"for a in \"$@\"; do case $a in --x-install-root=*) root=${a#--x-install-root=};; esac; done\n"
		// A Toolchain's build names its triplet; its overlay file goes in the log to be read.
		"triplet=arm64-osx\n"
		"for a in \"$@\"; do case $a in --triplet=*) triplet=${a#--triplet=};; esac; done\n"
		"for a in \"$@\"; do case $a in\n"
		"--overlay-triplets=*) cat \"${a#--overlay-triplets=}/$triplet.cmake\" >> \"%s\";;\n"
		"esac; done\n"
		"t=$root/$triplet\n"
		"mkdir -p \"$t/include\" \"$t/lib/pkgconfig\" \"$root/vcpkg\"\n"
		"echo 'int greet(void);' > \"$t/include/greet.h\"\n"
		"echo 'int greet(void) { return 7; }' > \"$root/vcpkg/greet.c\"\n"
		"cc -c \"$root/vcpkg/greet.c\" -o \"$root/vcpkg/greet.o\" && ar rcs \"$t/lib/libgreet.a\" \"$root/vcpkg/greet.o\"\n"
		// NOUR_TEST_VCPKG_MODULE names the module(s) written: "greet" when unset, none when empty.
		"for m in ${NOUR_TEST_VCPKG_MODULE-greet}; do\n"
		"printf 'prefix=${pcfiledir}/../..\\nName: greet\\nDescription: g\\nVersion: 1\\n"
		"Libs: -L${prefix}/lib '\"${NOUR_TEST_VCPKG_LIBS:--lgreet}\"' -pthread\\nCflags: -I${prefix}/include\\n' > \"$t/lib/pkgconfig/$m.pc\"\n"
		"done\n",
		v.log, v.log, v.log
	);
	write_test_script(bin, "vcpkg", script);
	return v;
}

usize fake_vcpkg_calls(const FakeVcpkg *v)
{
	arena_scratch(a, 4096);
	char *text = NULL;
	Result r = fs_read_file(&a, v->log, &text);
	result_free(&r);
	usize n = 0;
	for (const char *p = r.ok ? text : ""; (p = strstr(p, "install ")); ++p) {
		n++;
	}
	return n;
}
