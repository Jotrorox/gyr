/* sim_avr.c: the AVR instruction decoder and the ATtiny85 simulator. The
 * specification is docs/sim.md; section numbers below refer to it. */

#include "sim_avr.h"
#include "sim_i2c.h"

#include <assert.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define muldiv simc_muldiv

/* ---- the decoder (§3, §10) ---------------------------------------------------- */

enum {
	F_BRANCH = 1,  /* +1 cycle when taken */
	F_SKIP = 2,    /* + the skipped instruction's words */
	F_NOT25 = 4,   /* the ATtiny85 core does not have it */
	F_NOSIM = 8,   /* the part has it, the simulator refuses it */
};

static const struct {
	const char *name;
	uint8_t cycles;
	uint8_t flags;
} ops[AVR_OP__COUNT] = {
	[AVR_UNDEF] = {".word", 1, F_NOT25},
	[AVR_NOP] = {"nop", 1, 0},
	[AVR_MOVW] = {"movw", 1, 0},
	[AVR_MULS] = {"muls", 2, F_NOT25},
	[AVR_MULSU] = {"mulsu", 2, F_NOT25},
	[AVR_FMUL] = {"fmul", 2, F_NOT25},
	[AVR_FMULS] = {"fmuls", 2, F_NOT25},
	[AVR_FMULSU] = {"fmulsu", 2, F_NOT25},
	[AVR_CPC] = {"cpc", 1, 0},
	[AVR_SBC] = {"sbc", 1, 0},
	[AVR_ADD] = {"add", 1, 0},
	[AVR_CPSE] = {"cpse", 1, F_SKIP},
	[AVR_CP] = {"cp", 1, 0},
	[AVR_SUB] = {"sub", 1, 0},
	[AVR_ADC] = {"adc", 1, 0},
	[AVR_AND] = {"and", 1, 0},
	[AVR_EOR] = {"eor", 1, 0},
	[AVR_OR] = {"or", 1, 0},
	[AVR_MOV] = {"mov", 1, 0},
	[AVR_CPI] = {"cpi", 1, 0},
	[AVR_SBCI] = {"sbci", 1, 0},
	[AVR_SUBI] = {"subi", 1, 0},
	[AVR_ORI] = {"ori", 1, 0},
	[AVR_ANDI] = {"andi", 1, 0},
	[AVR_LDD] = {"ldd", 2, 0},
	[AVR_STD] = {"std", 2, 0},
	[AVR_LD] = {"ld", 2, 0},
	[AVR_ST] = {"st", 2, 0},
	[AVR_LDS] = {"lds", 2, 0},
	[AVR_STS] = {"sts", 2, 0},
	[AVR_LPM] = {"lpm", 3, 0},
	[AVR_LPMZ] = {"lpm", 3, 0},
	[AVR_ELPM] = {"elpm", 3, F_NOT25},
	[AVR_ELPMZ] = {"elpm", 3, F_NOT25},
	[AVR_POP] = {"pop", 2, 0},
	[AVR_PUSH] = {"push", 2, 0},
	[AVR_XCH] = {"xch", 1, F_NOT25},
	[AVR_LAS] = {"las", 1, F_NOT25},
	[AVR_LAC] = {"lac", 1, F_NOT25},
	[AVR_LAT] = {"lat", 1, F_NOT25},
	[AVR_COM] = {"com", 1, 0},
	[AVR_NEG] = {"neg", 1, 0},
	[AVR_SWAP] = {"swap", 1, 0},
	[AVR_INC] = {"inc", 1, 0},
	[AVR_ASR] = {"asr", 1, 0},
	[AVR_LSR] = {"lsr", 1, 0},
	[AVR_ROR] = {"ror", 1, 0},
	[AVR_DEC] = {"dec", 1, 0},
	[AVR_JMP] = {"jmp", 3, F_NOT25},
	[AVR_CALL] = {"call", 4, F_NOT25},
	[AVR_BSET] = {"bset", 1, 0},
	[AVR_BCLR] = {"bclr", 1, 0},
	[AVR_RET] = {"ret", 4, 0},
	[AVR_RETI] = {"reti", 4, 0},
	[AVR_SLEEP] = {"sleep", 1, 0},
	[AVR_BREAK] = {"break", 1, 0},
	[AVR_WDR] = {"wdr", 1, 0},
	[AVR_SPM] = {"spm", 1, F_NOSIM},
	[AVR_SPMZ] = {"spm", 1, F_NOT25},
	[AVR_IJMP] = {"ijmp", 2, 0},
	[AVR_EIJMP] = {"eijmp", 2, F_NOT25},
	[AVR_ICALL] = {"icall", 3, 0},
	[AVR_EICALL] = {"eicall", 4, F_NOT25},
	[AVR_DES] = {"des", 1, F_NOT25},
	[AVR_ADIW] = {"adiw", 2, 0},
	[AVR_SBIW] = {"sbiw", 2, 0},
	[AVR_CBI] = {"cbi", 2, 0},
	[AVR_SBIC] = {"sbic", 1, F_SKIP},
	[AVR_SBI] = {"sbi", 2, 0},
	[AVR_SBIS] = {"sbis", 1, F_SKIP},
	[AVR_MUL] = {"mul", 2, F_NOT25},
	[AVR_IN] = {"in", 1, 0},
	[AVR_OUT] = {"out", 1, 0},
	[AVR_RJMP] = {"rjmp", 2, 0},
	[AVR_RCALL] = {"rcall", 3, 0},
	[AVR_LDI] = {"ldi", 1, 0},
	[AVR_BRBS] = {"brbs", 1, F_BRANCH},
	[AVR_BRBC] = {"brbc", 1, F_BRANCH},
	[AVR_BLD] = {"bld", 1, 0},
	[AVR_BST] = {"bst", 1, 0},
	[AVR_SBRC] = {"sbrc", 1, F_SKIP},
	[AVR_SBRS] = {"sbrs", 1, F_SKIP},
};

const char *avr_op_name(int op)
{
	return op > AVR_UNDEF && op < AVR_OP__COUNT ? ops[op].name : "undefined";
}

int avr_avr25(int op)
{
	return op > AVR_UNDEF && op < AVR_OP__COUNT && !(ops[op].flags & F_NOT25);
}

unsigned avr_cycles(const struct avr_insn *i, int taken, unsigned skipped_words)
{
	unsigned c = i->cycles;
	if ((ops[i->op].flags & F_BRANCH) && taken)
		c += 1;
	if (ops[i->op].flags & F_SKIP)
		c += skipped_words;
	return c;
}

static int sext(unsigned v, int bits)
{
	int m = 1 << (bits - 1);
	return (int)((v ^ (unsigned)m) - (unsigned)m);
}

int avr_decode(uint16_t w, uint16_t w1, struct avr_insn *i)
{
	memset(i, 0, sizeof *i);
	i->w[0] = w;
	i->w[1] = w1;
	i->words = 1;
	unsigned d5 = (w >> 4) & 31, r5 = (w & 15) | ((w >> 5) & 16);
	unsigned d4 = 16 + ((w >> 4) & 15), k8 = ((w >> 4) & 0xF0) | (w & 15);
	int op = AVR_UNDEF;
	static const uint8_t alu0[4] = {AVR_UNDEF, AVR_CPC, AVR_SBC, AVR_ADD};
	static const uint8_t alu1[4] = {AVR_CPSE, AVR_CP, AVR_SUB, AVR_ADC};
	static const uint8_t alu2[4] = {AVR_AND, AVR_EOR, AVR_OR, AVR_MOV};
	static const uint8_t imm[8] = {0, 0, 0, AVR_CPI, AVR_SBCI, AVR_SUBI, AVR_ORI, AVR_ANDI};
	static const uint8_t bits[4] = {AVR_BLD, AVR_BST, AVR_SBRC, AVR_SBRS};

	i->d = (uint8_t)d5;
	i->r = (uint8_t)r5;
	switch (w >> 12) {
	case 0x0:
		if (w == 0) {
			op = AVR_NOP;
		} else if ((w & 0xFF00) == 0x0100) {
			op = AVR_MOVW;
			i->d = (uint8_t)(((w >> 4) & 15) * 2);
			i->r = (uint8_t)((w & 15) * 2);
		} else if ((w & 0xFF00) == 0x0200) {
			op = AVR_MULS;
			i->d = (uint8_t)d4;
			i->r = (uint8_t)(16 + (w & 15));
		} else if ((w & 0xFF00) == 0x0300) {
			static const uint8_t m[4] = {AVR_MULSU, AVR_FMUL, AVR_FMULS, AVR_FMULSU};
			op = m[((w >> 6) & 2) | ((w >> 3) & 1)];
			i->d = (uint8_t)(16 + ((w >> 4) & 7));
			i->r = (uint8_t)(16 + (w & 7));
		} else if (w & 0x0C00) {
			op = alu0[(w >> 10) & 3];
		}
		break;
	case 0x1:
		op = alu1[(w >> 10) & 3];
		break;
	case 0x2:
		op = alu2[(w >> 10) & 3];
		break;
	case 0x3: case 0x4: case 0x5: case 0x6: case 0x7:
		op = imm[w >> 12];
		i->d = (uint8_t)d4;
		i->k = (uint16_t)k8;
		break;
	case 0x8: case 0xA:
		op = (w & 0x200) ? AVR_STD : AVR_LDD;
		i->ptr = (w & 8) ? 28 : 30;
		i->k = (uint16_t)((w & 7) | ((w >> 7) & 0x18) | ((w >> 8) & 0x20));
		break;
	case 0x9:
		switch ((w >> 9) & 7) {
		case 0: case 1: {
			int st = (w >> 9) & 1;
			switch (w & 15) {
			case 0x0:
				op = st ? AVR_STS : AVR_LDS;
				i->words = 2;
				i->k = w1;
				break;
			case 0x1: case 0x2:
				op = st ? AVR_ST : AVR_LD;
				i->ptr = 30;
				i->mode = (uint8_t)(w & 3);
				break;
			case 0x4: case 0x5:
				op = st ? AVR_XCH + (w & 1) : AVR_LPMZ;
				i->mode = (uint8_t)(w & 1);
				break;
			case 0x6: case 0x7:
				op = st ? AVR_LAC + (w & 1) : AVR_ELPMZ;
				i->mode = (uint8_t)(w & 1);
				break;
			case 0x9: case 0xA:
				op = st ? AVR_ST : AVR_LD;
				i->ptr = 28;
				i->mode = (uint8_t)(w & 3);
				break;
			case 0xC: case 0xD: case 0xE:
				op = st ? AVR_ST : AVR_LD;
				i->ptr = 26;
				i->mode = (uint8_t)(w & 3);
				break;
			case 0xF:
				op = st ? AVR_PUSH : AVR_POP;
				break;
			default:
				break;
			}
			break;
		}
		case 2: {
			static const uint8_t one[16] = {
				AVR_COM, AVR_NEG, AVR_SWAP, AVR_INC, AVR_UNDEF, AVR_ASR, AVR_LSR, AVR_ROR,
				0, 0, AVR_DEC, 0, 0, 0, 0, 0,
			};
			unsigned lo = w & 15;
			if (lo <= 7 || lo == 0xA) {
				op = one[lo];
			} else if (lo == 0x8) {
				if (w & 0x100) {
					static const uint8_t misc[16] = {
						AVR_RET, AVR_RETI, 0, 0, 0, 0, 0, 0,
						AVR_SLEEP, AVR_BREAK, AVR_WDR, 0, AVR_LPM, AVR_ELPM, AVR_SPM, AVR_SPMZ,
					};
					op = misc[(w >> 4) & 15];
				} else {
					op = (w & 0x80) ? AVR_BCLR : AVR_BSET;
					i->b = (uint8_t)((w >> 4) & 7);
				}
			} else if (lo == 0x9) {
				op = w == 0x9409 ? AVR_IJMP : w == 0x9419 ? AVR_EIJMP
				   : w == 0x9509 ? AVR_ICALL : w == 0x9519 ? AVR_EICALL : AVR_UNDEF;
			} else if (lo == 0xB) {
				if (!(w & 0x100)) {
					op = AVR_DES;
					i->k = (uint16_t)((w >> 4) & 15);
				}
			} else if (lo >= 0xC) {
				op = lo >= 0xE ? AVR_CALL : AVR_JMP;
				i->words = 2;
				i->k = w1;  /* bits 16-21 of the target are 0 on every 16-bit-PC part */
			}
			break;
		}
		case 3:
			op = (w & 0x100) ? AVR_SBIW : AVR_ADIW;
			i->d = (uint8_t)(24 + ((w >> 4) & 3) * 2);
			i->k = (uint16_t)((w & 15) | ((w >> 2) & 0x30));
			break;
		case 4: case 5: {
			static const uint8_t io[4] = {AVR_CBI, AVR_SBIC, AVR_SBI, AVR_SBIS};
			op = io[(w >> 8) & 3];
			i->k = (uint16_t)((w >> 3) & 31);
			i->b = (uint8_t)(w & 7);
			break;
		}
		default:
			op = AVR_MUL;
			break;
		}
		break;
	case 0xB:
		op = (w & 0x800) ? AVR_OUT : AVR_IN;
		i->k = (uint16_t)((w & 15) | ((w >> 5) & 0x30));
		break;
	case 0xC: case 0xD:
		op = (w & 0x1000) ? AVR_RCALL : AVR_RJMP;
		i->rel = (int16_t)sext(w & 0xFFF, 12);
		break;
	case 0xE:
		op = AVR_LDI;
		i->d = (uint8_t)d4;
		i->k = (uint16_t)k8;
		break;
	default: /* 0xF */
		if (!(w & 0x800)) {
			op = (w & 0x400) ? AVR_BRBC : AVR_BRBS;
			i->b = (uint8_t)(w & 7);
			i->rel = (int16_t)sext((w >> 3) & 0x7F, 7);
		} else if (!(w & 8)) {
			op = bits[(w >> 9) & 3];
			i->b = (uint8_t)(w & 7);
		}
		break;
	}
	i->op = (uint8_t)op;
	if (op == AVR_UNDEF)
		i->words = 1;
	i->cycles = ops[op].cycles;
	return op == AVR_UNDEF ? 0 : i->words;
}

void avr_text(const struct avr_insn *i, uint32_t pc, struct avr_text *t)
{
	static const char *const brs[8] = {"brcs", "breq", "brmi", "brvs", "brlt", "brhs", "brts", "brie"};
	static const char *const brc[8] = {"brcc", "brne", "brpl", "brvc", "brge", "brhc", "brtc", "brid"};
	static const char *const set[8] = {"sec", "sez", "sen", "sev", "ses", "seh", "set", "sei"};
	static const char *const clr[8] = {"clc", "clz", "cln", "clv", "cls", "clh", "clt", "cli"};
	static const char ptrs[3] = {'X', 'Y', 'Z'};
	char p = i->ptr ? ptrs[(i->ptr - 26) / 2] : 'Z';
	const char *pre = i->mode == AVR_PREDEC ? "-" : "";
	const char *post = i->mode == AVR_POSTINC ? "+" : "";
	unsigned d = i->d, r = i->r, k = i->k;
	long target = (long)pc + 2 + 2L * i->rel;

	memset(t, 0, sizeof *t);
	snprintf(t->mnem, sizeof t->mnem, "%s", ops[i->op].name);
	switch (i->op) {
	case AVR_UNDEF:
		snprintf(t->ops, sizeof t->ops, "0x%04x", i->w[0]);
		snprintf(t->comment, sizeof t->comment, "????");
		break;
	case AVR_MOVW: case AVR_MULS: case AVR_MULSU: case AVR_FMUL: case AVR_FMULS:
	case AVR_FMULSU: case AVR_CPC: case AVR_SBC: case AVR_ADD: case AVR_CPSE: case AVR_CP:
	case AVR_SUB: case AVR_ADC: case AVR_AND: case AVR_EOR: case AVR_OR: case AVR_MOV:
	case AVR_MUL:
		snprintf(t->ops, sizeof t->ops, "r%u, r%u", d, r);
		break;
	case AVR_CPI: case AVR_SBCI: case AVR_SUBI: case AVR_ORI: case AVR_ANDI: case AVR_LDI:
		snprintf(t->ops, sizeof t->ops, "r%u, 0x%02X", d, k);
		snprintf(t->comment, sizeof t->comment, "%u", k);
		break;
	case AVR_LDD:
		if (k == 0) {
			snprintf(t->mnem, sizeof t->mnem, "ld");
			snprintf(t->ops, sizeof t->ops, "r%u, %c", d, p);
		} else {
			snprintf(t->ops, sizeof t->ops, "r%u, %c+%u", d, p, k);
			snprintf(t->comment, sizeof t->comment, "0x%02x", k);
		}
		break;
	case AVR_STD:
		if (k == 0) {
			snprintf(t->mnem, sizeof t->mnem, "st");
			snprintf(t->ops, sizeof t->ops, "%c, r%u", p, d);
		} else {
			snprintf(t->ops, sizeof t->ops, "%c+%u, r%u", p, k, d);
			snprintf(t->comment, sizeof t->comment, "0x%02x", k);
		}
		break;
	case AVR_LD:
		snprintf(t->ops, sizeof t->ops, "r%u, %s%c%s", d, pre, p, post);
		break;
	case AVR_ST:
		snprintf(t->ops, sizeof t->ops, "%s%c%s, r%u", pre, p, post, d);
		break;
	case AVR_LDS:
		snprintf(t->ops, sizeof t->ops, "r%u, 0x%04X", d, k);
		snprintf(t->comment, sizeof t->comment, " 0x%x", 0x800000u | k);
		break;
	case AVR_STS:
		snprintf(t->ops, sizeof t->ops, "0x%04X, r%u", k, d);
		snprintf(t->comment, sizeof t->comment, " 0x%x", 0x800000u | k);
		break;
	case AVR_LPMZ: case AVR_ELPMZ:
		snprintf(t->ops, sizeof t->ops, "r%u, Z%s", d, post);
		break;
	case AVR_SPMZ:
		snprintf(t->ops, sizeof t->ops, "Z+");
		break;
	case AVR_XCH: case AVR_LAS: case AVR_LAC: case AVR_LAT:
		snprintf(t->ops, sizeof t->ops, "Z, r%u", d);
		break;
	case AVR_POP: case AVR_PUSH: case AVR_COM: case AVR_NEG: case AVR_SWAP: case AVR_INC:
	case AVR_ASR: case AVR_LSR: case AVR_ROR: case AVR_DEC:
		snprintf(t->ops, sizeof t->ops, "r%u", d);
		break;
	case AVR_JMP: case AVR_CALL:
		snprintf(t->ops, sizeof t->ops, "0x%x", 2u * k);
		snprintf(t->comment, sizeof t->comment, " 0x%x", 2u * k);
		break;
	case AVR_BSET:
		snprintf(t->mnem, sizeof t->mnem, "%s", set[i->b]);
		break;
	case AVR_BCLR:
		snprintf(t->mnem, sizeof t->mnem, "%s", clr[i->b]);
		break;
	case AVR_DES:
		snprintf(t->ops, sizeof t->ops, "%u", k);
		break;
	case AVR_ADIW: case AVR_SBIW:
		snprintf(t->ops, sizeof t->ops, "r%u, 0x%02x", d, k);
		snprintf(t->comment, sizeof t->comment, "%u", k);
		break;
	case AVR_CBI: case AVR_SBIC: case AVR_SBI: case AVR_SBIS:
		snprintf(t->ops, sizeof t->ops, "0x%02x, %u", k, i->b);
		snprintf(t->comment, sizeof t->comment, "%u", k);
		break;
	case AVR_IN:
		snprintf(t->ops, sizeof t->ops, "r%u, 0x%02x", d, k);
		snprintf(t->comment, sizeof t->comment, "%u", k);
		break;
	case AVR_OUT:
		snprintf(t->ops, sizeof t->ops, "0x%02x, r%u", k, d);
		snprintf(t->comment, sizeof t->comment, "%u", k);
		break;
	case AVR_RJMP: case AVR_RCALL: case AVR_BRBS: case AVR_BRBC:
		if (i->op == AVR_BRBS)
			snprintf(t->mnem, sizeof t->mnem, "%s", brs[i->b]);
		else if (i->op == AVR_BRBC)
			snprintf(t->mnem, sizeof t->mnem, "%s", brc[i->b]);
		snprintf(t->ops, sizeof t->ops, ".%+-8d", 2 * i->rel);
		snprintf(t->comment, sizeof t->comment, " 0x%lx", (unsigned long)target & 0xFFFFFFFFul);
		break;
	case AVR_BLD: case AVR_BST: case AVR_SBRC: case AVR_SBRS:
		snprintf(t->ops, sizeof t->ops, "r%u, %u", d, i->b);
		break;
	default:  /* no operands */
		break;
	}
}

/* ---- the device (§2) ------------------------------------------------------------ */

const char *const sim_reg_roles[SIM_REG__COUNT] = {
	"timer0.control_a", "timer0.control_b", "timer0.count", "timer0.compare_a",
	"timer0.compare_b", "timer0.prescaler",
	"sleep", "pull_ups", "int_sense", "reset_flags", "watchdog",
	"timer1.control_a", "timer1.control_b", "timer1.count", "timer1.compare_a", "timer1.compare_b",
	"timer1.top",
};

/* The model that owns data address a (docs/sim.md §8), or 0. */
enum { P_GPIO = 1, P_EXTINT, P_TIMER0, P_WDT, P_USART, P_USI, P_TIMER1 };
static int owner_of(const struct sim_device *d, uint16_t a)
{
	if (!a)
		return 0;
	for (unsigned k = 0; k < d->nports; k++)
		if (a == d->ports[k].pin || a == d->ports[k].ddr || a == d->ports[k].port)
			return P_GPIO;
	if (a == d->reg[SIM_PUD])
		return P_GPIO;
	for (unsigned k = 0; k < d->nusarts; k++) {
		const struct sim_usart *u = &d->usarts[k];
		if (a == u->ctrl_a || a == u->ctrl_b || a == u->ctrl_c || a == u->data || a == u->baud ||
		    a == u->baud + 1)
			return P_USART;
	}
	if (d->usi.control && (a == d->usi.data || a == d->usi.buffer || a == d->usi.status ||
			       a == d->usi.control))
		return P_USI;
	if (a == d->reg[SIM_WDT] || a == d->reg[SIM_RSTF])
		return P_WDT;
	for (int r = SIM_T0A; r <= SIM_T0PS; r++)
		if (a == d->reg[r])
			return P_TIMER0;
	for (int r = SIM_T1A; r <= SIM_T1TOP; r++)
		if (d->reg[r] && (a == d->reg[r] ||
				  (!d->t1_small && r >= SIM_T1CNT && r <= SIM_T1OCB && a == d->reg[r] + 1)))
			return P_TIMER1;
	for (unsigned k = 0; k < d->nirqs; k++)
		if (a == d->irqs[k].fl && d->irqs[k].src != SIM_WDTI)
			return P_EXTINT;
	return 0;
}

/* A register a model reads and stores as written: an interrupt's enable,
 * a pin change mask, the sleep and INT0 sense controls. */
static int plain_of(const struct sim_device *d, uint16_t a)
{
	if (a && (a == d->reg[SIM_SLEEP] || a == d->reg[SIM_ISC]))
		return 1;
	for (unsigned k = 0; k < d->nirqs; k++)
		if (a == d->irqs[k].en || (d->irqs[k].pcmsk && a == d->irqs[k].pcmsk))
			return 1;
	return 0;
}

void sim_device_print(FILE *out, const struct sim_device *d)
{
	unsigned ramend = (unsigned)d->sram_start + d->sram_size - 1;
	fprintf(out, "device     %s (simulator model)\n", d->name);
	fprintf(out, "clock      %" PRIu64 " Hz\n", d->clock_hz);
	fprintf(out, "flash      %" PRIu32 " bytes, %s, %u-word vectors\n", d->flash_size,
		d->avr5 ? "avr5 (jmp, call, mul)" : "avr25", d->vector_words);
	fprintf(out, "sram       0x%04x..0x%04x (%u bytes), %u reserved at 0x%04x\n",
		d->sram_start, ramend, d->sram_size, d->reserved, ramend + 1 - d->reserved);
	fprintf(out, "io         0x%04x..0x%04x (sbi/cbi below 0x%04x)", d->io_base,
		d->io_end - 1u, d->io_bit_end);
	if (d->sram_start > d->io_end)
		fprintf(out, ", extended 0x%04x..0x%04x", d->io_end, d->sram_start - 1u);
	fprintf(out, "\npins      ");
	for (unsigned p = 0; p < d->npins; p++)
		if (d->pin_names[p][0])
			fprintf(out, " %s", d->pin_names[p]);
	if (d->int0_pin != 0xFF)
		fprintf(out, " (INT0 on %s)", d->pin_names[d->int0_pin]);
	fprintf(out, "\n");
	fprintf(out, "wake       %" PRIu32 " cycles from power-down\n", d->wake_cycles);
	fprintf(out, "reset      %" PRIu64 " cycles from a watchdog reset to the first instruction\n",
		d->reset_delay);
	fprintf(out, "ports     ");
	for (unsigned k = 0; k < d->nports; k++)
		fprintf(out, " %c (PIN 0x%02x DDR 0x%02x PORT 0x%02x)", d->ports[k].letter,
			d->ports[k].pin, d->ports[k].ddr, d->ports[k].port);
	fprintf(out, "\nregisters ");
	for (int r = 0; r < SIM_REG__COUNT; r++)
		if (d->reg[r])
			fprintf(out, " %s %s 0x%02x", sim_reg_roles[r], d->reg_name[r], d->reg[r]);
	fprintf(out, "\nvectors   ");
	for (unsigned v = 0; v < d->nirqs; v++)
		fprintf(out, " %s %u", d->irqs[v].name, d->irqs[v].vec);
	for (unsigned u = 0; u < d->nusarts; u++)
		fprintf(out, "\nusart      data 0x%02x, tx %s", d->usarts[u].data,
			d->pin_names[d->usarts[u].tx]);
	if (d->usi.control)
		fprintf(out, "\nusi        data 0x%02x, buffer 0x%02x, status 0x%02x, control 0x%02x, "
			"sda %s, scl %s", d->usi.data, d->usi.buffer, d->usi.status, d->usi.control,
			d->pin_names[d->usi.sda], d->pin_names[d->usi.scl]);
	/* The general purpose I/O registers are bytes and nothing else:
	 * modelled as plain bytes (§2). */
	int plain = 0, other = 0;
	for (uint32_t u = 0; u < d->nunmodelled; u++) {
		if (owner_of(d, d->unmodelled_addr[u]) || plain_of(d, d->unmodelled_addr[u]))
			continue;
		if (!strncmp(d->unmodelled_name[u], "GPIOR", 5))
			plain++;
		else
			other++;
	}
	if (plain) {
		fprintf(out, "\nplain     ");
		for (uint32_t u = 0; u < d->nunmodelled; u++)
			if (!strncmp(d->unmodelled_name[u], "GPIOR", 5))
				fprintf(out, " %s 0x%02x", d->unmodelled_name[u], d->unmodelled_addr[u]);
	}
	fprintf(out, "\nunmodelled");
	if (!other)
		fprintf(out, " none");
	for (uint32_t u = 0; u < d->nunmodelled; u++)
		if (strncmp(d->unmodelled_name[u], "GPIOR", 5) && !owner_of(d, d->unmodelled_addr[u]) &&
		    !plain_of(d, d->unmodelled_addr[u]))
			fprintf(out, " %s 0x%02x", d->unmodelled_name[u], d->unmodelled_addr[u]);
	fprintf(out, "\n");
}

/* ---- the simulator's state ---------------------------------------------------------- */

enum { SREG_ADDR = 0x5F, SPH_ADDR = 0x5E, SPL_ADDR = 0x5D };
enum { FC = 0, FZ, FN, FV, FS, FH, FT, FI };
enum { ST_RUN, ST_SLEEP, ST_RESET, ST_BOOT };
enum { SM_IDLE = 0, SM_ADC = 1, SM_PDOWN = 2 };
enum { PIN_LOW = 0, PIN_HIGH = 1, PIN_Z = 2 };
enum { SIG_SLEEP = SIM_MAX_PINS, NSIGS };
enum { RESET_WATCHDOG = 1 };
/* How the core reached micronucleus's entry (docs/sim.md §12). */
enum { MN_JUMP, MN_POWER_ON, MN_RESET };

struct boot_rec {         /* a run of the micronucleus model */
	uint64_t t, end;          /* entered, left (or cut short) */
	uint8_t from;             /* MN_* */
	uint8_t cut;              /* a watchdog reset ended it */
};

/* Bits of the Timer/Counter block, the same on every AVR part that has
 * it (docs/sim.md §8.3); every other bit is the manifest's (sim_device). */
enum {
	T0B_CS = 0x07, T0B_WGM2 = 0x08, T0A_WGM = 0x03, T0A_COM = 0xF0,
	T0PS_PSR = 0x01, T0PS_TSM = 0x80,
	/* The USART block (docs/sim.md §8.6). */
	UA_UDRE = 0x20, UA_TXC = 0x40, UA_U2X = 0x02, UB_TXEN = 0x08,
	/* The USI (docs/sim.md §8.7). */
	USI_SIF = 0x80, USI_OIF = 0x40, USI_PF = 0x20, USI_DC = 0x10, USI_CNT = 0x0F,
	USI_SIE = 0x80, USI_OIE = 0x40, USI_WM = 0x30, USI_CS = 0x0C, USI_CS1 = 0x08,
	USI_CS0 = 0x04, USI_CLK = 0x02, USI_TC = 0x01,
};

struct reset_rec {
	uint64_t t;
	uint8_t cause;
	uint8_t reserved[8];
};

struct sim_gpio {
	uint8_t drive[SIM_MAX_PINS];      /* scripted: PIN_LOW, PIN_HIGH, PIN_Z */
	uint8_t level[SIM_MAX_PINS];      /* electrical: PIN_LOW, PIN_HIGH, PIN_Z */
	uint8_t prev_logic[SIM_MAX_PINS]; /* logic level before the last change */
	uint64_t changed_at[SIM_MAX_PINS];
	uint32_t warned;                  /* contention warned, per pin */
};

struct sim_timer0 {
	uint16_t presc;           /* the 10-bit prescaler */
	uint8_t block;            /* TCNT0 written: no compare match at the next timer clock */
	uint8_t down;             /* phase correct: counting down */
	uint8_t ocr[2];           /* effective OCR0A/OCR0B in the PWM modes */
};

struct sim_timer1 {
	uint8_t temp;             /* TEMP: the high byte of a 16-bit access (docs/sim.md §8.3.1) */
	uint8_t block;            /* TCNT1 written: no compare match at the next timer clock */
	uint16_t presc;           /* the ATtiny85's: Timer1's own 14-bit prescaler (§8.3.2) */
};

struct sim_wdt {
	uint64_t count;           /* cycles since the last restart */
	uint64_t window_end;      /* the WDCE window is open up to this time */
	uint8_t window;
};

struct sim {
	arena *a;
	struct sim_device dev;
	uint32_t ramend, data_size;
	uint32_t spmask;          /* the SP bits the part has (0x3ff with RAMEND 0x25f) */
	uint32_t flash_words, pcmask;
	uint16_t *flash;
	uint8_t *loaded;          /* per flash byte: loaded from the image */
	uint32_t image_bytes;     /* highest loaded byte + 1 */
	struct avr_insn *dec;     /* flash, predecoded */
	uint8_t *data;            /* the data space */

	uint32_t pc, ipc;         /* word addresses: next, and the current instruction */
	uint64_t now, cycles, asleep, in_reset, t_end;
	uint8_t state, sleep_mode, inhibit, sleep_req, reset_pending;
	uint64_t reset_left;
	enum sim_stop stop;
	uint32_t stop_pc;

	struct sim_gpio gpio;
	struct sim_timer0 t0;
	struct sim_timer1 t1;
	struct sim_wdt wdt;
	uint8_t io_owner[SIM_IO_SPAN];   /* by data address - 0x20: 1 + periphs[] index, 0 plain */
	const char *io_name[SIM_IO_SPAN];
	uint8_t warned_unmodelled[SIM_MAX_UNMODELLED];
	uint8_t unmodelled_at[SIM_IO_SPAN];  /* 1 + index into dev.unmodelled_*, 0 none */

	struct simc_host host;    /* what the script knows of the part */
	struct simc_script sc;    /* the script, its decoders, the regions and the timeline */

	struct reset_rec resets[SIM_MAX_RESETS];
	uint32_t nresets;
	/* The micronucleus 1.06 model (docs/sim.md §12): word addresses of
	 * its entry and of its USB handler's own path (0: off), its runs. */
	uint32_t mn_boot, mn_usb;
	uint8_t sleep_sig;        /* the timeline keeps the sleep signal (a VCD is written) */
	uint32_t ext_pullup;      /* pins a resistor on the board pulls up (D- behind micronucleus) */
	struct sim_usart_state {  /* docs/sim.md §8.6 */
		uint8_t level;            /* the TX line */
		uint8_t full, shifting;   /* a byte in UDR; a byte in the shift register */
		uint8_t buf, shift, bit;  /* the bytes, and the bit being sent (0 start .. 9 stop) */
		uint64_t next;            /* when the next bit starts */
	} us[SIM_MAX_USARTS];
	struct {                  /* the USI (docs/sim.md §8.7) */
		uint8_t clk;              /* USICLK as last written: the counter's clock select */
		uint8_t latch;            /* the output latch between USIDR bit 7 and SDA */
	} usi;
	struct sim_i2c *bus;      /* the script's i2c bus (§8.8), or NULL */
	uint8_t bus_sda, bus_scl; /* its pins */
	uint8_t bus_lv[2];        /* its lines, SDA and SCL */
	uint8_t mn_from;          /* MN_*: how the next entry is reached */
	uint64_t boot_left, in_boot;
	struct boot_rec boots[SIM_MAX_RESETS];
	uint32_t nboots;
	uint16_t min_sp;
	uint32_t stack_top;     /* the image's, when known (sim_set_stack_top); else 0 */

	FILE *trace;
	struct { uint16_t addr; uint8_t v; } tw[8];
	uint32_t ntw;
	uint8_t sei_out;          /* this instruction set I by writing SREG */

	/* --profile (§9.9): per flash word, the calls that entered there. */
	uint8_t prof_on, prof_full;
	struct sim_prof *prof;
	struct prof_frame *pstk;
	uint32_t npstk;
	uint64_t isr_total;       /* executed cycles spent in interrupts so far */
	uint64_t wake_mark;       /* the cycle a wake-up started, for the interrupt it serves */
	uint8_t waking;
	const struct sim_sym *syms;
	uint32_t nsyms;
};

struct sim_prof {
	uint64_t calls, min, max;
};

struct prof_frame {
	uint32_t entry;           /* word address, UINT32_MAX until an ISR's first instruction */
	uint16_t sp;              /* SP after the return address was pushed */
	uint8_t isr;
	uint64_t start;           /* executed cycles at the first instruction */
	uint64_t isr0;            /* isr_total then */
	uint64_t istart;          /* an interrupt: the cycles when it began */
};

static int prof_push(struct sim *s, uint32_t entry);

static uint16_t get_sp(const struct sim *s)
{
	return (uint16_t)(s->data[SPL_ADDR] | (s->data[SPH_ADDR] << 8));
}

static void set_sp(struct sim *s, uint32_t sp)
{
	sp &= s->spmask;   /* the bits SPH has: up to RAMEND's highest */
	s->data[SPL_ADDR] = (uint8_t)sp;
	s->data[SPH_ADDR] = (uint8_t)(sp >> 8);
}

static void sample_sp(struct sim *s)
{
	uint16_t sp = get_sp(s);
	if (sp < s->min_sp)
		s->min_sp = sp;
}

static uint8_t reg(const struct sim *s, int r)
{
	return s->data[s->dev.reg[r]];
}

static uint8_t *regp(struct sim *s, int r)
{
	return &s->data[s->dev.reg[r]];
}

DIAG_PRINTF(2, 3)
static void fail(struct sim *s, const char *fmt, ...)
{
	if (s->stop != SIM_RUNNING)
		return;
	char msg[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	error_plain("at 0x%04" PRIx32 " (cycle %" PRIu64 "): %s", 2 * s->ipc, s->cycles, msg);
	s->stop = SIM_STOP_ERROR;
	s->stop_pc = s->ipc;
}

static void trace_event(struct sim *s, uint64_t t, const char *fmt, ...) DIAG_PRINTF(3, 4);
static void trace_event(struct sim *s, uint64_t t, const char *fmt, ...)
{
	if (!s->trace)
		return;
	va_list ap;
	va_start(ap, fmt);
	fprintf(s->trace, "%10" PRIu64 "  ----  ", t);
	vfprintf(s->trace, fmt, ap);
	fputc('\n', s->trace);
	va_end(ap);
}

/* ---- the timeline ------------------------------------------------------------------- */

static void record(struct sim *s, uint64_t t, int sig, int v)
{
	if (sig == SIG_SLEEP && !s->sleep_sig)
		return;
	simc_record(&s->sc.tl, t, sig, v);
}

/* ---- GPIO and pin interrupts (§8.1, §8.2) ------------------------------------------- */

static int clkio_runs(const struct sim *s)
{
	/* (In the bootloader the core runs too: the prescaler counts on.) */
	return s->state == ST_RUN || s->state == ST_BOOT ||
	       (s->state == ST_SLEEP && s->sleep_mode == SM_IDLE);
}

static uint8_t rd(const struct sim *s, uint16_t addr)
{
	return addr ? s->data[addr] : 0;
}

static void usart_line(struct sim *s, uint64_t t);

static void pin_logic_changed(struct sim *s, int p, int level, uint64_t t)
{
	const struct sim_device *d = &s->dev;
	for (unsigned k = 0; k < d->nirqs; k++) {
		const struct sim_irq *q = &d->irqs[k];
		if (q->src == SIM_PCINT) {
			for (unsigned b = 0; b < 8; b++)
				if (q->pins[b] == p && (rd(s, q->pcmsk) & (1u << b)))
					s->data[q->fl] |= q->fl_mask;
		} else if (q->src == SIM_INT0 && p == d->int0_pin && clkio_runs(s)) {
			unsigned isc = rd(s, d->reg[SIM_ISC]) & 3;
			if (isc == 1 || (isc == 2 && !level) || (isc == 3 && level))
				s->data[q->fl] |= q->fl_mask;
		}
	}
	simc_uart_pin(&s->sc, p, t, level);
}

/* The USART that drives pin p (its TX, while TXEN), or -1. */
static int usart_on(const struct sim *s, int p)
{
	for (unsigned u = 0; u < s->dev.nusarts; u++)
		if (s->dev.usarts[u].tx == p && (rd(s, s->dev.usarts[u].ctrl_b) & UB_TXEN))
			return (int)u;
	return -1;
}

/* ---- the USI in two-wire mode and the i2c bus (§8.7, §8.8) ------------------------- */

static int usi_twowire(const struct sim *s)
{
	return s->dev.usi.control && (s->data[s->dev.usi.control] & USI_WM) >= 0x20;
}

static int usi_pin(const struct sim *s, int p)
{
	return s->dev.usi.control && (p == s->dev.usi.sda || p == s->dev.usi.scl);
}

/* The output latch follows USIDR bit 7 while it is open: always with the
 * software clock, while SCL is low when the external clock shifts on its
 * rising edge (high on its falling edge). */
static void usi_latch(struct sim *s, int scl)
{
	uint8_t cr = s->data[s->dev.usi.control];
	if (!(cr & USI_CS1) || scl == ((cr & USI_CS0) != 0))
		s->usi.latch = (uint8_t)(s->data[s->dev.usi.data] >> 7);
}

static void usi_count(struct sim *s)
{
	uint8_t *sr = &s->data[s->dev.usi.status];
	uint8_t c = (uint8_t)((*sr + 1) & USI_CNT);
	*sr = (uint8_t)((*sr & ~USI_CNT) | c);
	if (c == 0) {
		*sr |= USI_OIF;
		s->data[s->dev.usi.buffer] = s->data[s->dev.usi.data];
	}
}

static int pin_logic(const struct sim *s, int p)
{
	return s->gpio.level[p] == PIN_HIGH;
}

static void usi_shift(struct sim *s, int in)
{
	uint8_t *dr = &s->data[s->dev.usi.data];
	*dr = (uint8_t)(*dr << 1 | (in & 1));
}

/* Whether the part pulls pin p low: a scripted low; an output driving
 * low; in two-wire mode the USI's pins are open drain, SDA low while
 * PORT or the latch is 0, SCL while PORT is 0 or the USI holds it (a
 * start detected; a counter overflow in mode 3). */
static int pulls_low(const struct sim *s, int p)
{
	const struct sim_port *pt = &s->dev.ports[p / 8];
	unsigned m = 1u << (p % 8);
	if (s->gpio.drive[p] == PIN_LOW)
		return 1;
	if (!(s->data[pt->ddr] & m))
		return 0;
	if (!(s->data[pt->port] & m))
		return 1;
	if (!usi_twowire(s) || !usi_pin(s, p))
		return 0;
	if (p == s->dev.usi.sda)
		return !s->usi.latch;
	uint8_t sr = s->data[s->dev.usi.status];
	return (sr & USI_SIF) || ((s->data[s->dev.usi.control] & USI_WM) == 0x30 && (sr & USI_OIF));
}

/* The USI sees what happened on the bus: a start or a stop sets its flag;
 * the external clock shifts the data register on one edge and, unless
 * USICLK selected the USITC strobe, counts both. */
static void usi_edges(struct sim *s, unsigned ev, int sda, int scl)
{
	if (!usi_twowire(s) || s->bus_sda != s->dev.usi.sda || s->bus_scl != s->dev.usi.scl)
		return;
	uint8_t cr = s->data[s->dev.usi.control];
	uint8_t *sr = &s->data[s->dev.usi.status];
	if (ev & SIM_I2C_START)
		*sr |= USI_SIF;
	if (ev & SIM_I2C_STOP)
		*sr |= USI_PF;
	if ((cr & USI_CS1) && (ev & (SIM_I2C_RISE | SIM_I2C_FALL))) {
		if (((ev & SIM_I2C_RISE) && !(cr & USI_CS0)) || ((ev & SIM_I2C_FALL) && (cr & USI_CS0)))
			usi_shift(s, sda);
		if (!s->usi.clk)
			usi_count(s);
	}
	usi_latch(s, scl);
}

/* The bus's lines at time t from what the part pulls; the USI's answer
 * may pull again (its latch, its start hold), so until nothing moves. */
static void bus_update(struct sim *s, uint64_t t)
{
	for (int k = 0; k < 8; k++) {
		int sda, scl;
		unsigned ev = sim_i2c_lines(s->bus, t, pulls_low(s, s->bus_sda),
					    pulls_low(s, s->bus_scl), &sda, &scl);
		s->bus_lv[0] = (uint8_t)sda;
		s->bus_lv[1] = (uint8_t)scl;
		if (!ev)
			return;
		usi_edges(s, ev, sda, scl);
	}
}

/* Recomputes every pin's level at time t (§8.1). */
static void pins_update(struct sim *s, uint64_t t)
{
	struct sim_gpio *g = &s->gpio;
	int pud = (rd(s, s->dev.reg[SIM_PUD]) & s->dev.pud) != 0;
	if (s->bus)
		bus_update(s, t);
	for (int p = 0; p < s->dev.npins; p++) {
		if (!s->dev.pin_names[p][0])
			continue;
		const struct sim_port *pt = &s->dev.ports[p / 8];
		uint8_t ddr = s->data[pt->ddr], port = s->data[pt->port];
		unsigned m = 1u << (p % 8);
		int v, u = usart_on(s, p);
		if (s->bus && (p == s->bus_sda || p == s->bus_scl)) {
			v = s->bus_lv[p == s->bus_scl] ? PIN_HIGH : PIN_LOW;
		} else if (usi_twowire(s) && usi_pin(s, p)) {
			/* open drain, and no bus: low, or what the script drives */
			v = pulls_low(s, p) ? PIN_LOW : g->drive[p] == PIN_HIGH ? PIN_HIGH : PIN_Z;
		} else if (u >= 0 || (ddr & m)) {
			v = u >= 0 ? (s->us[u].level ? PIN_HIGH : PIN_LOW) : (port & m) ? PIN_HIGH : PIN_LOW;
			if (g->drive[p] != PIN_Z && g->drive[p] != v && !(g->warned & (1u << p))) {
				g->warned |= 1u << p;
				warning_plain("%s is an output driving %s while the script drives it %s at "
					      "cycle %" PRIu64 "; the output wins", s->dev.pin_names[p],
					      v ? "high" : "low", g->drive[p] ? "high" : "low", t);
			}
		} else if (g->drive[p] != PIN_Z) {
			v = g->drive[p];
		} else {
			v = ((port & m) && !pud) || (s->ext_pullup & (1u << p)) ? PIN_HIGH : PIN_Z;
		}
		if (v == g->level[p])
			continue;
		int was = g->level[p] == PIN_HIGH, is = v == PIN_HIGH;
		g->level[p] = (uint8_t)v;
		record(s, t, p, v);
		if (was != is) {
			g->prev_logic[p] = (uint8_t)was;
			g->changed_at[p] = t;
			pin_logic_changed(s, p, is, t);
		}
	}
}

/* PINx through the synchroniser: the levels of the cycle before now. */
static uint8_t pins_read(const struct sim *s, unsigned port)
{
	const struct sim_gpio *g = &s->gpio;
	uint8_t v = 0;
	for (unsigned b = 0; b < 8; b++) {
		unsigned p = 8 * port + b;
		if (p >= s->dev.npins || !s->dev.pin_names[p][0])
			continue;
		int l = g->changed_at[p] >= s->now ? g->prev_logic[p] : g->level[p] == PIN_HIGH;
		v = (uint8_t)(v | (l << b));
	}
	return v;
}

static uint8_t merge(uint8_t old, uint8_t v, uint8_t mask)
{
	return (uint8_t)((old & ~mask) | (v & mask));
}

static uint8_t gpio_read(struct sim *s, uint16_t addr)
{
	for (unsigned k = 0; k < s->dev.nports; k++)
		if (addr == s->dev.ports[k].pin)
			return pins_read(s, k);
	return s->data[addr];
}

static void gpio_write(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask)
{
	int done = 0;
	for (unsigned k = 0; k < s->dev.nports && !done; k++) {
		const struct sim_port *pt = &s->dev.ports[k];
		if (addr == pt->pin) {
			s->data[pt->port] ^= (uint8_t)(v & mask & pt->mask);
			done = 1;
		} else if (addr == pt->ddr || addr == pt->port) {
			s->data[addr] = merge(s->data[addr], v, mask) & pt->mask;
			done = 1;
		}
	}
	if (!done)   /* the register holding pud */
		s->data[addr] = merge(s->data[addr], v, mask);
	pins_update(s, s->t_end);
}

static void gpio_reset(struct sim *s)
{
	s->gpio.warned = 0;
	pins_update(s, s->now);
}

/* A register that holds interrupt flags (FLAGS): a flag is cleared by
 * writing a one to it (and every bit of the register is a flag, the
 * models' and the others'); the rest of it is stored. */
static uint8_t extint_read(struct sim *s, uint16_t addr)
{
	return s->data[addr];
}

static void extint_write(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask)
{
	int flags = 0;
	for (unsigned k = 0; k < s->dev.nirqs; k++)
		flags |= s->dev.irqs[k].fl == addr && s->dev.irqs[k].src != SIM_WDTI;
	if (flags)
		s->data[addr] &= (uint8_t)~(v & mask);
	else
		s->data[addr] = merge(s->data[addr], v, mask);
}

/* ---- Timer0 (§8.3) ------------------------------------------------------------------ */

static unsigned t0_wgm(const struct sim *s)
{
	return ((reg(s, SIM_T0B) >> 1) & 4) | (reg(s, SIM_T0A) & 3);
}

static int t0_pwm(unsigned wgm)
{
	return wgm != 0 && wgm != 2;
}

static unsigned t0_div(const struct sim *s)
{
	static const uint16_t by[8] = {0, 1, 8, 64, 256, 1024, 0, 0};
	return by[reg(s, SIM_T0B) & 7];
}

/* Sets the flag of the interrupt source src (FLAGS, docs/sim.md §4). */
static void raise_flag(struct sim *s, int src)
{
	for (unsigned k = 0; k < s->dev.nirqs; k++)
		if (s->dev.irqs[k].src == src)
			s->data[s->dev.irqs[k].fl] |= s->dev.irqs[k].fl_mask;
}

static void t0_tick(struct sim *s)
{
	struct sim_timer0 *t = &s->t0;
	unsigned wgm = t0_wgm(s);
	int pwm = t0_pwm(wgm);
	uint8_t *tcnt = regp(s, SIM_T0CNT);
	uint8_t ocra = pwm ? t->ocr[0] : reg(s, SIM_T0OCA);
	uint8_t ocrb = pwm ? t->ocr[1] : reg(s, SIM_T0OCB);
	if (!t->block) {
		if (*tcnt == ocra)
			raise_flag(s, SIM_T0CMPA);
		if (*tcnt == ocrb)
			raise_flag(s, SIM_T0CMPB);
	}
	t->block = 0;
	uint8_t top = (wgm & 4) ? ocra : 0xFF;
	switch (wgm) {
	case 0:
		if (++*tcnt == 0)
			raise_flag(s, SIM_T0OVF);
		break;
	case 2:
		if (*tcnt == ocra)
			*tcnt = 0;
		else if (++*tcnt == 0)
			raise_flag(s, SIM_T0OVF);
		break;
	case 3: case 7:
		if (*tcnt == top) {
			*tcnt = 0;
			raise_flag(s, SIM_T0OVF);
			t->ocr[0] = reg(s, SIM_T0OCA);
			t->ocr[1] = reg(s, SIM_T0OCB);
		} else {
			++*tcnt;
		}
		break;
	default: /* 1, 5: phase correct */
		if (!t->down) {
			if (*tcnt >= top) {
				t->down = 1;
				t->ocr[0] = reg(s, SIM_T0OCA);
				t->ocr[1] = reg(s, SIM_T0OCB);
				if (*tcnt)
					--*tcnt;
			} else {
				++*tcnt;
			}
		} else if (*tcnt == 0) {
			t->down = 0;
			raise_flag(s, SIM_T0OVF);
			++*tcnt;
		} else {
			--*tcnt;
		}
		break;
	}
}

/* Cycles until the next timer clock; 0 when there is none to come. */
static uint64_t t0_next(const struct sim *s)
{
	if (!s->dev.reg[SIM_T0B])
		return 0;
	unsigned n = t0_div(s);
	if (!n || (reg(s, SIM_T0PS) & T0PS_TSM))
		return 0;
	return n - (s->t0.presc & (n - 1));
}

/* Cycles until the next timer clock that sets a flag (an overflow or a
 * compare match, in normal mode), for time that runs while the core
 * waits: the clocks between change TCNT0 only, which t0_step does in
 * one go. In the other modes, the next timer clock. */
static uint64_t t0_wait(const struct sim *s)
{
	uint64_t first = t0_next(s);
	if (!first || t0_wgm(s) != 0 || s->t0.block)
		return first;
	unsigned by = t0_div(s), tcnt = reg(s, SIM_T0CNT);
	unsigned j = 256 - tcnt;
	unsigned a = ((reg(s, SIM_T0OCA) - tcnt) & 0xFF) + 1, b = ((reg(s, SIM_T0OCB) - tcnt) & 0xFF) + 1;
	if (a < j)
		j = a;
	if (b < j)
		j = b;
	return first + (uint64_t)(j - 1) * by;
}

static void t0_step(struct sim *s, uint32_t n)
{
	struct sim_timer0 *t = &s->t0;
	if (!s->dev.reg[SIM_T0B])
		return;   /* the part has no Timer/Counter0 */
	if (reg(s, SIM_T0PS) & T0PS_TSM)
		return;  /* prescaler held in reset */
	unsigned by = t0_div(s);
	if (!by) {
		t->presc = (uint16_t)((t->presc + n) & 1023);
		return;
	}
	/* From timer clock to timer clock (the prescaler's output is a carry
	 * out of its low bits), not cycle by cycle. */
	while (n) {
		uint32_t to = by - (t->presc & (by - 1));
		if (n < to) {
			t->presc = (uint16_t)((t->presc + n) & 1023);
			return;
		}
		t->presc = (uint16_t)((t->presc + to) & 1023);
		n -= to;
		t0_tick(s);
	}
}

static uint8_t t0_read(struct sim *s, uint16_t addr)
{
	return s->data[addr];
}

static void t0_write(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask)
{
	const struct sim_device *d = &s->dev;
	uint8_t *p = &s->data[addr];
	if (addr == d->reg[SIM_T0PS]) {
		*p = merge(*p, v, mask);
		if (*p & T0PS_PSR) {
			s->t0.presc = 0;
			if (!(*p & T0PS_TSM))
				*p &= (uint8_t)~T0PS_PSR;
		}
		return;
	}
	if (addr == d->reg[SIM_T0CNT]) {
		*p = merge(*p, v, mask);
		s->t0.block = 1;
		return;
	}
	int was_pwm = t0_pwm(t0_wgm(s));
	if (addr == d->reg[SIM_T0B])
		*p = merge(*p, v, mask) & 0x0F;  /* FOC0A/FOC0B are strobes (§8.3) */
	else
		*p = merge(*p, v, mask);
	unsigned wgm = t0_wgm(s);
	if (addr == d->reg[SIM_T0A] || addr == d->reg[SIM_T0B]) {
		uint8_t a = reg(s, SIM_T0A), cs = reg(s, SIM_T0B) & 7;
		if (a & 0xF0)
			fail(s, "%s = 0x%02x drives the output compare pins (COM0A/COM0B), which the "
			     "simulator does not model", d->reg_name[SIM_T0A], a);
		else if (cs >= 6)
			fail(s, "%s selects the external clock on T0 (CS0 = %u), which the simulator "
			     "does not model", d->reg_name[SIM_T0B], cs);
		else if (wgm == 4 || wgm == 6)
			fail(s, "Timer0 waveform mode %u is reserved", wgm);
		if (t0_pwm(wgm) && !was_pwm) {
			s->t0.ocr[0] = reg(s, SIM_T0OCA);
			s->t0.ocr[1] = reg(s, SIM_T0OCB);
		}
	}
	if (!t0_pwm(wgm) && addr == d->reg[SIM_T0OCA])
		s->t0.ocr[0] = *p;
	if (!t0_pwm(wgm) && addr == d->reg[SIM_T0OCB])
		s->t0.ocr[1] = *p;
}

static void t0_reset(struct sim *s)
{
	memset(&s->t0, 0, sizeof s->t0);
}

/* ---- Timer1, the 16-bit Timer/Counter (§8.3.1) ----------------------------------------- */

/* TCNT1, OCR1A and OCR1B are two bytes, the low one at the register's
 * address; ICR1 and input capture are not modelled. Timer1 counts from
 * the prescaler Timer0 has (one 10-bit prescaler, GTCCR's PSRSYNC and
 * TSM), in normal mode (WGM 0) or CTC with OCR1A as TOP (WGM 4). */
static unsigned t1_wgm(const struct sim *s)
{
	if (s->dev.t1_small)   /* TCCR1's CTC1: CTC with OCR1C as TOP */
		return reg(s, SIM_T1B) & 0x80 ? 4 : 0;
	return ((reg(s, SIM_T1B) >> 1) & 0x0C) | (reg(s, SIM_T1A) & 3);
}

static unsigned t1_div(const struct sim *s)
{
	static const uint16_t by[8] = {0, 1, 8, 64, 256, 1024, 0, 0};
	if (s->dev.t1_small) {   /* CS13:0: the clock divided by 2^(cs - 1) */
		unsigned cs = reg(s, SIM_T1B) & 15;
		return cs ? 1u << (cs - 1) : 0;
	}
	return by[reg(s, SIM_T1B) & 7];
}

static uint32_t t1_get(const struct sim *s, int r)
{
	uint16_t a = s->dev.reg[r];
	if (s->dev.t1_small)
		return s->data[a];
	return (uint32_t)s->data[a] | (uint32_t)s->data[a + 1] << 8;
}

/* The counter's last value before it wraps: 0xFFFF, the ATtiny85's 0xFF. */
static uint32_t t1_max(const struct sim *s)
{
	return s->dev.t1_small ? 0xFF : 0xFFFF;
}

/* The prescaler the timer counts from: Timer0's, the ATtiny85's own. */
static uint16_t t1_presc(const struct sim *s)
{
	return s->dev.t1_small ? s->t1.presc : s->t0.presc;
}

static int t1_held(const struct sim *s)
{
	return s->dev.reg[SIM_T0PS] && (reg(s, SIM_T0PS) & T0PS_TSM);
}

/* The timer clocks in the next n cycles, from the shared prescaler. */
static uint64_t t1_ticks(const struct sim *s, uint64_t n)
{
	if (!s->dev.reg[SIM_T1B] || t1_held(s))
		return 0;
	unsigned by = t1_div(s);
	if (!by)
		return 0;
	return ((t1_presc(s) & (by - 1)) + n) / by;
}

/* k timer clocks: the flags each sets, TCNT1 after them. A compare match
 * is flagged at the timer clock at which TCNT1 equals OCR1x, as Timer0's
 * (§8.3), except at the first clock after TCNT1 was written. */
static void t1_advance(struct sim *s, uint64_t k)
{
	if (!k)
		return;
	uint32_t c = t1_get(s, SIM_T1CNT), a = t1_get(s, SIM_T1OCA), b = t1_get(s, SIM_T1OCB);
	uint32_t max = t1_max(s);
	if (t1_wgm(s) == 0) {
		/* the counts seen at the k clocks are c, c + 1, ..., c + k - 1 */
		uint64_t da = (a - c) & max, db = (b - c) & max;
		if (s->t1.block) {
			da = da ? da : max + 1;
			db = db ? db : max + 1;
		}
		if (da < k)
			raise_flag(s, SIM_T1CMPA);
		if (db < k)
			raise_flag(s, SIM_T1CMPB);
		if (c + k > max)
			raise_flag(s, SIM_T1OVF);
		c = (uint32_t)((c + k) & max);
	} else if (s->dev.t1_small) {   /* CTC1: cleared after OCR1C, TOV1 set there */
		uint32_t top = t1_get(s, SIM_T1TOP);
		for (uint64_t i = 0; i < k; i++) {
			int blk = s->t1.block && i == 0;
			if (!blk && c == a)
				raise_flag(s, SIM_T1CMPA);
			if (!blk && c == b)
				raise_flag(s, SIM_T1CMPB);
			if (c == top) {
				c = 0;
				raise_flag(s, SIM_T1OVF);
			} else {
				c = (c + 1) & max;
			}
		}
	} else {   /* CTC: cleared at the clock after TOP, OCF1A set there */
		for (uint64_t i = 0; i < k; i++) {
			int blk = s->t1.block && i == 0;
			if (!blk && c == b)
				raise_flag(s, SIM_T1CMPB);
			if (c == a) {
				if (!blk)
					raise_flag(s, SIM_T1CMPA);
				c = 0;
			} else if (++c > 0xFFFF) {
				c = 0;
				raise_flag(s, SIM_T1OVF);
			}
		}
	}
	s->t1.block = 0;
	s->data[s->dev.reg[SIM_T1CNT]] = (uint8_t)c;
	if (!s->dev.t1_small)
		s->data[s->dev.reg[SIM_T1CNT] + 1] = (uint8_t)(c >> 8);
}

/* Cycles to the next timer clock that sets a flag, for time that runs
 * while the core waits (0: none to come). */
static uint64_t t1_wait(const struct sim *s)
{
	if (!s->dev.reg[SIM_T1B] || t1_held(s))
		return 0;
	unsigned by = t1_div(s);
	if (!by)
		return 0;
	uint64_t first = by - (t1_presc(s) & (by - 1));
	if (s->t1.block || t1_wgm(s) != 0)
		return first;
	uint32_t c = t1_get(s, SIM_T1CNT), max = t1_max(s);
	uint64_t j = max + 1 - c;
	uint64_t a = ((t1_get(s, SIM_T1OCA) - c) & max) + 1, b = ((t1_get(s, SIM_T1OCB) - c) & max) + 1;
	if (a < j)
		j = a;
	if (b < j)
		j = b;
	return first + (j - 1) * by;
}

static uint8_t t1_read(struct sim *s, uint16_t addr)
{
	uint16_t cnt = s->dev.reg[SIM_T1CNT];
	if (s->dev.t1_small)   /* 8 bits: no TEMP */
		return s->data[addr];
	if (addr == cnt)   /* reading the low byte latches the high one in TEMP */
		s->t1.temp = s->data[cnt + 1];
	if (addr == cnt + 1)
		return s->t1.temp;
	return s->data[addr];   /* OCR1A and OCR1B are read directly */
}

static void t1_write(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask)
{
	const struct sim_device *d = &s->dev;
	uint8_t *p = &s->data[addr];
	if (d->t1_small) {   /* the ATtiny85's: 8 bits, no TEMP (§8.3.2) */
		*p = merge(*p, v, mask);
		if (addr == d->reg[SIM_T1CNT])
			s->t1.block = 1;
		if (addr == d->reg[SIM_T1B] && (*p & 0x70))
			fail(s, "%s = 0x%02x drives OC1A or runs PWM1A, which the simulator does not "
			     "model (CS1 and CTC1 are)", d->reg_name[SIM_T1B], *p);
		return;
	}
	for (int r = SIM_T1CNT; r <= SIM_T1OCB; r++) {
		if (addr == d->reg[r] + 1) {   /* the high byte goes to TEMP */
			s->t1.temp = merge(s->t1.temp, v, mask);
			return;
		}
		if (addr == d->reg[r]) {       /* the low byte writes both */
			*p = merge(*p, v, mask);
			s->data[addr + 1] = s->t1.temp;
			if (r == SIM_T1CNT)
				s->t1.block = 1;
			return;
		}
	}
	*p = merge(*p, v, mask);
	uint8_t a = reg(s, SIM_T1A), cs = reg(s, SIM_T1B) & 7;
	unsigned wgm = t1_wgm(s);
	if (a & 0xF0)
		fail(s, "%s = 0x%02x drives the output compare pins (COM1A/COM1B), which the simulator "
		     "does not model", d->reg_name[SIM_T1A], a);
	else if (cs >= 6)
		fail(s, "%s selects the external clock on T1 (CS1 = %u), which the simulator does not "
		     "model", d->reg_name[SIM_T1B], cs);
	else if (wgm != 0 && wgm != 4)
		fail(s, "Timer1 waveform mode %u is not modelled (normal mode, 0, and CTC on OCR1A, 4, are)",
		     wgm);
}

static void t1_reset(struct sim *s)
{
	memset(&s->t1, 0, sizeof s->t1);
}

/* ---- the watchdog (§8.5) -------------------------------------------------------------- */

static int wdt_wde(const struct sim *s)
{
	return (reg(s, SIM_WDT) & s->dev.wde) || (reg(s, SIM_RSTF) & s->dev.wdrf);
}

static int wdt_runs(const struct sim *s)
{
	return wdt_wde(s) || (reg(s, SIM_WDT) & s->dev.wdie);
}

static unsigned wdt_wdp(const struct sim *s)
{
	uint8_t v = reg(s, SIM_WDT);
	return (v & 7) | ((v & s->dev.wdp3) >> 2);
}

static uint64_t wdt_period(const struct sim *s)
{
	unsigned wdp = wdt_wdp(s);
	if (wdp > 9)
		wdp = 9;  /* reserved; refused when written */
	uint64_t p = muldiv(2048ull << wdp, s->dev.clock_hz, 128000);
	return p ? p : 1;
}

static void wdt_timeout(struct sim *s, uint64_t t)
{
	uint8_t *w = regp(s, SIM_WDT);
	int wde = wdt_wde(s), wdie = (*w & s->dev.wdie) != 0;
	if (wde && (!wdie || (*w & s->dev.wdif))) {
		if (!s->reset_pending)
			trace_event(s, t, "watchdog timeout: reset");
		s->reset_pending = 1;
	} else if (wdie) {
		*w |= s->dev.wdif;
		trace_event(s, t, "watchdog timeout: WDIF");
	}
}

static void wdt_step(struct sim *s, uint64_t n)
{
	if (!wdt_runs(s)) {
		s->wdt.count = 0;
		return;
	}
	uint64_t t = s->now;
	while (n && !s->reset_pending) {
		uint64_t left = wdt_period(s) - s->wdt.count;
		if (n < left) {
			s->wdt.count += n;
			return;
		}
		n -= left;
		t += left;
		s->wdt.count = 0;
		wdt_timeout(s, t);
	}
}

static uint8_t wdt_read(struct sim *s, uint16_t addr)
{
	uint8_t v = s->data[addr];
	if (addr == s->dev.reg[SIM_WDT]) {
		if (reg(s, SIM_RSTF) & s->dev.wdrf)
			v |= s->dev.wde;
		if (s->wdt.window && s->now <= s->wdt.window_end)
			v |= s->dev.wdce;
	}
	return v;
}

static void wdt_write(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask)
{
	uint8_t *p = &s->data[addr];
	if (addr == s->dev.reg[SIM_RSTF]) {
		*p &= (uint8_t)~(~v & mask & 0x0F);  /* flags are cleared by writing 0 */
		return;
	}
	uint8_t old = *p, nv = merge(old, v, mask);
	int open = s->wdt.window && s->t_end <= s->wdt.window_end;
	uint8_t keep = s->dev.wde | 7 | s->dev.wdp3;
	uint8_t res = (uint8_t)(nv & s->dev.wdie);
	if (open) {
		res |= nv & keep;
		s->wdt.window = 0;
	} else {
		res |= (old & keep) | (nv & s->dev.wde);
	}
	res |= old & s->dev.wdif;
	if (v & mask & s->dev.wdif)
		res &= (uint8_t)~s->dev.wdif;
	if ((nv & (s->dev.wdce | s->dev.wde)) == (s->dev.wdce | s->dev.wde) && (mask & s->dev.wdce)) {
		s->wdt.window = 1;
		s->wdt.window_end = s->t_end + 4;
	}
	int ran = wdt_runs(s);
	*p = res;
	if (!ran)
		s->wdt.count = 0;
	unsigned wdp = wdt_wdp(s);
	if (wdp > 9)
		fail(s, "%s = 0x%02x selects the reserved watchdog prescaler %u",
		     s->dev.reg_name[SIM_WDT], res, wdp);
}

static void wdt_reset(struct sim *s)
{
	memset(&s->wdt, 0, sizeof s->wdt);
}

/* ---- the USART's transmitter (§8.6) --------------------------------------------- */

/* Cycles per bit: (16, or 8 with U2X) x (UBRR + 1). */
static uint64_t usart_bit(const struct sim *s, const struct sim_usart *u)
{
	unsigned ubrr = (unsigned)(s->data[u->baud] | s->data[u->baud + 1] << 8) & 0x0FFF;
	return (uint64_t)((s->data[u->ctrl_a] & UA_U2X) ? 8 : 16) * (ubrr + 1);
}

/* The time of the next edge any transmitter makes, or UINT64_MAX. */
static uint64_t usart_next(const struct sim *s)
{
	uint64_t t = UINT64_MAX;
	for (unsigned k = 0; k < s->dev.nusarts; k++)
		if (s->us[k].shifting && s->us[k].next < t)
			t = s->us[k].next;
	return t;
}

/* The transmitter of USART k at its next bit: the start bit, eight bits
 * least significant first, the stop bit; then the next byte from UDR, or
 * idle with TXC set. */
static void usart_step(struct sim *s, unsigned k)
{
	struct sim_usart_state *u = &s->us[k];
	const struct sim_usart *d = &s->dev.usarts[k];
	uint64_t t = u->next;
	if (u->bit == 10) {
		if (u->full) {
			u->shift = u->buf;
			u->full = 0;
			u->bit = 0;
		} else {
			u->shifting = 0;
			s->data[d->ctrl_a] |= UA_TXC;
			return;
		}
	}
	u->level = (uint8_t)(u->bit == 0 ? 0 : u->bit == 9 ? 1 : (u->shift >> (u->bit - 1)) & 1);
	u->bit++;
	u->next = t + usart_bit(s, d);
	pins_update(s, t);
}

static void usart_line(struct sim *s, uint64_t t)
{
	uint64_t n;
	while ((n = usart_next(s)) <= t)
		for (unsigned k = 0; k < s->dev.nusarts; k++)
			if (s->us[k].shifting && s->us[k].next == n)
				usart_step(s, k);
}

static int usart_of(const struct sim *s, uint16_t addr)
{
	for (unsigned k = 0; k < s->dev.nusarts; k++) {
		const struct sim_usart *d = &s->dev.usarts[k];
		if (addr == d->ctrl_a || addr == d->ctrl_b || addr == d->ctrl_c || addr == d->data ||
		    addr == d->baud || addr == d->baud + 1)
			return (int)k;
	}
	return -1;
}

static uint8_t usart_read(struct sim *s, uint16_t addr)
{
	int k = usart_of(s, addr);
	const struct sim_usart *d = &s->dev.usarts[k];
	if (addr == d->ctrl_a)
		return (uint8_t)((s->data[addr] & ~UA_UDRE) | (s->us[k].full ? 0 : UA_UDRE));
	if (addr == d->data)
		return 0;   /* the receiver is not modelled */
	return s->data[addr];
}

static void usart_write(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask)
{
	int k = usart_of(s, addr);
	const struct sim_usart *d = &s->dev.usarts[k];
	struct sim_usart_state *u = &s->us[k];
	if (addr == d->ctrl_a) {   /* TXC is cleared by writing a one; UDRE reads only */
		uint8_t keep = s->data[addr] & UA_TXC & (uint8_t)~(v & mask);
		s->data[addr] = (uint8_t)((merge(s->data[addr], v, mask) & ~(UA_TXC | UA_UDRE)) | keep);
		return;
	}
	if (addr == d->data) {
		if (!(s->data[d->ctrl_b] & UB_TXEN) || u->full)
			return;   /* (a full UDR drops the byte, as on the part) */
		u->buf = v;
		u->full = 1;
		if (!u->shifting) {   /* into the shift register at once: its start bit begins */
			u->shifting = 1;
			u->bit = 10;
			u->next = s->t_end;
		}
		return;
	}
	s->data[addr] = merge(s->data[addr], v, mask);
	if (addr == d->ctrl_b) {
		if (!(s->data[addr] & UB_TXEN))
			u->shifting = u->full = 0;
		u->level = 1;
		pins_update(s, s->t_end);
	}
	if (addr == d->ctrl_c && s->data[addr] != 0x06)
		fail(s, "%s = 0x%02x: the simulator models 8N1 only (0x06)", s->io_name[addr - 0x20],
		     s->data[addr]);
}

static void usart_reset(struct sim *s)
{
	memset(s->us, 0, sizeof s->us);
	for (unsigned k = 0; k < s->dev.nusarts; k++) {
		s->us[k].level = 1;
		s->data[s->dev.usarts[k].ctrl_a] = UA_UDRE;
		s->data[s->dev.usarts[k].ctrl_c] = 0x06;   /* 8N1 at reset */
	}
}

/* ---- the USI's registers (§8.7) -------------------------------------------------------- */

static uint8_t usi_read(struct sim *s, uint16_t addr)
{
	const struct sim_usi *u = &s->dev.usi;
	if (addr == u->status) {
		int dc = usi_twowire(s) && s->usi.latch != pin_logic(s, u->sda);
		return (uint8_t)((s->data[addr] & ~USI_DC) | (dc ? USI_DC : 0));
	}
	if (addr == u->control)
		return s->data[addr] & (uint8_t)~(USI_TC | USI_CLK);   /* strobes read 0 */
	return s->data[addr];
}

static void usi_write(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask)
{
	const struct sim_usi *u = &s->dev.usi;
	uint8_t w = v & mask;
	if (addr == u->buffer)
		return;   /* read only */
	if (addr == u->status) {
		/* the flags are cleared by writing 1, USIDC reads only; the counter is set */
		uint8_t flags = s->data[addr] & (USI_SIF | USI_OIF | USI_PF) & (uint8_t)~w;
		s->data[addr] = (uint8_t)(flags | (merge(s->data[addr], v, mask) & USI_CNT));
	} else if (addr == u->data) {
		s->data[addr] = merge(s->data[addr], v, mask);
	} else {
		uint8_t old = s->data[addr];
		s->data[addr] = merge(s->data[addr], v, mask) & (uint8_t)~(USI_TC | USI_CLK);
		if (mask & USI_CLK)
			s->usi.clk = (v & USI_CLK) != 0;
		uint8_t cr = s->data[addr];
		if ((cr & USI_WM) == 0x10)
			fail(s, "%s = 0x%02x: the USI's three-wire mode is not modelled", s->io_name[addr - 0x20],
			     cr);
		else if ((cr & USI_CS) == 0x04)
			fail(s, "%s = 0x%02x: the USI clocked by Timer0's compare match is not modelled",
			     s->io_name[addr - 0x20], cr);
		else if ((cr & (USI_SIE | USI_OIE)) && !(old & (USI_SIE | USI_OIE)))
			fail(s, "%s = 0x%02x: the USI's interrupts are not modelled", s->io_name[addr - 0x20],
			     cr);
		if (w & USI_TC) {   /* toggles SCL's PORT bit, whatever its DDR */
			s->data[s->dev.ports[u->scl / 8].port] ^= (uint8_t)(1u << (u->scl % 8));
			if ((cr & USI_CS1) && s->usi.clk)
				usi_count(s);
		}
		if ((w & USI_CLK) && !(cr & USI_CS1)) {   /* the software clock strobe */
			usi_shift(s, pin_logic(s, u->sda));
			usi_count(s);
		}
	}
	usi_latch(s, s->bus && s->bus_scl == u->scl ? s->bus_lv[1] : pin_logic(s, u->scl));
	pins_update(s, s->t_end);
}

static void usi_reset(struct sim *s)
{
	s->usi.clk = 0;
	s->usi.latch = 0;
}

/* ---- I/O dispatch (§8) ------------------------------------------------------------------ */

static const struct periph {
	const char *name;
	void (*reset)(struct sim *s);
	uint8_t (*read)(struct sim *s, uint16_t addr);
	void (*write)(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask);
} periphs[] = {
	{"gpio", gpio_reset, gpio_read, gpio_write},
	{"extint", NULL, extint_read, extint_write},
	{"timer0", t0_reset, t0_read, t0_write},
	{"watchdog", wdt_reset, wdt_read, wdt_write},
	{"usart", usart_reset, usart_read, usart_write},
	{"usi", usi_reset, usi_read, usi_write},
	{"timer1", t1_reset, t1_read, t1_write},
};



static void trace_store(struct sim *s, uint16_t addr, uint8_t v)
{
	if (s->trace && s->ntw < sizeof s->tw / sizeof s->tw[0]) {
		s->tw[s->ntw].addr = addr;
		s->tw[s->ntw].v = v;
		s->ntw++;
	}
}

static uint8_t io_read(struct sim *s, uint16_t addr)
{
	unsigned o = s->io_owner[addr - 0x20];
	return o ? periphs[o - 1].read(s, addr) : s->data[addr];
}

static void io_write(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask)
{
	unsigned io = addr - 0x20u;
	if (addr == SREG_ADDR) {
		uint8_t old = s->data[addr];
		s->data[addr] = merge(s->data[addr], v, mask);
		s->sei_out |= !(old & (1u << FI)) && (s->data[addr] & (1u << FI));
	} else if (addr == SPL_ADDR || addr == SPH_ADDR) {
		s->data[addr] = merge(s->data[addr], v, mask);
		set_sp(s, get_sp(s));
		if (addr == SPL_ADDR)
			sample_sp(s);
		return;
	} else if (s->io_owner[io]) {
		periphs[s->io_owner[io] - 1].write(s, addr, v, mask);
	} else {
		s->data[addr] = merge(s->data[addr], v, mask);
		unsigned u = s->unmodelled_at[io];
		if (u && s->data[addr] && !s->warned_unmodelled[u - 1]) {
			s->warned_unmodelled[u - 1] = 1;
			warning_plain("at 0x%04" PRIx32 " (cycle %" PRIu64 "): %s is not modelled by the "
				      "simulator; writes to it are only stored", 2 * s->ipc, s->cycles,
				      s->dev.unmodelled_name[u - 1]);
		}
	}
	if (addr != SREG_ADDR)
		trace_store(s, addr, s->data[addr]);
}

/* ---- data memory and the write hook (§3, §9.3) -------------------------------------------- */

static void check_regions(struct sim *s, uint32_t addr)
{
	simc_check_regions(&s->sc, 2 * s->ipc, addr, s->cycles);
}

static uint8_t data_read(struct sim *s, uint32_t addr)
{
	if (addr < 0x20)
		return s->data[addr];
	if (addr < s->dev.sram_start)
		return io_read(s, (uint16_t)addr);
	if (addr <= s->ramend)
		return s->data[addr];
	fail(s, "load from unmapped data address 0x%04" PRIx32 " (RAMEND is 0x%04" PRIx32 ")", addr,
	     s->ramend);
	return 0;
}

static void data_write(struct sim *s, uint32_t addr, uint8_t v)
{
	if (addr < 0x20) {
		s->data[addr] = v;
	} else if (addr < s->dev.sram_start) {
		io_write(s, (uint16_t)addr, v, 0xFF);
	} else if (addr <= s->ramend) {
		check_regions(s, addr);
		s->data[addr] = v;
		trace_store(s, (uint16_t)addr, v);
	} else {
		fail(s, "store to unmapped data address 0x%04" PRIx32 " (RAMEND is 0x%04" PRIx32 ")",
		     addr, s->ramend);
	}
}

static void push8(struct sim *s, uint8_t v)
{
	uint16_t sp = get_sp(s);
	if (sp < s->dev.sram_start) {
		fail(s, "stack overflow: push to 0x%04x, below the SRAM at 0x%04x", sp,
		     s->dev.sram_start);
		return;
	}
	if (sp > s->ramend) {
		fail(s, "push to unmapped data address 0x%04x (RAMEND is 0x%04" PRIx32 ")", sp,
		     s->ramend);
		return;
	}
	check_regions(s, sp);
	s->data[sp] = v;
	trace_store(s, sp, v);
	set_sp(s, sp - 1u);
}

static uint8_t pop8(struct sim *s)
{
	uint16_t sp = (uint16_t)((get_sp(s) + 1u) & s->spmask);
	if (sp > s->ramend || sp < s->dev.sram_start) {
		fail(s, "stack underflow: pop from 0x%04x, outside the SRAM 0x%04x..0x%04" PRIx32, sp,
		     s->dev.sram_start, s->ramend);
		return 0;
	}
	set_sp(s, sp);
	return s->data[sp];
}

static void push_pc(struct sim *s, uint32_t pc)
{
	push8(s, (uint8_t)pc);
	push8(s, (uint8_t)(pc >> 8));
	sample_sp(s);
}

/* ---- interrupts (§4) -------------------------------------------------------------------- */

static int irq_pending(const struct sim *s, int v)
{
	const struct sim_irq *q = &s->dev.irqs[v];
	if (!(s->data[q->en] & q->en_mask))
		return 0;
	if (q->src == SIM_INT0 && (rd(s, s->dev.reg[SIM_ISC]) & 3) == 0)
		return s->gpio.level[s->dev.int0_pin] != PIN_HIGH;   /* the low level */
	if (q->src == SIM_WDTI)
		return (s->data[q->fl] & q->fl_mask) != 0;
	return (s->data[q->fl] & q->fl_mask) != 0;
}

/* The pending enabled interrupt with the lowest vector number, or -1. */
static int irq_next(const struct sim *s)
{
	int best = -1;
	for (int v = 0; v < s->dev.nirqs; v++)
		if (irq_pending(s, v) && (best < 0 || s->dev.irqs[v].vec < s->dev.irqs[best].vec))
			best = v;
	return best;
}

static void irq_enter(struct sim *s, int v)
{
	const struct sim_irq *q = &s->dev.irqs[v];
	uint32_t ret = s->pc;
	s->ipc = ret;
	s->t_end = s->now + 4;
	push_pc(s, ret);
	s->data[SREG_ADDR] &= (uint8_t)~(1u << FI);
	/* Entering clears the flag, but a level-sensed INT0 has none, and
	 * the watchdog's WDIE goes in reset-and-interrupt mode (§8.5). */
	if (q->src != SIM_INT0 || (rd(s, s->dev.reg[SIM_ISC]) & 3))
		s->data[q->fl] &= (uint8_t)~q->fl_mask;
	if (q->src == SIM_WDTI && wdt_wde(s))
		*regp(s, SIM_WDT) &= (uint8_t)~s->dev.wdie;
	s->pc = (uint32_t)(q->vec * s->dev.vector_words) & s->pcmask;
	if (s->prof_on && prof_push(s, UINT32_MAX)) {
		struct prof_frame *f = &s->pstk[s->npstk - 1];
		f->isr = 1;
		f->istart = s->waking ? s->wake_mark : s->cycles;
	}
	s->waking = 0;
	trace_event(s, s->now, "interrupt %s (vector %u) from 0x%04" PRIx32, q->name, q->vec, 2 * ret);
	s->inhibit = 0;
}

/* ---- the profile (§9.9) -------------------------------------------------------------- */

static int prof_push(struct sim *s, uint32_t entry)
{
	if (s->npstk == SIM_MAX_PROFILE_DEPTH) {
		if (!s->prof_full)
			error_plain("at 0x%04" PRIx32 " (cycle %" PRIu64 "): the profile follows at most "
				    "SIM_MAX_PROFILE_DEPTH = %d nested calls; the deeper ones are not timed",
				    2 * s->ipc, s->cycles, SIM_MAX_PROFILE_DEPTH);
		s->prof_full = 1;
		return 0;
	}
	struct prof_frame *f = &s->pstk[s->npstk++];
	memset(f, 0, sizeof *f);
	f->entry = entry;
	f->sp = get_sp(s);
	f->start = s->cycles;
	f->isr0 = s->isr_total;
	return 1;
}

static void prof_record(struct sim *s, uint32_t entry, uint64_t c)
{
	if (entry >= s->flash_words)
		return;
	struct sim_prof *p = &s->prof[entry];
	if (!p->calls || c < p->min)
		p->min = c;
	if (c > p->max)
		p->max = c;
	p->calls++;
}

/* After instruction i (s->pc is the next one): calls open a frame,
 * returns close the frame they return from. */
static void prof_insn(struct sim *s, const struct avr_insn *i)
{
	if (s->npstk) {
		struct prof_frame *top = &s->pstk[s->npstk - 1];
		if (top->isr && top->entry == UINT32_MAX &&   /* the vector's jump just ran */
		    !(s->mn_boot && s->pc >= s->mn_boot - 3)) {   /* (and micronucleus's forwarder) */
			top->entry = s->pc;
			top->start = s->cycles;
			top->isr0 = s->isr_total;
		}
	}
	if (i->op == AVR_RCALL || i->op == AVR_ICALL || i->op == AVR_CALL) {
		prof_push(s, s->pc);
		return;
	}
	if (i->op != AVR_RET && i->op != AVR_RETI)
		return;
	/* SP before the return popped its address: frames pushed below that
	 * were left without a return (the trap handler pops its own). */
	uint16_t sp = (uint16_t)(get_sp(s) - 2);
	while (s->npstk && s->pstk[s->npstk - 1].sp < sp)
		s->npstk--;
	if (!s->npstk || s->pstk[s->npstk - 1].sp != sp)
		return;
	struct prof_frame *f = &s->pstk[--s->npstk];
	if (f->entry != UINT32_MAX)
		prof_record(s, f->entry, s->cycles - f->start - (s->isr_total - f->isr0));
	if (f->isr)
		s->isr_total += s->cycles - f->istart;
}

void sim_set_profile(struct sim *s, const struct sim_sym *syms, uint32_t n)
{
	s->prof_on = 1;
	s->syms = syms;
	s->nsyms = n;
	if (!s->prof) {
		s->prof = arena_alloc(s->a, (s->flash_words + 1) * sizeof *s->prof);
		s->pstk = arena_alloc(s->a, SIM_MAX_PROFILE_DEPTH * sizeof *s->pstk);
	}
}

int sim_profile(const struct sim *s, uint32_t byte_addr, uint64_t *calls, uint64_t *min,
		uint64_t *max)
{
	if (!s->prof || byte_addr / 2 >= s->flash_words || !s->prof[byte_addr / 2].calls)
		return 0;
	const struct sim_prof *p = &s->prof[byte_addr / 2];
	*calls = p->calls;
	*min = p->min;
	*max = p->max;
	return 1;
}

static void prof_report(const struct sim *s, FILE *out)
{
	fprintf(out, "profile     calls       min       max  function\n");
	for (uint32_t w = 0; w < s->flash_words; w++) {
		const struct sim_prof *p = &s->prof[w];
		if (!p->calls)
			continue;
		const char *name = "";
		for (uint32_t k = 0; k < s->nsyms; k++)
			if (s->syms[k].addr == 2 * w)
				name = s->syms[k].name;
		fprintf(out, "  %14" PRIu64 " %9" PRIu64 " %9" PRIu64 "  0x%04" PRIx32 "%s%s\n", p->calls,
			p->min, p->max, 2 * w, name[0] ? " " : "", name);
	}
}

/* ---- time ----------------------------------------------------------------------------- */

/* The peripherals' clocks run for n cycles of wall time. */
static void advance(struct sim *s, uint64_t n)
{
	if (clkio_runs(s)) {
		uint64_t k1 = t1_ticks(s, n);   /* before Timer0 moves the shared prescaler */
		if (!s->dev.reg[SIM_T0B] && !t1_held(s))
			s->t0.presc = (uint16_t)((s->t0.presc + n) & 1023);
		if (s->dev.t1_small && !t1_held(s))   /* the ATtiny85's own prescaler */
			s->t1.presc = (uint16_t)((s->t1.presc + n) & 16383);
		while (n > 0xFFFFFFFFu) {
			t0_step(s, 0xFFFFFFFFu);
			n -= 0xFFFFFFFFu;
		}
		t0_step(s, (uint32_t)n);
		t1_advance(s, k1);
	}
	if (s->state != ST_RESET)
		wdt_step(s, n);
	s->now += n;
}

static void apply_events(struct sim *s, uint64_t upto)
{
	for (;;) {
		/* The script's events and the transmitters' edges, in time order. */
		uint64_t tu = usart_next(s), te = s->sc.nextev < s->sc.nev ? s->sc.ev[s->sc.nextev].t : UINT64_MAX;
		if (tu <= upto && tu < te) {
			usart_line(s, tu);
			continue;
		}
		if (te > upto)
			break;
		const struct simc_ev *e = &s->sc.ev[s->sc.nextev++];
		static const char *const lv[3] = {"low", "high", "z"};
		if (e->kind == SIMC_EV_MEM) {  /* as stores would write them, by no instruction */
			for (uint32_t k = 0; k < e->n; k++) {
				if (e->addr + k >= s->dev.sram_start)
					s->data[e->addr + k] = e->val[k];
				else
					data_write(s, e->addr + k, e->val[k]);
			}
			trace_event(s, e->t, "mem 0x%04x: %u byte%s (script)", e->addr, e->n,
				    e->n == 1 ? "" : "s");
			continue;
		}
		if (e->kind == SIMC_EV_EXT) {
			sim_i2c_set(s->bus, e->dev, e->x, e->y);
			trace_event(s, e->t, "%s %d: %d.%03d C, %d.%03d %%RH (script)",
				    sim_i2c_kind_name(sim_i2c_kind(s->bus, e->dev)), e->dev,
				    e->x / 1000, abs(e->x % 1000), e->y / 1000, abs(e->y % 1000));
			continue;
		}
		s->gpio.drive[e->pin] = e->level;
		trace_event(s, e->t, "%s %s (script)", s->dev.pin_names[e->pin], lv[e->level]);
		pins_update(s, e->t);
	}
}

static void periph_reset(struct sim *s)
{
	for (size_t p = 0; p < sizeof periphs / sizeof periphs[0]; p++)
		if (periphs[p].reset)
			periphs[p].reset(s);
}

static void do_reset(struct sim *s)
{
	uint32_t ramend = s->ramend;
	if (s->nresets < SIM_MAX_RESETS) {
		struct reset_rec *r = &s->resets[s->nresets];
		r->t = s->now;
		r->cause = RESET_WATCHDOG;
		for (unsigned k = 0; k < s->dev.reserved && k < sizeof r->reserved; k++)
			r->reserved[k] = s->data[ramend + 1 - s->dev.reserved + k];
	}
	s->nresets++;
	trace_event(s, s->now, "reset (watchdog)");
	if (s->state == ST_BOOT && s->nboots && s->nboots <= SIM_MAX_RESETS) {
		s->boots[s->nboots - 1].end = s->now;
		s->boots[s->nboots - 1].cut = 1;
	}
	s->mn_from = MN_RESET;
	s->boot_left = 0;
	uint8_t mcusr = (uint8_t)(reg(s, SIM_RSTF) | s->dev.wdrf);
	memset(s->data + s->dev.io_base, 0, (size_t)(s->dev.sram_start - s->dev.io_base));
	*regp(s, SIM_RSTF) = mcusr;
	set_sp(s, ramend);
	s->npstk = 0;   /* the profile's open calls end with the reset */
	s->waking = 0;
	s->state = ST_RESET;
	s->reset_left = s->dev.reset_delay;
	s->reset_pending = 0;
	s->inhibit = 0;
	s->pc = 0;
	s->ipc = 0;
	s->t_end = s->now;
	periph_reset(s);
	record(s, s->now, SIG_SLEEP, 1);
	if (!s->reset_left) {
		s->state = ST_RUN;
		record(s, s->now, SIG_SLEEP, 0);
	}
}


/* ---- the micronucleus 1.06 model (docs/sim.md §12, docs/hw.md) ----------------------- */

/* The bootloader runs (docs/hw.md §3, §8): its startup and
 * wdt_disable(), which cannot clear WDE while MCUSR.WDRF is set (it never
 * clears MCUSR); 8 265 000 cycles of USB disconnect (500.9 ms); 0.4 s of
 * the host's enumeration, whose requests restart its count; the 5 s it
 * then listens (50 000 polls of at least 100 us); the 10 ms before it
 * leaves: 5.911 s, which the board's runs on a macOS host bear out
 * (5.77 .. 6.07 s, docs/hw.md §8). The program does not run meanwhile. */
#define MN_RUN_NS 5911000000ull

static void mn_exit(struct sim *s);
static void predecode(struct sim *s, uint32_t from, uint32_t to);
static void host_init(struct sim *s);

/* Words of the bootloader's own flash: not the image's, so not loaded
 * (the disassembly and the image's size leave them out). */
static void mn_put(struct sim *s, uint32_t at, const uint16_t *w, uint32_t n)
{
	for (uint32_t k = 0; k < n && at + k < s->flash_words; k++)
		s->flash[at + k] = w[k];
	predecode(s, at, at + n);
}

static void mn_enter(struct sim *s, uint32_t pc)
{
	if (pc == s->mn_usb) {
		fail(s, "PCINT0 went to micronucleus's USB handler: the two bytes at RAMEND hold its magic "
		     "word B0 07 (docs/concept.md)");
		return;
	}
	if (s->nboots < SIM_MAX_RESETS) {
		struct boot_rec *r = &s->boots[s->nboots];
		r->t = s->now;
		r->end = 0;
		r->from = s->mn_from;
		r->cut = 0;
	}
	s->nboots++;
	trace_event(s, s->now, "micronucleus (modelled) after %s",
		    s->mn_from == MN_POWER_ON ? "power-on" : s->mn_from == MN_RESET ? "a watchdog reset"
		    : "a jump to 0");
	s->mn_from = MN_JUMP;
	*regp(s, SIM_WDT) = 0;   /* wdt_disable(): WDE stays while WDRF is set */
	s->data[SREG_ADDR] = 0;
	s->state = ST_BOOT;
	s->boot_left = s->dev.clock_hz / 1000000000u * MN_RUN_NS +
		       (s->dev.clock_hz % 1000000000u) * MN_RUN_NS / 1000000000u;
	s->t_end = s->now;
	s->npstk = 0;
}

/* What leaveBootloader() leaves (docs/hw.md §3, from the v1.06 release
 * binary): GIMSK and PCMSK 0, the magic word at RAMEND and RAMEND - 1
 * cleared, SP at 0x0258 below main's frame and the magic word, Z on the
 * calibration byte at B - 6, interrupts off; then the jump to the
 * program's reset vector below the bootloader. Registers and RAM the
 * bootloader used hold its values; the model writes 0xa5 there. */
static void mn_exit(struct sim *s)
{
	uint32_t b = 2 * s->mn_boot, ramend = s->ramend;
	for (int r = 0; r < 32; r++)
		s->data[r] = 0xa5;
	s->data[1] = 0;
	s->data[30] = (uint8_t)(b - 6);
	s->data[31] = (uint8_t)((b - 6) >> 8);
	for (uint32_t a = s->dev.sram_start;
	     a < (uint32_t)s->dev.sram_start + 0x3c && a <= ramend; a++)
		s->data[a] = 0xa5;   /* its .data and .bss */
	s->data[ramend] = s->data[ramend - 1] = 0;
	s->data[ramend - 2] = 0x01;   /* main's return address, 0x1802 / 2 */
	s->data[ramend - 3] = 0x0c;
	s->data[ramend - 4] = s->data[ramend - 5] = s->data[ramend - 6] = 0xa5;   /* r17, r28, r29 */
	set_sp(s, ramend - 7);
	/* GIMSK and PCMSK, as it calls them: the enable of its PCINT0 and
	 * its mask (docs/hw.md §3). */
	for (unsigned k = 0; k < s->dev.nirqs; k++)
		if (s->dev.irqs[k].src == SIM_PCINT || s->dev.irqs[k].src == SIM_INT0) {
			s->data[s->dev.irqs[k].en] = 0;
			if (s->dev.irqs[k].pcmsk)
				s->data[s->dev.irqs[k].pcmsk] = 0;
		}
	s->data[SREG_ADDR] = 1u << FZ;
	s->state = ST_RUN;
	s->cycles += 2;   /* its rjmp to B - 4 */
	advance(s, 2);
	s->pc = s->mn_boot - 2;
	if (s->nboots && s->nboots <= SIM_MAX_RESETS)
		s->boots[s->nboots - 1].end = s->now;
	trace_event(s, s->now, "micronucleus leaves (modelled): rjmp 0x%04" PRIx32, b - 4);
}

int sim_set_micronucleus(struct sim *s, uint32_t boot)
{
	uint32_t B = boot / 2;
	if (s->dev.vector_words != 1) {
		error_plain("the micronucleus 1.x model is for parts with one-word vectors, and the %s's "
			    "are two", s->dev.name);
		return -1;
	}
	if (boot % 64 || boot < 64 || boot >= s->dev.flash_size) {
		error_plain("micronucleus at 0x%04" PRIx32 " is not a page of the flash", boot);
		return -1;
	}
	if (s->image_bytes > boot - 6) {
		error_plain("the image is %" PRIu32 " bytes, and micronucleus at 0x%04" PRIx32 " keeps the 6 "
			    "below it", s->image_bytes, boot);
		return -1;
	}
	uint16_t w0 = s->flash[0], w2 = s->flash[2];
	if ((w0 & 0xF000) != 0xC000 || (w2 & 0xF000) != 0xC000) {
		error_plain("the image's word %d is 0x%04x, not the rjmp micronucleus moves below itself "
			    "(docs/concept.md)", (w0 & 0xF000) != 0xC000 ? 0 : 2,
			    (w0 & 0xF000) != 0xC000 ? w0 : w2);
		return -1;
	}
	/* What writeWordToPageBuffer() makes of words 0 and 2, and the
	 * table it writes below itself. */
	uint16_t fw[64];
	uint16_t up = (uint16_t)((s->dev.flash_size - boot) / 2);
	uint16_t to_b = (uint16_t)(0xC000 + B - 1);
	s->flash[0] = s->flash[2] = to_b;
	predecode(s, 0, 3);
	fw[0] = (uint16_t)(w0 + up + 2);
	fw[1] = (uint16_t)(w2 + up + 1 + 2);
	mn_put(s, B - 2, fw, 2);
	/* The bootloader: its entry (the model takes over there), its PCINT0
	 * vector, and the forwarder of its USB handler, as the release
	 * binary has them (0x185e). */
	uint32_t F = B + 0x6f, n = 0;
	uint16_t lo = (uint16_t)s->ramend, lo1 = (uint16_t)(s->ramend - 1);
	fw[n++] = 0x93CF;                 /* push r28 */
	fw[n++] = 0xB7CF;                 /* in r28, SREG */
	fw[n++] = 0x93CF;                 /* push r28 */
	fw[n++] = 0x91C0, fw[n++] = lo;   /* lds r28, RAMEND */
	fw[n++] = 0x3BC0;                 /* cpi r28, 0xb0 */
	fw[n++] = 0xF421;                 /* brne .+8 */
	fw[n++] = 0x91C0, fw[n++] = lo1;  /* lds r28, RAMEND - 1 */
	fw[n++] = 0x30C7;                 /* cpi r28, 0x07 */
	fw[n++] = 0xF021;                 /* breq .+8: its USB code */
	fw[n++] = 0x91CF;                 /* pop r28 */
	fw[n++] = 0xBFCF;                 /* out SREG, r28 */
	fw[n++] = 0x91CF;                 /* pop r28 */
	fw[n] = (uint16_t)(0xC000 | (((B - 1) - (F + n + 1)) & 0xFFF));   /* rjmp B - 2 */
	n++;
	fw[n++] = 0x27CC;                 /* eor r28, r28: its USB code (not modelled) */
	mn_put(s, F, fw, n);
	s->mn_usb = F + n - 1;
	uint16_t entry = 0xCFFF, vec = (uint16_t)(0xC000 | ((F - (B + 3)) & 0xFFF));
	mn_put(s, B, &entry, 1);
	mn_put(s, B + 2, &vec, 1);
	s->mn_boot = B;
	/* A low-speed USB device pulls D- (PB3, USB_CFG_DMINUS_BIT) up
	 * through 1.5 kOhm; on the board it is a resistor to 5 V. */
	for (unsigned k = 0; k < s->dev.nports; k++)
		if (s->dev.ports[k].letter == 'B')
			s->ext_pullup = 1u << (8 * k + 3);
	pins_update(s, s->now);
	return 0;
}

/* Asleep or in reset: time runs to the next thing that can happen. */
static void wait_step(struct sim *s)
{
	uint64_t next = s->sc.until;
	if (s->sc.nextev < s->sc.nev && s->sc.ev[s->sc.nextev].t < next)
		next = s->sc.ev[s->sc.nextev].t;
	if (usart_next(s) < next)
		next = usart_next(s);
	if (s->state == ST_RESET) {
		if (s->now + s->reset_left < next)
			next = s->now + s->reset_left;
	} else if (s->state == ST_BOOT) {
		if (s->now + s->boot_left < next)
			next = s->now + s->boot_left;
		if (wdt_runs(s)) {
			uint64_t w = wdt_period(s) - s->wdt.count;
			if (s->now + w < next)
				next = s->now + w;
		}
	} else {
		uint64_t t = clkio_runs(s) ? t0_wait(s) : 0;
		if (t && s->now + t < next)
			next = s->now + t;
		t = clkio_runs(s) ? t1_wait(s) : 0;
		if (t && s->now + t < next)
			next = s->now + t;
		if (wdt_runs(s)) {
			uint64_t w = wdt_period(s) - s->wdt.count;
			if (s->now + w < next)
				next = s->now + w;
		}
	}
	if (next <= s->now)
		next = s->now + 1;
	uint64_t d = next - s->now;
	if (s->state == ST_RESET) {
		s->in_reset += d;
		s->reset_left -= d < s->reset_left ? d : s->reset_left;
		advance(s, d);
		if (!s->reset_left) {
			s->state = ST_RUN;
			record(s, s->now, SIG_SLEEP, 0);
			trace_event(s, s->now, "out of reset");
		}
	} else if (s->state == ST_BOOT) {
		s->in_boot += d;
		s->boot_left -= d < s->boot_left ? d : s->boot_left;
		advance(s, d);
		if (!s->boot_left && !s->reset_pending)
			mn_exit(s);
	} else {
		s->asleep += d;
		advance(s, d);
	}
}

static const char *const sleep_names[3] = {"idle", "ADC noise reduction", "power-down"};

static void wake(struct sim *s, int v)
{
	trace_event(s, s->now, "wake from %s (%s)", sleep_names[s->sleep_mode], s->dev.irqs[v].name);
	uint32_t start = s->sleep_mode == SM_PDOWN ? s->dev.wake_cycles : 0;
	s->asleep += start;
	advance(s, start);
	s->state = ST_RUN;
	record(s, s->now, SIG_SLEEP, 0);
	s->wake_mark = s->cycles;
	s->waking = 1;
	s->cycles += 4;
	advance(s, 4);
}

/* ---- the core (§3) -------------------------------------------------------------------- */

static void set_flags(struct sim *s, unsigned mask, unsigned bits)
{
	s->data[SREG_ADDR] = (uint8_t)((s->data[SREG_ADDR] & ~mask) | (bits & mask));
}

static unsigned flag(const struct sim *s, int f)
{
	return (s->data[SREG_ADDR] >> f) & 1;
}

#define B(v, n) (((v) >> (n)) & 1u)
#define ALL_ARITH ((1u << FH) | (1u << FS) | (1u << FV) | (1u << FN) | (1u << FZ) | (1u << FC))
#define LOGIC ((1u << FS) | (1u << FV) | (1u << FN) | (1u << FZ))

/* The manual's formulas, bit for bit (Rd, Rr, R). */
static void flags_add(struct sim *s, unsigned d, unsigned r, unsigned res)
{
	unsigned c = (d & r) | (r & ~res) | (~res & d);
	unsigned v = (d & r & ~res) | (~d & ~r & res);
	unsigned n = B(res, 7), vv = B(v, 7);
	set_flags(s, ALL_ARITH, (B(c, 3) << FH) | ((n ^ vv) << FS) | (vv << FV) | (n << FN) |
		  ((uint8_t)res == 0) << FZ | (B(c, 7) << FC));
}

static void flags_sub(struct sim *s, unsigned d, unsigned r, unsigned res, int keepz)
{
	unsigned c = (~d & r) | (r & res) | (res & ~d);
	unsigned v = (d & ~r & ~res) | (~d & r & res);
	unsigned n = B(res, 7), vv = B(v, 7);
	unsigned z = (uint8_t)res == 0 && (!keepz || flag(s, FZ));
	set_flags(s, ALL_ARITH, (B(c, 3) << FH) | ((n ^ vv) << FS) | (vv << FV) | (n << FN) |
		  (z << FZ) | (B(c, 7) << FC));
}

static void flags_logic(struct sim *s, unsigned res)
{
	unsigned n = B(res, 7);
	set_flags(s, LOGIC, (n << FS) | (n << FN) | (((uint8_t)res == 0) << FZ));
}

/* N, Z, C and V = N ^ C, S = N ^ V after a shift right. */
static void flags_shift(struct sim *s, unsigned res, unsigned c)
{
	unsigned n = B(res, 7), v = n ^ c;
	set_flags(s, LOGIC | (1u << FC), ((n ^ v) << FS) | (v << FV) | (n << FN) |
		  (((uint8_t)res == 0) << FZ) | (c << FC));
}

static uint16_t pair(const struct sim *s, unsigned r)
{
	return (uint16_t)(s->data[r] | (s->data[r + 1] << 8));
}

static void set_pair(struct sim *s, unsigned r, unsigned v)
{
	s->data[r] = (uint8_t)v;
	s->data[r + 1] = (uint8_t)(v >> 8);
}

static uint8_t flash_byte(const struct sim *s, uint32_t addr)
{
	uint16_t w = s->flash[(addr >> 1) & s->pcmask];
	return (uint8_t)(addr & 1 ? w >> 8 : w);
}

static void refuse(struct sim *s, const struct avr_insn *i)
{
	struct avr_text t;
	avr_text(i, 2 * s->ipc, &t);
	if (i->op == AVR_UNDEF) {
		if (i->w[0] == 0xFFFF)
			fail(s, "erased flash (0xffff): the program ran off its end");
		else
			fail(s, "undefined opcode 0x%04x", i->w[0]);
		return;
	}
	const char *why;
	switch (i->op) {
	case AVR_MUL: case AVR_MULS: case AVR_MULSU: case AVR_FMUL: case AVR_FMULS: case AVR_FMULSU:
		why = "(avr25 has no multiplier)";
		break;
	case AVR_JMP: case AVR_CALL:
		why = "(an 8 KiB part has rjmp and rcall only)";
		break;
	case AVR_SPM:
		why = "(self-programming is not simulated)";
		break;
	default:
		why = "(avr25 does not have it)";
		break;
	}
	char name[8];
	size_t k = 0;
	for (const char *n = avr_op_name(i->op); *n && k + 1 < sizeof name; n++)
		name[k++] = (char)(*n >= 'a' && *n <= 'z' ? *n - 'a' + 'A' : *n);
	name[k] = '\0';
	fail(s, "%s%s%s: %s is not an instruction of the %s %s", t.mnem, t.ops[0] ? " " : "",
	     t.ops, name, s->dev.name, why);
}

/* ld/st/lpm with an increment or decrement of their own pointer (§3). */
static int undefined_combo(struct sim *s, const struct avr_insn *i, unsigned ptr)
{
	if (i->mode == AVR_PLAIN || (i->d != ptr && i->d != ptr + 1))
		return 0;
	struct avr_text t;
	avr_text(i, 2 * s->ipc, &t);
	fail(s, "%s %s: the result is undefined (the manual forbids changing the pointer that is "
	     "also the data register)", t.mnem, t.ops);
	return 1;
}

static void trace_insn(struct sim *s, const struct avr_insn *i, uint32_t pc, uint64_t t0,
		       unsigned c, const uint8_t *before, uint8_t sreg0, uint16_t sp0)
{
	struct avr_text t;
	char text[64], eff[256];
	size_t n = 0;
	avr_text(i, 2 * pc, &t);
	int rel = i->op == AVR_RJMP || i->op == AVR_RCALL || i->op == AVR_BRBS || i->op == AVR_BRBC;
	if (rel) {
		char opnd[32];
		snprintf(opnd, sizeof opnd, "%s", t.ops);
		for (size_t k = strlen(opnd); k && opnd[k - 1] == ' '; k--)
			opnd[k - 1] = '\0';
		snprintf(text, sizeof text, "%s %s -> 0x%04" PRIx32, t.mnem, opnd,
			 (uint32_t)(2 * ((pc + 1 + (uint32_t)(int32_t)i->rel) & s->pcmask)));
	} else {
		snprintf(text, sizeof text, "%s%s%s", t.mnem, t.ops[0] ? " " : "", t.ops);
	}
	eff[0] = '\0';
	for (int r = 0; r < 32; r++)
		if (s->data[r] != before[r])
			n += (size_t)snprintf(eff + n, sizeof eff - n, " r%d=%02x", r, s->data[r]);
	if (s->data[SREG_ADDR] != sreg0 && n < sizeof eff) {
		static const char fl[] = "CZNVSHTI";
		char f[9];
		int k = 0;
		for (int b = 7; b >= 0; b--)
			if (B(s->data[SREG_ADDR], b))
				f[k++] = fl[b];
		f[k] = '\0';
		n += (size_t)snprintf(eff + n, sizeof eff - n, " sreg=%s", k ? f : "-");
	}
	if (get_sp(s) != sp0 && n < sizeof eff)
		n += (size_t)snprintf(eff + n, sizeof eff - n, " sp=%04x", get_sp(s));
	for (uint32_t k = 0; k < s->ntw && n < sizeof eff; k++) {
		uint16_t a = s->tw[k].addr;
		if (a == SPL_ADDR || a == SPH_ADDR)
			continue;
		if (a < 0x60 && a >= 0x20 && s->io_name[a - 0x20])
			n += (size_t)snprintf(eff + n, sizeof eff - n, " %s=%02x", s->io_name[a - 0x20],
					      s->tw[k].v);
		else
			n += (size_t)snprintf(eff + n, sizeof eff - n, " [0x%04x]=%02x", a, s->tw[k].v);
	}
	fprintf(s->trace, "%10" PRIu64 "  %04" PRIx32 "  %-28s %3u  %s\n", t0, 2 * pc, text, c,
		eff[0] ? eff + 1 : "");
}

/* What an avr5 core has beyond avr25 (§3): jmp, call and the multiplier. */
static int avr5_has(const struct sim *s, int op)
{
	return s->dev.avr5 && (op == AVR_JMP || op == AVR_CALL || op == AVR_MUL || op == AVR_MULS ||
			       op == AVR_MULSU || op == AVR_FMUL || op == AVR_FMULS || op == AVR_FMULSU);
}

static void exec(struct sim *s)
{
	uint32_t pc = s->pc;
	const struct avr_insn *i = &s->dec[pc];
	uint8_t *r = s->data;
	s->ipc = pc;
	if (s->mn_boot && (pc == s->mn_boot || pc == s->mn_usb)) {
		mn_enter(s, pc);
		return;
	}
	if (i->op == AVR_BREAK) {
		s->stop = SIM_STOP_BREAK;
		s->stop_pc = pc;
		trace_event(s, s->now, "break at 0x%04" PRIx32, 2 * pc);
		return;
	}
	if ((ops[i->op].flags & F_NOSIM) || ((ops[i->op].flags & F_NOT25) && !avr5_has(s, i->op))) {
		refuse(s, i);
		return;
	}
	s->t_end = s->now + i->cycles;
	apply_events(s, s->t_end);

	uint8_t before[32], sreg0 = r[SREG_ADDR];
	uint16_t sp0 = get_sp(s);
	uint64_t t0 = s->now;
	memcpy(before, r, sizeof before);
	s->ntw = 0;

	uint32_t next = (pc + i->words) & s->pcmask;
	int taken = 0;
	unsigned skip = 0;
	unsigned d = i->d, rr = i->r, k = i->k, a, res;
	switch (i->op) {
	case AVR_NOP:
		break;
	case AVR_MOVW:
		r[d] = r[rr];
		r[d + 1] = r[rr + 1];
		break;
	case AVR_ADD: case AVR_ADC:
		res = r[d] + r[rr] + (i->op == AVR_ADC ? flag(s, FC) : 0);
		flags_add(s, r[d], r[rr], res);
		r[d] = (uint8_t)res;
		break;
	case AVR_SUB: case AVR_SBC: case AVR_CP: case AVR_CPC:
		res = r[d] - r[rr] - ((i->op == AVR_SBC || i->op == AVR_CPC) ? flag(s, FC) : 0);
		flags_sub(s, r[d], r[rr], res, i->op == AVR_SBC || i->op == AVR_CPC);
		if (i->op == AVR_SUB || i->op == AVR_SBC)
			r[d] = (uint8_t)res;
		break;
	case AVR_SUBI: case AVR_SBCI: case AVR_CPI:
		res = r[d] - k - (i->op == AVR_SBCI ? flag(s, FC) : 0);
		flags_sub(s, r[d], k, res, i->op == AVR_SBCI);
		if (i->op != AVR_CPI)
			r[d] = (uint8_t)res;
		break;
	case AVR_AND: case AVR_EOR: case AVR_OR:
		res = i->op == AVR_AND ? r[d] & r[rr] : i->op == AVR_OR ? r[d] | r[rr] : r[d] ^ r[rr];
		flags_logic(s, res);
		r[d] = (uint8_t)res;
		break;
	case AVR_ANDI: case AVR_ORI:
		res = i->op == AVR_ANDI ? r[d] & k : r[d] | k;
		flags_logic(s, res);
		r[d] = (uint8_t)res;
		break;
	case AVR_MOV:
		r[d] = r[rr];
		break;
	case AVR_LDI:
		r[d] = (uint8_t)k;
		break;
	case AVR_COM:
		res = (uint8_t)~r[d];
		flags_logic(s, res);
		set_flags(s, 1u << FC, 1u << FC);
		r[d] = (uint8_t)res;
		break;
	case AVR_NEG: {
		res = (uint8_t)(0u - r[d]);
		unsigned v = res == 0x80, n = B(res, 7);
		set_flags(s, ALL_ARITH, ((B(res, 3) | B(r[d], 3)) << FH) | ((n ^ v) << FS) |
			  (v << FV) | (n << FN) | ((res == 0) << FZ) | ((res != 0) << FC));
		r[d] = (uint8_t)res;
		break;
	}
	case AVR_SWAP:
		r[d] = (uint8_t)((r[d] << 4) | (r[d] >> 4));
		break;
	case AVR_INC: case AVR_DEC: {
		res = (uint8_t)(i->op == AVR_INC ? r[d] + 1 : r[d] - 1);
		unsigned v = res == (i->op == AVR_INC ? 0x80u : 0x7Fu), n = B(res, 7);
		set_flags(s, LOGIC, ((n ^ v) << FS) | (v << FV) | (n << FN) | ((res == 0) << FZ));
		r[d] = (uint8_t)res;
		break;
	}
	case AVR_ASR:
		res = (r[d] & 0x80u) | (r[d] >> 1);
		flags_shift(s, res, r[d] & 1u);
		r[d] = (uint8_t)res;
		break;
	case AVR_LSR:
		res = r[d] >> 1;
		flags_shift(s, res, r[d] & 1u);
		r[d] = (uint8_t)res;
		break;
	case AVR_ROR:
		res = (flag(s, FC) << 7) | (r[d] >> 1);
		flags_shift(s, res, r[d] & 1u);
		r[d] = (uint8_t)res;
		break;
	case AVR_ADIW: case AVR_SBIW: {
		unsigned w = pair(s, d), h7 = B(r[d + 1], 7);
		res = (i->op == AVR_ADIW ? w + k : w - k) & 0xFFFFu;
		unsigned r15 = B(res, 15), n = r15;
		unsigned v = i->op == AVR_ADIW ? ((h7 ^ 1u) & r15) : (h7 & (r15 ^ 1u));
		unsigned c = i->op == AVR_ADIW ? ((r15 ^ 1u) & h7) : (r15 & (h7 ^ 1u));
		set_flags(s, LOGIC | (1u << FC), ((n ^ v) << FS) | (v << FV) | (n << FN) |
			  ((res == 0) << FZ) | (c << FC));
		set_pair(s, d, res);
		break;
	}
	case AVR_BSET:
		set_flags(s, 1u << i->b, 1u << i->b);
		break;
	case AVR_BCLR:
		set_flags(s, 1u << i->b, 0);
		break;
	case AVR_BST:
		set_flags(s, 1u << FT, B(r[d], i->b) << FT);
		break;
	case AVR_BLD:
		r[d] = (uint8_t)((r[d] & ~(1u << i->b)) | (flag(s, FT) << i->b));
		break;
	case AVR_CPSE:
		skip = r[d] == r[rr];
		break;
	case AVR_SBRC: case AVR_SBRS:
		skip = B(r[d], i->b) == (i->op == AVR_SBRS);
		break;
	case AVR_SBIC: case AVR_SBIS:
		skip = B(io_read(s, (uint16_t)(0x20 + k)), i->b) == (i->op == AVR_SBIS);
		break;
	case AVR_SBI: case AVR_CBI:
		io_write(s, (uint16_t)(0x20 + k), i->op == AVR_SBI ? (uint8_t)(1u << i->b) : 0,
			 (uint8_t)(1u << i->b));
		break;
	case AVR_IN:
		r[d] = io_read(s, (uint16_t)(0x20 + k));
		break;
	case AVR_OUT:
		io_write(s, (uint16_t)(0x20 + k), r[d], 0xFF);
		break;
	case AVR_LDS:
		r[d] = data_read(s, k);
		break;
	case AVR_STS:
		data_write(s, k, r[d]);
		break;
	case AVR_LD: case AVR_ST:
		if (undefined_combo(s, i, i->ptr))
			break;
		a = pair(s, i->ptr);
		if (i->mode == AVR_PREDEC)
			a = (a - 1) & 0xFFFFu;
		if (i->op == AVR_LD)
			r[d] = data_read(s, a);
		else
			data_write(s, a, r[d]);
		if (i->mode == AVR_POSTINC)
			a = (a + 1) & 0xFFFFu;
		if (i->mode != AVR_PLAIN)
			set_pair(s, i->ptr, a);
		break;
	case AVR_LDD:
		r[d] = data_read(s, (pair(s, i->ptr) + k) & 0xFFFFu);
		break;
	case AVR_STD:
		data_write(s, (pair(s, i->ptr) + k) & 0xFFFFu, r[d]);
		break;
	case AVR_LPM:
		r[0] = flash_byte(s, pair(s, 30));
		break;
	case AVR_LPMZ:
		if (undefined_combo(s, i, 30))
			break;
		r[d] = flash_byte(s, pair(s, 30));
		if (i->mode == AVR_POSTINC)
			set_pair(s, 30, pair(s, 30) + 1u);
		break;
	case AVR_PUSH:
		push8(s, r[d]);
		sample_sp(s);
		break;
	case AVR_POP:
		r[d] = pop8(s);
		break;
	case AVR_RJMP:
		next = (pc + 1 + (uint32_t)(int32_t)i->rel) & s->pcmask;
		break;
	case AVR_RCALL:
		push_pc(s, next);
		next = (pc + 1 + (uint32_t)(int32_t)i->rel) & s->pcmask;
		break;
	case AVR_ICALL:
		push_pc(s, next);
		next = pair(s, 30) & s->pcmask;
		break;
	case AVR_JMP:   /* avr5 (§3) */
		next = k & s->pcmask;
		break;
	case AVR_CALL:
		push_pc(s, next);
		next = k & s->pcmask;
		break;
	case AVR_MUL: case AVR_MULS: case AVR_MULSU: case AVR_FMUL: case AVR_FMULS:
	case AVR_FMULSU: {
		int32_t x = r[d], y = r[rr];
		if (i->op == AVR_MULS || i->op == AVR_FMULS)
			x = (int8_t)r[d], y = (int8_t)r[rr];
		else if (i->op == AVR_MULSU || i->op == AVR_FMULSU)
			x = (int8_t)r[d];
		uint32_t prod = (uint32_t)(x * y) & 0xFFFF;
		unsigned c = (prod >> 15) & 1;
		if (i->op == AVR_FMUL || i->op == AVR_FMULS || i->op == AVR_FMULSU)
			prod = (prod << 1) & 0xFFFF;
		r[0] = (uint8_t)prod;
		r[1] = (uint8_t)(prod >> 8);
		set_flags(s, (1u << FC) | (1u << FZ), (c << FC) | ((prod == 0) << FZ));
		break;
	}
	case AVR_IJMP:
		next = pair(s, 30) & s->pcmask;
		break;
	case AVR_RET: case AVR_RETI: {
		unsigned hi = pop8(s);
		next = ((hi << 8) | pop8(s)) & s->pcmask;
		if (i->op == AVR_RETI)
			set_flags(s, 1u << FI, 1u << FI);
		break;
	}
	case AVR_BRBS: case AVR_BRBC:
		taken = flag(s, i->b) == (i->op == AVR_BRBS);
		if (taken)
			next = (pc + 1 + (uint32_t)(int32_t)i->rel) & s->pcmask;
		break;
	case AVR_SLEEP:
		if (s->dev.reg[SIM_SLEEP] && (reg(s, SIM_SLEEP) & s->dev.se)) {
			unsigned sm = (reg(s, SIM_SLEEP) & s->dev.sm_mask) >> s->dev.sm_lsb;
			if (sm > 2)   /* idle, ADC noise reduction and power-down are modelled */
				fail(s, "sleep with %s.SM = %u, a sleep mode the simulator does not model",
				     s->dev.reg_name[SIM_SLEEP], sm);
			else
				s->sleep_req = (uint8_t)(1 + sm);
		}
		break;
	case AVR_WDR:
		s->wdt.count = 0;
		break;
	default:
		assert(0 && "unhandled instruction");
		break;
	}
	if (s->stop == SIM_STOP_ERROR)
		return;
	if (skip) {
		skip = s->dec[next].words;
		next = (next + skip) & s->pcmask;
	}
	unsigned c = avr_cycles(i, taken, skip);
	s->pc = next;
	s->cycles += c;
	advance(s, c);
	s->inhibit = i->op == AVR_RETI || (i->op == AVR_BSET && i->b == FI) || s->sei_out;
	s->sei_out = 0;
	if (s->prof_on)
		prof_insn(s, i);
	if (s->trace)
		trace_insn(s, i, pc, t0, c, before, sreg0, sp0);
	if (s->sleep_req) {
		s->sleep_mode = (uint8_t)(s->sleep_req - 1);
		s->sleep_req = 0;
		s->state = ST_SLEEP;
		record(s, s->now, SIG_SLEEP, 1);
		trace_event(s, s->now, "sleep (%s)", sleep_names[s->sleep_mode]);
	}
}

/* ---- the run --------------------------------------------------------------------------- */

enum sim_stop sim_step(struct sim *s)
{
	if (s->stop != SIM_RUNNING)
		return s->stop;
	apply_events(s, s->now);
	if (s->reset_pending) {
		do_reset(s);
		return s->stop;
	}
	if (s->state == ST_RESET || s->state == ST_BOOT) {
		wait_step(s);
	} else if (s->state == ST_SLEEP) {
		int v = irq_next(s);
		if (v >= 0 && flag(s, FI))
			wake(s, v);
		else
			wait_step(s);
	} else {
		int v = flag(s, FI) && !s->inhibit ? irq_next(s) : -1;
		if (v >= 0) {
			irq_enter(s, v);
			s->cycles += 4;
			advance(s, 4);
		} else {
			exec(s);
		}
	}
	return s->stop;
}

static void finish(struct sim *s)
{
	usart_line(s, s->now);
	simc_uart_finish(&s->sc, s->now);
}

enum sim_stop sim_run(struct sim *s)
{
	while (s->stop == SIM_RUNNING) {
		if (s->now >= s->sc.until) {
			s->stop = SIM_STOP_UNTIL;
			break;
		}
		sim_step(s);
	}
	finish(s);
	return s->stop;
}

/* ---- construction --------------------------------------------------------------------- */

static void power_on(struct sim *s)
{
	memset(s->data, 0, s->data_size);
	*regp(s, SIM_RSTF) = s->dev.porf;
	set_sp(s, s->ramend);
	s->pc = s->ipc = 0;
	s->mn_from = MN_POWER_ON;
	s->state = ST_RUN;
	s->min_sp = 0xFFFF;
	for (int p = 0; p < SIM_MAX_PINS; p++) {
		s->gpio.drive[p] = PIN_Z;
		s->gpio.level[p] = PIN_Z;
	}
	periph_reset(s);
}

struct sim *sim_new(arena *a, const struct sim_device *dev)
{
	struct sim *s = arena_alloc(a, sizeof *s);
	s->a = a;
	s->dev = *dev;
	assert(dev->flash_size >= 2 && (dev->flash_size & (dev->flash_size - 1)) == 0);
	assert(dev->npins <= SIM_MAX_PINS && dev->io_base == 0x20 && dev->io_end <= dev->sram_start &&
	       dev->sram_start <= 0x20 + SIM_IO_SPAN && dev->vector_words >= 1 && dev->vector_words <= 2);
	s->ramend = (uint32_t)dev->sram_start + dev->sram_size - 1;
	for (s->spmask = 0xFF; s->spmask < s->ramend; s->spmask = s->spmask << 1 | 1)
		;
	s->data_size = s->ramend + 1;
	s->flash_words = dev->flash_size / 2;
	s->pcmask = s->flash_words - 1;
	s->flash = arena_alloc(a, s->flash_words * sizeof *s->flash);
	s->loaded = arena_alloc(a, dev->flash_size);
	s->dec = arena_alloc(a, s->flash_words * sizeof *s->dec);
	s->data = arena_alloc(a, s->data_size);
	for (uint32_t w = 0; w < s->flash_words; w++)
		s->flash[w] = 0xFFFF;
	for (uint32_t w = 0; w < s->flash_words; w++)
		avr_decode(0xFFFF, 0xFFFF, &s->dec[w]);
	host_init(s);
	/* Every register the manifest names: its name for the trace, its
	 * model, and a warning when the program writes one no model owns. */
	for (uint32_t u = 0; u < dev->nunmodelled; u++) {
		uint16_t addr = dev->unmodelled_addr[u];
		if (addr < 0x20 || addr >= dev->sram_start)
			continue;
		s->io_name[addr - 0x20] = s->dev.unmodelled_name[u];
		s->io_owner[addr - 0x20] = (uint8_t)owner_of(dev, addr);
		/* The general purpose I/O registers are bytes with no function:
		 * storing is all they do, so they are modelled (docs/sim.md §8). */
		if (!s->io_owner[addr - 0x20] && !plain_of(dev, addr) &&
		    strncmp(s->dev.unmodelled_name[u], "GPIOR", 5) != 0)
			s->unmodelled_at[addr - 0x20] = (uint8_t)(u + 1);
	}
	for (uint32_t io = 0x20; io < dev->sram_start; io++)   /* a register's second byte */
		if (!s->io_owner[io - 0x20])
			s->io_owner[io - 0x20] = (uint8_t)owner_of(dev, (uint16_t)io);
	s->io_name[SREG_ADDR - 0x20] = "SREG";
	s->io_name[SPL_ADDR - 0x20] = "SPL";
	s->io_name[SPH_ADDR - 0x20] = "SPH";
	power_on(s);
	return s;
}

static void predecode(struct sim *s, uint32_t from, uint32_t to)
{
	for (uint32_t w = from ? from - 1 : 0; w < to && w < s->flash_words; w++)
		avr_decode(s->flash[w], s->flash[(w + 1) & s->pcmask], &s->dec[w]);
}

void sim_load_words(struct sim *s, uint32_t at, const uint16_t *w, uint32_t n)
{
	for (uint32_t k = 0; k < n && at + k < s->flash_words; k++) {
		s->flash[at + k] = w[k];
		s->loaded[2 * (at + k)] = s->loaded[2 * (at + k) + 1] = 1;
		if (2 * (at + k + 1) > s->image_bytes)
			s->image_bytes = 2 * (at + k + 1);
	}
	predecode(s, at, at + n);
}

/* ---- Intel HEX (§9) ---------------------------------------------------------------------- */

struct hex_load {
	struct sim *s;
	uint8_t *img, *seen;
	uint32_t lo, hi;
};

static int hex_put(void *ctx, uint32_t at, uint8_t b, span sp)
{
	struct hex_load *h = ctx;
	if (at >= h->s->dev.flash_size) {
		error_at(sp, "data at 0x%04" PRIx32 " is beyond the %" PRIu32 "-byte flash of the %s", at,
			 h->s->dev.flash_size, h->s->dev.name);
		return -1;
	}
	h->img[at] = b;
	h->seen[at] = 1;
	if (at < h->lo)
		h->lo = at;
	if (at + 1 > h->hi)
		h->hi = at + 1;
	return 0;
}

int sim_load_hex(struct sim *s, uint32_t file)
{
	struct hex_load h = {s, arena_alloc(s->a, s->dev.flash_size), arena_alloc(s->a, s->dev.flash_size),
			     UINT32_MAX, 0};
	int errors = simc_read_hex(file, hex_put, &h);
	if (errors)
		return errors;
	for (uint32_t b = 0; b < s->dev.flash_size; b += 2) {
		if (!h.seen[b] && !h.seen[b + 1])
			continue;
		uint16_t w = s->flash[b / 2];
		if (h.seen[b])
			w = (uint16_t)((w & 0xFF00) | h.img[b]);
		if (h.seen[b + 1])
			w = (uint16_t)((w & 0x00FF) | (h.img[b + 1] << 8));
		s->flash[b / 2] = w;
		s->loaded[b] = h.seen[b];
		s->loaded[b + 1] = h.seen[b + 1];
	}
	if (h.hi > s->image_bytes)
		s->image_bytes = h.hi;
	if (h.lo != UINT32_MAX)
		predecode(s, h.lo / 2, (h.hi + 1) / 2 + 1);
	return 0;
}

/* ---- scripts (§9.1): what only this simulator's scripts say ----------------------------- */

static const char *host_pin_name(void *ctx, int pin)
{
	return ((struct sim *)ctx)->dev.pin_names[pin];
}

static int host_pin_logic(void *ctx, int pin)
{
	return ((struct sim *)ctx)->gpio.level[pin] == PIN_HIGH;
}

static uint8_t host_peek(void *ctx, uint32_t addr)
{
	return ((struct sim *)ctx)->data[addr];
}

static int sim_pin_of(const struct sim *s, const struct simc_line *l, uint32_t a, uint32_t b)
{
	for (int p = 0; p < s->dev.npins; p++)
		if (simc_tok_is(l, a, b, s->dev.pin_names[p]))
			return p;
	return -1;
}

/* A decimal with an optional sign and up to three decimals ("-10.25")
 * in thousandths, within [lo, hi] thousandths; 0, or -1. */
static int parse_milli(const char *t, uint32_t a, uint32_t b, int32_t lo, int32_t hi,
		       int32_t *out)
{
	int neg = a < b && t[a] == '-';
	int64_t v = 0;
	int digits = 0, frac = -1;
	for (uint32_t k = a + (uint32_t)neg; k < b; k++) {
		if (t[k] == '.' && frac < 0) {
			frac = 0;
			continue;
		}
		if (t[k] < '0' || t[k] > '9' || frac == 3 || v > 10000000)
			return -1;
		v = v * 10 + (t[k] - '0');
		digits++;
		if (frac >= 0)
			frac++;
	}
	if (!digits)
		return -1;
	for (int f = frac < 0 ? 0 : frac; f < 3; f++)
		v *= 10;
	if (neg)
		v = -v;
	if (v < lo || v > hi)
		return -1;
	*out = (int32_t)v;
	return 0;
}

/* The kind of sensor a statement's word names (aht20, bmp280), or -1. */
static int sensor_kind(const struct simc_line *l, uint32_t a, uint32_t b)
{
	for (int k = 0; k < SIM_I2C__KINDS; k++)
		if (simc_tok_is(l, a, b, sim_i2c_kind_name(k)))
			return k;
	return -1;
}

/* A sensor's address, the device at it in *dev (or -1); 0, or -1. */
static int sensor_addr(const struct sim *s, const struct simc_line *l, uint32_t a, uint32_t b,
		      uint8_t *addr, int *dev)
{
	uint64_t v;
	if (simc_parse_num(l->text, a, b, &v) != 0 || v > 0x7F)
		return -1;
	*addr = (uint8_t)v;
	*dev = s->bus ? sim_i2c_find(s->bus, (uint8_t)v) : -1;
	return 0;
}

/* The AHT20 measurement fields encode -50..150 C and 0..100 %RH. */
static int sensor_values(struct simc_line *l, int32_t *t_mc, int32_t *rh_m)
{
	uint32_t a, b;
	return simc_token(l, 1, &a, &b) && parse_milli(l->text, a, b, -50000, 150000, t_mc) == 0 &&
	       simc_token(l, 1, &a, &b) && parse_milli(l->text, a, b, 0, 100000, rh_m) == 0 ? 0 : -1;
}

/* i2c SDA SCL; aht20 ADDR [T RH]; bmp280 ADDR. */
static int host_statement(void *ctx, struct simc_script *sc, struct simc_line *l, uint32_t a,
			  uint32_t b, span stmt)
{
	struct sim *s = ctx;
	uint32_t c, e;
	if (simc_tok_is(l, a, b, "i2c")) {
		int ps = -1, pc = -1;
		if (!simc_token(l, 1, &c, &e) || (ps = sim_pin_of(s, l, c, e)) < 0 ||
		    !simc_token(l, 1, &c, &e) || (pc = sim_pin_of(s, l, c, e)) < 0 || ps == pc) {
			error_at(stmt, "i2c SDA SCL (two pins of the %s)", s->dev.name);
			return -1;
		}
		if (s->bus) {
			error_at(stmt, "an i2c bus is already declared (the simulator models one)");
			return -1;
		}
		s->bus = sim_i2c_new(s->a, s->dev.clock_hz);
		s->bus_sda = (uint8_t)ps;
		s->bus_scl = (uint8_t)pc;
		pins_update(s, s->now);
		return 1;
	}
	int kind = sensor_kind(l, a, b);
	if (kind < 0)
		return 0;
	const char *name = sim_i2c_kind_name(kind);
	uint8_t addr;
	int dev;
	int32_t tv = 25000, rv = 50000;
	if (!simc_token(l, 1, &c, &e) || sensor_addr(s, l, c, e, &addr, &dev) != 0) {
		if (kind == SIM_I2C_BMP280)
			error_at(stmt, "bmp280 ADDR (0x76 or 0x77)");
		else
			error_at(stmt, "%s ADDR [T RH] (a 7-bit address; T degrees C, RH %%)", name);
		return -1;
	}
	struct simc_line rest = *l;
	if (kind == SIM_I2C_BMP280) {
		if ((addr != 0x76 && addr != 0x77) || simc_token(&rest, 1, &c, &e)) {
			error_at(stmt, "bmp280 ADDR (0x76 or 0x77)");
			return -1;
		}
	} else if (simc_token(&rest, 1, &c, &e) && sensor_values(l, &tv, &rv) != 0) {
		error_at(stmt, "%s ADDR [T RH] (T from -50 to 150 degrees C, RH from 0 to "
			 "100 %%, up to three decimals)", name);
		return -1;
	}
	if (!s->bus) {
		error_at(stmt, "%s needs the bus it is on: an 'i2c SDA SCL' statement before "
			 "it", name);
		return -1;
	}
	if (sim_i2c_add(s->bus, kind, addr, tv, rv) < 0) {
		error_at(stmt, dev >= 0 ? "a device is already attached at 0x%02x"
			 : "too many devices on the bus at 0x%02x (SIM_I2C_MAX_DEVICES = 8)", addr);
		return -1;
	}
	(void)sc;
	return 1;
}

/* at TIME: aht20 ADDR T RH: what it measures from then on. */
static int host_at(void *ctx, struct simc_script *sc, struct simc_line *l, uint32_t a, uint32_t b,
		   span stmt, struct simc_ev *m)
{
	struct sim *s = ctx;
	int kind = sensor_kind(l, a, b);
	if (kind < 0)
		return 0;
	const char *name = sim_i2c_kind_name(kind);
	uint8_t addr;
	int dev;
	uint32_t c, e;
	if (kind == SIM_I2C_BMP280) {
		error_at(stmt, "bmp280 uses a fixed reference sample");
		return -1;
	}
	if (!simc_token(l, 1, &c, &e) || sensor_addr(s, l, c, e, &addr, &dev) != 0 ||
	    sensor_values(l, &m->x, &m->y) != 0) {
		error_at(stmt, "at TIME: %s ADDR T RH (T from -50 to 150 degrees C, RH "
			 "from 0 to 100 %%, up to three decimals)", name);
		return -1;
	}
	if (dev < 0 || sim_i2c_kind(s->bus, dev) != kind) {
		error_at(stmt, "no %s is attached at 0x%02x (an %s statement before "
			 "this one attaches it)", name, addr, name);
		return -1;
	}
	m->dev = (uint8_t)dev;
	if (simc_token(l, 1, &c, &e)) {
		error_at(simc_span(l, c, e), "unexpected '%.*s' at the end of the statement",
			 (int)(e - c), l->text + c);
		return -1;
	}
	(void)sc;
	return 1;
}

/* expect aht20|bmp280 ADDR reads N. */
static int host_expect(void *ctx, struct simc_script *sc, struct simc_line *l, uint32_t a,
		       uint32_t b, span stmt)
{
	struct sim *s = ctx;
	int kind = sensor_kind(l, a, b);
	if (kind < 0)
		return 0;
	const char *name = sim_i2c_kind_name(kind);
	uint32_t c, e;
	uint8_t addr;
	int dev;
	uint64_t v;
	if (!simc_token(l, 1, &c, &e) || sensor_addr(s, l, c, e, &addr, &dev) != 0 ||
	    !simc_token(l, 1, &c, &e) || !simc_tok_is(l, c, e, "reads") || !simc_token(l, 1, &c, &e) ||
	    simc_parse_num(l->text, c, e, &v) != 0) {
		error_at(stmt, "expect %s ADDR reads N", name);
		return -1;
	}
	if (dev < 0 || sim_i2c_kind(s->bus, dev) != kind) {
		error_at(stmt, "no %s is attached at 0x%02x", name, addr);
		return -1;
	}
	struct simc_expect *x = simc_new_expect(sc, stmt, SIMC_X_EXT);
	if (!x)
		return -1;
	x->addr = (uint32_t)dev;
	x->n = v;
	return 1;
}

static void host_check(void *ctx, const struct simc_expect *x)
{
	struct sim *s = ctx;
	if (sim_i2c_reads(s->bus, (int)x->addr) != x->n)
		error_at(x->sp, "expectation failed: %" PRIu32 " measurements read out",
			 sim_i2c_reads(s->bus, (int)x->addr));
}

static void host_init(struct sim *s)
{
	struct simc_host *h = &s->host;
	h->ctx = s;
	h->name = s->dev.name;
	h->clock_hz = s->dev.clock_hz;
	h->npins = s->dev.npins;
	h->pin_name = host_pin_name;
	h->pin_logic = host_pin_logic;
	h->mem_top = s->ramend;
	h->peek = host_peek;
	h->statements = "until, at, uart, i2c, aht20, bmp280, print, expect";
	h->expects = "a pin, uart, mem, cycles, stop, resets, aht20 or bmp280";
	h->statement = host_statement;
	h->at_ext = host_at;
	h->expect_ext = host_expect;
	h->check_ext = host_check;
	simc_script_init(&s->sc, s->a, h);
	s->sc.until = s->dev.clock_hz;  /* 1 s */
}

int sim_load_script(struct sim *s, uint32_t file)
{
	return simc_load_script(&s->sc, file);
}

int sim_parse_time(const struct sim *s, const char *text, uint64_t *cycles)
{
	return simc_parse_time(s->dev.clock_hz, text, 0, (uint32_t)strlen(text), cycles);
}

void sim_set_until(struct sim *s, uint64_t cycles)
{
	s->sc.until = cycles;
	s->sc.until_set = 1;
}

void sim_set_vcd(struct sim *s)
{
	s->sleep_sig = 1;
	s->sc.tl.keep = 1;
}

void sim_set_trace(struct sim *s, FILE *out)
{
	s->trace = out;
	if (out)
		fprintf(out, "%10s  %4s  %-28s %3s  %s\n", "cycle", "pc", "instruction", "cyc", "effect");
}

/* ---- regions (§9.3) ---------------------------------------------------------------------- */

int sim_load_regions(struct sim *s, uint32_t file)
{
	return simc_load_regions(&s->sc, file, s->dev.flash_size, s->data_size);
}

/* ---- after the run ------------------------------------------------------------------------ */

static void fmt_time(const struct sim *s, uint64_t cycles, char *buf, size_t n)
{
	simc_fmt_time(s->dev.clock_hz, cycles, buf, n);
}

static int stop_kind(const struct sim *s)
{
	switch (s->stop) {
	case SIM_STOP_BREAK:
		return 1;
	case SIM_STOP_ERROR:
		return 2;
	default:
		return s->state == ST_SLEEP ? 3 : 0;
	}
}

int sim_check(struct sim *s)
{
	return simc_check(&s->sc, s->cycles, s->nresets, stop_kind(s));
}

void sim_report(struct sim *s, FILE *out)
{
	char a[32], b[32];
	switch (s->stop) {
	case SIM_STOP_BREAK:
		fprintf(out, "stop      break at 0x%04" PRIx32 "\n", 2 * s->stop_pc);
		break;
	case SIM_STOP_ERROR:
		fprintf(out, "stop      error at 0x%04" PRIx32 "\n", 2 * s->stop_pc);
		break;
	default:
		if (s->state == ST_SLEEP)
			fprintf(out, "stop      until (asleep, %s)\n", sleep_names[s->sleep_mode]);
		else if (s->state == ST_RESET)
			fprintf(out, "stop      until (in reset)\n");
		else if (s->state == ST_BOOT)
			fprintf(out, "stop      until (in the bootloader)\n");
		else
			fprintf(out, "stop      until\n");
		break;
	}
	fmt_time(s, s->now, a, sizeof a);
	fmt_time(s, s->asleep, b, sizeof b);
	fprintf(out, "time      %" PRIu64 " cycles (%s), %" PRIu64 " executed, %" PRIu64 " asleep (%s)",
		s->now, a, s->cycles, s->asleep, b);
	if (s->nresets) {
		fmt_time(s, s->in_reset, b, sizeof b);
		fprintf(out, ", %" PRIu64 " in reset (%s)", s->in_reset, b);
	}
	if (s->nboots) {
		fmt_time(s, s->in_boot, b, sizeof b);
		fprintf(out, ", %" PRIu64 " in the bootloader (%s)", s->in_boot, b);
	}
	fputc('\n', out);
	uint32_t top = s->stack_top ? s->stack_top : s->ramend - s->dev.reserved;
	if (s->min_sp == 0xFFFF || s->min_sp >= top)
		fprintf(out, "stack     0 bytes\n");
	else
		fprintf(out, "stack     %" PRIu32 " bytes (lowest SP 0x%04x)\n", top - s->min_sp,
			s->min_sp);
	simc_report_uarts(&s->sc, out);
	if (s->bus)
		sim_i2c_report(s->bus, out, s->dev.pin_names[s->bus_sda], s->dev.pin_names[s->bus_scl]);
	for (uint32_t k = 0; k < s->nresets && k < SIM_MAX_RESETS; k++) {
		const struct reset_rec *r = &s->resets[k];
		fmt_time(s, r->t, a, sizeof a);
		fprintf(out, "reset     watchdog at %" PRIu64 " (%s)", r->t, a);
		if (s->dev.reserved) {
			fprintf(out, ", reserved 0x%04" PRIx32 ":", s->ramend + 1 - s->dev.reserved);
			for (unsigned j = 0; j < s->dev.reserved && j < sizeof r->reserved; j++)
				fprintf(out, " %02x", r->reserved[j]);
		}
		fputc('\n', out);
	}
	if (s->nresets > SIM_MAX_RESETS)
		fprintf(out, "reset     ... %" PRIu32 " more (SIM_MAX_RESETS = %d are listed)\n",
			s->nresets - SIM_MAX_RESETS, SIM_MAX_RESETS);
	static const char *const from[] = {"a jump to 0", "power-on", "a watchdog reset"};
	for (uint32_t k = 0; k < s->nboots && k < SIM_MAX_RESETS; k++) {
		const struct boot_rec *r = &s->boots[k];
		fmt_time(s, r->t, a, sizeof a);
		fprintf(out, "boot      micronucleus at %" PRIu64 " (%s), after %s", r->t, a, from[r->from]);
		fmt_time(s, r->end, b, sizeof b);
		if (r->cut)
			fprintf(out, "; reset by the watchdog at %" PRIu64 " (%s): WDRF is set, so it cannot "
				"stop the watchdog\n", r->end, b);
		else if (r->end)
			fprintf(out, "; the program from %" PRIu64 " (%s)\n", r->end, b);
		else
			fprintf(out, "; still in it\n");
	}
	if (s->nboots > SIM_MAX_RESETS)
		fprintf(out, "boot      ... %" PRIu32 " more (SIM_MAX_RESETS = %d are listed)\n",
			s->nboots - SIM_MAX_RESETS, SIM_MAX_RESETS);
	simc_report_mems(&s->sc, out);
	if (s->prof_on)
		prof_report(s, out);
	simc_report_expect(&s->sc, out);
}

void sim_write_vcd(struct sim *s, FILE *out)
{
	struct simc_vcd_sig sigs[SIM_MAX_PINS + 1];
	int n = 0;
	for (int p = 0; p < s->dev.npins; p++)
		sigs[n++] = (struct simc_vcd_sig){p, s->dev.pin_names[p], PIN_Z};
	sigs[n++] = (struct simc_vcd_sig){SIG_SLEEP, "sleep", 0};
	simc_write_vcd(out, s->dev.name, s->dev.clock_hz, sigs, n, &s->sc.tl, s->now);
}
void sim_disasm(struct sim *s, FILE *out)
{
	for (uint32_t w = 0; w < s->flash_words; w++) {
		if (!s->loaded[2 * w] && !s->loaded[2 * w + 1])
			continue;
		const struct avr_insn *i = &s->dec[w];
		int two = i->words == 2 && w + 1 < s->flash_words &&
			  (s->loaded[2 * w + 2] || s->loaded[2 * w + 3]);
		struct avr_insn one;
		if (i->words == 2 && !two) {
			one = *i;
			one.op = AVR_UNDEF;
			one.words = 1;
			i = &one;
		}
		struct avr_text t;
		avr_text(i, 2 * w, &t);
		uint16_t w0 = s->flash[w];
		fprintf(out, "%4" PRIx32 ":\t%02x %02x ", 2 * w, w0 & 0xFF, w0 >> 8);
		if (two)
			fprintf(out, "%02x %02x ", s->flash[w + 1] & 0xFF, s->flash[w + 1] >> 8);
		else
			fprintf(out, "      ");
		fprintf(out, "\t%s", t.mnem);
		if (t.ops[0])
			fprintf(out, "\t%s", t.ops);
		if (t.comment[0])
			fprintf(out, "\t; %s", t.comment);
		fputc('\n', out);
		if (two)
			w++;
	}
}


/* ---- accessors ---------------------------------------------------------------------------- */

uint8_t *sim_data(struct sim *s) { return s->data; }
uint32_t sim_data_size(const struct sim *s) { return s->data_size; }
uint32_t sim_pc(const struct sim *s) { return 2 * s->pc; }
void sim_set_pc(struct sim *s, uint32_t byte_addr) { s->pc = (byte_addr / 2) & s->pcmask; }
uint64_t sim_cycles(const struct sim *s) { return s->cycles; }
uint64_t sim_time(const struct sim *s) { return s->now; }
uint64_t sim_asleep(const struct sim *s) { return s->asleep; }
uint32_t sim_resets(const struct sim *s) { return s->nresets; }
uint16_t sim_lowest_sp(const struct sim *s) { return s->min_sp; }

void sim_set_stack_top(struct sim *s, uint32_t top) { s->stack_top = top; }

int sim_log_uart(struct sim *s, const char *pin, uint32_t baud)
{
	return simc_log_uart(&s->sc, pin, baud);
}

int sim_frame_uart(struct sim *s, char *pin, size_t cap, uint32_t *baud)
{
	return simc_frame_uart(&s->sc, pin, cap, baud);
}

uint32_t sim_uart_bytes(const struct sim *s, int u, const uint8_t **bytes, const uint64_t **times)
{
	return simc_uart_bytes(&s->sc, u, bytes, times);
}

uint64_t sim_clock(const struct sim *s) { return s->dev.clock_hz; }
enum sim_stop sim_stopped(const struct sim *s) { return s->stop; }
