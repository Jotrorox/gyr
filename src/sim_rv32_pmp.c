/* sim_rv32_pmp.c: the RV32 cores' physical memory protection, as the
 * RISC-V privileged architecture (version 1.12, §3.7) defines it, per
 * core. docs/sim_rv32.md §5.1.
 *
 * The CSRs pmpcfg0..3 (four entries' configuration bytes each: R, W, X in
 * bits 0-2, A in 3-4, L in 7) and pmpaddr0..15 (an address's bits 33..2);
 * the entries past the machine's count read zero and ignore writes. The
 * check: the lowest-numbered entry that matches any byte of an access
 * decides; one that matches only some of them fails it; a locked entry
 * applies its R, W and X to machine mode, an unlocked one allows it
 * everything, and an access no entry matches is allowed (machine mode).
 * What the access then does is the bus's (docs/sim_cm.md §6): this file
 * only refuses. */

#include "sim_cm_impl.h"

#include <inttypes.h>
#include <stdio.h>

#define PMP_L 0x80u
#define A_OFF 0
#define A_TOR 1
#define A_NA4 2
#define A_NAPOT 3

static unsigned mode(uint8_t cfg)
{
	return (cfg >> 3) & 3;
}

/* pmpaddr i as it reads: with a grain G of at least 1 its bits G-1..0
 * read zero when the entry is OFF or TOR, with G at least 2 its bits
 * G-2..0 read one when it is NAPOT (§3.7.1). */
static uint32_t addr_of(const struct cms *s, const struct rv_core *r, unsigned i)
{
	unsigned g = s->m.rv_pmp_grain;
	uint32_t v = r->pmpaddr[i];
	if (mode(r->pmpcfg[i]) == A_NAPOT) {
		if (g >= 2)
			v |= (1u << (g - 1)) - 1;
	} else if (g >= 1) {
		v &= ~((1u << g) - 1);
	}
	return v;
}

int rv_pmp_get(struct cms *s, struct cm_core *c, unsigned csr, uint32_t *v)
{
	const struct rv_core *r = &s->rvc[c->id];
	unsigned n = s->m.rv_pmp;
	*v = 0;
	if (!n)
		return -1;
	if (csr >= RV_CSR_PMPCFG0 && csr < RV_CSR_PMPCFG0 + 4) {
		for (unsigned j = 0; j < 4; j++) {
			unsigned i = 4 * (csr - RV_CSR_PMPCFG0) + j;
			if (i < n)
				*v |= (uint32_t)r->pmpcfg[i] << (8 * j);
		}
		return 0;
	}
	if (csr >= RV_CSR_PMPADDR0 && csr < RV_CSR_PMPADDR0 + 16) {
		unsigned i = csr - RV_CSR_PMPADDR0;
		*v = i < n ? addr_of(s, r, i) : 0;
		return 0;
	}
	return -1;
}

int rv_pmp_put(struct cms *s, struct cm_core *c, unsigned csr, uint32_t v)
{
	struct rv_core *r = &s->rvc[c->id];
	unsigned n = s->m.rv_pmp;
	if (!n)
		return -1;
	if (csr >= RV_CSR_PMPCFG0 && csr < RV_CSR_PMPCFG0 + 4) {
		for (unsigned j = 0; j < 4; j++) {
			unsigned i = 4 * (csr - RV_CSR_PMPCFG0) + j;
			if (i >= n || (r->pmpcfg[i] & PMP_L))
				continue;   /* locked: until reset */
			uint8_t b = (uint8_t)(v >> (8 * j) & 0x9Fu);   /* bits 5 and 6 read zero */
			unsigned a = mode(b);
			/* NA4 is not selectable with a grain of 8 bytes or more, TOR
			 * not on a unit without it: WARL, the entry stays OFF */
			if ((a == A_NA4 && s->m.rv_pmp_grain >= 1) || (a == A_TOR && s->m.rv_pmp_napot))
				b &= (uint8_t)~0x18u;
			r->pmpcfg[i] = b;
		}
		return 0;
	}
	if (csr >= RV_CSR_PMPADDR0 && csr < RV_CSR_PMPADDR0 + 16) {
		unsigned i = csr - RV_CSR_PMPADDR0;
		if (i >= n || (r->pmpcfg[i] & PMP_L))
			return 0;
		/* the base of a locked TOR entry after it is locked too */
		if (i + 1 < n && (r->pmpcfg[i + 1] & PMP_L) && mode(r->pmpcfg[i + 1]) == A_TOR)
			return 0;
		r->pmpaddr[i] = v;
		return 0;
	}
	return -1;
}

int rv_pmp_check(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, int access)
{
	const struct rv_core *r = &s->rvc[c->id];
	static const char *const what[5] = {"", "load from", "store to", "", "fetch from"};
	uint64_t a0 = addr, a1 = (uint64_t)addr + size;
	for (unsigned i = 0; i < s->m.rv_pmp; i++) {
		uint8_t cfg = r->pmpcfg[i];
		uint64_t lo, hi;
		switch (mode(cfg)) {
		case A_TOR:
			lo = i ? (uint64_t)addr_of(s, r, i - 1) << 2 : 0;
			hi = (uint64_t)addr_of(s, r, i) << 2;
			break;
		case A_NA4:
			lo = (uint64_t)addr_of(s, r, i) << 2;
			hi = lo + 4;
			break;
		case A_NAPOT: {
			uint32_t y = addr_of(s, r, i);
			unsigned k = 0;
			while (k < 32 && (y >> k & 1))
				k++;
			uint64_t base = k == 32 ? 0 : (uint64_t)(y & ~((1u << k) - 1)) << 2;
			lo = base;
			hi = base + ((uint64_t)1 << (k + 3));
			break;
		}
		default:
			continue;
		}
		if (a1 <= lo || a0 >= hi)
			continue;
		if (a0 < lo || a1 > hi) {
			snprintf(s->why, sizeof s->why, "%s 0x%08" PRIx32 " partly in PMP entry %u (0x%08" PRIx64
				 "..0x%08" PRIx64 ")", what[access], addr, i, lo, hi);
			return -1;
		}
		if (!(cfg & PMP_L) || (cfg & (unsigned)access))
			return 0;
		snprintf(s->why, sizeof s->why, "%s 0x%08" PRIx32 " in PMP entry %u (locked, %c%c%c)", what[access],
			 addr, i, cfg & 1 ? 'r' : '-', cfg & 2 ? 'w' : '-', cfg & 4 ? 'x' : '-');
		return -1;
	}
	return 0;
}
