/* AArch64 backend driver, ABI (AAPCS64 & AAPCS64 Darwin), frame layout,
 * immediate/stack emission helpers, and static data placement. */

#include "a64_impl.h"
#include "comptime.h"
#include "diag.h"
#include "opt_speed.h"
#include "thumb.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* ---- Alignment & type classification ------------------------------------- */

uint32_t a64_align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1u) / a * a : v;
}

uint64_t a64_align_up64(uint64_t v, uint64_t a)
{
	return a > 1 ? (v + a - 1u) / a * a : v;
}

int a64_is_float(const struct type *t)
{
	return t && t->kind == TY_FLOAT;
}

int a64_is_fat(const struct type *t)
{
	if (!t)
		return 0;
	if (t->kind == TY_OPAQUE && t->name && !strcmp(t->name, "Str"))
		return 1;
	if (t->kind == TY_REF && t->a && t->a->kind == TY_ARRAY &&
	    t->a->sub != ARR_FIXED && t->a->sub != ARR_CAP)
		return 1;
	return 0;
}

int a64_is_signed(const struct type *t)
{
	if (!t)
		return 0;
	if (t->kind == TY_BITS)
		t = t->a;
	if (!t)
		return 0;
	if (t->kind == TY_INT)
		return (t->flags & INT_SIGNED) != 0;
	if (t->kind == TY_FLOAT)
		return 1;
	return 0;
}

int a64_is_endian_be(const struct type *t)
{
	if (t && t->kind == TY_BITS)
		t = t->a;
	if (!t || t->kind != TY_INT || !(t->flags & INT_ENDIAN) || !t->name)
		return 0;
	size_t n = strlen(t->name);
	return n >= 2 && !strcmp(t->name + n - 2, "be");
}

uint32_t a64_scalar_size(const struct type *t)
{
	if (!t)
		return 8;
	switch (t->kind) {
	case TY_UNIT:
	case TY_NEVER:
		return 0;
	case TY_SIMD:   /* 8 or 16 bytes (docs/simd.md §6) */
		return type_layout((struct type *)t) == 0 ? t->size : 16;
	case TY_BOOL:
		return 1;
	case TY_HANDLE:   /* a u16 on a host (docs/async.md §6) */
		return 2;
	case TY_INT:
		if (t->bits)
			return (uint32_t)((t->bits + 7u) / 8u);
		if (t->name && (!strcmp(t->name, "usize") || !strcmp(t->name, "isize")))
			return 8;
		return 8;
	case TY_INTLIT:
		return 8;
	case TY_FLOAT:
		return t->bits == 32 ? 4u : 8u;
	case TY_BITS:
		return a64_scalar_size(t->a);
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
		/* a link into a pool (&<u8 in pool> T) is its slot number, the
		 * link width's bytes (two with a generation): not an address */
		if (t->b && type_layout((struct type *)t) == 0)
			return t->size;
		return a64_is_fat(t) ? 16u : 8u;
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

enum a64_rclass a64_reg_class(const struct type *t)
{
	if (!t)
		return A64C_GPR;
	if (t->kind == TY_UNIT || t->kind == TY_NEVER)
		return A64C_NONE;
	if (t->kind == TY_FLOAT)
		return t->bits == 32 ? A64C_F32 : A64C_F64;
	if (t->kind == TY_SIMD)   /* docs/simd.md §6 */
		return A64C_V128;
	if (a64_is_fat(t))
		return A64C_PAIR;
	return A64C_GPR;
}

/* ---- Symbol, function, rodata, BSS, import builders ---------------------- */

uint32_t a64_add_sym(struct a64_ctx *C, uint8_t kind, uint32_t idx)
{
	if (C->nsyms == C->capsyms) {
		uint32_t cap = C->capsyms ? C->capsyms * 2u : 64u;
		struct a64_sym *ns = arena_alloc(C->a, cap * sizeof *ns);
		if (C->nsyms)
			memcpy(ns, C->syms, C->nsyms * sizeof *ns);
		C->syms = ns;
		C->capsyms = cap;
	}
	uint32_t id = C->nsyms++;
	C->syms[id].kind = kind;
	C->syms[id].idx = idx;
	return id;
}

struct a64_fn *a64_new_fn(struct a64_ctx *C, const char *name, struct ir_func *ir,
			  uint32_t *out_fn_idx)
{
	if (C->nfns == C->capfns) {
		uint32_t cap = C->capfns ? C->capfns * 2u : 32u;
		struct a64_fn *nf = arena_alloc(C->a, cap * sizeof *nf);
		if (C->nfns)
			memcpy(nf, C->fns, C->nfns * sizeof *nf);
		C->fns = nf;
		C->capfns = cap;
	}
	uint32_t idx = C->nfns++;
	struct a64_fn *fn = &C->fns[idx];
	memset(fn, 0, sizeof *fn);
	fn->name = name;
	fn->ir = ir;
	if (out_fn_idx)
		*out_fn_idx = idx;
	return fn;
}

uint32_t a64_add_rodata(struct a64_ctx *C, const void *bytes, uint32_t len, uint32_t align)
{
	uint32_t off = a64_align_up(C->extra_ro_len, align ? align : 1u);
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
	return a64_add_sym(C, A64SYM_RODATA, off);
}

uint32_t a64_add_bss(struct a64_ctx *C, uint32_t size, uint32_t align)
{
	uint32_t off = a64_align_up(C->extra_bss_len, align ? align : 8u);
	C->extra_bss_len = off + size;
	return a64_add_sym(C, A64SYM_BSS, off);
}

static void add_needed(struct a64_ctx *C, const char *lib)
{
	if (!lib || !*lib)
		return;
	for (uint32_t i = 0; i < C->nneeded; i++) {
		if (!strcmp(C->needed[i], lib))
			return;
	}
	if (C->nneeded == C->capneeded) {
		uint32_t cap = C->capneeded ? C->capneeded * 2u : 8u;
		const char **nn = arena_alloc(C->a, cap * sizeof *nn);
		if (C->nneeded)
			memcpy(nn, C->needed, C->nneeded * sizeof *nn);
		C->needed = nn;
		C->capneeded = cap;
	}
	C->needed[C->nneeded++] = lib;
}

uint32_t a64_add_import(struct a64_ctx *C, const char *raw_name, const char *lib)
{
	for (uint32_t i = 0; i < C->nimports; i++) {
		if (!strcmp(C->imports[i].raw_name, raw_name))
			return C->imports[i].got_sym;
	}
	if (C->nimports == C->capimports) {
		uint32_t cap = C->capimports ? C->capimports * 2u : 16u;
		struct a64_import *ni = arena_alloc(C->a, cap * sizeof *ni);
		if (C->nimports)
			memcpy(ni, C->imports, C->nimports * sizeof *ni);
		C->imports = ni;
		C->capimports = cap;
	}
	uint32_t idx = C->nimports++;
	struct a64_import *imp = &C->imports[idx];
	imp->raw_name = raw_name;
	/* lib: NULL is the system's (the runtime's own calls, Darwin's
	 * boundary_lib), "" any library the image needs ([c] shared's, an
	 * extern "C" function: docs/host.md §19.3), else that one */
	if (C->is_darwin) {
		size_t n = strlen(raw_name);
		char *pref = arena_alloc(C->a, n + 2);
		pref[0] = '_';
		memcpy(pref + 1, raw_name, n + 1);
		imp->name = pref;
		imp->lib = !lib ? (C->hm->boundary_lib && C->hm->boundary_lib[0] ? C->hm->boundary_lib
				   : "/usr/lib/libSystem.B.dylib")
			 : *lib ? lib : NULL;
	} else {
		imp->name = raw_name;
		imp->lib = lib && *lib ? lib : NULL;
	}
	if (imp->lib)
		add_needed(C, imp->lib);
	imp->got_sym = a64_add_sym(C, A64SYM_GOT, idx);
	if (!C->is_darwin)
		C->is_dynamic = 1;
	return imp->got_sym;
}

uint32_t a64_need_helper(struct a64_ctx *C, enum a64_helper h)
{
	assert(h < A64H__COUNT);
	if (C->helper_sym[h] == UINT32_MAX) {
		/* Reserve a symbol slot; a64_emit_helpers() fills in the function index. */
		C->helper_sym[h] = a64_add_sym(C, A64SYM_FUNC, UINT32_MAX);
	}
	C->helper_used[h] = 1;
	return C->helper_sym[h];
}

/* ---- Instruction buffer & fixup helpers ---------------------------------- */

uint32_t a64_label_new(struct a64_ctx *C, struct a64_fn *fn)
{
	if (fn->nlabels == fn->caplabels) {
		uint32_t cap = fn->caplabels ? fn->caplabels * 2u : 32u;
		uint32_t *nl = arena_alloc(C->a, cap * sizeof *nl);
		if (fn->nlabels)
			memcpy(nl, fn->label_pos, fn->nlabels * sizeof *nl);
		fn->label_pos = nl;
		fn->caplabels = cap;
	}
	uint32_t lbl = fn->nlabels++;
	fn->label_pos[lbl] = UINT32_MAX;
	return lbl;
}

void a64_label_place(struct a64_fn *fn, uint32_t lbl)
{
	assert(lbl < fn->nlabels);
	fn->label_pos[lbl] = fn->nwords;
}

void a64_emit(struct a64_ctx *C, struct a64_fn *fn, uint32_t word)
{
	if (fn->nwords == fn->capwords) {
		uint32_t cap = fn->capwords ? fn->capwords * 2u : 64u;
		uint32_t *nw = arena_alloc(C->a, cap * sizeof *nw);
		if (fn->nwords)
			memcpy(nw, fn->words, fn->nwords * sizeof *nw);
		fn->words = nw;
		fn->capwords = cap;
	}
	fn->words[fn->nwords++] = word;
}

void a64_mark_line(struct a64_ctx *C, struct a64_fn *fn, span sp)
{
	if (!sp.end && !sp.start && !sp.file)
		return;
	if (fn->nlines && fn->lines[fn->nlines - 1].word == fn->nwords) {
		fn->lines[fn->nlines - 1].sp = sp;
		return;
	}
	if (fn->nlines == fn->caplines) {
		uint32_t cap = fn->caplines ? fn->caplines * 2u : 32u;
		struct a64_line_mark *nl = arena_alloc(C->a, cap * sizeof *nl);
		if (fn->nlines)
			memcpy(nl, fn->lines, fn->nlines * sizeof *nl);
		fn->lines = nl;
		fn->caplines = cap;
	}
	fn->lines[fn->nlines++] = (struct a64_line_mark){fn->nwords, sp};
}

void a64_mark_trap(struct a64_ctx *C, struct a64_fn *fn, int reason, span sp)
{
	if (fn->ntraps == fn->captraps) {
		uint32_t cap = fn->captraps ? fn->captraps * 2u : 16u;
		struct a64_trap_mark *nt = arena_alloc(C->a, cap * sizeof *nt);
		if (fn->ntraps)
			memcpy(nt, fn->traps, fn->ntraps * sizeof *nt);
		fn->traps = nt;
		fn->captraps = cap;
	}
	fn->traps[fn->ntraps++] = (struct a64_trap_mark){fn->nwords, (uint8_t)reason, sp};
}

static void add_fixup(struct a64_ctx *C, struct a64_fn *fn, uint8_t kind, uint32_t word,
		      uint32_t target, int64_t addend, uint32_t aux)
{
	if (fn->nfixups == fn->capfixups) {
		uint32_t cap = fn->capfixups ? fn->capfixups * 2u : 32u;
		struct a64_fixup *nf = arena_alloc(C->a, cap * sizeof *nf);
		if (fn->nfixups)
			memcpy(nf, fn->fixups, fn->nfixups * sizeof *nf);
		fn->fixups = nf;
		fn->capfixups = cap;
	}
	fn->fixups[fn->nfixups++] = (struct a64_fixup){kind, word, target, addend, aux};
}

void a64_emit_b_lbl(struct a64_ctx *C, struct a64_fn *fn, uint32_t lbl)
{
	uint32_t w = fn->nwords;
	a64_emit(C, fn, a64_b(0));
	add_fixup(C, fn, A64FX_B26_LABEL, w, lbl, 0, 0);
}

void a64_emit_bcond_lbl(struct a64_ctx *C, struct a64_fn *fn, int cond, uint32_t lbl)
{
	uint32_t w = fn->nwords;
	a64_emit(C, fn, a64_b_cond(cond, 0));
	add_fixup(C, fn, A64FX_BCOND19_LABEL, w, lbl, 0, (uint32_t)cond);
}

void a64_emit_cbz_lbl(struct a64_ctx *C, struct a64_fn *fn, int sf, int rt, uint32_t lbl)
{
	uint32_t w = fn->nwords;
	a64_emit(C, fn, a64_cbz(sf, rt, 0));
	add_fixup(C, fn, A64FX_CBZ19_LABEL, w, lbl, 0, ((uint32_t)(sf & 1) << 5) | (uint32_t)(rt & 31));
}

void a64_emit_cbnz_lbl(struct a64_ctx *C, struct a64_fn *fn, int sf, int rt, uint32_t lbl)
{
	uint32_t w = fn->nwords;
	a64_emit(C, fn, a64_cbnz(sf, rt, 0));
	add_fixup(C, fn, A64FX_CBNZ19_LABEL, w, lbl, 0, ((uint32_t)(sf & 1) << 5) | (uint32_t)(rt & 31));
}

void a64_emit_tbz_lbl(struct a64_ctx *C, struct a64_fn *fn, int rt, unsigned bit, uint32_t lbl)
{
	uint32_t w = fn->nwords;
	a64_emit(C, fn, a64_tbz(rt, bit, 0));
	add_fixup(C, fn, A64FX_TBZ14_LABEL, w, lbl, 0, ((bit & 63u) << 5) | (uint32_t)(rt & 31));
}

void a64_emit_tbnz_lbl(struct a64_ctx *C, struct a64_fn *fn, int rt, unsigned bit, uint32_t lbl)
{
	uint32_t w = fn->nwords;
	a64_emit(C, fn, a64_tbnz(rt, bit, 0));
	add_fixup(C, fn, A64FX_TBNZ14_LABEL, w, lbl, 0, ((bit & 63u) << 5) | (uint32_t)(rt & 31));
}

void a64_emit_bl_sym(struct a64_ctx *C, struct a64_fn *fn, uint32_t sym)
{
	uint32_t w = fn->nwords;
	a64_emit(C, fn, a64_bl(0));
	add_fixup(C, fn, A64FX_BL26_SYM, w, sym, 0, 0);
}

void a64_emit_b_sym(struct a64_ctx *C, struct a64_fn *fn, uint32_t sym)
{
	uint32_t w = fn->nwords;
	a64_emit(C, fn, a64_b(0));
	add_fixup(C, fn, A64FX_B26_SYM, w, sym, 0, 0);
}

void a64_emit_adrp_add(struct a64_ctx *C, struct a64_fn *fn, int rd, uint32_t sym, int64_t addend)
{
	uint32_t w = fn->nwords;
	a64_emit(C, fn, a64_adrp(rd, 0));
	a64_emit(C, fn, a64_add_imm(1, rd, rd, 0, 0));
	add_fixup(C, fn, A64FX_ADRP_ADD, w, sym, addend, (uint32_t)rd);
}

void a64_emit_adrp_ldr_got(struct a64_ctx *C, struct a64_fn *fn, int rd, uint32_t got_sym)
{
	uint32_t w = fn->nwords;
	a64_emit(C, fn, a64_adrp(rd, 0));
	a64_emit(C, fn, a64_ldr_uimm(1, rd, rd, 0));
	add_fixup(C, fn, A64FX_ADRP_LDR_GOT, w, got_sym, 0, (uint32_t)rd);
}

void a64_emit_adrp_mem(struct a64_ctx *C, struct a64_fn *fn, int rbase, uint32_t mem_insn,
		       uint32_t scale, uint32_t sym, int64_t addend)
{
	uint32_t w = fn->nwords;
	a64_emit(C, fn, a64_adrp(rbase, 0));
	a64_emit(C, fn, mem_insn);
	add_fixup(C, fn, A64FX_ADRP_MEM, w, sym, addend, (scale << 5) | (uint32_t)(rbase & 31));
}

void a64_emit_call_import(struct a64_ctx *C, struct a64_fn *fn, const char *raw_name, const char *lib)
{
	uint32_t got_sym = a64_add_import(C, raw_name, lib);
	a64_emit_adrp_ldr_got(C, fn, A64_SCR0, got_sym);
	a64_emit(C, fn, a64_blr(A64_SCR0));
}

/* ---- Immediate & stack-slot emission helpers ----------------------------- */

void a64_emit_mov_imm(struct a64_ctx *C, struct a64_fn *fn, int sf, int rd, uint64_t val)
{
	if (!sf)
		val &= 0xFFFFFFFFULL;

	if (val == 0) {
		a64_emit(C, fn, a64_movz(sf, rd, 0, 0));
		return;
	}

	uint32_t nhw = sf ? 4u : 2u;
	uint16_t hw[4];
	uint32_t nzero = 0, nones = 0;
	for (uint32_t i = 0; i < nhw; i++) {
		hw[i] = (uint16_t)((val >> (16u * i)) & 0xFFFFu);
		if (hw[i] == 0)
			nzero++;
		else if (hw[i] == 0xFFFFu)
			nones++;
	}

	/* Single MOVZ if only one halfword is non-zero. */
	if (nzero == nhw - 1u) {
		for (uint32_t i = 0; i < nhw; i++) {
			if (hw[i] != 0) {
				a64_emit(C, fn, a64_movz(sf, rd, hw[i], i));
				return;
			}
		}
	}

	/* Single MOVN if at most one halfword is not 0xFFFF. */
	if (nones >= nhw - 1u) {
		for (uint32_t i = 0; i < nhw; i++) {
			if (hw[i] != 0xFFFFu) {
				a64_emit(C, fn, a64_movn(sf, rd, (uint16_t)~hw[i], i));
				return;
			}
		}
		a64_emit(C, fn, a64_movn(sf, rd, 0, 0));
		return;
	}

	/* Single ORR with logical bitmask immediate. */
	uint32_t imm13 = 0;
	if (a64_encode_bitmask(val, sf, &imm13)) {
		a64_emit(C, fn, a64_orr_imm(sf, rd, A64_XZR, imm13));
		return;
	}

	/* Multi-instruction sequence: choose MOVN + MOVK if more 0xFFFF halfwords, else MOVZ + MOVK. */
	if (nones > nzero) {
		int first = 1;
		for (uint32_t i = 0; i < nhw; i++) {
			if (hw[i] == 0xFFFFu)
				continue;
			if (first) {
				a64_emit(C, fn, a64_movn(sf, rd, (uint16_t)~hw[i], i));
				first = 0;
			} else {
				a64_emit(C, fn, a64_movk(sf, rd, hw[i], i));
			}
		}
	} else {
		int first = 1;
		for (uint32_t i = 0; i < nhw; i++) {
			if (hw[i] == 0)
				continue;
			if (first) {
				a64_emit(C, fn, a64_movz(sf, rd, hw[i], i));
				first = 0;
			} else {
				a64_emit(C, fn, a64_movk(sf, rd, hw[i], i));
			}
		}
	}
}

void a64_emit_add_imm(struct a64_ctx *C, struct a64_fn *fn, int rd, int rn, int64_t imm, int tmp)
{
	if (imm == 0) {
		if (rd != rn) {
			if (rd == A64_SP || rn == A64_SP)
				a64_emit(C, fn, a64_mov_sp(1, rd, rn));
			else
				a64_emit(C, fn, a64_mov_reg(1, rd, rn));
		}
		return;
	}
	int neg = imm < 0;
	uint64_t mag = neg ? (uint64_t)(-(imm + 1)) + 1u : (uint64_t)imm;
	if (mag < 4096u) {
		a64_emit(C, fn, neg ? a64_sub_imm(1, rd, rn, (uint32_t)mag, 0)
				    : a64_add_imm(1, rd, rn, (uint32_t)mag, 0));
		return;
	}
	if ((mag & 0xFFFu) == 0 && (mag >> 12) < 4096u) {
		a64_emit(C, fn, neg ? a64_sub_imm(1, rd, rn, (uint32_t)(mag >> 12), 1)
				    : a64_add_imm(1, rd, rn, (uint32_t)(mag >> 12), 1));
		return;
	}
	if (mag < (1u << 24)) {
		uint32_t hi = (uint32_t)(mag >> 12);
		uint32_t lo = (uint32_t)(mag & 0xFFFu);
		a64_emit(C, fn, neg ? a64_sub_imm(1, rd, rn, hi, 1)
				    : a64_add_imm(1, rd, rn, hi, 1));
		a64_emit(C, fn, neg ? a64_sub_imm(1, rd, rd, lo, 0)
				    : a64_add_imm(1, rd, rd, lo, 0));
		return;
	}
	a64_emit_mov_imm(C, fn, 1, tmp, mag);
	if (rd == A64_SP || rn == A64_SP) {
		a64_emit(C, fn, neg ? a64_sub_ext(1, rd, rn, tmp, A64_UXTX, 0)
				    : a64_add_ext(1, rd, rn, tmp, A64_UXTX, 0));
	} else {
		a64_emit(C, fn, neg ? a64_sub_reg(1, rd, rn, tmp, A64_LSL, 0)
				    : a64_add_reg(1, rd, rn, tmp, A64_LSL, 0));
	}
}

void a64_emit_sp_load_gpr(struct a64_ctx *C, struct a64_fn *fn, int sf, int rt, uint32_t off, int tmp)
{
	uint32_t scale = sf ? 8u : 4u;
	if ((off % scale) == 0 && (off / scale) < 4096u) {
		a64_emit(C, fn, a64_ldr_uimm(sf, rt, A64_SP, off));
		return;
	}
	a64_emit_add_imm(C, fn, tmp, A64_SP, (int64_t)off, tmp);
	a64_emit(C, fn, a64_ldr_uimm(sf, rt, tmp, 0));
}

void a64_emit_sp_store_gpr(struct a64_ctx *C, struct a64_fn *fn, int sf, int rt, uint32_t off, int tmp)
{
	uint32_t scale = sf ? 8u : 4u;
	if ((off % scale) == 0 && (off / scale) < 4096u) {
		a64_emit(C, fn, a64_str_uimm(sf, rt, A64_SP, off));
		return;
	}
	a64_emit_add_imm(C, fn, tmp, A64_SP, (int64_t)off, tmp);
	a64_emit(C, fn, a64_str_uimm(sf, rt, tmp, 0));
}

/* The low n bytes (1, 2, 4 or 8) of rt at sp + off: a packed stack
 * argument's (Darwin, a64_compute_abi). */
void a64_emit_sp_store_bytes(struct a64_ctx *C, struct a64_fn *fn, uint32_t n, int rt, uint32_t off, int tmp)
{
	if (n >= 4u) {
		a64_emit_sp_store_gpr(C, fn, n == 8u, rt, off, tmp);
		return;
	}
	int rn = A64_SP;
	if ((off % n) != 0 || (off / n) >= 4096u) {
		a64_emit_add_imm(C, fn, tmp, A64_SP, (int64_t)off, tmp);
		rn = tmp;
		off = 0;
	}
	a64_emit(C, fn, n == 1u ? a64_strb_uimm(rt, rn, off) : a64_strh_uimm(rt, rn, off));
}

void a64_emit_sp_load_fp(struct a64_ctx *C, struct a64_fn *fn, int sz, int rt, uint32_t off, int tmp)
{
	uint32_t scale = sz == A64_FP_Q ? 16u : sz == A64_FP_D ? 8u : 4u;
	if ((off % scale) == 0 && (off / scale) < 4096u) {
		a64_emit(C, fn, a64_ldr_fp_uimm(sz, rt, A64_SP, off));
		return;
	}
	a64_emit_add_imm(C, fn, tmp, A64_SP, (int64_t)off, tmp);
	a64_emit(C, fn, a64_ldr_fp_uimm(sz, rt, tmp, 0));
}

void a64_emit_sp_store_fp(struct a64_ctx *C, struct a64_fn *fn, int sz, int rt, uint32_t off, int tmp)
{
	uint32_t scale = sz == A64_FP_Q ? 16u : sz == A64_FP_D ? 8u : 4u;
	if ((off % scale) == 0 && (off / scale) < 4096u) {
		a64_emit(C, fn, a64_str_fp_uimm(sz, rt, A64_SP, off));
		return;
	}
	a64_emit_add_imm(C, fn, tmp, A64_SP, (int64_t)off, tmp);
	a64_emit(C, fn, a64_str_fp_uimm(sz, rt, tmp, 0));
}

/* ---- AAPCS64 / AAPCS64 Darwin Calling Convention ------------------------- */

/* The arguments of import name passed in registers: on Darwin those
 * before a variadic C function's "..." (the manifest's VARIADIC,
 * docs/host.md §9), the rest on the stack; elsewhere all n. */
uint32_t a64_import_fixed(const struct a64_ctx *C, const char *name, uint32_t n)
{
	const struct host_manifest *hm = C->hm;
	if (!C->darwin_abi || !hm || !name)
		return n;
	for (uint32_t i = 0; i < hm->nimports; i++) {
		const char *sym = hm->imports[i].symbol;
		if ((sym && sym[0] == '_' && !strcmp(sym + 1, name)) || !strcmp(hm->imports[i].name, name))
			return hm->imports[i].fixed < n ? hm->imports[i].fixed : n;
	}
	return n;
}

static int hfa_walk(struct type *t, int *bits, uint32_t *n, int depth)
{
	if (!t || depth > 8 || *n > 4)
		return -1;
	if (t->kind == TY_FLOAT) {
		if (*bits && *bits != t->bits)
			return -1;
		*bits = t->bits;
		(*n)++;
		return 0;
	}
	if (t->kind == TY_ARRAY && t->sub == ARR_FIXED) {
		if (t->len > 4)
			return -1;
		for (uint32_t i = 0; i < t->len; i++)
			if (hfa_walk(t->a, bits, n, depth + 1))
				return -1;
		return 0;
	}
	if (t->kind == TY_STRUCT || t->kind == TY_TUPLE) {
		struct type *ft[8];
		uint32_t offs[8];
		if (type_layout(t) != 0)
			return -1;
		uint32_t nf = type_fields(t, ft, offs, 8);
		if (nf == 0 || nf > 4)
			return -1;
		for (uint32_t i = 0; i < nf; i++)
			if (hfa_walk(ft[i], bits, n, depth + 1))
				return -1;
		return 0;
	}
	return -1;
}

uint32_t a64_hfa(struct type *t, int *dbl)
{
	int bits = 0;
	uint32_t n = 0;
	*dbl = 0;
	if (!t || (t->kind != TY_STRUCT && t->kind != TY_TUPLE) || hfa_walk(t, &bits, &n, 0) || n < 1 ||
	    n > 4 || (bits != 32 && bits != 64) || type_layout(t) != 0 || t->size != n * (uint32_t)bits / 8u)
		return 0;
	*dbl = bits == 64;
	return n;
}

void a64_compute_abi(const struct a64_ctx *C, const struct ir_func *f, struct a64_abi *a)
{
	memset(a, 0, sizeof *a);
	/* C's own aggregates of floats (docs/cabi.md §4.2): a C function, and a
	 * Gyr fn C calls (a #[c_callback] fn, an export), take and return them
	 * in v registers, as every caller of theirs passes them; a Gyr fn
	 * otherwise keeps its words */
	int c_abi = (f->flags & (IRF_EXTERN | IRF_CCALLBACK | IRF_EXPORT)) != 0;
	/* Darwin packs a C function's scalars on the stack: each takes its
	 * own size, aligned to it (a BOOL one byte, a short two), where
	 * AAPCS64 gives each eight (Apple's "Writing ARM64 code for Apple
	 * platforms"; a variadic import's "..." keeps eight, a64_sel.c) */
	int pack = C && C->darwin_abi && c_abi;
	a->np = f->nparams;
	for (uint32_t i = 0; i < IR_MAX_ARGS + 1; i++)
		a->reg[i] = -1;

	/* Return value handling. */
	if (f->sret) {
		struct type *rt = f->ret;
		uint32_t rsz = (rt && type_layout(rt) == 0) ? rt->size : 0;
		a->ret_size = rsz;
		int dbl = 0;
		uint32_t nh = c_abi ? a64_hfa(rt, &dbl) : 0;
		if (nh) {
			/* returned in v0..v(n-1) */
			a->ret_agg = 1;
			a->ret_hfa = (uint8_t)nh;
			a->ret_hfa_d = (uint8_t)dbl;
			a->ret_cls = A64C_NONE;
		} else if (rsz <= 16u) {
			a->ret_agg = 1;
			a->ret_cls = rsz > 8u ? A64C_PAIR : rsz > 0 ? A64C_GPR : A64C_NONE;
		} else {
			/* Indirect result location register x8 per AAPCS64. */
			a->ret_x8 = 1;
			a->ret_cls = A64C_NONE;
		}
	} else {
		a->ret_cls = (uint8_t)a64_reg_class(f->ret);
	}

	uint32_t ngpr = 0, nfpr = 0, stk = 0;
	uint32_t start_p = f->sret ? 1u : 0u;

	if (f->sret && a->np > 0) {
		a->cls[0] = A64C_GPR;
		a->nwords[0] = 1;
		a->reg[0] = a->ret_x8 ? A64_X8 : -1;
	}

	for (uint32_t j = start_p; j < a->np && j <= IR_MAX_ARGS; j++) {
		struct type *pt = j < f->nregs ? f->regs[j].ty : NULL;
		if (f->byval && f->byval[j]) {
			/* IR parameter j is a TY_REF to the aggregate passed by value. */
			struct type *agg = (pt && pt->kind == TY_REF) ? pt->a : pt;
			uint32_t sz = (agg && type_layout(agg) == 0) ? agg->size : 8u;
			a->byval[j] = 1;
			a->size[j] = sz;
			a->cls[j] = A64C_GPR;
			if (sz == 0) {
				a->nwords[j] = 0;
				continue;
			}
			int dbl = 0;
			uint32_t nh = c_abi ? a64_hfa(agg, &dbl) : 0;
			if (nh && nfpr + nh <= 8u) {
				/* an HFA: its members in consecutive v registers */
				a->hfa[j] = (uint8_t)nh;
				a->hfa_d[j] = (uint8_t)dbl;
				a->nwords[j] = (uint8_t)nh;
				a->reg[j] = (int8_t)nfpr;
				nfpr += nh;
				continue;
			}
			if (nh) {
				/* no room: the whole HFA on the stack, and no later float
				 * argument goes in a register (AAPCS64 C.3). Darwin
				 * packs f32 members at their natural size and alignment. */
				nfpr = 8u;
				uint32_t nw = (sz + 7u) / 8u;
				a->nwords[j] = (uint8_t)nw;
				stk = a64_align_up(stk, pack && !dbl ? 4u : 8u);
				a->stk_off[j] = stk;
				stk += pack ? sz : nw * 8u;
				continue;
			}
			if (sz <= 16u) {
				uint32_t nw = (sz + 7u) / 8u;
				a->nwords[j] = (uint8_t)nw;
				if (ngpr + nw <= 8u) {
					a->reg[j] = (int8_t)ngpr;
					ngpr += nw;
				} else {
					ngpr = 8u;
					stk = a64_align_up(stk, 8u);
					a->stk_off[j] = stk;
					stk += nw * 8u;
				}
			} else {
				/* AAPCS64: aggregates > 16B passed via pointer to caller copy. */
				a->byref[j] = 1;
				a->nwords[j] = 1;
				if (ngpr < 8u) {
					a->reg[j] = (int8_t)ngpr++;
				} else {
					stk = a64_align_up(stk, 8u);
					a->stk_off[j] = stk;
					stk += 8u;
				}
			}
			continue;
		}

		enum a64_rclass cls = a64_reg_class(pt);
		a->cls[j] = (uint8_t)cls;
		if (cls == A64C_NONE) {
			a->nwords[j] = 0;
			continue;
		}
		if (cls == A64C_F32 || cls == A64C_F64 || cls == A64C_V128) {
			uint32_t sz = cls == A64C_V128 ? 16u : pack && cls == A64C_F32 ? 4u : 8u;
			a->nwords[j] = 1;
			a->stk_sz[j] = (uint8_t)sz;
			if (nfpr < 8u) {
				a->reg[j] = (int8_t)nfpr++;
			} else {
				stk = a64_align_up(stk, sz);
				a->stk_off[j] = stk;
				stk += sz;
			}
			continue;
		}
		if (cls == A64C_PAIR) {
			a->nwords[j] = 2;
			if (ngpr + 2u <= 8u) {
				a->reg[j] = (int8_t)ngpr;
				ngpr += 2u;
			} else if (c_abi && ngpr == 7u) {
				/* A slice's pointer and length are separate C arguments.
				 * The pointer fits in x7 and the length goes on the stack. */
				a->reg[j] = (int8_t)ngpr++;
				stk = a64_align_up(stk, 8u);
				a->stk_off[j] = stk;
				stk += 8u;
			} else {
				ngpr = 8u;
				stk = a64_align_up(stk, 8u);
				a->stk_off[j] = stk;
				stk += 16u;
			}
			continue;
		}
		a->nwords[j] = 1;
		uint32_t ssz = pack && pt ? a64_scalar_size(pt) : 8u;
		if (ssz != 1u && ssz != 2u && ssz != 4u)
			ssz = 8u;
		a->stk_sz[j] = (uint8_t)ssz;
		if (ngpr < 8u) {
			a->reg[j] = (int8_t)ngpr++;
		} else {
			stk = a64_align_up(stk, ssz);
			a->stk_off[j] = stk;
			stk += ssz;
		}
	}

	a->stack_args = a64_align_up(stk, 16u);
}

/* ---- Static placement ---------------------------------------------------- */

static void place_statics(struct a64_ctx *C)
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
	uint32_t tcap[1 + A64_MAX_THREADS] = {0};
	for (uint32_t k = 0; k <= A64_MAX_THREADS; k++)
		C->tls_size[k] = A64_THREAD_HEADER;

	if (!ir->nstatics)
		return;

	C->statics = arena_alloc(C->a, ir->nstatics * sizeof *C->statics);
	C->static_sym = arena_alloc(C->a, ir->nstatics * sizeof *C->static_sym);
	C->capstatics = ir->nstatics;

	for (uint32_t i = 0; i < ir->nstatics; i++) {
		struct ir_static *s = ir->statics[i];
		uint32_t sz = 0, al = 1;
		/* The data stacks' region is no static of the image: _start maps it
		 * with its guard pages (docs/host.md §13.1), and the IR's global of
		 * it reads the base from __gyr_ds. */
		if (s == ir->ds_region)
			continue;
		if (s->thread && s->thread <= C->nthreads && s == ir->tds_region[s->thread])
			continue;   /* a thread's data stacks: [B + 8] (docs/threads.md §4) */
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
				/* what comptime's own layout does not take (a Critical<T>'s
				 * or an Atomic's value, quantities, floats), as the part
				 * backends lay it out; never silently zero */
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
							 "%s backend", s->name, "AArch64");
						C->errors++;
					}
				}
			}
		} else if (s->init) {
			/* Unsized array / string literal: serialize directly. */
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
		if (al == 0)
			al = 1;
		/* A static of a page or more starts on a page, as C's linkers place
		 * one: the kernel copies a read(2) into it at its best
		 * (bench/simd/notes.md). */
		if (C->hm && C->hm->page_size && sz >= C->hm->page_size && al < C->hm->page_size)
			al = C->hm->page_size;

		/* a thread program's own static: in its block, at an offset of
		 * its own, its initial bytes in the program's template
		 * (docs/threads.md §4) */
		if (s->thread && s->thread <= C->nthreads && s->space == IRS_RAM) {
			if (nrelocs) {
				error_at(s->sp, "the initial value of static %s holds a reference, which a "
					 "thread's own static cannot hold yet", s->name);
				C->errors++;
			}
			uint32_t k = s->thread, off = a64_align_up(C->tls_size[k], al);
			uint32_t need = off + sz - A64_THREAD_HEADER;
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
				memcpy(C->tls_tmpl[k] + off - A64_THREAD_HEADER, init, sz);
			C->tls_size[k] = off + sz;
			if (s->id < C->nstatic_ids) {
				C->tls_off_of_id[s->id] = off;
				C->tls_prog_of_id[s->id] = (uint8_t)k;
			}
			continue;
		}

		/* Classify section as the part backends do: what the IR places in
		 * flash -> .rodata; RAM with a non-zero init -> .data, else .bss. A
		 * RAM static need not be `var`: a Critical<T>, an Atomic<T> or a
		 * Pool changes through its methods. */
		uint8_t sect;
		int all_zero = 1;
		if (init) {
			for (uint32_t k = 0; k < sz; k++) {
				if (init[k] != 0) {
					all_zero = 0;
					break;
				}
			}
		}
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
		struct a64_static *st = &C->statics[idx];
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
		C->static_sym[idx] = a64_add_sym(C, A64SYM_STATIC, idx);
		if (s->name && !strcmp(s->name, "hal.host.ARGS") && sz == 24u)
			C->args_sym = C->static_sym[idx];
		if (s->name && !strcmp(s->name, "hal.host.HANDLED") && sz == 8u)
			C->handled_sym = C->static_sym[idx];
	}
}

/* ---- Per-function frame layout, prologue, body, epilogue ----------------- */

static void emit_save_pair_or_one(struct a64_ctx *C, struct a64_fn *fn, int is_fp,
				  int is_load, int r1, int r2, uint32_t off)
{
	if (r2 >= 0) {
		if (off <= 504u && (off & 7u) == 0) {
			if (is_fp)
				a64_emit(C, fn, is_load ? a64_ldp_fp(A64_FP_D, r1, r2, A64_SP, (int32_t)off)
							: a64_stp_fp(A64_FP_D, r1, r2, A64_SP, (int32_t)off));
			else
				a64_emit(C, fn, is_load ? a64_ldp(1, r1, r2, A64_SP, (int32_t)off)
							: a64_stp(1, r1, r2, A64_SP, (int32_t)off));
			return;
		}
		a64_emit_add_imm(C, fn, A64_SCR0, A64_SP, (int64_t)off, A64_SCR1);
		if (is_fp)
			a64_emit(C, fn, is_load ? a64_ldp_fp(A64_FP_D, r1, r2, A64_SCR0, 0)
						: a64_stp_fp(A64_FP_D, r1, r2, A64_SCR0, 0));
		else
			a64_emit(C, fn, is_load ? a64_ldp(1, r1, r2, A64_SCR0, 0)
						: a64_stp(1, r1, r2, A64_SCR0, 0));
		return;
	}
	if (is_fp) {
		if (is_load)
			a64_emit_sp_load_fp(C, fn, A64_FP_D, r1, off, A64_SCR0);
		else
			a64_emit_sp_store_fp(C, fn, A64_FP_D, r1, off, A64_SCR0);
	} else {
		if (is_load)
			a64_emit_sp_load_gpr(C, fn, 1, r1, off, A64_SCR0);
		else
			a64_emit_sp_store_gpr(C, fn, 1, r1, off, A64_SCR0);
	}
}

/* Where each IR register and slot of g's function lives, for the DWARF of
 * a host image (docs/debug.md §14): the allocator's register (DWARF
 * numbers: x0..x30 are 0..30, v0..v31 are 64..95) or spill slot, and the
 * slots' offsets above the stack pointer the prologue leaves, which is the
 * frame pointer minus fp_off. */
static void debug_locs(struct a64_cg *g)
{
	const struct ir_func *f = g->f;
	struct a64_fn *fn = g->fn;
	fn->fb_off = g->fp_off;
	fn->dbg_regs = arena_alloc(g->C->a, (f->nregs + 1) * sizeof *fn->dbg_regs);
	memset(fn->dbg_regs, 0, (f->nregs + 1) * sizeof *fn->dbg_regs);
	for (uint32_t r = 0; r < f->nregs; r++) {
		const struct a64_loc *l = &g->ra.loc[r];
		struct host_loc *d = &fn->dbg_regs[r];
		if (l->kind == A64L_STACK) {
			d->kind = HOST_LOC_FRAME;
			d->off = g->spill_base + l->off;
		} else if (l->kind == A64L_REG) {
			int fp = l->cls == A64C_F32 || l->cls == A64C_F64 || l->cls == A64C_V128;
			d->kind = HOST_LOC_REG;
			d->n = l->cls == A64C_PAIR ? 2 : 1;
			d->r[0] = (uint16_t)(l->r[0] + (fp ? 64u : 0u));
			d->r[1] = (uint16_t)l->r[1];
		}
	}
	fn->dbg_slots = arena_alloc(g->C->a, (f->nslots + 1) * sizeof *fn->dbg_slots);
	for (uint32_t s = 0; s < f->nslots; s++)
		fn->dbg_slots[s] = g->slot_off[s];
}

/* Pairs of accesses (docs/host.md §17, round 2): two loads (stores) of
 * 4 or 8 bytes next to each other in the code, through one base register,
 * at offsets one access apart (unsigned, the lower below 64 accesses), the
 * second no branch's target nor a relocation's: one ldp (stp). A load's
 * first destination is not the base, the two destinations differ. Then
 * the words after it move down one, and every index into them (labels,
 * fixups, line and trap marks, the body's start) with them. */
#define FWD_WINDOW 8   /* words from a store to the load it forwards to (pair_accesses) */

static int pair_kind(uint32_t w, uint32_t *rt, uint32_t *rn, uint32_t *imm);

/* May a store-to-load forward pass over w (pair_accesses)? A
 * data-processing instruction (immediate, register, or SIMD and FP: none
 * touches memory or branches) that writes neither t (the stored
 * register) nor b (the base): a flag-setting add or sub whose Rd is 31
 * writes xzr, not sp. */
static int fwd_passes(uint32_t w, uint32_t t, uint32_t b)
{
	uint32_t op0 = (w >> 25) & 0xFu, rd = w & 31u;
	/* a conditional branch out: the path that falls through is the one
	 * that reaches the load (b.cond, cbz, cbnz, tbz, tbnz) */
	if ((w & 0xFF000010u) == 0x54000000u || (w & 0x7E000000u) == 0x34000000u ||
	    (w & 0x7E000000u) == 0x36000000u)
		return 1;
	/* a load at an unsigned offset (no writeback): its register alone */
	if ((w & 0x3B000000u) == 0x39000000u) {
		int v = (w >> 26) & 1u;
		uint32_t opc = (w >> 22) & 3u;
		if (v ? (opc & 1u) : opc != 0u)
			return v || (rd != t && rd != b);
		return 0;   /* a store: it may write what the load reads */
	}
	if (!(op0 == 0x8 || op0 == 0x9 || op0 == 0x5 || op0 == 0xD || op0 == 0x7 || op0 == 0xF))
		return 0;
	if (rd == 31u && (w & (1u << 29)) &&
	    ((w & 0x1F800000u) == 0x11000000u || (w & 0x1F000000u) == 0x0B000000u))
		return 1;
	return rd != t && rd != b;
}

/* The base register b of a store at word k as sp + an offset: the
 * nearest earlier word that writes b is `add b, sp, #imm` (64 bits,
 * unshifted), within FWD_WINDOW words, none after it to k a branch's
 * target and each a store or an instruction fwd_passes. *base, *off
 * (the store's offset, already in *off) become sp and the sum. */
static void fwd_sp_base(const uint32_t *words, const uint8_t *pin, const uint8_t *gone, uint32_t k,
			uint32_t b, uint32_t *base, uint64_t *off)
{
	for (uint32_t m = k; m-- > 0 && m + FWD_WINDOW >= k;) {
		if (pin[m + 1u] || gone[m])
			return;
		uint32_t w = words[m];
		if ((w & 0xFFC00000u) == 0x91000000u && (w & 31u) == b) {
			if (((w >> 5) & 31u) != 31u)
				return;
			*base = 31u;
			*off += (w >> 10) & 0xFFFu;
			return;
		}
		uint32_t t = 0, n = 0, i = 0;
		int kd = pair_kind(w, &t, &n, &i);
		if (kd == 3 || kd == 4)
			continue;
		if (!fwd_passes(w, 32u, b))
			return;
	}
}

static int pair_kind(uint32_t w, uint32_t *rt, uint32_t *rn, uint32_t *imm)
{
	static const uint32_t ops[4] = {0xB9400000u, 0xF9400000u, 0xB9000000u, 0xF9000000u};
	for (int k = 0; k < 4; k++)
		if ((w & 0xFFC00000u) == ops[k]) {
			*rt = w & 31u;
			*rn = (w >> 5) & 31u;
			*imm = (w >> 10) & 0xFFFu;
			return k + 1;   /* 1 ldr w, 2 ldr x, 3 str w, 4 str x */
		}
	return 0;
}

/* A load or store at an unsigned offset, of a general register (pair_kind,
 * 1 to 4) or of a float one (5 ldr s, 6 ldr d, 7 str s, 8 str d). */
static int acc_kind(uint32_t w, uint32_t *rt, uint32_t *rn, uint32_t *imm)
{
	static const uint32_t ops[4] = {0xBD400000u, 0xFD400000u, 0xBD000000u, 0xFD000000u};
	int k = pair_kind(w, rt, rn, imm);
	if (k)
		return k;
	for (k = 0; k < 4; k++)
		if ((w & 0xFFC00000u) == ops[k]) {
			*rt = w & 31u;
			*rn = (w >> 5) & 31u;
			*imm = (w >> 10) & 0xFFFu;
			return k + 5;
		}
	return 0;
}

static int acc_load(int k) { return k == 1 || k == 2 || k == 5 || k == 6; }
static uint32_t acc_size(int k) { return k == 2 || k == 4 || k == 6 || k == 8 ? 8u : 4u; }

#define PAIR_WINDOW 8   /* words a load or store moves up to meet its pair (pair_accesses) */

/* Can the access at word j (kind kd, register t, base b, bytes [lo, hi))
 * move up over word w? w a data-processing instruction or an access at an
 * unsigned offset, none of whose register fields is t, which writes not b,
 * and an access only where the two cannot overlap (a load past a load; a
 * store, or anything past a store, through the same base, disjoint). */
static int hoist_passes(uint32_t w, int kd, uint32_t t, uint32_t b, uint64_t lo, uint64_t hi)
{
	uint32_t op0 = (w >> 25) & 0xFu;
	if ((w & 31u) == t || ((w >> 5) & 31u) == t || (w & 31u) == b)
		return 0;
	if ((w & 0x3B000000u) == 0x39000000u) {   /* Rt and Rn its only registers */
		uint32_t size = w >> 30, v = (w >> 26) & 1u, opc = (w >> 22) & 3u;
		int load = v ? (opc & 1u) : opc != 0u;
		uint32_t bytes = (v && size == 0 && opc >= 2) ? 16u : 1u << size;
		uint64_t mo = (uint64_t)((w >> 10) & 0xFFFu) * bytes;
		if (load && acc_load(kd))
			return 1;
		return ((w >> 5) & 31u) == b && (mo + bytes <= lo || mo >= hi);
	}
	if (((w >> 10) & 31u) == t || ((w >> 16) & 31u) == t)
		return 0;   /* any field that may name a register */
	return op0 == 0x8 || op0 == 0x9 || op0 == 0x5 || op0 == 0xD || op0 == 0x7 || op0 == 0xF;
}

/* Moves the access at word j up to word i + 1 (the words between one
 * down), with the fixups, line marks and trap marks of those words. */
static void hoist_word(struct a64_fn *fn, uint8_t *pin, uint32_t i, uint32_t j)
{
	uint32_t w = fn->words[j];
	memmove(&fn->words[i + 2u], &fn->words[i + 1u], (j - i - 1u) * sizeof *fn->words);
	memmove(&pin[i + 2u], &pin[i + 1u], j - i - 1u);
	fn->words[i + 1u] = w;
	pin[i + 1u] = 0;
	for (uint32_t k = 0; k < fn->nfixups; k++)
		if (fn->fixups[k].word > i && fn->fixups[k].word < j)
			fn->fixups[k].word++;
	for (uint32_t k = 0; k < fn->nlines; k++)
		if (fn->lines[k].word > i && fn->lines[k].word < j)
			fn->lines[k].word++;
}

/* Brings a load or store next to the earlier one of the same kind,
 * through the same base, one access apart, at most PAIR_WINDOW words
 * before it, when it may move over every word between (hoist_passes),
 * no branch's target, relocation or trap mark among them: the pair
 * pair_accesses then makes (round 3, docs/host.md §17). */
static void hoist_pairs(struct a64_fn *fn, uint8_t *pin, const uint8_t *tgt)
{
	uint32_t n = fn->nwords;
	for (uint32_t j = 2; j < n; j++) {
		uint32_t t = 0, b = 0, im = 0;
		int kd = acc_kind(fn->words[j], &t, &b, &im);
		if (!kd || pin[j] || tgt[j])
			continue;
		uint32_t sz = acc_size(kd);
		uint64_t lo = (uint64_t)im * sz, hi = lo + sz;
		/* already next to its pair: nothing to move */
		uint32_t t0 = 0, b0 = 0, i0 = 0;
		if (acc_kind(fn->words[j - 1u], &t0, &b0, &i0) == kd && b0 == b && (i0 == im + 1u || im == i0 + 1u))
			continue;
		for (uint32_t i = j - 1u; i-- > 0 && i + PAIR_WINDOW >= j;) {
			uint32_t w = fn->words[i + 1u];
			if (tgt[i + 1u] || pin[i + 1u] || !hoist_passes(w, kd, t, b, lo, hi))
				break;
			if (acc_kind(fn->words[i], &t0, &b0, &i0) != kd || b0 != b || pin[i] ||
			    !(i0 == im + 1u || im == i0 + 1u) || t0 == t ||
			    (acc_load(kd) && kd <= 2 && t0 == b))
				continue;
			int marked = 0;
			for (uint32_t k = 0; k < fn->ntraps && !marked; k++)
				marked = fn->traps[k].word > i && fn->traps[k].word <= j;
			if (!marked)
				hoist_word(fn, pin, i, j);
			break;
		}
	}
}

static void pair_accesses(struct a64_ctx *C, struct a64_fn *fn)
{
	uint32_t n = fn->nwords;
	if (n < 2)
		return;
	arena tmp = {0};
	uint8_t *pin = arena_alloc(&tmp, n + 1u);   /* a branch's target or a relocation's word */
	uint8_t *gone = arena_alloc(&tmp, n + 1u);
	memset(pin, 0, n + 1u);
	uint8_t *tgt = arena_alloc(&tmp, n + 1u);   /* a branch's target alone */
	memset(gone, 0, n + 1u);
	memset(tgt, 0, n + 1u);
	for (uint32_t l = 0; l < fn->nlabels; l++)
		if (fn->label_pos[l] < n)
			pin[fn->label_pos[l]] = tgt[fn->label_pos[l]] = 1;
	for (uint32_t k = 0; k < fn->nfixups; k++) {
		uint32_t w = fn->fixups[k].word;
		if (w < n)
			pin[w] = 1;
		if (w + 1u < n && (fn->fixups[k].kind == A64FX_ADRP_ADD ||
				   fn->fixups[k].kind == A64FX_ADRP_LDR_GOT ||
				   fn->fixups[k].kind == A64FX_ADRP_MEM))
			pin[w + 1u] = 1;   /* adrp's add or ldr/str */
	}
	hoist_pairs(fn, pin, tgt);
	int any = 0;
	/* A constant made again into the register that holds it, the same
	 * word (movz, movn, or orr of xzr and an immediate) up to FWD_WINDOW
	 * words before, every word between no branch's target and writing
	 * no register of that number (a store, a conditional branch out, or
	 * what fwd_passes lets through): gone (round 3: a constant
	 * rematerialised for each of two stores in a row, which then pair). */
	for (uint32_t k = 0; k + 1u < n; k++) {
		uint32_t w = fn->words[k], rd = w & 31u;
		int mov = ((w & 0x7F800000u) == 0x52800000u || (w & 0x7F800000u) == 0x12800000u ||
			   ((w & 0x7F800000u) == 0x32000000u && ((w >> 5) & 31u) == 31u)) && rd != 31u;
		if (!mov || pin[k])
			continue;
		for (uint32_t j = k + 1u; j < n && j <= k + FWD_WINDOW && !tgt[j]; j++) {
			uint32_t x = fn->words[j];
			if (x == w && !pin[j]) {
				gone[j] = 1;
				any = 1;
				continue;
			}
			int store = (x & 0x3B000000u) == 0x39000000u &&
				    (((x >> 26) & 1u) ? !((x >> 22) & 1u) : ((x >> 22) & 3u) == 0u);
			if (!store && !fwd_passes(x, rd, 32u))
				break;
		}
	}
	/* A load of what a store of the same size just wrote, at the same
	 * base and offset, up to FWD_WINDOW words on, none between a branch's
	 * target or anything but a data-processing instruction that writes
	 * neither the stored register nor the base: the stored register (a
	 * spilled value read back, docs/host.md §17). */
	for (uint32_t k = 0; k + 1u < n; k++) {
		uint32_t t1 = 0, n1 = 0, i1 = 0;
		int a = pair_kind(fn->words[k], &t1, &n1, &i1);
		if (!a || gone[k])
			continue;
		if (a <= 2) {
			/* a load of the frame (a spilled value): the same load again
			 * reads what it read */
			if (t1 == n1 || t1 == 31u || n1 != 31u)
				continue;
			a += 2;
		}
		uint32_t sz = a == 4 ? 8u : 4u;
		/* the store's address as sp + offset when its base is `add base,
		 * sp, #imm` a few words before (a slot's address) */
		uint32_t sb = n1;
		uint64_t so = (uint64_t)i1 * sz;
		if (n1 != 31u)
			fwd_sp_base(fn->words, tgt, gone, k, n1, &sb, &so);
		for (uint32_t j = k + 1u; j < n && j <= k + FWD_WINDOW && !tgt[j] && !gone[j]; j++) {
			uint32_t t2 = 0, n2 = 0, i2 = 0;
			int b = pair_kind(fn->words[j], &t2, &n2, &i2);
			if (b == a - 2 && !pin[j] && ((n2 == n1 && i2 == i1) || (n2 == sb && (uint64_t)i2 * sz == so))) {
				if (t2 == t1)
					gone[j] = 1;
				else
					fn->words[j] = a64_mov_reg(a == 4, (int)t2, (int)t1);
				any = 1;
				break;
			}
			if (!fwd_passes(fn->words[j], t1, n1) || (sb != n1 && !fwd_passes(fn->words[j], t1, sb)))
				break;
		}
	}
	for (uint32_t k = 0; k + 1u < n; k++) {
		uint32_t t1 = 0, n1 = 0, i1 = 0, t2 = 0, n2 = 0, i2 = 0;
		if (gone[k])
			continue;
		uint32_t k2 = k + 1u;   /* the next word left (a constant made again is gone) */
		while (k2 < n && gone[k2])
			k2++;
		if (k2 >= n)
			break;
		int a = acc_kind(fn->words[k], &t1, &n1, &i1);
		int b = acc_kind(fn->words[k2], &t2, &n2, &i2);
		if (!a || a != b || n1 != n2 || pin[k2] || tgt[k2])
			continue;
		int load = acc_load(a), sf = acc_size(a) == 8u, fp = a >= 5;
		uint32_t lo, rlo, rhi;
		if (i2 == i1 + 1u) {
			lo = i1;
			rlo = t1;
			rhi = t2;
		} else if (i1 == i2 + 1u) {
			lo = i2;
			rlo = t2;
			rhi = t1;
		} else {
			continue;
		}
		if (lo > 63u)
			continue;
		if (load && ((!fp && t1 == n1) || t1 == t2))
			continue;   /* the first load would change the base, or one register twice */
		uint32_t sz = sf ? 8u : 4u;
		int fsz = sf ? A64_FP_D : A64_FP_S;
		if (fp)   /* round 3: two floats' accesses, one ldp or stp of s or d */
			fn->words[k] = load ? a64_ldp_fp(fsz, (int)rlo, (int)rhi, (int)n1, (int32_t)(lo * sz))
					    : a64_stp_fp(fsz, (int)rlo, (int)rhi, (int)n1, (int32_t)(lo * sz));
		else
			fn->words[k] = load ? a64_ldp(sf, (int)rlo, (int)rhi, (int)n1, (int32_t)(lo * sz))
					    : a64_stp(sf, (int)rlo, (int)rhi, (int)n1, (int32_t)(lo * sz));
		gone[k2] = 1;
		any = 1;
		k = k2;
	}
	if (!any) {
		arena_free(&tmp);
		return;
	}
	/* the words moved down; map[k]: k's new index (a gone word: the next one's) */
	uint32_t *map = arena_alloc(&tmp, (n + 1u) * sizeof *map);
	uint32_t m = 0;
	for (uint32_t k = 0; k < n; k++) {
		map[k] = m;
		if (!gone[k])
			fn->words[m++] = fn->words[k];
	}
	map[n] = m;
	fn->nwords = m;
	for (uint32_t l = 0; l < fn->nlabels; l++)
		if (fn->label_pos[l] <= n)
			fn->label_pos[l] = map[fn->label_pos[l]];
	for (uint32_t k = 0; k < fn->nfixups; k++)
		fn->fixups[k].word = map[fn->fixups[k].word];
	for (uint32_t k = 0; k < fn->nlines; k++)
		fn->lines[k].word = map[fn->lines[k].word <= n ? fn->lines[k].word : n];
	for (uint32_t k = 0; k < fn->ntraps; k++)
		fn->traps[k].word = map[fn->traps[k].word];
	fn->body_word = map[fn->body_word <= n ? fn->body_word : n];
	(void)C;
	arena_free(&tmp);
}

/* The frame's save area (compile_func's layout): the record when
 * save_fp_lr, at the bottom when low, the callee-saved registers. */
struct a64_saves {
	int low, save_fp_lr, nsgpr, nsfpr;
	int sgpr[10], sfpr[8];
};

static void emit_prologue(const struct a64_cg *g, const struct a64_saves *s)
{
	struct a64_ctx *C = g->C;
	struct a64_fn *fn = g->fn;
	if (g->frame == 0)
		return;
	if (s->low) {
		if (g->frame <= 504u) {
			a64_emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -(int32_t)g->frame));
		} else {
			a64_emit_add_imm(C, fn, A64_SP, A64_SP, -(int64_t)g->frame, A64_SCR0);
			a64_emit(C, fn, a64_stp(1, A64_FP, A64_LR, A64_SP, 0));
		}
		a64_emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
	} else if (s->save_fp_lr && g->frame == 16u && s->nsfpr == 0 && s->nsgpr == 0) {
		a64_emit(C, fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -16));
		a64_emit(C, fn, a64_mov_sp(1, A64_FP, A64_SP));
		return;
	} else {
		a64_emit_add_imm(C, fn, A64_SP, A64_SP, -(int64_t)g->frame, A64_SCR0);
		if (s->save_fp_lr) {
			emit_save_pair_or_one(C, fn, 0, 0, A64_FP, A64_LR, g->fp_off);
			a64_emit_add_imm(C, fn, A64_FP, A64_SP, (int64_t)g->fp_off, A64_SCR0);
		}
	}
	for (int k = 0; k < s->nsgpr; k += 2) {
		int r2 = (k + 1 < s->nsgpr) ? s->sgpr[k + 1] : -1;
		emit_save_pair_or_one(C, fn, 0, 0, s->sgpr[k], r2, g->save_gpr_off + (uint32_t)k * 8u);
	}
	for (int k = 0; k < s->nsfpr; k += 2) {
		int r2 = (k + 1 < s->nsfpr) ? s->sfpr[k + 1] : -1;
		emit_save_pair_or_one(C, fn, 1, 0, s->sfpr[k], r2, g->save_fpr_off + (uint32_t)k * 8u);
	}
}

static void emit_epilogue(const struct a64_cg *g, const struct a64_saves *s)
{
	struct a64_ctx *C = g->C;
	struct a64_fn *fn = g->fn;
	if (g->frame == 0)
		return;
	if (s->save_fp_lr && !s->low && g->frame == 16u && s->nsfpr == 0 && s->nsgpr == 0) {
		a64_emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 16));
		return;
	}
	for (int k = 0; k < s->nsfpr; k += 2) {
		int r2 = (k + 1 < s->nsfpr) ? s->sfpr[k + 1] : -1;
		emit_save_pair_or_one(C, fn, 1, 1, s->sfpr[k], r2, g->save_fpr_off + (uint32_t)k * 8u);
	}
	for (int k = 0; k < s->nsgpr; k += 2) {
		int r2 = (k + 1 < s->nsgpr) ? s->sgpr[k + 1] : -1;
		emit_save_pair_or_one(C, fn, 0, 1, s->sgpr[k], r2, g->save_gpr_off + (uint32_t)k * 8u);
	}
	if (s->low) {
		if (g->frame <= 504u) {
			a64_emit(C, fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, (int32_t)g->frame));
		} else {
			a64_emit(C, fn, a64_ldp(1, A64_FP, A64_LR, A64_SP, 0));
			a64_emit_add_imm(C, fn, A64_SP, A64_SP, (int64_t)g->frame, A64_SCR0);
		}
		return;
	}
	if (s->save_fp_lr)
		emit_save_pair_or_one(C, fn, 0, 1, A64_FP, A64_LR, g->fp_off);
	a64_emit_add_imm(C, fn, A64_SP, A64_SP, (int64_t)g->frame, A64_SCR0);
}

static void compile_func(struct a64_ctx *C, struct ir_func *f, uint32_t fn_idx)
{
	struct a64_cg g;
	memset(&g, 0, sizeof g);
	g.C = C;
	g.f = f;
	g.fn = &C->fns[fn_idx];
	g.abi = &C->abi[f->mark];
	g.res_slot = UINT32_MAX;

	/* Shrink-wrapping (docs/host.md §17): f with its frameless blocks and
	 * the landings where the prologue goes, if R's values all get
	 * caller-saved registers; else f as it was. */
	struct ir_func *const f0 = f;
	uint8_t *swr = NULL;
	struct ir_func *wf = a64_sw_prepare(C, f, g.abi, &swr);
	if (wf)
		f = g.f = wf;
again:
	g.slot_of = NULL;   /* the selector's tables, per function body */
	g.fconst = NULL;
	g.fconst_ok = NULL;
	/* Count per-reg uses for cmp+cbr fusion. */
	g.uses = arena_alloc(C->a, (f->nregs + 1) * sizeof *g.uses);
	memset(g.uses, 0, (f->nregs + 1) * sizeof *g.uses);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			for (uint32_t k = 0; k < in->n; k++) {
				if (in->a[k].kind == IRO_REG && in->a[k].reg < f->nregs)
					g.uses[in->a[k].reg]++;
			}
			if (in->sret != IR_NONE && in->sret < f->nregs)
				g.uses[in->sret]++;
		}
	}

	/* Bounds, byte loads combined (their roots read the array and the
	 * index: the allocator keeps those live to there), registers. */
	/* values of one or two bytes only stores of their size read: their
	 * bits above the size are never looked at (docs/host.md §17) */
	g.stored_only = arena_alloc(C->a, f->nregs + 1u);
	memset(g.stored_only, 0, f->nregs + 1u);
	for (uint32_t r = 0; r < f->nregs; r++) {
		const struct type *t = f->regs[r].ty;
		g.stored_only[r] = (uint8_t)(g.uses[r] && t && t->kind == TY_INT && !a64_is_endian_be(t) &&
					     a64_reg_class(t) == A64C_GPR && a64_scalar_size(t) <= 2u &&
					     !C->check_roots && r >= f->nparams);
	}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++) {
				if (in->a[k].kind != IRO_REG || in->a[k].reg >= f->nregs)
					continue;
				uint32_t r = in->a[k].reg;
				if (!(in->op == IR_STORE && k == 1 && in->space != IRS_IO))
					g.stored_only[r] = 0;
			}
			if (in->sret != IR_NONE && in->sret < f->nregs)
				g.stored_only[in->sret] = 0;
		}
	g.ub = NULL;
	g.comb = NULL;
	a64_bounds(&g);
	a64_combine(&g);
	a64_ra_run(C, f, g.abi, g.comb, &g.ra);
	if (swr && !a64_sw_ok(C, f, &g.ra, swr)) {
		f = g.f = f0;
		swr = NULL;
		goto again;
	}
	g.sw_r = swr;
	/* the landings: where an R block branches outside R */
	uint8_t *land = NULL;
	int nland = 0;
	if (swr) {
		land = arena_alloc(C->a, f->nblocks + 1u);
		memset(land, 0, f->nblocks + 1u);
		for (uint32_t b = 0; b < f->nblocks; b++) {
			const struct ir_block *bb = &f->blocks[b];
			if (!swr[b] || !bb->n)
				continue;
			const struct ir_insn *t = &bb->ins[bb->n - 1];
			for (uint32_t k = 0; k < t->nsucc; k++)
				if (t->succ[k] < f->nblocks && !swr[t->succ[k]] && !land[t->succ[k]]) {
					land[t->succ[k]] = 1;
					nland++;
				}
		}
	}

	/* Compute outgoing stack arg & call-temporary sizes across all calls in f. */
	uint32_t max_out = 0, max_ct = 0;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			if (in->op == IR_INTRINSIC && in->aux == IRI_IMPORT && in->name) {
				/* a variadic import's arguments after its fixed ones (Darwin) */
				uint32_t fx = a64_import_fixed(C, in->name, in->n);
				uint32_t out = a64_align_up(8u * (in->n - fx), 16u);
				if (out > max_out)
					max_out = out;
			}
			/* A dispatch call has the body's ABI. As in gen_call, its
			 * first operand is the pointer, before the actual arguments. */
			int call_ptr = in->op == IR_INTRINSIC && in->aux == IRI_CALL_PTR;
			if ((in->op != IR_CALL && !call_ptr) || !in->callee)
				continue;
			const struct a64_abi *ca = &C->abi[in->callee->mark];
			if (ca->stack_args > max_out)
				max_out = ca->stack_args;
			uint32_t ct = 0;
			uint32_t po = in->callee->sret ? 1u : 0u;
			uint32_t base = call_ptr ? 1u : 0u;
			for (uint32_t k = 0; k + base < in->n && k + po < ca->np; k++) {
				uint32_t j = k + po;
				if (ca->byval[j] && ca->size[j])
					ct += a64_align_up(ca->size[j], 16u);
			}
			if (ct > max_ct)
				max_ct = ct;
		}
	}

	/* Frame layout from sp = 0 upward. With no outgoing stack arguments,
	 * the frame record (x29, x30) and the callee-saved registers sit at the
	 * bottom (docs/host.md §17): `stp x29, x30, [sp, #-frame]!` makes the
	 * frame and saves the pair at once, `ldp …, [sp], #frame` undoes both,
	 * and every save is within stp's reach. */
	struct a64_saves sv;
	memset(&sv, 0, sizeof sv);
	sv.save_fp_lr = g.ra.has_call || (C->flags & HOST_OPT_DEBUG) != 0;
	sv.low = sv.save_fp_lr && max_out == 0;
	for (int r = 8; r <= 15; r++) {
		if ((g.ra.saved_fprs >> r) & 1u)
			sv.sfpr[sv.nsfpr++] = r;
	}
	for (int r = 19; r <= 28; r++) {
		if ((g.ra.saved_gprs >> r) & 1u)
			sv.sgpr[sv.nsgpr++] = r;
	}
	const int save_fp_lr = sv.save_fp_lr, low = sv.low, nsgpr = sv.nsgpr, nsfpr = sv.nsfpr;
	uint32_t off = 0;
	if (low) {
		g.fp_off = 0;
		g.save_gpr_off = 16u;
		g.save_fpr_off = 16u + (uint32_t)nsgpr * 8u;
		off = g.save_fpr_off + (uint32_t)nsfpr * 8u;
	}
	g.outgoing = max_out;
	off += max_out;

	g.calltmp_base = a64_align_up(off, 16u);
	off = g.calltmp_base + max_ct;

	if (g.abi->ret_agg && g.abi->ret_size > 0) {
		off = a64_align_up(off, 8u);
		g.res_slot = off;
		off += a64_align_up(g.abi->ret_size, 8u);
	}

	/* Callee save slots for byval parameters arriving in registers (<= 16B). */
	g.psave = arena_alloc(C->a, (g.abi->np + 1) * sizeof *g.psave);
	for (uint32_t j = 0; j < g.abi->np; j++) {
		g.psave[j] = UINT32_MAX;
		if (g.abi->byval[j] && !g.abi->byref[j] && g.abi->reg[j] >= 0 && g.abi->size[j] > 0) {
			off = a64_align_up(off, 8u);
			g.psave[j] = off;
			off += a64_align_up(g.abi->size[j], 8u);
		}
	}

	/* IR stack slots (f->slots[]). */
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
		off = a64_align_up(off, al);
		g.slot_off[s] = off;
		off += sz ? sz : 1u;
	}

	/* RA spill slots. */
	g.spill_base = a64_align_up(off, 16u);
	off = g.spill_base + g.ra.spill_bytes;

	/* Callee-saved FPRs (v8..v15) and GPRs (x19..x28), and the frame
	 * record, at the top (when not at the bottom). */
	if (!low) {
		g.save_fpr_off = a64_align_up(off, 8u);
		off = g.save_fpr_off + (uint32_t)nsfpr * 8u;

		g.save_gpr_off = a64_align_up(off, 8u);
		off = g.save_gpr_off + (uint32_t)nsgpr * 8u;
	}

	if (save_fp_lr && !low) {
		off = a64_align_up(off, 16u);
		g.fp_off = off;
		off += 16u;
	}

	g.frame = a64_align_up(off, 16u);
	g.fn->stack_frame = g.frame;

	/* Create block labels and epilogue label. */
	g.blk_lbl = arena_alloc(C->a, (f->nblocks + 1) * sizeof *g.blk_lbl);
	for (uint32_t b = 0; b < f->nblocks; b++)
		g.blk_lbl[b] = a64_label_new(C, g.fn);
	g.epi_lbl = a64_label_new(C, g.fn);

	/* A library's lazy start (docs/export.md §11.3): an export's first call
	 * reserves the data stacks, before its frame; x16 is free at an entry. */
	if (C->is_lib && g.fn->is_export && C->bss_ds_base_sym != UINT32_MAX) {
		uint32_t started = a64_label_new(C, g.fn);
		a64_emit_adrp_add(C, g.fn, A64_X16, C->bss_ds_base_sym, 0);
		a64_emit(C, g.fn, a64_ldr_uimm(1, A64_X16, A64_X16, 0));
		a64_emit_cbnz_lbl(C, g.fn, 1, A64_X16, started);
		a64_emit(C, g.fn, a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -16));
		a64_emit_bl_sym(C, g.fn, a64_need_helper(C, A64H_LIB_START));
		a64_emit(C, g.fn, a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 16));
		a64_label_place(g.fn, started);
	}

	/* ---- Prologue (at the entry, or in each landing when shrink-wrapped) ---- */
	if (!swr)
		emit_prologue(&g, &sv);
	else if (!nland)
		g.fn->stack_frame = 0;   /* never made: the whole function runs without it */

	/* Parameter moves from incoming ABI locations into RA locations. */
	a64_gen_entry(&g);
	g.fn->body_word = g.fn->nwords;
	if (C->flags & HOST_OPT_DEBUG)
		debug_locs(&g);

	/* ---- Basic blocks ---- */
	a64_simd_prepare(&g);   /* the address computations NEON's accesses fold (docs/simd.md §6) */
	for (uint32_t b = 0; b < f->nblocks; b++) {
		a64_label_place(g.fn, g.blk_lbl[b]);
		if (land && land[b])
			emit_prologue(&g, &sv);
		const struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			int folded = 0;   /* into an earlier instruction (a64_simd.c) */
			for (uint32_t k = 0; k < g.nskip && !folded; k++)
				if (g.skip_at[k] == g.ra.pos[b] + i) {
					g.skip_at[k] = g.skip_at[--g.nskip];
					folded = 1;
				}
			if (folded || (g.skip_pos && g.skip_pos[g.ra.pos[b] + i]))
				continue;
			g.skip_next = 0;
			if (g.ra.novr)
				a64_ovr_loads(&g, b, i);
			if (g.comb && g.comb[g.ra.pos[b] + i].skip)
				continue;   /* a byte load a combined one replaces */
			a64_gen_insn(&g, b, i);
			if (g.skip_next)
				i += (uint32_t)g.skip_next;
		}
		a64_trap_stubs(&g, 0);
	}

	/* ---- Epilogue (none when nothing sets up the frame) ---- */
	a64_label_place(g.fn, g.epi_lbl);
	if (swr && !nland) {
		a64_trap_stubs(&g, 1);
		if ((C->flags & HOST_OPT_SPEED) && !(C->flags & HOST_OPT_DEBUG))
			pair_accesses(C, g.fn);
		return;
	}
	emit_epilogue(&g, &sv);
	a64_emit(C, g.fn, a64_ret(A64_LR));
	a64_trap_stubs(&g, 1);
	if ((C->flags & HOST_OPT_SPEED) && !(C->flags & HOST_OPT_DEBUG))
		pair_accesses(C, g.fn);
}

/* ---- Public build driver ------------------------------------------------- */

struct a64_image *a64_build(struct ir_program *ir, const struct host_manifest *hm, unsigned flags,
			    const char *ident)
{
	if (!ir || !hm)
		return NULL;
	if (hm->os == HOST_OS_ANDROID && (!(flags & HOST_OPT_LIB) || (flags & HOST_OPT_SHARED))) {
		error_plain("%s: use build --lib for an ELF object (.o) or static archive (.a), "
			    "or build --bundle for an APK", hm->name);
		return NULL;
	}
	/* iOS uses Apple's linker and startup code. The built-in executable
	 * and dylib writer emits macOS load commands and signatures. */
	if (host_is_ios(hm) && (!(flags & HOST_OPT_LIB) || (flags & HOST_OPT_SHARED))) {
		error_plain("%s: use build --lib for a Mach-O object (.o) or static archive (.a), "
			    "or build --bundle for an iOS app", hm->name);
		return NULL;
	}

	/* Rewrite variable-mode enum IR_NEXT_VARIANT first (matches avr/thumb/rv32). */
	ir_select_variants(ir);

	/* Run opt = "speed" or size/default IR passes when requested. */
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
	img->is_lib = (flags & HOST_OPT_LIB) != 0;
	img->is_shared = img->is_lib && (flags & HOST_OPT_SHARED) != 0;
	img->is_dynamic = (flags & HOST_OPT_DYNAMIC) != 0 || host_is_darwin(hm);
	img->object_lines = (flags & HOST_OPT_LINES) != 0;
	img->check_roots = (flags & HOST_OPT_CHECK_ROOTS) != 0;

	struct a64_ctx C;
	memset(&C, 0, sizeof C);
	C.a = &img->a;
	C.img = img;
	C.ir = ir;
	C.hm = hm;
	C.flags = flags;
	C.darwin_abi = hm->abi == HOST_ABI_AAPCS64_DARWIN;
	C.is_darwin = host_is_darwin(hm);
	C.reserve_x18 = C.darwin_abi || (hm->reserved_reg && !strcmp(hm->reserved_reg, "x18"));
	C.is_dynamic = img->is_dynamic;
	C.is_lib = img->is_lib;
	C.is_shared = img->is_shared;
	C.check_roots = img->check_roots;
	/* the libraries an image that imports needs (docs/host.md §19.1) */
	for (uint32_t k = 0; k < hm->nneeded; k++)
		add_needed(&C, hm->needed[k]);
	C.start_fn_idx = UINT32_MAX;
	C.main_sym = UINT32_MAX;
	C.bss_ds_base_sym = UINT32_MAX;
	C.bss_test_case_sym = UINT32_MAX;
	C.args_sym = UINT32_MAX;
	C.handled_sym = UINT32_MAX;
	/* the signals the program handles (docs/host.md §16): on a host, an
	 * interrupt is a signal, and masking interrupts blocks these */
	for (uint32_t k = 0; k < ir->nvectors; k++)
		if (ir->vectors[k].fn && ir->vectors[k].number > 0 && ir->vectors[k].number <= 64)
			C.sigmask |= UINT64_C(1) << (ir->vectors[k].number - 1);
	C.ident = ident;
	C.bss_test_verdict_sym = UINT32_MAX;
	C.bss_stack_sym = UINT32_MAX;
	C.stack_need_sym = UINT32_MAX;
	C.bss_altstack_sym = UINT32_MAX;
	C.trap_tab_sym = UINT32_MAX;
	C.test_msg_sym = UINT32_MAX;
	C.bss_bench_sym = UINT32_MAX;
	C.bss_mincore_sym = UINT32_MAX;
	C.bss_cpu_sym = UINT32_MAX;
	C.bss_tkey_sym = UINT32_MAX;
	C.bss_prof_sym = UINT32_MAX;
	C.bss_prof_out_sym = UINT32_MAX;
	C.nthreads = ir->nthreads < A64_MAX_THREADS ? ir->nthreads : A64_MAX_THREADS;
	for (uint32_t k = 0; k <= A64_MAX_THREADS; k++)
		C.tdesc_sym[k] = UINT32_MAX;
	for (int h = 0; h < A64H__COUNT; h++)
		C.helper_sym[h] = UINT32_MAX;

	/* Assign marks and precompute ABI + symbols for all IR functions. */
	C.fn_sym = arena_alloc(C.a, (ir->nfuncs + 1) * sizeof *C.fn_sym);
	C.fn_idx = arena_alloc(C.a, (ir->nfuncs + 1) * sizeof *C.fn_idx);
	C.abi = arena_alloc(C.a, (ir->nfuncs + 1) * sizeof *C.abi);

	/* Reserve _start as function 0 for executables so entry_offset is 0. */
	if (!C.is_lib) {
		struct a64_fn *sfn = a64_new_fn(&C, "_start", NULL, &C.start_fn_idx);
		sfn->is_start = 1;
	}

	int start_found = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		f->mark = i;
		C.fn_idx[i] = UINT32_MAX;
		a64_compute_abi(&C, f, &C.abi[i]);
		if (f->flags & IRF_EXTERN) {
			/* External C symbol: bound through GOT. */
			C.fn_sym[i] = a64_add_import(&C, ir_csym(f), "");
			continue;
		}
		if (!(f->flags & IRF_LOWERED) || !f->nblocks) {
			C.fn_sym[i] = UINT32_MAX;
			continue;
		}
		uint32_t fi = 0;
		/* C calls an export by its declaration's name even when it
		 * comes from a module (for example UIKit's frame callback). */
		const char *name = (f->flags & IRF_EXPORT) ? ir_csym(f) : f->name;
		struct a64_fn *fn = a64_new_fn(&C, name ? name : "<fn>", f, &fi);
		fn->is_export = (f->flags & IRF_EXPORT) != 0;
		C.fn_idx[i] = fi;
		C.fn_sym[i] = a64_add_sym(&C, A64SYM_FUNC, fi);
		/* the executor's run when main is async (docs/exec.md §16), else
		 * main; a thread program's are its own (docs/threads.md §2) */
		if (f->thread) {
		} else if (f->flags & IRF_START) {
			C.main_sym = C.fn_sym[i];
			start_found = 1;
		} else if (!start_found && ((f->flags & IRF_MAIN) || (f->name && !strcmp(f->name, "main")))) {
			if (C.main_sym == UINT32_MAX || (f->flags & IRF_MAIN))
				C.main_sym = C.fn_sym[i];
		}
	}

	C.linux_pthreads = C.nthreads && !C.is_darwin && C.is_dynamic;
	if (C.linux_pthreads)   /* separate from libc before glibc 2.34 */
		add_needed(&C, "libpthread.so.0");

	/* Place statics into rodata/data/bss buckets. */
	place_statics(&C);
	if (C.nthreads)
		a64_thread_descs(&C);   /* docs/threads.md §7 */

	/* Allocate data-stack runtime metadata in BSS only if needed. */
	if (ir->nds > 0)
		C.bss_ds_base_sym = a64_add_bss(&C, 16u, 8u); /* [0]=base, [8]=size */
	if (flags & HOST_OPT_TEST) {
		C.bss_test_case_sym = a64_add_bss(&C, 8u, 8u);
		C.bss_test_verdict_sym = a64_add_bss(&C, 8u, 8u);
	}

	/* Compile all lowered IR functions. */
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (C.fn_idx[i] != UINT32_MAX)
			compile_func(&C, f, C.fn_idx[i]);
	}

	/* Emit _start entry point (for executables) and on-demand runtime helpers. */
	if (!C.is_lib)
		a64_emit_start(&C);
	a64_emit_helpers(&C);
	a64_finish_stack(&C);
	if ((flags & HOST_OPT_MEASURE) && !C.errors && !C.img->stack_bound)
		C.img->stack_bound = a64_stack_bound(&C);
	if (C.is_lib)
		a64_export_depths(&C);

	if (C.errors) {
		a64_image_free(img);
		return NULL;
	}

	/* Propagate dynamic flag (imports may have flipped C.is_dynamic on Linux). */
	img->is_dynamic = C.is_dynamic;

	/* Two-pass linking & ELF64 / Mach-O packaging. */
	if (a64_link_and_emit(&C) != 0) {
		a64_image_free(img);
		return NULL;
	}

	return img;
}

void a64_image_free(struct a64_image *img)
{
	if (!img)
		return;
	arena_free(&img->a);
	free(img);
}
