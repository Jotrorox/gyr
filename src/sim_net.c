/* sim_net.c: the simulator's network device (docs/sim_net.md): a block of
 * registers with a receive FIFO and an interrupt line, which hands the
 * frames a program sends to a host and the host's frames to the program.
 * The host is nothing (frames are counted and lost), a program on a
 * descriptor speaking docs/sim_net.md §3's records in lockstep with the
 * machine's time, or a Linux TAP interface paced to the wall clock (§4,
 * compiled on Linux alone). No part has the block: a manifest's
 * SIM_BLOCKS give it to a part's machine (§5). */

#if defined(__APPLE__)
#define _DARWIN_C_SOURCE   /* clock_gettime, poll */
#else
#define _DEFAULT_SOURCE    /* clock_gettime, struct ifreq */
#endif

#include "sim_cm.h"
#include "sim_cm_impl.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/if.h>
#include <linux/if_tun.h>
#include <sys/ioctl.h>
#endif

enum {
	N_ID = 0x00, N_CTRL = 0x04, N_STATUS = 0x08, N_RXLEN = 0x0C, N_RXDATA = 0x10, N_RXNEXT = 0x14,
	N_TXLEN = 0x18, N_TXDATA = 0x1C, N_TXSEND = 0x20, N_DROPS = 0x24, N_MACLO = 0x28, N_MACHI = 0x2C,
};

#define NET_ID_VALUE 0x4E455430u      /* "NET0" */
#define NET_RX_FRAMES 16
#define NET_FRAME_MIN 14
#define NET_FRAME_MAX 1514
#define NET_QUANTUM_US 1000           /* a sync every 1 ms of the machine's time (§3) */
#define NET_QUIT_TYPE 0x88B5          /* the TAP backend's quit frame (§4) */

enum { HOST_NONE, HOST_FD, HOST_TAP };

struct netdev {
	uint8_t rx[NET_RX_FRAMES][NET_FRAME_MAX];
	uint16_t rxlen[NET_RX_FRAMES];
	uint32_t rxh, rxn, rxpos;     /* the oldest frame, the frames waiting, the oldest's read position */
	uint8_t tx[NET_FRAME_MAX];
	uint32_t txlen, txpos;
	uint32_t ctrl;
	int irq;
	uint8_t mac[6];
	uint64_t ntx, btx, nrx, brx, drops, bad, syncs;
	int host, fd;
	int quit;                     /* the host ended the run, or went away */
	const char *why;              /* how the host's side ended, for the report */
	uint64_t next_sync, quantum;  /* in cycles of the machine's clock */
	struct timespec t0;           /* the TAP backend's wall clock at the attach */
};

static uint64_t to_ns(const struct cms *s, uint64_t cycles)
{
	uint64_t hz = cms_clock(s);
	return hz ? cycles / hz * 1000000000u + cycles % hz * 1000000000u / hz : 0;
}

static void line(struct cms_periph *p)
{
	struct netdev *d = p->st;
	cms_irq_level(p->s, d->irq, (d->ctrl & 1) && d->rxn);
}

/* A frame from the host into the FIFO: whole, or dropped (§2). */
static void take(struct cms_periph *p, const uint8_t *b, uint32_t n)
{
	struct netdev *d = p->st;
	if (n < NET_FRAME_MIN || n > NET_FRAME_MAX) {
		d->bad++;
		return;
	}
	if (d->rxn == NET_RX_FRAMES) {
		d->drops++;
		return;
	}
	uint32_t k = (d->rxh + d->rxn) % NET_RX_FRAMES;
	memcpy(d->rx[k], b, n);
	d->rxlen[k] = (uint16_t)n;
	if (!d->rxn)
		d->rxpos = 0;
	d->rxn++;
	d->nrx++;
	d->brx += n;
	cms_trace_event(p->s, 0, cms_now(p->s), "net: frame of %" PRIu32 " bytes from the host", n);
	line(p);
}

/* ---- the descriptor's records (§3) ---------------------------------------------------------- */

static int write_all(int fd, const uint8_t *b, size_t n)
{
	while (n) {
		ssize_t w = write(fd, b, n);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return -1;
		b += w;
		n -= (size_t)w;
	}
	return 0;
}

/* 1: n bytes read; 0: the end of the stream before any; -1: an error or
 * an end within them. */
static int read_all(int fd, uint8_t *b, size_t n)
{
	size_t got = 0;
	while (got < n) {
		ssize_t r = read(fd, b + got, n - got);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return r == 0 && got == 0 ? 0 : -1;
		got += (size_t)r;
	}
	return 1;
}

static void host_gone(struct cms_periph *p, const char *why)
{
	struct netdev *d = p->st;
	d->quit = 1;
	d->why = why;
	cms_set_until(p->s, cms_now(p->s));
}

static void put_record(struct cms_periph *p, uint8_t type, const uint8_t *b, uint32_t n)
{
	struct netdev *d = p->st;
	uint8_t h[3] = {type, (uint8_t)(n >> 8), (uint8_t)n};
	if (d->quit)
		return;
	if (write_all(d->fd, h, 3) || (n && write_all(d->fd, b, n)))
		host_gone(p, "closed");
}

static void sync_fd(struct cms_periph *p, uint64_t t)
{
	struct netdev *d = p->st;
	uint8_t tb[8], h[3], frame[NET_FRAME_MAX];
	uint64_t ns = to_ns(p->s, t);
	for (int k = 0; k < 8; k++)
		tb[k] = (uint8_t)(ns >> (56 - 8 * k));
	put_record(p, 'T', tb, 8);
	while (!d->quit) {
		int r = read_all(d->fd, h, 3);
		if (r <= 0) {
			host_gone(p, "closed");
			return;
		}
		uint32_t n = (uint32_t)h[1] << 8 | h[2];
		if (h[0] == 'F' && n <= NET_FRAME_MAX) {
			if (n && read_all(d->fd, frame, n) <= 0) {
				host_gone(p, "closed");
				return;
			}
			take(p, frame, n);
		} else if ((h[0] == 'G' || h[0] == 'Q') && n == 0) {
			if (h[0] == 'Q')
				host_gone(p, "quit");
			return;
		} else {
			cms_fail(p->s, "net: the host sent a record of type 0x%02x and %" PRIu32 " bytes, which "
				 "is no F (frame, at most %d bytes), G or Q (docs/sim_net.md §3)", h[0], n,
				 NET_FRAME_MAX);
			d->quit = 1;
			d->why = "refused";
			return;
		}
	}
}

/* ---- the TAP interface (§4) ----------------------------------------------------------------- */

static int64_t wall_ns(const struct netdev *d)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)(now.tv_sec - d->t0.tv_sec) * 1000000000 + (now.tv_nsec - d->t0.tv_nsec);
}

static int quit_frame(const uint8_t *b, ssize_t n)
{
	return n >= 27 && ((b[12] << 8) | b[13]) == NET_QUIT_TYPE && !memcmp(b + 14, "mote-sim quit", 13);
}

/* Every frame the interface has now. */
static void drain_tap(struct cms_periph *p)
{
	struct netdev *d = p->st;
	uint8_t frame[2048];
	while (!d->quit) {
		ssize_t n = read(d->fd, frame, sizeof frame);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return;   /* EAGAIN: nothing more (and an error ends nothing: the next sync tries) */
		if (n == 0) {
			host_gone(p, "closed");
			return;
		}
		if (quit_frame(frame, n))
			host_gone(p, "quit");
		else
			take(p, frame, (uint32_t)n);
	}
}

static void sync_tap(struct cms_periph *p, uint64_t t)
{
	struct netdev *d = p->st;
	int64_t sim = (int64_t)to_ns(p->s, t);
	for (;;) {
		drain_tap(p);
		int64_t ahead = sim - wall_ns(d);
		if (d->quit || ahead <= 0)
			return;
		struct pollfd pf = {d->fd, POLLIN, 0};
		poll(&pf, 1, (int)((ahead + 999999) / 1000000));
	}
}

/* ---- the model ------------------------------------------------------------------------------ */

static int nd_init(struct cms_periph *p)
{
	struct netdev *d = p->st;
	for (int k = 0; k < p->cfg->nparams; k++)
		if (strcmp(p->cfg->params[k].key, "irq") && strcmp(p->cfg->params[k].key, "mac")) {
			error_plain("netdev %s: unknown parameter '%s' (irq N, mac V)", p->cfg->name,
				    p->cfg->params[k].key);
			return -1;
		}
	uint32_t irq = cms_param(p, "irq", 0xFFFFFFFFu);
	if (irq >= CM_MAX_IRQS) {
		error_plain("netdev %s: irq N is its interrupt line, below CM_MAX_IRQS = %d", p->cfg->name,
			    CM_MAX_IRQS);
		return -1;
	}
	d->irq = (int)irq;
	uint32_t mac = cms_param(p, "mac", 0x62);
	d->mac[0] = 0x02, d->mac[1] = 0x00;
	for (int k = 0; k < 4; k++)
		d->mac[2 + k] = (uint8_t)(mac >> (24 - 8 * k));
	d->fd = -1;
	return 0;
}

static void nd_reset(struct cms_periph *p)
{
	struct netdev *d = p->st;
	d->rxh = d->rxn = d->rxpos = 0;
	d->txlen = d->txpos = 0;
	memset(d->tx, 0, sizeof d->tx);
	d->ctrl = 0;
	line(p);
}

static int nd_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct netdev *d = p->st;
	if (size != 4 || (off & 3) || off > N_MACHI)
		return -1;
	switch (off) {
	case N_ID: *v = NET_ID_VALUE; return 0;
	case N_CTRL: *v = d->ctrl; return 0;
	case N_STATUS: *v = (d->rxn ? 1u : 0) | d->rxn << 8; return 0;
	case N_RXLEN: *v = d->rxn ? d->rxlen[d->rxh] : 0; return 0;
	case N_RXDATA: {
		uint32_t x = 0;
		for (int k = 0; k < 4 && d->rxn; k++, d->rxpos++)
			if (d->rxpos < d->rxlen[d->rxh])
				x |= (uint32_t)d->rx[d->rxh][d->rxpos] << (8 * k);
		*v = x;
		return 0;
	}
	case N_DROPS: *v = (uint32_t)d->drops; return 0;
	case N_MACLO: *v = d->mac[0] | d->mac[1] << 8 | d->mac[2] << 16 | (uint32_t)d->mac[3] << 24; return 0;
	case N_MACHI: *v = d->mac[4] | d->mac[5] << 8; return 0;
	default: *v = 0; return 0;   /* the write-only registers read 0 */
	}
}

static void send_frame(struct cms_periph *p)
{
	struct netdev *d = p->st;
	uint32_t n = d->txlen;
	if (n < NET_FRAME_MIN || n > NET_FRAME_MAX) {
		d->bad++;
	} else {
		d->ntx++;
		d->btx += n;
		cms_trace_event(p->s, cms_core(p->s), cms_now(p->s), "net: frame of %" PRIu32 " bytes sent", n);
		if (d->host == HOST_FD) {
			put_record(p, 'F', d->tx, n);
		} else if (d->host == HOST_TAP && !d->quit) {
			ssize_t w;
			do
				w = write(d->fd, d->tx, n);
			while (w < 0 && errno == EINTR);
		}
	}
	memset(d->tx, 0, sizeof d->tx);
	d->txpos = 0;
}

static int nd_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct netdev *d = p->st;
	if (size != 4 || (off & 3) || off > N_MACHI)
		return -1;
	switch (off) {
	case N_CTRL: d->ctrl = v & 1; break;
	case N_RXNEXT:
		if (d->rxn) {
			d->rxh = (d->rxh + 1) % NET_RX_FRAMES;
			d->rxn--;
			d->rxpos = 0;
		}
		break;
	case N_TXLEN:
		d->txlen = v;
		d->txpos = 0;
		memset(d->tx, 0, sizeof d->tx);
		break;
	case N_TXDATA:
		for (int k = 0; k < 4; k++, d->txpos++)
			if (d->txpos < d->txlen && d->txpos < NET_FRAME_MAX)
				d->tx[d->txpos] = (uint8_t)(v >> (8 * k));
		break;
	case N_TXSEND: send_frame(p); break;
	default: break;   /* the read-only registers ignore writes */
	}
	line(p);
	return 0;
}

static uint64_t nd_next(struct cms_periph *p)
{
	struct netdev *d = p->st;
	return d->host != HOST_NONE && !d->quit ? d->next_sync : UINT64_MAX;
}

static void nd_advance(struct cms_periph *p, uint64_t t)
{
	struct netdev *d = p->st;
	if (d->host == HOST_NONE || d->quit || t < d->next_sync)
		return;
	d->syncs++;
	if (d->host == HOST_FD)
		sync_fd(p, t);
	else
		sync_tap(p, t);
	d->next_sync = (t / d->quantum + 1) * d->quantum;
}

static void nd_report(struct cms_periph *p, FILE *out)
{
	struct netdev *d = p->st;
	if (!d->ntx && !d->nrx && !d->bad && !d->drops && d->host == HOST_NONE)
		return;
	fprintf(out, "%-9s tx %" PRIu64 " frame%s (%" PRIu64 " bytes), rx %" PRIu64 " frame%s (%" PRIu64
		" bytes), %" PRIu64 " dropped, %" PRIu64 " bad", p->cfg->name, d->ntx, d->ntx == 1 ? "" : "s",
		d->btx, d->nrx, d->nrx == 1 ? "" : "s", d->brx, d->drops, d->bad);
	if (d->host != HOST_NONE)
		fprintf(out, ", host %s (%" PRIu64 " sync%s%s%s)", d->host == HOST_FD ? "fd" : "tap", d->syncs,
			d->syncs == 1 ? "" : "s", d->why ? ", " : "", d->why ? d->why : "");
	fprintf(out, "\n");
}

static const char *nd_reg(struct cms_periph *p, uint32_t off)
{
	static const char *const names[] = {"ID", "CTRL", "STATUS", "RXLEN", "RXDATA", "RXNEXT", "TXLEN",
					    "TXDATA", "TXSEND", "DROPS", "MACLO", "MACHI"};
	(void)p;
	return !(off & 3) && off <= N_MACHI ? names[off / 4] : NULL;
}

const struct cms_periph_ops cms_netdev_ops = {
	.kind = "netdev",
	.state = sizeof(struct netdev),
	.init = nd_init,
	.reset = nd_reset,
	.read = nd_read,
	.write = nd_write,
	.next = nd_next,
	.advance = nd_advance,
	.report = nd_report,
	.reg_name = nd_reg,
};

/* ---- --net SPEC (§3, §4) -------------------------------------------------------------------- */

int cms_net_attach(struct cms *s, const char *spec)
{
	struct cms_periph *p = cms_find_periph(s, "netdev", 0);
	if (!p) {
		error_plain("sim: --net: the %s has no network device (SIM_BLOCKS, docs/sim_net.md §5)",
			    s->m.name);
		return -1;
	}
	struct netdev *d = p->st;
	if (!strncmp(spec, "fd:", 3)) {
		char *end;
		long fd = strtol(spec + 3, &end, 10);
		if (end == spec + 3 || *end || fd < 0 || fd > 1023 || fcntl((int)fd, F_GETFD) < 0) {
			error_plain("sim: --net %s: not an open descriptor", spec);
			return -1;
		}
		signal(SIGPIPE, SIG_IGN);   /* a host that went away ends the run, not mote */
		d->fd = (int)fd;
		d->host = HOST_FD;
	} else if (!strncmp(spec, "tap:", 4) && spec[4]) {
#ifdef __linux__
		struct ifreq ifr;
		if (strlen(spec + 4) >= IFNAMSIZ) {
			error_plain("sim: --net %s: an interface's name has at most %d bytes", spec, IFNAMSIZ - 1);
			return -1;
		}
		int fd = open("/dev/net/tun", O_RDWR | O_CLOEXEC);
		if (fd < 0) {
			error_plain("sim: --net %s: cannot open /dev/net/tun: %s", spec, strerror(errno));
			return -1;
		}
		memset(&ifr, 0, sizeof ifr);
		ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
		memcpy(ifr.ifr_name, spec + 4, strlen(spec + 4));
		if (ioctl(fd, TUNSETIFF, &ifr) < 0) {
			error_plain("sim: --net %s: TUNSETIFF refused: %s", spec, strerror(errno));
			close(fd);
			return -1;
		}
		fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
		d->fd = fd;
		d->host = HOST_TAP;
		clock_gettime(CLOCK_MONOTONIC, &d->t0);
#else
		error_plain("sim: --net %s: needs Linux's /dev/net/tun; on this system use --net fd:N", spec);
		return -1;
#endif
	} else {
		error_plain("sim: --net %s: a host is fd:N (a program on descriptor N) or tap:NAME (a Linux "
			    "TAP interface), docs/sim_net.md §3, §4", spec);
		return -1;
	}
	d->quantum = cms_clock(s) / (1000000 / NET_QUANTUM_US);
	if (!d->quantum)
		d->quantum = 1;
	d->next_sync = cms_now(s);
	/* the run ends when the host ends it (or at --until) */
	if (!s->sc.until_set && s->sc.until == s->m.clock_hz)
		s->sc.until = UINT64_MAX - 1;
	return 0;
}
