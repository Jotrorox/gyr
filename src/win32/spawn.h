/* <spawn.h> for gyr built with MSVC (src/win32/msvc.h): posix_spawnp with
 * no file actions or attributes, over gyr_spawn (src/win32/posix.c). */
#ifndef GYR_WIN32_SPAWN_H
#define GYR_WIN32_SPAWN_H

typedef struct gyr_spawn_actions posix_spawn_file_actions_t;
typedef struct gyr_spawn_attr posix_spawnattr_t;

int posix_spawnp(pid_t *pid, const char *file, const posix_spawn_file_actions_t *actions,
		 const posix_spawnattr_t *attr, char *const argv[], char *const envp[]);

#endif
