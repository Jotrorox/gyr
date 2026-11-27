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
#include "types.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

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
				if (!insn_is_pure(in) || in->dst == IR_NONE || in->dst >= nr ||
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

static struct mdesc mem_desc(const struct memfn *M, uint32_t r)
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

static int mem_may_alias(const struct mdesc *a, uint32_t sa, const struct mdesc *b, uint32_t sb)
{
	if (!a->known || !b->known)
		return 1;
	if (a->root != b->root)
		return !((a->root & MROOT_SLOT) && (b->root & MROOT_SLOT));
	return a->lo < b->hi + (int64_t)sb && b->lo < a->hi + (int64_t)sa;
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

struct mknown {
	uint32_t addr;          /* the address register */
	struct mdesc d;
	uint32_t size;
	struct type *ty;        /* the value's type */
	struct ir_opnd val;
};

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
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		uint32_t nk = 0;
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			if (in->op == IR_LOAD && in->space != IRS_IO && in->a[0].kind == IRO_REG &&
			    in->dst != IR_NONE && in->dst < nr) {
				struct mdesc d = mem_desc(&M, in->a[0].reg);
				uint32_t sz = mem_size(f, in);
				struct type *ty = f->regs[in->dst].ty;
				uint32_t hit = UINT32_MAX;
				for (uint32_t k = 0; k < nk && hit == UINT32_MAX; k++)
					if (K[k].ty == ty && (K[k].addr == in->a[0].reg || mem_same(&K[k].d, K[k].size, &d, sz)))
						hit = k;
				if (hit != UINT32_MAX && !(K[hit].val.kind == IRO_REG && K[hit].val.reg == in->dst)) {
					in->op = IR_COPY;
					in->space = 0;
					in->a[0] = K[hit].val;
				}
			} else if (in->op == IR_STORE && in->space != IRS_IO && in->a[0].kind == IRO_REG) {
				struct mdesc d = mem_desc(&M, in->a[0].reg);
				uint32_t sz = mem_size(f, in);
				uint32_t w = 0;
				for (uint32_t k = 0; k < nk; k++)
					if (!mem_may_alias(&K[k].d, K[k].size, &d, sz))
						K[w++] = K[k];
				nk = w;
				struct type *ty = in->a[1].kind == IRO_REG && in->a[1].reg < nr ? f->regs[in->a[1].reg].ty
												  : mem_pointee(f, &in->a[0]);
				if (nk < MEM_MAX_KNOWN && ty && ty == mem_pointee(f, &in->a[0])) {
					K[nk].addr = in->a[0].reg;
					K[nk].d = d;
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
				K[nk].size = mem_size(f, in);
				K[nk].ty = f->regs[in->dst].ty;
				K[nk].val.kind = IRO_REG;
				K[nk].val.reg = in->dst;
				K[nk].val.imm = 0;
				nk++;
			}
		}
		/* dead stores, backward */
		nk = 0;
		for (uint32_t i = bb->n; i-- > 0;) {
			struct ir_insn *in = &bb->ins[i];
			if (in->op == IR_STORE && in->space != IRS_IO && in->a[0].kind == IRO_REG) {
				struct mdesc d = mem_desc(&M, in->a[0].reg);
				uint32_t sz = mem_size(f, in);
				int dead = 0;
				for (uint32_t k = 0; k < nk && !dead; k++)
					dead = mem_same(&K[k].d, K[k].size, &d, sz);
				if (dead) {
					memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
					bb->n--;
					continue;
				}
				if (d.known && d.lo == d.hi && nk < MEM_MAX_KNOWN) {
					K[nk].d = d;
					K[nk].size = sz;
					nk++;
				}
			} else if (in->op == IR_LOAD && in->a[0].kind == IRO_REG) {
				struct mdesc d = mem_desc(&M, in->a[0].reg);
				uint32_t sz = mem_size(f, in), w = 0;
				for (uint32_t k = 0; k < nk; k++)
					if (!mem_may_alias(&K[k].d, K[k].size, &d, sz))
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
			while (t - 1 > i && insn_is_sinkable(&bb->ins[t - 1]) &&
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
		pass_licm(ir, f);
		pass_layout(f);
		pass_rotate(ir, f);
		pass_memfwd(f);
		pass_copyprop(f);
		pass_dce(f);
		pass_cse(f);
		opt_checks_again(ir, f);
		pass_schedule(f);
		pass_sink(f);
	}
}
