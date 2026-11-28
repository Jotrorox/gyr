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
		if (in->ty && type_layout(in->ty) == 0 && in->ty->size > A64_COPY_INLINE)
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
			if (ir_is_scalar(et) && (es == 1 || es == 2 || es == 4 || es == 8) &&
			    in->a[1].kind == IRO_IMM && (uint64_t)es * in->ty->len <= A64_FILL_INLINE &&
			    a64_reg_class(et) == A64C_GPR)
				return 0;   /* stores (gen_insn's IR_FILL) */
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

/* A cast whose result is its operand's register as it is: between two
 * types of 8 bytes (integers, references, pointers), or of an unsigned
 * integer of at most 4 bytes to 8 (zero above bit 31 already: a64_sel.c's
 * gen_cast emits nothing in the same register). */
static int same_bits_cast(const struct type *ft, const struct type *tt)
{
	if (!ft || !tt || a64_is_float(ft) || a64_is_float(tt) || a64_is_endian_be(ft) ||
	    a64_is_endian_be(tt) || ft->kind == TY_BOOL || tt->kind == TY_BOOL)
		return 0;
	uint32_t fs = a64_scalar_size(ft), ts = a64_scalar_size(tt);
	if (fs == 8 && ts == 8)
		return 1;
	return ts == 8 && fs <= 4 && fs > 0 && ft->kind == TY_INT && !a64_is_signed(ft);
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
	uint32_t hsrc; /* a register it is a copy of: its register preferred (coalescing), or UINT32_MAX */
	uint64_t weight; /* its reads and writes, 8^loop depth each: what a spill costs */
	const uint32_t *seg; /* where it is live: nseg [start, end] pairs in order, within the hull */
	uint32_t nseg;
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

/* The physical registers of a pass: all of them in the order the
 * allocators try them (caller-saved first), and the callee-saved ones. */
struct ra_pools {
	uint8_t all[32];
	uint32_t nall;
	const uint8_t *callee;
	uint32_t ncallee;
};

static void ra_pools(const struct a64_ctx *C, int fp_pass, struct ra_pools *p)
{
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
	p->nall = 0;
	if (fp_pass) {
		for (size_t i = 0; i < sizeof fpr_caller; i++)
			p->all[p->nall++] = fpr_caller[i];
		for (size_t i = 0; i < sizeof fpr_callee; i++)
			p->all[p->nall++] = fpr_callee[i];
		p->callee = fpr_callee;
		p->ncallee = (uint32_t)(sizeof fpr_callee);
	} else {
		const uint8_t *cp = C->darwin ? gpr_caller_darwin : gpr_caller_linux;
		size_t ncp = C->darwin ? sizeof gpr_caller_darwin : sizeof gpr_caller_linux;
		for (size_t i = 0; i < ncp; i++)
			p->all[p->nall++] = cp[i];
		for (size_t i = 0; i < sizeof gpr_callee; i++)
			p->all[p->nall++] = gpr_callee[i];
		p->callee = gpr_callee;
		p->ncallee = (uint32_t)(sizeof gpr_callee);
	}
}

static void run_linear_scan(const struct a64_ctx *C, struct a64_ra *out,
			    struct ra_iv *ivs, uint32_t nivs, int fp_pass)
{
	if (!nivs)
		return;
	qsort(ivs, nivs, sizeof *ivs, cmp_iv_start);

	struct ra_pools P;
	ra_pools(C, fp_pass, &P);
	const uint8_t *all_pool = P.all;
	uint32_t nall = P.nall;
	const uint8_t *callee_pool = P.callee;
	uint32_t ncallee = P.ncallee;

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
		/* a copy's destination: its source's register when that is free
		 * (the source ended at the copy), so the copy is no move */
		int8_t hint = cur->hint;
		if (cur->hsrc != UINT32_MAX && need == 1) {
			const struct a64_loc *sl = &out->loc[cur->hsrc];
			if (sl->kind == A64L_REG && sl->cls == cur->cls && ((free_mask >> sl->r[0]) & 1u))
				hint = (int8_t)sl->r[0];
		}
		if (pick_regs(free_mask, pool, npool, hint, need, picked)) {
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

}

/* The callee-saved registers the pass's allocation uses, into the frame's
 * masks. */
static void record_saved(const struct a64_ctx *C, struct a64_ra *out, const struct ra_iv *ivs,
			 uint32_t nivs, int fp_pass)
{
	struct ra_pools P;
	ra_pools(C, fp_pass, &P);
	uint32_t callee_mask = 0;
	for (uint32_t i = 0; i < P.ncallee; i++)
		callee_mask |= 1u << P.callee[i];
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

static int cmp_iv_weight(const void *a, const void *b)
{
	const struct ra_iv *x = a, *y = b;
	if (x->weight != y->weight)
		return x->weight > y->weight ? -1 : 1;
	uint32_t lx = x->end - x->start, ly = y->end - y->start;
	if (lx != ly)
		return lx < ly ? -1 : 1;
	return x->reg < y->reg ? -1 : (x->reg > y->reg ? 1 : 0);
}

/* Do two hulls overlap? [start, end] as linear scan holds them: one that
 * ends where another starts (its last read, the other's write) does not;
 * a write never read still takes its register at its position. */
static int seg_overlap(uint32_t xs, uint32_t xe, uint32_t ys, uint32_t ye)
{
	xe = xe > xs ? xe : xs + 1u;
	ye = ye > ys ? ye : ys + 1u;
	return xs < ye && ys < xe;
}

static int iv_overlap(const struct ra_iv *x, const struct ra_iv *y)
{
	if (!seg_overlap(x->start, x->end, y->start, y->end))
		return 0;
	uint32_t i = 0, j = 0;
	while (i < x->nseg && j < y->nseg) {
		const uint32_t *a = &x->seg[2 * i], *b = &y->seg[2 * j];
		if (seg_overlap(a[0], a[1], b[0], b[1]))
			return 1;
		uint32_t ae = a[1] > a[0] ? a[1] : a[0] + 1u, be = b[1] > b[0] ? b[1] : b[0] + 1u;
		if (ae <= be)
			i++;
		else
			j++;
	}
	return 0;
}

/* The second allocator (docs/host.md §17), for a pass linear scan spilled
 * in: the intervals by weight, heaviest first, each into a register free
 * over its whole hull (its hint first, a copy's source's register, then
 * the pool's order), or the stack. A value an inner loop reads gets a
 * register before a long-lived one it does not. */
static void run_greedy(const struct a64_ctx *C, struct a64_ra *out, struct ra_iv *ivs,
		       uint32_t nivs, int fp_pass, arena *tmp)
{
	if (!nivs)
		return;
	qsort(ivs, nivs, sizeof *ivs, cmp_iv_weight);
	struct ra_pools P;
	ra_pools(C, fp_pass, &P);
	/* per physical register, the intervals placed in it */
	uint32_t *on = arena_alloc(tmp, (size_t)32 * nivs * sizeof *on);
	uint32_t non[32];
	memset(non, 0, sizeof non);
	for (uint32_t idx = 0; idx < nivs; idx++) {
		const struct ra_iv *cur = &ivs[idx];
		uint32_t need = cur->cls == A64C_PAIR ? 2u : 1u;
		const uint8_t *pool = cur->crosses_call ? P.callee : P.all;
		uint32_t npool = cur->crosses_call ? P.ncallee : P.nall;
		if (cur->crosses_call && cur->cls == A64C_V128)
			npool = 0;
		uint32_t free_mask = 0;
		for (uint32_t k = 0; k < npool; k++) {
			uint8_t r = pool[k];
			int ok = 1;
			for (uint32_t j = 0; j < non[r] && ok; j++)
				ok = !iv_overlap(cur, &ivs[on[(size_t)r * nivs + j]]);
			if (ok)
				free_mask |= 1u << r;
		}
		int8_t hint = cur->hint;
		if (cur->hsrc != UINT32_MAX && need == 1) {
			const struct a64_loc *sl = &out->loc[cur->hsrc];
			if (sl->kind == A64L_REG && sl->cls == cur->cls && ((free_mask >> sl->r[0]) & 1u))
				hint = (int8_t)sl->r[0];
		}
		uint8_t picked[2] = {0, 0};
		struct a64_loc *loc = &out->loc[cur->reg];
		loc->cls = cur->cls;
		if (pick_regs(free_mask, pool, npool, hint, need, picked)) {
			loc->kind = A64L_REG;
			loc->r[0] = picked[0];
			loc->r[1] = need == 2 ? picked[1] : 0;
			for (uint32_t k = 0; k < need; k++)
				on[(size_t)picked[k] * nivs + non[picked[k]]++] = idx;
		} else {
			loc->kind = A64L_STACK;
			loc->off = alloc_spill(out, cur->cls);
		}
	}
}

static uint64_t spilled_weight(const struct a64_ra *out, const struct ra_iv *ivs, uint32_t nivs)
{
	uint64_t w = 0;
	for (uint32_t i = 0; i < nivs; i++)
		if (out->loc[ivs[i].reg].kind == A64L_STACK)
			w += ivs[i].weight;
	return w;
}

/* A pass: linear scan; where it spilled, the greedy allocator too, and of
 * the two the allocation whose spilled values weigh less. */
static void run_pass(const struct a64_ctx *C, struct a64_ra *out, struct ra_iv *ivs, uint32_t nivs,
		     int fp_pass, arena *tmp)
{
	uint32_t bytes0 = out->spill_bytes;
	run_linear_scan(C, out, ivs, nivs, fp_pass);
	uint64_t ls = spilled_weight(out, ivs, nivs);
	if (ls) {
		struct a64_loc *keep = arena_alloc(tmp, (size_t)nivs * sizeof *keep);
		for (uint32_t i = 0; i < nivs; i++)
			keep[i] = out->loc[ivs[i].reg];   /* in the linear scan's order */
		uint32_t ls_bytes = out->spill_bytes;
		struct ra_iv *gv = arena_alloc(tmp, (size_t)nivs * sizeof *gv);
		memcpy(gv, ivs, (size_t)nivs * sizeof *gv);
		for (uint32_t i = 0; i < nivs; i++)
			out->loc[ivs[i].reg].kind = A64L_NONE;
		out->spill_bytes = bytes0;
		run_greedy(C, out, gv, nivs, fp_pass, tmp);
		if (spilled_weight(out, gv, nivs) >= ls) {
			for (uint32_t i = 0; i < nivs; i++)
				out->loc[ivs[i].reg] = keep[i];
			out->spill_bytes = ls_bytes;
		}
	}
	record_saved(C, out, ivs, nivs, fp_pass);
}

#define OVR_MAX_PER_LOOP 8

/* A constant operand of in that takes a register each time it runs: a
 * mul's (no immediate form), or one of a binary operation, comparison,
 * copy or stored value that takes two or more instructions to make (two
 * or more 16-bit pieces both ways). Its bits and the type they are of. */
static int loop_const(const struct ir_func *f, const struct ir_insn *in, int64_t *v, struct type **t)
{
	const struct ir_opnd *o = NULL;
	struct type *ty = NULL;
	unsigned fl = ir_op_flags(in->op);
	if ((fl & IR_BIN) || in->op == IR_COPY) {
		if (in->dst == IR_NONE || in->dst >= f->nregs)
			return 0;
		ty = f->regs[in->dst].ty;
		for (uint32_t k = 0; k < in->n && !o; k++)
			if (in->a[k].kind == IRO_IMM)
				o = &in->a[k];
	} else if (fl & IR_CMP) {
		if (in->n != 2 || in->a[0].kind != IRO_REG || in->a[1].kind != IRO_IMM || in->a[0].reg >= f->nregs)
			return 0;
		o = &in->a[1];
		ty = f->regs[in->a[0].reg].ty;
	}
	if (!o || !ty || a64_reg_class(ty) != A64C_GPR || a64_is_float(ty))
		return 0;
	if (in->op == IR_DIV || in->op == IR_REM || in->op == IR_SHL || in->op == IR_SHR)
		return 0;   /* their own forms (a64_sel.c) */
	uint64_t u = (uint64_t)o->imm;
	if (a64_scalar_size(ty) < 8)
		u &= 0xFFFFFFFFULL;
	unsigned pos = 0, neg = 0;
	for (unsigned k = 0; k < 4; k++) {
		uint16_t h = (uint16_t)(u >> (16u * k));
		pos += h != 0;
		neg += h != 0xFFFF;
	}
	if (in->op != IR_MUL && (pos < 2 || neg < 2))
		return 0;
	if (in->op == IR_MUL && (u & (u - 1u)) == 0)
		return 0;   /* a shift */
	*v = o->imm;
	*t = ty;
	return 1;
}

/* Spilled values in loops (docs/host.md §17): for a loop of the layout
 * (blocks h .. b, a branch from b back to h) without a call, entered only
 * from one block p outside it that ends in a br to h, a value spilled
 * (or rematerialised) that the loop reads and nothing in it writes goes
 * into a register free over the whole loop and p's end: loaded once at
 * p's end, read from the register inside. Innermost loops first, the
 * values the loop reads most first, at most OVR_MAX_PER_LOOP a loop. */
static void promote_in_loops(const struct a64_ctx *C, const struct ir_func *f, struct a64_ra *out,
			     const struct ra_iv *ivs, uint32_t nivs, const uint32_t *alias,
			     const uint8_t *apart, const uint32_t *call_pos, uint32_t ncalls, arena *tmp)
{
	uint32_t nb = f->nblocks, nr = f->nregs;
	out->ovr = NULL;
	out->novr = 0;
	out->ovr_head = NULL;
	if (!nb || !nr)
		return;
	/* each block's predecessors' count and, for a single one, which */
	uint32_t *npred = arena_alloc(tmp, (nb + 1) * sizeof *npred);
	uint32_t *loop_end = arena_alloc(tmp, (nb + 1) * sizeof *loop_end);
	uint32_t *depth = arena_alloc(tmp, (nb + 1) * sizeof *depth);
	memset(npred, 0, (nb + 1) * sizeof *npred);
	memset(depth, 0, (nb + 1) * sizeof *depth);
	for (uint32_t h = 0; h < nb; h++)
		loop_end[h] = UINT32_MAX;
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		if (!bb->n)
			continue;
		const struct ir_insn *t = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++) {
			uint32_t sc = t->succ[k];
			if (sc >= nb)
				continue;
			npred[sc]++;
			if (sc <= b) {
				if (loop_end[sc] == UINT32_MAX || b > loop_end[sc])
					loop_end[sc] = b;
				for (uint32_t x = sc; x <= b; x++)
					depth[x]++;
			}
		}
	}
	/* the physical registers' occupants: each allocated interval */
	uint32_t ncap = 64, cap_total = 0;
	struct ra_res { uint8_t r; uint32_t s, e; } *res = arena_alloc(tmp, ncap * sizeof *res);
	uint32_t nres = 0;
	uint32_t *score = arena_alloc(tmp, (nr + 1) * sizeof *score);
	uint8_t *written = arena_alloc(tmp, nr + 1);
	(void)cap_total;
	/* loops by their header's depth, innermost first */
	for (uint32_t dmax = 8; dmax > 0; dmax--)
		for (uint32_t h = 0; h < nb; h++) {
			uint32_t b = loop_end[h];
			if (b == UINT32_MAX || (depth[h] < 8 ? depth[h] : 8) != dmax)
				continue;
			uint32_t ls = out->pos[h], le = out->pos[b] + f->blocks[b].n;
			int bad = 0;
			for (uint32_t c = 0; c < ncalls && !bad; c++)
				if (call_pos[c] >= ls && call_pos[c] < le)
					bad = 1;
			/* entered from one block p before it, by a br to h; no other
			 * way in (a block outside branching into h .. b) */
			uint32_t p = UINT32_MAX;
			for (uint32_t x = 0; x < nb && !bad; x++) {
				if (x >= h && x <= b)
					continue;
				const struct ir_block *xb = &f->blocks[x];
				if (!xb->n)
					continue;
				const struct ir_insn *t = &xb->ins[xb->n - 1];
				for (uint32_t k = 0; k < t->nsucc && !bad; k++) {
					uint32_t sc = t->succ[k];
					if (sc < h || sc > b)
						continue;
					if (sc != h || (p != UINT32_MAX && p != x))
						bad = 1;
					else
						p = x;
				}
			}
			if (bad || p == UINT32_MAX)
				continue;
			/* the loads at p's start: free from just before it, and
			 * nothing in p writes what is loaded */
			uint32_t at = 0;   /* after p's last call */
			for (uint32_t c = 0; c < ncalls; c++)
				if (call_pos[c] >= out->pos[p] && call_pos[c] < out->pos[p] + f->blocks[p].n &&
				    call_pos[c] - out->pos[p] + 1u > at)
					at = call_pos[c] - out->pos[p] + 1u;
			uint32_t pend = out->pos[p] + at - 1u;
			/* the candidates: roots spilled, read in the loop, not written */
			memset(score, 0, (nr + 1) * sizeof *score);
			memset(written, 0, nr + 1);
			for (uint32_t x = h; x <= b + 1u; x++)
				for (uint32_t i = 0; i < f->blocks[x == b + 1u ? p : x].n; i++) {
					const struct ir_insn *in = &f->blocks[x == b + 1u ? p : x].ins[i];
					if (in->dst != IR_NONE && in->dst < nr) {
						written[in->dst] = 1;
						if (alias[in->dst] != UINT32_MAX)
							written[alias[in->dst]] = 1;
					}
					if (x == b + 1u)
						continue;   /* p: its writes only */
					for (uint32_t k = 0; k < in->n; k++)
						if (in->a[k].kind == IRO_REG && in->a[k].reg < nr) {
							uint32_t r = in->a[k].reg;
							score[alias[r] != UINT32_MAX ? alias[r] : r]++;
						}
				}
			/* the registers free over [pend, le]: no interval's segment
			 * there, no promotion's */
			uint32_t busy = 0;
			struct ra_iv fspan;
			memset(&fspan, 0, sizeof fspan);
			fspan.start = pend;
			fspan.end = le;
			uint32_t sg[2] = { pend, le };
			fspan.seg = sg;
			fspan.nseg = 1;
			for (uint32_t i = 0; i < nivs; i++) {
				const struct a64_loc *l = &out->loc[ivs[i].reg];
				if (l->kind != A64L_REG || !iv_overlap(&ivs[i], &fspan))
					continue;
				busy |= 1u << l->r[0];
				if (l->cls == A64C_PAIR)
					busy |= 1u << l->r[1];
			}
			for (uint32_t k = 0; k < nres; k++)
				if (res[k].s < le && pend < res[k].e)
					busy |= 1u << res[k].r;
			struct ra_pools P;
			ra_pools(C, 0, &P);
			for (uint32_t n = 0; n < OVR_MAX_PER_LOOP; n++) {
				uint32_t best = UINT32_MAX;
				for (uint32_t r = 0; r < nr; r++) {
					const struct a64_loc *l = &out->loc[r];
					if (!score[r] || written[r] || alias[r] != UINT32_MAX ||
					    (l->kind != A64L_STACK && l->kind != A64L_REMAT) ||
					    (l->cls != A64C_GPR && l->cls != A64C_PAIR))
						continue;
					if (best == UINT32_MAX || score[r] > score[best])
						best = r;
				}
				if (best == UINT32_MAX)
					break;
				uint32_t need = out->loc[best].cls == A64C_PAIR ? 2u : 1u;
				uint8_t got[2] = {0, 0};
				uint32_t ng = 0;
				for (uint32_t k = 0; k < P.nall && ng < need; k++)
					if (!((busy >> P.all[k]) & 1u))
						got[ng++] = P.all[k];
				score[best] = 0;
				if (ng < need)
					break;
				for (uint32_t k = 0; k < need; k++) {
					busy |= 1u << got[k];
					for (uint32_t c = 0; c < P.ncallee; c++)
						if (P.callee[c] == got[k])
							out->saved_gprs |= 1u << got[k];
					if (nres == ncap) {
						struct ra_res *nrs = arena_alloc(tmp, 2u * ncap * sizeof *nrs);
						memcpy(nrs, res, ncap * sizeof *nrs);
						res = nrs;
						ncap *= 2u;
					}
					res[nres].r = got[k];
					res[nres].s = pend;
					res[nres].e = le;
					nres++;
				}
				/* the root and its aliases, read from the register(s) */
				if (0)
					break;
				if (!out->ovr_head) {
					out->ovr_head = arena_alloc(C->a, (nr + 1) * sizeof *out->ovr_head);
					for (uint32_t r = 0; r <= nr; r++)
						out->ovr_head[r] = UINT32_MAX;
				}
				for (uint32_t r = 0; r < nr; r++) {
					if (r != best && alias[r] != best)
						continue;
					struct a64_ovr *nv = arena_alloc(C->a, (out->novr + 1) * sizeof *nv);
					if (out->novr)
						memcpy(nv, out->ovr, out->novr * sizeof *nv);
					out->ovr = nv;
					struct a64_ovr *o = &out->ovr[out->novr];
					o->reg = r;
					o->start = ls;
					o->end = le;
					o->pre = p;
					o->at = at;
					o->load = r == best;
					uint8_t part = r == best ? 0 : apart[r];
					o->r[0] = got[part];
					o->r[1] = (a64_reg_class(f->regs[r].ty) == A64C_PAIR && need == 2) ? got[1] : 0;
					o->next = out->ovr_head[r];
					out->ovr_head[r] = out->novr++;
				}
			}
			/* constants the loop needs in a register each time (a mul's,
			 * or one of two or more instructions to make): one register,
			 * made once at p's start */
			for (uint32_t n = 0; n < OVR_MAX_PER_LOOP; n++) {
				int64_t bi = 0;
				struct type *bt = NULL;
				uint32_t bc = 0;
				for (uint32_t x = h; x <= b; x++)
					for (uint32_t i = 0; i < f->blocks[x].n; i++) {
						const struct ir_insn *in = &f->blocks[x].ins[i];
						struct type *t;
						int64_t v;
						if (!loop_const(f, in, &v, &t))
							continue;
						int dup = 0;
						for (uint32_t k = 0; k < out->novr && !dup; k++)
							dup = out->ovr[k].reg == UINT32_MAX && out->ovr[k].imm == v &&
							      out->ovr[k].start == ls && out->ovr[k].ty == t;
						if (dup)
							continue;
						uint32_t c = 0;
						for (uint32_t y = h; y <= b; y++)
							for (uint32_t j = 0; j < f->blocks[y].n; j++) {
								int64_t w;
								struct type *u;
								if (loop_const(f, &f->blocks[y].ins[j], &w, &u) && w == v && u == t)
									c++;
							}
						if (c > bc) {
							bc = c;
							bi = v;
							bt = t;
						}
					}
				if (!bc)
					break;
				uint8_t got = 0;
				int ok = 0;
				for (uint32_t k = 0; k < P.nall && !ok; k++)
					if (!((busy >> P.all[k]) & 1u)) {
						got = P.all[k];
						ok = 1;
					}
				if (!ok)
					break;
				busy |= 1u << got;
				for (uint32_t c = 0; c < P.ncallee; c++)
					if (P.callee[c] == got)
						out->saved_gprs |= 1u << got;
				if (nres == ncap) {
					struct ra_res *nrs = arena_alloc(tmp, 2u * ncap * sizeof *nrs);
					memcpy(nrs, res, ncap * sizeof *nrs);
					res = nrs;
					ncap *= 2u;
				}
				res[nres].r = got;
				res[nres].s = pend;
				res[nres].e = le;
				nres++;
				struct a64_ovr *nv = arena_alloc(C->a, (out->novr + 1) * sizeof *nv);
				if (out->novr)
					memcpy(nv, out->ovr, out->novr * sizeof *nv);
				out->ovr = nv;
				struct a64_ovr *o = &out->ovr[out->novr++];
				memset(o, 0, sizeof *o);
				o->reg = UINT32_MAX;
				o->start = ls;
				o->end = le;
				o->pre = p;
				o->at = at;
				o->load = 1;
				o->imm = bi;
				o->ty = bt;
				o->r[0] = got;
				o->next = UINT32_MAX;
			}
		}
}

void a64_ra_run(struct a64_ctx *C, const struct ir_func *f, const struct a64_abi *abi,
		const struct a64_comb *comb, struct a64_ra *out)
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
	uint32_t *hsrc = arena_alloc(&tmp, nr * sizeof *hsrc);
	for (uint32_t r = 0; r < nr; r++) {
		istart[r] = UINT32_MAX;
		iend[r] = 0;
		hint[r] = -1;
		hsrc[r] = UINT32_MAX;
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
			if (comb && (comb[p].root || comb[p].adist)) {   /* a combined load or an access at a distance reads these here */
				uint32_t rr[2] = { comb[p].p, comb[p].idx >= 0 ? (uint32_t)comb[p].idx : UINT32_MAX };
				for (uint32_t k = 0; k < 2; k++)
					if (rr[k] < nr && p > iend[rr[k]] && istart[rr[k]] != UINT32_MAX)
						iend[rr[k]] = p;
			}
			if (in->dst != IR_NONE && in->dst < nr) {
				uint32_t r = in->dst;
				if (p < istart[r])
					istart[r] = p;
				if (p > iend[r])
					iend[r] = p;
				if (in->op == IR_CALL && hint[r] < 0)
					hint[r] = 0; /* x0 or v0 */
				if (in->op == IR_COPY && in->n == 1 && in->a[0].kind == IRO_REG &&
				    in->a[0].reg < nr && in->a[0].reg != r && hsrc[r] == UINT32_MAX &&
				    a64_reg_class(f->regs[in->a[0].reg].ty) == a64_reg_class(f->regs[r].ty))
					hsrc[r] = in->a[0].reg;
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

	/* Values that are one value (docs/host.md §17): d = copy s, or d = len
	 * s of a fat reference, each of d and s written once (a parameter at
	 * the entry). d shares s's place for the whole of both hulls: the
	 * copy is no move, and two values do not take two registers. alias[d]
	 * is the root (a register itself no alias), apart the word of it. */
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	uint32_t *alias = arena_alloc(&tmp, nr * sizeof *alias);
	uint8_t *apart = arena_alloc(&tmp, nr * sizeof *apart);
	memset(ndef, 0, nr * sizeof *ndef);
	for (uint32_t r = 0; r < nr; r++) {
		alias[r] = UINT32_MAX;
		apart[r] = 0;
	}
	for (uint32_t p = 0; p < f->nparams && p < nr; p++)
		ndef[p] = 1;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < nr)
				ndef[in->dst]++;
		}
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			uint32_t d = in->dst;
			if ((in->op != IR_COPY && in->op != IR_LEN && in->op != IR_CAST) || in->n != 1 ||
			    d == IR_NONE || d >= nr ||
			    in->a[0].kind != IRO_REG || in->a[0].reg >= nr || ndef[d] != 1 ||
			    ndef[in->a[0].reg] != 1 || istart[d] == UINT32_MAX)
				continue;
			uint32_t src = in->a[0].reg;
			enum a64_rclass dc = a64_reg_class(f->regs[d].ty);
			enum a64_rclass sc = a64_reg_class(f->regs[src].ty);
			if (istart[src] == UINT32_MAX)
				continue;
			uint8_t part;
			if (in->op == IR_COPY && dc == sc && (dc == A64C_GPR || dc == A64C_PAIR ||
							       dc == A64C_F32 || dc == A64C_F64))
				part = 0;
			else if (in->op == IR_LEN && sc == A64C_PAIR && dc == A64C_GPR)
				part = 1;
			else if (in->op == IR_CAST && dc == A64C_GPR && sc == A64C_GPR &&
				 same_bits_cast(f->regs[src].ty, f->regs[d].ty))
				part = 0;
			else
				continue;
			alias[d] = src;   /* the link; its root below */
			apart[d] = part;
		}
	/* each link followed to its root (a copy's class is its source's, a
	 * length's source a pair: one length at most on a chain) */
	for (uint32_t r = 0; r < nr; r++) {
		if (alias[r] == UINT32_MAX)
			continue;
		uint32_t root = alias[r], steps = 0;
		uint8_t part = apart[r];
		while (alias[root] != UINT32_MAX && alias[root] != r && steps++ < nr) {
			part = (uint8_t)(part | apart[root]);
			root = alias[root];
		}
		if (alias[root] != UINT32_MAX) {   /* a cycle: cannot happen, each written once */
			alias[r] = UINT32_MAX;
			continue;
		}
		alias[r] = root;
		apart[r] = part;
	}
	for (uint32_t r = 0; r < nr; r++) {
		uint32_t root = alias[r];
		if (root == UINT32_MAX)
			continue;
		if (istart[r] < istart[root])
			istart[root] = istart[r];
		if (iend[r] > iend[root])
			iend[root] = iend[r];
		weight[root] += weight[r];
		if (bs_get(survive, r))
			bs_set(survive, root);
	}

	/* Where each register is live (docs/host.md §17): per block, from its
	 * start (live in) or its first read or write there to its end (live
	 * out) or its last; a root of copies its whole hull. What crosses a
	 * call is what is live at it, and the greedy allocator shares a
	 * register between two values whose segments do not meet. */
	uint32_t *seg_at = arena_alloc(&tmp, (nr + 2) * sizeof *seg_at);
	uint32_t *first = arena_alloc(&tmp, nr * sizeof *first);
	uint32_t *last = arena_alloc(&tmp, nr * sizeof *last);
	uint32_t *stamp = arena_alloc(&tmp, nr * sizeof *stamp);
	uint8_t *aliased = arena_alloc(&tmp, nr);
	memset(aliased, 0, nr);
	for (uint32_t r = 0; r < nr; r++) {
		stamp[r] = UINT32_MAX;
		if (alias[r] != UINT32_MAX)
			aliased[alias[r]] = 1;
	}
	uint32_t *segs = NULL;
	uint32_t *cnt = arena_alloc(&tmp, (nr + 1) * sizeof *cnt);
	for (int fill = 0; fill < 2; fill++) {
		memset(cnt, 0, (nr + 1) * sizeof *cnt);
		for (uint32_t b = 0; b < nb; b++) {
			const struct ir_block *bb = &f->blocks[b];
			uint32_t bs = out->pos[b], be = bs + bb->n;
			for (uint32_t i = 0; i < bb->n; i++) {
				const struct ir_insn *in = &bb->ins[i];
				uint32_t rr[IR_MAX_ARGS + 5], nrr = 0;
				for (uint32_t k = 0; k < in->n && nrr < IR_MAX_ARGS; k++)
					if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
						rr[nrr++] = in->a[k].reg;
				if (in->sret != IR_NONE && in->sret < nr)
					rr[nrr++] = in->sret;
				if (in->dst != IR_NONE && in->dst < nr)
					rr[nrr++] = in->dst;
				if (comb && (comb[bs + i].root || comb[bs + i].adist)) {
					rr[nrr++] = comb[bs + i].p;
					if (comb[bs + i].idx >= 0)
						rr[nrr++] = (uint32_t)comb[bs + i].idx;
				}
				for (uint32_t k = 0; k < nrr; k++) {
					uint32_t r = rr[k];
					if (stamp[r] != b) {
						stamp[r] = b;
						first[r] = bs + i;
					}
					last[r] = bs + i;
				}
			}
			const uint64_t *li = live_in + (size_t)b * rw, *lo = live_out + (size_t)b * rw;
			for (uint32_t r = 0; r < nr; r++) {
				int in_ = bs_get(li, r), out_ = bs_get(lo, r), t = stamp[r] == b;
				if (!(in_ || out_ || t) || aliased[r] || alias[r] != UINT32_MAX ||
				    istart[r] == UINT32_MAX)
					continue;
				/* live in: from just before the block's first instruction,
				 * so that a call there is inside (bs ≥ 1: 0 is the entry) */
				uint32_t a0 = in_ ? bs - 1u : first[r];
				uint32_t a1 = out_ ? be : t ? last[r] : bs;
				if (fill) {
					size_t at = 2u * ((size_t)seg_at[r] + cnt[r]);
					segs[at] = a0;
					segs[at + 1u] = a1;
				}
				cnt[r]++;
			}
		}
		for (uint32_t r = 0; r < nr; r++)
			stamp[r] = UINT32_MAX;
		if (!fill) {
			uint32_t tot = 0;
			for (uint32_t r = 0; r < nr; r++) {
				seg_at[r] = tot;
				uint32_t c = (aliased[r] && alias[r] == UINT32_MAX) ? 1u : cnt[r];
				tot += c;
			}
			seg_at[nr] = tot;
			segs = arena_alloc(&tmp, (2u * (size_t)tot + 2u) * sizeof *segs);
		}
	}
	for (uint32_t r = 0; r < nr; r++)
		if (aliased[r] && alias[r] == UINT32_MAX && istart[r] != UINT32_MAX) {
			segs[2u * (size_t)seg_at[r]] = istart[r];
			segs[2u * (size_t)seg_at[r] + 1u] = iend[r];
		}

	/* A constant written once (copy of an immediate, a general register):
	 * spilled, it is made again where it is read, not stored and loaded
	 * (docs/host.md §17), so it weighs less against the others. */
	uint8_t *remat = arena_alloc(&tmp, nr + 1);
	uint64_t *rimm = arena_alloc(&tmp, (nr + 1) * sizeof *rimm);
	memset(remat, 0, nr + 1);
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			uint32_t d = in->dst;
			if (in->op == IR_COPY && in->n == 1 && in->a[0].kind == IRO_IMM && d < nr && ndef[d] == 1 &&
			    alias[d] == UINT32_MAX && !aliased[d] && a64_reg_class(f->regs[d].ty) == A64C_GPR) {
				remat[d] = 1;
				rimm[d] = (uint64_t)in->a[0].imm;
				weight[d] = weight[d] / 4u + 1u;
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
		if (alias[r] != UINT32_MAX)
			continue;   /* placed with its root, below */
		/* Dead parameter never used in body: keep A64L_NONE so we don't waste a reg. */
		if (r < f->nparams && iend[r] == 0) {
			out->loc[r].kind = A64L_NONE;
			out->loc[r].cls = (uint8_t)cls;
			continue;
		}
		const uint32_t *sg = segs + 2u * (size_t)seg_at[r];
		uint32_t nsg = seg_at[r + 1] - seg_at[r];
		int crosses = bs_get(survive, r);
		for (uint32_t c = 0; c < ncalls && !crosses; c++)
			for (uint32_t k = 0; k < nsg; k++)
				if (sg[2 * k] < call_pos[c] && call_pos[c] < sg[2 * k + 1]) {
					crosses = 1;
					break;
				}
		struct ra_iv iv;
		iv.reg = r;
		iv.start = istart[r];
		iv.end = iend[r];
		iv.seg = sg;
		iv.nseg = nsg;
		iv.cls = (uint8_t)cls;
		iv.crosses_call = (uint8_t)crosses;
		iv.hint = hint[r];
		iv.hsrc = hsrc[r];
		iv.weight = weight[r];
		if (is_fp_cls((uint8_t)cls))
			fpr_ivs[nfpr++] = iv;
		else
			gpr_ivs[ngpr++] = iv;
	}

	run_pass(C, out, gpr_ivs, ngpr, 0, &tmp);
	run_pass(C, out, fpr_ivs, nfpr, 1, &tmp);
	for (uint32_t r = 0; r < nr; r++)
		if (remat[r] && out->loc[r].kind == A64L_STACK) {
			out->loc[r].kind = A64L_REMAT;
			out->loc[r].imm = rimm[r];
		}
	for (uint32_t r = 0; r < nr; r++) {
		if (alias[r] == UINT32_MAX)
			continue;
		const struct a64_loc *rl = &out->loc[alias[r]];
		struct a64_loc *l = &out->loc[r];
		l->cls = (uint8_t)a64_reg_class(f->regs[r].ty);
		l->kind = rl->kind;
		if (rl->kind == A64L_REG) {
			l->r[0] = rl->r[apart[r]];
			l->r[1] = l->cls == A64C_PAIR ? rl->r[1] : 0;
		} else if (rl->kind == A64L_STACK) {
			l->off = rl->off + 8u * apart[r];
		}
	}

	promote_in_loops(C, f, out, gpr_ivs, ngpr, alias, apart, call_pos, ncalls, &tmp);

	out->spill_bytes = a64_align_up(out->spill_bytes, A64_MAX_SPILL_ALIGN);
	arena_free(&tmp);
}
