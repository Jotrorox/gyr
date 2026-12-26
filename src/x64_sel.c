/* Instruction selection for the x86-64 backend (Phase 4, task 69;
 * docs/x64.md §5), a port of a64_sel.c to x86-64's two-operand forms:
 * the whole IR, the System V convention, integers of 8 to 64 bits and
 * f32/f64 on SSE2, fat references in two GPRs, bitfields, atomics (lock
 * xadd, xchg, lock cmpxchg), Linux system calls and the runtime's helpers.
 *
 * A register holding a value of fewer than 8 bytes keeps it in its low 32
 * bits with the upper half zero; one of fewer than 4 bytes is zero- or
 * sign-extended to 32 bits (norm_gpr), as in the AArch64 backend. The
 * scratch registers are rax, rcx, rdx, r11 and r10 (x64_impl.h). */

#include "x64_impl.h"
#include "diag.h"
#include "simd.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static struct type *rty(const struct x64_cg *g, uint32_t r)
{
	return r < g->f->nregs ? g->f->regs[r].ty : NULL;
}

static struct type *otype(const struct x64_cg *g, const struct ir_opnd *o, struct type *dflt)
{
	return o->kind == IRO_REG ? rty(g, o->reg) : dflt;
}

static struct type *pointee(const struct x64_cg *g, const struct ir_opnd *o)
{
	if (o->kind != IRO_REG)
		return NULL;
	struct type *t = rty(g, o->reg);
	return t && (t->kind == TY_REF || t->kind == TY_PTR) ? t->a : NULL;
}

static uint32_t cap_prefix(const struct type *arr, uint32_t *pre)
{
	*pre = cap_len_size(arr->len);
	return x64_align_up(*pre, arr->a->align ? arr->a->align : 1u);
}

static void unsupported(struct x64_cg *g, const char *what)
{
	error_at(g->sp, "%s is not supported by the x86-64 backend", what);
	g->C->errors++;
}

static int log2_exact(uint64_t v)
{
	if (!v || (v & (v - 1u)))
		return -1;
	return __builtin_ctzll(v);
}

static uint8_t szof(uint32_t bytes)
{
	return bytes >= 8 ? X64_SZ64 : X64_SZ32;
}

static struct x64_mem SP(uint32_t off)
{
	return x64_mem_disp(X64_RSP, (int32_t)off);
}

static struct x64_mem AT(uint8_t base, int32_t off)
{
	return x64_mem_disp(base, off);
}

/* ---- Values --------------------------------------------------------------- */

enum { V_NONE, V_REG, V_STACK, V_IMM, V_FRAME };   /* V_FRAME: the address rsp + off */

struct val {
	uint8_t kind;
	uint8_t cls;
	uint8_t r[2];
	uint8_t shadow;  /* V_REG of a value kept in registers through a loop: off its slot */
	uint32_t off;   /* from rsp */
	uint64_t imm;
};

static uint64_t norm_imm(uint64_t v, const struct type *t)
{
	if (!t)
		return v;
	if (t->kind == TY_BOOL)
		return v != 0;
	if (t->kind == TY_FLOAT)
		return v;
	uint32_t s = x64_scalar_size(t);
	if (s == 0 || s >= 8)
		return v;
	uint64_t mask = s == 4 ? 0xFFFFFFFFULL : (UINT64_C(1) << (8u * s)) - 1u;
	v &= mask;
	if (s < 4 && x64_is_signed(t) && ((v >> (8u * s - 1u)) & 1u))
		v = (v | ~mask) & 0xFFFFFFFFULL;
	return v;
}

static struct val val_none(void)
{
	struct val v;
	memset(&v, 0, sizeof v);
	return v;
}

static struct val val_imm(uint64_t imm, uint8_t cls)
{
	struct val v = val_none();
	v.kind = V_IMM;
	v.cls = cls;
	v.imm = imm;
	return v;
}

static struct val val_reg(const struct x64_cg *g, uint32_t r)
{
	struct val v = val_none();
	if (r >= g->f->nregs)
		return v;
	if (r == g->alias_from && g->alias_in) {
		v = val_reg(g, g->alias_to);
		if (g->alias_word) {
			if (v.kind == V_REG)
				v.r[0] = v.r[1];
			else if (v.kind == V_STACK)
				v.off += 8u;
			v.cls = X64C_GPR;
			v.shadow = 0;   /* read only */
		}
		return v;
	}
	const struct x64_loc *l = &g->ra.loc[r];
	v.cls = l->cls;
	if (l->kind == X64L_REG) {
		v.kind = V_REG;
		v.r[0] = l->r[0];
		v.r[1] = l->r[1];
	} else if (l->kind == X64L_STACK) {
		v.kind = V_STACK;
		v.off = g->spill_base + l->off;
		/* in a loop that keeps it in registers: those, written through */
		if (g->ra.ploop && g->cur_block < g->f->nblocks && g->ra.ploop[g->cur_block] != UINT32_MAX) {
			const struct x64_ploop *L = &g->ra.loops[g->ra.ploop[g->cur_block]];
			for (uint32_t k = 0; k < L->np; k++)
				if (g->ra.promo[L->p0 + k].reg == r) {
					v.kind = V_REG;
					v.r[0] = g->ra.promo[L->p0 + k].r[0];
					v.r[1] = g->ra.promo[L->p0 + k].r[1];
					v.shadow = 1;
					break;
				}
		}
	} else if (l->kind == X64L_FRAME) {
		v.kind = V_FRAME;
		v.off = g->slot_off[l->off] + (uint32_t)l->disp;
	}
	return v;
}

static struct val val_of(const struct x64_cg *g, const struct ir_opnd *o, const struct type *t)
{
	if (o->kind == IRO_REG)
		return val_reg(g, o->reg);
	/* a wide constant a loop keeps in a register (§4) */
	if ((o->imm < INT32_MIN || o->imm > INT32_MAX) && g->ra.ploop && g->cur_block < g->f->nblocks &&
	    g->ra.ploop[g->cur_block] != UINT32_MAX && x64_reg_class(t) == X64C_GPR && x64_scalar_size(t) == 8) {
		const struct x64_ploop *L = &g->ra.loops[g->ra.ploop[g->cur_block]];
		for (uint32_t k = 0; k < L->np; k++)
			if (g->ra.promo[L->p0 + k].reg == IR_NONE && g->ra.promo[L->p0 + k].imm == o->imm) {
				struct val v = val_none();
				v.kind = V_REG;
				v.cls = X64C_GPR;
				v.r[0] = g->ra.promo[L->p0 + k].r[0];
				return v;
			}
	}
	return val_imm(norm_imm((uint64_t)o->imm, t), (uint8_t)x64_reg_class(t));
}

static struct val dst_val(const struct x64_cg *g, const struct ir_insn *in)
{
	if (in == g->fwd_in)
		return val_reg(g, g->fwd_dst);
	if (in->dst == IR_NONE || in->dst >= g->f->nregs || g->ra.loc[in->dst].kind == X64L_FRAME)
		return val_none();
	return val_reg(g, in->dst);
}

static uint8_t load_gpr(struct x64_cg *g, const struct val *v, int w, uint8_t s)
{
	switch (v->kind) {
	case V_REG:
		return v->r[w];
	case V_STACK:
		x64_em_mov_rm(g->C, X64_SZ64, s, SP(v->off + 8u * (uint32_t)w));
		return s;
	case V_IMM:
		x64_em_mov_ri(g->C, X64_SZ64, s, w == 0 ? (int64_t)v->imm : 0);
		return s;
	case V_FRAME:
		x64_em_lea(g->C, s, SP(v->off));
		return s;
	default:
		x64_em_mov_ri(g->C, X64_SZ32, s, 0);
		return s;
	}
}

static uint8_t dst_gpr(const struct val *d, int w, uint8_t s)
{
	return d->kind == V_REG ? d->r[w] : s;
}

static void store_gpr(struct x64_cg *g, const struct val *d, int w, uint8_t src)
{
	if (d->kind == V_REG) {
		if (d->r[w] != src)
			x64_em_mov_rr(g->C, X64_SZ64, d->r[w], src);
		if (d->shadow)
			x64_em_mov_mr(g->C, X64_SZ64, SP(d->off + 8u * (uint32_t)w), src);
	} else if (d->kind == V_STACK) {
		x64_em_mov_mr(g->C, X64_SZ64, SP(d->off + 8u * (uint32_t)w), src);
	}
}

/* The memory operand [v + disp] of an address value v: a slot's address is
 * [rsp + its offset + disp], any other v loaded into s (or its register). */
static struct x64_mem addr_mem(struct x64_cg *g, const struct val *v, uint8_t s, int64_t disp)
{
	if (v->kind == V_FRAME && (int64_t)v->off + disp >= 0 && (int64_t)v->off + disp <= INT32_MAX)
		return SP((uint32_t)((int64_t)v->off + disp));
	return AT(load_gpr(g, v, 0, s), (int32_t)disp);
}

/* The address of the load or store at block b, index i: [base + disp]
 * when the allocator forwarded its field or element there (width 0 in
 * comb[]), else its operand's (addr_mem) */
static struct x64_mem access_mem(struct x64_cg *g, uint32_t b, uint32_t i, const struct val *av, uint8_t s)
{
	uint32_t p = g->ra.pos[b] + i;
	if (g->ra.croot && g->ra.croot[p] != UINT32_MAX && g->ra.comb[g->ra.croot[p]].width == 0 &&
	    g->ra.comb[g->ra.croot[p]].val == IR_NONE) {
		const struct x64_comb *cb = &g->ra.comb[g->ra.croot[p]];
		struct val bv = val_reg(g, cb->base);
		return addr_mem(g, &bv, s, cb->disp);
	}
	return addr_mem(g, av, s, 0);
}

static int is_vfp(uint8_t cls)
{
	return cls == X64C_F32 || cls == X64C_F64 || cls == X64C_V128 || cls == X64C_V256;
}

static int xk_of(uint8_t cls)
{
	return cls == X64C_F32 ? 0 : cls == X64C_F64 ? 1 : cls == X64C_V128 ? 2 : 3;
}

static void emit_sse_rm_sym(struct x64_ctx *C, enum x64_sse_op op, uint8_t rd, uint32_t sym)
{
	struct x64_mi *m = x64_emit(C, XM_SSE_RM_SYM);
	m->aux = (uint8_t)op;
	m->rd = rd;
	m->target = sym;
}

static uint32_t neg_mask_sym(struct x64_ctx *C, int f64)
{
	if (f64) {
		if (C->f64_neg_sym == UINT32_MAX) {
			uint64_t m[2] = {UINT64_C(0x8000000000000000), 0};
			C->f64_neg_sym = x64_add_rodata(C, m, 16, 16);
		}
		return C->f64_neg_sym;
	}
	if (C->f32_neg_sym == UINT32_MAX) {
		uint32_t m[4] = {0x80000000u, 0, 0, 0};
		C->f32_neg_sym = x64_add_rodata(C, m, 16, 16);
	}
	return C->f32_neg_sym;
}

static uint8_t load_fp(struct x64_cg *g, const struct val *v, uint8_t s)
{
	switch (v->kind) {
	case V_REG:
		return v->r[0];
	case V_STACK:
		x64_xmov_rm(g->C, xk_of(v->cls), s, SP(v->off));
		return s;
	case V_IMM:
		if (v->imm == 0) {
			x64_em_sse_rr(g->C, X64_SSE_XORPS, s, s);
			return s;
		}
		if (v->cls == X64C_F32) {
			uint32_t b32 = (uint32_t)v->imm;
			uint32_t sym = b32 == 0x80000000u ? neg_mask_sym(g->C, 0)
							  : x64_add_rodata(g->C, &b32, 4, 4);
			emit_sse_rm_sym(g->C, X64_SSE_MOVSS, s, sym);
		} else {
			uint64_t b64 = v->imm;
			uint32_t sym = b64 == UINT64_C(0x8000000000000000) ? neg_mask_sym(g->C, 1)
									   : x64_add_rodata(g->C, &b64, 8, 8);
			emit_sse_rm_sym(g->C, X64_SSE_MOVSD, s, sym);
		}
		return s;
	default:
		x64_em_sse_rr(g->C, X64_SSE_XORPS, s, s);
		return s;
	}
}

static uint8_t dst_fp(const struct val *d, uint8_t s)
{
	return d->kind == V_REG ? d->r[0] : s;
}

static void store_fp(struct x64_cg *g, const struct val *d, uint8_t src)
{
	if (d->kind == V_REG)
		x64_xmov_rr(g->C, xk_of(d->cls), d->r[0], src);
	else if (d->kind == V_STACK)
		x64_xmov_mr(g->C, xk_of(d->cls), SP(d->off), src);
}

/* rd = rs normalised to t: narrow integers zero- or sign-extended to 32
 * bits, a 4-byte one with the upper half cleared. */
static void norm_gpr(struct x64_cg *g, uint8_t rd, uint8_t rs, const struct type *t)
{
	if (!t || t->kind == TY_BOOL) {
		if (rd != rs)
			x64_em_mov_rr(g->C, X64_SZ32, rd, rs);
		return;
	}
	uint32_t sz = x64_scalar_size(t);
	int sgn = x64_is_signed(t);
	if (sz == 1 || sz == 2) {
		if (sgn)
			x64_em_movsx(g->C, X64_SZ32, (uint8_t)sz, rd, rs);
		else
			x64_em_movzx(g->C, X64_SZ32, (uint8_t)sz, rd, rs);
	} else if (sz == 4) {
		x64_em_mov_rr(g->C, X64_SZ32, rd, rs);
	} else if (rd != rs) {
		x64_em_mov_rr(g->C, X64_SZ64, rd, rs);
	}
}

/* A value of at most 4 bytes C handed over (a C function's result, a
 * parameter of a function C calls): C leaves the bits above its size
 * unspecified (MSVC's GetKeyState returns its SHORT in ax alone); Gyr's
 * are its 32-bit form, normalised, and zero above bit 31, which the
 * selector relies on (a comparison of an i16 with 0 reads 32 bits), as
 * norm_from_c does in the AArch64 backend. */
static void norm_from_c(struct x64_cg *g, uint8_t rd, uint8_t rs, const struct type *t)
{
	uint32_t sz = t ? x64_scalar_size(t) : 8u;
	if (!t || x64_is_float(t) || x64_reg_class(t) != X64C_GPR || sz > 4u) {
		if (rd != rs)
			x64_em_mov_rr(g->C, X64_SZ64, rd, rs);
		return;
	}
	if (t->kind == TY_BOOL)
		x64_em_movzx(g->C, X64_SZ32, 1, rd, rs);
	else
		norm_gpr(g, rd, rs, t);
}

static void copy_val(struct x64_cg *g, const struct val *d, const struct val *s)
{
	if (d->kind == V_NONE)
		return;
	if (is_vfp(d->cls)) {
		struct val s2 = *s;
		if (s2.kind == V_IMM)
			s2.cls = d->cls;
		uint8_t rf = load_fp(g, &s2, dst_fp(d, X64_FSCR0));
		store_fp(g, d, rf);
		return;
	}
	if (d->cls == X64C_PAIR) {
		if (d->kind == V_REG && s->kind == V_REG && d->r[0] == s->r[1]) {
			if (d->r[1] == s->r[0]) {
				x64_em_mov_rr(g->C, X64_SZ64, X64_SCR3, s->r[0]);
				x64_em_mov_rr(g->C, X64_SZ64, d->r[0], s->r[1]);
				x64_em_mov_rr(g->C, X64_SZ64, d->r[1], X64_SCR3);
			} else {
				x64_em_mov_rr(g->C, X64_SZ64, d->r[1], s->r[1]);
				x64_em_mov_rr(g->C, X64_SZ64, d->r[0], s->r[0]);
			}
			if (d->shadow) {
				x64_em_mov_mr(g->C, X64_SZ64, SP(d->off), d->r[0]);
				x64_em_mov_mr(g->C, X64_SZ64, SP(d->off + 8u), d->r[1]);
			}
			return;
		}
		uint8_t r0 = load_gpr(g, s, 0, dst_gpr(d, 0, X64_SCR0));
		store_gpr(g, d, 0, r0);
		uint8_t r1 = load_gpr(g, s, 1, dst_gpr(d, 1, X64_SCR0));
		store_gpr(g, d, 1, r1);
		return;
	}
	uint8_t r0 = load_gpr(g, s, 0, dst_gpr(d, 0, X64_SCR0));
	store_gpr(g, d, 0, r0);
}

/* ---- What x64_simd.c reads and writes values through -------------------------- */

uint8_t x64_v_src(struct x64_cg *g, struct ir_opnd o, uint8_t scratch)
{
	struct val v = val_of(g, &o, otype(g, &o, NULL));
	if (v.kind == V_IMM)
		v.cls = X64C_F64;
	return load_fp(g, &v, scratch);
}

uint8_t x64_v_dst(struct x64_cg *g, uint32_t v, uint8_t scratch)
{
	struct val d = val_reg(g, v);
	return dst_fp(&d, scratch);
}

void x64_v_put(struct x64_cg *g, uint32_t v, uint8_t reg)
{
	struct val d = val_reg(g, v);
	store_fp(g, &d, reg);
}

uint8_t x64_x_src(struct x64_cg *g, struct ir_opnd o, uint8_t sz, uint8_t scratch)
{
	(void)sz;
	struct val v = val_of(g, &o, otype(g, &o, t_uint_bits(64)));
	return load_gpr(g, &v, 0, scratch);
}

uint8_t x64_x_dst(struct x64_cg *g, uint32_t v, uint8_t scratch)
{
	struct val d = val_reg(g, v);
	return dst_gpr(&d, 0, scratch);
}

void x64_x_put(struct x64_cg *g, uint32_t v, uint8_t sz, uint8_t reg)
{
	(void)sz;
	struct val d = val_reg(g, v);
	store_gpr(g, &d, 0, reg);
}

int x64_uses_ymm(const struct x64_cg *g)
{
	/* only a function whose instruction set has AVX2 has YMM registers: an
	 * SSE2 function keeps the 32-byte registers the stage simd split, unused
	 * (docs/simd.md §7), and must not run a VEX instruction */
	const struct program *p = g->C->ir ? g->C->ir->p : NULL;
	if (!((simd_baseline(p) | g->f->feats) & (1u << SIMD_F_AVX2)))
		return 0;
	for (uint32_t r = 0; r < g->f->nregs; r++)
		if (x64_xkind(g->f->regs[r].ty) == 3)
			return 1;
	return 0;
}

/* ---- Parallel moves ------------------------------------------------------------- */

enum { PM_REG, PM_SP, PM_IMM, PM_SPADDR };

struct pm {
	uint8_t dst;
	uint8_t kind;
	uint8_t src;
	int8_t fp;      /* -1 a GPR, else the XMM move kind */
	uint32_t off;
	uint64_t imm;
	int done;
};

static void pmove_class(struct x64_cg *g, struct pm *m, int n, int fpc)
{
	int left = 0;
	for (int i = 0; i < n; i++) {
		if ((m[i].fp >= 0) != fpc)
			continue;
		m[i].done = m[i].kind == PM_REG && m[i].dst == m[i].src;
		left += !m[i].done && m[i].kind == PM_REG;
	}
	while (left > 0) {
		int progress = 0;
		for (int i = 0; i < n; i++) {
			if ((m[i].fp >= 0) != fpc || m[i].done || m[i].kind != PM_REG)
				continue;
			int blocked = 0;
			for (int j = 0; j < n && !blocked; j++)
				blocked = j != i && (m[j].fp >= 0) == fpc && !m[j].done && m[j].kind == PM_REG &&
					  m[j].src == m[i].dst;
			if (blocked)
				continue;
			if (fpc)
				x64_xmov_rr(g->C, m[i].fp, m[i].dst, m[i].src);
			else
				x64_em_mov_rr(g->C, X64_SZ64, m[i].dst, m[i].src);
			m[i].done = 1;
			left--;
			progress = 1;
		}
		if (progress)
			continue;
		int k = 0;
		while ((m[k].fp >= 0) != fpc || m[k].done || m[k].kind != PM_REG)
			k++;
		uint8_t s = m[k].src, tmp = fpc ? X64_FSCR0 : X64_SCR3;
		if (fpc)
			x64_xmov_rr(g->C, m[k].fp == 3 ? 3 : 2, tmp, s);
		else
			x64_em_mov_rr(g->C, X64_SZ64, tmp, s);
		for (int j = 0; j < n; j++)
			if ((m[j].fp >= 0) == fpc && !m[j].done && m[j].kind == PM_REG && m[j].src == s)
				m[j].src = tmp;
	}
	for (int i = 0; i < n; i++) {
		if ((m[i].fp >= 0) != fpc || m[i].done)
			continue;
		if (fpc) {
			if (m[i].kind == PM_SP) {
				x64_xmov_rm(g->C, m[i].fp, m[i].dst, SP(m[i].off));
			} else if (m[i].kind == PM_IMM) {
				struct val v = val_imm(m[i].imm, m[i].fp == 0 ? X64C_F32 : X64C_F64);
				uint8_t r = load_fp(g, &v, m[i].dst);
				x64_xmov_rr(g->C, m[i].fp, m[i].dst, r);
			}
		} else if (m[i].kind == PM_SP) {
			x64_em_mov_rm(g->C, X64_SZ64, m[i].dst, SP(m[i].off));
		} else if (m[i].kind == PM_IMM) {
			x64_em_mov_ri(g->C, X64_SZ64, m[i].dst, (int64_t)m[i].imm);
		} else if (m[i].kind == PM_SPADDR) {
			x64_em_lea(g->C, m[i].dst, SP(m[i].off));
		}
		m[i].done = 1;
	}
}

static void pmove(struct x64_cg *g, struct pm *m, int n)
{
	pmove_class(g, m, n, 0);
	pmove_class(g, m, n, 1);
}

static int pm_one(struct pm *m, int k, uint8_t dst, int8_t fp, const struct val *v, int w)
{
	struct pm *x = &m[k];
	memset(x, 0, sizeof *x);
	x->dst = dst;
	x->fp = fp;
	if (v->kind == V_REG) {
		x->kind = PM_REG;
		x->src = v->r[w];
	} else if (v->kind == V_STACK) {
		x->kind = PM_SP;
		x->off = v->off + 8u * (uint32_t)w;
	} else if (v->kind == V_FRAME && w == 0) {
		x->kind = PM_SPADDR;
		x->off = v->off;
	} else {
		x->kind = PM_IMM;
		x->imm = w == 0 ? v->imm : 0;
	}
	return k + 1;
}

/* v into register r (an XMM for a float or vector), and a pair's second
 * word into r2. */
static int pm_add(struct pm *m, int k, const struct val *v, uint8_t r, uint8_t r2)
{
	if (is_vfp(v->cls))
		return pm_one(m, k, r, (int8_t)xk_of(v->cls), v, 0);
	k = pm_one(m, k, r, -1, v, 0);
	if (v->cls == X64C_PAIR)
		k = pm_one(m, k, r2, -1, v, 1);
	return k;
}

static int pm_addr(struct pm *m, int k, uint8_t dst, uint32_t off)
{
	memset(&m[k], 0, sizeof m[k]);
	m[k].dst = dst;
	m[k].fp = -1;
	m[k].kind = PM_SPADDR;
	m[k].off = off;
	return k + 1;
}

/* ---- Traps and copies ----------------------------------------------------------- */

static void emit_trap(struct x64_cg *g, int reason)
{
	uint32_t sym = x64_need_helper(g->C, X64H_TRAP);
	x64_em_mov_ri(g->C, X64_SZ32, X64_RDI, (uint32_t)reason);
	x64_mark_trap(g->C, reason, g->sp);
	x64_em_call_sym(g->C, sym);
}

/* The trap of a check unless cc holds after it: with opt = "speed" a
 * branch to the trap's call out of line, after the function's blocks, so
 * that a check passed falls through (docs/x64.md §5); else the call
 * skipped by a branch. */
static void trap_unless(struct x64_cg *g, enum x64_cc cc, int reason)
{
	struct x64_ctx *C = g->C;
	if (C->flags & HOST_OPT_SPEED) {
		if (g->nstubs == g->capstubs) {
			uint32_t cap = g->capstubs ? 2u * g->capstubs : 16u;
			struct x64_stub *ns = arena_alloc(C->a, cap * sizeof *ns);
			if (g->nstubs)
				memcpy(ns, g->stubs, g->nstubs * sizeof *ns);
			g->stubs = ns;
			g->capstubs = cap;
		}
		struct x64_stub *st = &g->stubs[g->nstubs++];
		st->lbl = x64_new_label(C);
		st->reason = reason;
		st->sp = g->sp;
		x64_em_jcc(C, (enum x64_cc)(cc ^ 1), st->lbl);
		return;
	}
	uint32_t ok = x64_new_label(C);
	x64_em_jcc(C, cc, ok);
	emit_trap(g, reason);
	x64_place_label(C, ok);
}

/* The out-of-line trap calls, where the blocks end (before the epilogue,
 * the frame as the body has it) */
void x64_emit_stubs(struct x64_cg *g)
{
	for (uint32_t k = 0; k < g->nstubs; k++) {
		x64_place_label(g->C, g->stubs[k].lbl);
		g->sp = g->stubs[k].sp;
		x64_mark_line(g->C, g->sp);
		emit_trap(g, g->stubs[k].reason);
	}
}

/* n bytes from [rdx] to [rcx]: unrolled to 64 bytes, else a loop of eight
 * at a time with eax counting; r11 carries the bytes. advance: rcx and rdx
 * end n bytes on (the loop moves them anyway). */
static void emit_copy(struct x64_cg *g, uint32_t n, int advance)
{
	struct x64_ctx *C = g->C;
	uint32_t o = 0;
	if (n > 128u) {
		/* 32 bytes a turn through xmm15 and xmm14 (movdqu: any alignment) */
		uint32_t loop = x64_new_label(C);
		x64_em_mov_ri(C, X64_SZ32, X64_RAX, n / 32u);
		x64_place_label(C, loop);
		x64_xmov_rm(C, 2, X64_FSCR1, AT(X64_RDX, 0));
		x64_xmov_rm(C, 2, X64_FSCR0, AT(X64_RDX, 16));
		x64_xmov_mr(C, 2, AT(X64_RCX, 0), X64_FSCR1);
		x64_xmov_mr(C, 2, AT(X64_RCX, 16), X64_FSCR0);
		x64_em_add_imm(C, X64_RDX, X64_RDX, 32);
		x64_em_add_imm(C, X64_RCX, X64_RCX, 32);
		x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ32, X64_RAX, 1);
		x64_em_jcc(C, X64_CC_NE, loop);
		n %= 32u;
	}
	for (; o + 16u <= n; o += 16u) {
		x64_xmov_rm(C, 2, X64_FSCR1, AT(X64_RDX, (int32_t)o));
		x64_xmov_mr(C, 2, AT(X64_RCX, (int32_t)o), X64_FSCR1);
	}
	while (o < n) {
		uint32_t rem = n - o, step = rem >= 8 ? 8u : rem >= 4 ? 4u : rem >= 2 ? 2u : 1u;
		x64_em_load(C, step, 0, X64_SCR3, AT(X64_RDX, (int32_t)o));
		x64_em_store(C, step, AT(X64_RCX, (int32_t)o), X64_SCR3);
		o += step;
	}
	if (advance && n) {
		x64_em_add_imm(C, X64_RDX, X64_RDX, n);
		x64_em_add_imm(C, X64_RCX, X64_RCX, n);
	}
}

/* rcx = the value v (an address), rdx = the value s */
static void emit_rcx_rdx(struct x64_cg *g, const struct val *d, const struct val *s)
{
	struct pm m[2];
	int nm = pm_add(m, 0, d, X64_RCX, 0);
	nm = pm_add(m, nm, s, X64_RDX, 0);
	pmove(g, m, nm);
}

/* ---- Entry ---------------------------------------------------------------------- */

void x64_gen_entry(struct x64_cg *g)
{
	const struct ir_func *f = g->f;
	const struct x64_abi *fa = g->abi;
	struct pm m[2 * (IR_MAX_ARGS + 2)];
	int nm = 0;
	/* the caller's outgoing arguments: above pushed regs, rbp and return address */
	uint32_t in_base = g->frame + g->saved_bytes + (g->fp && g->has_frame ? 8u : 0u) + 8u;

	for (uint32_t j = 0; j < fa->np && j < f->nregs; j++) {
		struct val dst = val_reg(g, j);
		if (j == 0 && f->sret && fa->ret_agg) {
			if (dst.kind == V_REG) {
				nm = pm_addr(m, nm, dst.r[0], g->res_slot);
			} else if (dst.kind == V_STACK) {
				x64_em_lea(g->C, X64_SCR0, SP(g->res_slot));
				x64_em_mov_mr(g->C, X64_SZ64, SP(dst.off), X64_SCR0);
			}
			continue;
		}
		if (!fa->nwords[j])
			continue;
		if (fa->byval[j] && !fa->byref[j]) {
			uint32_t at;
			if (fa->reg[j] >= 0) {
				at = g->psave[j];
				x64_em_mov_mr(g->C, X64_SZ64, SP(at), (uint8_t)fa->reg[j]);
				if (fa->nwords[j] == 2)
					x64_em_mov_mr(g->C, X64_SZ64, SP(at + 8u), fa->reg2[j]);
			} else {
				at = in_base + fa->stk_off[j];
			}
			if (dst.kind == V_REG) {
				nm = pm_addr(m, nm, dst.r[0], at);
			} else if (dst.kind == V_STACK) {
				x64_em_lea(g->C, X64_SCR0, SP(at));
				x64_em_mov_mr(g->C, X64_SZ64, SP(dst.off), X64_SCR0);
			}
			continue;
		}
		if (dst.kind == V_NONE)
			continue;
		if (is_vfp(fa->cls[j])) {
			int k = xk_of(fa->cls[j]);
			if (fa->reg[j] >= 0) {
				if (dst.kind == V_REG) {
					memset(&m[nm], 0, sizeof m[nm]);
					m[nm].dst = dst.r[0];
					m[nm].kind = PM_REG;
					m[nm].src = (uint8_t)fa->reg[j];
					m[nm++].fp = (int8_t)k;
				} else {
					x64_xmov_mr(g->C, k, SP(dst.off), (uint8_t)fa->reg[j]);
				}
			} else {
				uint32_t from = in_base + fa->stk_off[j];
				if (dst.kind == V_REG) {
					memset(&m[nm], 0, sizeof m[nm]);
					m[nm].dst = dst.r[0];
					m[nm].kind = PM_SP;
					m[nm].off = from;
					m[nm++].fp = (int8_t)k;
				} else {
					x64_xmov_rm(g->C, k, X64_FSCR0, SP(from));
					x64_xmov_mr(g->C, k, SP(dst.off), X64_FSCR0);
				}
			}
			continue;
		}
		for (uint32_t w = 0; w < fa->nwords[j]; w++) {
			if (fa->reg[j] >= 0) {
				uint8_t src = w ? fa->reg2[j] : (uint8_t)fa->reg[j];
				if (dst.kind == V_REG) {
					memset(&m[nm], 0, sizeof m[nm]);
					m[nm].dst = dst.r[w];
					m[nm].kind = PM_REG;
					m[nm].src = src;
					m[nm++].fp = -1;
				} else {
					x64_em_mov_mr(g->C, X64_SZ64, SP(dst.off + 8u * w), src);
				}
			} else {
				uint32_t from = in_base + fa->stk_off[j] + 8u * w;
				if (dst.kind == V_REG) {
					memset(&m[nm], 0, sizeof m[nm]);
					m[nm].dst = dst.r[w];
					m[nm].kind = PM_SP;
					m[nm].off = from;
					m[nm++].fp = -1;
				} else {
					x64_em_mov_rm(g->C, X64_SZ64, X64_SCR0, SP(from));
					x64_em_mov_mr(g->C, X64_SZ64, SP(dst.off + 8u * w), X64_SCR0);
				}
			}
		}
	}
	pmove(g, m, nm);
	/* a function C calls: its narrow parameters as Gyr holds them */
	if (f->flags & (IRF_CCALLBACK | IRF_EXPORT)) {
		for (uint32_t j = 0; j < fa->np && j < f->nregs; j++) {
			struct type *t = f->regs[j].ty;
			if ((j == 0 && f->sret) || fa->byval[j] || !t || x64_is_float(t) ||
			    x64_reg_class(t) != X64C_GPR || x64_scalar_size(t) > 4u)
				continue;
			struct val v = val_reg(g, j);
			if (v.kind == V_REG) {
				norm_from_c(g, v.r[0], v.r[0], t);
			} else if (v.kind == V_STACK) {
				uint8_t r = load_gpr(g, &v, 0, X64_SCR0);
				norm_from_c(g, r, r, t);
				store_gpr(g, &v, 0, r);
			}
		}
	}
}

/* ---- Comparisons ------------------------------------------------------------------ */

static enum x64_cc int_cc(int op, int sgn)
{
	switch (op) {
	case IR_EQ: return X64_CC_E;
	case IR_NE: return X64_CC_NE;
	case IR_LT: return sgn ? X64_CC_L : X64_CC_B;
	case IR_LE: return sgn ? X64_CC_LE : X64_CC_BE;
	case IR_GT: return sgn ? X64_CC_G : X64_CC_A;
	default: return sgn ? X64_CC_GE : X64_CC_AE;
	}
}

/* cmp a, b for an integer of t's size */
static void emit_icmp(struct x64_cg *g, const struct type *t, const struct val *a, const struct val *b)
{
	uint8_t sz = szof(x64_scalar_size(t));
	int fits = b->kind == V_IMM &&
		   (sz == X64_SZ32 || ((int64_t)b->imm >= INT32_MIN && (int64_t)b->imm <= INT32_MAX));
	/* a spilled first operand: cmp's memory form, against an immediate or
	 * a register (no reload into a scratch register first, §5) */
	if (a->kind == V_STACK && (fits || b->kind == V_REG)) {
		if (fits) {
			x64_em_alu_mi(g->C, X64_ALU_CMP, sz, SP(a->off),
				      sz == X64_SZ32 ? (int32_t)(uint32_t)b->imm : (int32_t)(int64_t)b->imm);
			return;
		}
		struct x64_mi *mi = x64_emit(g->C, XM_ALU_MR);
		mi->aux = X64_ALU_CMP;
		mi->sz = sz;
		mi->rs = b->r[0];
		mi->mem = SP(a->off);
		return;
	}
	uint8_t ra = load_gpr(g, a, 0, X64_SCR0);
	if (b->kind == V_IMM && (sz == X64_SZ32 || ((int64_t)b->imm >= INT32_MIN && (int64_t)b->imm <= INT32_MAX))) {
		x64_em_alu_ri(g->C, X64_ALU_CMP, sz, ra, sz == X64_SZ32 ? (int32_t)(uint32_t)b->imm : (int64_t)b->imm);
		return;
	}
	if (b->kind == V_STACK) {   /* a spilled operand: cmp's memory form */
		struct x64_mi *mi = x64_emit(g->C, XM_ALU_RM);
		mi->aux = X64_ALU_CMP;
		mi->sz = sz;
		mi->rd = ra;
		mi->mem = SP(b->off);
		return;
	}
	uint8_t rb = load_gpr(g, b, 0, X64_SCR3);
	x64_em_alu_rr(g->C, X64_ALU_CMP, sz, ra, rb);
}

/* ucomiss/ucomisd for op (an ordered comparison: the condition is false
 * when either is NaN); returns the condition. EQ and NE are not here. */
static enum x64_cc emit_fcmp(struct x64_cg *g, const struct type *t, int op, const struct val *a,
			     const struct val *b)
{
	enum x64_sse_op u = t->bits == 32 ? X64_SSE_UCOMISS : X64_SSE_UCOMISD;
	uint8_t ra = load_fp(g, a, X64_FSCR0);
	uint8_t rb = load_fp(g, b, X64_FSCR1);
	if (op == IR_LT || op == IR_LE) {
		x64_em_sse_rr(g->C, u, rb, ra);
		return op == IR_LT ? X64_CC_A : X64_CC_AE;
	}
	x64_em_sse_rr(g->C, u, ra, rb);
	return op == IR_GT ? X64_CC_A : op == IR_GE ? X64_CC_AE : X64_CC_E;
}

/* the condition emit_fcmp leaves for an ordered comparison */
static enum x64_cc emit_fcmp_cc(int op)
{
	return op == IR_LT || op == IR_GT ? X64_CC_A : X64_CC_AE;
}

/* rd = (a op b) as 0 or 1 */
static void emit_cmp_value(struct x64_cg *g, const struct type *t, int op, const struct val *a,
			   const struct val *b, uint8_t rd)
{
	if (x64_is_float(t)) {
		enum x64_cc cc = emit_fcmp(g, t, op, a, b);
		if (op == IR_EQ || op == IR_NE) {
			/* equal and ordered; not equal or unordered */
			x64_em_setcc(g->C, op == IR_EQ ? X64_CC_E : X64_CC_NE, rd);
			x64_em_setcc(g->C, op == IR_EQ ? X64_CC_NP : X64_CC_P, X64_SCR3);
			x64_em_alu_rr(g->C, op == IR_EQ ? X64_ALU_AND : X64_ALU_OR, X64_SZ32, rd, X64_SCR3);
			return;
		}
		x64_em_setcc(g->C, cc, rd);
		return;
	}
	emit_icmp(g, t, a, b);
	x64_em_setcc(g->C, int_cc(op, x64_is_signed(t)), rd);
}

/* ---- Overflow ----------------------------------------------------------------------- */

/* Sets the flags for overflow of a op b and returns the condition that
 * holds when it overflows. */
static enum x64_cc emit_ovf_cond(struct x64_cg *g, int op, const struct type *t, const struct val *a,
				 const struct val *b)
{
	struct x64_ctx *C = g->C;
	uint32_t sz = x64_scalar_size(t);
	int sgn = x64_is_signed(t);
	uint8_t w = szof(sz);
	uint8_t ra = load_gpr(g, a, 0, X64_SCR0);
	uint8_t rb = load_gpr(g, b, 0, X64_SCR1);
	int add = op == IR_OVF_ADD || op == IR_CHECK_ADD;
	if (add || op == IR_OVF_SUB || op == IR_CHECK_SUB) {
		x64_em_mov_rr(C, w, X64_RDX, ra);
		x64_em_alu_rr(C, add ? X64_ALU_ADD : X64_ALU_SUB, w, X64_RDX, rb);
		if (sz == 4 || sz == 8)
			return sgn ? X64_CC_O : X64_CC_B;
		norm_gpr(g, X64_SCR3, X64_RDX, t);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ32, X64_RDX, X64_SCR3);
		return X64_CC_NE;
	}
	if (sz < 4) {
		x64_em_mov_rr(C, X64_SZ32, X64_RDX, ra);
		struct x64_mi *m = x64_emit(C, XM_IMUL_RR);
		m->sz = X64_SZ32;
		m->rd = X64_RDX;
		m->rs = rb;
		norm_gpr(g, X64_SCR3, X64_RDX, t);
		x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ32, X64_RDX, X64_SCR3);
		return X64_CC_NE;
	}
	if (sgn || sz == 4) {
		/* signed: imul sets OF; unsigned 32: the 64-bit product's top half */
		uint8_t ms = sz == 4 && !sgn ? X64_SZ64 : w;
		x64_em_mov_rr(C, w, X64_RDX, ra);
		struct x64_mi *m = x64_emit(C, XM_IMUL_RR);
		m->sz = ms;
		m->rd = X64_RDX;
		m->rs = rb;
		if (sgn)
			return X64_CC_O;
		x64_em_shift_ri(C, X64_SH_SHR, X64_SZ64, X64_RDX, 32);
		x64_em_test_rr(C, X64_SZ64, X64_RDX, X64_RDX);
		return X64_CC_NE;
	}
	/* unsigned 64: mul sets CF and OF when rdx is not zero */
	if (ra != X64_RAX)
		x64_em_mov_rr(C, X64_SZ64, X64_RAX, ra);
	x64_em_unary(C, X64_UN_MUL, X64_SZ64, rb);
	return X64_CC_O;
}

static void gen_check(struct x64_cg *g, const struct ir_insn *in)
{
	struct x64_ctx *C = g->C;
	struct type *t = in->ty;
	if (!t && in->n > 0)
		t = otype(g, &in->a[0], t_uint_bits(64));
	switch (in->op) {
	case IR_CHECK_ADD:
	case IR_CHECK_SUB:
	case IR_CHECK_MUL: {
		struct val a = val_of(g, &in->a[0], t), b = val_of(g, &in->a[1], t);
		enum x64_cc cc = emit_ovf_cond(g, in->op, t, &a, &b);
		trap_unless(g, (enum x64_cc)(cc ^ 1), in->aux);
		break;
	}
	case IR_CHECK_DIV: {
		uint32_t sz = x64_scalar_size(t);
		uint8_t w = szof(sz);
		struct val b = val_of(g, &in->a[1], t);
		uint8_t rb = load_gpr(g, &b, 0, X64_SCR1);
		x64_em_test_rr(C, w, rb, rb);
		trap_unless(g, X64_CC_NE, in->aux);
		if (x64_is_signed(t)) {
			struct val a = val_of(g, &in->a[0], t);
			uint8_t ra = load_gpr(g, &a, 0, X64_SCR0);
			int64_t smin = sz == 1 ? (int64_t)0xFFFFFF80 : sz == 2 ? (int64_t)0xFFFF8000
				: sz == 4 ? (int64_t)0x80000000 : INT64_MIN;
			uint32_t ok = x64_new_label(C);
			if (sz == 8) {
				x64_em_mov_ri(C, X64_SZ64, X64_SCR3, smin);
				x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, ra, X64_SCR3);
			} else {
				x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, ra, (int32_t)smin);
			}
			x64_em_jcc(C, X64_CC_NE, ok);
			x64_em_alu_ri(C, X64_ALU_CMP, w, rb, -1);
			x64_em_jcc(C, X64_CC_NE, ok);
			emit_trap(g, in->aux);   /* MIN / -1: div_zero (docs/ir.md §5) */
			x64_place_label(C, ok);
		}
		break;
	}
	case IR_CHECK_NEG: {
		if (!x64_is_signed(t))
			break;
		uint32_t sz = x64_scalar_size(t);
		struct val a = val_of(g, &in->a[0], t);
		uint8_t ra = load_gpr(g, &a, 0, X64_SCR0);
		int64_t smin = sz == 1 ? (int64_t)0xFFFFFF80 : sz == 2 ? (int64_t)0xFFFF8000
			: sz == 4 ? (int64_t)0x80000000 : INT64_MIN;
		uint32_t ok = x64_new_label(C);
		if (sz == 8) {
			x64_em_mov_ri(C, X64_SZ64, X64_SCR3, smin);
			x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, ra, X64_SCR3);
		} else {
			x64_em_alu_ri(C, X64_ALU_CMP, X64_SZ32, ra, (int32_t)smin);
		}
		(void)ok;
		trap_unless(g, X64_CC_NE, in->aux);
		break;
	}
	case IR_CHECK_SHIFT: {
		uint32_t bits = 8u * x64_scalar_size(t);
		struct type *nt = otype(g, &in->a[0], t_uint_bits(64));
		struct val s = val_of(g, &in->a[0], nt);
		uint8_t rs = load_gpr(g, &s, 0, X64_SCR0);
		x64_em_alu_ri(C, X64_ALU_CMP, szof(x64_scalar_size(nt)), rs, bits);
		trap_unless(g, X64_CC_B, in->aux);
		break;
	}
	case IR_CHECK_LT:
	case IR_CHECK_LE: {
		struct type *ct = otype(g, &in->a[0], otype(g, &in->a[1], t_uint_bits(64)));
		struct val a = val_of(g, &in->a[0], ct), b = val_of(g, &in->a[1], ct);
		uint32_t ok = x64_new_label(C);
		enum x64_cc cc = in->op == IR_CHECK_LT ? X64_CC_B : X64_CC_BE;
		if (a.kind == V_IMM && b.kind != V_IMM && a.imm <= INT32_MAX) {
			uint8_t rb = load_gpr(g, &b, 0, X64_SCR3);
			x64_em_alu_ri(C, X64_ALU_CMP, szof(x64_scalar_size(ct)), rb, (int64_t)a.imm);
			cc = in->op == IR_CHECK_LT ? X64_CC_A : X64_CC_AE;
		} else {
			emit_icmp(g, ct, &a, &b);
		}
		(void)ok;
		trap_unless(g, cc, in->aux);
		break;
	}
	default:
		break;
	}
}

/* ---- Casts -------------------------------------------------------------------------- */

static void emit_rev_bytes(struct x64_cg *g, uint8_t rd, uint8_t rs, uint32_t sz, int sgn)
{
	struct x64_mi *m;
	if (sz < 2) {
		if (rd != rs)
			x64_em_mov_rr(g->C, X64_SZ64, rd, rs);
		return;
	}
	x64_em_mov_rr(g->C, sz == 8 ? X64_SZ64 : X64_SZ32, rd, rs);
	m = x64_emit(g->C, XM_BSWAP);
	m->sz = sz == 8 ? X64_SZ64 : X64_SZ32;
	m->rd = rd;
	if (sz == 2)
		x64_em_shift_ri(g->C, sgn ? X64_SH_SAR : X64_SH_SHR, X64_SZ32, rd, 16);
}

/* a float constant of bits (f32 or f64) into xmm via RIP-relative .rodata */
static void fconst(struct x64_cg *g, int f64, double v, uint8_t xmm)
{
	if (f64) {
		uint64_t bits;
		memcpy(&bits, &v, 8);
		if (bits == 0) {
			x64_em_sse_rr(g->C, X64_SSE_XORPD, xmm, xmm);
			return;
		}
		uint32_t sym = bits == UINT64_C(0x8000000000000000) ? neg_mask_sym(g->C, 1)
								    : x64_add_rodata(g->C, &bits, 8, 8);
		emit_sse_rm_sym(g->C, X64_SSE_MOVSD, xmm, sym);
	} else {
		float f = (float)v;
		uint32_t b32;
		memcpy(&b32, &f, 4);
		if (b32 == 0) {
			x64_em_sse_rr(g->C, X64_SSE_XORPS, xmm, xmm);
			return;
		}
		uint32_t sym = b32 == 0x80000000u ? neg_mask_sym(g->C, 0)
						  : x64_add_rodata(g->C, &b32, 4, 4);
		emit_sse_rm_sym(g->C, X64_SSE_MOVSS, xmm, sym);
	}
}

/* rd = the float in xa as an integer of ts bytes, saturating to its range
 * and NaN to 0, as AArch64's fcvtz and `as` do (docs/ir.md §2.6) */
static void emit_f2i(struct x64_cg *g, uint8_t rd, uint8_t xa, int f64, uint32_t ts, int sgn)
{
	struct x64_ctx *C = g->C;
	enum x64_sse_op u = f64 ? X64_SSE_UCOMISD : X64_SSE_UCOMISS;
	uint32_t bits = 8u * ts;
	uint32_t done = x64_new_label(C), nan = x64_new_label(C), lo = x64_new_label(C);
	uint32_t hi = x64_new_label(C), conv = x64_new_label(C);
	x64_em_sse_rr(C, u, xa, xa);
	x64_em_jcc(C, X64_CC_P, nan);
	double top = sgn ? __builtin_ldexp(1.0, (int)bits - 1) : __builtin_ldexp(1.0, (int)bits);
	fconst(g, f64, top, X64_FSCR1);
	x64_em_sse_rr(C, u, xa, X64_FSCR1);
	x64_em_jcc(C, X64_CC_AE, hi);
	fconst(g, f64, sgn ? -top : 0.0, X64_FSCR1);
	x64_em_sse_rr(C, u, X64_FSCR1, xa);
	x64_em_jcc(C, X64_CC_AE, lo);
	x64_place_label(C, conv);
	uint8_t csz = ts == 8 || (!sgn && ts == 4) ? X64_SZ64 : X64_SZ32;
	if (ts == 8 && !sgn) {
		/* at or over 2^63: less 2^63, converted, the top bit set */
		uint32_t small = x64_new_label(C);
		fconst(g, f64, __builtin_ldexp(1.0, 63), X64_FSCR1);
		x64_em_sse_rr(C, u, xa, X64_FSCR1);
		x64_em_jcc(C, X64_CC_B, small);
		x64_xmov_rr(C, 2, X64_FSCR2, xa);
		x64_em_sse_rr(C, f64 ? X64_SSE_SUBSD : X64_SSE_SUBSS, X64_FSCR2, X64_FSCR1);
		struct x64_mi *m = x64_emit(C, f64 ? XM_CVTTSD2SI : XM_CVTTSS2SI);
		m->sz = X64_SZ64;
		m->rd = rd;
		m->rs = X64_FSCR2;
		x64_em_mov_ri(C, X64_SZ64, X64_SCR3, INT64_MIN);
		x64_em_alu_rr(C, X64_ALU_XOR, X64_SZ64, rd, X64_SCR3);
		x64_em_jmp(C, done);
		x64_place_label(C, small);
	}
	struct x64_mi *m = x64_emit(C, f64 ? XM_CVTTSD2SI : XM_CVTTSS2SI);
	m->sz = csz;
	m->rd = rd;
	m->rs = xa;
	x64_em_jmp(C, done);
	x64_place_label(C, hi);
	if (ts == 8)
		x64_em_mov_ri(C, X64_SZ64, rd, sgn ? INT64_MAX : -1);
	else
		x64_em_mov_ri(C, X64_SZ32, rd, sgn ? (int64_t)((UINT64_C(1) << (bits - 1)) - 1)
							: (int64_t)((UINT64_C(1) << bits) - 1));
	x64_em_jmp(C, done);
	x64_place_label(C, lo);
	if (sgn && ts == 8)
		x64_em_mov_ri(C, X64_SZ64, rd, INT64_MIN);
	else
		x64_em_mov_ri(C, X64_SZ32, rd, sgn ? (int64_t)(uint32_t)(-(int64_t)(UINT64_C(1) << (bits - 1))) : 0);
	x64_em_jmp(C, done);
	x64_place_label(C, nan);
	x64_em_mov_ri(C, X64_SZ32, rd, 0);
	x64_place_label(C, done);
}

static void gen_cast(struct x64_cg *g, const struct val *d, const struct val *a,
		     const struct type *ft, const struct type *tt)
{
	struct x64_ctx *C = g->C;
	if (d->kind == V_NONE)
		return;
	int ff = x64_is_float(ft), tf = x64_is_float(tt);
	if (ff && tf) {
		uint8_t ra = load_fp(g, a, X64_FSCR0), rd = dst_fp(d, X64_FSCR0);
		if (ft->bits == tt->bits)
			x64_xmov_rr(C, 2, rd, ra);
		else
			x64_em_sse_rr(C, ft->bits == 32 ? X64_SSE_CVTSS2SD : X64_SSE_CVTSD2SS, rd, ra);
		store_fp(g, d, rd);
		return;
	}
	if (!ff && tf) {
		uint32_t fs = x64_scalar_size(ft);
		int fsgn = x64_is_signed(ft), f64 = tt->bits == 64;
		uint8_t ra = load_gpr(g, a, 0, X64_SCR0), rd = dst_fp(d, X64_FSCR0);
		uint8_t op = f64 ? XM_CVTSI2SD : XM_CVTSI2SS;
		if (x64_is_endian_be(ft) && fs > 1) {
			emit_rev_bytes(g, X64_SCR0, ra, fs, fsgn);
			ra = X64_SCR0;
		}
		x64_em_sse_rr(C, X64_SSE_XORPS, rd, rd);   /* no partial dependency, no stale lanes */
		if (fs == 8 && !fsgn) {
			uint32_t big = x64_new_label(C), done = x64_new_label(C);
			x64_em_test_rr(C, X64_SZ64, ra, ra);
			x64_em_jcc(C, X64_CC_S, big);
			struct x64_mi *m = x64_emit(C, op);
			m->sz = X64_SZ64;
			m->rd = rd;
			m->rs = ra;
			x64_em_jmp(C, done);
			x64_place_label(C, big);
			/* halved, its low bit kept, converted and doubled */
			x64_em_mov_rr(C, X64_SZ64, X64_SCR3, ra);
			x64_em_shift_ri(C, X64_SH_SHR, X64_SZ64, X64_SCR3, 1);
			x64_em_mov_rr(C, X64_SZ32, X64_SCR4, ra);
			x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_SCR4, 1);
			x64_em_alu_rr(C, X64_ALU_OR, X64_SZ64, X64_SCR3, X64_SCR4);
			m = x64_emit(C, op);
			m->sz = X64_SZ64;
			m->rd = rd;
			m->rs = X64_SCR3;
			x64_em_sse_rr(C, f64 ? X64_SSE_ADDSD : X64_SSE_ADDSS, rd, rd);
			x64_place_label(C, done);
		} else {
			/* a signed value of 4 bytes or fewer is sign-extended to 32 bits,
			 * an unsigned one zero-extended to 64 */
			struct x64_mi *m = x64_emit(C, op);
			m->sz = fs == 8 || !fsgn ? X64_SZ64 : X64_SZ32;
			m->rd = rd;
			m->rs = ra;
		}
		store_fp(g, d, rd);
		return;
	}
	if (ff && !tf) {
		uint32_t ts = x64_scalar_size(tt);
		int tsgn = x64_is_signed(tt);
		uint8_t ra = load_fp(g, a, X64_FSCR0), rd = dst_gpr(d, 0, X64_SCR0);
		if (tt->kind == TY_BOOL) {
			ts = 1;
			tsgn = 0;
		}
		emit_f2i(g, rd, ra, ft->bits == 64, ts ? ts : 8, tsgn);
		store_gpr(g, d, 0, rd);
		return;
	}
	uint32_t fs = x64_scalar_size(ft), ts = x64_scalar_size(tt);
	int fsgn = x64_is_signed(ft), tsgn = x64_is_signed(tt);
	uint8_t rd = dst_gpr(d, 0, X64_SCR0), ra = load_gpr(g, a, 0, rd);
	if (x64_is_endian_be(ft) && fs > 1) {
		emit_rev_bytes(g, X64_SCR0, ra, fs, fsgn);
		ra = X64_SCR0;
	}
	if (ts == 8 && fs < 8) {
		if (fsgn)   /* narrower signed values are sign-extended to 32 bits */
			x64_em_movsx(C, X64_SZ64, X64_SZ32, rd, ra);
		else
			x64_em_mov_rr(C, X64_SZ32, rd, ra);
	} else if (ts == 4) {
		x64_em_mov_rr(C, X64_SZ32, rd, ra);
	} else if (ts < 4) {
		norm_gpr(g, rd, ra, tt);
	} else if (rd != ra) {
		x64_em_mov_rr(C, X64_SZ64, rd, ra);
	}
	if (x64_is_endian_be(tt) && ts > 1)
		emit_rev_bytes(g, rd, rd, ts, tsgn);
	store_gpr(g, d, 0, rd);
}

/* ---- Bounds of unsigned values (ported from a64_sel.c) -------------------- */

static uint64_t ub_type_max(const struct type *t)
{
	if (!t)
		return UINT64_MAX;
	if (t->kind == TY_BOOL)
		return 1;
	if (t->kind != TY_INT || x64_is_signed(t) || x64_is_endian_be(t) || x64_is_float(t))
		return UINT64_MAX;
	uint32_t sz = x64_scalar_size(t);
	return sz >= 8 || sz == 0 ? UINT64_MAX : (UINT64_C(1) << (8u * sz)) - 1u;
}

static uint64_t ub_opnd(const struct x64_cg *g, const struct ir_opnd *o, const struct type *t)
{
	if (o->kind == IRO_IMM) {
		uint64_t m = ub_type_max(t);
		return m == UINT64_MAX ? (uint64_t)o->imm : ((uint64_t)o->imm & m);
	}
	if (o->reg >= g->f->nregs)
		return UINT64_MAX;
	uint64_t m = ub_type_max(rty(g, o->reg));
	return g->ub && g->ub[o->reg] < m ? g->ub[o->reg] : m;
}

static uint64_t ub_raw(const struct x64_cg *g, const struct ir_insn *in)
{
	struct type *dt = in->dst != IR_NONE ? rty(g, in->dst) : NULL;
	if (in->op == IR_CAST && dt && dt->kind == TY_INT && x64_is_signed(dt) && x64_scalar_size(dt) == 8 &&
	    in->a[0].kind == IRO_REG) {
		struct type *ft = rty(g, in->a[0].reg);
		if (ft && ft->kind == TY_INT && !x64_is_signed(ft) && !x64_is_endian_be(ft))
			return ub_opnd(g, &in->a[0], ft);
		return UINT64_MAX;
	}
	if (ub_type_max(dt) == UINT64_MAX && !(dt && dt->kind == TY_INT && !x64_is_signed(dt) &&
					       !x64_is_endian_be(dt)))
		return UINT64_MAX;
	uint64_t x = in->n > 0 ? ub_opnd(g, &in->a[0], dt) : UINT64_MAX;
	uint64_t y = in->n > 1 ? ub_opnd(g, &in->a[1], dt) : UINT64_MAX;
	switch (in->op) {
	case IR_COPY:
		return x;
	case IR_ADD:
		return x > UINT64_MAX - y ? UINT64_MAX : x + y;
	case IR_MUL:
		return x && y > UINT64_MAX / x ? UINT64_MAX : x * y;
	case IR_AND:
		return x < y ? x : y;
	case IR_OR:
	case IR_XOR: {
		uint64_t m = x > y ? x : y;
		return m == 0 ? 0 : m >> 63 ? UINT64_MAX : (UINT64_C(1) << (64 - __builtin_clzll(m))) - 1u;
	}
	case IR_SHL:
		if (in->a[1].kind != IRO_IMM || in->a[1].imm < 0 || in->a[1].imm >= 64)
			return UINT64_MAX;
		return x > (UINT64_MAX >> in->a[1].imm) ? UINT64_MAX : x << in->a[1].imm;
	case IR_SHR:
		if (in->a[1].kind != IRO_IMM)
			return x;
		return in->a[1].imm >= 64 ? 0 : x >> in->a[1].imm;
	case IR_DIV:
		return x;
	case IR_REM:
		if (in->a[1].kind == IRO_IMM && y)
			return x < y - 1u ? x : y - 1u;
		return x;
	case IR_CAST: {
		struct type *ft = in->a[0].kind == IRO_REG ? rty(g, in->a[0].reg) : dt;
		if (!ft || !(ft->kind == TY_BOOL || (ft->kind == TY_INT && !x64_is_signed(ft) &&
						     !x64_is_endian_be(ft) && !x64_is_float(ft))))
			return UINT64_MAX;
		return ub_opnd(g, &in->a[0], ft);
	}
	case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE:
		return 1;
	default:
		return UINT64_MAX;
	}
}

static int same_opnd_x64(const struct ir_opnd *a, const struct ir_opnd *b)
{
	return a->kind == b->kind && (a->kind == IRO_REG ? a->reg == b->reg : a->imm == b->imm);
}

static uint64_t ub_raw_at(const struct x64_cg *g, const struct ir_block *bl, uint32_t i)
{
	const struct ir_insn *in = &bl->ins[i];
	if (in->op == IR_SUB && i > 0 && bl->ins[i - 1u].op == IR_CHECK_SUB &&
	    same_opnd_x64(&bl->ins[i - 1u].a[0], &in->a[0]) && same_opnd_x64(&bl->ins[i - 1u].a[1], &in->a[1])) {
		struct type *dt = in->dst != IR_NONE ? rty(g, in->dst) : NULL;
		if (dt && dt->kind == TY_INT && !x64_is_signed(dt) && !x64_is_endian_be(dt))
			return ub_opnd(g, &in->a[0], dt);
	}
	return ub_raw(g, in);
}

#define X64_UB_ROUNDS 8
void x64_bounds(struct x64_cg *g)
{
	const struct ir_func *f = g->f;
	uint32_t nr = f->nregs;
	g->ub = arena_alloc(g->C->a, (nr + 1) * sizeof *g->ub);
	uint8_t *top = arena_alloc(g->C->a, nr + 1);
	for (uint32_t r = 0; r < nr; r++) {
		g->ub[r] = r < f->nparams ? ub_type_max(f->regs[r].ty) : 0;
		top[r] = 0;
	}
	for (uint32_t round = 0;; round++) {
		int changed = 0;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				uint32_t d = in->dst;
				if (d == IR_NONE || d >= nr || top[d])
					continue;
				uint64_t m = ub_type_max(f->regs[d].ty), v;
				if (in->op == IR_CALL || in->op == IR_INTRINSIC || in->op == IR_LOAD)
					v = m;
				else
					v = ub_raw_at(g, &f->blocks[b], i);
				if (v > m)
					v = m;
				if (v > g->ub[d]) {
					g->ub[d] = round >= X64_UB_ROUNDS ? m : v;
					if (round >= X64_UB_ROUNDS)
						top[d] = 1;
					changed = 1;
				}
			}
		if (!changed)
			break;
	}
}

static int needs_norm(const struct x64_cg *g, const struct ir_insn *in)
{
	if (in->dst != IR_NONE && in->dst < g->f->nregs && g->stored_only && g->stored_only[in->dst])
		return 0;
	struct type *dt = in->dst != IR_NONE ? rty(g, in->dst) : NULL;
	uint64_t m = ub_type_max(dt);
	return m == UINT64_MAX || ub_raw(g, in) > m;
}

/* The cast to 8 bytes right after a load that reads its result (single use). */
static const struct ir_insn *widen_after(const struct x64_cg *g, uint32_t b, uint32_t i,
					 const struct ir_insn *ld)
{
	const struct ir_block *bl = &g->f->blocks[b];
	if (ld->dst == IR_NONE || ld->dst >= g->f->nregs || g->uses[ld->dst] != 1)
		return NULL;
	if (i + 1u >= bl->n || (g->ra.cskip && g->ra.cskip[g->ra.pos[b] + i + 1u]))
		return NULL;
	const struct ir_insn *c = &bl->ins[i + 1u];
	if (c->op != IR_CAST || c->a[0].kind != IRO_REG || c->a[0].reg != ld->dst || c->dst == IR_NONE)
		return NULL;
	struct type *ft = rty(g, ld->dst), *tt = rty(g, c->dst);
	if (!ft || !tt || ft->kind != TY_INT || tt->kind != TY_INT || x64_is_endian_be(ft) ||
	    x64_is_endian_be(tt) || x64_scalar_size(ft) >= 8 || x64_scalar_size(tt) != 8)
		return NULL;
	return c;
}

/* ---- Loads and stores ---------------------------------------------------------------- */

static void gen_load(struct x64_cg *g, const struct ir_insn *in, uint32_t b, uint32_t i)
{
	struct val d = dst_val(g, in);
	if (d.kind == V_NONE)
		return;
	struct type *t = rty(g, in->dst);
	struct val av = val_of(g, &in->a[0], t_uint_bits(64));
	struct x64_mem m = access_mem(g, b, i, &av, X64_SCR3), m8 = m;
	m8.disp += 8;
	if (is_vfp(d.cls)) {
		uint8_t rd = dst_fp(&d, X64_FSCR0);
		int k = xk_of(d.cls);
		if (d.cls == X64C_V128 && x64_scalar_size(t) == 8)
			k = 1;   /* an 8-byte vector: its low half */
		x64_xmov_rm(g->C, k, rd, m);
		store_fp(g, &d, rd);
		return;
	}
	if (d.cls == X64C_PAIR) {
		uint8_t r0 = dst_gpr(&d, 0, X64_SCR0), r1 = dst_gpr(&d, 1, X64_SCR2);
		if (r0 == m.base) {
			x64_em_mov_rm(g->C, X64_SZ64, r1, m8);
			x64_em_mov_rm(g->C, X64_SZ64, r0, m);
		} else {
			x64_em_mov_rm(g->C, X64_SZ64, r0, m);
			x64_em_mov_rm(g->C, X64_SZ64, r1, m8);
		}
		store_gpr(g, &d, 0, r0);
		store_gpr(g, &d, 1, r1);
		return;
	}
	uint32_t sz = x64_scalar_size(t);
	int sgn = x64_is_signed(t);
	const struct ir_insn *wc = widen_after(g, b, i, in);
	if (wc && sz < 8 && !x64_is_endian_be(t) && (!g->ra.ev || g->ra.ev[in->dst] == UINT32_MAX)) {
		struct val wd = dst_val(g, wc);
		if (wd.kind != V_NONE) {
			uint8_t rd = dst_gpr(&wd, 0, X64_SCR0);
			if (sz == 1 || sz == 2) {
				struct x64_mi *mi = x64_emit(g->C, sgn ? XM_MOVSX_RM : XM_MOVZX_RM);
				mi->sz = sgn ? X64_SZ64 : X64_SZ32;
				mi->aux = (uint8_t)sz;
				mi->rd = rd;
				mi->mem = m;
			} else if (sgn) {
				struct x64_mi *mi = x64_emit(g->C, XM_MOVSXD_RM);
				mi->sz = X64_SZ64;
				mi->rd = rd;
				mi->mem = m;
			} else {
				x64_em_mov_rm(g->C, X64_SZ32, rd, m);
			}
			store_gpr(g, &wd, 0, rd);
			g->skip_next = 1;
			return;
		}
	}
	uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
	x64_em_load(g->C, sz, sgn, rd, m);
	store_gpr(g, &d, 0, rd);
}

/* x64_rt.c's __gyr_root_check of a store of size bytes at av with no
 * extents (docs/host.md §13.3): rdi the address, rsi the size, rdx the
 * descriptor, rcx the number of extents. */
static void emit_root_class(struct x64_cg *g, const struct val *av, uint32_t size)
{
	struct pm m[3];
	struct val sz = val_imm(size ? size : 1u, X64C_GPR), n0 = val_imm(0, X64C_GPR);
	int nm = pm_add(m, 0, av, X64_RDI, 0);
	nm = pm_add(m, nm, &sz, X64_RSI, 0);
	nm = pm_add(m, nm, &n0, X64_RCX, 0);
	pmove(g, m, nm);
	x64_em_lea_sym(g->C, X64_RDX, x64_root_desc(g->C, g->sp, NULL), 0);
	x64_em_call_sym(g->C, x64_need_helper(g->C, X64H_ROOT_CHECK));
}

/* intrinsic root_check(addr, size, lo, hi, …): the extents at [rsp] (the
 * outgoing area, x64.c reserves 64 bytes for them) */
static void gen_root_check(struct x64_cg *g, const struct ir_insn *in)
{
	struct pm m[4];
	uint32_t next = (in->n - 2u) / 2u;
	if (next > 4u)
		next = 0;
	for (uint32_t k = 0; k < 2u * next; k++) {
		struct val v = val_of(g, &in->a[2 + k], t_uint_bits(64));
		uint8_t r = load_gpr(g, &v, 0, X64_SCR0);
		x64_em_mov_mr(g->C, X64_SZ64, SP(8u * k), r);
	}
	struct val av = val_of(g, &in->a[0], t_uint_bits(64));
	struct val sz = val_imm((uint64_t)in->a[1].imm, X64C_GPR), nv = val_imm(next, X64C_GPR);
	int nm = pm_add(m, 0, &av, X64_RDI, 0);
	nm = pm_add(m, nm, &sz, X64_RSI, 0);
	nm = pm_add(m, nm, &nv, X64_RCX, 0);
	pmove(g, m, nm);
	x64_em_lea_sym(g->C, X64_RDX, x64_root_desc(g->C, g->sp, in->name), 0);
	x64_em_call_sym(g->C, x64_need_helper(g->C, X64H_ROOT_CHECK));
}

static void gen_store(struct x64_cg *g, const struct ir_insn *in, uint32_t b, uint32_t i)
{
	struct type *t = otype(g, &in->a[1], NULL);
	if (!t && in->a[0].kind == IRO_REG)
		t = pointee(g, &in->a[0]);
	struct val av = val_of(g, &in->a[0], t_uint_bits(64));
	struct val vv = val_of(g, &in->a[1], t);
	uint32_t sz = x64_scalar_size(t);
	if (g->C->check_roots && in->space != IRS_IO && in->a[0].kind == IRO_REG)
		emit_root_class(g, &av, sz ? sz : 1u);
	if (is_vfp(vv.cls)) {
		int k = xk_of(vv.cls);
		if (vv.cls == X64C_V128 && sz == 8)
			k = 1;
		uint8_t rf = load_fp(g, &vv, X64_FSCR0);   /* first: a constant goes through r11 */
		x64_xmov_mr(g->C, k, access_mem(g, b, i, &av, X64_SCR3), rf);
		return;
	}
	struct x64_mem m = access_mem(g, b, i, &av, X64_SCR3), m8 = m;
	m8.disp += 8;
	if (vv.cls == X64C_PAIR) {
		uint8_t r0 = load_gpr(g, &vv, 0, X64_SCR0);
		x64_em_mov_mr(g->C, X64_SZ64, m, r0);
		uint8_t r1 = load_gpr(g, &vv, 1, X64_SCR0);
		x64_em_mov_mr(g->C, X64_SZ64, m8, r1);
		return;
	}
	if (vv.kind == V_IMM && (sz < 8 || ((int64_t)vv.imm >= INT32_MIN && (int64_t)vv.imm <= INT32_MAX))) {
		struct x64_mi *mi = x64_emit(g->C, XM_MOV_MI);
		mi->sz = sz >= 8 ? X64_SZ64 : sz == 4 ? X64_SZ32 : sz == 2 ? X64_SZ16 : X64_SZ8;
		mi->mem = m;
		mi->imm = (int32_t)vv.imm;
		return;
	}
	uint8_t rv = load_gpr(g, &vv, 0, X64_SCR0);
	x64_em_store(g->C, sz ? sz : 1u, m, rv);
}

/* ---- Calls ------------------------------------------------------------------------- */

/* The result of a call in rax (and rdx) or xmm0 into d. */
static void take_result(struct x64_cg *g, const struct val *d, uint8_t cls)
{
	if (d->kind == V_NONE || cls == X64C_NONE)
		return;
	if (is_vfp(cls)) {
		store_fp(g, d, X64_XMM0);
	} else if (cls == X64C_PAIR) {
		store_gpr(g, d, 0, X64_RAX);
		store_gpr(g, d, 1, X64_RDX);
	} else {
		store_gpr(g, d, 0, X64_RAX);
	}
}

static void before_call(struct x64_cg *g)
{
	if (x64_uses_ymm(g))
		x64_em_raw(g->C, (const uint8_t *)"\xc5\xf8\x77", 3);   /* vzeroupper */
}

static void gen_call(struct x64_cg *g, const struct ir_insn *in)
{
	static const uint8_t gprs[6] = {X64_RDI, X64_RSI, X64_RDX, X64_RCX, X64_R8, X64_R9};
	struct x64_ctx *C = g->C;
	struct ir_func *cf = in->callee;

	if (!cf) {   /* through a function value in a[0]: the convention from the operands */
		g->fn->indirect = 1;
		struct pm m[2 * (IR_MAX_ARGS + 2)];
		int nm = 0;
		uint32_t ngpr = 0, nxmm = 0, stk = 0;
		for (uint32_t k = 1; k < in->n; k++) {
			struct type *at = otype(g, &in->a[k], t_uint_bits(64));
			struct val v = val_of(g, &in->a[k], at);
			if (is_vfp(v.cls)) {
				if (nxmm < 8) {
					nm = pm_add(m, nm, &v, (uint8_t)nxmm++, 0);
				} else {
					uint8_t rf = load_fp(g, &v, X64_FSCR0);
					x64_xmov_mr(C, xk_of(v.cls), SP(stk), rf);
					stk += v.cls == X64C_V256 ? 32u : v.cls == X64C_V128 ? 16u : 8u;
				}
			} else if (v.cls == X64C_PAIR) {
				if (ngpr + 2 <= 6) {
					nm = pm_add(m, nm, &v, gprs[ngpr], gprs[ngpr + 1]);
					ngpr += 2;
				} else {
					for (int w = 0; w < 2; w++) {
						uint8_t r = load_gpr(g, &v, w, X64_SCR0);
						x64_em_mov_mr(C, X64_SZ64, SP(stk + 8u * (uint32_t)w), r);
					}
					stk += 16u;
				}
			} else if (v.cls != X64C_NONE) {
				if (ngpr < 6) {
					nm = pm_add(m, nm, &v, gprs[ngpr++], 0);
				} else {
					uint8_t r = load_gpr(g, &v, 0, X64_SCR0);
					x64_em_mov_mr(C, X64_SZ64, SP(stk), r);
					stk += 8u;
				}
			}
		}
		struct val fp = val_of(g, &in->a[0], t_uint_bits(64));
		nm = pm_add(m, nm, &fp, X64_SCR4, 0);
		pmove(g, m, nm);
		before_call(g);
		x64_emit(C, XM_CALL_R)->rd = X64_SCR4;
		struct val d = dst_val(g, in);
		take_result(g, &d, d.cls);
		return;
	}

	const struct x64_abi *ca = &C->abi[cf->mark];
	uint32_t po = cf->sret ? 1u : 0u;
	uint32_t base = in->op == IR_INTRINSIC ? 1u : 0u;   /* call_ptr: a[0] the pointer */

	/* 1. byval aggregates copied into the call temporaries */
	uint32_t ct = g->calltmp_base;
	uint32_t ctoff[IR_MAX_ARGS + 1];
	for (uint32_t k = 0; k + base < in->n && k + po < ca->np; k++) {
		uint32_t j = k + po;
		ctoff[j] = UINT32_MAX;
		if (!ca->byval[j] || !ca->size[j])
			continue;
		struct val p = val_of(g, &in->a[k + base], t_uint_bits(64));
		if (p.kind == V_FRAME && !ca->byref[j] && ca->reg[j] >= 0) {
			/* a slot's bytes into registers: read in place (§5) */
			ctoff[j] = p.off;
			continue;
		}
		ctoff[j] = ct;
		struct val dsp = val_none();
		uint8_t rs = load_gpr(g, &p, 0, X64_RDX);
		if (rs != X64_RDX)
			x64_em_mov_rr(C, X64_SZ64, X64_RDX, rs);
		(void)dsp;
		x64_em_lea(C, X64_RCX, SP(ct));
		emit_copy(g, ca->size[j], 0);
		ct += x64_align_up(ca->size[j], 16u);
	}

	/* 2. the stack arguments (and a Win64 pair's second word, docs/windows.md §2.1) */
	for (uint32_t k = 0; k + base < in->n && k + po < ca->np; k++) {
		uint32_t j = k + po;
		if (ca->split[j]) {
			struct type *at = otype(g, &in->a[k + base], j < cf->nregs ? cf->regs[j].ty : t_uint_bits(64));
			struct val v = val_of(g, &in->a[k + base], at);
			uint8_t r = load_gpr(g, &v, 1, X64_SCR0);
			x64_em_mov_mr(C, X64_SZ64, SP(ca->stk_off[j]), r);
			continue;
		}
		if (!ca->nwords[j] || ca->reg[j] >= 0)
			continue;
		if (ctoff[j] != UINT32_MAX) {
			if (ca->byref[j]) {
				x64_em_lea(C, X64_SCR0, SP(ctoff[j]));
				x64_em_mov_mr(C, X64_SZ64, SP(ca->stk_off[j]), X64_SCR0);
			} else {
				for (uint32_t w = 0; w < ca->nwords[j]; w++) {
					x64_em_mov_rm(C, X64_SZ64, X64_SCR0, SP(ctoff[j] + 8u * w));
					x64_em_mov_mr(C, X64_SZ64, SP(ca->stk_off[j] + 8u * w), X64_SCR0);
				}
			}
			continue;
		}
		struct type *at = otype(g, &in->a[k + base], j < cf->nregs ? cf->regs[j].ty : t_uint_bits(64));
		struct val v = val_of(g, &in->a[k + base], at);
		if (is_vfp(ca->cls[j])) {
			uint8_t rf = load_fp(g, &v, X64_FSCR0);
			x64_xmov_mr(C, xk_of(ca->cls[j]), SP(ca->stk_off[j]), rf);
		} else {
			for (uint32_t w = 0; w < ca->nwords[j]; w++) {
				uint8_t r = load_gpr(g, &v, (int)w, X64_SCR0);
				x64_em_mov_mr(C, X64_SZ64, SP(ca->stk_off[j] + 8u * w), r);
			}
		}
	}

	/* 3. the register arguments, a large result's address in rdi */
	struct pm m[2 * (IR_MAX_ARGS + 2)];
	int nm = 0;
	if (ca->ret_mem && in->sret != IR_NONE) {
		struct val sv = val_reg(g, in->sret);
		nm = pm_add(m, nm, &sv, (uint8_t)ca->reg[0], 0);
	}
	uint32_t nxmm = 0;
	for (uint32_t k = 0; k + base < in->n && k + po < ca->np; k++) {
		uint32_t j = k + po;
		if (!ca->nwords[j] || ca->reg[j] < 0)
			continue;
		if (ctoff[j] != UINT32_MAX) {
			if (ca->byref[j]) {
				nm = pm_addr(m, nm, (uint8_t)ca->reg[j], ctoff[j]);
			} else {
				struct val tv = val_none();
				tv.kind = V_STACK;
				tv.cls = ca->nwords[j] == 2 ? X64C_PAIR : X64C_GPR;
				tv.off = ctoff[j];
				nm = pm_add(m, nm, &tv, (uint8_t)ca->reg[j], ca->reg2[j]);
			}
			continue;
		}
		struct type *at = otype(g, &in->a[k + base], j < cf->nregs ? cf->regs[j].ty : t_uint_bits(64));
		struct val v = val_of(g, &in->a[k + base], at);
		if (v.kind == V_IMM)
			v.cls = ca->cls[j];
		if (ca->split[j])
			v.cls = X64C_GPR;   /* the first word alone: the second is on the stack */
		nxmm += is_vfp(ca->cls[j]);
		nm = pm_add(m, nm, &v, (uint8_t)ca->reg[j], ca->reg2[j]);
	}
	if (base) {
		struct val fp = val_of(g, &in->a[0], t_uint_bits(64));
		nm = pm_add(m, nm, &fp, X64_SCR4, 0);
	}
	pmove(g, m, nm);

	/* 4. the call */
	before_call(g);
	uint32_t sym = C->fn_sym[cf->mark];
	if (base) {
		g->fn->indirect = 1;
		x64_emit(C, XM_CALL_R)->rd = X64_SCR4;
	} else if (cf->flags & IRF_EXTERN) {
		if (!x64_win(C))   /* al: the vector registers, for a variadic C callee (System V only) */
			x64_em_mov_ri(C, X64_SZ32, X64_RAX, nxmm);
		x64_em_call_got(C, sym);
	} else {
		x64_em_call_sym(C, sym);
	}

	/* 5. the result */
	if (ca->ret_agg && in->sret != IR_NONE) {
		struct val sv = val_reg(g, in->sret);
		uint8_t rd = load_gpr(g, &sv, 0, X64_SCR1);
		uint32_t rem = ca->ret_size, o = 0;
		uint8_t src = X64_RAX;
		while (rem) {
			if (rem >= 8) {
				x64_em_mov_mr(C, X64_SZ64, AT(rd, (int32_t)o), src);
				rem -= 8;
				o += 8;
				src = X64_RDX;
				continue;
			}
			uint32_t step = rem >= 4 ? 4u : rem >= 2 ? 2u : 1u;
			x64_em_store(C, step, AT(rd, (int32_t)o), src);
			x64_em_shift_ri(C, X64_SH_SHR, X64_SZ64, src, (uint8_t)(8u * step));
			rem -= step;
			o += step;
		}
		return;
	}
	struct val d = dst_val(g, in);
	if ((base || (cf->flags & IRF_EXTERN)) && ca->ret_cls == X64C_GPR && d.kind != V_NONE &&
	    in->dst < g->f->nregs)
		norm_from_c(g, X64_RAX, X64_RAX, rty(g, in->dst));   /* C's result, or maybe C's */
	take_result(g, &d, ca->ret_cls);
}

/* ---- Atomics and intrinsics ----------------------------------------------------------- */

static void gen_atomic(struct x64_cg *g, const struct ir_insn *in)
{
	struct x64_ctx *C = g->C;
	struct type *t = in->aux == IRI_ATOMIC_STORE ? otype(g, &in->a[1], NULL)
			 : in->dst != IR_NONE ? rty(g, in->dst) : NULL;
	if (!t)
		t = pointee(g, &in->a[0]);
	if (t && t->kind == TY_OPAQUE && t->n)
		t = t->list[0];
	uint32_t sz = t ? x64_scalar_size(t) : 4u;
	uint8_t msz = sz >= 8 ? X64_SZ64 : sz == 4 ? X64_SZ32 : sz == 2 ? X64_SZ16 : X64_SZ8;
	uint8_t w = szof(sz);
	struct val av = val_of(g, &in->a[0], t_uint_bits(64));
	uint8_t ra = load_gpr(g, &av, 0, X64_RDX);
	struct val d = dst_val(g, in);
	struct x64_mem m = AT(ra, 0);

	if (in->aux == IRI_ATOMIC_LOAD) {
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
		x64_em_load(C, sz, x64_is_signed(t), rd, m);
		store_gpr(g, &d, 0, rd);
		return;
	}
	struct val vv = val_of(g, &in->a[1], t);
	uint8_t rv = load_gpr(g, &vv, 0, X64_SCR1);
	struct x64_mi *mi;
	switch (in->aux) {
	case IRI_ATOMIC_STORE:
		x64_em_mov_rr(C, X64_SZ64, X64_SCR3, rv);
		mi = x64_emit(C, XM_XCHG_MR);
		mi->sz = msz;
		mi->rs = X64_SCR3;
		mi->mem = m;
		return;
	case IRI_ATOMIC_SWAP:
		x64_em_mov_rr(C, X64_SZ64, X64_SCR3, rv);
		mi = x64_emit(C, XM_XCHG_MR);
		mi->sz = msz;
		mi->rs = X64_SCR3;
		mi->mem = m;
		break;
	case IRI_ATOMIC_ADD:
	case IRI_ATOMIC_SUB:
		/* the old value from lock xadd, then the new one (Gyr's add and
		 * sub give the new value) */
		x64_em_mov_rr(C, X64_SZ64, X64_SCR3, rv);
		if (in->aux == IRI_ATOMIC_SUB)
			x64_em_unary(C, X64_UN_NEG, X64_SZ64, X64_SCR3);
		mi = x64_emit(C, XM_LOCK_XADD);
		mi->sz = msz;
		mi->rs = X64_SCR3;
		mi->mem = m;
		x64_em_alu_rr(C, in->aux == IRI_ATOMIC_ADD ? X64_ALU_ADD : X64_ALU_SUB, w, X64_SCR3, rv);
		break;
	default: {   /* or, and: a lock cmpxchg loop on rax */
		uint32_t loop = x64_new_label(C);
		x64_em_load(C, sz, 0, X64_RAX, m);
		x64_place_label(C, loop);
		x64_em_mov_rr(C, X64_SZ64, X64_SCR3, X64_RAX);
		x64_em_alu_rr(C, in->aux == IRI_ATOMIC_OR ? X64_ALU_OR : X64_ALU_AND, w, X64_SCR3, rv);
		mi = x64_emit(C, XM_LOCK_CMPXCHG);
		mi->sz = msz;
		mi->rs = X64_SCR3;
		mi->mem = m;
		x64_em_jcc(C, X64_CC_NE, loop);
		break;
	}
	}
	if (d.kind != V_NONE) {
		norm_gpr(g, X64_SCR3, X64_SCR3, t);
		store_gpr(g, &d, 0, X64_SCR3);
	}
}

static void gen_fits(struct x64_cg *g, const struct ir_insn *in)
{
	struct x64_ctx *C = g->C;
	struct val d = dst_val(g, in);
	if (d.kind == V_NONE)
		return;
	struct type *xt = otype(g, &in->a[0], t_uint_bits(64));
	const char *u = in->name ? strrchr(in->name, '.') : NULL;
	u = u ? u + 1 : in->name ? in->name : "u8";
	int us = u[0] == 'i';
	uint32_t ub = !strcmp(u, "usize") || !strcmp(u, "isize") ? 64u : (uint32_t)atoi(u + 1);
	if (!ub)
		ub = 8;
	uint32_t n = x64_scalar_size(xt), tb = 8u * n;
	int ts = x64_is_signed(xt);
	int has_lo = ts && (!us || ub < tb);
	uint64_t tmask = n >= 8 ? ~UINT64_C(0) : (UINT64_C(1) << (8u * n)) - 1u;
	uint64_t hi = us ? (ub - 1u < 64u ? (UINT64_C(1) << (ub - 1u)) - 1u : ~UINT64_C(0) >> 1)
			 : (ub < 64u ? (UINT64_C(1) << ub) - 1u : ~UINT64_C(0));
	uint64_t tmax = ts ? tmask >> 1 : tmask;
	int has_hi = hi < tmax;
	uint64_t lo = has_lo && us ? UINT64_C(0) - (UINT64_C(1) << (ub - 1u)) : 0;
	struct val x = val_of(g, &in->a[0], xt);
	uint8_t rd = dst_gpr(&d, 0, X64_SCR2);
	uint32_t no = x64_new_label(C), end = x64_new_label(C);
	if (has_lo) {
		struct val lv = val_imm(norm_imm(lo, xt), X64C_GPR);
		emit_icmp(g, xt, &x, &lv);
		x64_em_jcc(C, int_cc(IR_LT, ts), no);
	}
	if (has_hi) {
		struct val hv = val_imm(norm_imm(hi, xt), X64C_GPR);
		emit_icmp(g, xt, &x, &hv);
		x64_em_jcc(C, int_cc(IR_GT, ts), no);
	}
	x64_em_mov_ri(C, X64_SZ32, rd, 1);
	x64_em_jmp(C, end);
	x64_place_label(C, no);
	x64_em_mov_ri(C, X64_SZ32, rd, 0);
	x64_place_label(C, end);
	store_gpr(g, &d, 0, rd);
}

/* The host boundary (docs/host.md §9): every operand an i64 word.
 * syscall.NAME(nr, a0..a5): rdi, rsi, rdx, r10, r8, r9, the number in
 * rax, `syscall` (which clobbers rcx and r11); import.SYM(a0..): the
 * System V registers, the rest on the stack, al = 0, and a call through
 * SYM's GOT slot; on Windows the Win64 registers and the IAT slot. */
static void gen_host_call(struct x64_cg *g, const struct ir_insn *in)
{
	static const uint8_t sregs[6] = {X64_RDI, X64_RSI, X64_RDX, X64_R10, X64_R8, X64_R9};
	static const uint8_t cregs[6] = {X64_RDI, X64_RSI, X64_RDX, X64_RCX, X64_R8, X64_R9};
	struct x64_ctx *C = g->C;
	int sys = in->aux == IRI_SYSCALL;
	/* Win64 (docs/windows.md §2): rcx, rdx, r8, r9, the rest from [rsp + 32],
	 * above the callee's shadow space (x64_win_outgoing reserves both) */
	int win = !sys && x64_win(C);
	const uint8_t *regs = win ? x64_win_args : sys ? sregs : cregs;
	uint32_t nregs = win ? 4u : 6u, stk0 = win ? 32u : 0u;
	struct pm m[8];
	int nm = 0;
	uint32_t first = sys ? 1u : 0u;
	for (uint32_t k = first; k < in->n; k++) {
		struct val arg = val_of(g, &in->a[k], t_uint_bits(64));
		uint32_t i = k - first;
		if (i >= nregs) {
			if (sys) {
				unsupported(g, "a system call of more than six arguments");
				return;
			}
			uint8_t r = load_gpr(g, &arg, 0, X64_SCR0);
			x64_em_mov_mr(C, X64_SZ64, SP(stk0 + 8u * (i - nregs)), r);
			continue;
		}
		nm = pm_add(m, nm, &arg, regs[i], 0);
	}
	pmove(g, m, nm);
	if (sys) {
		x64_em_syscall(C, (uint32_t)in->a[0].imm);
	} else {
		const char *lib = NULL;
		const struct host_manifest *hm = C->hm;
		for (uint32_t i = 0; hm && i < hm->nimports; i++)
			if (!strcmp(hm->imports[i].name, in->name)) {
				lib = hm->imports[i].lib;
				break;
			}
		if (!lib && hm)
			lib = hm->boundary_lib;
		if (!win)   /* al: no vector registers, for a variadic SysV callee */
			x64_em_mov_ri(C, X64_SZ32, X64_RAX, 0);
		x64_em_call_got(C, x64_add_import(C, in->name, lib));
	}
	struct val d = dst_val(g, in);
	if (d.kind != V_NONE)
		store_gpr(g, &d, 0, X64_RAX);
}

static void gen_intrinsic(struct x64_cg *g, const struct ir_insn *in)
{
	struct x64_ctx *C = g->C;
	struct val d = dst_val(g, in);
	switch (in->aux) {
	case IRI_SIMD:
		x64_gen_simd(g, in);
		return;
	case IRI_CALL_PTR:
		gen_call(g, in);
		return;
	case IRI_AES_ENC: case IRI_AES_DEC: {
		int dec = in->aux == IRI_AES_DEC;
		uint8_t state = X64_FSCR0, key = X64_FSCR1;
		x64_xmov_rr(C, 2, state, x64_v_src(g, in->a[0], state));
		uint8_t rk = x64_x_src(g, in->a[1], X64_SZ64, X64_SCR0);
		for (int i = 0; i <= 10; i++) {
			/* The byte schedule may be unaligned. AESDEC uses
			 * InvMixColumns of each intermediate encryption key. */
			x64_xmov_rm(C, 2, key, AT(rk, 16 * (dec ? 10 - i : i)));
			if (dec && i && i < 10)
				x64_em_sse_rr(C, X64_SSE_AESIMC, key, key);
			enum x64_sse_op op = !i ? X64_SSE_PXOR
				: dec ? (i == 10 ? X64_SSE_AESDECLAST : X64_SSE_AESDEC)
				: (i == 10 ? X64_SSE_AESENCLAST : X64_SSE_AESENC);
			x64_em_sse_rr(C, op, state, key);
		}
		x64_v_put(g, in->dst, state);
		return;
	}
	case IRI_AES_FEEDBACK: {
		uint8_t buf[16], state = X64_FSCR0, byte = X64_FSCR1;
		x64_xmov_rr(C, 2, state, x64_v_src(g, in->a[0], state));
		uint8_t r = x64_x_src(g, in->a[1], X64_SZ32, X64_SCR0);
		x64_em_raw(C, buf, x64_movd_xr(buf, X64_SZ32, byte, r));
		x64_em_raw(C, buf, x64_pshift_ri(buf, X64_PSRLDQ, state, 1));
		x64_em_raw(C, buf, x64_pshift_ri(buf, X64_PSLLDQ, byte, 15));
		x64_em_sse_rr(C, X64_SSE_POR, state, byte);
		x64_v_put(g, in->dst, state);
		return;
	}
	case IRI_CRC32C64: {
		struct val c = val_of(g, &in->a[0], t_uint_bits(32));
		struct val x = val_of(g, &in->a[1], t_uint_bits(64));
		uint8_t rc = load_gpr(g, &c, 0, X64_SCR0);
		uint8_t rs = load_gpr(g, &x, 0, X64_SCR1);
		x64_em_mov_rr(C, X64_SZ32, X64_SCR0, rc);
		struct x64_mi *m = x64_emit(C, XM_CRC32Q);
		m->rd = X64_SCR0;
		m->rs = rs;
		store_gpr(g, &d, 0, X64_SCR0);
		return;
	}
	case IRI_CPU:
		x64_em_call_sym(C, x64_need_helper(C, X64H_CPU));
		store_gpr(g, &d, 0, X64_RAX);
		return;
	case IRI_DS_GROW: {
		struct val top = val_of(g, &in->a[1], t_uint_bits(64));
		x64_win_ds_grow(C, g->f->thread, (uint32_t)in->a[0].imm, load_gpr(g, &top, 0, X64_SCR0));
		return;
	}
	case IRI_ROOT_CHECK:
		if (C->check_roots)
			gen_root_check(g, in);
		return;
	case IRI_ATOMIC_LOAD:
	case IRI_ATOMIC_STORE:
	case IRI_ATOMIC_ADD:
	case IRI_ATOMIC_SUB:
	case IRI_ATOMIC_SWAP:
	case IRI_ATOMIC_OR:
	case IRI_ATOMIC_AND:
		gen_atomic(g, in);
		return;
	case IRI_LDREX: {   /* no exclusive monitor: a load */
		struct val av = val_of(g, &in->a[0], t_uint_bits(64));
		uint8_t ra = load_gpr(g, &av, 0, X64_SCR1), rd = dst_gpr(&d, 0, X64_SCR0);
		struct type *dt = in->dst != IR_NONE ? rty(g, in->dst) : t_uint_bits(32);
		x64_em_load(C, x64_scalar_size(dt), 0, rd, AT(ra, 0));
		store_gpr(g, &d, 0, rd);
		return;
	}
	case IRI_STREX: {   /* the store, which always succeeds (0) */
		struct val av = val_of(g, &in->a[0], t_uint_bits(64));
		struct type *vt = otype(g, &in->a[1], t_uint_bits(32));
		struct val vv = val_of(g, &in->a[1], vt);
		uint8_t ra = load_gpr(g, &av, 0, X64_SCR1), rv = load_gpr(g, &vv, 0, X64_SCR2);
		x64_em_store(C, x64_scalar_size(vt), AT(ra, 0), rv);
		if (d.kind != V_NONE) {
			uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
			x64_em_mov_ri(C, X64_SZ32, rd, 0);
			store_gpr(g, &d, 0, rd);
		}
		return;
	}
	case IRI_FENCE:
		x64_emit(C, XM_FENCE)->aux = X64_MFENCE;
		return;
	case IRI_SEV:
	case IRI_WFE:
	case IRI_SLEEP:
	case IRI_SPIN:
		x64_emit(C, XM_PAUSE);
		return;
	case IRI_CLI:
	case IRI_SEI:
		if (C->sigmask) {
			x64_em_mov_ri(C, X64_SZ32, X64_RDI, in->aux == IRI_SEI);
			x64_em_call_sym(C, x64_need_helper(C, X64H_SIGMASK));
		}
		return;
	case IRI_UNMASK:
	case IRI_UNMASK_TO:
		if (C->sigmask && in->n > 0) {
			uint32_t skip = x64_new_label(C);
			struct val s = val_of(g, &in->a[0], otype(g, &in->a[0], t_uint_bits(8)));
			uint8_t rs = load_gpr(g, &s, 0, X64_SCR0);
			x64_em_test_rr(C, X64_SZ32, rs, rs);
			x64_em_jcc(C, X64_CC_NE, skip);
			x64_em_mov_ri(C, X64_SZ32, X64_RDI, 1);
			x64_em_call_sym(C, x64_need_helper(C, X64H_SIGMASK));
			x64_place_label(C, skip);
		}
		return;
	case IRI_MASK:
	case IRI_MASK_TO:
		if (C->sigmask) {
			x64_em_mov_ri(C, X64_SZ32, X64_RDI, 0);
			x64_em_call_sym(C, x64_need_helper(C, X64H_SIGMASK));
			store_gpr(g, &d, 0, X64_RAX);
			return;
		}
		if (d.kind != V_NONE) {
			uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
			x64_em_mov_ri(C, X64_SZ32, rd, 0);
			store_gpr(g, &d, 0, rd);
		}
		return;
	case IRI_FITS:
		gen_fits(g, in);
		return;
	case IRI_AS_STR: {
		struct val s = val_of(g, &in->a[0], otype(g, &in->a[0], NULL));
		copy_val(g, &d, &s);
		return;
	}
	case IRI_FSQRT: {   /* sqrtsd, sqrtss (docs/concept.md, float methods) */
		if (d.kind == V_NONE)
			return;
		struct type *dt = rty(g, in->dst);
		struct val a = val_of(g, &in->a[0], dt);
		uint8_t ra = load_fp(g, &a, X64_FSCR0), rd = dst_fp(&d, X64_FSCR0);
		x64_em_sse_rr(C, dt->bits == 64 ? X64_SSE_SQRTSD : X64_SSE_SQRTSS, rd, ra);
		store_fp(g, &d, rd);
		return;
	}
	case IRI_UNIT: {
		if (d.kind == V_NONE)
			return;
		struct type *dt = rty(g, in->dst);
		struct type *xt = otype(g, &in->a[0], dt);
		struct val x = val_of(g, &in->a[0], xt);
		gen_cast(g, &d, &x, xt, dt);
		int64_t sc = ir_unit_scale(in->name);
		if (sc != 1) {
			uint8_t w = szof(x64_scalar_size(dt));
			uint8_t r = load_gpr(g, &d, 0, X64_SCR0);
			x64_em_mov_rr(C, w, X64_SCR0, r);
			int k = log2_exact((uint64_t)sc);
			if (k > 0) {
				x64_em_shift_ri(C, X64_SH_SHL, w, X64_SCR0, (uint8_t)k);
			} else {
				x64_em_mov_ri(C, w, X64_SCR1, sc);
				struct x64_mi *m = x64_emit(C, XM_IMUL_RR);
				m->sz = w;
				m->rd = X64_SCR0;
				m->rs = X64_SCR1;
			}
			norm_gpr(g, X64_SCR0, X64_SCR0, dt);
			store_gpr(g, &d, 0, X64_SCR0);
		}
		return;
	}
	case IRI_TEST_CASE: case IRI_TEST_CASE_WIDE:
		if (C->bss_test_case_sym == UINT32_MAX)
			C->bss_test_case_sym = x64_add_bss(C, 8u, 8u);
		if (d.kind != V_NONE) {
			uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
			x64_em_lea_sym(C, X64_SCR1, C->bss_test_case_sym, 0);
			x64_em_load(C, in->aux == IRI_TEST_CASE ? 1 : 4, 0, rd, AT(X64_SCR1, 0));
			store_gpr(g, &d, 0, rd);
		}
		return;
	case IRI_TEST_VERDICT: {
		if (C->bss_test_verdict_sym == UINT32_MAX)
			C->bss_test_verdict_sym = x64_add_bss(C, 8u, 8u);
		struct val v = val_of(g, &in->a[0], t_uint_bits(8));
		uint8_t rv = load_gpr(g, &v, 0, X64_SCR0);
		x64_em_lea_sym(C, X64_SCR1, C->bss_test_verdict_sym, 0);
		x64_em_store(C, 1, AT(X64_SCR1, 0), rv);
		return;
	}
	case IRI_ROM_U16: {
		struct val av = val_of(g, &in->a[0], t_uint_bits(64));
		uint8_t ra = load_gpr(g, &av, 0, X64_SCR1), rd = dst_gpr(&d, 0, X64_SCR0);
		x64_em_load(C, 2, 0, rd, AT(ra, 0));
		store_gpr(g, &d, 0, rd);
		return;
	}
	case IRI_ROM_CALL: {
		static const uint8_t gprs[4] = {X64_RDI, X64_RSI, X64_RDX, X64_RCX};
		struct pm m[5];
		int nm = 0;
		for (uint32_t j = 0; j < 4 && 1u + j < in->n; j++) {
			struct val v = val_of(g, &in->a[1u + j], t_uint_bits(64));
			nm = pm_add(m, nm, &v, gprs[j], 0);
		}
		struct val fp = val_of(g, &in->a[0], t_uint_bits(64));
		nm = pm_add(m, nm, &fp, X64_SCR4, 0);
		pmove(g, m, nm);
		x64_emit(C, XM_CALL_R)->rd = X64_SCR4;
		store_gpr(g, &d, 0, X64_RAX);
		return;
	}
	case IRI_SYSCALL:
	case IRI_IMPORT:
		gen_host_call(g, in);
		return;
	case IRI_THREAD_START: {   /* rdi the program, rsi the slot (docs/threads.md §7) */
		struct val sv = val_of(g, &in->a[0], t_uint_bits(64));
		uint8_t r = load_gpr(g, &sv, 0, X64_RSI);
		x64_em_mov_rr(C, X64_SZ64, X64_RSI, r);
		x64_em_mov_ri(C, X64_SZ64, X64_RDI, in->k);
		x64_em_call_sym(C, x64_need_helper(C, X64H_THREAD_SPAWN));
		store_gpr(g, &d, 0, X64_RAX);
		return;
	}
	case IRI_THREAD_REAP: {
		struct val sv = val_of(g, &in->a[0], t_uint_bits(64));
		uint8_t r = load_gpr(g, &sv, 0, X64_RDI);
		x64_em_mov_rr(C, X64_SZ64, X64_RDI, r);
		x64_em_call_sym(C, x64_need_helper(C, X64H_THREAD_REAP));
		return;
	}
	case IRI_THREAD_EXIT:
		x64_em_mov_ri(C, X64_SZ32, X64_RDI, 2);
		x64_em_mov_ri(C, X64_SZ32, X64_RSI, 0);
		x64_em_call_sym(C, x64_need_helper(C, X64H_THREAD_EXIT));
		return;
	case IRI_EXIT: {
		struct val st = val_of(g, &in->a[0], t_uint_bits(32));
		uint8_t r = load_gpr(g, &st, 0, X64_RDI);
		x64_em_mov_rr(C, X64_SZ32, X64_RDI, r);
		x64_em_call_sym(C, x64_need_helper(C, X64H_EXIT));
		return;
	}
	default:
		unsupported(g, in->name ? in->name : ir_intrinsic_name(in->aux));
		return;
	}
}

/* ---- Arithmetic helpers ----------------------------------------------------------------- */

/* rd = ra, a value of the same width (its upper half already as the
 * invariant has it: nothing to do when they are one register) */
static void mov_if(struct x64_ctx *C, uint8_t w, uint8_t rd, uint8_t ra)
{
	if (rd != ra)
		x64_em_mov_rr(C, w, rd, ra);
}

/* rd = ra op rb with x86's two-operand form; the result's register */
static uint8_t alu3(struct x64_cg *g, enum x64_alu op, uint8_t w, uint8_t rd, uint8_t ra, uint8_t rb,
		    int comm)
{
	if (rd == ra) {
		x64_em_alu_rr(g->C, op, w, rd, rb);
	} else if (rd == rb) {
		if (comm) {
			x64_em_alu_rr(g->C, op, w, rd, ra);
		} else {
			x64_em_mov_rr(g->C, X64_SZ64, X64_SCR3, ra);
			x64_em_alu_rr(g->C, op, w, X64_SCR3, rb);
			x64_em_mov_rr(g->C, X64_SZ64, rd, X64_SCR3);
		}
	} else {
		x64_em_mov_rr(g->C, X64_SZ64, rd, ra);
		x64_em_alu_rr(g->C, op, w, rd, rb);
	}
	return rd;
}

/* rd = a op c (rd the result's register or rax): a moved into rd once, c
 * a register, a spill slot as the memory operand, or an immediate that
 * fits; the result's register. */
static uint8_t alu_val(struct x64_cg *g, enum x64_alu op, uint8_t w, uint8_t rd, struct val a, struct val c,
		       int comm)
{
	struct x64_ctx *C = g->C;
	if (comm && a.kind == V_IMM && c.kind != V_IMM) {   /* the constant as the operand */
		struct val t = a;
		a = c;
		c = t;
	}
	if (comm && c.kind == V_REG && c.r[0] == rd && !(a.kind == V_REG && a.r[0] == rd)) {
		struct val t = a;
		a = c;
		c = t;
	}
	if (c.kind == V_REG && c.r[0] == rd && !(a.kind == V_REG && a.r[0] == rd))
		rd = X64_SCR0;   /* sub rd, a - rd: in rax, moved after */
	if (a.kind == V_REG)
		mov_if(C, X64_SZ64, rd, a.r[0]);
	else
		mov_if(C, X64_SZ64, rd, load_gpr(g, &a, 0, rd));
	if (c.kind == V_REG) {
		x64_em_alu_rr(C, op, w, rd, c.r[0]);
	} else if (c.kind == V_STACK) {
		struct x64_mi *mi = x64_emit(C, XM_ALU_RM);
		mi->aux = (uint8_t)op;
		mi->sz = w;
		mi->rd = rd;
		mi->mem = SP(c.off);
	} else if (c.kind == V_IMM && (w == X64_SZ32 || ((int64_t)c.imm >= INT32_MIN && (int64_t)c.imm <= INT32_MAX))) {
		x64_em_alu_ri(C, op, w, rd, w == X64_SZ32 ? (int32_t)(uint32_t)c.imm : (int64_t)c.imm);
	} else {
		x64_em_alu_rr(C, op, w, rd, load_gpr(g, &c, 0, X64_SCR3));
	}
	return rd;
}

static void imul_rr(struct x64_cg *g, uint8_t w, uint8_t rd, uint8_t rs)
{
	struct x64_mi *m = x64_emit(g->C, XM_IMUL_RR);
	m->sz = w;
	m->rd = rd;
	m->rs = rs;
}

/* An unsigned division or remainder by a constant d (not a power of two)
 * as a multiply by its reciprocal, Granlund and Montgomery's round-up
 * method (Hacker's Delight §10-8): t = mulhi(m, n), q = (t + ((n - t) >> 1))
 * >> (l - 1), l = ceil(log2 d), m = 2^N (2^l - d) / d + 1; n % d = n - q d. */
static void gen_udiv_const(struct x64_cg *g, const struct ir_insn *in, const struct type *dt,
			   const struct val *d, const struct val *a, uint64_t dv)
{
	struct x64_ctx *C = g->C;
	uint32_t sz = x64_scalar_size(dt);
	uint8_t w = szof(sz);
	unsigned nbits = w == X64_SZ64 ? 64u : 32u, l = 0;
	while (l < nbits && (UINT64_C(1) << l) < dv)
		l++;
	uint64_t m;
	if (nbits == 64) {
		/* floor(a 2^64 / d) for a = 2^l - d < d, by long division */
		uint64_t r = l == 64 ? 0u - dv : (UINT64_C(1) << l) - dv, q = 0;
		for (int k = 0; k < 64; k++) {
			int carry = (r >> 63) != 0;
			r <<= 1;
			q <<= 1;
			if (carry || r >= dv) {
				r -= dv;
				q |= 1u;
			}
		}
		m = q + 1u;
	} else {
		m = (((UINT64_C(1) << 32) * ((UINT64_C(1) << l) - dv)) / dv + 1u) & 0xFFFFFFFFu;
	}
	/* the shorter form when it is exact (libdivide's test): with p =
	 * floor(log2 d), m' = floor(2^(N+p) / d) + 1 < 2^N and e = d - 2^(N+p)
	 * mod d below 2^p, q = mulhi(m', n) >> p for every n < 2^N */
	unsigned p = l - 1u;
	uint64_t q0 = 0, rem = 0;
	if (nbits == 64) {
		uint64_t r = UINT64_C(1) << p, q = 0;
		for (int k = 0; k < 64; k++) {
			int carry = (r >> 63) != 0;
			r <<= 1;
			q <<= 1;
			if (carry || r >= dv) {
				r -= dv;
				q |= 1u;
			}
		}
		q0 = q;
		rem = r;
	} else {
		q0 = (UINT64_C(1) << (32u + p)) / dv;
		rem = (UINT64_C(1) << (32u + p)) % dv;
	}
	int exact = dv - rem < (UINT64_C(1) << p);
	uint8_t rn = load_gpr(g, a, 0, X64_SCR1);
	uint8_t res = X64_RAX;
	if (exact) {
		x64_em_mov_ri(C, w, X64_RAX, (int64_t)(q0 + 1u));
		x64_em_unary(C, X64_UN_MUL, w, rn);           /* rdx = mulhi */
		if (p)
			x64_em_shift_ri(C, X64_SH_SHR, w, X64_RDX, (uint8_t)p);
		res = X64_RDX;
	} else {
		x64_em_mov_ri(C, w, X64_RAX, (int64_t)m);
		x64_em_unary(C, X64_UN_MUL, w, rn);           /* rdx = t */
		x64_em_mov_rr(C, w, X64_RAX, rn);
		x64_em_alu_rr(C, X64_ALU_SUB, w, X64_RAX, X64_RDX);
		x64_em_shift_ri(C, X64_SH_SHR, w, X64_RAX, 1);
		x64_em_alu_rr(C, X64_ALU_ADD, w, X64_RAX, X64_RDX);
		if (l > 1)
			x64_em_shift_ri(C, X64_SH_SHR, w, X64_RAX, (uint8_t)(l - 1));
	}
	if (in->op == IR_REM) {   /* n - q d, the quotient in res */
		if (w == X64_SZ32 || dv <= INT32_MAX) {
			struct x64_mi *mi = x64_emit(C, XM_IMUL_RRI);
			mi->sz = w;
			mi->rd = X64_RAX;
			mi->rs = res;
			mi->imm = (int32_t)(uint32_t)dv;
		} else {
			mov_if(C, w, X64_RAX, res);
			x64_em_mov_ri(C, X64_SZ64, X64_SCR3, (int64_t)dv);
			imul_rr(g, w, X64_RAX, X64_SCR3);
		}
		x64_em_mov_rr(C, w, X64_RDX, rn);
		x64_em_alu_rr(C, X64_ALU_SUB, w, X64_RDX, X64_RAX);
		res = X64_RDX;
	}
	uint8_t rd = dst_gpr(d, 0, res);
	mov_if(C, w, rd, res);
	store_gpr(g, d, 0, rd);
}

/* A signed division or remainder by a constant d > 1 (Hacker's Delight
 * §10-1 to §10-3): by a power of two 2^k, the dividend biased by 2^k - 1
 * when negative and shifted; else q = mulhs(m, n) (+ n when m is negative
 * as a signed word), shifted right arithmetically by s, plus its sign bit;
 * n % d = n - q d. Values narrower than 4 bytes, sign-extended to 32 bits,
 * divide as 32-bit ones. */
static void gen_sdiv_const(struct x64_cg *g, const struct ir_insn *in, const struct type *dt,
			   const struct val *d, const struct val *a, int64_t dv)
{
	struct x64_ctx *C = g->C;
	uint32_t sz = x64_scalar_size(dt);
	uint8_t w = szof(sz);
	unsigned nbits = w == X64_SZ64 ? 64u : 32u;
	uint8_t rn = load_gpr(g, a, 0, X64_SCR1);
	if (rn != X64_RCX)
		x64_em_mov_rr(C, X64_SZ64, X64_RCX, rn);   /* n in rcx */
	int k = log2_exact((uint64_t)dv);
	if (k > 0) {
		x64_em_mov_rr(C, w, X64_RAX, X64_RCX);
		x64_em_shift_ri(C, X64_SH_SAR, w, X64_RAX, (uint8_t)(nbits - 1u));
		x64_em_shift_ri(C, X64_SH_SHR, w, X64_RAX, (uint8_t)(nbits - (unsigned)k));
		x64_em_alu_rr(C, X64_ALU_ADD, w, X64_RAX, X64_RCX);
		x64_em_shift_ri(C, X64_SH_SAR, w, X64_RAX, (uint8_t)k);
	} else {
		/* the magic number and shift (Hacker's Delight, magic) */
		uint64_t two = UINT64_C(1) << (nbits - 1u), ad = (uint64_t)dv;
		uint64_t anc = two - 1u - two % ad;
		uint64_t q1 = two / anc, r1 = two - q1 * anc, q2 = two / ad, r2 = two - q2 * ad, delta;
		unsigned p = nbits - 1u;
		uint64_t wmask = nbits == 64 ? ~UINT64_C(0) : 0xFFFFFFFFu;
		do {
			p++;
			q1 = (2u * q1) & wmask;
			r1 = (2u * r1) & wmask;
			if (r1 >= anc) {
				q1 = (q1 + 1u) & wmask;
				r1 = (r1 - anc) & wmask;
			}
			q2 = (2u * q2) & wmask;
			r2 = (2u * r2) & wmask;
			if (r2 >= ad) {
				q2 = (q2 + 1u) & wmask;
				r2 = (r2 - ad) & wmask;
			}
			delta = ad - r2;
		} while (q1 < delta || (q1 == delta && r1 == 0));
		uint64_t m = (q2 + 1u) & wmask;
		unsigned sh = p - nbits;
		int mneg = ((m >> (nbits - 1u)) & 1u) != 0;
		x64_em_mov_ri(C, w, X64_RAX, w == X64_SZ64 ? (int64_t)m : (int64_t)(uint32_t)m);
		x64_em_unary(C, X64_UN_IMUL, w, X64_RCX);   /* rdx:rax = m * n, signed */
		if (mneg)
			x64_em_alu_rr(C, X64_ALU_ADD, w, X64_RDX, X64_RCX);
		if (sh)
			x64_em_shift_ri(C, X64_SH_SAR, w, X64_RDX, (uint8_t)sh);
		x64_em_mov_rr(C, w, X64_RAX, X64_RDX);
		x64_em_shift_ri(C, X64_SH_SHR, w, X64_RAX, (uint8_t)(nbits - 1u));
		x64_em_alu_rr(C, X64_ALU_ADD, w, X64_RAX, X64_RDX);   /* q in rax */
	}
	uint8_t res = X64_RAX;
	if (in->op == IR_REM) {
		struct x64_mi *mi = x64_emit(C, XM_IMUL_RRI);
		mi->sz = w;
		mi->rd = X64_RAX;
		mi->rs = X64_RAX;
		mi->imm = (int32_t)dv;
		x64_em_alu_rr(C, X64_ALU_SUB, w, X64_RCX, X64_RAX);
		res = X64_RCX;
	}
	uint8_t rd = dst_gpr(d, 0, res);
	if (sz < 4 && needs_norm(g, in))
		norm_gpr(g, rd, res, dt);
	else
		mov_if(C, w, rd, res);
	store_gpr(g, d, 0, rd);
}

static void gen_divrem(struct x64_cg *g, const struct ir_insn *in, const struct type *dt,
		       const struct val *d, const struct val *a, const struct val *c)
{
	struct x64_ctx *C = g->C;
	uint32_t sz = x64_scalar_size(dt);
	uint8_t w = szof(sz);
	int sgn = x64_is_signed(dt), rem = in->op == IR_REM;
	uint8_t rb;
	if (c->kind == V_REG) {
		rb = c->r[0];
	} else {
		rb = load_gpr(g, c, 0, X64_SCR1);
	}
	uint8_t ra = load_gpr(g, a, 0, X64_SCR0);
	if (ra != X64_RAX)
		x64_em_mov_rr(C, w, X64_RAX, ra);
	uint32_t done = x64_new_label(C);
	if (sgn && !(c->kind == V_IMM && norm_imm(c->imm, dt) != norm_imm((uint64_t)-1, dt))) {
		/* MIN / -1 faults on x86: a / -1 is -a (wrapping), a % -1 is 0 */
		uint32_t div = x64_new_label(C);
		x64_em_alu_ri(C, X64_ALU_CMP, w, rb, -1);
		x64_em_jcc(C, X64_CC_NE, div);
		if (rem)
			x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
		else
			x64_em_unary(C, X64_UN_NEG, w, X64_RAX);
		x64_em_jmp(C, done);
		x64_place_label(C, div);
	}
	if (sgn)
		x64_emit(C, w == X64_SZ64 ? XM_CQO : XM_CDQ);
	else
		x64_em_mov_ri(C, X64_SZ32, X64_RDX, 0);
	x64_em_unary(C, sgn ? X64_UN_IDIV : X64_UN_DIV, w, rb);
	x64_place_label(C, done);
	uint8_t res = rem ? X64_RDX : X64_RAX;
	uint8_t rd = dst_gpr(d, 0, res);
	if (sz < 4 && needs_norm(g, in))
		norm_gpr(g, rd, res, dt);
	else if (rd != res)
		x64_em_mov_rr(C, w, rd, res);
	store_gpr(g, d, 0, rd);
}

/* Whether the check at i fuses with the add or sub after it (fuse_check) */
static int check_fuses(const struct ir_func *f, const struct ir_block *bl, uint32_t i)
{
	const struct ir_insn *in = &bl->ins[i];
	if ((in->op != IR_CHECK_ADD && in->op != IR_CHECK_SUB && in->op != IR_CHECK_MUL) || i + 1u >= bl->n)
		return 0;
	const struct ir_insn *nx = &bl->ins[i + 1u];
	if (nx->op != (in->op == IR_CHECK_ADD ? IR_ADD : in->op == IR_CHECK_SUB ? IR_SUB : IR_MUL) ||
	    nx->n != 2 || nx->dst == IR_NONE || nx->dst >= f->nregs)
		return 0;
	for (int k = 0; k < 2; k++)
		if (nx->a[k].kind != in->a[k].kind ||
		    (nx->a[k].kind == IRO_REG ? nx->a[k].reg != in->a[k].reg : nx->a[k].imm != in->a[k].imm))
			return 0;
	struct type *t = in->ty ? in->ty
		: in->a[0].kind == IRO_REG && in->a[0].reg < f->nregs ? f->regs[in->a[0].reg].ty : NULL;
	struct type *dt = f->regs[nx->dst].ty;
	if (!t || !dt || x64_is_float(dt) || t != dt)
		return 0;
	uint32_t sz = x64_scalar_size(t);
	/* a multiply's overflow is imul's OF: signed ones only */
	return (sz == 4 || sz == 8) && (in->op != IR_CHECK_MUL || x64_is_signed(t));
}

/* check_add a, b or check_sub a, b right before the add or sub of the same
 * operands into a register of 4 or 8 bytes: the one instruction, its flags
 * checked (docs/x64.md §5). 1 when done (skip_next set). */
static int fuse_check(struct x64_cg *g, const struct ir_block *bl, uint32_t i, const struct ir_insn *in)
{
	if (!check_fuses(g->f, bl, i))
		return 0;
	const struct ir_insn *nx = &bl->ins[i + 1u];
	struct type *t = in->ty ? in->ty : otype(g, &in->a[0], NULL);
	uint32_t sz = x64_scalar_size(t);
	struct val d = dst_val(g, nx);
	uint8_t w = szof(sz);
	int add = in->op == IR_CHECK_ADD;
	struct val a = val_of(g, &in->a[0], t), c = val_of(g, &in->a[1], t);
	uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
	if (in->op == IR_CHECK_MUL) {
		if (a.kind == V_IMM && c.kind != V_IMM) {
			struct val tv = a;
			a = c;
			c = tv;
		}
		if (c.kind == V_IMM && (w == X64_SZ32 || ((int64_t)c.imm >= INT32_MIN && (int64_t)c.imm <= INT32_MAX))) {
			uint8_t ra = load_gpr(g, &a, 0, X64_SCR0);
			struct x64_mi *mi = x64_emit(g->C, XM_IMUL_RRI);
			mi->sz = w;
			mi->rd = rd;
			mi->rs = ra;
			mi->imm = w == X64_SZ32 ? (int32_t)(uint32_t)c.imm : (int64_t)c.imm;
		} else {
			uint8_t rb = load_gpr(g, &c, 0, X64_SCR3);
			uint8_t ra = load_gpr(g, &a, 0, X64_SCR0);
			if (rd == rb) {
				imul_rr(g, w, rd, ra);
			} else {
				mov_if(g->C, X64_SZ64, rd, ra);
				imul_rr(g, w, rd, rb);
			}
		}
		trap_unless(g, X64_CC_NO, in->aux);
		store_gpr(g, &d, 0, rd);
		g->skip_next = 1;
		return 1;
	}
	if (add && a.kind == V_IMM && c.kind != V_IMM) {   /* 1 + x as x + 1 */
		struct val tv = a;
		a = c;
		c = tv;
	}
	if (c.kind == V_IMM && (w == X64_SZ32 || ((int64_t)c.imm >= INT32_MIN && (int64_t)c.imm <= INT32_MAX))) {
		uint8_t ra = load_gpr(g, &a, 0, X64_SCR0);
		mov_if(g->C, w, rd, ra);
		x64_em_alu_ri(g->C, add ? X64_ALU_ADD : X64_ALU_SUB, w, rd,
			      w == X64_SZ32 ? (int32_t)(uint32_t)c.imm : (int64_t)c.imm);
	} else {
		uint8_t rb = load_gpr(g, &c, 0, X64_SCR3);
		uint8_t ra = load_gpr(g, &a, 0, X64_SCR0);
		rd = alu3(g, add ? X64_ALU_ADD : X64_ALU_SUB, w, rd, ra, rb, add);
	}
	trap_unless(g, x64_is_signed(t) ? X64_CC_NO : X64_CC_AE, in->aux);
	store_gpr(g, &d, 0, rd);
	g->skip_next = 1;
	return 1;
}

/* ---- Folds into the next instruction (docs/x64.md §5) -------------------- */

/* The load or store right after an address producer (field, element) whose
 * one use is that access's address; NULL otherwise. A store --check-roots
 * instruments keeps its address in a register. */
static const struct ir_insn *fold_access_of(const struct x64_cg *g, const struct ir_block *bl,
					    uint32_t i, const struct ir_insn *in)
{
	if (i + 1u >= bl->n || in->dst == IR_NONE || in->dst >= g->f->nregs || g->uses[in->dst] != 1)
		return NULL;
	const struct ir_insn *nx = &bl->ins[i + 1u];
	if ((nx->op != IR_LOAD && nx->op != IR_STORE) || nx->a[0].kind != IRO_REG ||
	    nx->a[0].reg != in->dst)
		return NULL;
	if (nx->op == IR_STORE && g->C->check_roots && nx->space != IRS_IO)
		return NULL;
	return nx;
}

/* The load ld at m whose one reader is op, the instruction right after it:
 * an add, sub (the load its second operand), and, or or xor of the same
 * 4 or 8 bytes, done as that instruction with a memory operand (docs/x64.md
 * §5). 1 when done. */
static int load_into_alu(struct x64_cg *g, const struct ir_insn *ld, const struct ir_insn *op,
			 struct x64_mem m)
{
	if (!op || ld->op != IR_LOAD || ld->dst == IR_NONE || ld->dst >= g->f->nregs ||
	    g->uses[ld->dst] != 1 || op->n != 2 || op->dst == IR_NONE || op->dst >= g->f->nregs)
		return 0;
	if (op->op != IR_ADD && op->op != IR_SUB && op->op != IR_AND && op->op != IR_OR && op->op != IR_XOR)
		return 0;
	struct type *t = rty(g, ld->dst), *dt = rty(g, op->dst);
	if (!t || t != dt || x64_is_float(t) || x64_reg_class(t) != X64C_GPR || x64_is_endian_be(t))
		return 0;
	uint32_t sz = x64_scalar_size(t);
	if (sz != 4 && sz != 8)
		return 0;
	int at0 = op->a[0].kind == IRO_REG && op->a[0].reg == ld->dst;
	int at1 = op->a[1].kind == IRO_REG && op->a[1].reg == ld->dst;
	if (at0 == at1 || (op->op == IR_SUB && !at1))
		return 0;
	const struct ir_opnd *other = at0 ? &op->a[1] : &op->a[0];
	struct val d = dst_val(g, op);
	if (d.kind == V_NONE)
		return 1;   /* nothing reads the result: the load and op both dead */
	uint8_t w = szof(sz);
	uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
	if (rd == m.base || rd == m.index)   /* the address must outlive the first move */
		rd = m.base == X64_SCR0 || m.index == X64_SCR0 ? X64_SCR3 : X64_SCR0;
	struct val ov = val_of(g, other, t);
	if (ov.kind == V_REG && ov.r[0] == rd) {
		/* already there */
	} else if (ov.kind == V_IMM && w == X64_SZ64 && !((int64_t)ov.imm >= INT32_MIN && (int64_t)ov.imm <= INT32_MAX)) {
		x64_em_mov_ri(g->C, X64_SZ64, rd, (int64_t)ov.imm);
	} else if (ov.kind == V_IMM) {
		x64_em_mov_ri(g->C, w, rd, w == X64_SZ32 ? (int64_t)(uint32_t)ov.imm : (int64_t)ov.imm);
	} else if (ov.kind == V_REG) {
		x64_em_mov_rr(g->C, w, rd, ov.r[0]);
	} else if (ov.kind == V_STACK) {
		x64_em_mov_rm(g->C, w, rd, SP(ov.off));
	} else {
		uint8_t r = load_gpr(g, &ov, 0, rd);
		mov_if(g->C, w, rd, r);
	}
	enum x64_alu a = op->op == IR_ADD ? X64_ALU_ADD : op->op == IR_SUB ? X64_ALU_SUB
		: op->op == IR_AND ? X64_ALU_AND : op->op == IR_OR ? X64_ALU_OR : X64_ALU_XOR;
	struct x64_mi *mi = x64_emit(g->C, XM_ALU_RM);
	mi->aux = (uint8_t)a;
	mi->sz = w;
	mi->rd = rd;
	mi->mem = m;
	store_gpr(g, &d, 0, rd);
	return 1;
}

/* The access nx at the address m (its base and index scratch registers or
 * allocated ones; r11 and r10 are free); with `after` the instruction
 * after nx, 1 when that was done too (load_into_alu) */
static int emit_folded_access(struct x64_cg *g, const struct ir_insn *nx, struct x64_mem m,
			      const struct ir_insn *after)
{
	if (load_into_alu(g, nx, after, m))
		return 1;
	struct x64_ctx *C = g->C;
	struct x64_mem m8 = m;
	m8.disp += 8;
	if (nx->op == IR_LOAD) {
		struct val d = dst_val(g, nx);
		struct type *t = nx->dst != IR_NONE ? rty(g, nx->dst) : NULL;
		if (d.kind == V_NONE || !t)
			return 0;
		if (is_vfp(d.cls)) {
			uint8_t rd = dst_fp(&d, X64_FSCR0);
			int k = xk_of(d.cls);
			if (d.cls == X64C_V128 && x64_scalar_size(t) == 8)
				k = 1;
			x64_xmov_rm(C, k, rd, m);
			store_fp(g, &d, rd);
			return 0;
		}
		if (d.cls == X64C_PAIR) {
			x64_em_mov_rm(C, X64_SZ64, X64_SCR3, m);
			x64_em_mov_rm(C, X64_SZ64, X64_SCR4, m8);
			store_gpr(g, &d, 0, X64_SCR3);
			store_gpr(g, &d, 1, X64_SCR4);
			return 0;
		}
		uint8_t rd = dst_gpr(&d, 0, X64_SCR3);
		x64_em_load(C, x64_scalar_size(t), x64_is_signed(t), rd, m);
		store_gpr(g, &d, 0, rd);
		return 0;
	}
	struct type *t = otype(g, &nx->a[1], NULL);
	if (!t)
		t = pointee(g, &nx->a[0]);
	struct val vv = val_of(g, &nx->a[1], t);
	uint32_t sz = x64_scalar_size(t);
	if (is_vfp(vv.cls)) {
		int k = xk_of(vv.cls);
		if (vv.cls == X64C_V128 && sz == 8)
			k = 1;
		uint8_t rf = load_fp(g, &vv, X64_FSCR0);
		x64_xmov_mr(C, k, m, rf);
		return 0;
	}
	if (vv.cls == X64C_PAIR) {
		uint8_t r0 = load_gpr(g, &vv, 0, X64_SCR3);
		x64_em_mov_mr(C, X64_SZ64, m, r0);
		uint8_t r1 = load_gpr(g, &vv, 1, X64_SCR3);
		x64_em_mov_mr(C, X64_SZ64, m8, r1);
		return 0;
	}
	if (vv.kind == V_IMM && (sz < 8 || ((int64_t)vv.imm >= INT32_MIN && (int64_t)vv.imm <= INT32_MAX))) {
		struct x64_mi *mi = x64_emit(C, XM_MOV_MI);
		mi->sz = sz >= 8 ? X64_SZ64 : sz == 4 ? X64_SZ32 : sz == 2 ? X64_SZ16 : X64_SZ8;
		mi->mem = m;
		mi->imm = (int32_t)vv.imm;
		return 0;
	}
	uint8_t rv = load_gpr(g, &vv, 0, X64_SCR3);
	x64_em_store(C, sz ? sz : 1u, m, rv);
	return 0;
}

/* The bytes an element step of ex's array takes (1 when not an array) */
/* An element size that is 3, 5 or 9 times a scale of 1, 2, 4 or 8: the
 * index times it as two leas, [i + i*(k - 1)] and then the scale (*k the
 * 3, 5 or 9) */
static int lea_split(uint32_t es, uint8_t *k)
{
	static const uint8_t ks[3] = {3, 5, 9};
	for (int a = 0; a < 3; a++)
		for (uint32_t sc = 1; sc <= 8u; sc <<= 1)
			if (es == ks[a] * sc) {
				if (k)
					*k = ks[a];
				return 1;
			}
	return 0;
}

static uint32_t elem_size(const struct x64_cg *g, const struct ir_insn *ex)
{
	struct type *at = pointee(g, &ex->a[0]);
	if (!at || at->kind != TY_ARRAY || !at->a)
		return 1u;
	type_layout(at->a);
	return x64_align_up(at->a->size, at->a->align ? at->a->align : 1u);
}

/* A shift by an immediate (in, at i), the opposite shift of the same
 * register by the rest of its width, and the or, xor or add of the two:
 * one rotate (docs/x64.md §5). 1 when done (skip_next set). */
static int fold_rotate(struct x64_cg *g, const struct ir_block *bl, uint32_t i, const struct ir_insn *in)
{
	struct type *dt = rty(g, in->dst);
	if (!dt || x64_is_float(dt) || x64_is_signed(dt) || in->a[0].kind != IRO_REG ||
	    in->a[1].kind != IRO_IMM || i + 2u >= bl->n || g->uses[in->dst] != 1)
		return 0;
	uint32_t sz = x64_scalar_size(dt);
	if (sz != 4 && sz != 8)
		return 0;
	uint32_t wbits = 8u * sz, sh = (uint32_t)in->a[1].imm;
	if (in->a[1].imm <= 0 || sh >= wbits)
		return 0;
	const struct ir_insn *nx = &bl->ins[i + 1u], *o = &bl->ins[i + 2u];
	if ((nx->op != IR_SHL && nx->op != IR_SHR) || nx->op == in->op || nx->a[0].kind != IRO_REG ||
	    nx->a[0].reg != in->a[0].reg || nx->a[1].kind != IRO_IMM ||
	    nx->a[1].imm != (int64_t)(wbits - sh) || nx->dst == IR_NONE || nx->dst == in->a[0].reg ||
	    nx->dst >= g->f->nregs || g->uses[nx->dst] != 1 || rty(g, nx->dst) != dt)
		return 0;
	if ((o->op != IR_OR && o->op != IR_XOR && o->op != IR_ADD) || o->n != 2 || o->a[0].kind != IRO_REG ||
	    o->a[1].kind != IRO_REG || o->dst == IR_NONE || rty(g, o->dst) != dt ||
	    !((o->a[0].reg == in->dst && o->a[1].reg == nx->dst) ||
	      (o->a[0].reg == nx->dst && o->a[1].reg == in->dst)))
		return 0;
	struct val d = dst_val(g, o);
	if (d.kind != V_NONE) {
		uint8_t w = szof(sz);
		struct val a = val_of(g, &in->a[0], dt);
		uint8_t ra = load_gpr(g, &a, 0, X64_SCR0), rd = dst_gpr(&d, 0, X64_SCR0);
		mov_if(g->C, w, rd, ra);
		x64_em_shift_ri(g->C, X64_SH_ROL, w, rd, (uint8_t)(in->op == IR_SHL ? sh : wbits - sh));
		store_gpr(g, &d, 0, rd);
	}
	g->skip_next = 2;
	return 1;
}

/* The label a branch from block `from` to block `to` goes to: past the
 * loads of the registers a loop keeps values in when the branch comes from
 * a block that keeps them too (§4) */
uint32_t x64_succ_label(const struct x64_cg *g, uint32_t from, uint32_t to)
{
	/* an edge out of a hole in values' intervals: through its pad (§4) */
	if (g->ra.npads) {
		uint32_t lo = 0, hi = g->ra.npads;
		while (lo < hi) {
			uint32_t mid = (lo + hi) / 2u;
			const struct x64_pad *pd = &g->ra.pads[mid];
			if (pd->from < from || (pd->from == from && pd->to < to))
				lo = mid + 1u;
			else
				hi = mid;
		}
		if (lo < g->ra.npads && g->ra.pads[lo].from == from && g->ra.pads[lo].to == to &&
		    !g->ra.pads[lo].merged)
			return g->ra.pads[lo].lbl;
	}
	if (g->ra.ploop && to < g->f->nblocks && from < g->f->nblocks) {
		uint32_t L = g->ra.ploop[to];
		if (L != UINT32_MAX && g->ra.pentry[to] && g->ra.ploop[from] == L)
			return g->body_lbl[to];
	}
	return g->blk_lbl[to];
}

/* A conditional branch from block b: to tb when cc holds, else to fb;
 * nothing for a successor that is the next block and the label after it */
static void emit_cbranch(struct x64_cg *g, uint32_t b, enum x64_cc cc, uint32_t tb, uint32_t fb)
{
	uint32_t tl = x64_succ_label(g, b, tb), fl = x64_succ_label(g, b, fb);
	uint32_t nx = g->next_of[b];
	int tnext = tb == nx && tl == g->blk_lbl[tb], fnext = fb == nx && fl == g->blk_lbl[fb];
	if (tnext) {
		x64_em_jcc(g->C, (enum x64_cc)(cc ^ 1), fl);
	} else if (!fnext && fb < g->f->nblocks && tb < g->f->nblocks && g->epos[fb] <= g->epos[b] &&
		   g->epos[tb] > g->epos[b]) {
		/* neither next: the branch back (a loop's) the conditional one */
		x64_em_jcc(g->C, (enum x64_cc)(cc ^ 1), fl);
		x64_em_jmp(g->C, tl);
	} else {
		x64_em_jcc(g->C, cc, tl);
		if (!fnext)
			x64_em_jmp(g->C, fl);
	}
}

/* ---- The dispatch -------------------------------------------------------------------- */

void x64_gen_insn(struct x64_cg *g, uint32_t b, uint32_t i)
{
	struct x64_ctx *C = g->C;
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	uint32_t next_blk = g->next_of[b];
	g->sp = in->sp;
	g->cur_block = b;
	x64_mark_line(C, in->sp);
	struct type *dt = in->dst != IR_NONE ? rty(g, in->dst) : NULL;

	if (g->alias_in && g->alias_in != in)
		g->alias_in = NULL;
	/* part of a combined load: nothing (§5) */
	if (g->ra.cskip && g->ra.cskip[g->ra.pos[b] + i])
		return;

	/* a result read once, by the copy right after it: computed into the
	 * copy's destination, the copy left out (docs/x64.md §5) */
	g->fwd_in = NULL;
	const struct ir_insn *cp = i + 1u < bl->n ? &bl->ins[i + 1u] : NULL;
	if (cp && cp->op == IR_COPY && cp->a[0].kind == IRO_REG && in->dst != IR_NONE &&
	    in->dst < g->f->nregs && cp->a[0].reg == in->dst && g->uses[in->dst] == 1 &&
	    cp->dst != IR_NONE && cp->dst < g->f->nregs && cp->dst != in->dst && rty(g, cp->dst) == dt &&
	    dt && x64_reg_class(dt) == X64C_GPR && g->ra.loc[in->dst].kind != X64L_FRAME &&
	    (g->ra.loc[cp->dst].kind == X64L_REG || g->ra.loc[cp->dst].kind == X64L_STACK)) {
		switch (in->op) {
		case IR_ADD: case IR_SUB: case IR_MUL: case IR_AND: case IR_OR: case IR_XOR:
		case IR_NEG: case IR_NOT: case IR_LOAD:
			g->fwd_in = in;
			g->fwd_dst = cp->dst;
			break;
		case IR_SHL: case IR_SHR:
			if (in->a[1].kind == IRO_IMM) {
				g->fwd_in = in;
				g->fwd_dst = cp->dst;
			}
			break;
		default:
			break;
		}
	}

	switch (in->op) {
	case IR_COPY: {
		struct val d = dst_val(g, in);
		struct val s = val_of(g, &in->a[0], dt);
		copy_val(g, &d, &s);
		break;
	}

	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_DIV:
	case IR_REM: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		/* a 64-bit index plus or minus a constant, read once, by the element
		 * right after it: the element's displacement takes the constant */
		const struct ir_insn *ex = i + 1u < bl->n ? &bl->ins[i + 1u] : NULL;
		if ((in->op == IR_ADD || in->op == IR_SUB) && ex && ex->op == IR_ELEM && dt &&
		    !x64_is_float(dt) && x64_scalar_size(dt) == 8 && in->a[0].kind == IRO_REG &&
		    in->a[1].kind == IRO_IMM && in->a[1].imm > -(1 << 20) && in->a[1].imm < (1 << 20) &&
		    g->uses[in->dst] == 1 && ex->a[1].kind == IRO_REG && ex->a[1].reg == in->dst &&
		    !(ex->a[0].kind == IRO_REG && ex->a[0].reg == in->dst) && in->a[0].reg < g->f->nregs &&
		    x64_reg_class(rty(g, in->a[0].reg)) == X64C_GPR && elem_size(g, ex) <= (1u << 10)) {
			/* the index itself left out for this add (a slice's length,
			 * IR_LEN): the element reads what that names, so the alias
			 * goes on from it; replaced, the element would read a register
			 * nothing wrote (xs[xs.len() - 1] after a call) */
			if (!(g->alias_in == in && g->alias_from == in->a[0].reg)) {
				g->alias_to = in->a[0].reg;
				g->alias_word = 0;
				g->alias_disp = 0;
			}
			g->alias_from = in->dst;
			g->alias_in = ex;
			g->alias_disp += in->op == IR_ADD ? in->a[1].imm : -in->a[1].imm;
			break;
		}
		struct val a = val_of(g, &in->a[0], dt);
		struct val c = val_of(g, &in->a[1], dt);
		if (x64_is_float(dt)) {
			int f64 = dt->bits == 64;
			enum x64_sse_op op;
			switch (in->op) {
			case IR_ADD: op = f64 ? X64_SSE_ADDSD : X64_SSE_ADDSS; break;
			case IR_SUB: op = f64 ? X64_SSE_SUBSD : X64_SSE_SUBSS; break;
			case IR_MUL: op = f64 ? X64_SSE_MULSD : X64_SSE_MULSS; break;
			case IR_DIV: op = f64 ? X64_SSE_DIVSD : X64_SSE_DIVSS; break;
			default:
				unsupported(g, "floating-point remainder");
				return;
			}
			uint8_t rb = load_fp(g, &c, X64_FSCR1);
			uint8_t ra = load_fp(g, &a, X64_FSCR0);
			uint8_t rd = dst_fp(&d, X64_FSCR0);
			int comm = in->op == IR_ADD || in->op == IR_MUL;
			if (rd == ra) {
				x64_em_sse_rr(C, op, rd, rb);
			} else if (rd == rb && comm) {
				x64_em_sse_rr(C, op, rd, ra);
			} else if (rd == rb) {
				x64_xmov_rr(C, 2, X64_FSCR0, ra);
				x64_em_sse_rr(C, op, X64_FSCR0, rb);
				rd = X64_FSCR0;
			} else {
				x64_xmov_rr(C, 2, rd, ra);
				x64_em_sse_rr(C, op, rd, rb);
			}
			store_fp(g, &d, rd);
			break;
		}
		uint32_t sz = x64_scalar_size(dt);
		uint8_t w = szof(sz);
		int sgn = x64_is_signed(dt);
		if (in->op == IR_DIV || in->op == IR_REM) {
			uint64_t imm = c.kind == V_IMM ? (sz >= 8 ? c.imm : c.imm & 0xFFFFFFFFu) : 0;
			if (c.kind == V_IMM && !sgn && imm && !(imm & (imm - 1))) {
				int k = log2_exact(imm);
				uint8_t ra = load_gpr(g, &a, 0, X64_SCR0), rd = dst_gpr(&d, 0, X64_SCR0);
				mov_if(C, w, rd, ra);
				if (in->op == IR_DIV && k)
					x64_em_shift_ri(C, X64_SH_SHR, w, rd, (uint8_t)k);
				else if (in->op == IR_REM)
					x64_em_alu_ri(C, X64_ALU_AND, w, rd, (int64_t)(imm - 1));
				store_gpr(g, &d, 0, rd);
				break;
			}
			if (c.kind == V_IMM && !sgn && imm > 1) {
				gen_udiv_const(g, in, dt, &d, &a, imm);
				break;
			}
			if (c.kind == V_IMM && sgn) {
				int64_t sv = sz >= 8 ? (int64_t)c.imm : (int64_t)(int32_t)(uint32_t)c.imm;
				if (sv > 1 && sv <= INT32_MAX) {
					gen_sdiv_const(g, in, dt, &d, &a, sv);
					break;
				}
			}
			gen_divrem(g, in, dt, &d, &a, &c);
			break;
		}
		if (in->op == IR_MUL && a.kind == V_IMM && c.kind != V_IMM) {
			struct val t = a;
			a = c;
			c = t;
		}
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
		if (c.kind == V_IMM && (w == X64_SZ32 || ((int64_t)c.imm >= INT32_MIN && (int64_t)c.imm <= INT32_MAX))) {
			int64_t imm = w == X64_SZ32 ? (int32_t)(uint32_t)c.imm : (int64_t)c.imm;
			uint8_t ra = a.kind == V_REG ? a.r[0] : load_gpr(g, &a, 0, rd);
			if (in->op == IR_MUL) {
				int k = log2_exact((uint64_t)(w == X64_SZ32 ? (uint32_t)imm : (uint64_t)imm));
				if (k >= 0) {
					mov_if(C, w, rd, ra);
					if (k)
						x64_em_shift_ri(C, X64_SH_SHL, w, rd, (uint8_t)k);
				} else if (imm == 3 || imm == 5 || imm == 9) {   /* lea rd, [ra + ra*(imm - 1)] */
					struct x64_mi *m = x64_emit(C, XM_LEA);
					m->sz = w;
					m->rd = rd;
					m->mem = x64_mem_sib(ra, ra, (uint8_t)(imm - 1), 0);
				} else {
					struct x64_mi *m = x64_emit(C, XM_IMUL_RRI);
					m->sz = w;
					m->rd = rd;
					m->rs = ra;
					m->imm = imm;
				}
			} else if (a.kind == V_REG && a.r[0] != rd && sz >= 4 && imm != INT32_MIN) {
				/* a three-operand add: lea */
				struct x64_mi *m = x64_emit(C, XM_LEA);
				m->sz = w;
				m->rd = rd;
				m->mem = AT(a.r[0], (int32_t)(in->op == IR_ADD ? imm : -imm));
			} else {
				mov_if(C, w, rd, ra);
				x64_em_alu_ri(C, in->op == IR_ADD ? X64_ALU_ADD : X64_ALU_SUB, w, rd, imm);
			}
		} else if (in->op == IR_ADD && a.kind == V_REG && c.kind == V_REG &&
			   rd != a.r[0] && rd != c.r[0] && sz >= 4 &&
			   a.r[0] != X64_RSP && c.r[0] != X64_RSP) {
			struct x64_mi *m = x64_emit(C, XM_LEA);
			m->sz = w;
			m->rd = rd;
			m->mem = x64_mem_sib(a.r[0], c.r[0], 1, 0);
		} else if (in->op != IR_MUL) {
			rd = alu_val(g, in->op == IR_ADD ? X64_ALU_ADD : X64_ALU_SUB, w, rd, a, c, in->op == IR_ADD);
		} else {
			uint8_t rb = load_gpr(g, &c, 0, X64_SCR3);
			uint8_t ra = load_gpr(g, &a, 0, X64_SCR0);
			if (in->op == IR_MUL) {
				if (rd == ra) {
					imul_rr(g, w, rd, rb);
				} else if (rd == rb) {
					imul_rr(g, w, rd, ra);
				} else {
					x64_em_mov_rr(C, X64_SZ64, rd, ra);
					imul_rr(g, w, rd, rb);
				}
			}
		}
		if (sz < 4 && needs_norm(g, in))
			norm_gpr(g, rd, rd, dt);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_AND:
	case IR_OR:
	case IR_XOR: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		if (g->ra.croot && g->ra.croot[g->ra.pos[b] + i] != UINT32_MAX) {
			/* the top of combined byte loads: one load (and a bswap) */
			const struct x64_comb *cb = &g->ra.comb[g->ra.croot[g->ra.pos[b] + i]];
			struct val bv = val_reg(g, cb->base);
			uint8_t rb = X64_RSP;
			int64_t disp = cb->disp;
			if (bv.kind == V_FRAME)
				disp += bv.off;
			else if (bv.kind == V_REG)
				rb = bv.r[0];
			else
				rb = load_gpr(g, &bv, 0, X64_SCR0);
			struct x64_mem m = AT(rb, (int32_t)disp);
			if (cb->idx != IR_NONE) {
				struct val iv = val_reg(g, cb->idx);
				m = x64_mem_sib(rb, load_gpr(g, &iv, 0, X64_SCR3), 1, (int32_t)disp);
			}
			uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
			x64_em_load(C, cb->width, 0, rd, m);
			if (cb->bswap) {
				struct x64_mi *mi = x64_emit(C, XM_BSWAP);
				mi->sz = cb->width == 8 ? X64_SZ64 : X64_SZ32;
				mi->rd = rd;
			}
			store_gpr(g, &d, 0, rd);
			break;
		}
		struct val a = val_of(g, &in->a[0], dt);
		struct val c = val_of(g, &in->a[1], dt);
		uint8_t w = szof(x64_scalar_size(dt));
		enum x64_alu op = in->op == IR_AND ? X64_ALU_AND : in->op == IR_OR ? X64_ALU_OR : X64_ALU_XOR;
		if (a.kind == V_IMM && c.kind != V_IMM) {
			struct val t = a;
			a = c;
			c = t;
		}
		uint8_t rd = alu_val(g, op, w, dst_gpr(&d, 0, X64_SCR0), a, c, 1);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_SHL:
	case IR_SHR: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		uint32_t sz = x64_scalar_size(dt);
		uint8_t w = szof(sz);
		int left = in->op == IR_SHL, arith = !left && x64_is_signed(dt);
		enum x64_shift op = left ? X64_SH_SHL : arith ? X64_SH_SAR : X64_SH_SHR;
		if (fold_rotate(g, bl, i, in))
			break;
		/* (x << 1|2|3) + y -> lea rd, [ry + rx*s] */
		if (left && sz >= 4 && in->a[1].kind == IRO_IMM && in->a[1].imm >= 1 && in->a[1].imm <= 3 &&
		    in->dst != IR_NONE && g->uses[in->dst] == 1 && i + 1u < bl->n &&
		    !(g->ra.cskip && g->ra.cskip[g->ra.pos[b] + i + 1u]) &&
		    (!g->ra.ev || g->ra.ev[in->dst] == UINT32_MAX)) {
			const struct ir_insn *nx = &bl->ins[i + 1u];
			if (nx->op == IR_ADD && nx->n == 2 && nx->dst != IR_NONE && rty(g, nx->dst) == dt) {
				int at0 = nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst;
				int at1 = nx->a[1].kind == IRO_REG && nx->a[1].reg == in->dst;
				if (at0 != at1) {
					struct val sv = val_of(g, &in->a[0], dt);
					struct val ov = val_of(g, at0 ? &nx->a[1] : &nx->a[0], dt);
					if (sv.kind == V_REG && ov.kind == V_REG &&
					    sv.r[0] != X64_RSP && ov.r[0] != X64_RSP) {
						struct val nd = dst_val(g, nx);
						if (nd.kind != V_NONE) {
							uint8_t nrd = dst_gpr(&nd, 0, X64_SCR0);
							struct x64_mi *m = x64_emit(C, XM_LEA);
							m->sz = w;
							m->rd = nrd;
							m->mem = x64_mem_sib(ov.r[0], sv.r[0],
									     (uint8_t)(1u << in->a[1].imm), 0);
							store_gpr(g, &nd, 0, nrd);
						}
						g->skip_next = 1;
						break;
					}
				}
			}
		}
		struct val a = val_of(g, &in->a[0], dt);
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
		if (in->a[1].kind == IRO_IMM) {
			uint8_t ra = load_gpr(g, &a, 0, rd);
			uint32_t sh = (uint32_t)in->a[1].imm, wbits = w == X64_SZ64 ? 64u : 32u;
			if (sh >= wbits && !arith) {
				x64_em_mov_ri(C, X64_SZ32, rd, 0);
			} else {
				mov_if(C, w, rd, ra);
				if (sh)
					x64_em_shift_ri(C, op, w, rd, (uint8_t)(sh >= wbits ? wbits - 1u : sh));
			}
		} else {
			struct val c = val_of(g, &in->a[1], otype(g, &in->a[1], t_uint_bits(64)));
			uint8_t rb = load_gpr(g, &c, 0, X64_RCX);
			if (rb != X64_RCX)
				x64_em_mov_rr(C, X64_SZ32, X64_RCX, rb);
			uint8_t ra = load_gpr(g, &a, 0, X64_SCR0);
			mov_if(C, w, rd, ra);
			struct x64_mi *m = x64_emit(C, XM_SHIFT_RCL);
			m->aux = (uint8_t)op;
			m->sz = w;
			m->rd = rd;
		}
		if (left && sz < 4 && needs_norm(g, in))
			norm_gpr(g, rd, rd, dt);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_NEG: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct val a = val_of(g, &in->a[0], dt);
		if (x64_is_float(dt)) {
			int f64 = dt->bits == 64;
			uint8_t ra = load_fp(g, &a, X64_FSCR0), rd = dst_fp(&d, X64_FSCR0);
			x64_xmov_rr(C, f64 ? 1 : 0, rd, ra);
			emit_sse_rm_sym(C, f64 ? X64_SSE_XORPD : X64_SSE_XORPS, rd, neg_mask_sym(C, f64));
			store_fp(g, &d, rd);
			break;
		}
		uint32_t sz = x64_scalar_size(dt);
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0), ra = load_gpr(g, &a, 0, rd);
		mov_if(C, szof(sz), rd, ra);
		x64_em_unary(C, X64_UN_NEG, szof(sz), rd);
		if (sz < 4 && needs_norm(g, in))
			norm_gpr(g, rd, rd, dt);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_NOT: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct val a = val_of(g, &in->a[0], dt);
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0), ra = load_gpr(g, &a, 0, rd);
		uint32_t sz = x64_scalar_size(dt);
		mov_if(C, szof(sz), rd, ra);
		if (dt && dt->kind == TY_BOOL) {
			x64_em_alu_ri(C, X64_ALU_XOR, X64_SZ32, rd, 1);
		} else {
			x64_em_unary(C, X64_UN_NOT, szof(sz), rd);
			if (sz < 4 && needs_norm(g, in))
				norm_gpr(g, rd, rd, dt);
		}
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_EQ:
	case IR_NE:
	case IR_LT:
	case IR_LE:
	case IR_GT:
	case IR_GE: {
		struct type *t = otype(g, &in->a[0], otype(g, &in->a[1], t_uint_bits(64)));
		struct val a = val_of(g, &in->a[0], t), c = val_of(g, &in->a[1], t);
		int fl = x64_is_float(t);
		/* the branch after it, past slot addresses (no code: §4) */
		uint32_t ni = i + 1u;
		while (ni + 1u < bl->n && bl->ins[ni].dst != IR_NONE && bl->ins[ni].dst < g->f->nregs &&
		       bl->ins[ni].dst != in->dst && g->ra.loc[bl->ins[ni].dst].kind == X64L_FRAME &&
		       (bl->ins[ni].op == IR_ADDR || bl->ins[ni].op == IR_FIELD || bl->ins[ni].op == IR_ELEM ||
			bl->ins[ni].op == IR_PAYLOAD))
			ni++;
		const struct ir_insn *nx = ni < bl->n ? &bl->ins[ni] : NULL;
		if (nx && nx->op == IR_CBR && nx->a[0].kind == IRO_REG && in->dst != IR_NONE &&
		    nx->a[0].reg == in->dst && g->uses[in->dst] == 1 &&
		    !(fl && (in->op == IR_EQ || in->op == IR_NE))) {
			enum x64_cc cc;
			if (fl) {
				cc = emit_fcmp(g, t, in->op, &a, &c);
			} else {
				emit_icmp(g, t, &a, &c);
				cc = int_cc(in->op, x64_is_signed(t));
			}
			emit_cbranch(g, b, cc, nx->succ[0], nx->succ[1]);
			g->skip_next = (int)(ni - i);
			break;
		}
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
		emit_cmp_value(g, t, in->op, &a, &c, rd);
		store_gpr(g, &d, 0, rd);
		/* read again later, and by the branch right after it: the value
		 * kept, the branch on its flags (setcc, movzx and a store keep
		 * them; a float's == and != end in an and or or, whose ZF is the
		 * value's too) */
		/* A value with a lifetime hole needs the driver's hole_store
		 * before either successor runs. Leave the branch separate so
		 * the taken edge can't skip that store. */
		if (nx && nx->op == IR_CBR && nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst &&
		    (!g->ra.ev || g->ra.ev[in->dst] == UINT32_MAX)) {
			enum x64_cc cc = fl ? (in->op == IR_EQ || in->op == IR_NE ? X64_CC_NE
						: emit_fcmp_cc(in->op)) : int_cc(in->op, x64_is_signed(t));
			emit_cbranch(g, b, cc, nx->succ[0], nx->succ[1]);
			g->skip_next = (int)(ni - i);
		}
		break;
	}

	case IR_CAST: {
		struct val d = dst_val(g, in);
		struct type *ft = otype(g, &in->a[0], dt);
		struct val a = val_of(g, &in->a[0], ft);
		/* an unsigned value of at most 4 bytes widened to 8 and read once,
		 * as the index of the element right after it: that element reads
		 * the value itself, whose upper bits are clear (§5) */
		const struct ir_insn *ex = i + 1u < bl->n ? &bl->ins[i + 1u] : NULL;
		if (ex && ex->op == IR_ELEM && in->a[0].kind == IRO_REG && in->dst != IR_NONE &&
		    in->dst < g->f->nregs && g->uses[in->dst] == 1 && ex->a[1].kind == IRO_REG &&
		    ex->a[1].reg == in->dst && !(ex->a[0].kind == IRO_REG && ex->a[0].reg == in->dst) &&
		    !g->foreign[in->a[0].reg] && ft && dt && !x64_is_float(ft) && !x64_is_float(dt) &&
		    !x64_is_endian_be(ft) && ft->kind != TY_BOOL && !x64_is_signed(ft) &&
		    x64_scalar_size(ft) >= 1 && x64_scalar_size(ft) <= 4 && x64_scalar_size(dt) == 8 &&
		    (a.kind == V_REG || a.kind == V_STACK)) {
			g->alias_from = in->dst;
			g->alias_to = in->a[0].reg;
			g->alias_in = ex;
			g->alias_word = 0;
			g->alias_disp = 0;
			break;
		}
		/* a value of at most 4 bytes to 4 bytes, or an unsigned one to 8,
		 * in its own register: the invariant made it already (§5) */
		if (d.kind == V_REG && a.kind == V_REG && d.r[0] == a.r[0] && in->a[0].kind == IRO_REG &&
		    !g->foreign[in->a[0].reg] && ft && dt && !x64_is_float(ft) && !x64_is_float(dt) &&
		    !x64_is_endian_be(ft) && !x64_is_endian_be(dt) && ft->kind != TY_BOOL &&
		    dt->kind != TY_BOOL) {
			uint32_t fs = x64_scalar_size(ft), ts = x64_scalar_size(dt);
			if (fs >= 1 && fs <= 4 && (ts == 4 || (ts == 8 && !x64_is_signed(ft))))
				break;
		}
		if (d.kind != V_NONE && dt && x64_scalar_size(dt) < 4 &&
		    (ub_type_max(dt) != UINT64_MAX || (g->stored_only && in->dst < g->f->nregs && g->stored_only[in->dst])) &&
		    ft && !x64_is_float(ft) && ft->kind != TY_BOOL && !needs_norm(g, in) &&
		    !x64_is_endian_be(ft) && !x64_is_endian_be(dt) &&
		    !(in->a[0].kind == IRO_REG && g->foreign[in->a[0].reg])) {
			/* An unsigned value already in range, or only stored at its width */
			uint8_t ra = load_gpr(g, &a, 0, dst_gpr(&d, 0, X64_SCR0));
			store_gpr(g, &d, 0, ra);
			break;
		}
		gen_cast(g, &d, &a, ft, dt);
		break;
	}

	case IR_OVF_ADD:
	case IR_OVF_SUB:
	case IR_OVF_MUL: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct type *t = otype(g, &in->a[0], otype(g, &in->a[1], t_uint_bits(64)));
		struct val a = val_of(g, &in->a[0], t), c = val_of(g, &in->a[1], t);
		enum x64_cc cc = emit_ovf_cond(g, in->op, t, &a, &c);
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
		x64_em_setcc(C, cc, rd);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_ADDR: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
		x64_em_lea(C, rd, SP(g->slot_off[in->k]));
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_GLOBAL: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
		if (in->glob && in->glob->thread && in->glob->thread <= C->nthreads &&
		    in->glob == C->ir->tds_region[in->glob->thread]) {
			x64_emit_tls_base(C, rd);
			x64_em_mov_rm(C, X64_SZ64, rd, AT(rd, X64_TB_DS));
			store_gpr(g, &d, 0, rd);
			break;
		}
		if (in->glob && in->glob->id < C->nstatic_ids && C->tls_off_of_id[in->glob->id] != UINT32_MAX) {
			x64_emit_tls_base(C, rd);
			x64_em_add_imm(C, rd, rd, C->tls_off_of_id[in->glob->id]);
			store_gpr(g, &d, 0, rd);
			break;
		}
		if (in->glob && in->glob == C->ir->ds_region && C->bss_ds_base_sym != UINT32_MAX) {
			x64_em_load_sym(C, X64_SZ64, rd, C->bss_ds_base_sym, 0);
			store_gpr(g, &d, 0, rd);
			break;
		}
		uint32_t si = in->glob && in->glob->id < C->nstatic_ids ? C->static_of_id[in->glob->id] : UINT32_MAX;
		if (si == UINT32_MAX)
			break;
		/* read once, by the load or store of 4 or 8 bytes right after it:
		 * that access rip-relative (docs/x64.md §5) */
		const struct ir_insn *nx = i + 1u < bl->n ? &bl->ins[i + 1u] : NULL;
		if (nx && (nx->op == IR_LOAD || nx->op == IR_STORE) && nx->a[0].kind == IRO_REG &&
		    nx->a[0].reg == in->dst && g->uses[in->dst] == 1 &&
		    !(nx->op == IR_STORE && C->check_roots && nx->space != IRS_IO)) {
			struct type *vt = nx->op == IR_LOAD ? (nx->dst != IR_NONE ? rty(g, nx->dst) : NULL)
				: otype(g, &nx->a[1], NULL);
			uint32_t vs = vt ? x64_scalar_size(vt) : 0;
			if (vt && !x64_is_float(vt) && x64_reg_class(vt) == X64C_GPR && (vs == 4 || vs == 8) &&
			    !x64_is_endian_be(vt)) {
				if (nx->op == IR_LOAD) {
					struct val ld = dst_val(g, nx);
					if (ld.kind != V_NONE) {
						uint8_t r = dst_gpr(&ld, 0, X64_SCR0);
						x64_em_load_sym(C, szof(vs), r, C->static_sym[si], 0);
						store_gpr(g, &ld, 0, r);
					}
				} else {
					struct val v = val_of(g, &nx->a[1], vt);
					uint8_t r = load_gpr(g, &v, 0, X64_SCR0);
					x64_em_store_sym(C, szof(vs), C->static_sym[si], 0, r);
				}
				g->skip_next = 1;
				break;
			}
		}
		x64_em_lea_sym(C, rd, C->static_sym[si], 0);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_FNADDR: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE || !in->callee)
			break;
		uint32_t sym = C->fn_sym[in->callee->mark];
		if (C->wthunk_sym && C->wthunk_sym[in->callee->mark] != UINT32_MAX)
			sym = C->wthunk_sym[in->callee->mark];   /* what Windows calls (docs/windows.md §2.2) */
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
		if (in->callee->flags & IRF_EXTERN)
			x64_em_load_sym(C, X64_SZ64, rd, sym, 0);
		else
			x64_em_lea_sym(C, rd, sym, 0);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_FIELD:
	case IR_PAYLOAD: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct type *pt = pointee(g, &in->a[0]);
		uint32_t off = pt ? ir_field_offset(pt, in) : 0;
		struct val p = val_of(g, &in->a[0], t_uint_bits(64));
		const struct ir_insn *acc = fold_access_of(g, bl, i, in);
		if (acc && off <= INT32_MAX) {
			g->skip_next = 1 + emit_folded_access(g, acc, addr_mem(g, &p, X64_SCR0, off),
							      i + 2u < bl->n ? &bl->ins[i + 2u] : NULL);
			break;
		}
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
		if (p.kind == V_FRAME) {
			x64_em_lea(C, rd, SP(p.off + off));
			store_gpr(g, &d, 0, rd);
			break;
		}
		uint8_t rp = load_gpr(g, &p, 0, X64_SCR0);
		x64_em_add_imm(C, rd, rp, off);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_ELEM:
	case IR_MKSLICE: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct type *prt = otype(g, &in->a[0], NULL);
		struct type *at = pointee(g, &in->a[0]);
		uint32_t es = 1u, pre = 0u, off = 0u;
		if (at && at->kind == TY_ARRAY && at->a) {
			type_layout(at->a);
			es = x64_align_up(at->a->size, at->a->align ? at->a->align : 1u);
			if (at->sub == ARR_CAP)
				off = cap_prefix(at, &pre);
		}
		struct val p = val_of(g, &in->a[0], prt ? prt : t_uint_bits(64));
		uint8_t rp = p.kind == V_FRAME ? X64_RSP : load_gpr(g, &p, 0, X64_SCR0);
		int32_t pdisp = p.kind == V_FRAME ? (int32_t)p.off : 0;   /* rsp + pdisp */
		/* the index's constant, from the add left out before it */
		if (g->alias_in == in && in->a[1].kind == IRO_REG && in->a[1].reg == g->alias_from)
			pdisp += (int32_t)(g->alias_disp * (int64_t)es);
		const struct ir_insn *acc = in->op == IR_ELEM ? fold_access_of(g, bl, i, in) : NULL;
		int skip = 1;
		/* elem, then a field of it, then the access: one address */
		if (!acc && in->op == IR_ELEM && i + 2u < bl->n && in->dst < g->f->nregs &&
		    g->uses[in->dst] == 1) {
			const struct ir_insn *fx = &bl->ins[i + 1u];
			struct type *ft = fx->op == IR_FIELD ? pointee(g, &fx->a[0]) : NULL;
			if (ft && fx->a[0].kind == IRO_REG && fx->a[0].reg == in->dst &&
			    (acc = fold_access_of(g, bl, i + 1u, fx)) != NULL) {
				off += ir_field_offset(ft, fx);
				skip = 2;
			}
		}
		if (acc && in->a[1].kind == IRO_IMM) {
			int64_t delta = (int64_t)off + in->a[1].imm * (int64_t)es + pdisp;
			if (delta >= INT32_MIN && delta <= INT32_MAX) {
				g->skip_next = skip + emit_folded_access(g, acc, AT(rp, (int32_t)delta),
									 i + (uint32_t)skip + 1u < bl->n
									 ? &bl->ins[i + (uint32_t)skip + 1u] : NULL);
				break;
			}
		} else if (acc && (es == 1 || es == 2 || es == 4 || es == 8 || lea_split(es, NULL))) {
			struct val ix = val_of(g, &in->a[1], otype(g, &in->a[1], t_uint_bits(64)));
			uint8_t ri = load_gpr(g, &ix, 0, X64_SCR4), sc = (uint8_t)es, k;
			if (lea_split(es, &k)) {   /* i * k in rdx, then the scale */
				x64_em_lea(C, X64_SCR2, x64_mem_sib(ri, ri, (uint8_t)(k - 1u), 0));
				ri = X64_SCR2;
				sc = (uint8_t)(es / k);
			}
			g->skip_next = skip + emit_folded_access(g, acc,
								 x64_mem_sib(rp, ri, sc, (int32_t)off + pdisp),
								 i + (uint32_t)skip + 1u < bl->n
								 ? &bl->ins[i + (uint32_t)skip + 1u] : NULL);
			break;
		}
		if (skip == 2) {   /* not foldable after all: as it was */
			off -= ir_field_offset(pointee(g, &bl->ins[i + 1u].a[0]), &bl->ins[i + 1u]);
		}
		uint8_t ra = in->op == IR_ELEM ? dst_gpr(&d, 0, X64_SCR0) : X64_SCR3;
		if (in->a[1].kind == IRO_IMM) {
			x64_em_add_imm(C, ra, rp, (int64_t)off + in->a[1].imm * (int64_t)es + pdisp);
		} else {
			struct val ix = val_of(g, &in->a[1], otype(g, &in->a[1], t_uint_bits(64)));
			uint8_t ri = load_gpr(g, &ix, 0, X64_SCR4);
			uint8_t k;
			if (es == 1 || es == 2 || es == 4 || es == 8) {
				x64_em_lea(C, ra, x64_mem_sib(rp, ri, (uint8_t)es, (int32_t)off + pdisp));
			} else if (lea_split(es, &k)) {   /* two leas, no multiply (§5) */
				x64_em_lea(C, X64_SCR2, x64_mem_sib(ri, ri, (uint8_t)(k - 1u), 0));
				x64_em_lea(C, ra, x64_mem_sib(rp, X64_SCR2, (uint8_t)(es / k), (int32_t)off + pdisp));
			} else {
				struct x64_mi *m = x64_emit(C, XM_IMUL_RRI);
				m->sz = X64_SZ64;
				m->rd = X64_SCR2;
				m->rs = ri;
				m->imm = es;
				x64_em_lea(C, ra, x64_mem_sib(rp, X64_SCR2, 1, (int32_t)off + pdisp));
			}
		}
		if (in->op == IR_ELEM) {
			store_gpr(g, &d, 0, ra);
			break;
		}
		/* mkslice: the pointer in r11, the length hi - lo in rdx */
		struct val lo = val_of(g, &in->a[1], t_uint_bits(64));
		struct val hi = val_of(g, &in->a[2], t_uint_bits(64));
		uint8_t rhi = load_gpr(g, &hi, 0, X64_SCR0);
		x64_em_mov_rr(C, X64_SZ64, X64_RDX, rhi);
		if (lo.kind == V_IMM && (int64_t)lo.imm >= INT32_MIN && (int64_t)lo.imm <= INT32_MAX) {
			if (lo.imm)
				x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RDX, (int64_t)lo.imm);
		} else {
			uint8_t rlo = load_gpr(g, &lo, 0, X64_SCR1);
			x64_em_alu_rr(C, X64_ALU_SUB, X64_SZ64, X64_RDX, rlo);
		}
		store_gpr(g, &d, 0, X64_SCR3);
		store_gpr(g, &d, 1, X64_RDX);
		break;
	}

	case IR_LOAD: {
		const struct ir_insn *op = i + 1u < bl->n ? &bl->ins[i + 1u] : NULL;
		struct val av = val_of(g, &in->a[0], t_uint_bits(64));
		if (op && in->dst != IR_NONE && in->dst < g->f->nregs && g->uses[in->dst] == 1 &&
		    (op->op == IR_ADD || op->op == IR_SUB || op->op == IR_AND || op->op == IR_OR ||
		     op->op == IR_XOR) &&
		    load_into_alu(g, in, op, access_mem(g, b, i, &av, X64_SCR3))) {
			g->skip_next = 1;
			break;
		}
		gen_load(g, in, b, i);
		break;
	}

	case IR_STORE:
		if (g->ra.croot && g->ra.croot[g->ra.pos[b] + i] != UINT32_MAX &&
		    g->ra.comb[g->ra.croot[g->ra.pos[b] + i]].val != IR_NONE) {
			/* the last of combined byte stores: the value stored whole */
			const struct x64_comb *cb = &g->ra.comb[g->ra.croot[g->ra.pos[b] + i]];
			struct val vv = val_reg(g, cb->val);
			uint8_t rv = load_gpr(g, &vv, 0, X64_SCR0);
			if (cb->bswap) {
				x64_em_mov_rr(C, X64_SZ64, X64_SCR0, rv);
				struct x64_mi *mi = x64_emit(C, XM_BSWAP);
				mi->sz = cb->width == 8 ? X64_SZ64 : X64_SZ32;
				mi->rd = X64_SCR0;
				rv = X64_SCR0;
			}
			struct val bv = val_reg(g, cb->base);
			struct x64_mem m;
			struct val iv0 = cb->idx != IR_NONE ? val_reg(g, cb->idx) : val_none();
			if (cb->idx == IR_NONE) {
				m = addr_mem(g, &bv, X64_SCR3, cb->disp);
			} else if (iv0.kind == V_REG && (bv.kind == V_FRAME || bv.kind == V_REG)) {
				m = bv.kind == V_FRAME ? x64_mem_sib(X64_RSP, iv0.r[0], 1, (int32_t)(cb->disp + (int64_t)bv.off))
					: x64_mem_sib(bv.r[0], iv0.r[0], 1, cb->disp);
			} else {
				/* base + index in r11 (an index in a slot added from it) */
				struct val iv = val_reg(g, cb->idx);
				int64_t disp = cb->disp;
				if (bv.kind == V_FRAME) {
					disp += bv.off;
					x64_em_lea(C, X64_SCR3, SP(0));
				} else {
					mov_if(C, X64_SZ64, X64_SCR3, load_gpr(g, &bv, 0, X64_SCR3));
				}
				if (iv.kind == V_REG) {
					x64_em_alu_rr(C, X64_ALU_ADD, X64_SZ64, X64_SCR3, iv.r[0]);
				} else if (iv.kind == V_STACK) {
					struct x64_mi *mi = x64_emit(C, XM_ALU_RM);
					mi->aux = X64_ALU_ADD;
					mi->sz = X64_SZ64;
					mi->rd = X64_SCR3;
					mi->mem = SP(iv.off);
				} else {
					x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_SCR3, (int64_t)iv.imm);
				}
				m = AT(X64_SCR3, (int32_t)disp);
			}
			x64_em_store(C, cb->width, m, rv);
			break;
		}
		gen_store(g, in, b, i);
		break;

	case IR_MEMCPY: {
		struct type *t = in->ty;
		if (!t || type_layout(t) != 0 || !t->size)
			break;
		struct val dv = val_of(g, &in->a[0], t_uint_bits(64));
		struct val sv = val_of(g, &in->a[1], t_uint_bits(64));
		if (C->check_roots && in->a[0].kind == IRO_REG)
			emit_root_class(g, &dv, t->size);
		/* at most 128 bytes between a slot or a register's address and
		 * another: from and to them in place, no rcx or rdx (§5) */
		if (t->size <= 128u && (dv.kind == V_FRAME || dv.kind == V_REG) &&
		    (sv.kind == V_FRAME || sv.kind == V_REG)) {
			uint8_t db = dv.kind == V_FRAME ? X64_RSP : dv.r[0], sb = sv.kind == V_FRAME ? X64_RSP : sv.r[0];
			int32_t dd = dv.kind == V_FRAME ? (int32_t)dv.off : 0, sd = sv.kind == V_FRAME ? (int32_t)sv.off : 0;
			uint32_t o = 0, n = t->size;
			for (; o + 16u <= n; o += 16u) {
				x64_xmov_rm(C, 2, X64_FSCR1, AT(sb, sd + (int32_t)o));
				x64_xmov_mr(C, 2, AT(db, dd + (int32_t)o), X64_FSCR1);
			}
			while (o < n) {
				uint32_t rem = n - o, step = rem >= 8 ? 8u : rem >= 4 ? 4u : rem >= 2 ? 2u : 1u;
				x64_em_load(C, step, 0, X64_SCR3, AT(sb, sd + (int32_t)o));
				x64_em_store(C, step, AT(db, dd + (int32_t)o), X64_SCR3);
				o += step;
			}
			break;
		}
		emit_rcx_rdx(g, &dv, &sv);
		emit_copy(g, t->size, 0);
		break;
	}

	case IR_FILL: {
		struct type *at = in->ty;
		if (!at || at->kind != TY_ARRAY || !at->a || type_layout(at->a) != 0)
			break;
		struct type *et = at->a;
		uint32_t es = x64_align_up(et->size, et->align ? et->align : 1u), cnt = at->len;
		if (!cnt || !es)
			break;
		struct val dv = val_of(g, &in->a[0], t_uint_bits(64));
		if (C->check_roots && in->a[0].kind == IRO_REG)
			emit_root_class(g, &dv, es * cnt);
		if (ir_is_scalar(et) && (es == 1 || es == 2 || es == 4 || es == 8)) {
			struct val vv = val_of(g, &in->a[1], et);
			int fl = vv.cls == X64C_F32 || vv.cls == X64C_F64;
			int zero = !fl && vv.kind == V_IMM && vv.imm == 0;
			uint8_t rv;
			if (zero) {
				x64_em_mov_ri(C, X64_SZ32, X64_SCR3, 0);
			} else if (fl) {
				uint8_t rf = load_fp(g, &vv, X64_FSCR0);
				x64_em_movd_rx(C, es == 8 ? X64_SZ64 : X64_SZ32, X64_SCR3, rf);
			} else {
				rv = load_gpr(g, &vv, 0, X64_SCR3);
				x64_em_mov_rr(C, X64_SZ64, X64_SCR3, rv);
			}
			uint32_t total = es * cnt;
			/* a slot filled whole by at most 64 bytes: [rsp + disp], no base */
			int frame = dv.kind == V_FRAME && total <= 64u;
			if (!frame) {
				uint8_t rd = load_gpr(g, &dv, 0, X64_RCX);
				x64_em_mov_rr(C, X64_SZ64, X64_RCX, rd);
			}
			if (zero) {
				es = 8;   /* zeros are zeros at any width */
			} else if (total >= 16u && es < 8) {
				/* the element repeated to 8 bytes, then 8 at a time */
				uint64_t rep = es == 1 ? UINT64_C(0x0101010101010101) : es == 2 ? UINT64_C(0x0001000100010001)
					: UINT64_C(0x0000000100000001);
				uint32_t mask = es == 4 ? 0xFFFFFFFFu : es == 2 ? 0xFFFFu : 0xFFu;
				if (es < 4)
					x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_SCR3, mask);
				else
					x64_em_mov_rr(C, X64_SZ32, X64_SCR3, X64_SCR3);
				x64_em_mov_ri(C, X64_SZ64, X64_RDX, (int64_t)rep);
				imul_rr(g, X64_SZ64, X64_SCR3, X64_RDX);
				es = 8;
			}
			if (total <= 64u && es == 8) {
				/* 8 bytes at a time, the rest in 4, 2 and 1 of the repeated pattern */
				uint32_t o = 0;
				for (; o + 8u <= total; o += 8u)
					x64_em_store(C, 8, frame ? SP(dv.off + o) : AT(X64_RCX, (int32_t)o), X64_SCR3);
				for (uint32_t w = 4; w; w >>= 1)
					for (; o + w <= total; o += w)
						x64_em_store(C, w, frame ? SP(dv.off + o) : AT(X64_RCX, (int32_t)o), X64_SCR3);
			} else if (total <= 64u && frame) {
				for (uint32_t o = 0; o < total; o += es)
					x64_em_store(C, es, SP(dv.off + o), X64_SCR3);
			} else if (total <= 64u) {
				for (uint32_t o = 0; o < total; o += es)
					x64_em_store(C, es, AT(X64_RCX, (int32_t)o), X64_SCR3);
			} else {
				uint32_t loop = x64_new_label(C);
				x64_em_mov_ri(C, X64_SZ32, X64_RAX, total / es);
				x64_place_label(C, loop);
				x64_em_store(C, es, AT(X64_RCX, 0), X64_SCR3);
				x64_em_add_imm(C, X64_RCX, X64_RCX, es);
				x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ32, X64_RAX, 1);
				x64_em_jcc(C, X64_CC_NE, loop);
				for (uint32_t o = 0; o < total % es; o++) {   /* the tail, a byte at a time */
					x64_em_store(C, 1, AT(X64_RCX, (int32_t)o), X64_SCR3);
					x64_em_shift_ri(C, X64_SH_SHR, X64_SZ64, X64_SCR3, 8);
				}
			}
		} else if (x64_reg_class(et) == X64C_PAIR) {
			/* a fat reference (&[T], Str) in two registers: both words
			 * stored cnt times; its value is no address to copy from */
			struct val ev = val_of(g, &in->a[1], et);
			struct pm m[3];
			int nm = pm_add(m, 0, &dv, X64_RCX, 0);
			nm = pm_add(m, nm, &ev, X64_RAX, X64_RDX);
			pmove(g, m, nm);
			if (cnt <= 8u) {
				for (uint32_t o = 0; o < es * cnt; o += es) {
					x64_em_store(C, 8, AT(X64_RCX, (int32_t)o), X64_RAX);
					x64_em_store(C, 8, AT(X64_RCX, (int32_t)o + 8), X64_RDX);
				}
			} else {
				uint32_t loop = x64_new_label(C);
				x64_em_mov_ri(C, X64_SZ32, X64_SCR3, cnt);
				x64_place_label(C, loop);
				x64_em_store(C, 8, AT(X64_RCX, 0), X64_RAX);
				x64_em_store(C, 8, AT(X64_RCX, 8), X64_RDX);
				x64_em_add_imm(C, X64_RCX, X64_RCX, es);
				x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ32, X64_SCR3, 1);
				x64_em_jcc(C, X64_CC_NE, loop);
			}
		} else if (x64_reg_class(et) == X64C_V128 || x64_reg_class(et) == X64C_V256) {
			/* a native vector (docs/simd.md §7) in an XMM (YMM) register:
			 * stored cnt times; its value is no address to copy from */
			int k = x64_xkind(et);
			uint8_t rv = x64_v_src(g, in->a[1], X64_FSCR0);
			uint8_t rd = load_gpr(g, &dv, 0, X64_RCX);
			x64_em_mov_rr(C, X64_SZ64, X64_RCX, rd);
			if (cnt <= 8u) {
				for (uint32_t o = 0; o < es * cnt; o += es)
					x64_xmov_mr(C, k, x64_mem_disp(X64_RCX, (int32_t)o), rv);
			} else {
				uint32_t loop = x64_new_label(C);
				x64_em_mov_ri(C, X64_SZ32, X64_RAX, cnt);
				x64_place_label(C, loop);
				x64_xmov_mr(C, k, x64_mem_disp(X64_RCX, 0), rv);
				x64_em_add_imm(C, X64_RCX, X64_RCX, es);
				x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ32, X64_RAX, 1);
				x64_em_jcc(C, X64_CC_NE, loop);
			}
		} else {
			/* aggregate elements: each a copy of [a1] */
			struct val ev = val_of(g, &in->a[1], t_uint_bits(64));
			uint32_t loop = x64_new_label(C);
			struct pm m[2];
			int nm = pm_add(m, 0, &dv, X64_RCX, 0);
			nm = pm_add(m, nm, &ev, X64_SCR4, 0);
			pmove(g, m, nm);
			x64_em_push(C, X64_RBX);   /* the count; rsp moves, nothing below reads it */
			x64_em_mov_ri(C, X64_SZ32, X64_RBX, cnt);
			x64_place_label(C, loop);
			x64_em_mov_rr(C, X64_SZ64, X64_RDX, X64_SCR4);
			emit_copy(g, es, 1);
			x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ32, X64_RBX, 1);
			x64_em_jcc(C, X64_CC_NE, loop);
			x64_em_pop(C, X64_RBX);
		}
		break;
	}

	case IR_LEN: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct type *rt = in->a[0].kind == IRO_REG ? rty(g, in->a[0].reg) : NULL;
		/* a slice's length read once, by the compare, check, add or sub
		 * right after it: that reads the slice's second word itself */
		const struct ir_insn *ux = i + 1u < bl->n ? &bl->ins[i + 1u] : NULL;
		if (x64_is_fat(rt) && ux && g->uses[in->dst] == 1 && in->a[0].reg < g->f->nregs &&
		    (ux->op == IR_CHECK_LT || ux->op == IR_CHECK_LE || ux->op == IR_LT || ux->op == IR_LE ||
		     ux->op == IR_GT || ux->op == IR_GE || ux->op == IR_EQ || ux->op == IR_NE ||
		     ux->op == IR_ADD || ux->op == IR_SUB) &&
		    ux->n == 2 && ((ux->a[0].kind == IRO_REG && ux->a[0].reg == in->dst) ||
				   (ux->a[1].kind == IRO_REG && ux->a[1].reg == in->dst)) &&
		    ux->dst != in->a[0].reg && (g->ra.loc[in->a[0].reg].kind == X64L_REG ||
						g->ra.loc[in->a[0].reg].kind == X64L_STACK)) {
			g->alias_from = in->dst;
			g->alias_to = in->a[0].reg;
			g->alias_in = ux;
			g->alias_word = 1;
			g->alias_disp = 0;
			break;
		}
		if (x64_is_fat(rt)) {
			struct val p = val_of(g, &in->a[0], rt);
			uint8_t rl = load_gpr(g, &p, 1, dst_gpr(&d, 0, X64_SCR0));
			store_gpr(g, &d, 0, rl);
			break;
		}
		struct type *arr = pointee(g, &in->a[0]);
		uint8_t rd = dst_gpr(&d, 0, X64_SCR0);
		if (arr && arr->kind == TY_ARRAY && arr->sub == ARR_CAP) {
			uint32_t pre;
			cap_prefix(arr, &pre);
			struct val p = val_of(g, &in->a[0], t_uint_bits(64));
			x64_em_load(C, pre, 0, rd, addr_mem(g, &p, X64_SCR3, 0));
		} else {
			x64_em_mov_ri(C, X64_SZ64, rd, arr && arr->kind == TY_ARRAY ? arr->len : 0);
		}
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_SET_LEN: {
		struct type *arr = pointee(g, &in->a[0]);
		if (!arr || arr->kind != TY_ARRAY || arr->sub != ARR_CAP)
			break;
		uint32_t pre;
		cap_prefix(arr, &pre);
		struct val p = val_of(g, &in->a[0], t_uint_bits(64));
		struct val v = val_of(g, &in->a[1], t_uint_bits(64));
		if (C->check_roots && in->a[0].kind == IRO_REG)
			emit_root_class(g, &p, pre);
		uint8_t rb = load_gpr(g, &p, 0, X64_SCR1), rv = load_gpr(g, &v, 0, X64_SCR0);
		x64_em_store(C, pre, AT(rb, 0), rv);
		break;
	}

	case IR_GET_TAG: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct type *t = pointee(g, &in->a[0]);
		if (!t)
			break;
		struct val p = val_of(g, &in->a[0], t_uint_bits(64));
		uint8_t rb = load_gpr(g, &p, 0, X64_SCR1), rd = dst_gpr(&d, 0, X64_SCR2);
		if (ir_is_niche(t)) {
			uint32_t sz = x64_scalar_size(t->a);
			x64_em_load(C, sz >= 8 ? 8u : sz, 0, X64_SCR0, AT(rb, 0));
			x64_em_test_rr(C, sz >= 8 ? X64_SZ64 : X64_SZ32, X64_SCR0, X64_SCR0);
			x64_em_setcc(C, X64_CC_NE, rd);
		} else {
			uint32_t ts = ir_tag_size(t);
			x64_em_load(C, ts >= 4 ? 4u : ts, 0, rd, AT(rb, 0));
		}
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_SET_TAG: {
		struct type *t = pointee(g, &in->a[0]);
		if (!t)
			break;
		struct val p = val_of(g, &in->a[0], t_uint_bits(64));
		if (C->check_roots && in->a[0].kind == IRO_REG)
			emit_root_class(g, &p, 1);
		uint8_t rb = load_gpr(g, &p, 0, X64_SCR1);
		struct x64_mi *m;
		if (ir_is_niche(t)) {
			if (in->k == 0) {
				uint32_t sz = x64_scalar_size(t->a);
				m = x64_emit(C, XM_MOV_MI);
				m->sz = sz >= 8 ? X64_SZ64 : sz == 4 ? X64_SZ32 : sz == 2 ? X64_SZ16 : X64_SZ8;
				m->mem = AT(rb, 0);
				m->imm = 0;
			}
			break;
		}
		uint32_t ts = ir_tag_size(t);
		m = x64_emit(C, XM_MOV_MI);
		m->sz = ts >= 4 ? X64_SZ32 : ts == 2 ? X64_SZ16 : X64_SZ8;
		m->mem = AT(rb, 0);
		m->imm = (int32_t)in->k;
		break;
	}

	case IR_FIELD_RMW: {
		/* a constant: and and or with immediates to memory (docs/x64.md §5) */
		struct val av = val_of(g, &in->a[0], t_uint_bits(64));
		uint8_t rb = load_gpr(g, &av, 0, X64_SCR1);
		uint32_t fmask = in->j > 0 && in->j < 32u ? ((1u << in->j) - 1u) << in->k : ~in->keep;
		if (in->a[1].kind == IRO_IMM) {
			uint32_t bits = ((uint32_t)in->a[1].imm << in->k) & fmask;
			if ((bits | in->keep) != 0xFFFFFFFFu)
				x64_em_alu_mi(C, X64_ALU_AND, X64_SZ32, AT(rb, 0), (int32_t)in->keep);
			if (bits)
				x64_em_alu_mi(C, X64_ALU_OR, X64_SZ32, AT(rb, 0), (int32_t)bits);
			break;
		}
		struct val vv = val_of(g, &in->a[1], t_uint_bits(32));
		uint8_t rv = load_gpr(g, &vv, 0, X64_SCR2);
		x64_em_mov_rr(C, X64_SZ32, X64_SCR3, rv);
		if (in->k)
			x64_em_shift_ri(C, X64_SH_SHL, X64_SZ32, X64_SCR3, (uint8_t)in->k);
		x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_SCR3, (int32_t)fmask);
		x64_em_mov_rm(C, X64_SZ32, X64_SCR0, AT(rb, 0));
		x64_em_alu_ri(C, X64_ALU_AND, X64_SZ32, X64_SCR0, (int32_t)in->keep);
		x64_em_alu_rr(C, X64_ALU_OR, X64_SZ32, X64_SCR0, X64_SCR3);
		x64_em_mov_mr(C, X64_SZ32, AT(rb, 0), X64_SCR0);
		break;
	}

	case IR_CALL:
		gen_call(g, in);
		break;

	case IR_INTRINSIC:
		gen_intrinsic(g, in);
		break;

	case IR_CHECK_ADD:
	case IR_CHECK_SUB:
	case IR_CHECK_MUL:
	case IR_CHECK_DIV:
	case IR_CHECK_NEG:
	case IR_CHECK_SHIFT:
	case IR_CHECK_LT:
	case IR_CHECK_LE:
		if (fuse_check(g, bl, i, in))
			break;
		gen_check(g, in);
		break;

	case IR_ISR_ENTER:
		break;

	case IR_BR: {
		uint32_t l = x64_succ_label(g, b, in->succ[0]);
		if (in->succ[0] != next_blk || l != g->blk_lbl[in->succ[0]])
			x64_em_jmp(C, l);
		break;
	}

	case IR_CBR: {
		if (in->a[0].kind == IRO_IMM) {
			uint32_t target = in->succ[in->a[0].imm ? 0 : 1];
			uint32_t l = x64_succ_label(g, b, target);
			if (target != next_blk || l != g->blk_lbl[target])
				x64_em_jmp(C, l);
			break;
		}
		struct val c = val_of(g, &in->a[0], t_uint_bits(8));
		uint8_t rc = load_gpr(g, &c, 0, X64_SCR0);
		x64_em_test_rr(C, X64_SZ32, rc, rc);
		emit_cbranch(g, b, X64_CC_NE, in->succ[0], in->succ[1]);
		break;
	}

	case IR_RET: {
		const struct x64_abi *fa = g->abi;
		if (in->n > 0 && fa->ret_cls != X64C_NONE && !fa->ret_agg) {
			struct val v = val_of(g, &in->a[0], g->f->ret);
			if (is_vfp(fa->ret_cls)) {
				if (v.kind == V_IMM)
					v.cls = fa->ret_cls;
				uint8_t rf = load_fp(g, &v, X64_XMM0);
				x64_xmov_rr(C, xk_of(fa->ret_cls), X64_XMM0, rf);
			} else if (fa->ret_cls == X64C_PAIR) {
				struct pm rm[2];
				int nm = pm_add(rm, 0, &v, X64_RAX, X64_RDX);
				pmove(g, rm, nm);
			} else {
				uint8_t r0 = load_gpr(g, &v, 0, X64_RAX);
				if (r0 != X64_RAX)
					x64_em_mov_rr(C, X64_SZ64, X64_RAX, r0);
			}
		} else if (fa->ret_agg && g->res_slot != UINT32_MAX) {
			x64_em_mov_rm(C, X64_SZ64, X64_RAX, SP(g->res_slot));
			if (fa->ret_size > 8u)
				x64_em_mov_rm(C, X64_SZ64, X64_RDX, SP(g->res_slot + 8u));
		}
		if (next_blk != UINT32_MAX || i + 1u < bl->n || g->nstubs || g->ra.npads)
			x64_em_jmp(C, g->epi_lbl);
		break;
	}

	case IR_ISR_EXIT:
		if (next_blk != UINT32_MAX || i + 1u < bl->n || g->nstubs || g->ra.npads)
			x64_em_jmp(C, g->epi_lbl);
		break;

	case IR_TRAP: {
		const struct ir_insn *pv = i ? &bl->ins[i - 1u] : NULL;
		if (in->aux == IRT_UNREACHABLE && pv && pv->op == IR_CALL && pv->callee &&
		    pv->callee->ret && pv->callee->ret->kind == TY_NEVER)
			break;
		emit_trap(g, in->aux);
		break;
	}

	default: {
		char buf[128];
		snprintf(buf, sizeof buf, "the IR instruction '%s'", ir_op_name(in->op));
		unsupported(g, buf);
		break;
	}
	}
	if (g->fwd_in == in && !g->skip_next)
		g->skip_next = 1;   /* the copy, done */
	g->fwd_in = NULL;
}

/* ---- What each instruction's code may overwrite (docs/x64.md §4) -------------- */

/* The registers of rcx, rdx and r10 that the code selected for the IR
 * instruction at i may write or read as a fixed operand, the code of the
 * instructions it fuses with included: the allocator gives one of them only
 * to a value whose interval holds no such position. What is listed as 0
 * here uses rax and r11 alone besides its operands' and result's registers;
 * everything not listed is taken to use all three. */
uint32_t x64_insn_scratch(const struct x64_ctx *C, const struct ir_func *f, const struct ir_block *bl,
			  uint32_t i)
{
	const uint32_t all = (1u << X64_RCX) | (1u << X64_RDX) | (1u << X64_R10);
	const struct ir_insn *in = &bl->ins[i];
	struct type *dt = in->dst != IR_NONE && in->dst < f->nregs ? f->regs[in->dst].ty : NULL;
	struct type *t0 = in->n > 0 && in->a[0].kind == IRO_REG && in->a[0].reg < f->nregs
		? f->regs[in->a[0].reg].ty : NULL;
	struct type *pt = t0 && (t0->kind == TY_REF || t0->kind == TY_PTR) ? t0->a : NULL;
	const struct ir_insn *nx = i + 1u < bl->n ? &bl->ins[i + 1u] : NULL;
	switch (in->op) {
	case IR_COPY:
	case IR_ADDR:
	case IR_FNADDR:
	case IR_GLOBAL:
	case IR_NEG:
	case IR_NOT:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_EQ:
	case IR_NE:
	case IR_LT:
	case IR_LE:
	case IR_GT:
	case IR_GE:
	case IR_LEN:
	case IR_BR:
	case IR_CBR:
	case IR_TRAP:   /* the trap's call does not return */
	case IR_CHECK_LT:
	case IR_CHECK_LE:
	case IR_CHECK_SHIFT:
	case IR_CHECK_NEG:
		return 0;
	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
		return 0;
	case IR_DIV:
	case IR_REM:
		return dt && x64_is_float(dt) ? 0 : all;
	case IR_SHL:
	case IR_SHR:
		return in->a[1].kind == IRO_IMM ? 0 : 1u << X64_RCX;
	case IR_CAST: {
		int ff = t0 && x64_is_float(t0), tf = dt && x64_is_float(dt);
		if (ff && !tf)
			return all;   /* emit_f2i */
		if (!ff && tf)
			return 1u << X64_R10;   /* an unsigned 64-bit value halved through r10 */
		return 0;
	}
	case IR_CHECK_ADD:
	case IR_CHECK_SUB:
	case IR_CHECK_MUL:
		return check_fuses(f, bl, i) ? 0 : all;
	case IR_LOAD:
		return dt && x64_reg_class(dt) == X64C_PAIR ? 1u << X64_RDX : 0;
	case IR_STORE:
		return C->check_roots && in->space != IRS_IO && in->a[0].kind == IRO_REG ? all : 0;
	case IR_FIELD:
	case IR_PAYLOAD:
		if (pt && in->op == IR_FIELD && ir_field_offset(pt, in) > INT32_MAX)
			return all;
		/* a folded load of a pair goes through r10 */
		return nx && nx->op == IR_LOAD ? 1u << X64_R10 : 0;
	case IR_INTRINSIC:
		/* std.simd's selection (src/x64_simd.c) reads a spilled base or
		 * index through rax and r11, none of the three */
		return in->aux == IRI_SIMD ? 0u : all;
	case IR_ELEM: {
		uint32_t m = 1u << X64_R10;   /* the index, a large displacement */
		uint32_t es = 1u;
		if (pt && pt->kind == TY_ARRAY && pt->a) {
			type_layout(pt->a);
			es = x64_align_up(pt->a->size, pt->a->align ? pt->a->align : 1u);
		}
		if (in->a[1].kind != IRO_IMM && es != 1u && es != 2u && es != 4u && es != 8u)
			m |= 1u << X64_RDX;   /* imul rdx */
		return m;
	}
	default:
		return all;
	}
}

/* The constant offset a field, payload or element with an immediate index
 * adds to its address (in), as the selection computes it: 1 with *off, 0
 * when it is not constant */
int x64_addr_const(const struct ir_func *f, const struct ir_insn *in, int64_t *off)
{
	const struct type *t0 = in->a[0].kind == IRO_REG && in->a[0].reg < f->nregs ? f->regs[in->a[0].reg].ty
		: NULL;
	struct type *pt = t0 && (t0->kind == TY_REF || t0->kind == TY_PTR) ? t0->a : NULL;
	if (!pt || in->dst == IR_NONE || in->dst >= f->nregs || x64_reg_class(f->regs[in->dst].ty) != X64C_GPR)
		return 0;
	if (in->op == IR_FIELD || in->op == IR_PAYLOAD) {
		*off = ir_field_offset(pt, in);
		return 1;
	}
	if (in->op != IR_ELEM || in->a[1].kind != IRO_IMM || pt->kind != TY_ARRAY || !pt->a)
		return 0;
	uint32_t pre = 0, base = 0;
	type_layout(pt->a);
	uint32_t es = x64_align_up(pt->a->size, pt->a->align ? pt->a->align : 1u);
	if (pt->sub == ARR_CAP)
		base = cap_prefix(pt, &pre);
	if (in->a[1].imm < 0 || in->a[1].imm > INT32_MAX / (int64_t)(es ? es : 1u))
		return 0;
	*off = (int64_t)base + in->a[1].imm * (int64_t)es;
	return 1;
}
