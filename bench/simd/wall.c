/* The best wall-clock time of a command over RUNS runs, stdin from a file
 * (bench/simd/run.sh, docs/simd.md §11): wall RUNS FILE CMD... prints
 * "SECONDS USER SYS" of the fastest run, the command's stdout to
 * /dev/null. Built with the host's C compiler; nothing of it is Mote's. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static double tv(struct timeval t)
{
	return (double)t.tv_sec + (double)t.tv_usec / 1e6;
}

int main(int argc, char **argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: wall RUNS FILE CMD...\n");
		return 2;
	}
	int runs = atoi(argv[1]);
	double best = 1e30, bu = 0, bs = 0;
	for (int r = 0; r < runs; r++) {
		int in = open(argv[2], O_RDONLY);
		if (in < 0) {
			perror(argv[2]);
			return 2;
		}
		double t0 = now();
		pid_t pid = fork();
		if (pid == 0) {
			dup2(in, 0);
			int out = open("/dev/null", O_WRONLY);
			dup2(out, 1);
			execv(argv[3], argv + 3);
			_exit(127);
		}
		int st;
		struct rusage ru;
		wait4(pid, &st, 0, &ru);
		double t = now() - t0;
		close(in);
		if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
			fprintf(stderr, "wall: %s failed\n", argv[3]);
			return 1;
		}
		if (t < best) {
			best = t;
			bu = tv(ru.ru_utime);
			bs = tv(ru.ru_stime);
		}
	}
	printf("%.4f %.4f %.4f\n", best, bu, bs);
	return 0;
}
