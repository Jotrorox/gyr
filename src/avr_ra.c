/* Liveness and linear-scan register allocation for the AVR backend
 * (docs/avr.md §5).
 *
 * Instructions are numbered in block order from 1 (0 is the entry, where
 * the parameters are defined). A backward dataflow over the blocks gives
 * the live-in and live-out sets; a virtual register's range is the hull of
 * the positions where it is used, defined or live at a block boundary. An
 * instruction's uses and its definition share its position, so a result
 * never shares registers with an operand that dies at it. A register live
 * after a call-like instruction that does not define it is "across" a
 * call and must sit in registers the call leaves alone (for a call or an
 * arithmetic helper, the call-saved ones; the soft UART's transmitter
 * keeps more, docs/avr.md §6.9) and that the function's calls do not
 * use for arguments, or in the frame. Ranges are then allocated in order
 * of their start over r2..r25; multi-byte values start at an even
 * register; a range that finds no room is spilled to the frame (Y+q, at
 * most AVR_MAX_SPILL bytes, reused once a spilled range has ended). */

#include "avr_impl.h"
#include "diag.h"

#include <stdlib.h>
#include <string.h>

struct iv {
	uint32_t v;             /* virtual register */
	uint32_t start, end;
	uint8_t size;
	uint32_t clob;          /* the registers the call-like instructions it is live
				 * across may change (0: none) */
	uint8_t hint;           /* preferred first register, 0 if none */
	uint32_t share;         /* 1 + an operand that dies where this is defined and
				 * whose registers it may take, or 0 */
	uint8_t call;           /* defined by a call: operands dying there free first */
};

static void bs_set(uint64_t *s, uint32_t i) { s[i / 64] |= 1ull << (i % 64); }
static void bs_clr(uint64_t *s, uint32_t i) { s[i / 64] &= ~(1ull << (i % 64)); }
static int bs_has(const uint64_t *s, uint32_t i) { return (int)(s[i / 64] >> (i % 64) & 1); }

/* Calls fn(ctx, r) for every register in uses. */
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

/* Is the run of n registers at base free in mask `busy` and inside
 * `allowed`? */
static int fits(uint32_t busy, uint32_t allowed, int base, int n)
{
	if (base < 2 || base + n - 1 > 25)
		return 0;
	uint32_t m = (n >= 32 ? 0xffffffffu : ((1u << n) - 1)) << base;
	return (busy & m) == 0 && (allowed & m) == m;
}

static const uint8_t order1[] = {24, 25, 22, 23, 20, 21, 18, 19, 16, 17, 15, 14, 13, 12, 11, 10,
				 9, 8, 7, 6, 5, 4, 3, 2};
static const uint8_t order_pair[] = {24, 22, 20, 18, 16, 14, 12, 10, 8, 6, 4, 2};

static int pick(uint32_t busy, uint32_t allowed, int n, int hint)
{
	if (hint && fits(busy, allowed, hint, n))
		return hint;
	if (n == 1) {
		for (size_t i = 0; i < sizeof order1; i++)
			if (fits(busy, allowed, order1[i], 1))
				return order1[i];
		return 0;
	}
	for (size_t i = 0; i < sizeof order_pair; i++)
		if (fits(busy, allowed, order_pair[i], n))
			return order_pair[i];
	return 0;
}

int avr_ra_run(struct avr *A, struct ir_func *f, arena *tmp, struct avr_ra *out)
{
	uint32_t nr = f->nregs, nb = f->nblocks;
	out->loc = arena_alloc(A->a, (nr ? nr : 1) * sizeof *out->loc);
	out->spill = 0;
	out->saved = 0;
	if (!nr || !nb)
		return 0;
	uint32_t words = (nr + 63) / 64;
	if ((uint64_t)nb * words * 64 > AVR_MAX_LIVE_BITS) {
		error_at(f->sp, "fn %s needs more than AVR_MAX_LIVE_BITS (%u) bits of liveness (%u blocks "
			 "x %u registers)", f->name, AVR_MAX_LIVE_BITS, nb, nr);
		return -1;
	}

	/* Positions. */
	uint32_t *first = arena_alloc(tmp, nb * sizeof *first);
	uint32_t *last = arena_alloc(tmp, nb * sizeof *last);
	uint32_t pos = 1;
	for (uint32_t b = 0; b < nb; b++) {
		first[b] = pos;
		pos += f->blocks[b].n;
		last[b] = pos - 1;
	}

	/* gen/kill and the dataflow. */
	uint64_t *gen = arena_alloc(tmp, (size_t)nb * words * 8);
	uint64_t *kill = arena_alloc(tmp, (size_t)nb * words * 8);
	uint64_t *in = arena_alloc(tmp, (size_t)nb * words * 8);
	uint64_t *outs = arena_alloc(tmp, (size_t)nb * words * 8);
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

	/* Ranges. */
	struct iv *ivs = arena_alloc(tmp, nr * sizeof *ivs);
	for (uint32_t v = 0; v < nr; v++) {
		ivs[v].v = v;
		ivs[v].start = UINT32_MAX;
		ivs[v].end = 0;
		ivs[v].size = (uint8_t)avr_scalar_size(avr_rty(f, v));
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
	/* Parameters are defined at the entry. */
	for (uint32_t v = 0; v < f->nparams && v < nr; v++)
		if (ivs[v].start != UINT32_MAX)
			ivs[v].start = 0;  /* defined at the entry */
#undef EXTEND

	/* Across calls, and the registers the calls use for arguments. */
	uint32_t argmask = 0;
	uint64_t *live = arena_alloc(tmp, words * 8);
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bl = &f->blocks[b];
		int any = 0;
		for (uint32_t i = 0; i < bl->n && !any; i++) {
			uint32_t am;
			any = avr_calllike(A, f, &bl->ins[i], &am);
		}
		if (!any)
			continue;
		memcpy(live, outs + (size_t)b * words, words * 8);
		for (uint32_t i = bl->n; i-- > 0;) {
			const struct ir_insn *x = &bl->ins[i];
			uint32_t am = 0;
			if (avr_calllike(A, f, x, &am)) {
				argmask |= am;
				for (uint32_t w = 0; w < words; w++)
					for (uint64_t m = live[w]; m; m &= m - 1) {
						uint32_t v = w * 64 + (uint32_t)__builtin_ctzll(m);
						if (v != x->dst)
							ivs[v].clob |= avr_clobbers(A, f, x);
					}
			}
			if (x->dst != IR_NONE && x->dst < nr)
				bs_clr(live, x->dst);
			uint32_t nu = uses_of(x, ubuf);
			for (uint32_t u = 0; u < nu; u++)
				if (ubuf[u] < nr)
					bs_set(live, ubuf[u]);
		}
	}

	/* Hints: parameters where they arrive, call results and returned
	 * values where the convention puts them. */
	{
		const struct avr_abi *fa = &A->abi[f->mark];
		for (uint32_t v = 0; v < fa->np && v < nr; v++)
			ivs[v].hint = fa->size[v] == ivs[v].size ? fa->base[v] : 0;
		for (uint32_t b = 0; b < nb; b++) {
			const struct ir_block *bl = &f->blocks[b];
			for (uint32_t i = 0; i < bl->n; i++) {
				const struct ir_insn *x = &bl->ins[i];
				if (x->op == IR_CALL && x->dst != IR_NONE && x->dst < nr && !ivs[x->dst].hint)
					ivs[x->dst].hint = avr_ret_reg(ivs[x->dst].size);
				if (x->op == IR_RET && x->n && x->a[0].kind == IRO_REG && x->a[0].reg < nr &&
				    !ivs[x->a[0].reg].hint)
					ivs[x->a[0].reg].hint = avr_ret_reg(ivs[x->a[0].reg].size);
				/* An argument that dies at the call: where the call wants it. */
				if (x->op == IR_CALL && x->callee && x->n <= IR_MAX_ARGS) {
					const struct avr_abi *ca = &A->abi[x->callee->mark];
					uint32_t off = x->callee->sret ? 1 : 0;
					for (uint32_t k = 0; k < x->n && k + off < ca->np; k++) {
						uint32_t r = x->a[k].kind == IRO_REG ? x->a[k].reg : IR_NONE;
						if (r < nr && !ivs[r].hint && ca->base[k + off] &&
						    ivs[r].end == first[b] + i && ivs[r].size == ca->size[k + off])
							ivs[r].hint = ca->base[k + off];
					}
				}
			}
		}
	}

	/* Two-address results (§5): the result of an operation that the code
	 * generator computes byte by byte in place may take the registers of
	 * an operand of its size that dies there. */
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t i = 0; i < bl->n; i++) {
			const struct ir_insn *x = &bl->ins[i];
			uint32_t p = first[b] + i, d = x->dst;
			if (d == IR_NONE || d >= nr || ivs[d].start != p)
				continue;
			if (x->op == IR_CALL) {
				ivs[d].call = 1;
				continue;
			}
			int nops;
			switch (x->op) {
			case IR_ADD: case IR_AND: case IR_OR: case IR_XOR:
				nops = 2;
				break;
			case IR_COPY: case IR_SUB: case IR_NOT: case IR_NEG: case IR_SHL: case IR_SHR:
			case IR_LOAD: case IR_FIELD: case IR_PAYLOAD:
				nops = 1;
				break;
			case IR_ELEM: {   /* a constant element of a fixed array: base + k */
				struct type *rt = x->a[0].kind == IRO_REG ? avr_rty(f, x->a[0].reg) : NULL;
				nops = x->a[1].kind == IRO_IMM && rt && rt->kind == TY_REF && rt->a &&
				       rt->a->kind == TY_ARRAY && rt->a->sub == ARR_FIXED ? 1 : 0;
				break;
			}
			case IR_CAST: {
				struct type *ft = x->a[0].kind == IRO_REG ? avr_rty(f, x->a[0].reg) : NULL;
				struct type *tt = avr_rty(f, d);
				int be = (ft && ft->kind == TY_INT && (ft->flags & INT_ENDIAN)) ||
					 (tt && tt->kind == TY_INT && (tt->flags & INT_ENDIAN));
				nops = be ? 0 : 1;
				break;
			}
			default:
				nops = 0;
				break;
			}
			for (int k = 0; k < nops && k < (int)x->n; k++) {
				if (x->a[k].kind != IRO_REG)
					continue;
				uint32_t a = x->a[k].reg;
				if (a >= nr || a == d || ivs[a].end != p || ivs[a].size != ivs[d].size)
					continue;
				/* The other operand must not be in the same registers. */
				if (x->op == IR_SHL || x->op == IR_SHR || nops == 2 || x->op == IR_SUB) {
					uint32_t o = x->n > 1 && x->a[1 - k].kind == IRO_REG ? x->a[1 - k].reg
						: IR_NONE;
					if (o == a)
						continue;
				}
				ivs[d].share = a + 1;
				break;
			}
		}
	}

	/* A hint passes back to the operand whose registers a result may take
	 * (an address made and then passed to a call), along the chain. */
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t v = 0; v < nr; v++)
			if (ivs[v].share && ivs[v].hint && !ivs[ivs[v].share - 1].hint &&
			    ivs[ivs[v].share - 1].size == ivs[v].size) {
				ivs[ivs[v].share - 1].hint = ivs[v].hint;
				changed = 1;
			}
	}

	/* The scan. */
	uint32_t n = 0;
	struct iv *order = arena_alloc(tmp, nr * sizeof *order);
	for (uint32_t v = 0; v < nr; v++)
		if (ivs[v].start != UINT32_MAX && ivs[v].size)
			order[n++] = ivs[v];
	qsort(order, n, sizeof *order, cmp_start);
	struct iv **active = arena_alloc(tmp, (n ? n : 1) * sizeof *active);
	uint32_t nactive = 0;
	struct { uint32_t end; uint8_t off, size; } sp[AVR_MAX_SPILL];
	uint32_t nsp = 0;
	uint64_t spill_busy = 0;
	uint32_t busy = 0;

	for (uint32_t i = 0; i < n; i++) {
		struct iv *c = &order[i];
		/* Expire. */
		for (uint32_t k = 0; k < nactive;) {
			if (active[k]->end < c->start) {
				struct avr_loc *l = &out->loc[active[k]->v];
				busy &= ~((((1u << l->size) - 1)) << l->reg);
				active[k] = active[--nactive];
			} else {
				k++;
			}
		}
		for (uint32_t k = 0; k < nsp;) {
			if (sp[k].end < c->start) {
				spill_busy &= ~((((1ull << sp[k].size) - 1)) << sp[k].off);
				sp[k] = sp[--nsp];
			} else {
				k++;
			}
		}
		uint32_t allowed = c->clob ? MASK_ALLOC & ~c->clob & ~argmask : MASK_ALLOC;
		int hint = c->hint;
		if (c->clob && hint && !fits(0, allowed, hint, c->size))
			hint = 0;
		int take = 0;
		/* A call's result arrives after its arguments are gone: the
		 * operands that die at the call free their registers first,
		 * unless another range starts there too (it may be one live
		 * into the block, which must not take them). */
		if (c->call && (i + 1 == n || order[i + 1].start != c->start))
			for (uint32_t k = 0; k < nactive;) {
				const struct avr_loc *ol = &out->loc[active[k]->v];
				if (active[k]->end == c->start && ol->kind == LOC_REG) {
					busy &= ~((((1u << ol->size) - 1)) << ol->reg);
					active[k] = active[--nactive];
				} else {
					k++;
				}
			}
		if (c->share && (!hint || (out->loc[c->share - 1].kind == LOC_REG &&
					   out->loc[c->share - 1].reg == hint))) {
			/* The dying operand's registers pass to the result: it leaves
			 * the active list without freeing them. */
			const struct avr_loc *sl = &out->loc[c->share - 1];
			for (uint32_t k = 0; k < nactive && sl->kind == LOC_REG; k++)
				if (active[k]->v == c->share - 1 && active[k]->end == c->start) {
					uint32_t bits = ((1u << sl->size) - 1) << sl->reg;
					if (fits(busy & ~bits, allowed, sl->reg, c->size)) {
						active[k] = active[--nactive];
						busy &= ~bits;
						take = sl->reg;
					}
					break;
				}
		}
		int r = take ? take : pick(busy, allowed, c->size, hint);
		struct avr_loc *l = &out->loc[c->v];
		l->size = c->size;
		if (r) {
			l->kind = LOC_REG;
			l->reg = (uint8_t)r;
			busy |= ((1u << c->size) - 1) << r;
			out->saved |= (((1u << c->size) - 1) << r) & MASK_CALL_SAVED;
			active[nactive++] = c;
			continue;
		}
		/* Spill: the first gap of size bytes in the spill area. */
		int off = -1;
		for (int o = 0; o + c->size <= AVR_MAX_SPILL && off < 0; o++)
			if (!(spill_busy & (((1ull << c->size) - 1) << o)))
				off = o;
		if (off < 0) {
			error_at(f->sp, "fn %s spills more than AVR_MAX_SPILL (%d) bytes of values at once, "
				 "which is not supported by the AVR backend", f->name, AVR_MAX_SPILL);
			return -1;
		}
		spill_busy |= ((1ull << c->size) - 1) << off;
		sp[nsp].end = c->end;
		sp[nsp].off = (uint8_t)off;
		sp[nsp].size = c->size;
		nsp++;
		l->kind = LOC_FRAME;
		l->off = (uint16_t)(off + 1);   /* Y+1 is the first byte of the frame */
		if ((uint32_t)off + c->size > out->spill)
			out->spill = (uint32_t)off + c->size;
	}
	return 0;
}
