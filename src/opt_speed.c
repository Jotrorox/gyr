/* Speed-oriented whole-function IR passes (opt = "speed").
 *
 * Runs, per lowered function, in the order docs/host.md §17 lists them:
 * jump threading, copies and lengths computed again, LICM (lengths and
 * invariant loads too), values in memory, copies, CSE with repeated
 * checks and docs/passes.md §5's checks once more, loop versioning,
 * slices across loops, narrow values in 32 bits, multiplications by a
 * power of two, block layout, loop rotation, scheduling and sinking. */

#include "opt_speed.h"
#include "arena.h"
#include "opt.h"
#include "opt_alias.h"
#include "comptime.h"
#include "host.h"
#include "types.h"
#include "types_impl.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void pass_copyprop(struct ir_func *f);
static uint32_t pass_version(struct ir_program *ir, struct ir_func *f);
static uint32_t pass_promote(struct ir_program *ir, struct ir_func *f);
static uint32_t pass_coalesce(struct ir_func *f);
static uint32_t pass_known(struct ir_program *ir, struct ir_func *f);
static uint32_t pass_switch(struct ir_program *ir, struct ir_func *f);
static uint32_t pass_fold_sums(struct ir_program *ir, struct ir_func *f);
static uint32_t pass_copyfwd(struct ir_program *ir, struct ir_func *f);
static uint32_t pass_widen(struct ir_program *ir, struct ir_func *f);
static uint32_t pass_slicebase(struct ir_program *ir, struct ir_func *f);
static void pass_avail(struct ir_program *ir, struct ir_func *f);
static uint32_t pass_lenreg(struct ir_program *ir, struct ir_func *f);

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
	case IR_DIV:
	case IR_REM:
		/* by a constant other than 0 and -1: no division by zero, no
		 * MIN / -1 (scene's `f % 7` in its inner loop) */
		return in->n == 2 && in->a[1].kind == IRO_IMM && in->a[1].imm != 0 && in->a[1].imm != -1;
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

/* Adds (add = 1) or takes back (add = 0) in nread what in reads other
 * than as the address of a load or a store. With all of a function's
 * instructions counted, a register with nread 0 is read only as such an
 * address (where an address a constant away folds into the access); an
 * element at a register index of it reads it as a base it cannot fold. */
static void count_reads(uint32_t *nread, uint32_t nr, const struct ir_insn *in, int add)
{
	for (uint32_t k = 0; k < in->n; k++)
		if (in->a[k].kind == IRO_REG && in->a[k].reg < nr &&
		    !(k == 0 && (in->op == IR_LOAD || in->op == IR_STORE)))
			nread[in->a[k].reg] += add ? 1u : UINT32_MAX;
	if (in->sret != IR_NONE && in->sret < nr)
		nread[in->sret] += add ? 1u : UINT32_MAX;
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

static struct ir_insn insn_own(struct ir_program *ir, const struct ir_insn *in);

static void block_insert_before_term(struct ir_program *ir, struct ir_block *bb,
				     const struct ir_insn *in0)
{
	struct ir_insn own = insn_own(ir, in0);
	const struct ir_insn *in = &own;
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

/* in with operand and successor arrays of its own (passes rewrite operands
 * in place, so two instructions never share an array). */
static struct ir_insn insn_own(struct ir_program *ir, const struct ir_insn *in)
{
	struct ir_insn c = *in;
	if (in->n) {
		c.a = arena_alloc(&ir->a, in->n * sizeof *c.a);
		memcpy(c.a, in->a, in->n * sizeof *c.a);
	}
	if (in->nsucc) {
		c.succ = arena_alloc(&ir->a, in->nsucc * sizeof *c.succ);
		memcpy(c.succ, in->succ, in->nsucc * sizeof *c.succ);
	}
	return c;
}

static int writes_memory(const struct ir_insn *in);

/* The instructions of the loop body that write memory or a length, all
 * that licm_len() and licm_load() ask about, into out (room for each of
 * f's instructions); returns how many. */
static uint32_t loop_writers(const struct ir_func *f, const uint64_t *body, const struct ir_insn **out)
{
	uint32_t n = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; bs_get(body, b) && i < f->blocks[b].n; i++)
			if (writes_memory(&f->blocks[b].ins[i]) || opt_len_writer(&f->blocks[b].ins[i]))
				out[n++] = &f->blocks[b].ins[i];
	return n;
}

/* `len p` of a slice, or of a capacity array whose length nothing in the
 * loop may change (docs/passes.md §5.1): the same value on every
 * iteration, and p, a reference, is valid wherever it is defined, so
 * reading it before the loop is safe even when the loop runs no
 * iteration. */
static int licm_len(const struct ir_func *f, const struct opt_roots *R,
		    const struct ir_insn *const *writers, uint32_t nwriters, const struct ir_insn *in)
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
	for (uint32_t i = 0; i < nwriters; i++)
		if (opt_len_kill(R, writers[i], p))
			return 0;
	return 1;
}

/* in placed at index at of bb (what was there and after moves down) */
static void block_insert_at(struct ir_program *ir, struct ir_block *bb, uint32_t at,
			    const struct ir_insn *in0)
{
	struct ir_insn own = insn_own(ir, in0);
	const struct ir_insn *in = &own;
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

/* May in write memory (a store, a copy or fill, a length, a tag, a call,
 * an intrinsic that is not pure)? */
static int writes_memory(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_STORE: case IR_MEMCPY: case IR_FILL: case IR_SET_LEN: case IR_SET_TAG:
	case IR_FIELD_RMW: case IR_CALL: case IR_INTRINSIC: case IR_FUTURE: case IR_SPAWN:
	case IR_CANCEL: case IR_AWAIT_TAKE: case IR_ISR_ENTER:
		return 1;
	default:
		return 0;
	}
}

/* Is the address in r valid wherever r is defined: a static's, a slot's,
 * a reference parameter never written, a field of one, an element of a
 * fixed array at an index below its length? (A reference is never
 * dangling or null; an element at a register index is checked first.) */
static int addr_always_valid(const struct ir_func *f, const uint32_t *ndef,
			     const struct ir_insn *const *def, uint32_t r)
{
	for (int step = 0; step < 32; step++) {
		if (r >= f->nregs)
			return 0;
		if (r < f->nparams)
			return !ndef[r] && f->regs[r].ty && f->regs[r].ty->kind == TY_REF;
		if (ndef[r] != 1)
			return 0;
		const struct ir_insn *in = def[r];
		switch (in->op) {
		case IR_GLOBAL: case IR_ADDR:
			return 1;
		case IR_COPY: case IR_FIELD:
			if (in->a[0].kind != IRO_REG)
				return 0;
			r = in->a[0].reg;
			continue;
		case IR_ELEM: {
			if (in->a[0].kind != IRO_REG || in->a[1].kind != IRO_IMM || in->a[0].reg >= f->nregs)
				return 0;
			const struct type *t = f->regs[in->a[0].reg].ty;
			if (!t || t->kind != TY_REF || !t->a || t->a->kind != TY_ARRAY || t->a->sub != ARR_FIXED ||
			    in->a[1].imm < 0 || (uint64_t)in->a[1].imm >= t->a->len)
				return 0;
			r = in->a[0].reg;
			continue;
		}
		default:
			return 0;
		}
	}
	return 0;
}

/* A load of RAM or flash at an address valid before the loop, that
 * nothing in the loop may write (each writer of memory there is a store
 * or copy into an array of another root, docs/passes.md §5.1): the same
 * value on every iteration, safe to read before it. */
static int licm_load(const struct ir_func *f, const struct opt_roots *R, const uint32_t *ndef,
		     const struct ir_insn *const *def, const struct ir_insn *const *writers,
		     uint32_t nwriters, const struct ir_insn *in)
{
	if (in->op != IR_LOAD || (in->space != IRS_RAM && in->space != IRS_FLASH) || in->n != 1 ||
	    in->a[0].kind != IRO_REG || !addr_always_valid(f, ndef, def, in->a[0].reg) ||
	    !opt_roots_stable(R, in->a[0].reg) || R->kind[in->a[0].reg] == AR_UNKNOWN)
		return 0;
	if (in->space == IRS_FLASH)
		return 1;
	for (uint32_t i = 0; i < nwriters; i++) {
		const struct ir_insn *w = writers[i];
		if (!writes_memory(w))
			continue;
		if ((w->op == IR_STORE || w->op == IR_MEMCPY || w->op == IR_FILL || w->op == IR_SET_LEN ||
		     w->op == IR_SET_TAG) &&
		    w->n && w->a[0].kind == IRO_REG && w->space != IRS_IO &&
		    !opt_roots_may_alias(R, w->a[0].reg, in->a[0].reg))
			continue;
		return 0;
	}
	return 1;
}

/* An instruction that passed LICM's fixed checks. Each register
 * operand still defined inside the loop contributes one to wait. */
struct licm_cand {
	uint32_t b, i;         /* where it was when the loop's walk began */
	uint32_t wait;
	uint32_t hoisted;
};

/* A candidate waiting for a register, and the next one that does. */
struct licm_user {
	uint32_t cand, next;
};

/* A min-heap of candidate numbers: the candidates are numbered in the
 * order of the loop's instructions. */
static void heap_push(uint32_t *h, uint32_t *n, uint32_t v)
{
	uint32_t i = (*n)++;
	while (i && h[(i - 1) / 2] > v) {
		h[i] = h[(i - 1) / 2];
		i = (i - 1) / 2;
	}
	h[i] = v;
}

static uint32_t heap_pop(uint32_t *h, uint32_t *n)
{
	uint32_t top = h[0], v = h[--*n], i = 0;
	for (;;) {
		uint32_t c = 2 * i + 1;
		if (c >= *n)
			break;
		if (c + 1 < *n && h[c + 1] < h[c])
			c++;
		if (h[c] >= v)
			break;
		h[i] = h[c];
		i = c;
	}
	h[i] = v;
	return top;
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
	uint32_t *ndef_f = arena_alloc(&tmp, nr * sizeof *ndef_f);
	const struct ir_insn **def_f = arena_alloc(&tmp, nr * sizeof *def_f);
	uint32_t *nread = arena_alloc(&tmp, nr * sizeof *nread);  /* count_reads(): moving code changes none */
	uint32_t nins = 0, nops = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			uint32_t d = in->dst;
			if (d != IR_NONE && d < nr) {
				ndef_f[d]++;
				def_f[d] = in;
			}
			count_reads(nread, nr, in, 1);
			nins++;
			nops += in->n;
		}
	/* one loop's: its blocks, its instructions that write memory, those
	 * that may move, which of them wait for a register, which are ready */
	uint32_t *lblk = arena_alloc(&tmp, f->nblocks * sizeof *lblk);
	const struct ir_insn **writers = arena_alloc(&tmp, (nins + 1) * sizeof *writers);
	struct licm_cand *cand = arena_alloc(&tmp, (nins + 1) * sizeof *cand);
	struct licm_user *users = arena_alloc(&tmp, (nops + 1) * sizeof *users);
	uint32_t *first_user = arena_alloc(&tmp, nr * sizeof *first_user);  /* 1 + index in users, or 0 */
	uint32_t *ready = arena_alloc(&tmp, (nins + 1) * sizeof *ready);
	uint32_t *read_at = arena_alloc(&tmp, nr * sizeof *read_at);  /* the walk of a block that read it last */
	uint32_t walk = 0;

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
		uint32_t nlblk = 0, nwriters = loop_writers(f, body, writers);
		for (uint32_t b = 0; b < f->nblocks; b++)
			if (bs_get(body, b))
				lblk[nlblk++] = b;
		memset(defs_in_loop, 0, nr * sizeof *defs_in_loop);
		memset(first_user, 0, nr * sizeof *first_user);
		for (uint32_t x = 0; x < nlblk; x++) {
			const struct ir_block *bb = &f->blocks[lblk[x]];
			for (uint32_t i = 0; i < bb->n; i++) {
				uint32_t d = bb->ins[i].dst;
				if (d != IR_NONE && d < nr)
					defs_in_loop[d]++;
			}
		}

		/* Hoist chains of invariant instructions out of the loop's
		 * blocks. From the header `h`: since `h` dominates every
		 * block and exit in the loop, hoisting from `h` into `pre` is
		 * guaranteed safe whenever dst is not live-in at `h`, defined
		 * once in L, and not read in `h` before its def. From any other
		 * block of L the same holds for an instruction that cannot trap
		 * (insn_is_pure): run in `pre` it computes what it computes in
		 * the loop, and when dst is not live-in at `h` no read of dst in
		 * or after the loop can see a value from before the loop.
		 *
		 * The heap preserves the old scan order, including when a move
		 * makes an earlier instruction ready. Hoisting never writes
		 * memory, so only users of the destination can become ready.
		 * Leave instructions in place until the heap drains to keep
		 * definition and writer pointers valid throughout the walk. */
		uint64_t *pre_defs = def_out + (size_t)pre * rw;
		const uint64_t *hdr_live = live_in + (size_t)h * rw;
		uint32_t ncand = 0, nusers = 0, nready = 0, moved = 0;
		for (uint32_t x = 0; x < nlblk; x++) {
			uint32_t hb = lblk[x];
			const struct ir_block *hbb = &f->blocks[hb];
			walk++;
			for (uint32_t i = 0; i + 1 < hbb->n; i++) {
				const struct ir_insn *in = &hbb->ins[i];
				uint32_t d = in->dst;
				int may = d != IR_NONE && d < nr && defs_in_loop[d] == 1 && !bs_get(hdr_live, d) &&
					  read_at[d] != walk &&   /* not used earlier in hbb */
					  (insn_is_pure(in) || in->op == IR_LEN || in->op == IR_LOAD) &&
					  !(folds_into_access(in) && !nread[d]);
				/* All register operands must be loop-invariant and
				 * definitely defined at the end of `pre`, now or once
				 * the loop's one write of them has moved there. */
				uint32_t wait = 0;
				for (uint32_t k = 0; k < in->n && may; k++) {
					if (in->a[k].kind != IRO_REG)
						continue;
					uint32_t r = in->a[k].reg;
					if (r >= nr || defs_in_loop[r] > 1 || (!defs_in_loop[r] && !bs_get(pre_defs, r)))
						may = 0;
					else
						wait += defs_in_loop[r];
				}
				if (may) {
					cand[ncand] = (struct licm_cand){hb, i, wait, 0};
					for (uint32_t k = 0; k < in->n && wait; k++)
						if (in->a[k].kind == IRO_REG && defs_in_loop[in->a[k].reg]) {
							users[nusers] = (struct licm_user){ncand, first_user[in->a[k].reg]};
							first_user[in->a[k].reg] = ++nusers;
						}
					if (!wait)
						ready[nready++] = ncand;   /* ascending: a heap */
					ncand++;
				}
				for (uint32_t k = 0; k < in->n; k++)
					if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
						read_at[in->a[k].reg] = walk;
				if (in->sret != IR_NONE && in->sret < nr)
					read_at[in->sret] = walk;
			}
		}
		while (nready) {
			struct licm_cand *cd = &cand[heap_pop(ready, &nready)];
			const struct ir_insn *in = &f->blocks[cd->b].ins[cd->i];
			if (!insn_is_pure(in) && !licm_len(f, &R, writers, nwriters, in) &&
			    !licm_load(f, &R, ndef_f, def_f, writers, nwriters, in))
				continue;
			/* Hoist `in` into `pre` before its BR terminator. */
			block_insert_before_term(ir, pre_bb, in);
			cd->hoisted = 1;
			moved++;
			bs_set(pre_defs, in->dst);
			for (uint32_t u = first_user[in->dst]; u; u = users[u - 1].next)
				if (--cand[users[u - 1].cand].wait == 0)
					heap_push(ready, &nready, users[u - 1].cand);
		}
		if (!moved)
			continue;

		/* Remove what moved from the loop's blocks, and note where each
		 * register is written now. */
		uint32_t next = 0;
		for (uint32_t x = 0; x < nlblk; x++) {
			struct ir_block *bb = &f->blocks[lblk[x]];
			uint32_t n = 0;
			for (uint32_t i = 0; i < bb->n; i++) {
				if (next < ncand && cand[next].b == lblk[x] && cand[next].i == i) {
					if (cand[next++].hoisted)
						continue;
				}
				if (n != i)
					bb->ins[n] = bb->ins[i];
				if (bb->ins[n].dst != IR_NONE && bb->ins[n].dst < nr)
					def_f[bb->ins[n].dst] = &bb->ins[n];
				n++;
			}
			bb->n = n;
		}
		for (uint32_t i = 0; i < pre_bb->n; i++)
			if (pre_bb->ins[i].dst != IR_NONE && pre_bb->ins[i].dst < nr)
				def_f[pre_bb->ins[i].dst] = &pre_bb->ins[i];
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
			/* an equality test's true edge is the rarer one (a byte against
			 * one value of 256): its false edge falls through */
			int eq = 0;
			if (term->op == IR_CBR && term->n == 1 && term->a[0].kind == IRO_REG && bb->n >= 2)
				for (uint32_t i = bb->n - 1; i-- > 0;)
					if (bb->ins[i].dst == term->a[0].reg) {
						const struct ir_insn *e = &bb->ins[i];
						/* a value against a constant; not a match's tag,
						 * whose arms are as likely as each other */
						eq = e->op == IR_EQ && e->n == 2 && e->a[1].kind == IRO_IMM &&
						     e->a[0].kind == IRO_REG;
						for (uint32_t j = i; eq && j-- > 0;)
							if (bb->ins[j].dst == e->a[0].reg) {
								eq = bb->ins[j].op != IR_GET_TAG;
								break;
							}
						break;
					}
			for (uint32_t k = 0; k < term->nsucc; k++) {
				uint32_t s = term->succ[k];
				if (s >= nb || placed[s] || cold[s])
					continue;
				int score = (int)c.depth[s] * 16;
				if (c.depth[s] >= c.depth[cur])
					score += 8;
				/* Slight preference for fallthrough / first arm when equal. */
				score += (k == (eq ? 1u : 0u)) ? 2 : 1;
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
#define MROOT_STATIC 0x40000000u   /* | the static's index in memfn.st */
#define MEM_MAX_STATICS 4096u      /* statics a function's walk tells apart */

/* Where an address register points: a byte offset in lo..hi from a root (a
 * slot of the frame, or a register that holds an address the walk does not
 * follow), or unknown. Every element access is in bounds (checked or
 * proven before this pass), so an element at a register index of a fixed
 * array lies within that array. */
struct mdesc {
	uint8_t known;
	uint32_t root;
	int64_t lo, hi;
	uint32_t eb, ei;   /* an exact place in an element at a register index: the
			    * elem's operands (IR_NONE otherwise) */
};

struct memfn {
	struct ir_func *f;
	uint32_t nr;
	uint32_t *ndef;
	const struct ir_insn **def;   /* a register written once: its instruction */
	const struct ir_static **st;  /* the statics the function names (MROOT_STATIC) */
	uint32_t nst;
	const struct ir_program *ir;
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

/* An element's index register, as the register it is a copy or a
 * widening of (each written once, or a parameter never written): two
 * casts of one value to one index are one index (update's `pool[n]` made
 * twice from `n as usize`, its world's stores and its local's loads one
 * element's places). */
static uint32_t mem_canon_idx(const struct memfn *M, uint32_t r)
{
	for (uint32_t depth = 0; depth < MEM_DESC_DEPTH; depth++) {
		if (r >= M->nr || r < M->f->nparams || M->ndef[r] != 1)
			return r;
		const struct ir_insn *in = M->def[r];
		if ((in->op != IR_COPY && in->op != IR_CAST) || in->n != 1 || in->a[0].kind != IRO_REG ||
		    in->a[0].reg >= M->nr)
			return r;
		uint32_t s = in->a[0].reg;
		if (s < M->f->nparams ? M->ndef[s] != 0 : M->ndef[s] != 1)
			return r;
		const struct type *dt = M->f->regs[r].ty, *st = M->f->regs[s].ty;
		/* a cast that keeps every value: the same signedness, no narrower,
		 * or an unsigned value widened */
		int sd = dt && (dt->flags & INT_SIGNED), ss = st && (st->flags & INT_SIGNED);
		if (in->op == IR_CAST &&
		    !(plain_int(dt) && plain_int(st) && !(dt->flags & INT_FIXED) && !(st->flags & INT_FIXED) &&
		      dt->kind == TY_INT && st->kind == TY_INT &&
		      ((sd == ss && dt->bits >= st->bits) || (!ss && dt->bits > st->bits))))
			return r;
		r = s;
	}
	return r;
}

static struct mdesc mem_desc_at(const struct memfn *M, uint32_t r, int exact)
{
	struct mdesc d = {0, 0, 0, 0, IR_NONE, IR_NONE};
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
		if (in->op == IR_GLOBAL && in->glob) {
			/* a static, the same whichever register holds its address */
			uint32_t k = 0;
			while (k < M->nst && M->st[k] != in->glob)
				k++;
			if (k < M->nst) {
				d.known = 1, d.root = MROOT_STATIC | k, d.lo = lo, d.hi = hi;
				return d;
			}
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
				 * same element (the same operands, neither written
				 * since), the same place in it */
				d.known = 1, d.root = r, d.lo = lo, d.hi = hi;
				d.eb = in->a[0].reg, d.ei = mem_canon_idx(M, in->a[1].reg);
				return d;
			}
			if (in->a[1].kind == IRO_IMM) {
				lo += pre + in->a[1].imm * (int64_t)es;
				hi += pre + in->a[1].imm * (int64_t)es;
			} else if (pt->len > 1) {
				lo += pre;
				hi += pre + (int64_t)(pt->len - 1) * es;
			} else {
				/* one element: also how the lowering types the memory
				 * under a host view, which has as many as its checks
				 * say, so the place is unknown */
				break;
			}
			r = in->a[0].reg;
			continue;
		}
		if (exact && in->op == IR_ELEM && in->n == 2 && in->a[0].kind == IRO_REG &&
		    in->a[1].kind == IRO_REG) {   /* an element of a slice at a register index */
			d.known = 1, d.root = r, d.lo = lo, d.hi = hi;
			d.eb = in->a[0].reg, d.ei = mem_canon_idx(M, in->a[1].reg);
			return d;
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
	if (a->root != b->root)   /* two slots or statics never overlap */
		return !((a->root & (MROOT_SLOT | MROOT_STATIC)) && (b->root & (MROOT_SLOT | MROOT_STATIC)));
	return a->lo < b->hi + (int64_t)sb && b->lo < a->hi + (int64_t)sa;
}

struct mknown {
	uint32_t addr;          /* the address register */
	struct mdesc d, x;      /* where it may point, where exactly */
	uint32_t size;
	struct type *ty;        /* the value's type */
	struct ir_opnd val;
	uint8_t tag;            /* 1: the tag of the enum at addr (get_tag); 2: the length of
				 * the capacity array at addr (set_len, len); 0: a load */
};

/* The same, with the exact places too: two places in one element at a
 * register index (the same element register) overlap only where their
 * offsets do. */
/* The same element at a register index (its operands, or its register). */
static int mem_same_elem(const struct mdesc *a, const struct mdesc *b)
{
	if (a->eb != IR_NONE && b->eb != IR_NONE)
		return a->eb == b->eb && a->ei == b->ei;
	return a->root == b->root;
}

static int mem_may_alias2(const struct mknown *k, const struct mdesc *d, const struct mdesc *x,
			  uint32_t sz)
{
	if (k->x.known && x->known && mem_same_elem(&k->x, x) && k->x.lo == k->x.hi && x->lo == x->hi)
		return k->x.lo < x->lo + (int64_t)sz && x->lo < k->x.lo + (int64_t)k->size;
	return mem_may_alias(&k->d, k->size, d, sz);
}

static int mem_same(const struct mdesc *a, uint32_t sa, const struct mdesc *b, uint32_t sb)
{
	return a->known && b->known && mem_same_elem(a, b) && a->lo == a->hi && b->lo == b->hi &&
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

/* Is d in a static of a scalar type? No length is there (a length heads a
 * capacity array: a data stack's top is such a static). */
static int mem_scalar_static(const struct memfn *M, const struct mdesc *d)
{
	if (!d->known || !(d->root & MROOT_STATIC) || (d->root & MROOT_SLOT))
		return 0;
	uint32_t k = d->root & ~MROOT_STATIC;
	return k < M->nst && M->st[k]->ty && ir_is_scalar(M->st[k]->ty);
}

static int mem_is_region(const struct ir_program *ir, const struct ir_static *g)
{
	if (!ir || !g)
		return 0;
	if (g == ir->ds_region)
		return 1;
	for (uint32_t k = 0; k < sizeof ir->tds_region / sizeof ir->tds_region[0]; k++)
		if (ir->tds_region[k] == g)
			return 1;
	return 0;
}

/* Is r (through copies) an element's address, or a field of one, of an
 * array other than the data stacks' region (whose elements the lowering
 * casts to the headers of growing arrays)? It points into the elements
 * of a live array then, never at a length. */
static int mem_elem_addr(const struct memfn *M, uint32_t r)
{
	int elem = 0;
	for (uint32_t depth = 0; depth < MEM_DESC_DEPTH; depth++) {
		if (r >= M->nr || r < M->f->nparams || M->ndef[r] != 1)
			return 0;
		const struct ir_insn *in = M->def[r];
		if (in->op == IR_COPY || in->op == IR_FIELD || in->op == IR_ELEM) {
			if (!in->n || in->a[0].kind != IRO_REG)
				return 0;
			if (in->op == IR_ELEM) {
				uint32_t b = in->a[0].reg;
				const struct ir_insn *bd = b >= M->f->nparams && b < M->nr && M->ndef[b] == 1 ? M->def[b] : NULL;
				if (bd && bd->op == IR_GLOBAL && mem_is_region(M->ir, bd->glob))
					return 0;
				elem = 1;
			}
			r = in->a[0].reg;
			continue;
		}
		return elem;
	}
	return 0;
}

/* Is in a store into a slot or a static other than the data stacks'
 * region (a place no data stack holds, whose root check, with
 * --check-roots, passes whatever the tops are)? */
static int mem_off_stacks(const struct memfn *M, const struct ir_insn *in)
{
	if (in->op != IR_STORE || in->a[0].kind != IRO_REG)
		return 0;
	struct mdesc d = mem_desc(M, in->a[0].reg);
	if (!d.known)
		return 0;
	if (d.root & MROOT_SLOT)
		return 1;
	if (!(d.root & MROOT_STATIC))
		return 0;
	uint32_t k = d.root & ~MROOT_STATIC;
	return k < M->nst && !mem_is_region(M->ir, M->st[k]);
}

/* Are the capacity arrays at p and q apart (neither's length the other's)? */
static int mem_len_apart(const struct memfn *M, uint32_t p, uint32_t q)
{
	struct mdesc a = mem_desc(M, p), b = mem_desc(M, q);
	return !mem_may_alias(&a, 8, &b, 8);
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
static void pass_memfwd(const struct ir_program *ir, struct ir_func *f)
{
	uint32_t nr = f->nregs;
	if (!nr)
		return;
	arena tmp = {0};
	struct memfn M = {f, nr, NULL, NULL, NULL, 0, ir};
	M.ndef = arena_alloc(&tmp, nr * sizeof *M.ndef);
	M.def = arena_alloc(&tmp, nr * sizeof *M.def);
	M.st = arena_alloc(&tmp, MEM_MAX_STATICS * sizeof *M.st);
	memset(M.ndef, 0, nr * sizeof *M.ndef);
	memset(M.def, 0, nr * sizeof *M.def);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < nr) {
				M.ndef[in->dst]++;
				M.def[in->dst] = in;
			}
			if (in->op == IR_GLOBAL && in->glob && M.nst < MEM_MAX_STATICS) {
				uint32_t k = 0;
				while (k < M.nst && M.st[k] != in->glob)
					k++;
				if (k == M.nst)
					M.st[M.nst++] = in->glob;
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
					if (K[k].ty == ty && !K[k].tag &&
					    (K[k].addr == in->a[0].reg || mem_same(&K[k].d, K[k].size, &d, sz) ||
					     mem_same(&K[k].x, K[k].size, &x, sz)))
						hit = k;
				if (hit != UINT32_MAX && !(K[hit].val.kind == IRO_REG && K[hit].val.reg == in->dst)) {
					in->op = IR_COPY;
					in->space = 0;
					in->a[0] = K[hit].val;
				}
			} else if (in->op == IR_LEN && in->n == 1 && in->a[0].kind == IRO_REG && in->dst != IR_NONE &&
				   in->dst < nr) {
				/* a length read again, or right after it was set: what it is */
				uint32_t hit = UINT32_MAX;
				for (uint32_t k = 0; k < nk && hit == UINT32_MAX; k++)
					if (K[k].tag == 2 && K[k].addr == in->a[0].reg && K[k].ty == f->regs[in->dst].ty)
						hit = k;
				if (hit != UINT32_MAX && !(K[hit].val.kind == IRO_REG && K[hit].val.reg == in->dst)) {
					in->op = IR_COPY;
					in->a[0] = K[hit].val;
				}
			} else if (in->op == IR_SET_LEN && in->n == 2 && in->a[0].kind == IRO_REG) {
				/* what the length is now; memory else as unknown as before */
				nk = 0;
				if (in->a[1].kind == IRO_IMM || in->a[1].reg < nr) {
					K[0].addr = in->a[0].reg;
					K[0].d = mem_desc(&M, in->a[0].reg);
					K[0].x = K[0].d;
					K[0].size = 0;
					K[0].ty = t_usize;
					K[0].val = in->a[1];
					K[0].tag = 2;
					nk = 1;
				}
				continue;
			} else if (in->op == IR_GET_TAG && in->space != IRS_IO && in->a[0].kind == IRO_REG &&
				   in->dst != IR_NONE && in->dst < nr) {
				/* the tag of an enum read again: what it was */
				struct mdesc x = mem_xdesc(&M, in->a[0].reg);
				uint32_t sz = mem_size(f, in), hit = UINT32_MAX;
				for (uint32_t k = 0; k < nk && hit == UINT32_MAX; k++)
					if (K[k].tag == 1 && K[k].ty == f->regs[in->dst].ty &&
					    (K[k].addr == in->a[0].reg || mem_same(&K[k].x, K[k].size, &x, sz)))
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
					K[nk].tag = 0;
					nk++;
				}
				continue;
			} else if ((in->op == IR_SET_TAG || in->op == IR_FILL || in->op == IR_MEMCPY) && in->n &&
				   in->a[0].kind == IRO_REG) {
				/* a write of a whole object (a tag, every element, a copy
				 * into it): what may overlap it goes */
				struct mdesc d = mem_desc(&M, in->a[0].reg), x = mem_xdesc(&M, in->a[0].reg);
				uint32_t sz = in->op == IR_SET_TAG ? mem_size(f, in) : 0;
				if (in->op != IR_SET_TAG && in->ty) {
					type_layout(in->ty);
					sz = in->ty->size;
				}
				uint32_t w = 0;
				for (uint32_t k = 0; k < nk; k++)
					if (sz && K[k].tag != 2 && !mem_may_alias2(&K[k], &d, &x, sz))
						K[w++] = K[k];
				nk = w;
			} else if (!mem_neutral(in)) {
				nk = 0;
			}
			/* a register written: what names it no longer holds */
			if (in->dst != IR_NONE) {
				uint32_t w = 0;
				for (uint32_t k = 0; k < nk; k++)
					if (K[k].addr != in->dst && !(K[k].val.kind == IRO_REG && K[k].val.reg == in->dst) &&
					    K[k].x.eb != in->dst && K[k].x.ei != in->dst)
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
				K[nk].tag = 0;
				nk++;
			}
			if (in->op == IR_LEN && in->n == 1 && in->a[0].kind == IRO_REG && in->dst != IR_NONE &&
			    in->dst < nr && in->dst != in->a[0].reg && nk < MEM_MAX_KNOWN) {
				K[nk].addr = in->a[0].reg;
				K[nk].d = mem_desc(&M, in->a[0].reg);
				K[nk].x = K[nk].d;
				K[nk].size = 0;
				K[nk].ty = f->regs[in->dst].ty;
				K[nk].val.kind = IRO_REG;
				K[nk].val.reg = in->dst;
				K[nk].val.imm = 0;
				K[nk].tag = 2;
				nk++;
			}
			if (in->op == IR_GET_TAG && in->space != IRS_IO && in->a[0].kind == IRO_REG &&
			    in->dst != IR_NONE && in->dst < nr && in->dst != in->a[0].reg && nk < MEM_MAX_KNOWN) {
				K[nk].addr = in->a[0].reg;
				K[nk].d = mem_desc(&M, in->a[0].reg);
				K[nk].x = mem_xdesc(&M, in->a[0].reg);
				K[nk].size = mem_size(f, in);
				K[nk].ty = f->regs[in->dst].ty;
				K[nk].val.kind = IRO_REG;
				K[nk].val.reg = in->dst;
				K[nk].val.imm = 0;
				K[nk].tag = 1;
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
		/* dead stores, backward: K holds the places a later instruction
		 * of the block writes with nothing between that reads them (tag
		 * 0: a store's; tag 2: the length of the capacity array at
		 * register addr, a set_len's) */
		nk = 0;
		/* --check-roots (and the embedded simulator write hook when a
		 * data stack is present) checks each store against the tops and
		 * lengths in memory (docs/host.md §13.3, docs/stacks.md §7):
		 * such a write reads them, and lengths/tops stay ordered. */
		int roots = ir && ir->p && (ir->p->check_roots || (!ir->p->host_mf && ir->ds_region));
		for (uint32_t i = bb->n; i-- > 0;) {
			struct ir_insn *in = &bb->ins[i];
			int dead = 0;
			if (roots && (in->op == IR_SET_LEN || in->op == IR_LEN ||
				      (writes_memory(in) && !mem_off_stacks(&M, in)))) {
				nk = 0;
			} else if (in->op == IR_STORE && in->space != IRS_IO && in->a[0].kind == IRO_REG) {
				struct mdesc d = mem_desc(&M, in->a[0].reg), x = mem_xdesc(&M, in->a[0].reg);
				uint32_t sz = mem_size(f, in);
				for (uint32_t k = 0; k < nk && !dead; k++)
					dead = !K[k].tag && (mem_same(&K[k].d, K[k].size, &d, sz) ||
							     mem_same(&K[k].x, K[k].size, &x, sz));
				if (!dead && ((d.known && d.lo == d.hi) || x.known) && nk < MEM_MAX_KNOWN) {
					K[nk].addr = in->a[0].reg;
					K[nk].d = d;
					K[nk].x = x;
					K[nk].size = sz;
					K[nk].tag = 0;
					nk++;
				}
			} else if (in->op == IR_SET_LEN && in->n == 2 && in->a[0].kind == IRO_REG &&
				   in->a[0].reg < nr) {
				/* a length a later set_len of the same register sets again;
				 * it reads nothing, so the stores after it stay known */
				for (uint32_t k = 0; k < nk && !dead; k++)
					dead = K[k].tag == 2 && K[k].addr == in->a[0].reg;
				if (!dead && nk < MEM_MAX_KNOWN) {
					memset(&K[nk], 0, sizeof K[nk]);
					K[nk].addr = in->a[0].reg;
					K[nk].tag = 2;
					nk++;
				}
			} else if (in->op == IR_LOAD && in->a[0].kind == IRO_REG) {
				/* flash is no memory a store writes; an element's address
				 * (not the data stacks' region's, whose elements the
				 * lowering casts to headers) never points at a length */
				struct mdesc d = mem_desc(&M, in->a[0].reg), x = mem_xdesc(&M, in->a[0].reg);
				uint32_t sz = mem_size(f, in), w = 0;
				int hdr_safe = in->space == IRS_FLASH || mem_elem_addr(&M, in->a[0].reg);
				for (uint32_t k = 0; k < nk; k++)
					if (in->space == IRS_FLASH ||
					    (K[k].tag == 2 ? hdr_safe : !mem_may_alias2(&K[k], &d, &x, sz)))
						K[w++] = K[k];
				nk = w;
			} else if (in->op == IR_LEN && in->n == 1 && in->a[0].kind == IRO_REG) {
				/* reads a length: no scalar static, and only a length
				 * set through another register may be it */
				uint32_t w = 0;
				for (uint32_t k = 0; k < nk; k++)
					if (K[k].tag == 2 ? K[k].addr != in->a[0].reg && mem_len_apart(&M, K[k].addr, in->a[0].reg)
					    : mem_scalar_static(&M, &K[k].d))
						K[w++] = K[k];
				nk = w;
			} else if (!mem_neutral(in) || in->op == IR_GET_TAG ||
				   (ir_op_flags(in->op) & IR_CHECK) || in->op == IR_TRAP) {
				nk = 0;   /* a trap ends the program with memory as it is */
			}
			if (dead) {
				memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
				bb->n--;
				/* the block's instructions moved: where its registers are written */
				for (uint32_t q = i; q < bb->n; q++)
					if (bb->ins[q].dst != IR_NONE && bb->ins[q].dst < nr)
						M.def[bb->ins[q].dst] = &bb->ins[q];
				continue;
			}
			/* an element's operand written: a place named by it is another
			 * one above; an array's register written: another array */
			if (in->dst != IR_NONE) {
				uint32_t w = 0;
				for (uint32_t k = 0; k < nk; k++)
					if (K[k].tag == 2 ? K[k].addr != in->dst
					    : K[k].x.eb != in->dst && K[k].x.ei != in->dst)
						K[w++] = K[k];
				nk = w;
			}
		}
	}
	arena_free(&tmp);
}

/* ---- Pass 2d: a capacity array's length in a register across blocks ------ */

#define LENREG_MAX 64u   /* arrays of one function whose lengths it carries */

/* What pass_lenreg knows of candidate j at an instruction: the transfer of
 * w on the mask m (bit j: the length of P[j] is in L[j]). */
static uint64_t lenreg_step(const struct opt_roots *R, const struct ir_insn *w, const uint32_t *P,
			    uint32_t np, uint64_t m, int inloop)
{
	for (uint32_t j = 0; j < np; j++) {
		uint32_t p = P[j];
		int on_p = w->n && w->a[0].kind == IRO_REG && w->a[0].reg == p;
		if (inloop && on_p && w->op == IR_SET_LEN)
			m &= ~(1ull << j);   /* a loop's own lengths are pass_promote's */
		else if ((w->op == IR_SET_LEN && on_p) || (w->op == IR_LEN && on_p && w->dst != IR_NONE && !inloop))
			m |= 1ull << j;
		else if (opt_len_kill(R, w, p))
			m &= ~(1ull << j);
		if (w->dst == p)
			m &= ~(1ull << j);
	}
	return m;
}

/* `set_len p, v` at bb->ins[i], v written once earlier in bb and read
 * only there, after that write, L neither read nor written between it and
 * the set_len nor written between the set_len and v's last read: the
 * instruction that computes v writes L instead, and its reads
 * read L (no copy, and no value that is a copy of another, which the
 * allocators would give one place across the blocks L joins). */
static int lenreg_fold(struct ir_func *f, struct ir_block *bb, uint32_t i, uint32_t nr, const uint32_t *nuse,
		       const uint32_t *ndef, uint32_t l)
{
	struct ir_insn *x = &bb->ins[i];
	/* A previous fold can have substituted a new length register here.
	 * Only the original registers have use and definition counts. */
	if (x->a[1].kind != IRO_REG || x->a[1].reg >= nr || x->a[1].reg < f->nparams)
		return 0;
	uint32_t v = x->a[1].reg, d = UINT32_MAX, reads = 0;
	if (ndef[v] != 1 || f->regs[v].ty != f->regs[l].ty)
		return 0;
	for (uint32_t q = 0; q < i; q++)
		if (bb->ins[q].dst == v)
			d = q;
	if (d == UINT32_MAX || bb->ins[d].sret != IR_NONE)
		return 0;
	for (uint32_t q = d + 1; q <= i; q++) {
		const struct ir_insn *w = &bb->ins[q];
		if (w->dst == l || w->sret == l)
			return 0;
		for (uint32_t o = 0; o < w->n; o++)
			if (w->a[o].kind == IRO_REG) {
				if (w->a[o].reg == l)
					return 0;
				reads += w->a[o].reg == v;
			}
	}
	/* after the set_len, L holds v until L is written again */
	uint32_t end = i;
	for (uint32_t q = i + 1; q < bb->n && reads < nuse[v]; q++) {
		const struct ir_insn *w = &bb->ins[q];
		/* The forward walk has not yet inserted L's next definition.
		 * In particular, reloading the length after a call will write
		 * L even when the previous length is still needed. */
		if ((w->op == IR_LEN || w->op == IR_SET_LEN) && w->a[0].kind == IRO_REG &&
		    w->a[0].reg == x->a[0].reg)
			break;
		for (uint32_t o = 0; o < w->n; o++)
			if (w->a[o].kind == IRO_REG && w->a[o].reg == v)
				reads++, end = q;
		if (w->sret == v)
			return 0;
		if (w->dst == l || w->dst == v)
			break;
	}
	if (reads != nuse[v])
		return 0;
	bb->ins[d].dst = l;
	for (uint32_t q = d + 1; q <= end; q++)
		for (uint32_t o = 0; o < bb->ins[q].n; o++)
			if (bb->ins[q].a[o].kind == IRO_REG && bb->ins[q].a[o].reg == v)
				bb->ins[q].a[o].reg = l;
	return 1;
}

/* A length known on every path, as memfwd knows it within a block: for a
 * capacity array at register p (not a `static shared`'s), a register L
 * holds its length wherever every path to the point passed a `set_len p, v`
 * or a `len p` with nothing since that may change it (docs/passes.md §5.1)
 * and no write of p: a forward must-analysis over the blocks. A `len p`
 * where it holds is `copy L`; each `set_len p, v` and each `len p` where
 * it does not hold is followed by `L = copy` of what it set or read, and
 * those copies that no read of L follows go. Memory is as it was: only
 * loads of the length become copies (a push after a push in another
 * block, bintrees' make: the length no longer goes through memory from
 * one push to the next). */
static uint32_t pass_lenreg(struct ir_program *ir, struct ir_func *f)
{
	uint32_t nr = f->nregs, nb = f->nblocks;
	if (!nr || nb < 2)
		return 0;
	arena tmp = {0};
	struct opt_roots R;
	opt_roots_build(&tmp, ir, f, &R);
	uint32_t P[LENREG_MAX], np = 0, nlen[LENREG_MAX], nset[LENREG_MAX];
	struct type *lty[LENREG_MAX];
	uint8_t mixed[LENREG_MAX];
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if ((in->op != IR_LEN && in->op != IR_SET_LEN) || in->n < 1 || in->a[0].kind != IRO_REG ||
			    in->a[0].reg >= nr)
				continue;
			uint32_t p = in->a[0].reg, j = 0;
			const struct type *pt = f->regs[p].ty;
			if (!pt || pt->kind != TY_REF || !pt->a || pt->a->kind != TY_ARRAY || pt->a->sub != ARR_CAP ||
			    !opt_roots_stable(&R, p))
				continue;
			while (j < np && P[j] != p)
				j++;
			if (j == np) {
				if (np == LENREG_MAX)
					continue;
				P[np] = p, nlen[np] = 0, nset[np] = 0, lty[np] = NULL, mixed[np] = 0, np++;
			}
			if (in->op == IR_LEN) {
				if (in->dst == IR_NONE || in->dst >= nr)
					continue;
				struct type *t = f->regs[in->dst].ty;
				if (lty[j] && lty[j] != t)
					mixed[j] = 1;   /* two types: left alone */
				lty[j] = t;
				nlen[j]++;
			} else {
				nset[j]++;
			}
		}
	/* candidates: a length read somewhere, typed alike, set or read twice */
	uint32_t w = 0;
	for (uint32_t j = 0; j < np; j++)
		if (nlen[j] && lty[j] && !mixed[j] && lty[j]->kind == TY_INT && nlen[j] + nset[j] >= 2)
			P[w] = P[j], lty[w] = lty[j], w++;
	np = w;
	if (!np || nr + np >= IR_MAX_REGS) {
		arena_free(&tmp);
		return 0;
	}
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	uint64_t all = np == 64 ? ~0ull : (1ull << np) - 1;
	uint64_t *in = arena_alloc(&tmp, nb * sizeof *in), *out = arena_alloc(&tmp, nb * sizeof *out);
	for (uint32_t b = 0; b < nb; b++)
		in[b] = b ? all : 0, out[b] = all;
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t k = 0; k < c.nreach; k++) {
			uint32_t b = c.rpo[k];
			uint64_t m = b ? all : 0;
			for (uint32_t q = c.pred_off[b]; q < c.pred_off[b + 1]; q++)
				if (c.rpo_idx[c.preds[q]] != IR_NONE)
					m &= out[c.preds[q]];
			if (!b)
				m = 0;
			in[b] = m;
			for (uint32_t i = 0; i < f->blocks[b].n; i++)
				m = lenreg_step(&R, &f->blocks[b].ins[i], P, np, m, c.depth[b] > 0);
			if (m != out[b])
				out[b] = m, changed = 1;
		}
	}
	/* which candidates have a read that becomes a copy */
	uint64_t used = 0;
	for (uint32_t k = 0; k < c.nreach; k++) {
		uint32_t b = c.rpo[k];
		uint64_t m = in[b];
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			for (uint32_t j = 0; j < np; j++)
				if (x->op == IR_LEN && x->a[0].kind == IRO_REG && x->a[0].reg == P[j] && (m >> j & 1))
					used |= 1ull << j;
			m = lenreg_step(&R, x, P, np, m, c.depth[b] > 0);
		}
	}
	uint32_t L[LENREG_MAX], made = 0;
	for (uint32_t j = 0; j < np; j++)
		L[j] = used >> j & 1 ? ir_reg_new(ir, f, lty[j], NULL) : IR_NONE;
	uint32_t *nuse = arena_alloc(&tmp, nr * sizeof *nuse), *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	memset(nuse, 0, nr * sizeof *nuse);
	memset(ndef, 0, nr * sizeof *ndef);
	for (uint32_t p = 0; p < f->nparams && p < nr; p++)
		ndef[p] = 1;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			for (uint32_t o = 0; o < x->n; o++)
				if (x->a[o].kind == IRO_REG && x->a[o].reg < nr)
					nuse[x->a[o].reg]++;
			if (x->sret != IR_NONE && x->sret < nr)
				nuse[x->sret]++;
			if (x->dst != IR_NONE && x->dst < nr)
				ndef[x->dst]++;
		}
	for (uint32_t k = 0; used && k < c.nreach; k++) {
		uint32_t b = c.rpo[k];
		struct ir_block *bb = &f->blocks[b];
		uint64_t m = in[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *x = &bb->ins[i];
			uint64_t next = lenreg_step(&R, x, P, np, m, c.depth[b] > 0);
			for (uint32_t j = 0; j < np; j++) {
				if (L[j] == IR_NONE || !x->n || x->a[0].kind != IRO_REG || x->a[0].reg != P[j])
					continue;
				if (c.depth[b] > 0 && x->op != IR_LEN)
					break;   /* nothing L carries out of the loop */
				if (c.depth[b] > 0 && !(m >> j & 1))
					break;
				struct ir_insn cp = {0};
				cp.op = IR_COPY;
				cp.dst = L[j];
				cp.n = 1;
				cp.sret = IR_NONE;
				cp.sp = x->sp;
				if (x->op == IR_LEN && (m >> j & 1)) {
					x->op = IR_COPY;
					x->a = arena_alloc(&ir->a, sizeof *x->a);
					x->a[0] = (struct ir_opnd){IRO_REG, L[j], 0};
					made++;
				} else if (x->op == IR_SET_LEN && lenreg_fold(f, bb, i, nr, nuse, ndef, L[j])) {
					;   /* what it stores is computed into L itself */
				} else if (x->op == IR_LEN || x->op == IR_SET_LEN) {
					struct ir_opnd o = x->op == IR_LEN ? (struct ir_opnd){IRO_REG, x->dst, 0} : x->a[1];
					cp.a = &o;
					block_insert_at(ir, bb, i + 1, &cp);
					i++;
				}
				break;
			}
			m = next;
		}
	}
	/* the copies into L that nothing reads after: gone */
	for (uint32_t j = 0; j < np; j++) {
		if (L[j] == IR_NONE)
			continue;
		uint32_t r = L[j];
		uint8_t *gen = arena_alloc(&tmp, nb), *def = arena_alloc(&tmp, nb), *lin = arena_alloc(&tmp, nb);
		for (uint32_t b = 0; b < nb; b++) {
			gen[b] = def[b] = lin[b] = 0;
			for (uint32_t i = 0; i < f->blocks[b].n && !def[b]; i++) {
				const struct ir_insn *x = &f->blocks[b].ins[i];
				for (uint32_t o = 0; o < x->n; o++)
					if (x->a[o].kind == IRO_REG && x->a[o].reg == r)
						gen[b] = 1;
				if (x->dst == r)
					def[b] = 1;
			}
		}
		for (int changed = 1; changed;) {
			changed = 0;
			for (uint32_t b = nb; b-- > 0;) {
				const struct ir_insn *t = f->blocks[b].n ? &f->blocks[b].ins[f->blocks[b].n - 1] : NULL;
				uint8_t lo = 0;
				for (uint32_t s = 0; t && s < t->nsucc; s++)
					lo |= t->succ[s] < nb && lin[t->succ[s]];
				uint8_t li = gen[b] || (lo && !def[b]);
				if (li != lin[b])
					lin[b] = li, changed = 1;
			}
		}
		for (uint32_t b = 0; b < nb; b++) {
			struct ir_block *bb = &f->blocks[b];
			const struct ir_insn *t = bb->n ? &bb->ins[bb->n - 1] : NULL;
			uint8_t live = 0;
			for (uint32_t s = 0; t && s < t->nsucc; s++)
				live |= t->succ[s] < nb && lin[t->succ[s]];
			for (uint32_t i = bb->n; i-- > 0;) {
				struct ir_insn *x = &bb->ins[i];
				if (x->dst == r) {
					if (!live) {
						memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
						bb->n--;
						continue;
					}
					live = 0;
				}
				for (uint32_t o = 0; o < x->n; o++)
					if (x->a[o].kind == IRO_REG && x->a[o].reg == r)
						live = 1;
			}
		}
	}
	arena_free(&tmp);
	return made;
}

/* ---- Pass 2e: a check that a dominating one already made ---------------- */

#define CHECKDOM_MAX 4096u   /* checks of one function looked at */

/* The same check (condition, type, operands) in a block that dominates
 * this one, or earlier in it, every register operand written at most once
 * in the function (a parameter: never): its operands hold the same values
 * at both, so the later one cannot fail where the earlier passed, and
 * goes (make's `depth - 1` checked again for its second call). */
static uint32_t pass_checkdom(struct ir_func *f)
{
	uint32_t nr = f->nregs, nb = f->nblocks;
	if (!nr || nb < 2)
		return 0;
	arena tmp = {0};
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	memset(ndef, 0, nr * sizeof *ndef);
	for (uint32_t p = 0; p < f->nparams && p < nr; p++)
		ndef[p] = 1;
	uint32_t nchk = 0;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < nr)
				ndef[in->dst]++;
			nchk += (ir_op_flags(in->op) & IR_CHECK) != 0;
		}
	if (nchk < 2 || nchk > CHECKDOM_MAX) {
		arena_free(&tmp);
		return 0;
	}
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	uint32_t gone = 0;
	for (uint32_t b = 0; b < nb; b++) {
		if (c.rpo_idx[b] == IR_NONE)
			continue;
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			if (!(ir_op_flags(in->op) & IR_CHECK))
				continue;
			int stable = 1;
			for (uint32_t k = 0; k < in->n && stable; k++)
				stable = in->a[k].kind != IRO_REG || (in->a[k].reg < nr && ndef[in->a[k].reg] <= 1);
			if (!stable)
				continue;
			int found = 0;
			for (uint32_t d = b, end = i; d != IR_NONE && !found;) {
				const struct ir_block *db = &f->blocks[d];
				for (uint32_t j = 0; j < end && !found; j++) {
					const struct ir_insn *e = &db->ins[j];
					if (e->op != in->op || e->ty != in->ty || e->n != in->n)
						continue;
					uint32_t k = 0;
					for (; k < in->n; k++)
						if (e->a[k].kind != in->a[k].kind ||
						    (in->a[k].kind == IRO_IMM ? e->a[k].imm != in->a[k].imm
									      : e->a[k].reg != in->a[k].reg))
							break;
					found = k == in->n;
				}
				uint32_t up = c.idom[d];
				if (up == d)
					break;
				d = up;
				end = d != IR_NONE ? f->blocks[d].n : 0;
			}
			if (!found)
				continue;
			memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
			bb->n--;
			i--;
			gone++;
		}
	}
	arena_free(&tmp);
	return gone;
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
	uint32_t nins = 0;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			uint32_t d = f->blocks[b].ins[i].dst;
			if (d != IR_NONE && d < nr)
				ndef[d]++;
			nins++;
		}
	const struct ir_insn **writers = arena_alloc(&tmp, (nins + 1) * sizeof *writers);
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
		/* a counted loop (its header tests a register the loop changes
		 * against one it does not): the slice is made once for many
		 * iterations, not for a probe that stops after one or two */
		const struct ir_block *hb = &f->blocks[h];
		const struct ir_insn *ht = &hb->ins[hb->n - 1];
		const struct ir_insn *hc = NULL;
		if (ht->op == IR_CBR && ht->a[0].kind == IRO_REG)
			for (uint32_t i = 0; i + 1 < hb->n; i++)
				if (hb->ins[i].dst == ht->a[0].reg)
					hc = &hb->ins[i];
		if (!hc || (hc->op != IR_LT && hc->op != IR_LE && hc->op != IR_GT && hc->op != IR_GE &&
			    hc->op != IR_NE) || hc->n != 2)
			continue;
		int var0 = hc->a[0].kind == IRO_REG && hc->a[0].reg < nr && dil[hc->a[0].reg];
		int var1 = hc->a[1].kind == IRO_REG && hc->a[1].reg < nr && dil[hc->a[1].reg];
		if (var0 == var1)
			continue;
		uint32_t nwriters = loop_writers(f, body, writers);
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
				if (!licm_len(f, &R, writers, nwriters,
					      &(struct ir_insn){.op = IR_LEN, .n = 1,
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

/* ---- A static's value carried across a loop ----------------------------- */

/* May the static g and the array at register r (another root) overlap?
 * opt_roots_may_alias, and a reference parameter whose target's type is
 * not the static's: a scalar static is an object of its own, inside no
 * other, so a reference to an object of another type cannot reach it. */
static int static_may_alias(const struct ir_func *f, const struct opt_roots *R,
			    const struct ir_static *g, uint32_t r)
{
	if (r >= R->nr)
		return 1;
	switch (R->kind[r]) {
	case AR_SLOT: case AR_FRESH:
		return 0;
	case AR_STATIC:
		return R->gl[r] == g;
	case AR_PARAM: {
		const struct type *t = f->regs[R->id[r]].ty;
		return !(t && t->kind == TY_REF && t->a && ir_is_scalar(g->ty) && !ir_same_rep(t->a, g->ty));
	}
	default:
		return 1;
	}
}

/* A loop that reads a scalar static (not `static shared`) through its
 * address and writes it only by stores through its address, with no
 * call, no intrinsic but the pure ones and no other write that may reach
 * it: its value is loaded once before the loop into a register, which
 * each store in the loop also sets, and each load in the loop is a copy
 * of it. The stores stay, so memory is what it was at every check and
 * exit; what goes is the loop-carried load after each store (calc's POS:
 * `while POS < text.len() && text[POS] == b' ' { POS += 1 }`). */
/* st on each way out of the loop (blocks below nb in body): before a
 * ret in it, at the start of an exit all of whose predecessors are in
 * it, else in a block of its own on the edge. */
static void sink_exits(struct ir_program *ir, struct ir_func *f, const uint64_t *body, uint32_t nb,
		       const struct ir_insn *st)
{
	uint32_t nbf = f->nblocks;
	uint8_t *seen = arena_alloc(&ir->a, nbf);   /* exits stored at their start */
	for (uint32_t b = 0; b < nb; b++) {
		if (!bs_get(body, b))
			continue;
		struct ir_block *bb = &f->blocks[b];
		if (bb->ins[bb->n - 1].op == IR_RET) {
			block_insert_at(ir, bb, bb->n - 1, st);
			continue;
		}
		for (uint32_t k = 0; k < bb->ins[bb->n - 1].nsucc; k++) {
			uint32_t x = f->blocks[b].ins[f->blocks[b].n - 1].succ[k];
			if (x < nb && bs_get(body, x))
				continue;
			int inside = x < nb && x < nbf;
			for (uint32_t p = 0; p < nbf && inside; p++) {
				const struct ir_block *pb = &f->blocks[p];
				const struct ir_insn *pt = pb->n ? &pb->ins[pb->n - 1] : NULL;
				for (uint32_t q = 0; pt && q < pt->nsucc && inside; q++)
					if (pt->succ[q] == x && !(p < nb && bs_get(body, p)))
						inside = 0;
			}
			if (inside) {
				if (!seen[x]) {
					block_insert_at(ir, &f->blocks[x], 0, st);
					seen[x] = 1;
				}
				continue;
			}
			uint32_t e = ir_block_new(ir, f);
			ir_append(ir, f, e, st);
			struct ir_insn br = {0};
			uint32_t to = x;
			br.op = IR_BR;
			br.dst = IR_NONE;
			br.sret = IR_NONE;
			br.succ = &to;
			br.nsucc = 1;
			ir_append(ir, f, e, &br);
			f->blocks[b].ins[f->blocks[b].n - 1].succ[k] = e;
		}
	}
}

/* The same for a capacity array's length (its root's facts kept, the
 * array's register not written in the loop): when every instruction of
 * the loop that may change it is a `set_len` of the same register, the
 * length is read once before the loop, each `set_len p, v` also sets the
 * register, and each `len p` in the loop is a copy of it (a push in a
 * loop: the next push read the length the last one stored). */
static void sink_exits(struct ir_program *ir, struct ir_func *f, const uint64_t *body, uint32_t nb,
		       const struct ir_insn *st);

/* st before each check, intrinsic and trap of the loop (blocks below nb in
 * body): a value sunk out of the loop is in memory wherever the loop could
 * stop or look at it (pass_promote, off the every-iteration path). */
static void sink_observers(struct ir_program *ir, struct ir_func *f, const uint64_t *body, uint32_t nb,
			   const struct ir_insn *st)
{
	for (uint32_t b = 0; b < nb; b++) {
		if (!bs_get(body, b))
			continue;
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			if ((ir_op_flags(in->op) & IR_CHECK) || in->op == IR_INTRINSIC || in->op == IR_TRAP) {
				block_insert_at(ir, bb, i, st);
				i++;
			}
		}
	}
}

/* Is every write of the loop to static g (a store through a register gof
 * names it for) or to the length of p (a set_len, R given) one that an
 * earlier round's sink_observers left: right before a check, an intrinsic
 * or a trap? Then carrying it in a register again gains nothing (and a
 * round after would do it once more). */
static int promote_stored_before_obs(const struct ir_func *f, const uint64_t *body, uint32_t nb,
				     const struct ir_static *const *gof, const struct ir_static *g,
				     const struct opt_roots *R, uint32_t p, uint32_t nr)
{
	uint32_t n = 0;
	for (uint32_t b = 0; b < nb; b++) {
		if (!bs_get(body, b))
			continue;
		const struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			int w = R ? in->op == IR_SET_LEN && in->a[0].kind == IRO_REG && in->a[0].reg == p
				  : in->op == IR_STORE && in->a[0].kind == IRO_REG && in->a[0].reg < nr && gof[in->a[0].reg] == g;
			if (!w)
				continue;
			/* the others an earlier round stored there may come between */
			uint32_t j = i + 1;
			while (j < bb->n && (bb->ins[j].op == IR_STORE || bb->ins[j].op == IR_SET_LEN ||
					     bb->ins[j].op == IR_COPY))
				j++;
			const struct ir_insn *nx = j < bb->n ? &bb->ins[j] : NULL;
			if (!nx || !((ir_op_flags(nx->op) & IR_CHECK) || nx->op == IR_INTRINSIC || nx->op == IR_TRAP))
				return 0;
			n++;
		}
	}
	return n > 0;
}

/* Is r written once, by an element's address (or a field of one)? Then it
 * points into an array's elements, never at its length. */
static int elem_reg(const struct ir_func *f, uint32_t r)
{
	for (int step = 0; step < 16; step++) {
		const struct ir_insn *def = NULL;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++)
				if (f->blocks[b].ins[i].dst == r) {
					if (def)
						return 0;
					def = &f->blocks[b].ins[i];
				}
		if (!def)
			return 0;
		if (def->op == IR_ELEM)
			return 1;
		if (def->op != IR_FIELD || def->a[0].kind != IRO_REG)
			return 0;
		r = def->a[0].reg;
	}
	return 0;
}

static uint32_t promote_len(struct ir_program *ir, struct ir_func *f, const struct opt_roots *R,
			    const uint64_t *body, uint32_t pre, uint32_t nb, int sink, int obs)
{
	uint32_t nr = R->nr, made = 0;
	for (uint32_t b = 0; b < nb; b++) {
		if (!bs_get(body, b))
			continue;
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->op != IR_SET_LEN || in->a[0].kind != IRO_REG || in->a[0].reg >= nr)
				continue;
			uint32_t p = in->a[0].reg;
			const struct type *pt = f->regs[p].ty;
			if (!pt || pt->kind != TY_REF || !pt->a || pt->a->kind != TY_ARRAY || pt->a->sub != ARR_CAP ||
			    !opt_roots_stable(R, p))
				continue;
			int ok = 1, reads = 0;
			for (uint32_t b2 = 0; b2 < nb && ok; b2++) {
				if (!bs_get(body, b2))
					continue;
				for (uint32_t q = 0; q < f->blocks[b2].n && ok; q++) {
					const struct ir_insn *w = &f->blocks[b2].ins[q];
					if (w->dst == p)
						ok = 0;
					else if (w->op == IR_SET_LEN && w->a[0].kind == IRO_REG && w->a[0].reg == p)
						continue;
					else if (opt_len_kill(R, w, p))
						ok = 0;
					reads += w->op == IR_LEN && w->a[0].kind == IRO_REG && w->a[0].reg == p;
					/* sunk, memory is stale in the loop: nothing else may read the
					 * array's header (another register's len, a copy of it) */
					for (uint32_t o = 0; sink && o < w->n; o++)
						if (w->a[o].kind == IRO_REG && w->a[o].reg < f->nregs && f->regs[w->a[o].reg].ty &&
						    (f->regs[w->a[o].reg].ty->kind == TY_REF ||
						     f->regs[w->a[o].reg].ty->kind == TY_PTR) &&   /* memory is read through these */
						    opt_roots_may_alias(R, w->a[o].reg, p) &&
						    !((w->op == IR_LEN || w->op == IR_SET_LEN) && o == 0 && w->a[0].reg == p) &&
						    !(w->op == IR_ELEM && o == 0) && !(w->op == IR_SET_LEN && o == 1) &&
						    !insn_is_pure(w) &&   /* an address computed reads nothing */
						    !((w->op == IR_FILL || w->op == IR_MEMCPY) && o == 0) &&   /* written */
						    !(w->op == IR_MKSLICE && o == 0) &&
						    /* neither reads it: a store (through an element, or of
						     * an address as a value), an address as a number (the
						     * data stack's top a push computes) */
						    !(w->op == IR_STORE) &&
						    !(w->op == IR_LOAD && o == 0 && elem_reg(f, w->a[0].reg)) &&
						    !(w->op == IR_CAST && w->dst != IR_NONE && w->dst < f->nregs &&
						      f->regs[w->dst].ty && f->regs[w->dst].ty->kind == TY_INT))
							sink = 0;
				}
			}
			/* sunk, a push loop's length is stored once even when the loop
			 * reads it from a register already (LICM hoisted its len) */
			if (!ok || !(reads || sink) || f->nregs + 1 >= IR_MAX_REGS ||
			    (!reads && promote_stored_before_obs(f, body, nb, NULL, NULL, R, p, nr)))
				continue;
			uint32_t v = ir_reg_new(ir, f, t_usize, NULL);
			struct ir_opnd *o = arena_alloc(&ir->a, sizeof *o);
			*o = (struct ir_opnd){IRO_REG, p, 0};
			struct ir_insn ni = {0};
			ni.op = IR_LEN;
			ni.dst = v;
			ni.a = o;
			ni.n = 1;
			ni.sret = IR_NONE;
			block_insert_before_term(ir, &f->blocks[pre], &ni);
			for (uint32_t b2 = 0; b2 < nb; b2++) {
				if (!bs_get(body, b2))
					continue;
				struct ir_block *bb = &f->blocks[b2];
				for (uint32_t q = 0; q < bb->n; q++) {
					struct ir_insn *w = &bb->ins[q];
					if (w->op == IR_LEN && w->a[0].kind == IRO_REG && w->a[0].reg == p) {
						w->op = IR_COPY;
						w->a = arena_alloc(&ir->a, sizeof *w->a);
						w->a[0] = (struct ir_opnd){IRO_REG, v, 0};
					} else if (w->op == IR_SET_LEN && w->a[0].kind == IRO_REG && w->a[0].reg == p) {
						struct ir_opnd *so = arena_alloc(&ir->a, sizeof *so);
						*so = w->a[1];
						struct ir_insn cp = {0};
						cp.op = IR_COPY;
						cp.dst = v;
						cp.a = so;
						cp.n = 1;
						cp.sret = IR_NONE;
						cp.sp = w->sp;
						if (sink) {
							*w = cp;
						} else {
							block_insert_at(ir, bb, q + 1, &cp);
							q++;
						}
					}
				}
			}
			if (sink) {   /* the length stored once on each way out */
				struct ir_opnd *so = arena_alloc(&ir->a, 2 * sizeof *so);
				so[0] = (struct ir_opnd){IRO_REG, p, 0};
				so[1] = (struct ir_opnd){IRO_REG, v, 0};
				struct ir_insn st = {0};
				st.op = IR_SET_LEN;
				st.dst = IR_NONE;
				st.a = so;
				st.n = 2;
				st.sret = IR_NONE;
				if (obs)
					sink_observers(ir, f, body, nb, &st);
				sink_exits(ir, f, body, nb, &st);
			}
			made++;
		}
	}
	return made;
}

#define PROMOTE_MAX 8u   /* statics of one loop carried in registers */

/* One static g for pass_promote: its value in a register v across the
 * loop. Each load of g in the loop is a copy of v, each store also sets v
 * (or, with sink, is only that: nothing in the loop could see memory — no
 * check, no trap, no call — so g is stored once on each way out of the
 * loop, at an exit block all of whose predecessors are in the loop, or in
 * a block of its own on the edge). */
static uint32_t promote_static(struct ir_program *ir, struct ir_func *f, const struct opt_roots *R,
			       const struct ir_static *const *gof, const uint64_t *body, uint32_t pre,
			       uint32_t nb, const struct ir_static *g, struct type *gty, int sink, int obs)
{
	uint32_t nr = R->nr;
	if (g->shared || !ir_is_scalar(g->ty) || f->nregs + 2 >= IR_MAX_REGS ||
	    f->nblocks + nb >= IR_MAX_BLOCKS)
		return 0;
	/* every write in the loop that may reach it a store of it */
	int loads = 0, stores = 0;
	for (uint32_t b = 0; b < nb; b++) {
		if (!bs_get(body, b))
			continue;
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->op == IR_LOAD && in->a[0].kind == IRO_REG && in->a[0].reg < nr &&
			    gof[in->a[0].reg] == g)
				loads++;
			else if ((in->op == IR_LOAD || in->op == IR_GET_TAG) && in->n && in->a[0].kind == IRO_REG &&
				 static_may_alias(f, R, g, in->a[0].reg))
				sink = 0;   /* sunk, memory is stale in the loop: no other read of it */
			else if (in->op == IR_MEMCPY && in->n == 2 && in->a[1].kind == IRO_REG &&
				 static_may_alias(f, R, g, in->a[1].reg))
				sink = 0;
			if (in->op != IR_STORE && in->op != IR_MEMCPY && in->op != IR_FILL &&
			    in->op != IR_SET_LEN && in->op != IR_SET_TAG)
				continue;
			if (!in->n || in->a[0].kind != IRO_REG || in->a[0].reg >= nr)
				return 0;
			if (gof[in->a[0].reg] == g) {
				if (in->op != IR_STORE || in->space != IRS_RAM)
					return 0;
				stores++;
			} else if (static_may_alias(f, R, g, in->a[0].reg)) {
				return 0;
			}
		}
	}
	if (!loads && !(sink && stores))
		return 0;
	if (!loads && promote_stored_before_obs(f, body, nb, gof, g, NULL, 0, nr))
		return 0;   /* what an earlier round left: stores before the checks alone */
	sink = sink && stores;
	/* before the loop: v = load @g */
	uint32_t ga = ir_reg_new(ir, f, gty, NULL);
	uint32_t v = ir_reg_new(ir, f, g->ty, g->name);
	struct ir_opnd *o = arena_alloc(&ir->a, 2 * sizeof *o);
	o[0] = (struct ir_opnd){IRO_REG, ga, 0};
	o[1] = (struct ir_opnd){IRO_REG, v, 0};
	struct ir_insn ni = {0};
	ni.op = IR_GLOBAL;
	ni.dst = ga;
	ni.glob = (struct ir_static *)g;
	ni.sret = IR_NONE;
	block_insert_before_term(ir, &f->blocks[pre], &ni);
	memset(&ni, 0, sizeof ni);
	ni.op = IR_LOAD;
	ni.space = IRS_RAM;
	ni.dst = v;
	ni.a = o;
	ni.n = 1;
	ni.sret = IR_NONE;
	block_insert_before_term(ir, &f->blocks[pre], &ni);
	for (uint32_t b = 0; b < nb; b++) {
		if (!bs_get(body, b))
			continue;
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			if (in->op == IR_LOAD && in->a[0].kind == IRO_REG && in->a[0].reg < nr &&
			    gof[in->a[0].reg] == g && f->regs[in->dst].ty == g->ty) {
				in->op = IR_COPY;
				in->space = 0;
				in->a[0] = o[1];
			} else if (in->op == IR_STORE && in->a[0].kind == IRO_REG && in->a[0].reg < nr &&
				   gof[in->a[0].reg] == g) {
				struct ir_opnd *so = arena_alloc(&ir->a, sizeof *so);
				*so = in->a[1];
				struct ir_insn cp = {0};
				cp.op = IR_COPY;
				cp.dst = v;
				cp.a = so;
				cp.n = 1;
				cp.sret = IR_NONE;
				cp.sp = in->sp;
				if (sink) {
					*in = cp;
				} else {
					block_insert_at(ir, bb, i + 1, &cp);
					i++;
				}
			}
		}
	}
	if (!sink)
		return 1;
	struct ir_insn st = {0};
	st.op = IR_STORE;
	st.space = IRS_RAM;
	st.dst = IR_NONE;
	st.a = o;
	st.n = 2;
	st.sret = IR_NONE;
	if (obs)
		sink_observers(ir, f, body, nb, &st);
	sink_exits(ir, f, body, nb, &st);
	return 1;
}

static uint32_t pass_promote(struct ir_program *ir, struct ir_func *f)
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
	const struct ir_static **gof = arena_alloc(&tmp, nr * sizeof *gof);   /* reg -> its static */
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < nr) {
				ndef[in->dst]++;
				if (in->op == IR_GLOBAL)
					gof[in->dst] = in->glob;
			}
		}
	for (uint32_t r = 0; r < nr; r++)
		if (ndef[r] != 1 || r < f->nparams)
			gof[r] = NULL;
	uint32_t done = 0;
	for (uint32_t li = 0; li < c.nloops && f->nblocks == nb; li++) {   /* blocks added: the loops are stale */
		uint32_t h = c.loop_hdrs[li];
		const uint64_t *body = c.loop_body + (size_t)li * c.bw;
		uint32_t pre = IR_NONE, nout = 0;
		for (uint32_t q = c.pred_off[h]; q < c.pred_off[h + 1]; q++)
			if (!bs_get(body, c.preds[q]))
				pre = c.preds[q], nout++;
		if (h == 0 || nout != 1 || f->blocks[pre].ins[f->blocks[pre].n - 1].op != IR_BR)
			continue;
		/* the statics the loop reads or writes through their address */
		const struct ir_static *cands[PROMOTE_MAX];
		struct type *ctys[PROMOTE_MAX];
		uint32_t ncand = 0;
		int bad = 0, observed = 0;
		/* a check, an intrinsic or a trap in a block that runs every
		 * iteration (it dominates each latch): memory stored before it
		 * would be a store an iteration, as it is unsunk */
		uint32_t lat[8], nlat = 0;
		for (uint32_t q = c.pred_off[h]; q < c.pred_off[h + 1]; q++)
			if (bs_get(body, c.preds[q])) {
				if (nlat == 8)
					observed = 2;   /* too many latches to tell */
				else
					lat[nlat++] = c.preds[q];
			}
		for (uint32_t b = 0; b < nb && !bad; b++) {
			if (!bs_get(body, b))
				continue;
			int every = 1;
			for (uint32_t q = 0; q < nlat && every; q++)
				every = dom_dominates(&c, b, lat[q]);
			const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
			if (t->op == IR_TRAP)
				observed |= every ? 2 : 1;
			for (uint32_t i = 0; i < f->blocks[b].n && !bad; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->op == IR_CALL || in->op == IR_FUTURE || in->op == IR_SPAWN || in->op == IR_CANCEL ||
				    in->op == IR_AWAIT_TAKE || in->op == IR_ISR_ENTER || in->op == IR_FIELD_RMW ||
				    (in->op == IR_INTRINSIC && opt_len_writer(in)))
					bad = 1;
				if ((ir_op_flags(in->op) & IR_CHECK) || in->op == IR_INTRINSIC)
					observed |= every ? 2 : 1;
				if ((in->op == IR_LOAD || in->op == IR_STORE) && in->space == IRS_RAM &&
				    in->a[0].kind == IRO_REG && in->a[0].reg < nr && gof[in->a[0].reg]) {
					const struct ir_static *g = gof[in->a[0].reg];
					uint32_t k = 0;
					while (k < ncand && cands[k] != g)
						k++;
					if (k == ncand && ncand < PROMOTE_MAX) {
						cands[ncand] = g;
						ctys[ncand++] = f->regs[in->a[0].reg].ty;
					}
				}
			}
		}
		/* --check-roots checks each store against the tops and lengths in
		 * memory (docs/host.md §13.3): nothing is sunk then */
		if (ir->p && ir->p->check_roots)
			observed = 2;
		/* sunk past a check off the loop's every-iteration path: stored
		 * before that check too, so memory is what it was there */
		done += promote_len(ir, f, &R, body, pre, nb, !bad && observed < 2, observed == 1);
		for (uint32_t ci = 0; ci < ncand && !bad; ci++)
			done += promote_static(ir, f, &R, gof, body, pre, nb, cands[ci], ctys[ci], observed < 2,
					       observed == 1);
	}
	arena_free(&tmp);
	return done;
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

#define VERSION_MAX_DROPS 256u   /* checks one loop's copy goes without */
#define VERSION_MAX_TRIPS (INT64_C(1) << 31)   /* iterations a guarded sum may take */
#define VERSION_MAX_STEP (INT64_C(1) << 31)    /* |what a guarded sum adds| per iteration */

/* A sum: `check_add acc, v : T; acc = add acc, v` (or sub), acc written in
 * the loop there alone (so at most once an iteration, the loop being
 * innermost), v within [vlo, vhi] there (§5's analysis): after k
 * iterations acc is within acc0 + k * [dlo, dhi]. */
struct vacc {
	uint32_t acc;
	int64_t dlo, dhi;
	int bits, sgn;
};

static int v_accumulator(const struct vloop *V, const struct ir_func *f, uint32_t b, uint32_t i,
			 struct vacc *A)
{
	const struct ir_insn *c = &f->blocks[b].ins[i], *in = &f->blocks[b].ins[i + 1];
	int op = c->op == IR_CHECK_ADD ? IR_ADD : IR_SUB;
	if (in->op != op || c->n != 2 || in->n != 2 || c->a[0].kind != IRO_REG ||
	    in->a[0].kind != IRO_REG || c->a[0].reg != in->a[0].reg || in->dst != c->a[0].reg ||
	    c->a[1].kind != in->a[1].kind || c->a[1].reg != in->a[1].reg ||
	    (c->a[1].kind == IRO_IMM && c->a[1].imm != in->a[1].imm))
		return 0;
	uint32_t acc = in->dst;
	if (acc >= f->nregs || acc < f->nparams || V->defs_in_loop[acc] != 1 || !plain_int(f->regs[acc].ty))
		return 0;
	const struct type *t = f->regs[acc].ty;
	if (t->kind == TY_BITS)
		t = t->a;
	int sgn = (t->flags & INT_SIGNED) != 0;
	if (!sgn && t->bits > 32)
		return 0;
	if (c->a[1].kind == IRO_REG && c->a[1].reg == acc)
		return 0;
	int64_t vlo, vhi;
	if (c->a[1].kind == IRO_IMM)
		vlo = vhi = c->a[1].imm;
	else if (!opt_ranges_at(V->rg, b, i, c->a[1].reg, &vlo, &vhi))
		return 0;
	if (vlo < -VERSION_MAX_STEP || vhi > VERSION_MAX_STEP)
		return 0;
	A->acc = acc;
	A->dlo = op == IR_ADD ? vlo : -vhi;
	A->dhi = op == IR_ADD ? vhi : -vlo;
	A->bits = t->bits;
	A->sgn = sgn;
	return 1;
}

/* The guard blocks in front of a copied loop, a chain: each test's true
 * edge to the next (the last's to the copy), its false edge to the loop
 * as it was. */
struct vchain {
	struct ir_program *ir;
	struct ir_func *f;
	uint32_t first, last, slow;
};

static uint32_t v_block(struct vchain *C)
{
	uint32_t gb = ir_block_new(C->ir, C->f);
	if (C->first == IR_NONE)
		C->first = gb;
	else
		C->f->blocks[C->last].ins[C->f->blocks[C->last].n - 1].succ[0] = gb;
	C->last = gb;
	return gb;
}

static void v_test(struct vchain *C, uint32_t gb, uint32_t cond)
{
	struct ir_insn br;
	memset(&br, 0, sizeof br);
	struct ir_opnd co = v_reg(cond);
	uint32_t succ[2] = {IR_NONE, C->slow};
	br.op = IR_CBR;
	br.dst = IR_NONE;
	br.sret = IR_NONE;
	br.a = &co;
	br.n = 1;
	br.succ = succ;
	br.nsucc = 2;
	ir_append(C->ir, C->f, gb, &br);
}

#define VERSION_MAX_ROWS 16u   /* rows of elements one loop's copy addresses */
#define GPR_BUDGET_A64 24u     /* integer registers a loop may keep (AArch64's allocator) */
#define GPR_BUDGET_X64 9u      /* the same on x86-64 (src/x64_ra.c's) */
#define GPR_TEMPS 3u           /* of them, what a loop's body needs for its own values */

/* The integer registers the target's allocator gives a function's values
 * (docs/host.md §17: what a loop keeps across its iterations must fit). */
static uint32_t gpr_budget(const struct ir_program *ir)
{
	const struct host_manifest *hm = ir->p ? ir->p->host_mf : NULL;
	return hm && hm->arch == HOST_ARCH_X86_64 ? GPR_BUDGET_X64 : GPR_BUDGET_A64;
}

/* The integer registers a loop keeps across its iterations: what it reads
 * and does not write (a slice two), and its counter and bound. */
static uint32_t loop_pressure(const struct ir_func *f, const uint64_t *body, const uint32_t *dil,
			      uint32_t nr, uint32_t nb)
{
	uint32_t n = 2;
	for (uint32_t r = 0; r < nr; r++) {
		if (dil[r])
			continue;
		int used = 0;
		for (uint32_t b = 0; b < nb && !used; b++) {
			if (!bs_get(body, b))
				continue;
			for (uint32_t i = 0; i < f->blocks[b].n && !used; i++)
				used = insn_reads_reg(&f->blocks[b].ins[i], r);
		}
		if (!used)
			continue;
		const struct type *t = f->regs[r].ty;
		if (t && t->kind == TY_REF && t->a && t->a->kind == TY_ARRAY && t->a->sub == ARR_FROZEN)
			n += 2;
		else if (t && (t->kind == TY_REF || t->kind == TY_PTR || plain_int(t) || t->kind == TY_BOOL))
			n++;
	}
	return n;
}
#define VERSION_ROW_SPAN 64    /* constants of one row: within this of its first */

/* The elements a counted loop takes at affine indices (the counter plus
 * invariant registers and a constant, each link exact) of an invariant
 * array, before the counter's add: grouped in *rows* by array and
 * registers, each element's constant kept; a row's smallest constant in
 * rowc. Returns how many elements (at most VERSION_MAX_DROPS). */
static uint32_t v_rows(const struct vloop *V, const struct ir_func *f, uint32_t h, uint32_t xb,
		       uint32_t xi, struct vguard *rowg, int64_t *rowc, uint32_t *elb, uint32_t *eli,
		       uint32_t *elr, int64_t *elc, uint32_t *nrow)
{
	uint32_t nel = 0;
	*nrow = 0;
	for (uint32_t b = 0; b < V->c->nb && nel < VERSION_MAX_DROPS; b++) {
		if (!bs_get(V->body, b) || b == h)
			continue;
		for (uint32_t i = 0; i + 1 < f->blocks[b].n && nel < VERSION_MAX_DROPS; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (b == xb && i > xi)
				break;
			if (in->op != IR_ELEM || in->n != 2 || in->a[0].kind != IRO_REG || in->a[1].kind != IRO_REG ||
			    in->a[0].reg >= f->nregs || V->defs_in_loop[in->a[0].reg])
				continue;
			const struct type *pt = f->regs[in->a[0].reg].ty;
			if (!pt || pt->kind != TY_REF || !pt->a || pt->a->kind != TY_ARRAY ||
			    (pt->a->sub != ARR_CAP && pt->a->sub != ARR_FROZEN && pt->a->sub != ARR_FIXED))
				continue;
			struct vguard g;
			memset(&g, 0, sizeof g);
			if (!v_affine(V, f, in->a[1].reg, &g) || g.nreg == 0)
				continue;   /* no registers: the counter itself, already the best index */
			g.n = (struct ir_opnd){IRO_REG, in->a[0].reg, 0};
			uint32_t k = 0;   /* a row of the same array and registers, constants close */
			while (k < *nrow && !(same_terms(&rowg[k], &g) && g.c >= rowg[k].c - VERSION_ROW_SPAN &&
					      g.c <= rowg[k].c + VERSION_ROW_SPAN))
				k++;
			if (k == *nrow) {
				if (*nrow == VERSION_MAX_ROWS)
					continue;
				rowg[k] = g;
				rowc[k] = g.c;
				(*nrow)++;
			} else if (g.c < rowc[k]) {
				rowc[k] = g.c;
			}
			elb[nel] = b;
			eli[nel] = i;
			elr[nel] = k;
			elc[nel++] = g.c;
		}
	}
	return nel;
}

/* In block gb, the slice of a row's array from its registers plus cst
 * (usize arithmetic, exact where the copy runs: the row's first index),
 * to its length. */
static uint32_t v_rowbase(struct ir_program *ir, struct ir_func *f, uint32_t gb, const struct vguard *g,
			  int64_t cst)
{
	uint32_t p = g->n.reg;
	struct type *pt = f->regs[p].ty;
	struct ir_opnd lo = v_imm(0);
	int have = 0;
	for (uint32_t t = 0; t < g->nreg; t++) {
		struct ir_opnd w = v_reg(g->reg[t]);
		if (f->regs[g->reg[t]].ty != t_usize)
			w = v_reg(v_emit(ir, f, gb, IR_CAST, t_usize, w, w, 1));
		if (have)
			lo = v_reg(v_emit(ir, f, gb, g->neg[t] ? IR_SUB : IR_ADD, t_usize, lo, w, 2));
		else
			lo = g->neg[t] ? v_reg(v_emit(ir, f, gb, IR_SUB, t_usize, v_imm(0), w, 2)) : w;
		have = 1;
	}
	if (cst > 0)
		lo = v_reg(v_emit(ir, f, gb, IR_ADD, t_usize, lo, v_imm(cst), 2));
	else if (cst < 0)
		lo = v_reg(v_emit(ir, f, gb, IR_SUB, t_usize, lo, v_imm(-cst), 2));
	struct ir_opnd n = pt->a->sub == ARR_FIXED ? v_imm(pt->a->len)
						  : v_reg(v_emit(ir, f, gb, IR_LEN, t_usize, v_reg(p), v_reg(p), 1));
	struct type *st = t_ref(t_array(pt->a->a, ARR_FROZEN, 0, NULL), pt->sub & REF_MUT, pt->name, NULL);
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	struct ir_opnd ops[3] = {v_reg(p), lo, n};
	in.op = IR_MKSLICE;
	in.dst = ir_reg_new(ir, f, st, f->regs[p].name);
	in.a = ops;
	in.n = 3;
	in.sret = IR_NONE;
	ir_append(ir, f, gb, &in);
	return in.dst;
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
			nchk += f->blocks[b].ins[i].op == IR_CHECK_LT || f->blocks[b].ins[i].op == IR_CHECK_ADD ||
				f->blocks[b].ins[i].op == IR_CHECK_SUB;
	if (!nchk) {
		arena_free(&tmp);
		return 0;
	}
	struct opt_ranges *rg = NULL;   /* made for the first loop of the right shape: f is unchanged until then */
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
	struct vacc *A = arena_alloc(&tmp, VERSION_MAX_GUARDS * sizeof *A);
	uint32_t *dropb = arena_alloc(&tmp, VERSION_MAX_DROPS * sizeof *dropb);
	uint32_t *dropi = arena_alloc(&tmp, VERSION_MAX_DROPS * sizeof *dropi);
	struct vguard *rowg = arena_alloc(&tmp, VERSION_MAX_ROWS * sizeof *rowg);
	int64_t *rowc = arena_alloc(&tmp, VERSION_MAX_ROWS * sizeof *rowc);
	uint32_t *rowbase = arena_alloc(&tmp, VERSION_MAX_ROWS * sizeof *rowbase);
	uint32_t *elb = arena_alloc(&tmp, VERSION_MAX_DROPS * sizeof *elb);
	uint32_t *eli = arena_alloc(&tmp, VERSION_MAX_DROPS * sizeof *eli);
	uint32_t *elr = arena_alloc(&tmp, VERSION_MAX_DROPS * sizeof *elr);
	int64_t *elc = arena_alloc(&tmp, VERSION_MAX_DROPS * sizeof *elc);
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
		if (!rg && !(rg = opt_ranges_build(ir, f, &tmp)))
			break;   /* over OPT_RANGE_MAX_CELLS */
		struct vloop V = {&c, body, dil, ndef, defb, defi, rg, pre, iv, nr};
		int64_t blo, bhi;
		if (!v_bounded(&V, &bo, &blo, &bhi))
			continue;
		/* the checks the copy goes without, and their guards */
		uint32_t ng = 0, na = 0, ndrop = 0;
		int64_t ilo, ihi;
		int counted = v_bounded(&V, &ivo, &ilo, &ihi);
		for (uint32_t b = 0; b < nb0; b++) {
			if (!bs_get(body, b) || b == h)
				continue;
			for (uint32_t i = 0; i + 1 < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (b == xb && i > xi && in->op == IR_CHECK_LT)
					continue;
				if (in->op == IR_CHECK_LT && in->a[0].kind == IRO_REG && v_invariant(&V, &in->a[1])) {
					struct vguard g;
					memset(&g, 0, sizeof g);
					g.n = in->a[1];
					int64_t nlo, nhi;
					if (!v_bounded(&V, &g.n, &nlo, &nhi) || nlo < 0 ||
					    !v_affine(&V, f, in->a[0].reg, &g))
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
				} else if ((in->op == IR_CHECK_ADD || in->op == IR_CHECK_SUB) && counted &&
					   na < VERSION_MAX_GUARDS && ndrop < VERSION_MAX_DROPS &&
					   v_accumulator(&V, f, b, i, &A[na])) {
					na++;
				} else {
					continue;
				}
				if (ndrop == VERSION_MAX_DROPS)
					break;
				dropb[ndrop] = b;
				dropi[ndrop++] = i;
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
		/* the copy's own preheader, where the rows' slices are made */
		uint32_t cpre = ir_block_new(ir, f);
		uint32_t nrow = 0, nel = 0;
		int64_t i0lo = 0, i0hi = 0;
		if (opt_ranges_end(rg, pre, iv, &i0lo, &i0hi) && i0lo == i0hi && i0lo >= 0 &&
		    i0lo <= VERSION_BOUND)
			nel = v_rows(&V, f, h, xb, xi, rowg, rowc, elb, eli, elr, elc, &nrow);
		/* rows only where their slices fit the registers the loop keeps */
		if (nrow && loop_pressure(f, body, dil, nr, nb0) + 2 * nrow + GPR_TEMPS > gpr_budget(ir))
			nrow = nel = 0;
		for (uint32_t k = 0; k < nrow; k++)
			rowbase[k] = v_rowbase(ir, f, cpre, &rowg[k], rowc[k] + i0lo);
		for (uint32_t b = 0; b < nb0; b++) {
			if (!bs_get(body, b))
				continue;
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				int dropped = 0;
				for (uint32_t k = 0; k < ndrop && !dropped; k++)
					dropped = dropb[k] == b && dropi[k] == i;
				if (dropped)
					continue;   /* guarded: the copy goes without it */
				uint32_t el = 0;
				while (el < nel && !(elb[el] == b && eli[el] == i))
					el++;
				if (el < nel) {
					/* an element of a row: at iv - i0 + (c - cmin) of its slice */
					int64_t dlt = elc[el] - rowc[elr[el]] - i0lo;
					struct ir_opnd j = v_reg(iv);
					/* in the counter's type when the largest fits it (i >= i0 makes
					 * the smallest 0 or more), else in usize; the cast to usize
					 * folds into the access */
					struct type *it = f->regs[iv].ty;
					const struct type *nt = it->kind == TY_BITS ? it->a : it;
					int64_t imax = nt->bits >= 64 ? INT64_MAX
						       : (nt->flags & INT_SIGNED) ? (INT64_C(1) << (nt->bits - 1)) - 1
										 : (INT64_C(1) << nt->bits) - 1;
					if (bhi - 1 + dlt > imax) {
						it = t_usize;
						j = v_reg(v_emit(ir, f, bmap[b], IR_CAST, t_usize, j, j, 1));
					}
					if (dlt)
						j = v_reg(v_emit(ir, f, bmap[b], dlt > 0 ? IR_ADD : IR_SUB, it, j,
								 v_imm(dlt > 0 ? dlt : -dlt), 2));
					if (it != t_usize)
						j = v_reg(v_emit(ir, f, bmap[b], IR_CAST, t_usize, j, j, 1));
					struct ir_insn *cp = ir_append(ir, f, bmap[b], in);
					cp->a[0] = v_reg(rowbase[elr[el]]);
					cp->a[1] = j;
					if (cp->dst != IR_NONE && cp->dst < nr)
						cp->dst = ren[cp->dst];
					continue;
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
		/* the guards, a block each, in a chain to the copy; any false
		 * goes to the loop as it was */
		struct type *i64 = t_int_signed64();
		struct vchain C = {ir, f, IR_NONE, IR_NONE, h};
		for (uint32_t k = 0; k < ng; k++) {
			/* (B - 1) + terms + c < n, in i64 */
			uint32_t gb = v_block(&C);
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
			v_test(&C, gb, v_emit(ir, f, gb, IR_LT, t_bool, e, n, 2));
		}
		if (na) {
			/* the trips, B - i at the entry, at most 2^31 (as a u64:
			 * negative ones too); then each sum's bound at its end */
			uint32_t gb = v_block(&C);
			struct ir_opnd b64 = v_wide(ir, f, gb, bo);
			struct ir_opnd i64v = v_wide(ir, f, gb, ivo);
			struct ir_opnd trips = v_reg(v_emit(ir, f, gb, IR_SUB, i64, b64, i64v, 2));
			struct ir_opnd tu = v_reg(v_emit(ir, f, gb, IR_CAST, t_uint_bits(64), trips, trips, 1));
			v_test(&C, gb, v_emit(ir, f, gb, IR_LT, t_bool, tu, v_imm(VERSION_MAX_TRIPS + 1), 2));
			for (uint32_t k = 0; k < na; k++) {
				struct ir_opnd acc = v_reg(A[k].acc);
				int64_t tmax = A[k].sgn ? (int64_t)((UINT64_C(1) << (A[k].bits - 1)) - 1)
							: (int64_t)((UINT64_C(1) << A[k].bits) - 1);
				int64_t tmin = A[k].sgn ? -tmax - 1 : 0;
				if (A[k].dhi > 0) {   /* acc <= max - trips * dhi */
					gb = v_block(&C);
					struct ir_opnd m = v_reg(v_emit(ir, f, gb, IR_MUL, i64, trips, v_imm(A[k].dhi), 2));
					struct ir_opnd e = v_reg(v_emit(ir, f, gb, IR_SUB, i64, v_imm(tmax), m, 2));
					v_test(&C, gb, v_emit(ir, f, gb, IR_LE, t_bool, v_wide(ir, f, gb, acc), e, 2));
				}
				if (A[k].dlo < 0) {   /* acc >= min + trips * -dlo */
					gb = v_block(&C);
					struct ir_opnd m = v_reg(v_emit(ir, f, gb, IR_MUL, i64, trips, v_imm(-A[k].dlo), 2));
					struct ir_opnd e = v_reg(v_emit(ir, f, gb, IR_ADD, i64, m, v_imm(tmin), 2));
					v_test(&C, gb, v_emit(ir, f, gb, IR_GE, t_bool, v_wide(ir, f, gb, acc), e, 2));
				}
			}
		}
		/* the copy's preheader ends in a br to it */
		struct ir_insn br;
		memset(&br, 0, sizeof br);
		uint32_t to = bmap[h];
		br.op = IR_BR;
		br.dst = IR_NONE;
		br.sret = IR_NONE;
		br.succ = &to;
		br.nsucc = 1;
		ir_append(ir, f, cpre, &br);
		f->blocks[C.last].ins[f->blocks[C.last].n - 1].succ[0] = cpre;
		f->blocks[pre].ins[f->blocks[pre].n - 1].succ[0] = C.first;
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

#define AVAIL_MAX 1024u   /* reads of one function pass_avail looks at */

#define AVAIL_SCAN 65536u   /* candidates of one function pass_avail groups */

/* An arithmetic, logic, shift or comparison instruction: what it gives
 * depends on its operands' values alone. */
static int avail_pure(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_ADD: case IR_SUB: case IR_MUL: case IR_AND: case IR_OR: case IR_XOR:
	case IR_SHL: case IR_SHR: case IR_NEG: case IR_NOT:
	case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE:
		return in->n >= 1 && in->n <= 2;
	default:
		return 0;
	}
}

/* A value the pass may find again, d written there alone: `%d = len %p`
 * of a slice or of a capacity array whose length facts are kept
 * (opt_roots_stable), `get_tag.ram %p` or `load.ram|flash %p` (p's root
 * kept too, d not p), or an operation of avail_pure. */
static int avail_candidate(const struct ir_func *f, const struct opt_roots *R, const uint32_t *ndef,
			   const struct ir_insn *in)
{
	if (in->dst == IR_NONE || in->dst >= f->nregs || in->dst < f->nparams || ndef[in->dst] != 1 ||
	    in->sret != IR_NONE)
		return 0;
	if (avail_pure(in)) {
		for (uint32_t k = 0; k < in->n; k++)
			if (in->a[k].kind == IRO_REG && (in->a[k].reg >= f->nregs || in->a[k].reg == in->dst))
				return 0;
		return 1;
	}
	if (in->n != 1 || in->a[0].kind != IRO_REG || in->a[0].reg >= f->nregs)
		return 0;
	uint32_t p = in->a[0].reg;
	if (!opt_roots_stable(R, p) || in->dst == p)
		return 0;
	if (in->op == IR_GET_TAG)
		return in->space == IRS_RAM;
	if (in->op == IR_LOAD)
		return in->space == IRS_RAM || in->space == IRS_FLASH;
	if (in->op != IR_LEN)
		return 0;
	const struct type *t = f->regs[p].ty;
	if (!t || t->kind != TY_REF || !t->a || t->a->kind != TY_ARRAY)
		return 0;
	return t->a->sub == ARR_FROZEN || t->a->sub == ARR_CAP;
}

/* May the memory write in change what the read kin (through p) gives?
 * For a length what opt_len_kill says (a slice's never changes); for a
 * tag or a load, a store, copy, fill, length or tag written through a
 * register whose root may alias p's, a call or an intrinsic but the pure
 * ones unless p's root is a slot or fresh view that does not escape.
 * Flash is never written. */
static int avail_mem_killed(const struct ir_func *f, const struct opt_roots *R, const struct ir_insn *in,
			    const struct ir_insn *kin, uint32_t p)
{
	if (kin->op == IR_LEN) {
		const struct type *t = f->regs[p].ty;
		return t->a->sub != ARR_FROZEN && opt_len_kill(R, in, p);
	}
	if (kin->op == IR_LOAD && kin->space == IRS_FLASH)
		return 0;
	switch (in->op) {
	case IR_STORE: case IR_MEMCPY: case IR_FILL: case IR_SET_LEN: case IR_SET_TAG:
		if (in->space == IRS_IO || !in->n || in->a[0].kind != IRO_REG)
			return 1;
		return opt_roots_may_alias(R, in->a[0].reg, p);
	case IR_FIELD_RMW: case IR_ISR_ENTER:
		return 1;
	default:
		return opt_len_writer(in) && opt_call_kill(R, in, p, 0);
	}
}

/* Two of the same: the same operation and operands, the same type. */
static int avail_same(const struct ir_func *f, const struct ir_insn *a, const struct ir_insn *b)
{
	if (a->op != b->op || a->space != b->space || a->n != b->n || f->regs[a->dst].ty != f->regs[b->dst].ty)
		return 0;
	for (uint32_t k = 0; k < a->n; k++)
		if (a->a[k].kind != b->a[k].kind || (a->a[k].kind == IRO_REG ? a->a[k].reg != b->a[k].reg
									  : a->a[k].imm != b->a[k].imm))
			return 0;
	return 1;
}

static uint64_t avail_hash(const struct ir_func *f, const struct ir_insn *in)
{
	uint64_t h = (uint64_t)in->op * 0x9E3779B97F4A7C15u ^ in->space ^ ((uint64_t)(uintptr_t)f->regs[in->dst].ty << 7);
	for (uint32_t k = 0; k < in->n; k++) {
		uint64_t v = in->a[k].kind == IRO_REG ? in->a[k].reg : (uint64_t)in->a[k].imm ^ 0x5555u;
		h = (h ^ (v + k * 0x10001u)) * 0xFF51AFD7ED558CCDu;
		h ^= h >> 31;
	}
	return h;
}

/* What an earlier instruction gave again, where that one is *available* —
 * done on every path to it with nothing since that may change what it
 * gives (an operand written; for a read of memory, docs/passes.md §5.1) —
 * is `copy` of the earlier one's register: an available-expressions
 * analysis over at most AVAIL_MAX of them that are done more than once
 * (each path passing the earlier one, which so dominates). Lengths a
 * loop reads again, the tag a match's arms read again where they meet, a
 * field read again on every path, `i + 1` an arm computes again after a
 * test of it. Copy propagation then reads d. */
static void pass_avail(struct ir_program *ir, struct ir_func *f)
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
	/* every candidate, grouped by a hash table */
	const struct ir_insn **all = arena_alloc(&tmp, AVAIL_SCAN * sizeof *all);
	uint32_t na = 0;
	for (uint32_t b = 0; b < nb && na < AVAIL_SCAN; b++)
		for (uint32_t i = 0; i + 1 < f->blocks[b].n && na < AVAIL_SCAN; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if ((avail_pure(in) || in->op == IR_LEN || in->op == IR_GET_TAG || in->op == IR_LOAD) &&
			    avail_candidate(f, &R, ndef, in))
				all[na++] = in;
		}
	if (na < 2) {
		arena_free(&tmp);
		return;
	}
	uint32_t hsize = 1;
	while (hsize < 2 * na)
		hsize <<= 1;
	uint32_t *slot = arena_alloc(&tmp, hsize * sizeof *slot);   /* -> a representative + 1 */
	uint32_t *gof = arena_alloc(&tmp, na * sizeof *gof);        /* candidate -> its representative */
	uint32_t *gsz = arena_alloc(&tmp, na * sizeof *gsz);
	for (uint32_t c = 0; c < na; c++) {
		uint32_t h = (uint32_t)avail_hash(f, all[c]) & (hsize - 1);
		while (slot[h] && !avail_same(f, all[slot[h] - 1], all[c]))
			h = (h + 1) & (hsize - 1);
		if (!slot[h])
			slot[h] = c + 1;
		gof[c] = slot[h] - 1;
		gsz[gof[c]]++;
	}
	/* the candidates done more than once, at most AVAIL_MAX */
	const struct ir_insn **ck = arena_alloc(&tmp, AVAIL_MAX * sizeof *ck);
	uint32_t *cd = arena_alloc(&tmp, AVAIL_MAX * sizeof *cd);
	uint32_t *cg = arena_alloc(&tmp, AVAIL_MAX * sizeof *cg);
	const struct ir_insn **gk = arena_alloc(&tmp, AVAIL_MAX * sizeof *gk);
	uint32_t *gidx = arena_alloc(&tmp, na * sizeof *gidx);   /* representative -> group */
	uint32_t *cand = arena_alloc(&tmp, nr * sizeof *cand);
	for (uint32_t r = 0; r < nr; r++)
		cand[r] = IR_NONE;
	for (uint32_t c = 0; c < na; c++)
		gidx[c] = IR_NONE;
	uint32_t nc = 0, ng = 0;
	for (uint32_t c = 0; c < na && nc < AVAIL_MAX; c++) {
		uint32_t rep = gof[c];
		if (gsz[rep] < 2)
			continue;
		if (gidx[rep] == IR_NONE) {
			if (nc + gsz[rep] > AVAIL_MAX)
				continue;
			gidx[rep] = ng;
			gk[ng++] = all[rep];
		}
		ck[nc] = all[c];
		cd[nc] = all[c]->dst;
		cg[nc] = gidx[rep];
		cand[all[c]->dst] = nc++;
	}
	if (nc < 2) {
		arena_free(&tmp);
		return;
	}
	/* what kills each group: a register's writes (its operands, a read's
	 * address), memory writes for the reads */
	uint32_t *rhead = arena_alloc(&tmp, nr * sizeof *rhead);
	uint32_t *rnext = arena_alloc(&tmp, 2 * ng * sizeof *rnext);
	uint32_t *rgrp = arena_alloc(&tmp, 2 * ng * sizeof *rgrp);
	uint32_t nlink = 0, nmem = 0;
	uint32_t *memg = arena_alloc(&tmp, ng * sizeof *memg);
	for (uint32_t r = 0; r < nr; r++)
		rhead[r] = IR_NONE;
	for (uint32_t g = 0; g < ng; g++) {
		for (uint32_t k = 0; k < gk[g]->n; k++)
			if (gk[g]->a[k].kind == IRO_REG && (k == 0 || gk[g]->a[k].reg != gk[g]->a[0].reg)) {
				uint32_t r = gk[g]->a[k].reg;
				rgrp[nlink] = g;
				rnext[nlink] = rhead[r];
				rhead[r] = nlink++;
			}
		if (!avail_pure(gk[g]))
			memg[nmem++] = g;
	}
	uint32_t cw = bs_words(nc);
	uint64_t *gmask = arena_alloc(&tmp, (size_t)ng * cw * sizeof *gmask);
	for (uint32_t c = 0; c < nc; c++)
		bs_set(gmask + (size_t)cg[c] * cw, c);
	uint64_t *gen = arena_alloc(&tmp, (size_t)nb * cw * sizeof *gen);
	uint64_t *kill = arena_alloc(&tmp, (size_t)nb * cw * sizeof *kill);
	uint64_t *in_s = arena_alloc(&tmp, (size_t)nb * cw * sizeof *in_s);
	uint64_t *out_s = arena_alloc(&tmp, (size_t)nb * cw * sizeof *out_s);
	uint64_t *av = arena_alloc(&tmp, cw * sizeof *av);
	int avr = ir && ir->p && !ir->p->host_mf && (!ir->p->family || strcmp(ir->p->family, "avr") == 0);
	uint64_t *all_ones = arena_alloc(&tmp, cw * sizeof *all_ones);
	memset(all_ones, 0xFF, cw * sizeof *all_ones);
#define AVAIL_KILLS(IN, MASKOP)                                                                   \
	do {                                                                                      \
		const struct ir_insn *in_ = (IN);                                                 \
		if (avr && (in_->op == IR_CALL || in_->op == IR_INTRINSIC)) {                      \
			const uint64_t *m = all_ones;                                             \
			for (uint32_t w = 0; w < cw; w++)                                         \
				MASKOP;                                                           \
		} else {                                                                          \
			if (in_->dst != IR_NONE && in_->dst < nr)                                 \
				for (uint32_t l = rhead[in_->dst]; l != IR_NONE; l = rnext[l]) {  \
					const uint64_t *m = gmask + (size_t)rgrp[l] * cw;         \
					for (uint32_t w = 0; w < cw; w++)                         \
						MASKOP;                                           \
				}                                                                 \
			if (writes_memory(in_) || opt_len_writer(in_))                            \
				for (uint32_t q = 0; q < nmem; q++)                               \
					if (avail_mem_killed(f, &R, in_, gk[memg[q]], gk[memg[q]]->a[0].reg)) { \
						const uint64_t *m = gmask + (size_t)memg[q] * cw; \
						for (uint32_t w = 0; w < cw; w++)                 \
							MASKOP;                                   \
					}                                                         \
		}                                                                                 \
	} while (0)
	for (uint32_t b = 0; b < nb; b++) {
		uint64_t *G = gen + (size_t)b * cw, *K = kill + (size_t)b * cw;
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			AVAIL_KILLS(in, (K[w] |= m[w], G[w] &= ~m[w]));
			if (in->dst < nr && cand[in->dst] != IR_NONE && ck[cand[in->dst]] == in)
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
	/* rewrite: the instructions to replace first (they change) */
	uint32_t *rep_b = arena_alloc(&tmp, nc * sizeof *rep_b);
	uint32_t *rep_i = arena_alloc(&tmp, nc * sizeof *rep_i);
	uint32_t *rep_by = arena_alloc(&tmp, nc * sizeof *rep_by);
	uint32_t nrep = 0;
	for (uint32_t b = 0; b < nb; b++) {
		memcpy(av, in_s + (size_t)b * cw, cw * sizeof *av);
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			int self = in->dst < nr && cand[in->dst] != IR_NONE && ck[cand[in->dst]] == in;
			if (self) {   /* before its own kills: what it reads is what is available */
				uint32_t c = cand[in->dst], k = IR_NONE;
				const uint64_t *m = gmask + (size_t)cg[c] * cw;
				for (uint32_t w = 0; w < cw && k == IR_NONE; w++) {
					uint64_t x = av[w] & m[w];
					if (w == c / 64u)
						x &= ~(UINT64_C(1) << (c % 64u));
					if (x)
						k = w * 64u + (uint32_t)__builtin_ctzll(x);
				}
				if (k != IR_NONE) {
					rep_b[nrep] = b;
					rep_i[nrep] = i;
					rep_by[nrep++] = cd[k];
				}
			}
			AVAIL_KILLS(in, av[w] &= ~m[w]);
			if (self)
				bs_set(av, cand[in->dst]);
		}
	}
#undef AVAIL_KILLS
	for (uint32_t r = 0; r < nrep; r++) {
		struct ir_insn *in = &f->blocks[rep_b[r]].ins[rep_i[r]];
		struct ir_opnd *o = arena_alloc(&ir->a, sizeof *o);
		o->kind = IRO_REG;
		o->reg = rep_by[r];
		o->imm = 0;
		in->op = IR_COPY;
		in->space = 0;
		in->a = o;
		in->n = 1;
	}
	arena_free(&tmp);
}

/* ---- Branches on what the edge into a block decides --------------------- */

#define KNOWN_MAX 32u   /* booleans a block's walk knows at once */

struct kfact {
	uint32_t reg;
	uint8_t val;
};

static int kf_get(const struct kfact *F, uint32_t n, uint32_t r, uint8_t *v)
{
	for (uint32_t k = 0; k < n; k++)
		if (F[k].reg == r) {
			*v = F[k].val;
			return 1;
		}
	return 0;
}

static uint32_t kf_drop(struct kfact *F, uint32_t n, uint32_t r)
{
	uint32_t w = 0;
	for (uint32_t k = 0; k < n; k++)
		if (F[k].reg != r)
			F[w++] = F[k];
	return w;
}

/* A block whose one predecessor ends in `cbr %c` to it (and elsewhere)
 * knows c there: true on the first edge, false on the second, and what
 * that block knew at its end; a copy or `not` of a known boolean is
 * known, a write ends what was known of its register, and a `cbr` on a
 * known boolean is a `br` to the arm it takes. What jump threading
 * leaves (`%11 = copy %12; cbr %12 …; cbr %11`) and a test done again
 * (pass_avail made it a copy) branch once. Blocks no edge reaches then
 * go (ir_prune). */
static uint32_t pass_known(struct ir_program *ir, struct ir_func *f)
{
	uint32_t nb = f->nblocks, nr = f->nregs;
	if (nb < 2 || !nr)
		return 0;
	arena tmp = {0};
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	struct kfact *exitf = arena_alloc(&tmp, (size_t)nb * KNOWN_MAX * sizeof *exitf);
	uint32_t *nexit = arena_alloc(&tmp, nb * sizeof *nexit);
	uint8_t *done = arena_alloc(&tmp, nb);
	struct kfact F[KNOWN_MAX];
	uint32_t folded = 0;
	for (uint32_t ri = 0; ri < c.nreach; ri++) {
		uint32_t b = c.rpo[ri];
		uint32_t n = 0;
		if (c.pred_off[b + 1] - c.pred_off[b] == 1) {
			uint32_t p = c.preds[c.pred_off[b]];
			if (p != b && done[p]) {
				n = nexit[p];
				memcpy(F, exitf + (size_t)p * KNOWN_MAX, n * sizeof *F);
				const struct ir_insn *t = &f->blocks[p].ins[f->blocks[p].n - 1];
				if (t->op == IR_CBR && t->nsucc == 2 && t->succ[0] != t->succ[1] &&
				    t->a[0].kind == IRO_REG && t->a[0].reg < nr) {
					uint32_t cr = t->a[0].reg;
					uint8_t cv = (uint8_t)(t->succ[0] == b);
					n = kf_drop(F, n, cr);
					if (n < KNOWN_MAX)
						F[n++] = (struct kfact){cr, cv};
					/* a copy or `not` of c in that block, neither written
					 * after it, is known too (what `a || b` leaves) */
					const struct ir_block *pb = &f->blocks[p];
					for (uint32_t q = pb->n - 1; q-- > 0;) {
						const struct ir_insn *in = &pb->ins[q];
						if (in->dst == cr)
							break;
						if ((in->op == IR_COPY || in->op == IR_NOT) && in->n == 1 &&
						    in->a[0].kind == IRO_REG && in->a[0].reg == cr && in->dst < nr &&
						    f->regs[in->dst].ty == t_bool) {
							int later = 0;
							for (uint32_t z = q + 1; z + 1 < pb->n && !later; z++)
								later = pb->ins[z].dst == in->dst;
							if (!later) {
								n = kf_drop(F, n, in->dst);
								if (n < KNOWN_MAX)
									F[n++] = (struct kfact){in->dst,
												(uint8_t)(in->op == IR_NOT ? !cv : cv)};
							}
						}
					}
				}
			}
		}
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			if (in->op == IR_CBR && in->a[0].kind == IRO_REG) {
				uint8_t v;
				if (kf_get(F, n, in->a[0].reg, &v) && in->nsucc == 2) {
					uint32_t to = in->succ[v ? 0 : 1];
					in->op = IR_BR;
					in->n = 0;
					in->succ[0] = to;
					in->nsucc = 1;
					folded++;
				}
				continue;
			}
			if (in->dst == IR_NONE || in->dst >= nr)
				continue;
			uint8_t v = 0;
			int known = (in->op == IR_COPY || in->op == IR_NOT) && in->n == 1 &&
				    in->a[0].kind == IRO_REG && f->regs[in->dst].ty == t_bool &&
				    kf_get(F, n, in->a[0].reg, &v);
			n = kf_drop(F, n, in->dst);
			if (known && n < KNOWN_MAX)
				F[n++] = (struct kfact){in->dst, (uint8_t)(in->op == IR_NOT ? !v : v)};
		}
		memcpy(exitf + (size_t)b * KNOWN_MAX, F, n * sizeof *F);
		nexit[b] = n;
		done[b] = 1;
	}
	arena_free(&tmp);
	if (folded)
		ir_prune(ir, f);
	return folded;
}

/* ---- Chains of equality tests as a search ---------------------------------- */

#define SWITCH_MIN 5u      /* tests of one value a chain needs to become a search */
#define SWITCH_LEAF 3u     /* tests a leaf of the search makes in a row */

static int scase_cmp(const void *a, const void *b)
{
	int64_t x = ((const struct opt_case *)a)->k, y = ((const struct opt_case *)b)->k;
	return x < y ? -1 : x > y;
}

/* Is block b a link of a chain on x: `%c = eq %x, K` (or `ne`) and the
 * cbr on it, c read there alone? Its constant, where a match goes and
 * where the chain goes on. */
static int switch_link(const struct ir_func *f, const uint32_t *nuse, uint32_t b, uint32_t at, uint32_t x,
		       int64_t *k, uint32_t *hit, uint32_t *next)
{
	const struct ir_block *bb = &f->blocks[b];
	if (bb->n < 2 || at + 2 != bb->n)
		return 0;
	const struct ir_insn *c = &bb->ins[at], *t = &bb->ins[at + 1];
	if ((c->op != IR_EQ && c->op != IR_NE) || c->n != 2 || c->dst >= f->nregs || nuse[c->dst] != 1 ||
	    t->op != IR_CBR || t->nsucc != 2 || t->a[0].kind != IRO_REG || t->a[0].reg != c->dst ||
	    t->succ[0] == t->succ[1])
		return 0;
	int ki = c->a[1].kind == IRO_IMM ? 1 : c->a[0].kind == IRO_IMM ? 0 : -1;
	if (ki < 0 || c->a[1 - ki].kind != IRO_REG || (x != IR_NONE && c->a[1 - ki].reg != x))
		return 0;
	*k = c->a[ki].imm;
	*hit = c->op == IR_EQ ? t->succ[0] : t->succ[1];
	*next = c->op == IR_EQ ? t->succ[1] : t->succ[0];
	return 1;
}

int opt_switch_chain(const struct ir_func *f, uint32_t b, const uint32_t *nuse, const uint32_t *npred,
		     const uint8_t *used, struct opt_switch *s)
{
	if (used[b] || f->blocks[b].n < 2)
		return 0;
	int64_t k;
	uint32_t hit, next, at = f->blocks[b].n - 2;
	if (!switch_link(f, nuse, b, at, IR_NONE, &k, &hit, &next))
		return 0;
	const struct ir_insn *c = &f->blocks[b].ins[at];
	s->reg = c->a[c->a[1].kind == IRO_IMM ? 0 : 1].reg;
	struct type *t = f->regs[s->reg].ty;
	if (!plain_int(t))
		return 0;
	s->n = 1;
	s->cases[0] = (struct opt_case){k, hit, b};
	s->end = next;
	int64_t low = k, high = k;
	while (s->n < OPT_SWITCH_MAX && s->end && s->end < f->nblocks && s->end != b &&
	       !used[s->end] && npred[s->end] == 1 && f->blocks[s->end].n == 2 &&
	       switch_link(f, nuse, s->end, 0, s->reg, &k, &hit, &next)) {
		int dup = 0;
		for (uint32_t q = 0; q < s->n && !dup; q++)
			dup = s->cases[q].k == k;
		if (dup)
			break;
		s->cases[s->n++] = (struct opt_case){k, hit, s->end};
		s->end = next;
		if (k < low)
			low = k;
		if (k > high)
			high = k;
	}
	/* Bound both the work and the binary size. Holes count as table
	 * entries too. Subtract as unsigned to cover the full signed range. */
	uint64_t range = (uint64_t)high - (uint64_t)low;
	s->low = low;
	s->width = t->kind == TY_INT && t->bits <= 32 && s->n >= 4 && range < 3 * s->n
		? (uint32_t)range + 1 : 0;
	return 1;
}

/* A chain of blocks each testing one integer register against a
 * different constant (`b == 32 || b == 10 || …`, an if-else chain, a
 * match on a byte), every link but the first entered from the one before
 * alone: the tests are pure and their constants distinct, so their order
 * does not matter, and the chain is a binary search on `lt` of the
 * constants (leaves of at most SWITCH_LEAF tests in a row), the chain's
 * end where nothing matched. At least SWITCH_MIN tests. JSON's dispatch
 * on a byte: four compares where a string's quote took eleven. */
static uint32_t pass_switch(struct ir_program *ir, struct ir_func *f)
{
	uint32_t nr = f->nregs, nb = f->nblocks, made = 0;
	if (nb < SWITCH_MIN || !nr)
		return 0;
	arena tmp = {0};
	uint32_t *nuse = arena_alloc(&tmp, nr * sizeof *nuse);
	uint32_t *npred = arena_alloc(&tmp, nb * sizeof *npred);
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
					nuse[in->a[k].reg]++;
			if (in->sret != IR_NONE && in->sret < nr)
				nuse[in->sret]++;
			for (uint32_t k = 0; k < in->nsucc; k++)
				if (in->succ[k] < nb)
					npred[in->succ[k]]++;
		}
	struct opt_switch *chain = arena_alloc(&tmp, sizeof *chain);
	struct opt_case *cs = chain->cases;
	uint8_t *used = arena_alloc(&tmp, nb);
	uint32_t *stk_blk = arena_alloc(&tmp, 2 * OPT_SWITCH_MAX * sizeof *stk_blk);
	uint32_t *stk_lo = arena_alloc(&tmp, 2 * OPT_SWITCH_MAX * sizeof *stk_lo);
	uint32_t *stk_hi = arena_alloc(&tmp, 2 * OPT_SWITCH_MAX * sizeof *stk_hi);
	for (uint32_t b0 = 0; b0 < nb; b0++) {
		if (f->nregs + 2 * OPT_SWITCH_MAX >= IR_MAX_REGS || f->nblocks + 2 * OPT_SWITCH_MAX >= IR_MAX_BLOCKS ||
		    !opt_switch_chain(f, b0, nuse, npred, used, chain) || chain->n < SWITCH_MIN)
			continue;
		uint32_t n = chain->n, x = chain->reg, end = chain->end;
		for (uint32_t q = 0; q < n; q++)
			used[cs[q].from] = 1;
		/* Keep dense matches intact for Wasm's single br_table. */
		if (chain->width && ir->p->host_mf && ir->p->host_mf->arch == HOST_ARCH_WASM32)
			continue;
		qsort(cs, n, sizeof *cs, scase_cmp);
		/* the first block's test goes; the search starts there */
		f->blocks[b0].n -= 2;
		uint32_t sp = 0;
		stk_blk[sp] = b0, stk_lo[sp] = 0, stk_hi[sp++] = n;
		while (sp) {
			sp--;
			uint32_t blk = stk_blk[sp], lo = stk_lo[sp], hi = stk_hi[sp];
			if (hi - lo <= SWITCH_LEAF) {
				for (uint32_t q = lo; q < hi; q++) {
					uint32_t cond = v_emit(ir, f, blk, IR_EQ, t_bool, v_reg(x), v_imm(cs[q].k), 2);
					uint32_t after = q + 1 < hi ? ir_block_new(ir, f) : end;
					struct ir_insn br;
					memset(&br, 0, sizeof br);
					struct ir_opnd co = v_reg(cond);
					uint32_t succ[2] = {cs[q].to, after};
					br.op = IR_CBR;
					br.dst = IR_NONE;
					br.sret = IR_NONE;
					br.a = &co;
					br.n = 1;
					br.succ = succ;
					br.nsucc = 2;
					ir_append(ir, f, blk, &br);
					blk = after;
				}
				continue;
			}
			uint32_t m = (lo + hi) / 2;
			uint32_t cond = v_emit(ir, f, blk, IR_LT, t_bool, v_reg(x), v_imm(cs[m].k), 2);
			uint32_t left = ir_block_new(ir, f), right = ir_block_new(ir, f);
			struct ir_insn br;
			memset(&br, 0, sizeof br);
			struct ir_opnd co = v_reg(cond);
			uint32_t succ[2] = {left, right};
			br.op = IR_CBR;
			br.dst = IR_NONE;
			br.sret = IR_NONE;
			br.a = &co;
			br.n = 1;
			br.succ = succ;
			br.nsucc = 2;
			ir_append(ir, f, blk, &br);
			stk_blk[sp] = left, stk_lo[sp] = lo, stk_hi[sp++] = m;
			stk_blk[sp] = right, stk_lo[sp] = m, stk_hi[sp++] = hi;
		}
		made++;
	}
	arena_free(&tmp);
	if (made)
		ir_prune(ir, f);
	return made;
}

/* ---- Sums of a register and constants, and slice lengths ---------------- */

#define FOLD_LOOKBACK 64u   /* instructions back a definition is looked for */

/* The instruction before index i of bb that last wrote r, when nothing
 * between (and it) writes what it reads, so it computes r's value at i
 * from its operands' values at i; NULL otherwise. */
static const struct ir_insn *fold_def(const struct ir_block *bb, uint32_t i, uint32_t r)
{
	uint32_t lim = i > FOLD_LOOKBACK ? i - FOLD_LOOKBACK : 0;
	for (uint32_t j = i; j-- > lim;) {
		const struct ir_insn *d = &bb->ins[j];
		if (d->dst != r)
			continue;
		for (uint32_t q = j + 1; q < i; q++)
			for (uint32_t k = 0; k < d->n; k++)
				if (d->a[k].kind == IRO_REG && bb->ins[q].dst == d->a[k].reg)
					return NULL;
		for (uint32_t k = 0; k < d->n; k++)
			if (d->a[k].kind == IRO_REG && d->a[k].reg == r)
				return NULL;
		return d;
	}
	return NULL;
}

static int small_imm(const struct ir_opnd *o)
{
	return o->kind == IRO_IMM && o->imm > -(INT64_C(1) << 40) && o->imm < (INT64_C(1) << 40);
}

/* In each block: `len %s` of `s = mkslice p, lo, hi` is `sub hi, lo` (the
 * slice's length; lo, hi unchanged since, or written once); `sub (add x,
 * c1), c2` is `add x, c1 − c2`, `add (add x, c1), c2` `add x, c1 + c2`,
 * `sub (add x, y), x` is y (each the same bits, wrapping or not: the
 * checks are instructions of their own and stay). `&s[i..i + 8]`'s length
 * is 8, and its eight checks are proven. */
static uint32_t pass_fold_sums(struct ir_program *ir, struct ir_func *f)
{
	uint32_t nr = f->nregs, n = 0;
	if (!nr)
		return 0;
	arena tmp = {0};
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	const struct ir_insn **def = arena_alloc(&tmp, nr * sizeof *def);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < nr) {
				ndef[in->dst]++;
				def[in->dst] = in;
			}
		}
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i + 1 < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			if (in->op == IR_LEN && in->n == 1 && in->a[0].kind == IRO_REG && in->a[0].reg < nr &&
			    in->dst < nr) {
				uint32_t sr = in->a[0].reg;
				if (sr < f->nparams || ndef[sr] != 1 || def[sr]->op != IR_MKSLICE || def[sr]->n != 3)
					continue;
				const struct ir_insn *mk = def[sr];
				int ok = 1;
				for (uint32_t k = 1; k < 3; k++) {
					const struct ir_opnd *o = &mk->a[k];
					if (o->kind != IRO_REG)
						continue;
					/* written once (a parameter never), or not since in this block */
					int once = o->reg < nr && ((o->reg < f->nparams && !ndef[o->reg]) ||
								   (o->reg >= f->nparams && ndef[o->reg] == 1));
					if (once)
						continue;
					uint32_t at = UINT32_MAX;
					for (uint32_t q = 0; q < i; q++)
						if (&bb->ins[q] == mk)
							at = q;
					if (at == UINT32_MAX)
						ok = 0;
					for (uint32_t q = at + 1; ok && q < i; q++)
						if (bb->ins[q].dst == o->reg)
							ok = 0;
				}
				if (!ok || f->regs[in->dst].ty != t_usize)
					continue;
				struct ir_opnd *o = arena_alloc(&ir->a, 2 * sizeof *o);
				o[0] = mk->a[2];
				o[1] = mk->a[1];
				if (o[1].kind == IRO_IMM && o[1].imm == 0) {
					in->op = IR_COPY;
					in->n = 1;
				} else {
					in->op = IR_SUB;
					in->n = 2;
				}
				in->a = o;
				n++;
				if (in->op != IR_SUB)
					continue;
			}
			if ((in->op != IR_ADD && in->op != IR_SUB) || in->n != 2 || in->a[0].kind != IRO_REG ||
			    in->dst >= nr || !plain_int(f->regs[in->dst].ty))
				continue;
			const struct ir_insn *d = fold_def(bb, i, in->a[0].reg);
			if (!d || d->op != IR_ADD || d->n != 2 || f->regs[d->dst].ty != f->regs[in->dst].ty)
				continue;
			if (small_imm(&in->a[1]) && d->a[0].kind == IRO_REG && small_imm(&d->a[1])) {
				int64_t c = d->a[1].imm + (in->op == IR_ADD ? in->a[1].imm : -in->a[1].imm);
				in->a[0] = d->a[0];
				if (c == 0) {
					in->op = IR_COPY;
					in->n = 1;
				} else {
					in->op = IR_ADD;
					in->a[1].imm = c;
				}
				n++;
			} else if (in->op == IR_SUB && in->a[1].kind == IRO_REG && d->a[0].kind == IRO_REG &&
				   small_imm(&d->a[1]) && fold_def(bb, i, in->a[1].reg) &&
				   fold_def(bb, i, in->a[1].reg)->op == IR_ADD && fold_def(bb, i, in->a[1].reg)->n == 2 &&
				   fold_def(bb, i, in->a[1].reg)->a[0].kind == IRO_REG &&
				   fold_def(bb, i, in->a[1].reg)->a[0].reg == d->a[0].reg &&
				   small_imm(&fold_def(bb, i, in->a[1].reg)->a[1]) &&
				   f->regs[fold_def(bb, i, in->a[1].reg)->dst].ty == f->regs[in->dst].ty) {
				/* (x + c1) - (x + c2), x the same register unchanged since: c1 - c2 */
				int64_t c = d->a[1].imm - fold_def(bb, i, in->a[1].reg)->a[1].imm;
				in->op = IR_COPY;
				in->n = 1;
				in->a[0] = (struct ir_opnd){IRO_IMM, 0, c};
				n++;
			} else if (in->op == IR_SUB && in->a[1].kind == IRO_REG) {
				for (uint32_t k = 0; k < 2; k++)
					if (d->a[k].kind == IRO_REG && d->a[k].reg == in->a[1].reg) {
						in->a[0] = d->a[1 - k];
						in->op = IR_COPY;
						in->n = 1;
						n++;
						break;
					}
			}
		}
	}
	arena_free(&tmp);
	return n;
}

/* ---- A slot that holds a copy only read right after ----------------------- */

#define COPYFWD_DEPTH 16   /* fields of one load's chain from the slot */

/* r's address as a chain of fields from slot k's (d, or another register
 * that is its address): their count, the fields' indices and types in
 * fk/ft from r's down; -1 when it is no such chain. */
static int copyfwd_chain(const struct ir_func *f, uint32_t r, uint32_t d, uint32_t k, uint32_t *fk,
			 struct type **ft, const char **fname)
{
	for (int n = 0, step = 0; n < COPYFWD_DEPTH && step < 2 * COPYFWD_DEPTH; n++, step++) {
		if (r == d)
			return n;
		const struct ir_insn *def = NULL;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++)
				if (f->blocks[b].ins[i].dst == r) {
					if (def)
						return -1;
					def = &f->blocks[b].ins[i];
				}
		if (!def || r < f->nparams)
			return -1;
		if (def->op == IR_ADDR)
			return def->k == k && f->regs[r].ty == f->regs[d].ty ? n : -1;
		if (def->op == IR_COPY && def->n == 1 && def->a[0].kind == IRO_REG) {
			r = def->a[0].reg;
			n--;
			continue;
		}
		if (def->op != IR_FIELD || def->n != 1 || def->a[0].kind != IRO_REG)
			return -1;
		if (fk) {
			fk[n] = def->k;
			ft[n] = f->regs[r].ty;
			fname[n] = def->name;
		}
		r = def->a[0].reg;
	}
	return -1;
}

/* `memcpy $k, src` into a slot nothing else writes or lets go anywhere,
 * whose every read is a load through `field`s of its address (made
 * anywhere) in the same block after the copy, with nothing between that
 * may write src's memory or src itself: the loads read src's fields in place, and the copy goes
 * (`for n in &pool` copies each element to read three of its fields). */
static uint32_t pass_copyfwd(struct ir_program *ir, struct ir_func *f)
{
	uint32_t nr = f->nregs, nb = f->nblocks, done = 0;
	if (!nr || !f->nslots)
		return 0;
	arena tmp = {0};
	struct opt_roots R;
	opt_roots_build(&tmp, ir, f, &R);
	for (uint32_t b = 0; b < nb; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *mc = &bb->ins[i];
			if (mc->op != IR_MEMCPY || mc->space != IRS_RAM || mc->n != 2 || mc->a[0].kind != IRO_REG ||
			    mc->a[1].kind != IRO_REG || mc->a[0].reg >= nr || mc->a[1].reg >= nr)
				continue;
			uint32_t d = mc->a[0].reg, src = mc->a[1].reg;
			if (R.kind[d] != AR_SLOT || f->regs[d].ty != f->regs[src].ty || R.kind[src] == AR_SLOT)
				continue;
			uint32_t k = R.id[d];
			/* every use of the slot: this copy, fields, loads in this block after it */
			int ok = 1;
			uint32_t last = i;
			for (uint32_t b2 = 0; b2 < nb && ok; b2++)
				for (uint32_t q = 0; q < f->blocks[b2].n && ok; q++) {
					const struct ir_insn *u = &f->blocks[b2].ins[q];
					if (u == mc)
						continue;
					int uses = u->sret < nr && R.kind[u->sret] == AR_SLOT && R.id[u->sret] == k;
					for (uint32_t o = 0; o < u->n; o++)
						if (u->a[o].kind == IRO_REG && u->a[o].reg < nr && R.kind[u->a[o].reg] == AR_SLOT &&
						    R.id[u->a[o].reg] == k)
							uses = 1;
					if (u->op == IR_ADDR && u->k == k)
						continue;
					if (!uses)
						continue;
					/* a field's address anywhere (LICM hoists those of a loop's
					 * slot): the loads get chains of their own below */
					if (u->op == IR_FIELD && u->a[0].kind == IRO_REG && u->dst < nr && R.kind[u->dst] == AR_SLOT)
						continue;
					if (u->op == IR_LOAD && b2 == b && q > i && u->space == IRS_RAM &&
					    copyfwd_chain(f, u->a[0].reg, d, k, NULL, NULL, NULL) >= 0) {
						if (q > last)
							last = q;
						continue;
					}
					ok = 0;
				}
			for (uint32_t q = i + 1; q < last && ok; q++) {
				const struct ir_insn *w = &bb->ins[q];
				if (w->dst == src)
					ok = 0;
				else if ((w->op == IR_STORE || w->op == IR_MEMCPY || w->op == IR_FILL || w->op == IR_SET_LEN ||
					  w->op == IR_SET_TAG) && w->n && w->a[0].kind == IRO_REG)
					ok = !opt_roots_may_alias(&R, w->a[0].reg, src);
				else if (writes_memory(w))
					ok = 0;
			}
			if (!ok)
				continue;
			if (f->nregs + 8 * (last - i) + 8 >= IR_MAX_REGS)
				continue;
			/* each load after the copy reads src's field: its chain of
			 * fields made again from src, right before it (the slot's own
			 * fields, wherever they are, go unread) */
			for (uint32_t q = i + 1; q <= last; q++) {
				struct ir_insn *u = &bb->ins[q];
				if (u->op != IR_LOAD || u->a[0].kind != IRO_REG || u->a[0].reg >= nr ||
				    R.kind[u->a[0].reg] != AR_SLOT || R.id[u->a[0].reg] != k)
					continue;
				uint32_t fk[COPYFWD_DEPTH];
				struct type *ft[COPYFWD_DEPTH];
				const char *fname[COPYFWD_DEPTH];
				int nf = copyfwd_chain(f, u->a[0].reg, d, k, fk, ft, fname);
				uint32_t at = src;
				span sp = u->sp;
				for (int j = nf - 1; j >= 0; j--) {
					uint32_t r = ir_reg_new(ir, f, ft[j], NULL);
					struct ir_opnd *o = arena_alloc(&ir->a, sizeof *o);
					*o = (struct ir_opnd){IRO_REG, at, 0};
					struct ir_insn fi = {0};
					fi.op = IR_FIELD;
					fi.dst = r;
					fi.a = o;
					fi.n = 1;
					fi.k = fk[j];
					fi.name = fname[j];
					fi.sret = IR_NONE;
					fi.sp = sp;
					block_insert_at(ir, bb, q++, &fi);
					last++;
					at = r;
				}
				bb->ins[q].a[0].reg = at;
			}
			memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
			bb->n--;
			i--;
			done++;
			opt_roots_build(&tmp, ir, f, &R);
		}
	}
	arena_free(&tmp);
	return done;
}

/* ---- Copies whose source does not change while they live ---------------- */

#define COALESCE_MAX_BITS (UINT64_C(1) << 27)   /* liveness bits of one function */

/* Is d live right after instruction i of block b (read before it is
 * written again, there or past the block's end)? */
static int live_after(const struct ir_func *f, const uint64_t *lout, uint32_t rw, uint32_t b,
		      uint32_t i, uint32_t d)
{
	const struct ir_block *bb = &f->blocks[b];
	for (uint32_t q = i + 1; q < bb->n; q++) {
		const struct ir_insn *in = &bb->ins[q];
		if (insn_reads_reg(in, d))
			return 1;
		if (in->dst == d)
			return 0;
	}
	return bs_get(lout + (size_t)b * rw, d);
}

/* `%d = copy %v`, d written there alone: when v is written nowhere d is
 * live, d's reads may read v (the copy then goes): the pointer a loop
 * steps and its copy an arm reads, a static's value carried in a register
 * and the copies its loads became. Liveness over the blocks; a register
 * an earlier replacement touched waits for the next round (its liveness
 * changed). Functions over COALESCE_MAX_BITS of liveness are left. */
static uint32_t pass_coalesce(struct ir_func *f)
{
	uint32_t nr = f->nregs, nb = f->nblocks, total = 0;
	if (!nr || !nb || (uint64_t)nb * nr > COALESCE_MAX_BITS)
		return 0;
	for (int round = 0; round < 3; round++) {
		arena tmp = {0};
		uint32_t rw = bs_words(nr);
		uint64_t *lin = arena_alloc(&tmp, (size_t)nb * rw * sizeof *lin);
		uint64_t *lout = arena_alloc(&tmp, (size_t)nb * rw * sizeof *lout);
		uint64_t *use = arena_alloc(&tmp, (size_t)nb * rw * sizeof *use);
		uint64_t *def = arena_alloc(&tmp, (size_t)nb * rw * sizeof *def);
		uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
		uint8_t *touched = arena_alloc(&tmp, nr);
		for (uint32_t b = 0; b < nb; b++) {
			uint64_t *U = use + (size_t)b * rw, *D = def + (size_t)b * rw;
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				for (uint32_t k = 0; k < in->n; k++)
					if (in->a[k].kind == IRO_REG && in->a[k].reg < nr && !bs_get(D, in->a[k].reg))
						bs_set(U, in->a[k].reg);
				if (in->sret != IR_NONE && in->sret < nr && !bs_get(D, in->sret))
					bs_set(U, in->sret);
				if (in->dst != IR_NONE && in->dst < nr) {
					bs_set(D, in->dst);
					ndef[in->dst]++;
				}
			}
		}
		for (int changed = 1; changed;) {
			changed = 0;
			for (uint32_t b = nb; b-- > 0;) {
				uint64_t *LO = lout + (size_t)b * rw, *LI = lin + (size_t)b * rw;
				const struct ir_insn *t = f->blocks[b].n ? &f->blocks[b].ins[f->blocks[b].n - 1] : NULL;
				for (uint32_t k = 0; t && k < t->nsucc; k++) {
					const uint64_t *S = lin + (size_t)t->succ[k] * rw;
					for (uint32_t w = 0; w < rw; w++)
						LO[w] |= S[w];
				}
				const uint64_t *U = use + (size_t)b * rw, *D = def + (size_t)b * rw;
				for (uint32_t w = 0; w < rw; w++) {
					uint64_t v = U[w] | (LO[w] & ~D[w]);
					if (v != LI[w]) {
						LI[w] = v;
						changed = 1;
					}
				}
			}
		}
		uint32_t n = 0;
		for (uint32_t b = 0; b < nb; b++) {
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->op != IR_COPY || in->n != 1 || in->a[0].kind != IRO_REG || in->dst == IR_NONE ||
				    in->dst >= nr || in->dst < f->nparams || in->a[0].reg >= nr || in->a[0].reg == in->dst)
					continue;
				uint32_t d = in->dst, v = in->a[0].reg;
				if (ndef[d] != 1 || touched[d] || touched[v] || f->regs[d].ty != f->regs[v].ty)
					continue;
				/* every write of v where d is dead */
				int ok = 1;
				for (uint32_t b2 = 0; b2 < nb && ok; b2++)
					for (uint32_t q = 0; q < f->blocks[b2].n && ok; q++)
						if (f->blocks[b2].ins[q].dst == v && live_after(f, lout, rw, b2, q, d))
							ok = 0;
				if (!ok || (v < f->nparams && bs_get(lin, d)))
					continue;
				for (uint32_t b2 = 0; b2 < nb; b2++)
					for (uint32_t q = 0; q < f->blocks[b2].n; q++) {
						struct ir_insn *u = &f->blocks[b2].ins[q];
						for (uint32_t k = 0; k < u->n; k++)
							if (u->a[k].kind == IRO_REG && u->a[k].reg == d)
								u->a[k].reg = v;
						if (u->sret == d)
							u->sret = v;
					}
				/* the copy, now v = copy v, goes */
				memmove(&f->blocks[b].ins[i], &f->blocks[b].ins[i + 1],
					(f->blocks[b].n - 1 - i) * sizeof *f->blocks[b].ins);
				f->blocks[b].n--;
				i--;
				touched[d] = touched[v] = 1;
				n++;
			}
		}
		arena_free(&tmp);
		total += n;
		if (!n)
			break;
	}
	return total;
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

/* An address or a cast, which the selectors fold into the one access
 * that reads it in its block, but which held in a register across blocks
 * (a preheader's, after LICM) costs that register per copy of it. */
static int cse_wide(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_CAST: case IR_ELEM: case IR_FIELD: case IR_ADDR: case IR_PAYLOAD: case IR_GLOBAL:
		return in->sret == IR_NONE;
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
static void pass_cse(struct ir_func *f, int no_cross_call)
{
	uint32_t nr = f->nregs;
	if (!nr)
		return;
	arena tmp = {0};
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	uint32_t *nuse = arena_alloc(&tmp, nr * sizeof *nuse);
	uint32_t *buse = arena_alloc(&tmp, nr * sizeof *buse);
	uint32_t *nread = arena_alloc(&tmp, nr * sizeof *nread);  /* count_reads(), kept as the code changes */
	uint32_t *rep = arena_alloc(&tmp, nr * sizeof *rep), nrep = 0;
	memset(ndef, 0, nr * sizeof *ndef);
	memset(nuse, 0, nr * sizeof *nuse);
	for (uint32_t r = 0; r < nr; r++)
		rep[r] = IR_NONE;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			count_reads(nread, nr, in, 1);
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
			if (d == IR_NONE || d >= nr || d < f->nparams || ndef[d] != 1)
				continue;
			/* read in other blocks too (a value LICM hoisted into a
			 * preheader): an address or a cast as well, which no access
			 * folds there, the readers everywhere reading the earlier one */
			int wide = buse[d] != nuse[d];
			/* a capacity array's length, nothing between that may change one */
			int caplen = in->op == IR_LEN && !len_of_slice(f, in) && in->n == 1 &&
				     in->a[0].kind == IRO_REG && in->a[0].reg < nr;
			if (!(insn_is_cse(in) || len_of_slice(f, in) || caplen ||
			      (folds_into_access(in) && in->op != IR_COPY && nread[d]) ||
			      (wide && cse_wide(in))))
				continue;
			uint32_t j = i;
			while (j-- > 0) {
				const struct ir_insn *e = &bb->ins[j];
				if (e->dst != IR_NONE && e->dst < nr && e->dst >= f->nparams &&
				    ndef[e->dst] == 1 && same_value(f, e, in) &&
				    (insn_is_cse(e) || len_of_slice(f, e) || caplen || nread[e->dst] || wide))
					break;
				/* an operand written here: what is before computed another value */
				int w = (no_cross_call && (e->op == IR_CALL || e->op == IR_INTRINSIC)) ||
					(caplen && opt_len_writer(e));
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
			if (wide) {
				/* between the two, d still holds what an earlier run of
				 * the block left (a loop's): no read of it there */
				int rd = 0;
				for (uint32_t q = j + 1; q < i && !rd; q++) {
					const struct ir_insn *u = &bb->ins[q];
					for (uint32_t k = 0; k < u->n; k++)
						rd |= u->a[k].kind == IRO_REG && u->a[k].reg == d;
					rd |= u->sret == d;
				}
				if (rd)
					continue;
				rep[d] = keep;
				nrep++;
			}
			for (uint32_t q = i + 1; q < bb->n; q++) {
				struct ir_insn *u = &bb->ins[q];
				count_reads(nread, nr, u, 0);
				for (uint32_t k = 0; k < u->n; k++)
					if (u->a[k].kind == IRO_REG && u->a[k].reg == d)
						u->a[k].reg = keep;
				if (u->sret == d)
					u->sret = keep;
				count_reads(nread, nr, u, 1);
			}
			nuse[keep] += nuse[d];
			buse[keep] += buse[d];
			nuse[d] = buse[d] = 0;
			ndef[d] = 0;
			count_reads(nread, nr, in, 0);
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
			count_reads(nread, nr, in, 0);
			memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
			bb->n--;
			i--;
		}
	}
	/* the values merged across blocks: their readers everywhere */
	for (uint32_t b = 0; nrep && b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			struct ir_insn *u = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < u->n; k++)
				if (u->a[k].kind == IRO_REG && u->a[k].reg < nr)
					while (rep[u->a[k].reg] != IR_NONE)
						u->a[k].reg = rep[u->a[k].reg];
			if (u->sret != IR_NONE && u->sret < nr)
				while (rep[u->sret] != IR_NONE)
					u->sret = rep[u->sret];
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

/* ---- A quotient and a remainder of one division (pass_divrem) ----------- */

static int dr_writes(const struct ir_block *bb, uint32_t from, uint32_t to, uint32_t r1, uint32_t r2)
{
	for (uint32_t k = from; k < to && k < bb->n; k++)
		if (bb->ins[k].dst != IR_NONE && (bb->ins[k].dst == r1 || bb->ins[k].dst == r2))
			return 1;
	return 0;
}

/* The other half of x (at block b, index i): in b after it, or at the
 * first instruction of its kind in a block d that b dominates, every path
 * from x to it writing neither a nor x's result (a walk over the blocks
 * from b's successors that stops at d). */
static int dr_find(const struct ir_func *f, const struct cfg_info *c, uint8_t *seen, uint32_t *stk,
		   uint32_t b, uint32_t i, int want, uint32_t a, int64_t k, uint32_t keep,
		   uint32_t *db, uint32_t *di)
{
	const struct ir_block *bb = &f->blocks[b];
	uint32_t res = bb->ins[i].dst;
#define DR_MATCH(y) ((y)->op == want && (y)->n == 2 && (y)->a[0].kind == IRO_REG && (y)->a[0].reg == a && \
		     (y)->a[1].kind == IRO_IMM && (y)->a[1].imm == k && (y)->dst != IR_NONE && \
		     (y)->dst < f->nregs && f->regs[(y)->dst].ty == f->regs[res].ty)
	for (uint32_t j = i + 1; j < bb->n; j++) {
		const struct ir_insn *y = &bb->ins[j];
		if (DR_MATCH(y)) {
			*db = b;
			*di = j;
			return 1;
		}
		if (y->dst != IR_NONE && (y->dst == a || y->dst == keep))
			return 0;
	}
	/* the block d: the one block with a match the walk reaches */
	uint32_t d = IR_NONE, dj = 0, sp = 0;
	memset(seen, 0, f->nblocks);
	const struct ir_insn *t = &bb->ins[bb->n - 1];
	for (uint32_t s = 0; s < t->nsucc; s++)
		if (t->succ[s] < f->nblocks && !seen[t->succ[s]]) {
			seen[t->succ[s]] = 1;
			stk[sp++] = t->succ[s];
		}
	while (sp) {
		uint32_t x = stk[--sp];
		const struct ir_block *xb = &f->blocks[x];
		uint32_t j = 0;
		while (j < xb->n && !DR_MATCH(&xb->ins[j]))
			j++;
		if (j < xb->n) {
			if ((d != IR_NONE && d != x) || x == b || !dom_dominates(c, b, x) ||
			    dr_writes(xb, 0, j, a, keep))
				return 0;
			d = x, dj = j;
			continue;   /* the walk stops at d */
		}
		if (x == b ? dr_writes(xb, 0, i, a, keep) : dr_writes(xb, 0, xb->n, a, keep))
			return 0;
		if (x == b)
			continue;
		const struct ir_insn *xt = xb->n ? &xb->ins[xb->n - 1] : NULL;
		for (uint32_t s = 0; xt && s < xt->nsucc; s++)
			if (xt->succ[s] < f->nblocks && !seen[xt->succ[s]]) {
				seen[xt->succ[s]] = 1;
				stk[sp++] = xt->succ[s];
			}
	}
#undef DR_MATCH
	if (d == IR_NONE)
		return 0;
	*db = d;
	*di = dj;
	return 1;
}

/* `rem a, k` and `div a, k` of one integer register and one constant k
 * (not 0, not -1), the second where the first's block dominates it and no
 * path between writes a: one division, the remainder `a - q * k` (exact:
 * |q * k| <= |a|, truncated as the IR's division is). The selectors'
 * reciprocal multiply runs once where emit_int's `d % 10` and `d /= 10`
 * ran it twice. */
static void pass_divrem(struct ir_program *ir, struct ir_func *f)
{
	int any = 0;
	for (uint32_t b = 0; b < f->nblocks && !any; b++)
		for (uint32_t i = 0; i < f->blocks[b].n && !any; i++)
			any = f->blocks[b].ins[i].op == IR_REM;
	if (!any)
		return;
	arena tmp = {0};
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	uint8_t *seen = arena_alloc(&tmp, f->nblocks);
	uint32_t *stk = arena_alloc(&tmp, f->nblocks * sizeof *stk);
	uint32_t nb0 = f->nblocks;
	for (uint32_t b = 0; b < nb0; b++) {
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			if ((x->op != IR_DIV && x->op != IR_REM) || x->n != 2 || x->a[0].kind != IRO_REG ||
			    x->a[1].kind != IRO_IMM || x->a[1].imm == 0 || x->a[1].imm == -1 ||
			    x->dst == IR_NONE || x->dst >= f->nregs || x->a[0].reg == x->dst ||
			    f->regs[x->dst].ty != f->regs[x->a[0].reg].ty || !plain_int(f->regs[x->dst].ty))
				continue;
			uint32_t a = x->a[0].reg;
			int64_t k = x->a[1].imm;
			int remfirst = x->op == IR_REM;
			uint32_t db, di;
			if (!dr_find(f, &c, seen, stk, b, i, remfirst ? IR_DIV : IR_REM, a, k,
				     remfirst ? IR_NONE : x->dst, &db, &di))
				continue;
			struct type *t = f->regs[x->dst].ty;
			uint32_t q = remfirst ? ir_reg_new(ir, f, t, NULL) : x->dst;
			uint32_t mq = ir_reg_new(ir, f, t, NULL);
			/* the remainder: q * k, then a - that, where it was */
			uint32_t rb = remfirst ? b : db, ri = remfirst ? i : di;
			struct ir_insn rem = f->blocks[rb].ins[ri];
			struct ir_insn m = rem, s = rem, dv = rem;
			struct ir_opnd om[2] = {{IRO_REG, q, 0}, {IRO_IMM, 0, k}};
			struct ir_opnd os[2] = {{IRO_REG, a, 0}, {IRO_REG, mq, 0}};
			m.op = IR_MUL, m.dst = mq, m.a = om, m.n = 2;
			s.op = IR_SUB, s.a = os, s.n = 2;
			f->blocks[rb].ins[ri] = insn_own(ir, &s);
			block_insert_at(ir, &f->blocks[rb], ri, &m);
			if (remfirst) {
				/* the division before them, the later one a copy of it */
				struct ir_opnd od[2] = {{IRO_REG, a, 0}, {IRO_IMM, 0, k}};
				dv.op = IR_DIV, dv.dst = q, dv.a = od, dv.n = 2;
				block_insert_at(ir, &f->blocks[b], i, &dv);
				uint32_t dj = db == b ? di + 2 : di;
				struct ir_insn cp = f->blocks[db].ins[dj];
				struct ir_opnd oc = {IRO_REG, q, 0};
				cp.op = IR_COPY, cp.a = &oc, cp.n = 1;
				f->blocks[db].ins[dj] = insn_own(ir, &cp);
				i += 2;
			}
		}
	}
	arena_free(&tmp);
}

/* ---- A comparison of a value with itself (pass_selfcmp) ------------------ */

/* An integer comparison whose operands are one register (two that CSE made
 * one: the vectoriser's guard of an index that is the counter itself) is
 * a constant, and a cbr in its block on it a br. */
static void pass_selfcmp(struct ir_program *ir, struct ir_func *f)
{
	int any = 0;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			if (!(ir_op_flags(in->op) & IR_CMP) || in->n != 2 || in->a[0].kind != IRO_REG ||
			    in->a[1].kind != IRO_REG || in->a[0].reg != in->a[1].reg || in->a[0].reg >= f->nregs)
				continue;
			const struct type *t = f->regs[in->a[0].reg].ty;
			if (!t || t->kind == TY_FLOAT || t->kind == TY_SIMD)
				continue;   /* NaN is not itself */
			int v = in->op == IR_EQ || in->op == IR_LE || in->op == IR_GE;
			in->op = IR_COPY;
			in->n = 1;
			in->a[0].kind = IRO_IMM;
			in->a[0].reg = 0;
			in->a[0].imm = v;
			struct ir_insn *tm = &bb->ins[bb->n - 1];
			if (tm->op != IR_CBR || tm->n != 1 || tm->a[0].kind != IRO_REG || tm->a[0].reg != in->dst)
				continue;
			int written = 0;
			for (uint32_t k = i + 1; k + 1 < bb->n; k++)
				written |= bb->ins[k].dst == in->dst;
			if (written)
				continue;
			uint32_t to = tm->succ[v ? 0 : 1];
			tm->op = IR_BR;
			tm->n = 0;
			tm->succ[0] = to;
			tm->nsucc = 1;
			any = 1;
		}
	}
	if (any)
		ir_prune(ir, f);
}

/* ---- An Option<&T> in a slot as a register (pass_niche) ------------------ */

#define NICHE_MAX_SLOTS 256u   /* slots of one function the pass looks at */

/* An Option of a whole reference: the reference, 0 for None (the backends'
 * null niche, docs/ir.md §2), one word. */
static int niche_slot_ty(struct type *t)
{
	if (!t || t->kind != TY_OPTION || !t->a || t->a->kind != TY_REF || t->a->b)
		return 0;
	type_layout(t);
	/* A wasm32 slice also occupies eight bytes, but a usize
	 * carries only its address. Never discard the length word. */
	return t->size == TARGET_PTR_SIZE;
}

/* A slot of type Option<&T> whose address only its tag, its payload and
 * whole copies use — `get_tag`, `set_tag`, a load or a store of `Some.0`,
 * a `memcpy` into it or out of it — is a usize register holding the
 * reference (0: None): no store and reload where a function makes an
 * Option and tests it, or copies one to pass it (sexp's `walk_chain`).
 * Returns the slots it replaced. */
static uint32_t pass_niche(struct ir_program *ir, struct ir_func *f)
{
	uint32_t ns = f->nslots, nr = f->nregs;
	if (!ns || !nr || ns > NICHE_MAX_SLOTS)
		return 0;
	int any = 0;
	for (uint32_t k = 0; k < ns && !any; k++)
		any = niche_slot_ty(f->slots[k].ty);
	if (!any)
		return 0;
	arena tmp = {0};
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	uint32_t *aslot = arena_alloc(&tmp, nr * sizeof *aslot);   /* an addr $k register: k */
	uint32_t *pslot = arena_alloc(&tmp, nr * sizeof *pslot);   /* a payload of one: k */
	uint8_t *word = arena_alloc(&tmp, nr);   /* such a register is the slot's word as a &usize (a cast) */
	uint8_t *ok = arena_alloc(&tmp, ns);
	memset(ndef, 0, nr * sizeof *ndef);
	for (uint32_t r = 0; r < nr; r++)
		aslot[r] = pslot[r] = IR_NONE;
	for (uint32_t k = 0; k < ns; k++)
		ok[k] = (uint8_t)niche_slot_ty(f->slots[k].ty);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < nr)
				ndef[in->dst]++;
		}
	for (uint32_t r = 0; r < f->nparams && r < nr; r++)
		ndef[r]++;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->op == IR_ADDR && in->k < ns && ok[in->k]) {
				if (in->dst < nr && ndef[in->dst] == 1)
					aslot[in->dst] = in->k;
				else
					ok[in->k] = 0;
			}
		}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->op == IR_PAYLOAD && in->n == 1 && in->a[0].kind == IRO_REG && in->a[0].reg < nr &&
			    aslot[in->a[0].reg] != IR_NONE) {
				uint32_t k = aslot[in->a[0].reg];
				if (in->k == 1 && in->j == 0 && in->dst < nr && ndef[in->dst] == 1)
					pslot[in->dst] = k;
				else
					ok[k] = 0;
			}
			/* the slot's whole word through a usize reference (pass_niche_params'
			 * store of a parameter that may be 0): a copy, no reference */
			if (in->op == IR_CAST && in->n == 1 && in->a[0].kind == IRO_REG && in->a[0].reg < nr &&
			    aslot[in->a[0].reg] != IR_NONE && in->dst < nr && ndef[in->dst] == 1 &&
			    f->regs[in->dst].ty && f->regs[in->dst].ty->kind == TY_REF && f->regs[in->dst].ty->a == t_usize) {
				pslot[in->dst] = aslot[in->a[0].reg];
				word[in->dst] = 1;
			}
		}
	/* every use of those registers one of the forms */
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->sret != IR_NONE && in->sret < nr) {
				if (aslot[in->sret] != IR_NONE)
					ok[aslot[in->sret]] = 0;
				if (pslot[in->sret] != IR_NONE)
					ok[pslot[in->sret]] = 0;
			}
			for (uint32_t q = 0; q < in->n; q++) {
				if (in->a[q].kind != IRO_REG || in->a[q].reg >= nr)
					continue;
				uint32_t r = in->a[q].reg, ka = aslot[r], kp = pslot[r];
				if (ka != IR_NONE) {
					int fine = (in->op == IR_CAST && q == 0 && in->dst < nr && word[in->dst]) ||
						   (in->op == IR_GET_TAG && in->space == IRS_RAM && q == 0) ||
						   (in->op == IR_SET_TAG && q == 0) ||
						   (in->op == IR_PAYLOAD && q == 0) ||
						   (in->op == IR_MEMCPY && q < 2 && in->space == IRS_RAM &&
						    in->ty == f->slots[ka].ty && in->n == 2 &&
						    !(in->a[0].kind == IRO_REG && in->a[1].kind == IRO_REG &&
						      in->a[0].reg == in->a[1].reg));
					if (!fine)
						ok[ka] = 0;
				}
				if (kp != IR_NONE) {
					int fine = (in->op == IR_LOAD && in->space == IRS_RAM && q == 0) ||
						   (in->op == IR_STORE && q == 0 && in->n == 2 &&
						    in->a[1].kind == IRO_REG);
					if (!fine)
						ok[kp] = 0;
				}
			}
		}
	uint32_t *reg = arena_alloc(&tmp, ns * sizeof *reg);
	uint32_t nk = 0;
	for (uint32_t k = 0; k < ns; k++) {
		reg[k] = IR_NONE;
		if (ok[k]) {
			reg[k] = ir_reg_new(ir, f, t_usize, f->slots[k].name);
			nk++;
		}
	}
	if (!nk) {
		arena_free(&tmp);
		return 0;
	}
	/* the rewrite, block by block */
#define NICHE_SLOT(o) ((o).kind == IRO_REG && (o).reg < nr && aslot[(o).reg] != IR_NONE && \
		       ok[aslot[(o).reg]] ? aslot[(o).reg] : IR_NONE)
#define NICHE_PAY(o) ((o).kind == IRO_REG && (o).reg < nr && pslot[(o).reg] != IR_NONE && \
		      ok[pslot[(o).reg]] ? pslot[(o).reg] : IR_NONE)
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		uint32_t n0 = bb->n;
		struct ir_insn *old = arena_alloc(&tmp, (n0 ? n0 : 1) * sizeof *old);
		if (n0)
			memcpy(old, bb->ins, n0 * sizeof *old);
		bb->n = 0;
		if (b == 0)   /* defined on every path: None at the entry */
			for (uint32_t k = 0; k < ns; k++)
				if (reg[k] != IR_NONE) {
					struct ir_insn c;
					memset(&c, 0, sizeof c);
					struct ir_opnd z = {IRO_IMM, 0, 0};
					c.op = IR_COPY;
					c.dst = reg[k];
					c.sret = IR_NONE;
					c.a = &z;
					c.n = 1;
					c.sp = f->sp;
					ir_append(ir, f, b, &c);
				}
		for (uint32_t i = 0; i < n0; i++) {
			struct ir_insn in = old[i];
			struct ir_opnd o[2];
			struct ir_insn c;
			uint32_t ka = in.n ? NICHE_SLOT(in.a[0]) : IR_NONE, kp = in.n ? NICHE_PAY(in.a[0]) : IR_NONE;
			if ((in.op == IR_ADDR && in.k < ns && ok[in.k]) ||
			    (in.op == IR_PAYLOAD && ka != IR_NONE) ||
			    (in.op == IR_CAST && ka != IR_NONE && in.dst < nr && word[in.dst]))
				continue;   /* the slot's addresses go */
			memset(&c, 0, sizeof c);
			c.sret = IR_NONE;
			c.sp = in.sp;
			if (in.op == IR_GET_TAG && ka != IR_NONE) {
				uint32_t t = ir_reg_new(ir, f, t_bool, NULL);
				o[0].kind = IRO_REG, o[0].reg = reg[ka], o[0].imm = 0;
				o[1].kind = IRO_IMM, o[1].reg = 0, o[1].imm = 0;
				c.op = IR_NE, c.dst = t, c.a = o, c.n = 2;
				ir_append(ir, f, b, &c);
				o[0].kind = IRO_REG, o[0].reg = t, o[0].imm = 0;
				c.op = IR_CAST, c.dst = in.dst, c.a = o, c.n = 1;
				ir_append(ir, f, b, &c);
				continue;
			}
			if (in.op == IR_SET_TAG && ka != IR_NONE) {
				if (in.k == 0) {
					o[0].kind = IRO_IMM, o[0].reg = 0, o[0].imm = 0;
					c.op = IR_COPY, c.dst = reg[ka], c.a = o, c.n = 1;
					ir_append(ir, f, b, &c);
				}
				continue;
			}
			if (in.op == IR_STORE && kp != IR_NONE) {
				o[0] = in.a[1];
				c.op = word[in.a[0].reg] ? IR_COPY : IR_CAST, c.dst = reg[kp], c.a = o, c.n = 1;
				ir_append(ir, f, b, &c);
				continue;
			}
			if (in.op == IR_LOAD && kp != IR_NONE) {
				o[0].kind = IRO_REG, o[0].reg = reg[kp], o[0].imm = 0;
				c.op = word[in.a[0].reg] ? IR_COPY : IR_CAST, c.dst = in.dst, c.a = o, c.n = 1;
				ir_append(ir, f, b, &c);
				continue;
			}
			if (in.op == IR_MEMCPY) {
				uint32_t kd = NICHE_SLOT(in.a[0]), ks = NICHE_SLOT(in.a[1]);
				if (kd != IR_NONE && ks != IR_NONE) {
					o[0].kind = IRO_REG, o[0].reg = reg[ks], o[0].imm = 0;
					c.op = IR_COPY, c.dst = reg[kd], c.a = o, c.n = 1;
					ir_append(ir, f, b, &c);
					continue;
				}
				if (kd != IR_NONE || ks != IR_NONE) {
					/* the other side in memory: its word, through a usize reference */
					struct ir_opnd m = kd != IR_NONE ? in.a[1] : in.a[0];
					struct type *mt = m.kind == IRO_REG && m.reg < f->nregs ? f->regs[m.reg].ty : NULL;
					if (!mt || mt->kind != TY_REF) {
						ir_append(ir, f, b, &in);   /* cannot happen: a memcpy's operands are references */
						continue;
					}
					uint32_t p = ir_reg_new(ir, f, t_ref(t_usize, kd != IR_NONE ? 0 : 1, mt->name, NULL),
								NULL);
					o[0] = m;
					c.op = IR_CAST, c.dst = p, c.a = o, c.n = 1;
					ir_append(ir, f, b, &c);
					memset(&c, 0, sizeof c);
					c.sret = IR_NONE;
					c.sp = in.sp;
					c.space = IRS_RAM;
					if (kd != IR_NONE) {
						o[0].kind = IRO_REG, o[0].reg = p, o[0].imm = 0;
						c.op = IR_LOAD, c.dst = reg[kd], c.a = o, c.n = 1;
					} else {
						o[0].kind = IRO_REG, o[0].reg = p, o[0].imm = 0;
						o[1].kind = IRO_REG, o[1].reg = reg[ks], o[1].imm = 0;
						c.op = IR_STORE, c.dst = IR_NONE, c.a = o, c.n = 2;
					}
					ir_append(ir, f, b, &c);
					continue;
				}
			}
			ir_append(ir, f, b, &in);
		}
	}
#undef NICHE_SLOT
#undef NICHE_PAY
	/* a tag so made compared with 1 or 0 (a match's test) is the boolean
	 * or its negation */
	uint32_t nr2 = f->nregs;
	uint32_t *nd2 = arena_alloc(&tmp, nr2 * sizeof *nd2);
	uint32_t *of = arena_alloc(&tmp, nr2 * sizeof *of);
	memset(nd2, 0, nr2 * sizeof *nd2);
	for (uint32_t r = 0; r < nr2; r++)
		of[r] = IR_NONE;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < nr2)
				nd2[in->dst]++;
		}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->op == IR_CAST && in->dst != IR_NONE && in->dst < nr2 && nd2[in->dst] == 1 && in->n == 1 &&
			    in->a[0].kind == IRO_REG && in->a[0].reg >= nr && in->a[0].reg < nr2 &&
			    f->regs[in->a[0].reg].ty == t_bool && nd2[in->a[0].reg] == 1)
				of[in->dst] = in->a[0].reg;
		}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			struct ir_insn *in = &f->blocks[b].ins[i];
			if ((in->op != IR_EQ && in->op != IR_NE) || in->n != 2 || in->a[0].kind != IRO_REG ||
			    in->a[0].reg >= nr2 || in->a[1].kind != IRO_IMM || (in->a[1].imm != 0 && in->a[1].imm != 1))
				continue;
			uint32_t t = of[in->a[0].reg];
			if (t == IR_NONE)
				continue;
			int same = (in->op == IR_EQ) == (in->a[1].imm == 1);
			in->op = same ? IR_COPY : IR_NOT;
			in->n = 1;
			in->a[0].reg = t;
		}
	arena_free(&tmp);
	return nk;
}

/* What a predecessor p knows of register r at its end: 0 (unknown), 1
 * zero, 2 not zero (a thin reference's word: no reference is null, which
 * the null niche of Option<&T> rests on). */
static int niche_fact(const struct ir_func *f, const struct ir_block *pb, uint32_t r)
{
	for (uint32_t i = pb->n; i-- > 0;) {
		const struct ir_insn *in = &pb->ins[i];
		if (in->dst != r)
			continue;
		if (in->op == IR_COPY && in->n == 1 && in->a[0].kind == IRO_IMM)
			return in->a[0].imm == 0 ? 1 : 2;
		if (in->op == IR_CAST && in->n == 1 && in->a[0].kind == IRO_REG && in->a[0].reg < f->nregs) {
			const struct type *t = f->regs[in->a[0].reg].ty;
			if (t && t->kind == TY_REF && !t->b)
				return 2;
		}
		if (in->op == IR_COPY && in->n == 1 && in->a[0].kind == IRO_REG && in->a[0].reg != r) {
			r = in->a[0].reg;   /* what the copy read, earlier in the block */
			continue;
		}
		return 0;
	}
	return 0;
}

#define NICHE_THREAD_MAX 1024u   /* edges one function's tests are threaded along */

/* A block of at most THREAD_MAX_COPIES copies, then `t = ne|eq r, 0` and
 * a cbr on t (what pass_niche leaves of a match on an Option<&T> where
 * paths meet): a predecessor ending in a br to it that knows r zero (a
 * copy of 0) or not (a cast of a reference) runs the copies and branches
 * to the arm it takes. Returns the edges threaded. */
static uint32_t pass_niche_thread(struct ir_program *ir, struct ir_func *f)
{
	uint32_t done = 0;
	uint32_t nb = f->nblocks;
	for (uint32_t s = 1; s < nb && done < NICHE_THREAD_MAX; s++) {
		const struct ir_block *sb = &f->blocks[s];
		if (sb->n < 2 || sb->n > THREAD_MAX_COPIES + 2u)
			continue;
		const struct ir_insn *t = &sb->ins[sb->n - 1], *c = &sb->ins[sb->n - 2];
		if (t->op != IR_CBR || t->nsucc != 2 || t->n != 1 || t->a[0].kind != IRO_REG ||
		    (c->op != IR_NE && c->op != IR_EQ) || c->dst != t->a[0].reg || c->n != 2 ||
		    c->a[0].kind != IRO_REG || c->a[1].kind != IRO_IMM || c->a[1].imm != 0 ||
		    c->a[0].reg == c->dst)
			continue;
		int plain = 1;
		for (uint32_t i = 0; i + 2 < sb->n; i++)
			plain &= sb->ins[i].op == IR_COPY && sb->ins[i].n == 1 && sb->ins[i].dst != IR_NONE &&
				 sb->ins[i].dst != c->dst;
		if (!plain)
			continue;
		/* r as the block's copies leave it: the register a predecessor holds it in */
		uint32_t r = c->a[0].reg;
		for (uint32_t i = sb->n - 2; i-- > 0;)
			if (sb->ins[i].dst == r) {
				if (sb->ins[i].a[0].kind != IRO_REG) {
					r = IR_NONE;
					break;
				}
				r = sb->ins[i].a[0].reg;
			}
		if (r == IR_NONE)
			continue;
		for (uint32_t p = 0; p < nb && done < NICHE_THREAD_MAX; p++) {
			struct ir_block *pb = &f->blocks[p];
			if (p == s || !pb->n)
				continue;
			struct ir_insn *pt = &pb->ins[pb->n - 1];
			if (pt->op != IR_BR || pt->nsucc != 1 || pt->succ[0] != s)
				continue;
			int fact = niche_fact(f, pb, r);
			if (!fact)
				continue;
			int nonzero = fact == 2, res = c->op == IR_NE ? nonzero : !nonzero;
			sb = &f->blocks[s];
			struct ir_insn copy[THREAD_MAX_COPIES + 2u];
			uint32_t n = sb->n;
			memcpy(copy, sb->ins, n * sizeof *copy);
			uint32_t to = copy[n - 1].succ[res ? 0 : 1];
			pb->n--;   /* its br: the block's copies, the test's value, a br to the arm */
			for (uint32_t i = 0; i + 2 < n; i++)
				ir_append(ir, f, p, &copy[i]);
			struct ir_insn x;
			memset(&x, 0, sizeof x);
			struct ir_opnd v = {IRO_IMM, 0, res};
			x.op = IR_COPY;
			x.dst = copy[n - 2].dst;
			x.sret = IR_NONE;
			x.a = &v;
			x.n = 1;
			x.sp = copy[n - 2].sp;
			ir_append(ir, f, p, &x);
			memset(&x, 0, sizeof x);
			x.op = IR_BR;
			x.dst = x.sret = IR_NONE;
			x.succ = &to;
			x.nsucc = 1;
			x.sp = copy[n - 1].sp;
			ir_append(ir, f, p, &x);
			done++;
		}
	}
	if (done)
		ir_prune(ir, f);
	return done;
}

/* ---- Loops of a constant count, copied out (pass_unroll) ----------------- */

#define UNROLL_MAX_TRIPS 16u      /* iterations of a loop copied out */
#define UNROLL_MAX_INSNS 600u     /* instructions of all its copies */
#define UNROLL_MAX_GROWTH 4096u   /* instructions one function grows by */
#define UNROLL_MAX_ROUNDS 64u     /* loops copied out of one function */

/* An integer type the folding computes in: no bit field, endian, varint
 * or fixed point type (whose multiplication differs). */
static int fold_ty(const struct type *t, int *bits, int *sgn)
{
	if (!t || (t->kind != TY_INT && t->kind != TY_BOOL))
		return 0;
	if (t->kind == TY_BOOL) {
		*bits = 1;
		*sgn = 0;
		return 1;
	}
	if (t->bits == 0 || t->bits > 64 || (t->flags & (INT_ENDIAN | INT_VAR | INT_FIXED)))
		return 0;
	*bits = (int)t->bits;
	*sgn = (t->flags & INT_SIGNED) != 0;
	return 1;
}

/* v as a value of a type of bits bits (the IR's immediate: sign-extended
 * for a signed type, zero-extended for an unsigned one) */
static int64_t fold_norm(uint64_t v, int bits, int sgn)
{
	if (bits >= 64)
		return (int64_t)v;
	uint64_t m = (UINT64_C(1) << bits) - 1;
	v &= m;
	if (sgn && (v >> (bits - 1)) & 1)
		v |= ~m;
	return (int64_t)v;
}

/* Folds in when its operands are immediates: dst's value in *out. */
static int fold_insn(const struct ir_func *f, const struct ir_insn *in, const struct type *opty,
		     int64_t *out)
{
	int bits, sgn, obits, osgn;
	if (in->dst == IR_NONE || in->dst >= f->nregs || !fold_ty(f->regs[in->dst].ty, &bits, &sgn))
		return 0;
	for (uint32_t k = 0; k < in->n; k++)
		if (in->a[k].kind != IRO_IMM)
			return 0;
	uint64_t a = in->n > 0 ? (uint64_t)in->a[0].imm : 0, b = in->n > 1 ? (uint64_t)in->a[1].imm : 0;
	switch (in->op) {
	case IR_COPY: *out = fold_norm(a, bits, sgn); return in->n == 1;
	case IR_ADD: *out = fold_norm(a + b, bits, sgn); return 1;
	case IR_SUB: *out = fold_norm(a - b, bits, sgn); return 1;
	case IR_MUL: *out = fold_norm(a * b, bits, sgn); return 1;
	case IR_AND: *out = fold_norm(a & b, bits, sgn); return 1;
	case IR_OR: *out = fold_norm(a | b, bits, sgn); return 1;
	case IR_XOR: *out = fold_norm(a ^ b, bits, sgn); return 1;
	case IR_SHL:
		if (b >= (uint64_t)bits)
			return 0;
		*out = fold_norm(a << b, bits, sgn);
		return 1;
	case IR_SHR:
		if (b >= (uint64_t)bits)
			return 0;
		if (sgn)
			*out = fold_norm((uint64_t)((int64_t)a >> b), bits, sgn);
		else
			*out = fold_norm((bits >= 64 ? a : a & ((UINT64_C(1) << bits) - 1)) >> b, bits, sgn);
		return 1;
	case IR_CAST:
		if (!fold_ty(opty, &obits, &osgn) || obits == 1 || bits == 1)
			return 0;
		*out = fold_norm(a, bits, sgn);
		return 1;
	case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE: {
		if (!fold_ty(opty, &obits, &osgn))
			return 0;
		int lt, eq = a == b;
		if (osgn)
			lt = (int64_t)a < (int64_t)b;
		else
			lt = a < b;   /* immediates of an unsigned type are zero-extended, but a u64's top half: as bits */
		int r = in->op == IR_EQ ? eq : in->op == IR_NE ? !eq : in->op == IR_LT ? lt
			: in->op == IR_LE ? lt || eq : in->op == IR_GT ? !lt && !eq : !lt;
		*out = r;
		return 1;
	}
	default:
		return 0;
	}
}

/* May operand k of in be an immediate (the selectors take one there)? */
static int imm_slot(const struct ir_insn *in, uint32_t k)
{
	switch (in->op) {
	case IR_COPY: case IR_ADD: case IR_SUB: case IR_MUL: case IR_AND: case IR_OR: case IR_XOR:
	case IR_SHL: case IR_SHR: case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT:
	case IR_GE: case IR_CHECK_ADD: case IR_CHECK_SUB: case IR_CHECK_MUL: case IR_CHECK_LT:
	case IR_CHECK_LE: case IR_CHECK_SHIFT:
		return 1;
	case IR_ELEM:
	case IR_STORE:
		return k == 1;
	default:
		return 0;
	}
}

/* One loop of a header and a body block, its counter starting at an
 * immediate in the preheader and stepping by an immediate to an immediate
 * bound, copied out: each iteration's copy reads the counter's value as
 * an immediate, and what then has immediate operands folds (docs/host.md
 * §17, before step 0). Returns 1 when it copied one. */
static int unroll_one(struct ir_program *ir, struct ir_func *f, uint32_t *grown)
{
	arena tmp = {0};
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	int done = 0;
	for (uint32_t li = 0; li < c.nloops && !done; li++) {
		uint32_t h = c.loop_hdrs[li];
		const uint64_t *body = c.loop_body + (size_t)li * c.bw;
		uint32_t nbody = 0, bb = IR_NONE;
		for (uint32_t b = 0; b < f->nblocks; b++)
			if (bs_get(body, b)) {
				nbody++;
				if (b != h)
					bb = b;
			}
		if (h == 0 || nbody != 2 || bb == IR_NONE)
			continue;
		const struct ir_block *hb = &f->blocks[h], *lb = &f->blocks[bb];
		if (hb->n < 2 || !lb->n)
			continue;
		const struct ir_insn *t = &hb->ins[hb->n - 1], *cmp = &hb->ins[hb->n - 2];
		const struct ir_insn *lt = &lb->ins[lb->n - 1];
		if (t->op != IR_CBR || t->nsucc != 2 || t->succ[0] != bb || t->succ[1] == h ||
		    bs_get(body, t->succ[1]) || t->a[0].kind != IRO_REG || cmp->dst != t->a[0].reg ||
		    lt->op != IR_BR || lt->succ[0] != h || cmp->n != 2)
			continue;
		uint32_t x = t->succ[1];
		/* the counter and the bound: lt/le iv, B or gt/ge B, iv */
		int le;
		struct ir_opnd ivo, bo;
		if (cmp->op == IR_LT || cmp->op == IR_LE) {
			ivo = cmp->a[0], bo = cmp->a[1], le = cmp->op == IR_LE;
		} else if (cmp->op == IR_GT || cmp->op == IR_GE) {
			ivo = cmp->a[1], bo = cmp->a[0], le = cmp->op == IR_GE;
		} else {
			continue;
		}
		int bits, sgn;
		if (ivo.kind != IRO_REG || bo.kind != IRO_IMM || ivo.reg >= f->nregs ||
		    !fold_ty(f->regs[ivo.reg].ty, &bits, &sgn) || bits == 1)
			continue;
		uint32_t iv = ivo.reg;
		/* the header pure, the counter written once in the loop: add iv, S in the body */
		int ok = 1;
		for (uint32_t k = 0; k + 1 < hb->n && ok; k++)
			ok = insn_is_pure(&hb->ins[k]) && hb->ins[k].dst != iv && hb->ins[k].sret == IR_NONE;
		uint32_t inc = IR_NONE, nw = 0;
		for (uint32_t k = 0; k < lb->n && ok; k++) {
			const struct ir_insn *in = &lb->ins[k];
			if (ir_op_flags(in->op) & IR_ASYNC)
				ok = 0;   /* an await point or a spawn site is one place */
			if (in->dst == iv || in->sret == iv)
				nw++, inc = k;
		}
		if (!ok || nw != 1)
			continue;
		const struct ir_insn *ai = &lb->ins[inc];
		int64_t step;
		if (ai->op == IR_ADD && ai->n == 2 && ai->a[0].kind == IRO_REG && ai->a[0].reg == iv &&
		    ai->a[1].kind == IRO_IMM)
			step = ai->a[1].imm;
		else if (ai->op == IR_ADD && ai->n == 2 && ai->a[1].kind == IRO_REG && ai->a[1].reg == iv &&
			 ai->a[0].kind == IRO_IMM)
			step = ai->a[0].imm;
		else
			continue;
		if (step <= 0 || step > 4096)
			continue;
		/* the one way in, and the counter's start there */
		uint32_t pre = IR_NONE, nout = 0;
		for (uint32_t q = c.pred_off[h]; q < c.pred_off[h + 1]; q++)
			if (!bs_get(body, c.preds[q]))
				pre = c.preds[q], nout++;
		if (nout != 1)
			continue;
		const struct ir_block *pb = &f->blocks[pre];
		uint32_t k0 = pb->n;
		while (k0-- > 0 && pb->ins[k0].dst != iv && pb->ins[k0].sret != iv)
			;
		if (k0 == UINT32_MAX || pb->ins[k0].op != IR_COPY || pb->ins[k0].n != 1 ||
		    pb->ins[k0].a[0].kind != IRO_IMM)
			continue;
		/* the trips, each value and the one after the last within the type */
		int64_t c0 = fold_norm((uint64_t)pb->ins[k0].a[0].imm, bits, sgn);
		int64_t bnd = fold_norm((uint64_t)bo.imm, bits, sgn);
		uint64_t trips = 0;
		int runs = sgn ? (le ? c0 <= bnd : c0 < bnd)
			       : (le ? (uint64_t)c0 <= (uint64_t)bnd : (uint64_t)c0 < (uint64_t)bnd);
		if (runs) {
			uint64_t dist = (uint64_t)bnd - (uint64_t)c0;   /* exact: bnd >= c0 in the type's order */
			trips = le ? dist / (uint64_t)step + 1 : (dist + (uint64_t)step - 1) / (uint64_t)step;
		}
		if (trips > UNROLL_MAX_TRIPS)
			continue;
		/* c0 + trips * step must not pass the type's end (else the counter wraps and runs on) */
		{
			uint64_t last = (uint64_t)c0 + trips * (uint64_t)step;
			uint64_t top = bits >= 64 ? (sgn ? (uint64_t)INT64_MAX : UINT64_MAX)
					: sgn ? (UINT64_C(1) << (bits - 1)) - 1 : (UINT64_C(1) << bits) - 1;
			if (sgn ? (c0 >= 0 ? last < (uint64_t)c0 || last > top
					   : (int64_t)last > (int64_t)top)
				: last > top || last < (uint64_t)c0)
				continue;
		}
		uint32_t per = hb->n - 1 + lb->n - 1;
		if (trips * per + hb->n > UNROLL_MAX_INSNS || *grown + trips * per > UNROLL_MAX_GROWTH ||
		    (uint64_t)f->nblocks + 1 >= IR_MAX_BLOCKS)
			continue;
		/* the copies, in a new block: the counter's value an immediate in each */
		uint32_t u = ir_block_new(ir, f);
		uint32_t nr = f->nregs;
		uint8_t *known = arena_alloc(&tmp, nr);
		int64_t *val = arena_alloc(&tmp, nr * sizeof *val);
		memset(known, 0, nr);
		/* temporaries, a register of their own in each copy (the IR is not
		 * SSA: one register written in every copy is no copy the later
		 * passes propagate, nor an address the selectors fold): written
		 * once in the loop, read only there and only after that write */
		uint32_t *wl = arena_alloc(&tmp, nr * sizeof *wl), *wpos = arena_alloc(&tmp, nr * sizeof *wpos);
		uint8_t *temp = arena_alloc(&tmp, nr);
		uint32_t *rn = arena_alloc(&tmp, nr * sizeof *rn);
		memset(wl, 0, nr * sizeof *wl);
		memset(temp, 1, nr);
		for (int part = 0; part < 2; part++) {
			const struct ir_block *src = &f->blocks[part ? bb : h];
			for (uint32_t k = 0; k < src->n; k++) {
				uint32_t d = src->ins[k].dst;
				if (d != IR_NONE && d < nr)
					wl[d]++, wpos[d] = (uint32_t)part << 16 | k;
			}
		}
		for (uint32_t b = 0; b < f->nblocks; b++) {
			int in_l = b == h || b == bb;
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *in = &f->blocks[b].ins[k];
				uint32_t pos = (uint32_t)(b == bb) << 16 | k;
				for (uint32_t q = 0; q <= in->n; q++) {
					uint32_t r = q < in->n ? (in->a[q].kind == IRO_REG ? in->a[q].reg : IR_NONE) : in->sret;
					if (r != IR_NONE && r < nr && (!in_l || wl[r] != 1 || pos <= wpos[r]))
						temp[r] = 0;
				}
				if (!in_l && in->dst != IR_NONE && in->dst < nr)
					temp[in->dst] = 0;
			}
		}
		uint32_t ntemp = 0;
		for (uint32_t r = 0; r < nr; r++) {
			if (r < f->nparams || r == iv || wl[r] != 1)
				temp[r] = 0;
			ntemp += temp[r];
		}
		if ((uint64_t)nr + (trips + 1) * ntemp >= IR_MAX_REGS) {
			f->blocks[u].n = 0;
			continue;
		}
		struct ir_opnd ops[IR_MAX_ARGS + 4];
		uint64_t v = (uint64_t)c0;
		for (uint64_t it = 0; it <= trips; it++) {
			known[iv] = 1;
			val[iv] = fold_norm(v, bits, sgn);
			for (uint32_t r = 0; r < nr; r++)
				rn[r] = temp[r] ? ir_reg_new(ir, f, f->regs[r].ty, f->regs[r].name) : r;
			for (int part = 0; part < 2; part++) {
				const struct ir_block *src = &f->blocks[part ? bb : h];
				if (part && it == trips)
					break;   /* the last test: the header once more, then out */
				for (uint32_t k = 0; k + 1 < src->n; k++) {
					struct ir_insn in = src->ins[k];
					if (in.n > IR_MAX_ARGS + 4) {
						ok = 0;
						break;
					}
					const struct type *opty = NULL;
					for (uint32_t q = 0; q < in.n; q++) {
						ops[q] = in.a[q];
						if (ops[q].kind == IRO_REG && ops[q].reg < nr) {
							if (!opty)
								opty = f->regs[ops[q].reg].ty;
							if (known[ops[q].reg] && imm_slot(&in, q)) {
								ops[q].kind = IRO_IMM;
								ops[q].imm = val[ops[q].reg];
								ops[q].reg = 0;
							}
						}
					}
					in.a = ops;
					if (part && k == inc) {   /* iv = add iv, S: the next value */
						v += (uint64_t)step;
						in.op = IR_COPY;
						in.n = 1;
						ops[0].kind = IRO_IMM;
						ops[0].reg = 0;
						ops[0].imm = fold_norm(v, bits, sgn);
					}
					int64_t r;
					if (in.op == IR_CAST && in.n == 1 && ops[0].kind == IRO_REG && ops[0].reg < nr &&
					    known[ops[0].reg]) {
						/* a cast of a known value: folded, or left as it was */
						struct ir_opnd keep = ops[0];
						ops[0].kind = IRO_IMM;
						ops[0].imm = val[keep.reg];
						ops[0].reg = 0;
						if (!fold_insn(f, &in, opty, &r))
							ops[0] = keep;
					}
					if (in.op != IR_COPY && fold_insn(f, &in, opty, &r)) {
						in.op = IR_COPY;
						in.n = 1;
						ops[0].kind = IRO_IMM;
						ops[0].reg = 0;
						ops[0].imm = r;
					}
					if (in.dst != IR_NONE && in.dst < nr) {
						known[in.dst] = in.op == IR_COPY && in.n == 1 && ops[0].kind == IRO_IMM;
						val[in.dst] = ops[0].imm;
						if (known[in.dst] && in.dst != iv) {
							int b2, s2;
							if (!fold_ty(f->regs[in.dst].ty, &b2, &s2))
								known[in.dst] = 0;
						}
					}
					for (uint32_t q = 0; q < in.n; q++)
						if (ops[q].kind == IRO_REG && ops[q].reg < nr)
							ops[q].reg = rn[ops[q].reg];
					if (in.dst != IR_NONE && in.dst < nr)
						in.dst = rn[in.dst];
					if (in.sret != IR_NONE && in.sret < nr)
						in.sret = rn[in.sret];
					ir_append(ir, f, u, &in);
				}
				if (!ok)
					break;
			}
			if (!ok)
				break;
		}
		if (!ok) {
			f->blocks[u].n = 0;   /* unreached: ir_prune drops it */
			continue;
		}
		struct ir_insn br;
		memset(&br, 0, sizeof br);
		br.op = IR_BR;
		br.dst = br.sret = IR_NONE;
		br.succ = &x;
		br.nsucc = 1;
		br.sp = t->sp;
		ir_append(ir, f, u, &br);
		struct ir_insn *pt = &f->blocks[pre].ins[f->blocks[pre].n - 1];
		for (uint32_t s = 0; s < pt->nsucc; s++)
			if (pt->succ[s] == h)
				pt->succ[s] = u;
		*grown += (uint32_t)(trips * per);
		done = 1;
	}
	arena_free(&tmp);
	return done;
}

static uint32_t pass_unroll(struct ir_program *ir, struct ir_func *f)
{
	uint32_t n = 0, grown = 0;
	while (n < UNROLL_MAX_ROUNDS && unroll_one(ir, f, &grown)) {
		ir_prune(ir, f);
		n++;
	}
	return n;
}

/* ---- public entry point -------------------------------------------------- */

/* ---- Pass 0b: a small join copied into its predecessors ----------------- */

#define TAILDUP_MAX 20u        /* instructions of a block copied into each predecessor */
#define TAILDUP_GROWTH 2048u   /* instructions a function may grow by so */

/* May in be copied into a predecessor's end (no call, nothing async, no
 * intrinsic)? */
static int taildup_ok(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_CALL: case IR_FUTURE: case IR_SPAWN: case IR_CANCEL: case IR_AWAIT_TAKE:
	case IR_ISR_ENTER: case IR_ISR_EXIT: case IR_INTRINSIC:
		return 0;
	default:
		return !(ir_op_flags(in->op) & IR_ASYNC);
	}
}

#define TAILDUP_UP 8u   /* blocks a predecessor's knowledge is looked for in, up its chain */

/* Does predecessor pb know at its end something J reads before J writes
 * it? Looked for in pb and up the chain of blocks each the one
 * predecessor of the next (at most TAILDUP_UP): a register an edge on the
 * chain compares with a constant (a `cbr` on `eq x, K` or `ne x, K`
 * written in its source), or a tag or value J reads again through an
 * address register a chain block read it through into such a register
 * (pass_eqknown, once pass_avail made the two one); a length J reads or
 * sets that a chain block set (pass_lenreg, memfwd); a value or tag J
 * reads through an address register a chain block stored or set it
 * through (memfwd); a register written there as an immediate. */
static uint32_t taildup_root(const struct ir_insn *const *def1, uint32_t nr, uint32_t r)
{
	for (int k = 0; k < 8 && r < nr && def1[r] && def1[r]->op == IR_COPY && def1[r]->n == 1 &&
			def1[r]->a[0].kind == IRO_REG;
	     k++)
		r = def1[r]->a[0].reg;
	return r;
}

static int taildup_useful(const struct ir_func *f, const struct cfg_info *c, uint32_t pb,
			  const struct ir_block *J, const struct ir_insn *const *def1, uint32_t nr)
{
	uint32_t chain[TAILDUP_UP], ex[TAILDUP_UP * 2], nc = 0, ne = 0;
	for (uint32_t b = pb; nc < TAILDUP_UP && b < f->nblocks;) {
		chain[nc++] = b;
		uint32_t q = b && c->pred_off[b + 1] - c->pred_off[b] == 1 ? c->preds[c->pred_off[b]] : IR_NONE;
		const struct ir_block *Q = q != IR_NONE ? &f->blocks[q] : NULL;
		const struct ir_insn *t = Q && Q->n ? &Q->ins[Q->n - 1] : NULL;
		if (t && t->op == IR_CBR && t->a[0].kind == IRO_REG && t->succ[0] != t->succ[1] && ne < TAILDUP_UP * 2)
			ex[ne++] = t->a[0].reg;   /* the condition itself */
		if (t && t->op == IR_CBR && t->a[0].kind == IRO_REG)
			for (uint32_t i = Q->n - 1; i-- > 0;) {
				const struct ir_insn *e = &Q->ins[i];
				if (e->dst != t->a[0].reg)
					continue;
				if ((e->op == IR_EQ || e->op == IR_NE) && e->n == 2) {
					if (e->a[0].kind == IRO_REG && e->a[1].kind == IRO_IMM)
						ex[ne++] = e->a[0].reg;
					else if (e->a[1].kind == IRO_REG && e->a[0].kind == IRO_IMM)
						ex[ne++] = e->a[1].reg;
				}
				break;
			}
		if (q == IR_NONE || q == b)
			break;
		for (uint32_t k = 0; k < nc; k++)
			if (chain[k] == q)
				q = IR_NONE;
		if (q == IR_NONE)
			break;
		b = q;
	}
	for (uint32_t i = 0; i < J->n; i++) {
		const struct ir_insn *w = &J->ins[i];
		for (uint32_t o = 0; o < w->n; o++) {
			if (w->a[o].kind != IRO_REG)
				continue;
			uint32_t r = w->a[o].reg;
			int written = 0;
			for (uint32_t k = 0; k < i; k++)
				written |= J->ins[k].dst == r;
			if (written)
				continue;
			for (uint32_t k = 0; k < ne; k++)
				if (ex[k] == r)
					return 1;
			for (uint32_t cb = 0; cb < nc; cb++) {
				const struct ir_block *P = &f->blocks[chain[cb]];
				for (uint32_t k = 0; k < P->n; k++) {
					const struct ir_insn *x = &P->ins[k];
					if (x->dst == r && x->op == IR_COPY && x->n == 1 && x->a[0].kind == IRO_IMM)
						return 1;
					if (o != 0 || !x->n || x->a[0].kind != IRO_REG ||
					    taildup_root(def1, nr, x->a[0].reg) != taildup_root(def1, nr, r))
						continue;
					if ((w->op == IR_LEN || w->op == IR_SET_LEN) && x->op == IR_SET_LEN)
						return 1;
					if ((w->op == IR_LOAD || w->op == IR_GET_TAG) && (x->op == IR_STORE || x->op == IR_SET_TAG))
						return 1;
					if ((w->op == IR_LOAD || w->op == IR_GET_TAG) && x->op == w->op && x->space == w->space)
						for (uint32_t e = 0; e < ne; e++)
							if (ex[e] == x->dst)
								return 1;
				}
			}
		}
	}
	return 0;
}

/* A block J of at most TAILDUP_MAX instructions with two or more
 * predecessors, none of them a back edge into it (J heads no loop) nor J
 * itself, its instructions taildup_ok: each predecessor that ends in `br
 * J` takes a copy of J's instructions in place of that branch, J's
 * terminator included. A register J writes once and reads only there (a
 * temporary) has a register of its own in each copy; the IR is not SSA,
 * so any other register is the same register in every copy. What a
 * predecessor knows at its end then reaches what J computes: the arms of
 * a match that meet to step a pointer by the variant's size know the tag
 * (records' walk), a push in an arm and the push after the join are in
 * one block (bintrees' make). `ir_prune` joins and drops the blocks. */
static uint32_t pass_taildup(struct ir_program *ir, struct ir_func *f)
{
	uint32_t nb = f->nblocks, nr = f->nregs;
	if (nb < 3 || !nr)
		return 0;
	arena tmp = {0};
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef), *defb = arena_alloc(&tmp, nr * sizeof *defb);
	uint8_t *outside = arena_alloc(&tmp, nr);   /* read in a block other than its write's */
	const struct ir_insn **def1 = arena_alloc(&tmp, nr * sizeof *def1);   /* the one write, or NULL */
	memset(def1, 0, nr * sizeof *def1);
	memset(ndef, 0, nr * sizeof *ndef);
	memset(outside, 0, nr);
	for (uint32_t r = 0; r < nr; r++)
		defb[r] = IR_NONE;
	for (uint32_t p = 0; p < f->nparams && p < nr; p++)
		ndef[p] = 1;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < nr)
				ndef[in->dst]++, defb[in->dst] = b;
			if (in->sret != IR_NONE && in->sret < nr)
				ndef[in->sret] += 2;   /* never a temporary */
		}
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t o = 0; o < in->n; o++)
				if (in->a[o].kind == IRO_REG && in->a[o].reg < nr && defb[in->a[o].reg] != b)
					outside[in->a[o].reg] = 1;
			if (in->dst != IR_NONE && in->dst < nr)
				def1[in->dst] = ndef[in->dst] == 1 && in->dst >= f->nparams ? in : NULL;
		}
	uint32_t grown = 0, done = 0;
	uint32_t *map = arena_alloc(&tmp, nr * sizeof *map);
	uint8_t *dirty = arena_alloc(&tmp, nb), *use = arena_alloc(&tmp, nb);   /* a block changed this round */
	memset(dirty, 0, nb);
	for (uint32_t j = 1; j < nb; j++) {
		const struct ir_block *J = &f->blocks[j];
		if (c.rpo_idx[j] == IR_NONE || !J->n || J->n > TAILDUP_MAX ||
		    c.pred_off[j + 1] - c.pred_off[j] < 2)
			continue;
		const struct ir_insn *t = &J->ins[J->n - 1];
		int ok = t->op == IR_BR || t->op == IR_CBR || t->op == IR_RET;
		for (uint32_t i = 0; i < J->n && ok; i++)
			ok = taildup_ok(&J->ins[i]);
		for (uint32_t q = c.pred_off[j]; q < c.pred_off[j + 1] && ok; q++)
			ok = c.preds[q] != j && !dom_dominates(&c, j, c.preds[q]);
		for (uint32_t s = 0; s < t->nsucc && ok; s++)
			ok = t->succ[s] != j;
		if (!ok)
			continue;
		/* the predecessors that end in br J and know something J uses */
		uint32_t np = 0;
		ok = !dirty[j];
		for (uint32_t q = c.pred_off[j]; q < c.pred_off[j + 1] && ok; q++)
			ok = !dirty[c.preds[q]];
		for (uint32_t q = c.pred_off[j]; q < c.pred_off[j + 1] && ok; q++) {
			uint32_t pb = c.preds[q];
			const struct ir_block *P = &f->blocks[pb];
			use[q - c.pred_off[j]] = P->n && P->ins[P->n - 1].op == IR_BR && P->ins[P->n - 1].succ[0] == j &&
						 taildup_useful(f, &c, pb, J, def1, nr);
			np += use[q - c.pred_off[j]];
		}
		if (!ok || !np || grown + np * J->n > TAILDUP_GROWTH ||
		    (uint64_t)f->nregs + (uint64_t)np * J->n >= IR_MAX_REGS)
			continue;
		uint32_t jn = J->n;
		struct ir_insn *jins = J->ins;
		dirty[j] = 1;
		for (uint32_t s = 0; s < t->nsucc; s++)
			dirty[t->succ[s]] = 1;
		for (uint32_t q = c.pred_off[j]; q < c.pred_off[j + 1]; q++) {
			struct ir_block *P = &f->blocks[c.preds[q]];
			if (!use[q - c.pred_off[j]])
				continue;
			dirty[c.preds[q]] = 1;
			for (uint32_t r = 0; r < nr; r++)
				map[r] = r;
			for (uint32_t i = 0; i < jn; i++) {
				uint32_t d = jins[i].dst;
				if (d != IR_NONE && d < nr && d >= f->nparams && ndef[d] == 1 && !outside[d] &&
				    defb[d] == j)
					map[d] = ir_reg_new(ir, f, f->regs[d].ty, f->regs[d].name);
			}
			P->n--;   /* its br */
			for (uint32_t i = 0; i < jn; i++) {
				struct ir_insn x = insn_own(ir, &jins[i]);
				for (uint32_t o = 0; o < x.n; o++)
					if (x.a[o].kind == IRO_REG && x.a[o].reg < nr)
						x.a[o].reg = map[x.a[o].reg];
				if (x.dst != IR_NONE && x.dst < nr)
					x.dst = map[x.dst];
				if (P->n == P->cap) {
					uint32_t cap = P->cap ? P->cap * 2u : 8u;
					struct ir_insn *ni = arena_alloc(&ir->a, cap * sizeof *ni);
					if (P->n)
						memcpy(ni, P->ins, P->n * sizeof *ni);
					P->ins = ni;
					P->cap = cap;
				}
				P->ins[P->n++] = x;
			}
			grown += jn;
		}
		done++;
	}
	arena_free(&tmp);
	if (done)
		ir_prune(ir, f);
	return done;
}

/* ---- Pass 0c: what the edge into a block says of an integer ------------- */

#define EQK_MAX 32u   /* registers a block's walk knows at once */
#define EQK_GLOBAL 1024u   /* registers written once by a constant, known everywhere */

static int eqk_get(const uint32_t *kr, const int64_t *kv, uint32_t nk, uint32_t r, int64_t *v)
{
	for (uint32_t k = 0; k < nk; k++)
		if (kr[k] == r) {
			*v = kv[k];
			return 1;
		}
	return 0;
}

/* Does the plain integer type t hold v (as an operand of its type)? */
static int eqk_fits(const struct type *t, int64_t v)
{
	int bits, sgn;
	if (!fold_ty(t, &bits, &sgn))
		return 0;
	if (t->kind == TY_BOOL)
		return v == 0 || v == 1;
	if (bits == 64)
		return sgn || v >= 0;
	if (sgn)
		return v >= -(INT64_C(1) << (bits - 1)) && v < (INT64_C(1) << (bits - 1));
	return v >= 0 && v < (INT64_C(1) << bits);
}

/* The element k of a constant array of integers in flash, if g (written
 * once) is its address. */
static int eqk_flash(const struct ir_func *f, uint32_t g, int64_t k, int64_t *v)
{
	const struct ir_insn *def = NULL;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (f->blocks[b].ins[i].dst == g) {
				if (def)
					return 0;
				def = &f->blocks[b].ins[i];
			}
	if (!def || def->op != IR_GLOBAL || !def->glob || def->glob->space != IRS_FLASH || def->glob->var ||
	    !def->glob->init || def->glob->init->kind != CV_ARRAY || k < 0 ||
	    (uint64_t)k >= def->glob->init->u.agg.n)
		return 0;
	const struct cval *e = &def->glob->init->u.agg.e[k];
	if (e->kind != CV_INT)
		return 0;
	*v = e->u.i;
	return 1;
}

/* A block whose one predecessor ends in `cbr %c` to it, c written there
 * by `eq x, K` (on the true edge) or `ne x, K` (the false one), x an
 * integer register not written after the comparison, knows that x is K:
 * until x is written, x read by arithmetic, a comparison, a cast, a copy,
 * a check or as an element's index reads K, a cast of a known value its
 * type holds is a copy of it, and a load from flash of an element at a
 * known index of a constant array of integers is a copy of the element;
 * what a block knows at its end reaches a block that only it enters. The
 * arm of a match knows its tag, and the variant's size from the size
 * table is an immediate (records' walk, after pass_taildup). */
static uint32_t pass_eqknown(struct ir_program *ir, struct ir_func *f)
{
	uint32_t nb = f->nblocks, nr = f->nregs;
	if (nb < 2 || !nr)
		return 0;
	arena tmp = {0};
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	uint32_t *kr = arena_alloc(&tmp, (size_t)nb * EQK_MAX * sizeof *kr);
	int64_t *kv = arena_alloc(&tmp, (size_t)nb * EQK_MAX * sizeof *kv);
	uint32_t *nkb = arena_alloc(&tmp, nb * sizeof *nkb);
	memset(nkb, 0, nb * sizeof *nkb);
	uint32_t made = 0;
	/* registers written once, by a copy of an immediate: known everywhere
	 * (each read comes after the write on every path) */
	uint32_t *nd = arena_alloc(&tmp, nr * sizeof *nd);
	memset(nd, 0, nr * sizeof *nd);
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (f->blocks[b].ins[i].dst < nr)
				nd[f->blocks[b].ins[i].dst]++;
	for (uint32_t p = 0; p < f->nparams && p < nr; p++)
		nd[p]++;
	uint32_t *GR = arena_alloc(&tmp, EQK_GLOBAL * sizeof *GR), ng = 0;
	int pruned = 0;
	int64_t *GV = arena_alloc(&tmp, EQK_GLOBAL * sizeof *GV);
	for (uint32_t k = 0; k < c.nreach; k++) {
		uint32_t b = c.rpo[k];
		struct ir_block *bb = &f->blocks[b];
		uint32_t R[EQK_MAX], nk = 0;
		int64_t V[EQK_MAX];
		if (b && c.pred_off[b + 1] - c.pred_off[b] != 1 && c.idom[b] != IR_NONE && c.idom[b] != b &&
		    c.rpo_idx[c.idom[b]] < k) {
			/* what the immediate dominator knew of registers written once
			 * holds on every path here */
			uint32_t d = c.idom[b];
			for (uint32_t q = 0; q < nkb[d] && nk < EQK_MAX; q++) {
				uint32_t r = kr[(size_t)d * EQK_MAX + q];
				if (r < nr && nd[r] == 1)
					R[nk] = r, V[nk] = kv[(size_t)d * EQK_MAX + q], nk++;
			}
		}
		if (b && c.pred_off[b + 1] - c.pred_off[b] == 1) {
			uint32_t pb = c.preds[c.pred_off[b]];
			const struct ir_block *P = &f->blocks[pb];
			if (c.rpo_idx[pb] != IR_NONE && c.rpo_idx[pb] < k) {   /* what it knew at its end */
				nk = nkb[pb];
				memcpy(R, kr + (size_t)pb * EQK_MAX, nk * sizeof *R);
				memcpy(V, kv + (size_t)pb * EQK_MAX, nk * sizeof *V);
			}
			const struct ir_insn *t = P->n ? &P->ins[P->n - 1] : NULL;
			if (t && t->op == IR_CBR && t->nsucc == 2 && t->succ[0] != t->succ[1] &&
			    t->a[0].kind == IRO_REG) {
				uint32_t cr = t->a[0].reg, at = UINT32_MAX;
				for (uint32_t i = P->n - 1; i-- > 0 && at == UINT32_MAX;)
					if (P->ins[i].dst == cr)
						at = i;
				const struct ir_insn *e = at != UINT32_MAX ? &P->ins[at] : NULL;
				int edge_true = t->succ[0] == b;
				if (cr < nr && f->regs[cr].ty && f->regs[cr].ty->kind == TY_BOOL) {
					/* the condition itself, on its edge */
					uint32_t w = 0;
					for (uint32_t q = 0; q < nk; q++)
						if (R[q] != cr)
							R[w] = R[q], V[w] = V[q], w++;
					nk = w;
					if (nk < EQK_MAX)
						R[nk] = cr, V[nk] = edge_true, nk++;
				}
				if (e && e->n == 2 && ((e->op == IR_EQ && edge_true) || (e->op == IR_NE && !edge_true))) {
					uint32_t x = IR_NONE;
					int64_t kval = 0;
					if (e->a[0].kind == IRO_REG && e->a[1].kind == IRO_IMM)
						x = e->a[0].reg, kval = e->a[1].imm;
					else if (e->a[1].kind == IRO_REG && e->a[0].kind == IRO_IMM)
						x = e->a[1].reg, kval = e->a[0].imm;
					int written = 0;
					for (uint32_t i = at + 1; i < P->n && x != IR_NONE; i++)
						written |= P->ins[i].dst == x;
					if (x != IR_NONE && x < nr && !written && eqk_fits(f->regs[x].ty, kval)) {
						uint32_t w = 0;
						for (uint32_t q = 0; q < nk; q++)
							if (R[q] != x)
								R[w] = R[q], V[w] = V[q], w++;
						nk = w;
						if (nk < EQK_MAX)
							R[nk] = x, V[nk] = kval, nk++;
					}
				}
			}
		}
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			int64_t v;
			int subst = in->op == IR_COPY || in->op == IR_CAST || (avail_pure(in) && in->op != IR_NEG &&
				    in->op != IR_NOT) || (ir_op_flags(in->op) & IR_CHECK);
			const struct type *opty = NULL;   /* the operands' type, before they were known */
			for (uint32_t o = 0; o < in->n && !opty; o++)
				if (in->a[o].kind == IRO_REG && in->a[o].reg < nr)
					opty = f->regs[in->a[o].reg].ty;
			if (in->op == IR_ELEM && in->n == 2 && in->a[1].kind == IRO_REG &&
			    (eqk_get(R, V, nk, in->a[1].reg, &v) || eqk_get(GR, GV, ng, in->a[1].reg, &v)) && v >= 0) {
				in->a[1] = (struct ir_opnd){IRO_IMM, 0, v};
				made++;
			}
			for (uint32_t o = 0; subst && o < in->n; o++)
				if (in->a[o].kind == IRO_REG &&
				    (eqk_get(R, V, nk, in->a[o].reg, &v) || eqk_get(GR, GV, ng, in->a[o].reg, &v))) {
					/* An immediate loses the source type. Keep the register
					 * unless the cast can become a copy below (in particular,
					 * integer to float still needs a numeric conversion). */
					if (in->op == IR_CAST && (in->dst >= nr || !eqk_fits(f->regs[in->dst].ty, v)))
						continue;
					in->a[o] = (struct ir_opnd){IRO_IMM, 0, v};
					made++;
				}
			if (in->op == IR_CAST && in->n == 1 && in->a[0].kind == IRO_IMM && in->dst < nr &&
			    eqk_fits(f->regs[in->dst].ty, in->a[0].imm))
				in->op = IR_COPY;
			/* an operation of immediates is its result; x + 0, x * 1 and the like are x */
			if (avail_pure(in) && in->op != IR_NEG && in->op != IR_NOT && opty && in->n == 2) {
				if (in->a[0].kind == IRO_IMM && in->a[1].kind == IRO_IMM && fold_insn(f, in, opty, &v)) {
					in->op = IR_COPY;
					in->n = 1;
					in->a[0] = (struct ir_opnd){IRO_IMM, 0, v};
					made++;
				} else if (in->dst < nr && f->regs[in->dst].ty == opty) {
					int keep = -1;
					int64_t i0 = in->a[0].kind == IRO_IMM ? in->a[0].imm : -1;
					int64_t i1 = in->a[1].kind == IRO_IMM ? in->a[1].imm : -1;
					switch (in->op) {
					case IR_ADD: case IR_OR: case IR_XOR:
						keep = i1 == 0 && in->a[0].kind == IRO_REG ? 0 : i0 == 0 && in->a[1].kind == IRO_REG ? 1 : -1;
						break;
					case IR_SUB: case IR_SHL: case IR_SHR:
						keep = i1 == 0 && in->a[0].kind == IRO_REG ? 0 : -1;
						break;
					case IR_MUL:
						keep = i1 == 1 && in->a[0].kind == IRO_REG ? 0 : i0 == 1 && in->a[1].kind == IRO_REG ? 1 : -1;
						break;
					default:
						break;
					}
					if (keep >= 0) {
						in->a[0] = in->a[keep];
						in->op = IR_COPY;
						in->n = 1;
						made++;
					}
				}
			}
			if (in->op == IR_LOAD && in->space == IRS_FLASH && in->n == 1 && in->a[0].kind == IRO_REG &&
			    in->dst < nr) {
				const struct ir_insn *ad = NULL;
				for (uint32_t q = i; q-- > 0 && !ad;)
					if (bb->ins[q].dst == in->a[0].reg)
						ad = &bb->ins[q];
				if (ad && ad->op == IR_ELEM && ad->n == 2 && ad->a[0].kind == IRO_REG &&
				    ad->a[1].kind == IRO_IMM && eqk_flash(f, ad->a[0].reg, ad->a[1].imm, &v) &&
				    eqk_fits(f->regs[in->dst].ty, v)) {
					in->op = IR_COPY;
					in->space = 0;
					in->a = arena_alloc(&ir->a, sizeof *in->a);
					in->a[0] = (struct ir_opnd){IRO_IMM, 0, v};
					made++;
				}
			}
			if (in->dst != IR_NONE) {
				uint32_t w = 0;
				for (uint32_t q = 0; q < nk; q++)
					if (R[q] != in->dst)
						R[w] = R[q], V[w] = V[q], w++;
				nk = w;
				if (in->op == IR_COPY && in->n == 1 && in->a[0].kind == IRO_IMM && in->dst < nr &&
				    eqk_fits(f->regs[in->dst].ty, in->a[0].imm)) {
					if (nd[in->dst] == 1 && in->dst >= f->nparams && ng < EQK_GLOBAL)
						GR[ng] = in->dst, GV[ng] = in->a[0].imm, ng++;
					else if (nk < EQK_MAX)
						R[nk] = in->dst, V[nk] = in->a[0].imm, nk++;
				}
			}
		}
		/* a branch on a known condition goes one way */
		struct ir_insn *bt = bb->n ? &bb->ins[bb->n - 1] : NULL;
		int64_t cv;
		if (bt && bt->op == IR_CBR && bt->nsucc == 2 && bt->n == 1 &&
		    (bt->a[0].kind == IRO_IMM ? (cv = bt->a[0].imm, 1)
		     : eqk_get(R, V, nk, bt->a[0].reg, &cv) || eqk_get(GR, GV, ng, bt->a[0].reg, &cv))) {
			uint32_t *sc = arena_alloc(&ir->a, sizeof *sc);
			sc[0] = bt->succ[cv ? 0 : 1];
			bt->op = IR_BR;
			bt->n = 0;
			bt->succ = sc;
			bt->nsucc = 1;
			pruned = 1;
			made++;
		}
		nkb[b] = nk;
		memcpy(kr + (size_t)b * EQK_MAX, R, nk * sizeof *R);
		memcpy(kv + (size_t)b * EQK_MAX, V, nk * sizeof *V);
	}
	arena_free(&tmp);
	if (pruned)
		ir_prune(ir, f);
	return made;
}

/* ---- Before the passes: an Option<&T> parameter passed as its word ------- */

#define NPARAM_MAX 4096u   /* functions looked at */

static int niche_slot_ty(struct type *t);

/* Is f a function whose every reference is a direct call (no address
 * taken, no future, spawn, export, callback, entry point)? */
static int nparam_direct(const struct ir_program *ir, const struct ir_func *f)
{
	if (!(f->flags & IRF_LOWERED) || !f->nblocks ||
	    (f->flags & (IRF_EXTERN | IRF_EXPORT | IRF_CCALLBACK | IRF_ISR | IRF_ASYNC | IRF_START | IRF_TRAP)))
		return 0;
	for (uint32_t i = 0; i < ir->nentries; i++)
		if (ir->entries[i] == f)
			return 0;
	for (uint32_t i = 0; i < ir->nvectors; i++)
		if (ir->vectors[i].fn == f)
			return 0;
	for (uint32_t i = 0; i < ir->nstates; i++)
		if (ir->states[i]->poll == f || ir->states[i]->cancel == f)
			return 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		const struct ir_func *g = ir->funcs[i];
		for (uint32_t b = 0; g && b < g->nblocks; b++)
			for (uint32_t k = 0; k < g->blocks[b].n; k++) {
				const struct ir_insn *in = &g->blocks[b].ins[k];
				if (in->callee == f && in->op != IR_CALL)
					return 0;
			}
	}
	return 1;
}

/* A byval parameter of a niche Option<&T> (one word, docs/ir.md §2: the
 * reference, 0 for None) of a function only called directly is passed as
 * its word, a usize: each caller loads the word from the copy it made
 * (the payload's load, which pass_niche makes a register), and the callee
 * stores it into a slot of its own at the entry, its old parameter's
 * reads reading that slot (which pass_niche makes a register too). The
 * Option a function makes to pass a list's next node (sexp's walk_chain)
 * is no copy through memory on either side. */
static uint32_t pass_niche_params(struct ir_program *ir)
{
	uint32_t made = 0;
	for (uint32_t fi = 0; fi < ir->nfuncs && fi < NPARAM_MAX; fi++) {
		struct ir_func *f = ir->funcs[fi];
		if (!f || !f->byval)
			continue;
		uint32_t base = f->sret ? 1u : 0u;
		/* a parameter of such a type at all, before nparam_direct reads
		 * the whole program */
		int any = 0;
		for (uint32_t p = base; p < f->nparams && p < f->nregs && !any; p++)
			any = f->byval[p] && f->regs[p].ty && f->regs[p].ty->kind == TY_REF && f->regs[p].ty->a &&
			      niche_slot_ty(f->regs[p].ty->a);
		if (!any || !nparam_direct(ir, f))
			continue;
		for (uint32_t p = base; p < f->nparams; p++) {
			if (!f->byval[p] || p >= f->nregs)
				continue;
			struct type *rt = f->regs[p].ty;
			struct type *ot = rt && rt->kind == TY_REF ? rt->a : NULL;
			if (!ot || !niche_slot_ty(ot) || f->nregs + 4 >= IR_MAX_REGS)
				continue;
			int written = 0, args = 1;
			for (uint32_t b = 0; b < f->nblocks; b++)
				for (uint32_t k = 0; k < f->blocks[b].n; k++)
					written |= f->blocks[b].ins[k].dst == p || f->blocks[b].ins[k].sret == p;
			for (uint32_t i = 0; i < ir->nfuncs && args; i++) {
				const struct ir_func *g = ir->funcs[i];
				for (uint32_t b = 0; g && b < g->nblocks && args; b++)
					for (uint32_t k = 0; k < g->blocks[b].n && args; k++) {
						const struct ir_insn *in = &g->blocks[b].ins[k];
						if (in->callee == f && (p - base >= in->n || in->a[p - base].kind != IRO_REG ||
									g->nregs + 3 >= IR_MAX_REGS))
							args = 0;
					}
			}
			if (written || !args)
				continue;
			const char *spn = rt->name;
			/* the callers: the payload's word, loaded */
			for (uint32_t i = 0; i < ir->nfuncs; i++) {
				struct ir_func *g = ir->funcs[i];
				for (uint32_t b = 0; g && b < g->nblocks; b++)
					for (uint32_t k = 0; k < g->blocks[b].n; k++) {
						if (g->blocks[b].ins[k].callee != f)
							continue;
						struct ir_opnd ad = g->blocks[b].ins[k].a[p - base];
						span sp = g->blocks[b].ins[k].sp;
						/* the word, through a usize reference (0 for None) */
						uint32_t pr = ir_reg_new(ir, g, t_ref(t_usize, 0, spn, NULL), NULL);
						uint32_t w = ir_reg_new(ir, g, t_usize, NULL);
						struct ir_opnd o1[1];
						struct ir_insn x;
						memset(&x, 0, sizeof x);
						x.sret = IR_NONE;
						x.sp = sp;
						o1[0] = ad;
						x.op = IR_CAST, x.dst = pr, x.a = o1, x.n = 1;
						block_insert_at(ir, &g->blocks[b], k, &x);
						o1[0] = (struct ir_opnd){IRO_REG, pr, 0};
						x.op = IR_LOAD, x.dst = w, x.space = IRS_RAM;
						block_insert_at(ir, &g->blocks[b], k + 1, &x);
						k += 2;
						g->blocks[b].ins[k].a[p - base] = (struct ir_opnd){IRO_REG, w, 0};
					}
			}
			/* the callee: its slot, the word stored as the payload */
			uint32_t s = ir_slot_new(ir, f, ot, f->regs[p].name);
			uint32_t a = ir_reg_new(ir, f, t_ref(ot, 1, spn, NULL), f->regs[p].name);
			uint32_t pr = ir_reg_new(ir, f, t_ref(t_usize, 1, spn, NULL), NULL);
			for (uint32_t b = 0; b < f->nblocks; b++)
				for (uint32_t k = 0; k < f->blocks[b].n; k++) {
					struct ir_insn *in = &f->blocks[b].ins[k];
					for (uint32_t o = 0; o < in->n; o++)
						if (in->a[o].kind == IRO_REG && in->a[o].reg == p)
							in->a[o].reg = a;
				}
			f->regs[p].ty = t_usize;
			f->byval[p] = 0;
			struct ir_opnd o2[2];
			struct ir_insn x;
			memset(&x, 0, sizeof x);
			x.sret = IR_NONE;
			x.sp = f->sp;
			x.op = IR_ADDR, x.dst = a, x.k = s, x.n = 0, x.a = o2;
			block_insert_at(ir, &f->blocks[0], 0, &x);
			/* the word itself, through a usize reference: it may be 0 (None),
			 * so it never is a reference (pass_niche takes a reference cast into
			 * the slot for Some) */
			o2[0] = (struct ir_opnd){IRO_REG, a, 0};
			x.op = IR_CAST, x.dst = pr, x.k = 0, x.j = 0, x.n = 1;
			block_insert_at(ir, &f->blocks[0], 1, &x);
			o2[0] = (struct ir_opnd){IRO_REG, pr, 0};
			o2[1] = (struct ir_opnd){IRO_REG, p, 0};
			x.op = IR_STORE, x.dst = IR_NONE, x.space = IRS_RAM, x.n = 2;
			block_insert_at(ir, &f->blocks[0], 2, &x);
			made++;
		}
	}
	return made;
}

/* ---- Sums of registers that cancel, across blocks ----------------------- */

#define LIN_TERMS 4u   /* registers a sum keeps apart */

struct linf {
	uint8_t ok, n;
	uint32_t r[LIN_TERMS];
	int64_t c[LIN_TERMS];
	int64_t k;
};

static void lin_add(struct linf *x, uint32_t r, int64_t c)
{
	for (uint32_t i = 0; i < x->n; i++)
		if (x->r[i] == r) {
			x->c[i] = (int64_t)((uint64_t)x->c[i] + (uint64_t)c);
			if (!x->c[i]) {
				x->r[i] = x->r[x->n - 1], x->c[i] = x->c[x->n - 1];
				x->n--;
			}
			return;
		}
	if (x->n == LIN_TERMS) {
		x->ok = 0;
		return;
	}
	x->r[x->n] = r, x->c[x->n] = c, x->n++;
}

/* An add or sub of plain integers, each register written once (a
 * parameter never), is a sum of registers and a constant over the ones
 * that are no such add or sub (at most LIN_TERMS of them), in the type's
 * wrapping arithmetic: a sum whose registers cancel is its constant, one
 * that is a register itself is a copy of it. Every read of a register
 * written once comes after its write, so the sums hold wherever the
 * instruction is (the vectoriser's guards across their blocks: `(b + i) -
 * b` against i, conv2d's nine of them a row). */
static uint32_t pass_linear(struct ir_func *f)
{
	uint32_t nr = f->nregs, nb = f->nblocks, made = 0;
	if (!nr || !nb)
		return 0;
	arena tmp = {0};
	uint32_t *nd = arena_alloc(&tmp, nr * sizeof *nd);
	struct linf *L = arena_alloc(&tmp, nr * sizeof *L);
	memset(nd, 0, nr * sizeof *nd);
	for (uint32_t p = 0; p < f->nparams && p < nr; p++)
		nd[p]++;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < nr)
				nd[in->dst]++;
			if (in->sret != IR_NONE && in->sret < nr)
				nd[in->sret] += 2;
		}
	struct cfg_info c;
	cfg_build(&tmp, f, &c);
	for (uint32_t q = 0; q < c.nreach; q++) {
		struct ir_block *bb = &f->blocks[c.rpo[q]];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			int bits, sgn;
			uint32_t d = in->dst;
			if ((in->op != IR_ADD && in->op != IR_SUB) || in->n != 2 || d == IR_NONE || d >= nr || nd[d] != 1 ||
			    d < f->nparams || !plain_int(f->regs[d].ty) || !fold_ty(f->regs[d].ty, &bits, &sgn))
				continue;
			struct linf x = {1, 0, {0}, {0}, 0};
			for (uint32_t o = 0; o < 2 && x.ok; o++) {
				int64_t s = o == 1 && in->op == IR_SUB ? -1 : 1;
				const struct ir_opnd *a = &in->a[o];
				if (a->kind == IRO_IMM) {
					x.k = (int64_t)((uint64_t)x.k + (uint64_t)s * (uint64_t)a->imm);
					continue;
				}
				uint32_t r = a->reg;
				if (r >= nr || f->regs[r].ty != f->regs[d].ty || nd[r] != 1) {
					x.ok = 0;
					break;
				}
				if (L[r].ok) {
					for (uint32_t t = 0; t < L[r].n && x.ok; t++)
						lin_add(&x, L[r].r[t], (int64_t)((uint64_t)s * (uint64_t)L[r].c[t]));
					x.k = (int64_t)((uint64_t)x.k + (uint64_t)s * (uint64_t)L[r].k);
				} else {
					lin_add(&x, r, s);
				}
			}
			if (!x.ok)
				continue;
			L[d] = x;
			if (x.n == 0) {
				in->op = IR_COPY;
				in->n = 1;
				in->a[0] = (struct ir_opnd){IRO_IMM, 0, fold_norm((uint64_t)x.k, bits, sgn)};
				made++;
			} else if (x.n == 1 && x.c[0] == 1 && fold_norm((uint64_t)x.k, bits, sgn) == 0 && x.r[0] != d &&
				   !(in->a[0].kind == IRO_REG && in->a[0].reg == x.r[0] && in->a[1].kind == IRO_IMM)) {
				in->op = IR_COPY;
				in->n = 1;
				in->a[0] = (struct ir_opnd){IRO_REG, x.r[0], 0};
				made++;
			}
		}
	}
	arena_free(&tmp);
	return made;
}

/* ---- An element's offset from a length, at a loop's exits ---------------- */

#define TOPX_ROUNDS 64u      /* loops of one function the pass looks at */
#define TOPX_MAX_EDGES 256u  /* blocks it puts on edges in one function */
#define TOPX_CANDS 8u        /* registers of one loop it looks at */

/* What a write of T says (pass_topexit): T = cast(elem X, L) - R + K, the
 * address of the element of array X at index L as an offset from R, with
 * K = n × the element's size and `L = L + n` later in the block (a push
 * or an extend: its data stack's new top), or K = 0 (that of L as it is). */
struct topx {
	uint32_t x, l, r;          /* the array, the length, the base (registers) */
	struct type *ety, *uty;    /* the element address's type, the offset's */
};

/* The one instruction that writes r (r written nowhere else), when it is
 * in bb before index lim: its index, else UINT32_MAX. */
static uint32_t topx_def(const struct ir_block *bb, uint32_t lim, const uint32_t *ndef, uint32_t nr,
			 uint32_t nparams, uint32_t r)
{
	if (r >= nr || r < nparams || ndef[r] != 1)
		return UINT32_MAX;
	for (uint32_t q = 0; q < lim && q < bb->n; q++)
		if (bb->ins[q].dst == r)
			return q;
	return UINT32_MAX;
}

/* Does the write of T at bb->ins[i] have the form above? *upd is the index
 * of L's update (i itself when K = 0). */
static int topx_match(const struct ir_func *f, const struct ir_block *bb, uint32_t i, const uint32_t *ndef,
		      struct topx *t, uint32_t *upd)
{
	uint32_t nr = f->nregs, np = f->nparams;
	const struct ir_insn *w = &bb->ins[i], *v = w;
	if (w->op == IR_COPY && w->n == 1 && w->a[0].kind == IRO_REG) {
		uint32_t d = topx_def(bb, i, ndef, nr, np, w->a[0].reg);
		if (d == UINT32_MAX)
			return 0;
		v = &bb->ins[d];
	}
	const struct ir_insn *sub = v;
	struct ir_opnd k = {IRO_IMM, 0, 0};
	if (v->op == IR_ADD && v->n == 2 && v->a[0].kind == IRO_REG) {
		uint32_t d = topx_def(bb, i, ndef, nr, np, v->a[0].reg);
		if (d == UINT32_MAX)
			return 0;
		sub = &bb->ins[d];
		k = v->a[1];
	}
	if (sub->op != IR_SUB || sub->n != 2 || sub->a[0].kind != IRO_REG || sub->a[1].kind != IRO_REG ||
	    sub->dst >= nr)
		return 0;
	uint32_t dc = topx_def(bb, i, ndef, nr, np, sub->a[0].reg);
	if (dc == UINT32_MAX || bb->ins[dc].op != IR_CAST || bb->ins[dc].a[0].kind != IRO_REG)
		return 0;
	uint32_t de = topx_def(bb, dc, ndef, nr, np, bb->ins[dc].a[0].reg);
	const struct ir_insn *e = de == UINT32_MAX ? NULL : &bb->ins[de];
	if (!e || e->op != IR_ELEM || e->n != 2 || e->a[0].kind != IRO_REG || e->a[1].kind != IRO_REG ||
	    e->a[0].reg >= nr || e->a[1].reg >= nr)
		return 0;
	struct type *xt = f->regs[e->a[0].reg].ty;
	struct type *et = xt && xt->kind == TY_REF && xt->a && xt->a->kind == TY_ARRAY ? xt->a->a : NULL;
	struct type *ut = f->regs[sub->dst].ty;
	if (!et || is_seq(xt->a) || type_layout(et) != 0 || !et->size ||
	    (et->align > 1 && et->size % et->align) || !ut || ut->kind != TY_INT ||
	    ut != f->regs[bb->ins[dc].dst].ty || (w != v && f->regs[w->dst].ty != ut) ||
	    (v != sub && f->regs[v->dst].ty != ut))
		return 0;
	t->x = e->a[0].reg;
	t->l = e->a[1].reg;
	t->r = sub->a[1].reg;
	t->ety = f->regs[e->dst].ty;
	t->uty = ut;
	/* the index the same from the element's address to T's write */
	for (uint32_t q = de + 1; q <= i; q++)
		if (bb->ins[q].dst == t->l)
			return 0;
	if (k.kind == IRO_IMM && k.imm == 0) {
		*upd = i;
		return 1;
	}
	/* the first write of L after T's: L = L + n, or a copy of one */
	uint32_t j = i + 1;
	while (j < bb->n && bb->ins[j].dst != t->l)
		j++;
	if (j >= bb->n)
		return 0;
	const struct ir_insn *u = &bb->ins[j];
	if (u->op == IR_COPY && u->n == 1 && u->a[0].kind == IRO_REG) {
		uint32_t d = topx_def(bb, j, ndef, nr, np, u->a[0].reg);
		if (d == UINT32_MAX || d < de)
			return 0;
		u = &bb->ins[d];
	}
	if (u->op != IR_ADD || u->n != 2 || u->a[0].kind != IRO_REG || u->a[0].reg != t->l ||
	    f->regs[u->dst].ty != f->regs[t->l].ty)
		return 0;
	struct ir_opnd n = u->a[1];
	uint64_t sz = et->size;
	int ok = 0;
	if (k.kind == IRO_IMM && n.kind == IRO_IMM) {
		ok = (uint64_t)k.imm == (uint64_t)n.imm * sz;
	} else if (k.kind == IRO_REG && n.kind == IRO_REG && k.reg == n.reg) {
		ok = sz == 1;
	} else if (k.kind == IRO_REG && n.kind == IRO_REG) {
		uint32_t d = topx_def(bb, i, ndef, nr, np, k.reg);
		const struct ir_insn *m = d == UINT32_MAX ? NULL : &bb->ins[d];
		ok = m && m->n == 2 && m->a[0].kind == IRO_REG && m->a[0].reg == n.reg && m->a[1].kind == IRO_IMM &&
		     ((m->op == IR_MUL && (uint64_t)m->a[1].imm == sz) ||
		      (m->op == IR_SHL && m->a[1].imm >= 0 && m->a[1].imm < 63 &&
		       (UINT64_C(1) << m->a[1].imm) == sz));
	}
	/* n the same where K was computed as where L is updated */
	for (uint32_t q = de; ok && n.kind == IRO_REG && q < j; q++)
		ok = bb->ins[q].dst != n.reg;
	*upd = j;
	return ok;
}

/* What T holds at a point of the loop: as at the loop's entry, f(L) =
 * cast(elem X, L) - R, or something else. */
enum { TX_NONE, TX_PRE, TX_AT, TX_OTHER };

static uint8_t topx_join(uint8_t a, uint8_t b)
{
	return a == TX_NONE ? b : b == TX_NONE ? a : a == b ? a : TX_OTHER;
}

/* f(L) into a new register before bb->ins[at] (into T when T is not
 * IR_NONE); returns that register. */
static uint32_t topx_emit(struct ir_program *ir, struct ir_func *f, uint32_t b, uint32_t at,
			  const struct topx *t, uint32_t T, span sp)
{
	uint32_t e = ir_reg_new(ir, f, t->ety, NULL), c = ir_reg_new(ir, f, t->uty, NULL);
	uint32_t s = T != IR_NONE ? T : ir_reg_new(ir, f, t->uty, NULL);
	struct ir_opnd o[5] = {{IRO_REG, t->x, 0}, {IRO_REG, t->l, 0}, {IRO_REG, e, 0}, {IRO_REG, c, 0},
			       {IRO_REG, t->r, 0}};
	struct ir_insn ni = {0};
	ni.sret = IR_NONE;
	ni.sp = sp;
	ni.op = IR_ELEM, ni.dst = e, ni.a = o, ni.n = 2;
	block_insert_at(ir, &f->blocks[b], at, &ni);
	ni.op = IR_CAST, ni.dst = c, ni.a = o + 2, ni.n = 1;
	block_insert_at(ir, &f->blocks[b], at + 1, &ni);
	ni.op = IR_SUB, ni.dst = s, ni.a = o + 3, ni.n = 2;
	block_insert_at(ir, &f->blocks[b], at + 2, &ni);
	return s;
}

/* Block b of the loop for register T, from state st at its start: the
 * state at its end, or TX_NONE when T is read or written in a way the
 * pass does not follow (a read but by a store of it, a read where it is
 * neither T's entry value nor f(L), a write of another form, another
 * array, length or base). With rw, each store of T where it is f(L)
 * stores f(L) computed there, and each write of T goes. */
static uint8_t topx_block(struct ir_program *ir, struct ir_func *f, uint32_t b, uint32_t T, uint8_t st,
			  const uint32_t *ndef, const struct topx *want, int rw)
{
	struct ir_block *bb = &f->blocks[b];
	uint32_t win = UINT32_MAX;   /* the update that ends a write's window */
	for (uint32_t i = 0; i < bb->n; i++) {
		struct ir_insn *in = &bb->ins[i];
		int reads = in->sret == T;
		for (uint32_t o = 0; o < in->n; o++)
			reads |= in->a[o].kind == IRO_REG && in->a[o].reg == T;
		if (reads) {
			if (in->op != IR_STORE || in->n != 2 || in->a[0].kind != IRO_REG || in->a[0].reg == T ||
			    win != UINT32_MAX || st == TX_OTHER)
				return TX_NONE;
			if (rw && st == TX_AT) {
				uint32_t s = topx_emit(ir, f, b, i, want, IR_NONE, in->sp);
				i += 3;
				bb->ins[i].a[1].reg = s;
			}
		}
		in = &bb->ins[i];
		if (in->dst == T) {
			struct topx t;
			uint32_t upd;
			if (win != UINT32_MAX || !topx_match(f, bb, i, ndef, &t, &upd) || t.x != want->x ||
			    t.l != want->l || t.r != want->r)
				return TX_NONE;
			if (upd == i)
				st = TX_AT;
			else
				win = upd;
			if (rw) {
				memmove(&bb->ins[i], &bb->ins[i + 1], (bb->n - 1 - i) * sizeof *bb->ins);
				bb->n--;
				if (win != UINT32_MAX)
					win--;
				i--;
			}
		} else if (in->dst == want->l) {
			if (i == win)
				st = TX_AT, win = UINT32_MAX;
			else if (st != TX_PRE)
				st = TX_OTHER;   /* L moved, T did not */
		}
	}
	return win == UINT32_MAX ? st : TX_NONE;
}

/* A register T that a loop writes only as the offset of an array's
 * element at its length, `T = cast(elem X, L) - R + n × size` before `L =
 * L + n` (a push's or an extend's new data-stack top, which pass_promote
 * carries in a register to store once on the way out), and reads only to
 * store it: after each such pair T = f(L) = cast(elem X, L) - R, so the
 * loop need not compute it. T's writes in the loop go; a store of T is of
 * f(L) computed there where on every path from the loop's entry such a
 * write came after the last write of L, of T as it is where no path from
 * the entry wrote T; an edge out of the loop after which T is read gets T
 * = f(L) where it holds so, nothing where no path wrote T; anything else
 * leaves T alone. X and R are written before the loop and not in it. The
 * innermost loops first, one at a time; the blocks it puts on edges are
 * recorded in esrc/eblk for the caller to place after their sources.
 * Returns how many it put there, or 1 for a change without one. */
static uint32_t pass_topexit(struct ir_program *ir, struct ir_func *f, uint32_t *esrc, uint32_t *eblk,
			     uint32_t *nedge)
{
	*nedge = 0;
	if ((ir->p && ir->p->check_roots) || f->nblocks < 2 || !f->nregs)
		return 0;
	uint32_t changes = 0;
	arena tmp = {0};
	uint8_t *done = arena_alloc(&tmp, IR_MAX_BLOCKS);
	memset(done, 0, IR_MAX_BLOCKS);
	for (uint32_t round = 0; round < TOPX_ROUNDS; round++) {
		arena lt = {0};
		struct cfg_info c;
		cfg_build(&lt, f, &c);
		uint32_t nb = f->nblocks, nr = f->nregs;
		/* the innermost loop not yet looked at */
		uint32_t li = IR_NONE, best = UINT32_MAX;
		for (uint32_t l = 0; l < c.nloops; l++) {
			if (done[c.loop_hdrs[l]])
				continue;
			uint32_t sz = 0;
			for (uint32_t w = 0; w < c.bw; w++)
				sz += (uint32_t)__builtin_popcountll(c.loop_body[(size_t)l * c.bw + w]);
			if (sz < best)
				best = sz, li = l;
		}
		if (li == IR_NONE) {
			arena_free(&lt);
			break;
		}
		uint32_t h = c.loop_hdrs[li];
		done[h] = 1;   /* unless a register changes below: the loop again then */
		const uint64_t *body = c.loop_body + (size_t)li * c.bw;
		uint32_t *ndef = arena_alloc(&lt, nr * sizeof *ndef), *dblk = arena_alloc(&lt, nr * sizeof *dblk);
		uint8_t *inloop = arena_alloc(&lt, nr);
		memset(ndef, 0, nr * sizeof *ndef);
		memset(inloop, 0, nr);
		for (uint32_t b = 0; b < nb; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				uint32_t d = f->blocks[b].ins[i].dst;
				if (d != IR_NONE && d < nr) {
					ndef[d]++, dblk[d] = b;
					if (bs_get(body, b))
						inloop[d] = 1;
				}
			}
		/* the registers the loop writes in the form (the first such write's
		 * array, length and base) */
		uint32_t cand[TOPX_CANDS], ncand = 0;
		struct topx cw[TOPX_CANDS];
		for (uint32_t b = 0; b < nb && ncand < TOPX_CANDS; b++) {
			if (!bs_get(body, b))
				continue;
			for (uint32_t i = 0; i < f->blocks[b].n && ncand < TOPX_CANDS; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if ((in->op != IR_COPY && in->op != IR_ADD && in->op != IR_SUB) || in->dst == IR_NONE ||
				    in->dst >= nr || in->dst < f->nparams || ndef[in->dst] < 2)
					continue;
				uint32_t upd, k = 0;
				while (k < ncand && cand[k] != in->dst)
					k++;
				if (k == ncand && topx_match(f, &f->blocks[b], i, ndef, &cw[ncand], &upd))
					cand[ncand++] = in->dst;
			}
		}
		uint8_t *st = arena_alloc(&lt, nb), *out = arena_alloc(&lt, nb), *live = arena_alloc(&lt, nb);
		for (uint32_t ci = 0; ci < ncand; ci++) {
			uint32_t T = cand[ci];
			const struct topx *want = &cw[ci];
			/* X and R written before the loop and not in it */
			int bad = 0;
			uint32_t xr[2] = {want->x, want->r};
			for (int k = 0; k < 2 && !bad; k++) {
				uint32_t r = xr[k];
				if (r < f->nparams)
					bad = ndef[r] != 0;
				else
					bad = ndef[r] != 1 || inloop[r] || !dom_dominates(&c, dblk[r], h);
			}
			if (bad || want->l == T || want->x == T || want->r == T)
				continue;
			memset(st, TX_NONE, nb);
			memset(out, TX_NONE, nb);
			int changed = 1;
			for (uint32_t it = 0; changed && !bad && it < 64; it++) {
				changed = 0;
				for (uint32_t k = 0; k < c.nreach && !bad; k++) {
					uint32_t b = c.rpo[k];
					if (!bs_get(body, b))
						continue;
					uint8_t in = TX_NONE;
					for (uint32_t q = c.pred_off[b]; q < c.pred_off[b + 1]; q++) {
						uint32_t p = c.preds[q];
						in = topx_join(in, bs_get(body, p) ? out[p] : TX_PRE);
					}
					if (in == TX_NONE)
						continue;
					st[b] = in;
					uint8_t o = topx_block(ir, f, b, T, in, ndef, want, 0);
					if (o == TX_NONE)
						bad = 1;
					else if (o != out[b])
						out[b] = o, changed = 1;
				}
			}
			if (bad || changed)
				continue;
			/* where T is read after an edge out of the loop */
			memset(live, 0, nb);
			for (int again = 1; again;) {
				again = 0;
				for (uint32_t b = nb; b-- > 0;) {
					const struct ir_block *bb = &f->blocks[b];
					const struct ir_insn *tm = bb->n ? &bb->ins[bb->n - 1] : NULL;
					uint8_t l = 0;
					for (uint32_t k = 0; tm && k < tm->nsucc; k++)
						l |= tm->succ[k] < nb && live[tm->succ[k]];
					for (uint32_t i = bb->n; i-- > 0;) {
						const struct ir_insn *in = &bb->ins[i];
						if (in->dst == T)
							l = 0;
						for (uint32_t o = 0; o < in->n; o++)
							l |= in->a[o].kind == IRO_REG && in->a[o].reg == T;
						l |= in->sret == T;
					}
					if (l != live[b])
						live[b] = l, again = 1;
				}
			}
			uint32_t need = 0, writes = 0;
			for (uint32_t b = 0; b < nb && !bad; b++) {
				if (!bs_get(body, b) || out[b] == TX_NONE)
					continue;
				for (uint32_t i = 0; i < f->blocks[b].n; i++)
					writes += f->blocks[b].ins[i].dst == T;
				const struct ir_insn *tm = &f->blocks[b].ins[f->blocks[b].n - 1];
				for (uint32_t k = 0; k < tm->nsucc; k++) {
					uint32_t s = tm->succ[k];
					if (s >= nb || bs_get(body, s) || !live[s] || out[b] == TX_PRE)
						continue;
					bad |= out[b] != TX_AT;
					need++;
				}
			}
			if (bad || !writes || *nedge + need > TOPX_MAX_EDGES || f->nblocks + need >= IR_MAX_BLOCKS ||
			    f->nregs + 3 * (need + 64) >= IR_MAX_REGS)
				continue;
			/* the loop's writes of T go, its stores of T where it is f(L)
			 * store f(L) */
			for (uint32_t b = 0; b < nb; b++)
				if (bs_get(body, b) && st[b] != TX_NONE)
					topx_block(ir, f, b, T, st[b], ndef, want, 1);
			/* T = f(L) at the start of an exit whose every predecessor is
			 * an edge where it holds, else on a block of its own */
			uint8_t *seen = arena_alloc(&lt, nb);
			memset(seen, 0, nb);
			for (uint32_t b = 0; b < nb; b++) {
				if (!bs_get(body, b) || out[b] != TX_AT)
					continue;
				for (uint32_t k = 0; k < f->blocks[b].ins[f->blocks[b].n - 1].nsucc; k++) {
					uint32_t s = f->blocks[b].ins[f->blocks[b].n - 1].succ[k];
					if (s >= nb || bs_get(body, s) || !live[s])
						continue;
					int all = 1;
					for (uint32_t q = c.pred_off[s]; q < c.pred_off[s + 1] && all; q++)
						all = bs_get(body, c.preds[q]) && out[c.preds[q]] == TX_AT;
					uint32_t at = s;
					if (!all) {
						at = ir_block_new(ir, f);
						struct ir_insn br = {0};
						br.op = IR_BR;
						br.dst = IR_NONE;
						br.sret = IR_NONE;
						br.succ = &s;
						br.nsucc = 1;
						ir_append(ir, f, at, &br);
						f->blocks[b].ins[f->blocks[b].n - 1].succ[k] = at;
						esrc[*nedge] = b, eblk[(*nedge)++] = at;
					} else if (seen[s]) {
						continue;
					}
					seen[s] = 1;
					topx_emit(ir, f, at, 0, want, T, f->blocks[b].ins[f->blocks[b].n - 1].sp);
				}
			}
			changes++;
			done[h] = 0;
			break;   /* the loop's blocks changed: the next round builds the CFG again */
		}
		arena_free(&lt);
	}
	arena_free(&tmp);
	return changes;
}

/* The blocks pass_topexit put on edges, each right after the block the
 * edge leaves (the layout before it is kept). */
static void topx_place(struct ir_func *f, const uint32_t *esrc, const uint32_t *eblk, uint32_t n)
{
	if (!n)
		return;
	uint32_t nb = f->nblocks;
	arena tmp = {0};
	uint32_t *order = arena_alloc(&tmp, nb * sizeof *order), *pos = arena_alloc(&tmp, nb * sizeof *pos);
	uint8_t *is_e = arena_alloc(&tmp, nb);
	memset(is_e, 0, nb);
	for (uint32_t k = 0; k < n; k++)
		is_e[eblk[k]] = 1;
	uint32_t no = 0;
	for (uint32_t b = 0; b < nb; b++)
		if (!is_e[b])
			order[no++] = b;
	for (uint32_t k = 0; k < n; k++) {
		uint32_t at = 0;
		while (at < no && order[at] != esrc[k])
			at++;
		at = at < no ? at + 1 : no;
		memmove(&order[at + 1], &order[at], (no - at) * sizeof *order);
		order[at] = eblk[k];
		no++;
	}
	struct ir_block *nbk = arena_alloc(&tmp, nb * sizeof *nbk);
	for (uint32_t i = 0; i < nb; i++) {
		pos[order[i]] = i;
		nbk[i] = f->blocks[order[i]];
	}
	memcpy(f->blocks, nbk, nb * sizeof *nbk);
	for (uint32_t b = 0; b < nb; b++) {
		struct ir_block *bb = &f->blocks[b];
		struct ir_insn *tm = bb->n ? &bb->ins[bb->n - 1] : NULL;
		for (uint32_t k = 0; tm && k < tm->nsucc; k++)
			if (tm->succ[k] < nb)
				tm->succ[k] = pos[tm->succ[k]];
	}
	arena_free(&tmp);
}

/* A checked s.len() - i >= width proves both checks of a vector
 * load/store at i: width <= len and i <= len - width. This runs before
 * loop-invariant motion separates the length from the subtraction.
 * Only frozen slices have a length unchanged by calls or stores. */
struct guard_preds {
	uint32_t n, from[2];
};

static int reg_is(const struct ir_opnd *o, uint32_t r)
{
	return o->kind == IRO_REG && o->reg == r;
}

/* A single-block loop starting at zero and advancing by at most width
 * preserves i <= len on its back edge. Its guard cannot underflow. */
static int slice_induction(const struct ir_func *f, uint32_t head, uint32_t body,
			   const struct guard_preds *p, uint32_t s, uint32_t i, int64_t width)
{
	const struct ir_block *bb = &f->blocks[body];
	if (!head || p->n != 2 || f->blocks[head].n != 5 || bb->n < 2)
		return 0;
	const struct ir_insn *br = &bb->ins[bb->n - 1];
	if (br->op != IR_BR || br->succ[0] != head)
		return 0;
	const struct ir_insn *step = br - 1;
	uint32_t dst = i;
	if (step->op == IR_COPY && step->dst == i && step->a[0].kind == IRO_REG && bb->n >= 3) {
		dst = step->a[0].reg;
		step--;
	}
	if (step->op != IR_ADD || step->dst != dst || !reg_is(&step->a[0], i) ||
	    step->a[1].kind != IRO_IMM || step->a[1].imm < 0 || step->a[1].imm > width)
		return 0;
	for (const struct ir_insn *in = bb->ins; in != step; in++)
		if (in->dst == i || in->dst == s)
			return 0;
	uint32_t entry = p->from[0] == body ? p->from[1] : p->from[0];
	const struct ir_block *init = &f->blocks[entry];
	for (uint32_t j = init->n; j-- > 0;) {
		const struct ir_insn *in = &init->ins[j];
		if (in->dst == i)
			return in->op == IR_COPY && in->a[0].kind == IRO_IMM && in->a[0].imm == 0;
	}
	return 0;
}

static int within_width(const struct ir_opnd *a, int64_t w)
{
	return a->kind == IRO_IMM && a->imm >= 0 && a->imm <= w;
}

/* This edge proves i + w <= s.len() without wrapping. Track registers
 * holding len and len - k for 0 <= k <= w. The earlier range pass may
 * have proved just one of the two checks of a vector access. */
static void slice_checks(struct ir_func *f, uint32_t b, uint32_t s, uint32_t i, int64_t w)
{
	struct ir_block *body = &f->blocks[b];
	uint32_t n = 0, l = IR_NONE, limit = IR_NONE;
	for (uint32_t j = 0; j < body->n; j++) {
		const struct ir_insn *a = &body->ins[j];
		if (a->dst == s || a->dst == i) {
			memmove(&body->ins[n], a, (body->n - j) * sizeof *a);
			n += body->n - j;
			break;
		}
		if (a->op == IR_CHECK_LE && ((reg_is(&a->a[1], l) && within_width(&a->a[0], w)) ||
					   (reg_is(&a->a[1], limit) && reg_is(&a->a[0], i))))
			continue;
		if (a->op == IR_CHECK_ADD && a->ty == t_usize && reg_is(&a->a[0], i) && within_width(&a->a[1], w))
			continue;
		if (a->op == IR_CHECK_SUB && a->ty == t_usize && reg_is(&a->a[0], l) &&
		    (reg_is(&a->a[1], i) || within_width(&a->a[1], w)))
			continue;
		if (a->op == IR_SUB && reg_is(&a->a[0], l) && within_width(&a->a[1], w) && f->regs[a->dst].ty == t_usize)
			limit = a->dst;
		else if (a->dst == limit)
			limit = IR_NONE;
		if (a->op == IR_LEN && reg_is(&a->a[0], s))
			l = a->dst;
		else if (a->dst == l)
			l = IR_NONE;
		body->ins[n++] = *a;
	}
	body->n = n;
}

static void pass_slice_guards(struct ir_func *f)
{
	arena tmp = {0};
	struct guard_preds *pred = NULL;
	for (uint32_t h = 0; h < f->nblocks; h++) {
		struct ir_block *head = &f->blocks[h];
		if (head->n < 5)
			continue;
		struct ir_insn *br = &head->ins[head->n - 1];
		struct ir_insn *cmp = br - 1, *sub = br - 2, *check = br - 3, *len = br - 4;
		if (br->op != IR_CBR || cmp->op != IR_GE || !reg_is(&br->a[0], cmp->dst) ||
		    cmp->a[1].kind != IRO_IMM || cmp->a[1].imm <= 0 || cmp->a[1].imm > UINT32_MAX ||
		    !reg_is(&cmp->a[0], sub->dst) ||
		    sub->op != IR_SUB || check->op != IR_CHECK_SUB || check->ty != t_usize ||
		    len->op != IR_LEN || len->a[0].kind != IRO_REG || !reg_is(&sub->a[0], len->dst) ||
		    sub->a[1].kind != IRO_REG)
			continue;
		uint32_t s = len->a[0].reg, i = sub->a[1].reg, b = br->succ[0];
		const struct type *t = f->regs[s].ty;
		if (!t || t->kind != TY_REF || !t->a || t->a->kind != TY_ARRAY || t->a->sub != ARR_FROZEN ||
		    !reg_is(&check->a[0], len->dst) || !reg_is(&check->a[1], i) ||
		    f->regs[i].ty != t_usize || f->regs[sub->dst].ty != t_usize ||
		    i == len->dst || i == sub->dst || i == cmp->dst || !b || b == h)
			continue;
		if (!pred) {
			pred = arena_alloc(&tmp, f->nblocks * sizeof *pred);
			for (uint32_t a = 0; a < f->nblocks; a++) {
				const struct ir_block *bb = &f->blocks[a];
				if (!bb->n)
					continue;
				const struct ir_insn *tm = &bb->ins[bb->n - 1];
				for (uint32_t j = 0; j < tm->nsucc; j++) {
					struct guard_preds *p = &pred[tm->succ[j]];
					if (p->n < 2)
						p->from[p->n] = a;
					p->n++;
				}
			}
		}
		if (pred[b].n != 1)
			continue;
		int64_t w = cmp->a[1].imm;
		slice_checks(f, b, s, i, w);
		/* Even the false edge proves i <= len, but no positive width. */
		uint32_t exit = br->succ[1];
		if (exit && exit != h && pred[exit].n == 1)
			slice_checks(f, exit, s, i, 0);
		if (slice_induction(f, h, b, &pred[h], s, i, w)) {
			memmove(check, sub, 3 * sizeof *check);
			head->n--;
		}
	}
	arena_free(&tmp);
}

/* Share the host passes that simplify the lowered code. Keep the
 * original loop layout and avoid unrolling, versioning and tail
 * duplication. CSE exposes repeated checks, then range analysis can
 * use the inlined callers' bounds. Only proven checks disappear. */
void opt_size_run(struct ir_program *ir)
{
	if (!ir)
		return;
	opt_mark_nolenw(ir);
	int avr = ir->p && !ir->p->host_mf && (!ir->p->family || strcmp(ir->p->family, "avr") == 0);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (!f || !(f->flags & IRF_LOWERED) || (f->flags & IRF_EXTERN) || !f->nblocks)
			continue;
		pass_slice_guards(f);
		pass_thread(ir, f);
		pass_avail(ir, f);
		pass_copyprop(f);
		pass_memfwd(ir, f);
		pass_copyprop(f);
		if (pass_known(ir, f))
			pass_copyprop(f);
		if (pass_eqknown(ir, f))
			pass_copyprop(f);
		pass_dce(f);
		pass_cse(f, avr);
		pass_checkdom(f);
		opt_checks_again(ir, f);
		pass_dce(f);
	}
}

/* Pre-vectorization cleanup: runs before pass_vectorize on speed hosts so
 * loops that need LICM, memfwd, promote, niche, copyprop, or opt_checks_again
 * to become countable and clean can be vectorized, without rotating or
 * unrolling loops. */
void opt_pre_vectorize(struct ir_program *ir)
{
	if (!ir)
		return;
	opt_mark_nolenw(ir);
	pass_niche_params(ir);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (!f || !(f->flags & IRF_LOWERED) || (f->flags & IRF_EXTERN) || !f->nblocks)
			continue;
		pass_slice_guards(f);
		uint32_t niche = pass_niche(ir, f);
		pass_thread(ir, f);
		pass_copyprop(f);
		pass_avail(ir, f);
		pass_copyprop(f);
		if (niche) {
			pass_dce(f);
			if (pass_niche_thread(ir, f))
				pass_copyprop(f);
		}
		if (pass_known(ir, f))
			pass_copyprop(f);
		pass_licm(ir, f);
		pass_memfwd(ir, f);
		pass_copyfwd(ir, f);
		uint32_t promoted = 0;
		for (int round = 0; round < 8 && pass_promote(ir, f); round++)
			pass_copyprop(f), promoted++;
		if (promoted) {
			pass_memfwd(ir, f);
			pass_copyprop(f);
		}
		pass_copyprop(f);
		if (pass_eqknown(ir, f))
			pass_copyprop(f);
		pass_dce(f);
		pass_cse(f, 0);
		pass_checkdom(f);
		opt_checks_again(ir, f);
		pass_dce(f);
	}
}

void opt_speed_run(struct ir_program *ir)
{
	if (!ir)
		return;
	opt_mark_nolenw(ir);
	pass_niche_params(ir);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (!f || !(f->flags & IRF_LOWERED) || (f->flags & IRF_EXTERN) || !f->nblocks)
			continue;
		pass_slice_guards(f);
		pass_unroll(ir, f);
		uint32_t niche = pass_niche(ir, f);
		pass_thread(ir, f);
		pass_copyprop(f);
		pass_avail(ir, f);
		pass_copyprop(f);
		pass_avail(ir, f);   /* what the copies made the same (a base case's test of n - 1 again) */
		pass_copyprop(f);
		if (niche) {   /* the tests it left where paths meet, once copies are propagated */
			pass_dce(f);
			if (pass_niche_thread(ir, f))
				pass_copyprop(f);
		}
		if (pass_taildup(ir, f)) {   /* after avail: what a copy recomputes is a copy already */
			pass_eqknown(ir, f);
			pass_copyprop(f);
			pass_dce(f);
		}
		if (pass_known(ir, f))
			pass_copyprop(f);
		pass_licm(ir, f);
		pass_memfwd(ir, f);
		pass_copyfwd(ir, f);
		uint32_t promoted = 0;
		for (int round = 0; round < 8 && pass_promote(ir, f); round++)
			pass_copyprop(f), promoted++;
		if (pass_coalesce(f)) {
			pass_memfwd(ir, f);
			pass_avail(ir, f);
			pass_copyprop(f);
			pass_known(ir, f);
		} else if (promoted) {   /* a top or length stored at an exit that the next push stores again */
			pass_memfwd(ir, f);
			pass_copyprop(f);
		}
		pass_copyprop(f);
		if (pass_eqknown(ir, f))   /* the tags the walk read again are one now */
			pass_copyprop(f);
		pass_lenreg(ir, f);   /* after coalescing: a len's register stays written once */
		if (pass_fold_sums(ir, f))
			pass_copyprop(f);
		if (pass_linear(f))
			pass_copyprop(f);
		pass_dce(f);
		pass_cse(f, 0);
		pass_checkdom(f);
		pass_selfcmp(ir, f);
		pass_divrem(ir, f);
		opt_checks_again(ir, f);
		if (pass_version(ir, f))
			pass_cse(f, 0), pass_dce(f);
		if (pass_slicebase(ir, f))
			pass_avail(ir, f), pass_copyprop(f), pass_licm(ir, f);
		if (pass_widen(ir, f))
			pass_dce(f);
		pass_switch(ir, f);
		pass_pow2(f);
		pass_layout(f);
		pass_rotate(ir, f);
		{   /* after rotation: a loop's way out is after an iteration */
			uint32_t esrc[TOPX_MAX_EDGES], eblk[TOPX_MAX_EDGES], ne;
			if (pass_topexit(ir, f, esrc, eblk, &ne)) {
				topx_place(f, esrc, eblk, ne);
				pass_dce(f);
			}
		}
		pass_schedule(f);
		pass_sink(f);
	}
}
