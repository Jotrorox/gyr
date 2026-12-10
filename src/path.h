/* Absolute paths: "/..." on POSIX, and on Windows also "X:/..." or "X:\..."
 * (what realpath and getcwd give there). */

#ifndef GYR_PATH_H
#define GYR_PATH_H

#include <string.h>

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
