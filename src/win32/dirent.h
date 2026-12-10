/* <dirent.h> for gyr built with MSVC (src/win32/msvc.h), over
 * FindFirstFileA in src/win32/posix.c. d_type is filled (DT_DIR, DT_REG). */
#ifndef GYR_WIN32_DIRENT_H
#define GYR_WIN32_DIRENT_H

#define DT_UNKNOWN 0
#define DT_DIR 4
#define DT_REG 8
#define DT_LNK 10

struct dirent {
	unsigned char d_type;
	char d_name[260];
};

typedef struct gyr_dir DIR;

DIR *opendir(const char *path);
struct dirent *readdir(DIR *d);
int closedir(DIR *d);

#endif
