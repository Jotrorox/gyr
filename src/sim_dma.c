/* The RP2040's and the RP2350's DMA in the Cortex-M simulator
 * (docs/sim_rp2.md §13).
 *
 * A model (kind "dma") of the block's channels: their address, count and
 * control registers with the three alias sets, the interrupt registers of
 * its two (the RP2350: four) lines, MULTI_CHAN_TRIGGER, CHAN_ABORT, the
 * pacing timers and N_CHANNELS. A busy channel moves data on the DMA's
 * own clock, clk_sys: one element read in one cycle and written in the
 * next, through the bus as a core's load and store reach memory and the
 * peripherals' hooks (cms_bus_access), at most one read and one write a
 * cycle for the whole block. A paced channel reads only while its DREQ
 * is high and its last write has landed, so it never overruns the FIFO
 * that raised the request; the DREQs come from the PIO blocks and the
 * PL011s (sim_dma.h), numbered by the manifest. While a channel is busy
 * the model is exact (docs/sim_cm.md §8): each of its cycles is a step of
 * its own, between the cores' instructions or while they sleep.
 *
 * The sniffer (SNIFF_CTRL, SNIFF_DATA) sees the data of the one channel
 * it is given, as that channel's read master delivers it: its two CRC-32
 * and two CRC-16 modes, the parity and the sum (§13.4).
 *
 * What it does not model is an error, never a guess:
 * FIFO_LEVELS, the debug registers, the RP2350's TRANS_COUNT modes and
 * security registers, a transfer that faults on the bus (the channel
 * halts with its error flags, and the run stops with the address). */

#include "sim_dma.h"

#include "sim_cm_impl.h"
#include "sim_common.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum { DMA_MAXCH = 16, DMA_MAXLINES = 4, DMA_NDREQ = 64 };
enum { TREQ_TIMER0 = 0x3B, TREQ_FORCE = 0x3F };

/* A channel's CTRL, decoded (the two parts place the fields apart). */
struct dctrl {
	unsigned en, hi, size, incr_r, incr_w, rev_r, rev_w, ring, ring_w, chain, treq, quiet, bswap,
		sniff;
};

struct dch {
	uint32_t read, write, count, reload, ctrl;
	uint8_t busy, aborting;
	uint8_t wpend;            /* a read done, its write due at cycle wat */
	uint32_t wdata;
	uint64_t wat;
	uint64_t paced0, paced;   /* a timer-paced channel: its first cycle, transfers since */
	uint64_t transfers;
};

struct dma {
	struct dch ch[DMA_MAXCH];
	uint32_t intr, inte[DMA_MAXLINES], intf[DMA_MAXLINES], timer[4];
	uint32_t sniff_ctrl, sniff_data;
	uint8_t dreq[DMA_NDREQ];
	int irq, nch, lines, layout;
	uint8_t rr;               /* the round robin's next channel */
	uint8_t used, irq_lv;
	uint64_t hz, ta, ca;      /* clk_sys hz; its cycle ca was at time ta */
	uint64_t synced;          /* the last cycle run */
};

/* ---- clk_sys cycles and time (as the PIO model counts them) ----------------------------- */

static uint64_t cyc_time(const struct dma *d, uint64_t clock, uint64_t c)
{
	if (c <= d->ca)
		return d->ta;
	uint64_t n = c - d->ca;
	if (d->hz == clock)
		return d->ta + n;
	uint64_t t = simc_muldiv(n, clock, d->hz);
	return d->ta + (simc_muldiv(t, d->hz, clock) < n ? t + 1 : t);
}

static uint64_t cyc_at(const struct dma *d, uint64_t clock, uint64_t t)
{
	if (t <= d->ta)
		return d->ca;
	return d->ca + (d->hz == clock ? t - d->ta : simc_muldiv(t - d->ta, d->hz, clock));
}

static uint64_t now_cycle(struct cms_periph *p)
{
	struct dma *d = p->st;
	uint64_t hz = cms_core_clock(p->s), clock = cms_clock(p->s);
	if (hz != d->hz) {   /* clk_sys changed: count on from here at the new rate */
		uint64_t c = cyc_at(d, clock, cms_now(p->s));
		d->ta = cyc_time(d, clock, c);
		d->ca = c;
		d->hz = hz;
	}
	return cyc_at(d, clock, cms_now(p->s));
}

/* ---- registers ------------------------------------------------------------------------- */

static struct dctrl decode(const struct dma *d, uint32_t v)
{
	struct dctrl f = {0};
	f.en = v & 1, f.hi = v >> 1 & 1, f.size = v >> 2 & 3, f.incr_r = v >> 4 & 1;
	if (d->layout == 2) {
		f.rev_r = v >> 5 & 1, f.incr_w = v >> 6 & 1, f.rev_w = v >> 7 & 1;
		f.ring = v >> 8 & 15, f.ring_w = v >> 12 & 1, f.chain = v >> 13 & 15;
		f.treq = v >> 17 & 0x3F, f.quiet = v >> 23 & 1, f.bswap = v >> 24 & 1;
		f.sniff = v >> 25 & 1;
	} else {
		f.incr_w = v >> 5 & 1, f.ring = v >> 6 & 15, f.ring_w = v >> 10 & 1;
		f.chain = v >> 11 & 15, f.treq = v >> 15 & 0x3F, f.quiet = v >> 21 & 1;
		f.bswap = v >> 22 & 1, f.sniff = v >> 23 & 1;
	}
	return f;
}

/* CTRL's BUSY bit, its writable bits, and its error flags (29..31 on both). */
static uint32_t busy_bit(const struct dma *d) { return d->layout == 2 ? 1u << 26 : 1u << 24; }
static uint32_t ctrl_rw(const struct dma *d) { return d->layout == 2 ? 0x03FFFFFFu & ~(1u << 26) : 0x00FFFFFFu; }

static void irq_update(struct cms_periph *p)
{
	struct dma *d = p->st;
	uint32_t m = d->nch == 32 ? 0xFFFFFFFFu : (1u << d->nch) - 1;
	for (int k = 0; k < d->lines; k++) {
		int lv = ((d->intr & d->inte[k]) | d->intf[k]) & m ? 1 : 0;
		if (lv != (d->irq_lv >> k & 1)) {
			d->irq_lv ^= (uint8_t)(1u << k);
			if (d->irq >= 0)
				cms_irq_level(p->s, d->irq + k, lv);
		}
	}
}

static void trigger(struct cms_periph *p, int n);
static int sniff_calc_ok(unsigned calc);

/* The channel finished its count: its interrupt (unless IRQ_QUIET) and
 * the channel it chains to. */
static void complete(struct cms_periph *p, int n)
{
	struct dma *d = p->st;
	struct dch *c = &d->ch[n];
	struct dctrl f = decode(d, c->ctrl);
	c->busy = 0;
	c->ctrl &= ~busy_bit(d);
	cms_trace_event(p->s, 0, cms_now(p->s), "dma channel %d done (%" PRIu64 " transfers)", n,
			c->transfers);
	if (!f.quiet) {
		d->intr |= 1u << n;
		irq_update(p);
	}
	if ((int)f.chain != n && (int)f.chain < d->nch)
		trigger(p, (int)f.chain);
}

/* Channel n triggered: the count reloaded, and busy when CTRL.EN is set
 * (a trigger of a disabled channel does nothing). */
static void trigger(struct cms_periph *p, int n)
{
	struct dma *d = p->st;
	struct dch *c = &d->ch[n];
	struct dctrl f = decode(d, c->ctrl);
	if (!f.en || c->busy)
		return;
	if (f.size == 3) {
		cms_fail(p->s, "DMA channel %d: DATA_SIZE 3 is reserved", n);
		return;
	}
	if (f.sniff && (d->sniff_ctrl & 1) && (int)(d->sniff_ctrl >> 1 & 15) == n &&
	    !sniff_calc_ok(d->sniff_ctrl >> 5 & 15)) {
		cms_fail(p->s, "DMA channel %d: SNIFF_CTRL.CALC 0x%x is reserved", n,
			 d->sniff_ctrl >> 5 & 15);
		return;
	}
	if (f.treq >= DMA_NDREQ && f.treq < TREQ_TIMER0) {
		cms_fail(p->s, "DMA channel %d: TREQ_SEL 0x%02x is reserved", n, f.treq);
		return;
	}
	c->count = c->reload;
	c->transfers = 0;
	c->paced = 0;
	c->paced0 = now_cycle(p);
	if (d->synced < c->paced0)
		d->synced = c->paced0;   /* idle until now: its first read is in the next cycle */
	d->used = 1;
	cms_trace_event(p->s, 0, cms_now(p->s), "dma channel %d triggered: %" PRIu32 " transfers "
			"from 0x%08" PRIx32 " to 0x%08" PRIx32 "", n, c->count, c->read, c->write);
	if (c->count == 0) {
		complete(p, n);
		return;
	}
	c->busy = 1;
	c->ctrl |= busy_bit(d);
	cms_exact(p, 1);
}

/* ---- the sniffer (docs/sim_rp2.md §13.4) ------------------------------------------------- */

static uint32_t bitrev(uint32_t v, unsigned bits)
{
	uint32_t r = 0;
	for (unsigned k = 0; k < bits; k++)
		r |= (v >> k & 1) << (bits - 1 - k);
	return r;
}

/* CALC: 0 CRC-32 (the IEEE 802.3 polynomial), 1 the same over bit-reversed
 * data, 2 CRC-16-CCITT, 3 that over bit-reversed data, 0xE the parity of
 * all data, 0xF their sum. */
static int sniff_calc_ok(unsigned calc)
{
	return calc <= 3 || calc >= 0xE;
}

/* One element of size bytes through the checksum: the most significant
 * bit of the element first, as a CRC shifts (so a reversed mode takes a
 * byte's least significant bit first, which is CRC-32 as Ethernet and zip
 * use it). */
static void sniff(struct dma *d, uint32_t v, unsigned size)
{
	unsigned calc = d->sniff_ctrl >> 5 & 15, bits = 8 * size;
	if (d->sniff_ctrl >> 9 & 1)   /* BSWAP: bytes reversed before the checksum */
		v = size == 2 ? (v >> 8 & 0xFF) | (v & 0xFF) << 8
			: size == 4 ? (v >> 24) | (v >> 8 & 0xFF00) | (v & 0xFF00) << 8 | v << 24 : v;
	if (size < 4)
		v &= (1u << bits) - 1;
	uint32_t acc = d->sniff_data;
	if (calc == 0xF) {
		acc += v;
	} else if (calc == 0xE) {
		for (unsigned k = 0; k < bits; k++)
			acc ^= v >> k & 1;
	} else {
		if (calc & 1)
			v = bitrev(v, bits);
		for (unsigned k = bits; k-- > 0;) {
			uint32_t in = v >> k & 1;
			if (calc < 2) {
				uint32_t top = acc >> 31 ^ in;
				acc = acc << 1 ^ (top ? 0x04C11DB7u : 0);
			} else {
				uint32_t top = (acc >> 15 ^ in) & 1;
				acc = (acc & 0xFFFF0000u) | ((acc << 1 ^ (top ? 0x1021u : 0)) & 0xFFFF);
			}
		}
	}
	d->sniff_data = acc;
}

/* SNIFF_DATA as the bus reads it: OUT_REV reverses its bits, OUT_INV
 * inverts them; the register itself keeps the raw value. */
static uint32_t sniff_out(const struct dma *d)
{
	uint32_t v = d->sniff_data;
	if (d->sniff_ctrl >> 10 & 1)
		v = bitrev(v, 32);
	if (d->sniff_ctrl >> 11 & 1)
		v = ~v;
	return v;
}

static void dreq_changed(void *ctx, int dreq, int level)
{
	struct dma *d = ((struct cms_periph *)ctx)->st;
	if (dreq >= 0 && dreq < DMA_NDREQ)
		d->dreq[dreq] = (uint8_t)level;
}

/* Is channel c allowed a read at cycle cy by its TREQ? */
static int paced_ok(const struct dma *d, const struct dch *c, const struct dctrl *f, uint64_t cy)
{
	if (f->treq == TREQ_FORCE)
		return 1;
	if (f->treq >= TREQ_TIMER0) {   /* a pacing timer: X/Y of the clk_sys cycles */
		uint32_t t = d->timer[f->treq - TREQ_TIMER0], x = t >> 16, y = t & 0xFFFF;
		return x && y && x <= y && (cy - c->paced0 + 1) * x / y > c->paced;
	}
	return d->dreq[f->treq];
}

/* An address after one element: incremented (or decremented, the RP2350's
 * _REV), wrapped within the ring of 2^ring bytes when the ring is its. */
static uint32_t step(uint32_t a, unsigned size, unsigned incr, unsigned rev, unsigned ring)
{
	if (!incr)
		return a;
	uint32_t b = rev ? a - size : a + size;
	if (ring) {
		uint32_t m = (1u << ring) - 1;
		b = (a & ~m) | (b & m);
	}
	return b;
}

static void fault(struct cms_periph *p, int n, int write, const char *why)
{
	struct dma *d = p->st;
	struct dch *c = &d->ch[n];
	c->ctrl |= (write ? 1u << 29 : 1u << 30) | 1u << 31;
	c->busy = 0, c->wpend = 0;
	c->ctrl &= ~busy_bit(d);
	cms_fail(p->s, "DMA channel %d: %s (the channel halts with its %s_ERROR flag)", n, why,
		 write ? "WRITE" : "READ");
}

/* One clk_sys cycle: the writes due, then one read. */
static void cycle(struct cms_periph *p, uint64_t cy)
{
	struct dma *d = p->st;
	char why[160];
	for (int n = 0; n < d->nch; n++) {
		struct dch *c = &d->ch[n];
		if (!c->wpend || c->wat > cy)
			continue;
		struct dctrl f = decode(d, c->ctrl);
		unsigned size = 1u << f.size;
		uint32_t v = c->wdata;
		c->wpend = 0;
		if (cms_bus_access(p->s, 1, c->write, size, &v, why, sizeof why) != 0) {
			fault(p, n, 1, why);
			return;
		}
		c->write = step(c->write, size, f.incr_w, f.rev_w, f.ring_w ? f.ring : 0);
		c->count--;
		c->transfers++;
		if (c->aborting || !c->count) {
			c->aborting = 0;
			if (c->count)
				c->busy = 0, c->ctrl &= ~busy_bit(d);
			else
				complete(p, n);
		}
	}
	/* one read a cycle: high-priority channels first, round robin within */
	for (int pass = 0; pass < 2; pass++)
		for (int k = 0; k < d->nch; k++) {
			int n = (d->rr + k) % d->nch;
			struct dch *c = &d->ch[n];
			if (!c->busy || c->wpend || c->aborting)
				continue;
			struct dctrl f = decode(d, c->ctrl);
			if ((pass == 0) != (f.hi == 1) || !paced_ok(d, c, &f, cy))
				continue;
			unsigned size = 1u << f.size;
			uint32_t v = 0;
			if (cms_bus_access(p->s, 0, c->read, size, &v, why, sizeof why) != 0) {
				fault(p, n, 0, why);
				return;
			}
			if (f.bswap && size > 1)
				v = size == 2 ? (v >> 8 & 0xFF) | (v & 0xFF) << 8
					: (v >> 24) | (v >> 8 & 0xFF00) | (v & 0xFF00) << 8 | v << 24;
			if (f.sniff && (d->sniff_ctrl & 1) && (int)(d->sniff_ctrl >> 1 & 15) == n)
				sniff(d, v, size);
			c->read = step(c->read, size, f.incr_r, f.rev_r, f.ring_w ? 0 : f.ring);
			c->paced++;
			c->wdata = v;
			c->wpend = 1;
			c->wat = cy + 1;
			d->rr = (uint8_t)((n + 1) % d->nch);
			return;
		}
}

/* The next cycle with something to do after the last one run, or 0. */
static uint64_t next_cycle(const struct dma *d)
{
	uint64_t best = 0, from = d->synced + 1;
	for (int n = 0; n < d->nch; n++) {
		const struct dch *c = &d->ch[n];
		if (c->wpend) {
			uint64_t w = c->wat > from ? c->wat : from;
			if (!best || w < best)
				best = w;
			continue;
		}
		if (!c->busy || c->aborting)
			continue;
		struct dctrl f = decode(d, c->ctrl);
		uint64_t at = from;
		if (f.treq >= TREQ_TIMER0 && f.treq != TREQ_FORCE) {
			uint32_t t = d->timer[f.treq - TREQ_TIMER0], x = t >> 16, y = t & 0xFFFF;
			if (!x || !y || x > y)
				continue;
			/* the first cycle cy >= from with (cy - paced0 + 1) x / y > paced */
			uint64_t need = ((c->paced + 1) * y + x - 1) / x;
			at = c->paced0 + need - 1;
			if (at < from)
				at = from;
		} else if (f.treq != TREQ_FORCE && !d->dreq[f.treq]) {
			continue;   /* until its DREQ rises */
		}
		if (!best || at < best)
			best = at;
	}
	return best;
}

static uint64_t dma_next(struct cms_periph *p)
{
	struct dma *d = p->st;
	uint64_t c = next_cycle(d);
	if (!c)
		return UINT64_MAX;
	uint64_t t = cyc_time(d, cms_clock(p->s), c);
	return t > cms_now(p->s) ? t : cms_now(p->s);
}

static void dma_advance(struct cms_periph *p, uint64_t t)
{
	struct dma *d = p->st;
	uint64_t clock = cms_clock(p->s);
	(void)now_cycle(p);
	for (;;) {
		uint64_t c = next_cycle(d);
		if (!c || cyc_time(d, clock, c) > t || cms_stopped(p->s) != CMS_RUNNING)
			break;
		d->synced = c;
		cycle(p, c);
	}
	uint64_t at = cyc_at(d, clock, t);
	if (at > d->synced)
		d->synced = at;
	int busy = 0;
	for (int n = 0; n < d->nch; n++)
		busy |= d->ch[n].busy | d->ch[n].wpend;
	if (!busy)
		cms_exact(p, 0);   /* nothing running: the model costs the run nothing */
}

/* The offsets above the channels: the interrupt registers, four a line,
 * then the rest, which the RP2350 moved up by its two extra lines. */
enum { R_INTR = 0x400 };
static uint32_t r_rest(const struct dma *d) { return 0x400 + 0x10u * (uint32_t)d->lines; }

static int reg_read(struct cms_periph *p, uint32_t off, uint32_t *v)
{
	struct dma *d = p->st;
	uint32_t m = (1u << d->nch) - 1, rest = r_rest(d);
	if (off < 0x40u * (uint32_t)d->nch) {
		struct dch *c = &d->ch[off / 0x40];
		switch (off % 0x40) {
		case 0x00: case 0x14: case 0x28: case 0x3C: *v = c->read; break;
		case 0x04: case 0x18: case 0x2C: case 0x34: *v = c->write; break;
		case 0x08: case 0x1C: case 0x24: case 0x38: *v = c->count; break;
		default: *v = c->ctrl; break;   /* CTRL_TRIG, AL1_CTRL, AL2_CTRL, AL3_CTRL */
		}
		return 0;
	}
	if (off >= R_INTR && off < rest) {
		int k = (int)(off - R_INTR) / 0x10;
		switch (off % 0x10) {
		case 0x0: *v = d->intr & m; break;
		case 0x4: *v = d->inte[k]; break;
		case 0x8: *v = d->intf[k]; break;
		default: *v = ((d->intr & d->inte[k]) | d->intf[k]) & m; break;
		}
		return 0;
	}
	if (off >= rest && off < rest + 0x10) {
		*v = d->timer[(off - rest) / 4];
		return 0;
	}
	if (off == rest + 0x24) {   /* CHAN_ABORT: the channels still stopping */
		*v = 0;
		for (int n = 0; n < d->nch; n++)
			*v |= (uint32_t)d->ch[n].aborting << n;
		return 0;
	}
	if (off == rest + 0x28) {
		*v = (uint32_t)d->nch;
		return 0;
	}
	if (off == rest + 0x10) {   /* MULTI_CHAN_TRIGGER reads 0 */
		*v = 0;
		return 0;
	}
	if (off == rest + 0x14) {
		*v = d->sniff_ctrl;
		return 0;
	}
	if (off == rest + 0x18) {
		*v = sniff_out(d);
		return 0;
	}
	return -1;
}

static void abort_channels(struct cms_periph *p, uint32_t bits)
{
	struct dma *d = p->st;
	for (int n = 0; n < d->nch; n++) {
		struct dch *c = &d->ch[n];
		if (!(bits >> n & 1) || !c->busy)
			continue;
		cms_trace_event(p->s, 0, cms_now(p->s), "dma channel %d aborted after %" PRIu64
				" transfers", n, c->transfers);
		if (c->wpend) {
			c->aborting = 1;   /* the write in flight lands, then it stops */
		} else {
			c->busy = 0;
			c->ctrl &= ~busy_bit(d);
		}
	}
}

/* A store to a channel register: which one, and whether it triggers. */
static void chan_write(struct cms_periph *p, int n, uint32_t o, uint32_t v)
{
	struct dma *d = p->st;
	struct dch *c = &d->ch[n];
	int trig = o == 0x0C || o == 0x1C || o == 0x2C || o == 0x3C;
	switch (o) {
	case 0x00: case 0x14: case 0x28: case 0x3C: c->read = v; break;
	case 0x04: case 0x18: case 0x2C: case 0x34: c->write = v; break;
	case 0x08: case 0x1C: case 0x24: case 0x38:
		if (d->layout == 2 && (v >> 28)) {
			cms_fail(p->s, "DMA channel %d: TRANS_COUNT mode %u is not modelled (only 0, a "
				 "normal transfer)", n, v >> 28);
			return;
		}
		c->reload = v;
		break;
	default: {   /* CTRL: the writable bits; 1 clears an error flag */
		uint32_t keep = c->ctrl & ~ctrl_rw(d) & ~(v & 0x60000000u);
		c->ctrl = (v & ctrl_rw(d)) | keep;
		if (!(c->ctrl & 0x60000000u))
			c->ctrl &= ~(1u << 31);
		break;
	}
	}
	if (!trig)
		return;
	if (v == 0) {   /* a null trigger: with IRQ_QUIET it raises the interrupt */
		if (decode(d, c->ctrl).quiet) {
			d->intr |= 1u << n;
			irq_update(p);
		}
		return;
	}
	trigger(p, n);
}

/* The bus's view (datasheet §2.1.2): a narrow store replicated across its
 * word; the xor, set and clear aliases at +0x1000, +0x2000, +0x3000. */
static int dma_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct dma *d = p->st;
	uint32_t o = off & 0xFFC;
	if (rp2_held(p, o, 0))
		return 0;
	(void)now_cycle(p);
	if (reg_read(p, o, v) != 0) {
		cms_fail(p->s, "a load from %s at 0x%08" PRIx32 ": a register the simulator does not "
			 "model", p->cfg->name, p->cfg->base + off);
		*v = 0;
		return 0;
	}
	if (size != 4)
		*v = (*v >> (8 * (off & 3))) & (size == 1 ? 0xFFu : 0xFFFFu);
	(void)d;
	return 0;
}

static int dma_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct dma *d = p->st;
	int w = (int)(off >> 12) & 3;
	uint32_t o = off & 0xFFC, old = 0, rest = r_rest(d);
	if (size == 1)
		v = (v & 0xFF) * 0x01010101u;
	else if (size == 2)
		v = (v & 0xFFFF) * 0x00010001u;
	if (rp2_held(p, o, 1))
		return 0;
	(void)now_cycle(p);
	if (w && o == rest + 0x18)
		old = d->sniff_data;   /* the raw value, not what OUT_REV and OUT_INV show */
	else if (w && reg_read(p, o, &old) != 0)
		old = 0;
	if (w)   /* an alias: the bits it changes */
		v = w == 1 ? old ^ v : w == 2 ? old | v : old & ~v;
	uint32_t m = (1u << d->nch) - 1;
	if (o < 0x40u * (uint32_t)d->nch) {
		chan_write(p, (int)(o / 0x40), o % 0x40, v);
		return 0;
	}
	if (o >= R_INTR && o < rest) {
		int k = (int)(o - R_INTR) / 0x10;
		switch (o % 0x10) {
		case 0x0: case 0xC: d->intr &= ~(v & m); break;   /* INTR, INTS: write 1 to clear */
		case 0x4: d->inte[k] = v & m; break;
		default: d->intf[k] = v & m; break;
		}
		irq_update(p);
		return 0;
	}
	if (o >= rest && o < rest + 0x10) {
		d->timer[(o - rest) / 4] = v;
		return 0;
	}
	if (o == rest + 0x10) {
		for (int n = 0; n < d->nch; n++)
			if (v >> n & 1)
				trigger(p, n);
		return 0;
	}
	if (o == rest + 0x24) {
		abort_channels(p, v & m);
		return 0;
	}
	if (o == rest + 0x14) {
		d->sniff_ctrl = v & 0xFFF;
		return 0;
	}
	if (o == rest + 0x18) {
		d->sniff_data = v;
		return 0;
	}
	cms_fail(p->s, "a store to %s at 0x%08" PRIx32 ": a register the simulator does not model",
		 p->cfg->name, p->cfg->base + off);
	return 0;
}

static int dma_init(struct cms_periph *p)
{
	struct dma *d = p->st;
	uint32_t irq = cms_param(p, "irq", 0xFFFFFFFFu), nch = cms_param(p, "channels", 12);
	d->layout = (int)cms_param(p, "layout", 1);
	d->lines = d->layout == 2 ? 4 : 2;
	if (nch < 1 || nch > DMA_MAXCH || (irq != 0xFFFFFFFFu && irq + (uint32_t)d->lines > CM_MAX_IRQS)) {
		error_plain("dma %s: channels is 1 to %d and irq below %d", p->cfg->name, DMA_MAXCH,
			    CM_MAX_IRQS - d->lines + 1);
		return -1;
	}
	d->irq = irq == 0xFFFFFFFFu ? -1 : (int)irq;
	d->nch = (int)nch;
	return 0;
}

static void dma_reset(struct cms_periph *p)
{
	struct dma *d = p->st;
	int irq = d->irq, nch = d->nch, lines = d->lines, layout = d->layout, used = d->used;
	uint64_t moved[DMA_MAXCH];
	for (int n = 0; n < DMA_MAXCH; n++)
		moved[n] = d->ch[n].transfers;
	if (d->irq_lv && irq >= 0)
		for (int k = 0; k < lines; k++)
			cms_irq_level(p->s, irq + k, 0);
	memset(d, 0, sizeof *d);
	d->irq = irq, d->nch = nch, d->lines = lines, d->layout = layout, d->used = (uint8_t)used;
	for (int n = 0; n < DMA_MAXCH; n++) {
		d->ch[n].transfers = moved[n];
		d->ch[n].ctrl = (uint32_t)n << (layout == 2 ? 13 : 11);   /* CHAIN_TO: itself */
	}
	d->hz = cms_core_clock(p->s);
	d->ta = cms_now(p->s);
	d->ca = d->synced = 0;
	cms_exact(p, 0);
	/* the request lines: every PIO block's and every PL011's */
	for (int k = 0;; k++) {
		struct cms_periph *q = cms_find_periph(p->s, "pio", k);
		if (!q)
			break;
		cms_pio_on_dreq(q, dreq_changed, p);
		uint32_t lv = cms_pio_dreq(q), base = cms_param(q, "dreq", 0);
		for (int b = 0; b < 8; b++)
			dreq_changed(p, (int)(base + (uint32_t)b), (int)(lv >> b & 1));
	}
	for (int k = 0;; k++) {
		struct cms_periph *q = cms_find_periph(p->s, "pl011", k);
		if (!q)
			break;
		cms_uart_on_dreq(q, dreq_changed, p);
		uint32_t lv = cms_uart_dreq(q), base = cms_param(q, "dreq", 0xFFFFFFFFu);
		for (int b = 0; b < 2 && base < DMA_NDREQ; b++)
			dreq_changed(p, (int)(base + (uint32_t)b), (int)(lv >> b & 1));
	}
	for (int k = 0;; k++) {
		struct cms_periph *q = cms_find_periph(p->s, "dwi2c", k);
		if (!q)
			break;
		cms_dw_on_dreq(q, dreq_changed, p);
		uint32_t lv = cms_dw_dreq(q), base = cms_param(q, "dreq", UINT32_MAX);
		for (int b = 0; b < 2 && base < DMA_NDREQ; b++)
			dreq_changed(p, (int)(base + (uint32_t)b), (int)(lv >> b & 1));
	}
	/* and the SHA-256 block's (the RP2350, docs/sim_rp2.md §14) */
	struct cms_periph *sha = cms_find_periph(p->s, "sha256", 0);
	if (sha) {
		uint32_t base = cms_param(sha, "dreq", 0xFFFFFFFFu);
		cms_sha_on_dreq(sha, dreq_changed, p);
		if (base < DMA_NDREQ)
			dreq_changed(p, (int)base, (int)cms_sha_dreq(sha));
	}
}

static void dma_report(struct cms_periph *p, FILE *out)
{
	struct dma *d = p->st;
	if (!d->used)
		return;
	fprintf(out, "%-9s", p->cfg->name);
	const char *sep = " ";
	for (int n = 0; n < d->nch; n++) {
		const struct dch *c = &d->ch[n];
		if (!c->transfers && !c->busy)
			continue;
		fprintf(out, "%sch%d %" PRIu64 " transfer%s%s", sep, n, c->transfers,
			c->transfers == 1 ? "" : "s", c->busy ? " (busy)" : "");
		sep = "; ";
	}
	fprintf(out, "\n");
}

static const char *dma_reg(struct cms_periph *p, uint32_t off)
{
	static const char *const ch[16] = {
		"READ_ADDR", "WRITE_ADDR", "TRANS_COUNT", "CTRL_TRIG", "AL1_CTRL", "AL1_READ_ADDR",
		"AL1_WRITE_ADDR", "AL1_TRANS_COUNT_TRIG", "AL2_CTRL", "AL2_TRANS_COUNT",
		"AL2_READ_ADDR", "AL2_WRITE_ADDR_TRIG", "AL3_CTRL", "AL3_WRITE_ADDR",
		"AL3_TRANS_COUNT", "AL3_READ_ADDR_TRIG",
	};
	static const char *const irq[4] = {"INTR", "INTE", "INTF", "INTS"};
	static const char *const rest[11] = {
		"TIMER0", "TIMER1", "TIMER2", "TIMER3", "MULTI_CHAN_TRIGGER", "SNIFF_CTRL",
		"SNIFF_DATA", NULL, "FIFO_LEVELS", "CHAN_ABORT", "N_CHANNELS",
	};
	struct dma *d = p->st;
	static char buf[40];
	uint32_t o = off & 0xFFC, r = r_rest(d);
	if (o < 0x40u * (uint32_t)d->nch) {
		snprintf(buf, sizeof buf, "CH%u_%s", o / 0x40, ch[o % 0x40 / 4]);
		return buf;
	}
	if (o >= R_INTR && o < r) {
		snprintf(buf, sizeof buf, "%s%u", irq[o % 0x10 / 4], (o - R_INTR) / 0x10);
		return buf;
	}
	return o >= r && o < r + 0x2C ? rest[(o - r) / 4] : NULL;
}

const struct cms_periph_ops cms_dma_ops = {
	.kind = "dma", .state = sizeof(struct dma), .init = dma_init, .reset = dma_reset,
	.read = dma_read, .write = dma_write, .next = dma_next, .advance = dma_advance,
	.report = dma_report, .reg_name = dma_reg,
};
