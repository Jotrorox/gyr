/* <sys/select.h> for gyr built with MSVC (src/win32/msvc.h): select over
 * poll (src/win32/posix.c), so files and pipes; no sockets. */
#ifndef GYR_WIN32_SYS_SELECT_H
#define GYR_WIN32_SYS_SELECT_H

#ifndef _TIMEVAL_DEFINED
#define _TIMEVAL_DEFINED
struct timeval {
	long tv_sec;
	long tv_usec;
};
#endif

#define FD_SETSIZE 64
typedef struct {
	unsigned count;
	int fds[FD_SETSIZE];
} fd_set;

#define FD_ZERO(s) ((s)->count = 0)
#define FD_SET(fd, s) ((s)->count < FD_SETSIZE ? (void)((s)->fds[(s)->count++] = (fd)) : (void)0)
int gyr_fd_isset(int fd, const fd_set *s);
#define FD_ISSET(fd, s) gyr_fd_isset(fd, s)

int select(int n, fd_set *rd, fd_set *wr, fd_set *ex, struct timeval *tv);

#endif
