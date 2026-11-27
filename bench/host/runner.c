/* bench/host/runner.c: the timing loop of bench/host/run.sh (Phase 4 task
 * 87, docs/host.md §20).
 *
 *   runner MODE RUNS IN DIR NAME=PROG [NAME=PROG...]
 *
 * runs each PROG (an executable, no arguments) twice as a warm-up and then
 * RUNS times, the programs taking turns run by run, so that whatever else
 * the machine does falls on all of them alike. MODE `ns`: a run's time is
 * the `ns N` line the program writes on its stderr (its own clock around
 * its kernel); MODE `wall`: the whole process, fork to wait, by
 * CLOCK_MONOTONIC. Each run's stdin is the file IN (`-`: /dev/null), its
 * stdout DIR/NAME.out and its stderr DIR/NAME.err, rewritten by every run;
 * a run that exits other than 0, dies, or (in `ns` mode) writes no `ns`
 * line ends the runner with status 1.
 *
 * It prints a line per program, in the order given,
 *
 *   NAME MEDIAN_NS MIN_NS MAX_NS SPREAD_PERMILLE
 *
 * with mote bench's numbers (docs/tools.md §2.9): the median (of an even
 * count the mean of the two middle runs, rounded down) and the spread,
 * (max - min) / median, in tenths of a percent. run.sh applies mote
 * bench's tolerance rule to the spread. C11 and POSIX. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PROGS_MAX 8
#define RUNS_MAX 200

static uint64_t now_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static int redirect(const char *path, int fd, int flags)
{
	int f = open(path, flags, 0644);
	if (f < 0)
		return -1;
	if (dup2(f, fd) < 0)
		return -1;
	close(f);
	return 0;
}

/* One run of prog; its time in *ns. 0 on success. */
static int run_once(const char *mode, const char *prog, const char *in, const char *out,
		    const char *err, uint64_t *ns)
{
	uint64_t t0 = now_ns();
	pid_t pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		if (redirect(strcmp(in, "-") == 0 ? "/dev/null" : in, 0, O_RDONLY) < 0 ||
		    redirect(out, 1, O_WRONLY | O_CREAT | O_TRUNC) < 0 ||
		    redirect(err, 2, O_WRONLY | O_CREAT | O_TRUNC) < 0)
			_exit(127);
		execl(prog, prog, (char *)0);
		_exit(127);
	}
	int st;
	if (waitpid(pid, &st, 0) < 0)
		return -1;
	uint64_t t1 = now_ns();
	if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
		fprintf(stderr, "runner: %s ended with %s %d\n", prog,
			WIFEXITED(st) ? "status" : "signal", WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st));
		return -1;
	}
	if (strcmp(mode, "wall") == 0) {
		*ns = t1 - t0;
		return 0;
	}
	FILE *f = fopen(err, "r");
	if (!f)
		return -1;
	char line[256];
	int found = 0;
	while (fgets(line, sizeof line, f)) {
		unsigned long long v;
		if (sscanf(line, "ns %llu", &v) == 1) {
			*ns = v;
			found = 1;
		}
	}
	fclose(f);
	if (!found)
		fprintf(stderr, "runner: %s wrote no `ns` line on stderr\n", prog);
	return found ? 0 : -1;
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
	if (argc < 6 || (strcmp(argv[1], "ns") != 0 && strcmp(argv[1], "wall") != 0)) {
		fprintf(stderr, "usage: runner ns|wall RUNS IN DIR NAME=PROG...\n");
		return 2;
	}
	const char *mode = argv[1];
	int runs = atoi(argv[2]);
	const char *in = argv[3], *dir = argv[4];
	int np = argc - 5;
	if (runs < 1 || runs > RUNS_MAX || np > PROGS_MAX) {
		fprintf(stderr, "runner: RUNS is 1 to %d, at most %d programs\n", RUNS_MAX, PROGS_MAX);
		return 2;
	}
	static char name[PROGS_MAX][64], out[PROGS_MAX][512], err[PROGS_MAX][512];
	const char *prog[PROGS_MAX];
	static uint64_t t[PROGS_MAX][RUNS_MAX];
	for (int p = 0; p < np; p++) {
		char *eq = strchr(argv[5 + p], '=');
		if (!eq || eq - argv[5 + p] >= 64) {
			fprintf(stderr, "runner: %s is not NAME=PROG\n", argv[5 + p]);
			return 2;
		}
		memcpy(name[p], argv[5 + p], (size_t)(eq - argv[5 + p]));
		name[p][eq - argv[5 + p]] = 0;
		prog[p] = eq + 1;
		if (strlen(dir) + strlen(name[p]) + 6 > sizeof out[p]) {
			fprintf(stderr, "runner: the path %s/%s is too long\n", dir, name[p]);
			return 2;
		}
		strcpy(out[p], dir);
		strcat(out[p], "/");
		strcat(out[p], name[p]);
		strcpy(err[p], out[p]);
		strcat(out[p], ".out");
		strcat(err[p], ".err");
	}
	for (int r = -2; r < runs; r++)
		for (int p = 0; p < np; p++) {
			uint64_t ns;
			if (run_once(mode, prog[p], in, out[p], err[p], &ns) != 0)
				return 1;
			if (r >= 0)
				t[p][r] = ns;
		}
	for (int p = 0; p < np; p++) {
		qsort(t[p], (size_t)runs, sizeof t[p][0], cmp_u64);
		uint64_t med = runs % 2 ? t[p][runs / 2] : (t[p][runs / 2 - 1] + t[p][runs / 2]) / 2;
		uint64_t lo = t[p][0], hi = t[p][runs - 1];
		uint64_t spread = med ? (hi - lo) * 1000 / med : 0;
		printf("%s %llu %llu %llu %llu\n", name[p], (unsigned long long)med, (unsigned long long)lo,
		       (unsigned long long)hi, (unsigned long long)spread);
	}
	return 0;
}
