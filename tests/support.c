#include "progress.h"
#include "theme.h"
#include "support.h"
#include "builder.h"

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
		"echo \"$*\" >> \"%s\"\n"
		"[ -n \"$NOUR_TEST_SLEEP\" ] && sleep \"$NOUR_TEST_SLEEP\"\n"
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
		"mod=${2%%%% *}\n"
		"f=\"%s/$mod.${1#--}\"\n"
		"if [ -f \"$f\" ]; then cat \"$f\"; exit 0; fi\n"
		"echo \"Package $mod was not found in the pkg-config search path.\" >&2\n"
		"exit 1\n",
		p.log, p.dir
	);
	write_test_file(dir, "fake-pkg-config.sh", script);
	if (chmod(p.path, 0755))
		abort();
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
	char line[4096];
	while (fgets(line, sizeof(line), f)) {
		if (strstr(line, " -c ") || strncmp(line, "-c ", 3) == 0)
			continue;
		for (char *word = strtok(line, " \n"); word; word = strtok(NULL, " \n")) {
			n += strcmp(word, arg) == 0;
		}
	}
	return n;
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
