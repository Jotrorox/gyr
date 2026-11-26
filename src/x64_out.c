/* x86-64 branch relaxation, RIP-relative linking, and ELF64 emission
 * (Phase 4, Task 69).
 *
 * Intra-function conditional/unconditional branches relax cleanly between
 * 2-byte rel8 and 5/6-byte rel32 before ELF64 section layout is computed.
 * Cross-function calls (call rel32) and RIP-relative accesses ([rip+disp32])
 * have fixed byte widths regardless of displacement, so final encoding
 * completes in a single pass once elf64_*_layout() supplies exact vaddrs. */

#include "x64_impl.h"

#include "diag.h"

#include <limits.h>
#include <string.h>

static uint64_t align_up64(uint64_t v, uint64_t a)
{
	if (a <= 1u)
		return v;
	return (v + a - 1u) & ~(a - 1u);
}

/* Encodes a single x64_mi into buf (must hold at least 16 bytes) using `disp`
 * as the relative displacement for branch / call / RIP-relative forms. */
static size_t encode_mi(const struct x64_mi *m, uint8_t *buf, int32_t disp)
{
	switch (m->kind) {
	case XM_LABEL:
	case XM_BLOCK:
		return 0;
	case XM_RAW:
		memcpy(buf, &m->imm, m->sz);
		return m->sz;
	case XM_MOV_RR:
		return x64_mov_rr(buf, m->sz, m->rd, m->rs);
	case XM_MOV_RI32:
		return x64_mov_ri32(buf, m->sz, m->rd, (int32_t)m->imm);
	case XM_MOV_RI64:
		return x64_mov_ri64(buf, m->rd, (uint64_t)m->imm);
	case XM_MOV_RM:
		return x64_mov_rm(buf, m->sz, m->rd, m->mem);
	case XM_MOV_MR:
		return x64_mov_mr(buf, m->sz, m->mem, m->rs);
	case XM_MOV_MI:
		return x64_mov_mi(buf, m->sz, m->mem, (int32_t)m->imm);
	case XM_MOVZX_RR:
		return x64_movzx_rr(buf, m->sz, m->aux, m->rd, m->rs);
	case XM_MOVZX_RM:
		return x64_movzx_rm(buf, m->sz, m->aux, m->rd, m->mem);
	case XM_MOVSX_RR:
		return x64_movsx_rr(buf, m->sz, m->aux, m->rd, m->rs);
	case XM_MOVSX_RM:
		return x64_movsx_rm(buf, m->sz, m->aux, m->rd, m->mem);
	case XM_MOVSXD_RR:
		return x64_movsxd_rr(buf, m->rd, m->rs);
	case XM_MOVSXD_RM:
		return x64_movsxd_rm(buf, m->rd, m->mem);
	case XM_LEA:
		return x64_lea(buf, m->sz, m->rd, m->mem);
	case XM_LEA_SYM:
		return x64_lea(buf, X64_SZ64, m->rd, x64_mem_rip(disp));
	case XM_LOAD_SYM:
		return x64_mov_rm(buf, m->sz, m->rd, x64_mem_rip(disp));
	case XM_STORE_SYM:
		return x64_mov_mr(buf, m->sz, x64_mem_rip(disp), m->rs);
	case XM_PUSH_R:
		return x64_push_r(buf, m->rd);
	case XM_POP_R:
		return x64_pop_r(buf, m->rd);
	case XM_ALU_RR:
		return x64_alu_rr(buf, (enum x64_alu)m->aux, m->sz, m->rd, m->rs);
	case XM_ALU_RI:
		return x64_alu_ri(buf, (enum x64_alu)m->aux, m->sz, m->rd, (int32_t)m->imm);
	case XM_ALU_RM:
		return x64_alu_rm(buf, (enum x64_alu)m->aux, m->sz, m->rd, m->mem);
	case XM_ALU_MR:
		return x64_alu_mr(buf, (enum x64_alu)m->aux, m->sz, m->mem, m->rs);
	case XM_ALU_MI:
		return x64_alu_mi(buf, (enum x64_alu)m->aux, m->sz, m->mem, (int32_t)m->imm);
	case XM_TEST_RR:
		return x64_test_rr(buf, m->sz, m->rd, m->rs);
	case XM_TEST_RI:
		return x64_test_ri(buf, m->sz, m->rd, (int32_t)m->imm);
	case XM_UNARY_R:
		return x64_unary_r(buf, (enum x64_unary)m->aux, m->sz, m->rd);
	case XM_IMUL_RR:
		return x64_imul_rr(buf, m->sz, m->rd, m->rs);
	case XM_IMUL_RRI:
		return x64_imul_rri(buf, m->sz, m->rd, m->rs, (int32_t)m->imm);
	case XM_CDQ:
		return x64_cdq(buf);
	case XM_CQO:
		return x64_cqo(buf);
	case XM_SHIFT_RI:
		return x64_shift_ri(buf, (enum x64_shift)m->aux, m->sz, m->rd, (uint8_t)m->imm);
	case XM_SHIFT_RCL:
		return x64_shift_rcl(buf, (enum x64_shift)m->aux, m->sz, m->rd);
	case XM_BSWAP:
		return x64_bswap(buf, m->sz, m->rd);
	case XM_CMOVCC:
		return x64_cmovcc_rr(buf, (enum x64_cc)m->cc, m->sz, m->rd, m->rs);
	case XM_SETCC:
		return x64_setcc_r(buf, (enum x64_cc)m->cc, m->rd);
	case XM_XCHG_MR:
		return x64_xchg_mr(buf, m->sz, m->mem, m->rs);
	case XM_LOCK_CMPXCHG:
		return x64_lock_cmpxchg(buf, m->sz, m->mem, m->rs);
	case XM_LOCK_XADD:
		return x64_lock_xadd(buf, m->sz, m->mem, m->rs);
	case XM_FENCE:
		return x64_fence(buf, (enum x64_fence)m->aux);
	case XM_JMP_LBL:
		return m->aux ? x64_jmp_rel8(buf, (int8_t)disp)
			      : x64_jmp_rel32(buf, disp);
	case XM_JCC_LBL:
		return m->aux ? x64_jcc_rel8(buf, (enum x64_cc)m->cc, (int8_t)disp)
			      : x64_jcc_rel32(buf, (enum x64_cc)m->cc, disp);
	case XM_JMP_SYM:
		return x64_jmp_rel32(buf, disp);
	case XM_CALL_SYM:
		return x64_call_rel32(buf, disp);
	case XM_CALL_GOT:
		return x64_call_m(buf, x64_mem_rip(disp));
	case XM_CALL_R:
		return x64_call_r(buf, m->rd);
	case XM_JMP_R:
		return x64_jmp_r(buf, m->rd);
	case XM_RET:
		return x64_ret(buf);
	case XM_SYSCALL:
		return x64_syscall(buf);
	case XM_UD2:
		return x64_ud2(buf);
	case XM_NOP:
		return x64_nop(buf);
	case XM_PAUSE:
		return x64_pause(buf);
	case XM_SSE_RR:
		return x64_sse_rr(buf, (enum x64_sse_op)m->aux, m->rd, m->rs);
	case XM_SSE_RM:
		return x64_sse_rm(buf, (enum x64_sse_op)m->aux, m->rd, m->mem);
	case XM_SSE_MR:
		return x64_sse_mr(buf, (enum x64_sse_op)m->aux, m->mem, m->rs);
	case XM_SSE_RM_SYM:
		return x64_sse_rm(buf, (enum x64_sse_op)m->aux, m->rd, x64_mem_rip(disp));
	case XM_MOVD_XR:
		return x64_movd_xr(buf, m->sz, m->rd, m->rs);
	case XM_MOVD_RX:
		return x64_movd_rx(buf, m->sz, m->rd, m->rs);
	case XM_CVTSI2SS:
		return x64_cvtsi2ss(buf, m->sz, m->rd, m->rs);
	case XM_CVTSI2SD:
		return x64_cvtsi2sd(buf, m->sz, m->rd, m->rs);
	case XM_CVTTSS2SI:
		return x64_cvttss2si(buf, m->sz, m->rd, m->rs);
	case XM_CVTTSD2SI:
		return x64_cvttsd2si(buf, m->sz, m->rd, m->rs);
	default:
		return 0;
	}
}

/* Relaxes local branches inside fn and returns exact byte offsets per mi. */
static uint32_t relax_fn(struct x64_fn *fn, arena *tmp, uint32_t **out_offs,
			 uint32_t **out_lbl_offs)
{
	uint32_t n = fn->nmi;
	uint32_t nl = fn->nlabels;
	uint32_t *offs = arena_alloc(tmp, (n + 1u) * sizeof *offs);
	uint32_t *loffs = arena_alloc(tmp, (nl ? nl : 1u) * sizeof *loffs);
	uint8_t scratch[16];

	/* Start optimistically with short rel8 branches. */
	for (uint32_t i = 0; i < n; i++) {
		if (fn->mi[i].kind == XM_JMP_LBL || fn->mi[i].kind == XM_JCC_LBL)
			fn->mi[i].aux = 1;
	}

	uint32_t total = 0;
	for (;;) {
		uint32_t cur = 0;
		for (uint32_t i = 0; i < n; i++) {
			offs[i] = cur;
			if (fn->mi[i].kind == XM_LABEL && fn->mi[i].target < nl)
				loffs[fn->mi[i].target] = cur;
			cur += (uint32_t)encode_mi(&fn->mi[i], scratch, 0);
		}
		offs[n] = cur;
		total = cur;

		int changed = 0;
		for (uint32_t i = 0; i < n; i++) {
			struct x64_mi *m = &fn->mi[i];
			if ((m->kind == XM_JMP_LBL || m->kind == XM_JCC_LBL) && m->aux) {
				int64_t rel = (int64_t)loffs[m->target] - (int64_t)(offs[i] + 2u);
				if (rel < -128 || rel > 127) {
					m->aux = 0;
					changed = 1;
				}
			}
		}
		if (!changed)
			break;
	}

	fn->size = total;
	if (out_offs)
		*out_offs = offs;
	if (out_lbl_offs)
		*out_lbl_offs = loffs;
	return total;
}

static uint64_t sym_vaddr(const struct x64_ctx *C, uint32_t sym_id)
{
	const struct x64_sym *s = &C->syms[sym_id];
	switch (s->kind) {
	case X64SYM_FN:
		return C->img->fns[s->idx].vaddr;
	case X64SYM_STATIC:
		return C->img->statics[s->idx].vaddr;
	case X64SYM_IMPORT:
		return C->img->got_vaddr + (uint64_t)s->idx * 8u;
	default:
		return 0;
	}
}

static void pack_statics(struct x64_ctx *C)
{
	struct x64_image *img = C->img;
	uint64_t ro_sz = 0, da_sz = 0, bs_sz = 0;

	for (uint32_t i = 0; i < img->nstatics; i++) {
		struct x64_static *st = &img->statics[i];
		uint64_t al = st->align ? st->align : 1u;
		if (st->sect == X64S_RODATA) {
			ro_sz = align_up64(ro_sz, al);
			st->off = (uint32_t)ro_sz;
			ro_sz += st->size;
		} else if (st->sect == X64S_DATA) {
			da_sz = align_up64(da_sz, al);
			st->off = (uint32_t)da_sz;
			da_sz += st->size;
		} else {
			bs_sz = align_up64(bs_sz, al);
			st->off = (uint32_t)bs_sz;
			bs_sz += st->size;
		}
	}

	img->rodata_size = ro_sz;
	img->data_size = da_sz;
	img->bss_size = bs_sz;

	if (ro_sz) {
		img->rodata = arena_alloc(C->a, (size_t)ro_sz);
		memset(img->rodata, 0, (size_t)ro_sz);
	}
	if (da_sz) {
		img->data = arena_alloc(C->a, (size_t)da_sz);
		memset(img->data, 0, (size_t)da_sz);
	}
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct x64_static *st = &img->statics[i];
		if (!st->init || !st->size)
			continue;
		if (st->sect == X64S_RODATA)
			memcpy(img->rodata + st->off, st->init, st->size);
		else if (st->sect == X64S_DATA)
			memcpy(img->data + st->off, st->init, st->size);
	}
}

int x64_link_and_emit(struct x64_ctx *C)
{
	struct x64_image *img = C->img;
	arena tmp;
	arena_init(&tmp, 0);

	/* 1. Relax local branches inside every function and compute .text size. */
	uint32_t **fn_offs = arena_alloc(&tmp, (img->nfns ? img->nfns : 1u) * sizeof *fn_offs);
	uint32_t **fn_loffs = arena_alloc(&tmp, (img->nfns ? img->nfns : 1u) * sizeof *fn_loffs);
	uint64_t text_pos = 0;

	for (uint32_t i = 0; i < img->nfns; i++) {
		struct x64_fn *fn = &img->fns[i];
		/* Align functions after _start on 16-byte boundaries only for speed builds;
		 * tight packing keeps minimal static binaries well under 1 KB. */
		if (i > 0 && (img->flags & X64_F_OPT_SPEED))
			text_pos = align_up64(text_pos, 16u);
		fn->text_off = (uint32_t)text_pos;
		uint32_t sz = relax_fn(fn, &tmp, &fn_offs[i], &fn_loffs[i]);
		text_pos += sz;
	}
	img->text_size = text_pos;

	/* 2. Pack .rodata, .data, and .bss. */
	pack_statics(C);

	/* 3. Build export and debug symbol tables (values filled after layout). */
	struct elf64_sym *exports = NULL;
	uint32_t nexports = 0;
	if (img->flags & X64_F_SHARED) {
		for (uint32_t i = 0; i < img->nfns; i++) {
			if (img->fns[i].exported || img->fns[i].kind == X64F_FUNC)
				nexports++;
		}
		if (nexports)
			exports = arena_alloc(&tmp, nexports * sizeof *exports);
	}

	struct elf64_sym *dbg_syms = NULL;
	uint32_t ndbg_syms = 0;
	if (img->flags & X64_F_DEBUG) {
		ndbg_syms = img->nfns + img->nstatics;
		if (ndbg_syms)
			dbg_syms = arena_alloc(&tmp, ndbg_syms * sizeof *dbg_syms);
	}

	/* Populate names before layout query (names determine .dynstr/.strtab sizes). */
	if (exports) {
		uint32_t k = 0;
		for (uint32_t i = 0; i < img->nfns; i++) {
			if (img->fns[i].exported || img->fns[i].kind == X64F_FUNC) {
				memset(&exports[k], 0, sizeof exports[k]);
				exports[k].name = img->fns[i].name ? img->fns[i].name : "fn";
				exports[k].bind = ELF64_STB_GLOBAL;
				exports[k].type = ELF64_STT_FUNC;
				exports[k].sect = ELF64_SECT_TEXT;
				k++;
			}
		}
	}
	if (dbg_syms) {
		uint32_t k = 0;
		for (uint32_t i = 0; i < img->nfns; i++) {
			memset(&dbg_syms[k], 0, sizeof dbg_syms[k]);
			dbg_syms[k].name = img->fns[i].name ? img->fns[i].name : "fn";
			dbg_syms[k].bind = ELF64_STB_GLOBAL;
			dbg_syms[k].type = ELF64_STT_FUNC;
			dbg_syms[k].sect = ELF64_SECT_TEXT;
			k++;
		}
		for (uint32_t i = 0; i < img->nstatics; i++) {
			memset(&dbg_syms[k], 0, sizeof dbg_syms[k]);
			dbg_syms[k].name = img->statics[i].name ? img->statics[i].name : "static";
			dbg_syms[k].bind = ELF64_STB_LOCAL;
			dbg_syms[k].type = ELF64_STT_OBJECT;
			dbg_syms[k].sect = (img->statics[i].sect == X64S_RODATA) ? ELF64_SECT_RODATA
					   : (img->statics[i].sect == X64S_DATA) ? ELF64_SECT_DATA
										 : ELF64_SECT_BSS;
			k++;
		}
	}

	/* 4. Query deterministic ELF64 layout. */
	struct elf64_image ei;
	memset(&ei, 0, sizeof ei);
	ei.machine = EM_X86_64;
	ei.text_size = img->text_size;
	ei.rodata_size = img->rodata_size;
	ei.data_size = img->data_size;
	ei.bss_size = img->bss_size;
	ei.needed = img->needed;
	ei.nneeded = img->nneeded;
	ei.interp = img->hm && img->hm->loader && img->hm->loader[0] ? img->hm->loader : NULL;   /* docs/host.md §19 */
	ei.imports = img->imports;
	ei.nimports = img->nimports;
	ei.exports = exports;
	ei.nexports = nexports;
	ei.debug = (img->flags & X64_F_DEBUG) ? 1 : 0;
	ei.syms = dbg_syms;
	ei.nsyms = ndbg_syms;

	struct elf64_layout lay;
	int lrc;
	if (img->flags & X64_F_SHARED)
		lrc = elf64_shared_layout(&ei, &lay);
	else if (img->flags & X64_F_DYNAMIC)
		lrc = elf64_dynamic_layout(&ei, &lay);
	else
		lrc = elf64_static_layout(&ei, &lay);

	if (lrc != 0) {
		arena_free(&tmp);
		return -1;
	}

	img->base_vaddr = lay.base_vaddr;
	img->text_vaddr = lay.text_vaddr;
	img->rodata_vaddr = lay.rodata_vaddr;
	img->got_vaddr = lay.got_vaddr;
	img->data_vaddr = lay.data_vaddr;
	img->bss_vaddr = lay.bss_vaddr;

	/* 5. Assign exact virtual addresses to every function and static. */
	for (uint32_t i = 0; i < img->nfns; i++)
		img->fns[i].vaddr = lay.text_vaddr + img->fns[i].text_off;

	for (uint32_t i = 0; i < img->nstatics; i++) {
		struct x64_static *st = &img->statics[i];
		uint64_t base = (st->sect == X64S_RODATA) ? lay.rodata_vaddr
				: (st->sect == X64S_DATA) ? lay.data_vaddr
							  : lay.bss_vaddr;
		st->vaddr = base + st->off;
	}

	img->entry_vaddr = (C->start_sym != UINT32_MAX)
				   ? img->fns[C->syms[C->start_sym].idx].vaddr
				   : lay.text_vaddr;

	/* Update export and debug symbol values now that vaddrs are known. */
	if (exports) {
		uint32_t k = 0;
		for (uint32_t i = 0; i < img->nfns; i++) {
			if (img->fns[i].exported || img->fns[i].kind == X64F_FUNC) {
				exports[k].value = img->fns[i].vaddr;
				exports[k].size = img->fns[i].size;
				k++;
			}
		}
	}
	if (dbg_syms) {
		uint32_t k = 0;
		for (uint32_t i = 0; i < img->nfns; i++) {
			dbg_syms[k].value = img->fns[i].vaddr;
			dbg_syms[k].size = img->fns[i].size;
			k++;
		}
		for (uint32_t i = 0; i < img->nstatics; i++) {
			dbg_syms[k].value = img->statics[i].vaddr;
			dbg_syms[k].size = img->statics[i].size;
			k++;
		}
	}

	/* 6. Final encoding pass into img->text. */
	if (img->text_size) {
		img->text = arena_alloc(C->a, (size_t)img->text_size);
		memset(img->text, 0x90, (size_t)img->text_size); /* NOP pad */
	}

	uint8_t scratch[16];
	for (uint32_t i = 0; i < img->nfns; i++) {
		struct x64_fn *fn = &img->fns[i];
		uint32_t *offs = fn_offs[i];
		uint32_t *loffs = fn_loffs[i];

		/* Count IR blocks for block address map. */
		uint32_t nb = 0;
		for (uint32_t j = 0; j < fn->nmi; j++) {
			if (fn->mi[j].kind == XM_BLOCK)
				nb++;
		}
		if (nb) {
			fn->blocks = arena_alloc(C->a, nb * sizeof *fn->blocks);
			fn->nblocks = nb;
		}
		uint32_t bi = 0;

		for (uint32_t j = 0; j < fn->nmi; j++) {
			const struct x64_mi *m = &fn->mi[j];
			uint32_t cur_off = offs[j];
			uint64_t insn_pc = fn->vaddr + cur_off;

			if (m->kind == XM_BLOCK) {
				if (bi > 0)
					fn->blocks[bi - 1].end = insn_pc;
				fn->blocks[bi].ir = m->target;
				fn->blocks[bi].start = insn_pc;
				fn->blocks[bi].end = fn->vaddr + fn->size;
				bi++;
				continue;
			}
			if (m->kind == XM_LABEL)
				continue;

			size_t len = encode_mi(m, scratch, 0);
			int32_t disp = 0;

			if (m->kind == XM_JMP_LBL || m->kind == XM_JCC_LBL) {
				int64_t rel = (int64_t)loffs[m->target] -
					      (int64_t)(cur_off + (uint32_t)len);
				disp = (int32_t)rel;
			} else if (m->kind == XM_JMP_SYM || m->kind == XM_CALL_SYM) {
				uint64_t tv = sym_vaddr(C, m->target);
				int64_t rel = (int64_t)tv - (int64_t)(insn_pc + len);
				if (rel < INT32_MIN || rel > INT32_MAX) {
					arena_free(&tmp);
					return -1;
				}
				disp = (int32_t)rel;
			} else if (m->kind == XM_LEA_SYM || m->kind == XM_LOAD_SYM ||
				   m->kind == XM_STORE_SYM || m->kind == XM_CALL_GOT ||
				   m->kind == XM_SSE_RM_SYM) {
				uint64_t tv = sym_vaddr(C, m->target) + (uint64_t)m->imm;
				int64_t rel = (int64_t)tv - (int64_t)(insn_pc + len);
				if (rel < INT32_MIN || rel > INT32_MAX) {
					arena_free(&tmp);
					return -1;
				}
				disp = (int32_t)rel;
			}

			size_t actual = encode_mi(m, img->text + fn->text_off + cur_off, disp);
			if (actual != len) {
				arena_free(&tmp);
				return -1;
			}
		}
	}

	/* 7. Package complete ELF64 image. */
	ei.entry = img->entry_vaddr;
	ei.text = img->text;
	ei.rodata = img->rodata;
	ei.data = img->data;

	int wrc;
	if (img->flags & X64_F_SHARED)
		wrc = elf64_write_shared(C->a, &ei, &img->elf);
	else if (img->flags & X64_F_DYNAMIC)
		wrc = elf64_write_dynamic(C->a, &ei, &img->elf);
	else
		wrc = elf64_write_static(C->a, &ei, &img->elf);

	arena_free(&tmp);
	return wrc;
}
