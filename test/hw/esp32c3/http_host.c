/* The web-server gate's test client (docs/wifi.md §9): N connections to
 * the board's port 80, each fetching /temp and / in turn on its one
 * connection (keep-alive), every response checked, for a given time;
 * then silence, and each connection timed from its last response to the
 * server's close (the 10-second timeout). One line per event on stdout,
 * in the format of `mote flash --monitor` and of test/net/netclient.c -H
 * against the same server on the simulator (test/http/gate/net.mt), which
 * test/hw/check_http.sh reads:
 *
 *   TIME info  conn K opened
 *   TIME info  conn K req R GET / 200 BYTES ok
 *   TIME info  conn K req R GET /temp 200 BYTES ok seq N c100 C
 *   TIME info  conn K req R FAIL path P status S bytes B why W
 *   TIME info  conn K closed by the server after MS ms idle
 *   TIME info  conn K FAIL no connection
 *
 * TIME is seconds since the start, why W (1 the
 * status, 2 the page's bytes, 3 the JSON, 4 keep-alive refused, 5 the
 * connection lost). POSIX and C11, no library beyond libc, built by
 * http.sh with cc.
 *
 *   http_host run ADDR PAGE [-n CONNS] [-T SECONDS] [-p PACE_MS] [-P PORT]
 *   http_host serve PORT PAGE [SECONDS]   a stand-in for the board: the
 *                                  same page, the JSON, keep-alive, 10 s;
 *                                  port 0 is the system's choice, said on
 *                                  stdout as "port N" */

#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define CONNS_MAX 128
#define BUF 4096
#define PAGE_MAX 16384

static unsigned char page[PAGE_MAX];
static size_t npage;

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static double t0;

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
	va_list ap;
	printf("%.6f info  ", now() - t0);
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
	fflush(stdout);
}

static int read_page(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "http_host: cannot open %s\n", path);
		return -1;
	}
	npage = fread(page, 1, sizeof page, f);
	int big = !feof(f);
	fclose(f);
	if (big) {
		fprintf(stderr, "http_host: %s is longer than %d bytes\n", path, PAGE_MAX);
		return -1;
	}
	return 0;
}

/* ---- the client ------------------------------------------------------------------- */

enum { C_NEW, C_SENT, C_WAIT, C_IDLE, C_DONE };

struct conn {
	int fd, state, req;
	double next, last;
	unsigned char buf[BUF];
	size_t n;
};

static struct conn conns[CONNS_MAX];

/* the head's end and Content-Length; 0 while the head is not whole */
static size_t head_end(const unsigned char *b, size_t n, long *clen, int *close_it, int *status)
{
	for (size_t i = 3; i < n; i++)
		if (b[i - 3] == '\r' && b[i - 2] == '\n' && b[i - 1] == '\r' && b[i] == '\n') {
			*clen = -1;
			*close_it = 0;
			*status = 0;
			if (n > 12 && !memcmp(b, "HTTP/1.1 ", 9))
				*status = atoi((const char *)b + 9);
			for (size_t k = 0; k + 1 < i; k++) {
				if (b[k] != '\n')
					continue;
				const char *l = (const char *)b + k + 1;
				if (!strncasecmp(l, "content-length:", 15))
					*clen = atol(l + 15);
				else if (!strncasecmp(l, "connection:", 11) && strstr(l, "close") &&
					 strstr(l, "close") < (const char *)b + i)
					*close_it = 1;
			}
			return i + 1;
		}
	return 0;
}

/* {"seq": N, "c": X}, X with up to two decimals: 0, or -1 */
static int json(const unsigned char *b, size_t n, long *seq, long *c100)
{
	char s[128];
	if (n >= sizeof s)
		return -1;
	memcpy(s, b, n);
	s[n] = 0;
	char num[32];
	int used = 0;
	if (sscanf(s, "{\"seq\": %ld, \"c\": %31[-0-9.]}%n", seq, num, &used) != 2 || (size_t)used != n)
		return -1;
	char *dot = strchr(num, '.');
	long whole = atol(num), frac = 0;
	int neg = num[0] == '-';
	if (dot) {
		char f[3] = {'0', '0', 0};
		for (int i = 0; i < 2 && dot[1 + i]; i++)
			f[i] = dot[1 + i];
		frac = atol(f);
	}
	*c100 = whole * 100 + (neg ? -frac : frac);
	return 0;
}

static void request(int k)
{
	struct conn *c = &conns[k];
	c->req++;
	char r[96];
	int len = snprintf(r, sizeof r, "GET %s HTTP/1.1\r\nHost: mote.local\r\n\r\n", c->req % 2 ? "/temp" : "/");
	if (write(c->fd, r, (size_t)len) != len) {
		say("conn %d req %d FAIL path %d status 0 bytes 0 why 5", k, c->req, c->req % 2 ? 1 : 0);
		close(c->fd);
		c->state = C_DONE;
		return;
	}
	c->n = 0;
	c->state = C_SENT;
}

/* what the connection has: a whole response checked (1), not yet (0) */
static int response(int k)
{
	struct conn *c = &conns[k];
	long clen;
	int close_it, status;
	size_t h = head_end(c->buf, c->n, &clen, &close_it, &status);
	if (!h || clen < 0 || c->n < h + (size_t)clen)
		return 0;
	int temp = c->req % 2;
	const unsigned char *body = c->buf + h;
	int why = 0;
	long seq = 0, c100 = 0;
	if (status != 200)
		why = 1;
	else if (close_it)
		why = 4;
	else if (temp ? json(body, (size_t)clen, &seq, &c100) || c100 < -4000 || c100 > 12500
		      : (size_t)clen != npage || memcmp(body, page, npage))
		why = temp ? 3 : 2;
	if (why)
		say("conn %d req %d FAIL path %d status %d bytes %ld why %d", k, c->req, temp, status, clen, why);
	else if (temp)
		say("conn %d req %d GET /temp 200 %ld ok seq %ld c100 %ld", k, c->req, clen, seq, c100);
	else
		say("conn %d req %d GET / 200 %ld ok", k, c->req, clen);
	c->last = now();
	if (why) {
		close(c->fd);
		c->state = C_DONE;
	}
	return 1;
}

static int run(const char *addr, int n, double secs, int pace, int port)
{
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, addr, &sa.sin_addr) != 1) {
		fprintf(stderr, "http_host: %s is not an IPv4 address\n", addr);
		return 2;
	}
	t0 = now();
	for (int k = 0; k < n; k++) {
		struct conn *c = &conns[k];
		c->fd = socket(AF_INET, SOCK_STREAM, 0);
		int one = 1;
		setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
		if (c->fd < 0 || connect(c->fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
			say("conn %d FAIL no connection", k);
			if (c->fd >= 0)
				close(c->fd);
			c->state = C_DONE;
			continue;
		}
		say("conn %d opened", k);
		/* spread the connections over the pace */
		c->next = now() + (double)pace / 1000.0 * k / n;
		c->state = C_WAIT;
	}
	double end = t0 + secs;
	for (;;) {
		struct pollfd p[CONNS_MAX];
		int live = 0;
		double t = now(), soonest = t + 1.0;
		for (int k = 0; k < n; k++) {
			struct conn *c = &conns[k];
			p[k].fd = -1;
			p[k].events = POLLIN;
			if (c->state == C_DONE)
				continue;
			live++;
			if (c->state == C_WAIT) {
				if (t >= end) {
					c->state = C_IDLE;   /* silence from here */
				} else if (t >= c->next) {
					request(k);
				} else if (c->next < soonest) {
					soonest = c->next;
				}
			}
			if (c->state == C_SENT || c->state == C_IDLE)
				p[k].fd = c->fd;
		}
		if (!live)
			break;
		int ms = (int)((soonest - now()) * 1000);
		if (poll(p, (nfds_t)n, ms < 1 ? 1 : ms) < 0 && errno != EINTR)
			return 2;
		for (int k = 0; k < n; k++) {
			struct conn *c = &conns[k];
			if (p[k].fd < 0 || !(p[k].revents & (POLLIN | POLLHUP | POLLERR)))
				continue;
			ssize_t got = read(c->fd, c->buf + c->n, sizeof c->buf - c->n);
			if (c->state == C_IDLE) {
				if (got <= 0) {
					say("conn %d closed by the server after %ld ms idle", k,
					    (long)((now() - c->last) * 1000));
					close(c->fd);
					c->state = C_DONE;
				}
				continue;
			}
			if (got <= 0) {
				say("conn %d req %d FAIL path %d status 0 bytes 0 why 5", k, c->req, c->req % 2);
				close(c->fd);
				c->state = C_DONE;
				continue;
			}
			c->n += (size_t)got;
			if (response(k) && c->state == C_SENT) {
				c->state = C_WAIT;
				c->next = c->last + (double)pace / 1000.0;
			} else if (c->n == sizeof c->buf) {
				say("conn %d req %d FAIL path %d status 0 bytes %zu why 2", k, c->req, c->req % 2, c->n);
				close(c->fd);
				c->state = C_DONE;
			}
		}
	}
	return 0;
}

/* ---- the stand-in server ------------------------------------------------------------- */

struct peer {
	int fd;
	double last;
	unsigned char buf[BUF];
	size_t n;
};

static struct peer peers[CONNS_MAX];

static int serve(int port, double secs)
{
	int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
	setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr);
	if (bind(l, (struct sockaddr *)&sa, sizeof sa) || listen(l, 128)) {
		fprintf(stderr, "http_host serve: cannot listen on 127.0.0.1:%d\n", port);
		return 2;
	}
	/* port 0: the system's choice, said on stdout for the script */
	socklen_t sl = sizeof sa;
	getsockname(l, (struct sockaddr *)&sa, &sl);
	printf("port %d\n", ntohs(sa.sin_port));
	fflush(stdout);
	for (int k = 0; k < CONNS_MAX; k++)
		peers[k].fd = -1;
	unsigned seq = 0;
	t0 = now();
	while (now() - t0 < secs) {
		struct pollfd p[CONNS_MAX + 1];
		p[0].fd = l;
		p[0].events = POLLIN;
		for (int k = 0; k < CONNS_MAX; k++) {
			p[k + 1].fd = peers[k].fd;
			p[k + 1].events = POLLIN;
			/* the server's ten seconds without a request */
			if (peers[k].fd >= 0 && now() - peers[k].last >= 10.0) {
				close(peers[k].fd);
				peers[k].fd = -1;
				p[k + 1].fd = -1;
			}
		}
		if (poll(p, CONNS_MAX + 1, 50) < 0 && errno != EINTR)
			return 2;
		if (p[0].revents & POLLIN) {
			int fd = accept(l, NULL, NULL);
			int k = 0;
			while (k < CONNS_MAX && peers[k].fd >= 0)
				k++;
			if (fd >= 0 && k < CONNS_MAX) {
				peers[k].fd = fd;
				peers[k].n = 0;
				peers[k].last = now();
			} else if (fd >= 0) {
				close(fd);
			}
		}
		for (int k = 0; k < CONNS_MAX; k++) {
			struct peer *q = &peers[k];
			if (q->fd < 0 || !(p[k + 1].revents & (POLLIN | POLLHUP | POLLERR)))
				continue;
			ssize_t got = read(q->fd, q->buf + q->n, sizeof q->buf - q->n);
			if (got <= 0) {
				close(q->fd);
				q->fd = -1;
				continue;
			}
			q->n += (size_t)got;
			long clen;
			int close_it, status;
			size_t h;
			while ((h = head_end(q->buf, q->n, &clen, &close_it, &status)) != 0) {
				char head[160], body[64];
				int bl = 0;
				const unsigned char *b = page;
				size_t nb = npage;
				const char *ctype = "text/html";
				if (!strncmp((const char *)q->buf, "GET /temp ", 10)) {
					bl = snprintf(body, sizeof body, "{\"seq\": %u, \"c\": 21.5}", ++seq);
					b = (const unsigned char *)body;
					nb = (size_t)bl;
					ctype = "application/json";
				}
				int hl = snprintf(head, sizeof head, "HTTP/1.1 200 OK\r\nContent-Type: %s\r\n"
						  "Content-Length: %zu\r\n\r\n", ctype, nb);
				if (write(q->fd, head, (size_t)hl) != hl || write(q->fd, b, nb) != (ssize_t)nb) {
					close(q->fd);
					q->fd = -1;
					break;
				}
				memmove(q->buf, q->buf + h, q->n - h);
				q->n -= h;
				q->last = now();
			}
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	signal(SIGPIPE, SIG_IGN);
	if (argc >= 4 && !strcmp(argv[1], "serve"))
		return read_page(argv[3]) ? 2 : serve(atoi(argv[2]), argc >= 5 ? atof(argv[4]) : 1e9);
	if (argc >= 4 && !strcmp(argv[1], "run")) {
		int n = 64, pace = 1000, port = 80;
		double secs = 600;
		for (int i = 4; i + 1 < argc; i += 2) {
			if (!strcmp(argv[i], "-n"))
				n = atoi(argv[i + 1]);
			else if (!strcmp(argv[i], "-T"))
				secs = atof(argv[i + 1]);
			else if (!strcmp(argv[i], "-p"))
				pace = atoi(argv[i + 1]);
			else if (!strcmp(argv[i], "-P"))
				port = atoi(argv[i + 1]);
		}
		if (n < 1 || n > CONNS_MAX || pace < 1 || secs <= 0) {
			fprintf(stderr, "http_host run: 1 to %d connections, a pace and a time\n", CONNS_MAX);
			return 2;
		}
		return read_page(argv[3]) ? 2 : run(argv[2], n, secs, pace, port);
	}
	fprintf(stderr, "usage: http_host run ADDR PAGE [-n CONNS] [-T SECONDS] [-p PACE_MS] [-P PORT]\n"
			"       http_host serve PORT PAGE [SECONDS]\n");
	return 2;
}
