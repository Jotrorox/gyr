/* <unistd.h> for gyr built with MSVC (src/win32/msvc.h): the UCRT's io.h
 * and direct.h under their POSIX names. */
#ifndef GYR_WIN32_UNISTD_H
#define GYR_WIN32_UNISTD_H

#include <direct.h>
#include <io.h>
#include <process.h>
#include <stdio.h>

#define F_OK 0
#define W_OK 2
#define R_OK 4
#define X_OK 0

#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

#include <fcntl.h>

/* <fcntl.h>: fcntl's queries, enough to ask whether a descriptor is open;
 * pipe() makes ends no child inherits, so close-on-exec is already so. */
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#define FD_CLOEXEC 1
#define O_NONBLOCK 0x10000
#define O_NOCTTY 0
#define O_CLOEXEC 0
int fcntl(int fd, int cmd, ...);

/* Not inherited: gyr_spawn hands a child the ends it names. */
#define pipe(fd) _pipe(fd, 65536, _O_BINARY | _O_NOINHERIT)
#define fsync(fd) _commit(fd)
#define ftruncate(fd, n) _chsize_s(fd, n)

/* Starts argv (argv[0] a path, or with path set a name looked up on PATH)
 * in place of fork and exec, its stdin, stdout and stderr the descriptors
 * fd0, fd1 and fd2 (-1: this process's own). Its pid for waitpid and kill,
 * or -1 (errno ENOENT when the program is not there). */
pid_t gyr_spawn(const char *const *argv, int path, int fd0, int fd1, int fd2);

#endif
