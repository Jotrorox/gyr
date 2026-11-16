/* The Cortex-M simulator's memory protection unit: ARMv8-M's (PMSAv8,
 * ARM DDI 0553 B5 and the registers of D1.2.110-D1.2.119), per core.
 * docs/sim_cm.md §5.1.
 *
 * The registers: MPU_TYPE, MPU_CTRL, MPU_RNR, MPU_RBAR and MPU_RLAR with
 * their three aliases, MPU_MAIR0 and MPU_MAIR1. The check is the manual's
 * MPUCheck: with the MPU off, or at a negative execution priority without
 * HFNMIENA, the default memory map; else the one enabled region whose
 * base..limit holds the address gives the access its permissions (AP, XN),
 * an address in two regions is refused, and one in no region gets the
 * default map from privileged code with PRIVDEFENA and is refused
 * otherwise. What the default map allows is the machine's regions' (the
 * bus, docs/sim_cm.md §6): this file only refuses. */

#include "sim_cm_impl.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define MPU_TYPE 0xD90u
#define MPU_CTRL 0xD94u
#define MPU_RNR 0xD98u
#define MPU_RBAR 0xD9Cu
#define MPU_RLAR 0xDA0u
#define MPU_RLAR_A3 0xDB8u
#define MPU_MAIR0 0xDC0u
#define MPU_MAIR1 0xDC4u

/* The region an access to RBAR/RLAR or an alias at off names: MPU_RNR's,
 * or for alias n the region MPU_RNR[7:2]:n; -1 past the last region
 * (UNPREDICTABLE: a simulator error, set by the caller). */
static int reg_region(const struct cms *s, const struct cm_core *c, uint32_t off)
{
	uint32_t n = (off - MPU_RBAR) / 8;
	uint32_t r = n ? (c->mpu_rnr & ~3u) | n : c->mpu_rnr;
	return r < s->m.mpu ? (int)r : -1;
}

int cms_mpu_reg(const struct cms *s, uint32_t off)
{
	return s->m.mpu && s->m.arch == CM_V8M_MAIN &&
	       ((off >= MPU_TYPE && off <= MPU_RLAR_A3) || off == MPU_MAIR0 || off == MPU_MAIR1);
}

int cms_mpu_read(struct cms *s, struct cm_core *c, uint32_t off, uint32_t *v)
{
	switch (off) {
	case MPU_TYPE: *v = (uint32_t)s->m.mpu << 8; return 0;   /* DREGION; SEPARATE 0 */
	case MPU_CTRL: *v = c->mpu_ctrl; return 0;
	case MPU_RNR: *v = c->mpu_rnr; return 0;
	case MPU_MAIR0: *v = c->mpu_mair[0]; return 0;
	case MPU_MAIR1: *v = c->mpu_mair[1]; return 0;
	default: break;
	}
	int r = reg_region(s, c, off);
	if (r < 0) {
		cmx_fail(s, c, "load from an MPU region register with MPU_RNR %" PRIu32 ": the MPU has %u "
			 "regions (UNPREDICTABLE)", c->mpu_rnr, s->m.mpu);
		return -1;
	}
	*v = (off - MPU_RBAR) % 8 ? c->mpu_rlar[r] : c->mpu_rbar[r];
	return 0;
}

int cms_mpu_write(struct cms *s, struct cm_core *c, uint32_t off, uint32_t v)
{
	switch (off) {
	case MPU_TYPE: return 0;   /* read-only */
	case MPU_CTRL:
		if ((v & 3) == 2) {
			cmx_fail(s, c, "MPU_CTRL 0x%" PRIx32 ": HFNMIENA with ENABLE 0 (UNPREDICTABLE)", v);
			return -1;
		}
		c->mpu_ctrl = v & 7;
		return 0;
	case MPU_RNR:
		if (v >= s->m.mpu) {
			cmx_fail(s, c, "MPU_RNR %" PRIu32 ": the MPU has %u regions (UNPREDICTABLE)", v, s->m.mpu);
			return -1;
		}
		c->mpu_rnr = v;
		return 0;
	case MPU_MAIR0: c->mpu_mair[0] = v; return 0;
	case MPU_MAIR1: c->mpu_mair[1] = v; return 0;
	default: break;
	}
	int r = reg_region(s, c, off);
	if (r < 0) {
		cmx_fail(s, c, "store to an MPU region register with MPU_RNR %" PRIu32 ": the MPU has %u "
			 "regions (UNPREDICTABLE)", c->mpu_rnr, s->m.mpu);
		return -1;
	}
	if ((off - MPU_RBAR) % 8)
		c->mpu_rlar[r] = v & 0xFFFFFFEFu;   /* LIMIT, AttrIndx, EN; bit 4 RES0 (PXN is ARMv8.1-M's) */
	else
		c->mpu_rbar[r] = v;
	return 0;
}

/* MPUCheck for one byte at addr. access: CM_MPU_READ, _WRITE or _EXEC;
 * priv: the access is privileged; negpri: the execution priority is
 * negative (HardFault, NMI or FAULTMASK). 0: the MPU allows it (or leaves
 * it to the default memory map); -1: refused, the reason in s->why. */
int cms_mpu_check(struct cms *s, const struct cm_core *c, uint32_t addr, int access, int priv, int negpri)
{
	static const char *const what[3] = {"load from", "store to", "instruction fetch from"};
	if (!s->m.mpu || !(c->mpu_ctrl & 1))
		return 0;
	if (negpri && !(c->mpu_ctrl & 2))
		return 0;   /* HFNMIENA 0: the MPU is off in HardFault, NMI and under FAULTMASK */
	if (addr >= PPB_BASE && addr < PPB_END)
		return 0;   /* the private peripheral bus always has the default map */
	int hit = -1, multi = 0;
	for (int r = 0; r < s->m.mpu; r++) {
		if (!(c->mpu_rlar[r] & 1))
			continue;
		uint32_t base = c->mpu_rbar[r] & ~0x1Fu, limit = c->mpu_rlar[r] | 0x1Fu;
		if (addr < base || addr > limit)
			continue;
		multi |= hit >= 0;
		hit = r;
	}
	if (multi) {
		snprintf(s->why, sizeof s->why, "%s 0x%08" PRIx32 ", which is in more than one MPU region",
			 what[access], addr);
		return -1;
	}
	if (hit < 0) {
		if ((c->mpu_ctrl & 4) && priv)
			return 0;   /* PRIVDEFENA: the default map is the background region */
		snprintf(s->why, sizeof s->why, "%s 0x%08" PRIx32 ", which is in no MPU region", what[access],
			 addr);
		return -1;
	}
	uint32_t ap = (c->mpu_rbar[hit] >> 1) & 3, xn = c->mpu_rbar[hit] & 1;
	int ok = priv || (ap & 1);                    /* AP[0]: unprivileged access too */
	if (access == CM_MPU_WRITE)
		ok = ok && !(ap & 2);                 /* AP[1]: read-only */
	if (access == CM_MPU_EXEC)
		ok = ok && !xn;
	if (ok)
		return 0;
	snprintf(s->why, sizeof s->why, "%s 0x%08" PRIx32 " in MPU region %d, which is %s%s", what[access],
		 addr, hit, !priv && !(ap & 1) ? "privileged" : access == CM_MPU_EXEC ? "execute-never"
		 : "read-only", !priv && !(ap & 1) ? " only" : "");
	return -1;
}
