/* The host's clock for test/hw/selftest.sh (docs/hw.md §15): how long a
 * board's BOOTSEL drive takes to come back, to the millisecond, which a
 * POSIX shell cannot time. C11 and POSIX, built by the script with cc.
 *
 *   selftest_wait back MS DIR...   waits until one of the DIRs holds an
 *                                  INFO_UF2.TXT (the boot ROM's drive is
 *                                  mounted there; also "DIR 1" to "DIR 3",
 *                                  where macOS mounts a volume whose old
 *                                  mount point is still there), polling
 *                                  every 20 ms; prints "SECONDS DIR"
 *                                  (seconds since it started, three
 *                                  decimals) and exits 0, or exits 1
 *                                  after MS milliseconds
 *   selftest_wait sleep MS         sleeps MS milliseconds
 *   selftest_wait now              prints the monotonic clock in
 *                                  milliseconds
 *   selftest_wait at MS SRC DST    renames SRC to DST once the clock
 *                                  reads MS (from "now"): --dry-run's
 *                                  board brings its drive back on time
 *                                  however long a loaded machine takes to
 *                                  start this program
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void nap(long ms)
{
	struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
	while (nanosleep(&t, &t) != 0)
		;
}

static int mounted(const char *dir)
{
	char path[4096];
	if (snprintf(path, sizeof path, "%s/INFO_UF2.TXT", dir) >= (int)sizeof path)
		return 0;
	return access(path, R_OK) == 0;
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "sleep")) {
		nap(atol(argv[2]));
		return 0;
	}
	if (argc == 2 && !strcmp(argv[1], "now")) {
		printf("%.0f\n", now() * 1000.0);
		return 0;
	}
	if (argc == 5 && !strcmp(argv[1], "at")) {
		long left = (long)(atof(argv[2]) - now() * 1000.0);
		if (left > 0)
			nap(left);
		if (rename(argv[3], argv[4]) != 0) {
			fprintf(stderr, "selftest_wait: rename %s to %s: %s\n", argv[3], argv[4],
				strerror(errno));
			return 1;
		}
		return 0;
	}
	if (argc < 4 || strcmp(argv[1], "back") != 0) {
		fprintf(stderr, "usage: selftest_wait back MS DIR... | sleep MS | now | at MS SRC DST\n");
		return 2;
	}
	double t0 = now(), limit = atof(argv[2]) / 1000.0;
	for (;;) {
		for (int k = 3; k < argc; k++)
			for (int n = 0; n <= 3; n++) {
				char d[4096];
				if (n)
					snprintf(d, sizeof d, "%s %d", argv[k], n);
				else
					snprintf(d, sizeof d, "%s", argv[k]);
				if (mounted(d)) {
					printf("%.3f %s\n", now() - t0, d);
					return 0;
				}
			}
		if (now() - t0 >= limit)
			return 1;
		nap(20);
	}
}
