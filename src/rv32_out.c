/* The RV32 backend's output (docs/rv32.md §2, §6.12, §8, §9): the encoder,
 * the table of compressed forms and the pass that chooses them, branch
 * relaxation, layout, the records, the write hook's side table and the
 * listing's instructions. Every encoding is decoded again with rv_decode
 * and must be an instruction the part's core has (rv_has) that encodes
 * back to the same bits; a mismatch is a compiler bug (an assertion). */

#include "rv32_impl.h"
#include "esp_image.h"
#include "diag.h"
#include "link.h"

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

/* ---- the encoder --------------------------------------------------------------------- */

static uint32_t r_type(uint32_t f7, int rs2, int rs1, uint32_t f3, int rd, uint32_t opc)
{
	return f7 << 25 | (uint32_t)(rs2 & 31) << 20 | (uint32_t)(rs1 & 31) << 15 | f3 << 12 |
	       (uint32_t)(rd & 31) << 7 | opc;
}

static uint32_t i_type(int32_t imm, int rs1, uint32_t f3, int rd, uint32_t opc)
{
	return ((uint32_t)imm & 0xFFF) << 20 | (uint32_t)(rs1 & 31) << 15 | f3 << 12 | (uint32_t)(rd & 31) << 7 | opc;
}

static uint32_t s_type(int32_t imm, int rs2, int rs1, uint32_t f3)
{
	uint32_t u = (uint32_t)imm;
	return (u >> 5 & 0x7F) << 25 | (uint32_t)(rs2 & 31) << 20 | (uint32_t)(rs1 & 31) << 15 | f3 << 12 |
	       (u & 31) << 7 | 0x23;
}

static uint32_t b_type(int32_t off, int rs2, int rs1, uint32_t f3)
{
	uint32_t u = (uint32_t)off;
	return (u >> 12 & 1) << 31 | (u >> 5 & 0x3F) << 25 | (uint32_t)(rs2 & 31) << 20 |
	       (uint32_t)(rs1 & 31) << 15 | f3 << 12 | (u >> 1 & 15) << 8 | (u >> 11 & 1) << 7 | 0x63;
}

static uint32_t j_type(int32_t off, int rd)
{
	uint32_t u = (uint32_t)off;
	return (u >> 20 & 1) << 31 | (u >> 1 & 0x3FF) << 21 | (u >> 11 & 1) << 20 | (u >> 12 & 0xFF) << 12 |
	       (uint32_t)(rd & 31) << 7 | 0x6F;
}

uint32_t rv32_encode(int op, int rd, int rs1, int rs2, int32_t imm, unsigned csr)
{
	switch (op) {
	case RV_LUI: return ((uint32_t)imm & 0xFFFFF) << 12 | (uint32_t)rd << 7 | 0x37;
	case RV_AUIPC: return ((uint32_t)imm & 0xFFFFF) << 12 | (uint32_t)rd << 7 | 0x17;
	case RV_JAL:
		if (imm < -(1 << 20) || imm >= (1 << 20) || (imm & 1))
			return 0;
		return j_type(imm, rd);
	case RV_JALR: return rv_simm12(imm) ? i_type(imm, rs1, 0, rd, 0x67) : 0;
	case RV_BEQ: case RV_BNE: case RV_BLT: case RV_BGE: case RV_BLTU: case RV_BGEU: {
		static const uint8_t f3[] = {0, 1, 4, 5, 6, 7};
		if (imm < -4096 || imm > 4094 || (imm & 1))
			return 0;
		return b_type(imm, rs2, rs1, f3[op - RV_BEQ]);
	}
	case RV_LB: case RV_LH: case RV_LW: case RV_LBU: case RV_LHU: {
		static const uint8_t f3[] = {0, 1, 2, 4, 5};
		return rv_simm12(imm) ? i_type(imm, rs1, f3[op - RV_LB], rd, 0x03) : 0;
	}
	case RV_SB: case RV_SH: case RV_SW:
		return rv_simm12(imm) ? s_type(imm, rs2, rs1, (uint32_t)(op - RV_SB)) : 0;
	case RV_ADDI: case RV_SLTI: case RV_SLTIU: case RV_XORI: case RV_ORI: case RV_ANDI: {
		static const uint8_t f3[] = {0, 2, 3, 4, 6, 7};
		return rv_simm12(imm) ? i_type(imm, rs1, f3[op - RV_ADDI], rd, 0x13) : 0;
	}
	case RV_SLLI: return imm >= 0 && imm < 32 ? r_type(0, imm, rs1, 1, rd, 0x13) : 0;
	case RV_SRLI: return imm >= 0 && imm < 32 ? r_type(0, imm, rs1, 5, rd, 0x13) : 0;
	case RV_SRAI: return imm >= 0 && imm < 32 ? r_type(0x20, imm, rs1, 5, rd, 0x13) : 0;
	case RV_ADD: return r_type(0, rs2, rs1, 0, rd, 0x33);
	case RV_SUB: return r_type(0x20, rs2, rs1, 0, rd, 0x33);
	case RV_SLL: return r_type(0, rs2, rs1, 1, rd, 0x33);
	case RV_SLT: return r_type(0, rs2, rs1, 2, rd, 0x33);
	case RV_SLTU: return r_type(0, rs2, rs1, 3, rd, 0x33);
	case RV_XOR: return r_type(0, rs2, rs1, 4, rd, 0x33);
	case RV_SRL: return r_type(0, rs2, rs1, 5, rd, 0x33);
	case RV_SRA: return r_type(0x20, rs2, rs1, 5, rd, 0x33);
	case RV_OR: return r_type(0, rs2, rs1, 6, rd, 0x33);
	case RV_AND: return r_type(0, rs2, rs1, 7, rd, 0x33);
	case RV_FENCE: return ((uint32_t)imm & 0xFF) << 20 | 0x0F;
	case RV_FENCE_I: return 0x0000100F;
	case RV_ECALL: return 0x00000073;
	case RV_EBREAK: return 0x00100073;
	case RV_MRET: return 0x30200073;
	case RV_WFI: return 0x10500073;
	case RV_CSRRW: case RV_CSRRS: case RV_CSRRC:
		return (uint32_t)csr << 20 | (uint32_t)(rs1 & 31) << 15 | (uint32_t)(op - RV_CSRRW + 1) << 12 |
		       (uint32_t)rd << 7 | 0x73;
	case RV_CSRRWI: case RV_CSRRSI: case RV_CSRRCI:
		if (imm < 0 || imm > 31)
			return 0;
		return (uint32_t)csr << 20 | (uint32_t)imm << 15 | (uint32_t)(op - RV_CSRRWI + 5) << 12 |
		       (uint32_t)rd << 7 | 0x73;
	case RV_MUL: case RV_MULH: case RV_MULHSU: case RV_MULHU: case RV_DIV: case RV_DIVU: case RV_REM:
	case RV_REMU:
		return r_type(1, rs2, rs1, (uint32_t)(op - RV_MUL), rd, 0x33);
	case RV_LR_W: return r_type(0x02 << 2, 0, rs1, 2, rd, 0x2F);
	case RV_SC_W: return r_type(0x03 << 2, rs2, rs1, 2, rd, 0x2F);
	case RV_AMOSWAP: case RV_AMOADD: case RV_AMOXOR: case RV_AMOAND: case RV_AMOOR: case RV_AMOMIN:
	case RV_AMOMAX: case RV_AMOMINU: case RV_AMOMAXU: {
		static const uint8_t f5[] = {0x01, 0x00, 0x04, 0x0C, 0x08, 0x10, 0x14, 0x18, 0x1C};
		return r_type((uint32_t)f5[op - RV_AMOSWAP] << 2, rs2, rs1, 2, rd, 0x2F);
	}
	case RV_SH1ADD: return r_type(0x10, rs2, rs1, 2, rd, 0x33);
	case RV_SH2ADD: return r_type(0x10, rs2, rs1, 4, rd, 0x33);
	case RV_SH3ADD: return r_type(0x10, rs2, rs1, 6, rd, 0x33);
	case RV_ANDN: return r_type(0x20, rs2, rs1, 7, rd, 0x33);
	case RV_ORN: return r_type(0x20, rs2, rs1, 6, rd, 0x33);
	case RV_XNOR: return r_type(0x20, rs2, rs1, 4, rd, 0x33);
	case RV_CLZ: return i_type(0x600, rs1, 1, rd, 0x13);
	case RV_CTZ: return i_type(0x601, rs1, 1, rd, 0x13);
	case RV_CPOP: return i_type(0x602, rs1, 1, rd, 0x13);
	case RV_SEXT_B: return i_type(0x604, rs1, 1, rd, 0x13);
	case RV_SEXT_H: return i_type(0x605, rs1, 1, rd, 0x13);
	case RV_MAX: return r_type(0x05, rs2, rs1, 6, rd, 0x33);
	case RV_MAXU: return r_type(0x05, rs2, rs1, 7, rd, 0x33);
	case RV_MIN: return r_type(0x05, rs2, rs1, 4, rd, 0x33);
	case RV_MINU: return r_type(0x05, rs2, rs1, 5, rd, 0x33);
	case RV_ROL: return r_type(0x30, rs2, rs1, 1, rd, 0x33);
	case RV_ROR: return r_type(0x30, rs2, rs1, 5, rd, 0x33);
	case RV_RORI: return imm >= 0 && imm < 32 ? r_type(0x30, imm, rs1, 5, rd, 0x13) : 0;
	case RV_ORC_B: return i_type(0x287, rs1, 5, rd, 0x13);
	case RV_REV8: return i_type(0x698, rs1, 5, rd, 0x13);
	case RV_BCLR: return r_type(0x24, rs2, rs1, 1, rd, 0x33);
	case RV_BCLRI: return imm >= 0 && imm < 32 ? r_type(0x24, imm, rs1, 1, rd, 0x13) : 0;
	case RV_BEXT: return r_type(0x24, rs2, rs1, 5, rd, 0x33);
	case RV_BEXTI: return imm >= 0 && imm < 32 ? r_type(0x24, imm, rs1, 5, rd, 0x13) : 0;
	case RV_BINV: return r_type(0x34, rs2, rs1, 1, rd, 0x33);
	case RV_BINVI: return imm >= 0 && imm < 32 ? r_type(0x34, imm, rs1, 1, rd, 0x13) : 0;
	case RV_BSET: return r_type(0x14, rs2, rs1, 1, rd, 0x33);
	case RV_BSETI: return imm >= 0 && imm < 32 ? r_type(0x14, imm, rs1, 1, rd, 0x13) : 0;
	case RV_PACK: return r_type(0x04, rs2, rs1, 4, rd, 0x33);
	case RV_PACKH: return r_type(0x04, rs2, rs1, 7, rd, 0x33);
	case RV_BREV8: return i_type(0x687, rs1, 5, rd, 0x13);
	case RV_ZIP: return i_type(0x08F, rs1, 1, rd, 0x13);
	case RV_UNZIP: return i_type(0x08F, rs1, 5, rd, 0x13);
	default: return 0;
	}
}

/* ---- the compressed forms (docs/rv32.md §6.12) -------------------------------------------- */

/* The table: each RV32C form, the base instruction it abbreviates, and
 * the registers and immediates it reaches. rv32_cform_of walks it; a row
 * says in words what match() and enc() below test and build. */
enum {
	CF_ADDI4SPN, CF_LW, CF_SW, CF_NOP, CF_ADDI, CF_JAL, CF_LI, CF_ADDI16SP, CF_LUI, CF_SRLI, CF_SRAI,
	CF_ANDI, CF_SUB, CF_XOR, CF_OR, CF_AND, CF_J, CF_BEQZ, CF_BNEZ, CF_SLLI, CF_LWSP, CF_JR, CF_MV,
	CF_EBREAK, CF_JALR, CF_ADD, CF_SWSP, CF__COUNT
};

static const struct {
	const char *name;
	uint8_t op;               /* the base instruction */
	const char *reach;
} cforms[CF__COUNT] = {
	[CF_ADDI4SPN] = {"c.addi4spn", RV_ADDI, "rd x8-x15, rs1 sp, imm 4..1020 in fours"},
	[CF_LW] = {"c.lw", RV_LW, "rd, rs1 x8-x15, offset 0..124 in fours"},
	[CF_SW] = {"c.sw", RV_SW, "rs2, rs1 x8-x15, offset 0..124 in fours"},
	[CF_NOP] = {"c.nop", RV_ADDI, "addi zero, zero, 0"},
	[CF_ADDI] = {"c.addi", RV_ADDI, "rd = rs1, not zero, imm -32..31, not 0"},
	[CF_JAL] = {"c.jal", RV_JAL, "rd ra, offset -2048..2046"},
	[CF_LI] = {"c.li", RV_ADDI, "rd not zero, rs1 zero, imm -32..31"},
	[CF_ADDI16SP] = {"c.addi16sp", RV_ADDI, "rd = rs1 = sp, imm -512..496 in sixteens, not 0"},
	[CF_LUI] = {"c.lui", RV_LUI, "rd not zero or sp, imm 1..31 or 0xfffe0..0xfffff"},
	[CF_SRLI] = {"c.srli", RV_SRLI, "rd = rs1 x8-x15, shift 1..31"},
	[CF_SRAI] = {"c.srai", RV_SRAI, "rd = rs1 x8-x15, shift 1..31"},
	[CF_ANDI] = {"c.andi", RV_ANDI, "rd = rs1 x8-x15, imm -32..31"},
	[CF_SUB] = {"c.sub", RV_SUB, "rd = rs1, rs2 x8-x15"},
	[CF_XOR] = {"c.xor", RV_XOR, "rd = rs1 (or rs2), the other x8-x15"},
	[CF_OR] = {"c.or", RV_OR, "rd = rs1 (or rs2), the other x8-x15"},
	[CF_AND] = {"c.and", RV_AND, "rd = rs1 (or rs2), the other x8-x15"},
	[CF_J] = {"c.j", RV_JAL, "rd zero, offset -2048..2046"},
	[CF_BEQZ] = {"c.beqz", RV_BEQ, "rs1 x8-x15, rs2 zero, offset -256..254"},
	[CF_BNEZ] = {"c.bnez", RV_BNE, "rs1 x8-x15, rs2 zero, offset -256..254"},
	[CF_SLLI] = {"c.slli", RV_SLLI, "rd = rs1 not zero, shift 1..31"},
	[CF_LWSP] = {"c.lwsp", RV_LW, "rd not zero, rs1 sp, offset 0..252 in fours"},
	[CF_JR] = {"c.jr", RV_JALR, "rd zero, rs1 not zero, offset 0"},
	[CF_MV] = {"c.mv", RV_ADD, "rd not zero, rs1 zero, rs2 not zero"},
	[CF_EBREAK] = {"c.ebreak", RV_EBREAK, ""},
	[CF_JALR] = {"c.jalr", RV_JALR, "rd ra, rs1 not zero, offset 0"},
	[CF_ADD] = {"c.add", RV_ADD, "rd = rs1 (or rs2) not zero, the other not zero"},
	[CF_SWSP] = {"c.swsp", RV_SW, "rs1 sp, offset 0..252 in fours"},
};

unsigned rv32_cforms(void)
{
	return CF__COUNT;
}

const char *rv32_cform_name(unsigned k)
{
	return k < CF__COUNT ? cforms[k].name : "?";
}

static int c8(int r)
{
	return r >= 8 && r <= 15;
}

static int imm6(int32_t v)
{
	return v >= -32 && v <= 31;
}

/* Does form k abbreviate the instruction? */
static int cmatch(int k, int rd, int rs1, int rs2, int32_t imm)
{
	switch (k) {
	case CF_ADDI4SPN: return c8(rd) && rs1 == X_SP && imm > 0 && imm < 1024 && !(imm & 3);
	case CF_LW: return c8(rd) && c8(rs1) && imm >= 0 && imm <= 124 && !(imm & 3);
	case CF_SW: return c8(rs2) && c8(rs1) && imm >= 0 && imm <= 124 && !(imm & 3);
	case CF_NOP: return !rd && !rs1 && !imm;
	case CF_ADDI: return rd && rd == rs1 && imm && imm6(imm);
	case CF_JAL: return rd == X_RA && imm >= -2048 && imm <= 2046 && !(imm & 1);
	case CF_LI: return rd && !rs1 && imm6(imm);
	case CF_ADDI16SP: return rd == X_SP && rs1 == X_SP && imm && imm >= -512 && imm <= 496 && !(imm & 15);
	case CF_LUI: return rd && rd != X_SP && ((imm >= 1 && imm <= 31) || (imm >= 0xFFFE0 && imm <= 0xFFFFF));
	case CF_SRLI: case CF_SRAI: return c8(rd) && rd == rs1 && imm >= 1 && imm <= 31;
	case CF_ANDI: return c8(rd) && rd == rs1 && imm6(imm);
	case CF_SUB: return c8(rd) && rd == rs1 && c8(rs2);
	case CF_XOR: case CF_OR: case CF_AND:
		return c8(rd) && c8(rs1) && c8(rs2) && (rd == rs1 || rd == rs2);
	case CF_J: return !rd && imm >= -2048 && imm <= 2046 && !(imm & 1);
	case CF_BEQZ: case CF_BNEZ: return c8(rs1) && !rs2 && imm >= -256 && imm <= 254 && !(imm & 1);
	case CF_SLLI: return rd && rd == rs1 && imm >= 1 && imm <= 31;
	case CF_LWSP: return rd && rs1 == X_SP && imm >= 0 && imm <= 252 && !(imm & 3);
	case CF_JR: return !rd && rs1 && !imm;
	case CF_MV: return rd && !rs1 && rs2;
	case CF_EBREAK: return 1;
	case CF_JALR: return rd == X_RA && rs1 && !imm;
	case CF_ADD: return rd && rs1 && rs2 && (rd == rs1 || rd == rs2);
	case CF_SWSP: return rs1 == X_SP && imm >= 0 && imm <= 252 && !(imm & 3);
	default: return 0;
	}
}

static uint16_t cj_imm(int32_t off)
{
	uint32_t u = (uint32_t)off;
	return (uint16_t)((u >> 11 & 1) << 12 | (u >> 4 & 1) << 11 | (u >> 8 & 3) << 9 | (u >> 10 & 1) << 8 |
			  (u >> 6 & 1) << 7 | (u >> 7 & 1) << 6 | (u >> 1 & 7) << 3 | (u >> 5 & 1) << 2);
}

/* Form k's encoding of the instruction (cmatch said it has one). */
static uint16_t cenc(int k, int rd, int rs1, int rs2, int32_t imm)
{
	uint32_t u = (uint32_t)imm;
	switch (k) {
	case CF_ADDI4SPN:
		return (uint16_t)((u >> 4 & 3) << 11 | (u >> 6 & 15) << 7 | (u >> 2 & 1) << 6 | (u >> 3 & 1) << 5 |
				  (uint32_t)(rd - 8) << 2);
	case CF_LW: case CF_SW:
		return (uint16_t)((k == CF_LW ? 2u : 6u) << 13 | (u >> 3 & 7) << 10 | (uint32_t)(rs1 - 8) << 7 |
				  (u >> 2 & 1) << 6 | (u >> 6 & 1) << 5 | (uint32_t)((k == CF_LW ? rd : rs2) - 8) << 2);
	case CF_NOP: return 0x0001;
	case CF_ADDI: case CF_LI:
		return (uint16_t)((k == CF_LI ? 2u : 0u) << 13 | (u >> 5 & 1) << 12 | (uint32_t)rd << 7 | (u & 31) << 2 | 1);
	case CF_JAL: return (uint16_t)(1u << 13 | cj_imm(imm) | 1);
	case CF_J: return (uint16_t)(5u << 13 | cj_imm(imm) | 1);
	case CF_ADDI16SP:
		return (uint16_t)(3u << 13 | (u >> 9 & 1) << 12 | 2u << 7 | (u >> 4 & 1) << 6 | (u >> 6 & 1) << 5 |
				  (u >> 7 & 3) << 3 | (u >> 5 & 1) << 2 | 1);
	case CF_LUI: return (uint16_t)(3u << 13 | (u >> 5 & 1) << 12 | (uint32_t)rd << 7 | (u & 31) << 2 | 1);
	case CF_SRLI: case CF_SRAI:
		return (uint16_t)(4u << 13 | (k == CF_SRAI ? 1u : 0u) << 10 | (uint32_t)(rd - 8) << 7 | (u & 31) << 2 | 1);
	case CF_ANDI:
		return (uint16_t)(4u << 13 | (u >> 5 & 1) << 12 | 2u << 10 | (uint32_t)(rd - 8) << 7 | (u & 31) << 2 | 1);
	case CF_SUB: case CF_XOR: case CF_OR: case CF_AND: {
		int other = k == CF_SUB || rd == rs1 ? rs2 : rs1;
		return (uint16_t)(4u << 13 | 3u << 10 | (uint32_t)(rd - 8) << 7 | (uint32_t)(k - CF_SUB) << 5 |
				  (uint32_t)(other - 8) << 2 | 1);
	}
	case CF_BEQZ: case CF_BNEZ:
		return (uint16_t)((k == CF_BEQZ ? 6u : 7u) << 13 | (u >> 8 & 1) << 12 | (u >> 3 & 3) << 10 |
				  (uint32_t)(rs1 - 8) << 7 | (u >> 6 & 3) << 5 | (u >> 1 & 3) << 3 | (u >> 5 & 1) << 2 | 1);
	case CF_SLLI: return (uint16_t)((uint32_t)rd << 7 | (u & 31) << 2 | 2);
	case CF_LWSP:
		return (uint16_t)(2u << 13 | (u >> 5 & 1) << 12 | (uint32_t)rd << 7 | (u >> 2 & 7) << 4 | (u >> 6 & 3) << 2 | 2);
	case CF_JR: return (uint16_t)(4u << 13 | (uint32_t)rs1 << 7 | 2);
	case CF_MV: return (uint16_t)(4u << 13 | (uint32_t)rd << 7 | (uint32_t)rs2 << 2 | 2);
	case CF_EBREAK: return 0x9002;
	case CF_JALR: return (uint16_t)(4u << 13 | 1u << 12 | (uint32_t)rs1 << 7 | 2);
	case CF_ADD: return (uint16_t)(4u << 13 | 1u << 12 | (uint32_t)rd << 7 | (uint32_t)(rd == rs1 ? rs2 : rs1) << 2 | 2);
	case CF_SWSP: return (uint16_t)(6u << 13 | (u >> 2 & 15) << 9 | (u >> 6 & 3) << 7 | (uint32_t)rs2 << 2 | 2);
	default: return 0;
	}
}

int rv32_cform_of(int op, int rd, int rs1, int rs2, int32_t imm)
{
	for (int k = 0; k < CF__COUNT; k++)
		if (cforms[k].op == op && cmatch(k, rd, rs1, rs2, imm))
			return k;
	return -1;
}

uint16_t rv32_compress(int op, int rd, int rs1, int rs2, int32_t imm)
{
	int k = rv32_cform_of(op, rd, rs1, rs2, imm);
	return k < 0 ? 0 : cenc(k, rd, rs1, rs2, imm);
}

/* ---- layout ------------------------------------------------------------------------------- */

static int inv_branch(int op)
{
	switch (op) {
	case RV_BEQ: return RV_BNE;
	case RV_BNE: return RV_BEQ;
	case RV_BLT: return RV_BGE;
	case RV_BGE: return RV_BLT;
	case RV_BLTU: return RV_BGEU;
	default: return RV_BLTU;
	}
}

/* A branch on rs1, zero or zero, rs2 as c.beqz/c.bnez takes it: the
 * register, or -1. */
static int cb_reg(const struct thumb_mi *m)
{
	if (m->op != RV_BEQ && m->op != RV_BNE)
		return -1;
	if (!m->rm && c8(m->rn))
		return m->rn;
	if (!m->rn && c8(m->rm))
		return m->rm;
	return -1;
}

static uint32_t mi_size(const struct thumb *T, const struct thumb_mi *m)
{
	(void)T;
	switch (m->kind) {
	case TK_OP: return m->sh ? 2 : 4;
	case TK_B: return m->far == 0 ? 2 : m->far == 1 ? 4 : 8;
	case TK_BL: return m->far == 0 ? 2 : m->far == 1 ? 4 : 8;
	case TK_LIT: return 8;
	case TK_WORD: return 4;
	default: return 0;
	}
}

static uint32_t lay_part(const struct thumb *T, struct thumb_fn *fn, uint32_t start)
{
	uint32_t pos = start;
	for (uint32_t k = 0; k < fn->nmi; k++) {
		fn->mi[k].addr = pos;
		pos += mi_size(T, &fn->mi[k]);
	}
	return pos;
}

static uint32_t label_addr(const struct thumb_fn *fn, uint32_t l)
{
	uint32_t k = fn->label_at[l];
	return k < fn->nmi ? fn->mi[k].addr : fn->addr + fn->size;
}

static uint32_t sym_addr(struct thumb *T, uint32_t s)
{
	const struct thumb_sym *y = &T->syms[s];
	const struct thumb_image *img = T->img;
	switch (y->kind) {
	case TS_FN: return img->fns[y->idx].addr;
	case TS_STATIC: return img->statics[y->idx].addr;
	case TS_DATALOAD: return img->data_load;
	case TS_RAMLOAD: return img->ramtext_load;
	case TS_RAMEND: return img->ramtext_start + img->ramtext_size;
	case TS_KEPTLOAD: return img->kept_load;
	case TS_GUARD: return T->guard_word[y->idx];   /* docs/security.md §10 */
	case TS_CSYM: {   /* a function of the linked C objects (docs/rv32.md §14) */
		uint32_t v = 0;
		const struct ir_func *f = y->idx < T->ir->nfuncs ? T->ir->funcs[y->idx] : NULL;
		if (img->clink && f && f->decl)
			link_symbol(img->clink, f->decl->name, &v);
		return v;
	}
	case TS_HOOK: return img->fns[y->idx].addr;   /* a library's gyr_trap (§15) */
	default: return y->idx;
	}
}

/* link_finish's lookup (docs/link.md §7): the address of the #[c_callback]
 * fn named name; no Thumb bit on RV32. */
static int c_callback_addr(void *ctx, const char *name, uint32_t *addr, int *thumb)
{
	const struct thumb_image *img = ctx;
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct ir_func *f = img->fns[i].ir;
		if (f && (f->flags & IRF_CCALLBACK) && f->decl && !strcmp(f->decl->name, name)) {
			*addr = img->fns[i].addr;
			*thumb = 0;
			return 0;
		}
	}
	return -1;
}

/* A library's address the C project's linker fills in (docs/rv32.md §15):
 * the auipc of a pc-relative pair, its symbol and the value added. */
static void lib_reloc(struct thumb *T, uint32_t at, uint32_t sym, uint32_t value)
{
	struct thumb_image *img = T->img;
	if (img->nrelocs == img->caprelocs) {
		uint32_t cap = img->caprelocs ? 2 * img->caprelocs : 64;
		struct thumb_reloc *r = arena_alloc(T->a, cap * sizeof *r);
		if (img->nrelocs)
			memcpy(r, img->relocs, img->nrelocs * sizeof *r);
		img->relocs = r;
		img->caprelocs = cap;
	}
	img->relocs[img->nrelocs++] = (struct thumb_reloc){at, sym, value};
}

/* Where the image's bytes of run address a are (a part in .ramtext is
 * loaded from flash). */
static uint32_t load_of(const struct thumb_image *img, uint32_t a)
{
	uint32_t x = thumb_ramtext_exec(img);
	if (img->ramtext_size && a >= x && a < x + img->ramtext_size)
		return img->ramtext_load + (a - x);
	return a;
}

/* Where image address a's bytes are in img->bytes (§2.1). */
static uint8_t *at_of(const struct thumb_image *img, uint32_t a)
{
	return img->bytes + thumb_image_off(img, a);
}

/* The region of MEMORY that holds a, or NULL. */
static const struct mf_region *region_at(const struct manifest *m, uint32_t a)
{
	for (uint32_t k = 0; k < m->nregions; k++)
		if (a >= m->regions[k].start && a - m->regions[k].start < m->regions[k].size)
			return &m->regions[k];
	return NULL;
}

/* A region that is r's bytes again (MIRRORS, docs/manifest.md §24.2) and
 * fetches instructions (exec) or not, or NULL. */
static const struct mf_region *mirror_of(const struct manifest *m, const struct mf_region *r, int exec)
{
	for (uint32_t k = 0; r && k < m->nregions; k++)
		if (m->regions[k].mirror && &m->regions[m->regions[k].mirror - 1] == r &&
		    !m->regions[k].exec == !exec)
			return &m->regions[k];
	return NULL;
}

static void put16(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)v;
	b[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *b, uint32_t v)
{
	put16(b, v);
	put16(b + 2, v >> 16);
}

/* Writes one instruction at run address pc, in its compressed form when c
 * (which must exist), after checking it against the simulator's decoder. */
static void emit(struct thumb *T, const struct thumb_fn *fn, uint32_t pc, int c, int op, int rd, int rs1,
		 int rs2, int32_t imm, unsigned csr)
{
	const struct thumb_image *img = T->img;
	uint32_t enc = rv32_encode(op, rd, rs1, rs2, imm, csr), w = enc;
	if (c) {
		/* its expansion is the instruction (a commutative one's operands
		 * may be the other way round) */
		w = rv32_compress(op, rd, rs1, rs2, imm);
		int cop = 0;
		uint32_t x = w ? rv_expand((uint16_t)w, &cop) : 0;
		if (!x || (x != enc && x != rv32_encode(op, rd, rs2, rs1, imm, csr))) {
			fprintf(stderr, "rv32: %s: %s has no compressed form here (x%d x%d x%d %d)\n", fn->name,
				rv_op_name(op), rd, rs1, rs2, imm);
			assert(!"rv32: a compressed form that does not expand to its instruction");
		}
	}
	struct rv_insn d;
	int n = rv_decode(w, &d);
	if (!enc || n != (c ? 2 : 4) || d.op != op || !rv_has(&d, img->rv) ||
	    (!c && rv32_encode(d.op, d.rd, d.rs1, d.rs2, d.imm, d.csr) != enc)) {
		fprintf(stderr, "rv32: %s at 0x%08x: %s does not encode (x%d x%d x%d %d csr 0x%x): 0x%08x decodes as %s\n",
			fn->name, pc, rv_op_name(op), rd, rs1, rs2, imm, csr, w, rv_op_name(d.op));
		assert(!"rv32: an instruction with fields its encoding cannot hold, or one the core lacks");
	}
	uint8_t *b = at_of(img, load_of(img, pc));
	if (c)
		put16(b, w);
	else
		put32(b, w);
}

/* The distance a jump or call needs: 0 the compressed form reaches, 1 the
 * base form, 2 beyond (a call) or the inverse branch over a jal. */
static int need_of(const struct thumb *T, const struct thumb_mi *m, int64_t d)
{
	int cmp = T->rvx->compress;
	if (m->kind == TK_BL) {
		if (cmp && !m->flags && d >= -2048 && d <= 2046)
			return 0;
		return d >= -(1 << 20) && d < (1 << 20) ? 1 : 2;
	}
	if (m->op == RV_JAL)
		return cmp && m->flags != 2 && d >= -2048 && d <= 2046 ? 0 : 1;
	if (cmp && cb_reg(m) >= 0 && d >= -256 && d <= 254)
		return 0;
	return d >= -4096 && d <= 4094 ? 1 : 2;
}

int rv_link(struct thumb *T)
{
	struct thumb_image *img = T->img;
	const struct rv32 *R = T->rvx;
	arena tmp = {0};
	uint32_t nf = img->nfns;
	for (uint32_t i = 0; i < nf; i++) {
		struct thumb_fn *fn = &img->fns[i];
		fn->label_at = arena_alloc(T->a, (fn->nlabels + 1) * sizeof *fn->label_at);
		for (uint32_t l = 0; l <= fn->nlabels; l++)
			fn->label_at[l] = fn->nmi;
		for (uint32_t k = 0; k < fn->nmi; k++) {
			struct thumb_mi *m = &fn->mi[k];
			if (m->kind == TK_LABEL)
				fn->label_at[m->target] = k;
			/* the compressed forms (§6.12): chosen once, by the table; jumps,
			 * branches and calls start at their shortest and grow below */
			if (m->kind == TK_OP)
				m->sh = (uint8_t)(R->compress && rv32_cform_of(m->op, m->rd, m->rn, m->rm, m->imm) >= 0);
			else if (m->kind == TK_B)
				m->far = (uint8_t)(m->flags == 2 || !R->compress || (m->op != RV_JAL && cb_reg(m) < 0) ? 1 : 0);
			else if (m->kind == TK_BL)
				m->far = (uint8_t)(R->compress && !m->flags ? 0 : 1);
		}
	}
	/* Iterate: lay out, grow what does not reach, until stable. */
	uint32_t end = 0;
	/* the trap entry: mtvec's base, whose low two bits are its mode, aligned
	 * to RISCV.vector_align (at least 4, docs/rv32.md §4) */
	uint32_t irq_part = R->irq_sym != UINT32_MAX ? T->syms[R->irq_sym].idx : UINT32_MAX;
	uint32_t irq_align = T->m->riscv.vector_align > 4 ? T->m->riscv.vector_align : 4;
	/* #[ram] code runs from SRAM's instruction window when SRAM has one
	 * (docs/rv32.md §8: the C3's iram is dram's bytes again) */
	const struct mf_region *sram = region_at(T->m, img->ramtext_start);
	const struct mf_region *xwin = sram && !sram->exec ? mirror_of(T->m, sram, 1) : NULL;
	img->ramtext_exec = xwin ? xwin->start + (img->ramtext_start - sram->start) : img->ramtext_start;
	/* the guards' handler is mtvec's base too when nothing else is (docs/security.md §10) */
	uint32_t guard_part = R->guard_sym != UINT32_MAX && irq_part == UINT32_MAX ? T->syms[R->guard_sym].idx
										       : UINT32_MAX;
	for (int round = 0;; round++) {
		uint32_t pos = img->base, rpos = img->ramtext_exec;
		for (uint32_t i = 0; i < nf; i++) {
			struct thumb_fn *fn = &img->fns[i];
			if (i == irq_part || i == guard_part)
				pos = align_up(pos, irq_align);
			if (fn->kind == THF_VECTORS)   /* the IMAGE_DEF block: words the boot ROM scans for */
				pos = align_up(pos, 4);
			if (fn->ram) {
				fn->addr = rpos;
				rpos = lay_part(T, fn, rpos);
				fn->size = rpos - fn->addr;
				continue;
			}
			fn->addr = pos;
			pos = lay_part(T, fn, pos);
			fn->size = pos - fn->addr;
		}
		end = pos;
		img->ramtext_size = align_up(rpos - img->ramtext_exec, T->guard ? T->guard : 4);
		int grew = 0;
		for (uint32_t i = 0; i < nf; i++) {
			struct thumb_fn *fn = &img->fns[i];
			for (uint32_t k = 0; k < fn->nmi; k++) {
				struct thumb_mi *m = &fn->mi[k];
				if (m->kind != TK_B && m->kind != TK_BL)
					continue;
				uint32_t to = m->kind == TK_BL ? sym_addr(T, m->target)
					: m->target == UINT32_MAX ? sym_addr(T, (uint32_t)m->imm) : label_addr(fn, m->target);
				int need = need_of(T, m, (int64_t)to - (int64_t)m->addr);
				if (need > m->far) {
					m->far = (uint8_t)need;
					grew = 1;
				}
			}
		}
		if (!grew)
			break;
		if (round > 64) {
			error_plain("rv32: the branches of the image do not settle");
			T->errors++;
			arena_free(&tmp);
			return -1;
		}
	}
	img->code_end = end;
	/* Flash data: the .data image, .ramtext's, then each flash static (a
	 * library's .data is the C program's to copy: no image of it). A
	 * part whose code region has a data window (MIRRORS: a mirror that
	 * fetches no instructions, the C3's drom) reads it there, from the
	 * 64 KB page after the code's last, at RISCV.boot's offset in its page,
	 * so that the cache's MMU maps no page for both and the data, the
	 * application image's first mapped segment, needs no padding
	 * (docs/rv32.md §2.1, docs/esp.md §2) */
	uint32_t pos = align_up(end, 4);
	const struct mf_region *creg = region_at(T->m, img->base);
	const struct mf_region *dwin = creg && creg->exec && !img->lib ? mirror_of(T->m, creg, 0) : NULL;
	img->ro_at = img->ro_addr = 0;
	if (dwin && img->clink) {
		/* the linked C objects' code (with its constants) stays in the
		 * code window, after Gyr's code (docs/rv32.md §2.1) */
		uint32_t al = link_align(img->clink, LINK_FLASH);
		pos = align_up(pos, al > 4 ? al : 4);
		img->c_base[LINK_FLASH] = pos;
		img->c_size[LINK_FLASH] = link_size(img->clink, LINK_FLASH);
		pos = align_up(pos + img->c_size[LINK_FLASH], 4);
	}
	if (dwin) {
		img->ro_at = pos;
		pos = dwin->start + align_up(img->ro_at - creg->start, ESP_MMU_PAGE) +
		      (img->base - creg->start) % ESP_MMU_PAGE;
		img->ro_addr = pos;
	}
	img->data_load = pos;
	if (!img->lib)
		pos += img->data_size;
	img->ramtext_load = pos;
	pos += img->ramtext_size;
	img->kept_load = pos;   /* the kept statics' bytes (docs/power.md §4) */
	pos += img->kept_size;
	for (uint32_t i = 0; i < nf; i++)
		img->fns[i].load = img->fns[i].ram ? img->ramtext_load + (img->fns[i].addr - img->ramtext_exec)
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
	if (T->guard && T->has_ram && rv_guard_table(T)) {   /* with .ramtext's size (docs/security.md §10) */
		T->errors++;
		arena_free(&tmp);
		return -1;
	}
	for (uint32_t i = 0; i < img->nstatics; i++) {
		struct thumb_static *s = &img->statics[i];
		if (s->space != IRS_FLASH)
			continue;
		pos = align_up(pos, s->ir && s->ir->align > 4 ? s->ir->align : 4);
		if (!img->ro_start)
			img->ro_start = pos;
		s->addr = pos;
		pos += s->size;
		img->ro_end = pos;
	}
	/* the linked C objects' code and constants after the flash statics,
	 * then their relocations, now that every address is known
	 * (docs/rv32.md §14, docs/link.md §7) */
	if (img->clink) {
		if (!dwin) {
			uint32_t al = link_align(img->clink, LINK_FLASH);
			pos = align_up(pos, al > 4 ? al : 4);
			img->c_base[LINK_FLASH] = pos;
			img->c_size[LINK_FLASH] = link_size(img->clink, LINK_FLASH);
			pos += img->c_size[LINK_FLASH];
		}
		if (link_finish(img->clink, img->c_base, c_callback_addr, img) != 0) {
			T->errors++;
			arena_free(&tmp);
			return -1;
		}
	}
	img->size = dwin ? (img->ro_at - img->base) + (pos - img->ro_addr) : pos - img->base;
	const struct manifest *m = T->m;
	if ((dwin ? creg->start + (pos - dwin->start) : pos) > m->flash.start + m->flash.size) {
		if (img->loaded)   /* a loaded core's image in its code region (docs/rv32.md §16) */
			error_plain("core %s's image needs %u bytes from 0x%08x, more than the %u bytes of its %s "
				    "(docs/concept.md)", m->view_core->name, img->size, img->base, m->flash.size,
				    m->regions[m->view_core->code].name);
		else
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
		for (uint32_t k = 0; k < fn->nmi; k++) {
			struct thumb_mi *x = &fn->mi[k];
			x->size = (uint8_t)mi_size(T, x);
			uint32_t at = x->addr;
			switch (x->kind) {
			case TK_OP:
				emit(T, fn, at, x->sh, x->op, x->rd, x->rn, x->rm, x->imm, x->list);
				break;
			case TK_LIT: {
				uint32_t to = x->target == UINT32_MAX ? label_addr(fn, (uint32_t)x->imm)
					: sym_addr(T, x->target) + (uint32_t)x->imm;
				uint32_t d = to - at;
				int32_t lo = (int32_t)(d << 20) >> 20;
				emit(T, fn, at, 0, RV_AUIPC, x->rd, 0, 0, (int32_t)((d - (uint32_t)lo) >> 12), 0);
				emit(T, fn, at + 4, 0, RV_ADDI, x->rd, x->rd, 0, lo, 0);
				/* a library's: relocated unless it is .text's own (docs/rv32.md §15) */
				if (img->lib && x->target != UINT32_MAX && T->syms[x->target].kind != TS_FN &&
				    T->syms[x->target].kind != TS_ABS)
					lib_reloc(T, at, x->target, (uint32_t)x->imm);
				break;
			}
			case TK_BL: {
				uint32_t to = sym_addr(T, x->target), d = to - at;
				if (x->far == 2) {
					int32_t lo = (int32_t)(d << 20) >> 20;
					emit(T, fn, at, 0, RV_AUIPC, X_RA, 0, 0, (int32_t)((d - (uint32_t)lo) >> 12), 0);
					emit(T, fn, at + 4, 0, RV_JALR, X_RA, X_RA, 0, lo, 0);
				} else {
					emit(T, fn, at, x->far == 0, RV_JAL, X_RA, 0, 0, (int32_t)d, 0);
				}
				break;
			}
			case TK_B: {
				uint32_t to = x->target == UINT32_MAX ? sym_addr(T, (uint32_t)x->imm) : label_addr(fn, x->target);
				int32_t d = (int32_t)(to - at);
				if (x->op == RV_JAL) {
					emit(T, fn, at, x->far == 0, RV_JAL, X_ZERO, 0, 0, d, 0);
				} else if (x->far == 0) {
					emit(T, fn, at, 1, x->op, 0, cb_reg(x), 0, d, 0);
				} else if (x->far == 1) {
					emit(T, fn, at, 0, x->op, 0, x->rn, x->rm, d, 0);
				} else {
					emit(T, fn, at, 0, inv_branch(x->op), 0, x->rn, x->rm, 8, 0);
					emit(T, fn, at + 4, 0, RV_JAL, X_ZERO, 0, 0, d - 4, 0);
				}
				break;
			}
			case TK_WORD:
				put32(at_of(img, load_of(img, at)),
				      x->target == UINT32_MAX ? (uint32_t)x->imm : sym_addr(T, x->target));
				if (img->lib && x->target != UINT32_MAX && T->syms[x->target].kind != TS_ABS)
					lib_reloc(T, at, x->target, 0);   /* R_RISCV_32 */
				break;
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
		if (!s->init || (img->lib && s->space != IRS_FLASH))
			continue;   /* a library's in the object's .data (docs/export.md §3) */
		if (s->kept == 2)
			continue;   /* another image's to initialise */
		uint32_t at = s->space == IRS_FLASH ? s->addr : s->kept ? img->kept_load + (s->addr - img->kept_start)
			: img->data_load + (s->addr - img->data_start);
		memcpy(at_of(img, at), s->init, s->size);
	}
	/* the C objects' bytes: their code, their .data's image */
	if (img->clink && img->c_size[LINK_FLASH])
		memcpy(at_of(img, img->c_base[LINK_FLASH]), link_bytes(img->clink, LINK_FLASH),
		       img->c_size[LINK_FLASH]);
	if (img->clink && img->c_size[LINK_DATA])
		memcpy(at_of(img, img->data_load + (img->c_base[LINK_DATA] - img->data_start)),
		       link_bytes(img->clink, LINK_DATA), img->c_size[LINK_DATA]);
	/* Records: frames of the runtime's parts, calls, blocks, loops. */
	for (uint32_t i = 0; i < nf && !T->errors; i++) {
		struct thumb_fn *fn = &img->fns[i];
		if (fn->kind == THF_HELPER || fn->kind == THF_RUNTIME) {
			/* what its addi sp, sp, -N puts on the stack (each has one, at its entry) */
			fn->pushed = 0;
			for (uint32_t k = 0; k < fn->nmi; k++)
				if (fn->mi[k].kind == TK_OP && fn->mi[k].op == RV_ADDI && fn->mi[k].rd == X_SP &&
				    fn->mi[k].rn == X_SP && fn->mi[k].imm < 0)
					fn->pushed += (uint32_t)-fn->mi[k].imm;
		}
		uint32_t nc = 0, nb = 0, nl = 0;
		for (uint32_t k = 0; k < fn->nmi; k++) {
			const struct thumb_mi *x = &fn->mi[k];
			nc += x->kind == TK_BL;
			nb += x->kind == TK_BLOCK;
			nl += x->kind == TK_LOOP;
		}
		fn->calls = arena_alloc(T->a, (nc + 1) * sizeof *fn->calls);
		fn->unal = arena_alloc(T->a, sizeof *fn->unal);
		fn->pools = arena_alloc(T->a, sizeof *fn->pools);
		fn->blocks = arena_alloc(T->a, (nb + 1) * sizeof *fn->blocks);
		struct thumb_loop *loops = arena_alloc(T->a, (fn->nloops + nl + 1) * sizeof *loops);
		uint32_t *bstart = arena_alloc(&tmp, (fn->ir ? fn->ir->nblocks + 1 : 1) * sizeof *bstart);
		uint32_t *bend = arena_alloc(&tmp, (fn->ir ? fn->ir->nblocks + 1 : 1) * sizeof *bend);
		for (uint32_t k = 0; k < fn->nmi; k++) {
			const struct thumb_mi *x = &fn->mi[k];
			if (x->kind == TK_BL) {
				const struct thumb_sym *y = &T->syms[x->target];
				uint32_t callee = y->kind == TS_FN ? y->idx : UINT32_MAX;
				const struct thumb_fn *cf = callee != UINT32_MAX ? &img->fns[callee] : NULL;
				uint32_t args = cf && cf->ir ? R->abi[cf->ir->mark].stack : 0;
				/* a far call's record is its jalr (docs/rv32.md §8) */
				fn->calls[fn->ncalls++] = (struct thumb_call){x->addr + (x->far == 2 ? 4u : 0u), callee, args};
			}
			if (x->kind == TK_BLOCK) {
				fn->blocks[fn->nblocks].ir = x->target;
				fn->blocks[fn->nblocks].start = x->addr;
				if (fn->nblocks)
					fn->blocks[fn->nblocks - 1].end = x->addr;
				fn->nblocks++;
			}
		}
		if (fn->nblocks)
			fn->blocks[fn->nblocks - 1].end = fn->addr + fn->size;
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
			loops[n].start = label_addr(fn, x->target);
			loops[n].end = x->addr;
			loops[n].ir_head = UINT32_MAX;
			loops[n].trips = x->trips;
			loops[n].bound = x->bound;
			n++;
		}
		fn->loops = loops;
		fn->nloops = n;
	}
	/* The write hook's side table (docs/rv32.md §9): below main's stack
	 * while main's own code runs; .ramtext once it is copied; each data
	 * stack above its top. */
	img->regions = arena_alloc(T->a, (16 + IR_MAX_DS) * sizeof *img->regions);
	img->nregions = 0;
	if (!T->errors && !img->lib) {
		const struct thumb_fn *mf = &img->fns[T->main_fn];
		uint32_t sp = img->stack_top - mf->pushed - mf->locals;
		uint32_t lo = img->ramtext_start + img->ramtext_size, code = mf->addr;
		for (uint32_t k = 0; k < mf->nmi; k++)
			if (mf->mi[k].kind == TK_BLOCK) {
				code = mf->mi[k].addr;
				break;
			}
		if (sp > lo) {
			struct thumb_region *r = &img->regions[img->nregions++];
			memset(r, 0, sizeof *r);
			r->pc_lo = code;
			r->pc_hi = mf->addr + mf->size;
			r->lo = lo;
			r->hi = sp;
			r->name = "below main's stack";
		}
		uint32_t after = img->fns[0].addr + img->fns[0].size;   /* the startup's end */
		for (int k = 0; k < 2 && img->ramtext_size; k++) {
			struct thumb_region *r = &img->regions[img->nregions++];
			memset(r, 0, sizeof *r);
			r->pc_lo = k ? img->ramtext_exec : after;
			r->pc_hi = k ? img->ramtext_exec + img->ramtext_size : img->code_end;
			r->lo = img->ramtext_start;
			r->hi = img->ramtext_start + img->ramtext_size;
			r->name = ".ramtext (code in SRAM)";
		}
		const struct ir_program *ir = T->ir;
		for (uint32_t k = 0; ir->ds_region && k < ir->nds && k < IR_MAX_DS; k++) {
			const struct ir_static *top = ir->ds_top[k];
			uint32_t ri = ir->ds_region->id < T->nids ? T->static_of_id[ir->ds_region->id] : UINT32_MAX;
			uint32_t ti = top && top->id < T->nids ? T->static_of_id[top->id] : UINT32_MAX;
			if (ri == UINT32_MAX || ti == UINT32_MAX || after >= img->code_end)
				continue;
			struct thumb_region *r = &img->regions[img->nregions++];
			memset(r, 0, sizeof *r);
			uint32_t base = img->statics[ri].addr;
			char *name = arena_alloc(T->a, 32);
			snprintf(name, 32, "data stack %u above its top", k);
			r->pc_lo = after;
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
	}
	arena_free(&tmp);
	return T->errors ? -1 : 0;
}

/* ---- the listing (docs/rv32.md §9) --------------------------------------------------------- */

/* One instruction of the listing at run address a, its bytes at b: as
 * llvm-objdump -d -M no-aliases prints it. Returns its length. */
uint32_t rv32_print_insn(const uint8_t *b, uint32_t a, FILE *out)
{
	uint32_t w = (uint32_t)(b[0] | b[1] << 8);
	int two = rv_is32((uint16_t)w);
	if (two)
		w |= (uint32_t)(b[2] | b[3] << 8) << 16;
	struct rv_insn i;
	struct rv_text t;
	rv_decode(w, &i);
	rv_text(&i, a, &t);
	if (two)
		fprintf(out, "%8" PRIx32 ": %08" PRIx32 "     \t%s", a, w, t.mnem);
	else
		fprintf(out, "%8" PRIx32 ": %04" PRIx32 "         \t%s", a, w & 0xFFFFu, t.mnem);
	if (t.ops[0])
		fprintf(out, "\t%s", t.ops);
	fputc('\n', out);
	return two ? 4 : 2;
}
