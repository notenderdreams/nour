#pragma once

#ifdef _WIN32
#include "arena.h"

#include <wchar.h>
#include <windows.h>

// Nour keeps paths and command arguments in UTF-8, converting only at the OS boundary.
static inline wchar_t *win_wide(Arena *a, const char *s)
{
	i32 n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
	if (!n) {
		return L"";
	}
	wchar_t *buf = arena_alloc(a, (usize)n * sizeof(*buf));
	MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, buf, n);
	return buf;
}

static inline char *win_utf8(Arena *a, const wchar_t *s)
{
	i32 n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
	char *buf = arena_alloc(a, n ? (usize)n : 1);
	if (!n) {
		buf[0] = '\0';
	} else {
		WideCharToMultiByte(CP_UTF8, 0, s, -1, buf, n, NULL, NULL);
	}
	return buf;
}
#endif
