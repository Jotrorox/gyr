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
		return C->check_roots && in->a[0].kind == IRO_REG;   /* __gyr_root_check */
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
		case IRI_AES_ENC: case IRI_AES_DEC: case IRI_AES_FEEDBACK:
		case IRI_CRC32C64:
		case IRI_FSQRT:
		case IRI_AS_STR:
		case IRI_UNIT:
		case IRI_TEST_CASE: case IRI_TEST_CASE_WIDE:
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
			return C->sigmask != 0;   /* __gyr_sigmask (docs/host.md §16) */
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

/* A register and a block (or a loop) */
struct ra_pair {
	uint32_t r, b;
};

#define XPAIR_MAX 65536u   /* (register, block) pairs live across a call, per function */
#define HOLE_MAX  8192u    /* (register, loop) holes punched, per function */
/* holes in a loop whose peak of live general values is within this many of
 * the registers or over them, as many as that (a linear scan is no perfect
 * packing: SHA-256's rounds kept three of their eight words spilled with none) */
#define HOLE_MARGIN 4u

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
/* The GPRs the allocator hands out, caller-saved first; rbp last when it
 * is no frame pointer (X64_KEEPS_FP). */
static const uint8_t gpr_pool[] = {X64_RSI, X64_RDI, X64_R8, X64_R9, X64_RCX, X64_RDX, X64_R10,
				   X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15, X64_RBP};

static uint32_t gpr_pool_n(const struct x64_ctx *C)
{
	return (uint32_t)sizeof gpr_pool - (X64_KEEPS_FP(C) ? 1u : 0u);
}

static void linear_scan(const struct x64_ctx *C, struct x64_ra *out, struct ra_iv *ivs, uint32_t nivs,
			int fp, const struct ra_seg *seg, arena *tmp)
{
	if (!nivs)
		return;
	qsort(ivs, nivs, sizeof *ivs, cmp_iv_start);

	static const uint8_t xmm_all[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
	const uint8_t *all = fp ? xmm_all : gpr_pool;
	uint32_t nall = fp ? (uint32_t)sizeof xmm_all : gpr_pool_n(C);
	const uint8_t *callee = gpr_pool + 7;
	uint32_t ncallee = fp ? 0u : gpr_pool_n(C) - 7u;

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

/* ---- The control flow graph: predecessors and dominators ---------------------- */

/* f's predecessors as one table and its immediate dominators (UINT32_MAX:
 * unreachable), by Cooper, Harvey and Kennedy's iteration over the reverse
 * postorder (the postorder by an explicit stack), in a. */
void x64_cfg_build(arena *a, const struct ir_func *f, struct x64_cfg *g)
{
	uint32_t nb = f->nblocks;
	g->nb = nb;
	uint32_t *rpo = arena_alloc(a, (nb + 1u) * sizeof *rpo), *order = arena_alloc(a, (nb + 1u) * sizeof *order);
	uint32_t *idom = arena_alloc(a, (nb + 1u) * sizeof *idom), *stk = arena_alloc(a, (nb + 1u) * sizeof *stk);
	uint32_t *kid = arena_alloc(a, (nb + 1u) * sizeof *kid);
	uint8_t *seen = arena_alloc(a, nb + 1u);
	memset(seen, 0, nb + 1u);
	uint32_t sp = 0, npo = 0;
	if (nb) {
		stk[sp] = 0;
		kid[sp++] = 0;
		seen[0] = 1;
	}
	while (sp) {
		uint32_t b = stk[sp - 1u];
		const struct ir_block *bb = &f->blocks[b];
		const struct ir_insn *t = bb->n ? &bb->ins[bb->n - 1u] : NULL;
		uint32_t ns = t ? t->nsucc : 0u;
		if (kid[sp - 1u] < ns) {
			uint32_t s = t->succ[kid[sp - 1u]++];
			if (s < nb && !seen[s]) {
				seen[s] = 1;
				stk[sp] = s;
				kid[sp++] = 0;
			}
			continue;
		}
		order[npo++] = b;
		sp--;
	}
	for (uint32_t b = 0; b < nb; b++)
		rpo[b] = UINT32_MAX;
	for (uint32_t k = 0; k < npo; k++)
		rpo[order[npo - 1u - k]] = k;
	uint32_t *pstart = arena_alloc(a, (nb + 1u) * sizeof *pstart), npreds = 0;
	memset(pstart, 0, (nb + 1u) * sizeof *pstart);
	for (uint32_t p = 0; p < nb; p++) {
		const struct ir_block *pb = &f->blocks[p];
		const struct ir_insn *t = pb->n ? &pb->ins[pb->n - 1u] : NULL;
		for (uint32_t j = 0; t && j < t->nsucc; j++)
			if (t->succ[j] < nb) {
				pstart[t->succ[j] + 1u]++;
				npreds++;
			}
	}
	for (uint32_t b = 0; b < nb; b++)
		pstart[b + 1u] += pstart[b];
	uint32_t *pred = arena_alloc(a, (npreds + 1u) * sizeof *pred);
	uint32_t *pfill = arena_alloc(a, (nb + 1u) * sizeof *pfill);
	memcpy(pfill, pstart, nb * sizeof *pfill);
	for (uint32_t p = 0; p < nb; p++) {
		const struct ir_block *pb = &f->blocks[p];
		const struct ir_insn *t = pb->n ? &pb->ins[pb->n - 1u] : NULL;
		for (uint32_t j = 0; t && j < t->nsucc; j++)
			if (t->succ[j] < nb)
				pred[pfill[t->succ[j]]++] = p;
	}
	for (uint32_t b = 0; b < nb; b++)
		idom[b] = UINT32_MAX;
	if (nb)
		idom[0] = 0;
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t k = 1; k < npo; k++) {
			uint32_t b = order[npo - 1u - k], nd = UINT32_MAX;
			for (uint32_t q = pstart[b]; q < pstart[b + 1u]; q++) {
				uint32_t p = pred[q];
				if (idom[p] == UINT32_MAX)
					continue;
				if (nd == UINT32_MAX) {
					nd = p;
					continue;
				}
				uint32_t x = p, y = nd;
				while (x != y) {
					while (rpo[x] > rpo[y])
						x = idom[x];
					while (rpo[y] > rpo[x])
						y = idom[y];
				}
				nd = x;
			}
			if (nd != UINT32_MAX && idom[b] != nd) {
				idom[b] = nd;
				changed = 1;
			}
		}
	}
	g->idom = idom;
	g->pstart = pstart;
	g->pred = pred;
}

/* 1 when h dominates b (both reachable) */
int x64_dominates(const struct x64_cfg *g, uint32_t h, uint32_t b)
{
	if (h >= g->nb || b >= g->nb || g->idom[b] == UINT32_MAX || g->idom[h] == UINT32_MAX)
		return 0;
	while (b != h && b != 0)
		b = g->idom[b];
	return b == h;
}

/* ---- Spilled values kept in registers through a loop (docs/x64.md §4) --------- */

/* Whether the code selected for in reads and writes registers only through
 * val_reg, dst_val and store_gpr (so that a value kept in a register through
 * a loop is read from it and written to it and its slot), and calls nothing */
static int promo_simple(const struct x64_ctx *C, const struct ir_insn *in)
{
	if (x64_insn_clobbers(C, in))
		return 0;
	switch (in->op) {
	case IR_COPY: case IR_ADD: case IR_SUB: case IR_MUL: case IR_AND: case IR_OR: case IR_XOR:
	case IR_SHL: case IR_SHR: case IR_NEG: case IR_NOT: case IR_EQ: case IR_NE: case IR_LT:
	case IR_LE: case IR_GT: case IR_GE: case IR_CAST: case IR_ADDR: case IR_GLOBAL:
	case IR_FIELD: case IR_PAYLOAD: case IR_ELEM: case IR_LOAD: case IR_STORE: case IR_LEN:
	case IR_CHECK_ADD: case IR_CHECK_SUB: case IR_CHECK_MUL: case IR_CHECK_NEG:
	case IR_CHECK_SHIFT: case IR_CHECK_LT: case IR_CHECK_LE: case IR_BR: case IR_CBR: case IR_TRAP:
		return 1;
	case IR_DIV: case IR_REM: case IR_CHECK_DIV: case IR_MEMCPY: case IR_FILL: case IR_MKSLICE:
	case IR_GET_TAG: case IR_SET_TAG: case IR_SET_LEN: case IR_FIELD_RMW:
		return 1;
	case IR_INTRINSIC:   /* std.simd reads its addresses through x64_x_src (src/x64_simd.c) */
		return in->aux == IRI_SIMD;
	default:
		return 0;
	}
}

/* For each loop, over the blocks it holds outside the loops inside it,
 * when their code is all promo_simple (opt = "speed"): the general
 * registers no interval holds anywhere in those blocks (rcx, rdx and r10
 * where no instruction of them writes them) go to the spilled values they
 * read and write most, a pair taking two. There such a value is read from
 * its register and written to its register and its slot; each of the
 * blocks entered from elsewhere (the head, a block after an inner loop)
 * loads the registers from the slots on the way in. */
static void promote_loops(struct x64_ctx *C, const struct ir_func *f, struct x64_ra *out,
			  const struct ra_iv *ivs, uint32_t nivs, const struct ra_seg *seg,
			  uint32_t *const ccnt[3], uint32_t total, arena *tmp)
{
	uint32_t nb = f->nblocks, nr = f->nregs;
	if (nb < 2)
		return;
	struct x64_cfg cfg;
	x64_cfg_build(tmp, f, &cfg);
	/* the loops: a head per back edge's target, its body by the walk back
	 * from each back edge's source */
	uint32_t *lid = arena_alloc(tmp, nb * sizeof *lid);     /* block -> innermost loop so far */
	uint32_t *heads = arena_alloc(tmp, nb * sizeof *heads);
	uint32_t *stk = arena_alloc(tmp, (nb + 1u) * sizeof *stk);
	uint32_t *mark = arena_alloc(tmp, nb * sizeof *mark);
	uint32_t nheads = 0;
	for (uint32_t b = 0; b < nb; b++) {
		lid[b] = UINT32_MAX;
		mark[b] = UINT32_MAX;
	}
	uint8_t *is_head = arena_alloc(tmp, nb);
	memset(is_head, 0, nb);
	for (uint32_t t = 0; t < nb; t++) {
		const struct ir_block *tb = &f->blocks[t];
		if (!tb->n || cfg.idom[t] == UINT32_MAX)
			continue;
		const struct ir_insn *term = &tb->ins[tb->n - 1u];
		for (uint32_t j = 0; j < term->nsucc; j++) {
			uint32_t h = term->succ[j];
			if (h < nb && h != 0 && !is_head[h] && x64_dominates(&cfg, h, t)) {
				is_head[h] = 1;
				heads[nheads++] = h;
			}
		}
	}
	if (!nheads)
		return;
	uint32_t *body = arena_alloc(tmp, (nb + 1u) * sizeof *body);
	uint32_t *bstart = arena_alloc(tmp, (nheads + 1u) * sizeof *bstart);
	uint32_t *bodies = arena_alloc(tmp, ((size_t)nheads * nb + 1u) * sizeof *bodies);
	uint32_t nbody_all = 0;
	for (uint32_t k = 0; k < nheads; k++) {
		uint32_t h = heads[k], n = 0, sp = 0;
		bstart[k] = nbody_all;
		mark[h] = k;
		body[n++] = h;
		for (uint32_t q = cfg.pstart[h]; q < cfg.pstart[h + 1u]; q++) {
			uint32_t t = cfg.pred[q];
			if (x64_dominates(&cfg, h, t) && mark[t] != k) {
				mark[t] = k;
				body[n++] = t;
				stk[sp++] = t;
			}
		}
		while (sp) {
			uint32_t b = stk[--sp];
			for (uint32_t q = cfg.pstart[b]; q < cfg.pstart[b + 1u]; q++) {
				uint32_t p = cfg.pred[q];
				if (mark[p] != k && cfg.idom[p] != UINT32_MAX) {
					mark[p] = k;
					body[n++] = p;
					stk[sp++] = p;
				}
			}
		}
		for (uint32_t i = 0; i < n; i++)
			bodies[nbody_all++] = body[i];
	}
	bstart[nheads] = nbody_all;
	/* each block's innermost loop: the smallest body that holds it (natural
	 * loops nest or are apart) */
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t k = 0; k < nheads; k++) {
			uint32_t n = bstart[k + 1u] - bstart[k];
			for (uint32_t i = 0; i < n; i++) {
				uint32_t b = bodies[bstart[k] + i], o = lid[b];
				if (o == UINT32_MAX || bstart[o + 1u] - bstart[o] > n)
					lid[b] = k;
			}
		}

	/* which registers each block's gaps see held */
	uint32_t *held = arena_alloc(tmp, nb * sizeof *held);
	memset(held, 0, nb * sizeof *held);
	for (uint32_t i = 0; i < nivs; i++) {
		const struct ra_iv *iv = &ivs[i];
		const struct x64_loc *l = &out->loc[iv->reg];
		if (l->kind != X64L_REG || is_fp_cls(l->cls))
			continue;
		uint32_t m = (1u << l->r[0]) | (l->cls == X64C_PAIR ? 1u << l->r[1] : 0u);
		uint32_t b = 0;
		for (uint32_t k = 0; k < iv->nseg; k++) {
			const struct ra_seg *sg = &seg[iv->seg0 + k];
			while (b < nb && out->pos[b + 1u] <= sg->s)
				b++;
			for (uint32_t c = b; c < nb && out->pos[c] < sg->e; c++)
				if (out->pos[c + 1u] > sg->s || out->pos[c] == sg->s)
					held[c] |= m;
		}
	}

	const uint8_t *pool = gpr_pool;
	const uint32_t npool = gpr_pool_n(C), callee_mask = X64_CALLEE_MASK(C);
	static const uint8_t extra[3] = {X64_RCX, X64_RDX, X64_R10};
	uint32_t *cnt = arena_alloc(tmp, (nr + 1u) * sizeof *cnt);
	uint32_t *cand = arena_alloc(tmp, (nr + 1u) * sizeof *cand);
	out->ploop = arena_alloc(C->a, (nb + 1u) * sizeof *out->ploop);
	out->pentry = arena_alloc(C->a, nb + 1u);
	memset(out->pentry, 0, nb + 1u);
	for (uint32_t b = 0; b < nb; b++)
		out->ploop[b] = UINT32_MAX;
	out->loops = arena_alloc(C->a, (nheads + 1u) * sizeof *out->loops);
	out->promo = arena_alloc(C->a, ((size_t)nheads * 12u + 1u) * sizeof *out->promo);
	out->nloops = 0;
	uint32_t npromo = 0;
	for (uint32_t k = 0; k < nheads; k++) {
		/* the blocks this loop holds outside the loops inside it, but for
		 * those that lead into an inner loop or come out of one (run once
		 * per inner loop, not once per turn) */
		uint32_t n = 0, nall = bstart[k + 1u] - bstart[k];
		for (uint32_t i = 0; i < nall; i++)
			mark[bodies[bstart[k] + i]] = UINT32_MAX - 1u - k;
		for (uint32_t i = 0; i < nall; i++) {
			uint32_t b = bodies[bstart[k] + i];
			if (lid[b] != k)
				continue;
			int edge = 0;
			const struct ir_block *bb = &f->blocks[b];
			const struct ir_insn *t = bb->n ? &bb->ins[bb->n - 1u] : NULL;
			for (uint32_t j = 0; t && j < t->nsucc && !edge; j++)
				edge = t->succ[j] < nb && lid[t->succ[j]] != k && mark[t->succ[j]] == UINT32_MAX - 1u - k;
			for (uint32_t q = cfg.pstart[b]; q < cfg.pstart[b + 1u] && !edge; q++)
				edge = lid[cfg.pred[q]] != k && mark[cfg.pred[q]] == UINT32_MAX - 1u - k;
			if (!edge)
				body[n++] = b;
		}
		if (!n)
			continue;
		const uint32_t *B = body;
		int ok = 1;
		uint32_t busy = 0;
		memset(cnt, 0, nr * sizeof *cnt);
		for (uint32_t i = 0; i < n && ok; i++) {
			const struct ir_block *bb = &f->blocks[B[i]];
			busy |= held[B[i]];
			for (uint32_t j = 0; j < bb->n && ok; j++) {
				const struct ir_insn *in = &bb->ins[j];
				ok = promo_simple(C, in);
				for (uint32_t a = 0; a < in->n; a++)
					if (in->a[a].kind == IRO_REG && in->a[a].reg < nr)
						cnt[in->a[a].reg]++;
				if (in->dst != IR_NONE && in->dst < nr)
					cnt[in->dst]++;
			}
			/* rcx, rdx and r10 where some instruction of the loop writes them */
			uint32_t p0 = out->pos[B[i]], p1 = out->pos[B[i] + 1u];
			for (int e = 0; e < 3; e++) {
				uint32_t lo = p0 ? ccnt[e][p0 - 1u] : 0u;
				uint32_t hi = ccnt[e][p1 < total ? p1 : total];
				if (hi != lo)
					busy |= 1u << extra[e];
			}
		}
		if (!ok)
			continue;
		/* the spilled general values it reads and writes, most first */
		uint32_t nc = 0;
		for (uint32_t r = 0; r < nr; r++)
			if (cnt[r] && out->loc[r].kind == X64L_STACK &&
			    (out->loc[r].cls == X64C_GPR || out->loc[r].cls == X64C_PAIR))
				cand[nc++] = r;
		for (uint32_t i = 1; i < nc; i++)
			for (uint32_t j = i; j > 0 && cnt[cand[j]] > cnt[cand[j - 1u]]; j--) {
				uint32_t t = cand[j];
				cand[j] = cand[j - 1u];
				cand[j - 1u] = t;
			}
		uint32_t p0 = npromo;
		for (uint32_t i = 0; i < nc && npromo - p0 < 12u; i++) {
			uint32_t need = out->loc[cand[i]].cls == X64C_PAIR ? 2u : 1u;
			uint8_t got[2] = {0, 0};
			uint32_t ng = 0;
			for (uint32_t q = 0; q < npool && ng < need; q++)
				if (!((busy >> pool[q]) & 1u))
					got[ng++] = pool[q];
			if (ng < need)
				continue;
			for (uint32_t q = 0; q < need; q++) {
				busy |= 1u << got[q];
				out->saved_gprs |= callee_mask & (1u << got[q]);
			}
			out->promo[npromo++] = (struct x64_promo){cand[i], {got[0], got[1]}, 0};
		}
		/* then the constants no instruction can take as an immediate (more
		 * than 32 bits), each in a register of its own while any is free */
		for (uint32_t i = 0; i < n && npromo - p0 < 12u; i++) {
			const struct ir_block *bb = &f->blocks[B[i]];
			for (uint32_t j = 0; j < bb->n && npromo - p0 < 12u; j++) {
				const struct ir_insn *in = &bb->ins[j];
				for (uint32_t a = 0; a < in->n && npromo - p0 < 12u; a++) {
					if (in->a[a].kind != IRO_IMM || (in->a[a].imm >= INT32_MIN && in->a[a].imm <= INT32_MAX) ||
					    in->op == IR_DIV || in->op == IR_REM || in->op == IR_CHECK_DIV)
						continue;   /* a constant divisor stays one (its reciprocal) */
					/* of an 8-byte integer operation: the result's type, or a
					 * compare's other operand's */
					const struct type *ot = in->dst != IR_NONE && in->dst < nr ? f->regs[in->dst].ty : NULL;
					if (!ot || ot->kind == TY_BOOL) {
						ot = NULL;
						for (uint32_t o2 = 0; o2 < in->n && !ot; o2++)
							if (in->a[o2].kind == IRO_REG && in->a[o2].reg < nr)
								ot = f->regs[in->a[o2].reg].ty;
					}
					if (!ot || x64_reg_class(ot) != X64C_GPR || x64_scalar_size(ot) != 8)
						continue;
					int dup = 0;
					for (uint32_t q = p0; q < npromo && !dup; q++)
						dup = out->promo[q].reg == IR_NONE && out->promo[q].imm == in->a[a].imm;
					uint32_t q = 0;
					while (q < npool && ((busy >> pool[q]) & 1u))
						q++;
					if (dup || q == npool)
						continue;
					busy |= 1u << pool[q];
					out->saved_gprs |= callee_mask & (1u << pool[q]);
					out->promo[npromo++] = (struct x64_promo){IR_NONE, {pool[q], 0}, in->a[a].imm};
				}
			}
		}
		if (npromo == p0)
			continue;
		uint32_t L = out->nloops++;
		out->loops[L] = (struct x64_ploop){B[0], p0, npromo - p0};
		for (uint32_t i = 0; i < n; i++)
			out->ploop[B[i]] = L;
		/* the blocks entered from outside these: they load the registers */
		for (uint32_t i = 0; i < n; i++)
			for (uint32_t q = cfg.pstart[B[i]]; q < cfg.pstart[B[i] + 1u]; q++)
				if (out->ploop[cfg.pred[q]] != L || lid[cfg.pred[q]] != k)
					out->pentry[B[i]] = 1;
	}
}

/* ---- Byte loads combined (docs/x64.md §5) ----------------------------------------- */

static int comb_writes_memory(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_STORE: case IR_MEMCPY: case IR_FILL: case IR_CALL: case IR_INTRINSIC: case IR_SET_LEN:
	case IR_SET_TAG: case IR_FIELD_RMW:
		return 1;
	default:
		return 0;
	}
}

/* The or-trees of shifted byte loads from consecutive addresses (a word
 * read a byte at a time, little- or big-endian) as one load of 4 or 8
 * bytes (and a bswap): the or at the top records the address, every other
 * instruction of the tree (read once each) is left out. The base and the
 * index stay live up to the or (root_uses). */
static void combine_loads(struct x64_ctx *C, const struct ir_func *f, struct x64_ra *out, uint32_t total,
			  arena *tmp)
{
	uint32_t nr = f->nregs, nb = f->nblocks;
	uint32_t *ucount = arena_alloc(tmp, (nr + 1u) * sizeof *ucount);
	uint32_t *ndefs = arena_alloc(tmp, (nr + 1u) * sizeof *ndefs);
	uint32_t *defi = arena_alloc(tmp, (nr + 1u) * sizeof *defi);   /* position of its definition */
	memset(ucount, 0, (nr + 1u) * sizeof *ucount);
	memset(ndefs, 0, (nr + 1u) * sizeof *ndefs);
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < nr)
					ucount[in->a[k].reg]++;
			if (in->sret != IR_NONE && in->sret < nr)
				ucount[in->sret]++;
			if (in->dst != IR_NONE && in->dst < nr) {
				ndefs[in->dst]++;
				defi[in->dst] = out->pos[b] + i;
			}
		}
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		uint32_t p0 = out->pos[b];
		for (uint32_t ri = bb->n; ri-- > 0;) {
			const struct ir_insn *root = &bb->ins[ri];
			if (root->op != IR_OR || root->dst == IR_NONE || root->dst >= nr ||
			    (out->cskip && out->cskip[p0 + ri]))
				continue;
			const struct type *t = f->regs[root->dst].ty;
			if (!t || x64_is_float(t) || x64_reg_class(t) != X64C_GPR || x64_is_signed(t) ||
			    x64_is_endian_be(t) || (x64_scalar_size(t) != 4 && x64_scalar_size(t) != 8))
				continue;
			/* the tree: inner ors and shifts read once, defined in this block */
			uint32_t stk[16], nst = 0, nodes[32], nn = 0, leaf[8], lsh[8], nl = 0;
			int ok = 1;
			stk[nst++] = root->dst;
			while (nst && ok) {
				uint32_t r = stk[--nst];
				uint32_t sh = 0;
				const struct ir_insn *d = NULL;
				if (r < nr && ndefs[r] == 1 && defi[r] >= p0 && defi[r] < p0 + ri + 1u)
					d = &bb->ins[defi[r] - p0];
				if (d && d->op == IR_OR && (r == root->dst || ucount[r] == 1) && d->n == 2 &&
				    d->a[0].kind == IRO_REG && d->a[1].kind == IRO_REG && f->regs[r].ty == t) {
					if (nst + 2u > 16u || nn >= 32u) {
						ok = 0;
						break;
					}
					if (r != root->dst)
						nodes[nn++] = defi[r];
					stk[nst++] = d->a[0].reg;
					stk[nst++] = d->a[1].reg;
					continue;
				}
				if (d && d->op == IR_SHL && ucount[r] == 1 && d->a[0].kind == IRO_REG && d->a[1].kind == IRO_IMM &&
				    f->regs[r].ty == t) {
					sh = (uint32_t)d->a[1].imm;
					if (nn >= 32u) {
						ok = 0;
						break;
					}
					nodes[nn++] = defi[r];
					r = d->a[0].reg;
				}
				if (nl >= 8u) {
					ok = 0;
					break;
				}
				leaf[nl] = r;
				lsh[nl++] = sh;
			}
			if (!ok || (nl != 4u && nl != 8u) || (nl == 8u && x64_scalar_size(t) != 8))
				continue;
			/* each leaf: cast (read once) of a u8 load (read once) of an element
			 * (read once) of base[index + c] */
			uint32_t base = IR_NONE, idx = IR_NONE, first = UINT32_MAX;
			int64_t c[8];
			uint32_t skipn = nn, skip[32 + 8 * 4];
			memcpy(skip, nodes, nn * sizeof *nodes);
			for (uint32_t k = 0; k < nl && ok; k++) {
				uint32_t x = leaf[k];
				const struct ir_insn *cst = x < nr && ndefs[x] == 1 && ucount[x] == 1 && defi[x] >= p0 &&
					defi[x] < p0 + ri ? &bb->ins[defi[x] - p0] : NULL;
				if (!cst || cst->op != IR_CAST || cst->a[0].kind != IRO_REG) {
					ok = 0;
					break;
				}
				uint32_t y = cst->a[0].reg;
				const struct ir_insn *ld = y < nr && ndefs[y] == 1 && ucount[y] == 1 && defi[y] >= p0 &&
					defi[y] < defi[x] ? &bb->ins[defi[y] - p0] : NULL;
				const struct type *yt = y < nr ? f->regs[y].ty : NULL;
				if (!ld || ld->op != IR_LOAD || ld->space == IRS_IO || !yt || x64_scalar_size(yt) != 1 ||
				    x64_is_signed(yt) || yt->kind == TY_BOOL || ld->a[0].kind != IRO_REG) {
					ok = 0;
					break;
				}
				uint32_t e = ld->a[0].reg;
				const struct ir_insn *el = e < nr && ndefs[e] == 1 && ucount[e] == 1 && defi[e] >= p0 &&
					defi[e] < defi[y] ? &bb->ins[defi[e] - p0] : NULL;
				if (!el || el->op != IR_ELEM || el->a[0].kind != IRO_REG) {
					ok = 0;
					break;
				}
				const struct type *bt = el->a[0].reg < nr ? f->regs[el->a[0].reg].ty : NULL;
				const struct type *at = bt && (bt->kind == TY_REF || bt->kind == TY_PTR) ? bt->a : NULL;
				if (!at || at->kind != TY_ARRAY || at->sub == ARR_CAP || !at->a || type_layout(at->a) != 0 ||
				    at->a->size != 1) {
					ok = 0;
					break;
				}
				uint32_t ix = IR_NONE;
				int64_t cc = 0;
				if (el->a[1].kind == IRO_IMM) {
					cc = el->a[1].imm;
				} else {
					/* the index through adds of constants in this block */
					uint32_t r = el->a[1].reg, lim = defi[e];
					for (int hop = 0; hop < 4; hop++) {
						const struct ir_insn *ad = r < nr && ndefs[r] == 1 && defi[r] >= p0 && defi[r] < lim
							? &bb->ins[defi[r] - p0] : NULL;
						if (!ad || ad->op != IR_ADD || ad->a[0].kind != IRO_REG || ad->a[1].kind != IRO_IMM ||
						    ad->a[1].imm < 0 || ad->a[1].imm >= (1 << 20) || f->regs[r].ty != f->regs[ad->a[0].reg].ty)
							break;
						if (hop == 0 && ucount[r] == 1)
							skip[skipn++] = defi[r];
						cc += ad->a[1].imm;
						lim = defi[r];
						if (lim < first)
							first = lim;
						r = ad->a[0].reg;
					}
					ix = r;
				}
				if (k == 0) {
					base = el->a[0].reg;
					idx = ix;
				} else if (el->a[0].reg != base || ix != idx) {
					ok = 0;
					break;
				}
				c[k] = cc;
				skip[skipn++] = defi[x];
				skip[skipn++] = defi[y];
				skip[skipn++] = defi[e];
				if (defi[y] < first)
					first = defi[y];
			}
			if (!ok)
				continue;
			int64_t c0 = c[0];
			for (uint32_t k = 1; k < nl; k++)
				if (c[k] < c0)
					c0 = c[k];
			if (c0 < 0 || c0 > INT32_MAX / 2)
				continue;
			int le = 1, be = 1;
			uint32_t seen = 0;
			for (uint32_t k = 0; k < nl; k++) {
				int64_t j = c[k] - c0;
				if (j < 0 || j >= (int64_t)nl || (seen >> j) & 1u) {
					le = be = 0;
					break;
				}
				seen |= 1u << j;
				le &= lsh[k] == 8u * (uint32_t)j;
				be &= lsh[k] == 8u * (nl - 1u - (uint32_t)j);
			}
			if (!le && !be)
				continue;
			/* nothing stored, and neither base nor index written, from the first
			 * load to the or */
			for (uint32_t q = first - p0; q <= ri && ok; q++) {
				const struct ir_insn *in = &bb->ins[q];
				ok = !comb_writes_memory(in) && !(in->dst != IR_NONE && (in->dst == base || in->dst == idx));
			}
			if (!ok || base >= nr || (idx != IR_NONE && idx >= nr) || out->ncomb >= total)
				continue;
			if (!out->cskip) {
				out->cskip = arena_alloc(C->a, total + 1u);
				memset(out->cskip, 0, total + 1u);
				out->croot = arena_alloc(C->a, (total + 1u) * sizeof *out->croot);
				for (uint32_t q = 0; q <= total; q++)
					out->croot[q] = UINT32_MAX;
				out->comb = arena_alloc(C->a, (total + 1u) * sizeof *out->comb);
			}
			for (uint32_t q = 0; q < skipn; q++)
				out->cskip[skip[q]] = 1;
			out->croot[p0 + ri] = out->ncomb;
			out->comb[out->ncomb++] = (struct x64_comb){base, idx, (int32_t)c0, (uint8_t)nl, (uint8_t)!le, IR_NONE};
		}
	}
	if (C->check_roots)
		return;
	/* the stores of a value's bytes, (u8) (v >> 8k) to base[i + c + k] (or
	 * from the top byte down), 4 or 8 of them, each piece read once, with
	 * nothing else read or written in memory among them and neither v, base
	 * nor index written: one store of v (byte-swapped when big-endian) at
	 * the last of them */
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		uint32_t p0 = out->pos[b];
		for (uint32_t ri = bb->n; ri-- > 0;) {
			const struct ir_insn *st = &bb->ins[ri];
			if (st->op != IR_STORE || st->space == IRS_IO || (out->cskip && out->cskip[p0 + ri]) ||
			    (out->croot && out->croot[p0 + ri] != UINT32_MAX))
				continue;
			uint32_t need[48], nneed = 0, skip[48], nskip = 0, nst = 0, v = IR_NONE, base = IR_NONE,
				 idx = IR_NONE, lo = ri, deep = ri;
			int64_t c[8];
			uint32_t sh[8];
			int ok = 1;
			for (uint32_t q = ri + 1u; q-- > 0 && ok;) {
				const struct ir_insn *in = &bb->ins[q];
				int needed = 0;
				for (uint32_t k = 0; k < nneed && !needed; k++)
					needed = in->dst != IR_NONE && in->dst == need[k];
				if (in->op == IR_STORE && !needed && nst < 8u && in->space != IRS_IO &&
				    in->a[0].kind == IRO_REG && in->a[1].kind == IRO_REG &&
				    !(out->cskip && out->cskip[p0 + q])) {
					/* a member: (u8) value, address elem(base, index + c) */
					uint32_t w = in->a[1].reg, e = in->a[0].reg;
					const struct ir_insn *cst = w < nr && ndefs[w] == 1 && ucount[w] == 1 && defi[w] >= p0 &&
						defi[w] < p0 + q ? &bb->ins[defi[w] - p0] : NULL;
					const struct ir_insn *el = e < nr && ndefs[e] == 1 && ucount[e] == 1 && defi[e] >= p0 &&
						defi[e] < p0 + q ? &bb->ins[defi[e] - p0] : NULL;
					const struct type *wt = w < nr ? f->regs[w].ty : NULL;
					if (!cst || cst->op != IR_CAST || cst->a[0].kind != IRO_REG || !el || el->op != IR_ELEM ||
					    el->a[0].kind != IRO_REG || !wt || x64_scalar_size(wt) != 1 || wt->kind == TY_BOOL) {
						if (nst == 0) {
							ok = 0;
							break;
						}
						lo = q + 1u;
						break;
					}
					const struct type *bt = el->a[0].reg < nr ? f->regs[el->a[0].reg].ty : NULL;
					const struct type *at = bt && (bt->kind == TY_REF || bt->kind == TY_PTR) ? bt->a : NULL;
					if (!at || at->kind != TY_ARRAY || at->sub == ARR_CAP || !at->a || type_layout(at->a) != 0 ||
					    at->a->size != 1) {
						ok = 0;
						break;
					}
					/* A different word can immediately precede the run. Only
					 * skip its shift and index if this store joins the run. */
					uint32_t pending = nskip;
					uint32_t z = cst->a[0].reg, k8 = 0;
					const struct ir_insn *sr = z < nr && ndefs[z] == 1 && ucount[z] == 1 && defi[z] >= p0 &&
						defi[z] < defi[w] ? &bb->ins[defi[z] - p0] : NULL;
					uint32_t vv = z;
					if (sr && sr->op == IR_SHR && sr->a[0].kind == IRO_REG && sr->a[1].kind == IRO_IMM &&
					    !x64_is_signed(f->regs[z].ty)) {
						k8 = (uint32_t)sr->a[1].imm;
						vv = sr->a[0].reg;
						skip[pending++] = defi[z];
						need[nneed++] = z;
					}
					uint32_t ix = IR_NONE;
					int64_t cc = 0;
					if (el->a[1].kind == IRO_IMM) {
						cc = el->a[1].imm;
					} else {
						uint32_t r = el->a[1].reg, lim = defi[e];
						for (int hop = 0; hop < 4; hop++) {
							const struct ir_insn *ad = r < nr && ndefs[r] == 1 && defi[r] >= p0 && defi[r] < lim
								? &bb->ins[defi[r] - p0] : NULL;
							if (!ad || ad->op != IR_ADD || ad->a[0].kind != IRO_REG || ad->a[1].kind != IRO_IMM ||
							    ad->a[1].imm < 0 || ad->a[1].imm >= (1 << 20) ||
							    f->regs[r].ty != f->regs[ad->a[0].reg].ty)
								break;
							if (hop == 0 && ucount[r] == 1) {
								skip[pending++] = defi[r];
								need[nneed++] = r;
							}
							cc += ad->a[1].imm;
							lim = defi[r];
							if (lim - p0 < deep)
								deep = lim - p0;
							r = ad->a[0].reg;
						}
						ix = r;
					}
					if (nst == 0) {
						v = vv;
						base = el->a[0].reg;
						idx = ix;
					} else if (vv != v || el->a[0].reg != base || ix != idx) {
						lo = q + 1u;
						break;
					}
					nskip = pending;
					c[nst] = cc;
					sh[nst] = k8;
					nst++;
					if (q != ri)
						skip[nskip++] = p0 + q;
					skip[nskip++] = defi[w];
					skip[nskip++] = defi[e];
					need[nneed++] = w;
					need[nneed++] = e;
					lo = q;
					if (nst == 8u)
						break;
					continue;
				}
				if (needed)
					continue;   /* a piece of a member: its operands already counted */
				/* a load, a store, or a check that may trap (the bytes stored
				 * before it must be there when it does) ends the run */
				if (comb_writes_memory(in) || in->op == IR_LOAD || in->op == IR_TRAP ||
				    (in->op >= IR_CHECK_ADD && in->op <= IR_CHECK_LE)) {
					lo = q + 1u;
					break;
				}
				if (in->dst != IR_NONE && nst && (in->dst == v || in->dst == base || in->dst == idx)) {
					lo = q + 1u;
					break;
				}
			}
			if (!ok || (nst != 4u && nst != 8u) || v >= nr || base >= nr)
				continue;
			const struct type *vt = f->regs[v].ty;
			if (!vt || x64_is_float(vt) || x64_reg_class(vt) != X64C_GPR || x64_is_endian_be(vt) ||
			    x64_scalar_size(vt) < nst)
				continue;
			int64_t c0 = c[0];
			for (uint32_t k = 1; k < nst; k++)
				if (c[k] < c0)
					c0 = c[k];
			int le = 1, be = 1;
			uint32_t seen = 0;
			for (uint32_t k = 0; k < nst; k++) {
				int64_t j = c[k] - c0;
				if (j < 0 || j >= (int64_t)nst || (seen >> j) & 1u) {
					le = be = 0;
					break;
				}
				seen |= 1u << j;
				le &= sh[k] == 8u * (uint32_t)j;
				be &= sh[k] == 8u * (nst - 1u - (uint32_t)j);
			}
			if ((!le && !be) || c0 < 0 || c0 > INT32_MAX / 2)
				continue;
			/* v, base and index not written from the first member on, and every
			 * skipped piece read only by the members */
			uint32_t from = lo < deep ? lo : deep, vfrom = lo;
			for (uint32_t q = 0; q < nskip; q++) {
				if (skip[q] - p0 < from)
					from = skip[q] - p0;
				const struct ir_insn *pc = &bb->ins[skip[q] - p0];
				if ((pc->op == IR_SHR || pc->op == IR_CAST) && skip[q] - p0 < vfrom)
					vfrom = skip[q] - p0;
			}
			/* base and index unchanged since their first reading, v since its */
			for (uint32_t q = from; q <= ri && ok; q++) {
				const struct ir_insn *in = &bb->ins[q];
				ok = !(in->dst != IR_NONE && (in->dst == base || in->dst == idx || (in->dst == v && q >= vfrom)));
			}
			if (!ok)
				continue;
			if (!out->cskip) {
				out->cskip = arena_alloc(C->a, total + 1u);
				memset(out->cskip, 0, total + 1u);
				out->croot = arena_alloc(C->a, (total + 1u) * sizeof *out->croot);
				for (uint32_t q = 0; q <= total; q++)
					out->croot[q] = UINT32_MAX;
				out->comb = arena_alloc(C->a, (total + 1u) * sizeof *out->comb);
			}
			for (uint32_t q = 0; q < nskip; q++)
				out->cskip[skip[q]] = 1;
			out->croot[p0 + ri] = out->ncomb;
			out->comb[out->ncomb++] = (struct x64_comb){base, idx, (int32_t)c0, (uint8_t)nst, (uint8_t)!le, v};
		}
	}
	/* a constant offset from a base (a field, a payload, a constant element)
	 * read once, by a load or store later in its block with the base not
	 * written between: no instruction, the access at [base + disp] (width 0) */
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		uint32_t p0 = out->pos[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *d = &bb->ins[i];
			int64_t off;
			if ((d->op != IR_FIELD && d->op != IR_PAYLOAD && d->op != IR_ELEM) || d->dst == IR_NONE ||
			    d->dst >= nr || ndefs[d->dst] != 1 || ucount[d->dst] != 1 || d->a[0].kind != IRO_REG ||
			    d->a[0].reg >= nr || (out->cskip && out->cskip[p0 + i]) || !x64_addr_const(f, d, &off) ||
			    off < 0 || off > INT32_MAX / 2)
				continue;
			uint32_t base = d->a[0].reg;
			enum x64_rclass bc = x64_reg_class(f->regs[base].ty);
			if (bc != X64C_GPR && bc != X64C_PAIR)
				continue;
			/* its one reader */
			uint32_t j = i + 1u;
			int ok = 1;
			for (; j < bb->n && ok; j++) {
				const struct ir_insn *u = &bb->ins[j];
				int reads = 0;
				for (uint32_t k = 0; k < u->n; k++)
					reads |= u->a[k].kind == IRO_REG && u->a[k].reg == d->dst;
				if (reads)
					break;
				if (u->dst == base)
					ok = 0;
			}
			if (!ok || j >= bb->n || j == i + 1u)
				continue;   /* the access right after it folds already */
			const struct ir_insn *u = &bb->ins[j];
			if ((u->op != IR_LOAD && u->op != IR_STORE) || u->a[0].kind != IRO_REG || u->a[0].reg != d->dst ||
			    (u->op == IR_STORE && u->a[1].kind == IRO_REG && u->a[1].reg == d->dst) ||
			    (out->cskip && out->cskip[p0 + j]) || (out->croot && out->croot[p0 + j] != UINT32_MAX))
				continue;
			if (!out->cskip) {
				out->cskip = arena_alloc(C->a, total + 1u);
				memset(out->cskip, 0, total + 1u);
				out->croot = arena_alloc(C->a, (total + 1u) * sizeof *out->croot);
				for (uint32_t q = 0; q <= total; q++)
					out->croot[q] = UINT32_MAX;
				out->comb = arena_alloc(C->a, (total + 1u) * sizeof *out->comb);
			}
			out->cskip[p0 + i] = 1;
			out->croot[p0 + j] = out->ncomb;
			out->comb[out->ncomb++] = (struct x64_comb){base, IR_NONE, (int32_t)off, 0, 0, IR_NONE};
		}
	}
}

/* The loop depth of each block of f: how many natural loops hold it (a
 * loop: the blocks that reach a back edge's source without passing its
 * head, the target that dominates it; the back edges to one head are one
 * loop). Unreachable blocks are at depth 0. */
static void loop_depths(const struct ir_func *f, uint32_t *depth, arena *tmp)
{
	uint32_t nb = f->nblocks;
	memset(depth, 0, (nb + 1u) * sizeof *depth);
	if (nb < 2)
		return;
	struct x64_cfg cfg;
	x64_cfg_build(tmp, f, &cfg);
	uint32_t *mark = arena_alloc(tmp, nb * sizeof *mark);
	uint32_t *stk = arena_alloc(tmp, (nb + 1u) * sizeof *stk);
	for (uint32_t b = 0; b < nb; b++)
		mark[b] = UINT32_MAX;
	for (uint32_t h = 0; h < nb; h++) {
		if (cfg.idom[h] == UINT32_MAX)
			continue;
		uint32_t sp = 0;
		int any = 0;
		for (uint32_t q = cfg.pstart[h]; q < cfg.pstart[h + 1u]; q++) {
			uint32_t t = cfg.pred[q];
			if (!x64_dominates(&cfg, h, t))
				continue;
			if (!any) {
				any = 1;
				mark[h] = h;
				depth[h]++;
			}
			if (mark[t] != h) {
				mark[t] = h;
				depth[t]++;
				stk[sp++] = t;
			}
		}
		while (sp) {
			uint32_t b = stk[--sp];
			for (uint32_t q = cfg.pstart[b]; q < cfg.pstart[b + 1u]; q++) {
				uint32_t p = cfg.pred[q];
				if (mark[p] != h && cfg.idom[p] != UINT32_MAX) {
					mark[p] = h;
					depth[p]++;
					stk[sp++] = p;
				}
			}
		}
	}
}

/* ---- Holes punched at loops (docs/x64.md §4) ------------------------------------- */

static void root_uses(const struct x64_ra *out, uint32_t p, uint32_t r[3]);

/* f's natural loops: a head per target of a back edge (one that dominates
 * the edge's source), its body the blocks that reach a back edge's source
 * without passing the head, sorted, the head among them; listed biggest
 * first (an outer loop before the loops inside it). */
struct ra_loops {
	uint32_t n;
	uint32_t *head;
	uint32_t *bstart;   /* loop k's blocks: body[bstart[k] .. bstart[k + 1]) */
	uint32_t *body;
	/* its preheaders: the head's predecessors outside it all of whose
	 * successors are in it, pre[pstart[k] .. pstart[k + 1]) */
	uint32_t *pstart, *pre;
	/* what a block reads or writes, what is live into it (punch_loops) */
	const uint64_t *use_b, *def_b, *live_in;
	uint32_t rw;
	const struct x64_cfg *cfg;
	const uint32_t *ldepth;
	uint32_t nb;
	uint32_t *stk;      /* nb words of scratch */
	uint8_t *ishead;    /* per block: the head of a loop */
};

static int cmp_u32(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
	return x < y ? -1 : x > y;
}

/* the blocks of the loop at head h (mark[] set to tag), into body when
 * not NULL; their number */
static uint32_t loop_body(const struct x64_cfg *cfg, uint32_t h, uint32_t tag, uint32_t *mark, uint32_t *stk,
			  uint32_t *body)
{
	uint32_t sp = 0, n = 0;
	for (uint32_t q = cfg->pstart[h]; q < cfg->pstart[h + 1u]; q++) {
		uint32_t t = cfg->pred[q];
		if (!x64_dominates(cfg, h, t))
			continue;
		if (!n) {
			mark[h] = tag;
			if (body)
				body[n] = h;
			n++;
		}
		if (mark[t] != tag) {
			mark[t] = tag;
			if (body)
				body[n] = t;
			n++;
			stk[sp++] = t;
		}
	}
	while (sp) {
		uint32_t b = stk[--sp];
		for (uint32_t q = cfg->pstart[b]; q < cfg->pstart[b + 1u]; q++) {
			uint32_t pb = cfg->pred[q];
			if (mark[pb] != tag && cfg->idom[pb] != UINT32_MAX) {
				mark[pb] = tag;
				if (body)
					body[n] = pb;
				n++;
				stk[sp++] = pb;
			}
		}
	}
	return n;
}

static int in_loop(const struct ra_loops *lp, uint32_t k, uint32_t b)
{
	const uint32_t *B = lp->body + lp->bstart[k];
	uint32_t lo = 0, hi = lp->bstart[k + 1u] - lp->bstart[k];
	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2u;
		if (B[mid] == b)
			return 1;
		if (B[mid] < b)
			lo = mid + 1u;
		else
			hi = mid;
	}
	return 0;
}

static void find_loops(const struct ir_func *f, const struct x64_cfg *cfg, struct ra_loops *lp, arena *tmp)
{
	uint32_t nb = f->nblocks, nh = 0, tot = 0;
	uint32_t *mark = arena_alloc(tmp, (nb + 1u) * sizeof *mark), *stk = arena_alloc(tmp, (nb + 1u) * sizeof *stk);
	uint32_t *heads = arena_alloc(tmp, (nb + 1u) * sizeof *heads), *size = arena_alloc(tmp, (nb + 1u) * sizeof *size);
	for (uint32_t b = 0; b < nb; b++)
		mark[b] = UINT32_MAX;
	for (uint32_t h = 0; h < nb; h++) {
		if (cfg->idom[h] == UINT32_MAX)
			continue;
		uint32_t n = loop_body(cfg, h, h, mark, stk, NULL);
		if (!n)
			continue;
		heads[nh] = h;
		size[nh++] = n;
		tot += n;
	}
	uint32_t *order = arena_alloc(tmp, (nh + 1u) * sizeof *order);
	for (uint32_t k = 0; k < nh; k++)
		order[k] = k;
	for (uint32_t i = 1; i < nh; i++)   /* by size, biggest first (stable) */
		for (uint32_t j = i; j > 0 && size[order[j]] > size[order[j - 1u]]; j--) {
			uint32_t t = order[j];
			order[j] = order[j - 1u];
			order[j - 1u] = t;
		}
	lp->body = arena_alloc(tmp, (tot + 1u) * sizeof *lp->body);
	lp->bstart = arena_alloc(tmp, (nh + 1u) * sizeof *lp->bstart);
	lp->head = arena_alloc(tmp, (nh + 1u) * sizeof *lp->head);
	for (uint32_t b = 0; b < nb; b++)
		mark[b] = UINT32_MAX;
	uint32_t at = 0;
	for (uint32_t k = 0; k < nh; k++) {
		uint32_t h = heads[order[k]];
		uint32_t n = loop_body(cfg, h, nb + k, mark, stk, lp->body + at);
		qsort(lp->body + at, n, sizeof *lp->body, cmp_u32);
		lp->bstart[k] = at;
		lp->head[k] = h;
		at += n;
	}
	lp->bstart[nh] = at;
	lp->n = nh;
	lp->ishead = arena_alloc(tmp, nb + 1u);
	memset(lp->ishead, 0, nb + 1u);
	for (uint32_t k = 0; k < nh; k++)
		lp->ishead[lp->head[k]] = 1;
	/* the preheaders */
	uint32_t np = 0;
	lp->pstart = arena_alloc(tmp, (nh + 1u) * sizeof *lp->pstart);
	lp->pre = arena_alloc(tmp, (cfg->pstart[nb] + 1u) * sizeof *lp->pre);
	for (uint32_t k = 0; k < nh; k++) {
		uint32_t h = lp->head[k];
		lp->pstart[k] = np;
		for (uint32_t q = cfg->pstart[h]; q < cfg->pstart[h + 1u]; q++) {
			uint32_t pb = cfg->pred[q];
			if (pb == 0 || in_loop(lp, k, pb) || !f->blocks[pb].n)
				continue;
			int dup = 0;
			for (uint32_t z = lp->pstart[k]; z < np && !dup; z++)
				dup = lp->pre[z] == pb;
			if (!dup)
				lp->pre[np++] = pb;
		}
	}
	lp->pstart[nh] = np;
}

static int cmp_pair(const void *a, const void *b)
{
	const struct ra_pair *x = a, *y = b;
	if (x->r != y->r)
		return x->r < y->r ? -1 : 1;
	return x->b < y->b ? -1 : x->b > y->b;
}

/* inh[b] = on for every block of the loops of holes[h0 .. h1) */
/* Is block b the head of a loop with an edge to a block outside the hole
 * (inh) where r is live? That edge's pad would run at every turn of the
 * loop b heads (an enclosing loop, whose head is before the inner loop). */
static int head_leaks(const struct ir_func *f, const struct ra_loops *lp, uint32_t b, uint32_t r,
		      const uint8_t *inh)
{
	const struct ir_block *bb = &f->blocks[b];
	if (!lp->ishead[b] || !bb->n)
		return 0;
	const struct ir_insn *t = &bb->ins[bb->n - 1u];
	for (uint32_t j = 0; j < t->nsucc; j++) {
		uint32_t s = t->succ[j];
		if (s < lp->nb && !inh[s] && bs_get(lp->live_in + (size_t)s * lp->rw, r))
			return 1;
	}
	return 0;
}

/* inh[b] = 1 for every block of the holes of holes[h0 .. h1) (one value's):
 * each loop's blocks, and the blocks before it that do not read or write
 * the value, back from its head's predecessors outside it through
 * predecessors at most HOLE_BACK of them, shallower than its head, not the
 * entry and not a head that leaks (head_leaks); each block marked listed
 * in list (at most every block once). Their number. */
#define HOLE_BACK 64u
static uint32_t mark_holes(const struct ir_func *f, const struct ra_loops *lp, const struct ra_pair *holes,
			   uint32_t h0, uint32_t h1, uint8_t *inh, uint32_t *list)
{
	uint32_t n = 0;
	for (uint32_t q = h0; q < h1; q++) {
		uint32_t k = holes[q].b, r = holes[q].r, h = lp->head[k], back = 0;
		for (uint32_t i = lp->bstart[k]; i < lp->bstart[k + 1u]; i++)
			if (!inh[lp->body[i]]) {
				inh[lp->body[i]] = 1;
				list[n++] = lp->body[i];
			}
		uint32_t sp = 0;
		for (uint32_t i = lp->pstart[k]; i < lp->pstart[k + 1u]; i++)
			lp->stk[sp++] = lp->pre[i];
		while (sp && back < HOLE_BACK) {
			uint32_t pb = lp->stk[--sp];
			if (inh[pb] || pb == 0 || lp->ldepth[pb] >= lp->ldepth[h] || head_leaks(f, lp, pb, r, inh) ||
			    bs_get(lp->use_b + (size_t)pb * lp->rw, r) || bs_get(lp->def_b + (size_t)pb * lp->rw, r))
				continue;
			inh[pb] = 1;
			list[n++] = pb;
			back++;
			for (uint32_t z = lp->cfg->pstart[pb]; z < lp->cfg->pstart[pb + 1u] && sp < lp->nb; z++)
				if (!inh[lp->cfg->pred[z]])
					lp->stk[sp++] = lp->cfg->pred[z];
		}
	}
	return n;
}

static void unmark_holes(uint8_t *inh, const uint32_t *list, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		inh[list[i]] = 0;
}

/* Values live through a loop that does not read or write them, in a loop
 * that has more general values live in some block than the allocator has
 * registers (opt = "speed", not --debug): the loop's blocks are a hole in
 * the value's interval, so that its register is lent to the loop's own
 * values. Every write of such a value also stores it to a slot of its own
 * (ev[]), and each edge from the hole to a block where it is live loads
 * it back (hole_pads), when it has a register. Only a value all of whose
 * writes are in shallower loops than the loop's head (so that the stores
 * run less often than the loop turns), of the general registers' classes,
 * not a slot's address. A call inside the hole does not count as one the
 * value is live across. */
static void punch_loops(const struct x64_ctx *C, const struct ir_func *f, struct x64_ra *out,
			const struct ra_loops *lp, uint32_t rw, const uint64_t *live_in, const uint64_t *live_out,
			const uint64_t *use_b, const uint64_t *def_b, const uint32_t *ldepth,
			const uint32_t *frame_slot, struct ra_seg **segp, uint32_t *segat, uint32_t *segfill,
			uint64_t *across, struct ra_pair *xp, uint32_t nxp, int xover, const uint64_t *weight,
			struct ra_pair *holes, uint32_t *nholes, arena *tmp)
{
	uint32_t nr = f->nregs, nb = f->nblocks, npool = gpr_pool_n(C);
	if (!lp->n)
		return;
	/* the most general values live at once in each block (a pair two),
	 * by a walk back from what is live out; each value's deepest write */
	uint32_t *gcount = arena_alloc(tmp, (nb + 1u) * sizeof *gcount);
	uint32_t *maxdd = arena_alloc(tmp, (nr + 1u) * sizeof *maxdd);
	uint8_t *gen = arena_alloc(tmp, nr + 1u);
	uint64_t *lv = arena_alloc(tmp, ((size_t)rw + 1u) * sizeof *lv);
	memset(maxdd, 0, (nr + 1u) * sizeof *maxdd);
	for (uint32_t r = 0; r < nr; r++) {
		uint8_t cls = (uint8_t)x64_reg_class(f->regs[r].ty);
		gen[r] = cls == X64C_GPR && frame_slot[r] == UINT32_MAX ? 1u : cls == X64C_PAIR ? 2u : 0u;
	}
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		const uint64_t *lo = live_out + (size_t)b * rw, *db = def_b + (size_t)b * rw;
		uint32_t c = 0;
		memcpy(lv, lo, rw * sizeof *lv);
		for (uint32_t w = 0; w < rw; w++) {
			uint64_t m = lo[w], d = db[w];
			while (m) {
				uint32_t r = w * 64u + (uint32_t)__builtin_ctzll(m);
				m &= m - 1u;
				if (r < nr)
					c += gen[r];
			}
			while (d) {
				uint32_t r = w * 64u + (uint32_t)__builtin_ctzll(d);
				d &= d - 1u;
				if (r < nr && ldepth[b] > maxdd[r])
					maxdd[r] = ldepth[b];
			}
		}
		uint32_t peak = c;
		for (uint32_t i = bb->n; i-- > 0;) {
			const struct ir_insn *in = &bb->ins[i];
			if (in->dst != IR_NONE && in->dst < nr && bs_get(lv, in->dst)) {
				lv[in->dst / 64u] &= ~(UINT64_C(1) << (in->dst % 64u));
				c -= gen[in->dst];
			}
			uint32_t xr[3];
			root_uses(out, out->pos[b] + i, xr);
			for (uint32_t k = 0; k < in->n + 4u; k++) {
				uint32_t r = k < in->n ? (in->a[k].kind == IRO_REG ? in->a[k].reg : IR_NONE)
					: k == in->n ? in->sret : xr[k - in->n - 1u];
				if (r == IR_NONE || r >= nr || bs_get(lv, r))
					continue;
				bs_set(lv, r);
				c += gen[r];
			}
			if (c > peak)
				peak = c;
		}
		gcount[b] = peak;
	}
	for (uint32_t k = 0; k < lp->n && *nholes < HOLE_MAX; k++) {
		uint32_t h = lp->head[k], n = lp->bstart[k + 1u] - lp->bstart[k];
		const uint32_t *B = lp->body + lp->bstart[k];
		uint32_t peak = 0;
		for (uint32_t i = 0; i < n; i++)
			if (gcount[B[i]] > peak)
				peak = gcount[B[i]];
		if (peak + HOLE_MARGIN <= npool || h == 0)
			continue;
		const uint64_t *li = live_in + (size_t)h * rw;
		uint32_t c0 = *nholes, excess = peak + HOLE_MARGIN - npool;
		for (uint32_t w = 0; w < rw && *nholes < HOLE_MAX; w++) {
			uint64_t m = li[w];
			while (m && *nholes < HOLE_MAX) {
				uint32_t r = w * 64u + (uint32_t)__builtin_ctzll(m);
				m &= m - 1u;
				if (r >= nr || !gen[r] || maxdd[r] >= ldepth[h])
					continue;
				int ref = 0;
				for (uint32_t i = 0; i < n && !ref; i++)
					ref = bs_get(use_b + (size_t)B[i] * rw, r) || bs_get(def_b + (size_t)B[i] * rw, r);
				/* one an enclosing loop's hole already takes out */
				for (uint32_t q = 0; q < c0 && !ref; q++)
					if (holes[q].r == r && in_loop(lp, holes[q].b, h)) {
						ref = 1;
						excess -= excess ? 1u : 0u;
					}
				if (!ref)
					holes[(*nholes)++] = (struct ra_pair){r, k};
			}
		}
		/* as many as the peak is over the registers, those worth least */
		for (uint32_t i = c0 + 1u; i < *nholes; i++)
			for (uint32_t j = i; j > c0 && weight[holes[j].r] < weight[holes[j - 1u].r]; j--) {
				struct ra_pair t = holes[j];
				holes[j] = holes[j - 1u];
				holes[j - 1u] = t;
			}
		if (*nholes - c0 > excess)
			*nholes = c0 + excess;
	}
	if (!*nholes)
		return;
	qsort(holes, *nholes, sizeof *holes, cmp_pair);
	if (xover)
		nxp = 0;   /* too many pairs to follow: crossing stays as it was */
	else
		qsort(xp, nxp, sizeof *xp, cmp_pair);
	/* the segments again: each punched value's less its holes' blocks */
	uint8_t *inh = arena_alloc(tmp, nb + 1u);
	memset(inh, 0, nb + 1u);
	uint32_t *mlist = arena_alloc(tmp, (nb + 1u) * sizeof *mlist);
	uint32_t tot = 0;
	for (uint32_t r = 0; r < nr; r++)
		tot += segfill[r];
	const struct ra_seg *old = *segp;
	/* a hole's block can cut a segment in two: one more each at most */
	struct ra_seg *ns = arena_alloc(tmp, ((size_t)tot + (size_t)*nholes * (nb + 1u) + 1u) * sizeof *ns);
	uint32_t nn = 0, hi = 0, xi = 0;
	for (uint32_t r = 0; r < nr; r++) {
		uint32_t s0 = segat[r], cnt = segfill[r], h0 = hi;
		segat[r] = nn;
		while (hi < *nholes && holes[hi].r == r)
			hi++;
		if (h0 == hi) {
			memcpy(ns + nn, old + s0, cnt * sizeof *ns);
			nn += cnt;
			continue;
		}
		uint32_t nmk = mark_holes(f, lp, holes, h0, hi, inh, mlist);
		uint32_t start = nn;
		for (uint32_t q = 0; q < cnt; q++) {
			uint32_t cur = old[s0 + q].s, ee = old[s0 + q].e, lo2 = 0, hi2 = nb;
			while (lo2 < hi2) {   /* the block holding position cur */
				uint32_t mid = (lo2 + hi2) / 2u;
				if (out->pos[mid + 1u] <= cur)
					lo2 = mid + 1u;
				else
					hi2 = mid;
			}
			uint32_t b = lo2;
			while (cur < ee) {
				while (b < nb && out->pos[b + 1u] <= cur)
					b++;
				uint32_t upto = b < nb && out->pos[b + 1u] < ee ? out->pos[b + 1u] : ee;
				if (!(b < nb && inh[b])) {
					if (nn > start && ns[nn - 1u].e == cur)
						ns[nn - 1u].e = upto;
					else
						ns[nn++] = (struct ra_seg){cur, upto};
				}
				cur = upto;
				if (b >= nb)
					break;
			}
		}
		if (nn == start) {   /* nothing left (it is written outside its holes: cannot happen) */
			memcpy(ns + nn, old + s0, cnt * sizeof *ns);
			nn += cnt;
		}
		segfill[r] = nn - start;
		/* live across a call: only in a block outside its holes */
		if (!xover && bs_get(across, r)) {
			while (xi < nxp && xp[xi].r < r)
				xi++;
			int still = 0;
			for (uint32_t q = xi; q < nxp && xp[q].r == r && !still; q++)
				still = !inh[xp[q].b];
			if (!still)
				across[r / 64u] &= ~(UINT64_C(1) << (r % 64u));
		}
		unmark_holes(inh, mlist, nmk);
	}
	*segp = ns;
	out->ev = arena_alloc(C->a, (nr + 1u) * sizeof *out->ev);
	for (uint32_t r = 0; r <= nr; r++)
		out->ev[r] = UINT32_MAX;
	for (uint32_t q = 0; q < *nholes; q++)
		out->ev[holes[q].r] = 0;   /* a slot when it gets a register (hole_pads) */
}

static int cmp_pad_item(const void *a, const void *b)
{
	const uint32_t *x = a, *y = b;
	for (int k = 0; k < 3; k++)
		if (x[k] != y[k])
			return x[k] < y[k] ? -1 : 1;
	return 0;
}

/* After the scan: a slot for each punched value that got a register, and
 * the edges out of its holes into a block where it is live, each a pad
 * that loads it back (x64_succ_label routes the edge through it). */
static void hole_pads(struct x64_ctx *C, const struct ir_func *f, struct x64_ra *out, const struct ra_loops *lp,
		      uint32_t rw, const uint64_t *live_in, const struct ra_pair *holes, uint32_t nholes, arena *tmp)
{
	uint32_t nr = f->nregs, nb = f->nblocks;
	for (uint32_t r = 0; r < nr; r++) {
		if (out->ev[r] == UINT32_MAX)
			continue;
		if (out->loc[r].kind != X64L_REG)
			out->ev[r] = UINT32_MAX;
		else
			out->ev[r] = alloc_spill(out, out->loc[r].cls);
	}
	/* (from, to, register) for each edge out of a hole */
	uint32_t cap = 1024u, n = 0;
	uint32_t *it = arena_alloc(tmp, cap * 3u * sizeof *it);
	uint8_t *inh = arena_alloc(tmp, nb + 1u);
	memset(inh, 0, nb + 1u);
	uint32_t *mlist = arena_alloc(tmp, (nb + 1u) * sizeof *mlist);
	for (uint32_t q = 0; q < nholes;) {
		uint32_t r = holes[q].r, q1 = q;
		while (q1 < nholes && holes[q1].r == r)
			q1++;
		if (out->ev[r] != UINT32_MAX) {
			uint32_t nmk = mark_holes(f, lp, holes, q, q1, inh, mlist);
			for (uint32_t b = 0; b < nb; b++) {
				if (!inh[b] || !f->blocks[b].n)
					continue;
				const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1u];
				for (uint32_t j = 0; j < t->nsucc; j++) {
					uint32_t s = t->succ[j];
					if (s >= nb || inh[s] || !bs_get(live_in + (size_t)s * rw, r))
						continue;
					if (n == cap) {
						uint32_t *g2 = arena_alloc(tmp, cap * 2u * 3u * sizeof *g2);
						memcpy(g2, it, cap * 3u * sizeof *it);
						it = g2;
						cap *= 2u;
					}
					it[3u * n] = b;
					it[3u * n + 1u] = s;
					it[3u * n + 2u] = r;
					n++;
				}
			}
			unmark_holes(inh, mlist, nmk);
		}
		q = q1;
	}
	if (!n)
		return;
	qsort(it, n, 3u * sizeof *it, cmp_pad_item);
	out->pads = arena_alloc(C->a, (n + 1u) * sizeof *out->pads);
	out->padreg = arena_alloc(C->a, (n + 1u) * sizeof *out->padreg);
	uint32_t np = 0, nreg = 0;
	for (uint32_t i = 0; i < n; i++) {
		const uint32_t *x = &it[3u * i];
		if (np && x[0] == out->pads[np - 1u].from && x[1] == out->pads[np - 1u].to) {
			if (x[2] != out->padreg[nreg - 1u]) {
				out->padreg[nreg++] = x[2];
				out->pads[np - 1u].n++;
			}
			continue;
		}
		out->pads[np++] = (struct x64_pad){x[0], x[1], 0, nreg, 1, 0};
		out->padreg[nreg++] = x[2];
	}
	out->npads = np;
}

/* A block every edge into which is a pad of the same values (a guard's
 * next test after a test that leaves the hole, say) loads them at its
 * start instead: no pad, no jump (docs/x64.md §4). Not the entry, and not
 * a head of a loop keeping spilled values in registers, whose back edges
 * go past its start. */
static void merge_pads(struct x64_ctx *C, const struct ir_func *f, struct x64_ra *out, arena *tmp)
{
	uint32_t nb = f->nblocks;
	if (!out->npads)
		return;
	uint32_t *npred = arena_alloc(tmp, (nb + 1u) * sizeof *npred);
	uint32_t *npad = arena_alloc(tmp, (nb + 1u) * sizeof *npad);
	uint32_t *first = arena_alloc(tmp, (nb + 1u) * sizeof *first);
	uint8_t *same = arena_alloc(tmp, nb + 1u);
	for (uint32_t b = 0; b < nb; b++) {
		npred[b] = npad[b] = 0;
		first[b] = UINT32_MAX;
		same[b] = 1;
	}
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		if (!bb->n)
			continue;
		const struct ir_insn *t = &bb->ins[bb->n - 1u];
		for (uint32_t j = 0; j < t->nsucc; j++) {
			uint32_t s = t->succ[j];
			int dup = 0;
			for (uint32_t k = 0; k < j && !dup; k++)
				dup = t->succ[k] == s;
			if (!dup && s < nb)
				npred[s]++;
		}
	}
	for (uint32_t k = 0; k < out->npads; k++) {
		const struct x64_pad *pd = &out->pads[k];
		uint32_t s = pd->to;
		npad[s]++;
		if (first[s] == UINT32_MAX) {
			first[s] = k;
			continue;
		}
		const struct x64_pad *p0 = &out->pads[first[s]];
		if (p0->n != pd->n)
			same[s] = 0;
		for (uint32_t j = 0; j < pd->n && same[s]; j++)
			same[s] = out->padreg[p0->r0 + j] == out->padreg[pd->r0 + j];
	}
	for (uint32_t k = 0; k < out->npads; k++) {
		uint32_t s = out->pads[k].to;
		if (s == 0 || !same[s] || npad[s] != npred[s] || (out->ploop && out->pentry[s]))
			continue;
		if (!out->pad_at) {
			out->pad_at = arena_alloc(C->a, (nb + 1u) * sizeof *out->pad_at);
			for (uint32_t b = 0; b <= nb; b++)
				out->pad_at[b] = UINT32_MAX;
		}
		out->pad_at[s] = first[s];
		out->pads[k].merged = 1;
	}
}

/* The registers a combined load at position p reads besides its operands */
static void root_uses(const struct x64_ra *out, uint32_t p, uint32_t r[3])
{
	r[0] = r[1] = r[2] = IR_NONE;
	if (out->croot && out->croot[p] != UINT32_MAX) {
		r[0] = out->comb[out->croot[p]].base;
		r[1] = out->comb[out->croot[p]].idx;
		r[2] = out->comb[out->croot[p]].val;
	}
}

/* The segment table being filled (x64_ra_run): pass 0 counts, pass 1 fills */
struct seg_ctx {
	struct ra_seg *seg;
	const uint32_t *segat;
	uint32_t *segfill, *nsegs, *prev_e;
	uint64_t *across;
	struct ra_pair *xp;
	uint32_t *nxp;
	int *xover;
	const uint32_t *call_pos, *call_dst;
	uint32_t c0, c1;   /* the block's calls */
	int pass;
	uint32_t b;
};

/* r's segment [ss, ee) of block b (in_: from its start, live in): live
 * across a call of the block that does not write it, one after ss (or at
 * it, live in) and before ee; joined to the one before when they touch */
static void seg_emit(struct seg_ctx *S, uint32_t r, uint32_t ss, uint32_t ee, int in_)
{
	for (uint32_t c = S->c0; S->pass == 1 && c < S->c1; c++)
		if (S->call_dst[c] != r && S->call_pos[c] < ee && (S->call_pos[c] > ss || (S->call_pos[c] == ss && in_))) {
			bs_set(S->across, r);
			if (*S->nxp < XPAIR_MAX)
				S->xp[(*S->nxp)++] = (struct ra_pair){r, S->b};
			else
				*S->xover = 1;
			break;
		}
	if (ee <= ss)
		ee = ss + 1u;   /* a write never read holds the gap after it; a read at
				 * the block's start holds the first gap too: a pad's or
				 * a loop's loads at the start must not take its register */
	if (S->prev_e[r] != UINT32_MAX && S->prev_e[r] >= ss) {
		if (ee > S->prev_e[r]) {
			if (S->pass == 1)
				S->seg[S->segat[r] + S->segfill[r] - 1u].e = ee;
			S->prev_e[r] = ee;
		}
		return;
	}
	if (S->pass == 0)
		S->nsegs[r]++;
	else
		S->seg[S->segat[r] + S->segfill[r]++] = (struct ra_seg){ss, ee};
	S->prev_e[r] = ee;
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
	if (C->flags & HOST_OPT_SPEED)
		combine_loads(C, f, out, total, &tmp);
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
	uint32_t *call_dst = arena_alloc(&tmp, (total + 1) * sizeof *call_dst);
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
	uint64_t *across = arena_alloc(&tmp, (size_t)rw * sizeof *across);   /* live across a call */
	memset(across, 0, (size_t)rw * sizeof *across);
	uint32_t *cfrom = arena_alloc(&tmp, (nb + 1) * sizeof *cfrom);   /* block b's calls: from cfrom[b] */
	/* (register, block): a block where it is live across a call (for the
	 * holes of punch_loops), XPAIR_MAX of them; past that, crossing stays */
	struct ra_pair *xp = arena_alloc(&tmp, XPAIR_MAX * sizeof *xp);
	uint32_t nxp = 0;
	int xover = 0;

	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		uint64_t *ub = use_b + (size_t)b * rw, *db = def_b + (size_t)b * rw;
		cfrom[b] = ncalls;
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			uint32_t p = out->pos[b] + i;
			int clob = x64_insn_clobbers(C, in);
			if (clob) {
				call_dst[ncalls] = in->dst;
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
			uint32_t xr[3];
			root_uses(out, p, xr);
			for (int k = 0; k < 3; k++)
				if (xr[k] < nr && !bs_get(db, xr[k]))
					bs_set(ub, xr[k]);
			if (in->sret != IR_NONE && in->sret < nr && !bs_get(db, in->sret))
				bs_set(ub, in->sret);
			if (in->dst != IR_NONE && in->dst < nr)
				bs_set(db, in->dst);
		}
	}

	cfrom[nb] = ncalls;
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
			uint32_t xr[3];
			root_uses(out, p, xr);
			for (uint32_t k = 0; k <= in->n + 3u; k++) {
				uint32_t r = k < in->n ? (in->a[k].kind == IRO_REG ? in->a[k].reg : IR_NONE)
					: k == in->n ? in->sret : xr[k - in->n - 1u];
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
			struct seg_ctx S = {seg, segat, segfill, nsegs, prev_e, across, xp, &nxp, &xover,
					    call_pos, call_dst, cfrom[b], cfrom[b + 1u], pass, b};
			for (uint32_t i = 0; i < bb->n; i++) {
				const struct ir_insn *in = &bb->ins[i];
				uint32_t p = bstart + i;
				uint32_t xr[3];
				root_uses(out, p, xr);
				for (uint32_t k = 0; k <= in->n + 3u; k++) {
					uint32_t r = k < in->n ? (in->a[k].kind == IRO_REG ? in->a[k].reg : IR_NONE)
						: k == in->n ? in->sret : xr[k - in->n - 1u];
					if (r == IR_NONE || r >= nr)
						continue;
					if (stamp[r] != mark) {
						stamp[r] = mark;
						first[r] = bs_get(li, r) ? bstart : p;
					}
					if (first[r] == UINT32_MAX)
						first[r] = p;
					last[r] = p;
				}
				uint32_t r = in->dst;
				if (r == IR_NONE || r >= nr)
					continue;
				if (stamp[r] != mark) {
					stamp[r] = mark;
					first[r] = bs_get(li, r) ? bstart : UINT32_MAX;
					last[r] = UINT32_MAX;
				}
				if (last[r] == p)
					continue;   /* read here too: one segment on */
				/* a write after the value's last read: the gap between is
				 * none of its (docs/x64.md §4), its register free there */
				if (first[r] != UINT32_MAX)
					seg_emit(&S, r, first[r], last[r] != UINT32_MAX ? last[r] : first[r],
						 first[r] == bstart && bs_get(li, r));
				first[r] = p;
				last[r] = UINT32_MAX;
			}
			for (uint32_t r = 0; r < nr; r++) {
				int in_ = bs_get(li, r), out_ = bs_get(lo, r), touched = stamp[r] == mark;
				if (!in_ && !out_ && !touched)
					continue;
				uint32_t ss, ee;
				if (touched) {
					if (first[r] == UINT32_MAX)
						continue;
					ss = first[r];
					ee = out_ ? (bend > bstart ? bend : bstart + 1u) : last[r] != UINT32_MAX ? last[r] : ss;
					seg_emit(&S, r, ss, ee, ss == bstart && in_);
					continue;
				}
				ss = bstart;
				ee = out_ ? (bend > bstart ? bend : bstart + 1u) : bstart;
				seg_emit(&S, r, ss, ee, in_);
			}
		}
	}

	/* each block's loop depth (the natural loops that hold it), then each
	 * register's weight */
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
			uint32_t xr[3];
			root_uses(out, out->pos[b] + i, xr);
			for (int k = 0; k < 3; k++)
				if (xr[k] < nr)
					weight[xr[k]] += w;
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

	struct ra_pair *holes = NULL;
	uint32_t nholes = 0;
	struct ra_loops lp = {0};
	struct x64_cfg pcfg;
	if ((C->flags & HOST_OPT_SPEED) && !(C->flags & HOST_OPT_DEBUG) && nb > 1) {
		x64_cfg_build(&tmp, f, &pcfg);
		find_loops(f, &pcfg, &lp, &tmp);
		lp.use_b = use_b;
		lp.def_b = def_b;
		lp.live_in = live_in;
		lp.rw = rw;
		lp.cfg = &pcfg;
		lp.ldepth = ldepth;
		lp.nb = nb;
		lp.stk = arena_alloc(&tmp, (nb + 1u) * sizeof *lp.stk);
		holes = arena_alloc(&tmp, HOLE_MAX * sizeof *holes);
		punch_loops(C, f, out, &lp, rw, live_in, live_out, use_b, def_b, ldepth, frame_slot, &seg, segat,
			    segfill, across, xp, nxp, xover, weight, holes, &nholes, &tmp);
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
		int crosses = bs_get(survive, r) || bs_get(across, r);
		/* the extra registers some position of a segment overwrites, from
		 * three positions before its start: the selection writes the
		 * result of what it folds into an element, its field, the load and
		 * the operation that reads it at the first (x64_insn_scratch) */
		uint32_t deny = 0;
		for (uint32_t q = 0; q < segfill[r] && !is_fp_cls((uint8_t)cls); q++) {
			const struct ra_seg *sg = &seg[segat[r] + q];
			uint32_t from = sg->s > 3u ? sg->s - 3u : 0u, e = sg->e < total ? sg->e : total;
			for (int k = 0; k < 3; k++)
				if (ccnt[k][e] != (from ? ccnt[k][from - 1u] : 0u))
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
	linear_scan(C, out, gpr, ngpr, 0, seg, &tmp);
	linear_scan(C, out, xmm, nxmm, 1, seg, &tmp);
	if (nholes)
		hole_pads(C, f, out, &lp, rw, live_in, holes, nholes, &tmp);
	if ((C->flags & HOST_OPT_SPEED) && !(C->flags & HOST_OPT_DEBUG) && !C->check_roots)
		promote_loops(C, f, out, gpr, ngpr, seg, ccnt, total, &tmp);
	merge_pads(C, f, out, &tmp);
	out->spill_bytes = x64_align_up(out->spill_bytes, 16u);
	arena_free(&tmp);
}
