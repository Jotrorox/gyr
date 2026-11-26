/* The x86-64 backend's linear-scan register allocator (docs/x64.md §4),
 * as a64_ra.c's:
 *   - GPRs: rsi, rdi, r8, r9 (caller-saved) and rbx, r12..r15
 *     (callee-saved); rax, rcx, rdx, r10 and r11 are the selection's
 *     scratch registers, rsp and rbp the frame's;
 *   - XMMs: xmm0..xmm12, all caller-saved in System V; xmm13..xmm15 are
 *     scratch.
 * An interval that crosses a call, a system call or a helper takes a
 * callee-saved GPR or the stack (a float or vector always the stack). A
 * fat reference (X64C_PAIR) takes two GPRs or a 16-byte slot. */

#include "x64_impl.h"
#include "arena.h"

#include <stdlib.h>
#include <string.h>

static uint32_t bs_words(uint32_t n)
{
	return (n + 63u) / 64u;
}

static int bs_get(const uint64_t *bs, uint32_t i)
{
	return (int)((bs[i / 64u] >> (i % 64u)) & 1u);
}

static void bs_set(uint64_t *bs, uint32_t i)
{
	bs[i / 64u] |= UINT64_C(1) << (i % 64u);
}

int x64_insn_clobbers(const struct x64_ctx *C, const struct ir_insn *in)
{
	switch (in->op) {
	case IR_CALL:
		return 1;
	case IR_MEMCPY:
	case IR_FILL:
	case IR_SET_LEN:
	case IR_SET_TAG:
		return C->check_roots && in->a[0].kind == IRO_REG;   /* __mote_root_check */
	case IR_STORE:
		return C->check_roots && in->space != IRS_IO && in->a[0].kind == IRO_REG;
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
		case IRI_SLEEP:
		case IRI_SPIN:
		case IRI_FITS:
		case IRI_AS_STR:
		case IRI_UNIT:
		case IRI_TEST_CASE:
		case IRI_TEST_VERDICT:
		case IRI_ROM_U16:
		case IRI_LDREX:
		case IRI_STREX:
		case IRI_SIMD:
			return 0;
		case IRI_ROOT_CHECK:
			return C->check_roots;
		case IRI_CLI:
		case IRI_SEI:
		case IRI_MASK:
		case IRI_UNMASK:
		case IRI_MASK_TO:
		case IRI_UNMASK_TO:
			return C->sigmask != 0;   /* __mote_sigmask (docs/host.md §16) */
		default:
			return 1;
		}
	default:
		return 0;
	}
}

static int operands_survive(const struct x64_ctx *C, const struct ir_insn *in)
{
	if (in->op == IR_STORE)
		return C->check_roots && in->space != IRS_IO && in->a[0].kind == IRO_REG;
	if (in->op == IR_MEMCPY || in->op == IR_FILL || in->op == IR_SET_LEN || in->op == IR_SET_TAG)
		return C->check_roots && in->a[0].kind == IRO_REG;
	return 0;
}

struct ra_iv {
	uint32_t reg;
	uint32_t start, end;
	uint8_t cls;
	uint8_t crosses_call;
	int8_t hint;
	uint64_t weight;
};

static int cmp_iv_start(const void *a, const void *b)
{
	const struct ra_iv *x = a, *y = b;
	if (x->start != y->start)
		return x->start < y->start ? -1 : 1;
	if (x->end != y->end)
		return x->end < y->end ? -1 : 1;
	return x->reg < y->reg ? -1 : x->reg > y->reg;
}

static uint32_t spill_size(uint8_t cls)
{
	return cls == X64C_V256 ? 32u : cls == X64C_PAIR || cls == X64C_V128 ? 16u : 8u;
}

static uint32_t alloc_spill(struct x64_ra *out, uint8_t cls)
{
	uint32_t sz = spill_size(cls);
	uint32_t off = x64_align_up(out->spill_bytes, sz);
	out->spill_bytes = off + sz;
	return off;
}

static int is_fp_cls(uint8_t cls)
{
	return cls == X64C_F32 || cls == X64C_F64 || cls == X64C_V128 || cls == X64C_V256;
}

static int pick_regs(uint32_t free_mask, const uint8_t *pool, uint32_t npool, int8_t hint,
		     uint32_t need, uint8_t picked[2])
{
	uint32_t got = 0, used = 0;
	if (hint >= 0 && need == 1) {
		for (uint32_t i = 0; i < npool; i++)
			if ((int)pool[i] == hint && ((free_mask >> hint) & 1u)) {
				picked[got++] = (uint8_t)hint;
				used |= 1u << (unsigned)hint;
				break;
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

static void linear_scan(struct x64_ra *out, struct ra_iv *ivs, uint32_t nivs, int fp, arena *tmp)
{
	if (!nivs)
		return;
	qsort(ivs, nivs, sizeof *ivs, cmp_iv_start);

	static const uint8_t gpr_all[] = {X64_RSI, X64_RDI, X64_R8, X64_R9,
					  X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15};
	static const uint8_t gpr_callee[] = {X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15};
	static const uint8_t xmm_all[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
	const uint8_t *all = fp ? xmm_all : gpr_all;
	uint32_t nall = fp ? (uint32_t)sizeof xmm_all : (uint32_t)sizeof gpr_all;
	const uint8_t *callee = gpr_callee;
	uint32_t ncallee = fp ? 0u : (uint32_t)sizeof gpr_callee;

	uint32_t free_mask = 0;
	for (uint32_t i = 0; i < nall; i++)
		free_mask |= 1u << all[i];
	uint32_t *active = arena_alloc(tmp, nivs * sizeof *active);
	uint32_t nactive = 0;

	for (uint32_t idx = 0; idx < nivs; idx++) {
		const struct ra_iv *cur = &ivs[idx];
		uint32_t na = 0;
		for (uint32_t a = 0; a < nactive; a++) {
			uint32_t ai = active[a];
			if (ivs[ai].end <= cur->start) {
				const struct x64_loc *al = &out->loc[ivs[ai].reg];
				if (al->kind == X64L_REG) {
					free_mask |= 1u << al->r[0];
					if (al->cls == X64C_PAIR)
						free_mask |= 1u << al->r[1];
				}
			} else {
				active[na++] = ai;
			}
		}
		nactive = na;

		uint32_t need = cur->cls == X64C_PAIR ? 2u : 1u;
		const uint8_t *pool = cur->crosses_call ? callee : all;
		uint32_t npool = cur->crosses_call ? ncallee : nall;
		uint8_t picked[2] = {0, 0};
		struct x64_loc *loc = &out->loc[cur->reg];
		if (pick_regs(free_mask, pool, npool, cur->hint, need, picked)) {
			loc->kind = X64L_REG;
			loc->cls = cur->cls;
			loc->r[0] = picked[0];
			loc->r[1] = need == 2 ? picked[1] : 0;
			free_mask &= ~(1u << picked[0]);
			if (need == 2)
				free_mask &= ~(1u << picked[1]);
			active[nactive++] = idx;
			continue;
		}
		/* spill what weighs least (a64_ra.c) */
		int victim = -1;
		uint32_t far_end = cur->end;
		uint64_t least = cur->weight;
		for (uint32_t a = 0; a < nactive; a++) {
			uint32_t ai = active[a];
			if (ivs[ai].weight > least || (ivs[ai].weight == least && ivs[ai].end <= far_end))
				continue;
			const struct x64_loc *vl = &out->loc[ivs[ai].reg];
			if (vl->kind != X64L_REG)
				continue;
			uint32_t cand = free_mask | (1u << vl->r[0]);
			if (vl->cls == X64C_PAIR)
				cand |= 1u << vl->r[1];
			if (pick_regs(cand, pool, npool, cur->hint, need, picked)) {
				far_end = ivs[ai].end;
				least = ivs[ai].weight;
				victim = (int)a;
			}
		}
		if (victim >= 0) {
			uint32_t vi = active[victim];
			struct x64_loc *vl = &out->loc[ivs[vi].reg];
			free_mask |= 1u << vl->r[0];
			if (vl->cls == X64C_PAIR)
				free_mask |= 1u << vl->r[1];
			vl->kind = X64L_STACK;
			vl->off = alloc_spill(out, vl->cls);
			active[victim] = active[--nactive];
			pick_regs(free_mask, pool, npool, cur->hint, need, picked);
			loc->kind = X64L_REG;
			loc->cls = cur->cls;
			loc->r[0] = picked[0];
			loc->r[1] = need == 2 ? picked[1] : 0;
			free_mask &= ~(1u << picked[0]);
			if (need == 2)
				free_mask &= ~(1u << picked[1]);
			active[nactive++] = idx;
		} else {
			loc->kind = X64L_STACK;
			loc->cls = cur->cls;
			loc->off = alloc_spill(out, cur->cls);
		}
	}

	uint32_t callee_mask = 0;
	for (uint32_t i = 0; i < ncallee; i++)
		callee_mask |= 1u << callee[i];
	for (uint32_t i = 0; i < nivs && !fp; i++) {
		const struct x64_loc *loc = &out->loc[ivs[i].reg];
		if (loc->kind != X64L_REG)
			continue;
		uint32_t m = 1u << loc->r[0];
		if (loc->cls == X64C_PAIR)
			m |= 1u << loc->r[1];
		out->saved_gprs |= m & callee_mask;
	}
}

void x64_ra_run(struct x64_ctx *C, const struct ir_func *f, const struct x64_abi *abi,
		struct x64_ra *out)
{
	memset(out, 0, sizeof *out);
	uint32_t nr = f->nregs, nb = f->nblocks;
	out->loc = arena_alloc(C->a, (nr + 1) * sizeof *out->loc);
	memset(out->loc, 0, (nr + 1) * sizeof *out->loc);
	out->pos = arena_alloc(C->a, (nb + 1) * sizeof *out->pos);
	uint32_t total = 1;
	for (uint32_t b = 0; b < nb; b++) {
		out->pos[b] = total;
		total += f->blocks[b].n;
	}
	out->pos[nb] = total;
	if (!nr) {
		for (uint32_t b = 0; b < nb; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++)
				if (x64_insn_clobbers(C, &f->blocks[b].ins[i]))
					out->has_call = 1;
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
	uint64_t *survive = arena_alloc(&tmp, (size_t)rw * sizeof *survive);
	memset(survive, 0, (size_t)rw * sizeof *survive);

	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		uint64_t *ub = use_b + (size_t)b * rw, *db = def_b + (size_t)b * rw;
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			uint32_t p = out->pos[b] + i;
			int clob = x64_insn_clobbers(C, in);
			if (clob) {
				call_pos[ncalls++] = p;
				out->has_call = 1;
			}
			/* an aggregate result is stored through its address after the call */
			if (in->sret != IR_NONE && in->sret < nr && clob)
				bs_set(survive, in->sret);
			if (operands_survive(C, in))
				for (uint32_t k = 0; k < in->n; k++)
					if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
						bs_set(survive, in->a[k].reg);
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr && !bs_get(db, in->a[k].reg))
					bs_set(ub, in->a[k].reg);
			if (in->sret != IR_NONE && in->sret < nr && !bs_get(db, in->sret))
				bs_set(ub, in->sret);
			if (in->dst != IR_NONE && in->dst < nr)
				bs_set(db, in->dst);
		}
	}

	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = nb; b-- > 0;) {
			const struct ir_block *bb = &f->blocks[b];
			uint64_t *lo = live_out + (size_t)b * rw, *li = live_in + (size_t)b * rw;
			uint64_t *ub = use_b + (size_t)b * rw, *db = def_b + (size_t)b * rw;
			memset(lo, 0, rw * sizeof *lo);
			if (bb->n) {
				const struct ir_insn *term = &bb->ins[bb->n - 1];
				for (uint32_t k = 0; k < term->nsucc; k++)
					if (term->succ[k] < nb) {
						const uint64_t *sli = live_in + (size_t)term->succ[k] * rw;
						for (uint32_t w = 0; w < rw; w++)
							lo[w] |= sli[w];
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

	uint32_t *istart = arena_alloc(&tmp, nr * sizeof *istart);
	uint32_t *iend = arena_alloc(&tmp, nr * sizeof *iend);
	int8_t *hint = arena_alloc(&tmp, nr * sizeof *hint);
	for (uint32_t r = 0; r < nr; r++) {
		istart[r] = UINT32_MAX;
		iend[r] = 0;
		hint[r] = -1;
	}
	for (uint32_t p = 0; p < f->nparams && p < nr; p++) {
		if (x64_reg_class(f->regs[p].ty) == X64C_NONE)
			continue;
		istart[p] = 0;
		iend[p] = 0;
		if (p < abi->np && abi->reg[p] >= 0 && !abi->byval[p] && abi->cls[p] == X64C_GPR)
			hint[p] = abi->reg[p];
	}
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		uint32_t bstart = out->pos[b], bend = bstart + bb->n;
		const uint64_t *li = live_in + (size_t)b * rw, *lo = live_out + (size_t)b * rw;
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
			for (uint32_t k = 0; k <= in->n; k++) {
				uint32_t r = k < in->n ? (in->a[k].kind == IRO_REG ? in->a[k].reg : IR_NONE) : in->sret;
				if (r == IR_NONE || r >= nr)
					continue;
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
			}
		}
	}

	/* loop depth from the layout, then each register's weight */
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

	struct ra_iv *gpr = arena_alloc(&tmp, nr * sizeof *gpr);
	struct ra_iv *xmm = arena_alloc(&tmp, nr * sizeof *xmm);
	uint32_t ngpr = 0, nxmm = 0;
	for (uint32_t r = 0; r < nr; r++) {
		enum x64_rclass cls = x64_reg_class(f->regs[r].ty);
		out->loc[r].cls = (uint8_t)cls;
		if (cls == X64C_NONE || istart[r] == UINT32_MAX || (r < f->nparams && iend[r] == 0)) {
			out->loc[r].kind = X64L_NONE;
			continue;
		}
		int crosses = bs_get(survive, r);
		for (uint32_t c = 0; c < ncalls && !crosses; c++)
			crosses = istart[r] < call_pos[c] && call_pos[c] < iend[r];
		struct ra_iv iv = {r, istart[r], iend[r], (uint8_t)cls, (uint8_t)crosses, hint[r], weight[r]};
		if (is_fp_cls((uint8_t)cls))
			xmm[nxmm++] = iv;
		else
			gpr[ngpr++] = iv;
	}
	linear_scan(out, gpr, ngpr, 0, &tmp);
	linear_scan(out, xmm, nxmm, 1, &tmp);
	out->spill_bytes = x64_align_up(out->spill_bytes, 16u);
	arena_free(&tmp);
}
