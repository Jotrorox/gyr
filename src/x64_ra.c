/* Liveness analysis and linear-scan register allocator for the x86-64 backend
 * (Phase 4, Task 69).
 *
 * Allocates virtual registers across two register files:
 *   - GPRs (12 allocatable: rsp, rbp, r10, r11 reserved as stack/frame/scratch)
 *   - XMMs (14 allocatable: xmm14, xmm15 reserved as FP scratch)
 *
 * Supports both System V AMD64 and Win64 callee-saved sets, two-operand
 * coalescing (dst reuses dying lhs reg), pre-coloured hints for rax/rdx on
 * div/rem and rcx on variable shifts, and clobber-mask avoidance so live
 * values do not collide with implicit-register instructions. */

#include "x64_impl.h"
#include "diag.h"

#include <stdlib.h>
#include <string.h>

struct x64_iv {
	uint32_t v;
	uint32_t start, end;
	uint8_t is_fp;
	uint8_t across;       /* live across a call-like instruction */
	uint8_t is_call;      /* defined by a call-like instruction */
	int8_t hint;          /* preferred physical register, or -1 */
	uint32_t clobber;     /* physical GPRs clobbered while live */
	uint32_t share;       /* 1 + dying lhs vreg whose reg dst may take */
};

static inline void bs_set(uint64_t *s, uint32_t i) { s[i / 64] |= 1ull << (i % 64); }
static inline void bs_clr(uint64_t *s, uint32_t i) { s[i / 64] &= ~(1ull << (i % 64)); }
static inline int  bs_has(const uint64_t *s, uint32_t i) { return (int)((s[i / 64] >> (i % 64)) & 1ull); }

static uint32_t uses_of(const struct ir_insn *in, uint32_t *out)
{
	uint32_t n = 0;
	for (uint32_t k = 0; k < in->n; k++) {
		if (in->a[k].kind == IRO_REG)
			out[n++] = in->a[k].reg;
	}
	if (in->sret != IR_NONE)
		out[n++] = in->sret;
	return n;
}

static int cmp_iv(const void *x, const void *y)
{
	const struct x64_iv *a = x, *b = y;
	if (a->start != b->start)
		return a->start < b->start ? -1 : 1;
	return a->v < b->v ? -1 : (a->v > b->v ? 1 : 0);
}

static uint32_t insn_clobbers_gpr(const struct ir_insn *x, const struct ir_func *f)
{
	switch (x->op) {
	case IR_DIV:
	case IR_REM:
		if (x->dst != IR_NONE && x->dst < f->nregs && !x64_is_fp(f->regs[x->dst].ty))
			return X64_BIT(X64_RAX) | X64_BIT(X64_RDX);
		return 0;
	case IR_OVF_MUL:
	case IR_CHECK_MUL:
		return X64_BIT(X64_RAX) | X64_BIT(X64_RDX);
	case IR_SHL:
	case IR_SHR:
		if (x->n >= 2 && x->a[1].kind == IRO_REG)
			return X64_BIT(X64_RCX);
		return 0;
	case IR_INTRINSIC:
		if (x->aux == IRI_ATOMIC_OR || x->aux == IRI_ATOMIC_AND)
			return X64_BIT(X64_RAX);
		return 0;
	default:
		return 0;
	}
}

static int pick_gpr(uint32_t busy, uint32_t allowed, int hint, uint8_t win64)
{
	static const uint8_t sysv_ord[] = {
		X64_RAX, X64_RCX, X64_RDX, X64_RSI, X64_RDI, X64_R8, X64_R9,
		X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15,
	};
	static const uint8_t win_ord[] = {
		X64_RAX, X64_RCX, X64_RDX, X64_R8, X64_R9,
		X64_RBX, X64_RDI, X64_RSI, X64_R12, X64_R13, X64_R14, X64_R15,
	};
	if (hint >= 0 && hint < 16 && !(busy & X64_BIT(hint)) && (allowed & X64_BIT(hint)))
		return hint;
	const uint8_t *ord = win64 ? win_ord : sysv_ord;
	for (size_t i = 0; i < 12; i++) {
		int r = ord[i];
		if (!(busy & X64_BIT(r)) && (allowed & X64_BIT(r)))
			return r;
	}
	return -1;
}

static int pick_xmm(uint32_t busy, uint32_t allowed, int hint)
{
	if (hint >= 0 && hint < 16 && !(busy & X64_BIT(hint)) && (allowed & X64_BIT(hint)))
		return hint;
	for (int r = 0; r < 14; r++) {
		if (!(busy & X64_BIT(r)) && (allowed & X64_BIT(r)))
			return r;
	}
	return -1;
}

int x64_ra_run(struct x64_ctx *C, struct ir_func *f, const struct x64_abi *abi,
	       arena *tmp, struct x64_ra *out)
{
	uint32_t nr = f->nregs, nb = f->nblocks;
	out->loc = arena_alloc(C->a, (nr ? nr : 1) * sizeof *out->loc);
	memset(out->loc, 0, (nr ? nr : 1) * sizeof *out->loc);
	out->used_gprs = 0;
	out->used_xmms = 0;
	out->spill_bytes = 0;

	if (!nb || !nr)
		return 0;

	uint32_t words = (nr + 63u) / 64u;
	if ((uint64_t)nb * words * 64u > X64_MAX_LIVE_BITS) {
		error_at(f->sp, "fn %s exceeds x86-64 liveness limit (%u blocks x %u regs)",
			 f->name, nb, nr);
		return -1;
	}

	uint32_t *first = arena_alloc(tmp, nb * sizeof *first);
	uint32_t *last  = arena_alloc(tmp, nb * sizeof *last);
	uint32_t pos = 1;
	for (uint32_t b = 0; b < nb; b++) {
		first[b] = pos;
		pos += f->blocks[b].n;
		last[b] = pos > first[b] ? pos - 1 : first[b];
	}

	uint64_t *gen  = arena_alloc(tmp, (size_t)nb * words * 8);
	uint64_t *kill = arena_alloc(tmp, (size_t)nb * words * 8);
	uint64_t *in   = arena_alloc(tmp, (size_t)nb * words * 8);
	uint64_t *outs = arena_alloc(tmp, (size_t)nb * words * 8);
	memset(gen,  0, (size_t)nb * words * 8);
	memset(kill, 0, (size_t)nb * words * 8);
	memset(in,   0, (size_t)nb * words * 8);
	memset(outs, 0, (size_t)nb * words * 8);

	uint32_t ubuf[IR_MAX_ARGS + 2];
	for (uint32_t b = 0; b < nb; b++) {
		uint64_t *g = gen + (size_t)b * words;
		uint64_t *k = kill + (size_t)b * words;
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t i = 0; i < bl->n; i++) {
			const struct ir_insn *x = &bl->ins[i];
			uint32_t nu = uses_of(x, ubuf);
			for (uint32_t u = 0; u < nu; u++) {
				if (ubuf[u] < nr && !bs_has(k, ubuf[u]))
					bs_set(g, ubuf[u]);
			}
			if (x->dst != IR_NONE && x->dst < nr)
				bs_set(k, x->dst);
		}
	}

	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = nb; b-- > 0;) {
			uint64_t *o  = outs + (size_t)b * words;
			uint64_t *iv = in + (size_t)b * words;
			const struct ir_block *bl = &f->blocks[b];
			const struct ir_insn *t = bl->n ? &bl->ins[bl->n - 1] : NULL;
			for (uint32_t s = 0; t && s < t->nsucc; s++) {
				if (t->succ[s] >= nb)
					continue;
				const uint64_t *si = in + (size_t)t->succ[s] * words;
				for (uint32_t w = 0; w < words; w++)
					o[w] |= si[w];
			}
			const uint64_t *g = gen + (size_t)b * words;
			const uint64_t *k = kill + (size_t)b * words;
			for (uint32_t w = 0; w < words; w++) {
				uint64_t nv = g[w] | (o[w] & ~k[w]);
				if (nv != iv[w]) {
					iv[w] = nv;
					changed = 1;
				}
			}
		}
	}

	struct x64_iv *ivs = arena_alloc(tmp, nr * sizeof *ivs);
	for (uint32_t v = 0; v < nr; v++) {
		ivs[v].v = v;
		ivs[v].start = UINT32_MAX;
		ivs[v].end = 0;
		ivs[v].is_fp = (uint8_t)x64_is_fp(f->regs[v].ty);
		ivs[v].across = 0;
		ivs[v].is_call = 0;
		ivs[v].hint = -1;
		ivs[v].clobber = 0;
		ivs[v].share = 0;
	}

	/* Parameter hints from the ABI. */
	for (uint32_t p = 0; p < f->nparams && p < nr && p < abi->np; p++) {
		if (abi->reg[p] >= 0)
			ivs[p].hint = abi->reg[p];
	}

#define EXTEND(r, p) do { \
		struct x64_iv *e_ = &ivs[r]; \
		if ((p) < e_->start) e_->start = (p); \
		if ((p) > e_->end) e_->end = (p); \
	} while (0)

	for (uint32_t b = 0; b < nb; b++) {
		const uint64_t *iv = in + (size_t)b * words;
		const uint64_t *o  = outs + (size_t)b * words;
		for (uint32_t w = 0; w < words; w++) {
			for (uint64_t m = iv[w]; m; m &= m - 1) {
				uint32_t v = w * 64u + (uint32_t)__builtin_ctzll(m);
				EXTEND(v, b == 0 ? 0u : first[b]);
			}
			for (uint64_t m = o[w]; m; m &= m - 1) {
				uint32_t v = w * 64u + (uint32_t)__builtin_ctzll(m);
				EXTEND(v, last[b]);
			}
		}
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t i = 0; i < bl->n; i++) {
			const struct ir_insn *x = &bl->ins[i];
			uint32_t p = first[b] + i;
			uint32_t nu = uses_of(x, ubuf);
			for (uint32_t u = 0; u < nu; u++) {
				if (ubuf[u] < nr)
					EXTEND(ubuf[u], p);
			}
			if (x->dst != IR_NONE && x->dst < nr)
				EXTEND(x->dst, p);
		}
	}
	for (uint32_t p = 0; p < f->nparams && p < nr; p++) {
		if (ivs[p].start != UINT32_MAX)
			ivs[p].start = 0;
	}
#undef EXTEND

	/* Track values live across calls and implicit-register clobbers (div/rem/shift). */
	uint64_t *live = arena_alloc(tmp, (size_t)words * 8);
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bl = &f->blocks[b];
		memcpy(live, outs + (size_t)b * words, (size_t)words * 8);
		for (uint32_t i = bl->n; i-- > 0;) {
			const struct ir_insn *x = &bl->ins[i];
			int call = x64_calllike(x);
			uint32_t clob = insn_clobbers_gpr(x, f);
			if (call || clob) {
				for (uint32_t w = 0; w < words; w++) {
					for (uint64_t m = live[w]; m; m &= m - 1) {
						uint32_t v = w * 64u + (uint32_t)__builtin_ctzll(m);
						if (v == x->dst)
							continue;
						if (call)
							ivs[v].across = 1;
						if (clob && !ivs[v].is_fp)
							ivs[v].clobber |= clob;
					}
				}
			}
			if (x->dst != IR_NONE && x->dst < nr)
				bs_clr(live, x->dst);
			uint32_t nu = uses_of(x, ubuf);
			for (uint32_t u = 0; u < nu; u++) {
				if (ubuf[u] < nr)
					bs_set(live, ubuf[u]);
			}
		}
	}

	/* Pre-colouring hints & two-operand coalescing (share). */
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t i = 0; i < bl->n; i++) {
			const struct ir_insn *x = &bl->ins[i];
			uint32_t p = first[b] + i;
			uint32_t d = x->dst;

			/* Pre-colour hints for implicit-register ops. */
			if ((x->op == IR_DIV || x->op == IR_REM) && d != IR_NONE && d < nr && !ivs[d].is_fp) {
				if (ivs[d].hint < 0)
					ivs[d].hint = (x->op == IR_DIV) ? X64_RAX : X64_RDX;
				if (x->n >= 1 && x->a[0].kind == IRO_REG && x->a[0].reg < nr &&
				    ivs[x->a[0].reg].hint < 0)
					ivs[x->a[0].reg].hint = X64_RAX;
			}
			if ((x->op == IR_SHL || x->op == IR_SHR) && x->n >= 2 &&
			    x->a[1].kind == IRO_REG && x->a[1].reg < nr && ivs[x->a[1].reg].hint < 0) {
				ivs[x->a[1].reg].hint = X64_RCX;
			}

			if (d == IR_NONE || d >= nr || ivs[d].start != p)
				continue;
			if (x64_calllike(x)) {
				ivs[d].is_call = 1;
				if (ivs[d].hint < 0)
					ivs[d].hint = ivs[d].is_fp ? X64_XMM0 : X64_RAX;
				continue;
			}

			/* Two-operand coalescing: if lhs dies here and has same reg class, share it. */
			int can_share = 0;
			switch (x->op) {
			case IR_COPY: case IR_ADD: case IR_SUB: case IR_MUL:
			case IR_AND:  case IR_OR:  case IR_XOR:
			case IR_SHL:  case IR_SHR: case IR_NEG: case IR_NOT:
			case IR_FIELD: case IR_ELEM: case IR_PAYLOAD:
				can_share = 1;
				break;
			default:
				break;
			}
			if (can_share && x->n >= 1 && x->a[0].kind == IRO_REG) {
				uint32_t a = x->a[0].reg;
				if (a < nr && a != d && ivs[a].end == p && ivs[a].is_fp == ivs[d].is_fp)
					ivs[d].share = a + 1;
			}
		}
	}

	/* Propagate hints backward through coalescing chains. */
	for (int changed = 1, guard = 0; changed && guard < 32; guard++) {
		changed = 0;
		for (uint32_t v = 0; v < nr; v++) {
			if (ivs[v].share && ivs[v].hint >= 0 && ivs[ivs[v].share - 1].hint < 0) {
				ivs[ivs[v].share - 1].hint = ivs[v].hint;
				changed = 1;
			}
		}
	}

	/* Linear scan. */
	struct x64_iv *ord = arena_alloc(tmp, nr * sizeof *ord);
	uint32_t n = 0;
	for (uint32_t v = 0; v < nr; v++) {
		if (ivs[v].start != UINT32_MAX && x64_scalar_sz(f->regs[v].ty) > 0)
			ord[n++] = ivs[v];
	}
	qsort(ord, n, sizeof *ord, cmp_iv);

	struct x64_iv **active = arena_alloc(tmp, (n ? n : 1) * sizeof *active);
	uint32_t nactive = 0;
	uint32_t busy_gpr = 0, busy_xmm = 0;

	/* Spill slots (8 bytes each), tracking end position for slot reuse. */
	uint32_t cap_sp = 64, n_sp = 0;
	uint32_t *sp_end = arena_alloc(tmp, cap_sp * sizeof *sp_end);
	memset(sp_end, 0, cap_sp * sizeof *sp_end);

	const struct x64_cc_info *cc = &C->abi_info;

	for (uint32_t i = 0; i < n; i++) {
		struct x64_iv *c = &ord[i];
		/* Expire finished intervals. */
		for (uint32_t k = 0; k < nactive;) {
			if (active[k]->end < c->start) {
				const struct x64_loc *al = &out->loc[active[k]->v];
				if (al->kind == X64L_GPR)
					busy_gpr &= ~X64_BIT(al->reg);
				else if (al->kind == X64L_XMM)
					busy_xmm &= ~X64_BIT(al->reg);
				active[k] = active[--nactive];
			} else {
				k++;
			}
		}

		/* For call results, inputs dying at the call expire before the result is written. */
		if (c->is_call && (i + 1 == n || ord[i + 1].start != c->start)) {
			for (uint32_t k = 0; k < nactive;) {
				const struct x64_loc *al = &out->loc[active[k]->v];
				if (active[k]->end == c->start &&
				    (al->kind == X64L_GPR || al->kind == X64L_XMM)) {
					if (al->kind == X64L_GPR)
						busy_gpr &= ~X64_BIT(al->reg);
					else
						busy_xmm &= ~X64_BIT(al->reg);
					active[k] = active[--nactive];
				} else {
					k++;
				}
			}
		}

		struct x64_loc *l = &out->loc[c->v];
		l->is_fp = c->is_fp;

		uint32_t allowed;
		if (c->is_fp)
			allowed = c->across ? cc->saved_xmms : cc->alloc_xmms;
		else
			allowed = (c->across ? cc->saved_gprs : cc->alloc_gprs) & ~c->clobber;

		int r = -1;
		/* Attempt two-operand coalescing with dying lhs. */
		if (c->share) {
			uint32_t sv = c->share - 1;
			const struct x64_loc *sl = &out->loc[sv];
			uint8_t want_kind = c->is_fp ? X64L_XMM : X64L_GPR;
			if (sl->kind == want_kind && (allowed & X64_BIT(sl->reg)) &&
			    (c->hint < 0 || c->hint == (int)sl->reg)) {
				for (uint32_t k = 0; k < nactive; k++) {
					if (active[k]->v == sv && active[k]->end == c->start) {
						r = sl->reg;
						if (c->is_fp)
							busy_xmm &= ~X64_BIT(r);
						else
							busy_gpr &= ~X64_BIT(r);
						active[k] = active[--nactive];
						break;
					}
				}
			}
		}

		if (r < 0) {
			if (c->is_fp)
				r = pick_xmm(busy_xmm, allowed, c->hint);
			else
				r = pick_gpr(busy_gpr, allowed, c->hint, cc->win64);
		}

		if (r >= 0) {
			l->kind = c->is_fp ? X64L_XMM : X64L_GPR;
			l->reg = (uint8_t)r;
			if (c->is_fp) {
				busy_xmm |= X64_BIT(r);
				out->used_xmms |= X64_BIT(r);
			} else {
				busy_gpr |= X64_BIT(r);
				out->used_gprs |= X64_BIT(r);
			}
			active[nactive++] = c;
			continue;
		}

		/* Spill to an 8-byte stack slot (reusing dead spill slots); a
		 * vector to four fresh ones (docs/simd.md §7). */
		uint32_t slot = 0;
		int vec = f->regs[c->v].ty && f->regs[c->v].ty->kind == TY_SIMD;
		for (; !vec && slot < n_sp; slot++) {
			if (sp_end[slot] < c->start)
				break;
		}
		if (vec) {
			while (n_sp + 4 > cap_sp) {
				uint32_t ncap = cap_sp * 2;
				uint32_t *nsp = arena_alloc(tmp, ncap * sizeof *nsp);
				memcpy(nsp, sp_end, cap_sp * sizeof *sp_end);
				memset(nsp + cap_sp, 0, (ncap - cap_sp) * sizeof *nsp);
				sp_end = nsp;
				cap_sp = ncap;
			}
			slot = n_sp + 3;   /* the lowest address of the four, from rbp's side */
			for (uint32_t k = 0; k < 4; k++)
				sp_end[n_sp + k] = UINT32_MAX;
			n_sp += 4;
		} else if (slot == n_sp) {
			if (n_sp >= cap_sp) {
				uint32_t ncap = cap_sp * 2;
				uint32_t *nsp = arena_alloc(tmp, ncap * sizeof *nsp);
				memcpy(nsp, sp_end, cap_sp * sizeof *sp_end);
				memset(nsp + cap_sp, 0, (ncap - cap_sp) * sizeof *nsp);
				sp_end = nsp;
				cap_sp = ncap;
			}
			n_sp++;
		}
		sp_end[slot] = c->end + 1;
		l->kind = X64L_STACK;
		l->rbp_off = (int32_t)(slot * 8u); /* adjusted relative to spill_base in x64_sel.c */
		if (n_sp * 8u > out->spill_bytes)
			out->spill_bytes = n_sp * 8u;
	}

	return 0;
}
