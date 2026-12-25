/* Two hardware masters on sim_cm_i2c's open-drain bus. Only the wire
 * sequencer is shared. The RP2 DesignWare block consumes DATA_CMD words
 * from a FIFO. Nordic TWIM consumes EasyDMA descriptors. Neither knows
 * anything about the devices attached by a script. */
#include "sim_dma.h"

#include <inttypes.h>
#include <string.h>

/* A byte starts with SCL low and ends just after the ninth falling
 * edge. The sequencer can wait there for the next command. */
enum phase {
	IDLE, START, START_LOW, RESTART, RESTART_HIGH, SETUP, RISE, FALL,
	STOP_LOW, STOP_HIGH, RELEASE, STOPPED
};

struct wire {
	uint64_t next, low, high, hold;
	enum phase phase;
	uint8_t sda, scl;             /* one pulls the pin low */
	uint8_t byte, bit, read, last, header, nack;
	uint32_t writes, reads, aborts, stops;
};

struct master {
	struct wire w;
	int irq;
	int (*input)(struct cms_periph *, int);
	void (*pins)(struct cms *);
	void (*done)(struct cms_periph *, int);   /* byte, stop or arbitration loss */
};

enum { BYTE_DONE, STOP_DONE, LOST };

static void after(struct cms_periph *p, enum phase phase, uint64_t dt)
{
	struct master *m = p->st;
	m->w.phase = phase;
	m->w.next = cms_now(p->s) + dt;
	cms_exact(p, phase != IDLE);
}

static void send_byte(struct cms_periph *p, uint8_t byte, int header, int read, int last)
{
	struct master *m = p->st;
	struct wire *w = &m->w;
	w->byte = byte;
	w->bit = w->nack = 0;
	w->header = (uint8_t)header;
	w->read = (uint8_t)read;
	w->last = (uint8_t)last;
	if (!header)
		after(p, SETUP, w->hold);
	else if (w->scl)
		after(p, RESTART, w->hold);
	else
		after(p, START, w->low);
}

static uint64_t master_next(struct cms_periph *p)
{
	struct wire *w = &((struct master *)p->st)->w;
	return w->phase == IDLE ? UINT64_MAX : w->next;
}

/* Let a target stretch SCL. Recheck it a low phase later. The HAL's
 * independent timer ends a transfer if it stays low. */
static int raise_scl(struct cms_periph *p)
{
	struct master *m = p->st;
	m->w.scl = 0;
	m->pins(p->s);
	if (m->input(p, 1))
		return 1;
	after(p, m->w.phase, m->w.low);
	return 0;
}

static void master_advance(struct cms_periph *p, uint64_t t)
{
	struct master *m = p->st;
	struct wire *w = &m->w;
	if (master_next(p) > t)
		return;
	switch (w->phase) {
	case IDLE: return;
	case RESTART:
		w->sda = 0;
		after(p, RESTART_HIGH, w->low - w->hold);
		break;
	case RESTART_HIGH:
		if (raise_scl(p))
			after(p, START, w->low);
		return;
	case START:
		if (!raise_scl(p))
			return;
		w->sda = 1;
		after(p, START_LOW, w->high);
		break;
	case START_LOW:
		w->scl = 1;
		after(p, SETUP, w->hold);
		break;
	case SETUP:
		if (w->bit == 8)
			w->sda = w->read && !w->last;  /* ACK all but the last read */
		else
			w->sda = !w->read && !(w->byte & (0x80u >> w->bit));
		after(p, RISE, w->low - w->hold);
		break;
	case RISE: {
		if (!raise_scl(p))
			return;
		int high = m->input(p, 0);
		if (w->bit == 8)
			w->nack = !w->read && high;
		else if (w->read)
			w->byte = (uint8_t)(w->byte << 1 | high);
		else if (!w->sda && !high) {
			w->aborts++;
			after(p, IDLE, 0);
			m->done(p, LOST);
			return;
		}
		after(p, FALL, w->high);
		return;
	}
	case FALL:
		w->scl = 1;
		if (++w->bit < 9) {
			after(p, SETUP, w->hold);
			break;
		}
		m->pins(p->s);
		if (w->nack)
			w->aborts++;
		else if (w->read)
			w->reads++;
		else if (!w->header)
			w->writes++;
		after(p, IDLE, 0);
		m->done(p, BYTE_DONE);
		return;
	case STOP_LOW:
		w->sda = 1;
		after(p, STOP_HIGH, w->low - w->hold);
		break;
	case STOP_HIGH:
		if (raise_scl(p))
			after(p, RELEASE, w->high);
		return;
	case RELEASE:
		w->sda = 0;
		after(p, STOPPED, w->low);
		break;
	case STOPPED:
		w->stops++;
		after(p, IDLE, 0);
		m->done(p, STOP_DONE);
		return;
	}
	m->pins(p->s);
}

static void master_report(struct cms_periph *p, FILE *out)
{
	const struct wire *w = &((struct master *)p->st)->w;
	if (w->stops || w->aborts || w->reads || w->writes || w->phase != IDLE)
		fprintf(out, "%-9s %" PRIu32 " bytes written, %" PRIu32 " read, %" PRIu32
			" stops, %" PRIu32 " aborts\n", p->cfg->name, w->writes, w->reads, w->stops, w->aborts);
}

/* ---- RP2 DesignWare I2C ------------------------------------------------- */
enum {
	CON = 0, TAR = 4, DATA_CMD = 0x10, HCNT = 0x1C, LCNT = 0x20, MASK = 0x30, RAW = 0x34,
	RX_TL = 0x38, TX_TL = 0x3C, CLR_INTR = 0x40, ENABLE = 0x6C, TXFLR = 0x74, RXFLR = 0x78,
	HOLD = 0x7C, SOURCE = 0x80, DMA_CR = 0x88, DMA_TX = 0x8C, DMA_RX = 0x90, ENABLED = 0x9C,
	SPKLEN = 0xA0, DEPTH = 16,
	CMD_READ = 0x100, CMD_STOP = 0x200, CMD_RESTART = 0x400,
	RX_FULL = 4, TX_EMPTY = 16, TX_ABRT = 64, STOP_DET = 512
};

struct dw {
	struct master m;
	int unit, dreq;
	cms_dreq_fn notify;
	void *ctx;
	uint32_t lines;
	uint32_t r[SPKLEN / 4 + 1];
	uint16_t tx[DEPTH];
	uint8_t rx[DEPTH];
	unsigned th, tn, rh, rn;
	int active, reading;
};

static int dw_input(struct cms_periph *p, int scl)
{
	return rp2_i2c_input(p->s, 2 * ((struct dw *)p->st)->unit + scl);
}

int cms_dw_pull(struct cms *s, int pin)
{
	struct cms_periph *p;
	for (int k = 0; (p = cms_find_periph(s, "dwi2c", k)) != NULL; k++) {
		struct dw *d = p->st;
		if (d->unit == (pin >> 1 & 1))
			return pin & 1 ? d->m.w.scl : d->m.w.sda;
	}
	return 0;
}

uint32_t cms_dw_dreq(struct cms_periph *p)
{
	return ((struct dw *)p->st)->lines;
}

void cms_dw_on_dreq(struct cms_periph *p, cms_dreq_fn fn, void *ctx)
{
	struct dw *d = p->st;
	d->notify = fn;
	d->ctx = ctx;
}

static void dw_lines(struct cms_periph *p)
{
	struct dw *d = p->st;
	uint32_t *r = d->r, lv = 0;
	r[RAW / 4] &= ~(uint32_t)(TX_EMPTY | RX_FULL);
	if ((r[ENABLE / 4] & 1) && !(r[RAW / 4] & TX_ABRT)) {
		if (d->tn <= r[TX_TL / 4])
			r[RAW / 4] |= TX_EMPTY;
		if (d->rn > r[RX_TL / 4])
			r[RAW / 4] |= RX_FULL;
		if ((r[DMA_CR / 4] & 2) && d->tn <= r[DMA_TX / 4] && d->tn < DEPTH)
			lv |= 1;
		if ((r[DMA_CR / 4] & 1) && d->rn > r[DMA_RX / 4])
			lv |= 2;
	}
	cms_irq_level(p->s, d->m.irq, (r[RAW / 4] & r[MASK / 4]) != 0);
	uint32_t changed = lv ^ d->lines;
	d->lines = lv;
	for (int k = 0; k < 2 && d->notify && d->dreq >= 0; k++)
		if ((changed >> k) & 1)
			d->notify(d->ctx, d->dreq + k, (int)(lv >> k & 1));
}

static void dw_run(struct cms_periph *p, int addressed)
{
	struct dw *d = p->st;
	if (!d->tn || d->m.w.phase != IDLE || d->r[SOURCE / 4])
		return;
	uint16_t cmd = d->tx[d->th];
	int read = !!(cmd & CMD_READ);
	if (!addressed && (!d->active || (cmd & CMD_RESTART) || read != d->reading)) {
		d->active = 1;
		d->reading = read;
		send_byte(p, (uint8_t)(d->r[TAR / 4] << 1 | (unsigned)read), 1, 0, 0);
	} else if (!read || d->rn < DEPTH) {
		send_byte(p, (uint8_t)cmd, 0, read, !!(cmd & CMD_STOP));
	}
}

static void dw_done(struct cms_periph *p, int event)
{
	struct dw *d = p->st;
	struct wire *w = &d->m.w;
	if (event == STOP_DONE || event == LOST) {
		d->active = 0;
		if (event == LOST)
			d->r[SOURCE / 4] = 1 << 12;
		else
			d->r[RAW / 4] |= STOP_DET;
		if (d->r[SOURCE / 4]) {
			d->r[RAW / 4] |= TX_ABRT;
			d->tn = d->rn = 0;
		} else {
			dw_run(p, 0);
		}
	} else if (w->nack) {
		/* TX_ABRT precedes the STOP. Resetting here truncates it. */
		d->r[SOURCE / 4] = w->header ? 1 : 8;
		d->r[RAW / 4] |= TX_ABRT;
		d->tn = d->rn = 0;
		after(p, STOP_LOW, w->hold);
	} else if (w->header) {
		dw_run(p, 1);
	} else {
		if (w->read)
			d->rx[(d->rh + d->rn++) % DEPTH] = w->byte;
		d->th = (d->th + 1) % DEPTH;
		d->tn--;
		if (w->last)
			after(p, STOP_LOW, w->hold);
		else
			dw_run(p, 0);
	}
	dw_lines(p);
}

static int dw_init(struct cms_periph *p)
{
	struct dw *d = p->st;
	uint32_t irq = cms_param(p, "irq", 0), unit = cms_param(p, "unit", 0);
	uint32_t dq = cms_param(p, "dreq", UINT32_MAX);
	if (irq >= CM_MAX_IRQS || unit > 1 || (dq != UINT32_MAX && dq >= 63)) {
		error_plain("dwi2c %s: irq below %d, unit 0 or 1 and dreq below 63", p->cfg->name, CM_MAX_IRQS);
		return -1;
	}
	d->unit = (int)unit;
	d->dreq = dq == UINT32_MAX ? -1 : (int)dq;
	d->m.irq = (int)irq;
	d->m.done = dw_done;
	d->m.input = dw_input;
	d->m.pins = rp2_pins_update;
	return 0;
}

static void dw_reset(struct cms_periph *p)
{
	struct dw *d = p->st;
	memset(d->r, 0, sizeof d->r);
	d->active = 0;
	d->th = d->tn = d->rh = d->rn = 0;
	d->m.w.sda = d->m.w.scl = 0;
	after(p, IDLE, 0);
	dw_lines(p);
}

static int dw_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct dw *d = p->st;
	if (rp2_held(p, off, 0))
		return 0;
	uint32_t o = off & 0xFFCu;
	switch (o) {
	case DATA_CMD:
		*v = 0;
		if (d->rn) {
			*v = d->rx[d->rh];
			d->rh = (d->rh + 1) % DEPTH;
			d->rn--;
			dw_run(p, 0);
			dw_lines(p);
		}
		break;
	case CLR_INTR:
		*v = d->r[RAW / 4];
		d->r[RAW / 4] = d->r[SOURCE / 4] = 0;
		dw_lines(p);
		break;
	case ENABLED: *v = d->r[ENABLE / 4] & 1; break;
	case TXFLR: *v = d->tn; break;
	case RXFLR: *v = d->rn; break;
	case CON: case TAR: case HCNT: case LCNT: case MASK: case RAW: case RX_TL: case TX_TL:
	case ENABLE: case HOLD: case SOURCE: case DMA_CR: case DMA_TX: case DMA_RX: case SPKLEN:
		*v = d->r[o / 4];
		break;
	default:
		cms_fail(p->s, "%s: unmodelled read at +0x%03x", p->cfg->name, o);
		return -1;
	}
	*v >>= 8 * (off & 3);
	if (size < 4)
		*v &= size == 1 ? 0xFF : 0xFFFF;
	return 0;
}

static int dw_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct dw *d = p->st;
	uint32_t *r = d->r;
	if (rp2_held(p, off, 1))
		return 0;
	if (size == 1)
		v = (v & 255) * 0x01010101u;
	if (size == 2)
		v = (v & 65535) * 0x10001u;
	uint32_t o = off & 0xFFCu;
	if (o <= SPKLEN) {
		uint32_t old = r[o / 4];
		switch (off >> 12 & 3) {
		case 1: v ^= old; break;
		case 2: v |= old; break;
		case 3: v = old & ~v; break;
		}
	}
	switch (o) {
	case DATA_CMD:
		if (!(r[ENABLE / 4] & 1) || d->tn == DEPTH || r[SOURCE / 4])
			break;
		d->tx[(d->th + d->tn++) % DEPTH] = (uint16_t)v;
		dw_run(p, 0);
		break;
	case ENABLE:
		if (v & 1) {
			struct wire *w = &d->m.w;
			uint64_t hz = cms_core_clock(p->s);
			if (!(r[CON / 4] & 1) || !hz || !r[HCNT / 4] || !r[LCNT / 4]) {
				cms_fail(p->s, "%s: configure a master and its SCL counts before enabling", p->cfg->name);
				return -1;
			}
			w->high = simc_muldiv(r[HCNT / 4] & 65535, cms_clock(p->s), hz);
			w->low = simc_muldiv(r[LCNT / 4] & 65535, cms_clock(p->s), hz);
			w->hold = simc_muldiv(r[HOLD / 4] & 65535, cms_clock(p->s), hz);
			if (!w->high || !w->low || w->hold >= w->low) {
				cms_fail(p->s, "%s: invalid SCL counts or SDA hold", p->cfg->name);
				return -1;
			}
		} else {
			d->tn = d->rn = d->active = 0;
			d->m.w.sda = d->m.w.scl = 0;
			after(p, IDLE, 0);
			rp2_pins_update(p->s);
		}
		r[o / 4] = v;
		break;
	case CON: case TAR: case HCNT: case LCNT: case MASK: case RX_TL: case TX_TL:
	case HOLD: case DMA_CR: case DMA_TX: case DMA_RX: case SPKLEN:
		r[o / 4] = v;
		break;
	default:
		cms_fail(p->s, "%s: unmodelled write at +0x%03x", p->cfg->name, o);
		return -1;
	}
	dw_lines(p);
	return 0;
}

const struct cms_periph_ops cms_dwi2c_ops = {
	.kind = "dwi2c", .state = sizeof(struct dw), .init = dw_init, .reset = dw_reset,
	.read = dw_read, .write = dw_write, .next = master_next, .advance = master_advance, .report = master_report,
};

/* ---- nRF52840 TWIM0 ----------------------------------------------------- */
enum {
	STARTRX = 0, STARTTX = 8, TASK_STOP = 0x14, EV_STOPPED = 0x104, EV_ERROR = 0x124,
	SHORTS = 0x200, INTENSET = 0x304, INTENCLR = 0x308, ERRORSRC = 0x4C4, TW_ENABLE = 0x500,
	SCL = 0x508, SDA = 0x50C, FREQ = 0x524, RX_PTR = 0x534, RX_MAX = 0x538, RX_AMOUNT = 0x53C,
	TX_PTR = 0x544, TX_MAX = 0x548, TX_AMOUNT = 0x54C, ADDRESS = 0x588,
	LASTTX_STARTRX = 1 << 7, LASTTX_STOP = 1 << 9, LASTRX_STOP = 1 << 12
};

struct twim {
	struct master m;
	uint32_t r[ADDRESS / 4 + 1];
	int rx;
};

static int twim_input(struct cms_periph *p, int scl)
{
	struct twim *d = p->st;
	uint32_t pin = d->r[(scl ? SCL : SDA) / 4];
	return pin >= 48 || cms_pin_level(p->s, (int)pin) != SIMC_LOW;
}

int cms_twim_pull(struct cms *s, int pin)
{
	struct cms_periph *p = cms_find_periph(s, "nrftwim", 0);
	if (!p)
		return 0;
	struct twim *d = p->st;
	return (d->r[SDA / 4] == (uint32_t)pin && d->m.w.sda) ||
	       (d->r[SCL / 4] == (uint32_t)pin && d->m.w.scl);
}

static void twim_irq(struct cms_periph *p)
{
	struct twim *d = p->st;
	uint32_t ev = d->r[EV_STOPPED / 4] << 1 | d->r[EV_ERROR / 4] << 9;
	cms_irq_level(p->s, d->m.irq, (ev & d->r[INTENSET / 4]) != 0);
}

static void twim_start(struct cms_periph *p, int rx)
{
	struct twim *d = p->st;
	uint32_t *r = d->r;
	if (r[TW_ENABLE / 4] != 6 || r[FREQ / 4] != 0x01980000 || r[SCL / 4] >= 48 || r[SDA / 4] >= 48) {
		cms_fail(p->s, "TWIM0: configure PSEL, FREQUENCY (100 kHz) and ENABLE before starting");
		return;
	}
	d->m.w.high = d->m.w.low = cms_clock(p->s) / 200000;
	d->m.w.hold = d->m.w.low / 8;
	d->rx = rx;
	r[(rx ? RX_AMOUNT : TX_AMOUNT) / 4] = 0;
	send_byte(p, (uint8_t)(r[ADDRESS / 4] << 1 | (unsigned)rx), 1, 0, 0);
}

/* EasyDMA accesses go through the same memory bus as the RP2 DMA. */
static int twim_byte(struct cms_periph *p, uint32_t base, uint32_t i, int write, uint32_t *v)
{
	char why[128];
	uint32_t addr = base + i;
	if (base < 0x20000000 || addr >= 0x20040000 || addr < base) {
		cms_fail(p->s, "TWIM0: EasyDMA address 0x%08" PRIx32 " outside RAM", addr);
		return -1;
	}
	if (cms_bus_access(p->s, write, addr, 1, v, why, sizeof why)) {
		cms_fail(p->s, "TWIM0: EasyDMA %s", why);
		return -1;
	}
	return 0;
}

static void twim_done(struct cms_periph *p, int event)
{
	struct twim *d = p->st;
	struct wire *w = &d->m.w;
	uint32_t *r = d->r;
	if (event == STOP_DONE) {
		r[EV_STOPPED / 4] = 1;
		twim_irq(p);
		return;
	}
	if (event == LOST || w->nack) {
		/* No ARB_LOST bit on this single-master peripheral. */
		r[ERRORSRC / 4] |= event == LOST ? 1u : w->header ? 2u : 4u;
		r[EV_ERROR / 4] = 1;
		twim_irq(p);
		return;   /* wait for TASKS_STOP */
	}
	uint32_t *amount = &r[(d->rx ? RX_AMOUNT : TX_AMOUNT) / 4];
	uint32_t len = r[(d->rx ? RX_MAX : TX_MAX) / 4], v = w->byte;
	if (!w->header) {
		if (d->rx && twim_byte(p, r[RX_PTR / 4], *amount, 1, &v))
			return;
		(*amount)++;
	}
	if (*amount < len) {
		if (!d->rx && twim_byte(p, r[TX_PTR / 4], *amount, 0, &v))
			return;
		send_byte(p, (uint8_t)v, 0, d->rx, *amount + 1 == len);
	} else if (!d->rx && (r[SHORTS / 4] & LASTTX_STARTRX)) {
		twim_start(p, 1);
	} else if (r[SHORTS / 4] & (d->rx ? LASTRX_STOP : LASTTX_STOP)) {
		after(p, STOP_LOW, w->hold);
	}
}

static int twim_init(struct cms_periph *p)
{
	struct twim *d = p->st;
	uint32_t irq = cms_param(p, "irq", 3);
	if (irq >= CM_MAX_IRQS || cms_clock(p->s) < 200000) {
		error_plain("nrftwim: irq below %d and clock at least 200 kHz", CM_MAX_IRQS);
		return -1;
	}
	d->m.irq = (int)irq;
	d->m.input = twim_input;
	d->m.pins = cms_nrf_pins;
	d->m.done = twim_done;
	return 0;
}

static void twim_reset(struct cms_periph *p)
{
	struct twim *d = p->st;
	memset(d->r, 0, sizeof d->r);
	d->r[SDA / 4] = d->r[SCL / 4] = UINT32_MAX;
	d->m.w.sda = d->m.w.scl = 0;
	after(p, IDLE, 0);
	twim_irq(p);
}

static int twim_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct twim *d = p->st;
	if (size != 4)
		return -1;
	switch (off) {
	case INTENCLR: off = INTENSET; break;
	case EV_STOPPED: case EV_ERROR: case SHORTS: case INTENSET: case ERRORSRC: case TW_ENABLE:
	case SDA: case SCL: case FREQ: case RX_PTR: case RX_MAX: case RX_AMOUNT:
	case TX_PTR: case TX_MAX: case TX_AMOUNT: case ADDRESS:
		break;
	default:
		cms_fail(p->s, "TWIM0: unmodelled read at +0x%03x", off);
		return -1;
	}
	*v = d->r[off / 4];
	return 0;
}

static int twim_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct twim *d = p->st;
	uint32_t *r = d->r;
	if (size != 4)
		return -1;
	switch (off) {
	case STARTRX: case STARTTX:
		if (v & 1)
			twim_start(p, off == STARTRX);
		break;
	case TASK_STOP:
		if (v & 1)
			after(p, STOP_LOW, d->m.w.hold);
		break;
	case INTENSET: r[INTENSET / 4] |= v; break;
	case INTENCLR: r[INTENSET / 4] &= ~v; break;
	case ERRORSRC: r[ERRORSRC / 4] &= ~v; break;
	case TW_ENABLE:
		if (v == 0) {
			d->m.w.sda = d->m.w.scl = 0;
			after(p, IDLE, 0);
			cms_nrf_pins(p->s);
		}
		r[off / 4] = v;
		break;
	case EV_STOPPED: case EV_ERROR: case SHORTS: case SDA: case SCL: case FREQ:
	case RX_PTR: case RX_MAX: case TX_PTR: case TX_MAX: case ADDRESS:
		r[off / 4] = v;
		break;
	default:
		cms_fail(p->s, "TWIM0: unmodelled write at +0x%03x", off);
		return -1;
	}
	twim_irq(p);
	return 0;
}

const struct cms_periph_ops cms_nrftwim_ops = {
	.kind = "nrftwim", .state = sizeof(struct twim), .init = twim_init, .reset = twim_reset,
	.read = twim_read, .write = twim_write, .next = master_next, .advance = master_advance, .report = master_report,
};
