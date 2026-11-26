/* Linear-scan register allocator for the AArch64 backend (mirrors rv32_ra.c).
 *
 * Separate register pools for GPR and FP/SIMD:
 *   - GPR caller-saved: x0..x14 (plus x18 on non-Darwin; NEVER x18 on Darwin)
 *   - GPR callee-saved: x19..x28
 *   - GPR reserved scratch: x15 (SCR2), x16 (SCR0), x17 (SCR1)
 *   - FP/V caller-saved: v0..v7, v16..v28
 *   - FP/V callee-saved: v8..v15 (d8..d15 low 64 bits saved in prologue)
 *   - FP/V reserved scratch: v30 (FSCR0), v31 (FSCR1), v29 (FSCR2, NEON)
 *
 * Intervals that cross any call/helper site are restricted to callee-saved
 * registers (or spilled). 16-byte fat references (A64C_PAIR) hold two GPRs
 * or spill to a 16-byte stack slot. */

#include "a64_impl.h"
#include "arena.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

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

static int insn_clobbers_caller_saved(const struct a64_ctx *C, const struct ir_insn *in)
{
	switch (in->op) {
	case IR_CALL:
		return 1;
	case IR_MEMCPY:
		if (C->check_roots && in->a[0].kind == IRO_REG)
			return 1;   /* __mote_root_check (docs/host.md §13.3) */
		if (in->ty && type_layout(in->ty) == 0 && in->ty->size > 32)
			return 1;
		return 0;
	case IR_FILL:
		if (C->check_roots && in->a[0].kind == IRO_REG)
			return 1;
		/* As gen_insn's IR_FILL: __mote_memset for more than 64 bytes,
		 * __mote_memcpy per element for an element that is not a 1, 2,
		 * 4 or 8-byte scalar; inline stores otherwise. */
		if (in->ty && in->ty->kind == TY_ARRAY && in->ty->a &&
		    type_layout(in->ty->a) == 0) {
			const struct type *et = in->ty->a;
			uint32_t es = a64_align_up(et->size, et->align ? et->align : 1u);
			if (!es || !in->ty->len)
				return 0;
			if (ir_is_scalar(et) && es == 1)
				return in->ty->len > 64u;
			return !(ir_is_scalar(et) && (es == 2 || es == 4 || es == 8));
		}
		return 0;
	case IR_STORE:
		if (C->check_roots && in->space != IRS_IO && in->a[0].kind == IRO_REG)
			return 1;
		return 0;
	case IR_SET_LEN: case IR_SET_TAG:
		return C->check_roots && in->a[0].kind == IRO_REG;
	case IR_INTRINSIC:
		switch (in->aux) {
		case IRI_ATOMIC_LOAD:
		case IRI_ATOMIC_STORE:
		case IRI_ATOMIC_ADD:
		case IRI_ATOMIC_SUB:
		case IRI_ATOMIC_SWAP:
		case IRI_ATOMIC_OR:
		case IRI_ATOMIC_AND:
		case IRI_FENCE:
		case IRI_SEV:
		case IRI_WFE:
		case IRI_FITS:
		case IRI_AS_STR:
		case IRI_UNIT:
		case IRI_TEST_CASE:
		case IRI_TEST_VERDICT:
		case IRI_ROM_U16:
			return 0;
		case IRI_CLI:
		case IRI_SEI:
		case IRI_MASK:
		case IRI_UNMASK:
		case IRI_MASK_TO:
		case IRI_UNMASK_TO:
			/* with signal handlers, masking interrupts blocks them: a
			 * call of __mote_sigmask (docs/host.md §16) */
			return C->sigmask != 0;
		case IRI_SIMD:   /* NEON instructions (docs/simd.md §6) */
			return 0;
		default:
			return 1;
		}
	default:
		return 0;
	}
}

/* A helper call whose operands are read again after it returns: the store,
 * memcpy or fill behind __mote_root_check, and an aggregate fill's __mote_memcpy per
 * element. Their operands must live in callee-saved registers or the stack,
 * as a value live across a call does. */
static int insn_operands_survive_call(const struct a64_ctx *C, const struct ir_insn *in)
{
	if (in->op == IR_STORE)
		return C->check_roots && in->space != IRS_IO && in->a[0].kind == IRO_REG;
	if ((in->op == IR_MEMCPY || in->op == IR_FILL || in->op == IR_SET_LEN || in->op == IR_SET_TAG) &&
	    C->check_roots && in->a[0].kind == IRO_REG)
		return 1;
	if (in->op == IR_FILL && in->ty && in->ty->kind == TY_ARRAY && in->ty->a &&
	    type_layout(in->ty->a) == 0) {
		const struct type *et = in->ty->a;
		uint32_t es = a64_align_up(et->size, et->align ? et->align : 1u);
		return es && in->ty->len && !(ir_is_scalar(et) && (es == 1 || es == 2 || es == 4 || es == 8));
	}
	return 0;
}

static int insn_needs_lr(const struct a64_ctx *C, const struct ir_insn *in)
{
	if (insn_clobbers_caller_saved(C, in))
		return 1;
	if (in->op == IR_TRAP || (ir_op_flags(in->op) & IR_CHECK))
		return 1;
	return 0;
}

struct ra_iv {
	uint32_t reg;
	uint32_t start, end;
	uint8_t cls;
	uint8_t crosses_call;
	int8_t hint; /* preferred physical reg, or -1 */
	uint64_t weight; /* its reads and writes, 8^loop depth each: what a spill costs */
};

static int cmp_iv_start(const void *a, const void *b)
{
	const struct ra_iv *x = a, *y = b;
	if (x->start != y->start)
		return x->start < y->start ? -1 : 1;
	if (x->end != y->end)
		return x->end < y->end ? -1 : 1;
	return x->reg < y->reg ? -1 : (x->reg > y->reg ? 1 : 0);
}

static uint32_t alloc_spill(struct a64_ra *out, uint8_t cls)
{
	uint32_t sz = (cls == A64C_PAIR || cls == A64C_V128) ? 16u : 8u;
	uint32_t al = (cls == A64C_PAIR || cls == A64C_V128) ? 16u : 8u;
	uint32_t off = a64_align_up(out->spill_bytes, al);
	out->spill_bytes = off + sz;
	return off;
}

static int is_fp_cls(uint8_t cls)
{
	return cls == A64C_F32 || cls == A64C_F64 || cls == A64C_V128;
}

/* Try to pick `need` (1 or 2) free physical registers from `pool` (preferring
 * `hint` first when valid). Returns 1 on success and writes chosen regs to
 * `picked[0..need-1]`. */
static int pick_regs(uint32_t free_mask, const uint8_t *pool, uint32_t npool,
		     int8_t hint, uint32_t need, uint8_t picked[2])
{
	uint32_t got = 0;
	uint32_t used = 0;

	/* Honor coalescing hint if it is in this pool and free. */
	if (hint >= 0) {
		for (uint32_t i = 0; i < npool; i++) {
			if ((int)pool[i] == hint && ((free_mask >> hint) & 1u)) {
				picked[got++] = (uint8_t)hint;
				used |= 1u << (unsigned)hint;
				if (need == 2 && hint + 1 < 32 && ((free_mask >> (hint + 1)) & 1u)) {
					/* Prefer adjacent pair (x0,x1) for fat slices if in pool. */
					for (uint32_t j = 0; j < npool; j++) {
						if ((int)pool[j] == hint + 1) {
							picked[got++] = (uint8_t)(hint + 1);
							used |= 1u << (unsigned)(hint + 1);
							break;
						}
					}
				}
				break;
			}
		}
	}

	for (uint32_t i = 0; i < npool && got < need; i++) {
		uint8_t r = pool[i];
		if (((free_mask >> r) & 1u) && !((used >> r) & 1u)) {
			picked[got++] = r;
			used |= 1u << r;
		}
	}
	return got == need;
}

static void run_linear_scan(const struct a64_ctx *C, struct a64_ra *out,
			    struct ra_iv *ivs, uint32_t nivs, int fp_pass)
{
	if (!nivs)
		return;
	qsort(ivs, nivs, sizeof *ivs, cmp_iv_start);

	/* Physical register pools. */
	static const uint8_t gpr_caller_darwin[] = {
		0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14
	};
	static const uint8_t gpr_caller_linux[] = {
		0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 18
	};
	static const uint8_t gpr_callee[] = {
		19, 20, 21, 22, 23, 24, 25, 26, 27, 28
	};
	static const uint8_t fpr_caller[] = {   /* v29..v31: scratch (A64_FSCR0..2) */
		0, 1, 2, 3, 4, 5, 6, 7,
		16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28
	};
	static const uint8_t fpr_callee[] = {
		8, 9, 10, 11, 12, 13, 14, 15
	};

	uint8_t all_pool[32];
	uint32_t nall = 0;
	const uint8_t *callee_pool;
	uint32_t ncallee;

	if (fp_pass) {
		for (size_t i = 0; i < sizeof fpr_caller; i++)
			all_pool[nall++] = fpr_caller[i];
		for (size_t i = 0; i < sizeof fpr_callee; i++)
			all_pool[nall++] = fpr_callee[i];
		callee_pool = fpr_callee;
		ncallee = (uint32_t)(sizeof fpr_callee);
	} else {
		const uint8_t *cp = C->darwin ? gpr_caller_darwin : gpr_caller_linux;
		size_t ncp = C->darwin ? sizeof gpr_caller_darwin : sizeof gpr_caller_linux;
		for (size_t i = 0; i < ncp; i++)
			all_pool[nall++] = cp[i];
		for (size_t i = 0; i < sizeof gpr_callee; i++)
			all_pool[nall++] = gpr_callee[i];
		callee_pool = gpr_callee;
		ncallee = (uint32_t)(sizeof gpr_callee);
	}

	uint32_t free_mask = 0;
	for (uint32_t i = 0; i < nall; i++)
		free_mask |= 1u << all_pool[i];

	/* Active intervals currently occupying registers (at most 32). */
	uint32_t active[32];
	uint32_t nactive = 0;

	for (uint32_t idx = 0; idx < nivs; idx++) {
		const struct ra_iv *cur = &ivs[idx];

		/* Expire finished intervals (end <= cur->start). */
		uint32_t na = 0;
		for (uint32_t a = 0; a < nactive; a++) {
			uint32_t ai = active[a];
			if (ivs[ai].end <= cur->start) {
				const struct a64_loc *al = &out->loc[ivs[ai].reg];
				if (al->kind == A64L_REG) {
					free_mask |= 1u << al->r[0];
					if (al->cls == A64C_PAIR)
						free_mask |= 1u << al->r[1];
				}
			} else {
				active[na++] = ai;
			}
		}
		nactive = na;

		uint32_t need = (cur->cls == A64C_PAIR) ? 2u : 1u;
		const uint8_t *pool = cur->crosses_call ? callee_pool : all_pool;
		uint32_t npool = cur->crosses_call ? ncallee : nall;
		/* v8..v15 keep only their low 64 bits across a call: a vector that
		 * crosses one lives on the stack (docs/simd.md §6) */
		if (cur->crosses_call && cur->cls == A64C_V128)
			npool = 0;

		uint8_t picked[2] = {0, 0};
		if (pick_regs(free_mask, pool, npool, cur->hint, need, picked)) {
			struct a64_loc *loc = &out->loc[cur->reg];
			loc->kind = A64L_REG;
			loc->cls = cur->cls;
			loc->r[0] = picked[0];
			loc->r[1] = (need == 2) ? picked[1] : 0;
			free_mask &= ~(1u << picked[0]);
			if (need == 2)
				free_mask &= ~(1u << picked[1]);
			active[nactive++] = idx;
			continue;
		}

		/* Spill what costs least: of cur and the active intervals whose
		 * registers would make cur allocatable, the one whose reads and
		 * writes weigh least (8^loop depth each), and of equal weights
		 * the one with the farthest end (cur when none ends later). A
		 * value an inner loop does not use goes to the stack before one
		 * it does. */
		int victim_pos = -1;
		uint32_t far_end = cur->end;
		uint64_t least = cur->weight;
		for (uint32_t a = 0; a < nactive; a++) {
			uint32_t ai = active[a];
			if (ivs[ai].weight > least || (ivs[ai].weight == least && ivs[ai].end <= far_end))
				continue;
			const struct a64_loc *vl = &out->loc[ivs[ai].reg];
			if (vl->kind != A64L_REG)
				continue;
			/* Check if freeing victim makes `cur` allocatable. */
			uint32_t cand_mask = free_mask | (1u << vl->r[0]);
			if (vl->cls == A64C_PAIR)
				cand_mask |= 1u << vl->r[1];
			if (pick_regs(cand_mask, pool, npool, cur->hint, need, picked)) {
				far_end = ivs[ai].end;
				least = ivs[ai].weight;
				victim_pos = (int)a;
			}
		}

		if (victim_pos >= 0) {
			uint32_t vi = active[victim_pos];
			struct a64_loc *vl = &out->loc[ivs[vi].reg];
			free_mask |= 1u << vl->r[0];
			if (vl->cls == A64C_PAIR)
				free_mask |= 1u << vl->r[1];
			vl->kind = A64L_STACK;
			vl->off = alloc_spill(out, vl->cls);
			/* Remove victim from active list. */
			active[victim_pos] = active[nactive - 1];
			nactive--;

			/* Now allocate cur. */
			int ok = pick_regs(free_mask, pool, npool, cur->hint, need, picked);
			(void)ok;
			struct a64_loc *loc = &out->loc[cur->reg];
			loc->kind = A64L_REG;
			loc->cls = cur->cls;
			loc->r[0] = picked[0];
			loc->r[1] = (need == 2) ? picked[1] : 0;
			free_mask &= ~(1u << picked[0]);
			if (need == 2)
				free_mask &= ~(1u << picked[1]);
			active[nactive++] = idx;
		} else {
			/* Spill cur directly. */
			struct a64_loc *loc = &out->loc[cur->reg];
			loc->kind = A64L_STACK;
			loc->cls = cur->cls;
			loc->off = alloc_spill(out, cur->cls);
		}
	}

	/* Record callee-saved registers used. */
	uint32_t callee_mask = 0;
	for (uint32_t i = 0; i < ncallee; i++)
		callee_mask |= 1u << callee_pool[i];

	for (uint32_t i = 0; i < nivs; i++) {
		const struct a64_loc *loc = &out->loc[ivs[i].reg];
		if (loc->kind != A64L_REG)
			continue;
		uint32_t m = 1u << loc->r[0];
		if (loc->cls == A64C_PAIR)
			m |= 1u << loc->r[1];
		if (fp_pass)
			out->saved_fprs |= m & callee_mask;
		else
			out->saved_gprs |= m & callee_mask;
	}
}

void a64_ra_run(struct a64_ctx *C, const struct ir_func *f, const struct a64_abi *abi,
		struct a64_ra *out)
{
	memset(out, 0, sizeof *out);
	uint32_t nr = f->nregs, nb = f->nblocks;

	out->loc = arena_alloc(C->a, (nr + 1) * sizeof *out->loc);
	memset(out->loc, 0, (nr + 1) * sizeof *out->loc);
	out->pos = arena_alloc(C->a, (nb + 1) * sizeof *out->pos);

	/* Assign linear positions: position 0 is function entry (parameter defs);
	 * instructions get positions 1, 2, ... */
	uint32_t total = 1;
	for (uint32_t b = 0; b < nb; b++) {
		out->pos[b] = total;
		total += f->blocks[b].n;
	}
	out->pos[nb] = total;

	if (!nr)
		return;

	arena tmp = {0};
	uint32_t rw = bs_words(nr);
	uint64_t *use_b = arena_alloc(&tmp, (size_t)nb * rw * sizeof *use_b);
	uint64_t *def_b = arena_alloc(&tmp, (size_t)nb * rw * sizeof *def_b);
	uint64_t *live_in = arena_alloc(&tmp, (size_t)nb * rw * sizeof *live_in);
	uint64_t *live_out = arena_alloc(&tmp, (size_t)nb * rw * sizeof *live_out);
	memset(use_b, 0, (size_t)nb * rw * sizeof *use_b);
	memset(def_b, 0, (size_t)nb * rw * sizeof *def_b);
	memset(live_in, 0, (size_t)nb * rw * sizeof *live_in);
	memset(live_out, 0, (size_t)nb * rw * sizeof *live_out);

	uint32_t *call_pos = arena_alloc(&tmp, (total + 1) * sizeof *call_pos);
	uint32_t ncalls = 0;
	/* registers an insn_operands_survive_call reads: they cross its call */
	uint64_t *survive = arena_alloc(&tmp, (size_t)rw * sizeof *survive);
	memset(survive, 0, (size_t)rw * sizeof *survive);

	/* Gather per-block use/def sets and call positions. */
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		uint64_t *ub = use_b + (size_t)b * rw;
		uint64_t *db = def_b + (size_t)b * rw;
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			uint32_t p = out->pos[b] + i;
			if (insn_clobbers_caller_saved(C, in))
				call_pos[ncalls++] = p;
			if (insn_needs_lr(C, in))
				out->has_call = 1;
			/* a call's aggregate result comes back in x0 (and x1) and is
			 * stored through its destination address after the call: that
			 * address crosses the call even when nothing reads it later */
			if (in->sret != IR_NONE && in->sret < nr && insn_clobbers_caller_saved(C, in))
				bs_set(survive, in->sret);
			if (insn_operands_survive_call(C, in)) {
				for (uint32_t k = 0; k < in->n; k++) {
					if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
						bs_set(survive, in->a[k].reg);
				}
			}
			for (uint32_t k = 0; k < in->n; k++) {
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr) {
					uint32_t r = in->a[k].reg;
					if (!bs_get(db, r))
						bs_set(ub, r);
				}
			}
			if (in->sret != IR_NONE && in->sret < nr && !bs_get(db, in->sret))
				bs_set(ub, in->sret);
			if (in->dst != IR_NONE && in->dst < nr)
				bs_set(db, in->dst);
		}
	}

	/* Backward dataflow liveness to fixed point. */
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = nb; b-- > 0;) {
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

	/* Build live interval hulls [start, end] and coalescing hints. */
	uint32_t *istart = arena_alloc(&tmp, nr * sizeof *istart);
	uint32_t *iend = arena_alloc(&tmp, nr * sizeof *iend);
	int8_t *hint = arena_alloc(&tmp, nr * sizeof *hint);
	for (uint32_t r = 0; r < nr; r++) {
		istart[r] = UINT32_MAX;
		iend[r] = 0;
		hint[r] = -1;
	}

	/* Parameters are defined at position 0. */
	for (uint32_t p = 0; p < f->nparams && p < nr; p++) {
		enum a64_rclass cls = a64_reg_class(f->regs[p].ty);
		if (cls == A64C_NONE)
			continue;
		istart[p] = 0;
		iend[p] = 0;
		if (p < abi->np) {
			if (p == 0 && f->sret && abi->ret_x8)
				hint[p] = A64_X8;
			else if (abi->reg[p] >= 0 && !abi->byval[p])
				hint[p] = abi->reg[p];
		}
	}

	/* Extend intervals over every block's live-in/live-out and instructions. */
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		uint32_t bstart = out->pos[b];
		uint32_t bend = bstart + bb->n;
		const uint64_t *li = live_in + (size_t)b * rw;
		const uint64_t *lo = live_out + (size_t)b * rw;
		for (uint32_t r = 0; r < nr; r++) {
			if (bs_get(li, r)) {
				if (bstart < istart[r])
					istart[r] = bstart;
				if (bstart > iend[r])
					iend[r] = bstart;
			}
			if (bs_get(lo, r)) {
				if (bstart < istart[r])
					istart[r] = bstart;
				if (bend > iend[r])
					iend[r] = bend;
			}
		}
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			uint32_t p = bstart + i;
			for (uint32_t k = 0; k < in->n; k++) {
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr) {
					uint32_t r = in->a[k].reg;
					if (p < istart[r])
						istart[r] = p;
					if (p > iend[r])
						iend[r] = p;
				}
			}
			if (in->sret != IR_NONE && in->sret < nr) {
				uint32_t r = in->sret;
				if (p < istart[r])
					istart[r] = p;
				if (p > iend[r])
					iend[r] = p;
			}
			if (in->dst != IR_NONE && in->dst < nr) {
				uint32_t r = in->dst;
				if (p < istart[r])
					istart[r] = p;
				if (p > iend[r])
					iend[r] = p;
				if (in->op == IR_CALL && hint[r] < 0)
					hint[r] = 0; /* x0 or v0 */
			}
			if (in->op == IR_RET && in->n > 0 && in->a[0].kind == IRO_REG &&
			    in->a[0].reg < nr && hint[in->a[0].reg] < 0) {
				hint[in->a[0].reg] = 0; /* x0 or v0 */
			}
		}
	}

	/* Each block's loop depth, from the layout: a branch from block b back
	 * to h <= b puts h..b in a loop. Then each register's weight. */
	uint32_t *ldepth = arena_alloc(&tmp, (nb + 1) * sizeof *ldepth);
	uint64_t *weight = arena_alloc(&tmp, nr * sizeof *weight);
	memset(ldepth, 0, (nb + 1) * sizeof *ldepth);
	memset(weight, 0, nr * sizeof *weight);
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		if (!bb->n)
			continue;
		const struct ir_insn *t = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++)
			if (t->succ[k] <= b)
				for (uint32_t h = t->succ[k]; h <= b; h++)
					ldepth[h]++;
	}
	for (uint32_t b = 0; b < nb; b++) {
		uint64_t w = UINT64_C(1) << (3u * (ldepth[b] < 6u ? ldepth[b] : 6u));
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
					weight[in->a[k].reg] += w;
			if (in->sret != IR_NONE && in->sret < nr)
				weight[in->sret] += w;
			if (in->dst != IR_NONE && in->dst < nr)
				weight[in->dst] += w;
		}
	}

	/* Split intervals into GPR vs FP lists and detect call crossings. */
	struct ra_iv *gpr_ivs = arena_alloc(&tmp, nr * sizeof *gpr_ivs);
	struct ra_iv *fpr_ivs = arena_alloc(&tmp, nr * sizeof *fpr_ivs);
	uint32_t ngpr = 0, nfpr = 0;

	for (uint32_t r = 0; r < nr; r++) {
		enum a64_rclass cls = a64_reg_class(f->regs[r].ty);
		if (cls == A64C_NONE || istart[r] == UINT32_MAX) {
			out->loc[r].kind = A64L_NONE;
			out->loc[r].cls = (uint8_t)cls;
			continue;
		}
		/* Dead parameter never used in body: keep A64L_NONE so we don't waste a reg. */
		if (r < f->nparams && iend[r] == 0) {
			out->loc[r].kind = A64L_NONE;
			out->loc[r].cls = (uint8_t)cls;
			continue;
		}
		int crosses = bs_get(survive, r);
		for (uint32_t c = 0; c < ncalls && !crosses; c++) {
			if (istart[r] < call_pos[c] && call_pos[c] < iend[r]) {
				crosses = 1;
				break;
			}
		}
		struct ra_iv iv;
		iv.reg = r;
		iv.start = istart[r];
		iv.end = iend[r];
		iv.cls = (uint8_t)cls;
		iv.crosses_call = (uint8_t)crosses;
		iv.hint = hint[r];
		iv.weight = weight[r];
		if (is_fp_cls((uint8_t)cls))
			fpr_ivs[nfpr++] = iv;
		else
			gpr_ivs[ngpr++] = iv;
	}

	run_linear_scan(C, out, gpr_ivs, ngpr, 0);
	run_linear_scan(C, out, fpr_ivs, nfpr, 1);

	out->spill_bytes = a64_align_up(out->spill_bytes, A64_MAX_SPILL_ALIGN);
	arena_free(&tmp);
}
