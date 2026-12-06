#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1 // flock constants, hidden by _POSIX_C_SOURCE
#endif

#include "cache_internal.h"
#include "fs.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

static Result lock_project(const char *project_dir, i32 operation, CacheLock *out_lock)
{
	arena_scratch(a, 512);
	const char *dot_nour = rnstr_path(&a, project_dir, ".nour", NULL);
	Try(fs_create_dir(dot_nour));

	const char *path = rnstr_path(&a, dot_nour, "lock", NULL);
	i32 fd = open(path, O_RDWR | O_CREAT, 0644);
	if (fd < 0) {
		return Err(ERR_FILE_OPEN, path, strerror(errno));
	}
	if (flock(fd, operation)) {
		close(fd);
		return Err(ERR_BUILD_RUNNING, project_dir);
	}
	out_lock->fd = fd;
	return Ok(NULL);
}

Result cache_lock_build(const char *project_dir, CacheLock *out_lock)
{
	return lock_project(project_dir, LOCK_SH, out_lock);
}

Result cache_lock_exclusive(const char *project_dir, CacheLock *out_lock)
{
	return lock_project(project_dir, LOCK_EX | LOCK_NB, out_lock);
}

void cache_unlock(CacheLock *lock)
{
	if (lock->fd >= 0) {
		close(lock->fd); // closing drops the lock
		lock->fd = -1;
	}
}
