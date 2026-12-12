#define _DEFAULT_SOURCE 1 // popen
#include "toolchain.h"
#include "fs.h"
#include "proc.h"
#include "utils.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

// Whether the program a command starts with exists: the command may carry arguments.
static bool tool_exists(Arena *a, const char *command, const char **program)
{
	*program = rnstr_sv_dup(a, sv_new(command, strcspn(command, " \t")));
	// A path is taken as given; fs_find_program does not check that it is there.
	return strchr(*program, '/') ? fs_is_executable(*program) :
								   fs_find_program(a, *program) != NULL;
}

static char host_cc_found[PATH_MAX];

static Result find_host_cc(Arena *a, const char **out)
{
	// A compiler the user chose is the only one tried: falling back would hide a typo.
	const char *chosen = getenv("NOUR_CC");
	if (chosen && chosen[0]) {
		const char *program = NULL;
		if (!tool_exists(a, chosen, &program)) {
			return Err(ERR_NOUR_CC_NOT_FOUND, program);
		}
		*out = chosen;
		return Ok(NULL);
	}
	// $CC is not read: shells and CI often set it to a cross compiler.
	static const char *const names[] = {"cc", "clang", "gcc"};
	for (usize i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
		if (fs_find_program(a, names[i])) {
			*out = names[i];
			return Ok(NULL);
		}
	}
	return Err(ERR_NO_HOST_CC, host_cc_hint(a));
}

// The value of `key` in os-release text, unquoted, or an empty view.
static StrView os_release_value(StrView text, const char *key)
{
	StrView rest = text;
	while (rest.len) {
		StrView line = rest;
		if (sv_split(rest, '\n', &line, &rest) == false) {
			rest = sv_new(rest.data, 0);
		}
		StrView k, v;
		if (sv_split(sv_trim(line), '=', &k, &v) && sv_eq_cstr(k, key)) {
			if (v.len >= 2 && (v.data[0] == '"' || v.data[0] == '\'')) {
				v = sv_new(v.data + 1, v.len - 2);
			}
			return v;
		}
	}
	return sv_new("", 0);
}

// The hint for one distribution id, or NULL when it is not one we know.
static const char *hint_for_distro(StrView id)
{
	static const struct {
		const char *id;
		const char *hint;
	} table[] = {
		{"debian", "sudo apt install build-essential"},
		{"ubuntu", "sudo apt install build-essential"},
		{"fedora", "sudo dnf install gcc"},
		{"rhel", "sudo dnf install gcc"},
		{"arch", "sudo pacman -S base-devel"},
		{"alpine", "apk add build-base"},
	};
	for (usize i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
		if (sv_eq_cstr(id, table[i].id)) {
			return table[i].hint;
		}
	}
	return NULL;
}

const char *host_cc_hint_from(Arena *a, const char *os_release_path)
{
	// Reads as "install: gcc or clang" in ERR_NO_HOST_CC.
	const char *generic = "gcc or clang";
	char *text = NULL;
	Result r = fs_read_file(a, os_release_path, &text);
	if (!r.ok) {
		result_free(&r);
		return generic;
	}
	StrView sv = sv_fromc(text);
	const char *hint = hint_for_distro(os_release_value(sv, "ID"));
	// ID_LIKE lists the parents, closest first.
	StrView like = os_release_value(sv, "ID_LIKE");
	while (!hint && like.len) {
		StrView word = like;
		if (sv_split(like, ' ', &word, &like) == false) {
			like = sv_new(like.data, 0);
		}
		hint = hint_for_distro(word);
	}
	return hint ? hint : generic;
}

const char *host_cc_hint(Arena *a)
{
#ifdef __APPLE__
	(void)a;
	return "xcode-select --install";
#else
	return host_cc_hint_from(a, "/etc/os-release");
#endif
}

Result host_cc(Arena *a, const char **out)
{
	if (!host_cc_found[0]) {
		const char *found = NULL;
		Try(find_host_cc(a, &found));
		if (strlen(found) >= sizeof(host_cc_found)) {
			*out = found; // too long to keep: looked up again next time
			return Ok(NULL);
		}
		snprintf(host_cc_found, sizeof(host_cc_found), "%s", found);
	}
	*out = host_cc_found;
	return Ok(NULL);
}

void host_cc_reset(void)
{
	host_cc_found[0] = '\0';
}

const Toolchain *toolchain_find(const Project *proj, const char *name)
{
	for (Toolchain **it = proj->toolchains; name && it && *it; ++it) {
		if (strcmp((*it)->name, name) == 0) {
			return *it;
		}
	}
	return NULL;
}

static TargetOs triple_os(const char *triple)
{
	if (strstr(triple, "android")) {
		return OS_OTHER; // bionic, not this machine's libc
	}
	if (strstr(triple, "linux")) {
		return OS_LINUX;
	}
	if (strstr(triple, "darwin") || strstr(triple, "macos")) {
		return OS_MACOS;
	}
	if (strstr(triple, "windows") || strstr(triple, "mingw") || strstr(triple, "win32")) {
		return OS_WINDOWS;
	}
	return OS_OTHER; // bare metal, wasm: nothing here runs it
}

// The machine a compiler builds for, by asking it; false when it cannot say.
static bool compiler_triple(Arena *a, const char *cc, const char **out)
{
	FILE *p = popen(rnstr_sprintf(a, "%s -dumpmachine 2>/dev/null", cc), "r");
	char line[128] = "";
	if (p) {
		if (!fgets(line, sizeof(line), p)) {
			line[0] = '\0';
		}
		pclose(p);
	}
	line[strcspn(line, "\n")] = '\0';
	*out					  = line[0] ? rnstr_dup(a, line) : NULL;
	return *out != NULL;
}

// The CPU of a triple, by one name each.
static const char *triple_cpu(Arena *a, const char *triple)
{
	const char *cpu = rnstr_sv_dup(a, sv_new(triple, strcspn(triple, "-")));
	if (strcmp(cpu, "amd64") == 0) {
		return "x86_64";
	}
	return strcmp(cpu, "arm64") == 0 ? "aarch64" : cpu;
}

// CPUs one compiler can often switch between with a flag, such as -m32 or -march.
static const char *cpu_family(Arena *a, const char *triple)
{
	const char *cpu = triple_cpu(a, triple);
	if (strcmp(cpu, "x86_64") == 0 ||
		(strlen(cpu) == 4 && cpu[0] == 'i' && strcmp(cpu + 2, "86") == 0)) {
		return "x86";
	}
	static const char *const families[] = {"arm", "riscv", "mips", "powerpc"};
	for (usize i = 0; i < sizeof(families) / sizeof(families[0]); ++i) {
		if (strncmp(cpu, families[i], strlen(families[i])) == 0) {
			return families[i];
		}
	}
	return strncmp(cpu, "thumb", 5) == 0 ? "arm" : cpu;
}

// Whether two triples are plainly different machines, however each is spelled.
static bool other_machine(Arena *a, const char *x, const char *y)
{
	if (strcmp(cpu_family(a, x), cpu_family(a, y)) != 0) {
		return true;
	}
	// Bare metal and the like are left alone: a hosted compiler may build for them.
	TargetOs xos = triple_os(x);
	TargetOs yos = triple_os(y);
	return xos != OS_OTHER && yos != OS_OTHER && xos != yos;
}

static TargetOs host_os(void)
{
#if defined(__APPLE__)
	return OS_MACOS;
#elif defined(__linux__)
	return OS_LINUX;
#else
	return OS_OTHER;
#endif
}

TargetOs toolchain_os(const Toolchain *tc)
{
	if (!tc) {
		return host_os();
	}
	// A compiler alone, such as a gcc cross compiler, knows its own machine.
	arena_scratch(a, 512);
	const char *triple = tc->target;
	if (triple || (tc->cc && compiler_triple(&a, tc->cc, &triple))) {
		return triple_os(triple);
	}
	return host_os();
}

// Whether the toolchain's compiler takes --target: one the user did not name, or a
// clang, which may go by another name, such as `cc` on macOS or `zig cc`.
bool toolchain_takes_target_flag(const Toolchain *tc)
{
	if (!tc->cc || strstr(path_basename(tc->cc), "clang")) {
		return true;
	}
	arena_scratch(a, 512);
	FILE *p = popen(rnstr_sprintf(&a, "%s --version 2>/dev/null", tc->cc), "r");
	if (!p) {
		return false;
	}
	bool clang = false;
	char line[256];
	while (fgets(line, sizeof(line), p)) {
		clang = clang || strstr(line, "clang");
	}
	pclose(p);
	return clang;
}

const char *toolchain_foreign_triple(Arena *a, const Project *proj, const Toolchain *tc)
{
	// A compiler alone, such as a gcc cross compiler, knows its own machine.
	const char *triple = tc->target;
	if (!triple) {
		const char *cc = tc->cc ? tc->cc : (proj->cc && proj->cc[0]) ? proj->cc : NULL;
		Result found = cc ? Ok(NULL) : host_cc(a, &cc);
		// No compiler means no triple, and NULL already reads as "not foreign" to both
		// callers; the build itself reports the missing compiler with a proper error.
		result_free(&found);
		if (cc) {
			compiler_triple(a, cc, &triple);
		}
	}
	if (!triple) {
		return NULL;
	}
#if defined(__x86_64__)
	const char *host_cpu = "x86_64";
#elif defined(__aarch64__)
	const char *host_cpu = "aarch64";
#else
	const char *host_cpu = "";
#endif
	bool here = strcmp(triple_cpu(a, triple), host_cpu) == 0 && triple_os(triple) == host_os();
	return here ? NULL : triple;
}

/* Whether `cc` turns down --target, as gcc does. Read from what it says: with
 * --version, gcc complains and still succeeds. */
static bool rejects_target_flag(Arena *a, const char *cc, const char *target)
{
	const char *command =
		rnstr_sprintf(a, "%s --version --target=%s 2>&1 >/dev/null", cc, sh_quote(a, target));
	FILE *p = popen(command, "r");
	if (!p) {
		return false;
	}
	bool rejected = false;
	char line[512];
	while (fgets(line, sizeof(line), p)) {
		rejected = rejected || strstr(line, "--target");
	}
	pclose(p);
	return rejected;
}

Result toolchain_check(
	Arena *a, const Project *proj, const char *name, const Toolchain *tc, const char *cc
) {
	if (!name) {
		return Ok(NULL);
	}
	if (!tc) {
		const char *names = "";
		for (Toolchain **it = proj->toolchains; it && *it; ++it) {
			names = rnstr_sprintf(a, "%s%s%s", names, names[0] ? ", " : "", (*it)->name);
		}
		return Err(ERR_TOOLCHAIN_UNKNOWN, name, names[0] ? names : "none");
	}
	if (!tc->target && !tc->cc) {
		return Err(ERR_TOOLCHAIN_INCOMPLETE, name);
	}
	const char *program = NULL;
	if (tc->ar && !tool_exists(a, tc->ar, &program)) {
		return Err(ERR_TOOLCHAIN_AR_NOT_FOUND, name, program);
	}
	if (!tool_exists(a, cc, &program)) {
		return Err(ERR_TOOLCHAIN_CC_NOT_FOUND, name, program);
	}
	// A compiler not handed --target builds for its own machine, whatever .target says.
	const char *machine = NULL;
	if (tc->target && tc->cc && !toolchain_takes_target_flag(tc) &&
		compiler_triple(a, cc, &machine) && other_machine(a, machine, tc->target)) {
		return Err(ERR_TOOLCHAIN_CC_WRONG_MACHINE, name, tc->target, cc, machine);
	}
	// With no .cc of its own, the Project's compiler is handed --target.
	if (tc->target && !tc->cc && rejects_target_flag(a, cc, tc->target)) {
		return Err(ERR_TOOLCHAIN_CC_NO_TARGET, name, cc);
	}
	return Ok(NULL);
}
