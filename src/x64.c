/* x86-64 native host backend driver (Phase 4, Task 69).
 *
 * Sets up the calling convention (System V AMD64 or Win64), lowers IR statics
 * into .rodata/.data/.bss, compiles all functions through x64_ra.c and
 * x64_sel.c, attaches _start and lazy runtime helpers via x64_rt.c, and
 * links/packages the final ELF64 image via x64_out.c. */

#include "x64_impl.h"
#include "thumb.h"

#include "comptime.h"
#include "diag.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* ---- Type and layout helpers ---- */

static uint32_t align_up32(uint32_t v, uint32_t a)
{
	if (a <= 1u)
		return v;
	return (v + a - 1u) & ~(a - 1u);
}

uint32_t x64_type_align(struct type *t)
{
	if (!t)
		return 1u;
	if (t->kind == TY_SIMD)
		type_layout(t);
	if (t->laid == 2 && t->align)
		return t->align;
	switch (t->kind) {
	case TY_UNIT:
	case TY_NEVER:
	case TY_BOOL:
		return 1u;
	case TY_HANDLE:   /* a u16 on a host (docs/async.md §6) */
		return 2u;
	case TY_INT:
	case TY_FLOAT: {
		uint32_t b = (t->bits + 7u) / 8u;
		return b ? (b > 8u ? 8u : b) : 8u;
	}
	case TY_UNITQ:
		if (t->name && strcmp(t->name, "Duration") == 0)
			return 8u;
		if (t->name && strcmp(t->name, "Voltage") == 0)
			return 2u;
		return 4u;
	case TY_REF:
	case TY_PTR:
	case TY_FN:
		return 8u;
	case TY_ARRAY:
		return t->a ? x64_type_align(t->a) : 1u;
	case TY_BITS:
		return t->a ? x64_type_align(t->a) : 4u;
	default:
		return t->align ? t->align : 8u;
	}
}

uint32_t x64_type_size(struct type *t)
{
	if (!t)
		return 0u;
	if (t->kind == TY_SIMD)   /* docs/simd.md §2.1 */
		type_layout(t);
	if (t->laid == 2)
		return t->size;
	switch (t->kind) {
	case TY_UNIT:
	case TY_NEVER:
		return 0u;
	case TY_BOOL:
		return 1u;
	case TY_HANDLE:
		return 2u;
	case TY_INT:
	case TY_FLOAT: {
		uint32_t b = (t->bits + 7u) / 8u;
		return b ? b : 8u;
	}
	case TY_UNITQ:
		if (t->name && strcmp(t->name, "Duration") == 0)
			return 8u;
		if (t->name && strcmp(t->name, "Voltage") == 0)
			return 2u;
		return 4u;
	case TY_REF:
		if (t->a && t->a->kind == TY_ARRAY && t->a->sub == ARR_FROZEN)
			return 16u; /* fat slice pointer: (ptr, len) */
		return 8u;
	case TY_PTR:
	case TY_FN:
		return 8u;
	case TY_ARRAY:
		if (t->sub == ARR_FIXED)
			return x64_type_size(t->a) * t->len;
		if (t->sub == ARR_CAP)
			return align_up32(8u + x64_type_size(t->a) * t->len, x64_type_align(t));
		return 16u;
	case TY_BITS:
		return t->a ? x64_type_size(t->a) : 4u;
	case TY_OPTION: {
		uint32_t ps = x64_type_size(t->a);
		uint32_t pa = x64_type_align(t->a);
		return align_up32(align_up32(1u, pa) + ps, pa);
	}
	case TY_RESULT: {
		uint32_t s1 = x64_type_size(t->a), s2 = x64_type_size(t->b);
		uint32_t a1 = x64_type_align(t->a), a2 = x64_type_align(t->b);
		uint32_t ma = a1 > a2 ? a1 : a2;
		uint32_t ms = s1 > s2 ? s1 : s2;
		return align_up32(align_up32(1u, ma) + ms, ma);
	}
	case TY_TUPLE: {
		uint32_t off = 0u, ma = 1u;
		for (uint32_t i = 0; i < t->n; i++) {
			uint32_t fa = x64_type_align(t->list[i]);
			if (fa > ma)
				ma = fa;
			off = align_up32(off, fa) + x64_type_size(t->list[i]);
		}
		return align_up32(off, ma);
	}
	default:
		return t->size ? t->size : 8u;
	}
}

uint8_t x64_scalar_sz(const struct type *t)
{
	if (!t)
		return X64_SZ64;
	switch (t->kind) {
	case TY_BOOL:
		return X64_SZ8;
	case TY_HANDLE:
		return X64_SZ16;
	case TY_INT:
	case TY_FLOAT:
		if (t->bits <= 8u)
			return X64_SZ8;
		if (t->bits <= 16u)
			return X64_SZ16;
		if (t->bits <= 32u)
			return X64_SZ32;
		return X64_SZ64;
	case TY_UNITQ:
		if (t->name && strcmp(t->name, "Duration") == 0)
			return X64_SZ64;
		if (t->name && strcmp(t->name, "Voltage") == 0)
			return X64_SZ16;
		return X64_SZ32;
	case TY_BITS:
		return x64_scalar_sz(t->a);
	default:
		return X64_SZ64;
	}
}

int x64_is_fp(const struct type *t)
{
	return t && (t->kind == TY_FLOAT || t->kind == TY_SIMD);   /* XMM: floats and vectors */
}

void x64_em_raw(struct x64_ctx *C, const uint8_t *bytes, size_t len)
{
	while (len) {
		size_t k = len < 8 ? len : 8;
		struct x64_mi *m = x64_emit(C, XM_RAW);
		m->sz = (uint8_t)k;
		m->imm = 0;
		memcpy(&m->imm, bytes, k);
		bytes += k;
		len -= k;
	}
}

int x64_xkind(const struct type *t)
{
	if (t && t->kind == TY_SIMD)
		return type_layout((struct type *)t) == 0 && t->size == 32 ? 3 : 2;
	return t && t->kind == TY_FLOAT && t->bits == 64;
}

void x64_xmov_rr(struct x64_ctx *C, int kind, uint8_t dst, uint8_t src)
{
	uint8_t b[16];
	if (dst == src)
		return;
	if (kind == 3) {
		x64_em_raw(C, b, x64_avx_rr(b, X64_AVX_VMOVDQU, 1, dst, 0, src));
		return;
	}
	x64_em_sse_rr(C, kind == 2 ? X64_SSE_MOVAPS : kind ? X64_SSE_MOVSD : X64_SSE_MOVSS, dst, src);
}

void x64_xmov_rm(struct x64_ctx *C, int kind, uint8_t dst, struct x64_mem m)
{
	uint8_t b[16];
	if (kind == 3) {
		x64_em_raw(C, b, x64_avx_rm(b, X64_AVX_VMOVDQU, 1, dst, 0, m));
		return;
	}
	x64_em_sse_rm(C, kind == 2 ? X64_SSE_MOVDQU : kind ? X64_SSE_MOVSD : X64_SSE_MOVSS, dst, m);
}

void x64_xmov_mr(struct x64_ctx *C, int kind, struct x64_mem m, uint8_t src)
{
	uint8_t b[16];
	if (kind == 3) {
		x64_em_raw(C, b, x64_avx_mr(b, X64_AVX_VMOVDQU, 1, m, src));
		return;
	}
	x64_em_sse_mr(C, kind == 2 ? X64_SSE_MOVDQU : kind ? X64_SSE_MOVSD : X64_SSE_MOVSS, m, src);
}

int x64_is_signed(const struct type *t)
{
	return t && t->kind == TY_INT && (t->flags & INT_SIGNED) != 0u;
}

int x64_calllike(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_CALL:
		return 1;
	case IR_INTRINSIC:   /* the host boundary (docs/host.md §9); docs/simd.md §8, §9.2 */
		return in->aux == IRI_SYSCALL || in->aux == IRI_IMPORT || in->aux == IRI_EXIT ||
		       in->aux == IRI_CPU || in->aux == IRI_CALL_PTR;
	default:
		return 0;
	}
}

/* ---- Calling convention setup (SysV64 & Win64) ---- */

static void init_cc_info(struct x64_cc_info *cc, int win64)
{
	memset(cc, 0, sizeof *cc);
	cc->win64 = (uint8_t)(win64 ? 1u : 0u);
	if (win64) {
		cc->ngpr_args = 4;
		cc->nxmm_args = 4;
		cc->gpr_args[0] = X64_RCX;
		cc->gpr_args[1] = X64_RDX;
		cc->gpr_args[2] = X64_R8;
		cc->gpr_args[3] = X64_R9;
		for (uint8_t i = 0; i < 4; i++)
			cc->xmm_args[i] = i;
		cc->saved_gprs = X64_BIT(X64_RBX) | X64_BIT(X64_RDI) | X64_BIT(X64_RSI) |
				 X64_BIT(X64_R12) | X64_BIT(X64_R13) | X64_BIT(X64_R14) |
				 X64_BIT(X64_R15);
		cc->saved_xmms = X64_BIT(X64_XMM6)  | X64_BIT(X64_XMM7)  |
				 X64_BIT(X64_XMM8)  | X64_BIT(X64_XMM9)  |
				 X64_BIT(X64_XMM10) | X64_BIT(X64_XMM11) |
				 X64_BIT(X64_XMM12) | X64_BIT(X64_XMM13);
		cc->shadow_bytes = 32u;
	} else {
		cc->ngpr_args = 6;
		cc->nxmm_args = 8;
		cc->gpr_args[0] = X64_RDI;
		cc->gpr_args[1] = X64_RSI;
		cc->gpr_args[2] = X64_RDX;
		cc->gpr_args[3] = X64_RCX;
		cc->gpr_args[4] = X64_R8;
		cc->gpr_args[5] = X64_R9;
		for (uint8_t i = 0; i < 8; i++)
			cc->xmm_args[i] = i;
		cc->saved_gprs = X64_BIT(X64_RBX) | X64_BIT(X64_R12) | X64_BIT(X64_R13) |
				 X64_BIT(X64_R14) | X64_BIT(X64_R15);
		cc->saved_xmms = 0u;
		cc->shadow_bytes = 0u;
	}
	/* All GPRs except RSP, RBP, R10 (SCR0), R11 (SCR1). */
	cc->alloc_gprs = 0xffffu & ~(X64_BIT(X64_RSP) | X64_BIT(X64_RBP) |
				     X64_BIT(X64_SCR0) | X64_BIT(X64_SCR1));
	/* All XMMs except XMM14 (FSCR0), XMM15 (FSCR1). */
	cc->alloc_xmms = 0xffffu & ~(X64_BIT(X64_FSCR0) | X64_BIT(X64_FSCR1));
}

static void compute_fn_abi(const struct x64_cc_info *cc, const struct ir_func *f,
			   struct x64_abi *abi)
{
	memset(abi, 0, sizeof *abi);
	abi->np = f->nparams;
	if (abi->np > IR_MAX_ARGS + 1)
		abi->np = IR_MAX_ARGS + 1;

	/* Classify return value. */
	if (f->sret) {
		abi->ret_kind = 3;
		abi->sret_in_reg = 1;
	} else if (!f->ret || f->ret->kind == TY_UNIT || f->ret->kind == TY_NEVER) {
		abi->ret_kind = 0;
	} else if (x64_is_fp(f->ret)) {
		abi->ret_kind = 2;
	} else {
		abi->ret_kind = 1;
	}

	uint32_t gi = 0, xi = 0, stk = 0;
	for (uint32_t i = 0; i < abi->np; i++) {
		const struct type *pt = (i < f->nregs) ? f->regs[i].ty : NULL;
		int byref = (f->byval && f->byval[i]) ? 1 : 0;
		int fp = (!byref && !(f->sret && i == 0) && x64_is_fp(pt)) ? 1 : 0;
		abi->is_fp[i] = (uint8_t)fp;
		abi->byref[i] = (uint8_t)byref;

		if (cc->win64) {
			/* Win64 pairs GPR and XMM slots by positional index 0..3. */
			if (i < 4u) {
				abi->reg[i] = (int8_t)(fp ? cc->xmm_args[i] : cc->gpr_args[i]);
			} else {
				abi->reg[i] = -1;
				abi->stack_off[i] = stk;
				stk += 8u;
			}
		} else {
			if (fp) {
				if (xi < cc->nxmm_args) {
					abi->reg[i] = (int8_t)cc->xmm_args[xi++];
				} else {
					abi->reg[i] = -1;
					abi->stack_off[i] = stk;
					stk += 8u;
				}
			} else {
				if (gi < cc->ngpr_args) {
					abi->reg[i] = (int8_t)cc->gpr_args[gi++];
				} else {
					abi->reg[i] = -1;
					abi->stack_off[i] = stk;
					stk += 8u;
				}
			}
		}
	}
	abi->stack_bytes = stk;
}

/* ---- Symbol, function, static, and instruction builders ---- */

struct x64_fn *x64_fn_add(struct x64_ctx *C, const char *name, uint8_t kind, struct ir_func *ir)
{
	struct x64_image *img = C->img;
	if (img->nfns == img->capfns) {
		uint32_t nc = img->capfns ? img->capfns * 2u : 16u;
		struct x64_fn *nf = arena_alloc(C->a, nc * sizeof *nf);
		if (img->nfns)
			memcpy(nf, img->fns, img->nfns * sizeof *nf);
		img->fns = nf;
		img->capfns = nc;
	}
	struct x64_fn *fn = &img->fns[img->nfns++];
	memset(fn, 0, sizeof *fn);
	fn->name = name;
	fn->kind = kind;
	fn->ir = ir;
	if (ir && (ir->flags & IRF_EXPORT))
		fn->exported = 1;
	return fn;
}

uint32_t x64_sym_add(struct x64_ctx *C, uint8_t kind, uint32_t idx, const char *name)
{
	if (C->nsyms == C->capsyms) {
		uint32_t nc = C->capsyms ? C->capsyms * 2u : 32u;
		struct x64_sym *ns = arena_alloc(C->a, nc * sizeof *ns);
		if (C->nsyms)
			memcpy(ns, C->syms, C->nsyms * sizeof *ns);
		C->syms = ns;
		C->capsyms = nc;
	}
	uint32_t id = C->nsyms++;
	C->syms[id].kind = kind;
	C->syms[id].idx = idx;
	C->syms[id].name = name;
	return id;
}

static struct x64_static *add_static_rec(struct x64_ctx *C, const char *name,
					 uint8_t sect, uint32_t size, uint32_t align,
					 const void *init_bytes, struct ir_static *irs)
{
	struct x64_image *img = C->img;
	if (img->nstatics == img->capstatics) {
		uint32_t nc = img->capstatics ? img->capstatics * 2u : 16u;
		struct x64_static *ns = arena_alloc(C->a, nc * sizeof *ns);
		if (img->nstatics)
			memcpy(ns, img->statics, img->nstatics * sizeof *ns);
		img->statics = ns;
		img->capstatics = nc;
	}
	struct x64_static *st = &img->statics[img->nstatics++];
	memset(st, 0, sizeof *st);
	st->ir = irs;
	st->name = name;
	st->sect = sect;
	st->align = align ? align : 1u;
	st->size = size;
	if (init_bytes && size) {
		st->init = arena_alloc(C->a, size);
		memcpy(st->init, init_bytes, size);
	}
	return st;
}

uint32_t x64_add_rodata(struct x64_ctx *C, const char *name, const void *bytes,
			uint32_t len, uint32_t align)
{
	uint32_t idx = C->img->nstatics;
	add_static_rec(C, name, X64S_RODATA, len, align, bytes, NULL);
	return x64_sym_add(C, X64SYM_STATIC, idx, name);
}

uint32_t x64_add_bss(struct x64_ctx *C, const char *name, uint32_t size, uint32_t align)
{
	uint32_t idx = C->img->nstatics;
	add_static_rec(C, name, X64S_BSS, size, align, NULL, NULL);
	return x64_sym_add(C, X64SYM_STATIC, idx, name);
}

uint32_t x64_get_import_sym(struct x64_ctx *C, const char *name)
{
	struct x64_image *img = C->img;
	for (uint32_t i = 0; i < C->nsyms; i++) {
		if (C->syms[i].kind == X64SYM_IMPORT && C->syms[i].name &&
		    strcmp(C->syms[i].name, name) == 0)
			return i;
	}
	uint32_t imp_idx = img->nimports;
	const char **ni = arena_alloc(C->a, (imp_idx + 1u) * sizeof *ni);
	if (imp_idx)
		memcpy(ni, img->imports, imp_idx * sizeof *ni);
	ni[imp_idx] = name;
	img->imports = ni;
	img->nimports = imp_idx + 1u;
	return x64_sym_add(C, X64SYM_IMPORT, imp_idx, name);
}

uint32_t x64_new_label(struct x64_ctx *C)
{
	struct x64_fn *fn = C->cur;
	uint32_t id = fn->nlabels++;
	/* Reallocate label_at array on growth in chunks of 32. */
	if (id == 0 || (id & 31u) == 0u) {
		uint32_t nc = (id + 32u) & ~31u;
		uint32_t *na = arena_alloc(C->a, nc * sizeof *na);
		if (id)
			memcpy(na, fn->label_at, id * sizeof *na);
		for (uint32_t i = id; i < nc; i++)
			na[i] = UINT32_MAX;
		fn->label_at = na;
	}
	return id;
}

void x64_place_label(struct x64_ctx *C, uint32_t lbl)
{
	struct x64_mi *m = x64_emit(C, XM_LABEL);
	m->target = lbl;
	C->cur->label_at[lbl] = C->cur->nmi - 1u;
}

struct x64_mi *x64_emit(struct x64_ctx *C, uint8_t kind)
{
	struct x64_fn *fn = C->cur;
	if (fn->nmi == fn->capmi) {
		uint32_t nc = fn->capmi ? fn->capmi * 2u : 64u;
		struct x64_mi *nm = arena_alloc(C->a, nc * sizeof *nm);
		if (fn->nmi)
			memcpy(nm, fn->mi, fn->nmi * sizeof *nm);
		fn->mi = nm;
		fn->capmi = nc;
	}
	struct x64_mi *m = &fn->mi[fn->nmi++];
	memset(m, 0, sizeof *m);
	m->kind = kind;
	return m;
}

void x64_em_mov_rr(struct x64_ctx *C, uint8_t sz, uint8_t dst, uint8_t src)
{
	if (dst == src && sz == X64_SZ64)
		return;
	struct x64_mi *m = x64_emit(C, XM_MOV_RR);
	m->sz = sz;
	m->rd = dst;
	m->rs = src;
}

void x64_em_mov_ri(struct x64_ctx *C, uint8_t sz, uint8_t dst, int64_t imm)
{
	if (imm == 0) {
		/* xor r32, r32 zero-extends to 64 bits and is shorter (2-3 bytes). */
		struct x64_mi *m = x64_emit(C, XM_ALU_RR);
		m->aux = X64_ALU_XOR;
		m->sz = X64_SZ32;
		m->rd = dst;
		m->rs = dst;
		return;
	}
	if (sz == X64_SZ64 && (imm < INT32_MIN || imm > INT32_MAX)) {
		if ((uint64_t)imm <= UINT32_MAX) {
			/* mov r32, imm32 zero-extends to 64 bits (5-6 bytes vs 10). */
			struct x64_mi *m = x64_emit(C, XM_MOV_RI32);
			m->sz = X64_SZ32;
			m->rd = dst;
			m->imm = imm;
			return;
		}
		struct x64_mi *m = x64_emit(C, XM_MOV_RI64);
		m->sz = X64_SZ64;
		m->rd = dst;
		m->imm = imm;
		return;
	}
	struct x64_mi *m = x64_emit(C, XM_MOV_RI32);
	m->sz = sz;
	m->rd = dst;
	m->imm = imm;
}

void x64_em_mov_rm(struct x64_ctx *C, uint8_t sz, uint8_t dst, struct x64_mem mem)
{
	struct x64_mi *m = x64_emit(C, XM_MOV_RM);
	m->sz = sz;
	m->rd = dst;
	m->mem = mem;
}

void x64_em_mov_mr(struct x64_ctx *C, uint8_t sz, struct x64_mem mem, uint8_t src)
{
	struct x64_mi *m = x64_emit(C, XM_MOV_MR);
	m->sz = sz;
	m->rs = src;
	m->mem = mem;
}

void x64_em_alu_rr(struct x64_ctx *C, enum x64_alu op, uint8_t sz, uint8_t dst, uint8_t src)
{
	struct x64_mi *m = x64_emit(C, XM_ALU_RR);
	m->aux = (uint8_t)op;
	m->sz = sz;
	m->rd = dst;
	m->rs = src;
}

void x64_em_alu_ri(struct x64_ctx *C, enum x64_alu op, uint8_t sz, uint8_t dst, int32_t imm)
{
	struct x64_mi *m = x64_emit(C, XM_ALU_RI);
	m->aux = (uint8_t)op;
	m->sz = sz;
	m->rd = dst;
	m->imm = imm;
}

void x64_em_alu_mi(struct x64_ctx *C, enum x64_alu op, uint8_t sz, struct x64_mem mem, int32_t imm)
{
	struct x64_mi *m = x64_emit(C, XM_ALU_MI);
	m->aux = (uint8_t)op;
	m->sz = sz;
	m->mem = mem;
	m->imm = imm;
}

void x64_em_lea(struct x64_ctx *C, uint8_t dst, struct x64_mem mem)
{
	struct x64_mi *m = x64_emit(C, XM_LEA);
	m->sz = X64_SZ64;
	m->rd = dst;
	m->mem = mem;
}

void x64_em_lea_sym(struct x64_ctx *C, uint8_t dst, uint32_t sym, int32_t addend)
{
	struct x64_mi *m = x64_emit(C, XM_LEA_SYM);
	m->sz = X64_SZ64;
	m->rd = dst;
	m->target = sym;
	m->imm = addend;
}

void x64_em_jmp(struct x64_ctx *C, uint32_t lbl)
{
	struct x64_mi *m = x64_emit(C, XM_JMP_LBL);
	m->target = lbl;
}

void x64_em_jcc(struct x64_ctx *C, enum x64_cc cc, uint32_t lbl)
{
	struct x64_mi *m = x64_emit(C, XM_JCC_LBL);
	m->cc = (uint8_t)cc;
	m->target = lbl;
}

void x64_em_call_sym(struct x64_ctx *C, uint32_t sym)
{
	struct x64_mi *m = x64_emit(C, XM_CALL_SYM);
	m->target = sym;
}

void x64_em_call_got(struct x64_ctx *C, uint32_t sym)
{
	struct x64_mi *m = x64_emit(C, XM_CALL_GOT);
	m->target = sym;
}

void x64_em_sse_rr(struct x64_ctx *C, enum x64_sse_op op, uint8_t dst, uint8_t src)
{
	struct x64_mi *m = x64_emit(C, XM_SSE_RR);
	m->aux = (uint8_t)op;
	m->rd = dst;
	m->rs = src;
}

void x64_em_sse_rm(struct x64_ctx *C, enum x64_sse_op op, uint8_t dst, struct x64_mem mem)
{
	struct x64_mi *m = x64_emit(C, XM_SSE_RM);
	m->aux = (uint8_t)op;
	m->rd = dst;
	m->mem = mem;
}

void x64_em_sse_mr(struct x64_ctx *C, enum x64_sse_op op, struct x64_mem mem, uint8_t src)
{
	struct x64_mi *m = x64_emit(C, XM_SSE_MR);
	m->aux = (uint8_t)op;
	m->rs = src;
	m->mem = mem;
}

/* ---- Static lowering ---- */

static int is_all_zero(const uint8_t *p, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		if (p[i] != 0u)
			return 0;
	}
	return 1;
}

static void lower_statics(struct x64_ctx *C)
{
	struct ir_program *ir = C->ir;
	C->st_sym = arena_alloc(C->a, (ir->nstatics ? ir->nstatics : 1u) * sizeof *C->st_sym);

	for (uint32_t i = 0; i < ir->nstatics; i++) {
		struct ir_static *s = ir->statics[i];
		uint32_t sz = s->blob ? s->blob_len : x64_type_size(s->ty);
		uint32_t al = s->align ? (uint32_t)s->align : x64_type_align(s->ty);
		uint8_t *buf = NULL;
		uint8_t sect;

		if (s->blob && s->blob_len) {
			buf = arena_alloc(C->a, s->blob_len);
			memcpy(buf, s->blob, s->blob_len);
			sz = s->blob_len;
		} else if (s->init && sz) {
			buf = arena_alloc(C->a, sz);
			memset(buf, 0, sz);
			long n = comptime_to_bytes(s->init, s->ty, buf, sz);
			/* what comptime's layout does not take (a Critical<T>'s or an
			 * Atomic's value), as the part backends lay it out */
			if (n < 0) {
				memset(buf, 0, sz);
				if (type_layout(s->ty) != 0 || s->ty->size > sz || thumb_lay(s->init, s->ty, buf) != 0) {
					error_at(s->sp, "the initial value of static %s cannot be laid out by the "
						 "x86-64 backend", s->name ? s->name : "<static>");
					memset(buf, 0, sz);
				}
			}
		}

		/* by the IR's space, as the part backends place statics: a RAM
		 * static need not be `var` (Critical<T>, Atomic<T>, Pool) */
		if (s->space != IRS_RAM) {
			sect = X64S_RODATA;
			if (!buf && sz) {
				buf = arena_alloc(C->a, sz);
				memset(buf, 0, sz);
			}
		} else if (buf && !is_all_zero(buf, sz)) {
			sect = X64S_DATA;
		} else {
			sect = X64S_BSS;
			buf = NULL;
		}

		uint32_t st_idx = C->img->nstatics;
		add_static_rec(C, s->name ? s->name : "<static>", sect, sz, al, buf, s);
		C->st_sym[i] = x64_sym_add(C, X64SYM_STATIC, st_idx, s->name);
	}
}

/* ---- Main build driver ---- */

struct x64_image *x64_build(struct ir_program *ir, const struct host_manifest *hm, unsigned flags)
{
	if (!ir)
		return NULL;

	struct x64_image *img = calloc(1, sizeof *img);
	if (!img)
		return NULL;
	arena_init(&img->a, 0);
	img->hm = hm;
	img->flags = flags;
	img->win64 = (hm && hm->abi == HOST_ABI_WIN64) ? 1u : 0u;
	if (ir->ds_region != NULL)
		img->has_data_stacks = 1u;

	struct x64_ctx C;
	memset(&C, 0, sizeof C);
	C.a = &img->a;
	C.ir = ir;
	C.img = img;
	C.start_sym = UINT32_MAX;
	C.trap_sym = UINT32_MAX;
	C.trap_msg_sym = UINT32_MAX;
	C.ds_base_sym = UINT32_MAX;
	C.f32_neg_sym = UINT32_MAX;
	C.f64_neg_sym = UINT32_MAX;
	C.cpu_sym = UINT32_MAX;
	init_cc_info(&C.abi_info, img->win64);

	/* Lower IR statics into .rodata/.data/.bss. */
	lower_statics(&C);

	/* Allocate .bss pointer for data-stack reservation only when used. */
	if (img->has_data_stacks)
		C.ds_base_sym = x64_add_bss(&C, "__mote_ds_base", 8u, 8u);

	/* Compute ABI and register symbols for all IR functions. */
	uint32_t nf = ir->nfuncs;
	C.fn_abi = arena_alloc(C.a, (nf ? nf : 1u) * sizeof *C.fn_abi);
	C.fn_sym = arena_alloc(C.a, (nf ? nf : 1u) * sizeof *C.fn_sym);

	struct ir_func *main_fn = NULL;
	uint32_t main_sym = UINT32_MAX;

	/* Reserve _start slot first so it sits at text_vaddr (clean entry). */
	if (!(flags & X64_F_SHARED)) {
		uint32_t sidx = img->nfns;
		x64_fn_add(&C, "_start", X64F_START, NULL);
		C.start_sym = x64_sym_add(&C, X64SYM_FN, sidx, "_start");
	}

	int has_extern = 0;
	for (uint32_t i = 0; i < nf; i++) {
		struct ir_func *f = ir->funcs[i];
		f->mark = i;
		compute_fn_abi(&C.abi_info, f, &C.fn_abi[i]);

		if (f->flags & IRF_EXTERN) {
			has_extern = 1;
			/* its C name, as the AArch64 backend's (docs/host.md §19.3) */
			C.fn_sym[i] = x64_get_import_sym(&C, f->decl && f->decl->name ? f->decl->name : f->name);
		} else if (f->nblocks == 0 && f->name && strncmp(f->name, "sys_", 4) == 0) {
			/* Pure syscall intrinsic stub — lowered inline, no body emitted. */
			C.fn_sym[i] = UINT32_MAX;
		} else {
			uint32_t fidx = img->nfns;
			x64_fn_add(&C, f->name ? f->name : "<fn>", X64F_FUNC, f);
			C.fn_sym[i] = x64_sym_add(&C, X64SYM_FN, fidx, f->name);
			if ((f->flags & IRF_MAIN) ||
			    (!main_fn && f->name && strcmp(f->name, "main") == 0)) {
				main_fn = f;
				main_sym = C.fn_sym[i];
			}
		}
	}

	/* DT_NEEDED: the manifest's list, [c] shared's and the C library
	 * (docs/host.md §19.1), else libc.so.6, for a dynamic build that imports. */
	if (has_extern && (flags & (X64_F_DYNAMIC | X64_F_SHARED)) && img->nneeded == 0) {
		uint32_t nn = hm->nneeded ? hm->nneeded : 1u;
		const char **nd = arena_alloc(C.a, nn * sizeof *nd);
		for (uint32_t k = 0; k < hm->nneeded; k++)
			nd[k] = hm->needed[k];
		if (!hm->nneeded)
			nd[0] = "libc.so.6";
		img->needed = nd;
		img->nneeded = nn;
	}

	/* Emit _start before user functions (populates img->fns[0]). */
	if (C.start_sym != UINT32_MAX) {
		int main_ret_int = (main_fn && main_fn->ret &&
				    main_fn->ret->kind == TY_INT) ? 1 : 0;
		x64_emit_start(&C, main_sym, main_ret_int);
	}

	/* Compile every non-extern IR function. */
	arena tmp;
	arena_init(&tmp, 0);
	for (uint32_t i = 0; i < img->nfns; i++) {
		struct x64_fn *fn = &img->fns[i];
		if (fn->kind != X64F_FUNC || !fn->ir)
			continue;
		arena_reset(&tmp);
		if (x64_compile_func(&C, fn->ir, fn, &tmp) != 0) {
			arena_free(&tmp);
			x64_free(img);
			return NULL;
		}
	}
	arena_free(&tmp);

	/* Emit lazily referenced runtime helpers (e.g. __mote_trap). */
	x64_emit_runtime(&C);

	/* Relax branches, compute ELF64 layout, encode bytes, package ELF64. */
	if (x64_link_and_emit(&C) != 0) {
		x64_free(img);
		return NULL;
	}

	return img;
}

void x64_free(struct x64_image *img)
{
	if (!img)
		return;
	arena_free(&img->a);
	free(img);
}

int x64_write_fp(const struct x64_image *img, FILE *fp)
{
	if (!img || !fp)
		return -1;
	return elf64_write_fp(&img->elf, fp);
}

int x64_write_file(const struct x64_image *img, const char *path)
{
	if (!img || !path)
		return -1;
	FILE *fp = fopen(path, "wb");
	if (!fp)
		return -1;
	int rc = elf64_write_fp(&img->elf, fp);
	if (fclose(fp) != 0)
		rc = -1;
	return rc;
}

void x64_print_asm(const struct x64_image *img, FILE *out)
{
	if (!img || !out)
		return;
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct x64_fn *fn = &img->fns[i];
		fprintf(out, "%016" PRIx64 " <%s>:\n", fn->vaddr, fn->name ? fn->name : "<fn>");
		uint32_t off = 0;
		while (off < fn->size) {
			const uint8_t *p = img->text + fn->text_off + off;
			uint64_t pc = fn->vaddr + off;
			char line[128];
			size_t n = x64_disasm(p, fn->size - off, pc, line, sizeof line);
			if (n == 0)
				n = 1;
			fprintf(out, "  %8" PRIx64 ":  ", pc);
			for (size_t k = 0; k < n && k < 10; k++)
				fprintf(out, "%02x ", p[k]);
			for (size_t k = n; k < 10; k++)
				fputs("   ", out);
			fprintf(out, "%s\n", line);
			off += (uint32_t)n;
		}
		fputc('\n', out);
	}
}

void x64_print_size(const struct x64_image *img, FILE *out)
{
	if (!img || !out)
		return;
	fprintf(out, "x86-64 (%s) ELF64: %zu bytes total\n",
		img->win64 ? "Win64" : "SysV64", img->elf.size);
	fprintf(out, "  .text   %6" PRIu64 " B @ 0x%" PRIx64 "\n",
		img->text_size, img->text_vaddr);
	if (img->rodata_size)
		fprintf(out, "  .rodata %6" PRIu64 " B @ 0x%" PRIx64 "\n",
			img->rodata_size, img->rodata_vaddr);
	if (img->nimports)
		fprintf(out, "  .got    %6u B @ 0x%" PRIx64 " (%u imports)\n",
			img->nimports * 8u, img->got_vaddr, img->nimports);
	if (img->data_size)
		fprintf(out, "  .data   %6" PRIu64 " B @ 0x%" PRIx64 "\n",
			img->data_size, img->data_vaddr);
	if (img->bss_size)
		fprintf(out, "  .bss    %6" PRIu64 " B @ 0x%" PRIx64 "\n",
			img->bss_size, img->bss_vaddr);
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct x64_fn *fn = &img->fns[i];
		fprintf(out, "  fn %-24s %5u B (frame %u B, spill %u B)\n",
			fn->name ? fn->name : "<fn>", fn->size, fn->frame_size, fn->spill_bytes);
	}
}
