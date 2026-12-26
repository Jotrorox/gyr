/* The Thumb backend's layout, encoding, records and writers
 * (docs/thumb.md §2, §8, §9, §11): literal pools placed after each
 * function (and in islands inside a long one), branches relaxed, the
 * image laid out from CORTEX.vectors, the symbols resolved, every
 * instruction encoded and decoded again with the simulator's cm_decode,
 * the per-function records, the write hook's side table, and the
 * listing, Intel HEX, raw binary, UF2, bar and size table; the
 * second-stage loader in front of the image in each (§2). */

#include "thumb_impl.h"
#include "cabi.h"
#include "guard.h"
#include "diag.h"
#include "rv32.h"
#include "uf2.h"
#include "stack.h"

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#define POOL_REACH 1020          /* LDR Rt, [PC, #imm8 * 4] */
#define POOL_MARGIN 16

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

static int is32(int op)
{
	return op == CM_MSR || op == CM_MRS || op == CM_DSB || op == CM_DMB || op == CM_ISB ||
	       op > CM_IT;
}

/* An ARMv8-M Main instruction (CBZ, CBNZ, IT and the 32-bit forms), which
 * encode_t2 encodes from the decoder's fields. */
static int is_t2(int op)
{
	return op >= CM_CBZ;
}

static void mi_insn(const struct thumb_mi *x, struct cm_insn *i)
{
	memset(i, 0, sizeof *i);
	i->op = x->op;
	i->rd = x->rd, i->rn = x->rn, i->rm = x->rm, i->ra = x->ra;
	i->imm = x->imm;
	i->list = x->list;
	i->cond = x->cond;
	i->sh = x->sh, i->shn = x->shn, i->width = x->width, i->flags = x->flags, i->fp = x->fp;
}

/* Bytes of a machine instruction, before pools. */
static uint32_t mi_size(const struct thumb_mi *m)
{
	switch (m->kind) {
	case TK_OP: return is32(m->op) ? 4 : 2;
	case TK_B:
		if (m->flags & TB_CB)
			return m->far == 0 ? 2 : m->far == 1 ? 4 : 6;
		if (m->cond == C_AL)
			return m->far ? 4 : 2;
		return m->far == 0 ? 2 : m->far == 1 || m->far == 3 ? 4 : 6;
	case TK_BL: return 4;
	case TK_FARCALL: return 2;
	case TK_LIT: return 2;
	case TK_WORD: return 4;
	default: return 0;
	}
}

/* Is m an unconditional transfer (nothing falls through it)? */
static int barrier(const struct thumb_mi *m)
{
	if (m->kind == TK_B && m->cond == C_AL)
		return 1;
	if (m->kind == TK_OP && (m->op == CM_POP || m->op == CM_LDM_W) && (m->list & 0x8000))
		return 1;
	if (m->kind == TK_OP && m->op == CM_BX)
		return 1;
	return 0;
}

/* ---- encoding -------------------------------------------------------------------- */

static int alu_code(int op)
{
	static const uint8_t ops[16] = {CM_AND, CM_EOR, CM_LSL_R, CM_LSR_R, CM_ASR_R, CM_ADC, CM_SBC,
					CM_ROR, CM_TST, CM_RSB, CM_CMP_R, CM_CMN, CM_ORR, CM_MUL,
					CM_BIC, CM_MVN};
	for (int i = 0; i < 16; i++)
		if (ops[i] == op)
			return i;
	return -1;
}

static int mem_code(int op)
{
	static const uint8_t ops[8] = {CM_STR_R, CM_STRH_R, CM_STRB_R, CM_LDRSB_R, CM_LDR_R, CM_LDRH_R,
				       CM_LDRB_R, CM_LDRSH_R};
	for (int i = 0; i < 8; i++)
		if (ops[i] == op)
			return i;
	return -1;
}

/* The halfwords of an instruction of enum cm_op with fields as cm_decode
 * gives them: hw[0], hw[1] for a 32-bit one. Returns the count, 0 when
 * the fields do not fit the encoding. */
static int encode(int op, int rd, int rn, int rm, int32_t imm, uint16_t list, int cond, uint16_t *hw)
{
	uint32_t u = (uint32_t)imm;
#define LO(r) ((r) >= 0 && (r) < 8)
	switch (op) {
	case CM_LSL_I: case CM_LSR_I: case CM_ASR_I: {
		uint32_t k = u == 32 && op != CM_LSL_I ? 0 : u;
		if (k > 31 || !LO(rd) || !LO(rm))
			return 0;
		int o = op == CM_LSL_I ? 0 : op == CM_LSR_I ? 1 : 2;
		hw[0] = (uint16_t)(o << 11 | k << 6 | (uint32_t)rm << 3 | (uint32_t)rd);
		return 1;
	}
	case CM_ADD_R: case CM_SUB_R:
		if (!LO(rd) || !LO(rn) || !LO(rm))
			return 0;
		hw[0] = (uint16_t)((op == CM_ADD_R ? 0x1800 : 0x1A00) | rm << 6 | rn << 3 | rd);
		return 1;
	case CM_ADD_I3: case CM_SUB_I3:
		if (u > 7 || !LO(rd) || !LO(rn))
			return 0;
		hw[0] = (uint16_t)((op == CM_ADD_I3 ? 0x1C00 : 0x1E00) | u << 6 | (uint32_t)rn << 3 |
				   (uint32_t)rd);
		return 1;
	case CM_MOV_I: case CM_CMP_I: case CM_ADD_I8: case CM_SUB_I8: {
		if (u > 255 || !LO(rd))
			return 0;
		int o = op == CM_MOV_I ? 0 : op == CM_CMP_I ? 1 : op == CM_ADD_I8 ? 2 : 3;
		hw[0] = (uint16_t)(0x2000 | o << 11 | rd << 8 | (int)u);
		return 1;
	}
	case CM_ADD_HI: case CM_CMP_HI: case CM_MOV_HI: {
		int o = op == CM_ADD_HI ? 0 : op == CM_CMP_HI ? 1 : 2;
		if (rd < 0 || rd > 15 || rm < 0 || rm > 15)
			return 0;
		hw[0] = (uint16_t)(0x4400 | o << 8 | (rd & 8) << 4 | rm << 3 | (rd & 7));
		return 1;
	}
	case CM_BX: case CM_BLX:
		hw[0] = (uint16_t)((op == CM_BX ? 0x4700 : 0x4780) | rm << 3);
		return 1;
	case CM_LDR_LIT:
		if ((u & 3) || u > 1020 || !LO(rd))
			return 0;
		hw[0] = (uint16_t)(0x4800 | rd << 8 | u / 4);
		return 1;
	case CM_STR_I: case CM_LDR_I:
		if ((u & 3) || u > 124 || !LO(rd) || !LO(rn))
			return 0;
		hw[0] = (uint16_t)((op == CM_STR_I ? 0x6000 : 0x6800) | (u / 4) << 6 | (uint32_t)rn << 3 |
				   (uint32_t)rd);
		return 1;
	case CM_STRB_I: case CM_LDRB_I:
		if (u > 31 || !LO(rd) || !LO(rn))
			return 0;
		hw[0] = (uint16_t)((op == CM_STRB_I ? 0x7000 : 0x7800) | u << 6 | (uint32_t)rn << 3 |
				   (uint32_t)rd);
		return 1;
	case CM_STRH_I: case CM_LDRH_I:
		if ((u & 1) || u > 62 || !LO(rd) || !LO(rn))
			return 0;
		hw[0] = (uint16_t)((op == CM_STRH_I ? 0x8000 : 0x8800) | (u / 2) << 6 | (uint32_t)rn << 3 |
				   (uint32_t)rd);
		return 1;
	case CM_STR_SP: case CM_LDR_SP:
		if ((u & 3) || u > 1020 || !LO(rd))
			return 0;
		hw[0] = (uint16_t)((op == CM_STR_SP ? 0x9000 : 0x9800) | rd << 8 | u / 4);
		return 1;
	case CM_ADR: case CM_ADD_RSP:
		if ((u & 3) || u > 1020 || !LO(rd))
			return 0;
		hw[0] = (uint16_t)((op == CM_ADR ? 0xA000 : 0xA800) | rd << 8 | u / 4);
		return 1;
	case CM_ADD_SP: case CM_SUB_SP:
		if ((u & 3) || u > 508)
			return 0;
		hw[0] = (uint16_t)((op == CM_ADD_SP ? 0xB000 : 0xB080) | u / 4);
		return 1;
	case CM_SXTH: case CM_SXTB: case CM_UXTH: case CM_UXTB: {
		int o = op == CM_SXTH ? 0 : op == CM_SXTB ? 1 : op == CM_UXTH ? 2 : 3;
		if (!LO(rd) || !LO(rm))
			return 0;
		hw[0] = (uint16_t)(0xB200 | o << 6 | rm << 3 | rd);
		return 1;
	}
	case CM_REV: case CM_REV16: case CM_REVSH: {
		int o = op == CM_REV ? 0 : op == CM_REV16 ? 1 : 3;
		if (!LO(rd) || !LO(rm))
			return 0;
		hw[0] = (uint16_t)(0xBA00 | o << 6 | rm << 3 | rd);
		return 1;
	}
	case CM_PUSH:
		if (!list || (list & 0xbf00))
			return 0;
		hw[0] = (uint16_t)(0xB400 | (list & 0x4000 ? 0x100 : 0) | (list & 0xff));
		return 1;
	case CM_POP:
		if (!list || (list & 0x7f00))
			return 0;
		hw[0] = (uint16_t)(0xBC00 | (list & 0x8000 ? 0x100 : 0) | (list & 0xff));
		return 1;
	case CM_CPS:
		hw[0] = (uint16_t)(0xB660 | (cond ? 0x10 : 0) | 2);
		return 1;
	case CM_BKPT:
		hw[0] = (uint16_t)(0xBE00 | (u & 0xff));
		return 1;
	case CM_NOP: hw[0] = 0xBF00; return 1;
	case CM_WFI: hw[0] = 0xBF30; return 1;
	case CM_WFE: hw[0] = 0xBF20; return 1;
	case CM_SEV: hw[0] = 0xBF40; return 1;
	case CM_STM: case CM_LDM:
		if (!LO(rn) || !list || (list & 0xff00))
			return 0;
		hw[0] = (uint16_t)((op == CM_STM ? 0xC000 : 0xC800) | rn << 8 | list);
		return 1;
	case CM_MSR:
		hw[0] = (uint16_t)(0xF380 | (rn & 15));
		hw[1] = (uint16_t)(0x8800 | (u & 0xff));
		return 2;
	case CM_MRS:
		hw[0] = 0xF3EF;
		hw[1] = (uint16_t)(0x8000 | (rd & 15) << 8 | (u & 0xff));
		return 2;
	case CM_DSB: hw[0] = 0xF3BF; hw[1] = (uint16_t)(0x8F40 | (u & 15)); return 2;
	case CM_DMB: hw[0] = 0xF3BF; hw[1] = (uint16_t)(0x8F50 | (u & 15)); return 2;
	case CM_ISB: hw[0] = 0xF3BF; hw[1] = (uint16_t)(0x8F60 | (u & 15)); return 2;
	default: {
		int a = alu_code(op);
		if (a >= 0) {
			if (!LO(rd) || !LO(rm))
				return 0;
			hw[0] = (uint16_t)(0x4000 | a << 6 | rm << 3 | rd);
			return 1;
		}
		int mc = mem_code(op);
		if (mc >= 0) {
			if (!LO(rd) || !LO(rn) || !LO(rm))
				return 0;
			hw[0] = (uint16_t)(0x5000 | mc << 9 | rm << 6 | rn << 3 | rd);
			return 1;
		}
		return 0;
	}
	}
#undef LO
}

/* ThumbExpandImm's inverse: the imm12 (i:imm3:imm8) of a modified
 * immediate, in the order GNU as picks them; -1 when v has none. */
static int mod_imm(uint32_t v)
{
	if (v < 256)
		return (int)v;
	uint32_t b = v & 0xFF;
	if (v == (b << 16 | b))
		return (int)(0x100 | b);
	b = (v >> 8) & 0xFF;
	if (v == (b << 24 | b << 8))
		return (int)(0x200 | b);
	b = v & 0xFF;
	if (v == b * 0x01010101u)
		return (int)(0x300 | b);
	for (unsigned n = 8; n < 32; n++) {
		uint32_t un = v << n | v >> (32 - n);   /* ROL by n undoes ROR by n */
		if (un >= 0x80 && un <= 0xFF)
			return (int)(n << 7 | (un & 0x7F));
	}
	return -1;
}

static void t2_imm12(uint16_t *hw, unsigned imm12)
{
	hw[0] = (uint16_t)(hw[0] | (imm12 >> 11 & 1) << 10);
	hw[1] = (uint16_t)(hw[1] | (imm12 >> 8 & 7) << 12 | (imm12 & 0xFF));
}

/* The halfwords of an ARMv8-M Main instruction (an op after CM_IT, and
 * CBZ, CBNZ, IT) with the fields cm_decode gives it, or 0 when they do not
 * fit: the encodings of ARM DDI 0553 C2, the ones the backend emits. */
static int encode_t2(const struct cm_insn *i, uint16_t *hw)
{
	unsigned rd = i->rd, rn = i->rn, rm = i->rm, ra = i->ra;
	uint32_t u = (uint32_t)i->imm;
	int s = (i->flags & CMF_S) != 0;
	static const int8_t dp[CM_MVN_W - CM_AND_W + 1] = {0, 1, 2, 3, 4, 8, 10, 11, 13, 14, 0, 4, 13, 8, 2, 3};
	switch (i->op) {
	case CM_CBZ: case CM_CBNZ:
		if (rn > 7 || (u & 1) || u > 126)
			return 0;
		hw[0] = (uint16_t)((i->op == CM_CBZ ? 0xB100 : 0xB900) | (u >> 6 & 1) << 9 | (u >> 1 & 31) << 3 | rn);
		return 1;
	case CM_IT:
		if (i->cond > 14 || !(u & 15))
			return 0;
		hw[0] = (uint16_t)(0xBF00 | i->cond << 4 | (u & 15));
		return 1;
	case CM_AND_W: case CM_BIC_W: case CM_ORR_W: case CM_ORN_W: case CM_EOR_W: case CM_ADD_W:
	case CM_ADC_W: case CM_SBC_W: case CM_SUB_W: case CM_RSB_W: case CM_TST_W: case CM_TEQ_W:
	case CM_CMP_W: case CM_CMN_W: case CM_MOV_W: case CM_MVN_W: {
		int op = dp[i->op - CM_AND_W];
		int cmp = i->op == CM_TST_W || i->op == CM_TEQ_W || i->op == CM_CMP_W || i->op == CM_CMN_W;
		int mv = i->op == CM_MOV_W || i->op == CM_MVN_W;
		unsigned d = cmp ? 15 : rd, n = mv ? 15 : rn;
		if (cmp)
			s = 1;
		if (i->flags & CMF_REG) {
			unsigned type = i->sh == 4 ? 3 : i->sh, amt = i->sh == 4 ? 0 : i->shn;
			if ((type == 1 || type == 2) && amt == 32)
				amt = 0;
			if (amt > 31 || (i->sh == 3 && !amt))
				return 0;
			hw[0] = (uint16_t)(0xEA00 | op << 5 | s << 4 | n);
			hw[1] = (uint16_t)((amt >> 2) << 12 | d << 8 | (amt & 3) << 6 | type << 4 | rm);
			return 2;
		}
		int k = mod_imm(u);
		if (k < 0)
			return 0;
		hw[0] = (uint16_t)(0xF000 | op << 5 | s << 4 | n);
		hw[1] = (uint16_t)(d << 8);
		t2_imm12(hw, (unsigned)k);
		return 2;
	}
	case CM_MOVW: case CM_MOVT:
		if (u > 0xFFFF)
			return 0;
		hw[0] = (uint16_t)((i->op == CM_MOVW ? 0xF240 : 0xF2C0) | (u >> 12));
		hw[1] = (uint16_t)(rd << 8);
		t2_imm12(hw, u & 0xFFF);
		return 2;
	case CM_ADDW: case CM_SUBW:
		if (u > 0xFFF)
			return 0;
		hw[0] = (uint16_t)((i->op == CM_ADDW ? 0xF200 : 0xF2A0) | rn);
		hw[1] = (uint16_t)(rd << 8);
		t2_imm12(hw, u);
		return 2;
	case CM_BFI: case CM_BFC: case CM_UBFX: case CM_SBFX: {
		unsigned lsb = i->shn, w = i->width;
		if (!w || lsb + w > 32)
			return 0;
		unsigned base = i->op == CM_UBFX ? 0xF3C0 : i->op == CM_SBFX ? 0xF340 : 0xF360;
		unsigned last = i->op == CM_UBFX || i->op == CM_SBFX ? w - 1 : lsb + w - 1;
		hw[0] = (uint16_t)(base | (i->op == CM_BFC ? 15 : rn));
		hw[1] = (uint16_t)((lsb >> 2) << 12 | rd << 8 | (lsb & 3) << 6 | last);
		return 2;
	}
	case CM_SSAT: case CM_USAT: {   /* no shift */
		unsigned sat = i->op == CM_SSAT ? i->width - 1u : i->width;
		if (!i->width || i->width > 32 || sat > 31 || i->sh || i->shn)
			return 0;
		hw[0] = (uint16_t)((i->op == CM_SSAT ? 0xF300 : 0xF380) | rm);
		hw[1] = (uint16_t)(rd << 8 | sat);
		return 2;
	}
	case CM_SDIV: case CM_UDIV:
		hw[0] = (uint16_t)((i->op == CM_SDIV ? 0xFB90 : 0xFBB0) | rn);
		hw[1] = (uint16_t)(0xF0F0 | rd << 8 | rm);
		return 2;
	case CM_MUL_W: case CM_MLA: case CM_MLS:
		hw[0] = (uint16_t)(0xFB00 | rn);
		hw[1] = (uint16_t)((i->op == CM_MUL_W ? 15 : ra) << 12 | rd << 8 | (i->op == CM_MLS ? 0x10 : 0) | rm);
		return 2;
	case CM_UMULL: case CM_SMULL: case CM_UMLAL: case CM_SMLAL: {
		static const uint16_t base[4] = {0xFBA0, 0xFB80, 0xFBE0, 0xFBC0};
		hw[0] = (uint16_t)(base[i->op - CM_UMULL] | rn);
		hw[1] = (uint16_t)(rd << 12 | ra << 8 | rm);
		return 2;
	}
	case CM_B_W: case CM_BCOND_W: {
		int32_t off = i->imm;
		uint32_t v = (uint32_t)off;
		if (i->op == CM_B_W) {
			if (off < -(1 << 24) || off >= (1 << 24) || (off & 1))
				return 0;
			uint32_t sb = (v >> 24) & 1, i1 = (v >> 23) & 1, i2 = (v >> 22) & 1;
			uint32_t j1 = !(i1 ^ sb), j2 = !(i2 ^ sb);
			hw[0] = (uint16_t)(0xF000 | sb << 10 | ((v >> 12) & 0x3FF));
			hw[1] = (uint16_t)(0x9000 | j1 << 13 | j2 << 11 | ((v >> 1) & 0x7FF));
		} else {
			if (off < -(1 << 20) || off >= (1 << 20) || (off & 1) || i->cond > 13)
				return 0;
			uint32_t sb = (v >> 20) & 1, j2 = (v >> 19) & 1, j1 = (v >> 18) & 1;
			hw[0] = (uint16_t)(0xF000 | sb << 10 | i->cond << 6 | ((v >> 12) & 0x3F));
			hw[1] = (uint16_t)(0x8000 | j1 << 13 | j2 << 11 | ((v >> 1) & 0x7FF));
		}
		return 2;
	}
	case CM_LDREX: case CM_STREX: case CM_LDA: case CM_STL: case CM_LDAEX: case CM_STLEX: {
		unsigned w = i->width;
		if (w == 4 && (i->op == CM_LDREX || i->op == CM_STREX)) {
			if ((u & 3) || u > 1020)
				return 0;
			hw[0] = (uint16_t)((i->op == CM_LDREX ? 0xE850 : 0xE840) | rn);
			hw[1] = (uint16_t)(rd << 12 | (i->op == CM_LDREX ? 15 : ra) << 8 | u / 4);
			return 2;
		}
		if (u || (w != 1 && w != 2 && w != 4))
			return 0;
		unsigned sz = w == 1 ? 0 : w == 2 ? 1 : 2;
		unsigned op3 = i->op == CM_LDREX || i->op == CM_STREX ? 4 + sz : i->op == CM_LDA || i->op == CM_STL
			? 8 + sz : 12 + sz;
		int load = i->op == CM_LDREX || i->op == CM_LDA || i->op == CM_LDAEX;
		unsigned low = i->op == CM_STREX || i->op == CM_STLEX ? ra : 15;
		hw[0] = (uint16_t)((load ? 0xE8D0 : 0xE8C0) | rn);
		hw[1] = (uint16_t)(rd << 12 | 0xF00 | op3 << 4 | low);
		return 2;
	}
	case CM_CLREX:
		hw[0] = 0xF3BF;
		hw[1] = 0x8F2F;
		return 2;
	case CM_LDR_W: case CM_LDRB_W: case CM_LDRH_W: case CM_LDRSB_W: case CM_LDRSH_W:
	case CM_STR_W: case CM_STRB_W: case CM_STRH_W: {
		/* [rn, #imm12] only, the offset added */
		static const uint8_t sz[] = {[CM_LDR_W - CM_LDR_W] = 2, [CM_LDRB_W - CM_LDR_W] = 0,
			[CM_LDRH_W - CM_LDR_W] = 1, [CM_LDRSB_W - CM_LDR_W] = 0x10, [CM_LDRSH_W - CM_LDR_W] = 0x11,
			[CM_STR_W - CM_LDR_W] = 2, [CM_STRB_W - CM_LDR_W] = 0, [CM_STRH_W - CM_LDR_W] = 1};
		unsigned k = sz[i->op - CM_LDR_W], l = i->op < CM_STR_W;
		if (u > 4095 || (i->flags & (CMF_REG | CMF_W | CMF_T)) || rn == 15)
			return 0;
		hw[0] = (uint16_t)(0xF880 | (k >> 4) << 8 | (k & 3) << 5 | l << 4 | rn);
		hw[1] = (uint16_t)(rd << 12 | u);
		return 2;
	}
	case CM_LDRD: case CM_STRD: {
		if ((u & 3) || u > 1020)
			return 0;
		unsigned p = (i->flags & CMF_P) != 0, up = (i->flags & CMF_U) != 0, w = (i->flags & CMF_W) != 0;
		hw[0] = (uint16_t)(0xE840 | p << 8 | up << 7 | w << 5 | (i->op == CM_LDRD ? 0x10 : 0) | rn);
		hw[1] = (uint16_t)(rd << 12 | ra << 8 | u / 4);
		return 2;
	}
	case CM_LDM_W: case CM_STM_W: {
		unsigned db = (i->flags & CMF_DB) != 0, w = (i->flags & CMF_W) != 0;
		unsigned l = i->op == CM_LDM_W;
		uint16_t list = i->list;
		int n = __builtin_popcount(list);
		if (rn == 15 || n < 2 || (list & 0x2000) || (w && (list & (1u << rn))))
			return 0;
		if (l ? (list & 0xC000) == 0xC000 : (list & 0x8000) != 0)
			return 0;
		hw[0] = (uint16_t)(0xE800 | (db ? 2u : 1u) << 7 | w << 5 | l << 4 | rn);
		hw[1] = list;
		return 2;
	}
	/* the FPU: S registers d, n, m as Vd:D, Vn:N, Vm:M */
#define VD(x) (((x) & 1) << 6), (((x) >> 1) << 12)
	case CM_VADD: case CM_VSUB: case CM_VMUL: case CM_VNMUL: case CM_VDIV: case CM_VMLA: case CM_VMLS:
	case CM_VNMLA: case CM_VNMLS: case CM_VFMA: case CM_VFMS: case CM_VFNMA: case CM_VFNMS: {
		static const struct { uint8_t op; uint8_t o; uint8_t op6; } t3[] = {
			{CM_VMLA, 0, 0}, {CM_VMLS, 0, 1}, {CM_VNMLS, 1, 0}, {CM_VNMLA, 1, 1}, {CM_VMUL, 2, 0},
			{CM_VNMUL, 2, 1}, {CM_VADD, 3, 0}, {CM_VSUB, 3, 1}, {CM_VDIV, 4, 0}, {CM_VFNMS, 5, 0},
			{CM_VFNMA, 5, 1}, {CM_VFMA, 6, 0}, {CM_VFMS, 6, 1},
		};
		unsigned k = 0;
		while (t3[k].op != i->op)
			k++;
		unsigned o = t3[k].o;
		if (rd > 31 || rn > 31 || rm > 31)
			return 0;
		hw[0] = (uint16_t)(0xEE00 | (o >> 2) << 7 | (rd & 1) << 6 | (o & 3) << 4 | (rn >> 1));
		hw[1] = (uint16_t)(0x0A00 | (rd >> 1) << 12 | (rn & 1) << 7 | t3[k].op6 << 6 | (rm & 1) << 5 | (rm >> 1));
		return 2;
	}
	case CM_VMOV: case CM_VABS: case CM_VNEG: case CM_VSQRT: case CM_VCMP: case CM_VCVT_TOI: case CM_VCVT_TOF: {
		unsigned opc2, top;
		switch (i->op) {
		case CM_VMOV: opc2 = 0, top = 0; break;
		case CM_VABS: opc2 = 0, top = 1; break;
		case CM_VNEG: opc2 = 1, top = 0; break;
		case CM_VSQRT: opc2 = 1, top = 1; break;
		case CM_VCMP: opc2 = i->flags & CMF_Z ? 5 : 4, top = (i->flags & CMF_E) != 0; break;
		case CM_VCVT_TOF: opc2 = 8, top = (i->flags & CMF_SGN) != 0; break;
		default:
			if (i->fp != CMFR_Z && i->fp != CMFR_FPSCR)
				return 0;
			opc2 = i->flags & CMF_SGN ? 13 : 12, top = i->fp == CMFR_Z;
			break;
		}
		unsigned m2 = i->op == CM_VCMP && (i->flags & CMF_Z) ? 0 : rm;
		hw[0] = (uint16_t)(0xEEB0 | (rd & 1) << 6 | opc2);
		hw[1] = (uint16_t)(0x0A40 | (rd >> 1) << 12 | top << 7 | (m2 & 1) << 5 | (m2 >> 1));
		return 2;
	}
	case CM_VMOV_I:
		hw[0] = (uint16_t)(0xEEB0 | (rd & 1) << 6 | (i->fp >> 4));
		hw[1] = (uint16_t)(0x0A00 | (rd >> 1) << 12 | (i->fp & 15));
		return 2;
	case CM_VMOV_SR: case CM_VMOV_RS:
		if (rn > 31 || rd > 14)
			return 0;
		hw[0] = (uint16_t)((i->op == CM_VMOV_RS ? 0xEE10 : 0xEE00) | (rn >> 1));
		hw[1] = (uint16_t)(0x0A10 | rd << 12 | (rn & 1) << 7);
		return 2;
	case CM_VMRS: case CM_VMSR:
		hw[0] = i->op == CM_VMRS ? 0xEEF1 : 0xEEE1;
		hw[1] = (uint16_t)(0x0A10 | rd << 12);
		return 2;
#undef VD
	default:
		return 0;
	}
}

static void put16(uint8_t *b, uint16_t v)
{
	b[0] = (uint8_t)v;
	b[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *b, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		b[i] = (uint8_t)(v >> (8 * i));
}

/* The BL from pc to target. */
static void enc_bl(uint32_t pc, uint32_t target, uint16_t *hw)
{
	int32_t off = (int32_t)(target - (pc + 4));
	uint32_t v = (uint32_t)off;
	uint32_t s = (v >> 24) & 1, i1 = (v >> 23) & 1, i2 = (v >> 22) & 1;
	uint32_t j1 = !(i1 ^ s), j2 = !(i2 ^ s);
	hw[0] = (uint16_t)(0xF000 | s << 10 | ((v >> 12) & 0x3FF));
	hw[1] = (uint16_t)(0xD000 | j1 << 13 | j2 << 11 | ((v >> 1) & 0x7FF));
}

/* Checks one encoded instruction against the decoder: the same kind, and
 * the fields that decode re-encode to the same halfwords. */
static void check(const struct thumb_fn *fn, uint32_t pc, int op, const uint16_t *hw, int n)
{
	struct cm_insn d;
	cm_decode(hw[0], n > 1 ? hw[1] : 0, &d);
	int ok = d.op == op && d.size == 2 * n && !d.unpred;
	if (ok && is_t2(op)) {
		uint16_t again[2];
		int m = encode_t2(&d, again);
		ok = m == n && again[0] == hw[0] && (n < 2 || again[1] == hw[1]);
	} else if (ok && op != CM_BL && op != CM_B && op != CM_BCOND && op != CM_LDR_LIT) {
		uint16_t again[2];
		int m = encode(d.op, d.rd, d.rn, d.rm, d.imm, d.list, d.cond, again);
		ok = m == n && again[0] == hw[0] && (n < 2 || again[1] == hw[1]);
	}
	if (!ok) {
		fprintf(stderr, "thumb: %s at 0x%08" PRIx32 ": %s encoded as %04x%s decodes as %s\n", fn->name,
			pc, cm_op_name(op), hw[0], n > 1 ? " ..." : "", cm_op_name(d.op));
		assert(!"thumb: an encoding does not decode to the instruction meant");
	}
}

/* Where the bytes of run address a are in flash: a itself, or for code in
 * .ramtext its load image (docs/thumb.md §15). */
static uint32_t load_of(const struct thumb_image *img, uint32_t a)
{
	if (img->ramtext_size && a >= img->ramtext_start && a - img->ramtext_start < img->ramtext_size)
		return img->ramtext_load + (a - img->ramtext_start);
	return a;
}

uint32_t thumb_ramtext_exec(const struct thumb_image *img)
{
	return img->ramtext_exec ? img->ramtext_exec : img->ramtext_start;
}

uint32_t thumb_image_off(const struct thumb_image *img, uint32_t a)
{
	if (img->ro_addr && a >= img->ro_addr && a - img->ro_addr < img->size - (img->ro_at - img->base))
		return a - img->ro_addr + (img->ro_at - img->base);
	return a - img->base;
}

uint32_t thumb_image_runs(const struct thumb_image *img, struct thumb_run run[2])
{
	if (!img->ro_addr) {
		run[0] = (struct thumb_run){img->base, img->bytes, img->size};
		return 1;
	}
	uint32_t code = img->ro_at - img->base;
	run[0] = (struct thumb_run){img->base, img->bytes, code};
	run[1] = (struct thumb_run){img->ro_addr, img->bytes + code, img->size - code};
	return run[1].len ? 2 : 1;
}

const uint8_t *thumb_bytes_at(const struct thumb_image *img, uint32_t a)
{
	uint32_t l = a;
	uint32_t x = thumb_ramtext_exec(img);
	if (img->ramtext_size && a >= x && a - x < img->ramtext_size)
		l = img->ramtext_load + (a - x);
	else
		l = load_of(img, a);
	if (img->ro_addr && l >= img->ro_addr && l - img->ro_addr < img->size - (img->ro_at - img->base))
		return img->bytes + thumb_image_off(img, l);
	if (l < img->base || l - img->base >= (img->ro_addr ? img->ro_at - img->base : img->size))
		return NULL;
	return img->bytes + (l - img->base);
}

/* ---- layout ------------------------------------------------------------------------ */

struct pool {
	uint32_t before;         /* placed before this MI index (nmi: at the end) */
	uint32_t *lits;
	uint32_t n, cap;
	uint8_t branch;          /* a B over it */
	uint32_t addr;           /* its first word (after the padding) */
	uint32_t start;          /* where it starts (the B or the padding) */
};

struct plan {
	struct pool *pools;
	uint32_t npools, cap;
	uint32_t *lit_pool;      /* per MI: the pool its literal is in (TK_LIT) */
	uint32_t *addr;          /* per MI: address */
};

static void pool_add(arena *a, struct pool *p, uint32_t lit)
{
	for (uint32_t i = 0; i < p->n; i++)
		if (p->lits[i] == lit)
			return;
	if (p->n == p->cap) {
		uint32_t cap = p->cap ? 2 * p->cap : 16;
		uint32_t *n = arena_alloc(a, cap * sizeof *n);
		if (p->n)
			memcpy(n, p->lits, p->n * sizeof *n);
		p->lits = n;
		p->cap = cap;
	}
	p->lits[p->n++] = lit;
}

static struct pool *new_pool(arena *a, struct plan *pl, uint32_t before)
{
	if (pl->npools == pl->cap) {
		uint32_t cap = pl->cap ? 2 * pl->cap : 4;
		struct pool *n = arena_alloc(a, cap * sizeof *n);
		if (pl->npools)
			memcpy(n, pl->pools, pl->npools * sizeof *n);
		pl->pools = n;
		pl->cap = cap;
	}
	struct pool *p = &pl->pools[pl->npools++];
	memset(p, 0, sizeof *p);
	p->before = before;
	return p;
}

/* Lays out one part from address start with its current branch sizes,
 * placing literal pools; returns its end. */
static uint32_t lay_part(arena *a, struct thumb_fn *fn, struct plan *pl, uint32_t start)
{
	pl->npools = 0;
	uint32_t pos = start;
	struct pool *cur = NULL;
	uint32_t first_use = 0;
	unsigned it_cover = 0;    /* instructions an IT block still covers: no island among them */
	for (uint32_t i = 0; i <= fn->nmi; i++) {
		struct thumb_mi *m = i < fn->nmi ? &fn->mi[i] : NULL;
		uint32_t sz = m ? mi_size(m) : 0;
		int covered = it_cover > 0 && m && m->kind == TK_OP;
		if (covered)
			it_cover--;
		if (m && m->kind == TK_OP && m->op == CM_IT) {
			unsigned mk = (unsigned)m->imm;
			it_cover = mk & 1 ? 4 : mk & 2 ? 3 : mk & 4 ? 2 : 1;
		}
		if (cur && m && !covered) {
			/* the pool, if placed after this instruction, must still be in
			 * reach of the first load that uses it */
			uint32_t after = pos + sz + 2 + 2 + 4 * (cur->n + 1);
			if (after - (first_use & ~3u) > POOL_REACH - POOL_MARGIN) {
				int br = !(i > 0 && barrier(&fn->mi[i - 1]));
				cur->before = i;
				cur->branch = (uint8_t)br;
				cur->start = pos;
				pos += br ? 2 : 0;
				pos = align_up(pos, 4);
				cur->addr = pos;
				pos += 4 * cur->n;
				cur = NULL;
			}
		}
		if (!m)
			break;
		m->addr = pos;
		pl->addr[i] = pos;
		if (m->kind == TK_LIT) {
			if (!cur) {
				cur = new_pool(a, pl, fn->nmi);
				first_use = pos;
			}
			pool_add(a, cur, m->target);
			pl->lit_pool[i] = pl->npools - 1;
		}
		if (m->kind == TK_WORD && (pos & 3))
			pos = align_up(pos, 4), m->addr = pl->addr[i] = pos;
		pos += sz;
	}
	if (cur) {
		cur->before = fn->nmi;
		cur->branch = 0;
		cur->start = pos;
		pos = align_up(pos, 4);
		cur->addr = pos;
		pos += 4 * cur->n;
	}
	return pos;
}

/* The address of label l of fn. */
static uint32_t label_addr(const struct thumb_fn *fn, const struct plan *pl, uint32_t l)
{
	uint32_t i = fn->label_at[l];
	return i < fn->nmi ? pl->addr[i] : fn->addr + fn->size;
}

static uint32_t sym_addr(struct thumb *T, uint32_t s)
{
	const struct thumb_sym *y = &T->syms[s];
	struct thumb_image *img = T->img;
	switch (y->kind) {
	case TS_FN: return img->fns[y->idx].addr;
	case TS_STATIC: return img->statics[y->idx].addr;
	case TS_DATALOAD: return img->data_load;
	case TS_RAMLOAD: return img->ramtext_load;
	case TS_RAMEND: return img->ramtext_start + img->ramtext_size;
	case TS_CSYM: {   /* a function of the linked C objects (docs/thumb.md §17) */
		uint32_t v = 0;
		const struct ir_func *f = y->idx < T->ir->nfuncs ? T->ir->funcs[y->idx] : NULL;
		if (img->clink && f && f->decl)
			link_symbol(img->clink, f->decl->name, &v);
		return v;
	}
	case TS_GUARD: return T->guard_word[y->idx];
	case TS_HOOK: return img->fns[y->idx].addr | 1u;   /* a library's gyr_trap (§18) */
	default: return y->idx;
	}
}

/* link_finish's lookup (docs/link.md §7): the address of the #[c_callback]
 * fn named name, the Thumb bit apart. */
static int c_callback_addr(void *ctx, const char *name, uint32_t *addr, int *thumb)
{
	const struct thumb_image *img = ctx;
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct ir_func *f = img->fns[i].ir;
		if (f && (f->flags & IRF_CCALLBACK) && f->decl && !strcmp(f->decl->name, name)) {
			*addr = img->fns[i].addr;
			*thumb = 1;
			return 0;
		}
	}
	return -1;
}

int thumb_link(struct thumb *T)
{
	struct thumb_image *img = T->img;
	arena tmp = {0};
	uint32_t nf = img->nfns;
	struct plan *plans = arena_alloc(&tmp, nf * sizeof *plans);
	memset(plans, 0, nf * sizeof *plans);
	for (uint32_t i = 0; i < nf; i++) {
		struct thumb_fn *fn = &img->fns[i];
		fn->label_at = arena_alloc(T->a, (fn->nlabels + 1) * sizeof *fn->label_at);
		for (uint32_t l = 0; l <= fn->nlabels; l++)
			fn->label_at[l] = fn->nmi;
		for (uint32_t k = 0; k < fn->nmi; k++)
			if (fn->mi[k].kind == TK_LABEL)
				fn->label_at[fn->mi[k].target] = k;
		plans[i].addr = arena_alloc(&tmp, (fn->nmi + 1) * sizeof *plans[i].addr);
		plans[i].lit_pool = arena_alloc(&tmp, (fn->nmi + 1) * sizeof *plans[i].lit_pool);
	}
	/* Iterate: lay out, relax the branches that do not reach, until stable. */
	uint32_t end = 0;
	for (int round = 0;; round++) {
		uint32_t pos = img->base, rpos = img->ramtext_start;
		for (uint32_t i = 0; i < nf; i++) {
			struct thumb_fn *fn = &img->fns[i];
			if (fn->ram) {   /* .ramtext, after .bss (docs/thumb.md §15) */
				fn->addr = rpos;
				rpos = lay_part(&tmp, fn, &plans[i], rpos);
				fn->size = rpos - fn->addr;
				continue;
			}
			if (fn->kind == THF_VECTORS || fn->kind == THF_RUNTIME || fn->kind == THF_HELPER ||
			    fn->kind == THF_INIT || fn->kind == THF_CORE)
				pos = align_up(pos, fn->kind == THF_VECTORS ? 4 : 2);
			fn->addr = pos;
			pos = lay_part(&tmp, fn, &plans[i], pos);
			fn->size = pos - fn->addr;
		}
		end = pos;
		img->ramtext_size = align_up(rpos - img->ramtext_start, T->guard ? T->guard : 4);
		int grew = 0;
		for (uint32_t i = 0; i < nf; i++) {
			struct thumb_fn *fn = &img->fns[i];
			for (uint32_t k = 0; k < fn->nmi; k++) {
				struct thumb_mi *m = &fn->mi[k];
				if (m->kind != TK_B)
					continue;
				/* a jump between flash and SRAM is far code of its own (§15) */
				assert(m->target != UINT32_MAX || T->syms[m->imm].kind != TS_FN ||
				       img->fns[T->syms[m->imm].idx].ram == fn->ram);
				uint32_t to = m->target == UINT32_MAX ? sym_addr(T, (uint32_t)m->imm)
					: label_addr(fn, &plans[i], m->target);
				int64_t d;
				if (m->cond == C_AL || m->far == 0)
					d = (int64_t)to - (int64_t)(m->addr + 4);
				else
					d = (int64_t)to - (int64_t)(m->addr + 2 + 4);
				int need;
				if (m->flags & TB_CB) {
					/* CBZ reaches 0..126 bytes ahead; else cmp and B<c>[.W] */
					int64_t d0 = (int64_t)to - (int64_t)(m->addr + 4);
					d = (int64_t)to - (int64_t)(m->addr + 2 + 4);
					need = m->far == 0 && d0 >= 0 && d0 <= 126 ? 0
						: d >= -256 && d <= 254 && m->far <= 1 ? 1 : 3;
				} else if (T->v8m) {
					/* ARMv8-M Main: the short form, else B.W or B<c>.W */
					int64_t lim = m->cond == C_AL ? 2048 : 256;
					if (m->far == 3)
						d = (int64_t)to - (int64_t)(m->addr + 4);
					need = d >= -lim && d <= lim - 2 ? 0 : 3;
				} else if (m->cond == C_AL)
					need = d >= -2048 && d <= 2046 ? 0 : 2;
				else if (d >= -256 && d <= 254 && m->far == 0)
					need = 0;
				else if (d >= -2048 && d <= 2046)
					need = 1;
				else
					need = 2;
				if (need > m->far) {
					m->far = (uint8_t)need;
					grew = 1;
				}
			}
		}
		if (!grew)
			break;
		if (round > 64) {
			error_plain("thumb: the branches of the image do not settle");
			T->errors++;
			arena_free(&tmp);
			return -1;
		}
	}
	/* far branches by BL need lr saved */
	for (uint32_t i = 0; i < nf; i++) {
		struct thumb_fn *fn = &img->fns[i];
		for (uint32_t k = 0; k < fn->nmi; k++) {
			const struct thumb_mi *m = &fn->mi[k];
			if (m->kind == TK_B && m->far == 2 && fn->kind == THF_FUNC && !fn->saves_lr &&
			    !(fn->ir && fn->ir->ret && fn->ir->ret->kind == TY_NEVER)) {
				error_plain("thumb: fn %s branches farther than 2 KB without saving lr", fn->name);
				T->errors++;
			}
		}
	}
	img->code_end = end;
	/* the guards' words, now that the code in SRAM has its size */
	if (T->guard && thumb_guard_table(T)) {
		T->errors++;
		arena_free(&tmp);
		return -1;
	}
	/* Flash data: the .data image, then each flash static, word-aligned
	 * (a library has no .data image: the C program's startup copies its
	 * .data section, docs/thumb.md §18). */
	uint32_t pos = align_up(end, 4);
	img->data_load = pos;
	if (!img->lib)
		pos += img->data_size;
	/* .ramtext's bytes right after the .data image, so one pointer walks
	 * both in the startup (docs/thumb.md §15) */
	img->ramtext_load = pos;
	pos += img->ramtext_size;
	for (uint32_t i = 0; i < nf; i++)
		img->fns[i].load = img->fns[i].ram ? img->ramtext_load + (img->fns[i].addr - img->ramtext_start)
			: img->fns[i].addr;
	for (uint32_t i = 0; i < nf && img->ramtext_size; i++)   /* the startup's copy: its count */
		if (img->fns[i].kind == THF_INIT && T->ram_loop < img->fns[i].nmi &&
		    img->fns[i].mi[T->ram_loop].kind == TK_LOOP)
			img->fns[i].mi[T->ram_loop].trips = img->ramtext_size / 4;
	if (img->ramtext_start + img->ramtext_size > img->stack_top) {
		error_plain("the statics (%u bytes) and the code in SRAM (.ramtext, %u bytes) do not fit the "
			    "SRAM below the stack top 0x%08x", img->data_size + img->bss_size, img->ramtext_size,
			    img->stack_top);
		T->errors++;
		arena_free(&tmp);
		return -1;
	}
	img->ro_start = img->ro_end = 0;
	for (uint32_t i = 0; i < img->nstatics; i++) {
		struct thumb_static *s = &img->statics[i];
		if (s->space != IRS_FLASH)
			continue;
		pos = align_up(pos, 4);
		if (!img->ro_start)
			img->ro_start = pos;
		s->addr = pos;
		pos += s->size;
		img->ro_end = pos;
	}
	/* the linked C objects' code and constants after the flash statics,
	 * then their relocations, now that every address is known
	 * (docs/thumb.md §17, docs/link.md §7) */
	if (img->clink) {
		uint32_t base[LINK__NREGIONS];
		uint32_t al = link_align(img->clink, LINK_FLASH);
		pos = align_up(pos, al > 4 ? al : 4);
		img->c_base[LINK_FLASH] = pos;
		img->c_size[LINK_FLASH] = link_size(img->clink, LINK_FLASH);
		pos += img->c_size[LINK_FLASH];
		for (int r = 0; r < LINK__NREGIONS; r++)
			base[r] = img->c_base[r];
		if (link_finish(img->clink, base, c_callback_addr, img) != 0) {
			T->errors++;
			arena_free(&tmp);
			return -1;
		}
	}
	img->size = pos - img->base;
	const struct manifest *m = T->m;
	if (pos > m->flash.start + m->flash.size) {
		error_plain("the program needs %u bytes of flash from 0x%08x, more than the %u bytes of %s's "
			    "flash", img->size, img->base, m->flash.size, m->name);
		T->errors++;
		arena_free(&tmp);
		return -1;
	}
	img->bytes = arena_alloc(T->a, img->size + 4);
	memset(img->bytes, 0, img->size + 4);
	/* Encode. */
	for (uint32_t i = 0; i < nf && !T->errors; i++) {
		struct thumb_fn *fn = &img->fns[i];
		struct plan *pl = &plans[i];
		uint32_t np = 0;
		fn->pools = arena_alloc(T->a, (pl->npools + 1) * sizeof *fn->pools);
		fn->npools = pl->npools;
		for (uint32_t k = 0; k < pl->npools; k++) {
			struct pool *p = &pl->pools[k];
			uint8_t *b = img->bytes + (load_of(img, p->start) - img->base);
			if (p->branch) {
				int32_t off = (int32_t)(p->addr + 4 * p->n) - (int32_t)(p->start + 4);
				put16(b, (uint16_t)(0xE000 | (((uint32_t)off >> 1) & 0x7FF)));
				uint16_t h = (uint16_t)(0xE000 | (((uint32_t)off >> 1) & 0x7FF));
				check(fn, p->start, CM_B, &h, 1);
			}
			for (uint32_t w = 0; w < p->n; w++) {
				const struct thumb_lit *L = &fn->lits[p->lits[w]];
				uint32_t v = L->value + (L->sym != UINT32_MAX ? sym_addr(T, L->sym) : 0);
				put32(img->bytes + (load_of(img, p->addr + 4 * w) - img->base), v);
				if (img->lib && L->sym != UINT32_MAX && T->syms[L->sym].kind != TS_ABS) {
					/* a word a library's linker relocates (docs/export.md §3) */
					if (img->nrelocs == img->caprelocs) {
						uint32_t cap = img->caprelocs ? 2 * img->caprelocs : 64;
						struct thumb_reloc *r = arena_alloc(T->a, cap * sizeof *r);
						if (img->nrelocs)
							memcpy(r, img->relocs, img->nrelocs * sizeof *r);
						img->relocs = r;
						img->caprelocs = cap;
					}
					img->relocs[img->nrelocs++] = (struct thumb_reloc){p->addr + 4 * w,
											   L->sym, L->value};
				}
			}
			fn->pools[k].start = p->start + (p->branch ? 2 : 0);
			fn->pools[k].end = p->addr + 4 * p->n;
		}
		(void)np;
		for (uint32_t k = 0; k < fn->nmi; k++) {
			struct thumb_mi *x = &fn->mi[k];
			uint8_t *b = img->bytes + (load_of(img, x->addr) - img->base);
			uint16_t hw[3];
			int n;
			x->size = (uint8_t)mi_size(x);
			switch (x->kind) {
			case TK_OP:
				if (is_t2(x->op)) {
					struct cm_insn ti;
					mi_insn(x, &ti);
					n = encode_t2(&ti, hw);
				} else {
					n = encode(x->op, x->rd, x->rn, x->rm, x->imm, x->list, x->cond, hw);
				}
				if (!n) {
					fprintf(stderr, "thumb: %s: %s does not encode (r%d r%d r%d #%d)\n", fn->name,
						cm_op_name(x->op), x->rd, x->rn, x->rm, x->imm);
					assert(!"thumb: an instruction with fields its encoding cannot hold");
				}
				check(fn, x->addr, x->op, hw, n);
				for (int h = 0; h < n; h++)
					put16(b + 2 * h, hw[h]);
				break;
			case TK_LIT: {
				const struct pool *p = &pl->pools[pl->lit_pool[k]];
				uint32_t w = 0;
				while (w < p->n && p->lits[w] != x->target)
					w++;
				uint32_t target = p->addr + 4 * w, base = (x->addr + 4) & ~3u;
				assert(target >= base && target - base <= POOL_REACH);
				n = encode(CM_LDR_LIT, x->rd, 0, 0, (int32_t)(target - base), 0, 0, hw);
				assert(n == 1);
				check(fn, x->addr, CM_LDR_LIT, hw, 1);
				put16(b, hw[0]);
				break;
			}
			case TK_FARCALL: {   /* blx ip (docs/thumb.md §15) */
				uint16_t h = 0x4780 | R12 << 3;
				check(fn, x->addr, CM_BLX, &h, 1);
				put16(b, h);
				break;
			}
			case TK_BL: {
				uint32_t to = sym_addr(T, x->target);
				assert(to - x->addr + 0x1000000u < 0x2000000u);   /* within a BL's reach */
				enc_bl(x->addr, to, hw);
				check(fn, x->addr, CM_BL, hw, 2);
				put16(b, hw[0]);
				put16(b + 2, hw[1]);
				break;
			}
			case TK_B: {
				uint32_t to = x->target == UINT32_MAX ? sym_addr(T, (uint32_t)x->imm)
					: label_addr(fn, pl, x->target);
				uint32_t at = x->addr;
				if ((x->flags & TB_CB) && x->far == 0) {
					uint32_t off = to - (at + 4);
					assert(off <= 126 && !(off & 1));
					uint16_t h = (uint16_t)(0xB100 | (x->cond == C_NE) << 11 | (off >> 6) << 9 |
								((off >> 1) & 31) << 3 | x->rn);
					check(fn, at, x->cond == C_NE ? CM_CBNZ : CM_CBZ, &h, 1);
					put16(b, h);
					break;
				}
				if (x->flags & TB_CB) {   /* cmp rn, #0 */
					uint16_t h = (uint16_t)(0x2800 | x->rn << 8);
					check(fn, at, CM_CMP_I, &h, 1);
					put16(b, h);
					b += 2;
					at += 2;
					if (x->far == 1) {
						int32_t off = (int32_t)to - (int32_t)(at + 4);
						assert(off >= -256 && off <= 254);
						h = (uint16_t)(0xD000 | x->cond << 8 | (((uint32_t)off >> 1) & 0xFF));
						check(fn, at, CM_BCOND, &h, 1);
						put16(b, h);
						break;
					}
				}
				if (x->far == 3) {
					/* B.W, B<c>.W (ARMv8-M Main) */
					struct cm_insn bi;
					memset(&bi, 0, sizeof bi);
					bi.op = x->cond == C_AL ? CM_B_W : CM_BCOND_W;
					bi.cond = x->cond;
					bi.imm = (int32_t)to - (int32_t)(at + 4);
					n = encode_t2(&bi, hw);
					assert(n == 2);
					check(fn, at, bi.op, hw, 2);
					put16(b, hw[0]);
					put16(b + 2, hw[1]);
					break;
				}
				if (x->cond != C_AL && x->far) {
					/* B<!c> over the long form */
					uint16_t h = (uint16_t)(0xD000 | (x->cond ^ 1) << 8 | (x->far == 1 ? 0 : 1));
					check(fn, at, CM_BCOND, &h, 1);
					put16(b, h);
					b += 2;
					at += 2;
				}
				if (x->cond != C_AL && !x->far) {
					int32_t off = (int32_t)to - (int32_t)(at + 4);
					assert(off >= -256 && off <= 254);
					uint16_t h = (uint16_t)(0xD000 | x->cond << 8 | (((uint32_t)off >> 1) & 0xFF));
					check(fn, at, CM_BCOND, &h, 1);
					put16(b, h);
				} else if ((x->cond == C_AL && !x->far) || x->far == 1) {
					int32_t off = (int32_t)to - (int32_t)(at + 4);
					assert(off >= -2048 && off <= 2046);
					uint16_t h = (uint16_t)(0xE000 | (((uint32_t)off >> 1) & 0x7FF));
					check(fn, at, CM_B, &h, 1);
					put16(b, h);
				} else {
					enc_bl(at, to, hw);
					check(fn, at, CM_BL, hw, 2);
					put16(b, hw[0]);
					put16(b + 2, hw[1]);
				}
				break;
			}
			case TK_WORD: {
				uint32_t v = x->target == UINT32_MAX ? (uint32_t)x->imm
					: sym_addr(T, x->target) + (x->rd ? 1u : 0u);
				put32(b, v);
				break;
			}
			default:
				break;
			}
		}
	}
	/* .data's image and the flash statics, the addresses their references
	 * refer to written first */
	if (thumb_patch_refs(T) != 0) {
		arena_free(&tmp);
		return -1;
	}
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct thumb_static *s = &img->statics[i];
		if (!s->init)
			continue;
		if (img->lib && s->space != IRS_FLASH)
			continue;   /* in the object's .data (docs/export.md §3) */
		uint32_t at = s->space == IRS_FLASH ? s->addr : img->data_load + (s->addr - img->data_start);
		memcpy(img->bytes + (at - img->base), s->init, s->size);
	}
	/* the C objects' bytes: their code, their .data's image */
	if (img->clink && img->c_size[LINK_FLASH])
		memcpy(img->bytes + (img->c_base[LINK_FLASH] - img->base),
		       link_bytes(img->clink, LINK_FLASH), img->c_size[LINK_FLASH]);
	if (img->clink && img->c_size[LINK_DATA])
		memcpy(img->bytes + (img->data_load + (img->c_base[LINK_DATA] - img->data_start) - img->base),
		       link_bytes(img->clink, LINK_DATA), img->c_size[LINK_DATA]);
	/* Records: calls, blocks, loops. */
	for (uint32_t i = 0; i < nf && !T->errors; i++) {
		struct thumb_fn *fn = &img->fns[i];
		/* a runtime part's or helper's frame: what its pushes put on the
		 * stack (each pushes once, at its entry) */
		if (fn->kind == THF_HELPER || fn->kind == THF_RUNTIME) {
			fn->pushed = 0;
			for (uint32_t k = 0; k < fn->nmi; k++)
				if (fn->mi[k].kind == TK_OP &&
				    (fn->mi[k].op == CM_PUSH || (fn->mi[k].op == CM_STM_W && fn->mi[k].rn == RSP)))
					fn->pushed += 4u * (uint32_t)__builtin_popcount(fn->mi[k].list);
		}
		uint32_t nc = 0, nb = 0, nl = 0;
		for (uint32_t k = 0; k < fn->nmi; k++) {
			const struct thumb_mi *x = &fn->mi[k];
			nc += x->kind == TK_BL || x->kind == TK_FARCALL;
			nb += x->kind == TK_BLOCK;
			nl += x->kind == TK_LOOP;
		}
		fn->calls = arena_alloc(T->a, (nc + 1) * sizeof *fn->calls);
		uint32_t nu = 0;
		for (uint32_t k = 0; k < fn->nmi; k++)
			nu += fn->mi[k].unal;
		fn->unal = arena_alloc(T->a, (nu + 1) * sizeof *fn->unal);
		fn->nunal = 0;
		fn->blocks = arena_alloc(T->a, (nb + 1) * sizeof *fn->blocks);
		struct thumb_loop *loops = arena_alloc(T->a, (fn->nloops + nl + 1) * sizeof *loops);
		/* IR loops: block numbers into addresses */
		uint32_t *bstart = arena_alloc(&tmp, (fn->ir ? fn->ir->nblocks + 1 : 1) * sizeof *bstart);
		uint32_t *bend = arena_alloc(&tmp, (fn->ir ? fn->ir->nblocks + 1 : 1) * sizeof *bend);
		for (uint32_t k = 0; k < fn->nmi; k++) {
			const struct thumb_mi *x = &fn->mi[k];
			if (x->kind == TK_BL || x->kind == TK_FARCALL) {
				const struct thumb_sym *y = &T->syms[x->target];
				uint32_t callee = y->kind == TS_FN ? y->idx : UINT32_MAX;
				uint32_t args = 0;
				const struct thumb_fn *cf = callee != UINT32_MAX ? &img->fns[callee] : NULL;
				if (cf && cf->ir)
					args = T->abi[cf->ir->mark].stack;
				fn->calls[fn->ncalls++] = (struct thumb_call){x->addr, callee, args};
			}
			if (x->unal)
				fn->unal[fn->nunal++] = x->addr;
			if (x->kind == TK_BLOCK) {
				fn->blocks[fn->nblocks].ir = x->target;
				fn->blocks[fn->nblocks].start = x->addr;
				if (fn->nblocks)
					fn->blocks[fn->nblocks - 1].end = x->addr;
				fn->nblocks++;
			}
		}
		if (fn->nblocks) {
			/* the last block ends where the code ends (before the end pool) */
			uint32_t ce = fn->addr + fn->size;
			if (fn->npools && fn->pools[fn->npools - 1].end == ce)
				ce = plans[i].pools[plans[i].npools - 1].start;
			fn->blocks[fn->nblocks - 1].end = ce;
		}
		for (uint32_t k = 0; k < fn->nblocks; k++) {
			bstart[fn->blocks[k].ir] = fn->blocks[k].start;
			bend[fn->blocks[k].ir] = fn->blocks[k].end;
		}
		uint32_t n = 0;
		for (uint32_t k = 0; k < fn->nloops; k++) {
			loops[n] = fn->loops[k];
			loops[n].start = bstart[fn->loops[k].start];
			loops[n].end = bend[fn->loops[k].end];
			n++;
		}
		for (uint32_t k = 0; k < fn->nmi; k++) {
			const struct thumb_mi *x = &fn->mi[k];
			if (x->kind != TK_LOOP)
				continue;
			loops[n].start = label_addr(fn, &plans[i], x->target);
			loops[n].end = x->addr;
			loops[n].ir_head = UINT32_MAX;
			loops[n].trips = x->trips;
			loops[n].bound = x->bound;
			n++;
		}
		fn->loops = loops;
		fn->nloops = n;
	}
	/* The write hook's side table (docs/thumb.md §9): below main's stack
	 * while main's own code runs. */
	img->regions = arena_alloc(T->a, (16 + IR_MAX_DS) * sizeof *img->regions);
	img->nregions = 0;
	if (!T->errors) {
		const struct thumb_fn *mf = &img->fns[T->main_fn];
		uint32_t sp = img->stack_top - mf->pushed - mf->locals;
		/* what an interrupt stacks below it: the basic frame and its
		 * realignment, the extended one (104 + 4) in an image with FP */
		uint32_t frame = T->uses_fp ? 112 : 40;
		uint32_t lo = img->ramtext_start + img->ramtext_size, hi = sp > frame ? sp - frame : 0;
		uint32_t code = mf->addr;
		for (uint32_t k = 0; k < mf->nmi; k++)
			if (mf->mi[k].kind == TK_BLOCK) {
				code = mf->mi[k].addr;
				break;
			}
		if (hi > lo) {
			struct thumb_region *r = &img->regions[img->nregions++];
			memset(r, 0, sizeof *r);
			r->pc_lo = code;
			r->pc_hi = mf->addr + mf->size;
			r->lo = lo;
			r->hi = hi;
			r->name = "below main's stack";
		}
		/* .ramtext is code once the startup has copied it (docs/thumb.md
		 * §15): no store after the startup may reach it, from flash or
		 * from SRAM. */
		uint32_t after = img->code_end;
		for (uint32_t i = 0; i < img->nfns; i++)
			if (img->fns[i].kind == THF_INIT)
				after = img->fns[i].addr + img->fns[i].size;
		for (int k = 0; k < 2 && img->ramtext_size; k++) {
			struct thumb_region *r = &img->regions[img->nregions++];
			memset(r, 0, sizeof *r);
			r->pc_lo = k ? img->ramtext_start : after;
			r->pc_hi = k ? img->ramtext_start + img->ramtext_size : img->code_end;
			r->lo = img->ramtext_start;
			r->hi = img->ramtext_start + img->ramtext_size;
			r->name = ".ramtext (code in SRAM)";
		}
		/* Each data stack above its top, after the startup (docs/stacks.md §7). */
		const struct ir_program *ir = T->ir;
		uint32_t from = img->code_end;
		for (uint32_t i = 0; i < img->nfns; i++)
			if (!strcmp(img->fns[i].name, "__reset"))
				from = img->fns[i].addr + img->fns[i].size;
		for (uint32_t k = 0; ir->ds_region && k < ir->nds && k < IR_MAX_DS; k++) {
			const struct ir_static *top = ir->ds_top[k];
			uint32_t ri = ir->ds_region->id < T->nids ? T->static_of_id[ir->ds_region->id]
				: UINT32_MAX;
			uint32_t ti = top && top->id < T->nids ? T->static_of_id[top->id] : UINT32_MAX;
			if (ri == UINT32_MAX || ti == UINT32_MAX || from >= img->code_end)
				continue;
			struct thumb_region *r = &img->regions[img->nregions++];
			memset(r, 0, sizeof *r);
			uint32_t base = img->statics[ri].addr;
			char *name = arena_alloc(T->a, 32);
			snprintf(name, 32, "data stack %u above its top", k);
			r->pc_lo = from;
			r->pc_hi = img->code_end;
			r->lo = base + ir->ds_base[k];
			r->hi = base + ir->ds_base[k] + ir->ds_share[k];
			r->name = name;
			r->tail = 1;
			r->len_bytes = 2;
			r->len_addr = img->statics[ti].addr;
			r->elem0 = base;
			r->esize = 1;
		}
		/* Core blocks (docs/cores.md §8): each core's stack, while another
		 * core's own code runs (its program's functions; the runtime and
		 * the helpers, which both call, are no one's) */
		uint32_t clo[4], chi[4], top[4], floor[4];
		int cores = 0;
		for (int k = 0; k < 4; k++) {
			clo[k] = UINT32_MAX;
			chi[k] = 0;
			top[k] = k ? (img->core_part[k] ? img->core_top[k] : 0) : img->stack_top;
			cores |= k && img->core_part[k];
		}
		for (uint32_t i = 0; cores && i < img->nfns; i++) {
			const struct thumb_fn *f = &img->fns[i];
			int k = f->ir && f->ir->core < 4 && !(f->ir->flags & IRF_SHARED) ? f->ir->core : -1;   /* entry parts store nothing; a shared function is no one's */
			if (k < 0 || f->ram || !f->size)
				continue;
			if (f->addr < clo[k])
				clo[k] = f->addr;
			if (f->addr + f->size > chi[k])
				chi[k] = f->addr + f->size;
		}
		for (int k = 0; cores && k < 4; k++) {
			floor[k] = img->ramtext_start + img->ramtext_size;
			for (int j = 0; j < 4; j++)
				if (top[j] && top[j] < top[k] && top[j] > floor[k])
					floor[k] = top[j];
		}
		static const char *const stack_names[4] = {"core 0's stack", "core 1's stack",
							   "core 2's stack", "core 3's stack"};
		for (int k = 0; cores && k < 4; k++)
			for (int j = 0; top[k] && j < 4; j++) {
				if (j == k || !top[j] || clo[j] >= chi[j])
					continue;
				struct thumb_region *r = &img->regions[img->nregions++];
				memset(r, 0, sizeof *r);
				r->pc_lo = clo[j];
				r->pc_hi = chi[j];
				r->lo = floor[k];
				r->hi = top[k];
				r->name = stack_names[k];
			}
	}
	arena_free(&tmp);
	return T->errors ? -1 : 0;
}

/* ---- writers ------------------------------------------------------------------------------ */

uint32_t thumb_flash_start(const struct thumb_image *img)
{
	return img->boot2_size ? img->boot2_at : img->base;
}

uint32_t thumb_flash_size(const struct thumb_image *img)
{
	return img->base - thumb_flash_start(img) + img->size;
}

uint8_t thumb_flash_byte(const struct thumb_image *img, uint32_t k)
{
	uint32_t pre = img->base - thumb_flash_start(img);
	if (k >= pre)
		return img->bytes[k - pre];
	return k < img->boot2_size ? img->boot2[k] : 0xFF;   /* erased up to the vector table */
}

/* Intel HEX records of n bytes at addr (type 04 when the upper half of
 * the address changes). */
static void hex_records(const uint8_t *b, uint32_t addr, uint32_t size, uint32_t *upper, FILE *out)
{
	for (uint32_t o = 0, n; o < size; o += n) {
		uint32_t a = addr + o;
		if ((a >> 16) != *upper) {
			*upper = a >> 16;
			unsigned s = 2 + 4 + (*upper >> 8) + (*upper & 0xFF);
			fprintf(out, ":02000004%04X%02X\n", *upper, (0x100 - (s & 0xFF)) & 0xFF);
		}
		n = size - o < 16 ? size - o : 16;
		if (((a & 0xFFFF) + n) > 0x10000)
			n = 0x10000 - (a & 0xFFFF);
		unsigned sum = n + ((a >> 8) & 0xFF) + (a & 0xFF);
		fprintf(out, ":%02X%04X00", n, a & 0xFFFF);
		for (uint32_t i = 0; i < n; i++) {
			fprintf(out, "%02X", b[o + i]);
			sum += b[o + i];
		}
		fprintf(out, "%02X\n", (0x100 - (sum & 0xFF)) & 0xFF);
	}
}

void thumb_write_hex(const struct thumb_image *img, FILE *out)
{
	uint32_t upper = UINT32_MAX;
	if (img->boot2_size)
		hex_records(img->boot2, img->boot2_at, img->boot2_size, &upper, out);
	struct thumb_run run[2];
	for (uint32_t k = 0, n = thumb_image_runs(img, run); k < n; k++)
		hex_records(run[k].bytes, run[k].addr, run[k].len, &upper, out);
	fprintf(out, ":00000001FF\n");
}

void thumb_write_bin(const struct thumb_image *img, FILE *out)
{
	uint32_t pre = img->base - thumb_flash_start(img);
	for (uint32_t k = 0; k < pre; k++)
		fputc(thumb_flash_byte(img, k), out);
	fwrite(img->bytes, 1, img->size, out);
}

/* The flash from its start as UF2 blocks of the part's family (docs/
 * flash.md §9.1): 256 bytes each, the last padded with zeros. */
void thumb_write_uf2(const struct thumb_image *img, FILE *out)
{
	arena a = {0};
	uint32_t n = thumb_flash_size(img);
	uint8_t *flash = arena_alloc(&a, n);
	for (uint32_t k = 0; k < n; k++)
		flash[k] = thumb_flash_byte(img, k);
	uint8_t *blocks = arena_alloc(&a, (size_t)uf2_count(n) * UF2_BLOCK);
	uf2_encode(blocks, thumb_flash_start(img), flash, n, img->m->uf2.family);
	fwrite(blocks, 1, (size_t)uf2_count(n) * UF2_BLOCK, out);
	arena_free(&a);
}

void thumb_write_regions(const struct thumb_image *img, FILE *out)
{
	fprintf(out, "# the write hook's side table (docs/targets.md)\nversion 1\n");
	for (uint32_t i = 0; i < img->nregions; i++) {
		const struct thumb_region *r = &img->regions[i];
		if (r->tail)
			fprintf(out, "tail 0x%08" PRIx32 " 0x%08" PRIx32 " 0x%08" PRIx32 " %u 0x%08" PRIx32
				" %" PRIu32 " 0x%08" PRIx32 " %s\n", r->pc_lo, r->pc_hi, r->len_addr,
				(unsigned)r->len_bytes, r->elem0, r->esize, r->hi, r->name);
		else
			fprintf(out, "region 0x%08" PRIx32 " 0x%08" PRIx32 " 0x%08" PRIx32 " 0x%08" PRIx32
				" %s\n", r->pc_lo, r->pc_hi, r->lo, r->hi, r->name);
	}
}

/* The bytes the listing prints: the image's, or the second-stage
 * loader's (each with its address). */
struct bytes_at {
	const uint8_t *b;
	uint32_t base;
};

static void print_words(struct bytes_at m, uint32_t a, uint32_t end, FILE *out)
{
	if (a & 2) {
		uint32_t o = a - m.base;
		fprintf(out, "%8" PRIx32 ":\t%04x      \t.short\t0x%04x\n", a,
			m.b[o] | m.b[o + 1] << 8, m.b[o] | m.b[o + 1] << 8);
		a += 2;
	}
	for (; a + 4 <= end; a += 4) {
		uint32_t o = a - m.base;
		uint32_t v = (uint32_t)m.b[o] | (uint32_t)m.b[o + 1] << 8 |
			     (uint32_t)m.b[o + 2] << 16 | (uint32_t)m.b[o + 3] << 24;
		fprintf(out, "%8" PRIx32 ":\t%08" PRIx32 " \t.word\t0x%08" PRIx32 "\n", a, v, v);
	}
}

static void print_bytes(const struct thumb_image *img, uint32_t addr, uint32_t n, FILE *out)
{
	for (uint32_t i = 0; i < n; i += 8) {
		fprintf(out, "%8" PRIx32 ":\t.byte\t", addr + i);
		for (uint32_t k = i; k < n && k < i + 8; k++)
			fprintf(out, "%s0x%02x", k > i ? ", " : "", img->bytes[thumb_image_off(img, addr) + k]);
		fputc('\n', out);
	}
}

/* it: the IT block the listing is in (objdump's text for ARMv8-M Main),
 * NULL for ARMv6-M code. */
static void print_insn(struct bytes_at m, uint32_t a, uint32_t *len, FILE *out, uint8_t *it)
{
	uint32_t o = a - m.base;
	uint16_t hw1 = (uint16_t)(m.b[o] | m.b[o + 1] << 8), hw2 = 0;
	int two = cm_is32(hw1);
	if (two)
		hw2 = (uint16_t)(m.b[o + 2] | m.b[o + 3] << 8);
	struct cm_insn i;
	struct cm_text t;
	cm_decode(hw1, hw2, &i);
	if (it) {
		int itc = cm_it_text_cond(*it);
		cm_text_it(&i, a, itc, &t);
		if (itc >= 0)
			cm_it_advance(it);
		if (i.op == CM_IT)
			cm_it_start(it, &i);
	} else {
		cm_text(&i, a, &t);
	}
	if (two)
		fprintf(out, "%8" PRIx32 ":\t%04x %04x \t", a, hw1, hw2);
	else
		fprintf(out, "%8" PRIx32 ":\t%04x      \t", a, hw1);
	fputs(t.mnem, out);
	if (t.ops[0] || t.tab || t.comment[0])
		fprintf(out, "\t%s", t.ops);
	if (t.comment[0])
		fprintf(out, "\t%s", t.comment);
	fputc('\n', out);
	*len = two ? 4 : 2;
}

/* The second-stage loader (docs/thumb.md §2): its instructions, then its
 * data (pool, padding, CRC) as words, then the gap to the vector table. */
static void print_boot2(const struct thumb_image *img, FILE *out)
{
	struct bytes_at m = {img->boot2, img->boot2_at};
	uint32_t end = img->boot2_at + img->boot2_size;
	fprintf(out, "%08" PRIx32 " <__boot2>:\n; second-stage loader %s: %u bytes, %u of code, run at "
		"0x%08x\n", img->boot2_at, img->boot2_name, img->boot2_size, img->boot2_code,
		img->m->boot2.load);
	uint32_t a = img->boot2_at, len;
	for (; a < img->boot2_at + img->boot2_code; a += len)
		print_insn(m, a, &len, out, NULL);
	if (a & 2) {
		print_words(m, a, a + 2, out);
		a += 2;
	}
	while (a < end) {   /* the pool and the CRC as words, a run of zero words as one .fill */
		uint32_t z = a;
		while (z + 4 <= end && !(m.b[z - m.base] | m.b[z - m.base + 1] | m.b[z - m.base + 2] |
					 m.b[z - m.base + 3]))
			z += 4;
		if (z - a >= 8) {
			fprintf(out, "%8" PRIx32 ":\t.fill\t%u, 1, 0x00\n", a, z - a);
			a = z;
			continue;
		}
		print_words(m, a, a + 4, out);
		a += 4;
	}
	if (end < img->base)
		fprintf(out, "%8" PRIx32 ":\t.fill\t%u, 1, 0xff\n", end, img->base - end);
	fputc('\n', out);
}

void thumb_print_asm(const struct thumb_image *img, FILE *out)
{
	if (img->boot2_size)
		print_boot2(img, out);
	/* the parts in flash, then those in .ramtext (docs/thumb.md §15) */
	for (uint32_t j = 0; j < 2 * img->nfns; j++) {
		uint32_t i = j % img->nfns;
		const struct thumb_fn *fn = &img->fns[i];
		if (j == img->nfns && img->data_size) {   /* flash: .data's image, then .ramtext's */
			fprintf(out, "\n%08" PRIx32 " <.data>:\n", img->data_load);
			print_bytes(img, img->data_load, img->data_size, out);
		}
		if ((j >= img->nfns) != fn->ram)
			continue;
		struct bytes_at ib = {img->bytes + thumb_image_off(img, fn->load), fn->addr};
		if (fn->ram && fn->addr == img->ramtext_start)
			fprintf(out, "\n; .ramtext: %u bytes of code in SRAM at 0x%08x, copied by __reset from "
				"0x%08x\n", img->ramtext_size, img->ramtext_start, img->ramtext_load);
		fprintf(out, "%s%08" PRIx32 " <%s>:\n", i ? "\n" : "", fn->addr, fn->name);
		if (fn->kind == THF_FUNC || fn->kind == THF_ISR || fn->kind == THF_HELPER)
		{
			char ef[40] = "";
			if (fn->exc_frame)
				snprintf(ef, sizeof ef, ", %u exception frame", fn->exc_frame);
			fprintf(out, "; frame %u: %u pushed, %u locals (%u spilled, %u outgoing)%s\n",
				fn->pushed + fn->locals + fn->exc_frame, fn->pushed, fn->locals, fn->spill,
				fn->outgoing, ef);
		}
		for (uint32_t k = 0; k < fn->nloops; k++) {
			const struct thumb_loop *l = &fn->loops[k];
			fprintf(out, "; loop 0x%08" PRIx32 "..0x%08" PRIx32, l->start, l->end);
			if (l->ir_head != UINT32_MAX)
				fprintf(out, " (bb%" PRIu32 ")", l->ir_head);
			if (l->trips >= 0)
				fprintf(out, ": %s%" PRId64 " trips\n", l->bound ? "at most " : "", l->trips);
			else
				fprintf(out, ": trips unknown\n");
		}
		if (fn->kind == THF_VECTORS) {
			uint32_t table = fn->addr + 4 * img->vec_words;
			print_words(ib, fn->addr, img->imagedef_words ? table : fn->addr + fn->size, out);
			if (img->imagedef_words) {
				fprintf(out, "; IMAGE_DEF: the boot ROM's metadata block, %u words\n",
					img->imagedef_words);
				print_words(ib, table, fn->addr + fn->size, out);
			}
			continue;
		}
		uint32_t nb = 0, np = 0;
		uint8_t it = 0;
		for (uint32_t a = fn->addr; a < fn->addr + fn->size;) {
			while (nb < fn->nblocks && fn->blocks[nb].start == a) {
				fprintf(out, "; bb%" PRIu32 "\n", fn->blocks[nb].ir);
				nb++;
			}
			if (np < fn->npools && a >= fn->pools[np].start) {
				print_words(ib, a, fn->pools[np].end, out);
				a = fn->pools[np].end;
				np++;
				continue;
			}
			uint32_t len;
			if (img->rv)   /* an RV32 image (docs/rv32.md §9) */
				len = rv32_print_insn(ib.b + (a - ib.base), a, out);
			else
				print_insn(ib, a, &len, out, img->v8m ? &it : NULL);
			a += len;
		}
	}
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct thumb_static *s = &img->statics[i];
		if (s->space != IRS_FLASH || !s->size)
			continue;
		fprintf(out, "\n%08" PRIx32 " <@%s>:\n", s->addr, s->name);
		print_bytes(img, s->addr, s->size, out);
	}
}

struct row {
	const char *name;
	uint32_t size, addr;
	const char *space;
};

static int cmp_row(const void *x, const void *y)
{
	const struct row *a = x, *b = y;
	if (a->size != b->size)
		return a->size > b->size ? -1 : 1;
	return strcmp(a->name, b->name);
}

void thumb_print_bar(const struct thumb_image *img, FILE *out)
{
	uint32_t ram = img->data_size + img->bss_size + img->ramtext_size;
	uint32_t avail = img->m->sram.size - img->reserved;
	fprintf(out, "flash %u of %u bytes, ram %u of %u bytes", thumb_flash_size(img), img->m->flash.size,
		ram, avail);
	if (img->reserved)
		fprintf(out, " (+%u reserved)", img->reserved);
	if (img->stack)
		fprintf(out, ", stack %" PRIu64 " bytes from 0x%08x\n", img->stack_bound, img->stack_top);
	else
		fprintf(out, ", stack n/a from 0x%08x\n", img->stack_top);
	/* code in SRAM costs both (docs/thumb.md §15) */
	if (img->ramtext_size)
		fprintf(out, "ramtext %u bytes of code in SRAM at 0x%08x, in both figures: its image in flash "
			"at 0x%08x\n", img->ramtext_size, img->ramtext_start, img->ramtext_load);
	/* With core blocks, one line per core and one for what the image
	 * shares (docs/cores.md §8): each program's functions and the statics
	 * only it uses; the startup, the runtime, the helpers, the vector
	 * table, the second stage and the .data image are the image's, and so
	 * are the statics two programs use. */
	int cores = 0;
	for (int k = 1; k < 4; k++)
		cores |= img->core_part[k] != 0;
	if (!cores) {
		stack_print_cores(img->m, img->core_part, img->core_line, out);   /* the C6's lp (docs/cores.md §11) */
		return;
	}
	uint32_t fl[5] = {0}, rm[5] = {0};
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct thumb_fn *f = &img->fns[i];
		int k = 4;
		if (f->ir && !(f->ir->flags & IRF_SHARED))
			k = f->ir->core < 4 ? f->ir->core : 4;
		for (int c = 1; c < 4; c++)
			if (img->core_part[c] && img->core_part[c] == i)
				k = c;
		fl[k] += f->size;
	}
	fl[4] += thumb_flash_size(img) - fl[0] - fl[1] - fl[2] - fl[3] - fl[4];
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct thumb_static *s = &img->statics[i];
		int k = s->cores == 1 ? 0 : s->cores == 2 ? 1 : s->cores == 4 ? 2 : s->cores == 8 ? 3 : 4;
		if (s->space != IRS_FLASH)
			rm[k] += (s->size + 3) & ~3u;
		else
			fl[k] += s->size, fl[4] -= s->size;
	}
	for (int k = 0; k < 4; k++) {
		if (k && !img->core_part[k])
			continue;
		fprintf(out, "core %d   flash %u bytes, ram %u bytes", k, fl[k], rm[k]);
		if (img->stack)
			fprintf(out, ", stack %" PRIu64 " bytes from 0x%08x\n",
				k ? img->core_bound[k] : img->stack_bound, k ? img->core_top[k] : img->stack_top);
		else
			fprintf(out, ", stack n/a from 0x%08x\n", k ? img->core_top[k] : img->stack_top);
	}
	fprintf(out, "shared   flash %u bytes (startup, runtime, vectors, functions both call), ram %u bytes (statics both use)\n",
		fl[4], rm[4]);
}

/* std.net's RAM as one number plus a per-connection number (docs/net.md
 * §3): the statics of the module net, and those of net.mem, where
 * everything is an array of the connections, divided by their count. The
 * stack's task is named beside them: its state holds the device, whose
 * bytes are the device's. Nothing for a program without the stack. */
static void print_net(const struct thumb_image *img, FILE *out)
{
	uint32_t fixed = 0, per = 0, task = 0, any = 0;
	const char *tname = NULL;
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct thumb_static *s = &img->statics[i];
		size_t nl = strlen(s->name);
		if (s->space == IRS_FLASH)
			continue;
		if (!strncmp(s->name, "net.mem.", 8)) {
			per += s->size;
			any = 1;
		} else if (!strncmp(s->name, "net.run<", 8) && nl > 6 && !strcmp(s->name + nl - 6, ".slots")) {
			task = s->size;
			tname = s->name;
		} else if (!strncmp(s->name, "net.", 4)) {
			fixed += s->size;
			any = 1;
		}
	}
	if (!any)
		return;
	uint32_t n = img->net_connections ? img->net_connections : 1;
	fprintf(out, "net      ram %u bytes: %u + %u connections x %u", fixed + per, fixed, n, per / n);
	if (tname)
		fprintf(out, "; task %.*s %u bytes, its device's included", (int)(strlen(tname) - 6), tname,
			task);
	fprintf(out, "\n");
}

/* std.tls's RAM per connection (docs/tls.md §7): tls.mem's statics, every
 * one an array of the connections, divided by their count. Nothing for a
 * program without std.tls. */
static void print_tls(const struct thumb_image *img, FILE *out)
{
	uint32_t per = 0, any = 0;
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct thumb_static *s = &img->statics[i];
		if (s->space != IRS_FLASH && !strncmp(s->name, "tls.mem.", 8)) {
			per += s->size;
			any = 1;
		}
	}
	if (!any)
		return;
	uint32_t n = img->tls_connections ? img->tls_connections : 1;
	fprintf(out, "tls      ram %u bytes: %u connection%s x %u\n", per, n, n == 1 ? "" : "s", per / n);
}

/* [security] mpu = "guard" (docs/security.md §7): the guards' RAM, the
 * bytes of the parts that program and report them, the regions used. */
static void print_guard(const struct thumb_image *img, FILE *out)
{
	const struct guard_table *t = img->guard;
	if (!t)
		return;
	uint32_t n = 0, bytes = 0, code = 0;
	if (img->guard_pmp) {   /* an RV32 image's PMP (docs/security.md §10) */
		for (uint32_t i = 0; i < t->n; i++)
			if (t->rows[i].kind <= GUARD_DATA) {
				n++;
				bytes += t->rows[i].end - t->rows[i].start;
			}
		for (uint32_t i = 0; i < img->nfns; i++)
			if (!strcmp(img->fns[i].name, "__pmp") || !strcmp(img->fns[i].name, "__guard"))
				code += img->fns[i].size;
		fprintf(out, "guard    ram %u bytes: %u guard%s, the stack's %u; and %u of the handler's save "
			"area; flash %u bytes (__pmp, __guard); %u of %u PMP entries\n", bytes, n, n == 1 ? "" : "s",
			t->rows[0].end - t->rows[0].start, 128u, code, img->guard_pmp->n, img->m->protect.regions);
		return;
	}
	for (uint32_t i = 0; i < t->n; i++)
		if (t->rows[i].kind <= GUARD_DATA) {
			n++;
			bytes += t->rows[i].end - t->rows[i].start;
		}
	for (uint32_t i = 0; i < img->nfns; i++)
		if (!strcmp(img->fns[i].name, "__mpu") || !strcmp(img->fns[i].name, "__guard"))
			code += img->fns[i].size;
	fprintf(out, "guard    ram %u bytes: %u guard%s of %u; flash %u bytes (__mpu, __guard); %u of %u MPU "
		"regions\n", bytes, n, n == 1 ? "" : "s", t->granule, code, img->guard_mpu->n,
		img->m->protect.regions);
}

void thumb_print_size(const struct thumb_image *img, FILE *out)
{
	thumb_print_bar(img, out);
	print_net(img, out);
	print_tls(img, out);
	print_guard(img, out);
	arena a = {0};
	struct row *rows = arena_alloc(&a, (img->nfns + img->nstatics + 3) * sizeof *rows);
	uint32_t n = 0;
	if (img->boot2_size)
		rows[n++] = (struct row){"__boot2", img->base - img->boot2_at, img->boot2_at, NULL};
	for (uint32_t i = 0; i < img->nfns; i++) {
		uint32_t size = img->fns[i].size;
		if (img->fns[i].kind == THF_VECTORS && img->imagedef_words) {
			/* the IMAGE_DEF block after the table, a row of its own */
			size = 4 * img->vec_words;
			rows[n++] = (struct row){"__image_def", 4 * img->imagedef_words, img->fns[i].addr + size, NULL};
			if (!size)
				continue;   /* the block alone (an RV32 image's, after __reset) */
		}
		rows[n++] = (struct row){img->fns[i].name, size, img->fns[i].addr, img->fns[i].ram ? "ram" : NULL};
	}
	qsort(rows, n, sizeof *rows, cmp_row);
	fprintf(out, "   size  addr        function\n");
	for (uint32_t i = 0; i < n; i++)
		fprintf(out, "%7u  0x%08x  %s%s\n", rows[i].size, rows[i].addr, rows[i].name,
			rows[i].space ? " (in SRAM, .ramtext)" : "");
	n = 0;
	if (img->data_size)
		rows[n++] = (struct row){"(.data image)", img->data_size, img->data_load, "flash"};
	if (img->ramtext_size)
		rows[n++] = (struct row){"(.ramtext image)", img->ramtext_size, img->ramtext_load, "flash"};
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct thumb_static *s = &img->statics[i];
		rows[n++] = (struct row){s->name, s->size, s->addr,
					 s->space == IRS_FLASH ? "flash" : s->init ? "ram .data" : "ram .bss"};
	}
	qsort(rows, n, sizeof *rows, cmp_row);
	if (n)
		fprintf(out, "   size  addr        static\n");
	for (uint32_t i = 0; i < n; i++)
		fprintf(out, "%7u  0x%08x  %s%s (%s)\n", rows[i].size, rows[i].addr,
			rows[i].name[0] == '(' ? "" : "@", rows[i].name, rows[i].space);
	arena_free(&a);
}
