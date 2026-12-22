/* Absolute paths: "/..." on POSIX, and on Windows also "X:/..." or "X:\..."
 * (what realpath and getcwd give there). */

#ifndef GYR_PATH_H
#define GYR_PATH_H

#include <string.h>

#ifndef _WIN32
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

/* Find a bare executable name as the shell does, including relative and
 * empty PATH entries. The driver and cache must agree on which gyr ran. */
static inline int path_executable(const char *name, char *out, size_t cap)
{
	size_t len = strlen(name);
	for (const char *p = getenv("PATH"); p;) {
		const char *end = strchr(p, ':');
		size_t n = end ? (size_t)(end - p) : strlen(p);
		size_t prefix = n ? n + 1 : 0;
		if (prefix < cap && len < cap - prefix) {
			if (n) {
				memcpy(out, p, n);
				out[n] = '/';
			}
			memcpy(out + prefix, name, len + 1);
			struct stat st;
			if (stat(out, &st) == 0 && S_ISREG(st.st_mode) && access(out, X_OK) == 0)
				return 1;
		}
		p = end ? end + 1 : NULL;
	}
	return 0;
}
#endif

/* The length of the path's root ("/" is 1, "C:/" is 3), or 0 when the path
 * is relative. */
static inline size_t path_root_len(const char *p)
{
	if (!p)
		return 0;
	if (p[0] == '/')
		return 1;
#ifdef _WIN32
	if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' &&
	    (p[2] == '/' || p[2] == '\\'))
		return 3;
#endif
	return 0;
}

static inline int path_is_abs(const char *p)
{
	return path_root_len(p) != 0;
}

/* Both paths are absolute and on one root, so one can be made relative to
 * the other: always on POSIX, the same drive on Windows. */
static inline int path_same_root(const char *a, const char *b)
{
	size_t n = path_root_len(a);
	if (!n || n != path_root_len(b))
		return 0;
	return n == 1 || ((a[0] | 32) == (b[0] | 32));
}

#endif
