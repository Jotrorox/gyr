/* The RV32 backend's table of compressed forms (docs/rv32.md §6.12,
 * §13): every RV32C form the table has is chosen for an instruction it
 * abbreviates, at the ends of its ranges, with the encoding an independent
 * assembler gives it (llvm-mc's, below); the simulator's rv_expand takes
 * each one back to the base instruction rv32_encode builds, as the form
 * the simulator names; just outside a form's ranges nothing is chosen;
 * and every form of RV32C is reached (the simulator's 27). */

#include "check.h"
#include "rv32.h"
#include "sim_rv32.h"

#include <string.h>

struct cvec {
	const char *name;
	int cop;          /* the simulator's name of the form (enum rv_cop) */
	int op, rd, rs1, rs2;
	int32_t imm;
	uint16_t enc;
};

/* RV32C test vectors: the encodings llvm-mc (an assembler independent of
 * mote) gives each compressed mnemonic, at the ends of its ranges. */
static const struct cvec pos[] = {
	{"c.addi4spn", RVC_ADDI4SPN, RV_ADDI, 8, 2, 0, 4, 0x0040},
	{"c.addi4spn", RVC_ADDI4SPN, RV_ADDI, 15, 2, 0, 1020, 0x1FFC},
	{"c.lw", RVC_LW, RV_LW, 10, 9, 0, 0, 0x4088},
	{"c.lw", RVC_LW, RV_LW, 8, 15, 0, 124, 0x5FE0},
	{"c.sw", RVC_SW, RV_SW, 0, 8, 11, 0, 0xC00C},
	{"c.sw", RVC_SW, RV_SW, 0, 14, 15, 124, 0xDF7C},
	{"c.nop", RVC_NOP, RV_ADDI, 0, 0, 0, 0, 0x0001},
	{"c.addi", RVC_ADDI, RV_ADDI, 10, 10, 0, 1, 0x0505},
	{"c.addi", RVC_ADDI, RV_ADDI, 31, 31, 0, -32, 0x1F81},
	{"c.addi", RVC_ADDI, RV_ADDI, 2, 2, 0, 31, 0x017D},
	{"c.jal", RVC_JAL, RV_JAL, 1, 0, 0, 2046, 0x2FFD},
	{"c.jal", RVC_JAL, RV_JAL, 1, 0, 0, -2048, 0x3001},
	{"c.li", RVC_LI, RV_ADDI, 10, 0, 0, 0, 0x4501},
	{"c.li", RVC_LI, RV_ADDI, 1, 0, 0, -32, 0x5081},
	{"c.li", RVC_LI, RV_ADDI, 31, 0, 0, 31, 0x4FFD},
	{"c.addi16sp", RVC_ADDI16SP, RV_ADDI, 2, 2, 0, -512, 0x7101},
	{"c.addi16sp", RVC_ADDI16SP, RV_ADDI, 2, 2, 0, 496, 0x617D},
	{"c.lui", RVC_LUI, RV_LUI, 10, 0, 0, 1, 0x6505},
	{"c.lui", RVC_LUI, RV_LUI, 31, 0, 0, 31, 0x6FFD},
	{"c.lui", RVC_LUI, RV_LUI, 1, 0, 0, 1048544, 0x7081},
	{"c.lui", RVC_LUI, RV_LUI, 10, 0, 0, 1048575, 0x757D},
	{"c.srli", RVC_SRLI, RV_SRLI, 8, 8, 0, 1, 0x8005},
	{"c.srli", RVC_SRLI, RV_SRLI, 15, 15, 0, 31, 0x83FD},
	{"c.srai", RVC_SRAI, RV_SRAI, 10, 10, 0, 31, 0x857D},
	{"c.andi", RVC_ANDI, RV_ANDI, 11, 11, 0, -32, 0x9981},
	{"c.andi", RVC_ANDI, RV_ANDI, 9, 9, 0, 31, 0x88FD},
	{"c.sub", RVC_SUB, RV_SUB, 8, 8, 15, 0, 0x8C1D},
	{"c.xor", RVC_XOR, RV_XOR, 10, 10, 11, 0, 0x8D2D},
	{"c.or", RVC_OR, RV_OR, 12, 12, 13, 0, 0x8E55},
	{"c.and", RVC_AND, RV_AND, 14, 14, 15, 0, 0x8F7D},
	{"c.j", RVC_J, RV_JAL, 0, 0, 0, 2046, 0xAFFD},
	{"c.j", RVC_J, RV_JAL, 0, 0, 0, -2048, 0xB001},
	{"c.beqz", RVC_BEQZ, RV_BEQ, 0, 8, 0, 254, 0xCC7D},
	{"c.beqz", RVC_BEQZ, RV_BEQ, 0, 15, 0, -256, 0xD381},
	{"c.bnez", RVC_BNEZ, RV_BNE, 0, 10, 0, -2, 0xFD7D},
	{"c.slli", RVC_SLLI, RV_SLLI, 10, 10, 0, 1, 0x0506},
	{"c.slli", RVC_SLLI, RV_SLLI, 31, 31, 0, 31, 0x0FFE},
	{"c.lwsp", RVC_LWSP, RV_LW, 1, 2, 0, 0, 0x4082},
	{"c.lwsp", RVC_LWSP, RV_LW, 31, 2, 0, 252, 0x5FFE},
	{"c.jr", RVC_JR, RV_JALR, 0, 1, 0, 0, 0x8082},
	{"c.jr", RVC_JR, RV_JALR, 0, 31, 0, 0, 0x8F82},
	{"c.mv", RVC_MV, RV_ADD, 10, 0, 11, 0, 0x852E},
	{"c.mv", RVC_MV, RV_ADD, 31, 0, 1, 0, 0x8F86},
	{"c.ebreak", RVC_EBREAK, RV_EBREAK, 0, 0, 0, 0, 0x9002},
	{"c.jalr", RVC_JALR, RV_JALR, 1, 10, 0, 0, 0x9502},
	{"c.jalr", RVC_JALR, RV_JALR, 1, 31, 0, 0, 0x9F82},
	{"c.add", RVC_ADD, RV_ADD, 10, 10, 11, 0, 0x952E},
	{"c.add", RVC_ADD, RV_ADD, 31, 31, 1, 0, 0x9F86},
	{"c.swsp", RVC_SWSP, RV_SW, 0, 2, 1, 0, 0xC006},
	{"c.swsp", RVC_SWSP, RV_SW, 0, 2, 31, 252, 0xDFFE},
};
/* Instructions just outside the forms: no compressed form. */
static const struct cvec neg[] = {
	{"", 0, RV_ADDI, 8, 2, 0, 0, 0},
	{"", 0, RV_ADDI, 16, 2, 0, 4, 0},
	{"", 0, RV_ADDI, 8, 2, 0, 1024, 0},
	{"", 0, RV_ADDI, 8, 2, 0, 6, 0},
	{"", 0, RV_LW, 10, 9, 0, 128, 0},
	{"", 0, RV_LW, 10, 9, 0, 2, 0},
	{"", 0, RV_LW, 16, 9, 0, 0, 0},
	{"", 0, RV_SW, 0, 8, 16, 0, 0},
	{"", 0, RV_ADDI, 10, 10, 0, 32, 0},
	{"", 0, RV_ADDI, 10, 11, 0, 1, 0},
	{"", 0, RV_ADDI, 10, 0, 0, 32, 0},
	{"", 0, RV_JAL, 1, 0, 0, 2048, 0},
	{"", 0, RV_JAL, 5, 0, 0, 0, 0},
	{"", 0, RV_BEQ, 0, 8, 0, 256, 0},
	{"", 0, RV_BEQ, 0, 16, 0, 0, 0},
	{"", 0, RV_BEQ, 0, 8, 9, 0, 0},
	{"", 0, RV_LUI, 10, 0, 0, 32, 0},
	{"", 0, RV_LUI, 10, 0, 0, 0, 0},
	{"", 0, RV_LUI, 2, 0, 0, 1, 0},
	{"", 0, RV_LW, 1, 2, 0, 256, 0},
	{"", 0, RV_LW, 0, 2, 0, 0, 0},
	{"", 0, RV_SW, 0, 2, 1, 2, 0},
	{"", 0, RV_SRLI, 8, 9, 0, 1, 0},
	{"", 0, RV_SRLI, 16, 16, 0, 1, 0},
	{"", 0, RV_SUB, 16, 16, 15, 0, 0},
	{"", 0, RV_SUB, 8, 9, 15, 0, 0},
	{"", 0, RV_SLLI, 10, 10, 0, 0, 0},
	{"", 0, RV_JALR, 5, 10, 0, 0, 0},
	{"", 0, RV_JALR, 0, 10, 0, 4, 0},
	{"", 0, RV_ADD, 10, 11, 12, 0, 0},
	{"", 0, RV_ADDI, 2, 2, 0, 512, 0},
};

int main(void)
{
	unsigned hit[RVC__COUNT];
	memset(hit, 0, sizeof hit);
	CHECK(rv32_cforms() == RVC__COUNT - 1);
	for (size_t k = 0; k < sizeof pos / sizeof *pos; k++) {
		const struct cvec *v = &pos[k];
		int form = rv32_cform_of(v->op, v->rd, v->rs1, v->rs2, v->imm);
		uint16_t c = rv32_compress(v->op, v->rd, v->rs1, v->rs2, v->imm);
		uint32_t base = rv32_encode(v->op, v->rd, v->rs1, v->rs2, v->imm, 0);
		int cop = 0;
		uint32_t x = rv_expand(c, &cop);
		if (form < 0 || strcmp(rv32_cform_name((unsigned)form), v->name) || c != v->enc || x != base ||
		    cop != v->cop) {
			fprintf(stderr, "%s (vector %zu): form %s, 0x%04x (llvm-mc 0x%04x), expands to 0x%08x as form %d "
				"(base 0x%08x, form %d)\n", v->name, k, form < 0 ? "none" : rv32_cform_name((unsigned)form),
				c, v->enc, x, cop, base, v->cop);
			check_failures++;
			continue;
		}
		hit[cop]++;
	}
	for (int k = 1; k < RVC__COUNT; k++)
		if (!hit[k]) {
			fprintf(stderr, "compressed form %d (%s) is reached by no vector\n", k,
				rv32_cform_name((unsigned)k - 1));
			check_failures++;
		}
	for (size_t k = 0; k < sizeof neg / sizeof *neg; k++) {
		const struct cvec *v = &neg[k];
		int form = rv32_cform_of(v->op, v->rd, v->rs1, v->rs2, v->imm);
		if (form >= 0 || rv32_compress(v->op, v->rd, v->rs1, v->rs2, v->imm)) {
			fprintf(stderr, "outside vector %zu (%s x%d x%d x%d %d) takes form %s\n", k, rv_op_name(v->op),
				v->rd, v->rs1, v->rs2, v->imm, rv32_cform_name((unsigned)form));
			check_failures++;
		}
	}
	return CHECK_DONE();
}
