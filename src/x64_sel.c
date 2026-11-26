/* Instruction selection, frame layout, and two-operand lowering for the
 * x86-64 backend (Phase 4, Task 69).
 *
 * Supports System V AMD64 and Win64 ABIs, SSE2 scalar floating point (f32/f64),
 * RIP-relative statics and GOT calls, direct memory-immediate FIELD_RMW,
 * lock-prefixed atomics, and direct Linux x86-64 syscall lowering. */

#include "x64_impl.h"
#include "diag.h"

#include <string.h>

static inline uint32_t align_up32(uint32_t v, uint32_t a)
{
	return (v + a - 1u) & ~(a - 1u);
}

static uint32_t popcount32(uint32_t m)
{
	uint32_t c = 0;
	while (m) {
		m &= m - 1u;
		c++;
	}
	return c;
}

/* ---- Operand loading & storing helpers ---- */

static uint8_t reg_sz_of(const struct ir_func *f, uint32_t v)
{
	if (v == IR_NONE || v >= f->nregs)
		return X64_SZ64;
	uint8_t s = x64_scalar_sz(f->regs[v].ty);
	return s ? s : X64_SZ64;
}

/* Returns a GPR holding opnd `o` (loading into `tmp` if immediate or spilled). */
static uint8_t load_gpr(struct x64_cg *g, struct ir_opnd o, uint8_t sz, uint8_t tmp)
{
	if (o.kind == IRO_IMM) {
		x64_em_mov_ri(g->C, sz, tmp, o.imm);
		return tmp;
	}
	const struct x64_loc *l = &g->ra.loc[o.reg];
	if (l->kind == X64L_GPR)
		return l->reg;
	if (l->kind == X64L_STACK) {
		x64_em_mov_rm(g->C, sz, tmp, x64_mem_disp(X64_RBP, l->rbp_off));
		return tmp;
	}
	x64_em_mov_ri(g->C, sz, tmp, 0);
	return tmp;
}

static void load_gpr_into(struct x64_cg *g, struct ir_opnd o, uint8_t sz, uint8_t dst)
{
	if (o.kind == IRO_IMM) {
		x64_em_mov_ri(g->C, sz, dst, o.imm);
		return;
	}
	const struct x64_loc *l = &g->ra.loc[o.reg];
	if (l->kind == X64L_GPR) {
		if (l->reg != dst)
			x64_em_mov_rr(g->C, sz, dst, l->reg);
	} else if (l->kind == X64L_STACK) {
		x64_em_mov_rm(g->C, sz, dst, x64_mem_disp(X64_RBP, l->rbp_off));
	}
}

/* Returns destination GPR for vreg `v` (or `tmp` if spilled). */
static uint8_t dst_gpr(struct x64_cg *g, uint32_t v, uint8_t tmp)
{
	if (v == IR_NONE || v >= g->f->nregs)
		return tmp;
	const struct x64_loc *l = &g->ra.loc[v];
	return (l->kind == X64L_GPR) ? l->reg : tmp;
}

static void store_gpr(struct x64_cg *g, uint32_t v, uint8_t sz, uint8_t src)
{
	if (v == IR_NONE || v >= g->f->nregs)
		return;
	const struct x64_loc *l = &g->ra.loc[v];
	if (l->kind == X64L_GPR) {
		if (l->reg != src)
			x64_em_mov_rr(g->C, sz, l->reg, src);
	} else if (l->kind == X64L_STACK) {
		x64_em_mov_mr(g->C, sz, x64_mem_disp(X64_RBP, l->rbp_off), src);
	}
}

/* FP operand loading & storing helpers. */
static uint8_t load_xmm(struct x64_cg *g, struct ir_opnd o, int is_f64, uint8_t tmp)
{
	enum x64_sse_op mv = is_f64 ? X64_SSE_MOVSD : X64_SSE_MOVSS;
	if (o.kind == IRO_REG && o.reg < g->f->nregs && g->f->regs[o.reg].ty &&
	    g->f->regs[o.reg].ty->kind == TY_SIMD) {   /* a vector (docs/simd.md §7) */
		const struct x64_loc *vl = &g->ra.loc[o.reg];
		if (vl->kind == X64L_XMM)
			return vl->reg;
		if (vl->kind == X64L_STACK)
			x64_xmov_rm(g->C, x64_xkind(g->f->regs[o.reg].ty), tmp,
				    x64_mem_disp(X64_RBP, vl->rbp_off));
		return tmp;
	}
	if (o.kind == IRO_IMM) {
		if (o.imm == 0) {
			x64_em_sse_rr(g->C, is_f64 ? X64_SSE_XORPD : X64_SSE_XORPS, tmp, tmp);
			return tmp;
		}
		if (is_f64) {
			x64_em_mov_ri(g->C, X64_SZ64, X64_SCR0, o.imm);
			struct x64_mi *m = x64_emit(g->C, XM_MOVD_XR);
			m->sz = X64_SZ64; m->rd = tmp; m->rs = X64_SCR0;
		} else {
			x64_em_mov_ri(g->C, X64_SZ32, X64_SCR0, (int32_t)o.imm);
			struct x64_mi *m = x64_emit(g->C, XM_MOVD_XR);
			m->sz = X64_SZ32; m->rd = tmp; m->rs = X64_SCR0;
		}
		return tmp;
	}
	const struct x64_loc *l = &g->ra.loc[o.reg];
	if (l->kind == X64L_XMM)
		return l->reg;
	if (l->kind == X64L_STACK) {
		x64_em_sse_rm(g->C, mv, tmp, x64_mem_disp(X64_RBP, l->rbp_off));
		return tmp;
	}
	return tmp;
}

static uint8_t dst_xmm(struct x64_cg *g, uint32_t v, uint8_t tmp)
{
	if (v == IR_NONE || v >= g->f->nregs)
		return tmp;
	const struct x64_loc *l = &g->ra.loc[v];
	return (l->kind == X64L_XMM) ? l->reg : tmp;
}

static void store_xmm(struct x64_cg *g, uint32_t v, int is_f64, uint8_t src)
{
	if (v == IR_NONE || v >= g->f->nregs)
		return;
	enum x64_sse_op mv = is_f64 ? X64_SSE_MOVSD : X64_SSE_MOVSS;
	if (g->f->regs[v].ty && g->f->regs[v].ty->kind == TY_SIMD) {   /* docs/simd.md §7 */
		const struct x64_loc *vl = &g->ra.loc[v];
		int k = x64_xkind(g->f->regs[v].ty);
		if (vl->kind == X64L_XMM)
			x64_xmov_rr(g->C, k, vl->reg, src);
		else if (vl->kind == X64L_STACK)
			x64_xmov_mr(g->C, k, x64_mem_disp(X64_RBP, vl->rbp_off), src);
		return;
	}
	const struct x64_loc *l = &g->ra.loc[v];
	if (l->kind == X64L_XMM) {
		if (l->reg != src)
			x64_em_sse_rr(g->C, mv, l->reg, src);
	} else if (l->kind == X64L_STACK) {
		x64_em_sse_mr(g->C, mv, x64_mem_disp(X64_RBP, l->rbp_off), src);
	}
}

/* ---- What x64_simd.c reads and writes values through ---------------------- */

uint8_t x64_v_src(struct x64_cg *g, struct ir_opnd o, uint8_t scratch)
{
	return load_xmm(g, o, o.kind == IRO_REG && o.reg < g->f->nregs &&
			x64_xkind(g->f->regs[o.reg].ty) == 1, scratch);
}

uint8_t x64_v_dst(struct x64_cg *g, uint32_t v, uint8_t scratch)
{
	return dst_xmm(g, v, scratch);
}

void x64_v_put(struct x64_cg *g, uint32_t v, uint8_t reg)
{
	store_xmm(g, v, v < g->f->nregs && g->f->regs[v].ty && g->f->regs[v].ty->bits == 64, reg);
}

uint8_t x64_x_src(struct x64_cg *g, struct ir_opnd o, uint8_t sz, uint8_t scratch)
{
	return load_gpr(g, o, sz, scratch);
}

uint8_t x64_x_dst(struct x64_cg *g, uint32_t v, uint8_t scratch)
{
	return dst_gpr(g, v, scratch);
}

void x64_x_put(struct x64_cg *g, uint32_t v, uint8_t sz, uint8_t reg)
{
	store_gpr(g, v, sz, reg);
}

int x64_uses_ymm(const struct x64_cg *g)
{
	for (uint32_t r = 0; r < g->f->nregs; r++)
		if (x64_xkind(g->f->regs[r].ty) == 3)
			return 1;
	return 0;
}

static uint32_t fp_sign_mask_sym(struct x64_ctx *C, int is_f64)
{
	if (is_f64) {
		if (C->f64_neg_sym == UINT32_MAX) {
			static const uint8_t mask[16] = {
				0, 0, 0, 0, 0, 0, 0, 0x80, 0, 0, 0, 0, 0, 0, 0, 0
			};
			C->f64_neg_sym = x64_add_rodata(C, ".L_f64_neg", mask, 16, 16);
		}
		return C->f64_neg_sym;
	}
	if (C->f32_neg_sym == UINT32_MAX) {
		static const uint8_t mask[16] = {
			0, 0, 0, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
		};
		C->f32_neg_sym = x64_add_rodata(C, ".L_f32_neg", mask, 16, 16);
	}
	return C->f32_neg_sym;
}

static void emit_trap_jump(struct x64_cg *g, enum x64_cc cc, uint8_t reason)
{
	uint32_t skip = x64_new_label(g->C);
	x64_em_jcc(g->C, (enum x64_cc)(cc ^ 1u), skip);
	x64_em_mov_ri(g->C, X64_SZ32, X64_RDI, (int64_t)reason);
	x64_em_call_sym(g->C, x64_trap_sym(g->C));
	x64_place_label(g->C, skip);
	g->C->img->trap_sites++;
}

static enum x64_cc cmp_cc(uint16_t op, int is_signed)
{
	switch (op) {
	case IR_EQ: return X64_CC_E;
	case IR_NE: return X64_CC_NE;
	case IR_LT: return is_signed ? X64_CC_L  : X64_CC_B;
	case IR_LE: return is_signed ? X64_CC_LE : X64_CC_BE;
	case IR_GT: return is_signed ? X64_CC_G  : X64_CC_A;
	case IR_GE: return is_signed ? X64_CC_GE : X64_CC_AE;
	default:    return X64_CC_E;
	}
}

/* ---- The host boundary (docs/host.md §9) ---- */

/* syscall.NAME(nr, a0..a5): rdi, rsi, rdx, r10, r8, r9, the number in rax,
 * `syscall`; import.SYM(a0..a5): the SysV argument registers and a call
 * through SYM's GOT slot. Every operand is an i64 word: each is pushed,
 * then popped into its register, so no source is overwritten before it is
 * read (r10, a syscall argument, is also a scratch register). */
static void emit_host_call(struct x64_cg *g, const struct ir_insn *in)
{
	static const uint8_t sregs[6] = {X64_RDI, X64_RSI, X64_RDX, X64_R10, X64_R8, X64_R9};
	static const uint8_t cregs[6] = {X64_RDI, X64_RSI, X64_RDX, X64_RCX, X64_R8, X64_R9};
	int sys = in->aux == IRI_SYSCALL;
	const struct host_manifest *hm = g->C->img->hm;
	uint32_t first = sys ? 1u : 0u, n = in->n - first;
	if ((sys && (!hm || hm->boundary != HOST_BOUNDARY_SYSCALL)) || (!sys && hm && hm->os == HOST_OS_WINDOWS) ||
	    n > 6) {
		error_at(in->sp, "x86-64: %s is not supported", sys ? "a raw system call off Linux"
			 : n > 6 ? "an import of more than six words" : "a Windows import at the host boundary");
		return;
	}
	for (uint32_t k = 0; k < n; k++) {
		uint8_t r = load_gpr(g, in->a[first + k], X64_SZ64, X64_SCR1);
		struct x64_mi *ps = x64_emit(g->C, XM_PUSH_R);
		ps->rd = r;
	}
	for (uint32_t k = n; k-- > 0;) {
		struct x64_mi *pp = x64_emit(g->C, XM_POP_R);
		pp->rd = sys ? sregs[k] : cregs[k];
	}
	if (sys) {
		x64_em_mov_ri(g->C, X64_SZ32, X64_RAX, in->a[0].imm);
		x64_emit(g->C, XM_SYSCALL);
	} else {
		x64_em_mov_ri(g->C, X64_SZ32, X64_RAX, 0);   /* no vector registers (a variadic callee) */
		x64_em_call_got(g->C, x64_get_import_sym(g->C, in->name));
	}
	if (in->dst != IR_NONE)
		store_gpr(g, in->dst, X64_SZ64, X64_RAX);
}

/* ---- Call lowering (SysV64 & Win64) ---- */

static void emit_call(struct x64_cg *g, const struct ir_insn *in, int ptr)
{
	struct ir_func *callee = in->callee;
	if (!callee)
		return;

	const struct x64_cc_info *cc = &g->C->abi_info;
	const struct x64_abi *cabi = &g->C->fn_abi[callee->mark];
	uint32_t arg_idx = 0;

	/* Pass sret pointer in arg 0 if aggregate return. */
	if (cabi->sret_in_reg && in->sret != IR_NONE) {
		load_gpr_into(g, (struct ir_opnd){ IRO_REG, in->sret, 0 }, X64_SZ64, cc->gpr_args[0]);
		arg_idx = 1;
	}

	/* Place stack arguments first (above shadow space). */
	for (uint32_t k = 0; k < in->n && (k + arg_idx) < cabi->np; k++) {
		uint32_t p = k + arg_idx;
		if (cabi->reg[p] >= 0)
			continue;
		int32_t off = (int32_t)(cc->shadow_bytes + cabi->stack_off[p]);
		if (cabi->is_fp[p]) {
			int is_f64 = in->a[k].kind == IRO_REG ? x64_xkind(g->f->regs[in->a[k].reg].ty) : 0;
			uint8_t xr = load_xmm(g, in->a[k], is_f64 == 1, X64_FSCR0);
			x64_xmov_mr(g->C, is_f64, x64_mem_disp(X64_RSP, off), xr);
		} else {
			uint8_t r = load_gpr(g, in->a[k], X64_SZ64, X64_SCR0);
			x64_em_mov_mr(g->C, X64_SZ64, x64_mem_disp(X64_RSP, off), r);
		}
	}

	/* Place register arguments using parallel-move resolution to avoid cycles. */
	uint8_t g_dst[6], g_src[6];
	int g_n = 0;
	uint8_t x_dst[8], x_src[8], x_f64[8];
	int x_n = 0;

	for (uint32_t k = 0; k < in->n && (k + arg_idx) < cabi->np; k++) {
		uint32_t p = k + arg_idx;
		if (cabi->reg[p] < 0)
			continue;
		if (in->a[k].kind == IRO_REG) {
			const struct x64_loc *L = &g->ra.loc[in->a[k].reg];
			if (cabi->is_fp[p] && L->kind == X64L_XMM) {
				x_dst[x_n] = (uint8_t)cabi->reg[p];
				x_src[x_n] = L->reg;
				x_f64[x_n] = (uint8_t)x64_xkind(g->f->regs[in->a[k].reg].ty);
				x_n++;
			} else if (!cabi->is_fp[p] && L->kind == X64L_GPR) {
				g_dst[g_n] = (uint8_t)cabi->reg[p];
				g_src[g_n] = L->reg;
				g_n++;
			}
		}
	}

	/* Resolve GPR register-to-register moves. */
	uint8_t g_done[6] = { 0 };
	for (;;) {
		int progress = 0, rem = -1;
		for (int i = 0; i < g_n; i++) {
			if (g_done[i])
				continue;
			if (g_dst[i] == g_src[i]) {
				g_done[i] = 1;
				progress = 1;
				continue;
			}
			rem = i;
			int blocked = 0;
			for (int j = 0; j < g_n; j++) {
				if (!g_done[j] && j != i && g_src[j] == g_dst[i]) {
					blocked = 1;
					break;
				}
			}
			if (!blocked) {
				x64_em_mov_rr(g->C, X64_SZ64, g_dst[i], g_src[i]);
				g_done[i] = 1;
				progress = 1;
			}
		}
		if (!progress) {
			if (rem < 0)
				break;
			/* Break a cycle through X64_SCR0. */
			uint8_t saved = g_src[rem];
			x64_em_mov_rr(g->C, X64_SZ64, X64_SCR0, saved);
			for (int j = 0; j < g_n; j++) {
				if (!g_done[j] && g_src[j] == saved)
					g_src[j] = X64_SCR0;
			}
		}
	}

	/* Resolve XMM register-to-register moves. */
	uint8_t x_done[8] = { 0 };
	for (;;) {
		int progress = 0, rem = -1;
		for (int i = 0; i < x_n; i++) {
			if (x_done[i])
				continue;
			if (x_dst[i] == x_src[i]) {
				x_done[i] = 1;
				progress = 1;
				continue;
			}
			rem = i;
			int blocked = 0;
			for (int j = 0; j < x_n; j++) {
				if (!x_done[j] && j != i && x_src[j] == x_dst[i]) {
					blocked = 1;
					break;
				}
			}
			if (!blocked) {
				x64_xmov_rr(g->C, x_f64[i], x_dst[i], x_src[i]);
				x_done[i] = 1;
				progress = 1;
			}
		}
		if (!progress) {
			if (rem < 0)
				break;
			uint8_t saved = x_src[rem];
			x64_xmov_rr(g->C, x_f64[rem], X64_FSCR0, saved);
			for (int j = 0; j < x_n; j++) {
				if (!x_done[j] && x_src[j] == saved)
					x_src[j] = X64_FSCR0;
			}
		}
	}

	/* Now load immediate / stack-spilled register arguments. */
	for (uint32_t k = 0; k < in->n && (k + arg_idx) < cabi->np; k++) {
		uint32_t p = k + arg_idx;
		if (cabi->reg[p] < 0)
			continue;
		if (cabi->is_fp[p]) {
			if (in->a[k].kind == IRO_REG && g->ra.loc[in->a[k].reg].kind == X64L_XMM)
				continue;
			int is_f64 = in->a[k].kind == IRO_REG ? x64_xkind(g->f->regs[in->a[k].reg].ty) : 0;
			uint8_t xr = load_xmm(g, in->a[k], is_f64 == 1, (uint8_t)cabi->reg[p]);
			if (xr != (uint8_t)cabi->reg[p])
				x64_xmov_rr(g->C, is_f64, (uint8_t)cabi->reg[p], xr);
		} else {
			if (in->a[k].kind == IRO_REG && g->ra.loc[in->a[k].reg].kind == X64L_GPR)
				continue;
			load_gpr_into(g, in->a[k], X64_SZ64, (uint8_t)cabi->reg[p]);
		}
	}

	/* Emit direct call or GOT-indirect call for external C imports; a
	 * #[dispatch] body through the pointer in r11 (docs/simd.md §8). */
	if (x64_uses_ymm(g))
		x64_em_raw(g->C, (const uint8_t *)"\xc5\xf8\x77", 3);   /* vzeroupper */
	uint32_t sym = g->C->fn_sym[callee->mark];
	if (ptr) {
		struct x64_mi *cm = x64_emit(g->C, XM_CALL_R);
		cm->rd = X64_SCR1;
	} else if ((callee->flags & IRF_EXTERN) &&
	    (g->C->img->flags & (X64_F_DYNAMIC | X64_F_SHARED))) {
		x64_em_call_got(g->C, sym);
	} else {
		x64_em_call_sym(g->C, sym);
	}

	/* Capture scalar return value. */
	if (in->dst != IR_NONE) {
		if (x64_is_fp(g->f->regs[in->dst].ty)) {
			int is_f64 = g->f->regs[in->dst].ty->bits == 64;
			store_xmm(g, in->dst, is_f64, X64_XMM0);
		} else {
			uint8_t dsz = reg_sz_of(g->f, in->dst);
			store_gpr(g, in->dst, dsz < X64_SZ32 ? X64_SZ32 : dsz, X64_RAX);
		}
	}
}

/* ---- Single IR instruction selection ---- */

static void emit_bin_int(struct x64_cg *g, const struct ir_insn *in, enum x64_alu aop, int comm)
{
	uint8_t sz = reg_sz_of(g->f, in->dst);
	uint8_t osz = sz < X64_SZ32 ? X64_SZ32 : sz;
	uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);

	/* Fast immediate rhs path. */
	if (in->a[1].kind == IRO_IMM &&
	    in->a[1].imm >= INT32_MIN && in->a[1].imm <= INT32_MAX) {
		load_gpr_into(g, in->a[0], osz, dr);
		x64_em_alu_ri(g->C, aop, osz, dr, (int32_t)in->a[1].imm);
		store_gpr(g, in->dst, osz, dr);
		return;
	}

	uint8_t rb = load_gpr(g, in->a[1], osz, X64_SCR1);
	if (in->a[0].kind == IRO_REG && g->ra.loc[in->a[0].reg].kind == X64L_GPR &&
	    g->ra.loc[in->a[0].reg].reg == dr) {
		x64_em_alu_rr(g->C, aop, osz, dr, rb);
	} else if (comm && rb == dr) {
		uint8_t ra = load_gpr(g, in->a[0], osz, X64_SCR1);
		x64_em_alu_rr(g->C, aop, osz, dr, ra);
	} else {
		/* Two-operand copy insertion, protecting rhs if rb == dr. */
		if (rb == dr) {
			x64_em_mov_rr(g->C, osz, X64_SCR1, rb);
			rb = X64_SCR1;
		}
		load_gpr_into(g, in->a[0], osz, dr);
		x64_em_alu_rr(g->C, aop, osz, dr, rb);
	}
	store_gpr(g, in->dst, osz, dr);
}

static void emit_bin_fp(struct x64_cg *g, const struct ir_insn *in,
			enum x64_sse_op op32, enum x64_sse_op op64, int comm)
{
	int is_f64 = g->f->regs[in->dst].ty->bits == 64;
	enum x64_sse_op sop = is_f64 ? op64 : op32;
	enum x64_sse_op mv  = is_f64 ? X64_SSE_MOVSD : X64_SSE_MOVSS;
	uint8_t dr = dst_xmm(g, in->dst, X64_FSCR0);
	uint8_t rb = load_xmm(g, in->a[1], is_f64, X64_FSCR1);
	uint8_t ra = load_xmm(g, in->a[0], is_f64, X64_FSCR0);

	if (ra == dr) {
		x64_em_sse_rr(g->C, sop, dr, rb);
	} else if (comm && rb == dr) {
		x64_em_sse_rr(g->C, sop, dr, ra);
	} else {
		if (rb == dr) {
			x64_em_sse_rr(g->C, mv, X64_FSCR1, rb);
			rb = X64_FSCR1;
		}
		if (ra != dr)
			x64_em_sse_rr(g->C, mv, dr, ra);
		x64_em_sse_rr(g->C, sop, dr, rb);
	}
	store_xmm(g, in->dst, is_f64, dr);
}

static void emit_field_rmw(struct x64_cg *g, const struct ir_insn *in)
{
	uint8_t base = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
	uint8_t sz = in->ty ? (uint8_t)x64_type_size(in->ty) : X64_SZ32;
	if (sz != X64_SZ8 && sz != X64_SZ16 && sz != X64_SZ32 && sz != X64_SZ64)
		sz = X64_SZ32;
	struct x64_mem m = x64_mem_disp(base, 0);

	/* Direct memory-immediate `or` / `and` when field value is constant. */
	if (in->n >= 2 && in->a[1].kind == IRO_IMM) {
		uint32_t bits = ((uint32_t)in->a[1].imm << in->k) & in->mask;
		uint32_t clear_mask = in->keep;
		if ((clear_mask & in->mask) == 0u) {
			if (bits == in->mask) {
				x64_em_alu_mi(g->C, X64_ALU_OR, sz, m, (int32_t)bits);
				return;
			}
			if (bits == 0u) {
				x64_em_alu_mi(g->C, X64_ALU_AND, sz, m, (int32_t)clear_mask);
				return;
			}
			x64_em_alu_mi(g->C, X64_ALU_AND, sz, m, (int32_t)clear_mask);
			x64_em_alu_mi(g->C, X64_ALU_OR, sz, m, (int32_t)bits);
			return;
		}
	}

	/* General load-modify-store sequence. */
	x64_em_mov_rm(g->C, sz, X64_SCR1, m);
	x64_em_alu_ri(g->C, X64_ALU_AND, sz < X64_SZ32 ? X64_SZ32 : sz, X64_SCR1, (int32_t)in->keep);
	if (in->n >= 2) {
		if (in->a[1].kind == IRO_IMM) {
			uint32_t bits = ((uint32_t)in->a[1].imm << in->k) & in->mask;
			if (bits)
				x64_em_alu_ri(g->C, X64_ALU_OR, sz < X64_SZ32 ? X64_SZ32 : sz,
					      X64_SCR1, (int32_t)bits);
		} else {
			struct x64_mi *ps = x64_emit(g->C, XM_PUSH_R);
			ps->rd = X64_RAX;
			load_gpr_into(g, in->a[1], X64_SZ32, X64_RAX);
			if (in->k) {
				struct x64_mi *sh = x64_emit(g->C, XM_SHIFT_RI);
				sh->aux = X64_SH_SHL; sh->sz = X64_SZ32; sh->rd = X64_RAX; sh->imm = in->k;
			}
			x64_em_alu_ri(g->C, X64_ALU_AND, X64_SZ32, X64_RAX, (int32_t)in->mask);
			x64_em_alu_rr(g->C, X64_ALU_OR, X64_SZ32, X64_SCR1, X64_RAX);
			struct x64_mi *pp = x64_emit(g->C, XM_POP_R);
			pp->rd = X64_RAX;
		}
	}
	x64_em_mov_mr(g->C, sz, m, X64_SCR1);
}

static void emit_call(struct x64_cg *g, const struct ir_insn *in, int ptr);

static void emit_intrinsic(struct x64_cg *g, const struct ir_insn *in)
{
	switch (in->aux) {
	case IRI_SIMD:   /* docs/simd.md §7 */
		x64_gen_simd(g, in);
		break;
	case IRI_CPU:    /* the feature bits (docs/simd.md §9.2) */
		x64_em_call_sym(g->C, x64_cpu_sym(g->C));
		store_gpr(g, in->dst, X64_SZ64, X64_RAX);
		break;
	case IRI_CALL_PTR: {   /* the body's address in r11, then the call (docs/simd.md §8) */
		load_gpr_into(g, in->a[0], X64_SZ64, X64_SCR1);
		struct ir_insn c = *in;
		c.a = in->a + 1;
		c.n = in->n - 1;
		emit_call(g, &c, 1);
		break;
	}
	case IRI_SYSCALL:
	case IRI_IMPORT:
		emit_host_call(g, in);
		break;
	case IRI_EXIT: {   /* the process ends (docs/host.md §9.1): exit_group, 231 */
		struct ir_insn x = *in;
		struct ir_opnd ops[2] = {{.kind = IRO_IMM, .imm = 231}, in->a[0]};
		x.aux = IRI_SYSCALL;
		x.name = "exit_group";
		x.a = ops;
		x.n = 2;
		emit_host_call(g, &x);
		break;
	}
	case IRI_FENCE: {
		struct x64_mi *m = x64_emit(g->C, XM_FENCE);
		m->aux = X64_MFENCE;
		break;
	}
	case IRI_SPIN:
		x64_emit(g->C, XM_PAUSE);
		break;
	case IRI_ATOMIC_LOAD: {
		uint8_t sz = reg_sz_of(g->f, in->dst);
		uint8_t ptr = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR1);
		if (sz == X64_SZ8 || sz == X64_SZ16) {
			struct x64_mi *m = x64_emit(g->C, XM_MOVZX_RM);
			m->sz = X64_SZ32; m->aux = sz; m->rd = dr; m->mem = x64_mem_disp(ptr, 0);
		} else {
			x64_em_mov_rm(g->C, sz, dr, x64_mem_disp(ptr, 0));
		}
		store_gpr(g, in->dst, sz < X64_SZ32 ? X64_SZ32 : sz, dr);
		break;
	}
	case IRI_ATOMIC_STORE: {
		uint8_t sz = (in->a[1].kind == IRO_REG) ? reg_sz_of(g->f, in->a[1].reg) : X64_SZ64;
		uint8_t ptr = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		uint8_t val = load_gpr(g, in->a[1], sz, X64_SCR1);
		struct x64_mi *m = x64_emit(g->C, XM_XCHG_MR);
		m->sz = sz; m->rs = val; m->mem = x64_mem_disp(ptr, 0);
		break;
	}
	case IRI_ATOMIC_SWAP: {
		uint8_t sz = reg_sz_of(g->f, in->dst);
		uint8_t ptr = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR1);
		if (dr == ptr) {
			x64_em_mov_rr(g->C, X64_SZ64, X64_SCR0, ptr);
			ptr = X64_SCR0;
		}
		load_gpr_into(g, in->a[1], sz, dr);
		struct x64_mi *m = x64_emit(g->C, XM_XCHG_MR);
		m->sz = sz; m->rs = dr; m->mem = x64_mem_disp(ptr, 0);
		store_gpr(g, in->dst, sz < X64_SZ32 ? X64_SZ32 : sz, dr);
		break;
	}
	case IRI_ATOMIC_ADD:
	case IRI_ATOMIC_SUB: {
		uint8_t sz = reg_sz_of(g->f, in->dst);
		uint8_t osz = sz < X64_SZ32 ? X64_SZ32 : sz;
		uint8_t ptr = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR1);
		if (dr == ptr) {
			x64_em_mov_rr(g->C, X64_SZ64, X64_SCR0, ptr);
			ptr = X64_SCR0;
		}
		load_gpr_into(g, in->a[1], osz, dr);
		if (in->aux == IRI_ATOMIC_SUB) {
			struct x64_mi *ng = x64_emit(g->C, XM_UNARY_R);
			ng->aux = X64_UN_NEG; ng->sz = osz; ng->rd = dr;
		}
		struct x64_mi *m = x64_emit(g->C, XM_LOCK_XADD);
		m->sz = sz; m->rs = dr; m->mem = x64_mem_disp(ptr, 0);
		store_gpr(g, in->dst, osz, dr);
		break;
	}
	case IRI_ATOMIC_OR:
	case IRI_ATOMIC_AND: {
		uint8_t sz = reg_sz_of(g->f, in->dst);
		uint8_t osz = sz < X64_SZ32 ? X64_SZ32 : sz;
		enum x64_alu aop = in->aux == IRI_ATOMIC_OR ? X64_ALU_OR : X64_ALU_AND;
		uint8_t ptr = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		uint32_t loop = x64_new_label(g->C);
		x64_em_mov_rm(g->C, sz, X64_RAX, x64_mem_disp(ptr, 0));
		x64_place_label(g->C, loop);
		x64_em_mov_rr(g->C, osz, X64_SCR1, X64_RAX);
		if (in->a[1].kind == IRO_IMM) {
			x64_em_alu_ri(g->C, aop, osz, X64_SCR1, (int32_t)in->a[1].imm);
		} else if (in->a[1].kind == IRO_REG &&
			   g->ra.loc[in->a[1].reg].kind == X64L_STACK) {
			struct x64_mi *al = x64_emit(g->C, XM_ALU_RM);
			al->aux = (uint8_t)aop; al->sz = osz; al->rd = X64_SCR1;
			al->mem = x64_mem_disp(X64_RBP, g->ra.loc[in->a[1].reg].rbp_off);
		} else {
			uint8_t vr = (in->a[1].kind == IRO_REG &&
				      g->ra.loc[in->a[1].reg].kind == X64L_GPR)
					     ? g->ra.loc[in->a[1].reg].reg : X64_RAX;
			x64_em_alu_rr(g->C, aop, osz, X64_SCR1, vr);
		}
		struct x64_mi *cm = x64_emit(g->C, XM_LOCK_CMPXCHG);
		cm->sz = sz; cm->rs = X64_SCR1; cm->mem = x64_mem_disp(ptr, 0);
		x64_em_jcc(g->C, X64_CC_NE, loop);
		store_gpr(g, in->dst, osz, X64_RAX);
		break;
	}
	default:
		x64_emit(g->C, XM_NOP);
		break;
	}
}

static void gen_insn(struct x64_cg *g, uint32_t b, uint32_t idx)
{
	const struct ir_insn *in = &g->f->blocks[b].ins[idx];
	switch (in->op) {
	case IR_COPY:
		if (in->dst == IR_NONE)
			break;
		if (x64_is_fp(g->f->regs[in->dst].ty)) {
			int is_f64 = g->f->regs[in->dst].ty->bits == 64;
			uint8_t sr = load_xmm(g, in->a[0], is_f64, X64_FSCR0);
			store_xmm(g, in->dst, is_f64, sr);
		} else {
			uint8_t sz = reg_sz_of(g->f, in->dst);
			uint8_t osz = sz < X64_SZ32 ? X64_SZ32 : sz;
			uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
			load_gpr_into(g, in->a[0], osz, dr);
			store_gpr(g, in->dst, osz, dr);
		}
		break;

	case IR_ADD:
		if (x64_is_fp(g->f->regs[in->dst].ty))
			emit_bin_fp(g, in, X64_SSE_ADDSS, X64_SSE_ADDSD, 1);
		else
			emit_bin_int(g, in, X64_ALU_ADD, 1);
		break;
	case IR_SUB:
		if (x64_is_fp(g->f->regs[in->dst].ty))
			emit_bin_fp(g, in, X64_SSE_SUBSS, X64_SSE_SUBSD, 0);
		else
			emit_bin_int(g, in, X64_ALU_SUB, 0);
		break;
	case IR_AND: emit_bin_int(g, in, X64_ALU_AND, 1); break;
	case IR_OR:  emit_bin_int(g, in, X64_ALU_OR,  1); break;
	case IR_XOR: emit_bin_int(g, in, X64_ALU_XOR, 1); break;

	case IR_MUL:
		if (x64_is_fp(g->f->regs[in->dst].ty)) {
			emit_bin_fp(g, in, X64_SSE_MULSS, X64_SSE_MULSD, 1);
		} else {
			uint8_t sz = reg_sz_of(g->f, in->dst);
			uint8_t osz = sz < X64_SZ32 ? X64_SZ32 : sz;
			uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
			if (in->a[1].kind == IRO_IMM &&
			    in->a[1].imm >= INT32_MIN && in->a[1].imm <= INT32_MAX) {
				uint8_t ra = load_gpr(g, in->a[0], osz, X64_SCR1);
				struct x64_mi *m = x64_emit(g->C, XM_IMUL_RRI);
				m->sz = osz; m->rd = dr; m->rs = ra; m->imm = in->a[1].imm;
			} else {
				uint8_t rb = load_gpr(g, in->a[1], osz, X64_SCR1);
				if (rb == dr) {
					uint8_t ra = load_gpr(g, in->a[0], osz, X64_SCR1);
					struct x64_mi *m = x64_emit(g->C, XM_IMUL_RR);
					m->sz = osz; m->rd = dr; m->rs = ra;
				} else {
					load_gpr_into(g, in->a[0], osz, dr);
					struct x64_mi *m = x64_emit(g->C, XM_IMUL_RR);
					m->sz = osz; m->rd = dr; m->rs = rb;
				}
			}
			store_gpr(g, in->dst, osz, dr);
		}
		break;

	case IR_DIV:
	case IR_REM:
		if (in->op == IR_DIV && x64_is_fp(g->f->regs[in->dst].ty)) {
			emit_bin_fp(g, in, X64_SSE_DIVSS, X64_SSE_DIVSD, 0);
		} else {
			uint8_t sz = reg_sz_of(g->f, in->dst);
			uint8_t osz = sz < X64_SZ32 ? X64_SZ32 : sz;
			int sgn = x64_is_signed(g->f->regs[in->dst].ty);
			uint8_t divisor = load_gpr(g, in->a[1], osz, X64_SCR1);
			if (divisor == X64_RAX || divisor == X64_RDX) {
				x64_em_mov_rr(g->C, osz, X64_SCR1, divisor);
				divisor = X64_SCR1;
			}
			load_gpr_into(g, in->a[0], osz, X64_RAX);
			if (sgn) {
				if (sz == X64_SZ8) {
					struct x64_mi *sx = x64_emit(g->C, XM_MOVSX_RR);
					sx->sz = X64_SZ32; sx->aux = X64_SZ8; sx->rd = X64_RAX; sx->rs = X64_RAX;
				} else if (sz == X64_SZ16) {
					struct x64_mi *sx = x64_emit(g->C, XM_MOVSX_RR);
					sx->sz = X64_SZ32; sx->aux = X64_SZ16; sx->rd = X64_RAX; sx->rs = X64_RAX;
				}
				x64_emit(g->C, osz == X64_SZ64 ? XM_CQO : XM_CDQ);
			} else {
				x64_em_alu_rr(g->C, X64_ALU_XOR, X64_SZ32, X64_RDX, X64_RDX);
			}
			struct x64_mi *dv = x64_emit(g->C, XM_UNARY_R);
			dv->aux = sgn ? X64_UN_IDIV : X64_UN_DIV;
			dv->sz = osz;
			dv->rd = divisor;
			store_gpr(g, in->dst, osz, in->op == IR_DIV ? X64_RAX : X64_RDX);
		}
		break;

	case IR_SHL:
	case IR_SHR: {
		uint8_t sz = reg_sz_of(g->f, in->dst);
		uint8_t osz = sz < X64_SZ32 ? X64_SZ32 : sz;
		int sgn = x64_is_signed(g->f->regs[in->dst].ty);
		enum x64_shift sop = (in->op == IR_SHL) ? X64_SH_SHL : (sgn ? X64_SH_SAR : X64_SH_SHR);
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
		if (in->a[1].kind == IRO_IMM) {
			load_gpr_into(g, in->a[0], osz, dr);
			struct x64_mi *sh = x64_emit(g->C, XM_SHIFT_RI);
			sh->aux = sop; sh->sz = osz; sh->rd = dr; sh->imm = in->a[1].imm & 63;
		} else {
			if (dr == X64_RCX)
				dr = X64_SCR0;
			load_gpr_into(g, in->a[1], X64_SZ32, X64_RCX);
			load_gpr_into(g, in->a[0], osz, dr);
			struct x64_mi *sh = x64_emit(g->C, XM_SHIFT_RCL);
			sh->aux = sop; sh->sz = osz; sh->rd = dr;
		}
		store_gpr(g, in->dst, osz, dr);
		break;
	}

	case IR_NEG:
		if (x64_is_fp(g->f->regs[in->dst].ty)) {
			int is_f64 = g->f->regs[in->dst].ty->bits == 64;
			uint8_t dr = dst_xmm(g, in->dst, X64_FSCR0);
			uint8_t sr = load_xmm(g, in->a[0], is_f64, X64_FSCR0);
			if (sr != dr)
				x64_em_sse_rr(g->C, is_f64 ? X64_SSE_MOVSD : X64_SSE_MOVSS, dr, sr);
			struct x64_mi *m = x64_emit(g->C, XM_SSE_RM_SYM);
			m->aux = is_f64 ? X64_SSE_XORPD : X64_SSE_XORPS;
			m->rd = dr;
			m->target = fp_sign_mask_sym(g->C, is_f64);
			store_xmm(g, in->dst, is_f64, dr);
		} else {
			uint8_t sz = reg_sz_of(g->f, in->dst);
			uint8_t osz = sz < X64_SZ32 ? X64_SZ32 : sz;
			uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
			load_gpr_into(g, in->a[0], osz, dr);
			struct x64_mi *m = x64_emit(g->C, XM_UNARY_R);
			m->aux = X64_UN_NEG; m->sz = osz; m->rd = dr;
			store_gpr(g, in->dst, osz, dr);
		}
		break;

	case IR_NOT: {
		uint8_t sz = reg_sz_of(g->f, in->dst);
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
		if (g->f->regs[in->dst].ty && g->f->regs[in->dst].ty->kind == TY_BOOL) {
			load_gpr_into(g, in->a[0], X64_SZ32, dr);
			x64_em_alu_ri(g->C, X64_ALU_XOR, X64_SZ32, dr, 1);
			store_gpr(g, in->dst, X64_SZ32, dr);
		} else {
			uint8_t osz = sz < X64_SZ32 ? X64_SZ32 : sz;
			load_gpr_into(g, in->a[0], osz, dr);
			struct x64_mi *m = x64_emit(g->C, XM_UNARY_R);
			m->aux = X64_UN_NOT; m->sz = osz; m->rd = dr;
			store_gpr(g, in->dst, osz, dr);
		}
		break;
	}

	case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE: {
		const struct type *aty = (in->a[0].kind == IRO_REG) ? g->f->regs[in->a[0].reg].ty
				       : (in->a[1].kind == IRO_REG) ? g->f->regs[in->a[1].reg].ty : NULL;
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
		if (x64_is_fp(aty)) {
			int is_f64 = aty->bits == 64;
			uint8_t xa = load_xmm(g, in->a[0], is_f64, X64_FSCR0);
			uint8_t xb = load_xmm(g, in->a[1], is_f64, X64_FSCR1);
			x64_em_sse_rr(g->C, is_f64 ? X64_SSE_UCOMISD : X64_SSE_UCOMISS, xa, xb);
			enum x64_cc cc = cmp_cc(in->op, 0);
			struct x64_mi *st = x64_emit(g->C, XM_SETCC);
			st->cc = (uint8_t)cc; st->rd = dr;
			struct x64_mi *zx = x64_emit(g->C, XM_MOVZX_RR);
			zx->sz = X64_SZ32; zx->aux = X64_SZ8; zx->rd = dr; zx->rs = dr;
			store_gpr(g, in->dst, X64_SZ32, dr);
		} else {
			uint8_t sz = aty ? x64_scalar_sz(aty) : X64_SZ64;
			if (!sz) sz = X64_SZ64;
			int sgn = x64_is_signed(aty);
			uint8_t ra = load_gpr(g, in->a[0], sz, X64_SCR0);
			if (in->a[1].kind == IRO_IMM &&
			    in->a[1].imm >= INT32_MIN && in->a[1].imm <= INT32_MAX) {
				x64_em_alu_ri(g->C, X64_ALU_CMP, sz, ra, (int32_t)in->a[1].imm);
			} else {
				uint8_t rb = load_gpr(g, in->a[1], sz, X64_SCR1);
				x64_em_alu_rr(g->C, X64_ALU_CMP, sz, ra, rb);
			}
			struct x64_mi *st = x64_emit(g->C, XM_SETCC);
			st->cc = (uint8_t)cmp_cc(in->op, sgn); st->rd = dr;
			struct x64_mi *zx = x64_emit(g->C, XM_MOVZX_RR);
			zx->sz = X64_SZ32; zx->aux = X64_SZ8; zx->rd = dr; zx->rs = dr;
			store_gpr(g, in->dst, X64_SZ32, dr);
		}
		break;
	}

	case IR_CAST: {
		const struct type *dt = g->f->regs[in->dst].ty;
		const struct type *st = (in->a[0].kind == IRO_REG) ? g->f->regs[in->a[0].reg].ty : NULL;
		int dfp = x64_is_fp(dt), sfp = x64_is_fp(st);
		if (dfp && sfp) {
			int df64 = dt->bits == 64, sf64 = st->bits == 64;
			uint8_t sr = load_xmm(g, in->a[0], sf64, X64_FSCR0);
			uint8_t dr = dst_xmm(g, in->dst, X64_FSCR0);
			if (df64 && !sf64)
				x64_em_sse_rr(g->C, X64_SSE_CVTSS2SD, dr, sr);
			else if (!df64 && sf64)
				x64_em_sse_rr(g->C, X64_SSE_CVTSD2SS, dr, sr);
			else if (dr != sr)
				x64_em_sse_rr(g->C, df64 ? X64_SSE_MOVSD : X64_SSE_MOVSS, dr, sr);
			store_xmm(g, in->dst, df64, dr);
		} else if (dfp && !sfp) {
			uint8_t ssz = st ? x64_scalar_sz(st) : X64_SZ64;
			uint8_t sr = load_gpr(g, in->a[0], ssz < X64_SZ32 ? X64_SZ32 : ssz, X64_SCR0);
			uint8_t dr = dst_xmm(g, in->dst, X64_FSCR0);
			struct x64_mi *cv = x64_emit(g->C, dt->bits == 64 ? XM_CVTSI2SD : XM_CVTSI2SS);
			cv->sz = (ssz == X64_SZ64) ? X64_SZ64 : X64_SZ32;
			cv->rd = dr; cv->rs = sr;
			store_xmm(g, in->dst, dt->bits == 64, dr);
		} else if (!dfp && sfp) {
			uint8_t dsz = reg_sz_of(g->f, in->dst);
			uint8_t sr = load_xmm(g, in->a[0], st->bits == 64, X64_FSCR0);
			uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
			struct x64_mi *cv = x64_emit(g->C, st->bits == 64 ? XM_CVTTSD2SI : XM_CVTTSS2SI);
			cv->sz = (dsz == X64_SZ64) ? X64_SZ64 : X64_SZ32;
			cv->rd = dr; cv->rs = sr;
			store_gpr(g, in->dst, dsz < X64_SZ32 ? X64_SZ32 : dsz, dr);
		} else {
			uint8_t dsz = reg_sz_of(g->f, in->dst);
			uint8_t ssz = st ? x64_scalar_sz(st) : dsz;
			uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
			int sgn = x64_is_signed(st);
			if (dsz > ssz && ssz < X64_SZ64) {
				uint8_t sr = load_gpr(g, in->a[0], ssz < X64_SZ32 ? X64_SZ32 : ssz, X64_SCR1);
				if (ssz == X64_SZ32 && dsz == X64_SZ64) {
					if (sgn) {
						struct x64_mi *m = x64_emit(g->C, XM_MOVSXD_RR);
						m->rd = dr; m->rs = sr;
					} else {
						x64_em_mov_rr(g->C, X64_SZ32, dr, sr);
					}
				} else {
					struct x64_mi *m = x64_emit(g->C, sgn ? XM_MOVSX_RR : XM_MOVZX_RR);
					m->sz = dsz < X64_SZ32 ? X64_SZ32 : dsz;
					m->aux = ssz;
					m->rd = dr; m->rs = sr;
				}
			} else {
				load_gpr_into(g, in->a[0], dsz < X64_SZ32 ? X64_SZ32 : dsz, dr);
				if (dsz == X64_SZ8)
					x64_em_alu_ri(g->C, X64_ALU_AND, X64_SZ32, dr, 0xff);
				else if (dsz == X64_SZ16)
					x64_em_alu_ri(g->C, X64_ALU_AND, X64_SZ32, dr, 0xffff);
			}
			store_gpr(g, in->dst, dsz < X64_SZ32 ? X64_SZ32 : dsz, dr);
		}
		break;
	}

	case IR_ADDR: {
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
		x64_em_lea(g->C, dr, x64_mem_disp(X64_RBP, g->slot_off[in->k]));
		store_gpr(g, in->dst, X64_SZ64, dr);
		break;
	}

	case IR_GLOBAL: {
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
		uint32_t sym = UINT32_MAX;
		for (uint32_t s = 0; s < g->C->ir->nstatics; s++) {
			if (g->C->ir->statics[s] == in->glob) {
				sym = g->C->st_sym[s];
				break;
			}
		}
		if (sym != UINT32_MAX)
			x64_em_lea_sym(g->C, dr, sym, 0);
		else
			x64_em_mov_ri(g->C, X64_SZ64, dr, 0);
		store_gpr(g, in->dst, X64_SZ64, dr);
		break;
	}

	case IR_FNADDR: {
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
		if (in->callee)
			x64_em_lea_sym(g->C, dr, g->C->fn_sym[in->callee->mark], 0);
		store_gpr(g, in->dst, X64_SZ64, dr);
		break;
	}

	case IR_FIELD:
	case IR_PAYLOAD: {
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
		uint8_t base = load_gpr(g, in->a[0], X64_SZ64, X64_SCR1);
		int32_t off = (int32_t)in->k;
		if (in->ty) {
			type_layout(in->ty);
			if (in->op == IR_FIELD) {
				struct type *ft[64];
				uint32_t offs[64];
				uint32_t nf = type_fields(in->ty, ft, offs, 64);
				if (in->k < nf && offs[in->k] != UINT32_MAX)
					off = (int32_t)offs[in->k];
			} else if (in->op == IR_PAYLOAD) {
				int64_t tag = 0;
				uint32_t tsz = 0, poff = 0, offs[64];
				struct type *ft[64];
				uint32_t nf = type_variant(in->ty, in->k, &tag, &tsz, &poff, ft, offs, 64);
				off = (int32_t)(poff + (in->j < nf ? offs[in->j] : 0u));
			}
		}
		if (off == 0) {
			if (dr != base)
				x64_em_mov_rr(g->C, X64_SZ64, dr, base);
		} else {
			x64_em_lea(g->C, dr, x64_mem_disp(base, off));
		}
		store_gpr(g, in->dst, X64_SZ64, dr);
		break;
	}

	case IR_ELEM: {
		uint32_t esz = in->ty ? x64_type_size(in->ty) : 1u;
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
		uint8_t base = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		if (in->a[1].kind == IRO_IMM) {
			int64_t off = in->a[1].imm * (int64_t)esz;
			x64_em_lea(g->C, dr, x64_mem_disp(base, (int32_t)off));
		} else {
			uint8_t idxr = load_gpr(g, in->a[1], X64_SZ64, X64_SCR1);
			if (esz == 1 || esz == 2 || esz == 4 || esz == 8) {
				x64_em_lea(g->C, dr, x64_mem_sib(base, idxr, (uint8_t)esz, 0));
			} else {
				struct x64_mi *m = x64_emit(g->C, XM_IMUL_RRI);
				m->sz = X64_SZ64; m->rd = X64_SCR1; m->rs = idxr; m->imm = (int64_t)esz;
				x64_em_lea(g->C, dr, x64_mem_sib(base, X64_SCR1, 1, 0));
			}
		}
		store_gpr(g, in->dst, X64_SZ64, dr);
		break;
	}

	case IR_LOAD: {
		uint8_t base = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		struct x64_mem m = x64_mem_disp(base, 0);
		if (x64_is_fp(g->f->regs[in->dst].ty)) {
			int is_f64 = g->f->regs[in->dst].ty->bits == 64;
			uint8_t dr = dst_xmm(g, in->dst, X64_FSCR0);
			x64_xmov_rm(g->C, x64_xkind(g->f->regs[in->dst].ty), dr, m);
			store_xmm(g, in->dst, is_f64, dr);
		} else {
			uint8_t sz = reg_sz_of(g->f, in->dst);
			uint8_t dr = dst_gpr(g, in->dst, X64_SCR1);
			if (sz == X64_SZ8 || sz == X64_SZ16) {
				int sgn = x64_is_signed(g->f->regs[in->dst].ty);
				struct x64_mi *mi = x64_emit(g->C, sgn ? XM_MOVSX_RM : XM_MOVZX_RM);
				mi->sz = X64_SZ32; mi->aux = sz; mi->rd = dr; mi->mem = m;
				store_gpr(g, in->dst, X64_SZ32, dr);
			} else {
				x64_em_mov_rm(g->C, sz, dr, m);
				store_gpr(g, in->dst, sz, dr);
			}
		}
		break;
	}

	case IR_STORE: {
		uint8_t base = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		struct x64_mem m = x64_mem_disp(base, 0);
		const struct type *vt = (in->a[1].kind == IRO_REG) ? g->f->regs[in->a[1].reg].ty : in->ty;
		if (x64_is_fp(vt)) {
			int is_f64 = vt->bits == 64;
			uint8_t sr = load_xmm(g, in->a[1], is_f64, X64_FSCR0);
			x64_xmov_mr(g->C, x64_xkind(vt), m, sr);
		} else {
			uint8_t sz = vt ? x64_scalar_sz(vt) : X64_SZ64;
			if (!sz) sz = X64_SZ64;
			uint8_t sr = load_gpr(g, in->a[1], sz, X64_SCR1);
			x64_em_mov_mr(g->C, sz, m, sr);
		}
		break;
	}

	case IR_FIELD_RMW:
		emit_field_rmw(g, in);
		break;

	case IR_MEMCPY: {
		uint32_t bytes = in->ty ? x64_type_size(in->ty) : 0u;
		uint8_t dst = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		uint8_t src = load_gpr(g, in->a[1], X64_SZ64, X64_SCR1);
		uint32_t off = 0;
		while (off + 8u <= bytes) {
			x64_em_mov_rm(g->C, X64_SZ64, X64_RAX, x64_mem_disp(src, (int32_t)off));
			x64_em_mov_mr(g->C, X64_SZ64, x64_mem_disp(dst, (int32_t)off), X64_RAX);
			off += 8u;
		}
		while (off < bytes) {
			x64_em_mov_rm(g->C, X64_SZ8, X64_RAX, x64_mem_disp(src, (int32_t)off));
			x64_em_mov_mr(g->C, X64_SZ8, x64_mem_disp(dst, (int32_t)off), X64_RAX);
			off++;
		}
		break;
	}

	case IR_FILL: {
		uint32_t bytes = in->ty ? x64_type_size(in->ty) : 0u;
		uint8_t dst = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		uint8_t byte_val = (in->n >= 2 && in->a[1].kind == IRO_IMM) ? (uint8_t)in->a[1].imm : 0u;
		uint64_t word_val = (uint64_t)byte_val * 0x0101010101010101ull;
		x64_em_mov_ri(g->C, X64_SZ64, X64_SCR1, (int64_t)word_val);
		uint32_t off = 0;
		while (off + 8u <= bytes) {
			x64_em_mov_mr(g->C, X64_SZ64, x64_mem_disp(dst, (int32_t)off), X64_SCR1);
			off += 8u;
		}
		while (off < bytes) {
			x64_em_mov_mr(g->C, X64_SZ8, x64_mem_disp(dst, (int32_t)off), X64_SCR1);
			off++;
		}
		break;
	}

	case IR_GET_TAG: {
		uint8_t base = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR1);
		struct x64_mi *m = x64_emit(g->C, XM_MOVZX_RM);
		m->sz = X64_SZ32; m->aux = X64_SZ8; m->rd = dr; m->mem = x64_mem_disp(base, 0);
		store_gpr(g, in->dst, X64_SZ32, dr);
		break;
	}

	case IR_SET_TAG: {
		uint8_t base = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		struct x64_mi *m = x64_emit(g->C, XM_MOV_MI);
		m->sz = X64_SZ8; m->mem = x64_mem_disp(base, 0); m->imm = (int64_t)in->k;
		break;
	}

	case IR_LEN: {
		uint8_t base = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR1);
		x64_em_mov_rm(g->C, X64_SZ64, dr, x64_mem_disp(base, 8));
		store_gpr(g, in->dst, X64_SZ64, dr);
		break;
	}

	case IR_SET_LEN: {
		uint8_t base = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		uint8_t val  = load_gpr(g, in->a[1], X64_SZ64, X64_SCR1);
		x64_em_mov_mr(g->C, X64_SZ64, x64_mem_disp(base, 8), val);
		break;
	}

	case IR_MKSLICE: {
		uint8_t dst = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		uint8_t ptr = load_gpr(g, in->a[1], X64_SZ64, X64_SCR1);
		x64_em_mov_mr(g->C, X64_SZ64, x64_mem_disp(dst, 0), ptr);
		uint8_t len = load_gpr(g, in->a[2], X64_SZ64, X64_SCR1);
		x64_em_mov_mr(g->C, X64_SZ64, x64_mem_disp(dst, 8), len);
		break;
	}

	case IR_CHECK_DIV: {
		uint8_t sz = in->ty ? x64_scalar_sz(in->ty) : X64_SZ64;
		uint8_t rb = load_gpr(g, in->a[1], sz < X64_SZ32 ? X64_SZ32 : sz, X64_SCR0);
		struct x64_mi *t = x64_emit(g->C, XM_TEST_RR);
		t->sz = sz < X64_SZ32 ? X64_SZ32 : sz; t->rd = rb; t->rs = rb;
		emit_trap_jump(g, X64_CC_E, in->aux);
		break;
	}

	case IR_CHECK_LT:
	case IR_CHECK_LE: {
		uint8_t sz = in->ty ? x64_scalar_sz(in->ty) : X64_SZ64;
		if (!sz) sz = X64_SZ64;
		int sgn = x64_is_signed(in->ty);
		uint8_t ra = load_gpr(g, in->a[0], sz, X64_SCR0);
		uint8_t rb = load_gpr(g, in->a[1], sz, X64_SCR1);
		x64_em_alu_rr(g->C, X64_ALU_CMP, sz, ra, rb);
		enum x64_cc fail_cc = (in->op == IR_CHECK_LT)
				      ? (sgn ? X64_CC_GE : X64_CC_AE)
				      : (sgn ? X64_CC_G  : X64_CC_A);
		emit_trap_jump(g, fail_cc, in->aux);
		break;
	}

	case IR_CHECK_ADD:
	case IR_CHECK_SUB: {
		uint8_t sz = in->ty ? x64_scalar_sz(in->ty) : X64_SZ64;
		int sgn = x64_is_signed(in->ty);
		load_gpr_into(g, in->a[0], sz, X64_SCR0);
		uint8_t rb = load_gpr(g, in->a[1], sz, X64_SCR1);
		x64_em_alu_rr(g->C, in->op == IR_CHECK_ADD ? X64_ALU_ADD : X64_ALU_SUB,
			      sz, X64_SCR0, rb);
		emit_trap_jump(g, sgn ? X64_CC_O : X64_CC_B, in->aux);
		break;
	}

	case IR_CHECK_MUL: {
		uint8_t sz = in->ty ? x64_scalar_sz(in->ty) : X64_SZ64;
		int sgn = x64_is_signed(in->ty);
		load_gpr_into(g, in->a[0], sz < X64_SZ32 ? X64_SZ32 : sz, X64_RAX);
		uint8_t rb = load_gpr(g, in->a[1], sz < X64_SZ32 ? X64_SZ32 : sz, X64_SCR1);
		struct x64_mi *m = x64_emit(g->C, XM_UNARY_R);
		m->aux = sgn ? X64_UN_IMUL : X64_UN_MUL;
		m->sz = sz < X64_SZ32 ? X64_SZ32 : sz;
		m->rd = rb;
		emit_trap_jump(g, X64_CC_O, in->aux);
		break;
	}

	case IR_CHECK_SHIFT: {   /* check_shift n : T, one operand (docs/ir.md §2) */
		uint32_t bits = in->ty ? in->ty->bits : 64u;
		uint8_t rb = load_gpr(g, in->a[0], X64_SZ64, X64_SCR0);
		x64_em_alu_ri(g->C, X64_ALU_CMP, X64_SZ64, rb, (int32_t)bits);
		emit_trap_jump(g, X64_CC_AE, in->aux);
		break;
	}

	case IR_CHECK_NEG: {
		uint8_t sz = in->ty ? x64_scalar_sz(in->ty) : X64_SZ64;
		load_gpr_into(g, in->a[0], sz, X64_SCR0);
		struct x64_mi *m = x64_emit(g->C, XM_UNARY_R);
		m->aux = X64_UN_NEG; m->sz = sz; m->rd = X64_SCR0;
		emit_trap_jump(g, X64_CC_O, in->aux);
		break;
	}

	case IR_OVF_ADD:
	case IR_OVF_SUB: {
		uint8_t sz = in->ty ? x64_scalar_sz(in->ty) : X64_SZ64;
		int sgn = x64_is_signed(in->ty);
		load_gpr_into(g, in->a[0], sz, X64_SCR0);
		uint8_t rb = load_gpr(g, in->a[1], sz, X64_SCR1);
		x64_em_alu_rr(g->C, in->op == IR_OVF_ADD ? X64_ALU_ADD : X64_ALU_SUB,
			      sz, X64_SCR0, rb);
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
		struct x64_mi *st = x64_emit(g->C, XM_SETCC);
		st->cc = sgn ? X64_CC_O : X64_CC_B; st->rd = dr;
		struct x64_mi *zx = x64_emit(g->C, XM_MOVZX_RR);
		zx->sz = X64_SZ32; zx->aux = X64_SZ8; zx->rd = dr; zx->rs = dr;
		store_gpr(g, in->dst, X64_SZ32, dr);
		break;
	}

	case IR_OVF_MUL: {
		uint8_t sz = in->ty ? x64_scalar_sz(in->ty) : X64_SZ64;
		int sgn = x64_is_signed(in->ty);
		load_gpr_into(g, in->a[0], sz < X64_SZ32 ? X64_SZ32 : sz, X64_RAX);
		uint8_t rb = load_gpr(g, in->a[1], sz < X64_SZ32 ? X64_SZ32 : sz, X64_SCR1);
		struct x64_mi *m = x64_emit(g->C, XM_UNARY_R);
		m->aux = sgn ? X64_UN_IMUL : X64_UN_MUL;
		m->sz = sz < X64_SZ32 ? X64_SZ32 : sz;
		m->rd = rb;
		uint8_t dr = dst_gpr(g, in->dst, X64_SCR0);
		struct x64_mi *st = x64_emit(g->C, XM_SETCC);
		st->cc = X64_CC_O; st->rd = dr;
		struct x64_mi *zx = x64_emit(g->C, XM_MOVZX_RR);
		zx->sz = X64_SZ32; zx->aux = X64_SZ8; zx->rd = dr; zx->rs = dr;
		store_gpr(g, in->dst, X64_SZ32, dr);
		break;
	}

	case IR_CALL:
		emit_call(g, in, 0);
		break;

	case IR_INTRINSIC:
		emit_intrinsic(g, in);
		break;

	case IR_BR:
		if (in->nsucc >= 1 && in->succ[0] != b + 1u)
			x64_em_jmp(g->C, g->blk_lbl[in->succ[0]]);
		break;

	case IR_CBR: {
		uint8_t rc = load_gpr(g, in->a[0], X64_SZ8, X64_SCR0);
		struct x64_mi *t = x64_emit(g->C, XM_TEST_RR);
		t->sz = X64_SZ8; t->rd = rc; t->rs = rc;
		if (in->nsucc >= 2) {
			if (in->succ[0] == b + 1u) {
				x64_em_jcc(g->C, X64_CC_E, g->blk_lbl[in->succ[1]]);
			} else if (in->succ[1] == b + 1u) {
				x64_em_jcc(g->C, X64_CC_NE, g->blk_lbl[in->succ[0]]);
			} else {
				x64_em_jcc(g->C, X64_CC_NE, g->blk_lbl[in->succ[0]]);
				x64_em_jmp(g->C, g->blk_lbl[in->succ[1]]);
			}
		}
		break;
	}

	case IR_RET:
		if (in->n >= 1 && g->abi->ret_kind != 0) {
			if (g->abi->ret_kind == 2) {
				int is_f64 = g->f->ret && g->f->ret->bits == 64;
				uint8_t xr = load_xmm(g, in->a[0], is_f64, X64_FSCR0);
				if (xr != X64_XMM0)
					x64_xmov_rr(g->C, x64_xkind(g->f->ret), X64_XMM0, xr);
			} else if (g->abi->ret_kind == 1) {
				uint8_t sz = x64_scalar_sz(g->f->ret);
				load_gpr_into(g, in->a[0], sz < X64_SZ32 ? X64_SZ32 : sz, X64_RAX);
			}
		}
		if (b + 1u < g->f->nblocks || idx + 1u < g->f->blocks[b].n)
			x64_em_jmp(g->C, g->epi_lbl);
		break;

	case IR_TRAP:
		x64_em_mov_ri(g->C, X64_SZ32, X64_RDI, (int64_t)in->aux);
		x64_em_call_sym(g->C, x64_trap_sym(g->C));
		g->C->img->trap_sites++;
		break;

	default:
		break;
	}
}

/* ---- Whole-function compilation (RA, frame layout, prologue, body, epilogue) ---- */

int x64_compile_func(struct x64_ctx *C, struct ir_func *f, struct x64_fn *fn, arena *tmp)
{
	struct x64_cg g;
	memset(&g, 0, sizeof g);
	g.C = C;
	g.f = f;
	g.fn = fn;
	g.abi = &C->fn_abi[f->mark];
	C->cur = fn;

	if (x64_ra_run(C, f, g.abi, tmp, &g.ra) != 0)
		return -1;

	/* Scan function for calls & max outgoing stack args. */
	int has_calls = 0;
	uint32_t max_out = 0;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (x64_calllike(in)) {
				has_calls = 1;
				if (in->op == IR_CALL && in->callee) {
					uint32_t sb = C->fn_abi[in->callee->mark].stack_bytes;
					if (sb > max_out)
						max_out = sb;
				}
			}
		}
	}

	const struct x64_cc_info *cc = &C->abi_info;
	g.saved_gprs = g.ra.used_gprs & cc->saved_gprs;
	g.saved_xmms = g.ra.used_xmms & cc->saved_xmms;
	g.outgoing = has_calls ? (max_out + cc->shadow_bytes) : 0u;

	/* Compute RBP-relative stack layout:
	 *   [rbp - 8*npushed .. rbp - 8]  callee-saved GPRs
	 *   [rbp - slot_off[k]]           local IR slots
	 *   [rbp - spill_base - ...]      spilled vregs
	 *   [rbp - xmm_save_base - ...]   Win64 saved XMM6..15 (16-byte aligned)
	 *   [rsp .. rsp + outgoing)       outgoing args + Win64 shadow space */
	uint32_t npushed = popcount32(g.saved_gprs);
	uint32_t cur_off = npushed * 8u;

	g.slot_off = arena_alloc(tmp, (f->nslots ? f->nslots : 1u) * sizeof *g.slot_off);
	for (uint32_t s = 0; s < f->nslots; s++) {
		uint32_t sz = x64_type_size(f->slots[s].ty);
		uint32_t al = x64_type_align(f->slots[s].ty);
		if (al < 1u) al = 1u;
		cur_off = align_up32(cur_off + sz, al);
		g.slot_off[s] = -(int32_t)cur_off;
	}

	if (g.ra.spill_bytes > 0) {
		cur_off = align_up32(cur_off, 8u);
		g.spill_base = -(int32_t)(cur_off + 8u);
		for (uint32_t v = 0; v < f->nregs; v++) {
			if (g.ra.loc[v].kind == X64L_STACK)
				g.ra.loc[v].rbp_off = g.spill_base - g.ra.loc[v].rbp_off;
		}
		cur_off += g.ra.spill_bytes;
	}

	uint32_t nxmm_saved = popcount32(g.saved_xmms);
	if (nxmm_saved > 0) {
		cur_off = align_up32(cur_off, 16u);
		g.xmm_save_base = -(int32_t)(cur_off + 16u);
		cur_off += nxmm_saved * 16u;
	}

	uint32_t locals_and_out = (cur_off - npushed * 8u) + g.outgoing;
	int need_frame = has_calls || (locals_and_out > 0) || (npushed > 0) ||
			 (g.abi->stack_bytes > 0);

	if (need_frame) {
		/* After `push rbp`, RSP is 16-byte aligned.
		 * Keep `(8 * npushed + sub_rsp) % 16 == 0`. */
		uint32_t total = align_up32(npushed * 8u + locals_and_out, 16u);
		g.sub_rsp = total - npushed * 8u;
	}

	fn->frame_size  = g.sub_rsp + npushed * 8u + (need_frame ? 8u : 0u);
	fn->saved_gprs  = g.saved_gprs;
	fn->saved_xmms  = g.saved_xmms;
	fn->spill_bytes = g.ra.spill_bytes;

	/* ---- Prologue ---- */
	if (need_frame) {
		struct x64_mi *p = x64_emit(C, XM_PUSH_R);
		p->rd = X64_RBP;
		x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
		for (uint8_t r = 0; r < 16u; r++) {
			if (g.saved_gprs & X64_BIT(r)) {
				struct x64_mi *pr = x64_emit(C, XM_PUSH_R);
				pr->rd = r;
			}
		}
		if (g.sub_rsp > 0)
			x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, (int32_t)g.sub_rsp);
		if (nxmm_saved > 0) {
			int32_t off = g.xmm_save_base;
			for (uint8_t r = 0; r < 16u; r++) {
				if (g.saved_xmms & X64_BIT(r)) {
					x64_em_sse_mr(C, X64_SSE_MOVDQU,
						      x64_mem_disp(X64_RBP, off), r);
					off -= 16;
				}
			}
		}
	}

	/* Move incoming parameters from ABI locations to their allocated homes. */
	for (uint32_t p = 0; p < f->nparams && p < f->nregs && p < g.abi->np; p++) {
		const struct x64_loc *l = &g.ra.loc[p];
		if (l->kind == X64L_NONE)
			continue;
		if (g.abi->reg[p] >= 0) {
			uint8_t areg = (uint8_t)g.abi->reg[p];
			if (g.abi->is_fp[p]) {
				int is_f64 = f->regs[p].ty && f->regs[p].ty->bits == 64;
				store_xmm(&g, p, is_f64, areg);
			} else {
				uint8_t sz = reg_sz_of(f, p);
				store_gpr(&g, p, sz < X64_SZ32 ? X64_SZ32 : sz, areg);
			}
		} else {
			/* Stack parameter: [rbp + 16 + shadow_bytes + stack_off]. */
			int32_t off = 16 + (int32_t)(cc->shadow_bytes + g.abi->stack_off[p]);
			if (g.abi->is_fp[p]) {
				int is_f64 = f->regs[p].ty && f->regs[p].ty->bits == 64;
				uint8_t dr = dst_xmm(&g, p, X64_FSCR0);
				x64_xmov_rm(C, f->regs[p].ty && f->regs[p].ty->kind == TY_SIMD
					    ? x64_xkind(f->regs[p].ty) : is_f64, dr, x64_mem_disp(X64_RBP, off));
				store_xmm(&g, p, is_f64, dr);
			} else {
				uint8_t sz = reg_sz_of(f, p);
				uint8_t dr = dst_gpr(&g, p, X64_SCR0);
				x64_em_mov_rm(C, sz < X64_SZ32 ? X64_SZ32 : sz, dr,
					      x64_mem_disp(X64_RBP, off));
				store_gpr(&g, p, sz < X64_SZ32 ? X64_SZ32 : sz, dr);
			}
		}
	}

	/* Allocate block labels and epilogue label. */
	g.blk_lbl = arena_alloc(tmp, (f->nblocks ? f->nblocks : 1u) * sizeof *g.blk_lbl);
	for (uint32_t b = 0; b < f->nblocks; b++)
		g.blk_lbl[b] = x64_new_label(C);
	g.epi_lbl = x64_new_label(C);

	/* Emit basic blocks. */
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct x64_mi *bm = x64_emit(C, XM_BLOCK);
		bm->imm = b;
		x64_place_label(C, g.blk_lbl[b]);
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			gen_insn(&g, b, i);
	}

	/* ---- Epilogue ---- */
	x64_place_label(C, g.epi_lbl);
	if (x64_uses_ymm(&g))   /* docs/simd.md §7 */
		x64_em_raw(C, (const uint8_t *)"\xc5\xf8\x77", 3);
	if (need_frame) {
		if (nxmm_saved > 0) {
			int32_t off = g.xmm_save_base;
			for (uint8_t r = 0; r < 16u; r++) {
				if (g.saved_xmms & X64_BIT(r)) {
					x64_em_sse_rm(C, X64_SSE_MOVDQU, r,
						      x64_mem_disp(X64_RBP, off));
					off -= 16;
				}
			}
		}
		if (g.sub_rsp > 0)
			x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, (int32_t)g.sub_rsp);
		for (int r = 15; r >= 0; r--) {
			if (g.saved_gprs & X64_BIT((uint8_t)r)) {
				struct x64_mi *pr = x64_emit(C, XM_POP_R);
				pr->rd = (uint8_t)r;
			}
		}
		struct x64_mi *p = x64_emit(C, XM_POP_R);
		p->rd = X64_RBP;
	}
	x64_emit(C, XM_RET);
	return 0;
}
