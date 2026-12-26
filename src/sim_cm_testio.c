/* sim_cm_testio.c: the test machine's I/O block (docs/sim_cm.md §8.1),
 * the first model on the Cortex-M simulator's peripheral interface: an
 * output register and an output enable per pin, the pins' levels, and
 * rising edges latched into a level-sensitive interrupt line. No part has
 * it; the RP2040's models (Phase 2 task 24) plug in the same way and are
 * listed in cms_periph_kinds[] below. */

#include "sim_cm.h"
#include "sim_rv32.h"

#include <inttypes.h>
#include <string.h>

enum { IO_OUT = 0x00, IO_OE = 0x04, IO_IN = 0x08, IO_EDGE = 0x0C, IO_IRQEN = 0x10 };

struct testio {
	uint32_t out, oe, edge, irqen;
	int irq;                  /* its interrupt line, or -1 */
	uint64_t edges;           /* rising edges seen, for the report */
};

static int npins(const struct cms_periph *p)
{
	(void)p;
	return 32;
}

static int testio_init(struct cms_periph *p)
{
	struct testio *t = p->st;
	uint32_t irq = cms_param(p, "irq", 0xFFFFFFFFu);
	for (int k = 0; k < p->cfg->nparams; k++)
		if (strcmp(p->cfg->params[k].key, "irq")) {
			error_plain("testio %s: unknown parameter '%s' (irq N)", p->cfg->name,
				    p->cfg->params[k].key);
			return -1;
		}
	if (irq != 0xFFFFFFFFu && irq >= CM_MAX_IRQS) {
		error_plain("testio %s: irq %" PRIu32 " is not an interrupt (below CM_MAX_IRQS = %d)",
			    p->cfg->name, irq, CM_MAX_IRQS);
		return -1;
	}
	t->irq = irq == 0xFFFFFFFFu ? -1 : (int)irq;
	return 0;
}

static void drive(struct cms_periph *p)
{
	struct testio *t = p->st;
	for (int k = 0; k < npins(p); k++)
		cms_pin_drive(p->s, k, (t->oe >> k) & 1 ? (int)((t->out >> k) & 1) : SIMC_Z);
}

static void line(struct cms_periph *p)
{
	struct testio *t = p->st;
	if (t->irq >= 0)
		cms_irq_level(p->s, t->irq, (t->edge & t->irqen) != 0);
}

static void testio_reset(struct cms_periph *p)
{
	struct testio *t = p->st;
	t->out = t->oe = t->edge = t->irqen = 0;
	drive(p);
	line(p);
}

static int testio_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct testio *t = p->st;
	if (size != 4 || (off & 3))
		return -1;
	switch (off) {
	case IO_OUT: *v = t->out; return 0;
	case IO_OE: *v = t->oe; return 0;
	case IO_IN: {
		uint32_t x = 0;
		for (int k = 0; k < npins(p); k++)
			x |= (uint32_t)cms_pin_logic(p->s, k) << k;
		*v = x;
		return 0;
	}
	case IO_EDGE: *v = t->edge; return 0;
	case IO_IRQEN: *v = t->irqen; return 0;
	default: return -1;
	}
}

static int testio_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct testio *t = p->st;
	if (size != 4 || (off & 3))
		return -1;
	switch (off) {
	case IO_OUT: t->out = v; drive(p); return 0;
	case IO_OE: t->oe = v; drive(p); return 0;
	case IO_IN: return 0;
	case IO_EDGE: t->edge &= ~v; line(p); return 0;
	case IO_IRQEN: t->irqen = v; line(p); return 0;
	default: return -1;
	}
}

static void testio_pin(struct cms_periph *p, int pin, int level, uint64_t when)
{
	struct testio *t = p->st;
	(void)when;
	if (level && pin < 32) {
		t->edge |= 1u << pin;
		t->edges++;
		line(p);
	}
}

static const char *testio_reg(struct cms_periph *p, uint32_t off)
{
	(void)p;
	switch (off) {
	case IO_OUT: return "OUT";
	case IO_OE: return "OE";
	case IO_IN: return "IN";
	case IO_EDGE: return "EDGE";
	case IO_IRQEN: return "IRQEN";
	default: return NULL;
	}
}

static const struct cms_periph_ops testio_ops = {
	.kind = "testio",
	.state = sizeof(struct testio),
	.init = testio_init,
	.reset = testio_reset,
	.read = testio_read,
	.write = testio_write,
	.pin_changed = testio_pin,
	.reg_name = testio_reg,
};

const struct cms_periph_ops *const cms_periph_kinds[] = {
	&testio_ops,
	&cms_resets_ops,
	&cms_nrfpower_ops,
	&cms_nrfnvmc_ops,
	&cms_nrftimer_ops,
	&cms_nrfuart_ops,
	&cms_nrfgpio_ops,
	&cms_nrfgpiote_ops,
	&cms_nrftwim_ops,
	&cms_xosc_ops,
	&cms_pll_ops,
	&cms_watchdog_ops,
	&cms_psm_ops,
	&cms_clocks_ops,
	&cms_timer_ops,
	&cms_ticks_ops,
	&cms_pads_ops,
	&cms_sio_ops,
	&cms_pl011_ops,
	&cms_dwi2c_ops,
	&cms_iobank_ops,
	&cms_pio_ops,
	&cms_ssi_ops,
	&cms_qspipads_ops,
	&cms_dma_ops,
	&cms_sha256_ops,
	&cms_trng_ops,
	&cms_intmatrix_ops,
	&cms_plicmx_ops,
	&cms_espsys_ops,
	&cms_espgpio_ops,
	&cms_espiomux_ops,
	&cms_espuart_ops,
	&cms_espi2c_ops,
	&cms_systimer_ops,
	&cms_usbjtag_ops,
	&cms_espregs_ops,
	&cms_espradio_ops,
	&cms_esprtc_ops,
	&cms_esptimg_ops,
	&cms_c6pmu_ops,
	&cms_lpclkrst_ops,
	&cms_lptimer_ops,
	&cms_lpperi_ops,
	&cms_lpio_ops,
	&cms_espsha_ops,
	&cms_espaes_ops,
	&cms_netdev_ops,
	&cms_absent_ops,
	NULL,
};
