/* sim_cm_v8.c: ARMv8-M Main's 32-bit Thumb-2 encodings (the Cortex-M33 of
 * the RP2350): their decoder, the text arm-none-eabi-objdump -m
 * armv8-m.main prints for them, their cycles, and their execution. The
 * specification is docs/sim_cm.md §3.1 and §3.2; the encodings and the
 * pseudocode are the ARMv8-M Architecture Reference Manual's (ARM DDI
 * 0553, chapter C2) and the ARMv7-M manual's (ARM DDI 0403, A5, A7),
 * which agree on every instruction here. The FPU's encodings are
 * sim_cm_fp.c's; BL, MSR, MRS, the barriers and UDF.W are decoded with
 * ARMv6-M's in sim_cm_dec.c. */

#include "sim_cm_impl.h"

#include <assert.h>
#include <inttypes.h>
#include <string.h>

static int32_t sext(uint32_t v, int bits)
{
	uint32_t m = 1u << (bits - 1);
	return (int32_t)((v ^ m) - m);
}

/* SP or PC where the manual's BadReg() makes the form UNPREDICTABLE. */
static int bad(unsigned r)
{
	return r == 13 || r == 15;
}

static int popcount16(unsigned v)
{
	int n = 0;
	for (; v; v &= v - 1)
		n++;
	return n;
}

/* ThumbExpandImm (A5.3.2): the 32-bit value, *rot when it rotated (the
 * carry is then its bit 31), *bad for an encoding with imm8 0 that
 * repeats. */
static uint32_t expand_imm(unsigned imm12, int *rot, int *badimm)
{
	unsigned imm8 = imm12 & 0xFF;
	*rot = 0;
	*badimm = 0;
	if (!(imm12 & 0xC00)) {
		unsigned k = (imm12 >> 8) & 3;
		if (k && !imm8)
			*badimm = 1;
		switch (k) {
		case 0: return imm8;
		case 1: return imm8 << 16 | imm8;
		case 2: return imm8 << 24 | imm8 << 8;
		default: return imm8 * 0x01010101u;
		}
	}
	uint32_t un = 0x80u | (imm12 & 0x7F);
	unsigned n = (imm12 >> 7) & 31;   /* 8..31 */
	*rot = 1;
	return un >> n | un << (32 - n);
}

/* DecodeImmShift (A7.4.2) into i->sh and i->shn. */
static void imm_shift(struct cm_insn *i, unsigned type, unsigned imm5)
{
	i->sh = (uint8_t)type;
	i->shn = (uint8_t)imm5;
	if (type == 1 || type == 2) {
		if (!imm5)
			i->shn = 32;
	} else if (type == 3 && !imm5) {
		i->sh = 4;   /* RRX */
		i->shn = 1;
	}
}

static const uint8_t dp_ops[16] = {
	CM_AND_W, CM_BIC_W, CM_ORR_W, CM_ORN_W, CM_EOR_W, CM_UNDEF, CM_UNDEF, CM_UNDEF,
	CM_ADD_W, CM_UNDEF, CM_ADC_W, CM_SBC_W, CM_UNDEF, CM_SUB_W, CM_RSB_W, CM_UNDEF,
};

/* The data-processing table shared by the modified-immediate and
 * shifted-register forms (A5.3.1, A5.3.11): the compare forms when Rd is
 * the PC with S, MOV and MVN when Rn is the PC. */
static void dp_decode(struct cm_insn *i, unsigned op, unsigned s, unsigned rn, unsigned rd)
{
	i->op = dp_ops[op];
	i->rn = (uint8_t)rn;
	i->rd = (uint8_t)rd;
	if (s)
		i->flags |= CMF_S;
	switch (i->op) {
	case CM_AND_W:
		if (rd == 15 && s)
			i->op = CM_TST_W;
		break;
	case CM_ORR_W:
		if (rn == 15)
			i->op = CM_MOV_W;
		break;
	case CM_ORN_W:
		if (rn == 15)
			i->op = CM_MVN_W;
		break;
	case CM_EOR_W:
		if (rd == 15 && s)
			i->op = CM_TEQ_W;
		break;
	case CM_ADD_W:
		if (rd == 15 && s)
			i->op = CM_CMN_W;
		break;
	case CM_SUB_W:
		if (rd == 15 && s)
			i->op = CM_CMP_W;
		break;
	default:
		break;
	}
	/* the registers the manual allows (SP as the base of ADD/SUB/CMP/CMN,
	 * and as either side of a plain MOV) */
	int sp_ok = i->op == CM_ADD_W || i->op == CM_SUB_W || i->op == CM_CMP_W || i->op == CM_CMN_W;
	switch (i->op) {
	case CM_TST_W: case CM_TEQ_W: case CM_CMP_W: case CM_CMN_W:
		i->unpred = rn == 15 || (rn == 13 && !sp_ok);
		break;
	case CM_MOV_W: case CM_MVN_W:
		i->unpred = rd == 15 || (rd == 13 && (i->op == CM_MVN_W || s));
		break;
	default:
		i->unpred = rd == 15 || rn == 15 || (rd == 13 && !(sp_ok && rn == 13)) ||
			    (rn == 13 && !sp_ok);
		break;
	}
}

void cm_decode_t32(uint16_t hw1, uint16_t hw2, struct cm_insn *i)
{
	unsigned rn = hw1 & 15, rd = (hw2 >> 8) & 15, rt = hw2 >> 12, rm = hw2 & 15;
	i->arch = CM_V7EM;   /* Thumb-2; what ARMv8-M adds is marked where it is decoded */
	i->op = CM_UNDEF;
	if ((hw1 & 0xFE40) == 0xE800) {
		/* load and store multiple (A5.3.5) */
		unsigned op = (hw1 >> 7) & 3, l = (hw1 >> 4) & 1, w = (hw1 >> 5) & 1;
		if (op != 1 && op != 2)
			return;
		i->op = l ? CM_LDM_W : CM_STM_W;
		i->rn = (uint8_t)rn;
		i->list = hw2;
		i->flags = (uint8_t)((op == 2 ? CMF_DB : 0) | (w ? CMF_W : 0));
		int n = popcount16(hw2);
		i->unpred = rn == 15 || n < 2 || (hw2 & 0x2000) || (w && (hw2 & (1u << rn)));
		if (l)
			i->unpred |= (hw2 & 0xC000) == 0xC000;
		else
			i->unpred |= (hw2 & 0x8000) != 0;
		return;
	}
	if ((hw1 & 0xFE40) == 0xE840) {
		/* load/store dual or exclusive, table branch (A5.3.6) */
		unsigned op1 = (hw1 >> 7) & 3, op2 = (hw1 >> 4) & 3, op3 = (hw2 >> 4) & 15;
		if ((op2 & 2) || (op1 & 2)) {
			i->op = hw1 & 0x10 ? CM_LDRD : CM_STRD;
			i->rd = (uint8_t)rt;
			i->ra = (uint8_t)rd;
			i->rn = (uint8_t)rn;
			i->imm = (hw2 & 0xFF) * 4;
			i->flags = (uint8_t)((hw1 & 0x100 ? CMF_P : 0) | (hw1 & 0x80 ? CMF_U : 0) |
					     (hw1 & 0x20 ? CMF_W : 0));
			int wb = (i->flags & CMF_W) != 0;
			if (i->op == CM_LDRD)
				i->unpred = bad(rt) || bad(rd) || rt == rd || (wb && (rn == rt || rn == rd)) ||
					    (rn == 15 && wb);
			else
				i->unpred = bad(rt) || bad(rd) || rn == 15 || (wb && (rn == rt || rn == rd));
			return;
		}
		if (op1 == 0) {
			i->op = op2 ? CM_LDREX : CM_STREX;
			i->rd = (uint8_t)rt;
			i->rn = (uint8_t)rn;
			i->imm = (hw2 & 0xFF) * 4;
			i->width = 4;
			if (i->op == CM_STREX) {
				i->ra = (uint8_t)rd;
				i->unpred = bad(rd) || bad(rt) || rn == 15 || rd == rn || rd == rt;
			} else {
				i->unpred = bad(rt) || rn == 15 || rd != 15;
			}
			return;
		}
		/* op1 1: the byte and halfword exclusives, acquire/release, TBB/TBH */
		i->rn = (uint8_t)rn;
		i->rd = (uint8_t)rt;
		if (op2 == 1 && op3 <= 1) {
			i->op = op3 ? CM_TBH : CM_TBB;
			i->rm = (uint8_t)rm;
			i->unpred = rn == 13 || bad(rm) || (hw2 & 0xFF00) != 0xF000;
			return;
		}
		static const uint8_t width[4] = {1, 2, 4, 0};
		unsigned sz = op3 & 3;
		if (sz == 3 || op3 < 4 || op3 == 6 || op3 == 7 || op3 == 11 || op3 == 15)
			return;
		i->width = width[sz];
		int ex = op3 >= 12 || op3 < 8;   /* 4..5 exclusive, 8..10 acquire, 12..14 both */
		int acq = op3 >= 8;
		if (acq)
			i->arch = CM_V8M_MAIN;   /* load-acquire and store-release */
		if (op2 == 1) {
			i->op = !acq ? CM_LDREX : ex ? CM_LDAEX : CM_LDA;
			i->unpred = bad(rt) || rn == 15 || (hw2 & 0x0F0F) != 0x0F0F;
		} else {
			i->op = !acq ? CM_STREX : ex ? CM_STLEX : CM_STL;
			if (ex) {
				i->ra = (uint8_t)rm;
				i->unpred = bad(rm) || bad(rt) || rn == 15 || rm == rn || rm == rt ||
					    (hw2 & 0x0F00) != 0x0F00;
			} else {
				i->unpred = bad(rt) || rn == 15 || (hw2 & 0x0F0F) != 0x0F0F;
			}
		}
		return;
	}
	if ((hw1 & 0xFE00) == 0xEA00) {
		/* data processing, shifted register (A5.3.11) */
		unsigned op = (hw1 >> 5) & 15, s = (hw1 >> 4) & 1;
		if (dp_ops[op] == CM_UNDEF)
			return;
		dp_decode(i, op, s, rn, rd);
		i->rm = (uint8_t)rm;
		i->flags |= CMF_REG;
		imm_shift(i, (hw2 >> 4) & 3, ((hw2 >> 12) & 7) << 2 | ((hw2 >> 6) & 3));
		/* SP as Rm only in a plain MOV.W (not to SP itself) */
		int plain_mov = i->op == CM_MOV_W && !s && i->sh == 0 && i->shn == 0 && rd != 13;
		i->unpred |= rm == 15 || (rm == 13 && !plain_mov) || (hw2 & 0x8000);
		return;
	}
	if ((hw1 & 0xEC00) == 0xEC00) {
		cm_decode_fp(hw1, hw2, i);
		return;
	}
	if ((hw1 & 0xF800) == 0xF000) {
		if (!(hw2 & 0x8000)) {
			if (!(hw1 & 0x0200)) {
				/* data processing, modified immediate (A5.3.1) */
				unsigned op = (hw1 >> 5) & 15, s = (hw1 >> 4) & 1;
				if (dp_ops[op] == CM_UNDEF)
					return;
				dp_decode(i, op, s, rn, rd);
				int rot, badimm;
				unsigned imm12 = (hw1 & 0x400u) << 1 | ((hw2 >> 12) & 7) << 8 | (hw2 & 0xFF);
				i->imm = (int32_t)expand_imm(imm12, &rot, &badimm);
				if (rot)
					i->flags |= CMF_ROT;
				i->unpred |= badimm;
				return;
			}
			/* data processing, plain binary immediate (A5.3.3) */
			unsigned op = (hw1 >> 4) & 31;
			unsigned imm12 = (hw1 & 0x400u) << 1 | ((hw2 >> 12) & 7) << 8 | (hw2 & 0xFF);
			unsigned imm16 = (hw1 & 15u) << 12 | imm12;
			unsigned lsb = ((hw2 >> 12) & 7) << 2 | ((hw2 >> 6) & 3), hi5 = hw2 & 31;
			i->rd = (uint8_t)rd;
			i->rn = (uint8_t)rn;
			switch (op) {
			case 0x00: case 0x0A:
				i->op = rn == 15 ? CM_ADR_W : op ? CM_SUBW : CM_ADDW;
				i->imm = (int32_t)imm12;
				if (!op)
					i->flags |= CMF_U;   /* ADR.W adds; with op 0x0A it subtracts */
				i->unpred = rd == 15 || (rd == 13 && rn != 13);
				return;
			case 0x04: case 0x0C:
				i->op = op == 4 ? CM_MOVW : CM_MOVT;
				i->imm = (int32_t)imm16;
				i->unpred = bad(rd);
				return;
			case 0x10: case 0x12: case 0x18: case 0x1A:
				if ((op & 2) && !lsb)
					return;   /* SSAT16, USAT16: the DSP extension */
				i->op = op & 8 ? CM_USAT : CM_SSAT;
				i->rm = (uint8_t)rn;
				i->width = (uint8_t)(hi5 + (op & 8 ? 0 : 1));
				imm_shift(i, op & 2 ? 2 : 0, lsb);
				i->unpred = bad(rd) || bad(rn) || (hw1 & 0x400) || (hw2 & 0x20);
				return;
			case 0x14: case 0x1C:
				i->op = op == 0x14 ? CM_SBFX : CM_UBFX;
				i->shn = (uint8_t)lsb;
				i->width = (uint8_t)(hi5 + 1);
				i->unpred = bad(rd) || bad(rn) || lsb + hi5 > 31 || (hw1 & 0x400) || (hw2 & 0x20);
				return;
			case 0x16:
				i->op = rn == 15 ? CM_BFC : CM_BFI;
				i->shn = (uint8_t)lsb;
				i->width = (uint8_t)(hi5 >= lsb ? hi5 - lsb + 1 : 0);
				i->unpred = bad(rd) || rn == 13 || hi5 < lsb || (hw1 & 0x400) || (hw2 & 0x20);
				return;
			default:
				return;
			}
		}
		/* branches and miscellaneous control (A5.3.4); BL, MSR, MRS, the
		 * barriers and UDF.W are decoded before */
		unsigned op1 = (hw2 >> 12) & 5, s = (hw1 >> 10) & 1, j1 = (hw2 >> 13) & 1, j2 = (hw2 >> 11) & 1;
		if (op1 == 1) {
			uint32_t i1 = !(j1 ^ s), i2 = !(j2 ^ s);
			uint32_t v = s << 24 | i1 << 23 | i2 << 22 | (uint32_t)(hw1 & 0x3FF) << 12 |
				     (uint32_t)(hw2 & 0x7FF) << 1;
			i->op = CM_B_W;
			i->imm = sext(v, 25);
			return;
		}
		if (op1 != 0)
			return;
		unsigned cond = (hw1 >> 6) & 15;
		if (cond < 14) {
			uint32_t v = s << 20 | j2 << 19 | j1 << 18 | (uint32_t)(hw1 & 0x3F) << 12 |
				     (uint32_t)(hw2 & 0x7FF) << 1;
			i->op = CM_BCOND_W;
			i->cond = (uint8_t)cond;
			i->imm = sext(v, 21);
			return;
		}
		if (hw1 == 0xF3AF && (hw2 & 0xFF00) == 0x8000) {
			static const uint8_t ops[5] = {CM_NOP, CM_YIELD, CM_WFE, CM_WFI, CM_SEV};
			unsigned h = hw2 & 0xFF;
			i->op = h < 5 ? ops[h] : CM_HINT;
			i->imm = (int32_t)h;
			return;
		}
		if (hw1 == 0xF3BF && hw2 == 0x8F2F) {
			i->op = CM_CLREX;
			return;
		}
		return;
	}
	/* 0xF800..0xFFFF */
	if ((hw1 & 0xFE00) == 0xF800) {
		/* load and store single data items, memory hints (A5.3.7 - A5.3.10) */
		unsigned sg = (hw1 >> 8) & 1, u = (hw1 >> 7) & 1, size = (hw1 >> 5) & 3, l = (hw1 >> 4) & 1;
		static const uint8_t ld[2][3] = {{CM_LDRB_W, CM_LDRH_W, CM_LDR_W},
						 {CM_LDRSB_W, CM_LDRSH_W, CM_UNDEF}};
		static const uint8_t st[3] = {CM_STRB_W, CM_STRH_W, CM_STR_W};
		if (size == 3)
			return;
		if (!l) {
			if (sg || rn == 15)
				return;
			i->op = st[size];
		} else {
			i->op = ld[sg][size];
			if (i->op == CM_UNDEF)
				return;
		}
		i->rd = (uint8_t)rt;
		i->rn = (uint8_t)rn;
		if (rn == 15) {
			i->imm = hw2 & 0xFFF;
			i->flags = (uint8_t)(CMF_P | (u ? CMF_U : 0));
		} else if (u) {
			i->imm = hw2 & 0xFFF;
			i->flags = CMF_P | CMF_U;
		} else if (!(hw2 & 0x0FC0)) {
			i->rm = (uint8_t)rm;
			i->sh = 0;
			i->shn = (uint8_t)((hw2 >> 4) & 3);
			i->flags = CMF_REG | CMF_P | CMF_U;
			if (bad(rm))
				i->unpred = 1;
		} else if (hw2 & 0x0800) {
			unsigned p = (hw2 >> 10) & 1, uu = (hw2 >> 9) & 1, w = (hw2 >> 8) & 1;
			i->imm = hw2 & 0xFF;
			if (p && uu && !w)
				i->flags = CMF_T | CMF_P | CMF_U;
			else if (!p && !w)
				{ i->op = CM_UNDEF; return; }
			else
				i->flags = (uint8_t)((p ? CMF_P : 0) | (uu ? CMF_U : 0) | (w ? CMF_W : 0));
			if (w && (rn == rt))
				i->unpred = 1;
		} else {
			i->op = CM_UNDEF;
			return;
		}
		/* PLD/PLI: a byte load to the PC; a halfword's is a hint ARMv8-M
		 * leaves unallocated */
		if (l && rt == 15 && !(i->flags & CMF_W) && !(i->flags & CMF_T) && (i->flags & CMF_P)) {
			if (size == 0) {
				i->op = sg ? CM_PLI : CM_PLD;
				return;
			}
			if (size == 1) {
				i->op = CM_UNDEF;
				return;
			}
		}
		if (i->op == CM_LDR_W)
			i->unpred |= rt == 15 && (i->flags & CMF_T);
		else
			i->unpred |= rt == 15 || (rt == 13 && i->op != CM_STR_W);
		if (rn == 15 && (i->flags & (CMF_W | CMF_T)))
			i->unpred = 1;
		return;
	}
	if ((hw1 & 0xFF00) == 0xFA00) {
		/* data processing, register (A5.3.12) */
		unsigned op1 = (hw1 >> 4) & 15, op2 = (hw2 >> 4) & 15;
		if ((hw2 & 0xF000) != 0xF000)
			return;
		i->rd = (uint8_t)rd;
		i->rn = (uint8_t)rn;
		i->rm = (uint8_t)rm;
		if (op1 < 8 && op2 == 0) {
			i->op = CM_SHIFT_W;
			i->sh = (uint8_t)(op1 >> 1);
			if (op1 & 1)
				i->flags = CMF_S;
			i->unpred = bad(rd) || bad(rn) || bad(rm);
			return;
		}
		if (op1 < 6 && (op2 & 8)) {
			static const uint8_t ext[6] = {CM_SXTH_W, CM_UXTH_W, CM_UNDEF, CM_UNDEF, CM_SXTB_W,
						       CM_UXTB_W};
			if (ext[op1] == CM_UNDEF || rn != 15)
				return;   /* SXTB16, the extend-and-adds: the DSP extension */
			i->op = ext[op1];
			i->shn = (uint8_t)(((hw2 >> 4) & 3) * 8);
			i->unpred = bad(rd) || bad(rm) || (hw2 & 0x40);
			return;
		}
		if ((op1 & 12) == 8 && (op2 & 12) == 8) {
			unsigned o1 = op1 & 3, o2 = op2 & 3;
			static const uint8_t misc[4] = {CM_REV_W, CM_REV16_W, CM_RBIT, CM_REVSH_W};
			if (o1 == 1)
				i->op = misc[o2];
			else if (o1 == 3 && o2 == 0)
				i->op = CM_CLZ;
			else
				return;   /* QADD .., SEL: the DSP extension */
			i->unpred = bad(rd) || bad(rm) || rm != rn;
			return;
		}
		return;
	}
	if ((hw1 & 0xFF80) == 0xFB00) {
		/* multiply, multiply accumulate (A5.3.13) */
		unsigned op1 = (hw1 >> 4) & 7, op2 = (hw2 >> 4) & 3;
		if (op1 != 0 || op2 > 1 || (hw2 & 0xC0))
			return;   /* the DSP extension's */
		i->rd = (uint8_t)rd;
		i->rn = (uint8_t)rn;
		i->rm = (uint8_t)rm;
		i->ra = (uint8_t)rt;
		i->op = op2 ? CM_MLS : rt == 15 ? CM_MUL_W : CM_MLA;
		i->unpred = bad(rd) || bad(rn) || bad(rm) || (i->op != CM_MUL_W && rt == 13);
		return;
	}
	if ((hw1 & 0xFF80) == 0xFB80) {
		/* long multiply, divide (A5.3.14) */
		unsigned op1 = (hw1 >> 4) & 7, op2 = (hw2 >> 4) & 15;
		i->rn = (uint8_t)rn;
		i->rm = (uint8_t)rm;
		if (op2 == 15 && (op1 == 1 || op1 == 3)) {
			i->op = op1 == 1 ? CM_SDIV : CM_UDIV;
			i->rd = (uint8_t)rd;
			i->unpred = bad(rd) || bad(rn) || bad(rm) || rt != 15;
			return;
		}
		if (op2 != 0)
			return;
		static const uint8_t ops[8] = {CM_SMULL, CM_UNDEF, CM_UMULL, CM_UNDEF, CM_SMLAL, CM_UNDEF,
					       CM_UMLAL, CM_UNDEF};
		i->op = ops[op1];
		if (i->op == CM_UNDEF)
			return;
		i->rd = (uint8_t)rt;   /* RdLo */
		i->ra = (uint8_t)rd;   /* RdHi */
		i->unpred = bad(rt) || bad(rd) || bad(rn) || bad(rm) || rt == rd;
		return;
	}
}

/* ---- cycles (§3.2) ---------------------------------------------------------------- */

uint8_t cm_base_cycles_t32(const struct cm_insn *i)
{
	switch (i->op) {
	case CM_LDR_W:
		return i->rd == 15 ? 4 : 2;
	case CM_LDRB_W: case CM_LDRH_W: case CM_LDRSB_W: case CM_LDRSH_W: case CM_STR_W:
	case CM_STRB_W: case CM_STRH_W:
	case CM_LDREX: case CM_STREX: case CM_LDA: case CM_STL: case CM_LDAEX: case CM_STLEX:
		return 2;
	case CM_LDRD: case CM_STRD:
		return 3;
	case CM_LDM_W:
		return (uint8_t)(1 + popcount16(i->list) + (i->list & 0x8000 ? 2 : 0));
	case CM_STM_W:
		return (uint8_t)(1 + popcount16(i->list));
	case CM_B_W:
		return 2;
	case CM_TBB: case CM_TBH:
		return 4;
	case CM_MLA: case CM_MLS:
		return 2;
	case CM_SDIV: case CM_UDIV:
		return 2;   /* the least; cm_div_cycles gives a run's */
	case CM_VDIV: case CM_VSQRT:
		return 14;
	case CM_VMLA: case CM_VMLS: case CM_VNMLA: case CM_VNMLS: case CM_VFMA: case CM_VFMS:
	case CM_VFNMA: case CM_VFNMS:
		return 3;
	case CM_VMOV_SSRR: case CM_VMOV_RRSS:
		return 2;
	case CM_VLDR: case CM_VSTR:
		return i->flags & CMF_DBL ? 3 : 2;
	case CM_VLDM: case CM_VSTM:
		return (uint8_t)(1 + (i->flags & CMF_DBL ? 2 * i->imm : i->imm));
	case CM_WFE: case CM_WFI:
		return 2;
	default:
		return 1;
	}
}

/* ---- the text (objdump -m armv8-m.main's) ---------------------------------------- */

static const char *const sh_names[5] = {"lsl", "lsr", "asr", "ror", "rrx"};

/* The mnemonic: the base, S, the IT block's condition, then the width
 * suffix (".w") — objdump's order ("andsne.w"). */
static void mnem(struct cm_text *t, const char *base, int s, int itcond, const char *suffix)
{
	snprintf(t->mnem, sizeof t->mnem, "%s%s%s%s", base, s ? "s" : "",
		 itcond >= 0 ? cm_it_cond_name((unsigned)itcond) : "", suffix);
}

/* ", lsl #3" and the like after a register operand; nothing for LSL #0. */
static void shift_text(char *buf, size_t n, const struct cm_insn *i)
{
	if (i->sh == 4)
		snprintf(buf, n, ", rrx");
	else if (i->sh == 0 && i->shn == 0)
		buf[0] = '\0';
	else
		snprintf(buf, n, ", %s #%u", sh_names[i->sh], (unsigned)i->shn);
}

/* The address of a load or store: "[rn, #imm]", "[rn, #-imm]!", "[rn], #imm",
 * "[rn, rm, lsl #n]"; the comment of a literal. imm_cmt: objdump's hex
 * comment of the offset, for 1 an imm12 form's, for 2 LDRD/STRD's (its
 * magnitude, either sign). */
static void addr_text(struct cm_text *t, const struct cm_insn *i, uint32_t pc, int imm_cmt)
{
	char *o = t->ops + strlen(t->ops);
	size_t on = sizeof t->ops - strlen(t->ops);
	const char *b = cm_reg_name(i->rn);
	int neg = !(i->flags & CMF_U);
	if (i->flags & CMF_REG) {
		if (i->shn)
			snprintf(o, on, "[%s, %s, lsl #%u]", b, cm_reg_name(i->rm), (unsigned)i->shn);
		else
			snprintf(o, on, "[%s, %s]", b, cm_reg_name(i->rm));
		return;
	}
	if (!(i->flags & CMF_P))
		snprintf(o, on, "[%s], #%s%d", b, neg ? "-" : "", (int)i->imm);
	else if (i->imm == 0 && !neg)
		snprintf(o, on, "[%s]%s", b, i->flags & CMF_W ? "!" : "");
	else
		snprintf(o, on, "[%s, #%s%d]%s", b, neg ? "-" : "", (int)i->imm, i->flags & CMF_W ? "!" : "");
	if (i->rn == 15 && (i->flags & CMF_P)) {
		uint32_t a = ((pc + 4) & ~3u) + (neg ? (uint32_t)-i->imm : (uint32_t)i->imm);
		snprintf(t->comment, sizeof t->comment, "@ 0x%" PRIx32, a);
	} else if (imm_cmt == 2 || (imm_cmt == 1 && !neg && (i->flags & (CMF_W | CMF_T)) == 0 &&
				    (i->flags & CMF_P))) {
		cm_imm_comment(t, (uint32_t)i->imm);
	}
}

void cm_text_t32(const struct cm_insn *i, uint32_t pc, int itcond, struct cm_text *t)
{
	char *o = t->ops;
	size_t on = sizeof t->ops;
	char shs[24];
	int s = (i->flags & CMF_S) != 0;
	uint32_t target = pc + 4 + (uint32_t)i->imm;
	static const char *const dp_names[] = {
		[CM_AND_W - CM_AND_W] = "and", [CM_BIC_W - CM_AND_W] = "bic", [CM_ORR_W - CM_AND_W] = "orr",
		[CM_ORN_W - CM_AND_W] = "orn", [CM_EOR_W - CM_AND_W] = "eor", [CM_ADD_W - CM_AND_W] = "add",
		[CM_ADC_W - CM_AND_W] = "adc", [CM_SBC_W - CM_AND_W] = "sbc", [CM_SUB_W - CM_AND_W] = "sub",
		[CM_RSB_W - CM_AND_W] = "rsb", [CM_TST_W - CM_AND_W] = "tst", [CM_TEQ_W - CM_AND_W] = "teq",
		[CM_CMP_W - CM_AND_W] = "cmp", [CM_CMN_W - CM_AND_W] = "cmn", [CM_MOV_W - CM_AND_W] = "mov",
		[CM_MVN_W - CM_AND_W] = "mvn",
	};
	switch (i->op) {
	case CM_AND_W: case CM_BIC_W: case CM_ORR_W: case CM_ORN_W: case CM_EOR_W: case CM_ADD_W:
	case CM_ADC_W: case CM_SBC_W: case CM_SUB_W: case CM_RSB_W: case CM_TST_W: case CM_TEQ_W:
	case CM_CMP_W: case CM_CMN_W: case CM_MOV_W: case CM_MVN_W: {
		int cmp = i->op == CM_TST_W || i->op == CM_TEQ_W || i->op == CM_CMP_W || i->op == CM_CMN_W;
		int wide = i->op != CM_ORN_W && i->op != CM_TEQ_W && i->op != CM_RSB_W;
		mnem(t, dp_names[i->op - CM_AND_W], s && !cmp, itcond, wide ? ".w" : "");
		char first[16];
		if (cmp)
			snprintf(first, sizeof first, "%s", cm_reg_name(i->rn));
		else if (i->op == CM_MOV_W || i->op == CM_MVN_W)
			snprintf(first, sizeof first, "%s", cm_reg_name(i->rd));
		else
			snprintf(first, sizeof first, "%s, %s", cm_reg_name(i->rd), cm_reg_name(i->rn));
		if (i->flags & CMF_REG) {
			shift_text(shs, sizeof shs, i);
			snprintf(o, on, "%s, %s%s", first, cm_reg_name(i->rm), shs);
		} else {
			snprintf(o, on, "%s, #%" PRIu32, first, (uint32_t)i->imm);
			cm_imm_comment(t, (uint32_t)i->imm);
		}
		break;
	}
	case CM_SHIFT_W:
		mnem(t, sh_names[i->sh], s, itcond, ".w");
		snprintf(o, on, "%s, %s, %s", cm_reg_name(i->rd), cm_reg_name(i->rn), cm_reg_name(i->rm));
		break;
	case CM_MOVW: case CM_MOVT: case CM_ADDW: case CM_SUBW:
		mnem(t, i->op == CM_MOVW ? "movw" : i->op == CM_MOVT ? "movt" : i->op == CM_ADDW ? "addw" : "subw",
		     0, itcond, "");
		if (i->op == CM_MOVW || i->op == CM_MOVT)
			snprintf(o, on, "%s, #%d", cm_reg_name(i->rd), (int)i->imm);
		else
			snprintf(o, on, "%s, %s, #%d", cm_reg_name(i->rd), cm_reg_name(i->rn), (int)i->imm);
		cm_imm_comment(t, (uint32_t)i->imm);
		break;
	case CM_ADR_W:
		mnem(t, i->flags & CMF_U ? "addw" : "subw", 0, itcond, "");
		snprintf(o, on, "%s, pc, #%d", cm_reg_name(i->rd), (int)i->imm);
		cm_imm_comment(t, (uint32_t)i->imm);
		break;
	case CM_LDR_W: case CM_LDRB_W: case CM_LDRH_W: case CM_LDRSB_W: case CM_LDRSH_W: case CM_STR_W:
	case CM_STRB_W: case CM_STRH_W: {
		static const char *const names[] = {"ldr", "ldrb", "ldrh", "ldrsb", "ldrsh", "str", "strb", "strh"};
		const char *n = names[i->op - CM_LDR_W];
		if (i->flags & CMF_T) {
			char b[8];
			snprintf(b, sizeof b, "%st", n);
			mnem(t, b, 0, itcond, "");
		} else {
			mnem(t, n, 0, itcond, ".w");
		}
		snprintf(o, on, "%s, ", cm_reg_name(i->rd));
		addr_text(t, i, pc, 1);
		break;
	}
	case CM_PLD: case CM_PLI:
		mnem(t, i->op == CM_PLD ? "pld" : "pli", 0, itcond, "");
		addr_text(t, i, pc, 1);
		break;
	case CM_LDRD: case CM_STRD:
		mnem(t, i->op == CM_LDRD ? "ldrd" : "strd", 0, itcond, "");
		snprintf(o, on, "%s, %s, ", cm_reg_name(i->rd), cm_reg_name(i->ra));
		addr_text(t, i, pc, 2);
		break;
	case CM_LDM_W: case CM_STM_W: {
		char l[64];
		int db = (i->flags & CMF_DB) != 0;
		cm_reglist_text(l, sizeof l, i->list);
		mnem(t, i->op == CM_LDM_W ? (db ? "ldmdb" : "ldmia") : (db ? "stmdb" : "stmia"), 0, itcond,
		     db ? "" : ".w");
		snprintf(o, on, "%s%s, %s", cm_reg_name(i->rn), i->flags & CMF_W ? "!" : "", l);
		break;
	}
	case CM_B_W:
		mnem(t, "b", 0, itcond, ".w");
		snprintf(o, on, "0x%" PRIx32, target);
		break;
	case CM_BCOND_W:
		snprintf(t->mnem, sizeof t->mnem, "b%s.w", cm_cond_name(i->cond));
		snprintf(o, on, "0x%" PRIx32, target);
		break;
	case CM_TBB:
		mnem(t, "tbb", 0, itcond, "");
		snprintf(o, on, "[%s, %s]", cm_reg_name(i->rn), cm_reg_name(i->rm));
		break;
	case CM_TBH:
		mnem(t, "tbh", 0, itcond, "");
		snprintf(o, on, "[%s, %s, lsl #1]", cm_reg_name(i->rn), cm_reg_name(i->rm));
		break;
	case CM_MUL_W: case CM_SDIV: case CM_UDIV:
		mnem(t, i->op == CM_MUL_W ? "mul" : i->op == CM_SDIV ? "sdiv" : "udiv", 0, itcond,
		     i->op == CM_MUL_W ? ".w" : "");
		snprintf(o, on, "%s, %s, %s", cm_reg_name(i->rd), cm_reg_name(i->rn), cm_reg_name(i->rm));
		break;
	case CM_MLA: case CM_MLS:
		mnem(t, i->op == CM_MLA ? "mla" : "mls", 0, itcond, "");
		snprintf(o, on, "%s, %s, %s, %s", cm_reg_name(i->rd), cm_reg_name(i->rn), cm_reg_name(i->rm),
			 cm_reg_name(i->ra));
		break;
	case CM_UMULL: case CM_SMULL: case CM_UMLAL: case CM_SMLAL: {
		static const char *const names[] = {"umull", "smull", "umlal", "smlal"};
		mnem(t, names[i->op - CM_UMULL], 0, itcond, "");
		snprintf(o, on, "%s, %s, %s, %s", cm_reg_name(i->rd), cm_reg_name(i->ra), cm_reg_name(i->rn),
			 cm_reg_name(i->rm));
		break;
	}
	case CM_BFI: case CM_UBFX: case CM_SBFX:
		mnem(t, i->op == CM_BFI ? "bfi" : i->op == CM_UBFX ? "ubfx" : "sbfx", 0, itcond, "");
		snprintf(o, on, "%s, %s, #%u, #%u", cm_reg_name(i->rd), cm_reg_name(i->rn), (unsigned)i->shn,
			 (unsigned)i->width);
		break;
	case CM_BFC:
		mnem(t, "bfc", 0, itcond, "");
		snprintf(o, on, "%s, #%u, #%u", cm_reg_name(i->rd), (unsigned)i->shn, (unsigned)i->width);
		break;
	case CM_CLZ: case CM_RBIT: case CM_REV_W: case CM_REV16_W: case CM_REVSH_W: {
		static const char *const names[] = {"clz", "rbit", "rev", "rev16", "revsh"};
		mnem(t, names[i->op - CM_CLZ], 0, itcond, i->op >= CM_REV_W ? ".w" : "");
		snprintf(o, on, "%s, %s", cm_reg_name(i->rd), cm_reg_name(i->rn));   /* objdump: the first Rm field */
		break;
	}
	case CM_SXTB_W: case CM_SXTH_W: case CM_UXTB_W: case CM_UXTH_W: {
		static const char *const names[] = {"sxtb", "sxth", "uxtb", "uxth"};
		mnem(t, names[i->op - CM_SXTB_W], 0, itcond, ".w");
		if (i->shn)
			snprintf(o, on, "%s, %s, ror #%u", cm_reg_name(i->rd), cm_reg_name(i->rm), (unsigned)i->shn);
		else
			snprintf(o, on, "%s, %s", cm_reg_name(i->rd), cm_reg_name(i->rm));
		break;
	}
	case CM_SSAT: case CM_USAT:
		mnem(t, i->op == CM_SSAT ? "ssat" : "usat", 0, itcond, "");
		if (i->sh == 0 && i->shn == 0)
			snprintf(o, on, "%s, #%u, %s", cm_reg_name(i->rd), (unsigned)i->width, cm_reg_name(i->rm));
		else
			snprintf(o, on, "%s, #%u, %s, %s #%u", cm_reg_name(i->rd), (unsigned)i->width,
				 cm_reg_name(i->rm), sh_names[i->sh], (unsigned)i->shn);
		break;
	case CM_LDREX: case CM_STREX: case CM_LDA: case CM_STL: case CM_LDAEX: case CM_STLEX: {
		static const char *const names[] = {"ldrex", "strex", "", "lda", "stl", "ldaex", "stlex"};
		char b[12];
		snprintf(b, sizeof b, "%s%s", names[i->op - CM_LDREX], i->width == 1 ? "b" : i->width == 2 ? "h" : "");
		mnem(t, b, 0, itcond, "");
		char a[24];
		if (i->imm) {
			snprintf(a, sizeof a, "[%s, #%d]", cm_reg_name(i->rn), (int)i->imm);
			cm_imm_comment(t, (uint32_t)i->imm);
		} else
			snprintf(a, sizeof a, "[%s]", cm_reg_name(i->rn));
		if (i->op == CM_STREX || i->op == CM_STLEX)
			snprintf(o, on, "%s, %s, %s", cm_reg_name(i->ra), cm_reg_name(i->rd), a);
		else
			snprintf(o, on, "%s, %s", cm_reg_name(i->rd), a);
		break;
	}
	case CM_CLREX:
		mnem(t, "clrex", 0, itcond, "");
		break;
	default:
		break;
	}
}

/* ---- execution (§3.1) ------------------------------------------------------------- */

static unsigned clz32(uint32_t v)
{
	unsigned n = 0;
	if (!v)
		return 32;
	while (!(v & 0x80000000u)) {
		v <<= 1;
		n++;
	}
	return n;
}

unsigned cm_div_cycles(uint32_t n, uint32_t d, int sgn)
{
	if (sgn) {
		n = (int32_t)n < 0 ? 0u - n : n;
		d = (int32_t)d < 0 ? 0u - d : d;
	}
	if (!d || n < d)
		return 2;
	return 3 + (clz32(d) - clz32(n) + 3) / 4;
}

/* SignedSatQ / UnsignedSatQ (A2.2.1) of a 64-bit value to n bits. */
static uint32_t sat(struct cm_core *c, int64_t v, unsigned n, int sgn)
{
	int64_t lo, hi;
	if (sgn) {
		hi = ((int64_t)1 << (n - 1)) - 1;
		lo = -((int64_t)1 << (n - 1));
	} else {
		hi = n ? ((int64_t)1 << n) - 1 : 0;
		lo = 0;
	}
	if (v > hi || v < lo) {
		c->apsr |= F_Q;
		return (uint32_t)(v > hi ? hi : lo);
	}
	return (uint32_t)v;
}

static uint32_t bit_reverse(uint32_t v)
{
	uint32_t r = 0;
	for (int k = 0; k < 32; k++)
		r |= ((v >> k) & 1u) << (31 - k);
	return r;
}

static uint32_t rev32(uint32_t b)
{
	return b >> 24 | (b >> 8 & 0xFF00) | (b << 8 & 0xFF0000) | b << 24;
}

/* The address of a load or store and the base's new value. */
static uint32_t ls_addr(const struct cm_core *c, const struct cm_insn *i, uint32_t *wb)
{
	uint32_t base = i->rn == 15 ? (cmx_rget(c, 15) & ~3u) : cmx_rget(c, i->rn), off;
	if (i->flags & CMF_REG)
		off = c->r[i->rm] << i->shn;
	else
		off = (uint32_t)i->imm;
	uint32_t moved = i->flags & CMF_U ? base + off : base - off;
	*wb = moved;
	return i->flags & CMF_P ? moved : base;
}

/* The write back of a load or store's base: SP against its limit. */
static int write_base(struct cms *s, struct cm_core *c, unsigned rn, uint32_t v)
{
	if (rn == 13)
		return cmx_set_sp(s, c, v);
	c->r[rn] = v;
	return 0;
}

void cms_exec_t32(struct cms *s, struct cm_core *c, const struct cm_insn *i, struct cm_xs *x)
{
	unsigned rd = i->rd;
	int set = (i->flags & CMF_S) != 0;
	uint32_t a, b, r, v, wb;
	unsigned co;
	switch (i->op) {
	case CM_AND_W: case CM_BIC_W: case CM_ORR_W: case CM_ORN_W: case CM_EOR_W: case CM_TST_W:
	case CM_TEQ_W: case CM_MOV_W: case CM_MVN_W: {
		co = cmx_carry(c);
		if (i->flags & CMF_REG)
			b = cmx_shift(cmx_rget(c, i->rm), i->sh, i->shn, co, &co);
		else {
			b = (uint32_t)i->imm;
			if (i->flags & CMF_ROT)
				co = b >> 31;
		}
		a = i->op == CM_MOV_W || i->op == CM_MVN_W ? 0 : cmx_rget(c, i->rn);
		switch (i->op) {
		case CM_AND_W: case CM_TST_W: r = a & b; break;
		case CM_BIC_W: r = a & ~b; break;
		case CM_ORR_W: r = a | b; break;
		case CM_ORN_W: r = a | ~b; break;
		case CM_EOR_W: case CM_TEQ_W: r = a ^ b; break;
		case CM_MOV_W: r = b; break;
		default: r = ~b; break;
		}
		if (set) {
			cmx_nz(c, r);
			cmx_setc(c, co);
		}
		if (i->op != CM_TST_W && i->op != CM_TEQ_W) {
			if (rd == 13) {
				if (cmx_set_sp(s, c, r) != 0)
					return;
			} else {
				c->r[rd] = r;
			}
		}
		break;
	}
	case CM_ADD_W: case CM_ADC_W: case CM_SBC_W: case CM_SUB_W: case CM_RSB_W: case CM_CMP_W:
	case CM_CMN_W:
		co = cmx_carry(c);
		b = i->flags & CMF_REG ? cmx_shift(cmx_rget(c, i->rm), i->sh, i->shn, co, &co) : (uint32_t)i->imm;
		a = cmx_rget(c, i->rn);
		switch (i->op) {
		case CM_ADD_W: case CM_CMN_W: r = cmx_addc(c, a, b, 0, set); break;
		case CM_ADC_W: r = cmx_addc(c, a, b, cmx_carry(c), set); break;
		case CM_SBC_W: r = cmx_addc(c, a, ~b, cmx_carry(c), set); break;
		case CM_RSB_W: r = cmx_addc(c, ~a, b, 1, set); break;
		default: r = cmx_addc(c, a, ~b, 1, set); break;   /* SUB, CMP */
		}
		if (i->op != CM_CMP_W && i->op != CM_CMN_W) {
			if (rd == 13) {
				if (cmx_set_sp(s, c, r) != 0)
					return;
			} else {
				c->r[rd] = r;
			}
		}
		break;
	case CM_SHIFT_W:
		r = cmx_shift(c->r[i->rn], i->sh, c->r[i->rm] & 0xFF, cmx_carry(c), &co);
		if (set) {
			cmx_nz(c, r);
			cmx_setc(c, co);
		}
		c->r[rd] = r;
		break;
	case CM_MOVW: c->r[rd] = (uint32_t)i->imm; break;
	case CM_MOVT: c->r[rd] = (c->r[rd] & 0xFFFF) | (uint32_t)i->imm << 16; break;
	case CM_ADDW: case CM_SUBW:
		r = i->op == CM_ADDW ? cmx_rget(c, i->rn) + (uint32_t)i->imm : cmx_rget(c, i->rn) - (uint32_t)i->imm;
		if (rd == 13) {
			if (cmx_set_sp(s, c, r) != 0)
				return;
		} else {
			c->r[rd] = r;
		}
		break;
	case CM_ADR_W:
		a = cmx_rget(c, 15) & ~3u;
		c->r[rd] = i->flags & CMF_U ? a + (uint32_t)i->imm : a - (uint32_t)i->imm;
		break;
	case CM_LDR_W: case CM_LDRB_W: case CM_LDRH_W: case CM_LDRSB_W: case CM_LDRSH_W: {
		unsigned size = i->op == CM_LDR_W ? 4 : i->op == CM_LDRH_W || i->op == CM_LDRSH_W ? 2 : 1;
		a = ls_addr(c, i, &wb);
		if ((i->flags & CMF_W) && i->rn == 13 && !cmx_sp_ok(s, c, wb))
			return;
		if (cmx_load(s, c, a, size, &v, &x->cyc, 1) != 0)
			return;
		if (i->op == CM_LDRSB_W)
			v = (uint32_t)(int32_t)(int8_t)v;
		else if (i->op == CM_LDRSH_W)
			v = (uint32_t)(int32_t)(int16_t)v;
		if (i->flags & CMF_W)
			write_base(s, c, i->rn, wb);
		if (rd == 15) {
			x->do_ret = cmx_bx_write_pc(c, v, &x->ret);
		} else if (rd == 13) {
			if (cmx_set_sp(s, c, v) != 0)
				return;
		} else {
			c->r[rd] = v;
		}
		break;
	}
	case CM_STR_W: case CM_STRB_W: case CM_STRH_W: {
		unsigned size = i->op == CM_STR_W ? 4 : i->op == CM_STRH_W ? 2 : 1;
		a = ls_addr(c, i, &wb);
		if ((i->flags & CMF_W) && i->rn == 13 && !cmx_sp_ok(s, c, wb))
			return;
		v = cmx_rget(c, rd);
		if (size < 4)
			v &= size == 2 ? 0xFFFFu : 0xFFu;
		if (cmx_store(s, c, a, size, v, &x->cyc, 1) != 0)
			return;
		if (i->flags & CMF_W)
			write_base(s, c, i->rn, wb);
		break;
	}
	case CM_PLD: case CM_PLI:
		break;   /* hints: no memory system to prepare */
	case CM_LDRD: case CM_STRD: {
		a = ls_addr(c, i, &wb);
		if ((i->flags & CMF_W) && i->rn == 13 && !cmx_sp_ok(s, c, wb))
			return;
		if (a & 3) {
			cmx_fault(s, c, EXC_USAGEFAULT, UF_UNALIGNED, "unaligned %s at 0x%08" PRIx32,
				  i->op == CM_LDRD ? "LDRD" : "STRD", a);
			return;
		}
		if (i->op == CM_LDRD) {
			uint32_t w0, w1;
			if (cmx_load_multi(s, c, a, &w0, &x->cyc) != 0 || cmx_load_multi(s, c, a + 4, &w1, &x->cyc) != 0)
				return;
			c->r[rd] = w0;
			c->r[i->ra] = w1;
		} else {
			if (cmx_store_multi(s, c, a, c->r[rd], &x->cyc) != 0 ||
			    cmx_store_multi(s, c, a + 4, c->r[i->ra], &x->cyc) != 0)
				return;
		}
		if (i->flags & CMF_W)
			write_base(s, c, i->rn, wb);
		break;
	}
	case CM_LDM_W: case CM_STM_W: {
		unsigned n = (unsigned)popcount16(i->list);
		uint32_t base = cmx_rget(c, i->rn);
		uint32_t start = i->flags & CMF_DB ? base - 4 * n : base;
		uint32_t end = i->flags & CMF_DB ? base - 4 * n : base + 4 * n;
		if ((i->flags & CMF_W) && i->rn == 13 && !cmx_sp_ok(s, c, end))
			return;
		if (start & 3) {
			cmx_fault(s, c, EXC_USAGEFAULT, UF_UNALIGNED, "unaligned %s at 0x%08" PRIx32,
				  i->op == CM_LDM_W ? "LDM" : "STM", start);
			return;
		}
		uint32_t vals[16], at = start;
		for (unsigned k = 0; k < 16; k++)
			if (i->list & (1u << k)) {
				if (i->op == CM_LDM_W) {
					if (cmx_load_multi(s, c, at, &vals[k], &x->cyc) != 0)
						return;
				} else if (cmx_store_multi(s, c, at, cmx_rget(c, k), &x->cyc) != 0) {
					return;
				}
				at += 4;
			}
		if (i->flags & CMF_W)
			write_base(s, c, i->rn, end);
		if (i->op == CM_LDM_W) {
			for (unsigned k = 0; k < 15; k++)
				if (i->list & (1u << k)) {
					if (k == 13)
						cmx_set_sp(s, c, vals[k]);
					else
						c->r[k] = vals[k];
				}
			if (i->list & 0x8000)
				x->do_ret = cmx_bx_write_pc(c, vals[15], &x->ret);
		}
		break;
	}
	case CM_B_W:
		c->pc = c->ipc + 4 + (uint32_t)i->imm;
		break;
	case CM_BCOND_W:
		if (cmx_cond(c, i->cond)) {
			x->taken = 1;
			c->pc = c->ipc + 4 + (uint32_t)i->imm;
		}
		break;
	case CM_TBB: case CM_TBH:
		a = cmx_rget(c, i->rn) + (i->op == CM_TBH ? c->r[i->rm] << 1 : c->r[i->rm]);
		if (cmx_load(s, c, a, i->op == CM_TBH ? 2 : 1, &v, &x->cyc, 1) != 0)
			return;
		c->pc = c->ipc + 4 + 2 * v;
		break;
	case CM_MUL_W: c->r[rd] = c->r[i->rn] * c->r[i->rm]; break;
	case CM_MLA: c->r[rd] = c->r[i->rn] * c->r[i->rm] + c->r[i->ra]; break;
	case CM_MLS: c->r[rd] = c->r[i->ra] - c->r[i->rn] * c->r[i->rm]; break;
	case CM_UMULL: case CM_SMULL: case CM_UMLAL: case CM_SMLAL: {
		uint64_t p;
		if (i->op == CM_UMULL || i->op == CM_UMLAL)
			p = (uint64_t)c->r[i->rn] * c->r[i->rm];
		else
			p = (uint64_t)((int64_t)(int32_t)c->r[i->rn] * (int32_t)c->r[i->rm]);
		if (i->op == CM_UMLAL || i->op == CM_SMLAL)
			p += (uint64_t)c->r[i->ra] << 32 | c->r[rd];
		c->r[rd] = (uint32_t)p;
		c->r[i->ra] = (uint32_t)(p >> 32);
		break;
	}
	case CM_SDIV: case CM_UDIV: {
		uint32_t n = c->r[i->rn], d = c->r[i->rm];
		if (!d && (c->ccr & 0x10)) {
			cmx_fault(s, c, EXC_USAGEFAULT, UF_DIVBYZERO, "%s by zero (CCR.DIV_0_TRP)",
				  i->op == CM_SDIV ? "SDIV" : "UDIV");
			return;
		}
		if (!d)
			r = 0;
		else if (i->op == CM_UDIV)
			r = n / d;
		else if (n == 0x80000000u && d == 0xFFFFFFFFu)
			r = 0x80000000u;   /* the one overflow: no fault */
		else
			r = (uint32_t)((int32_t)n / (int32_t)d);
		c->r[rd] = r;
		c->extra += (int)cm_div_cycles(n, d, i->op == CM_SDIV) - 2;
		break;
	}
	case CM_BFI: case CM_BFC: {
		uint32_t m = i->width >= 32 ? 0xFFFFFFFFu : ((1u << i->width) - 1) << i->shn;
		uint32_t src = i->op == CM_BFI ? c->r[i->rn] << i->shn : 0;
		c->r[rd] = (c->r[rd] & ~m) | (src & m);
		break;
	}
	case CM_UBFX: case CM_SBFX: {
		uint32_t f = c->r[i->rn] >> i->shn;
		if (i->width < 32) {
			f &= (1u << i->width) - 1;
			if (i->op == CM_SBFX && (f >> (i->width - 1)) & 1)
				f |= ~((1u << i->width) - 1);
		}
		c->r[rd] = f;
		break;
	}
	case CM_CLZ: c->r[rd] = clz32(c->r[i->rm]); break;
	case CM_RBIT: c->r[rd] = bit_reverse(c->r[i->rm]); break;
	case CM_REV_W: c->r[rd] = rev32(c->r[i->rm]); break;
	case CM_REV16_W:
		b = c->r[i->rm];
		c->r[rd] = (b & 0xFF00FF00u) >> 8 | (b & 0x00FF00FFu) << 8;
		break;
	case CM_REVSH_W:
		b = c->r[i->rm];
		c->r[rd] = (uint32_t)(int32_t)(int16_t)(uint16_t)((b & 0xFF) << 8 | (b >> 8 & 0xFF));
		break;
	case CM_SXTB_W: case CM_SXTH_W: case CM_UXTB_W: case CM_UXTH_W:
		b = cmx_shift(c->r[i->rm], 3, i->shn, 0, &co);
		c->r[rd] = i->op == CM_SXTB_W ? (uint32_t)(int32_t)(int8_t)b
			 : i->op == CM_SXTH_W ? (uint32_t)(int32_t)(int16_t)b
			 : i->op == CM_UXTB_W ? (b & 0xFF) : (b & 0xFFFF);
		break;
	case CM_SSAT: case CM_USAT:
		b = cmx_shift(c->r[i->rm], i->sh, i->shn, 0, &co);
		c->r[rd] = sat(c, (int32_t)b, i->width, i->op == CM_SSAT);
		break;
	case CM_LDREX: case CM_LDA: case CM_LDAEX:
		a = c->r[i->rn] + (uint32_t)i->imm;
		if (cmx_load(s, c, a, i->width, &v, &x->cyc, 0) != 0)
			return;
		c->r[rd] = v;
		if (i->op != CM_LDA) {
			c->excl = 1;
			c->excl_addr = a;
			c->excl_size = i->width;
		}
		break;
	case CM_STL:
		a = c->r[i->rn];
		v = c->r[rd];
		if (i->width < 4)
			v &= i->width == 2 ? 0xFFFFu : 0xFFu;
		if (cmx_store(s, c, a, i->width, v, &x->cyc, 0) != 0)
			return;
		break;
	case CM_STREX: case CM_STLEX: {
		a = c->r[i->rn] + (uint32_t)i->imm;
		if (a & (i->width - 1u)) {
			cmx_fault(s, c, EXC_USAGEFAULT, UF_UNALIGNED, "unaligned %s at 0x%08" PRIx32,
				  i->op == CM_STREX ? "STREX" : "STLEX", a);
			return;
		}
		int pass = c->excl && c->excl_addr == a && c->excl_size == i->width;
		cmx_clear_exclusive(c);
		if (pass) {
			v = c->r[rd];
			if (i->width < 4)
				v &= i->width == 2 ? 0xFFFFu : 0xFFu;
			if (cmx_store(s, c, a, i->width, v, &x->cyc, 0) != 0)
				return;
		}
		c->r[i->ra] = pass ? 0 : 1;
		break;
	}
	case CM_CLREX:
		cmx_clear_exclusive(c);
		break;
	default:
		assert(0);
		break;
	}
}
