#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1 // flock constants, hidden by _POSIX_C_SOURCE
#endif

#include "cache_internal.h"
#include "fs.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#ifdef _WIN32
#include "win_utf.h"
#include <io.h>
#else
#include <sys/file.h>
#include <unistd.h>
#endif

static Result lock_project(const char *project_dir, bool exclusive, CacheLock *out_lock)
{
	arena_scratch(a, 512);
	const char *dot_nour = rnstr_path(&a, project_dir, ".nour", NULL);
	Try(fs_create_dir(dot_nour));

	const char *path = rnstr_path(&a, dot_nour, "lock", NULL);
#ifdef _WIN32
	i32 fd = _wopen(win_wide(&a, path), _O_RDWR | _O_CREAT | _O_NOINHERIT, 0600);
#else
	i32 fd = open(path, O_RDWR | O_CREAT, 0644);
#endif
	if (fd < 0) {
		return Err(ERR_FILE_OPEN, path, strerror(errno));
	}
#ifdef _WIN32
	OVERLAPPED offset = {0};
	DWORD flags = exclusive ? LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY : 0;
	if (!LockFileEx((HANDLE)_get_osfhandle(fd), flags, 0, 1, 0, &offset)) {
#else
	if (flock(fd, exclusive ? LOCK_EX | LOCK_NB : LOCK_SH)) {
#endif
		close(fd);
		return Err(ERR_BUILD_RUNNING, project_dir);
	}
	out_lock->fd = fd;
	return Ok(NULL);
}

Result cache_lock_build(const char *project_dir, CacheLock *out_lock)
{
	return lock_project(project_dir, false, out_lock);
}

Result cache_lock_exclusive(const char *project_dir, CacheLock *out_lock)
{
	return lock_project(project_dir, true, out_lock);
}

void cache_unlock(CacheLock *lock)
{
	if (lock->fd >= 0) {
		close(lock->fd); // closing drops the lock
		lock->fd = -1;
	}
}
