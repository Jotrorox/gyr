/* Speed-oriented whole-function IR passes (opt = "speed").
 *
 * Runs three passes per lowered function:
 *   1. Simple Loop-Invariant Code Motion (LICM) on single-preheader natural loops
 *   2. Loop-nesting block layout (hot fallthrough, cold trap blocks at end)
 *   3. Register-pressure-aware local instruction scheduling
 *
 * Notice we run LICM before final block layout (both compute dominators and
 * natural loops cleanly) so hoisted instructions land in the preheader before
 * layout and local scheduling arrange blocks and instructions. */

#include "opt_speed.h"
#include "arena.h"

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

/* ---- Pass 1: Simple LICM ------------------------------------------------- */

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
		 * loop header `h` (since `h` dominates every block and exit in the
		 * loop, hoisting from `h` into `pre` is guaranteed safe whenever
		 * dst is not live-in at `h`, defined once in L, and not read in
		 * `h` before its def). */
		uint64_t *pre_defs = def_out + (size_t)pre * rw;
		const uint64_t *hdr_live = live_in + (size_t)h * rw;
		struct ir_block *hbb = &f->blocks[h];

		for (int changed = 1; changed;) {
			changed = 0;
			for (uint32_t i = 0; i + 1 < hbb->n; i++) {
				struct ir_insn *in = &hbb->ins[i];
				if (!insn_is_pure(in) || in->dst == IR_NONE || in->dst >= nr)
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

/* ---- public entry point -------------------------------------------------- */

void opt_speed_run(struct ir_program *ir)
{
	if (!ir)
		return;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (!f || !(f->flags & IRF_LOWERED) || (f->flags & IRF_EXTERN) || !f->nblocks)
			continue;
		pass_licm(ir, f);
		pass_layout(f);
		pass_schedule(f);
	}
}
