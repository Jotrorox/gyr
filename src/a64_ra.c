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
			return 1;   /* __gyr_root_check (docs/host.md §13.3) */
		if (in->ty && type_layout(in->ty) == 0 && in->ty->size > A64_COPY_INLINE)
			return 1;
		return 0;
	case IR_FILL:
		if (C->check_roots && in->a[0].kind == IRO_REG)
			return 1;
		/* As gen_insn's IR_FILL: __gyr_memset for more than 64 bytes,
		 * __gyr_memcpy per element for an element that is not a 1, 2,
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
		case IRI_AES_ENC: case IRI_AES_DEC: case IRI_AES_FEEDBACK:
		case IRI_CRC32C64:
		case IRI_FSQRT:
		case IRI_AS_STR:
		case IRI_UNIT:
		case IRI_TEST_CASE: case IRI_TEST_CASE_WIDE:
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
			 * call of __gyr_sigmask (docs/host.md §16) */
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
 * memcpy or fill behind __gyr_root_check, and an aggregate fill's __gyr_memcpy per
 * element. Their operands must live in callee-saved registers or the stack,
 * as a value live across a call does. */
static int insn_operands_survive_call(const struct a64_ctx *C, const struct ir_insn *in)
{
	/* a call with an aggregate of more than 64 bytes by value: gen_call
	 * copies it by __gyr_memcpy (x0-x2, x16, x17) before it moves the
	 * arguments, so none of them may be in a register the copy changes */
	if ((in->op == IR_CALL || (in->op == IR_INTRINSIC && in->aux == IRI_CALL_PTR)) && in->callee) {
		const struct a64_abi *ca = &C->abi[in->callee->mark];
		for (uint32_t j = 0; j < ca->np; j++)
			if (ca->byval[j] && ca->size[j] > 64u)
				return 1;
	}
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

/* Is a call at a position strictly between lo and hi? */
static int call_within(const uint32_t *call_pos, uint32_t ncalls, uint32_t lo, uint32_t hi)
{
	for (uint32_t c = 0; c < ncalls; c++)
		if (call_pos[c] > lo && call_pos[c] < hi)
			return 1;
	return 0;
}

/* A field's or a payload's address at offset 0 of its operand's: that
 * address as it is (gen_insn's add of 0 to the same register is none). */
static int ra_field0(const struct ir_func *f, const struct ir_insn *in)
{
	if ((in->op != IR_FIELD && in->op != IR_PAYLOAD) || in->n != 1 || in->a[0].kind != IRO_REG ||
	    in->a[0].reg >= f->nregs || in->sret != IR_NONE)
		return 0;
	struct type *t = f->regs[in->a[0].reg].ty;
	if (!t || (t->kind != TY_REF && t->kind != TY_PTR) || !t->a)
		return 0;
	return ir_field_offset(t->a, in) == 0;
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
		const uint8_t *cp = C->darwin_abi ? gpr_caller_darwin : gpr_caller_linux;
		size_t ncp = C->darwin_abi ? sizeof gpr_caller_darwin : sizeof gpr_caller_linux;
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
static int loop_const(const struct ir_func *f, const struct ir_insn *in, int64_t *v, struct type **t);

/* The constants an instruction needs in a register (at most two): a
 * division's or remainder's by a constant, its multiplier and (for the
 * remainder) its divisor (a64_div_consts, as u64), else loop_const's. */
static uint32_t loop_consts(const struct ir_func *f, const struct ir_insn *in, int64_t v[2], struct type *t[2])
{
	if ((in->op == IR_DIV || in->op == IR_REM) && in->n == 2 && in->a[1].kind == IRO_IMM &&
	    in->dst != IR_NONE && in->dst < f->nregs) {
		struct type *ty = f->regs[in->dst].ty;
		if (!ty || a64_reg_class(ty) != A64C_GPR || a64_is_float(ty))
			return 0;
		uint64_t c[2];
		uint32_t n = a64_div_consts(ty, in->op == IR_REM, (uint64_t)in->a[1].imm, c);
		for (uint32_t k = 0; k < n; k++) {
			v[k] = (int64_t)c[k];
			t[k] = t_uint_bits(64);
		}
		return n;
	}
	if (in->op == IR_ELEM && in->n == 2 && in->a[0].kind == IRO_REG && in->a[1].kind == IRO_REG &&
	    in->a[0].reg < f->nregs) {
		uint32_t es = a64_elem_madd(f->regs[in->a[0].reg].ty);
		if (!es)
			return 0;
		v[0] = (int64_t)es;   /* the element's size, which its index multiplies */
		t[0] = t_uint_bits(64);
		return 1;
	}
	return (uint32_t)loop_const(f, in, &v[0], &t[0]);
}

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
	/* (round 3) one instruction to make, each time, for a comparison, an
	 * add or a sub whose immediate forms (12 bits, or 12 shifted by 12,
	 * either sign) it fits none of: mandel's `i < 20000` */
	uint64_t nu = a64_scalar_size(ty) < 8 ? (0u - u) & 0xFFFFFFFFULL : 0u - u;
	int arith = (u < 4096u || ((u & 0xFFFu) == 0 && (u >> 12) < 4096u)) ||
		    (nu < 4096u || ((nu & 0xFFFu) == 0 && (nu >> 12) < 4096u));
	int one = (in->op == IR_ADD || in->op == IR_SUB || (fl & IR_CMP)) && !arith;
	if (in->op != IR_MUL && !one && (pos < 2 || neg < 2))
		return 0;
	if (in->op == IR_MUL && ((u & (u - 1u)) == 0 || (u > 2 && ((u - 1u) & (u - 2u)) == 0) ||
				 (u > 2 && ((u + 1u) & u) == 0)))
		return 0;   /* a shift, an add or sub of a shifted operand (a64_sel.c) */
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
/* A float constant an operation needs in a V register (an add, sub, mul,
 * div or comparison of floats), when it takes two instructions or more to
 * make (not +0.0, not an fmov's immediate). */
static int loop_fconst(const struct ir_func *f, const struct ir_insn *in, int64_t *v, struct type **t)
{
	struct type *ty = NULL;
	const struct ir_opnd *o = NULL;
	if (in->op == IR_ADD || in->op == IR_SUB || in->op == IR_MUL || in->op == IR_DIV) {
		if (in->dst == IR_NONE || in->dst >= f->nregs)
			return 0;
		ty = f->regs[in->dst].ty;
	} else if (ir_op_flags(in->op) & IR_CMP) {
		if (in->n != 2 || in->a[0].kind != IRO_REG || in->a[0].reg >= f->nregs)
			return 0;
		ty = f->regs[in->a[0].reg].ty;
	} else {
		return 0;
	}
	if (!ty || !a64_is_float(ty))
		return 0;
	for (uint32_t k = 0; k < in->n && !o; k++)
		if (in->a[k].kind == IRO_IMM)
			o = &in->a[k];
	if (!o)
		return 0;
	int sz = a64_reg_class(ty) == A64C_F64 ? A64_FP_D : A64_FP_S;
	uint64_t bits = sz == A64_FP_D ? (uint64_t)o->imm : ((uint64_t)o->imm & 0xFFFFFFFFu);
	uint32_t imm8;
	if (bits == 0 || a64_fp_imm8(sz, bits, &imm8))
		return 0;
	*v = o->imm;
	*t = ty;
	return 1;
}

static void promote_in_loops(const struct a64_ctx *C, const struct ir_func *f, struct a64_ra *out,
			     const struct ra_iv *ivs, uint32_t nivs, const struct ra_iv *fivs, uint32_t nfiv,
			     const uint32_t *alias, const uint8_t *apart, const uint32_t *call_pos,
			     uint32_t ncalls, arena *tmp)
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
	uint32_t nfcap = 16, nfres = 0;
	struct ra_res *fres = arena_alloc(tmp, nfcap * sizeof *fres);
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
						struct type *tt[2];
						int64_t vv[2];
						uint32_t nv = loop_consts(f, in, vv, tt);
						for (uint32_t q = 0; q < nv; q++) {
							int64_t v = vv[q];
							struct type *t = tt[q];
							int dup = 0;
							for (uint32_t k = 0; k < out->novr && !dup; k++)
								dup = out->ovr[k].reg == UINT32_MAX && out->ovr[k].imm == v &&
								      out->ovr[k].start == ls && out->ovr[k].ty == t;
							if (dup)
								continue;
							uint32_t c = 0;
							for (uint32_t y = h; y <= b; y++)
								for (uint32_t j = 0; j < f->blocks[y].n; j++) {
									int64_t w[2];
									struct type *u[2];
									uint32_t nw = loop_consts(f, &f->blocks[y].ins[j], w, u);
									for (uint32_t z = 0; z < nw; z++)
										c += w[z] == v && u[z] == t;
								}
							if (c > bc) {
								bc = c;
								bi = v;
								bt = t;
							}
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
			/* float constants likewise, in a V register free over the
			 * loop (docs/host.md §17) */
			uint32_t fbusy = 0;
			for (uint32_t i = 0; i < nfiv; i++) {
				const struct a64_loc *l = &out->loc[fivs[i].reg];
				if (l->kind == A64L_REG && iv_overlap(&fivs[i], &fspan))
					fbusy |= 1u << l->r[0];
			}
			for (uint32_t k = 0; k < nfres; k++)
				if (fres[k].s < le && pend < fres[k].e)
					fbusy |= 1u << fres[k].r;
			struct ra_pools FP;
			ra_pools(C, 1, &FP);
			for (uint32_t n = 0; n < OVR_MAX_PER_LOOP; n++) {
				int64_t bi = 0;
				struct type *bt = NULL;
				uint32_t bc = 0;
				for (uint32_t x = h; x <= b; x++)
					for (uint32_t i = 0; i < f->blocks[x].n; i++) {
						int64_t v;
						struct type *t;
						if (!loop_fconst(f, &f->blocks[x].ins[i], &v, &t))
							continue;
						int dup = 0;
						for (uint32_t k = 0; k < out->novr && !dup; k++)
							dup = out->ovr[k].reg == UINT32_MAX && out->ovr[k].fp &&
							      out->ovr[k].imm == v && out->ovr[k].start == ls && out->ovr[k].ty == t;
						if (dup)
							continue;
						uint32_t c = 0;
						for (uint32_t y = h; y <= b; y++)
							for (uint32_t j = 0; j < f->blocks[y].n; j++) {
								int64_t w;
								struct type *u;
								c += loop_fconst(f, &f->blocks[y].ins[j], &w, &u) && w == v && u == t;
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
				for (uint32_t k = 0; k < FP.nall && !ok; k++)
					if (!((fbusy >> FP.all[k]) & 1u)) {
						got = FP.all[k];
						ok = 1;
					}
				if (!ok)
					break;
				fbusy |= 1u << got;
				if (got >= 8 && got <= 15)
					out->saved_fprs |= 1u << got;
				if (nfres == nfcap) {
					struct ra_res *nrs = arena_alloc(tmp, 2u * nfcap * sizeof *nrs);
					memcpy(nrs, fres, nfcap * sizeof *nrs);
					fres = nrs;
					nfcap *= 2u;
				}
				fres[nfres].r = got;
				fres[nfres].s = pend;
				fres[nfres].e = le;
				nfres++;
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
				o->fp = 1;
				o->imm = bi;
				o->ty = bt;
				o->r[0] = got;
				o->next = UINT32_MAX;
			}
		}
}

/* Whether d's segment [q, e] begins with `d = copy s` (or a cast that
 * keeps the bits) and lies in that block, neither written again before e:
 * d holds s's value all along it. */
static int seg_copies(const struct ir_func *f, const struct a64_ra *out, const uint32_t *alias,
		      uint32_t q, uint32_t e, uint32_t rd, uint32_t rs)
{
	uint32_t b = 0;
	while (b + 1u < f->nblocks && out->pos[b + 1u] <= q)
		b++;
	uint32_t bs = out->pos[b], n = f->blocks[b].n;
	if (q < bs || q - bs >= n || e >= bs + n)
		return 0;
	const struct ir_insn *in = &f->blocks[b].ins[q - bs];
	if ((in->op != IR_COPY && in->op != IR_CAST) || in->n != 1 || in->a[0].kind != IRO_REG ||
	    in->dst >= f->nregs || in->a[0].reg >= f->nregs ||
	    (in->op == IR_COPY && in->aux == A64_SW_COPY) ||
	    (in->op == IR_CAST && !same_bits_cast(f->regs[in->a[0].reg].ty, f->regs[in->dst].ty)))
		return 0;
	uint32_t d = alias[in->dst] != UINT32_MAX ? alias[in->dst] : in->dst;
	uint32_t s = alias[in->a[0].reg] != UINT32_MAX ? alias[in->a[0].reg] : in->a[0].reg;
	if (d != rd || s != rs)
		return 0;
	for (uint32_t k = q - bs + 1u; k < n && bs + k <= e; k++) {
		uint32_t w = f->blocks[b].ins[k].dst;
		if (w < f->nregs && (w == rs || alias[w] == rs || w == rd || alias[w] == rd))
			return 0;
	}
	return 1;
}

/* iv_overlap of d's and s's segments, those of d that copy s left out */
static int overlap_but_copies(const struct ir_func *f, const struct a64_ra *out, const uint32_t *alias,
			      const struct ra_iv *x, const struct ra_iv *y, uint32_t rd, uint32_t rs)
{
	for (uint32_t i = 0; i < x->nseg; i++) {
		int hit = 0;
		for (uint32_t j = 0; j < y->nseg && !hit; j++)
			hit = seg_overlap(x->seg[2 * i], x->seg[2 * i + 1], y->seg[2 * j], y->seg[2 * j + 1]);
		if (hit && !seg_copies(f, out, alias, x->seg[2 * i], x->seg[2 * i + 1], rd, rs))
			return 1;
	}
	return 0;
}

/* depth[b]: how many natural loops block b is in (docs/host.md §17): an
 * edge b -> h whose target dominates its source is a back edge, and h's
 * loop is h and every block that reaches such a b without passing h
 * (Cooper, Harvey and Kennedy's dominators over the reverse postorder).
 * A block the entry does not reach is in none. */
static void loop_depths(const struct ir_func *f, uint32_t *depth, arena *tmp)
{
	uint32_t nb = f->nblocks;
	memset(depth, 0, (nb + 1) * sizeof *depth);
	if (!nb)
		return;
	uint32_t *rpo = arena_alloc(tmp, (nb + 1) * sizeof *rpo);   /* block of each rpo index */
	uint32_t *num = arena_alloc(tmp, (nb + 1) * sizeof *num);   /* rpo index of each block */
	uint32_t *stk = arena_alloc(tmp, (nb + 1) * sizeof *stk);
	uint32_t *nxt = arena_alloc(tmp, (nb + 1) * sizeof *nxt);
	uint32_t *npred = arena_alloc(tmp, (nb + 2) * sizeof *npred);
	for (uint32_t b = 0; b < nb; b++) {
		num[b] = UINT32_MAX;
		nxt[b] = 0;
	}
	/* postorder by an explicit stack, then reversed */
	uint32_t sp = 0, np = 0;
	stk[sp++] = 0;
	num[0] = 0;
	while (sp) {
		uint32_t b = stk[sp - 1];
		const struct ir_block *bb = &f->blocks[b];
		const struct ir_insn *t = bb->n ? &bb->ins[bb->n - 1] : NULL;
		if (t && nxt[b] < t->nsucc) {
			uint32_t sc = t->succ[nxt[b]++];
			if (sc < nb && num[sc] == UINT32_MAX) {
				num[sc] = 0;
				stk[sp++] = sc;
			}
			continue;
		}
		rpo[np++] = b;
		sp--;
	}
	for (uint32_t k = 0; k < np / 2; k++) {
		uint32_t x = rpo[k];
		rpo[k] = rpo[np - 1 - k];
		rpo[np - 1 - k] = x;
	}
	for (uint32_t k = 0; k < np; k++)
		num[rpo[k]] = k;
	/* predecessors (reachable ones), by counting */
	memset(npred, 0, (nb + 2) * sizeof *npred);
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		if (num[b] == UINT32_MAX || !bb->n)
			continue;
		const struct ir_insn *t = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++)
			if (t->succ[k] < nb)
				npred[t->succ[k] + 1]++;
	}
	for (uint32_t b = 0; b < nb; b++)
		npred[b + 1] += npred[b];
	uint32_t *pred = arena_alloc(tmp, (npred[nb] + 1) * sizeof *pred);
	uint32_t *fill = arena_alloc(tmp, (nb + 1) * sizeof *fill);
	memcpy(fill, npred, nb * sizeof *fill);
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		if (num[b] == UINT32_MAX || !bb->n)
			continue;
		const struct ir_insn *t = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++)
			if (t->succ[k] < nb)
				pred[fill[t->succ[k]]++] = b;
	}
	/* immediate dominators, by rpo index */
	uint32_t *idom = arena_alloc(tmp, (nb + 1) * sizeof *idom);
	for (uint32_t k = 0; k < np; k++)
		idom[k] = UINT32_MAX;
	idom[0] = 0;
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t k = 1; k < np; k++) {
			uint32_t b = rpo[k], nd = UINT32_MAX;
			for (uint32_t q = npred[b]; q < npred[b + 1]; q++) {
				uint32_t pk = num[pred[q]];
				if (pk == UINT32_MAX || idom[pk] == UINT32_MAX)
					continue;
				if (nd == UINT32_MAX) {
					nd = pk;
					continue;
				}
				uint32_t x = pk, y = nd;
				while (x != y) {
					while (x > y)
						x = idom[x];
					while (y > x)
						y = idom[y];
				}
				nd = x;
			}
			if (nd != UINT32_MAX && idom[k] != nd) {
				idom[k] = nd;
				changed = 1;
			}
		}
	}
	/* each header's loop: its back edges' sources and what reaches them */
	uint32_t *mark = arena_alloc(tmp, (nb + 1) * sizeof *mark);
	for (uint32_t b = 0; b < nb; b++)
		mark[b] = UINT32_MAX;
	for (uint32_t hk = 0; hk < np; hk++) {
		uint32_t h = rpo[hk];
		sp = 0;
		for (uint32_t q = npred[h]; q < npred[h + 1]; q++) {
			uint32_t b = pred[q], x = num[b];
			if (x == UINT32_MAX)
				continue;
			while (x > hk)   /* does h dominate b? */
				x = idom[x];
			if (x != hk)
				continue;
			if (mark[b] != h) {
				mark[b] = h;
				stk[sp++] = b;
			}
		}
		if (!sp)
			continue;
		depth[h]++;
		mark[h] = h;
		while (sp) {
			uint32_t b = stk[--sp];
			if (b == h)
				continue;
			depth[b]++;
			for (uint32_t q = npred[b]; q < npred[b + 1]; q++) {
				uint32_t pb = pred[q];
				if (mark[pb] != h && num[pb] != UINT32_MAX) {
					mark[pb] = h;
					stk[sp++] = pb;
				}
			}
		}
	}
}

/* Copies made moves of nothing (docs/host.md §17): after allocation, for
 * `d = copy s` (their roots) in two registers, d takes s's register when
 * no other value's segments there meet d's (and, when d crosses a call,
 * it is callee-saved), else s takes d's likewise: a value copied in and
 * out of a loop's temporary (r = f(r) inlined) is one register. Where d
 * is live from the copy to a last read in the copy's block before s or d
 * is written again, s does not count against d: both hold one value there
 * (a pointer copied for a comparison). Two rounds at most. */
static void bias_copies(const struct a64_ctx *C, const struct ir_func *f, struct a64_ra *out,
			const struct ra_iv *givs, uint32_t ngiv, const struct ra_iv *fivs, uint32_t nfiv,
			const uint32_t *alias, arena *tmp)
{
	uint32_t nr = f->nregs;
	const struct ra_iv **ivof = arena_alloc(tmp, (nr + 1) * sizeof *ivof);
	for (uint32_t r = 0; r <= nr; r++)
		ivof[r] = NULL;
	for (uint32_t i = 0; i < ngiv; i++)
		ivof[givs[i].reg] = &givs[i];
	for (uint32_t i = 0; i < nfiv; i++)
		ivof[fivs[i].reg] = &fivs[i];
	for (int round = 0; round < 2; round++) {
		int changed = 0;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if ((in->op != IR_COPY && in->op != IR_CAST) || in->n != 1 || in->a[0].kind != IRO_REG ||
				    in->dst >= nr || in->a[0].reg >= nr ||
				    (in->op == IR_COPY && in->aux == A64_SW_COPY))   /* shrink-wrapping's split stays split */
					continue;
				if (in->op == IR_CAST &&   /* a cast that leaves the bits as they are is a copy */
				    !same_bits_cast(f->regs[in->a[0].reg].ty, f->regs[in->dst].ty))
					continue;
				uint32_t rd = alias[in->dst] != UINT32_MAX ? alias[in->dst] : in->dst;
				uint32_t rs = alias[in->a[0].reg] != UINT32_MAX ? alias[in->a[0].reg] : in->a[0].reg;
				struct a64_loc *ld = &out->loc[rd], *ls = &out->loc[rs];
				if (rd == rs || !ivof[rd] || !ivof[rs] || ld->kind != A64L_REG || ls->kind != A64L_REG ||
				    ld->cls != ls->cls || ld->cls == A64C_PAIR || ld->r[0] == ls->r[0])
					continue;
				/* d holds s's value from the copy to its last read when
				 * that is one segment of this block and s is not written
				 * there: d may share s's register although both are live */
				for (int side = 0; side < 2; side++) {
					uint32_t mv = side ? rs : rd;
					uint8_t to = side ? ld->r[0] : ls->r[0];
					const struct ra_iv *m = ivof[mv];
					int fp = is_fp_cls(m->cls);
					if (m->crosses_call && (fp ? (to < 8 || to > 15) : (to < 19 || to > 28)))
						continue;
					const struct ra_iv *all = fp ? fivs : givs;
					uint32_t n = fp ? nfiv : ngiv;
					int clash = 0;
					for (uint32_t j = 0; j < n && !clash; j++) {
						const struct a64_loc *lj = &out->loc[all[j].reg];
						if (all[j].reg == mv || lj->kind != A64L_REG ||
						    (lj->r[0] != to && !(lj->cls == A64C_PAIR && lj->r[1] == to)))
							continue;
						clash = !side && all[j].reg == rs ? overlap_but_copies(f, out, alias, m, &all[j], rd, rs)
										 : iv_overlap(m, &all[j]);
					}
					if (clash)
						continue;
					out->loc[mv].r[0] = to;
					changed = 1;
					break;
				}
			}
		if (!changed)
			break;
	}
	(void)C;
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

	if (!nr) {
		/* Even a call with only immediate arguments and no result
		 * overwrites LR. There are no live intervals to allocate. */
		for (uint32_t b = 0; b < nb; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++)
				if (insn_needs_lr(C, &f->blocks[b].ins[i])) {
					out->has_call = 1;
					return;
				}
		return;
	}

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
			if (comb && (comb[p].root || comb[p].adist)) {   /* a combined load/store or an access at a distance reads these here */
				uint32_t rr[3] = { comb[p].p, comb[p].idx >= 0 ? (uint32_t)comb[p].idx : UINT32_MAX,
						   comb[p].root && comb[p].is_store ? comb[p].val : UINT32_MAX };
				for (uint32_t k = 0; k < 3; k++)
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

	/* Each block's loop depth: the natural loops it is in (round 2; the
	 * layout's backward branches counted each guard of a versioned loop
	 * as a loop). Then each register's weight. */
	uint32_t *ldepth = arena_alloc(&tmp, (nb + 1) * sizeof *ldepth);
	uint64_t *weight = arena_alloc(&tmp, nr * sizeof *weight);
	memset(weight, 0, nr * sizeof *weight);
	loop_depths(f, ldepth, &tmp);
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
			if ((in->op != IR_COPY && in->op != IR_LEN && in->op != IR_CAST &&
			     !ra_field0(f, in)) || in->n != 1 ||
			    (in->op == IR_COPY && in->aux == A64_SW_COPY) ||   /* shrink-wrapping's split */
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
			else if ((in->op == IR_FIELD || in->op == IR_PAYLOAD) && dc == A64C_GPR && sc == A64C_GPR &&
				 src >= f->nparams && istart[d] >= istart[src] && iend[d] <= iend[src] &&
				 !call_within(call_pos, ncalls, istart[src], iend[src]))
				part = 0;   /* at offset 0: the operand's address, within its hull */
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
	 * start (live in) or a write there to its last read before the next
	 * write that does not read it, or to the block's end (live out); a
	 * root of copies its whole hull. What crosses a
	 * call is what is live at it, and the greedy allocator shares a
	 * register between two values whose segments do not meet. */
	uint32_t *seg_at = arena_alloc(&tmp, (nr + 2) * sizeof *seg_at);
	uint32_t *first = arena_alloc(&tmp, nr * sizeof *first);
	uint32_t *last = arena_alloc(&tmp, nr * sizeof *last);
	uint32_t *stamp = arena_alloc(&tmp, nr * sizeof *stamp);
	uint32_t *touched = arena_alloc(&tmp, (nr + 1) * sizeof *touched);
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
			const uint64_t *li = live_in + (size_t)b * rw, *lo = live_out + (size_t)b * rw;
			uint32_t nt = 0;
#define SEG_PUT(R, A0, A1)                                                          \
	do {                                                                            \
		if (fill) {                                                             \
			size_t at_ = 2u * ((size_t)seg_at[R] + cnt[R]);                 \
			segs[at_] = (A0);                                               \
			segs[at_ + 1u] = (A1);                                          \
		}                                                                       \
		cnt[R]++;                                                               \
	} while (0)
			/* live in: from just before the block's first instruction,
			 * so that a call there is inside (bs >= 1: 0 is the entry) */
			for (uint32_t r = 0; r < nr; r++)
				if (bs_get(li, r) && !aliased[r] && alias[r] == UINT32_MAX && istart[r] != UINT32_MAX) {
					stamp[r] = b;
					first[r] = bs - 1u;   /* the open segment's start */
					last[r] = bs - 1u;    /* its last read */
					touched[nt++] = r;
				}
			for (uint32_t i = 0; i < bb->n; i++) {
				const struct ir_insn *in = &bb->ins[i];
				uint32_t p = bs + i;
				uint32_t rr[IR_MAX_ARGS + 5], nrr = 0;
				for (uint32_t k = 0; k < in->n && nrr < IR_MAX_ARGS; k++)
					if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
						rr[nrr++] = in->a[k].reg;
				if (in->sret != IR_NONE && in->sret < nr)
					rr[nrr++] = in->sret;
				if (comb && (comb[p].root || comb[p].adist)) {
					rr[nrr++] = comb[p].p;
					if (comb[p].idx >= 0)
						rr[nrr++] = (uint32_t)comb[p].idx;
					if (comb[p].root && comb[p].is_store && comb[p].val < nr)
						rr[nrr++] = comb[p].val;
				}
				uint32_t d = in->dst != IR_NONE && in->dst < nr ? in->dst : UINT32_MAX;
				int reads_d = 0;
				for (uint32_t k = 0; k < nrr; k++) {
					uint32_t r = rr[k];
					reads_d |= r == d;
					if (aliased[r] || alias[r] != UINT32_MAX || istart[r] == UINT32_MAX)
						continue;
					if (stamp[r] != b) {
						stamp[r] = b;
						first[r] = p;
						touched[nt++] = r;
					}
					last[r] = p;
				}
				if (d == UINT32_MAX || aliased[d] || alias[d] != UINT32_MAX || istart[d] == UINT32_MAX)
					continue;
				if (stamp[d] != b) {
					stamp[d] = b;
					first[d] = p;
					touched[nt++] = d;
				} else if (!reads_d) {
					/* written again without being read: what it held is
					 * dead from its last read to here */
					SEG_PUT(d, first[d], last[d]);
					first[d] = p;
				}
				last[d] = p;
			}
			for (uint32_t k = 0; k < nt; k++) {
				uint32_t r = touched[k];
				SEG_PUT(r, first[r], bs_get(lo, r) ? be : last[r]);
			}
#undef SEG_PUT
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
	bias_copies(C, f, out, gpr_ivs, ngpr, fpr_ivs, nfpr, alias, &tmp);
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

	promote_in_loops(C, f, out, gpr_ivs, ngpr, fpr_ivs, nfpr, alias, apart, call_pos, ncalls, &tmp);

	out->spill_bytes = a64_align_up(out->spill_bytes, A64_MAX_SPILL_ALIGN);
	arena_free(&tmp);
}

/* ---- Shrink-wrapping (docs/host.md §17) ------------------------------------
 *
 * The blocks a function runs from its entry without a call, a slot or an
 * intrinsic but NEON's, before any block that needs one, run without its
 * frame (R); the prologue goes on each edge from R into the rest (F), in a
 * landing block of its own placed before the edge's target. A register
 * live across such an edge is renamed in F (v'), the landing copying it
 * (v' = copy v, never one value with v: the copy's aux is A64_SW_COPY), so
 * that v may be a caller-saved register in R and v' a callee-saved one past
 * the calls. Whether R's values got caller-saved registers is known only
 * after allocation (a64_sw_ok); the caller falls back to f as it was. */

static int sw_needs_frame(const struct a64_ctx *C, const struct ir_insn *in)
{
	if (insn_clobbers_caller_saved(C, in) || insn_operands_survive_call(C, in))
		return 1;
	if (ir_op_flags(in->op) & IR_ASYNC)
		return 1;
	switch (in->op) {
	case IR_CALL: case IR_ADDR: case IR_ISR_ENTER: case IR_ISR_EXIT: case IR_AWAIT_POINT:
		return 1;
	case IR_INTRINSIC:
		return in->aux != IRI_SIMD;
	default:
		return 0;
	}
}

/* reach: blocks reached from those marked in seen (on the stack too)
 * through blocks ok allows (NULL: any) */
static void sw_reach(const struct ir_func *f, const uint8_t *ok, uint8_t *seen, uint32_t *stack, uint32_t sp)
{
	uint32_t nb = f->nblocks;
	while (sp) {
		const struct ir_block *bb = &f->blocks[stack[--sp]];
		if (!bb->n)
			continue;
		const struct ir_insn *t = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++) {
			uint32_t s = t->succ[k];
			if (s < nb && (!ok || ok[s]) && !seen[s]) {
				seen[s] = 1;
				stack[sp++] = s;
			}
		}
	}
}

/* A block that returns at once: at most A64_SW_TAIL instructions, the last
 * a ret, none needing the frame. */
static int sw_ret_block(const struct a64_ctx *C, const struct ir_block *t)
{
	if (!t->n || t->n > A64_SW_TAIL || t->ins[t->n - 1].op != IR_RET)
		return 0;
	for (uint32_t i = 0; i < t->n; i++)
		if (sw_needs_frame(C, &t->ins[i]))
			return 0;
	return 1;
}

/* f with each `br t` to such a block replaced by t's instructions (the
 * arms of a match that meet at its ret return each by itself, the arm
 * that needs no frame without it); f itself when there is none. */
static struct ir_func *sw_dup_tails(struct a64_ctx *C, struct ir_func *f)
{
	struct ir_func *g = NULL;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *bb = &f->blocks[b];
		if (!bb->n)
			continue;
		const struct ir_insn *t = &bb->ins[bb->n - 1];
		if (t->op != IR_BR || t->nsucc != 1 || t->succ[0] >= f->nblocks || t->succ[0] == b ||
		    !sw_ret_block(C, &f->blocks[t->succ[0]]))
			continue;
		if (!g) {
			g = arena_alloc(C->a, sizeof *g);
			*g = *f;
			g->blocks = arena_alloc(C->a, (f->nblocks + 1u) * sizeof *g->blocks);
			memcpy(g->blocks, f->blocks, f->nblocks * sizeof *g->blocks);
		}
		const struct ir_block *tb = &f->blocks[t->succ[0]];
		struct ir_block *nbk = &g->blocks[b];
		nbk->n = nbk->cap = bb->n - 1u + tb->n;
		nbk->ins = arena_alloc(C->a, (nbk->n + 1u) * sizeof *nbk->ins);
		memcpy(nbk->ins, bb->ins, (bb->n - 1u) * sizeof *nbk->ins);
		memcpy(nbk->ins + bb->n - 1u, tb->ins, tb->n * sizeof *nbk->ins);
	}
	return g ? g : f;
}

struct ir_func *a64_sw_prepare(struct a64_ctx *C, struct ir_func *f, const struct a64_abi *abi,
			       uint8_t **in_r)
{
	*in_r = NULL;
	if (!(C->flags & HOST_OPT_SPEED) || (C->flags & HOST_OPT_DEBUG) || f->nblocks < 1 ||
	    f->nblocks > A64_SW_MAX_BLOCKS || f->sret || abi->ret_agg || abi->ret_x8 ||
	    (f->flags & (IRF_ISR | IRF_ASYNC | IRF_CCALLBACK | IRF_EXPORT | IRF_START | IRF_TRAP)))
		return NULL;
	for (uint32_t j = 0; j < abi->np; j++)
		if (abi->byval[j] || abi->reg[j] < 0)
			return NULL;
	f = sw_dup_tails(C, f);
	uint32_t nb = f->nblocks, nr = f->nregs;

	arena tmp = {0};
	uint8_t *cand = arena_alloc(&tmp, nb + 1u);
	uint8_t *r = arena_alloc(&tmp, nb + 1u);
	uint8_t *fr = arena_alloc(&tmp, nb + 1u);
	uint32_t *stack = arena_alloc(&tmp, (nb + 1u) * sizeof *stack);
	for (uint32_t b = 0; b < nb; b++) {
		cand[b] = 1;
		for (uint32_t i = 0; i < f->blocks[b].n && cand[b]; i++)
			cand[b] = (uint8_t)!sw_needs_frame(C, &f->blocks[b].ins[i]);
	}
	/* R: what the entry reaches through blocks that need no frame, less
	 * what F reaches (a frame set up is left by a return alone) */
	for (;;) {
		memset(r, 0, nb);
		uint32_t sp = 0;
		if (cand[0]) {
			r[0] = 1;
			stack[sp++] = 0;
		}
		sw_reach(f, cand, r, stack, sp);
		memset(fr, 0, nb);
		sp = 0;
		for (uint32_t b = 0; b < nb; b++) {
			const struct ir_block *bb = &f->blocks[b];
			if (!r[b] || !bb->n)
				continue;
			const struct ir_insn *t = &bb->ins[bb->n - 1];
			for (uint32_t k = 0; k < t->nsucc; k++)
				if (t->succ[k] < nb && !r[t->succ[k]] && !fr[t->succ[k]]) {
					fr[t->succ[k]] = 1;
					stack[sp++] = t->succ[k];
				}
		}
		sw_reach(f, NULL, fr, stack, sp);
		int again = 0;
		for (uint32_t b = 0; b < nb; b++)
			if (r[b] && fr[b]) {
				cand[b] = 0;
				again = 1;
			}
		if (!again)
			break;
	}
	/* worth it when R returns: an early exit, or a leaf whose checks
	 * alone asked for the frame record */
	int rret = 0;
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		if (r[b] && bb->n && bb->ins[bb->n - 1].op == IR_RET)
			rret = 1;
	}
	if (!r[0] || !rret) {
		arena_free(&tmp);
		return NULL;
	}

	/* the landings: one per F block an R block branches to */
	uint8_t *tgt = arena_alloc(&tmp, nb + 1u);
	memset(tgt, 0, nb);
	uint32_t nland = 0;
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		if (!r[b] || !bb->n)
			continue;
		const struct ir_insn *t = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++)
			if (t->succ[k] < nb && fr[t->succ[k]] && !tgt[t->succ[k]]) {
				tgt[t->succ[k]] = 1;
				nland++;
			}
	}
	if (nb + nland > IR_MAX_BLOCKS) {
		arena_free(&tmp);
		return NULL;
	}

	/* liveness of f: the registers live into each block */
	uint32_t rw = bs_words(nr ? nr : 1u);
	uint64_t *use = arena_alloc(&tmp, (size_t)nb * rw * sizeof *use);
	uint64_t *def = arena_alloc(&tmp, (size_t)nb * rw * sizeof *def);
	uint64_t *li = arena_alloc(&tmp, (size_t)nb * rw * sizeof *li);
	memset(use, 0, (size_t)nb * rw * sizeof *use);
	memset(def, 0, (size_t)nb * rw * sizeof *def);
	memset(li, 0, (size_t)nb * rw * sizeof *li);
	for (uint32_t b = 0; b < nb; b++) {
		uint64_t *u = use + (size_t)b * rw, *d = def + (size_t)b * rw;
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr && !bs_get(d, in->a[k].reg))
					bs_set(u, in->a[k].reg);
			if (in->sret != IR_NONE && in->sret < nr && !bs_get(d, in->sret))
				bs_set(u, in->sret);
			if (in->dst != IR_NONE && in->dst < nr)
				bs_set(d, in->dst);
		}
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = nb; b-- > 0;) {
			const struct ir_block *bb = &f->blocks[b];
			uint64_t *l = li + (size_t)b * rw;
			const uint64_t *u = use + (size_t)b * rw, *d = def + (size_t)b * rw;
			for (uint32_t w = 0; w < rw; w++) {
				uint64_t o = 0;
				if (bb->n) {
					const struct ir_insn *t = &bb->ins[bb->n - 1];
					for (uint32_t k = 0; k < t->nsucc; k++)
						if (t->succ[k] < nb)
							o |= li[(size_t)t->succ[k] * rw + w];
				}
				uint64_t nv = u[w] | (o & ~d[w]);
				if (nv != l[w]) {
					l[w] = nv;
					changed = 1;
				}
			}
		}
	}
	/* what crosses into F: renamed there */
	uint32_t *ren = arena_alloc(&tmp, (nr + 1u) * sizeof *ren);
	uint32_t nnew = 0;
	for (uint32_t v = 0; v < nr; v++) {
		ren[v] = UINT32_MAX;
		for (uint32_t b = 0; b < nb && ren[v] == UINT32_MAX; b++)
			if (tgt[b] && bs_get(li + (size_t)b * rw, v))
				ren[v] = nr + nnew++;
	}
	if (nr + nnew > IR_MAX_REGS) {
		arena_free(&tmp);
		return NULL;
	}

	/* the new function: f's blocks in order, a landing before each target */
	arena *a = C->a;
	struct ir_func *g = arena_alloc(a, sizeof *g);
	*g = *f;
	g->nregs = g->capregs = nr + nnew;
	g->regs = arena_alloc(a, (g->nregs + 1u) * sizeof *g->regs);
	memcpy(g->regs, f->regs, nr * sizeof *g->regs);
	for (uint32_t v = 0; v < nr; v++)
		if (ren[v] != UINT32_MAX)
			g->regs[ren[v]] = f->regs[v];
	g->nblocks = g->capblocks = nb + nland;
	g->blocks = arena_alloc(a, (g->nblocks + 1u) * sizeof *g->blocks);
	uint32_t *nw = arena_alloc(&tmp, (nb + 1u) * sizeof *nw);
	for (uint32_t b = 0, at = 0; b < nb; b++) {
		at += tgt[b];
		nw[b] = at++;
	}
	uint8_t *gr = arena_alloc(a, g->nblocks + 1u);
	memset(gr, 0, g->nblocks + 1u);
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *ob = &f->blocks[b];
		struct ir_block *nbk = &g->blocks[nw[b]];
		nbk->n = nbk->cap = r[b] || fr[b] ? ob->n : 0;   /* what nothing reaches (a copied tail): empty */
		nbk->ins = arena_alloc(a, (ob->n + 1u) * sizeof *nbk->ins);
		gr[nw[b]] = r[b];
		for (uint32_t i = 0; i < nbk->n; i++) {
			struct ir_insn *in = &nbk->ins[i];
			*in = ob->ins[i];
			if (in->nsucc) {
				in->succ = arena_alloc(a, in->nsucc * sizeof *in->succ);
				for (uint32_t k = 0; k < in->nsucc; k++) {
					uint32_t s = ob->ins[i].succ[k];
					in->succ[k] = s >= nb ? s : r[b] && tgt[s] ? nw[s] - 1u : nw[s];
				}
			}
			if (r[b])
				continue;
			/* F: v read and written as v' */
			if (in->n) {
				struct ir_opnd *ops = arena_alloc(a, in->n * sizeof *ops);
				memcpy(ops, ob->ins[i].a, in->n * sizeof *ops);
				for (uint32_t k = 0; k < in->n; k++)
					if (ops[k].kind == IRO_REG && ops[k].reg < nr && ren[ops[k].reg] != UINT32_MAX)
						ops[k].reg = ren[ops[k].reg];
				in->a = ops;
			}
			if (in->dst != IR_NONE && in->dst < nr && ren[in->dst] != UINT32_MAX)
				in->dst = ren[in->dst];
			if (in->sret != IR_NONE && in->sret < nr && ren[in->sret] != UINT32_MAX)
				in->sret = ren[in->sret];
		}
		if (!tgt[b])
			continue;
		/* the landing: v' = copy v of each register live into b, br b */
		struct ir_block *lb = &g->blocks[nw[b] - 1u];
		const uint64_t *l = li + (size_t)b * rw;
		uint32_t nc = 0;
		for (uint32_t v = 0; v < nr; v++)
			nc += (uint32_t)bs_get(l, v);
		lb->n = lb->cap = nc + 1u;
		lb->ins = arena_alloc(a, (nc + 1u) * sizeof *lb->ins);
		memset(lb->ins, 0, (nc + 1u) * sizeof *lb->ins);
		span sp = ob->n ? ob->ins[0].sp : f->sp;
		uint32_t c = 0;
		for (uint32_t v = 0; v < nr; v++) {
			if (!bs_get(l, v))
				continue;
			struct ir_insn *in = &lb->ins[c++];
			in->op = IR_COPY;
			in->aux = A64_SW_COPY;
			in->dst = ren[v];
			in->n = 1;
			in->a = arena_alloc(a, sizeof *in->a);
			in->a[0].kind = IRO_REG;
			in->a[0].reg = v;
			in->a[0].imm = 0;
			in->sret = IR_NONE;
			in->sp = sp;
		}
		struct ir_insn *br = &lb->ins[c];
		br->op = IR_BR;
		br->dst = IR_NONE;
		br->sret = IR_NONE;
		br->nsucc = 1;
		br->succ = arena_alloc(a, sizeof *br->succ);
		br->succ[0] = nw[b];
		br->sp = sp;
	}
	arena_free(&tmp);
	*in_r = gr;
	return g;
}

static int sw_caller_saved(const struct a64_ctx *C, int fp, int x)
{
	if (fp)
		return x < 8 || x > 15;
	return x <= 17 || (x == 18 && !C->darwin_abi);
}

static int sw_loc_ok(const struct a64_ctx *C, const struct a64_loc *l)
{
	if (l->kind == A64L_NONE || l->kind == A64L_REMAT)
		return 1;
	if (l->kind != A64L_REG)
		return 0;
	if (!sw_caller_saved(C, is_fp_cls(l->cls), l->r[0]))
		return 0;
	return l->cls != A64C_PAIR || sw_caller_saved(C, 0, l->r[1]);
}

int a64_sw_ok(const struct a64_ctx *C, const struct ir_func *f, const struct a64_ra *ra, const uint8_t *in_r)
{
	for (uint32_t p = 0; p < f->nparams && p < f->nregs; p++)
		if (!sw_loc_ok(C, &ra->loc[p]))
			return 0;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		if (!in_r[b])
			continue;
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < f->nregs &&
				    !sw_loc_ok(C, &ra->loc[in->a[k].reg]))
					return 0;
			if (in->dst != IR_NONE && in->dst < f->nregs && !sw_loc_ok(C, &ra->loc[in->dst]))
				return 0;
			if (in->sret != IR_NONE && in->sret < f->nregs && !sw_loc_ok(C, &ra->loc[in->sret]))
				return 0;
		}
	}
	/* a loop's promoted values (promote_in_loops): in R only a constant,
	 * in a caller-saved register */
	for (uint32_t k = 0; k < ra->novr; k++) {
		const struct a64_ovr *o = &ra->ovr[k];
		int inside = o->pre < f->nblocks && in_r[o->pre];
		for (uint32_t b = 0; b < f->nblocks && !inside; b++)
			if (in_r[b] && o->start < ra->pos[b] + f->blocks[b].n && ra->pos[b] < o->end)
				inside = 1;
		if (!inside)
			continue;
		if (o->reg != UINT32_MAX && ra->loc[o->reg].kind != A64L_REMAT)
			return 0;
		if (!sw_caller_saved(C, o->fp, o->r[0]) || (o->reg != UINT32_MAX && ra->loc[o->reg].cls == A64C_PAIR &&
						       !sw_caller_saved(C, 0, o->r[1])))
			return 0;
	}
	return 1;
}
