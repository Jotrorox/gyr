/* The x86-64 backend's linear-scan register allocator with lifetime holes
 * (docs/x64.md §4):
 *   - GPRs: rsi, rdi, r8, r9, rcx, rdx, r10 (caller-saved) and rbx,
 *     r12..r15 (callee-saved); rax and r11 are the selection's scratch
 *     registers, rsp and rbp the frame's; rcx, rdx and r10 only where no
 *     instruction's code writes them (x64_insn_scratch);
 *   - XMMs: xmm0..xmm12, all caller-saved in System V; xmm13..xmm15 are
 *     scratch.
 * An interval that crosses a call, a system call or a helper takes a
 * callee-saved GPR or the stack (a float or vector always the stack). A
 * fat reference (X64C_PAIR) takes two GPRs or a 16-byte slot. A slot's
 * address (and a constant offset from one) takes no register. */

#include "x64_impl.h"
#include "arena.h"

#include <assert.h>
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

/* A live range: the gaps [s, e) between positions it holds its register
 * over, s where it is written (or live into a block), e where it is last
 * read (or the next block's start when live out); a write never read
 * holds the gap after it. */
struct ra_seg {
	uint32_t s, e;
};

struct ra_iv {
	uint32_t reg;
	uint32_t start, end;   /* its first segment's s, its last one's e */
	uint8_t cls;
	uint8_t crosses_call;
	int8_t hint;
	uint64_t weight;
	uint32_t deny;   /* of rcx, rdx, r10: those some position of the interval overwrites */
	uint32_t like;   /* a register whose location to take when free (IR_NONE: none) */
	uint32_t seg0, nseg;   /* its segments, in order, in the scan's table */
	uint32_t span;         /* the gaps they cover */
	uint32_t cursor;       /* the scan's place among them */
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

/* What keeping iv in a register is worth: its reads and writes (8 to the
 * power of the loop depth each) over the logarithm of the gaps it holds,
 * so that a long interval read now and then yields to the short ones
 * inside it, but one read often keeps its register */
static double worth(const struct ra_iv *iv)
{
	uint32_t b = 1;
	for (uint32_t l = iv->span; l > 1u; l >>= 1)
		b++;
	return (double)iv->weight / (double)b;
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

/* 1 when iv holds its register over the gap after p (its cursor moved up
 * to the segment that may hold p; p never goes back) */
static int iv_covers(struct ra_iv *iv, const struct ra_seg *seg, uint32_t p)
{
	while (iv->cursor < iv->nseg && seg[iv->seg0 + iv->cursor].e <= p)
		iv->cursor++;
	return iv->cursor < iv->nseg && seg[iv->seg0 + iv->cursor].s <= p;
}

/* 1 when a and b hold their registers over a common gap, from their
 * cursors on (what is behind the scan cannot meet what starts now) */
static int iv_meet(const struct ra_iv *a, const struct ra_iv *b, const struct ra_seg *seg)
{
	uint32_t i = a->cursor, j = b->cursor;
	while (i < a->nseg && j < b->nseg) {
		const struct ra_seg *x = &seg[a->seg0 + i], *y = &seg[b->seg0 + j];
		if (x->s < y->e && y->s < x->e)
			return 1;
		if (x->e <= y->e)
			i++;
		else
			j++;
	}
	return 0;
}

static uint32_t loc_mask(const struct x64_loc *l)
{
	if (l->kind != X64L_REG)
		return 0;
	return (1u << l->r[0]) | (l->cls == X64C_PAIR ? 1u << l->r[1] : 0u);
}

/* The registers cur cannot take: those of the active intervals, and those
 * of the inactive ones it meets (all but `skip`'s, -1 none) */
static uint32_t taken(const struct x64_ra *out, const struct ra_iv *ivs, const struct ra_iv *cur,
		      const uint32_t *active, uint32_t nactive, const uint32_t *inactive,
		      uint32_t ninactive, int64_t skip, const struct ra_seg *seg)
{
	uint32_t m = 0;
	for (uint32_t a = 0; a < nactive; a++)
		if ((int64_t)active[a] != skip)
			m |= loc_mask(&out->loc[ivs[active[a]].reg]);
	for (uint32_t a = 0; a < ninactive; a++) {
		if ((int64_t)inactive[a] == skip)
			continue;
		const struct ra_iv *v = &ivs[inactive[a]];
		uint32_t vm = loc_mask(&out->loc[v->reg]);
		if (vm & ~m && iv_meet(cur, v, seg))
			m |= vm;
	}
	return m;
}

/* Linear scan with lifetime holes (docs/x64.md §4): an interval in a hole
 * keeps its register for later and lends it to whatever fits in the hole. */
static void linear_scan(struct x64_ra *out, struct ra_iv *ivs, uint32_t nivs, int fp,
			const struct ra_seg *seg, arena *tmp)
{
	if (!nivs)
		return;
	qsort(ivs, nivs, sizeof *ivs, cmp_iv_start);

	static const uint8_t gpr_all[] = {X64_RSI, X64_RDI, X64_R8, X64_R9, X64_RCX, X64_RDX, X64_R10,
					  X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15};
	static const uint8_t gpr_callee[] = {X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15};
	static const uint8_t xmm_all[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
	const uint8_t *all = fp ? xmm_all : gpr_all;
	uint32_t nall = fp ? (uint32_t)sizeof xmm_all : (uint32_t)sizeof gpr_all;
	const uint8_t *callee = gpr_callee;
	uint32_t ncallee = fp ? 0u : (uint32_t)sizeof gpr_callee;

	/* active: holding its register at the current start; inactive: in a hole */
	uint32_t *active = arena_alloc(tmp, nivs * sizeof *active);
	uint32_t *inactive = arena_alloc(tmp, nivs * sizeof *inactive);
	uint32_t nactive = 0, ninactive = 0;

	for (uint32_t idx = 0; idx < nivs; idx++) {
		struct ra_iv *cur = &ivs[idx];
		uint32_t p = cur->start;
		/* the lists again: what ended goes, what entered a hole or left one
		 * changes list */
		uint32_t na = 0, ni = 0, nall_i = ninactive;
		for (uint32_t a = 0; a < nactive; a++) {
			uint32_t ai = active[a];
			if (ivs[ai].end <= p)
				continue;
			if (iv_covers(&ivs[ai], seg, p))
				active[na++] = ai;
			else
				inactive[nall_i++] = ai;
		}
		for (uint32_t a = 0; a < nall_i; a++) {
			uint32_t ai = inactive[a];
			if (ivs[ai].end <= p)
				continue;
			if (iv_covers(&ivs[ai], seg, p))
				active[na++] = ai;
			else
				inactive[ni++] = ai;
		}
		nactive = na;
		ninactive = ni;
		cur->cursor = 0;

		uint32_t need = cur->cls == X64C_PAIR ? 2u : 1u;
		const uint8_t *pool = cur->crosses_call ? callee : all;
		uint32_t npool = cur->crosses_call ? ncallee : nall;
		uint8_t picked[2] = {0, 0};
		struct x64_loc *loc = &out->loc[cur->reg];
		uint32_t allow = ~cur->deny;
		int8_t hint = cur->hint;
		if (hint < 0 && cur->like != IR_NONE && out->loc[cur->like].kind == X64L_REG &&
		    out->loc[cur->like].cls != X64C_PAIR && need == 1)
			hint = (int8_t)out->loc[cur->like].r[0];
		uint32_t busy = taken(out, ivs, cur, active, nactive, inactive, ninactive, -1, seg);
		if (pick_regs(~busy & allow, pool, npool, hint, need, picked)) {
			loc->kind = X64L_REG;
			loc->cls = cur->cls;
			loc->r[0] = picked[0];
			loc->r[1] = need == 2 ? picked[1] : 0;
			active[nactive++] = idx;
			continue;
		}
		/* spill what is worth least, of cur and of what holds a register
		 * cur could take: an active interval, or an inactive one cur meets */
		int victim = -1, vin = 0;
		double least = worth(cur);
		uint32_t far_end = cur->end;
		for (int list = 0; list < 2; list++) {
			const uint32_t *L = list ? inactive : active;
			uint32_t nl = list ? ninactive : nactive;
			for (uint32_t a = 0; a < nl; a++) {
				const struct ra_iv *v = &ivs[L[a]];
				if (out->loc[v->reg].kind != X64L_REG)
					continue;
				double dv = worth(v);
				if (dv > least || (dv == least && v->end <= far_end))
					continue;
				if (list && !iv_meet(cur, v, seg))
					continue;
				uint32_t still = taken(out, ivs, cur, active, nactive, inactive, ninactive,
						       (int64_t)L[a], seg);
				if (pick_regs(~still & allow, pool, npool, hint, need, picked)) {
					least = dv;
					far_end = v->end;
					victim = (int)a;
					vin = list;
				}
			}
		}
		if (victim >= 0) {
			uint32_t *L = vin ? inactive : active;
			struct x64_loc *vl = &out->loc[ivs[L[victim]].reg];
			vl->kind = X64L_STACK;
			vl->off = alloc_spill(out, vl->cls);
			if (vin)
				inactive[victim] = inactive[--ninactive];
			else
				active[victim] = active[--nactive];
			busy = taken(out, ivs, cur, active, nactive, inactive, ninactive, -1, seg);
			int ok = pick_regs(~busy & allow, pool, npool, hint, need, picked);
			assert(ok);
			(void)ok;
			loc->kind = X64L_REG;
			loc->cls = cur->cls;
			loc->r[0] = picked[0];
			loc->r[1] = need == 2 ? picked[1] : 0;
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
	for (uint32_t i = 0; i < nivs && !fp; i++)
		out->saved_gprs |= loc_mask(&out->loc[ivs[i].reg]) & callee_mask;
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
	/* per extra register, the positions up to p whose code overwrites it
	 * (x64_insn_scratch; the entry, position 0, all three) */
	static const uint8_t extra[3] = {X64_RCX, X64_RDX, X64_R10};
	uint32_t *ccnt[3];
	for (int k = 0; k < 3; k++) {
		ccnt[k] = arena_alloc(&tmp, (total + 1) * sizeof *ccnt[k]);
		memset(ccnt[k], 0, (total + 1) * sizeof *ccnt[k]);
		ccnt[k][0] = 1;
	}
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			uint32_t p = out->pos[b] + i;
			uint32_t m = x64_insn_scratch(C, f, &f->blocks[b], i);
			for (int k = 0; k < 3; k++)
				ccnt[k][p] = ((m >> extra[k]) & 1u);
		}
	for (uint32_t p = 1; p <= total; p++)
		for (int k = 0; k < 3; k++)
			ccnt[k][p] += ccnt[k][p - 1];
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
	/* the result of a two-operand form (and of a copy) likes its first
	 * operand's register: when that operand ends there, no move */
	uint32_t *like = arena_alloc(&tmp, nr * sizeof *like);
	for (uint32_t r = 0; r < nr; r++)
		like[r] = IR_NONE;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst == IR_NONE || in->dst >= nr || in->n < 1 || in->a[0].kind != IRO_REG ||
			    in->a[0].reg >= nr)
				continue;
			switch (in->op) {
			case IR_COPY: case IR_CAST: case IR_ADD: case IR_SUB: case IR_MUL: case IR_AND:
			case IR_OR: case IR_XOR: case IR_SHL: case IR_SHR: case IR_NEG: case IR_NOT:
				if (like[in->dst] == IR_NONE)
					like[in->dst] = in->a[0].reg;
				break;
			default:
				break;
			}
		}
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

	/* each register's segments (struct ra_seg): per block, from its
	 * start (live in) or the first write to the next block's start (live
	 * out) or the last read; a block's segment joins the one before when
	 * they touch */
	uint32_t *first = arena_alloc(&tmp, nr * sizeof *first);
	uint32_t *last = arena_alloc(&tmp, nr * sizeof *last);
	uint32_t *stamp = arena_alloc(&tmp, nr * sizeof *stamp);
	uint32_t *nsegs = arena_alloc(&tmp, nr * sizeof *nsegs);
	uint32_t *segat = arena_alloc(&tmp, (nr + 1) * sizeof *segat);
	memset(stamp, 0, nr * sizeof *stamp);
	memset(nsegs, 0, nr * sizeof *nsegs);
	struct ra_seg *seg = NULL;
	uint32_t *segfill = arena_alloc(&tmp, nr * sizeof *segfill);
	uint32_t *prev_e = arena_alloc(&tmp, nr * sizeof *prev_e);
	for (int pass = 0; pass < 2; pass++) {
		if (pass == 1) {
			uint32_t tot = 0;
			for (uint32_t r = 0; r < nr; r++) {
				segat[r] = tot;
				tot += nsegs[r];
			}
			segat[nr] = tot;
			seg = arena_alloc(&tmp, (tot + 1) * sizeof *seg);
			memset(segfill, 0, nr * sizeof *segfill);
		}
		for (uint32_t r = 0; r < nr; r++)
			prev_e[r] = UINT32_MAX;
		/* the parameters: written at 0 */
		for (uint32_t p = 0; p < f->nparams && p < nr; p++) {
			if (istart[p] != 0)
				continue;
			if (pass == 0)
				nsegs[p]++;
			else
				seg[segat[p] + segfill[p]++] = (struct ra_seg){0, 1};
			prev_e[p] = 1;
		}
		for (uint32_t b = 0; b < nb; b++) {
			const struct ir_block *bb = &f->blocks[b];
			uint32_t bstart = out->pos[b], bend = bstart + bb->n;
			uint32_t mark = 2u * (b + 1u) + (uint32_t)pass * 2u * (nb + 1u);
			const uint64_t *li = live_in + (size_t)b * rw, *lo = live_out + (size_t)b * rw;
			for (uint32_t i = 0; i < bb->n; i++) {
				const struct ir_insn *in = &bb->ins[i];
				uint32_t p = bstart + i;
				for (uint32_t k = 0; k <= in->n + 1u; k++) {
					uint32_t r = k < in->n ? (in->a[k].kind == IRO_REG ? in->a[k].reg : IR_NONE)
						: k == in->n ? in->sret : in->dst;
					if (r == IR_NONE || r >= nr)
						continue;
					if (stamp[r] != mark) {
						stamp[r] = mark;
						first[r] = p;
					}
					last[r] = p;
				}
			}
			for (uint32_t r = 0; r < nr; r++) {
				int in_ = bs_get(li, r), out_ = bs_get(lo, r), touched = stamp[r] == mark;
				if (!in_ && !out_ && !touched)
					continue;
				uint32_t ss = in_ || !touched ? bstart : first[r];
				uint32_t ee = out_ ? (bend > bstart ? bend : bstart + 1u) : touched ? last[r] : bstart;
				if (ee <= ss)
					ee = ss + 1u;   /* a write never read holds the gap after it */
				if (prev_e[r] != UINT32_MAX && prev_e[r] >= ss) {
					if (ee > prev_e[r]) {
						if (pass == 1)
							seg[segat[r] + segfill[r] - 1u].e = ee;
						prev_e[r] = ee;
					}
					continue;
				}
				if (pass == 0)
					nsegs[r]++;
				else
					seg[segat[r] + segfill[r]++] = (struct ra_seg){ss, ee};
				prev_e[r] = ee;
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

	/* a register whose one definition is a slot's address takes no
	 * register: each use is that address again, folded into its access
	 * as [rsp + disp] or made by a lea (docs/x64.md §4) */
	uint32_t *ndefs = arena_alloc(&tmp, nr * sizeof *ndefs);
	uint32_t *frame_slot = arena_alloc(&tmp, nr * sizeof *frame_slot);
	memset(ndefs, 0, nr * sizeof *ndefs);
	for (uint32_t r = 0; r < nr; r++)
		frame_slot[r] = UINT32_MAX;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst == IR_NONE || in->dst >= nr)
				continue;
			ndefs[in->dst]++;
			if (in->op == IR_ADDR)
				frame_slot[in->dst] = in->k;
		}
	/* and a field or constant element of such an address: the slot and an
	 * offset in it, to a fixed point (a definition need not come first) */
	int32_t *frame_disp = arena_alloc(&tmp, nr * sizeof *frame_disp);
	memset(frame_disp, 0, nr * sizeof *frame_disp);
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < nb; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				int64_t off;
				if (in->dst == IR_NONE || in->dst >= nr || ndefs[in->dst] != 1 ||
				    frame_slot[in->dst] != UINT32_MAX || in->dst < f->nparams ||
				    (in->op != IR_ELEM && in->op != IR_FIELD && in->op != IR_PAYLOAD) ||
				    in->a[0].kind != IRO_REG || in->a[0].reg >= nr || in->a[0].reg < f->nparams ||
				    ndefs[in->a[0].reg] != 1 || frame_slot[in->a[0].reg] == UINT32_MAX ||
				    !x64_addr_const(f, in, &off))
					continue;
				off += frame_disp[in->a[0].reg];
				if (off < 0 || off > INT32_MAX / 2)
					continue;
				frame_slot[in->dst] = frame_slot[in->a[0].reg];
				frame_disp[in->dst] = (int32_t)off;
				changed = 1;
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
		if (r >= f->nparams && ndefs[r] == 1 && frame_slot[r] != UINT32_MAX && cls == X64C_GPR) {
			out->loc[r].kind = X64L_FRAME;
			out->loc[r].off = frame_slot[r];
			out->loc[r].disp = frame_disp[r];
			continue;
		}
		int crosses = bs_get(survive, r);
		for (uint32_t c = 0; c < ncalls && !crosses; c++)
			crosses = istart[r] < call_pos[c] && call_pos[c] < iend[r];
		/* from three positions before its start: the selection writes the
		 * result of what it folds into an element, its field, the load and
		 * the operation that reads it at the first (x64_insn_scratch) */
		uint32_t deny = 0, from = istart[r] > 3u ? istart[r] - 3u : 0u;
		for (int k = 0; k < 3 && !is_fp_cls((uint8_t)cls); k++) {
			uint32_t e = iend[r] < total ? iend[r] : total;
			uint32_t before = from ? ccnt[k][from - 1u] : 0u;
			if (ccnt[k][e] != before)
				deny |= 1u << extra[k];
		}
		struct ra_iv iv = {r, istart[r], iend[r], (uint8_t)cls, (uint8_t)crosses, hint[r], weight[r],
				   deny, like[r], segat[r], segfill[r], 0, 0};
		if (!iv.nseg)
			continue;   /* unreachable: a register with an interval has a segment */
		iv.start = seg[iv.seg0].s;
		iv.end = seg[iv.seg0 + iv.nseg - 1u].e;
		for (uint32_t k = 0; k < iv.nseg; k++)
			iv.span += seg[iv.seg0 + k].e - seg[iv.seg0 + k].s;
		if (is_fp_cls((uint8_t)cls))
			xmm[nxmm++] = iv;
		else
			gpr[ngpr++] = iv;
	}
	linear_scan(out, gpr, ngpr, 0, seg, &tmp);
	linear_scan(out, xmm, nxmm, 1, seg, &tmp);
	out->spill_bytes = x64_align_up(out->spill_bytes, 16u);
	arena_free(&tmp);
}
