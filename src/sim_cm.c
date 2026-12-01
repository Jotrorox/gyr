/* sim_cm.c: the Cortex-M simulator's cores over one bus — the ARMv6-M
 * instruction set, the xPSR, the two stack pointers, exception entry and
 * return with tail-chaining, the NVIC, the SCB, SysTick, sleep, and the
 * run. The specification is docs/sim_cm.md; section numbers below refer
 * to it. The machine record, images, the script and the report are in
 * sim_cm_io.c. */

#include "sim_cm_impl.h"
#include "uf2.h"

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* ---- errors and the trace ------------------------------------------------------ */

static struct cm_core *cur_core(struct cms *s);

DIAG_PRINTF(3, 0)
static void vfail(struct cms *s, struct cm_core *c, const char *fmt, va_list ap)
{
	if (s->stop != CMS_RUNNING)
		return;
	char msg[512];
	vsnprintf(msg, sizeof msg, fmt, ap);
	if (s->m.ncores > 1)
		error_plain("at 0x%08" PRIx32 " (core %u, cycle %" PRIu64 "): %s", c->ipc, c->id, c->cycles,
			    msg);
	else
		error_plain("at 0x%08" PRIx32 " (cycle %" PRIu64 "): %s", c->ipc, c->cycles, msg);
	s->stop = CMS_STOP_ERROR;
	s->stop_pc = c->ipc;
	s->stop_core = c->id;
}

DIAG_PRINTF(3, 4)
static void fail(struct cms *s, struct cm_core *c, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfail(s, c, fmt, ap);
	va_end(ap);
}

void cms_fail(struct cms *s, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfail(s, cur_core(s), fmt, ap);
	va_end(ap);
}

void cms_trace_event(struct cms *s, int core, uint64_t t, const char *fmt, ...)
{
	if (!s->trace)
		return;
	va_list ap;
	va_start(ap, fmt);
	if (s->m.ncores > 1)
		fprintf(s->trace, "%10" PRIu64 "  %d  --------  ", t, core);
	else
		fprintf(s->trace, "%10" PRIu64 "  --------  ", t);
	vfprintf(s->trace, fmt, ap);
	fputc('\n', s->trace);
	va_end(ap);
}

const char *cms_exc_name(const struct cms *s, int exc, char *buf, size_t n)
{
	static const char *const sys[16] = {
		NULL, "Reset", "NMI", "HardFault", "MemManage", "BusFault", "UsageFault", NULL,
		NULL, NULL, NULL, "SVCall", NULL, NULL, "PendSV", "SysTick",
	};
	if (exc < EXC_IRQ0)
		snprintf(buf, n, "%s", sys[exc] ? sys[exc] : "reserved");
	else if (s->m.irq_names[exc - EXC_IRQ0][0])
		snprintf(buf, n, "IRQ%d %s", exc - EXC_IRQ0, s->m.irq_names[exc - EXC_IRQ0]);
	else
		snprintf(buf, n, "IRQ%d", exc - EXC_IRQ0);
	return buf;
}

/* ---- the stack pointers and the watermark (§3, §9.5) ------------------------------ */

static int on_psp(const struct cm_core *c)
{
	return !c->handler && (c->control & 2);
}

uint32_t cms_sp(const struct cm_core *c)
{
	return on_psp(c) ? c->psp : c->msp;
}

static void set_sp(struct cm_core *c, uint32_t v)
{
	v &= ~3u;
	if (on_psp(c)) {
		c->psp = v;
		if (v < c->psp_min)
			c->psp_min = v;
	} else {
		c->msp = v;
		cms_mark_msp(c, v);
	}
}

static uint32_t rget(const struct cm_core *c, unsigned n)
{
	return n == 13 ? cms_sp(c) : n == 15 ? c->ipc + 4 : c->r[n];
}

static void rset(struct cm_core *c, unsigned n, uint32_t v)
{
	if (n == 13)
		set_sp(c, v);
	else
		c->r[n] = v;
}

uint32_t cmx_rget(const struct cm_core *c, unsigned n)
{
	return rget(c, n);
}

void cmx_rset(struct cm_core *c, unsigned n, uint32_t v)
{
	rset(c, n, v);
}

/* The current stack pointer's limit (MSPLIM or PSPLIM, §4.1; 0 on ARMv6-M). */
static uint32_t sp_limit(const struct cm_core *c)
{
	return on_psp(c) ? c->psplim : c->msplim;
}

/* ---- the bus (§2, §6) ---------------------------------------------------------------- */

int cms_region_of(const struct cms *s, uint32_t addr)
{
	for (int k = 0; k < s->m.nregions; k++) {
		const struct cm_region *r = &s->m.regions[k];
		if (addr >= r->base && addr - r->base < r->size)
			return k;
	}
	return -1;
}

/* The extra cycles of an access to region r beyond its cost: its wait
 * states, and the miss of a cache line not accessed since reset. */
static unsigned access_extra(struct cms *s, int r, uint32_t addr)
{
	const struct cm_region *g = &s->m.regions[r];
	unsigned x = g->wait;
	if (g->miss) {
		uint32_t line = (addr - g->base) / g->line;
		if (!s->lines[r][line]) {
			s->lines[r][line] = 1;
			x += g->miss;
			s->ins_miss += g->miss;
			if (s->miss_fn)
				s->miss_fn(s->miss_p, addr);
		}
	}
	return x;
}

static void trace_store(struct cms *s, uint32_t addr, uint32_t v, unsigned size)
{
	if (s->trace && s->ntw < sizeof s->tw / sizeof s->tw[0]) {
		s->tw[s->ntw].addr = addr;
		s->tw[s->ntw].v = v;
		s->tw[s->ntw].size = (uint8_t)size;
		s->ntw++;
	}
}

static int scs_read(struct cms *s, struct cm_core *c, uint32_t addr, uint32_t *v);
static int scs_write(struct cms *s, struct cm_core *c, uint32_t addr, uint32_t v);
static int prio_byte_reg(const struct cms *s, uint32_t addr);

static const char *size_word(unsigned size)
{
	return size == 4 ? "word" : size == 2 ? "halfword" : "byte";
}

/* A data access by core c: 0, or -1 with the reason in s->why (a bus
 * error: c takes a HardFault). *extra gets the cycles beyond the TRM's
 * 2-cycle memory: the region's cost - 2, its wait states and a miss. */
static int bus_read(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t *v,
		    int *extra)
{
	*v = 0;
	if (!c->rv && addr >= PPB_BASE && addr < PPB_END) {
		*extra = 0;
		if (size != 4 && s->m.arch >= CM_V7EM && prio_byte_reg(s, addr)) {
			uint32_t w;
			if (scs_read(s, c, addr & ~3u, &w) != 0)
				return -1;
			*v = (w >> (8 * (addr & 3))) & (size == 1 ? 0xFFu : 0xFFFFu);
			return 0;
		}
		if (size != 4) {
			snprintf(s->why, sizeof s->why, "%s load from 0x%08" PRIx32 " in the System Control "
				 "Space, which takes words only", size_word(size), addr);
			return -1;
		}
		return scs_read(s, c, addr, v);
	}
	int r = cms_region_of(s, addr);
	if (r < 0 || addr - s->m.regions[r].base > s->m.regions[r].size - size) {
		snprintf(s->why, sizeof s->why, "%s load from 0x%08" PRIx32 ", which is in no region of "
			 "the memory map", size_word(size), addr);
		return -1;
	}
	const struct cm_region *g = &s->m.regions[r];
	if (cms_maskrom_missing(s, r)) {
		snprintf(s->why, sizeof s->why, "%s load from 0x%08" PRIx32 " in the mask ROM (%s), which the "
			 "simulator has not loaded", size_word(size), addr, g->name);
		return -1;
	}
	*extra = (int)g->cost - 2 + (int)access_extra(s, r, addr);
	if (g->kind == CM_MEM_PERIPH) {
		struct cms_periph *p = &s->periph[g->periph];
		if (p->ops->read(p, addr - g->base, size, v) != 0) {
			snprintf(s->why, sizeof s->why, "%s load from 0x%08" PRIx32 ": %s refuses it",
				 size_word(size), addr, p->cfg->name);
			return -1;
		}
		return 0;
	}
	const uint8_t *b = s->mem[r] + (addr - g->base);
	uint32_t x = 0;
	for (unsigned k = size; k-- > 0;)
		x = x << 8 | b[k];
	*v = x;
	return 0;
}

static int bus_write(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t v,
		     int *extra, uint32_t hook_pc)
{
	if (!c->rv && addr >= PPB_BASE && addr < PPB_END) {
		*extra = 0;
		if (size != 4 && s->m.arch >= CM_V7EM && prio_byte_reg(s, addr)) {
			uint32_t w, sh = 8 * (addr & 3), m = (size == 1 ? 0xFFu : 0xFFFFu) << sh;
			if (scs_read(s, c, addr & ~3u, &w) != 0)
				return -1;
			trace_store(s, addr, v, size);
			return scs_write(s, c, addr & ~3u, (w & ~m) | ((v << sh) & m));
		}
		if (size != 4) {
			snprintf(s->why, sizeof s->why, "%s store to 0x%08" PRIx32 " in the System Control "
				 "Space, which takes words only", size_word(size), addr);
			return -1;
		}
		trace_store(s, addr, v, size);
		return scs_write(s, c, addr, v);
	}
	int r = cms_region_of(s, addr);
	if (r < 0 || addr - s->m.regions[r].base > s->m.regions[r].size - size) {
		snprintf(s->why, sizeof s->why, "%s store to 0x%08" PRIx32 ", which is in no region of "
			 "the memory map", size_word(size), addr);
		return -1;
	}
	const struct cm_region *g = &s->m.regions[r];
	*extra = (int)g->cost - 2 + (int)access_extra(s, r, addr);
	if (g->kind == CM_MEM_ROM) {
		if (s->romw_fn && s->romw_fn(s->romw_p, addr, size, v) == 0) {
			trace_store(s, addr, v, size);
			return 0;
		}
		snprintf(s->why, sizeof s->why, "%s store to 0x%08" PRIx32 " in %s, which is read-only",
			 size_word(size), addr, g->name);
		return -1;
	}
	trace_store(s, addr, v, size);
	if (g->kind == CM_MEM_PERIPH) {
		struct cms_periph *p = &s->periph[g->periph];
		if (p->ops->write(p, addr - g->base, size, v) != 0) {
			snprintf(s->why, sizeof s->why, "%s store to 0x%08" PRIx32 ": %s refuses it",
				 size_word(size), addr, p->cfg->name);
			return -1;
		}
		return 0;
	}
	for (unsigned k = 0; k < size; k++)
		if (simc_check_regions(&s->sc, hook_pc, addr + k, c->cycles))
			break;
	/* the global monitor: another core's store to a word one tags (§3.1) */
	for (int k = 0; k < s->m.ncores; k++) {
		struct cm_core *o = &s->core[k];
		if (o != c && o->excl && addr < o->excl_addr + o->excl_size && o->excl_addr < addr + size)
			o->excl = 0;
	}
	uint8_t *b = s->mem[r] + (addr - g->base);
	for (unsigned k = 0; k < size; k++)
		b[k] = (uint8_t)(v >> (8 * k));
	return 0;
}

/* An instruction fetch of one halfword: 0, or -1 with the reason. */
static int fetch16(struct cms *s, uint32_t addr, uint16_t *hw, unsigned *extra)
{
	int r = cms_region_of(s, addr);
	if (r < 0 || s->m.regions[r].kind == CM_MEM_PERIPH || !s->m.regions[r].exec) {
		snprintf(s->why, sizeof s->why, "instruction fetch from 0x%08" PRIx32 ", %s", addr,
			 r < 0 ? "which is in no region of the memory map" : "which is not executable");
		return -1;
	}
	const struct cm_region *g = &s->m.regions[r];
	if (cms_maskrom_missing(s, r)) {
		snprintf(s->why, sizeof s->why, "instruction fetch from 0x%08" PRIx32 " in the mask ROM (%s), "
			 "which the simulator has not loaded", addr, g->name);
		return -1;
	}
	const uint8_t *b = s->mem[r] + (addr - g->base);
	*hw = (uint16_t)(b[0] | b[1] << 8);
	*extra += access_extra(s, r, addr);
	return 0;
}

/* The bus for the RV32 cores (docs/sim_rv32.md §7): the same accesses,
 * with the cycles they add beyond the core's own table, a region's wait
 * states and cache misses; its cost is the Cortex-M's 2-cycle memory's. */
int cmx_bus_read(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t *v, int *extra)
{
	int rc = bus_read(s, c, addr, size, v, extra), r = cms_region_of(s, addr);
	*extra = r >= 0 && rc == 0 ? *extra - ((int)s->m.regions[r].cost - 2) : 0;
	return rc;
}

int cmx_bus_write(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t v, int *extra,
		  uint32_t hook_pc)
{
	int rc = bus_write(s, c, addr, size, v, extra, hook_pc), r = cms_region_of(s, addr);
	*extra = r >= 0 && rc == 0 ? *extra - ((int)s->m.regions[r].cost - 2) : 0;
	return rc;
}

int cmx_fetch16(struct cms *s, uint32_t addr, uint16_t *hw, unsigned *extra)
{
	return fetch16(s, addr, hw, extra);
}

void cmx_fail(struct cms *s, struct cm_core *c, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfail(s, c, fmt, ap);
	va_end(ap);
}

/* A fault's line of the report: the exception exc at the running
 * instruction of c, the reason in s->why. */
void cmx_record_fault(struct cms *s, struct cm_core *c, const char *exc)
{
	if (s->nfaults < CMS_MAX_FAULTS) {
		struct cm_fault_rec *f = &s->faults[s->nfaults];
		f->cycle = c->cycles;
		f->pc = c->ipc;
		f->core = c->id;
		snprintf(f->exc, sizeof f->exc, "%s", exc);
		snprintf(f->why, sizeof f->why, "%s", s->why);
	}
	s->nfaults++;
}

/* ---- the NVIC and priorities (§5) ------------------------------------------------------ */

static uint8_t prio_mask(const struct cms *s)
{
	return (uint8_t)(0xFFu << (8 - s->m.prio_bits));
}

static int prio_of(const struct cm_core *c, int exc)
{
	switch (exc) {
	case EXC_NMI:
		return -2;
	case EXC_HARDFAULT:
		return -1;
	case EXC_MEMMANAGE: case EXC_BUSFAULT: case EXC_USAGEFAULT:
		return (int)((c->shpr1 >> (8 * (exc - EXC_MEMMANAGE))) & 0xFF);
	case EXC_SVC:
		return (int)(c->shpr2 >> 24);
	case EXC_PENDSV:
		return (int)((c->shpr3 >> 16) & 0xFF);
	case EXC_SYSTICK:
		return (int)(c->shpr3 >> 24);
	default:
		return c->ipr[exc - EXC_IRQ0];
	}
}

/* A priority's group priority: AIRCR.PRIGROUP n makes bits n..0 the
 * subpriority, which does not preempt (ARMv8-M B3.9; 0 on ARMv6-M, whose
 * two implemented bits are both group bits). */
static int group_of(const struct cm_core *c, int p)
{
	return p < 0 ? p : p & (int)(0xFFu << (c->prigroup + 1)) & 0xFF;
}

/* The execution priority: the highest (lowest value) group priority of
 * the active exceptions, raised by BASEPRI, to 0 by PRIMASK and to -1 by
 * FAULTMASK (masks: 0 leaves them out); 256 in Thread mode with none. */
static int exec_prio(const struct cm_core *c, int masks)
{
	int p = 256;
	for (int e = EXC_NMI; e < CM_NEXC; e++)
		if (c->active[e] && group_of(c, prio_of(c, e)) < p)
			p = group_of(c, prio_of(c, e));
	if (!masks)
		return p;
	if (c->basepri && group_of(c, c->basepri) < p)
		p = group_of(c, c->basepri);
	if (c->primask && p > 0)
		p = 0;
	if (c->faultmask && p > -1)
		p = -1;
	return p;
}

/* ---- the core clock (§7.1) ------------------------------------------------------------------------ */

/* The time base's cycles of n core cycles of c: n while the core runs at
 * the machine's clock, else n x clk_num / clk_den with the remainder
 * carried, so no time is lost over a run. */
static uint64_t core_time(struct cms *s, struct cm_core *c, uint64_t n)
{
	if (c->clk_den) {   /* a core with a clock of its own (docs/sim_esp.md §15) */
		uint64_t y = n * c->clk_num + c->clk_rem;
		c->clk_rem = y % c->clk_den;
		return y / c->clk_den;
	}
	if (s->clk_num == s->clk_den)
		return n;
	uint64_t x = n * s->clk_num + c->clk_rem;
	c->clk_rem = x % s->clk_den;
	return x / s->clk_den;
}

uint64_t cmx_core_time(struct cms *s, struct cm_core *c, uint64_t n)
{
	return core_time(s, c, n);
}

void cms_set_core_clock(struct cms *s, uint64_t hz)
{
	if (!hz)
		hz = 1;
	uint64_t a = s->m.clock_hz, b = hz;
	while (b) {
		uint64_t r = a % b;
		a = b, b = r;
	}
	s->clk_num = s->m.clock_hz / a;
	s->clk_den = hz / a;
	for (int k = 0; k < s->m.ncores; k++)
		s->core[k].clk_rem = 0;
}

uint64_t cms_core_clock(const struct cms *s)
{
	return s->clk_num ? s->m.clock_hz * s->clk_den / s->clk_num : s->m.clock_hz;
}

int cms_core(const struct cms *s)
{
	return s->cur;
}

struct cms_periph *cms_find_periph(struct cms *s, const char *kind, int nth)
{
	for (int i = 0; i < s->nfound; i++)
		if (s->found[i].kind == kind && s->found[i].nth == nth)
			return s->found[i].p;
	struct cms_periph *p = NULL;
	for (int k = 0, n = nth; k < s->m.nperiphs && !p; k++)
		if (!strcmp(s->periph[k].ops->kind, kind) && n-- == 0)
			p = &s->periph[k];
	if (s->nfound < (int)(sizeof s->found / sizeof *s->found)) {
		s->found[s->nfound].kind = kind;
		s->found[s->nfound].nth = nth;
		s->found[s->nfound++].p = p;
	}
	return p;
}

static int irq_pending(const struct cms *s, const struct cm_core *c, int n)
{
	uint64_t b = (uint64_t)1 << n;
	return (c->nvic_pend & b) || ((s->irq_line[c->id] & b) && !c->active[EXC_IRQ0 + n]);
}

/* The pending exception that would be taken next (highest priority, then
 * the lowest number), enabled interrupts only; 0 when none. */
static int best_pending(const struct cms *s, const struct cm_core *c)
{
	int best = 0, bp = 1000;
	if (c->pend_nmi)
		return EXC_NMI;
	if (c->pend_sv && prio_of(c, EXC_PENDSV) < bp)
		best = EXC_PENDSV, bp = prio_of(c, EXC_PENDSV);
	if (c->pend_st && prio_of(c, EXC_SYSTICK) < bp)
		best = EXC_SYSTICK, bp = prio_of(c, EXC_SYSTICK);
	for (int n = 0; n < s->m.nirqs; n++)
		if ((c->nvic_en & ((uint64_t)1 << n)) && irq_pending(s, c, n) && prio_of(c, EXC_IRQ0 + n) < bp)
			best = EXC_IRQ0 + n, bp = prio_of(c, EXC_IRQ0 + n);
	return best;
}

/* The pending exception that preempts now, or 0: its group priority
 * above the execution priority. */
static int preempting(const struct cms *s, const struct cm_core *c, int masks)
{
	int e = best_pending(s, c);
	return e && group_of(c, prio_of(c, e)) < exec_prio(c, masks) ? e : 0;
}

static void set_event(struct cms *s, struct cm_core *c)
{
	(void)s;
	c->event = 1;
}

/* A newly pending interrupt: with SCR.SEVONPEND it sets the event register. */
static void pended(struct cms *s, struct cm_core *c)
{
	if (c->scr & 0x10)
		set_event(s, c);
}

void cms_irq_pulse(struct cms *s, int irq)
{
	if (irq < 0 || irq >= s->m.nirqs)
		return;
	for (int k = 0; k < s->m.ncores; k++) {
		struct cm_core *c = &s->core[k];
		if (!(c->nvic_pend & ((uint64_t)1 << irq)))
			pended(s, c);
		c->nvic_pend |= (uint64_t)1 << irq;
	}
}

void cms_irq_level_core(struct cms *s, int core, int irq, int high)
{
	if (irq < 0 || irq >= s->m.nirqs || core < 0 || core >= s->m.ncores)
		return;
	uint64_t b = (uint64_t)1 << irq;
	if (high && !(s->irq_line[core] & b))
		pended(s, &s->core[core]);
	s->irq_line[core] = high ? s->irq_line[core] | b : s->irq_line[core] & ~b;
}

void cms_irq_level(struct cms *s, int irq, int high)
{
	for (int k = 0; k < s->m.ncores; k++)
		cms_irq_level_core(s, k, irq, high);
}

/* ---- SysTick (§7) ------------------------------------------------------------------------ */

#define ST_ENABLE 1u
#define ST_TICKINT 2u
#define ST_CLKSOURCE 4u
#define ST_COUNTFLAG 0x10000u

static int st_core_clock(const struct cms *s, const struct cm_core *c)
{
	return (c->st_csr & ST_CLKSOURCE) || !s->m.systick_ref;
}

static uint64_t st_ticks(const struct cms *s, const struct cm_core *c, uint64_t from, uint64_t to)
{
	if (st_core_clock(s, c))
		return to - from;
	return to / s->m.systick_ref - from / s->m.systick_ref;
}

/* Runs c's SysTick to time t. */
static void st_advance(struct cms *s, struct cm_core *c, uint64_t t)
{
	if (t <= c->st_t)
		return;
	uint64_t n = (c->st_csr & ST_ENABLE) ? st_ticks(s, c, c->st_t, t) : 0;
	c->st_t = t;
	if (!n)
		return;
	uint32_t v = c->st_cvr;
	int wrapped = 0;
	if (c->st_rvr == 0) {
		/* reloads 0: only a count from 1 to 0 signals */
		if (v && n >= v) {
			wrapped = 1;
			v = 0;
		} else if (v) {
			v -= (uint32_t)n;
		}
	} else {
		uint64_t p = (uint64_t)c->st_rvr + 1, d0 = v ? v : p;
		if (n < d0) {
			v = v ? v - (uint32_t)n : (uint32_t)(p - n);
		} else {
			uint64_t m = (n - d0) % p;
			v = m ? (uint32_t)(p - m) : 0;
			wrapped = 1;
		}
	}
	c->st_cvr = v;
	if (wrapped) {
		c->st_csr |= ST_COUNTFLAG;
		if (c->st_csr & ST_TICKINT) {
			if (!c->pend_st)
				pended(s, c);
			c->pend_st = 1;
		}
	}
}

/* The time of c's next count from 1 to 0, or UINT64_MAX. */
static uint64_t st_next(const struct cms *s, const struct cm_core *c)
{
	if (!(c->st_csr & ST_ENABLE) || (c->st_rvr == 0 && c->st_cvr == 0))
		return UINT64_MAX;
	uint64_t d = c->st_cvr ? c->st_cvr : (uint64_t)c->st_rvr + 1;
	if (st_core_clock(s, c))
		return c->st_t + d;
	uint64_t ref = s->m.systick_ref;
	return (c->st_t / ref + d) * ref;
}

/* ---- the System Control Space (§5, §7) ---------------------------------------------------- */

static int scs_unmodelled(struct cms *s, struct cm_core *c, uint32_t addr, const char *what)
{
	fail(s, c, "%s 0x%08" PRIx32 ": a register of the private peripheral bus the simulator does "
	     "not model", what, addr);
	snprintf(s->why, sizeof s->why, "unmodelled");
	return 0;
}

/* The bits of the 32 interrupts at word w of NVIC_ISER/ICER/ISPR/ICPR. */
static uint32_t irq_mask(const struct cms *s, unsigned w)
{
	int n = s->m.nirqs - 32 * (int)w;
	return n >= 32 ? 0xFFFFFFFFu : n <= 0 ? 0 : (1u << n) - 1;
}

static uint32_t icsr(const struct cms *s, const struct cm_core *c)
{
	uint32_t v = c->handler ? c->ipsr : 0;
	int e = best_pending(s, c);
	v |= (uint32_t)e << 12;
	for (int n = 0; n < s->m.nirqs; n++)
		if (irq_pending(s, c, n))
			v |= 1u << 22;
	if (c->pend_nmi)
		v |= 1u << 31;
	if (c->pend_sv)
		v |= 1u << 28;
	if (c->pend_st)
		v |= 1u << 26;
	if (s->m.arch >= CM_V7EM) {
		/* RETTOBASE: one exception active */
		unsigned act = 0;
		for (int x = EXC_NMI; x < CM_NEXC; x++)
			act += c->active[x];
		if (c->handler && act == 1)
			v |= 1u << 11;
	}
	return v;
}

/* SHCSR's read value: the enables and the active bits of the system
 * exceptions (ARMv8-M B3.2). */
static uint32_t shcsr(const struct cm_core *c)
{
	uint32_t v = c->shcsr & 0x000F0000u;
	v |= c->active[EXC_MEMMANAGE] ? 1u : 0;
	v |= c->active[EXC_BUSFAULT] ? 2u : 0;
	v |= c->active[EXC_HARDFAULT] ? 4u : 0;
	v |= c->active[EXC_USAGEFAULT] ? 8u : 0;
	v |= c->active[EXC_SVC] ? 0x80u : 0;
	v |= c->active[EXC_PENDSV] ? 0x400u : 0;
	v |= c->active[EXC_SYSTICK] ? 0x800u : 0;
	return v;
}

/* The NVIC_IPR bytes and the SHPR bytes, which ARMv8-M lets a byte or a
 * halfword access reach (ARMv6-M: words only). */
static int prio_byte_reg(const struct cms *s, uint32_t addr)
{
	return (addr >= 0xE000E400u && addr < 0xE000E400u + s->m.nirqs) ||
	       (addr >= 0xE000ED18u && addr < 0xE000ED24u);
}

static int scs_read(struct cms *s, struct cm_core *c, uint32_t addr, uint32_t *v)
{
	st_advance(s, c, c->t);
	if (addr & 3) {
		snprintf(s->why, sizeof s->why, "unaligned word load from 0x%08" PRIx32, addr);
		return -1;
	}
	uint32_t off = addr - SCS_BASE;
	int v8 = s->m.arch >= CM_V7EM;
	if (addr >= 0xE000E400u && addr < 0xE000E400u + ((s->m.nirqs + 3u) & ~3u)) {
		unsigned n = addr - 0xE000E400u;
		uint32_t x = 0;
		for (unsigned b = 0; b < 4; b++)
			if (n + b < s->m.nirqs)
				x |= (uint32_t)c->ipr[n + b] << (8 * b);
		*v = x;
		return 0;
	}
	unsigned w = (off >> 2) & 31;   /* the word of the NVIC's banks */
	if (v8 && off >= 0x100 && off < 0x380 && (off & 0x7F) < 4 * ((s->m.nirqs + 31u) / 32)) {
		unsigned bank = (off - 0x100) >> 7, k = (off & 0x7F) >> 2;
		uint32_t x = 0;
		(void)w;
		for (unsigned b = 0; b < 32; b++) {
			unsigned n = 32 * k + b;
			if ((int)n >= s->m.nirqs)
				break;
			int on = bank <= 1 ? (int)((c->nvic_en >> n) & 1)
				 : bank <= 3 ? irq_pending(s, c, (int)n)
				 : bank == 4 ? c->active[EXC_IRQ0 + n] : 0;
			x |= (uint32_t)on << b;
		}
		*v = x;
		return 0;
	}
	switch (addr < SCS_BASE ? 0xFFFFFFFFu : off) {
	case 0x004:
		if (!v8)
			goto unmodelled;
		*v = (uint32_t)(s->m.nirqs + 31) / 32 - 1;   /* ICTR.INTLINESNUM */
		return 0;
	case 0x010:
		*v = c->st_csr | (s->m.systick_ref ? 0 : ST_CLKSOURCE);
		c->st_csr &= ~ST_COUNTFLAG;
		return 0;
	case 0x014: *v = c->st_rvr; return 0;
	case 0x018: *v = c->st_cvr; return 0;
	case 0x01C: *v = s->m.systick_ref ? 0 : 0x80000000u; return 0;
	case 0x100: *v = (uint32_t)c->nvic_en; return 0;
	case 0x180: *v = (uint32_t)c->nvic_en; return 0;
	case 0x200: case 0x280: {
		uint32_t x = 0;
		for (int n = 0; n < s->m.nirqs && n < 32; n++)
			if (irq_pending(s, c, n))
				x |= 1u << n;
		*v = x;
		return 0;
	}
	case 0xD00: *v = s->m.cpuid; return 0;
	case 0xD04: *v = icsr(s, c); return 0;
	case 0xD08: *v = c->vtor; return 0;
	case 0xD0C: *v = 0xFA050000u | (v8 ? (uint32_t)c->prigroup << 8 : 0); return 0;
	case 0xD10: *v = c->scr; return 0;
	case 0xD14: *v = v8 ? c->ccr : 0x208; return 0;   /* ARMv6-M: STKALIGN, UNALIGN_TRP */
	case 0xD18:
		if (!v8)
			goto unmodelled;
		*v = c->shpr1;
		return 0;
	case 0xD1C: *v = c->shpr2; return 0;
	case 0xD20: *v = c->shpr3; return 0;
	default:
		break;
	}
	if (!v8)
		goto unmodelled;
	if (cms_mpu_reg(s, off))
		return cms_mpu_read(s, c, off, v);
	switch (off) {
	case 0xD24: *v = shcsr(c); return 0;
	case 0xD28: *v = c->cfsr; return 0;
	case 0xD2C: *v = c->hfsr; return 0;
	case 0xD34: *v = c->mmfar; return 0;
	case 0xD38: *v = c->bfar; return 0;
	case 0xD3C: *v = 0; return 0;   /* AFSR */
	case 0xD88: *v = c->cpacr; return 0;
	case 0xF34: *v = s->m.fpu ? c->fpccr : 0; return 0;
	case 0xF38: *v = s->m.fpu ? c->fpcar : 0; return 0;
	case 0xF3C: *v = s->m.fpu ? c->fpdscr : 0; return 0;
	case 0xF40: *v = s->m.fpu ? 0x10110021u : 0; return 0;   /* MVFR0: single precision, FPv5 */
	case 0xF44: *v = s->m.fpu ? 0x11000011u : 0; return 0;   /* MVFR1 */
	case 0xF48: *v = s->m.fpu ? 0x00000040u : 0; return 0;   /* MVFR2: VRINT, VSEL, VMAXNM */
	default:
		break;
	}
unmodelled:
	return scs_unmodelled(s, c, addr, "load from");
}

static void sys_reset(struct cms *s);
static void warm_reset(struct cms *s);

/* CPACR's implemented bits: CP10 and CP11 with the FPU, and the
 * coprocessors the boot ROM enables (docs/sim_rp2.md §2.3); the others are
 * RAZ/WI. */
static uint32_t cpacr_bits(const struct cms *s)
{
	return (s->m.fpu ? 0x00F00000u : 0) | (s->m.rom ? s->m.rom_cpacr : 0);
}

static int scs_write(struct cms *s, struct cm_core *c, uint32_t addr, uint32_t v)
{
	st_advance(s, c, c->t);
	if (addr & 3) {
		snprintf(s->why, sizeof s->why, "unaligned word store to 0x%08" PRIx32, addr);
		return -1;
	}
	uint32_t off = addr - SCS_BASE;
	uint8_t pm = prio_mask(s);
	int v8 = s->m.arch >= CM_V7EM;
	if (addr >= 0xE000E400u && addr < 0xE000E400u + ((s->m.nirqs + 3u) & ~3u)) {
		unsigned n = addr - 0xE000E400u;
		for (unsigned b = 0; b < 4; b++)
			if (n + b < s->m.nirqs)
				c->ipr[n + b] = (uint8_t)(v >> (8 * b)) & pm;
		return 0;
	}
	if (v8 && off >= 0x100 && off < 0x300 && (off & 0x7F) < 4 * ((s->m.nirqs + 31u) / 32)) {
		unsigned bank = (off - 0x100) >> 7, k = (off & 0x7F) >> 2;
		uint64_t m = (uint64_t)(v & irq_mask(s, k)) << (32 * k);
		switch (bank) {
		case 0: c->nvic_en |= m; break;
		case 1: c->nvic_en &= ~m; break;
		case 2:
			if (m & ~c->nvic_pend)
				pended(s, c);
			c->nvic_pend |= m;
			break;
		default: c->nvic_pend &= ~m; break;
		}
		return 0;
	}
	switch (addr < SCS_BASE ? 0xFFFFFFFFu : off) {
	case 0x010:
		c->st_csr = (c->st_csr & ST_COUNTFLAG) | (v & (ST_ENABLE | ST_TICKINT | ST_CLKSOURCE));
		return 0;
	case 0x014: c->st_rvr = v & 0xFFFFFF; return 0;
	case 0x018:
		c->st_cvr = 0;
		c->st_csr &= ~ST_COUNTFLAG;
		return 0;
	case 0x01C: return 0;
	case 0x100: c->nvic_en |= v & irq_mask(s, 0); return 0;
	case 0x180: c->nvic_en &= ~(uint64_t)(v & irq_mask(s, 0)); return 0;
	case 0x200:
		if (v & irq_mask(s, 0) & ~(uint32_t)c->nvic_pend)
			pended(s, c);
		c->nvic_pend |= v & irq_mask(s, 0);
		return 0;
	case 0x280: c->nvic_pend &= ~(uint64_t)(v & irq_mask(s, 0)); return 0;
	case 0xD00: return 0;
	case 0xD04:
		if (v & (1u << 31))
			c->pend_nmi = 1;
		if (v & (1u << 28)) {
			if (!c->pend_sv)
				pended(s, c);
			c->pend_sv = 1;
		}
		if (v & (1u << 27))
			c->pend_sv = 0;
		if (v & (1u << 26)) {
			if (!c->pend_st)
				pended(s, c);
			c->pend_st = 1;
		}
		if (v & (1u << 25))
			c->pend_st = 0;
		return 0;
	case 0xD08: c->vtor = v & (v8 ? 0xFFFFFF80u : 0xFFFFFF00u); return 0;
	case 0xD0C:
		if ((v >> 16) == 0x05FA) {
			if (v8)
				c->prigroup = (uint8_t)((v >> 8) & 7);
			if (v & 4) {
				cms_trace_event(s, c->id, c->t, "reset (SYSRESETREQ)");
				if (rp2_boot_vector(s, "a reset (SYSRESETREQ)") ||
				    nrf_boot_magic(s, "a reset (SYSRESETREQ)")) {
					c->faulted = 1;   /* the storing instruction ends here */
					return 0;
				}
				if (s->nresets < CMS_MAX_FAULTS)
					s->resets[s->nresets].why = NULL;
				warm_reset(s);
			}
		}
		return 0;
	case 0xD10: c->scr = v & 0x16; return 0;
	case 0xD14:
		if (s->m.arch == CM_V8M_MAIN)   /* UNALIGN_TRP, DIV_0_TRP, BFHFNMIGN, STKOFHFNMIGN; STKALIGN and bit 0 RES1 */
			c->ccr = (v & 0x518u) | 0x201u;
		else if (v8)   /* ARMv7-M: NONBASETHRDENA, USERSETMPEND too, no STKOFHFNMIGN; STKALIGN */
			c->ccr = (v & 0x11Bu) | 0x200u;
		return 0;
	case 0xD18:
		if (!v8)
			break;
		c->shpr1 = v & ((uint32_t)pm << 16 | (uint32_t)pm << 8 | pm);
		return 0;
	case 0xD1C: c->shpr2 = v & ((uint32_t)pm << 24); return 0;
	case 0xD20: c->shpr3 = v & ((uint32_t)pm << 24 | (uint32_t)pm << 16); return 0;
	default:
		break;
	}
	if (v8) {
		if (cms_mpu_reg(s, off))
			return cms_mpu_write(s, c, off, v);
		switch (off) {
		case 0xD24: c->shcsr = v & 0x000F0000u; return 0;   /* the enables; SECUREFAULTENA has nothing to enable */
		case 0xD28: c->cfsr &= ~v; return 0;   /* w1c */
		case 0xD2C: c->hfsr &= ~v; return 0;
		case 0xD34: c->mmfar = v; return 0;
		case 0xD38: c->bfar = v; return 0;
		case 0xD3C: return 0;
		case 0xD88: c->cpacr = v & cpacr_bits(s); return 0;
		case 0xF00:   /* STIR */
			if ((int)(v & 0x1FF) < s->m.nirqs) {
				if (!(c->nvic_pend & ((uint64_t)1 << (v & 0x1FF))))
					pended(s, c);
				c->nvic_pend |= (uint64_t)1 << (v & 0x1FF);
			}
			return 0;
		case 0xF34:
			if (s->m.fpu)
				c->fpccr = (c->fpccr & ~0xC0000001u) | (v & 0xC0000001u);
			return 0;
		case 0xF38: if (s->m.fpu) c->fpcar = v & ~7u; return 0;
		case 0xF3C: if (s->m.fpu) c->fpdscr = v & 0x07C00000u; return 0;
		default:
			break;
		}
	}
	return scs_unmodelled(s, c, addr, "store to");
}

/* ---- exceptions (§4) ------------------------------------------------------------------------ */

/* Does core c's MPU refuse an access of size bytes at addr (§5.1)? Its
 * first and last byte are checked: a region is at least 32 bytes. The
 * reason is in s->why. */
static int mpu_refuses(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, int access)
{
	if (!s->m.mpu || c->rv || !(c->mpu_ctrl & 1))
		return 0;
	int priv = c->handler || !(c->control & 1), neg = exec_prio(c, 1) < 0;
	return cms_mpu_check(s, c, addr, access, priv, neg) != 0 ||
	       (size > 1 && cms_mpu_check(s, c, addr + size - 1, access, priv, neg) != 0);
}

/* The exception a fault raised while another exception is entered or
 * left is taken as (§4.1, the model's): fe itself when SHCSR enables it
 * and it preempts both what runs and the exception `over` being entered
 * (0: none), else HardFault with HFSR.FORCED; 0 when that HardFault
 * cannot be taken either (execution priority -1: a lockup). */
static int derived_fault(struct cm_core *c, int fe, int over)
{
	int en = (c->shcsr >> (16 + fe - EXC_MEMMANAGE)) & 1, p = group_of(c, prio_of(c, fe));
	if (en && p < exec_prio(c, 1) && (!over || p < group_of(c, prio_of(c, over))))
		return fe;
	c->hfsr |= 1u << 30;
	return exec_prio(c, 1) <= -1 ? 0 : EXC_HARDFAULT;
}

static void lockup(struct cms *s, struct cm_core *c, const char *why)
{
	fail(s, c, "lockup: %s", why);
	c->state = CS_LOCKUP;
}

/* ARMv7-M's and ARMv8-M Main's core (the Cortex-M4F's and the M33's):
 * Thumb-2, the configurable faults, BASEPRI, unaligned access, the FPU's
 * lazy frame. What ARMv8-M alone has (the stack limits) is the decoder's
 * and sp_limit's: MSPLIM and PSPLIM stay 0 on ARMv7-M, where MSR cannot
 * reach them. */
static int v8m(const struct cms *s)
{
	return s->m.arch >= CM_V7EM;
}

/* EPSR's IT bits (ARMv8-M B3.1): ITSTATE[1:0] in bits 26:25, [7:2] in 15:10. */
static uint32_t it_bits(uint8_t it)
{
	return (uint32_t)(it & 3) << 25 | (uint32_t)(it >> 2) << 10;
}

static uint8_t it_of(uint32_t xpsr)
{
	return (uint8_t)(((xpsr >> 25) & 3) | ((xpsr >> 10) & 0x3F) << 2);
}

static int set_sp_checked(struct cms *s, struct cm_core *c, uint32_t v);

/* Exception entry: the frame on the current stack (unless tail), LR, the
 * mode and the vector. ARMv8-M Main (§4.1): the extended frame with the
 * FP state's space when CONTROL.FPCA (its words written at once, or with
 * FPCCR.LSPEN reserved for a lazy save), ITSTATE stacked and cleared, the
 * exclusive monitor cleared, MSPLIM/PSPLIM checked. Returns 0, or -1
 * after a lockup. */
static int enter(struct cms *s, struct cm_core *c, int exc, uint32_t ret, int tail)
{
	char name[40];
	unsigned fpcost = 0;
	if (!tail) {
		int ext = v8m(s) && s->m.fpu && (c->control & CONTROL_FPCA);
		uint32_t size = ext ? 0x68u : 0x20u;
		uint32_t sp = cms_sp(c), align = sp & 4, frame = (sp - size) & ~4u;
		if (v8m(s) && frame < sp_limit(c)) {
			/* the frame would cross the limit: nothing is stacked, the SP
			 * stops at the limit, and the UsageFault STKOF is taken instead
			 * (the model's, docs/sim_cm.md §4.1) */
			cms_exc_name(s, exc, name, sizeof name);
			cms_trace_event(s, c->id, c->t, "%s: the frame at 0x%08" PRIx32 " is below the stack limit "
					"0x%08" PRIx32, name, frame, sp_limit(c));
			c->cfsr |= UF_STKOF;
			int fe = EXC_USAGEFAULT;
			if (!((c->shcsr >> 18) & 1) || group_of(c, prio_of(c, EXC_USAGEFAULT)) >= exec_prio(c, 1)) {
				fe = EXC_HARDFAULT;
				c->hfsr |= 1u << 30;
			}
			if (fe == EXC_HARDFAULT && exec_prio(c, 1) <= -1) {
				lockup(s, c, "a stack overflow at execution priority -1");
				return -1;
			}
			frame = sp_limit(c);
			exc = fe;
			ext = 0;
		} else {
			uint32_t xpsr = c->apsr | (uint32_t)c->t_bit << 24 | (c->handler ? c->ipsr : 0) |
					(align ? 0x200u : 0) | it_bits(c->itstate);
			uint32_t w[8] = {c->r[0], c->r[1], c->r[2], c->r[3], c->r[12], c->r[14], ret, xpsr};
			cms_exc_name(s, exc, name, sizeof name);
			int nw = 8;
			for (int k = 0; k < 8 && nw == 8; k++)
				if (mpu_refuses(s, c, frame + 4u * (uint32_t)k, 4, CM_MPU_WRITE))
					nw = k;
			if (nw < 8) {
				/* the MPU refuses a word of the frame (§5.1): the words below it
				 * are stacked, the SP is the frame's, and the MemManage fault
				 * MSTKERR (or its escalation) is taken instead of the exception */
				char why[sizeof s->why + 32];   /* the whole text, then cut to s->why */
				snprintf(why, sizeof why, "the frame of %s: %.80s", name, s->why);
				snprintf(s->why, sizeof s->why, "%.*s", (int)sizeof s->why - 1, why);
				c->cfsr |= MM_MSTKERR;
				int fe = derived_fault(c, EXC_MEMMANAGE, exc);
				cmx_record_fault(s, c, fe == EXC_MEMMANAGE ? "MemManage" : "HardFault (escalated MemManage)");
				cms_trace_event(s, c->id, c->t, "fault: %s", s->why);
				if (!fe) {
					lockup(s, c, "a frame the MPU refuses at execution priority -1");
					return -1;
				}
				exc = fe;
				ext = 0;
			}
			for (int k = 0; k < nw; k++) {
				int x;
				if (bus_write(s, c, frame + 4u * (uint32_t)k, 4, w[k], &x, ret) != 0) {
					char why[200];
					snprintf(why, sizeof why, "the frame of %s cannot be stacked: %s", name, s->why);
					lockup(s, c, why);
					return -1;
				}
			}
			if (ext) {
				if (c->fpccr & FPCCR_LSPEN) {
					/* lazy: the space reserved, the save left to the first FP
					 * instruction (cms_fp_check) */
					c->fpcar = frame + 0x20;
					c->fpccr = (c->fpccr & ~(FPCCR_USER | FPCCR_THREAD | FPCCR_HFRDY)) | FPCCR_LSPACT |
						   (cmx_privileged(c) ? 0 : FPCCR_USER) | (c->handler ? 0 : FPCCR_THREAD) |
						   (exec_prio(c, 1) > -1 ? FPCCR_HFRDY : 0);
				} else {
					if (cms_fp_store_state(s, c, frame + 0x20, ret) != 0) {
						lockup(s, c, "the FP state cannot be stacked");
						return -1;
					}
					fpcost = CM_FP_STATE_CYCLES;
				}
			}
		}
		cms_exc_name(s, exc, name, sizeof name);
		cms_trace_event(s, c->id, c->t, "%s: entry, frame at 0x%08" PRIx32 " (%s%s)", name, frame,
				on_psp(c) ? "psp" : "msp", ext ? ", extended" : "");
		uint32_t lr = c->handler ? 0xFFFFFFF1u : (c->control & 2) ? 0xFFFFFFFDu : 0xFFFFFFF9u;
		if (ext)
			lr &= ~0x10u;   /* FType 0: the frame holds the FP state's space */
		set_sp(c, frame);
		c->r[14] = lr;
	} else {
		cms_exc_name(s, exc, name, sizeof name);
		cms_trace_event(s, c->id, c->t, "%s: tail-chained", name);
	}
	c->handler = 1;
	c->control &= ~2u;
	if (v8m(s)) {
		c->control &= ~CONTROL_FPCA;
		c->itstate = 0;
		c->excl = 0;
	}
	c->ipsr = (uint32_t)exc;
	c->active[exc] = 1;
	if (exc == EXC_NMI)
		c->pend_nmi = 0;
	else if (exc == EXC_PENDSV)
		c->pend_sv = 0;
	else if (exc == EXC_SYSTICK)
		c->pend_st = 0;
	else if (exc >= EXC_IRQ0)
		c->nvic_pend &= ~((uint64_t)1 << (exc - EXC_IRQ0));
	uint32_t vec, vaddr = c->vtor + 4u * (uint32_t)exc;
	int x;
	if (bus_read(s, c, vaddr, 4, &vec, &x) != 0) {
		char why[200];
		snprintf(why, sizeof why, "the vector of %s at 0x%08" PRIx32 " cannot be read", name, vaddr);
		lockup(s, c, why);
		return -1;
	}
	c->pc = vec & ~1u;
	c->t_bit = vec & 1;
	unsigned cost = cm_exc_cycles(s->m.arch, tail ? 2 : 0) + fpcost;
	c->cycles += cost;
	c->t += core_time(s, c, cost);
	if (s->prof)
		cms_prof_enter(s, c, cost, tail);
	c->taken++;
	c->tails += tail != 0;
	unsigned d = 0;
	for (int e = EXC_NMI; e < CM_NEXC; e++)
		d += c->active[e];
	c->depth = d;
	if (d > c->max_depth)
		c->max_depth = d;
	if (exc != EXC_HARDFAULT && exc != EXC_SVC && (exc < EXC_MEMMANAGE || exc > EXC_USAGEFAULT))
		set_event(s, c);   /* an asynchronous exception is a wake-up event (B1.5.18) */
	return 0;
}

/* A fault of the current instruction (the reason in s->why): exception
 * exc with CFSR bits cfsr on ARMv8-M Main, where a configurable fault that
 * is disabled in SHCSR or cannot preempt escalates to HardFault
 * (HFSR.FORCED); always a HardFault on ARMv6-M. It returns to the
 * instruction; a HardFault the core cannot take is a lockup. */
static void take_fault(struct cms *s, struct cm_core *c, int exc, uint32_t cfsr)
{
	c->faulted = 1;
	int taken = EXC_HARDFAULT, escalated = 0;
	if (v8m(s) && exc != EXC_HARDFAULT) {
		c->cfsr |= cfsr;
		int en = (c->shcsr >> (16 + exc - EXC_MEMMANAGE)) & 1;
		if (en && group_of(c, prio_of(c, exc)) < exec_prio(c, 1)) {
			taken = exc;
		} else {
			c->hfsr |= 1u << 30;
			escalated = 1;
		}
	}
	char name[40], what[40];
	cms_exc_name(s, taken, name, sizeof name);
	if (escalated)
		snprintf(what, sizeof what, "HardFault (escalated %s)", cms_exc_name(s, exc, name, sizeof name));
	else
		snprintf(what, sizeof what, "%s", name);
	if (s->nfaults < CMS_MAX_FAULTS) {
		struct cm_fault_rec *f = &s->faults[s->nfaults];
		f->cycle = c->cycles;
		f->pc = c->ipc;
		f->core = c->id;
		snprintf(f->exc, sizeof f->exc, "%s", what);
		snprintf(f->why, sizeof f->why, "%s", s->why);
	}
	s->nfaults++;
	cms_trace_event(s, c->id, c->t, "fault: %s%s%s", v8m(s) ? what : "", v8m(s) ? ": " : "", s->why);
	if (taken == EXC_HARDFAULT && exec_prio(c, 1) <= -1) {
		char why[200];
		snprintf(why, sizeof why, "a fault at execution priority %d (in %s): %s", exec_prio(c, 1),
			 c->active[EXC_NMI] ? "NMI" : c->active[EXC_HARDFAULT] ? "HardFault" : "FAULTMASK", s->why);
		lockup(s, c, why);
		return;
	}
	enter(s, c, taken, c->ipc, 0);
}

static void hardfault(struct cms *s, struct cm_core *c)
{
	take_fault(s, c, EXC_HARDFAULT, 0);
}

DIAG_PRINTF(3, 4)
static void fault(struct cms *s, struct cm_core *c, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s->why, sizeof s->why, fmt, ap);
	va_end(ap);
	hardfault(s, c);
}

void cmx_fault(struct cms *s, struct cm_core *c, int exc, uint32_t cfsr, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s->why, sizeof s->why, fmt, ap);
	va_end(ap);
	take_fault(s, c, exc, cfsr);
}

/* A data access's bus error (the reason in s->why): a HardFault on
 * ARMv6-M, a precise BusFault with BFAR on ARMv8-M. */
static void bus_fault(struct cms *s, struct cm_core *c, uint32_t addr)
{
	if (s->stop != CMS_RUNNING)
		return;
	if (v8m(s)) {
		c->bfar = addr;
		take_fault(s, c, EXC_BUSFAULT, BF_PRECISERR | BF_BFARVALID);
	} else {
		hardfault(s, c);
	}
}

/* A data access the MPU refuses (the reason in s->why): the MemManage
 * fault DACCVIOL with the address in MMFAR (§5.1). */
static void mem_fault(struct cms *s, struct cm_core *c, uint32_t addr)
{
	if (s->stop != CMS_RUNNING)
		return;
	c->mmfar = addr;
	take_fault(s, c, EXC_MEMMANAGE, MM_DACCVIOL | MM_MMARVALID);
}

/* Is v a valid EXC_RETURN: ARMv6-M's three, or on ARMv8-M Main (Secure
 * state, no callee frame, §4.1) the same with FType 0 for a frame with
 * the FP state's space. */
static int exc_return_ok(const struct cms *s, uint32_t v)
{
	uint32_t k = v | 0x10u;
	if (k != 0xFFFFFFF1u && k != 0xFFFFFFF9u && k != 0xFFFFFFFDu)
		return 0;
	return (v & 0x10) || (v8m(s) && s->m.fpu);
}

/* An EXC_RETURN loaded into the PC in Handler mode (§4). */
static void exc_return(struct cms *s, struct cm_core *c, uint32_t v)
{
	unsigned kind = v & 15;
	int ext = !(v & 0x10);
	if (!exc_return_ok(s, v)) {
		if (v8m(s))
			cmx_fault(s, c, EXC_USAGEFAULT, UF_INVPC, "exception return with EXC_RETURN 0x%08" PRIx32
				  " (0xffffffX1, 0xffffffX9 or 0xffffffXd, X e or f)", v);
		else
			fault(s, c, "exception return with EXC_RETURN 0x%08" PRIx32 " (0xfffffff1, 0xfffffff9 or "
			      "0xfffffffd)", v);
		return;
	}
	if (s->prof)
		cms_prof_exc_return(s, c);
	int exc = (int)c->ipsr, to_thread = kind != 1;
	char name[40];
	cms_exc_name(s, exc, name, sizeof name);
	c->active[exc] = 0;
	if (v8m(s) && exc != EXC_NMI)
		c->faultmask = 0;   /* DeActivate (ARMv8-M) */
	unsigned others = 0;
	for (int e = EXC_NMI; e < CM_NEXC; e++)
		others += c->active[e];
	if (to_thread && others && !v8m(s)) {
		fail(s, c, "exception return from %s to Thread mode while %u other exception%s %s active "
		     "(UNPREDICTABLE in ARMv6-M)", name, others, others == 1 ? "" : "s",
		     others == 1 ? "is" : "are");
		return;
	}
	/* Tail-chaining: a pending exception that preempts what the return
	 * goes back to is taken with the frame left as it is. */
	int back = to_thread && !others ? (c->primask ? 0 : 256) : exec_prio(c, 1);
	if (v8m(s))
		back = exec_prio(c, 1);
	int e = best_pending(s, c);
	if (e && group_of(c, prio_of(c, e)) < back) {
		cms_trace_event(s, c->id, c->t, "%s: return, tail-chain", name);
		c->r[14] = v;
		enter(s, c, e, 0, 1);
		return;
	}
	uint32_t sp = kind == 13 ? c->psp : c->msp, w[8];
	for (int k = 0; k < 8; k++)
		if (mpu_refuses(s, c, sp + 4u * (uint32_t)k, 4, CM_MPU_READ)) {
			/* the MPU refuses a word of the frame (§5.1): nothing is unstacked,
			 * and the MemManage fault MUNSTKERR (or its escalation) is entered
			 * with the frame left as it is */
			char why[sizeof s->why + 32];   /* the whole text, then cut to s->why */
			snprintf(why, sizeof why, "the return from %s: %.80s", name, s->why);
			snprintf(s->why, sizeof s->why, "%.*s", (int)sizeof s->why - 1, why);
			c->cfsr |= MM_MUNSTKERR;
			int fe = derived_fault(c, EXC_MEMMANAGE, 0);
			cmx_record_fault(s, c, fe == EXC_MEMMANAGE ? "MemManage" : "HardFault (escalated MemManage)");
			cms_trace_event(s, c->id, c->t, "fault: %s", s->why);
			if (!fe) {
				lockup(s, c, "a frame the MPU refuses at execution priority -1");
				return;
			}
			c->r[14] = v;
			enter(s, c, fe, 0, 1);
			return;
		}
	for (int k = 0; k < 8; k++) {
		int x;
		if (bus_read(s, c, sp + 4u * (uint32_t)k, 4, &w[k], &x) != 0) {
			char why[200];
			snprintf(why, sizeof why, "the frame of %s cannot be unstacked: %s", name, s->why);
			lockup(s, c, why);
			return;
		}
	}
	unsigned fpcost = 0;
	if (ext) {
		if (c->fpccr & FPCCR_LSPACT) {
			c->fpccr &= ~FPCCR_LSPACT;   /* never saved: the registers still hold the state */
		} else {
			if (cms_fp_load_state(s, c, sp + 0x20) != 0) {
				lockup(s, c, "the FP state cannot be unstacked");
				return;
			}
			fpcost = CM_FP_STATE_CYCLES;
		}
	}
	sp += (ext ? 0x68u : 0x20u) + (w[7] & 0x200 ? 4u : 0u);
	if (kind == 13)
		c->psp = sp;
	else
		c->msp = sp;
	c->r[0] = w[0], c->r[1] = w[1], c->r[2] = w[2], c->r[3] = w[3], c->r[12] = w[4];
	c->r[14] = w[5];
	c->pc = w[6] & ~1u;
	c->apsr = w[7] & (v8m(s) ? 0xF8000000u : 0xF0000000u);
	c->t_bit = (w[7] >> 24) & 1;
	c->handler = !to_thread;
	c->ipsr = to_thread ? 0 : w[7] & 0x3F;
	if (to_thread)
		c->control = (uint8_t)((c->control & ~2u) | (kind == 13 ? 2u : 0u));
	if (v8m(s)) {
		c->itstate = it_of(w[7]);
		c->excl = 0;
		if (s->m.fpu)
			c->control = (uint8_t)((c->control & ~CONTROL_FPCA) | (ext ? CONTROL_FPCA : 0));
	}
	unsigned cost = cm_exc_cycles(s->m.arch, 1) + fpcost;
	c->cycles += cost;
	c->t += core_time(s, c, cost);
	if (s->prof)
		cms_prof_resumed(s, c);
	c->depth = others;
	cms_trace_event(s, c->id, c->t, "%s: return to %s (%s%s)", name, to_thread ? "Thread mode" : "a handler",
			kind == 13 ? "psp" : "msp", ext ? ", extended" : "");
	if (to_thread && !others && (c->scr & 2)) {
		c->state = CS_WFI;
		if (s->sleep_sig)
			simc_record(&s->sc.tl, c->t, CM_SIG_SLEEP + c->id, 1);
		cms_trace_event(s, c->id, c->t, "sleep on exit");
	}
}

/* BXWritePC (ARMv6-M A2.3.1): an exception return in Handler mode, else
 * a branch that sets EPSR.T from bit 0. Returns 1 for the return, which
 * exec makes after counting the instruction's cycles. */
static int bx_write_pc(struct cm_core *c, uint32_t v, uint32_t *ret)
{
	if (c->handler && (v >> 28) == 0xF) {
		*ret = v;
		return 1;
	}
	c->t_bit = v & 1;
	c->pc = v & ~1u;
	return 0;
}

int cmx_bx_write_pc(struct cm_core *c, uint32_t v, uint32_t *ret)
{
	return bx_write_pc(c, v, ret);
}

int cmx_sp_ok(struct cms *s, struct cm_core *c, uint32_t v)
{
	if (!v8m(s) || (v & ~3u) >= sp_limit(c))
		return 1;
	cmx_fault(s, c, EXC_USAGEFAULT, UF_STKOF, "the stack pointer would be 0x%08" PRIx32 ", below %s 0x%08" PRIx32,
		  v & ~3u, on_psp(c) ? "PSPLIM" : "MSPLIM", sp_limit(c));
	return 0;
}

static int set_sp_checked(struct cms *s, struct cm_core *c, uint32_t v)
{
	if (!cmx_sp_ok(s, c, v))
		return -1;
	set_sp(c, v);
	return 0;
}

int cmx_set_sp(struct cms *s, struct cm_core *c, uint32_t v)
{
	return set_sp_checked(s, c, v);
}

void cmx_clear_exclusive(struct cm_core *c)
{
	c->excl = 0;
}

int cmx_privileged(const struct cm_core *c)
{
	return c->handler || !(c->control & 1);
}

void cmx_unpredictable(struct cms *s, struct cm_core *c, const struct cm_insn *i)
{
	char text[64];
	cm_text_line(i, c->ipc, text, sizeof text);
	fail(s, c, "%s (0x%0*" PRIx32 ") is UNPREDICTABLE in %s", text, i->size == 4 ? 8 : 4, i->enc,
	     s->m.arch == CM_V8M_MAIN ? "ARMv8-M" : v8m(s) ? "ARMv7-M" : "ARMv6-M");
}

/* ---- the instruction set (§3) ------------------------------------------------------------- */

static void nz(struct cm_core *c, uint32_t r)
{
	c->apsr = (c->apsr & ~(F_N | F_Z)) | (r & F_N) | (r ? 0 : F_Z);
}

static void setc(struct cm_core *c, unsigned carry)
{
	c->apsr = carry ? c->apsr | F_C : c->apsr & ~F_C;
}

/* AddWithCarry (ARMv6-M A2.2.1), the flags when set. */
static uint32_t addc(struct cm_core *c, uint32_t x, uint32_t y, unsigned cin, int set)
{
	uint64_t u = (uint64_t)x + y + cin;
	uint32_t r = (uint32_t)u;
	if (set) {
		int64_t sres = (int64_t)(int32_t)x + (int32_t)y + (int64_t)cin;
		nz(c, r);
		setc(c, (unsigned)(u >> 32));
		c->apsr = sres != (int32_t)r ? c->apsr | F_V : c->apsr & ~F_V;
	}
	return r;
}

static unsigned carry(const struct cm_core *c)
{
	return (c->apsr & F_C) != 0;
}

/* Shift_C (A2.2.2) of x by type (0 LSL, 1 LSR, 2 ASR, 3 ROR, 4 RRX) and
 * n: the result and the carry out (cin when n is 0). */
uint32_t cmx_shift(uint32_t x, int type, unsigned n, unsigned cin, unsigned *co)
{
	uint32_t r;
	*co = cin;
	if (type == 4) {
		*co = x & 1;
		return x >> 1 | (uint32_t)cin << 31;
	}
	if (n == 0)
		return x;
	switch (type) {
	case 0:
		r = n >= 32 ? 0 : x << n;
		*co = n > 32 ? 0 : (x >> (32 - n)) & 1;
		break;
	case 1:
		r = n >= 32 ? 0 : x >> n;
		*co = n > 32 ? 0 : (x >> (n - 1)) & 1;
		break;
	case 2:
		r = n >= 32 ? (uint32_t)((int32_t)x >> 31) : (uint32_t)((int32_t)x >> n);
		*co = n >= 32 ? x >> 31 : (x >> (n - 1)) & 1;
		break;
	default:
		n &= 31;
		r = n ? x >> n | x << (32 - n) : x;
		*co = r >> 31;
		break;
	}
	return r;
}

/* The 16-bit shifts by an immediate or a register: Shift_C, the carry set
 * when set (outside an IT block). */
static uint32_t shift_c(struct cm_core *c, int op, uint32_t x, unsigned n, int set)
{
	static const int8_t type[CM_IT] = {
		[CM_LSL_I] = 0, [CM_LSL_R] = 0, [CM_LSR_I] = 1, [CM_LSR_R] = 1, [CM_ASR_I] = 2, [CM_ASR_R] = 2,
		[CM_ROR] = 3,
	};
	unsigned co;
	uint32_t r = cmx_shift(x, type[op], n, carry(c), &co);
	if (set)
		setc(c, co);
	return r;
}

static int cond_holds(const struct cm_core *c, unsigned cond)
{
	unsigned n = (c->apsr & F_N) != 0, z = (c->apsr & F_Z) != 0, cc = (c->apsr & F_C) != 0,
		 v = (c->apsr & F_V) != 0;
	switch (cond) {
	case 0: return z;
	case 1: return !z;
	case 2: return cc;
	case 3: return !cc;
	case 4: return n;
	case 5: return !n;
	case 6: return v;
	case 7: return !v;
	case 8: return cc && !z;
	case 9: return !cc || z;
	case 10: return n == v;
	case 11: return n != v;
	case 12: return !z && n == v;
	case 13: return z || n != v;
	default: return 1;   /* AL: an IT block's */
	}
}

void cmx_nz(struct cm_core *c, uint32_t r) { nz(c, r); }
void cmx_setc(struct cm_core *c, unsigned co) { setc(c, co); }
unsigned cmx_carry(const struct cm_core *c) { return carry(c); }
uint32_t cmx_addc(struct cm_core *c, uint32_t x, uint32_t y, unsigned cin, int set)
{
	return addc(c, x, y, cin, set);
}
int cmx_cond(const struct cm_core *c, unsigned cond) { return cond_holds(c, cond); }

/* Is addr in a memory region (RAM or ROM: Normal memory, where ARMv8-M
 * allows unaligned accesses)? */
static int normal_memory(const struct cms *s, uint32_t addr)
{
	int r = cms_region_of(s, addr);
	return r >= 0 && s->m.regions[r].kind != CM_MEM_PERIPH;
}

/* An unaligned access, which ARMv8-M Main makes byte by byte with one
 * cycle more (§6), or faults: ARMv6-M's HardFault; ARMv8-M's UsageFault
 * UNALIGNED when the instruction may not, CCR.UNALIGN_TRP is set, or the
 * address is not Normal memory. 1 to go on byte by byte, -1 after the fault. */
static int unaligned_ok(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, int may, int load)
{
	if (!v8m(s)) {
		fault(s, c, "unaligned %s %s 0x%08" PRIx32, size_word(size), load ? "load from" : "store to", addr);
		return -1;
	}
	if (!may || (c->ccr & 8) || !normal_memory(s, addr) || !normal_memory(s, addr + size - 1)) {
		cmx_fault(s, c, EXC_USAGEFAULT, UF_UNALIGNED, "unaligned %s %s 0x%08" PRIx32, size_word(size),
			  load ? "load from" : "store to", addr);
		return -1;
	}
	return 1;
}

/* A load or store of one item: alignment, then the bus. 0, or -1 after
 * the fault. *cyc gets the access's extra cycles. */
static int load(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t *v, int *cyc,
		int may_unalign)
{
	int x;
	if (addr & (size - 1)) {
		if (unaligned_ok(s, c, addr, size, may_unalign, 1) < 0)
			return -1;
		if (mpu_refuses(s, c, addr, size, CM_MPU_READ)) {
			mem_fault(s, c, addr);
			return -1;
		}
		uint32_t w = 0;
		for (unsigned k = 0; k < size; k++) {
			uint32_t b;
			if (bus_read(s, c, addr + k, 1, &b, &x) != 0) {
				bus_fault(s, c, addr + k);
				return -1;
			}
			w |= b << (8 * k);
		}
		*v = w;
		*cyc += x + 1;
		return 0;
	}
	if (mpu_refuses(s, c, addr, size, CM_MPU_READ)) {
		mem_fault(s, c, addr);
		return -1;
	}
	if (bus_read(s, c, addr, size, v, &x) != 0) {
		bus_fault(s, c, addr);
		return -1;
	}
	*cyc += x;
	return 0;
}

static int store(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t v, int *cyc,
		 int may_unalign)
{
	int x;
	if (addr & (size - 1)) {
		if (unaligned_ok(s, c, addr, size, may_unalign, 0) < 0)
			return -1;
		if (mpu_refuses(s, c, addr, size, CM_MPU_WRITE)) {
			mem_fault(s, c, addr);
			return -1;
		}
		for (unsigned k = 0; k < size; k++)
			if (bus_write(s, c, addr + k, 1, (v >> (8 * k)) & 0xFF, &x, c->ipc) != 0) {
				bus_fault(s, c, addr + k);
				return -1;
			}
		*cyc += x + 1;
		return 0;
	}
	if (mpu_refuses(s, c, addr, size, CM_MPU_WRITE)) {
		mem_fault(s, c, addr);
		return -1;
	}
	if (bus_write(s, c, addr, size, v, &x, c->ipc) != 0) {
		bus_fault(s, c, addr);
		return -1;
	}
	*cyc += x;
	return 0;
}

int cmx_load(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t *v, int *cyc,
	     int unaligned)
{
	return load(s, c, addr, size, v, cyc, unaligned);
}

int cmx_store(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t v, int *cyc,
	      int unaligned)
{
	return store(s, c, addr, size, v, cyc, unaligned);
}

/* The words of LDM/STM/PUSH/POP: one cycle each in the base count, plus
 * each access's wait states and miss (not its cost: §6). */
static int load_multi(struct cms *s, struct cm_core *c, uint32_t addr, uint32_t *v, int *cyc)
{
	int x = 0;
	if (load(s, c, addr, 4, v, &x, 0) != 0)
		return -1;
	int r = cms_region_of(s, addr);
	*cyc += x - (r >= 0 ? (int)s->m.regions[r].cost - 2 : 0);
	return 0;
}

static int store_multi(struct cms *s, struct cm_core *c, uint32_t addr, uint32_t v, int *cyc)
{
	int x = 0;
	if (store(s, c, addr, 4, v, &x, 0) != 0)
		return -1;
	int r = cms_region_of(s, addr);
	*cyc += x - (r >= 0 ? (int)s->m.regions[r].cost - 2 : 0);
	return 0;
}

int cmx_load_multi(struct cms *s, struct cm_core *c, uint32_t addr, uint32_t *v, int *cyc)
{
	return load_multi(s, c, addr, v, cyc);
}

int cmx_store_multi(struct cms *s, struct cm_core *c, uint32_t addr, uint32_t v, int *cyc)
{
	return store_multi(s, c, addr, v, cyc);
}

static int privileged(const struct cm_core *c)
{
	return c->handler || !(c->control & 1);
}

static uint32_t mrs(const struct cms *s, const struct cm_core *c, unsigned sysm)
{
	uint32_t ipsr = c->handler ? c->ipsr : 0;
	switch (sysm) {
	case 0: return c->apsr;
	case 1: return c->apsr | ipsr;
	case 2: return c->apsr;
	case 3: return c->apsr | ipsr;
	case 5: return ipsr;
	case 6: return 0;   /* EPSR reads as zero */
	case 7: return ipsr;
	case 8: return c->msp;
	case 9: return c->psp;
	case 10: return c->msplim;
	case 11: return c->psplim;
	case 16: return c->primask;
	case 17: case 18: return c->basepri;
	case 19: return c->faultmask;
	default: return c->control & (v8m(s) && s->m.fpu ? 7u : 3u);   /* 20 */
	}
}

static void msr(struct cms *s, struct cm_core *c, unsigned sysm, uint32_t v)
{
	if (sysm <= 3) {
		c->apsr = v & (v8m(s) ? 0xF8000000u : 0xF0000000u);
		return;
	}
	if (!privileged(c))
		return;   /* unprivileged writes are ignored (B5.2.3) */
	uint8_t pm = prio_mask(s);
	switch (sysm) {
	case 8:
		c->msp = v & ~3u;
		if (!cms_in_threads(c, c->msp) && (c->msp > c->msp_top || c->msp_top == 0xFFFFFFFFu))
			c->msp_top = c->msp;
		cms_mark_msp(c, c->msp);
		break;
	case 9:
		c->psp = v & ~3u;
		if (c->psp_top == 0xFFFFFFFFu || c->psp > c->psp_top)
			c->psp_top = c->psp;
		if (c->psp < c->psp_min)
			c->psp_min = c->psp;
		break;
	case 10: c->msplim = v & ~7u; break;
	case 11: c->psplim = v & ~7u; break;
	case 16:
		c->primask = v & 1;
		break;
	case 17: c->basepri = (uint8_t)(v & pm); break;
	case 18:
		if ((v & pm) && (!c->basepri || (v & pm) < c->basepri))
			c->basepri = (uint8_t)(v & pm);
		break;
	case 19:
		if (exec_prio(c, 1) > -1 || !(v & 1))
			c->faultmask = v & 1;
		break;
	case 20:
		c->control = (uint8_t)((c->control & ~1u) | (v & 1));
		if (!c->handler)
			c->control = (uint8_t)((c->control & ~2u) | (v & 2));
		if (v8m(s) && s->m.fpu)
			c->control = (uint8_t)((c->control & ~CONTROL_FPCA) | (v & CONTROL_FPCA));
		break;
	default:
		break;
	}
}

static uint32_t rev16(uint32_t x)
{
	return (x & 0xFF00FF00u) >> 8 | (x & 0x00FF00FFu) << 8;
}

static void trace_snapshot(const struct cm_core *c, uint32_t *b)
{
	for (int k = 0; k < 13; k++)
		b[k] = c->r[k];
	b[13] = cms_sp(c);
	b[14] = c->r[14];
	b[15] = c->apsr;
	b[16] = c->primask;
	b[17] = c->control;
	for (int k = 0; k < 32; k++)
		b[18 + k] = c->s[k];
	b[50] = c->fpscr;
}

/* Branches, which an IT block allows as its last instruction only. */
static int is_branch(const struct cm_insn *i)
{
	switch (i->op) {
	case CM_B: case CM_B_W: case CM_BL: case CM_BX: case CM_BLX: case CM_TBB: case CM_TBH:
		return 1;
	case CM_ADD_HI: case CM_MOV_HI:
		return i->rd == 15;
	case CM_POP: case CM_LDM_W:
		return (i->list & 0x8000) != 0;
	case CM_LDR_W:
		return i->rd == 15;
	default:
		return 0;
	}
}

/* Executes one instruction of core c (§3). */
static int rom_service(struct cms *s, struct cm_core *c, uint32_t pc, unsigned n);

static void exec(struct cms *s, struct cm_core *c)
{
	uint32_t pc = c->pc;
	c->ipc = pc;
	c->faulted = 0;
	c->extra = 0;
	uint64_t t0 = c->t;
	uint32_t before[CMS_SNAP];
	if (s->trace) {
		trace_snapshot(c, before);
		s->ntw = 0;
	}
	if (!c->t_bit) {
		if (v8m(s))
			cmx_fault(s, c, EXC_USAGEFAULT, UF_INVSTATE, "an instruction with EPSR.T 0 (a branch to an "
				  "even address, or a frame's xPSR without T)");
		else
			fault(s, c, "an instruction in ARM state (EPSR.T is 0: a branch to an even address, or a "
			      "frame's xPSR without T)");
		return;
	}
	unsigned fx = 0;
	uint16_t hw1, hw2 = 0;
	s->ins_miss = 0;
	/* 2: the MPU refuses the fetch (§5.1), 1: the bus does */
	int bad = mpu_refuses(s, c, pc, 2, CM_MPU_EXEC) ? 2 : fetch16(s, pc, &hw1, &fx) != 0;
	if (!bad && cm_is32(hw1))
		bad = mpu_refuses(s, c, pc + 2, 2, CM_MPU_EXEC) ? 2 : fetch16(s, pc + 2, &hw2, &fx) != 0;
	if (bad == 2) {
		take_fault(s, c, EXC_MEMMANAGE, MM_IACCVIOL);   /* MMFAR is not written */
		return;
	}
	if (bad) {
		if (v8m(s)) {
			int r = cms_region_of(s, pc);
			if (r >= 0 && (s->m.regions[r].kind == CM_MEM_PERIPH || !s->m.regions[r].exec))
				take_fault(s, c, EXC_MEMMANAGE, MM_IACCVIOL);
			else
				take_fault(s, c, EXC_BUSFAULT, BF_IBUSERR);
		} else {
			hardfault(s, c);
		}
		return;
	}
	struct cm_insn i;
	cm_decode(hw1, hw2, &i);
	int itc = v8m(s) ? cm_it_cond(c->itstate) : -1;   /* the IT block's condition for it */
	c->itc = (int16_t)(v8m(s) ? cm_it_text_cond(c->itstate) : -1);
	if (i.op == CM_BKPT && rom_service(s, c, pc, (unsigned)i.imm))
		return;
	if (i.op == CM_BKPT) {
		cms_trace_event(s, c->id, c->t, "bkpt 0x%02x: the run stops", (unsigned)i.imm);
		s->stop = CMS_STOP_BREAK;
		s->stop_pc = pc;
		s->stop_core = c->id;
		return;
	}
	if (i.op == CM_UNDEF || i.arch > s->m.arch || i.op == CM_UDF || i.op == CM_UDF_W) {
		char text[64];
		cm_text_line(&i, pc, text, sizeof text);
		if (v8m(s))
			cmx_fault(s, c, EXC_USAGEFAULT, UF_UNDEFINSTR, "UNDEFINED instruction %s (0x%0*" PRIx32 ")%s",
				  i.op == CM_UNDEF ? "" : text, i.size == 4 ? 8 : 4, i.enc,
				  i.arch > s->m.arch ? ", not in ARMv7-M" : "");
		else
			fault(s, c, "UNDEFINED instruction %s (0x%0*" PRIx32 ")%s", i.op == CM_UNDEF ? "" : text,
			      i.size == 4 ? 8 : 4, i.enc, i.arch > s->m.arch ? ", not in ARMv6-M" : "");
		return;
	}
	/* in an IT block: no IT, CBZ, CBNZ or B<c>, an ARMv8 FP form that is
	 * unconditional, and a branch only as the block's last (A7.3.3) */
	int it_bad = itc >= 0 && (i.op == CM_IT || i.op == CM_CBZ || i.op == CM_CBNZ || i.op == CM_BCOND ||
				  i.op == CM_BCOND_W || i.op == CM_VSEL || i.op == CM_VMAXNM || i.op == CM_VMINNM ||
				  (i.op == CM_VRINT && i.fp <= CMFR_A) ||
				  (i.op == CM_VCVT_TOI && i.fp <= CMFR_A && i.fp != CMFR_Z) ||
				  (is_branch(&i) && (c->itstate & 7)));
	if (i.unpred || it_bad) {
		cmx_unpredictable(s, c, &i);
		return;
	}
	uint32_t next = pc + i.size;
	c->pc = next;
	uint8_t it_next = c->itstate;
	if (itc >= 0)
		cm_it_advance(&it_next);
	int taken = 0, cyc = (int)fx, do_ret = 0, do_svc = 0;
	if (itc >= 0 && !cond_holds(c, (unsigned)itc)) {
		/* its condition fails: one cycle, nothing else (§3.2) */
		c->itstate = it_next;
		c->cycles += 1 + fx;
		c->t += core_time(s, c, 1 + fx);
		if (s->prof)
			cms_prof_insn(s, c, &i, next, (int)fx);
		if (s->trace)
			cms_trace_insn(s, c, &i, t0, 1 + fx, before);
		return;
	}
	int sf = itc < 0;   /* the 16-bit forms set the flags outside an IT block only */
	uint32_t ret = 0;
	uint32_t a, b, r, v;
	unsigned rd = i.rd;
	switch (i.op) {
	case CM_LSL_I:
		if (i.imm == 0) {   /* MOVS Rd, Rm */
			r = c->r[i.rm];
			if (sf)
				nz(c, r);
			c->r[rd] = r;
			break;
		}
		/* fall through */
	case CM_LSR_I: case CM_ASR_I:
		r = shift_c(c, i.op, c->r[i.rm], (unsigned)i.imm, sf);
		if (sf)
			nz(c, r);
		c->r[rd] = r;
		break;
	case CM_ADD_R: c->r[rd] = addc(c, c->r[i.rn], c->r[i.rm], 0, sf); break;
	case CM_SUB_R: c->r[rd] = addc(c, c->r[i.rn], ~c->r[i.rm], 1, sf); break;
	case CM_ADD_I3: c->r[rd] = addc(c, c->r[i.rn], (uint32_t)i.imm, 0, sf); break;
	case CM_SUB_I3: c->r[rd] = addc(c, c->r[i.rn], ~(uint32_t)i.imm, 1, sf); break;
	case CM_MOV_I:
		c->r[rd] = (uint32_t)i.imm;
		if (sf)
			nz(c, c->r[rd]);
		break;
	case CM_CMP_I: addc(c, c->r[rd], ~(uint32_t)i.imm, 1, 1); break;
	case CM_ADD_I8: c->r[rd] = addc(c, c->r[rd], (uint32_t)i.imm, 0, sf); break;
	case CM_SUB_I8: c->r[rd] = addc(c, c->r[rd], ~(uint32_t)i.imm, 1, sf); break;
	case CM_AND: c->r[rd] &= c->r[i.rm]; if (sf) nz(c, c->r[rd]); break;
	case CM_EOR: c->r[rd] ^= c->r[i.rm]; if (sf) nz(c, c->r[rd]); break;
	case CM_ORR: c->r[rd] |= c->r[i.rm]; if (sf) nz(c, c->r[rd]); break;
	case CM_BIC: c->r[rd] &= ~c->r[i.rm]; if (sf) nz(c, c->r[rd]); break;
	case CM_MVN: c->r[rd] = ~c->r[i.rm]; if (sf) nz(c, c->r[rd]); break;
	case CM_TST: nz(c, c->r[rd] & c->r[i.rm]); break;
	case CM_LSL_R: case CM_LSR_R: case CM_ASR_R: case CM_ROR:
		r = shift_c(c, i.op, c->r[rd], c->r[i.rm] & 0xFF, sf);
		if (sf)
			nz(c, r);
		c->r[rd] = r;
		break;
	case CM_ADC: c->r[rd] = addc(c, c->r[rd], c->r[i.rm], carry(c), sf); break;
	case CM_SBC: c->r[rd] = addc(c, c->r[rd], ~c->r[i.rm], carry(c), sf); break;
	case CM_RSB: c->r[rd] = addc(c, ~c->r[i.rm], 0, 1, sf); break;
	case CM_CMP_R: addc(c, c->r[rd], ~c->r[i.rm], 1, 1); break;
	case CM_CMN: addc(c, c->r[rd], c->r[i.rm], 0, 1); break;
	case CM_MUL: c->r[rd] = c->r[rd] * c->r[i.rm]; if (sf) nz(c, c->r[rd]); break;
	case CM_ADD_HI:
		r = rget(c, rd) + rget(c, i.rm);
		if (rd == 15)
			c->pc = r & ~1u;
		else if (rd == 13 && set_sp_checked(s, c, r) != 0)
			return;
		else if (rd != 13)
			c->r[rd] = r;
		break;
	case CM_CMP_HI: addc(c, rget(c, rd), ~rget(c, i.rm), 1, 1); break;
	case CM_MOV_HI:
		r = rget(c, i.rm);
		if (rd == 15)
			c->pc = r & ~1u;
		else if (rd == 13 && set_sp_checked(s, c, r) != 0)
			return;
		else if (rd != 13)
			c->r[rd] = r;
		break;
	case CM_BX:
		do_ret = bx_write_pc(c, rget(c, i.rm), &ret);
		break;
	case CM_BLX:
		v = rget(c, i.rm);
		c->r[14] = next | 1;
		c->t_bit = v & 1;
		c->pc = v & ~1u;
		break;
	case CM_LDR_LIT:
		if (load(s, c, ((pc + 4) & ~3u) + (uint32_t)i.imm, 4, &v, &cyc, 1) != 0)
			return;
		c->r[rd] = v;
		break;
	case CM_STR_R: case CM_STRH_R: case CM_STRB_R: case CM_STR_I: case CM_STRH_I: case CM_STRB_I:
	case CM_STR_SP: {
		unsigned size = i.op == CM_STRH_R || i.op == CM_STRH_I ? 2
			      : i.op == CM_STRB_R || i.op == CM_STRB_I ? 1 : 4;
		a = rget(c, i.rn) + (i.op <= CM_LDRSH_R ? c->r[i.rm] : (uint32_t)i.imm);
		v = c->r[rd];
		if (size < 4)
			v &= size == 2 ? 0xFFFFu : 0xFFu;
		if (store(s, c, a, size, v, &cyc, 1) != 0)
			return;
		break;
	}
	case CM_LDRSB_R: case CM_LDR_R: case CM_LDRH_R: case CM_LDRB_R: case CM_LDRSH_R: case CM_LDR_I:
	case CM_LDRB_I: case CM_LDRH_I: case CM_LDR_SP: {
		unsigned size = i.op == CM_LDRH_R || i.op == CM_LDRH_I || i.op == CM_LDRSH_R ? 2
			      : i.op == CM_LDRB_R || i.op == CM_LDRB_I || i.op == CM_LDRSB_R ? 1 : 4;
		a = rget(c, i.rn) + (i.op <= CM_LDRSH_R ? c->r[i.rm] : (uint32_t)i.imm);
		if (load(s, c, a, size, &v, &cyc, 1) != 0)
			return;
		if (i.op == CM_LDRSB_R)
			v = (uint32_t)(int32_t)(int8_t)v;
		else if (i.op == CM_LDRSH_R)
			v = (uint32_t)(int32_t)(int16_t)v;
		c->r[rd] = v;
		break;
	}
	case CM_ADR: c->r[rd] = ((pc + 4) & ~3u) + (uint32_t)i.imm; break;
	case CM_ADD_RSP: c->r[rd] = cms_sp(c) + (uint32_t)i.imm; break;
	case CM_ADD_SP:
		if (set_sp_checked(s, c, cms_sp(c) + (uint32_t)i.imm) != 0)
			return;
		break;
	case CM_SUB_SP:
		if (set_sp_checked(s, c, cms_sp(c) - (uint32_t)i.imm) != 0)
			return;
		break;
	case CM_SXTH: c->r[rd] = (uint32_t)(int32_t)(int16_t)c->r[i.rm]; break;
	case CM_SXTB: c->r[rd] = (uint32_t)(int32_t)(int8_t)c->r[i.rm]; break;
	case CM_UXTH: c->r[rd] = c->r[i.rm] & 0xFFFF; break;
	case CM_UXTB: c->r[rd] = c->r[i.rm] & 0xFF; break;
	case CM_REV:
		b = c->r[i.rm];
		c->r[rd] = b >> 24 | (b >> 8 & 0xFF00) | (b << 8 & 0xFF0000) | b << 24;
		break;
	case CM_REV16: c->r[rd] = rev16(c->r[i.rm]); break;
	case CM_REVSH:
		c->r[rd] = (uint32_t)(int32_t)(int16_t)(uint16_t)((c->r[i.rm] & 0xFF) << 8 | (c->r[i.rm] >> 8 & 0xFF));
		break;
	case CM_PUSH: {
		unsigned n = 0;
		for (unsigned k = 0; k < 16; k++)
			n += (i.list >> k) & 1;
		a = cms_sp(c) - 4 * n;
		if (!cmx_sp_ok(s, c, a))
			return;
		uint32_t at = a;
		for (unsigned k = 0; k < 16; k++)
			if (i.list & (1u << k)) {
				if (store_multi(s, c, at, c->r[k], &cyc) != 0)
					return;
				at += 4;
			}
		set_sp(c, a);
		break;
	}
	case CM_POP: {
		a = cms_sp(c);
		uint32_t vals[16], at = a;
		for (unsigned k = 0; k < 16; k++)
			if (i.list & (1u << k)) {
				if (load_multi(s, c, at, &vals[k], &cyc) != 0)
					return;
				at += 4;
			}
		for (unsigned k = 0; k < 15; k++)
			if (i.list & (1u << k))
				c->r[k] = vals[k];
		set_sp(c, at);
		if (i.list & 0x8000)
			do_ret = bx_write_pc(c, vals[15], &ret);
		break;
	}
	case CM_STM: {
		a = c->r[i.rn];
		uint32_t at = a;
		for (unsigned k = 0; k < 8; k++)
			if (i.list & (1u << k)) {
				if (store_multi(s, c, at, c->r[k], &cyc) != 0)
					return;
				at += 4;
			}
		c->r[i.rn] = at;
		break;
	}
	case CM_LDM: {
		a = c->r[i.rn];
		uint32_t vals[8], at = a;
		for (unsigned k = 0; k < 8; k++)
			if (i.list & (1u << k)) {
				if (load_multi(s, c, at, &vals[k], &cyc) != 0)
					return;
				at += 4;
			}
		for (unsigned k = 0; k < 8; k++)
			if (i.list & (1u << k))
				c->r[k] = vals[k];
		if (!(i.list & (1u << i.rn)))
			c->r[i.rn] = at;
		break;
	}
	case CM_CPS:
		if (privileged(c)) {
			if (i.imm & 2)
				c->primask = i.cond;
			if ((i.imm & 1) && (!i.cond || exec_prio(c, 1) > -1))
				c->faultmask = i.cond;
		}
		break;
	case CM_NOP: case CM_YIELD: case CM_HINT: case CM_DSB: case CM_DMB: case CM_ISB:
		break;
	case CM_SEV:
		for (int k = 0; k < s->m.ncores; k++)
			set_event(s, &s->core[k]);
		break;
	case CM_WFE:
		if (c->event) {
			c->event = 0;
			break;
		}
		c->state = CS_WFE;
		break;
	case CM_WFI:
		c->state = CS_WFI;
		break;
	case CM_BCOND:
		if (cond_holds(c, i.cond)) {
			taken = 1;
			c->pc = pc + 4 + (uint32_t)i.imm;
		}
		break;
	case CM_B:
		c->pc = pc + 4 + (uint32_t)i.imm;
		break;
	case CM_BL:
		c->r[14] = next | 1;
		c->pc = pc + 4 + (uint32_t)i.imm;
		break;
	case CM_CBZ: case CM_CBNZ:
		if ((c->r[i.rn] == 0) == (i.op == CM_CBZ)) {
			taken = 1;
			c->pc = pc + 4 + (uint32_t)i.imm;
		}
		break;
	case CM_IT:
		cm_it_start(&it_next, &i);
		break;
	case CM_SVC: {
		/* SVCall, unless the execution priority is too high: then a
		 * HardFault (B1.5.6) */
		if (group_of(c, prio_of(c, EXC_SVC)) >= exec_prio(c, 1)) {
			fault(s, c, "SVC %d at execution priority %d (SVCall's is %d)", (int)i.imm,
			      exec_prio(c, 1), prio_of(c, EXC_SVC));
			return;
		}
		do_svc = 1;
		break;
	}
	case CM_MRS: c->r[rd] = mrs(s, c, (unsigned)i.imm); break;
	case CM_MSR: msr(s, c, (unsigned)i.imm, c->r[i.rn]); break;
	default: {
		struct cm_xs x = {0, 0, 0, 0, next};
		if (i.op >= CM_VADD)
			cms_exec_fp(s, c, &i, &x);
		else
			cms_exec_t32(s, c, &i, &x);
		cyc += x.cyc;
		taken |= x.taken;
		if (x.do_ret) {
			do_ret = 1;
			ret = x.ret;
		}
		break;
	}
	}
	if (c->faulted || s->stop != CMS_RUNNING)
		return;
	c->itstate = it_next;
	int sum = (int)cm_cycles(&i, taken) + cyc + c->extra;
	unsigned total = sum > 0 ? (unsigned)sum : 0;
	/* the instruction's own cycles come first, then an exception return
	 * or the SVC's entry (§4) */
	c->cycles += total;
	c->t += core_time(s, c, total);
	if (s->prof)
		cms_prof_insn(s, c, &i, next, cyc);
	if (s->trace)
		cms_trace_insn(s, c, &i, t0, total, before);
	if (do_ret) {
		exc_return(s, c, ret);
	} else if (do_svc) {
		cms_trace_event(s, c->id, c->t, "svc %d", (int)i.imm);
		enter(s, c, EXC_SVC, next, 0);
	} else if (i.op == CM_WFI || (i.op == CM_WFE && c->state == CS_WFE)) {
		/* WFI and WFE take their two cycles, then sleep (§7) */
		if (s->sleep_sig)
			simc_record(&s->sc.tl, c->t, CM_SIG_SLEEP + c->id, 1);
		cms_trace_event(s, c->id, c->t, "%s: asleep", i.op == CM_WFI ? "wfi" : "wfe");
	}
}

/* ---- the pins (§8) ------------------------------------------------------------------------------ */

int cms_pin_logic(const struct cms *s, int pin)
{
	return pin >= 0 && pin < s->m.npins && s->level[pin] == SIMC_HIGH;
}

int cms_pin_level(const struct cms *s, int pin)
{
	return pin >= 0 && pin < s->m.npins ? s->level[pin] : SIMC_Z;
}

int cms_pin_model_drive(const struct cms *s, int pin)
{
	return pin >= 0 && pin < s->m.npins ? s->pdrive[pin] : SIMC_Z;
}

int cms_core_rv(const struct cms *s, int core)
{
	return core >= 0 && core < s->m.ncores && s->core[core].rv != 0;
}

int cms_core_held(const struct cms *s, int core)
{
	return core >= 0 && core < s->m.ncores && s->core[core].state == CS_HELD;
}

int cms_ncores(const struct cms *s)
{
	return s->m.ncores;
}

void cms_pins_update(struct cms *s, uint64_t t)
{
	/* the script's I2C bus (sim_cm_i2c.c): its two pins are open-drain lines
	 * with pull-ups, low while the part, the script or a device pulls */
	int bus_sda = 0, bus_scl = 0, bus = cms_i2c_lines(s, t, &bus_sda, &bus_scl);
	for (int p = 0; p < s->m.npins; p++) {
		if (s->hold >> p & 1)
			continue;   /* the running instruction's, at its end (§8) */
		uint8_t lv = s->pdrive[p] != SIMC_Z ? s->pdrive[p] : s->drive[p];
		if (bus && (p == s->bus_sda || p == s->bus_scl))
			lv = (p == s->bus_sda ? bus_sda : bus_scl) ? SIMC_HIGH : SIMC_LOW;
		else if (s->pdrive[p] != SIMC_Z && s->drive[p] != SIMC_Z && !(s->warned & ((uint64_t)1 << p))) {
			s->warned |= (uint64_t)1 << p;
			warning_plain("at cycle %" PRIu64 ": %s is driven by the part and by the script; the "
				      "part wins", t, s->m.pin_names[p]);
		}
		if (lv == s->level[p])
			continue;
		int old = s->level[p] == SIMC_HIGH;
		s->level[p] = lv;
		simc_record(&s->sc.tl, t, p, lv);
		if (old != (lv == SIMC_HIGH))
			simc_uart_pin(&s->sc, p, t, lv == SIMC_HIGH);
		/* every change, z included: a pad's pull makes z a level of its
		 * own for the models (docs/sim_rp2.md §5) */
		for (int k = 0; k < s->m.nperiphs; k++)
			if (s->periph[k].ops->pin_changed)
				s->periph[k].ops->pin_changed(&s->periph[k], p, lv == SIMC_HIGH, t);
	}
}

void cms_pin_drive(struct cms *s, int pin, int drive)
{
	if (pin < 0 || pin >= s->m.npins || s->pdrive[pin] == drive)
		return;
	s->pdrive[pin] = (uint8_t)drive;
	if (s->in_insn) {
		s->pins_dirty = 1;   /* at the end of the storing instruction */
		s->dirty |= (uint64_t)1 << pin;
	}
	else
		cms_pins_update(s, s->now);
}

/* ---- the run (§7) --------------------------------------------------------------------------------- */

void cms_exact(struct cms_periph *p, int on)
{
	uint32_t bit = 1u << p->index;
	if (on && p->ops->next && p->ops->advance) {
		p->s->exact |= bit;
		p->s->idle &= ~bit;
	} else {
		p->s->exact &= ~bit;
		p->s->idle |= bit;
	}
}

uint64_t cms_now(const struct cms *s) { return s->now; }
uint64_t cms_clock(const struct cms *s) { return s->m.clock_hz; }

static struct cm_core *cur_core(struct cms *s)
{
	return &s->core[s->stop_core < s->m.ncores ? s->stop_core : 0];
}

static void apply_events(struct cms *s, uint64_t upto)
{
	static const char *const lv[3] = {"low", "high", "z"};
	while (s->sc.nextev < s->sc.nev && s->sc.ev[s->sc.nextev].t <= upto) {
		const struct simc_ev *e = &s->sc.ev[s->sc.nextev++];
		if (e->kind == SIMC_EV_MEM) {
			for (uint32_t k = 0; k < e->n; k++)
				cms_poke(s, e->addr + k, e->val[k]);
			cms_trace_event(s, 0, e->t, "mem 0x%08" PRIx32 ": %u byte%s (script)", e->addr, e->n,
					e->n == 1 ? "" : "s");
		} else if (e->kind == SIMC_EV_EXT) {
			if (e->ext == 1) {
				for (int k = 0; k < s->m.ncores; k++)
					s->core[k].pend_nmi = 1;
				cms_trace_event(s, 0, e->t, "nmi (script)");
			} else if (e->ext == CMS_EV_I2C) {
				cms_i2c_event(s, e);
			} else if (e->ext == CMS_EV_USBJTAG) {
				cms_esp_event(s, e);
			} else {
				cms_irq_pulse(s, e->x);
				cms_trace_event(s, 0, e->t, "irq %d (script)", (int)e->x);
			}
		} else {
			s->drive[e->pin] = e->level;
			cms_trace_event(s, 0, e->t, "%s %s (script)", s->m.pin_names[e->pin], lv[e->level]);
			cms_pins_update(s, e->t);
		}
	}
}

static void periph_advance(struct cms *s, uint64_t t)
{
	for (int k = 0; k < s->m.nperiphs; k++)
		if (s->periph[k].ops->advance && !(s->idle >> k & 1))
			s->periph[k].ops->advance(&s->periph[k], t);
}

static uint64_t periph_next(struct cms *s)
{
	uint64_t n = UINT64_MAX;
	for (int k = 0; k < s->m.nperiphs; k++)
		if (s->periph[k].ops->next) {
			uint64_t t = s->periph[k].ops->next(&s->periph[k]);
			if (t < n)
				n = t;
		}
	return n;
}

/* The exact models (§8): the time of the earliest of their next events. */
static uint64_t exact_next(struct cms *s)
{
	uint64_t n = UINT64_MAX;
	for (int k = 0; k < s->m.nperiphs; k++) {
		if (!(s->exact >> k & 1))
			continue;
		struct cms_periph *p = &s->periph[k];
		uint64_t t = p->ops->next(p);
		if (t < n)
			n = t;
	}
	return n;
}

/* A step of the peripherals alone, at time t: the script's events up to
 * it, then every model's clock run to it. */
static void exact_step(struct cms *s, uint64_t t)
{
	if (t > s->now)
		s->now = t;
	apply_events(s, t);
	periph_advance(s, t);
}

/* The exact models' events before t1, the end of the instruction just
 * executed, each at its time; the pins the instruction drove are held
 * back until its end, where the timeline records them. */
static void exact_until(struct cms *s, uint64_t t1)
{
	s->hold = s->dirty;
	for (;;) {
		uint64_t t = exact_next(s);
		if (t >= t1 || s->stop != CMS_RUNNING)
			break;
		exact_step(s, t);
	}
	s->hold = 0;
}

static int asleep(const struct cm_core *c)
{
	return c->state == CS_WFI || c->state == CS_WFE || c->state == CS_OFF || c->state == CS_GATED;
}

/* The core that steps next: the earliest, a running one before a
 * sleeping one at the same time; NULL when none can. */
static struct cm_core *pick(struct cms *s)
{
	struct cm_core *best = NULL;
	for (int k = 0; k < s->m.ncores; k++) {
		struct cm_core *c = &s->core[k];
		if (c->state == CS_HELD || c->state == CS_LOCKUP)
			continue;
		if (!best || c->t < best->t || (c->t == best->t && asleep(best) && !asleep(c)))
			best = c;
	}
	return best;
}

/* Whether a sleeping core wakes (§7), and why. */
static int wakes(struct cms *s, struct cm_core *c)
{
	if (c->state == CS_OFF || c->state == CS_GATED)
		return 0;   /* only its waking model's cms_power_up or cms_core_ungate ends it */
	if (c->rv)   /* h3.block also ends at an unblock (docs/sim_rv32.md §7) */
		return (c->state == CS_WFE && c->event) || cms_rv_pending(s, c, 1) != 0;
	if (c->state == CS_WFE && c->event)
		return 1;
	/* an exception that would preempt with PRIMASK clear wakes WFI */
	if (c->state == CS_WFI)
		return preempting(s, c, 0) != 0;
	return preempting(s, c, 1) != 0;
}

static void sleep_on(struct cms *s, struct cm_core *c)
{
	uint64_t next = s->sc.until;
	if (s->sc.nextev < s->sc.nev && s->sc.ev[s->sc.nextev].t < next)
		next = s->sc.ev[s->sc.nextev].t;
	uint64_t t = periph_next(s);
	if (t < next)
		next = t;
	t = st_next(s, c);
	if (t < next)
		next = t;
	/* another core that runs, or sleeps with a wake already pending (it
	 * steps first at its time): what it does may wake this one */
	for (int k = 0; k < s->m.ncores; k++)
		if (&s->core[k] != c && s->core[k].t < next && (s->core[k].state == CS_RUN ||
		    (asleep(&s->core[k]) && wakes(s, &s->core[k]))))
			next = s->core[k].t;
	if (next <= c->t)
		next = c->t + 1;
	if (c->state == CS_OFF)
		c->off += next - c->t;   /* powered down: neither executed nor asleep */
	else
		c->asleep += next - c->t;
	c->t = next;
}

enum cms_stop cms_step(struct cms *s)
{
	if (s->stop != CMS_RUNNING)
		return s->stop;
	struct cm_core *c = pick(s);
	if (s->exact) {
		uint64_t t = exact_next(s);
		if (t < (c ? c->t : s->sc.until)) {
			exact_step(s, t);   /* an exact model's event before this core's step */
			return s->stop;
		}
	}
	if (!c) {
		s->now = s->sc.until;
		s->stop = CMS_STOP_UNTIL;
		return s->stop;
	}
	s->cur = c->id;
	if (c->t > s->now)
		s->now = c->t;
	apply_events(s, s->now);
	periph_advance(s, s->now);
	if (s->stop != CMS_RUNNING)
		return s->stop;   /* a model stopped the run (the watchdog's BOOTSEL boot) */
	st_advance(s, c, c->t);
	if (c->state == CS_RUN) {
		int e = c->rv ? cms_rv_pending(s, c, 0) : preempting(s, c, 1);
		if (e && c->rv) {
			cms_rv_interrupt(s, c, e);
		} else if (e) {
			enter(s, c, e, c->pc, 0);
		} else {
			s->in_insn = 1;
			s->dirty = 0;
			uint64_t t0 = c->t;
			if (c->rv)
				cms_rv_exec(s, c);
			else
				exec(s, c);
			if (s->maskrom)
				cms_maskrom_step(s, c->ipc, c->pc);
			s->in_insn = 0;
			if (s->exact)
				exact_until(s, c->t);
			if (s->pins_dirty) {
				s->pins_dirty = 0;
				cms_pins_update(s, c->t > t0 ? c->t : t0);
			}
		}
	} else if (wakes(s, c)) {
		if (c->state == CS_WFE)
			c->event = 0;
		c->state = CS_RUN;
		if (s->sleep_sig)
			simc_record(&s->sc.tl, c->t, CM_SIG_SLEEP + c->id, 0);
		char name[40];
		int e = c->rv ? 0 : best_pending(s, c);
		cms_trace_event(s, c->id, c->t, "wake (%s)", c->rv ? (cms_rv_pending(s, c, 1) ?
				"an interrupt is pending" : "unblock") :
				e ? cms_exc_name(s, e, name, sizeof name) : "event");
	} else {
		sleep_on(s, c);
	}
	return s->stop;
}

static uint64_t min_t(struct cms *s)
{
	struct cm_core *c = pick(s);
	return c ? c->t : UINT64_MAX;
}

enum cms_stop cms_run(struct cms *s)
{
	return cms_run_hook(s, NULL, NULL);
}

enum cms_stop cms_run_hook(struct cms *s, int (*after)(void *ctx), void *ctx)
{
	while (s->stop == CMS_RUNNING) {
		uint64_t t = min_t(s);
		if (t >= s->sc.until && !(s->exact && exact_next(s) < s->sc.until)) {
			s->now = t == UINT64_MAX ? s->sc.until : t;
			s->stop = CMS_STOP_UNTIL;
			break;
		}
		cms_step(s);
		if (after && s->stop == CMS_RUNNING && after(ctx))
			return CMS_RUNNING;   /* the gdb stub's breakpoint (docs/debug.md §9) */
	}
	if (s->now < s->sc.until && s->stop == CMS_STOP_UNTIL)
		s->now = s->sc.until;
	simc_uart_finish(&s->sc, s->now);
	return s->stop;
}

/* ---- construction and reset (§4) ------------------------------------------------------------------ */

static void core_reset(struct cms *s, struct cm_core *c, int id)
{
	uint64_t t = c->t, cycles = c->cycles, sl = c->asleep, taken = c->taken, tails = c->tails;
	uint64_t off = c->off, cn = c->clk_num, cd = c->clk_den;
	unsigned md = c->max_depth;
	uint32_t mt = c->msp_top, mm = c->msp_min, pt = c->psp_top, pm = c->psp_min;
	uint32_t tl = c->tstk_lo, th = c->tstk_hi, tm = c->tsp_min;
	memset(c, 0, sizeof *c);
	c->id = (uint8_t)id;
	c->t = t, c->cycles = cycles, c->asleep = sl, c->taken = taken, c->tails = tails;
	c->off = off, c->clk_num = cn, c->clk_den = cd;
	c->max_depth = md;
	c->msp_top = mt, c->msp_min = mm, c->psp_top = pt, c->psp_min = pm;
	c->tstk_lo = tl, c->tstk_hi = th, c->tsp_min = tm;
	c->st_t = t;
	c->vtor = s->m.boot;
	c->state = CS_HELD;
	c->rv = s->m.rv[id];
	if (c->rv) {
		cms_rv_reset(s, c);
		if (s->prof)
			cms_prof_reset(s, id);   /* the open calls end with the reset */
		return;
	}
	if (s->m.arch >= CM_V7EM) {
		/* STKALIGN; bit 0 is RES1 on ARMv8-M, NONBASETHRDENA (0) on ARMv7-M */
		c->ccr = s->m.arch == CM_V8M_MAIN ? 0x201 : 0x200;
		if (s->m.fpu)
			c->fpccr = FPCCR_ASPEN | FPCCR_LSPEN;
		c->cpacr = s->m.rom ? s->m.rom_cpacr & cpacr_bits(s) : 0;   /* the boot ROM's (§2.3) */
	}
	if (s->prof)
		cms_prof_reset(s, id);
}

static void periph_reset(struct cms *s)
{
	cms_set_core_clock(s, s->m.core_hz ? s->m.core_hz : s->m.clock_hz);
	for (int k = 0; k < s->m.nperiphs; k++)
		if (s->periph[k].ops->reset)
			s->periph[k].ops->reset(&s->periph[k]);
	for (int p = 0; p < CM_MAX_PINS; p++)
		s->pdrive[p] = SIMC_Z;
	memset(s->irq_line, 0, sizeof s->irq_line);
	cms_pins_update(s, s->now);
}

/* Does the image hold the second stage (any byte of it loaded)? */
static int stage2_loaded(const struct cms *s)
{
	for (uint32_t k = 0; k < s->m.stage2_size; k++) {
		int r = cms_region_of(s, s->m.stage2_at + k);
		if (r >= 0 && s->loaded[r] && s->loaded[r][s->m.stage2_at + k - s->m.regions[r].base])
			return 1;
	}
	return 0;
}

/* The boot ROM's start (docs/sim_rp2.md §2.1): the second stage's CRC-32
 * checked as the boot ROM does, its bytes copied to stage2_load, core 0
 * called there in Thumb state with lr 0 (enter the program), its stack
 * below the copy and VTOR at the boot ROM's table, 0. */
static int boot_rom(struct cms *s)
{
	uint32_t n = s->m.stage2_size, at = s->m.stage2_at, to = s->m.stage2_load;
	uint8_t b[1024];
	assert(n >= 4 && n <= sizeof b);
	for (uint32_t k = 0; k < n; k++)
		b[k] = cms_peek(s, at + k);
	uint32_t want = crc32_mpeg2(b, n - 4);
	uint32_t got = (uint32_t)b[n - 4] | (uint32_t)b[n - 3] << 8 | (uint32_t)b[n - 2] << 16 |
		       (uint32_t)b[n - 1] << 24;
	if (s->m.stage2_crc && want != got) {
		error_plain("the boot ROM refuses the image: the CRC-32 of the %u bytes at 0x%08" PRIx32
			    " is 0x%08" PRIx32 ", and the second stage's last four bytes hold 0x%08" PRIx32
			    "; the %s would come up as a USB drive instead (BOOTSEL)", n - 4, at, want, got,
			    s->m.name);
		return -1;
	}
	for (uint32_t k = 0; k < n; k++)
		if (cms_poke(s, to + k, b[k]) != 0) {
			error_plain("the second stage's copy at 0x%08" PRIx32 " is in no memory of the %s",
				    to + k, s->m.name);
			return -1;
		}
	struct cm_core *c = &s->core[0];
	c->state = CS_RUN;
	c->r[14] = 0;              /* the boot ROM's call: enter the program when done */
	c->msp = to;               /* the model's: below the copy */
	c->pc = to;
	c->ipc = c->pc;
	c->t_bit = 1;
	c->vtor = 0;               /* the boot ROM's own table, until the second stage sets VTOR */
	if (c->msp_top == 0xFFFFFFFFu || c->msp > c->msp_top)
		c->msp_top = c->msp;
	s->booted_rom = 1;
	s->stage2_crc = got;
	return 0;
}

/* ---- the boot ROM's stand-in (docs/sim_rp2.md §2.3) ------------------------------------- */

/* Its two functions, each `bkpt #n ; bx lr` (n the service), and its tables. */
#define ROM_LOOKUP 0x0100
#define ROM_BOOTSEL 0x0104
#define ROM_FUNCS 0x0110
#define ROM_DATA 0x0130
#define ROM_TABLE_MAX 64          /* entries the lookup looks through */
enum { ROM_SVC_LOOKUP = 1, ROM_SVC_BOOTSEL = 2 };

static void rom_put16(uint8_t *b, uint32_t at, uint32_t v)
{
	b[at] = (uint8_t)v;
	b[at + 1] = (uint8_t)(v >> 8);
}

static uint32_t rom_get16(const uint8_t *b, uint32_t at)
{
	return (uint32_t)(b[at] | b[at + 1] << 8);
}

/* Its contents: the magic, the well-known pointers after rom_table (with
 * flags: the lookup; without: the data table, then the lookup), the
 * function table with the reboot into BOOTSEL ('R' 'B' entered by
 * rom_flags; without flags 'U' 'B'), and the two functions. */
static void rom_fill(struct cms *s)
{
	const struct cm_machine *m = &s->m;
	uint8_t *b = s->mem[m->rom - 1];
	memset(b, 0, m->regions[m->rom - 1].size);
	memcpy(b + m->rom_at, m->rom_magic, 3);
	rom_put16(b, ROM_LOOKUP, 0xBE00 | ROM_SVC_LOOKUP);
	rom_put16(b, ROM_LOOKUP + 2, 0x4770);
	rom_put16(b, ROM_BOOTSEL, 0xBE00 | ROM_SVC_BOOTSEL);
	rom_put16(b, ROM_BOOTSEL + 2, 0x4770);
	rom_put16(b, m->rom_table, ROM_FUNCS);
	if (m->rom_flags) {
		rom_put16(b, m->rom_table + 2, ROM_LOOKUP | 1);
		rom_put16(b, ROM_FUNCS, 'R' | 'B' << 8);
		rom_put16(b, ROM_FUNCS + 2, m->rom_flags);
		for (uint32_t k = 0; k < (uint32_t)__builtin_popcount(m->rom_flags); k++)
			rom_put16(b, ROM_FUNCS + 4 + 2 * k, ROM_BOOTSEL | 1);
	} else {
		rom_put16(b, m->rom_table + 2, ROM_DATA);
		rom_put16(b, m->rom_table + 4, ROM_LOOKUP | 1);
		rom_put16(b, ROM_FUNCS, 'U' | 'B' << 8);
		rom_put16(b, ROM_FUNCS + 2, ROM_BOOTSEL | 1);
	}
}

/* The lookup: the table at p (with flags, the one the pointer at rom_table
 * names) for code, entries (code, address) or (code, flags, an address per
 * flag set; the one of the lowest flag of mask that is set). 0 when it is
 * not there. */
static uint32_t rom_lookup(const struct cms *s, uint32_t p, uint32_t code, uint32_t mask)
{
	const uint8_t *b = s->mem[s->m.rom - 1];
	for (int k = 0; k < ROM_TABLE_MAX && p + 8 <= CM_ROM_SIZE; k++) {
		uint32_t e = rom_get16(b, p);
		if (!e)
			break;
		if (!s->m.rom_flags) {
			if (e == code)
				return rom_get16(b, p + 2);
			p += 4;
			continue;
		}
		uint32_t f = rom_get16(b, p + 2), match = f & mask;
		if (e == code && match) {
			uint32_t low = match & (~match + 1);
			return rom_get16(b, p + 4 + 2 * (uint32_t)__builtin_popcount(f & (low - 1)));
		}
		p += 4 + 2 * (uint32_t)__builtin_popcount(f);
	}
	return 0;
}

/* A bkpt at pc: the stand-in's function n (1: done, the run going on or
 * stopped by it), or 0 when pc is not in the stand-in. */
static int rom_service(struct cms *s, struct cm_core *c, uint32_t pc, unsigned n)
{
	if (!s->m.rom || cms_region_of(s, pc) != s->m.rom - 1)
		return 0;
	uint32_t *r = c->r;
	if (n == ROM_SVC_LOOKUP) {
		int flags = s->m.rom_flags != 0;
		uint32_t table = flags ? rom_get16(s->mem[s->m.rom - 1], s->m.rom_table) : r[0];
		uint32_t code = flags ? r[0] : r[1];
		if (table >= CM_ROM_SIZE) {
			fail(s, c, "the boot ROM's lookup was given the table 0x%08" PRIx32 ", which is not in the "
			     "boot ROM", table);
			return 1;
		}
		r[0] = rom_lookup(s, table, code, flags ? r[1] : 0);
		cms_trace_event(s, c->id, c->t, "the boot ROM's lookup of '%c%c': 0x%04" PRIx32,
				(int)(code & 0x7F), (int)(code >> 8 & 0x7F), r[0]);
	} else if (n == ROM_SVC_BOOTSEL) {
		if (s->m.rom_cpacr && (c->cpacr & s->m.rom_cpacr) != s->m.rom_cpacr) {
			/* the ROM's reboot starts with RCP instructions (its canary):
			 * with CP7 off in CPACR, the NOCP UsageFault at its first */
			cmx_fault(s, c, EXC_USAGEFAULT, UF_NOCP, "the boot ROM's reboot runs RCP "
				  "instructions, and CPACR 0x%08" PRIx32 " lacks 0x%08" PRIx32, c->cpacr,
				  s->m.rom_cpacr);
			return 1;
		}
		if (s->m.rom_flags && (r[0] & 0xF) != 2) {
			fail(s, c, "the boot ROM's reboot(0x%08" PRIx32 ", ...) is of type %" PRIu32 "; the "
			     "simulator models only BOOTSEL (2)", r[0], r[0] & 0xF);
			return 1;
		}
		if (s->m.rom_flags && !(r[0] & 0x100)) {
			/* without NO_RETURN_ON_SUCCESS the ROM arms the watchdog and
			 * returns BOOTROM_OK: the reboot comes delay_ms later (§2.3) */
			if (rp2_watchdog_reboot(s, r[1], r[2], r[3]) != 0) {
				fail(s, c, "the boot ROM's reboot(0x%08" PRIx32 ", %" PRIu32 ", ...) arms the "
				     "watchdog, and the machine has no RP2350 watchdog", r[0], r[1]);
				return 1;
			}
			memcpy(s->armed_args, r, sizeof s->armed_args);
			s->narmed++;
			r[0] = 0;
			cms_trace_event(s, c->id, c->t, "the boot ROM's reboot into BOOTSEL armed: the watchdog in "
					"%" PRIu32 " ms", s->armed_args[1]);
			c->pc = pc + 2;
			c->cycles += 1;
			c->t += core_time(s, c, 1);
			return 1;
		}
		s->bootsel_t = c->t;
		memcpy(s->bootsel_args, r, sizeof s->bootsel_args);
		s->stop = CMS_STOP_BOOTSEL;
		s->stop_pc = pc;
		s->stop_core = c->id;
		cms_trace_event(s, c->id, c->t, "the boot ROM's reboot into BOOTSEL: the run stops");
		return 1;
	} else {
		fail(s, c, "bkpt #%u in the boot ROM, which the stand-in has no function for", n);
		return 1;
	}
	c->pc = pc + 2;
	c->cycles += 1;
	c->t += core_time(s, c, 1);
	return 1;
}

static uint32_t peek32(const struct cms *s, uint32_t a)
{
	return (uint32_t)cms_peek(s, a) | (uint32_t)cms_peek(s, a + 1) << 8 |
	       (uint32_t)cms_peek(s, a + 2) << 16 | (uint32_t)cms_peek(s, a + 3) << 24;
}

/* The boot ROM's search for an image's metadata (docs/sim_rp2.md §2.2):
 * the first block within imagedef_scan bytes at imagedef_at, word-aligned,
 * that parses (the start marker, items to a LAST item whose size is
 * theirs, the link, the end marker) and holds an IMAGE_TYPE item of an
 * executable for Arm (and an ENTRY_POINT or VECTOR_TABLE item it follows).
 * 0 with *at the block, or -1. */
static int find_imagedef(const struct cms *s, uint32_t *at, uint32_t *vt, uint32_t *pc, uint32_t *sp,
			 int *entry, unsigned cpu)
{
	uint32_t base = s->m.imagedef_at, end = base + s->m.imagedef_scan;
	for (uint32_t b = base; b + 20 <= end; b += 4) {
		if (peek32(s, b) != 0xFFFFDED3u)
			continue;
		uint32_t p = b + 4, words = 0, type = 0, have_type = 0;
		*entry = 0;
		*vt = s->m.boot;
		int ok = 0;
		while (p + 12 <= end) {
			uint32_t h = peek32(s, p), ty = h & 0x7F, big = h & 0x80;
			uint32_t size = big ? (h >> 8) & 0xFFFF : (h >> 8) & 0xFF;
			if (ty == 0x7F && big) {
				ok = size == words && peek32(s, p + 8) == 0xAB123579u;
				break;
			}
			if (!size)
				break;
			if (h == (0x42u | 1u << 8 | (h & 0xFFFF0000u))) {
				type = h >> 16;
				have_type = 1;
			} else if ((h & 0xFFFF) == (0x44u | 3u << 8) || (h & 0xFFFF) == (0x44u | 4u << 8)) {
				*pc = peek32(s, p + 4);
				*sp = peek32(s, p + 8);
				*entry = 1;
			} else if ((h & 0xFFFF) == (0x03u | 2u << 8)) {
				*vt = peek32(s, p + 4);
			}
			words += size;
			p += 4 * size;
		}
		/* EXE (1), the machine's CPU (0 Arm, 1 RISC-V), a chip of the
		 * RP2350's family (1): what an image for these cores says */
		if (ok && have_type && (type & 0xF) == 1 && ((type >> 8) & 7) == cpu && ((type >> 12) & 7) == 1) {
			*at = b;
			return 0;
		}
	}
	return -1;
}

int cms_reset(struct cms *s)
{
	/* the RAM bytes the image put there, as the second stage would copy
	 * them again after a sleep that resets (docs/sim_esp.md §15) */
	for (int k = 0; k < s->m.nregions; k++) {
		const struct cm_region *g = &s->m.regions[k];
		if (g->kind != CM_MEM_RAM || g->mirror || (s->m.kept >> k & 1) || s->snap[k] || !s->loaded[k])
			continue;
		uint32_t i = 0;
		while (i < g->size && !s->loaded[k][i])
			i++;
		if (i < g->size) {
			s->snap[k] = arena_alloc(s->a, g->size);
			memcpy(s->snap[k], s->mem[k], g->size);
		}
	}
	for (int k = 0; k < s->m.ncores; k++)
		core_reset(s, &s->core[k], k);
	/* a test machine's cores released at reset (docs/sim_rv32.md §2) */
	for (int k = 1; k < s->m.ncores; k++)
		if (s->m.entry[k])
			cms_core_start(s, k, s->m.entry_pc[k], s->m.entry_sp[k]);
	if (s->m.stage2_size && stage2_loaded(s))
		return boot_rom(s);
	struct cm_core *c = &s->core[0];
	if (c->rv && s->m.imagedef_scan) {
		/* the RP2350's boot ROM on its Hazard3 cores (docs/sim_rp2.md
		 * §2.2): the image's IMAGE_DEF of a RISC-V executable, entered
		 * at its ENTRY_POINT, else at the image's start */
		uint32_t at = 0, vt = s->m.boot, epc = s->m.boot, esp = 0;
		int entry = 0;
		if (find_imagedef(s, &at, &vt, &epc, &esp, &entry, 1) != 0) {
			error_plain("the boot ROM refuses the image: no IMAGE_DEF block of a RISC-V executable "
				    "(0xffffded3 ... 0xab123579) in its first %" PRIu32 " bytes at 0x%08" PRIx32
				    "; the %s would come up as a USB drive instead (BOOTSEL)", s->m.imagedef_scan,
				    s->m.imagedef_at, s->m.name);
			return -1;
		}
		s->imagedef = at;
		s->imagedef_pc = entry ? epc : s->m.boot;
		cms_rv_start(s, c, s->imagedef_pc, entry ? esp : 0);
		return 0;
	}
	if (c->rv) {
		/* an RV32 core starts at the boot address (docs/sim_rv32.md §4) */
		cms_rv_start(s, c, s->m.boot, 0);
		return 0;
	}
	uint32_t sp, pc;
	int x;
	if (s->m.imagedef_scan) {
		/* the boot ROM's start of an image with a metadata block */
		uint32_t at = 0, vt = s->m.boot, epc = 0, esp = 0;
		int entry = 0;
		if (find_imagedef(s, &at, &vt, &epc, &esp, &entry, 0) != 0) {
			error_plain("the boot ROM refuses the image: no IMAGE_DEF block of an Arm executable "
				    "(0xffffded3 ... 0xab123579) in its first %" PRIu32 " bytes at 0x%08" PRIx32
				    "; the %s would come up as a USB drive instead (BOOTSEL)", s->m.imagedef_scan,
				    s->m.imagedef_at, s->m.name);
			return -1;
		}
		s->imagedef = at;
		c->vtor = vt;
		if (entry) {
			c->state = CS_RUN;
			c->r[14] = 0xFFFFFFFFu;
			c->msp = esp & ~3u;
			c->pc = epc & ~1u;
			c->ipc = c->pc;
			c->t_bit = epc & 1;
			if (c->msp_top == 0xFFFFFFFFu || c->msp > c->msp_top)
				c->msp_top = c->msp;
			return 0;
		}
	}
	uint32_t vtab = s->m.imagedef_scan ? c->vtor : s->m.boot;
	if (bus_read(s, c, vtab, 4, &sp, &x) != 0 || bus_read(s, c, vtab + 4, 4, &pc, &x) != 0) {
		error_plain("the vector table at 0x%08" PRIx32 " (the %s's boot address) cannot be read: %s",
			    s->m.boot, s->m.name, s->why);
		return -1;
	}
	c->state = CS_RUN;
	c->r[14] = 0xFFFFFFFFu;   /* TakeReset: an illegal EXC_RETURN */
	c->msp = sp & ~3u;
	c->pc = pc & ~1u;
	c->ipc = c->pc;
	c->t_bit = pc & 1;
	if (c->msp_top == 0xFFFFFFFFu || c->msp > c->msp_top)
		c->msp_top = c->msp;
	return 0;
}

void cms_sys_reset(struct cms *s, const char *why)
{
	if (rp2_boot_vector(s, why) || nrf_boot_magic(s, why)) {
		for (int k = 0; k < s->m.ncores; k++)
			s->core[k].faulted = 1;   /* the storing instruction ends here */
		return;
	}
	if (s->nresets < CMS_MAX_FAULTS)
		s->resets[s->nresets].why = why;
	sys_reset(s);
}

/* The boot ROM's BOOTSEL boot by the watchdog's vector (docs/sim_rp2.md
 * §2.3, §7.1): the run stops as at the reboot's own call. */
void cms_bootsel_vector(struct cms *s, const char *by, uint32_t p0, uint32_t p1)
{
	if (s->stop != CMS_RUNNING)
		return;
	struct cm_core *c = &s->core[s->cur];
	s->bootsel_t = s->now;
	s->bootsel_by = by;
	s->bootsel_args[0] = 2, s->bootsel_args[1] = 0, s->bootsel_args[2] = p0, s->bootsel_args[3] = p1;
	s->stop = CMS_STOP_BOOTSEL;
	s->stop_pc = c->pc;
	s->stop_core = c->id;
	cms_trace_event(s, c->id, s->now, "%s with the watchdog's BOOTSEL vector: the run stops", by);
}

/* A UF2 bootloader started by its request at a reset (docs/targets.md):
 * the run stops as in an RP2 part's BOOTSEL. */
void cms_bootloader_stop(struct cms *s, const char *by)
{
	if (s->stop != CMS_RUNNING)
		return;
	struct cm_core *c = &s->core[s->cur];
	s->bootsel_t = s->now;
	s->bootsel_by = by;
	s->bootsel_uf2 = 1;
	s->stop = CMS_STOP_BOOTSEL;
	s->stop_pc = c->pc;
	s->stop_core = c->id;
	cms_trace_event(s, c->id, s->now, "%s with GPREGRET 0x57: the UF2 bootloader starts, the run stops", by);
}

/* SYSRESETREQ: the system reset, or on a part whose AIRCR resets only
 * the core (docs/sim_rp2.md §3, the RP2350) the cores restarted by the
 * boot ROM (which holds core 1 again) and the blocks it resets, every
 * other block, clock and the core clock as they were. */
static void warm_reset(struct cms *s)
{
	if (!rp2_warm_reset(s)) {
		sys_reset(s);
		return;
	}
	if (s->nresets < CMS_MAX_FAULTS)
		s->resets[s->nresets].t = s->now;
	s->nresets++;
	if (cms_reset(s) != 0)
		lockup(s, &s->core[0], "the vector table cannot be read after the reset");
	for (int k = 0; k < s->m.ncores; k++)
		s->core[k].faulted = 1;   /* the storing instruction ends here */
}

static void sys_reset(struct cms *s)
{
	if (s->nresets < CMS_MAX_FAULTS)
		s->resets[s->nresets].t = s->now;
	s->nresets++;
	periph_reset(s);
	if (cms_reset(s) != 0)
		lockup(s, &s->core[0], "the vector table cannot be read after the reset");
	for (int k = 0; k < s->m.ncores; k++)
		s->core[k].faulted = 1;   /* the storing instruction ends here */
}

/* ---- a sleep that resets (docs/sim_esp.md §15) ------------------------------------------ */

int cms_core_off(const struct cms *s, int core)
{
	return core >= 0 && core < s->m.ncores && s->core[core].state == CS_OFF;
}

/* A sleep in the report's list (its end is filled in by sleep_end). */
static void sleep_begin(struct cms *s, int core, const char *by, int light)
{
	if (s->ndeeps < CMS_MAX_FAULTS) {
		s->deeps[s->ndeeps].t0 = s->now;
		s->deeps[s->ndeeps].t1 = 0;
		s->deeps[s->ndeeps].core = (uint8_t)core;
		s->deeps[s->ndeeps].light = (uint8_t)light;
		s->deeps[s->ndeeps].by = by;
		s->deeps[s->ndeeps].woke = NULL;
	}
	s->ndeeps++;
}

static void sleep_end(struct cms *s, int core, const char *by)
{
	for (uint32_t k = s->ndeeps < CMS_MAX_FAULTS ? s->ndeeps : CMS_MAX_FAULTS; k-- > 0;)
		if (s->deeps[k].core == core && !s->deeps[k].t1) {
			s->deeps[k].t1 = s->now;
			s->deeps[k].woke = by;
			break;
		}
}

/* A light sleep (docs/sim_esp.md §15.1): the core's clock stops after the
 * instruction that asked for it, and everything it holds is kept; only
 * cms_core_ungate starts it again, at the next instruction. */
void cms_core_gate(struct cms *s, int core, const char *by)
{
	struct cm_core *c = &s->core[core];
	if (c->state == CS_OFF || c->state == CS_GATED)
		return;
	sleep_begin(s, core, by, 1);
	c->state = CS_GATED;
	if (c->t < s->now)
		c->t = s->now;
	cms_trace_event(s, core, c->t, "clock stopped, a light sleep (%s)", by);
	if (s->sleep_sig)
		simc_record(&s->sc.tl, c->t, CM_SIG_SLEEP + core, 1);
}

void cms_core_ungate(struct cms *s, int core, const char *by)
{
	struct cm_core *c = &s->core[core];
	if (c->state != CS_GATED)
		return;
	sleep_end(s, core, by);
	c->state = CS_RUN;
	if (c->t < s->now)
		c->t = s->now;
	cms_trace_event(s, core, c->t, "clock started again (%s)", by);
	if (s->sleep_sig)
		simc_record(&s->sc.tl, c->t, CM_SIG_SLEEP + core, 0);
}

void cms_power_down(struct cms *s, int core, const char *by)
{
	struct cm_core *c = &s->core[core];
	if (c->state == CS_OFF)
		return;
	sleep_begin(s, core, by, 0);
	core_reset(s, c, core);
	c->state = CS_OFF;
	c->faulted = 1;   /* the storing instruction ends here */
	if (c->t < s->now)
		c->t = s->now;
	cms_trace_event(s, core, c->t, "powered down (%s)", by);
	if (s->sleep_sig)   /* the VCD's sleepN: high while it is off, as while it waits */
		simc_record(&s->sc.tl, c->t, CM_SIG_SLEEP + core, 1);
	/* the RAM that is not kept forgets its bytes: 0xA5 where the image put
	 * none, the image's where it did */
	for (int k = 0; k < s->m.nregions; k++) {
		const struct cm_region *g = &s->m.regions[k];
		if (g->kind != CM_MEM_RAM || g->mirror || (s->m.kept >> k & 1))
			continue;
		memset(s->mem[k], 0xA5, g->size);
	}
	/* the blocks of the domain that powers down start again from reset */
	for (int k = 0; k < s->m.nperiphs; k++)
		if (!cms_param(&s->periph[k], "kept", 0) && s->periph[k].ops->reset)
			s->periph[k].ops->reset(&s->periph[k]);
	for (int k = 0; k < s->m.nperiphs; k++)
		if (core == 0 && s->periph[k].ops->power)
			s->periph[k].ops->power(&s->periph[k], 0);
	s->irq_line[core] = 0;
	c->nvic_pend = 0;
	cms_pins_update(s, s->now);
}

void cms_power_up(struct cms *s, int core, const char *by)
{
	struct cm_core *c = &s->core[core];
	if (c->state != CS_OFF)
		return;
	sleep_end(s, core, by);
	for (int k = 0; k < s->m.nregions; k++)
		if (s->snap[k] && s->loaded[k])
			for (uint32_t i = 0; i < s->m.regions[k].size; i++)
				if (s->loaded[k][i])
					s->mem[k][i] = s->snap[k][i];
	if (c->t < s->now)
		c->t = s->now;
	cms_trace_event(s, core, c->t, "powered up (%s)", by);
	if (s->sleep_sig)
		simc_record(&s->sc.tl, c->t, CM_SIG_SLEEP + core, 0);
	for (int k = 0; k < s->m.nperiphs; k++)
		if (core == 0 && s->periph[k].ops->power)
			s->periph[k].ops->power(&s->periph[k], 1);
	cms_core_start(s, core, s->m.boot, 0);
}

void cms_core_start(struct cms *s, int core, uint32_t pc, uint32_t sp)
{
	struct cm_core *c = &s->core[core];
	core_reset(s, c, core);
	c->state = CS_RUN;
	c->t = s->now > c->t ? s->now : c->t;
	c->st_t = c->t;
	if (c->rv) {
		cms_rv_start(s, c, pc, sp);
		return;
	}
	c->msp = sp & ~3u;
	c->msp_top = c->msp;
	c->pc = pc & ~1u;
	c->ipc = c->pc;
	c->t_bit = 1;
}

struct cms *cms_new(arena *a, const struct cm_machine *m)
{
	struct cms *s = arena_alloc(a, sizeof *s);
	memset(s, 0, sizeof *s);
	s->a = a;
	s->m = *m;
	assert(m->ncores >= 1 && m->ncores <= CM_MAX_CORES && m->clock_hz > 0);
	for (int k = 0; k < m->nregions; k++) {
		const struct cm_region *g = &s->m.regions[k];
		if (g->kind == CM_MEM_PERIPH)
			continue;
		if (g->mirror) {
			/* another region's bytes again (docs/sim_esp.md §2); its cache
			 * lines are its own */
			const struct cm_region *o = &s->m.regions[g->mirror - 1];
			assert(g->mirror - 1 < m->nregions && o->kind != CM_MEM_PERIPH && !o->mirror &&
			       o->size == g->size);
		} else {
			s->mem[k] = arena_alloc(a, g->size);
			memset(s->mem[k], g->kind == CM_MEM_ROM ? 0xFF : 0, g->size);
			s->loaded[k] = arena_alloc(a, g->size);
			memset(s->loaded[k], 0, g->size);
		}
		if (g->miss) {
			s->lines[k] = arena_alloc(a, g->size / g->line);
			memset(s->lines[k], 0, g->size / g->line);
		}
	}
	for (int k = 0; k < m->nregions; k++)
		if (s->m.regions[k].kind != CM_MEM_PERIPH && s->m.regions[k].mirror) {
			s->mem[k] = s->mem[s->m.regions[k].mirror - 1];
			s->loaded[k] = s->loaded[s->m.regions[k].mirror - 1];
		}
	for (int k = 0; k < m->ncores; k++) {
		struct cm_core *c = &s->core[k];
		c->msp_top = c->msp_min = c->psp_top = c->psp_min = c->tsp_min = 0xFFFFFFFFu;
		c->tstk_lo = c->tstk_hi = 0;
		if (m->core_clock[k]) {   /* a clock of its own (docs/sim_esp.md §15) */
			uint64_t g = m->clock_hz, h = m->core_clock[k];
			while (h) {
				uint64_t r = g % h;
				g = h, h = r;
			}
			c->clk_num = m->clock_hz / g;
			c->clk_den = m->core_clock[k] / g;
		}
		core_reset(s, c, k);
	}
	for (int p = 0; p < CM_MAX_PINS; p++)
		s->drive[p] = s->pdrive[p] = s->level[p] = SIMC_Z;
	cms_host_init(s);
	int bad = 0;
	for (int k = 0; k < m->nperiphs; k++) {
		const struct cms_periph_ops *ops = NULL;
		for (int j = 0; cms_periph_kinds[j]; j++)
			if (!strcmp(cms_periph_kinds[j]->kind, m->periphs[k].kind))
				ops = cms_periph_kinds[j];
		if (!ops) {
			error_plain("the %s names a peripheral of kind '%s', which the simulator has no model of",
				    m->name, m->periphs[k].kind);
			bad = 1;
			continue;
		}
		struct cms_periph *p = &s->periph[k];
		p->ops = ops;
		p->s = s;
		p->cfg = &s->m.periphs[k];
		p->index = k;
		p->st = arena_alloc(a, ops->state ? ops->state : 1);
		memset(p->st, 0, ops->state ? ops->state : 1);
		if (ops->init && ops->init(p) != 0)
			bad = 1;
	}
	if (bad)
		return NULL;
	if (m->rom)
		rom_fill(s);
	cms_set_core_clock(s, m->core_hz ? m->core_hz : m->clock_hz);
	periph_reset(s);
	return s;
}

void cms_set_rom_write_hook(struct cms *s, struct cms_periph *p,
			    int (*fn)(struct cms_periph *, uint32_t addr, unsigned size, uint32_t v))
{
	s->romw_p = p;
	s->romw_fn = fn;
}

uint8_t *cms_mem_at(struct cms *s, uint32_t addr, uint32_t n)
{
	int r = cms_region_of(s, addr);
	if (r < 0 || s->m.regions[r].kind == CM_MEM_PERIPH || !s->mem[r] ||
	    addr - s->m.regions[r].base > s->m.regions[r].size - n)
		return NULL;
	return s->mem[r] + (addr - s->m.regions[r].base);
}

void cms_set_miss_hook(struct cms *s, struct cms_periph *p, void (*fn)(struct cms_periph *, uint32_t))
{
	s->miss_p = p;
	s->miss_fn = fn;
}

uint32_t cms_param(const struct cms_periph *p, const char *key, uint32_t dflt)
{
	for (int k = 0; k < p->cfg->nparams; k++)   /* the first letter first: asked every cycle */
		if (p->cfg->params[k].key[0] == key[0] && !strcmp(p->cfg->params[k].key, key))
			return p->cfg->params[k].value;
	return dflt;
}

/* ---- state ---------------------------------------------------------------------------------------- */

uint32_t cms_reg(const struct cms *s, int core, int r)
{
	const struct cm_core *c = &s->core[core];
	switch (r) {
	case CMS_R_SP: return cms_sp(c);
	case CMS_R_PC: return c->pc;
	case CMS_R_XPSR:
		return c->apsr | (uint32_t)c->t_bit << 24 | (c->handler ? c->ipsr : 0) | it_bits(c->itstate);
	case CMS_R_MSP: return c->msp;
	case CMS_R_PSP: return c->psp;
	case CMS_R_PRIMASK: return c->primask;
	case CMS_R_CONTROL: return c->control;
	case CMS_R_EVENT: return c->event;
	case CMS_R_BASEPRI: return c->basepri;
	case CMS_R_FAULTMASK: return c->faultmask;
	case CMS_R_MSPLIM: return c->msplim;
	case CMS_R_PSPLIM: return c->psplim;
	case CMS_R_FPSCR: return c->fpscr;
	case CMS_R_CPACR: return c->cpacr;
	case CMS_R_FPCCR: return c->fpccr;
	case CMS_R_FPCAR: return c->fpcar;
	case CMS_R_CFSR: return c->cfsr;
	case CMS_R_HFSR: return c->hfsr;
	case CMS_R_SHCSR: return c->shcsr;   /* the enables */
	case CMS_R_CCR: return c->ccr;
	case CMS_R_MONITOR: return c->excl;
	case CMS_R_MMFAR: return c->mmfar;
	case CMS_R_MPU_CTRL: return c->mpu_ctrl;
	case CMS_R_MPU_RNR: return c->mpu_rnr;
	case CMS_R_MPU_MAIR0: return c->mpu_mair[0];
	default:
		if (r >= CMS_R_MPU_RLAR0)
			return c->mpu_rlar[r - CMS_R_MPU_RLAR0];
		if (r >= CMS_R_MPU_RBAR0)
			return c->mpu_rbar[r - CMS_R_MPU_RBAR0];
		return r >= CMS_R_S0 ? c->s[r - CMS_R_S0] : c->r[r];
	}
}

void cms_set_reg(struct cms *s, int core, int r, uint32_t v)
{
	struct cm_core *c = &s->core[core];
	switch (r) {
	case CMS_R_SP: if (on_psp(c)) c->psp = v & ~3u; else c->msp = v & ~3u; break;
	case CMS_R_PC: c->pc = c->ipc = v & ~1u; break;
	case CMS_R_XPSR:
		c->apsr = v & (v8m(s) ? 0xF8000000u : 0xF0000000u);
		c->t_bit = (v >> 24) & 1;
		c->ipsr = v & 0x3F;
		if (v8m(s))
			c->itstate = it_of(v);
		c->handler = c->ipsr != 0;
		memset(c->active, 0, sizeof c->active);
		if (c->handler)
			c->active[c->ipsr] = 1;
		break;
	case CMS_R_MSP: c->msp = v & ~3u; break;
	case CMS_R_PSP: c->psp = v & ~3u; break;
	case CMS_R_PRIMASK: c->primask = v & 1; break;
	case CMS_R_CONTROL: c->control = (uint8_t)(v & (v8m(s) && s->m.fpu ? 7u : 3u)); break;
	case CMS_R_EVENT: c->event = v & 1; break;
	case CMS_R_BASEPRI: c->basepri = (uint8_t)(v & prio_mask(s)); break;
	case CMS_R_FAULTMASK: c->faultmask = v & 1; break;
	case CMS_R_MSPLIM: c->msplim = v & ~7u; break;
	case CMS_R_PSPLIM: c->psplim = v & ~7u; break;
	case CMS_R_FPSCR: c->fpscr = v & 0xF7C0009Fu; break;
	case CMS_R_CPACR: c->cpacr = v & cpacr_bits(s); break;
	case CMS_R_FPCCR: c->fpccr = v & 0xC000003Fu; break;
	case CMS_R_FPCAR: c->fpcar = v & ~7u; break;
	case CMS_R_CFSR: c->cfsr = v; break;
	case CMS_R_HFSR: c->hfsr = v; break;
	case CMS_R_SHCSR: c->shcsr = v & 0x000F0000u; break;
	case CMS_R_CCR: c->ccr = (v & 0x518u) | 0x201u; break;
	case CMS_R_MONITOR: c->excl = v & 1; break;
	case CMS_R_MMFAR: c->mmfar = v; break;
	case CMS_R_MPU_CTRL: c->mpu_ctrl = v & 7; break;
	case CMS_R_MPU_RNR: c->mpu_rnr = v & 0xFF; break;
	case CMS_R_MPU_MAIR0: c->mpu_mair[0] = v; break;
	default:
		if (r >= CMS_R_MPU_RLAR0)
			c->mpu_rlar[r - CMS_R_MPU_RLAR0] = v & 0xFFFFFFEFu;
		else if (r >= CMS_R_MPU_RBAR0)
			c->mpu_rbar[r - CMS_R_MPU_RBAR0] = v;
		else if (r >= CMS_R_S0)
			c->s[r - CMS_R_S0] = v;
		else
			c->r[r] = v;
		break;
	}
}

int cms_store(struct cms *s, int core, uint32_t addr, uint32_t v)
{
	int x;
	struct cm_core *c = &s->core[core];
	return bus_write(s, c, addr, 4, v, &x, c->pc);
}

/* An access by a bus master that is not a core (the DMA, docs/sim_rp2.md
 * §13): memory, or a peripheral's read or write hook, as a core's load or
 * store reaches them, but not the System Control Space, which is the
 * core's own. A store to RAM goes through the write hook as if core 0's
 * current instruction made it. 0, or -1 with the reason in why. */
int cms_bus_access(struct cms *s, int write, uint32_t addr, unsigned size, uint32_t *v,
		   char *why, size_t n)
{
	int r = cms_region_of(s, addr);
	if (addr % size != 0 || r < 0 || addr - s->m.regions[r].base > s->m.regions[r].size - size) {
		snprintf(why, n, "%s %s 0x%08" PRIx32 ", %s", size_word(size), write ? "store to" :
			 "load from", addr, addr % size ? "which is not aligned" :
			 "which is in no region of the memory map");
		return -1;
	}
	const struct cm_region *g = &s->m.regions[r];
	(void)access_extra(s, r, addr);   /* a cache line it reads is filled for the core too */
	if (g->kind == CM_MEM_PERIPH) {
		struct cms_periph *p = &s->periph[g->periph];
		if ((write ? p->ops->write(p, addr - g->base, size, *v)
		     : p->ops->read(p, addr - g->base, size, v)) != 0) {
			snprintf(why, n, "%s %s 0x%08" PRIx32 ": %s refuses it", size_word(size),
				 write ? "store to" : "load from", addr, p->cfg->name);
			return -1;
		}
		return 0;
	}
	uint8_t *b = s->mem[r] + (addr - g->base);
	if (!write) {
		uint32_t x = 0;
		for (unsigned k = size; k-- > 0;)
			x = x << 8 | b[k];
		*v = x;
		return 0;
	}
	if (g->kind == CM_MEM_ROM) {
		snprintf(why, n, "%s store to 0x%08" PRIx32 " in %s, which is read-only",
			 size_word(size), addr, g->name);
		return -1;
	}
	for (unsigned k = 0; k < size; k++)
		if (simc_check_regions(&s->sc, s->core[0].pc, addr + k, s->core[0].cycles))
			break;
	for (int k = 0; k < s->m.ncores; k++) {   /* the global monitor (§3.1) */
		struct cm_core *o = &s->core[k];
		if (o->excl && addr < o->excl_addr + o->excl_size && o->excl_addr < addr + size)
			o->excl = 0;
	}
	for (unsigned k = 0; k < size; k++)
		b[k] = (uint8_t)(*v >> (8 * k));
	return 0;
}

uint8_t cms_peek(const struct cms *s, uint32_t addr)
{
	int r = cms_region_of(s, addr);
	return r >= 0 && s->mem[r] ? s->mem[r][addr - s->m.regions[r].base] : 0;
}

int cms_poke(struct cms *s, uint32_t addr, uint8_t v)
{
	int r = cms_region_of(s, addr);
	if (r < 0 || !s->mem[r])
		return -1;
	s->mem[r][addr - s->m.regions[r].base] = v;
	return 0;
}

int cms_load_bytes(struct cms *s, uint32_t addr, const uint8_t *b, uint32_t n)
{
	for (uint32_t k = 0; k < n; k++) {
		int r = cms_region_of(s, addr + k);
		if (r < 0 || !s->mem[r])
			return -1;
		s->mem[r][addr + k - s->m.regions[r].base] = b[k];
		s->loaded[r][addr + k - s->m.regions[r].base] = 1;
	}
	return 0;
}

uint64_t cms_cycles(const struct cms *s, int core) { return s->core[core].cycles; }
uint64_t cms_asleep(const struct cms *s, int core) { return s->core[core].asleep; }
uint64_t cms_time(const struct cms *s) { return s->now; }
uint64_t cms_exceptions(const struct cms *s, int core) { return s->core[core].taken; }
uint64_t cms_tailchains(const struct cms *s, int core) { return s->core[core].tails; }
uint32_t cms_lowest_msp(const struct cms *s, int core) { return s->core[core].msp_min; }

void cms_thread_stacks(struct cms *s, uint32_t lo, uint32_t hi)
{
	for (int k = 0; k < CM_MAX_CORES; k++) {
		s->core[k].tstk_lo = lo;
		s->core[k].tstk_hi = hi;
	}
}

uint32_t cms_lowest_thread_sp(const struct cms *s, int core) { return s->core[core].tsp_min; }

void cms_stop_radio(struct cms *s, const char *name, uint32_t addr)
{
	if (s->stop != CMS_RUNNING)
		return;
	struct cm_core *c = cur_core(s);
	s->stop = CMS_STOP_RADIO;
	s->stop_pc = c->ipc;
	s->stop_core = c->id;
	s->radio_addr = addr;
	snprintf(s->radio_name, sizeof s->radio_name, "%s", name);
}
uint32_t cms_lowest_psp(const struct cms *s, int core) { return s->core[core].psp_min; }
enum cms_stop cms_stopped(const struct cms *s) { return s->stop; }
int cms_asleep_now(const struct cms *s, int core) { return asleep(&s->core[core]); }
