/* The RV32 backend's driver (docs/rv32.md): the emission interface, the
 * calling convention, the frame of each function with its prologue and
 * epilogue, and rv32_build. Instruction selection is rv32_sel.c, register
 * allocation rv32_ra.c, the runtime rv32_rt.c, the encoder, layout and
 * the listing rv32_out.c. The builder, the machine instruction and the
 * image record are the Thumb backend's (thumb_impl.h, thumb.h). */

#include "rv32_impl.h"
#include "diag.h"
#include "guard.h"
#include "cabi.h"
#include "opt.h"
#include "opt_speed.h"
#include "stack.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

int rv32_target(const struct manifest *m)
{
	return m && m->arch && !strcmp(m->arch, "Rv32");
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

int rv_simm12(int64_t v)
{
	return v >= -2048 && v <= 2047;
}

/* ---- emission ------------------------------------------------------------- */

void rv_t2_clobber(struct thumb *T)
{
	T->rvx->t2_known = 0;
}

static int lrsc_loop(const struct ir_func *f, const struct ir_insn *x);

/* The bits register r may have set where fn's code ends, from the last
 * instruction that writes it in the straight code before (~0: unknown);
 * *last: that instruction is the last one. */
static uint32_t narrow_bits(const struct thumb_fn *fn, int r, int *last)
{
	*last = 0;
	for (uint32_t k = fn->nmi; k-- > 0;) {
		const struct thumb_mi *m = &fn->mi[k];
		if (m->kind == TK_MARK || m->kind == TK_LOOP)
			continue;
		if (m->kind == TK_LIT && m->rd != r)
			continue;
		if (m->kind != TK_OP)
			return ~0u;   /* a label, a branch, a call, a block's start */
		if (m->rd != r)
			continue;
		*last = k + 1 == fn->nmi;
		switch (m->op) {
		case RV_ANDI: return m->imm >= 0 ? (uint32_t)m->imm : ~0u;
		case RV_LBU: return 0xFF;
		case RV_LHU: return 0xFFFF;
		case RV_SRLI: return ~0u >> (m->imm & 31);
		case RV_SLT: case RV_SLTU: case RV_SLTI: case RV_SLTIU: case RV_BEXT: case RV_BEXTI:
			return 1;
		case RV_ADDI: return m->rn == X_ZERO && m->imm >= 0 ? (uint32_t)m->imm : ~0u;
		default: return ~0u;
		}
	}
	return ~0u;
}

struct thumb_mi *rv_op(struct thumb *T, int op, int rd, int rs1, int rs2, int32_t imm)
{
	/* a move by addi rd, rs, 0: none when rd is rs (the selection's copies
	 * of a value to where it already is), else add rd, zero, rs where the
	 * compressed forms are chosen, which c.mv abbreviates (§6.12); the nop,
	 * addi zero, zero, 0, stays (docs/rv32.md §6.12) */
	if (op == RV_ADDI && !imm && rd && rd == rs1) {
		static struct thumb_mi none;
		memset(&none, 0, sizeof none);
		return &none;
	}
	/* andi rd, rd, k right after the same: it changes nothing (the IR's
	 * cast of a value already its width) */
	if (op == RV_ANDI && rd && rd == rs1 && T->cur && T->cur->nmi) {
		const struct thumb_mi *p = &T->cur->mi[T->cur->nmi - 1];
		if (p->kind == TK_OP && p->op == RV_ANDI && p->rd == rd && p->rn == rd && p->imm == imm) {
			static struct thumb_mi same;
			memset(&same, 0, sizeof same);
			return &same;
		}
	}
	/* andi rd, rs, k of a value already narrower than k (docs/rv32.md
	 * §6.1): a copy, or nothing; after andi rd, x, m it narrows that one */
	if (op == RV_ANDI && rd && rs1 && imm >= 0 && T->cur) {
		int last;
		uint32_t bits = narrow_bits(T->cur, rs1, &last);
		if (!(bits & ~(uint32_t)imm)) {
			if (rd != rs1)
				rv_mv(T, rd, rs1);
			static struct thumb_mi narrow;
			memset(&narrow, 0, sizeof narrow);
			return &narrow;
		}
		struct thumb_mi *p = last ? &T->cur->mi[T->cur->nmi - 1] : NULL;
		if (p && rd == rs1 && p->op == RV_ANDI && p->imm >= 0) {
			p->imm &= imm;
			return p;
		}
	}
	if (op == RV_ADDI && !imm && rd && rs1 && T->rvx->compress) {
		op = RV_ADD;
		rs2 = rs1;
		rs1 = X_ZERO;
	}
	struct thumb_mi *m = thumb_mi(T, TK_OP);
	m->op = (uint8_t)op;
	m->rd = (uint8_t)rd;
	m->rn = (uint8_t)rs1;
	m->rm = (uint8_t)rs2;
	m->imm = imm;
	if (rd == X_T2)
		T->rvx->t2_known = 0;
	return m;
}

struct thumb_mi *rv_csr(struct thumb *T, int op, int rd, int rs1, unsigned csr, int32_t uimm)
{
	struct thumb_mi *m = rv_op(T, op, rd, rs1, 0, uimm);
	m->list = (uint16_t)csr;
	return m;
}

void rv_mv(struct thumb *T, int rd, int rs)
{
	if (rd == rs)
		return;
	/* add rd, zero, rs where the compressed forms are chosen: it is what
	 * c.mv abbreviates (docs/rv32.md §6.12) */
	if (T->rvx->compress && rd && rs)
		rv_op(T, RV_ADD, rd, X_ZERO, rs, 0);
	else
		rv_op(T, RV_ADDI, rd, rs, 0, 0);
}

void rv_li(struct thumb *T, int rd, uint32_t v)
{
	int32_t s = (int32_t)v;
	if (rv_simm12(s)) {
		rv_op(T, RV_ADDI, rd, X_ZERO, 0, s);
		return;
	}
	/* in a function's code, within 2 KiB of gp (a static's address, §5):
	 * one addi where lui would need its addi */
	struct rv32 *R = T->rvx;
	if (R->gp_live && (v & 0xFFF) && rv_simm12((int64_t)v - R->gp)) {
		rv_op(T, RV_ADDI, rd, X_GP, 0, (int32_t)(v - R->gp));
		return;
	}
	/* a lui c.lui abbreviates (bits 12..17, sign-extended, not zero) beats
	 * bseti's four bytes (docs/rv32.md §6.10) */
	int32_t up = (int32_t)v >> 12;
	int clui = T->rvx->compress && !(v & 0xFFF) && up >= -32 && up <= 31 && up && rd != X_ZERO && rd != X_SP;
	if (T->rvx->zbs && !(v & (v - 1)) && !clui) {   /* one bit: bseti rd, zero, k */
		rv_op(T, RV_BSETI, rd, X_ZERO, 0, __builtin_ctz(v));
		return;
	}
	int32_t lo = (int32_t)(v << 20) >> 20;
	uint32_t hi = (v - (uint32_t)lo) >> 12;
	rv_op(T, RV_LUI, rd, 0, 0, (int32_t)(hi & 0xFFFFF));
	if (lo)
		rv_op(T, RV_ADDI, rd, rd, 0, lo);
}

void rv_addi(struct thumb *T, int rd, int rs, int32_t k, int tmp)
{
	if (rv_simm12(k)) {
		if (k || rd != rs)
			rv_op(T, RV_ADDI, rd, rs, 0, k);
		return;
	}
	if (rd != rs) {
		rv_li(T, rd, (uint32_t)k);
		rv_op(T, RV_ADD, rd, rd, rs, 0);
		return;
	}
	assert(tmp != rs);
	rv_li(T, tmp, (uint32_t)k);
	rv_op(T, RV_ADD, rd, rs, tmp, 0);
}

void rv_place(struct thumb *T, uint32_t label)
{
	thumb_place(T, label);
	T->rvx->t2_known = 0;
}

/* What t2 holds on a way into block label's start (docs/rv32.md §6.9). */
static void blk_merge(struct rv32 *R, uint32_t label)
{
	if (!R->blk_seen || label >= R->nblk)
		return;
	if (!R->blk_seen[label]) {
		R->blk_seen[label] = 1;
		R->blk_known[label] = R->t2_known;
		R->blk_val[label] = R->t2_val;
	} else if (!R->t2_known || !R->blk_known[label] || R->blk_val[label] != R->t2_val) {
		R->blk_known[label] = 0;
	}
}

void rv_b(struct thumb *T, int op, int rs1, int rs2, uint32_t label)
{
	blk_merge(T->rvx, label);
	struct thumb_mi *m = thumb_mi(T, TK_B);
	m->op = (uint8_t)op;
	m->rn = (uint8_t)rs1;
	m->rm = (uint8_t)rs2;
	m->target = label;
}

void rv_j(struct thumb *T, uint32_t label)
{
	rv_b(T, RV_JAL, 0, 0, label);
}

void rv_jsym(struct thumb *T, uint32_t sym)
{
	struct thumb_mi *m = thumb_mi(T, TK_B);
	m->op = RV_JAL;
	m->target = UINT32_MAX;
	m->imm = (int32_t)sym;
}

struct thumb_mi *rv_call(struct thumb *T, uint32_t sym)
{
	struct thumb_mi *m = thumb_mi(T, TK_BL);
	m->target = sym;
	m->rd = X_RA;
	T->rvx->t2_known = 0;
	return m;
}

void rv_la(struct thumb *T, int rd, uint32_t sym, int32_t addend)
{
	struct thumb_mi *m = thumb_mi(T, TK_LIT);
	m->rd = (uint8_t)rd;
	m->target = sym;
	m->imm = addend;
	if (rd == X_T2)
		T->rvx->t2_known = 0;
}

/* ---- the calling convention (docs/rv32.md §5) ----------------------------------- */

static int dword_int(const struct type *t)
{
	if (!t || type_layout((struct type *)t) != 0)
		return 0;
	if (t->kind == TY_BITS)
		t = t->a;
	return (t->kind == TY_INT || t->kind == TY_UNITQ) && t->size == 8;
}

static void abi_of(struct thumb *T, const struct ir_func *f, struct rv_abi *a)
{
	const struct rv32 *R = T->rvx;
	memset(a, 0, sizeof *a);
	uint32_t ncrn = 0, nsaa = 0, j = 0;
	a->np = f->nparams > IR_MAX_ARGS + 1 ? IR_MAX_ARGS + 1 : f->nparams;
	if (f->sret && a->np) {
		struct type *rt = f->regs[0].ty && f->regs[0].ty->kind == TY_REF ? f->regs[0].ty->a : NULL;
		a->reg[0] = -1;
		if (rt && type_layout(rt) == 0 && rt->size <= 8) {
			a->retagg = 1;
			a->retsize = rt->size;
		} else {
			a->words[0] = 1;
			a->reg[0] = X_A0;
			a->nreg[0] = 1;
			a->sret_reg = 1;
			ncrn = 1;
		}
		j = 1;
	}
	for (; j < a->np; j++) {
		int byval = f->byval && f->byval[j];
		struct type *t = f->regs[j].ty;
		if (byval && t && t->kind == TY_REF)
			t = t->a;
		uint32_t size = byval ? (t && type_layout(t) == 0 ? t->size : 0) : thumb_scalar_size(t);
		uint32_t words = (size + 3) / 4;
		a->reg[j] = -1;
		if (byval) {
			a->size[j] = size;
			if (size > 8) {   /* by reference: the caller's copy */
				a->byref[j] = 1;
				words = 1;
			}
		}
		a->words[j] = words;
		if (!words)
			continue;
		if (ncrn + words <= R->nargs) {
			a->reg[j] = (int8_t)(X_A0 + ncrn);
			a->nreg[j] = (uint8_t)words;
			ncrn += words;
			continue;
		}
		if (ncrn < R->nargs) {   /* two words, one register left: the second on the stack */
			a->reg[j] = (int8_t)(X_A0 + ncrn);
			a->nreg[j] = 1;
			a->off[j] = nsaa;
			nsaa += 4;
			ncrn = R->nargs;
			continue;
		}
		if (!byval && !R->e && dword_int(t))
			nsaa = align_up(nsaa, 8);
		a->off[j] = nsaa;
		nsaa += 4 * words;
	}
	a->stack = nsaa;
	uint32_t rs = f->sret ? 0 : thumb_scalar_size(f->ret);
	a->ret = rs > 4 ? 2 : rs ? 1 : 0;
}

/* ---- call-like instructions ------------------------------------------------------ */

static uint32_t opsize(const struct ir_func *f, const struct ir_insn *in)
{
	if (in->dst != IR_NONE)
		return thumb_scalar_size(f->regs[in->dst].ty);
	for (uint32_t k = 0; k < in->n; k++)
		if (in->a[k].kind == IRO_REG)
			return thumb_scalar_size(f->regs[in->a[k].reg].ty);
	return 4;
}

static int is_pow2(int64_t v)
{
	return v > 0 && !((uint64_t)v & ((uint64_t)v - 1));
}

int rv_calllike(struct thumb *T, const struct ir_func *f, const struct ir_insn *in)
{
	const struct rv32 *R = T->rvx;
	switch (in->op) {
	case IR_CALL:
		return 1;
	case IR_MUL: {
		if ((in->a[1].kind == IRO_IMM && is_pow2(in->a[1].imm)) ||
		    (in->a[0].kind == IRO_IMM && is_pow2(in->a[0].imm)))
			return 0;
		return !R->m;
	}
	case IR_DIV: case IR_REM: {
		struct type *t = in->dst != IR_NONE ? f->regs[in->dst].ty : NULL;
		if (in->a[1].kind == IRO_IMM && !thumb_is_signed(t) && is_pow2(in->a[1].imm))
			return 0;
		return opsize(f, in) > 4 || !R->m;
	}
	case IR_OVF_MUL: case IR_CHECK_MUL: {
		struct type *t = in->op == IR_CHECK_MUL ? in->ty : NULL;
		uint32_t n = t ? thumb_scalar_size(t) : 4;
		if (!t)
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG)
					n = thumb_scalar_size(f->regs[in->a[k].reg].ty);
		return n > 4 || !R->m;
	}
	case IR_SHL: case IR_SHR:
		return in->a[1].kind != IRO_IMM && opsize(f, in) > 4;
	case IR_MEMCPY:
		/* Even a six-byte array can need six pairs of byte loads
		 * and stores. Share the helper for copies over one word. */
		return in->ty && type_layout(in->ty) == 0 && in->ty->size > (R->size_opt ? 4u : 16u);
	case IR_FILL: {
		struct type *at = in->ty;
		if (!at || at->kind != TY_ARRAY || type_layout(at->a) != 0)
			return 0;
		uint32_t es = align_up(at->a->size, at->a->align);
		return !(ir_is_scalar(at->a) && es * at->len <= 32 && (!R->size_opt || at->len <= 4) &&
			 (es == 1 || es == 2 || es == 4 || es == 8));
	}
	case IR_INTRINSIC:
		if (in->aux == IRI_SPIN)
			return in->n && in->a[0].kind != IRO_IMM;
		if (in->aux == IRI_ROM_CALL || in->aux == IRI_CORE_LOAD)
			return 1;
		if (in->aux == IRI_UNIT) {
			int64_t s = ir_unit_scale(in->name);
			return !is_pow2(s) && !R->m;
		}
		return 0;
	default:
		return 0;
	}
}

/* ---- frames (docs/rv32.md §5) ------------------------------------------------------ */

/* The registers the prologue saves, highest offset first: ra, then the
 * callee-saved ones by number. */
static uint32_t save_list(const struct cg *g, int *regs)
{
	uint32_t n = 0;
	if (g->lr_needed)
		regs[n++] = X_RA;
	for (int r = 0; r < 32; r++)
		if (g->written & XBIT(r))
			regs[n++] = r;
	return n;
}

static void prologue(struct cg *g)
{
	struct thumb *T = g->T;
	int regs[16];
	uint32_t n = save_list(g, regs), F = g->frame;
	if (!F)
		return;
	uint32_t first = F <= 2032 ? F : align_up(4 * n, T->rvx->stack_align);
	if (first)
		rv_op(T, RV_ADDI, X_SP, X_SP, 0, -(int32_t)first);
	for (uint32_t k = 0; k < n; k++)
		rv_op(T, RV_SW, 0, X_SP, regs[k], (int32_t)(first - 4 * (k + 1)));
	if (F > first) {
		rv_li(T, X_T0, F - first);
		rv_op(T, RV_SUB, X_SP, X_SP, X_T0, 0);
	}
	for (uint32_t i = 0; i < g->fn->nmi; i++)
		g->fn->mi[i].pro = 1;   /* the prologue (docs/debug.md §4) */
}

static void epilogue(struct cg *g)
{
	struct thumb *T = g->T;
	int regs[16];
	uint32_t n = save_list(g, regs), F = g->frame, e0 = g->fn->nmi;
	uint32_t first = F <= 2032 ? F : align_up(4 * n, T->rvx->stack_align);
	if (F > first) {
		rv_li(T, X_T0, F - first);
		rv_op(T, RV_ADD, X_SP, X_SP, X_T0, 0);
	}
	for (uint32_t k = 0; k < n; k++)
		rv_op(T, RV_LW, regs[k], X_SP, 0, (int32_t)(first - 4 * (k + 1)));
	if (first)
		rv_op(T, RV_ADDI, X_SP, X_SP, 0, (int32_t)first);
	rv_op(T, RV_JALR, X_ZERO, X_RA, 0, 0);
	for (uint32_t k = e0; k < g->fn->nmi; k++)
		g->fn->mi[k].pro = 2;   /* an epilogue (docs/debug.md §6) */
}

/* ---- one function ------------------------------------------------------------------- */

/* The call of an extern "C" function (docs/rv32.md §14): Gyr's calls are
 * the psABI's and its frames keep sp as aligned as the psABI wants (16
 * bytes, 4 on RV32E), so the part is a tail jump to the C function, which
 * returns to the Gyr caller with its arguments where that left them:
 *
 *	auipc t0, %pcrel_hi(function)
 *	addi  t0, t0, %pcrel_lo(function)
 *	jalr  zero, 0(t0)
 *
 * It is a part of its own so that gyr stack sees the call: its
 * declared bound and every #[c_callback] fn on top (docs/stack.md §13). */
static void gen_ccall(struct thumb *T, struct ir_func *f, struct thumb_fn *fn)
{
	T->cur = fn;
	T->src_file = 0;
	T->src_pos = 0;
	rv_la(T, X_T0, thumb_sym(T, TS_CSYM, f->mark), 0);
	rv_op(T, RV_JALR, X_ZERO, X_T0, 0, 0);
	fn->pushed = fn->locals = 0;
}

static void compress_regs(struct thumb *T, struct thumb_fn *fn, uint32_t saved, arena *tmp);

static void gen_func(struct thumb *T, struct ir_func *f, struct thumb_fn *fn, arena *tmp)
{
	assert(f->nblocks > 0);
	struct rv32 *R = T->rvx;
	struct cg G;
	memset(&G, 0, sizeof G);
	struct cg *g = &G;
	g->T = T;
	g->f = f;
	g->fn = fn;
	T->cur = fn;
	T->src_file = f->sp.file + 1;
	T->src_pos = f->sp.start + 1;
	R->t2_known = 0;
	fn->nlabels = f->nblocks;
	g->is_main = (f->flags & (IRF_MAIN | IRF_START)) != 0;
	g->is_isr = (f->flags & IRF_ISR) != 0;
	g->no_saves = g->is_main;
	const struct rv_abi *fa = &R->abi[f->mark];
	int never = f->ret && f->ret->kind == TY_NEVER;

	/* uses, the outgoing argument area and the call temporaries */
	g->uses = arena_alloc(tmp, (f->nregs + 1) * sizeof *g->uses);
	memset(g->uses, 0, (f->nregs + 1) * sizeof *g->uses);
	uint32_t outgoing = 0, calltmp = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < x->n; k++)
				if (x->a[k].kind == IRO_REG)
					g->uses[x->a[k].reg]++;
			if (x->sret != IR_NONE)
				g->uses[x->sret]++;
			if (rv_calllike(T, f, x))
				g->lr_needed = 1;
			/* an lr.w/sc.w loop takes ra for its sixth register (rv32_sel.c) */
			if (R->a && x->op == IR_INTRINSIC && lrsc_loop(f, x))
				g->lr_needed = 1;
			if (x->op == IR_CALL && x->callee) {
				const struct rv_abi *ca = &R->abi[x->callee->mark];
				if (ca->stack > outgoing)
					outgoing = ca->stack;
				uint32_t ct = 0;
				for (uint32_t j = 0; j < ca->np; j++)
					if (ca->words[j] && x->callee->byval && x->callee->byval[j])
						ct += align_up(ca->size[j], 8);
				if (ct > calltmp)
					calltmp = ct;
			}
			if (x->op == IR_FILL && rv_calllike(T, f, x) && calltmp < 8)
				calltmp = 8;
		}
	if (never && g->is_main)
		g->lr_needed = 0;   /* main returns to nothing */
	g->outgoing = align_up(outgoing, 8);
	g->calltmp = calltmp;

	/* slots, relative to the slot area */
	uint32_t *rel = arena_alloc(tmp, (f->nslots + 1) * sizeof *rel);
	uint32_t at = 0;
	for (uint32_t s = 0; s < f->nslots; s++) {
		struct type *t = f->slots[s].ty;
		uint32_t sz = t && type_layout(t) == 0 ? t->size : 0, al = t && t->align > 4 ? t->align : 4;
		at = align_up(at, al);
		rel[s] = at;
		at += align_up(sz ? sz : 4, 4);
	}
	uint32_t *prel = arena_alloc(tmp, (fa->np + 1) * sizeof *prel);
	for (uint32_t j = 0; j < fa->np; j++) {
		prel[j] = UINT32_MAX;
		if (j < f->nparams && f->byval && f->byval[j] && fa->words[j] && fa->reg[j] >= 0 && !fa->byref[j]) {
			prel[j] = at;
			at += 4 * fa->words[j];
		}
	}
	uint32_t res_rel = UINT32_MAX;
	if (fa->retagg) {
		at = align_up(at, 8);
		res_rel = at;
		at += 8;
	}

	/* hints: where parameters arrive, call results and returned values go */
	int8_t *prefer = arena_alloc(tmp, f->nregs + 1);
	memset(prefer, -1, f->nregs + 1);
	for (uint32_t j = 0; j < fa->np && j < f->nregs; j++)
		if (fa->reg[j] >= 0 && fa->nreg[j] == fa->words[j] && prel[j] == UINT32_MAX)
			prefer[j] = fa->reg[j];
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			if (x->op == IR_CALL && x->dst != IR_NONE && prefer[x->dst] < 0)
				prefer[x->dst] = X_A0;
			if (x->op == IR_RET && x->n && x->a[0].kind == IRO_REG && prefer[x->a[0].reg] < 0)
				prefer[x->a[0].reg] = X_A0;
			if (x->op == IR_CALL && x->callee) {
				const struct rv_abi *ca = &R->abi[x->callee->mark];
				uint32_t off = x->callee->sret ? 1 : 0;
				for (uint32_t k = 0; k < x->n && k + off < ca->np; k++) {
					uint32_t r = x->a[k].kind == IRO_REG ? x->a[k].reg : IR_NONE;
					if (r < f->nregs && prefer[r] < 0 && ca->reg[k + off] >= 0 &&
					    !(x->callee->byval && x->callee->byval[k + off]))
						prefer[r] = ca->reg[k + off];
				}
			}
		}
	if (rv_ra_run(T, f, prefer, tmp, &g->ra) != 0) {
		T->errors++;
		return;
	}
	g->spill_base = g->outgoing + calltmp;
	uint32_t slot_base = align_up(g->spill_base + g->ra.spill, 8);
	g->slot_off = arena_alloc(tmp, (f->nslots + 1) * sizeof *g->slot_off);
	for (uint32_t s = 0; s < f->nslots; s++)
		g->slot_off[s] = slot_base + rel[s];
	g->psave = arena_alloc(tmp, (fa->np + 1) * sizeof *g->psave);
	for (uint32_t j = 0; j < fa->np; j++)
		g->psave[j] = prel[j] == UINT32_MAX ? UINT32_MAX : slot_base + prel[j];
	g->res_slot = res_rel == UINT32_MAX ? UINT32_MAX : slot_base + res_rel;
	/* the saves on top: ra and the callee-saved registers the body holds
	 * values in (g->written: the prologue's list) */
	g->written = g->no_saves ? 0 : g->ra.used & R->saved;
	uint32_t nsave = (uint32_t)__builtin_popcount(g->written) + (g->lr_needed ? 1u : 0u);
	uint32_t locals = align_up(slot_base + at, 4);
	g->frame = align_up(locals + 4 * nsave, R->stack_align);
	if (g->frame > THUMB_MAX_FRAME) {
		error_at(f->sp, "fn %s needs a frame of %u bytes, more than THUMB_MAX_FRAME (%u)", f->name, g->frame,
			 THUMB_MAX_FRAME);
		T->errors++;
		return;
	}
	fn->pushed = 4 * nsave;
	fn->locals = g->frame - fn->pushed;
	fn->spill = g->ra.spill;
	fn->outgoing = g->outgoing;
	fn->saves_lr = (uint8_t)g->lr_needed;
	fn->exc_frame = 0;
	thumb_alignments(g, tmp);
	thumb_ir_loops(T, f, fn);
	/* registers that are a static's address in SRAM, or a field's or a
	 * constant element's of one, each its one definition (docs/rv32.md
	 * §6.2): that constant at each use, nothing held in between */
	rv_remat(g, tmp);

	prologue(g);
	g->skip_block = arena_alloc(tmp, f->nblocks + 1);
	memset(g->skip_block, 0, f->nblocks + 1);
	rv_gen_entry(g);
	/* t2 across block starts (docs/rv32.md §6.9): a block with one
	 * predecessor, before it in the order, keeps what t2 holds on every
	 * way in (its branches and the fall from the block before it) */
	uint32_t *np = arena_alloc(tmp, (f->nblocks + 1) * sizeof *np), *pred = arena_alloc(tmp, (f->nblocks + 1) * sizeof *pred);
	uint8_t *self = arena_alloc(tmp, f->nblocks + 1);
	memset(np, 0, (f->nblocks + 1) * sizeof *np);
	memset(self, 0, f->nblocks + 1);
	for (uint32_t k = 0; k < f->nblocks; k++) {
		const struct ir_insn *t = f->blocks[k].n ? &f->blocks[k].ins[f->blocks[k].n - 1] : NULL;
		for (uint32_t s = 0; t && s < t->nsucc; s++) {
			if (t->succ[s] == k) {   /* a loop of one block: its back edge */
				self[k] = 1;
				continue;
			}
			np[t->succ[s]]++;
			pred[t->succ[s]] = k;
		}
	}
	R->nblk = f->nblocks;
	R->blk_seen = arena_alloc(tmp, f->nblocks + 1);
	R->blk_known = arena_alloc(tmp, f->nblocks + 1);
	R->blk_val = arena_alloc(tmp, (f->nblocks + 1) * sizeof *R->blk_val);
	memset(R->blk_seen, 0, f->nblocks + 1);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct thumb_mi *last = fn->nmi ? &fn->mi[fn->nmi - 1] : NULL;
		int jumped = last && ((last->kind == TK_B && last->op == RV_JAL) || last->kind == TK_EPI);
		if (!jumped)
			blk_merge(R, b);
		int keep = b && np[b] == 1 && pred[b] < b && !g->skip_block[pred[b]] && R->blk_seen[b] &&
			   R->blk_known[b];
		uint32_t val = R->blk_val[b], mark = fn->nmi;
		/* a loop of one block keeps what t2 held on the way in when its
		 * back edge holds the same; else the block is made again with t2
		 * unknown at its start */
		for (int pass = 0; pass < 2; pass++) {
			rv_place(T, b);
			if (keep) {
				R->t2_known = 1;
				R->t2_val = val;
			}
			thumb_mi(T, TK_BLOCK)->target = b;
			if (g->skip_block[b])
				break;
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				if (g->skip_next) {
					g->skip_next--;
					continue;
				}
				rv_gen_insn(g, b, i);
			}
			if (!keep || !self[b] || R->blk_known[b])
				break;
			fn->nmi = mark;   /* the back edge had another t2 */
			keep = 0;
			g->skip_next = 0;
		}
	}
	R->blk_seen = NULL;
	R->nblk = 0;
	struct thumb_mi *body = fn->mi;
	uint32_t nbody = fn->nmi;
	/* In explicit size mode share the last restore sequence. With a saved
	 * register, even compressed loads, sp adjustment and return cost more
	 * than a four-byte jump. All jumps go forward, so they add no back
	 * edges. Bound the distance by eight bytes per body instruction (the
	 * longest relaxed form) to keep even the first jump in JAL range. */
	uint32_t last_epi = 0, shared = UINT32_MAX;
	if (R->size_opt && nsave && nbody < (1u << 20) / 8)
		for (uint32_t k = nbody; k-- > 0;)
			if (body[k].kind == TK_EPI) {
				last_epi = k;
				break;
			}
	fn->mi = NULL;
	fn->nmi = fn->capmi = 0;
	for (uint32_t i = 0; i < nbody; i++) {
		if (body[i].kind != TK_EPI) {
			*thumb_mi(T, body[i].kind) = body[i];
			continue;
		}
		T->src_file = body[i].file;
		T->src_pos = body[i].pos;
		/* The result moves precede TK_EPI. Keep the return's source
		 * location on the jump and the body CFI until the first load. */
		if (i < last_epi) {
			if (shared == UINT32_MAX)
				shared = thumb_label(T);
			rv_j(T, shared);
			continue;
		}
		if (shared != UINT32_MAX)
			rv_place(T, shared);
		epilogue(g);
	}
	if (R->compress && !T->errors)
		compress_regs(T, fn, g->ra.used & R->saved, tmp);
}

/* ---- register choice for compressed instructions (docs/rv32.md §6.12) --------------- */

/* Which of rd, rs1, rs2 instruction m names as registers: bits 0, 1, 2. */
static unsigned mi_fields(const struct thumb_mi *m)
{
	switch (m->kind) {
	case TK_B: return 6;   /* rs1, rs2 (a jump: zero, zero) */
	case TK_LIT: return 1;
	case TK_OP: break;
	default: return 0;
	}
	switch (m->op) {
	case RV_LUI: case RV_AUIPC: case RV_JAL: case RV_CSRRWI: case RV_CSRRSI: case RV_CSRRCI:
		return 1;
	case RV_FENCE: case RV_FENCE_I: case RV_ECALL: case RV_EBREAK: case RV_MRET: case RV_WFI:
		return 0;
	case RV_SB: case RV_SH: case RV_SW:
		return 6;
	case RV_JALR: case RV_LB: case RV_LH: case RV_LW: case RV_LBU: case RV_LHU: case RV_ADDI: case RV_SLTI:
	case RV_SLTIU: case RV_XORI: case RV_ORI: case RV_ANDI: case RV_SLLI: case RV_SRLI: case RV_SRAI:
	case RV_CSRRW: case RV_CSRRS: case RV_CSRRC: case RV_LR_W: case RV_CLZ: case RV_CTZ: case RV_CPOP:
	case RV_SEXT_B: case RV_SEXT_H: case RV_RORI: case RV_ORC_B: case RV_REV8: case RV_BCLRI: case RV_BEXTI:
	case RV_BINVI: case RV_BSETI: case RV_BREV8: case RV_ZIP: case RV_UNZIP:
		return 3;
	default:
		return 7;   /* rd, rs1, rs2 */
	}
}

/* The bytes m's compressed form saves with the registers renamed by map. */
static unsigned mi_saving(const struct thumb_mi *m, const uint8_t *map)
{
	int rd = map[m->rd & 31], rn = map[m->rn & 31], rm = map[m->rm & 31];
	if (m->kind == TK_B)
		return (m->op == RV_BEQ || m->op == RV_BNE) &&
		       ((!rm && rn >= X_S0 && rn <= X_A5) || (!rn && rm >= X_S0 && rm <= X_A5)) ? 2 : 0;
	if (m->kind != TK_OP)
		return 0;
	return rv32_cform_of(m->op, rd, rn, rm, m->imm) >= 0 ? 2 : 0;
}

static unsigned fn_saving(const struct thumb_fn *fn, const uint8_t *map)
{
	unsigned n = 0;
	for (uint32_t k = 0; k < fn->nmi; k++)
		n += mi_saving(&fn->mi[k], map);
	return n;
}

static uint32_t mi_reads(const struct thumb_mi *m)
{
	unsigned f = mi_fields(m);
	return (f & 2 ? XBIT(m->rn) : 0) | (f & 4 ? XBIT(m->rm) : 0);
}

static uint32_t mi_writes(const struct thumb_mi *m)
{
	return mi_fields(m) & 1 ? XBIT(m->rd) : 0;
}

static void mi_rename(struct thumb_mi *m, const uint8_t *map)
{
	unsigned f = mi_fields(m);
	if (f & 1)
		m->rd = map[m->rd];
	if (f & 2)
		m->rn = map[m->rn];
	if (f & 4)
		m->rm = map[m->rm];
}

/* The argument and result registers of the convention abi (bits). */
static uint32_t abi_regs(const struct rv_abi *a)
{
	uint32_t r = a->ret || a->retagg || a->sret_reg ? XBIT(X_A0) | XBIT(X_A1) : 0;
	for (uint32_t j = 0; j < a->np; j++)
		for (uint32_t w = 0; a->reg[j] >= 0 && w < a->nreg[j]; w++)
			r |= XBIT(a->reg[j] + (int)w);
	return r;
}

/* A value passed on where it arrived, or returned where a callee left
 * it, need not appear in any explicit operand. Helpers and indirect calls
 * take at most four words. The trap stub supplies its own arguments. */
static uint32_t call_regs(const struct thumb *T, const struct thumb_mi *m)
{
	if (m->kind == TK_OP && m->op == RV_JALR)
		return m->rd == X_RA ? 0xFu << X_A0 : 0;
	uint32_t sym;
	if (m->kind == TK_BL && !m->site && m->target != UINT32_MAX)
		sym = m->target;
	else if (m->kind == TK_B && m->target == UINT32_MAX)
		sym = (uint32_t)m->imm;
	else
		return 0;
	const struct thumb_sym *y = &T->syms[sym];
	const struct thumb_fn *c = y->kind == TS_FN ? &T->img->fns[y->idx] : NULL;
	const struct ir_func *cf = c ? (c->ir ? c->ir : c->cfn) : NULL;
	return cf ? abi_regs(&T->rvx->abi[cf->mark]) : 0xFu << X_A0;
}

/* Caller-saved registers live after each instruction. A scratch value
 * can reach another block (in particular t2's cached address), so join
 * both ways out of each branch and iterate for back edges. */
static uint32_t *scratch_live(const struct thumb *T, const struct thumb_fn *fn, arena *tmp)
{
	uint32_t *labels = arena_alloc(tmp, (fn->nlabels + 1) * sizeof *labels);
	uint32_t *live = arena_alloc(tmp, (fn->nmi + 1) * sizeof *live);
	memset(labels, 0, (fn->nlabels + 1) * sizeof *labels);
	int changed;
	do {
		changed = 0;
		uint32_t bits = 0;
		for (uint32_t i = fn->nmi; i-- > 0;) {
			const struct thumb_mi *m = &fn->mi[i];
			if (m->kind == TK_B) {
				if (m->op == RV_JAL)
					bits = 0;
				bits |= m->target == UINT32_MAX ? call_regs(T, m) : labels[m->target];
			}
			live[i] = bits;
			if (m->kind == TK_BL || (m->kind == TK_OP && m->op == RV_JALR))
				bits = m->rd == X_ZERO ? XBIT(X_A0) | XBIT(X_A1) : call_regs(T, m);
			bits = (bits & ~mi_writes(m)) | mi_reads(m);
			if (m->kind == TK_LABEL && labels[m->target] != bits) {
				labels[m->target] = bits;
				changed = 1;
			}
		}
	} while (changed);
	return live;
}

/* Rename a complete straight-line lifetime, from a fresh definition to
 * the last use. Only borrow argument registers already written here so
 * the interrupt entry never has to save another register. Reserve the
 * chosen register throughout the range for the next scratch pass. */
static void compact_scratch(const struct thumb *T, struct thumb_fn *fn, arena *tmp)
{
	uint32_t written = 0;
	for (uint32_t i = 0; i < fn->nmi; i++)
		written |= mi_writes(&fn->mi[i]);
	uint32_t spare = written & (0x3Fu << X_A0);
	if (!spare || !(written & (XBIT(X_T0) | XBIT(X_T1) | XBIT(X_T2))))
		return;
	uint32_t *live = scratch_live(T, fn, tmp);
	uint8_t map[32];
	for (int r = 0; r < 32; r++)
		map[r] = (uint8_t)r;
	for (int r = X_T2; r >= X_T0; r--) {
		uint32_t start = 0, avail = 0;
		for (uint32_t i = 0; i < fn->nmi; i++) {
			const struct thumb_mi *m = &fn->mi[i];
			if (m->pro || (m->kind != TK_OP && m->kind != TK_LIT && m->kind != TK_B) ||
			    (m->kind == TK_OP && m->op == RV_JALR)) {
				avail = 0;
				continue;
			}
			uint32_t reads = mi_reads(m), writes = mi_writes(m);
			if ((writes & XBIT(r)) && !(reads & XBIT(r))) {
				start = i;
				avail = spare;
			}
			avail &= ~(reads | writes | live[i]);
			if (avail && !(live[i] & XBIT(r))) {
				map[r] = (uint8_t)__builtin_ctz(avail);
				for (uint32_t k = start; k <= i; k++) {
					mi_rename(&fn->mi[k], map);
					live[k] |= XBIT(map[r]);
				}
				map[r] = (uint8_t)r;
				avail = 0;
			}
			if (m->kind == TK_B)
				avail = 0;
		}
	}
}

/* Only s0 and s1 of the saved registers have short forms. Swap each
 * with the most profitable higher register already in use. Leave the
 * frame, save order and unwind information unchanged. */
static void compact_saved(struct thumb_fn *fn, uint32_t saved)
{
	if (!(saved & ~(XBIT(X_S0) | XBIT(X_S1))))
		return;
	uint8_t map[32];
	for (int r = 0; r < 32; r++)
		map[r] = (uint8_t)r;
	unsigned base = fn_saving(fn, map), best = base;
	for (int r = X_S0; r <= X_S1; r++) {
		if (!(saved & XBIT(r)))
			continue;
		int pick = r;
		for (int s = X_S2; s <= X_S11; s++) {
			if (!(saved & XBIT(s)) || map[s] != s)
				continue;
			map[r] = (uint8_t)s;
			map[s] = (uint8_t)r;
			unsigned n = fn_saving(fn, map);
			if (n > best)
				best = n, pick = s;
			map[s] = (uint8_t)s;
		}
		map[r] = (uint8_t)pick;
		map[pick] = (uint8_t)r;
	}
	if (best > base)
		for (uint32_t k = 0; k < fn->nmi; k++)
			if (!fn->mi[k].pro)
				mi_rename(&fn->mi[k], map);
}

/* Assign wholly unused argument registers first. Try t2 and t0 together
 * (a store of t0 through t2 needs both for c.sw), then t1. */
static void rename_scratch(struct thumb_fn *fn, uint32_t used)
{
	uint8_t map[32];
	for (int r = 0; r < 32; r++)
		map[r] = (uint8_t)r;
	int freeregs[6], nf = 0;
	for (int r = X_A0; r <= X_A5; r++)
		if (!(used & XBIT(r)))
			freeregs[nf++] = r;
	if (!nf || !(used & (XBIT(X_T0) | XBIT(X_T1) | XBIT(X_T2))))
		return;
	unsigned base = fn_saving(fn, map), best = base;
	int b2 = X_T2, b0 = X_T0;
	for (int i = -1; i < nf; i++)
		for (int j = -1; j < nf; j++) {
			if (i >= 0 && i == j)
				continue;
			map[X_T2] = (uint8_t)(i < 0 ? X_T2 : freeregs[i]);
			map[X_T0] = (uint8_t)(j < 0 ? X_T0 : freeregs[j]);
			unsigned s = fn_saving(fn, map);
			if (s > best)
				best = s, b2 = map[X_T2], b0 = map[X_T0];
		}
	map[X_T2] = (uint8_t)b2;
	map[X_T0] = (uint8_t)b0;
	for (int i = 0; i < nf; i++) {
		if (freeregs[i] == b2 || freeregs[i] == b0)
			continue;
		map[X_T1] = (uint8_t)freeregs[i];
		unsigned s = fn_saving(fn, map);
		if (s > best) {
			best = s;
			continue;
		}
		map[X_T1] = X_T1;
	}
	if (best > base)
		for (uint32_t k = 0; k < fn->nmi; k++)
			mi_rename(&fn->mi[k], map);
}

static void compress_regs(struct thumb *T, struct thumb_fn *fn, uint32_t saved, arena *tmp)
{
	uint32_t used = abi_regs(&T->rvx->abi[fn->ir->mark]);
	for (uint32_t k = 0; k < fn->nmi; k++) {
		const struct thumb_mi *m = &fn->mi[k];
		if (m->kind == TK_WORD)
			return;
		used |= mi_reads(m) | mi_writes(m) | call_regs(T, m);
	}
	rename_scratch(fn, used);
	if (T->rvx->size_opt) {
		compact_scratch(T, fn, tmp);
		compact_saved(fn, saved);
	}
}

/* ---- interrupt enables (docs/rv32.md §4) --------------------------------------------- */

/* Every store of a constant to the manifest's set words (IRQ_ENABLES)
 * enables sources the program must bind: the jump table of the trap entry
 * ends at the last bound one. A value computed at run time makes the
 * table hold every source, the unbound ones leading to __bad_trap. */
static void vector_enables(struct thumb *T)
{
	struct ir_program *ir = T->ir;
	const struct manifest *m = T->m;
	uint32_t set = m->rvhal.irq_set, words = (m->nvectors + 31) / 32;
	for (uint32_t i = 0; set && i < ir->nfuncs && !T->errors; i++) {
		const struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *x = &f->blocks[b].ins[k];
				if ((x->op != IR_FIELD_RMW && x->op != IR_STORE) || x->a[0].kind != IRO_IMM)
					continue;
				uint32_t a = (uint32_t)x->a[0].imm;
				if (a < set || a >= set + 4 * words || (a & 3))
					continue;
				if (x->a[1].kind != IRO_IMM) {
					T->rvx->irq_full = 1;
					continue;
				}
				uint64_t bits = x->op == IR_FIELD_RMW ? ((uint64_t)x->a[1].imm << x->k) & x->mask
					: (uint64_t)x->a[1].imm;
				for (uint32_t n = 0; n < 32; n++) {
					uint32_t vec = 1 + 32 * ((a - set) / 4) + n;
					if (!(bits >> n & 1))
						continue;
					int bound = 0;
					for (uint32_t v = 0; v < ir->nvectors; v++)
						bound |= ir->vectors[v].fn && ir->vectors[v].number == (int)vec;
					if (bound)
						continue;
					const char *name = vec < m->nvectors ? m->vectors[vec] : "?";
					error_at(x->sp, "this write may enable the %s interrupt, but the program binds no "
						 "#[isr(%s)], so the trap entry would find no handler for source %u; bind one "
						 "with #[isr(%s)] fn …", name, name, vec - 1, name);
					T->errors++;
				}
			}
	}
}

/* May the atomic make an lr.w/sc.w loop (rv32_sel.c, docs/rv32.md §6.5)?
 * Or and and are one AMO; so is a word's add, sub or swap, and a swap of
 * 0; the rest of a byte's or halfword's add, sub and swap loop. */
static int lrsc_loop(const struct ir_func *f, const struct ir_insn *x)
{
	if (x->aux != IRI_ATOMIC_ADD && x->aux != IRI_ATOMIC_SUB && x->aux != IRI_ATOMIC_SWAP)
		return 0;
	if (x->n < 2)
		return 1;
	if (x->aux == IRI_ATOMIC_SWAP && x->a[1].kind == IRO_IMM && x->a[1].imm == 0)
		return 0;
	const struct type *t = x->dst != IR_NONE && x->dst < f->nregs ? f->regs[x->dst].ty
		: x->a[1].kind == IRO_REG && x->a[1].reg < f->nregs ? f->regs[x->a[1].reg].ty : NULL;
	if (!t || type_layout((struct type *)t) != 0)
		return 1;
	return t->size < 4;
}

/* ---- the driver ---------------------------------------------------------------------- */

/* [security] mpu = "guard" (docs/security.md §10), once every function's
 * frame is known: the guard under the stack deep enough that no frame
 * steps over it, the region table and its PMP entries, the parts __pmp
 * and __guard. */
static void guard_parts(struct thumb *T, const struct ir_func *mainf)
{
	struct thumb_image *img = T->img;
	struct rv32 *R = T->rvx;
	const struct ir_program *ir = T->ir;
	(void)mainf;
	/* there is no stack limit register: the first frame that reaches into
	 * the guard starts at most F below its end, F the largest frame; the
	 * next frame, or the trap entry's I bytes, then lies wholly in the
	 * guard if it is 2F + I deep, so the first store of either is the
	 * guard's (F at least I) */
	uint32_t frame = 0, irq = 0;
	for (uint32_t i = 0; i < img->nfns; i++)
		if (img->fns[i].kind == THF_FUNC || img->fns[i].kind == THF_ISR)
			if (img->fns[i].pushed + img->fns[i].locals > frame)
				frame = img->fns[i].pushed + img->fns[i].locals;
	for (uint32_t v = 0; v < ir->nvectors; v++)
		if (ir->vectors[v].fn)
			R->bound = 1;
	if (R->bound)
		irq = R->e ? 48 : 80;
	if (frame < irq)
		frame = irq;
	if (frame < 16)   /* at least a 16-byte frame: code gyr stack does not see (rom_call) */
		frame = 16;
	uint32_t need = 2 * frame + irq, sg = T->guard;
	while (sg < need)
		sg <<= 1;
	R->stack_guard = sg;
	if (rv_guard_table(T)) {
		T->errors++;
		return;
	}
	T->guard_rows = img->guard->n;
	R->pmp_entries = T->has_ram ? T->m->protect.regions : img->guard_pmp->n;
	struct thumb_fn *pf = thumb_part(T, "__pmp", THF_RUNTIME);
	pf->vector = -201;
	R->pmp_sym = thumb_sym(T, TS_FN, thumb_part_index(T, pf));
	struct thumb_fn *gf = thumb_part(T, "__guard", THF_RUNTIME);
	gf->vector = -202;
	R->guard_sym = thumb_sym(T, TS_FN, thumb_part_index(T, gf));
}

static int by_size(const void *x, const void *y)
{
	const struct thumb_static *a = *(struct thumb_static *const *)x;
	const struct thumb_static *b = *(struct thumb_static *const *)y;
	if (a->size != b->size)
		return a->size < b->size ? -1 : 1;
	return (a > b) - (a < b);   /* original order in img->statics */
}

/* Group small globals ahead of buffers and data stacks so that more
 * fit within gp's 4 KiB window. Only reassign addresses in the Gyr
 * portion of .bss, before relocation. All objects here have the same
 * word alignment unless guards require a larger granule. */
static void pack_bss(struct thumb *T)
{
	struct thumb_image *img = T->img;
	struct thumb_static **v = arena_alloc(T->a, (img->nstatics + 1) * sizeof *v);
	uint32_t n = 0;
	for (uint32_t i = 0; i < img->nstatics; i++) {
		struct thumb_static *s = &img->statics[i];
		if (s->space == IRS_RAM && !s->kept && !s->init)
			v[n++] = s;
	}
	qsort(v, n, sizeof *v, by_size);
	uint32_t addr = img->bss_start;
	for (uint32_t i = 0; i < n; i++) {
		v[i]->addr = addr;
		addr += align_up(v[i]->size, 4);
	}
}

/* gp, the statics' base (docs/rv32.md §5): on a core with 32 registers,
 * in an image (a library's statics move, §15), when the functions name
 * statics in SRAM at least twice. A multiple of 4 KiB within 2 KiB below
 * the lowest named static when every named static is in reach of it (one
 * lui sets it), else the lowest plus 2 KiB, which reaches 4 KiB of them.
 * t3 leaves the allocator: it is the code generator's fifth scratch
 * register, in gp's place. */
static void gp_window(struct thumb *T, int lib)
{
	struct rv32 *R = T->rvx;
	const struct thumb_image *img = T->img;
	const struct ir_program *ir = T->ir;
	if (lib || R->e)
		return;
	if (R->size_opt && !T->guard && img->data_size + img->bss_size > 4096)
		pack_bss(T);
	uint64_t lo = UINT64_MAX, hi = 0;
	uint32_t uses = 0, data_refs = 0, bss_refs = 0;
	for (uint32_t k = 0; k < ir->nfuncs; k++) {
		const struct ir_func *f = ir->funcs[k];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->op != IR_GLOBAL || !in->glob || in->glob->id >= T->nids)
					continue;
				uint32_t si = T->static_of_id[in->glob->id];
				if (si == UINT32_MAX || img->statics[si].space != IRS_RAM || img->statics[si].kept)
					continue;
				const struct thumb_static *st = &img->statics[si];
				if (st->addr < img->bss_start)
					data_refs++;
				else if (st->addr - img->bss_start < 4096)
					bss_refs++;
				lo = st->addr < lo ? st->addr : lo;
				hi = (uint64_t)st->addr + st->size > hi ? (uint64_t)st->addr + st->size : hi;
				uses++;
			}
	}
	if (uses < 2 || lo < 2048 || hi <= lo)
		return;
	uint64_t page = (lo - 2048 + 4095) & ~(uint64_t)4095;
	R->gp = (uint32_t)(hi - 1 <= page + 2047 ? page : lo + 2048);
	/* Linked C initialisers can fill the entire first window. */
	if (R->size_opt && img->bss_start >= lo + 4096 && bss_refs > data_refs)
		R->gp = img->bss_start + 2048;
	R->gpbase = 1;
	R->alloc &= ~XBIT(X_T3);
}

struct thumb_image *rv32_build(struct ir_program *ir, int opt)
{
	return rv32_build_view(ir, opt, NULL, 0);
}

struct thumb_image *rv32_build_view(struct ir_program *ir, int opt, const struct manifest *view,
				    uint32_t statics_base)
{
	struct program *p = ir->p;
	const struct manifest *m = view ? view : p->manifest;
	if (!m || !rv32_target(m) || !m->riscv.present) {
		error_plain("the RV32 backend generates code for RISC-V parts (arch Rv32 with a RISCV table); "
			    "%s is %s", m ? m->name : "the program's part", m && m->arch ? m->arch : "of no known arch");
		return NULL;
	}
	const struct mf_riscv *rv = &m->riscv;
	int lib = p->lib;   /* gyr build --lib (docs/rv32.md §15) */
	struct ir_func *mainf = NULL;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		if ((ir->funcs[i]->flags & (IRF_MAIN | IRF_START)) && !ir->funcs[i]->core)
			mainf = ir->funcs[i];
		/* core blocks need the part's start method (LAUNCH, docs/rv32.md
		 * §10); named cores (CORES, the C6's LP core) are task 59's */
		if (ir->funcs[i]->core && !m->rvlaunch.method && !view) {
			error_at(ir->funcs[i]->sp, "core blocks are not supported by the RV32 backend yet (docs/targets.md"
				 "): %s is of core %u", ir->funcs[i]->name, ir->funcs[i]->core);
			return NULL;
		}
	}
	if (!mainf && !lib) {
		int async_main = 0;
		for (uint32_t t = 0; t < ir->ntasks; t++)
			async_main |= ir->tasks[t].main;
		if (async_main)
			error_plain("async fn main runs on the micro executor, std's exec.micro, which "
				    "was not loaded (the program needs a device and the standard library)");
		else
			error_plain("the program has no fn main, so there is nothing to build");
		return NULL;
	}

	arena a = {0};
	struct thumb_image *img = arena_alloc(&a, sizeof *img);
	memset(img, 0, sizeof *img);
	img->a = a;
	img->m = m;
	img->net_connections = ir->p && ir->p->cfg.net.connections ? ir->p->cfg.net.connections
								     : NET_DEFAULT_CONNECTIONS;
	img->tls_connections = ir->p && ir->p->cfg.tls_connections ? ir->p->cfg.tls_connections
								     : TLS_DEFAULT_CONNECTIONS;
	struct thumb T;
	struct rv32 R;
	memset(&T, 0, sizeof T);
	memset(&R, 0, sizeof R);
	T.img = img;
	T.ir = ir;
	T.p = p;
	T.m = m;
	T.a = &img->a;
	T.backend = "RV32";
	T.rvx = &R;
	T.statics_base = statics_base;
	R.vectors_part = UINT32_MAX;
	R.lp = view && view->view_core;
	img->loaded = (uint8_t)(view != NULL);
	R.e = rv->isa.e, R.m = rv->isa.m, R.a = rv->isa.a, R.c = rv->isa.c;
	R.zba = R.zbb = R.zbs = rv->isa.zb;
	R.masked = rv->isa.masked;
	R.timing = !strcmp(rv->timing, "c3") ? RV_TIMING_C3 : RV_TIMING_HAZARD3;
	img->opt = opt >= 0 ? opt : 0;
	R.size_opt = img->opt == 0;
	R.compress = (uint8_t)(R.c && img->opt != 2);
	img->rv_compressed = R.compress;
	if (img->opt != 2)
		opt_size_run(ir);
	/* the registers values live in (docs/rv32.md §5): a0-a7 and t3-t6
	 * caller-saved, s0-s11 callee-saved; on RV32E a0-a5, s0, s1 */
	R.saved = XBIT(X_S0) | XBIT(X_S1);
	R.alloc = R.saved | 0x3Fu << X_A0;
	R.nargs = 6;
	R.stack_align = 4;
	if (!R.e) {
		R.saved |= 0x3FFu << X_S2;
		R.alloc |= R.saved | XBIT(X_A6) | XBIT(X_A7) | 0xFu << X_T3;
		R.nargs = 8;
		R.stack_align = 16;
	}
	R.irq_sym = UINT32_MAX;
	R.imagedef_part = UINT32_MAX;
	for (int i = 0; i < RH__COUNT; i++)
		R.helper[i] = UINT32_MAX;
	img->rv = (uint8_t)(RV_ON | (R.e ? RV_E : 0) | (R.a ? 0 : RV_NO_A) | (R.m ? 0 : RV_NO_M) |
			    (rv->isa.zb ? RV_ZB : 0));
	img->rv_timing = R.timing;
	img->lib = (uint8_t)lib;
	img->base = lib ? 0 : rv->boot;
	img->ram_end = m->sram.start + m->sram.size;
	uint32_t top = rv->stack ? rv->stack : img->ram_end;
	T.guard = view ? 0 : guard_granule(p);   /* a loaded core's image has no guards (docs/rv32.md §16) */
	R.pmp_sym = R.guard_sym = UINT32_MAX;
	if (T.guard && m->protect.kind != MF_PROT_PMP && m->protect.kind != MF_PROT_PMP_NAPOT) {
		error_plain("[security] mpu = \"guard\": the RV32 backend programs RISC-V's PMP, which the "
			    "%s does not have", m->name);
		thumb_free(img);
		return NULL;
	}
	/* 16 bytes, so that sp stays 16-byte aligned: the trap word 4 bytes above
	 * the stack top and the faulting call's address at it, as the Thumb
	 * backend has them; a test image's verdict and case below the trap word
	 * as there too (docs/rv32.md §3) */
	if (T.guard && lib) {
		error_plain("[security] mpu = \"guard\" does not apply to gyr build --lib: a library has no startup to program the PMP (docs/toolchain.md)");
		thumb_free(img);
		return NULL;
	}
	if ((thumb_needs_trap_word(ir) || p->test_image || T.guard) && !lib) {   /* a guard hit is a trap */
		img->reserved = 16;
		img->trap_word = top - 12;
	}
	if (T.guard) {
		/* below the reserved words, the save area of the guards' handler:
		 * x0..x31 (docs/security.md §10) */
		img->reserved += 128;
		R.guard_save = top - img->reserved;
	}
	if (p->test_image && !lib) {
		img->trap_word = top - 4;
		img->test_verdict = top - 12;
		img->test_case = top - 16;
	}
	img->stack_top = top - img->reserved;
	T.trap_main = T.sym_bad = T.init_hook = T.on_trap = T.launch_hook = UINT32_MAX;
	for (int i = 0; i < 4; i++)
		T.core_sym[i] = UINT32_MAX;
	for (int i = 0; i < IRT__COUNT; i++)
		T.trap_sym[i] = UINT32_MAX;
	T.nparts_max = ir->nfuncs + 16 + RH__COUNT + IRT__COUNT;
	img->fns = arena_alloc(T.a, T.nparts_max * sizeof *img->fns);
	T.main_never = mainf && mainf->ret && mainf->ret->kind == TY_NEVER;

	/* The C objects the program links (docs/rv32.md §14, docs/link.md §7):
	 * resolved here, so that the layout of the statics knows their sizes;
	 * placed and relocated by rv_link. A library links none. */
	int c_failed = 0;
	img->clink = lib ? NULL : cabi_link(ir, T.a, LINK_RV32, R.e, &c_failed);
	T.errors += c_failed;
	thumb_layout_statics(&T);
	gp_window(&T, lib);
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		T.has_ram |= (ir->funcs[i]->flags & IRF_RAM) != 0;
	img->ramtext_start = (img->bss_start + img->bss_size + 3) & ~3u;
	if (T.guard && T.has_ram)   /* its region's start on the granule (docs/security.md §3) */
		img->ramtext_start = (img->bss_start + img->bss_size + T.guard - 1) / T.guard * T.guard;
	thumb_params_used(&T);
	/* a loaded core's vector table first: the core starts 0x80 above it,
	 * at the startup (docs/rv32.md §16) */
	if (R.lp)
		R.vectors_part = thumb_part_index(&T, thumb_part(&T, "__vectors", THF_VECTORS));
	struct thumb_fn *init = lib ? NULL : thumb_part(&T, "__reset", THF_INIT);
	if (init)
		T.reset_sym = thumb_sym(&T, TS_FN, thumb_part_index(&T, init));
	/* the boot ROM's metadata block right after the startup (docs/rv32.md
	 * §2, docs/manifest.md §24.10) */
	if (init && m->imagedef.present)
		R.imagedef_part = thumb_part_index(&T, thumb_part(&T, "__image_def", THF_VECTORS));
	T.fn_sym = arena_alloc(T.a, (ir->nfuncs + 1) * sizeof *T.fn_sym);
	struct thumb_fn **part = arena_alloc(T.a, (ir->nfuncs + 1) * sizeof *part);
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			struct ir_func *f = ir->funcs[i];
			f->mark = i;
			int first = lib ? (f->flags & IRF_EXPORT) != 0 : f == mainf;
			if (pass != (first ? 0 : 1))
				continue;
			struct thumb_fn *fn = thumb_part(&T, f->name, (f->flags & IRF_EXTERN) ? THF_CCALL
							 : (f->flags & IRF_ISR) ? THF_ISR : THF_FUNC);
			if (f->flags & IRF_EXTERN) {
				if (f->csym)   /* docs/cabi.md §4.1 */
					error_at(f->sp, "#[link_name] names the symbol a host's dynamic loader "
						 "binds; a part's link binds C by the function's own name "
						 "(docs/toolchain.md)");
				fn->cfn = f;
				fn->c_bound = cabi_stack_bound(p, f);
			} else {
				fn->ir = f;
			}
			if (f->flags & IRF_ISR)
				for (uint32_t v = 0; v < ir->nvectors; v++)
					if (ir->vectors[v].fn == f)
						fn->vector = ir->vectors[v].number;
			fn->ram = (f->flags & IRF_RAM) != 0;
			if (fn->ram && lib) {
				error_at(f->sp, "build --lib: #[ram] fn %s is copied to SRAM by the image's "
					 "startup, and a library has none (docs/toolchain.md)", f->name);
				T.errors++;
			}
			part[i] = fn;
			T.fn_sym[i] = thumb_sym(&T, TS_FN, thumb_part_index(&T, fn));
			if (f->flags & IRF_TRAP)
				T.on_trap = T.fn_sym[i];
			if (f->flags & IRF_INIT)
				T.init_hook = T.fn_sym[i];
			if (f->flags & IRF_LAUNCH)
				T.launch_hook = T.fn_sym[i];
			if ((f->flags & IRF_CORE) && f->core < 4)
				T.core_sym[f->core] = T.fn_sym[i];
			if (f == mainf)
				T.main_fn = thumb_part_index(&T, fn);
		}
	if (lib) {   /* the exports, in the program's order (docs/export.md §2) */
		img->exports = arena_alloc(T.a, (ir->nfuncs + 1) * sizeof *img->exports);
		for (uint32_t i = 0; i < img->nfns; i++)
			if (img->fns[i].ir && (img->fns[i].ir->flags & IRF_EXPORT))
				img->exports[img->nexports++] = i;
	}
	if (mainf && (mainf->flags & IRF_RAM)) {
		error_at(mainf->sp, "#[ram] on fn main: the startup falls into main, which runs from "
			 "flash; mark the functions whose timing matters #[ram] instead");
		T.errors++;
	}
	/* a bound vector must be an external interrupt of the controller
	 * (docs/rv32.md §4); on an interrupt matrix each bound source gets a
	 * CPU line of its own, 1 and up in the order bound (§4.1) */
	R.matrix = !strcmp(rv->irqc, "c3");
	for (uint32_t v = 0; v < ir->nvectors; v++) {
		const struct ir_vector *iv = &ir->vectors[v];
		if (!iv->fn)
			continue;
		if (R.lp) {
			/* a loaded core's sources: the bits of its status register
			 * (LOADED_CORES, docs/manifest.md §25.1) */
			int ok = 0;
			for (uint32_t b = 0; b < m->view_core->load.nsources; b++)
				ok |= m->view_core->load.source[b] == iv->number;
			if (!ok) {
				error_at(iv->fn->sp, "#[isr(%s)]: core %s's interrupts are the sources of its status "
					 "register (LOADED_CORES), and %s is none of them", iv->name,
					 m->view_core->name, iv->name);
				T.errors++;
			}
		} else if (strcmp(rv->irqc, "xh3irq") && !R.matrix) {
			error_at(iv->fn->sp, "#[isr(%s)]: the %s's RISCV.irqc is \"%s\": the part has no interrupt "
				 "controller the RV32 backend serves (\"xh3irq\" or \"c3\")", iv->name, m->name,
				 rv->irqc);
			T.errors++;
		} else if (iv->number < 1) {
			error_at(iv->fn->sp, "#[isr(%s)]: %s is no interrupt the RV32 backend serves on %s (its "
				 "sources are VECTORS[1] and up, on an \"xh3irq\" controller; RISCV.irqc is \"%s\")",
				 iv->name, iv->name, m->name, rv->irqc);
			T.errors++;
		} else if (R.matrix && !rv->matrix) {
			error_at(iv->fn->sp, "#[isr(%s)]: the %s's RISCV.irqc is \"c3\", and it states no IRQ_MATRIX, "
				 "so the startup cannot route the source to a CPU line", iv->name, m->name);
			T.errors++;
		} else if (R.matrix) {
			uint32_t lines = rv->lines ? rv->lines : 31;
			int dup = 0;
			for (uint32_t k = 0; k < R.nlines; k++)
				dup |= R.line_src[k] == (uint32_t)iv->number - 1;
			if (dup)
				continue;
			if (R.nlines >= lines || R.nlines >= 31) {
				error_at(iv->fn->sp, "#[isr(%s)]: the program binds more interrupt sources than the %s "
					 "has CPU lines (RISCV.lines = %u), and each bound source takes a line of its own",
					 iv->name, m->name, lines);
				T.errors++;
				continue;
			}
			R.line_src[R.nlines] = (uint32_t)iv->number - 1;
			R.line_fn[R.nlines++] = iv->fn;
		}
	}
	vector_enables(&T);
	R.abi = arena_alloc(T.a, (ir->nfuncs + 1) * sizeof *R.abi);
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		abi_of(&T, ir->funcs[i], &R.abi[i]);
	arena tmp = {0};
	R.gp_live = R.gpbase;   /* the functions run after a startup or core entry set gp */
	for (uint32_t i = 0; i < ir->nfuncs && !T.errors; i++) {
		if (ir->funcs[i]->flags & IRF_EXTERN)
			gen_ccall(&T, ir->funcs[i], part[i]);
		else
			gen_func(&T, ir->funcs[i], part[i], &tmp);
		arena_reset(&tmp);
	}
	R.gp_live = 0;
	arena_free(&tmp);
	if (!T.errors && img->bss_start + img->bss_size > img->stack_top) {
		if (view)   /* a loaded core's (docs/rv32.md §16) */
			error_plain("core %s's statics (%u bytes) do not fit its %s between its image and its stack "
				    "top 0x%08x (docs/concept.md)", m->view_core->name, img->data_size + img->bss_size,
				    m->regions[m->view_core->code].name, img->stack_top);
		else
			error_plain("the statics (%u bytes) do not fit the SRAM below the stack top 0x%08x",
				    img->data_size + img->bss_size, img->stack_top);
		T.errors++;
	}
	if (!T.errors && T.guard)
		guard_parts(&T, mainf);
	if (!T.errors) {
		T.src_file = 0;
		T.src_pos = 0;
		T.cur = init;
		if (init)
			rv_emit_init(&T, init);
		rv_emit_runtime(&T);
	}
	img->rv_irq_frame = R.irq_frame;
	for (uint32_t i = 0; i < img->nfns; i++)
		if (img->fns[i].kind == THF_ISR)
			img->fns[i].exc_frame = R.irq_frame;
	if (!T.errors)
		rv_link(&T);
	img->syms = T.syms;
	img->traps = arena_alloc(T.a, (T.nsites + 1) * sizeof *img->traps);
	for (uint32_t i = 0; !T.errors && i < img->nfns; i++)
		for (uint32_t k = 0; k < img->fns[i].nmi; k++) {
			const struct thumb_mi *mi = &img->fns[i].mi[k];
			if (mi->kind != TK_BL || !mi->site)
				continue;
			img->traps[img->ntraps] = T.sites[mi->site - 1];
			img->traps[img->ntraps++].at = mi->addr;
		}
	if (!T.errors && !diag_error_count() && (init || img->nexports))
		T.errors += stack_analyse_thumb(img, init ? thumb_part_index(&T, init) : img->exports[0],
						p->strict_timing);
	if (T.errors || diag_error_count()) {
		thumb_free(img);
		return NULL;
	}
	uint64_t budget = p->mono_budget ? p->mono_budget : OPT_MONO_BUDGET;
	uint32_t shown = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		f->size = part[i]->size;
		if (ir->log && thumb_is_instance(f))
			fprintf(ir->log, "%s%s %u", shown++ ? ", " : "rv32: sizes (bytes): ", f->name, f->size);
	}
	if (ir->log && shown)
		fputc('\n', ir->log);
	if (ir->log) {
		fprintf(ir->log, "rv32: %s, %u registers, %s forms\n", rv->isa.text, R.e ? 16 : 32,
			R.compress ? "compressed" : "32-bit");
		if (R.masked_atomics)
			fprintf(ir->log, "rv32: atomics: %u read-modify-write%s with interrupts masked (RISCV.atomics "
				"is \"masked\": no A extension)\n", R.masked_atomics, R.masked_atomics == 1 ? "" : "s");
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			struct thumb_fn *fn = part[i];
			fprintf(ir->log, "rv32: %s: %u bytes at 0x%08x, frame %u (%u saved, %u locals, %u spilled)\n",
				fn->name, fn->size, fn->addr, fn->pushed + fn->locals, fn->pushed, fn->locals, fn->spill);
		}
	}
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (thumb_is_instance(f) && f->size > budget)
			warning_at(f->sp, "the instance '%s' has %u bytes, more than the monomorphisation budget "
				   "of %llu ([build] mono_budget in gyr.toml)", f->name, f->size,
				   (unsigned long long)budget);
	}
	return img;
}
