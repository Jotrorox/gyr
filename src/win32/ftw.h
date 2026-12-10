/* <ftw.h> for gyr built with MSVC (src/win32/msvc.h): nftw over opendir
 * (src/win32/posix.c), depth first or not; no links to follow. */
#ifndef GYR_WIN32_FTW_H
#define GYR_WIN32_FTW_H

#include <sys/stat.h>

#define FTW_F 0
#define FTW_D 1
#define FTW_DNR 2
#define FTW_NS 3
#define FTW_DP 5

#define FTW_PHYS 1
#define FTW_DEPTH 8

struct FTW {
	int base;
	int level;
};

int nftw(const char *path, int (*fn)(const char *, const struct stat *, int, struct FTW *), int fds,
	 int flags);

#endif
