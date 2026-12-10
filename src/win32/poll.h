/* <poll.h> for gyr built with MSVC (src/win32/msvc.h): pipes (PeekNamedPipe)
 * and other descriptors, always ready, by looking every millisecond; no
 * fds is a sleep. Sockets are not polled. */
#ifndef GYR_WIN32_POLL_H
#define GYR_WIN32_POLL_H

#define POLLIN 0x001
#define POLLPRI 0x002
#define POLLOUT 0x004
#define POLLERR 0x008
#define POLLHUP 0x010
#define POLLNVAL 0x020

struct pollfd {
	int fd;
	short events;
	short revents;
};

typedef unsigned long nfds_t;

int poll(struct pollfd *fds, nfds_t n, int timeout_ms);

#endif
