/* A scripted GDB remote serial protocol client for mote sim --gdb
 * (docs/debug.md §9, test/debug.sh): it connects to localhost:PORT, reads
 * the target description, sets a breakpoint at ADDR (the address the line
 * table gives for a file and line), continues, and checks that the core
 * stopped there; then a step, memory written and read back, the
 * breakpoint removed, and kill. Exits 0 when every reply is as expected.
 *
 * With THREAD (docs/debug.md §9.1: a thread per core), ADDR is in the
 * code of core THREAD - 1 of a two-core program: the continue stops every
 * core with that thread named (T05thread:N;), the thread list has both
 * cores, the registers of thread N are that core's (its pc at ADDR), and
 * a step of thread N (Hc) moves its pc; thread 3 is none.
 *
 * usage: test_rsp PORT ADDR [THREAD] */

#define _XOPEN_SOURCE 700  /* POSIX: sockets, nanosleep */

#include "check.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int fd = -1;
static char rbuf[16384];

static int rd(void)
{
	unsigned char c;
	return recv(fd, &c, 1, 0) == 1 ? c : -1;
}

/* Sends one packet, waits for its '+', reads the reply into rbuf. */
static const char *cmd(const char *body)
{
	char pkt[4200];
	unsigned sum = 0;
	for (const char *s = body; *s; s++)
		sum += (unsigned char)*s;
	int n = snprintf(pkt, sizeof pkt, "$%s#%02x", body, sum & 0xFF);
	if (send(fd, pkt, (size_t)n, 0) != n)
		return "";
	int c;
	while ((c = rd()) >= 0 && c != '+')
		;
	while ((c = rd()) >= 0 && c != '$')
		;
	size_t k = 0;
	while ((c = rd()) >= 0 && c != '#')
		if (k + 1 < sizeof rbuf)
			rbuf[k++] = (char)c;
	rbuf[k] = 0;
	rd();
	rd();
	send(fd, "+", 1, 0);
	printf("%s -> %.60s\n", body, rbuf);
	return rbuf;
}

static uint32_t le32(const char *h)
{
	uint32_t v = 0;
	for (int i = 0; i < 4; i++) {
		char b[3] = {h[2 * i], h[2 * i + 1], 0};
		v |= (uint32_t)strtoul(b, NULL, 16) << (8 * i);
	}
	return v;
}

/* A stop: S05 with one core running, T05thread:N; with more. */
static int stop_ok(const char *r)
{
	return !strcmp(r, "S05") || !strncmp(r, "T05thread:", 10);
}

static uint32_t pc_now(void)
{
	const char *g = cmd("g");
	CHECK(strlen(g) == 8 * 17);
	return strlen(g) >= 8 * 16 ? le32(g + 8 * 15) : 0;
}

int main(int argc, char **argv)
{
	if (argc != 3 && argc != 4) {
		fprintf(stderr, "usage: test_rsp PORT ADDR [THREAD]\n");
		return 2;
	}
	int port = atoi(argv[1]);
	uint32_t at = (uint32_t)strtoul(argv[2], NULL, 0);
	int thread = argc == 4 ? atoi(argv[3]) : 0;
	struct sockaddr_in a;
	memset(&a, 0, sizeof a);
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)port);
	a.sin_addr.s_addr = htonl(0x7F000001u);   /* 127.0.0.1 */
	for (int tries = 0; tries < 100; tries++) {
		fd = socket(AF_INET, SOCK_STREAM, 0);
		if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0)
			break;
		close(fd);
		fd = -1;
		struct timespec ts = {0, 50000000};
		nanosleep(&ts, NULL);
	}
	if (fd < 0) {
		fprintf(stderr, "test_rsp: cannot connect to localhost:%d\n", port);
		return 1;
	}
	CHECK(strstr(cmd("qSupported:multiprocess+;xmlRegisters=arm"), "qXfer:features:read+") != NULL);
	const char *x = cmd("qXfer:features:read:target.xml:0,fff");
	CHECK(x[0] == 'l' && strstr(x, "org.gnu.gdb.arm.m-profile") && strstr(x, "xpsr"));
	CHECK(!strcmp(cmd("?"), "S05"));
	CHECK(!strcmp(cmd("qAttached"), "1"));
	CHECK(!strcmp(cmd("Hg0"), "OK"));
	uint32_t pc0 = pc_now();
	char q[128];
	snprintf(q, sizeof q, "pf");
	CHECK(le32(cmd(q)) == pc0);
	CHECK(!strcmp(cmd("p20"), "xxxxxxxx"));   /* no such register */
	snprintf(q, sizeof q, "m%x,4", pc0);
	CHECK(strlen(cmd(q)) == 8);
	snprintf(q, sizeof q, "Z0,%x,2", at);
	CHECK(!strcmp(cmd(q), "OK"));
	const char *stop = cmd("c");
	CHECK(stop_ok(stop));
	if (thread) {
		/* every core stopped; the thread that met the breakpoint is named */
		snprintf(q, sizeof q, "T05thread:%x;", thread);
		CHECK(!strcmp(stop, q));
		CHECK(!strcmp(cmd("qfThreadInfo"), "m1,2"));
		CHECK(!strcmp(cmd("qsThreadInfo"), "l"));
		snprintf(q, sizeof q, "QC%x", thread);
		CHECK(!strcmp(cmd("qC"), q));
		CHECK(!strcmp(cmd("T1"), "OK") && !strcmp(cmd("T2"), "OK"));
		CHECK(!strcmp(cmd("T3"), "E01") && !strcmp(cmd("Hg3"), "E01"));
		snprintf(q, sizeof q, "qThreadExtraInfo,%x", thread);
		CHECK(!strcmp(cmd(q), thread == 1 ? "636f72652030" : "636f72652031"));   /* core N */
		snprintf(q, sizeof q, "Hg%x", 3 - thread);   /* the other core: elsewhere */
		CHECK(!strcmp(cmd(q), "OK"));
		uint32_t other = pc_now();
		printf("the other core at 0x%08x\n", other);
		CHECK(other != at);
		snprintf(q, sizeof q, "Hg%x", thread);
		CHECK(!strcmp(cmd(q), "OK"));
		snprintf(q, sizeof q, "Hc%x", thread);
		CHECK(!strcmp(cmd(q), "OK"));
	}
	uint32_t pc = pc_now();
	printf("stopped at 0x%08x, the breakpoint at 0x%08x\n", pc, at);
	CHECK(pc == at);
	stop = cmd("s");
	CHECK(stop_ok(stop));
	if (thread) {
		snprintf(q, sizeof q, "T05thread:%x;", thread);
		CHECK(!strcmp(stop, q));   /* the step was that core's */
	}
	CHECK(pc_now() != at);
	/* memory below the stack pointer: written, read back */
	uint32_t sp = le32(cmd("pd"));
	snprintf(q, sizeof q, "M%x,4:efbeadde", sp - 256);
	CHECK(!strcmp(cmd(q), "OK"));
	snprintf(q, sizeof q, "m%x,4", sp - 256);
	CHECK(!strcmp(cmd(q), "efbeadde"));
	snprintf(q, sizeof q, "P0=78563412");
	CHECK(!strcmp(cmd(q), "OK"));
	CHECK(le32(cmd("p0")) == 0x12345678);
	snprintf(q, sizeof q, "z0,%x,2", at);
	CHECK(!strcmp(cmd(q), "OK"));
	CHECK(!strcmp(cmd("vMustReplyEmpty"), ""));
	CHECK(!strcmp(cmd("!"), "OK"));
	CHECK(!strcmp(cmd("k"), "X09"));
	close(fd);
	return CHECK_DONE();
}
