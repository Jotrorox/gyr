/* sim_cm_io.c: the Cortex-M simulator's files and text — the .machine
 * record, Intel HEX images, the script's own statements, the write
 * hook's regions, the report, the trace, the VCD and the disassembly.
 * The specification is docs/sim_cm.md (§2, §9, §10). */

#include "sim_cm_impl.h"
#include "sim_dma.h"

#include <inttypes.h>
#include <string.h>

/* ---- the machine record (§2) ------------------------------------------------------- */

static int word_is(const struct simc_line *l, uint32_t a, uint32_t b, const char *w)
{
	return simc_tok_is(l, a, b, w);
}

/* The next token as a number up to max; 0, or -1. */
static int num_tok(struct simc_line *l, uint64_t max, uint64_t *v)
{
	uint32_t a, b;
	return simc_token(l, 1, &a, &b) && simc_parse_num(l->text, a, b, v) == 0 && *v <= max ? 0 : -1;
}

static int name_tok(struct simc_line *l, char *out, size_t n)
{
	uint32_t a, b;
	if (!simc_token(l, 1, &a, &b) || b - a >= n)
		return -1;
	memcpy(out, l->text + a, b - a);
	out[b - a] = '\0';
	return 0;
}

static int overlaps(const struct cm_machine *m, uint32_t base, uint32_t size)
{
	for (int k = 0; k < m->nregions; k++) {
		const struct cm_region *r = &m->regions[k];
		if (base < r->base + (uint64_t)r->size && r->base < base + (uint64_t)size)
			return 1;
	}
	return 0;
}

/* NAME BASE SIZE: a region's place, checked; 0, or -1 after reporting. */
static int place(struct cm_machine *m, struct simc_line *l, span stmt, struct cm_region *r)
{
	uint64_t base, size;
	if (name_tok(l, r->name, sizeof r->name) != 0 || num_tok(l, 0xFFFFFFFFu, &base) != 0 ||
	    num_tok(l, 0xFFFFFFFFu, &size) != 0) {
		error_at(stmt, "%s NAME BASE SIZE ... (a name of at most 15 characters, 32-bit numbers)",
			 r->kind == CM_MEM_PERIPH ? "periph KIND" : "region");
		return -1;
	}
	if (!size || base + size > 0x100000000ull || base + size > PPB_BASE) {
		error_at(stmt, "a region is not empty and ends at the system space (0xe0000000) at the latest");
		return -1;
	}
	if (overlaps(m, (uint32_t)base, (uint32_t)size)) {
		error_at(stmt, "region '%s' overlaps another one", r->name);
		return -1;
	}
	r->base = (uint32_t)base;
	r->size = (uint32_t)size;
	return 0;
}

/* An architecture's name and, for rv32, the flags after it (§2 of
 * docs/sim_rv32.md): *rv gets 0 for an Arm architecture (*arch it), or
 * RV_ON with the flags. 0, or -1. */
static int arch_tok(struct simc_line *l, uint8_t *arch, uint8_t *rv)
{
	uint32_t c, e;
	if (!simc_token(l, 1, &c, &e))
		return -1;
	*rv = 0;
	if (word_is(l, c, e, "v6m")) {
		*arch = CM_V6M;
		return 0;
	}
	if (word_is(l, c, e, "v7em")) {
		*arch = CM_V7EM;
		return 0;
	}
	if (word_is(l, c, e, "v8m-main")) {
		*arch = CM_V8M_MAIN;
		return 0;
	}
	if (!word_is(l, c, e, "rv32"))
		return -1;
	*rv = RV_ON;
	for (;;) {
		struct simc_line save = *l;
		if (!simc_token(l, 1, &c, &e))
			return 0;
		if (word_is(l, c, e, "e"))
			*rv |= RV_E;
		else if (word_is(l, c, e, "no_a"))
			*rv |= RV_NO_A;
		else if (word_is(l, c, e, "zb"))
			*rv |= RV_ZB;
		else if (word_is(l, c, e, "no_m"))
			*rv |= RV_NO_M;
		else {
			*l = save;   /* the statement's end reports it */
			return 0;
		}
	}
}

int cm_machine_load(uint32_t file, struct cm_machine *m)
{
	const struct source_file *f = diag_file(file);
	int before = diag_error_count(), version = 0, named = 0, clocked = 0, booted = 0, nvic = 0;
	uint32_t pos = 0;
	struct simc_line l;
	memset(m, 0, sizeof *m);
	m->arch = CM_V6M;
	m->ncores = 1;
	m->prio_bits = 2;
	m->nirqs = 32;
	m->cpuid = 0x410CC601u;
	while (simc_next_line(f, file, &pos, &l)) {
		uint32_t a, b, c, e;
		uint64_t v, w;
		if (!simc_token(&l, 1, &a, &b))
			continue;
		struct simc_line rest = l;
		uint32_t lend = b;
		while (simc_token(&rest, 1, &c, &e))
			lend = e;
		span stmt = simc_span(&l, a, lend);
		if (!version) {
			if (!word_is(&l, a, b, "version") || num_tok(&l, 1, &v) != 0 || v != 1) {
				error_at(stmt, "a machine record starts with 'version 1'");
				return diag_error_count() - before;
			}
			version = 1;
		} else if (word_is(&l, a, b, "machine")) {
			if (name_tok(&l, m->name, sizeof m->name) != 0) {
				error_at(stmt, "machine NAME (at most 31 characters)");
				continue;
			}
			named = 1;
		} else if (word_is(&l, a, b, "arch")) {
			uint8_t arch = m->arch, rv;
			if (arch_tok(&l, &arch, &rv) != 0) {
				error_at(stmt, "arch v6m, v7em, v8m-main or rv32 [e] [no_a] [no_m] [zb] (the simulator "
					 "models ARMv6-M, ARMv7E-M, ARMv8-M Main and RV32)");
				continue;
			}
			m->arch = arch;
			for (int k = 0; k < CM_MAX_CORES; k++)
				m->rv[k] = rv;
			if (m->arch == CM_V8M_MAIN && m->cpuid == 0x410CC601u)
				m->cpuid = 0x411FD210u;   /* Cortex-M33 r1p0 */
			if (m->arch == CM_V7EM && m->cpuid == 0x410CC601u)
				m->cpuid = 0x410FC241u;   /* Cortex-M4 r0p1 */
		} else if (word_is(&l, a, b, "core")) {
			/* one core of another architecture (docs/sim_rv32.md §2) */
			uint8_t arch = m->arch, rv;
			if (num_tok(&l, CM_MAX_CORES - 1, &v) != 0 || arch_tok(&l, &arch, &rv) != 0) {
				error_at(stmt, "core N v6m|v7em|v8m-main|rv32 [e] [no_a] [no_m] [zb] (N below CM_MAX_CORES = %d)",
					 CM_MAX_CORES);
				continue;
			}
			m->rv[v] = rv;
			if (!rv) {
				m->arch = arch;
				if (m->arch == CM_V8M_MAIN && m->cpuid == 0x410CC601u)
					m->cpuid = 0x411FD210u;
				if (m->arch == CM_V7EM && m->cpuid == 0x410CC601u)
					m->cpuid = 0x410FC241u;
			}
		} else if (word_is(&l, a, b, "irqc")) {
			if (!simc_token(&l, 1, &c, &e) || (!word_is(&l, c, e, "none") &&
			    !word_is(&l, c, e, "xh3irq") && !word_is(&l, c, e, "c3"))) {
				error_at(stmt, "irqc none|xh3irq|c3 (the RV32 cores' interrupt controller)");
				continue;
			}
			m->rv_irqc = word_is(&l, c, e, "xh3irq") ? RV_IRQC_XH3IRQ
				   : word_is(&l, c, e, "c3") ? RV_IRQC_C3 : RV_IRQC_NONE;
		} else if (word_is(&l, a, b, "timing")) {
			if (!simc_token(&l, 1, &c, &e) || (!word_is(&l, c, e, "hazard3") && !word_is(&l, c, e, "c3"))) {
				error_at(stmt, "timing hazard3|c3 (the RV32 cores' cycle table)");
				continue;
			}
			m->rv_timing = word_is(&l, c, e, "c3") ? RV_TIMING_C3 : RV_TIMING_HAZARD3;
		} else if (word_is(&l, a, b, "pmp")) {
			/* the RV32 cores' PMP (docs/sim_rv32.md §5.1): entries, granule, NAPOT only */
			uint64_t g;
			if (num_tok(&l, 16, &v) != 0 || !v || num_tok(&l, 1u << 30, &g) != 0 || g < 4 || (g & (g - 1))) {
				error_at(stmt, "pmp N GRANULE [napot] (1 to 16 entries, a granule of a power of two of "
					 "at least 4 bytes)");
				continue;
			}
			m->rv_pmp = (uint8_t)v;
			for (m->rv_pmp_grain = 0; (4ull << m->rv_pmp_grain) < g; m->rv_pmp_grain++)
				;
			if (simc_token(&l, 1, &c, &e)) {
				if (!word_is(&l, c, e, "napot")) {
					error_at(stmt, "pmp N GRANULE [napot] (1 to 16 entries, a granule of a power of two "
						 "of at least 4 bytes)");
					continue;
				}
				m->rv_pmp_napot = 1;
			}
		} else if (word_is(&l, a, b, "mtval")) {
			m->rv_mtval = 1;   /* an access fault writes its address to mtval */
		} else if (word_is(&l, a, b, "irqs")) {
			if (num_tok(&l, CM_MAX_IRQS, &v) != 0 || !v) {
				error_at(stmt, "irqs N (external interrupts, 1 to CM_MAX_IRQS = %d)", CM_MAX_IRQS);
				continue;
			}
			m->nirqs = (uint8_t)v;
		} else if (word_is(&l, a, b, "entry")) {
			if (num_tok(&l, CM_MAX_CORES - 1, &v) != 0 || !v || num_tok(&l, 0xFFFFFFFFu, &w) != 0) {
				error_at(stmt, "entry N PC SP (a core other than core 0, released at reset)");
				continue;
			}
			m->entry_pc[v] = (uint32_t)w;
			if (num_tok(&l, 0xFFFFFFFFu, &w) != 0) {
				error_at(stmt, "entry N PC SP (a core other than core 0, released at reset)");
				continue;
			}
			m->entry_sp[v] = (uint32_t)w;
			m->entry[v] = 1;
		} else if (word_is(&l, a, b, "fpu")) {
			if (!simc_token(&l, 1, &c, &e) || !word_is(&l, c, e, "sp")) {
				error_at(stmt, "fpu sp (the single-precision FPU: ARMv7E-M's FPv4-SP, ARMv8-M Main's FPv5-SP)");
				continue;
			}
			m->fpu = 1;
		} else if (word_is(&l, a, b, "mpu")) {
			if (num_tok(&l, CM_MPU_MAX, &v) != 0 || !v) {
				error_at(stmt, "mpu N (the regions of ARMv8-M's MPU, 1 to %d)", CM_MPU_MAX);
				continue;
			}
			m->mpu = (uint8_t)v;
		} else if (word_is(&l, a, b, "clock")) {
			if (num_tok(&l, 1000000000000ull, &v) != 0 || !v) {
				error_at(stmt, "clock HZ (a frequency in Hz)");
				continue;
			}
			m->clock_hz = v;
			clocked = 1;
		} else if (word_is(&l, a, b, "cores")) {
			if (num_tok(&l, CM_MAX_CORES, &v) != 0 || !v) {
				error_at(stmt, "cores N (1 to CM_MAX_CORES = %d)", CM_MAX_CORES);
				continue;
			}
			m->ncores = (uint8_t)v;
		} else if (word_is(&l, a, b, "cpuid")) {
			if (num_tok(&l, 0xFFFFFFFFu, &v) != 0) {
				error_at(stmt, "cpuid VALUE (32 bits)");
				continue;
			}
			m->cpuid = (uint32_t)v;
		} else if (word_is(&l, a, b, "nvic")) {
			int v8 = m->arch >= CM_V7EM;
			if (num_tok(&l, v8 ? CM_MAX_IRQS : CM_V6M_MAX_IRQS, &v) != 0 || num_tok(&l, 8, &w) != 0 ||
			    (v8 ? w < 3 : w != 2)) {
				error_at(stmt, "nvic IRQS BITS (ARMv6-M: up to %d interrupts and 2 priority bits; "
					 "ARMv7E-M and ARMv8-M Main, after its arch statement: up to CM_MAX_IRQS = %d and 3 to 8)",
					 CM_V6M_MAX_IRQS, CM_MAX_IRQS);
				continue;
			}
			nvic = 1;
			m->nirqs = (uint8_t)v;
			m->prio_bits = (uint8_t)w;
		} else if (word_is(&l, a, b, "boot")) {
			if (num_tok(&l, 0xFFFFFFFFu, &v) != 0 || (v & 0xFF)) {
				error_at(stmt, "boot ADDR (the vector table at reset, aligned to 256 bytes)");
				continue;
			}
			m->boot = (uint32_t)v;
			booted = 1;
		} else if (word_is(&l, a, b, "systick-ref")) {
			if (num_tok(&l, 0xFFFFFFFFu, &v) != 0) {
				error_at(stmt, "systick-ref CYCLES (processor cycles per reference tick; 0: none)");
				continue;
			}
			m->systick_ref = (uint32_t)v;
		} else if (word_is(&l, a, b, "region") || word_is(&l, a, b, "periph")) {
			int dev = word_is(&l, a, b, "periph");
			if (m->nregions == CM_MAX_REGIONS || (dev && m->nperiphs == CM_MAX_PERIPHS)) {
				error_at(stmt, "too many %s (CM_MAX_REGIONS = %d, CM_MAX_PERIPHS = %d)",
					 dev ? "peripherals" : "regions", CM_MAX_REGIONS, CM_MAX_PERIPHS);
				continue;
			}
			struct cm_region r;
			memset(&r, 0, sizeof r);
			r.cost = 2;
			struct cm_periph_cfg *p = dev ? &m->periphs[m->nperiphs] : NULL;
			if (dev) {
				memset(p, 0, sizeof *p);
				r.kind = CM_MEM_PERIPH;
				if (name_tok(&l, p->kind, sizeof p->kind) != 0) {
					error_at(stmt, "periph KIND NAME BASE SIZE [cost N] [KEY VALUE]...");
					continue;
				}
			} else {
				r.kind = CM_MEM_RAM;
			}
			if (place(m, &l, stmt, &r) != 0)
				continue;
			int bad = 0;
			if (!dev) {
				char acc[8];
				if (name_tok(&l, acc, sizeof acc) != 0 ||
				    (strcmp(acc, "r") && strcmp(acc, "rw") && strcmp(acc, "rx") && strcmp(acc, "rwx"))) {
					error_at(stmt, "region NAME BASE SIZE r|rw|rx|rwx [cost 1|2] [wait N] [miss N line N] "
						 "(a line a power of two from 4 to 4096 dividing the size)");
					continue;
				}
				r.kind = strchr(acc, 'w') ? CM_MEM_RAM : CM_MEM_ROM;
				r.exec = strchr(acc, 'x') != NULL;
			}
			while (!bad && simc_token(&l, 1, &c, &e)) {
				char key[16];
				if (e - c >= sizeof key) {
					bad = 1;
					break;
				}
				memcpy(key, l.text + c, e - c);
				key[e - c] = '\0';
				if (num_tok(&l, 0xFFFFFFFFu, &v) != 0) {
					bad = 1;
					break;
				}
				if (!strcmp(key, "cost") && v >= 1 && v <= 2)
					r.cost = (uint8_t)v;
				else if (!dev && !strcmp(key, "wait") && v <= 255)
					r.wait = (uint8_t)v;
				else if (!dev && !strcmp(key, "miss") && v <= 1000)
					r.miss = (uint16_t)v;
				else if (!dev && !strcmp(key, "line") && v >= 4 && v <= 4096 && !(v & (v - 1)))
					r.line = (uint16_t)v;
				else if (dev && strcmp(key, "cost") && p->nparams < CM_MAX_PARAMS) {
					snprintf(p->params[p->nparams].key, sizeof p->params[0].key, "%s", key);
					p->params[p->nparams++].value = (uint32_t)v;
				} else
					bad = 1;
			}
			if (!bad && r.miss && (!r.line || r.size % r.line))
				bad = 1;
			if (bad) {
				error_at(stmt, dev ? "periph KIND NAME BASE SIZE [cost 1|2] [KEY VALUE]... (at most "
					 "CM_MAX_PARAMS = 4 parameters)"
					 : "region NAME BASE SIZE r|rw|rx|rwx [cost 1|2] [wait N] [miss N line N] "
					 "(a line a power of two from 4 to 4096 dividing the size)");
				continue;
			}
			if (dev) {
				snprintf(p->name, sizeof p->name, "%s", r.name);
				p->base = r.base;
				p->size = r.size;
				r.periph = m->nperiphs++;
			}
			m->regions[m->nregions++] = r;
			continue;
		} else if (word_is(&l, a, b, "mirror")) {
			/* mirror NAME OF: region NAME is region OF's bytes again (docs/sim_esp.md §2) */
			char rn[16], on[16];
			int ri = -1, oi = -1;
			if (name_tok(&l, rn, sizeof rn) != 0 || name_tok(&l, on, sizeof on) != 0) {
				error_at(stmt, "mirror NAME OF (two regions of the same size, declared before)");
				continue;
			}
			for (int k = 0; k < m->nregions; k++) {
				if (m->regions[k].kind == CM_MEM_PERIPH)
					continue;
				if (!strcmp(m->regions[k].name, rn))
					ri = k;
				if (!strcmp(m->regions[k].name, on))
					oi = k;
			}
			if (ri < 0 || oi < 0 || ri == oi || m->regions[ri].size != m->regions[oi].size ||
			    m->regions[ri].mirror || m->regions[oi].mirror) {
				error_at(stmt, "mirror NAME OF (two regions of the same size, declared before; "
					 "neither a mirror already)");
				continue;
			}
			m->regions[ri].mirror = (uint8_t)(oi + 1);
		} else if (word_is(&l, a, b, "maskrom")) {
			/* maskrom FILE SHA256 REGION...: the mask ROM's ELF file and the
			 * regions it fills (docs/sim_esp.md §14) */
			char sha[72], rn[16];
			int bad = name_tok(&l, m->maskrom_file, sizeof m->maskrom_file) != 0 ||
				  name_tok(&l, sha, sizeof sha) != 0 || strlen(sha) != 64 ||
				  cms_maskrom_sha(sha, m->maskrom_sha) != 0;
			m->maskrom_regions = 0;
			while (!bad && simc_token(&l, 1, &c, &e)) {
				int ri = -1;
				if (e - c >= sizeof rn) {
					bad = 1;
					break;
				}
				memcpy(rn, l.text + c, e - c);
				rn[e - c] = '\0';
				for (int k = 0; k < m->nregions && k < 32; k++)
					if (m->regions[k].kind == CM_MEM_ROM && !m->regions[k].mirror &&
					    !strcmp(m->regions[k].name, rn))
						ri = k;
				if (ri < 0)
					bad = 1;
				else
					m->maskrom_regions |= 1u << ri;
			}
			if (bad || !m->maskrom_regions) {
				error_at(stmt, "maskrom FILE SHA256 REGION... (a file name, its SHA-256 as 64 "
					 "hexadecimal digits, and read-only regions declared before)");
				m->maskrom_file[0] = '\0';
				continue;
			}
			for (int k = 0; k < m->nregions && k < 32; k++)
				if (m->regions[k].kind != CM_MEM_PERIPH && m->regions[k].mirror &&
				    (m->maskrom_regions >> (m->regions[k].mirror - 1) & 1))
					m->maskrom_regions |= 1u << k;
			continue;
		} else if (word_is(&l, a, b, "pins")) {
			int bad = 0;
			while (simc_token(&l, 1, &c, &e)) {
				if (m->npins == CM_MAX_PINS || e - c >= sizeof m->pin_names[0]) {
					bad = 1;
					break;
				}
				memcpy(m->pin_names[m->npins], l.text + c, e - c);
				m->pin_names[m->npins][e - c] = '\0';
				m->npins++;
			}
			if (bad)
				error_at(stmt, "pins NAME... (at most CM_MAX_PINS = %d, names of at most 11 "
					 "characters)", CM_MAX_PINS);
			continue;
		} else if (word_is(&l, a, b, "irq")) {
			if (num_tok(&l, CM_MAX_IRQS - 1, &v) != 0 ||
			    name_tok(&l, m->irq_names[v], sizeof m->irq_names[0]) != 0) {
				error_at(stmt, "irq N NAME (N below CM_MAX_IRQS = %d)", CM_MAX_IRQS);
				continue;
			}
		} else {
			error_at(simc_span(&l, a, b), "unknown statement '%.*s' (version, machine, arch, fpu, mpu, clock, "
				 "cores, cpuid, nvic, boot, systick-ref, region, periph, pins, irq; core, irqc, "
				 "timing, irqs, entry; mirror, maskrom)",
				 (int)(b - a), l.text + a);
			continue;
		}
		if (simc_token(&l, 1, &c, &e))
			error_at(simc_span(&l, c, e), "unexpected '%.*s' at the end of the statement",
				 (int)(e - c), l.text + c);
	}
	if (diag_error_count() != before)
		return diag_error_count() - before;
	if (!version || !named || !clocked || !booted)
		error_at((span){file, f->len, f->len}, "a machine record needs 'version 1', 'machine', "
			 "'clock' and 'boot'");
	else if (!m->nregions)
		error_at((span){file, f->len, f->len}, "a machine record needs a region of memory");
	else if (m->fpu && m->arch < CM_V7EM)
		error_at((span){file, f->len, f->len}, "'fpu sp' needs 'arch v7em' or 'arch v8m-main'");
	else if (m->mpu && m->arch != CM_V8M_MAIN)
		error_at((span){file, f->len, f->len}, "'mpu N' needs 'arch v8m-main' (ARMv6-M's MPU is not "
			 "modelled)");
	else {
		/* the RV32 cores' part (docs/sim_rv32.md §2) */
		int rv = 0, arm = 0, matrix = 0;
		for (int k = 0; k < m->ncores; k++)
			if (m->rv[k])
				rv++;
			else
				arm++;
		for (int k = 0; k < m->nperiphs; k++)
			matrix |= !strcmp(m->periphs[k].kind, "intmatrix");
		for (int k = m->ncores; k < CM_MAX_CORES; k++) {
			if (m->entry[k])
				error_at((span){file, f->len, f->len}, "'entry %d' names a core the machine does not "
					 "have", k);
			m->rv[k] = 0;
		}
		if (rv && !arm && nvic)
			error_at((span){file, f->len, f->len}, "'nvic' is an Arm core's; an RV32 machine has "
				 "'irqs N' and 'irqc'");
		else if (!rv && (m->rv_irqc || m->rv_timing || m->rv_pmp || m->rv_mtval))
			error_at((span){file, f->len, f->len}, "'irqc', 'timing', 'pmp' and 'mtval' need an RV32 core "
				 "('arch rv32' or 'core N rv32')");
		else if (m->rv_irqc == RV_IRQC_C3 && !matrix)
			error_at((span){file, f->len, f->len}, "'irqc c3' needs the interrupt matrix: a 'periph "
				 "intmatrix'");
	}
	return diag_error_count() - before;
}

static void print_size(char *buf, size_t n, uint32_t size)
{
	if (size >= 1024 && size % 1024 == 0)
		snprintf(buf, n, "%" PRIu32 " KiB", size / 1024);
	else
		snprintf(buf, n, "%" PRIu32 " B", size);
}

/* An RV32 core's ISA as a -march string. */
static const char *rv_isa(unsigned rv, char *buf, size_t n)
{
	snprintf(buf, n, "rv32%s%s%sc_zicsr%s", rv & RV_E ? "e" : "i", rv & RV_NO_M ? "" : "m", rv & RV_NO_A ? "" : "a",
		 rv & RV_ZB ? "_zba_zbb_zbs_zbkb" : "");
	return buf;
}

void cm_machine_print(FILE *out, const struct cm_machine *m)
{
	const char *arm = m->arch == CM_V8M_MAIN ? (m->fpu ? "ARMv8-M Main with FPv5-SP" : "ARMv8-M Main")
			  : m->arch == CM_V7EM ? (m->fpu ? "ARMv7E-M with FPv4-SP" : "ARMv7E-M")
					       : "ARMv6-M";
	int rv = 0;
	char isa[48];
	for (int k = 0; k < m->ncores; k++)
		rv += m->rv[k] != 0;
	fprintf(out, "machine   %s (%s, %u core%s, %" PRIu64 " Hz)\n", m->name,
		!rv ? arm : rv == m->ncores ? "RV32" : "mixed", m->ncores, m->ncores == 1 ? "" : "s", m->clock_hz);
	if (m->mpu)
		fprintf(out, "mpu       %u regions (ARMv8-M's PMSAv8), off at reset\n", m->mpu);
	if (m->core_hz && m->core_hz != m->clock_hz)
		fprintf(out, "core      %" PRIu64 " Hz at reset, until the program changes clk_sys; the time base is the machine's clock\n", m->core_hz);
	if (rv) {
		static const char *const irqc[3] = {"none (the lines ORed into mip.MEIP)", "Xh3irq",
						    "the ESP32-C3's interrupt matrix"};
		static const char *const timing[2] = {"Hazard3", "the ESP32-C3's core (the model's)"};
		for (int k = 0; k < m->ncores; k++)
			fprintf(out, "core %d    %s\n", k, m->rv[k] ? rv_isa(m->rv[k], isa, sizeof isa) : arm);
		fprintf(out, "irqc      %s, %u external interrupts\n", irqc[m->rv_irqc], m->nirqs);
		fprintf(out, "timing    %s\n", timing[m->rv_timing]);
		if (m->rv_pmp)
			fprintf(out, "pmp       %u entries, granule %u bytes, %s, off at reset\n", m->rv_pmp,
				4u << m->rv_pmp_grain, m->rv_pmp_napot ? "NA4 and NAPOT only (no TOR)" : "TOR, NA4 and NAPOT");
		if (m->rv_mtval)
			fprintf(out, "mtval     an access fault's address (else 0, as Hazard3's)\n");
		for (int k = 1; k < m->ncores; k++)
			if (m->entry[k])
				fprintf(out, "entry     core %d released at reset at 0x%08" PRIx32 ", sp 0x%08" PRIx32
					"\n", k, m->entry_pc[k], m->entry_sp[k]);
	}
	if (rv < m->ncores) {
		fprintf(out, "cpuid     0x%08" PRIx32 "\n", m->cpuid);
		fprintf(out, "nvic      %u interrupts, %u priority bits (%u levels)\n", m->nirqs, m->prio_bits,
			1u << m->prio_bits);
	}
	fprintf(out, "boot      0x%08" PRIx32 "\n", m->boot);
	if (m->stage2_size)
		fprintf(out, "stage2    %" PRIu32 " bytes at 0x%08" PRIx32 ", run at 0x%08" PRIx32 "%s, when "
			"the image holds them\n", m->stage2_size, m->stage2_at, m->stage2_load,
			m->stage2_crc ? " after their CRC-32 is checked" : "");
	if (m->imagedef_scan)
		fprintf(out, "imagedef  the boot ROM starts an image by its IMAGE_DEF block within %" PRIu32
			" bytes at 0x%08" PRIx32 "\n", m->imagedef_scan, m->imagedef_at);
	if (rv < m->ncores && m->systick_ref)   /* no SysTick on an RV32 core */
		fprintf(out, "systick   processor clock, or a reference tick every %" PRIu32 " cycles\n",
			m->systick_ref);
	else if (rv < m->ncores)
		fprintf(out, "systick   processor clock (no reference: CLKSOURCE reads 1)\n");
	for (int k = 0; k < m->nregions; k++) {
		const struct cm_region *r = &m->regions[k];
		char sz[24];
		print_size(sz, sizeof sz, r->size);
		if (r->kind == CM_MEM_PERIPH) {
			const struct cm_periph_cfg *p = &m->periphs[r->periph];
			fprintf(out, "periph    %-9s 0x%08" PRIx32 "  %-8s %s, cost %u", r->name, r->base, sz,
				p->kind, r->cost);
			if (r->wait)
				fprintf(out, ", wait %u", r->wait);
			for (int j = 0; j < p->nparams; j++)
				fprintf(out, ", %s %" PRIu32, p->params[j].key, p->params[j].value);
			fputc('\n', out);
			continue;
		}
		fprintf(out, "region    %-9s 0x%08" PRIx32 "  %-8s %-3s  cost %u", r->name, r->base, sz,
			r->kind == CM_MEM_RAM ? (r->exec ? "rwx" : "rw") : (r->exec ? "rx" : "r"), r->cost);
		if (r->wait)
			fprintf(out, ", wait %u", r->wait);
		if (r->miss)
			fprintf(out, ", miss %u per %u-byte line", r->miss, r->line);
		if (r->mirror)
			fprintf(out, ", the bytes of %s", m->regions[r->mirror - 1].name);
		fputc('\n', out);
	}
	if (m->maskrom_file[0]) {
		fprintf(out, "maskrom   %s, sha256 ", m->maskrom_file);
		for (int k = 0; k < 32; k++)
			fprintf(out, "%02x", m->maskrom_sha[k]);
		fprintf(out, ", in");
		for (int k = 0; k < m->nregions && k < 32; k++)
			if (m->maskrom_regions >> k & 1)
				fprintf(out, " %s", m->regions[k].name);
		fputc('\n', out);
	}
	if (m->npins) {
		fprintf(out, "pins     ");
		for (int p = 0; p < m->npins; p++)
			fprintf(out, " %s", m->pin_names[p]);
		fputc('\n', out);
	}
	for (int n = 0; n < CM_MAX_IRQS; n++)
		if (m->irq_names[n][0])
			fprintf(out, "irq       %d %s\n", n, m->irq_names[n]);
}

/* ---- images (§9) --------------------------------------------------------------------- */

static int hex_put(void *ctx, uint32_t addr, uint8_t b, span sp)
{
	struct cms *s = ctx;
	if (cms_load_bytes(s, addr, &b, 1) != 0) {
		error_at(sp, "data at 0x%08" PRIx32 " is in no memory region of the %s", addr, s->m.name);
		return -1;
	}
	return 0;
}

int cms_load_hex(struct cms *s, uint32_t file)
{
	return simc_read_hex(file, hex_put, s);
}

int cms_load_regions(struct cms *s, uint32_t file)
{
	return simc_load_regions(&s->sc, file, 0xFFFFFFFFu, 0xFFFFFFFFu);
}

/* ---- the script's own statements (§9.1) ------------------------------------------------ */

static const char *host_pin_name(void *ctx, int pin)
{
	return ((struct cms *)ctx)->m.pin_names[pin];
}

static int host_pin_logic(void *ctx, int pin)
{
	return cms_pin_logic(ctx, pin);
}

static int host_mem_ok(void *ctx, uint32_t addr)
{
	struct cms *s = ctx;
	int r = cms_region_of(s, addr);
	return r >= 0 && s->mem[r] != NULL;
}

static uint8_t host_peek(void *ctx, uint32_t addr)
{
	return cms_peek(ctx, addr);
}

/* An interrupt by number or by the machine's name for it; -1 when neither. */
static int irq_of(const struct cms *s, const struct simc_line *l, uint32_t a, uint32_t b)
{
	uint64_t v;
	if (simc_parse_num(l->text, a, b, &v) == 0)
		return v < s->m.nirqs ? (int)v : -1;
	for (int n = 0; n < s->m.nirqs; n++)
		if (s->m.irq_names[n][0] && simc_tok_is(l, a, b, s->m.irq_names[n]))
			return n;
	return -1;
}

/* at TIME: irq N|NAME; at TIME: nmi. */
static int host_at(void *ctx, struct simc_script *sc, struct simc_line *l, uint32_t a, uint32_t b,
		   span stmt, struct simc_ev *m)
{
	struct cms *s = ctx;
	uint32_t c, e;
	(void)sc;
	if (simc_tok_is(l, a, b, "nmi")) {
		m->ext = 1;
	} else if (simc_tok_is(l, a, b, "irq")) {
		int n;
		if (!simc_token(l, 1, &c, &e) || (n = irq_of(s, l, c, e)) < 0) {
			error_at(stmt, "at TIME: irq N (an interrupt of the %s by number below %u, or by name)",
				 s->m.name, s->m.nirqs);
			return -1;
		}
		m->ext = 2;
		m->x = n;
	} else {
		/* a sensor on the I2C bus (sim_cm_i2c.c), the USB-Serial-JTAG (sim_esp.c) */
		int r = cms_i2c_at(s, l, a, b, stmt, m);
		if (!r)
			r = cms_esp_at(s, sc, l, a, b, stmt, m);
		if (r <= 0)
			return r;
	}
	if (simc_token(l, 1, &c, &e)) {
		error_at(simc_span(l, c, e), "unexpected '%.*s' at the end of the statement", (int)(e - c),
			 l->text + c);
		return -1;
	}
	return 1;
}

enum { XC_REG = 1, XC_CYCLES, XC_ASLEEP, XC_EXC, XC_TAILS, XC_BOOTSEL };

static int reg_of(const struct simc_line *l, uint32_t a, uint32_t b)
{
	static const struct { const char *n; int r; } regs[] = {
		{"sp", CMS_R_SP}, {"lr", CMS_R_LR}, {"pc", CMS_R_PC}, {"xpsr", CMS_R_XPSR},
		{"msp", CMS_R_MSP}, {"psp", CMS_R_PSP}, {"primask", CMS_R_PRIMASK},
		{"control", CMS_R_CONTROL}, {"basepri", CMS_R_BASEPRI}, {"faultmask", CMS_R_FAULTMASK},
		{"msplim", CMS_R_MSPLIM}, {"psplim", CMS_R_PSPLIM}, {"fpscr", CMS_R_FPSCR},
		{"fpccr", CMS_R_FPCCR}, {"cfsr", CMS_R_CFSR}, {"hfsr", CMS_R_HFSR},
	};
	for (int k = 0; k < 13; k++) {
		char n[4];
		snprintf(n, sizeof n, "r%d", k);
		if (simc_tok_is(l, a, b, n))
			return k;
	}
	for (int k = 0; k < 32; k++) {
		char n[4];
		snprintf(n, sizeof n, "s%d", k);
		if (simc_tok_is(l, a, b, n))
			return CMS_R_S0 + k;
	}
	for (size_t k = 0; k < sizeof regs / sizeof regs[0]; k++)
		if (simc_tok_is(l, a, b, regs[k].n))
			return regs[k].r;
	return -1;
}

/* expect bootsel after T1 before T2 (docs/sim_rp2.md §2.3): the run stopped
 * by the boot ROM's reboot into BOOTSEL, at a time in [T1, T2]. */
static int expect_bootsel(struct cms *s, struct simc_script *sc, struct simc_line *l, span stmt)
{
	uint64_t *w = arena_alloc(sc->a, 2 * sizeof *w);
	static const char *const words[2] = {"after", "before"};
	for (int k = 0; k < 2; k++) {
		uint32_t c, e, tc, te;
		if (!simc_token(l, 1, &c, &e) || !simc_tok_is(l, c, e, words[k]) || !simc_token(l, 1, &tc, &te) ||
		    simc_parse_time(s->m.clock_hz, l->text, tc, te, &w[k]) != 0) {
			error_at(stmt, "expect bootsel after TIME before TIME");
			return -1;
		}
	}
	struct simc_expect *x = simc_new_expect(sc, stmt, SIMC_X_EXT);
	if (!x)
		return -1;
	x->ext = XC_BOOTSEL;
	x->times = w;
	x->ntimes = 2;
	return 1;
}

/* expect [core K] REG V | cycles N | asleep N | exceptions N | tailchains N. */
static int host_expect(void *ctx, struct simc_script *sc, struct simc_line *l, uint32_t a,
		       uint32_t b, span stmt)
{
	struct cms *s = ctx;
	uint64_t core = 0, v;
	uint32_t c, e;
	if (simc_tok_is(l, a, b, "bootsel"))
		return expect_bootsel(s, sc, l, stmt);
	int with_core = simc_tok_is(l, a, b, "core");
	if (with_core) {
		if (num_tok(l, s->m.ncores - 1u, &core) != 0 || !simc_token(l, 1, &a, &b)) {
			error_at(stmt, "expect core K ... (a core of the %s, below %u)", s->m.name, s->m.ncores);
			return -1;
		}
	}
	int kind = 0, r = s->core[core].rv ? cms_rv_reg_of(l->text + a, b - a) : reg_of(l, a, b);
	if (r >= 0)
		kind = XC_REG;
	else if (simc_tok_is(l, a, b, "asleep"))
		kind = XC_ASLEEP;
	else if (simc_tok_is(l, a, b, "exceptions"))
		kind = XC_EXC;
	else if (simc_tok_is(l, a, b, "tailchains"))
		kind = XC_TAILS;
	else if (with_core && simc_tok_is(l, a, b, "cycles"))
		kind = XC_CYCLES;
	if (!kind) {
		if (!with_core) {
			/* a sensor's read-outs (sim_cm_i2c.c), the USB-Serial-JTAG's bytes (sim_esp.c) */
			int x = cms_i2c_expect(s, sc, l, a, b, stmt);
			return x ? x : cms_esp_expect(s, sc, l, a, b, stmt);
		}
		error_at(simc_span(l, a, b), "expect core K what? '%.*s' is not a register, cycles, asleep, "
			 "exceptions or tailchains", (int)(b - a), l->text + a);
		return -1;
	}
	if (!simc_token(l, 1, &c, &e) || simc_parse_num(l->text, c, e, &v) != 0 ||
	    (kind == XC_REG && v > 0xFFFFFFFFu)) {
		error_at(stmt, "expect %.*s %s", (int)(b - a), l->text + a, kind == XC_REG ? "VALUE (32 bits)"
			 : "N");
		return -1;
	}
	struct simc_expect *x = simc_new_expect(sc, stmt, SIMC_X_EXT);
	if (!x)
		return -1;
	x->ext = (uint8_t)kind;
	x->level = (uint8_t)core;
	x->addr = (uint32_t)(r < 0 ? 0 : r);
	x->n = v;
	return 1;
}

static const char *const reg_text[CMS_R__COUNT] = {
	"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12",
	"sp", "lr", "pc", "xpsr", "msp", "psp", "primask", "control", "event",
	"basepri", "faultmask", "msplim", "psplim", "fpscr", "cpacr", "fpccr", "fpcar", "cfsr", "hfsr",
	"shcsr", "ccr", "monitor",
	"s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "s12", "s13", "s14", "s15",
	"s16", "s17", "s18", "s19", "s20", "s21", "s22", "s23", "s24", "s25", "s26", "s27", "s28", "s29",
	"s30", "s31",
};

static void fmt_time(const struct cms *s, uint64_t cycles, char *buf, size_t n);

static void host_check(void *ctx, const struct simc_expect *x)
{
	struct cms *s = ctx;
	int core = x->level;
	char where[16] = "";
	if (s->m.ncores > 1)
		snprintf(where, sizeof where, "core %d ", core);
	switch (x->ext) {
	case CMS_X_I2C:
		cms_i2c_check(s, x);
		break;
	case CMS_X_USBJTAG:
		cms_esp_check(s, x);
		break;
	case XC_REG: {
		int rv = s->core[core].rv != 0;
		uint32_t v = rv ? rvs_reg(s, core, (int)x->addr) : cms_reg(s, core, (int)x->addr);
		if (v != x->n)
			error_at(x->sp, "expectation failed: %s%s is 0x%08" PRIx32, where,
				 rv ? cms_rv_reg_text((int)x->addr) : reg_text[x->addr], v);
		break;
	}
	case XC_CYCLES:
		if (cms_cycles(s, core) != x->n)
			error_at(x->sp, "expectation failed: %s%" PRIu64 " cycles executed", where,
				 cms_cycles(s, core));
		break;
	case XC_ASLEEP:
		if (cms_asleep(s, core) != x->n)
			error_at(x->sp, "expectation failed: %s%" PRIu64 " cycles asleep", where,
				 cms_asleep(s, core));
		break;
	case XC_BOOTSEL: {
		char t[32];
		fmt_time(s, s->bootsel_t, t, sizeof t);
		if (s->stop != CMS_STOP_BOOTSEL)
			error_at(x->sp, "expectation failed: no reboot into BOOTSEL");
		else if (s->bootsel_t < x->times[0] || s->bootsel_t > x->times[1])
			error_at(x->sp, "expectation failed: the reboot into BOOTSEL at %" PRIu64 " (%s)",
				 s->bootsel_t, t);
		break;
	}
	case XC_EXC:
		if (cms_exceptions(s, core) != x->n)
			error_at(x->sp, "expectation failed: %s%" PRIu64 " exceptions taken", where,
				 cms_exceptions(s, core));
		break;
	default:
		if (cms_tailchains(s, core) != x->n)
			error_at(x->sp, "expectation failed: %s%" PRIu64 " tail-chains", where,
				 cms_tailchains(s, core));
		break;
	}
}

/* `trng SEED` (docs/sim_rp2.md §14.2): the TRNG's sequence starts from
 * SEED, for a machine that has one (or the random number register of an
 * ESP part, docs/sim_esp.md §13.3); `i2c SDA SCL`, `sht40|aht20 ADDR [T
 * RH]` (sim_cm_i2c.c). */
static int host_statement(void *ctx, struct simc_script *sc, struct simc_line *l, uint32_t a,
			  uint32_t b, span stmt)
{
	struct cms *s = ctx;
	uint32_t c, e;
	uint64_t v;
	(void)sc;
	if (!simc_tok_is(l, a, b, "trng"))
		return cms_i2c_statement(ctx, l, a, b, stmt);
	struct cms_periph *t = cms_find_periph(s, "trng", 0);
	if (!simc_token(l, 1, &c, &e) || simc_parse_num(l->text, c, e, &v) != 0) {
		error_at(stmt, "trng SEED (a number: the model's sequence starts from it)");
		return -1;
	}
	if (t)
		cms_trng_seed(t, v);
	else if (cms_esp_rng_seed(s, v) != 0) {
		error_at(stmt, "the %s has no TRNG to seed", s->m.name);
		return -1;
	}
	return 1;
}

void cms_host_init(struct cms *s)
{
	struct simc_host *h = &s->host;
	h->ctx = s;
	h->name = s->m.name;
	h->clock_hz = s->m.clock_hz;
	h->npins = s->m.npins;
	h->pin_name = host_pin_name;
	h->pin_logic = host_pin_logic;
	h->mem_rule = "an address in a memory region of the machine";
	h->mem_ok = host_mem_ok;
	h->peek = host_peek;
	h->statements = "until, at, uart, trng, i2c, sht40, aht20, print, expect";
	h->expects = "a pin, uart, mem, cycles, stop, resets, a register, asleep, exceptions, "
		     "tailchains, bootsel, core, sht40, aht20 or usbjtag";
	h->statement = host_statement;
	h->at_ext = host_at;
	h->expect_ext = host_expect;
	h->check_ext = host_check;
	simc_script_init(&s->sc, s->a, h);
	s->sc.until = s->m.clock_hz;  /* 1 s */
}

int cms_load_script(struct cms *s, uint32_t file)
{
	return simc_load_script(&s->sc, file);
}

int cms_parse_time(const struct cms *s, const char *text, uint64_t *cycles)
{
	return simc_parse_time(s->m.clock_hz, text, 0, (uint32_t)strlen(text), cycles);
}

void cms_set_until(struct cms *s, uint64_t cycles)
{
	s->sc.until = cycles;
	s->sc.until_set = 1;
}

void cms_set_vcd(struct cms *s)
{
	s->sleep_sig = 1;
	s->sc.tl.keep = 1;
}

void cms_set_trace(struct cms *s, FILE *out)
{
	s->trace = out;
	if (!out)
		return;
	if (s->m.ncores > 1)
		fprintf(out, "%10s  %s  %8s  %-32s %3s  %s\n", "cycle", "c", "pc", "instruction", "cyc",
			"effect");
	else
		fprintf(out, "%10s  %8s  %-32s %3s  %s\n", "cycle", "pc", "instruction", "cyc", "effect");
}

/* ---- the trace (§9) ---------------------------------------------------------------------- */

const char *cms_reg_name(struct cms *s, uint32_t addr)
{
	static const struct { uint32_t a; const char *n; } scs[] = {
		{0xE000E010u, "SYST_CSR"}, {0xE000E014u, "SYST_RVR"}, {0xE000E018u, "SYST_CVR"},
		{0xE000E100u, "NVIC_ISER"}, {0xE000E180u, "NVIC_ICER"}, {0xE000E200u, "NVIC_ISPR"},
		{0xE000E280u, "NVIC_ICPR"}, {0xE000ED04u, "ICSR"}, {0xE000ED08u, "VTOR"},
		{0xE000ED0Cu, "AIRCR"}, {0xE000ED10u, "SCR"}, {0xE000ED1Cu, "SHPR2"},
		{0xE000ED20u, "SHPR3"},
	};
	static char buf[40];
	for (size_t k = 0; k < sizeof scs / sizeof scs[0]; k++)
		if (scs[k].a == addr)
			return scs[k].n;
	if (addr >= 0xE000E400u && addr < 0xE000E420u) {
		snprintf(buf, sizeof buf, "NVIC_IPR%u", (unsigned)((addr - 0xE000E400u) / 4));
		return buf;
	}
	int r = cms_region_of(s, addr);
	if (r >= 0 && s->m.regions[r].kind == CM_MEM_PERIPH) {
		struct cms_periph *p = &s->periph[s->m.regions[r].periph];
		const char *n = p->ops->reg_name ? p->ops->reg_name(p, addr - s->m.regions[r].base) : NULL;
		if (n) {
			snprintf(buf, sizeof buf, "%s.%s", p->cfg->name, n);
			return buf;
		}
	}
	return NULL;
}

void cms_trace_insn(struct cms *s, struct cm_core *c, const struct cm_insn *i, uint64_t t0,
		    unsigned cyc, const uint32_t *before)
{
	char text[64], eff[320];
	size_t n = 0;
	cm_text_line_it(i, c->ipc, c->itc, text, sizeof text);
	eff[0] = '\0';
	static const char *const rn[15] = {"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9",
					   "r10", "r11", "r12", "sp", "lr"};
	uint32_t now[CMS_SNAP];
	for (int k = 0; k < 13; k++)
		now[k] = c->r[k];
	now[13] = cms_sp(c);
	now[14] = c->r[14];
	now[15] = c->apsr;
	now[16] = c->primask;
	now[17] = c->control;
	for (int k = 0; k < 32; k++)
		now[18 + k] = c->s[k];
	now[50] = c->fpscr;
	for (int k = 0; k < 15 && n < sizeof eff; k++)
		if (now[k] != before[k])
			n += (size_t)snprintf(eff + n, sizeof eff - n, " %s=%08" PRIx32, rn[k], now[k]);
	for (int k = 18; k < 50 && n < sizeof eff; k++)
		if (now[k] != before[k])
			n += (size_t)snprintf(eff + n, sizeof eff - n, " s%d=%08" PRIx32, k - 18, now[k]);
	if (now[50] != before[50] && n < sizeof eff)
		n += (size_t)snprintf(eff + n, sizeof eff - n, " fpscr=%08" PRIx32, now[50]);
	if (now[15] != before[15] && n < sizeof eff) {
		char f[5];
		int k = 0;
		static const char fl[] = "NZCV";
		for (int b = 0; b < 4; b++)
			if (now[15] & (0x80000000u >> b))
				f[k++] = fl[b];
		f[k] = '\0';
		n += (size_t)snprintf(eff + n, sizeof eff - n, " apsr=%s", k ? f : "-");
	}
	if (now[16] != before[16] && n < sizeof eff)
		n += (size_t)snprintf(eff + n, sizeof eff - n, " primask=%" PRIu32, now[16]);
	if (now[17] != before[17] && n < sizeof eff)
		n += (size_t)snprintf(eff + n, sizeof eff - n, " control=%" PRIu32, now[17]);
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
		fprintf(s->trace, "%10" PRIu64 "  %u  %08" PRIx32 "  %-32s %3u  %s\n", t0, c->id, c->ipc,
			text, cyc, eff[0] ? eff + 1 : "");
	else
		fprintf(s->trace, "%10" PRIu64 "  %08" PRIx32 "  %-32s %3u  %s\n", t0, c->ipc, text, cyc,
			eff[0] ? eff + 1 : "");
}

/* ---- after the run (§9) --------------------------------------------------------------------- */

static int stop_kind(const struct cms *s)
{
	switch (s->stop) {
	case CMS_STOP_BREAK:
		return 1;
	case CMS_STOP_ERROR:
		return 2;
	case CMS_STOP_BOOTSEL:
		return 4;
	case CMS_STOP_RADIO:
		return 5;
	default:
		return cms_asleep_now(s, 0) ? 3 : 0;
	}
}

int cms_check(struct cms *s)
{
	return simc_check(&s->sc, s->core[0].cycles, s->nresets, stop_kind(s));
}

static void fmt_time(const struct cms *s, uint64_t cycles, char *buf, size_t n)
{
	simc_fmt_time(s->m.clock_hz, cycles, buf, n);
}

static const char *sleep_name(const struct cm_core *c)
{
	if (c->state == CS_OFF)
		return "powered down";
	if (c->state == CS_GATED)
		return "light sleep";
	if (c->rv)
		return "wfi";
	return c->state == CS_WFI ? ((c->scr & 4) ? "wfi, deep" : "wfi")
	     : ((c->scr & 4) ? "wfe, deep" : "wfe");
}

void cms_report(struct cms *s, FILE *out)
{
	char a[32], b[32];
	char on[16] = "";
	if (s->m.ncores > 1)
		snprintf(on, sizeof on, " (core %u)", s->stop_core);
	switch (s->stop) {
	case CMS_STOP_BREAK:
		fprintf(out, "stop      break at 0x%08" PRIx32 "%s\n", s->stop_pc, on);
		break;
	case CMS_STOP_ERROR:
		fprintf(out, "stop      error at 0x%08" PRIx32 "%s\n", s->stop_pc, on);
		break;
	case CMS_STOP_BOOTSEL:
		fprintf(out, "stop      bootsel%s\n", on);
		break;
	case CMS_STOP_RADIO:
		fprintf(out, "stop      radio at 0x%08" PRIx32 "%s: %s's register 0x%08" PRIx32 ", which the "
			"simulator does not model\n", s->stop_pc, on, s->radio_name, s->radio_addr);
		break;
	default:
		if (cms_asleep_now(s, 0))
			fprintf(out, "stop      until (asleep, %s)\n", sleep_name(&s->core[0]));
		else
			fprintf(out, "stop      until\n");
		break;
	}
	const struct cm_core *c0 = &s->core[0];
	fmt_time(s, s->now, a, sizeof a);
	fmt_time(s, c0->asleep, b, sizeof b);
	fprintf(out, "time      %" PRIu64 " cycles (%s), %" PRIu64 " executed, %" PRIu64 " asleep (%s)",
		s->now, a, c0->cycles, c0->asleep, b);
	if (c0->off) {   /* powered down in sleeps that reset (docs/sim_esp.md §15) */
		fmt_time(s, c0->off, b, sizeof b);
		fprintf(out, ", %" PRIu64 " off (%s)", c0->off, b);
	}
	fputc('\n', out);
	cms_maskrom_report(s, out);
	if (s->booted_rom)
		fprintf(out, "boot      the boot ROM's start: the second stage's CRC-32 0x%08" PRIx32 " checked, "
			"%" PRIu32 " bytes copied to 0x%08" PRIx32 " and called with lr 0\n", s->stage2_crc,
			s->m.stage2_size, s->m.stage2_load);
	if (s->imagedef && s->core[0].rv)
		fprintf(out, "boot      the boot ROM's start: the IMAGE_DEF at 0x%08" PRIx32 " of a RISC-V image, "
			"entered at 0x%08" PRIx32 "\n", s->imagedef, s->imagedef_pc);
	else if (s->imagedef)
		fprintf(out, "boot      the boot ROM's start: the IMAGE_DEF at 0x%08" PRIx32 ", entered through the "
			"vector table at 0x%08" PRIx32 "\n", s->imagedef, s->core[0].vtor);
	for (int k = 1; k < s->m.ncores; k++) {
		const struct cm_core *c = &s->core[k];
		if (c->state == CS_HELD && !c->cycles) {
			fprintf(out, "core %d    held\n", k);
			continue;
		}
		fmt_time(s, c->asleep, b, sizeof b);
		fprintf(out, "core %d    %" PRIu64 " executed, %" PRIu64 " asleep (%s)%s\n", k, c->cycles,
			c->asleep, b, c->state == CS_HELD ? ", held" : c->state == CS_OFF ? ", off"
			: cms_asleep_now(s, k) ? ", asleep" : "");
	}
	for (int k = 0; k < s->m.ncores; k++) {
		const struct cm_core *c = &s->core[k];
		if (c->msp_top == 0xFFFFFFFFu)
			continue;
		fprintf(out, "stack     core %d: ", k);
		if (c->msp_min >= c->msp_top)
			fprintf(out, "0 bytes");
		else
			fprintf(out, "%" PRIu32 " bytes (lowest %s 0x%08" PRIx32 ")", c->msp_top - c->msp_min,
				c->rv ? "sp" : "MSP", c->msp_min);
		if (c->psp_top != 0xFFFFFFFFu) {
			if (c->psp_min >= c->psp_top)
				fprintf(out, ", PSP 0 bytes (from 0x%08" PRIx32 ")", c->psp_top);
			else
				fprintf(out, ", PSP %" PRIu32 " bytes (lowest 0x%08" PRIx32 ", from 0x%08" PRIx32 ")",
					c->psp_top - c->psp_min, c->psp_min, c->psp_top);
		}
		if (c->tsp_min != 0xFFFFFFFFu)
			fprintf(out, "; the blob threads' stacks in the blob heap: lowest sp 0x%08" PRIx32
				", %" PRIu32 " bytes above the heap's start", c->tsp_min, c->tsp_min - c->tstk_lo);
		fputc('\n', out);
	}
	for (int k = 0; k < s->m.ncores; k++) {
		const struct cm_core *c = &s->core[k];
		if (!c->taken)
			continue;
		if (c->rv) {
			fprintf(out, "trap      core %d: %" PRIu64 " taken, nested %u deep\n", k, c->taken,
				c->max_depth);
			continue;
		}
		fprintf(out, "exception core %d: %" PRIu64 " taken, %" PRIu64 " tail-chained, nested %u deep\n",
			k, c->taken, c->tails, c->max_depth);
	}
	for (uint32_t k = 0; k < s->nfaults && k < CMS_MAX_FAULTS; k++) {
		const struct cm_fault_rec *f = &s->faults[k];
		fprintf(out, "fault     core %u at 0x%08" PRIx32 " (cycle %" PRIu64 "): %s: %s\n", f->core,
			f->pc, f->cycle, f->exc, f->why);
	}
	if (s->nfaults > CMS_MAX_FAULTS)
		fprintf(out, "fault     ... %" PRIu32 " more (CMS_MAX_FAULTS = %d are listed)\n",
			s->nfaults - CMS_MAX_FAULTS, CMS_MAX_FAULTS);
	if (s->stop == CMS_STOP_BOOTSEL) {
		const uint32_t *g = s->bootsel_args;
		fmt_time(s, s->bootsel_t, a, sizeof a);
		if (s->bootsel_uf2) {
			fprintf(out, "bootsel   %s at %" PRIu64 " (%s) with GPREGRET 0x57: the %s starts its UF2 "
				"bootloader, its USB drive\n", s->bootsel_by, s->bootsel_t, a, s->m.name);
		} else if (s->bootsel_by) {
			const uint32_t *w = s->armed_args;
			fprintf(out, "bootsel   ");
			if (s->narmed)
				fprintf(out, "the boot ROM's reboot(0x%" PRIx32 ", %" PRIu32 ", 0x%" PRIx32 ", 0x%" PRIx32
					") armed the watchdog (%" PRIu32 " call%s); ", w[0], w[1], w[2], w[3],
					s->narmed, s->narmed == 1 ? "" : "s");
			fprintf(out, "%s at %" PRIu64 " (%s): the %s reboots into BOOTSEL by the watchdog's boot "
				"vector, its USB drive\n", s->bootsel_by, s->bootsel_t, a, s->m.name);
		} else if (s->m.rom_flags)
			fprintf(out, "bootsel   the boot ROM's reboot(0x%" PRIx32 ", %" PRIu32 ", 0x%" PRIx32 ", 0x%" PRIx32
				") at %" PRIu64 " (%s): the %s reboots into BOOTSEL, its USB drive, after %" PRIu32
				" ms\n", g[0], g[1], g[2], g[3], s->bootsel_t, a, s->m.name, g[1]);
		else
			fprintf(out, "bootsel   the boot ROM's reset_usb_boot(0x%" PRIx32 ", 0x%" PRIx32 ") at %" PRIu64
				" (%s): the %s reboots into BOOTSEL, its USB drive\n", g[0], g[1], s->bootsel_t,
				a, s->m.name);
	}
	for (uint32_t k = 0; k < s->ndeeps && k < CMS_MAX_FAULTS; k++) {   /* docs/sim_esp.md §15 */
		fmt_time(s, s->deeps[k].t0, a, sizeof a);
		fprintf(out, "sleep     core %u %s by %s at %" PRIu64 " (%s)", s->deeps[k].core,
			s->deeps[k].light ? "clock stopped (a light sleep)" : "powered down", s->deeps[k].by,
			s->deeps[k].t0, a);
		if (s->deeps[k].t1) {
			fmt_time(s, s->deeps[k].t1, a, sizeof a);
			fprintf(out, ", woken by %s at %" PRIu64 " (%s)", s->deeps[k].woke, s->deeps[k].t1, a);
		}
		fputc('\n', out);
	}
	if (s->ndeeps > CMS_MAX_FAULTS)
		fprintf(out, "sleep     %" PRIu32 " more\n", s->ndeeps - CMS_MAX_FAULTS);
	for (uint32_t k = 0; k < s->nresets && k < CMS_MAX_FAULTS; k++) {
		fmt_time(s, s->resets[k].t, a, sizeof a);
		fprintf(out, "reset     %s at %" PRIu64 " (%s)\n", s->resets[k].why ? s->resets[k].why : "SYSRESETREQ",
			s->resets[k].t, a);
	}
	simc_report_uarts(&s->sc, out);
	cms_i2c_report(s, out);
	for (int k = 0; k < s->m.nperiphs; k++)
		if (s->periph[k].ops->report)
			s->periph[k].ops->report(&s->periph[k], out);
	simc_report_mems(&s->sc, out);
	if (s->prof)
		cms_prof_report(s, out);
	simc_report_expect(&s->sc, out);
}

void cms_write_vcd(struct cms *s, FILE *out)
{
	struct simc_vcd_sig sigs[CM_MAX_PINS + CM_MAX_CORES];
	static const char *const sleeps[CM_MAX_CORES] = {"sleep0", "sleep1"};
	int n = 0;
	for (int p = 0; p < s->m.npins; p++)
		sigs[n++] = (struct simc_vcd_sig){p, s->m.pin_names[p], SIMC_Z};
	for (int k = 0; k < s->m.ncores; k++)
		sigs[n++] = (struct simc_vcd_sig){CM_SIG_SLEEP + k, s->m.ncores == 1 ? "sleep" : sleeps[k], 0};
	simc_write_vcd(out, s->m.name, s->m.clock_hz, sigs, n, &s->sc.tl, s->now);
}

/* --disasm: objdump -D's lines for the loaded halfwords (§9). */
void cms_disasm(struct cms *s, FILE *out)
{
	if (s->m.rv[0]) {
		cms_rv_disasm(s, out);   /* llvm-objdump's lines (docs/sim_rv32.md §9) */
		return;
	}
	for (int r = 0; r < s->m.nregions; r++) {
		const struct cm_region *g = &s->m.regions[r];
		if (!s->mem[r] || g->mirror)
			continue;
		const uint8_t *ld = s->loaded[r], *mem = s->mem[r];
		uint8_t it = 0;   /* an IT block, as objdump -m armv8-m.main tracks it */
		for (uint32_t o = 0; o + 1 < g->size; o += 2) {
			if (!ld[o] && !ld[o + 1])
				continue;
			uint16_t hw1 = (uint16_t)(mem[o] | mem[o + 1] << 8), hw2 = 0;
			int two = cm_is32(hw1) && o + 3 < g->size && (ld[o + 2] || ld[o + 3]);
			if (two)
				hw2 = (uint16_t)(mem[o + 2] | mem[o + 3] << 8);
			struct cm_insn i;
			struct cm_text t;
			uint32_t pc = g->base + o;
			cm_decode(hw1, hw2, &i);
			if (cm_is32(hw1) && !two) {
				memset(&t, 0, sizeof t);
				snprintf(t.mnem, sizeof t.mnem, ".short");
				snprintf(t.ops, sizeof t.ops, "0x%04x", hw1);
			} else if (s->m.arch >= CM_V7EM) {
				int itc = cm_it_text_cond(it);
				cm_text_it(&i, pc, itc, &t);
				if (itc >= 0)
					cm_it_advance(&it);
				if (i.op == CM_IT)
					cm_it_start(&it, &i);
			} else {
				cm_text(&i, pc, &t);
			}
			if (two)
				fprintf(out, "%8" PRIx32 ":\t%04x %04x \t", pc, hw1, hw2);
			else
				fprintf(out, "%8" PRIx32 ":\t%04x      \t", pc, hw1);
			fputs(t.mnem, out);
			if (t.ops[0] || t.tab || t.comment[0])
				fprintf(out, "\t%s", t.ops);
			if (t.comment[0])
				fprintf(out, "\t%s", t.comment);
			fputc('\n', out);
			if (two)
				o += 2;
		}
	}
}
