/* Speed-oriented whole-function IR passes (opt = "speed").
 *
 * Runs, per lowered function (docs/host.md §17 lists them in order):
 *   0. Jump threading of the booleans `a || b` and `a && b` meet on
 *   1. Simple Loop-Invariant Code Motion (LICM) on single-preheader natural loops
 *   2. Loop-nesting block layout (hot fallthrough, cold trap blocks at end),
 *      loop rotation, values in memory, copies, CSE (with repeated checks
 *      and docs/passes.md §5's checks once more after it)
 *   3. Register-pressure-aware local instruction scheduling
 *   4. Sinking single-use producers next to their use (for the selector's folds)
 *
 * Notice we run LICM before final block layout (both compute dominators and
 * natural loops cleanly) so hoisted instructions land in the preheader before
 * layout and local scheduling arrange blocks and instructions. */

#include "opt_speed.h"
#include "arena.h"
#include "opt.h"
#include "opt_alias.h"
#include "types.h"
#include "types_impl.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void pass_copyprop(struct ir_func *f);
static uint32_t pass_version(struct ir_program *ir, struct ir_func *f);
static uint32_t pass_widen(struct ir_program *ir, struct ir_func *f);
static uint32_t pass_slicebase(struct ir_program *ir, struct ir_func *f);
static void pass_lencse(struct ir_program *ir, struct ir_func *f);

/* ---- bitset helpers ------------------------------------------------------ */

static inline uint32_t bs_words(uint32_t n)
{
	return (n + 63u) / 64u;
}

static inline int bs_get(const uint64_t *bs, uint32_t i)
{
	return (int)((bs[i / 64u] >> (i % 64u)) & 1u);
}

static inline void bs_set(uint64_t *bs, uint32_t i)
{
	bs[i / 64u] |= UINT64_C(1) << (i % 64u);
}

static inline void bs_clr(uint64_t *bs, uint32_t i)
{
	bs[i / 64u] &= ~(UINT64_C(1) << (i % 64u));
}

/* ---- CFG, dominators, and natural loops ---------------------------------- */

struct cfg_info {
	uint32_t nb;
	uint32_t nreach;
	uint32_t *rpo;       /* rpo[0..nreach-1] = block id in reverse postorder */
	uint32_t *rpo_idx;   /* block id -> index in rpo[], or IR_NONE if unreachable */
	uint32_t *idom;      /* immediate dominator block id, or IR_NONE */
	/* Predecessor lists (compressed). */
	uint32_t *pred_off;  /* length nb + 1 */
	uint32_t *preds;
	/* Natural loops (one merged loop per header block h). */
	uint32_t *loop_hdrs; /* header block ids */
	uint32_t nloops;
	uint32_t bw;         /* bs_words(nb) */
	uint64_t *loop_body; /* [nloops * bw]: bitset of blocks in each loop */
	uint32_t *depth;     /* loop nesting depth per block */
	int *header_loop;    /* block id -> loop index, or -1 */
};

static int dom_dominates(const struct cfg_info *c, uint32_t a, uint32_t b)
{
	if (a == b)
		return 1;
	if (c->rpo_idx[a] == IR_NONE || c->rpo_idx[b] == IR_NONE)
		return 0;
	uint32_t cur = b;
	while (cur != IR_NONE && cur != a) {
		uint32_t next = c->idom[cur];
		if (next == cur)
			break;
		cur = next;
	}
	return cur == a;
}

static uint32_t dom_intersect(const struct cfg_info *c, uint32_t b1, uint32_t b2)
{
	uint32_t f1 = b1, f2 = b2;
	while (f1 != f2) {
		while (c->rpo_idx[f1] > c->rpo_idx[f2])
			f1 = c->idom[f1];
		while (c->rpo_idx[f2] > c->rpo_idx[f1])
			f2 = c->idom[f2];
	}
	return f1;
}

static void cfg_build(arena *tmp, const struct ir_func *f, struct cfg_info *c)
{
	memset(c, 0, sizeof *c);
	uint32_t nb = f->nblocks;
	c->nb = nb;
	c->bw = bs_words(nb);
	if (!nb)
		return;

	c->rpo = arena_alloc(tmp, nb * sizeof *c->rpo);
	c->rpo_idx = arena_alloc(tmp, nb * sizeof *c->rpo_idx);
	c->idom = arena_alloc(tmp, nb * sizeof *c->idom);
	c->depth = arena_alloc(tmp, nb * sizeof *c->depth);
	c->header_loop = arena_alloc(tmp, nb * sizeof *c->header_loop);
	for (uint32_t b = 0; b < nb; b++) {
		c->rpo_idx[b] = IR_NONE;
		c->idom[b] = IR_NONE;
		c->depth[b] = 0;
		c->header_loop[b] = -1;
	}

	/* Iterative DFS from block 0 to compute postorder, then reverse for RPO. */
	uint8_t *vis = arena_alloc(tmp, nb);
	memset(vis, 0, nb);
	uint32_t *stk_b = arena_alloc(tmp, nb * sizeof *stk_b);
	uint32_t *stk_s = arena_alloc(tmp, nb * sizeof *stk_s);
	uint32_t *post = arena_alloc(tmp, nb * sizeof *post);
	uint32_t sp = 0, npost = 0;

	vis[0] = 1;
	stk_b[0] = 0;
	stk_s[0] = 0;
	sp = 1;
	while (sp) {
		uint32_t b = stk_b[sp - 1];
		uint32_t si = stk_s[sp - 1];
		const struct ir_block *bb = &f->blocks[b];
		const struct ir_insn *term = bb->n ? &bb->ins[bb->n - 1] : NULL;
		if (term && si < term->nsucc) {
			stk_s[sp - 1] = si + 1;
			uint32_t s = term->succ[si];
			if (s < nb && !vis[s]) {
				vis[s] = 1;
				stk_b[sp] = s;
				stk_s[sp] = 0;
				sp++;
			}
		} else {
			post[npost++] = b;
			sp--;
		}
	}

	c->nreach = npost;
	for (uint32_t i = 0; i < npost; i++) {
		uint32_t b = post[npost - 1 - i];
		c->rpo[i] = b;
		c->rpo_idx[b] = i;
	}

	/* Build predecessor lists (reachable edges only). */
	uint32_t *pcnt = arena_alloc(tmp, (nb + 1) * sizeof *pcnt);
	memset(pcnt, 0, (nb + 1) * sizeof *pcnt);
	uint32_t nedges = 0;
	for (uint32_t i = 0; i < c->nreach; i++) {
		uint32_t b = c->rpo[i];
		const struct ir_block *bb = &f->blocks[b];
		if (!bb->n)
			continue;
		const struct ir_insn *term = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < term->nsucc; k++) {
			uint32_t s = term->succ[k];
			if (s < nb) {
				pcnt[s]++;
				nedges++;
			}
		}
	}
	c->pred_off = arena_alloc(tmp, (nb + 1) * sizeof *c->pred_off);
	c->preds = arena_alloc(tmp, (nedges + 1) * sizeof *c->preds);
	uint32_t off = 0;
	for (uint32_t b = 0; b < nb; b++) {
		c->pred_off[b] = off;
		off += pcnt[b];
		pcnt[b] = 0;
	}
	c->pred_off[nb] = off;
	for (uint32_t i = 0; i < c->nreach; i++) {
		uint32_t b = c->rpo[i];
		const struct ir_block *bb = &f->blocks[b];
		if (!bb->n)
			continue;
		const struct ir_insn *term = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < term->nsucc; k++) {
			uint32_t s = term->succ[k];
			if (s < nb)
				c->preds[c->pred_off[s] + pcnt[s]++] = b;
		}
	}

	/* Cooper-Harvey-Kennedy iterative dominator algorithm. */
	c->idom[0] = 0;
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t i = 1; i < c->nreach; i++) {
			uint32_t b = c->rpo[i];
			uint32_t new_idom = IR_NONE;
			for (uint32_t p = c->pred_off[b]; p < c->pred_off[b + 1]; p++) {
				uint32_t pred = c->preds[p];
				if (c->idom[pred] == IR_NONE)
					continue;
				if (new_idom == IR_NONE)
					new_idom = pred;
				else
					new_idom = dom_intersect(c, pred, new_idom);
			}
			if (new_idom != IR_NONE && c->idom[b] != new_idom) {
				c->idom[b] = new_idom;
				changed = 1;
			}
		}
	}

	/* Discover natural loops from back-edges u -> h where dom(h, u).
	 * Multiple back-edges to the same header h merge into one loop. */
	c->loop_hdrs = arena_alloc(tmp, (nb + 1) * sizeof *c->loop_hdrs);
	c->loop_body = arena_alloc(tmp, (size_t)(nb + 1) * c->bw * sizeof *c->loop_body);
	uint32_t *wl = arena_alloc(tmp, nb * sizeof *wl);

	for (uint32_t i = 0; i < c->nreach; i++) {
		uint32_t u = c->rpo[i];
		const struct ir_block *bb = &f->blocks[u];
		if (!bb->n)
			continue;
		const struct ir_insn *term = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < term->nsucc; k++) {
			uint32_t h = term->succ[k];
			if (h >= nb || !dom_dominates(c, h, u))
				continue;
			int li = c->header_loop[h];
			if (li < 0) {
				li = (int)c->nloops++;
				c->header_loop[h] = li;
				c->loop_hdrs[li] = h;
				memset(c->loop_body + (size_t)li * c->bw, 0, c->bw * sizeof *c->loop_body);
				bs_set(c->loop_body + (size_t)li * c->bw, h);
			}
			uint64_t *body = c->loop_body + (size_t)li * c->bw;
			if (!bs_get(body, u)) {
				bs_set(body, u);
				uint32_t wtop = 0;
				wl[wtop++] = u;
				while (wtop) {
					uint32_t cur = wl[--wtop];
					for (uint32_t p = c->pred_off[cur]; p < c->pred_off[cur + 1]; p++) {
						uint32_t pred = c->preds[p];
						if (!bs_get(body, pred)) {
							bs_set(body, pred);
							wl[wtop++] = pred;
						}
					}
				}
			}
		}
	}

	/* Compute loop nesting depth per block. */
	for (uint32_t li = 0; li < c->nloops; li++) {
		const uint64_t *body = c->loop_body + (size_t)li * c->bw;
		for (uint32_t b = 0; b < nb; b++) {
			if (bs_get(body, b))
				c->depth[b]++;
		}
	}
}

/* ---- pure/invariant classification --------------------------------------- */

static int insn_is_pure(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_COPY:
	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_SHR:
	case IR_NEG:
	case IR_NOT:
	case IR_EQ:
	case IR_NE:
	case IR_LT:
	case IR_LE:
	case IR_GT:
	case IR_GE:
	case IR_CAST:
	case IR_OVF_ADD:
	case IR_OVF_SUB:
	case IR_OVF_MUL:
	case IR_ADDR:
	case IR_GLOBAL:
	case IR_FNADDR:
	case IR_FIELD:
	case IR_PAYLOAD:
	case IR_ELEM:
	case IR_MKSLICE:
		return 1;
	default:
		return 0;
	}
}

/* The length of a slice (a `[T]`, whose length is part of the reference
 * and cannot change): two of them of one register, none written between,
 * are one value. Not a growing or capped array's, whose length is in
 * memory a push changes. */
static int len_of_slice(const struct ir_func *f, const struct ir_insn *in)
{
	if (in->op != IR_LEN || in->n != 1 || in->a[0].kind != IRO_REG || in->a[0].reg >= f->nregs)
		return 0;
	const struct type *t = f->regs[in->a[0].reg].ty;
	return t && t->kind == TY_REF && t->a && t->a->kind == TY_ARRAY && t->a->sub == ARR_FROZEN;
}

/* A machine integer: no byte order, a width of at most 64 bits. */
static int plain_int(const struct type *t)
{
	if (t && t->kind == TY_BITS)
		t = t->a;
	return t && t->kind == TY_INT && t->bits > 0 && t->bits <= 64 &&
	       !(t->flags & (INT_ENDIAN | INT_VAR));
}

/* ---- Pass 1: Simple LICM ------------------------------------------------- */

/* Is r read only as the address of loads and stores (where an address a
 * constant away folds into the access)? An element at a register index of
 * it reads it as a base it cannot fold. */
static int only_accessed(const struct ir_func *f, uint32_t r)
{
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg == r &&
				    !(k == 0 && (in->op == IR_LOAD || in->op == IR_STORE)))
					return 0;
			if (in->sret == r)
				return 0;
		}
	return 1;
}

/* An address a constant away from another (a field, an element at an
 * immediate index, a slot's) or an immediate: one instruction where it is
 * used, nothing once the selector folds it into a load's or store's
 * offset (docs/host.md §17). Hoisted, it would hold a register across the
 * whole loop, or a spill slot reloaded at every use. */
static int folds_into_access(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_FIELD:
	case IR_ADDR:
		return 1;
	case IR_ELEM:
		return in->n > 1 && in->a[1].kind == IRO_IMM;
	case IR_COPY:
		return in->n == 1 && in->a[0].kind == IRO_IMM;
	default:
		return 0;
	}
}

/* Compute definite-definition sets (matching ir.c check_defs) and backward
 * liveness (live_in[b]) so LICM never violates defined-before-use or clobbers
 * a live-in value in phi-free IR. */
static void compute_def_and_live(arena *tmp, const struct ir_func *f, const struct cfg_info *c,
				 uint64_t **out_def_out, uint64_t **out_live_in)
{
	uint32_t nb = f->nblocks, nr = f->nregs;
	uint32_t rw = bs_words(nr ? nr : 1);

	uint64_t *def_in = arena_alloc(tmp, (size_t)nb * rw * sizeof *def_in);
	uint64_t *def_out = arena_alloc(tmp, (size_t)nb * rw * sizeof *def_out);
	uint64_t *gen = arena_alloc(tmp, (size_t)nb * rw * sizeof *gen);
	uint64_t *use_b = arena_alloc(tmp, (size_t)nb * rw * sizeof *use_b);
	uint64_t *def_b = arena_alloc(tmp, (size_t)nb * rw * sizeof *def_b);
	uint64_t *live_in = arena_alloc(tmp, (size_t)nb * rw * sizeof *live_in);
	uint64_t *live_out = arena_alloc(tmp, (size_t)nb * rw * sizeof *live_out);

	memset(gen, 0, (size_t)nb * rw * sizeof *gen);
	memset(use_b, 0, (size_t)nb * rw * sizeof *use_b);
	memset(def_b, 0, (size_t)nb * rw * sizeof *def_b);
	memset(live_in, 0, (size_t)nb * rw * sizeof *live_in);
	memset(live_out, 0, (size_t)nb * rw * sizeof *live_out);

	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		uint64_t *gb = gen + (size_t)b * rw;
		uint64_t *ub = use_b + (size_t)b * rw;
		uint64_t *db = def_b + (size_t)b * rw;
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			for (uint32_t k = 0; k < in->n; k++) {
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr) {
					uint32_t r = in->a[k].reg;
					if (!bs_get(db, r))
						bs_set(ub, r);
				}
			}
			if (in->sret != IR_NONE && in->sret < nr && !bs_get(db, in->sret))
				bs_set(ub, in->sret);
			if (in->dst != IR_NONE && in->dst < nr) {
				bs_set(gb, in->dst);
				bs_set(db, in->dst);
			}
		}
	}

	/* Forward must-def analysis. */
	for (uint32_t b = 0; b < nb; b++) {
		uint64_t *di = def_in + (size_t)b * rw;
		uint64_t *dout = def_out + (size_t)b * rw;
		uint64_t *gb = gen + (size_t)b * rw;
		if (b == 0) {
			memset(di, 0, rw * sizeof *di);
			for (uint32_t r = 0; r < f->nparams && r < nr; r++)
				bs_set(di, r);
			for (uint32_t w = 0; w < rw; w++)
				dout[w] = di[w] | gb[w];
		} else {
			memset(di, 0xFF, rw * sizeof *di);
			memset(dout, 0xFF, rw * sizeof *dout);
		}
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t i = 1; i < c->nreach; i++) {
			uint32_t b = c->rpo[i];
			uint64_t *di = def_in + (size_t)b * rw;
			uint64_t *dout = def_out + (size_t)b * rw;
			uint64_t *gb = gen + (size_t)b * rw;
			for (uint32_t w = 0; w < rw; w++) {
				uint64_t v = ~UINT64_C(0);
				for (uint32_t p = c->pred_off[b]; p < c->pred_off[b + 1]; p++) {
					uint32_t pred = c->preds[p];
					v &= def_out[(size_t)pred * rw + w];
				}
				di[w] = v;
				uint64_t nv = v | gb[w];
				if (nv != dout[w]) {
					dout[w] = nv;
					changed = 1;
				}
			}
		}
	}

	/* Backward liveness analysis. */
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t ri = c->nreach; ri-- > 0;) {
			uint32_t b = c->rpo[ri];
			const struct ir_block *bb = &f->blocks[b];
			uint64_t *lo = live_out + (size_t)b * rw;
			uint64_t *li = live_in + (size_t)b * rw;
			uint64_t *ub = use_b + (size_t)b * rw;
			uint64_t *db = def_b + (size_t)b * rw;
			for (uint32_t w = 0; w < rw; w++)
				lo[w] = 0;
			if (bb->n) {
				const struct ir_insn *term = &bb->ins[bb->n - 1];
				for (uint32_t k = 0; k < term->nsucc; k++) {
					uint32_t s = term->succ[k];
					if (s < nb) {
						const uint64_t *sli = live_in + (size_t)s * rw;
						for (uint32_t w = 0; w < rw; w++)
							lo[w] |= sli[w];
					}
				}
			}
			for (uint32_t w = 0; w < rw; w++) {
				uint64_t nv = ub[w] | (lo[w] & ~db[w]);
				if (nv != li[w]) {
					li[w] = nv;
					changed = 1;
				}
			}
		}
	}

	*out_def_out = def_out;
	*out_live_in = live_in;
}

static void block_insert_before_term(struct ir_program *ir, struct ir_block *bb,
				     const struct ir_insn *in)
{
	if (bb->n == bb->cap) {
		uint32_t cap = bb->cap ? bb->cap * 2u : 8u;
		struct ir_insn *ni = arena_alloc(&ir->a, cap * sizeof *ni);
		if (bb->n)
			memcpy(ni, bb->ins, bb->n * sizeof *ni);
		bb->ins = ni;
		bb->cap = cap;
	}
	/* Move terminator down by 1 and place hoisted instruction right before it. */
	bb->ins[bb->n] = bb->ins[bb->n - 1];
	bb->ins[bb->n - 1] = *in;
	bb->n++;
}

/* `len p` of a slice, or of a capacity array whose length nothing in the
 * loop may change (docs/passes.md §5.1): the same value on every
 * iteration, and p, a reference, is valid wherever it is defined, so
 * reading it before the loop is safe even when the loop runs no
 * iteration. */
static int licm_len(const struct ir_func *f, const struct opt_roots *R, const uint64_t *body,
		    const struct ir_insn *in)
{
	if (in->op != IR_LEN || in->n != 1 || in->a[0].kind != IRO_REG || in->a[0].reg >= f->nregs)
		return 0;
	uint32_t p = in->a[0].reg;
	const struct type *t = f->regs[p].ty;
	if (!t || t->kind != TY_REF || !t->a || t->a->kind != TY_ARRAY)
		return 0;
	if (t->a->sub == ARR_FROZEN)
		return 1;
	if (t->a->sub != ARR_CAP || !opt_roots_stable(R, p))
		return 0;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		if (!bs_get(body, b))
			continue;
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (opt_len_kill(R, &f->blocks[b].ins[i], p))
				return 0;
	}
	return 1;
}

/* in placed at index at of bb (what was there and after moves down) */
static void block_insert_at(struct ir_program *ir, struct ir_block *bb, uint32_t at,
			    const struct ir_insn *in)
{
	if (bb->n == bb->cap) {
		uint32_t cap = bb->cap ? bb->cap * 2u : 8u;
		struct ir_insn *ni = arena_alloc(&ir->a, cap * sizeof *ni);
		if (bb->n)
			memcpy(ni, bb->ins, bb->n * sizeof *ni);
		bb->ins = ni;
		bb->cap = cap;
	}
	memmove(&bb->ins[at + 1], &bb->ins[at], (bb->n - at) * sizeof *bb->ins);
	bb->ins[at] = *in;
	bb->n++;
}

static void pass_licm(struct ir_program *ir, struct ir_func *f)
{
	if (f->nblocks < 2 || !f->nregs)
		return;

	arena tmp = {0};
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	if (!c.nloops) {
		arena_free(&tmp);
		return;
	}

	uint32_t nr = f->nregs;
	uint32_t rw = bs_words(nr);
	uint64_t *def_out = NULL, *live_in = NULL;
	compute_def_and_live(&tmp, f, &c, &def_out, &live_in);

	uint32_t *defs_in_loop = arena_alloc(&tmp, nr * sizeof *defs_in_loop);
	struct opt_roots R;
	opt_roots_build(&tmp, ir, f, &R);

	for (uint32_t li = 0; li < c.nloops; li++) {
		uint32_t h = c.loop_hdrs[li];
		if (h == 0)
			continue;
		const uint64_t *body = c.loop_body + (size_t)li * c.bw;

		/* Find a unique non-loop predecessor `pre` that unconditionally
		 * branches only to `h`. */
		uint32_t pre = IR_NONE;
		uint32_t nout_preds = 0;
		for (uint32_t p = c.pred_off[h]; p < c.pred_off[h + 1]; p++) {
			uint32_t pred = c.preds[p];
			if (!bs_get(body, pred)) {
				pre = pred;
				nout_preds++;
			}
		}
		if (nout_preds != 1 || pre == IR_NONE)
			continue;
		struct ir_block *pre_bb = &f->blocks[pre];
		if (!pre_bb->n)
			continue;
		const struct ir_insn *pre_term = &pre_bb->ins[pre_bb->n - 1];
		if (pre_term->op != IR_BR || pre_term->nsucc != 1 || pre_term->succ[0] != h)
			continue;

		/* Count definitions of each register inside the loop. */
		memset(defs_in_loop, 0, nr * sizeof *defs_in_loop);
		for (uint32_t b = 0; b < f->nblocks; b++) {
			if (!bs_get(body, b))
				continue;
			const struct ir_block *bb = &f->blocks[b];
			for (uint32_t i = 0; i < bb->n; i++) {
				uint32_t d = bb->ins[i].dst;
				if (d != IR_NONE && d < nr)
					defs_in_loop[d]++;
			}
		}

		/* Iterate to hoist chains of invariant instructions out of the
		 * loop's blocks. From the header `h`: since `h` dominates every
		 * block and exit in the loop, hoisting from `h` into `pre` is
		 * guaranteed safe whenever dst is not live-in at `h`, defined
		 * once in L, and not read in `h` before its def. From any other
		 * block of L the same holds for an instruction that cannot trap
		 * (insn_is_pure): run in `pre` it computes what it computes in
		 * the loop, and when dst is not live-in at `h` no read of dst in
		 * or after the loop can see a value from before the loop. */
		uint64_t *pre_defs = def_out + (size_t)pre * rw;
		const uint64_t *hdr_live = live_in + (size_t)h * rw;

		for (int changed = 1; changed;) {
			changed = 0;
			for (uint32_t hb = 0; hb < f->nblocks && !changed; hb++) {
			if (!bs_get(body, hb))
				continue;
			struct ir_block *hbb = &f->blocks[hb];
			for (uint32_t i = 0; i + 1 < hbb->n; i++) {
				struct ir_insn *in = &hbb->ins[i];
				if (!(insn_is_pure(in) || licm_len(f, &R, body, in)) || in->dst == IR_NONE ||
				    in->dst >= nr ||
				    (folds_into_access(in) && only_accessed(f, in->dst)))
					continue;
				uint32_t d = in->dst;
				if (defs_in_loop[d] != 1)
					continue;
				if (bs_get(hdr_live, d))
					continue;
				/* Verify d is not used earlier in hbb. */
				int used_before = 0;
				for (uint32_t prev = 0; prev < i && !used_before; prev++) {
					const struct ir_insn *pi = &hbb->ins[prev];
					for (uint32_t k = 0; k < pi->n; k++) {
						if (pi->a[k].kind == IRO_REG && pi->a[k].reg == d)
							used_before = 1;
					}
					if (pi->sret == d)
						used_before = 1;
				}
				if (used_before)
					continue;
				/* Verify all register operands are loop-invariant and
				 * definitely defined at the end of `pre`. */
				int inv = 1;
				for (uint32_t k = 0; k < in->n && inv; k++) {
					if (in->a[k].kind != IRO_REG)
						continue;
					uint32_t r = in->a[k].reg;
					if (r >= nr || defs_in_loop[r] != 0 || !bs_get(pre_defs, r))
						inv = 0;
				}
				if (!inv)
					continue;

				/* Hoist `in` into `pre` before its BR terminator. */
				struct ir_insn hoisted = *in;
				block_insert_before_term(ir, pre_bb, &hoisted);
				/* Remove from `hbb`. */
				memmove(&hbb->ins[i], &hbb->ins[i + 1], (hbb->n - 1 - i) * sizeof *hbb->ins);
				hbb->n--;
				defs_in_loop[d] = 0;
				bs_set(pre_defs, d);
				changed = 1;
				break;
			}
			}
		}
	}

	arena_free(&tmp);
}

/* ---- Pass 0: branches on what a path already knows ---------------------- */

#define THREAD_MAX_COPIES 4u    /* copies a test block may have to be copied along an edge */
#define THREAD_MAX_NEW 4096u    /* blocks the pass may add to, or copy into, one function */

/* A block of copies (of a register or an immediate) ending in a cbr on a
 * register: what `a || b` and `a && b` lower to where they meet, the
 * boolean each half set tested again. */
static int is_test_block(const struct ir_block *bb)
{
	if (bb->n < 1 || bb->n > THREAD_MAX_COPIES + 1u)
		return 0;
	const struct ir_insn *t = &bb->ins[bb->n - 1];
	if (t->op != IR_CBR || t->nsucc != 2 || t->n != 1 || t->a[0].kind != IRO_REG)
		return 0;
	for (uint32_t i = 0; i + 1 < bb->n; i++) {
		const struct ir_insn *in = &bb->ins[i];
		if (in->op != IR_COPY || in->n != 1 || in->dst == IR_NONE || in->sret != IR_NONE)
			return 0;
	}
	return 1;
}

/* Known constants: a register's value, or none (a small list: the facts
 * along one edge). */
struct tfacts {
	uint32_t n;
	uint32_t reg[THREAD_MAX_COPIES + 2u];
	int64_t val[THREAD_MAX_COPIES + 2u];
};

static int tf_get(const struct tfacts *F, uint32_t r, int64_t *v)
{
	for (uint32_t i = F->n; i-- > 0;)
		if (F->reg[i] == r) {
			*v = F->val[i];
			return 1;
		}
	return 0;
}

static void tf_kill(struct tfacts *F, uint32_t r)
{
	for (uint32_t i = 0; i < F->n; i++)
		if (F->reg[i] == r) {
			F->reg[i] = F->reg[--F->n];
			F->val[i] = F->val[F->n];
			i--;
		}
}

static void tf_set(struct tfacts *F, uint32_t r, int64_t v)
{
	tf_kill(F, r);
	if (F->n < THREAD_MAX_COPIES + 2u) {
		F->reg[F->n] = r;
		F->val[F->n++] = v;
	}
}

/* The constants a block leaves in registers it writes last with a copy of
 * an immediate (the blocks this pass makes end so). */
static void tf_of_block(const struct ir_block *bb, struct tfacts *F)
{
	F->n = 0;
	for (uint32_t i = 0; i + 1 < bb->n; i++) {
		const struct ir_insn *in = &bb->ins[i];
		if (in->dst == IR_NONE)
			continue;
		if (in->op == IR_COPY && in->n == 1 && in->a[0].kind == IRO_IMM)
			tf_set(F, in->dst, in->a[0].imm);
		else if (in->op == IR_COPY && in->n == 1 && in->a[0].kind == IRO_REG) {
			int64_t v;
			if (tf_get(F, in->a[0].reg, &v))
				tf_set(F, in->dst, v);
			else
				tf_kill(F, in->dst);
		} else
			tf_kill(F, in->dst);
	}
}

/* Test block bb run with the facts F: 1 and the arm (0 or 1) when its
 * branch is decided. F is updated by its copies. */
static int tf_decide(const struct ir_block *bb, struct tfacts *F, uint32_t *arm)
{
	for (uint32_t i = 0; i + 1 < bb->n; i++) {
		const struct ir_insn *in = &bb->ins[i];
		int64_t v;
		if (in->a[0].kind == IRO_IMM)
			tf_set(F, in->dst, in->a[0].imm);
		else if (tf_get(F, in->a[0].reg, &v))
			tf_set(F, in->dst, v);
		else
			tf_kill(F, in->dst);
	}
	int64_t c;
	if (!tf_get(F, bb->ins[bb->n - 1].a[0].reg, &c))
		return 0;
	*arm = c != 0 ? 0u : 1u;
	return 1;
}

/* Live registers at each block's entry, by the usual backward fixed
 * point over the blocks there are now (one bit per register). NULL when
 * the sets would be too large (THREAD_MAX_LIVE_BITS). */
#define THREAD_MAX_LIVE_BITS (1u << 26)

static uint64_t *thread_live(arena *tmp, const struct ir_func *f, uint32_t rw)
{
	uint32_t nb = f->nblocks;
	if ((uint64_t)nb * rw * 64u > THREAD_MAX_LIVE_BITS)
		return NULL;
	size_t sz = (size_t)nb * rw * sizeof(uint64_t);
	uint64_t *use = arena_alloc(tmp, sz), *def = arena_alloc(tmp, sz), *in = arena_alloc(tmp, sz);
	memset(use, 0, sz);
	memset(def, 0, sz);
	memset(in, 0, sz);
	for (uint32_t b = 0; b < nb; b++) {
		uint64_t *u = use + (size_t)b * rw, *d = def + (size_t)b * rw;
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < x->n; k++)
				if (x->a[k].kind == IRO_REG && x->a[k].reg < f->nregs && !bs_get(d, x->a[k].reg))
					bs_set(u, x->a[k].reg);
			if (x->sret != IR_NONE && x->sret < f->nregs && !bs_get(d, x->sret))
				bs_set(u, x->sret);
			if (x->dst != IR_NONE && x->dst < f->nregs)
				bs_set(d, x->dst);
		}
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = nb; b-- > 0;) {
			const struct ir_block *bb = &f->blocks[b];
			const struct ir_insn *t = bb->n ? &bb->ins[bb->n - 1] : NULL;
			uint64_t *li = in + (size_t)b * rw;
			for (uint32_t w = 0; w < rw; w++) {
				uint64_t out = 0;
				if (t && (ir_op_flags(t->op) & IR_TERM))
					for (uint32_t k = 0; k < t->nsucc; k++)
						if (t->succ[k] < nb)
							out |= in[(size_t)t->succ[k] * rw + w];
				uint64_t v = use[(size_t)b * rw + w] | (out & ~def[(size_t)b * rw + w]);
				if (v != li[w]) {
					li[w] = v;
					changed = 1;
				}
			}
		}
	}
	return in;
}

/* Appends test block src's copies to block dst (whose terminator was taken
 * off), run with the facts F that hold on the way in: a source F knows is
 * its constant, a source an earlier copy wrote is what that copy read; then
 * a br to `to`, or (`to` IR_NONE) src's cbr on what its register holds.
 * Only the copies whose register the targets read are kept (live: entry
 * sets of the blocks there were; a block made since is never a target),
 * unless a copy writes what an earlier one read, when all are kept as
 * they are. */
static void thread_emit(struct ir_program *ir, struct ir_func *f, uint32_t dst, uint32_t src,
			uint32_t to, const struct tfacts *F0, const uint64_t *live, uint32_t rw,
			uint32_t nlive)
{
	const struct ir_block *sb = &f->blocks[src];
	uint32_t n = sb->n;
	struct ir_insn ins[THREAD_MAX_COPIES + 1u];
	struct ir_opnd opnd[THREAD_MAX_COPIES + 1u];
	memcpy(ins, sb->ins, n * sizeof *ins);
	struct tfacts F = *F0;
	int plain = 0;
	for (uint32_t i = 0; i + 1 < n; i++)
		for (uint32_t j = 0; j < i; j++)
			if (ins[j].a[0].kind == IRO_REG && ins[j].a[0].reg == ins[i].dst)
				plain = 1;
	for (uint32_t i = 0; i < n; i++) {
		opnd[i] = ins[i].a[0];
		ins[i].a = &opnd[i];
		if (plain || opnd[i].kind != IRO_REG)
			continue;
		int64_t v;
		uint32_t j = i;
		while (j-- > 0)   /* an earlier copy of the sequence wrote it */
			if (ins[j].dst == opnd[i].reg)
				break;
		if (j != UINT32_MAX)
			opnd[i] = opnd[j];
		else if (tf_get(&F, opnd[i].reg, &v) && i + 1 < n) {
			opnd[i].kind = IRO_IMM;
			opnd[i].imm = v;
		}
	}
	uint32_t succ[2];
	struct ir_insn t = ins[n - 1];
	if (to != IR_NONE) {
		succ[0] = to;
		t.op = IR_BR;
		t.n = 0;
		t.a = NULL;
		t.nsucc = 1;
	} else {
		succ[0] = t.succ[0];
		succ[1] = t.succ[1];
	}
	t.succ = succ;
	for (uint32_t i = 0; i + 1 < n; i++) {
		int keep = plain || !live;
		uint32_t d = ins[i].dst;
		for (uint32_t k = 0; k < t.nsucc && !keep; k++)
			keep = succ[k] >= nlive || bs_get(live + (size_t)succ[k] * rw, d);
		for (uint32_t j = i + 1; j + 1 < n && keep && !plain; j++)
			if (ins[j].dst == d)
				keep = 0;   /* written again before the end */
		if (keep)
			ir_append(ir, f, dst, &ins[i]);
	}
	ir_append(ir, f, dst, &t);
}

/* `a || b` lowers to a boolean each half sets and a block where they meet
 * that tests it (and `a || b || c` to a chain of them), so a path on which
 * the first half held tests again what it knows, through copies and
 * branches the selector cannot see through (task 69 named it: jump
 * threading, docs/host.md §20). Along an edge whose source decides such a
 * test block (the edge of a cbr on the boolean: true or false; a block
 * this pass made, ending in copies of constants), the edge goes to a new
 * block of the test block's copies the targets still read, ending in a br
 * to the arm it takes; a block that ends in a br to a test block it does
 * not decide takes a copy of it, its cbr on the register the copies read,
 * so the half that computed the boolean branches on it at once. ir_prune
 * then drops what no edge reaches. */
static void pass_thread(struct ir_program *ir, struct ir_func *f)
{
	if (f->nblocks < 3 || !f->nregs)
		return;
	uint32_t added = 0, changed = 0, rw = bs_words(f->nregs);
	for (int again = 1; again && added < THREAD_MAX_NEW;) {
		again = 0;
		arena tmp = {0};
		uint32_t nb = f->nblocks;
		uint64_t *live = thread_live(&tmp, f, rw);
		if (!live) {
			arena_free(&tmp);
			break;
		}
		uint32_t *npred = arena_alloc(&tmp, nb * sizeof *npred);
		memset(npred, 0, nb * sizeof *npred);
		for (uint32_t b = 0; b < nb; b++) {
			const struct ir_block *bb = &f->blocks[b];
			if (!bb->n)
				continue;
			const struct ir_insn *t = &bb->ins[bb->n - 1];
			if (ir_op_flags(t->op) & IR_TERM)
				for (uint32_t k = 0; k < t->nsucc; k++)
					if (t->succ[k] < nb)
						npred[t->succ[k]]++;
		}
		for (uint32_t p = 0; p < nb && added < THREAD_MAX_NEW; p++) {
			struct ir_block *pb = &f->blocks[p];
			if (!pb->n)
				continue;
			struct ir_insn *t = &pb->ins[pb->n - 1];
			if (t->op == IR_BR && t->nsucc == 1) {
				uint32_t s = t->succ[0];
				if (s == p || s == 0 || s >= nb || npred[s] < 2 || !is_test_block(&f->blocks[s]))
					continue;
				struct tfacts F, E;
				tf_of_block(pb, &F);
				E = F;
				uint32_t arm;
				int known = tf_decide(&f->blocks[s], &E, &arm);
				uint32_t to = known ? f->blocks[s].ins[f->blocks[s].n - 1].succ[arm] : IR_NONE;
				pb->n--;   /* its br goes; the copy ends it */
				thread_emit(ir, f, p, s, to, &F, live, rw, nb);
				npred[s]--;
				added++;   /* bounds a chain of test blocks that decide each other */
				changed = again = 1;
				continue;
			}
			if (t->op != IR_CBR || t->nsucc != 2 || t->n != 1 || t->a[0].kind != IRO_REG ||
			    t->succ[0] == t->succ[1])
				continue;
			uint32_t c = t->a[0].reg;
			const struct type *ct = c < f->nregs ? f->regs[c].ty : NULL;
			for (uint32_t k = 0; k < 2 && added < THREAD_MAX_NEW; k++) {
				uint32_t s = t->succ[k];
				if (s == p || s == 0 || s >= nb || !is_test_block(&f->blocks[s]))
					continue;
				if (k == 0 && !(ct && ct->kind == TY_BOOL))
					continue;   /* true is 1 only for a bool */
				struct tfacts F, E;
				tf_of_block(pb, &F);
				tf_set(&F, c, k == 0 ? 1 : 0);
				E = F;
				uint32_t arm;
				if (!tf_decide(&f->blocks[s], &E, &arm))
					continue;
				uint32_t to = f->blocks[s].ins[f->blocks[s].n - 1].succ[arm];
				uint32_t nbk = ir_block_new(ir, f);
				thread_emit(ir, f, nbk, s, to, &F, live, rw, nb);
				pb = &f->blocks[p];   /* the array may have moved */
				t = &pb->ins[pb->n - 1];
				t->succ[k] = nbk;
				added++;
				changed = again = 1;
			}
		}
		arena_free(&tmp);
	}
	if (!changed)
		return;
	ir_prune(ir, f);
	/* the copies no path reads now (each test block's boolean, on the
	 * paths that no longer test it) */
	arena tmp = {0};
	uint64_t *live = thread_live(&tmp, f, rw);
	uint64_t *cur = arena_alloc(&tmp, rw * sizeof *cur);
	for (uint32_t b = 0; live && b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		if (!bb->n)
			continue;
		const struct ir_insn *t = &bb->ins[bb->n - 1];
		memset(cur, 0, rw * sizeof *cur);
		if (ir_op_flags(t->op) & IR_TERM)
			for (uint32_t k = 0; k < t->nsucc; k++)
				for (uint32_t w = 0; w < rw && t->succ[k] < f->nblocks; w++)
					cur[w] |= live[(size_t)t->succ[k] * rw + w];
		for (uint32_t i = bb->n; i-- > 0;) {
			const struct ir_insn *x = &bb->ins[i];
			if (x->op == IR_COPY && x->dst != IR_NONE && x->dst < f->nregs && !bs_get(cur, x->dst)) {
				memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
				bb->n--;
				continue;
			}
			if (x->dst != IR_NONE && x->dst < f->nregs)
				bs_clr(cur, x->dst);
			for (uint32_t k = 0; k < x->n; k++)
				if (x->a[k].kind == IRO_REG && x->a[k].reg < f->nregs)
					bs_set(cur, x->a[k].reg);
			if (x->sret != IR_NONE && x->sret < f->nregs)
				bs_set(cur, x->sret);
		}
	}
	/* A comparison right before the cbr that reads it, its boolean read
	 * nowhere after: a register of its own, so that the selector's
	 * compare-and-branch (one use) sees it, where the copies made the
	 * boolean the result of several comparisons. */
	for (uint32_t b = 0; live && b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		if (bb->n < 2)
			continue;
		struct ir_insn *t = &bb->ins[bb->n - 1], *c = &bb->ins[bb->n - 2];
		if (t->op != IR_CBR || t->n != 1 || t->a[0].kind != IRO_REG || !(ir_op_flags(c->op) & IR_CMP) ||
		    c->dst != t->a[0].reg || c->dst >= f->nregs)
			continue;
		int read = 0;
		for (uint32_t k = 0; k < c->n; k++)
			read |= c->a[k].kind == IRO_REG && c->a[k].reg == c->dst;
		for (uint32_t k = 0; k < t->nsucc; k++)
			read |= t->succ[k] < f->nblocks && bs_get(live + (size_t)t->succ[k] * rw, c->dst);
		if (read)
			continue;
		uint32_t r = ir_reg_new(ir, f, f->regs[c->dst].ty, NULL);
		bb = &f->blocks[b];
		bb->ins[bb->n - 2].dst = r;
		bb->ins[bb->n - 1].a[0].reg = r;
	}
	arena_free(&tmp);
}

/* ---- Pass 2: Loop-nesting block layout ----------------------------------- */

static int is_trap_block(const struct ir_func *f, uint32_t b)
{
	const struct ir_block *bb = &f->blocks[b];
	return bb->n > 0 && bb->ins[bb->n - 1].op == IR_TRAP;
}

static void pass_layout(struct ir_func *f)
{
	uint32_t nb = f->nblocks;
	if (nb <= 2)
		return;

	arena tmp = {0};
	struct cfg_info c;
	cfg_build(&tmp, f, &c);

	/* Mark blocks that unconditionally lead only to traps as cold. */
	uint8_t *cold = arena_alloc(&tmp, nb);
	memset(cold, 0, nb);
	for (uint32_t b = 0; b < nb; b++) {
		if (is_trap_block(f, b))
			cold[b] = 1;
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 1; b < nb; b++) {
			if (cold[b])
				continue;
			const struct ir_block *bb = &f->blocks[b];
			if (!bb->n)
				continue;
			const struct ir_insn *term = &bb->ins[bb->n - 1];
			if (term->nsucc == 0)
				continue;
			int all_cold = 1;
			for (uint32_t k = 0; k < term->nsucc; k++) {
				uint32_t s = term->succ[k];
				if (s >= nb || !cold[s])
					all_cold = 0;
			}
			if (all_cold) {
				cold[b] = 1;
				changed = 1;
			}
		}
	}

	/* Greedy loop-aware trace layout:
	 *  - Block 0 is always placed first.
	 *  - While advancing from current block `cur`, prefer an unplaced
	 *    non-cold successor at the highest loop nesting depth (staying
	 *    inside the current loop whenever possible, preferring fallthrough
	 *    of hot edges over cold exits/traps).
	 *  - When no unplaced successor is available, pick the next unplaced
	 *    non-cold block: first any unplaced block inside the same loop(s)
	 *    as `cur` (highest depth first, then RPO order), else the earliest
	 *    unplaced non-cold block in RPO order.
	 *  - Place all cold blocks at the very end (preserving RPO order), then
	 *    any unreachable blocks (if any remain). */
	uint8_t *placed = arena_alloc(&tmp, nb);
	memset(placed, 0, nb);
	uint32_t *order = arena_alloc(&tmp, nb * sizeof *order);
	uint32_t norder = 0;

	order[norder++] = 0;
	placed[0] = 1;

	while (norder < c.nreach) {
		uint32_t cur = order[norder - 1];
		uint32_t best = IR_NONE;
		const struct ir_block *bb = &f->blocks[cur];

		/* 1. Try hot successors of `cur`. */
		if (bb->n) {
			const struct ir_insn *term = &bb->ins[bb->n - 1];
			int best_score = -1;
			for (uint32_t k = 0; k < term->nsucc; k++) {
				uint32_t s = term->succ[k];
				if (s >= nb || placed[s] || cold[s])
					continue;
				int score = (int)c.depth[s] * 16;
				if (c.depth[s] >= c.depth[cur])
					score += 8;
				/* Slight preference for fallthrough / first arm when equal. */
				score += (k == 0) ? 2 : 1;
				if (score > best_score) {
					best_score = score;
					best = s;
				}
			}
		}

		/* 2. If `cur` is inside a loop, stay contiguous within the innermost
		 *    loop containing `cur` before leaving it. */
		if (best == IR_NONE && c.depth[cur] > 0) {
			uint32_t best_depth = 0;
			for (uint32_t i = 0; i < c.nreach; i++) {
				uint32_t cand = c.rpo[i];
				if (placed[cand] || cold[cand])
					continue;
				/* Check if cand shares any loop with cur. */
				int shared = 0;
				for (uint32_t li = 0; li < c.nloops; li++) {
					const uint64_t *body = c.loop_body + (size_t)li * c.bw;
					if (bs_get(body, cur) && bs_get(body, cand)) {
						shared = 1;
						break;
					}
				}
				if (shared && (best == IR_NONE || c.depth[cand] > best_depth)) {
					best = cand;
					best_depth = c.depth[cand];
				}
			}
		}

		/* 3. Next unplaced non-cold reachable block in RPO order. */
		if (best == IR_NONE) {
			for (uint32_t i = 0; i < c.nreach; i++) {
				uint32_t cand = c.rpo[i];
				if (!placed[cand] && !cold[cand]) {
					best = cand;
					break;
				}
			}
		}

		/* 4. Cold reachable blocks at the end. */
		if (best == IR_NONE) {
			for (uint32_t i = 0; i < c.nreach; i++) {
				uint32_t cand = c.rpo[i];
				if (!placed[cand]) {
					best = cand;
					break;
				}
			}
		}

		if (best == IR_NONE)
			break;
		order[norder++] = best;
		placed[best] = 1;
	}

	/* Append any unreachable blocks at the end so block count stays identical. */
	for (uint32_t b = 0; b < nb; b++) {
		if (!placed[b]) {
			order[norder++] = b;
			placed[b] = 1;
		}
	}

	/* Check if order actually changed. */
	int changed = 0;
	for (uint32_t i = 0; i < nb; i++) {
		if (order[i] != i) {
			changed = 1;
			break;
		}
	}
	if (!changed) {
		arena_free(&tmp);
		return;
	}

	uint32_t *old_to_new = arena_alloc(&tmp, nb * sizeof *old_to_new);
	struct ir_block *new_blocks = arena_alloc(&tmp, nb * sizeof *new_blocks);
	for (uint32_t i = 0; i < nb; i++) {
		old_to_new[order[i]] = i;
		new_blocks[i] = f->blocks[order[i]];
	}
	memcpy(f->blocks, new_blocks, nb * sizeof *new_blocks);

	for (uint32_t b = 0; b < nb; b++) {
		struct ir_block *bb = &f->blocks[b];
		if (!bb->n)
			continue;
		struct ir_insn *term = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < term->nsucc; k++) {
			if (term->succ[k] < nb)
				term->succ[k] = old_to_new[term->succ[k]];
		}
	}

	arena_free(&tmp);
}

/* ---- Pass 3: Register-pressure-aware local instruction scheduling -------- */

#define SCHED_MAX_WIN 64u

static int is_sched_barrier(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_CALL:
	case IR_INTRINSIC:
	case IR_CHECK_ADD:
	case IR_CHECK_SUB:
	case IR_CHECK_MUL:
	case IR_CHECK_DIV:
	case IR_CHECK_NEG:
	case IR_CHECK_SHIFT:
	case IR_CHECK_LT:
	case IR_CHECK_LE:
	case IR_DIV:
	case IR_REM:
	case IR_FIELD_RMW:
	case IR_ISR_ENTER:
	case IR_MEMCPY:
	case IR_FILL:
	case IR_STORE:
	case IR_SET_LEN:
	case IR_SET_TAG:
	case IR_LOAD:
	case IR_GET_TAG:
	case IR_LEN:
		return 1;
	default:
		return !insn_is_pure(in);
	}
}

static int is_remat_like(const struct ir_insn *in)
{
	if (in->op == IR_ADDR || in->op == IR_GLOBAL || in->op == IR_FNADDR)
		return 1;
	if (in->op == IR_COPY && in->n == 1 && in->a[0].kind == IRO_IMM)
		return 1;
	return 0;
}

static int insn_reads_reg(const struct ir_insn *in, uint32_t r)
{
	for (uint32_t k = 0; k < in->n; k++) {
		if (in->a[k].kind == IRO_REG && in->a[k].reg == r)
			return 1;
	}
	return in->sret == r;
}

static void schedule_window(struct ir_insn *win, uint32_t wlen, uint32_t nr,
			    const uint64_t *live_after)
{
	if (wlen <= 2)
		return;

	/* Dependency bitmatrix: succ_mask[i] has bit j set if i must precede j. */
	uint64_t succ_mask[SCHED_MAX_WIN];
	uint32_t indeg[SCHED_MAX_WIN];
	uint8_t done[SCHED_MAX_WIN];
	struct ir_insn out[SCHED_MAX_WIN];

	memset(succ_mask, 0, wlen * sizeof *succ_mask);
	memset(indeg, 0, wlen * sizeof *indeg);
	memset(done, 0, wlen);

	for (uint32_t i = 0; i < wlen; i++) {
		uint32_t di = win[i].dst;
		for (uint32_t j = i + 1; j < wlen; j++) {
			uint32_t dj = win[j].dst;
			int dep = 0;
			/* RAW: i writes, j reads */
			if (di != IR_NONE && insn_reads_reg(&win[j], di))
				dep = 1;
			/* WAW: i writes, j writes same reg */
			if (!dep && di != IR_NONE && dj == di)
				dep = 1;
			/* WAR: i reads, j writes */
			if (!dep && dj != IR_NONE && insn_reads_reg(&win[i], dj))
				dep = 1;
			if (dep) {
				succ_mask[i] |= UINT64_C(1) << j;
				indeg[j]++;
			}
		}
	}

	/* Collect distinct registers referenced in this window (bounded by ~3*wlen)
	 * so we can track remaining uses cleanly in O(wlen) without huge arrays. */
	uint32_t wregs[SCHED_MAX_WIN * 4];
	uint32_t rem_uses[SCHED_MAX_WIN * 4];
	uint32_t nwregs = 0;

	for (uint32_t i = 0; i < wlen; i++) {
		for (uint32_t k = 0; k < win[i].n; k++) {
			if (win[i].a[k].kind != IRO_REG)
				continue;
			uint32_t r = win[i].a[k].reg;
			if (r >= nr)
				continue;
			uint32_t idx = nwregs;
			for (uint32_t m = 0; m < nwregs; m++) {
				if (wregs[m] == r) {
					idx = m;
					break;
				}
			}
			if (idx == nwregs && nwregs < SCHED_MAX_WIN * 4) {
				wregs[nwregs] = r;
				rem_uses[nwregs] = live_after && bs_get(live_after, r) ? 1u : 0u;
				nwregs++;
			}
			if (idx < nwregs)
				rem_uses[idx]++;
		}
	}

	for (uint32_t step = 0; step < wlen; step++) {
		uint32_t pick = IR_NONE;
		int best_cost = 1000000;
		for (uint32_t i = 0; i < wlen; i++) {
			if (done[i] || indeg[i] != 0)
				continue;
			/* Estimate register pressure delta for scheduling `i` now. */
			int kills = 0;
			uint32_t seen[8];
			uint32_t nseen = 0;
			for (uint32_t k = 0; k < win[i].n; k++) {
				if (win[i].a[k].kind != IRO_REG)
					continue;
				uint32_t r = win[i].a[k].reg;
				int dup = 0;
				for (uint32_t s = 0; s < nseen; s++) {
					if (seen[s] == r) {
						dup = 1;
						break;
					}
				}
				if (dup)
					continue;
				if (nseen < 8)
					seen[nseen++] = r;
				uint32_t cnt_here = 0;
				for (uint32_t k2 = 0; k2 < win[i].n; k2++) {
					if (win[i].a[k2].kind == IRO_REG && win[i].a[k2].reg == r)
						cnt_here++;
				}
				for (uint32_t m = 0; m < nwregs; m++) {
					if (wregs[m] == r) {
						if (rem_uses[m] == cnt_here)
							kills++;
						break;
					}
				}
			}
			int defs = (win[i].dst != IR_NONE) ? 1 : 0;
			/* Lower cost is better: negative delta frees registers; delay
			 * zero-input constant/addr materializations until needed. */
			int cost = (defs - kills) * 4 + (is_remat_like(&win[i]) ? 2 : 0);
			if (pick == IR_NONE || cost < best_cost) {
				pick = i;
				best_cost = cost;
			}
		}
		if (pick == IR_NONE)
			return;
		done[pick] = 1;
		out[step] = win[pick];
		/* Decrement remaining uses of pick's operands. */
		for (uint32_t k = 0; k < win[pick].n; k++) {
			if (win[pick].a[k].kind != IRO_REG)
				continue;
			uint32_t r = win[pick].a[k].reg;
			for (uint32_t m = 0; m < nwregs; m++) {
				if (wregs[m] == r && rem_uses[m] > 0) {
					rem_uses[m]--;
					break;
				}
			}
		}
		uint64_t sm = succ_mask[pick];
		while (sm) {
			uint32_t j = (uint32_t)__builtin_ctzll(sm);
			sm &= sm - 1;
			indeg[j]--;
		}
	}

	memcpy(win, out, wlen * sizeof *out);
}

static void pass_schedule(struct ir_func *f)
{
	if (!f->nblocks || !f->nregs)
		return;

	arena tmp = {0};
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	uint64_t *def_out = NULL, *live_in = NULL;
	compute_def_and_live(&tmp, f, &c, &def_out, &live_in);

	uint32_t nr = f->nregs;
	uint32_t rw = bs_words(nr);
	uint64_t *live = arena_alloc(&tmp, rw * sizeof *live);

	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		if (bb->n <= 3)
			continue;

		/* Compute live-out of block b. */
		memset(live, 0, rw * sizeof *live);
		const struct ir_insn *term = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < term->nsucc; k++) {
			uint32_t s = term->succ[k];
			if (s < f->nblocks) {
				const uint64_t *sli = live_in + (size_t)s * rw;
				for (uint32_t w = 0; w < rw; w++)
					live[w] |= sli[w];
			}
		}
		/* Step backward through the terminator. */
		if (term->dst != IR_NONE && term->dst < nr)
			bs_clr(live, term->dst);
		for (uint32_t k = 0; k < term->n; k++) {
			if (term->a[k].kind == IRO_REG && term->a[k].reg < nr)
				bs_set(live, term->a[k].reg);
		}
		if (term->sret != IR_NONE && term->sret < nr)
			bs_set(live, term->sret);

		/* Walk backward across pure windows between barrier instructions. */
		uint32_t end = bb->n - 1;
		while (end > 0) {
			if (is_sched_barrier(&bb->ins[end - 1])) {
				const struct ir_insn *in = &bb->ins[end - 1];
				if (in->dst != IR_NONE && in->dst < nr)
					bs_clr(live, in->dst);
				for (uint32_t k = 0; k < in->n; k++) {
					if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
						bs_set(live, in->a[k].reg);
				}
				if (in->sret != IR_NONE && in->sret < nr)
					bs_set(live, in->sret);
				end--;
				continue;
			}
			uint32_t start = end;
			while (start > 0 && !is_sched_barrier(&bb->ins[start - 1]) &&
			       (end - start) < SCHED_MAX_WIN)
				start--;
			schedule_window(&bb->ins[start], end - start, nr, live);
			/* Update liveness backward across the scheduled window. */
			for (uint32_t i = end; i-- > start;) {
				const struct ir_insn *in = &bb->ins[i];
				if (in->dst != IR_NONE && in->dst < nr)
					bs_clr(live, in->dst);
				for (uint32_t k = 0; k < in->n; k++) {
					if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
						bs_set(live, in->a[k].reg);
				}
			}
			end = start;
		}
	}

	arena_free(&tmp);
}

/* ---- Pass 2b: loop rotation --------------------------------------------- */

#define ROTATE_MAX_HEAD 4u   /* instructions of a header copied into its latches */

/* A loop whose header is a test (at most ROTATE_MAX_HEAD instructions
 * that compute, then a comparison and the cbr on it) and whose latch ends
 * in `br` to the header: the latch ends in a copy of the test instead, so
 * that each iteration runs one branch, the copy's, not a branch back and
 * the header's. The header is then the loop's entry test alone. The
 * copy's comparison gets a register of its own, read by its cbr alone, as
 * the selector's compare-and-branch fold needs; the other copied
 * instructions write the header's registers, as they would have run
 * right after the latch. */
static void pass_rotate(struct ir_program *ir, struct ir_func *f)
{
	if (f->nblocks < 2 || !f->nregs)
		return;
	arena tmp = {0};
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	for (uint32_t li = 0; li < c.nloops; li++) {
		uint32_t h = c.loop_hdrs[li];
		const struct ir_block *hb = &f->blocks[h];
		const uint64_t *body = c.loop_body + (size_t)li * c.bw;
		if (h == 0 || hb->n < 2 || hb->n > ROTATE_MAX_HEAD + 1u)
			continue;
		const struct ir_insn *t = &hb->ins[hb->n - 1];
		const struct ir_insn *cmp = &hb->ins[hb->n - 2];
		if (t->op != IR_CBR || t->nsucc != 2 || t->a[0].kind != IRO_REG ||
		    !(ir_op_flags(cmp->op) & IR_CMP) || cmp->dst != t->a[0].reg ||
		    t->succ[0] == h || t->succ[1] == h)
			continue;
		int pure = 1;
		for (uint32_t k = 0; k + 1 < hb->n; k++)
			pure &= insn_is_pure(&hb->ins[k]) && hb->ins[k].sret == IR_NONE;
		/* the comparison's register read by the cbr alone, written there alone */
		uint32_t cu = 0, cd = 0;
		for (uint32_t b = 0; b < f->nblocks && pure; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				for (uint32_t k = 0; k < in->n; k++)
					cu += in->a[k].kind == IRO_REG && in->a[k].reg == cmp->dst;
				cu += in->sret == cmp->dst;
				cd += in->dst == cmp->dst;
			}
		if (!pure || cu != 1 || cd != 1)
			continue;
		for (uint32_t pi = c.pred_off[h]; pi < c.pred_off[h + 1]; pi++) {
			uint32_t l = c.preds[pi];
			struct ir_block *lb = &f->blocks[l];
			if (l == h || !bs_get(body, l) || !lb->n || lb->ins[lb->n - 1].op != IR_BR ||
			    lb->ins[lb->n - 1].nsucc != 1 || lb->ins[lb->n - 1].succ[0] != h)
				continue;
			hb = &f->blocks[h];   /* ir_reg_new may not move blocks, but be plain */
			uint32_t need = lb->n - 1u + hb->n;
			struct ir_insn *ni = arena_alloc(&ir->a, need * sizeof *ni);
			memcpy(ni, lb->ins, (lb->n - 1u) * sizeof *ni);
			uint32_t at = lb->n - 1u;
			uint32_t c2 = ir_reg_new(ir, f, f->regs[hb->ins[hb->n - 2].dst].ty, NULL);
			for (uint32_t k = 0; k < hb->n; k++) {
				struct ir_insn in = hb->ins[k];
				if (in.n) {
					struct ir_opnd *a = arena_alloc(&ir->a, in.n * sizeof *a);
					memcpy(a, in.a, in.n * sizeof *a);
					in.a = a;
				}
				if (in.nsucc) {
					uint32_t *sc = arena_alloc(&ir->a, in.nsucc * sizeof *sc);
					memcpy(sc, in.succ, in.nsucc * sizeof *sc);
					in.succ = sc;
				}
				if (k == hb->n - 2u)
					in.dst = c2;
				if (k == hb->n - 1u)
					in.a[0].reg = c2;
				ni[at++] = in;
			}
			lb->ins = ni;
			lb->n = need;
			lb->cap = need;
		}
	}
	arena_free(&tmp);
}

/* ---- Pass 2c: values in memory within a block ---------------------------- */

#define MEM_MAX_KNOWN 64u    /* values a block's walk remembers at once */
#define MEM_DESC_DEPTH 16u   /* address definitions followed back */
#define MROOT_SLOT 0x80000000u

/* Where an address register points: a byte offset in lo..hi from a root (a
 * slot of the frame, or a register that holds an address the walk does not
 * follow), or unknown. Every element access is in bounds (checked or
 * proven before this pass), so an element at a register index of a fixed
 * array lies within that array. */
struct mdesc {
	uint8_t known;
	uint32_t root;
	int64_t lo, hi;
};

struct memfn {
	struct ir_func *f;
	uint32_t nr;
	uint32_t *ndef;
	const struct ir_insn **def;   /* a register written once: its instruction */
};

static struct type *mem_pointee(const struct ir_func *f, const struct ir_opnd *o)
{
	if (o->kind != IRO_REG || o->reg >= f->nregs)
		return NULL;
	struct type *t = f->regs[o->reg].ty;
	return t && (t->kind == TY_REF || t->kind == TY_PTR) ? t->a : NULL;
}

static uint32_t mem_align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

static struct mdesc mem_desc_at(const struct memfn *M, uint32_t r, int exact)
{
	struct mdesc d = {0, 0, 0, 0};
	int64_t lo = 0, hi = 0;
	for (uint32_t depth = 0; depth < MEM_DESC_DEPTH; depth++) {
		if (r >= M->nr)
			return d;
		const struct ir_insn *in = r >= M->f->nparams && M->ndef[r] == 1 ? M->def[r] : NULL;
		if (!in) {
			if ((r < M->f->nparams && M->ndef[r] == 0) || (r >= M->f->nparams && M->ndef[r] == 1)) {
				d.known = 1, d.root = r, d.lo = lo, d.hi = hi;
			}
			return d;
		}
		if (in->op == IR_ADDR) {
			d.known = 1, d.root = MROOT_SLOT | in->k, d.lo = lo, d.hi = hi;
			return d;
		}
		if (in->op == IR_COPY && in->n == 1 && in->a[0].kind == IRO_REG) {
			r = in->a[0].reg;
			continue;
		}
		struct type *pt = in->n ? mem_pointee(M->f, &in->a[0]) : NULL;
		if (in->op == IR_FIELD && pt && (pt->kind == TY_STRUCT || pt->kind == TY_TUPLE)) {
			struct type *ft[256];
			uint32_t offs[256];
			type_layout(pt);
			uint32_t n = type_fields(pt, ft, offs, 256);
			if (in->k >= n || offs[in->k] == UINT32_MAX)
				break;
			lo += offs[in->k], hi += offs[in->k];
			r = in->a[0].reg;
			continue;
		}
		if (in->op == IR_ELEM && pt && pt->kind == TY_ARRAY && pt->a &&
		    (pt->sub == ARR_FIXED || pt->sub == ARR_CAP)) {
			type_layout(pt->a);
			uint32_t es = mem_align_up(pt->a->size, pt->a->align ? pt->a->align : 1u);
			uint32_t pre = 0;
			if (pt->sub == ARR_CAP)
				pre = mem_align_up(cap_len_size(pt->len), pt->a->align ? pt->a->align : 1u);
			if (exact && in->a[1].kind != IRO_IMM) {
				/* the element at a register index, itself the root: the
				 * same element register, the same place in it */
				d.known = 1, d.root = r, d.lo = lo, d.hi = hi;
				return d;
			}
			if (in->a[1].kind == IRO_IMM) {
				lo += pre + in->a[1].imm * (int64_t)es;
				hi += pre + in->a[1].imm * (int64_t)es;
			} else if (pt->len) {
				lo += pre;
				hi += pre + (int64_t)(pt->len - 1) * es;
			} else {
				break;
			}
			r = in->a[0].reg;
			continue;
		}
		/* any other address: the register is the root */
		d.known = 1, d.root = r, d.lo = lo, d.hi = hi;
		return d;
	}
	return d;
}

/* Where an address may point (for what may overlap). */
static struct mdesc mem_desc(const struct memfn *M, uint32_t r)
{
	return mem_desc_at(M, r, 0);
}

/* Where an address points exactly, an element at a register index its own
 * root (for what is the same place: two such are compared only with each
 * other). */
static struct mdesc mem_xdesc(const struct memfn *M, uint32_t r)
{
	return mem_desc_at(M, r, 1);
}

static int mem_may_alias(const struct mdesc *a, uint32_t sa, const struct mdesc *b, uint32_t sb)
{
	if (!a->known || !b->known)
		return 1;
	if (a->root != b->root)
		return !((a->root & MROOT_SLOT) && (b->root & MROOT_SLOT));
	return a->lo < b->hi + (int64_t)sb && b->lo < a->hi + (int64_t)sa;
}

struct mknown {
	uint32_t addr;          /* the address register */
	struct mdesc d, x;      /* where it may point, where exactly */
	uint32_t size;
	struct type *ty;        /* the value's type */
	struct ir_opnd val;
};

/* The same, with the exact places too: two places in one element at a
 * register index (the same element register) overlap only where their
 * offsets do. */
static int mem_may_alias2(const struct mknown *k, const struct mdesc *d, const struct mdesc *x,
			  uint32_t sz)
{
	if (k->x.known && x->known && k->x.root == x->root && k->x.lo == k->x.hi && x->lo == x->hi)
		return k->x.lo < x->lo + (int64_t)sz && x->lo < k->x.lo + (int64_t)k->size;
	return mem_may_alias(&k->d, k->size, d, sz);
}

static int mem_same(const struct mdesc *a, uint32_t sa, const struct mdesc *b, uint32_t sb)
{
	return a->known && b->known && a->root == b->root && a->lo == a->hi && b->lo == b->hi &&
	       a->lo == b->lo && sa == sb;
}

/* Instructions that read or write no memory the walk tracks. */
static int mem_neutral(const struct ir_insn *in)
{
	if (insn_is_pure(in))
		return 1;
	switch (in->op) {
	case IR_LEN: case IR_GET_TAG: case IR_BR: case IR_CBR: case IR_RET: case IR_TRAP:
	case IR_CHECK_ADD: case IR_CHECK_SUB: case IR_CHECK_MUL: case IR_CHECK_DIV:
	case IR_CHECK_NEG: case IR_CHECK_SHIFT: case IR_CHECK_LT: case IR_CHECK_LE:
		return 1;
	default:
		return 0;
	}
}

static uint32_t mem_size(const struct ir_func *f, const struct ir_insn *in)
{
	struct type *t = mem_pointee(f, &in->a[0]);
	if (!t)
		return 0;
	type_layout(t);
	return t->size;
}


/* Per block, forward: a load of what a store or a load before it in the
 * block left at the same address, with nothing between that may have
 * written it, is a copy of that value; then, backward, a store that a
 * later store to the same address overwrites with nothing between that
 * may read it goes. Loads and stores of the io space stay. */
static void pass_memfwd(struct ir_func *f)
{
	uint32_t nr = f->nregs;
	if (!nr)
		return;
	arena tmp = {0};
	struct memfn M = {f, nr, NULL, NULL};
	M.ndef = arena_alloc(&tmp, nr * sizeof *M.ndef);
	M.def = arena_alloc(&tmp, nr * sizeof *M.def);
	memset(M.ndef, 0, nr * sizeof *M.ndef);
	memset(M.def, 0, nr * sizeof *M.def);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < nr) {
				M.ndef[in->dst]++;
				M.def[in->dst] = in;
			}
		}
	struct mknown *K = arena_alloc(&tmp, MEM_MAX_KNOWN * sizeof *K);
	/* a block whose one predecessor came before it starts from what that
	 * one knew at its end (nothing runs on the edge) */
	uint32_t nb = f->nblocks;
	uint32_t *npred = arena_alloc(&tmp, nb * sizeof *npred);
	struct mknown **start = arena_alloc(&tmp, nb * sizeof *start);
	uint32_t *nstart = arena_alloc(&tmp, nb * sizeof *nstart);
	uint8_t *done = arena_alloc(&tmp, nb);
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_insn *t = f->blocks[b].n ? &f->blocks[b].ins[f->blocks[b].n - 1] : NULL;
		for (uint32_t k = 0; t && k < t->nsucc; k++)
			if (t->succ[k] < nb)
				npred[t->succ[k]]++;
	}
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		uint32_t nk = 0;
		if (start[b] && b) {
			nk = nstart[b];
			memcpy(K, start[b], nk * sizeof *K);
		}
		done[b] = 1;
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			if (in->op == IR_LOAD && in->space != IRS_IO && in->a[0].kind == IRO_REG &&
			    in->dst != IR_NONE && in->dst < nr) {
				struct mdesc d = mem_desc(&M, in->a[0].reg), x = mem_xdesc(&M, in->a[0].reg);
				uint32_t sz = mem_size(f, in);
				struct type *ty = f->regs[in->dst].ty;
				uint32_t hit = UINT32_MAX;
				for (uint32_t k = 0; k < nk && hit == UINT32_MAX; k++)
					if (K[k].ty == ty && (K[k].addr == in->a[0].reg || mem_same(&K[k].d, K[k].size, &d, sz) ||
							      mem_same(&K[k].x, K[k].size, &x, sz)))
						hit = k;
				if (hit != UINT32_MAX && !(K[hit].val.kind == IRO_REG && K[hit].val.reg == in->dst)) {
					in->op = IR_COPY;
					in->space = 0;
					in->a[0] = K[hit].val;
				}
			} else if (in->op == IR_STORE && in->space != IRS_IO && in->a[0].kind == IRO_REG) {
				struct mdesc d = mem_desc(&M, in->a[0].reg), x = mem_xdesc(&M, in->a[0].reg);
				uint32_t sz = mem_size(f, in);
				uint32_t w = 0;
				for (uint32_t k = 0; k < nk; k++)
					if (!mem_may_alias2(&K[k], &d, &x, sz))
						K[w++] = K[k];
				nk = w;
				struct type *ty = in->a[1].kind == IRO_REG && in->a[1].reg < nr ? f->regs[in->a[1].reg].ty
												  : mem_pointee(f, &in->a[0]);
				if (nk < MEM_MAX_KNOWN && ty && ty == mem_pointee(f, &in->a[0])) {
					K[nk].addr = in->a[0].reg;
					K[nk].d = d;
					K[nk].x = x;
					K[nk].size = sz;
					K[nk].ty = ty;
					K[nk].val = in->a[1];
					nk++;
				}
				continue;
			} else if (!mem_neutral(in)) {
				nk = 0;
			}
			/* a register written: what names it no longer holds */
			if (in->dst != IR_NONE) {
				uint32_t w = 0;
				for (uint32_t k = 0; k < nk; k++)
					if (K[k].addr != in->dst && !(K[k].val.kind == IRO_REG && K[k].val.reg == in->dst))
						K[w++] = K[k];
				nk = w;
			}
			if (in->op == IR_LOAD && in->space != IRS_IO && in->a[0].kind == IRO_REG &&
			    in->dst != IR_NONE && in->dst < nr && in->dst != in->a[0].reg && nk < MEM_MAX_KNOWN) {
				K[nk].addr = in->a[0].reg;
				K[nk].d = mem_desc(&M, in->a[0].reg);
				K[nk].x = mem_xdesc(&M, in->a[0].reg);
				K[nk].size = mem_size(f, in);
				K[nk].ty = f->regs[in->dst].ty;
				K[nk].val.kind = IRO_REG;
				K[nk].val.reg = in->dst;
				K[nk].val.imm = 0;
				nk++;
			}
		}
		{
			const struct ir_insn *t = bb->n ? &bb->ins[bb->n - 1] : NULL;
			for (uint32_t k = 0; t && k < t->nsucc; k++) {
				uint32_t sb = t->succ[k];
				if (sb < nb && sb != b && npred[sb] == 1 && !done[sb] && nk) {
					start[sb] = arena_alloc(&tmp, nk * sizeof **start);
					memcpy(start[sb], K, nk * sizeof *K);
					nstart[sb] = nk;
				}
			}
		}
		/* dead stores, backward */
		nk = 0;
		for (uint32_t i = bb->n; i-- > 0;) {
			struct ir_insn *in = &bb->ins[i];
			if (in->op == IR_STORE && in->space != IRS_IO && in->a[0].kind == IRO_REG) {
				struct mdesc d = mem_desc(&M, in->a[0].reg), x = mem_xdesc(&M, in->a[0].reg);
				uint32_t sz = mem_size(f, in);
				int dead = 0;
				for (uint32_t k = 0; k < nk && !dead; k++)
					dead = mem_same(&K[k].d, K[k].size, &d, sz) || mem_same(&K[k].x, K[k].size, &x, sz);
				if (dead) {
					memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
					bb->n--;
					continue;
				}
				if (((d.known && d.lo == d.hi) || x.known) && nk < MEM_MAX_KNOWN) {
					K[nk].d = d;
					K[nk].x = x;
					K[nk].size = sz;
					nk++;
				}
			} else if (in->op == IR_LOAD && in->a[0].kind == IRO_REG) {
				struct mdesc d = mem_desc(&M, in->a[0].reg), x = mem_xdesc(&M, in->a[0].reg);
				uint32_t sz = mem_size(f, in), w = 0;
				for (uint32_t k = 0; k < nk; k++)
					if (!mem_may_alias2(&K[k], &d, &x, sz))
						K[w++] = K[k];
				nk = w;
			} else if (!mem_neutral(in) || in->op == IR_LEN || in->op == IR_GET_TAG ||
				   (ir_op_flags(in->op) & IR_CHECK) || in->op == IR_TRAP) {
				nk = 0;   /* a trap ends the program with memory as it is */
			}
		}
	}
	arena_free(&tmp);
}

/* The same type, or references to the same type (a shared and a mutable
 * one, which inlining copies one into the other): one register holds
 * either. */
static int same_ref(const struct type *a, const struct type *b)
{
	if (a == b)
		return 1;
	return a && b && (a->kind == TY_REF || a->kind == TY_PTR) && a->kind == b->kind &&
	       a->a == b->a && a->name == b->name;
}

/* In a block, `%d = copy %v` whose d is written only there and read only
 * later in the block, with v not written before d's last read: d's reads
 * read v, and the copy goes (the loads pass_memfwd made copies, the
 * parameters inlining set by copy). */
static void pass_copyprop(struct ir_func *f)
{
	uint32_t nr = f->nregs;
	if (!nr)
		return;
	arena tmp = {0};
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	uint32_t *nuse = arena_alloc(&tmp, nr * sizeof *nuse);
	memset(ndef, 0, nr * sizeof *ndef);
	memset(nuse, 0, nr * sizeof *nuse);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
					nuse[in->a[k].reg]++;
			if (in->sret != IR_NONE && in->sret < nr)
				nuse[in->sret]++;
			if (in->dst != IR_NONE && in->dst < nr)
				ndef[in->dst]++;
		}
	/* Across blocks: d and v each written once (v a parameter never
	 * written, or written there alone). d is defined before every read
	 * of it (docs/ir.md §6 rule 2), after v's one definition, and v never
	 * changes: each read of d may read v. */
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			if (in->op != IR_COPY || in->n != 1 || in->a[0].kind != IRO_REG || in->dst == IR_NONE ||
			    in->dst >= nr || in->dst < f->nparams || ndef[in->dst] != 1 || in->a[0].reg >= nr ||
			    !same_ref(f->regs[in->dst].ty, f->regs[in->a[0].reg].ty) || in->a[0].reg == in->dst)
				continue;
			uint32_t d = in->dst, v = in->a[0].reg;
			if (!((v < f->nparams && ndef[v] == 0) || (v >= f->nparams && ndef[v] == 1)))
				continue;
			for (uint32_t b2 = 0; b2 < f->nblocks; b2++)
				for (uint32_t q = 0; q < f->blocks[b2].n; q++) {
					struct ir_insn *u = &f->blocks[b2].ins[q];
					for (uint32_t k = 0; k < u->n; k++)
						if (u->a[k].kind == IRO_REG && u->a[k].reg == d)
							u->a[k].reg = v;
					if (u->sret == d)
						u->sret = v;
				}
			nuse[v] += nuse[d];
			nuse[d] = 0;
			ndef[d] = 0;
			memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
			bb->n--;
			i--;
		}
	}
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			if (in->op != IR_COPY || in->n != 1 || in->a[0].kind != IRO_REG || in->dst == IR_NONE ||
			    in->dst >= nr || in->dst < f->nparams || ndef[in->dst] != 1 || in->a[0].reg >= nr ||
			    f->regs[in->dst].ty != f->regs[in->a[0].reg].ty || in->a[0].reg == in->dst)
				continue;
			uint32_t d = in->dst, v = in->a[0].reg, seen = 0, ok = 1;
			for (uint32_t q = i + 1; q < bb->n && seen < nuse[d]; q++) {
				const struct ir_insn *u = &bb->ins[q];
				for (uint32_t k = 0; k < u->n; k++)
					seen += u->a[k].kind == IRO_REG && u->a[k].reg == d;
				seen += u->sret == d;
				if (seen < nuse[d] && u->dst == v)
					ok = 0;   /* v written before d's last read */
			}
			if (!ok || seen != nuse[d])
				continue;
			for (uint32_t q = i + 1, left = nuse[d]; q < bb->n && left; q++) {
				struct ir_insn *u = &bb->ins[q];
				for (uint32_t k = 0; k < u->n; k++)
					if (u->a[k].kind == IRO_REG && u->a[k].reg == d)
						u->a[k].reg = v, left--;
				if (u->sret == d)
					u->sret = v, left--;
			}
			nuse[v] += nuse[d];
			nuse[d] = 0;
			ndef[d] = 0;
			memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
			bb->n--;
			i--;
		}
	}
	arena_free(&tmp);
}

/* What no instruction reads any more goes: an instruction that only
 * computes (insn_is_pure) whose register nothing reads, until none is
 * left (the addresses of the loads pass_memfwd made copies). */
static void pass_dce(struct ir_func *f)
{
	uint32_t nr = f->nregs;
	if (!nr)
		return;
	arena tmp = {0};
	uint32_t *nuse = arena_alloc(&tmp, nr * sizeof *nuse);
	for (int changed = 1; changed;) {
		changed = 0;
		memset(nuse, 0, nr * sizeof *nuse);
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				for (uint32_t k = 0; k < in->n; k++)
					if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
						nuse[in->a[k].reg]++;
				if (in->sret != IR_NONE && in->sret < nr)
					nuse[in->sret]++;
			}
		for (uint32_t b = 0; b < f->nblocks; b++) {
			struct ir_block *bb = &f->blocks[b];
			uint32_t w = 0;
			for (uint32_t i = 0; i < bb->n; i++) {
				const struct ir_insn *in = &bb->ins[i];
				if (i + 1 < bb->n && insn_is_pure(in) && in->sret == IR_NONE &&
				    in->dst != IR_NONE && in->dst < nr && !nuse[in->dst]) {
					changed = 1;
					continue;
				}
				bb->ins[w++] = *in;
			}
			bb->n = w;
		}
	}
	arena_free(&tmp);
}

/* ---- Multiplications by a power of two ---------------------------------- */

/* `mul x, 2^k` (an integer, either operand the constant) is `shl x, k`:
 * the same bits in every width, wrapping or not, and a shift by a
 * constant the selectors fold into the add, sub or logic operation that
 * reads it (docs/host.md §17's table). Its check, if any, stays as it
 * was. */
static void pass_pow2(struct ir_func *f)
{
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->op != IR_MUL || in->n != 2 || in->dst >= f->nregs || !plain_int(f->regs[in->dst].ty))
				continue;
			int k = in->a[1].kind == IRO_IMM ? 1 : in->a[0].kind == IRO_IMM ? 0 : -1;
			if (k < 0 || in->a[1 - k].kind != IRO_REG)
				continue;
			const struct type *t = f->regs[in->dst].ty;
			if (t->kind == TY_BITS)
				t = t->a;
			uint64_t v = (uint64_t)in->a[k].imm & (t->bits >= 64 ? ~UINT64_C(0)
									    : (UINT64_C(1) << t->bits) - 1);
			if (v < 2 || (v & (v - 1)))
				continue;
			int sh = 0;
			while ((UINT64_C(1) << sh) != v)
				sh++;
			struct ir_opnd x = in->a[1 - k];
			in->op = IR_SHL;
			in->a[0] = x;
			in->a[1].kind = IRO_IMM;
			in->a[1].reg = 0;
			in->a[1].imm = sh;
		}
}

/* ---- An array's elements as a slice across a loop ----------------------- */

/* In a loop where the capacity array at p (invariant) keeps its length
 * (nothing in the loop may change it, docs/passes.md §5.1), its elements
 * stay where they are: `elem p, i` is `elem s, i` of the slice s =
 * `mkslice p, 0, len p` made before the loop, whose elements start at
 * index 0's address. The selector folds an element of a slice at a
 * register index into the access (`[x, w, uxtw]`), where a capacity
 * array's length in front of its elements costs an add per access. The
 * outermost loop that qualifies takes it. */
static uint32_t pass_slicebase(struct ir_program *ir, struct ir_func *f)
{
	uint32_t nr = f->nregs, nb = f->nblocks;
	if (nb < 2 || !nr)
		return 0;
	arena tmp = {0};
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	if (!c.nloops) {
		arena_free(&tmp);
		return 0;
	}
	struct opt_roots R;
	opt_roots_build(&tmp, ir, f, &R);
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			uint32_t d = f->blocks[b].ins[i].dst;
			if (d != IR_NONE && d < nr)
				ndef[d]++;
		}
	/* loops by size, the largest (outermost) first */
	uint32_t *order = arena_alloc(&tmp, c.nloops * sizeof *order);
	uint32_t *size = arena_alloc(&tmp, c.nloops * sizeof *size);
	for (uint32_t li = 0; li < c.nloops; li++) {
		order[li] = li;
		for (uint32_t b = 0; b < nb; b++)
			size[li] += (uint32_t)bs_get(c.loop_body + (size_t)li * c.bw, b);
	}
	for (uint32_t i = 1; i < c.nloops; i++)
		for (uint32_t j = i; j > 0 && size[order[j]] > size[order[j - 1]]; j--) {
			uint32_t t = order[j];
			order[j] = order[j - 1];
			order[j - 1] = t;
		}
	uint32_t *dil = arena_alloc(&tmp, nr * sizeof *dil);
	uint32_t made = 0;
	for (uint32_t oi = 0; oi < c.nloops; oi++) {
		uint32_t li = order[oi], h = c.loop_hdrs[li];
		const uint64_t *body = c.loop_body + (size_t)li * c.bw;
		uint32_t pre = IR_NONE, nout = 0;
		for (uint32_t q = c.pred_off[h]; q < c.pred_off[h + 1]; q++)
			if (!bs_get(body, c.preds[q]))
				pre = c.preds[q], nout++;
		if (h == 0 || nout != 1 || f->blocks[pre].ins[f->blocks[pre].n - 1].op != IR_BR)
			continue;
		memset(dil, 0, nr * sizeof *dil);
		for (uint32_t b = 0; b < nb; b++)
			if (bs_get(body, b))
				for (uint32_t i = 0; i < f->blocks[b].n; i++) {
					uint32_t d = f->blocks[b].ins[i].dst;
					if (d != IR_NONE && d < nr)
						dil[d]++;
				}
		/* each array an element of which the loop takes at a register index */
		for (uint32_t b = 0; b < nb; b++) {
			if (!bs_get(body, b))
				continue;
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->op != IR_ELEM || in->n != 2 || in->a[0].kind != IRO_REG ||
				    in->a[1].kind != IRO_REG || in->a[0].reg >= nr)
					continue;
				uint32_t p = in->a[0].reg;
				const struct type *pt = f->regs[p].ty;
				if (!pt || pt->kind != TY_REF || !pt->a || pt->a->kind != TY_ARRAY ||
				    pt->a->sub != ARR_CAP || dil[p] || !opt_roots_stable(&R, p) ||
				    !((p < f->nparams && !ndef[p]) || (p >= f->nparams && ndef[p] == 1)))
					continue;
				if (!licm_len(f, &R, body, &(struct ir_insn){.op = IR_LEN, .n = 1,
									   .a = (struct ir_opnd[]){{IRO_REG, p, 0}}}))
					continue;
				if (f->nregs + 2 >= IR_MAX_REGS)
					continue;
				/* before the loop: l = len p; s = mkslice p, 0, l */
				struct type *st = t_ref(t_array(pt->a->a, ARR_FROZEN, 0, NULL), pt->sub & REF_MUT,
							pt->name, NULL);
				uint32_t l = ir_reg_new(ir, f, t_usize, NULL);
				uint32_t sl = ir_reg_new(ir, f, st, f->regs[p].name);
				struct ir_opnd *o = arena_alloc(&ir->a, 4 * sizeof *o);
				o[0] = (struct ir_opnd){IRO_REG, p, 0};
				o[1] = (struct ir_opnd){IRO_REG, p, 0};
				o[2] = (struct ir_opnd){IRO_IMM, 0, 0};
				o[3] = (struct ir_opnd){IRO_REG, l, 0};
				struct ir_insn ni = {0};
				ni.op = IR_LEN;
				ni.dst = l;
				ni.a = o;
				ni.n = 1;
				ni.sret = IR_NONE;
				ni.sp = in->sp;
				block_insert_before_term(ir, &f->blocks[pre], &ni);
				ni.op = IR_MKSLICE;
				ni.dst = sl;
				ni.a = o + 1;
				ni.n = 3;
				block_insert_before_term(ir, &f->blocks[pre], &ni);
				for (uint32_t b2 = 0; b2 < nb; b2++) {
					if (!bs_get(body, b2))
						continue;
					for (uint32_t i2 = 0; i2 < f->blocks[b2].n; i2++) {
						struct ir_insn *u = &f->blocks[b2].ins[i2];
						if (u->op == IR_ELEM && u->a[0].kind == IRO_REG && u->a[0].reg == p)
							u->a[0].reg = sl;
					}
				}
				made++;
			}
		}
	}
	arena_free(&tmp);
	return made;
}

/* ---- Loop versioning: the bounds checks of affine indices ---------------- */

#define VERSION_MAX_INSNS 4096u   /* instructions of one loop the pass copies */
#define VERSION_MAX_TERMS 8u      /* links of one index's chain, and its registers */
#define VERSION_MAX_GUARDS 16u    /* guards in front of one loop */
#define VERSION_BOUND (INT64_C(1) << 58)   /* |a value| the guard's i64 sums take */


/* The bound of a check, a sum of loop-invariant registers (each added or
 * subtracted) and a constant, which every index the check sees is at
 * most (the counter at its last value). */
struct vguard {
	struct ir_opnd n;                  /* the check's length */
	uint32_t reg[VERSION_MAX_TERMS];
	uint8_t neg[VERSION_MAX_TERMS];
	uint32_t nreg;
	int64_t c;
};

struct vloop {
	const struct cfg_info *c;
	const uint64_t *body;
	uint32_t *defs_in_loop;     /* writes of each register in the loop */
	const uint32_t *ndef;       /* writes of each register in the function */
	const uint32_t *defb, *defi;  /* a register written once: where */
	const struct opt_ranges *rg;
	uint32_t pre, iv, nr;
};

static int v_invariant(const struct vloop *V, const struct ir_opnd *o)
{
	return o->kind == IRO_IMM || (o->reg < V->nr && V->defs_in_loop[o->reg] == 0);
}

/* |v| within VERSION_BOUND, for an immediate or a register at the end of
 * the preheader. */
static int v_bounded(const struct vloop *V, const struct ir_opnd *o, int64_t *lo, int64_t *hi)
{
	if (o->kind == IRO_IMM) {
		*lo = *hi = o->imm;
	} else if (!opt_ranges_end(V->rg, V->pre, o->reg, lo, hi)) {
		return 0;
	}
	return *lo >= -VERSION_BOUND && *hi <= VERSION_BOUND;
}

/* idx as the counter plus invariant registers and a constant, every link
 * computing its exact value (docs/passes.md §5: it cannot wrap), each
 * written once, in the loop (so in this iteration, from this iteration's
 * counter). */
static int v_affine(const struct vloop *V, const struct ir_func *f, uint32_t idx, struct vguard *g)
{
	uint32_t x = idx;
	g->nreg = 0;
	g->c = 0;
	for (uint32_t step = 0; step < 4 * VERSION_MAX_TERMS; step++) {
		if (x == V->iv)
			return 1;
		if (x >= f->nregs || x < f->nparams || V->ndef[x] != 1 || V->defs_in_loop[x] != 1 ||
		    !plain_int(f->regs[x].ty))
			return 0;
		uint32_t b = V->defb[x], i = V->defi[x];
		const struct ir_insn *in = &f->blocks[b].ins[i];
		if (in->op != IR_COPY && !opt_ranges_exact(V->rg, b, i))
			return 0;
		if (in->op == IR_COPY || in->op == IR_CAST) {
			if (in->n != 1 || in->a[0].kind != IRO_REG || !plain_int(f->regs[in->a[0].reg].ty))
				return 0;
			x = in->a[0].reg;
			continue;
		}
		if (in->op != IR_ADD && in->op != IR_SUB)
			return 0;
		int k;   /* the operand that leads to the counter */
		if (in->a[0].kind == IRO_REG && !v_invariant(V, &in->a[0]))
			k = 0;
		else if (in->op == IR_ADD && in->a[1].kind == IRO_REG && !v_invariant(V, &in->a[1]))
			k = 1;
		else
			return 0;
		const struct ir_opnd *o = &in->a[1 - k];
		if (!v_invariant(V, o))
			return 0;
		int neg = in->op == IR_SUB;
		int64_t lo, hi;
		if (!v_bounded(V, o, &lo, &hi))
			return 0;
		if (o->kind == IRO_IMM) {
			g->c += neg ? -o->imm : o->imm;
			if (g->c < -VERSION_BOUND || g->c > VERSION_BOUND)
				return 0;
		} else {
			if (g->nreg == VERSION_MAX_TERMS)
				return 0;
			g->reg[g->nreg] = o->reg;
			g->neg[g->nreg++] = (uint8_t)neg;
		}
		x = in->a[k].reg;
	}
	return 0;
}

static int same_terms(const struct vguard *a, const struct vguard *b)
{
	if (a->nreg != b->nreg || a->n.kind != b->n.kind || a->n.reg != b->n.reg ||
	    (a->n.kind == IRO_IMM && a->n.imm != b->n.imm))
		return 0;
	uint8_t used[VERSION_MAX_TERMS] = {0};
	for (uint32_t i = 0; i < a->nreg; i++) {
		uint32_t j = 0;
		while (j < b->nreg && (used[j] || b->reg[j] != a->reg[i] || b->neg[j] != a->neg[i]))
			j++;
		if (j == b->nreg)
			return 0;
		used[j] = 1;
	}
	return 1;
}

/* an i64 register of the guard block gb, set by in */
static uint32_t v_emit(struct ir_program *ir, struct ir_func *f, uint32_t gb, int op, struct type *ty,
		       struct ir_opnd a, struct ir_opnd b, uint32_t nops)
{
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	struct ir_opnd ops[2] = {a, b};
	in.op = (uint16_t)op;
	in.dst = ir_reg_new(ir, f, ty, NULL);
	in.a = ops;
	in.n = nops;
	in.sret = IR_NONE;
	ir_append(ir, f, gb, &in);
	return in.dst;
}

static struct ir_opnd v_reg(uint32_t r)
{
	struct ir_opnd o = {IRO_REG, r, 0};
	return o;
}

static struct ir_opnd v_imm(int64_t v)
{
	struct ir_opnd o = {IRO_IMM, 0, v};
	return o;
}

/* o as an i64 operand in gb */
static struct ir_opnd v_wide(struct ir_program *ir, struct ir_func *f, uint32_t gb, struct ir_opnd o)
{
	if (o.kind == IRO_IMM)
		return o;
	struct type *i64 = t_int_signed64();
	if (f->regs[o.reg].ty == i64)
		return o;
	return v_reg(v_emit(ir, f, gb, IR_CAST, i64, o, o, 1));
}

/* A counted loop — its header's branch on `lt i, B` the only test of the
 * counter i, written in the loop once, by `add i, 1` at the end of a
 * latch — whose bounds checks index the array at i plus loop-invariant
 * values and constants (each link exact: no wrap), is copied: one copy
 * without those checks, behind a guard in front of the loop that compares
 * each check's largest index, at i = B − 1, with its length (in i64, every
 * value bounded); the loop as it was otherwise. Every index a check of
 * the copy sees is at most that largest one, so none of them can fail
 * there; nothing else changes (docs/host.md §17, step 5b). */
static uint32_t pass_version(struct ir_program *ir, struct ir_func *f)
{
	uint32_t nr = f->nregs, nb0 = f->nblocks;
	if (nb0 < 2 || !nr)
		return 0;
	arena tmp = {0};
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	if (!c.nloops) {
		arena_free(&tmp);
		return 0;
	}
	uint32_t nchk = 0;
	for (uint32_t b = 0; b < nb0; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			nchk += f->blocks[b].ins[i].op == IR_CHECK_LT;
	if (!nchk) {
		arena_free(&tmp);
		return 0;
	}
	struct opt_ranges *rg = opt_ranges_build(ir, f, &tmp);
	if (!rg) {
		arena_free(&tmp);
		return 0;
	}
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	uint32_t *defb = arena_alloc(&tmp, nr * sizeof *defb);
	uint32_t *defi = arena_alloc(&tmp, nr * sizeof *defi);
	for (uint32_t b = 0; b < nb0; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			uint32_t d = f->blocks[b].ins[i].dst;
			if (d != IR_NONE && d < nr) {
				ndef[d]++;
				defb[d] = b;
				defi[d] = i;
			}
		}
	uint32_t *dil = arena_alloc(&tmp, nr * sizeof *dil);
	uint8_t *outside = arena_alloc(&tmp, nr);      /* read or written outside the loop */
	uint32_t *ren = arena_alloc(&tmp, nr * sizeof *ren);
	uint32_t *bmap = arena_alloc(&tmp, nb0 * sizeof *bmap);
	struct vguard *G = arena_alloc(&tmp, VERSION_MAX_GUARDS * sizeof *G);
	uint32_t versioned = 0;
	for (uint32_t li = 0; li < c.nloops; li++) {
		uint32_t h = c.loop_hdrs[li];
		const uint64_t *body = c.loop_body + (size_t)li * c.bw;
		/* innermost, with a preheader ending in br h */
		int inner = 1;
		uint32_t ninsn = 0;
		for (uint32_t b = 0; b < nb0 && inner; b++)
			if (bs_get(body, b)) {
				inner = b == h || c.header_loop[b] < 0;
				ninsn += f->blocks[b].n;
			}
		if (!inner || h == 0 || ninsn > VERSION_MAX_INSNS ||
		    (uint64_t)f->nregs + ninsn + 4 * VERSION_MAX_GUARDS * (VERSION_MAX_TERMS + 4) >= IR_MAX_REGS ||
		    (uint64_t)f->nblocks + nb0 + VERSION_MAX_GUARDS >= IR_MAX_BLOCKS)
			continue;
		uint32_t pre = IR_NONE, nout = 0;
		for (uint32_t q = c.pred_off[h]; q < c.pred_off[h + 1]; q++)
			if (!bs_get(body, c.preds[q]))
				pre = c.preds[q], nout++;
		if (nout != 1 || f->blocks[pre].ins[f->blocks[pre].n - 1].op != IR_BR)
			continue;
		const struct ir_block *hb = &f->blocks[h];
		const struct ir_insn *ht = &hb->ins[hb->n - 1];
		if (ht->op != IR_CBR || ht->nsucc != 2 || !bs_get(body, ht->succ[0]) ||
		    bs_get(body, ht->succ[1]) || ht->a[0].kind != IRO_REG)
			continue;
		/* the test: lt i, B (or gt B, i) right before the branch */
		uint32_t ci = hb->n - 1;
		while (ci-- > 0 && hb->ins[ci].dst != ht->a[0].reg)
			;
		if (ci == UINT32_MAX)
			continue;
		const struct ir_insn *cmp = &hb->ins[ci];
		if ((cmp->op != IR_LT && cmp->op != IR_GT) || cmp->n != 2)
			continue;
		struct ir_opnd ivo = cmp->a[cmp->op == IR_LT ? 0 : 1], bo = cmp->a[cmp->op == IR_LT ? 1 : 0];
		if (ivo.kind != IRO_REG || ivo.reg >= nr || !plain_int(f->regs[ivo.reg].ty))
			continue;
		memset(dil, 0, nr * sizeof *dil);
		memset(outside, 0, nr);
		for (uint32_t b = 0; b < nb0; b++) {
			int in_l = bs_get(body, b);
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->dst != IR_NONE && in->dst < nr) {
					if (in_l)
						dil[in->dst]++;
					else
						outside[in->dst] = 1;
				}
				if (!in_l) {
					for (uint32_t k = 0; k < in->n; k++)
						if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
							outside[in->a[k].reg] = 1;
					if (in->sret != IR_NONE && in->sret < nr)
						outside[in->sret] = 1;
				}
			}
		}
		uint32_t iv = ivo.reg;
		if (dil[iv] != 1 || (bo.kind == IRO_REG && (bo.reg >= nr || dil[bo.reg])))
			continue;
		int ok = 1;
		for (uint32_t k = ci + 1; k + 1 < hb->n && ok; k++)
			for (uint32_t o = 0; o < 2; o++)
				if (cmp->a[o].kind == IRO_REG && hb->ins[k].dst == cmp->a[o].reg)
					ok = 0;
		/* the counter's write: add i, 1 in a latch (a block of the loop
		 * ending in br h) */
		uint32_t xb = IR_NONE, xi = 0;
		for (uint32_t b = 0; b < nb0 && ok; b++) {
			if (!bs_get(body, b))
				continue;
			for (uint32_t i = 0; i < f->blocks[b].n; i++)
				if (f->blocks[b].ins[i].dst == iv)
					xb = b, xi = i;
		}
		if (!ok || xb == IR_NONE || xb == h)
			continue;
		const struct ir_insn *inc = &f->blocks[xb].ins[xi];
		const struct ir_insn *xt = &f->blocks[xb].ins[f->blocks[xb].n - 1];
		if (inc->op != IR_ADD || xt->op != IR_BR || xt->succ[0] != h ||
		    !((inc->a[0].kind == IRO_REG && inc->a[0].reg == iv && inc->a[1].kind == IRO_IMM &&
		       inc->a[1].imm == 1) ||
		      (inc->a[1].kind == IRO_REG && inc->a[1].reg == iv && inc->a[0].kind == IRO_IMM &&
		       inc->a[0].imm == 1)))
			continue;
		struct vloop V = {&c, body, dil, ndef, defb, defi, rg, pre, iv, nr};
		int64_t blo, bhi;
		if (!v_bounded(&V, &bo, &blo, &bhi))
			continue;
		/* the checks the copy goes without, and their guards */
		uint32_t ng = 0;
		uint32_t ndrop = 0;
		for (uint32_t b = 0; b < nb0; b++) {
			if (!bs_get(body, b) || b == h)
				continue;
			for (uint32_t i = 0; i + 1 < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (b == xb && i > xi)
					break;
				if (in->op != IR_CHECK_LT || in->a[0].kind != IRO_REG || !v_invariant(&V, &in->a[1]))
					continue;
				struct vguard g;
				memset(&g, 0, sizeof g);
				g.n = in->a[1];
				int64_t nlo, nhi;
				if (!v_bounded(&V, &g.n, &nlo, &nhi) || nlo < 0 || !v_affine(&V, f, in->a[0].reg, &g))
					continue;
				uint32_t k = 0;
				while (k < ng && !same_terms(&G[k], &g))
					k++;
				if (k == ng) {
					if (ng == VERSION_MAX_GUARDS)
						continue;
					G[ng++] = g;
				} else if (g.c > G[k].c) {
					G[k].c = g.c;
				}
				ndrop++;
			}
		}
		if (!ndrop)
			continue;
		/* the copy: its blocks, and registers of its own for what only
		 * the loop writes and reads */
		for (uint32_t r = 0; r < nr; r++)
			ren[r] = r;
		for (uint32_t r = f->nparams; r < nr; r++)
			if (dil[r] && !outside[r])
				ren[r] = ir_reg_new(ir, f, f->regs[r].ty, f->regs[r].name);
		for (uint32_t b = 0; b < nb0; b++)
			bmap[b] = bs_get(body, b) ? ir_block_new(ir, f) : IR_NONE;
		for (uint32_t b = 0; b < nb0; b++) {
			if (!bs_get(body, b))
				continue;
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->op == IR_CHECK_LT && b != h && !(b == xb && i > xi) &&
				    in->a[0].kind == IRO_REG && v_invariant(&V, &in->a[1])) {
					struct vguard g;
					memset(&g, 0, sizeof g);
					g.n = in->a[1];
					int64_t nlo, nhi;
					if (v_bounded(&V, &g.n, &nlo, &nhi) && nlo >= 0 && v_affine(&V, f, in->a[0].reg, &g)) {
						uint32_t k = 0;
						while (k < ng && !same_terms(&G[k], &g))
							k++;
						if (k < ng)
							continue;   /* guarded: the copy goes without it */
					}
				}
				struct ir_insn *cp = ir_append(ir, f, bmap[b], in);
				for (uint32_t k = 0; k < cp->n; k++)
					if (cp->a[k].kind == IRO_REG && cp->a[k].reg < nr)
						cp->a[k].reg = ren[cp->a[k].reg];
				if (cp->dst != IR_NONE && cp->dst < nr)
					cp->dst = ren[cp->dst];
				if (cp->sret != IR_NONE && cp->sret < nr)
					cp->sret = ren[cp->sret];
				for (uint32_t k = 0; k < cp->nsucc; k++)
					if (cp->succ[k] < nb0 && bmap[cp->succ[k]] != IR_NONE)
						cp->succ[k] = bmap[cp->succ[k]];
			}
		}
		/* the guards, a block each: (B - 1) + terms + c < n, in i64 */
		struct type *i64 = t_int_signed64();
		uint32_t first = IR_NONE, prevg = IR_NONE;
		for (uint32_t k = 0; k < ng; k++) {
			uint32_t gb = ir_block_new(ir, f);
			if (first == IR_NONE)
				first = gb;
			else
				f->blocks[prevg].ins[f->blocks[prevg].n - 1].succ[0] = gb;
			int64_t cst = G[k].c - 1 + (bo.kind == IRO_IMM ? bo.imm : 0);
			struct ir_opnd e = bo.kind == IRO_REG ? v_wide(ir, f, gb, bo) : v_imm(0);
			int have = bo.kind == IRO_REG;
			for (uint32_t t = 0; t < G[k].nreg; t++) {
				struct ir_opnd w = v_wide(ir, f, gb, v_reg(G[k].reg[t]));
				if (have)
					e = v_reg(v_emit(ir, f, gb, G[k].neg[t] ? IR_SUB : IR_ADD, i64, e, w, 2));
				else
					e = G[k].neg[t] ? v_reg(v_emit(ir, f, gb, IR_NEG, i64, w, w, 1)) : w;
				have = 1;
			}
			if (!have)
				e = v_reg(v_emit(ir, f, gb, IR_COPY, i64, v_imm(cst), v_imm(cst), 1));
			else if (cst)
				e = v_reg(v_emit(ir, f, gb, IR_ADD, i64, e, v_imm(cst), 2));
			struct ir_opnd n = v_wide(ir, f, gb, G[k].n);
			uint32_t cond = v_emit(ir, f, gb, IR_LT, t_bool, e, n, 2);
			struct ir_insn br;
			memset(&br, 0, sizeof br);
			struct ir_opnd co = v_reg(cond);
			uint32_t succ[2] = {IR_NONE, h};
			br.op = IR_CBR;
			br.dst = IR_NONE;
			br.sret = IR_NONE;
			br.a = &co;
			br.n = 1;
			br.succ = succ;
			br.nsucc = 2;
			ir_append(ir, f, gb, &br);
			prevg = gb;
		}
		f->blocks[prevg].ins[f->blocks[prevg].n - 1].succ[0] = bmap[h];
		f->blocks[pre].ins[f->blocks[pre].n - 1].succ[0] = first;
		versioned++;
	}
	arena_free(&tmp);
	return versioned;
}

/* ---- Narrow values computed in 32 bits ----------------------------------- */

#define WIDEN_BITS 32u   /* the width narrow unsigned values are computed in */

/* An unsigned integer narrower than WIDEN_BITS (a u8, a u16). */
static int narrow_uint(const struct type *t)
{
	if (t && t->kind == TY_BITS)
		t = t->a;
	return plain_int(t) && !(t->flags & INT_SIGNED) && t->bits < WIDEN_BITS;
}

/* A u8 or u16 that each operation of a 64-bit host normalises (`uxth`
 * after an add) costs an instruction per operation. An add, sub or mul
 * of such values that cannot wrap (§5's analysis: its exact value fits),
 * an and, or, xor or shift right of them, and a widening cast to them
 * compute the same value in a u32: each becomes the same operation on a
 * u32 register, its narrow operands cast up (which costs nothing for a
 * normalised value), and the narrow register is a cast down of it where
 * something other than such an operation, a cast or a comparison with
 * an immediate reads it (then once, at the root). */
static uint32_t pass_widen(struct ir_program *ir, struct ir_func *f)
{
	uint32_t nr = f->nregs, nb = f->nblocks;
	if (!nr || !nb)
		return 0;
	uint32_t ncand = 0;
	for (uint32_t b = 0; b < nb && !ncand; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if ((in->op == IR_ADD || in->op == IR_MUL) && in->dst < nr && narrow_uint(f->regs[in->dst].ty))
				ncand++;
		}
	if (!ncand)
		return 0;
	arena tmp = {0};
	struct opt_ranges *rg = opt_ranges_build(ir, f, &tmp);
	if (!rg) {
		arena_free(&tmp);
		return 0;
	}
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			uint32_t d = f->blocks[b].ins[i].dst;
			if (d != IR_NONE && d < nr)
				ndef[d]++;
		}
	/* the candidates: their wide register */
	uint32_t *wide = arena_alloc(&tmp, nr * sizeof *wide);
	for (uint32_t r = 0; r < nr; r++)
		wide[r] = IR_NONE;
	struct type *u32 = t_uint_bits(WIDEN_BITS);
	uint32_t n = 0;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i + 1 < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			uint32_t d = in->dst;
			if (d == IR_NONE || d >= nr || d < f->nparams || ndef[d] != 1 || !narrow_uint(f->regs[d].ty))
				continue;
			int ok = 0;
			switch (in->op) {
			case IR_ADD: case IR_SUB: case IR_MUL:
				ok = opt_ranges_exact(rg, b, i);
				break;
			case IR_AND: case IR_OR: case IR_XOR:
				ok = 1;
				break;
			case IR_SHR:
				ok = in->a[1].kind == IRO_IMM && in->a[1].imm >= 0 && in->a[1].imm < 8;
				break;
			case IR_CAST:
				ok = in->a[0].kind == IRO_REG && narrow_uint(f->regs[in->a[0].reg].ty) &&
				     f->regs[in->a[0].reg].ty->bits <= f->regs[d].ty->bits;
				break;
			default:
				break;
			}
			for (uint32_t k = 0; k < in->n && ok; k++)
				if (in->a[k].kind == IRO_REG && in->op != IR_CAST &&
				    (in->a[k].reg >= nr || !narrow_uint(f->regs[in->a[k].reg].ty)))
					ok = 0;
			if (ok && f->nregs < IR_MAX_REGS - 1) {
				wide[d] = ir_reg_new(ir, f, u32, f->regs[d].name);
				n++;
			}
		}
	if (!n) {
		arena_free(&tmp);
		return 0;
	}
	/* rewrite: each candidate onto its wide register; its readers */
	for (uint32_t b = 0; b < nb; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			int cand = in->dst < nr && wide[in->dst] != IR_NONE;
			int cmp_imm = (ir_op_flags(in->op) & IR_CMP) && in->n == 2 &&
				      (in->a[0].kind == IRO_IMM || in->a[1].kind == IRO_IMM);
			for (uint32_t k = 0; k < in->n; k++) {
				if (in->a[k].kind != IRO_REG || in->a[k].reg >= nr || wide[in->a[k].reg] == IR_NONE)
					continue;
				if (cand || in->op == IR_CAST || cmp_imm) {
					in->a[k].reg = wide[in->a[k].reg];
				}
			}
			if (!cand)
				continue;
			uint32_t d = in->dst;
			/* the narrow operands that are no candidates, cast up */
			for (uint32_t k = 0; k < in->n; k++) {
				if (in->a[k].kind != IRO_REG || in->a[k].reg >= f->nregs ||
				    f->regs[in->a[k].reg].ty == u32 || in->op == IR_CAST)
					continue;
				uint32_t w = ir_reg_new(ir, f, u32, NULL);
				struct ir_opnd *o = arena_alloc(&ir->a, sizeof *o);
				*o = in->a[k];
				struct ir_insn c = {0};
				c.op = IR_CAST;
				c.dst = w;
				c.a = o;
				c.n = 1;
				c.sret = IR_NONE;
				c.sp = in->sp;
				in->a[k].reg = w;
				block_insert_at(ir, bb, i, &c);
				i++;
				in = &bb->ins[i];
			}
			in->dst = wide[d];
			/* d itself, cast down after it (dead when every reader took
			 * the wide register) */
			struct ir_opnd *o = arena_alloc(&ir->a, sizeof *o);
			*o = (struct ir_opnd){IRO_REG, wide[d], 0};
			struct ir_insn c = {0};
			c.op = IR_CAST;
			c.dst = d;
			c.a = o;
			c.n = 1;
			c.sret = IR_NONE;
			c.sp = in->sp;
			block_insert_at(ir, bb, i + 1, &c);
			i++;
		}
	}
	arena_free(&tmp);
	return n;
}

/* ---- Pass 0b: an array's length computed again ----------------------- */

#define LENCSE_MAX 1024u   /* lengths of one function the pass looks at */

/* Is in `%d = len %p` of a slice or a capacity array, d written there
 * alone and p written once (or a parameter never written), p's length
 * facts kept (opt_roots_stable)? */
static int len_candidate(const struct ir_func *f, const struct opt_roots *R, const uint32_t *ndef,
			 const struct ir_insn *in)
{
	if (in->op != IR_LEN || in->n != 1 || in->a[0].kind != IRO_REG || in->a[0].reg >= f->nregs ||
	    in->dst == IR_NONE || in->dst >= f->nregs || in->dst < f->nparams || ndef[in->dst] != 1)
		return 0;
	uint32_t p = in->a[0].reg;
	if (!((p < f->nparams && ndef[p] == 0) || (p >= f->nparams && ndef[p] == 1)))
		return 0;
	const struct type *t = f->regs[p].ty;
	if (!t || t->kind != TY_REF || !t->a || t->a->kind != TY_ARRAY)
		return 0;
	return t->a->sub == ARR_FROZEN || (t->a->sub == ARR_CAP && opt_roots_stable(R, p));
}

/* May in change the length of the array at p (a slice's never changes)? */
static int len_killed(const struct ir_func *f, const struct opt_roots *R, const struct ir_insn *in,
		      uint32_t p)
{
	const struct type *t = f->regs[p].ty;
	if (t->a->sub == ARR_FROZEN)
		return 0;
	return opt_len_kill(R, in, p);
}

/* `len p` where an earlier `%d = len p` is available — computed on every
 * path to it, with nothing since that may change p's length (docs/passes.md
 * §5.1) — is `copy %d`: an available-expressions analysis over the lengths
 * (each path passes the earlier one, so it dominates). Copy propagation
 * then reads d. */
static void pass_lencse(struct ir_program *ir, struct ir_func *f)
{
	uint32_t nr = f->nregs, nb = f->nblocks;
	if (!nr || !nb)
		return;
	arena tmp = {0};
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			uint32_t d = f->blocks[b].ins[i].dst;
			if (d != IR_NONE && d < nr)
				ndef[d]++;
		}
	struct opt_roots R;
	opt_roots_build(&tmp, ir, f, &R);
	/* the candidates, and the arrays they read (a group each) */
	uint32_t *cp = arena_alloc(&tmp, LENCSE_MAX * sizeof *cp);   /* candidate -> array register */
	uint32_t *cd = arena_alloc(&tmp, LENCSE_MAX * sizeof *cd);   /* candidate -> its register */
	uint32_t *cg = arena_alloc(&tmp, LENCSE_MAX * sizeof *cg);   /* candidate -> group */
	uint32_t *gp = arena_alloc(&tmp, LENCSE_MAX * sizeof *gp);   /* group -> array register */
	uint32_t *cand = arena_alloc(&tmp, nr * sizeof *cand);       /* len's register -> candidate */
	uint32_t nc = 0, ng = 0;
	for (uint32_t r = 0; r < nr; r++)
		cand[r] = IR_NONE;
	for (uint32_t b = 0; b < nb && nc < LENCSE_MAX; b++)
		for (uint32_t i = 0; i < f->blocks[b].n && nc < LENCSE_MAX; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (!len_candidate(f, &R, ndef, in))
				continue;
			uint32_t p = in->a[0].reg, g = 0;
			while (g < ng && gp[g] != p)
				g++;
			if (g == ng)
				gp[ng++] = p;
			cp[nc] = p;
			cd[nc] = in->dst;
			cg[nc] = g;
			cand[in->dst] = nc++;
		}
	if (nc < 2) {
		arena_free(&tmp);
		return;
	}
	uint32_t cw = bs_words(nc);
	/* per group, the candidates of it (a mask) */
	uint64_t *gmask = arena_alloc(&tmp, (size_t)ng * cw * sizeof *gmask);
	for (uint32_t c = 0; c < nc; c++)
		bs_set(gmask + (size_t)cg[c] * cw, c);
	uint64_t *gen = arena_alloc(&tmp, (size_t)nb * cw * sizeof *gen);
	uint64_t *kill = arena_alloc(&tmp, (size_t)nb * cw * sizeof *kill);
	uint64_t *in_s = arena_alloc(&tmp, (size_t)nb * cw * sizeof *in_s);
	uint64_t *out_s = arena_alloc(&tmp, (size_t)nb * cw * sizeof *out_s);
	for (uint32_t b = 0; b < nb; b++) {
		uint64_t *G = gen + (size_t)b * cw, *K = kill + (size_t)b * cw;
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (opt_len_writer(in))
				for (uint32_t g = 0; g < ng; g++)
					if (len_killed(f, &R, in, gp[g])) {
						const uint64_t *m = gmask + (size_t)g * cw;
						for (uint32_t w = 0; w < cw; w++) {
							K[w] |= m[w];
							G[w] &= ~m[w];
						}
					}
			if (in->op == IR_LEN && in->dst < nr && cand[in->dst] != IR_NONE)
				bs_set(G, cand[in->dst]);
		}
		memset(out_s + (size_t)b * cw, b ? 0xFF : 0, cw * sizeof *out_s);
		if (!b)
			memcpy(out_s, G, cw * sizeof *out_s);
	}
	/* predecessors */
	uint32_t *npred = arena_alloc(&tmp, (nb + 1) * sizeof *npred);
	uint32_t ne = 0;
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++)
			npred[t->succ[k]]++, ne++;
	}
	uint32_t *poff = arena_alloc(&tmp, (nb + 1) * sizeof *poff);
	uint32_t *preds = arena_alloc(&tmp, (ne + 1) * sizeof *preds);
	for (uint32_t b = 0, o = 0; b <= nb; b++) {
		poff[b] = o;
		if (b < nb)
			o += npred[b], npred[b] = 0;
	}
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++)
			preds[poff[t->succ[k]] + npred[t->succ[k]]++] = b;
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 1; b < nb; b++) {
			uint64_t *I = in_s + (size_t)b * cw, *O = out_s + (size_t)b * cw;
			const uint64_t *G = gen + (size_t)b * cw, *K = kill + (size_t)b * cw;
			for (uint32_t w = 0; w < cw; w++) {
				uint64_t v = poff[b] == poff[b + 1] ? 0 : ~UINT64_C(0);
				for (uint32_t q = poff[b]; q < poff[b + 1]; q++)
					v &= out_s[(size_t)preds[q] * cw + w];
				I[w] = v;
				uint64_t o = (v & ~K[w]) | G[w];
				if (o != O[w]) {
					O[w] = o;
					changed = 1;
				}
			}
		}
	}
	/* rewrite */
	uint64_t *av = arena_alloc(&tmp, cw * sizeof *av);
	uint32_t done = 0;
	for (uint32_t b = 0; b < nb; b++) {
		memcpy(av, in_s + (size_t)b * cw, cw * sizeof *av);
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			if (opt_len_writer(in))
				for (uint32_t g = 0; g < ng; g++)
					if (len_killed(f, &R, in, gp[g])) {
						const uint64_t *m = gmask + (size_t)g * cw;
						for (uint32_t w = 0; w < cw; w++)
							av[w] &= ~m[w];
					}
			if (in->op != IR_LEN || in->dst >= nr || cand[in->dst] == IR_NONE)
				continue;
			uint32_t c = cand[in->dst], k = IR_NONE;
			const uint64_t *m = gmask + (size_t)cg[c] * cw;
			for (uint32_t w = 0; w < cw && k == IR_NONE; w++) {
				uint64_t x = av[w] & m[w];
				if (w == c / 64u)
					x &= ~(UINT64_C(1) << (c % 64u));
				if (x)
					k = w * 64u + (uint32_t)__builtin_ctzll(x);
			}
			if (k != IR_NONE && f->regs[cd[k]].ty == f->regs[in->dst].ty) {
				struct ir_opnd *o = arena_alloc(&ir->a, sizeof *o);
				o->kind = IRO_REG;
				o->reg = cd[k];
				o->imm = 0;
				in->op = IR_COPY;
				in->a = o;
				in->n = 1;
				done++;
			}
			bs_set(av, c);
		}
	}
	(void)done;
	arena_free(&tmp);
}

/* ---- Pass 3b: the same value computed twice in a block ------------------ */

/* An arithmetic, logic, shift or comparison instruction, or a static's
 * address: its result depends on its operands alone. Not the addresses
 * the selector folds into an access (elem, field, slot) nor a cast it
 * folds into an index: two of those cost nothing more than one; an
 * address a constant away that is the base of an element (both of them)
 * is the same value twice (pass_cse). */
static int insn_is_cse(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_ADD: case IR_SUB: case IR_MUL: case IR_AND: case IR_OR: case IR_XOR:
	case IR_SHL: case IR_SHR: case IR_NEG: case IR_NOT:
	case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE:
	case IR_GLOBAL:
		return 1;
	default:
		return 0;
	}
}

static int same_value(const struct ir_func *f, const struct ir_insn *a, const struct ir_insn *b)
{
	if (a->op != b->op || a->n != b->n || a->ty != b->ty || a->k != b->k || a->j != b->j ||
	    a->glob != b->glob || a->space != b->space || a->aux != b->aux ||
	    f->regs[a->dst].ty != f->regs[b->dst].ty)
		return 0;
	for (uint32_t k = 0; k < a->n; k++) {
		if (a->a[k].kind != b->a[k].kind)
			return 0;
		if (a->a[k].kind == IRO_IMM ? a->a[k].imm != b->a[k].imm : a->a[k].reg != b->a[k].reg)
			return 0;
	}
	return 1;
}

/* In a block, an instruction that computes what an earlier one computed
 * (the same operation on the same operands, none written between) goes,
 * and its readers read the earlier one's result: both results written
 * only there, the later one read only in this block. */
static void pass_cse(struct ir_func *f)
{
	uint32_t nr = f->nregs;
	if (!nr)
		return;
	arena tmp = {0};
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	uint32_t *nuse = arena_alloc(&tmp, nr * sizeof *nuse);
	uint32_t *buse = arena_alloc(&tmp, nr * sizeof *buse);
	memset(ndef, 0, nr * sizeof *ndef);
	memset(nuse, 0, nr * sizeof *nuse);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
					nuse[in->a[k].reg]++;
			if (in->sret != IR_NONE && in->sret < nr)
				nuse[in->sret]++;
			if (in->dst != IR_NONE && in->dst < nr)
				ndef[in->dst]++;
		}
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		memset(buse, 0, nr * sizeof *buse);
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
					buse[in->a[k].reg]++;
			if (in->sret != IR_NONE && in->sret < nr)
				buse[in->sret]++;
		}
		for (uint32_t i = 1; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			uint32_t d = in->dst;
			if (d == IR_NONE || d >= nr || d < f->nparams || ndef[d] != 1 || buse[d] != nuse[d] ||
			    !(insn_is_cse(in) || len_of_slice(f, in) ||
			      (folds_into_access(in) && in->op != IR_COPY && !only_accessed(f, d))))
				continue;
			uint32_t j = i;
			while (j-- > 0) {
				const struct ir_insn *e = &bb->ins[j];
				if (e->dst != IR_NONE && e->dst < nr && e->dst >= f->nparams &&
				    ndef[e->dst] == 1 && same_value(f, e, in) &&
				    (insn_is_cse(e) || len_of_slice(f, e) || !only_accessed(f, e->dst)))
					break;
				/* an operand written here: what is before computed another value */
				int w = 0;
				for (uint32_t k = 0; k < in->n; k++)
					if (in->a[k].kind == IRO_REG && e->dst == in->a[k].reg)
						w = 1;
				if (w) {
					j = UINT32_MAX;
					break;
				}
			}
			if (j == UINT32_MAX)
				continue;
			uint32_t keep = bb->ins[j].dst;
			for (uint32_t q = i + 1; q < bb->n; q++) {
				struct ir_insn *u = &bb->ins[q];
				for (uint32_t k = 0; k < u->n; k++)
					if (u->a[k].kind == IRO_REG && u->a[k].reg == d)
						u->a[k].reg = keep;
				if (u->sret == d)
					u->sret = keep;
			}
			nuse[keep] += nuse[d];
			buse[keep] += buse[d];
			nuse[d] = buse[d] = 0;
			ndef[d] = 0;
			memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
			bb->n--;
			i--;
		}
		/* A check the same as an earlier one of the block (the same
		 * condition on the same operands, none written between) cannot
		 * fail where that one passed: it goes. Its operands were read
		 * twice; the counts above only ever err high. */
		for (uint32_t i = 1; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			if (!(ir_op_flags(in->op) & IR_CHECK))
				continue;
			uint32_t j = i;
			while (j-- > 0) {
				const struct ir_insn *e = &bb->ins[j];
				if (e->op == in->op && e->ty == in->ty && e->n == in->n) {
					uint32_t k = 0;
					for (; k < in->n; k++)
						if (e->a[k].kind != in->a[k].kind ||
						    (in->a[k].kind == IRO_IMM ? e->a[k].imm != in->a[k].imm
									      : e->a[k].reg != in->a[k].reg))
							break;
					if (k == in->n)
						break;
				}
				int w = 0;
				for (uint32_t k = 0; k < in->n; k++)
					if (in->a[k].kind == IRO_REG && e->dst == in->a[k].reg)
						w = 1;
				if (w) {
					j = UINT32_MAX;
					break;
				}
			}
			if (j == UINT32_MAX)
				continue;
			memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
			bb->n--;
			i--;
		}
	}
	arena_free(&tmp);
}

/* ---- Pass 4: sinking single-use producers to their use ----------------- */

/* The producers the AArch64 selector folds into the instruction right after
 * them (docs/host.md §17): a shift by an immediate into a shifted operand
 * or a rotate, an element's or a field's address into a load's or a store's
 * addressing mode, a widening cast into an index, a `not` into a bic, orn
 * or eon. */
static int insn_is_sinkable(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_SHL:
	case IR_SHR:
		return in->n == 2 && in->a[1].kind == IRO_IMM;
	case IR_ELEM:
	case IR_FIELD:
	case IR_CAST:
	case IR_NOT:
		return 1;
	default:
		return 0;
	}
}

/* Moves each such producer whose result is read once, later in its own
 * block, to just before that reader, when nothing between writes one of
 * its operands and no call is between (its operands would cross it). Last
 * to first, so that a chain (a cast, its element, the load) ends adjacent.
 * After scheduling, which spreads them for latency an out-of-order core
 * hides anyway. */
static void pass_sink(struct ir_func *f)
{
	uint32_t nr = f->nregs;
	if (!nr)
		return;
	arena tmp = {0};
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	uint32_t *nuse = arena_alloc(&tmp, nr * sizeof *nuse);
	memset(ndef, 0, nr * sizeof *ndef);
	memset(nuse, 0, nr * sizeof *nuse);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
					nuse[in->a[k].reg]++;
			if (in->sret != IR_NONE && in->sret < nr)
				nuse[in->sret]++;
			if (in->dst != IR_NONE && in->dst < nr)
				ndef[in->dst]++;
		}
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = bb->n ? bb->n - 1 : 0; i-- > 0;) {
			struct ir_insn p = bb->ins[i];
			uint32_t d = p.dst;
			if (!insn_is_sinkable(&p) || d == IR_NONE || d >= nr || d < f->nparams ||
			    ndef[d] != 1 || nuse[d] != 1)
				continue;
			uint32_t j = i + 1;
			for (; j < bb->n; j++) {
				const struct ir_insn *q = &bb->ins[j];
				if (insn_reads_reg(q, d))
					break;
				if (q->op == IR_CALL || q->op == IR_INTRINSIC)
					break;
				int clobbers = 0;
				for (uint32_t k = 0; k < p.n; k++)
					if (p.a[k].kind == IRO_REG && q->dst == p.a[k].reg)
						clobbers = 1;
				if (clobbers)
					break;
			}
			if (j >= bb->n || !insn_reads_reg(&bb->ins[j], d))
				continue;
			/* before the producers already sunk next to the same reader
			 * (an element's index cast stays next to its element) */
			uint32_t t = j;
			/* a store's address goes right before it, after what its value
			 * needs, so the selector folds it into the access */
			int addr = bb->ins[j].op == IR_STORE && bb->ins[j].a[0].kind == IRO_REG &&
				   bb->ins[j].a[0].reg == d;
			while (!addr && t - 1 > i && insn_is_sinkable(&bb->ins[t - 1]) &&
			       bb->ins[t - 1].dst != IR_NONE && insn_reads_reg(&bb->ins[j], bb->ins[t - 1].dst))
				t--;
			if (t - 1 == i)
				continue;
			memmove(&bb->ins[i], &bb->ins[i + 1], (t - 1 - i) * sizeof *bb->ins);
			bb->ins[t - 1] = p;
		}
		/* a rotate (two shifts of one register and their or, xor or add,
		 * adjacent now) read once later in the block: the three move to
		 * just before that reader, where a logical one takes it as its
		 * rotated operand */
		for (uint32_t i = bb->n ? bb->n - 1 : 0; i-- > 2;) {
			const struct ir_insn *o = &bb->ins[i], *x = &bb->ins[i - 2], *y = &bb->ins[i - 1];
			uint32_t d = o->dst;
			if ((o->op != IR_OR && o->op != IR_XOR && o->op != IR_ADD) || o->n != 2 ||
			    d == IR_NONE || d >= nr || d < f->nparams || ndef[d] != 1 || nuse[d] != 1 ||
			    !insn_is_sinkable(x) || !insn_is_sinkable(y) || (x->op != IR_SHL && x->op != IR_SHR) ||
			    (y->op != IR_SHL && y->op != IR_SHR) || x->a[0].kind != IRO_REG ||
			    y->a[0].kind != IRO_REG || x->a[0].reg != y->a[0].reg ||
			    o->a[0].kind != IRO_REG || o->a[1].kind != IRO_REG ||
			    !((o->a[0].reg == x->dst && o->a[1].reg == y->dst) ||
			      (o->a[0].reg == y->dst && o->a[1].reg == x->dst)))
				continue;
			uint32_t src = x->a[0].reg, j = i + 1;
			for (; j < bb->n; j++) {
				const struct ir_insn *q = &bb->ins[j];
				if (insn_reads_reg(q, d) || q->op == IR_CALL || q->op == IR_INTRINSIC ||
				    q->dst == src)
					break;
			}
			if (j >= bb->n || !insn_reads_reg(&bb->ins[j], d) || j == i + 1)
				continue;
			struct ir_insn three[3] = {bb->ins[i - 2], bb->ins[i - 1], bb->ins[i]};
			memmove(&bb->ins[i - 2], &bb->ins[i + 1], (j - 1 - i) * sizeof *bb->ins);
			memcpy(&bb->ins[j - 3], three, sizeof three);
			i -= 2;
		}
	}
	arena_free(&tmp);
}

/* ---- public entry point -------------------------------------------------- */

void opt_speed_run(struct ir_program *ir)
{
	if (!ir)
		return;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (!f || !(f->flags & IRF_LOWERED) || (f->flags & IRF_EXTERN) || !f->nblocks)
			continue;
		pass_thread(ir, f);
		pass_copyprop(f);
		pass_lencse(ir, f);
		pass_copyprop(f);
		pass_licm(ir, f);
		pass_memfwd(f);
		pass_copyprop(f);
		pass_dce(f);
		pass_cse(f);
		opt_checks_again(ir, f);
		pass_version(ir, f);
		if (pass_slicebase(ir, f))
			pass_lencse(ir, f), pass_copyprop(f), pass_licm(ir, f);
		if (pass_widen(ir, f))
			pass_dce(f);
		pass_pow2(f);
		pass_layout(f);
		pass_rotate(ir, f);
		pass_schedule(f);
		pass_sink(f);
	}
}
