/* sim_rv32.c: the RV32 cores of a machine — RV32I, M, A, the expanded
 * compressed forms, Zba/Zbb/Zbs/Zbkb, Zicsr with the machine-mode CSRs,
 * traps and MRET, WFI, Hazard3's Xh3irq, and the cycle counts of Hazard3
 * and of the ESP32-C3's core. The cores run over the Cortex-M simulator's
 * bus, peripherals and run loop (sim_cm.c). The specification is
 * docs/sim_rv32.md; section numbers below refer to it. */

#include "sim_cm_impl.h"

#include <inttypes.h>
#include <string.h>

static struct rv_core *rvc(struct cms *s, const struct cm_core *c)
{
	return &s->rvc[c->id];
}

/* ---- registers and the watermark (§4, §9.5) -------------------------------------------- */

static void wr(struct cms *s, struct cm_core *c, unsigned rd, uint32_t v)
{
	if (!rd)
		return;
	rvc(s, c)->x[rd] = v;
	if (rd == 2) {
		/* sp: the top is the first value it is given, or a higher one; a
		 * blob thread's sp marks the threads' watermark instead (§9.5) */
		if (!cms_in_threads(c, v) && (c->msp_top == 0xFFFFFFFFu || v > c->msp_top))
			c->msp_top = v;
		cms_mark_msp(c, v);
	}
}

static void count(struct rv_core *r, unsigned n)
{
	if (!(r->inhibit & 1))
		r->mcycle += n;
}

static void spend(struct cms *s, struct cm_core *c, unsigned n)
{
	c->cycles += n;
	c->t += cmx_core_time(s, c, n);
	count(rvc(s, c), n);
}

/* ---- interrupts (§5, §6) -------------------------------------------------------------- */

static uint64_t irq_mask(const struct cms *s)
{
	return s->m.nirqs >= 64 ? ~(uint64_t)0 : ((uint64_t)1 << s->m.nirqs) - 1;
}

/* The external interrupt requests of a core: the lines held high, and the
 * forced ones (Xh3irq's meifa; a pulse on the others). */
static uint64_t ext_lines(const struct cms *s, const struct cm_core *c)
{
	return (s->irq_line[c->id] | c->nvic_pend) & irq_mask(s);
}

/* Xh3irq: the highest-priority request that is enabled and whose priority
 * is at least min, the lowest-numbered of equals; -1 when none. */
static int xh3_best(const struct cms *s, const struct cm_core *c, unsigned min)
{
	const struct rv_core *r = &s->rvc[c->id];
	uint64_t act = ext_lines(s, c) & r->meiea;
	int best = -1;
	for (int n = 0; n < CM_MAX_IRQS && act >> n; n++)
		if ((act >> n & 1) && r->meipra[n] >= min && (best < 0 || r->meipra[n] > r->meipra[best]))
			best = n;
	return best;
}

/* A core whose interrupts are one line its sources share (the ESP32-C6's
 * LP core, docs/sim_esp.md §15): is a source of its status register
 * requesting? */
static int lp_core(const struct cms *s, const struct cm_core *c)
{
	return s->m.lp_core && c->id == s->m.lp_core - 1;
}

static int lp_request(const struct cms *s, const struct cm_core *c)
{
	uint64_t lines = ext_lines(s, c);
	for (int b = 0; b < 32; b++)
		if (s->m.lp_src[b] && (lines >> (s->m.lp_src[b] - 1) & 1))
			return 1;
	return 0;
}

static uint32_t mip_of(const struct cms *s, const struct cm_core *c)
{
	const struct rv_core *r = &s->rvc[c->id];
	uint32_t v = r->mip_lines & (RV_MIP_MTIP | RV_MIP_MSIP);
	if (lp_core(s, c))
		return v | (lp_request(s, c) ? 1u << s->m.lp_line : 0);
	if (s->m.rv_irqc == RV_IRQC_XH3IRQ ? xh3_best(s, c, r->preempt) >= 0
	    : s->m.rv_irqc == RV_IRQC_NONE && ext_lines(s, c) != 0)
		v |= RV_MIP_MEIP;
	return v;
}

int cms_rv_pending(struct cms *s, struct cm_core *c, int wake)
{
	const struct rv_core *r = rvc(s, c);
	if (!wake && !(r->mstatus & RV_MSTATUS_MIE))
		return 0;
	if (lp_core(s, c))   /* its one line, mcause lp_line */
		return (mip_of(s, c) & r->mie) >> s->m.lp_line & 1 ? s->m.lp_line : 0;
	if (s->m.rv_irqc == RV_IRQC_C3) {
		struct cms_periph *p = cms_find_periph(s, "intmatrix", 0);
		return p ? rv_c3_best(p, ext_lines(s, c)) : 0;
	}
	uint32_t p = mip_of(s, c) & r->mie;
	/* the privileged specification's order: external, software, timer */
	return p & RV_MIP_MEIP ? 11 : p & RV_MIP_MSIP ? 3 : p & RV_MIP_MTIP ? 7 : 0;
}

static const char *cause_name(const struct cms *s, uint32_t cause, char *buf, size_t n)
{
	static const char *const exc[12] = {
		"instruction address misaligned", "instruction access fault", "illegal instruction",
		"breakpoint", "load address misaligned", "load access fault", "store address misaligned",
		"store access fault", NULL, NULL, NULL, "environment call",
	};
	unsigned code = cause & 0x7FFFFFFFu;
	if (!(cause & RV_CAUSE_IRQ))
		snprintf(buf, n, "%s", code < 12 && exc[code] ? exc[code] : "exception");
	else if (code == s->m.lp_line && s->m.lp_core && s->cur == s->m.lp_core - 1)
		snprintf(buf, n, "LP interrupt %u", code);
	else if (s->m.rv_irqc == RV_IRQC_C3)
		snprintf(buf, n, "CPU interrupt %u", code);
	else
		snprintf(buf, n, "%s interrupt", code == 11 ? "external" : code == 3 ? "software" : "timer");
	return buf;
}

/* Trap entry (§5): mepc, mcause, mstatus, the vector, the controller's
 * part, and the entry's cycles. */
static void trap(struct cms *s, struct cm_core *c, uint32_t cause, uint32_t epc)
{
	struct rv_core *r = rvc(s, c);
	int irq = (cause & RV_CAUSE_IRQ) != 0;
	unsigned code = cause & 0x7FFFFFFFu;
	char name[48], what[48] = "";   /* what: " (IRQn NAME)" whole */
	if (lp_core(s, c)) {
		/* its sources are levels: nothing to take */
	} else if (s->m.rv_irqc == RV_IRQC_XH3IRQ) {
		if (irq && code == 11) {
			/* the external interrupt vector: the priority stack is saved,
			 * preempt becomes one above the request's priority (§6.1) */
			int b = xh3_best(s, c, r->preempt);
			r->pppreempt = r->ppreempt;
			r->ppreempt = r->preempt & 15;
			r->preempt = (uint8_t)(b >= 0 ? r->meipra[b] + 1 : 16);
			r->mreteirq = 1;
			if (b >= 0)
				snprintf(what, sizeof what, " (IRQ%d%s%s)", b, s->m.irq_names[b][0] ? " " : "",
					 s->m.irq_names[b]);
		} else {
			r->mreteirq = 0;
		}
	} else if (s->m.rv_irqc == RV_IRQC_C3 && irq) {
		struct cms_periph *p = cms_find_periph(s, "intmatrix", 0);
		if (p)
			rv_c3_taken(p, (int)code, &c->nvic_pend);
	} else if (irq && code == 11) {
		c->nvic_pend = 0;   /* no controller: the pulses are taken */
	}
	r->mepc = epc & ~1u;
	r->mcause = cause;
	/* an access fault's address, on a core that writes it (§5.1) */
	r->mtval = s->m.rv_mtval && !irq ? r->tval : 0;
	r->tval = 0;
	r->mstatus = r->mstatus & RV_MSTATUS_MIE ? RV_MSTATUS_MPIE : 0;
	uint32_t base = r->mtvec & ~3u;
	c->pc = irq && (r->mtvec & 1) ? base | code << 2 : base;
	cms_trace_event(s, c->id, c->t, "%s%s: trap to 0x%08" PRIx32 ", mepc 0x%08" PRIx32,
			cause_name(s, cause, name, sizeof name), what, c->pc, r->mepc);
	spend(s, c, rv_trap_cycles(s->m.rv_timing));
	if (s->prof) {
		/* a vectored entry is timed as the table's, whose base is the
		 * trap entry's symbol (§9.9) */
		uint32_t pc = c->pc;
		c->pc = base;
		cms_prof_enter(s, c, rv_trap_cycles(s->m.rv_timing), 0);
		c->pc = pc;
	}
	c->taken++;
	if (++c->depth > c->max_depth)
		c->max_depth = c->depth;
	r->load_rd = 0;
	r->excl_prev = 0;
}

void cms_rv_interrupt(struct cms *s, struct cm_core *c, int cause)
{
	c->ipc = c->pc;
	trap(s, c, RV_CAUSE_IRQ | (uint32_t)cause, c->pc);
}

/* An exception of the running instruction (§5): its line of the report
 * (not for ECALL), and the trap. One taken at the trap vector itself
 * would be taken forever: a simulator error. */
DIAG_PRINTF(4, 5)
static void exception(struct cms *s, struct cm_core *c, uint32_t cause, const char *fmt, ...)
{
	char name[48];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(s->why, sizeof s->why, fmt, ap);
	va_end(ap);
	c->faulted = 1;
	if (s->stop != CMS_RUNNING)
		return;
	cause_name(s, cause, name, sizeof name);
	if (cause != RV_EXC_ECALL_M) {
		cmx_record_fault(s, c, name);
		cms_trace_event(s, c->id, c->t, "fault: %s: %s", name, s->why);
	}
	if ((rvc(s, c)->mtvec & ~3u) == c->ipc) {
		cmx_fail(s, c, "lockup: %s at the trap vector 0x%08" PRIx32 " itself (%s); the core would trap "
			 "forever", name, c->ipc, s->why);
		return;
	}
	trap(s, c, cause, c->ipc);
}

/* ---- the CSRs (§4.1, §6.1) ---------------------------------------------------------------- */

static uint32_t meicontext(const struct rv_core *r)
{
	return (uint32_t)r->pppreempt << 28 | (uint32_t)r->ppreempt << 24 | (uint32_t)r->preempt << 16 |
	       (uint32_t)r->noirq << 15 | (uint32_t)r->irq << 4 | r->mreteirq;
}

static void set_meicontext(struct rv_core *r, uint32_t v)
{
	r->pppreempt = (uint8_t)(v >> 28);
	r->ppreempt = v >> 24 & 15;
	r->preempt = v >> 16 & 31;
	r->noirq = v >> 15 & 1;
	r->irq = v >> 4 & 0x1FF;
	r->mreteirq = v & 1;
}

static uint32_t misa(const struct cms *s, const struct cm_core *c)
{
	return 0x40000000u | (c->rv & RV_E ? 1u << 4 : 1u << 8) | (c->rv & RV_NO_M ? 0 : 1u << 12) | 1u << 2 |
	       (c->rv & RV_NO_A ? 0 : 1u) | (c->rv & RV_ZB ? 1u << 1 : 0) |
	       (s->m.rv_irqc == RV_IRQC_XH3IRQ ? 1u << 23 : 0);
}

/* A 16-bit window of a 64-bit array at index (§6.1). */
static uint32_t window(uint64_t a, unsigned index)
{
	return index < 4 ? (uint32_t)(a >> (16 * index) & 0xFFFFu) << 16 : 0;
}

static void set_window(const struct cms *s, uint64_t *a, unsigned index, uint32_t v)
{
	if (index >= 4)
		return;
	uint64_t m = (uint64_t)0xFFFF << (16 * index);
	*a = ((*a & ~m) | ((uint64_t)(v >> 16) << (16 * index))) & irq_mask(s);
}

/* The value a CSR instruction reads: raw is the instruction's operand when
 * it also writes (the Xh3irq arrays take their index from it), else 0;
 * side: the read's side effects happen. -1: no such CSR. */
static int csr_get(struct cms *s, struct cm_core *c, unsigned csr, uint32_t raw, int side, uint32_t *v)
{
	struct rv_core *r = rvc(s, c);
	*v = 0;
	if (csr >= RV_CSR_PMPCFG0 && csr < RV_CSR_PMPADDR0 + 16)
		return rv_pmp_get(s, c, csr, v);
	switch (csr) {
	case RV_CSR_MSTATUS: *v = r->mstatus | RV_MSTATUS_MPP; return 0;
	case RV_CSR_MTVAL: *v = r->mtval; return 0;
	case RV_CSR_MISA: *v = misa(s, c); return 0;
	case RV_CSR_MIE: *v = r->mie; return 0;
	case RV_CSR_MTVEC: *v = r->mtvec; return 0;
	case RV_CSR_MSCRATCH: *v = r->mscratch; return 0;
	case RV_CSR_MEPC: *v = r->mepc; return 0;
	case RV_CSR_MCAUSE: *v = r->mcause; return 0;
	case RV_CSR_MIP: *v = mip_of(s, c); return 0;
	case RV_CSR_MCOUNTINHIBIT: *v = r->inhibit; return 0;
	case RV_CSR_MCYCLE: *v = (uint32_t)r->mcycle; return 0;
	case RV_CSR_MCYCLEH: *v = (uint32_t)(r->mcycle >> 32); return 0;
	case RV_CSR_MINSTRET: *v = (uint32_t)r->minstret; return 0;
	case RV_CSR_MINSTRETH: *v = (uint32_t)(r->minstret >> 32); return 0;
	case RV_CSR_MHARTID: *v = c->id; return 0;
	case RV_CSR_MSTATUSH: case RV_CSR_MVENDORID: case RV_CSR_MARCHID:
	case RV_CSR_MIMPID:
		return 0;
	default:
		break;
	}
	if (s->m.rv_irqc != RV_IRQC_XH3IRQ)
		return -1;
	switch (csr) {
	case RV_CSR_MEIEA: *v = window(r->meiea, raw & 31); return 0;
	case RV_CSR_MEIPA: *v = window(ext_lines(s, c), raw & 31); return 0;
	case RV_CSR_MEIFA: *v = window(c->nvic_pend & irq_mask(s), raw & 31); return 0;
	case RV_CSR_MEIPRA: {
		unsigned index = raw & 127;
		for (unsigned k = 0; k < 4 && 4 * index + k < s->m.nirqs; k++)
			*v |= (uint32_t)r->meipra[4 * index + k] << (16 + 4 * k);
		return 0;
	}
	case RV_CSR_MEINEXT: {
		int b = xh3_best(s, c, r->ppreempt);
		*v = b < 0 ? 0x80000000u : (uint32_t)b << 2;
		if (side) {
			r->next = (int16_t)b;
			if (b >= 0)
				c->nvic_pend &= ~((uint64_t)1 << b);   /* its force bit goes */
		}
		return 0;
	}
	case RV_CSR_MEICONTEXT:
		*v = meicontext(r);
		if (raw & 2)   /* clearts in the same instruction: the enables it clears */
			*v |= (r->mie & RV_MIP_MTIP ? 8u : 0) | (r->mie & RV_MIP_MSIP ? 4u : 0);
		return 0;
	default:
		return -1;
	}
}

/* A CSR instruction's write of v (raw: its operand); -1: no such CSR. */
static int csr_put(struct cms *s, struct cm_core *c, unsigned csr, uint32_t raw, uint32_t v)
{
	struct rv_core *r = rvc(s, c);
	int c3 = s->m.rv_irqc == RV_IRQC_C3;
	if (csr >= RV_CSR_PMPCFG0 && csr < RV_CSR_PMPADDR0 + 16)
		return rv_pmp_put(s, c, csr, v);
	if (csr == RV_CSR_MTVAL) {   /* Hazard3's reads 0 whatever is written (§5.1) */
		r->mtval = s->m.rv_mtval ? v : 0;
		return 0;
	}
	switch (csr) {
	case RV_CSR_MSTATUS: r->mstatus = v & (RV_MSTATUS_MIE | RV_MSTATUS_MPIE); return 0;
	case RV_CSR_MIE:
		r->mie = v & (RV_MIP_MEIP | RV_MIP_MTIP | RV_MIP_MSIP | (lp_core(s, c) ? 1u << s->m.lp_line : 0));
		return 0;
	/* Hazard3: direct or vectored, bit 1 hardwired to 0; the C3: vectored
	 * only, from a 256-byte boundary (§6.2) */
	case RV_CSR_MTVEC: r->mtvec = c3 ? (v & ~0xFFu) | 1u : v & ~2u; return 0;
	case RV_CSR_MSCRATCH: r->mscratch = v; return 0;
	case RV_CSR_MEPC: r->mepc = v & ~1u; return 0;
	case RV_CSR_MCAUSE: r->mcause = v & (c3 ? 0x8000001Fu : 0x8000000Fu); return 0;
	case RV_CSR_MCOUNTINHIBIT: r->inhibit = v & 5; return 0;
	case RV_CSR_MCYCLE: r->mcycle = (r->mcycle & ~(uint64_t)0xFFFFFFFFu) | v; r->cnt_written = 1; return 0;
	case RV_CSR_MCYCLEH: r->mcycle = (uint32_t)r->mcycle | (uint64_t)v << 32; r->cnt_written = 1; return 0;
	case RV_CSR_MINSTRET:
		r->minstret = (r->minstret & ~(uint64_t)0xFFFFFFFFu) | v;
		r->cnt_written = 1;
		return 0;
	case RV_CSR_MINSTRETH:
		r->minstret = (uint32_t)r->minstret | (uint64_t)v << 32;
		r->cnt_written = 1;
		return 0;
	case RV_CSR_MISA: case RV_CSR_MIP: case RV_CSR_MSTATUSH:
		return 0;   /* read-only fields at a writable address */
	default:
		break;
	}
	if (s->m.rv_irqc != RV_IRQC_XH3IRQ)
		return -1;
	switch (csr) {
	case RV_CSR_MEIEA: set_window(s, &r->meiea, raw & 31, v); return 0;
	case RV_CSR_MEIPA: return 0;
	case RV_CSR_MEIFA: set_window(s, &c->nvic_pend, raw & 31, v); return 0;
	case RV_CSR_MEIPRA: {
		unsigned index = raw & 127;
		for (unsigned k = 0; k < 4 && 4 * index + k < s->m.nirqs; k++)
			r->meipra[4 * index + k] = v >> (16 + 4 * k) & 15;
		return 0;
	}
	case RV_CSR_MEINEXT:
		if (v & 1) {   /* update: meicontext follows the interrupt read */
			int b = r->next != -2 ? r->next : xh3_best(s, c, r->ppreempt);
			r->noirq = b < 0;
			r->irq = (uint16_t)(b < 0 ? 0 : b);
			r->preempt = (uint8_t)(b < 0 ? 16 : r->meipra[b] + 1);
		}
		return 0;
	case RV_CSR_MEICONTEXT:
		set_meicontext(r, v);
		r->mie |= (v & 8 ? RV_MIP_MTIP : 0) | (v & 4 ? RV_MIP_MSIP : 0);
		if (v & 2)   /* clearts wins over the two saves */
			r->mie &= ~(RV_MIP_MTIP | RV_MIP_MSIP);
		return 0;
	default:
		return -1;
	}
}

/* ---- the trace (§9) ------------------------------------------------------------------------ */

#define RV_SNAP 39   /* x0-x31, then mstatus, mie, mtvec, mscratch, mepc, mcause, meicontext */

static void snapshot(struct cms *s, const struct cm_core *c, uint32_t *b)
{
	const struct rv_core *r = &s->rvc[c->id];
	memcpy(b, r->x, sizeof r->x);
	b[32] = r->mstatus;
	b[33] = r->mie;
	b[34] = r->mtvec;
	b[35] = r->mscratch;
	b[36] = r->mepc;
	b[37] = r->mcause;
	b[38] = meicontext(r);
}

static void trace_insn(struct cms *s, struct cm_core *c, const struct rv_insn *i, uint64_t t0, unsigned cyc,
		       const uint32_t *before)
{
	static const char *const csrs[RV_SNAP - 32] = {"mstatus", "mie", "mtvec", "mscratch", "mepc", "mcause",
						       "meicontext"};
	char text[80], eff[320];
	uint32_t now[RV_SNAP];
	size_t n = 0;
	rv_text_line(i, c->ipc, text, sizeof text);
	snapshot(s, c, now);
	eff[0] = '\0';
	for (int k = 0; k < RV_SNAP && n < sizeof eff; k++)
		if (now[k] != before[k])
			n += (size_t)snprintf(eff + n, sizeof eff - n, " %s=%08" PRIx32,
					      k < 32 ? rv_reg_name((unsigned)k) : csrs[k - 32], now[k]);
	for (uint32_t k = 0; k < s->ntw && n < sizeof eff; k++) {
		const char *name = cms_reg_name(s, s->tw[k].addr);
		int w = 2 * s->tw[k].size;
		if (name)
			n += (size_t)snprintf(eff + n, sizeof eff - n, " %s=%0*" PRIx32, name, w, s->tw[k].v);
		else
			n += (size_t)snprintf(eff + n, sizeof eff - n, " [0x%08" PRIx32 "]=%0*" PRIx32,
					      s->tw[k].addr, w, s->tw[k].v);
	}
	if (s->m.ncores > 1)
		fprintf(s->trace, "%10" PRIu64 "  %u  %08" PRIx32 "  %-32s %3u  %s\n", t0, c->id, c->ipc, text,
			cyc, eff[0] ? eff + 1 : "");
	else
		fprintf(s->trace, "%10" PRIu64 "  %08" PRIx32 "  %-32s %3u  %s\n", t0, c->ipc, text, cyc,
			eff[0] ? eff + 1 : "");
}

/* ---- execution (§3, §4) ------------------------------------------------------------------- */

/* Hazard3: a jump to a 32-bit instruction that is not 32-bit aligned is
 * fetched in two bus cycles (§3.3). */
static unsigned jump_extra(const struct cms *s, uint32_t target)
{
	if (s->m.rv_timing != RV_TIMING_HAZARD3 || !(target & 2))
		return 0;
	int r = cms_region_of(s, target);
	return r >= 0 && s->mem[r] && (cms_peek(s, target) & 3) == 3 ? RV_UNALIGNED_JUMP_CYCLES : 0;
}

static uint32_t clz32(uint32_t v)
{
	uint32_t n = 0;
	for (; n < 32 && !(v & 0x80000000u); n++)
		v <<= 1;
	return n;
}

static uint32_t ctz32(uint32_t v)
{
	uint32_t n = 0;
	for (; n < 32 && !(v & 1); n++)
		v >>= 1;
	return n;
}

static uint32_t cpop32(uint32_t v)
{
	uint32_t n = 0;
	for (; v; v &= v - 1)
		n++;
	return n;
}

static uint32_t ror32(uint32_t v, unsigned n)
{
	n &= 31;
	return n ? v >> n | v << (32 - n) : v;
}

static uint32_t rev8(uint32_t v)
{
	return v >> 24 | (v >> 8 & 0xFF00u) | (v << 8 & 0xFF0000u) | v << 24;
}

static uint32_t brev8(uint32_t v)
{
	uint32_t r = 0;
	for (unsigned b = 0; b < 32; b++)
		if (v >> b & 1)
			r |= 1u << ((b & ~7u) | (7 - (b & 7)));
	return r;
}

static uint32_t zip(uint32_t v)
{
	uint32_t r = 0;
	for (unsigned b = 0; b < 16; b++)
		r |= (v >> b & 1) << (2 * b) | (v >> (b + 16) & 1) << (2 * b + 1);
	return r;
}

static uint32_t unzip(uint32_t v)
{
	uint32_t r = 0;
	for (unsigned b = 0; b < 16; b++)
		r |= (v >> (2 * b) & 1) << b | (v >> (2 * b + 1) & 1) << (b + 16);
	return r;
}

static uint32_t amo(int op, uint32_t m, uint32_t b)
{
	switch (op) {
	case RV_AMOSWAP: return b;
	case RV_AMOADD: return m + b;
	case RV_AMOXOR: return m ^ b;
	case RV_AMOAND: return m & b;
	case RV_AMOOR: return m | b;
	case RV_AMOMIN: return (int32_t)m < (int32_t)b ? m : b;
	case RV_AMOMAX: return (int32_t)m > (int32_t)b ? m : b;
	case RV_AMOMINU: return m < b ? m : b;
	default: return m > b ? m : b;
	}
}

static int is_excl(int op)
{
	return op >= RV_LR_W && op <= RV_AMOMAXU;
}

void cms_rv_exec(struct cms *s, struct cm_core *c)
{
	struct rv_core *r = rvc(s, c);
	uint32_t pc = c->pc, before[RV_SNAP];
	uint64_t t0 = c->t;
	int hz = s->m.rv_timing == RV_TIMING_HAZARD3;
	uint8_t inhibit = r->inhibit;   /* a write to it counts from the next instruction on */
	c->ipc = pc;
	c->faulted = 0;
	r->cnt_written = 0;
	r->tval = 0;
	r->next = -2;
	if (s->trace) {
		snapshot(s, c, before);
		s->ntw = 0;
	}
	unsigned fx = 0;
	uint16_t p0, p1 = 0;
	s->ins_miss = 0;
	/* the PMP checks a fetch a parcel at a time (§5.1); mtval is the
	 * parcel's address */
	r->tval = pc;
	if ((s->m.rv_pmp && rv_pmp_check(s, c, pc, 2, RV_PMP_X) != 0) || cmx_fetch16(s, pc, &p0, &fx) != 0 ||
	    (rv_is32(p0) && (r->tval = pc + 2, s->m.rv_pmp) && rv_pmp_check(s, c, pc + 2, 2, RV_PMP_X) != 0) ||
	    (rv_is32(p0) && cmx_fetch16(s, pc + 2, &p1, &fx) != 0)) {
		char why[sizeof s->why];
		snprintf(why, sizeof why, "%s", s->why);
		exception(s, c, RV_EXC_FETCH_ACCESS, "%s", why);
		return;
	}
	r->tval = 0;
	struct rv_insn i;
	rv_decode((uint32_t)p0 | (uint32_t)p1 << 16, &i);
	if (i.op == RV_EBREAK) {
		/* as a debugger would halt: before it executes (§3) */
		cms_trace_event(s, c->id, c->t, "ebreak: the run stops");
		s->stop = CMS_STOP_BREAK;
		s->stop_pc = pc;
		s->stop_core = c->id;
		return;
	}
	if (i.op == RV_UNDEF) {
		exception(s, c, RV_EXC_ILLEGAL, "0x%0*" PRIx32 ", which is no instruction of RV32", i.size == 4 ? 8 : 4,
			  i.enc);
		return;
	}
	if (!rv_has(&i, c->rv)) {
		char text[80];
		rv_text_line(&i, pc, text, sizeof text);
		exception(s, c, RV_EXC_ILLEGAL, "%s (0x%0*" PRIx32 "), which %s", text, i.size == 4 ? 8 : 4, i.enc,
			  i.ext == RVX_M && (c->rv & RV_NO_M) ? "a core without the M extension does not have"
			  : i.ext == RVX_A && (c->rv & RV_NO_A) ? "a core without the A extension does not have"
			  : i.ext == RVX_ZB && !(c->rv & RV_ZB)
			  ? "a core without the bit manipulation extensions does not have"
			  : "names a register RV32E does not have");
		return;
	}
	uint32_t next = pc + i.size, target = next;
	uint32_t a = r->x[i.rs1], b = r->x[i.rs2], v = 0, addr;
	int cyc = (int)(rv_cycles(&i, s->m.rv_timing) + fx), x = 0;
	uint8_t load_rd = 0;
	/* Hazard3's bubbles (§3.3): after a load whose register this
	 * instruction uses early, and between two exclusive accesses */
	if (hz && ((r->load_rd && rv_uses_early(&i, r->load_rd)) || (r->excl_prev && is_excl(i.op))))
		cyc += RV_LOAD_USE_CYCLES;
	switch (i.op) {
	case RV_LUI: wr(s, c, i.rd, (uint32_t)i.imm << 12); break;
	case RV_AUIPC: wr(s, c, i.rd, pc + ((uint32_t)i.imm << 12)); break;
	case RV_JAL:
		target = pc + (uint32_t)i.imm;
		wr(s, c, i.rd, next);
		cyc += (int)jump_extra(s, target);
		break;
	case RV_JALR:
		target = (a + (uint32_t)i.imm) & ~1u;
		wr(s, c, i.rd, next);
		cyc += (int)jump_extra(s, target);
		break;
	case RV_BEQ: case RV_BNE: case RV_BLT: case RV_BGE: case RV_BLTU: case RV_BGEU: {
		int taken = i.op == RV_BEQ ? a == b : i.op == RV_BNE ? a != b
			  : i.op == RV_BLT ? (int32_t)a < (int32_t)b : i.op == RV_BGE ? (int32_t)a >= (int32_t)b
			  : i.op == RV_BLTU ? a < b : a >= b;
		if (taken)
			target = pc + (uint32_t)i.imm;
		if (!hz) {
			cyc += taken ? 2 : 0;   /* the C3's: no predictor (§3.3) */
			break;
		}
		/* Hazard3's predictor: the last taken backward branch is predicted
		 * taken, every other branch not taken; a misprediction costs a cycle */
		int predicted = r->bp_valid && r->bp_pc == pc;
		if (taken != predicted)
			cyc += 1 + (taken ? (int)jump_extra(s, target) : 0);
		if (taken && i.imm < 0) {
			r->bp_valid = 1;
			r->bp_pc = pc;
		} else if (predicted) {
			r->bp_valid = 0;
		}
		break;
	}
	case RV_LB: case RV_LH: case RV_LW: case RV_LBU: case RV_LHU: {
		unsigned size = i.op == RV_LW ? 4 : i.op == RV_LH || i.op == RV_LHU ? 2 : 1;
		addr = a + (uint32_t)i.imm;
		r->tval = addr;
		if (addr & (size - 1)) {
			exception(s, c, RV_EXC_LOAD_ALIGN, "%s load from 0x%08" PRIx32 ", which is not aligned",
				  size == 4 ? "word" : "halfword", addr);
			return;
		}
		if ((s->m.rv_pmp && rv_pmp_check(s, c, addr, size, RV_PMP_R) != 0) ||
		    cmx_bus_read(s, c, addr, size, &v, &x) != 0) {
			char why[sizeof s->why];
			snprintf(why, sizeof why, "%s", s->why);
			exception(s, c, RV_EXC_LOAD_ACCESS, "%s", why);
			return;
		}
		if (i.op == RV_LB)
			v = (uint32_t)(int32_t)(int8_t)v;
		else if (i.op == RV_LH)
			v = (uint32_t)(int32_t)(int16_t)v;
		wr(s, c, i.rd, v);
		load_rd = i.rd;
		cyc += x;
		break;
	}
	case RV_SB: case RV_SH: case RV_SW: {
		unsigned size = i.op == RV_SW ? 4 : i.op == RV_SH ? 2 : 1;
		addr = a + (uint32_t)i.imm;
		r->tval = addr;
		if (addr & (size - 1)) {
			exception(s, c, RV_EXC_STORE_ALIGN, "%s store to 0x%08" PRIx32 ", which is not aligned",
				  size == 4 ? "word" : "halfword", addr);
			return;
		}
		if ((s->m.rv_pmp && rv_pmp_check(s, c, addr, size, RV_PMP_W) != 0) ||
		    cmx_bus_write(s, c, addr, size, size == 4 ? b : b & (size == 2 ? 0xFFFFu : 0xFFu), &x, pc) != 0) {
			char why[sizeof s->why];
			snprintf(why, sizeof why, "%s", s->why);
			exception(s, c, RV_EXC_STORE_ACCESS, "%s", why);
			return;
		}
		if (c->faulted || s->stop != CMS_RUNNING)
			return;   /* the store reset the machine, or a model failed the run */
		cyc += x;
		break;
	}
	case RV_ADDI: wr(s, c, i.rd, a + (uint32_t)i.imm); break;
	case RV_SLTI: wr(s, c, i.rd, (int32_t)a < i.imm); break;
	case RV_SLTIU: wr(s, c, i.rd, a < (uint32_t)i.imm); break;
	case RV_XORI: wr(s, c, i.rd, a ^ (uint32_t)i.imm); break;
	case RV_ORI: wr(s, c, i.rd, a | (uint32_t)i.imm); break;
	case RV_ANDI: wr(s, c, i.rd, a & (uint32_t)i.imm); break;
	case RV_SLLI: wr(s, c, i.rd, a << i.imm); break;
	case RV_SRLI: wr(s, c, i.rd, a >> i.imm); break;
	case RV_SRAI: wr(s, c, i.rd, (uint32_t)((int32_t)a >> i.imm)); break;
	case RV_ADD: wr(s, c, i.rd, a + b); break;
	case RV_SUB: wr(s, c, i.rd, a - b); break;
	case RV_SLL: wr(s, c, i.rd, a << (b & 31)); break;
	case RV_SLT:
		/* Hazard3's hints (docs/sim_rv32.md §7): h3.block, slt x0, x0, x0,
		 * sleeps until an h3.unblock of another core (or one since its
		 * last block, which it consumes) or an interrupt that would end a
		 * wfi; h3.unblock, slt x0, x0, x1, posts the unblock to every
		 * core. Any other slt to x0 is the no-op it is elsewhere. */
		if (i.rd == 0 && i.rs1 == 0 && i.rs2 <= 1 && s->m.rv_timing == RV_TIMING_HAZARD3) {
			if (i.rs2) {
				for (int k = 0; k < s->m.ncores; k++)
					if (&s->core[k] != c)
						s->core[k].event = 1;
			} else if (c->event) {
				c->event = 0;
			} else {
				c->state = CS_WFE;
			}
			break;
		}
		wr(s, c, i.rd, (int32_t)a < (int32_t)b);
		break;
	case RV_SLTU: wr(s, c, i.rd, a < b); break;
	case RV_XOR: wr(s, c, i.rd, a ^ b); break;
	case RV_SRL: wr(s, c, i.rd, a >> (b & 31)); break;
	case RV_SRA: wr(s, c, i.rd, (uint32_t)((int32_t)a >> (b & 31))); break;
	case RV_OR: wr(s, c, i.rd, a | b); break;
	case RV_AND: wr(s, c, i.rd, a & b); break;
	case RV_FENCE: case RV_FENCE_I: break;
	case RV_ECALL:
		exception(s, c, RV_EXC_ECALL_M, "ecall");
		return;
	case RV_MRET:
		target = r->mepc;
		r->mstatus = (r->mstatus & RV_MSTATUS_MPIE ? RV_MSTATUS_MIE : 0) | RV_MSTATUS_MPIE;
		if (r->mreteirq) {   /* Xh3irq's priority stack is restored (§6.1) */
			r->preempt = r->ppreempt;
			r->ppreempt = r->pppreempt;
			r->pppreempt = 0;
		}
		r->mreteirq = 0;
		c->excl = 0;   /* the reservation goes (§3.2) */
		if (c->depth)
			c->depth--;
		cyc += (int)jump_extra(s, target);
		break;
	case RV_WFI: c->state = CS_WFI; break;
	case RV_CSRRW: case RV_CSRRS: case RV_CSRRC: case RV_CSRRWI: case RV_CSRRSI: case RV_CSRRCI: {
		int immf = i.op >= RV_CSRRWI, rw = i.op == RV_CSRRW || i.op == RV_CSRRWI;
		uint32_t operand = immf ? (uint32_t)i.imm : a, old;
		int writes = rw || (immf ? i.imm != 0 : i.rs1 != 0);
		uint32_t raw = writes ? operand : 0;
		/* a write to a read-only CSR, or a CSR the core does not have */
		if ((writes && (i.csr >> 10) == 3) || csr_get(s, c, i.csr, raw, !(rw && !i.rd), &old) != 0 ||
		    (writes && csr_put(s, c, i.csr, raw, rw ? operand : i.op == RV_CSRRS || i.op == RV_CSRRSI
							 ? old | operand : old & ~operand) != 0)) {
			char text[80];
			rv_text_line(&i, pc, text, sizeof text);
			exception(s, c, RV_EXC_ILLEGAL, "%s (0x%08" PRIx32 "): %s", text, i.enc,
				  writes && (i.csr >> 10) == 3 ? "a write to a read-only CSR"
				  : "a CSR the core does not have");
			return;
		}
		wr(s, c, i.rd, old);
		break;
	}
	case RV_MUL: wr(s, c, i.rd, a * b); break;
	case RV_MULH: wr(s, c, i.rd, (uint32_t)((uint64_t)((int64_t)(int32_t)a * (int64_t)(int32_t)b) >> 32)); break;
	case RV_MULHSU: wr(s, c, i.rd, (uint32_t)((uint64_t)((int64_t)(int32_t)a * (int64_t)(uint64_t)b) >> 32)); break;
	case RV_MULHU: wr(s, c, i.rd, (uint32_t)((uint64_t)a * b >> 32)); break;
	case RV_DIV: case RV_REM:
		if (!b)
			v = i.op == RV_DIV ? 0xFFFFFFFFu : a;
		else if (a == 0x80000000u && b == 0xFFFFFFFFu)
			v = i.op == RV_DIV ? a : 0;
		else
			v = i.op == RV_DIV ? (uint32_t)((int32_t)a / (int32_t)b) : (uint32_t)((int32_t)a % (int32_t)b);
		/* Hazard3: a cycle more when a sign is corrected (the model's: an
		 * operand is negative, §3.3) */
		if (hz && ((a | b) & 0x80000000u))
			cyc++;
		wr(s, c, i.rd, v);
		break;
	case RV_DIVU: wr(s, c, i.rd, b ? a / b : 0xFFFFFFFFu); break;
	case RV_REMU: wr(s, c, i.rd, b ? a % b : a); break;
	case RV_LR_W: case RV_SC_W:
	case RV_AMOSWAP: case RV_AMOADD: case RV_AMOXOR: case RV_AMOAND: case RV_AMOOR:
	case RV_AMOMIN: case RV_AMOMAX: case RV_AMOMINU: case RV_AMOMAXU: {
		int lr = i.op == RV_LR_W, sc = i.op == RV_SC_W;
		addr = a;
		r->tval = addr;
		/* an AMO needs both permissions; its fault is a store's (§5.1) */
		if (s->m.rv_pmp && !(addr & 3) &&
		    ((!sc && rv_pmp_check(s, c, addr, 4, RV_PMP_R) != 0) ||
		     (!lr && rv_pmp_check(s, c, addr, 4, RV_PMP_W) != 0))) {
			char why[sizeof s->why];
			snprintf(why, sizeof why, "%s", s->why);
			exception(s, c, lr ? RV_EXC_LOAD_ACCESS : RV_EXC_STORE_ACCESS, "%s", why);
			return;
		}
		if (addr & 3) {
			exception(s, c, lr ? RV_EXC_LOAD_ALIGN : RV_EXC_STORE_ALIGN, "%s at 0x%08" PRIx32
				  ", which is not aligned", rv_op_name(i.op), addr);
			return;
		}
		if (sc && !(c->excl && c->excl_addr == addr)) {
			c->excl = 0;
			wr(s, c, i.rd, 1);   /* no reservation for the word: it fails */
			load_rd = i.rd;
			break;
		}
		if (!sc && cmx_bus_read(s, c, addr, 4, &v, &x) != 0) {
			char why[sizeof s->why];
			snprintf(why, sizeof why, "%s", s->why);
			exception(s, c, lr ? RV_EXC_LOAD_ACCESS : RV_EXC_STORE_ACCESS, "%s", why);
			return;
		}
		cyc += x;
		if (lr) {
			c->excl = 1;
			c->excl_addr = addr;
			c->excl_size = 4;
			wr(s, c, i.rd, v);
			load_rd = i.rd;
			break;
		}
		if (cmx_bus_write(s, c, addr, 4, sc ? b : amo(i.op, v, b), &x, pc) != 0) {
			char why[sizeof s->why];
			snprintf(why, sizeof why, "%s", s->why);
			exception(s, c, RV_EXC_STORE_ACCESS, "%s", why);
			return;
		}
		if (c->faulted || s->stop != CMS_RUNNING)
			return;
		cyc += x;
		c->excl = 0;
		wr(s, c, i.rd, sc ? 0 : v);
		if (sc)
			load_rd = i.rd;
		break;
	}
	case RV_SH1ADD: wr(s, c, i.rd, b + (a << 1)); break;
	case RV_SH2ADD: wr(s, c, i.rd, b + (a << 2)); break;
	case RV_SH3ADD: wr(s, c, i.rd, b + (a << 3)); break;
	case RV_ANDN: wr(s, c, i.rd, a & ~b); break;
	case RV_ORN: wr(s, c, i.rd, a | ~b); break;
	case RV_XNOR: wr(s, c, i.rd, ~(a ^ b)); break;
	case RV_CLZ: wr(s, c, i.rd, clz32(a)); break;
	case RV_CTZ: wr(s, c, i.rd, ctz32(a)); break;
	case RV_CPOP: wr(s, c, i.rd, cpop32(a)); break;
	case RV_MAX: wr(s, c, i.rd, (int32_t)a > (int32_t)b ? a : b); break;
	case RV_MAXU: wr(s, c, i.rd, a > b ? a : b); break;
	case RV_MIN: wr(s, c, i.rd, (int32_t)a < (int32_t)b ? a : b); break;
	case RV_MINU: wr(s, c, i.rd, a < b ? a : b); break;
	case RV_SEXT_B: wr(s, c, i.rd, (uint32_t)(int32_t)(int8_t)a); break;
	case RV_SEXT_H: wr(s, c, i.rd, (uint32_t)(int32_t)(int16_t)a); break;
	case RV_ROL: wr(s, c, i.rd, ror32(a, 32 - (b & 31))); break;
	case RV_ROR: wr(s, c, i.rd, ror32(a, b)); break;
	case RV_RORI: wr(s, c, i.rd, ror32(a, (unsigned)i.imm)); break;
	case RV_ORC_B:
		for (unsigned k = 0; k < 4; k++)
			if (a >> (8 * k) & 0xFF)
				v |= 0xFFu << (8 * k);
		wr(s, c, i.rd, v);
		break;
	case RV_REV8: wr(s, c, i.rd, rev8(a)); break;
	case RV_BCLR: wr(s, c, i.rd, a & ~(1u << (b & 31))); break;
	case RV_BCLRI: wr(s, c, i.rd, a & ~(1u << i.imm)); break;
	case RV_BEXT: wr(s, c, i.rd, a >> (b & 31) & 1); break;
	case RV_BEXTI: wr(s, c, i.rd, a >> i.imm & 1); break;
	case RV_BINV: wr(s, c, i.rd, a ^ 1u << (b & 31)); break;
	case RV_BINVI: wr(s, c, i.rd, a ^ 1u << i.imm); break;
	case RV_BSET: wr(s, c, i.rd, a | 1u << (b & 31)); break;
	case RV_BSETI: wr(s, c, i.rd, a | 1u << i.imm); break;
	case RV_PACK: wr(s, c, i.rd, (a & 0xFFFFu) | b << 16); break;
	case RV_PACKH: wr(s, c, i.rd, (a & 0xFFu) | (b & 0xFFu) << 8); break;
	case RV_BREV8: wr(s, c, i.rd, brev8(a)); break;
	case RV_ZIP: wr(s, c, i.rd, zip(a)); break;
	case RV_UNZIP: wr(s, c, i.rd, unzip(a)); break;
	default:
		cmx_fail(s, c, "the RV32 core has no execution of %s", rv_op_name(i.op));
		return;
	}
	c->pc = target;
	r->load_rd = load_rd;
	r->excl_prev = i.op == RV_LR_W || i.op == RV_SC_W;
	unsigned total = cyc > 0 ? (unsigned)cyc : 0;
	c->cycles += total;
	c->t += cmx_core_time(s, c, total);
	if (!r->cnt_written) {
		if (!(inhibit & 1))
			r->mcycle += total;
		if (!(inhibit & 4))
			r->minstret++;
	}
	if (s->prof) {   /* --profile (§9.9): as from zero-wait memory */
		if (i.op == RV_MRET) {
			cms_prof_exc_return(s, c);
			cms_prof_resumed(s, c);
		} else {
			cms_prof_rv(s, c, (i.op == RV_JAL || i.op == RV_JALR) && i.rd != 0,
				    i.op == RV_JALR && i.rd == 0, next, (int)fx + x);
		}
	}
	if (s->trace)
		trace_insn(s, c, &i, t0, total, before);
	if (i.op == RV_WFI || c->state == CS_WFE) {
		/* WFI (and h3.block) take their cycle, then the core sleeps (§7) */
		if (s->sleep_sig)
			simc_record(&s->sc.tl, c->t, CM_SIG_SLEEP + c->id, 1);
		cms_trace_event(s, c->id, c->t, i.op == RV_WFI ? "wfi: asleep" : "h3.block: asleep");
	}
}

/* ---- reset and start (§4) --------------------------------------------------------------- */

void cms_rv_reset(struct cms *s, struct cm_core *c)
{
	struct rv_core *r = rvc(s, c);
	memset(r, 0, sizeof *r);
	r->inhibit = 5;            /* Hazard3: the counters start inhibited */
	r->noirq = 1;
	r->next = -2;
	if (s->m.rv_irqc == RV_IRQC_C3)
		r->mtvec = 1;
}

void cms_rv_start(struct cms *s, struct cm_core *c, uint32_t pc, uint32_t sp)
{
	c->state = CS_RUN;
	c->pc = c->ipc = pc & ~1u;
	if (sp)
		wr(s, c, 2, sp);
}

void cms_rv_set_mtvec(struct cms *s, int core, uint32_t v)
{
	s->rvc[core].mtvec = v;
}

/* ---- state (§10) ---------------------------------------------------------------------------- */

unsigned rvs_flags(const struct cms *s, int core)
{
	return s->core[core].rv;
}

uint32_t rvs_reg(const struct cms *s, int core, int n)
{
	const struct cm_core *c = &s->core[core];
	const struct rv_core *r = &s->rvc[core];
	switch (n) {
	case RVS_R_PC: return c->pc;
	case RVS_R_MSTATUS: return r->mstatus | RV_MSTATUS_MPP;
	case RVS_R_MIE: return r->mie;
	case RVS_R_MIP: return mip_of(s, c);
	case RVS_R_MTVEC: return r->mtvec;
	case RVS_R_MSCRATCH: return r->mscratch;
	case RVS_R_MEPC: return r->mepc;
	case RVS_R_MCAUSE: return r->mcause;
	case RVS_R_MTVAL: return 0;
	case RVS_R_MEICONTEXT: return meicontext(r);
	case RVS_R_RESERVATION: return c->excl ? c->excl_addr : 0;
	default: return n >= 0 && n < 32 ? r->x[n] : 0;
	}
}

void rvs_set_reg(struct cms *s, int core, int n, uint32_t v)
{
	struct cm_core *c = &s->core[core];
	struct rv_core *r = &s->rvc[core];
	switch (n) {
	case RVS_R_PC: c->pc = c->ipc = v & ~1u; break;
	case RVS_R_MSTATUS: r->mstatus = v & (RV_MSTATUS_MIE | RV_MSTATUS_MPIE); break;
	case RVS_R_MIE: r->mie = v & (RV_MIP_MEIP | RV_MIP_MTIP | RV_MIP_MSIP); break;
	case RVS_R_MIP: r->mip_lines = v & (RV_MIP_MTIP | RV_MIP_MSIP); break;
	case RVS_R_MTVEC: r->mtvec = v; break;
	case RVS_R_MSCRATCH: r->mscratch = v; break;
	case RVS_R_MEPC: r->mepc = v & ~1u; break;
	case RVS_R_MCAUSE: r->mcause = v; break;
	case RVS_R_MEICONTEXT: set_meicontext(r, v); break;
	case RVS_R_RESERVATION:
		c->excl = v != 0;
		c->excl_addr = v;
		c->excl_size = 4;
		break;
	default:
		if (n > 0 && n < 32)
			r->x[n] = v;
		break;
	}
}

int rvs_csr_read(struct cms *s, int core, unsigned csr, uint32_t *v)
{
	s->rvc[core].next = -2;
	return csr_get(s, &s->core[core], csr, 0, 1, v);
}

int rvs_csr_write(struct cms *s, int core, unsigned csr, uint32_t v)
{
	uint32_t old;
	if ((csr >> 10) == 3 || csr_get(s, &s->core[core], csr, v, 0, &old) != 0)
		return -1;
	s->rvc[core].next = -2;
	return csr_put(s, &s->core[core], csr, v, v);
}

void rvs_irq_line(struct cms *s, int core, uint32_t mip_bit, int high)
{
	if (core < 0 || core >= s->m.ncores)
		return;
	mip_bit &= RV_MIP_MTIP | RV_MIP_MSIP;
	if (high)
		s->rvc[core].mip_lines |= mip_bit;
	else
		s->rvc[core].mip_lines &= ~mip_bit;
}

uint32_t rvs_lowest_sp(const struct cms *s, int core) { return s->core[core].msp_min; }
uint32_t rvs_sp_top(const struct cms *s, int core) { return s->core[core].msp_top; }
uint64_t rvs_traps(const struct cms *s, int core) { return s->core[core].taken; }

static const char *const reg_names[RVS_R__COUNT - 32] = {
	"pc", "mstatus", "mie", "mip", "mtvec", "mscratch", "mepc", "mcause", "mtval", "meicontext",
	"reservation",
};

int cms_rv_reg_of(const char *name, size_t n)
{
	char w[16];
	if (!n || n >= sizeof w)
		return -1;
	memcpy(w, name, n);
	w[n] = '\0';
	if (w[0] == 'x' && w[1] >= '0' && w[1] <= '9') {
		int k = w[1] - '0';
		if (w[2] >= '0' && w[2] <= '9' && !w[3])
			k = 10 * k + (w[2] - '0');
		else if (w[2])
			return -1;
		return k < 32 && !(w[1] == '0' && w[2]) ? k : -1;
	}
	for (int k = 0; k < 32; k++)
		if (!strcmp(w, rv_reg_name((unsigned)k)))
			return k;
	if (!strcmp(w, "fp"))
		return 8;
	for (int k = 0; k < RVS_R__COUNT - 32; k++)
		if (!strcmp(w, reg_names[k]))
			return 32 + k;
	return -1;
}

const char *cms_rv_reg_text(int n)
{
	return n < 32 ? rv_reg_name((unsigned)n) : reg_names[n - 32];
}

/* ---- --disasm (§9) --------------------------------------------------------------------------- */

/* llvm-objdump -d's lines for the loaded parcels. */
void cms_rv_disasm(struct cms *s, FILE *out)
{
	for (int g = 0; g < s->m.nregions; g++) {
		const struct cm_region *rg = &s->m.regions[g];
		if (!s->mem[g] || rg->mirror)
			continue;
		const uint8_t *ld = s->loaded[g], *mem = s->mem[g];
		for (uint32_t o = 0; o + 1 < rg->size; o += 2) {
			if (!ld[o] && !ld[o + 1])
				continue;
			uint32_t w = (uint32_t)(mem[o] | mem[o + 1] << 8), pc = rg->base + o;
			int two = rv_is32((uint16_t)w) && o + 3 < rg->size && (ld[o + 2] || ld[o + 3]);
			if (two)
				w |= (uint32_t)(mem[o + 2] | mem[o + 3] << 8) << 16;
			struct rv_insn i;
			struct rv_text t;
			rv_decode(w, &i);
			if (rv_is32((uint16_t)w) && !two)
				memset(&i, 0, sizeof i);
			rv_text(&i, pc, &t);
			if (two)
				fprintf(out, "%8" PRIx32 ": %08" PRIx32 "     \t%s", pc, w, t.mnem);
			else
				fprintf(out, "%8" PRIx32 ": %04" PRIx32 "         \t%s", pc, w & 0xFFFFu, t.mnem);
			if (t.ops[0])
				fprintf(out, "\t%s", t.ops);
			fputc('\n', out);
			if (two)
				o += 2;
		}
	}
}
