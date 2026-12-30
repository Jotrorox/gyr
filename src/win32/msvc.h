/* Force-included (/FI) into every translation unit when gyr is built with
 * MSVC on Windows (meson.build): the GCC and Clang builtins and attributes
 * the compiler uses, and the few POSIX names the UCRT spells differently.
 * The POSIX headers MSVC lacks (unistd.h, dirent.h, ...) are the other files
 * of src/win32/, which is on the include path only in that build; their
 * functions are in src/win32/posix.c. Nothing here is seen by a gcc or
 * clang build. */
#ifndef GYR_WIN32_MSVC_H
#define GYR_WIN32_MSVC_H

#define _CRT_RAND_S   /* rand_s in <stdlib.h>, for rsa_random */

#include <direct.h>
#include <intrin.h>
#include <io.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>

#define __attribute__(x)

/* MSVC's <stddef.h> has max_align_t only in C++. 16 bytes, as on the other
 * x86-64 hosts: arena.c aligns every object to it, and a jmp_buf (XMM
 * registers) or an alignas(16) struct needs that much. */
typedef struct {
	_Alignas(16) long long a;
	long double b;
} max_align_t;

typedef intptr_t ssize_t;
typedef int pid_t;
typedef unsigned short mode_t_gyr;
#define mode_t mode_t_gyr

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static __inline int gyr_ctz32(uint32_t x) {
	unsigned long i;
	_BitScanForward(&i, x);
	return (int)i;
}
static __inline int gyr_ctz64(uint64_t x) {
	unsigned long i;
	_BitScanForward64(&i, x);
	return (int)i;
}
static __inline int gyr_clz32(uint32_t x) {
	unsigned long i;
	_BitScanReverse(&i, x);
	return 31 - (int)i;
}
static __inline int gyr_clz64(uint64_t x) {
	unsigned long i;
	_BitScanReverse64(&i, x);
	return 63 - (int)i;
}
static __inline int gyr_popcount64(uint64_t x) {
	x = x - ((x >> 1) & 0x5555555555555555ull);
	x = (x & 0x3333333333333333ull) + ((x >> 2) & 0x3333333333333333ull);
	x = (x + (x >> 4)) & 0x0f0f0f0f0f0f0f0full;
	return (int)((x * 0x0101010101010101ull) >> 56);
}

#define __builtin_ctz(x) gyr_ctz32((uint32_t)(x))
#define __builtin_ctzl(x) gyr_ctz32((uint32_t)(x))
#define __builtin_ctzll(x) gyr_ctz64((uint64_t)(x))
#define __builtin_clz(x) gyr_clz32((uint32_t)(x))
#define __builtin_clzl(x) gyr_clz32((uint32_t)(x))
#define __builtin_clzll(x) gyr_clz64((uint64_t)(x))
#define __builtin_popcount(x) gyr_popcount64((uint32_t)(x))
#define __builtin_popcountl(x) gyr_popcount64((uint32_t)(x))
#define __builtin_popcountll(x) gyr_popcount64((uint64_t)(x))
#define __builtin_expect(x, y) (x)
#define __builtin_ldexp(x, e) ldexp(x, e)
#define __builtin_unreachable() __assume(0)
#define __builtin_trap() __debugbreak()

/* <sys/stat.h> */
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif
#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#define S_ISLNK(m) 0
#define S_ISCHR(m) (((m) & _S_IFMT) == _S_IFCHR)
#define S_ISFIFO(m) 0
#define S_ISSOCK(m) 0
/* stat as POSIX's reads a path: a drive alone ("C:") is its root, and a
 * trailing slash names the directory, both of which the UCRT's refuses.
 * Only a call is renamed: struct stat stays. */
int gyr_stat(const char *path, struct stat *st);
long gyr_mtime_nsec(const char *path);
#define stat(p, s) gyr_stat(p, s)
#define lstat stat
#define mkdir(p, m) _mkdir(p)
/* futimens(fd, NULL) alone, which gyr makes: now, on a descriptor opened
 * to read too (the UCRT's _futime wants one opened to write). */
int gyr_touch_fd(int fd);
#define futimens(fd, t) ((void)(t), gyr_touch_fd(fd))
#define S_IRWXU 0700
#define S_IRUSR 0400
#define S_IWUSR 0200
#define S_IXUSR 0100
#define S_IRWXG 0070
#define S_IRGRP 0040
#define S_IWGRP 0020
#define S_IXGRP 0010
#define S_IRWXO 0007
#define S_IROTH 0004
#define S_IWOTH 0002
#define S_IXOTH 0001

/* <time.h>: the UCRT has struct timespec and timespec_get, not these. */
#include <time.h>
typedef int clockid_t;
#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
int clock_gettime(clockid_t clk, struct timespec *ts);
int nanosleep(const struct timespec *req, struct timespec *rem);

/* <signal.h>: the UCRT's signal(), under sigaction's form; kill() ends a
 * process gyr_spawn started (TerminateProcess) whatever the signal, and a
 * negative pid (a process group) is the process itself. */
#include <signal.h>
#define SIGKILL 9
#define SIGQUIT 3
#define SIGHUP 1
#define SIGPIPE 13
#define SIGALRM 14
typedef int sigset_t;
struct sigaction {
	void (*sa_handler)(int);
	sigset_t sa_mask;
	int sa_flags;
};
#define SA_RESTART 0
#define sigemptyset(s) (*(s) = 0, 0)
int sigaction(int sig, const struct sigaction *sa, struct sigaction *old);
int kill(pid_t pid, int sig);
const char *strsignal(int sig);

/* <stdio.h>: rename replaces what is there, as POSIX's does (MoveFileEx),
 * and remove takes an empty directory too. */
#include <stdio.h>
int gyr_rename(const char *from, const char *to);
int gyr_remove(const char *path);
#define rename gyr_rename
#define remove gyr_remove

/* open_memstream over a temporary file, whose bytes fclose copies into
 * *buf (malloc'd) and *size, as POSIX's does at its close. */
FILE *open_memstream(char **buf, size_t *size);
int gyr_fclose(FILE *f);
#define fclose gyr_fclose

/* $TMPDIR and $HOME set when Windows has not, and a crash's stack printed
 * (src/win32/posix.c runs it before main). */
void gyr_win32_init(void);

#define popen _popen
#define pclose _pclose

/* POSIX functions of src/win32/posix.c the UCRT has no form of. */
char *realpath(const char *path, char *resolved);
/* This program's own path (GetModuleFileName): argv[0] names it only as it
 * was typed (no .exe, no directory when found on PATH). */
int gyr_exe_path(char *buf, size_t cap);
/* 1 when paths a and b name the same file (its volume and file index), 0
 * when not or when either cannot be opened: the UCRT's stat gives every
 * file st_ino 0. */
int gyr_same_file(const char *a, const char *b);
/* True for file links and directory junctions. UCRT stat follows both. */
int gyr_is_reparse_point(const char *path);
/* getcwd with forward slashes, as realpath gives, so a path can be compared
 * with or made relative to it. */
char *gyr_getcwd(char *buf, size_t size);
#define getcwd(b, n) gyr_getcwd(b, n)
/* open and fopen of /dev/null open NUL. */
int gyr_open(const char *path, int flags, ...);
FILE *gyr_fopen(const char *path, const char *mode);
#define open(...) gyr_open(__VA_ARGS__)
#define fopen(p, m) gyr_fopen(p, m)
char *mkdtemp(char *tmpl);
int mkstemp(char *tmpl);
int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);

#endif
