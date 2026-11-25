/* bench/goose/wall.c: whole-process wall-clock time, as Goose's
 * bench/run_bench.py measures it (task 71, bench/goose/results.md).
 *
 *     wall WARM REPS OUT PROG [ARG...]
 *
 * runs PROG WARM times (discarded: a fresh image is paged in and, on
 * macOS, checked on its first runs), then REPS times, each a process of
 * its own with stdout into OUT (the last run's stays there) and stderr
 * inherited; prints the best time in ms (three decimals) and every time
 * after it. Exits 1 when a run fails. C11 and POSIX only; run.sh builds it
 * into a temporary directory. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static int run(const char *out, char **argv, double *ms)
{
	double t0 = now_ms();
	pid_t pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd < 0 || dup2(fd, 1) < 0)
			_exit(126);
		close(fd);
		execv(argv[0], argv);
		_exit(127);
	}
	int st = 0;
	while (waitpid(pid, &st, 0) < 0)
		;
	*ms = now_ms() - t0;
	return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
}

int main(int argc, char **argv)
{
	if (argc < 5) {
		fprintf(stderr, "usage: wall WARM REPS OUT PROG [ARG...]\n");
		return 2;
	}
	int warm = atoi(argv[1]), reps = atoi(argv[2]);
	double best = 0, t[64];
	if (reps < 1 || reps > 64 || warm < 0)
		return 2;
	for (int i = 0; i < warm + reps; i++) {
		double ms;
		if (run(argv[3], argv + 4, &ms) != 0) {
			fprintf(stderr, "wall: %s failed\n", argv[4]);
			return 1;
		}
		if (i >= warm) {
			t[i - warm] = ms;
			if (i == warm || ms < best)
				best = ms;
		}
	}
	printf("%.3f", best);
	for (int i = 0; i < reps; i++)
		printf(" %.3f", t[i]);
	printf("\n");
	return 0;
}
