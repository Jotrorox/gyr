/* sim_rv32_irq.c: the ESP32-C3's interrupt matrix, a peripheral model of
 * the RV32 simulator — 62 peripheral interrupt sources mapped to the 31
 * CPU interrupt lines, each line with an enable, a type (level or edge), a
 * priority, and the threshold under which a line is masked. The
 * specification is docs/sim_rv32.md §6.2; the registers are those of
 * ESP-IDF's soc/interrupt_core0_reg.h. */

#include "sim_cm_impl.h"

#include <string.h>

#define C3_SOURCES 62
#define C3_LINES 32

/* register offsets */
#define R_MAP 0x000               /* one per source: the CPU line, 5 bits (0: none) */
#define R_STATUS0 0x0F8
#define R_STATUS1 0x0FC
#define R_CLOCK_GATE 0x100
#define R_ENABLE 0x104
#define R_TYPE 0x108              /* 1: edge */
#define R_CLEAR 0x10C
#define R_EIP 0x110
#define R_PRI 0x114               /* one per line: 4 bits */
#define R_THRESH 0x194
#define R_DATE 0x7FC

struct intmatrix {
	uint8_t map[C3_SOURCES];
	uint8_t pri[C3_LINES];
	uint32_t enable, type, clear, thresh, gate;
	uint32_t latch;           /* edge lines: a rising edge seen and not cleared */
	uint32_t level;           /* each line's sources ORed, as last seen */
	uint64_t src;             /* the sources level was made from */
	uint8_t fresh;            /* level is src's under the map as it is */
};

/* Each CPU line's request for these sources; an edge line latches a rise. */
static uint32_t lines_of(struct intmatrix *m, uint64_t src)
{
	if (!m->fresh || src != m->src) {
		uint32_t now = 0;
		for (int k = 0; k < C3_SOURCES; k++)
			if (src >> k & 1)
				now |= 1u << m->map[k];
		now &= ~1u;   /* line 0 is no line */
		m->latch |= now & ~m->level & m->type;
		m->level = now;
		m->src = src;
		m->fresh = 1;
	}
	return (m->level & ~m->type) | (m->latch & m->type);
}

int rv_c3_best(struct cms_periph *p, uint64_t src)
{
	struct intmatrix *m = p->st;
	uint32_t pend = lines_of(m, src) & m->enable;
	int best = 0;
	/* the highest priority at or above the threshold, the lowest line of
	 * equals; priority 0 never interrupts */
	for (int n = 1; n < C3_LINES && pend >> n; n++)
		if ((pend >> n & 1) && m->pri[n] && m->pri[n] >= m->thresh && (!best || m->pri[n] > m->pri[best]))
			best = n;
	return best;
}

void rv_c3_taken(struct cms_periph *p, int line, uint64_t *pulses)
{
	struct intmatrix *m = p->st;
	for (int k = 0; k < C3_SOURCES; k++)
		if (m->map[k] == line)
			*pulses &= ~((uint64_t)1 << k);
}

static uint64_t sources(struct cms_periph *p)
{
	int core = cms_core(p->s);
	return p->s->irq_line[core] | p->s->core[core].nvic_pend;
}

static void intmatrix_reset(struct cms_periph *p)
{
	struct intmatrix *m = p->st;
	memset(m, 0, sizeof *m);
	m->gate = 1;
}

static int intmatrix_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct intmatrix *m = p->st;
	if (size != 4 || (off & 3))
		return -1;
	if (off < R_MAP + 4 * C3_SOURCES)
		*v = m->map[off / 4];
	else if (off >= R_PRI && off < R_PRI + 4 * C3_LINES)
		*v = m->pri[(off - R_PRI) / 4];
	else if (off == R_STATUS0)
		*v = (uint32_t)sources(p);
	else if (off == R_STATUS1)
		*v = (uint32_t)(sources(p) >> 32) & ((1u << (C3_SOURCES - 32)) - 1);
	else if (off == R_CLOCK_GATE)
		*v = m->gate;
	else if (off == R_ENABLE)
		*v = m->enable;
	else if (off == R_TYPE)
		*v = m->type;
	else if (off == R_CLEAR)
		*v = m->clear;
	else if (off == R_EIP)
		*v = lines_of(m, sources(p));
	else if (off == R_THRESH)
		*v = m->thresh;
	else if (off == R_DATE)
		*v = 0x02007210u;
	else
		return -1;
	return 0;
}

static int intmatrix_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct intmatrix *m = p->st;
	if (size != 4 || (off & 3))
		return -1;
	if (off < R_MAP + 4 * C3_SOURCES) {
		m->map[off / 4] = v & 31;
		m->fresh = 0;
	} else if (off >= R_PRI && off < R_PRI + 4 * C3_LINES) {
		m->pri[(off - R_PRI) / 4] = v & 15;
	} else if (off == R_CLOCK_GATE) {
		m->gate = v & 1;
	} else if (off == R_ENABLE) {
		m->enable = v;
	} else if (off == R_TYPE) {
		m->type = v;
	} else if (off == R_CLEAR) {
		m->clear = v;
		m->latch &= ~v;   /* an edge line's latch goes while its bit is written 1 */
	} else if (off == R_THRESH) {
		m->thresh = v & 15;
	} else if (off != R_STATUS0 && off != R_STATUS1 && off != R_EIP && off != R_DATE) {
		return -1;
	}
	return 0;
}

static const char *intmatrix_reg(struct cms_periph *p, uint32_t off)
{
	static char buf[24];
	(void)p;
	if (off < R_MAP + 4 * C3_SOURCES)
		snprintf(buf, sizeof buf, "MAP%u", (unsigned)(off / 4));
	else if (off >= R_PRI && off < R_PRI + 4 * C3_LINES)
		snprintf(buf, sizeof buf, "CPU_INT_PRI_%u", (unsigned)((off - R_PRI) / 4));
	else if (off == R_ENABLE)
		return "CPU_INT_ENABLE";
	else if (off == R_TYPE)
		return "CPU_INT_TYPE";
	else if (off == R_CLEAR)
		return "CPU_INT_CLEAR";
	else if (off == R_THRESH)
		return "CPU_INT_THRESH";
	else if (off == R_CLOCK_GATE)
		return "CLOCK_GATE";
	else
		return NULL;
	return buf;
}

/* ---- the ESP32-C6's: the map in INTMTX, the lines' controls in PLIC MX ----------
 * (docs/sim_esp.md §11; ESP-IDF's soc/esp32c6 interrupt_matrix_reg.h and
 * plic_reg.h). An intmatrix with `layout 1` has the sources' map registers
 * alone, as many as the machine has lines for; a plicmx block beside it
 * holds the enables, types, clears, priorities and the threshold of the
 * same 31 CPU lines at its own offsets. The core's side is the C3's. */

enum { P_ENABLE = 0x00, P_TYPE = 0x04, P_CLEAR = 0x08, P_EIP = 0x0C, P_PRI = 0x10, P_THRESH = 0x90 };

/* The C3's offset of a PLIC MX register (the two blocks hold the same
 * registers), or -1. */
static int plic_off(uint32_t off)
{
	if (off >= P_PRI && off < P_PRI + 4 * C3_LINES)
		return (int)(R_PRI + (off - P_PRI));
	return off == P_ENABLE ? R_ENABLE : off == P_TYPE ? R_TYPE : off == P_CLEAR ? R_CLEAR
		: off == P_EIP ? R_EIP : off == P_THRESH ? R_THRESH : -1;
}

static int plicmx_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct cms_periph *m = cms_find_periph(p->s, "intmatrix", 0);
	int o = plic_off(off);
	return m && o >= 0 ? intmatrix_read(m, (uint32_t)o, size, v) : -1;
}

static int plicmx_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct cms_periph *m = cms_find_periph(p->s, "intmatrix", 0);
	int o = plic_off(off);
	return m && o >= 0 ? intmatrix_write(m, (uint32_t)o, size, v) : -1;
}

const struct cms_periph_ops cms_plicmx_ops = {
	.kind = "plicmx", .read = plicmx_read, .write = plicmx_write,
};

static int intmatrix_read1(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	if (cms_param(p, "layout", 0) == 1 && off >= R_MAP + 4 * C3_SOURCES && off < R_DATE) {
		/* sources past the simulator's lines keep no map; the status and
		 * the clock gate read 0 */
		*v = 0;
		return size == 4 && !(off & 3) && off <= 0x140 ? 0 : -1;
	}
	return intmatrix_read(p, off, size, v);
}

static int intmatrix_write1(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	if (cms_param(p, "layout", 0) == 1 && off >= R_MAP + 4 * C3_SOURCES && off < R_DATE)
		return size == 4 && !(off & 3) && off <= 0x140 ? 0 : -1;
	return intmatrix_write(p, off, size, v);
}

const struct cms_periph_ops cms_intmatrix_ops = {
	.kind = "intmatrix",
	.state = sizeof(struct intmatrix),
	.reset = intmatrix_reset,
	.read = intmatrix_read1,
	.write = intmatrix_write1,
	.reg_name = intmatrix_reg,
};
