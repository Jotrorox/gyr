/* <sys/wait.h> for gyr built with MSVC (src/win32/msvc.h): waitpid over
 * the processes gyr_spawn (src/win32/posix.c) started. A status is the exit
 * code; a process ended by kill(), or by an exception (0xC0000005, ...),
 * reads as ended by a signal. */
#ifndef GYR_WIN32_SYS_WAIT_H
#define GYR_WIN32_SYS_WAIT_H

#define WNOHANG 1

#define WIFSIGNALED(s) (((s) & 0x10000) != 0)
#define WTERMSIG(s) ((s) & 0x7f)
#define WIFEXITED(s) (!WIFSIGNALED(s))
#define WEXITSTATUS(s) ((s) & 0xff)

pid_t waitpid(pid_t pid, int *status, int flags);

#endif
