/* Liveness and linear-scan register allocation for the RV32 backend
 * (docs/rv32.md §5), after the Thumb backend's (thumb_ra.c).
 *
 * Instructions are numbered in block order from 1 (0 is the entry, where
 * the parameters are defined). A backward dataflow over the blocks gives
 * the live-in and live-out sets; a virtual register's range is the hull of
 * the positions where it is used, defined or live at a block boundary. A
 * register live after a call-like instruction that does not define it is
 * "across" a call and must sit in a callee-saved register, or be spilled.
 * Ranges are allocated in order of their start over the registers the
 * manifest's ISA gives (struct rv32: alloc, saved; 24 of them on RV32I, 8
 * on RV32E); a range that finds none is spilled to a word of the frame's
 * spill area, reused once its range has ended. t0, t1 and t2 are never
 * allocated: they are the code generator's scratch at every instruction. */

#include "rv32_impl.h"
#include "diag.h"

#include <stdlib.h>
#include <string.h>

struct iv {
	uint32_t v;
	uint32_t start, end;
	uint8_t n;           /* words */
	uint8_t across;      /* live across a call-like instruction */
	int8_t hint;         /* preferred register, -1 if none */
	uint32_t share;      /* 1 + an operand dying where this is defined, whose register it may take */
	uint8_t call;        /* defined by a call */
};

static void bs_set(uint64_t *s, uint32_t i) { s[i / 64] |= 1ull << (i % 64); }
static void bs_clr(uint64_t *s, uint32_t i) { s[i / 64] &= ~(1ull << (i % 64)); }
static int bs_has(const uint64_t *s, uint32_t i) { return (int)(s[i / 64] >> (i % 64) & 1); }

static uint32_t uses_of(const struct ir_insn *in, uint32_t *out)
{
	uint32_t n = 0;
	for (uint32_t k = 0; k < in->n; k++)
		if (in->a[k].kind == IRO_REG)
			out[n++] = in->a[k].reg;
	if (in->sret != IR_NONE)
		out[n++] = in->sret;
	return n;
}

static int cmp_start(const void *x, const void *y)
{
	const struct iv *a = x, *b = y;
	if (a->start != b->start)
		return a->start < b->start ? -1 : 1;
	return a->v < b->v ? -1 : a->v > b->v;
}

static uint32_t loc_bits(const struct thumb_loc *l)
{
	if (l->kind != TL_REG)
		return 0;
	uint32_t b = XBIT(l->r[0]);
	if (l->n == 2)
		b |= XBIT(l->r[1]);
	return b;
}

/* The order a value tries the registers in: the caller-saved ones first,
 * a5 down to a0 (a0 and a1 are where results and first arguments go, which
 * the hints ask for; x8-x15 have the compressed forms), then a6, a7 and
 * t3-t6, then the callee-saved ones, which cost a save. */
static const uint8_t order[] = {
	X_A5, X_A4, X_A3, X_A2, X_A1, X_A0, X_A6, X_A7, X_T3, X_T4, X_T5, X_T6,
	X_S0, X_S1, X_S2, X_S3, X_S4, X_S5, X_S6, X_S7, X_S8, X_S9, X_S10, X_S11,
};

static int pick(uint32_t busy, uint32_t allowed, int hint, int skip)
{
	if (hint >= 0 && hint < 32 && hint != skip && !(busy & XBIT(hint)) && (allowed & XBIT(hint)))
		return hint;
	for (size_t i = 0; i < sizeof order; i++) {
		int r = order[i];
		if (r != skip && !(busy & XBIT(r)) && (allowed & XBIT(r)))
			return r;
	}
	return -1;
}

int rv_ra_run(struct thumb *T, struct ir_func *f, const int8_t *prefer, arena *tmp, struct thumb_ra *out)
{
	const struct rv32 *R = T->rvx;
	uint32_t nr = f->nregs, nb = f->nblocks;
	out->loc = arena_alloc(T->a, (nr ? nr : 1) * sizeof *out->loc);
	memset(out->loc, 0, (nr ? nr : 1) * sizeof *out->loc);
	out->spill = 0;
	out->used = 0;
	out->occ = NULL;
	uint32_t npos = 1;
	for (uint32_t b = 0; b < nb; b++)
		npos += f->blocks[b].n;
	out->npos = npos;
	out->pos = arena_alloc(T->a, (nb + 1) * sizeof *out->pos);
	if (!nb)
		return 0;
	uint32_t words = (nr + 63) / 64;
	if (!words)
		words = 1;
	if ((uint64_t)nb * words * 64 > THUMB_MAX_LIVE_BITS) {
		error_at(f->sp, "fn %s needs more than THUMB_MAX_LIVE_BITS (%u) bits of liveness (%u blocks "
			 "x %u registers)", f->name, THUMB_MAX_LIVE_BITS, nb, nr);
		return -1;
	}
	uint32_t *first = out->pos;
	uint32_t *last = arena_alloc(tmp, nb * sizeof *last);
	uint32_t pos = 1;
	for (uint32_t b = 0; b < nb; b++) {
		first[b] = pos;
		pos += f->blocks[b].n;
		last[b] = pos - 1;
	}
	if (!nr)
		return 0;

	uint64_t *gen = arena_alloc(tmp, (size_t)nb * words * 8);
	uint64_t *kill = arena_alloc(tmp, (size_t)nb * words * 8);
	uint64_t *in = arena_alloc(tmp, (size_t)nb * words * 8);
	uint64_t *outs = arena_alloc(tmp, (size_t)nb * words * 8);
	memset(gen, 0, (size_t)nb * words * 8);
	memset(kill, 0, (size_t)nb * words * 8);
	memset(in, 0, (size_t)nb * words * 8);
	memset(outs, 0, (size_t)nb * words * 8);
	uint32_t ubuf[IR_MAX_ARGS + 2];
	for (uint32_t b = 0; b < nb; b++) {
		uint64_t *g = gen + (size_t)b * words, *k = kill + (size_t)b * words;
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t i = 0; i < bl->n; i++) {
			const struct ir_insn *x = &bl->ins[i];
			uint32_t nu = uses_of(x, ubuf);
			for (uint32_t u = 0; u < nu; u++)
				if (ubuf[u] < nr && !bs_has(k, ubuf[u]))
					bs_set(g, ubuf[u]);
			if (x->dst != IR_NONE && x->dst < nr)
				bs_set(k, x->dst);
		}
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = nb; b-- > 0;) {
			uint64_t *o = outs + (size_t)b * words, *iv = in + (size_t)b * words;
			const struct ir_block *bl = &f->blocks[b];
			const struct ir_insn *t = bl->n ? &bl->ins[bl->n - 1] : NULL;
			for (uint32_t s = 0; t && s < t->nsucc; s++) {
				const uint64_t *si = in + (size_t)t->succ[s] * words;
				for (uint32_t w = 0; w < words; w++)
					o[w] |= si[w];
			}
			const uint64_t *g = gen + (size_t)b * words, *k = kill + (size_t)b * words;
			for (uint32_t w = 0; w < words; w++) {
				uint64_t nv = g[w] | (o[w] & ~k[w]);
				if (nv != iv[w]) {
					iv[w] = nv;
					changed = 1;
				}
			}
		}
	}

	struct iv *ivs = arena_alloc(tmp, nr * sizeof *ivs);
	for (uint32_t v = 0; v < nr; v++) {
		ivs[v].v = v;
		ivs[v].start = UINT32_MAX;
		ivs[v].end = 0;
		uint32_t sz = thumb_scalar_size(f->regs[v].ty);
		ivs[v].n = (uint8_t)(sz == 0 ? 0 : sz > 4 ? 2 : 1);
		ivs[v].across = 0;
		ivs[v].hint = prefer ? prefer[v] : -1;
		ivs[v].share = 0;
		ivs[v].call = 0;
	}
#define EXTEND(r, p) do { struct iv *e_ = &ivs[r]; if ((p) < e_->start) e_->start = (p); \
	if ((p) > e_->end) e_->end = (p); } while (0)
	for (uint32_t b = 0; b < nb; b++) {
		const uint64_t *iv = in + (size_t)b * words, *o = outs + (size_t)b * words;
		for (uint32_t w = 0; w < words; w++) {
			for (uint64_t m = iv[w]; m; m &= m - 1) {
				uint32_t v = w * 64 + (uint32_t)__builtin_ctzll(m);
				EXTEND(v, b == 0 ? 0 : first[b]);
			}
			for (uint64_t m = o[w]; m; m &= m - 1) {
				uint32_t v = w * 64 + (uint32_t)__builtin_ctzll(m);
				EXTEND(v, last[b]);
			}
		}
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t i = 0; i < bl->n; i++) {
			const struct ir_insn *x = &bl->ins[i];
			uint32_t p = first[b] + i, nu = uses_of(x, ubuf);
			for (uint32_t u = 0; u < nu; u++)
				if (ubuf[u] < nr)
					EXTEND(ubuf[u], p);
			if (x->dst != IR_NONE && x->dst < nr)
				EXTEND(x->dst, p);
		}
	}
	for (uint32_t v = 0; v < f->nparams && v < nr; v++)
		if (ivs[v].start != UINT32_MAX)
			ivs[v].start = 0;
#undef EXTEND

	/* Across calls. */
	uint64_t *live = arena_alloc(tmp, words * 8);
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bl = &f->blocks[b];
		int any = 0;
		for (uint32_t i = 0; i < bl->n && !any; i++)
			any = rv_calllike(T, f, &bl->ins[i]);
		if (!any)
			continue;
		memcpy(live, outs + (size_t)b * words, words * 8);
		for (uint32_t i = bl->n; i-- > 0;) {
			const struct ir_insn *x = &bl->ins[i];
			/* an aggregate result in a0/a1 is stored through its address
			 * after the call: that address survives the call */
			if (x->op == IR_CALL && x->callee && x->sret != IR_NONE && x->sret < nr &&
			    R->abi[x->callee->mark].retagg)
				ivs[x->sret].across = 1;
			if (rv_calllike(T, f, x))
				for (uint32_t w = 0; w < words; w++)
					for (uint64_t m = live[w]; m; m &= m - 1) {
						uint32_t v = w * 64 + (uint32_t)__builtin_ctzll(m);
						if (v != x->dst)
							ivs[v].across = 1;
					}
			if (x->dst != IR_NONE && x->dst < nr)
				bs_clr(live, x->dst);
			uint32_t nu = uses_of(x, ubuf);
			for (uint32_t u = 0; u < nu; u++)
				if (ubuf[u] < nr)
					bs_set(live, ubuf[u]);
		}
	}

	/* A one-word result may take the register of an operand that dies
	 * where it is defined: the code generator writes it after it has read
	 * the operands (rv32_sel.c keeps that for these instructions). */
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t i = 0; i < bl->n; i++) {
			const struct ir_insn *x = &bl->ins[i];
			uint32_t p = first[b] + i, d = x->dst;
			if (d == IR_NONE || d >= nr || ivs[d].start != p)
				continue;
			if (x->op == IR_CALL || rv_calllike(T, f, x)) {
				ivs[d].call = 1;
				continue;
			}
			if (ivs[d].n != 1)
				continue;
			int nops;
			switch (x->op) {
			case IR_ADD: case IR_AND: case IR_OR: case IR_XOR: case IR_MUL:
				nops = 2;
				break;
			case IR_COPY: case IR_SUB: case IR_NOT: case IR_NEG: case IR_SHL: case IR_SHR:
			case IR_LOAD: case IR_FIELD: case IR_PAYLOAD: case IR_CAST: case IR_GET_TAG: case IR_LEN:
				nops = 1;
				break;
			default:
				nops = 0;
				break;
			}
			for (int k = 0; k < nops && k < (int)x->n; k++) {
				if (x->a[k].kind != IRO_REG)
					continue;
				uint32_t a = x->a[k].reg;
				if (a >= nr || a == d || ivs[a].end != p || ivs[a].n != 1)
					continue;
				ivs[d].share = a + 1;
				break;
			}
		}
	}
	for (int changed = 1, guard = 0; changed && guard < 64; guard++) {
		changed = 0;
		for (uint32_t v = 0; v < nr; v++)
			if (ivs[v].share && ivs[v].hint >= 0 && ivs[ivs[v].share - 1].hint < 0) {
				ivs[ivs[v].share - 1].hint = ivs[v].hint;
				changed = 1;
			}
	}

	/* The scan. */
	uint32_t n = 0;
	struct iv *ord = arena_alloc(tmp, nr * sizeof *ord);
	for (uint32_t v = 0; v < nr; v++)
		if (ivs[v].start != UINT32_MAX && ivs[v].n)
			ord[n++] = ivs[v];
	qsort(ord, n, sizeof *ord, cmp_start);
	struct iv **active = arena_alloc(tmp, (n ? n : 1) * sizeof *active);
	uint32_t nactive = 0;
	uint32_t busy = 0;
	/* the spill area: per word, the position its range ends at (0: free) */
	uint32_t capw = 64, nw = 0;
	uint32_t *wend = arena_alloc(tmp, capw * sizeof *wend);

	for (uint32_t i = 0; i < n; i++) {
		struct iv *c = &ord[i];
		for (uint32_t k = 0; k < nactive;) {
			if (active[k]->end < c->start) {
				busy &= ~loc_bits(&out->loc[active[k]->v]);
				active[k] = active[--nactive];
			} else {
				k++;
			}
		}
		uint32_t allowed = c->across ? R->saved : R->alloc;
		if (c->call && (i + 1 == n || ord[i + 1].start != c->start))
			for (uint32_t k = 0; k < nactive;) {
				const struct thumb_loc *ol = &out->loc[active[k]->v];
				if (active[k]->end == c->start && ol->kind == TL_REG) {
					busy &= ~loc_bits(ol);
					active[k] = active[--nactive];
				} else {
					k++;
				}
			}
		struct thumb_loc *l = &out->loc[c->v];
		l->n = c->n;
		int r0 = -1, r1 = -1;
		if (c->share) {
			const struct thumb_loc *sl = &out->loc[c->share - 1];
			for (uint32_t k = 0; k < nactive && sl->kind == TL_REG; k++)
				if (active[k]->v == c->share - 1 && active[k]->end == c->start) {
					if ((allowed & XBIT(sl->r[0])) && (c->hint < 0 || c->hint == sl->r[0])) {
						active[k] = active[--nactive];
						busy &= ~XBIT(sl->r[0]);
						r0 = sl->r[0];
					}
					break;
				}
		}
		if (r0 < 0)
			r0 = pick(busy, allowed, c->hint, -1);
		if (r0 >= 0 && c->n == 2) {
			int h1 = c->hint >= 0 && r0 == c->hint ? c->hint + 1 : -1;
			r1 = pick(busy | XBIT(r0), allowed, h1, r0);
			if (r1 < 0)
				r0 = -1;
		}
		if (r0 >= 0) {
			l->kind = TL_REG;
			l->r[0] = (uint8_t)r0;
			l->r[1] = (uint8_t)(r1 >= 0 ? r1 : 0);
			busy |= loc_bits(l);
			out->used |= loc_bits(l);
			active[nactive++] = c;
			continue;
		}
		/* The stack: the first run of n free words. */
		uint32_t w = 0;
		for (;; w++) {
			int ok = 1;
			for (uint32_t j = 0; j < c->n; j++)
				if (w + j < nw && wend[w + j] >= c->start)
					ok = 0;
			if (ok)
				break;
		}
		while (w + c->n > capw) {
			uint32_t *nwend = arena_alloc(tmp, 2 * capw * sizeof *nwend);
			memcpy(nwend, wend, capw * sizeof *wend);
			wend = nwend;
			capw *= 2;
		}
		for (uint32_t j = 0; j < c->n; j++) {
			if (w + j >= nw) {
				for (uint32_t z = nw; z <= w + j; z++)
					wend[z] = 0;
				nw = w + j + 1;
			}
			wend[w + j] = c->end + 1;
		}
		l->kind = TL_STACK;
		l->off = 4 * w;
		if (4 * nw > out->spill)
			out->spill = 4 * nw;
	}
	return 0;
}
