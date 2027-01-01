/* The x86-64 backend's driver (Phase 4, task 69; docs/x64.md): value
 * classes, symbols, the machine-instruction emitters, the System V AMD64
 * convention, the statics, each function's frame, prologue and epilogue,
 * and x64_build. It mirrors a64.c. */

#include "x64_impl.h"
#include "comptime.h"
#include "diag.h"
#include "opt_speed.h"
#include "pe.h"
#include "thumb.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* The prologue instruction just emitted as an unwind operation of fn
 * (docs/windows.md §3.3; only a PE image reads them). */
static void uw_note(struct x64_fn *fn, uint8_t kind, uint8_t reg, uint32_t size)
{
	if (fn->nuw >= X64_UW_MAX)
		return;
	fn->uw_kind[fn->nuw] = kind;
	fn->uw_reg[fn->nuw] = reg;
	fn->uw_size[fn->nuw] = size;
	fn->uw_mi[fn->nuw] = fn->nmi - 1u;
	fn->nuw++;
}

/* ---- Alignment and value classes ---------------------------------------- */

uint32_t x64_align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1u) / a * a : v;
}

uint64_t x64_align_up64(uint64_t v, uint64_t a)
{
	return a > 1 ? (v + a - 1u) / a * a : v;
}

int x64_is_float(const struct type *t)
{
	return t && t->kind == TY_FLOAT;
}

int x64_is_fat(const struct type *t)
{
	if (!t)
		return 0;
	if (t->kind == TY_OPAQUE && t->name && !strcmp(t->name, "Str"))
		return 1;
	return t->kind == TY_REF && t->a && t->a->kind == TY_ARRAY && t->a->sub != ARR_FIXED &&
	       t->a->sub != ARR_CAP;
}

int x64_is_signed(const struct type *t)
{
	if (t && t->kind == TY_BITS)
		t = t->a;
	if (!t)
		return 0;
	if (t->kind == TY_INT)
		return (t->flags & INT_SIGNED) != 0;
	return t->kind == TY_FLOAT;
}

int x64_is_endian_be(const struct type *t)
{
	if (t && t->kind == TY_BITS)
		t = t->a;
	if (!t || t->kind != TY_INT || !(t->flags & INT_ENDIAN) || !t->name)
		return 0;
	size_t n = strlen(t->name);
	return n >= 2 && !strcmp(t->name + n - 2, "be");
}

uint32_t x64_scalar_size(const struct type *t)
{
	if (!t)
		return 8;
	switch (t->kind) {
	case TY_UNIT:
	case TY_NEVER:
		return 0;
	case TY_SIMD:
		return type_layout((struct type *)t) == 0 ? t->size : 16;
	case TY_BOOL:
		return 1;
	case TY_HANDLE:
		return 2;
	case TY_INT:
		return t->bits ? (uint32_t)((t->bits + 7u) / 8u) : 8u;
	case TY_INTLIT:
		return 8;
	case TY_FLOAT:
		return t->bits == 32 ? 4u : 8u;
	case TY_BITS:
		return x64_scalar_size(t->a);
	case TY_UNITQ:
		if (t->name && !strcmp(t->name, "Duration"))
			return 8;
		if (t->name && !strcmp(t->name, "Voltage"))
			return 2;
		return 4;
	case TY_PTR:
	case TY_FN:
		return 8;
	case TY_REF:
		/* a link into a pool is its slot number, not an address */
		if (t->b && type_layout((struct type *)t) == 0)
			return t->size;
		return x64_is_fat(t) ? 16u : 8u;
	case TY_OPAQUE:
		if (t->name && !strcmp(t->name, "Str"))
			return 16;
		if (t->name && !strcmp(t->name, "Critical"))
			return 4;
		return 8;
	default:
		if (t->laid == 2 && t->size <= 16)
			return t->size;
		return 8;
	}
}

enum x64_rclass x64_reg_class(const struct type *t)
{
	if (!t)
		return X64C_GPR;
	if (t->kind == TY_UNIT || t->kind == TY_NEVER)
		return X64C_NONE;
	if (t->kind == TY_FLOAT)
		return t->bits == 32 ? X64C_F32 : X64C_F64;
	if (t->kind == TY_SIMD)
		return type_layout((struct type *)t) == 0 && t->size == 32 ? X64C_V256 : X64C_V128;
	if (x64_is_fat(t))
		return X64C_PAIR;
	return X64C_GPR;
}

int x64_is_fp(const struct type *t)
{
	return t && (t->kind == TY_FLOAT || t->kind == TY_SIMD);
}

/* ---- Symbols, functions, data, imports ----------------------------------- */

uint32_t x64_add_sym(struct x64_ctx *C, uint8_t kind, uint32_t idx)
{
	if (C->nsyms == C->capsyms) {
		uint32_t cap = C->capsyms ? C->capsyms * 2u : 64u;
		struct x64_sym *ns = arena_alloc(C->a, cap * sizeof *ns);
		if (C->nsyms)
			memcpy(ns, C->syms, C->nsyms * sizeof *ns);
		C->syms = ns;
		C->capsyms = cap;
	}
	C->syms[C->nsyms] = (struct x64_sym){kind, idx};
	return C->nsyms++;
}

struct x64_fn *x64_new_fn(struct x64_ctx *C, const char *name, struct ir_func *ir, uint32_t *idx)
{
	if (C->nfns == C->capfns) {
		uint32_t cap = C->capfns ? C->capfns * 2u : 32u;
		struct x64_fn *nf = arena_alloc(C->a, cap * sizeof *nf);
		if (C->nfns)
			memcpy(nf, C->fns, C->nfns * sizeof *nf);
		/* the current function moves with the table */
		if (C->cur)
			C->cur = nf + (C->cur - C->fns);
		C->fns = nf;
		C->capfns = cap;
	}
	uint32_t i = C->nfns++;
	struct x64_fn *fn = &C->fns[i];
	memset(fn, 0, sizeof *fn);
	fn->name = name;
	fn->ir = ir;
	if (idx)
		*idx = i;
	return fn;
}

uint32_t x64_add_rodata(struct x64_ctx *C, const void *bytes, uint32_t len, uint32_t align)
{
	uint32_t off = x64_align_up(C->extra_ro_len, align ? align : 1u);
	uint32_t need = off + len;
	if (need > C->extra_ro_cap) {
		uint32_t cap = C->extra_ro_cap ? C->extra_ro_cap * 2u : 256u;
		while (cap < need)
			cap *= 2u;
		uint8_t *nb = arena_alloc(C->a, cap);
		memset(nb, 0, cap);
		if (C->extra_ro_len)
			memcpy(nb, C->extra_ro, C->extra_ro_len);
		C->extra_ro = nb;
		C->extra_ro_cap = cap;
	}
	if (len && bytes)
		memcpy(C->extra_ro + off, bytes, len);
	C->extra_ro_len = need;
	return x64_add_sym(C, X64SYM_RODATA, off);
}

uint32_t x64_add_bss(struct x64_ctx *C, uint32_t size, uint32_t align)
{
	uint32_t off = x64_align_up(C->extra_bss_len, align ? align : 8u);
	C->extra_bss_len = off + size;
	return x64_add_sym(C, X64SYM_BSS, off);
}

uint32_t x64_add_import(struct x64_ctx *C, const char *name, const char *lib)
{
	for (uint32_t i = 0; i < C->nimports; i++)
		if (!strcmp(C->imports[i].name, name))
			return C->imports[i].got_sym;
	if (C->nimports == C->capimports) {
		uint32_t cap = C->capimports ? C->capimports * 2u : 16u;
		struct x64_import *ni = arena_alloc(C->a, cap * sizeof *ni);
		if (C->nimports)
			memcpy(ni, C->imports, C->nimports * sizeof *ni);
		C->imports = ni;
		C->capimports = cap;
	}
	uint32_t i = C->nimports++;
	C->imports[i].name = name;
	C->imports[i].lib = lib && *lib ? lib : "libc.so.6";
	int have = 0;
	for (uint32_t k = 0; k < C->nneeded; k++)
		have |= !strcmp(C->needed[k], C->imports[i].lib);
	if (!have) {
		if (C->nneeded == C->capneeded) {
			uint32_t cap = C->capneeded ? C->capneeded * 2u : 8u;
			const char **nn = arena_alloc(C->a, cap * sizeof *nn);
			if (C->nneeded)
				memcpy(nn, C->needed, C->nneeded * sizeof *nn);
			C->needed = nn;
			C->capneeded = cap;
		}
		C->needed[C->nneeded++] = C->imports[i].lib;
	}
	C->imports[i].got_sym = x64_add_sym(C, X64SYM_GOT, i);
	return C->imports[i].got_sym;
}

uint32_t x64_need_helper(struct x64_ctx *C, enum x64_helper h)
{
	assert(h < X64H__COUNT);
	if (C->helper_sym[h] == UINT32_MAX)
		C->helper_sym[h] = x64_add_sym(C, X64SYM_FUNC, UINT32_MAX);
	C->helper_used[h] = 1;
	return C->helper_sym[h];
}

/* ---- Machine instructions -------------------------------------------------- */

struct x64_mi *x64_emit(struct x64_ctx *C, uint8_t kind)
{
	struct x64_fn *fn = C->cur;
	if (fn->nmi == fn->capmi) {
		uint32_t cap = fn->capmi ? fn->capmi * 2u : 64u;
		struct x64_mi *nm = arena_alloc(C->a, cap * sizeof *nm);
		if (fn->nmi)
			memcpy(nm, fn->mi, fn->nmi * sizeof *nm);
		fn->mi = nm;
		fn->capmi = cap;
	}
	struct x64_mi *m = &fn->mi[fn->nmi++];
	memset(m, 0, sizeof *m);
	m->kind = kind;
	return m;
}

uint32_t x64_new_label(struct x64_ctx *C)
{
	struct x64_fn *fn = C->cur;
	if (fn->nlabels == fn->caplabels) {
		uint32_t cap = fn->caplabels ? fn->caplabels * 2u : 32u;
		uint32_t *nl = arena_alloc(C->a, cap * sizeof *nl);
		if (fn->nlabels)
			memcpy(nl, fn->label_mi, fn->nlabels * sizeof *nl);
		fn->label_mi = nl;
		fn->caplabels = cap;
	}
	fn->label_mi[fn->nlabels] = UINT32_MAX;
	return fn->nlabels++;
}

void x64_place_label(struct x64_ctx *C, uint32_t lbl)
{
	assert(lbl < C->cur->nlabels);
	C->cur->label_mi[lbl] = C->cur->nmi;
	x64_emit(C, XM_LABEL)->target = lbl;
}

void x64_mark_line(struct x64_ctx *C, span sp)
{
	struct x64_fn *fn = C->cur;
	if (!sp.end && !sp.start && !sp.file)
		return;
	if (fn->nlines && fn->lines[fn->nlines - 1].mi == fn->nmi) {
		fn->lines[fn->nlines - 1].sp = sp;
		return;
	}
	if (fn->nlines == fn->caplines) {
		uint32_t cap = fn->caplines ? fn->caplines * 2u : 32u;
		struct x64_line_mark *nl = arena_alloc(C->a, cap * sizeof *nl);
		if (fn->nlines)
			memcpy(nl, fn->lines, fn->nlines * sizeof *nl);
		fn->lines = nl;
		fn->caplines = cap;
	}
	fn->lines[fn->nlines++] = (struct x64_line_mark){fn->nmi, sp};
}

void x64_mark_trap(struct x64_ctx *C, int reason, span sp)
{
	struct x64_fn *fn = C->cur;
	if (fn->ntraps == fn->captraps) {
		uint32_t cap = fn->captraps ? fn->captraps * 2u : 16u;
		struct x64_trap_mark *nt = arena_alloc(C->a, cap * sizeof *nt);
		if (fn->ntraps)
			memcpy(nt, fn->traps, fn->ntraps * sizeof *nt);
		fn->traps = nt;
		fn->captraps = cap;
	}
	/* the call that follows is the site */
	fn->traps[fn->ntraps++] = (struct x64_trap_mark){fn->nmi, (uint8_t)reason, sp};
}

void x64_em_mov_rr(struct x64_ctx *C, uint8_t sz, uint8_t dst, uint8_t src)
{
	if (sz < X64_SZ32)
		sz = X64_SZ32;
	if (dst == src && sz == X64_SZ64)
		return;
	struct x64_mi *m = x64_emit(C, XM_MOV_RR);
	m->sz = sz;
	m->rd = dst;
	m->rs = src;
}

void x64_em_mov_ri(struct x64_ctx *C, uint8_t sz, uint8_t dst, int64_t imm)
{
	struct x64_mi *m = x64_emit(C, XM_MOV_RI);
	m->sz = sz == X64_SZ64 ? X64_SZ64 : X64_SZ32;
	m->rd = dst;
	m->imm = sz == X64_SZ64 ? imm : (int64_t)(uint32_t)imm;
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

void x64_em_load(struct x64_ctx *C, uint32_t size, int sgn, uint8_t dst, struct x64_mem mem)
{
	if (size == 1 || size == 2) {
		struct x64_mi *m = x64_emit(C, sgn ? XM_MOVSX_RM : XM_MOVZX_RM);
		m->sz = X64_SZ32;
		m->aux = (uint8_t)size;
		m->rd = dst;
		m->mem = mem;
		return;
	}
	x64_em_mov_rm(C, size >= 8 ? X64_SZ64 : X64_SZ32, dst, mem);
}

void x64_em_store(struct x64_ctx *C, uint32_t size, struct x64_mem mem, uint8_t src)
{
	x64_em_mov_mr(C, size >= 8 ? X64_SZ64 : size == 4 ? X64_SZ32 : size == 2 ? X64_SZ16 : X64_SZ8,
		      mem, src);
}

void x64_em_alu_rr(struct x64_ctx *C, enum x64_alu op, uint8_t sz, uint8_t dst, uint8_t src)
{
	struct x64_mi *m = x64_emit(C, XM_ALU_RR);
	m->aux = (uint8_t)op;
	m->sz = sz < X64_SZ32 ? X64_SZ32 : sz;
	m->rd = dst;
	m->rs = src;
}

static int fits_i32(int64_t v)
{
	return v >= INT32_MIN && v <= INT32_MAX;
}

void x64_em_alu_ri(struct x64_ctx *C, enum x64_alu op, uint8_t sz, uint8_t dst, int64_t imm)
{
	if (sz < X64_SZ32)
		sz = X64_SZ32;
	if (op == X64_ALU_CMP && imm == 0) {
		x64_em_test_rr(C, sz, dst, dst);
		return;
	}
	if (sz == X64_SZ64 && !fits_i32(imm)) {
		x64_em_mov_ri(C, X64_SZ64, X64_SCR4, imm);
		x64_em_alu_rr(C, op, sz, dst, X64_SCR4);
		return;
	}
	struct x64_mi *m = x64_emit(C, XM_ALU_RI);
	m->aux = (uint8_t)op;
	m->sz = sz;
	m->rd = dst;
	m->imm = (int32_t)imm;
}

void x64_em_alu_mi(struct x64_ctx *C, enum x64_alu op, uint8_t sz, struct x64_mem mem, int32_t imm)
{
	struct x64_mi *m = x64_emit(C, XM_ALU_MI);
	m->aux = (uint8_t)op;
	m->sz = sz;
	m->mem = mem;
	m->imm = imm;
}

void x64_em_alu_rm(struct x64_ctx *C, enum x64_alu op, uint8_t sz, uint8_t dst, struct x64_mem mem)
{
	struct x64_mi *m = x64_emit(C, XM_ALU_RM);
	m->aux = (uint8_t)op;
	m->sz = sz;
	m->rd = dst;
	m->mem = mem;
}

void x64_em_shift_ri(struct x64_ctx *C, enum x64_shift op, uint8_t sz, uint8_t dst, uint8_t k)
{
	struct x64_mi *m = x64_emit(C, XM_SHIFT_RI);
	m->aux = (uint8_t)op;
	m->sz = sz < X64_SZ32 ? X64_SZ32 : sz;
	m->rd = dst;
	m->imm = k;
}

void x64_em_unary(struct x64_ctx *C, enum x64_unary op, uint8_t sz, uint8_t reg)
{
	struct x64_mi *m = x64_emit(C, XM_UNARY_R);
	m->aux = (uint8_t)op;
	m->sz = sz < X64_SZ32 ? X64_SZ32 : sz;
	m->rd = reg;
}

void x64_em_test_rr(struct x64_ctx *C, uint8_t sz, uint8_t a, uint8_t b)
{
	struct x64_mi *m = x64_emit(C, XM_TEST_RR);
	m->sz = sz < X64_SZ32 ? X64_SZ32 : sz;
	m->rd = a;
	m->rs = b;
}

void x64_em_movzx(struct x64_ctx *C, uint8_t dsz, uint8_t ssz, uint8_t dst, uint8_t src)
{
	struct x64_mi *m = x64_emit(C, XM_MOVZX_RR);
	m->sz = dsz;
	m->aux = ssz;
	m->rd = dst;
	m->rs = src;
}

void x64_em_movsx(struct x64_ctx *C, uint8_t dsz, uint8_t ssz, uint8_t dst, uint8_t src)
{
	if (ssz == X64_SZ32) {
		struct x64_mi *m = x64_emit(C, XM_MOVSXD_RR);
		m->rd = dst;
		m->rs = src;
		return;
	}
	struct x64_mi *m = x64_emit(C, XM_MOVSX_RR);
	m->sz = dsz;
	m->aux = ssz;
	m->rd = dst;
	m->rs = src;
}

void x64_em_setcc(struct x64_ctx *C, enum x64_cc cc, uint8_t dst)
{
	struct x64_mi *m = x64_emit(C, XM_SETCC);
	m->cc = (uint8_t)cc;
	m->rd = dst;
	x64_em_movzx(C, X64_SZ32, X64_SZ8, dst, dst);
}

void x64_em_lea(struct x64_ctx *C, uint8_t dst, struct x64_mem mem)
{
	struct x64_mi *m = x64_emit(C, XM_LEA);
	m->sz = X64_SZ64;
	m->rd = dst;
	m->mem = mem;
}

void x64_em_add_imm(struct x64_ctx *C, uint8_t dst, uint8_t src, int64_t imm)
{
	if (imm == 0) {
		x64_em_mov_rr(C, X64_SZ64, dst, src);
		return;
	}
	if (fits_i32(imm)) {
		x64_em_lea(C, dst, x64_mem_disp(src, (int32_t)imm));
		return;
	}
	x64_em_mov_ri(C, X64_SZ64, X64_SCR4, imm);
	x64_em_lea(C, dst, x64_mem_sib(src, X64_SCR4, 1, 0));
}

void x64_em_lea_sym(struct x64_ctx *C, uint8_t dst, uint32_t sym, int32_t addend)
{
	struct x64_mi *m = x64_emit(C, XM_LEA_SYM);
	m->rd = dst;
	m->target = sym;
	m->imm = addend;
}

void x64_em_load_sym(struct x64_ctx *C, uint8_t sz, uint8_t dst, uint32_t sym, int32_t addend)
{
	struct x64_mi *m = x64_emit(C, XM_LOAD_SYM);
	m->sz = sz;
	m->rd = dst;
	m->target = sym;
	m->imm = addend;
}

void x64_em_store_sym(struct x64_ctx *C, uint8_t sz, uint32_t sym, int32_t addend, uint8_t src)
{
	struct x64_mi *m = x64_emit(C, XM_STORE_SYM);
	m->sz = sz;
	m->rs = src;
	m->target = sym;
	m->imm = addend;
}

void x64_em_jmp(struct x64_ctx *C, uint32_t lbl)
{
	x64_emit(C, XM_JMP_LBL)->target = lbl;
}

void x64_em_jcc(struct x64_ctx *C, enum x64_cc cc, uint32_t lbl)
{
	struct x64_mi *m = x64_emit(C, XM_JCC_LBL);
	m->cc = (uint8_t)cc;
	m->target = lbl;
}

void x64_em_call_sym(struct x64_ctx *C, uint32_t sym)
{
	x64_emit(C, XM_CALL_SYM)->target = sym;
}

void x64_em_call_got(struct x64_ctx *C, uint32_t sym)
{
	x64_emit(C, XM_CALL_GOT)->target = sym;
}

void x64_em_push(struct x64_ctx *C, uint8_t r)
{
	x64_emit(C, XM_PUSH_R)->rd = r;
}

void x64_em_pop(struct x64_ctx *C, uint8_t r)
{
	x64_emit(C, XM_POP_R)->rd = r;
}

void x64_em_syscall(struct x64_ctx *C, uint32_t nr)
{
	if (x64_win(C)) {   /* the runtime's primitive over kernel32 (docs/windows.md §4.1) */
		x64_win_os_call(C, nr);
		return;
	}
	x64_em_mov_ri(C, X64_SZ32, X64_RAX, nr);
	x64_emit(C, XM_SYSCALL);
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

void x64_em_movd_xr(struct x64_ctx *C, uint8_t sz, uint8_t xmm, uint8_t gpr)
{
	struct x64_mi *m = x64_emit(C, XM_MOVD_XR);
	m->sz = sz;
	m->rd = xmm;
	m->rs = gpr;
}

void x64_em_movd_rx(struct x64_ctx *C, uint8_t sz, uint8_t gpr, uint8_t xmm)
{
	struct x64_mi *m = x64_emit(C, XM_MOVD_RX);
	m->sz = sz;
	m->rd = gpr;
	m->rs = xmm;
}

void x64_em_raw(struct x64_ctx *C, const uint8_t *bytes, size_t len)
{
	while (len) {
		size_t k = len < 8 ? len : 8;
		struct x64_mi *m = x64_emit(C, XM_RAW);
		m->sz = (uint8_t)k;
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
	/* movaps: the whole register, whatever the kind (no partial merge) */
	x64_em_sse_rr(C, X64_SSE_MOVAPS, dst, src);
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

/* ---- System V AMD64 ---------------------------------------------------------- */

static const uint8_t arg_gprs[6] = {X64_RDI, X64_RSI, X64_RDX, X64_RCX, X64_R8, X64_R9};

/* A Gyr function's convention: System V's registers and stack; an
 * aggregate of at most 16 bytes is returned in rax (and rdx), and a byval
 * one of at most 16 bytes passed in one or two GPRs, as System V's INTEGER
 * class; a larger byval aggregate is passed as the address of the caller's
 * copy (docs/x64.md §3), and a larger result through the address in rdi. */
void x64_compute_abi(const struct x64_ctx *C, const struct ir_func *f, struct x64_abi *a)
{
	if (x64_win(C) && (f->flags & IRF_EXTERN)) {   /* Windows's C functions (docs/windows.md §2.1) */
		x64_win_compute_abi(f, a);
		return;
	}
	memset(a, 0, sizeof *a);
	a->np = f->nparams;
	for (uint32_t i = 0; i < IR_MAX_ARGS + 1; i++)
		a->reg[i] = -1;

	uint32_t ngpr = 0, nxmm = 0, stk = 0;
	if (f->sret) {
		struct type *rt = f->ret;
		uint32_t rsz = rt && type_layout(rt) == 0 ? rt->size : 0;
		a->ret_size = rsz;
		if (rsz <= 16u) {
			a->ret_agg = 1;
			a->ret_cls = rsz > 8u ? X64C_PAIR : rsz ? X64C_GPR : X64C_NONE;
		} else {
			a->ret_mem = 1;
			a->ret_cls = X64C_NONE;
		}
		if (a->np > 0) {
			a->cls[0] = X64C_GPR;
			a->nwords[0] = a->ret_mem;
			if (a->ret_mem)
				a->reg[0] = (int8_t)arg_gprs[ngpr++];
		}
	} else {
		a->ret_cls = (uint8_t)x64_reg_class(f->ret);
	}

	for (uint32_t j = f->sret ? 1u : 0u; j < a->np && j <= IR_MAX_ARGS; j++) {
		struct type *pt = j < f->nregs ? f->regs[j].ty : NULL;
		if (f->byval && f->byval[j]) {
			struct type *agg = pt && pt->kind == TY_REF ? pt->a : pt;
			uint32_t sz = agg && type_layout(agg) == 0 ? agg->size : 8u;
			a->byval[j] = 1;
			a->size[j] = sz;
			a->cls[j] = X64C_GPR;
			if (sz == 0)
				continue;
			if (sz <= 16u) {
				uint32_t nw = (sz + 7u) / 8u;
				a->nwords[j] = (uint8_t)nw;
				if (ngpr + nw <= 6u) {
					a->reg[j] = (int8_t)arg_gprs[ngpr];
					a->reg2[j] = nw == 2 ? arg_gprs[ngpr + 1] : 0;
					ngpr += nw;
				} else {
					a->stk_off[j] = stk;
					stk += nw * 8u;
				}
			} else {
				a->byref[j] = 1;
				a->nwords[j] = 1;
				if (ngpr < 6u) {
					a->reg[j] = (int8_t)arg_gprs[ngpr++];
				} else {
					a->stk_off[j] = stk;
					stk += 8u;
				}
			}
			continue;
		}
		enum x64_rclass cls = x64_reg_class(pt);
		a->cls[j] = (uint8_t)cls;
		if (cls == X64C_NONE)
			continue;
		if (cls == X64C_F32 || cls == X64C_F64 || cls == X64C_V128 || cls == X64C_V256) {
			uint32_t sz = cls == X64C_V256 ? 32u : cls == X64C_V128 ? 16u : 8u;
			a->nwords[j] = 1;
			if (nxmm < 8u) {
				a->reg[j] = (int8_t)nxmm++;
			} else {
				stk = x64_align_up(stk, sz);
				a->stk_off[j] = stk;
				stk += sz;
			}
			continue;
		}
		if (cls == X64C_PAIR) {
			a->nwords[j] = 2;
			if (ngpr + 2u <= 6u) {
				a->reg[j] = (int8_t)arg_gprs[ngpr];
				a->reg2[j] = arg_gprs[ngpr + 1];
				ngpr += 2u;
			} else {
				a->stk_off[j] = stk;
				stk += 16u;
			}
			continue;
		}
		a->nwords[j] = 1;
		if (ngpr < 6u) {
			a->reg[j] = (int8_t)arg_gprs[ngpr++];
		} else {
			a->stk_off[j] = stk;
			stk += 8u;
		}
	}
	a->stack_args = x64_align_up(stk, 16u);
}

/* ---- Statics ------------------------------------------------------------------- */

static void place_statics(struct x64_ctx *C)
{
	struct ir_program *ir = C->ir;
	C->nstatic_ids = ir->nstatic_ids + 1;
	C->static_of_id = arena_alloc(C->a, C->nstatic_ids * sizeof *C->static_of_id);
	C->tls_off_of_id = arena_alloc(C->a, C->nstatic_ids * sizeof *C->tls_off_of_id);
	C->tls_prog_of_id = arena_alloc(C->a, C->nstatic_ids);
	for (uint32_t i = 0; i < C->nstatic_ids; i++) {
		C->static_of_id[i] = UINT32_MAX;
		C->tls_off_of_id[i] = UINT32_MAX;
		C->tls_prog_of_id[i] = 0;
	}
	uint32_t tcap[1 + X64_MAX_THREADS] = {0};
	for (uint32_t k = 0; k <= X64_MAX_THREADS; k++)
		C->tls_size[k] = X64_THREAD_HEADER;
	if (!ir->nstatics)
		return;
	C->statics = arena_alloc(C->a, ir->nstatics * sizeof *C->statics);
	C->static_sym = arena_alloc(C->a, ir->nstatics * sizeof *C->static_sym);
	C->capstatics = ir->nstatics;

	for (uint32_t i = 0; i < ir->nstatics; i++) {
		struct ir_static *s = ir->statics[i];
		uint32_t sz = 0, al = 1;
		/* the data stacks' region: _start maps it (docs/host.md §13.1) */
		if (s == ir->ds_region)
			continue;
		if (s->thread && s->thread <= C->nthreads && s == ir->tds_region[s->thread])
			continue;
		uint8_t *init = NULL;
		struct lay_reloc *relocs = NULL;
		uint32_t nrelocs = 0;
		if (s->blob && s->blob_len) {
			sz = s->blob_len;
			al = s->align ? s->align : 8u;
			init = arena_alloc(C->a, sz);
			memcpy(init, s->blob, sz);
		} else if (s->ty && type_layout(s->ty) == 0) {
			sz = s->ty->size;
			al = s->ty->align ? s->ty->align : 1u;
			if (s->align > al)
				al = s->align;
			if (s->init && sz > 0) {
				init = arena_alloc(C->a, sz + 1);
				memset(init, 0, sz + 1);
				/* references: laid out as the part backends do, their
				 * addresses written once the statics have theirs */
				long got = s->nrefs ? -1 : comptime_to_bytes(s->init, s->ty, init, sz);
				if (got > 0 && (uint32_t)got > sz)
					sz = (uint32_t)got;
				if (got < 0) {
					memset(init, 0, sz + 1);
					struct lay_relocs rs = {C->a, init, NULL, 0, 0};
					int rc = thumb_lay_relocs(s->init, s->ty, init, &rs);
					relocs = rs.r;
					nrelocs = rs.n;
					if (rc) {
						error_at(s->sp, rc == -2 ? "the initial value of static %s holds a "
							 "reference that is not an address (a pool's link), which the "
							 "%s backend cannot place"
							 : "the initial value of static %s cannot be laid out by the "
							 "%s backend", s->name, "x86-64");
						C->errors++;
					}
				}
			}
		} else if (s->init) {
			uint32_t cap = 4096u;
			if (s->init->kind == CV_ARRAY && s->init->u.agg.n > 0)
				cap = s->init->u.agg.n * 16u + 64u;
			uint8_t *tmp = arena_alloc(C->a, cap);
			long got = comptime_to_bytes(s->init, s->ty, tmp, cap);
			if (got > 0) {
				sz = (uint32_t)got;
				init = tmp;
			}
			al = s->align ? s->align : 1u;
		}
		if (!al)
			al = 1;
		if (C->hm && C->hm->page_size && sz >= C->hm->page_size && al < C->hm->page_size)
			al = C->hm->page_size;

		/* a thread program's own static: in its block (docs/threads.md §4) */
		if (s->thread && s->thread <= C->nthreads && s->space == IRS_RAM) {
			if (nrelocs) {
				error_at(s->sp, "the initial value of static %s holds a reference, which a "
					 "thread's own static cannot hold yet", s->name);
				C->errors++;
			}
			uint32_t k = s->thread, off = x64_align_up(C->tls_size[k], al);
			uint32_t need = off + sz - X64_THREAD_HEADER;
			if (need > tcap[k]) {
				uint32_t nc = tcap[k] ? tcap[k] : 256u;
				while (nc < need)
					nc *= 2;
				uint8_t *t = arena_alloc(C->a, nc);
				memset(t, 0, nc);
				if (tcap[k])
					memcpy(t, C->tls_tmpl[k], tcap[k]);
				C->tls_tmpl[k] = t;
				tcap[k] = nc;
			}
			if (init)
				memcpy(C->tls_tmpl[k] + off - X64_THREAD_HEADER, init, sz);
			C->tls_size[k] = off + sz;
			if (s->id < C->nstatic_ids) {
				C->tls_off_of_id[s->id] = off;
				C->tls_prog_of_id[s->id] = (uint8_t)k;
			}
			continue;
		}

		int all_zero = 1;
		for (uint32_t k = 0; init && k < sz; k++)
			if (init[k]) {
				all_zero = 0;
				break;
			}
		uint8_t sect;
		if (nrelocs) {
			/* the addresses in it: in __DATA, where dyld's rebases and
			 * the PE loader's relocations reach */
			sect = HOST_SECT_DATA;
		} else if (s->space != IRS_RAM) {
			sect = HOST_SECT_RODATA;
		} else if (init && !all_zero) {
			sect = HOST_SECT_DATA;
		} else {
			sect = HOST_SECT_BSS;
			init = NULL;
		}
		uint32_t idx = C->nstatics++;
		struct x64_static *st = &C->statics[idx];
		memset(st, 0, sizeof *st);
		st->ir = s;
		st->name = s->name ? s->name : "<static>";
		st->sect = sect;
		st->align = al;
		st->size = sz;
		st->init = init;
		st->relocs = relocs;
		st->nrelocs = nrelocs;
		if (s->id < C->nstatic_ids)
			C->static_of_id[s->id] = idx;
		C->static_sym[idx] = x64_add_sym(C, X64SYM_STATIC, idx);
		if (s->name && !strcmp(s->name, "hal.host.ARGS") && sz == 24u)
			C->args_sym = C->static_sym[idx];
		if (s->name && !strcmp(s->name, "hal.host.HANDLED") && sz == 8u)
			C->handled_sym = C->static_sym[idx];
		if (s->name && !strcmp(s->name, "hal.hosts.windows_x86_64.WAKE_PORT") && sz == 8u)
			C->wake_port_sym = C->static_sym[idx];   /* docs/windows.md §4.4 */
		if (s->name && !strcmp(s->name, "hal.hosts.windows_x86_64.CTRL_HANDLER") && sz == 8u)
			C->ctrl_handler_sym = C->static_sym[idx];
	}
}

/* ---- One function -------------------------------------------------------------- */

/* Where each IR register and slot of g's function lives, for the DWARF of
 * a host image (docs/debug.md §14): the allocator's register by DWARF
 * number (rax 0, rdx 1, rcx 2, rbx 3, rsi 4, rdi 5, rbp 6, rsp 7, r8..r15,
 * xmm0..15 17..32) or spill slot, and the slots' offsets above the stack
 * pointer the prologue leaves, which is rbp minus the frame. */
static void debug_locs(struct x64_cg *g)
{
	static const uint8_t dw[16] = {0, 2, 1, 3, 7, 6, 4, 5, 8, 9, 10, 11, 12, 13, 14, 15};
	const struct ir_func *f = g->f;
	struct x64_fn *fn = g->fn;
	fn->fb_off = g->frame + g->saved_bytes;
	fn->dbg_regs = arena_alloc(g->C->a, (f->nregs + 1) * sizeof *fn->dbg_regs);
	memset(fn->dbg_regs, 0, (f->nregs + 1) * sizeof *fn->dbg_regs);
	for (uint32_t r = 0; r < f->nregs; r++) {
		const struct x64_loc *l = &g->ra.loc[r];
		struct host_loc *d = &fn->dbg_regs[r];
		if (l->kind == X64L_STACK) {
			d->kind = HOST_LOC_FRAME;
			d->off = g->spill_base + l->off;
		} else if (l->kind == X64L_REG) {
			int x = l->cls == X64C_F32 || l->cls == X64C_F64 || l->cls == X64C_V128 ||
				l->cls == X64C_V256;
			d->kind = HOST_LOC_REG;
			d->n = l->cls == X64C_PAIR ? 2 : 1;
			d->r[0] = (uint16_t)(x ? 17u + l->r[0] : dw[l->r[0] & 15u]);
			d->r[1] = dw[l->r[1] & 15u];
		}
	}
	fn->dbg_slots = arena_alloc(g->C->a, (f->nslots + 1) * sizeof *fn->dbg_slots);
	for (uint32_t s = 0; s < f->nslots; s++)
		fn->dbg_slots[s] = g->slot_off[s];
}

/* ---- Spill reloads forwarded (docs/x64.md §5) ------------------------------------- */

/* The general registers m writes (a mask), or UINT32_MAX when it is not
 * known here (a call, raw bytes, a push or pop that moves rsp) */
static uint32_t mi_gpr_writes(const struct x64_mi *m)
{
	switch (m->kind) {
	case XM_LINE:
	case XM_TRAPMARK:
	case XM_ALIGN:
	case XM_DEAD:
	case XM_MOV_MR:
	case XM_MOV_MI:
	case XM_STORE_SYM:
	case XM_ALU_MR:
	case XM_ALU_MI:
	case XM_TEST_RR:
	case XM_TEST_RI:
	case XM_JMP_LBL:
	case XM_JCC_LBL:
	case XM_SSE_RR:
	case XM_SSE_RM:
	case XM_SSE_MR:
	case XM_SSE_RM_SYM:
	case XM_MOVD_XR:
	case XM_CVTSI2SS:
	case XM_CVTSI2SD:
	case XM_FENCE:
	case XM_PAUSE:
		return 0;
	case XM_MOV_RR:
	case XM_MOV_RI:
	case XM_MOV_RM:
	case XM_MOVZX_RR:
	case XM_MOVZX_RM:
	case XM_MOVSX_RR:
	case XM_MOVSX_RM:
	case XM_MOVSXD_RR:
	case XM_MOVSXD_RM:
	case XM_LEA:
	case XM_LEA_SYM:
	case XM_LEA_LBL:
	case XM_LOAD_SYM:
	case XM_IMUL_RR:
	case XM_IMUL_RRI:
	case XM_SHIFT_RI:
	case XM_SHIFT_RCL:
	case XM_CRC32Q:
	case XM_BSWAP:
	case XM_CMOVCC:
	case XM_SETCC:
	case XM_MOVD_RX:
	case XM_CVTTSS2SI:
	case XM_CVTTSD2SI:
		return 1u << (m->rd & 15u);
	case XM_ALU_RR:
	case XM_ALU_RI:
	case XM_ALU_RM:
		return m->aux == X64_ALU_CMP ? 0u : 1u << (m->rd & 15u);
	case XM_UNARY_R:
		if (m->aux == X64_UN_NOT || m->aux == X64_UN_NEG)
			return 1u << (m->rd & 15u);
		return (1u << X64_RAX) | (1u << X64_RDX);
	case XM_CDQ:
	case XM_CQO:
		return 1u << X64_RDX;
	case XM_XCHG_MR:
	case XM_LOCK_XADD:
		return 1u << (m->rs & 15u);
	case XM_LOCK_CMPXCHG:
		return 1u << X64_RAX;
	default:
		return UINT32_MAX;
	}
}

/* Whether m may write memory in the frame, and where: 1 with [*lo, *hi)
 * when its store is rsp-based, 2 when it is not known to stay off the
 * spill slots, 0 when it writes no memory there */
static int mi_frame_store(const struct x64_mi *m, int64_t *lo, int64_t *hi)
{
	uint32_t n;
	if ((m->kind == XM_ALU_MR || m->kind == XM_ALU_MI) && m->aux == X64_ALU_CMP)
		return 0;   /* a compare reads its memory operand */
	switch (m->kind) {
	case XM_MOV_MR:
	case XM_MOV_MI:
	case XM_ALU_MR:
	case XM_ALU_MI:
	case XM_XCHG_MR:
	case XM_LOCK_XADD:
	case XM_LOCK_CMPXCHG:
		n = m->sz == X64_SZ64 ? 8u : m->sz == X64_SZ32 ? 4u : m->sz == X64_SZ16 ? 2u : 1u;
		break;
	case XM_SSE_MR:
		n = 16u;
		break;
	default:
		return 0;
	}
	if (m->mem.rip_rel || m->mem.base != X64_RSP || m->mem.index != X64_NO_REG)
		return m->mem.rip_rel ? 0 : m->mem.base == X64_RSP ? 2 : 0;
	*lo = m->mem.disp;
	*hi = (int64_t)m->mem.disp + n;
	return 1;
}

/* A reload of a spill slot that a register still holds becomes a move from
 * that register (or nothing): along a stretch with no label in it, each
 * 8-byte store to [rsp + d] leaves its register holding d until the
 * register or the slot is written. Calls, raw bytes, pushes and pops end
 * what is known. */
static int mi_writes_memory(const struct x64_mi *m)
{
	switch (m->kind) {
	case XM_MOV_MR: case XM_MOV_MI: case XM_ALU_MR: case XM_ALU_MI: case XM_XCHG_MR:
	case XM_LOCK_XADD: case XM_LOCK_CMPXCHG: case XM_SSE_MR: case XM_STORE_SYM: case XM_RAW:
	case XM_PUSH_R: case XM_CALL_SYM: case XM_CALL_GOT: case XM_CALL_R: case XM_SYSCALL:
		return 1;
	default:
		return 0;
	}
}

/* A reload of a spill slot that a register still holds becomes a move from
 * that register (or nothing): along a stretch with no label in it, each
 * 8-byte store to [rsp + d] leaves its register holding d until the
 * register or the slot is written. Calls, raw bytes, pushes and pops end
 * what is known. The same for a load of 4 or 8 bytes from [base + d] right
 * after the store of its register there, until base or the register is
 * written or anything else is stored. */
static void forward_reloads(struct x64_fn *fn, uint32_t from)
{
	int64_t held[16];
	struct {
		uint8_t base, reg, sz, live;
		int32_t disp;
	} st = {0, 0, 0, 0, 0};
	for (int r = 0; r < 16; r++)
		held[r] = INT64_MIN;
	for (uint32_t k = from; k < fn->nmi; k++) {
		struct x64_mi *m = &fn->mi[k];
		if (m->kind == XM_LABEL) {
			for (int r = 0; r < 16; r++)
				held[r] = INT64_MIN;
			st.live = 0;
			continue;
		}
		/* a load right after the store of its register to the same place */
		if (st.live && m->kind == XM_MOV_RM && m->sz == st.sz && !m->mem.rip_rel &&
		    m->mem.base == st.base && m->mem.index == X64_NO_REG && m->mem.disp == st.disp) {
			uint8_t rd = m->rd & 15u;
			if (rd == st.reg && m->sz == X64_SZ64) {
				m->kind = XM_DEAD;
				continue;
			}
			m->kind = XM_MOV_RR;
			m->rs = st.reg;
			held[rd] = INT64_MIN;
			if (rd == st.base)
				st.live = 0;
			continue;
		}
		/* a reload: mov r, [rsp + d] of 8 or 4 bytes */
		if (m->kind == XM_MOV_RM && (m->sz == X64_SZ64 || m->sz == X64_SZ32) && !m->mem.rip_rel &&
		    m->mem.base == X64_RSP && m->mem.index == X64_NO_REG) {
			int src = -1;
			for (int r = 0; r < 16 && src < 0; r++)
				if (held[r] == m->mem.disp)
					src = r;
			uint8_t rd = m->rd & 15u;
			if (st.live && (rd == st.base || rd == st.reg))
				st.live = 0;
			if (src >= 0) {
				if (rd == (uint8_t)src && m->sz == X64_SZ64) {
					m->kind = XM_DEAD;
					continue;
				}
				m->kind = XM_MOV_RR;
				m->rs = (uint8_t)src;
				held[rd] = m->mem.disp;
				continue;
			}
			held[rd] = m->sz == X64_SZ64 ? m->mem.disp : INT64_MIN;
			continue;
		}
		/* an operation that reads such a slot as its memory operand: from
		 * the register instead (the store's forwarding off the path) */
		if (m->kind == XM_ALU_RM && (m->sz == X64_SZ64 || m->sz == X64_SZ32) && !m->mem.rip_rel &&
		    m->mem.base == X64_RSP && m->mem.index == X64_NO_REG) {
			for (int r = 0; r < 16; r++)
				if (held[r] == m->mem.disp) {
					m->kind = XM_ALU_RR;
					m->rs = (uint8_t)r;
					break;
				}
		}
		/* a compare of such a slot: of the register instead */
		if ((m->kind == XM_ALU_MI || m->kind == XM_ALU_MR) && m->aux == X64_ALU_CMP &&
		    (m->sz == X64_SZ64 || m->sz == X64_SZ32) && !m->mem.rip_rel && m->mem.base == X64_RSP &&
		    m->mem.index == X64_NO_REG) {
			for (int r = 0; r < 16; r++)
				if (held[r] == m->mem.disp) {
					m->kind = m->kind == XM_ALU_MI ? XM_ALU_RI : XM_ALU_RR;
					m->rd = (uint8_t)r;
					break;
				}
			continue;
		}
		if (mi_writes_memory(m))
			st.live = 0;
		int64_t lo = 0, hi = 0;
		int fs = mi_frame_store(m, &lo, &hi);
		if (fs == 2) {
			for (int r = 0; r < 16; r++)
				held[r] = INT64_MIN;
		} else if (fs == 1) {
			for (int r = 0; r < 16; r++)
				if (held[r] != INT64_MIN && held[r] < hi && lo < held[r] + 8)
					held[r] = INT64_MIN;
			if (m->kind == XM_MOV_MR && m->sz == X64_SZ64)
				held[m->rs & 15u] = m->mem.disp;
			continue;
		}
		if (m->kind == XM_MOV_MR && (m->sz == X64_SZ64 || m->sz == X64_SZ32) && !m->mem.rip_rel &&
		    m->mem.index == X64_NO_REG && m->mem.base != X64_RSP && m->mem.base != X64_NO_REG &&
		    (m->mem.base & 15u) != (m->rs & 15u)) {
			st.base = m->mem.base;
			st.reg = m->rs & 15u;
			st.sz = m->sz;
			st.disp = m->mem.disp;
			st.live = 1;
			continue;
		}
		uint32_t w = mi_gpr_writes(m);
		if (w == UINT32_MAX) {
			for (int r = 0; r < 16; r++)
				held[r] = INT64_MIN;
			st.live = 0;
			continue;
		}
		for (int r = 0; r < 16; r++)
			if (w >> r & 1u)
				held[r] = INT64_MIN;
		if (st.live && ((w >> st.base) & 1u || (w >> st.reg) & 1u))
			st.live = 0;
	}
}

/* The blocks of f that start a loop worth aligning: a head h that a later
 * block t branches back to, h dominating t (Cooper, Harvey and Kennedy's
 * iteration over the reverse postorder), where the block before h either
 * cannot fall into it or lies outside the loop (h does not dominate it). */
/* The length of a path from block x (entered from `from`) back to a loop's
 * head: small blocks of one predecessor each, at most 4 - depth of them,
 * the last branching to a head that dominates it; the blocks in path[]; 0
 * when there is none */
static uint32_t path_back(const struct ir_func *f, const struct x64_cfg *cfg, uint32_t from, uint32_t x,
			  uint32_t *path, uint32_t depth)
{
	uint32_t nb = f->nblocks;
	if (depth >= 4u || x >= nb || x == 0)
		return 0;
	const struct ir_block *xb = &f->blocks[x];
	const struct ir_insn *xt = xb->n ? &xb->ins[xb->n - 1u] : NULL;
	if (!xt || xb->n > 12u || cfg->pstart[x + 1u] - cfg->pstart[x] != 1u || cfg->pred[cfg->pstart[x]] != from ||
	    (xt->op != IR_BR && xt->op != IR_CBR))
		return 0;
	path[depth] = x;
	for (uint32_t j = 0; j < xt->nsucc; j++)
		if (xt->succ[j] < nb && xt->succ[j] != x && x64_dominates(cfg, xt->succ[j], x))
			return depth + 1u;
	for (uint32_t j = 0; j < xt->nsucc; j++) {
		uint32_t n = path_back(f, cfg, x, xt->succ[j], path, depth + 1u);
		if (n)
			return n;
	}
	return 0;
}

/* The order the blocks are emitted in (docs/x64.md §6.6): the IR's, but
 * with opt = "speed" the path from a conditional branch back to a loop's
 * head (up to four small blocks of one predecessor each, the last
 * branching to a head that dominates it) placed right after the branch,
 * of two such paths the one of fewer instructions, so that the loop's
 * common path falls through. order[] and next_of[]. */
static void block_order(struct x64_ctx *C, const struct ir_func *f, uint32_t *order, uint32_t *next_of)
{
	uint32_t nb = f->nblocks;
	arena tmp = {0};
	uint32_t *nxt = arena_alloc(&tmp, (nb + 1u) * sizeof *nxt), *prv = arena_alloc(&tmp, (nb + 1u) * sizeof *prv);
	for (uint32_t b = 0; b < nb; b++) {
		nxt[b] = b + 1u < nb ? b + 1u : UINT32_MAX;
		prv[b] = b ? b - 1u : UINT32_MAX;
	}
	if ((C->flags & HOST_OPT_SPEED) && nb > 2) {
		struct x64_cfg cfg;
		x64_cfg_build(&tmp, f, &cfg);
		for (uint32_t b = 0; b < nb; b++) {
			const struct ir_block *bb = &f->blocks[b];
			const struct ir_insn *t = bb->n ? &bb->ins[bb->n - 1u] : NULL;
			if (!t || t->op != IR_CBR || t->a[0].kind == IRO_IMM || t->nsucc != 2 ||
			    t->succ[0] >= nb || t->succ[1] >= nb || t->succ[0] == t->succ[1])
				continue;
			/* each successor's path back: up to 4 small blocks of a single
			 * predecessor each, the last branching to a head that dominates it */
			uint32_t chain[2][4], clen[2];
			for (int k = 0; k < 2; k++)
				clen[k] = path_back(f, &cfg, b, t->succ[k], chain[k], 0);
			/* the one that closes, or of two the shorter path back */
			uint32_t cost[2] = {UINT32_MAX, UINT32_MAX};
			for (int k = 0; k < 2; k++)
				if (clen[k]) {
					cost[k] = 0;
					for (uint32_t c = 0; c < clen[k]; c++)
						cost[k] += f->blocks[chain[k][c]].n;
				}
			if (cost[0] == cost[1])
				continue;
			int k = cost[0] < cost[1] ? 0 : 1;
			uint32_t at = b;
			for (uint32_t c = 0; c < clen[k]; c++) {
				uint32_t x = chain[k][c];
				if (nxt[at] != x) {
					/* x out of the list, then after at */
					if (prv[x] != UINT32_MAX)
						nxt[prv[x]] = nxt[x];
					if (nxt[x] != UINT32_MAX)
						prv[nxt[x]] = prv[x];
					nxt[x] = nxt[at];
					prv[x] = at;
					if (nxt[at] != UINT32_MAX)
						prv[nxt[at]] = x;
					nxt[at] = x;
				}
				at = x;
			}
		}
	}
	uint32_t k = 0;
	for (uint32_t b = 0; b != UINT32_MAX && k < nb; b = nxt[b])
		order[k++] = b;
	for (uint32_t b = 0; b < nb; b++)
		next_of[b] = nxt[b];
	arena_free(&tmp);
}

static uint8_t *loop_heads(struct x64_ctx *C, const struct ir_func *f, const uint32_t *next_of)
{
	uint32_t nb = f->nblocks;
	uint8_t *head = arena_alloc(C->a, nb + 1u);
	memset(head, 0, nb + 1u);
	if (nb < 2)
		return head;
	arena tmp = {0};
	struct x64_cfg cfg;
	x64_cfg_build(&tmp, f, &cfg);
	const uint32_t *idom = cfg.idom;
	for (uint32_t t = 0; t < nb; t++) {
		const struct ir_block *tb = &f->blocks[t];
		if (!tb->n || idom[t] == UINT32_MAX)
			continue;
		const struct ir_insn *term = &tb->ins[tb->n - 1u];
		for (uint32_t j = 0; j < term->nsucc; j++) {
			uint32_t h = term->succ[j];
			if (h == 0 || h >= nb || !x64_dominates(&cfg, h, t))
				continue;
			/* the block emitted before h: falls into it from inside the loop? */
			uint32_t pv = UINT32_MAX;
			for (uint32_t q = 0; q < nb; q++)
				if (next_of[q] == h)
					pv = q;
			if (pv == UINT32_MAX)
				continue;
			const struct ir_block *pb = &f->blocks[pv];
			const struct ir_insn *pt = pb->n ? &pb->ins[pb->n - 1u] : NULL;
			int falls = !pt || pt->op == IR_BR || pt->op == IR_CBR;
			if (falls && pt)
				falls = pt->succ[0] == h || (pt->op == IR_CBR && pt->succ[1] == h);
			if (!falls || !x64_dominates(&cfg, h, pv))
				head[h] = 1;
		}
	}
	arena_free(&tmp);
	return head;
}

/* A value with holes in its interval (x64_ra.c's punch_loops) stored to its
 * slot where it is written, so that the edges out of a hole find it there */
static void hole_store(struct x64_cg *g, uint32_t r)
{
	if (r == IR_NONE || r >= g->f->nregs || g->ra.ev[r] == UINT32_MAX || g->ra.loc[r].kind != X64L_REG)
		return;
	const struct x64_loc *l = &g->ra.loc[r];
	x64_em_mov_mr(g->C, X64_SZ64, x64_mem_disp(X64_RSP, (int32_t)(g->spill_base + g->ra.ev[r])), l->r[0]);
	if (l->cls == X64C_PAIR)
		x64_em_mov_mr(g->C, X64_SZ64, x64_mem_disp(X64_RSP, (int32_t)(g->spill_base + g->ra.ev[r] + 8u)),
			      l->r[1]);
}

/* A pad's values loaded back from their slots (x64_ra.c's hole_pads) */
static void pad_loads(struct x64_cg *g, const struct x64_pad *pd)
{
	for (uint32_t j = 0; j < pd->n; j++) {
		uint32_t r = g->ra.padreg[pd->r0 + j];
		const struct x64_loc *l = &g->ra.loc[r];
		x64_em_mov_rm(g->C, X64_SZ64, l->r[0], x64_mem_disp(X64_RSP, (int32_t)(g->spill_base + g->ra.ev[r])));
		if (l->cls == X64C_PAIR)
			x64_em_mov_rm(g->C, X64_SZ64, l->r[1],
				      x64_mem_disp(X64_RSP, (int32_t)(g->spill_base + g->ra.ev[r] + 8u)));
	}
}

/* Is r (through single definitions) a slot's address or a place in a
 * slot, which the allocator makes no register (x64_ra.c)? */
static int slot_based(const struct ir_func *f, const struct ir_insn *const *def, uint32_t r)
{
	for (int depth = 0; depth < 8; depth++) {
		const struct ir_insn *d = r < f->nregs ? def[r] : NULL;
		if (!d)
			return 0;
		if (d->op == IR_ADDR)
			return 1;
		if ((d->op != IR_FIELD && d->op != IR_ELEM && d->op != IR_PAYLOAD) || d->a[0].kind != IRO_REG)
			return 0;
		r = d->a[0].reg;
	}
	return 1;
}

/* A cast between two 8-byte integers of one signedness (or of a reference
 * to a usize), the same bits in a register and the same selection, whose
 * result has no other definition and is read only later in its block
 * while its operand is not written: its readers read the operand, and the
 * cast goes (opt = "speed", not --debug; docs/x64.md §4). Without it the
 * cast is a move into a register of its own wherever the operand is read
 * again later (a u64 hash as a usize index). */
static void cast_alias(struct x64_ctx *C, struct ir_func *f)
{
	uint32_t nr = f->nregs;
	if (!(C->flags & HOST_OPT_SPEED) || (C->flags & HOST_OPT_DEBUG) || !nr)
		return;
	arena tmp = {0};
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef);
	const struct ir_insn **def = arena_alloc(&tmp, nr * sizeof *def);
	uint32_t *ublk = arena_alloc(&tmp, nr * sizeof *ublk);   /* the block of its reads, nb: several */
	memset(ndef, 0, nr * sizeof *ndef);
	for (uint32_t r = 0; r < nr; r++) {
		def[r] = NULL;
		ublk[r] = UINT32_MAX;
	}
	for (uint32_t r = 0; r < f->nparams && r < nr; r++)
		ndef[r] = 2;   /* written at the entry */
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < nr) {
				ndef[in->dst]++;
				def[in->dst] = in;
			}
			for (uint32_t k = 0; k <= in->n; k++) {
				uint32_t r = k < in->n ? (in->a[k].kind == IRO_REG ? in->a[k].reg : IR_NONE) : in->sret;
				if (r == IR_NONE || r >= nr)
					continue;
				ublk[r] = ublk[r] == UINT32_MAX || ublk[r] == b ? b : f->nblocks;
			}
		}
	uint8_t *sb = arena_alloc(&tmp, nr);   /* before any cast goes: def[] points into the blocks */
	for (uint32_t r = 0; r < nr; r++)
		sb[r] = (uint8_t)slot_based(f, def, r);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			if (in->op != IR_CAST || in->dst == IR_NONE || in->dst >= nr || in->n < 1 ||
			    in->a[0].kind != IRO_REG || in->a[0].reg >= nr || in->dst == in->a[0].reg)
				continue;
			uint32_t d = in->dst, a = in->a[0].reg;
			const struct type *ft = f->regs[a].ty, *dt = f->regs[d].ty;
			if (ndef[d] != 1 || ublk[d] != b || !ft || !dt || x64_reg_class(ft) != X64C_GPR ||
			    x64_reg_class(dt) != X64C_GPR || x64_is_float(ft) || x64_is_float(dt) ||
			    x64_is_endian_be(ft) || x64_is_endian_be(dt) || ft->kind == TY_BOOL || dt->kind == TY_BOOL ||
			    x64_scalar_size(ft) != 8 || x64_scalar_size(dt) != 8 || sb[a])
				continue;
			/* its readers select by the operand's type: the same signedness
			 * (u64 and usize), or a reference read as a usize */
			if (dt->kind != TY_INT || (dt->flags & INT_SIGNED) ||
			    !(ft->kind == TY_REF || ft->kind == TY_PTR || (ft->kind == TY_INT && !(ft->flags & INT_SIGNED))))
				if (!(ft->kind == TY_INT && dt->kind == TY_INT && (ft->flags & INT_SIGNED) && (dt->flags & INT_SIGNED)))
					continue;
			/* its reads: after it, with a not written before the last */
			uint32_t lastuse = UINT32_MAX;
			int early = 0;
			for (uint32_t j = 0; j < bb->n; j++) {
				const struct ir_insn *x = &bb->ins[j];
				for (uint32_t k = 0; k <= x->n; k++) {
					uint32_t r = k < x->n ? (x->a[k].kind == IRO_REG ? x->a[k].reg : IR_NONE) : x->sret;
					if (r == d) {
						if (j <= i)
							early = 1;
						lastuse = j;
					}
				}
			}
			if (early || lastuse == UINT32_MAX)
				continue;
			int written = 0;
			for (uint32_t j = i + 1u; j < lastuse && !written; j++)
				written = bb->ins[j].dst == a;
			if (written)
				continue;
			for (uint32_t j = i + 1u; j <= lastuse; j++) {
				struct ir_insn *x = &bb->ins[j];
				for (uint32_t k = 0; k < x->n; k++)
					if (x->a[k].kind == IRO_REG && x->a[k].reg == d)
						x->a[k].reg = a;
				if (x->sret == d)
					x->sret = a;
			}
			ublk[a] = ublk[a] == UINT32_MAX || ublk[a] == b ? b : f->nblocks;
			ndef[d] = 0;
			memmove(&bb->ins[i], &bb->ins[i + 1u], (bb->n - i - 1u) * sizeof *bb->ins);
			bb->n--;
			i--;
		}
	}
	arena_free(&tmp);
}

/* Is the load or store in a 4- or 8-byte general register, the access
 * the selection makes rip-relative when its address is a static's just
 * before it (docs/x64.md §5)? */
static int rip_access(const struct x64_ctx *C, const struct ir_func *f, const struct ir_insn *in)
{
	const struct type *vt = NULL;
	if (in->op == IR_LOAD && in->dst != IR_NONE && in->dst < f->nregs)
		vt = f->regs[in->dst].ty;
	else if (in->op == IR_STORE && in->n >= 2 && !(C->check_roots && in->space != IRS_IO))
		vt = in->a[1].kind == IRO_REG && in->a[1].reg < f->nregs ? f->regs[in->a[1].reg].ty : NULL;
	if (!vt || x64_is_float(vt) || x64_is_endian_be(vt) || x64_reg_class(vt) != X64C_GPR)
		return 0;
	uint32_t vs = x64_scalar_size(vt);
	return vs == 4 || vs == 8;
}

/* A static's address that a pass moved out of a loop holds a register
 * through it (the data stack's top, stored at every push): a load or store
 * of 4 or 8 bytes through it gets the address again right before it, so
 * that the access is rip-relative and the register is free (opt =
 * "speed", not --debug; docs/x64.md §4). A store of a constant has no
 * type to go by and keeps the register. */
static void glob_remat(struct x64_ctx *C, struct ir_func *f)
{
	uint32_t nr = f->nregs;
	if (!(C->flags & HOST_OPT_SPEED) || (C->flags & HOST_OPT_DEBUG) || !nr)
		return;
	arena tmp = {0};
	uint32_t *ndef = arena_alloc(&tmp, nr * sizeof *ndef), *nuse = arena_alloc(&tmp, nr * sizeof *nuse);
	struct ir_insn *gdef = arena_alloc(&tmp, nr * sizeof *gdef);
	uint8_t *isg = arena_alloc(&tmp, nr);
	memset(ndef, 0, nr * sizeof *ndef);
	memset(nuse, 0, nr * sizeof *nuse);
	memset(isg, 0, nr);
	for (uint32_t r = 0; r < f->nparams && r < nr; r++)
		ndef[r] = 2;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst == IR_NONE || in->dst >= nr)
				continue;
			ndef[in->dst]++;
			const struct ir_static *gl = in->glob;
			if (in->op == IR_GLOBAL && gl && !gl->thread && gl->id < C->nstatic_ids &&
			    C->static_of_id[gl->id] != UINT32_MAX && C->tls_off_of_id[gl->id] == UINT32_MAX &&
			    gl != C->ir->ds_region) {
				isg[in->dst] = 1;
				gdef[in->dst] = *in;
			}
		}
	int any = 0;
	for (uint32_t r = 0; r < nr; r++) {
		if (ndef[r] != 1)
			isg[r] = 0;
		any |= isg[r];
	}
	if (!any) {
		arena_free(&tmp);
		return;
	}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			struct ir_insn *in = &f->blocks[b].ins[i];
			if ((in->op != IR_LOAD && in->op != IR_STORE) || !in->n || in->a[0].kind != IRO_REG ||
			    in->a[0].reg >= nr || !isg[in->a[0].reg] || !rip_access(C, f, in))
				continue;
			uint32_t g0 = in->a[0].reg;
			if (i > 0 && f->blocks[b].ins[i - 1u].dst == g0)
				continue;   /* right after its definition already */
			struct ir_insn ni = gdef[g0];
			ni.dst = ir_reg_new(C->ir, f, f->regs[g0].ty, NULL);
			ni.sp = in->sp;
			ir_append(C->ir, f, b, &ni);
			struct ir_block *bb = &f->blocks[b];
			struct ir_insn moved = bb->ins[bb->n - 1u];
			memmove(&bb->ins[i + 1u], &bb->ins[i], (bb->n - 1u - i) * sizeof *bb->ins);
			bb->ins[i] = moved;
			bb->ins[i + 1u].a[0].reg = moved.dst;
			i++;
		}
	/* the definitions nothing reads now */
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k <= in->n; k++) {
				uint32_t r = k < in->n ? (in->a[k].kind == IRO_REG ? in->a[k].reg : IR_NONE) : in->sret;
				if (r != IR_NONE && r < nr)
					nuse[r]++;
			}
		}
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++)
			if (bb->ins[i].op == IR_GLOBAL && bb->ins[i].dst < nr && isg[bb->ins[i].dst] && !nuse[bb->ins[i].dst]) {
				memmove(&bb->ins[i], &bb->ins[i + 1u], (bb->n - i - 1u) * sizeof *bb->ins);
				bb->n--;
				i--;
			}
	}
	arena_free(&tmp);
}

static void compile_func(struct x64_ctx *C, struct ir_func *f, uint32_t fn_idx)
{
	struct x64_cg g;
	memset(&g, 0, sizeof g);
	g.C = C;
	g.f = f;
	g.fn = &C->fns[fn_idx];
	C->cur = g.fn;
	g.abi = &C->abi[f->mark];
	g.res_slot = UINT32_MAX;

	cast_alias(C, f);
	glob_remat(C, f);
	x64_ra_run(C, f, g.abi, &g.ra);

	g.uses = arena_alloc(C->a, (f->nregs + 1) * sizeof *g.uses);
	memset(g.uses, 0, (f->nregs + 1) * sizeof *g.uses);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < f->nregs)
					g.uses[in->a[k].reg]++;
			if (in->sret != IR_NONE && in->sret < f->nregs)
				g.uses[in->sret]++;
		}

	/* the registers whose upper bits the invariant of docs/x64.md §5 does
	 * not cover: what C or the kernel passes in (the parameters of a
	 * function C or a signal calls) and what a call into C or the system
	 * returns; any other is kept by the code selected here */
	g.foreign = arena_alloc(C->a, f->nregs + 1u);
	memset(g.foreign, 0, f->nregs + 1u);
	if (f->flags & (IRF_EXPORT | IRF_CCALLBACK | IRF_ISR))
		for (uint32_t p = 0; p < f->nparams && p < f->nregs; p++)
			g.foreign[p] = 1;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < f->nregs &&
			    ((in->op == IR_CALL && (!in->callee || (in->callee->flags & IRF_EXTERN))) ||
			     in->op == IR_INTRINSIC))
				g.foreign[in->dst] = 1;
		}
	/* Values of 1 or 2 bytes read only by stores of their size: their upper
	 * bits are never observed (ported from a64.c). */
	g.stored_only = arena_alloc(C->a, f->nregs + 1u);
	memset(g.stored_only, 0, f->nregs + 1u);
	for (uint32_t r = 0; r < f->nregs; r++) {
		const struct type *t = f->regs[r].ty;
		g.stored_only[r] = (uint8_t)(g.uses[r] && t && t->kind == TY_INT && !x64_is_endian_be(t) &&
					     x64_reg_class(t) == X64C_GPR && x64_scalar_size(t) <= 2u &&
					     !C->check_roots && r >= f->nparams);
	}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->op == IR_STORE && in->space != IRS_IO && in->a[1].kind == IRO_REG &&
			    in->a[1].reg < f->nregs) {
				if (in->a[0].kind == IRO_REG && in->a[0].reg < f->nregs)
					g.stored_only[in->a[0].reg] = 0;
				continue;
			}
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < f->nregs)
					g.stored_only[in->a[k].reg] = 0;
			if (in->sret != IR_NONE && in->sret < f->nregs)
				g.stored_only[in->sret] = 0;
		}
	x64_bounds(&g);

	/* the outgoing arguments and the call temporaries over every call */
	uint32_t max_out = 0, max_ct = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->op == IR_INTRINSIC && in->aux == IRI_IMPORT && (in->n > 6u || x64_win(C))) {
				/* Win64: the shadow space and the fifth on (docs/windows.md §2) */
				uint32_t out = x64_win(C) ? x64_win_outgoing(in->n) : x64_align_up(8u * (in->n - 6u), 16u);
				if (out > max_out)
					max_out = out;
			}
			int call_ptr = in->op == IR_INTRINSIC && in->aux == IRI_CALL_PTR;
			if ((in->op != IR_CALL && !call_ptr) || !in->callee) {
				if (in->op == IR_CALL && !in->callee) {   /* through a function value */
					uint32_t out = in->n > 7u ? x64_align_up(16u * (in->n - 1u), 16u) : 0;
					if (out > max_out)
						max_out = out;
				}
				continue;
			}
			const struct x64_abi *ca = &C->abi[in->callee->mark];
			if (ca->stack_args > max_out)
				max_out = ca->stack_args;
			uint32_t ct = 0, po = in->callee->sret ? 1u : 0u, base = call_ptr ? 1u : 0u;
			for (uint32_t k = 0; k + base < in->n && k + po < ca->np; k++)
				if (ca->byval[k + po] && ca->size[k + po])
					ct += x64_align_up(ca->size[k + po], 16u);
			if (ct > max_ct)
				max_ct = ct;
		}

	if (C->check_roots && max_out < 64u)
		max_out = 64u;   /* root_check's extents (x64_sel.c) */
	uint32_t off = max_out;
	g.outgoing = max_out;
	g.calltmp_base = x64_align_up(off, 16u);
	off = g.calltmp_base + max_ct;
	if (g.abi->ret_agg && g.abi->ret_size > 0) {
		off = x64_align_up(off, 8u);
		g.res_slot = off;
		off += x64_align_up(g.abi->ret_size, 8u);
	}
	g.psave = arena_alloc(C->a, (g.abi->np + 1) * sizeof *g.psave);
	for (uint32_t j = 0; j < g.abi->np; j++) {
		g.psave[j] = UINT32_MAX;
		if (g.abi->byval[j] && !g.abi->byref[j] && g.abi->reg[j] >= 0 && g.abi->size[j] > 0) {
			off = x64_align_up(off, 8u);
			g.psave[j] = off;
			off += x64_align_up(g.abi->size[j], 8u);
		}
	}
	g.slot_off = arena_alloc(C->a, (f->nslots + 1) * sizeof *g.slot_off);
	for (uint32_t s = 0; s < f->nslots; s++) {
		struct type *st = f->slots[s].ty;
		uint32_t sz = 8u, al = 8u;
		if (st && type_layout(st) == 0) {
			sz = st->size;
			al = st->align ? st->align : 1u;
		}
		if (al > 16u)
			al = 16u;
		off = x64_align_up(off, al);
		g.slot_off[s] = off;
		off += sz ? sz : 1u;
	}
	g.spill_base = x64_align_up(off, 32u);
	off = g.spill_base + g.ra.spill_bytes;

	uint8_t sgpr[8];
	int nsgpr = 0;
	g.fp = X64_KEEPS_FP(C);
	static const uint8_t callee[] = {X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15, X64_RBP};
	for (size_t k = 0; k < sizeof callee; k++)
		if ((g.ra.saved_gprs & X64_BIT(callee[k])) && !(callee[k] == X64_RBP && g.fp))
			sgpr[nsgpr++] = callee[k];
	g.saved_bytes = (uint32_t)nsgpr * 8u;
	if (g.fp) {
		g.has_frame = off > 0 || nsgpr > 0 || g.ra.has_call || (C->flags & HOST_OPT_DEBUG) != 0;
		uint32_t total_below = x64_align_up(off + g.saved_bytes, 16u);
		g.frame = g.has_frame ? total_below - g.saved_bytes : 0u;
	} else {
		/* No rbp pushed: rsp + 8 + saved_bytes + frame must be 16-byte aligned
		 * when off > 0 or there is a call; leaf with off == 0 needs only push/pop. */
		g.has_frame = off > 0 || nsgpr > 0 || g.ra.has_call;
		if (off > 0 || g.ra.has_call) {
			uint32_t total_below = x64_align_up(off + g.saved_bytes + 8u, 16u) - 8u;
			g.frame = total_below - g.saved_bytes;
		} else {
			g.frame = 0u;
		}
	}
	g.fn->stack_frame = g.frame + g.saved_bytes + (g.fp && g.has_frame ? 8u : 0u) + 8u;

	g.blk_lbl = arena_alloc(C->a, (f->nblocks + 1) * sizeof *g.blk_lbl);
	for (uint32_t b = 0; b < f->nblocks; b++)
		g.blk_lbl[b] = x64_new_label(C);
	g.epi_lbl = x64_new_label(C);
	for (uint32_t k = 0; k < g.ra.npads; k++)
		g.ra.pads[k].lbl = x64_new_label(C);

	/* As on ARM64, a library has no _start. The first exported call
	 * maps its data stacks. mmap and mprotect preserve all XMM inputs. */
	if (C->is_lib && !x64_win(C) && g.fn->is_export && C->bss_ds_base_sym != UINT32_MAX) {
		uint32_t done = x64_new_label(C);
		x64_em_load_sym(C, X64_SZ64, X64_R11, C->bss_ds_base_sym, 0);
		x64_em_test_rr(C, X64_SZ64, X64_R11, X64_R11);
		x64_em_jcc(C, X64_CC_NE, done);
		const int args[] = {X64_RDI, X64_RSI, X64_RDX, X64_RCX, X64_R8, X64_R9};
		for (int k = 0; k < 6; k++)
			x64_em_push(C, args[k]);
		x64_em_call_sym(C, x64_need_helper(C, X64H_LIB_START));
		for (int k = 5; k >= 0; k--)
			x64_em_pop(C, args[k]);
		x64_place_label(C, done);
	}

	/* prologue: rbp (when keeping fp), push callee-saved regs, sub rsp, frame */
	if (g.has_frame) {
		struct x64_fn *fn = g.fn;
		if (g.fp) {
			x64_em_push(C, X64_RBP);
			uw_note(fn, PE_UNWIND_PUSH_NONVOL, X64_RBP, 0);
			x64_em_mov_rr(C, X64_SZ64, X64_RBP, X64_RSP);
		}
		for (int k = 0; k < nsgpr; k++) {
			x64_em_push(C, sgpr[k]);
			uw_note(fn, PE_UNWIND_PUSH_NONVOL, sgpr[k], 0);
		}
		if (g.frame >= X64_WIN_PROBE && x64_win(C)) {
			/* Windows grows a stack only through the guard page below
			 * what it has committed, a page at a time: a frame of a page
			 * or more touches each of its pages, from the top, before rsp
			 * moves (rax and r11 are free here; docs/windows.md §4.5) */
			uint32_t loop = x64_new_label(C);
			x64_em_mov_rr(C, X64_SZ64, X64_RAX, X64_RSP);
			x64_em_lea(C, X64_R11, x64_mem_disp(X64_RSP, -(int32_t)g.frame));
			x64_place_label(C, loop);
			x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RAX, 4096);
			x64_em_alu_mi(C, X64_ALU_CMP, X64_SZ64, x64_mem_disp(X64_RAX, 0), 0);
			x64_em_alu_rr(C, X64_ALU_CMP, X64_SZ64, X64_RAX, X64_R11);
			x64_em_jcc(C, X64_CC_A, loop);
		}
		if (g.frame) {
			x64_em_alu_ri(C, X64_ALU_SUB, X64_SZ64, X64_RSP, g.frame);
			uw_note(fn, PE_UNWIND_ALLOC, 0, g.frame);
		}
	}
	x64_gen_entry(&g);
	for (uint32_t r = 0; g.ra.ev && r < f->nparams && r < f->nregs; r++)
		hole_store(&g, r);
	g.fn->body_mi = g.fn->nmi;
	if (C->flags & HOST_OPT_DEBUG)
		debug_locs(&g);
	x64_simd_prepare(&g);   /* the address computations SSE's accesses fold (docs/simd.md §7) */
	/* with opt = "speed", a loop's head starts at a multiple of 16 when
	 * that takes at most 10 bytes of nops, which run only on the way in
	 * from outside the loop (docs/x64.md §6.6) */
	uint32_t *order = arena_alloc(C->a, (f->nblocks + 1u) * sizeof *order);
	g.next_of = arena_alloc(C->a, (f->nblocks + 1u) * sizeof *g.next_of);
	block_order(C, f, order, g.next_of);
	g.epos = arena_alloc(C->a, (f->nblocks + 1u) * sizeof *g.epos);
	for (uint32_t k = 0; k < f->nblocks; k++)
		g.epos[order[k]] = k;
	uint8_t *head = (C->flags & HOST_OPT_SPEED) ? loop_heads(C, f, g.next_of) : NULL;
	g.body_lbl = arena_alloc(C->a, (f->nblocks + 1u) * sizeof *g.body_lbl);
	for (uint32_t b = 0; b < f->nblocks; b++)
		g.body_lbl[b] = g.ra.ploop && g.ra.pentry[b] ? x64_new_label(C) : g.blk_lbl[b];
	for (uint32_t ob = 0; ob < f->nblocks; ob++) {
		uint32_t b = order[ob];
		/* a loop keeping spilled values in registers: its head loads them
		 * on the way in, and the branches back go past the loads (§4) */
		uint32_t L = g.ra.ploop ? g.ra.ploop[b] : UINT32_MAX;
		if (L != UINT32_MAX && g.ra.pentry[b]) {
			x64_place_label(C, g.blk_lbl[b]);
			for (uint32_t k = 0; k < g.ra.loops[L].np; k++) {
				const struct x64_promo *p = &g.ra.promo[g.ra.loops[L].p0 + k];
				if (p->reg == IR_NONE) {
					x64_em_mov_ri(C, X64_SZ64, p->r[0], p->imm);
					continue;
				}
				const struct x64_loc *l = &g.ra.loc[p->reg];
				x64_em_mov_rm(C, X64_SZ64, p->r[0], x64_mem_disp(X64_RSP, (int32_t)(g.spill_base + l->off)));
				if (l->cls == X64C_PAIR)
					x64_em_mov_rm(C, X64_SZ64, p->r[1],
						      x64_mem_disp(X64_RSP, (int32_t)(g.spill_base + l->off + 8u)));
			}
			if (head && head[b])
				x64_emit(C, XM_ALIGN)->imm = 10;
			x64_place_label(C, g.body_lbl[b]);
		} else {
			if (head && head[b])
				x64_emit(C, XM_ALIGN)->imm = 10;
			x64_place_label(C, g.blk_lbl[b]);
			if (g.ra.pad_at && g.ra.pad_at[b] != UINT32_MAX)
				pad_loads(&g, &g.ra.pads[g.ra.pad_at[b]]);
		}
		const struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			if (g.skip_blk && g.skip_blk[b][i])
				continue;
			g.skip_next = 0;
			x64_gen_insn(&g, b, i);
			for (uint32_t k = 0; g.ra.ev && k <= (uint32_t)g.skip_next && i + k < bb->n; k++)
				hole_store(&g, bb->ins[i + k].dst);
			i += (uint32_t)g.skip_next;
		}
	}
	/* the edges out of a loop that is a hole in values' intervals: their
	 * registers loaded back (§4) */
	for (uint32_t k = 0; k < g.ra.npads; k++) {
		const struct x64_pad *pd = &g.ra.pads[k];
		if (pd->merged)
			continue;
		x64_place_label(C, pd->lbl);
		pad_loads(&g, pd);
		x64_em_jmp(C, g.blk_lbl[pd->to]);
	}
	x64_emit_stubs(&g);
	if (C->flags & HOST_OPT_SPEED)
		forward_reloads(g.fn, g.fn->body_mi);
	x64_place_label(C, g.epi_lbl);
	if (x64_uses_ymm(&g)) {
		g.fn->vex = 1;
		x64_em_raw(C, (const uint8_t *)"\xc5\xf8\x77", 3);   /* vzeroupper */
	}
	if (g.has_frame) {
		if (g.frame)
			x64_em_alu_ri(C, X64_ALU_ADD, X64_SZ64, X64_RSP, g.frame);
		for (int k = nsgpr - 1; k >= 0; k--)
			x64_em_pop(C, sgpr[k]);
		if (g.fp)
			x64_em_pop(C, X64_RBP);
	}
	x64_emit(C, XM_RET);
}

/* ---- The build ---------------------------------------------------------------- */

struct a64_image *x64_build(struct ir_program *ir, const struct host_manifest *hm, unsigned flags,
			    const char *ident)
{
	if (!ir || !hm)
		return NULL;
	ir_select_variants(ir);
	if (flags & HOST_OPT_SPEED)
		opt_speed_run(ir);
	else if (!(flags & HOST_OPT_DEBUG) && (!ir->p || ir->p->opt != 3))
		opt_size_run(ir);

	struct a64_image *img = calloc(1, sizeof *img);
	if (!img)
		return NULL;
	img->tls_connections = ir->p && ir->p->cfg.tls_connections ? ir->p->cfg.tls_connections
							     : TLS_DEFAULT_CONNECTIONS;
	img->host = hm;
	img->object_lines = (flags & HOST_OPT_LINES) != 0;
	img->check_roots = (flags & HOST_OPT_CHECK_ROOTS) != 0;
	img->is_lib = (flags & HOST_OPT_LIB) != 0;
	img->is_shared = img->is_lib && (flags & HOST_OPT_SHARED) != 0;
	img->soname = ident;

	struct x64_ctx C;
	memset(&C, 0, sizeof C);
	C.a = &img->a;
	C.img = img;
	C.ir = ir;
	C.hm = hm;
	C.flags = flags;
	C.check_roots = img->check_roots;
	C.start_fn_idx = UINT32_MAX;
	C.main_sym = UINT32_MAX;
	C.bss_ds_base_sym = UINT32_MAX;
	C.bss_test_case_sym = UINT32_MAX;
	C.bss_test_verdict_sym = UINT32_MAX;
	C.args_sym = UINT32_MAX;
	C.handled_sym = UINT32_MAX;
	C.bss_stack_sym = UINT32_MAX;
	C.bss_altstack_sym = UINT32_MAX;
	C.stack_need_sym = UINT32_MAX;
	C.trap_tab_sym = UINT32_MAX;
	C.test_msg_sym = UINT32_MAX;
	C.bss_mincore_sym = UINT32_MAX;
	C.bss_bench_sym = UINT32_MAX;
	C.bss_cpu_sym = UINT32_MAX;
	C.bss_main_tcb_sym = UINT32_MAX;
	C.bss_prof_sym = UINT32_MAX;
	C.bss_prof_out_sym = UINT32_MAX;
	C.bss_prof_thr_sym = UINT32_MAX;
	C.f32_neg_sym = UINT32_MAX;
	C.f64_neg_sym = UINT32_MAX;
	for (uint32_t k = 0; k < ir->nvectors; k++)
		if (ir->vectors[k].fn && ir->vectors[k].number > 0 && ir->vectors[k].number <= 64)
			C.sigmask |= UINT64_C(1) << (ir->vectors[k].number - 1);
	C.nthreads = ir->nthreads < X64_MAX_THREADS ? ir->nthreads : X64_MAX_THREADS;
	for (uint32_t k = 0; k <= X64_MAX_THREADS; k++)
		C.tdesc_sym[k] = UINT32_MAX;
	for (int h = 0; h < X64H__COUNT; h++)
		C.helper_sym[h] = UINT32_MAX;
	C.bss_tls_off_sym = UINT32_MAX;
	C.bss_ctrl_lock_sym = UINT32_MAX;
	C.wake_port_sym = UINT32_MAX;
	C.ctrl_handler_sym = UINT32_MAX;

	C.fn_sym = arena_alloc(C.a, (ir->nfuncs + 1) * sizeof *C.fn_sym);
	C.fn_idx = arena_alloc(C.a, (ir->nfuncs + 1) * sizeof *C.fn_idx);
	C.abi = arena_alloc(C.a, (ir->nfuncs + 1) * sizeof *C.abi);

	/* _start first: a static ELF's entry is the start of .text; a DLL
	 * has none (docs/windows.md §3.4) */
	C.is_lib = img->is_lib;
	if (!C.is_lib) {
		struct x64_fn *sfn = x64_new_fn(&C, "_start", NULL, &C.start_fn_idx);
		sfn->is_start = 1;
	}

	int start_found = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		f->mark = i;
		C.fn_idx[i] = UINT32_MAX;
		x64_compute_abi(&C, f, &C.abi[i]);
		if (f->flags & IRF_EXTERN) {
			C.fn_sym[i] = x64_add_import(&C, ir_csym(f), x64_win(&C) ? f->c_dll : NULL);
			continue;
		}
		if (!(f->flags & IRF_LOWERED) || !f->nblocks) {
			C.fn_sym[i] = UINT32_MAX;
			continue;
		}
		uint32_t fi = 0;
		const char *name = (f->flags & IRF_EXPORT) && hm->os == HOST_OS_ANDROID ? ir_csym(f) : f->name;
		struct x64_fn *fn = x64_new_fn(&C, name ? name : "<fn>", f, &fi);
		fn->is_export = (f->flags & IRF_EXPORT) != 0;
		C.fn_idx[i] = fi;
		C.fn_sym[i] = x64_add_sym(&C, X64SYM_FUNC, fi);
		if (f->thread) {
		} else if (f->flags & IRF_START) {
			C.main_sym = C.fn_sym[i];
			start_found = 1;
		} else if (!start_found && ((f->flags & IRF_MAIN) || (f->name && !strcmp(f->name, "main")))) {
			if (C.main_sym == UINT32_MAX || (f->flags & IRF_MAIN))
				C.main_sym = C.fn_sym[i];
		}
	}

	/* All externs are known before any thread-local access is selected. */
	C.pthreads = C.nthreads && C.nimports && !x64_win(&C);
	place_statics(&C);
	if (C.nthreads)
		x64_thread_descs(&C);
	if (ir->nds > 0)
		C.bss_ds_base_sym = x64_add_bss(&C, 16u + (x64_win(&C) ? 8u * ir->nds : 0u), 8u);
	if (flags & HOST_OPT_TEST) {
		C.bss_test_case_sym = x64_add_bss(&C, 8u, 8u);
		C.bss_test_verdict_sym = x64_add_bss(&C, 8u, 8u);
	}

	if (x64_win(&C))   /* the Win64 thunks of callbacks and exports (docs/windows.md §2.2) */
		x64_win_thunk_syms(&C);
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		if (C.fn_idx[i] != UINT32_MAX)
			compile_func(&C, ir->funcs[i], C.fn_idx[i]);
	if (x64_win(&C))
		x64_win_thunks(&C);

	if (!C.is_lib)
		x64_emit_start(&C);
	x64_emit_helpers(&C);
	x64_finish_stack(&C);
	if ((flags & HOST_OPT_MEASURE) && !C.errors && !C.img->stack_bound)
		C.img->stack_bound = x64_stack_bound(&C);
	if (C.is_lib)
		x64_export_depths(&C);

	if (C.errors || diag_error_count() || x64_link_and_emit(&C) != 0) {
		a64_image_free(img);
		return NULL;
	}
	return img;
}
