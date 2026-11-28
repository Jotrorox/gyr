/* netclient: the other station of the simulator's network device
 * (docs/sim_net.md §7). It speaks Ethernet itself — ARP (RFC 826), IPv4
 * (RFC 791) with the Internet checksum (RFC 1071), ICMP echo (RFC 792), a
 * DHCP server (RFC 2131, RFC 2132), a small TCP client (RFC 9293) — and
 * shares no code with std.net. Two transports: the simulator's records on
 * a socket pair (fd: docs/sim_net.md §3, its clock the records' times), or
 * a Linux TAP interface through a packet socket (tap: the wall clock).
 *
 *   netclient [-f SECONDS] [-p MS] [-c N] [-s SEED] fd -- COMMAND...
 *   netclient [-f SECONDS] [-p MS] [-c N] [-s SEED] tap NAME
 *
 * The steps, each with a deadline: DHCP, ping, a TCP echo over N
 * connections established at once, the fuzz, a ping and a connection
 * again. A line per step, then "client ok" (exit 0) or "client FAIL"
 * (exit 1); 2 for a usage or system error.
 *
 *   netclient [-c N] [-r ROUNDS] sock PORT CTLPORT
 *
 * The socket mode (docs/os.md §3.5): the same TCP echo, through the host's
 * own sockets, against a host's echo server on 127.0.0.1:PORT (task 75's,
 * test/uring/echo): N connections (up to 20 000) made at most 64 at a
 * time and all held open, ROUNDS rounds of a 32-byte message on every one
 * of them read back and compared, then one connection to CTLPORT, whose
 * line (the server's measurement of itself, idle) is printed. */

#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/if_packet.h>
#include <net/if.h>
#include <sys/ioctl.h>
#endif

#define FRAME_MAX 1514
#define MS ((uint64_t)1000000)          /* ns */
#define MAX_CONNS 64
#define DATA_LEN 1000                   /* bytes each connection echoes */
#define RTO (300 * MS)
#define PACE 4                          /* frames the TCP and ping steps send per 1 ms */

static const uint8_t MY_MAC[6] = {2, 0, 0, 0, 0, 1};
static const uint8_t BCAST[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
#define MY_IP 0x0A3E0001u               /* 10.62.0.1 */
#define DEV_IP 0x0A3E0002u              /* 10.62.0.2, the lease */
#define OTHER_IP 0x0A3E004Du            /* 10.62.0.77: the fuzz's sender */

/* ---- the transports ------------------------------------------------------------------------- */

enum { M_FD, M_TAP };
static int mode, lfd = -1;
static pid_t child = -1;
static uint64_t now;                    /* ns of the clock */

__attribute__((format(printf, 1, 2))) static void die(const char *fmt, ...);
static void die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fputs("client error: ", stdout);
	vprintf(fmt, ap);
	fputc('\n', stdout);
	va_end(ap);
	if (child > 0)
		kill(child, SIGTERM);
	exit(2);
}

__attribute__((format(printf, 1, 2))) static void out(const char *fmt, ...);
static void out(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	printf("client %8.3f s  ", (double)now / 1e9);
	vprintf(fmt, ap);
	fputc('\n', stdout);
	fflush(stdout);
	va_end(ap);
}

static void write_all(const uint8_t *b, size_t n)
{
	while (n) {
		ssize_t w = write(lfd, b, n);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			die("the simulator's socket: %s", strerror(errno));
		b += w, n -= (size_t)w;
	}
}

static int read_all(uint8_t *b, size_t n)
{
	size_t got = 0;
	while (got < n) {
		ssize_t r = read(lfd, b + got, n - got);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		got += (size_t)r;
	}
	return 0;
}

static void record(uint8_t type, const uint8_t *b, uint32_t n)
{
	uint8_t h[3] = {type, (uint8_t)(n >> 8), (uint8_t)n};
	write_all(h, 3);
	if (n)
		write_all(b, n);
}

static uint64_t sent_frames;

/* fd mode: the frames go as records at the next sync (one made while the
 * simulator runs waits for it, so neither side writes while the other
 * does not read) */
static uint8_t txq[1 << 18];
static size_t ntxq;

static void flush_txq(void)
{
	write_all(txq, ntxq);
	ntxq = 0;
}

static void xmit(const uint8_t *f, uint32_t n)
{
	sent_frames++;
	if (mode == M_FD) {
		if (ntxq + 3 + n > sizeof txq)
			die("more than %zu bytes of frames queued for one sync", sizeof txq);
		txq[ntxq] = 'F', txq[ntxq + 1] = (uint8_t)(n >> 8), txq[ntxq + 2] = (uint8_t)n;
		memcpy(txq + ntxq + 3, f, n);
		ntxq += 3 + n;
		return;
	}
	if (send(lfd, f, n, 0) < 0 && errno != EAGAIN && errno != ENOBUFS)
		die("the packet socket: %s", strerror(errno));
}

/* ---- frames --------------------------------------------------------------------------------- */

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16), put16(p + 2, v); }
static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t get32(const uint8_t *p) { return get16(p) << 16 | get16(p + 2); }

/* RFC 1071: the ones' complement sum, folded */
static uint32_t sum(const uint8_t *p, uint32_t n, uint32_t s)
{
	for (uint32_t i = 0; i + 1 < n; i += 2)
		s += get16(p + i);
	if (n & 1)
		s += (uint32_t)p[n - 1] << 8;
	return s;
}

static uint16_t fold(uint32_t s)
{
	while (s >> 16)
		s = (s & 0xffff) + (s >> 16);
	return (uint16_t)~s;
}

static uint8_t dev_mac[6];
static int have_dev_mac;

/* Ethernet and IPv4 headers for a packet of len bytes of payload; the frame's length */
static uint32_t ip_frame(uint8_t *f, const uint8_t *dst, uint32_t src_ip, uint32_t dst_ip, int proto,
			 uint32_t len)
{
	static uint16_t ident = 1;
	memcpy(f, dst, 6);
	memcpy(f + 6, MY_MAC, 6);
	put16(f + 12, 0x0800);
	uint8_t *ip = f + 14;
	ip[0] = 0x45, ip[1] = 0;
	put16(ip + 2, 20 + len);
	put16(ip + 4, ident++);
	put16(ip + 6, 0x4000);
	ip[8] = 64, ip[9] = (uint8_t)proto;
	put16(ip + 10, 0);
	put32(ip + 12, src_ip);
	put32(ip + 16, dst_ip);
	put16(ip + 10, fold(sum(ip, 20, 0)));
	return 34 + len;
}

/* the UDP or TCP checksum with RFC 768's pseudo-header */
static uint16_t l4sum(const uint8_t *ip, const uint8_t *seg, uint32_t len)
{
	uint32_t s = sum(ip + 12, 8, 0) + ip[9] + len;
	return fold(sum(seg, len, s));
}

static uint32_t udp_frame(uint8_t *f, const uint8_t *dst, uint32_t dst_ip, int sport, int dport,
			  const uint8_t *data, uint32_t len)
{
	uint32_t n = ip_frame(f, dst, MY_IP, dst_ip, 17, 8 + len);
	uint8_t *u = f + 34;
	put16(u, (uint32_t)sport), put16(u + 2, (uint32_t)dport), put16(u + 4, 8 + len), put16(u + 6, 0);
	memcpy(u + 8, data, len);
	uint16_t c = l4sum(f + 14, u, 8 + len);
	put16(u + 6, c ? c : 0xffff);
	return n;
}

enum { FIN = 1, SYN = 2, RST = 4, PSH = 8, ACK = 16 };

static uint32_t tcp_frame(uint8_t *f, uint32_t src_ip, uint32_t dst_ip, int sport, int dport, uint32_t seq,
			  uint32_t ack, int flags, uint32_t wnd, const uint8_t *data, uint32_t len, int mss)
{
	uint32_t hl = mss ? 24 : 20;
	uint32_t n = ip_frame(f, have_dev_mac ? dev_mac : BCAST, src_ip, dst_ip, 6, hl + len);
	uint8_t *t = f + 34;
	put16(t, (uint32_t)sport), put16(t + 2, (uint32_t)dport);
	put32(t + 4, seq), put32(t + 8, ack);
	t[12] = (uint8_t)(hl / 4 << 4), t[13] = (uint8_t)flags;
	put16(t + 14, wnd), put16(t + 16, 0), put16(t + 18, 0);
	if (mss)
		t[20] = 2, t[21] = 4, put16(t + 22, (uint32_t)mss);
	if (len)
		memcpy(t + hl, data, len);
	put16(t + 16, l4sum(f + 14, t, hl + len));
	return n;
}

static uint32_t arp_frame(uint8_t *f, int op, const uint8_t *tha, uint32_t spa, uint32_t tpa)
{
	memcpy(f, op == 1 ? BCAST : tha, 6);
	memcpy(f + 6, MY_MAC, 6);
	put16(f + 12, 0x0806);
	uint8_t *a = f + 14;
	put16(a, 1), put16(a + 2, 0x0800), a[4] = 6, a[5] = 4, put16(a + 6, (uint32_t)op);
	memcpy(a + 8, MY_MAC, 6), put32(a + 14, spa);
	memcpy(a + 18, op == 1 ? (const uint8_t *)"\0\0\0\0\0\0" : tha, 6), put32(a + 24, tpa);
	memset(f + 42, 0, 18);
	return 60;
}

static uint32_t echo_frame(uint8_t *f, uint32_t src_ip, int seq)
{
	uint8_t icmp[64];
	icmp[0] = 8, icmp[1] = 0, put16(icmp + 2, 0), put16(icmp + 4, 0x6262), put16(icmp + 6, (uint32_t)seq);
	for (int k = 0; k < 56; k++)
		icmp[8 + k] = (uint8_t)(seq + k);
	put16(icmp + 2, fold(sum(icmp, 64, 0)));
	uint32_t n = ip_frame(f, have_dev_mac ? dev_mac : BCAST, src_ip, DEV_IP, 1, 64);
	memcpy(f + 34, icmp, 64);
	return n;
}

/* ---- the DHCP server (RFC 2131 §4.3) -------------------------------------------------------- */

static int leased;
static uint64_t bad_from_dev, frames_from_dev;

static void dhcp_reply(const uint8_t *bootp, uint32_t n, int type)
{
	uint8_t b[300], f[400];
	memset(b, 0, sizeof b);
	b[0] = 2, b[1] = 1, b[2] = 6;
	memcpy(b + 4, bootp + 4, 4);            /* xid */
	memcpy(b + 10, bootp + 10, 2);          /* flags */
	put32(b + 16, DEV_IP);                  /* yiaddr */
	put32(b + 20, MY_IP);                   /* siaddr */
	memcpy(b + 28, bootp + 28, 16);         /* chaddr */
	put32(b + 236, 0x63825363);
	uint8_t *o = b + 240;
	*o++ = 53, *o++ = 1, *o++ = (uint8_t)type;
	*o++ = 54, *o++ = 4, put32(o, MY_IP), o += 4;
	*o++ = 51, *o++ = 4, put32(o, 3600), o += 4;
	*o++ = 1, *o++ = 4, put32(o, 0xffffff00), o += 4;
	*o++ = 3, *o++ = 4, put32(o, MY_IP), o += 4;
	*o++ = 6, *o++ = 4, put32(o, MY_IP), o += 4;
	*o++ = 255;
	int bcast = (get16(bootp + 10) & 0x8000) != 0;
	(void)n;
	uint32_t len = udp_frame(f, bcast ? BCAST : bootp + 28, bcast ? 0xffffffffu : DEV_IP, 67, 68, b, 300);
	xmit(f, len);
}

static void dhcp_in(const uint8_t *b, uint32_t n)
{
	if (n < 240 || b[0] != 1 || get32(b + 236) != 0x63825363)
		return;
	int type = 0;
	uint32_t req = 0;
	for (uint32_t i = 240; i < n && b[i] != 255;) {
		if (b[i] == 0) {
			i++;
			continue;
		}
		if (i + 1 >= n || i + 2 + b[i + 1] > n)
			break;
		if (b[i] == 53 && b[i + 1] == 1)
			type = b[i + 2];
		if (b[i] == 50 && b[i + 1] == 4)
			req = get32(b + i + 2);
		i += 2 + b[i + 1];
	}
	memcpy(dev_mac, b + 28, 6);
	have_dev_mac = 1;
	if (type == 1) {
		out("dhcp: DISCOVER from %02x:%02x:%02x:%02x:%02x:%02x, OFFER of 10.62.0.2", b[28], b[29], b[30],
		    b[31], b[32], b[33]);
		dhcp_reply(b, n, 2);
	} else if (type == 3) {
		uint32_t want = req ? req : get32(b + 12);
		if (want != DEV_IP) {
			out("dhcp: REQUEST for %08" PRIx32 ", not the offer", want);
			return;
		}
		if (!leased)
			out("dhcp: REQUEST, ACK: 10.62.0.2/24, router 10.62.0.1, lease 3600 s");
		dhcp_reply(b, n, 5);
		leased = 1;
	}
}

/* ---- ping ----------------------------------------------------------------------------------- */

static int answered[16];
static uint64_t ping_bad;

static void icmp_in(const uint8_t *ip, const uint8_t *m, uint32_t n)
{
	if (n < 8 || m[0] != 0 || get16(m + 4) != 0x6262)
		return;
	int seq = (int)get16(m + 6);
	int ok = n == 64 && fold(sum(m, n, 0)) == 0 && get32(ip + 12) == DEV_IP && get32(ip + 16) == MY_IP;
	for (uint32_t k = 0; ok && k < 56; k++)
		ok = m[8 + k] == (uint8_t)(seq + (int)k);
	if (!ok)
		ping_bad++;
	else if (seq > 0 && seq < 16)
		answered[seq] = 1;
}

/* ---- the TCP client ------------------------------------------------------------------------- */

enum { C_IDLE, C_SYN_SENT, C_EST, C_DONE, C_FAILED };

struct conn {
	int state, id;
	uint16_t port;
	uint32_t iss, snd_una, snd_nxt, snd_max, rcv_nxt, wnd, mss;
	uint32_t echoed;                /* bytes received back, in order */
	int peer_fin, ack_due, bad;
	uint64_t rto_at;
};

static struct conn conns[MAX_CONNS + 1];
static int nconns = 32, data_go, close_go;
static int sock_rounds = 3;   /* the socket mode's rounds (-r) */
static uint64_t resets_sent;

static uint8_t pattern(int id, uint32_t k) { return (uint8_t)(id * 31 + k * 7 + (k >> 8)); }

static uint32_t fin_seq(const struct conn *c) { return c->iss + 1 + DATA_LEN; }

static void tcp_send(struct conn *c, int flags, uint32_t seq, const uint8_t *d, uint32_t len)
{
	uint8_t f[FRAME_MAX];
	uint32_t n = tcp_frame(f, MY_IP, DEV_IP, c->port, 7, seq, c->rcv_nxt, flags, 4096, d, len,
			       (flags & SYN) ? 1460 : 0);
	xmit(f, n);
	c->ack_due = 0;
}

static void conn_open(struct conn *c, int id, uint16_t port, uint32_t iss)
{
	memset(c, 0, sizeof *c);
	c->id = id, c->port = port, c->iss = iss;
	c->snd_una = c->snd_nxt = c->snd_max = iss;
	c->state = C_SYN_SENT;
	c->mss = 536;
}

/* What the connection sends now; the frames it took of the budget. */
static int conn_out(struct conn *c, int budget)
{
	int used = 0;
	if (c->state == C_SYN_SENT) {
		if (c->snd_max == c->iss || now >= c->rto_at) {
			tcp_send(c, SYN, c->iss, NULL, 0);
			c->snd_max = c->iss + 1;
			c->rto_at = now + RTO;
			used++;
		}
		return used;
	}
	if (c->state != C_EST)
		return 0;
	if (c->snd_una != c->snd_max && now >= c->rto_at) {
		c->snd_nxt = c->snd_una;    /* go back */
		c->rto_at = now + RTO;
	}
	uint32_t end = c->iss + 1 + DATA_LEN;
	while (data_go && used < budget && c->snd_nxt < end && c->snd_nxt - c->snd_una < c->wnd) {
		uint32_t len = end - c->snd_nxt, room = c->wnd - (c->snd_nxt - c->snd_una);
		if (len > room)
			len = room;
		if (len > c->mss)
			len = c->mss;
		uint8_t d[FRAME_MAX];
		for (uint32_t k = 0; k < len; k++)
			d[k] = pattern(c->id, c->snd_nxt - c->iss - 1 + k);
		if (c->snd_una == c->snd_max)
			c->rto_at = now + RTO;
		tcp_send(c, ACK | PSH, c->snd_nxt, d, len);
		c->snd_nxt += len;
		if (c->snd_nxt - c->snd_max < 0x80000000u)
			c->snd_max = c->snd_nxt;
		used++;
	}
	if (close_go && used < budget && c->snd_nxt == end && c->echoed == DATA_LEN) {
		if (c->snd_una == c->snd_max)
			c->rto_at = now + RTO;
		tcp_send(c, ACK | FIN, end, NULL, 0);
		c->snd_nxt = end + 1;
		if (c->snd_max < c->snd_nxt)
			c->snd_max = c->snd_nxt;
		used++;
	}
	if (c->ack_due && used < budget) {
		tcp_send(c, ACK, c->snd_nxt, NULL, 0);
		used++;
	}
	return used;
}

static void conn_fail(struct conn *c, const char *why)
{
	if (c->state != C_FAILED)
		out("tcp: connection %d (port %u): %s", c->id, c->port, why);
	c->state = C_FAILED;
}

static void conn_in(struct conn *c, const uint8_t *t, uint32_t len)
{
	uint32_t hl = (uint32_t)(t[12] >> 4) * 4;
	int flags = t[13];
	uint32_t seq = get32(t + 4), ack = get32(t + 8), dlen = len - hl;
	const uint8_t *d = t + hl;
	if (flags & RST) {
		conn_fail(c, "reset by the stack");
		return;
	}
	if (c->state == C_SYN_SENT) {
		if ((flags & (SYN | ACK)) != (SYN | ACK) || ack != c->iss + 1)
			return;
		for (uint32_t i = 20; i + 1 < hl;) {   /* the MSS option */
			if (t[i] == 0)
				break;
			if (t[i] == 1) {
				i++;
				continue;
			}
			if (t[i] == 2 && t[i + 1] == 4 && i + 4 <= hl)
				c->mss = get16(t + i + 2);
			if (t[i + 1] < 2)
				break;
			i += t[i + 1];
		}
		c->rcv_nxt = seq + 1;
		c->snd_una = c->snd_nxt = c->snd_max = c->iss + 1;
		c->wnd = get16(t + 14);
		c->state = C_EST;
		c->ack_due = 1;
		return;
	}
	if (c->state == C_DONE && (flags & FIN)) {
		tcp_send(c, ACK, fin_seq(c) + 1, NULL, 0);   /* our last ACK again */
		return;
	}
	if (c->state != C_EST)
		return;
	if ((flags & ACK) && ack - c->snd_una - 1 < c->snd_max - c->snd_una) {
		c->snd_una = ack;
		if (c->snd_nxt - c->snd_una > 0x80000000u)
			c->snd_nxt = c->snd_una;
		c->rto_at = now + RTO;
	}
	if (flags & ACK)
		c->wnd = get16(t + 14);
	if (dlen || (flags & FIN))
		c->ack_due = 1;
	if (dlen && seq == c->rcv_nxt) {
		for (uint32_t k = 0; k < dlen && !c->bad; k++)
			if (c->echoed + k >= DATA_LEN || d[k] != pattern(c->id, c->echoed + k))
				c->bad = 1;
		if (c->bad) {
			conn_fail(c, "echoed bytes differ from those sent");
			return;
		}
		c->echoed += dlen;
		c->rcv_nxt += dlen;
	}
	if ((flags & FIN) && seq + dlen == c->rcv_nxt && !c->peer_fin) {
		c->peer_fin = 1;
		c->rcv_nxt++;
	}
	if (c->peer_fin && c->snd_una == fin_seq(c) + 1) {
		tcp_send(c, ACK, c->snd_una, NULL, 0);
		c->state = C_DONE;
	}
}

static int h_tcp_in(const uint8_t *ip, const uint8_t *t, uint32_t len);

static void tcp_in(const uint8_t *ip, const uint8_t *t, uint32_t len)
{
	if (len < 20 || (t[12] >> 4) < 5 || (uint32_t)(t[12] >> 4) * 4 > len)
		return;
	if (l4sum(ip, t, len) != 0) {
		bad_from_dev++;
		return;
	}
	if (h_tcp_in(ip, t, len))
		return;
	uint32_t dport = get16(t + 2);
	for (int i = 0; i <= MAX_CONNS; i++) {
		struct conn *c = &conns[i];
		if (c->state != C_IDLE && c->port == dport && get16(t) == 7 && get32(ip + 16) == MY_IP) {
			conn_in(c, t, len);
			return;
		}
	}
	if (t[13] & RST)
		return;
	/* no connection: a reset, as a host gives (RFC 9293 §3.10.7.1) */
	uint8_t f[FRAME_MAX];
	uint32_t seq = get32(t + 4), ack = get32(t + 8), dlen = len - (uint32_t)(t[12] >> 4) * 4;
	uint32_t n;
	if (t[13] & ACK) {
		n = tcp_frame(f, get32(ip + 16), get32(ip + 12), (int)dport, (int)get16(t), ack, 0, RST, 0, NULL, 0, 0);
	} else {
		uint32_t seglen = dlen + ((t[13] & SYN) ? 1u : 0) + ((t[13] & FIN) ? 1u : 0);
		n = tcp_frame(f, get32(ip + 16), get32(ip + 12), (int)dport, (int)get16(t), 0, seq + seglen, RST | ACK, 0,
			      NULL, 0, 0);
	}
	xmit(f, n);
	resets_sent++;
}

/* ---- the HTTP client (-H PAGE: the web-server gate, docs/wifi.md §9) ------------------------------- */

/* N connections to port 80, each fetching /temp and / in turn on its one
 * connection (keep-alive), -r rounds of both, -w ms apart, every response
 * checked (status 200, no Connection: close, the page byte for byte, the
 * JSON's shape and a reading from -40 to 125 degrees C); then silence, and
 * each connection timed from its last response to the server's FIN. Its
 * lines are test/hw/esp32c3/http_host.c's, "TIME info  conn K …", which
 * test/hw/check_http.sh reads. */

enum { H_IDLE, H_SYN_SENT, H_EST, H_DONE, H_FAILED };

struct hconn {
	int state, id, req, peer_fin, ack_due, silent, waiting;   /* waiting: a request not yet answered */
	uint16_t port;
	uint32_t iss, snd_una, snd_nxt, snd_max, rcv_nxt, wnd, mss;
	uint8_t tx[96];
	uint32_t ntx, tx_base;          /* the request in flight, from sequence number tx_base */
	uint8_t rx[4096];
	uint32_t nrx;
	uint64_t rto_at, next_req, last_resp;
};

static struct hconn hconns[MAX_CONNS];
static int http_mode, http_rounds = 2;
static uint64_t http_pace = 500 * MS;
static uint8_t page[16384];
static uint32_t npage;

static void http_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void http_log(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	printf("%.6f info  ", (double)now / 1e9);
	vprintf(fmt, ap);
	fputc('\n', stdout);
	fflush(stdout);
	va_end(ap);
}

static void h_send(struct hconn *c, int flags, uint32_t seq, const uint8_t *d, uint32_t len)
{
	uint8_t f[FRAME_MAX];
	uint32_t n = tcp_frame(f, MY_IP, DEV_IP, c->port, 80, seq, c->rcv_nxt, flags, 4096, d, len,
			       (flags & SYN) ? 1460 : 0);
	xmit(f, n);
	c->ack_due = 0;
}

static void h_fail(struct hconn *c, int why, int status, uint32_t bytes)
{
	http_log("conn %d req %d FAIL path %d status %d bytes %" PRIu32 " why %d", c->id, c->req, c->req % 2, status,
		 bytes, why);
	c->state = H_FAILED;
}

/* {"seq": N, "c": X}: 0 and the reading in hundredths, or -1 */
static int h_json(const uint8_t *b, uint32_t n, long *seq, long *c100)
{
	char s[128], num[32];
	int used = 0;
	if (n >= sizeof s)
		return -1;
	memcpy(s, b, n);
	s[n] = 0;
	if (sscanf(s, "{\"seq\": %ld, \"c\": %31[-0-9.]}%n", seq, num, &used) != 2 || (uint32_t)used != n)
		return -1;
	char *dot = strchr(num, '.');
	long whole = atol(num), frac = 0;
	if (dot) {
		char f[3] = {'0', '0', 0};
		for (int i = 0; i < 2 && dot[1 + i]; i++)
			f[i] = dot[1 + i];
		frac = atol(f);
	}
	*c100 = whole * 100 + (num[0] == '-' ? -frac : frac);
	return 0;
}

/* A whole response in rx: checked and logged (1); 0 while it is not whole. */
static int h_response(struct hconn *c)
{
	uint32_t h = 0;
	for (uint32_t i = 3; i < c->nrx && !h; i++)
		if (!memcmp(c->rx + i - 3, "\r\n\r\n", 4))
			h = i + 1;
	if (!h)
		return 0;
	long clen = -1;
	int status = 0, close_it = 0;
	if (c->nrx > 12 && !memcmp(c->rx, "HTTP/1.1 ", 9))
		status = atoi((const char *)c->rx + 9);
	for (uint32_t k = 0; k + 1 < h; k++) {
		if (c->rx[k] != '\n')
			continue;
		const char *l = (const char *)c->rx + k + 1;
		if (!strncasecmp(l, "content-length:", 15))
			clen = atol(l + 15);
		else if (!strncasecmp(l, "connection:", 11) && l[12] == 'c')
			close_it = 1;
	}
	if (clen < 0 || c->nrx < h + (uint32_t)clen)
		return 0;
	int temp = c->req % 2;
	const uint8_t *body = c->rx + h;
	long seq = 0, c100 = 0;
	int why = status != 200 ? 1 : close_it ? 4
		: temp ? (h_json(body, (uint32_t)clen, &seq, &c100) || c100 < -4000 || c100 > 12500 ? 3 : 0)
		: ((uint32_t)clen != npage || memcmp(body, page, npage) ? 2 : 0);
	if (why) {
		h_fail(c, why, status, (uint32_t)clen);
		return 1;
	}
	if (temp)
		http_log("conn %d req %d GET /temp 200 %ld ok seq %ld c100 %ld", c->id, c->req, clen, seq, c100);
	else
		http_log("conn %d req %d GET / 200 %ld ok", c->id, c->req, clen);
	c->last_resp = now;
	c->nrx = 0;
	c->waiting = 0;
	if (c->req == 2 * http_rounds)
		c->silent = 1;
	else
		c->next_req = now + http_pace;
	return 1;
}

static int h_out(struct hconn *c, int budget)
{
	int used = 0;
	if (c->state == H_SYN_SENT) {
		if (c->snd_max == c->iss || now >= c->rto_at) {
			h_send(c, SYN, c->iss, NULL, 0);
			c->snd_max = c->iss + 1;
			c->rto_at = now + RTO;
			used++;
		}
		return used;
	}
	if (c->state != H_EST)
		return 0;
	if (!c->silent && !c->waiting && c->ntx == 0 && c->snd_una == c->snd_max && now >= c->next_req) {
		c->req++;
		c->waiting = 1;
		c->ntx = (uint32_t)snprintf((char *)c->tx, sizeof c->tx, "GET %s HTTP/1.1\r\nHost: mote.local\r\n\r\n",
					    c->req % 2 ? "/temp" : "/");
		c->tx_base = c->snd_nxt;
	}
	if (c->snd_una != c->snd_max && now >= c->rto_at) {
		c->snd_nxt = c->snd_una;   /* go back */
		c->rto_at = now + RTO;
	}
	uint32_t end = c->tx_base + c->ntx;
	if (c->ntx && c->snd_nxt < end && used < budget && c->snd_nxt - c->snd_una < c->wnd) {
		uint32_t len = end - c->snd_nxt;
		if (c->snd_una == c->snd_max)
			c->rto_at = now + RTO;
		h_send(c, ACK | PSH, c->snd_nxt, c->tx + (c->snd_nxt - c->tx_base), len);
		c->snd_nxt += len;
		if (c->snd_nxt - c->snd_max < 0x80000000u)
			c->snd_max = c->snd_nxt;
		used++;
	}
	if (c->ack_due && used < budget) {
		h_send(c, ACK, c->snd_nxt, NULL, 0);
		used++;
	}
	return used;
}

static void h_in(struct hconn *c, const uint8_t *t, uint32_t len)
{
	uint32_t hl = (uint32_t)(t[12] >> 4) * 4;
	int flags = t[13];
	uint32_t seq = get32(t + 4), ack = get32(t + 8), dlen = len - hl;
	if (flags & RST) {
		if (c->state != H_DONE && c->state != H_FAILED)
			h_fail(c, 5, 0, 0);
		return;
	}
	if (c->state == H_SYN_SENT) {
		if ((flags & (SYN | ACK)) != (SYN | ACK) || ack != c->iss + 1)
			return;
		c->rcv_nxt = seq + 1;
		c->snd_una = c->snd_nxt = c->snd_max = c->iss + 1;
		c->wnd = get16(t + 14);
		c->mss = 536;
		c->state = H_EST;
		c->ack_due = 1;
		c->next_req = now + http_pace / MAX_CONNS * (uint64_t)c->id;   /* spread over the pace */
		http_log("conn %d opened", c->id);
		return;
	}
	if (c->state == H_DONE) {
		if (flags & FIN)
			h_send(c, ACK, c->snd_nxt, NULL, 0);   /* our last ACK again */
		return;
	}
	if (c->state != H_EST)
		return;
	if ((flags & ACK) && ack - c->snd_una - 1 < c->snd_max - c->snd_una) {
		c->snd_una = ack;
		if (c->snd_nxt - c->snd_una > 0x80000000u)
			c->snd_nxt = c->snd_una;
		c->rto_at = now + RTO;
		if (c->ntx && c->snd_una == c->tx_base + c->ntx)
			c->ntx = 0;   /* the request is acknowledged */
	}
	if (flags & ACK)
		c->wnd = get16(t + 14);
	if (dlen || (flags & FIN))
		c->ack_due = 1;
	if (dlen && seq == c->rcv_nxt) {
		if (c->nrx + dlen > sizeof c->rx) {
			h_fail(c, 2, 0, c->nrx + dlen);
			return;
		}
		memcpy(c->rx + c->nrx, t + hl, dlen);
		c->nrx += dlen;
		c->rcv_nxt += dlen;
		while (c->state == H_EST && h_response(c))
			;
	}
	if ((flags & FIN) && seq + dlen == c->rcv_nxt && !c->peer_fin) {
		c->peer_fin = 1;
		c->rcv_nxt++;
		if (!c->silent) {
			h_fail(c, 5, 0, 0);   /* closed before its requests were done */
			return;
		}
		http_log("conn %d closed by the server after %" PRIu64 " ms idle", c->id, (now - c->last_resp) / MS);
		h_send(c, ACK | FIN, c->snd_nxt, NULL, 0);   /* our side closed too */
		c->snd_nxt++;
		c->state = H_DONE;
	}
}

static int h_tcp_in(const uint8_t *ip, const uint8_t *t, uint32_t len)
{
	if (!http_mode || get16(t) != 80 || get32(ip + 16) != MY_IP)
		return 0;
	uint32_t dport = get16(t + 2);
	for (int i = 0; i < nconns; i++)
		if (hconns[i].state != H_IDLE && hconns[i].port == dport) {
			h_in(&hconns[i], t, len);
			return 1;
		}
	return 0;
}

/* ---- a frame from the device ---------------------------------------------------------------- */

static void on_frame(const uint8_t *f, uint32_t n)
{
	frames_from_dev++;
	if (n < 14)
		return;
	uint32_t type = get16(f + 12);
	if (type == 0x0806 && n >= 42) {
		const uint8_t *a = f + 14;
		uint32_t tpa = get32(a + 24);
		if (get16(a + 6) == 1 && (tpa == MY_IP || tpa == OTHER_IP)) {
			uint8_t r[60];
			xmit(r, arp_frame(r, 2, a + 8, tpa, get32(a + 14)));
		}
		return;
	}
	if (type != 0x0800 || n < 34)
		return;
	const uint8_t *ip = f + 14;
	uint32_t hl = (uint32_t)(ip[0] & 15) * 4, tot = get16(ip + 2);
	if (ip[0] >> 4 != 4 || hl < 20 || tot < hl || 14 + tot > n || fold(sum(ip, hl, 0)) != 0) {
		bad_from_dev++;
		return;
	}
	/* every frame is the link's, whatever station it names: the client is the
	 * only other one (a station address the fuzz put in ARP's cache too) */
	if (get32(ip + 16) != MY_IP && get32(ip + 16) != OTHER_IP && get32(ip + 16) != 0xffffffffu)
		return;
	const uint8_t *p = ip + hl;
	uint32_t plen = tot - hl;
	if (ip[9] == 17 && plen >= 8 && get16(p + 2) == 67)
		dhcp_in(p + 8, plen - 8);
	else if (ip[9] == 1)
		icmp_in(ip, p, plen);
	else if (ip[9] == 6)
		tcp_in(ip, p, plen);
}

/* ---- the fuzz ------------------------------------------------------------------------------- */

static uint64_t rng = 1, seed = 1;

static uint32_t rnd(void)
{
	rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
	return (uint32_t)(rng >> 16);
}

/* the IPv4 checksum and the ICMP, UDP or TCP one made right again, where the headers allow */
static void fix_sums(uint8_t *f, uint32_t n)
{
	if (n < 34 || get16(f + 12) != 0x0800 || (f[14] & 15) < 5)
		return;
	uint8_t *ip = f + 14;
	uint32_t hl = (uint32_t)(ip[0] & 15) * 4, tot = get16(ip + 2);
	if (14 + hl > n)
		return;
	put16(ip + 10, 0);
	put16(ip + 10, fold(sum(ip, hl, 0)));
	if (tot < hl || 14 + tot > n)
		return;
	uint8_t *p = ip + hl;
	uint32_t plen = tot - hl;
	if (ip[9] == 1 && plen >= 4) {
		put16(p + 2, 0), put16(p + 2, fold(sum(p, plen, 0)));
	} else if (ip[9] == 17 && plen >= 8) {
		put16(p + 6, 0), put16(p + 6, l4sum(ip, p, plen));
	} else if (ip[9] == 6 && plen >= 20) {
		put16(p + 16, 0), put16(p + 16, l4sum(ip, p, plen));
	}
}

static uint32_t fuzz_frame(uint8_t *f)
{
	uint32_t n = 0, k = rnd() % 7;
	uint8_t b[300];
	switch (k) {
	case 0: n = arp_frame(f, 1, NULL, OTHER_IP, DEV_IP); break;
	case 1: n = echo_frame(f, OTHER_IP, 9); break;
	case 2: memset(b, 0x55, 32); n = udp_frame(f, dev_mac, DEV_IP, 5555, 9, b, 32); break;
	case 3: {
		n = tcp_frame(f, OTHER_IP, DEV_IP, 30000 + (int)(rnd() % 1000), 7, rnd(), 0, SYN, 4096, NULL, 0, 1460);
		break;
	}
	case 4: {
		memset(b, 0x33, 100);
		n = tcp_frame(f, OTHER_IP, DEV_IP, 31000, 7, rnd(), rnd(), ACK | PSH, 4096, b, 100, 0);
		break;
	}
	case 5: {
		memset(b, 0, sizeof b);
		b[0] = 2, b[1] = 1, b[2] = 6, put32(b + 4, rnd()), put32(b + 16, DEV_IP);
		memcpy(b + 28, dev_mac, 6), put32(b + 236, 0x63825363);
		b[240] = 53, b[241] = 1, b[242] = 2, b[243] = 54, b[244] = 4, put32(b + 245, MY_IP), b[249] = 255;
		n = udp_frame(f, dev_mac, DEV_IP, 67, 68, b, 300);
		break;
	}
	default:
		n = 14 + rnd() % (FRAME_MAX - 13);
		for (uint32_t i = 0; i < n; i++)
			f[i] = (uint8_t)rnd();
		memcpy(f, dev_mac, 6);
		return n;
	}
	if (k == 0 || k == 1 || k == 2 || k == 5)
		memcpy(f, dev_mac, 6);
	switch (rnd() % 4) {
	case 0: n = 14 + rnd() % (n - 13); break;                     /* cut short */
	case 1: case 2: {                                             /* bytes set */
		int m = 1 + (int)(rnd() % 4);
		for (int i = 0; i < m; i++) {
			uint32_t at = 12 + rnd() % (n - 12), v = rnd() % 3;
			f[at] = v == 0 ? 0 : v == 1 ? 0xff : (uint8_t)rnd();
		}
		break;
	}
	default:                                                      /* a length that lies */
		if (rnd() & 1)
			f[14] = (uint8_t)(0x40 | (rnd() & 15));
		else
			put16(f + 16, rnd() % 1600);
		break;
	}
	if (rnd() & 1)
		fix_sums(f, n);
	return n;
}

/* ---- the steps ------------------------------------------------------------------------------ */

enum { P_DHCP, P_PING, P_TCP, P_FUZZ, P_AFTER, P_END, P_HTTP };
static int phase = P_DHCP, failed, all_est;
static uint64_t phase_start, deadline, fuzz_ns = 60000 * MS, fuzz_frames, last_ping;
static uint64_t fuzz_period = MS, fuzz_next;
static int pings_sent;

static void next_phase(int p, uint64_t limit)
{
	phase = p;
	phase_start = now;
	deadline = now + limit;
}

static void fail(const char *why)
{
	out("FAIL: %s", why);
	failed = 1;
	phase = P_END;
}

static int ping_step(int first, int last)
{
	int done = 1;
	for (int s = first; s <= last; s++)
		done &= answered[s];
	if (done)
		return 1;
	if (!pings_sent || now - last_ping >= 500 * MS) {
		for (int s = first; s <= last; s++)
			if (!answered[s]) {
				uint8_t f[FRAME_MAX];
				xmit(f, echo_frame(f, MY_IP, s));
			}
		pings_sent++;
		last_ping = now;
	}
	return 0;
}

static void tick(void)
{
	if (phase != P_END && phase != P_FUZZ && now >= deadline) {
		static const char *const what[] = {"no DHCP lease", "pings unanswered", "the TCP echo did not finish",
						   "", "the stack did not answer after the fuzz", "", "the HTTP run did not finish"};
		fail(what[phase]);
		return;
	}
	switch (phase) {
	case P_DHCP:
		if (leased && now - phase_start > 0 && http_mode) {
			out("http: %d connections to port 80, %d rounds of /temp and / each, %" PRIu64 " ms apart", nconns,
			    http_rounds, http_pace / MS);
			next_phase(P_HTTP, (uint64_t)http_rounds * 2 * http_pace + 40000 * MS);
			for (int i = 0; i < nconns; i++) {
				struct hconn *c = &hconns[i];
				memset(c, 0, sizeof *c);
				c->id = i, c->port = (uint16_t)(42000 + i), c->iss = 0x20000000u + (uint32_t)i * 7919;
				c->snd_una = c->snd_nxt = c->snd_max = c->iss;
				c->state = H_SYN_SENT;
			}
		} else if (leased && now - phase_start > 0) {
			next_phase(P_PING, 10000 * MS);
			pings_sent = 0;
		}
		break;
	case P_HTTP: {
		int done = 0, budget = PACE;
		for (int i = 0; i < nconns; i++) {
			if (hconns[i].state == H_FAILED) {
				fail("an HTTP response was wrong, or a connection failed");
				return;
			}
			done += hconns[i].state == H_DONE;
		}
		if (done == nconns) {
			out("http: %d connections, every response right, each closed by the server", nconns);
			phase = P_END;
			break;
		}
		static int hr;
		for (int k = 0; k < nconns && budget > 0; k++)
			budget -= h_out(&hconns[(hr + k) % nconns], budget);
		hr = (hr + 1) % nconns;
		break;
	}
	case P_PING:
		if (ping_step(1, 4)) {
			out("ping: 4 of 4 echo requests answered with their own bytes%s", ping_bad ? " (and bad ones)" : "");
			next_phase(P_TCP, 20000 * MS);
			for (int i = 0; i < nconns; i++)
				conn_open(&conns[i], i, (uint16_t)(40000 + i), 0x10000000u * (uint32_t)(i % 16) + (uint32_t)i * 977);
		}
		break;
	case P_TCP: {
		int est = 0, done = 0, budget = PACE;
		for (int i = 0; i < nconns; i++) {
			est += conns[i].state == C_EST;
			done += conns[i].state == C_DONE;
			if (conns[i].state == C_FAILED) {
				fail("a TCP connection failed");
				return;
			}
		}
		if (!all_est && est == nconns) {
			all_est = data_go = 1;
			out("tcp: %d connections established at once", nconns);
		}
		int echoed = 0;
		for (int i = 0; i < nconns; i++)
			echoed += conns[i].echoed == DATA_LEN;
		if (data_go && !close_go && echoed == nconns) {
			close_go = 1;
			out("tcp: %d x %d bytes echoed right and in order", nconns, DATA_LEN);
		}
		if (done == nconns) {
			out("tcp: %d connections closed both ways", nconns);
			next_phase(P_FUZZ, fuzz_ns);
			if (!fuzz_ns)
				out("fuzz: none (-f 0)");
			break;
		}
		static int rr;
		for (int k = 0; k < nconns && budget > 0; k++) {
			struct conn *c = &conns[(rr + k) % nconns];
			budget -= conn_out(c, budget);
		}
		rr = (rr + 1) % nconns;
		break;
	}
	case P_FUZZ:
		if (now - phase_start >= fuzz_ns) {
			if (fuzz_ns)
				out("fuzz: %" PRIu64 " malformed frames in %.3f s, one every %" PRIu64 " ms (seed %" PRIu64 ")",
				    fuzz_frames, (double)fuzz_ns / 1e9, fuzz_period / MS, seed);
			next_phase(P_AFTER, 20000 * MS);
			pings_sent = 0;
			conn_open(&conns[MAX_CONNS], 99, 41000, 0x77777777u);
			data_go = close_go = 0;
			break;
		}
		if (now >= fuzz_next) {
			uint8_t f[FRAME_MAX];
			uint32_t n = fuzz_frame(f);
			xmit(f, n);
			fuzz_frames++;
			fuzz_next = now + fuzz_period - MS / 2;   /* the next at the period's tick */
		}
		break;
	case P_AFTER: {
		struct conn *c = &conns[MAX_CONNS];
		int pinged = ping_step(5, 5);
		if (c->state == C_FAILED) {
			fail("the connection after the fuzz failed");
			return;
		}
		data_go = c->state == C_EST || c->state == C_DONE;
		close_go = data_go && c->echoed == DATA_LEN;
		conn_out(c, PACE);
		if (pinged && c->state == C_DONE) {
			out("after the fuzz: a ping answered, %d bytes echoed on a new connection", DATA_LEN);
			phase = P_END;
		}
		break;
	}
	default:
		break;
	}
}

/* ---- main ----------------------------------------------------------------------------------- */

static void run_fd(void)
{
	uint8_t h[3], f[FRAME_MAX];
	for (;;) {
		if (read_all(h, 3))
			die("the simulator ended the stream (did it stop or fail?)");
		uint32_t n = get16(h + 1);
		if (n > FRAME_MAX || read_all(f, n))
			die("a record of %" PRIu32 " bytes from the simulator", n);
		if (h[0] == 'F') {
			on_frame(f, n);
		} else if (h[0] == 'T' && n == 8) {
			now = (uint64_t)get32(f) << 32 | get32(f + 4);
			tick();
			flush_txq();
			if (phase == P_END) {
				record('Q', NULL, 0);
				return;
			}
			record('G', NULL, 0);
		} else {
			die("a record of type 0x%02x from the simulator", h[0]);
		}
	}
}

#ifdef __linux__
static void open_tap(const char *name)
{
	unsigned idx = 0;
	for (int k = 0; k < 100 && !(idx = if_nametoindex(name)); k++)
		usleep(100000);
	if (!idx)
		die("no interface %s", name);
	int s = socket(AF_INET, SOCK_DGRAM, 0);
	struct ifreq ifr;
	memset(&ifr, 0, sizeof ifr);
	snprintf(ifr.ifr_name, sizeof ifr.ifr_name, "%s", name);
	if (s < 0 || ioctl(s, SIOCGIFFLAGS, &ifr) < 0)
		die("%s: %s", name, strerror(errno));
	ifr.ifr_flags |= IFF_UP;
	if (ioctl(s, SIOCSIFFLAGS, &ifr) < 0)
		die("%s: cannot bring it up: %s", name, strerror(errno));
	close(s);
	lfd = socket(AF_PACKET, SOCK_RAW, htons(0x0003));   /* ETH_P_ALL */
	if (lfd < 0)
		die("a packet socket: %s (CAP_NET_RAW)", strerror(errno));
	struct sockaddr_ll sa;
	memset(&sa, 0, sizeof sa);
	sa.sll_family = AF_PACKET, sa.sll_protocol = htons(0x0003), sa.sll_ifindex = (int)idx;
	if (bind(lfd, (struct sockaddr *)&sa, sizeof sa) < 0)
		die("bind to %s: %s", name, strerror(errno));
	fcntl(lfd, F_SETFL, fcntl(lfd, F_GETFL) | O_NONBLOCK);
}

static void run_tap(void)
{
	struct timespec t0;
	uint8_t f[2048];
	uint64_t next = 0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		struct pollfd pf = {lfd, POLLIN, 0};
		poll(&pf, 1, 1);
		for (;;) {
			struct sockaddr_ll from;
			socklen_t fl = sizeof from;
			ssize_t n = recvfrom(lfd, f, sizeof f, 0, (struct sockaddr *)&from, &fl);
			if (n < 0)
				break;
			if (from.sll_pkttype != PACKET_OUTGOING)
				on_frame(f, (uint32_t)n);
		}
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		now = (uint64_t)(ts.tv_sec - t0.tv_sec) * 1000000000u + (uint64_t)(ts.tv_nsec - t0.tv_nsec);
		if (now < next)
			continue;
		next = now + MS;
		tick();
		if (phase == P_END) {
			uint8_t q[60];
			memset(q, 0, sizeof q);
			memcpy(q, have_dev_mac ? dev_mac : BCAST, 6);
			memcpy(q + 6, MY_MAC, 6);
			put16(q + 12, 0x88B5);
			memcpy(q + 14, "mote-sim quit", 13);
			xmit(q, 60);
			return;
		}
	}
}
#endif

/* ---- the socket mode: a host's echo server (docs/os.md §3.5) ------------------------------ */

#define SOCK_MAX_CONNS 20000
#define SOCK_MSG 32                     /* bytes of each message */
#define SOCK_AT_ONCE 64                 /* connects in flight */
#define SOCK_DEADLINE (120000 * MS)     /* the whole run's */

static uint64_t mono_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void sock_addr(struct sockaddr_in *sa, int port)
{
	memset(sa, 0, sizeof *sa);
	sa->sin_family = AF_INET;
	sa->sin_port = htons((uint16_t)port);
	sa->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
}

/* A non-blocking connect to 127.0.0.1:port begun; closed with a reset (no
 * TIME_WAIT left behind for the next run's ports). */
static int sock_begin(int port)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		die("socket: %s (raise ulimit -n)", strerror(errno));
	struct linger lg = {1, 0};
	setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	struct sockaddr_in sa;
	sock_addr(&sa, port);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS)
		die("connect: %s", strerror(errno));
	return fd;
}

static void sock_message(uint8_t *m, int conn, int round)
{
	char t[SOCK_MSG + 1];
	/* reduced to five and three digits, which every count here fits, so
	 * that gcc sees the text fit t (-Wformat-truncation) */
	snprintf(t, sizeof t, "conn %05u round %03u .........", (unsigned)conn % 100000u,
		(unsigned)round % 1000u);
	memcpy(m, t, SOCK_MSG - 1);
	m[SOCK_MSG - 1] = '\n';
}

static int run_sock(int n, int rounds, int port, int ctl)
{
	int *fds = calloc((size_t)n, sizeof *fds);
	uint8_t *state = calloc((size_t)n, 1);   /* 0 not begun, 1 connecting, 2 made */
	uint8_t *got = calloc((size_t)n, 1);     /* bytes of this round's echo */
	uint8_t (*buf)[SOCK_MSG] = calloc((size_t)n, SOCK_MSG);
	struct pollfd *pf = calloc((size_t)n, sizeof *pf);
	int *at = calloc((size_t)n, sizeof *at);
	if (!fds || !state || !got || !buf || !pf || !at)
		die("out of memory");
	signal(SIGPIPE, SIG_IGN);
	uint64_t t0 = mono_ns(), end = t0 + SOCK_DEADLINE;
	int made = 0, begun = 0, flying = 0;
	while (made < n) {
		while (flying < SOCK_AT_ONCE && begun < n) {
			fds[begun] = sock_begin(port);
			state[begun++] = 1;
			flying++;
		}
		int k = 0;
		for (int i = 0; i < begun; i++)
			if (state[i] == 1) {
				pf[k] = (struct pollfd){fds[i], POLLOUT, 0};
				at[k++] = i;
			}
		if (mono_ns() > end)
			die("%d of %d connections made by the deadline", made, n);
		if (poll(pf, (nfds_t)k, 1000) < 0 && errno != EINTR)
			die("poll: %s", strerror(errno));
		for (int j = 0; j < k; j++) {
			if (!pf[j].revents)
				continue;
			int err = 0;
			socklen_t len = sizeof err;
			getsockopt(pf[j].fd, SOL_SOCKET, SO_ERROR, &err, &len);
			if (err)
				die("connection %d: %s", at[j], strerror(err));
			state[at[j]] = 2;
			made++;
			flying--;
		}
	}
	uint64_t t1 = mono_ns();
	printf("client: %d connections in %.2f s\n", n, (double)(t1 - t0) / 1e9);
	fflush(stdout);
	uint64_t bytes = 0;
	for (int r = 1; r <= rounds; r++) {
		uint64_t ts = mono_ns();
		for (int i = 0; i < n; i++) {
			uint8_t m[SOCK_MSG];
			sock_message(m, i, r);
			ssize_t w = send(fds[i], m, SOCK_MSG, 0);
			if (w != SOCK_MSG)
				die("round %d: send on connection %d: %s", r, i, w < 0 ? strerror(errno) : "short");
			got[i] = 0;
		}
		int left = n;
		while (left) {
			int k = 0;
			for (int i = 0; i < n; i++)
				if (got[i] < SOCK_MSG) {
					pf[k] = (struct pollfd){fds[i], POLLIN, 0};
					at[k++] = i;
				}
			if (mono_ns() > end)
				die("round %d: %d of %d echoes back by the deadline", r, n - left, n);
			if (poll(pf, (nfds_t)k, 1000) < 0 && errno != EINTR)
				die("poll: %s", strerror(errno));
			for (int j = 0; j < k; j++) {
				if (!pf[j].revents)
					continue;
				int i = at[j];
				ssize_t g = recv(fds[i], buf[i] + got[i], SOCK_MSG - got[i], 0);
				if (g <= 0)
					die("round %d: connection %d: %s", r, i, g < 0 ? strerror(errno) : "closed");
				got[i] = (uint8_t)(got[i] + g);
				if (got[i] == SOCK_MSG) {
					uint8_t m[SOCK_MSG];
					sock_message(m, i, r);
					if (memcmp(m, buf[i], SOCK_MSG))
						die("round %d: connection %d echoed other bytes", r, i);
					left--;
				}
			}
		}
		bytes += (uint64_t)n * SOCK_MSG;
		printf("client: round %d: %d echoes of %d bytes in %.2f s\n", r, n, SOCK_MSG,
		       (double)(mono_ns() - ts) / 1e9);
		fflush(stdout);
	}
	/* the control connection: the server measures itself, idle */
	int c = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in sa;
	sock_addr(&sa, ctl);
	struct timeval tv = {30, 0};
	setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	if (c < 0 || connect(c, (struct sockaddr *)&sa, sizeof sa) < 0)
		die("control connection: %s", strerror(errno));
	if (send(c, "m", 1, 0) != 1)
		die("control connection: %s", strerror(errno));
	char line[512];
	size_t ln = 0;
	for (;;) {
		ssize_t g = recv(c, line + ln, sizeof line - 1 - ln, 0);
		if (g <= 0)
			break;
		ln += (size_t)g;
		if (memchr(line, '\n', ln) || ln == sizeof line - 1)
			break;
	}
	close(c);
	line[ln] = 0;
	if (!ln)
		die("the server sent no measurement");
	printf("server: %s%s", line, line[ln - 1] == '\n' ? "" : "\n");
	for (int i = 0; i < n; i++)
		close(fds[i]);
	printf("client: %" PRIu64 " bytes echoed and compared\n", bytes);
	free(fds);
	free(state);
	free(got);
	free(buf);
	free(pf);
	free(at);
	return 0;
}

static int usage(void)
{
	fputs("usage: netclient [-f SECONDS] [-p MS] [-c N] [-s SEED] fd -- COMMAND...\n"
	      "       netclient [-f SECONDS] [-p MS] [-c N] [-s SEED] tap NAME\n"
	      "       netclient -H PAGE [-c N] [-r ROUNDS] [-w MS] fd -- COMMAND...   (the HTTP gate)\n"
	      "       netclient [-c N] [-r ROUNDS] sock PORT CTLPORT   (a host's echo server)\n", stderr);
	return 2;
}

int main(int argc, char **argv)
{
	int i = 1;
	for (; i + 1 < argc && argv[i][0] == '-'; i += 2) {
		if (!strcmp(argv[i], "-H")) {   /* the HTTP mode, with the page / must serve */
			FILE *pf = fopen(argv[i + 1], "rb");
			if (!pf)
				die("cannot open %s", argv[i + 1]);
			npage = (uint32_t)fread(page, 1, sizeof page, pf);
			fclose(pf);
			http_mode = 1;
			continue;
		}
		char *end;
		unsigned long long v = strtoull(argv[i + 1], &end, 10);
		if (*end)
			return usage();
		if (!strcmp(argv[i], "-f"))
			fuzz_ns = v * 1000 * MS;
		else if (!strcmp(argv[i], "-c") && v >= 1 && v <= SOCK_MAX_CONNS)
			nconns = (int)v;   /* at most MAX_CONNS but in the socket mode */
		else if (!strcmp(argv[i], "-s") && v)
			rng = seed = v;
		else if (!strcmp(argv[i], "-p") && v >= 1 && v <= 1000)
			fuzz_period = v * MS;
		else if (!strcmp(argv[i], "-r") && v >= 1 && v <= 1000)
			http_rounds = sock_rounds = (int)v;
		else if (!strcmp(argv[i], "-w") && v >= 1 && v <= 60000)
			http_pace = v * MS;
		else
			return usage();
	}
	if (i >= argc)
		return usage();
	if (!strcmp(argv[i], "sock") && i + 3 == argc) {
		int port = atoi(argv[i + 1]), ctl = atoi(argv[i + 2]);
		if (port <= 0 || port > 65535 || ctl <= 0 || ctl > 65535)
			return usage();
		int r = run_sock(nconns, sock_rounds, port, ctl);
		puts(r ? "client FAIL" : "client ok");
		return r;
	}
	if (nconns > MAX_CONNS)
		return usage();
	deadline = 30000 * MS;   /* the DHCP step's (the first DISCOVER may be 4 s away in tap mode) */
	int code = 0;
	if (!strcmp(argv[i], "fd") && i + 2 < argc && !strcmp(argv[i + 1], "--")) {
		int sv[2];
		if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
			die("socketpair: %s", strerror(errno));
		signal(SIGPIPE, SIG_IGN);
		fflush(stdout);
		child = fork();
		if (child < 0)
			die("fork: %s", strerror(errno));
		if (child == 0) {
			close(sv[0]);
			if (sv[1] != 3) {
				dup2(sv[1], 3);
				close(sv[1]);
			}
			execvp(argv[i + 2], argv + i + 2);
			fprintf(stderr, "netclient: cannot run %s: %s\n", argv[i + 2], strerror(errno));
			_exit(127);
		}
		close(sv[1]);
		lfd = sv[0];
		mode = M_FD;
		run_fd();
		int st = 0;
		while (waitpid(child, &st, 0) < 0 && errno == EINTR)
			;
		code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
		printf("client simulator exit %d\n", code);
	} else if (!strcmp(argv[i], "tap") && i + 2 == argc) {
#ifdef __linux__
		mode = M_TAP;
		open_tap(argv[i + 1]);
		run_tap();
#else
		fputs("netclient: tap needs Linux's packet sockets\n", stderr);
		return 2;
#endif
	} else {
		return usage();
	}
	printf("client %" PRIu64 " frames from the device (%" PRIu64 " bad), %" PRIu64 " sent, %" PRIu64
	       " resets for no connection\n", frames_from_dev, bad_from_dev, sent_frames, resets_sent);
	if (bad_from_dev) {
		out("FAIL: the device sent frames with wrong lengths or checksums");
		failed = 1;
	}
	if (code) {
		printf("client FAIL: the simulator exited with %d\n", code);
		failed = 1;
	}
	puts(failed ? "client FAIL" : "client ok");
	return failed ? 1 : 0;
}
