/* Liveness and linear-scan register allocation for the Thumb backend
 * (docs/thumb.md §5).
 *
 * Instructions are numbered in block order from 1 (0 is the entry, where
 * the parameters are defined). A backward dataflow over the blocks gives
 * the live-in and live-out sets; a virtual register's range is the hull of
 * the positions where it is used, defined or live at a block boundary. A
 * register live after a call-like instruction that does not define it is
 * "across" a call and must sit where a call leaves it alone: r4..r7, or
 * spilled. Ranges are allocated in order of their start over the low
 * registers r0..r7, at most six of them at any position, so that the code
 * generator always finds two free low registers for its scratch (the
 * occupancy of every position is recorded for it). A range that finds no
 * low register is spilled: to a high register r8..r11 first, then to the
 * frame's spill area (a word slot, reused once its range has ended). */

#include "thumb_impl.h"
#include "diag.h"

#include <stdlib.h>
#include <string.h>

#define LOW_CAP 6        /* low registers values may hold at one position */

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

static int popc(uint32_t m)
{
	return __builtin_popcount(m);
}

static uint32_t loc_bits(const struct thumb_loc *l)
{
	if (l->kind != TL_REG && l->kind != TL_HIGH)
		return 0;
	uint32_t b = TBIT(l->r[0]);
	if (l->n == 2)
		b |= TBIT(l->r[1]);
	return b;
}

/* Low registers in the order a value tries them: the caller-saved ones
 * first, from r3 down (r0..r1 are where results and first arguments go,
 * which the hints ask for), then the callee-saved ones. */
static const uint8_t order_low[] = {3, 2, 1, 0, 4, 5, 6, 7};

static int pick_low(uint32_t busy, uint32_t allowed, int hint, int skip)
{
	if (hint >= 0 && hint < 8 && hint != skip && !(busy & TBIT(hint)) && (allowed & TBIT(hint)))
		return hint;
	for (size_t i = 0; i < sizeof order_low; i++) {
		int r = order_low[i];
		if (r != skip && !(busy & TBIT(r)) && (allowed & TBIT(r)))
			return r;
	}
	return -1;
}

int thumb_ra_run(struct thumb *T, struct ir_func *f, const int8_t *prefer, arena *tmp,
		 struct thumb_ra *out)
{
	uint32_t nr = f->nregs, nb = f->nblocks;
	out->loc = arena_alloc(T->a, (nr ? nr : 1) * sizeof *out->loc);
	memset(out->loc, 0, (nr ? nr : 1) * sizeof *out->loc);
	out->spill = 0;
	out->used = 0;
	uint32_t npos = 1;
	for (uint32_t b = 0; b < nb; b++)
		npos += f->blocks[b].n;
	out->npos = npos;
	out->occ = arena_alloc(T->a, (npos + 1) * sizeof *out->occ);
	memset(out->occ, 0, (npos + 1) * sizeof *out->occ);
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
			any = thumb_calllike(T, f, &bl->ins[i]);
		if (!any)
			continue;
		memcpy(live, outs + (size_t)b * words, words * 8);
		for (uint32_t i = bl->n; i-- > 0;) {
			const struct ir_insn *x = &bl->ins[i];
			/* an aggregate result in r0 is stored through its address
			 * after the call: that address survives the call */
			if (x->op == IR_CALL && x->callee && x->sret != IR_NONE && x->sret < nr &&
			    T->abi[x->callee->mark].retagg)
				ivs[x->sret].across = 1;
			if (thumb_calllike(T, f, x))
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

	/* Two-address results: a 32-bit result may take the register of an
	 * operand that dies where it is defined (the code generator writes it
	 * after reading the operands). */
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t i = 0; i < bl->n; i++) {
			const struct ir_insn *x = &bl->ins[i];
			uint32_t p = first[b] + i, d = x->dst;
			if (d == IR_NONE || d >= nr || ivs[d].start != p)
				continue;
			if (x->op == IR_CALL || thumb_calllike(T, f, x)) {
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
			case IR_LOAD: case IR_FIELD: case IR_PAYLOAD: case IR_CAST: case IR_ELEM:
			case IR_GET_TAG: case IR_LEN:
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
	/* A hint passes back along the chain of shared registers. */
	for (int changed = 1, guard = 0; changed && guard < 64; guard++) {
		changed = 0;
		for (uint32_t v = 0; v < nr; v++)
			if (ivs[v].share && ivs[v].hint >= 0 && ivs[ivs[v].share - 1].hint < 0) {
				ivs[ivs[v].share - 1].hint = ivs[v].hint;
				changed = 1;
			}
	}

	/* The positions whose code uses r12 itself: the entry's and a call's
	 * parallel moves, a return's, the critical sections of atomics, a
	 * field write through the aliases, a pair's copy. */
	uint8_t *uses12 = arena_alloc(tmp, npos + 1);
	memset(uses12, 0, npos + 1);
	uses12[0] = 1;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			int u = x->op == IR_CALL || x->op == IR_RET || x->op == IR_INTRINSIC ||
				x->op == IR_FIELD_RMW || thumb_calllike(T, f, x) ||
				(x->op == IR_COPY && x->dst < nr && ivs[x->dst].n == 2);
			if (u)
				uses12[first[b] + i] = 1;
		}

	/* The scan. */
	uint32_t n = 0;
	struct iv *order = arena_alloc(tmp, nr * sizeof *order);
	for (uint32_t v = 0; v < nr; v++)
		if (ivs[v].start != UINT32_MAX && ivs[v].n)
			order[n++] = ivs[v];
	qsort(order, n, sizeof *order, cmp_start);
	struct iv **active = arena_alloc(tmp, (n ? n : 1) * sizeof *active);
	uint32_t nactive = 0;
	uint32_t busy = 0;
	/* the spill area: per word, the position its range ends at (0: free) */
	uint32_t capw = 64, nw = 0;
	uint32_t *wend = arena_alloc(tmp, capw * sizeof *wend);

	for (uint32_t i = 0; i < n; i++) {
		struct iv *c = &order[i];
		for (uint32_t k = 0; k < nactive;) {
			if (active[k]->end < c->start) {
				busy &= ~loc_bits(&out->loc[active[k]->v]);
				active[k] = active[--nactive];
			} else {
				k++;
			}
		}
		uint32_t allowed = c->across ? T_SAVED_LOW : T_LOW;
		if (c->call && (i + 1 == n || order[i + 1].start != c->start))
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
					if ((allowed & TBIT(sl->r[0])) &&
					    (c->hint < 0 || c->hint == sl->r[0] || c->hint >= 8)) {
						active[k] = active[--nactive];
						busy &= ~TBIT(sl->r[0]);
						r0 = sl->r[0];
					}
					break;
				}
		}
		if (popc(busy & T_LOW) + c->n <= LOW_CAP) {
			if (r0 < 0)
				r0 = pick_low(busy, allowed, c->hint, -1);
			if (r0 >= 0 && c->n == 2) {
				int h1 = c->hint >= 0 && r0 == c->hint ? c->hint + 1 : -1;
				r1 = pick_low(busy | TBIT(r0), allowed, h1, r0);
				if (r1 < 0)
					r0 = -1;
			}
		} else if (r0 >= 0) {
			r0 = -1;   /* the shared register goes back: no room after all */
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
		/* A high register: r12 first, which costs no save, when nothing
		 * in the range uses it (docs/thumb.md §5); then r8..r11. */
		if (c->n == 1 && !c->across && !(busy & TBIT(R12))) {
			int ok = 1;
			for (uint32_t p = c->start; p <= c->end && ok; p++)
				ok = !uses12[p];
			if (ok) {
				l->kind = TL_HIGH;
				l->r[0] = R12;
				busy |= TBIT(R12);
				active[nactive++] = c;
				continue;
			}
		}
		int h0 = -1, h1 = -1;
		for (int r = R8; r <= R11 && h0 < 0; r++)
			if (!(busy & TBIT(r)))
				h0 = r;
		for (int r = h0 + 1; c->n == 2 && h0 >= 0 && r <= R11 && h1 < 0; r++)
			if (!(busy & TBIT(r)))
				h1 = r;
		if (h0 >= 0 && (c->n == 1 || h1 >= 0)) {
			l->kind = TL_HIGH;
			l->r[0] = (uint8_t)h0;
			l->r[1] = (uint8_t)(h1 >= 0 ? h1 : 0);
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
	/* The occupancy of every position, for the code generator's scratch. */
	for (uint32_t i = 0; i < n; i++) {
		uint32_t bits = loc_bits(&out->loc[order[i].v]);
		if (!bits)
			continue;
		for (uint32_t p = order[i].start; p <= order[i].end && p <= npos; p++)
			out->occ[p] |= bits;
	}
	return 0;
}
