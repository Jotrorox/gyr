/* sim_rp2.c: the RP2040's peripheral models on the Cortex-M simulator's
 * peripheral interface (docs/sim_rp2.md): RESETS, CLOCKS with the XOSC
 * and the PLLs, the watchdog's tick, TIMER, the IO bank and the pads, the
 * SIO (GPIO, the inter-core FIFOs with the held core's bootrom handshake,
 * the spinlocks, the divider), the PL011 UARTs, XIP_SSI with the QSPI
 * flash behind it and the QSPI pads, and a stand-in for the
 * blocks no model exists for yet. A manifest names them by kind in BLOCKS
 * (docs/manifest.md §16); nothing here names a part. The models find each
 * other with cms_find_periph and share their state through the structs
 * below. Every register a model does not implement is a simulator error
 * naming it, never a silent zero. */

#include "sim_cm.h"
#include "sim_dma.h"

#include <inttypes.h>
#include <string.h>

/* ---- what the models share ------------------------------------------------- */

enum { NPINS = 30 };            /* bank 0 */

/* The register names a model knows, for the trace and its errors. */
struct rname {
	uint16_t off;
	const char *name;
};

static const char *name_in(const struct rname *t, uint32_t off)
{
	for (; t->name; t++)
		if (t->off == off)
			return t->name;
	return NULL;
}

/* A write as the RP2 bus delivers it (datasheet §2.1.2): a byte or
 * halfword store replicated across the word, at the register's 4 KB
 * window (0 normal, 1 xor, 2 set, 3 clear). *mask and *val say which bits
 * change and to what; peek gives the register's value for the xor alias. */
static void bus_word(uint32_t *off, unsigned size, uint32_t *v)
{
	if (size == 1)
		*v = (*v & 0xFF) * 0x01010101u;
	else if (size == 2)
		*v = (*v & 0xFFFF) * 0x00010001u;
	*off &= ~3u;
}

static int window(uint32_t *off)
{
	int w = (int)(*off >> 12) & 3;
	*off &= 0xFFF;
	return w;
}

static void masked(int w, uint32_t v, uint32_t old, uint32_t *mask, uint32_t *val)
{
	switch (w) {
	case 1: *mask = v, *val = ~old; break;     /* xor: the written bits flip */
	case 2: *mask = v, *val = ~0u; break;      /* set */
	case 3: *mask = v, *val = 0; break;        /* clear */
	default: *mask = ~0u, *val = v; break;
	}
}

static uint32_t merge(uint32_t old, uint32_t mask, uint32_t val)
{
	return (old & ~mask) | (val & mask);
}

/* A narrow read takes its lane of the word. */
static uint32_t lane(uint32_t word, uint32_t off, unsigned size)
{
	if (size == 4)
		return word;
	return (word >> (8 * (off & 3))) & (size == 1 ? 0xFFu : 0xFFFFu);
}

static int unmodelled(struct cms_periph *p, uint32_t off, const char *name, int write)
{
	cms_fail(p->s, "%s %s at 0x%08" PRIx32 "%s%s%s: a register the simulator does not model",
		 write ? "a store to" : "a load from", p->cfg->name, p->cfg->base + off,
		 name ? " (" : "", name ? name : "", name ? ")" : "");
	return 0;
}

/* RESETS: the bit of a block in RESET_RESET, from its parameter. */
static int reset_bit(const struct cms_periph *p)
{
	uint32_t b = cms_param(p, "reset", 0xFFFFFFFFu);
	return b < 32 ? (int)b : -1;
}

struct resets {
	uint32_t reset;
};

/* Is the block held in reset? A held block does not respond: an access
 * is a simulator error (docs/sim_rp2.md §3). */
static int held(struct cms_periph *p, uint32_t off, int write)
{
	int b = reset_bit(p);
	struct cms_periph *r = b >= 0 ? cms_find_periph(p->s, "resets", 0) : NULL;
	if (!r || !(((struct resets *)r->st)->reset >> b & 1))
		return 0;
	cms_fail(p->s, "%s %s at 0x%08" PRIx32 ", which is held in reset (RESETS_RESET bit %d): "
		 "clear the bit and wait for RESET_DONE first", write ? "a store to" : "a load from",
		 p->cfg->name, p->cfg->base + off, b);
	return 1;
}

static uint64_t now(const struct cms_periph *p)
{
	return cms_now(p->s);
}

/* Time-base cycles of n cycles of a clock of hz, rounded up. */
static uint64_t cycles_of(const struct cms_periph *p, uint64_t n, uint64_t hz)
{
	uint64_t t = simc_muldiv(n, cms_clock(p->s), hz);
	return simc_muldiv(t, hz, cms_clock(p->s)) < n ? t + 1 : t;
}

/* The second register layout of a block, the RP2350's (`layout 2`,
 * docs/sim_rp2.md §12): where it moved registers the models translate
 * its offsets to the first one's. */
static int layout2(const struct cms_periph *p)
{
	return cms_param(p, "layout", 1) == 2;
}

/* A tick generator (the RP2040's watchdog tick, each of the RP2350's
 * TICKS): a tick every `cycles` cycles of clk_ref while enabled, so
 * ticks(t) = base + floor((t - t0) x ref_hz / (cycles x clock)); a change
 * of either starts a new base. */
struct tickgen {
	uint32_t on, cycles;
	uint64_t base, t0;
};

static uint64_t gen_den(const struct cms *s, const struct tickgen *g, uint64_t ref_hz)
{
	return g->on && g->cycles && ref_hz ? (uint64_t)g->cycles * cms_clock(s) : 0;
}

static uint64_t gen_ticks(const struct cms *s, const struct tickgen *g, uint64_t ref_hz, uint64_t t)
{
	uint64_t den = gen_den(s, g, ref_hz);
	return den && t > g->t0 ? g->base + simc_muldiv(t - g->t0, ref_hz, den) : g->base;
}

/* The time of tick n (> the ticks now), or UINT64_MAX when it never comes. */
static uint64_t gen_tick_time(const struct cms *s, const struct tickgen *g, uint64_t ref_hz, uint64_t n)
{
	uint64_t den = gen_den(s, g, ref_hz);
	if (!den || n <= g->base)
		return UINT64_MAX;
	uint64_t dt = simc_muldiv(n - g->base, den, ref_hz);
	while (simc_muldiv(dt, ref_hz, den) < n - g->base)
		dt++;
	return g->t0 + dt;
}

static void gen_rebase(const struct cms *s, struct tickgen *g, uint64_t ref_hz, uint64_t t)
{
	g->base = gen_ticks(s, g, ref_hz, t);
	g->t0 = t;
}

static void clocks_update(struct cms *s);
static void timer_restart(struct cms_periph *p);
static void iobank_update(struct cms *s);
static void iobank_inputs(struct cms_periph *p);

int rp2_held(struct cms_periph *p, uint32_t off, int write)
{
	return held(p, off, write);
}

int rp2_in_reset(struct cms_periph *p)
{
	int b = reset_bit(p);
	struct cms_periph *r = b >= 0 ? cms_find_periph(p->s, "resets", 0) : NULL;
	return r && (((struct resets *)r->st)->reset >> b & 1);
}

void rp2_pins_update(struct cms *s)
{
	iobank_update(s);
}

/* ---- RESETS ------------------------------------------------------------------- */

/* The blocks RESETS has and those held at boot: the parameters `all` and
 * `boot` (the RP2350's 29 bits), by default these, the RP2040's. */
#define RESETS_ALL 0x01FFFFFFu
#define RESETS_BOOT 0x01FFFDBFu   /* all held but IO_QSPI and PADS_QSPI (§3) */

static const struct rname resets_names[] = {
	{0x0, "RESET"}, {0x4, "WDSEL"}, {0x8, "RESET_DONE"}, {0, NULL},
};

static void resets_reset(struct cms_periph *p)
{
	((struct resets *)p->st)->reset = cms_param(p, "boot", RESETS_BOOT) & cms_param(p, "all", RESETS_ALL);
}

static int resets_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct resets *r = p->st;
	uint32_t o = off & ~3u;
	window(&o);
	if (o == 0x0)
		*v = lane(r->reset, off, size);
	else if (o == 0x8)
		*v = lane(~r->reset & cms_param(p, "all", RESETS_ALL), off, size);
	else
		return unmodelled(p, o, name_in(resets_names, o), 0);
	return 0;
}

static int resets_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct resets *r = p->st;
	bus_word(&off, size, &v);
	int w = window(&off);
	if (off != 0x0)
		return unmodelled(p, off, name_in(resets_names, off), 1);
	uint32_t mask, val, old = r->reset;
	masked(w, v, old, &mask, &val);
	r->reset = merge(old, mask, val) & cms_param(p, "all", RESETS_ALL);
	/* a block put into reset loses its state */
	uint32_t asserted = r->reset & ~old;
	static const char *const kinds[] = {"iobank", "pads", "pll", "pl011", "dwi2c", "timer", "trng", "sha256"};
	for (size_t i = 0; asserted && i < sizeof kinds / sizeof kinds[0]; i++)
		for (int n = 0;; n++) {
			struct cms_periph *q = cms_find_periph(p->s, kinds[i], n);
			if (!q)
				break;
			if (reset_bit(q) >= 0 && (asserted >> reset_bit(q) & 1) && q->ops->reset)
				q->ops->reset(q);
		}
	clocks_update(p->s);
	iobank_update(p->s);
	return 0;
}

/* A SYSRESETREQ on a part whose AIRCR resets only the core asserting it
 * (`warm`, the RP2350's: "This resets only the core on which SYSRESETREQ
 * is asserted, and not the wider system", datasheet §3.7.5, AIRCR): the
 * blocks keep their state, but for those the boot ROM's start resets on
 * every boot, `warm`'s bits (docs/sim_rp2.md §3), each back to its reset
 * state and released (the TRNG as the ROM leaves it). 0 without `warm`:
 * the machine resets whole. */
static void sio_held_again(struct cms_periph *p);

int rp2_warm_reset(struct cms *s)
{
	struct cms_periph *p = cms_find_periph(s, "resets", 0);
	uint32_t mask = p ? cms_param(p, "warm", 0) : 0;
	if (!mask)
		return 0;
	struct resets *r = p->st;
	r->reset &= ~mask;
	static const char *const kinds[] = {"iobank", "pads", "pll", "pl011", "dwi2c", "timer", "trng", "sha256"};
	for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++)
		for (int n = 0;; n++) {
			struct cms_periph *q = cms_find_periph(s, kinds[i], n);
			if (!q)
				break;
			if (reset_bit(q) >= 0 && (mask >> reset_bit(q) & 1) && q->ops->reset)
				q->ops->reset(q);
		}
	/* the boot ROM holds core 1 again: its wait for the launch sequence
	 * starts over (§6) */
	struct cms_periph *q = cms_find_periph(s, "sio", 0);
	if (q)
		sio_held_again(q);
	clocks_update(s);
	iobank_update(s);
	return 1;
}

static const char *resets_reg(struct cms_periph *p, uint32_t off)
{
	(void)p;
	return name_in(resets_names, off & 0xFFF);
}

/* ---- XOSC ---------------------------------------------------------------------------- */

struct xosc {
	uint32_t ctrl, startup, dormant, badwrite;
	uint64_t on_at, stable_at;   /* UINT64_MAX: off */
	uint64_t count_at;           /* when COUNT was written */
	uint8_t told;                /* the clocks know it is stable */
	uint32_t count;
};

static uint64_t xosc_hz(struct cms *s)
{
	struct cms_periph *p = cms_find_periph(s, "xosc", 0);
	if (!p)
		return 0;
	struct xosc *x = p->st;
	return x->stable_at <= cms_now(s) ? cms_param(p, "hz", 12000000) : 0;
}

static const struct rname xosc_names[] = {
	{0x00, "CTRL"}, {0x04, "STATUS"}, {0x08, "DORMANT"}, {0x0C, "STARTUP"}, {0x1C, "COUNT"},
	{0, NULL},
};

static void xosc_reset(struct cms_periph *p)
{
	struct xosc *x = p->st;
	memset(x, 0, sizeof *x);
	x->on_at = x->stable_at = UINT64_MAX;
}

static int xosc_init(struct cms_periph *p)
{
	if (!cms_param(p, "hz", 0)) {
		error_plain("xosc %s: the crystal's frequency is its parameter hz", p->cfg->name);
		return -1;
	}
	return 0;
}

/* Layout 2 has COUNT at 0x10 (the RP2040 at 0x1c). */
static uint32_t xosc_off(const struct cms_periph *p, uint32_t o)
{
	if (!layout2(p))
		return o;
	return o == 0x10 ? 0x1C : o == 0x1C ? 0x10000 : o;
}

static int xosc_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct xosc *x = p->st;
	uint32_t o = off & ~3u;
	window(&o);
	switch (xosc_off(p, o)) {
	case 0x00: *v = x->ctrl; break;
	case 0x04:
		*v = (x->on_at != UINT64_MAX ? 1u << 12 : 0) | x->badwrite << 24 |
		     (x->stable_at <= now(p) ? 1u << 31 : 0);
		break;
	case 0x08: *v = x->dormant; break;
	case 0x0C: *v = x->startup; break;
	case 0x1C: {
		uint64_t gone = x->stable_at <= now(p)
			? simc_muldiv(now(p) - x->count_at, cms_param(p, "hz", 1), cms_clock(p->s)) : 0;
		*v = gone >= x->count ? 0 : x->count - (uint32_t)gone;
		break;
	}
	default: return unmodelled(p, o, NULL, 0);
	}
	*v = lane(*v, off, size);
	return 0;
}

static int xosc_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct xosc *x = p->st;
	bus_word(&off, size, &v);
	int w = window(&off);
	uint32_t mask, val, old;
	switch (xosc_off(p, off)) {
	case 0x00: {
		masked(w, v, old = x->ctrl, &mask, &val);
		x->ctrl = merge(old, mask, val) & 0xFFFFFF;
		uint32_t en = x->ctrl >> 12 & 0xFFF;
		if (en == 0xFAB && x->on_at == UINT64_MAX) {
			uint32_t d = x->startup & 0x3FFF;
			uint64_t n = (uint64_t)d * 256 * (x->startup >> 20 & 1 ? 4 : 1);
			x->on_at = now(p);
			x->told = 0;
			x->stable_at = now(p) + cycles_of(p, n, cms_param(p, "hz", 1));
			/* the crystal's own start-up (`settle`, µs, docs/sim_rp2.md
			 * §4): STATUS_STABLE is the delay's timer alone, and a
			 * delay shorter than the crystal takes is a part that may
			 * run from a clock not yet oscillating */
			uint64_t settle = cms_param(p, "settle", 0), hz = cms_param(p, "hz", 1);
			if (settle && n * 1000000 < settle * hz)
				cms_fail(p->s, "XOSC_CTRL: enabled with STARTUP.delay 0x%" PRIx32 " (%" PRIu64 " us), "
					 "shorter than the crystal's start-up the machine states (settle %" PRIu64
					 " us): STATUS_STABLE would rise before it oscillates", d,
					 n * 1000000 / hz, settle);
		} else if (en == 0xD1E) {
			x->on_at = x->stable_at = UINT64_MAX;
		} else if (en != 0xFAB && en != 0) {
			x->badwrite = 1;
		}
		break;
	}
	case 0x04:
		masked(w, v, 0, &mask, &val);
		if (mask & val & (1u << 24))
			x->badwrite = 0;
		break;
	case 0x08:
		if (v == 0x636F6D61u)   /* "coma": dormant */
			cms_fail(p->s, "XOSC_DORMANT: dormant mode is not modelled");
		x->dormant = v;
		break;
	case 0x0C:
		masked(w, v, old = x->startup, &mask, &val);
		x->startup = merge(old, mask, val) & 0x103FFF;
		break;
	case 0x1C:
		x->count = v & 0xFF;
		x->count_at = now(p);
		break;
	default: return unmodelled(p, off, NULL, 1);
	}
	clocks_update(p->s);
	return 0;
}

/* The oscillator becomes stable on its own: the clocks follow then. */
static uint64_t xosc_next(struct cms_periph *p)
{
	struct xosc *x = p->st;
	return x->stable_at > now(p) ? x->stable_at : UINT64_MAX;
}

static void xosc_advance(struct cms_periph *p, uint64_t t)
{
	struct xosc *x = p->st;
	if (x->stable_at <= t && !x->told) {
		x->told = 1;
		clocks_update(p->s);
	}
}

static const char *xosc_reg(struct cms_periph *p, uint32_t off)
{
	(void)p;
	return name_in(xosc_names, off & 0xFFF);
}

/* ---- PLL ----------------------------------------------------------------------------------- */

#define PLL_LOCK_US 20   /* the model's lock time after power-up (docs/sim_rp2.md §4) */

struct pll {
	uint32_t cs, pwr, fbdiv, prim;
	uint64_t lock_at;            /* UINT64_MAX: not locking */
	uint8_t told;                /* the clocks know it locked */
};

static const struct rname pll_names[] = {
	{0x0, "CS"}, {0x4, "PWR"}, {0x8, "FBDIV_INT"}, {0xC, "PRIM"}, {0, NULL},
};

static int pll_vco_ok(struct cms *s, const struct pll *l, uint64_t *vco)
{
	uint32_t refdiv = l->cs & 0x3F;
	uint64_t ref = xosc_hz(s);
	if (!refdiv || l->fbdiv < 16 || l->fbdiv > 320 || !ref)
		return 0;
	*vco = ref / refdiv * l->fbdiv;
	return *vco >= 400000000u && *vco <= 1600000000u;
}

static uint64_t pll_out(struct cms_periph *p)
{
	struct pll *l = p->st;
	uint64_t vco;
	if (l->pwr & 0x29 || l->lock_at > now(p) || !pll_vco_ok(p->s, l, &vco))
		return 0;   /* pd, postdivpd or vcopd, or not locked */
	if (l->cs & 0x100)
		return xosc_hz(p->s) / (l->cs & 0x3F);
	uint32_t d1 = l->prim >> 16 & 7, d2 = l->prim >> 12 & 7;
	return d1 && d2 ? vco / (d1 * d2) : 0;
}

static void pll_relock(struct cms_periph *p)
{
	struct pll *l = p->st;
	uint64_t vco;
	if ((l->pwr & 0x21) == 0 && pll_vco_ok(p->s, l, &vco))
		l->lock_at = now(p) + cycles_of(p, PLL_LOCK_US, 1000000);
	else
		l->lock_at = UINT64_MAX;
	l->told = 0;
}

static void pll_reset(struct cms_periph *p)
{
	struct pll *l = p->st;
	l->cs = 1, l->pwr = 0x2D, l->fbdiv = 0, l->prim = 0x77000;
	l->lock_at = UINT64_MAX;
}

static int pll_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct pll *l = p->st;
	uint32_t o = off & ~3u;
	window(&o);
	if (held(p, o, 0))
		return 0;
	switch (o) {
	case 0x0: *v = (l->cs & 0x13F) | (l->lock_at <= now(p) ? 1u << 31 : 0); break;
	case 0x4: *v = l->pwr; break;
	case 0x8: *v = l->fbdiv; break;
	case 0xC: *v = l->prim; break;
	default: return unmodelled(p, o, NULL, 0);
	}
	*v = lane(*v, off, size);
	return 0;
}

static int pll_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct pll *l = p->st;
	bus_word(&off, size, &v);
	int w = window(&off);
	if (held(p, off, 1))
		return 0;
	uint32_t *r = off == 0x0 ? &l->cs : off == 0x4 ? &l->pwr : off == 0x8 ? &l->fbdiv
		: off == 0xC ? &l->prim : NULL;
	static const uint32_t bits[4] = {0x13F, 0x2D, 0xFFF, 0x77000};
	if (!r)
		return unmodelled(p, off, NULL, 1);
	uint32_t mask, val, old = *r;
	masked(w, v, old, &mask, &val);
	*r = merge(old, mask, val) & bits[off / 4];
	if ((off == 0x0 && (*r ^ old) & 0x3F) || off == 0x8 || (off == 0x4 && (*r ^ old) & 0x21))
		pll_relock(p);   /* the reference, the feedback or the VCO's power changed */
	clocks_update(p->s);
	return 0;
}

static uint64_t pll_next(struct cms_periph *p)
{
	struct pll *l = p->st;
	return l->lock_at > now(p) ? l->lock_at : UINT64_MAX;
}

static void pll_advance(struct cms_periph *p, uint64_t t)
{
	struct pll *l = p->st;
	if (l->lock_at <= t && !l->told) {
		l->told = 1;
		clocks_update(p->s);
	}
}

static const char *pll_reg(struct cms_periph *p, uint32_t off)
{
	(void)p;
	return name_in(pll_names, off & 0xFFF);
}

/* ---- the watchdog's tick ------------------------------------------------------------------------ */

/* The RP2040's tick generator is the watchdog's TICK register (layout 1);
 * the RP2350's watchdog has none, its ticks are TICKS' (below). */
struct watchdog {
	uint32_t ctrl, load, scratch[8];
	struct tickgen g;
	uint64_t ref_hz;
	/* its timer (layout 2, docs/sim_rp2.md §7.1): the count LOAD gave,
	 * and while ENABLE is set the tick it ends at (UINT64_MAX: stopped) */
	uint32_t count;
	uint64_t end_tick;
};

static struct tickgen *wd_gen(struct cms_periph *p, uint64_t *ref_hz);
static void wd_fire(struct cms_periph *p);

static const struct rname wd_names[] = {
	{0x00, "CTRL"}, {0x04, "LOAD"}, {0x08, "REASON"}, {0x0C, "SCRATCH0"}, {0x10, "SCRATCH1"},
	{0x14, "SCRATCH2"}, {0x18, "SCRATCH3"}, {0x1C, "SCRATCH4"}, {0x20, "SCRATCH5"},
	{0x24, "SCRATCH6"}, {0x28, "SCRATCH7"}, {0x2C, "TICK"}, {0, NULL},
};

/* Every timer's count starts again with its ticks (a reset resets both,
 * in BLOCKS' order, docs/sim_rp2.md §7). */
static void timers_restart(struct cms *s)
{
	for (int n = 0;; n++) {
		struct cms_periph *tp = cms_find_periph(s, "timer", n);
		if (!tp)
			break;
		timer_restart(tp);
	}
}

/* SCRATCH0..7 survive every reset the machine models: "Information
 * persists through soft reset of the chip"; only a chip-level reset or
 * the RUN pin clears them (datasheet §12.9.5), and a machine starts with
 * them 0. */
static void wd_reset(struct cms_periph *p)
{
	struct watchdog *d = p->st;
	uint64_t ref = d->ref_hz;
	uint32_t keep[8];
	memcpy(keep, d->scratch, sizeof keep);
	memset(d, 0, sizeof *d);
	memcpy(d->scratch, keep, sizeof keep);
	d->ref_hz = ref;
	d->end_tick = UINT64_MAX;
	d->g.on = !layout2(p);   /* TICK resets to 0x200: enabled, CYCLES 0 */
	d->g.t0 = now(p);
	timers_restart(p->s);
}

static int wd_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct watchdog *d = p->st;
	uint32_t o = off & ~3u;
	window(&o);
	if (o == 0x00) {
		*v = d->ctrl & ~0xFFFFFFu;
		if (layout2(p)) {   /* TIME: the count left */
			uint64_t hz = 0;
			struct tickgen *g = wd_gen(p, &hz);
			uint64_t k = gen_ticks(p->s, g, hz, now(p));
			*v |= d->end_tick == UINT64_MAX ? d->count : d->end_tick > k ? (uint32_t)(d->end_tick - k) : 0;
		}
	} else if (o == 0x04)
		*v = 0;
	else if (o == 0x08)
		*v = 0;   /* REASON: not a watchdog reset */
	else if (o >= 0x0C && o <= 0x28)
		*v = d->scratch[(o - 0x0C) / 4];
	else if (o == 0x2C && !layout2(p))
		*v = (d->g.cycles & 0x1FF) | (d->g.on ? 0x200u : 0) |
		     (gen_den(p->s, &d->g, d->ref_hz) ? 1u << 10 : 0);
	else
		return unmodelled(p, o, name_in(wd_names, o), 0);
	*v = lane(*v, off, size);
	return 0;
}

static int wd_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct watchdog *d = p->st;
	bus_word(&off, size, &v);
	int w = window(&off);
	uint32_t mask, val;
	if (off == 0x00) {
		masked(w, v, d->ctrl, &mask, &val);
		d->ctrl = merge(d->ctrl, mask, val);
		if (d->ctrl & 0x80000000u) {
			/* TRIGGER: the reset at once (docs/sim_rp2.md §7) */
			d->ctrl &= ~0x80000000u;
			cms_sys_reset(p->s, "watchdog");
			return 0;
		}
		uint64_t hz;
		struct tickgen *g = wd_gen(p, &hz);
		if ((d->ctrl & 0x40000000u) && !layout2(p)) {
			cms_fail(p->s, "WATCHDOG_CTRL: the RP2040 watchdog's timer (ENABLE) is not modelled");
		} else if ((d->ctrl & 0x40000000u) && d->end_tick == UINT64_MAX) {
			d->end_tick = gen_ticks(p->s, g, hz, now(p)) + d->count;
		} else if (!(d->ctrl & 0x40000000u) && d->end_tick != UINT64_MAX) {
			uint64_t k = gen_ticks(p->s, g, hz, now(p));
			d->count = d->end_tick > k ? (uint32_t)(d->end_tick - k) : 0;
			d->end_tick = UINT64_MAX;
		}
	} else if (off == 0x04) {
		d->load = v & 0xFFFFFF;
		d->count = d->load;   /* LOAD loads the counter (datasheet §12.9.3) */
		if (d->end_tick != UINT64_MAX) {
			uint64_t hz = 0;
			struct tickgen *g = wd_gen(p, &hz);
			d->end_tick = gen_ticks(p->s, g, hz, now(p)) + d->count;
		}
	} else if (off >= 0x0C && off <= 0x28) {
		uint32_t *r = &d->scratch[(off - 0x0C) / 4];
		masked(w, v, *r, &mask, &val);
		*r = merge(*r, mask, val);
	} else if (off == 0x2C && !layout2(p)) {
		uint32_t old = (d->g.cycles & 0x1FF) | (d->g.on ? 0x200u : 0);
		gen_rebase(p->s, &d->g, d->ref_hz, now(p));
		masked(w, v, old, &mask, &val);
		uint32_t t = merge(old, mask, val);
		d->g.cycles = t & 0x1FF;
		d->g.on = (t >> 9) & 1;
	} else {
		return unmodelled(p, off, name_in(wd_names, off), 1);
	}
	return 0;
}

static const char *wd_reg(struct cms_periph *p, uint32_t off)
{
	(void)p;
	return name_in(wd_names, off & 0xFFF);
}

/* ---- TICKS (the RP2350's tick generators) --------------------------------------------------------- */

/* Six generators of 1 µs ticks from clk_ref (datasheet §8.5): PROC0,
 * PROC1 (SysTick's references), TIMER0, TIMER1, WATCHDOG, RISCV, each a
 * CTRL (ENABLE, RUNNING), CYCLES and COUNT register 12 bytes apart. */
enum { NTICKGENS = 6 };
struct ticks {
	struct tickgen g[NTICKGENS];
	uint64_t ref_hz;
};

static const char *const tick_names[NTICKGENS] = {"PROC0", "PROC1", "TIMER0", "TIMER1", "WATCHDOG", "RISCV"};

static void ticks_reset(struct cms_periph *p)
{
	struct ticks *k = p->st;
	uint64_t ref = k->ref_hz;
	memset(k, 0, sizeof *k);
	k->ref_hz = ref;
	for (int i = 0; i < NTICKGENS; i++)
		k->g[i].t0 = now(p);
	timers_restart(p->s);
}

static int ticks_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct ticks *k = p->st;
	uint32_t o = off & ~3u;
	window(&o);
	uint32_t i = o / 12, r = o % 12;
	if (i >= NTICKGENS || r == 8)
		return unmodelled(p, o, NULL, 0);   /* COUNT: the down-counter is not modelled */
	if (r == 0)
		*v = k->g[i].on | (gen_den(p->s, &k->g[i], k->ref_hz) ? 2u : 0);
	else
		*v = k->g[i].cycles;
	*v = lane(*v, off, size);
	return 0;
}

static int ticks_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct ticks *k = p->st;
	bus_word(&off, size, &v);
	int w = window(&off);
	uint32_t i = off / 12, r = off % 12, mask, val;
	if (i >= NTICKGENS || r == 8)
		return unmodelled(p, off, NULL, 1);
	struct tickgen *g = &k->g[i];
	gen_rebase(p->s, g, k->ref_hz, now(p));
	if (r == 0) {
		masked(w, v, g->on, &mask, &val);
		g->on = merge(g->on, mask, val) & 1;
	} else {
		masked(w, v, g->cycles, &mask, &val);
		g->cycles = merge(g->cycles, mask, val) & 0x1FF;
	}
	return 0;
}

/* ---- PSM (docs/sim_rp2.md §7.2) ------------------------------------------------------------ */

/* The power-on state machine: WDSEL (0x8), which of its stages a watchdog
 * reset runs again, kept and read back (pico-sdk hardware/regs/psm.h: 25
 * bits, reset 0), and DONE (0xC), every stage done. FRCE_ON and FRCE_OFF
 * are not modelled. The watchdog's reset (§7, §7.1) resets the machine
 * whatever WDSEL says (docs/sim_rp2.md §7.2). */
struct psm {
	uint32_t wdsel;
};

static const struct rname psm_names[] = {
	{0x0, "FRCE_ON"}, {0x4, "FRCE_OFF"}, {0x8, "WDSEL"}, {0xC, "DONE"}, {0, NULL},
};

static void psm_reset(struct cms_periph *p)
{
	((struct psm *)p->st)->wdsel = 0;
}

static int psm_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	uint32_t o = off & ~3u;
	window(&o);
	if (o == 0x8)
		*v = lane(((struct psm *)p->st)->wdsel, off, size);
	else if (o == 0xC)
		*v = lane(0x01FFFFFFu, off, size);
	else
		return unmodelled(p, o, name_in(psm_names, o), 0);
	return 0;
}

static int psm_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct psm *d = p->st;
	bus_word(&off, size, &v);
	int w = window(&off);
	if (off != 0x8)
		return unmodelled(p, off, name_in(psm_names, off), 1);
	uint32_t mask, val;
	masked(w, v, d->wdsel, &mask, &val);
	d->wdsel = merge(d->wdsel, mask, val) & 0x01FFFFFFu;
	return 0;
}

static const char *psm_reg(struct cms_periph *p, uint32_t off)
{
	(void)p;
	return name_in(psm_names, off & 0xFFF);
}

const struct cms_periph_ops cms_psm_ops = {
	.kind = "psm", .state = sizeof(struct psm), .reset = psm_reset, .read = psm_read,
	.write = psm_write, .reg_name = psm_reg,
};

/* ---- the watchdog's timer (docs/sim_rp2.md §7.1) ------------------------------------------ */

/* Its tick: the RP2040's own generator, the RP2350's TICKS WATCHDOG. */
static struct tickgen *wd_gen(struct cms_periph *p, uint64_t *ref_hz)
{
	struct watchdog *d = p->st;
	struct cms_periph *t = layout2(p) ? cms_find_periph(p->s, "ticks", 0) : NULL;
	if (t) {
		struct ticks *k = t->st;
		*ref_hz = k->ref_hz;
		return &k->g[4];
	}
	*ref_hz = d->ref_hz;
	return &d->g;
}

static uint64_t wd_next(struct cms_periph *p)
{
	struct watchdog *d = p->st;
	if (d->end_tick == UINT64_MAX)
		return UINT64_MAX;
	uint64_t hz;
	struct tickgen *g = wd_gen(p, &hz);
	if (gen_ticks(p->s, g, hz, now(p)) >= d->end_tick)
		return now(p);
	return gen_tick_time(p->s, g, hz, d->end_tick);
}

static void wd_advance(struct cms_periph *p, uint64_t t)
{
	struct watchdog *d = p->st;
	uint64_t hz = 0;
	struct tickgen *g = wd_gen(p, &hz);
	if (d->end_tick != UINT64_MAX && gen_ticks(p->s, g, hz, t) >= d->end_tick) {
		d->end_tick = UINT64_MAX;
		d->count = 0;
		wd_fire(p);
	}
}

/* The boot ROM's watchdog boot vector (datasheet §5.2.4): SCRATCH4 the
 * magic 0xb007c0d3, SCRATCH5 the entry XORed with -0xb007c0d3, SCRATCH6
 * the stack pointer, SCRATCH7 the entry. The RP2350's (layout 2) one-shot
 * BOOTSEL boot is the entry 0xb007c0d3 with sp 2 (§5.2.4.1); any other
 * valid vector is not modelled. 1: the run stopped in BOOTSEL. */
#define WD_MAGIC 0xB007C0D3u
static int wd_vector(struct cms_periph *p, const char *by)
{
	struct watchdog *d = p->st;
	const uint32_t *sc = d->scratch;
	if (!layout2(p) || sc[4] != WD_MAGIC || (sc[7] ^ (0u - WD_MAGIC)) != sc[5])
		return 0;
	if (sc[7] != WD_MAGIC || sc[6] != 2) {
		cms_fail(p->s, "%s with the watchdog's boot vector to 0x%08" PRIx32 " (sp 0x%08" PRIx32 "): "
			 "only its BOOTSEL boot is modelled", by, sc[7], sc[6]);
		return 1;
	}
	cms_bootsel_vector(p->s, by, sc[2], sc[3]);
	return 1;
}

static void wd_fire(struct cms_periph *p)
{
	if (!wd_vector(p, "the watchdog's timer"))
		cms_sys_reset(p->s, "watchdog timer");
}

int rp2_boot_vector(struct cms *s, const char *by)
{
	struct cms_periph *p = cms_find_periph(s, "watchdog", 0);
	return p && wd_vector(p, by);
}

/* The boot ROM's reboot as it arms the watchdog when it returns
 * (pico-bootrom-rp2350 src/main/arm/varm_apis.c, s_varm_hx_reboot): the
 * timer stopped, p0 and p1 into SCRATCH2 and 3, the BOOTSEL vector into
 * SCRATCH4..7, LOAD delay_ms x 1000, the WATCHDOG tick started at 12
 * cycles when it is not running, ENABLE. -1 without a watchdog. */
int rp2_watchdog_reboot(struct cms *s, uint32_t delay_ms, uint32_t p0, uint32_t p1)
{
	struct cms_periph *p = cms_find_periph(s, "watchdog", 0);
	if (!p || !layout2(p))
		return -1;
	struct watchdog *d = p->st;
	uint64_t hz;
	struct tickgen *g = wd_gen(p, &hz);
	d->ctrl = 0;
	d->end_tick = UINT64_MAX;
	d->scratch[2] = p0, d->scratch[3] = p1;
	d->scratch[4] = WD_MAGIC;
	d->scratch[5] = WD_MAGIC ^ (0u - WD_MAGIC);
	d->scratch[6] = 2;
	d->scratch[7] = WD_MAGIC;
	d->load = d->count = (delay_ms * 1000u) & 0xFFFFFF;
	if (!g->on) {
		gen_rebase(s, g, hz, now(p));
		g->cycles = 12;
		g->on = 1;
	}
	d->ctrl = 0x40000000u;
	d->end_tick = gen_ticks(s, g, hz, now(p)) + d->count;
	return 0;
}

static const char *ticks_reg(struct cms_periph *p, uint32_t off)
{
	static char buf[24];
	(void)p;
	off &= 0xFFF;
	uint32_t i = off / 12, r = off % 12;
	if (i >= NTICKGENS)
		return NULL;
	snprintf(buf, sizeof buf, "%s_%s", tick_names[i], r == 0 ? "CTRL" : r == 4 ? "CYCLES" : "COUNT");
	return buf;
}

/* clk_ref changed: every generator's base moves to now. */
static void wd_set_ref(struct cms *s, uint64_t hz)
{
	struct cms_periph *p = cms_find_periph(s, "watchdog", 0);
	if (p && ((struct watchdog *)p->st)->ref_hz != hz) {
		struct watchdog *d = p->st;
		gen_rebase(s, &d->g, d->ref_hz, cms_now(s));
		d->ref_hz = hz;
	}
	struct cms_periph *t = cms_find_periph(s, "ticks", 0);
	if (t && ((struct ticks *)t->st)->ref_hz != hz) {
		struct ticks *k = t->st;
		for (int i = 0; i < NTICKGENS; i++)
			gen_rebase(s, &k->g[i], k->ref_hz, cms_now(s));
		k->ref_hz = hz;
	}
}

/* A timer's ticks: its TICKS generator (`tick`), or the watchdog's tick. */
static struct tickgen *timer_gen(struct cms_periph *timer, uint64_t *ref_hz)
{
	struct cms_periph *tk = cms_find_periph(timer->s, "ticks", 0);
	if (tk) {
		struct ticks *k = tk->st;
		uint32_t i = cms_param(timer, "tick", 2);
		*ref_hz = k->ref_hz;
		return &k->g[i < NTICKGENS ? i : 2];
	}
	struct cms_periph *w = cms_find_periph(timer->s, "watchdog", 0);
	if (w) {
		struct watchdog *d = w->st;
		*ref_hz = d->ref_hz;
		return &d->g;
	}
	return NULL;
}

static uint64_t ticks_at(struct cms_periph *timer, uint64_t t)
{
	uint64_t ref;
	struct tickgen *g = timer_gen(timer, &ref);
	return g ? gen_ticks(timer->s, g, ref, t) : 0;
}

static uint64_t tick_time(struct cms_periph *timer, uint64_t n)
{
	uint64_t ref;
	struct tickgen *g = timer_gen(timer, &ref);
	return g ? gen_tick_time(timer->s, g, ref, n) : UINT64_MAX;
}

/* ---- CLOCKS ----------------------------------------------------------------------------------------- */

#define CLK_NREGS (0xD4 / 4)   /* layout 2 ends at INTS, 0xd0 */
struct clocks {
	uint32_t r[CLK_NREGS];
	uint64_t sys_hz, ref_hz, peri_hz;
};

static const struct rname clk_names[] = {
	{0x30, "CLK_REF_CTRL"}, {0x34, "CLK_REF_DIV"}, {0x38, "CLK_REF_SELECTED"},
	{0x3C, "CLK_SYS_CTRL"}, {0x40, "CLK_SYS_DIV"}, {0x44, "CLK_SYS_SELECTED"},
	{0x48, "CLK_PERI_CTRL"}, {0x4C, "CLK_PERI_DIV"}, {0x50, "CLK_PERI_SELECTED"},
	{0x80, "FC0_REF_KHZ"}, {0x9C, "FC0_RESULT"}, {0, NULL},
};

static uint64_t pll_hz(struct cms *s, int n)
{
	struct cms_periph *p = cms_find_periph(s, "pll", n);
	return p ? pll_out(p) : 0;
}

/* A divider of INT.FRAC (8 fraction bits); INT 0 is 2^bits. */
static uint64_t divide(uint64_t hz, uint32_t div, unsigned intbits)
{
	uint64_t d = div >> 8 & ((1ull << intbits) - 1);
	if (!d)
		d = 1ull << intbits;
	d = d << 8 | (div & 0xFF);
	return hz * 256 / d;
}

static void clocks_update(struct cms *s)
{
	struct cms_periph *p = cms_find_periph(s, "clocks", 0);
	if (!p)
		return;
	struct clocks *c = p->st;
	int l2 = layout2(p);
	uint64_t rosc = cms_param(p, "rosc", 6500000), xosc = xosc_hz(s);
	uint64_t psys = pll_hz(s, 0), pusb = pll_hz(s, 1);
	uint32_t rc = c->r[0x30 / 4], sc = c->r[0x3C / 4], pc = c->r[0x48 / 4];
	uint64_t ref = (rc & 3) == 0 ? rosc : (rc & 3) == 2 ? xosc : l2 && (rc & 3) == 3 ? 32768
		     : (rc >> 5 & 3) == 0 ? pusb : 0;
	static const int aux_sys[8] = {1, 2, 3, 4, 0, 0, 0, 0};
	uint64_t srcs[5] = {0, psys, pusb, rosc, xosc};
	static const int aux_peri[8] = {5, 1, 2, 3, 4, 0, 0, 0};
	uint64_t sys, peri;
	if (!l2) {
		ref = divide(ref, c->r[0x34 / 4] & 0x300, 2);
		sys = sc & 1 ? srcs[aux_sys[sc >> 5 & 7]] : ref;
		sys = divide(sys, c->r[0x40 / 4], 24);
		uint64_t psrcs[6] = {0, psys, pusb, rosc, xosc, sys};
		peri = pc & 0x800 ? psrcs[aux_peri[pc >> 5 & 7]] : 0;
		if (c->r[0x4C / 4] >> 8)
			peri = divide(peri, c->r[0x4C / 4], 24);
	} else {
		/* layout 2: INT in bits 23:16 (clk_ref), INT.FRAC 16.16 (clk_sys),
		 * INT in 17:16 (clk_peri), each 0 meaning its largest */
		uint64_t ri = c->r[0x34 / 4] >> 16 & 0xFF;
		ref = ref / (ri ? ri : 256);
		sys = sc & 1 ? srcs[aux_sys[sc >> 5 & 7]] : ref;
		uint64_t sd = c->r[0x40 / 4];
		uint64_t si = (sd >> 16 ? sd >> 16 : 65536) << 16 | (sd & 0xFFFF);
		sys = sys * 65536 / si;
		uint64_t psrcs[6] = {0, psys, pusb, rosc, xosc, sys};
		peri = pc & 0x800 ? psrcs[aux_peri[pc >> 5 & 7]] : 0;
		uint64_t pi = c->r[0x4C / 4] >> 16 & 3;
		peri = peri / (pi ? pi : 4);
	}
	c->ref_hz = ref, c->peri_hz = peri;
	wd_set_ref(s, ref);
	if (sys != c->sys_hz) {
		c->sys_hz = sys;
		if (!sys)
			cms_fail(s, "clk_sys stopped: its source (CLK_SYS_CTRL 0x%08" PRIx32 ", CLK_REF_CTRL "
				 "0x%08" PRIx32 ") gives no clock", sc, rc);
		else
			cms_set_core_clock(s, sys);
	}
}

static void clocks_reset(struct cms_periph *p)
{
	struct clocks *c = p->st;
	memset(c, 0, sizeof *c);
	static const uint16_t divs[] = {0x04, 0x10, 0x1C, 0x28, 0x34, 0x40, 0x4C, 0x58, 0x64, 0x70};
	if (layout2(p)) {
		for (size_t k = 0; k < sizeof divs / sizeof divs[0]; k++)
			c->r[divs[k] / 4] = 0x10000;
		c->r[0x84 / 4] = 0xFF;   /* CLK_SYS_RESUS_CTRL */
	} else {
		for (size_t k = 0; k < sizeof divs / sizeof divs[0]; k++)
			c->r[divs[k] / 4] = 0x100;
		c->r[0x78 / 4] = 0xFF;
		c->r[0x88 / 4] = 0x1FFFFFF, c->r[0x8C / 4] = 1, c->r[0x90 / 4] = 8;
		c->r[0xA0 / 4] = c->r[0xA8 / 4] = 0xFFFFFFFFu;
		c->r[0xA4 / 4] = c->r[0xAC / 4] = 0x7FFF;
	}
	c->sys_hz = cms_core_clock(p->s);
	clocks_update(p->s);
}

/* Layout 2's registers after the dividers: DFTCLK controls (0x78..0x80),
 * RESUS (0x84, 0x88), the frequency counter (0x8c..0xa8), WAKE_EN,
 * SLEEP_EN, ENABLED, the interrupts (0xac..0xd0). 0: a plain register,
 * 1: read-only 0, 2: not modelled, 3: ENABLED, 4: RESUS_CTRL. */
static int clk2_kind(uint32_t o)
{
	if (o == 0x88)
		return 1;
	if (o >= 0x8C && o <= 0xA8)
		return 2;
	if (o == 0xBC || o == 0xC0)
		return 3;
	if (o == 0x84)
		return 4;
	return o < CLK_NREGS * 4 ? 0 : 2;
}

static int clocks_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct clocks *c = p->st;
	uint32_t o = off & ~3u;
	window(&o);
	if (layout2(p) && o >= 0x78) {
		switch (clk2_kind(o)) {
		case 0: case 4: *v = c->r[o / 4]; break;
		case 1: *v = 0; break;
		case 3: *v = c->r[o / 4 - 4]; break;   /* ENABLED: what WAKE_EN enables */
		default: return unmodelled(p, o, name_in(clk_names, o), 0);
		}
		*v = lane(*v, off, size);
		return 0;
	}
	if (o >= 0x80 && o <= 0x9C)
		return unmodelled(p, o, name_in(clk_names, o), 0);   /* the frequency counter */
	if (o == 0x38)
		*v = 1u << (c->r[0x30 / 4] & 3);
	else if (o == 0x44)
		*v = 1u << (c->r[0x3C / 4] & 1);
	else if (o < 0x78 && o % 12 == 8)
		*v = 1;   /* the other SELECTED registers: no glitchless mux */
	else if (o == 0x7C || o == 0xB8 || o == 0xC4)
		*v = 0;   /* no resus */
	else if (o == 0xB0 || o == 0xB4)
		*v = c->r[o / 4 - 4];   /* ENABLED: what WAKE_EN enables */
	else if (o < 0xC8)
		*v = c->r[o / 4];
	else
		return unmodelled(p, o, NULL, 0);
	*v = lane(*v, off, size);
	return 0;
}

static int clocks_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct clocks *c = p->st;
	bus_word(&off, size, &v);
	int w = window(&off);
	uint32_t mask, val;
	if (layout2(p) && off >= 0x78) {
		int k = clk2_kind(off);
		if (k == 2)
			return unmodelled(p, off, name_in(clk_names, off), 1);
		if (k == 1 || k == 3)
			return 0;   /* read-only */
		masked(w, v, c->r[off / 4], &mask, &val);
		c->r[off / 4] = merge(c->r[off / 4], mask, val);
		if (k == 4 && c->r[off / 4] & 0x1000)
			cms_fail(p->s, "CLK_SYS_RESUS_CTRL: forcing a resus is not modelled");
		return 0;
	}
	if ((off >= 0x80 && off <= 0x9C) || off >= 0xC8)
		return unmodelled(p, off, name_in(clk_names, off), 1);
	if ((off < 0x78 && off % 12 == 8) || off == 0x7C || off == 0xB0 || off == 0xB4 ||
	    off == 0xB8 || off == 0xC4)
		return 0;   /* read-only */
	masked(w, v, c->r[off / 4], &mask, &val);
	c->r[off / 4] = merge(c->r[off / 4], mask, val);
	if (off == 0x78 && c->r[off / 4] & 0x1000)
		cms_fail(p->s, "CLK_SYS_RESUS_CTRL: forcing a resus is not modelled");
	clocks_update(p->s);
	return 0;
}

static void clocks_report(struct cms_periph *p, FILE *out)
{
	struct clocks *c = p->st;
	fprintf(out, "clocks    clk_sys %" PRIu64 " Hz, clk_ref %" PRIu64 " Hz, clk_peri %" PRIu64 " Hz\n",
		c->sys_hz, c->ref_hz, c->peri_hz);
}

static const char *clocks_reg(struct cms_periph *p, uint32_t off)
{
	(void)p;
	return name_in(clk_names, off & 0xFFF);
}

static uint64_t peri_hz(struct cms *s)
{
	struct cms_periph *p = cms_find_periph(s, "clocks", 0);
	return p ? ((struct clocks *)p->st)->peri_hz : cms_clock(s);
}

/* ---- TIMER ------------------------------------------------------------------------------------------- */

/* The 64-bit microsecond counter: its tick generator's ticks + offset,
 * frozen while paused; four alarms on its low word. */
struct timer {
	uint64_t offset, frozen;
	uint32_t hw, latch, alarm[4], armed, intr, inte, intf, pause, dbgpause;
	int irq;
	uint64_t fired;
	uint64_t seen;               /* the ticks up to which the alarms were compared */
};

static const struct rname timer_names[] = {
	{0x00, "TIMEHW"}, {0x04, "TIMELW"}, {0x08, "TIMEHR"}, {0x0C, "TIMELR"}, {0x10, "ALARM0"},
	{0x14, "ALARM1"}, {0x18, "ALARM2"}, {0x1C, "ALARM3"}, {0x20, "ARMED"}, {0x24, "TIMERAWH"},
	{0x28, "TIMERAWL"}, {0x2C, "DBGPAUSE"}, {0x30, "PAUSE"}, {0x34, "INTR"}, {0x38, "INTE"},
	{0x3C, "INTF"}, {0x40, "INTS"}, {0, NULL},
};

/* Layout 2 puts LOCKED and SOURCE at 0x34 and 0x38 and the interrupt
 * registers after them: the offset in layout 1's terms, or 0x1000 for
 * LOCKED, 0x1004 for SOURCE. */
static uint32_t timer_off(const struct cms_periph *p, uint32_t o)
{
	if (!layout2(p) || o < 0x34)
		return o;
	return o == 0x34 ? 0x1000 : o == 0x38 ? 0x1004 : o <= 0x48 ? o - 8 : 0x2000;
}

static uint64_t raw_ticks(struct cms_periph *p)
{
	return ticks_at(p, cms_now(p->s));
}

static uint64_t timer_count(struct cms_periph *p)
{
	struct timer *t = p->st;
	return t->pause & 1 ? t->frozen : raw_ticks(p) + t->offset;
}

static void timer_line(struct cms_periph *p)
{
	struct timer *t = p->st;
	uint32_t ints = (t->intr | t->intf) & t->inte;
	for (int k = 0; k < 4; k++)
		cms_irq_level(p->s, t->irq + k, (int)(ints >> k & 1));
}

static int timer_init(struct cms_periph *p)
{
	struct timer *t = p->st;
	uint32_t irq = cms_param(p, "irq", 0);
	if (irq + 4 > CM_MAX_IRQS) {
		error_plain("timer %s: its four alarms' interrupts start at irq, below %d", p->cfg->name,
			    CM_MAX_IRQS - 3);
		return -1;
	}
	t->irq = (int)irq;
	return 0;
}

static void timer_restart(struct cms_periph *p)
{
	struct timer *t = p->st;
	if (t->pause & 1)
		return;
	t->seen = raw_ticks(p);
	t->offset = (uint64_t)0 - t->seen;
}

static void timer_reset(struct cms_periph *p)
{
	struct timer *t = p->st;
	int irq = t->irq;
	uint64_t fired = t->fired;
	memset(t, 0, sizeof *t);
	t->irq = irq, t->fired = fired;
	t->dbgpause = 7;
	t->seen = raw_ticks(p);
	t->offset = (uint64_t)0 - t->seen;
	timer_line(p);
}

static int timer_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct timer *t = p->st;
	uint32_t o = off & ~3u;
	window(&o);
	if (held(p, o, 0))
		return 0;
	uint64_t c = timer_count(p);
	switch (timer_off(p, o)) {
	case 0x08: *v = t->latch; break;
	case 0x0C: *v = (uint32_t)c; t->latch = (uint32_t)(c >> 32); break;
	case 0x10: case 0x14: case 0x18: case 0x1C: *v = t->alarm[(o - 0x10) / 4]; break;
	case 0x20: *v = t->armed; break;
	case 0x24: *v = (uint32_t)(c >> 32); break;
	case 0x28: *v = (uint32_t)c; break;
	case 0x2C: *v = t->dbgpause; break;
	case 0x30: *v = t->pause; break;
	case 0x34: *v = t->intr; break;
	case 0x38: *v = t->inte; break;
	case 0x3C: *v = t->intf; break;
	case 0x40: *v = (t->intr | t->intf) & t->inte; break;
	case 0x00: case 0x04: *v = 0; break;   /* write-only */
	case 0x1000: case 0x1004: *v = 0; break;   /* LOCKED, SOURCE: unlocked, the tick */
	default: return unmodelled(p, o, NULL, 0);
	}
	*v = lane(*v, off, size);
	return 0;
}

static int timer_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct timer *t = p->st;
	bus_word(&off, size, &v);
	int w = window(&off);
	if (held(p, off, 1))
		return 0;
	uint32_t mask, val, old;
	switch (timer_off(p, off)) {
	case 0x00: t->hw = v; break;
	case 0x04: {
		uint64_t c = (uint64_t)t->hw << 32 | v;
		if (t->pause & 1)
			t->frozen = c;
		t->offset = c - raw_ticks(p);
		break;
	}
	case 0x10: case 0x14: case 0x18: case 0x1C: {
		int k = (int)(off - 0x10) / 4;
		masked(w, v, old = t->alarm[k], &mask, &val);
		t->alarm[k] = merge(old, mask, val);
		t->armed |= 1u << k;
		break;
	}
	case 0x20: masked(w, v, 0, &mask, &val); t->armed &= ~(mask & val & 0xF); break;
	case 0x2C: masked(w, v, old = t->dbgpause, &mask, &val); t->dbgpause = merge(old, mask, val) & 6; break;
	case 0x30: {
		masked(w, v, old = t->pause, &mask, &val);
		uint32_t np = merge(old, mask, val) & 1;
		if (np && !(t->pause & 1))
			t->frozen = timer_count(p);
		else if (!np && (t->pause & 1))
			t->offset = t->frozen - raw_ticks(p);
		t->pause = np;
		break;
	}
	case 0x34: masked(w, v, 0, &mask, &val); t->intr &= ~(mask & val & 0xF); break;
	case 0x38: masked(w, v, old = t->inte, &mask, &val); t->inte = merge(old, mask, val) & 0xF; break;
	case 0x3C: masked(w, v, old = t->intf, &mask, &val); t->intf = merge(old, mask, val) & 0xF; break;
	case 0x08: case 0x0C: case 0x24: case 0x28: case 0x40: break;   /* read-only */
	case 0x1000:
		if (v & 1)
			cms_fail(p->s, "%s_LOCKED: locking the timer is not modelled", p->cfg->name);
		break;
	case 0x1004:
		if (v & 1)
			cms_fail(p->s, "%s_SOURCE: counting clk_sys is not modelled (the tick only)", p->cfg->name);
		break;
	default: return unmodelled(p, off, NULL, 1);
	}
	timer_line(p);
	return 0;
}

/* The tick at which alarm k next matches: the first after the ones
 * already compared whose count's low word equals it (a full wrap ahead
 * when the count equals it now, as on the part). 0: never. */
static uint64_t alarm_tick(struct cms_periph *p, int k)
{
	struct timer *t = p->st;
	if (!(t->armed >> k & 1) || (t->pause & 1))
		return 0;
	uint32_t d = t->alarm[k] - (uint32_t)(t->seen + t->offset);
	return t->seen + (d ? d : UINT64_C(0x100000000));
}

static uint64_t timer_next(struct cms_periph *p)
{
	uint64_t n = UINT64_MAX;
	for (int k = 0; k < 4; k++) {
		uint64_t a = alarm_tick(p, k), at = a ? tick_time(p, a) : UINT64_MAX;
		if (at < n)
			n = at;
	}
	return n;
}

static void timer_advance(struct cms_periph *p, uint64_t at)
{
	struct timer *t = p->st;
	uint64_t ticks = ticks_at(p, at);
	int changed = 0;
	for (int k = 0; k < 4; k++) {
		uint64_t a = alarm_tick(p, k);
		if (a && a <= ticks) {
			t->armed &= ~(1u << k);
			t->intr |= 1u << k;
			t->fired++;
			changed = 1;
		}
	}
	t->seen = ticks;
	if (changed)
		timer_line(p);
}

static void timer_report(struct cms_periph *p, FILE *out)
{
	struct timer *t = p->st;
	uint64_t c = timer_count(p);
	if (layout2(p))
		fprintf(out, "timer     %s: %" PRIu64 " us counted, %" PRIu64 " alarm%s fired\n", p->cfg->name, c,
			t->fired, t->fired == 1 ? "" : "s");
	else
		fprintf(out, "timer     %" PRIu64 " us counted, %" PRIu64 " alarm%s fired\n", c, t->fired,
			t->fired == 1 ? "" : "s");
}

static const char *timer_reg(struct cms_periph *p, uint32_t off)
{
	off &= 0xFFF;
	uint32_t o = timer_off(p, off);
	return o == 0x1000 ? "LOCKED" : o == 0x1004 ? "SOURCE" : name_in(timer_names, o);
}

/* ---- PADS ---------------------------------------------------------------------------------------- */

/* Layout 2 has 48 GPIO pads (the RP2350B's; pins beyond NPINS keep their
 * register and drive nothing), SWCLK and SWD after them, and ISO (bit 8),
 * set at reset: an isolated pad neither drives nor reads its pin until
 * the program clears it (docs/sim_rp2.md §12). */
enum { NPADS = 48 };
struct pads {
	uint32_t volt, gpio[NPADS], swclk, swd;
	uint8_t l2;
};

static void pads_reset(struct cms_periph *p)
{
	struct pads *d = p->st;
	d->volt = 0;
	d->l2 = (uint8_t)layout2(p);
	for (int k = 0; k < NPADS; k++)
		d->gpio[k] = d->l2 ? 0x116 : 0x56;
	d->swclk = d->l2 ? 0x5A : 0xDA, d->swd = 0x5A;
	iobank_update(p->s);
}

static uint32_t *pad_reg(struct pads *d, uint32_t off)
{
	uint32_t n = d->l2 ? NPADS : NPINS;
	if (off == 0)
		return &d->volt;
	if (off >= 4 && off < 4 + 4 * n)
		return &d->gpio[(off - 4) / 4];
	if (d->l2)
		return off == 0xC4 ? &d->swclk : off == 0xC8 ? &d->swd : NULL;
	return off == 0x7C ? &d->swclk : off == 0x80 ? &d->swd : NULL;
}

static int pads_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	uint32_t o = off & ~3u;
	window(&o);
	if (held(p, o, 0))
		return 0;
	uint32_t *r = pad_reg(p->st, o);
	if (!r)
		return unmodelled(p, o, NULL, 0);
	*v = lane(*r, off, size);
	return 0;
}

static int pads_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	bus_word(&off, size, &v);
	int w = window(&off);
	if (held(p, off, 1))
		return 0;
	uint32_t *r = pad_reg(p->st, off), mask, val;
	if (!r)
		return unmodelled(p, off, NULL, 1);
	masked(w, v, *r, &mask, &val);
	*r = merge(*r, mask, val) & (off ? (((struct pads *)p->st)->l2 ? 0x1FFu : 0xFFu) : 1u);
	iobank_update(p->s);
	rp2_pio_inputs(p->s);
	/* a pull or the input enable changed: the inputs the IO bank latches
	 * its levels and edges from (§5) */
	struct cms_periph *bank = cms_find_periph(p->s, "iobank", 0);
	if (bank)
		iobank_inputs(bank);
	return 0;
}

static const char *pads_reg(struct cms_periph *p, uint32_t off)
{
	static char buf[16];
	off &= 0xFFF;
	if (off == 0)
		return "VOLTAGE_SELECT";
	int l2 = layout2(p);
	if (off >= 4 && off < 4 + 4u * (l2 ? NPADS : NPINS)) {
		snprintf(buf, sizeof buf, "GPIO%u", (unsigned)(off - 4) / 4);
		return buf;
	}
	if (l2)
		return off == 0xC4 ? "SWCLK" : off == 0xC8 ? "SWD" : NULL;
	return off == 0x7C ? "SWCLK" : off == 0x80 ? "SWD" : NULL;
}

/* ---- SIO ---------------------------------------------------------------------------------------------- */

enum { FIFO_DEPTH = 8 };

struct divider {
	uint32_t dividend, divisor, quot, rem;
	uint8_t dirty;
	uint64_t ready_at;
};

struct sio {
	uint32_t out, oe, hi_out, hi_oe;
	uint32_t fifo[2][FIFO_DEPTH];   /* fifo[k]: core k's RX, written by the other */
	uint8_t head[2], n[2], wof[2], roe[2];
	uint32_t locks;
	struct divider div[2];
	int irq;
	/* the held core's bootrom (§6): the handshake's step and words */
	uint8_t seq;
	uint32_t vt, sp;
	int launched;
	uint64_t launch_t;
	uint32_t launch_vt, launch_sp, launch_pc;
	uint64_t words[2];          /* words each core wrote to the FIFO */
};

static const struct rname sio_names[] = {
	{0x000, "CPUID"}, {0x004, "GPIO_IN"}, {0x008, "GPIO_HI_IN"}, {0x010, "GPIO_OUT"},
	{0x014, "GPIO_OUT_SET"}, {0x018, "GPIO_OUT_CLR"}, {0x01C, "GPIO_OUT_XOR"}, {0x020, "GPIO_OE"},
	{0x024, "GPIO_OE_SET"}, {0x028, "GPIO_OE_CLR"}, {0x02C, "GPIO_OE_XOR"}, {0x030, "GPIO_HI_OUT"},
	{0x034, "GPIO_HI_OUT_SET"}, {0x038, "GPIO_HI_OUT_CLR"}, {0x03C, "GPIO_HI_OUT_XOR"},
	{0x040, "GPIO_HI_OE"}, {0x044, "GPIO_HI_OE_SET"}, {0x048, "GPIO_HI_OE_CLR"},
	{0x04C, "GPIO_HI_OE_XOR"}, {0x050, "FIFO_ST"}, {0x054, "FIFO_WR"}, {0x058, "FIFO_RD"},
	{0x05C, "SPINLOCK_ST"}, {0x060, "DIV_UDIVIDEND"}, {0x064, "DIV_UDIVISOR"},
	{0x068, "DIV_SDIVIDEND"}, {0x06C, "DIV_SDIVISOR"}, {0x070, "DIV_QUOTIENT"},
	{0x074, "DIV_REMAINDER"}, {0x078, "DIV_CSR"}, {0x080, "INTERP0_ACCUM0"}, {0, NULL},
};

/* Each core's FIFO interrupt: irq + core, or on layout 2 irq at each
 * core's own NVIC (the RP2350's SIO_IRQ_FIFO). */
static void sio_line(struct cms_periph *p)
{
	struct sio *o = p->st;
	int l2 = layout2(p);
	for (int k = 0; k < 2; k++)
		cms_irq_level_core(p->s, k, o->irq + (l2 ? 0 : k), o->n[k] || o->wof[k] || o->roe[k]);
}

/* Layout 2 interleaves the GPIO registers (GPIO_OUT, GPIO_HI_OUT,
 * GPIO_OUT_SET, GPIO_HI_OUT_SET, ...) and has no divider: an offset in
 * layout 1's terms, the divider's (0x60..0x7c) marked by 0x10000. */
static uint32_t sio_off(const struct cms_periph *p, uint32_t off)
{
	if (!layout2(p))
		return off;
	if (off >= 0x10 && off < 0x50) {
		uint32_t hi = off & 4, grp = (off - 0x10) / 0x20, op = (off - 0x10) % 0x20 / 8;
		return (hi ? 0x30u : 0x10u) + grp * 0x10 + op * 4;
	}
	return off >= 0x60 && off < 0x80 ? off | 0x10000 : off;
}

static int sio_init(struct cms_periph *p)
{
	struct sio *o = p->st;
	uint32_t irq = cms_param(p, "irq", 0);
	if (irq + 2 > CM_MAX_IRQS) {
		error_plain("sio %s: its two FIFO interrupts start at irq, below %d", p->cfg->name,
			    CM_MAX_IRQS - 1);
		return -1;
	}
	o->irq = (int)irq;
	return 0;
}

static void sio_reset(struct cms_periph *p)
{
	struct sio *o = p->st;
	int irq = o->irq;
	memset(o, 0, sizeof *o);
	o->irq = irq;
	iobank_update(p->s);
	sio_line(p);
}

/* Core 1 held by the boot ROM again (a warm reset, §3): the handshake
 * starts from its first word. */
static void sio_held_again(struct cms_periph *p)
{
	struct sio *o = p->st;
	o->seq = 0;
	o->launched = 0;
}

static void fifo_push(struct sio *o, int k, uint32_t v)
{
	o->fifo[k][(o->head[k] + o->n[k]) % FIFO_DEPTH] = v;
	o->n[k]++;
}

/* The held core's bootrom (datasheet §2.8.2): it echoes every word core 0
 * sends and takes the sequence 0, 0, 1, vector table, stack pointer,
 * entry; then the core starts there. A 0 starts the sequence again. */
static void bootrom_word(struct cms_periph *p, uint32_t w)
{
	struct sio *o = p->st;
	if (o->n[0] < FIFO_DEPTH)
		fifo_push(o, 0, w);   /* the echo */
	if (o->seq < 3) {
		if (w == 0)
			o->seq = o->seq == 1 ? 2 : 1;
		else
			o->seq = o->seq == 2 && w == 1 ? 3 : 0;
		return;
	}
	if (o->seq == 3) {
		o->vt = w, o->seq = 4;
	} else if (o->seq == 4) {
		o->sp = w, o->seq = 5;
	} else {
		o->seq = 0;
		o->launched = 1;
		o->launch_t = now(p);
		o->launch_vt = o->vt, o->launch_sp = o->sp, o->launch_pc = w;
		cms_core_start(p->s, 1, w, o->sp);
		if (cms_core_rv(p->s, 1))
			cms_rv_set_mtvec(p->s, 1, o->vt);   /* a Hazard3 core: mtvec (datasheet §5.3) */
		else
			cms_store(p->s, 1, 0xE000ED08u, o->vt);   /* VTOR */
	}
}

static uint32_t div_read(struct cms_periph *p, struct divider *d, uint32_t off)
{
	int ready = now(p) >= d->ready_at;
	if (off == 0x78)
		return (uint32_t)ready | (uint32_t)d->dirty << 1;
	if (!ready) {
		cms_fail(p->s, "SIO %s read before DIV_CSR.READY: the hardware divider takes 8 cycles "
			 "after its operands are written", off == 0x70 ? "DIV_QUOTIENT" : "DIV_REMAINDER");
		return 0;
	}
	if (off == 0x70)
		d->dirty = 0;
	return off == 0x70 ? d->quot : off == 0x74 ? d->rem : off == 0x60 || off == 0x68 ? d->dividend
		: d->divisor;
}

static void div_start(struct cms_periph *p, struct divider *d, int is_signed)
{
	uint32_t a = d->dividend, b = d->divisor;
	if (!b) {
		d->quot = is_signed && (int32_t)a < 0 ? 1 : 0xFFFFFFFFu;
		d->rem = a;
	} else if (is_signed) {
		int64_t q = (int64_t)(int32_t)a / (int32_t)b;
		d->quot = (uint32_t)q;
		d->rem = (uint32_t)((int64_t)(int32_t)a - q * (int32_t)b);
	} else {
		d->quot = a / b, d->rem = a % b;
	}
	d->dirty = 1;
	d->ready_at = now(p) + cycles_of(p, 8, cms_core_clock(p->s));
}

static int sio_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct sio *o = p->st;
	int core = cms_core(p->s);
	if (size != 4 || (off & 3)) {
		cms_fail(p->s, "a %u-byte access to SIO at 0x%08" PRIx32 ": the SIO takes words only", size,
			 p->cfg->base + off);
		return 0;
	}
	uint32_t raw = off;
	off = sio_off(p, off);
	if (off & 0x10000)
		return unmodelled(p, raw, NULL, 0);
	switch (off) {
	case 0x000: *v = (uint32_t)core; break;
	case 0x004: {
		struct cms_periph *b = cms_find_periph(p->s, "iobank", 0);
		*v = b ? rp2_inputs(b) : 0;
		break;
	}
	case 0x008: *v = 0; break;   /* the QSPI pins are not modelled */
	case 0x010: *v = o->out; break;
	case 0x020: *v = o->oe; break;
	case 0x030: *v = o->hi_out; break;
	case 0x040: *v = o->hi_oe; break;
	case 0x050:
		*v = (o->n[core] ? 1u : 0) | (o->n[1 - core] < FIFO_DEPTH ? 2u : 0) |
		     (uint32_t)o->wof[core] << 2 | (uint32_t)o->roe[core] << 3;
		break;
	case 0x058:
		if (!o->n[core]) {
			o->roe[core] = 1;
			*v = 0;
		} else {
			*v = o->fifo[core][o->head[core]];
			o->head[core] = (uint8_t)((o->head[core] + 1) % FIFO_DEPTH);
			o->n[core]--;
		}
		sio_line(p);
		break;
	case 0x05C: *v = o->locks; break;
	case 0x060: case 0x064: case 0x068: case 0x06C: case 0x070: case 0x074: case 0x078:
		*v = div_read(p, &o->div[core], off);
		break;
	default:
		if (off >= 0x100 && off < 0x180) {
			uint32_t b = 1u << ((off - 0x100) / 4);
			*v = o->locks & b ? 0 : b;
			o->locks |= b;
			break;
		}
		if ((off >= 0x14 && off <= 0x4C && (off & 0xF) != 0) || off == 0x054) {
			*v = 0;   /* write-only */
			break;
		}
		return unmodelled(p, off, name_in(sio_names, off), 0);
	}
	return 0;
}

static int sio_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct sio *o = p->st;
	int core = cms_core(p->s);
	if (size != 4 || (off & 3)) {
		cms_fail(p->s, "a %u-byte access to SIO at 0x%08" PRIx32 ": the SIO takes words only", size,
			 p->cfg->base + off);
		return 0;
	}
	uint32_t raw = off;
	off = sio_off(p, off);
	if (off & 0x10000)
		return unmodelled(p, raw, NULL, 1);
	if (off >= 0x10 && off <= 0x4C) {
		uint32_t *r = off < 0x20 ? &o->out : off < 0x30 ? &o->oe : off < 0x40 ? &o->hi_out : &o->hi_oe;
		uint32_t m = off < 0x30 ? 0x3FFFFFFFu : 0x3F;
		switch (off & 0xC) {
		case 0x0: *r = v & m; break;
		case 0x4: *r |= v & m; break;
		case 0x8: *r &= ~v; break;
		default: *r ^= v & m; break;
		}
		iobank_update(p->s);
		return 0;
	}
	struct divider *d = &o->div[core];
	switch (off) {
	case 0x050:
		if (v & 4)
			o->wof[core] = 0;
		if (v & 8)
			o->roe[core] = 0;
		break;
	case 0x054:
		o->words[core]++;
		if (core == 0 && !o->launched && cms_core_held(p->s, 1))
			bootrom_word(p, v);
		else if (o->n[1 - core] == FIFO_DEPTH)
			o->wof[core] = 1;
		else
			fifo_push(o, 1 - core, v);
		break;
	case 0x060: case 0x068: d->dividend = v; div_start(p, d, off == 0x068); break;
	case 0x064: case 0x06C: d->divisor = v; div_start(p, d, off == 0x06C); break;
	case 0x070: d->quot = v; d->dirty = 1; d->ready_at = now(p); break;
	case 0x074: d->rem = v; d->dirty = 1; d->ready_at = now(p); break;
	case 0x000: case 0x004: case 0x008: case 0x058: case 0x05C: case 0x078: break;   /* read-only */
	default:
		if (off >= 0x100 && off < 0x180) {
			o->locks &= ~(1u << ((off - 0x100) / 4));
			break;
		}
		return unmodelled(p, off, name_in(sio_names, off), 1);
	}
	sio_line(p);
	return 0;
}

static void sio_report(struct cms_periph *p, FILE *out)
{
	struct sio *o = p->st;
	if (o->launched)
		fprintf(out, "sio       core 1 launched at %" PRIu64 " by the bootrom's handshake (vector table "
			"0x%08" PRIx32 ", sp 0x%08" PRIx32 ", entry 0x%08" PRIx32 ")\n", o->launch_t,
			o->launch_vt, o->launch_sp, o->launch_pc);
	if (o->words[0] || o->words[1])
		fprintf(out, "sio       fifo: core 0 wrote %" PRIu64 " word%s, core 1 %" PRIu64 "\n", o->words[0],
			o->words[0] == 1 ? "" : "s", o->words[1]);
}

static const char *sio_reg(struct cms_periph *p, uint32_t off)
{
	static char buf[16];
	off = sio_off(p, off);
	if (off & 0x10000)
		return NULL;
	if (off >= 0x100 && off < 0x180) {
		snprintf(buf, sizeof buf, "SPINLOCK%u", (unsigned)(off - 0x100) / 4);
		return buf;
	}
	return name_in(sio_names, off);
}

/* ---- PL011 UART ------------------------------------------------------------------------------------------ */

enum { UART_FIFO = 32, UART_LOG = 256 };

struct pl011 {
	uint32_t ibrd, fbrd, lcr_h, cr, ifls, imsc, ris, dmacr, ilpr, rsr;
	uint16_t tx[UART_FIFO], rx[UART_FIFO];
	uint8_t txh, txn, rxh, rxn;
	/* the transmitter: a frame of nbits levels from t0 */
	uint8_t tx_busy, frame[12], nbits, line;
	uint64_t tx_t0;
	uint8_t tx_bit;
	/* the frame's start bit is not on the TX pin yet: a store started the
	 * frame, and the pin falls at the end of its instruction; the frame
	 * waits for it (docs/sim_rp2.md §8) */
	uint8_t tx_edge;
	/* the receiver */
	uint8_t rx_busy, rx_bit, rx_level;
	uint16_t rx_shift;
	uint64_t rx_t0, rx_last;
	int irq, unit;
	uint8_t log[UART_LOG];
	uint32_t nlog, sent, received;
	/* the DMA request lines (sim_dma.h): their DREQ number (TX; RX the
	 * next, -1 none), levels and subscriber */
	int dreq;
	uint8_t dreq_lv;
	cms_dreq_fn dreq_fn;
	void *dreq_ctx;
};

static const struct rname uart_names[] = {
	{0x00, "DR"}, {0x04, "RSR"}, {0x18, "FR"}, {0x20, "ILPR"}, {0x24, "IBRD"}, {0x28, "FBRD"},
	{0x2C, "LCR_H"}, {0x30, "CR"}, {0x34, "IFLS"}, {0x38, "IMSC"}, {0x3C, "RIS"}, {0x40, "MIS"},
	{0x44, "ICR"}, {0x48, "DMACR"}, {0, NULL},
};

static int fifo_cap(const struct pl011 *u)
{
	return u->lcr_h & 0x10 ? UART_FIFO : 1;
}

/* Time-base cycles of bit k of a frame: 16 x (IBRD + FBRD / 64) cycles
 * of clk_peri per bit. */
static uint64_t bit_at(struct cms_periph *p, uint64_t t0, uint32_t k)
{
	struct pl011 *u = p->st;
	uint64_t hz = peri_hz(p->s), div = 64ull * u->ibrd + u->fbrd;
	if (!hz || !div)
		return UINT64_MAX;
	return t0 + simc_muldiv((uint64_t)k * 16 * div, cms_clock(p->s), 64 * hz);
}

/* The middle of bit k of a frame from t0, where the receiver samples. */
static uint64_t mid_at(struct cms_periph *p, uint64_t t0, uint32_t k)
{
	struct pl011 *u = p->st;
	uint64_t hz = peri_hz(p->s), div = 64ull * u->ibrd + u->fbrd;
	if (!hz || !div)
		return UINT64_MAX;
	return t0 + simc_muldiv((uint64_t)(2 * k + 1) * 8 * div, cms_clock(p->s), 64 * hz);
}

static int uart_on(const struct pl011 *u, uint32_t bit)
{
	return (u->cr & 1) && (u->cr & bit);
}

static void uart_line(struct cms_periph *p)
{
	struct pl011 *u = p->st;
	int cap = fifo_cap(u);
	static const int frac[8] = {4, 8, 16, 24, 28, 28, 28, 28};   /* of 32: 1/8 .. 7/8 */
	int txl = cap == 1 ? 0 : frac[u->ifls & 7], rxl = cap == 1 ? 1 : frac[u->ifls >> 3 & 7];
	uint32_t ris = u->ris & ~0x30u;
	if (u->txn <= txl)
		ris |= 0x20;
	if (u->rxn >= rxl && u->rxn)
		ris |= 0x10;
	u->ris = ris;
	cms_irq_level(p->s, u->irq, (u->ris & u->imsc) != 0);
	uint8_t lv = (uint8_t)(((u->dmacr & 2) && u->txn < cap ? 1 : 0) | ((u->dmacr & 1) && u->rxn ? 2 : 0));
	uint8_t ch = lv ^ u->dreq_lv;
	u->dreq_lv = lv;
	for (int k = 0; k < 2 && u->dreq_fn && u->dreq >= 0; k++)
		if (ch >> k & 1)
			u->dreq_fn(u->dreq_ctx, u->dreq + k, lv >> k & 1);
}

uint32_t cms_uart_dreq(struct cms_periph *uart)
{
	return ((struct pl011 *)uart->st)->dreq_lv;
}

void cms_uart_on_dreq(struct cms_periph *uart, cms_dreq_fn fn, void *ctx)
{
	struct pl011 *u = uart->st;
	u->dreq_fn = fn;
	u->dreq_ctx = ctx;
}

static int uart_init(struct cms_periph *p)
{
	struct pl011 *u = p->st;
	uint32_t irq = cms_param(p, "irq", 0), unit = cms_param(p, "unit", 0);
	if (irq >= CM_MAX_IRQS || unit > 1) {
		error_plain("pl011 %s: irq is below %d and unit 0 or 1", p->cfg->name, CM_MAX_IRQS);
		return -1;
	}
	u->irq = (int)irq, u->unit = (int)unit;
	uint32_t dq = cms_param(p, "dreq", 0xFFFFFFFFu);
	u->dreq = dq < 64 ? (int)dq : -1;
	return 0;
}

static void uart_reset(struct cms_periph *p)
{
	struct pl011 *u = p->st;
	int irq = u->irq, unit = u->unit, dreq = u->dreq;
	uint32_t sent = u->sent, received = u->received, nlog = u->nlog;
	cms_dreq_fn fn = u->dreq_fn;
	void *ctx = u->dreq_ctx;
	uint8_t log[UART_LOG];
	memcpy(log, u->log, sizeof log);
	memset(u, 0, sizeof *u);
	u->irq = irq, u->unit = unit, u->sent = sent, u->received = received, u->nlog = nlog;
	u->dreq = dreq, u->dreq_fn = fn, u->dreq_ctx = ctx;
	if (fn && dreq >= 0)
		for (int k = 0; k < 2; k++)
			fn(ctx, dreq + k, 0);
	memcpy(u->log, log, sizeof log);
	u->cr = 0x300, u->ifls = 0x12, u->line = 1, u->rx_level = 1;
	/* exact (docs/sim_cm.md §8): a bit's edge and a sample are steps of
	 * their own, at their cycles, not at the end of the instruction a
	 * core happens to run (a cache miss is longer than a bit at 1 Mbaud).
	 * With no frame under way uart_next has no event: it costs nothing. */
	cms_exact(p, 1);
	uart_line(p);
	iobank_update(p->s);
}

static void tx_level(struct cms_periph *p, int lv, uint64_t t);
static int uart_pin(const struct pl011 *u, int pin);
static int funcsel(struct cms *s, int pin);

/* The next frame from the TX FIFO, at t. */
static void tx_start(struct cms_periph *p, uint64_t t)
{
	struct pl011 *u = p->st;
	if (!u->txn || !uart_on(u, 0x100) || bit_at(p, t, 1) == UINT64_MAX) {
		u->tx_busy = 0;
		return;
	}
	uint16_t b = u->tx[u->txh];
	u->txh = (uint8_t)((u->txh + 1) % UART_FIFO);
	u->txn--;
	int wlen = 5 + (u->lcr_h >> 5 & 3), n = 0, ones = 0;
	u->frame[n++] = 0;
	for (int i = 0; i < wlen; i++) {
		u->frame[n++] = b >> i & 1;
		ones += b >> i & 1;
	}
	if (u->lcr_h & 2) {   /* parity: stick (SPS) is !EPS; else even (EPS) or odd */
		int even = u->lcr_h >> 2 & 1;
		u->frame[n++] = (uint8_t)(u->lcr_h & 0x80 ? !even : even ? ones & 1 : !(ones & 1));
	}
	u->frame[n++] = 1;
	if (u->lcr_h & 8)
		u->frame[n++] = 1;
	u->nbits = (uint8_t)n;
	u->tx_busy = 1;
	u->tx_t0 = t;
	u->tx_bit = 0;
	u->tx_edge = 0;
	u->sent++;
	if (u->nlog < UART_LOG)
		u->log[u->nlog] = (uint8_t)b;
	u->nlog++;
	tx_level(p, 0, t);
	for (int k = 0; k < NPINS; k++)
		if (uart_pin(u, k) == 1 && funcsel(p->s, k) == 2 &&
		    cms_pin_model_drive(p->s, k) != SIMC_Z && cms_pin_model_drive(p->s, k) != cms_pin_level(p->s, k))
			u->tx_edge = 1;
	uart_line(p);
}

static int uart_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct pl011 *u = p->st;
	uint32_t o = off & ~3u;
	window(&o);
	if (held(p, o, 0))
		return 0;
	static const uint8_t id[8] = {0x11, 0x10, 0x34, 0x00, 0x0D, 0xF0, 0x05, 0xB1};
	switch (o) {
	case 0x00:
		if (!u->rxn) {
			*v = 0;
		} else {
			*v = u->rx[u->rxh];
			u->rsr = *v >> 8 & 0xF;
			u->rxh = (uint8_t)((u->rxh + 1) % UART_FIFO);
			u->rxn--;
			if (!u->rxn)
				u->ris &= ~0x40u;   /* the timeout goes with the data */
			uart_line(p);
		}
		break;
	case 0x04: *v = u->rsr; break;
	case 0x18:
		*v = (u->txn == 0 ? 0x80u : 0) | (u->rxn == fifo_cap(u) ? 0x40u : 0) |
		     (u->txn == fifo_cap(u) ? 0x20u : 0) | (u->rxn == 0 ? 0x10u : 0) |
		     (u->tx_busy || u->txn ? 0x08u : 0);
		break;
	case 0x20: *v = u->ilpr; break;
	case 0x24: *v = u->ibrd; break;
	case 0x28: *v = u->fbrd; break;
	case 0x2C: *v = u->lcr_h; break;
	case 0x30: *v = u->cr; break;
	case 0x34: *v = u->ifls; break;
	case 0x38: *v = u->imsc; break;
	case 0x3C: *v = u->ris; break;
	case 0x40: *v = u->ris & u->imsc; break;
	case 0x48: *v = u->dmacr; break;
	case 0x44: *v = 0; break;
	default:
		if (o >= 0xFE0 && o <= 0xFFC) {
			*v = id[(o - 0xFE0) / 4];
			break;
		}
		return unmodelled(p, o, NULL, 0);
	}
	*v = lane(*v, off, size);
	return 0;
}

static int uart_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct pl011 *u = p->st;
	bus_word(&off, size, &v);
	int w = window(&off);
	if (held(p, off, 1))
		return 0;
	uint32_t mask, val;
	uint32_t *r = off == 0x20 ? &u->ilpr : off == 0x24 ? &u->ibrd : off == 0x28 ? &u->fbrd
		: off == 0x2C ? &u->lcr_h : off == 0x30 ? &u->cr : off == 0x34 ? &u->ifls
		: off == 0x38 ? &u->imsc : off == 0x48 ? &u->dmacr : NULL;
	static const uint32_t bits[0x13] = {
		[0x20 / 4] = 0xFF, [0x24 / 4] = 0xFFFF, [0x28 / 4] = 0x3F, [0x2C / 4] = 0xFF,
		[0x30 / 4] = 0xFF87, [0x34 / 4] = 0x3F, [0x38 / 4] = 0x7FF, [0x48 / 4] = 7,
	};
	if (r) {
		masked(w, v, *r, &mask, &val);
		*r = merge(*r, mask, val) & bits[off / 4];
		if (off == 0x48 && (*r & 4))
			cms_fail(p->s, "%s_DMACR: DMAONERR (DMA requests held on a receive error) is not "
				 "modelled", p->cfg->name);
		if (off == 0x30 && !u->tx_busy)
			tx_start(p, now(p));
		uart_line(p);
		return 0;
	}
	switch (off) {
	case 0x00:
		if (u->txn < fifo_cap(u)) {
			u->tx[(u->txh + u->txn) % UART_FIFO] = (uint16_t)(v & 0xFF);
			u->txn++;
		}
		if (!u->tx_busy)
			tx_start(p, now(p));
		break;
	case 0x04: u->rsr = 0; break;
	case 0x44: masked(w, v, 0, &mask, &val); u->ris &= ~(mask & val & 0x7CFu); break;
	case 0x18: case 0x3C: case 0x40: break;   /* read-only */
	default: return unmodelled(p, off, NULL, 1);
	}
	uart_line(p);
	return 0;
}

/* A frame under way whose bits have times: not one whose start bit is
 * still to show on the pin (and in loopback the receiver hears that
 * frame). */
static int tx_runs(const struct pl011 *u)
{
	return u->tx_busy && !u->tx_edge;
}

static int rx_runs(const struct pl011 *u)
{
	return u->rx_busy && !(u->tx_edge && (u->cr & 0x80));
}

static uint64_t uart_next(struct cms_periph *p)
{
	struct pl011 *u = p->st;
	uint64_t n = UINT64_MAX, t;
	if (tx_runs(u) && (t = bit_at(p, u->tx_t0, (uint32_t)u->tx_bit + 1)) < n)
		n = t;
	/* the receiver samples the middle of each bit: (2k + 1) half bits */
	if (rx_runs(u) && (t = mid_at(p, u->rx_t0, u->rx_bit)) < n)
		n = t;
	if (u->rxn && !(u->ris & 0x40) && (t = bit_at(p, u->rx_last, 32)) < n)
		n = t;   /* the receive timeout: 32 bit periods without a frame */
	return n;
}

/* The receiver's input became lv at t: a falling edge while idle starts a
 * frame. */
static void rx_level(struct cms_periph *p, int lv, uint64_t t)
{
	struct pl011 *u = p->st;
	if (lv == u->rx_level)
		return;
	u->rx_level = (uint8_t)lv;
	if (!lv && !u->rx_busy && uart_on(u, 0x200)) {
		u->rx_busy = 1, u->rx_t0 = t, u->rx_bit = 0, u->rx_shift = 0;
	}
}

/* The transmitter's line, and in loopback (CR.lbe) the receiver's input
 * too, became lv at t. */
static void tx_level(struct cms_periph *p, int lv, uint64_t t)
{
	struct pl011 *u = p->st;
	if (u->line != lv) {
		u->line = (uint8_t)lv;
		iobank_update(p->s);
	}
	if (u->cr & 0x80)
		rx_level(p, lv, t);
}

/* The receiver's sample at ts: 1 when the frame ended (or was a glitch). */
static int rx_sample(struct cms_periph *p, uint64_t ts)
{
	struct pl011 *u = p->st;
	int wlen = 5 + (u->lcr_h >> 5 & 3), par = (u->lcr_h & 2) != 0;
	int lv = u->rx_level;
	if (u->rx_bit == 0 && lv) {
		u->rx_busy = 0;   /* a glitch, not a start bit */
		return 1;
	}
	if (u->rx_bit >= 1 && u->rx_bit <= wlen + par)
		u->rx_shift |= (uint16_t)(lv << (u->rx_bit - 1));
	if (u->rx_bit == wlen + par + 1) {
		uint16_t d = u->rx_shift & ((1u << wlen) - 1);
		if (!lv)
			d |= 0x100, u->ris |= 0x80;   /* FE */
		if (u->rxn == fifo_cap(u)) {
			u->ris |= 0x400;   /* OE: the frame is lost */
			u->rsr |= 8;
		} else {
			u->rx[(u->rxh + u->rxn) % UART_FIFO] = d;
			u->rxn++;
			u->received++;
		}
		u->rx_busy = 0;
		u->rx_last = ts;
		u->ris &= ~0x40u;
		uart_line(p);
		return 1;
	}
	u->rx_bit++;
	return 0;
}

/* The transmitter's bit edges and the receiver's samples up to at, in
 * their order (in loopback the one feeds the other). */
static void uart_advance(struct cms_periph *p, uint64_t at)
{
	struct pl011 *u = p->st;
	for (;;) {
		uint64_t tt = tx_runs(u) ? bit_at(p, u->tx_t0, (uint32_t)u->tx_bit + 1) : UINT64_MAX;
		uint64_t tr = rx_runs(u) ? mid_at(p, u->rx_t0, u->rx_bit) : UINT64_MAX;
		if (tt > at && tr > at)
			break;
		if (tt <= tr) {
			u->tx_bit++;
			if (u->tx_bit < u->nbits)
				tx_level(p, u->frame[u->tx_bit], tt);
			else
				tx_start(p, bit_at(p, u->tx_t0, u->nbits));
		} else {
			rx_sample(p, tr);
		}
	}
	if (u->rxn && !(u->ris & 0x40) && bit_at(p, u->rx_last, 32) <= at) {
		u->ris |= 0x40;
		uart_line(p);
	}
}

/* Is pin this UART's TX (1) or RX (2) by the IO bank's function map (§5)? */
static int uart_pin(const struct pl011 *u, int pin)
{
	if (((pin + 4) >> 3 & 1) != u->unit)
		return 0;
	return pin % 4 == 0 ? 1 : pin % 4 == 1 ? 2 : 0;
}

static int funcsel(struct cms *s, int pin);
static int pin_input(struct cms *s, int pin);

static void uart_pin_changed(struct cms_periph *p, int pin, int level, uint64_t t)
{
	struct pl011 *u = p->st;
	(void)level;
	if (pin < NPINS && uart_pin(u, pin) == 1 && funcsel(p->s, pin) == 2 && u->tx_edge) {
		/* the start bit, on the pin at t: the end of the instruction
		 * whose store started the frame, t0 until now its start. The
		 * frame is the pin's, so every later edge is whole bits from this
		 * one (docs/sim_rp2.md §8); in loopback the receiver's with it. */
		if (u->rx_busy && u->rx_bit == 0 && u->rx_t0 == u->tx_t0 && (u->cr & 0x80))
			u->rx_t0 = t;
		u->tx_t0 = t;
		u->tx_edge = 0;
		return;
	}
	if (pin >= NPINS || uart_pin(u, pin) != 2 || funcsel(p->s, pin) != 2 || (u->cr & 0x80))
		return;   /* in loopback the receiver hears the transmitter, not its pin */
	rx_level(p, pin_input(p->s, pin), t);
}

static void uart_report(struct cms_periph *p, FILE *out)
{
	struct pl011 *u = p->st;
	if (!u->sent && !u->received)
		return;
	fprintf(out, "%-9s tx ", p->cfg->name);
	simc_put_string(out, u->log, u->nlog < UART_LOG ? u->nlog : UART_LOG);
	fprintf(out, " (%" PRIu32 " byte%s), rx %" PRIu32 " byte%s\n", u->sent, u->sent == 1 ? "" : "s",
		u->received, u->received == 1 ? "" : "s");
}

static const char *uart_reg(struct cms_periph *p, uint32_t off)
{
	(void)p;
	return name_in(uart_names, off & 0xFFF);
}

/* ---- IO_BANK0 -------------------------------------------------------------------------------------------- */

/* Layout 2 (docs/sim_rp2.md §12) has 48 GPIOs' registers and six words of
 * each interrupt register, moved: pins beyond NPINS keep their registers
 * and have no level. */
enum { NBANKGPIO = 48, NBANKW = 6 };
struct iobank {
	uint32_t ctrl[NBANKGPIO];
	uint32_t intr[NBANKW], inte[2][NBANKW], intf[2][NBANKW], wake_inte[NBANKW], wake_intf[NBANKW];
	uint32_t edges;              /* the input levels last seen, for the edge flags */
	int irq;
};

static int funcsel(struct cms *s, int pin)
{
	struct cms_periph *p = cms_find_periph(s, "iobank", 0);
	return p ? (int)(((struct iobank *)p->st)->ctrl[pin] & 0x1F) : 0x1F;
}

static uint32_t pad_of(struct cms *s, int pin)
{
	struct cms_periph *p = cms_find_periph(s, "pads", 0);
	return p ? ((struct pads *)p->st)->gpio[pin] : 0x56;
}

/* An isolated pad (layout 2's ISO): neither driven nor read. */
static int pad_isolated(struct cms *s, int pin)
{
	struct cms_periph *p = cms_find_periph(s, "pads", 0);
	return p && ((struct pads *)p->st)->l2 && (((struct pads *)p->st)->gpio[pin] & 0x100);
}

/* A pin's input to the peripherals: its level (a pull when nobody drives
 * it), through the pad's input enable and INOVER. */
static int pin_input(struct cms *s, int pin)
{
	struct cms_periph *p = cms_find_periph(s, "iobank", 0);
	uint32_t pad = pad_of(s, pin), ctrl = p ? ((struct iobank *)p->st)->ctrl[pin] : 0x1F;
	int lv = cms_pin_logic(s, pin);
	if (cms_pin_level(s, pin) == SIMC_Z)
		lv = pad & 8 ? 1 : 0;   /* PUE, else PDE or nothing: low */
	if (!(pad & 0x40) || pad_isolated(s, pin))
		lv = 0;
	switch (ctrl >> 16 & 3) {
	case 1: return !lv;
	case 2: return 0;
	case 3: return 1;
	default: return lv;
	}
}

uint32_t rp2_inputs(struct cms_periph *bank)
{
	uint32_t x = 0;
	for (int k = 0; k < NPINS; k++)
		x |= (uint32_t)pin_input(bank->s, k) << k;
	return x;
}

/* Function 3 repeats every four pins: SDA0, SCL0, SDA1, SCL1. */
int rp2_i2c_input(struct cms *s, int role)
{
	struct cms_periph *p = cms_find_periph(s, "iobank", 0);
	for (int k = role; p && k < NPINS; k += 4)
		if ((((struct iobank *)p->st)->ctrl[k] & 31) == 3)
			return pin_input(s, k);
	return 1;
}

/* What the function selected on pin drives: its output and enable. */
static void peri_out(struct cms *s, int pin, int func, int *out, int *oe)
{
	*out = 0, *oe = 0;
	if (func == 5) {
		struct cms_periph *p = cms_find_periph(s, "sio", 0);
		if (p) {
			struct sio *o = p->st;
			*out = (int)(o->out >> pin & 1), *oe = (int)(o->oe >> pin & 1);
		}
	} else if (func == 3) {
		*oe = cms_dw_pull(s, pin);   /* open drain */
	} else if (func == 2) {
		for (int n = 0;; n++) {
			struct cms_periph *p = cms_find_periph(s, "pl011", n);
			if (!p)
				break;
			struct pl011 *u = p->st;
			if (uart_pin(u, pin) == 1) {
				*out = u->line, *oe = 1;
				if (reset_bit(p) >= 0) {
					struct cms_periph *r = cms_find_periph(s, "resets", 0);
					if (r && ((struct resets *)r->st)->reset >> reset_bit(p) & 1)
						*oe = 0;
				}
			}
		}
	} else if (func == 6 || func == 7 || func == 8) {
		/* PIO0, PIO1 (and on layout 2 PIO2): the manifest's pio blocks in
		 * order (docs/sim_pio.md §7) */
		struct cms_periph *bank = cms_find_periph(s, "iobank", 0);
		struct cms_periph *p = func < 8 || (bank && layout2(bank)) ? cms_find_periph(s, "pio", func - 6)
									   : NULL;
		if (p) {
			uint32_t po, pe;
			rp2_pio_pads(p, &po, &pe);
			*out = (int)(po >> pin & 1), *oe = (int)(pe >> pin & 1);
			struct cms_periph *r = cms_find_periph(s, "resets", 0);
			if (r && reset_bit(p) >= 0 && ((struct resets *)r->st)->reset >> reset_bit(p) & 1)
				*oe = 0;
		}
	}
}

static void iobank_line(struct cms_periph *p)
{
	struct iobank *b = p->st;
	for (int c = 0; c < 2; c++) {
		uint32_t any = 0;
		for (int k = 0; k < 4; k++)
			any |= (b->intr[k] | b->intf[c][k]) & b->inte[c][k];
		cms_irq_level_core(p->s, c, b->irq, any != 0);
	}
}

/* The level flags follow the inputs; an edge latches its flag. */
static void iobank_inputs(struct cms_periph *p)
{
	struct iobank *b = p->st;
	uint32_t in = rp2_inputs(p);
	for (int k = 0; k < NPINS; k++) {
		uint32_t *r = &b->intr[k / 8];
		int sh = 4 * (k % 8), lv = (int)(in >> k & 1), was = (int)(b->edges >> k & 1);
		*r &= ~(3u << sh);
		*r |= (lv ? 2u : 1u) << sh;
		if (lv != was)
			*r |= (lv ? 8u : 4u) << sh;
	}
	b->edges = in;
	iobank_line(p);
}

static void iobank_update(struct cms *s)
{
	struct cms_periph *p = cms_find_periph(s, "iobank", 0);
	if (!p)
		return;
	struct iobank *b = p->st;
	struct cms_periph *r = cms_find_periph(s, "resets", 0);
	int in_reset = r && reset_bit(p) >= 0 && (((struct resets *)r->st)->reset >> reset_bit(p) & 1);
	for (int k = 0; k < NPINS; k++) {
		int out = 0, oe = 0;
		if (!in_reset)
			peri_out(s, k, (int)(b->ctrl[k] & 0x1F), &out, &oe);
		uint32_t c = b->ctrl[k];
		switch (c >> 8 & 3) {
		case 1: out = !out; break;
		case 2: out = 0; break;
		case 3: out = 1; break;
		default: break;
		}
		switch (c >> 12 & 3) {
		case 1: oe = !oe; break;
		case 2: oe = 0; break;
		case 3: oe = 1; break;
		default: break;
		}
		if ((pad_of(s, k) & 0x80) || pad_isolated(s, k))
			oe = 0;   /* OD: the pad's output is disabled; or the pad is isolated */
		cms_pin_drive(s, k, oe ? (out ? SIMC_HIGH : SIMC_LOW) : SIMC_Z);
	}
}

static int iobank_init(struct cms_periph *p)
{
	struct iobank *b = p->st;
	uint32_t irq = cms_param(p, "irq", 0);
	if (irq >= CM_MAX_IRQS) {
		error_plain("iobank %s: irq is below %d", p->cfg->name, CM_MAX_IRQS);
		return -1;
	}
	b->irq = (int)irq;
	return 0;
}

static void iobank_reset(struct cms_periph *p)
{
	struct iobank *b = p->st;
	int irq = b->irq;
	memset(b, 0, sizeof *b);
	b->irq = irq;
	for (int k = 0; k < NBANKGPIO; k++)
		b->ctrl[k] = 0x1F;
	iobank_update(p->s);
	b->edges = rp2_inputs(p);
	iobank_inputs(p);
}

/* An IO bank register by what it is, in either layout. */
enum { BR_STATUS, BR_CTRL, BR_INTR, BR_INTE, BR_INTF, BR_INTS, BR_WINTE, BR_WINTF, BR_WINTS, BR_NONE };

static int bank_decode(const struct cms_periph *p, uint32_t off, int *core, int *idx)
{
	*core = 0;
	if (!layout2(p)) {
		if (off < 0xF0) {
			*idx = (int)off / 8;
			return off & 4 ? BR_CTRL : BR_STATUS;
		}
		if (off < 0x100) {
			*idx = (int)(off - 0xF0) / 4;
			return BR_INTR;
		}
		if (off < 0x160) {
			uint32_t j = (off - 0x100) % 0x30 / 0x10;
			*core = (int)(off - 0x100) / 0x30;
			*idx = (int)(off & 0xF) / 4;
			return j == 0 ? BR_INTE : j == 1 ? BR_INTF : BR_INTS;
		}
		if (off < 0x190) {
			*idx = (int)(off & 0xF) / 4;
			return off < 0x170 ? BR_WINTE : off < 0x180 ? BR_WINTF : BR_WINTS;
		}
		return BR_NONE;
	}
	if (off < 8 * NBANKGPIO) {
		*idx = (int)off / 8;
		return off & 4 ? BR_CTRL : BR_STATUS;
	}
	/* INTR at 0x230; PROC0's INTE, INTF, INTS and PROC1's, then the
	 * dormant wake's, each six words */
	static const int kinds[10] = {BR_INTR, BR_INTE, BR_INTF, BR_INTS, BR_INTE, BR_INTF, BR_INTS,
				      BR_WINTE, BR_WINTF, BR_WINTS};
	if (off < 0x230 || off >= 0x230 + 10 * 4 * NBANKW)
		return BR_NONE;
	uint32_t g = (off - 0x230) / (4 * NBANKW);
	*idx = (int)((off - 0x230) % (4 * NBANKW) / 4);
	*core = g >= 4 && g <= 6;
	return kinds[g];
}

static int iobank_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct iobank *b = p->st;
	uint32_t o = off & ~3u;
	window(&o);
	if (held(p, o, 0))
		return 0;
	int c, i, kind = bank_decode(p, o, &c, &i);
	switch (kind) {
	case BR_STATUS: {
		if (i >= NPINS) {
			*v = 0;   /* a GPIO the part has no pin for */
			break;
		}
		int k = i, out, oe;
		peri_out(p->s, k, (int)(b->ctrl[k] & 0x1F), &out, &oe);
		int by = cms_pin_model_drive(p->s, k) != SIMC_Z;
		int pin_out = by ? cms_pin_logic(p->s, k) : out;
		int in = pin_input(p->s, k);
		uint32_t irq = (b->intr[k / 8] & b->inte[0][k / 8]) >> (4 * (k % 8)) & 0xF;   /* to core 0 */
		*v = (uint32_t)out << 8 | (uint32_t)pin_out << 9 | (uint32_t)oe << 12 |
		     (uint32_t)by << 13 | (uint32_t)cms_pin_logic(p->s, k) << 17 |
		     (uint32_t)in << 19 | (uint32_t)(irq != 0) << 24 | (uint32_t)(irq != 0) << 26;
		break;
	}
	case BR_CTRL: *v = b->ctrl[i]; break;
	case BR_INTR: *v = b->intr[i]; break;
	case BR_INTE: *v = b->inte[c][i]; break;
	case BR_INTF: *v = b->intf[c][i]; break;
	case BR_INTS: *v = (b->intr[i] | b->intf[c][i]) & b->inte[c][i]; break;
	case BR_WINTE: *v = b->wake_inte[i]; break;
	case BR_WINTF: *v = b->wake_intf[i]; break;
	case BR_WINTS: *v = (b->intr[i] | b->wake_intf[i]) & b->wake_inte[i]; break;
	default: return unmodelled(p, o, NULL, 0);
	}
	*v = lane(*v, off, size);
	return 0;
}

static int iobank_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct iobank *b = p->st;
	bus_word(&off, size, &v);
	int w = window(&off);
	if (held(p, off, 1))
		return 0;
	uint32_t mask, val, *r;
	int c, i, kind = bank_decode(p, off, &c, &i);
	switch (kind) {
	case BR_INTR:   /* the edge flags are w1c */
		r = &b->intr[i];
		masked(w, v, *r, &mask, &val);
		*r &= ~(mask & val & 0xCCCCCCCCu);
		iobank_line(p);
		return 0;
	case BR_STATUS: case BR_INTS: case BR_WINTS:
		return 0;   /* read-only */
	case BR_CTRL: r = &b->ctrl[i]; break;
	case BR_INTE: r = &b->inte[c][i]; break;
	case BR_INTF: r = &b->intf[c][i]; break;
	case BR_WINTE: r = &b->wake_inte[i]; break;
	case BR_WINTF: r = &b->wake_intf[i]; break;
	default: return unmodelled(p, off, NULL, 1);
	}
	masked(w, v, *r, &mask, &val);
	*r = merge(*r, mask, val) & (kind == BR_CTRL ? 0x3033331Fu : 0xFFFFFFFFu);
	uint32_t f = *r & 0x1F;
	int l2 = layout2(p);
	if (kind == BR_CTRL && f != 5 && f != 3 && f != 2 && f != 6 && f != 7 && f != 0x1F && !(l2 && f == 8))
		cms_fail(p->s, "IO_BANK0_GPIO%d_CTRL selects function %u, which the simulator does not "
			 "model (2 UART, 3 I2C, 5 SIO, 6 PIO0, 7 PIO1%s, 31 none)", i, (unsigned)f,
			 l2 ? ", 8 PIO2" : "");
	iobank_update(p->s);
	iobank_inputs(p);
	rp2_pio_inputs(p->s);
	return 0;
}

static void iobank_pin_changed(struct cms_periph *p, int pin, int level, uint64_t t)
{
	(void)pin, (void)level, (void)t;
	iobank_inputs(p);
}

static const char *iobank_reg(struct cms_periph *p, uint32_t off)
{
	static char buf[32];
	off &= 0xFFF;
	int c, i, kind = bank_decode(p, off, &c, &i);
	switch (kind) {
	case BR_STATUS: case BR_CTRL:
		snprintf(buf, sizeof buf, "GPIO%d_%s", i, kind == BR_CTRL ? "CTRL" : "STATUS");
		break;
	case BR_INTR: snprintf(buf, sizeof buf, "INTR%d", i); break;
	case BR_INTE: case BR_INTF: case BR_INTS:
		snprintf(buf, sizeof buf, "PROC%d_INT%c%d", c, "EFS"[kind - BR_INTE], i);
		break;
	default:
		return NULL;
	}
	return buf;
}

/* ---- XIP_SSI and the QSPI flash behind it (docs/sim_rp2.md §9) ------------------------------------------------ */

#define SSI_FIFO 16
#define FLASH_TW_US 10000         /* a status register write: the W25Q family's typical tW, 10 ms */
#define FLASH_CMDS 24             /* runs of a command the report lists */

/* The flash chip: its status registers (SR2's QE survives a reset, as the
 * chip's non-volatile bits do), the command of the transfer under way and
 * its bytes so far, and the continuous-read mode of the 0xEB read. */
struct qflash {
	uint8_t sr1, sr2, wel, cont;
	uint64_t busy_until;          /* a status write in progress */
	uint8_t cmd, nbytes, data[4];
	uint32_t writes;              /* status writes done */
	uint64_t qe_at;               /* when one set QE (0: none) */
	struct { uint8_t cmd; uint32_t n; } runs[FLASH_CMDS];   /* the commands, in runs */
	uint32_t nruns, ncmds;
	uint32_t refused;             /* quad reads refused while QE was clear */
};

struct ssi {
	uint32_t ctrlr0, ctrlr1, ssienr, mwcr, ser, baudr, txftlr, rxftlr, imr, dmacr, dmatdlr,
		 dmardlr, rx_sample_dly, spi_ctrlr0, txd_drive_edge;
	uint32_t tx[SSI_FIFO], rx[SSI_FIFO];
	uint32_t ntx, nrx;
	uint64_t busy_until;          /* the frame (or the EEPROM read) under way ends; 0: idle */
	uint32_t pending;             /* its answer, pushed when it ends */
	uint32_t npending;            /* words of it (an EEPROM read: NDF + 1) */
	uint8_t in_transfer;          /* chip select asserted */
	uint8_t used;                 /* a register was touched: the report has a line */
	uint32_t misses;              /* cache misses served */
	struct qflash f;
};

enum { SSI_CTRLR0 = 0x00, SSI_CTRLR1 = 0x04, SSI_SSIENR = 0x08, SSI_MWCR = 0x0C, SSI_SER = 0x10,
       SSI_BAUDR = 0x14, SSI_TXFTLR = 0x18, SSI_RXFTLR = 0x1C, SSI_TXFLR = 0x20, SSI_RXFLR = 0x24,
       SSI_SR = 0x28, SSI_IMR = 0x2C, SSI_ISR = 0x30, SSI_RISR = 0x34, SSI_ICR_FIRST = 0x38,
       SSI_ICR_LAST = 0x48, SSI_DMACR = 0x4C, SSI_DMATDLR = 0x50, SSI_DMARDLR = 0x54,
       SSI_IDR = 0x58, SSI_VERSION = 0x5C, SSI_DR0 = 0x60, SSI_RX_SAMPLE_DLY = 0xF0,
       SSI_SPI_CTRLR0 = 0xF4, SSI_TXD_DRIVE_EDGE = 0xF8 };

static const struct rname ssi_names[] = {
	{0x00, "CTRLR0"}, {0x04, "CTRLR1"}, {0x08, "SSIENR"}, {0x0C, "MWCR"}, {0x10, "SER"},
	{0x14, "BAUDR"}, {0x18, "TXFTLR"}, {0x1C, "RXFTLR"}, {0x20, "TXFLR"}, {0x24, "RXFLR"},
	{0x28, "SR"}, {0x2C, "IMR"}, {0x30, "ISR"}, {0x34, "RISR"}, {0x38, "TXOICR"},
	{0x3C, "RXOICR"}, {0x40, "RXUICR"}, {0x44, "MSTICR"}, {0x48, "ICR"}, {0x4C, "DMACR"},
	{0x50, "DMATDLR"}, {0x54, "DMARDLR"}, {0x58, "IDR"}, {0x5C, "SSI_VERSION_ID"},
	{0x60, "DR0"}, {0xF0, "RX_SAMPLE_DLY"}, {0xF4, "SPI_CTRLR0"}, {0xF8, "TXD_DRIVE_EDGE"},
	{0, NULL},
};

/* CTRLR0 and SPI_CTRLR0's fields (datasheet §4.10.13). */
static unsigned tmod(const struct ssi *d) { return d->ctrlr0 >> 8 & 3; }
static unsigned frf(const struct ssi *d) { return d->ctrlr0 >> 21 & 3; }
static unsigned dfs(const struct ssi *d) { return (d->ctrlr0 >> 16 & 31) + 1; }
static unsigned trans(const struct ssi *d) { return d->spi_ctrlr0 & 3; }
static unsigned addr_l(const struct ssi *d) { return d->spi_ctrlr0 >> 2 & 15; }
static unsigned inst_l(const struct ssi *d) { return d->spi_ctrlr0 >> 8 & 3; }
static unsigned wait_c(const struct ssi *d) { return d->spi_ctrlr0 >> 11 & 31; }
static unsigned xip_cmd(const struct ssi *d) { return d->spi_ctrlr0 >> 24; }

static void ssi_reset(struct cms_periph *p)
{
	struct ssi *d = p->st;
	struct qflash f = d->f;
	memset(d, 0, sizeof *d);
	/* As the boot ROM leaves it (docs/sim_rp2.md §9): serial 0x03 reads,
	 * enabled, slave 0 selected; the flash out of continuous-read mode
	 * (the boot ROM's exit sequence), its status registers kept. */
	d->ctrlr0 = 31 << 16 | 3 << 8;
	d->spi_ctrlr0 = 0x03u << 24 | 2 << 8 | 6 << 2;
	d->baudr = 6;
	d->ssienr = 1;
	d->ser = 1;
	d->f.sr1 = f.sr1, d->f.sr2 = f.sr2;
}

static void ssi_miss(struct cms_periph *p, uint32_t addr);
static void ssi_run(struct cms_periph *p);

static int ssi_init(struct cms_periph *p)
{
	cms_set_miss_hook(p->s, p, ssi_miss);
	return 0;
}

static void flash_log(struct qflash *f, uint8_t cmd)
{
	f->ncmds++;
	if (f->nruns && f->runs[f->nruns - 1].cmd == cmd)
		f->runs[f->nruns - 1].n++;
	else if (f->nruns < FLASH_CMDS)
		f->runs[f->nruns].cmd = cmd, f->runs[f->nruns++].n = 1;
}

/* The status register's BUSY now. */
static uint8_t flash_sr1(struct cms_periph *p)
{
	struct qflash *f = &((struct ssi *)p->st)->f;
	int busy = f->busy_until && now(p) < f->busy_until;
	return (uint8_t)((f->sr1 & ~3u) | (f->wel ? 2u : 0u) | (busy ? 1u : 0u));
}

/* A byte of a command transfer in single-line mode: what the flash
 * shifts out while it shifts b in. */
static uint8_t flash_byte(struct cms_periph *p, uint8_t b)
{
	struct ssi *d = p->st;
	struct qflash *f = &d->f;
	int busy = f->busy_until && now(p) < f->busy_until;
	if (f->nbytes == 0) {
		if (f->cont)
			cms_fail(p->s, "%s: a serial command 0x%02x while the flash is in continuous-read "
				 "mode, which takes it for address bits (end the mode first)", p->cfg->name, b);
		f->cmd = b;
		f->nbytes = 1;
		flash_log(f, b);
		if (busy && b != 0x05 && b != 0x35)
			f->cmd = 0;      /* a busy flash ignores all but the status reads */
		return 0xFF;
	}
	unsigned k = f->nbytes++ - 1;  /* the data byte's number */
	switch (f->cmd) {
	case 0x05: return flash_sr1(p);
	case 0x35: return f->sr2;
	case 0x01:
		if (k < 2)
			f->data[k] = b;
		return 0xFF;
	case 0x9F: return k == 0 ? 0xEF : k == 1 ? 0x40 : 0x15;   /* JEDEC ID: Winbond, 16 Mbit */
	case 0x06: case 0x04: case 0x00: return 0xFF;
	default:
		cms_fail(p->s, "%s: flash command 0x%02x, which the flash model does not know (docs/targets.md)", p->cfg->name,
			  f->cmd);
		return 0xFF;
	}
}

/* Chip select released: a write enable, disable or status write takes
 * effect. */
static void flash_end(struct cms_periph *p)
{
	struct qflash *f = &((struct ssi *)p->st)->f;
	if (f->nbytes && f->cmd == 0x06)
		f->wel = 1;
	else if (f->nbytes && f->cmd == 0x04)
		f->wel = 0;
	else if (f->nbytes >= 2 && f->cmd == 0x01 && f->wel) {
		f->sr1 = f->data[0] & 0xFC;
		if (f->nbytes >= 3) {
			if (!(f->sr2 & 2) && (f->data[1] & 2))
				f->qe_at = now(p);
			f->sr2 = (uint8_t)((f->sr2 & ~0x43u) | (f->data[1] & 0x43u));
		}
		f->wel = 0;
		f->writes++;
		f->busy_until = now(p) + cycles_of(p, FLASH_TW_US, 1000000);
	}
	f->nbytes = 0;
}

/* Is the SSI set up for a read the flash answers (docs/sim_rp2.md §9)?
 * cmd < 0: no command (continuous read). NULL, or why not. */
static const char *read_ok(struct cms_periph *p, int cmd)
{
	struct ssi *d = p->st;
	static char why[160];
	if (tmod(d) != 3 || dfs(d) != 32)
		return "CTRLR0 is not 32-bit frames in EEPROM-read mode (tmod 3)";
	if (!d->baudr || d->baudr & 1)
		return "BAUDR is not an even divisor of 2 or more";
	if (cmd < 0 || cmd == 0xEB) {
		if (frf(d) != 2)
			return "CTRLR0.spi_frf is not quad";
		if (cmd < 0 ? trans(d) != 2 : trans(d) != 1)
			return cmd < 0 ? "SPI_CTRLR0.trans_type is not 2C2A (address quad, no command)"
				       : "SPI_CTRLR0.trans_type is not 1C2A (command serial, address quad)";
		if (addr_l(d) != 8 || wait_c(d) != 4)
			return "0xEB takes 24 address and 8 mode bits (addr_l 8) and 4 dummy clocks "
			       "(wait_cycles 4)";
		if (!(d->f.sr2 & 2))
			return "the flash's quad mode is off (QE in status register 2 is 0)";
		if (cmd < 0 && !d->f.cont)
			return "the flash is not in continuous-read mode, and no command is sent";
		return NULL;
	}
	if (d->f.cont)
		return "the flash is in continuous-read mode, and a command is sent";
	if ((cmd == 0x03 || cmd == 0x0B) && frf(d) == 0 && trans(d) == 0 && addr_l(d) == 6 &&
	    wait_c(d) == (cmd == 0x03 ? 0u : 8u))
		return NULL;
	snprintf(why, sizeof why, "command 0x%02x with spi_frf %u, trans_type %u, addr_l %u and "
		 "wait_cycles %u is no read the flash model answers", cmd, frf(d), trans(d), addr_l(d),
		 wait_c(d));
	return why;
}

/* A cache miss: the line is read through the SSI (XIP). */
static void ssi_miss(struct cms_periph *p, uint32_t addr)
{
	struct ssi *d = p->st;
	ssi_run(p);
	const char *why = !d->ssienr ? "XIP_SSI is disabled (SSIENR 0)"
		: d->in_transfer || d->ntx || d->nrx ? "a transfer of its own is under way"
		: inst_l(d) == 0 ? read_ok(p, -1) : inst_l(d) == 2 ? read_ok(p, (int)xip_cmd(d))
		: "SPI_CTRLR0.inst_l is neither 0 nor 8 bits";
	if (why) {
		cms_fail(p->s, "an XIP read at 0x%08" PRIx32 " misses the cache, and %s cannot serve "
			 "it: %s (CTRLR0 0x%08" PRIx32 ", SPI_CTRLR0 0x%08" PRIx32 ")", addr, p->cfg->name,
			 why, d->ctrlr0, d->spi_ctrlr0);
		return;
	}
	if (inst_l(d) == 0)
		d->f.cont = (xip_cmd(d) & 0x30) == 0x20;
	d->misses++;
}

/* Core cycles of n SCK cycles, as time. */
static uint64_t sck_time(struct cms_periph *p, uint64_t n)
{
	struct ssi *d = p->st;
	return cycles_of(p, n * d->baudr, cms_core_clock(p->s));
}

/* Starts what the TX FIFO holds: a frame (transmit and receive), or the
 * EEPROM read once its command and address are in. */
static void ssi_start(struct cms_periph *p, uint64_t t)
{
	struct ssi *d = p->st;
	if (d->busy_until || !d->ntx || !d->ssienr)
		return;
	if (!d->baudr) {
		cms_fail(p->s, "%s: a transfer with BAUDR 0 (no clock)", p->cfg->name);
		return;
	}
	uint32_t w = d->tx[0];
	if (tmod(d) == 0) {
		if (frf(d) != 0 || dfs(d) != 8) {
			cms_fail(p->s, "%s: transmit-and-receive with spi_frf %u and %u-bit frames; the "
				 "model takes 8-bit standard frames (docs/targets.md)", p->cfg->name,
				 frf(d), dfs(d));
			return;
		}
		memmove(d->tx, d->tx + 1, --d->ntx * sizeof *d->tx);
		d->in_transfer = 1;
		d->pending = flash_byte(p, (uint8_t)w);
		d->npending = 1;
		d->busy_until = t + sck_time(p, 8);
		return;
	}
	if (tmod(d) != 3 || frf(d) == 0) {
		cms_fail(p->s, "%s: tmod %u with spi_frf %u: the model has transmit-and-receive and the "
			 "enhanced EEPROM read (docs/targets.md)", p->cfg->name, tmod(d), frf(d));
		return;
	}
	uint32_t need = (inst_l(d) ? 1u : 0u) + (addr_l(d) ? 1u : 0u);
	if (d->ntx < need)
		return;
	int cmd = inst_l(d) ? (int)(d->tx[0] & 0xFF) : -1;
	uint32_t a = d->tx[need - 1];
	d->ntx -= need;
	memmove(d->tx, d->tx + need, d->ntx * sizeof *d->tx);
	if (cmd >= 0)
		flash_log(&d->f, (uint8_t)cmd);
	const char *why = read_ok(p, cmd);
	if (why && cmd == 0xEB && !(d->f.sr2 & 2) && !d->f.cont) {
		d->f.refused++;            /* the flash ignores a quad read without QE */
		why = NULL;
		cmd = -2;
	}
	if (why) {
		cms_fail(p->s, "%s: an EEPROM read the flash would not answer: %s", p->cfg->name, why);
		return;
	}
	unsigned lanes = frf(d) == 2 ? 4 : frf(d) == 1 ? 2 : 1;
	uint64_t clocks = (inst_l(d) ? (trans(d) == 2 ? 8 / lanes : 8) : 0) +
			  (trans(d) == 0 ? addr_l(d) * 4 : addr_l(d) * 4 / lanes) + wait_c(d) +
			  (uint64_t)((d->ctrlr1 & 0xFFFF) + 1) * 32 / lanes;
	if (cmd != -2)
		d->f.cont = addr_l(d) == 8 && (a & 0x30) == 0x20;
	d->pending = 0xFFFFFFFFu;        /* the data read: not modelled, nobody reads it */
	d->npending = (d->ctrlr1 & 0xFFFF) + 1;
	d->in_transfer = 1;
	d->busy_until = t + sck_time(p, clocks);
}

/* Runs the transfers up to now. */
static void ssi_run(struct cms_periph *p)
{
	struct ssi *d = p->st;
	while (d->busy_until && d->busy_until <= now(p)) {
		uint64_t t = d->busy_until;
		for (uint32_t k = 0; k < d->npending; k++) {
			if (d->nrx == SSI_FIFO) {
				cms_fail(p->s, "%s: the RX FIFO overflows (16 words not read)", p->cfg->name);
				return;
			}
			d->rx[d->nrx++] = tmod(d) == 0 ? d->pending : 0xFFFFFFFFu;
		}
		d->busy_until = 0;
		d->npending = 0;
		if (tmod(d) == 0 && d->ntx) {
			ssi_start(p, t);
			continue;
		}
		d->in_transfer = 0;
		flash_end(p);
	}
}

static uint32_t *ssi_reg(struct ssi *d, uint32_t off)
{
	switch (off) {
	case SSI_CTRLR0: return &d->ctrlr0;
	case SSI_CTRLR1: return &d->ctrlr1;
	case SSI_SSIENR: return &d->ssienr;
	case SSI_MWCR: return &d->mwcr;
	case SSI_SER: return &d->ser;
	case SSI_BAUDR: return &d->baudr;
	case SSI_TXFTLR: return &d->txftlr;
	case SSI_RXFTLR: return &d->rxftlr;
	case SSI_IMR: return &d->imr;
	case SSI_DMACR: return &d->dmacr;
	case SSI_DMATDLR: return &d->dmatdlr;
	case SSI_DMARDLR: return &d->dmardlr;
	case SSI_RX_SAMPLE_DLY: return &d->rx_sample_dly;
	case SSI_SPI_CTRLR0: return &d->spi_ctrlr0;
	case SSI_TXD_DRIVE_EDGE: return &d->txd_drive_edge;
	default: return NULL;
	}
}

static int ssi_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct ssi *d = p->st;
	d->used = 1;
	if (size != 4 || off & 3) {
		cms_fail(p->s, "a %u-byte load from %s at 0x%08" PRIx32 ": the model takes words",
			 size, p->cfg->name, p->cfg->base + off);
		return 0;
	}
	ssi_run(p);
	uint32_t *r = ssi_reg(d, off);
	if (r) {
		*v = *r;
		return 0;
	}
	switch (off) {
	case SSI_TXFLR: *v = d->ntx; return 0;
	case SSI_RXFLR: *v = d->nrx; return 0;
	case SSI_SR:
		*v = (d->busy_until || d->ntx ? 1u : 0u) | (d->ntx < SSI_FIFO ? 2u : 0u) |
		     (d->ntx ? 0u : 4u) | (d->nrx ? 8u : 0u) | (d->nrx == SSI_FIFO ? 16u : 0u);
		return 0;
	case SSI_ISR: case SSI_RISR: *v = 0; return 0;
	case SSI_IDR: *v = 0x51535049u; return 0;      /* the datasheet's reset values */
	case SSI_VERSION: *v = 0x3430312Au; return 0;
	case SSI_DR0:
		if (!d->nrx) {
			cms_fail(p->s, "a load from %s's DR0 with its RX FIFO empty (an underflow)",
				 p->cfg->name);
			return 0;
		}
		*v = d->rx[0];
		memmove(d->rx, d->rx + 1, --d->nrx * sizeof *d->rx);
		return 0;
	default:
		if (off >= SSI_ICR_FIRST && off <= SSI_ICR_LAST) {
			*v = 0;      /* clearing reads: nothing is pending */
			return 0;
		}
		return unmodelled(p, off, NULL, 0);
	}
}

static int ssi_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct ssi *d = p->st;
	d->used = 1;
	if (size != 4 || off & 3) {
		cms_fail(p->s, "a %u-byte store to %s at 0x%08" PRIx32 ": the model takes words",
			 size, p->cfg->name, p->cfg->base + off);
		return 0;
	}
	ssi_run(p);
	if (off == SSI_DR0) {
		if (!d->ssienr) {
			cms_fail(p->s, "a store to %s's DR0 while it is disabled (SSIENR 0)", p->cfg->name);
			return 0;
		}
		if (d->ntx == SSI_FIFO) {
			cms_fail(p->s, "%s: the TX FIFO overflows (16 words)", p->cfg->name);
			return 0;
		}
		d->tx[d->ntx++] = v;
		ssi_start(p, now(p));
		return 0;
	}
	if (off == SSI_SSIENR) {
		d->ssienr = v & 1;
		if (!d->ssienr) {     /* disabling ends a transfer and empties the FIFOs */
			if (d->in_transfer)
				flash_end(p);
			d->ntx = d->nrx = 0;
			d->busy_until = 0;
			d->npending = 0;
			d->in_transfer = 0;
		}
		return 0;
	}
	uint32_t *r = ssi_reg(d, off);
	if (!r)
		return unmodelled(p, off, name_in(ssi_names, off), 1);
	if (d->ssienr && off != SSI_SER && off != SSI_IMR && off != SSI_DMACR && off != SSI_MWCR) {
		cms_fail(p->s, "a store to %s's %s while it is enabled: DW_apb_ssi ignores it; clear "
			 "SSIENR first", p->cfg->name, name_in(ssi_names, off));
		return 0;
	}
	*r = v;
	return 0;
}

static void ssi_report(struct cms_periph *p, FILE *out)
{
	struct ssi *d = p->st;
	struct qflash *f = &d->f;
	if (!d->used)
		return;
	fprintf(out, "%-9s flash commands", p->cfg->name);
	uint32_t listed = 0;
	for (uint32_t k = 0; k < f->nruns; k++) {
		fprintf(out, " %02x", f->runs[k].cmd);
		if (f->runs[k].n > 1)
			fprintf(out, " x%" PRIu32, f->runs[k].n);
		listed += f->runs[k].n;
	}
	if (!f->ncmds)
		fprintf(out, " none");
	if (listed < f->ncmds)
		fprintf(out, " ... (%" PRIu32 " in all)", f->ncmds);
	fprintf(out, "; SR1 0x%02x, SR2 0x%02x", flash_sr1(p), f->sr2);
	if (f->writes)
		fprintf(out, ", %u status write%s", f->writes, f->writes == 1 ? "" : "s");
	if (f->qe_at) {
		char t[32];
		simc_fmt_time(cms_clock(p->s), f->qe_at, t, sizeof t);
		fprintf(out, " (QE set at %s)", t);
	}
	if (f->refused)
		fprintf(out, ", %u quad read%s ignored (QE clear)", f->refused, f->refused == 1 ? "" : "s");
	fprintf(out, "%s\n", f->cont ? ", continuous read" : "");
	fprintf(out, "%-9s ", p->cfg->name);
	if (!d->ssienr)
		fprintf(out, "disabled");
	else if (inst_l(d) == 0)
		fprintf(out, "XIP quad I/O 0xEB, no command, mode 0x%02x", xip_cmd(d));
	else
		fprintf(out, "XIP command 0x%02x", xip_cmd(d));
	fprintf(out, ": CTRLR0 0x%08" PRIx32 ", SPI_CTRLR0 0x%08" PRIx32 ", BAUDR %" PRIu32
		", RX_SAMPLE_DLY %" PRIu32 "; %u cache miss%s served\n", d->ctrlr0, d->spi_ctrlr0,
		d->baudr, d->rx_sample_dly, d->misses, d->misses == 1 ? "" : "es");
}

static const char *ssi_regname(struct cms_periph *p, uint32_t off)
{
	(void)p;
	return name_in(ssi_names, off);
}

/* PADS_QSPI: the QSPI pins' pads, kept (they drive nothing the model sees). */
struct qspipads {
	uint32_t r[7];
};

static void qspipads_reset(struct cms_periph *p)
{
	static const uint32_t init[7] = {0, 0x56, 0x52, 0x52, 0x52, 0x52, 0x5A};
	memcpy(((struct qspipads *)p->st)->r, init, sizeof init);
}

static int qspipads_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	uint32_t o = off & ~3u;
	window(&o);
	if (held(p, o, 0))
		return 0;
	if (o >= 7 * 4)
		return unmodelled(p, o, NULL, 0);
	*v = lane(((struct qspipads *)p->st)->r[o / 4], off, size);
	return 0;
}

static int qspipads_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	bus_word(&off, size, &v);
	int w = window(&off);
	if (held(p, off, 1))
		return 0;
	if (off >= 7 * 4)
		return unmodelled(p, off, NULL, 1);
	uint32_t *r = &((struct qspipads *)p->st)->r[off / 4], mask, val;
	masked(w, v, *r, &mask, &val);
	*r = merge(*r, mask, val) & (off ? 0xFF : 1);
	return 0;
}

static const char *qspipads_reg(struct cms_periph *p, uint32_t off)
{
	static const char *const names[7] = {"VOLTAGE_SELECT", "GPIO_QSPI_SCLK", "GPIO_QSPI_SD0",
					     "GPIO_QSPI_SD1", "GPIO_QSPI_SD2", "GPIO_QSPI_SD3",
					     "GPIO_QSPI_SS"};
	(void)p;
	off &= 0xFFF;
	return off < 7 * 4 && !(off & 3) ? names[off / 4] : NULL;
}

/* ---- a block without a model ------------------------------------------------------------------------------- */

static int absent_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	(void)size, (void)v;
	cms_fail(p->s, "a load from %s at 0x%08" PRIx32 ": the simulator has no model of this block yet "
		 "(docs/targets.md)", p->cfg->name, p->cfg->base + off);
	return 0;
}

static int absent_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	(void)size, (void)v;
	cms_fail(p->s, "a store to %s at 0x%08" PRIx32 ": the simulator has no model of this block yet "
		 "(docs/targets.md)", p->cfg->name, p->cfg->base + off);
	return 0;
}

/* ---- the list ------------------------------------------------------------------------------------------------ */

const struct cms_periph_ops cms_resets_ops = {
	.kind = "resets", .state = sizeof(struct resets), .reset = resets_reset, .read = resets_read,
	.write = resets_write, .reg_name = resets_reg,
};
const struct cms_periph_ops cms_xosc_ops = {
	.kind = "xosc", .state = sizeof(struct xosc), .init = xosc_init, .reset = xosc_reset,
	.read = xosc_read, .write = xosc_write, .next = xosc_next, .advance = xosc_advance,
	.reg_name = xosc_reg,
};
const struct cms_periph_ops cms_pll_ops = {
	.kind = "pll", .state = sizeof(struct pll), .reset = pll_reset, .read = pll_read,
	.write = pll_write, .next = pll_next, .advance = pll_advance, .reg_name = pll_reg,
};
const struct cms_periph_ops cms_watchdog_ops = {
	.kind = "watchdog", .state = sizeof(struct watchdog), .reset = wd_reset, .read = wd_read,
	.write = wd_write, .next = wd_next, .advance = wd_advance, .reg_name = wd_reg,
};
const struct cms_periph_ops cms_ticks_ops = {
	.kind = "ticks", .state = sizeof(struct ticks), .reset = ticks_reset, .read = ticks_read,
	.write = ticks_write, .reg_name = ticks_reg,
};
const struct cms_periph_ops cms_clocks_ops = {
	.kind = "clocks", .state = sizeof(struct clocks), .reset = clocks_reset, .read = clocks_read,
	.write = clocks_write, .report = clocks_report, .reg_name = clocks_reg,
};
const struct cms_periph_ops cms_timer_ops = {
	.kind = "timer", .state = sizeof(struct timer), .init = timer_init, .reset = timer_reset,
	.read = timer_read, .write = timer_write, .next = timer_next, .advance = timer_advance,
	.report = timer_report, .reg_name = timer_reg,
};
const struct cms_periph_ops cms_pads_ops = {
	.kind = "pads", .state = sizeof(struct pads), .reset = pads_reset, .read = pads_read,
	.write = pads_write, .reg_name = pads_reg,
};
const struct cms_periph_ops cms_sio_ops = {
	.kind = "sio", .state = sizeof(struct sio), .init = sio_init, .reset = sio_reset,
	.read = sio_read, .write = sio_write, .report = sio_report, .reg_name = sio_reg,
};
const struct cms_periph_ops cms_pl011_ops = {
	.kind = "pl011", .state = sizeof(struct pl011), .init = uart_init, .reset = uart_reset,
	.read = uart_read, .write = uart_write, .next = uart_next, .advance = uart_advance,
	.pin_changed = uart_pin_changed, .report = uart_report, .reg_name = uart_reg,
};
const struct cms_periph_ops cms_iobank_ops = {
	.kind = "iobank", .state = sizeof(struct iobank), .init = iobank_init, .reset = iobank_reset,
	.read = iobank_read, .write = iobank_write, .pin_changed = iobank_pin_changed,
	.reg_name = iobank_reg,
};
const struct cms_periph_ops cms_ssi_ops = {
	.kind = "ssi", .state = sizeof(struct ssi), .init = ssi_init, .reset = ssi_reset,
	.read = ssi_read, .write = ssi_write, .report = ssi_report, .reg_name = ssi_regname,
};
const struct cms_periph_ops cms_qspipads_ops = {
	.kind = "qspipads", .state = sizeof(struct qspipads), .reset = qspipads_reset,
	.read = qspipads_read, .write = qspipads_write, .reg_name = qspipads_reg,
};
const struct cms_periph_ops cms_absent_ops = {
	.kind = "absent", .state = 1, .read = absent_read, .write = absent_write,
};
