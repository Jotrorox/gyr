/* sim_nrf.c: the nRF52 family's peripheral models on the Cortex-M
 * simulator's peripheral interface (docs/targets.md): CLOCK and POWER
 * (one window, `nrfpower`), the NVMC (its cache configuration), TIMER
 * (`nrftimer`), the UART without EasyDMA (`nrfuart`), the GPIO ports
 * (`nrfgpio`) and the pin events (`nrfgpiote`). A manifest names them by kind in BLOCKS (docs/manifest.md
 * §16); nothing here names a part. The registers follow the nRF52840
 * Product Specification v1.7: a task is started by writing 1 to its
 * register, an event register reads 1 once its event happened until 0 is
 * written to it, and INTENSET and INTENCLR enable an event's interrupt by
 * the bit of its offset ((off - 0x100) / 4, §3.7). Every register a model
 * does not implement is a simulator error naming it, never a silent zero. */

#include "sim_cm.h"

#include <inttypes.h>
#include <string.h>

/* ---- what the models share ------------------------------------------------- */

static uint64_t now(const struct cms_periph *p)
{
	return cms_now(p->s);
}

static int unmodelled(struct cms_periph *p, uint32_t off, int write)
{
	cms_fail(p->s, "%s %s at 0x%08" PRIx32 ": a register the simulator does not model",
		 write ? "a store to" : "a load from", p->cfg->name, p->cfg->base + off);
	return 0;
}

/* The bus is 32 bits wide; a narrower access reads its lanes of the word
 * and writes the word (the peripherals take words only, §3.7). */
static uint32_t lane(uint32_t word, uint32_t off, unsigned size)
{
	if (size == 4)
		return word;
	return (word >> (8 * (off & 3))) & (size == 1 ? 0xFFu : 0xFFFFu);
}

/* The events of a block and their interrupt: bit k is the event at 0x100
 * + 4k; the interrupt's line is high while an enabled event is set. */
struct events {
	uint32_t ev, inten;
	int irq;
};

static void ev_line(struct cms_periph *p, struct events *e)
{
	if (e->irq >= 0)
		cms_irq_level(p->s, e->irq, (e->ev & e->inten) != 0);
}

static void ev_set(struct cms_periph *p, struct events *e, int k)
{
	e->ev |= 1u << k;
	ev_line(p, e);
}

static int ev_init(struct cms_periph *p, struct events *e)
{
	uint32_t irq = cms_param(p, "irq", UINT32_MAX);
	if (irq != UINT32_MAX && irq >= CM_MAX_IRQS) {
		error_plain("%s %s: irq %u is not below %d", p->cfg->kind, p->cfg->name, irq, CM_MAX_IRQS);
		return -1;
	}
	e->irq = irq == UINT32_MAX ? -1 : (int)irq;
	return 0;
}

/* An access to the event registers or INTEN, INTENSET, INTENCLR: 1 when it
 * was one. */
static int ev_read(struct events *e, uint32_t off, uint32_t *v)
{
	if (off >= 0x100 && off < 0x180) {
		*v = e->ev >> ((off - 0x100) / 4) & 1;
		return 1;
	}
	if (off == 0x300 || off == 0x304 || off == 0x308) {
		*v = e->inten;
		return 1;
	}
	return 0;
}

static int ev_write(struct cms_periph *p, struct events *e, uint32_t off, uint32_t v)
{
	if (off >= 0x100 && off < 0x180) {
		uint32_t bit = 1u << ((off - 0x100) / 4);
		e->ev = v & 1 ? e->ev | bit : e->ev & ~bit;
	} else if (off == 0x300) {
		e->inten = v;
	} else if (off == 0x304) {
		e->inten |= v;
	} else if (off == 0x308) {
		e->inten &= ~v;
	} else {
		return 0;
	}
	ev_line(p, e);
	return 1;
}

/* ---- the pins ------------------------------------------------------------------ */

/* A PSEL register's pin (PIN 4:0, PORT 5, CONNECT 31 clear: connected), as
 * the simulator numbers pins (port × 32 + pin), or -1. */
static int psel_pin(uint32_t v)
{
	if (v >> 31)
		return -1;
	return (int)(v & 0x3F);
}

struct nrfgpio {
	uint32_t out, cnf[32];
	uint32_t latch, met;   /* LATCH; the pins that meet their SENSE */
	int ldetect, detect;   /* DETECTMODE; the DETECT signal to GPIOTE */
	int port, pins;
};

struct nrfuart;
static int uart_tx_drive(struct cms_periph *p, int pin);
static void gpio_sense(struct cms_periph *p, uint32_t clear);
static void gpiote_levels(struct cms *s);

/* What a peripheral's input reads on pin: its level, or where nothing
 * drives it the pull of its PIN_CNF (3 up: 1; down or none: 0). */
static int nrf_input(struct cms *s, int pin)
{
	int lv = cms_pin_level(s, pin);
	if (lv != SIMC_Z || pin < 0)
		return lv == SIMC_HIGH;
	struct cms_periph *g;
	for (int n = 0; (g = cms_find_periph(s, "nrfgpio", n)) != NULL; n++) {
		const struct nrfgpio *st = g->st;
		if (pin >= st->port * 32 && pin < st->port * 32 + st->pins)
			return ((st->cnf[pin - st->port * 32] >> 2) & 3) == 3;
	}
	return 0;
}

/* What drives each pin: a GPIO port's output where the pin's direction is
 * output, the UART's line in its place where the pin is the UART's TXD
 * (the UART takes the pin's value, the GPIO keeps its direction: the
 * Product Specification §6.33.2, "the TXD pin must be configured as an
 * output"), and TWIM0's open-drain lines. Called after every change of any
 * of them. */
void cms_nrf_pins(struct cms *s)
{
	struct cms_periph *g;
	for (int n = 0; (g = cms_find_periph(s, "nrfgpio", n)) != NULL; n++) {
		struct nrfgpio *st = g->st;
		for (int b = 0; b < st->pins; b++) {
			int pin = st->port * 32 + b, lv = SIMC_Z;
			struct cms_periph *u;
			if (st->cnf[b] & 1) {
				lv = st->out >> b & 1 ? SIMC_HIGH : SIMC_LOW;
				for (int k = 0; (u = cms_find_periph(s, "nrfuart", k)) != NULL; k++) {
					int d = uart_tx_drive(u, pin);
					if (d >= 0)
						lv = d;
				}
			}
			if (((st->cnf[b] >> 8) & 7) == 6 && cms_twim_pull(s, pin))
				lv = SIMC_LOW;   /* S0D1 */
			cms_pin_drive(s, pin, lv);
		}
	}
}

/* ---- GPIO ---------------------------------------------------------------------------- */

/* A port's registers from its OUT at 0x504 of the port's window, here
 * 0x004 of the block (the manifest's P0 at 0x50000500): OUT, OUTSET,
 * OUTCLR, IN, DIR, DIRSET, DIRCLR, LATCH, DETECTMODE, and PIN_CNF[n] at
 * 0x200 + 4n. DIR is the PIN_CNF registers' DIR bits (§6.9.2). */
static int gpio_init(struct cms_periph *p)
{
	struct nrfgpio *g = p->st;
	uint32_t port = cms_param(p, "port", 0), pins = cms_param(p, "pins", 32);
	if (port > 1 || pins < 1 || pins > 32 || port * 32 + pins > CM_MAX_PINS) {
		error_plain("nrfgpio %s: port 0 or 1 and 1 to 32 pins, below CM_MAX_PINS = %d in all",
			    p->cfg->name, CM_MAX_PINS);
		return -1;
	}
	g->port = (int)port, g->pins = (int)pins;
	return 0;
}

static void gpio_reset(struct cms_periph *p)
{
	struct nrfgpio *g = p->st;
	g->out = 0;
	g->latch = g->met = 0, g->ldetect = g->detect = 0;
	for (int k = 0; k < 32; k++)
		g->cnf[k] = 2;   /* input, its buffer disconnected */
	cms_nrf_pins(p->s);
}

static uint32_t gpio_dir(const struct nrfgpio *g)
{
	uint32_t d = 0;
	for (int k = 0; k < 32; k++)
		d |= (g->cnf[k] & 1) << k;
	return d;
}

/* IN: a pin's level where its input buffer is connected (PIN_CNF.INPUT
 * 0), the pull's where nothing drives it (PULL 1 down, 3 up), else 0. */
static uint32_t gpio_in(struct cms_periph *p)
{
	struct nrfgpio *g = p->st;
	uint32_t v = 0;
	for (int b = 0; b < g->pins; b++) {
		uint32_t c = g->cnf[b];
		if (c & 2)
			continue;
		v |= (uint32_t)nrf_input(p->s, g->port * 32 + b) << b;
	}
	return v;
}

/* SENSE (PIN_CNF 17:16, 2 high, 3 low, through the pin's input buffer) and
 * the port's DETECT signal (§6.9.1). A pin that comes to meet its SENSE
 * sets its LATCH bit, which only a store clears, and not while the pin
 * still meets it. DETECT is the pins' or, or with DETECTMODE 1 LATCH's; its
 * rising edge is GPIOTE's PORT event, and so is a clear (the bits `clear`)
 * that leaves a bit of LATCH set. */
static void gpio_sense(struct cms_periph *p, uint32_t clear)
{
	struct nrfgpio *g = p->st;
	uint32_t in = gpio_in(p), met = 0;
	for (int b = 0; b < g->pins; b++) {
		uint32_t c = g->cnf[b], sense = c >> 16 & 3;
		if (!(c & 2) && sense >= 2 && (in >> b & 1) == (sense == 2))
			met |= 1u << b;
	}
	g->latch = (g->latch & ~clear) | (met & ~g->met) | (met & clear);
	g->met = met;
	int detect = g->ldetect ? g->latch != 0 : met != 0;
	int edge = detect && (!g->detect || (g->ldetect && clear));
	g->detect = detect;
	struct cms_periph *e = edge ? cms_find_periph(p->s, "nrfgpiote", 0) : NULL;
	if (e)
		ev_set(e, e->st, 31);   /* EVENTS_PORT; struct events comes first */
}

/* What the levels of the pins do inside the part: each port's SENSE and
 * GPIOTE's channels. */
static void nrf_levels(struct cms *s)
{
	struct cms_periph *g;
	for (int n = 0; (g = cms_find_periph(s, "nrfgpio", n)) != NULL; n++)
		gpio_sense(g, 0);
	gpiote_levels(s);
}

static void gpio_pin_changed(struct cms_periph *p, int pin, int level, uint64_t t)
{
	const struct nrfgpio *g = p->st;
	(void)level, (void)t;
	if (pin >= g->port * 32 && pin < g->port * 32 + g->pins)
		gpio_sense(p, 0);
}

static int gpio_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct nrfgpio *g = p->st;
	uint32_t o = off & ~3u;
	if (o >= 0x200 && o < 0x280) {
		*v = lane(g->cnf[(o - 0x200) / 4], off, size);
		return 0;
	}
	switch (o) {
	case 0x004: case 0x008: case 0x00C: *v = g->out; break;
	case 0x010: *v = gpio_in(p); break;
	case 0x014: case 0x018: case 0x01C: *v = gpio_dir(g); break;
	case 0x020: *v = g->latch; break;
	case 0x024: *v = (uint32_t)g->ldetect; break;
	default: return unmodelled(p, o, 0);
	}
	*v = lane(*v, off, size);
	return 0;
}

static void gpio_set_dir(struct nrfgpio *g, uint32_t mask, int out)
{
	for (int k = 0; k < 32; k++)
		if (mask >> k & 1)
			g->cnf[k] = out ? g->cnf[k] | 1 : g->cnf[k] & ~1u;
}

static int gpio_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct nrfgpio *g = p->st;
	(void)size;
	off &= ~3u;
	uint32_t valid = g->pins == 32 ? 0xFFFFFFFFu : (1u << g->pins) - 1;
	if (off >= 0x200 && off < 0x280) {
		uint32_t k = (off - 0x200) / 4;
		if (!(valid >> k & 1))
			return unmodelled(p, off, 1);
		if ((v >> 16 & 3) == 1)
			cms_fail(p->s, "%s_PIN_CNF%u: SENSE 1 (0x%08" PRIx32 ") is reserved: 0 is off, 2 high, "
				 "3 low", p->cfg->name, k, v);
		g->cnf[k] = v & 0x3070F;
		cms_nrf_pins(p->s);
		nrf_levels(p->s);   /* the pull, the buffer or SENSE */
		return 0;
	}
	switch (off) {
	case 0x004: g->out = v & valid; break;
	case 0x008: g->out |= v & valid; break;
	case 0x00C: g->out &= ~v; break;
	case 0x014: gpio_set_dir(g, valid, 0); gpio_set_dir(g, v & valid, 1); break;
	case 0x018: gpio_set_dir(g, v & valid, 1); break;
	case 0x01C: gpio_set_dir(g, v & valid, 0); break;
	case 0x010: break;   /* IN: read-only */
	case 0x020: gpio_sense(p, v & valid); break;
	case 0x024: g->ldetect = v & 1; gpio_sense(p, 0); break;
	default: return unmodelled(p, off, 1);
	}
	cms_nrf_pins(p->s);
	return 0;
}

static const char *gpio_reg(struct cms_periph *p, uint32_t off)
{
	static const char *const names[] = {NULL, "OUT", "OUTSET", "OUTCLR", "IN", "DIR", "DIRSET",
					    "DIRCLR", "LATCH", "DETECTMODE"};
	static char buf[16];
	(void)p;
	if (off >= 0x200 && off < 0x280) {
		snprintf(buf, sizeof buf, "PIN_CNF%u", (unsigned)(off - 0x200) / 4);
		return buf;
	}
	return off >= 4 && off <= 0x24 && !(off & 3) ? names[off / 4] : NULL;
}

/* ---- GPIOTE ---------------------------------------------------------------------------- */

/* GPIOTE's eight channels in event mode (§6.10): CONFIG[n]'s pin (PSEL
 * 12:8, PORT 13) changing in the direction POLARITY says (1 low to high, 2
 * high to low, 3 either) raises EVENTS_IN[n]; EVENTS_PORT is the GPIO
 * ports' (gpio_sense). Task mode is not modelled, and one pin on two
 * channels is refused ("may result in unpredictable behavior"). */
enum { TE_CH = 8 };

struct nrfgpiote {
	struct events e;   /* first: gpio_sense raises EVENTS_PORT through it */
	uint32_t config[TE_CH];
	uint8_t level[TE_CH];
	uint32_t edges;
};

static int te_pin(uint32_t config)
{
	return (int)(config >> 8 & 0x3F);
}

static int gpiote_init(struct cms_periph *p)
{
	return ev_init(p, p->st);
}

static void gpiote_reset(struct cms_periph *p)
{
	struct nrfgpiote *g = p->st;
	int irq = g->e.irq;
	uint32_t edges = g->edges;
	memset(g, 0, sizeof *g);
	g->e.irq = irq, g->edges = edges;
	ev_line(p, &g->e);
}

static void gpiote_level(struct cms_periph *p, int k)
{
	struct nrfgpiote *g = p->st;
	uint32_t c = g->config[k];
	if ((c & 3) != 1)
		return;
	int lv = nrf_input(p->s, te_pin(c));
	if (lv != g->level[k] && (c >> 16 & (lv ? 1 : 2))) {
		g->edges++;
		ev_set(p, &g->e, k);
	}
	g->level[k] = (uint8_t)lv;
}

static void gpiote_levels(struct cms *s)
{
	struct cms_periph *p = cms_find_periph(s, "nrfgpiote", 0);
	for (int k = 0; p && k < TE_CH; k++)
		gpiote_level(p, k);
}

static void gpiote_pin_changed(struct cms_periph *p, int pin, int level, uint64_t t)
{
	const struct nrfgpiote *g = p->st;
	(void)level, (void)t;
	for (int k = 0; k < TE_CH; k++)
		if (te_pin(g->config[k]) == pin)
			gpiote_level(p, k);
}

static int gpiote_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct nrfgpiote *g = p->st;
	uint32_t o = off & ~3u;
	if (!ev_read(&g->e, o, v)) {
		if (o < 0x510 || o >= 0x510 + 4 * TE_CH)
			return unmodelled(p, o, 0);
		*v = g->config[(o - 0x510) / 4];
	}
	*v = lane(*v, off, size);
	return 0;
}

static int gpiote_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct nrfgpiote *g = p->st;
	(void)size;
	off &= ~3u;
	if (ev_write(p, &g->e, off, v))
		return 0;
	if (off < 0x510 || off >= 0x510 + 4 * TE_CH)
		return unmodelled(p, off, 1);
	int k = (int)(off - 0x510) / 4;
	if ((v & 3) > 1)
		cms_fail(p->s, "%s_CONFIG%d: MODE %" PRIu32 " is not modelled: 0 is off, 1 an event",
			 p->cfg->name, k, v & 3);
	for (int j = 0; j < TE_CH; j++)
		if (j != k && (v & 3) && (g->config[j] & 3) && te_pin(v) == te_pin(g->config[j]))
			cms_fail(p->s, "%s_CONFIG%d: its pin is channel %d's already; a pin takes one channel",
				 p->cfg->name, k, j);
	g->config[k] = v & 0x00133F03;
	if (v & 3)
		g->level[k] = (uint8_t)nrf_input(p->s, te_pin(v));
	return 0;
}

static void gpiote_report(struct cms_periph *p, FILE *out)
{
	const struct nrfgpiote *g = p->st;
	if (g->edges)
		fprintf(out, "gpiote    %" PRIu32 " edge%s\n", g->edges, g->edges == 1 ? "" : "s");
}

static const char *gpiote_reg(struct cms_periph *p, uint32_t off)
{
	static char buf[16];
	(void)p;
	if (off >= 0x100 && off < 0x100 + 4 * TE_CH)
		snprintf(buf, sizeof buf, "EVENTS_IN%u", (unsigned)(off - 0x100) / 4);
	else if (off >= 0x510 && off < 0x510 + 4 * TE_CH)
		snprintf(buf, sizeof buf, "CONFIG%u", (unsigned)(off - 0x510) / 4);
	else
		return off == 0x17C ? "EVENTS_PORT" : off == 0x304 ? "INTENSET" : off == 0x308 ? "INTENCLR" : NULL;
	return buf;
}

/* ---- CLOCK and POWER ------------------------------------------------------------------ */

/* HFXO's start-up (the Product Specification §5.4.1.1, t_START_HFXO
 * typical 0.36 ms with the XIAO's crystal kind) and LFCLK's from the RC
 * oscillator (§5.4.2, t_START_LFRC 0.25 ms). */
#define NRF_HFXO_US 360
#define NRF_LFRC_US 250

enum { EV_HFCLKSTARTED = 0, EV_LFCLKSTARTED = 1 };

struct nrfpower {
	struct events e;
	uint64_t hf_at, lf_at;       /* when the start finishes (UINT64_MAX: none pending) */
	uint32_t hfrun, hfstat, lfrun, lfstat, lfsrc, resetreas, gpregret, gpregret2, pofcon, dcdc;
	uint32_t hfxodebounce, lfrcmode;
	uint8_t booted;              /* GPREGRET, RESETREAS survive a reset but power-on's */
};

static uint64_t us_cycles(const struct cms_periph *p, uint64_t us)
{
	return simc_muldiv(us, cms_clock(p->s), 1000000);
}

static int power_init(struct cms_periph *p)
{
	return ev_init(p, &((struct nrfpower *)p->st)->e);
}

static void power_reset(struct cms_periph *p)
{
	struct nrfpower *w = p->st;
	struct events e = w->e;
	uint32_t keep = w->gpregret, keep2 = w->gpregret2, reas = w->resetreas;
	int booted = w->booted;
	memset(w, 0, sizeof *w);
	w->e.irq = e.irq;
	w->hf_at = w->lf_at = UINT64_MAX;
	w->hfxodebounce = 0x10;
	if (booted) {
		/* a reset that is not power-on: the registers it keeps (§5.3.6.11) */
		w->gpregret = keep, w->gpregret2 = keep2;
		w->resetreas = reas | 4;   /* SREQ */
	}
	w->booted = 1;
	ev_line(p, &w->e);
}

static int power_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct nrfpower *w = p->st;
	uint32_t o = off & ~3u;
	if (ev_read(&w->e, o, v)) {
		*v = lane(*v, off, size);
		return 0;
	}
	switch (o) {
	case 0x400: *v = w->resetreas; break;
	case 0x408: *v = w->hfrun; break;
	case 0x40C: *v = w->hfstat; break;
	case 0x414: *v = w->lfrun; break;
	case 0x418: *v = w->lfstat; break;
	case 0x41C: *v = w->lfsrc; break;
	case 0x428: *v = 0xFF; break;        /* RAMSTATUS: every block on */
	case 0x438: *v = 0; break;           /* USBREGSTATUS: no VBUS */
	case 0x510: *v = w->pofcon; break;
	case 0x518: *v = w->lfsrc; break;
	case 0x51C: *v = w->gpregret; break;
	case 0x520: *v = w->gpregret2; break;
	case 0x528: *v = w->hfxodebounce; break;
	case 0x578: *v = w->dcdc; break;
	case 0x5B4: *v = w->lfrcmode; break;
	case 0x640: *v = 0; break;           /* MAINREGSTATUS: normal voltage */
	default: return unmodelled(p, o, 0);
	}
	*v = lane(*v, off, size);
	return 0;
}

static int power_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct nrfpower *w = p->st;
	(void)size;
	off &= ~3u;
	if (ev_write(p, &w->e, off, v))
		return 0;
	switch (off) {
	case 0x000:   /* TASKS_HFCLKSTART */
		if (v & 1) {
			w->hfrun = 1;
			if (w->hfstat != 0x10001 && w->hf_at == UINT64_MAX) {
				w->hf_at = now(p) + us_cycles(p, NRF_HFXO_US);
				cms_exact(p, 1);
			} else if (w->hfstat == 0x10001) {
				ev_set(p, &w->e, EV_HFCLKSTARTED);
			}
		}
		break;
	case 0x004:   /* TASKS_HFCLKSTOP: back on HFINT */
		if (v & 1)
			w->hfrun = 0, w->hfstat = 0, w->hf_at = UINT64_MAX;
		break;
	case 0x008:   /* TASKS_LFCLKSTART */
		if (v & 1) {
			if (w->lfsrc & 3)
				cms_fail(p->s, "CLOCK_TASKS_LFCLKSTART with LFCLKSRC %" PRIu32 ": only the RC "
					 "oscillator (0) is modelled", w->lfsrc & 3);
			w->lfrun = 1;
			w->lf_at = now(p) + us_cycles(p, NRF_LFRC_US);
			cms_exact(p, 1);
		}
		break;
	case 0x00C:
		if (v & 1)
			w->lfrun = 0, w->lfstat = 0, w->lf_at = UINT64_MAX;
		break;
	case 0x010: case 0x014: case 0x018:
		if (v & 1)
			cms_fail(p->s, "CLOCK's calibration tasks are not modelled");
		break;
	case 0x078: case 0x07C: break;   /* POWER_TASKS_CONSTLAT, LOWPWR */
	case 0x400: w->resetreas &= ~v; break;
	case 0x500:
		if (v & 1)
			cms_fail(p->s, "POWER_SYSTEMOFF: System OFF is not modelled");
		break;
	case 0x510: w->pofcon = v; break;
	case 0x518: w->lfsrc = v & 0x30003; break;
	case 0x51C: w->gpregret = v & 0xFF; break;
	case 0x520: w->gpregret2 = v & 0xFF; break;
	case 0x528: w->hfxodebounce = v & 0xFF; break;
	case 0x578: case 0x580: w->dcdc = v & 1; break;
	case 0x5B4: w->lfrcmode = v & 1; break;
	default: return unmodelled(p, off, 1);
	}
	return 0;
}

static uint64_t power_next(struct cms_periph *p)
{
	struct nrfpower *w = p->st;
	return w->hf_at < w->lf_at ? w->hf_at : w->lf_at;
}

static void power_advance(struct cms_periph *p, uint64_t t)
{
	struct nrfpower *w = p->st;
	if (w->hf_at <= t) {
		w->hf_at = UINT64_MAX;
		w->hfstat = 0x10001;   /* SRC Xtal, STATE running */
		ev_set(p, &w->e, EV_HFCLKSTARTED);
	}
	if (w->lf_at <= t) {
		w->lf_at = UINT64_MAX;
		w->lfstat = 0x10000 | (w->lfsrc & 3);
		ev_set(p, &w->e, EV_LFCLKSTARTED);
	}
	if (w->hf_at == UINT64_MAX && w->lf_at == UINT64_MAX)
		cms_exact(p, 0);
}

static void power_report(struct cms_periph *p, FILE *out)
{
	struct nrfpower *w = p->st;
	fprintf(out, "clocks    HFCLK %s, LFCLK %s\n", w->hfstat == 0x10001 ? "64 MHz from HFXO"
		: "64 MHz from HFINT", w->lfstat ? "32768 Hz from LFRC" : "off");
	if (w->gpregret)
		fprintf(out, "power     GPREGRET 0x%02" PRIx32 "\n", w->gpregret);
}

static const char *power_reg(struct cms_periph *p, uint32_t off)
{
	(void)p;
	switch (off) {
	case 0x000: return "TASKS_HFCLKSTART";
	case 0x008: return "TASKS_LFCLKSTART";
	case 0x100: return "EVENTS_HFCLKSTARTED";
	case 0x104: return "EVENTS_LFCLKSTARTED";
	case 0x304: return "INTENSET";
	case 0x308: return "INTENCLR";
	case 0x400: return "RESETREAS";
	case 0x40C: return "HFCLKSTAT";
	case 0x51C: return "GPREGRET";
	default: return NULL;
	}
}

/* The UF2 bootloader's request (GPREGRET 0x57, Adafruit_nRF52_Bootloader
 * DFU_MAGIC_UF2_RESET) at a reset: the bootloader shows its USB drive and
 * the run stops there, as an RP2 part's does in BOOTSEL (docs/targets.md
 * §3). 1 when it stopped. */
int nrf_boot_magic(struct cms *s, const char *by)
{
	struct cms_periph *p = cms_find_periph(s, "nrfpower", 0);
	if (!p || ((struct nrfpower *)p->st)->gpregret != 0x57)
		return 0;
	cms_bootloader_stop(s, by);
	return 1;
}

/* ---- NVMC ------------------------------------------------------------------------------ */

/* The NVMC (§4.3): its cache configuration, and the flash's programming
 * (CONFIG.WEN: a word stored to the flash clears the bits that are 0 in
 * it, as a flash cell can only go from 1 to 0) and page erase (CONFIG.EEN:
 * ERASEPAGE's 4 KB page back to 0xFF). Both are done at once: READY stays
 * 1 (the part takes 41 µs a word and 85 ms a page). */
#define NRF_PAGE 4096

struct nrfnvmc {
	uint32_t config, icachecnf, words, pages;
};

static int nvmc_program(struct cms_periph *p, uint32_t addr, unsigned size, uint32_t v)
{
	struct nrfnvmc *n = p->st;
	uint8_t *b = size == 4 && !(addr & 3) ? cms_mem_at(p->s, addr, 4) : NULL;
	if ((n->config & 3) != 1 || !b)
		return -1;
	for (int k = 0; k < 4; k++)
		b[k] &= (uint8_t)(v >> (8 * k));
	n->words++;
	return 0;
}

static int nvmc_init(struct cms_periph *p)
{
	cms_set_rom_write_hook(p->s, p, nvmc_program);
	return 0;
}

static void nvmc_reset(struct cms_periph *p)
{
	struct nrfnvmc *n = p->st;
	uint32_t words = n->words, pages = n->pages;
	memset(n, 0, sizeof *n);
	n->words = words, n->pages = pages;
}

static int nvmc_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct nrfnvmc *n = p->st;
	uint32_t o = off & ~3u;
	switch (o) {
	case 0x400: case 0x408: *v = 1; break;   /* READY, READYNEXT */
	case 0x504: *v = n->config; break;
	case 0x540: *v = n->icachecnf; break;
	case 0x548: case 0x54C: *v = 0; break;   /* IHIT, IMISS: not counted */
	default: return unmodelled(p, o, 0);
	}
	*v = lane(*v, off, size);
	return 0;
}

static int nvmc_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct nrfnvmc *n = p->st;
	(void)size;
	off &= ~3u;
	switch (off) {
	case 0x504: n->config = v & 3; break;
	case 0x508: {   /* ERASEPAGE: the page holding address v */
		uint8_t *b = cms_mem_at(p->s, v & ~(uint32_t)(NRF_PAGE - 1), NRF_PAGE);
		if ((n->config & 3) != 2 || !b) {
			cms_fail(p->s, "NVMC_ERASEPAGE 0x%08" PRIx32 " %s", v, (n->config & 3) != 2 ? "with "
				 "NVMC_CONFIG not EEN (2)" : "is no page of the flash");
			break;
		}
		memset(b, 0xFF, NRF_PAGE);
		n->pages++;
		break;
	}
	case 0x540: n->icachecnf = v & 0x101; break;
	default: return unmodelled(p, off, 1);
	}
	return 0;
}

/* ---- TIMER ----------------------------------------------------------------------------- */

/* A TIMER in timer mode: a count of 16 MHz / 2^PRESCALER of BITMODE's
 * width (16, 8, 24, 32 bits), started, stopped and cleared by its tasks;
 * CAPTURE[k] copies the count to CC[k]; COMPARE[k] when the count becomes
 * CC[k], with its shorts to CLEAR and STOP (§6.30). Counter mode is not
 * modelled. */
#define NRF_TIMER_CC 6

struct nrftimer {
	struct events e;
	uint32_t mode, bitmode, prescaler, shorts, cc[NRF_TIMER_CC];
	int ncc, running, started;
	uint64_t t0;      /* the tick the count was base at */
	uint32_t base;    /* the count at tick t0 (running) or now (stopped) */
	uint64_t seen;    /* the tick up to which the compares were looked at */
	uint64_t compares;
};

static uint64_t timer_hz(const struct nrftimer *t)
{
	return 16000000u >> (t->prescaler > 9 ? 9 : t->prescaler);
}

static uint32_t timer_mask(const struct nrftimer *t)
{
	static const uint32_t m[4] = {0xFFFF, 0xFF, 0xFFFFFF, 0xFFFFFFFF};
	return m[t->bitmode & 3];
}

static uint64_t ticks_at(const struct cms_periph *p, uint64_t t)
{
	return simc_muldiv(t, timer_hz(p->st), cms_clock(p->s));
}

/* The first time at which tick n has come. */
static uint64_t tick_time(const struct cms_periph *p, uint64_t n)
{
	uint64_t hz = timer_hz(p->st), clk = cms_clock(p->s);
	uint64_t t = simc_muldiv(n, clk, hz);
	return simc_muldiv(t, hz, clk) < n ? t + 1 : t;
}

static uint32_t timer_count_at(const struct cms_periph *p, uint64_t tick)
{
	const struct nrftimer *t = p->st;
	if (!t->running)
		return t->base;
	return (uint32_t)((t->base + (tick - t->t0)) & timer_mask(t));
}

static int timer_init(struct cms_periph *p)
{
	struct nrftimer *t = p->st;
	uint32_t n = cms_param(p, "cc", 4);
	if (n < 1 || n > NRF_TIMER_CC) {
		error_plain("nrftimer %s: cc is 1 to %d", p->cfg->name, NRF_TIMER_CC);
		return -1;
	}
	t->ncc = (int)n;
	return ev_init(p, &t->e);
}

static void timer_reset(struct cms_periph *p)
{
	struct nrftimer *t = p->st;
	struct events e = t->e;
	int ncc = t->ncc;
	uint64_t compares = t->compares;
	memset(t, 0, sizeof *t);
	t->e.irq = e.irq, t->ncc = ncc, t->compares = compares;
	ev_line(p, &t->e);
	cms_exact(p, 0);
}

/* The tick at which CC[k] next matches, after the ticks already looked at
 * (a whole wrap ahead when the count is CC[k] at the last one). 0: none. */
static uint64_t cc_tick(const struct cms_periph *p, int k)
{
	const struct nrftimer *t = p->st;
	if (!t->running)
		return 0;
	uint32_t m = timer_mask(t), c = timer_count_at(p, t->seen);
	uint32_t d = (t->cc[k] - c) & m;
	return t->seen + (d ? d : (uint64_t)m + 1);
}

/* Before a store changes the count's state, the compares up to now are
 * taken (timer_advance, below). */
static void timer_advance(struct cms_periph *p, uint64_t at);

static int timer_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct nrftimer *t = p->st;
	uint32_t o = off & ~3u;
	if (ev_read(&t->e, o, v)) {
		*v = lane(*v, off, size);
		return 0;
	}
	if (o >= 0x540 && o < 0x540 + 4u * (uint32_t)t->ncc) {
		*v = lane(t->cc[(o - 0x540) / 4], off, size);
		return 0;
	}
	switch (o) {
	case 0x200: *v = t->shorts; break;
	case 0x504: *v = t->mode; break;
	case 0x508: *v = t->bitmode; break;
	case 0x510: *v = t->prescaler; break;
	default:
		if (o < 0x100)
			*v = 0;   /* a task: write-only */
		else
			return unmodelled(p, o, 0);
	}
	*v = lane(*v, off, size);
	return 0;
}

static int timer_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct nrftimer *t = p->st;
	(void)size;
	off &= ~3u;
	uint64_t tk = ticks_at(p, now(p));
	timer_advance(p, now(p));
	if (ev_write(p, &t->e, off, v))   /* EVENTS_COMPARE[k], INTENSET, INTENCLR */
		return 0;
	if (off >= 0x540 && off < 0x540 + 4u * (uint32_t)t->ncc) {
		t->cc[(off - 0x540) / 4] = v & timer_mask(t);
		cms_exact(p, t->running);
		return 0;
	}
	if (off >= 0x040 && off < 0x040 + 4u * (uint32_t)t->ncc) {   /* TASKS_CAPTURE[k] */
		if (v & 1)
			t->cc[(off - 0x040) / 4] = timer_count_at(p, tk);
		return 0;
	}
	switch (off) {
	case 0x000:   /* START */
		if ((v & 1) && !t->running) {
			if (t->mode)
				cms_fail(p->s, "%s_MODE %" PRIu32 ": counter mode is not modelled", p->cfg->name,
					 t->mode);
			t->running = 1, t->started = 1, t->t0 = tk, t->seen = tk;
		}
		break;
	case 0x004: case 0x010:   /* STOP, SHUTDOWN */
		if ((v & 1) && t->running)
			t->base = timer_count_at(p, tk), t->running = 0;
		break;
	case 0x008:
		if (v & 1)
			cms_fail(p->s, "%s_TASKS_COUNT: counter mode is not modelled", p->cfg->name);
		break;
	case 0x00C:   /* CLEAR */
		if (v & 1)
			t->base = 0, t->t0 = tk, t->seen = tk;
		break;
	case 0x200: t->shorts = v & 0x3F3F; break;
	case 0x504: t->mode = v & 3; break;
	case 0x508: t->bitmode = v & 3; break;
	case 0x510: t->prescaler = v & 15; break;
	default: return unmodelled(p, off, 1);
	}
	cms_exact(p, t->running);
	return 0;
}

static uint64_t timer_next(struct cms_periph *p)
{
	struct nrftimer *t = p->st;
	uint64_t n = UINT64_MAX;
	for (int k = 0; k < t->ncc; k++) {
		uint64_t a = cc_tick(p, k), at = a ? tick_time(p, a) : UINT64_MAX;
		if (at < n)
			n = at;
	}
	return n;
}

static void timer_advance(struct cms_periph *p, uint64_t at)
{
	struct nrftimer *t = p->st;
	uint64_t tk = ticks_at(p, at);
	/* the compares in tick order up to tk, each short taken at its tick */
	while (t->running) {
		uint64_t a[NRF_TIMER_CC], first = UINT64_MAX;
		for (int k = 0; k < t->ncc; k++) {
			a[k] = cc_tick(p, k);
			if (a[k] && a[k] <= tk && a[k] < first)
				first = a[k];
		}
		if (first == UINT64_MAX)
			break;
		t->seen = first;
		int clear = 0, stop = 0;
		for (int k = 0; k < t->ncc; k++)
			if (a[k] == first) {
				ev_set(p, &t->e, 16 + k);
				t->compares++;
				clear |= t->shorts >> k & 1;
				stop |= t->shorts >> (8 + k) & 1;
			}
		if (clear)
			t->base = 0, t->t0 = first;
		if (stop)
			t->base = timer_count_at(p, first), t->running = 0;
	}
	if (t->running && tk > t->seen)
		t->seen = tk;
}

static void timer_report(struct cms_periph *p, FILE *out)
{
	struct nrftimer *t = p->st;
	if (!t->started)
		return;
	fprintf(out, "timer     %s: %s at %" PRIu64 " Hz, count %" PRIu32 ", %" PRIu64 " compare%s\n",
		p->cfg->name, t->running ? "running" : "stopped", timer_hz(t),
		timer_count_at(p, ticks_at(p, now(p))), t->compares, t->compares == 1 ? "" : "s");
}

/* ---- UART ---------------------------------------------------------------------------- */

/* The UART without EasyDMA (§6.33): 8 bits, no parity, one stop bit (the
 * model's CONFIG), at BAUDRATE / 2^32 × 16 MHz. A byte written to TXD
 * while the transmitter runs (STARTTX) goes out on PSEL.TXD as a frame of
 * ten bits; TXDRDY when it is sent. The receiver (STARTRX) samples
 * PSEL.RXD in each bit's middle and puts a byte into its six-byte FIFO,
 * RXDRDY for each. */
enum { UEV_RXDRDY = 2, UEV_TXDRDY = 7, UEV_ERROR = 9, UEV_RXTO = 17, UART_RXFIFO = 6 };

struct nrfuart {
	struct events e;
	uint32_t enable, psel[4], baud, config, shorts, errorsrc;
	int txon, rxon;
	/* the transmitter */
	int tx_busy, tx_bit, line, pending;
	uint8_t tx_byte, next_byte;
	uint64_t tx_t0;
	uint32_t sent;
	/* the receiver */
	uint8_t rx[UART_RXFIFO];
	int rxh, rxn, rx_busy, rx_bit, rx_level;
	uint16_t rx_shift;
	uint64_t rx_t0;
	uint32_t received;
};

enum { PSEL_RTS, PSEL_TXD, PSEL_CTS, PSEL_RXD };

/* Time-base cycles from the frame's start to the start of bit k (k = 10:
 * the frame's end). */
static uint64_t bit_at(const struct cms_periph *p, uint64_t t0, int k)
{
	const struct nrfuart *u = p->st;
	/* a bit is 2^32 / (BAUDRATE × 16 MHz) s */
	uint64_t num = (uint64_t)k * cms_clock(p->s);
	return t0 + simc_muldiv(num, UINT64_C(1) << 28, (uint64_t)u->baud * 1000000u);
}

static int uart_tx_drive(struct cms_periph *p, int pin)
{
	struct nrfuart *u = p->st;
	if (u->enable != 4 || pin != psel_pin(u->psel[PSEL_TXD]))
		return -1;
	if (!u->txon)
		return SIMC_HIGH;
	return u->line ? SIMC_HIGH : SIMC_LOW;
}

static int uart_init(struct cms_periph *p)
{
	return ev_init(p, &((struct nrfuart *)p->st)->e);
}

static void uart_reset(struct cms_periph *p)
{
	struct nrfuart *u = p->st;
	struct events e = u->e;
	uint32_t sent = u->sent, received = u->received;
	memset(u, 0, sizeof *u);
	u->e.irq = e.irq;
	u->sent = sent, u->received = received;
	for (int k = 0; k < 4; k++)
		u->psel[k] = 0xFFFFFFFFu;
	u->baud = 0x04000000;   /* 250 000 baud */
	u->line = 1;
	ev_line(p, &u->e);
	cms_exact(p, 0);
}

static void tx_start(struct cms_periph *p, uint8_t b, uint64_t t)
{
	struct nrfuart *u = p->st;
	u->tx_busy = 1, u->tx_bit = 0, u->tx_byte = b, u->tx_t0 = t;
	u->line = 0;   /* the start bit */
	cms_nrf_pins(p->s);
	cms_exact(p, 1);
}

static int uart_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct nrfuart *u = p->st;
	uint32_t o = off & ~3u;
	if (ev_read(&u->e, o, v)) {
		*v = lane(*v, off, size);
		return 0;
	}
	switch (o) {
	case 0x200: *v = u->shorts; break;
	case 0x480: *v = u->errorsrc; break;
	case 0x500: *v = u->enable; break;
	case 0x508: case 0x50C: case 0x510: case 0x514: *v = u->psel[(o - 0x508) / 4]; break;
	case 0x518:   /* RXD: the FIFO's oldest byte, taken */
		*v = u->rxn ? u->rx[u->rxh] : 0;
		if (u->rxn) {
			u->rxh = (u->rxh + 1) % UART_RXFIFO, u->rxn--;
			if (u->rxn)
				ev_set(p, &u->e, UEV_RXDRDY);   /* the next byte's */
		}
		break;
	case 0x524: *v = u->baud; break;
	case 0x56C: *v = u->config; break;
	default:
		if (o < 0x100)
			*v = 0;
		else
			return unmodelled(p, o, 0);
	}
	*v = lane(*v, off, size);
	return 0;
}

static int uart_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct nrfuart *u = p->st;
	(void)size;
	off &= ~3u;
	if (ev_write(p, &u->e, off, v))
		return 0;
	switch (off) {
	case 0x000:   /* STARTRX: the line as it is now */
		if (v & 1) {
			u->rxon = 1;
			u->rx_level = nrf_input(p->s, psel_pin(u->psel[PSEL_RXD]));
		}
		break;
	case 0x004: if (v & 1) { u->rxon = 0; ev_set(p, &u->e, UEV_RXTO); } break;
	case 0x008: if (v & 1) { u->txon = 1; cms_nrf_pins(p->s); } break;   /* STARTTX */
	case 0x00C: if (v & 1) { u->txon = 0; cms_nrf_pins(p->s); } break;   /* STOPTX */
	case 0x01C: if (v & 1) { u->txon = 0, u->rxon = 0; cms_nrf_pins(p->s); } break;
	case 0x200:
		if (v)
			cms_fail(p->s, "%s_SHORTS 0x%" PRIx32 ": the shorts are not modelled", p->cfg->name, v);
		break;
	case 0x480: u->errorsrc &= ~v; break;
	case 0x500:
		u->enable = v & 15;
		if (u->enable && u->enable != 4)
			cms_fail(p->s, "%s_ENABLE %" PRIu32 ": the model is the UART without EasyDMA (4); "
				 "the UARTE (8) is not modelled", p->cfg->name, u->enable);
		cms_nrf_pins(p->s);
		break;
	case 0x508: case 0x50C: case 0x510: case 0x514:
		u->psel[(off - 0x508) / 4] = v & 0x8000003Fu;
		cms_nrf_pins(p->s);
		break;
	case 0x51C:   /* TXD */
		if (u->enable != 4 || !u->txon) {
			cms_fail(p->s, "%s_TXD with the UART %s: ENABLE 4 and TASKS_STARTTX come first",
				 p->cfg->name, u->enable != 4 ? "disabled" : "not started");
			break;
		}
		if (!u->tx_busy)
			tx_start(p, (uint8_t)v, now(p));
		else if (!u->pending)
			u->pending = 1, u->next_byte = (uint8_t)v;
		else
			cms_fail(p->s, "%s_TXD written twice while a byte is sent: wait for TXDRDY",
				 p->cfg->name);
		break;
	case 0x524:
		if (v < 0x0004F000)
			cms_fail(p->s, "%s_BAUDRATE 0x%08" PRIx32 " is below 1200 baud's 0x0004F000",
				 p->cfg->name, v);
		u->baud = v;
		break;
	case 0x56C:
		if (v)
			cms_fail(p->s, "%s_CONFIG 0x%" PRIx32 ": only 8N1 without flow control (0) is "
				 "modelled", p->cfg->name, v);
		u->config = v;
		break;
	default: return unmodelled(p, off, 1);
	}
	return 0;
}

static uint64_t uart_next(struct cms_periph *p)
{
	struct nrfuart *u = p->st;
	uint64_t n = UINT64_MAX;
	if (u->tx_busy)
		n = bit_at(p, u->tx_t0, u->tx_bit + 1);
	if (u->rx_busy) {
		/* the middle of bit rx_bit: (2k + 1) / 2 bits after the start */
		uint64_t m = bit_at(p, u->rx_t0, 2 * u->rx_bit + 1);
		m = u->rx_t0 + (m - u->rx_t0) / 2;
		if (m < n)
			n = m;
	}
	return n;
}

static void uart_advance(struct cms_periph *p, uint64_t at)
{
	struct nrfuart *u = p->st;
	while (u->tx_busy && bit_at(p, u->tx_t0, u->tx_bit + 1) <= at) {
		u->tx_bit++;
		if (u->tx_bit < 9)
			u->line = u->tx_byte >> (u->tx_bit - 1) & 1;
		else if (u->tx_bit == 9)
			u->line = 1;   /* the stop bit */
		else {
			u->tx_busy = 0;
			u->sent++;
			ev_set(p, &u->e, UEV_TXDRDY);
			if (u->pending) {
				u->pending = 0;
				tx_start(p, u->next_byte, bit_at(p, u->tx_t0, 10));
			}
		}
		cms_nrf_pins(p->s);
	}
	while (u->rx_busy) {
		uint64_t m = bit_at(p, u->rx_t0, 2 * u->rx_bit + 1);
		m = u->rx_t0 + (m - u->rx_t0) / 2;
		if (m > at)
			break;
		int lv = nrf_input(p->s, psel_pin(u->psel[PSEL_RXD]));
		if (u->rx_bit == 0 && lv) {
			u->rx_busy = 0;   /* a glitch, no start bit */
		} else if (u->rx_bit >= 1 && u->rx_bit <= 8) {
			u->rx_shift |= (uint16_t)(lv << (u->rx_bit - 1));
		} else if (u->rx_bit == 9) {
			u->rx_busy = 0;
			if (!lv) {
				u->errorsrc |= 4;   /* FRAMING */
				ev_set(p, &u->e, UEV_ERROR);
			} else if (u->rxn == UART_RXFIFO) {
				u->errorsrc |= 1;   /* OVERRUN */
				ev_set(p, &u->e, UEV_ERROR);
			} else {
				u->rx[(u->rxh + u->rxn++) % UART_RXFIFO] = (uint8_t)u->rx_shift;
				u->received++;
				ev_set(p, &u->e, UEV_RXDRDY);
			}
		}
		u->rx_bit++;
	}
	if (!u->tx_busy && !u->rx_busy)
		cms_exact(p, 0);
}

static void uart_pin_changed(struct cms_periph *p, int pin, int level, uint64_t t)
{
	struct nrfuart *u = p->st;
	if (u->enable != 4 || !u->rxon || pin != psel_pin(u->psel[PSEL_RXD]))
		return;
	level = nrf_input(p->s, pin);   /* z: the pin's pull */
	if (!level && u->rx_level && !u->rx_busy) {
		u->rx_busy = 1, u->rx_bit = 0, u->rx_shift = 0, u->rx_t0 = t;
		cms_exact(p, 1);
	}
	u->rx_level = level;
}

static void uart_report(struct cms_periph *p, FILE *out)
{
	struct nrfuart *u = p->st;
	if (u->sent || u->received)
		fprintf(out, "uart      %s: %" PRIu32 " byte%s sent, %" PRIu32 " received\n", p->cfg->name,
			u->sent, u->sent == 1 ? "" : "s", u->received);
}

static const char *uart_reg(struct cms_periph *p, uint32_t off)
{
	(void)p;
	switch (off) {
	case 0x000: return "TASKS_STARTRX";
	case 0x008: return "TASKS_STARTTX";
	case 0x108: return "EVENTS_RXDRDY";
	case 0x11C: return "EVENTS_TXDRDY";
	case 0x304: return "INTENSET";
	case 0x308: return "INTENCLR";
	case 0x500: return "ENABLE";
	case 0x50C: return "PSEL_TXD";
	case 0x514: return "PSEL_RXD";
	case 0x518: return "RXD";
	case 0x51C: return "TXD";
	case 0x524: return "BAUDRATE";
	default: return NULL;
	}
}


const struct cms_periph_ops cms_nrfpower_ops = {
	.kind = "nrfpower", .state = sizeof(struct nrfpower), .init = power_init, .reset = power_reset,
	.read = power_read, .write = power_write, .next = power_next, .advance = power_advance,
	.report = power_report, .reg_name = power_reg,
};
static void nvmc_report(struct cms_periph *p, FILE *out)
{
	struct nrfnvmc *n = p->st;
	if (n->words || n->pages)
		fprintf(out, "flash     NVMC: %" PRIu32 " page%s erased, %" PRIu32 " word%s written\n", n->pages,
			n->pages == 1 ? "" : "s", n->words, n->words == 1 ? "" : "s");
}

const struct cms_periph_ops cms_nrfnvmc_ops = {
	.kind = "nrfnvmc", .state = sizeof(struct nrfnvmc), .init = nvmc_init, .reset = nvmc_reset,
	.read = nvmc_read, .write = nvmc_write, .report = nvmc_report,
};
const struct cms_periph_ops cms_nrftimer_ops = {
	.kind = "nrftimer", .state = sizeof(struct nrftimer), .init = timer_init, .reset = timer_reset,
	.read = timer_read, .write = timer_write, .next = timer_next, .advance = timer_advance,
	.report = timer_report,
};
const struct cms_periph_ops cms_nrfuart_ops = {
	.kind = "nrfuart", .state = sizeof(struct nrfuart), .init = uart_init, .reset = uart_reset,
	.read = uart_read, .write = uart_write, .next = uart_next, .advance = uart_advance,
	.pin_changed = uart_pin_changed, .report = uart_report, .reg_name = uart_reg,
};
const struct cms_periph_ops cms_nrfgpio_ops = {
	.kind = "nrfgpio", .state = sizeof(struct nrfgpio), .init = gpio_init, .reset = gpio_reset,
	.read = gpio_read, .write = gpio_write, .pin_changed = gpio_pin_changed, .reg_name = gpio_reg,
};
const struct cms_periph_ops cms_nrfgpiote_ops = {
	.kind = "nrfgpiote", .state = sizeof(struct nrfgpiote), .init = gpiote_init, .reset = gpiote_reset,
	.read = gpiote_read, .write = gpiote_write, .pin_changed = gpiote_pin_changed,
	.report = gpiote_report, .reg_name = gpiote_reg,
};
