#include "fs.h"
#include "arena.h"
#include "utils.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool fs_file_exists(const char *path)
{
	struct stat st;
	return (stat(path, &st) == 0 && S_ISREG(st.st_mode));
}

bool fs_dir_exists(const char *path)
{
	struct stat st;
	return (stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

Result fs_create_dir(const char *path)
{
	if (fs_dir_exists(path))
		return Ok(NULL);

	arena_scratch(a, 256);
	const char *cmd = rnstr_sprintf(&a, "mkdir -p %s", sh_quote(&a, path));
	i32 ret = system(cmd);

	if (ret != 0) {
		return Err(ERR_DIR_CREATE, path);
	}
	return Ok(NULL);
}

Result fs_write_file(const char *path, const char *content)
{
	FILE *f = fopen(path, "w");
	if (!f) {
		return Err(ERR_FILE_OPEN, path, strerror(errno));
	}
	defer(fclose, f);

	if (content && fputs(content, f) == EOF) {
		return Err(ERR_FILE_WRITE, path);
	}
	return Ok(NULL);
}

Result fs_remove_dir(const char *path)
{
	if (!fs_dir_exists(path))
		return Ok(NULL);

	arena_scratch(a, 256);
	const char *cmd = rnstr_sprintf(&a, "rm -rf %s", sh_quote(&a, path));
	i32 ret = system(cmd);

	if (ret != 0) {
		return Err(ERR_FILE_REMOVE, path);
	}
	return Ok(NULL);
}

static int by_name(const void *x, const void *y)
{
	return strcmp(*(const char *const *)x, *(const char *const *)y);
}

Result fs_list_dir(Arena *a, const char *path, const char ***out_names, usize *out_count)
{
	*out_names = NULL;
	*out_count = 0;

	DIR *d = opendir(path);
	if (!d) {
		return (errno == ENOENT) ? Ok(NULL) : Err(ERR_FILE_READ, path, strerror(errno));
	}

	usize cap = 16;
	const char **names = arena_alloc(a, cap * sizeof(*names));
	usize count = 0;
	for (struct dirent *e; (e = readdir(d));) {
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
			continue;
		}
		if (count == cap) {
			const char **grown = arena_alloc(a, cap * 2 * sizeof(*grown));
			memcpy(grown, names, count * sizeof(*names));
			names = grown;
			cap *= 2;
		}
		names[count++] = rnstr_dup(a, e->d_name);
	}
	closedir(d);

	qsort(names, count, sizeof(*names), by_name);
	*out_names = names;
	*out_count = count;
	return Ok(NULL);
}
