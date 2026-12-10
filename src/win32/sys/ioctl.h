/* <sys/ioctl.h> for gyr built with MSVC (src/win32/msvc.h): the modem
 * line requests serial code makes; ioctl fails (ENOSYS). */
#ifndef GYR_WIN32_SYS_IOCTL_H
#define GYR_WIN32_SYS_IOCTL_H

#define TIOCMGET 0x5415
#define TIOCMBIS 0x5416
#define TIOCMBIC 0x5417
#define TIOCMSET 0x5418
#define TIOCM_DTR 0x002
#define TIOCM_RTS 0x004
#define FIONREAD 0x541B

int ioctl(int fd, unsigned long req, ...);

#endif
