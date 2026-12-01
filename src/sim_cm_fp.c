/* sim_cm_fp.c: the FPv5 single-precision FPU of ARMv8-M Main (the
 * Cortex-M33's): its decoder, the text arm-none-eabi-objdump -m
 * armv8-m.main prints, its arithmetic, the check every FP instruction
 * makes (CPACR, the lazy save, CONTROL.FPCA), the FP state on exception
 * entry and return, and the execution. The specification is
 * docs/sim_cm.md §3.3; the encodings and the pseudocode (FPAdd, FPMulAdd,
 * FPRound, FPToFixed, FPRoundInt, ExecuteFPCheck, PreserveFPState) are
 * the ARMv8-M Architecture Reference Manual's and the ARMv7-M manual's.
 *
 * The arithmetic is exact integer arithmetic on the encodings, not the
 * host's float: every result, flag and rounding is the manual's on any
 * host. */

#include "sim_cm_impl.h"

#include <assert.h>
#include <inttypes.h>
#include <string.h>

/* FPSCR (B3.2) */
#define FPSCR_IOC 0x01u
#define FPSCR_DZC 0x02u
#define FPSCR_OFC 0x04u
#define FPSCR_UFC 0x08u
#define FPSCR_IXC 0x10u
#define FPSCR_IDC 0x80u
#define FPSCR_FZ (1u << 24)
#define FPSCR_DN (1u << 25)
#define FPSCR_WRITABLE 0xF7C0009Fu
#define DEFAULT_NAN 0x7FC00000u

/* ---- the decoder (§3.3) --------------------------------------------------------- */

static unsigned sreg(unsigned v4, unsigned b)
{
	return v4 << 1 | b;
}

void cm_decode_fp(uint16_t hw1, uint16_t hw2, struct cm_insn *i)
{
	i->op = CM_UNDEF;
	i->arch = CM_V7EM;   /* FPv4-SP; FPv5's additions are marked below */
	if ((hw2 & 0x0E00) != 0x0A00)
		return;   /* no coprocessor but CP10/CP11, the FPU */
	unsigned dbit = (hw1 >> 6) & 1, vd = hw2 >> 12, vn = hw1 & 15, nbit = (hw2 >> 7) & 1,
		 mbit = (hw2 >> 5) & 1, vm = hw2 & 15, sz = (hw2 >> 8) & 1, op6 = (hw2 >> 6) & 1;
	unsigned sd = sreg(vd, dbit), sn = sreg(vn, nbit), sm = sreg(vm, mbit);
	if ((hw1 & 0xFFE0) == 0xEC40) {
		/* 64-bit transfers between core and FP registers */
		if ((hw2 & 0xD0) != 0x10)
			return;
		i->op = hw1 & 0x10 ? CM_VMOV_RRSS : CM_VMOV_SSRR;
		i->rd = (uint8_t)vd;
		i->ra = (uint8_t)(hw1 & 15);
		if (sz) {
			i->flags = CMF_DBL;
			i->rm = (uint8_t)(mbit << 4 | vm);
			i->unpred = i->rm > 15;
		} else {
			i->rm = (uint8_t)sm;
			i->unpred = sm == 31;
		}
		i->unpred |= vd == 15 || i->ra == 15 || vd == 13 || i->ra == 13 ||
			     (i->op == CM_VMOV_RRSS && vd == i->ra);
		return;
	}
	if ((hw1 & 0xFE00) == 0xEC00) {
		/* extension register load and store */
		unsigned p = (hw1 >> 8) & 1, u = (hw1 >> 7) & 1, w = (hw1 >> 5) & 1, l = (hw1 >> 4) & 1;
		unsigned imm8 = hw2 & 0xFF;
		i->rn = (uint8_t)vn;
		i->rd = (uint8_t)(sz ? (dbit << 4 | vd) : sd);
		if (sz)
			i->flags |= CMF_DBL;
		if (p && !w) {
			i->op = l ? CM_VLDR : CM_VSTR;
			i->imm = (int32_t)imm8 * 4;
			i->flags |= CMF_P | (u ? CMF_U : 0);
			if (sz && i->rd > 15)
				i->op = CM_UNDEF;   /* d16..d31: a double-precision FPU's */
			return;
		}
		if ((!p && u) || (p && !u && w)) {
			i->op = l ? CM_VLDM : CM_VSTM;
			i->flags |= (p ? CMF_DB : 0) | (w ? CMF_W : 0);
			unsigned n = sz ? imm8 / 2 : imm8;
			i->imm = (int32_t)n;
			if (sz && (imm8 & 1)) {
				i->op = CM_UNDEF;   /* FLDMX/FSTMX */
				return;
			}
			i->unpred = n == 0 || i->rd + n > (sz ? 16u : 32u) || vn == 15;
			return;
		}
		return;
	}
	if ((hw1 & 0xFF00) == 0xFE00) {
		/* ARMv8's unconditional forms (FPv5) */
		i->arch = CM_V8M_MAIN;
		if (sz || (hw2 & 0x10))
			return;
		i->rd = (uint8_t)sd;
		i->rn = (uint8_t)sn;
		i->rm = (uint8_t)sm;
		if ((hw1 & 0xFF80) == 0xFE00 && !op6) {
			static const uint8_t conds[4] = {0, 6, 10, 12};   /* eq, vs, ge, gt */
			i->op = CM_VSEL;
			i->cond = conds[(hw1 >> 4) & 3];
		} else if ((hw1 & 0xFFB0) == 0xFE80) {
			i->op = op6 ? CM_VMINNM : CM_VMAXNM;
		} else if ((hw1 & 0xFFBC) == 0xFEB8 && (hw2 & 0xC0) == 0x40) {
			static const uint8_t rm4[4] = {CMFR_A, CMFR_N, CMFR_P, CMFR_M};
			i->op = CM_VRINT;
			i->fp = rm4[hw1 & 3];
		} else if ((hw1 & 0xFFBC) == 0xFEBC && op6) {
			static const uint8_t rm4[4] = {CMFR_A, CMFR_N, CMFR_P, CMFR_M};
			i->op = CM_VCVT_TOI;
			i->fp = rm4[hw1 & 3];
			if (nbit)
				i->flags = CMF_SGN;
		}
		return;
	}
	if ((hw1 & 0xEF00) != 0xEE00)
		return;
	if (hw2 & 0x10) {
		/* 8-, 16- and 32-bit transfers */
		unsigned a = (hw1 >> 5) & 7, l = (hw1 >> 4) & 1;
		if (sz)
			return;
		if (a == 0) {
			if (hw2 & 0x6F)
				return;
			i->op = l ? CM_VMOV_RS : CM_VMOV_SR;
			i->rd = (uint8_t)vd;
			i->rn = (uint8_t)sn;
			i->unpred = vd == 15 || vd == 13;
			return;
		}
		if (a == 7 && vn == 1 && !(hw2 & 0xEF)) {
			i->op = l ? CM_VMRS : CM_VMSR;
			i->rd = (uint8_t)vd;
			i->unpred = vd == 13 || (!l && vd == 15);
			return;
		}
		return;   /* VMRS/VMSR of other registers, VMOV scalars: not on this FPU */
	}
	/* data processing */
	if (sz)
		return;   /* double precision: not on this FPU */
	unsigned o = ((hw1 >> 7) & 1) << 2 | ((hw1 >> 4) & 3);
	i->rd = (uint8_t)sd;
	i->rn = (uint8_t)sn;
	i->rm = (uint8_t)sm;
	static const uint8_t three[7][2] = {
		{CM_VMLA, CM_VMLS}, {CM_VNMLS, CM_VNMLA}, {CM_VMUL, CM_VNMUL}, {CM_VADD, CM_VSUB},
		{CM_VDIV, CM_UNDEF}, {CM_VFNMS, CM_VFNMA}, {CM_VFMA, CM_VFMS},
	};
	if (o < 7) {
		i->op = three[o][op6];
		return;
	}
	if (!op6) {
		if (hw2 & 0xB0)
			return;
		i->op = CM_VMOV_I;
		i->fp = (uint8_t)(vn << 4 | vm);
		i->imm = 0;
		return;
	}
	i->rn = 0;
	switch (vn) {
	case 0: i->op = nbit ? CM_VABS : CM_VMOV; break;
	case 1: i->op = nbit ? CM_VSQRT : CM_VNEG; break;
	case 4: case 5:
		i->op = CM_VCMP;
		if (nbit)
			i->flags |= CMF_E;
		if (vn == 5) {
			i->flags |= CMF_Z;
			if (hw2 & 0x2F)
				i->op = CM_UNDEF;
		}
		break;
	case 6: i->op = CM_VRINT; i->fp = nbit ? CMFR_Z : CMFR_FPSCR; i->arch = CM_V8M_MAIN; break;
	case 7:
		if (!nbit) {
			i->op = CM_VRINT;
			i->fp = CMFR_X;
			i->arch = CM_V8M_MAIN;
		}
		break;
	case 8:
		i->op = CM_VCVT_TOF;
		if (nbit)
			i->flags |= CMF_SGN;
		break;
	case 10: case 11: case 14: case 15: {
		/* fixed point: Vd is both operands */
		unsigned size = nbit ? 32 : 16, imm5 = (hw2 & 15) << 1 | mbit;
		i->op = CM_VCVT_FIX;
		i->rm = (uint8_t)sd;
		if (vn & 4)
			i->flags |= CMF_TOFIX;
		if (!(vn & 1))
			i->flags |= CMF_SGN;
		if (!nbit)
			i->flags |= CMF_ROT;   /* 16-bit fixed point */
		if (imm5 > size) {
			i->op = CM_UNDEF;
			return;
		}
		i->shn = (uint8_t)(size - imm5);
		break;
	}
	case 12: case 13:
		i->op = CM_VCVT_TOI;
		i->fp = nbit ? CMFR_Z : CMFR_FPSCR;
		if (vn & 1)
			i->flags |= CMF_SGN;
		break;
	default:
		break;   /* half precision and double conversions: not on this FPU */
	}
}

/* ---- the text ---------------------------------------------------------------- */

static void fmnem(struct cm_text *t, const char *base, int itcond, const char *suffix)
{
	snprintf(t->mnem, sizeof t->mnem, "%s%s%s", base, itcond >= 0 ? cm_it_cond_name((unsigned)itcond) : "",
		 suffix);
}

static void freglist(char *buf, size_t n, unsigned first, unsigned count, int dbl)
{
	char k = dbl ? 'd' : 's';
	if (count == 1)
		snprintf(buf, n, "{%c%u}", k, first);
	else
		snprintf(buf, n, "{%c%u-%c%u}", k, first, k, first + count - 1);
}

/* VFPExpandImm (A6.4.1) of an imm8. */
static uint32_t vfp_imm(unsigned imm8)
{
	uint32_t sign = (imm8 >> 7) & 1, b6 = (imm8 >> 6) & 1;
	uint32_t exp = (b6 ? 0 : 0x80u) | (b6 ? 0x7Cu : 0) | ((imm8 >> 4) & 3);
	return sign << 31 | exp << 23 | (uint32_t)(imm8 & 15) << 19;
}

void cm_text_fp(const struct cm_insn *i, uint32_t pc, int itcond, struct cm_text *t)
{
	char *o = t->ops;
	size_t on = sizeof t->ops;
	static const char *const three[] = {
		[CM_VADD - CM_VADD] = "vadd", [CM_VSUB - CM_VADD] = "vsub", [CM_VMUL - CM_VADD] = "vmul",
		[CM_VNMUL - CM_VADD] = "vnmul", [CM_VDIV - CM_VADD] = "vdiv", [CM_VSQRT - CM_VADD] = "vsqrt",
		[CM_VABS - CM_VADD] = "vabs", [CM_VNEG - CM_VADD] = "vneg", [CM_VMLA - CM_VADD] = "vmla",
		[CM_VMLS - CM_VADD] = "vmls", [CM_VNMLA - CM_VADD] = "vnmla", [CM_VNMLS - CM_VADD] = "vnmls",
		[CM_VFMA - CM_VADD] = "vfma", [CM_VFMS - CM_VADD] = "vfms", [CM_VFNMA - CM_VADD] = "vfnma",
		[CM_VFNMS - CM_VADD] = "vfnms",
	};
	static const char rmc[] = {'n', 'p', 'm', 'z', 'a', 'r', 'x'};
	switch (i->op) {
	case CM_VADD: case CM_VSUB: case CM_VMUL: case CM_VNMUL: case CM_VDIV: case CM_VMLA: case CM_VMLS:
	case CM_VNMLA: case CM_VNMLS: case CM_VFMA: case CM_VFMS: case CM_VFNMA: case CM_VFNMS:
		fmnem(t, three[i->op - CM_VADD], itcond, ".f32");
		snprintf(o, on, "s%u, s%u, s%u", i->rd, i->rn, i->rm);
		break;
	case CM_VSQRT: case CM_VABS: case CM_VNEG:
		fmnem(t, three[i->op - CM_VADD], itcond, ".f32");
		snprintf(o, on, "s%u, s%u", i->rd, i->rm);
		break;
	case CM_VMOV:
		fmnem(t, "vmov", itcond, ".f32");
		snprintf(o, on, "s%u, s%u", i->rd, i->rm);
		break;
	case CM_VMAXNM: case CM_VMINNM:
		fmnem(t, i->op == CM_VMAXNM ? "vmaxnm" : "vminnm", -1, ".f32");
		snprintf(o, on, "s%u, s%u, s%u", i->rd, i->rn, i->rm);
		break;
	case CM_VSEL: {
		char b[8];
		snprintf(b, sizeof b, "vsel%s", cm_cond_name(i->cond));
		fmnem(t, b, -1, ".f32");
		snprintf(o, on, "s%u, s%u, s%u", i->rd, i->rn, i->rm);
		break;
	}
	case CM_VCMP:
		fmnem(t, i->flags & CMF_E ? "vcmpe" : "vcmp", itcond, ".f32");
		if (i->flags & CMF_Z)
			snprintf(o, on, "s%u, #0.0", i->rd);
		else
			snprintf(o, on, "s%u, s%u", i->rd, i->rm);
		break;
	case CM_VMOV_I: {
		uint32_t v = vfp_imm(i->fp);
		fmnem(t, "vmov", itcond, ".f32");
		snprintf(o, on, "s%u, #%u", i->rd, (unsigned)i->fp);
		/* objdump's value: the fewest of 1, 3 or 7 decimals that are exact */
		unsigned imm8 = i->fp, frac = 16 + (imm8 & 15);
		/* VFPExpandImm: frac/16 x 2^(xx + 1) with b6 clear, 2^(xx - 3) with b6 set */
		int pow = (imm8 & 0x40) ? (int)((imm8 >> 4) & 3) - 3 : (int)((imm8 >> 4) & 3) + 1;
		double val = (double)frac / 16.0;
		for (int k = 0; k < pow; k++)
			val *= 2.0;
		for (int k = 0; k > pow; k--)
			val /= 2.0;
		if (imm8 & 0x80)
			val = -val;
		int prec = 7;
		for (int pr = 1; pr <= 3; pr += 2) {
			double sc = pr == 1 ? 10.0 : 1000.0, x = val * sc;
			if (x == (double)(int64_t)x) {
				prec = pr;
				break;
			}
		}
		snprintf(t->comment, sizeof t->comment, "@ 0x%08" PRIx32 " % .*f", v, prec, val);
		break;
	}
	case CM_VMOV_SR:
		fmnem(t, "vmov", itcond, "");
		snprintf(o, on, "s%u, %s", i->rn, cm_reg_name(i->rd));
		break;
	case CM_VMOV_RS:
		fmnem(t, "vmov", itcond, "");
		snprintf(o, on, "%s, s%u", cm_reg_name(i->rd), i->rn);
		break;
	case CM_VMOV_SSRR: case CM_VMOV_RRSS: {
		char f[16];
		if (i->flags & CMF_DBL)
			snprintf(f, sizeof f, "d%u", i->rm);
		else
			snprintf(f, sizeof f, "s%u, s%u", i->rm, i->rm + 1u);
		fmnem(t, "vmov", itcond, "");
		if (i->op == CM_VMOV_RRSS)
			snprintf(o, on, "%s, %s, %s", cm_reg_name(i->rd), cm_reg_name(i->ra), f);
		else
			snprintf(o, on, "%s, %s, %s", f, cm_reg_name(i->rd), cm_reg_name(i->ra));
		break;
	}
	case CM_VMRS:
		fmnem(t, "vmrs", itcond, "");
		if (i->rd == 15)
			snprintf(o, on, "APSR_nzcv, fpscr");
		else
			snprintf(o, on, "%s, fpscr", cm_reg_name(i->rd));
		break;
	case CM_VMSR:
		fmnem(t, "vmsr", itcond, "");
		snprintf(o, on, "fpscr, %s", cm_reg_name(i->rd));
		break;
	case CM_VLDR: case CM_VSTR: {
		char r[8];
		snprintf(r, sizeof r, "%c%u", i->flags & CMF_DBL ? 'd' : 's', i->rd);
		fmnem(t, i->op == CM_VLDR ? "vldr" : "vstr", itcond, "");
		int neg = !(i->flags & CMF_U);
		if (i->imm == 0)
			snprintf(o, on, "%s, [%s]", r, cm_reg_name(i->rn));
		else
			snprintf(o, on, "%s, [%s, #%s%d]", r, cm_reg_name(i->rn), neg ? "-" : "", (int)i->imm);
		if (i->rn == 15)
			snprintf(t->comment, sizeof t->comment, "@ 0x%" PRIx32,
				 ((pc + 4) & ~3u) + (neg ? (uint32_t)-i->imm : (uint32_t)i->imm));
		else if (!neg)
			cm_imm_comment(t, (uint32_t)i->imm);
		else if (i->imm > 32)
			snprintf(t->comment, sizeof t->comment, "@ 0x%" PRIx32, (uint32_t)-i->imm);
		break;
	}
	case CM_VLDM: case CM_VSTM: {
		char l[24];
		int dbl = (i->flags & CMF_DBL) != 0, db = (i->flags & CMF_DB) != 0, w = (i->flags & CMF_W) != 0;
		freglist(l, sizeof l, i->rd, (unsigned)i->imm, dbl);
		if (i->rn == 13 && w && db == (i->op == CM_VSTM)) {
			fmnem(t, i->op == CM_VSTM ? "vpush" : "vpop", itcond, "");
			snprintf(o, on, "%s", l);
			break;
		}
		fmnem(t, i->op == CM_VLDM ? (db ? "vldmdb" : "vldmia") : (db ? "vstmdb" : "vstmia"), itcond, "");
		snprintf(o, on, "%s%s, %s", cm_reg_name(i->rn), w ? "!" : "", l);
		break;
	}
	case CM_VCVT_TOI: {
		const char *ty = i->flags & CMF_SGN ? ".s32.f32" : ".u32.f32";
		if (i->fp == CMFR_Z)
			fmnem(t, "vcvt", itcond, ty);
		else if (i->fp == CMFR_FPSCR)
			fmnem(t, "vcvtr", itcond, ty);
		else {
			char b[8];
			snprintf(b, sizeof b, "vcvt%c", rmc[i->fp]);
			fmnem(t, b, -1, ty);
		}
		snprintf(o, on, "s%u, s%u", i->rd, i->rm);
		break;
	}
	case CM_VCVT_TOF:
		fmnem(t, "vcvt", itcond, i->flags & CMF_SGN ? ".f32.s32" : ".f32.u32");
		snprintf(o, on, "s%u, s%u", i->rd, i->rm);
		break;
	case CM_VCVT_FIX: {
		char ty[16];
		const char *fx = i->flags & CMF_SGN ? (i->flags & CMF_ROT ? "s16" : "s32")
						    : (i->flags & CMF_ROT ? "u16" : "u32");
		if (i->flags & CMF_TOFIX)
			snprintf(ty, sizeof ty, ".%s.f32", fx);
		else
			snprintf(ty, sizeof ty, ".f32.%s", fx);
		fmnem(t, "vcvt", itcond, ty);
		snprintf(o, on, "s%u, s%u, #%u", i->rd, i->rd, (unsigned)i->shn);
		break;
	}
	case CM_VRINT: {
		char b[8];
		snprintf(b, sizeof b, "vrint%c", rmc[i->fp]);
		int cond_ok = i->fp == CMFR_Z || i->fp == CMFR_FPSCR || i->fp == CMFR_X;
		fmnem(t, b, cond_ok ? itcond : -1, ".f32");
		snprintf(o, on, "s%u, s%u", i->rd, i->rm);
		break;
	}
	default:
		break;
	}
}

/* ---- the arithmetic (§3.3) -------------------------------------------------------------- */

struct fpu {
	uint32_t fpscr;           /* its control bits read, its flags accumulated */
};

static int rmode(const struct fpu *f)
{
	return (int)((f->fpscr >> 22) & 3);
}

static int is_nan(uint32_t a) { return (a & 0x7F800000u) == 0x7F800000u && (a & 0x7FFFFFu); }
static int is_snan(uint32_t a) { return is_nan(a) && !(a & 0x400000u); }
static int is_inf(uint32_t a) { return (a & 0x7FFFFFFFu) == 0x7F800000u; }
static int is_zero(uint32_t a) { return !(a & 0x7FFFFFFFu); }
static uint32_t sgn(uint32_t a) { return a >> 31; }

/* FPUnpack's flush of a denormal input with FPSCR.FZ (IDC). */
static uint32_t flush_in(struct fpu *f, uint32_t a)
{
	if ((f->fpscr & FPSCR_FZ) && !(a & 0x7F800000u) && (a & 0x7FFFFFu)) {
		f->fpscr |= FPSCR_IDC;
		return a & 0x80000000u;
	}
	return a;
}

static uint32_t nan_out(struct fpu *f, uint32_t a)
{
	return f->fpscr & FPSCR_DN ? DEFAULT_NAN : a | 0x400000u;
}

/* FPProcessNaNs for n operands in priority order: 1 with *r set when one is a NaN. */
static int nans(struct fpu *f, const uint32_t *ops, int n, uint32_t *r)
{
	for (int k = 0; k < n; k++)
		if (is_snan(ops[k])) {
			f->fpscr |= FPSCR_IOC;
			*r = nan_out(f, ops[k]);
			return 1;
		}
	for (int k = 0; k < n; k++)
		if (is_nan(ops[k])) {
			*r = nan_out(f, ops[k]);
			return 1;
		}
	return 0;
}

static uint32_t invalid(struct fpu *f)
{
	f->fpscr |= FPSCR_IOC;
	return DEFAULT_NAN;
}

static int msb64(uint64_t m)
{
	int p = 63;
	while (!(m >> p))
		p--;
	return p;
}

/* A finite nonzero operand as m x 2^e. */
static void unpack(uint32_t a, uint64_t *m, int *e)
{
	uint32_t ex = (a >> 23) & 0xFF, fr = a & 0x7FFFFFu;
	if (ex) {
		*m = fr | 0x800000u;
		*e = (int)ex - 150;
	} else {
		*m = fr;
		*e = -149;
	}
}

/* FPRound (A2.5.3): sign, m x 2^e (m > 0; its lowest bit may be a sticky
 * bit standing for anything below it) rounded by mode to the format. */
static uint32_t round_pack(struct fpu *f, uint32_t sign, int e, uint64_t m, int mode)
{
	int p = msb64(m);
	if (p > 40) {
		int k = p - 40;
		m = m >> k | ((m & (((uint64_t)1 << k) - 1)) != 0);
		e += k;
		p = 40;
	}
	int E = p + e;
	if (E < -126 && (f->fpscr & FPSCR_FZ)) {
		f->fpscr |= FPSCR_UFC;
		return sign << 31;
	}
	int L = E - 23 < -149 ? -149 : E - 23;
	int sh = L - e, inexact = 0, up = 0;
	uint64_t q;
	if (sh <= 0) {
		q = m << -sh;
	} else if (sh > p + 1) {
		q = 0;
		inexact = 1;
		up = (mode == CMFR_P && !sign) || (mode == CMFR_M && sign);
	} else {
		q = m >> sh;
		uint64_t rem = m & (((uint64_t)1 << sh) - 1), half = (uint64_t)1 << (sh - 1);
		inexact = rem != 0;
		switch (mode) {
		case CMFR_N: up = rem > half || (rem == half && (q & 1)); break;
		case CMFR_A: up = rem >= half; break;
		case CMFR_P: up = inexact && !sign; break;
		case CMFR_M: up = inexact && sign; break;
		default: up = 0; break;
		}
	}
	q += (uint64_t)up;
	if (q >> 24) {
		q >>= 1;
		L++;
	}
	if (E < -126 && inexact)
		f->fpscr |= FPSCR_UFC;
	if (inexact)
		f->fpscr |= FPSCR_IXC;
	if (!q)
		return sign << 31;
	if (q < 0x800000u)
		return sign << 31 | (uint32_t)q;
	int biased = L + 23 + 127;
	if (biased >= 255) {
		f->fpscr |= FPSCR_OFC | FPSCR_IXC;
		int to_inf = mode == CMFR_N || mode == CMFR_A || (mode == CMFR_P && !sign) ||
			     (mode == CMFR_M && sign);
		return sign << 31 | (to_inf ? 0x7F800000u : 0x7F7FFFFFu);
	}
	return sign << 31 | (uint32_t)biased << 23 | ((uint32_t)q & 0x7FFFFFu);
}

/* The exact sum of two nonzero terms m x 2^e (each at most 48 bits),
 * rounded: aligned at bit 61 with the smaller's lost bits as a sticky
 * bit. Zero (an exact cancellation) is +0, or -0 rounding down. */
static uint32_t add_terms(struct fpu *f, uint32_t sa, int ea, uint64_t ma, uint32_t sb, int eb, uint64_t mb)
{
	int ka = 61 - msb64(ma), kb = 61 - msb64(mb);
	ma <<= ka;
	ea -= ka;
	mb <<= kb;
	eb -= kb;
	if (eb > ea) {
		uint64_t tm = ma;
		ma = mb, mb = tm;
		int te = ea;
		ea = eb, eb = te;
		uint32_t ts = sa;
		sa = sb, sb = ts;
	}
	int d = ea - eb;
	if (d > 63)
		mb = 1;
	else if (d > 0)
		mb = mb >> d | ((mb & (((uint64_t)1 << d) - 1)) != 0);
	uint64_t m;
	uint32_t s = sa;
	if (sa == sb) {
		m = ma + mb;
	} else if (ma >= mb) {
		m = ma - mb;
	} else {
		m = mb - ma;
		s = sb;
	}
	if (!m)
		return rmode(f) == CMFR_M ? 0x80000000u : 0;
	return round_pack(f, s, ea, m, rmode(f));
}

static uint32_t f_add(struct fpu *f, uint32_t a, uint32_t b)
{
	uint32_t r, ops[2];
	a = flush_in(f, a);
	b = flush_in(f, b);
	ops[0] = a, ops[1] = b;
	if (nans(f, ops, 2, &r))
		return r;
	if (is_inf(a) && is_inf(b) && sgn(a) != sgn(b))
		return invalid(f);
	if (is_inf(a))
		return a;
	if (is_inf(b))
		return b;
	if (is_zero(a) && is_zero(b))
		return sgn(a) == sgn(b) ? a : rmode(f) == CMFR_M ? 0x80000000u : 0;
	if (is_zero(a))
		return b;
	if (is_zero(b))
		return a;
	uint64_t ma, mb;
	int ea, eb;
	unpack(a, &ma, &ea);
	unpack(b, &mb, &eb);
	return add_terms(f, sgn(a), ea, ma, sgn(b), eb, mb);
}

static uint32_t f_mul(struct fpu *f, uint32_t a, uint32_t b)
{
	uint32_t r, ops[2];
	a = flush_in(f, a);
	b = flush_in(f, b);
	ops[0] = a, ops[1] = b;
	if (nans(f, ops, 2, &r))
		return r;
	uint32_t s = sgn(a) ^ sgn(b);
	if ((is_inf(a) && is_zero(b)) || (is_zero(a) && is_inf(b)))
		return invalid(f);
	if (is_inf(a) || is_inf(b))
		return s << 31 | 0x7F800000u;
	if (is_zero(a) || is_zero(b))
		return s << 31;
	uint64_t ma, mb;
	int ea, eb;
	unpack(a, &ma, &ea);
	unpack(b, &mb, &eb);
	return round_pack(f, s, ea + eb, ma * mb, rmode(f));
}

static uint32_t f_div(struct fpu *f, uint32_t a, uint32_t b)
{
	uint32_t r, ops[2];
	a = flush_in(f, a);
	b = flush_in(f, b);
	ops[0] = a, ops[1] = b;
	if (nans(f, ops, 2, &r))
		return r;
	uint32_t s = sgn(a) ^ sgn(b);
	if ((is_inf(a) && is_inf(b)) || (is_zero(a) && is_zero(b)))
		return invalid(f);
	if (is_inf(a) || is_zero(b)) {
		if (is_zero(b) && !is_inf(a))
			f->fpscr |= FPSCR_DZC;
		return s << 31 | 0x7F800000u;
	}
	if (is_zero(a) || is_inf(b))
		return s << 31;
	uint64_t ma, mb;
	int ea, eb;
	unpack(a, &ma, &ea);
	unpack(b, &mb, &eb);
	while (!(ma & 0x800000u))
		ma <<= 1, ea--;
	while (!(mb & 0x800000u))
		mb <<= 1, eb--;
	uint64_t n = ma << 40, q = n / mb, rem = n % mb;
	return round_pack(f, s, ea - eb - 41, q << 1 | (rem != 0), rmode(f));
}

static uint64_t isqrt64(uint64_t v, uint64_t *rem)
{
	uint64_t r = 0, bit = (uint64_t)1 << 62;
	while (bit > v)
		bit >>= 2;
	while (bit) {
		if (v >= r + bit) {
			v -= r + bit;
			r = (r >> 1) + bit;
		} else {
			r >>= 1;
		}
		bit >>= 2;
	}
	*rem = v;
	return r;
}

static uint32_t f_sqrt(struct fpu *f, uint32_t a)
{
	uint32_t r;
	a = flush_in(f, a);
	if (nans(f, &a, 1, &r))
		return r;
	if (is_zero(a))
		return a;
	if (sgn(a))
		return invalid(f);
	if (is_inf(a))
		return a;
	uint64_t m, rem;
	int e;
	unpack(a, &m, &e);
	while (!(m & 0x800000u))
		m <<= 1, e--;
	if (e & 1)
		m <<= 1, e--;
	uint64_t root = isqrt64(m << 38, &rem);
	return round_pack(f, 0, (e - 38) / 2 - 1, root << 1 | (rem != 0), rmode(f));
}

/* FPMulAdd(addend, op1, op2): addend + op1 x op2, rounded once. */
static uint32_t f_muladd(struct fpu *f, uint32_t c, uint32_t a, uint32_t b)
{
	uint32_t r, ops[3];
	c = flush_in(f, c);
	a = flush_in(f, a);
	b = flush_in(f, b);
	ops[0] = c, ops[1] = a, ops[2] = b;
	int inf_zero = (is_inf(a) && is_zero(b)) || (is_zero(a) && is_inf(b));
	int done = nans(f, ops, 3, &r);
	if (is_nan(c) && !is_snan(c) && inf_zero)
		return invalid(f);
	if (done)
		return r;
	uint32_t sp = sgn(a) ^ sgn(b);
	int infp = is_inf(a) || is_inf(b), zerop = is_zero(a) || is_zero(b);
	if (inf_zero || (is_inf(c) && infp && sgn(c) != sp))
		return invalid(f);
	if ((is_inf(c) && !sgn(c)) || (infp && !sp))
		return 0x7F800000u;
	if (is_inf(c) || infp)
		return 0xFF800000u;
	if (is_zero(c) && zerop && sgn(c) == sp)
		return c;
	if (zerop)
		return is_zero(c) ? (rmode(f) == CMFR_M ? 0x80000000u : 0) : c;
	uint64_t ma, mb, mc;
	int ea, eb, ec;
	unpack(a, &ma, &ea);
	unpack(b, &mb, &eb);
	if (is_zero(c))
		return round_pack(f, sp, ea + eb, ma * mb, rmode(f));
	unpack(c, &mc, &ec);
	return add_terms(f, sgn(c), ec, mc, sp, ea + eb, ma * mb);
}

/* FPCompare: the NZCV of VCMP (0110 equal, 1000 less, 0010 greater, 0011
 * unordered); IOC for a signalling NaN, or any NaN with VCMPE. */
static uint32_t f_cmp(struct fpu *f, uint32_t a, uint32_t b, int quiet_nan_signals)
{
	a = flush_in(f, a);
	b = flush_in(f, b);
	if (is_nan(a) || is_nan(b)) {
		if (is_snan(a) || is_snan(b) || quiet_nan_signals)
			f->fpscr |= FPSCR_IOC;
		return 0x3u << 28;
	}
	if (is_zero(a) && is_zero(b))
		return 0x6u << 28;
	if (a == b)
		return 0x6u << 28;
	/* order the encodings as signed magnitudes */
	int64_t ka = sgn(a) ? -(int64_t)(a & 0x7FFFFFFFu) : (int64_t)a;
	int64_t kb = sgn(b) ? -(int64_t)(b & 0x7FFFFFFFu) : (int64_t)b;
	return ka < kb ? 0x8u << 28 : 0x2u << 28;
}

/* The integer an operand rounds to by mode, as a 64-bit magnitude, with
 * *inexact; NaN and infinity are the callers'. */
static uint64_t round_int(uint32_t a, int mode, int *inexact)
{
	uint64_t m;
	int e;
	*inexact = 0;
	if (is_zero(a))
		return 0;
	unpack(a, &m, &e);
	if (e >= 0)
		return e > 40 ? UINT64_MAX : m << e;
	if (-e > 60) {
		*inexact = 1;
		int up = (mode == CMFR_P && !sgn(a)) || (mode == CMFR_M && sgn(a));
		return (uint64_t)up;
	}
	uint64_t q = m >> -e, rem = m & (((uint64_t)1 << -e) - 1), half = (uint64_t)1 << (-e - 1);
	*inexact = rem != 0;
	int up;
	switch (mode) {
	case CMFR_N: up = rem > half || (rem == half && (q & 1)); break;
	case CMFR_A: up = rem >= half; break;
	case CMFR_P: up = *inexact && !sgn(a); break;
	case CMFR_M: up = *inexact && sgn(a); break;
	default: up = 0; break;
	}
	return q + (uint64_t)up;
}

/* FPToFixed: to a size-bit integer (signed or not) after scaling by 2^fbits. */
static uint32_t f_to_fixed(struct fpu *f, uint32_t a, unsigned size, unsigned fbits, int sgnd, int mode)
{
	a = flush_in(f, a);
	if (is_nan(a)) {
		f->fpscr |= FPSCR_IOC;
		return 0;
	}
	int64_t lo = sgnd ? -((int64_t)1 << (size - 1)) : 0;
	int64_t hi = sgnd ? ((int64_t)1 << (size - 1)) - 1 : ((int64_t)1 << size) - 1;
	int64_t v;
	int inexact = 0;
	if (is_inf(a)) {
		v = sgn(a) ? INT64_MIN : INT64_MAX;
	} else {
		if (fbits && !is_zero(a)) {
			/* scale exactly: the exponent field cannot overflow here */
			uint64_t m;
			int e;
			unpack(a, &m, &e);
			e += (int)fbits;
			uint64_t q;
			if (e >= 0) {
				q = e > 40 ? UINT64_MAX : m << e;
			} else if (-e > 60) {
				q = (uint64_t)((mode == CMFR_P && !sgn(a)) || (mode == CMFR_M && sgn(a)));
				inexact = 1;
			} else {
				uint64_t rem = m & (((uint64_t)1 << -e) - 1);
				q = m >> -e;
				inexact = rem != 0;
				uint64_t half = (uint64_t)1 << (-e - 1);
				int up = mode == CMFR_N ? (rem > half || (rem == half && (q & 1)))
				       : mode == CMFR_A ? rem >= half
				       : mode == CMFR_P ? (inexact && !sgn(a))
				       : mode == CMFR_M ? (inexact && sgn(a)) : 0;
				q += (uint64_t)up;
			}
			v = q > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)q;
		} else {
			uint64_t q = round_int(a, mode, &inexact);
			v = q > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)q;
		}
		if (sgn(a))
			v = -v;
	}
	if (v < lo || v > hi) {
		f->fpscr |= FPSCR_IOC;
		v = v < lo ? lo : hi;
		inexact = 0;
	}
	if (inexact)
		f->fpscr |= FPSCR_IXC;
	return (uint32_t)v;
}

/* FixedToFP: a size-bit integer over 2^fbits, rounded by mode. */
static uint32_t f_from_fixed(struct fpu *f, uint32_t v, unsigned size, unsigned fbits, int sgnd, int mode)
{
	int64_t x;
	if (size == 16)
		x = sgnd ? (int16_t)v : (int64_t)(uint16_t)v;
	else
		x = sgnd ? (int32_t)v : (int64_t)v;
	if (!x)
		return 0;
	uint32_t s = x < 0;
	uint64_t m = s ? (uint64_t)-x : (uint64_t)x;
	return round_pack(f, s, -(int)fbits, m, mode);
}

/* FPRoundInt: to an integral value in the format; exact: VRINTX's inexact. */
static uint32_t f_rint(struct fpu *f, uint32_t a, int mode, int exact)
{
	uint32_t r;
	a = flush_in(f, a);
	if (nans(f, &a, 1, &r))
		return r;
	if (is_inf(a) || is_zero(a) || ((a >> 23) & 0xFF) >= 150)
		return a;
	int inexact;
	uint64_t q = round_int(a, mode, &inexact);
	if (exact && inexact)
		f->fpscr |= FPSCR_IXC;
	if (!q)
		return a & 0x80000000u;
	struct fpu g = *f;
	return round_pack(&g, sgn(a), 0, q, CMFR_N);   /* exact: q < 2^24 */
}

/* FPMaxNum / FPMinNum (ARMv8-M): a quiet NaN loses to a number. */
static uint32_t f_maxmin(struct fpu *f, uint32_t a, uint32_t b, int max)
{
	uint32_t r, ops[2];
	a = flush_in(f, a);
	b = flush_in(f, b);
	int qa = is_nan(a) && !is_snan(a), qb = is_nan(b) && !is_snan(b);
	if (qa && !is_nan(b))
		a = max ? 0xFF800000u : 0x7F800000u;
	else if (qb && !is_nan(a))
		b = max ? 0xFF800000u : 0x7F800000u;
	ops[0] = a, ops[1] = b;
	if (nans(f, ops, 2, &r))
		return r;
	if (is_zero(a) && is_zero(b))
		return max ? (a & b) : (a | b);   /* +0 beats -0 for max, -0 for min */
	uint32_t nzcv = f_cmp(f, a, b, 0);
	int a_bigger = nzcv == 0x2u << 28;
	return max == a_bigger ? a : b;
}

/* ---- the check, the lazy save, the state on entry and return ------------------------ */

int cms_fp_store_state(struct cms *s, struct cm_core *c, uint32_t at, uint32_t hook_pc)
{
	(void)hook_pc;
	int cyc = 0;
	for (unsigned k = 0; k < 16; k++)
		if (cmx_store_multi(s, c, at + 4 * k, c->s[k], &cyc) != 0)
			return -1;
	return cmx_store_multi(s, c, at + 0x40, c->fpscr, &cyc);
}

int cms_fp_load_state(struct cms *s, struct cm_core *c, uint32_t at)
{
	int cyc = 0;
	for (unsigned k = 0; k < 16; k++)
		if (cmx_load_multi(s, c, at + 4 * k, &c->s[k], &cyc) != 0)
			return -1;
	return cmx_load_multi(s, c, at + 0x40, &c->fpscr, &cyc);
}

/* ExecuteFPCheck (ARMv8-M): CPACR's CP10, a pending lazy save
 * (PreserveFPState), then a new FP context with FPCCR.ASPEN. */
int cms_fp_check(struct cms *s, struct cm_core *c)
{
	unsigned cp10 = (c->cpacr >> 20) & 3;
	if (!s->m.fpu || cp10 == 0 || cp10 == 2 || (cp10 == 1 && !cmx_privileged(c))) {
		cmx_fault(s, c, EXC_USAGEFAULT, UF_NOCP, "an FP instruction with %s",
			  !s->m.fpu ? "no FPU" : "CP10 not enabled in CPACR");
		return -1;
	}
	if (c->fpccr & FPCCR_LSPACT) {
		cms_trace_event(s, c->id, c->t, "lazy save of the FP state at 0x%08" PRIx32, c->fpcar);
		if (cms_fp_store_state(s, c, c->fpcar, c->ipc) != 0)
			return -1;
		c->fpccr &= ~FPCCR_LSPACT;
		c->extra += CM_FP_STATE_CYCLES;
	}
	if ((c->fpccr & FPCCR_ASPEN) && !(c->control & CONTROL_FPCA)) {
		c->fpscr = (c->fpscr & ~0x07C00000u) | (c->fpdscr & 0x07C00000u);
		c->control |= CONTROL_FPCA;
	}
	return 0;
}

/* ---- execution ----------------------------------------------------------------------- */

static uint32_t fneg(uint32_t a)
{
	return a ^ 0x80000000u;
}

void cms_exec_fp(struct cms *s, struct cm_core *c, const struct cm_insn *i, struct cm_xs *x)
{
	if (cms_fp_check(s, c) != 0)
		return;
	struct fpu f = {c->fpscr};
	uint32_t *S = c->s, a = S[i->rn], b = S[i->rm], d = S[i->rd];
	int mode = i->fp == CMFR_FPSCR || i->fp == CMFR_X ? rmode(&f) : i->fp;
	switch (i->op) {
	case CM_VADD: S[i->rd] = f_add(&f, a, b); break;
	case CM_VSUB: S[i->rd] = f_add(&f, a, fneg(b)); break;
	case CM_VMUL: S[i->rd] = f_mul(&f, a, b); break;
	case CM_VNMUL: S[i->rd] = fneg(f_mul(&f, a, b)); break;
	case CM_VDIV: S[i->rd] = f_div(&f, a, b); break;
	case CM_VSQRT: S[i->rd] = f_sqrt(&f, b); break;
	case CM_VABS: S[i->rd] = b & 0x7FFFFFFFu; break;
	case CM_VNEG: S[i->rd] = fneg(b); break;
	case CM_VMOV: S[i->rd] = b; break;
	case CM_VMOV_I: S[i->rd] = vfp_imm(i->fp); break;
	case CM_VMLA: S[i->rd] = f_add(&f, d, f_mul(&f, a, b)); break;
	case CM_VMLS: S[i->rd] = f_add(&f, d, fneg(f_mul(&f, a, b))); break;
	case CM_VNMLA: S[i->rd] = f_add(&f, fneg(d), fneg(f_mul(&f, a, b))); break;
	case CM_VNMLS: S[i->rd] = f_add(&f, fneg(d), f_mul(&f, a, b)); break;
	case CM_VFMA: S[i->rd] = f_muladd(&f, d, a, b); break;
	case CM_VFMS: S[i->rd] = f_muladd(&f, d, fneg(a), b); break;
	case CM_VFNMA: S[i->rd] = f_muladd(&f, fneg(d), fneg(a), b); break;
	case CM_VFNMS: S[i->rd] = f_muladd(&f, fneg(d), a, b); break;
	case CM_VCMP:
		{
			uint32_t nzcv = f_cmp(&f, d, i->flags & CMF_Z ? 0 : b, (i->flags & CMF_E) != 0);
			f.fpscr = (f.fpscr & 0x0FFFFFFFu) | nzcv;
		}
		break;
	case CM_VSEL: S[i->rd] = cmx_cond(c, i->cond) ? a : b; break;
	case CM_VMAXNM: S[i->rd] = f_maxmin(&f, a, b, 1); break;
	case CM_VMINNM: S[i->rd] = f_maxmin(&f, a, b, 0); break;
	case CM_VRINT: S[i->rd] = f_rint(&f, b, mode, i->fp == CMFR_X); break;
	case CM_VCVT_TOI: S[i->rd] = f_to_fixed(&f, b, 32, 0, (i->flags & CMF_SGN) != 0, mode); break;
	case CM_VCVT_TOF: S[i->rd] = f_from_fixed(&f, b, 32, 0, (i->flags & CMF_SGN) != 0, rmode(&f)); break;
	case CM_VCVT_FIX: {
		unsigned size = i->flags & CMF_ROT ? 16 : 32;
		int sg = (i->flags & CMF_SGN) != 0;
		if (i->flags & CMF_TOFIX) {
			uint32_t v = f_to_fixed(&f, d, size, i->shn, sg, CMFR_Z);
			if (size == 16)
				v = sg ? (uint32_t)(int32_t)(int16_t)v : v & 0xFFFF;
			S[i->rd] = v;
		} else {
			S[i->rd] = f_from_fixed(&f, d, size, i->shn, sg, CMFR_N);
		}
		break;
	}
	case CM_VMOV_SR: S[i->rn] = cmx_rget(c, i->rd); break;
	case CM_VMOV_RS: c->r[i->rd] = S[i->rn]; break;
	case CM_VMOV_SSRR: {
		unsigned m = i->flags & CMF_DBL ? 2u * i->rm : i->rm;
		S[m] = c->r[i->rd];
		S[m + 1] = c->r[i->ra];
		break;
	}
	case CM_VMOV_RRSS: {
		unsigned m = i->flags & CMF_DBL ? 2u * i->rm : i->rm;
		c->r[i->rd] = S[m];
		c->r[i->ra] = S[m + 1];
		break;
	}
	case CM_VMRS:
		if (i->rd == 15)
			c->apsr = (c->apsr & 0x0FFFFFFFu) | (f.fpscr & 0xF0000000u);
		else
			c->r[i->rd] = f.fpscr;
		break;
	case CM_VMSR:
		f.fpscr = c->r[i->rd] & FPSCR_WRITABLE;
		break;
	case CM_VLDR: case CM_VSTR: {
		uint32_t base = i->rn == 15 ? (cmx_rget(c, 15) & ~3u) : cmx_rget(c, i->rn);
		uint32_t addr = i->flags & CMF_U ? base + (uint32_t)i->imm : base - (uint32_t)i->imm;
		unsigned n = i->flags & CMF_DBL ? 2 : 1, first = i->flags & CMF_DBL ? 2u * i->rd : i->rd;
		if (addr & 3) {
			cmx_fault(s, c, EXC_USAGEFAULT, UF_UNALIGNED, "unaligned %s at 0x%08" PRIx32,
				  i->op == CM_VLDR ? "VLDR" : "VSTR", addr);
			return;
		}
		for (unsigned k = 0; k < n; k++) {
			if (i->op == CM_VLDR) {
				if (cmx_load_multi(s, c, addr + 4 * k, &S[first + k], &x->cyc) != 0)
					return;
			} else if (cmx_store_multi(s, c, addr + 4 * k, S[first + k], &x->cyc) != 0) {
				return;
			}
		}
		break;
	}
	case CM_VLDM: case CM_VSTM: {
		unsigned words = i->flags & CMF_DBL ? 2u * (unsigned)i->imm : (unsigned)i->imm;
		unsigned first = i->flags & CMF_DBL ? 2u * i->rd : i->rd;
		uint32_t base = cmx_rget(c, i->rn);
		uint32_t start = i->flags & CMF_DB ? base - 4 * words : base;
		uint32_t end = i->flags & CMF_DB ? start : base + 4 * words;
		if ((i->flags & CMF_W) && i->rn == 13 && !cmx_sp_ok(s, c, end))
			return;
		if (start & 3) {
			cmx_fault(s, c, EXC_USAGEFAULT, UF_UNALIGNED, "unaligned %s at 0x%08" PRIx32,
				  i->op == CM_VLDM ? "VLDM" : "VSTM", start);
			return;
		}
		for (unsigned k = 0; k < words; k++) {
			if (i->op == CM_VLDM) {
				if (cmx_load_multi(s, c, start + 4 * k, &S[first + k], &x->cyc) != 0)
					return;
			} else if (cmx_store_multi(s, c, start + 4 * k, S[first + k], &x->cyc) != 0) {
				return;
			}
		}
		if (i->flags & CMF_W) {
			if (i->rn == 13)
				cmx_set_sp(s, c, end);
			else
				c->r[i->rn] = end;
		}
		break;
	}
	default:
		assert(0);
		break;
	}
	c->fpscr = f.fpscr;
}
