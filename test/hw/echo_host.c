/* The host side of the UART echo check (docs/hw.md §13): the known byte
 * sequence, sent to a board over a serial port with termios and its echo
 * timestamped (run), the same sequence as a gyr sim script (script), the
 * simulator's VCD turned into a log of the same format (vcd), and a fake
 * board on a pseudo-terminal that echoes at the line's pace, with faults
 * on demand (fake), which is how the suite tests the rest. The log is
 * checked by test/hw/check_echo.sh, whichever of the two wrote it.
 *
 * libc and POSIX only, like the compiler (AGENTS.md); Linux and macOS.
 * test/hw/echo.sh and test/hw.sh build it with cc:
 *
 *   cc -std=c11 -O2 -o echo_host test/hw/echo_host.c
 *
 *   echo_host seq                              the sequence, one part per line
 *   echo_host script [-p PIN] [-t PIN] [-b BAUD] [-s START_US]
 *   echo_host run -p PORT [-o LOG] [-b BAUD] [-w SECONDS] [-g SECONDS] [-P PAUSE_MS] [-L LABEL]
 *   echo_host vcd [-r PIN] [-t PIN] [-b BAUD] [-o LOG] [-L LABEL] VCD
 *   echo_host fake [-d K] [-c K] [-x K] [-l K:MS] [-q K] [-i SECONDS] [-b BAUD]
 *
 * Exit status: 0 done, 1 a failure (the port, the VCD), 2 bad usage. */

#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE  /* glibc: B115200 */
#define _DARWIN_C_SOURCE /* macOS: the same */

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ---- the sequence ------------------------------------------------------------------- */

#define SEQ_MAX 2048   /* bytes in the sequence */
#define PARTS_MAX 16
#define LOG_MAX 65536  /* bytes of echo a run or a fake keeps */
#define PAUSE_MS 20    /* between two parts */

struct part {
	const char *name;
	int off, n;
};

static uint8_t seq[SEQ_MAX];
static struct part parts[PARTS_MAX];
static int nseq, nparts;

static void add_part(const char *name, const uint8_t *b, int n)
{
	parts[nparts].name = name;
	parts[nparts].off = nseq;
	parts[nparts].n = n;
	nparts++;
	memcpy(seq + nseq, b, (size_t)n);
	nseq += n;
}

/* Single bytes (each read on the receive timeout, alone), a short burst
 * and one of the ring's 16 bytes, a burst four times the ring and twice
 * the PL011's 32-byte receive FIFO, every byte value, a long burst whose
 * pace is measured, and one byte at the end. */
static void make_sequence(void)
{
	static const uint8_t one55[] = {0x55}, one00[] = {0x00}, oneff[] = {0xff}, nl[] = {'\n'};
	static const char fox[] = "The quick brown fox jumps over the lazy dog; 0123456789 Gyr!!\r\n";
	uint8_t b[1024];
	nseq = nparts = 0;
	add_part("one byte, 0x55", one55, 1);
	add_part("one byte, 0x00", one00, 1);
	add_part("one byte, 0xff", oneff, 1);
	add_part("five bytes, \"Gyr!\\n\"", (const uint8_t *)"Gyr!\n", 5);
	add_part("16 bytes, the ring's size", (const uint8_t *)"0123456789abcdef", 16);
	add_part("64 bytes, four rings", (const uint8_t *)fox, 64);
	for (int i = 0; i < 256; i++)
		b[i] = (uint8_t)i;
	add_part("256 bytes, every value", b, 256);
	uint32_t x = 29;
	for (int i = 0; i < 1024; i++) {
		x = x * 1103515245u + 12345u;
		b[i] = (uint8_t)(x >> 16);
	}
	add_part("1024 bytes, the pace", b, 1024);
	add_part("one byte, \"\\n\"", nl, 1);
}

/* ---- helpers ------------------------------------------------------------------------ */

static const char *prog = "echo_host";

static void die(int code, const char *fmt, ...) __attribute__((format(printf, 2, 3), noreturn));
static void die(int code, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "%s: ", prog);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(code);
}

static uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

static void sleep_ns(uint64_t ns)
{
	struct timespec ts = {(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)};
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
	}
}

static long num(const char *s, const char *what)
{
	char *end;
	errno = 0;
	long v = strtol(s, &end, 0);
	if (errno || end == s || *end || v < 0)
		die(2, "%s: '%s' is no number", what, s);
	return v;
}

static double seconds(const char *s, const char *what)
{
	char *end;
	double v = strtod(s, &end);
	if (end == s || *end || v < 0)
		die(2, "%s: '%s' is no number of seconds", what, s);
	return v;
}

/* A log line of bytes: "TIME KIND OFFSET HEX…", at most 16 bytes a line. */
struct line {
	uint64_t t; /* ns from the start */
	int kind;   /* 0 part, 1 send, 2 echo */
	int off, n, part;
	uint8_t b[16];
};

static struct line *lines;
static int nlines, maxlines;

static void add_line(uint64_t t, int kind, int off, const uint8_t *b, int n, int part)
{
	if (nlines == maxlines) {
		maxlines = maxlines ? 2 * maxlines : 1024;
		lines = realloc(lines, (size_t)maxlines * sizeof *lines);
		if (!lines)
			die(1, "out of memory");
	}
	struct line *l = &lines[nlines++];
	l->t = t, l->kind = kind, l->off = off, l->n = n, l->part = part;
	if (b)
		memcpy(l->b, b, (size_t)n);   /* a part line has no bytes, only its count */
}

/* A write of part p at t: its part record and its bytes, each line timed
 * at its first byte's place on the line (t + k frames). */
static void add_write(uint64_t t, int p, uint32_t baud)
{
	add_line(t, 0, parts[p].off, NULL, parts[p].n, p);
	for (int k = 0; k < parts[p].n; k += 16) {
		int n = parts[p].n - k < 16 ? parts[p].n - k : 16;
		uint64_t at = t + (uint64_t)k * 10000000000ull / baud;
		add_line(at, 1, parts[p].off + k, seq + parts[p].off + k, n, p);
	}
}

static int line_cmp(const void *pa, const void *pb)
{
	const struct line *a = pa, *b = pb;
	if (a->t != b->t)
		return a->t < b->t ? -1 : 1;
	if (a->kind != b->kind)
		return a->kind - b->kind;
	return a->off - b->off;
}

static void write_log(FILE *f, const char *first, uint32_t baud, uint64_t t0)
{
	fprintf(f, "# %s\n", first);
	fprintf(f, "# sequence: %d bytes in %d parts (echo_host seq); times in seconds; "
		   "'send' at a byte's earliest place on the line, 'echo' when the host had it\n",
		nseq, nparts);
	qsort(lines, (size_t)nlines, sizeof *lines, line_cmp);
	fprintf(f, "%.6f uart %u 8N1\n", 0.0, baud);
	for (int i = 0; i < nlines; i++) {
		const struct line *l = &lines[i];
		double t = (double)(l->t - t0) / 1e9;
		if (l->kind == 0) {
			fprintf(f, "%.6f part %d %d %d %s\n", t, l->part + 1, l->off, l->n,
				parts[l->part].name);
			continue;
		}
		fprintf(f, "%.6f %s %d", t, l->kind == 1 ? "send" : "echo", l->off);
		for (int k = 0; k < l->n; k++)
			fprintf(f, " %02x", l->b[k]);
		fputc('\n', f);
	}
}

static void stamp(char *buf, size_t n)
{
	time_t now = time(NULL);
	struct tm tm;
	gmtime_r(&now, &tm);
	strftime(buf, n, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

/* ---- seq and script ---------------------------------------------------------------- */

static int cmd_seq(void)
{
	for (int p = 0; p < nparts; p++) {
		printf("part %d: %d bytes from %d, %s:", p + 1, parts[p].n, parts[p].off, parts[p].name);
		for (int k = 0; k < parts[p].n; k++)
			printf(" %02x", seq[parts[p].off + k]);
		putchar('\n');
	}
	printf("%d bytes in %d parts\n", nseq, nparts);
	return 0;
}

static int cmd_script(int argc, char **argv)
{
	const char *rx = "GPIO1", *tx = "GPIO0";
	long baud = 115200, start = 10000;
	int o;
	while ((o = getopt(argc, argv, "p:t:b:s:")) != -1) {
		switch (o) {
		case 'p': rx = optarg; break;
		case 't': tx = optarg; break;
		case 'b': baud = num(optarg, "-b"); break;
		case 's': start = num(optarg, "-s"); break;
		default: return 2;
		}
	}
	if (baud <= 0)
		die(2, "-b: a baud rate above 0");
	printf("# The UART echo check's byte sequence (test/hw/echo_host script, docs/hw.md §13):\n"
	       "# %d bytes in %d parts as 8N1 frames on %s at %ld baud, %d ms between the end of\n"
	       "# one part and the start of the next; the echo decoded on %s. echo_host vcd\n"
	       "# turns the run's VCD into the log test/hw/check_echo.sh checks.\n",
	       nseq, nparts, rx, baud, PAUSE_MS, tx);
	double frame = 10e6 / (double)baud; /* us */
	double t = (double)start;
	for (int p = 0; p < nparts; p++)
		t += parts[p].n * frame + PAUSE_MS * 1000.0;
	printf("until %ldus\n", (long)t + 1);
	printf("uart %s %ld\n", tx, baud);
	printf("at 0us: %s high\n", rx);
	t = (double)start;
	for (int p = 0; p < nparts; p++) {
		printf("# part %d: %s\n", p + 1, parts[p].name);
		printf("at %ldus: uart %s %ld \"", (long)(t + 0.5), rx, baud);
		for (int k = 0; k < parts[p].n; k++) {
			int c = seq[parts[p].off + k];
			if (c >= 0x20 && c < 0x7f && c != '"' && c != '\\')
				putchar(c);
			else
				printf("\\x%02x", c);
		}
		printf("\"\n");
		t += parts[p].n * frame + PAUSE_MS * 1000.0;
	}
	return 0;
}

/* ---- the serial port --------------------------------------------------------------- */

static int open_port(const char *path, uint32_t baud)
{
	int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
	if (fd < 0)
		die(1, "cannot open the port '%s': %s", path, strerror(errno));
	if (!isatty(fd))
		die(1, "'%s' is no serial port", path);
	struct termios t;
	if (tcgetattr(fd, &t) != 0)
		die(1, "cannot read the settings of '%s': %s", path, strerror(errno));
	speed_t sp;
	switch (baud) {
	case 9600: sp = B9600; break;
	case 19200: sp = B19200; break;
	case 38400: sp = B38400; break;
#ifdef B57600
	case 57600: sp = B57600; break;
#endif
#ifdef B115200
	case 115200: sp = B115200; break;
#endif
	default: die(2, "%u baud is not a rate the port can be set to", baud); return -1;
	}
	t.c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON |
				 IXOFF | INPCK);
	t.c_oflag &= ~(tcflag_t)OPOST;
	t.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
	t.c_cflag &= ~(tcflag_t)(CSIZE | PARENB | CSTOPB);
	t.c_cflag |= CS8 | CREAD | CLOCAL;
	t.c_cc[VMIN] = 0;
	t.c_cc[VTIME] = 0;
	if (cfsetispeed(&t, sp) != 0 || cfsetospeed(&t, sp) != 0 || tcsetattr(fd, TCSANOW, &t) != 0)
		die(1, "cannot set '%s' to %u baud 8N1: %s", path, baud, strerror(errno));
	tcflush(fd, TCIOFLUSH);
	return fd;
}

/* Waits up to ns for fd to be readable (and writable, with want_w). */
static int wait_fd(int fd, int want_w, uint64_t ns, int *can_r, int *can_w)
{
	fd_set rd, wr;
	FD_ZERO(&rd);
	FD_ZERO(&wr);
	FD_SET(fd, &rd);
	if (want_w)
		FD_SET(fd, &wr);
	struct timeval tv = {(time_t)(ns / 1000000000u), (int)(ns % 1000000000u / 1000)};
	int r = select(fd + 1, &rd, want_w ? &wr : NULL, NULL, &tv);
	if (r < 0 && errno != EINTR)
		die(1, "select: %s", strerror(errno));
	*can_r = r > 0 && FD_ISSET(fd, &rd);
	*can_w = r > 0 && want_w && FD_ISSET(fd, &wr);
	return r;
}

/* ---- run ---------------------------------------------------------------------------- */

static int cmd_run(int argc, char **argv)
{
	const char *port = NULL, *out = NULL, *label = NULL;
	long baud = 115200, pause_ms = PAUSE_MS;
	double wait_s = 2.0, gap_s = 0.3;
	int o;
	while ((o = getopt(argc, argv, "p:o:b:w:g:P:L:")) != -1) {
		switch (o) {
		case 'p': port = optarg; break;
		case 'o': out = optarg; break;
		case 'b': baud = num(optarg, "-b"); break;
		case 'w': wait_s = seconds(optarg, "-w"); break;
		case 'g': gap_s = seconds(optarg, "-g"); break;
		case 'P': pause_ms = num(optarg, "-P"); break;
		case 'L': label = optarg; break;
		default: return 2;
		}
	}
	if (!port)
		port = getenv("GYR_PORT");
	if (!port)
		die(2, "no port: -p PORT or GYR_PORT");
	FILE *f = stdout;
	if (out && !(f = fopen(out, "w")))
		die(1, "cannot write '%s': %s", out, strerror(errno));
	int fd = open_port(port, (uint32_t)baud);
	uint64_t frame = 10000000000ull / (uint64_t)baud; /* ns */
	uint64_t t0 = now_ns(), last = t0;
	int got = 0, timeouts = 0;
	for (int p = 0; p < nparts; p++) {
		/* the pause after the last echo (or the start) */
		uint64_t until = last + (uint64_t)pause_ms * 1000000u, now = now_ns();
		while (now < until) {
			int r, w;
			wait_fd(fd, 0, until - now, &r, &w);
			if (r) {
				uint8_t b[256];
				ssize_t k = read(fd, b, sizeof b);
				uint64_t at = now_ns();
				for (ssize_t i = 0; i < k; i += 16)
					add_line(at, 2, got + (int)i, b + i, k - i < 16 ? (int)(k - i) : 16, p);
				if (k > 0)
					got += (int)k;
			}
			now = now_ns();
		}
		const uint8_t *b = seq + parts[p].off;
		int n = parts[p].n, sent = 0, want = parts[p].off + n;
		uint64_t tw = now_ns();
		add_write(tw, p, (uint32_t)baud);
		uint64_t end = tw + (uint64_t)n * frame + (uint64_t)(wait_s * 1e9);
		uint64_t quiet_from = tw + (uint64_t)n * frame;
		last = tw;
		while (got < want) {
			now = now_ns();
			if (now >= end) {
				timeouts++;
				break;
			}
			/* nothing for gap_s after the part's own time on the line: it is not coming */
			uint64_t idle_since = last > quiet_from ? last : quiet_from;
			if (sent == n && now > idle_since + (uint64_t)(gap_s * 1e9)) {
				timeouts++;
				break;
			}
			int r, w;
			wait_fd(fd, sent < n, 10000000u, &r, &w);
			if (w) {
				ssize_t k = write(fd, b + sent, (size_t)(n - sent));
				if (k < 0 && errno != EAGAIN && errno != EINTR)
					die(1, "cannot write to '%s': %s", port, strerror(errno));
				if (k > 0)
					sent += (int)k;
			}
			if (r) {
				uint8_t in[256];
				ssize_t k = read(fd, in, sizeof in);
				uint64_t at = now_ns();
				if (k < 0 && errno != EAGAIN && errno != EINTR)
					die(1, "cannot read from '%s': %s", port, strerror(errno));
				if (k == 0)
					die(1, "the port '%s' went away", port);
				for (ssize_t i = 0; i < k; i += 16)
					add_line(at, 2, got + (int)i, in + i, k - i < 16 ? (int)(k - i) : 16, p);
				if (k > 0) {
					got += (int)k;
					last = at;
				}
			}
		}
		if (got >= want)
			last = now_ns();
	}
	/* bytes that come late, or that were never sent */
	uint64_t until = now_ns() + (uint64_t)(gap_s * 1e9);
	for (uint64_t now = now_ns(); now < until; now = now_ns()) {
		int r, w;
		wait_fd(fd, 0, until - now, &r, &w);
		if (r) {
			uint8_t in[256];
			ssize_t k = read(fd, in, sizeof in);
			uint64_t at = now_ns();
			for (ssize_t i = 0; i < k; i += 16)
				add_line(at, 2, got + (int)i, in + i, k - i < 16 ? (int)(k - i) : 16,
					 nparts - 1);
			if (k > 0)
				got += (int)k;
		}
	}
	close(fd);
	char when[32], first[512];
	stamp(when, sizeof when);
	snprintf(first, sizeof first, "%s: echo_host run on %s at %ld baud 8N1, %s",
		 label ? label : "the board's log", port, baud, when);
	write_log(f, first, (uint32_t)baud, t0);
	if (f != stdout)
		fclose(f);
	fprintf(stderr, "%s: %d bytes sent, %d echoed%s\n", prog, nseq, got,
		timeouts ? "; some parts' echo did not come in time" : "");
	return 0;
}

/* ---- vcd ---------------------------------------------------------------------------- */

struct wire {
	char id[64];
	uint64_t *t; /* changes: time (fs) and level */
	uint8_t *v;
	int n, max;
};

static void wire_add(struct wire *w, uint64_t t, int v)
{
	if (w->n && w->v[w->n - 1] == v)
		return;
	if (w->n == w->max) {
		w->max = w->max ? 2 * w->max : 4096;
		w->t = realloc(w->t, (size_t)w->max * sizeof *w->t);
		w->v = realloc(w->v, (size_t)w->max);
		if (!w->t || !w->v)
			die(1, "out of memory");
	}
	w->t[w->n] = t;
	w->v[w->n] = (uint8_t)v;
	w->n++;
}

/* Decodes an 8N1 line as gyr sim's decoder does (docs/sim.md §9.7): a
 * falling edge while idle starts a frame, each bit sampled in its middle;
 * a low stop bit is kept and counted. Returns the bytes and their start
 * times (fs). */
static int decode(const struct wire *w, uint64_t bit_fs, uint8_t *out, uint64_t *at, int max,
		  int *framing)
{
	int n = 0, i = 1;
	*framing = 0;
	while (i < w->n) {
		if (!(w->v[i] == 0 && w->v[i - 1] == 1)) {
			i++;
			continue;
		}
		uint64_t t0 = w->t[i];
		int j = i, byte = 0, ok = 1;
		for (int b = 0; b < 10; b++) {
			uint64_t ts = t0 + (uint64_t)(2 * b + 1) * bit_fs / 2;
			while (j + 1 < w->n && w->t[j + 1] <= ts)
				j++;
			int lv = w->v[j];
			if (b == 0 && lv != 0) {
				ok = 0; /* a glitch */
				break;
			}
			if (b >= 1 && b <= 8)
				byte |= lv << (b - 1);
			if (b == 9 && lv != 1)
				(*framing)++;
		}
		if (ok) {
			if (n == max)
				die(1, "more than %d bytes on one wire", max);
			out[n] = (uint8_t)byte;
			at[n] = t0;
			n++;
		}
		/* on from the stop bit's middle: the next falling edge after it */
		uint64_t stop = t0 + 19 * bit_fs / 2;
		while (i < w->n && w->t[i] <= (ok ? stop : t0))
			i++;
	}
	return n;
}

static int cmd_vcd(int argc, char **argv)
{
	const char *rxname = "GPIO1", *txname = "GPIO0", *out = NULL, *label = NULL;
	long baud = 115200;
	int o;
	while ((o = getopt(argc, argv, "r:t:b:o:L:")) != -1) {
		switch (o) {
		case 'r': rxname = optarg; break;
		case 't': txname = optarg; break;
		case 'b': baud = num(optarg, "-b"); break;
		case 'o': out = optarg; break;
		case 'L': label = optarg; break;
		default: return 2;
		}
	}
	if (optind != argc - 1 || baud <= 0)
		die(2, "usage: echo_host vcd [-r PIN] [-t PIN] [-b BAUD] [-o LOG] [-L LABEL] VCD");
	const char *path = argv[optind];
	FILE *in = fopen(path, "r");
	if (!in)
		die(1, "cannot read '%s': %s", path, strerror(errno));
	struct wire rx = {{0}, 0, 0, 0, 0}, tx = {{0}, 0, 0, 0, 0};
	char buf[512], comment[sizeof buf] = "";
	uint64_t now = 0, scale = 1;   /* fs per VCD time unit */
	int defs = 1;
	while (fgets(buf, sizeof buf, in)) {
		char id[64], name[64];
		if (defs) {
			if (sscanf(buf, "$var wire 1 %63s %63s $end", id, name) == 2) {
				if (strcmp(name, rxname) == 0)
					snprintf(rx.id, sizeof rx.id, "%s", id);
				if (strcmp(name, txname) == 0)
					snprintf(tx.id, sizeof tx.id, "%s", id);
			} else if (strncmp(buf, "$timescale", 10) == 0) {
				char unit[8] = "";
				unsigned long nunit = 0;
				static const char *const units[] = {"fs", "ps", "ns", "us", "ms", "s"};
				if (sscanf(buf + 10, " %lu %7[a-z]", &nunit, unit) != 2 || !nunit)
					die(1, "%s: a $timescale of no unit: %s", path, buf);
				scale = 0;
				for (uint64_t u = 0, f = 1; u < 6; u++, f *= 1000)
					if (strcmp(unit, units[u]) == 0)
						scale = nunit * f;
				if (!scale)
					die(1, "%s: a $timescale of no unit: %s", path, buf);
			} else if (strncmp(buf, "$comment ", 9) == 0 && !comment[0]) {
				snprintf(comment, sizeof comment, "%s", buf + 9);
				/* "rp2350 at 150000000 Hz; times are … $end": the part and its clock */
				comment[strcspn(comment, ";$\n")] = 0;
				size_t n = strlen(comment);
				while (n && comment[n - 1] == ' ')
					comment[--n] = 0;
			} else if (strncmp(buf, "$enddefinitions", 15) == 0) {
				defs = 0;
				if (!rx.id[0] || !tx.id[0])
					die(1, "%s has no wire %s", path, rx.id[0] ? txname : rxname);
			}
			continue;
		}
		buf[strcspn(buf, "\r\n")] = 0;
		if (buf[0] == '#') {
			now = strtoull(buf + 1, NULL, 10) * scale;
			continue;
		}
		if (buf[0] != '0' && buf[0] != '1' && buf[0] != 'z' && buf[0] != 'x')
			continue;
		int v = buf[0] == '1'; /* z and x read as 0, as a pin's logic level does */
		if (strcmp(buf + 1, rx.id) == 0)
			wire_add(&rx, now, v);
		if (strcmp(buf + 1, tx.id) == 0)
			wire_add(&tx, now, v);
	}
	fclose(in);
	if (defs)
		die(1, "%s is no VCD (no $enddefinitions)", path);
	uint64_t bit_fs = 1000000000000000ull / (uint64_t)baud;
	static uint8_t rb[LOG_MAX], tb[LOG_MAX];
	static uint64_t rt[LOG_MAX], tt[LOG_MAX];
	int fr, ft;
	int nr = decode(&rx, bit_fs, rb, rt, LOG_MAX, &fr);
	int nt = decode(&tx, bit_fs, tb, tt, LOG_MAX, &ft);
	/* the RX wire must have carried the sequence, part by part */
	if (nr != nseq || memcmp(rb, seq, (size_t)nseq) != 0) {
		int k = 0;
		while (k < nr && k < nseq && rb[k] == seq[k])
			k++;
		die(1, "%s: %s carried %d bytes, not the sequence's %d (they differ from byte %d): "
		       "run the script of 'echo_host script'", path, rxname, nr, nseq, k);
	}
	if (fr)
		die(1, "%s: %d framing errors on %s", path, fr, rxname);
	FILE *f = stdout;
	if (out && !(f = fopen(out, "w")))
		die(1, "cannot write '%s': %s", out, strerror(errno));
	/* fs to ns, and each echoed byte when its stop bit ends */
	for (int p = 0; p < nparts; p++)
		add_write(rt[parts[p].off] / 1000000u, p, (uint32_t)baud);
	for (int k = 0; k < nt; k++) {
		int p = 0;
		while (p + 1 < nparts && parts[p + 1].off <= k)
			p++;
		add_line((tt[k] + 10 * bit_fs) / 1000000u, 2, k, tb + k, 1, p);
	}
	char first[1024];
	snprintf(first, sizeof first, "%s: the simulator's log, not a board's: gyr sim's VCD of the %s, "
		 "%s (the sequence) and %s (the echo) decoded by echo_host vcd%s",
		 label ? label : "echo.sim.log", comment[0] ? comment : path, rxname, txname,
		 ft ? "; framing errors in the echo" : "");
	write_log(f, first, (uint32_t)baud, 0);
	if (f != stdout)
		fclose(f);
	free(rx.t), free(rx.v), free(tx.t), free(tx.v);
	return 0;
}

/* ---- fake --------------------------------------------------------------------------- */

static int cmd_fake(int argc, char **argv)
{
	long drop = -1, corrupt = -1, extra = -1, late = -1, late_ms = 0, quit = -1, baud = 115200;
	double idle_s = 3.0;
	int o;
	while ((o = getopt(argc, argv, "d:c:x:l:q:i:b:")) != -1) {
		switch (o) {
		case 'd': drop = num(optarg, "-d"); break;
		case 'c': corrupt = num(optarg, "-c"); break;
		case 'x': extra = num(optarg, "-x"); break;
		case 'l': {
			char *colon = strchr(optarg, ':');
			if (!colon)
				die(2, "-l K:MS");
			*colon = 0;
			late = num(optarg, "-l");
			late_ms = num(colon + 1, "-l");
			break;
		}
		case 'q': quit = num(optarg, "-q"); break;
		case 'i': idle_s = seconds(optarg, "-i"); break;
		case 'b': baud = num(optarg, "-b"); break;
		default: return 2;
		}
	}
	if (baud <= 0)
		die(2, "-b: a baud rate above 0");
	int m = posix_openpt(O_RDWR | O_NOCTTY);
	if (m < 0 || grantpt(m) != 0 || unlockpt(m) != 0)
		die(1, "no pseudo-terminal: %s", strerror(errno));
	const char *name = ptsname(m);
	if (!name)
		die(1, "no pseudo-terminal: %s", strerror(errno));
	char slave[256];
	snprintf(slave, sizeof slave, "%s", name);
	/* held open, and raw, so that nothing the line discipline does reaches
	 * the master and a read there never sees the slave closed */
	int s = open(slave, O_RDWR | O_NOCTTY);
	if (s < 0)
		die(1, "cannot open '%s': %s", slave, strerror(errno));
	struct termios t;
	if (tcgetattr(s, &t) == 0) {
		t.c_iflag = 0;
		t.c_oflag = 0;
		t.c_lflag = 0;
		t.c_cflag = (t.c_cflag & ~(tcflag_t)(CSIZE | PARENB | CSTOPB)) | CS8 | CREAD | CLOCAL;
		tcsetattr(s, TCSANOW, &t);
	}
	printf("%s\n", slave);
	fflush(stdout);
	/* The line at its pace: byte i is in at the end of its frame, after
	 * the one before; it goes out a frame later, after the one before. */
	static uint8_t ob[LOG_MAX];
	static uint64_t ot[LOG_MAX];
	int nout = 0, head = 0;
	long nin = 0;
	uint64_t frame = 10000000000ull / (uint64_t)baud, rx_done = 0, tx_done = 0, delay = 0;
	uint64_t last = now_ns();
	for (;;) {
		uint64_t now = now_ns();
		int k = 0;
		uint8_t w[256];
		while (head < nout && ot[head] <= now && k < (int)sizeof w)
			w[k++] = ob[head++];
		if (k && write(m, w, (size_t)k) < 0)
			die(1, "write: %s", strerror(errno));
		if (head == nout && now > last + (uint64_t)(idle_s * 1e9))
			break;
		uint64_t wait = 50000000u;
		if (head < nout)
			wait = ot[head] > now ? ot[head] - now : 0;
		int r, wr;
		if (wait > 1000000u || head == nout)
			wait_fd(m, 0, wait, &r, &wr);
		else {
			sleep_ns(wait);
			r = 0;
		}
		if (!r)
			continue;
		uint8_t in[256];
		ssize_t n = read(m, in, sizeof in);
		if (n <= 0)
			break;
		uint64_t at = now_ns();
		last = at;
		for (ssize_t i = 0; i < n; i++, nin++) {
			uint64_t start = rx_done > at ? rx_done : at;
			rx_done = start + frame;
			if (nin == drop || (quit >= 0 && nin >= quit))
				continue;
			if (nin == late)
				delay = (uint64_t)late_ms * 1000000u;
			int copies = nin == extra ? 2 : 1;
			for (int c = 0; c < copies; c++) {
				uint64_t go = rx_done + delay > tx_done ? rx_done + delay : tx_done;
				tx_done = go + frame;
				if (nout == LOG_MAX)
					die(1, "more than %d bytes to echo", LOG_MAX);
				ob[nout] = (uint8_t)(nin == corrupt ? in[i] ^ 0x01 : in[i]);
				ot[nout] = tx_done;
				nout++;
			}
		}
	}
	close(s);
	close(m);
	return 0;
}

/* ---- main ---------------------------------------------------------------------------- */

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: echo_host seq | script | run | vcd | fake [options] "
				"(docs/hw.md §13)\n");
		return 2;
	}
	make_sequence();
	const char *cmd = argv[1];
	argc--, argv++;
	if (strcmp(cmd, "seq") == 0)
		return cmd_seq();
	if (strcmp(cmd, "script") == 0)
		return cmd_script(argc, argv);
	if (strcmp(cmd, "run") == 0)
		return cmd_run(argc, argv);
	if (strcmp(cmd, "vcd") == 0)
		return cmd_vcd(argc, argv);
	if (strcmp(cmd, "fake") == 0)
		return cmd_fake(argc, argv);
	fprintf(stderr, "%s: no command '%s' (seq, script, run, vcd, fake)\n", prog, cmd);
	return 2;
}
