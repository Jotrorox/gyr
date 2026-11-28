/* winrun: test/windows/remote.sh's fast path (docs/windows.md §6.2): a run
 * of a Windows image through test/windows/runner.ps1, which listens on the
 * Windows machine's 127.0.0.1 and runner.sh forwards to this machine's.
 *
 *   winrun PORT IMAGE ARGLINE
 *
 * ARGLINE is the command line's tail as CommandLineToArgvW reads it back
 * (remote.sh quotes it). The request is runner.ps1's: "MWR1" and four
 * strings, each a u32 length (little-endian) and its bytes: the image's
 * file name (with .exe), ARGLINE, this process's stdin (read to its end
 * unless it is a terminal), the image. The reply's frames go to stdout
 * (1) and stderr (2) as they come; the exit code (3) is winrun's (its low
 * byte); a runner's error (4) is a line on stderr and status 2. libc and
 * POSIX only, as every tool of the tree. */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define IMAGE_MAX (256u << 20)
#define STDIN_MAX (64u << 20)

static int put_all(int fd, const void *p, size_t n)
{
	const unsigned char *b = p;
	while (n) {
		ssize_t k = write(fd, b, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return -1;
		b += k;
		n -= (size_t)k;
	}
	return 0;
}

static int get_all(int fd, void *p, size_t n)
{
	unsigned char *b = p;
	while (n) {
		ssize_t k = read(fd, b, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return -1;
		b += k;
		n -= (size_t)k;
	}
	return 0;
}

static int put_str(int fd, const void *p, uint32_t n)
{
	unsigned char h[4] = {(unsigned char)n, (unsigned char)(n >> 8), (unsigned char)(n >> 16),
			      (unsigned char)(n >> 24)};
	return put_all(fd, h, 4) || put_all(fd, p, n) ? -1 : 0;
}

/* all of fd into a malloc'd buffer, at most max bytes; NULL past it */
static unsigned char *slurp(int fd, size_t max, size_t *len)
{
	size_t cap = 65536, n = 0;
	unsigned char *b = malloc(cap);
	if (!b)
		return NULL;
	for (;;) {
		if (n == cap) {
			if (cap >= max) {
				free(b);
				return NULL;
			}
			cap *= 2;
			unsigned char *nb = realloc(b, cap);
			if (!nb) {
				free(b);
				return NULL;
			}
			b = nb;
		}
		ssize_t k = read(fd, b + n, cap - n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k < 0) {
			free(b);
			return NULL;
		}
		if (k == 0)
			break;
		n += (size_t)k;
	}
	*len = n;
	return b;
}

int main(int argc, char **argv)
{
	if (argc != 4) {
		fprintf(stderr, "usage: winrun PORT IMAGE ARGLINE\n");
		return 2;
	}
	FILE *f = fopen(argv[2], "rb");
	if (!f) {
		fprintf(stderr, "winrun: cannot read '%s'\n", argv[2]);
		return 2;
	}
	size_t ilen = 0;
	unsigned char *img = slurp(fileno(f), IMAGE_MAX, &ilen);
	fclose(f);
	size_t slen = 0;
	unsigned char *in = isatty(0) ? calloc(1, 1) : slurp(0, STDIN_MAX, &slen);
	if (!img || !in) {
		fprintf(stderr, "winrun: the image or stdin is too large\n");
		return 2;
	}
	const char *base = strrchr(argv[2], '/');
	base = base ? base + 1 : argv[2];
	char name[512];
	size_t bl = strlen(base);
	snprintf(name, sizeof name, "%s%s", base,
		 bl >= 4 && !strcmp(base + bl - 4, ".exe") ? "" : ".exe");

	int s = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)atoi(argv[1]));
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (s < 0 || connect(s, (struct sockaddr *)&sa, sizeof sa) != 0) {
		fprintf(stderr, "winrun: no runner on 127.0.0.1:%s (test/windows/runner.sh start)\n", argv[1]);
		return 2;
	}
	int one = 1;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	if (put_all(s, "MWR1", 4) || put_str(s, name, (uint32_t)strlen(name)) ||
	    put_str(s, argv[3], (uint32_t)strlen(argv[3])) || put_str(s, in, (uint32_t)slen) ||
	    put_str(s, img, (uint32_t)ilen)) {
		fprintf(stderr, "winrun: the runner went away\n");
		return 2;
	}
	free(img);
	free(in);
	static unsigned char buf[65536];
	for (;;) {
		unsigned char h[5];
		if (get_all(s, h, 5)) {
			fprintf(stderr, "winrun: the runner went away during the run\n");
			return 2;
		}
		uint32_t n = (uint32_t)h[1] | (uint32_t)h[2] << 8 | (uint32_t)h[3] << 16 | (uint32_t)h[4] << 24;
		if (n > sizeof buf || get_all(s, buf, n)) {
			fprintf(stderr, "winrun: a bad frame from the runner\n");
			return 2;
		}
		switch (h[0]) {
		case 1:
			if (put_all(1, buf, n))
				return 2;
			break;
		case 2:
			if (put_all(2, buf, n))
				return 2;
			break;
		case 3: {
			int32_t code = (int32_t)((uint32_t)buf[0] | (uint32_t)buf[1] << 8 | (uint32_t)buf[2] << 16 |
						 (uint32_t)buf[3] << 24);
			return code & 0xff;
		}
		default:
			fprintf(stderr, "%.*s\n", (int)n, (const char *)buf);
			return 2;
		}
	}
}
