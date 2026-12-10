/* The GDB remote serial protocol (docs/debug.md §9, §12): one connection,
 * a thread per running core (§9.1; core 0's alone where the backend has
 * one), breakpoints by address (Z0/Z1),
 * memory, and the m-profile target description so the debugger knows the
 * registers, in front of a backend: the Cortex-M simulator here (gyr sim
 * --gdb: software breakpoints, peek and poke), a CMSIS-DAP probe in
 * dap_gdb.c. */

#define _XOPEN_SOURCE 700  /* POSIX: sockets, poll */

#include "gdbstub.h"

#include "diag.h"
#include "sim_cm.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
/* Winsock (gyr built with MSVC, src/win32/): a SOCKET fits an int, as
 * Windows documents; its pollfd and POLLIN are winsock2.h's. */
#include <winsock2.h>
#include <ws2tcpip.h>
#define sock_close(fd) closesocket((SOCKET)(fd))
#define sock_poll(p, n, t) WSAPoll(p, n, t)
#define sock_recv(fd, b, n) recv((SOCKET)(fd), (char *)(b), (int)(n), 0)
#define sock_send(fd, b, n) send((SOCKET)(fd), (const char *)(b), (int)(n), 0)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define sock_close(fd) close(fd)
#define sock_poll(p, n, t) poll(p, n, t)
#define sock_recv(fd, b, n) recv(fd, b, n, 0)
#define sock_send(fd, b, n) send(fd, b, n, 0)
#endif

int gdb_listen(int port, int *bound)
{
#ifdef _WIN32
	static int started;
	WSADATA wsa;
	if (!started && WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
		error_plain("gdb: cannot start Winsock");
		return -1;
	}
	started = 1;
	SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
	int fd = s == INVALID_SOCKET ? -1 : (int)s;
#else
	int fd = socket(AF_INET, SOCK_STREAM, 0);
#endif
	if (fd < 0) {
		error_plain("gdb: cannot make a socket: %s", strerror(errno));
		return -1;
	}
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const void *)&one, sizeof one);
	struct sockaddr_in a;
	memset(&a, 0, sizeof a);
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)port);
	a.sin_addr.s_addr = htonl(0x7F000001u);   /* 127.0.0.1 */
	socklen_t al = sizeof a;
	if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, 1) != 0 ||
	    getsockname(fd, (struct sockaddr *)&a, &al) != 0) {
		error_plain("gdb: cannot listen on localhost:%d: %s", port, strerror(errno));
		sock_close(fd);
		return -1;
	}
	*bound = ntohs(a.sin_port);
	return fd;
}

void gdb_close(int fd)
{
	sock_close(fd);
}

struct stub {
	int fd;
	FILE *log;
	int interrupted;
	int gone;
	int gt, ct;    /* Hg's thread (a core, 0-based) and Hc's (-1: any) */
};

/* m-profile registers: r0..r12, sp, lr, pc, and xpsr at 25 (gdb's numbering) */
static const char target_xml[] =
	"<?xml version=\"1.0\"?><!DOCTYPE target SYSTEM \"gdb-target.dtd\">"
	"<target version=\"1.0\"><architecture>arm</architecture>"
	"<feature name=\"org.gnu.gdb.arm.m-profile\">"
	"<reg name=\"r0\" bitsize=\"32\" regnum=\"0\"/><reg name=\"r1\" bitsize=\"32\"/>"
	"<reg name=\"r2\" bitsize=\"32\"/><reg name=\"r3\" bitsize=\"32\"/>"
	"<reg name=\"r4\" bitsize=\"32\"/><reg name=\"r5\" bitsize=\"32\"/>"
	"<reg name=\"r6\" bitsize=\"32\"/><reg name=\"r7\" bitsize=\"32\"/>"
	"<reg name=\"r8\" bitsize=\"32\"/><reg name=\"r9\" bitsize=\"32\"/>"
	"<reg name=\"r10\" bitsize=\"32\"/><reg name=\"r11\" bitsize=\"32\"/>"
	"<reg name=\"r12\" bitsize=\"32\"/><reg name=\"sp\" bitsize=\"32\" type=\"data_ptr\"/>"
	"<reg name=\"lr\" bitsize=\"32\"/><reg name=\"pc\" bitsize=\"32\" type=\"code_ptr\"/>"
	"<reg name=\"xpsr\" bitsize=\"32\" regnum=\"25\"/>"
	"</feature></target>";

static int hexval(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
		: c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* Two hex digits (a bad digit counts as 15: the packet's checksum held) */
static uint8_t hexbyte(const char *s)
{
	return (uint8_t)(((unsigned)hexval(s[0]) & 15) << 4 | ((unsigned)hexval(s[1]) & 15));
}

static int getbyte(struct stub *t)
{
	unsigned char c;
	ssize_t n = sock_recv(t->fd, &c, 1);
	if (n != 1) {
		t->gone = 1;
		return -1;
	}
	return c;
}

static void put(struct stub *t, const char *data, size_t n)
{
	char pkt[2 * GDB_MAX_PACKET + 8];
	unsigned sum = 0;
	if (n > 2 * GDB_MAX_PACKET)
		n = 2 * GDB_MAX_PACKET;
	pkt[0] = '$';
	for (size_t i = 0; i < n; i++) {
		pkt[1 + i] = data[i];
		sum += (unsigned char)data[i];
	}
	snprintf(pkt + 1 + n, 4, "#%02x", sum & 0xFF);
	if (t->log)
		fprintf(t->log, "gdb: <- %.*s\n", (int)(n > 120 ? 120 : n), data);
	if (sock_send(t->fd, pkt, n + 4) != (ssize_t)(n + 4))
		t->gone = 1;
	/* the acknowledgement (gyr never asks for no-ack mode) */
	int c = t->gone ? -1 : getbyte(t);
	if (c == '-' && !t->gone)
		sock_send(t->fd, pkt, n + 4);
}

static void reply(struct stub *t, const char *s)
{
	put(t, s, strlen(s));
}

/* The next packet's body into buf (NUL-terminated), acknowledged; 0x03
 * between packets is an interrupt. -1 when the debugger hung up. */
static int get_packet(struct stub *t, char *buf, size_t cap)
{
	for (;;) {
		int c;
		do {
			c = getbyte(t);
			if (c == 3)
				t->interrupted = 1;
		} while (c >= 0 && c != '$');
		if (c < 0)
			return -1;
		size_t n = 0;
		unsigned sum = 0;
		while ((c = getbyte(t)) >= 0 && c != '#') {
			if (n + 1 < cap)
				buf[n++] = (char)c;
			sum += (unsigned)c;
		}
		int h = getbyte(t), l = getbyte(t);
		if (c < 0 || h < 0 || l < 0)
			return -1;
		buf[n] = 0;
		int ok = hexval(h) >= 0 && hexval(l) >= 0 && (unsigned)(hexval(h) * 16 + hexval(l)) == (sum & 0xFF);
		sock_send(t->fd, ok ? "+" : "-", 1);
		if (ok) {
			if (t->log)
				fprintf(t->log, "gdb: -> %.*s\n", (int)(n > 120 ? 120 : n), buf);
			return 0;
		}
	}
}

static void hex32(char *out, uint32_t v)
{
	static const char d[] = "0123456789abcdef";
	for (int i = 0; i < 4; i++) {
		out[2 * i] = d[(v >> (8 * i + 4)) & 15];
		out[2 * i + 1] = d[(v >> (8 * i)) & 15];
	}
}

static uint32_t parse_hex32le(const char *s)
{
	uint32_t v = 0;
	for (int i = 0; i < 4; i++)
		v |= (uint32_t)hexbyte(s + 2 * i) << (8 * i);
	return v;
}

static int reg_of(uint32_t n)
{
	return n <= 15 ? (int)n : n == 25 ? 16 : -1;   /* xpsr is gdb's 25 */
}

/* Asked by a backend while the target runs: has the debugger sent an
 * interrupt (0x03), or hung up? */
static int poll_debugger(void *ctx)
{
	struct stub *t = ctx;
	struct pollfd p = {t->fd, POLLIN, 0};
	if (sock_poll(&p, 1, 0) <= 0)
		return 0;
	unsigned char c;
	if (sock_recv(t->fd, &c, 1) != 1) {
		t->gone = 1;
		return 1;
	}
	if (c == 3) {
		t->interrupted = 1;
		return 1;
	}
	return 0;
}

/* The cores that run now: their threads are 1, 2, … (core + 1). */
static int nthreads(const struct gdb_backend *b)
{
	int n = b->threads ? b->threads(b->ctx) : 1;
	return n < 1 ? 1 : n;
}

/* After a continue or a step: S05 (a breakpoint or a step), S02 (an
 * interrupt), W00 when the program ended (its run's end, a break), X0b
 * after a simulator error; with more than one core running, T05 (T02)
 * naming the thread that stopped, which becomes the current one. */
static void stopped(struct stub *t, const struct gdb_backend *b, int st)
{
	if (st == GDB_STOP_TRAP) {
		if (nthreads(b) > 1) {
			char r[32];
			t->gt = b->stopper ? b->stopper(b->ctx) : 0;
			snprintf(r, sizeof r, "T%sthread:%x;", t->interrupted ? "02" : "05", t->gt + 1);
			reply(t, r);
		} else {
			reply(t, t->interrupted ? "S02" : "S05");
		}
		t->interrupted = 0;
	} else {
		reply(t, st == GDB_STOP_ERROR ? "X0b" : "W00");
	}
}

int gdb_serve_backend(const struct gdb_backend *b, int lfd, FILE *log)
{
#ifdef _WIN32
	SOCKET s = accept((SOCKET)lfd, NULL, NULL);
	int fd = s == INVALID_SOCKET ? -1 : (int)s;
#else
	int fd = accept(lfd, NULL, NULL);
#endif
	sock_close(lfd);
	if (fd < 0) {
		error_plain("gdb: no debugger connected: %s", strerror(errno));
		return -1;
	}
	struct stub t;
	memset(&t, 0, sizeof t);
	t.fd = fd;
	t.log = log;
	t.ct = -1;
	static char buf[GDB_MAX_PACKET + 1];
	static char out[2 * GDB_MAX_PACKET + 1];
	static uint8_t mem[GDB_MAX_PACKET / 2];
	void *c = b->ctx;
	while (!t.gone && get_packet(&t, buf, sizeof buf) == 0) {
		char *p = buf;
		if (b->select)
			b->select(c, t.gt);   /* the registers of Hg's core */
		if (!strcmp(p, "?")) {
			if (b->state(c) == GDB_STOP_TRAP && nthreads(b) > 1) {
				snprintf(out, sizeof out, "T05thread:%x;", t.gt + 1);
				reply(&t, out);
			} else {
				reply(&t, b->state(c) == GDB_STOP_TRAP ? "S05" : "W00");
			}
		} else if (!strncmp(p, "qSupported", 10)) {
			snprintf(out, sizeof out, "PacketSize=%x;qXfer:features:read+", GDB_MAX_PACKET);
			reply(&t, out);
		} else if (!strncmp(p, "qXfer:features:read:target.xml:", 31)) {
			char *e;
			unsigned long off = strtoul(p + 31, &e, 16), len = *e == ',' ? strtoul(e + 1, NULL, 16) : 0;
			size_t total = sizeof target_xml - 1;
			if (len > GDB_MAX_PACKET - 1)
				len = GDB_MAX_PACKET - 1;
			if (off >= total) {
				reply(&t, "l");
			} else {
				size_t n = total - off < len ? total - off : len;
				out[0] = off + n >= total ? 'l' : 'm';
				memcpy(out + 1, target_xml + off, n);
				put(&t, out, n + 1);
			}
		} else if (p[0] == 'g') {
			for (int r = 0; r < 17; r++)
				hex32(out + 8 * r, b->reg(c, r));
			put(&t, out, 8 * 17);
		} else if (p[0] == 'G') {
			size_t n = strlen(p + 1);
			for (int r = 0; r < 17 && (size_t)(8 * r + 8) <= n; r++)
				b->set_reg(c, r, parse_hex32le(p + 1 + 8 * r));
			reply(&t, "OK");
		} else if (p[0] == 'p') {
			int r = reg_of((uint32_t)strtoul(p + 1, NULL, 16));
			if (r < 0) {
				reply(&t, "xxxxxxxx");
			} else {
				hex32(out, b->reg(c, r));
				put(&t, out, 8);
			}
		} else if (p[0] == 'P') {
			char *e;
			int r = reg_of((uint32_t)strtoul(p + 1, &e, 16));
			if (r < 0 || *e != '=' || strlen(e + 1) < 8) {
				reply(&t, "E01");
			} else {
				b->set_reg(c, r, parse_hex32le(e + 1));
				reply(&t, "OK");
			}
		} else if (p[0] == 'm') {
			char *e;
			uint32_t a = (uint32_t)strtoul(p + 1, &e, 16);
			uint32_t n = *e == ',' ? (uint32_t)strtoul(e + 1, NULL, 16) : 0;
			if (n > GDB_MAX_PACKET / 2)
				n = GDB_MAX_PACKET / 2;
			static const char d[] = "0123456789abcdef";
			if (b->read(c, a, mem, n) != 0) {
				reply(&t, "E01");
				continue;
			}
			for (uint32_t i = 0; i < n; i++) {
				out[2 * i] = d[mem[i] >> 4];
				out[2 * i + 1] = d[mem[i] & 15];
			}
			put(&t, out, 2 * n);
		} else if (p[0] == 'M') {
			char *e, *q;
			uint32_t a = (uint32_t)strtoul(p + 1, &e, 16);
			uint32_t n = *e == ',' ? (uint32_t)strtoul(e + 1, &q, 16) : 0;
			int bad = *e != ',' || *q != ':' || strlen(q + 1) < 2 * (size_t)n || n > sizeof mem;
			for (uint32_t i = 0; !bad && i < n; i++)
				mem[i] = hexbyte(q + 1 + 2 * i);
			bad = bad || b->write(c, a, mem, n) != 0;
			reply(&t, bad ? "E01" : "OK");
		} else if ((p[0] == 'Z' || p[0] == 'z') && (p[1] == '0' || p[1] == '1') && p[2] == ',') {
			uint32_t a = (uint32_t)strtoul(p + 3, NULL, 16) & ~1u;
			/* E0e: no room for another (GDB_MAX_BREAKS, or the probe's FPB) */
			reply(&t, b->brk(c, a, p[0] == 'Z') != 0 ? "E0e" : "OK");
		} else if (p[0] == 'c' || p[0] == 's') {
			if (p[1])
				b->set_reg(c, 15, (uint32_t)strtoul(p + 1, NULL, 16));
			if (b->select && p[0] == 's')   /* a step of Hc's core, else Hg's */
				b->select(c, t.ct >= 0 ? t.ct : t.gt);
			int st = b->resume(c, p[0] == 's', poll_debugger, &t);
			if (t.gone)
				break;
			stopped(&t, b, st);
		} else if (!strcmp(p, "qAttached")) {
			reply(&t, "1");
		} else if (!strcmp(p, "qC")) {
			snprintf(out, sizeof out, "QC%x", t.gt + 1);
			reply(&t, out);
		} else if (!strcmp(p, "qfThreadInfo")) {
			size_t len = (size_t)snprintf(out, sizeof out, "m1");
			for (int k = 2; k <= nthreads(b) && len < 64; k++)
				len += (size_t)snprintf(out + len, sizeof out - len, ",%x", k);
			reply(&t, out);
		} else if (!strcmp(p, "qsThreadInfo")) {
			reply(&t, "l");
		} else if (!strncmp(p, "qThreadExtraInfo,", 17)) {
			long k = strtol(p + 17, NULL, 16);
			char name[32];   /* any long */
			snprintf(name, sizeof name, "core %ld", k > 0 ? k - 1 : 0);
			static const char d[] = "0123456789abcdef";
			size_t i = 0;
			for (; name[i]; i++) {
				out[2 * i] = d[(unsigned char)name[i] >> 4];
				out[2 * i + 1] = d[name[i] & 15];
			}
			put(&t, out, 2 * i);
		} else if (p[0] == 'H' && (p[1] == 'g' || p[1] == 'c')) {
			/* Hg, Hc: a thread (-1 all, 0 any) */
			long k = strtol(p + 2, NULL, 16);
			if (k > nthreads(b)) {
				reply(&t, "E01");
			} else {
				if (p[1] == 'g' && k > 0)
					t.gt = (int)k - 1;
				if (p[1] == 'c')
					t.ct = k > 0 ? (int)k - 1 : -1;
				reply(&t, "OK");
			}
		} else if (p[0] == 'T') {
			long k = strtol(p + 1, NULL, 16);   /* is thread k alive? */
			reply(&t, k >= 1 && k <= nthreads(b) ? "OK" : "E01");
		} else if (p[0] == 'H') {
			reply(&t, "OK");
		} else if (!strncmp(p, "qSymbol", 7)) {
			reply(&t, "OK");
		} else if (p[0] == 'D') {
			reply(&t, "OK");
			break;
		} else if (!strcmp(p, "!")) {
			reply(&t, "OK");    /* extended mode: the same server */
		} else if (!strncmp(p, "vKill", 5)) {
			reply(&t, "OK");
			break;
		} else if (p[0] == 'k') {
			reply(&t, "X09");   /* lldb waits for one; gdb has hung up */
			break;
		} else {
			reply(&t, "");   /* not supported */
		}
	}
	if (b->detach)
		b->detach(c);
	sock_close(fd);
	return 0;
}

/* ---- the simulator's backend ---------------------------------------------------------- */

struct simb {
	struct cms *s;
	int cur;       /* the core the debugger looks at, and steps (Hg, Hc) */
	int hit;       /* the core whose breakpoint or step stopped the run */
	uint32_t brk[GDB_MAX_BREAKS];
	uint32_t nbrk;
	unsigned polls;
	int (*poll)(void *);
	void *pctx;
};

static uint32_t sim_reg(void *ctx, int r)
{
	struct simb *b = ctx;
	return cms_reg(b->s, b->cur, r < 16 ? r : CMS_R_XPSR);
}

static void sim_set_reg(void *ctx, int r, uint32_t v)
{
	struct simb *b = ctx;
	cms_set_reg(b->s, b->cur, r < 16 ? r : CMS_R_XPSR, v);
}

static int sim_read(void *ctx, uint32_t a, uint8_t *m, uint32_t n)
{
	struct simb *b = ctx;
	for (uint32_t i = 0; i < n; i++)
		m[i] = cms_peek(b->s, a + i);
	return 0;
}

static int sim_write(void *ctx, uint32_t a, const uint8_t *m, uint32_t n)
{
	struct simb *b = ctx;
	for (uint32_t i = 0; i < n; i++)
		if (cms_poke(b->s, a + i, m[i]) != 0)
			return -1;
	return 0;
}

static int sim_brk(void *ctx, uint32_t a, int set)
{
	struct simb *b = ctx;
	uint32_t i = 0;
	while (i < b->nbrk && b->brk[i] != a)
		i++;
	if (set && i == b->nbrk && b->nbrk == GDB_MAX_BREAKS)
		return -1;   /* more than GDB_MAX_BREAKS at once */
	if (set && i == b->nbrk)
		b->brk[b->nbrk++] = a;
	if (!set && i < b->nbrk)
		b->brk[i] = b->brk[--b->nbrk];
	return 0;
}

static int at_break(void *ctx)
{
	struct simb *b = ctx;
	/* the core that just stepped, at a breakpoint: every core stops there
	 * (docs/debug.md §9.1) */
	int k = cms_core(b->s);
	uint32_t pc = cms_reg(b->s, k, CMS_R_PC);
	for (uint32_t i = 0; i < b->nbrk; i++)
		if (b->brk[i] == pc) {
			b->hit = k;
			return 1;
		}
	/* now and then: has the debugger sent an interrupt? */
	return ++b->polls % 65536 == 0 && b->poll(b->pctx);
}

/* The stepping core took a step (the others run meanwhile), or the
 * debugger sent an interrupt. */
static int cur_ran(void *ctx)
{
	struct simb *b = ctx;
	return cms_core(b->s) == b->cur || (++b->polls % 65536 == 0 && b->poll(b->pctx));
}

/* A step of the core the debugger steps: the other cores' steps up to it
 * (with two cores, cms_step steps whichever is behind). */
static enum cms_stop step_cur(struct simb *b)
{
	enum cms_stop st = cms_step(b->s);
	if (st == CMS_RUNNING && cms_core(b->s) != b->cur)
		st = cms_run_hook(b->s, cur_ran, b);
	return st;
}

static int sim_resume(void *ctx, int step, int (*poll)(void *), void *pctx)
{
	struct simb *b = ctx;
	b->poll = poll;
	b->pctx = pctx;
	b->hit = b->cur;
	/* one step first: a breakpoint at the pc does not stop it again */
	enum cms_stop st = step_cur(b);
	if (!step && st == CMS_RUNNING && !at_break(b))
		st = cms_run_hook(b->s, at_break, b);
	return st == CMS_RUNNING ? GDB_STOP_TRAP : st == CMS_STOP_ERROR ? GDB_STOP_ERROR : GDB_STOP_EXIT;
}

/* The cores that run: core 0, and each other core once started (a held
 * core is no thread yet). */
static int sim_threads(void *ctx)
{
	struct simb *b = ctx;
	int n = 1;
	while (n < 4 && n < CM_MAX_CORES && n < cms_ncores(b->s) && !cms_core_held(b->s, n))
		n++;
	return n;
}

static void sim_select(void *ctx, int core)
{
	struct simb *b = ctx;
	b->cur = core < sim_threads(ctx) ? core : 0;
}

static int sim_stopper(void *ctx)
{
	struct simb *b = ctx;
	return b->hit;
}

static int sim_state(void *ctx)
{
	struct simb *b = ctx;
	return cms_stopped(b->s) == CMS_RUNNING ? GDB_STOP_TRAP : GDB_STOP_EXIT;
}

int gdb_serve(struct cms *s, int lfd, FILE *log)
{
	static struct simb sb;
	memset(&sb, 0, sizeof sb);
	sb.s = s;
	struct gdb_backend b = {&sb, sim_reg, sim_set_reg, sim_read, sim_write, sim_brk, sim_resume,
				sim_state, NULL, sim_threads, sim_select, sim_stopper};
	return gdb_serve_backend(&b, lfd, log);
}
