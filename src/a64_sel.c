/* Instruction selection for the AArch64 backend.
 *
 * Covers the full Gyr IR opcode set, AAPCS64 / AAPCS64 Darwin calling
 * convention, scalar integer (8/16/32/64-bit) & IEEE-754 floating-point
 * (f32/f64), fat slices & Str (16-byte register pairs), bitfields, atomics
 * (ldaxr/stlxr + dmb ish), Linux svc #0 syscalls, Darwin libSystem imports,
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

/* An integer of 1, 2, 4 or 8 bytes in the machine's order, not fixed
 * point or a varint: a cast between two is a truncation or an extension. */
static int int_plain(const struct type *t)
{
	return t && t->kind == TY_INT && !(t->flags & (INT_ENDIAN | INT_VAR | INT_FIXED)) &&
	       (t->bits == 8 || t->bits == 16 || t->bits == 32 || t->bits == 64);
}

static uint32_t cap_prefix(const struct type *arr, uint32_t *pre)
{
	*pre = cap_len_size(arr->len);
	return a64_align_up(*pre, arr->a->align ? arr->a->align : 1u);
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
	if (g->ra.ovr_head && g->ra.ovr_head[r] != UINT32_MAX) {
		/* in a loop it is promoted in (promote_in_loops): its register */
		for (uint32_t k = g->ra.ovr_head[r]; k != UINT32_MAX; k = g->ra.ovr[k].next)
			if (g->pos >= g->ra.ovr[k].start && g->pos < g->ra.ovr[k].end) {
				v.kind = V_REG;
				v.r[0] = g->ra.ovr[k].r[0];
				v.r[1] = g->ra.ovr[k].r[1];
				return v;
			}
	}
	if (l->kind == A64L_REG) {
		v.kind = V_REG;
		v.r[0] = l->r[0];
		v.r[1] = l->r[1];
	} else if (l->kind == A64L_STACK) {
		v.kind = V_STACK;
		v.off = g->spill_base + l->off;
	} else if (l->kind == A64L_REMAT) {
		/* made where read (a mov), its write nothing (store_gpr) */
		v.kind = V_IMM;
		v.imm = norm_imm(l->imm, g->f->regs[r].ty);
	} else {
		v.kind = V_NONE;
	}
	return v;
}

static struct val val_of(const struct a64_cg *g, const struct ir_opnd *o, const struct type *t)
{
	if (o->kind == IRO_REG)
		return val_reg(g, o->reg);
	uint64_t nv = norm_imm((uint64_t)o->imm, t);
	/* a constant a loop keeps in a register (promote_in_loops) */
	for (uint32_t k = 0; k < g->ra.novr; k++) {
		const struct a64_ovr *c = &g->ra.ovr[k];
		if (c->reg == UINT32_MAX && g->pos >= c->start && g->pos < c->end && c->imm == o->imm &&
		    norm_imm((uint64_t)c->imm, c->ty) == nv &&
		    (c->fp ? a64_reg_class(t) == a64_reg_class(c->ty) : a64_reg_class(t) == A64C_GPR)) {
			struct val v = val_imm(0, (uint8_t)a64_reg_class(t));
			v.kind = V_REG;
			v.r[0] = c->r[0];
			return v;
		}
	}
	return val_imm(nv, (uint8_t)a64_reg_class(t));
}

/* A constant in a register: the one a loop keeps it in here
 * (promote_in_loops, matched by the bits it holds), else made in scratch. */
static int const_reg(struct a64_cg *g, uint64_t v, int scratch)
{
	for (uint32_t k = 0; k < g->ra.novr; k++) {
		const struct a64_ovr *c = &g->ra.ovr[k];
		if (c->reg == UINT32_MAX && !c->fp && g->pos >= c->start && g->pos < c->end &&
		    norm_imm((uint64_t)c->imm, c->ty) == v)
			return c->r[0];
	}
	a64_emit_mov_imm(g->C, g->fn, 1, scratch, v);
	return scratch;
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

/* Load scalar FP value into V reg (returns v->r[0] if in reg, else loads
 * into `s`), through the general register gs for a constant or a far
 * stack slot. */
static int load_fp_via(struct a64_cg *g, const struct val *v, int s, int gs)
{
	int sz = fsz_of(v->cls);
	switch (v->kind) {
	case V_REG:
		return v->r[0];
	case V_STACK:
		a64_emit_sp_load_fp(g->C, g->fn, sz, s, v->off, gs);
		return s;
	case V_IMM: {
		int sf = (sz == A64_FP_D) ? 1 : 0;
		uint32_t imm8 = 0;
		uint64_t bits = sf ? v->imm : (v->imm & 0xFFFFFFFFu);
		if (sz != A64_FP_Q && bits == 0) {   /* +0.0: from the zero register */
			EMIT(g, a64_fmov_gpr_to_fp(sz, s, A64_XZR));
			return s;
		}
		if (sz != A64_FP_Q && a64_fp_imm8(sz, bits, &imm8)) {   /* one instruction (docs/host.md §17) */
			EMIT(g, a64_fmov_imm(sz, s, imm8));
			return s;
		}
		a64_emit_mov_imm(g->C, g->fn, sf, gs, v->imm);
		EMIT(g, a64_fmov_gpr_to_fp(sz, s, gs));
		return s;
	}
	default:
		a64_emit_mov_imm(g->C, g->fn, 1, gs, 0);
		EMIT(g, a64_fmov_gpr_to_fp(sz, s, gs));
		return s;
	}
}

static int load_fp(struct a64_cg *g, const struct val *v, int s)
{
	return load_fp_via(g, v, s, A64_SCR0);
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

/* A value of at most 4 bytes C handed over (a C function's result, a
 * parameter of a function C calls): C leaves the bits above its size
 * unspecified; Gyr's are its 32-bit form, normalised, and zero above
 * bit 31 (what every W-form instruction writes), which the selector
 * relies on (a widening cast of an unsigned value is no instruction). */
static void norm_from_c(struct a64_cg *g, int rd, int rs, const struct type *t)
{
	uint32_t sz = t ? a64_scalar_size(t) : 8u;
	if (!t || a64_is_float(t) || a64_reg_class(t) != A64C_GPR || sz > 4u) {
		if (rd != rs)
			EMIT(g, a64_mov_reg(1, rd, rs));
		return;
	}
	if (sz == 4 || t->kind == TY_BOOL) {
		if (t->kind == TY_BOOL)
			EMIT(g, a64_uxtb(rd, rs));
		else
			EMIT(g, a64_mov_reg(0, rd, rs));
		return;
	}
	norm_gpr(g, rd, rs, t);
}

static void copy_val(struct a64_cg *g, const struct val *d, const struct val *s)
{
	if (d->kind == V_NONE)
		return;
	if (d->kind == V_STACK && s->kind == V_STACK && d->off == s->off && d->cls == s->cls)
		return;   /* one slot (a copy of what lives there): no load and store back */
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
	uint8_t bytes; /* PM_SP packed GPR load, 0 for a full word */
	int done;
};

/* Incoming Darwin arguments can be packed right up to the end of the
 * caller's stack. Read only their own bytes before norm_from_c. */
static void load_sp_bytes(struct a64_cg *g, int rt, uint32_t off, uint32_t n, int tmp)
{
	if (!n || n >= 4u) {
		a64_emit_sp_load_gpr(g->C, g->fn, n != 4u, rt, off, tmp);
		return;
	}
	int rn = A64_SP;
	if (off % n || off / n >= 4096u) {
		a64_emit_add_imm(g->C, g->fn, tmp, A64_SP, (int64_t)off, tmp);
		rn = tmp;
		off = 0;
	}
	EMIT(g, n == 1u ? a64_ldrb_uimm(rt, rn, off) : a64_ldrh_uimm(rt, rn, off));
}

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
				load_sp_bytes(g, m[i].dst, m[i].off, m[i].bytes, A64_SCR0);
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

/* The label of a new out-of-line trap of the current instruction: a
 * check branches to it when it fails, so that the path that passes
 * falls through (no taken branch) and the trap's call is not in it. */
static uint32_t trap_stub(struct a64_cg *g, int reason)
{
	if (g->nstubs == g->capstubs) {
		uint32_t cap = g->capstubs ? 2u * g->capstubs : 16u;
		struct a64_trap_stub *ns = arena_alloc(g->C->a, cap * sizeof *ns);
		if (g->nstubs)
			memcpy(ns, g->stubs, g->nstubs * sizeof *ns);
		g->stubs = ns;
		g->capstubs = cap;
	}
	struct a64_trap_stub *t = &g->stubs[g->nstubs++];
	t->lbl = a64_label_new(g->C, g->fn);
	t->word = g->fn->nwords;
	t->reason = (uint8_t)reason;
	t->sp = g->sp;
	return t->lbl;
}

void a64_trap_stubs(struct a64_cg *g, int end)
{
	if (!g->nstubs || (!end && g->fn->nwords - g->stubs[0].word < A64_STUB_SPAN))
		return;
	uint32_t over = 0;
	if (!end) {
		over = a64_label_new(g->C, g->fn);
		a64_emit_b_lbl(g->C, g->fn, over);
	}
	span keep = g->sp;
	for (uint32_t k = 0; k < g->nstubs; k++) {
		a64_label_place(g->fn, g->stubs[k].lbl);
		g->sp = g->stubs[k].sp;
		a64_mark_line(g->C, g->fn, g->sp);
		emit_trap(g, g->stubs[k].reason);
	}
	g->sp = keep;
	g->nstubs = 0;
	if (!end)
		a64_label_place(g->fn, over);
}

/* Before block b's instruction i (after its last call), the spilled
 * values of the loops it is the one way into, into their registers
 * (a64_ra.c's promote_in_loops): their stack slots or constants, once. */
void a64_ovr_loads(struct a64_cg *g, uint32_t b, uint32_t i)
{
	for (uint32_t k = 0; k < g->ra.novr; k++) {
		const struct a64_ovr *o = &g->ra.ovr[k];
		if (!o->load || o->pre != b || o->at != i)
			continue;
		if (o->reg == UINT32_MAX && o->fp) {
			struct val v = val_imm(norm_imm((uint64_t)o->imm, o->ty), (uint8_t)a64_reg_class(o->ty));
			load_fp(g, &v, o->r[0]);
			continue;
		}
		if (o->reg == UINT32_MAX) {
			a64_emit_mov_imm(g->C, g->fn, 1, o->r[0], norm_imm((uint64_t)o->imm, o->ty));
			continue;
		}
		const struct a64_loc *l = &g->ra.loc[o->reg];
		if (l->kind == A64L_REMAT) {
			a64_emit_mov_imm(g->C, g->fn, 1, o->r[0], norm_imm(l->imm, g->f->regs[o->reg].ty));
		} else {
			a64_emit_sp_load_gpr(g->C, g->fn, 1, o->r[0], g->spill_base + l->off, A64_SCR0);
			if (l->cls == A64C_PAIR)
				a64_emit_sp_load_gpr(g->C, g->fn, 1, o->r[1], g->spill_base + l->off + 8u, A64_SCR0);
		}
	}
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

/* Only a C slice may straddle the register/stack boundary. */
static int split_slice(const struct a64_abi *a, uint32_t j)
{
	return a->cls[j] == A64C_PAIR && a->reg[j] == 7;
}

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
			if (fa->reg[j] >= 0 && fa->hfa[j]) {
				/* a C caller's HFA (a #[c_callback] fn, an export): its
				 * members in v registers from fa->reg[j] (docs/cabi.md §4.2) */
				at = g->psave[j];
				uint32_t es = fa->hfa_d[j] ? 8u : 4u;
				for (uint32_t w = 0; w < fa->hfa[j]; w++)
					a64_emit_sp_store_fp(g->C, g->fn, fa->hfa_d[j] ? A64_FP_D : A64_FP_S,
							     fa->reg[j] + (int)w, at + es * w, A64_SCR0);
			} else if (fa->reg[j] >= 0) {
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
			if (fa->reg[j] >= 0 && !(w && split_slice(fa, j))) {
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
				uint32_t from = in_base + fa->stk_off[j] + (split_slice(fa, j) ? 0u : 8u * w);
				if (dst.kind == V_REG) {
					struct pm *x = &m[nm++];
					memset(x, 0, sizeof *x);
					x->dst = dst.r[w];
					x->kind = PM_SP;
					x->off = from;
					x->bytes = fa->stk_sz[j];
				} else {
					load_sp_bytes(g, A64_SCR0, from, fa->stk_sz[j], A64_SCR1);
					a64_emit_sp_store_gpr(g->C, g->fn, 1, A64_SCR0, dst.off + 8u * w, A64_SCR1);
				}
			}
		}
	}
	pmove(g, m, nm);
	/* a function C calls: its narrow parameters as Gyr holds them */
	if (f->flags & (IRF_CCALLBACK | IRF_EXPORT)) {
		for (uint32_t j = 0; j < fa->np && j < f->nregs; j++) {
			struct type *t = f->regs[j].ty;
			if ((j == 0 && f->sret) || fa->byval[j] || !t || a64_is_float(t) ||
			    a64_reg_class(t) != A64C_GPR || a64_scalar_size(t) > 4u)
				continue;
			struct val v = val_reg(g, j);
			if (v.kind == V_REG) {
				norm_from_c(g, v.r[0], v.r[0], t);
			} else if (v.kind == V_STACK) {
				int r = load_gpr(g, &v, 0, A64_SCR0);
				norm_from_c(g, r, r, t);
				store_gpr(g, &v, 0, r);
			}
		}
	}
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
		/* a small negative constant: cmn of its negation (the same flags) */
		uint64_t neg = sf ? 0u - imm : ((0u - imm) & 0xFFFFFFFFULL);
		if (neg && neg < 4096u) {
			EMIT(g, a64_cmn_imm(sf, ra, (uint32_t)neg, 0));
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
	int is_add = (op == IR_OVF_ADD || op == IR_CHECK_ADD);
	if (is_add && a->kind == V_IMM && b->kind != V_IMM) {
		const struct val *tmp = a;   /* commutative: the constant second */
		a = b;
		b = tmp;
	}
	if ((is_add || op == IR_OVF_SUB || op == IR_CHECK_SUB) && (sz == 4 || sz == 8) && b->kind == V_IMM &&
	    (sf ? b->imm : (b->imm & 0xFFFFFFFFULL)) < 4096u) {
		uint32_t imm = (uint32_t)(sf ? b->imm : (b->imm & 0xFFFFFFFFULL));
		int ra = load_gpr(g, a, 0, A64_SCR0);
		EMIT(g, is_add ? a64_adds_imm(sf, A64_SCR2, ra, imm, 0) : a64_subs_imm(sf, A64_SCR2, ra, imm, 0));
		return sgn ? A64_VS : (is_add ? A64_CS : A64_CC);
	}
	int ra = load_gpr(g, a, 0, A64_SCR0);
	int rb = load_gpr(g, b, 0, A64_SCR1);

	if (op == IR_OVF_ADD || op == IR_CHECK_ADD || op == IR_OVF_SUB || op == IR_CHECK_SUB) {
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


static int same_opnd(const struct ir_opnd *x, const struct ir_opnd *y)
{
	return x->kind == y->kind && (x->kind == IRO_REG ? x->reg == y->reg : x->imm == y->imm);
}

/* check_add, check_sub or check_mul a, b right before the add, sub or mul
 * of the same operands, of 4 or 8 bytes, into a register (docs/host.md
 * §17): the operation once, into its register, and the branch to the trap
 * on its flags (adds, subs; for mul the high half against the low). 1
 * when done (g->skip_next set). */
static int fuse_check_op(struct a64_cg *g, const struct ir_block *bl, uint32_t i,
			 const struct ir_insn *in, const struct type *t)
{
	if (i + 1u >= bl->n || !t || a64_is_float(t))
		return 0;
	uint32_t sz = a64_scalar_size(t);
	if (sz != 4 && sz != 8)
		return 0;
	const struct ir_insn *nx = &bl->ins[i + 1u];
	int op = in->op == IR_CHECK_ADD ? IR_ADD : in->op == IR_CHECK_SUB ? IR_SUB : IR_MUL;
	if (nx->op != op || nx->n != 2 || nx->dst == IR_NONE)
		return 0;
	struct type *dt = rty(g, nx->dst);
	if (!dt || a64_is_float(dt) || a64_scalar_size(dt) != sz || a64_is_signed(dt) != a64_is_signed(t))
		return 0;
	const struct ir_opnd *x = &nx->a[0], *y = &nx->a[1];
	if (!(same_opnd(&in->a[0], x) && same_opnd(&in->a[1], y))) {
		if (op == IR_SUB || !(same_opnd(&in->a[0], y) && same_opnd(&in->a[1], x)))
			return 0;
	}
	struct val d = dst_val(g, nx);
	if (d.kind == V_NONE)
		return 0;
	int sf = sz == 8, sgn = a64_is_signed(t), cond;
	struct val a = val_of(g, &in->a[0], t), b = val_of(g, &in->a[1], t);
	if (op != IR_SUB && a.kind == V_IMM && b.kind != V_IMM) {
		struct val tmp = a;   /* commutative: the constant second */
		a = b;
		b = tmp;
	}
	int ra = load_gpr(g, &a, 0, A64_SCR0);
	int rd = dst_gpr(&d, 0, A64_SCR0);
	if (op != IR_MUL && b.kind == V_IMM && (sf ? b.imm : (b.imm & 0xFFFFFFFFULL)) < 4096u) {
		uint32_t imm = (uint32_t)(sf ? b.imm : (b.imm & 0xFFFFFFFFULL));
		EMIT(g, op == IR_ADD ? a64_adds_imm(sf, rd, ra, imm, 0) : a64_subs_imm(sf, rd, ra, imm, 0));
		cond = sgn ? A64_VS : op == IR_ADD ? A64_CS : A64_CC;
	} else {
		int rb = load_gpr(g, &b, 0, A64_SCR1);
		if (op == IR_ADD) {
			EMIT(g, a64_adds_reg(sf, rd, ra, rb, A64_LSL, 0));
			cond = sgn ? A64_VS : A64_CS;
		} else if (op == IR_SUB) {
			EMIT(g, a64_subs_reg(sf, rd, ra, rb, A64_LSL, 0));
			cond = sgn ? A64_VS : A64_CC;
		} else if (sf) {
			EMIT(g, sgn ? a64_smulh(A64_SCR2, ra, rb) : a64_umulh(A64_SCR2, ra, rb));
			EMIT(g, a64_mul(1, rd, ra, rb));
			if (sgn)
				EMIT(g, a64_cmp_reg(1, A64_SCR2, rd, A64_ASR, 63));
			else
				EMIT(g, a64_cmp_imm(1, A64_SCR2, 0, 0));
			cond = A64_NE;
		} else {
			/* the 64-bit product; it fits when its sign-extended (zero-
			 * extended) low half is itself; then the low half alone */
			EMIT(g, sgn ? a64_smull(rd, ra, rb) : a64_umull(rd, ra, rb));
			if (sgn) {
				EMIT(g, a64_subs_ext(1, A64_XZR, rd, rd, A64_SXTW, 0));
			} else {
				uint32_t imm13 = 0;
				if (!a64_encode_bitmask(UINT64_C(0xFFFFFFFF00000000), 1, &imm13))
					return 0;
				EMIT(g, a64_tst_imm(1, rd, imm13));
			}
			EMIT(g, a64_mov_reg(0, rd, rd));
			cond = A64_NE;
		}
	}
	a64_emit_bcond_lbl(g->C, g->fn, cond, trap_stub(g, in->aux));
	store_gpr(g, &d, 0, rd);
	g->skip_next = 1;
	return 1;
}

static void gen_check(struct a64_cg *g, const struct ir_block *bl, uint32_t i, const struct ir_insn *in)
{
	struct type *t = in->ty;
	if (!t && in->n > 0)
		t = otype(g, &in->a[0], t_uint_bits(64));

	switch (in->op) {
	case IR_CHECK_ADD:
	case IR_CHECK_SUB:
	case IR_CHECK_MUL: {
		if (fuse_check_op(g, bl, i, in, t))
			break;
		struct val a = val_of(g, &in->a[0], t);
		struct val b = val_of(g, &in->a[1], t);
		int cond = emit_ovf_cond(g, in->op, t, &a, &b);
		a64_emit_bcond_lbl(g->C, g->fn, cond, trap_stub(g, in->aux));
		break;
	}
	case IR_CHECK_DIV: {
		uint32_t sz = a64_scalar_size(t);
		int sf = (sz >= 8) ? 1 : 0;
		struct val b = val_of(g, &in->a[1], t);
		int rb = load_gpr(g, &b, 0, A64_SCR1);
		a64_emit_cbz_lbl(g->C, g->fn, sf, rb, trap_stub(g, in->aux));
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
			/* MIN / -1: the check's reason, div_zero (docs/ir.md §5) */
			a64_emit_bcond_lbl(g->C, g->fn, A64_EQ, trap_stub(g, in->aux));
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
		a64_emit_mov_imm(g->C, g->fn, sf, A64_SCR1, smin);
		EMIT(g, a64_cmp_reg(sf, ra, A64_SCR1, A64_LSL, 0));
		a64_emit_bcond_lbl(g->C, g->fn, A64_EQ, trap_stub(g, in->aux));
		break;
	}
	case IR_CHECK_SHIFT: {
		uint32_t bits = 8u * a64_scalar_size(t);
		struct type *nt = otype(g, &in->a[0], t_uint_bits(64));
		int sf = (a64_scalar_size(nt) >= 8) ? 1 : 0;
		struct val s = val_of(g, &in->a[0], nt);
		int rs = load_gpr(g, &s, 0, A64_SCR0);
		EMIT(g, a64_cmp_imm(sf, rs, bits, 0));
		a64_emit_bcond_lbl(g->C, g->fn, A64_HS, trap_stub(g, in->aux));
		break;
	}
	case IR_CHECK_LT:
	case IR_CHECK_LE: {
		struct type *ct = otype(g, &in->a[0], otype(g, &in->a[1], t_uint_bits(64)));
		int sf = (a64_scalar_size(ct) >= 8) ? 1 : 0;
		struct val a = val_of(g, &in->a[0], ct);
		struct val b = val_of(g, &in->a[1], ct);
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
		a64_emit_bcond_lbl(g->C, g->fn, cond ^ 1, trap_stub(g, in->aux));   /* AArch64 pairs a condition with its inverse */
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
		/* an unsigned value of at most 4 bytes is zero above bit 31 in its
		 * register (W-form writes; norm_from_c at the C boundary): itself */
		int zx = !fsgn && !a64_is_endian_be(ft);
		if (fs == 4) {
			if (fsgn)
				EMIT(g, a64_sxtw(rd, ra));
			else if (!zx || rd != ra)
				EMIT(g, a64_mov_reg(0, rd, ra)); /* zero-extends w -> x */
		} else if (fs == 2) {
			if (fsgn)
				EMIT(g, a64_sxth(1, rd, ra));
			else if (!zx || rd != ra)  /* zero-extended to 32 bits already (norm_gpr) */
				EMIT(g, a64_mov_reg(0, rd, ra));
		} else {
			if (fsgn)
				EMIT(g, a64_sxtb(1, rd, ra));
			else if (!zx || rd != ra)  /* zero-extended to 32 bits already (norm_gpr) */
				EMIT(g, a64_mov_reg(0, rd, ra));
		}
	} else if (ts == 4) {
		/* a normalised unsigned narrow value (norm_gpr) is its 32-bit
		 * value already, and a 32-bit one is itself */
		if (rd != ra || !(fs == 4 || (fs < 4 && !fsgn)) || a64_is_endian_be(ft))
			EMIT(g, a64_mov_reg(0, rd, ra));
	} else if (ts < 4) {
		/* widening a normalised narrow value: an unsigned one is its
		 * value zero-extended, a signed one to a signed type its value
		 * sign-extended (both to 32 bits): nothing to extend */
		if (fs < ts && (!fsgn || tsgn) && !a64_is_endian_be(ft) && !a64_is_endian_be(tt)) {
			if (rd != ra)
				EMIT(g, a64_mov_reg(0, rd, ra));
		} else {
			norm_gpr(g, rd, ra, tt);
		}
	} else {
		if (rd != ra)
			EMIT(g, a64_mov_reg(1, rd, ra));
	}

	if (a64_is_endian_be(tt) && ts > 1)
		emit_rev_bytes(g, rd, rd, ts, tsgn);

	store_gpr(g, d, 0, rd);
}

/* ---- Bounds of unsigned values (docs/host.md §17) ------------------------- */

/* The largest value of an unsigned integer type or bool; UINT64_MAX for a
 * type not tracked (signed, float, references, aggregates). */
static uint64_t ub_type_max(const struct type *t)
{
	if (!t)
		return UINT64_MAX;
	if (t->kind == TY_BOOL)
		return 1;
	if (t->kind != TY_INT || a64_is_signed(t) || a64_is_endian_be(t) || a64_is_float(t))
		return UINT64_MAX;
	uint32_t sz = a64_scalar_size(t);
	return sz >= 8 || sz == 0 ? UINT64_MAX : (UINT64_C(1) << (8u * sz)) - 1u;
}

static uint64_t ub_opnd(const struct a64_cg *g, const struct ir_opnd *o, const struct type *t)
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

/* The bound of what in computes before it is normalised to its type:
 * UINT64_MAX when nothing is known (a signed type, a wrapping sub). */
static uint64_t ub_raw(const struct a64_cg *g, const struct ir_insn *in)
{
	struct type *dt = in->dst != IR_NONE ? rty(g, in->dst) : NULL;
	if (in->op == IR_CAST && dt && dt->kind == TY_INT && a64_is_signed(dt) && a64_scalar_size(dt) == 8 &&
	    in->a[0].kind == IRO_REG) {
		/* an unsigned value as an i64: the same bits, its bound theirs */
		struct type *ft = rty(g, in->a[0].reg);
		if (ft && ft->kind == TY_INT && !a64_is_signed(ft) && !a64_is_endian_be(ft))
			return ub_opnd(g, &in->a[0], ft);
		return UINT64_MAX;
	}
	if (ub_type_max(dt) == UINT64_MAX && !(dt && dt->kind == TY_INT && !a64_is_signed(dt) &&
					       !a64_is_endian_be(dt)))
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
		if (!ft || !(ft->kind == TY_BOOL || (ft->kind == TY_INT && !a64_is_signed(ft) &&
						     !a64_is_endian_be(ft) && !a64_is_float(ft))))
			return UINT64_MAX;
		return ub_opnd(g, &in->a[0], ft);
	}
	case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE:
		return 1;
	case IR_LEN: {
		/* a capacity array's length: its prefix's bytes */
		struct type *arr = in->a[0].kind == IRO_REG ? pointee(g, &in->a[0]) : NULL;
		if (arr && arr->kind == TY_ARRAY && arr->sub == ARR_CAP) {
			uint32_t pre;
			cap_prefix(arr, &pre);
			return pre >= 8 ? UINT64_MAX : (UINT64_C(1) << (8u * pre)) - 1u;
		}
		if (arr && arr->kind == TY_ARRAY && arr->sub != ARR_CAP && !a64_is_fat(rty(g, in->a[0].reg)))
			return arr->len;
		return UINT64_MAX;
	}
	default:
		return UINT64_MAX;
	}
}

/* in's bound, a sub right after the check_sub of its operands (which
 * traps where it would wrap) the minuend's. */
static uint64_t ub_raw_at(const struct a64_cg *g, const struct ir_block *bl, uint32_t i)
{
	const struct ir_insn *in = &bl->ins[i];
	if (in->op == IR_SUB && i > 0 && bl->ins[i - 1u].op == IR_CHECK_SUB && in->n == 2 &&
	    same_opnd(&bl->ins[i - 1u].a[0], &in->a[0]) && same_opnd(&bl->ins[i - 1u].a[1], &in->a[1])) {
		struct type *dt = in->dst != IR_NONE ? rty(g, in->dst) : NULL;
		if (dt && dt->kind == TY_INT && !a64_is_signed(dt) && !a64_is_endian_be(dt))
			return ub_opnd(g, &in->a[0], dt);
	}
	return ub_raw(g, in);
}

/* Each unsigned register's bound over all its writes (a parameter: its
 * type's), to a fixed point from below; a register still growing after
 * UB_ROUNDS rounds goes to its type's largest value. An operation of a
 * narrow type whose result keeps within its type needs no normalisation
 * (the selector's uxtb and uxth). */
#define UB_ROUNDS 8
void a64_bounds(struct a64_cg *g)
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
					g->ub[d] = round >= UB_ROUNDS ? m : v;
					if (round >= UB_ROUNDS)
						top[d] = 1;
					changed = 1;
				}
			}
		if (!changed)
			break;
	}
}

/* Does in's result (of a type of fewer than 4 bytes) need normalising? */
static int needs_norm(const struct a64_cg *g, const struct ir_insn *in)
{
	if (in->dst != IR_NONE && in->dst < g->f->nregs && g->stored_only && g->stored_only[in->dst])
		return 0;   /* only a store of its size reads it */
	struct type *dt = in->dst != IR_NONE ? rty(g, in->dst) : NULL;
	uint64_t m = ub_type_max(dt);
	return m == UINT64_MAX || ub_raw(g, in) > m;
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
/* The cast to 8 bytes right after the load ld that reads its result, its
 * one use (an integer of fewer than 8 bytes, not byte-ordered), or NULL. */
static const struct ir_insn *widen_after(const struct a64_cg *g, const struct ir_insn *ld)
{
	const struct ir_block *bl = &g->f->blocks[g->cur_block];
	if (ld < bl->ins || ld >= bl->ins + bl->n || ld->dst == IR_NONE || ld->dst >= g->f->nregs ||
	    g->uses[ld->dst] != 1)
		return NULL;
	uint32_t k = (uint32_t)(ld - bl->ins);
	if (k + 1u >= bl->n || (g->comb && g->comb[g->ra.pos[g->cur_block] + k + 1u].skip))
		return NULL;
	const struct ir_insn *c = &bl->ins[k + 1u];
	if (c->op != IR_CAST || c->a[0].kind != IRO_REG || c->a[0].reg != ld->dst || c->dst == IR_NONE)
		return NULL;
	struct type *ft = rty(g, ld->dst), *tt = rty(g, c->dst);
	if (!ft || !tt || ft->kind != TY_INT || tt->kind != TY_INT || a64_is_endian_be(ft) ||
	    a64_is_endian_be(tt) || a64_scalar_size(ft) >= 8 || a64_scalar_size(tt) != 8)
		return NULL;
	return c;
}

static int emit_folded_access_ext(struct a64_cg *g, const struct ir_insn *nx, int base, int64_t off,
				  int idx, int ext, unsigned shift)
{
	g->widened = 0;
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
		int unscaled = idx < 0 && !amode_ok(sz, off, idx, shift) && sz && !(sz & (sz - 1u)) &&
			       off >= -256 && off < 256;
		if (!amode_ok(sz, off, idx, shift) && !unscaled)
			return 0;
		/* the widening cast right after it, read once: the load itself
		 * extends (ldrsw x, ldrsh x; a zero-extending one into the cast's
		 * register), the cast skipped (g->widened) */
		int wide = 0;
		const struct ir_insn *wc = widen_after(g, nx);
		if (wc && sz < 8 && !a64_is_endian_be(t)) {
			struct val wd = dst_val(g, wc);
			if (wd.kind != V_NONE) {
				d = wd;
				wide = sgn;
				g->widened = 1;
			}
		}
		int rd = dst_gpr(&d, 0, A64_SCR0);
		int32_t so = (int32_t)off;
		if (unscaled) {
			if (sz == 1)
				EMIT(g, sgn ? a64_ldursb(wide, rd, base, so) : a64_ldurb(rd, base, so));
			else if (sz == 2)
				EMIT(g, sgn ? a64_ldursh(wide, rd, base, so) : a64_ldurh(rd, base, so));
			else if (sz == 4 && wide)
				EMIT(g, a64_ldursw(rd, base, so));
			else
				EMIT(g, a64_ldur(sz == 8, rd, base, so));
		} else if (idx < 0) {
			if (sz == 1)
				EMIT(g, sgn ? a64_ldrsb_uimm(wide, rd, base, uo) : a64_ldrb_uimm(rd, base, uo));
			else if (sz == 2)
				EMIT(g, sgn ? a64_ldrsh_uimm(wide, rd, base, uo) : a64_ldrh_uimm(rd, base, uo));
			else if (sz == 4 && wide)
				EMIT(g, a64_ldrsw_uimm(rd, base, uo));
			else
				EMIT(g, a64_ldr_uimm(sz == 8, rd, base, uo));
		} else {
			if (sz == 1)
				EMIT(g, sgn ? a64_ldrsb_reg(wide, rd, base, idx, ext, sc)
					    : a64_ldrb_reg(rd, base, idx, ext, sc));
			else if (sz == 2)
				EMIT(g, sgn ? a64_ldrsh_reg(wide, rd, base, idx, ext, sc)
					    : a64_ldrh_reg(rd, base, idx, ext, sc));
			else if (sz == 4 && wide)
				EMIT(g, a64_ldrsw_reg(rd, base, idx, ext, sc));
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
		/* not through SCR0: the base is there when it was spilled (a
		 * constant's bits overwrote the address, a far frame's f32) */
		int rf = load_fp_via(g, &vv, A64_FSCR0, A64_SCR2);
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
	if (idx < 0 && !amode_ok(sz, off, idx, shift) && sz && !(sz & (sz - 1u)) && off >= -256 && off < 256) {
		int rv = vv.kind == V_IMM && !vv.imm ? A64_XZR : load_gpr(g, &vv, 0, A64_SCR2);
		int32_t so = (int32_t)off;
		EMIT(g, sz == 1 ? a64_sturb(rv, base, so) : sz == 2 ? a64_sturh(rv, base, so)
							       : a64_stur(sz == 8, rv, base, so));
		return 1;
	}
	if (!amode_ok(sz, off, idx, shift))
		return 0;
	int rv = vv.kind == V_IMM && !vv.imm ? A64_XZR : load_gpr(g, &vv, 0, A64_SCR2);   /* zero: xzr */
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

/* Can the access acc (a scalar, at most 8 bytes) take [base, #off]? */
static int access_fits(const struct a64_cg *g, const struct ir_insn *acc, uint32_t off)
{
	struct type *t = acc->op == IR_LOAD ? (acc->dst != IR_NONE ? rty(g, acc->dst) : NULL)
					    : otype(g, &acc->a[1], NULL);
	if (!t && acc->op == IR_STORE)
		t = pointee(g, &acc->a[0]);
	if (!t)
		return 0;
	enum a64_rclass c = a64_reg_class(t);
	if (c != A64C_GPR && c != A64C_F32 && c != A64C_F64)
		return 0;
	uint32_t sz = c == A64C_F32 ? 4u : c == A64C_F64 ? 8u : a64_scalar_size(t);
	return amode_ok(sz, (int64_t)off, -1, 0);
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
	if (g->comb && (g->comb[g->pos + 1u].skip || g->comb[g->pos + 1u].adist))
		return 0;   /* the element is a combined load's or a chain's (a64_combine) */
	if (e->op != IR_ELEM || e->a[1].kind != IRO_REG || e->a[1].reg != in->dst ||
	    e->a[0].kind != IRO_REG || e->a[0].reg == in->dst)
		return 0;
	const struct ir_insn *acc = fold_access_of(g, bl, i + 1u, e);
	uint32_t off = 0;
	uint32_t es = elem_layout(g, &e->a[0], &off);
	if (!acc || log2_exact(es) < 0 || !access_fits(g, acc, off))
		return 0;
	struct type *prt = otype(g, &e->a[0], NULL);
	struct val p = val_of(g, &e->a[0], prt ? prt : t_uint_bits(64));
	int rp = load_gpr(g, &p, 0, A64_SCR0);
	struct val ix = val_of(g, &in->a[0], ft);
	int ri = load_gpr(g, &ix, 0, A64_SCR1);
	if (off) {
		/* a capacity array's element: base + extended index, the access at
		 * the prefix's offset */
		EMIT(g, a64_add_ext(1, A64_SCR0, rp, ri, A64_UXTW, (unsigned)log2_exact(es)));
		if (!emit_folded_access(g, acc, A64_SCR0, (int64_t)off, -1, 0))
			return 0;   /* cannot happen: access_fits */
	} else if (!emit_folded_access_ext(g, acc, rp, 0, ri, A64_UXTW, (unsigned)log2_exact(es))) {
		return 0;
	}
	g->skip_next = 2 + g->widened;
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
	if (a64_is_float(dt) || in->a[0].kind != IRO_REG || i + 1u >= bl->n || g->uses[in->dst] != 1)
		return 0;
	/* a narrow type: only where neither the shift nor what reads it needs
	 * normalising (their results keep within the type, a64_bounds) */
	int narrow = sz < 4;
	if (narrow && (a64_is_signed(dt) || needs_norm(g, in) || needs_norm(g, &bl->ins[i + 1u])))
		return 0;
	int sf = sz >= 8;
	uint32_t wbits = sf ? 64u : 32u, sh = (uint32_t)in->a[1].imm;
	if (in->a[1].imm <= 0 || sh >= wbits)
		return 0;
	int left = in->op == IR_SHL, sgn = a64_is_signed(dt);
	const struct ir_insn *nx = &bl->ins[i + 1u];
	/* ubfx / sbfx: (x >> lsb) & ((1 << w) - 1), or (x << shl_k) >> shr_k */
	if (!left && !narrow && nx->op == IR_AND && nx->n == 2 && nx->dst != IR_NONE && rty(g, nx->dst) == dt) {
		int at0 = nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst;
		int at1 = nx->a[1].kind == IRO_REG && nx->a[1].reg == in->dst;
		const struct ir_opnd *mo = at0 ? &nx->a[1] : at1 ? &nx->a[0] : NULL;
		if (at0 != at1 && mo && mo->kind == IRO_IMM) {
			uint64_t m = sf ? (uint64_t)mo->imm : ((uint64_t)mo->imm & 0xFFFFFFFFULL);
			if (m != 0 && (m & (m + 1u)) == 0) {
				unsigned width = (unsigned)__builtin_popcountll(m);
				if (width >= 1u && sh + width <= wbits) {
					struct val d = dst_val(g, nx);
					if (d.kind != V_NONE) {
						struct val sv = val_of(g, &in->a[0], dt);
						int rs = load_gpr(g, &sv, 0, A64_SCR0);
						int rd = dst_gpr(&d, 0, A64_SCR0);
						EMIT(g, a64_ubfx(sf, rd, rs, sh, width));
						store_gpr(g, &d, 0, rd);
					}
					g->skip_next = 1;
					return 1;
				}
			}
		}
	}
	if (left && !narrow && nx->op == IR_SHR && nx->n == 2 && nx->dst != IR_NONE && rty(g, nx->dst) == dt &&
	    nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst && nx->a[1].kind == IRO_IMM) {
		int64_t shr_i = nx->a[1].imm;
		if (shr_i >= (int64_t)sh && (uint64_t)shr_i < wbits) {
			unsigned shr_k = (unsigned)shr_i;
			unsigned lsb = shr_k - sh;
			unsigned width = wbits - shr_k;
			if (width >= 1u && lsb + width <= wbits) {
				struct val d = dst_val(g, nx);
				if (d.kind != V_NONE) {
					struct val sv = val_of(g, &in->a[0], dt);
					int rs = load_gpr(g, &sv, 0, A64_SCR0);
					int rd = dst_gpr(&d, 0, A64_SCR0);
					EMIT(g, sgn ? a64_sbfx(sf, rd, rs, lsb, width)
						    : a64_ubfx(sf, rd, rs, lsb, width));
					store_gpr(g, &d, 0, rd);
				}
				g->skip_next = 1;
				return 1;
			}
		}
	}
	/* rotate or funnel shift (extr): shl hi, k; shr lo, W - k; or (either order, unsigned) */
	if (!sgn && !narrow && i + 2u < bl->n && (nx->op == IR_SHL || nx->op == IR_SHR) && nx->op != in->op &&
	    nx->a[0].kind == IRO_REG && nx->a[0].reg != in->dst && nx->a[1].kind == IRO_IMM &&
	    nx->a[1].imm == (int64_t)(wbits - sh) && nx->dst != IR_NONE && nx->dst != in->a[0].reg &&
	    nx->dst != nx->a[0].reg && g->uses[nx->dst] == 1 && rty(g, nx->dst) == dt) {
		const struct ir_insn *o = &bl->ins[i + 2u];
		if ((o->op == IR_OR || o->op == IR_XOR || o->op == IR_ADD) && o->n == 2 &&
		    o->a[0].kind == IRO_REG && o->a[1].kind == IRO_REG && o->dst != IR_NONE &&
		    rty(g, o->dst) == dt &&
		    ((o->a[0].reg == in->dst && o->a[1].reg == nx->dst) ||
		     (o->a[0].reg == nx->dst && o->a[1].reg == in->dst))) {
			unsigned rot = left ? wbits - sh : sh;
			int same = nx->a[0].reg == in->a[0].reg;
			/* read once by the and, or or xor after it: its rotated operand */
			const struct ir_insn *u = same && i + 3u < bl->n ? &bl->ins[i + 3u] : NULL;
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
				if (same) {
					struct val a = val_of(g, &in->a[0], dt);
					int ra = load_gpr(g, &a, 0, A64_SCR0);
					int rd = dst_gpr(&d, 0, A64_SCR0);
					EMIT(g, a64_ror_imm(sf, rd, ra, rot));
					store_gpr(g, &d, 0, rd);
				} else {
					/* (hi << (W - rot)) | (lo >> rot) -> extr rd, hi, lo, #rot */
					const struct ir_opnd *hi_op = left ? &in->a[0] : &nx->a[0];
					const struct ir_opnd *lo_op = left ? &nx->a[0] : &in->a[0];
					struct val hv = val_of(g, hi_op, dt), lv = val_of(g, lo_op, dt);
					int rhi = load_gpr(g, &hv, 0, A64_SCR0);
					int rlo = load_gpr(g, &lv, 0, A64_SCR1);
					int rd = dst_gpr(&d, 0, A64_SCR0);
					EMIT(g, a64_extr(sf, rd, rhi, rlo, rot));
					store_gpr(g, &d, 0, rd);
				}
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

/* ---- Byte loads combined (docs/host.md §17) ------------------------------ */

/* The instruction of block bl before index i that last writes r, or -1. */
static int def_before(const struct ir_block *bl, uint32_t i, uint32_t r)
{
	for (uint32_t k = i; k-- > 0;)
		if (bl->ins[k].dst == r)
			return (int)k;
	return -1;
}

/* Is reg r written in bl between (lo, hi)? */
static int written_between(const struct ir_block *bl, uint32_t lo, uint32_t hi, uint32_t r)
{
	for (uint32_t k = lo + 1u; k < hi; k++)
		if (bl->ins[k].dst == r)
			return 1;
	return 0;
}

#define COMB_MAX_LEAVES 8
#define COMB_MAX_NODES 32

/* One leaf of an or-tree: (u8 load of elem P, I) as T, shifted left by
 * sh; I an immediate or a register plus an immediate (k). */
struct comb_leaf {
	uint32_t load, cast, shl, elem, add;   /* instruction indices (UINT32_MAX: none) */
	uint32_t p;                       /* the array's register */
	int idx_reg;                      /* the index's register, or -1 */
	int64_t k;                        /* the byte offset beside it */
	uint32_t sh;
};

static int comb_leaf_of(const struct a64_cg *g, const struct ir_block *bl, uint32_t root,
			uint32_t user, uint32_t r, struct comb_leaf *lf)
{
	int d = def_before(bl, user, r);
	if (d < 0 || g->uses[r] != 1)
		return 0;
	const struct ir_insn *in = &bl->ins[d];
	lf->shl = UINT32_MAX;
	lf->add = UINT32_MAX;
	lf->sh = 0;
	if (in->op == IR_SHL && in->a[1].kind == IRO_IMM && in->a[0].kind == IRO_REG && in->a[1].imm > 0 &&
	    in->a[1].imm < 64) {
		lf->shl = (uint32_t)d;
		lf->sh = (uint32_t)in->a[1].imm;
		r = in->a[0].reg;
		d = def_before(bl, (uint32_t)d, r);
		if (d < 0 || g->uses[r] != 1)
			return 0;
		in = &bl->ins[d];
	}
	if (in->op != IR_CAST || in->a[0].kind != IRO_REG)
		return 0;
	struct type *ft = rty(g, in->a[0].reg), *tt = rty(g, in->dst);
	if (!ft || ft->kind != TY_INT || a64_is_signed(ft) || a64_scalar_size(ft) != 1 || !tt ||
	    tt->kind != TY_INT || a64_is_signed(tt) || a64_is_endian_be(tt))
		return 0;
	lf->cast = (uint32_t)d;
	r = in->a[0].reg;
	d = def_before(bl, (uint32_t)d, r);
	if (d < 0 || g->uses[r] != 1)
		return 0;
	in = &bl->ins[d];
	if (in->op != IR_LOAD || in->a[0].kind != IRO_REG || (in->space != IRS_RAM && in->space != IRS_FLASH &&
								  in->space != IRS_NONE))
		return 0;
	lf->load = (uint32_t)d;
	r = in->a[0].reg;
	d = def_before(bl, (uint32_t)d, r);
	if (d < 0 || g->uses[r] != 1)
		return 0;
	in = &bl->ins[d];
	if (in->op != IR_ELEM || in->a[0].kind != IRO_REG)
		return 0;
	uint32_t off = 0, es = elem_layout(g, &in->a[0], &off);
	if (es != 1)
		return 0;
	lf->elem = (uint32_t)d;
	lf->p = in->a[0].reg;
	if (in->a[1].kind == IRO_IMM) {
		lf->idx_reg = -1;
		lf->k = (int64_t)off + in->a[1].imm;
		return 1;
	}
	/* a register index: itself, or an add of a register and an immediate
	 * in this block whose register is not written before the root */
	uint32_t x = in->a[1].reg;
	int xd = def_before(bl, (uint32_t)d, x);
	lf->idx_reg = (int)x;
	lf->k = (int64_t)off;
	if (xd >= 0 && bl->ins[xd].op == IR_ADD && bl->ins[xd].a[0].kind == IRO_REG &&
	    bl->ins[xd].a[1].kind == IRO_IMM && bl->ins[xd].a[1].imm >= 0 && bl->ins[xd].a[1].imm < 4096 &&
	    !written_between(bl, (uint32_t)xd, root, bl->ins[xd].a[0].reg)) {
		lf->idx_reg = (int)bl->ins[xd].a[0].reg;
		lf->k += bl->ins[xd].a[1].imm;
		if (g->uses[x] == 1)
			lf->add = (uint32_t)xd;   /* the element's alone: it goes too */
	} else if (written_between(bl, (uint32_t)d, root, x)) {
		return 0;
	}
	return 1;
}

/* ---- Addresses as chains (docs/host.md §17) ------------------------------ */

#define ACHAIN_MAX 8

/* An address as a chain: base register p, plus index register idx (or
 * -1) times es, plus k; the address instructions it replaces. */
struct achain {
	uint32_t p;
	int32_t idx;
	uint32_t es;
	int64_t k;
	uint32_t n, at[ACHAIN_MAX];
	uint32_t shared;   /* the index into at of an address read by others too (last), or UINT32_MAX */
};

/* One address instruction ad (a field, a payload, an element) added to
 * ch, whose base becomes ad's operand: 0 when ad is none of those or adds
 * a second index. */
static int achain_step(const struct a64_cg *g, const struct ir_insn *ad, struct achain *ch)
{
	if (ad->n < 1 || ad->a[0].kind != IRO_REG || ad->a[0].reg >= g->f->nregs ||
	    ad->sret != IR_NONE)
		return 0;
	if (ad->op == IR_FIELD || ad->op == IR_PAYLOAD) {
		struct type *pt = pointee(g, &ad->a[0]);
		if (!pt)
			return 0;
		ch->k += (int64_t)ir_field_offset(pt, ad);
	} else if (ad->op == IR_ELEM && ad->n == 2 && ad->a[1].kind == IRO_IMM) {
		uint32_t pre = 0, es = elem_layout(g, &ad->a[0], &pre);
		ch->k += (int64_t)pre + ad->a[1].imm * (int64_t)es;
	} else if (ad->op == IR_ELEM && ad->n == 2 && ad->a[1].kind == IRO_REG && ch->idx < 0 &&
		   ad->a[1].reg < g->f->nregs) {
		struct type *it = rty(g, ad->a[1].reg);
		if (!it || a64_reg_class(it) != A64C_GPR || a64_scalar_size(it) != 8)
			return 0;
		uint32_t pre = 0, es = elem_layout(g, &ad->a[0], &pre);
		if (!es || es >= (1u << 16))
			return 0;
		ch->idx = (int32_t)ad->a[1].reg;
		ch->es = es;
		ch->k += (int64_t)pre;
	} else {
		return 0;
	}
	ch->p = ad->a[0].reg;
	return 1;
}

/* The address in register r, read at instruction i of bl (linear position
 * bpos + i), as a chain of the block's address instructions each of which
 * computes the next one's operand for it alone; the registers the chain
 * ends at (its base, its index) hold the same values at i. The chain's
 * length (0: r is no such address). */
static uint32_t addr_chain(const struct a64_cg *g, const struct ir_block *bl, uint32_t bpos, uint32_t i,
			   uint32_t r, const uint32_t *ndef, const uint8_t *pinned, struct achain *ch)
{
	ch->n = 0;
	ch->idx = -1;
	ch->es = 0;
	ch->k = 0;
	ch->p = r;
	ch->shared = UINT32_MAX;
	uint32_t at = i;
	while (ch->n < ACHAIN_MAX) {
		if (r >= g->f->nregs)
			break;
		/* an address others read too, written once (ndef given): the
		 * chain's last, a constant offset */
		int shared = g->uses[r] != 1;
		if ((shared && (!ndef || ndef[r] != 1)) || (pinned && pinned[r]))
			break;
		int d = def_before(bl, at, r);
		if (d < 0)
			break;
		if (g->comb && (g->comb[bpos + d].skip || g->comb[bpos + d].root || g->comb[bpos + d].adist))
			break;
		struct achain nx = *ch;
		if (!achain_step(g, &bl->ins[d], &nx) || (shared && nx.idx != ch->idx))
			break;
		/* the new base keeps its value up to the read, and so does an
		 * index from the element that reads it on */
		if (written_between(bl, (uint32_t)d, i, nx.p) ||
		    (nx.idx >= 0 && ch->idx < 0 && written_between(bl, (uint32_t)d, i, (uint32_t)nx.idx)))
			break;
		nx.at[nx.n++] = (uint32_t)d;
		*ch = nx;
		if (shared) {
			ch->shared = ch->n - 1u;
			break;
		}
		r = ch->p;
		at = (uint32_t)d;
	}
	return ch->n;
}

/* The chain ch read at instruction i (linear position bpos + i): its
 * address instructions skipped, i reading its base, index and offset
 * (addr: i is an address instruction, the address computed into its
 * register). */
static void comb_mark(struct a64_cg *g, uint32_t bpos, const struct achain *ch, uint32_t i, int addr)
{
	if (!g->comb) {
		uint32_t tot = 1;
		for (uint32_t k = 0; k < g->f->nblocks; k++)
			tot += g->f->blocks[k].n;
		g->comb = arena_alloc(g->C->a, (tot + 1) * sizeof *g->comb);
		memset(g->comb, 0, (tot + 1) * sizeof *g->comb);
	}
	for (uint32_t k = 0; k < ch->n; k++)
		if (k != ch->shared)
			g->comb[bpos + ch->at[k]].skip = 1;
	struct a64_comb *c = &g->comb[bpos + i];
	c->adist = 1;
	c->addr = (uint8_t)addr;
	c->p = ch->p;
	c->idx = ch->idx;
	c->es = ch->es;
	c->k = ch->k;
}

/* An or of byte loads (b[k] | b[k+1] << 8 | …, or the bytes the other way
 * round) whose result is read by no other or: one load of 2, 4 or 8
 * bytes at its root, reversed for the big-endian order (rev). Marks the
 * loads, casts, shifts, element addresses and inner ors it replaces; no
 * store, call or intrinsic may be between its first load and its root. */
void a64_combine(struct a64_cg *g)
{
	const struct ir_func *f = g->f;
	g->comb = NULL;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t i = 0; i < bl->n; i++) {
			const struct ir_insn *in = &bl->ins[i];
			if (in->op != IR_OR || in->dst == IR_NONE || in->n != 2)
				continue;
			struct type *dt = rty(g, in->dst);
			if (!dt || dt->kind != TY_INT || a64_is_signed(dt) || a64_is_endian_be(dt) ||
			    a64_scalar_size(dt) < 2)
				continue;
			/* the root: no or right after reads it (it would be the root) */
			if (g->uses[in->dst] == 1 && i + 1u < bl->n && bl->ins[i + 1u].op == IR_OR)
				continue;
			uint32_t stack[COMB_MAX_NODES], ns = 0, nodes[COMB_MAX_NODES], nn = 0;
			struct comb_leaf lv[COMB_MAX_LEAVES];
			uint32_t nl = 0;
			int bad = 0;
			stack[ns++] = i;
			while (ns && !bad) {
				uint32_t o = stack[--ns];
				nodes[nn++] = o;
				for (uint32_t k = 0; k < 2 && !bad; k++) {
					const struct ir_opnd *op = &bl->ins[o].a[k];
					if (op->kind != IRO_REG) {
						bad = 1;
						break;
					}
					int d = def_before(bl, o, op->reg);
					if (d >= 0 && bl->ins[d].op == IR_OR && g->uses[op->reg] == 1 &&
					    rty(g, op->reg) == dt && nn + ns < COMB_MAX_NODES) {
						stack[ns++] = (uint32_t)d;
						continue;
					}
					if (nl == COMB_MAX_LEAVES || !comb_leaf_of(g, bl, i, o, op->reg, &lv[nl])) {
						bad = 1;
						break;
					}
					nl++;
				}
			}
			if (bad || (nl != 2 && nl != 4 && nl != 8) || nl > a64_scalar_size(dt))
				continue;
			/* one array, one index register, the offsets k0 .. k0 + n − 1 */
			int64_t k0 = lv[0].k;
			for (uint32_t j = 1; j < nl; j++)
				if (lv[j].k < k0)
					k0 = lv[j].k;
			uint32_t seen = 0;
			int le = 1, be = 1;
			for (uint32_t j = 0; j < nl && !bad; j++) {
				int64_t at = lv[j].k - k0;
				if (lv[j].p != lv[0].p || lv[j].idx_reg != lv[0].idx_reg || at < 0 || at >= (int64_t)nl ||
				    (seen >> at) & 1u)
					bad = 1;
				else
					seen |= 1u << at;
				if (lv[j].sh != 8u * (uint32_t)at)
					le = 0;
				if (lv[j].sh != 8u * (nl - 1u - (uint32_t)at))
					be = 0;
			}
			if (bad || !(le || be) || k0 < 0)
				continue;
			/* nothing writes memory between the first load and the root,
			 * nor the array's or the index's register */
			uint32_t first = i;
			for (uint32_t j = 0; j < nl; j++) {
				uint32_t lo = lv[j].elem;
				if (lo < first)
					first = lo;
			}
			for (uint32_t k = first; k < i && !bad; k++) {
				int op = bl->ins[k].op;
				if (op == IR_STORE || op == IR_CALL || op == IR_INTRINSIC || op == IR_MEMCPY ||
				    op == IR_FILL || op == IR_SET_LEN || op == IR_SET_TAG || op == IR_FIELD_RMW ||
				    op == IR_ISR_ENTER)
					bad = 1;
				if (bl->ins[k].dst == lv[0].p ||
				    (lv[0].idx_reg >= 0 && bl->ins[k].dst == (uint32_t)lv[0].idx_reg))
					bad = 1;
			}
			if (bad)
				continue;
			uint32_t base = 1, tot = 1;   /* the allocator's positions */
			for (uint32_t k = 0; k < f->nblocks; k++) {
				if (k == b)
					base = tot;
				tot += f->blocks[k].n;
			}
			if (!g->comb) {
				g->comb = arena_alloc(g->C->a, (tot + 1) * sizeof *g->comb);
				memset(g->comb, 0, (tot + 1) * sizeof *g->comb);
			}
			for (uint32_t j = 0; j < nl; j++) {
				g->comb[base + lv[j].load].skip = 1;
				g->comb[base + lv[j].cast].skip = 1;
				g->comb[base + lv[j].elem].skip = 1;
				if (lv[j].shl != UINT32_MAX)
					g->comb[base + lv[j].shl].skip = 1;
				if (lv[j].add != UINT32_MAX)
					g->comb[base + lv[j].add].skip = 1;
			}
			for (uint32_t j = 1; j < nn; j++)
				g->comb[base + nodes[j]].skip = 1;
			struct a64_comb *c = &g->comb[base + i];
			c->root = 1;
			c->n = (uint8_t)nl;
			c->be = (uint8_t)(!le);
			c->p = lv[0].p;
			c->idx = lv[0].idx_reg;
			c->k = k0;
		}
	}
	/* Combined byte stores (parity with x64_ra.c): 2, 4 or 8 consecutive byte
	 * stores of one value's shifted bytes (LE or BE) into one u8 array ->
	 * one strh/str (+ rev16/rev for BE). Skipped under --check-roots. */
	if (!g->C->check_roots) {
		uint32_t bpos = 1, tot_all = 1;
		for (uint32_t k = 0; k < f->nblocks; k++)
			tot_all += f->blocks[k].n;
		for (uint32_t b = 0; b < f->nblocks; bpos += f->blocks[b].n, b++) {
			const struct ir_block *bl = &f->blocks[b];
			for (uint32_t ri = bl->n; ri-- > 0;) {
				const struct ir_insn *st0 = &bl->ins[ri];
				if (st0->op != IR_STORE || st0->space == IRS_IO ||
				    st0->a[0].kind != IRO_REG || st0->a[1].kind != IRO_REG)
					continue;
				if (g->comb && (g->comb[bpos + ri].skip || g->comb[bpos + ri].root))
					continue;
				struct type *st0t = rty(g, st0->a[1].reg);
				if (!st0t || st0t->kind != TY_INT || a64_scalar_size(st0t) != 1)
					continue;
				uint32_t skip[64], nskip = 0, need[64], nneed = 0;
				uint32_t nst = 0, v = IR_NONE, base_r = IR_NONE;
				int32_t idx_r = -1;
				int64_t cc[8];
				uint32_t sh[8];
				uint32_t lo = ri, deep = ri;
				int ok = 1;
				for (uint32_t q = ri + 1u; q-- > 0;) {
					const struct ir_insn *in = &bl->ins[q];
					if (g->comb && (g->comb[bpos + q].skip || g->comb[bpos + q].root)) {
						lo = q + 1u;
						break;
					}
					int needed = 0;
					for (uint32_t k = 0; k < nneed && !needed; k++)
						needed = in->dst != IR_NONE && in->dst == need[k];
					if (in->op == IR_STORE && in->space != IRS_IO &&
					    in->a[0].kind == IRO_REG && in->a[1].kind == IRO_REG &&
					    rty(g, in->a[1].reg) && rty(g, in->a[1].reg)->kind == TY_INT &&
					    a64_scalar_size(rty(g, in->a[1].reg)) == 1 && nst < 8u) {
						uint32_t e = in->a[0].reg, w = in->a[1].reg;
						int de = def_before(bl, q, e), dw = def_before(bl, q, w);
						if (de < 0 || dw < 0 || g->uses[e] != 1 || g->uses[w] != 1) {
							lo = q + 1u;
							break;
						}
						const struct ir_insn *el = &bl->ins[de], *ca = &bl->ins[dw];
						uint32_t es_off = 0;
						if (el->op != IR_ELEM || el->a[0].kind != IRO_REG ||
						    elem_layout(g, &el->a[0], &es_off) != 1 || es_off != 0) {
							lo = q + 1u;
							break;
						}
						if (ca->op != IR_CAST || ca->a[0].kind != IRO_REG) {
							lo = q + 1u;
							break;
						}
						/* A different word can immediately precede the run. Only
						 * skip its shift and index if this store joins the run. */
						uint32_t pending = nskip;
						uint32_t vv = ca->a[0].reg, k8 = 0;
						int ds = def_before(bl, (uint32_t)dw, vv);
						if (ds >= 0 && bl->ins[ds].op == IR_SHR && g->uses[vv] == 1 &&
						    bl->ins[ds].a[0].kind == IRO_REG && bl->ins[ds].a[1].kind == IRO_IMM &&
						    bl->ins[ds].a[1].imm >= 0 && bl->ins[ds].a[1].imm < 64 &&
						    (bl->ins[ds].a[1].imm & 7) == 0 && nskip + 4u < 64u && nneed + 4u < 64u) {
							k8 = (uint32_t)bl->ins[ds].a[1].imm;
							skip[pending++] = (uint32_t)ds;
							need[nneed++] = vv;
							if ((uint32_t)ds < deep)
								deep = (uint32_t)ds;
							vv = bl->ins[ds].a[0].reg;
						}
						int32_t ix = -1;
						int64_t cval = 0;
						if (el->a[1].kind == IRO_IMM) {
							cval = el->a[1].imm;
						} else if (el->a[1].kind == IRO_REG) {
							uint32_t r = el->a[1].reg;
							int lim = de;
							for (int hop = 0; hop < 2; hop++) {
								int da = def_before(bl, (uint32_t)lim, r);
								if (da < 0)
									break;
								const struct ir_insn *ad = &bl->ins[da];
								if (ad->op != IR_ADD || ad->a[0].kind != IRO_REG ||
								    ad->a[1].kind != IRO_IMM)
									break;
								if (hop == 0 && g->uses[r] == 1 && pending + 4u < 64u && nneed + 4u < 64u) {
									skip[pending++] = (uint32_t)da;
									need[nneed++] = r;
								}
								cval += ad->a[1].imm;
								lim = da;
								if ((uint32_t)da < deep)
									deep = (uint32_t)da;
								r = ad->a[0].reg;
							}
							ix = (int32_t)r;
						} else {
							lo = q + 1u;
							break;
						}
						if (nst == 0) {
							v = vv;
							base_r = el->a[0].reg;
							idx_r = ix;
						} else if (vv != v || el->a[0].reg != base_r || ix != idx_r) {
							lo = q + 1u;
							break;
						}
						nskip = pending;
						if (nskip + 4u >= 64u || nneed + 4u >= 64u) {
							ok = 0;
							break;
						}
						cc[nst] = cval;
						sh[nst] = k8;
						nst++;
						if (q != ri)
							skip[nskip++] = q;
						skip[nskip++] = (uint32_t)dw;
						skip[nskip++] = (uint32_t)de;
						need[nneed++] = w;
						need[nneed++] = e;
						if ((uint32_t)dw < deep)
							deep = (uint32_t)dw;
						if ((uint32_t)de < deep)
							deep = (uint32_t)de;
						lo = q;
						if (nst == 8u)
							break;
						continue;
					}
					if (needed)
						continue;
					int op = in->op;
					if (op == IR_STORE || op == IR_LOAD || op == IR_CALL || op == IR_INTRINSIC ||
					    op == IR_MEMCPY || op == IR_FILL || op == IR_SET_LEN || op == IR_SET_TAG ||
					    op == IR_FIELD_RMW || op == IR_ISR_ENTER || op == IR_TRAP ||
					    (op >= IR_CHECK_ADD && op <= IR_CHECK_LE)) {
						lo = q + 1u;
						break;
					}
					if (in->dst != IR_NONE && nst &&
					    (in->dst == v || in->dst == base_r ||
					     (idx_r >= 0 && in->dst == (uint32_t)idx_r))) {
						lo = q + 1u;
						break;
					}
				}
				if (!ok || (nst != 2u && nst != 4u && nst != 8u) || v >= f->nregs || base_r >= f->nregs)
					continue;
				struct type *vt = rty(g, v);
				if (!vt || a64_is_float(vt) || a64_reg_class(vt) != A64C_GPR ||
				    a64_is_endian_be(vt) || a64_scalar_size(vt) < nst)
					continue;
				int64_t c0 = cc[0];
				for (uint32_t k = 1; k < nst; k++)
					if (cc[k] < c0)
						c0 = cc[k];
				int le = 1, be = 1;
				uint32_t seen = 0;
				for (uint32_t k = 0; k < nst; k++) {
					int64_t j = cc[k] - c0;
					if (j < 0 || j >= (int64_t)nst || ((seen >> j) & 1u)) {
						le = be = 0;
						break;
					}
					seen |= 1u << j;
					le &= sh[k] == 8u * (uint32_t)j;
					be &= sh[k] == 8u * (nst - 1u - (uint32_t)j);
				}
				if ((!le && !be) || c0 < 0 || c0 > INT32_MAX / 2)
					continue;
				uint32_t from = lo < deep ? lo : deep, vfrom = lo;
				for (uint32_t q = 0; q < nskip; q++) {
					if (skip[q] < from)
						from = skip[q];
					if ((bl->ins[skip[q]].op == IR_SHR || bl->ins[skip[q]].op == IR_CAST) &&
					    skip[q] < vfrom)
						vfrom = skip[q];
				}
				for (uint32_t q = from; q <= ri && ok; q++) {
					const struct ir_insn *in = &bl->ins[q];
					if (in->dst != IR_NONE &&
					    (in->dst == base_r || (idx_r >= 0 && in->dst == (uint32_t)idx_r) ||
					     (in->dst == v && q >= vfrom)))
						ok = 0;
				}
				if (!ok)
					continue;
				if (!g->comb) {
					g->comb = arena_alloc(g->C->a, (tot_all + 1) * sizeof *g->comb);
					memset(g->comb, 0, (tot_all + 1) * sizeof *g->comb);
				}
				for (uint32_t q = 0; q < nskip; q++)
					g->comb[bpos + skip[q]].skip = 1;
				struct a64_comb *c = &g->comb[bpos + ri];
				c->root = 1;
				c->is_store = 1;
				c->n = (uint8_t)nst;
				c->be = (uint8_t)(!le);
				c->p = base_r;
				c->val = v;
				c->idx = idx_r;
				c->k = c0;
			}
		}
	}
	/* Addresses as chains (docs/host.md §17): an access whose address is
	 * a field's, a payload's or an element's of an address its block
	 * computes for it alone (and so on, ACHAIN_MAX deep): one base
	 * register, at most one index register scaled by its element's size,
	 * and the offsets summed, the address instructions skipped. An access
	 * whose address is the instruction right before it, alone, the
	 * selector folds itself. The chain may end at an address at a
	 * constant offset that other instructions read too (written once):
	 * skipped when every read of it is such a chain's. */
	uint32_t tot = 1;
	for (uint32_t b = 0; b < f->nblocks; b++)
		tot += f->blocks[b].n;
	uint32_t *ndef = arena_alloc(g->C->a, (f->nregs + 1) * sizeof *ndef);
	uint32_t *cons = arena_alloc(g->C->a, (tot + 1) * sizeof *cons);
	uint8_t *pinned = arena_alloc(g->C->a, f->nregs + 1);
	memset(pinned, 0, f->nregs + 1);
	memset(ndef, 0, (f->nregs + 1) * sizeof *ndef);
	memset(cons, 0, (tot + 1) * sizeof *cons);
	for (uint32_t p = 0; p < f->nparams && p < f->nregs; p++)
		ndef[p] = 1;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (f->blocks[b].ins[i].dst < f->nregs)
				ndef[f->blocks[b].ins[i].dst]++;
	uint32_t base = 1;
	for (uint32_t b = 0; b < f->nblocks; base += f->blocks[b].n, b++) {
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t i = 1; i < bl->n; i++) {
			const struct ir_insn *in = &bl->ins[i];
			if ((in->op != IR_LOAD && in->op != IR_STORE) || in->a[0].kind != IRO_REG ||
			    in->space == IRS_IO || (in->op == IR_STORE && g->C->check_roots) ||
			    in->a[0].reg >= f->nregs)
				continue;
			if (g->comb && (g->comb[base + i].skip || g->comb[base + i].root))
				continue;
			struct type *vt = in->op == IR_LOAD ? (in->dst != IR_NONE ? rty(g, in->dst) : NULL)
							    : otype(g, &in->a[1], NULL);
			enum a64_rclass vc = vt ? a64_reg_class(vt) : A64C_NONE;
			if (vc != A64C_GPR && vc != A64C_PAIR && vc != A64C_F32 && vc != A64C_F64)
				continue;
			struct achain ch;
			if (!addr_chain(g, bl, base, i, in->a[0].reg, ndef, NULL, &ch))
				continue;
			/* one address instruction right before: the selector's fold */
			if (ch.n == 1 && ch.at[0] + 1u == i && ch.shared == UINT32_MAX)
				continue;
			if (ch.k < 0 || ch.k >= 32760)
				continue;
			comb_mark(g, base, &ch, i, 0);
			if (ch.shared != UINT32_MAX)
				cons[base + ch.at[ch.shared]]++;
			/* its base and index stay what the block computes */
			pinned[ch.p] = 1;
			if (ch.idx >= 0)
				pinned[ch.idx] = 1;
		}
	}
	/* the shared addresses every read of which a chain took */
	base = 1;
	for (uint32_t b = 0; b < f->nblocks; base += f->blocks[b].n, b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			uint32_t d = f->blocks[b].ins[i].dst;
			if (cons[base + i] && d < f->nregs && cons[base + i] == g->uses[d] && !pinned[d])
				g->comb[base + i].skip = 1;
		}
	/* an address instruction whose base is such a chain (its address
	 * read twice, or by no access): the whole address at once */
	base = 1;
	for (uint32_t b = 0; b < f->nblocks; base += f->blocks[b].n, b++) {
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t i = 1; i < bl->n; i++) {
			const struct ir_insn *in = &bl->ins[i];
			if (in->op != IR_FIELD && in->op != IR_PAYLOAD && in->op != IR_ELEM)
				continue;
			if (in->dst == IR_NONE || in->dst >= f->nregs || in->n < 1 ||
			    in->a[0].kind != IRO_REG || in->a[0].reg >= f->nregs ||
			    a64_reg_class(rty(g, in->dst)) != A64C_GPR)
				continue;
			if (g->comb && (g->comb[base + i].skip || g->comb[base + i].root ||
					g->comb[base + i].adist))
				continue;
			struct achain ch;
			if (!addr_chain(g, bl, base, i, in->a[0].reg, NULL, pinned, &ch))
				continue;
			struct achain all = ch;
			if (!achain_step(g, in, &all) || all.k < 0 || all.k >= (1 << 24))
				continue;
			all.p = ch.p;   /* the step's base is the chain's own */
			comb_mark(g, base, &all, i, 1);
		}
	}
}

/* A register for the operand o of type t: its own, a loop's for its
 * constant, or the constant made in scratch. */
static int opnd_gpr(struct a64_cg *g, const struct ir_opnd *o, struct type *t, int scratch)
{
	struct val v = val_of(g, o, t);
	if (v.kind == V_IMM)
		return const_reg(g, v.imm, scratch);
	return load_gpr(g, &v, 0, scratch);
}

/* A multiply (in, at i) of 4 or 8 bytes read once, by the add or sub
 * right after it (as its subtrahend): one madd or msub into the add's
 * register (round 3: a remainder's n - q × d, respond's digits). Not a
 * multiply by 2^k or 2^k ± 1, which is a shift or a shifted add. */
static int fuse_madd(struct a64_cg *g, const struct ir_block *bl, uint32_t i, const struct ir_insn *in,
		     struct type *dt)
{
	uint32_t sz = a64_scalar_size(dt);
	if (!int_plain(dt) || (sz != 4 && sz != 8) || in->n != 2 || in->dst == IR_NONE ||
	    in->dst >= g->f->nregs || g->uses[in->dst] != 1 || i + 1u >= bl->n ||
	    (g->comb && (g->comb[g->pos + 1u].skip || g->comb[g->pos + 1u].adist)))
		return 0;
	for (int k = 0; k < 2; k++)
		if (in->a[k].kind == IRO_IMM) {
			uint64_t v = (uint64_t)in->a[k].imm & (sz == 8 ? ~UINT64_C(0) : 0xFFFFFFFFu);
			if (v < 2u || !(v & (v - 1u)) || !((v - 1u) & (v - 2u)) || !((v + 1u) & v))
				return 0;
		}
	if (in->a[0].kind == IRO_IMM && in->a[1].kind == IRO_IMM)
		return 0;
	const struct ir_insn *nx = &bl->ins[i + 1u];
	if ((nx->op != IR_ADD && nx->op != IR_SUB) || nx->n != 2 || nx->dst == IR_NONE ||
	    nx->dst >= g->f->nregs || rty(g, nx->dst) != dt)
		return 0;
	int m0 = nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst;
	int m1 = nx->a[1].kind == IRO_REG && nx->a[1].reg == in->dst;
	if (m0 == m1 || (nx->op == IR_SUB && !m1))
		return 0;
	const struct ir_opnd *o = m1 ? &nx->a[0] : &nx->a[1];
	struct val d = dst_val(g, nx);
	if (d.kind == V_NONE)
		return 0;
	int ra = opnd_gpr(g, &in->a[0], dt, A64_SCR0);
	int rb = opnd_gpr(g, &in->a[1], dt, A64_SCR1);
	int rc = opnd_gpr(g, o, dt, A64_SCR2);
	int rd = dst_gpr(&d, 0, A64_SCR0);
	int sf = sz == 8;
	EMIT(g, nx->op == IR_ADD ? a64_madd(sf, rd, ra, rb, rc) : a64_msub(sf, rd, ra, rb, rc));
	store_gpr(g, &d, 0, rd);
	g->skip_next = 1;
	return 1;
}

/* Does an index scaled by es take a multiply? */
static int scale_madd(uint32_t es)
{
	unsigned tz = es ? (unsigned)__builtin_ctz(es) : 0u;
	int k3 = es ? log2_exact((uint64_t)(es >> tz) - 1u) : -1;
	return es && log2_exact(es) < 0 && !(k3 > 0 && tz <= 4);
}

uint32_t a64_elem_madd(struct type *ref)
{
	struct type *at = ref && (ref->kind == TY_REF || ref->kind == TY_PTR) ? ref->a : NULL;
	if (!at || at->kind != TY_ARRAY || !at->a || type_layout(at->a) != 0)
		return 0;
	uint32_t es = a64_align_up(at->a->size, at->a->align ? at->a->align : 1u);
	return scale_madd(es) ? es : 0u;
}

/* rd = rp + ri × es: a shift into the add, (2^s + 1) 2^t bytes as two
 * adds, else a multiply (through SCR2, or the register a loop keeps es
 * in). */
static void emit_scaled_add(struct a64_cg *g, int rd, int rp, int ri, uint32_t es)
{
	int k = log2_exact(es);
	unsigned tz = es ? (unsigned)__builtin_ctz(es) : 0u;
	int k3 = es ? log2_exact((uint64_t)(es >> tz) - 1u) : -1;
	if (k >= 0) {
		EMIT(g, a64_add_reg(1, rd, rp, ri, A64_LSL, (unsigned)k));
	} else if (k3 > 0 && tz <= 4) {
		EMIT(g, a64_add_reg(1, A64_SCR2, ri, ri, A64_LSL, (unsigned)k3));
		EMIT(g, a64_add_reg(1, rd, rp, A64_SCR2, A64_LSL, tz));
	} else {
		EMIT(g, a64_madd(1, rd, ri, const_reg(g, es, A64_SCR2), rp));
	}
}

/* An access at a distance from its address, or through a chain of them
 * (a64_combine): [base, #off], the index added first; an address
 * instruction's whole address into its register (c->addr). */
static void gen_access_at(struct a64_cg *g, const struct ir_insn *in, const struct a64_comb *c)
{
	struct val pv = val_reg(g, c->p);
	int rp = load_gpr(g, &pv, 0, A64_SCR0);
	if (c->addr) {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			return;
		int rd = dst_gpr(&d, 0, A64_SCR0);
		int rb = rp;
		if (c->idx >= 0) {
			struct val iv = val_reg(g, (uint32_t)c->idx);
			int ri = load_gpr(g, &iv, 0, A64_SCR1);
			emit_scaled_add(g, rd, rp, ri, c->es);
			rb = rd;
		}
		a64_emit_add_imm(g->C, g->fn, rd, rb, c->k, A64_SCR1);
		store_gpr(g, &d, 0, rd);
		return;
	}
	if (c->idx >= 0) {
		struct val iv = val_reg(g, (uint32_t)c->idx);
		int ri = load_gpr(g, &iv, 0, A64_SCR1);
		int sh = log2_exact(c->es);
		if (c->k == 0 && sh >= 0 && emit_folded_access(g, in, rp, 0, ri, (unsigned)sh)) {
			g->skip_next = g->widened;
			return;
		}
		emit_scaled_add(g, A64_SCR0, rp, ri, c->es);
		rp = A64_SCR0;
	}
	if (emit_folded_access(g, in, rp, c->k, -1, 0)) {
		g->skip_next = g->widened;
		return;
	}
	a64_emit_add_imm(g->C, g->fn, A64_SCR1, rp, c->k, A64_SCR2);
	if (emit_folded_access(g, in, A64_SCR1, 0, -1, 0))
		g->skip_next = g->widened;
	else
		unsupported(g, "an access at a distance from its address");
}

static int tbz_safe(const struct a64_cg *g)
{
	if (!g->f->nblocks)
		return 0;
	uint32_t last = g->f->nblocks - 1u;
	return g->ra.pos[last] + g->f->blocks[last].n <= 1024u;
}

/* The combined load or store at its root (a64_combine). */
static void gen_combined(struct a64_cg *g, const struct ir_insn *in, const struct a64_comb *c)
{
	if (c->is_store) {
		struct val vv = val_reg(g, c->val);
		int rv = load_gpr(g, &vv, 0, A64_SCR2);
		uint32_t n = c->n;
		if (c->be) {
			EMIT(g, n == 8 ? a64_rev(1, A64_SCR2, rv) : n == 4 ? a64_rev(0, A64_SCR2, rv)
									   : a64_rev16(0, A64_SCR2, rv));
			rv = A64_SCR2;
		}
		struct val pv = val_reg(g, c->p);
		int rp = load_gpr(g, &pv, 0, A64_SCR0);
		int base = rp;
		int64_t k = c->k;
		if (c->idx >= 0 && k != 0) {
			struct val iv = val_reg(g, (uint32_t)c->idx);
			int ri = load_gpr(g, &iv, 0, A64_SCR1);
			EMIT(g, a64_add_reg(1, A64_SCR0, rp, ri, A64_LSL, 0));
			base = A64_SCR0;
		}
		if (c->idx >= 0 && k == 0) {
			struct val iv = val_reg(g, (uint32_t)c->idx);
			int ri = load_gpr(g, &iv, 0, A64_SCR1);
			EMIT(g, n == 8 ? a64_str_reg(1, rv, rp, ri, A64_UXTX, 0) : n == 4 ? a64_str_reg(0, rv, rp, ri, A64_UXTX, 0)
									 : a64_strh_reg(rv, rp, ri, A64_UXTX, 0));
		} else if (k % (int64_t)n == 0 && k / (int64_t)n < 4096) {
			uint32_t o = (uint32_t)k;
			EMIT(g, n == 8 ? a64_str_uimm(1, rv, base, o) : n == 4 ? a64_str_uimm(0, rv, base, o)
									 : a64_strh_uimm(rv, base, o));
		} else if (k < 256) {
			EMIT(g, n == 8 ? a64_stur(1, rv, base, (int32_t)k) : n == 4 ? a64_stur(0, rv, base, (int32_t)k)
									 : a64_sturh(rv, base, (int32_t)k));
		} else {
			a64_emit_add_imm(g->C, g->fn, A64_SCR0, base, k, A64_SCR1);
			EMIT(g, n == 8 ? a64_str_uimm(1, rv, A64_SCR0, 0) : n == 4 ? a64_str_uimm(0, rv, A64_SCR0, 0)
									 : a64_strh_uimm(rv, A64_SCR0, 0));
		}
		return;
	}
	struct val d = dst_val(g, in);
	if (d.kind == V_NONE)
		return;
	struct val pv = val_reg(g, c->p);
	int rp = load_gpr(g, &pv, 0, A64_SCR0);
	int base = rp;
	if (c->idx >= 0 && c->k != 0) {
		struct val iv = val_reg(g, (uint32_t)c->idx);
		int ri = load_gpr(g, &iv, 0, A64_SCR1);
		EMIT(g, a64_add_reg(1, A64_SCR0, rp, ri, A64_LSL, 0));
		base = A64_SCR0;
	}
	int rd = dst_gpr(&d, 0, A64_SCR0);
	uint32_t n = c->n;
	int64_t k = c->k;
	if (c->idx >= 0 && k == 0) {   /* [array, index] */
		struct val iv = val_reg(g, (uint32_t)c->idx);
		int ri = load_gpr(g, &iv, 0, A64_SCR1);
		EMIT(g, n == 8 ? a64_ldr_reg(1, rd, rp, ri, A64_UXTX, 0) : n == 4 ? a64_ldr_reg(0, rd, rp, ri, A64_UXTX, 0)
								 : a64_ldrh_reg(rd, rp, ri, A64_UXTX, 0));
	} else if (k % (int64_t)n == 0 && k / (int64_t)n < 4096) {
		uint32_t o = (uint32_t)k;
		EMIT(g, n == 8 ? a64_ldr_uimm(1, rd, base, o) : n == 4 ? a64_ldr_uimm(0, rd, base, o)
								 : a64_ldrh_uimm(rd, base, o));
	} else if (k < 256) {
		EMIT(g, n == 8 ? a64_ldur(1, rd, base, (int32_t)k) : n == 4 ? a64_ldur(0, rd, base, (int32_t)k)
								 : a64_ldurh(rd, base, (int32_t)k));
	} else {
		a64_emit_add_imm(g->C, g->fn, A64_SCR0, base, k, A64_SCR1);
		EMIT(g, n == 8 ? a64_ldr_uimm(1, rd, A64_SCR0, 0) : n == 4 ? a64_ldr_uimm(0, rd, A64_SCR0, 0)
								 : a64_ldrh_uimm(rd, A64_SCR0, 0));
	}
	if (c->be)
		EMIT(g, n == 8 ? a64_rev(1, rd, rd) : n == 4 ? a64_rev(0, rd, rd) : a64_rev16(0, rd, rd));
	store_gpr(g, &d, 0, rd);
}

/* ---- Division by a constant (docs/host.md §17) ---------------------------- */

/* floor(2^e / d) as hi:lo and its remainder, e ≤ 127, d ≥ 3 (long division). */
static void pow2_divmod(unsigned e, uint64_t d, uint64_t *hi, uint64_t *lo, uint64_t *rem)
{
	uint64_t r = 0, qh = 0, ql = 0;
	for (int bit = (int)e; bit >= 0; bit--) {
		int carry = (r >> 63) != 0;
		r = (r << 1) | (bit == (int)e ? 1u : 0u);
		qh = (qh << 1) | (ql >> 63);
		ql <<= 1;
		if (carry || r >= d) {
			r -= d;
			ql |= 1u;
		}
	}
	*hi = qh;
	*lo = ql;
	*rem = r;
}

/* The unsigned reciprocal of d ≥ 3 for dividends below 2^k (k ≤ 64): the
 * least s with m = ceil(2^(64+s) / d), m d − 2^(64+s) ≤ 2^(64+s−k), so
 * that n / d = (n m) >> (64 + s) for every such n (Granlund and
 * Montgomery). m has 65 bits at most: *hi its bit 64. */
static void magic_u(uint64_t d, unsigned k, uint64_t *m, int *hi, unsigned *s)
{
	for (unsigned sh = 0; sh < 64; sh++) {
		uint64_t qh, ql, r;
		pow2_divmod(64u + sh, d, &qh, &ql, &r);
		uint64_t e = r ? d - r : 0;
		if (r && ++ql == 0)
			qh++;
		unsigned slack = 64u + sh - k;
		if (slack >= 64u || e <= (UINT64_C(1) << slack)) {
			*m = ql;
			*hi = qh != 0;
			*s = sh;
			return;
		}
	}
	*m = 0;
	*hi = 1;
	*s = 64;
}

/* The signed reciprocal of d (|d| ≥ 2) for 64-bit dividends (Hacker's
 * Delight §10-6): n / d = mulhs(n, M) (+ n when d > 0 > M, − n when
 * d < 0 < M), shifted right arithmetically by s, plus its sign bit. */
static void magic_s(int64_t d, int64_t *mag, unsigned *s)
{
	const uint64_t two63 = UINT64_C(1) << 63;
	uint64_t ad = d < 0 ? 0u - (uint64_t)d : (uint64_t)d;
	uint64_t t = two63 + ((uint64_t)d >> 63);
	uint64_t anc = t - 1u - t % ad;
	unsigned p = 63;
	uint64_t q1 = two63 / anc, r1 = two63 - q1 * anc;
	uint64_t q2 = two63 / ad, r2 = two63 - q2 * ad;
	uint64_t delta;
	do {
		p++;
		q1 *= 2u;
		r1 *= 2u;
		if (r1 >= anc) {
			q1++;
			r1 -= anc;
		}
		q2 *= 2u;
		r2 *= 2u;
		if (r2 >= ad) {
			q2++;
			r2 -= ad;
		}
		delta = ad - r2;
	} while (q1 < delta || (q1 == delta && r1 == 0));
	uint64_t mm = q2 + 1u;
	*mag = (int64_t)(d < 0 ? 0u - mm : mm);
	*s = p - 64u;
}

/* 32-bit unsigned reciprocal of d >= 3 for dividends below 2^k (k <= 32):
 * least s with m = ceil(2^(32+s) / d), m*d - 2^(32+s) <= 2^(32+s-k).
 * *m is the low 32 bits, *hi is bit 32. */
static void magic_u32(uint32_t d, unsigned k, uint32_t *m, int *hi, unsigned *s)
{
	for (unsigned sh = 0; sh <= 32; sh++) {
		uint64_t q, r;
		if (sh < 32u) {
			uint64_t num = UINT64_C(1) << (32u + sh);
			q = num / d;
			r = num % d;
		} else {
			uint64_t num = (UINT64_C(0) - (uint64_t)d);
			q = num / d + 1u;
			r = num % d;
		}
		uint64_t e = r ? (uint64_t)d - r : 0;
		if (r)
			q++;
		unsigned slack = 32u + sh - k;
		if (slack >= 32u || e <= (UINT64_C(1) << slack)) {
			*m = (uint32_t)q;
			*hi = (q >> 32) != 0;
			*s = sh;
			return;
		}
	}
	*m = 0;
	*hi = 1;
	*s = 32;
}

/* 32-bit signed reciprocal of d (|d| >= 2) (Hacker's Delight §10-4). */
static void magic_s32(int32_t d, int32_t *mag, unsigned *s)
{
	const uint32_t two31 = UINT32_C(1) << 31;
	uint32_t ad = d < 0 ? 0u - (uint32_t)d : (uint32_t)d;
	uint32_t t = two31 + ((uint32_t)d >> 31);
	uint32_t anc = t - 1u - t % ad;
	unsigned p = 31;
	uint32_t q1 = two31 / anc, r1 = two31 - q1 * anc;
	uint32_t q2 = two31 / ad, r2 = two31 - q2 * ad;
	uint32_t delta;
	do {
		p++;
		q1 *= 2u;
		r1 *= 2u;
		if (r1 >= anc) {
			q1++;
			r1 -= anc;
		}
		q2 *= 2u;
		r2 *= 2u;
		if (r2 >= ad) {
			q2++;
			r2 -= ad;
		}
		delta = ad - r2;
	} while (q1 < delta || (q1 == delta && r1 == 0));
	uint32_t mm = q2 + 1u;
	*mag = (int32_t)(d < 0 ? 0u - mm : mm);
	*s = p - 32u;
}

/* The constants gen_div_const makes in a register for a division (rem 0)
 * or remainder (rem 1) of a dt by cv: its multiplier, and a remainder's
 * divisor; how many (0: a power of two, or not by a constant). So a loop
 * keeps them in registers (a64_ra.c's promote_in_loops). */
uint32_t a64_div_consts(const struct type *dt, int rem, uint64_t cv, uint64_t out[2])
{
	uint32_t sz = a64_scalar_size(dt);
	int sf = sz >= 8;
	if (!a64_is_signed(dt)) {
		uint64_t dv = sf ? cv : (cv & 0xFFFFFFFFULL);
		if (dv < 3 || !(dv & (dv - 1u)))
			return 0;
		if (!sf) {
			uint32_t m;
			int hi;
			unsigned s;
			magic_u32((uint32_t)dv, 32u, &m, &hi, &s);
			if (hi && !(dv & 1u)) {
				unsigned z = (unsigned)__builtin_ctz((uint32_t)dv);
				uint32_t m2;
				int hi2;
				unsigned s2;
				magic_u32((uint32_t)(dv >> z), 32u - z, &m2, &hi2, &s2);
				if (!hi2)
					m = m2;
			}
			out[0] = (uint64_t)m;
			out[1] = dv;
			return rem ? 2u : 1u;
		}
		uint64_t m;
		int hi;
		unsigned s;
		magic_u(dv, 64u, &m, &hi, &s);
		if (hi && !(dv & 1u)) {
			unsigned z = (unsigned)__builtin_ctzll(dv);
			uint64_t m2;
			int hi2;
			unsigned s2;
			magic_u(dv >> z, 64u - z, &m2, &hi2, &s2);
			if (!hi2)
				m = m2;
		}
		out[0] = m;
		out[1] = dv;
		return rem ? 2u : 1u;
	}
	int64_t dv = sf ? (int64_t)cv : (int64_t)(int32_t)(uint32_t)cv;
	if (dv == 0 || dv == 1 || dv == -1 || (!sf && dv == INT32_MIN) || (sf && dv == INT64_MIN))
		return 0;
	if (dv > 0 && log2_exact((uint64_t)dv) > 0)
		return 0;
	if (!sf) {
		int32_t mag;
		unsigned s;
		magic_s32((int32_t)dv, &mag, &s);
		out[0] = (uint64_t)(uint32_t)mag;
		out[1] = (uint64_t)(uint32_t)(int32_t)dv;
		return rem ? 2u : 1u;
	}
	int64_t mag;
	unsigned s;
	magic_s(dv, &mag, &s);
	out[0] = (uint64_t)mag;
	out[1] = (uint64_t)dv;
	return rem ? 2u : 1u;
}

/* a / c or a % c, c a constant that is not a power of two (unsigned) or
 * not 0, 1 or -1 (signed), as a multiply by its reciprocal: umull/smull
 * for 32-bit, umulh/smulh for 64-bit, the remainder by msub. 1 when emitted. */
static int gen_div_const(struct a64_cg *g, const struct ir_insn *in, const struct type *dt,
			 const struct val *d, const struct val *a, uint64_t cv)
{
	uint32_t sz = a64_scalar_size(dt);
	int sf = sz >= 8, sgn = a64_is_signed(dt), rem = in->op == IR_REM;
	int rd = dst_gpr(d, 0, A64_SCR0);
	int ra = load_gpr(g, a, 0, A64_SCR0);
	if (!sgn) {
		uint64_t dv = sf ? cv : (cv & 0xFFFFFFFFULL);
		if (dv < 3 || !(dv & (dv - 1u)))
			return 0;
		if (!sf) {   /* 32-bit unsigned via umull */
			uint32_t m;
			int hi;
			unsigned s, pre = 0;
			magic_u32((uint32_t)dv, 32u, &m, &hi, &s);
			if (hi && !(dv & 1u)) {
				unsigned z = (unsigned)__builtin_ctz((uint32_t)dv);
				uint32_t m2;
				int hi2;
				unsigned s2;
				magic_u32((uint32_t)(dv >> z), 32u - z, &m2, &hi2, &s2);
				if (!hi2) {
					m = m2;
					hi = 0;
					s = s2;
					pre = z;
				}
			}
			int q = rem ? A64_SCR2 : rd;
			if (!hi) {
				int nn = ra;
				if (pre) {
					EMIT(g, a64_lsr_imm(0, A64_SCR2, ra, pre));
					nn = A64_SCR2;
				}
				int rm = const_reg(g, (uint64_t)m, A64_SCR1);
				EMIT(g, a64_umull(A64_SCR2, nn, rm));
				EMIT(g, a64_lsr_imm(1, q, A64_SCR2, 32u + s));
			} else {
				int rm = const_reg(g, (uint64_t)m, A64_SCR1);
				EMIT(g, a64_umull(A64_SCR2, ra, rm));
				EMIT(g, a64_lsr_imm(1, A64_SCR2, A64_SCR2, 32u));
				EMIT(g, a64_sub_reg(0, A64_SCR1, ra, A64_SCR2, A64_LSL, 0));
				EMIT(g, a64_add_reg(0, A64_SCR2, A64_SCR2, A64_SCR1, A64_LSR, 1));
				if (s > 1u)
					EMIT(g, a64_lsr_imm(0, q, A64_SCR2, s - 1u));
				else if (q != A64_SCR2)
					EMIT(g, a64_mov_reg(0, q, A64_SCR2));
			}
			if (rem)
				EMIT(g, a64_msub(0, rd, A64_SCR2, const_reg(g, dv, A64_SCR1), ra));
			store_gpr(g, d, 0, rd);
			return 1;
		}
		int n = ra;
		uint64_t m;
		int hi;
		unsigned s, pre = 0;
		magic_u(dv, 64u, &m, &hi, &s);
		if (hi && !(dv & 1u)) {
			unsigned z = (unsigned)__builtin_ctzll(dv);
			uint64_t m2;
			int hi2;
			unsigned s2;
			magic_u(dv >> z, 64u - z, &m2, &hi2, &s2);
			if (!hi2) {
				m = m2;
				hi = 0;
				s = s2;
				pre = z;
			}
		}
		int q = rem ? A64_SCR2 : rd;
		if (!hi) {
			int nn = n;
			if (pre) {
				EMIT(g, a64_lsr_imm(1, A64_SCR2, n, pre));
				nn = A64_SCR2;
			}
			int rm = const_reg(g, m, A64_SCR1);
			EMIT(g, a64_umulh(s ? A64_SCR2 : q, nn, rm));
			if (s)
				EMIT(g, a64_lsr_imm(1, q, A64_SCR2, s));
		} else {
			/* m − 2^64 in a register: t = mulhi; q = (t + ((n − t) >> 1)) >> (s − 1) */
			int rm = const_reg(g, m, A64_SCR1);
			EMIT(g, a64_umulh(A64_SCR2, n, rm));
			EMIT(g, a64_sub_reg(1, A64_SCR1, n, A64_SCR2, A64_LSL, 0));
			EMIT(g, a64_add_reg(1, A64_SCR2, A64_SCR2, A64_SCR1, A64_LSR, 1));
			EMIT(g, a64_lsr_imm(1, q, A64_SCR2, s - 1u));
		}
		if (rem)
			EMIT(g, a64_msub(1, rd, A64_SCR2, const_reg(g, dv, A64_SCR1), n));
		store_gpr(g, d, 0, rd);
		return 1;
	}
	int64_t dv = sf ? (int64_t)cv : (int64_t)(int32_t)(uint32_t)cv;
	if (dv == 0 || dv == 1 || dv == -1 || (!sf && dv == INT32_MIN) || (sf && dv == INT64_MIN))
		return 0;
	int k = dv > 0 ? log2_exact((uint64_t)dv) : -1;
	if (k > 0) {
		/* a power of two: the bias 2^k − 1 added to a negative dividend */
		unsigned nb = sf ? 64u : 32u;
		EMIT(g, a64_asr_imm(sf, A64_SCR2, ra, nb - 1u));
		EMIT(g, a64_add_reg(sf, A64_SCR2, ra, A64_SCR2, A64_LSR, nb - (unsigned)k));
		if (!rem) {
			EMIT(g, a64_asr_imm(sf, rd, A64_SCR2, (unsigned)k));
		} else {
			uint32_t imm13 = 0;
			if (!a64_encode_bitmask(sf ? ~((UINT64_C(1) << k) - 1u)
						   : (~((UINT64_C(1) << k) - 1u) & 0xFFFFFFFFULL), sf, &imm13))
				return 0;   /* cannot happen: a run of ones */
			EMIT(g, a64_and_imm(sf, A64_SCR2, A64_SCR2, imm13));
			EMIT(g, a64_sub_reg(sf, rd, ra, A64_SCR2, A64_LSL, 0));
		}
		store_gpr(g, d, 0, rd);   /* in the type's range: normalised */
		return 1;
	}
	if (!sf) {   /* 32-bit signed via smull */
		int32_t mag;
		unsigned s;
		magic_s32((int32_t)dv, &mag, &s);
		EMIT(g, a64_smull(A64_SCR2, ra, const_reg(g, (uint64_t)(uint32_t)mag, A64_SCR1)));
		if (dv > 0 && mag < 0) {
			EMIT(g, a64_asr_imm(1, A64_SCR2, A64_SCR2, 32u));
			EMIT(g, a64_add_ext(1, A64_SCR2, A64_SCR2, ra, A64_SXTW, 0));
			if (s)
				EMIT(g, a64_asr_imm(1, A64_SCR2, A64_SCR2, s));
		} else if (dv < 0 && mag > 0) {
			EMIT(g, a64_asr_imm(1, A64_SCR2, A64_SCR2, 32u));
			EMIT(g, a64_sub_ext(1, A64_SCR2, A64_SCR2, ra, A64_SXTW, 0));
			if (s)
				EMIT(g, a64_asr_imm(1, A64_SCR2, A64_SCR2, s));
		} else {
			EMIT(g, a64_asr_imm(1, A64_SCR2, A64_SCR2, 32u + s));
		}
		int q = rem ? A64_SCR2 : rd;
		EMIT(g, a64_add_reg(0, q, A64_SCR2, A64_SCR2, A64_LSR, 31u));
		if (rem)
			EMIT(g, a64_msub(0, rd, A64_SCR2, const_reg(g, (uint64_t)(uint32_t)(int32_t)dv, A64_SCR1), ra));
		store_gpr(g, d, 0, rd);
		return 1;
	}
	int n = ra;
	int64_t mag;
	unsigned s;
	magic_s(dv, &mag, &s);
	EMIT(g, a64_smulh(A64_SCR2, n, const_reg(g, (uint64_t)mag, A64_SCR1)));
	if (dv > 0 && mag < 0)
		EMIT(g, a64_add_reg(1, A64_SCR2, A64_SCR2, n, A64_LSL, 0));
	else if (dv < 0 && mag > 0)
		EMIT(g, a64_sub_reg(1, A64_SCR2, A64_SCR2, n, A64_LSL, 0));
	if (s)
		EMIT(g, a64_asr_imm(1, A64_SCR2, A64_SCR2, s));
	int q = rem ? A64_SCR2 : rd;
	EMIT(g, a64_add_reg(1, q, A64_SCR2, A64_SCR2, A64_LSR, 63u));
	if (rem)
		EMIT(g, a64_msub(1, rd, A64_SCR2, const_reg(g, (uint64_t)dv, A64_SCR1), n));
	store_gpr(g, d, 0, rd);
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
		/* both words loaded before either is stored: a slot too far for
		 * one str has its address made in SCR1 when the source is SCR0
		 * (store_gpr), and rbase is SCR1 when the address was spilled */
		EMIT(g, a64_ldr_uimm(1, r0, rbase, 0));
		EMIT(g, a64_ldr_uimm(1, r1, rbase, 8));
		store_gpr(g, &d, 0, r0);
		store_gpr(g, &d, 1, r1);
		return;
	}
	uint32_t sz = a64_scalar_size(t);
	int sgn = a64_is_signed(t);
	/* the widening cast right after it (widen_after): the load extends */
	int wide = 0;
	const struct ir_insn *wc = sz < 8 && !a64_is_endian_be(t) ? widen_after(g, in) : NULL;
	if (wc) {
		struct val wd = dst_val(g, wc);
		if (wd.kind != V_NONE) {
			d = wd;
			wide = sgn;
			g->skip_next = 1;
		}
	}
	int rd = dst_gpr(&d, 0, A64_SCR0);
	if (sz == 1)
		EMIT(g, sgn ? a64_ldrsb_uimm(wide, rd, rbase, 0) : a64_ldrb_uimm(rd, rbase, 0));
	else if (sz == 2)
		EMIT(g, sgn ? a64_ldrsh_uimm(wide, rd, rbase, 0) : a64_ldrh_uimm(rd, rbase, 0));
	else if (sz == 4)
		EMIT(g, wide ? a64_ldrsw_uimm(rd, rbase, 0) : a64_ldr_uimm(0, rd, rbase, 0));
	else
		EMIT(g, a64_ldr_uimm(1, rd, rbase, 0));
	store_gpr(g, &d, 0, rd);
}

/* --check-roots (docs/host.md §13.3): __gyr_root_check of a store of size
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
	int rv = vv.kind == V_IMM && !vv.imm ? A64_XZR : load_gpr(g, &vv, 0, A64_SCR0);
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

/* Is the float operand o the constant whose bits are v: an immediate, or
 * a register written once, by a copy of one (and no parameter)? */
static int fconst_is(struct a64_cg *g, const struct ir_opnd *o, uint64_t v)
{
	const struct ir_func *f = g->f;
	uint64_t m = v >> 32 ? ~UINT64_C(0) : 0xFFFFFFFFu;
	if (o->kind == IRO_IMM)
		return ((uint64_t)o->imm & m) == v;
	if (o->kind != IRO_REG || o->reg >= f->nregs || o->reg < f->nparams)
		return 0;
	if (!g->fconst) {
		g->fconst = arena_alloc(g->C->a, (f->nregs + 1) * sizeof *g->fconst);
		g->fconst_ok = arena_alloc(g->C->a, f->nregs + 1);
		memset(g->fconst_ok, 0, f->nregs + 1);
		uint8_t *seen = arena_alloc(g->C->a, f->nregs + 1);
		memset(seen, 0, f->nregs + 1);
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				uint32_t d = in->dst;
				if (d == IR_NONE || d >= f->nregs)
					continue;
				g->fconst_ok[d] = !seen[d] && in->op == IR_COPY && in->n == 1 &&
						  in->a[0].kind == IRO_IMM && a64_is_float(f->regs[d].ty);
				g->fconst[d] = g->fconst_ok[d] ? (uint64_t)in->a[0].imm : 0u;
				seen[d] = 1;
			}
	}
	return g->fconst_ok[o->reg] && (g->fconst[o->reg] & m) == v;
}

/* The slot whose address the operand o alone holds (a register written
 * once, by addr), or UINT32_MAX. */
static uint32_t arg_slot(struct a64_cg *g, const struct ir_opnd *o)
{
	const struct ir_func *f = g->f;
	if (o->kind != IRO_REG || o->reg >= f->nregs || o->reg < f->nparams)
		return UINT32_MAX;
	if (!g->slot_of) {
		g->slot_of = arena_alloc(g->C->a, (f->nregs + 1) * sizeof *g->slot_of);
		for (uint32_t r = 0; r <= f->nregs; r++)
			g->slot_of[r] = UINT32_MAX;
		uint8_t *seen = arena_alloc(g->C->a, f->nregs + 1);
		memset(seen, 0, f->nregs + 1);
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				uint32_t d = in->dst;
				if (d == IR_NONE || d >= f->nregs)
					continue;
				g->slot_of[d] = !seen[d] && in->op == IR_ADDR && in->k < f->nslots ? in->k : UINT32_MAX;
				if (seen[d])
					g->slot_of[d] = UINT32_MAX;
				seen[d] = 1;
			}
	}
	return g->slot_of[o->reg];
}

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
	assert(ca->stack_args <= g->outgoing);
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
		/* passed in registers alone, from a slot of this frame: its words
		 * loaded from the slot itself (no copy first, docs/host.md §17) */
		uint32_t sk = !ca->byref[j] && ca->reg[j] >= 0 ? arg_slot(g, &in->a[k + base]) : UINT32_MAX;
		if (sk != UINT32_MAX) {
			ctoff[j] = g->slot_off[sk];
			continue;
		}
		ctoff[j] = ct;
		struct val p = val_of(g, &in->a[k + base], t_uint_bits(64));
		int rsrc = load_gpr(g, &p, 0, A64_SCR1);
		if (ca->size[j] <= 64u) {
			emit_copy_inline(g, A64_SP, ct, rsrc, 0, ca->size[j]);
		} else {
			/* Call __gyr_memcpy(sp + ct, rsrc, size): the source into x1
			 * first, as it may be in x0 (the operands live past the
			 * copy, a64_ra.c's insn_operands_survive_call) */
			if (rsrc != A64_X1)
				EMIT(g, a64_mov_reg(1, A64_X1, rsrc));
			a64_emit_add_imm(C, g->fn, A64_X0, A64_SP, (int64_t)ct, A64_SCR0);
			a64_emit_mov_imm(C, g->fn, 1, A64_X2, ca->size[j]);
			a64_emit_bl_sym(C, g->fn, a64_need_helper(C, A64H_MEMCPY));
		}
		ct += a64_align_up(ca->size[j], 16u);
	}

	/* 2. Store outgoing stack arguments. */
	for (uint32_t k = 0; k + base < in->n && k + po < ca->np; k++) {
		uint32_t j = k + po;
		if (!ca->nwords[j] || (ca->reg[j] >= 0 && !split_slice(ca, j)))
			continue;
		if (ctoff[j] != UINT32_MAX) {
			if (ca->byref[j]) {
				a64_emit_add_imm(C, g->fn, A64_SCR0, A64_SP, (int64_t)ctoff[j], A64_SCR1);
				a64_emit_sp_store_gpr(C, g->fn, 1, A64_SCR0, ca->stk_off[j], A64_SCR1);
			} else {
				emit_copy_inline(g, A64_SP, ca->stk_off[j], A64_SP, ctoff[j], ca->size[j]);
			}
			continue;
		}
		struct type *at = otype(g, &in->a[k + base], j < cf->nregs ? cf->regs[j].ty : t_uint_bits(64));
		struct val v = val_of(g, &in->a[k + base], at);
		if (split_slice(ca, j)) {
			int rv = load_gpr(g, &v, 1, A64_SCR0);
			a64_emit_sp_store_gpr(C, g->fn, 1, rv, ca->stk_off[j], A64_SCR1);
		} else if (is_vfp(ca->cls[j])) {
			int rf = load_fp(g, &v, A64_FSCR0);
			a64_emit_sp_store_fp(C, g->fn, fsz_of(ca->cls[j]), rf, ca->stk_off[j], A64_SCR0);
		} else if (ca->nwords[j] == 1 && ca->stk_sz[j] && ca->stk_sz[j] < 8u) {
			/* a scalar Darwin packs: its own bytes, no more (the next
			 * argument may start in the word) */
			int rv = load_gpr(g, &v, 0, A64_SCR0);
			a64_emit_sp_store_bytes(C, g->fn, ca->stk_sz[j], rv, ca->stk_off[j], A64_SCR1);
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
			if (ca->hfa[j]) {
				/* an HFA's members into v(reg)..: docs/cabi.md §4.2 */
				uint32_t es = ca->hfa_d[j] ? 8u : 4u;
				for (uint32_t w = 0; w < ca->hfa[j]; w++) {
					struct pm *x = &m[nm++];
					memset(x, 0, sizeof *x);
					x->dst = ca->reg[j] + (int)w;
					x->kind = PM_SP;
					x->off = ctoff[j] + es * w;
					x->is_fp = ca->hfa_d[j] ? 2 : 1;
				}
			} else if (ca->byref[j]) {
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
		if (split_slice(ca, j))
			v.cls = A64C_GPR;   /* the length is already on the stack */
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
	if (ca->ret_hfa && in->sret != IR_NONE) {
		/* an HFA's members from v0..: docs/cabi.md §4.2 */
		struct val sv = val_reg(g, in->sret);
		int rdst = load_gpr(g, &sv, 0, A64_SCR1);
		uint32_t es = ca->ret_hfa_d ? 8u : 4u;
		for (uint32_t w = 0; w < ca->ret_hfa; w++)
			EMIT(g, a64_str_fp_uimm(ca->ret_hfa_d ? A64_FP_D : A64_FP_S, (int)w, rdst, es * w));
		return;
	}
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
	} else if (base || (cf->flags & IRF_EXTERN)) {
		/* C's result, or maybe C's (a function value) */
		struct type *rt = in->dst < g->f->nregs ? rty(g, in->dst) : NULL;
		int rd = dst_gpr(&d, 0, A64_SCR0);
		norm_from_c(g, rd, A64_X0, rt);
		store_gpr(g, &d, 0, rd);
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
	 * unpredictable), so (docs/threads.md §6, test/threads/spawn.gyr):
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

	/* the new value into SCR0 (Gyr's add, sub, or and and give the new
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
	if (sys && g->C->is_darwin) {
		unsupported(g, "a raw system call on Darwin (its boundary is libSystem)");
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
	if (d.kind != V_NONE) {
		int rd = dst_gpr(&d, 0, A64_SCR0);
		norm_from_c(g, rd, A64_X0, rty(g, in->dst));
		store_gpr(g, &d, 0, rd);
	}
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
	case IRI_AES_ENC: case IRI_AES_DEC: {
		int dec = in->aux == IRI_AES_DEC;
		int state = A64_FSCR0, key = A64_FSCR1;
		int src = a64_v_src(g, &in->a[0], NULL, state);
		int rk = a64_x_src(g, &in->a[1], NULL, A64_SCR0);
		if (src != state)
			EMIT(g, a64_vorr(1, state, src, src));
		/* AESE/D add the key before substitution. Transform the
		 * middle keys for the equivalent inverse cipher. */
		for (int i = 0; i < 10; i++) {
			EMIT(g, a64_ldr_fp_uimm(A64_FP_Q, key, rk, 16u * (dec ? 10 - i : i)));
			if (dec && i)
				EMIT(g, a64_aesimc(key, key));
			EMIT(g, dec ? a64_aesd(state, key) : a64_aese(state, key));
			if (i < 9)
				EMIT(g, dec ? a64_aesimc(state, state) : a64_aesmc(state, state));
		}
		EMIT(g, a64_ldr_fp_uimm(A64_FP_Q, key, rk, dec ? 0 : 160));
		EMIT(g, a64_veor(1, state, state, key));
		a64_v_put(g, in, state);
		return;
	}
	case IRI_AES_FEEDBACK: {
		int src = a64_v_src(g, &in->a[0], NULL, A64_FSCR0);
		int byte = a64_x_src(g, &in->a[1], t_uint_bits(8), A64_SCR0);
		int rd = a64_v_dst(g, in, A64_FSCR0);
		EMIT(g, a64_vext(1, rd, src, src, 1));
		EMIT(g, a64_vins_gpr(A64_ES_B, rd, 15, byte));
		a64_v_put(g, in, rd);
		return;
	}
	case IRI_CRC32C64: {
		struct val d = dst_val(g, in);
		struct val c = val_of(g, &in->a[0], t_uint_bits(32));
		struct val x = val_of(g, &in->a[1], t_uint_bits(64));
		int rn = load_gpr(g, &c, 0, A64_SCR0);
		int rm = load_gpr(g, &x, 0, A64_SCR1);
		int rd = dst_gpr(&d, 0, A64_SCR0);
		EMIT(g, a64_crc32cx(rd, rn, rm));
		store_gpr(g, &d, 0, rd);
		return;
	}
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
	case IRI_FSQRT: {   /* fsqrt (docs/concept.md, float methods) */
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			return;
		struct type *dt = rty(g, in->dst);
		struct val a = val_of(g, &in->a[0], dt);
		int ra = load_fp(g, &a, A64_FSCR0);
		int rd = dst_fp(&d, A64_FSCR0);
		EMIT(g, a64_fsqrt(dt->bits == 32 ? A64_FP_S : A64_FP_D, rd, ra));
		store_fp(g, &d, rd);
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
	case IRI_TEST_CASE: case IRI_TEST_CASE_WIDE: {
		struct val d = dst_val(g, in);
		if (g->C->bss_test_case_sym == UINT32_MAX)
			g->C->bss_test_case_sym = a64_add_bss(g->C, 8u, 8u);
		if (d.kind != V_NONE) {
			a64_emit_adrp_add(g->C, g->fn, A64_SCR1, g->C->bss_test_case_sym, 0);
			int rd = dst_gpr(&d, 0, A64_SCR0);
			EMIT(g, in->aux == IRI_TEST_CASE ? a64_ldrb_uimm(rd, A64_SCR1, 0)
							    : a64_ldr_uimm(0, rd, A64_SCR1, 0));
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

	if (g->comb && g->comb[g->pos].root) {
		gen_combined(g, in, &g->comb[g->pos]);
		return;
	}
	if (g->comb && g->comb[g->pos].adist) {
		gen_access_at(g, in, &g->comb[g->pos]);
		return;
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
		struct val a = val_of(g, &in->a[0], dt);
		struct val c = val_of(g, &in->a[1], dt);
		if (in->a[1].kind == IRO_IMM && !a64_is_float(dt))   /* its own forms first; a loop's register in the general one */
			c = val_imm(norm_imm((uint64_t)in->a[1].imm, dt), A64C_GPR);

		if (a64_is_float(dt)) {
			int fsz = (dt->bits == 32) ? A64_FP_S : A64_FP_D;
			/* 2.0 × x is x + x, exactly (round 3): an add's latency, not
			 * a multiply's, in mandel's 2 x y */
			uint64_t two = fsz == A64_FP_S ? 0x40000000u : UINT64_C(0x4000000000000000);
			int t0 = in->op == IR_MUL ? fconst_is(g, &in->a[0], two) : 0;
			if (in->op == IR_MUL && (t0 || fconst_is(g, &in->a[1], two))) {
				int rx = load_fp(g, t0 ? &c : &a, A64_FSCR0);
				int rd2 = dst_fp(&d, A64_FSCR0);
				EMIT(g, a64_fadd(fsz, rd2, rx, rx));
				store_fp(g, &d, rd2);
				break;
			}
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
		if (in->op == IR_MUL && fuse_madd(g, bl, i, in, dt))
			break;
		int rd = dst_gpr(&d, 0, A64_SCR0);

		if (in->op == IR_ADD && a.kind == V_IMM && c.kind != V_IMM) {
			struct val tmp = a;   /* an add is commutative: the constant second */
			a = c;
			c = tmp;
		}
		/* Fast add/sub immediate path. */
		if ((in->op == IR_ADD || in->op == IR_SUB) && c.kind == V_IMM) {
			uint64_t imm = sf ? c.imm : (c.imm & 0xFFFFFFFFULL);
			uint64_t neg = sf ? (uint64_t)0 - c.imm : ((uint64_t)0 - c.imm) & 0xFFFFFFFFULL;
			int add = in->op == IR_ADD;
			if (imm >= 4096u && neg < 4096u) {   /* x + -k: x - k (the same bits) */
				imm = neg;
				add = !add;
			}
			if (imm < 4096u) {
				int ra = load_gpr(g, &a, 0, A64_SCR0);
				EMIT(g, add ? a64_add_imm(sf, rd, ra, (uint32_t)imm, 0)
					    : a64_sub_imm(sf, rd, ra, (uint32_t)imm, 0));
				if (sz < 4 && needs_norm(g, in))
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
				if (sz < 4 && needs_norm(g, in))
					norm_gpr(g, rd, rd, dt);
				store_gpr(g, &d, 0, rd);
				break;
			}
		}
		if (c.kind == V_IMM && (in->op == IR_DIV || in->op == IR_REM) &&
		    gen_div_const(g, in, dt, &d, &a, c.imm))
			break;
		if (in->op == IR_MUL && c.kind == V_IMM) {
			/* 2^k + 1 and 2^k − 1: an add or sub of a shifted operand */
			uint64_t imm = sf ? c.imm : (c.imm & 0xFFFFFFFFULL);
			int kp = imm > 2 ? log2_exact(imm - 1u) : -1, km = imm > 2 ? log2_exact(imm + 1u) : -1;
			if (kp > 0 || km > 1) {
				int ra = load_gpr(g, &a, 0, A64_SCR0);
				if (kp > 0) {
					EMIT(g, a64_add_reg(sf, rd, ra, ra, A64_LSL, (unsigned)kp));
				} else {
					EMIT(g, a64_lsl_imm(sf, A64_SCR2, ra, (unsigned)km));
					EMIT(g, a64_sub_reg(sf, rd, A64_SCR2, ra, A64_LSL, 0));
				}
				if (sz < 4 && needs_norm(g, in))
					norm_gpr(g, rd, rd, dt);
				store_gpr(g, &d, 0, rd);
				break;
			}
		}
	general:;
		int ra = load_gpr(g, &a, 0, A64_SCR0);
		int rb = c.kind == V_IMM ? const_reg(g, c.imm, A64_SCR1) : load_gpr(g, &c, 0, A64_SCR1);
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
		/* Single-bit test: (x & (1 << k)) == 0 / != 0 -> tbz / tbnz */
		if (in->op == IR_AND && a.kind != V_IMM && c.kind == V_IMM &&
		    i + 2u < bl->n && g->uses[in->dst] == 1 && tbz_safe(g)) {
			uint64_t mask = sf ? c.imm : (c.imm & 0xFFFFFFFFULL);
			if (mask != 0 && (mask & (mask - 1u)) == 0) {
				const struct ir_insn *cm = &bl->ins[i + 1u];
				const struct ir_insn *br = &bl->ins[i + 2u];
				if ((cm->op == IR_EQ || cm->op == IR_NE) && cm->dst != IR_NONE &&
				    g->uses[cm->dst] == 1 && br->op == IR_CBR &&
				    br->a[0].kind == IRO_REG && br->a[0].reg == cm->dst) {
					int at0 = cm->a[0].kind == IRO_REG && cm->a[0].reg == in->dst;
					int at1 = cm->a[1].kind == IRO_REG && cm->a[1].reg == in->dst;
					const struct ir_opnd *co = at0 ? &cm->a[1] : at1 ? &cm->a[0] : NULL;
					if (at0 != at1 && co && co->kind == IRO_IMM) {
						uint64_t cv = sf ? (uint64_t)co->imm : ((uint64_t)co->imm & 0xFFFFFFFFULL);
						if (cv == 0 || cv == mask) {
							unsigned bit = (unsigned)__builtin_ctzll(mask);
							int want_nz = (cm->op == IR_NE) ^ (cv == mask);
							int ra = load_gpr(g, &a, 0, A64_SCR0);
							uint32_t tb = br->succ[0], fb = br->succ[1];
							if (tb == next_blk) {
								if (want_nz)
									a64_emit_tbz_lbl(g->C, g->fn, ra, bit, g->blk_lbl[fb]);
								else
									a64_emit_tbnz_lbl(g->C, g->fn, ra, bit, g->blk_lbl[fb]);
							} else {
								if (want_nz)
									a64_emit_tbnz_lbl(g->C, g->fn, ra, bit, g->blk_lbl[tb]);
								else
									a64_emit_tbz_lbl(g->C, g->fn, ra, bit, g->blk_lbl[tb]);
								if (fb != next_blk)
									a64_emit_b_lbl(g->C, g->fn, g->blk_lbl[fb]);
							}
							g->skip_next = 2;
							break;
						}
					}
				}
			}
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

		/* Fuse comparison + immediate CBR into cbz/cbnz, tbz/tbnz, or cmp + b.<cond>. */
		const struct ir_insn *nx = (i + 1u < bl->n) ? &bl->ins[i + 1u] : NULL;
		if (nx && nx->op == IR_CBR && nx->a[0].kind == IRO_REG &&
		    in->dst != IR_NONE && nx->a[0].reg == in->dst) {
			uint32_t tb = nx->succ[0], fb = nx->succ[1];
			/* Compare-to-zero -> cbz / cbnz, and signed sign-bit test -> tbz / tbnz */
			if (g->uses[in->dst] == 1 && !a64_is_float(t) && a64_reg_class(t) == A64C_GPR &&
			    ((a.kind == V_IMM && a.imm == 0 && c.kind != V_IMM) ||
			     (c.kind == V_IMM && c.imm == 0 && a.kind != V_IMM))) {
				int a_zero = a.kind == V_IMM && a.imm == 0;
				const struct val *v = a_zero ? &c : &a;
				uint32_t sz = a64_scalar_size(t);
				int sf = sz >= 8;
				if (in->op == IR_EQ || in->op == IR_NE) {
					int want_nz = in->op == IR_NE;
					int rx = load_gpr(g, v, 0, A64_SCR0);
					if (tb == next_blk) {
						if (want_nz)
							a64_emit_cbz_lbl(g->C, g->fn, sf, rx, g->blk_lbl[fb]);
						else
							a64_emit_cbnz_lbl(g->C, g->fn, sf, rx, g->blk_lbl[fb]);
					} else {
						if (want_nz)
							a64_emit_cbnz_lbl(g->C, g->fn, sf, rx, g->blk_lbl[tb]);
						else
							a64_emit_cbz_lbl(g->C, g->fn, sf, rx, g->blk_lbl[tb]);
						if (fb != next_blk)
							a64_emit_b_lbl(g->C, g->fn, g->blk_lbl[fb]);
					}
					g->skip_next = 1;
					break;
				}
				if (a64_is_signed(t) && tbz_safe(g)) {
					/* x < 0 / 0 > x -> tbnz sign bit; x >= 0 / 0 <= x -> tbz sign bit */
					int is_neg = (!a_zero && in->op == IR_LT) || (a_zero && in->op == IR_GT);
					int is_nonneg = (!a_zero && in->op == IR_GE) || (a_zero && in->op == IR_LE);
					if (is_neg || is_nonneg) {
						unsigned sbit = sf ? 63u : 31u;
						int rx = load_gpr(g, v, 0, A64_SCR0);
						if (tb == next_blk) {
							if (is_neg)
								a64_emit_tbz_lbl(g->C, g->fn, rx, sbit, g->blk_lbl[fb]);
							else
								a64_emit_tbnz_lbl(g->C, g->fn, rx, sbit, g->blk_lbl[fb]);
						} else {
							if (is_neg)
								a64_emit_tbnz_lbl(g->C, g->fn, rx, sbit, g->blk_lbl[tb]);
							else
								a64_emit_tbz_lbl(g->C, g->fn, rx, sbit, g->blk_lbl[tb]);
							if (fb != next_blk)
								a64_emit_b_lbl(g->C, g->fn, g->blk_lbl[fb]);
						}
						g->skip_next = 1;
						break;
					}
				}
			}
			emit_cmp_flags(g, t, &a, &c);
			if (g->uses[in->dst] != 1) {
				/* read again later: its cset too, the branch still on
				 * the flags (round 2: no cbz on the cset's register) */
				struct val d = dst_val(g, in);
				int rd = dst_gpr(&d, 0, A64_SCR0);
				EMIT(g, a64_cset(0, rd, cond));
				store_gpr(g, &d, 0, rd);
			}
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
		/* a cast to a narrower (or as wide) integer read once, by a cast
		 * of it to 8 bytes right after: that one extension from the
		 * narrow width, of the first's operand (`sxth x, w` once, not
		 * twice) */
		if (d.kind != V_NONE && i + 1u < bl->n && in->dst < g->f->nregs && g->uses[in->dst] == 1 &&
		    !(g->comb && (g->comb[g->pos + 1u].skip || g->comb[g->pos + 1u].adist)) &&
		    int_plain(ft) && int_plain(dt) && a64_scalar_size(dt) <= a64_scalar_size(ft) &&
		    a64_scalar_size(dt) < 8) {
			const struct ir_insn *c2 = &bl->ins[i + 1u];
			struct type *t2 = c2->dst != IR_NONE ? rty(g, c2->dst) : NULL;
			if (c2->op == IR_CAST && c2->a[0].kind == IRO_REG && c2->a[0].reg == in->dst &&
			    int_plain(t2) && a64_scalar_size(t2) == 8) {
				struct val d2 = dst_val(g, c2);
				if (d2.kind != V_NONE) {
					int ra = load_gpr(g, &a, 0, A64_SCR1);
					int rd2 = dst_gpr(&d2, 0, A64_SCR0);
					uint32_t s = a64_scalar_size(dt);
					if (a64_is_signed(dt))
						EMIT(g, s == 1 ? a64_sxtb(1, rd2, ra) : s == 2 ? a64_sxth(1, rd2, ra)
										: a64_sxtw(rd2, ra));
					else
						EMIT(g, s == 1 ? a64_uxtb(rd2, ra) : s == 2 ? a64_uxth(rd2, ra)
										: a64_mov_reg(0, rd2, ra));
					store_gpr(g, &d2, 0, rd2);
					g->skip_next = 1;
					break;
				}
			}
		}
		if (d.kind == V_STACK && a.kind == V_STACK && d.off == a.off && ft && dt && !a64_is_float(ft) &&
		    !a64_is_float(dt) && !a64_is_endian_be(ft) && !a64_is_endian_be(dt) && ft->kind != TY_BOOL &&
		    dt->kind != TY_BOOL && a64_scalar_size(dt) == 8 &&
		    (a64_scalar_size(ft) == 8 || (ft->kind == TY_INT && !a64_is_signed(ft) && a64_scalar_size(ft) <= 4)))
			break;   /* one value in one slot, its bits as they are (the allocator's one value): nothing */
		if (d.kind != V_NONE && dt && dt->kind == TY_INT && a64_scalar_size(dt) == 4 &&
		    !a64_is_endian_be(dt) && ft && ft->kind == TY_INT && a64_scalar_size(ft) == 8 &&
		    !a64_is_endian_be(ft) && in->a[0].kind == IRO_REG && g->ub[in->a[0].reg] <= 0xFFFFFFFFULL) {
			/* a 64-bit value below 2^32 is its own 32-bit form, zero above */
			int ra = load_gpr(g, &a, 0, dst_gpr(&d, 0, A64_SCR0));
			store_gpr(g, &d, 0, ra);
			break;
		}
		if (d.kind != V_NONE && dt && a64_scalar_size(dt) < 4 &&
		    (ub_type_max(dt) != UINT64_MAX || (g->stored_only && in->dst < g->f->nregs && g->stored_only[in->dst])) &&
		    ft && !a64_is_float(ft) && ft->kind != TY_BOOL && ft->kind != TY_FLOAT && !needs_norm(g, in) &&
		    !a64_is_endian_be(ft) && !a64_is_endian_be(dt)) {
			/* an unsigned value that fits the narrower type: itself */
			int ra = load_gpr(g, &a, 0, dst_gpr(&d, 0, A64_SCR0));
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
			if (!g->C->is_lib) {
				a64_emit_adrp_mem(g->C, g->fn, rd, a64_ldr_uimm(1, rd, rd, 0), 3u,
						  g->C->bss_ds_base_sym, 0);
			} else {
				a64_emit_adrp_add(g->C, g->fn, rd, g->C->bss_ds_base_sym, 0);
				EMIT(g, a64_ldr_uimm(1, rd, rd, 0));
			}
			store_gpr(g, &d, 0, rd);
			break;
		}
		uint32_t si = (in->glob && in->glob->id < g->C->nstatic_ids)
			      ? g->C->static_of_id[in->glob->id] : UINT32_MAX;
		if (si == UINT32_MAX)
			break;
		/* Fold IR_GLOBAL + immediate scalar load/store into 2-insn adrp + ldr/str [x, #lo12]. */
		if (!g->C->is_lib && i + 1u < bl->n && g->uses[in->dst] == 1 &&
		    !(g->comb && (g->comb[g->pos + 1u].skip || g->comb[g->pos + 1u].adist || g->comb[g->pos + 1u].root))) {
			const struct ir_insn *nx = &bl->ins[i + 1u];
			const struct a64_static *st = &g->C->statics[si];
			uint32_t align = st->align ? st->align : 1u;
			uint32_t sym = g->C->static_sym[si];
			if (nx->op == IR_LOAD && nx->space != IRS_IO && nx->a[0].kind == IRO_REG &&
			    nx->a[0].reg == in->dst && nx->dst != IR_NONE) {
				struct type *lt = rty(g, nx->dst);
				enum a64_rclass lc = lt ? a64_reg_class(lt) : A64C_NONE;
				uint32_t lsz = lc == A64C_F32 ? 4u : lc == A64C_F64 ? 8u
					: lc == A64C_GPR ? a64_scalar_size(lt) : 0u;
				if (lsz && lsz <= 8u && align >= lsz && st->size >= lsz && !a64_is_endian_be(lt)) {
					uint32_t scale = lsz == 1 ? 0u : lsz == 2 ? 1u : lsz == 4 ? 2u : 3u;
					struct val ld = dst_val(g, nx);
					if (ld.kind != V_NONE) {
						if (lc == A64C_F32 || lc == A64C_F64) {
							int rf = dst_fp(&ld, A64_FSCR0);
							a64_emit_adrp_mem(g->C, g->fn, A64_SCR1,
									  a64_ldr_fp_uimm(fsz_of(lc), rf, A64_SCR1, 0),
									  scale, sym, 0);
							store_fp(g, &ld, rf);
						} else {
							int rld = dst_gpr(&ld, 0, A64_SCR0);
							int sgn = a64_is_signed(lt);
							uint32_t mi = lsz == 1 ? (sgn ? a64_ldrsb_uimm(0, rld, A64_SCR1, 0)
										      : a64_ldrb_uimm(rld, A64_SCR1, 0))
								: lsz == 2 ? (sgn ? a64_ldrsh_uimm(0, rld, A64_SCR1, 0)
										  : a64_ldrh_uimm(rld, A64_SCR1, 0))
								: a64_ldr_uimm(lsz == 8u, rld, A64_SCR1, 0);
							a64_emit_adrp_mem(g->C, g->fn, A64_SCR1, mi, scale, sym, 0);
							store_gpr(g, &ld, 0, rld);
						}
					}
					g->skip_next = 1;
					break;
				}
			} else if (nx->op == IR_STORE && nx->space != IRS_IO && !g->C->check_roots &&
				   nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst) {
				struct type *vt = otype(g, &nx->a[1], pointee(g, &nx->a[0]));
				enum a64_rclass vc = vt ? a64_reg_class(vt) : A64C_NONE;
				uint32_t vsz = vc == A64C_F32 ? 4u : vc == A64C_F64 ? 8u
					: vc == A64C_GPR ? a64_scalar_size(vt) : 0u;
				if (vsz && vsz <= 8u && align >= vsz && st->size >= vsz && !a64_is_endian_be(vt)) {
					uint32_t scale = vsz == 1 ? 0u : vsz == 2 ? 1u : vsz == 4 ? 2u : 3u;
					struct val vv = val_of(g, &nx->a[1], vt);
					if (vc == A64C_F32 || vc == A64C_F64) {
						int rf = load_fp(g, &vv, A64_FSCR0);
						a64_emit_adrp_mem(g->C, g->fn, A64_SCR1,
								  a64_str_fp_uimm(fsz_of(vc), rf, A64_SCR1, 0),
								  scale, sym, 0);
					} else {
						int rv = load_gpr(g, &vv, 0, A64_SCR0);
						uint32_t mi = vsz == 1 ? a64_strb_uimm(rv, A64_SCR1, 0)
							: vsz == 2 ? a64_strh_uimm(rv, A64_SCR1, 0)
							: a64_str_uimm(vsz == 8u, rv, A64_SCR1, 0);
						a64_emit_adrp_mem(g->C, g->fn, A64_SCR1, mi, scale, sym, 0);
					}
					g->skip_next = 1;
					break;
				}
			}
		}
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
		uint32_t off = pt ? ir_field_offset(pt, in) : 0;
		struct val p = val_of(g, &in->a[0], t_uint_bits(64));
		int rp = load_gpr(g, &p, 0, A64_SCR0);
		const struct ir_insn *acc = fold_access_of(g, bl, i, in);
		if (acc && emit_folded_access(g, acc, rp, (int64_t)off, -1, 0)) {
			g->skip_next = 1 + g->widened;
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
			g->skip_next = 1 + g->widened;
			break;
		}
		if (acc && in->a[1].kind == IRO_REG && !off && log2_exact(es) >= 0) {
			struct val ix = val_of(g, &in->a[1], otype(g, &in->a[1], t_uint_bits(64)));
			int ri = load_gpr(g, &ix, 0, A64_SCR1);
			if (emit_folded_access(g, acc, rp, 0, ri, (unsigned)log2_exact(es))) {
				g->skip_next = 1 + g->widened;
				break;
			}
		}
		if (acc && in->a[1].kind == IRO_REG && off && log2_exact(es) >= 0) {
			/* a capacity array's element: base + index, then the access
			 * at the prefix's offset */
			struct val ix = val_of(g, &in->a[1], otype(g, &in->a[1], t_uint_bits(64)));
			int ri = load_gpr(g, &ix, 0, A64_SCR1);
			EMIT(g, a64_add_reg(1, A64_SCR0, rp, ri, A64_LSL, (unsigned)log2_exact(es)));
			if (emit_folded_access(g, acc, A64_SCR0, (int64_t)off, -1, 0)) {
				g->skip_next = 1 + g->widened;
				break;
			}
			int ra = dst_gpr(&d, 0, A64_SCR0);
			a64_emit_add_imm(g->C, g->fn, ra, A64_SCR0, (int64_t)off, A64_SCR1);
			store_gpr(g, &d, 0, ra);
			break;
		}
		/* an element's address straight into its register (no copy); a
		 * slice's into its pointer's when neither bound is there */
		int ra = in->op == IR_ELEM ? dst_gpr(&d, 0, A64_SCR0) : A64_SCR0;
		if (in->op == IR_MKSLICE && d.kind == V_REG) {
			struct val lo = val_of(g, &in->a[1], t_uint_bits(64));
			struct val hi = val_of(g, &in->a[2], t_uint_bits(64));
			if (!(lo.kind == V_REG && lo.r[0] == d.r[0]) && !(hi.kind == V_REG && hi.r[0] == d.r[0]))
				ra = d.r[0];
		}

		if (in->a[1].kind == IRO_IMM) {
			int64_t delta = (int64_t)off + in->a[1].imm * (int64_t)es;
			a64_emit_add_imm(g->C, g->fn, ra, rp, delta, A64_SCR1);
		} else {
			struct val ix = val_of(g, &in->a[1], otype(g, &in->a[1], t_uint_bits(64)));
			int ri = load_gpr(g, &ix, 0, A64_SCR1);
			int k = log2_exact(es);
			unsigned tz = es ? (unsigned)__builtin_ctz(es) : 0u;
			int k3 = es ? log2_exact((uint64_t)(es >> tz) - 1u) : -1;
			if (k == 0) {
				EMIT(g, a64_add_reg(1, ra, rp, ri, A64_LSL, 0));
			} else if (k > 0) {
				EMIT(g, a64_add_reg(1, ra, rp, ri, A64_LSL, (unsigned)k));
			} else if (k3 > 0 && tz <= 4) {
				/* (2^s + 1) 2^t bytes: i + (i << s), then shifted by t
				 * into the add (no multiply, docs/host.md §17) */
				EMIT(g, a64_add_reg(1, A64_SCR2, ri, ri, A64_LSL, (unsigned)k3));
				EMIT(g, a64_add_reg(1, ra, rp, A64_SCR2, A64_LSL, tz));
			} else {
				EMIT(g, a64_madd(1, ra, ri, const_reg(g, es, A64_SCR2), rp));
			}
			if (off)
				a64_emit_add_imm(g->C, g->fn, ra, ra, (int64_t)off, A64_SCR1);
		}

		if (in->op == IR_ELEM) {
			store_gpr(g, &d, 0, ra);
			break;
		}
		/* IR_MKSLICE: ptr in ra, len = hi - lo */
		struct val lo = val_of(g, &in->a[1], t_uint_bits(64));
		struct val hi = val_of(g, &in->a[2], t_uint_bits(64));
		if (d.kind == V_REG) {
			/* the length straight into its register (the pointer is in
			 * ra, the bounds read), then the pointer if it is not there */
			int rhi = load_gpr(g, &hi, 0, ra == A64_SCR1 ? A64_SCR2 : A64_SCR1);
			int rlo = load_gpr(g, &lo, 0, ra == A64_SCR2 || rhi == A64_SCR2 ? A64_SCR1 : A64_SCR2);
			EMIT(g, a64_sub_reg(1, d.r[1], rhi, rlo, A64_LSL, 0));
			if (d.r[0] != ra)
				EMIT(g, a64_mov_reg(1, d.r[0], ra));
			break;
		}
		/* Save ptr into SCR2 if SCR0 might be needed for hi/lo loads. */
		EMIT(g, a64_mov_reg(1, A64_SCR2, ra));
		int rhi = load_gpr(g, &hi, 0, A64_SCR0);
		int rlo = load_gpr(g, &lo, 0, A64_SCR1);
		EMIT(g, a64_sub_reg(1, A64_SCR0, rhi, rlo, A64_LSL, 0));
		/* d.r[0] = ptr (SCR2), d.r[1] = len (SCR0): the length first, as
		 * a slot too far for one str has its address made in SCR0 when
		 * the source is not SCR0 (store_gpr) */
		store_gpr(g, &d, 1, A64_SCR0);
		store_gpr(g, &d, 0, A64_SCR2);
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
		if (n <= A64_COPY_INLINE) {
			/* dst in SCR1 or its register, src in SCR2 or its: 32 bytes
			 * at a time through q30 and q31 (ldp, stp), then the tail */
			int rd = load_gpr(g, &dv, 0, A64_SCR1);
			int rs = load_gpr(g, &sv, 0, A64_SCR2);
			uint32_t o = 0;
			for (; o + 32u <= n; o += 32u) {
				EMIT(g, a64_ldp_fp(A64_FP_Q, A64_FSCR0, A64_FSCR1, rs, (int32_t)o));
				EMIT(g, a64_stp_fp(A64_FP_Q, A64_FSCR0, A64_FSCR1, rd, (int32_t)o));
			}
			while (o < n) {
				uint32_t rem = n - o;
				uint32_t step = rem >= 16 ? 16u : rem >= 8 ? 8u : rem >= 4 ? 4u : rem >= 2 ? 2u : 1u;
				if (step == 16) {
					EMIT(g, a64_ldr_fp_uimm(A64_FP_Q, A64_FSCR0, rs, o));
					EMIT(g, a64_str_fp_uimm(A64_FP_Q, A64_FSCR0, rd, o));
				} else if (step == 8) {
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
		if (ir_is_scalar(et) && (es == 1 || es == 2 || es == 4 || es == 8) &&
		    in->a[1].kind == IRO_IMM && (uint64_t)es * cnt <= A64_FILL_INLINE &&
		    a64_reg_class(et) == A64C_GPR) {
			/* a constant: its bytes in one 64-bit pattern (zero: xzr),
			 * 16 at a time with stp, the tail with smaller stores */
			uint64_t v = norm_imm((uint64_t)in->a[1].imm, et) & (es == 8 ? ~UINT64_C(0)
								   : ((UINT64_C(1) << (8u * es)) - 1u));
			for (uint32_t w = es; w < 8u; w *= 2u)
				v |= v << (8u * w);
			int rd = load_gpr(g, &dv, 0, A64_SCR1);
			int rv = A64_XZR;
			if (v) {
				a64_emit_mov_imm(g->C, g->fn, 1, A64_SCR0, v);
				rv = A64_SCR0;
			}
			uint32_t n = es * cnt, o = 0;
			for (; o + 16u <= n && o + 8u <= 504u; o += 16u)
				EMIT(g, a64_stp(1, rv, rv, rd, (int32_t)o));
			if (o + 16u <= n) {   /* past stp's reach (cannot happen: A64_FILL_INLINE) */
				a64_emit_add_imm(g->C, g->fn, A64_SCR1, rd, (int64_t)o, A64_SCR2);
				rd = A64_SCR1;
				n -= o;
				o = 0;
				for (; o + 16u <= n; o += 16u)
					EMIT(g, a64_stp(1, rv, rv, rd, (int32_t)o));
			}
			for (; o + 8u <= n; o += 8u)
				EMIT(g, a64_str_uimm(1, rv, rd, o));
			for (; o + 4u <= n; o += 4u)
				EMIT(g, a64_str_uimm(0, rv, rd, o));
			for (; o + 2u <= n; o += 2u)
				EMIT(g, a64_strh_uimm(rv, rd, o));
			for (; o < n; o++)
				EMIT(g, a64_strb_uimm(rv, rd, o));
			break;
		}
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
		} else if (a64_reg_class(et) == A64C_V128 && (es == 8 || es == 16)) {
			/* a native vector (docs/simd.md §6), in a q (d) register:
			 * stored cnt times; its value is no address to copy from */
			int rv = a64_v_src(g, &in->a[1], et, A64_FSCR0);
			int rd = load_gpr(g, &dv, 0, A64_SCR1);
			int sz = es == 16 ? A64_FP_Q : A64_FP_D;
			if (cnt <= 8u) {
				for (uint32_t k = 0; k < cnt; k++)
					EMIT(g, a64_str_fp_uimm(sz, rv, rd, k * es));
			} else {
				if (rd != A64_SCR1)
					EMIT(g, a64_mov_reg(1, A64_SCR1, rd));
				a64_emit_mov_imm(g->C, g->fn, 1, A64_SCR2, cnt);
				uint32_t lp = a64_label_new(g->C, g->fn);
				a64_label_place(g->fn, lp);
				EMIT(g, a64_str_fp_post(sz, rv, A64_SCR1, (int32_t)es));
				EMIT(g, a64_subs_imm(1, A64_SCR2, A64_SCR2, 1, 0));
				a64_emit_bcond_lbl(g->C, g->fn, A64_NE, lp);
			}
		} else if (a64_reg_class(et) == A64C_PAIR) {
			/* a fat reference (&[T], Str) in two registers: both words
			 * stored cnt times with stp; its value is no address to
			 * copy from. x0-x3 are free: a64_ra.c counts this fill a
			 * call. */
			struct val ev = val_of(g, &in->a[1], et);
			struct pm m[3];
			int nm = pm_add_val(m, 0, &dv, A64_X0);
			nm = pm_add_val(m, nm, &ev, A64_X1);
			pmove(g, m, nm);
			if (cnt <= 8u) {
				for (uint32_t k = 0; k < cnt; k++)
					EMIT(g, a64_stp(1, A64_X1, A64_X2, A64_X0, (int32_t)(k * es)));
			} else {
				a64_emit_mov_imm(g->C, g->fn, 1, A64_X3, cnt);
				uint32_t lp = a64_label_new(g->C, g->fn);
				a64_label_place(g->fn, lp);
				EMIT(g, a64_stp_post(1, A64_X1, A64_X2, A64_X0, (int32_t)es));
				EMIT(g, a64_subs_imm(1, A64_X3, A64_X3, 1, 0));
				a64_emit_bcond_lbl(g->C, g->fn, A64_NE, lp);
			}
		} else {
			/* Aggregate fill. Only unroll small arrays: a table of 65536
			 * records can otherwise exceed a conditional branch's reach.
			 * RA counts the fill as a call, and our private memcpy helper
			 * only clobbers x0-x2, x16 and x17 (a64_rt.c). */
			struct val ev = val_of(g, &in->a[1], t_uint_bits(64));
			uint32_t mcp = a64_need_helper(g->C, A64H_MEMCPY);
			if (cnt > 8u) {
				struct pm m[2];
				int nm = pm_add_val(m, 0, &dv, A64_X3);
				nm = pm_add_val(m, nm, &ev, A64_X4);
				pmove(g, m, nm);
				a64_emit_mov_imm(g->C, g->fn, 1, A64_X5, cnt);
				uint32_t lp = a64_label_new(g->C, g->fn);
				a64_label_place(g->fn, lp);
				EMIT(g, a64_mov_reg(1, A64_X0, A64_X3));
				EMIT(g, a64_mov_reg(1, A64_X1, A64_X4));
				a64_emit_mov_imm(g->C, g->fn, 1, A64_X2, es);
				a64_emit_bl_sym(g->C, g->fn, mcp);
				a64_emit_add_imm(g->C, g->fn, A64_X3, A64_X3, es, A64_SCR0);
				EMIT(g, a64_subs_imm(1, A64_X5, A64_X5, 1, 0));
				a64_emit_bcond_lbl(g->C, g->fn, A64_NE, lp);
				break;
			}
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
		if (ir_is_niche(t)) {
			/* 0 is None; a pool link is its width's bytes, not a pointer's */
			uint32_t sz = a64_scalar_size(t->a);
			if (sz == 1)
				EMIT(g, a64_ldrb_uimm(A64_SCR0, rbase, 0));
			else if (sz == 2)
				EMIT(g, a64_ldrh_uimm(A64_SCR0, rbase, 0));
			else
				EMIT(g, a64_ldr_uimm(1, A64_SCR0, rbase, 0));
			/* read once, by an eq or ne with 0 or 1 that a cbr right
			 * after reads alone (or by that cbr itself): cbz or cbnz on
			 * the link (docs/host.md §17) */
			int nz = -1;
			const struct ir_insn *br = NULL;
			const struct ir_insn *c1 = i + 1u < bl->n ? &bl->ins[i + 1u] : NULL;
			if (g->uses[in->dst] == 1 && c1 && c1->op == IR_CBR && c1->a[0].kind == IRO_REG &&
			    c1->a[0].reg == in->dst) {
				nz = 1;
				br = c1;
			} else if (g->uses[in->dst] == 1 && c1 && (c1->op == IR_EQ || c1->op == IR_NE) &&
				   c1->n == 2 && c1->dst != IR_NONE && c1->dst < g->f->nregs &&
				   g->uses[c1->dst] == 1 && i + 2u < bl->n) {
				const struct ir_insn *c2 = &bl->ins[i + 2u];
				int k = c1->a[0].kind == IRO_REG && c1->a[0].reg == in->dst ? 1 : 0;
				const struct ir_opnd *o = &c1->a[k], *t0 = &c1->a[1 - k];
				if (t0->kind == IRO_REG && t0->reg == in->dst && o->kind == IRO_IMM &&
				    (o->imm == 0 || o->imm == 1) && c2->op == IR_CBR &&
				    c2->a[0].kind == IRO_REG && c2->a[0].reg == c1->dst) {
					nz = (o->imm == 1) == (c1->op == IR_EQ);
					br = c2;
				}
			}
			if (br && !(g->comb && (g->comb[g->pos + 1u].skip || g->comb[g->pos + 1u].adist))) {
				int sf = sz > 4;
				uint32_t tb = br->succ[0], fb = br->succ[1];
				if (tb == next_blk) {
					if (nz)
						a64_emit_cbz_lbl(g->C, g->fn, sf, A64_SCR0, g->blk_lbl[fb]);
					else
						a64_emit_cbnz_lbl(g->C, g->fn, sf, A64_SCR0, g->blk_lbl[fb]);
				} else {
					if (nz)
						a64_emit_cbnz_lbl(g->C, g->fn, sf, A64_SCR0, g->blk_lbl[tb]);
					else
						a64_emit_cbz_lbl(g->C, g->fn, sf, A64_SCR0, g->blk_lbl[tb]);
					if (fb != next_blk)
						a64_emit_b_lbl(g->C, g->fn, g->blk_lbl[fb]);
				}
				g->skip_next = br == c1 ? 1 : 2;
				break;
			}
			EMIT(g, a64_cmp_imm(1, A64_SCR0, 0, 0));
			EMIT(g, a64_cset(0, rd, A64_NE));
		} else {
			uint32_t ts = ir_tag_size(t);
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
		if (ir_is_niche(t)) {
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
		uint32_t ts = ir_tag_size(t);
		struct val p = val_of(g, &in->a[0], t_uint_bits(64));
		int rbase = load_gpr(g, &p, 0, A64_SCR1);
		int rk = A64_XZR;   /* tag 0: xzr */
		if (in->k) {
			a64_emit_mov_imm(g->C, g->fn, 0, A64_SCR0, in->k);
			rk = A64_SCR0;
		}
		if (ts == 1)
			EMIT(g, a64_strb_uimm(rk, rbase, 0));
		else if (ts == 2)
			EMIT(g, a64_strh_uimm(rk, rbase, 0));
		else
			EMIT(g, a64_str_uimm(0, rk, rbase, 0));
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
		gen_check(g, bl, i, in);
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
		} else if (fa->ret_hfa && g->res_slot != UINT32_MAX) {
			/* an HFA to a C caller: its members in v0.. (docs/cabi.md §4.2) */
			uint32_t es = fa->ret_hfa_d ? 8u : 4u;
			for (uint32_t w = 0; w < fa->ret_hfa; w++)
				a64_emit_sp_load_fp(g->C, g->fn, fa->ret_hfa_d ? A64_FP_D : A64_FP_S, (int)w,
						    g->res_slot + es * w, A64_SCR0);
		} else if (fa->ret_agg && g->res_slot != UINT32_MAX) {
			a64_emit_sp_load_gpr(g->C, g->fn, 1, A64_X0, g->res_slot, A64_SCR0);
			if (fa->ret_size > 8u)
				a64_emit_sp_load_gpr(g->C, g->fn, 1, A64_X1, g->res_slot + 8u, A64_SCR0);
		}
		if (g->sw_r && g->sw_r[b]) {   /* no frame to undo (shrink-wrapped) */
			EMIT(g, a64_ret(A64_LR));
			break;
		}
		/* Emit direct ret when frameless; otherwise jump to epilogue unless last. */
		if (b + 1u < g->f->nblocks || i + 1u < bl->n) {
			if (g->frame == 0)
				EMIT(g, a64_ret(A64_LR));
			else
				a64_emit_b_lbl(g->C, g->fn, g->epi_lbl);
		}
		break;
	}

	case IR_ISR_EXIT:
		if (b + 1u < g->f->nblocks || i + 1u < bl->n) {
			if (g->frame == 0)
				EMIT(g, a64_ret(A64_LR));
			else
				a64_emit_b_lbl(g->C, g->fn, g->epi_lbl);
		}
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
