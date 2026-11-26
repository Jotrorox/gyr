/* Instruction selection for the AArch64 backend.
 *
 * Covers the full Mote IR opcode set, AAPCS64 / AAPCS64 Darwin calling
 * convention, scalar integer (8/16/32/64-bit) & IEEE-754 floating-point
 * (f32/f64), fat slices & Str (16-byte register pairs), bitfields, atomics
 * (ldaxr/stlxr + dmb ish), Linux svc #0 syscalls, macOS libSystem imports,
 * cntvct_el0 cycle counter, and --check-roots store instrumentation. */

#include "a64_impl.h"
#include "diag.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define EMIT(g, w) a64_emit((g)->C, (g)->fn, (w))

static struct type *rty(const struct a64_cg *g, uint32_t r)
{
	return (r < g->f->nregs) ? g->f->regs[r].ty : NULL;
}

static struct type *otype(const struct a64_cg *g, const struct ir_opnd *o, struct type *dflt)
{
	return o->kind == IRO_REG ? rty(g, o->reg) : dflt;
}

static struct type *pointee(const struct a64_cg *g, const struct ir_opnd *o)
{
	if (o->kind != IRO_REG)
		return NULL;
	struct type *t = rty(g, o->reg);
	return (t && (t->kind == TY_REF || t->kind == TY_PTR)) ? t->a : NULL;
}

static int is_niche(const struct type *t)
{
	return t && t->kind == TY_OPTION && t->a && t->a->kind == TY_REF;
}

static uint32_t cap_prefix(const struct type *arr, uint32_t *pre)
{
	*pre = cap_len_size(arr->len);
	return a64_align_up(*pre, arr->a->align ? arr->a->align : 1u);
}

static uint32_t field_off(struct type *t, const struct ir_insn *in)
{
	struct type *ft[256];
	uint32_t offs[256];
	type_layout(t);
	if (in->op == IR_FIELD) {
		uint32_t n = type_fields(t, ft, offs, 256);
		return (in->k < n && offs[in->k] != UINT32_MAX) ? offs[in->k] : 0;
	}
	if (t->kind == TY_OPTION || t->kind == TY_RESULT)
		return is_niche(t) ? 0 : a64_align_up(1u, t->align ? t->align : 1u);
	int64_t tag;
	uint32_t ts, po;
	uint32_t n = type_variant(t, in->k, &tag, &ts, &po, ft, offs, 256);
	return po + (in->j < n ? offs[in->j] : 0);
}

static uint32_t tag_size(struct type *t)
{
	if (t->kind == TY_ENUM) {
		int64_t tag;
		uint32_t ts, po;
		struct type *ft[256];
		uint32_t offs[256];
		type_variant(t, 0, &tag, &ts, &po, ft, offs, 256);
		return ts;
	}
	return 1;
}

static void unsupported(struct a64_cg *g, const char *what)
{
	error_at(g->sp, "%s is not supported by the AArch64 backend", what);
	g->C->errors++;
}

static int log2_exact(uint64_t v)
{
	if (!v || (v & (v - 1u)))
		return -1;
	return __builtin_ctzll(v);
}

/* ---- Value abstraction --------------------------------------------------- */

enum { V_NONE, V_REG, V_STACK, V_IMM };

struct val {
	uint8_t kind;
	uint8_t cls;   /* enum a64_rclass */
	uint8_t r[2];
	uint32_t off;  /* stack offset from SP */
	uint64_t imm;
};

static uint64_t norm_imm(uint64_t v, const struct type *t)
{
	if (!t)
		return v;
	if (t->kind == TY_BOOL)
		return v != 0 ? 1u : 0u;
	if (t->kind == TY_FLOAT)
		return v;
	uint32_t s = a64_scalar_size(t);
	if (s == 0 || s >= 8)
		return v;
	uint64_t mask = (s == 4) ? 0xFFFFFFFFULL : ((UINT64_C(1) << (8u * s)) - 1u);
	v &= mask;
	if (s < 4 && a64_is_signed(t) && ((v >> (8u * s - 1u)) & 1u))
		v = (v | ~mask) & 0xFFFFFFFFULL;
	return v;
}

static struct val val_none(void)
{
	struct val v;
	memset(&v, 0, sizeof v);
	v.kind = V_NONE;
	v.cls = A64C_NONE;
	return v;
}

static struct val val_imm(uint64_t imm, uint8_t cls)
{
	struct val v;
	memset(&v, 0, sizeof v);
	v.kind = V_IMM;
	v.cls = cls;
	v.imm = imm;
	return v;
}

static struct val val_reg(const struct a64_cg *g, uint32_t r)
{
	struct val v;
	memset(&v, 0, sizeof v);
	if (r >= g->f->nregs) {
		v.kind = V_NONE;
		return v;
	}
	const struct a64_loc *l = &g->ra.loc[r];
	v.cls = l->cls;
	if (l->kind == A64L_REG) {
		v.kind = V_REG;
		v.r[0] = l->r[0];
		v.r[1] = l->r[1];
	} else if (l->kind == A64L_STACK) {
		v.kind = V_STACK;
		v.off = g->spill_base + l->off;
	} else {
		v.kind = V_NONE;
	}
	return v;
}

static struct val val_of(const struct a64_cg *g, const struct ir_opnd *o, const struct type *t)
{
	if (o->kind == IRO_REG)
		return val_reg(g, o->reg);
	return val_imm(norm_imm((uint64_t)o->imm, t), (uint8_t)a64_reg_class(t));
}

static struct val dst_val(const struct a64_cg *g, const struct ir_insn *in)
{
	if (in->dst == IR_NONE || in->dst >= g->f->nregs)
		return val_none();
	return val_reg(g, in->dst);
}

/* Load GPR word w (0 or 1) of v into a register (returns v->r[w] if already in reg,
 * else loads into scratch `s` and returns `s`). */
static int load_gpr(struct a64_cg *g, const struct val *v, int w, int s)
{
	switch (v->kind) {
	case V_REG:
		return v->r[w];
	case V_STACK:
		a64_emit_sp_load_gpr(g->C, g->fn, 1, s, v->off + 8u * (uint32_t)w, s);
		return s;
	case V_IMM: {
		uint64_t imm = (w == 0) ? v->imm : 0;
		a64_emit_mov_imm(g->C, g->fn, 1, s, imm);
		return s;
	}
	default:
		a64_emit_mov_imm(g->C, g->fn, 1, s, 0);
		return s;
	}
}

static int dst_gpr(const struct val *d, int w, int s)
{
	return (d->kind == V_REG) ? d->r[w] : s;
}

static void store_gpr(struct a64_cg *g, const struct val *d, int w, int src)
{
	if (d->kind == V_REG) {
		if (d->r[w] != src)
			EMIT(g, a64_mov_reg(1, d->r[w], src));
	} else if (d->kind == V_STACK) {
		int tmp = (src == A64_SCR0) ? A64_SCR1 : A64_SCR0;
		a64_emit_sp_store_gpr(g->C, g->fn, 1, src, d->off + 8u * (uint32_t)w, tmp);
	}
}

/* The FP/SIMD register classes: a scalar float, or a vector in a whole q
 * register (docs/simd.md §6); their load/store size and register move. */
static int is_vfp(uint8_t cls)
{
	return cls == A64C_F32 || cls == A64C_F64 || cls == A64C_V128;
}

static int fsz_of(uint8_t cls)
{
	return cls == A64C_F32 ? A64_FP_S : cls == A64C_V128 ? A64_FP_Q : A64_FP_D;
}

static uint32_t vfmov(int sz, int rd, int rn)
{
	return sz == A64_FP_Q ? a64_vorr(1, rd, rn, rn) : a64_fmov_reg(sz, rd, rn);
}

/* Load scalar FP value into V reg (returns v->r[0] if in reg, else loads into `s`). */
static int load_fp(struct a64_cg *g, const struct val *v, int s)
{
	int sz = fsz_of(v->cls);
	switch (v->kind) {
	case V_REG:
		return v->r[0];
	case V_STACK:
		a64_emit_sp_load_fp(g->C, g->fn, sz, s, v->off, A64_SCR0);
		return s;
	case V_IMM: {
		int sf = (sz == A64_FP_D) ? 1 : 0;
		a64_emit_mov_imm(g->C, g->fn, sf, A64_SCR0, v->imm);
		EMIT(g, a64_fmov_gpr_to_fp(sz, s, A64_SCR0));
		return s;
	}
	default:
		a64_emit_mov_imm(g->C, g->fn, 1, A64_SCR0, 0);
		EMIT(g, a64_fmov_gpr_to_fp(sz, s, A64_SCR0));
		return s;
	}
}

static int dst_fp(const struct val *d, int s)
{
	return (d->kind == V_REG) ? d->r[0] : s;
}

static void store_fp(struct a64_cg *g, const struct val *d, int src)
{
	int sz = fsz_of(d->cls);
	if (d->kind == V_REG) {
		if (d->r[0] != src)
			EMIT(g, vfmov(sz, d->r[0], src));
	} else if (d->kind == V_STACK) {
		a64_emit_sp_store_fp(g->C, g->fn, sz, src, d->off, A64_SCR0);
	}
}

/* Normalize narrow integer (< 4 bytes) in GPR: unsigned zero-extended, signed sign-extended to 32-bit. */
static void norm_gpr(struct a64_cg *g, int rd, int rs, const struct type *t)
{
	if (!t || t->kind == TY_BOOL) {
		if (rd != rs)
			EMIT(g, a64_mov_reg(0, rd, rs));
		return;
	}
	uint32_t sz = a64_scalar_size(t);
	int sgn = a64_is_signed(t);
	if (sz == 1) {
		EMIT(g, sgn ? a64_sxtb(0, rd, rs) : a64_uxtb(rd, rs));
	} else if (sz == 2) {
		EMIT(g, sgn ? a64_sxth(0, rd, rs) : a64_uxth(rd, rs));
	} else if (sz == 4) {
		if (rd != rs)
			EMIT(g, a64_mov_reg(0, rd, rs));
	} else {
		if (rd != rs)
			EMIT(g, a64_mov_reg(1, rd, rs));
	}
}

static void copy_val(struct a64_cg *g, const struct val *d, const struct val *s)
{
	if (d->kind == V_NONE)
		return;
	if (is_vfp(d->cls)) {
		int rf = load_fp(g, s, dst_fp(d, A64_FSCR0));
		store_fp(g, d, rf);
		return;
	}
	if (d->cls == A64C_PAIR) {
		if (d->kind == V_REG && s->kind == V_REG && d->r[0] == s->r[1]) {
			if (d->r[1] == s->r[0]) {
				EMIT(g, a64_mov_reg(1, A64_SCR0, s->r[0]));
				EMIT(g, a64_mov_reg(1, d->r[0], s->r[1]));
				EMIT(g, a64_mov_reg(1, d->r[1], A64_SCR0));
				return;
			}
			EMIT(g, a64_mov_reg(1, d->r[1], s->r[1]));
			EMIT(g, a64_mov_reg(1, d->r[0], s->r[0]));
			return;
		}
		int r0 = load_gpr(g, s, 0, dst_gpr(d, 0, A64_SCR0));
		store_gpr(g, d, 0, r0);
		int r1 = load_gpr(g, s, 1, dst_gpr(d, 1, A64_SCR0));
		store_gpr(g, d, 1, r1);
		return;
	}
	int r0 = load_gpr(g, s, 0, dst_gpr(d, 0, A64_SCR0));
	store_gpr(g, d, 0, r0);
}

/* ---- What a64_simd.c reads and writes values through ---------------------- */

int a64_v_src(struct a64_cg *g, const struct ir_opnd *o, struct type *t, int scratch)
{
	struct val v = val_of(g, o, t);
	return load_fp(g, &v, scratch);
}

int a64_v_dst(struct a64_cg *g, const struct ir_insn *in, int scratch)
{
	struct val d = dst_val(g, in);
	return dst_fp(&d, scratch);
}

void a64_v_put(struct a64_cg *g, const struct ir_insn *in, int reg)
{
	struct val d = dst_val(g, in);
	store_fp(g, &d, reg);
}

int a64_x_src(struct a64_cg *g, const struct ir_opnd *o, struct type *t, int scratch)
{
	struct val v = val_of(g, o, t);
	return load_gpr(g, &v, 0, scratch);
}

int a64_x_dst(struct a64_cg *g, const struct ir_insn *in, int scratch)
{
	struct val d = dst_val(g, in);
	return dst_gpr(&d, 0, scratch);
}

void a64_x_put(struct a64_cg *g, const struct ir_insn *in, int reg)
{
	struct val d = dst_val(g, in);
	store_gpr(g, &d, 0, reg);
}

/* ---- Parallel register moves (cycle-safe) -------------------------------- */

enum { PM_REG, PM_SP, PM_IMM, PM_SPADDR };

struct pm {
	int dst;
	int kind;
	int src;
	uint32_t off;
	uint64_t imm;
	int is_fp; /* 0=GPR, 1=F32, 2=F64, 3=V128 */
	int done;
};

static int pm_sz(int is_fp)
{
	return is_fp == 1 ? A64_FP_S : is_fp == 3 ? A64_FP_Q : A64_FP_D;
}

static int pm_kind(uint8_t cls)
{
	return cls == A64C_F32 ? 1 : cls == A64C_V128 ? 3 : 2;
}

static void run_pmove_class(struct a64_cg *g, struct pm *m, int n, int fp_class)
{
	int left = 0;
	for (int i = 0; i < n; i++) {
		if ((m[i].is_fp != 0) != (fp_class != 0))
			continue;
		m[i].done = (m[i].kind == PM_REG && m[i].dst == m[i].src);
		if (!m[i].done && m[i].kind == PM_REG)
			left++;
	}
	while (left > 0) {
		int progress = 0;
		for (int i = 0; i < n; i++) {
			if ((m[i].is_fp != 0) != (fp_class != 0) || m[i].done || m[i].kind != PM_REG)
				continue;
			int blocked = 0;
			for (int j = 0; j < n && !blocked; j++) {
				if (j != i && (m[j].is_fp != 0) == (fp_class != 0) &&
				    !m[j].done && m[j].kind == PM_REG && m[j].src == m[i].dst)
					blocked = 1;
			}
			if (blocked)
				continue;
			if (fp_class)
				EMIT(g, vfmov(pm_sz(m[i].is_fp), m[i].dst, m[i].src));
			else
				EMIT(g, a64_mov_reg(1, m[i].dst, m[i].src));
			m[i].done = 1;
			left--;
			progress = 1;
		}
		if (progress)
			continue;
		/* Break cycle using scratch register. */
		int k = 0;
		while ((m[k].is_fp != 0) != (fp_class != 0) || m[k].done || m[k].kind != PM_REG)
			k++;
		int s = m[k].src;
		int tmp = fp_class ? A64_FSCR0 : A64_SCR0;
		if (fp_class)
			EMIT(g, vfmov(pm_sz(m[k].is_fp), tmp, s));
		else
			EMIT(g, a64_mov_reg(1, tmp, s));
		for (int j = 0; j < n; j++) {
			if ((m[j].is_fp != 0) == (fp_class != 0) &&
			    !m[j].done && m[j].kind == PM_REG && m[j].src == s)
				m[j].src = tmp;
		}
	}

	/* Now materialize non-register sources (SP loads, immediates, SP addresses). */
	for (int i = 0; i < n; i++) {
		if ((m[i].is_fp != 0) != (fp_class != 0) || m[i].done)
			continue;
		if (fp_class) {
			int sz = pm_sz(m[i].is_fp);
			if (m[i].kind == PM_SP) {
				a64_emit_sp_load_fp(g->C, g->fn, sz, m[i].dst, m[i].off, A64_SCR0);
			} else if (m[i].kind == PM_IMM) {
				a64_emit_mov_imm(g->C, g->fn, sz == A64_FP_D ? 1 : 0, A64_SCR0, m[i].imm);
				EMIT(g, a64_fmov_gpr_to_fp(sz, m[i].dst, A64_SCR0));
			}
		} else {
			if (m[i].kind == PM_SP)
				a64_emit_sp_load_gpr(g->C, g->fn, 1, m[i].dst, m[i].off, A64_SCR0);
			else if (m[i].kind == PM_IMM)
				a64_emit_mov_imm(g->C, g->fn, 1, m[i].dst, m[i].imm);
			else if (m[i].kind == PM_SPADDR)
				a64_emit_add_imm(g->C, g->fn, m[i].dst, A64_SP, (int64_t)m[i].off, A64_SCR0);
		}
		m[i].done = 1;
	}
}

static void pmove(struct a64_cg *g, struct pm *m, int n)
{
	run_pmove_class(g, m, n, 0);
	run_pmove_class(g, m, n, 1);
}

static int pm_add_val(struct pm *m, int k, const struct val *v, int base_reg)
{
	if (is_vfp(v->cls)) {
		struct pm *x = &m[k++];
		memset(x, 0, sizeof *x);
		x->dst = base_reg;
		x->is_fp = pm_kind(v->cls);
		if (v->kind == V_REG) {
			x->kind = PM_REG;
			x->src = v->r[0];
		} else if (v->kind == V_STACK) {
			x->kind = PM_SP;
			x->off = v->off;
		} else {
			x->kind = PM_IMM;
			x->imm = v->imm;
		}
		return k;
	}
	int nw = (v->cls == A64C_PAIR) ? 2 : 1;
	for (int w = 0; w < nw; w++) {
		struct pm *x = &m[k++];
		memset(x, 0, sizeof *x);
		x->dst = base_reg + w;
		x->is_fp = 0;
		if (v->kind == V_REG) {
			x->kind = PM_REG;
			x->src = v->r[w];
		} else if (v->kind == V_STACK) {
			x->kind = PM_SP;
			x->off = v->off + 8u * (uint32_t)w;
		} else {
			x->kind = PM_IMM;
			x->imm = (w == 0) ? v->imm : 0;
		}
	}
	return k;
}

/* ---- Trap helper call ---------------------------------------------------- */

static void emit_trap(struct a64_cg *g, int reason)
{
	uint32_t trap_sym = a64_need_helper(g->C, A64H_TRAP);
	a64_emit_mov_imm(g->C, g->fn, 0, A64_X0, (uint64_t)(uint32_t)reason);
	a64_mark_trap(g->C, g->fn, reason, g->sp);
	a64_emit_bl_sym(g->C, g->fn, trap_sym);
}

/* ---- Inline memory copy helper ------------------------------------------- */

static void emit_copy_inline(struct a64_cg *g, int dst_reg, uint32_t dst_off,
			     int src_reg, uint32_t src_off, uint32_t n)
{
	uint32_t o = 0;
	while (o < n) {
		uint32_t rem = n - o;
		uint32_t step = (rem >= 8) ? 8u : (rem >= 4) ? 4u : (rem >= 2) ? 2u : 1u;
		uint32_t so = src_off + o, doff = dst_off + o;
		int sr = src_reg, dr = dst_reg;
		if ((so % step) != 0 || (so / step) >= 4096u) {
			a64_emit_add_imm(g->C, g->fn, A64_SCR1, src_reg, (int64_t)so, A64_SCR0);
			sr = A64_SCR1;
			so = 0;
		}
		if (step == 8)
			EMIT(g, a64_ldr_uimm(1, A64_SCR0, sr, so));
		else if (step == 4)
			EMIT(g, a64_ldr_uimm(0, A64_SCR0, sr, so));
		else if (step == 2)
			EMIT(g, a64_ldrh_uimm(A64_SCR0, sr, so));
		else
			EMIT(g, a64_ldrb_uimm(A64_SCR0, sr, so));

		if ((doff % step) != 0 || (doff / step) >= 4096u) {
			a64_emit_add_imm(g->C, g->fn, A64_SCR2, dst_reg, (int64_t)doff, A64_SCR1);
			dr = A64_SCR2;
			doff = 0;
		}
		if (step == 8)
			EMIT(g, a64_str_uimm(1, A64_SCR0, dr, doff));
		else if (step == 4)
			EMIT(g, a64_str_uimm(0, A64_SCR0, dr, doff));
		else if (step == 2)
			EMIT(g, a64_strh_uimm(A64_SCR0, dr, doff));
		else
			EMIT(g, a64_strb_uimm(A64_SCR0, dr, doff));
		o += step;
	}
}

/* ---- Function entry parameter setup -------------------------------------- */

void a64_gen_entry(struct a64_cg *g)
{
	const struct ir_func *f = g->f;
	const struct a64_abi *fa = g->abi;
	struct pm m[2 * (IR_MAX_ARGS + 2)];
	int nm = 0;
	uint32_t in_base = g->frame; /* caller's outgoing stack arg area */

	for (uint32_t j = 0; j < fa->np && j < f->nregs; j++) {
		struct val dst = val_reg(g, j);
		if (j == 0 && f->sret && fa->ret_agg) {
			/* Small aggregate return (<=16B): IR reg 0 points to local res_slot. */
			if (dst.kind == V_REG) {
				struct pm *x = &m[nm++];
				memset(x, 0, sizeof *x);
				x->dst = dst.r[0];
				x->kind = PM_SPADDR;
				x->off = g->res_slot;
			} else if (dst.kind == V_STACK) {
				a64_emit_add_imm(g->C, g->fn, A64_SCR0, A64_SP, (int64_t)g->res_slot, A64_SCR1);
				a64_emit_sp_store_gpr(g->C, g->fn, 1, A64_SCR0, dst.off, A64_SCR1);
			}
			continue;
		}
		if (j == 0 && f->sret && fa->ret_x8) {
			/* Large aggregate return (>16B): indirect result pointer arrives in x8. */
			if (dst.kind == V_REG) {
				struct pm *x = &m[nm++];
				memset(x, 0, sizeof *x);
				x->dst = dst.r[0];
				x->kind = PM_REG;
				x->src = A64_X8;
			} else if (dst.kind == V_STACK) {
				a64_emit_sp_store_gpr(g->C, g->fn, 1, A64_X8, dst.off, A64_SCR0);
			}
			continue;
		}
		if (!fa->nwords[j])
			continue;

		/* Byval aggregate <= 16B arriving in registers or stack: materialize in frame. */
		if (fa->byval[j] && !fa->byref[j]) {
			uint32_t at;
			if (fa->reg[j] >= 0) {
				at = g->psave[j];
				for (uint32_t w = 0; w < fa->nwords[j]; w++)
					a64_emit_sp_store_gpr(g->C, g->fn, 1, fa->reg[j] + (int)w,
							      at + 8u * w, A64_SCR0);
			} else {
				at = in_base + fa->stk_off[j];
			}
			if (dst.kind == V_REG) {
				struct pm *x = &m[nm++];
				memset(x, 0, sizeof *x);
				x->dst = dst.r[0];
				x->kind = PM_SPADDR;
				x->off = at;
			} else if (dst.kind == V_STACK) {
				a64_emit_add_imm(g->C, g->fn, A64_SCR0, A64_SP, (int64_t)at, A64_SCR1);
				a64_emit_sp_store_gpr(g->C, g->fn, 1, A64_SCR0, dst.off, A64_SCR1);
			}
			continue;
		}

		if (dst.kind == V_NONE)
			continue;

		if (is_vfp(fa->cls[j])) {
			int sz = fsz_of(fa->cls[j]);
			if (fa->reg[j] >= 0) {
				if (dst.kind == V_REG) {
					struct pm *x = &m[nm++];
					memset(x, 0, sizeof *x);
					x->dst = dst.r[0];
					x->kind = PM_REG;
					x->src = fa->reg[j];
					x->is_fp = pm_kind(fa->cls[j]);
				} else {
					a64_emit_sp_store_fp(g->C, g->fn, sz, fa->reg[j], dst.off, A64_SCR0);
				}
			} else {
				uint32_t from = in_base + fa->stk_off[j];
				if (dst.kind == V_REG) {
					struct pm *x = &m[nm++];
					memset(x, 0, sizeof *x);
					x->dst = dst.r[0];
					x->kind = PM_SP;
					x->off = from;
					x->is_fp = pm_kind(fa->cls[j]);
				} else {
					a64_emit_sp_load_fp(g->C, g->fn, sz, A64_FSCR0, from, A64_SCR0);
					a64_emit_sp_store_fp(g->C, g->fn, sz, A64_FSCR0, dst.off, A64_SCR0);
				}
			}
			continue;
		}

		for (uint32_t w = 0; w < fa->nwords[j]; w++) {
			if (fa->reg[j] >= 0) {
				int src = fa->reg[j] + (int)w;
				if (dst.kind == V_REG) {
					struct pm *x = &m[nm++];
					memset(x, 0, sizeof *x);
					x->dst = dst.r[w];
					x->kind = PM_REG;
					x->src = src;
				} else {
					a64_emit_sp_store_gpr(g->C, g->fn, 1, src, dst.off + 8u * w, A64_SCR0);
				}
			} else {
				uint32_t from = in_base + fa->stk_off[j] + 8u * w;
				if (dst.kind == V_REG) {
					struct pm *x = &m[nm++];
					memset(x, 0, sizeof *x);
					x->dst = dst.r[w];
					x->kind = PM_SP;
					x->off = from;
				} else {
					a64_emit_sp_load_gpr(g->C, g->fn, 1, A64_SCR0, from, A64_SCR1);
					a64_emit_sp_store_gpr(g->C, g->fn, 1, A64_SCR0, dst.off + 8u * w, A64_SCR1);
				}
			}
		}
	}
	pmove(g, m, nm);
}

/* ---- Comparisons --------------------------------------------------------- */

static int a64_int_cond(int op, int sgn)
{
	switch (op) {
	case IR_EQ: return A64_EQ;
	case IR_NE: return A64_NE;
	case IR_LT: return sgn ? A64_LT : A64_LO;
	case IR_LE: return sgn ? A64_LE : A64_LS;
	case IR_GT: return sgn ? A64_GT : A64_HI;
	case IR_GE: return sgn ? A64_GE : A64_HS;
	default: return A64_EQ;
	}
}

static int a64_fp_cond(int op)
{
	switch (op) {
	case IR_EQ: return A64_EQ;
	case IR_NE: return A64_NE;
	case IR_LT: return A64_MI; /* N=1: strictly less, false on NaN */
	case IR_LE: return A64_LS; /* C=0||Z=1: less-or-equal, false on NaN */
	case IR_GT: return A64_GT; /* Z=0&&N==V: greater, false on NaN */
	case IR_GE: return A64_GE; /* N==V: greater-or-equal, false on NaN */
	default: return A64_EQ;
	}
}

static void emit_cmp_flags(struct a64_cg *g, const struct type *t, const struct val *a, const struct val *b)
{
	if (a64_is_float(t)) {
		int sz = (t->bits == 32) ? A64_FP_S : A64_FP_D;
		int ra = load_fp(g, a, A64_FSCR0);
		if (b->kind == V_IMM && b->imm == 0) {
			EMIT(g, a64_fcmp_zero(sz, ra));
		} else {
			int rb = load_fp(g, b, A64_FSCR1);
			EMIT(g, a64_fcmp(sz, ra, rb));
		}
		return;
	}
	uint32_t sz = a64_scalar_size(t);
	int sf = (sz >= 8) ? 1 : 0;
	int ra = load_gpr(g, a, 0, A64_SCR0);
	if (b->kind == V_IMM) {
		uint64_t imm = sf ? b->imm : (b->imm & 0xFFFFFFFFULL);
		if (imm < 4096u) {
			EMIT(g, a64_cmp_imm(sf, ra, (uint32_t)imm, 0));
			return;
		}
		if ((imm & 0xFFFu) == 0 && (imm >> 12) < 4096u) {
			EMIT(g, a64_cmp_imm(sf, ra, (uint32_t)(imm >> 12), 1));
			return;
		}
	}
	int rb = load_gpr(g, b, 0, A64_SCR1);
	EMIT(g, a64_cmp_reg(sf, ra, rb, A64_LSL, 0));
}

/* ---- Overflow detection & checks ----------------------------------------- */

/* Sets the flags for overflow of a op b: returns the condition that holds
 * when it overflows (a check branches on its inverse, task 71: no cset
 * and cbz). */
static int emit_ovf_cond(struct a64_cg *g, int op, const struct type *t,
			 const struct val *a, const struct val *b)
{
	uint32_t sz = a64_scalar_size(t);
	int sgn = a64_is_signed(t);
	int sf = (sz >= 8) ? 1 : 0;
	int ra = load_gpr(g, a, 0, A64_SCR0);
	int rb = load_gpr(g, b, 0, A64_SCR1);

	if (op == IR_OVF_ADD || op == IR_CHECK_ADD || op == IR_OVF_SUB || op == IR_CHECK_SUB) {
		int is_add = (op == IR_OVF_ADD || op == IR_CHECK_ADD);
		if (sz == 4 || sz == 8) {
			EMIT(g, is_add ? a64_adds_reg(sf, A64_SCR2, ra, rb, A64_LSL, 0)
				       : a64_subs_reg(sf, A64_SCR2, ra, rb, A64_LSL, 0));
			return sgn ? A64_VS : (is_add ? A64_CS : A64_CC);
		} else {
			EMIT(g, is_add ? a64_add_reg(0, A64_SCR2, ra, rb, A64_LSL, 0)
				       : a64_sub_reg(0, A64_SCR2, ra, rb, A64_LSL, 0));
			norm_gpr(g, A64_SCR0, A64_SCR2, t);
			EMIT(g, a64_cmp_reg(0, A64_SCR2, A64_SCR0, A64_LSL, 0));
			return A64_NE;
		}
	}

	/* Multiplication overflow (IR_OVF_MUL / IR_CHECK_MUL). */
	if (sz == 1 || sz == 2) {
		EMIT(g, a64_mul(0, A64_SCR2, ra, rb));
		norm_gpr(g, A64_SCR0, A64_SCR2, t);
		EMIT(g, a64_cmp_reg(0, A64_SCR2, A64_SCR0, A64_LSL, 0));
	} else if (sz == 4) {
		if (sgn) {
			EMIT(g, a64_smull(A64_SCR2, ra, rb));
			EMIT(g, a64_sxtw(A64_SCR0, A64_SCR2));
			EMIT(g, a64_cmp_reg(1, A64_SCR2, A64_SCR0, A64_LSL, 0));
		} else {
			EMIT(g, a64_umull(A64_SCR2, ra, rb));
			EMIT(g, a64_lsr_imm(1, A64_SCR2, A64_SCR2, 32));
			EMIT(g, a64_cmp_imm(1, A64_SCR2, 0, 0));
		}
	} else {
		if (sgn) {
			EMIT(g, a64_mul(1, A64_SCR2, ra, rb));
			EMIT(g, a64_smulh(A64_SCR0, ra, rb));
			EMIT(g, a64_cmp_reg(1, A64_SCR0, A64_SCR2, A64_ASR, 63));
		} else {
			EMIT(g, a64_umulh(A64_SCR0, ra, rb));
			EMIT(g, a64_cmp_imm(1, A64_SCR0, 0, 0));
		}
	}
	return A64_NE;
}

/* rd (0 or 1): a op b overflows. */
static void emit_ovf_flag(struct a64_cg *g, int op, const struct type *t,
			  const struct val *a, const struct val *b, int rd)
{
	EMIT(g, a64_cset(0, rd, emit_ovf_cond(g, op, t, a, b)));
}


static void gen_check(struct a64_cg *g, const struct ir_insn *in)
{
	struct type *t = in->ty;
	if (!t && in->n > 0)
		t = otype(g, &in->a[0], t_uint_bits(64));

	switch (in->op) {
	case IR_CHECK_ADD:
	case IR_CHECK_SUB:
	case IR_CHECK_MUL: {
		struct val a = val_of(g, &in->a[0], t);
		struct val b = val_of(g, &in->a[1], t);
		int cond = emit_ovf_cond(g, in->op, t, &a, &b);
		uint32_t ok = a64_label_new(g->C, g->fn);
		a64_emit_bcond_lbl(g->C, g->fn, cond ^ 1, ok);   /* AArch64 pairs a condition with its inverse */
		emit_trap(g, in->aux);
		a64_label_place(g->fn, ok);
		break;
	}
	case IR_CHECK_DIV: {
		uint32_t sz = a64_scalar_size(t);
		int sf = (sz >= 8) ? 1 : 0;
		struct val b = val_of(g, &in->a[1], t);
		int rb = load_gpr(g, &b, 0, A64_SCR1);
		uint32_t nz = a64_label_new(g->C, g->fn);
		a64_emit_cbnz_lbl(g->C, g->fn, sf, rb, nz);
		emit_trap(g, in->aux);
		a64_label_place(g->fn, nz);
		if (a64_is_signed(t)) {
			struct val a = val_of(g, &in->a[0], t);
			int ra = load_gpr(g, &a, 0, A64_SCR0);
			uint64_t smin = (sz == 1) ? 0xFFFFFF80ULL
				      : (sz == 2) ? 0xFFFF8000ULL
				      : (sz == 4) ? 0x80000000ULL
				      : (UINT64_C(1) << 63);
			uint32_t ok = a64_label_new(g->C, g->fn);
			a64_emit_mov_imm(g->C, g->fn, sf, A64_SCR2, smin);
			EMIT(g, a64_cmp_reg(sf, ra, A64_SCR2, A64_LSL, 0));
			a64_emit_bcond_lbl(g->C, g->fn, A64_NE, ok);
			EMIT(g, a64_cmn_imm(sf, rb, 1, 0)); /* rb == -1 */
			a64_emit_bcond_lbl(g->C, g->fn, A64_NE, ok);
			emit_trap(g, in->aux);   /* MIN / -1: the check's reason, div_zero (docs/ir.md §5) */
			a64_label_place(g->fn, ok);
		}
		break;
	}
	case IR_CHECK_NEG: {
		if (!a64_is_signed(t))
			break;
		uint32_t sz = a64_scalar_size(t);
		int sf = (sz >= 8) ? 1 : 0;
		struct val a = val_of(g, &in->a[0], t);
		int ra = load_gpr(g, &a, 0, A64_SCR0);
		uint64_t smin = (sz == 1) ? 0xFFFFFF80ULL
			      : (sz == 2) ? 0xFFFF8000ULL
			      : (sz == 4) ? 0x80000000ULL
			      : (UINT64_C(1) << 63);
		uint32_t ok = a64_label_new(g->C, g->fn);
		a64_emit_mov_imm(g->C, g->fn, sf, A64_SCR1, smin);
		EMIT(g, a64_cmp_reg(sf, ra, A64_SCR1, A64_LSL, 0));
		a64_emit_bcond_lbl(g->C, g->fn, A64_NE, ok);
		emit_trap(g, in->aux);
		a64_label_place(g->fn, ok);
		break;
	}
	case IR_CHECK_SHIFT: {
		uint32_t bits = 8u * a64_scalar_size(t);
		struct type *nt = otype(g, &in->a[0], t_uint_bits(64));
		int sf = (a64_scalar_size(nt) >= 8) ? 1 : 0;
		struct val s = val_of(g, &in->a[0], nt);
		int rs = load_gpr(g, &s, 0, A64_SCR0);
		uint32_t ok = a64_label_new(g->C, g->fn);
		EMIT(g, a64_cmp_imm(sf, rs, bits, 0));
		a64_emit_bcond_lbl(g->C, g->fn, A64_LO, ok);
		emit_trap(g, in->aux);
		a64_label_place(g->fn, ok);
		break;
	}
	case IR_CHECK_LT:
	case IR_CHECK_LE: {
		struct type *ct = otype(g, &in->a[0], otype(g, &in->a[1], t_uint_bits(64)));
		int sf = (a64_scalar_size(ct) >= 8) ? 1 : 0;
		struct val a = val_of(g, &in->a[0], ct);
		struct val b = val_of(g, &in->a[1], ct);
		uint32_t ok = a64_label_new(g->C, g->fn);
		int cond = in->op == IR_CHECK_LT ? A64_LO : A64_LS;
		if (a.kind == V_IMM && a.imm < 4096u && b.kind != V_IMM) {
			/* check_le 64, len: cmp len, #64 and the condition swapped */
			int rb = load_gpr(g, &b, 0, A64_SCR1);
			EMIT(g, a64_cmp_imm(sf, rb, (uint32_t)a.imm, 0));
			cond = in->op == IR_CHECK_LT ? A64_HI : A64_HS;
		} else if (b.kind == V_IMM && b.imm < 4096u) {
			int ra = load_gpr(g, &a, 0, A64_SCR0);
			EMIT(g, a64_cmp_imm(sf, ra, (uint32_t)b.imm, 0));
		} else {
			int ra = load_gpr(g, &a, 0, A64_SCR0);
			int rb = load_gpr(g, &b, 0, A64_SCR1);
			EMIT(g, a64_cmp_reg(sf, ra, rb, A64_LSL, 0));
		}
		a64_emit_bcond_lbl(g->C, g->fn, cond, ok);
		emit_trap(g, in->aux);
		a64_label_place(g->fn, ok);
		break;
	}
	default:
		break;
	}
}

/* ---- Casts --------------------------------------------------------------- */

static void emit_rev_bytes(struct a64_cg *g, int rd, int rs, uint32_t sz, int sgn)
{
	if (sz == 2) {
		EMIT(g, a64_rev16(0, rd, rs));
		EMIT(g, sgn ? a64_sxth(0, rd, rd) : a64_uxth(rd, rd));
	} else if (sz == 4) {
		EMIT(g, a64_rev(0, rd, rs));
	} else if (sz == 8) {
		EMIT(g, a64_rev(1, rd, rs));
	} else if (rd != rs) {
		EMIT(g, a64_mov_reg(1, rd, rs));
	}
}

static void gen_cast(struct a64_cg *g, const struct val *d, const struct val *a,
		     const struct type *ft, const struct type *tt)
{
	if (d->kind == V_NONE)
		return;
	int ff = a64_is_float(ft), tf = a64_is_float(tt);

	/* Float <-> Float */
	if (ff && tf) {
		int fsz = (ft->bits == 32) ? A64_FP_S : A64_FP_D;
		int tsz = (tt->bits == 32) ? A64_FP_S : A64_FP_D;
		int ra = load_fp(g, a, A64_FSCR0);
		int rd = dst_fp(d, A64_FSCR0);
		if (fsz == tsz) {
			if (rd != ra)
				EMIT(g, a64_fmov_reg(tsz, rd, ra));
		} else if (fsz == A64_FP_S) {
			EMIT(g, a64_fcvt_s_to_d(rd, ra));
		} else {
			EMIT(g, a64_fcvt_d_to_s(rd, ra));
		}
		store_fp(g, d, rd);
		return;
	}

	/* Int -> Float */
	if (!ff && tf) {
		uint32_t fs = a64_scalar_size(ft);
		int fsgn = a64_is_signed(ft);
		int sf = (fs >= 8) ? 1 : 0;
		int tsz = (tt->bits == 32) ? A64_FP_S : A64_FP_D;
		int ra = load_gpr(g, a, 0, A64_SCR0);
		int rd = dst_fp(d, A64_FSCR0);
		EMIT(g, fsgn ? a64_scvtf(sf, tsz, rd, ra) : a64_ucvtf(sf, tsz, rd, ra));
		store_fp(g, d, rd);
		return;
	}

	/* Float -> Int */
	if (ff && !tf) {
		uint32_t ts = a64_scalar_size(tt);
		int tsgn = a64_is_signed(tt);
		int fsz = (ft->bits == 32) ? A64_FP_S : A64_FP_D;
		int sf = (ts >= 8) ? 1 : 0;
		int ra = load_fp(g, a, A64_FSCR0);
		int rd = dst_gpr(d, 0, A64_SCR0);
		EMIT(g, tsgn ? a64_fcvtzs(sf, fsz, rd, ra) : a64_fcvtzu(sf, fsz, rd, ra));
		if (ts < 4) {
			/* fcvtz saturates to 32 bits; `as` saturates to the target's
			 * width (docs/ir.md §2.6): clamp, then normalise */
			uint32_t bits = 8u * ts;
			uint64_t max = tsgn ? (UINT64_C(1) << (bits - 1)) - 1 : (UINT64_C(1) << bits) - 1;
			a64_emit_mov_imm(g->C, g->fn, 0, A64_SCR2, max);
			EMIT(g, a64_cmp_reg(0, rd, A64_SCR2, A64_LSL, 0));
			EMIT(g, a64_csel(0, rd, rd, A64_SCR2, tsgn ? A64_LT : A64_LO));
			if (tsgn) {
				a64_emit_mov_imm(g->C, g->fn, 0, A64_SCR2, (uint32_t)-(int32_t)(max + 1));
				EMIT(g, a64_cmp_reg(0, rd, A64_SCR2, A64_LSL, 0));
				EMIT(g, a64_csel(0, rd, rd, A64_SCR2, A64_GT));
			}
			norm_gpr(g, rd, rd, tt);
		}
		store_gpr(g, d, 0, rd);
		return;
	}

	/* Int/Ptr <-> Int/Ptr */
	uint32_t fs = a64_scalar_size(ft), ts = a64_scalar_size(tt);
	int fsgn = a64_is_signed(ft), tsgn = a64_is_signed(tt);
	int ra = load_gpr(g, a, 0, A64_SCR0);
	int rd = dst_gpr(d, 0, A64_SCR0);

	if (a64_is_endian_be(ft) && fs > 1) {
		emit_rev_bytes(g, A64_SCR0, ra, fs, fsgn);
		ra = A64_SCR0;
	}

	if (ts == 8 && fs < 8) {
		if (fs == 4) {
			if (fsgn)
				EMIT(g, a64_sxtw(rd, ra));
			else
				EMIT(g, a64_mov_reg(0, rd, ra)); /* zero-extends w -> x */
		} else if (fs == 2) {
			if (fsgn)
				EMIT(g, a64_sxth(1, rd, ra));
			else  /* zero-extended to 32 bits already (norm_gpr) */
				EMIT(g, a64_mov_reg(0, rd, ra));
		} else {
			if (fsgn)
				EMIT(g, a64_sxtb(1, rd, ra));
			else  /* zero-extended to 32 bits already (norm_gpr) */
				EMIT(g, a64_mov_reg(0, rd, ra));
		}
	} else if (ts == 4) {
		/* a normalised unsigned narrow value (norm_gpr) is its 32-bit
		 * value already, and a 32-bit one is itself */
		if (rd != ra || !(fs == 4 || (fs < 4 && !fsgn)) || a64_is_endian_be(ft))
			EMIT(g, a64_mov_reg(0, rd, ra));
	} else if (ts < 4) {
		norm_gpr(g, rd, ra, tt);
	} else {
		if (rd != ra)
			EMIT(g, a64_mov_reg(1, rd, ra));
	}

	if (a64_is_endian_be(tt) && ts > 1)
		emit_rev_bytes(g, rd, rd, ts, tsgn);

	store_gpr(g, d, 0, rd);
}

/* ---- Folds into the next instruction (docs/host.md §17) ----------------- */

/* The load or store right after an address producer (elem, field) that
 * reads its result, its one use, as its address; NULL otherwise. A store
 * --check-roots instruments keeps its address in a register. */
static const struct ir_insn *fold_access_of(const struct a64_cg *g, const struct ir_block *bl,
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

/* Can an access of sz bytes take this address: base + off (idx < 0), or
 * base + (idx << shift) (off 0)? */
static int amode_ok(uint32_t sz, int64_t off, int idx, unsigned shift)
{
	if (!sz || (sz & (sz - 1u)))
		return 0;
	if (idx < 0)
		return off >= 0 && off % (int64_t)sz == 0 && off / (int64_t)sz < 4096;
	return off == 0 && (shift == 0 || (1u << shift) == sz);
}

/* The access nx (a scalar or a fat reference) at base + off or base +
 * (idx << shift), idx extended by ext (A64_UXTX: a 64-bit index, A64_UXTW:
 * the low 32 bits), as gen_load and gen_store do it at [base]; 0 when that
 * address is no addressing mode of it (nothing emitted). The value of a
 * store goes through SCR2: base and index may be SCR0 and SCR1. */
static int emit_folded_access_ext(struct a64_cg *g, const struct ir_insn *nx, int base, int64_t off,
				  int idx, int ext, unsigned shift)
{
	int sc = shift != 0;
	uint32_t uo = (uint32_t)off;
	if (nx->op == IR_LOAD) {
		struct val d = dst_val(g, nx);
		struct type *t = nx->dst != IR_NONE ? rty(g, nx->dst) : NULL;
		if (d.kind == V_NONE || !t)
			return 0;
		if (d.cls == A64C_F32 || d.cls == A64C_F64) {
			int fsz = d.cls == A64C_F32 ? A64_FP_S : A64_FP_D;
			uint32_t sz = d.cls == A64C_F32 ? 4u : 8u;
			if (!amode_ok(sz, off, idx, shift))
				return 0;
			int rd = dst_fp(&d, A64_FSCR0);
			EMIT(g, idx < 0 ? a64_ldr_fp_uimm(fsz, rd, base, uo)
					: a64_ldr_fp_reg(fsz, rd, base, idx, ext, sc));
			store_fp(g, &d, rd);
			return 1;
		}
		if (d.cls == A64C_PAIR) {
			if (idx >= 0 || !amode_ok(8u, off, -1, 0) || !amode_ok(8u, off + 8, -1, 0))
				return 0;
			int r0 = dst_gpr(&d, 0, A64_SCR0), r1 = dst_gpr(&d, 1, A64_SCR2);
			if (r0 == base) {
				EMIT(g, a64_ldr_uimm(1, r1, base, uo + 8u));
				EMIT(g, a64_ldr_uimm(1, r0, base, uo));
			} else {
				EMIT(g, a64_ldr_uimm(1, r0, base, uo));
				EMIT(g, a64_ldr_uimm(1, r1, base, uo + 8u));
			}
			store_gpr(g, &d, 0, r0);
			store_gpr(g, &d, 1, r1);
			return 1;
		}
		uint32_t sz = a64_scalar_size(t);
		int sgn = a64_is_signed(t);
		if (!amode_ok(sz, off, idx, shift))
			return 0;
		int rd = dst_gpr(&d, 0, A64_SCR0);
		if (idx < 0) {
			if (sz == 1)
				EMIT(g, sgn ? a64_ldrsb_uimm(0, rd, base, uo) : a64_ldrb_uimm(rd, base, uo));
			else if (sz == 2)
				EMIT(g, sgn ? a64_ldrsh_uimm(0, rd, base, uo) : a64_ldrh_uimm(rd, base, uo));
			else
				EMIT(g, a64_ldr_uimm(sz == 8, rd, base, uo));
		} else {
			if (sz == 1)
				EMIT(g, sgn ? a64_ldrsb_reg(0, rd, base, idx, ext, sc)
					    : a64_ldrb_reg(rd, base, idx, ext, sc));
			else if (sz == 2)
				EMIT(g, sgn ? a64_ldrsh_reg(0, rd, base, idx, ext, sc)
					    : a64_ldrh_reg(rd, base, idx, ext, sc));
			else
				EMIT(g, a64_ldr_reg(sz == 8, rd, base, idx, ext, sc));
		}
		store_gpr(g, &d, 0, rd);
		return 1;
	}
	struct type *t = otype(g, &nx->a[1], NULL);
	if (!t)
		t = pointee(g, &nx->a[0]);
	if (!t)
		return 0;
	struct val vv = val_of(g, &nx->a[1], t);
	if (vv.cls == A64C_F32 || vv.cls == A64C_F64) {
		int fsz = vv.cls == A64C_F32 ? A64_FP_S : A64_FP_D;
		uint32_t sz = vv.cls == A64C_F32 ? 4u : 8u;
		if (!amode_ok(sz, off, idx, shift))
			return 0;
		int rf = load_fp(g, &vv, A64_FSCR0);
		EMIT(g, idx < 0 ? a64_str_fp_uimm(fsz, rf, base, uo)
				: a64_str_fp_reg(fsz, rf, base, idx, ext, sc));
		return 1;
	}
	if (vv.cls == A64C_PAIR) {
		if (idx >= 0 || !amode_ok(8u, off, -1, 0) || !amode_ok(8u, off + 8, -1, 0))
			return 0;
		int r0 = load_gpr(g, &vv, 0, A64_SCR2);
		EMIT(g, a64_str_uimm(1, r0, base, uo));
		int r1 = load_gpr(g, &vv, 1, A64_SCR2);
		EMIT(g, a64_str_uimm(1, r1, base, uo + 8u));
		return 1;
	}
	uint32_t sz = a64_scalar_size(t);
	if (!amode_ok(sz, off, idx, shift))
		return 0;
	int rv = load_gpr(g, &vv, 0, A64_SCR2);
	if (idx < 0) {
		if (sz == 1)
			EMIT(g, a64_strb_uimm(rv, base, uo));
		else if (sz == 2)
			EMIT(g, a64_strh_uimm(rv, base, uo));
		else
			EMIT(g, a64_str_uimm(sz == 8, rv, base, uo));
	} else {
		if (sz == 1)
			EMIT(g, a64_strb_reg(rv, base, idx, ext, sc));
		else if (sz == 2)
			EMIT(g, a64_strh_reg(rv, base, idx, ext, sc));
		else
			EMIT(g, a64_str_reg(sz == 8, rv, base, idx, ext, sc));
	}
	return 1;
}

static int emit_folded_access(struct a64_cg *g, const struct ir_insn *nx, int base, int64_t off,
			      int idx, unsigned shift)
{
	return emit_folded_access_ext(g, nx, base, off, idx, A64_UXTX, shift);
}

/* An array's element size and the offset of its elements (a capacity
 * array's length prefix), as IR_ELEM computes them. */
static uint32_t elem_layout(const struct a64_cg *g, const struct ir_opnd *base, uint32_t *off)
{
	struct type *at = pointee(g, base);
	uint32_t es = 1u, pre = 0u;
	*off = 0u;
	if (at && at->kind == TY_ARRAY && at->a) {
		type_layout(at->a);
		es = a64_align_up(at->a->size, at->a->align ? at->a->align : 1u);
		if (at->sub == ARR_CAP)
			*off = cap_prefix(at, &pre);
	}
	return es;
}

/* A widening cast of an unsigned integer of at most 4 bytes (in, at i)
 * whose one use is the index of the element right after it, whose one use
 * is the access after that: the access reads the cast's operand as its
 * index, extended (uxtw). 1 when done (g->skip_next set). */
static int fold_cast_index(struct a64_cg *g, const struct ir_block *bl, uint32_t i,
			   const struct ir_insn *in, const struct type *ft, const struct type *tt)
{
	if (i + 2u >= bl->n || in->dst == IR_NONE || g->uses[in->dst] != 1 ||
	    in->a[0].kind != IRO_REG || !ft || ft->kind != TY_INT || a64_is_float(ft) ||
	    a64_is_signed(ft) || a64_is_endian_be(ft) || a64_scalar_size(ft) > 4 ||
	    a64_scalar_size(tt) != 8)
		return 0;
	const struct ir_insn *e = &bl->ins[i + 1u];
	if (e->op != IR_ELEM || e->a[1].kind != IRO_REG || e->a[1].reg != in->dst ||
	    e->a[0].kind != IRO_REG || e->a[0].reg == in->dst)
		return 0;
	const struct ir_insn *acc = fold_access_of(g, bl, i + 1u, e);
	uint32_t off = 0;
	uint32_t es = elem_layout(g, &e->a[0], &off);
	if (!acc || off || log2_exact(es) < 0)
		return 0;
	struct type *prt = otype(g, &e->a[0], NULL);
	struct val p = val_of(g, &e->a[0], prt ? prt : t_uint_bits(64));
	int rp = load_gpr(g, &p, 0, A64_SCR0);
	struct val ix = val_of(g, &in->a[0], ft);
	int ri = load_gpr(g, &ix, 0, A64_SCR1);
	if (!emit_folded_access_ext(g, acc, rp, 0, ri, A64_UXTW, (unsigned)log2_exact(es)))
		return 0;
	g->skip_next = 2;
	return 1;
}

/* A shift by an immediate (in, at i) folded into what follows it: with the
 * opposite shift of the same register and an `or`, `xor` or `add` of the
 * two, a rotate; read once by an add, sub (as its second operand), and,
 * or or xor of the same width, that instruction's shifted operand. 1 when
 * done (g->skip_next set). */
static int fold_shift(struct a64_cg *g, const struct ir_block *bl, uint32_t i, const struct ir_insn *in)
{
	struct type *dt = rty(g, in->dst);
	uint32_t sz = a64_scalar_size(dt);
	if (sz < 4 || a64_is_float(dt) || in->a[0].kind != IRO_REG || i + 1u >= bl->n ||
	    g->uses[in->dst] != 1)
		return 0;
	int sf = sz >= 8;
	uint32_t wbits = sf ? 64u : 32u, sh = (uint32_t)in->a[1].imm;
	if (in->a[1].imm <= 0 || sh >= wbits)
		return 0;
	int left = in->op == IR_SHL, sgn = a64_is_signed(dt);
	const struct ir_insn *nx = &bl->ins[i + 1u];
	/* the rotate: shl x, k; shr x, W - k; or (either order, unsigned) */
	if (!sgn && i + 2u < bl->n && (nx->op == IR_SHL || nx->op == IR_SHR) && nx->op != in->op &&
	    nx->a[0].kind == IRO_REG && nx->a[0].reg == in->a[0].reg && nx->a[1].kind == IRO_IMM &&
	    nx->a[1].imm == (int64_t)(wbits - sh) && nx->dst != IR_NONE && nx->dst != in->a[0].reg &&
	    g->uses[nx->dst] == 1 && rty(g, nx->dst) == dt) {
		const struct ir_insn *o = &bl->ins[i + 2u];
		if ((o->op == IR_OR || o->op == IR_XOR || o->op == IR_ADD) && o->n == 2 &&
		    o->a[0].kind == IRO_REG && o->a[1].kind == IRO_REG && o->dst != IR_NONE &&
		    rty(g, o->dst) == dt &&
		    ((o->a[0].reg == in->dst && o->a[1].reg == nx->dst) ||
		     (o->a[0].reg == nx->dst && o->a[1].reg == in->dst))) {
			unsigned rot = left ? wbits - sh : sh;
			/* read once by the and, or or xor after it: its rotated operand */
			const struct ir_insn *u = i + 3u < bl->n ? &bl->ins[i + 3u] : NULL;
			if (u && (u->op == IR_AND || u->op == IR_OR || u->op == IR_XOR) && u->n == 2 &&
			    g->uses[o->dst] == 1 && u->dst != IR_NONE && rty(g, u->dst) == dt &&
			    ((u->a[0].kind == IRO_REG && u->a[0].reg == o->dst) !=
			     (u->a[1].kind == IRO_REG && u->a[1].reg == o->dst))) {
				const struct ir_opnd *other = u->a[0].kind == IRO_REG && u->a[0].reg == o->dst
							      ? &u->a[1] : &u->a[0];
				if (other->kind == IRO_REG) {
					struct val d = dst_val(g, u);
					if (d.kind != V_NONE) {
						struct val ov = val_of(g, other, dt), sv = val_of(g, &in->a[0], dt);
						int ro = load_gpr(g, &ov, 0, A64_SCR0);
						int rs = load_gpr(g, &sv, 0, A64_SCR1);
						int rd = dst_gpr(&d, 0, A64_SCR0);
						if (u->op == IR_AND)
							EMIT(g, a64_and_reg(sf, rd, ro, rs, A64_ROR, rot));
						else if (u->op == IR_OR)
							EMIT(g, a64_orr_reg(sf, rd, ro, rs, A64_ROR, rot));
						else
							EMIT(g, a64_eor_reg(sf, rd, ro, rs, A64_ROR, rot));
						store_gpr(g, &d, 0, rd);
					}
					g->skip_next = 3;
					return 1;
				}
			}
			struct val d = dst_val(g, o);
			if (d.kind != V_NONE) {
				struct val a = val_of(g, &in->a[0], dt);
				int ra = load_gpr(g, &a, 0, A64_SCR0);
				int rd = dst_gpr(&d, 0, A64_SCR0);
				EMIT(g, a64_ror_imm(sf, rd, ra, rot));
				store_gpr(g, &d, 0, rd);
			}
			g->skip_next = 2;
			return 1;
		}
	}
	/* the shifted operand */
	if (nx->op != IR_ADD && nx->op != IR_SUB && nx->op != IR_AND && nx->op != IR_OR &&
	    nx->op != IR_XOR)
		return 0;
	if (nx->n != 2 || nx->dst == IR_NONE || rty(g, nx->dst) != dt)
		return 0;
	int at0 = nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst;
	int at1 = nx->a[1].kind == IRO_REG && nx->a[1].reg == in->dst;
	if (at0 == at1 || (nx->op == IR_SUB && !at1))
		return 0;
	const struct ir_opnd *other = at0 ? &nx->a[1] : &nx->a[0];
	if (other->kind != IRO_REG)
		return 0;
	struct val d = dst_val(g, nx);
	if (d.kind != V_NONE) {
		struct val ov = val_of(g, other, dt), sv = val_of(g, &in->a[0], dt);
		int ro = load_gpr(g, &ov, 0, A64_SCR0);
		int rs = load_gpr(g, &sv, 0, A64_SCR1);
		int rd = dst_gpr(&d, 0, A64_SCR0);
		int st = left ? A64_LSL : sgn ? A64_ASR : A64_LSR;
		switch (nx->op) {
		case IR_ADD: EMIT(g, a64_add_reg(sf, rd, ro, rs, st, sh)); break;
		case IR_SUB: EMIT(g, a64_sub_reg(sf, rd, ro, rs, st, sh)); break;
		case IR_AND: EMIT(g, a64_and_reg(sf, rd, ro, rs, st, sh)); break;
		case IR_OR: EMIT(g, a64_orr_reg(sf, rd, ro, rs, st, sh)); break;
		default: EMIT(g, a64_eor_reg(sf, rd, ro, rs, st, sh)); break;
		}
		store_gpr(g, &d, 0, rd);
	}
	g->skip_next = 1;
	return 1;
}

/* ---- Loads & Stores (with --check-roots instrumentation) ----------------- */

static void gen_load(struct a64_cg *g, const struct ir_insn *in)
{
	struct val d = dst_val(g, in);
	if (d.kind == V_NONE)
		return;
	struct type *t = rty(g, in->dst);
	struct val av = val_of(g, &in->a[0], t_uint_bits(64));
	int rbase = load_gpr(g, &av, 0, A64_SCR1);

	if (is_vfp(d.cls)) {
		int sz = d.cls == A64C_V128 ? (a64_scalar_size(t) == 8 ? A64_FP_D : A64_FP_Q) : fsz_of(d.cls);
		int rd = dst_fp(&d, A64_FSCR0);
		EMIT(g, a64_ldr_fp_uimm(sz, rd, rbase, 0));
		store_fp(g, &d, rd);
		return;
	}
	if (d.cls == A64C_PAIR) {
		int r0 = dst_gpr(&d, 0, A64_SCR0);
		int r1 = dst_gpr(&d, 1, A64_SCR2);
		if (d.kind == V_REG && r0 == rbase) {
			EMIT(g, a64_ldr_uimm(1, r1, rbase, 8));
			EMIT(g, a64_ldr_uimm(1, r0, rbase, 0));
			return;
		}
		EMIT(g, a64_ldr_uimm(1, r0, rbase, 0));
		store_gpr(g, &d, 0, r0);
		EMIT(g, a64_ldr_uimm(1, r1, rbase, 8));
		store_gpr(g, &d, 1, r1);
		return;
	}
	uint32_t sz = a64_scalar_size(t);
	int sgn = a64_is_signed(t);
	int rd = dst_gpr(&d, 0, A64_SCR0);
	if (sz == 1)
		EMIT(g, sgn ? a64_ldrsb_uimm(0, rd, rbase, 0) : a64_ldrb_uimm(rd, rbase, 0));
	else if (sz == 2)
		EMIT(g, sgn ? a64_ldrsh_uimm(0, rd, rbase, 0) : a64_ldrh_uimm(rd, rbase, 0));
	else if (sz == 4)
		EMIT(g, a64_ldr_uimm(0, rd, rbase, 0));
	else
		EMIT(g, a64_ldr_uimm(1, rd, rbase, 0));
	store_gpr(g, &d, 0, rd);
}

/* --check-roots (docs/host.md §13.3): __mote_root_check of a store of size
 * bytes at the address av, with no extents: what the write hook's regions
 * check of every store (a data stack above its top, the stack below sp). */
static void emit_root_class(struct a64_cg *g, const struct val *av, uint32_t size)
{
	struct pm m[3];
	int nm = 0;
	struct val sz = val_imm(size ? size : 1u, A64C_GPR), n0 = val_imm(0, A64C_GPR);
	nm = pm_add_val(m, nm, av, A64_X0);
	nm = pm_add_val(m, nm, &sz, A64_X1);
	nm = pm_add_val(m, nm, &n0, A64_X3);
	pmove(g, m, nm);
	a64_emit_adrp_add(g->C, g->fn, A64_X2, a64_root_desc(g->C, g->sp, NULL), 0);
	a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_ROOT_CHECK));
}

/* intrinsic root_check(addr, size, lo, hi, …) "roots" (docs/host.md
 * §13.3): x0 the address, x1 the size, x2 the place and its roots, x3 the
 * number of extents, x4..x11 the extents. */
static void gen_root_check(struct a64_cg *g, const struct ir_insn *in)
{
	struct pm m[12];
	int nm = 0;
	uint32_t next = (in->n - 2u) / 2u;
	if (next > 4u)
		next = 0;   /* the lowering gives at most ROOTS_SITE_MAX */
	struct val av = val_of(g, &in->a[0], t_uint_bits(64));
	struct val sz = val_imm((uint64_t)in->a[1].imm, A64C_GPR), nv = val_imm(next, A64C_GPR);
	nm = pm_add_val(m, nm, &av, A64_X0);
	nm = pm_add_val(m, nm, &sz, A64_X1);
	nm = pm_add_val(m, nm, &nv, A64_X3);
	for (uint32_t k = 0; k < 2u * next; k++) {
		struct val v = val_of(g, &in->a[2 + k], t_uint_bits(64));
		nm = pm_add_val(m, nm, &v, A64_X4 + (int)k);
	}
	pmove(g, m, nm);
	a64_emit_adrp_add(g->C, g->fn, A64_X2, a64_root_desc(g->C, g->sp, in->name), 0);
	a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_ROOT_CHECK));
}

static void gen_store(struct a64_cg *g, const struct ir_insn *in)
{
	struct type *t = otype(g, &in->a[1], NULL);
	if (!t && in->a[0].kind == IRO_REG)
		t = pointee(g, &in->a[0]);
	struct val av = val_of(g, &in->a[0], t_uint_bits(64));
	struct val vv = val_of(g, &in->a[1], t);
	uint32_t sz = a64_scalar_size(t);

	/* --check-roots: every store, as the write hook (docs/host.md §13.3);
	 * the allocator counts it as a call whose operands survive it. */
	if (g->C->check_roots && in->space != IRS_IO && in->a[0].kind == IRO_REG)
		emit_root_class(g, &av, sz ? sz : 1u);

	int rbase = load_gpr(g, &av, 0, A64_SCR1);

	if (is_vfp(vv.cls)) {
		int fsz = vv.cls == A64C_V128 ? (sz == 8 ? A64_FP_D : A64_FP_Q) : fsz_of(vv.cls);
		int rf = load_fp(g, &vv, A64_FSCR0);
		EMIT(g, a64_str_fp_uimm(fsz, rf, rbase, 0));
		return;
	}
	if (vv.cls == A64C_PAIR) {
		int r0 = load_gpr(g, &vv, 0, A64_SCR0);
		EMIT(g, a64_str_uimm(1, r0, rbase, 0));
		int r1 = load_gpr(g, &vv, 1, A64_SCR0);
		EMIT(g, a64_str_uimm(1, r1, rbase, 8));
		return;
	}
	int rv = load_gpr(g, &vv, 0, A64_SCR0);
	if (sz == 1)
		EMIT(g, a64_strb_uimm(rv, rbase, 0));
	else if (sz == 2)
		EMIT(g, a64_strh_uimm(rv, rbase, 0));
	else if (sz == 4)
		EMIT(g, a64_str_uimm(0, rv, rbase, 0));
	else
		EMIT(g, a64_str_uimm(1, rv, rbase, 0));
}

/* ---- Calls (direct, indirect, GOT-imported) ------------------------------ */

static void gen_call(struct a64_cg *g, const struct ir_insn *in)
{
	struct a64_ctx *C = g->C;
	struct ir_func *cf = in->callee;

	/* Indirect call through function pointer in a[0] (when callee == NULL). */
	if (!cf) {
		g->fn->indirect = 1;   /* the stack bound cannot follow it */
		struct pm m[IR_MAX_ARGS + 2];
		int nm = 0;
		uint32_t ngpr = 0, nfpr = 0, stk = 0;
		for (uint32_t k = 1; k < in->n; k++) {
			struct type *at = otype(g, &in->a[k], t_uint_bits(64));
			struct val v = val_of(g, &in->a[k], at);
			if (is_vfp(v.cls)) {
				if (nfpr < 8) {
					nm = pm_add_val(m, nm, &v, (int)nfpr++);
				} else {
					int rf = load_fp(g, &v, A64_FSCR0);
					a64_emit_sp_store_fp(C, g->fn, fsz_of(v.cls), rf, stk, A64_SCR0);
					stk += v.cls == A64C_V128 ? 16u : 8u;
				}
			} else if (v.cls == A64C_PAIR) {
				if (ngpr + 2 <= 8) {
					nm = pm_add_val(m, nm, &v, (int)ngpr);
					ngpr += 2;
				} else {
					ngpr = 8;
					int r0 = load_gpr(g, &v, 0, A64_SCR0);
					a64_emit_sp_store_gpr(C, g->fn, 1, r0, stk, A64_SCR1);
					int r1 = load_gpr(g, &v, 1, A64_SCR0);
					a64_emit_sp_store_gpr(C, g->fn, 1, r1, stk + 8u, A64_SCR1);
					stk += 16u;
				}
			} else if (v.cls != A64C_NONE) {
				if (ngpr < 8) {
					nm = pm_add_val(m, nm, &v, (int)ngpr++);
				} else {
					int r0 = load_gpr(g, &v, 0, A64_SCR0);
					a64_emit_sp_store_gpr(C, g->fn, 1, r0, stk, A64_SCR1);
					stk += 8u;
				}
			}
		}
		/* Move callee pointer into x9 (or x16 after pmove). */
		struct val fp = val_of(g, &in->a[0], t_uint_bits(64));
		nm = pm_add_val(m, nm, &fp, A64_SCR1);
		pmove(g, m, nm);
		EMIT(g, a64_blr(A64_SCR1));
		struct val d = dst_val(g, in);
		if (d.kind != V_NONE) {
			if (is_vfp(d.cls)) {
				store_fp(g, &d, A64_V0);
			} else if (d.cls == A64C_PAIR) {
				struct pm rm[2];
				int nr = 0;
				if (d.kind == V_REG) {
					struct val retp = {V_REG, A64C_PAIR, {A64_X0, A64_X1}, 0, 0};
					nr = pm_add_val(rm, 0, &retp, d.r[0]);
					/* Handle non-adjacent dest pair directly. */
					rm[0].dst = d.r[0];
					rm[1].dst = d.r[1];
					pmove(g, rm, nr);
				} else {
					store_gpr(g, &d, 0, A64_X0);
					store_gpr(g, &d, 1, A64_X1);
				}
			} else {
				store_gpr(g, &d, 0, A64_X0);
			}
		}
		return;
	}

	const struct a64_abi *ca = &C->abi[cf->mark];
	uint32_t po = cf->sret ? 1u : 0u;
	/* call_ptr (docs/simd.md §8): a[0] is the pointer, the arguments follow */
	uint32_t base = in->op == IR_INTRINSIC ? 1u : 0u;

	/* 1. Copy byval aggregates into call temporaries. */
	uint32_t ct = g->calltmp_base;
	uint32_t ctoff[IR_MAX_ARGS + 1];
	for (uint32_t k = 0; k + base < in->n && k + po < ca->np; k++) {
		uint32_t j = k + po;
		ctoff[j] = UINT32_MAX;
		if (!ca->byval[j] || !ca->size[j])
			continue;
		ctoff[j] = ct;
		struct val p = val_of(g, &in->a[k + base], t_uint_bits(64));
		int rsrc = load_gpr(g, &p, 0, A64_SCR1);
		if (ca->size[j] <= 64u) {
			emit_copy_inline(g, A64_SP, ct, rsrc, 0, ca->size[j]);
		} else {
			/* Call __mote_memcpy(sp + ct, rsrc, size). */
			a64_emit_add_imm(C, g->fn, A64_X0, A64_SP, (int64_t)ct, A64_SCR0);
			if (rsrc != A64_X1)
				EMIT(g, a64_mov_reg(1, A64_X1, rsrc));
			a64_emit_mov_imm(C, g->fn, 1, A64_X2, ca->size[j]);
			a64_emit_bl_sym(C, g->fn, a64_need_helper(C, A64H_MEMCPY));
		}
		ct += a64_align_up(ca->size[j], 16u);
	}

	/* 2. Store outgoing stack arguments. */
	for (uint32_t k = 0; k + base < in->n && k + po < ca->np; k++) {
		uint32_t j = k + po;
		if (!ca->nwords[j] || ca->reg[j] >= 0)
			continue;
		if (ctoff[j] != UINT32_MAX) {
			if (ca->byref[j]) {
				a64_emit_add_imm(C, g->fn, A64_SCR0, A64_SP, (int64_t)ctoff[j], A64_SCR1);
				a64_emit_sp_store_gpr(C, g->fn, 1, A64_SCR0, ca->stk_off[j], A64_SCR1);
			} else {
				for (uint32_t w = 0; w < ca->nwords[j]; w++) {
					a64_emit_sp_load_gpr(C, g->fn, 1, A64_SCR0, ctoff[j] + 8u * w, A64_SCR1);
					a64_emit_sp_store_gpr(C, g->fn, 1, A64_SCR0, ca->stk_off[j] + 8u * w, A64_SCR1);
				}
			}
			continue;
		}
		struct type *at = otype(g, &in->a[k + base], j < cf->nregs ? cf->regs[j].ty : t_uint_bits(64));
		struct val v = val_of(g, &in->a[k + base], at);
		if (is_vfp(ca->cls[j])) {
			int rf = load_fp(g, &v, A64_FSCR0);
			a64_emit_sp_store_fp(C, g->fn, fsz_of(ca->cls[j]), rf, ca->stk_off[j], A64_SCR0);
		} else {
			for (uint32_t w = 0; w < ca->nwords[j]; w++) {
				int rv = load_gpr(g, &v, (int)w, A64_SCR0);
				a64_emit_sp_store_gpr(C, g->fn, 1, rv, ca->stk_off[j] + 8u * w, A64_SCR1);
			}
		}
	}

	/* 3. Parallel move of register arguments (including x8 sret if >16B). */
	struct pm m[2 * (IR_MAX_ARGS + 2)];
	int nm = 0;
	if (ca->ret_x8 && in->sret != IR_NONE) {
		struct val sv = val_reg(g, in->sret);
		nm = pm_add_val(m, nm, &sv, A64_X8);
	}
	for (uint32_t k = 0; k + base < in->n && k + po < ca->np; k++) {
		uint32_t j = k + po;
		if (!ca->nwords[j] || ca->reg[j] < 0)
			continue;
		if (ctoff[j] != UINT32_MAX) {
			if (ca->byref[j]) {
				struct pm *x = &m[nm++];
				memset(x, 0, sizeof *x);
				x->dst = ca->reg[j];
				x->kind = PM_SPADDR;
				x->off = ctoff[j];
			} else {
				for (uint32_t w = 0; w < ca->nwords[j]; w++) {
					struct pm *x = &m[nm++];
					memset(x, 0, sizeof *x);
					x->dst = ca->reg[j] + (int)w;
					x->kind = PM_SP;
					x->off = ctoff[j] + 8u * w;
				}
			}
			continue;
		}
		struct type *at = otype(g, &in->a[k + base], j < cf->nregs ? cf->regs[j].ty : t_uint_bits(64));
		struct val v = val_of(g, &in->a[k + base], at);
		nm = pm_add_val(m, nm, &v, ca->reg[j]);
	}
	if (base) {   /* the body's address, moved with the arguments */
		struct val fp = val_of(g, &in->a[0], t_uint_bits(64));
		nm = pm_add_val(m, nm, &fp, A64_SCR1);
	}
	pmove(g, m, nm);

	/* 4. Emit direct BL or GOT-indirect BLR for extern functions. */
	uint32_t sym = C->fn_sym[cf->mark];
	if (base) {
		g->fn->indirect = 1;   /* the stack bound cannot follow it */
		EMIT(g, a64_blr(A64_SCR1));
	} else if (cf->flags & IRF_EXTERN) {
		a64_emit_adrp_ldr_got(C, g->fn, A64_SCR0, sym);
		EMIT(g, a64_blr(A64_SCR0));
	} else {
		a64_emit_bl_sym(C, g->fn, sym);
	}

	/* 5. Receive return value. */
	if (ca->ret_agg && in->sret != IR_NONE) {
		struct val sv = val_reg(g, in->sret);
		int rdst = load_gpr(g, &sv, 0, A64_SCR1);
		uint32_t rem = ca->ret_size;
		if (rem >= 8) {
			EMIT(g, a64_str_uimm(1, A64_X0, rdst, 0));
			rem -= 8;
			if (rem >= 8) {
				EMIT(g, a64_str_uimm(1, A64_X1, rdst, 8));
			} else if (rem > 0) {
				/* Store remaining 1..7 bytes from x1. */
				uint32_t o = 8;
				EMIT(g, a64_mov_reg(1, A64_SCR0, A64_X1));
				while (rem > 0) {
					EMIT(g, a64_strb_uimm(A64_SCR0, rdst, o));
					EMIT(g, a64_lsr_imm(1, A64_SCR0, A64_SCR0, 8));
					o++;
					rem--;
				}
			}
		} else if (rem > 0) {
			uint32_t o = 0;
			EMIT(g, a64_mov_reg(1, A64_SCR0, A64_X0));
			while (rem > 0) {
				EMIT(g, a64_strb_uimm(A64_SCR0, rdst, o));
				EMIT(g, a64_lsr_imm(1, A64_SCR0, A64_SCR0, 8));
				o++;
				rem--;
			}
		}
		return;
	}

	struct val d = dst_val(g, in);
	if (d.kind == V_NONE || ca->ret_cls == A64C_NONE)
		return;
	if (is_vfp(ca->ret_cls)) {
		store_fp(g, &d, A64_V0);
	} else if (ca->ret_cls == A64C_PAIR) {
		if (d.kind == V_REG) {
			struct pm rm[2];
			memset(rm, 0, sizeof rm);
			rm[0].dst = d.r[0];
			rm[0].kind = PM_REG;
			rm[0].src = A64_X0;
			rm[1].dst = d.r[1];
			rm[1].kind = PM_REG;
			rm[1].src = A64_X1;
			pmove(g, rm, 2);
		} else {
			store_gpr(g, &d, 0, A64_X0);
			store_gpr(g, &d, 1, A64_X1);
		}
	} else {
		store_gpr(g, &d, 0, A64_X0);
	}
}

/* ---- Atomics & Intrinsics ------------------------------------------------ */

static void gen_atomic(struct a64_cg *g, const struct ir_insn *in)
{
	struct type *t = (in->aux == IRI_ATOMIC_STORE) ? otype(g, &in->a[1], NULL)
			 : (in->dst != IR_NONE) ? rty(g, in->dst) : NULL;
	if (!t)
		t = pointee(g, &in->a[0]);
	if (t && t->kind == TY_OPAQUE && t->n)
		t = t->list[0];
	uint32_t sz = t ? a64_scalar_size(t) : 4u;
	int sf = (sz >= 8) ? 1 : 0;
	int sgn = a64_is_signed(t);
	struct val av = val_of(g, &in->a[0], t_uint_bits(64));
	int raddr = load_gpr(g, &av, 0, A64_SCR1);
	struct val d = dst_val(g, in);

	if (in->aux == IRI_ATOMIC_LOAD) {
		int rd = dst_gpr(&d, 0, A64_SCR0);
		if (sz == 1)
			EMIT(g, a64_ldarb(rd, raddr));
		else if (sz == 2)
			EMIT(g, a64_ldarh(rd, raddr));
		else
			EMIT(g, a64_ldar(sf, rd, raddr));
		if (sz < 4 && sgn)
			norm_gpr(g, rd, rd, t);
		store_gpr(g, &d, 0, rd);
		return;
	}

	struct val vv = val_of(g, &in->a[1], t);
	if (in->aux == IRI_ATOMIC_STORE) {
		int rv = load_gpr(g, &vv, 0, A64_SCR0);
		if (sz == 1)
			EMIT(g, a64_stlrb(rv, raddr));
		else if (sz == 2)
			EMIT(g, a64_stlrh(rv, raddr));
		else
			EMIT(g, a64_stlr(sf, rv, raddr));
		return;
	}

	/* LL/SC read-modify-write: ldaxr old, compute, stlxr status, again
	 * while the store failed. The old value lands in SCR0; the address
	 * stays where it is (SCR1 when it needed a scratch register). stlxr's
	 * status must be none of its value, its address or what is still
	 * needed after it (the architecture leaves Ws == Wt or Ws == Xn
	 * unpredictable), so (docs/threads.md §6, test/threads/spawn.mt):
	 *  - add, sub, or, and: the operand, when it needs a scratch register,
	 *    is loaded again at the top of each attempt, and its register is
	 *    the status once the new value is computed;
	 *  - swap: the status is a scratch register neither the address nor
	 *    the operand holds; when both hold one, x30 is saved on the stack
	 *    around the loop and is the status (nothing between the exclusive
	 *    load and store touches memory). */
	int in_reg = vv.kind == V_REG && vv.r[0] != A64_SCR0 && vv.r[0] != A64_SCR1 &&
		     vv.r[0] != A64_SCR2;
	int vscr = raddr == A64_SCR1 ? A64_SCR2 : A64_SCR1;   /* the operand's scratch */
	int swap = in->aux == IRI_ATOMIC_SWAP;
	int rval = in_reg ? vv.r[0] : vscr;
	int status = A64_SCR0, saved_lr = 0;
	if (!swap) {
		status = in_reg ? (raddr == A64_SCR1 ? A64_SCR2 : A64_SCR1) : vscr;
	} else {
		static const int scr[3] = {A64_SCR2, A64_SCR1, A64_LR};
		for (int k = 0; k < 3; k++)
			if (scr[k] != raddr && scr[k] != rval) {
				status = scr[k];
				break;
			}
		saved_lr = status == A64_LR;
	}
	if (swap && !in_reg)
		rval = load_gpr(g, &vv, 0, vscr);
	if (saved_lr)
		EMIT(g, a64_str_pre(1, A64_LR, A64_SP, -16));

	uint32_t loop = a64_label_new(g->C, g->fn);
	a64_label_place(g->fn, loop);
	if (!swap && !in_reg)
		rval = load_gpr(g, &vv, 0, vscr);
	if (sz == 1)
		EMIT(g, a64_ldaxrb(A64_SCR0, raddr));
	else if (sz == 2)
		EMIT(g, a64_ldaxrh(A64_SCR0, raddr));
	else
		EMIT(g, a64_ldaxr(sf, A64_SCR0, raddr));

	if (swap) {
		if (sz == 1)
			EMIT(g, a64_stlxrb(status, rval, raddr));
		else if (sz == 2)
			EMIT(g, a64_stlxrh(status, rval, raddr));
		else
			EMIT(g, a64_stlxr(sf, status, rval, raddr));
		a64_emit_cbnz_lbl(g->C, g->fn, 0, status, loop);
		if (saved_lr)
			EMIT(g, a64_ldr_post(1, A64_LR, A64_SP, 16));
		if (sz < 4 && sgn)
			norm_gpr(g, A64_SCR0, A64_SCR0, t);
		store_gpr(g, &d, 0, A64_SCR0);
		return;
	}

	/* the new value into SCR0 (Mote's add, sub, or and and give the new
	 * value, as rv32_sel.c's do) */
	if (in->aux == IRI_ATOMIC_ADD)
		EMIT(g, a64_add_reg(sf, A64_SCR0, A64_SCR0, rval, A64_LSL, 0));
	else if (in->aux == IRI_ATOMIC_SUB)
		EMIT(g, a64_sub_reg(sf, A64_SCR0, A64_SCR0, rval, A64_LSL, 0));
	else if (in->aux == IRI_ATOMIC_OR)
		EMIT(g, a64_orr_reg(sf, A64_SCR0, A64_SCR0, rval, A64_LSL, 0));
	else if (in->aux == IRI_ATOMIC_AND)
		EMIT(g, a64_and_reg(sf, A64_SCR0, A64_SCR0, rval, A64_LSL, 0));
	if (sz == 1)
		EMIT(g, a64_stlxrb(status, A64_SCR0, raddr));
	else if (sz == 2)
		EMIT(g, a64_stlxrh(status, A64_SCR0, raddr));
	else
		EMIT(g, a64_stlxr(sf, status, A64_SCR0, raddr));
	a64_emit_cbnz_lbl(g->C, g->fn, 0, status, loop);

	if (d.kind != V_NONE) {
		if (sz < 4)
			norm_gpr(g, A64_SCR0, A64_SCR0, t);
		store_gpr(g, &d, 0, A64_SCR0);
	}
}

static void gen_fits(struct a64_cg *g, const struct ir_insn *in)
{
	struct val d = dst_val(g, in);
	if (d.kind == V_NONE)
		return;
	struct type *xt = otype(g, &in->a[0], t_uint_bits(64));
	const char *u = in->name ? strrchr(in->name, '.') : NULL;
	u = u ? u + 1 : (in->name ? in->name : "u8");
	int us = (u[0] == 'i');
	uint32_t ub = (!strcmp(u, "usize") || !strcmp(u, "isize")) ? 64u : (uint32_t)atoi(u + 1);
	if (!ub)
		ub = 8;

	uint32_t n = a64_scalar_size(xt);
	uint32_t tb = 8u * n;
	int ts = a64_is_signed(xt);
	int has_lo = ts && (!us || ub < tb);
	uint64_t tmask = (n >= 8) ? ~UINT64_C(0) : ((UINT64_C(1) << (8u * n)) - 1u);
	uint64_t hi = us ? ((ub - 1u < 64u) ? (UINT64_C(1) << (ub - 1u)) - 1u : (~UINT64_C(0) >> 1))
			 : ((ub < 64u) ? (UINT64_C(1) << ub) - 1u : ~UINT64_C(0));
	uint64_t tmax = ts ? (tmask >> 1) : tmask;
	int has_hi = hi < tmax;
	uint64_t lo = (has_lo && us) ? (UINT64_C(0) - (UINT64_C(1) << (ub - 1u))) : 0;

	struct val x = val_of(g, &in->a[0], xt);
	int rd = dst_gpr(&d, 0, A64_SCR0);
	uint32_t no = a64_label_new(g->C, g->fn);
	uint32_t end = a64_label_new(g->C, g->fn);

	if (has_lo) {
		struct val lv = val_imm(norm_imm(lo, xt), A64C_GPR);
		emit_cmp_flags(g, xt, &x, &lv);
		a64_emit_bcond_lbl(g->C, g->fn, a64_int_cond(IR_LT, ts), no);
	}
	if (has_hi) {
		struct val hv = val_imm(norm_imm(hi, xt), A64C_GPR);
		emit_cmp_flags(g, xt, &x, &hv);
		a64_emit_bcond_lbl(g->C, g->fn, a64_int_cond(IR_GT, ts), no);
	}
	a64_emit_mov_imm(g->C, g->fn, 0, rd, 1);
	a64_emit_b_lbl(g->C, g->fn, end);
	a64_label_place(g->fn, no);
	a64_emit_mov_imm(g->C, g->fn, 0, rd, 0);
	a64_label_place(g->fn, end);
	store_gpr(g, &d, 0, rd);
}

/* The host boundary (docs/host.md §9): every operand an i64 word.
 * syscall.NAME(nr, a0..a5): x0-x5, the number in x8, svc #0; the kernel
 * leaves -errno or the result in x0. import.SYM(a0..a7): x0-x7 and a call
 * through SYM's bound pointer (its library from the manifest's IMPORTS,
 * else the manifest's boundary library); the C result in x0. */
static void gen_host_call(struct a64_cg *g, const struct ir_insn *in)
{
	struct pm m[9];
	int nm = 0, sys = in->aux == IRI_SYSCALL;
	if (sys && g->C->is_macos) {
		unsupported(g, "a raw system call on macOS (its boundary is libSystem)");
		return;
	}
	/* a variadic C function's arguments after its fixed ones: on Darwin
	 * in the outgoing area, 8 bytes each (a64.c sizes it) */
	uint32_t fixed = sys ? in->n : a64_import_fixed(g->C, in->name, in->n);
	for (uint32_t k = sys ? 1u : 0u; k < in->n; k++) {
		struct val arg = val_of(g, &in->a[k], t_uint_bits(64));
		if (k >= fixed) {
			int r = load_gpr(g, &arg, 0, A64_SCR1);
			a64_emit_sp_store_gpr(g->C, g->fn, 1, r, 8u * (k - fixed), A64_SCR0);
			continue;
		}
		nm = pm_add_val(m, nm, &arg, (int)(k - (sys ? 1u : 0u)));
	}
	pmove(g, m, nm);
	if (sys) {
		a64_emit_mov_imm(g->C, g->fn, 1, A64_X8, (uint64_t)in->a[0].imm);
		EMIT(g, a64_svc(0));
	} else {
		const char *lib = NULL;
		const struct host_manifest *hm = g->C->hm;
		for (uint32_t i = 0; hm && i < hm->nimports; i++) {
			const char *sym = hm->imports[i].symbol;
			if ((sym && sym[0] == '_' && !strcmp(sym + 1, in->name)) ||
			    !strcmp(hm->imports[i].name, in->name)) {
				lib = hm->imports[i].lib;
				break;
			}
		}
		if (!lib && hm)
			lib = hm->boundary_lib;
		a64_emit_call_import(g->C, g->fn, in->name, lib);
	}
	struct val d = dst_val(g, in);
	if (d.kind != V_NONE)
		store_gpr(g, &d, 0, A64_X0);
}

static void gen_intrinsic(struct a64_cg *g, const struct ir_insn *in)
{
	switch (in->aux) {
	case IRI_SIMD:   /* NEON (docs/simd.md §6) */
		a64_gen_simd(g, in);
		return;
	case IRI_CALL_PTR:   /* a #[dispatch] body through its pointer (docs/simd.md §8) */
		gen_call(g, in);
		return;
	case IRI_CPU: {   /* the feature bits (docs/simd.md §9.2) */
		struct val d = dst_val(g, in);
		a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_CPU));
		store_gpr(g, &d, 0, A64_X0);
		return;
	}
	case IRI_ROOT_CHECK:
		if (g->C->check_roots)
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
	case IRI_LDREX: {
		struct val d = dst_val(g, in);
		struct val av = val_of(g, &in->a[0], t_uint_bits(64));
		int raddr = load_gpr(g, &av, 0, A64_SCR1);
		int rd = dst_gpr(&d, 0, A64_SCR0);
		struct type *dt = in->dst != IR_NONE ? rty(g, in->dst) : t_uint_bits(32);
		EMIT(g, a64_ldaxr(a64_scalar_size(dt) >= 8 ? 1 : 0, rd, raddr));
		store_gpr(g, &d, 0, rd);
		return;
	}
	case IRI_STREX: {
		struct val d = dst_val(g, in);
		struct val av = val_of(g, &in->a[0], t_uint_bits(64));
		struct type *vt = otype(g, &in->a[1], t_uint_bits(32));
		struct val vv = val_of(g, &in->a[1], vt);
		int raddr = load_gpr(g, &av, 0, A64_SCR1);
		int rv = load_gpr(g, &vv, 0, A64_SCR2);
		int rd = dst_gpr(&d, 0, A64_SCR0);
		EMIT(g, a64_stlxr(a64_scalar_size(vt) >= 8 ? 1 : 0, rd, rv, raddr));
		store_gpr(g, &d, 0, rd);
		return;
	}
	case IRI_FENCE:
		EMIT(g, a64_dmb(A64_BAR_ISH));
		return;
	case IRI_SEV:
	case IRI_WFE:
	case IRI_SLEEP:
		EMIT(g, a64_yield());
		return;
	case IRI_CLI:
	case IRI_SEI:
		/* an interrupt is a signal on a host: with handlers, cli and sei
		 * block and let through the signals they handle (docs/host.md §16) */
		if (g->C->sigmask) {
			a64_emit_mov_imm(g->C, g->fn, 0, A64_X0, in->aux == IRI_SEI);
			a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_SIGMASK));
		}
		return;
	case IRI_UNMASK:
	case IRI_UNMASK_TO:
		/* unmask(s): let them through unless they were blocked before */
		if (g->C->sigmask && in->n > 0) {
			uint32_t skip = a64_label_new(g->C, g->fn);
			struct val s = val_of(g, &in->a[0], otype(g, &in->a[0], t_uint_bits(8)));
			int rs = load_gpr(g, &s, 0, A64_SCR0);
			a64_emit_cbnz_lbl(g->C, g->fn, 0, rs, skip);
			a64_emit_mov_imm(g->C, g->fn, 0, A64_X0, 1);
			a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_SIGMASK));
			a64_label_place(g->fn, skip);
		}
		return;
	case IRI_MASK:
	case IRI_MASK_TO: {
		struct val d = dst_val(g, in);
		if (g->C->sigmask) {   /* blocked; whether they were before */
			a64_emit_mov_imm(g->C, g->fn, 0, A64_X0, 0);
			a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_SIGMASK));
			if (d.kind != V_NONE)
				store_gpr(g, &d, 0, A64_X0);
			return;
		}
		if (d.kind != V_NONE) {
			int rd = dst_gpr(&d, 0, A64_SCR0);
			a64_emit_mov_imm(g->C, g->fn, 0, rd, 0);
			store_gpr(g, &d, 0, rd);
		}
		return;
	}
	case IRI_FITS:
		gen_fits(g, in);
		return;
	case IRI_AS_STR: {
		struct val d = dst_val(g, in);
		struct val s = val_of(g, &in->a[0], otype(g, &in->a[0], NULL));
		copy_val(g, &d, &s);
		return;
	}
	case IRI_UNIT: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			return;
		struct type *dt = rty(g, in->dst);
		struct type *xt = otype(g, &in->a[0], dt);
		struct val x = val_of(g, &in->a[0], xt);
		gen_cast(g, &d, &x, xt, dt);
		int64_t sc = ir_unit_scale(in->name);
		if (sc != 1) {
			int sf = (a64_scalar_size(dt) >= 8) ? 1 : 0;
			int r = load_gpr(g, &d, 0, A64_SCR0);
			int k = log2_exact((uint64_t)sc);
			if (k > 0) {
				EMIT(g, a64_lsl_imm(sf, A64_SCR0, r, (unsigned)k));
			} else {
				a64_emit_mov_imm(g->C, g->fn, sf, A64_SCR1, (uint64_t)sc);
				EMIT(g, a64_mul(sf, A64_SCR0, r, A64_SCR1));
			}
			norm_gpr(g, A64_SCR0, A64_SCR0, dt);
			store_gpr(g, &d, 0, A64_SCR0);
		}
		return;
	}
	case IRI_TEST_CASE: {
		struct val d = dst_val(g, in);
		if (g->C->bss_test_case_sym == UINT32_MAX)
			g->C->bss_test_case_sym = a64_add_bss(g->C, 8u, 8u);
		if (d.kind != V_NONE) {
			a64_emit_adrp_add(g->C, g->fn, A64_SCR1, g->C->bss_test_case_sym, 0);
			int rd = dst_gpr(&d, 0, A64_SCR0);
			EMIT(g, a64_ldrb_uimm(rd, A64_SCR1, 0));
			store_gpr(g, &d, 0, rd);
		}
		return;
	}
	case IRI_TEST_VERDICT: {
		if (g->C->bss_test_verdict_sym == UINT32_MAX)
			g->C->bss_test_verdict_sym = a64_add_bss(g->C, 8u, 8u);
		struct val v = val_of(g, &in->a[0], t_uint_bits(8));
		int rv = load_gpr(g, &v, 0, A64_SCR0);
		a64_emit_adrp_add(g->C, g->fn, A64_SCR1, g->C->bss_test_verdict_sym, 0);
		EMIT(g, a64_strb_uimm(rv, A64_SCR1, 0));
		return;
	}
	case IRI_ROM_U16: {
		struct val d = dst_val(g, in);
		struct val av = val_of(g, &in->a[0], t_uint_bits(64));
		int raddr = load_gpr(g, &av, 0, A64_SCR1);
		int rd = dst_gpr(&d, 0, A64_SCR0);
		EMIT(g, a64_ldrh_uimm(rd, raddr, 0));
		store_gpr(g, &d, 0, rd);
		return;
	}
	case IRI_ROM_CALL: {
		struct pm m[5];
		int nm = 0;
		for (uint32_t j = 0; j < 4 && (1u + j) < in->n; j++) {
			struct val v = val_of(g, &in->a[1u + j], t_uint_bits(64));
			nm = pm_add_val(m, nm, &v, (int)j);
		}
		struct val fp = val_of(g, &in->a[0], t_uint_bits(64));
		nm = pm_add_val(m, nm, &fp, A64_SCR1);
		pmove(g, m, nm);
		EMIT(g, a64_blr(A64_SCR1));
		struct val d = dst_val(g, in);
		if (d.kind != V_NONE)
			store_gpr(g, &d, 0, A64_X0);
		return;
	}
	case IRI_SYSCALL:
	case IRI_IMPORT:
		gen_host_call(g, in);
		return;
	case IRI_THREAD_START: {   /* x0 the program, x1 the slot (docs/threads.md §7) */
		struct val sv = val_of(g, &in->a[0], t_uint_bits(64));
		int r = load_gpr(g, &sv, 0, A64_X1);
		if (r != A64_X1)
			EMIT(g, a64_mov_reg(1, A64_X1, r));
		a64_emit_mov_imm(g->C, g->fn, 1, A64_X0, in->k);
		a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_THREAD_SPAWN));
		struct val d = dst_val(g, in);
		if (d.kind != V_NONE)
			store_gpr(g, &d, 0, A64_X0);
		return;
	}
	case IRI_THREAD_REAP: {
		struct val sv = val_of(g, &in->a[0], t_uint_bits(64));
		int r = load_gpr(g, &sv, 0, A64_X0);
		if (r != A64_X0)
			EMIT(g, a64_mov_reg(1, A64_X0, r));
		a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_THREAD_REAP));
		return;
	}
	case IRI_THREAD_EXIT: {   /* a thread program ends: its thread (docs/threads.md §2) */
		a64_emit_mov_imm(g->C, g->fn, 1, A64_X0, 2);
		a64_emit_mov_imm(g->C, g->fn, 1, A64_X1, 0);
		a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_THREAD_EXIT));
		return;
	}
	case IRI_EXIT: {   /* the process ends (docs/host.md §9.1) */
		struct val st = val_of(g, &in->a[0], t_uint_bits(32));
		int r = load_gpr(g, &st, 0, A64_X0);
		if (r != A64_X0)
			EMIT(g, a64_mov_reg(0, A64_X0, r));
		a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_EXIT));
		return;
	}
	default:
		unsupported(g, in->name ? in->name : ir_intrinsic_name(in->aux));
		return;
	}
}

/* ---- Main per-instruction dispatch --------------------------------------- */

void a64_gen_insn(struct a64_cg *g, uint32_t b, uint32_t i)
{
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	uint32_t next_blk = b + 1u;
	g->sp = in->sp;
	g->cur_block = b;
	g->pos = g->ra.pos[b] + i;
	a64_mark_line(g->C, g->fn, in->sp);

	struct type *dt = (in->dst != IR_NONE) ? rty(g, in->dst) : NULL;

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
		struct val a = val_of(g, &in->a[0], dt);
		struct val c = val_of(g, &in->a[1], dt);

		if (a64_is_float(dt)) {
			int fsz = (dt->bits == 32) ? A64_FP_S : A64_FP_D;
			int ra = load_fp(g, &a, A64_FSCR0);
			int rb = load_fp(g, &c, A64_FSCR1);
			int rd = dst_fp(&d, A64_FSCR0);
			if (in->op == IR_ADD)
				EMIT(g, a64_fadd(fsz, rd, ra, rb));
			else if (in->op == IR_SUB)
				EMIT(g, a64_fsub(fsz, rd, ra, rb));
			else if (in->op == IR_MUL)
				EMIT(g, a64_fmul(fsz, rd, ra, rb));
			else if (in->op == IR_DIV)
				EMIT(g, a64_fdiv(fsz, rd, ra, rb));
			else
				unsupported(g, "floating-point remainder");
			store_fp(g, &d, rd);
			break;
		}

		uint32_t sz = a64_scalar_size(dt);
		int sf = (sz >= 8) ? 1 : 0;
		int sgn = a64_is_signed(dt);
		int rd = dst_gpr(&d, 0, A64_SCR0);

		/* Fast add/sub immediate path. */
		if ((in->op == IR_ADD || in->op == IR_SUB) && c.kind == V_IMM) {
			uint64_t imm = sf ? c.imm : (c.imm & 0xFFFFFFFFULL);
			if (imm < 4096u) {
				int ra = load_gpr(g, &a, 0, A64_SCR0);
				EMIT(g, in->op == IR_ADD ? a64_add_imm(sf, rd, ra, (uint32_t)imm, 0)
							 : a64_sub_imm(sf, rd, ra, (uint32_t)imm, 0));
				if (sz < 4)
					norm_gpr(g, rd, rd, dt);
				store_gpr(g, &d, 0, rd);
				break;
			}
		}

		/* A power of two: a multiply is a shift, and so are an unsigned
		 * division and remainder (task 71: mul by a constant rebuilt it
		 * in a register for every use). */
		if (in->op == IR_MUL && a.kind == V_IMM && c.kind != V_IMM) {
			struct val tmp = a;
			a = c;
			c = tmp;
		}
		if (c.kind == V_IMM && (in->op == IR_MUL || (!sgn && (in->op == IR_DIV || in->op == IR_REM)))) {
			uint64_t imm = sf ? c.imm : (c.imm & 0xFFFFFFFFULL);
			if (imm && !(imm & (imm - 1))) {
				unsigned k = 0;
				while ((UINT64_C(1) << k) != imm)
					k++;
				int ra = load_gpr(g, &a, 0, A64_SCR0);
				uint32_t imm13 = 0;
				if (in->op == IR_MUL)
					EMIT(g, k ? a64_lsl_imm(sf, rd, ra, k) : a64_mov_reg(sf, rd, ra));
				else if (in->op == IR_DIV)
					EMIT(g, k ? a64_lsr_imm(sf, rd, ra, k) : a64_mov_reg(sf, rd, ra));
				else if (k == 0)
					EMIT(g, a64_movz(sf, rd, 0, 0));
				else if (a64_encode_bitmask(imm - 1, sf, &imm13))
					EMIT(g, a64_and_imm(sf, rd, ra, imm13));
				else
					goto general;
				if (sz < 4)
					norm_gpr(g, rd, rd, dt);
				store_gpr(g, &d, 0, rd);
				break;
			}
		}
	general:;
		int ra = load_gpr(g, &a, 0, A64_SCR0);
		int rb = load_gpr(g, &c, 0, A64_SCR1);
		if (in->op == IR_ADD) {
			EMIT(g, a64_add_reg(sf, rd, ra, rb, A64_LSL, 0));
		} else if (in->op == IR_SUB) {
			EMIT(g, a64_sub_reg(sf, rd, ra, rb, A64_LSL, 0));
		} else if (in->op == IR_MUL) {
			EMIT(g, a64_mul(sf, rd, ra, rb));
		} else if (in->op == IR_DIV) {
			EMIT(g, sgn ? a64_sdiv(sf, rd, ra, rb) : a64_udiv(sf, rd, ra, rb));
		} else {
			/* REM: q = a / b; rd = a - q * b (msub). */
			EMIT(g, sgn ? a64_sdiv(sf, A64_SCR2, ra, rb) : a64_udiv(sf, A64_SCR2, ra, rb));
			EMIT(g, a64_msub(sf, rd, A64_SCR2, rb, ra));
		}
		if (sz < 4)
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
		struct val a = val_of(g, &in->a[0], dt);
		struct val c = val_of(g, &in->a[1], dt);
		uint32_t sz = a64_scalar_size(dt);
		int sf = (sz >= 8) ? 1 : 0;
		int rd = dst_gpr(&d, 0, A64_SCR0);

		if (a.kind == V_IMM && c.kind != V_IMM) {
			struct val tmp = a;
			a = c;
			c = tmp;
		}
		int ra = load_gpr(g, &a, 0, A64_SCR0);
		uint32_t imm13 = 0;
		if (c.kind == V_IMM && a64_encode_bitmask(sf ? c.imm : (c.imm & 0xFFFFFFFFULL), sf, &imm13)) {
			if (in->op == IR_AND)
				EMIT(g, a64_and_imm(sf, rd, ra, imm13));
			else if (in->op == IR_OR)
				EMIT(g, a64_orr_imm(sf, rd, ra, imm13));
			else
				EMIT(g, a64_eor_imm(sf, rd, ra, imm13));
		} else {
			int rb = load_gpr(g, &c, 0, A64_SCR1);
			if (in->op == IR_AND)
				EMIT(g, a64_and_reg(sf, rd, ra, rb, A64_LSL, 0));
			else if (in->op == IR_OR)
				EMIT(g, a64_orr_reg(sf, rd, ra, rb, A64_LSL, 0));
			else
				EMIT(g, a64_eor_reg(sf, rd, ra, rb, A64_LSL, 0));
		}
		/* operands of fewer than 4 bytes are normalised (zero- or
		 * sign-extended to 32 bits, immediates by norm_imm), and so is
		 * their and, or and xor: nothing to extend */
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_SHL:
	case IR_SHR: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		uint32_t sz = a64_scalar_size(dt);
		int sf = (sz >= 8) ? 1 : 0;
		int left = (in->op == IR_SHL);
		int arith = !left && a64_is_signed(dt);
		struct val a = val_of(g, &in->a[0], dt);
		int ra = load_gpr(g, &a, 0, A64_SCR0);
		int rd = dst_gpr(&d, 0, A64_SCR0);

		if (in->a[1].kind == IRO_IMM && fold_shift(g, bl, i, in))
			break;
		if (in->a[1].kind == IRO_IMM) {
			uint32_t sh = (uint32_t)in->a[1].imm;
			uint32_t wbits = sf ? 64u : 32u;
			if (sh == 0) {
				if (rd != ra)
					EMIT(g, a64_mov_reg(sf, rd, ra));
			} else if (sh >= wbits) {
				if (arith)
					EMIT(g, a64_asr_imm(sf, rd, ra, wbits - 1u));
				else
					a64_emit_mov_imm(g->C, g->fn, sf, rd, 0);
			} else {
				EMIT(g, left ? a64_lsl_imm(sf, rd, ra, sh)
					     : arith ? a64_asr_imm(sf, rd, ra, sh)
						     : a64_lsr_imm(sf, rd, ra, sh));
			}
		} else {
			struct val c = val_of(g, &in->a[1], otype(g, &in->a[1], t_uint_bits(64)));
			int rb = load_gpr(g, &c, 0, A64_SCR1);
			EMIT(g, left ? a64_lslv(sf, rd, ra, rb)
				     : arith ? a64_asrv(sf, rd, ra, rb)
					     : a64_lsrv(sf, rd, ra, rb));
		}
		if (left && sz < 4)
			norm_gpr(g, rd, rd, dt);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_NEG: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct val a = val_of(g, &in->a[0], dt);
		if (a64_is_float(dt)) {
			int fsz = (dt->bits == 32) ? A64_FP_S : A64_FP_D;
			int ra = load_fp(g, &a, A64_FSCR0);
			int rd = dst_fp(&d, A64_FSCR0);
			EMIT(g, a64_fneg(fsz, rd, ra));
			store_fp(g, &d, rd);
			break;
		}
		uint32_t sz = a64_scalar_size(dt);
		int sf = (sz >= 8) ? 1 : 0;
		int ra = load_gpr(g, &a, 0, A64_SCR0);
		int rd = dst_gpr(&d, 0, A64_SCR0);
		EMIT(g, a64_neg_reg(sf, rd, ra, A64_LSL, 0));
		if (sz < 4)
			norm_gpr(g, rd, rd, dt);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_NOT: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct val a = val_of(g, &in->a[0], dt);
		int ra = load_gpr(g, &a, 0, A64_SCR0);
		int rd = dst_gpr(&d, 0, A64_SCR0);
		if (dt && dt->kind == TY_BOOL) {
			uint32_t imm13 = 0;
			int ok = a64_encode_bitmask(1, 0, &imm13);
			(void)ok;
			EMIT(g, a64_eor_imm(0, rd, ra, imm13));
		} else {
			uint32_t sz = a64_scalar_size(dt);
			int sf = (sz >= 8) ? 1 : 0;
			/* read once by the and, or or xor right after it: bic, orn, eon */
			const struct ir_insn *u = i + 1u < bl->n ? &bl->ins[i + 1u] : NULL;
			if (sz >= 4 && u && (u->op == IR_AND || u->op == IR_OR || u->op == IR_XOR) &&
			    u->n == 2 && g->uses[in->dst] == 1 && u->dst != IR_NONE && rty(g, u->dst) == dt &&
			    ((u->a[0].kind == IRO_REG && u->a[0].reg == in->dst) !=
			     (u->a[1].kind == IRO_REG && u->a[1].reg == in->dst))) {
				const struct ir_opnd *other = u->a[0].kind == IRO_REG && u->a[0].reg == in->dst
							      ? &u->a[1] : &u->a[0];
				if (other->kind == IRO_REG) {
					struct val ud = dst_val(g, u);
					if (ud.kind != V_NONE) {
						struct val ov = val_of(g, other, dt);
						int ro = load_gpr(g, &ov, 0, A64_SCR1);
						int rud = dst_gpr(&ud, 0, A64_SCR0);
						if (u->op == IR_AND)
							EMIT(g, a64_bic_reg(sf, rud, ro, ra, A64_LSL, 0));
						else if (u->op == IR_OR)
							EMIT(g, a64_orn_reg(sf, rud, ro, ra, A64_LSL, 0));
						else
							EMIT(g, a64_eon_reg(sf, rud, ro, ra, A64_LSL, 0));
						store_gpr(g, &ud, 0, rud);
					}
					g->skip_next = 1;
					break;
				}
			}
			EMIT(g, a64_mvn_reg(sf, rd, ra));
			if (sz < 4)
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
		struct val a = val_of(g, &in->a[0], t);
		struct val c = val_of(g, &in->a[1], t);
		int cond = a64_is_float(t) ? a64_fp_cond(in->op) : a64_int_cond(in->op, a64_is_signed(t));

		/* Fuse single-use comparison + immediate CBR into cmp + b.<cond>. */
		const struct ir_insn *nx = (i + 1u < bl->n) ? &bl->ins[i + 1u] : NULL;
		if (nx && nx->op == IR_CBR && nx->a[0].kind == IRO_REG &&
		    in->dst != IR_NONE && nx->a[0].reg == in->dst && g->uses[in->dst] == 1) {
			emit_cmp_flags(g, t, &a, &c);
			uint32_t tb = nx->succ[0], fb = nx->succ[1];
			if (tb == next_blk) {
				a64_emit_bcond_lbl(g->C, g->fn, cond ^ 1, g->blk_lbl[fb]);
			} else {
				a64_emit_bcond_lbl(g->C, g->fn, cond, g->blk_lbl[tb]);
				if (fb != next_blk)
					a64_emit_b_lbl(g->C, g->fn, g->blk_lbl[fb]);
			}
			g->skip_next = 1;
			break;
		}

		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		emit_cmp_flags(g, t, &a, &c);
		int rd = dst_gpr(&d, 0, A64_SCR0);
		EMIT(g, a64_cset(0, rd, cond));
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_CAST: {
		struct val d = dst_val(g, in);
		struct type *ft = otype(g, &in->a[0], dt);
		if (fold_cast_index(g, bl, i, in, ft, dt))
			break;
		struct val a = val_of(g, &in->a[0], ft);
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
		struct val a = val_of(g, &in->a[0], t);
		struct val c = val_of(g, &in->a[1], t);
		int rd = dst_gpr(&d, 0, A64_SCR0);
		emit_ovf_flag(g, in->op, t, &a, &c, rd);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_ADDR: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		uint32_t off = g->slot_off[in->k];
		int rd = dst_gpr(&d, 0, A64_SCR0);
		a64_emit_add_imm(g->C, g->fn, rd, A64_SP, (int64_t)off, A64_SCR1);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_GLOBAL: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		/* a thread program's own static: its block, through the TLS base;
		 * its data stacks' region: [B + 8] (docs/threads.md §4) */
		if (in->glob && in->glob->thread && in->glob->thread <= g->C->nthreads &&
		    in->glob == g->C->ir->tds_region[in->glob->thread]) {
			int rd = dst_gpr(&d, 0, A64_SCR0);
			a64_emit_tls_base(g->C, g->fn, rd, A64_SCR1);
			EMIT(g, a64_ldr_uimm(1, rd, rd, A64_TB_DS));
			store_gpr(g, &d, 0, rd);
			break;
		}
		if (in->glob && in->glob->id < g->C->nstatic_ids &&
		    g->C->tls_off_of_id[in->glob->id] != UINT32_MAX) {
			int rd = dst_gpr(&d, 0, A64_SCR0);
			a64_emit_tls_base(g->C, g->fn, rd, A64_SCR1);
			a64_emit_add_imm(g->C, g->fn, rd, rd, (int64_t)g->C->tls_off_of_id[in->glob->id],
					 A64_SCR1);
			store_gpr(g, &d, 0, rd);
			break;
		}
		if (in->glob && in->glob == g->C->ir->ds_region &&
		    g->C->bss_ds_base_sym != UINT32_MAX) {
			/* the region _start mapped (docs/host.md §13.1) */
			int rd = dst_gpr(&d, 0, A64_SCR0);
			a64_emit_adrp_add(g->C, g->fn, rd, g->C->bss_ds_base_sym, 0);
			EMIT(g, a64_ldr_uimm(1, rd, rd, 0));
			store_gpr(g, &d, 0, rd);
			break;
		}
		uint32_t si = (in->glob && in->glob->id < g->C->nstatic_ids)
			      ? g->C->static_of_id[in->glob->id] : UINT32_MAX;
		if (si == UINT32_MAX)
			break;
		int rd = dst_gpr(&d, 0, A64_SCR0);
		a64_emit_adrp_add(g->C, g->fn, rd, g->C->static_sym[si], 0);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_FNADDR: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE || !in->callee)
			break;
		uint32_t sym = g->C->fn_sym[in->callee->mark];
		int rd = dst_gpr(&d, 0, A64_SCR0);
		if (in->callee->flags & IRF_EXTERN)
			a64_emit_adrp_ldr_got(g->C, g->fn, rd, sym);
		else
			a64_emit_adrp_add(g->C, g->fn, rd, sym, 0);
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_FIELD:
	case IR_PAYLOAD: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct type *pt = pointee(g, &in->a[0]);
		uint32_t off = pt ? field_off(pt, in) : 0;
		struct val p = val_of(g, &in->a[0], t_uint_bits(64));
		int rp = load_gpr(g, &p, 0, A64_SCR0);
		const struct ir_insn *acc = fold_access_of(g, bl, i, in);
		if (acc && emit_folded_access(g, acc, rp, (int64_t)off, -1, 0)) {
			g->skip_next = 1;
			break;
		}
		int rd = dst_gpr(&d, 0, A64_SCR0);
		a64_emit_add_imm(g->C, g->fn, rd, rp, (int64_t)off, A64_SCR1);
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
			es = a64_align_up(at->a->size, at->a->align ? at->a->align : 1u);
			if (at->sub == ARR_CAP)
				off = cap_prefix(at, &pre);
		}
		struct val p = val_of(g, &in->a[0], prt ? prt : t_uint_bits(64));
		int rp = load_gpr(g, &p, 0, A64_SCR0);
		const struct ir_insn *acc = in->op == IR_ELEM ? fold_access_of(g, bl, i, in) : NULL;
		if (acc && in->a[1].kind == IRO_IMM &&
		    emit_folded_access(g, acc, rp, (int64_t)off + in->a[1].imm * (int64_t)es, -1, 0)) {
			g->skip_next = 1;
			break;
		}
		if (acc && in->a[1].kind == IRO_REG && !off && log2_exact(es) >= 0) {
			struct val ix = val_of(g, &in->a[1], otype(g, &in->a[1], t_uint_bits(64)));
			int ri = load_gpr(g, &ix, 0, A64_SCR1);
			if (emit_folded_access(g, acc, rp, 0, ri, (unsigned)log2_exact(es))) {
				g->skip_next = 1;
				break;
			}
		}
		/* an element's address straight into its register (no copy) */
		int ra = in->op == IR_ELEM ? dst_gpr(&d, 0, A64_SCR0) : A64_SCR0;

		if (in->a[1].kind == IRO_IMM) {
			int64_t delta = (int64_t)off + in->a[1].imm * (int64_t)es;
			a64_emit_add_imm(g->C, g->fn, ra, rp, delta, A64_SCR1);
		} else {
			struct val ix = val_of(g, &in->a[1], otype(g, &in->a[1], t_uint_bits(64)));
			int ri = load_gpr(g, &ix, 0, A64_SCR1);
			int k = log2_exact(es);
			if (k == 0) {
				EMIT(g, a64_add_reg(1, ra, rp, ri, A64_LSL, 0));
			} else if (k > 0) {
				EMIT(g, a64_add_reg(1, ra, rp, ri, A64_LSL, (unsigned)k));
			} else {
				a64_emit_mov_imm(g->C, g->fn, 1, A64_SCR2, es);
				EMIT(g, a64_madd(1, ra, ri, A64_SCR2, rp));
			}
			if (off)
				a64_emit_add_imm(g->C, g->fn, ra, ra, (int64_t)off, A64_SCR1);
		}

		if (in->op == IR_ELEM) {
			store_gpr(g, &d, 0, ra);
			break;
		}
		/* IR_MKSLICE: ptr in SCR0, len = hi - lo in SCR2. */
		struct val lo = val_of(g, &in->a[1], t_uint_bits(64));
		struct val hi = val_of(g, &in->a[2], t_uint_bits(64));
		/* Save ptr into SCR2 if SCR0 might be needed for hi/lo loads. */
		EMIT(g, a64_mov_reg(1, A64_SCR2, A64_SCR0));
		int rhi = load_gpr(g, &hi, 0, A64_SCR0);
		int rlo = load_gpr(g, &lo, 0, A64_SCR1);
		EMIT(g, a64_sub_reg(1, A64_SCR0, rhi, rlo, A64_LSL, 0));
		/* d.r[0] = ptr (SCR2), d.r[1] = len (SCR0). */
		store_gpr(g, &d, 0, A64_SCR2);
		store_gpr(g, &d, 1, A64_SCR0);
		break;
	}

	case IR_LOAD:
		gen_load(g, in);
		break;

	case IR_STORE:
		gen_store(g, in);
		break;

	case IR_MEMCPY: {
		struct type *t = in->ty;
		if (!t || type_layout(t) != 0 || !t->size)
			break;
		uint32_t n = t->size;
		struct val dv = val_of(g, &in->a[0], t_uint_bits(64));
		struct val sv = val_of(g, &in->a[1], t_uint_bits(64));
		if (g->C->check_roots && in->a[0].kind == IRO_REG)
			emit_root_class(g, &dv, n);
		if (n <= 32u) {
			/* Load dst & src into distinct regs (avoid scratch collision). */
			int rd = load_gpr(g, &dv, 0, A64_SCR1);
			if (rd == A64_SCR1 && sv.kind != V_REG) {
				/* Keep dst in SCR1, temporarily use SCR2 for src. */
				int rs = load_gpr(g, &sv, 0, A64_SCR2);
				/* Copy loop using only SCR0 (we can step pointers). */
				for (uint32_t o = 0; o < n;) {
					uint32_t rem = n - o;
					uint32_t step = rem >= 8 ? 8u : rem >= 4 ? 4u : rem >= 2 ? 2u : 1u;
					if (step == 8) {
						EMIT(g, a64_ldr_uimm(1, A64_SCR0, rs, o));
						EMIT(g, a64_str_uimm(1, A64_SCR0, rd, o));
					} else if (step == 4) {
						EMIT(g, a64_ldr_uimm(0, A64_SCR0, rs, o));
						EMIT(g, a64_str_uimm(0, A64_SCR0, rd, o));
					} else if (step == 2) {
						EMIT(g, a64_ldrh_uimm(A64_SCR0, rs, o));
						EMIT(g, a64_strh_uimm(A64_SCR0, rd, o));
					} else {
						EMIT(g, a64_ldrb_uimm(A64_SCR0, rs, o));
						EMIT(g, a64_strb_uimm(A64_SCR0, rd, o));
					}
					o += step;
				}
			} else {
				int rs = load_gpr(g, &sv, 0, A64_SCR2);
				for (uint32_t o = 0; o < n;) {
					uint32_t rem = n - o;
					uint32_t step = rem >= 8 ? 8u : rem >= 4 ? 4u : rem >= 2 ? 2u : 1u;
					if (step == 8) {
						EMIT(g, a64_ldr_uimm(1, A64_SCR0, rs, o));
						EMIT(g, a64_str_uimm(1, A64_SCR0, rd, o));
					} else if (step == 4) {
						EMIT(g, a64_ldr_uimm(0, A64_SCR0, rs, o));
						EMIT(g, a64_str_uimm(0, A64_SCR0, rd, o));
					} else if (step == 2) {
						EMIT(g, a64_ldrh_uimm(A64_SCR0, rs, o));
						EMIT(g, a64_strh_uimm(A64_SCR0, rd, o));
					} else {
						EMIT(g, a64_ldrb_uimm(A64_SCR0, rs, o));
						EMIT(g, a64_strb_uimm(A64_SCR0, rd, o));
					}
					o += step;
				}
			}
		} else {
			struct pm m[3];
			int nm = 0;
			nm = pm_add_val(m, nm, &dv, A64_X0);
			nm = pm_add_val(m, nm, &sv, A64_X1);
			struct val lv = val_imm(n, A64C_GPR);
			nm = pm_add_val(m, nm, &lv, A64_X2);
			pmove(g, m, nm);
			a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_MEMCPY));
		}
		break;
	}

	case IR_FILL: {
		struct type *at = in->ty;
		if (!at || at->kind != TY_ARRAY || !at->a || type_layout(at->a) != 0)
			break;
		struct type *et = at->a;
		uint32_t es = a64_align_up(et->size, et->align ? et->align : 1u);
		uint32_t cnt = at->len;
		if (!cnt || !es)
			break;
		struct val dv = val_of(g, &in->a[0], t_uint_bits(64));
		if (g->C->check_roots && in->a[0].kind == IRO_REG)
			emit_root_class(g, &dv, es * cnt);
		if (ir_is_scalar(et) && es == 1 && cnt > 64u) {
			struct pm m[3];
			int nm = 0;
			struct val vv = val_of(g, &in->a[1], et);
			struct val lv = val_imm(cnt, A64C_GPR);
			nm = pm_add_val(m, nm, &dv, A64_X0);
			nm = pm_add_val(m, nm, &vv, A64_X1);
			nm = pm_add_val(m, nm, &lv, A64_X2);
			pmove(g, m, nm);
			a64_emit_bl_sym(g->C, g->fn, a64_need_helper(g->C, A64H_MEMSET));
			break;
		}
		if (ir_is_scalar(et) && (es == 1 || es == 2 || es == 4 || es == 8)) {
			struct val vv = val_of(g, &in->a[1], et);
			int rd = load_gpr(g, &dv, 0, A64_SCR1);
			int rv = (vv.cls == A64C_F32 || vv.cls == A64C_F64)
				 ? load_fp(g, &vv, A64_FSCR0)
				 : load_gpr(g, &vv, 0, A64_SCR0);
			if (cnt <= 8u) {
				for (uint32_t k = 0; k < cnt; k++) {
					uint32_t o = k * es;
					if (vv.cls == A64C_F32 || vv.cls == A64C_F64)
						EMIT(g, a64_str_fp_uimm(vv.cls == A64C_F32 ? A64_FP_S : A64_FP_D, rv, rd, o));
					else if (es == 1)
						EMIT(g, a64_strb_uimm(rv, rd, o));
					else if (es == 2)
						EMIT(g, a64_strh_uimm(rv, rd, o));
					else if (es == 4)
						EMIT(g, a64_str_uimm(0, rv, rd, o));
					else
						EMIT(g, a64_str_uimm(1, rv, rd, o));
				}
			} else {
				/* Compact fill loop using SCR1 (ptr) and SCR2 (count). */
				if (rd != A64_SCR1)
					EMIT(g, a64_mov_reg(1, A64_SCR1, rd));
				a64_emit_mov_imm(g->C, g->fn, 1, A64_SCR2, cnt);
				uint32_t lp = a64_label_new(g->C, g->fn);
				a64_label_place(g->fn, lp);
				if (vv.cls == A64C_F32 || vv.cls == A64C_F64) {
					EMIT(g, a64_str_fp_post(vv.cls == A64C_F32 ? A64_FP_S : A64_FP_D,
								rv, A64_SCR1, (int32_t)es));
				} else if (es == 1) {
					EMIT(g, a64_strb_uimm(rv, A64_SCR1, 0));
					EMIT(g, a64_add_imm(1, A64_SCR1, A64_SCR1, 1, 0));
				} else if (es == 2) {
					EMIT(g, a64_strh_uimm(rv, A64_SCR1, 0));
					EMIT(g, a64_add_imm(1, A64_SCR1, A64_SCR1, 2, 0));
				} else {
					EMIT(g, a64_str_post(es == 8 ? 1 : 0, rv, A64_SCR1, (int32_t)es));
				}
				EMIT(g, a64_subs_imm(1, A64_SCR2, A64_SCR2, 1, 0));
				a64_emit_bcond_lbl(g->C, g->fn, A64_NE, lp);
			}
		} else {
			/* Aggregate element fill: loop calling __mote_memcpy. */
			struct val ev = val_of(g, &in->a[1], t_uint_bits(64));
			uint32_t mcp = a64_need_helper(g->C, A64H_MEMCPY);
			for (uint32_t k = 0; k < cnt; k++) {
				struct pm m[3];
				int nm = 0;
				nm = pm_add_val(m, nm, &dv, A64_X0);
				nm = pm_add_val(m, nm, &ev, A64_X1);
				struct val lv = val_imm(es, A64C_GPR);
				nm = pm_add_val(m, nm, &lv, A64_X2);
				pmove(g, m, nm);
				if (k > 0)
					a64_emit_add_imm(g->C, g->fn, A64_X0, A64_X0, (int64_t)(k * es), A64_SCR0);
				a64_emit_bl_sym(g->C, g->fn, mcp);
			}
		}
		break;
	}

	case IR_LEN: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct type *rt = (in->a[0].kind == IRO_REG) ? rty(g, in->a[0].reg) : NULL;
		if (a64_is_fat(rt)) {
			struct val p = val_of(g, &in->a[0], rt);
			int rl = load_gpr(g, &p, 1, dst_gpr(&d, 0, A64_SCR0));
			store_gpr(g, &d, 0, rl);
			break;
		}
		struct type *arr = pointee(g, &in->a[0]);
		if (arr && arr->kind == TY_ARRAY && arr->sub == ARR_CAP) {
			uint32_t pre;
			cap_prefix(arr, &pre);
			struct val p = val_of(g, &in->a[0], t_uint_bits(64));
			int rbase = load_gpr(g, &p, 0, A64_SCR1);
			int rd = dst_gpr(&d, 0, A64_SCR0);
			EMIT(g, pre == 1 ? a64_ldrb_uimm(rd, rbase, 0) : pre == 2 ? a64_ldrh_uimm(rd, rbase, 0) :
				 a64_ldr_uimm(0, rd, rbase, 0));
			store_gpr(g, &d, 0, rd);
		} else {
			int rd = dst_gpr(&d, 0, A64_SCR0);
			a64_emit_mov_imm(g->C, g->fn, 1, rd, (arr && arr->kind == TY_ARRAY) ? arr->len : 0);
			store_gpr(g, &d, 0, rd);
		}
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
		if (g->C->check_roots && in->a[0].kind == IRO_REG)
			emit_root_class(g, &p, pre);
		int rbase = load_gpr(g, &p, 0, A64_SCR1);
		int rv = load_gpr(g, &v, 0, A64_SCR0);
		EMIT(g, pre == 1 ? a64_strb_uimm(rv, rbase, 0) : pre == 2 ? a64_strh_uimm(rv, rbase, 0) :
			 a64_str_uimm(0, rv, rbase, 0));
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
		int rbase = load_gpr(g, &p, 0, A64_SCR1);
		int rd = dst_gpr(&d, 0, A64_SCR0);
		if (is_niche(t)) {
			/* 0 is None; a pool link is its width's bytes, not a pointer's */
			uint32_t sz = a64_scalar_size(t->a);
			if (sz == 1)
				EMIT(g, a64_ldrb_uimm(A64_SCR0, rbase, 0));
			else if (sz == 2)
				EMIT(g, a64_ldrh_uimm(A64_SCR0, rbase, 0));
			else
				EMIT(g, a64_ldr_uimm(1, A64_SCR0, rbase, 0));
			EMIT(g, a64_cmp_imm(1, A64_SCR0, 0, 0));
			EMIT(g, a64_cset(0, rd, A64_NE));
		} else {
			uint32_t ts = tag_size(t);
			if (ts == 1)
				EMIT(g, a64_ldrb_uimm(rd, rbase, 0));
			else if (ts == 2)
				EMIT(g, a64_ldrh_uimm(rd, rbase, 0));
			else
				EMIT(g, a64_ldr_uimm(0, rd, rbase, 0));
		}
		store_gpr(g, &d, 0, rd);
		break;
	}

	case IR_SET_TAG: {
		struct type *t = pointee(g, &in->a[0]);
		if (!t)
			break;
		if (g->C->check_roots && in->a[0].kind == IRO_REG) {
			struct val p = val_of(g, &in->a[0], t_uint_bits(64));
			emit_root_class(g, &p, 1);
		}
		if (is_niche(t)) {
			if (in->k == 0) {
				struct val p = val_of(g, &in->a[0], t_uint_bits(64));
				int rbase = load_gpr(g, &p, 0, A64_SCR1);
				uint32_t sz = a64_scalar_size(t->a);
				if (sz == 1)
					EMIT(g, a64_strb_uimm(A64_XZR, rbase, 0));
				else if (sz == 2)
					EMIT(g, a64_strh_uimm(A64_XZR, rbase, 0));
				else
					EMIT(g, a64_str_uimm(1, A64_XZR, rbase, 0));
			}
			break;
		}
		uint32_t ts = tag_size(t);
		struct val p = val_of(g, &in->a[0], t_uint_bits(64));
		int rbase = load_gpr(g, &p, 0, A64_SCR1);
		a64_emit_mov_imm(g->C, g->fn, 0, A64_SCR0, in->k);
		if (ts == 1)
			EMIT(g, a64_strb_uimm(A64_SCR0, rbase, 0));
		else if (ts == 2)
			EMIT(g, a64_strh_uimm(A64_SCR0, rbase, 0));
		else
			EMIT(g, a64_str_uimm(0, A64_SCR0, rbase, 0));
		break;
	}

	case IR_FIELD_RMW: {
		struct val av = val_of(g, &in->a[0], t_uint_bits(64));
		struct val vv = val_of(g, &in->a[1], t_uint_bits(32));
		int rbase = load_gpr(g, &av, 0, A64_SCR1);
		int rv = load_gpr(g, &vv, 0, A64_SCR2);
		EMIT(g, a64_ldr_uimm(0, A64_SCR0, rbase, 0));
		if (in->j > 0 && in->k + in->j <= 32u) {
			EMIT(g, a64_bfi(0, A64_SCR0, rv, in->k, in->j));
		} else {
			a64_emit_mov_imm(g->C, g->fn, 0, A64_SCR2, in->keep);
			EMIT(g, a64_and_reg(0, A64_SCR0, A64_SCR0, A64_SCR2, A64_LSL, 0));
			rv = load_gpr(g, &vv, 0, A64_SCR2);
			if (in->k)
				EMIT(g, a64_lsl_imm(0, A64_SCR2, rv, in->k));
			else if (rv != A64_SCR2)
				EMIT(g, a64_mov_reg(0, A64_SCR2, rv));
			EMIT(g, a64_orr_reg(0, A64_SCR0, A64_SCR0, A64_SCR2, A64_LSL, 0));
		}
		EMIT(g, a64_str_uimm(0, A64_SCR0, rbase, 0));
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
		gen_check(g, in);
		break;

	case IR_ISR_ENTER:
		break;

	case IR_BR:
		if (in->succ[0] != next_blk)
			a64_emit_b_lbl(g->C, g->fn, g->blk_lbl[in->succ[0]]);
		break;

	case IR_CBR: {
		if (in->a[0].kind == IRO_IMM) {
			uint32_t target = in->succ[in->a[0].imm ? 0 : 1];
			if (target != next_blk)
				a64_emit_b_lbl(g->C, g->fn, g->blk_lbl[target]);
			break;
		}
		struct val c = val_of(g, &in->a[0], t_uint_bits(8));
		int rc = load_gpr(g, &c, 0, A64_SCR0);
		if (in->succ[0] == next_blk) {
			a64_emit_cbz_lbl(g->C, g->fn, 0, rc, g->blk_lbl[in->succ[1]]);
		} else {
			a64_emit_cbnz_lbl(g->C, g->fn, 0, rc, g->blk_lbl[in->succ[0]]);
			if (in->succ[1] != next_blk)
				a64_emit_b_lbl(g->C, g->fn, g->blk_lbl[in->succ[1]]);
		}
		break;
	}

	case IR_RET: {
		const struct a64_abi *fa = g->abi;
		if (in->n > 0 && fa->ret_cls != A64C_NONE) {
			struct val v = val_of(g, &in->a[0], g->f->ret);
			if (is_vfp(fa->ret_cls)) {
				int rf = load_fp(g, &v, A64_V0);
				if (rf != A64_V0)
					EMIT(g, vfmov(fsz_of(fa->ret_cls), A64_V0, rf));
			} else if (fa->ret_cls == A64C_PAIR) {
				struct pm rm[2];
				int nm = pm_add_val(rm, 0, &v, A64_X0);
				pmove(g, rm, nm);
			} else {
				int r0 = load_gpr(g, &v, 0, A64_X0);
				if (r0 != A64_X0)
					EMIT(g, a64_mov_reg(1, A64_X0, r0));
			}
		} else if (fa->ret_agg && g->res_slot != UINT32_MAX) {
			a64_emit_sp_load_gpr(g->C, g->fn, 1, A64_X0, g->res_slot, A64_SCR0);
			if (fa->ret_size > 8u)
				a64_emit_sp_load_gpr(g->C, g->fn, 1, A64_X1, g->res_slot + 8u, A64_SCR0);
		}
		/* Jump to epilogue unless this is the last instruction of the last block. */
		if (b + 1u < g->f->nblocks || i + 1u < bl->n)
			a64_emit_b_lbl(g->C, g->fn, g->epi_lbl);
		break;
	}

	case IR_ISR_EXIT:
		if (b + 1u < g->f->nblocks || i + 1u < bl->n)
			a64_emit_b_lbl(g->C, g->fn, g->epi_lbl);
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
}
