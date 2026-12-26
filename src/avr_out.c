/* Layout, encoding and output of an AVR image (docs/avr.md §2, §8, §9,
 * §11): branch relaxation per part, addresses for the parts and the flash
 * data, symbol resolution, encoding with every word checked against the
 * simulator's decoder, the records (blocks, loops, calls), the write
 * hook's side table, and the Intel HEX, listing, side-table and size
 * writers. */

#include "avr_impl.h"
#include "diag.h"
#include "stack.h"

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* ---- relaxation ------------------------------------------------------------- */

static uint32_t mi_words(const struct avr_mi *m)
{
	switch (m->kind) {
	case MI_OP:
		return m->op == AVR_LDS || m->op == AVR_STS ? 2 : 1;
	case MI_BR:
		return m->words ? m->words : 1;
	case MI_RJMP: case MI_RCALL:
		return m->lng ? 2 : 1;
	case MI_LDI_SYM:
		return 1;
	default:
		return 0;
	}
}

/* A skip over an rjmp over one one-word instruction, `sbrc r, b ; rjmp
 * 1f ; ori r24, 16 ; 1:`, is the opposite skip over that instruction,
 * `sbrs r, b ; ori r24, 16` (docs/avr.md §6.1). */
static void skip_over_one(struct avr_fn *fn)
{
	for (uint32_t i = 0; i + 3 < fn->nmi; i++) {
		struct avr_mi *s = &fn->mi[i], *j = &fn->mi[i + 1];
		if (s->kind != MI_OP || (s->op != AVR_SBIC && s->op != AVR_SBIS && s->op != AVR_SBRC &&
					 s->op != AVR_SBRS) ||
		    j->kind != MI_RJMP || j->sym)
			continue;
		uint32_t k = i + 2, ops = 0, one = 0;
		for (; k < fn->nmi && !(fn->mi[k].kind == MI_LABEL && fn->mi[k].target == j->target); k++) {
			const struct avr_mi *m = &fn->mi[k];
			if (m->kind == MI_BLOCK || m->kind == MI_MARK || m->kind == MI_LABEL)
				continue;
			ops++;
			one = m->kind == MI_OP && mi_words(m) == 1 && m->op != AVR_SBIC && m->op != AVR_SBIS &&
			      m->op != AVR_SBRC && m->op != AVR_SBRS && m->op != AVR_CPSE;
		}
		if (k == fn->nmi || ops != 1 || !one)
			continue;
		s->op = s->op == AVR_SBIC ? AVR_SBIS : s->op == AVR_SBIS ? AVR_SBIC
			: s->op == AVR_SBRC ? AVR_SBRS : AVR_SBRC;
		memmove(j, j + 1, (fn->nmi - i - 2) * sizeof *j);
		fn->nmi--;
	}
}

/* `cpi r, 0 ; breq 1f ; X ; 1:` with X one one-word instruction is
 * `cpse r, r1 ; X` (docs/avr.md §6.1): the comparison is read by the
 * branch alone. */
static void cpse_over_one(struct avr_fn *fn)
{
	for (uint32_t i = 0; i + 3 < fn->nmi; i++) {
		struct avr_mi *c = &fn->mi[i], *j = &fn->mi[i + 1];
		if (c->kind != MI_OP || c->op != AVR_CPI || c->k != 0 || j->kind != MI_BR ||
		    j->b != SR_Z || !j->set)
			continue;
		uint32_t k = i + 2, ops = 0, one = 0;
		for (; k < fn->nmi && !(fn->mi[k].kind == MI_LABEL && fn->mi[k].target == j->target); k++) {
			const struct avr_mi *m = &fn->mi[k];
			if (m->kind == MI_BLOCK || m->kind == MI_MARK || m->kind == MI_LABEL)
				continue;
			ops++;
			one = m->kind == MI_OP && mi_words(m) == 1 && m->op != AVR_SBIC && m->op != AVR_SBIS &&
			      m->op != AVR_SBRC && m->op != AVR_SBRS && m->op != AVR_CPSE;
		}
		if (k == fn->nmi || ops != 1 || !one)
			continue;
		c->op = AVR_CPSE;
		c->r = R_ZERO;
		memmove(j, j + 1, (fn->nmi - i - 2) * sizeof *j);
		fn->nmi--;
	}
}

static void relax_offsets(struct avr_fn *fn)
{
	uint32_t addr = 0;
	for (uint32_t i = 0; i < fn->nmi; i++) {
		struct avr_mi *m = &fn->mi[i];
		m->addr = addr;
		m->words = (uint8_t)mi_words(m);
		addr += 2 * m->words;
	}
	fn->size = addr;
}

static void relax(struct avr *A, struct avr_fn *fn)
{
	skip_over_one(fn);
	cpse_over_one(fn);
	fn->label_at = arena_alloc(A->a, (fn->nlabels + 1) * sizeof *fn->label_at);
	for (uint32_t i = 0; i <= fn->nlabels; i++)
		fn->label_at[i] = UINT32_MAX;
	for (uint32_t i = 0; i < fn->nmi; i++) {
		struct avr_mi *m = &fn->mi[i];
		if (m->kind == MI_LABEL)
			fn->label_at[m->target] = i;
		if (m->kind == MI_BR)
			m->words = 1;
	}
	for (int changed = 1; changed;) {
		changed = 0;
		relax_offsets(fn);
		for (uint32_t i = 0; i < fn->nmi; i++) {
			struct avr_mi *m = &fn->mi[i];
			if (m->kind != MI_BR || m->words != 1)
				continue;
			assert(fn->label_at[m->target] != UINT32_MAX);
			long rel = ((long)fn->mi[fn->label_at[m->target]].addr - (long)m->addr - 2) / 2;
			if (rel < -64 || rel > 63) {
				m->words = 2;
				changed = 1;
			}
		}
	}
}

/* ---- encoding --------------------------------------------------------------- */

static uint16_t rr(uint16_t base, int d, int r)
{
	return (uint16_t)(base | ((r & 16) << 5) | (d << 4) | (r & 15));
}

static uint16_t ri(uint16_t base, int d, int k)
{
	return (uint16_t)(base | ((k & 0xF0) << 4) | ((d - 16) << 4) | (k & 15));
}

/* The encoding of one instruction (MI_OP). rel: a relative jump's offset
 * in words. */
static int enc_op(const struct avr_mi *m, int rel, uint16_t *w)
{
	int d = m->d, r = m->r, k = m->k, b = m->b;
	switch (m->op) {
	case AVR_ADD: w[0] = rr(0x0C00, d, r); break;
	case AVR_ADC: w[0] = rr(0x1C00, d, r); break;
	case AVR_SUB: w[0] = rr(0x1800, d, r); break;
	case AVR_SBC: w[0] = rr(0x0800, d, r); break;
	case AVR_AND: w[0] = rr(0x2000, d, r); break;
	case AVR_EOR: w[0] = rr(0x2400, d, r); break;
	case AVR_OR: w[0] = rr(0x2800, d, r); break;
	case AVR_MOV: w[0] = rr(0x2C00, d, r); break;
	case AVR_CP: w[0] = rr(0x1400, d, r); break;
	case AVR_CPC: w[0] = rr(0x0400, d, r); break;
	case AVR_CPSE: w[0] = rr(0x1000, d, r); break;
	case AVR_MOVW: w[0] = (uint16_t)(0x0100 | ((d / 2) << 4) | (r / 2)); break;
	case AVR_MUL: w[0] = rr(0x9C00, d, r); break;
	case AVR_MULS: w[0] = (uint16_t)(0x0200 | ((d - 16) << 4) | (r - 16)); break;
	case AVR_CPI: w[0] = ri(0x3000, d, k); break;
	case AVR_SBCI: w[0] = ri(0x4000, d, k); break;
	case AVR_SUBI: w[0] = ri(0x5000, d, k); break;
	case AVR_ORI: w[0] = ri(0x6000, d, k); break;
	case AVR_ANDI: w[0] = ri(0x7000, d, k); break;
	case AVR_LDI: w[0] = ri(0xE000, d, k); break;
	case AVR_ADIW: case AVR_SBIW:
		w[0] = (uint16_t)((m->op == AVR_ADIW ? 0x9600 : 0x9700) | ((k & 0x30) << 2) |
				  (((d - 24) / 2) << 4) | (k & 15));
		break;
	case AVR_COM: w[0] = (uint16_t)(0x9400 | (d << 4)); break;
	case AVR_NEG: w[0] = (uint16_t)(0x9401 | (d << 4)); break;
	case AVR_SWAP: w[0] = (uint16_t)(0x9402 | (d << 4)); break;
	case AVR_INC: w[0] = (uint16_t)(0x9403 | (d << 4)); break;
	case AVR_ASR: w[0] = (uint16_t)(0x9405 | (d << 4)); break;
	case AVR_LSR: w[0] = (uint16_t)(0x9406 | (d << 4)); break;
	case AVR_ROR: w[0] = (uint16_t)(0x9407 | (d << 4)); break;
	case AVR_DEC: w[0] = (uint16_t)(0x940A | (d << 4)); break;
	case AVR_PUSH: w[0] = (uint16_t)(0x920F | (d << 4)); break;
	case AVR_POP: w[0] = (uint16_t)(0x900F | (d << 4)); break;
	case AVR_LD: case AVR_ST: {
		static const uint8_t low[3][3] = {{0xC, 0xD, 0xE}, {0x8, 0x9, 0xA}, {0x0, 0x1, 0x2}};
		w[0] = (uint16_t)((m->op == AVR_ST ? 0x9200 : 0x9000) | (d << 4) |
				  low[(m->ptr - 26) / 2][m->mode]);
		break;
	}
	case AVR_LDD: case AVR_STD:
		w[0] = (uint16_t)((m->op == AVR_STD ? 0x8200 : 0x8000) | ((k & 0x20) << 8) |
				  ((k & 0x18) << 7) | (k & 7) | (d << 4) | (m->ptr == R_YL ? 8 : 0));
		break;
	case AVR_LDS: case AVR_STS:
		w[0] = (uint16_t)((m->op == AVR_STS ? 0x9200 : 0x9000) | (d << 4));
		w[1] = (uint16_t)k;
		return 2;
	case AVR_LPMZ: w[0] = (uint16_t)(0x9004 | (d << 4) | (m->mode ? 1 : 0)); break;
	case AVR_IN: case AVR_OUT:
		w[0] = (uint16_t)((m->op == AVR_OUT ? 0xB800 : 0xB000) | ((k & 0x30) << 5) | (d << 4) |
				  (k & 15));
		break;
	case AVR_SBI: w[0] = (uint16_t)(0x9A00 | (k << 3) | b); break;
	case AVR_CBI: w[0] = (uint16_t)(0x9800 | (k << 3) | b); break;
	case AVR_SBIC: w[0] = (uint16_t)(0x9900 | (k << 3) | b); break;
	case AVR_SBIS: w[0] = (uint16_t)(0x9B00 | (k << 3) | b); break;
	case AVR_RJMP: w[0] = (uint16_t)(0xC000 | (rel & 0xFFF)); break;
	case AVR_RCALL: w[0] = (uint16_t)(0xD000 | (rel & 0xFFF)); break;
	case AVR_RET: w[0] = 0x9508; break;
	case AVR_RETI: w[0] = 0x9518; break;
	case AVR_ICALL: w[0] = 0x9509; break;
	case AVR_NOP: w[0] = 0x0000; break;
	case AVR_BREAK: w[0] = 0x9598; break;
	case AVR_SLEEP: w[0] = 0x9588; break;
	case AVR_WDR: w[0] = 0x95A8; break;
	case AVR_BRBS: w[0] = (uint16_t)(0xF000 | ((rel & 0x7F) << 3) | b); break;
	case AVR_BRBC: w[0] = (uint16_t)(0xF400 | ((rel & 0x7F) << 3) | b); break;
	case AVR_BSET: w[0] = (uint16_t)(0x9408 | (b << 4)); break;
	case AVR_BCLR: w[0] = (uint16_t)(0x9488 | (b << 4)); break;
	case AVR_BLD: w[0] = (uint16_t)(0xF800 | (d << 4) | b); break;
	case AVR_BST: w[0] = (uint16_t)(0xFA00 | (d << 4) | b); break;
	case AVR_SBRC: w[0] = (uint16_t)(0xFC00 | (d << 4) | b); break;
	case AVR_SBRS: w[0] = (uint16_t)(0xFE00 | (d << 4) | b); break;
	default:
		fprintf(stderr, "gyr: internal error: the AVR backend has no encoding for %s\n",
			avr_op_name(m->op));
		abort();
	}
	return 1;
}

/* Decodes what was encoded and checks it is the instruction meant
 * (docs/avr.md, the decoder is the single source of truth). */
static void check_word(const struct avr_fn *fn, const struct avr_mi *m, uint32_t pc, int rel,
		       const uint16_t *w, int n)
{
	struct avr_insn d;
	int len = avr_decode(w[0], n > 1 ? w[1] : 0, &d);
	int ok = len == n && d.op == m->op &&
		 (avr_avr25(d.op) || d.op == AVR_JMP || d.op == AVR_CALL ||
		  d.op == AVR_MUL || d.op == AVR_MULS);
	switch (m->op) {
	case AVR_ADD: case AVR_ADC: case AVR_SUB: case AVR_SBC: case AVR_AND: case AVR_EOR:
	case AVR_OR: case AVR_MOV: case AVR_CP: case AVR_CPC: case AVR_CPSE: case AVR_MOVW:
	case AVR_MUL: case AVR_MULS:
		ok = ok && d.d == m->d && d.r == m->r;
		break;
	case AVR_CPI: case AVR_SBCI: case AVR_SUBI: case AVR_ORI: case AVR_ANDI: case AVR_LDI:
	case AVR_ADIW: case AVR_SBIW: case AVR_LDS: case AVR_STS: case AVR_IN: case AVR_OUT:
		ok = ok && d.d == m->d && d.k == m->k;
		break;
	case AVR_COM: case AVR_NEG: case AVR_SWAP: case AVR_INC: case AVR_ASR: case AVR_LSR:
	case AVR_ROR: case AVR_DEC: case AVR_PUSH: case AVR_POP:
		ok = ok && d.d == m->d;
		break;
	case AVR_LD: case AVR_ST:
		ok = ok && d.d == m->d && d.ptr == m->ptr && d.mode == m->mode;
		break;
	case AVR_LDD: case AVR_STD:
		ok = ok && d.d == m->d && d.ptr == m->ptr && d.k == m->k;
		break;
	case AVR_LPMZ:
		ok = ok && d.d == m->d && d.mode == m->mode;
		break;
	case AVR_SBI: case AVR_CBI: case AVR_SBIC: case AVR_SBIS:
		ok = ok && d.k == m->k && d.b == m->b;
		break;
	case AVR_BSET: case AVR_BCLR:
		ok = ok && d.b == m->b;
		break;
	case AVR_BLD: case AVR_BST: case AVR_SBRC: case AVR_SBRS:
		ok = ok && d.d == m->d && d.b == m->b;
		break;
	case AVR_RJMP: case AVR_RCALL:
		ok = ok && ((d.rel - rel) & 0xFFF) == 0;
		break;
	case AVR_JMP: case AVR_CALL:
		ok = ok && d.k == (uint16_t)rel;
		break;
	case AVR_BRBS: case AVR_BRBC:
		ok = ok && d.b == m->b && d.rel == rel;
		break;
	default:
		break;
	}
	if (!ok) {
		fprintf(stderr, "gyr: internal error: in %s at 0x%04" PRIx32 " the AVR backend meant %s "
			"(d %u r %u k %u b %u rel %d) and encoded %04x, which decodes as %s\n", fn->name, pc,
			avr_op_name(m->op), m->d, m->r, m->k, m->b, rel, w[0], avr_op_name(d.op));
		abort();
	}
}

static uint32_t sym_val(const struct avr *A, uint32_t s)
{
	const struct avr_sym *y = &A->syms[s];
	switch (y->kind) {
	case SYM_FN: return A->img->fns[y->idx].addr;
	case SYM_STATIC: return A->img->statics[y->idx].addr;
	case SYM_DATALOAD: return A->img->data_load;
	default: return y->idx;
	}
}

/* The relative offset in words from the instruction at pc to target,
 * wrapped to the flash (rjmp and rcall reach every word of an 8 KiB part). */
static int rel_to(const struct avr *A, uint32_t pc, uint32_t target, int bits)
{
	long rel = ((long)target - (long)pc - 2) / 2;
	if (bits == 12 && A->m->flash.size > 8192) {
		/* No wrap above 8 KiB; jumps between parts are jmp (§6.3), so
		 * only a part larger than rjmp's reach gets here. */
		if (rel < -2048 || rel > 2047) {
			error_plain("a jump at 0x%04" PRIx32 " to 0x%04" PRIx32 " is out of rjmp's reach (4 KiB): "
				    "a function that large is not supported", pc, target);
			return 0;
		}
	} else if (bits == 12) {
		long words = (long)(A->m->flash.size / 2);
		rel %= words;
		if (rel >= 2048)
			rel -= words;
		if (rel < -2048)
			rel += words;
	}
	return (int)rel;
}

static void encode_fn(struct avr *A, struct avr_fn *fn)
{
	uint8_t *out = A->img->flash;
	for (uint32_t i = 0; i < fn->nmi; i++) {
		struct avr_mi *m = &fn->mi[i];
		uint32_t pc = fn->addr + m->addr;
		uint16_t w[2] = {0, 0};
		int n = 0;
		struct avr_mi op = *m;
		int rel = 0;
		switch (m->kind) {
		case MI_OP:
			if (m->op == AVR_RJMP)  /* rjmp .+k (padding) */
				rel = (int16_t)m->k;
			n = enc_op(m, rel, w);
			break;
		case MI_BR: {
			uint32_t t = fn->addr + fn->mi[fn->label_at[m->target]].addr;
			op.op = m->set ? AVR_BRBS : AVR_BRBC;
			if (m->words == 1) {
				rel = rel_to(A, pc, t, 7);
				n = enc_op(&op, rel, w);
			} else {  /* the opposite branch over an rjmp */
				op.op = m->set ? AVR_BRBC : AVR_BRBS;
				n = enc_op(&op, 1, w);
				check_word(fn, &op, pc, 1, w, n);
				out[pc] = (uint8_t)w[0];
				out[pc + 1] = (uint8_t)(w[0] >> 8);
				op.op = AVR_RJMP;
				pc += 2;
				rel = rel_to(A, pc, t, 12);
				n = enc_op(&op, rel, w);
			}
			break;
		}
		case MI_RJMP: case MI_RCALL: {
			uint32_t t = m->kind == MI_RCALL || m->sym ? sym_val(A, m->target)
				: fn->addr + fn->mi[fn->label_at[m->target]].addr;
			if (m->lng) {   /* jmp/call: the word address, absolute */
				op.op = m->kind == MI_RCALL ? AVR_CALL : AVR_JMP;
				rel = (int)(t / 2);
				w[0] = (uint16_t)((op.op == AVR_CALL ? 0x940E : 0x940C) |
						  ((t / 2 >> 13) & 0x1F0) | ((t / 2 >> 16) & 1));
				w[1] = (uint16_t)(t / 2);
				n = 2;
				break;
			}
			op.op = m->kind == MI_RCALL ? AVR_RCALL : AVR_RJMP;
			rel = rel_to(A, pc, t, 12);
			n = enc_op(&op, rel, w);
			break;
		}
		case MI_LDI_SYM:
			op.op = AVR_LDI;
			op.k = (uint16_t)((sym_val(A, m->target) + (uint32_t)m->addend) >> (8 * m->b) & 0xFF);
			n = enc_op(&op, 0, w);
			break;
		default:
			continue;
		}
		check_word(fn, &op, pc, rel, w, n);
		for (int k = 0; k < n; k++) {
			out[pc + 2 * k] = (uint8_t)w[k];
			out[pc + 2 * k + 1] = (uint8_t)(w[k] >> 8);
		}
	}
}

/* ---- records (docs/avr.md §8) ----------------------------------------------- */

static void records(struct avr *A, struct avr_fn *fn)
{
	uint32_t nb = 0, nl = 0, nc = 0;
	for (uint32_t i = 0; i < fn->nmi; i++) {
		nb += fn->mi[i].kind == MI_BLOCK;
		nl += fn->mi[i].kind == MI_LOOP;
		nc += fn->mi[i].kind == MI_RCALL;
	}
	if (nb) {
		fn->blocks = arena_alloc(A->a, nb * sizeof *fn->blocks);
		for (uint32_t i = 0; i < fn->nmi; i++) {
			if (fn->mi[i].kind != MI_BLOCK)
				continue;
			if (fn->nblocks)
				fn->blocks[fn->nblocks - 1].end = fn->addr + fn->mi[i].addr;
			struct avr_block *b = &fn->blocks[fn->nblocks++];
			b->ir = fn->mi[i].target;
			b->start = fn->addr + fn->mi[i].addr;
			b->end = fn->addr + fn->size;
		}
	}
	if (nc) {
		fn->calls = arena_alloc(A->a, nc * sizeof *fn->calls);
		for (uint32_t i = 0; i < fn->nmi; i++) {
			const struct avr_mi *m = &fn->mi[i];
			if (m->kind != MI_RCALL || A->syms[m->target].kind != SYM_FN)
				continue;
			fn->calls[fn->ncalls].at = fn->addr + m->addr;
			fn->calls[fn->ncalls].fn = A->syms[m->target].idx;
			fn->calls[fn->ncalls].args = m->k;
			fn->ncalls++;
		}
	}
	/* IR loops (block numbers so far) to byte ranges, then the backend's. */
	struct avr_loop *loops = arena_alloc(A->a, (fn->nloops + nl + 1) * sizeof *loops);
	uint32_t n = 0;
	for (uint32_t k = 0; k < fn->nloops; k++) {
		struct avr_loop l = fn->loops[k];
		uint32_t s = UINT32_MAX, e = 0;
		for (uint32_t b = 0; b < fn->nblocks; b++) {
			if (fn->blocks[b].ir == l.start)
				s = fn->blocks[b].start;
			if (fn->blocks[b].ir == l.end)
				e = fn->blocks[b].end;
		}
		if (s == UINT32_MAX)
			continue;
		l.start = s;
		l.end = e;
		loops[n++] = l;
	}
	for (uint32_t i = 0; i < fn->nmi; i++) {
		const struct avr_mi *m = &fn->mi[i];
		if (m->kind != MI_LOOP)
			continue;
		loops[n].start = fn->addr + fn->mi[fn->label_at[m->target]].addr;
		loops[n].end = fn->addr + m->addr;
		loops[n].ir_head = UINT32_MAX;
		loops[n].trips = m->trips;
		loops[n].bound = m->b;
		n++;
	}
	fn->loops = loops;
	fn->nloops = n;
}

/* ---- the side table (docs/avr.md §9) ------------------------------------------- */

static void add_region(struct avr *A, uint32_t pc_lo, uint32_t pc_hi, uint32_t lo, uint32_t hi,
		       const char *name)
{
	struct avr_image *img = A->img;
	if (pc_lo >= pc_hi || lo >= hi || hi > img->sram_end)
		return;
	if (img->nregions == AVR_MAX_REGIONS) {
		static int warned;
		if (!warned)
			error_plain("the side table needs more than AVR_MAX_REGIONS (%d) regions",
				    AVR_MAX_REGIONS);
		warned = 1;
		A->errors++;
		return;
	}
	struct avr_region *r = &img->regions[img->nregions++];
	memset(r, 0, sizeof *r);
	r->pc_lo = pc_lo;
	r->pc_hi = pc_hi;
	r->lo = lo;
	r->hi = hi;
	r->name = name;
}

static void regions(struct avr *A)
{
	struct avr_image *img = A->img;
	const struct stack_info *si = img->stack;
	img->regions = arena_alloc(A->a, AVR_MAX_REGIONS * sizeof *img->regions);
	uint32_t lo = img->bss_start + img->bss_size;
	/* 1. Below the stack of every part at a static depth: main, the parts
	 * it reaches, and (§9.2) the parts an interrupt landing at main's
	 * deepest point reaches, each at the deepest depth of its body over
	 * every way it is reached (docs/stack.md §3), less the stack
	 * arguments its calls push. */
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct avr_fn *f = &img->fns[i];
		const struct stack_part *p = &si->p[i];
		if (p->body == STACK_NONE)
			continue;
		long body = (long)img->stack_top - (long)p->body;
		if (body - 1 - (long)p->maxargs <= (long)lo)
			continue;
		char *name = arena_alloc(A->a, strlen(f->name) + 24);
		snprintf(name, strlen(f->name) + 24, "below the stack of %s", f->name);
		add_region(A, f->addr, f->addr + f->size, lo, (uint32_t)(body - 1 - (long)p->maxargs), name);
	}
	/* 2. The tail of a [T; ..N] after a set_len, and the slots of a frame
	 * after their last use (frame marks resolve with the part's Y). */
	for (uint32_t k = 0; k < A->nmarks; k++) {
		const struct avr_mark *mk = &A->marks[k];
		const struct avr_fn *f = &img->fns[mk->fn];
		uint32_t from = UINT32_MAX, to = UINT32_MAX;
		for (uint32_t i = 0; i < f->nmi; i++) {
			const struct avr_mi *m = &f->mi[i];
			if (m->kind == MI_MARK && m->target == 2 * k)
				from = f->addr + m->addr;
			if (m->kind == MI_MARK && m->target == 2 * k + 1)
				to = f->addr + m->addr;
		}
		if (from == UINT32_MAX || to == UINT32_MAX)
			continue;
		uint32_t base;
		if (mk->frame && mk->fn == A->main_fn) {
			base = img->sp0;   /* main's Y, set by the startup */
		} else if (mk->frame) {
			const struct stack_part *p = &si->p[mk->fn];
			if (p->body == STACK_NONE || !p->fixed)
				continue;   /* not at one static depth */
			base = img->stack_top - (uint32_t)p->body;
		} else {
			base = mk->sym == UINT32_MAX ? 0 : sym_val(A, mk->sym);
		}
		uint32_t n0 = img->nregions;
		add_region(A, from, to, base + mk->lo, base + mk->hi, mk->name);
		if (mk->tail && img->nregions > n0) {
			struct avr_region *r = &img->regions[n0];
			r->tail = 1;
			r->len_bytes = mk->len_bytes;
			r->len_addr = base + mk->len_off;
			r->elem0 = base + mk->lo;
			r->esize = mk->esize;
		}
	}
	/* 3. Each data stack above its top (docs/stacks.md §7), over all the
	 * code: the top is a u16 offset into the region. */
	const struct ir_program *ir = A->ir;
	uint32_t code = 0;   /* after the startup, which clears .bss */
	for (uint32_t i = 0; i < img->nfns; i++)
		if (!strcmp(img->fns[i].name, "__init"))
			code = img->fns[i].addr + img->fns[i].size;
	for (uint32_t k = 0; ir->ds_region && k < ir->nds; k++) {
		const struct ir_static *top = ir->ds_top[k];
		uint32_t ri = ir->ds_region->id < A->nids ? A->static_of_id[ir->ds_region->id]
			: UINT32_MAX;
		uint32_t ti = top && top->id < A->nids ? A->static_of_id[top->id] : UINT32_MAX;
		if (ri == UINT32_MAX || ti == UINT32_MAX)
			continue;
		uint32_t base = img->statics[ri].addr, n0 = img->nregions;
		char *name = arena_alloc(A->a, 40);
		snprintf(name, 40, "data stack %u above its top", k);
		add_region(A, code, img->code_end, base + ir->ds_base[k],
			   base + ir->ds_base[k] + ir->ds_share[k], name);
		if (img->nregions > n0) {
			struct avr_region *r = &img->regions[n0];
			r->tail = 1;
			r->len_bytes = 2;
			r->len_addr = img->statics[ti].addr;
			r->elem0 = base;
			r->esize = 1;
		}
	}
}

/* ---- the link ------------------------------------------------------------------ */

int avr_link(struct avr *A)
{
	struct avr_image *img = A->img;
	for (uint32_t i = 0; i < img->nfns; i++)
		relax(A, &img->fns[i]);
	uint32_t addr = 0;
	for (uint32_t i = 0; i < img->nfns; i++) {
		img->fns[i].addr = addr;
		addr += img->fns[i].size;
	}
	/* On >8 KiB Avr5 parts, relax inter-part call/jmp to 1-word rcall/rjmp
	 * whenever the target is within ±2048 words. Keep vectors (fixed 2-word
	 * slots) and trap-site calls (emit_trap subtracts 2 words from the
	 * return address) as 2-word jmp/call. Distances only shrink, so this
	 * converges monotonically. */
	if (A->long_jumps) {
		for (int shrunk = 1; shrunk;) {
			shrunk = 0;
			for (uint32_t i = 0; i < img->nfns; i++) {
				struct avr_fn *fn = &img->fns[i];
				if (fn->kind == AVRF_VECTORS)
					continue;
				int fn_shrunk = 0;
				for (uint32_t k = 0; k < fn->nmi; k++) {
					struct avr_mi *m = &fn->mi[k];
					if (!m->lng || (m->kind != MI_RCALL && !(m->kind == MI_RJMP && m->sym)))
						continue;
					if (m->kind == MI_RCALL && m->site)
						continue;
					if (m->kind == MI_RCALL && (m->target == A->trap_main || m->target == A->sym_bad))
						continue;
					int is_trap = 0;
					for (int r = 0; m->kind == MI_RCALL && r < IRT__COUNT; r++)
						if (m->target == A->trap_sym[r])
							is_trap = 1;
					if (is_trap)
						continue;
					uint32_t pc = fn->addr + m->addr;
					uint32_t t = sym_val(A, m->target);
					long rel = ((long)t - (long)pc - 2) / 2;
					if (rel >= -2048 && rel <= 2047) {
						m->lng = 0;
						fn_shrunk = 1;
						shrunk = 1;
					}
				}
				if (fn_shrunk)
					relax_offsets(fn);
			}
			if (shrunk) {
				addr = 0;
				for (uint32_t i = 0; i < img->nfns; i++) {
					img->fns[i].addr = addr;
					addr += img->fns[i].size;
				}
			}
		}
	}
	img->code_end = addr;
	img->data_load = addr;
	addr += img->data_size;
	for (uint32_t i = 0; i < img->nstatics; i++) {
		struct avr_static *s = &img->statics[i];
		if (s->space != IRS_FLASH)
			continue;
		if (s->ir && s->ir->align > 1)
			addr = (addr + s->ir->align - 1) / s->ir->align * s->ir->align;
		s->addr = addr;
		addr += s->size;
	}
	img->flash_size = addr;
	if (addr > A->m->flash.size) {
		error_plain("the program needs %u bytes of flash; the %s has %u", addr, A->m->name,
			    A->m->flash.size);
		A->errors++;
		return -1;
	}
	img->flash = arena_alloc(A->a, A->m->flash.size);
	memset(img->flash, 0xFF, A->m->flash.size);
	for (uint32_t i = 0; i < img->nfns; i++)
		encode_fn(A, &img->fns[i]);
	for (uint32_t i = 0; i < img->nstatics; i++) {
		struct avr_static *s = &img->statics[i];
		if (!s->init)
			continue;
		uint32_t at = s->space == IRS_FLASH ? s->addr : img->data_load + (s->addr - img->data_start);
		memcpy(img->flash + at, s->init, s->size);
	}
	for (uint32_t i = 0; i < img->nstatics; i++) {
		struct avr_static *s = &img->statics[i];
		if (s->space == IRS_FLASH && !s->init)
			memset(img->flash + s->addr, 0, s->size);
	}
	for (uint32_t i = 0; i < img->nfns; i++)
		records(A, &img->fns[i]);
	A->errors += stack_analyse(img, A->main_fn, A->p->strict_timing);
	if (!A->errors)
		regions(A);
	return A->errors ? -1 : 0;
}

/* ---- writers -------------------------------------------------------------------- */

void avr_write_hex(const struct avr_image *img, FILE *out)
{
	for (uint32_t a = 0; a < img->flash_size; a += 16) {
		uint32_t n = img->flash_size - a < 16 ? img->flash_size - a : 16;
		unsigned sum = n + (a >> 8) + (a & 0xFF);
		fprintf(out, ":%02X%04X00", n, a);
		for (uint32_t i = 0; i < n; i++) {
			fprintf(out, "%02X", img->flash[a + i]);
			sum += img->flash[a + i];
		}
		fprintf(out, "%02X\n", (0x100 - (sum & 0xFF)) & 0xFF);
	}
	fprintf(out, ":00000001FF\n");
}

void avr_write_regions(const struct avr_image *img, FILE *out)
{
	fprintf(out, "# the write hook's side table (docs/targets.md)\nversion 1\n");
	for (uint32_t i = 0; i < img->nregions; i++) {
		const struct avr_region *r = &img->regions[i];
		if (r->tail)
			fprintf(out, "tail 0x%04" PRIx32 " 0x%04" PRIx32 " 0x%04" PRIx32 " %u 0x%04" PRIx32
				" %" PRIu32 " 0x%04" PRIx32 " %s\n", r->pc_lo, r->pc_hi, r->len_addr,
				(unsigned)r->len_bytes, r->elem0, r->esize, r->hi, r->name);
		else
			fprintf(out, "region 0x%04" PRIx32 " 0x%04" PRIx32 " 0x%04" PRIx32 " 0x%04" PRIx32
				" %s\n", r->pc_lo, r->pc_hi, r->lo, r->hi, r->name);
	}
}

static void print_insns(const struct avr_image *img, const struct avr_fn *fn, FILE *out)
{
	uint32_t nb = 0;
	for (uint32_t a = fn->addr; a < fn->addr + fn->size;) {
		while (nb < fn->nblocks && fn->blocks[nb].start == a) {
			fprintf(out, "; bb%" PRIu32 "\n", fn->blocks[nb].ir);
			nb++;
		}
		uint16_t w0 = (uint16_t)(img->flash[a] | img->flash[a + 1] << 8);
		uint16_t w1 = a + 3 < img->flash_size
			? (uint16_t)(img->flash[a + 2] | img->flash[a + 3] << 8) : 0;
		struct avr_insn d;
		avr_decode(w0, w1, &d);
		struct avr_text t;
		avr_text(&d, a, &t);
		fprintf(out, "%4" PRIx32 ":\t%02x %02x ", a, w0 & 0xFF, w0 >> 8);
		if (d.words == 2)
			fprintf(out, "%02x %02x ", w1 & 0xFF, w1 >> 8);
		else
			fprintf(out, "      ");
		fprintf(out, "\t%s", t.mnem);
		if (t.ops[0])
			fprintf(out, "\t%s", t.ops);
		if (t.comment[0])
			fprintf(out, "\t; %s", t.comment);
		fputc('\n', out);
		a += 2u * d.words;
	}
}

static void print_bytes(const uint8_t *b, uint32_t addr, uint32_t n, FILE *out)
{
	for (uint32_t i = 0; i < n; i += 8) {
		fprintf(out, "%4" PRIx32 ":\t.byte\t", addr + i);
		for (uint32_t k = i; k < n && k < i + 8; k++)
			fprintf(out, "%s0x%02x", k > i ? ", " : "", b[k]);
		fputc('\n', out);
	}
}

void avr_print_asm(const struct avr_image *img, FILE *out)
{
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct avr_fn *fn = &img->fns[i];
		fprintf(out, "%s%08" PRIx32 " <%s>:\n", i ? "\n" : "", fn->addr, fn->name);
		if (fn->kind == AVRF_FUNC || fn->kind == AVRF_ISR || fn->kind == AVRF_HELPER)
			fprintf(out, "; frame %u: %u pushed, %u locals (%u spilled), %u return address\n",
				fn->pushed + fn->locals + fn->ret_addr, fn->pushed, fn->locals, fn->spill,
				fn->ret_addr);
		for (uint32_t k = 0; k < fn->nloops; k++) {
			const struct avr_loop *l = &fn->loops[k];
			fprintf(out, "; loop 0x%04" PRIx32 "..0x%04" PRIx32, l->start, l->end);
			if (l->ir_head != UINT32_MAX)
				fprintf(out, " (bb%" PRIu32 ")", l->ir_head);
			if (l->trips >= 0)
				fprintf(out, ": %s%" PRId64 " trips\n", l->bound ? "at most " : "", l->trips);
			else
				fprintf(out, ": trips unknown\n");
		}
		print_insns(img, fn, out);
	}
	if (img->data_size) {
		fprintf(out, "\n%08" PRIx32 " <.data>:\n", img->data_load);
		print_bytes(img->flash + img->data_load, img->data_load, img->data_size, out);
	}
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct avr_static *s = &img->statics[i];
		if (s->space != IRS_FLASH || !s->size)
			continue;
		fprintf(out, "\n%08" PRIx32 " <@%s>:\n", s->addr, s->name);
		print_bytes(img->flash + s->addr, s->addr, s->size, out);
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

void avr_print_bar(const struct avr_image *img, FILE *out)
{
	uint32_t ram = img->data_size + img->bss_size;
	uint32_t avail = img->m->sram.size - img->reserved;
	fprintf(out, "flash %u of %u bytes, ram %u of %u bytes", img->flash_size, img->m->flash.size,
		ram, avail);
	if (img->reserved)   /* kept for the trap reason (docs/avr.md §2) */
		fprintf(out, " (+%u reserved)", img->reserved);
	fprintf(out, ", stack %" PRIu64 " bytes from 0x%04x\n", img->stack->bound, img->stack_top);
}

void avr_print_size(const struct avr_image *img, FILE *out)
{
	avr_print_bar(img, out);
	arena a = {0};
	struct row *rows = arena_alloc(&a, (img->nfns + img->nstatics + 1) * sizeof *rows);
	uint32_t n = 0;
	for (uint32_t i = 0; i < img->nfns; i++)
		rows[n++] = (struct row){img->fns[i].name, img->fns[i].size, img->fns[i].addr, NULL};
	qsort(rows, n, sizeof *rows, cmp_row);
	fprintf(out, "   size  addr    function\n");
	for (uint32_t i = 0; i < n; i++)
		fprintf(out, "%7u  0x%04x  %s\n", rows[i].size, rows[i].addr, rows[i].name);
	n = 0;
	if (img->data_size)
		rows[n++] = (struct row){"(.data image)", img->data_size, img->data_load, "flash"};
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct avr_static *s = &img->statics[i];
		rows[n++] = (struct row){s->name, s->size, s->addr,
					 s->space == IRS_FLASH ? "flash" : s->init ? "ram .data" : "ram .bss"};
	}
	qsort(rows, n, sizeof *rows, cmp_row);
	if (n)
		fprintf(out, "   size  addr    static\n");
	for (uint32_t i = 0; i < n; i++)
		fprintf(out, "%7u  0x%04x  %s%s (%s)\n", rows[i].size, rows[i].addr,
			rows[i].name[0] == '(' ? "" : "@", rows[i].name, rows[i].space);
	arena_free(&a);
}
