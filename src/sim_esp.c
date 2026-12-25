/* sim_esp.c: the ESP32-C3's (and the ESP32-C6's HP core's) peripheral
 * models, on the machine of the Cortex-M and RV32 simulator: the system
 * registers and the CPU clock, the GPIO matrix and the IO MUX, the UARTs,
 * the I2C master, SYSTIMER, the USB-Serial-JTAG port, and a register file
 * for the blocks a startup writes and nothing depends on. The specification
 * is docs/sim_esp.md; register offsets are those of Espressif's SVD (the
 * regs.gyr of each part) and of ESP-IDF v5.2.1's soc/ headers, behaviour the
 * Technical Reference Manuals'. No radio.
 *
 * Every register is a 32-bit word: an access of another size or at an
 * address that is no multiple of 4 is a bus error. */

#include "sim_cm_impl.h"

#include <inttypes.h>
#include <string.h>

enum { ESP_PINS = 32, ESP_SIGNALS = 128, ESP_SIG_GPIO = 128 };

static int word(uint32_t off, unsigned size)
{
	return size == 4 && !(off & 3);
}

/* ---- espregs: a register file that keeps what is written (§9) --------------------------- */

enum { REGS_WORDS = 1024 };
/* The seed of a random number register whose script gives none (the
 * TRNG's, sim_accel.c). */
#define ESP_RNG_SEED 0x4D6F7465u   /* the model's fixed default seed */
struct espregs {
	uint32_t w[REGS_WORDS];
	/* the `rng` parameter's register (§13.3): its offset + 1, 0 for none;
	 * the sequence's state and the words read, kept across a reset */
	uint32_t rng;
	uint64_t rng_state, rng_words;
};

static int regs_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct espregs *r = p->st;
	if (!word(off, size) || off / 4 >= REGS_WORDS)
		return -1;
	if (r->rng && off == r->rng - 1) {
		*v = cms_splitmix_word(&r->rng_state);
		r->rng_words++;
		return 0;
	}
	*v = r->w[off / 4];
	return 0;
}

static int regs_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct espregs *r = p->st;
	if (!word(off, size) || off / 4 >= REGS_WORDS)
		return -1;
	if (r->rng && off == r->rng - 1) {
		cms_fail(p->s, "a store to %s at 0x%08" PRIx32 ": the random number register is read-only",
			 p->cfg->name, p->cfg->base + off);
		return 0;
	}
	r->w[off / 4] = v;
	/* a software reset (§9): parameters reset (the register's offset) and
	 * reset_mask (its bits), the part's RESET (docs/manifest.md §24.4) */
	uint32_t mask = cms_param(p, "reset_mask", 0);
	if (mask && off == cms_param(p, "reset", 0) && (v & mask))
		cms_sys_reset(p->s, p->cfg->name);
	return 0;
}

static int regs_init(struct cms_periph *p)
{
	struct espregs *r = p->st;
	uint32_t at = cms_param(p, "rng", 0xFFFFFFFFu);
	if (at != 0xFFFFFFFFu && (at & 3 || at / 4 >= REGS_WORDS)) {
		error_plain("espregs %s: rng is the offset of a register of the block, a multiple of 4 "
			    "below 0x%x", p->cfg->name, REGS_WORDS * 4);
		return -1;
	}
	r->rng = at == 0xFFFFFFFFu ? 0 : at + 1;
	r->rng_state = ESP_RNG_SEED;
	return 0;
}

static void regs_reset(struct cms_periph *p)
{
	struct espregs *r = p->st;
	memset(r->w, 0, sizeof r->w);
}

static void regs_report(struct cms_periph *p, FILE *out)
{
	struct espregs *r = p->st;
	if (r->rng_words)
		fprintf(out, "%-9s %" PRIu64 " random word%s read\n", p->cfg->name, r->rng_words,
			r->rng_words == 1 ? "" : "s");
}

const struct cms_periph_ops cms_espregs_ops = {
	.kind = "espregs", .state = sizeof(struct espregs), .init = regs_init, .reset = regs_reset,
	.read = regs_read, .write = regs_write, .report = regs_report,
};

/* ---- espradio: a radio's registers, which the simulator does not model (§16) ---------------- */

/* The first access ends the run with CMS_STOP_RADIO: the point where a
 * program needs the radio, as the BLE run's stub PHY is (docs/blob_osi.md
 * §6.3). A load reads 0, which no instruction after it sees. */
static int radio_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	(void)size;
	*v = 0;
	cms_stop_radio(p->s, p->cfg->name, p->cfg->base + off);
	return 0;
}

static int radio_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	(void)size, (void)v;
	cms_stop_radio(p->s, p->cfg->name, p->cfg->base + off);
	return 0;
}

const struct cms_periph_ops cms_espradio_ops = {
	.kind = "espradio", .state = 1, .read = radio_read, .write = radio_write,
};

/* `trng SEED` on a machine whose random number register is an espregs
 * block's (§13.3): 0, or -1 when it has none. */
int cms_esp_rng_seed(struct cms *s, uint64_t seed)
{
	for (int n = 0;; n++) {
		struct cms_periph *p = cms_find_periph(s, "espregs", n);
		if (!p)
			return -1;
		struct espregs *r = p->st;
		if (r->rng) {
			r->rng_state = seed;
			return 0;
		}
	}
}

/* ---- espsys: SYSTEM, the CPU clock (§3) -------------------------------------------------- */

enum { SYS_CPU_PER_CONF = 0x08, SYS_SYSCLK_CONF = 0x58, SYS_RC_FAST_HZ = 17500000 };

/* The CPU clock of the registers as they are; 0 for a setting the model
 * does not have. */
static uint64_t sys_cpu_hz(struct cms_periph *p)
{
	struct espregs *r = p->st;
	uint32_t per = r->w[SYS_CPU_PER_CONF / 4], clk = r->w[SYS_SYSCLK_CONF / 4];
	uint32_t div = (clk & 0x3FF) + 1;
	switch (clk >> 10 & 3) {
	case 0: return cms_param(p, "xtal", 40000000) / div;
	case 1: return (per & 3) == 0 ? 80000000 : (per & 3) == 1 ? 160000000 : 0;
	case 2: return SYS_RC_FAST_HZ / div;
	default: return 0;
	}
}

/* The APB clock: 80 MHz while the CPU runs from the PLL, else the CPU's. */
static uint64_t esp_apb_hz(struct cms *s)
{
	struct cms_periph *p = cms_find_periph(s, "espsys", 0);
	if (!p)
		return cms_clock(s) / 2;
	return (((struct espregs *)p->st)->w[SYS_SYSCLK_CONF / 4] >> 10 & 3) == 1 ? 80000000
		: cms_core_clock(s);
}

static void sys_reset(struct cms_periph *p)
{
	struct espregs *r = p->st;
	memset(r, 0, sizeof *r);
	/* as the second-stage bootloader leaves them: the CPU on the 480 MHz
	 * PLL at 80 MHz (the registers' own reset values are 0xC and 0x1, the
	 * crystal divided by 2) */
	r->w[SYS_CPU_PER_CONF / 4] = 0xC;
	r->w[SYS_SYSCLK_CONF / 4] = 0x401;
	/* the crypto blocks unclocked and held in reset, as the SVD's reset
	 * values have them (§13) */
	r->w[ESP_SYS_PERIP_CLK_EN1 / 4] = 0x200;
	r->w[ESP_SYS_PERIP_RST_EN1 / 4] = 0x1FE;
	cms_set_core_clock(p->s, sys_cpu_hz(p));
}

uint32_t cms_esp_system(struct cms *s, uint32_t off, uint32_t dflt)
{
	struct cms_periph *p = cms_find_periph(s, "espsys", 0);
	if (!p || off / 4 >= REGS_WORDS)
		return dflt;
	return ((struct espregs *)p->st)->w[off / 4];
}

static int sys_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	if (regs_write(p, off, size, v) != 0)
		return -1;
	if (off == SYS_CPU_PER_CONF || off == SYS_SYSCLK_CONF) {
		uint64_t hz = sys_cpu_hz(p);
		if (!hz || hz > cms_clock(p->s))
			cms_fail(p->s, "%s: a CPU clock the model does not have (CPU_PER_CONF 0x%08" PRIx32
				 ", SYSCLK_CONF 0x%08" PRIx32 "): the crystal or the RC oscillator divided, "
				 "or the PLL at 80 or 160 MHz, up to the machine's clock", p->cfg->name,
				 ((struct espregs *)p->st)->w[SYS_CPU_PER_CONF / 4],
				 ((struct espregs *)p->st)->w[SYS_SYSCLK_CONF / 4]);
		else
			cms_set_core_clock(p->s, hz);
	}
	return 0;
}

static void sys_report(struct cms_periph *p, FILE *out)
{
	fprintf(out, "%-9s cpu %" PRIu64 " Hz, apb %" PRIu64 " Hz\n", p->cfg->name, cms_core_clock(p->s),
		esp_apb_hz(p->s));
}

const struct cms_periph_ops cms_espsys_ops = {
	.kind = "espsys", .state = sizeof(struct espregs), .reset = sys_reset, .read = regs_read,
	.write = sys_write, .report = sys_report,
};

/* ---- espgpio and espiomux: the pins (§4) -------------------------------------------------- */

enum {
	G_OUT = 0x04, G_OUT_W1TS = 0x08, G_OUT_W1TC = 0x0C, G_ENABLE = 0x20, G_ENABLE_W1TS = 0x24,
	G_ENABLE_W1TC = 0x28, G_STRAP = 0x38, G_IN = 0x3C, G_STATUS = 0x44, G_STATUS_W1TS = 0x48,
	G_STATUS_W1TC = 0x4C, G_PCPU_INT = 0x5C, G_PIN0 = 0x74, G_IN_SEL0 = 0x154, G_OUT_SEL0 = 0x554,
	G_CLOCK_GATE = 0x62C, G_DATE = 0x6FC,
};

struct espgpio {
	uint32_t out, enable, status, gate;
	uint32_t pin[ESP_PINS];
	uint8_t in_sel[ESP_SIGNALS];
	uint16_t out_sel[ESP_PINS];
	uint32_t in;              /* the inputs as last seen, for the edges */
	uint8_t driven;           /* the pins have been driven since the reset */
	int npins, irq;
	int insel;                /* the width of FUNCn_IN_SEL_CFG's in_sel: 5, or the C6's 6 */
};

struct espiomux {
	uint32_t ctrl, reg[ESP_PINS];
	int npins, txd, rxd;
	uint32_t gpio0;           /* the pins whose function 0 is the GPIO matrix */
};

static int esp_signal_out(struct cms *s, unsigned sig, int *out, int *oe);

/* How a pin is used by its IO MUX register: 1 through the GPIO matrix
 * (function 1, or function 0 where that is the GPIO), 2 UART0's TXD and 3
 * its RXD directly (function 0 of their pins), 0 another function. */
static int pin_use(struct cms *s, int pin)
{
	struct cms_periph *p = cms_find_periph(s, "espiomux", 0);
	if (!p)
		return 1;
	struct espiomux *m = p->st;
	unsigned sel = m->reg[pin] >> 12 & 7;
	if (sel == 1 || (sel == 0 && (m->gpio0 >> pin & 1)))
		return 1;
	return sel == 0 && pin == m->txd ? 2 : sel == 0 && pin == m->rxd ? 3 : 0;
}

/* A pin's input to the GPIO and the peripherals: its level, a pull's when
 * nobody drives it (the pull-up before the pull-down), 0 with the input
 * disabled. */
static int pin_in(struct cms *s, int pin)
{
	struct cms_periph *p = cms_find_periph(s, "espiomux", 0);
	uint32_t r = p ? ((struct espiomux *)p->st)->reg[pin] : 0x200;
	if (!(r & 0x200))
		return 0;
	if (cms_pin_level(s, pin) == SIMC_Z)
		return r & 0x100 ? 1 : 0;
	return cms_pin_logic(s, pin);
}

/* A peripheral's input signal: a pin through the GPIO matrix (the
 * signal's FUNCn_IN_SEL_CFG: sel, the pin or a constant, the inversion),
 * else its own pin through the IO MUX (direct, -1: none), else idle. */
static int esp_signal_in(struct cms *s, unsigned sig, int direct, int idle)
{
	struct cms_periph *p = cms_find_periph(s, "espgpio", 0);
	if (!p)
		return idle;
	struct espgpio *g = p->st;
	/* in_sel, then in_inv_sel, then sel; the constants are 0x1E high and
	 * 0x1F low, on the C6 0x38 and 0x3C (gpio_sig_map.h) */
	unsigned c = g->in_sel[sig], mask = (1u << g->insel) - 1;
	if (!(c >> (g->insel + 1) & 1))
		return direct >= 0 && pin_use(s, direct) == 3 ? pin_in(s, direct) : idle;
	unsigned src = c & mask, one = g->insel == 5 ? 0x1E : 0x38;
	int v = src == one ? 1 : src >= (unsigned)g->npins ? 0 : pin_in(s, (int)src);
	return c >> g->insel & 1 ? !v : v;
}

/* What the part drives each pin to. */
static void esp_pins_update(struct cms *s)
{
	struct cms_periph *p = cms_find_periph(s, "espgpio", 0);
	if (!p)
		return;
	struct espgpio *g = p->st;
	for (int k = 0; k < g->npins; k++) {
		int out = 0, oe = 0, use = pin_use(s, k), lp = cms_esp_lp_pin(s, k, &out, &oe);
		if (lp) {   /* an LP pin the LP side owns (§15.5) */
			if (lp == 2 && out)
				oe = 0;   /* an LP I2C line: open drain */
			cms_pin_drive(s, k, !oe ? SIMC_Z : out ? SIMC_HIGH : SIMC_LOW);
			continue;
		}
		if (use == 1) {
			unsigned c = g->out_sel[k];
			if ((c & 0xFF) == ESP_SIG_GPIO) {
				out = (int)(g->out >> k & 1), oe = (int)(g->enable >> k & 1);
			} else {
				esp_signal_out(s, c & 0xFF, &out, &oe);
				if (c & 0x200)
					oe = (int)(g->enable >> k & 1);
			}
			if (c & 0x100)
				out = !out;
			if (c & 0x400)
				oe = !oe;
		} else if (use == 2) {
			struct cms_periph *u = cms_find_periph(s, "espuart", 0);
			if (u)
				esp_signal_out(s, cms_param(u, "signal", 6), &out, &oe);
		}
		if (oe && out && (g->pin[k] & 4))
			oe = 0;   /* an open-drain pad lets a 1 go */
		cms_pin_drive(s, k, !oe ? SIMC_Z : out ? SIMC_HIGH : SIMC_LOW);
	}
}

void cms_esp_pins(struct cms *s)
{
	esp_pins_update(s);
}

static void gpio_line(struct cms_periph *p)
{
	struct espgpio *g = p->st;
	uint32_t on = 0;
	for (int k = 0; k < g->npins; k++)
		if (g->pin[k] >> 13 & 1)
			on |= 1u << k;
	cms_irq_level(p->s, g->irq, (g->status & on) != 0);
}

/* The inputs now: the edges since they were last seen and the levels set
 * the interrupt status by each pin's int_type. */
static void gpio_inputs(struct cms_periph *p)
{
	struct espgpio *g = p->st;
	uint32_t in = 0;
	for (int k = 0; k < g->npins; k++)
		in |= (uint32_t)pin_in(p->s, k) << k;
	uint32_t rose = in & ~g->in, fell = ~in & g->in;
	g->in = in;
	for (int k = 0; k < g->npins; k++) {
		unsigned type = g->pin[k] >> 7 & 7;
		uint32_t b = 1u << k;
		if ((type == 1 && (rose & b)) || (type == 2 && (fell & b)) || (type == 3 && ((rose | fell) & b)) ||
		    (type == 4 && !(in & b)) || (type == 5 && (in & b)))
			g->status |= b;
	}
	gpio_line(p);
}

static int gpio_init(struct cms_periph *p)
{
	struct espgpio *g = p->st;
	uint32_t n = cms_param(p, "pins", 22), irq = cms_param(p, "irq", 16), w = cms_param(p, "insel", 5);
	if (n < 1 || n > ESP_PINS || irq >= CM_MAX_IRQS || (w != 5 && w != 6)) {
		error_plain("espgpio %s: pins is 1 to %d, irq below %d and insel 5 or 6", p->cfg->name, ESP_PINS,
			    CM_MAX_IRQS);
		return -1;
	}
	g->npins = (int)n, g->irq = (int)irq, g->insel = (int)w;
	return 0;
}

static void gpio_reset(struct cms_periph *p)
{
	struct espgpio *g = p->st;
	int n = g->npins, irq = g->irq, w = g->insel;
	memset(g, 0, sizeof *g);
	g->npins = n, g->irq = irq, g->insel = w, g->gate = 1;
	for (int k = 0; k < ESP_PINS; k++)
		g->out_sel[k] = ESP_SIG_GPIO;
	cms_irq_level(p->s, irq, 0);
}

static int gpio_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct espgpio *g = p->st;
	if (!word(off, size))
		return -1;
	*v = 0;
	if (off == G_OUT)
		*v = g->out;
	else if (off == G_ENABLE)
		*v = g->enable;
	else if (off == G_IN) {
		gpio_inputs(p);
		*v = g->in;
	} else if (off == G_STATUS)
		*v = g->status;
	else if (off == G_PCPU_INT) {
		for (int k = 0; k < g->npins; k++)
			if (g->pin[k] >> 13 & 1)
				*v |= g->status & (1u << k);
	} else if (off >= G_PIN0 && off < G_PIN0 + 4u * (unsigned)g->npins)
		*v = g->pin[(off - G_PIN0) / 4];
	else if (off >= G_IN_SEL0 && off < G_IN_SEL0 + 4 * ESP_SIGNALS)
		*v = g->in_sel[(off - G_IN_SEL0) / 4];
	else if (off >= G_OUT_SEL0 && off < G_OUT_SEL0 + 4u * (unsigned)g->npins)
		*v = g->out_sel[(off - G_OUT_SEL0) / 4];
	else if (off == G_CLOCK_GATE)
		*v = g->gate;
	else if (off == G_DATE)
		*v = 0x02006130;
	else if (off != G_STRAP && off != G_OUT_W1TS && off != G_OUT_W1TC && off != G_ENABLE_W1TS &&
		 off != G_ENABLE_W1TC && off != G_STATUS_W1TS && off != G_STATUS_W1TC && off >= G_OUT)
		return -1;
	return 0;
}

static int gpio_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct espgpio *g = p->st;
	if (!word(off, size))
		return -1;
	uint32_t mask = g->npins == 32 ? 0xFFFFFFFFu : (1u << g->npins) - 1;
	switch (off) {
	case G_OUT: g->out = v & mask; break;
	case G_OUT_W1TS: g->out |= v & mask; break;
	case G_OUT_W1TC: g->out &= ~v; break;
	case G_ENABLE: g->enable = v & mask; break;
	case G_ENABLE_W1TS: g->enable |= v & mask; break;
	case G_ENABLE_W1TC: g->enable &= ~v; break;
	case G_STATUS: g->status = v & mask; break;
	case G_STATUS_W1TS: g->status |= v & mask; break;
	case G_STATUS_W1TC: g->status &= ~v; break;
	case G_CLOCK_GATE: g->gate = v & 1; break;
	default:
		if (off >= G_PIN0 && off < G_PIN0 + 4u * (unsigned)g->npins)
			g->pin[(off - G_PIN0) / 4] = v & 0x3FF9F;
		else if (off >= G_IN_SEL0 && off < G_IN_SEL0 + 4 * ESP_SIGNALS)
			g->in_sel[(off - G_IN_SEL0) / 4] = (uint8_t)(v & ((4u << g->insel) - 1));
		else if (off >= G_OUT_SEL0 && off < G_OUT_SEL0 + 4u * (unsigned)g->npins)
			g->out_sel[(off - G_OUT_SEL0) / 4] = v & 0x7FF;
		else if (off >= G_OUT && off != G_STRAP && off != G_IN && off != G_PCPU_INT && off != G_DATE)
			return -1;
		break;
	}
	esp_pins_update(p->s);
	gpio_inputs(p);   /* a level type still there sets its status again */
	return 0;
}

/* What the part drives from its reset on (UART0's TXD idles high through
 * the IO MUX): the simulator lets every pin go at a reset, so the first
 * step after one drives them. */
static void gpio_advance(struct cms_periph *p, uint64_t at)
{
	struct espgpio *g = p->st;
	(void)at;
	if (!g->driven) {
		g->driven = 1;
		esp_pins_update(p->s);
		gpio_inputs(p);
	}
}

static uint64_t gpio_next(struct cms_periph *p)
{
	return ((struct espgpio *)p->st)->driven ? UINT64_MAX : cms_now(p->s);
}

static void gpio_pin_changed(struct cms_periph *p, int pin, int level, uint64_t t)
{
	(void)pin, (void)level, (void)t;
	gpio_inputs(p);
}

static void gpio_report(struct cms_periph *p, FILE *out)
{
	struct espgpio *g = p->st;
	fprintf(out, "%-9s out 0x%08" PRIx32 ", enable 0x%08" PRIx32 ", in 0x%08" PRIx32 "\n", p->cfg->name,
		g->out, g->enable, g->in);
}

const struct cms_periph_ops cms_espgpio_ops = {
	.kind = "espgpio", .state = sizeof(struct espgpio), .init = gpio_init, .reset = gpio_reset,
	.read = gpio_read, .write = gpio_write, .next = gpio_next, .advance = gpio_advance,
	.pin_changed = gpio_pin_changed, .report = gpio_report,
};

static void mux_reset(struct cms_periph *p)
{
	struct espiomux *m = p->st;
	/* a register a pin of the GPIO block */
	struct cms_periph *g = cms_find_periph(p->s, "espgpio", 0);
	m->npins = g ? ((struct espgpio *)g->st)->npins : 22;
	m->txd = (int)cms_param(p, "txd", 0xFF), m->rxd = (int)cms_param(p, "rxd", 0xFF);
	m->gpio0 = cms_param(p, "gpio0", 0);
	m->ctrl = 0x7FF;
	for (int k = 0; k < ESP_PINS; k++)   /* function 0; the C3's: input on, pulled up */
		m->reg[k] = cms_param(p, "reset", 0xB00);
	/* UART0's RX pin as the boot ROM leaves it on every part: input on,
	 * pulled up (§4) */
	if (m->rxd < ESP_PINS)
		m->reg[m->rxd] |= 0x300;
}

static int mux_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct espiomux *m = p->st;
	if (!word(off, size) || (off > 4u * (unsigned)m->npins && off != 0xFC))
		return -1;
	*v = off == 0 ? m->ctrl : off == 0xFC ? 0x02006050 : m->reg[off / 4 - 1];
	return 0;
}

static int mux_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct espiomux *m = p->st;
	if (!word(off, size) || (off > 4u * (unsigned)m->npins && off != 0xFC))
		return -1;
	if (off == 0)
		m->ctrl = v & 0xFFF;
	else if (off != 0xFC)
		m->reg[off / 4 - 1] = v & 0xFF9F;
	esp_pins_update(p->s);
	struct cms_periph *g = cms_find_periph(p->s, "espgpio", 0);
	if (g)
		gpio_inputs(g);
	return 0;
}

const struct cms_periph_ops cms_espiomux_ops = {
	.kind = "espiomux", .state = sizeof(struct espiomux), .reset = mux_reset,
	.read = mux_read, .write = mux_write,
};

/* ---- espuart (§5) -------------------------------------------------------------------------- */

enum {
	U_FIFO = 0x00, U_INT_RAW = 0x04, U_INT_ST = 0x08, U_INT_ENA = 0x0C, U_INT_CLR = 0x10,
	U_CLKDIV = 0x14, U_STATUS = 0x1C, U_CONF0 = 0x20, U_CONF1 = 0x24, U_CLK_CONF = 0x78,
	U_WORDS = 64, U_DEPTH = 128, U_LOG = 256,
	UI_RXFIFO_FULL = 1 << 0, UI_TXFIFO_EMPTY = 1 << 1, UI_FRM_ERR = 1 << 3, UI_RXFIFO_OVF = 1 << 4,
	UI_TX_DONE = 1 << 14,
};

struct espuart {
	uint32_t w[U_WORDS];      /* the registers as written */
	uint8_t tx[U_DEPTH], rx[U_DEPTH];
	uint16_t txh, txn, rxh, rxn;
	uint8_t tx_busy, frame[12], nbits, tx_bit, line;
	uint64_t tx_t0;
	uint8_t rx_busy, rx_bit, rx_level;
	uint16_t rx_shift;
	uint64_t rx_t0;
	uint32_t raw;
	int irq, unit, signal;
	uint8_t log[U_LOG];
	uint32_t nlog, sent, received;
};

/* Time-base cycles of n half bits: a bit is (sclk_div_num + 1) x (clkdiv +
 * frag / 16) cycles of the clock sclk_sel picks. */
static uint64_t uart_halfbits(struct cms_periph *p, uint64_t n)
{
	struct espuart *u = p->st;
	uint32_t cc = u->w[U_CLK_CONF / 4], cd = u->w[U_CLKDIV / 4];
	uint64_t sclk = (cc >> 20 & 3) == 1 ? esp_apb_hz(p->s) : (cc >> 20 & 3) == 2 ? SYS_RC_FAST_HZ
		: (cc >> 20 & 3) == 3 ? 40000000u : 0;
	uint32_t fixed = cms_param(p, "sclk", 0);   /* the C6's, chosen in PCR (§11) */
	if (fixed) {
		sclk = fixed;
		cc = 0;
	}
	uint64_t div = (uint64_t)((cc >> 12 & 0xFF) + 1) * (16 * (cd & 0xFFF) + (cd >> 20 & 0xF));
	if (!sclk || !div)
		return UINT64_MAX;
	return simc_muldiv(n * div, cms_clock(p->s), 32 * sclk);
}

static void uart_ints(struct cms_periph *p)
{
	struct espuart *u = p->st;
	uint32_t c1 = u->w[U_CONF1 / 4];
	if (u->rxn && u->rxn >= (c1 & 0x1FF))
		u->raw |= UI_RXFIFO_FULL;
	if (u->txn < (c1 >> 9 & 0x1FF))
		u->raw |= UI_TXFIFO_EMPTY;
	cms_irq_level(p->s, u->irq, (u->raw & u->w[U_INT_ENA / 4]) != 0);
}

static void uart_rx_level(struct cms_periph *p, int lv, uint64_t t)
{
	struct espuart *u = p->st;
	if (!u->rx_busy && u->rx_level && !lv && uart_halfbits(p, 1) != UINT64_MAX) {
		u->rx_busy = 1, u->rx_bit = 0, u->rx_shift = 0, u->rx_t0 = t;
		cms_exact(p, 1);
	}
	u->rx_level = (uint8_t)lv;
}

static void uart_tx_level(struct cms_periph *p, int lv, uint64_t t)
{
	struct espuart *u = p->st;
	if (u->line != lv) {
		u->line = (uint8_t)lv;
		esp_pins_update(p->s);
	}
	if (u->w[U_CONF0 / 4] & 1u << 14)
		uart_rx_level(p, lv, t);   /* loopback: the receiver hears the transmitter */
}

/* The next frame from the TX FIFO, at t: 8N1 by CONF0's reset value. */
static void uart_tx_start(struct cms_periph *p, uint64_t t)
{
	struct espuart *u = p->st;
	uint32_t c0 = u->w[U_CONF0 / 4];
	if (!u->txn || uart_halfbits(p, 1) == UINT64_MAX) {
		if (u->tx_busy)
			u->raw |= UI_TX_DONE;
		u->tx_busy = 0;
		uart_ints(p);
		return;
	}
	uint8_t b = u->tx[u->txh];
	u->txh = (uint16_t)((u->txh + 1) % U_DEPTH);
	u->txn--;
	int bits = 5 + (int)(c0 >> 2 & 3), n = 0, ones = 0;
	u->frame[n++] = 0;
	for (int i = 0; i < bits; i++) {
		u->frame[n++] = b >> i & 1;
		ones += b >> i & 1;
	}
	if (c0 & 2)   /* parity_en; parity 1: odd */
		u->frame[n++] = (uint8_t)((ones & 1) ^ (int)(c0 & 1));
	u->frame[n++] = 1;
	if ((c0 >> 4 & 3) >= 2)
		u->frame[n++] = 1;   /* 1.5 and 2 stop bits: two */
	u->nbits = (uint8_t)n;
	u->tx_busy = 1, u->tx_t0 = t, u->tx_bit = 0;
	u->sent++;
	if (u->nlog < U_LOG)
		u->log[u->nlog] = b;
	u->nlog++;
	cms_exact(p, 1);
	uart_tx_level(p, 0, t);
	uart_ints(p);
}

static void uart_rx_sample(struct cms_periph *p)
{
	struct espuart *u = p->st;
	uint32_t c0 = u->w[U_CONF0 / 4];
	int bits = 5 + (int)(c0 >> 2 & 3), par = (c0 & 2) != 0, lv = u->rx_level;
	if (u->rx_bit == 0 && lv) {
		u->rx_busy = 0;   /* a glitch, no start bit */
		return;
	}
	if (u->rx_bit >= 1 && u->rx_bit <= bits)
		u->rx_shift |= (uint16_t)(lv << (u->rx_bit - 1));
	if (u->rx_bit == bits + par + 1) {
		if (!lv)
			u->raw |= UI_FRM_ERR;
		if (u->rxn == U_DEPTH) {
			u->raw |= UI_RXFIFO_OVF;   /* the frame is lost */
		} else {
			u->rx[(u->rxh + u->rxn) % U_DEPTH] = (uint8_t)u->rx_shift;
			u->rxn++;
			u->received++;
		}
		u->rx_busy = 0;
		uart_ints(p);
		return;
	}
	u->rx_bit++;
}

static uint64_t uart_next(struct cms_periph *p)
{
	struct espuart *u = p->st;
	uint64_t tt = u->tx_busy ? u->tx_t0 + uart_halfbits(p, 2 * ((uint64_t)u->tx_bit + 1)) : UINT64_MAX;
	uint64_t tr = u->rx_busy ? u->rx_t0 + uart_halfbits(p, 2 * (uint64_t)u->rx_bit + 1) : UINT64_MAX;
	return tt < tr ? tt : tr;
}

static void uart_advance(struct cms_periph *p, uint64_t at)
{
	struct espuart *u = p->st;
	for (;;) {
		uint64_t tt = u->tx_busy ? u->tx_t0 + uart_halfbits(p, 2 * ((uint64_t)u->tx_bit + 1)) : UINT64_MAX;
		uint64_t tr = u->rx_busy ? u->rx_t0 + uart_halfbits(p, 2 * (uint64_t)u->rx_bit + 1) : UINT64_MAX;
		if (tt > at && tr > at)
			break;
		if (tt <= tr) {
			u->tx_bit++;
			if (u->tx_bit < u->nbits)
				uart_tx_level(p, u->frame[u->tx_bit], tt);
			else
				uart_tx_start(p, tt);
		} else {
			uart_rx_sample(p);
		}
	}
	if (!u->tx_busy && !u->rx_busy)
		cms_exact(p, 0);
}

static int uart_init(struct cms_periph *p)
{
	struct espuart *u = p->st;
	uint32_t irq = cms_param(p, "irq", 21), sig = cms_param(p, "signal", 6);
	if (irq >= CM_MAX_IRQS || sig >= ESP_SIGNALS) {
		error_plain("espuart %s: irq is below %d and signal below %d", p->cfg->name, CM_MAX_IRQS,
			    ESP_SIGNALS);
		return -1;
	}
	u->irq = (int)irq, u->signal = (int)sig, u->unit = (int)cms_param(p, "unit", 0);
	return 0;
}

static void uart_reset(struct cms_periph *p)
{
	struct espuart *u = p->st;
	int irq = u->irq, sig = u->signal, unit = u->unit;
	uint32_t sent = u->sent, received = u->received, nlog = u->nlog;
	uint8_t log[U_LOG];
	memcpy(log, u->log, sizeof log);
	memset(u, 0, sizeof *u);
	u->irq = irq, u->signal = sig, u->unit = unit;
	u->sent = sent, u->received = received, u->nlog = nlog;
	memcpy(u->log, log, sizeof log);
	u->w[U_CLKDIV / 4] = 0x2B6;
	u->w[U_CONF0 / 4] = 0x1000001C;
	u->w[U_CONF1 / 4] = 0xC060;
	u->w[U_CLK_CONF / 4] = 0x03701000;
	u->line = 1, u->rx_level = 1;
	cms_exact(p, 0);
	uart_ints(p);
}

static int uart_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct espuart *u = p->st;
	if (!word(off, size) || off / 4 >= U_WORDS)
		return -1;
	switch (off) {
	case U_FIFO:
		*v = 0;
		if (u->rxn) {
			*v = u->rx[u->rxh];
			u->rxh = (uint16_t)((u->rxh + 1) % U_DEPTH);
			u->rxn--;
		}
		break;
	case U_INT_RAW: *v = u->raw; break;
	case U_INT_ST: *v = u->raw & u->w[U_INT_ENA / 4]; break;
	case U_INT_CLR: *v = 0; break;
	case U_STATUS:
		*v = u->rxn | (uint32_t)u->rx_level << 15 | (uint32_t)u->txn << 16 | (uint32_t)u->line << 31;
		break;
	default: *v = u->w[off / 4]; break;
	}
	return 0;
}

static int uart_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct espuart *u = p->st;
	if (!word(off, size) || off / 4 >= U_WORDS)
		return -1;
	switch (off) {
	case U_FIFO:
		if (u->txn < U_DEPTH) {   /* a byte written to a full FIFO is lost */
			u->tx[(u->txh + u->txn) % U_DEPTH] = (uint8_t)v;
			u->txn++;
		}
		if (!u->tx_busy)
			uart_tx_start(p, cms_now(p->s));
		break;
	case U_INT_CLR: u->raw &= ~v; break;
	case U_INT_RAW: case U_INT_ST: case U_STATUS: break;
	case U_CONF0:
		u->w[off / 4] = v;
		/* rxfifo_rst and txfifo_rst: bits 17 and 18 on the C3, 22 and 23 on
		 * the C6 (parameter rxrst, §11) */
		if (v & 1u << cms_param(p, "rxrst", 17))
			u->rxn = 0;
		if (v & 1u << (cms_param(p, "rxrst", 17) + 1))
			u->txn = 0;
		break;
	default:
		/* the C6's REG_UPDATE (§11): the configuration is taken at once,
		 * and the bit reads 0 again */
		if (off != cms_param(p, "update", 0) || !off)
			u->w[off / 4] = v;
		break;
	}
	uart_ints(p);
	return 0;
}

static void uart_pin_changed(struct cms_periph *p, int pin, int level, uint64_t t)
{
	struct espuart *u = p->st;
	struct cms_periph *m = cms_find_periph(p->s, "espiomux", 0);
	(void)pin, (void)level;
	if (u->w[U_CONF0 / 4] & 1u << 14)
		return;
	int direct = u->unit == 0 && m ? ((struct espiomux *)m->st)->rxd : -1;
	uart_rx_level(p, esp_signal_in(p->s, (unsigned)u->signal, direct < ESP_PINS ? direct : -1, 1), t);
}

static void uart_report(struct cms_periph *p, FILE *out)
{
	struct espuart *u = p->st;
	if (!u->sent && !u->received)
		return;
	fprintf(out, "%-9s tx ", p->cfg->name);
	simc_put_string(out, u->log, u->nlog < U_LOG ? u->nlog : U_LOG);
	fprintf(out, " (%" PRIu32 " byte%s), rx %" PRIu32 " byte%s\n", u->sent, u->sent == 1 ? "" : "s",
		u->received, u->received == 1 ? "" : "s");
}

const struct cms_periph_ops cms_espuart_ops = {
	.kind = "espuart", .state = sizeof(struct espuart), .init = uart_init, .reset = uart_reset,
	.read = uart_read, .write = uart_write, .next = uart_next, .advance = uart_advance,
	.pin_changed = uart_pin_changed, .report = uart_report,
};

/* ---- espi2c: the I2C master (§6) ------------------------------------------------------------ */

enum {
	I_SCL_LOW = 0x00, I_CTR = 0x04, I_SR = 0x08, I_TO = 0x0C, I_FIFO_CONF = 0x18, I_DATA = 0x1C, I_INT_RAW = 0x20,
	I_INT_CLR = 0x24, I_INT_ENA = 0x28, I_INT_ST = 0x2C, I_SDA_HOLD = 0x30, I_SDA_SAMPLE = 0x34,
	I_SCL_HIGH = 0x38, I_START_HOLD = 0x40, I_RSTART_SETUP = 0x44, I_STOP_HOLD = 0x48,
	I_STOP_SETUP = 0x4C, I_CLK_CONF = 0x54, I_COMD0 = 0x58, I_DATE = 0xF8,
	I_WORDS = 64, I_DEPTH = 32, I_QUEUE = 48, I_CMDS = 8,
	II_END_DETECT = 1 << 3, II_BYTE_DONE = 1 << 4, II_TXFIFO_UDF = 1 << 6, II_TRANS_COMPLETE = 1 << 7,
	II_ARB_LOST = 1 << 5, II_TIMEOUT = 1 << 8, II_NACK = 1 << 10,
	IC_RSTART = 6, IC_WRITE = 1, IC_READ = 3, IC_STOP = 2, IC_END = 4,
};

/* A step of the master's wave: after dt cycles of its clock, what it does. */
enum { IQ_SCL0, IQ_SCL1, IQ_SDA0, IQ_SDA1, IQ_BIT, IQ_ACK, IQ_BYTE, IQ_NEXT, IQ_COMPLETE };
struct i2c_step {
	uint16_t dt;
	uint8_t op;
};

struct espi2c {
	uint32_t w[I_WORDS];
	uint8_t tx[I_DEPTH], rx[I_DEPTH];
	uint8_t txh, txn, rxh, rxn;
	uint32_t raw;
	uint8_t scl, sda;         /* what the master drives: 1 lets the line go */
	uint8_t busy, held;       /* a transaction runs; an END holds SCL low */
	uint8_t cmd, left;        /* the command running, its bytes left */
	uint8_t shift, nbit, resp;
	struct i2c_step q[I_QUEUE];
	uint8_t qh, qn;
	uint64_t t;               /* when the queue's head is due */
	uint64_t stretched;       /* time SCL was first released but held low */
	uint32_t writes, reads, nacks;
	int irq, sig_scl, sig_sda;
	int pin_scl, pin_sda;     /* its lines on pins of their own (the C6's LP I2C, §15.5); -1: the matrix's */
};

/* SDA as the master samples it: through the matrix, or its own pin (a
 * line nobody drives is pulled up). */
static int i2c_sda_in(struct cms_periph *p)
{
	struct espi2c *c = p->st;
	if (c->pin_sda >= 0)
		return cms_pin_level(p->s, c->pin_sda) == SIMC_Z ? 1 : cms_pin_logic(p->s, c->pin_sda);
	return esp_signal_in(p->s, (unsigned)c->sig_sda, -1, 1);
}

static void i2c_line(struct cms_periph *p)
{
	struct espi2c *c = p->st;
	cms_irq_level(p->s, c->irq, (c->raw & c->w[I_INT_ENA / 4]) != 0);
}

/* Time-base cycles of n cycles of the master's clock: the source (hz)
 * divided by sclk_div_num + 1. */
static uint64_t i2c_cycles(struct cms_periph *p, uint64_t n)
{
	struct espi2c *c = p->st;
	uint64_t hz = cms_param(p, "hz", 40000000);
	return simc_muldiv(n * ((c->w[I_CLK_CONF / 4] & 0xFF) + 1), cms_clock(p->s), hz);
}

static void i2c_push(struct espi2c *c, uint32_t dt, int op)
{
	if (c->qn == I_QUEUE)
		return;
	struct i2c_step *q = &c->q[(c->qh + c->qn++) % I_QUEUE];
	q->dt = (uint16_t)(dt > 0xFFFF ? 0xFFFF : dt);
	q->op = (uint8_t)op;
}

/* The timing registers as cycles of the master's clock (ESP-IDF's
 * i2c_ll_set_bus_timing): every time is its field + 1, but SCL's high,
 * which is high_period + wait_high_period. */
struct i2c_times {
	uint32_t low, high, hold, sample, start_hold, rstart_setup, stop_setup, stop_hold;
};

static struct i2c_times i2c_times(const struct espi2c *c)
{
	struct i2c_times t;
	t.low = (c->w[I_SCL_LOW / 4] & 0x1FF) + 1;
	t.high = (c->w[I_SCL_HIGH / 4] & 0x1FF) + (c->w[I_SCL_HIGH / 4] >> 9 & 0x7F);
	t.hold = (c->w[I_SDA_HOLD / 4] & 0x1FF) + 1;
	t.sample = (c->w[I_SDA_SAMPLE / 4] & 0x1FF) + 1;
	t.start_hold = (c->w[I_START_HOLD / 4] & 0x1FF) + 1;
	t.rstart_setup = (c->w[I_RSTART_SETUP / 4] & 0x1FF) + 1;
	t.stop_setup = (c->w[I_STOP_SETUP / 4] & 0x1FF) + 1;
	t.stop_hold = (c->w[I_STOP_HOLD / 4] & 0x1FF) + 1;
	if (t.hold >= t.low)
		t.hold = t.low - 1;
	if (t.sample > t.high)
		t.sample = t.high;
	if (!t.high)
		t.high = 1;
	return t;
}

/* The steps of one byte out (with its acknowledge clock) or in (with the
 * master's acknowledge), SCL low before and after. */
static void i2c_byte(struct espi2c *c, int read, int ack)
{
	struct i2c_times t = i2c_times(c);
	c->nbit = 0;
	for (int i = 7; i >= 0; i--) {
		if (!read)
			i2c_push(c, t.hold, c->shift >> i & 1 ? IQ_SDA1 : IQ_SDA0);
		else if (i == 7)
			i2c_push(c, t.hold, IQ_SDA1);
		i2c_push(c, !read || i == 7 ? t.low - t.hold : t.low, IQ_SCL1);
		if (read)
			i2c_push(c, t.sample, IQ_BIT);
		i2c_push(c, read ? t.high - t.sample : t.high, IQ_SCL0);
	}
	i2c_push(c, t.hold, read && !ack ? IQ_SDA0 : IQ_SDA1);
	i2c_push(c, t.low - t.hold, IQ_SCL1);
	i2c_push(c, t.sample, read ? IQ_BYTE : IQ_ACK);
	i2c_push(c, t.high - t.sample, IQ_SCL0);
	i2c_push(c, 0, IQ_NEXT);
}

static void i2c_stop_steps(struct espi2c *c)
{
	struct i2c_times t = i2c_times(c);
	i2c_push(c, t.hold, IQ_SDA0);
	i2c_push(c, t.low - t.hold, IQ_SCL1);
	i2c_push(c, t.stop_setup, IQ_SDA1);
	i2c_push(c, t.stop_hold, IQ_COMPLETE);
}

/* Sample the actual pins, including an external low. A clock stretch
 * delays this rising edge until SCL is released or TO expires. On a
 * transmitted one (never the ACK clock), a low SDA loses arbitration. */
static int i2c_rise(struct cms_periph *p, uint32_t cw)
{
	struct espi2c *c = p->st;
	int scl = c->pin_scl >= 0 ? cms_pin_level(p->s, c->pin_scl) != SIMC_LOW
				  : esp_signal_in(p->s, (unsigned)c->sig_scl, -1, 1);
	if (!scl) {
		uint32_t to = c->w[I_TO / 4];
		if (!c->stretched)
			c->stretched = c->t;
		uint64_t dt = i2c_cycles(p, 1u << (to & 31));
		if (!(to & 32) || c->t - c->stretched < dt) {
			c->qh = (uint8_t)((c->qh + I_QUEUE - 1) % I_QUEUE);
			c->qn++;
			uint64_t step = i2c_cycles(p, 16);
			c->t += step ? step : 1;
			return 0;
		}
		c->raw |= II_TIMEOUT;
	} else if (c->left && (cw >> 11 & 7) == IC_WRITE && c->nbit++ < 8 &&
		   c->sda && !i2c_sda_in(p)) {
		c->raw |= II_ARB_LOST;
	} else {
		c->stretched = 0;
		return 1;
	}
	c->busy = c->qn = c->left = 0;
	c->sda = c->scl = 1;
	c->stretched = 0;
	esp_pins_update(p->s);
	cms_exact(p, 0);
	i2c_line(p);
	return 0;
}

/* The command at c->cmd, or the next byte of it: fills the queue. */
static void i2c_command(struct cms_periph *p)
{
	struct espi2c *c = p->st;
	struct i2c_times t = i2c_times(c);
	while (!c->qn && c->busy) {
		if (c->cmd >= I_CMDS) {
			c->busy = 0;   /* the list ran out without a STOP or an END */
			break;
		}
		uint32_t cw = c->w[I_COMD0 / 4 + c->cmd];
		unsigned op = cw >> 11 & 7;
		if ((op == IC_WRITE || op == IC_READ) && !c->left && !(cw & 0x80000000u))
			c->left = (uint8_t)cw;
		if ((op == IC_WRITE || op == IC_READ) && c->left) {
			if (op == IC_WRITE) {
				if (!c->txn) {   /* nothing to send: the transaction ends */
					c->raw |= II_TXFIFO_UDF;
					c->busy = 0;
					break;
				}
				c->shift = c->tx[c->txh];
				c->txh = (uint8_t)((c->txh + 1) % I_DEPTH);
				c->txn--;
				c->writes++;
			}
			i2c_byte(c, op == IC_READ, c->left == 1 ? (int)(cw >> 10 & 1) : 0);
			break;
		}
		c->w[I_COMD0 / 4 + c->cmd] |= 0x80000000u;   /* command_done */
		c->cmd++;
		if (op == IC_RSTART) {
			if (c->scl && c->sda) {   /* the bus idle: a start */
				i2c_push(c, 0, IQ_SDA0);
				i2c_push(c, t.start_hold, IQ_SCL0);
			} else {   /* a repeated start, from SCL low */
				i2c_push(c, t.hold, IQ_SDA1);
				i2c_push(c, t.low - t.hold, IQ_SCL1);
				i2c_push(c, t.rstart_setup, IQ_SDA0);
				i2c_push(c, t.start_hold, IQ_SCL0);
			}
		} else if (op == IC_STOP) {
			i2c_stop_steps(c);
		} else if (op == IC_END) {
			c->raw |= II_END_DETECT;
			c->busy = 0, c->held = 1;
		} else if (op != IC_WRITE && op != IC_READ) {
			cms_fail(p->s, "%s: command %u has the op code %u; a master's are RSTART 6, WRITE 1, READ "
				 "3, STOP 2 and END 4", p->cfg->name, c->cmd - 1u, op);
			c->busy = 0;
		}
	}
	if (c->qn)
		c->t = cms_now(p->s) + i2c_cycles(p, c->q[c->qh].dt);
	cms_exact(p, c->qn != 0);
	i2c_line(p);
}

static void i2c_step(struct cms_periph *p)
{
	struct espi2c *c = p->st;
	struct i2c_step q = c->q[c->qh];
	c->qh = (uint8_t)((c->qh + 1) % I_QUEUE);
	c->qn--;
	uint32_t cw = c->w[I_COMD0 / 4 + (c->cmd < I_CMDS ? c->cmd : 0)];
	switch (q.op) {
	case IQ_SCL0: c->scl = 0; break;
	case IQ_SCL1: c->scl = 1; break;
	case IQ_SDA0: c->sda = 0; break;
	case IQ_SDA1: c->sda = 1; break;
	case IQ_BIT:
		c->shift = (uint8_t)(c->shift << 1 | i2c_sda_in(p));
		break;
	case IQ_BYTE:
		if (c->rxn < I_DEPTH) {
			c->rx[(c->rxh + c->rxn) % I_DEPTH] = c->shift;
			c->rxn++;
		}
		c->reads++;
		break;
	case IQ_ACK:
		c->resp = (uint8_t)i2c_sda_in(p);
		break;
	case IQ_NEXT:
		c->raw |= II_BYTE_DONE;
		c->left--;
		if ((cw >> 11 & 7) == IC_WRITE && (cw & 0x100) && c->resp != (cw >> 9 & 1)) {
			/* not the acknowledge it expects: NACK, and a stop */
			c->raw |= II_NACK;
			c->nacks++;
			c->left = 0;
			c->cmd = I_CMDS;
			c->qn = 0;
			i2c_stop_steps(c);
		} else if (!c->left) {
			c->w[I_COMD0 / 4 + c->cmd] |= 0x80000000u;
			c->cmd++;
		}
		break;
	default:   /* IQ_COMPLETE */
		c->raw |= II_TRANS_COMPLETE;
		c->busy = 0;
		break;
	}
	esp_pins_update(p->s);
	if (q.op == IQ_SCL1 && !i2c_rise(p, cw))
		return;
	if (c->qn)
		c->t += i2c_cycles(p, c->q[c->qh].dt);
	else
		i2c_command(p);
	i2c_line(p);
}

static uint64_t i2c_next(struct cms_periph *p)
{
	struct espi2c *c = p->st;
	return c->qn ? c->t : UINT64_MAX;
}

static void i2c_advance(struct cms_periph *p, uint64_t at)
{
	struct espi2c *c = p->st;
	while (c->qn && c->t <= at)
		i2c_step(p);
}

static int i2c_init(struct cms_periph *p)
{
	struct espi2c *c = p->st;
	uint32_t irq = cms_param(p, "irq", 29), scl = cms_param(p, "scl", 53), sda = cms_param(p, "sda", 54);
	if (irq >= CM_MAX_IRQS || scl >= ESP_SIGNALS || sda >= ESP_SIGNALS || !cms_param(p, "hz", 40000000)) {
		error_plain("espi2c %s: irq is below %d, scl and sda signals below %d, hz its clock",
			    p->cfg->name, CM_MAX_IRQS, ESP_SIGNALS);
		return -1;
	}
	c->irq = (int)irq, c->sig_scl = (int)scl, c->sig_sda = (int)sda;
	uint32_t pins = cms_param(p, "pins", 0);   /* its own pins (§15.5): (1 + SCL) << 8 | (1 + SDA) */
	c->pin_scl = (int)(pins >> 8 & 0xFF) - 1;
	c->pin_sda = (int)(pins & 0xFF) - 1;
	return 0;
}

int cms_esp_i2c_pin(struct cms *s, int pin, int *line)
{
	for (int n = 0;; n++) {
		struct cms_periph *p = cms_find_periph(s, "espi2c", n);
		if (!p)
			return 0;
		struct espi2c *c = p->st;
		if (c->pin_scl == pin || c->pin_sda == pin) {
			*line = c->pin_scl == pin ? c->scl : c->sda;
			return 1;
		}
	}
}

static void i2c_reset(struct cms_periph *p)
{
	struct espi2c *c = p->st;
	int irq = c->irq, scl = c->sig_scl, sda = c->sig_sda, pscl = c->pin_scl, psda = c->pin_sda;
	uint32_t writes = c->writes, reads = c->reads, nacks = c->nacks;
	memset(c, 0, sizeof *c);
	c->irq = irq, c->sig_scl = scl, c->sig_sda = sda, c->pin_scl = pscl, c->pin_sda = psda;
	c->writes = writes, c->reads = reads, c->nacks = nacks;
	c->w[I_CTR / 4] = 0x20B;
	c->w[I_FIFO_CONF / 4] = 0x408B;
	c->w[I_SR / 4] = 0xC000;
	c->w[I_CLK_CONF / 4] = 0x200000;
	c->scl = c->sda = 1;
	cms_exact(p, 0);
	i2c_line(p);
}

static int i2c_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct espi2c *c = p->st;
	if (!word(off, size) || off / 4 >= I_WORDS)
		return -1;
	switch (off) {
	case I_SR:
		*v = c->resp | (uint32_t)(c->busy || c->held) << 4 | (uint32_t)c->rxn << 8 | (uint32_t)c->txn << 18;
		break;
	case I_DATA:
		*v = 0;
		if (c->rxn) {
			*v = c->rx[c->rxh];
			c->rxh = (uint8_t)((c->rxh + 1) % I_DEPTH);
			c->rxn--;
		}
		break;
	case I_INT_RAW: *v = c->raw; break;
	case I_INT_ST: *v = c->raw & c->w[I_INT_ENA / 4]; break;
	case I_INT_CLR: *v = 0; break;
	case I_DATE: *v = 0x20070201; break;
	default: *v = c->w[off / 4]; break;
	}
	return 0;
}

static int i2c_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct espi2c *c = p->st;
	if (!word(off, size) || off / 4 >= I_WORDS)
		return -1;
	switch (off) {
	case I_CTR:
		c->w[off / 4] = v & ~0xC20u;   /* trans_start, fsm_rst, conf_upgate: strobes */
		if (v & 1u << 10) {   /* fsm_rst: the master lets the bus go */
			c->busy = c->held = 0, c->qn = 0, c->left = 0;
			c->stretched = 0;
			c->scl = c->sda = 1;
			cms_exact(p, 0);
			esp_pins_update(p->s);
		}
		if ((v & 1u << 5) && !c->busy) {
			if (!(v & 1u << 4) && c->pin_sda < 0) {   /* the LP master has no ms_mode (§15.5) */
				cms_fail(p->s, "%s: trans_start with ms_mode 0: the model is the master only",
					 p->cfg->name);
				break;
			}
			for (int k = 0; k < I_CMDS; k++)
				c->w[I_COMD0 / 4 + k] &= 0x3FFF;
			c->busy = 1, c->held = 0, c->cmd = 0, c->left = 0;
			i2c_command(p);
		}
		break;
	case I_DATA:
		if (c->txn < I_DEPTH) {
			c->tx[(c->txh + c->txn) % I_DEPTH] = (uint8_t)v;
			c->txn++;
		}
		break;
	case I_FIFO_CONF:
		c->w[off / 4] = v;
		if (v & 1u << 12)
			c->rxn = 0;
		if (v & 1u << 13)
			c->txn = 0;
		break;
	case I_INT_CLR: c->raw &= ~v; break;
	case I_SR: case I_INT_RAW: case I_INT_ST: case I_DATE: break;
	default: c->w[off / 4] = v; break;
	}
	i2c_line(p);
	return 0;
}

static void i2c_report(struct cms_periph *p, FILE *out)
{
	struct espi2c *c = p->st;
	if (!c->writes && !c->reads)
		return;
	fprintf(out, "%-9s master: %" PRIu32 " byte%s written, %" PRIu32 " read, %" PRIu32 " not acknowledged\n",
		p->cfg->name, c->writes, c->writes == 1 ? "" : "s", c->reads, c->nacks);
}

const struct cms_periph_ops cms_espi2c_ops = {
	.kind = "espi2c", .state = sizeof(struct espi2c), .init = i2c_init, .reset = i2c_reset,
	.read = i2c_read, .write = i2c_write, .next = i2c_next, .advance = i2c_advance, .report = i2c_report,
};

/* A signal the GPIO matrix routes to a pin: a UART's TXD, the I2C master's
 * SCL and SDA. 1 when a model drives it. */
static int esp_signal_out(struct cms *s, unsigned sig, int *out, int *oe)
{
	for (int n = 0;; n++) {
		struct cms_periph *p = cms_find_periph(s, "espuart", n);
		if (!p)
			break;
		struct espuart *u = p->st;
		if ((unsigned)u->signal == sig) {
			*out = u->line, *oe = 1;
			return 1;
		}
	}
	struct cms_periph *p = cms_find_periph(s, "espi2c", 0);
	if (p) {
		struct espi2c *c = p->st;
		if ((unsigned)c->sig_scl == sig || (unsigned)c->sig_sda == sig) {
			*out = (unsigned)c->sig_scl == sig ? c->scl : c->sda, *oe = 1;
			return 1;
		}
	}
	*out = 0, *oe = 0;
	return 0;
}

/* ---- systimer (§7) --------------------------------------------------------------------------- */

enum {
	T_CONF = 0x00, T_UNIT0_OP = 0x04, T_UNIT0_LOAD_HI = 0x0C, T_TARGET0_HI = 0x1C, T_TARGET0_CONF = 0x34,
	T_UNIT0_VALUE_HI = 0x40, T_COMP0_LOAD = 0x50, T_UNIT0_LOAD = 0x5C, T_INT_ENA = 0x64,
	T_INT_RAW = 0x68, T_INT_CLR = 0x6C, T_INT_ST = 0x70, T_DATE = 0xFC,
	T_UNITS = 2, T_TARGETS = 3,
};
#define T_MASK52 UINT64_C(0xFFFFFFFFFFFFF)

struct systimer {
	uint32_t conf, ena, raw;
	uint64_t base[T_UNITS], t0[T_UNITS];   /* a unit's count at time t0 */
	uint64_t load[T_UNITS], latched[T_UNITS];
	uint64_t target[T_TARGETS];            /* TARGETn_HI/LO as written */
	uint32_t tconf[T_TARGETS];
	uint64_t alarm[T_TARGETS];             /* the count the comparator waits for */
	uint8_t armed[T_TARGETS];
	int irq;
	uint32_t fired;
};

static int st_running(const struct systimer *t, int u)
{
	return (t->conf >> (30 - u) & 1) != 0;
}

static uint64_t st_count(struct cms_periph *p, int u, uint64_t now)
{
	struct systimer *t = p->st;
	if (!st_running(t, u))
		return t->base[u];
	return (t->base[u] + simc_muldiv(now - t->t0[u], cms_param(p, "hz", 16000000), cms_clock(p->s))) &
	       T_MASK52;
}

/* When comparator k fires (UINT64_MAX: never as things are). */
static uint64_t st_due(struct cms_periph *p, int k)
{
	struct systimer *t = p->st;
	int u = (int)(t->tconf[k] >> 31);
	if (!t->armed[k] || !(t->conf >> (24 - k) & 1) || !st_running(t, u))
		return UINT64_MAX;
	uint64_t ahead = (t->alarm[k] - t->base[u]) & T_MASK52;
	if (ahead >= (T_MASK52 >> 1))
		return 0;   /* already passed: at once */
	uint64_t hz = cms_param(p, "hz", 16000000), clk = cms_clock(p->s);
	uint64_t cyc = simc_muldiv(ahead, clk, hz);
	if (simc_muldiv(cyc, hz, clk) < ahead)
		cyc++;   /* the first cycle at which the count has reached it */
	return t->t0[u] + cyc;
}

static void st_line(struct cms_periph *p)
{
	struct systimer *t = p->st;
	for (int k = 0; k < T_TARGETS; k++)
		cms_irq_level(p->s, t->irq + k, (t->raw & t->ena) >> k & 1);
}

/* Moves a unit's base to now, so that its settings can change. */
static void st_rebase(struct cms_periph *p, int u, uint64_t now)
{
	struct systimer *t = p->st;
	t->base[u] = st_count(p, u, now);
	t->t0[u] = now;
}

static void st_advance(struct cms_periph *p, uint64_t at)
{
	struct systimer *t = p->st;
	for (int k = 0; k < T_TARGETS; k++) {
		for (;;) {
			uint64_t due = st_due(p, k);
			if (due > at)
				break;
			t->raw |= 1u << k;
			t->fired++;
			if (t->tconf[k] & 1u << 30) {   /* period mode: again a period on */
				uint32_t period = t->tconf[k] & 0x3FFFFFF;
				if (!period) {
					t->armed[k] = 0;
					break;
				}
				t->alarm[k] = (t->alarm[k] + period) & T_MASK52;
			} else {
				t->armed[k] = 0;
			}
		}
	}
	st_line(p);
}

static uint64_t st_next(struct cms_periph *p)
{
	uint64_t n = UINT64_MAX;
	for (int k = 0; k < T_TARGETS; k++) {
		uint64_t d = st_due(p, k);
		if (d < n)
			n = d;
	}
	return n;
}

static int st_init(struct cms_periph *p)
{
	struct systimer *t = p->st;
	uint32_t irq = cms_param(p, "irq", 37);
	if (irq + T_TARGETS > CM_MAX_IRQS || !cms_param(p, "hz", 16000000)) {
		error_plain("systimer %s: its three interrupts from irq are below %d, hz its count's clock",
			    p->cfg->name, CM_MAX_IRQS);
		return -1;
	}
	t->irq = (int)irq;
	return 0;
}

static void st_reset(struct cms_periph *p)
{
	struct systimer *t = p->st;
	int irq = t->irq;
	uint32_t fired = t->fired;
	memset(t, 0, sizeof *t);
	t->irq = irq, t->fired = fired;
	t->conf = 0x46000000;   /* unit 0 counts from reset */
	t->t0[0] = t->t0[1] = cms_now(p->s);
	st_line(p);
}

static int st_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct systimer *t = p->st;
	if (!word(off, size))
		return -1;
	*v = 0;
	if (off == T_CONF)
		*v = t->conf;
	else if (off == T_UNIT0_OP || off == T_UNIT0_OP + 4)
		*v = 1u << 29;   /* the snapshot is there at once */
	else if (off >= T_UNIT0_LOAD_HI && off < T_UNIT0_LOAD_HI + 16) {
		uint64_t x = t->load[(off - T_UNIT0_LOAD_HI) / 8];
		*v = (off - T_UNIT0_LOAD_HI) & 4 ? (uint32_t)x : (uint32_t)(x >> 32);
	} else if (off >= T_TARGET0_HI && off < T_TARGET0_HI + 24) {
		uint64_t x = t->target[(off - T_TARGET0_HI) / 8];
		*v = (off - T_TARGET0_HI) & 4 ? (uint32_t)x : (uint32_t)(x >> 32);
	} else if (off >= T_TARGET0_CONF && off < T_TARGET0_CONF + 12)
		*v = t->tconf[(off - T_TARGET0_CONF) / 4];
	else if (off >= T_UNIT0_VALUE_HI && off < T_UNIT0_VALUE_HI + 16) {
		uint64_t x = t->latched[(off - T_UNIT0_VALUE_HI) / 8];
		*v = (off - T_UNIT0_VALUE_HI) & 4 ? (uint32_t)x : (uint32_t)(x >> 32);
	} else if (off == T_INT_ENA)
		*v = t->ena;
	else if (off == T_INT_RAW)
		*v = t->raw;
	else if (off == T_INT_ST)
		*v = t->raw & t->ena;
	else if (off == T_DATE)
		*v = 0x02006171;
	else if (off > T_INT_ST)
		return -1;
	return 0;
}

static int st_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct systimer *t = p->st;
	uint64_t now = cms_now(p->s);
	if (!word(off, size))
		return -1;
	st_advance(p, now);
	if (off == T_CONF) {
		/* a unit that starts or stops counts from where it is; one that goes
		 * on keeps its phase */
		for (int u = 0; u < T_UNITS; u++)
			if ((t->conf ^ v) >> (30 - u) & 1)
				st_rebase(p, u, now);
		t->conf = v;
	} else if (off == T_UNIT0_OP || off == T_UNIT0_OP + 4) {
		if (v & 1u << 30)
			t->latched[(off - T_UNIT0_OP) / 4] = st_count(p, (int)((off - T_UNIT0_OP) / 4), now);
	} else if (off >= T_UNIT0_LOAD_HI && off < T_UNIT0_LOAD_HI + 16) {
		uint64_t *x = &t->load[(off - T_UNIT0_LOAD_HI) / 8];
		*x = (off - T_UNIT0_LOAD_HI) & 4 ? (*x & ~UINT64_C(0xFFFFFFFF)) | v
			: (*x & 0xFFFFFFFFu) | (uint64_t)(v & 0xFFFFF) << 32;
	} else if (off >= T_TARGET0_HI && off < T_TARGET0_HI + 24) {
		uint64_t *x = &t->target[(off - T_TARGET0_HI) / 8];
		*x = (off - T_TARGET0_HI) & 4 ? (*x & ~UINT64_C(0xFFFFFFFF)) | v
			: (*x & 0xFFFFFFFFu) | (uint64_t)(v & 0xFFFFF) << 32;
	} else if (off >= T_TARGET0_CONF && off < T_TARGET0_CONF + 12) {
		t->tconf[(off - T_TARGET0_CONF) / 4] = v & 0xC3FFFFFFu;
	} else if (off >= T_COMP0_LOAD && off < T_COMP0_LOAD + 12) {
		int k = (int)((off - T_COMP0_LOAD) / 4), u = (int)(t->tconf[k] >> 31);
		if (v & 1) {   /* the comparator takes its target, or a period from now */
			t->alarm[k] = t->tconf[k] & 1u << 30
				? (st_count(p, u, now) + (t->tconf[k] & 0x3FFFFFF)) & T_MASK52 : t->target[k];
			t->armed[k] = 1;
		}
	} else if (off == T_UNIT0_LOAD || off == T_UNIT0_LOAD + 4) {
		int u = (int)((off - T_UNIT0_LOAD) / 4);
		if (v & 1) {
			t->base[u] = t->load[u] & T_MASK52;
			t->t0[u] = now;
		}
	} else if (off == T_INT_ENA) {
		t->ena = v & 7;
	} else if (off == T_INT_CLR) {
		t->raw &= ~v;
	} else if (off != T_INT_RAW && off != T_INT_ST && off != T_DATE &&
		   !(off >= T_UNIT0_VALUE_HI && off < T_UNIT0_VALUE_HI + 16)) {
		return -1;
	}
	st_advance(p, now);
	return 0;
}

static void st_report(struct cms_periph *p, FILE *out)
{
	struct systimer *t = p->st;
	if (!t->fired && !t->armed[0] && !t->armed[1] && !t->armed[2])
		return;
	fprintf(out, "%-9s unit 0 at %" PRIu64 ", %" PRIu32 " alarm%s\n", p->cfg->name,
		st_count(p, 0, cms_now(p->s)), t->fired, t->fired == 1 ? "" : "s");
}

const struct cms_periph_ops cms_systimer_ops = {
	.kind = "systimer", .state = sizeof(struct systimer), .init = st_init, .reset = st_reset,
	.read = st_read, .write = st_write, .next = st_next, .advance = st_advance, .report = st_report,
};

/* ---- usbjtag: the USB-Serial-JTAG's serial port (§8) ------------------------------------------ */

enum {
	J_EP1 = 0x00, J_EP1_CONF = 0x04, J_INT_RAW = 0x08, J_INT_ST = 0x0C, J_INT_ENA = 0x10,
	J_INT_CLR = 0x14, J_FRAM_NUM = 0x24, J_WORDS = 64, J_PACKET = 64, J_LOG = 65536, J_RX = 256,
	JI_SOF = 1 << 1, JI_OUT_RECV = 1 << 2, JI_IN_EMPTY = 1 << 3,
};

struct usbjtag {
	uint32_t w[J_WORDS];
	uint32_t raw;
	uint8_t in[J_PACKET];     /* written, not yet sent to the host */
	uint32_t nin;
	uint8_t log[J_LOG];       /* what the host got, and when it was written */
	uint64_t times[J_LOG];
	uint64_t pend[J_PACKET];
	uint32_t nlog, sent;
	uint8_t rx[J_RX];
	uint32_t rxh, rxn, received;
	int irq;
	/* the host across a sleep that resets (§8.1): with the parameters
	 * attach and open, the device leaves the bus while core 0 is powered
	 * down; after the wake the host sends its first SOF at attach_at and
	 * has its port open at open_at */
	uint8_t hosted, gone, waiting;   /* the model on; off the bus; a flushed packet waits */
	uint64_t attach_at, open_at, frame, sof_mark;
	uint32_t lost;
};

static void uj_line(struct cms_periph *p)
{
	struct usbjtag *j = p->st;
	cms_irq_level(p->s, j->irq, (j->raw & j->w[J_INT_ENA / 4]) != 0);
}

/* The host's frames (a full-speed SOF every millisecond) since it came on
 * the bus: at power-on it is there from time 0. */
static int uj_on_bus(struct cms_periph *p, uint64_t t)
{
	struct usbjtag *j = p->st;
	return !j->gone || t >= j->attach_at;
}

static uint64_t uj_frames(struct cms_periph *p, uint64_t t)
{
	struct usbjtag *j = p->st;
	uint64_t base = j->gone ? j->attach_at : 0;
	return t >= base ? simc_muldiv(t - base, 1000, cms_clock(p->s)) : 0;
}

/* The packet goes to the host when it is on the bus and asks, at time t:
 * into its log when its port is open, else lost (no one reads it). */
static void uj_take(struct cms_periph *p, uint64_t t)
{
	struct usbjtag *j = p->st;
	int open = !j->gone || t >= j->open_at;
	for (uint32_t k = 0; k < j->nin; k++) {
		if (!open) {
			j->lost++;
			continue;
		}
		if (j->nlog < J_LOG) {
			j->log[j->nlog] = j->in[k];
			j->times[j->nlog] = j->pend[k];
		}
		j->nlog++;
		j->sent++;
	}
	j->nin = 0;
	j->waiting = 0;
	j->raw |= JI_IN_EMPTY;
	uj_line(p);
}

/* A packet flushed while the device was off the bus is taken when the
 * host comes (its first IN token, before its port opens). */
static void uj_catch_up(struct cms_periph *p)
{
	struct usbjtag *j = p->st;
	if (j->waiting && uj_on_bus(p, cms_now(p->s)))
		uj_take(p, j->attach_at);
}

static void uj_flush(struct cms_periph *p)
{
	struct usbjtag *j = p->st;
	if (uj_on_bus(p, cms_now(p->s)))
		uj_take(p, cms_now(p->s));
	else
		j->waiting = 1;   /* the FIFO holds it: no room until the host takes it */
}

static int uj_init(struct cms_periph *p)
{
	struct usbjtag *j = p->st;
	uint32_t irq = cms_param(p, "irq", 26);
	if (irq >= CM_MAX_IRQS) {
		error_plain("usbjtag %s: irq is below %d", p->cfg->name, CM_MAX_IRQS);
		return -1;
	}
	j->irq = (int)irq;
	j->hosted = cms_param(p, "attach", UINT32_MAX) != UINT32_MAX;
	return 0;
}

static void uj_reset(struct cms_periph *p)
{
	struct usbjtag *j = p->st;
	memset(j->w, 0, sizeof j->w);
	j->w[0x18 / 4] = 0x4200;   /* CONF0: the pads on, D+ pulled up */
	j->raw = JI_IN_EMPTY;
	j->lost += j->nin;   /* what the FIFO held is gone with its power */
	j->nin = 0, j->rxh = j->rxn = 0;
	j->waiting = 0;
	j->sof_mark = uj_frames(p, cms_now(p->s));
	uj_line(p);
}

static void uj_power(struct cms_periph *p, int up)
{
	struct usbjtag *j = p->st;
	if (!j->hosted)
		return;
	if (!up) {
		j->gone = 1;   /* the pads unpowered: the host sees the device go */
		j->attach_at = j->open_at = UINT64_MAX;
		cms_trace_event(p->s, 0, cms_now(p->s), "%s: off the bus", p->cfg->name);
		return;
	}
	uint64_t clk = cms_clock(p->s), now = cms_now(p->s);
	j->attach_at = now + simc_muldiv(cms_param(p, "attach", 0), clk, 1000000);
	j->open_at = j->attach_at + simc_muldiv(cms_param(p, "open", 0), clk, 1000000);
	j->sof_mark = 0;
	cms_trace_event(p->s, 0, now, "%s: back on the bus; the host's first SOF at %" PRIu64 ", its port "
			"open at %" PRIu64, p->cfg->name, j->attach_at, j->open_at);
}

static int uj_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct usbjtag *j = p->st;
	if (!word(off, size) || off / 4 >= J_WORDS)
		return -1;
	uint64_t now = cms_now(p->s);
	uj_catch_up(p);
	if (uj_on_bus(p, now)) {
		j->frame = uj_frames(p, now);
		if (j->frame > j->sof_mark)
			j->raw |= JI_SOF;   /* read, not raised as an interrupt (§8.1) */
	}
	switch (off) {
	case J_EP1:
		*v = 0;
		if (j->rxn) {
			*v = j->rx[j->rxh];
			j->rxh = (j->rxh + 1) % J_RX;
			j->rxn--;
		}
		break;
	case J_EP1_CONF: *v = (j->nin < J_PACKET && !j->waiting ? 2u : 0) | (j->rxn ? 4u : 0); break;
	case J_INT_RAW: *v = j->raw; break;
	case J_INT_ST: *v = j->raw & j->w[J_INT_ENA / 4]; break;
	case J_INT_CLR: *v = 0; break;
	case J_FRAM_NUM: *v = (uint32_t)(j->frame & 0x7FF); break;
	default: *v = j->w[off / 4]; break;
	}
	return 0;
}

static int uj_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct usbjtag *j = p->st;
	if (!word(off, size) || off / 4 >= J_WORDS)
		return -1;
	uj_catch_up(p);
	switch (off) {
	case J_EP1:
		if (j->nin < J_PACKET && !j->waiting) {   /* a byte written to a full packet is lost */
			j->pend[j->nin] = cms_now(p->s);
			j->in[j->nin++] = (uint8_t)v;
		}
		if (j->nin == J_PACKET && !j->waiting)
			uj_flush(p);   /* a full packet goes by itself */
		break;
	case J_EP1_CONF:
		if ((v & 1) && !j->waiting)
			uj_flush(p);
		break;
	case J_INT_CLR:
		j->raw &= ~v;
		if (v & JI_SOF)
			j->sof_mark = uj_on_bus(p, cms_now(p->s)) ? uj_frames(p, cms_now(p->s)) : 0;
		break;
	case J_INT_RAW: case J_INT_ST: case J_FRAM_NUM: break;
	default: j->w[off / 4] = v; break;
	}
	uj_line(p);
	return 0;
}

static void uj_report(struct cms_periph *p, FILE *out)
{
	struct usbjtag *j = p->st;
	if (!j->sent && !j->received && !j->nin && !j->lost)
		return;
	fprintf(out, "%-9s tx ", p->cfg->name);
	simc_put_string(out, j->log, j->nlog < J_LOG ? j->nlog : J_LOG);
	fprintf(out, " (%" PRIu32 " byte%s", j->sent, j->sent == 1 ? "" : "s");
	if (j->sent > J_LOG)
		fprintf(out, ", the first %d kept", J_LOG);
	if (j->nin)
		fprintf(out, ", %" PRIu32 " written and not %s", j->nin, j->waiting ? "taken by the host"
			: "flushed");
	if (j->lost)
		fprintf(out, ", %" PRIu32 " lost: the host's port closed or the part asleep", j->lost);
	fprintf(out, "), rx %" PRIu32 " byte%s\n", j->received, j->received == 1 ? "" : "s");
}

const struct cms_periph_ops cms_usbjtag_ops = {
	.kind = "usbjtag", .state = sizeof(struct usbjtag), .init = uj_init, .reset = uj_reset,
	.read = uj_read, .write = uj_write, .report = uj_report, .power = uj_power,
};

uint32_t cms_console_bytes(struct cms *s, const uint8_t **bytes, const uint64_t **times)
{
	struct cms_periph *p = cms_find_periph(s, "usbjtag", 0);
	if (!p)
		return 0;
	struct usbjtag *j = p->st;
	*bytes = j->log;
	*times = j->times;
	return j->nlog < J_LOG ? j->nlog : J_LOG;
}

/* ---- the script's statements for the USB-Serial-JTAG (§8) --------------------------------------- */

static struct cms_periph *uj_of(struct cms *s, span stmt)
{
	struct cms_periph *p = cms_find_periph(s, "usbjtag", 0);
	if (!p)
		error_at(stmt, "the %s has no USB-Serial-JTAG port", s->m.name);
	return p;
}

/* at TIME: usbjtag "TEXT": the host sends the bytes, 1 to 16 of them. */
int cms_esp_at(struct cms *s, struct simc_script *sc, struct simc_line *l, uint32_t a, uint32_t b,
	       span stmt, struct simc_ev *m)
{
	uint32_t c, e;
	uint8_t *bytes = NULL;
	if (!simc_tok_is(l, a, b, "usbjtag"))
		return 0;
	if (!uj_of(s, stmt))
		return -1;
	int n = simc_token(l, 1, &c, &e) ? simc_unquote(sc->a, l, c, e, &bytes) : -1;
	if (n < 1 || n > (int)sizeof m->val) {
		error_at(stmt, "at TIME: usbjtag \"TEXT\" (1 to %d bytes the host sends; escapes as expect "
			 "uart's)", (int)sizeof m->val);
		return -1;
	}
	m->ext = CMS_EV_USBJTAG;
	m->n = (uint8_t)n;
	memcpy(m->val, bytes, (size_t)n);
	return 1;
}

void cms_esp_event(struct cms *s, const struct simc_ev *e)
{
	struct cms_periph *p = cms_find_periph(s, "usbjtag", 0);
	struct usbjtag *j = p->st;
	for (uint32_t k = 0; k < e->n; k++) {
		if (j->rxn < J_RX) {
			j->rx[(j->rxh + j->rxn) % J_RX] = e->val[k];
			j->rxn++;
		}
		j->received++;
	}
	j->raw |= JI_OUT_RECV;
	uj_line(p);
	cms_trace_event(s, 0, e->t, "usbjtag: %u byte%s from the host (script)", e->n, e->n == 1 ? "" : "s");
}

/* expect usbjtag "TEXT": the bytes the host got are exactly TEXT. */
int cms_esp_expect(struct cms *s, struct simc_script *sc, struct simc_line *l, uint32_t a, uint32_t b,
		   span stmt)
{
	uint32_t c, e;
	uint8_t *bytes = NULL;
	if (!simc_tok_is(l, a, b, "usbjtag"))
		return 0;
	if (!uj_of(s, stmt))
		return -1;
	int n = simc_token(l, 1, &c, &e) ? simc_unquote(sc->a, l, c, e, &bytes) : -1;
	if (n < 0) {
		error_at(stmt, "expect usbjtag \"TEXT\": a quoted string (escapes as expect uart's)");
		return -1;
	}
	struct simc_expect *x = simc_new_expect(sc, stmt, SIMC_X_EXT);
	if (!x)
		return -1;
	x->ext = CMS_X_USBJTAG;
	x->bytes = bytes;
	x->nbytes = (uint32_t)n;
	return 1;
}

void cms_esp_check(struct cms *s, const struct simc_expect *x)
{
	const uint8_t *b = NULL;
	const uint64_t *t = NULL;
	uint32_t n = cms_console_bytes(s, &b, &t);
	if (n != x->nbytes || (n && memcmp(b, x->bytes, n) != 0))
		error_at(x->sp, "expectation failed: usbjtag sent %" PRIu32 " byte%s to the host", n,
			 n == 1 ? "" : "s");
}
