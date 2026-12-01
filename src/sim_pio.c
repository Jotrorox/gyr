/* sim_pio.c: the RP2040's PIO (docs/sim_pio.md). The engine is one
 * block's four state machines clocked a cycle at a time against the
 * RP2040 datasheet's chapter 3; the model puts it behind the block's
 * registers on the Cortex-M simulator's peripheral interface, runs each
 * machine's clock divider on clk_sys, delays the inputs through the
 * synchroniser, raises the block's two interrupt lines and keeps its DMA
 * request lines. A manifest names the model "pio" in BLOCKS; nothing
 * here names a part. */

#include "sim_pio.h"

#include <inttypes.h>
#include <string.h>

/* ---- the fields of the configuration registers (datasheet §3.7) ------------- */

#define EX_STALLED 31
#define EX_SIDE_EN 30
#define EX_SIDE_PINDIR 29
#define EX_STICKY 17
#define EX_INLINE 18
#define SH_FJOIN_RX 31
#define SH_FJOIN_TX 30
#define SH_OUT_RIGHT 19
#define SH_IN_RIGHT 18
#define SH_AUTOPULL 17
#define SH_AUTOPUSH 16

static unsigned field(uint32_t r, unsigned lo, unsigned bits)
{
	return (unsigned)(r >> lo) & ((1u << bits) - 1);
}

static uint32_t rotl(uint32_t v, unsigned n)
{
	n &= 31;
	return n ? v << n | v >> (32 - n) : v;
}

static uint32_t rotr(uint32_t v, unsigned n)
{
	return rotl(v, 32 - (n & 31));
}

static uint32_t low_mask(unsigned n)
{
	return n >= 32 ? 0xFFFFFFFFu : (1u << n) - 1;
}

static uint32_t bitrev(uint32_t v)
{
	uint32_t r = 0;
	for (int k = 0; k < 32; k++, v >>= 1)
		r = r << 1 | (v & 1);
	return r;
}

/* A threshold or bit count of 5 bits: 0 is 32. */
static unsigned n32(unsigned v)
{
	return v ? v : 32;
}

static unsigned pull_thresh(const struct pio_sm *m)
{
	return n32(field(m->shiftctrl, 25, 5));
}

static unsigned push_thresh(const struct pio_sm *m)
{
	return n32(field(m->shiftctrl, 20, 5));
}

static unsigned wrap_next(const struct pio_sm *m, unsigned pc)
{
	if (pc == field(m->execctrl, 12, 5))
		return field(m->execctrl, 7, 5);
	return (pc + 1) & 31;
}

/* ---- the FIFOs ------------------------------------------------------------------ */

int pio_tx_cap(const struct pio_sm *m)
{
	return m->shiftctrl >> SH_FJOIN_TX & 1 ? 2 * PIO_FIFO : m->shiftctrl >> SH_FJOIN_RX & 1 ? 0 : PIO_FIFO;
}

int pio_rx_cap(const struct pio_sm *m)
{
	return m->shiftctrl >> SH_FJOIN_RX & 1 ? 2 * PIO_FIFO : m->shiftctrl >> SH_FJOIN_TX & 1 ? 0 : PIO_FIFO;
}

static int tx_pop(struct pio_sm *m, uint32_t *v)
{
	if (!m->txn)
		return -1;
	*v = m->tx[m->txh];
	m->txh = (uint8_t)((m->txh + 1) % (2 * PIO_FIFO));
	m->txn--;
	return 0;
}

static int rx_push(struct pio_sm *m, uint32_t v)
{
	if (m->rxn >= pio_rx_cap(m))
		return -1;
	m->rx[(m->rxh + m->rxn) % (2 * PIO_FIFO)] = v;
	m->rxn++;
	return 0;
}

int pio_tx_push(struct pio_core *c, int n, uint32_t v)
{
	struct pio_sm *m = &c->sm[n];
	if (m->txn >= pio_tx_cap(m)) {
		c->fdebug |= 1u << (16 + n);   /* TXOVER: the word is dropped */
		return -1;
	}
	m->tx[(m->txh + m->txn) % (2 * PIO_FIFO)] = v;
	m->txn++;
	return 0;
}

int pio_rx_pop(struct pio_core *c, int n, uint32_t *v)
{
	struct pio_sm *m = &c->sm[n];
	*v = 0;
	if (!m->rxn) {
		c->fdebug |= 1u << (8 + n);    /* RXUNDER */
		return -1;
	}
	*v = m->rx[m->rxh];
	m->rxh = (uint8_t)((m->rxh + 1) % (2 * PIO_FIFO));
	m->rxn--;
	return 0;
}

uint32_t pio_core_fstat(const struct pio_core *c)
{
	uint32_t v = 0;
	for (int n = 0; n < PIO_NSM; n++) {
		const struct pio_sm *m = &c->sm[n];
		v |= (uint32_t)(m->rxn >= pio_rx_cap(m)) << n | (uint32_t)(m->rxn == 0) << (8 + n) |
		     (uint32_t)(m->txn >= pio_tx_cap(m)) << (16 + n) | (uint32_t)(m->txn == 0) << (24 + n);
	}
	return v;
}

uint32_t pio_core_flevel(const struct pio_core *c)
{
	uint32_t v = 0;
	for (int n = 0; n < PIO_NSM; n++)
		v |= (uint32_t)(c->sm[n].txn & 15) << (8 * n) | (uint32_t)(c->sm[n].rxn & 15) << (8 * n + 4);
	return v;
}

uint32_t pio_core_dreq(const struct pio_core *c)
{
	uint32_t v = 0;
	for (int n = 0; n < PIO_NSM; n++) {
		const struct pio_sm *m = &c->sm[n];
		v |= (uint32_t)(m->txn < pio_tx_cap(m)) << n | (uint32_t)(m->rxn != 0) << (4 + n);
	}
	return v;
}

uint32_t pio_core_intr(const struct pio_core *c)
{
	uint32_t d = pio_core_dreq(c);
	return (d >> 4 & 15) | (d & 15) << 4 | (uint32_t)(c->irq & 15) << 8;
}

/* ---- reset ------------------------------------------------------------------------- */

void pio_sm_restart(struct pio_core *c, int n)
{
	struct pio_sm *m = &c->sm[n];
	m->isr = 0;
	m->isr_n = 0;
	m->osr_n = 32;            /* empty: the first OUT with autopull pulls (docs/sim_pio.md §3) */
	m->delay = 0;
	m->stalled = 0;
	m->irq_wait = 0;
	m->has_exec = 0;
	m->st_pm = m->st_pv = m->st_dm = m->st_dv = 0;
}

void pio_core_reset(struct pio_core *c)
{
	memset(c, 0, sizeof *c);
	for (int n = 0; n < PIO_NSM; n++) {
		struct pio_sm *m = &c->sm[n];
		m->clkdiv = PIO_CLKDIV_RESET;
		m->execctrl = PIO_EXECCTRL_RESET;
		m->shiftctrl = PIO_SHIFTCTRL_RESET;
		m->pinctrl = PIO_PINCTRL_RESET;
		pio_sm_restart(c, n);
	}
}

int pio_irq_index(unsigned idx, int n)
{
	return idx & 0x10 ? (int)((idx & 4) | ((idx + (unsigned)n) & 3)) : (int)(idx & 7);
}

/* ---- one instruction --------------------------------------------------------------- */

struct step {
	struct pio_core *c;
	struct pio_sm *m;
	int n;
	uint32_t in;              /* the GPIO inputs this cycle */
	uint8_t flags;            /* the IRQ flags at the start of the cycle */
	int jumped;
	int has_next;             /* OUT/MOV EXEC: the instruction for the next cycle */
	uint16_t next;
	int no_delay;             /* OUT/MOV EXEC ignore their own delay */
	unsigned ch;
};

static int bad(struct step *st, uint16_t w, const char *why)
{
	if (!st->c->bad) {
		st->c->bad = st->n + 1;
		st->c->bad_word = w;
		st->c->bad_why = why;
	}
	return PIO_STALL;
}

/* A write of count pins from base (modulo 32) with value v: to the pins
 * or to their directions. */
static void write_pins(uint32_t *pm, uint32_t *pv, unsigned base, unsigned count, uint32_t v)
{
	uint32_t mask = rotl(low_mask(count), base);
	*pm |= mask;
	*pv = (*pv & ~mask) | (rotl(v, base) & mask);
}

/* OUT, SET and MOV to the pins or directions, with OUT_STICKY. */
static void out_write(struct step *st, int dirs, unsigned base, unsigned count, uint32_t v)
{
	struct pio_sm *m = st->m;
	if (dirs)
		write_pins(&m->w_dm, &m->w_dv, base, count, v);
	else
		write_pins(&m->w_pm, &m->w_pv, base, count, v);
	if (m->execctrl >> EX_STICKY & 1) {
		if (dirs)
			m->st_dm = m->w_dm, m->st_dv = m->w_dv, m->st_pm = 0, m->st_pv = 0;
		else
			m->st_pm = m->w_pm, m->st_pv = m->w_pv, m->st_dm = 0, m->st_dv = 0;
	}
}

static uint32_t shift_out(struct pio_sm *m, unsigned n)
{
	uint32_t d;
	if (m->shiftctrl >> SH_OUT_RIGHT & 1) {
		d = m->osr & low_mask(n);
		m->osr = n >= 32 ? 0 : m->osr >> n;
	} else {
		d = n >= 32 ? m->osr : m->osr >> (32 - n);
		m->osr = n >= 32 ? 0 : m->osr << n;
	}
	m->osr_n = (uint8_t)(m->osr_n + n > 32 ? 32 : m->osr_n + n);
	return d;
}

static void shift_in(struct pio_sm *m, uint32_t src, unsigned n)
{
	uint32_t d = src & low_mask(n);
	if (n >= 32)
		m->isr = d;
	else if (m->shiftctrl >> SH_IN_RIGHT & 1)
		m->isr = m->isr >> n | d << (32 - n);
	else
		m->isr = m->isr << n | d;
	m->isr_n = (uint8_t)(m->isr_n + n > 32 ? 32 : m->isr_n + n);
}

static void pull_now(struct pio_sm *m)
{
	tx_pop(m, &m->osr);
	m->osr_n = 0;
}

static int in_src(struct step *st, unsigned src, uint32_t *v)
{
	struct pio_sm *m = st->m;
	switch (src) {
	case 0: *v = rotr(st->in, field(m->pinctrl, 15, 5)); return 0;
	case 1: *v = m->x; return 0;
	case 2: *v = m->y; return 0;
	case 3: *v = 0; return 0;
	case 6: *v = m->isr; return 0;
	case 7: *v = m->osr; return 0;
	default: return -1;
	}
}

static int op_jmp(struct step *st, uint16_t w)
{
	struct pio_sm *m = st->m;
	int take;
	switch (w >> 5 & 7) {
	case 0: take = 1; break;
	case 1: take = m->x == 0; break;
	case 2: take = m->x != 0; m->x--; break;
	case 3: take = m->y == 0; break;
	case 4: take = m->y != 0; m->y--; break;
	case 5: take = m->x != m->y; break;
	case 6: take = (int)(st->in >> field(m->execctrl, 24, 5) & 1); break;
	default: take = m->osr_n < pull_thresh(m); break;   /* !OSRE */
	}
	if (take)
		m->pc = (uint8_t)(w & 31), st->jumped = 1;
	return PIO_DONE;
}

static int op_wait(struct step *st, uint16_t w)
{
	struct pio_sm *m = st->m;
	unsigned pol = w >> 7 & 1, idx = w & 31;
	unsigned lv;
	switch (w >> 5 & 3) {
	case 0: lv = st->in >> idx & 1; break;
	case 1: lv = st->in >> ((field(m->pinctrl, 15, 5) + idx) & 31) & 1; break;
	case 2: {
		if (idx & 8)
			return bad(st, w, "an IRQ index with bit 3 set");
		int f = pio_irq_index(idx, st->n);
		lv = st->flags >> f & 1;
		if (lv != pol)
			return PIO_STALL;
		if (pol)
			st->c->irq_clr |= (uint8_t)(1u << f);   /* WAIT 1 IRQ clears the flag it waited for */
		return PIO_DONE;
	}
	default: return bad(st, w, "WAIT with the reserved source 3");
	}
	return lv == pol ? PIO_DONE : PIO_STALL;
}

static int op_in(struct step *st, uint16_t w)
{
	struct pio_sm *m = st->m;
	unsigned n = n32(w & 31);
	uint32_t v = 0;
	if (in_src(st, w >> 5 & 7, &v) != 0)
		return bad(st, w, "IN with a reserved source");
	int autopush = m->shiftctrl >> SH_AUTOPUSH & 1;
	unsigned count = m->isr_n + n > 32 ? 32 : m->isr_n + n;
	if (autopush && count >= push_thresh(m) && m->rxn >= pio_rx_cap(m)) {
		st->c->fdebug |= 1u << st->n;   /* RXSTALL: no shift until there is room */
		return PIO_STALL;
	}
	shift_in(m, v, n);
	if (autopush && m->isr_n >= push_thresh(m)) {
		rx_push(m, m->isr);
		m->isr = 0;
		m->isr_n = 0;
		st->ch |= PIO_CH_FIFO;
	}
	return PIO_DONE;
}

static int op_out(struct step *st, uint16_t w)
{
	struct pio_sm *m = st->m;
	unsigned n = n32(w & 31), dst = w >> 5 & 7;
	int autopull = m->shiftctrl >> SH_AUTOPULL & 1;
	if (autopull && m->osr_n >= pull_thresh(m)) {
		/* the datasheet's autopull: refill and stall, or stall on the empty FIFO */
		if (m->txn) {
			pull_now(m);
			st->ch |= PIO_CH_FIFO;
			return PIO_PROGRESS;
		}
		st->c->fdebug |= 1u << (24 + st->n);   /* TXSTALL */
		return PIO_STALL;
	}
	uint32_t d = shift_out(m, n);
	switch (dst) {
	case 0:
	case 4: {
		if (m->execctrl >> EX_INLINE & 1 && !(d >> field(m->execctrl, 19, 5) & 1)) {
			if (m->execctrl >> EX_STICKY & 1)   /* an enable of 0 ends the sticky write */
				m->st_pm = m->st_pv = m->st_dm = m->st_dv = 0;
			break;
		}
		unsigned cnt = field(m->pinctrl, 20, 6);
		if (cnt > 32)
			return bad(st, w, "PINCTRL.OUT_COUNT above 32");
		out_write(st, dst == 4, field(m->pinctrl, 0, 5), cnt, d);
		break;
	}
	case 1: m->x = d; break;
	case 2: m->y = d; break;
	case 3: break;
	case 5: m->pc = (uint8_t)(d & 31), st->jumped = 1; break;
	case 6: m->isr = d, m->isr_n = (uint8_t)n; break;
	default: st->has_next = 1, st->next = (uint16_t)d, st->no_delay = 1; break;   /* EXEC */
	}
	if (autopull && m->osr_n >= pull_thresh(m) && m->txn) {
		pull_now(m);
		st->ch |= PIO_CH_FIFO;
	}
	return PIO_DONE;
}

static int op_push_pull(struct step *st, uint16_t w)
{
	struct pio_sm *m = st->m;
	int ifx = w >> 6 & 1, block = w >> 5 & 1;
	if (w & 31)
		return bad(st, w, "PUSH/PULL with reserved bits set");
	if (!(w >> 7 & 1)) {   /* PUSH */
		if (ifx && m->isr_n < push_thresh(m))
			return PIO_DONE;
		if (m->rxn >= pio_rx_cap(m)) {
			st->c->fdebug |= 1u << st->n;   /* RXSTALL */
			if (block)
				return PIO_STALL;
		} else {
			rx_push(m, m->isr);
			st->ch |= PIO_CH_FIFO;
		}
		m->isr = 0;   /* a non-blocking PUSH to a full FIFO drops the word */
		m->isr_n = 0;
		return PIO_DONE;
	}
	/* PULL */
	if (m->shiftctrl >> SH_AUTOPULL & 1 && m->osr_n == 0)
		return PIO_DONE;   /* with autopull, a PULL of a full OSR does nothing */
	if (ifx && m->osr_n < pull_thresh(m))
		return PIO_DONE;
	if (!m->txn) {
		if (block) {
			st->c->fdebug |= 1u << (24 + st->n);   /* TXSTALL */
			return PIO_STALL;
		}
		m->osr = m->x;   /* a non-blocking PULL of an empty FIFO copies X */
		m->osr_n = 0;
		return PIO_DONE;
	}
	pull_now(m);
	st->ch |= PIO_CH_FIFO;
	return PIO_DONE;
}

static int op_mov(struct step *st, uint16_t w)
{
	struct pio_sm *m = st->m;
	unsigned dst = w >> 5 & 7, op = w >> 3 & 3, src = w & 7;
	uint32_t v = 0;
	if (src == 5) {   /* STATUS */
		unsigned lvl = field(m->execctrl, 4, 1) ? m->rxn : m->txn;
		v = lvl < field(m->execctrl, 0, 4) ? 0xFFFFFFFFu : 0;
	} else if (in_src(st, src, &v) != 0) {
		return bad(st, w, "MOV with the reserved source 4");
	}
	if (op == 1)
		v = ~v;
	else if (op == 2)
		v = bitrev(v);
	else if (op == 3)
		return bad(st, w, "MOV with the reserved operation 3");
	switch (dst) {
	case 0: {
		unsigned cnt = field(m->pinctrl, 20, 6);
		if (cnt > 32)
			return bad(st, w, "PINCTRL.OUT_COUNT above 32");
		out_write(st, 0, field(m->pinctrl, 0, 5), cnt, v);
		break;
	}
	case 1: m->x = v; break;
	case 2: m->y = v; break;
	case 3: return bad(st, w, "MOV to the reserved destination 3");
	case 4: st->has_next = 1, st->next = (uint16_t)v, st->no_delay = 1; break;   /* EXEC */
	case 5: m->pc = (uint8_t)(v & 31), st->jumped = 1; break;
	case 6: m->isr = v, m->isr_n = 0; break;
	default: m->osr = v, m->osr_n = 0; break;
	}
	return PIO_DONE;
}

static int op_irq(struct step *st, uint16_t w)
{
	struct pio_sm *m = st->m;
	unsigned idx = w & 31;
	if (w >> 7 & 1)
		return bad(st, w, "IRQ with the reserved bit 7 set");
	if (idx & 8)
		return bad(st, w, "an IRQ index with bit 3 set");
	uint8_t bit = (uint8_t)(1u << pio_irq_index(idx, st->n));
	if (w >> 6 & 1) {   /* clear; Wait has no effect */
		st->c->irq_clr |= bit;
		return PIO_DONE;
	}
	if (!m->irq_wait) {
		st->c->irq_set |= bit;
		if (!(w >> 5 & 1))
			return PIO_DONE;
		m->irq_wait = 1;
		return PIO_PROGRESS;
	}
	if (st->flags & bit)
		return PIO_STALL;
	m->irq_wait = 0;
	return PIO_DONE;
}

static int op_set(struct step *st, uint16_t w)
{
	struct pio_sm *m = st->m;
	unsigned d = w & 31;
	switch (w >> 5 & 7) {
	case 0:
	case 4: {
		unsigned cnt = field(m->pinctrl, 26, 3);
		if (cnt > 5)
			return bad(st, w, "PINCTRL.SET_COUNT above 5");
		out_write(st, (w >> 5 & 7) == 4, field(m->pinctrl, 5, 5), cnt, d);
		return PIO_DONE;
	}
	case 1: m->x = d; return PIO_DONE;
	case 2: m->y = d; return PIO_DONE;
	default: return bad(st, w, "SET to a reserved destination");
	}
}

/* One cycle of machine n that is not counting down a delay. */
static unsigned sm_step(struct pio_core *c, int n, uint32_t in, uint8_t flags)
{
	struct pio_sm *m = &c->sm[n];
	struct step st = {c, m, n, in, flags, 0, 0, 0, 0, 0};
	int from_mem = !m->has_exec;
	uint16_t w = from_mem ? c->imem[m->pc] : m->exec;
	unsigned scount = field(m->pinctrl, 29, 3);
	if (scount > 5) {
		m->result = (uint8_t)bad(&st, w, "PINCTRL.SIDESET_COUNT above 5");
		m->stalled = 1;
		return 0;
	}
	unsigned dbits = 5 - scount, fld = w >> 8 & 31, delay = fld & low_mask(dbits);
	if (!m->stalled && scount) {   /* side-set: on the instruction's first cycle, stalled or not */
		unsigned sv = fld >> dbits, en = m->execctrl >> EX_SIDE_EN & 1, npins = scount - en;
		if ((!en || sv >> npins & 1) && npins) {
			if (m->execctrl >> EX_SIDE_PINDIR & 1)
				write_pins(&m->s_dm, &m->s_dv, field(m->pinctrl, 10, 5), npins, sv);
			else
				write_pins(&m->s_pm, &m->s_pv, field(m->pinctrl, 10, 5), npins, sv);
		}
	}
	int r;
	switch (w >> 13) {
	case 0: r = op_jmp(&st, w); break;
	case 1: r = op_wait(&st, w); break;
	case 2: r = op_in(&st, w); break;
	case 3: r = op_out(&st, w); break;
	case 4: r = op_push_pull(&st, w); break;
	case 5: r = op_mov(&st, w); break;
	case 6: r = op_irq(&st, w); break;
	default: r = op_set(&st, w); break;
	}
	m->result = (uint8_t)r;
	if (r != PIO_DONE) {
		m->stalled = 1;
		return st.ch;
	}
	m->stalled = 0;
	m->executed++;
	if (from_mem && !st.jumped)
		m->pc = (uint8_t)wrap_next(m, m->pc);
	m->has_exec = (uint8_t)st.has_next;
	m->exec = st.next;
	m->delay = (uint8_t)(st.no_delay ? 0 : delay);
	return st.ch;
}

unsigned pio_core_cycle(struct pio_core *c, unsigned mask, uint32_t in)
{
	uint8_t flags = c->irq;
	unsigned ch = 0;
	c->irq_set = c->irq_clr = 0;
	for (int n = 0; n < PIO_NSM; n++) {
		struct pio_sm *m = &c->sm[n];
		m->w_pm = m->w_pv = m->w_dm = m->w_dv = 0;
		m->s_pm = m->s_pv = m->s_dm = m->s_dv = 0;
		if (!(mask >> n & 1))
			continue;
		if (m->delay) {
			m->delay--;
			continue;
		}
		ch |= sm_step(c, n, in, flags);
	}
	/* The pads: machine 0 first, so a higher machine wins a pin; within a
	 * machine its side-set wins over its OUT or SET (§5). */
	uint32_t out = c->padout, oe = c->padoe;
	for (int n = 0; n < PIO_NSM; n++) {
		struct pio_sm *m = &c->sm[n];
		if (c->en >> n & 1 && m->execctrl >> EX_STICKY & 1) {
			out = (out & ~m->st_pm) | (m->st_pv & m->st_pm);
			oe = (oe & ~m->st_dm) | (m->st_dv & m->st_dm);
		} else {
			out = (out & ~m->w_pm) | (m->w_pv & m->w_pm);
			oe = (oe & ~m->w_dm) | (m->w_dv & m->w_dm);
		}
		out = (out & ~m->s_pm) | (m->s_pv & m->s_pm);
		oe = (oe & ~m->s_dm) | (m->s_dv & m->s_dm);
	}
	if (out != c->padout || oe != c->padoe)
		ch |= PIO_CH_PINS;
	c->padout = out, c->padoe = oe;
	uint8_t irq = (uint8_t)((c->irq & ~c->irq_clr) | c->irq_set);   /* a raise wins over a clear */
	if (irq != c->irq)
		ch |= PIO_CH_IRQ;
	c->irq = irq;
	return ch;
}

/* ---- the text of an instruction ----------------------------------------------------- */

void pio_disasm(uint16_t w, uint32_t pinctrl, uint32_t execctrl, char *buf, size_t size)
{
	static const char *const conds[8] = {"", "!x, ", "x--, ", "!y, ", "y--, ", "x!=y, ", "pin, ", "!osre, "};
	static const char *const ins[8] = {"pins", "x", "y", "null", NULL, NULL, "isr", "osr"};
	static const char *const outs[8] = {"pins", "x", "y", "null", "pindirs", "pc", "isr", "exec"};
	static const char *const movd[8] = {"pins", "x", "y", NULL, "exec", "pc", "isr", "osr"};
	static const char *const movs[8] = {"pins", "x", "y", "null", NULL, "status", "isr", "osr"};
	static const char *const sets[8] = {"pins", "x", "y", NULL, "pindirs", NULL, NULL, NULL};
	static const char *const waits[4] = {"gpio", "pin", "irq", NULL};
	char t[48] = "";
	unsigned a = w >> 5 & 7, idx = w & 31;
	int ok = 1;
	switch (w >> 13) {
	case 0: snprintf(t, sizeof t, "jmp %s%u", conds[a], idx); break;
	case 1:
		if (!waits[a & 3] || ((a & 3) == 2 && idx & 8))
			ok = 0;
		else if ((a & 3) == 2)
			snprintf(t, sizeof t, "wait %u irq %u%s", a >> 2, idx & 7, idx & 0x10 ? " rel" : "");
		else
			snprintf(t, sizeof t, "wait %u %s %u", a >> 2, waits[a & 3], idx);
		break;
	case 2:
		if (!ins[a])
			ok = 0;
		else
			snprintf(t, sizeof t, "in %s, %u", ins[a], n32(idx));
		break;
	case 3: snprintf(t, sizeof t, "out %s, %u", outs[a], n32(idx)); break;
	case 4:
		if (idx)
			ok = 0;
		else if (a & 4)
			snprintf(t, sizeof t, "pull%s %s", a & 2 ? " ifempty" : "", a & 1 ? "block" : "noblock");
		else
			snprintf(t, sizeof t, "push%s %s", a & 2 ? " iffull" : "", a & 1 ? "block" : "noblock");
		break;
	case 5: {
		unsigned op = w >> 3 & 3, src = w & 7;
		if (!movd[a] || !movs[src] || op == 3)
			ok = 0;
		else if (a == 2 && op == 0 && src == 2)
			snprintf(t, sizeof t, "nop");
		else
			snprintf(t, sizeof t, "mov %s, %s%s", movd[a], op == 1 ? "~" : op == 2 ? "::" : "", movs[src]);
		break;
	}
	case 6:
		if (a & 4 || idx & 8)
			ok = 0;
		else
			snprintf(t, sizeof t, "irq %s %u%s", a & 2 ? "clear" : a & 1 ? "wait" : "nowait", idx & 7,
				 idx & 0x10 ? " rel" : "");
		break;
	default:
		if (!sets[a])
			ok = 0;
		else
			snprintf(t, sizeof t, "set %s, %u", sets[a], idx);
		break;
	}
	if (!ok) {
		snprintf(buf, size, ".word 0x%04x", (unsigned)w);
		return;
	}
	unsigned scount = field(pinctrl, 29, 3), en = execctrl >> EX_SIDE_EN & 1;
	if (scount > 5)
		scount = 5;
	unsigned dbits = 5 - scount, fld = w >> 8 & 31, delay = fld & low_mask(dbits), sv = fld >> dbits;
	char side[16] = "", dl[8] = "";
	if (scount && (!en || sv >> (scount - 1) & 1) && scount > en)
		snprintf(side, sizeof side, " side %u", sv & low_mask(scount - en));
	if (delay)
		snprintf(dl, sizeof dl, " [%u]", delay);
	snprintf(buf, size, "%s%s%s", t, side, dl);
}

/* ---- the model: the engine on the Cortex-M simulator -------------------------------- */

#define PIO_HIST 32               /* input changes kept for the synchroniser */
#define PIO_SYNC 2                /* its two flip-flops: clk_sys cycles of delay */

/* A machine's clock divider: tick j at clk_sys cycle c0 + floor(j d / 256). */
struct pdiv {
	uint64_t c0, j;           /* j: the last tick accounted for */
	uint32_t d;               /* INT.FRAC x 256 */
	uint8_t asleep;           /* stalled on something only an event can change */
};

struct pioblk {
	struct pio_core c;
	struct pdiv dv[PIO_NSM];
	int irq, dreq;            /* parameters: the first interrupt line (-1: none), DREQ number */
	uint32_t inte[2], intf[2], bypass;
	uint64_t hz, ta, ca;      /* clk_sys hz; its cycle ca was at time ta */
	uint64_t synced;          /* the time the block has run to */
	uint64_t poll;            /* stalled machines retry every tick up to this clk_sys cycle */
	struct { uint64_t t; uint32_t v; } hist[PIO_HIST];
	unsigned nh;
	uint8_t lines, used;
	uint32_t dreq_lv;
	cms_dreq_fn dreq_fn;
	void *dreq_ctx;
	uint64_t cycles;          /* cycles in which a machine executed */
};

static uint64_t cyc_time(const struct pioblk *b, uint64_t clock, uint64_t c)
{
	if (c <= b->ca)
		return b->ta;
	uint64_t n = c - b->ca;
	if (b->hz == clock)
		return b->ta + n;
	uint64_t t = simc_muldiv(n, clock, b->hz);
	return b->ta + (simc_muldiv(t, b->hz, clock) < n ? t + 1 : t);
}

/* The last clk_sys cycle at or before time t. */
static uint64_t cyc_at(const struct pioblk *b, uint64_t clock, uint64_t t)
{
	if (t <= b->ta)
		return b->ca;
	return b->ca + (b->hz == clock ? t - b->ta : simc_muldiv(t - b->ta, b->hz, clock));
}

static uint32_t div_of(uint32_t clkdiv)
{
	uint32_t i = clkdiv >> 16;
	return (i ? i : 65536u) << 8 | (clkdiv >> 8 & 0xFF);
}

static uint64_t tick_cycle(const struct pdiv *v, uint64_t j)
{
	return v->c0 + simc_muldiv(j, v->d, 256);
}

/* The last tick at or before clk_sys cycle c. */
static uint64_t tick_at(const struct pdiv *v, uint64_t c)
{
	return c < v->c0 ? 0 : ((c - v->c0 + 1) * 256 - 1) / v->d;
}

static uint64_t act(const struct pioblk *b, int n)
{
	return b->dv[n].j + b->c.sm[n].delay + 1;
}

static uint64_t now_cycle(struct cms_periph *p)
{
	struct pioblk *b = p->st;
	return cyc_at(b, cms_clock(p->s), cms_now(p->s));
}

/* clk_sys changed: the cycles from the last time the block ran to count
 * at the new rate. */
static void rebase(struct cms_periph *p)
{
	struct pioblk *b = p->st;
	uint64_t hz = cms_core_clock(p->s), clock = cms_clock(p->s);
	if (hz == b->hz)
		return;
	uint64_t c = cyc_at(b, clock, b->synced);
	b->ta = cyc_time(b, clock, c);
	b->ca = c;
	b->hz = hz;
}

/* Brings an enabled machine's delay up to clk_sys cycle c. */
static void sm_sync(struct pioblk *b, int n, uint64_t c)
{
	struct pdiv *v = &b->dv[n];
	uint64_t j = tick_at(v, c);
	if (!(b->c.en >> n & 1) || v->asleep || j <= v->j)
		return;
	uint64_t e = j - v->j, d = b->c.sm[n].delay;
	b->c.sm[n].delay = (uint8_t)(e < d ? d - e : 0);
	v->j = j;
}

static void wake(struct pioblk *b, uint64_t c)
{
	for (int n = 0; n < PIO_NSM; n++) {
		struct pdiv *v = &b->dv[n];
		if (!v->asleep)
			continue;
		v->asleep = 0;
		uint64_t j = tick_at(v, c);
		if (j > v->j)
			v->j = j;
	}
}

static uint32_t inputs_now(struct cms *s)
{
	struct cms_periph *bank = cms_find_periph(s, "iobank", 0);
	if (bank)
		return rp2_inputs(bank);
	uint32_t v = 0;
	for (int k = 0; k < CM_MAX_PINS && k < 32; k++)
		v |= (uint32_t)cms_pin_logic(s, k) << k;
	return v;
}

static void hist_reset(struct cms_periph *p, uint64_t t)
{
	struct pioblk *b = p->st;
	b->hist[0].t = t;
	b->hist[0].v = inputs_now(p->s);
	b->nh = 1;
}

/* The inputs may have changed at time t: keep them for the synchroniser,
 * and let the stalled machines look again until the change is through it. */
static void note_inputs(struct cms_periph *p, uint64_t t)
{
	struct pioblk *b = p->st;
	uint32_t v = inputs_now(p->s);
	unsigned k = b->nh;
	while (k && b->hist[k - 1].t > t)
		k--;
	if (k && b->hist[k - 1].t == t) {
		b->hist[k - 1].v = v;
	} else {
		if (b->nh == PIO_HIST) {
			memmove(&b->hist[0], &b->hist[1], (PIO_HIST - 1) * sizeof b->hist[0]);
			b->nh--;
			k = k ? k - 1 : 0;
		}
		memmove(&b->hist[k + 1], &b->hist[k], (b->nh - k) * sizeof b->hist[0]);
		b->hist[k].t = t, b->hist[k].v = v;
		b->nh++;
	}
	uint64_t c = cyc_at(b, cms_clock(p->s), t);
	if (c + PIO_SYNC + 1 > b->poll)
		b->poll = c + PIO_SYNC + 1;
	wake(b, c);
}

/* The inputs just before time t. */
static uint32_t hist_at(const struct pioblk *b, uint64_t t)
{
	for (unsigned k = b->nh; k > 0; k--)
		if (b->hist[k - 1].t < t)
			return b->hist[k - 1].v;
	return b->nh ? b->hist[0].v : 0;
}

/* What the machines see in clk_sys cycle c: each pin through the
 * synchroniser (two cycles late) unless INPUT_SYNC_BYPASS has it. */
static uint32_t inputs_at(struct cms_periph *p, uint64_t c)
{
	struct pioblk *b = p->st;
	uint64_t clock = cms_clock(p->s);
	uint32_t late = hist_at(b, cyc_time(b, clock, c >= PIO_SYNC ? c - PIO_SYNC : 0));
	uint32_t now = hist_at(b, cyc_time(b, clock, c));
	return (late & ~b->bypass) | (now & b->bypass);
}

/* The interrupt lines (IRQ0, IRQ1) and the DMA request lines. */
static void lines(struct cms_periph *p)
{
	struct pioblk *b = p->st;
	uint32_t intr = pio_core_intr(&b->c);
	for (int k = 0; k < 2; k++) {
		int lv = ((intr | b->intf[k]) & b->inte[k] & 0xFFF) != 0;
		if (b->irq >= 0 && lv != (b->lines >> k & 1))
			cms_irq_level(p->s, b->irq + k, lv);
		b->lines = (uint8_t)((b->lines & ~(1u << k)) | (unsigned)lv << k);
	}
	uint32_t d = pio_core_dreq(&b->c), ch = d ^ b->dreq_lv;
	b->dreq_lv = d;
	for (int k = 0; k < 8 && b->dreq_fn; k++)
		if (ch >> k & 1)
			b->dreq_fn(b->dreq_ctx, b->dreq + k, (int)(d >> k & 1));
}

static void check_bad(struct cms_periph *p)
{
	struct pioblk *b = p->st;
	if (!b->c.bad)
		return;
	cms_fail(p->s, "%s state machine %d: instruction 0x%04x has %s (docs/sim_pio.md §4)", p->cfg->name,
		 b->c.bad - 1, (unsigned)b->c.bad_word, b->c.bad_why);
	b->c.bad = 0;
}

/* One clk_sys cycle c, at time te, in which the machines of mask execute. */
static void cycle(struct cms_periph *p, uint64_t c, uint64_t te, unsigned mask)
{
	struct pioblk *b = p->st;
	for (int n = 0; n < PIO_NSM; n++)
		if (mask >> n & 1) {
			b->dv[n].j = act(b, n);
			b->c.sm[n].delay = 0;
		}
	b->synced = te;
	unsigned ch = pio_core_cycle(&b->c, mask, inputs_at(p, c));
	b->cycles++;
	check_bad(p);
	for (int n = 0; n < PIO_NSM; n++)
		if (mask >> n & 1 && b->c.sm[n].stalled && b->c.sm[n].result == PIO_STALL && c > b->poll)
			b->dv[n].asleep = 1;
	if (ch & PIO_CH_IRQ)
		wake(b, c);
	if (ch & (PIO_CH_IRQ | PIO_CH_FIFO))
		lines(p);
	if (ch & PIO_CH_PINS)
		rp2_pins_update(p->s);
}

/* The earliest next execution: its clk_sys cycle and the machines in it. */
static unsigned next_cycle(const struct pioblk *b, uint64_t *c)
{
	unsigned mask = 0;
	for (int n = 0; n < PIO_NSM; n++) {
		if (!(b->c.en >> n & 1) || b->dv[n].asleep)
			continue;
		uint64_t k = tick_cycle(&b->dv[n], act(b, n));
		if (!mask || k < *c)
			*c = k, mask = 1u << n;
		else if (k == *c)
			mask |= 1u << n;
	}
	return mask;
}

static uint64_t pio_next(struct cms_periph *p)
{
	struct pioblk *b = p->st;
	uint64_t c = 0;
	if (!b->c.en || !next_cycle(b, &c))
		return UINT64_MAX;
	uint64_t t = cyc_time(b, cms_clock(p->s), c);
	return t > b->synced ? t : b->synced + 1;
}

static void pio_advance(struct cms_periph *p, uint64_t t)
{
	struct pioblk *b = p->st;
	rebase(p);
	while (b->c.en) {
		uint64_t c = 0;
		unsigned mask = next_cycle(b, &c);
		if (!mask)
			break;
		uint64_t te = cyc_time(b, cms_clock(p->s), c);
		if (te > t || cms_stopped(p->s) != CMS_RUNNING)
			break;
		cycle(p, c, te < b->synced ? b->synced : te, mask);
	}
	if (t > b->synced)
		b->synced = t;
}

/* ---- the registers ------------------------------------------------------------------- */

static const char *const sm_regs[6] = {"CLKDIV", "EXECCTRL", "SHIFTCTRL", "ADDR", "INSTR", "PINCTRL"};

static uint32_t pio_off(const struct cms_periph *p, uint32_t o);

static const char *pio_reg(struct cms_periph *p, uint32_t off)
{
	static const char *const top[18] = {
		"CTRL", "FSTAT", "FDEBUG", "FLEVEL", "TXF0", "TXF1", "TXF2", "TXF3", "RXF0", "RXF1",
		"RXF2", "RXF3", "IRQ", "IRQ_FORCE", "INPUT_SYNC_BYPASS", "DBG_PADOUT", "DBG_PADOE",
		"DBG_CFGINFO",
	};
	static const char *const ints[7] = {"INTR", "IRQ0_INTE", "IRQ0_INTF", "IRQ0_INTS", "IRQ1_INTE",
					    "IRQ1_INTF", "IRQ1_INTS"};
	static char buf[24];
	off = pio_off(p, off & 0xFFC);
	if (off == 0x1000)
		return "GPIOBASE";
	if (off >= 0x2000)
		return NULL;
	if (off < 0x48)
		return top[off / 4];
	if (off < 0xC8) {
		snprintf(buf, sizeof buf, "INSTR_MEM%u", (unsigned)(off - 0x48) / 4);
		return buf;
	}
	if (off < 0x128) {
		snprintf(buf, sizeof buf, "SM%u_%s", (unsigned)(off - 0xC8) / 0x18,
			 sm_regs[(off - 0xC8) % 0x18 / 4]);
		return buf;
	}
	return off <= 0x140 ? ints[(off - 0x128) / 4] : NULL;
}

static int bad_access(struct cms_periph *p, uint32_t off, int write, const char *what)
{
	cms_fail(p->s, "%s %s at 0x%08" PRIx32 " (%s)%s", write ? "a store to" : "a load from", p->cfg->name,
		 p->cfg->base + off, pio_reg(p, off) ? pio_reg(p, off) : "?", what);
	return 0;
}

/* Brings the block to now before an access. */
static void pio_sync(struct cms_periph *p)
{
	struct pioblk *b = p->st;
	pio_advance(p, cms_now(p->s));
	uint64_t c = now_cycle(p);
	for (int n = 0; n < PIO_NSM; n++)
		sm_sync(b, n, c);
}

/* Layout 2, the RP2350's PIO version 1 (docs/sim_pio.md §11): the
 * PUTGET registers (0x128..0x164, not modelled) and GPIOBASE (0x168)
 * come before the interrupt registers, which move up by 0x44. The offset
 * in layout 1's terms; 0x1000 GPIOBASE, 0x2000 + o a register not modelled. */
static uint32_t pio_off(const struct cms_periph *p, uint32_t o)
{
	if (cms_param(p, "layout", 1) != 2 || o < 0x128)
		return o;
	if (o == 0x168)
		return 0x1000;
	if (o >= 0x16C && o <= 0x184)
		return o - 0x44;
	return 0x2000 + o;
}

static int pio_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct pioblk *b = p->st;
	uint32_t o = pio_off(p, off & 0xFFC);
	if (rp2_held(p, off & 0xFFC, 0))
		return 0;
	pio_sync(p);
	if (o >= 0x2000) {
		return bad_access(p, off & 0xFFC, 0, ": a register the simulator does not model");
	} else if (o == 0x1000) {
		*v = 0;   /* GPIOBASE: the pins from 0 */
	} else if (o == 0x00) {
		*v = b->c.en;
	} else if (o == 0x04) {
		*v = pio_core_fstat(&b->c);
	} else if (o == 0x08) {
		*v = b->c.fdebug;
	} else if (o == 0x0C) {
		*v = pio_core_flevel(&b->c);
	} else if (o >= 0x20 && o < 0x30) {
		pio_rx_pop(&b->c, (int)(o - 0x20) / 4, v);
		wake(b, now_cycle(p));
		lines(p);
	} else if (o == 0x30) {
		*v = b->c.irq;
	} else if (o == 0x38) {
		*v = b->bypass;
	} else if (o == 0x3C) {
		*v = b->c.padout;
	} else if (o == 0x40) {
		*v = b->c.padoe;
	} else if (o == 0x44) {
		*v = 32u << 16 | PIO_NSM << 8 | PIO_FIFO;   /* DBG_CFGINFO */
		if (cms_param(p, "layout", 1) == 2)
			*v |= 1u << 28;   /* VERSION 1 */
	} else if ((o >= 0x10 && o < 0x20) || o == 0x34 || (o >= 0x48 && o < 0xC8)) {
		return bad_access(p, o, 0, ": a write-only register");
	} else if (o >= 0xC8 && o < 0x128) {
		int n = (int)(o - 0xC8) / 0x18;
		struct pio_sm *m = &b->c.sm[n];
		switch ((o - 0xC8) % 0x18 / 4) {
		case 0: *v = m->clkdiv; break;
		case 1: *v = m->execctrl | (uint32_t)(m->has_exec && m->stalled) << EX_STALLED; break;
		case 2: *v = m->shiftctrl; break;
		case 3: *v = m->pc; break;
		case 4: *v = b->c.imem[m->pc]; break;
		default: *v = m->pinctrl; break;
		}
	} else if (o == 0x128) {
		*v = pio_core_intr(&b->c);
	} else if (o >= 0x12C && o <= 0x140) {
		int k = (int)(o - 0x12C) / 12, r = (int)(o - 0x12C) % 12 / 4;
		*v = r == 0 ? b->inte[k] : r == 1 ? b->intf[k] : (pio_core_intr(&b->c) | b->intf[k]) & b->inte[k];
	} else {
		return bad_access(p, o, 0, ": a register the simulator does not model");
	}
	if (size < 4)
		*v = (*v >> (8 * (off & 3))) & (size == 1 ? 0xFFu : 0xFFFFu);
	return 0;
}

/* CTRL: SM_RESTART, CLKDIV_RESTART, then SM_ENABLE. */
static void pio_ctrl(struct cms_periph *p, uint32_t en, uint32_t restart, uint32_t divrestart)
{
	struct pioblk *b = p->st;
	uint64_t c = now_cycle(p);
	for (int n = 0; n < PIO_NSM; n++) {
		struct pdiv *v = &b->dv[n];
		if (restart >> n & 1) {
			pio_sm_restart(&b->c, n);
			v->asleep = 0;
			v->j = tick_at(v, c);
		}
		if (divrestart >> n & 1) {
			v->c0 = c;
			v->j = 0;
		}
		if (en >> n & 1 && !(b->c.en >> n & 1)) {
			v->asleep = 0;
			v->j = tick_at(v, c);   /* the divider runs free; the ticks it gave meanwhile do not count */
		}
	}
	if (en && !b->c.en)
		hist_reset(p, cms_now(p->s));
	if (en)
		b->used = 1;
	b->c.en = (uint8_t)en;
	cms_exact(p, en != 0);   /* nothing running: the model costs the run nothing */
	b->poll = c + PIO_SYNC + 1;
}

static int pio_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct pioblk *b = p->st;
	if (size == 1)
		v = (v & 0xFF) * 0x01010101u;
	else if (size == 2)
		v = (v & 0xFFFF) * 0x00010001u;
	int w = (int)(off >> 12) & 3;
	uint32_t o = pio_off(p, off & 0xFFC);
	if (rp2_held(p, off & 0xFFC, 1))
		return 0;
	pio_sync(p);
	if (o >= 0x2000)
		return bad_access(p, off & 0xFFC, 1, ": a register the simulator does not model");
	if (o == 0x1000) {
		if (v & 0x10)
			return bad_access(p, off & 0xFFC, 1, ": the pins from 16 are not modelled");
		return 0;
	}
	/* the atomic aliases (docs/sim_rp2.md §2): the bits written become this */
	uint32_t old = 0;
	if (o == 0x00)
		old = b->c.en;
	else if (o == 0x38)
		old = b->bypass;
	else if (o >= 0xC8 && o < 0x128 && (o - 0xC8) % 0x18 / 4 != 4)
		pio_read(p, o, 4, &old);
	else if (o >= 0x12C && o <= 0x140)
		old = (o - 0x12C) % 12 == 0 ? b->inte[(o - 0x12C) / 12] : b->intf[(o - 0x12C) / 12];
	uint32_t val = w == 1 ? old ^ v : w == 2 ? old | v : w == 3 ? old & ~v : v;
	uint32_t act1 = w == 3 ? 0 : v;   /* the bits a write-1-to-act register sees written as 1 */
	uint64_t c = now_cycle(p);
	if (o == 0x00) {
		pio_ctrl(p, val & 15, act1 >> 4 & 15, act1 >> 8 & 15);
	} else if (o == 0x08) {
		b->c.fdebug &= ~(act1 & 0x0F0F0F0Fu);
	} else if (o >= 0x10 && o < 0x20) {
		pio_tx_push(&b->c, (int)(o - 0x10) / 4, val);
	} else if (o == 0x30) {
		b->c.irq &= (uint8_t)~act1;
	} else if (o == 0x34) {
		b->c.irq |= (uint8_t)act1;
	} else if (o == 0x38) {
		b->bypass = val;
	} else if (o >= 0x48 && o < 0xC8) {
		b->c.imem[(o - 0x48) / 4] = (uint16_t)val;
	} else if (o >= 0xC8 && o < 0x128) {
		int n = (int)(o - 0xC8) / 0x18;
		struct pio_sm *m = &b->c.sm[n];
		switch ((o - 0xC8) % 0x18 / 4) {
		case 0: {
			struct pdiv *dv = &b->dv[n];
			uint64_t j = tick_at(dv, c);
			dv->c0 = tick_cycle(dv, j);   /* the phase goes on from the last tick */
			dv->j = dv->j > j ? dv->j - j : 0;
			m->clkdiv = val & 0xFFFFFF00u;
			dv->d = div_of(m->clkdiv);
			break;
		}
		case 1: m->execctrl = val & 0x7FFFFF9Fu; break;
		case 2:
			if ((m->shiftctrl ^ val) >> SH_FJOIN_TX & 3)
				m->txn = m->rxn = m->txh = m->rxh = 0;   /* changing a join flushes both FIFOs */
			m->shiftctrl = val & 0xFFFF0000u;
			break;
		case 3: break;   /* ADDR: read-only */
		case 4:
			m->has_exec = 1;
			m->exec = (uint16_t)val;
			m->stalled = 0;
			m->irq_wait = 0;
			if (b->c.en >> n & 1) {
				m->delay = 0;   /* at the machine's next tick */
				b->dv[n].asleep = 0;
			} else {   /* a disabled machine executes it at once */
				m->delay = 0;
				unsigned ch = pio_core_cycle(&b->c, 1u << n, inputs_now(p->s));
				check_bad(p);
				if (ch & PIO_CH_PINS)
					rp2_pins_update(p->s);
			}
			break;
		default: m->pinctrl = val; break;
		}
	} else if (o == 0x12C || o == 0x130 || o == 0x138 || o == 0x13C) {
		uint32_t *r = (o - 0x12C) % 12 == 0 ? &b->inte[(o - 0x12C) / 12] : &b->intf[(o - 0x12C) / 12];
		*r = val & 0xFFF;
	} else if (!(o == 0x04 || o == 0x0C || (o >= 0x20 && o < 0x30) || o == 0x3C || o == 0x40 ||
		     o == 0x44 || o == 0x128 || o == 0x134 || o == 0x140)) {
		return bad_access(p, o, 1, ": a register the simulator does not model");
	}
	wake(b, c);
	lines(p);
	return 0;
}

/* ---- the rest of the interface -------------------------------------------------------- */

static int pio_init(struct cms_periph *p)
{
	struct pioblk *b = p->st;
	uint32_t irq = cms_param(p, "irq", 0xFFFFFFFFu);
	if (irq != 0xFFFFFFFFu && irq + 1 >= CM_MAX_IRQS) {
		error_plain("pio %s: irq is below %d", p->cfg->name, CM_MAX_IRQS - 1);
		return -1;
	}
	b->irq = irq == 0xFFFFFFFFu ? -1 : (int)irq;
	b->dreq = (int)cms_param(p, "dreq", 0);
	return 0;
}

static void pio_reset(struct cms_periph *p)
{
	struct pioblk *b = p->st;
	int irq = b->irq, dreq = b->dreq, used = b->used;
	cms_dreq_fn fn = b->dreq_fn;
	void *ctx = b->dreq_ctx;
	uint64_t cycles = b->cycles, ex[PIO_NSM];
	for (int n = 0; n < PIO_NSM; n++)
		ex[n] = b->c.sm[n].executed;
	if (b->lines && irq >= 0)
		for (int k = 0; k < 2; k++)
			cms_irq_level(p->s, irq + k, 0);
	memset(b, 0, sizeof *b);
	b->irq = irq, b->dreq = dreq, b->used = (uint8_t)used, b->dreq_fn = fn, b->dreq_ctx = ctx;
	b->cycles = cycles;
	pio_core_reset(&b->c);
	for (int n = 0; n < PIO_NSM; n++)
		b->c.sm[n].executed = ex[n];
	cms_exact(p, 0);
	b->hz = cms_core_clock(p->s);
	b->ta = b->synced = cms_now(p->s);
	for (int n = 0; n < PIO_NSM; n++)
		b->dv[n].d = div_of(PIO_CLKDIV_RESET);
	b->dreq_lv = pio_core_dreq(&b->c);
	if (b->dreq_fn)
		for (int k = 0; k < 8; k++)
			b->dreq_fn(b->dreq_ctx, b->dreq + k, (int)(b->dreq_lv >> k & 1));
}

static void pio_pin_changed(struct cms_periph *p, int pin, int level, uint64_t t)
{
	struct pioblk *b = p->st;
	(void)pin, (void)level;
	if (b->c.en)
		note_inputs(p, t);
}

static void pio_report(struct cms_periph *p, FILE *out)
{
	struct pioblk *b = p->st;
	if (!b->used)
		return;
	fprintf(out, "%-9s", p->cfg->name);
	const char *sep = " ";
	for (int n = 0; n < PIO_NSM; n++) {
		const struct pio_sm *m = &b->c.sm[n];
		if (!m->executed && !(b->c.en >> n & 1))
			continue;
		fprintf(out, "%ssm%d %" PRIu64 " instructions, pc %u%s%s", sep, n, m->executed, m->pc,
			b->c.en >> n & 1 ? "" : " (disabled)", m->stalled ? " (stalled)" : "");
		sep = "; ";
	}
	fprintf(out, "\n");
}

void rp2_pio_pads(struct cms_periph *pio, uint32_t *out, uint32_t *oe)
{
	struct pioblk *b = pio->st;
	*out = b->c.padout;
	*oe = b->c.padoe;
}

void rp2_pio_inputs(struct cms *s)
{
	for (int k = 0;; k++) {
		struct cms_periph *p = cms_find_periph(s, "pio", k);
		if (!p)
			break;
		if (((struct pioblk *)p->st)->c.en)
			note_inputs(p, cms_now(s));
	}
}

uint32_t cms_pio_dreq(struct cms_periph *pio)
{
	return pio_core_dreq(&((struct pioblk *)pio->st)->c);
}

void cms_pio_on_dreq(struct cms_periph *pio, cms_dreq_fn fn, void *ctx)
{
	struct pioblk *b = pio->st;
	b->dreq_fn = fn;
	b->dreq_ctx = ctx;
}

struct pio_core *cms_pio_core(struct cms_periph *pio)
{
	return &((struct pioblk *)pio->st)->c;
}

const struct cms_periph_ops cms_pio_ops = {
	.kind = "pio", .state = sizeof(struct pioblk), .init = pio_init, .reset = pio_reset,
	.read = pio_read, .write = pio_write, .next = pio_next, .advance = pio_advance,
	.pin_changed = pio_pin_changed, .report = pio_report, .reg_name = pio_reg,
};
