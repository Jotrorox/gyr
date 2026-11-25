#ifndef MOTE_CHECK_H
#define MOTE_CHECK_H

/* Minimal unit-test helpers. A test executable exits non-zero if any
 * CHECK failed. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int check_failures;

#define CHECK(cond)                                                          \
	do {                                                                 \
		if (!(cond)) {                                               \
			fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
				__LINE__, #cond);                            \
			check_failures++;                                    \
		}                                                            \
	} while (0)

#define CHECK_DONE()                                                         \
	(check_failures ? (fprintf(stderr, "%d check(s) failed\n", check_failures), 1) : 0)

/* The directory a test writes its files in: $TMPDIR without its trailing
 * slash, else /tmp. A test removes what it writes there ("no leftovers",
 * AGENTS.md). */
static inline const char *check_tmp(void)
{
	static char buf[512];
	const char *t = getenv("TMPDIR");
	if (!t || !*t)
		t = "/tmp";
	size_t n = strlen(t);
	while (n > 1 && t[n - 1] == '/')
		n--;
	if (n >= sizeof buf)
		return "/tmp";
	memcpy(buf, t, n);
	buf[n] = 0;
	return buf;
}

#endif
