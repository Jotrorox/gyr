/* sim_rv32_dec.c: the RV32 decoder — RV32I, M, A, C (each compressed
 * encoding expanded to its base form), Zicsr, Zba/Zbb/Zbs/Zbkb and the
 * privileged instructions a machine-mode program uses — with the cycle
 * tables and the text llvm-objdump prints. The specification is
 * docs/sim_rv32.md §3; section numbers below refer to it. */

#include "sim_rv32.h"

#include <inttypes.h>
#include <string.h>

/* The operand formats: which fields are registers, and the text. */
enum {
	F_NONE, F_U, F_J, F_JALR, F_B, F_L, F_S, F_I, F_SH, F_R, F_R1, F_FENCE, F_CSR, F_CSRI, F_LR,
	F_AMO,
};

static const struct {
	const char *name;
	uint8_t ext, fmt;
} ops[RV_OP__COUNT] = {
	[RV_UNDEF] = {"<unknown>", RVX_I, F_NONE},
	[RV_LUI] = {"lui", RVX_I, F_U}, [RV_AUIPC] = {"auipc", RVX_I, F_U},
	[RV_JAL] = {"jal", RVX_I, F_J}, [RV_JALR] = {"jalr", RVX_I, F_JALR},
	[RV_BEQ] = {"beq", RVX_I, F_B}, [RV_BNE] = {"bne", RVX_I, F_B}, [RV_BLT] = {"blt", RVX_I, F_B},
	[RV_BGE] = {"bge", RVX_I, F_B}, [RV_BLTU] = {"bltu", RVX_I, F_B}, [RV_BGEU] = {"bgeu", RVX_I, F_B},
	[RV_LB] = {"lb", RVX_I, F_L}, [RV_LH] = {"lh", RVX_I, F_L}, [RV_LW] = {"lw", RVX_I, F_L},
	[RV_LBU] = {"lbu", RVX_I, F_L}, [RV_LHU] = {"lhu", RVX_I, F_L},
	[RV_SB] = {"sb", RVX_I, F_S}, [RV_SH] = {"sh", RVX_I, F_S}, [RV_SW] = {"sw", RVX_I, F_S},
	[RV_ADDI] = {"addi", RVX_I, F_I}, [RV_SLTI] = {"slti", RVX_I, F_I},
	[RV_SLTIU] = {"sltiu", RVX_I, F_I}, [RV_XORI] = {"xori", RVX_I, F_I},
	[RV_ORI] = {"ori", RVX_I, F_I}, [RV_ANDI] = {"andi", RVX_I, F_I},
	[RV_SLLI] = {"slli", RVX_I, F_SH}, [RV_SRLI] = {"srli", RVX_I, F_SH},
	[RV_SRAI] = {"srai", RVX_I, F_SH},
	[RV_ADD] = {"add", RVX_I, F_R}, [RV_SUB] = {"sub", RVX_I, F_R}, [RV_SLL] = {"sll", RVX_I, F_R},
	[RV_SLT] = {"slt", RVX_I, F_R}, [RV_SLTU] = {"sltu", RVX_I, F_R}, [RV_XOR] = {"xor", RVX_I, F_R},
	[RV_SRL] = {"srl", RVX_I, F_R}, [RV_SRA] = {"sra", RVX_I, F_R}, [RV_OR] = {"or", RVX_I, F_R},
	[RV_AND] = {"and", RVX_I, F_R},
	[RV_FENCE] = {"fence", RVX_I, F_FENCE}, [RV_FENCE_I] = {"fence.i", RVX_I, F_NONE},
	[RV_ECALL] = {"ecall", RVX_PRIV, F_NONE}, [RV_EBREAK] = {"ebreak", RVX_PRIV, F_NONE},
	[RV_MRET] = {"mret", RVX_PRIV, F_NONE}, [RV_WFI] = {"wfi", RVX_PRIV, F_NONE},
	[RV_CSRRW] = {"csrrw", RVX_ZICSR, F_CSR}, [RV_CSRRS] = {"csrrs", RVX_ZICSR, F_CSR},
	[RV_CSRRC] = {"csrrc", RVX_ZICSR, F_CSR}, [RV_CSRRWI] = {"csrrwi", RVX_ZICSR, F_CSRI},
	[RV_CSRRSI] = {"csrrsi", RVX_ZICSR, F_CSRI}, [RV_CSRRCI] = {"csrrci", RVX_ZICSR, F_CSRI},
	[RV_MUL] = {"mul", RVX_M, F_R}, [RV_MULH] = {"mulh", RVX_M, F_R},
	[RV_MULHSU] = {"mulhsu", RVX_M, F_R}, [RV_MULHU] = {"mulhu", RVX_M, F_R},
	[RV_DIV] = {"div", RVX_M, F_R}, [RV_DIVU] = {"divu", RVX_M, F_R}, [RV_REM] = {"rem", RVX_M, F_R},
	[RV_REMU] = {"remu", RVX_M, F_R},
	[RV_LR_W] = {"lr.w", RVX_A, F_LR}, [RV_SC_W] = {"sc.w", RVX_A, F_AMO},
	[RV_AMOSWAP] = {"amoswap.w", RVX_A, F_AMO}, [RV_AMOADD] = {"amoadd.w", RVX_A, F_AMO},
	[RV_AMOXOR] = {"amoxor.w", RVX_A, F_AMO}, [RV_AMOAND] = {"amoand.w", RVX_A, F_AMO},
	[RV_AMOOR] = {"amoor.w", RVX_A, F_AMO}, [RV_AMOMIN] = {"amomin.w", RVX_A, F_AMO},
	[RV_AMOMAX] = {"amomax.w", RVX_A, F_AMO}, [RV_AMOMINU] = {"amominu.w", RVX_A, F_AMO},
	[RV_AMOMAXU] = {"amomaxu.w", RVX_A, F_AMO},
	[RV_SH1ADD] = {"sh1add", RVX_ZB, F_R}, [RV_SH2ADD] = {"sh2add", RVX_ZB, F_R},
	[RV_SH3ADD] = {"sh3add", RVX_ZB, F_R},
	[RV_ANDN] = {"andn", RVX_ZB, F_R}, [RV_ORN] = {"orn", RVX_ZB, F_R}, [RV_XNOR] = {"xnor", RVX_ZB, F_R},
	[RV_CLZ] = {"clz", RVX_ZB, F_R1}, [RV_CTZ] = {"ctz", RVX_ZB, F_R1}, [RV_CPOP] = {"cpop", RVX_ZB, F_R1},
	[RV_MAX] = {"max", RVX_ZB, F_R}, [RV_MAXU] = {"maxu", RVX_ZB, F_R}, [RV_MIN] = {"min", RVX_ZB, F_R},
	[RV_MINU] = {"minu", RVX_ZB, F_R},
	[RV_SEXT_B] = {"sext.b", RVX_ZB, F_R1}, [RV_SEXT_H] = {"sext.h", RVX_ZB, F_R1},
	[RV_ROL] = {"rol", RVX_ZB, F_R}, [RV_ROR] = {"ror", RVX_ZB, F_R}, [RV_RORI] = {"rori", RVX_ZB, F_SH},
	[RV_ORC_B] = {"orc.b", RVX_ZB, F_R1}, [RV_REV8] = {"rev8", RVX_ZB, F_R1},
	[RV_BCLR] = {"bclr", RVX_ZB, F_R}, [RV_BCLRI] = {"bclri", RVX_ZB, F_SH},
	[RV_BEXT] = {"bext", RVX_ZB, F_R}, [RV_BEXTI] = {"bexti", RVX_ZB, F_SH},
	[RV_BINV] = {"binv", RVX_ZB, F_R}, [RV_BINVI] = {"binvi", RVX_ZB, F_SH},
	[RV_BSET] = {"bset", RVX_ZB, F_R}, [RV_BSETI] = {"bseti", RVX_ZB, F_SH},
	[RV_PACK] = {"pack", RVX_ZB, F_R}, [RV_PACKH] = {"packh", RVX_ZB, F_R},
	[RV_BREV8] = {"brev8", RVX_ZB, F_R1}, [RV_ZIP] = {"zip", RVX_ZB, F_R1},
	[RV_UNZIP] = {"unzip", RVX_ZB, F_R1},
};

const char *rv_op_name(int op)
{
	return op >= 0 && op < RV_OP__COUNT ? ops[op].name : "?";
}

const char *rv_reg_name(unsigned r)
{
	static const char *const n[32] = {
		"zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
		"a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6",
	};
	return n[r & 31];
}

const char *rv_csr_name(unsigned csr)
{
	static const char *const pmp[20] = {
		"pmpcfg0", "pmpcfg1", "pmpcfg2", "pmpcfg3", "pmpaddr0", "pmpaddr1", "pmpaddr2", "pmpaddr3",
		"pmpaddr4", "pmpaddr5", "pmpaddr6", "pmpaddr7", "pmpaddr8", "pmpaddr9", "pmpaddr10", "pmpaddr11",
		"pmpaddr12", "pmpaddr13", "pmpaddr14", "pmpaddr15",
	};
	if (csr >= RV_CSR_PMPCFG0 && csr < RV_CSR_PMPCFG0 + 4)
		return pmp[csr - RV_CSR_PMPCFG0];
	if (csr >= RV_CSR_PMPADDR0 && csr < RV_CSR_PMPADDR0 + 16)
		return pmp[4 + csr - RV_CSR_PMPADDR0];
	switch (csr) {
	case RV_CSR_MSTATUS: return "mstatus";
	case RV_CSR_MISA: return "misa";
	case RV_CSR_MIE: return "mie";
	case RV_CSR_MTVEC: return "mtvec";
	case RV_CSR_MSTATUSH: return "mstatush";
	case RV_CSR_MCOUNTINHIBIT: return "mcountinhibit";
	case RV_CSR_MSCRATCH: return "mscratch";
	case RV_CSR_MEPC: return "mepc";
	case RV_CSR_MCAUSE: return "mcause";
	case RV_CSR_MTVAL: return "mtval";
	case RV_CSR_MIP: return "mip";
	case RV_CSR_MCYCLE: return "mcycle";
	case RV_CSR_MINSTRET: return "minstret";
	case RV_CSR_MCYCLEH: return "mcycleh";
	case RV_CSR_MINSTRETH: return "minstreth";
	case RV_CSR_MVENDORID: return "mvendorid";
	case RV_CSR_MARCHID: return "marchid";
	case RV_CSR_MIMPID: return "mimpid";
	case RV_CSR_MHARTID: return "mhartid";
	default: return NULL;
	}
}

/* ---- the base encodings ---------------------------------------------------------- */

static int32_t sext(uint32_t v, unsigned bits)
{
	uint32_t m = 1u << (bits - 1);
	return (int32_t)((v ^ m) - m);
}

static uint32_t enc_i(int32_t imm, unsigned rs1, unsigned f3, unsigned rd, unsigned opc)
{
	return ((uint32_t)imm & 0xFFFu) << 20 | rs1 << 15 | f3 << 12 | rd << 7 | opc;
}

static uint32_t enc_s(int32_t imm, unsigned rs2, unsigned rs1, unsigned f3)
{
	uint32_t u = (uint32_t)imm;
	return (u >> 5 & 0x7Fu) << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | (u & 0x1Fu) << 7 | 0x23u;
}

static uint32_t enc_b(int32_t off, unsigned rs2, unsigned rs1, unsigned f3)
{
	uint32_t u = (uint32_t)off;
	return (u >> 12 & 1u) << 31 | (u >> 5 & 0x3Fu) << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 |
	       (u >> 1 & 0xFu) << 8 | (u >> 11 & 1u) << 7 | 0x63u;
}

static uint32_t enc_j(int32_t off, unsigned rd)
{
	uint32_t u = (uint32_t)off;
	return (u >> 20 & 1u) << 31 | (u >> 1 & 0x3FFu) << 21 | (u >> 11 & 1u) << 20 |
	       (u >> 12 & 0xFFu) << 12 | rd << 7 | 0x6Fu;
}

static uint32_t enc_r(unsigned f7, unsigned rs2, unsigned rs1, unsigned f3, unsigned rd)
{
	return f7 << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | rd << 7 | 0x33u;
}

int rv_is32(uint16_t parcel)
{
	return (parcel & 3) == 3;
}

/* RV32C (the unprivileged specification, chapter "C", tables 16.5-16.7):
 * each encoding as the base instruction it abbreviates, a quadrant at a
 * time. */
#define B(n) (((uint32_t)c >> (n)) & 1u)

static uint32_t expand_q0(uint16_t c, int *cop)
{
	unsigned rdp = 8 + (c >> 2 & 7), rs1p = 8 + (c >> 7 & 7);
	uint32_t u;
	switch (c >> 13) {
	case 0:   /* c.addi4spn: nzuimm[5:4|9:6|2|3] */
		u = (c >> 7 & 0xFu) << 6 | (c >> 11 & 3u) << 4 | B(5) << 3 | B(6) << 2;
		if (!u)
			return 0;   /* the all-zero encoding included: illegal */
		*cop = RVC_ADDI4SPN;
		return enc_i((int32_t)u, 2, 0, rdp, 0x13);
	case 2:   /* c.lw, c.sw: uimm[5:3] at 12:10, [2] at 6, [6] at 5 */
		u = (c >> 10 & 7u) << 3 | B(6) << 2 | B(5) << 6;
		*cop = RVC_LW;
		return enc_i((int32_t)u, rs1p, 2, rdp, 0x03);
	case 6:
		u = (c >> 10 & 7u) << 3 | B(6) << 2 | B(5) << 6;
		*cop = RVC_SW;
		return enc_s((int32_t)u, rdp, rs1p, 2);
	default:
		return 0;   /* the F and D forms, and the reserved one */
	}
}

static uint32_t expand_q1(uint16_t c, int *cop)
{
	unsigned f3 = c >> 13, sub = c >> 10 & 3;
	unsigned rs2p = 8 + (c >> 2 & 7), rs1p = 8 + (c >> 7 & 7), rd = c >> 7 & 31;
	int32_t imm6 = sext(B(12) << 5 | (c >> 2 & 31u), 6);
	uint32_t u;
	switch (f3) {
	case 0:
		*cop = rd ? RVC_ADDI : RVC_NOP;
		return enc_i(imm6, rd, 0, rd, 0x13);
	case 1: case 5:   /* c.jal, c.j: imm[11|4|9:8|10|6|7|3:1|5] */
		u = B(12) << 11 | B(11) << 4 | (c >> 9 & 3u) << 8 | B(8) << 10 | B(7) << 6 | B(6) << 7 |
		    (c >> 3 & 7u) << 1 | B(2) << 5;
		*cop = f3 == 1 ? RVC_JAL : RVC_J;
		return enc_j(sext(u, 12), f3 == 1 ? 1 : 0);
	case 2:
		*cop = RVC_LI;
		return enc_i(imm6, 0, 0, rd, 0x13);
	case 3:
		if (rd == 2) {   /* c.addi16sp: nzimm[9|4|6|8:7|5] */
			u = B(12) << 9 | B(6) << 4 | B(5) << 6 | (c >> 3 & 3u) << 7 | B(2) << 5;
			if (!u)
				return 0;
			*cop = RVC_ADDI16SP;
			return enc_i(sext(u, 10), 2, 0, 2, 0x13);
		}
		if (!imm6)
			return 0;
		*cop = RVC_LUI;
		return ((uint32_t)imm6 & 0xFFFFFu) << 12 | rd << 7 | 0x37u;
	case 4: {
		static const struct { uint8_t cop, f7, f3; } rr[4] = {
			{RVC_SUB, 0x20, 0}, {RVC_XOR, 0, 4}, {RVC_OR, 0, 6}, {RVC_AND, 0, 7},
		};
		if (sub == 2) {
			*cop = RVC_ANDI;
			return enc_i(imm6, rs1p, 7, rs1p, 0x13);
		}
		if (B(12))
			return 0;   /* a shift by 32 or more; RV64's c.subw and c.addw, and reserved ones */
		if (sub < 2) {
			*cop = sub ? RVC_SRAI : RVC_SRLI;
			return enc_i((int32_t)((sub ? 0x400u : 0u) | (c >> 2 & 31u)), rs1p, 5, rs1p, 0x13);
		}
		*cop = rr[c >> 5 & 3].cop;
		return enc_r(rr[c >> 5 & 3].f7, rs2p, rs1p, rr[c >> 5 & 3].f3, rs1p);
	}
	default:   /* c.beqz, c.bnez: imm[8|4:3] at 12:10, [7:6|2:1|5] at 6:2 */
		u = B(12) << 8 | (c >> 10 & 3u) << 3 | (c >> 5 & 3u) << 6 | (c >> 3 & 3u) << 1 | B(2) << 5;
		*cop = f3 == 6 ? RVC_BEQZ : RVC_BNEZ;
		return enc_b(sext(u, 9), 0, rs1p, f3 == 6 ? 0 : 1);
	}
}

static uint32_t expand_q2(uint16_t c, int *cop)
{
	unsigned rd = c >> 7 & 31, rs2 = c >> 2 & 31;
	uint32_t u;
	switch (c >> 13) {
	case 0:
		if (B(12))
			return 0;
		*cop = RVC_SLLI;
		return enc_i((int32_t)rs2, rd, 1, rd, 0x13);
	case 2:   /* c.lwsp: uimm[5] at 12, [4:2|7:6] at 6:2 */
		if (!rd)
			return 0;
		u = B(12) << 5 | (c >> 4 & 7u) << 2 | (c >> 2 & 3u) << 6;
		*cop = RVC_LWSP;
		return enc_i((int32_t)u, 2, 2, rd, 0x03);
	case 4:
		if (rs2) {
			*cop = B(12) ? RVC_ADD : RVC_MV;
			return enc_r(0, rs2, B(12) ? rd : 0, 0, rd);
		}
		if (!rd && !B(12))
			return 0;
		if (!rd) {
			*cop = RVC_EBREAK;
			return 0x00100073u;
		}
		*cop = B(12) ? RVC_JALR : RVC_JR;
		return enc_i(0, rd, 0, B(12) ? 1 : 0, 0x67);
	case 6:   /* c.swsp: uimm[5:2|7:6] at 12:7 */
		u = (c >> 9 & 0xFu) << 2 | (c >> 7 & 3u) << 6;
		*cop = RVC_SWSP;
		return enc_s((int32_t)u, rs2, 2, 2);
	default:
		return 0;
	}
}
#undef B

uint32_t rv_expand(uint16_t c, int *cop)
{
	int dummy;
	if (!cop)
		cop = &dummy;
	*cop = RVC_NONE;
	switch (c & 3) {
	case 0: return expand_q0(c, cop);
	case 1: return expand_q1(c, cop);
	case 2: return expand_q2(c, cop);
	default: return 0;
	}
}

/* The base instruction w (§3): 1, or 0 for one the decoder does not know. */
static int decode_base(uint32_t w, struct rv_insn *i)
{
	unsigned opc = w & 0x7F, rd = w >> 7 & 31, f3 = w >> 12 & 7, rs1 = w >> 15 & 31, rs2 = w >> 20 & 31;
	unsigned f7 = w >> 25, imm12 = w >> 20;
	int op = RV_UNDEF;
	switch (opc) {
	case 0x37: case 0x17:
		op = opc == 0x37 ? RV_LUI : RV_AUIPC;
		i->rd = (uint8_t)rd;
		i->imm = (int32_t)(w >> 12);
		break;
	case 0x6F:
		op = RV_JAL;
		i->rd = (uint8_t)rd;
		i->imm = sext((w >> 31) << 20 | (w >> 21 & 0x3FFu) << 1 | (w >> 20 & 1u) << 11 |
			      (w >> 12 & 0xFFu) << 12, 21);
		break;
	case 0x67:
		if (f3 != 0)
			return 0;
		op = RV_JALR;
		i->rd = (uint8_t)rd, i->rs1 = (uint8_t)rs1;
		i->imm = sext(imm12, 12);
		break;
	case 0x63: {
		static const uint8_t b[8] = {RV_BEQ, RV_BNE, 0, 0, RV_BLT, RV_BGE, RV_BLTU, RV_BGEU};
		if (!b[f3])
			return 0;
		op = b[f3];
		i->rs1 = (uint8_t)rs1, i->rs2 = (uint8_t)rs2;
		i->imm = sext((w >> 31) << 12 | (w >> 25 & 0x3Fu) << 5 | (w >> 8 & 0xFu) << 1 |
			      (w >> 7 & 1u) << 11, 13);
		break;
	}
	case 0x03: {
		static const uint8_t l[8] = {RV_LB, RV_LH, RV_LW, 0, RV_LBU, RV_LHU, 0, 0};
		if (!l[f3])
			return 0;
		op = l[f3];
		i->rd = (uint8_t)rd, i->rs1 = (uint8_t)rs1;
		i->imm = sext(imm12, 12);
		break;
	}
	case 0x23: {
		static const uint8_t st[8] = {RV_SB, RV_SH, RV_SW, 0, 0, 0, 0, 0};
		if (!st[f3])
			return 0;
		op = st[f3];
		i->rs1 = (uint8_t)rs1, i->rs2 = (uint8_t)rs2;
		i->imm = sext(f7 << 5 | rd, 12);
		break;
	}
	case 0x13:
		i->rd = (uint8_t)rd, i->rs1 = (uint8_t)rs1;
		i->imm = sext(imm12, 12);
		switch (f3) {
		case 0: op = RV_ADDI; break;
		case 2: op = RV_SLTI; break;
		case 3: op = RV_SLTIU; break;
		case 4: op = RV_XORI; break;
		case 6: op = RV_ORI; break;
		case 7: op = RV_ANDI; break;
		case 1:
			i->imm = (int32_t)rs2;
			if (f7 == 0x00)
				op = RV_SLLI;
			else if (f7 == 0x24)
				op = RV_BCLRI;
			else if (f7 == 0x34)
				op = RV_BINVI;
			else if (f7 == 0x14)
				op = RV_BSETI;
			else if (imm12 == 0x08F)
				op = RV_ZIP;
			else if (f7 == 0x30 && rs2 <= 5 && rs2 != 3) {
				static const uint8_t u[6] = {RV_CLZ, RV_CTZ, RV_CPOP, 0, RV_SEXT_B, RV_SEXT_H};
				op = u[rs2];
			} else
				return 0;
			break;
		default:
			i->imm = (int32_t)rs2;
			if (f7 == 0x00)
				op = RV_SRLI;
			else if (f7 == 0x20)
				op = RV_SRAI;
			else if (f7 == 0x30)
				op = RV_RORI;
			else if (f7 == 0x24)
				op = RV_BEXTI;
			else if (imm12 == 0x698)
				op = RV_REV8;
			else if (imm12 == 0x287)
				op = RV_ORC_B;
			else if (imm12 == 0x687)
				op = RV_BREV8;
			else if (imm12 == 0x08F)
				op = RV_UNZIP;
			else
				return 0;
			break;
		}
		if (ops[op].fmt == F_R1)
			i->imm = 0;
		break;
	case 0x33: {
		static const struct { uint8_t f7, f3, op; } r[] = {
			{0x00, 0, RV_ADD}, {0x00, 1, RV_SLL}, {0x00, 2, RV_SLT}, {0x00, 3, RV_SLTU},
			{0x00, 4, RV_XOR}, {0x00, 5, RV_SRL}, {0x00, 6, RV_OR}, {0x00, 7, RV_AND},
			{0x20, 0, RV_SUB}, {0x20, 5, RV_SRA}, {0x20, 7, RV_ANDN}, {0x20, 6, RV_ORN},
			{0x20, 4, RV_XNOR},
			{0x01, 0, RV_MUL}, {0x01, 1, RV_MULH}, {0x01, 2, RV_MULHSU}, {0x01, 3, RV_MULHU},
			{0x01, 4, RV_DIV}, {0x01, 5, RV_DIVU}, {0x01, 6, RV_REM}, {0x01, 7, RV_REMU},
			{0x10, 2, RV_SH1ADD}, {0x10, 4, RV_SH2ADD}, {0x10, 6, RV_SH3ADD},
			{0x05, 4, RV_MIN}, {0x05, 5, RV_MINU}, {0x05, 6, RV_MAX}, {0x05, 7, RV_MAXU},
			{0x30, 1, RV_ROL}, {0x30, 5, RV_ROR},
			{0x24, 1, RV_BCLR}, {0x24, 5, RV_BEXT}, {0x34, 1, RV_BINV}, {0x14, 1, RV_BSET},
			{0x04, 4, RV_PACK}, {0x04, 7, RV_PACKH},
		};
		for (size_t k = 0; k < sizeof r / sizeof r[0]; k++)
			if (r[k].f7 == f7 && r[k].f3 == f3)
				op = r[k].op;
		if (op == RV_UNDEF)
			return 0;
		i->rd = (uint8_t)rd, i->rs1 = (uint8_t)rs1, i->rs2 = (uint8_t)rs2;
		break;
	}
	case 0x0F:
		if (f3 == 0) {
			op = RV_FENCE;
			i->imm = (int32_t)(w >> 20 & 0xFFu);
		} else if (f3 == 1) {
			op = RV_FENCE_I;
		} else
			return 0;
		break;
	case 0x73:
		if (f3 == 0) {
			if (w == 0x00000073u)
				op = RV_ECALL;
			else if (w == 0x00100073u)
				op = RV_EBREAK;
			else if (w == 0x30200073u)
				op = RV_MRET;
			else if (w == 0x10500073u)
				op = RV_WFI;
			else
				return 0;
			break;
		}
		if (f3 == 4)
			return 0;
		{
			static const uint8_t cs[8] = {0, RV_CSRRW, RV_CSRRS, RV_CSRRC, 0, RV_CSRRWI, RV_CSRRSI,
						      RV_CSRRCI};
			op = cs[f3];
		}
		i->rd = (uint8_t)rd;
		i->csr = (uint16_t)imm12;
		if (f3 >= 5)
			i->imm = (int32_t)rs1;
		else
			i->rs1 = (uint8_t)rs1;
		break;
	case 0x2F: {
		static const struct { uint8_t f5, op; } am[] = {
			{0x02, RV_LR_W}, {0x03, RV_SC_W}, {0x01, RV_AMOSWAP}, {0x00, RV_AMOADD},
			{0x04, RV_AMOXOR}, {0x0C, RV_AMOAND}, {0x08, RV_AMOOR}, {0x10, RV_AMOMIN},
			{0x14, RV_AMOMAX}, {0x18, RV_AMOMINU}, {0x1C, RV_AMOMAXU},
		};
		if (f3 != 2)
			return 0;
		for (size_t k = 0; k < sizeof am / sizeof am[0]; k++)
			if (am[k].f5 == f7 >> 2)
				op = am[k].op;
		if (op == RV_UNDEF || (op == RV_LR_W && rs2))
			return 0;
		i->rd = (uint8_t)rd, i->rs1 = (uint8_t)rs1, i->rs2 = (uint8_t)rs2;
		i->aqrl = (uint8_t)(f7 & 3);
		break;
	}
	default:
		return 0;
	}
	i->op = (uint8_t)op;
	i->ext = ops[op].ext;
	return 1;
}

int rv_decode(uint32_t word, struct rv_insn *i)
{
	memset(i, 0, sizeof *i);
	if (!rv_is32((uint16_t)word)) {
		int cop;
		i->size = 2;
		i->enc = word & 0xFFFFu;
		i->base = rv_expand((uint16_t)word, &cop);
		if (!i->base)
			return 0;
		int ok = decode_base(i->base, i);
		i->cop = (uint8_t)cop;
		return ok ? 2 : 0;
	}
	i->size = 4;
	i->enc = i->base = word;
	if ((word & 0x1F) == 0x1F)
		return 0;   /* 48 bits and longer: no such instruction here */
	if (!decode_base(word, i)) {
		uint8_t size = i->size;
		uint32_t enc = i->enc;
		memset(i, 0, sizeof *i);
		i->size = size;
		i->enc = i->base = enc;
		return 0;
	}
	return 4;
}

int rv_has(const struct rv_insn *i, unsigned flags)
{
	if (i->op == RV_UNDEF)
		return 0;
	if (i->ext == RVX_A && (flags & RV_NO_A))
		return 0;
	if (i->ext == RVX_ZB && !(flags & RV_ZB))
		return 0;
	if (i->ext == RVX_M && (flags & RV_NO_M))
		return 0;
	if ((flags & RV_E) && (i->rd > 15 || i->rs1 > 15 || i->rs2 > 15))
		return 0;
	return 1;
}

/* ---- cycles (§3.3) ------------------------------------------------------------------ */

static int is_branch(int op)
{
	return op >= RV_BEQ && op <= RV_BGEU;
}

static int is_load(int op)
{
	return op >= RV_LB && op <= RV_LHU;
}

static int is_div(int op)
{
	return op >= RV_DIV && op <= RV_REMU;
}

static int is_amo(int op)
{
	return op >= RV_AMOSWAP && op <= RV_AMOMAXU;
}

unsigned rv_cycles(const struct rv_insn *i, int timing)
{
	int op = i->op;
	if (op == RV_ECALL || op == RV_EBREAK || op == RV_UNDEF)
		return 0;   /* their trap entry is counted */
	if (timing == RV_TIMING_C3) {
		if (op == RV_JAL || op == RV_JALR || op == RV_MRET)
			return 3;
		if (is_load(op) || (op >= RV_MUL && op <= RV_MULHU))
			return 2;
		return is_div(op) ? 34 : 1;
	}
	if (op == RV_JAL || op == RV_JALR || op == RV_MRET)
		return 2;
	if (is_div(op))
		return 18;
	/* Hazard3: a write to a PMP CSR takes 3 (its documentation, §3.3) */
	if (op >= RV_CSRRW && op <= RV_CSRRCI && i->csr >= RV_CSR_PMPCFG0 && i->csr < RV_CSR_PMPADDR0 + 16 &&
	    (op == RV_CSRRW || op == RV_CSRRWI || (op < RV_CSRRWI ? i->rs1 != 0 : i->imm != 0)))
		return 3;
	return is_amo(op) ? 4 : 1;
}

unsigned rv_cycles_max(const struct rv_insn *i, int timing)
{
	int op = i->op;
	unsigned n = rv_cycles(i, timing);
	if (timing == RV_TIMING_C3)
		return is_branch(op) ? 3 : n;
	if (is_branch(op))
		return 2 + RV_UNALIGNED_JUMP_CYCLES;
	if (op == RV_JAL || op == RV_JALR || op == RV_MRET)
		return n + RV_UNALIGNED_JUMP_CYCLES;
	return op == RV_DIV || op == RV_REM ? 19 : n;
}

unsigned rv_trap_cycles(int timing)
{
	return timing == RV_TIMING_C3 ? 4 : 3;
}

int rv_uses_early(const struct rv_insn *i, unsigned r)
{
	if (!r)
		return 0;
	if (i->rs1 == r)
		return 1;
	return i->rs2 == r && !(i->op >= RV_SB && i->op <= RV_SW);
}

/* ---- the text (§9) ---------------------------------------------------------------------- */

/* llvm-objdump's immediates: 0x5, -0x5. */
static void imm_text(char *buf, size_t n, int32_t v)
{
	if (v < 0)
		snprintf(buf, n, "-0x%" PRIx32, (uint32_t)0 - (uint32_t)v);
	else
		snprintf(buf, n, "0x%" PRIx32, (uint32_t)v);
}

static void csr_text(char *buf, size_t n, unsigned csr)
{
	const char *name = rv_csr_name(csr);
	if (name)
		snprintf(buf, n, "%s", name);
	else
		snprintf(buf, n, "0x%x", csr);
}

static void fence_set(char *buf, unsigned bits)
{
	static const char l[] = "iorw";
	int k = 0;
	for (int b = 0; b < 4; b++)
		if (bits & (8u >> b))
			buf[k++] = l[b];
	if (!k)
		buf[k++] = '0';
	buf[k] = '\0';
}

static void text_c(const struct rv_insn *i, uint32_t pc, struct rv_text *t)
{
	static const char *const names[RVC__COUNT] = {
		"", "c.addi4spn", "c.lw", "c.sw", "c.nop", "c.addi", "c.jal", "c.li", "c.addi16sp", "c.lui",
		"c.srli", "c.srai", "c.andi", "c.sub", "c.xor", "c.or", "c.and", "c.j", "c.beqz", "c.bnez",
		"c.slli", "c.lwsp", "c.jr", "c.mv", "c.ebreak", "c.jalr", "c.add", "c.swsp",
	};
	const char *rd = rv_reg_name(i->rd), *rs1 = rv_reg_name(i->rs1), *rs2 = rv_reg_name(i->rs2);
	char im[16];
	size_t n = sizeof t->ops;
	imm_text(im, sizeof im, i->imm);
	snprintf(t->mnem, sizeof t->mnem, "%s", names[i->cop]);
	switch (i->cop) {
	case RVC_ADDI4SPN: snprintf(t->ops, n, "%s, sp, %s", rd, im); break;
	case RVC_LW: case RVC_LWSP: snprintf(t->ops, n, "%s, %s(%s)", rd, im, rs1); break;
	case RVC_SW: case RVC_SWSP: snprintf(t->ops, n, "%s, %s(%s)", rs2, im, rs1); break;
	case RVC_NOP:
		if (i->imm)
			snprintf(t->ops, n, "%s", im);
		break;
	case RVC_ADDI: case RVC_LI: case RVC_ANDI: case RVC_ADDI16SP: case RVC_SRLI: case RVC_SRAI:
	case RVC_SLLI:
		snprintf(t->ops, n, "%s, %s", rd, im);
		break;
	case RVC_LUI: snprintf(t->ops, n, "%s, 0x%" PRIx32, rd, (uint32_t)i->imm); break;
	case RVC_JAL: case RVC_J: snprintf(t->ops, n, "0x%" PRIx32, pc + (uint32_t)i->imm); break;
	case RVC_BEQZ: case RVC_BNEZ: snprintf(t->ops, n, "%s, 0x%" PRIx32, rs1, pc + (uint32_t)i->imm); break;
	case RVC_SUB: case RVC_XOR: case RVC_OR: case RVC_AND: case RVC_MV: case RVC_ADD:
		snprintf(t->ops, n, "%s, %s", rd, rs2);
		break;
	case RVC_JR: case RVC_JALR: snprintf(t->ops, n, "%s", rs1); break;
	default: break;
	}
}

void rv_text(const struct rv_insn *i, uint32_t pc, struct rv_text *t)
{
	memset(t, 0, sizeof *t);
	if (i->cop != RVC_NONE) {
		text_c(i, pc, t);
		return;
	}
	const char *rd = rv_reg_name(i->rd), *rs1 = rv_reg_name(i->rs1), *rs2 = rv_reg_name(i->rs2);
	char im[16], cs[16];
	size_t n = sizeof t->ops;
	imm_text(im, sizeof im, i->imm);
	snprintf(t->mnem, sizeof t->mnem, "%s", ops[i->op].name);
	switch (ops[i->op].fmt) {
	case F_U: snprintf(t->ops, n, "%s, 0x%" PRIx32, rd, (uint32_t)i->imm); break;
	case F_J: snprintf(t->ops, n, "%s, 0x%" PRIx32, rd, pc + (uint32_t)i->imm); break;
	case F_JALR: case F_L: snprintf(t->ops, n, "%s, %s(%s)", rd, im, rs1); break;
	case F_S: snprintf(t->ops, n, "%s, %s(%s)", rs2, im, rs1); break;
	case F_B: snprintf(t->ops, n, "%s, %s, 0x%" PRIx32, rs1, rs2, pc + (uint32_t)i->imm); break;
	case F_I: case F_SH: snprintf(t->ops, n, "%s, %s, %s", rd, rs1, im); break;
	case F_R:
		if (i->op == RV_PACK && !i->rs2) {   /* Zbb's name for it */
			snprintf(t->mnem, sizeof t->mnem, "zext.h");
			snprintf(t->ops, n, "%s, %s", rd, rs1);
		} else
			snprintf(t->ops, n, "%s, %s, %s", rd, rs1, rs2);
		break;
	case F_R1: snprintf(t->ops, n, "%s, %s", rd, rs1); break;
	case F_FENCE: {
		char p[8], q[8];
		fence_set(p, (unsigned)i->imm >> 4);
		fence_set(q, (unsigned)i->imm & 15);
		snprintf(t->ops, n, "%s, %s", p, q);
		break;
	}
	case F_CSR:
		csr_text(cs, sizeof cs, i->csr);
		snprintf(t->ops, n, "%s, %s, %s", rd, cs, rs1);
		break;
	case F_CSRI:
		csr_text(cs, sizeof cs, i->csr);
		snprintf(t->ops, n, "%s, %s, %s", rd, cs, im);
		break;
	case F_LR: case F_AMO: {
		static const char *const sfx[4] = {"", ".rl", ".aq", ".aqrl"};
		snprintf(t->mnem, sizeof t->mnem, "%s%s", ops[i->op].name, sfx[i->aqrl & 3]);
		if (ops[i->op].fmt == F_LR)
			snprintf(t->ops, n, "%s, (%s)", rd, rs1);
		else
			snprintf(t->ops, n, "%s, %s, (%s)", rd, rs2, rs1);
		break;
	}
	default: break;
	}
}

void rv_text_line(const struct rv_insn *i, uint32_t pc, char *buf, size_t n)
{
	struct rv_text t;
	rv_text(i, pc, &t);
	if (t.ops[0])
		snprintf(buf, n, "%s %s", t.mnem, t.ops);
	else
		snprintf(buf, n, "%s", t.mnem);
}
