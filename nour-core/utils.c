#include "utils.h"
#include "str.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

const char *section_banner(const char *name)
{
	static _Thread_local char buf[256];
	snprintf(buf, sizeof(buf), "\n// ─────────────────── %s ───────────────────\n", name);
	return buf;
}

/* Profile names label directories and shell commands: allow only safe
 * identifier-ish characters so they can never inject into either. */
bool is_valid_profile(const char *name)
{
	if (!name || !name[0])
		return false;
	for (const char *p = name; *p; ++p) {
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
			  *p == '_' || *p == '-')) {
			return false;
		}
	}
	return true;
}

const char *path_dirname(Arena *a, const char *path)
{
	const char *base = path_basename(path);
	if (base == path)
		return ".";
	const char *slash = base - 1;
#ifdef _WIN32
	if (slash - path == 2 && path[1] == ':')
		return rnstr_sv_dup(a, sv_new(path, 3));
#endif
	if (slash == path) {
		return "/";
	}
	return rnstr_sv_dup(a, sv_new(path, (usize)(slash - path)));
}

const char *path_normalize(Arena *a, const char *path)
{
	usize len = strlen(path);
	StrView *segs = arena_alloc(a, (len / 2 + 1) * sizeof(*segs));
	usize n = 0;
	const char *root = path;
#ifdef _WIN32
	char *normalized = rnstr_dup(a, path);
	for (char *p = normalized; *p; ++p) {
		if (*p == '\\')
			*p = '/';
	}
	root = normalized;
	if (isalpha((u8)root[0]) && root[1] == ':' && root[2] == '/')
		root += 2;
	else if (root[0] == '/' && root[1] == '/')
		root++;
#endif
	bool absolute = root[0] == '/';
	for (const char *p = root; *p;) {
		const char *slash = strchr(p, '/');
		usize seg_len = slash ? (usize)(slash - p) : strlen(p);
		StrView seg = sv_new(p, seg_len);
		if (sv_eq_cstr(seg, "..")) {
			if (n > 0 && !sv_eq_cstr(segs[n - 1], "..")) {
				n--;
			} else if (!absolute) { // above the root, `..` stays at the root
				segs[n++] = seg;
			}
		} else if (seg_len > 0 && !sv_eq_cstr(seg, ".")) {
			segs[n++] = seg;
		}
		p += seg_len + (slash ? 1 : 0);
	}

	char *out = arena_alloc(a, len + 2);
	usize o = 0;
#ifdef _WIN32
	o = (usize)(root - normalized);
	memcpy(out, normalized, o);
#endif
	if (absolute) {
		out[o++] = '/';
	}
	for (usize i = 0; i < n; i++) {
		if (i > 0) {
			out[o++] = '/';
		}
		memcpy(out + o, segs[i].data, segs[i].len);
		o += segs[i].len;
	}
	if (o == 0) {
		out[o++] = '.';
	}
	out[o] = '\0';
	return out;
}

bool is_valid_name(const char *name)
{
	if (!name || (!isalpha((unsigned char)*name) && *name != '_'))
		return false;
	for (const char *p = name + 1; *p; ++p) {
		if (!is_ident_char(*p))
			return false;
	}
	return true;
}

void parse_semver(const char *version, i32 *major, i32 *minor, i32 *patch)
{
	*major = 0;
	*minor = 0;
	*patch = 0;
	if (!version || !*version)
		return;

	StrView sv = sv_trim(sv_fromc(version));
	if (sv_starts(sv, SV("v")) || sv_starts(sv, SV("V"))) {
		sv = sv_sub(sv, 1, sv.len - 1);
	}

	StrView maj_sv, rem1;
	if (sv_split(sv, '.', &maj_sv, &rem1)) {
		*major = (i32)strtol(maj_sv.data, NULL, 10);
		StrView min_sv, patch_sv;
		if (sv_split(rem1, '.', &min_sv, &patch_sv)) {
			*minor = (i32)strtol(min_sv.data, NULL, 10);
			*patch = (i32)strtol(patch_sv.data, NULL, 10);
		} else {
			*minor = (i32)strtol(rem1.data, NULL, 10);
		}
	} else {
		*major = (i32)strtol(sv.data, NULL, 10);
	}
}

void sanitize_macro_name(const char *src, char *dst, usize cap)
{
	if (!src || !dst || cap == 0)
		return;
	usize i = 0;
	for (; src[i] && i < cap - 1; ++i) {
		char c = src[i];
		dst[i] = (c == '-' || c == '.' || c == ' ') ? '_' : toupper((unsigned char)c);
	}
	dst[i] = '\0';
}

const char *sh_quote(Arena *a, const char *s)
{
	if (!s)
		s = "";
	usize n = strlen(s);

#ifdef _WIN32
	// CRT argument decoding halves backslashes before a quote, including the closing one.
	char *out = arena_alloc_align(a, n * 2 + 3, 1);
	char *p = out;
	*p++	  = '"';
	for (usize i = 0; i < n;) {
		usize start = i;
		while (s[i] == '\\')
			i++;
		usize count = i - start;
		if (!s[i] || s[i] == '"')
			count *= 2;
		memset(p, '\\', count);
		p += count;
		if (s[i] == '"')
			*p++ = '\\';
		if (s[i])
			*p++ = s[i++];
	}
	*p++ = '"';
	*p	 = '\0';
	return out;
#else
	// Worst case: every byte is a quote, each expanded to '\'' (4 bytes).
	char *out = arena_alloc_align(a, n * 4 + 4, 1);
	if (!out)
		return "''";

	char *p = out;
	*p++	= '\'';
	for (usize i = 0; i < n; ++i) {
		if (s[i] == '\'') {
			memcpy(p, "'\\''", 4);
			p += 4;
		} else {
			*p++ = s[i];
		}
	}
	*p++ = '\'';
	*p	 = '\0';
	return out;
#endif
}

const char *quote_paths(Arena *a, const char **paths, usize count)
{
	strbuf_open(a);
	for (usize i = 0; i < count; ++i) {
		strbuf_printf(a, " %s", sh_quote(a, paths[i]));
	}
	return strbuf_finish(a);
}

f64 time_ms(void)
{
#ifdef _WIN32
	return (f64)GetTickCount64();
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (f64)ts.tv_sec * 1000.0 + (f64)ts.tv_nsec / 1000000.0;
#endif
}
