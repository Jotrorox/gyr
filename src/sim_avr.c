/* sim_avr.c: the AVR instruction decoder and the ATtiny85 simulator. The
 * specification is docs/sim.md; section numbers below refer to it. */

#include "sim_avr.h"

#include <assert.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- 64-bit arithmetic ------------------------------------------------------ */

/* floor(a * b / c) with a 128-bit intermediate. The result must fit. */
static uint64_t muldiv(uint64_t a, uint64_t b, uint64_t c)
{
	uint64_t al = a & 0xFFFFFFFFu, ah = a >> 32, bl = b & 0xFFFFFFFFu, bh = b >> 32;
	uint64_t p0 = al * bl, p1 = al * bh, p2 = ah * bl, p3 = ah * bh;
	uint64_t mid = (p0 >> 32) + (p1 & 0xFFFFFFFFu) + (p2 & 0xFFFFFFFFu);
	uint64_t lo = (p0 & 0xFFFFFFFFu) | (mid << 32);
	uint64_t hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
	if (hi == 0)
		return lo / c;
	uint64_t q = 0, rem = 0;
	for (int i = 127; i >= 0; i--) {
		uint64_t top = rem >> 63;
		rem = (rem << 1) | ((i >= 64 ? hi >> (i - 64) : lo >> i) & 1);
		q <<= 1;
		if (top || rem >= c) {
			rem -= c;
			q |= 1;
		}
	}
	return q;
}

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

const char *const sim_reg_names[SIM_REG__COUNT] = {
	"PINB", "DDRB", "PORTB",
	"TCCR0A", "TCCR0B", "TCNT0", "OCR0A", "OCR0B", "TIMSK", "TIFR", "GTCCR",
	"MCUCR", "MCUSR", "GIMSK", "GIFR", "PCMSK", "WDTCR",
};

const char *const sim_vec_names[SIM_VEC__COUNT] = {
	"INT0", "PCINT0", "TIMER0_OVF", "TIMER0_COMPA", "TIMER0_COMPB", "WDT",
};

void sim_device_attiny85(struct sim_device *d)
{
	static const uint16_t regs[SIM_REG__COUNT] = {
		0x36, 0x37, 0x38, 0x4A, 0x53, 0x52, 0x49, 0x48, 0x59, 0x58, 0x4C,
		0x55, 0x54, 0x5B, 0x5A, 0x35, 0x41,
	};
	static const uint8_t vecs[SIM_VEC__COUNT] = {1, 2, 5, 10, 11, 12};
	memset(d, 0, sizeof *d);
	snprintf(d->name, sizeof d->name, "attiny85");
	d->clock_hz = 1000000;
	d->flash_size = 8192;
	d->sram_start = 0x60;
	d->sram_size = 512;
	d->reserved = 2;
	d->io_base = 0x20;
	d->io_bit_end = 0x40;
	d->io_end = 0x60;
	memcpy(d->reg, regs, sizeof regs);
	memcpy(d->vec, vecs, sizeof vecs);
	d->npins = 6;
	for (int p = 0; p < 6; p++)
		snprintf(d->pin_names[p], sizeof d->pin_names[p], "PB%d", p);
	d->int0_pin = 2;
	d->wake_cycles = 6;
	d->reset_delay = 14 + d->clock_hz * 64 / 1000;
}

void sim_device_print(FILE *out, const struct sim_device *d)
{
	unsigned ramend = (unsigned)d->sram_start + d->sram_size - 1;
	fprintf(out, "device     %s (simulator model)\n", d->name);
	fprintf(out, "clock      %" PRIu64 " Hz\n", d->clock_hz);
	fprintf(out, "flash      %" PRIu32 " bytes\n", d->flash_size);
	fprintf(out, "sram       0x%04x..0x%04x (%u bytes), %u reserved at 0x%04x\n",
		d->sram_start, ramend, d->sram_size, d->reserved, ramend + 1 - d->reserved);
	fprintf(out, "io         0x%04x..0x%04x (sbi/cbi below 0x%04x)\n", d->io_base,
		d->io_end - 1u, d->io_bit_end);
	fprintf(out, "pins      ");
	for (unsigned p = 0; p < d->npins; p++)
		fprintf(out, " %s", d->pin_names[p]);
	fprintf(out, " (INT0 on %s)\n", d->pin_names[d->int0_pin]);
	fprintf(out, "wake       %" PRIu32 " cycles from power-down\n", d->wake_cycles);
	fprintf(out, "reset      %" PRIu64 " cycles from a watchdog reset to the first instruction\n",
		d->reset_delay);
	fprintf(out, "registers ");
	for (int r = 0; r < SIM_REG__COUNT; r++)
		fprintf(out, " %s 0x%02x", sim_reg_names[r], d->reg[r]);
	fprintf(out, "\nvectors   ");
	for (int v = 0; v < SIM_VEC__COUNT; v++)
		fprintf(out, " %s %u", sim_vec_names[v], d->vec[v]);
	/* The general purpose I/O registers are bytes and nothing else:
	 * modelled as plain bytes (§2). */
	int plain = 0, other = 0;
	for (uint32_t u = 0; u < d->nunmodelled; u++) {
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
		if (strncmp(d->unmodelled_name[u], "GPIOR", 5))
			fprintf(out, " %s 0x%02x", d->unmodelled_name[u], d->unmodelled_addr[u]);
	fprintf(out, "\n");
}

/* ---- the simulator's state ---------------------------------------------------------- */

enum { SREG_ADDR = 0x5F, SPH_ADDR = 0x5E, SPL_ADDR = 0x5D, SP_MASK = 0x3FF };
enum { FC = 0, FZ, FN, FV, FS, FH, FT, FI };
enum { ST_RUN, ST_SLEEP, ST_RESET };
enum { SM_IDLE = 0, SM_ADC = 1, SM_PDOWN = 2 };
enum { PIN_LOW = 0, PIN_HIGH = 1, PIN_Z = 2 };
enum { SIG_SLEEP = SIM_MAX_PINS, NSIGS };
enum { RESET_WATCHDOG = 1 };

/* bits of the modelled registers (datasheet 2586) */
enum {
	GIMSK_INT0 = 0x40, GIMSK_PCIE = 0x20, GIFR_INTF0 = 0x40, GIFR_PCIF = 0x20,
	TIMSK_OCIE0A = 0x10, TIMSK_OCIE0B = 0x08, TIMSK_TOIE0 = 0x02,
	TIFR_OCF0A = 0x10, TIFR_OCF0B = 0x08, TIFR_TOV0 = 0x02,
	MCUCR_SE = 0x20, MCUCR_PUD = 0x40,
	MCUSR_PORF = 0x01, MCUSR_WDRF = 0x08,
	WDTCR_WDIF = 0x80, WDTCR_WDIE = 0x40, WDTCR_WDP3 = 0x20, WDTCR_WDCE = 0x10,
	WDTCR_WDE = 0x08,
	GTCCR_PSR0 = 0x01, GTCCR_TSM = 0x80,
};

struct ev {               /* a scripted pin level, or bytes written into data memory */
	uint64_t t;
	uint32_t order;
	uint8_t pin, level;
	span sp;
	uint8_t mem;             /* at TIME: mem ADDR VALUE...: n bytes at addr */
	uint8_t n;
	uint16_t addr;
	uint8_t val[16];
};

enum {
	X_TOGGLES, X_TOGGLES_AT, X_LEVEL, X_UART, X_MEM, X_CYCLES, X_STOP, X_RESETS,
};

struct expect {
	span sp;
	uint8_t kind, pin, level;
	uint64_t n;               /* toggles, cycles, resets, stop; level: the time */
	uint64_t *times;          /* toggles at */
	uint32_t ntimes;
	uint16_t addr;
	uint8_t *bytes;           /* uart text, mem bytes */
	uint32_t nbytes;
};

struct region {
	uint32_t pc_lo, pc_hi;    /* byte addresses, [lo, hi) */
	uint32_t lo, hi;          /* data addresses, [lo, hi) */
	const char *name;
	/* A tail region: lo is elem0 + len x esize, with len the len_bytes
	 * little-endian bytes at len_addr when the store happens. */
	uint8_t tail, len_bytes;
	uint32_t len_addr, elem0, esize;
};

struct change {
	uint64_t t;
	uint8_t sig, v;
};

struct reset_rec {
	uint64_t t;
	uint8_t cause;
	uint8_t reserved[8];
};

struct uart {
	uint8_t pin;
	uint8_t level;            /* logic level the decoder last saw */
	uint8_t busy, nbit, shift, full;
	uint32_t baud;
	uint64_t t0;
	uint8_t *bytes;
	uint32_t n, framing;
};

struct sim_gpio {
	uint8_t drive[SIM_MAX_PINS];      /* scripted: PIN_LOW, PIN_HIGH, PIN_Z */
	uint8_t level[SIM_MAX_PINS];      /* electrical: PIN_LOW, PIN_HIGH, PIN_Z */
	uint8_t prev_logic[SIM_MAX_PINS]; /* logic level before the last change */
	uint64_t changed_at[SIM_MAX_PINS];
	uint8_t warned;                   /* contention warned, per pin */
};

struct sim_timer0 {
	uint16_t presc;           /* the 10-bit prescaler */
	uint8_t block;            /* TCNT0 written: no compare match at the next timer clock */
	uint8_t down;             /* phase correct: counting down */
	uint8_t ocr[2];           /* effective OCR0A/OCR0B in the PWM modes */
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
	uint32_t flash_words, pcmask;
	uint16_t *flash;
	uint8_t *loaded;          /* per flash byte: loaded from the image */
	uint32_t image_bytes;     /* highest loaded byte + 1 */
	struct avr_insn *dec;     /* flash, predecoded */
	uint8_t *data;            /* the data space */

	uint32_t pc, ipc;         /* word addresses: next, and the current instruction */
	uint64_t now, cycles, asleep, in_reset, until, t_end;
	int until_set;
	uint8_t state, sleep_mode, inhibit, sleep_req, reset_pending;
	uint64_t reset_left;
	enum sim_stop stop;
	uint32_t stop_pc;

	struct sim_gpio gpio;
	struct sim_timer0 t0;
	struct sim_wdt wdt;
	uint8_t io_owner[0x40];   /* by I/O address: 1 + periphs[] index, 0 plain */
	const char *io_name[0x40];
	uint8_t warned_unmodelled[SIM_MAX_UNMODELLED];
	uint8_t unmodelled_at[0x40];  /* 1 + index into dev.unmodelled_*, 0 none */

	struct ev *ev;
	uint32_t nev, nextev;
	struct expect *ex;
	uint32_t nex;
	int failed;
	struct { uint16_t addr, count; } print[SIM_MAX_PRINTS];
	uint32_t nprint;
	struct uart uart[SIM_MAX_UARTS];
	uint32_t nuart;
	struct region *regions;
	uint32_t nregions;

	struct change *ch;
	uint32_t nch, capch;
	int ch_full;
	struct reset_rec resets[SIM_MAX_RESETS];
	uint32_t nresets;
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
	sp &= SP_MASK;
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
	if (s->ch_full)
		return;
	if (s->nch == SIM_MAX_CHANGES) {
		error_plain("the pin timeline is full (SIM_MAX_CHANGES = %d changes); later changes "
			    "are not recorded", SIM_MAX_CHANGES);
		s->ch_full = 1;
		return;
	}
	if (s->nch && s->ch[s->nch - 1].t > t) {
		/* Changes are recorded in time order (§7); anything else is a bug. */
		fprintf(stderr, "mote: internal error: pin change at %" PRIu64 " after %" PRIu64 "\n",
			t, s->ch[s->nch - 1].t);
		abort();
	}
	if (s->nch == s->capch) {
		uint32_t cap = s->capch ? 2 * s->capch : 256;
		struct change *n = arena_alloc(s->a, cap * sizeof *n);
		if (s->nch)
			memcpy(n, s->ch, s->nch * sizeof *n);
		s->ch = n;
		s->capch = cap;
	}
	s->ch[s->nch++] = (struct change){t, (uint8_t)sig, (uint8_t)v};
}

/* ---- GPIO and pin interrupts (§8.1, §8.2) ------------------------------------------- */

static int clkio_runs(const struct sim *s)
{
	return s->state == ST_RUN || (s->state == ST_SLEEP && s->sleep_mode == SM_IDLE);
}

static uint64_t uart_sample(const struct sim *s, const struct uart *u, unsigned i)
{
	return u->t0 + muldiv(2 * (uint64_t)i + 1, s->dev.clock_hz, 2 * (uint64_t)u->baud);
}

/* Processes the decoder's samples before time t, at the level it holds. */
static void uart_advance(struct sim *s, struct uart *u, uint64_t t)
{
	while (u->busy) {
		uint64_t st = uart_sample(s, u, u->nbit);
		if (st >= t)
			return;
		if (u->nbit == 0) {
			if (u->level) {
				u->busy = 0;  /* a glitch, not a start bit */
				return;
			}
		} else if (u->nbit <= 8) {
			u->shift = (uint8_t)(u->shift | (u->level << (u->nbit - 1)));
		} else {
			if (!u->level)
				u->framing++;
			if (u->n == SIM_MAX_UART_BYTES) {
				if (!u->full)
					error_plain("uart %s keeps at most SIM_MAX_UART_BYTES = %d bytes",
						    s->dev.pin_names[u->pin], SIM_MAX_UART_BYTES);
				u->full = 1;
			} else {
				u->bytes[u->n++] = u->shift;
			}
			u->busy = 0;
			return;
		}
		u->nbit++;
	}
}

static void uart_edge(struct sim *s, struct uart *u, uint64_t t, int level)
{
	uart_advance(s, u, t);
	if (!u->busy && u->level && !level) {
		u->busy = 1;
		u->t0 = t;
		u->nbit = 0;
		u->shift = 0;
	}
	u->level = (uint8_t)level;
}

static void pin_logic_changed(struct sim *s, int p, int level, uint64_t t)
{
	if (reg(s, SIM_PCMSK) & (1u << p))
		*regp(s, SIM_GIFR) |= GIFR_PCIF;
	if (p == s->dev.int0_pin && clkio_runs(s)) {
		unsigned isc = reg(s, SIM_MCUCR) & 3;
		if (isc == 1 || (isc == 2 && !level) || (isc == 3 && level))
			*regp(s, SIM_GIFR) |= GIFR_INTF0;
	}
	for (uint32_t u = 0; u < s->nuart; u++)
		if (s->uart[u].pin == p)
			uart_edge(s, &s->uart[u], t, level);
}

/* Recomputes every pin's level at time t (§8.1). */
static void pins_update(struct sim *s, uint64_t t)
{
	struct sim_gpio *g = &s->gpio;
	uint8_t ddr = reg(s, SIM_DDRB), port = reg(s, SIM_PORTB);
	int pud = (reg(s, SIM_MCUCR) & MCUCR_PUD) != 0;
	for (int p = 0; p < s->dev.npins; p++) {
		unsigned m = 1u << p;
		int v;
		if (ddr & m) {
			v = (port & m) ? PIN_HIGH : PIN_LOW;
			if (g->drive[p] != PIN_Z && g->drive[p] != v && !(g->warned & m)) {
				g->warned |= (uint8_t)m;
				warning_plain("%s is an output driving %s while the script drives it %s at "
					      "cycle %" PRIu64 "; the output wins", s->dev.pin_names[p],
					      v ? "high" : "low", g->drive[p] ? "high" : "low", t);
			}
		} else if (g->drive[p] != PIN_Z) {
			v = g->drive[p];
		} else {
			v = (port & m) && !pud ? PIN_HIGH : PIN_Z;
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

/* PINB through the synchroniser: the levels of the cycle before now. */
static uint8_t pins_read(const struct sim *s)
{
	const struct sim_gpio *g = &s->gpio;
	uint8_t v = 0;
	for (int p = 0; p < s->dev.npins; p++) {
		int l = g->changed_at[p] >= s->now ? g->prev_logic[p] : g->level[p] == PIN_HIGH;
		v = (uint8_t)(v | (l << p));
	}
	return v;
}

static uint8_t pin_mask(const struct sim *s)
{
	return (uint8_t)((1u << s->dev.npins) - 1);
}

static uint8_t merge(uint8_t old, uint8_t v, uint8_t mask)
{
	return (uint8_t)((old & ~mask) | (v & mask));
}

static uint8_t gpio_read(struct sim *s, uint16_t addr)
{
	if (addr == s->dev.reg[SIM_PINB])
		return pins_read(s);
	return s->data[addr];
}

static void gpio_write(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask)
{
	if (addr == s->dev.reg[SIM_PINB])
		*regp(s, SIM_PORTB) ^= (uint8_t)(v & mask & pin_mask(s));
	else if (addr == s->dev.reg[SIM_MCUCR])
		s->data[addr] = merge(s->data[addr], v, mask);
	else
		s->data[addr] = merge(s->data[addr], v, mask) & pin_mask(s);
	pins_update(s, s->t_end);
}

static void gpio_reset(struct sim *s)
{
	s->gpio.warned = 0;
	pins_update(s, s->now);
}

static uint8_t extint_read(struct sim *s, uint16_t addr)
{
	return s->data[addr];
}

static void extint_write(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask)
{
	if (addr == s->dev.reg[SIM_GIFR])
		s->data[addr] &= (uint8_t)~(v & mask & (GIFR_INTF0 | GIFR_PCIF));
	else
		s->data[addr] = merge(s->data[addr], v, mask);
}

/* ---- Timer0 (§8.3) ------------------------------------------------------------------ */

static unsigned t0_wgm(const struct sim *s)
{
	return ((reg(s, SIM_TCCR0B) >> 1) & 4) | (reg(s, SIM_TCCR0A) & 3);
}

static int t0_pwm(unsigned wgm)
{
	return wgm != 0 && wgm != 2;
}

static unsigned t0_div(const struct sim *s)
{
	static const uint16_t by[8] = {0, 1, 8, 64, 256, 1024, 0, 0};
	return by[reg(s, SIM_TCCR0B) & 7];
}

static void t0_tick(struct sim *s)
{
	struct sim_timer0 *t = &s->t0;
	unsigned wgm = t0_wgm(s);
	int pwm = t0_pwm(wgm);
	uint8_t *tcnt = regp(s, SIM_TCNT0), *tifr = regp(s, SIM_TIFR);
	uint8_t ocra = pwm ? t->ocr[0] : reg(s, SIM_OCR0A);
	uint8_t ocrb = pwm ? t->ocr[1] : reg(s, SIM_OCR0B);
	if (!t->block) {
		if (*tcnt == ocra)
			*tifr |= TIFR_OCF0A;
		if (*tcnt == ocrb)
			*tifr |= TIFR_OCF0B;
	}
	t->block = 0;
	uint8_t top = (wgm & 4) ? ocra : 0xFF;
	switch (wgm) {
	case 0:
		if (++*tcnt == 0)
			*tifr |= TIFR_TOV0;
		break;
	case 2:
		if (*tcnt == ocra)
			*tcnt = 0;
		else if (++*tcnt == 0)
			*tifr |= TIFR_TOV0;
		break;
	case 3: case 7:
		if (*tcnt == top) {
			*tcnt = 0;
			*tifr |= TIFR_TOV0;
			t->ocr[0] = reg(s, SIM_OCR0A);
			t->ocr[1] = reg(s, SIM_OCR0B);
		} else {
			++*tcnt;
		}
		break;
	default: /* 1, 5: phase correct */
		if (!t->down) {
			if (*tcnt >= top) {
				t->down = 1;
				t->ocr[0] = reg(s, SIM_OCR0A);
				t->ocr[1] = reg(s, SIM_OCR0B);
				if (*tcnt)
					--*tcnt;
			} else {
				++*tcnt;
			}
		} else if (*tcnt == 0) {
			t->down = 0;
			*tifr |= TIFR_TOV0;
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
	unsigned n = t0_div(s);
	if (!n || (reg(s, SIM_GTCCR) & GTCCR_TSM))
		return 0;
	return n - (s->t0.presc & (n - 1));
}

static void t0_step(struct sim *s, uint32_t n)
{
	struct sim_timer0 *t = &s->t0;
	if (reg(s, SIM_GTCCR) & GTCCR_TSM)
		return;  /* prescaler held in reset */
	unsigned by = t0_div(s);
	if (!by) {
		t->presc = (uint16_t)((t->presc + n) & 1023);
		return;
	}
	while (n--) {
		t->presc = (uint16_t)((t->presc + 1) & 1023);
		if ((t->presc & (by - 1)) == 0)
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
	if (addr == d->reg[SIM_TIFR]) {
		*p &= (uint8_t)~(v & mask);  /* every flag, Timer1's too, is cleared by a 1 */
		return;
	}
	if (addr == d->reg[SIM_GTCCR]) {
		*p = merge(*p, v, mask);
		if (*p & GTCCR_PSR0) {
			s->t0.presc = 0;
			if (!(*p & GTCCR_TSM))
				*p &= (uint8_t)~GTCCR_PSR0;
		}
		return;
	}
	if (addr == d->reg[SIM_TCNT0]) {
		*p = merge(*p, v, mask);
		s->t0.block = 1;
		return;
	}
	int was_pwm = t0_pwm(t0_wgm(s));
	if (addr == d->reg[SIM_TCCR0B])
		*p = merge(*p, v, mask) & 0x0F;  /* FOC0A/FOC0B are strobes (§8.3) */
	else
		*p = merge(*p, v, mask);
	unsigned wgm = t0_wgm(s);
	if (addr == d->reg[SIM_TCCR0A] || addr == d->reg[SIM_TCCR0B]) {
		uint8_t a = reg(s, SIM_TCCR0A), cs = reg(s, SIM_TCCR0B) & 7;
		if (a & 0xF0)
			fail(s, "TCCR0A = 0x%02x drives the output compare pins (COM0A/COM0B), which the "
			     "simulator does not model", a);
		else if (cs >= 6)
			fail(s, "TCCR0B selects the external clock on T0 (CS0 = %u), which the simulator "
			     "does not model", cs);
		else if (wgm == 4 || wgm == 6)
			fail(s, "Timer0 waveform mode %u is reserved", wgm);
		if (t0_pwm(wgm) && !was_pwm) {
			s->t0.ocr[0] = reg(s, SIM_OCR0A);
			s->t0.ocr[1] = reg(s, SIM_OCR0B);
		}
	}
	if (!t0_pwm(wgm) && addr == d->reg[SIM_OCR0A])
		s->t0.ocr[0] = *p;
	if (!t0_pwm(wgm) && addr == d->reg[SIM_OCR0B])
		s->t0.ocr[1] = *p;
}

static void t0_reset(struct sim *s)
{
	memset(&s->t0, 0, sizeof s->t0);
}

/* ---- the watchdog (§8.5) -------------------------------------------------------------- */

static int wdt_wde(const struct sim *s)
{
	return (reg(s, SIM_WDTCR) & WDTCR_WDE) || (reg(s, SIM_MCUSR) & MCUSR_WDRF);
}

static int wdt_runs(const struct sim *s)
{
	return wdt_wde(s) || (reg(s, SIM_WDTCR) & WDTCR_WDIE);
}

static unsigned wdt_wdp(const struct sim *s)
{
	uint8_t v = reg(s, SIM_WDTCR);
	return (v & 7) | ((v & WDTCR_WDP3) >> 2);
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
	uint8_t *w = regp(s, SIM_WDTCR);
	int wde = wdt_wde(s), wdie = (*w & WDTCR_WDIE) != 0;
	if (wde && (!wdie || (*w & WDTCR_WDIF))) {
		if (!s->reset_pending)
			trace_event(s, t, "watchdog timeout: reset");
		s->reset_pending = 1;
	} else if (wdie) {
		*w |= WDTCR_WDIF;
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
	if (addr == s->dev.reg[SIM_WDTCR]) {
		if (reg(s, SIM_MCUSR) & MCUSR_WDRF)
			v |= WDTCR_WDE;
		if (s->wdt.window && s->now <= s->wdt.window_end)
			v |= WDTCR_WDCE;
	}
	return v;
}

static void wdt_write(struct sim *s, uint16_t addr, uint8_t v, uint8_t mask)
{
	uint8_t *p = &s->data[addr];
	if (addr == s->dev.reg[SIM_MCUSR]) {
		*p &= (uint8_t)~(~v & mask & 0x0F);  /* flags are cleared by writing 0 */
		return;
	}
	uint8_t old = *p, nv = merge(old, v, mask);
	int open = s->wdt.window && s->t_end <= s->wdt.window_end;
	uint8_t keep = WDTCR_WDE | 7 | WDTCR_WDP3;
	uint8_t res = (uint8_t)(nv & WDTCR_WDIE);
	if (open) {
		res |= nv & keep;
		s->wdt.window = 0;
	} else {
		res |= (old & keep) | (nv & WDTCR_WDE);
	}
	res |= old & WDTCR_WDIF;
	if (v & mask & WDTCR_WDIF)
		res &= (uint8_t)~WDTCR_WDIF;
	if ((nv & (WDTCR_WDCE | WDTCR_WDE)) == (WDTCR_WDCE | WDTCR_WDE) && (mask & WDTCR_WDCE)) {
		s->wdt.window = 1;
		s->wdt.window_end = s->t_end + 4;
	}
	int ran = wdt_runs(s);
	*p = res;
	if (!ran)
		s->wdt.count = 0;
	unsigned wdp = wdt_wdp(s);
	if (wdp > 9)
		fail(s, "WDTCR = 0x%02x selects the reserved watchdog prescaler %u", res, wdp);
}

static void wdt_reset(struct sim *s)
{
	memset(&s->wdt, 0, sizeof s->wdt);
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
};
enum { P_GPIO = 1, P_EXTINT, P_TIMER0, P_WDT };

static const uint8_t reg_owner[SIM_REG__COUNT] = {
	[SIM_PINB] = P_GPIO, [SIM_DDRB] = P_GPIO, [SIM_PORTB] = P_GPIO, [SIM_MCUCR] = P_GPIO,
	[SIM_TCCR0A] = P_TIMER0, [SIM_TCCR0B] = P_TIMER0, [SIM_TCNT0] = P_TIMER0,
	[SIM_OCR0A] = P_TIMER0, [SIM_OCR0B] = P_TIMER0, [SIM_TIMSK] = P_TIMER0,
	[SIM_TIFR] = P_TIMER0, [SIM_GTCCR] = P_TIMER0,
	[SIM_GIMSK] = P_EXTINT, [SIM_GIFR] = P_EXTINT, [SIM_PCMSK] = P_EXTINT,
	[SIM_WDTCR] = P_WDT, [SIM_MCUSR] = P_WDT,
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
	uint32_t pc = 2 * s->ipc;
	for (uint32_t k = 0; k < s->nregions; k++) {
		const struct region *r = &s->regions[k];
		if (pc < r->pc_lo || pc >= r->pc_hi)
			continue;
		uint32_t lo = r->lo;
		if (r->tail) {
			uint32_t len = 0;
			for (uint32_t i = r->len_bytes; i-- > 0;)
				len = len << 8 | (r->len_addr + i < s->data_size ? s->data[r->len_addr + i] : 0);
			lo = r->elem0 + len * r->esize;
		}
		if (addr >= lo && addr < r->hi)
			error_plain("at 0x%04" PRIx32 " (cycle %" PRIu64 "): store to 0x%04" PRIx32
				    " hits region '%s' [0x%04" PRIx32 ", 0x%04" PRIx32 ") at PC [0x%04"
				    PRIx32 ", 0x%04" PRIx32 ")", pc, s->cycles, addr, r->name, lo,
				    r->hi, r->pc_lo, r->pc_hi);
	}
}

static uint8_t data_read(struct sim *s, uint32_t addr)
{
	if (addr < 0x20)
		return s->data[addr];
	if (addr < s->dev.io_end)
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
	} else if (addr < s->dev.io_end) {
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
	uint16_t sp = (uint16_t)((get_sp(s) + 1u) & SP_MASK);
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
	switch (v) {
	case SIM_V_INT0:
		if (!(reg(s, SIM_GIMSK) & GIMSK_INT0))
			return 0;
		if ((reg(s, SIM_MCUCR) & 3) == 0)
			return s->gpio.level[s->dev.int0_pin] != PIN_HIGH;
		return (reg(s, SIM_GIFR) & GIFR_INTF0) != 0;
	case SIM_V_PCINT0:
		return (reg(s, SIM_GIMSK) & GIMSK_PCIE) && (reg(s, SIM_GIFR) & GIFR_PCIF);
	case SIM_V_TIMER0_OVF:
		return (reg(s, SIM_TIMSK) & TIMSK_TOIE0) && (reg(s, SIM_TIFR) & TIFR_TOV0);
	case SIM_V_TIMER0_COMPA:
		return (reg(s, SIM_TIMSK) & TIMSK_OCIE0A) && (reg(s, SIM_TIFR) & TIFR_OCF0A);
	case SIM_V_TIMER0_COMPB:
		return (reg(s, SIM_TIMSK) & TIMSK_OCIE0B) && (reg(s, SIM_TIFR) & TIFR_OCF0B);
	default:
		return (reg(s, SIM_WDTCR) & WDTCR_WDIE) && (reg(s, SIM_WDTCR) & WDTCR_WDIF);
	}
}

/* The pending enabled interrupt with the lowest vector number, or -1. */
static int irq_next(const struct sim *s)
{
	int best = -1;
	for (int v = 0; v < SIM_VEC__COUNT; v++)
		if (irq_pending(s, v) && (best < 0 || s->dev.vec[v] < s->dev.vec[best]))
			best = v;
	return best;
}

static void irq_enter(struct sim *s, int v)
{
	uint32_t ret = s->pc;
	s->ipc = ret;
	s->t_end = s->now + 4;
	push_pc(s, ret);
	s->data[SREG_ADDR] &= (uint8_t)~(1u << FI);
	switch (v) {
	case SIM_V_INT0:
		if (reg(s, SIM_MCUCR) & 3)
			*regp(s, SIM_GIFR) &= (uint8_t)~GIFR_INTF0;
		break;
	case SIM_V_PCINT0:
		*regp(s, SIM_GIFR) &= (uint8_t)~GIFR_PCIF;
		break;
	case SIM_V_TIMER0_OVF:
		*regp(s, SIM_TIFR) &= (uint8_t)~TIFR_TOV0;
		break;
	case SIM_V_TIMER0_COMPA:
		*regp(s, SIM_TIFR) &= (uint8_t)~TIFR_OCF0A;
		break;
	case SIM_V_TIMER0_COMPB:
		*regp(s, SIM_TIFR) &= (uint8_t)~TIFR_OCF0B;
		break;
	default:
		*regp(s, SIM_WDTCR) &= (uint8_t)~WDTCR_WDIF;
		if (wdt_wde(s))
			*regp(s, SIM_WDTCR) &= (uint8_t)~WDTCR_WDIE;
		break;
	}
	s->pc = s->dev.vec[v] & s->pcmask;
	if (s->prof_on && prof_push(s, UINT32_MAX)) {
		struct prof_frame *f = &s->pstk[s->npstk - 1];
		f->isr = 1;
		f->istart = s->waking ? s->wake_mark : s->cycles;
	}
	s->waking = 0;
	trace_event(s, s->now, "interrupt %s (vector %u) from 0x%04" PRIx32, sim_vec_names[v],
		    s->dev.vec[v], 2 * ret);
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
		if (top->isr && top->entry == UINT32_MAX) {   /* the vector's jump just ran */
			top->entry = s->pc;
			top->start = s->cycles;
			top->isr0 = s->isr_total;
		}
	}
	if (i->op == AVR_RCALL || i->op == AVR_ICALL) {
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
		while (n > 0xFFFFFFFFu) {
			t0_step(s, 0xFFFFFFFFu);
			n -= 0xFFFFFFFFu;
		}
		t0_step(s, (uint32_t)n);
	}
	if (s->state != ST_RESET)
		wdt_step(s, n);
	s->now += n;
}

static void apply_events(struct sim *s, uint64_t upto)
{
	while (s->nextev < s->nev && s->ev[s->nextev].t <= upto) {
		const struct ev *e = &s->ev[s->nextev++];
		static const char *const lv[3] = {"low", "high", "z"};
		if (e->mem) {  /* as stores would write them, by no instruction */
			for (uint32_t k = 0; k < e->n; k++) {
				if (e->addr + k >= s->dev.io_end)
					s->data[e->addr + k] = e->val[k];
				else
					data_write(s, e->addr + k, e->val[k]);
			}
			trace_event(s, e->t, "mem 0x%04x: %u byte%s (script)", e->addr, e->n,
				    e->n == 1 ? "" : "s");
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
	uint8_t mcusr = (uint8_t)(reg(s, SIM_MCUSR) | MCUSR_WDRF);
	memset(s->data + s->dev.io_base, 0, (size_t)(s->dev.io_end - s->dev.io_base));
	*regp(s, SIM_MCUSR) = mcusr;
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

/* Asleep or in reset: time runs to the next thing that can happen. */
static void wait_step(struct sim *s)
{
	uint64_t next = s->until;
	if (s->nextev < s->nev && s->ev[s->nextev].t < next)
		next = s->ev[s->nextev].t;
	if (s->state == ST_RESET) {
		if (s->now + s->reset_left < next)
			next = s->now + s->reset_left;
	} else {
		uint64_t t = clkio_runs(s) ? t0_next(s) : 0;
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
	} else {
		s->asleep += d;
		advance(s, d);
	}
}

static const char *const sleep_names[3] = {"idle", "ADC noise reduction", "power-down"};

static void wake(struct sim *s, int v)
{
	trace_event(s, s->now, "wake from %s (%s)", sleep_names[s->sleep_mode], sim_vec_names[v]);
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

static void exec(struct sim *s)
{
	uint32_t pc = s->pc;
	const struct avr_insn *i = &s->dec[pc];
	uint8_t *r = s->data;
	s->ipc = pc;
	if (i->op == AVR_BREAK) {
		s->stop = SIM_STOP_BREAK;
		s->stop_pc = pc;
		trace_event(s, s->now, "break at 0x%04" PRIx32, 2 * pc);
		return;
	}
	if (ops[i->op].flags & (F_NOT25 | F_NOSIM)) {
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
		if (reg(s, SIM_MCUCR) & MCUCR_SE) {
			unsigned sm = (reg(s, SIM_MCUCR) >> 3) & 3;
			if (sm == 3)
				fail(s, "sleep with MCUCR.SM = 3, a reserved sleep mode");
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
	if (s->state == ST_RESET) {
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
	for (uint32_t u = 0; u < s->nuart; u++)
		uart_advance(s, &s->uart[u], s->now + 1);
}

enum sim_stop sim_run(struct sim *s)
{
	while (s->stop == SIM_RUNNING) {
		if (s->now >= s->until) {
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
	*regp(s, SIM_MCUSR) = MCUSR_PORF;
	set_sp(s, s->ramend);
	s->pc = s->ipc = 0;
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
	assert(dev->npins <= SIM_MAX_PINS && dev->io_end == 0x60 && dev->io_base == 0x20);
	s->ramend = (uint32_t)dev->sram_start + dev->sram_size - 1;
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
	s->until = dev->clock_hz;  /* 1 s */
	for (int r = 0; r < SIM_REG__COUNT; r++) {
		uint16_t addr = dev->reg[r];
		assert(addr >= 0x20 && addr < 0x60);
		s->io_owner[addr - 0x20] = reg_owner[r];
		s->io_name[addr - 0x20] = sim_reg_names[r];
	}
	for (uint32_t u = 0; u < dev->nunmodelled; u++) {
		uint16_t addr = dev->unmodelled_addr[u];
		if (addr >= 0x20 && addr < 0x60 && !s->io_owner[addr - 0x20]) {
			/* The general purpose I/O registers are bytes with no function:
			 * storing is all they do, so they are modelled (docs/sim.md §8). */
			if (strncmp(s->dev.unmodelled_name[u], "GPIOR", 5) != 0)
				s->unmodelled_at[addr - 0x20] = (uint8_t)(u + 1);
			s->io_name[addr - 0x20] = s->dev.unmodelled_name[u];
		}
	}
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

/* ---- text files ------------------------------------------------------------------------ */

struct line {
	const char *text;         /* the file's text */
	uint32_t file, pos, end;  /* the line is [pos, end) */
};

static span sp_of(const struct line *l, uint32_t a, uint32_t b)
{
	return (span){l->file, a, b};
}

/* The next whitespace-separated token of the line, before any '#'
 * (comments) when hash is set; a quoted string is one token. Returns 0 at
 * the end. */
static int token(struct line *l, int hash, uint32_t *a, uint32_t *b)
{
	const char *t = l->text;
	while (l->pos < l->end && (t[l->pos] == ' ' || t[l->pos] == '\t' || t[l->pos] == '\r'))
		l->pos++;
	if (l->pos >= l->end || (hash && t[l->pos] == '#'))
		return 0;
	*a = l->pos;
	if (t[l->pos] == '"') {
		l->pos++;
		while (l->pos < l->end && t[l->pos] != '"') {
			if (t[l->pos] == '\\' && l->pos + 1 < l->end)
				l->pos++;
			l->pos++;
		}
		if (l->pos < l->end)
			l->pos++;
	} else {
		while (l->pos < l->end && t[l->pos] != ' ' && t[l->pos] != '\t' && t[l->pos] != '\r')
			l->pos++;
	}
	*b = l->pos;
	return 1;
}

static int tok_is(const struct line *l, uint32_t a, uint32_t b, const char *w)
{
	size_t n = strlen(w);
	return b - a == n && memcmp(l->text + a, w, n) == 0;
}

static int parse_num(const char *t, uint32_t a, uint32_t b, uint64_t *out)
{
	uint64_t v = 0;
	int base = 10;
	if (b - a > 2 && t[a] == '0' && (t[a + 1] == 'x' || t[a + 1] == 'X')) {
		base = 16;
		a += 2;
	}
	if (a >= b)
		return -1;
	for (uint32_t k = a; k < b; k++) {
		int c = (unsigned char)t[k], dv;
		if (c >= '0' && c <= '9')
			dv = c - '0';
		else if (base == 16 && c >= 'a' && c <= 'f')
			dv = c - 'a' + 10;
		else if (base == 16 && c >= 'A' && c <= 'F')
			dv = c - 'A' + 10;
		else
			return -1;
		if (v > (UINT64_MAX - (uint64_t)dv) / (uint64_t)base)
			return -1;
		v = v * (uint64_t)base + (uint64_t)dv;
	}
	*out = v;
	return 0;
}

/* N[.F]unit -> cycles (§7). */
static int parse_time(const struct sim *s, const char *t, uint32_t a, uint32_t b, uint64_t *out)
{
	static const struct { const char *u; uint64_t ps; } units[] = {
		{"ns", 1000ull}, {"us", 1000000ull}, {"ms", 1000000000ull}, {"s", 1000000000000ull},
		{"cycles", 0},
	};
	uint32_t p = a;
	while (p < b && t[p] >= '0' && t[p] <= '9')
		p++;
	if (p == a)
		return -1;
	uint64_t ip = 0, frac = 0, scale = 1;
	if (parse_num(t, a, p, &ip) != 0)
		return -1;
	if (p < b && t[p] == '.') {
		uint32_t f = ++p;
		while (p < b && t[p] >= '0' && t[p] <= '9')
			p++;
		if (p == f || p - f > 12 || parse_num(t, f, p, &frac) != 0)
			return -1;
		for (uint32_t k = f; k < p; k++)
			scale *= 10;
	}
	for (size_t u = 0; u < sizeof units / sizeof units[0]; u++) {
		if (b - p != strlen(units[u].u) || memcmp(t + p, units[u].u, b - p) != 0)
			continue;
		if (!units[u].ps) {
			if (scale != 1)
				return -1;
			*out = ip;
			return 0;
		}
		/* picoseconds, then cycles */
		uint64_t ps_hi = ip, ps_frac = muldiv(frac, units[u].ps, scale);
		if (ps_hi > UINT64_MAX / units[u].ps)
			return -1;
		uint64_t ps = ps_hi * units[u].ps + ps_frac;
		*out = muldiv(ps, s->dev.clock_hz, 1000000000000ull);
		return 0;
	}
	return -1;
}

int sim_parse_time(const struct sim *s, const char *text, uint64_t *cycles)
{
	return parse_time(s, text, 0, (uint32_t)strlen(text), cycles);
}

/* Iterates over the lines of a source-map file. */
static int next_line(const struct source_file *f, uint32_t file, uint32_t *pos, struct line *l)
{
	if (*pos >= f->len)
		return 0;
	uint32_t e = *pos;
	while (e < f->len && f->text[e] != '\n')
		e++;
	*l = (struct line){f->text, file, *pos, e};
	*pos = e + 1;
	return 1;
}

/* ---- Intel HEX (§9) ---------------------------------------------------------------------- */

static int hexval(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
	     : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

int sim_load_hex(struct sim *s, uint32_t file)
{
	const struct source_file *f = diag_file(file);
	int before = diag_error_count(), eof = 0;
	uint32_t pos = 0, base = 0, lo = UINT32_MAX, hi = 0;
	struct line l;
	uint8_t *img = arena_alloc(s->a, s->dev.flash_size);
	uint8_t *seen = arena_alloc(s->a, s->dev.flash_size);
	while (!eof && next_line(f, file, &pos, &l)) {
		uint32_t e = l.end;
		while (e > l.pos && (l.text[e - 1] == '\r' || l.text[e - 1] == ' '))
			e--;
		if (e == l.pos)
			continue;
		span sp = sp_of(&l, l.pos, e);
		if (l.text[l.pos] != ':' || (e - l.pos) % 2 != 1 || e - l.pos < 11) {
			error_at(sp, "not an Intel HEX record");
			continue;
		}
		uint8_t rec[262];
		uint32_t n = (e - l.pos - 1) / 2, sum = 0;
		int bad = n > sizeof rec;
		for (uint32_t k = 0; k < n && !bad; k++) {
			int h = hexval(l.text[l.pos + 1 + 2 * k]), g = hexval(l.text[l.pos + 2 + 2 * k]);
			if (h < 0 || g < 0)
				bad = 1;
			else
				rec[k] = (uint8_t)(h * 16 + g);
		}
		if (bad || rec[0] + 5u != n) {
			error_at(sp, "not an Intel HEX record");
			continue;
		}
		for (uint32_t k = 0; k < n; k++)
			sum += rec[k];
		if (sum & 0xFF) {
			error_at(sp, "bad checksum 0x%02x (the record's bytes must sum to 0)", rec[n - 1]);
			continue;
		}
		uint32_t addr = (uint32_t)(rec[1] << 8 | rec[2]), len = rec[0];
		switch (rec[3]) {
		case 0x00:
			for (uint32_t k = 0; k < len; k++) {
				uint32_t at = base + addr + k;
				if (at >= s->dev.flash_size) {
					error_at(sp, "data at 0x%04" PRIx32 " is beyond the %" PRIu32
						 "-byte flash of the %s", at, s->dev.flash_size, s->dev.name);
					break;
				}
				img[at] = rec[4 + k];
				seen[at] = 1;
				if (at < lo)
					lo = at;
				if (at + 1 > hi)
					hi = at + 1;
			}
			break;
		case 0x01:
			eof = 1;
			break;
		case 0x02:
			base = (uint32_t)(rec[4] << 8 | rec[5]) << 4;
			break;
		case 0x04:
			base = (uint32_t)(rec[4] << 8 | rec[5]) << 16;
			break;
		case 0x03: case 0x05:
			break;
		default:
			error_at(sp, "unknown Intel HEX record type 0x%02x", rec[3]);
			break;
		}
	}
	if (!eof && diag_error_count() == before)
		error_at((span){file, f->len, f->len}, "no end-of-file record");
	if (diag_error_count() != before)
		return diag_error_count() - before;
	for (uint32_t b = 0; b < s->dev.flash_size; b += 2) {
		if (!seen[b] && !seen[b + 1])
			continue;
		uint16_t w = s->flash[b / 2];
		if (seen[b])
			w = (uint16_t)((w & 0xFF00) | img[b]);
		if (seen[b + 1])
			w = (uint16_t)((w & 0x00FF) | (img[b + 1] << 8));
		s->flash[b / 2] = w;
		s->loaded[b] = seen[b];
		s->loaded[b + 1] = seen[b + 1];
	}
	if (hi > s->image_bytes)
		s->image_bytes = hi;
	if (lo != UINT32_MAX)
		predecode(s, lo / 2, (hi + 1) / 2 + 1);
	return 0;
}

/* ---- scripts (§9.1) ---------------------------------------------------------------------- */

static int pin_of(const struct sim *s, const struct line *l, uint32_t a, uint32_t b)
{
	for (int p = 0; p < s->dev.npins; p++)
		if (tok_is(l, a, b, s->dev.pin_names[p]))
			return p;
	return -1;
}

static int level_of(const struct line *l, uint32_t a, uint32_t b)
{
	return tok_is(l, a, b, "low") ? PIN_LOW : tok_is(l, a, b, "high") ? PIN_HIGH
	     : tok_is(l, a, b, "z") ? PIN_Z : -1;
}

/* A quoted string with escapes into bytes; returns the length, or -1. */
static int unquote(struct sim *s, const struct line *l, uint32_t a, uint32_t b, uint8_t **out)
{
	const char *t = l->text;
	if (b - a < 2 || t[a] != '"' || t[b - 1] != '"')
		return -1;
	uint8_t *buf = arena_alloc(s->a, b - a);
	int n = 0;
	for (uint32_t k = a + 1; k < b - 1; k++) {
		int c = (unsigned char)t[k];
		if (c == '\\') {
			if (++k >= b - 1)
				return -1;
			c = t[k];
			if (c == 'n')
				c = '\n';
			else if (c == 'r')
				c = '\r';
			else if (c == 't')
				c = '\t';
			else if (c == 'x') {
				if (k + 2 >= b || hexval(t[k + 1]) < 0 || hexval(t[k + 2]) < 0)
					return -1;
				c = hexval(t[k + 1]) * 16 + hexval(t[k + 2]);
				k += 2;
			} else if (c != '\\' && c != '"') {
				return -1;
			}
		}
		buf[n++] = (uint8_t)c;
	}
	*out = buf;
	return n;
}

static struct expect *new_expect(struct sim *s, span sp, int kind)
{
	if (s->nex == SIM_MAX_EXPECTS) {
		error_at(sp, "too many expectations (SIM_MAX_EXPECTS = %d)", SIM_MAX_EXPECTS);
		return NULL;
	}
	if (!s->ex)
		s->ex = arena_alloc(s->a, SIM_MAX_EXPECTS * sizeof *s->ex);
	struct expect *x = &s->ex[s->nex++];
	memset(x, 0, sizeof *x);
	x->sp = sp;
	x->kind = (uint8_t)kind;
	return x;
}

/* Parses the rest of an `expect` line. Returns 0 or -1 (error reported). */
static int parse_expect(struct sim *s, struct line *l, span stmt)
{
	uint32_t a, b;
	uint64_t v;
	const char *t = l->text;
	if (!token(l, 1, &a, &b)) {
		error_at(stmt, "expect what? (a pin, uart, mem, cycles, stop or resets)");
		return -1;
	}
	struct expect *x;
	int p = pin_of(s, l, a, b);
	if (p >= 0) {
		uint32_t pa = a, pb = b;
		if (!token(l, 1, &a, &b)) {
			error_at(sp_of(l, pa, pb), "expect %.*s: toggles, high, low or z", (int)(pb - pa),
				 t + pa);
			return -1;
		}
		if (tok_is(l, a, b, "toggles")) {
			uint32_t c, e;
			if (!token(l, 1, &c, &e)) {
				error_at(sp_of(l, a, b), "toggles: a count or 'at' and times");
				return -1;
			}
			if (tok_is(l, c, e, "at")) {
				if (!(x = new_expect(s, stmt, X_TOGGLES_AT)))
					return -1;
				x->pin = (uint8_t)p;
				x->times = arena_alloc(s->a, (l->end - l->pos + 1) * sizeof *x->times);
				while (token(l, 1, &c, &e)) {
					if (parse_time(s, t, c, e, &x->times[x->ntimes]) != 0) {
						error_at(sp_of(l, c, e), "not a time: '%.*s'", (int)(e - c), t + c);
						return -1;
					}
					x->ntimes++;
				}
				if (!x->ntimes) {
					error_at(sp_of(l, a, b), "toggles at: at least one time");
					return -1;
				}
				return 0;
			}
			if (parse_num(t, c, e, &v) != 0) {
				error_at(sp_of(l, c, e), "not a count: '%.*s'", (int)(e - c), t + c);
				return -1;
			}
			if (!(x = new_expect(s, stmt, X_TOGGLES)))
				return -1;
			x->pin = (uint8_t)p;
			x->n = v;
		} else {
			int lv = level_of(l, a, b);
			uint32_t c, e;
			if (lv < 0) {
				error_at(sp_of(l, a, b), "expect a pin to toggle or to be high, low or z");
				return -1;
			}
			if (!token(l, 1, &c, &e) || !tok_is(l, c, e, "at") || !token(l, 1, &c, &e) ||
			    parse_time(s, t, c, e, &v) != 0) {
				error_at(stmt, "expect %.*s %.*s at TIME", (int)(pb - pa), t + pa,
					 (int)(b - a), t + a);
				return -1;
			}
			if (!(x = new_expect(s, stmt, X_LEVEL)))
				return -1;
			x->pin = (uint8_t)p;
			x->level = (uint8_t)lv;
			x->n = v;
		}
	} else if (tok_is(l, a, b, "uart")) {
		uint32_t c, e;
		if (!token(l, 1, &c, &e) || (p = pin_of(s, l, c, e)) < 0) {
			error_at(stmt, "expect uart PIN \"TEXT\"");
			return -1;
		}
		uint32_t u = 0;
		while (u < s->nuart && s->uart[u].pin != p)
			u++;
		if (u == s->nuart) {
			error_at(sp_of(l, c, e), "no uart is declared on %.*s", (int)(e - c), t + c);
			return -1;
		}
		uint8_t *bytes;
		int n;
		if (!token(l, 1, &c, &e) || (n = unquote(s, l, c, e, &bytes)) < 0) {
			error_at(stmt, "expect uart PIN \"TEXT\": a quoted string (escapes \\n \\r \\t "
				 "\\\\ \\\" \\xNN)");
			return -1;
		}
		if (!(x = new_expect(s, stmt, X_UART)))
			return -1;
		x->pin = (uint8_t)p;
		x->bytes = bytes;
		x->nbytes = (uint32_t)n;
	} else if (tok_is(l, a, b, "mem")) {
		uint32_t c, e;
		if (!token(l, 1, &c, &e) || parse_num(t, c, e, &v) != 0 || v > s->ramend) {
			error_at(stmt, "expect mem ADDR VALUE...: ADDR a data address up to 0x%04" PRIx32,
				 s->ramend);
			return -1;
		}
		if (!(x = new_expect(s, stmt, X_MEM)))
			return -1;
		x->addr = (uint16_t)v;
		x->bytes = arena_alloc(s->a, l->end - l->pos + 1);
		while (token(l, 1, &c, &e)) {
			if (parse_num(t, c, e, &v) != 0 || v > 255 || x->addr + x->nbytes > s->ramend) {
				error_at(sp_of(l, c, e), "not a byte at a data address: '%.*s'",
					 (int)(e - c), t + c);
				return -1;
			}
			x->bytes[x->nbytes++] = (uint8_t)v;
		}
		if (!x->nbytes) {
			error_at(stmt, "expect mem ADDR VALUE...: at least one value");
			return -1;
		}
	} else if (tok_is(l, a, b, "cycles") || tok_is(l, a, b, "resets")) {
		int cyc = tok_is(l, a, b, "cycles");
		uint32_t c, e;
		if (!token(l, 1, &c, &e) || parse_num(t, c, e, &v) != 0) {
			error_at(stmt, "expect %s N", cyc ? "cycles" : "resets");
			return -1;
		}
		if (!(x = new_expect(s, stmt, cyc ? X_CYCLES : X_RESETS)))
			return -1;
		x->n = v;
	} else if (tok_is(l, a, b, "stop")) {
		static const char *const why[] = {"until", "break", "error", "sleep"};
		uint32_t c, e;
		int w = -1;
		if (token(l, 1, &c, &e))
			for (int k = 0; k < 4; k++)
				if (tok_is(l, c, e, why[k]))
					w = k;
		if (w < 0) {
			error_at(stmt, "expect stop break, until, sleep or error");
			return -1;
		}
		if (!(x = new_expect(s, stmt, X_STOP)))
			return -1;
		x->n = (uint64_t)w;
	} else {
		error_at(sp_of(l, a, b), "expect what? '%.*s' is not a pin, uart, mem, cycles, stop or "
			 "resets", (int)(b - a), t + a);
		return -1;
	}
	if (token(l, 1, &a, &b)) {
		error_at(sp_of(l, a, b), "unexpected '%.*s' at the end of the expectation",
			 (int)(b - a), t + a);
		return -1;
	}
	return 0;
}

static int ev_cmp(const void *pa, const void *pb)
{
	const struct ev *a = pa, *b = pb;
	if (a->t != b->t)
		return a->t < b->t ? -1 : 1;
	return a->order < b->order ? -1 : a->order > b->order;
}

int sim_load_script(struct sim *s, uint32_t file)
{
	const struct source_file *f = diag_file(file);
	int before = diag_error_count();
	uint32_t pos = 0;
	struct line l;
	if (!s->ev)
		s->ev = arena_alloc(s->a, SIM_MAX_EVENTS * sizeof *s->ev);
	while (next_line(f, file, &pos, &l)) {
		uint32_t a, b, c, e;
		uint64_t v;
		const char *t = l.text;
		if (!token(&l, 1, &a, &b))
			continue;
		struct line rest = l;
		uint32_t lend = b;
		while (token(&rest, 1, &c, &e))
			lend = e;
		span stmt = sp_of(&l, a, lend);  /* the statement without its comment */
		if (tok_is(&l, a, b, "until")) {
			if (!token(&l, 1, &c, &e) || parse_time(s, t, c, e, &v) != 0) {
				error_at(stmt, "until TIME (a number and ns, us, ms, s or cycles)");
				continue;
			}
			if (!s->until_set)
				s->until = v;
		} else if (tok_is(&l, a, b, "at")) {
			if (!token(&l, 1, &c, &e) || e - c < 2 || t[e - 1] != ':' ||
			    parse_time(s, t, c, e - 1, &v) != 0) {
				error_at(stmt, "at TIME: PIN high|low|z (the time ends with ':')");
				continue;
			}
			int p, lv;
			rest = l;
			if (token(&rest, 1, &c, &e) && tok_is(&rest, c, e, "mem")) {
				/* at TIME: mem ADDR VALUE...: bytes into data memory */
				struct ev m = {v, s->nev, 0, 0, stmt, 1, 0, 0, {0}};
				l = rest;
				uint64_t ad, x;
				if (!token(&l, 1, &c, &e) || parse_num(t, c, e, &ad) != 0 || ad > s->ramend) {
					error_at(stmt, "at TIME: mem ADDR VALUE... (ADDR up to RAMEND 0x%04x)",
						 (unsigned)s->ramend);
					continue;
				}
				int bad = 0;
				while (token(&l, 1, &c, &e)) {
					if (parse_num(t, c, e, &x) != 0 || x > 255 || m.n == 16 ||
					    ad + m.n > s->ramend) {
						bad = 1;
						break;
					}
					m.val[m.n++] = (uint8_t)x;
				}
				if (bad || !m.n) {
					error_at(stmt, "at TIME: mem ADDR VALUE... (1 to 16 bytes, each up to "
						 "255, within the data space)");
					continue;
				}
				m.addr = (uint16_t)ad;
				if (s->nev == SIM_MAX_EVENTS) {
					error_at(stmt, "too many 'at' statements (SIM_MAX_EVENTS = %d)",
						 SIM_MAX_EVENTS);
					continue;
				}
				s->ev[s->nev++] = m;
				continue;
			}
			if (!token(&l, 1, &c, &e) || (p = pin_of(s, &l, c, e)) < 0) {
				error_at(stmt, "at TIME: PIN high|low|z, with PIN a pin of the %s",
					 s->dev.name);
				continue;
			}
			if (!token(&l, 1, &c, &e) || (lv = level_of(&l, c, e)) < 0) {
				error_at(stmt, "at TIME: PIN high|low|z");
				continue;
			}
			if (s->nev == SIM_MAX_EVENTS) {
				error_at(stmt, "too many 'at' statements (SIM_MAX_EVENTS = %d)",
					 SIM_MAX_EVENTS);
				continue;
			}
			s->ev[s->nev] = (struct ev){v, s->nev, (uint8_t)p, (uint8_t)lv, stmt, 0, 0, 0, {0}};
			s->nev++;
		} else if (tok_is(&l, a, b, "uart")) {
			int p;
			if (!token(&l, 1, &c, &e) || (p = pin_of(s, &l, c, e)) < 0 ||
			    !token(&l, 1, &c, &e) || parse_num(t, c, e, &v) != 0 || v == 0 ||
			    v > s->dev.clock_hz) {
				error_at(stmt, "uart PIN BAUD (a baud rate up to the clock)");
				continue;
			}
			if (s->nuart == SIM_MAX_UARTS) {
				error_at(stmt, "too many uart decoders (SIM_MAX_UARTS = %d)", SIM_MAX_UARTS);
				continue;
			}
			int dup = 0;
			for (uint32_t u = 0; u < s->nuart; u++)
				dup |= s->uart[u].pin == p;
			if (dup) {
				error_at(stmt, "a uart is already declared on %s", s->dev.pin_names[p]);
				continue;
			}
			struct uart *u = &s->uart[s->nuart++];
			memset(u, 0, sizeof *u);
			u->pin = (uint8_t)p;
			u->baud = (uint32_t)v;
			u->level = s->gpio.level[p] == PIN_HIGH;
			u->bytes = arena_alloc(s->a, SIM_MAX_UART_BYTES);
		} else if (tok_is(&l, a, b, "print")) {
			uint64_t n = 1;
			if (!token(&l, 1, &c, &e) || !tok_is(&l, c, e, "mem") || !token(&l, 1, &c, &e) ||
			    parse_num(t, c, e, &v) != 0 || v > s->ramend ||
			    (token(&l, 1, &c, &e) && (parse_num(t, c, e, &n) != 0 || n == 0 ||
						      v + n > s->ramend + 1 || n > 256))) {
				error_at(stmt, "print mem ADDR [COUNT] (data addresses up to 0x%04" PRIx32
					 ", at most 256 bytes)", s->ramend);
				continue;
			}
			if (s->nprint == SIM_MAX_PRINTS) {
				error_at(stmt, "too many print statements (SIM_MAX_PRINTS = %d)",
					 SIM_MAX_PRINTS);
				continue;
			}
			s->print[s->nprint].addr = (uint16_t)v;
			s->print[s->nprint].count = (uint16_t)n;
			s->nprint++;
		} else if (tok_is(&l, a, b, "expect")) {
			if (parse_expect(s, &l, stmt) != 0)
				continue;
		} else {
			error_at(sp_of(&l, a, b), "unknown statement '%.*s' (until, at, uart, print, "
				 "expect)", (int)(b - a), t + a);
			continue;
		}
		if (token(&l, 1, &c, &e))
			error_at(sp_of(&l, c, e), "unexpected '%.*s' at the end of the statement",
				 (int)(e - c), t + c);
	}
	qsort(s->ev, s->nev, sizeof *s->ev, ev_cmp);
	return diag_error_count() - before;
}

void sim_set_until(struct sim *s, uint64_t cycles)
{
	s->until = cycles;
	s->until_set = 1;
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
	const struct source_file *f = diag_file(file);
	int before = diag_error_count(), version = 0;
	uint32_t pos = 0;
	struct line l;
	if (!s->regions)
		s->regions = arena_alloc(s->a, SIM_MAX_REGIONS * sizeof *s->regions);
	while (next_line(f, file, &pos, &l)) {
		uint32_t a, b, c, e;
		uint64_t v[4];
		const char *t = l.text;
		if (!token(&l, 1, &a, &b))
			continue;
		uint32_t lend = l.end;
		while (lend > a && (t[lend - 1] == '\r' || t[lend - 1] == ' '))
			lend--;
		span stmt = sp_of(&l, a, lend);
		if (tok_is(&l, a, b, "version")) {
			uint64_t n;
			if (version || !token(&l, 1, &c, &e) || parse_num(t, c, e, &n) != 0 || n != 1 ||
			    token(&l, 1, &c, &e)) {
				error_at(stmt, "a regions file starts with 'version 1', once");
				return diag_error_count() - before;
			}
			version = 1;
			continue;
		}
		if (!version) {
			error_at(stmt, "a regions file starts with 'version 1'");
			return diag_error_count() - before;
		}
		int tail = tok_is(&l, a, b, "tail");
		if (!tail && !tok_is(&l, a, b, "region")) {
			error_at(sp_of(&l, a, b), "unknown statement '%.*s' (version, region, tail)",
				 (int)(b - a), t + a);
			continue;
		}
		int ok = 1, nv = tail ? 7 : 4;
		uint64_t w[7];
		for (int k = 0; k < nv && ok; k++)
			ok = token(&l, 0, &c, &e) && parse_num(t, c, e, &w[k]) == 0;
		while (ok && l.pos < lend && (t[l.pos] == ' ' || t[l.pos] == '\t'))
			l.pos++;
		if (!ok || l.pos >= lend) {
			error_at(stmt, tail ? "tail PC_LO PC_HI LEN_ADDR LEN_BYTES ELEM0 ELEM_SIZE ADDR_HI NAME"
				 : "region PC_LO PC_HI ADDR_LO ADDR_HI NAME");
			continue;
		}
		v[0] = w[0];
		v[1] = w[1];
		v[2] = tail ? w[4] : w[2];
		v[3] = tail ? w[6] : w[3];
		if (v[0] >= v[1] || v[1] > s->dev.flash_size || v[2] >= v[3] || v[3] > s->data_size) {
			error_at(stmt, "a region's ranges [PC_LO, PC_HI) and [ADDR_LO, ADDR_HI) must be "
				 "non-empty, within the flash (0x%04" PRIx32 ") and the data space "
				 "(0x%04" PRIx32 ")", s->dev.flash_size, s->data_size);
			continue;
		}
		if (tail && (w[3] < 1 || w[3] > 2 || w[2] + w[3] > s->data_size || !w[5] || w[5] > 0xFFFF)) {
			error_at(stmt, "a tail's length is 1 or 2 bytes within the data space and its "
				 "elements have a size");
			continue;
		}
		if (s->nregions == SIM_MAX_REGIONS) {
			error_at(stmt, "too many regions (SIM_MAX_REGIONS = %d)", SIM_MAX_REGIONS);
			return diag_error_count() - before;
		}
		struct region *r = &s->regions[s->nregions++];
		r->pc_lo = (uint32_t)v[0];
		r->pc_hi = (uint32_t)v[1];
		r->lo = (uint32_t)v[2];
		r->hi = (uint32_t)v[3];
		r->tail = (uint8_t)tail;
		if (tail) {
			r->len_addr = (uint32_t)w[2];
			r->len_bytes = (uint8_t)w[3];
			r->elem0 = (uint32_t)w[4];
			r->esize = (uint32_t)w[5];
		}
		r->name = arena_strndup(s->a, t + l.pos, lend - l.pos);
	}
	if (!version && diag_error_count() == before)
		error_at((span){file, 0, 0}, "a regions file starts with 'version 1'");
	return diag_error_count() - before;
}

/* ---- after the run ------------------------------------------------------------------------ */

static void fmt_time(const struct sim *s, uint64_t cycles, char *buf, size_t n)
{
	uint64_t ns = muldiv(cycles, 1000000000ull, s->dev.clock_hz);
	if (ns >= 1000000000ull)
		snprintf(buf, n, "%" PRIu64 ".%03" PRIu64 " s", ns / 1000000000ull,
			 ns % 1000000000ull / 1000000ull);
	else if (ns >= 1000000ull)
		snprintf(buf, n, "%" PRIu64 ".%03" PRIu64 " ms", ns / 1000000ull, ns % 1000000ull / 1000ull);
	else
		snprintf(buf, n, "%" PRIu64 ".%03" PRIu64 " us", ns / 1000ull, ns % 1000ull);
}

static void put_string(FILE *out, const uint8_t *b, uint32_t n)
{
	fputc('"', out);
	for (uint32_t k = 0; k < n; k++) {
		int c = b[k];
		if (c == '\n')
			fputs("\\n", out);
		else if (c == '\r')
			fputs("\\r", out);
		else if (c == '\t')
			fputs("\\t", out);
		else if (c == '"' || c == '\\')
			fprintf(out, "\\%c", c);
		else if (c < 0x20 || c > 0x7E)
			fprintf(out, "\\x%02x", c);
		else
			fputc(c, out);
	}
	fputc('"', out);
}

/* The pin's logic toggles: their count, and their times into t[0..max). */
static uint64_t toggles(const struct sim *s, int pin, uint64_t *t, uint32_t max)
{
	uint64_t n = 0;
	int logic = 0;
	for (uint32_t k = 0; k < s->nch; k++) {
		if (s->ch[k].sig != pin)
			continue;
		int l = s->ch[k].v == PIN_HIGH;
		if (l != logic) {
			if (n < max)
				t[n] = s->ch[k].t;
			n++;
			logic = l;
		}
	}
	return n;
}

static int level_at(const struct sim *s, int sig, uint64_t t)
{
	int v = sig == SIG_SLEEP ? 0 : PIN_Z;
	for (uint32_t k = 0; k < s->nch && s->ch[k].t <= t; k++)
		if (s->ch[k].sig == sig)
			v = s->ch[k].v;
	return v;
}

static const char *const level_names[3] = {"low", "high", "z"};
static const char *const stop_names[] = {"until", "break", "error", "sleep"};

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
	int failed = 0;
	for (uint32_t k = 0; k < s->nex; k++) {
		const struct expect *x = &s->ex[k];
		const char *pin = s->dev.pin_names[x->pin];
		int before = diag_error_count();
		switch (x->kind) {
		case X_TOGGLES: {
			uint64_t n = toggles(s, x->pin, NULL, 0);
			if (n != x->n)
				error_at(x->sp, "expectation failed: %s toggled %" PRIu64 " times", pin, n);
			break;
		}
		case X_TOGGLES_AT: {
			uint64_t got[16];
			uint64_t n = toggles(s, x->pin, got, 16);
			int ok = n == x->ntimes;
			for (uint32_t j = 0; ok && j < x->ntimes; j++)
				ok = j >= 16 || got[j] == x->times[j];
			if (!ok) {
				char list[256];
				size_t m = 0;
				list[0] = '\0';
				for (uint64_t j = 0; j < n && j < 16 && m < sizeof list; j++)
					m += (size_t)snprintf(list + m, sizeof list - m, " %" PRIu64, got[j]);
				error_at(x->sp, "expectation failed: %s toggled %" PRIu64 " times, at cycles%s%s",
					 pin, n, n ? list : " (none)", n > 16 ? " ..." : "");
			}
			break;
		}
		case X_LEVEL: {
			int v = level_at(s, x->pin, x->n);
			if (v != x->level)
				error_at(x->sp, "expectation failed: %s is %s at cycle %" PRIu64, pin,
					 level_names[v], x->n);
			break;
		}
		case X_UART: {
			const struct uart *u = s->uart;
			while (u->pin != x->pin)
				u++;
			if (u->n != x->nbytes || memcmp(u->bytes, x->bytes, u->n) != 0)
				error_at(x->sp, "expectation failed: uart %s decoded %" PRIu32 " bytes", pin,
					 u->n);
			break;
		}
		case X_MEM:
			for (uint32_t j = 0; j < x->nbytes; j++)
				if (s->data[x->addr + j] != x->bytes[j]) {
					error_at(x->sp, "expectation failed: mem 0x%04x is 0x%02x",
						 (unsigned)(x->addr + j), s->data[x->addr + j]);
					break;
				}
			break;
		case X_CYCLES:
			if (s->cycles != x->n)
				error_at(x->sp, "expectation failed: %" PRIu64 " cycles executed", s->cycles);
			break;
		case X_RESETS:
			if (s->nresets != x->n)
				error_at(x->sp, "expectation failed: %" PRIu32 " resets", s->nresets);
			break;
		default: /* X_STOP */
			if ((uint64_t)stop_kind(s) != x->n)
				error_at(x->sp, "expectation failed: the run stopped by %s",
					 stop_names[stop_kind(s)]);
			break;
		}
		failed += diag_error_count() != before;
	}
	s->failed = failed;
	return failed;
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
	fputc('\n', out);
	uint32_t top = s->stack_top ? s->stack_top : s->ramend - s->dev.reserved;
	if (s->min_sp == 0xFFFF || s->min_sp >= top)
		fprintf(out, "stack     0 bytes\n");
	else
		fprintf(out, "stack     %" PRIu32 " bytes (lowest SP 0x%04x)\n", top - s->min_sp,
			s->min_sp);
	for (uint32_t u = 0; u < s->nuart; u++) {
		const struct uart *d = &s->uart[u];
		fprintf(out, "uart %-4s ", s->dev.pin_names[d->pin]);
		put_string(out, d->bytes, d->n);
		fprintf(out, " (%" PRIu32 " byte%s at %" PRIu32 " baud", d->n, d->n == 1 ? "" : "s",
			d->baud);
		if (d->framing)
			fprintf(out, ", %" PRIu32 " framing error%s", d->framing,
				d->framing == 1 ? "" : "s");
		fprintf(out, ")\n");
	}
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
	for (uint32_t k = 0; k < s->nprint; k++) {
		fprintf(out, "mem       0x%04x:", s->print[k].addr);
		for (unsigned j = 0; j < s->print[k].count; j++)
			fprintf(out, " %02x", s->data[s->print[k].addr + j]);
		fputc('\n', out);
	}
	if (s->prof_on)
		prof_report(s, out);
	if (s->nex && !s->failed)
		fprintf(out, "expect    %" PRIu32 " met\n", s->nex);
	else if (s->nex)
		fprintf(out, "expect    %" PRIu32 " met, %d failed\n", s->nex - (uint32_t)s->failed,
			s->failed);
}

void sim_write_vcd(struct sim *s, FILE *out)
{
	static const char *const units[] = {"s", "ms", "us", "ns", "ps", "fs"};
	uint64_t fs = 1000000000000000ull, period = 0, unit = 1;
	int exact = fs % s->dev.clock_hz == 0;
	if (exact)
		period = fs / s->dev.clock_hz;
	/* the largest 10^k fs (k <= 15) dividing the period */
	if (exact)
		for (uint64_t u = fs; u >= 1; u /= 10)
			if (period % u == 0) {
				unit = u;
				break;
			}
	/* unit = m * 1000^e fs, m in {1, 10, 100} */
	int e = 0;
	uint64_t m = unit;
	while (m >= 1000) {
		m /= 1000;
		e++;
	}
	fprintf(out, "$version mote sim $end\n");
	fprintf(out, "$comment %s at %" PRIu64 " Hz; times are cycles x %" PRIu64 " $end\n",
		s->dev.name, s->dev.clock_hz, exact ? period / unit : 0);
	fprintf(out, "$timescale %" PRIu64 " %s $end\n", m, units[5 - e]);
	fprintf(out, "$scope module %s $end\n", s->dev.name);
	for (int p = 0; p < s->dev.npins; p++)
		fprintf(out, "$var wire 1 %c %s $end\n", '!' + p, s->dev.pin_names[p]);
	fprintf(out, "$var wire 1 %c sleep $end\n", '!' + s->dev.npins);
	fprintf(out, "$upscope $end\n$enddefinitions $end\n");
	static const char vch[3] = {'0', '1', 'z'};
	uint32_t k0 = 0;
	int init[NSIGS];
	for (int g = 0; g < NSIGS; g++)
		init[g] = g == SIG_SLEEP ? 0 : PIN_Z;
	while (k0 < s->nch && s->ch[k0].t == 0) {
		init[s->ch[k0].sig] = s->ch[k0].v;
		k0++;
	}
	fprintf(out, "#0\n$dumpvars\n");
	for (int p = 0; p < s->dev.npins; p++)
		fprintf(out, "%c%c\n", vch[init[p]], '!' + p);
	fprintf(out, "%c%c\n$end\n", vch[init[SIG_SLEEP]], '!' + s->dev.npins);
	uint64_t last = 0;
	int cur[NSIGS];
	memcpy(cur, init, sizeof cur);
	for (uint32_t j = k0; j < s->nch; j++) {
		const struct change *c = &s->ch[j];
		if (cur[c->sig] == c->v)
			continue;
		cur[c->sig] = c->v;
		uint64_t t = exact ? c->t * (period / unit)
			   : muldiv(c->t, fs, s->dev.clock_hz);
		if (t != last) {
			fprintf(out, "#%" PRIu64 "\n", t);
			last = t;
		}
		fprintf(out, "%c%c\n", vch[c->v], '!' + (c->sig == SIG_SLEEP ? s->dev.npins : c->sig));
	}
	uint64_t tend = exact ? s->now * (period / unit) : muldiv(s->now, fs, s->dev.clock_hz);
	if (tend > last)
		fprintf(out, "#%" PRIu64 "\n", tend);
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
enum sim_stop sim_stopped(const struct sim *s) { return s->stop; }
