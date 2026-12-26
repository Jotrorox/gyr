/* The Thumb backend's driver (docs/thumb.md): the emission interface,
 * the calling convention, the statics, the frame of each function with
 * its prologue and epilogue, and thumb_build. Instruction selection is
 * thumb_sel.c, register allocation thumb_ra.c, the runtime thumb_rt.c,
 * layout and the writers thumb_out.c. */

#include "thumb_impl.h"
#include "cabi.h"
#include "diag.h"
#include "comptime.h"
#include "guard.h"
#include "opt.h"
#include "opt_speed.h"
#include "stack.h"
#include "rv32.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

int thumb_target(const struct manifest *m)
{
	/* a RISC-V part's image is the same record, built by rv32_build
	 * (docs/rv32.md §1) */
	return m && m->arch && (!strncmp(m->arch, "Arm", 3) || rv32_target(m));
}

uint32_t thumb_scalar_size(const struct type *t)
{
	if (!t || t->kind == TY_UNIT || t->kind == TY_NEVER || type_layout((struct type *)t) != 0)
		return 0;
	return t->size;
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

/* ---- emission ------------------------------------------------------------- */

struct thumb_mi *thumb_mi(struct thumb *T, int kind)
{
	struct thumb_fn *fn = T->cur;
	if (fn->nmi == fn->capmi) {
		uint32_t cap = fn->capmi ? 2 * fn->capmi : 64;
		if (cap > THUMB_MAX_MI) {
			error_plain("%s has more than THUMB_MAX_MI (%u) machine instructions", fn->name,
				    THUMB_MAX_MI);
			T->errors++;
			fn->nmi = 0;
			cap = fn->capmi;
		}
		if (cap != fn->capmi) {
			struct thumb_mi *n = arena_alloc(T->a, cap * sizeof *n);
			if (fn->nmi)
				memcpy(n, fn->mi, fn->nmi * sizeof *n);
			fn->mi = n;
			fn->capmi = cap;
		}
	}
	struct thumb_mi *m = &fn->mi[fn->nmi++];
	memset(m, 0, sizeof *m);
	m->kind = (uint8_t)kind;
	m->file = T->src_file;
	m->pos = T->src_pos;
	return m;
}

void thumb_op(struct thumb *T, int op, int rd, int rn, int rm, int32_t imm)
{
	if (T->v8m && op >= CM_STR_I && op <= CM_LDRH_I && imm >= 0 && imm <= 4095) {
		/* ARMv8-M Main: an offset beyond the 16-bit form's reach in the
		 * 32-bit one, [rn, #imm12] (docs/thumb.md §6.10) */
		static const uint8_t w[] = {[CM_STR_I - CM_STR_I] = CM_STR_W,
			[CM_LDR_I - CM_STR_I] = CM_LDR_W, [CM_STRB_I - CM_STR_I] = CM_STRB_W,
			[CM_LDRB_I - CM_STR_I] = CM_LDRB_W, [CM_STRH_I - CM_STR_I] = CM_STRH_W,
			[CM_LDRH_I - CM_STR_I] = CM_LDRH_W};
		uint32_t n = op <= CM_LDR_I ? 4 : op <= CM_LDRB_I ? 1 : 2;
		if ((uint32_t)imm > 31 * n || imm % (int32_t)n) {
			struct cm_insn i;
			memset(&i, 0, sizeof i);
			i.op = w[op - CM_STR_I];
			i.rd = (uint8_t)rd, i.rn = (uint8_t)rn;
			i.imm = imm;
			i.flags = CMF_P | CMF_U;
			thumb_t2(T, &i);
			return;
		}
	}
	struct thumb_mi *m = thumb_mi(T, TK_OP);
	m->op = (uint8_t)op;
	m->rd = (uint8_t)rd;
	m->rn = (uint8_t)rn;
	m->rm = (uint8_t)rm;
	m->imm = imm;
}

void thumb_list(struct thumb *T, int op, int rn, uint16_t list)
{
	struct thumb_mi *m = thumb_mi(T, TK_OP);
	m->op = (uint8_t)op;
	m->rn = (uint8_t)rn;
	m->list = list;
}

struct thumb_mi *thumb_t2(struct thumb *T, const struct cm_insn *i)
{
	struct thumb_mi *m = thumb_mi(T, TK_OP);
	m->op = i->op;
	m->rd = i->rd, m->rn = i->rn, m->rm = i->rm, m->ra = i->ra;
	m->imm = i->imm;
	m->sh = i->sh, m->shn = i->shn, m->width = i->width, m->flags = i->flags, m->fp = i->fp;
	m->cond = i->cond;
	m->list = i->list;
	if (i->op >= CM_VADD)
		T->uses_fp = 1;
	return m;
}

uint32_t thumb_label(struct thumb *T)
{
	return T->cur->nlabels++;
}

void thumb_place(struct thumb *T, uint32_t label)
{
	thumb_mi(T, TK_LABEL)->target = label;
}

void thumb_b(struct thumb *T, int cond, uint32_t label)
{
	struct thumb_mi *m = thumb_mi(T, TK_B);
	m->cond = (uint8_t)cond;
	m->target = label;
}

/* A call. Between flash (0x10000000) and SRAM (0x20000000) a BL does not
 * reach: the far call of docs/thumb.md §15 loads the callee's address into
 * ip through r0, which it keeps, and calls it with BLX. */
void thumb_bl(struct thumb *T, uint32_t sym)
{
	const struct thumb_sym *y = &T->syms[sym];
	if (y->kind == TS_FN && T->img->fns[y->idx].ram != T->cur->ram) {
		thumb_list(T, CM_PUSH, 0, (uint16_t)TBIT(R0));
		thumb_lit(T, R0, 1, sym);
		thumb_op(T, CM_MOV_HI, R12, R12, R0, 0);
		thumb_list(T, CM_POP, 0, (uint16_t)TBIT(R0));
		thumb_mi(T, TK_FARCALL)->target = sym;
		T->cur->far = 1;
		return;
	}
	thumb_mi(T, TK_BL)->target = sym;
}

static uint32_t lit_index(struct thumb *T, uint32_t value, uint32_t sym, int fix)
{
	struct thumb_fn *fn = T->cur;
	for (uint32_t i = 0; i < fn->nlits; i++)
		if (fn->lits[i].value == value && fn->lits[i].sym == sym && fn->lits[i].fix == fix)
			return i;
	if (fn->nlits == fn->caplits) {
		uint32_t cap = fn->caplits ? 2 * fn->caplits : 16;
		struct thumb_lit *n = arena_alloc(T->a, cap * sizeof *n);
		if (fn->nlits)
			memcpy(n, fn->lits, fn->nlits * sizeof *n);
		fn->lits = n;
		fn->caplits = cap;
	}
	if (fn->nlits >= THUMB_MAX_LITS) {
		error_plain("%s has more than THUMB_MAX_LITS (%u) literals", fn->name, THUMB_MAX_LITS);
		T->errors++;
		return 0;
	}
	fn->lits[fn->nlits] = (struct thumb_lit){value, sym, (uint8_t)fix};
	return fn->nlits++;
}

void thumb_lit(struct thumb *T, int rd, uint32_t value, uint32_t sym)
{
	struct thumb_mi *m = thumb_mi(T, TK_LIT);
	m->rd = (uint8_t)rd;
	m->target = lit_index(T, value, sym, 0);
}

/* Does v have a modified immediate (ThumbExpandImm's values)? */
int thumb_mod_imm(uint32_t v)
{
	uint32_t b = v & 0xFF;
	if (v < 256 || v == (b << 16 | b) || v == b * 0x01010101u)
		return 1;
	b = (v >> 8) & 0xFF;
	if (v == (b << 24 | b << 8))
		return 1;
	for (unsigned n = 8; n < 32; n++) {
		uint32_t un = v << n | v >> (32 - n);
		if (un >= 0x80 && un <= 0xFF)
			return 1;
	}
	return 0;
}

/* ARMv8-M Main's one-instruction constants (docs/thumb.md §6.10): MOV.W or
 * MVN.W of a modified immediate, or MOVW; none of them sets the flags.
 * 1 when v was made so. */
static int t2_imm(struct thumb *T, int rd, uint32_t v)
{
	struct cm_insn i;
	memset(&i, 0, sizeof i);
	i.rd = (uint8_t)rd;
	if (thumb_mod_imm(v)) {
		i.op = CM_MOV_W;
		i.imm = (int32_t)v;
	} else if (thumb_mod_imm(~v)) {
		i.op = CM_MVN_W;
		i.imm = (int32_t)~v;
	} else if (v <= 0xFFFF) {
		i.op = CM_MOVW;
		i.imm = (int32_t)v;
	} else {
		return 0;
	}
	thumb_t2(T, &i);
	return 1;
}

void thumb_imm(struct thumb *T, int rd, uint32_t v, int flags)
{
	if (T->v8m && (!flags || v > 255) && t2_imm(T, rd, v))
		return;
	if (!flags) {
		thumb_lit(T, rd, v, UINT32_MAX);
		return;
	}
	if (v <= 255) {
		thumb_op(T, CM_MOV_I, rd, rd, 0, (int32_t)v);
		return;
	}
	if (~v <= 255) {
		thumb_op(T, CM_MOV_I, rd, rd, 0, (int32_t)~v);
		thumb_op(T, CM_MVN, rd, rd, rd, 0);
		return;
	}
	int tz = __builtin_ctz(v);
	if ((v >> tz) <= 255) {
		thumb_op(T, CM_MOV_I, rd, rd, 0, (int32_t)(v >> tz));
		thumb_op(T, CM_LSL_I, rd, 0, rd, tz);
		return;
	}
	if (v <= 510) {
		thumb_op(T, CM_MOV_I, rd, rd, 0, 255);
		thumb_op(T, CM_ADD_I8, rd, rd, 0, (int32_t)(v - 255));
		return;
	}
	if (0u - v <= 255) {
		thumb_op(T, CM_MOV_I, rd, rd, 0, (int32_t)(0u - v));
		thumb_op(T, CM_RSB, rd, rd, rd, 0);
		return;
	}
	thumb_lit(T, rd, v, UINT32_MAX);
}

void thumb_loop_mark(struct thumb *T, uint32_t head, int64_t trips, int bound)
{
	struct thumb_mi *m = thumb_mi(T, TK_LOOP);
	m->target = head;
	m->trips = trips;
	m->bound = (uint8_t)bound;
}

/* ---- parts and symbols ------------------------------------------------------- */

struct thumb_fn *thumb_part(struct thumb *T, const char *name, int kind)
{
	struct thumb_image *img = T->img;
	assert(img->nfns < T->nparts_max);
	struct thumb_fn *fn = &img->fns[img->nfns++];
	memset(fn, 0, sizeof *fn);
	fn->name = name;
	fn->kind = (uint8_t)kind;
	fn->vector = -1;
	return fn;
}

/* The manifest's fn system_reset() (docs/thumb.md §7) is code only when
 * something calls it: the trap handler, the guards' handler, hal.cpu's
 * restart or a call in the program. Whether any of them can be in the
 * image, from the IR: a check or a trap (each a call of the trap
 * handler), the restart intrinsic, a reference to the function, or a
 * guard build. A function that may be called is a part in the program's
 * order; one that may not is none, and should the backend call it all
 * the same, thumb_reset_hook makes it one then, after the others. */
static int reset_maybe_called(const struct ir_program *ir, const struct ir_func *r, int guard)
{
	if (guard)
		return 1;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		const struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *in = &f->blocks[b].ins[k];
				if (in->op == IR_TRAP || (ir_op_flags(in->op) & IR_CHECK) ||
				    (in->op == IR_INTRINSIC && in->aux == IRI_RESTART) ||
				    ((in->op == IR_CALL || in->op == IR_FUTURE || in->op == IR_SPAWN ||
				      in->op == IR_FNADDR) && in->callee == r))
					return 1;
			}
	}
	return 0;
}

uint32_t thumb_reset_hook(struct thumb *T)
{
	if (T->reset_hook == UINT32_MAX && T->reset_ir) {
		struct thumb_fn *fn = thumb_part(T, T->reset_ir->name, THF_FUNC);
		fn->ir = T->reset_ir;
		T->reset_part = fn;
		T->reset_hook = T->fn_sym[T->reset_ir->mark] = thumb_sym(T, TS_FN, thumb_part_index(T, fn));
	}
	return T->reset_hook;
}

uint32_t thumb_part_index(struct thumb *T, const struct thumb_fn *fn)
{
	return (uint32_t)(fn - T->img->fns);
}

uint32_t thumb_sym(struct thumb *T, int kind, uint32_t idx)
{
	if (T->nsyms == T->capsyms) {
		uint32_t cap = T->capsyms ? 2 * T->capsyms : 64;
		struct thumb_sym *n = arena_alloc(T->a, cap * sizeof *n);
		if (T->nsyms)
			memcpy(n, T->syms, T->nsyms * sizeof *n);
		T->syms = n;
		T->capsyms = cap;
	}
	T->syms[T->nsyms] = (struct thumb_sym){(uint8_t)kind, idx};
	return T->nsyms++;
}

/* ---- the calling convention (docs/thumb.md §5) --------------------------------- */

static int dword_aligned(const struct type *t, int byval)
{
	if (!t || type_layout((struct type *)t) != 0)
		return 0;
	if (byval)
		return t->align >= 8;
	if (t->kind == TY_BITS)
		t = t->a;
	return (t->kind == TY_INT || t->kind == TY_UNITQ) && t->size == 8;
}

static void abi_of(const struct ir_func *f, struct thumb_abi *a)
{
	memset(a, 0, sizeof *a);
	uint32_t ncrn = 0, nsaa = 0;
	a->np = f->nparams > IR_MAX_ARGS + 1 ? IR_MAX_ARGS + 1 : f->nparams;
	uint32_t j = 0;
	if (f->sret && a->np) {
		struct type *rt = f->regs[0].ty && f->regs[0].ty->kind == TY_REF ? f->regs[0].ty->a : NULL;
		if (rt && type_layout(rt) == 0 && rt->size <= 4) {
			a->retagg = 1;
			a->retsize = rt->size;
			a->words[0] = 0;
			a->reg[0] = -1;
		} else {
			a->words[0] = 1;
			a->reg[0] = 0;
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
		uint32_t size = t && type_layout(t) == 0 ? t->size : 0;
		if (!byval)
			size = thumb_scalar_size(t);
		uint32_t words = (size + 3) / 4;
		a->words[j] = words;
		a->reg[j] = -1;
		if (!words)
			continue;
		int dw = dword_aligned(t, byval);
		if (dw && (ncrn & 1))
			ncrn++;
		if (ncrn + words <= 4) {
			a->reg[j] = (int8_t)ncrn;
			a->nreg[j] = (uint8_t)words;
			ncrn += words;
			continue;
		}
		if (!dw && ncrn < 4 && nsaa == 0 && (byval || words == 2)) {
			/* split between the last registers and the stack (AAPCS C.5) */
			a->reg[j] = (int8_t)ncrn;
			a->nreg[j] = (uint8_t)(4 - ncrn);
			a->off[j] = nsaa;
			nsaa += 4 * (words - (4 - ncrn));
			ncrn = 4;
			continue;
		}
		ncrn = 4;
		if (dw)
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

int thumb_calllike(struct thumb *T, const struct ir_func *f, const struct ir_insn *in)
{
	(void)T;
	switch (in->op) {
	case IR_CALL:
		return 1;
	case IR_MUL: {
		uint32_t n = opsize(f, in);
		if (n <= 4 || T->v8m)
			return 0;
		return !((in->a[1].kind == IRO_IMM && is_pow2(in->a[1].imm)) ||
			 (in->a[0].kind == IRO_IMM && is_pow2(in->a[0].imm)));
	}
	case IR_DIV: case IR_REM: {
		struct type *t = in->dst != IR_NONE ? f->regs[in->dst].ty : NULL;
		int sgn = t && t->kind == TY_INT && (t->flags & INT_SIGNED) && !(t->flags & INT_ENDIAN);
		return !(in->a[1].kind == IRO_IMM && !sgn && is_pow2(in->a[1].imm));
	}
	case IR_OVF_MUL: case IR_CHECK_MUL: {
		struct type *t = in->op == IR_CHECK_MUL ? in->ty : NULL;
		uint32_t n = t ? thumb_scalar_size(t) : 4;
		if (!t)
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG)
					n = thumb_scalar_size(f->regs[in->a[k].reg].ty);
		return n >= 4;
	}
	case IR_SHL: case IR_SHR:
		return in->a[1].kind != IRO_IMM && opsize(f, in) > 4;
	case IR_MEMCPY:
		return in->ty && type_layout(in->ty) == 0 && in->ty->size > 16;
	case IR_FILL: {
		struct type *at = in->ty;
		if (!at || at->kind != TY_ARRAY || type_layout(at->a) != 0)
			return 0;
		uint32_t es = align_up(at->a->size, at->a->align);
		return !(ir_is_scalar(at->a) && es * at->len <= 32 &&
			 (es == 1 || es == 2 || es == 4 || es == 8));
	}
	case IR_INTRINSIC:
		if (in->aux == IRI_RUN_CODE || in->aux == IRI_ROM_CALL)   /* a blx (docs/thumb.md §6.12, §6.14) */
			return 1;
		if (in->aux == IRI_SPIN)
			return in->n && in->a[0].kind != IRO_IMM;
		if (in->aux == IRI_UNIT) {
			int64_t s = ir_unit_scale(in->name);
			return opsize(f, in) > 4 && !T->v8m && !is_pow2(s);
		}
		return 0;
	default:
		return 0;
	}
}

/* ---- statics (docs/thumb.md §2) ----------------------------------------------------- */

static struct cval *cderef(struct cval *v)
{
	while (v && v->kind == CV_REF)
		v = v->u.ref;
	return v;
}

static void put_int(uint8_t *b, uint64_t v, uint32_t n, int be)
{
	for (uint32_t i = 0; i < n; i++)
		b[be ? n - 1 - i : i] = (uint8_t)(v >> (8 * i));
}

static int is_be(const struct type *t)
{
	if (t && t->kind == TY_BITS)
		t = t->a;
	return t && t->kind == TY_INT && (t->flags & INT_ENDIAN) && t->name && strstr(t->name, "be");
}

static uint32_t cap_prefix(const struct type *arr, uint32_t *pre)
{
	*pre = cap_len_size(arr->len);
	return align_up(*pre, arr->a->align);
}

/* A reference to target at b, ptr bytes wide: recorded in rs (0 when it
 * was), -2 without rs. */
static int lay_ref(const struct cval *target, uint32_t ptr, uint8_t *b, struct lay_relocs *rs)
{
	if (!rs || !target)
		return -2;
	if (rs->n == rs->cap) {
		uint32_t cap = rs->cap ? 2 * rs->cap : 8;
		struct lay_reloc *r = arena_alloc(rs->a, cap * sizeof *r);
		if (rs->n)
			memcpy(r, rs->r, rs->n * sizeof *r);
		rs->r = r;
		rs->cap = cap;
	}
	rs->r[rs->n].off = (uint32_t)(b - rs->base);
	rs->r[rs->n].ptr = (uint8_t)ptr;
	rs->r[rs->n].target = target;
	rs->n++;
	return 0;
}

/* Writes v (of type t) in t's layout at b: 0, -1 for a value it cannot
 * lay out, -2 for one that holds a reference (with rs, a reference is
 * recorded there instead). */
static int lay_in(struct cval *v, struct type *t, uint8_t *b, struct lay_relocs *rs)
{
	struct type *ft[256];
	uint32_t offs[256];
	v = cderef(v);
	if (!v || type_layout(t) != 0)
		return -1;
	switch (t->kind) {
	case TY_BOOL:
		b[0] = v->u.i != 0;
		return 0;
	case TY_INT: case TY_UNITQ: case TY_BITS:
		if (v->kind != CV_INT && v->kind != CV_QTY && v->kind != CV_BOOL)
			return -1;
		put_int(b, (uint64_t)v->u.i, t->size, is_be(t));
		return 0;
	case TY_FLOAT:
		if (v->kind != CV_FLOAT)
			return -1;
		put_int(b, (uint64_t)v->u.i, t->size, 0);
		return 0;
	case TY_ARRAY: {
		uint32_t es = align_up(t->a->size, t->a->align), off = 0;
		if (v->kind != CV_ARRAY)
			return -1;
		if (t->sub == ARR_CAP) {
			uint32_t pre;
			off = cap_prefix(t, &pre);
			put_int(b, v->u.agg.n, pre, 0);
		}
		for (uint32_t i = 0; i < v->u.agg.n; i++) {
			int rc = lay_in(&v->u.agg.e[i], t->a, b + off + i * es, rs);
			if (rc)
				return rc;
		}
		return 0;
	}
	case TY_TUPLE: case TY_STRUCT: {
		uint32_t n = type_fields(t, ft, offs, 256);
		if ((v->kind != CV_TUPLE && v->kind != CV_STRUCT) || n != v->u.agg.n)
			return -1;
		for (uint32_t i = 0; i < n; i++) {
			int rc = offs[i] == UINT32_MAX ? -1 : lay_in(&v->u.agg.e[i], ft[i], b + offs[i], rs);
			if (rc)
				return rc;
		}
		return 0;
	}
	case TY_ENUM: {
		int64_t tag;
		uint32_t ts, po;
		if (v->kind != CV_ENUM)
			return -1;
		uint32_t n = type_variant(t, v->tag, &tag, &ts, &po, ft, offs, 256);
		put_int(b, (uint64_t)tag, ts, 0);
		for (uint32_t i = 0; i < n && i < v->u.agg.n; i++) {
			int rc = lay_in(&v->u.agg.e[i], ft[i], b + po + offs[i], rs);
			if (rc)
				return rc;
		}
		return 0;
	}
	case TY_OPTION: case TY_RESULT: {
		if (t->a->kind == TY_REF) {   /* never null: 0 is None */
			if (!v->tag)
				return 0;
			if (t->a->b || !v->u.agg.n)
				return -2;
			return lay_in(&v->u.agg.e[0], t->a, b, rs);
		}
		b[0] = (uint8_t)v->tag;
		if (!v->u.agg.n)
			return 0;
		struct type *pt = t->kind == TY_OPTION || v->tag == 0 ? t->a : t->b;
		return lay_in(&v->u.agg.e[0], pt, b + align_up(1, t->align), rs);
	}
	case TY_OPAQUE:
		if (t->n)
			return lay_in(v, t->list[0], b, rs);
		return -2;
	case TY_REF: {
		if (t->b)
			return -2;   /* a pool's link: no address */
		struct type *tg = t->a;
		int fat = tg->kind == TY_ARRAY && tg->sub != ARR_FIXED && tg->sub != ARR_CAP;
		uint32_t ptr = fat ? t->size / 2 : t->size;
		if (fat) {   /* a slice: { data, len } */
			if (v->kind != CV_ARRAY)
				return -1;
			put_int(b + ptr, v->u.agg.n, ptr, 0);
		}
		return lay_ref(v, ptr, b, rs);
	}
	case TY_UNIT:
		return 0;
	default:
		return -1;
	}
}

static int lay(struct cval *v, struct type *t, uint8_t *b)
{
	return lay_in(v, t, b, NULL);
}

int thumb_lay(struct cval *v, struct type *t, uint8_t *b)
{
	return lay(v, t, b);
}

int thumb_lay_relocs(struct cval *v, struct type *t, uint8_t *b, struct lay_relocs *rs)
{
	return lay_in(v, t, b, rs);
}

static int all_zero(const uint8_t *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		if (b[i])
			return 0;
	return 1;
}

/* The addresses the references in the statics' initial bytes refer to
 * (ir_ref), written once every static has its address: a flash static's
 * in its bytes, a RAM static's in the .data image the startup copies. 0,
 * or -1 after reporting. */
int thumb_patch_refs(struct thumb *T)
{
	struct thumb_image *img = T->img;
	for (uint32_t i = 0; i < img->nstatics; i++) {
		struct thumb_static *ts = &img->statics[i];
		for (uint32_t k = 0; k < ts->nrelocs && ts->init; k++) {
			const struct lay_reloc *r = &ts->relocs[k];
			struct ir_static *tgt = ir_ref_static(ts->ir, r->target);
			uint32_t j = tgt && tgt->id < T->nids ? T->static_of_id[tgt->id] : UINT32_MAX;
			if (j == UINT32_MAX || img->lib) {
				error_at(ts->ir->sp, img->lib
					 ? "the initial value of static %s holds a reference, which a library "
					   "built by the %s backend cannot hold (its linker would relocate it)"
					 : "the initial value of static %s refers to a value the %s backend did "
					   "not place", ts->name, T->backend);
				T->errors++;
				return -1;
			}
			put_int(ts->init + r->off, img->statics[j].addr, r->ptr, 0);
		}
	}
	return 0;
}

/* RAM statics get their addresses here (.data, then .bss, each static
 * word-aligned); flash statics get theirs in thumb_link, after the code. */
void thumb_layout_statics(struct thumb *T)
{
	struct ir_program *ir = T->ir;
	struct thumb_image *img = T->img;
	img->statics = arena_alloc(T->a, (ir->nstatics + 1) * sizeof *img->statics);
	T->static_sym = arena_alloc(T->a, (ir->nstatics + 1) * sizeof *T->static_sym);
	T->nids = ir->nstatic_ids;
	T->static_of_id = arena_alloc(T->a, (T->nids + 1) * sizeof *T->static_of_id);
	for (uint32_t i = 0; i <= T->nids; i++)
		T->static_of_id[i] = UINT32_MAX;
	/* which programs use each static (docs/cores.md §8), by its id */
	uint8_t *uses = arena_alloc(T->a, T->nids + 1);
	memset(uses, 0, T->nids + 1);
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		for (uint32_t b = 0; b < ir->funcs[i]->nblocks; b++)
			for (uint32_t k = 0; k < ir->funcs[i]->blocks[b].n; k++) {
				const struct ir_insn *in = &ir->funcs[i]->blocks[b].ins[k];
				if (in->glob && in->glob->id < T->nids && ir->funcs[i]->core < 8)
					uses[in->glob->id] |= (ir->funcs[i]->flags & IRF_SHARED) ? 0xFF
						: (uint8_t)(1u << ir->funcs[i]->core);   /* docs/cores.md §2 */
			}
	for (uint32_t i = 0; i < ir->nstatics; i++) {
		struct ir_static *s = ir->statics[i];
		if (s->space == IRS_EEPROM || s->space == IRS_MAPPED) {
			error_at(s->sp, "a static in %s memory is not supported by the %s backend",
				 ir_space_name(s->space), T->backend);
			T->errors++;
			continue;
		}
		if (type_layout(s->ty) != 0 || s->ty->varsize) {
			error_at(s->sp, "static %s has no fixed layout, which the %s backend needs", s->name, T->backend);
			T->errors++;
			continue;
		}
		struct thumb_static *ts = &img->statics[img->nstatics];
		memset(ts, 0, sizeof *ts);
		ts->ir = s;
		ts->name = s->name;
		ts->cores = uses[s->id];
		ts->space = s->space == IRS_FLASH ? IRS_FLASH : IRS_RAM;
		ts->size = s->ty->size;
		if (s->blob) {   /* a loaded core's image (docs/cores.md §11) */
			ts->size = s->blob_len;
			ts->init = arena_alloc(T->a, ts->size + 1);
			memcpy(ts->init, s->blob, s->blob_len);
		} else if (s->init) {
			ts->init = arena_alloc(T->a, ts->size + 1);
			memset(ts->init, 0, ts->size + 1);
			struct lay_relocs rs = {T->a, ts->init, NULL, 0, 0};
			int rc = thumb_lay_relocs(s->init, s->ty, ts->init, &rs);
			ts->relocs = rs.r;
			ts->nrelocs = rs.n;
			if (rc) {
				error_at(s->sp, rc == -2 ? "the initial value of static %s holds a reference, "
					 "which is not supported by the %s backend"
					 : "the initial value of static %s cannot be laid out by the %s backend",
					 s->name, T->backend);
				T->errors++;
			}
			if (ts->space == IRS_RAM && !ts->nrelocs && all_zero(ts->init, ts->size))
				ts->init = NULL;
		}
		if (s->addr && ts->space == IRS_RAM) {
			/* a kept static at the address power_place gave it
			 * (docs/power.md §4): this image's to initialise, or another's */
			ts->addr = s->addr;
			ts->kept = s->ext ? 2 : 1;
			if (!T->rvx) {
				error_at(s->sp, "static %s is placed in a region a reset-on-wake sleep keeps, which "
					 "the %s backend does not initialise (docs/concept.md)", s->name, T->backend);
				T->errors++;
			}
		}
		if (s->id < T->nids)
			T->static_of_id[s->id] = img->nstatics;
		T->static_sym[img->nstatics] = thumb_sym(T, TS_STATIC, img->nstatics);
		img->nstatics++;
	}
	/* the kept statics this image initialises: one block (power_place lays
	 * them out from the top of their region down, without gaps) */
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct thumb_static *ts = &img->statics[i];
		if (ts->kept != 1)
			continue;
		uint32_t end = img->kept_size ? img->kept_start + img->kept_size : 0;
		uint32_t lo = img->kept_size && img->kept_start < ts->addr ? img->kept_start : ts->addr;
		uint32_t hi = end > ts->addr + ts->size ? end : align_up(ts->addr + ts->size, 4);
		img->kept_start = lo;
		img->kept_size = hi - lo;
	}
	uint32_t addr = T->statics_base ? T->statics_base : T->m->sram.start;
	img->data_start = addr;
	for (int pass = 0; pass < 2; pass++) {
		for (uint32_t i = 0; i < img->nstatics; i++) {
			struct thumb_static *ts = &img->statics[i];
			if (ts->space != IRS_RAM || ts->kept || (pass == 0) != (ts->init != NULL))
				continue;
			/* the data stacks' region on the guards' granule (docs/security.md §3) */
			addr = align_up(addr, T->guard && ts->ir == T->ir->ds_region ? T->guard : 4);
			ts->addr = addr;
			addr += ts->size;
		}
		/* the linked C objects' .data at the end of .data, their .bss at the
		 * end of .bss: the startup's copy and clear take them along
		 * (docs/thumb.md §17) */
		int r = pass == 0 ? LINK_DATA : LINK_BSS;
		if (img->clink && link_size(img->clink, r)) {
			uint32_t al = link_align(img->clink, r);
			addr = align_up(addr, al > 4 ? al : 4);
			img->c_base[r] = addr;
			img->c_size[r] = link_size(img->clink, r);
			addr += img->c_size[r];
		}
		addr = align_up(addr, 4);
		if (pass == 0) {
			img->data_size = addr - img->data_start;
			img->bss_start = addr;
		}
	}
	img->bss_size = addr - img->bss_start;
}

void thumb_params_used(struct thumb *T)
{
	struct ir_program *ir = T->ir;
	T->pused = arena_alloc(T->a, (ir->nfuncs + 1) * sizeof *T->pused);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		uint8_t *u = arena_alloc(T->a, f->nparams + 1);
		memset(u, 0, f->nparams + 1);
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *x = &f->blocks[b].ins[k];
				for (uint32_t o = 0; o < x->n; o++)
					if (x->a[o].kind == IRO_REG && x->a[o].reg < f->nparams)
						u[x->a[o].reg] = 1;
				if (x->sret != IR_NONE && x->sret < f->nparams)
					u[x->sret] = 1;
			}
		if (!(f->flags & IRF_LOWERED) || (f->flags & IRF_EXTERN))
			memset(u, 1, f->nparams);   /* C reads what its declaration passes */
		T->pused[i] = u;
	}
}

/* ---- IR loops and their trip counts (docs/avr.md §8, docs/thumb.md §8) ------------- */

static int is_cmp_op(int op)
{
	return op == IR_EQ || op == IR_NE || op == IR_LT || op == IR_LE || op == IR_GT || op == IR_GE;
}

static int64_t trip_count(const struct ir_func *f, uint32_t h, uint32_t l)
{
	const struct ir_block *hb = &f->blocks[h];
	const struct ir_insn *t = &hb->ins[hb->n - 1];
	if (t->op != IR_CBR || t->a[0].kind != IRO_REG || t->nsucc != 2)
		return -1;
	const struct ir_insn *c = NULL;
	for (uint32_t i = 0; i + 1 < hb->n; i++)
		if (hb->ins[i].dst == t->a[0].reg)
			c = &hb->ins[i];
	if (!c || !is_cmp_op(c->op) || c->a[0].kind != IRO_REG || c->a[1].kind != IRO_IMM)
		return -1;
	uint32_t iv = c->a[0].reg;
	struct type *it = f->regs[iv].ty;
	if (!it || it->kind != TY_INT || thumb_scalar_size(it) > 4)
		return -1;
	int in_true = t->succ[0] >= h && t->succ[0] <= l;
	int in_false = t->succ[1] >= h && t->succ[1] <= l;
	if (in_true == in_false)
		return -1;
	int64_t start = 0, step = 0;
	int starts = 0, steps = 0, before = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *x = &f->blocks[b].ins[i];
			if (x->dst != iv)
				continue;
			int inside = b >= h && b <= l;
			if (inside && x->op == IR_COPY && x->a[0].kind == IRO_REG && i > 0) {
				const struct ir_insn *y = &f->blocks[b].ins[i - 1];
				if (y->dst == x->a[0].reg)
					x = y;
			}
			if (!inside && x->op == IR_COPY && x->a[0].kind == IRO_IMM) {
				start = x->a[0].imm;
				starts++;
			} else if ((b == h || b == l) && (x->op == IR_ADD || x->op == IR_SUB) &&
				   x->a[0].kind == IRO_REG && x->a[0].reg == iv && x->a[1].kind == IRO_IMM &&
				   x->a[1].imm) {
				step = x->op == IR_ADD ? x->a[1].imm : -x->a[1].imm;
				steps++;
				before = b == h && x < c;
			} else {
				return -1;
			}
		}
	if (starts != 1 || steps != 1)
		return -1;
	if (before)
		start += step;
	int64_t k = c->a[1].imm;
	int op = c->op;
	if (!in_true)
		op = op == IR_LT ? IR_GE : op == IR_GE ? IR_LT : op == IR_LE ? IR_GT
		   : op == IR_GT ? IR_LE : op == IR_EQ ? IR_NE : IR_EQ;
	if (!thumb_is_signed(it)) {
		uint32_t s = thumb_scalar_size(it);
		uint64_t m = s >= 8 ? ~0ull : (1ull << (8 * s)) - 1;
		start = (int64_t)((uint64_t)start & m);
		k = (int64_t)((uint64_t)k & m);
	}
	int64_t d = k - start;
	switch (op) {
	case IR_LT: return step > 0 ? (d <= 0 ? 0 : (d + step - 1) / step) : -1;
	case IR_LE: return step > 0 ? (d < 0 ? 0 : d / step + 1) : -1;
	case IR_GT: return step < 0 ? (d >= 0 ? 0 : (-d + -step - 1) / -step) : -1;
	case IR_GE: return step < 0 ? (d > 0 ? 0 : -d / -step + 1) : -1;
	case IR_NE: return d % step == 0 && d / step >= 0 ? d / step : -1;
	default: return -1;
	}
}

void thumb_ir_loops(struct thumb *T, struct ir_func *f, struct thumb_fn *fn)
{
	uint32_t n = 0;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t s = 0; s < t->nsucc; s++)
			n += t->succ[s] <= b;
	}
	if (!n)
		return;
	fn->loops = arena_alloc(T->a, n * sizeof *fn->loops);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t s = 0; s < t->nsucc; s++) {
			if (t->succ[s] > b)
				continue;
			struct thumb_loop *l = &fn->loops[fn->nloops++];
			l->start = t->succ[s];   /* block numbers until thumb_link */
			l->end = b;
			l->ir_head = t->succ[s];
			l->trips = trip_count(f, t->succ[s], b);
			l->bound = 0;
		}
	}
}

/* ---- frames: prologue and epilogue (docs/thumb.md §5) -------------------------------- */

static void sp_move(struct thumb *T, uint32_t bytes, int down, int temp)
{
	if (!bytes)
		return;
	if (bytes <= 4 * 508) {
		while (bytes) {
			uint32_t k = bytes > 508 ? 508 : bytes;
			thumb_op(T, down ? CM_SUB_SP : CM_ADD_SP, 0, RSP, 0, (int32_t)k);
			bytes -= k;
		}
		return;
	}
	thumb_lit(T, temp, down ? 0u - bytes : bytes, UINT32_MAX);
	thumb_op(T, CM_ADD_HI, RSP, RSP, temp, 0);
}

/* ---- known register contents (docs/thumb.md §6.9) ------------------------------- */

/* What a low register is known to hold at a point of the body: nothing, a
 * number, or the word of a literal (a static's address). Keep two full
 * words so known_flow's memcmp never observes padding between members. */
struct known {
	uint32_t kind;            /* 0 nothing, 1 the number v, 2 literal v of the part */
	uint32_t v;
};

/* Does the instruction write its rd (the ones that only read, compare,
 * store or branch do not)? */
static int writes_rd(int op)
{
	switch (op) {
	case CM_STR_R: case CM_STRH_R: case CM_STRB_R: case CM_STR_I: case CM_STRB_I: case CM_STRH_I:
	case CM_STR_SP: case CM_CMP_I: case CM_CMP_R: case CM_CMN: case CM_TST: case CM_CMP_HI:
	case CM_PUSH: case CM_BX: case CM_B: case CM_BCOND: case CM_BKPT: case CM_NOP: case CM_WFI:
	case CM_WFE: case CM_SEV: case CM_YIELD: case CM_HINT: case CM_CPS: case CM_MSR:
	case CM_DSB: case CM_DMB: case CM_ISB: case CM_SVC: case CM_UDF: case CM_STM:
		return 0;
	default:
		return 1;
	}
}

/* The number a constant's instructions leave in m's rd, given what is
 * known before it: 1 and *v, or 0. */
static int const_after(const struct thumb_mi *m, const struct known *kn, uint32_t *v)
{
	if (m->kind != TK_OP || m->rd >= 8)
		return 0;
	switch (m->op) {
	case CM_MOV_I: *v = (uint32_t)m->imm; return 1;
	case CM_LSL_I:
		if (m->rm < 8 && kn[m->rm].kind == 1 && m->imm > 0 && m->imm < 32) {
			*v = kn[m->rm].v << m->imm;
			return 1;
		}
		return 0;
	case CM_MVN:
		if (m->rm < 8 && kn[m->rm].kind == 1) { *v = ~kn[m->rm].v; return 1; }
		return 0;
	case CM_RSB:
		if (m->rn < 8 && kn[m->rn].kind == 1) { *v = 0u - kn[m->rn].v; return 1; }
		return 0;
	case CM_ADD_I8:
		if (kn[m->rd].kind == 1) { *v = kn[m->rd].v + (uint32_t)m->imm; return 1; }
		return 0;
	default:
		return 0;
	}
}

/* Is the instruction after a deleted one a reader of the flags, which a
 * deleted movs or lsls would have set? */
static int reads_flags(const struct thumb_mi *m)
{
	if (!m)
		return 0;
	if (m->kind == TK_B)
		return m->cond != C_AL;
	return m->kind == TK_OP && (m->op == CM_ADC || m->op == CM_SBC || m->op == CM_BCOND || m->op == CM_IT ||
				    m->op == CM_ADC_W || m->op == CM_SBC_W || m->op == CM_BCOND_W);
}

/* What literal l of fn loads: a number known before layout (kind 1), or
 * the literal itself (kind 2). On ARMv8-M Main the address of a static in
 * RAM is a number too: the statics are placed before selection. */
static struct known lit_known(const struct thumb *T, const struct thumb_fn *fn, uint32_t l)
{
	const struct thumb_lit *L = &fn->lits[l];
	if (L->fix)
		return (struct known){2, l};
	if (L->sym == UINT32_MAX)
		return (struct known){1, L->value};
	const struct thumb_sym *y = &T->syms[L->sym];
	if (T->v8m && y->kind == TS_STATIC && T->img->statics[y->idx].space == IRS_RAM &&
	    !T->img->lib)   /* a library's statics move (docs/thumb.md §18) */
		return (struct known){1, T->img->statics[y->idx].addr + L->value};
	return (struct known){2, l};
}

/* Does an ARMv8-M Main instruction leave its rd as it was (a store, a
 * compare, a transfer to the FPU)? */
static int t2_keeps_rd(int op)
{
	return op == CM_STR_W || op == CM_STRB_W || op == CM_STRH_W || op == CM_STRD || op == CM_STREX ||
	       op == CM_STL || op == CM_STLEX || op == CM_CMP_W || op == CM_CMN_W || op == CM_TST_W ||
	       op == CM_TEQ_W || op == CM_VMOV_SR || op == CM_VMSR || op == CM_IT || op == CM_CBZ ||
	       op == CM_CBNZ;
}

/* Does an ARMv8-M Main instruction write its ra (RdHi, Rt2, STREX's status)? */
static int writes_ra(int op)
{
	return op == CM_UMULL || op == CM_SMULL || op == CM_UMLAL || op == CM_SMLAL || op == CM_LDRD ||
	       op == CM_STREX || op == CM_STLEX;
}

/* m's effect on what the registers hold; targeted[l]: label l is a
 * branch's target (another label is only fallen into). */
static void known_update(const struct thumb *T, struct known *kn, const struct thumb_fn *fn, const struct thumb_mi *m,
			 const uint8_t *targeted)
{
	switch (m->kind) {
	case TK_LABEL:
		if (targeted[m->target])
			memset(kn, 0, 8 * sizeof *kn);
		return;
	case TK_EPI: case TK_POOL: case TK_WORD:
		memset(kn, 0, 8 * sizeof *kn);
		return;
	case TK_BL: case TK_FARCALL:
		memset(kn, 0, 4 * sizeof *kn);   /* r0..r3; r4..r7 are callee-saved */
		return;
	case TK_LIT:
		if (m->rd < 8)
			kn[m->rd] = lit_known(T, fn, m->target);
		return;
	case TK_OP: {
		uint32_t v;
		int c = const_after(m, kn, &v);
		if (m->op == CM_POP || m->op == CM_LDM) {
			for (int r = 0; r < 8; r++)
				if (m->list & (1u << r))
					kn[r] = (struct known){0, 0};
			if (m->op == CM_LDM && m->rn < 8)
				kn[m->rn] = (struct known){0, 0};
			return;
		}
		if (m->op == CM_STM && m->rn < 8) {
			kn[m->rn] = (struct known){0, 0};
			return;
		}
		if (m->op == CM_BLX) {
			memset(kn, 0, 4 * sizeof *kn);
			return;
		}
		if (m->op == CM_LDM_W || m->op == CM_STM_W) {
			for (int r = 0; r < 8; r++)
				if (m->op == CM_LDM_W && (m->list & (1u << r)))
					kn[r] = (struct known){0, 0};
			if (m->rn < 8)
				kn[m->rn] = (struct known){0, 0};
			return;
		}
		if (m->op >= CM_CBZ) {
			/* ARMv8-M Main's: rd and ra (RdHi, Rt2, STREX's status) may be
			 * written; MOVW and MOV.W #imm leave a known number */
			if (m->rd < 8 && !t2_keeps_rd(m->op))
				kn[m->rd] = (m->op == CM_MOVW || (m->op == CM_MOV_W && !(m->flags & CMF_REG)))
					? (struct known){1, (uint32_t)m->imm} : (struct known){0, 0};
			if (m->ra < 8 && writes_ra(m->op))
				kn[m->ra] = (struct known){0, 0};
			return;
		}
		if (writes_rd(m->op) && m->rd < 8)
			kn[m->rd] = c ? (struct known){1, v} : (struct known){0, 0};
		return;
	}
	default:
		return;
	}
}

/* How many instructions from body[i] on load what their register already
 * holds (a literal's word, or a constant of one or two instructions),
 * with no reader of the flags after them: 0 when none. */
static uint32_t redundant(const struct thumb *T, const struct known *kn, const struct thumb_fn *fn,
			  const struct thumb_mi *body, uint32_t i, uint32_t n)
{
	const struct thumb_mi *m = &body[i];
	if (m->kind == TK_LIT && m->rd < 8 && !m->fix) {
		struct known want = lit_known(T, fn, m->target);
		return kn[m->rd].kind && kn[m->rd].kind == want.kind && kn[m->rd].v == want.v;
	}
	if (m->kind == TK_OP && (m->op == CM_MOVW || (m->op == CM_MOV_W && !(m->flags & CMF_REG))) &&
	    m->rd < 8 && kn[m->rd].kind == 1 && kn[m->rd].v == (uint32_t)m->imm)
		return !(m->flags & CMF_S) || !reads_flags(i + 1 < n ? &body[i + 1] : NULL);
	if (m->kind != TK_OP || m->op != CM_MOV_I || m->rd >= 8 || kn[m->rd].kind != 1)
		return 0;
	struct known after[8];
	memcpy(after, kn, sizeof after);
	uint32_t v;
	const_after(m, after, &v);
	after[m->rd] = (struct known){1, v};
	uint32_t k = 1;
	if (i + 1 < n && body[i + 1].kind == TK_OP && body[i + 1].rd == m->rd &&
	    (body[i + 1].op == CM_LSL_I || body[i + 1].op == CM_MVN || body[i + 1].op == CM_RSB ||
	     body[i + 1].op == CM_ADD_I8) &&
	    const_after(&body[i + 1], after, &v))
		k = 2;
	if (v != kn[m->rd].v || reads_flags(i + k < n ? &body[i + k] : NULL))
		return 0;
	return k;
}

/* ---- what the registers hold at a label (ARMv8-M Main) ---- */

static void known_meet(struct known *a, uint8_t *top, const struct known *b)
{
	if (*top) {
		memcpy(a, b, 8 * sizeof *a);
		*top = 0;
		return;
	}
	for (int r = 0; r < 8; r++)
		if (a[r].kind != b[r].kind || a[r].v != b[r].v)
			a[r] = (struct known){0, 0};
}

static int mi_barrier(const struct thumb_mi *m)
{
	return (m->kind == TK_B && m->cond == C_AL) || m->kind == TK_EPI ||
	       (m->kind == TK_OP && (m->op == CM_BX ||
				     ((m->op == CM_POP || m->op == CM_LDM_W) && (m->list & 0x8000))));
}

/* The registers' known values at each label a branch targets, as the
 * meet of the fall-through and every branch to it, iterated to a fixed
 * point from "anything" (docs/thumb.md §6.10). in[l] (8 each); top[l]: no
 * way to it. 0 when it does not settle in KNOWN_MAX_ROUNDS rounds. */
#define KNOWN_MAX_ROUNDS 32
static int known_flow(const struct thumb *T, const struct thumb_fn *fn, const struct thumb_mi *body,
		      uint32_t n, const uint8_t *targeted, struct known *in, uint8_t *top, arena *a)
{
	uint32_t nl = fn->nlabels;
	struct known *nw = arena_alloc(a, (nl + 1) * 8 * sizeof *nw);
	uint8_t *ntop = arena_alloc(a, nl + 1);
	memset(top, 1, nl + 1);
	for (int round = 0; round < KNOWN_MAX_ROUNDS; round++) {
		memset(ntop, 1, nl + 1);
		memset(nw, 0, (nl + 1) * 8 * sizeof *nw);
		struct known kn[8];
		memset(kn, 0, sizeof kn);
		int dead = 0;
		unsigned it_left = 0;
		for (uint32_t i = 0; i < n; i++) {
			const struct thumb_mi *m = &body[i];
			if (m->kind == TK_LABEL && m->target < nl && targeted[m->target]) {
				uint32_t l = m->target;
				int ft = !dead && !(i && mi_barrier(&body[i - 1]));
				if (ft)
					known_meet(&nw[8 * l], &ntop[l], kn);
				if (!ft && top[l]) {
					dead = 1;
				} else {
					uint8_t t = !ft;
					if (!top[l])
						known_meet(kn, &t, &in[8 * l]);
					dead = 0;
				}
				continue;
			}
			if (dead)
				continue;
			if (m->kind == TK_B && m->target != UINT32_MAX && m->target < nl)
				known_meet(&nw[8 * m->target], &ntop[m->target], kn);
			known_update(T, kn, fn, m, targeted);
			if (m->kind == TK_OP && m->op == CM_IT) {
				unsigned mk = (unsigned)m->imm;
				it_left = mk & 1 ? 4 : mk & 2 ? 3 : mk & 4 ? 2 : 1;
			} else if (it_left && m->kind == TK_OP) {
				it_left--;
				memset(kn, 0, sizeof kn);
			}
			if (mi_barrier(m))
				dead = 1;
		}
		if (!memcmp(ntop, top, nl + 1) && !memcmp(nw, in, (nl + 1) * 8 * sizeof *nw))
			return 1;
		memcpy(top, ntop, nl + 1);
		memcpy(in, nw, (nl + 1) * 8 * sizeof *nw);
	}
	return 0;
}

/* Are the flags dead from body[j] on: set again before any reader? An IR
 * block's code reads no flags it did not set (labels below nb are the IR
 * blocks), so they are dead where one starts; any other label, and the
 * target of a branch to one, may read them. */
static int flags_dead(const struct thumb_mi *body, uint32_t j, uint32_t n, uint32_t nb)
{
	for (; j < n; j++) {
		const struct thumb_mi *m = &body[j];
		switch (m->kind) {
		case TK_LABEL:
			return m->target < nb;
		case TK_B:
			if (m->target == UINT32_MAX || m->target >= nb ||
			    (m->cond != C_AL && !(m->flags & TB_CB)))
				return 0;
			if (m->cond == C_AL)
				return 1;
			break;   /* CBZ, CBNZ: on to the fall-through */
		case TK_BL: case TK_FARCALL: case TK_EPI:
			return 1;
		case TK_OP: {
			if (reads_flags(m))
				return 0;
			struct cm_insn in;
			memset(&in, 0, sizeof in);
			in.op = m->op;
			if (cm_sets_flags_outside_it(&in) || m->op == CM_CMP_I || m->op == CM_CMP_R ||
			    m->op == CM_CMP_HI || m->op == CM_CMN || m->op == CM_TST || m->op == CM_CMP_W ||
			    m->op == CM_CMN_W || m->op == CM_TST_W || m->op == CM_TEQ_W)
				return 1;
			if (m->op == CM_IT || m->op == CM_VMRS || m->op == CM_MRS || m->op == CM_MSR)
				return 0;
			break;
		}
		default:
			break;
		}
	}
	return 1;
}

/* On ARMv8-M Main, a literal load of a number a few above or below what a
 * register holds (the next static's address, most often) becomes an add
 * or subtract of the difference, as short and a cycle faster; when every
 * load of the literal goes so, its word leaves the pool (docs/thumb.md
 * §6.10). adds rd, #d (the same register, |d| < 256) or adds rd, rk, #d
 * (|d| < 8); they set the flags, so not before a reader of them. */
static void near_value(const struct thumb *T, const struct known *kn, const struct thumb_fn *fn,
		       struct thumb_mi *body, uint32_t i, uint32_t n, uint32_t nb)
{
	struct thumb_mi *m = &body[i];
	if (m->kind != TK_LIT || m->rd >= 8 || m->fix || !flags_dead(body, i + 1, n, nb))
		return;
	struct known want = lit_known(T, fn, m->target);
	if (want.kind != 1)
		return;
	int rk = -1;
	int64_t d = 0;
	if (kn[m->rd].kind == 1) {
		d = (int64_t)want.v - (int64_t)kn[m->rd].v;
		if (d && d >= -255 && d <= 255)
			rk = m->rd;
	}
	for (int r = 0; r < 8 && rk < 0; r++) {
		d = (int64_t)want.v - (int64_t)kn[r].v;
		if (kn[r].kind == 1 && d && d >= -7 && d <= 7)
			rk = r;
	}
	if (rk < 0)
		return;
	uint8_t rd = m->rd;
	uint32_t file = m->file, pos = m->pos;
	memset(m, 0, sizeof *m);
	m->kind = TK_OP;
	m->rd = rd;
	m->file = file;
	m->pos = pos;
	m->rn = (uint8_t)rk;
	m->imm = (int32_t)(d < 0 ? -d : d);
	m->op = rk == rd ? (d > 0 ? CM_ADD_I8 : CM_SUB_I8) : (d > 0 ? CM_ADD_I3 : CM_SUB_I3);
}

static void finish_func(struct cg *g)
{
	struct thumb *T = g->T;
	struct thumb_fn *fn = g->fn;
	uint32_t low = 0, high = 0;
	int lr = 0;
	int never = g->f->ret && g->f->ret->kind == TY_NEVER;
	if (!g->no_saves) {
		low = (g->ra.used | g->written) & T_SAVED_LOW;
		high = g->ra.used & T_SAVED_HIGH;
	}
	/* Literal pools sit inside the function body, so count each literal
	 * word (2 halfwords) alongside instructions when estimating whether a
	 * branch may exceed the 2 KB B range and need BL (which clobbers lr). */
	uint32_t est_halfwords = fn->nmi + 2u * fn->nlits;
	if (!never && (g->lr_needed || est_halfwords > 900))
		lr = 1;   /* a call, or a body long enough to need far branches (BL) */
	if (never && est_halfwords > 900)
		lr = 0;
	uint32_t nhigh = (uint32_t)__builtin_popcount(high);
	int use_pushw = T->v8m && nhigh > 0;
	int temps[4];
	uint32_t nt = 0;
	if (!use_pushw) {
		for (int r = 4; r < 8 && nt < nhigh; r++) {
			temps[nt++] = r;
			low |= TBIT(r);
		}
	}
	uint32_t frame = g->frame + (uint32_t)g->borrowed;
	(void)frame;
	if (g->frame > 4 * 508 && !g->no_saves)
		low |= TBIT(R4);
	if (use_pushw && __builtin_popcount(low | high | (lr ? 0x4000u : 0u)) < 2)
		low |= TBIT(R4);
	uint32_t pushed = 4u * ((uint32_t)__builtin_popcount(low) + (uint32_t)lr + nhigh);
	if (g->no_saves && !never && lr)
		pushed = 4;
	fn->pushed = pushed;
	/* a far call's push {r0} (docs/thumb.md §15) counts as a borrow does */
	fn->locals = g->frame + (fn->far && g->borrowed < 4 ? 4u : (uint32_t)g->borrowed);
	fn->spill = g->ra.spill;
	fn->outgoing = g->outgoing;
	fn->saves_lr = (uint8_t)lr;
	fn->exc_frame = fn->kind == THF_ISR ? 32 : 0;

	/* The body, with the fixed offsets and the epilogues. */
	struct thumb_mi *body = fn->mi;
	uint32_t nbody = fn->nmi;
	fn->mi = NULL;
	fn->nmi = fn->capmi = 0;
	T->cur = fn;
	T->src_file = g->f->sp.file + 1;
	T->src_pos = g->f->sp.start + 1;
	if (use_pushw) {
		struct thumb_mi *pm = thumb_mi(T, TK_OP);
		pm->op = CM_STM_W;
		pm->rn = RSP;
		pm->list = (uint16_t)(low | high | (lr ? 0x4000u : 0u));
		pm->flags = CMF_DB | CMF_W;
	} else {
		uint16_t plist = (uint16_t)(low | (lr ? 0x4000 : 0));
		if (plist)
			thumb_list(T, CM_PUSH, 0, plist);
		if (nhigh) {
			uint16_t tl = 0;
			uint32_t k = 0;
			for (int r = R8; r <= R11; r++)
				if (high & TBIT(r)) {
					thumb_op(T, CM_MOV_HI, temps[k], temps[k], r, 0);
					tl |= (uint16_t)TBIT(temps[k]);
					k++;
				}
			thumb_list(T, CM_PUSH, 0, tl);
		}
	}
	sp_move(T, g->frame, 1, R4);
	for (uint32_t i = 0; i < fn->nmi; i++)
		fn->mi[i].pro = 1;   /* the prologue (docs/debug.md §4) */
	struct known kn[8];
	memset(kn, 0, sizeof kn);
	uint8_t *targeted = arena_alloc(T->a, fn->nlabels + 1);
	for (uint32_t i = 0; i < nbody; i++)
		if ((body[i].kind == TK_B || body[i].kind == TK_LOOP) && body[i].target < fn->nlabels)
			targeted[body[i].target] = 1;
	/* ARMv8-M Main: what the registers hold at the labels branched to */
	struct known *lin = NULL;
	uint8_t *ltop = NULL;
	if (T->v8m && g->T->img->opt != 2) {
		lin = arena_alloc(T->a, (fn->nlabels + 1) * 8 * sizeof *lin);
		ltop = arena_alloc(T->a, fn->nlabels + 1);
		if (!known_flow(T, fn, body, nbody, targeted, lin, ltop, T->a))
			lin = NULL;
	}
	unsigned it_left = 0;   /* the instructions an IT block still covers */
	for (uint32_t i = 0; i < nbody; i++) {
		/* a load of what the register holds already (docs/thumb.md §6.9);
		 * never one an IT block covers, nor the instruction after an IT */
		uint32_t skip = g->T->img->opt == 2 || it_left ? 0 : redundant(g->T, kn, fn, body, i, nbody);
		if (skip && i + 1 < nbody && body[i + skip - 1].kind == TK_OP && body[i + skip - 1].op == CM_IT)
			skip = 0;
		if (skip) {
			i += skip - 1;
			continue;
		}
		if (T->v8m && !it_left && g->T->img->opt != 2)
			near_value(T, kn, fn, body, i, nbody, g->f->nblocks);
		known_update(g->T, kn, fn, &body[i], targeted);
		if (lin && body[i].kind == TK_LABEL && body[i].target < fn->nlabels &&
		    targeted[body[i].target] && !ltop[body[i].target])
			memcpy(kn, &lin[8 * body[i].target], sizeof kn);
		if (body[i].kind == TK_OP && body[i].op == CM_IT) {
			unsigned mk = (unsigned)body[i].imm;
			it_left = mk & 1 ? 4 : mk & 2 ? 3 : mk & 4 ? 2 : 1;
		} else if (it_left && body[i].kind == TK_OP) {
			it_left--;
			memset(kn, 0, sizeof kn);   /* a conditional write: nothing known */
		}
		struct thumb_mi m = body[i];
		if (m.fix && m.kind == TK_OP)
			m.imm += (int32_t)pushed;
		if (m.fix && m.kind == TK_LIT) {
			struct thumb_lit L = fn->lits[m.target];
			m.target = lit_index(T, L.value + pushed, L.sym, 0);
			m.fix = 0;
		}
		/* mov a, b right after mov b, a: nothing to do */
		if (m.kind == TK_OP && m.op == CM_MOV_HI && i > 0 && body[i - 1].kind == TK_OP &&
		    body[i - 1].op == CM_MOV_HI && body[i - 1].rd == m.rm && body[i - 1].rm == m.rd)
			continue;
		if (m.kind != TK_EPI) {
			struct thumb_mi *x = thumb_mi(T, m.kind);
			*x = m;
			continue;
		}
		uint32_t f0 = T->src_file, p0 = T->src_pos, e0 = fn->nmi;
		T->src_file = m.file;
		T->src_pos = m.pos;
		sp_move(T, g->frame, 0, R3);
		if (use_pushw) {
			struct thumb_mi *pm = thumb_mi(T, TK_OP);
			pm->op = CM_LDM_W;
			pm->rn = RSP;
			pm->list = (uint16_t)(low | high | (lr ? 0x8000u : 0u));
			pm->flags = CMF_W;
		} else {
			if (nhigh) {
				uint16_t tl = 0;
				for (uint32_t k = 0; k < nhigh; k++)
					tl |= (uint16_t)TBIT(temps[k]);
				thumb_list(T, CM_POP, 0, tl);
				uint32_t k = 0;
				for (int r = R8; r <= R11; r++)
					if (high & TBIT(r)) {
						thumb_op(T, CM_MOV_HI, r, r, temps[k], 0);
						k++;
					}
			}
			uint16_t q = (uint16_t)(low | (lr ? 0x8000 : 0));
			if (q)
				thumb_list(T, CM_POP, 0, q);
		}
		if (!lr)
			thumb_op(T, CM_BX, 0, 0, RLR, 0);
		for (uint32_t k = e0; k < fn->nmi; k++)
			fn->mi[k].pro = 2;   /* an epilogue (docs/debug.md §6) */
		T->src_file = f0;
		T->src_pos = p0;
	}
}

/* ---- one function ------------------------------------------------------------------------- */

/* The call of an extern "C" function (docs/thumb.md §17): Gyr's frames
 * keep SP a multiple of 4 and the AAPCS wants 8 at a public interface, so
 * the part realigns SP, copies the stacked argument words below it, calls
 * the C function through its address and puts SP back. The arguments
 * arrive and the result leaves as §5 has them, which is the AAPCS.
 *
 *	push {r4, r5, r6, lr}
 *	mov  r4, sp                  ; SP as it was: r4 keeps it over the call
 *	ldr  r5, =function           ; its address, the Thumb bit set
 *	mov  ip, r5
 *	mov  r5, sp
 *	subs r5, #A                  ; A: the stacked arguments' bytes, a multiple of 8
 *	lsrs r5, r5, #3 ; lsls r5, r5, #3
 *	mov  sp, r5
 *	ldr  r6, [r4, #16 + 4k] ; str r6, [sp, #4k]     ; each stacked word
 *	blx  ip
 *	mov  sp, r4
 *	pop  {r4, r5, r6, pc}
 */
static void gen_ccall(struct thumb *T, struct ir_func *f, struct thumb_fn *fn)
{
	const struct thumb_abi *fa = &T->abi[f->mark];
	uint32_t words = fa->stack / 4, area = align_up(fa->stack, 8);
	T->cur = fn;
	T->src_file = 0;
	T->src_pos = 0;
	if (words > CABI_MAX_STACK_ARGS) {
		error_at(f->sp, "extern \"C\" fn %s passes %u words of arguments on the stack, more than "
			 "CABI_MAX_STACK_ARGS (%d)", f->name, words, CABI_MAX_STACK_ARGS);
		T->errors++;
		return;
	}
	thumb_list(T, CM_PUSH, 0, (uint16_t)(TBIT(R4) | TBIT(R5) | TBIT(R6) | 0x4000u));
	thumb_op(T, CM_MOV_HI, R4, R4, RSP, 0);
	thumb_lit(T, R5, 0, thumb_sym(T, TS_CSYM, f->mark));
	thumb_op(T, CM_MOV_HI, R12, R12, R5, 0);
	thumb_op(T, CM_MOV_HI, R5, R5, RSP, 0);
	if (area)
		thumb_op(T, CM_SUB_I8, R5, R5, 0, (int32_t)area);
	thumb_op(T, CM_LSR_I, R5, 0, R5, 3);
	thumb_op(T, CM_LSL_I, R5, 0, R5, 3);
	thumb_op(T, CM_MOV_HI, RSP, RSP, R5, 0);
	for (uint32_t k = 0; k < words; k++) {
		thumb_op(T, CM_LDR_I, R6, R4, 0, (int32_t)(16 + 4 * k));
		thumb_op(T, CM_STR_SP, R6, RSP, 0, (int32_t)(4 * k));
	}
	thumb_op(T, CM_BLX, 0, 0, R12, 0);
	thumb_op(T, CM_MOV_HI, RSP, RSP, R4, 0);
	thumb_list(T, CM_POP, 0, (uint16_t)(TBIT(R4) | TBIT(R5) | TBIT(R6) | 0x8000u));
	/* the frame: the four words pushed, the copies, and the 4 bytes the
	 * realignment may leave (docs/stack.md §12) */
	fn->pushed = 16;
	fn->locals = area + 4;
	fn->saves_lr = 1;
}

static void gen_func(struct thumb *T, struct ir_func *f, struct thumb_fn *fn, arena *tmp)
{
	/* every function the program keeps has a body: one without would be a
	 * call into the next part (a compiler bug) */
	assert(f->nblocks > 0);
	struct cg G;
	memset(&G, 0, sizeof G);
	struct cg *g = &G;
	g->T = T;
	g->f = f;
	g->fn = fn;
	T->cur = fn;
	T->src_file = f->sp.file + 1;
	T->src_pos = f->sp.start + 1;
	fn->nlabels = f->nblocks;
	g->is_main = (f->flags & (IRF_MAIN | IRF_START)) != 0;
	g->is_isr = (f->flags & IRF_ISR) != 0;
	g->no_saves = g->is_main;
	const struct thumb_abi *fa = &T->abi[f->mark];

	/* uses */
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
			if (x->op == IR_CALL && x->callee) {
				const struct thumb_abi *ca = &T->abi[x->callee->mark];
				if (ca->stack > outgoing)
					outgoing = ca->stack;
				uint32_t na = 0;
				for (uint32_t j = 0; j < ca->np; j++)
					na += ca->words[j] && ca->reg[j] >= 0 && x->callee->byval &&
					      x->callee->byval[j];
				if (4 * na > calltmp)
					calltmp = 4 * na;
			}
			if (x->op == IR_FILL && thumb_calllike(T, f, x) && x->ty && x->ty->kind == TY_ARRAY &&
			    ir_is_scalar(x->ty->a) && calltmp < 8)
				calltmp = 8;
		}
	g->outgoing = outgoing;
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
		if (j < f->nparams && f->byval && f->byval[j] && fa->words[j] && fa->reg[j] >= 0) {
			prel[j] = at;
			at += 4 * fa->words[j];
		}
	}
	uint32_t res_rel = UINT32_MAX;
	if (fa->retagg) {
		res_rel = at;
		at += 4;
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
				prefer[x->dst] = 0;
			if (x->op == IR_RET && x->n && x->a[0].kind == IRO_REG && prefer[x->a[0].reg] < 0)
				prefer[x->a[0].reg] = 0;
			if (x->op == IR_CALL && x->callee) {
				const struct thumb_abi *ca = &T->abi[x->callee->mark];
				uint32_t off = x->callee->sret ? 1 : 0;
				for (uint32_t k = 0; k < x->n && k + off < ca->np; k++) {
					uint32_t r = x->a[k].kind == IRO_REG ? x->a[k].reg : IR_NONE;
					if (r < f->nregs && prefer[r] < 0 && ca->reg[k + off] >= 0 &&
					    !(x->callee->byval && x->callee->byval[k + off]))
						prefer[r] = ca->reg[k + off];
				}
			}
		}
	if (thumb_ra_run(T, f, prefer, tmp, &g->ra) != 0) {
		T->errors++;
		return;
	}
	g->spill_base = outgoing + calltmp;
	uint32_t slot_base = g->spill_base + g->ra.spill;
	g->slot_off = arena_alloc(tmp, (f->nslots + 1) * sizeof *g->slot_off);
	for (uint32_t s = 0; s < f->nslots; s++)
		g->slot_off[s] = slot_base + rel[s];
	g->psave = arena_alloc(tmp, (fa->np + 1) * sizeof *g->psave);
	for (uint32_t j = 0; j < fa->np; j++)
		g->psave[j] = prel[j] == UINT32_MAX ? UINT32_MAX : slot_base + prel[j];
	g->res_slot = res_rel == UINT32_MAX ? UINT32_MAX : slot_base + res_rel;
	g->frame = align_up(slot_base + at, 4);
	if (g->frame > THUMB_MAX_FRAME) {
		error_at(f->sp, "fn %s needs a frame of %u bytes, more than THUMB_MAX_FRAME (%u)", f->name,
			 g->frame, THUMB_MAX_FRAME);
		T->errors++;
		return;
	}
	thumb_alignments(g, tmp);
	thumb_ir_loops(T, f, fn);

	/* the body */
	g->skip_block = arena_alloc(tmp, f->nblocks + 1);
	thumb_bool_joins(g);
	thumb_gen_entry(g);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		thumb_place(T, b);
		thumb_mi(T, TK_BLOCK)->target = b;
		if (g->skip_block[b])
			continue;
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			if (g->skip_next) {
				g->skip_next--;
				continue;
			}
			thumb_gen_insn(g, b, i);
		}
	}
	finish_func(g);
}

/* ---- interrupt enables and the vector table (docs/thumb.md §4) --------------------------- */

#define NVIC_ISER 0xE000E100u
#define SYST_CSR 0xE000E010u
#define SCB_ICSR 0xE000ED04u

static void vector_enables(struct thumb *T, int opt)
{
	struct ir_program *ir = T->ir;
	const struct manifest *m = T->m;
	uint32_t last = 2;   /* reset, NMI and HardFault are always there */
	for (uint32_t v = 0; v < ir->nvectors; v++)
		if (ir->vectors[v].fn && ir->vectors[v].number > (int)last)
			last = (uint32_t)ir->vectors[v].number;
	T->vec_full = opt != 0;
	if (T->vec_full)
		snprintf(T->vec_why, sizeof T->vec_why, "with opt = %s", opt == 1 ? "speed" : "debug");
	for (uint32_t i = 0; i < ir->nfuncs && !T->errors; i++) {
		const struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *x = &f->blocks[b].ins[k];
				if ((x->op != IR_FIELD_RMW && x->op != IR_STORE) || x->a[0].kind != IRO_IMM)
					continue;
				uint32_t a = (uint32_t)x->a[0].imm;
				if (a != NVIC_ISER && a != SYST_CSR && a != SCB_ICSR)
					continue;
				uint64_t bits;
				if (x->a[1].kind != IRO_IMM) {
					if (!T->vec_full)
						snprintf(T->vec_why, sizeof T->vec_why, "fn %s writes %s with a value "
							 "computed at run time", f->name, x->name ? x->name : "a register");
					T->vec_full = 1;
					continue;
				}
				bits = x->op == IR_FIELD_RMW ? ((uint64_t)x->a[1].imm << x->k) & x->mask
					: (uint64_t)x->a[1].imm;
				for (uint32_t n = 0; n < 32; n++) {
					uint32_t vec;
					if (a == NVIC_ISER && (bits >> n & 1))
						vec = 15 + n;
					else if (a == SYST_CSR && n == 1 && (bits & 2))
						vec = 14;
					else if (a == SCB_ICSR && n == 28 && (bits >> 28 & 1))
						vec = 13;
					else
						continue;
					int bound = 0;
					for (uint32_t v = 0; v < ir->nvectors; v++)
						bound |= ir->vectors[v].number == (int)vec;
					if (!bound) {
						error_at(x->sp, "this write may enable the %s interrupt, but the program "
							 "binds no #[isr(%s)], so it would run into vector %u, which has "
							 "no handler; bind one with #[isr(%s)] fn …",
							 vec < m->nvectors ? m->vectors[vec] : "?",
							 vec < m->nvectors ? m->vectors[vec] : "?", vec,
							 vec < m->nvectors ? m->vectors[vec] : "?");
						T->errors++;
					}
				}
			}
	}
	T->vec_last = T->vec_full ? (m->nvectors ? m->nvectors - 1 : last) : last;
}

/* ---- the driver --------------------------------------------------------------------------- */

int thumb_is_instance(const struct ir_func *f)
{
	if (f->ntargs)
		return 1;
	for (uint32_t i = 0; i < f->nspaces; i++)
		if (f->spaces[i] != IRS_RAM)
			return 1;
	return 0;
}

/* Does the program have a trap handler or read the boot record (so the
 * trap word is kept, docs/thumb.md §7)? */
int thumb_needs_trap_word(const struct ir_program *ir)
{
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		const struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *x = &f->blocks[b].ins[k];
				if (ir_op_flags(x->op) & IR_CHECK)
					return 1;
				if (x->op == IR_INTRINSIC && x->aux == IRI_BOOT)
					return 1;
				if (x->op == IR_TRAP) {
					const struct ir_insn *pv = k ? &f->blocks[b].ins[k - 1] : NULL;
					if (!(x->aux == IRT_UNREACHABLE && pv && pv->op == IR_CALL &&
					      pv->callee->ret && pv->callee->ret->kind == TY_NEVER))
						return 1;
				}
			}
	}
	return 0;
}

struct thumb_image *thumb_build(struct ir_program *ir, int opt)
{
	struct program *p = ir->p;
	const struct manifest *m = p->manifest;
	if (rv32_target(m))
		return rv32_build(ir, opt);
	if (!m || !thumb_target(m) || !m->cortex.present) {
		error_plain("the Thumb backend generates code for Cortex-M parts (an Arm architecture "
			    "with a CORTEX table); %s is %s", m ? m->name : "the program's part",
			    m && m->arch ? m->arch : "of no known arch");
		return NULL;
	}
	if (strcmp(m->arch, "ArmV6m") != 0 && !manifest_arm_mainline(m->arch)) {
		error_plain("the Thumb backend generates ARMv6-M, ARMv7E-M and ARMv8-M Main code; %s is %s",
			    m->name, m->arch);
		return NULL;
	}
	struct ir_func *mainf = NULL;
	for (uint32_t i = 0; i < ir->nfuncs; i++)   /* core 0's (docs/cores.md §6) */
		if ((ir->funcs[i]->flags & (IRF_MAIN | IRF_START)) && !ir->funcs[i]->core)
			mainf = ir->funcs[i];
	int lib = p->lib;   /* gyr build --lib (docs/thumb.md §18) */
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
	memset(&T, 0, sizeof T);
	T.img = img;
	T.ir = ir;
	T.p = p;
	T.m = m;
	T.backend = "Thumb";
	/* Thumb-2 (docs/thumb.md §6.10): ARMv7E-M (the Cortex-M4F) selects as
	 * ARMv8-M Main does, which emits nothing ARMv8-M alone has (no
	 * load-acquire, no FPv5 form; the stack limit only for the guards,
	 * which need PMSAv8) */
	T.v8m = (uint8_t)manifest_arm_mainline(m->arch);
	T.fpu = (uint8_t)(T.v8m && m->caps.present && m->caps.fpu32);
	img->v8m = T.v8m;
	img->v7em = (uint8_t)!strcmp(m->arch, "ArmV7em");
	T.a = &img->a;
	img->opt = opt >= 0 ? opt : m->sram.size > (1u << 20) ? 1 : 0;
	if (img->opt != 2)
		opt_size_run(ir);
	img->lib = (uint8_t)lib;
	img->base = lib ? 0 : m->cortex.vectors;
	if (p->boot2 && m->boot2.present && !lib) {
		img->boot2 = m->boot2.bytes;
		img->boot2_at = m->boot2.at;
		img->boot2_size = m->boot2.size;
		img->boot2_code = m->boot2.code;
		img->boot2_name = m->boot2.name;
	}
	img->ram_end = m->sram.start + m->sram.size;
	uint32_t top = m->cortex.nstacks ? m->cortex.stacks[0] : img->ram_end;
	img->reserved = 0;
	T.guard = guard_granule(p);
	T.mpu_sym = T.guard_sym = UINT32_MAX;
	if (T.guard && m->protect.kind != MF_PROT_PMSAV8) {
		error_plain("[security] mpu = \"guard\": the Thumb backend programs ARMv8-M's MPU, which the "
			    "%s does not have", m->name);
		thumb_free(img);
		return NULL;
	}
	if (T.guard && lib) {
		error_plain("[security] mpu = \"guard\" does not apply to gyr build --lib: a library has no startup to program the MPU (docs/toolchain.md)");
		thumb_free(img);
		return NULL;
	}
	if ((thumb_needs_trap_word(ir) || p->test_image || T.guard) && !lib) {   /* a guard hit is a trap (docs/security.md §6) */
		img->reserved = 8;
		img->trap_word = top - 4;
	}
	if (p->test_image) {
		img->reserved += 8;
		img->test_verdict = top - 12;
		img->test_case = top - 16;
	}
	img->stack_top = top - img->reserved;
	T.trap_main = T.sym_bad = T.init_hook = T.on_trap = T.launch_hook = T.reset_hook = UINT32_MAX;
	for (int i = 0; i < 4; i++)
		T.core_sym[i] = UINT32_MAX;
	for (int i = 0; i < IRT__COUNT; i++)
		T.trap_sym[i] = UINT32_MAX;
	for (size_t i = 0; i < sizeof T.helper_sym / sizeof *T.helper_sym; i++)
		T.helper_sym[i] = UINT32_MAX;
	for (size_t i = 0; i < sizeof T.helper_ram_sym / sizeof *T.helper_ram_sym; i++)
		T.helper_ram_sym[i] = UINT32_MAX;
	for (int i = 0; i < IRT__COUNT; i++)
		T.trap_ram_sym[i] = UINT32_MAX;
	T.nparts_max = ir->nfuncs + ir->nvectors + 16 + 2 * (TH__COUNT + IRT__COUNT);   /* copies in .ramtext too */
	img->fns = arena_alloc(T.a, T.nparts_max * sizeof *img->fns);
	T.main_never = mainf && mainf->ret && mainf->ret->kind == TY_NEVER;

	/* The C objects the program links (docs/thumb.md §17): resolved here, so
	 * that the layout knows their sizes; placed and relocated by thumb_link.
	 * A library links none: the C it calls is the project's (§18). */
	int c_failed = 0;
	img->clink = lib ? NULL : cabi_link(ir, T.a, LINK_THUMB, T.v8m, &c_failed);
	T.errors += c_failed;
	thumb_layout_statics(&T);
	/* .ramtext after .bss (docs/thumb.md §15): the statics keep their
	 * addresses, which selection on ARMv8-M Main reads */
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		T.has_ram |= (ir->funcs[i]->flags & IRF_RAM) != 0;
	img->ramtext_start = (img->bss_start + img->bss_size + 3) & ~3u;
	if (T.guard && T.has_ram)   /* its region's start on the granule (docs/security.md §3) */
		img->ramtext_start = align_up(img->bss_start + img->bss_size, T.guard);
	thumb_params_used(&T);
	vector_enables(&T, img->opt);
	struct thumb_fn *vec = lib ? NULL : thumb_part(&T, "(vectors)", THF_VECTORS);
	struct thumb_fn *init = lib ? NULL : thumb_part(&T, "__reset", THF_INIT);
	if (init)
		T.reset_sym = thumb_sym(&T, TS_FN, thumb_part_index(&T, init));
	T.fn_sym = arena_alloc(T.a, (ir->nfuncs + 1) * sizeof *T.fn_sym);
	struct thumb_fn **part = arena_alloc(T.a, (ir->nfuncs + 1) * sizeof *part);
	/* main first; a function the programs share (docs/cores.md §2) after
	 * every program's own, so each program's code is one span (the side
	 * table's, docs/thumb.md §16.1) */
	for (int pass = 0; pass < 3; pass++)
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			struct ir_func *f = ir->funcs[i];
			f->mark = i;
			int first = lib ? (f->flags & IRF_EXPORT) != 0 : f == mainf;
			if (pass != (first ? 0 : (f->flags & IRF_SHARED) ? 2 : 1))
				continue;
			if ((f->flags & IRF_RESET) && !reset_maybe_called(ir, f, T.guard != 0)) {
				T.reset_ir = f;   /* no part unless called (thumb_reset_hook) */
				part[i] = NULL;
				T.fn_sym[i] = UINT32_MAX;
				continue;
			}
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
			if (f->flags & IRF_RESET)
				T.reset_hook = T.fn_sym[i];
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
		/* the startup falls into main, which runs once (docs/thumb.md §15) */
		error_at(mainf->sp, "#[ram] on fn main: the startup falls into main, which runs from "
			 "flash; mark the functions whose timing matters #[ram] instead");
		T.errors++;
	}
	T.abi = arena_alloc(T.a, (ir->nfuncs + 1) * sizeof *T.abi);
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		abi_of(ir->funcs[i], &T.abi[i]);
	arena tmp = {0};
	for (uint32_t i = 0; i < ir->nfuncs && !T.errors; i++) {
		if (!part[i])
			continue;   /* the reset, not called so far */
		if (ir->funcs[i]->flags & IRF_EXTERN)
			gen_ccall(&T, ir->funcs[i], part[i]);
		else
			gen_func(&T, ir->funcs[i], part[i], &tmp);
		arena_reset(&tmp);
	}
	/* The reset when the trap handler ends in it (§7), or when selection
	 * called it where reset_maybe_called saw no call: a part after the
	 * others. */
	if (!T.errors && T.reset_ir && (T.trap_main != UINT32_MAX || T.guard))
		thumb_reset_hook(&T);
	if (!T.errors && T.reset_part && !T.reset_part->nmi) {
		part[T.reset_ir->mark] = T.reset_part;
		gen_func(&T, T.reset_ir, T.reset_part, &tmp);
		arena_reset(&tmp);
	}
	arena_free(&tmp);
	if (!T.errors)
		thumb_peephole(&T);
	/* With the FPU in use an interrupt may find an FP context active: its
	 * frame is the extended one, 0x68 bytes, reserved even when lazy
	 * stacking saves nothing (docs/thumb.md §4, docs/sim_cm.md §3.3). */
	for (uint32_t i = 0; T.uses_fp && i < img->nfns; i++)
		if (img->fns[i].exc_frame)
			img->fns[i].exc_frame = 104;
	if (!T.errors && img->bss_start + img->bss_size > img->stack_top) {
		error_plain("the statics (%u bytes) do not fit the SRAM below the stack top 0x%08x",
			    img->data_size + img->bss_size, img->stack_top);
		T.errors++;
	}
	if (!T.errors && T.guard) {
		/* the region table as the layout is now, and the parts that program
		 * it and report a hit (docs/security.md §5, §6) */
		if (thumb_guard_table(&T)) {
			T.errors++;
		} else {
			T.guard_rows = img->guard->n;
			T.guard_regions = img->guard_mpu->n;
			struct thumb_fn *mpu = thumb_part(&T, "__mpu", THF_RUNTIME);
			mpu->vector = -101;
			T.mpu_sym = thumb_sym(&T, TS_FN, thumb_part_index(&T, mpu));
			struct thumb_fn *g = thumb_part(&T, "__guard", THF_RUNTIME);
			g->vector = -102;
			T.guard_sym = thumb_sym(&T, TS_FN, thumb_part_index(&T, g));
		}
	}
	if (!T.errors) {
		T.src_file = 0;
		T.src_pos = 0;
		if (!lib) {
			T.cur = vec;
			thumb_emit_vectors(&T, vec);
			T.cur = init;
			thumb_emit_init(&T, init);
		}
		thumb_emit_runtime(&T);
		if (lib)
			img->uses_fp = T.uses_fp;   /* the C program's startup turns the FPU on */
	}
	if (!T.errors)
		thumb_link(&T);
	img->syms = T.syms;
	img->traps = arena_alloc(T.a, (T.nsites + 1) * sizeof *img->traps);
	for (uint32_t i = 0; !T.errors && i < img->nfns; i++)
		for (uint32_t k = 0; k < img->fns[i].nmi; k++) {
			const struct thumb_mi *mi = &img->fns[i].mi[k];
			if (mi->kind != TK_BL || !mi->site)
				continue;
			img->traps[img->ntraps] = T.sites[mi->site - 1];
			img->traps[img->ntraps++].at = mi->addr;   /* laid out: an address */
		}
	/* gyr stack and gyr timing (docs/stack.md §10): the main path starts
	 * at the startup, which calls the start-up hook and falls into main. */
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
		f->size = part[i] ? part[i]->size : 0;   /* 0: the reset left out */
		if (ir->log && thumb_is_instance(f))
			fprintf(ir->log, "%s%s %u", shown++ ? ", " : "thumb: sizes (bytes): ", f->name, f->size);
	}
	if (ir->log && shown)
		fputc('\n', ir->log);
	if (ir->log) {
		if (T.vec_full)
			fprintf(ir->log, "thumb: vector table: all %u vectors, %s\n", m->nvectors, T.vec_why);
		else
			fprintf(ir->log, "thumb: vector table: ends at vector %u, %s: no unbound vector's "
				"interrupt can be enabled\n", T.vec_last, m->vectors[T.vec_last]);
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			struct thumb_fn *fn = part[i];
			if (!fn)
				continue;
			fprintf(ir->log, "thumb: %s: %u bytes at 0x%08x, frame %u (%u pushed, %u locals, %u "
				"spilled)\n", fn->name, fn->size, fn->addr, fn->pushed + fn->locals,
				fn->pushed, fn->locals, fn->spill);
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

void thumb_free(struct thumb_image *img)
{
	if (!img)
		return;
	for (int k = 0; k < 4; k++)
		thumb_free(img->loaded_img[k]);   /* docs/cores.md §11 */
	arena a = img->a;
	arena_free(&a);
}

const struct thumb_fn *thumb_fn_at(const struct thumb_image *img, uint32_t pc)
{
	for (uint32_t i = 0; i < img->nfns; i++)
		if (pc >= img->fns[i].addr && pc < img->fns[i].addr + img->fns[i].size)
			return &img->fns[i];
	return NULL;
}

struct thumb_file_size *thumb_file_sizes(const struct thumb_image *img, arena *a, uint32_t nfiles)
{
	struct thumb_file_size *sizes = arena_alloc(a, (nfiles ? nfiles : 1) * sizeof *sizes);
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct thumb_fn *fn = &img->fns[i];
		/* a prologue's or an epilogue's instructions without a file are
		 * their function's */
		uint32_t own = fn->ir ? fn->ir->sp.file + 1 : 0;
		for (uint32_t k = 0; k < fn->nmi; k++) {
			uint32_t f = fn->mi[k].file ? fn->mi[k].file : fn->mi[k].pro ? own : 0;
			if (f && f - 1 < nfiles)
				sizes[f - 1].code += fn->mi[k].size;
		}
	}
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct thumb_static *st = &img->statics[i];
		if (st->space == IRS_FLASH && st->ir && st->ir->sp.file < nfiles)
			sizes[st->ir->sp.file].flash += st->size;
	}
	return sizes;
}

uint32_t thumb_bytes_of_files(const struct thumb_image *img, const uint8_t *files, uint32_t nfiles)
{
	arena a = {0};
	const struct thumb_file_size *sizes = thumb_file_sizes(img, &a, nfiles);
	uint32_t n = 0;
	for (uint32_t i = 0; i < nfiles; i++)
		if (files[i])
			n += sizes[i].code + sizes[i].flash;
	arena_free(&a);
	return n;
}
