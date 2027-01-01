/* The x86-64 backend's linking and image (Phase 4, task 69; docs/x64.md
 * §6): each function's branches relaxed between rel8 and rel32 to a fixed
 * point, .rodata, .data and .bss packed (the statics, then the runtime's
 * own), the ELF64 writer's layout asked for, every address assigned, the
 * machine instructions encoded with their displacements (calls and
 * rip-relative references are fixed-size), and the static ELF64 file
 * written; the image's tables (functions, statics, lines, trap sites) for
 * the driver, and the listing and size table. */

#include "x64_impl.h"

#include "diag.h"
#include "elf64.h"
#include "elf.h"
#include "elf64_obj.h"
#include "host_dbg.h"
#include "thumb.h"

#include <inttypes.h>
#include <stdarg.h>
#include <string.h>

static int link_error(struct x64_ctx *C, const char *fmt, ...) DIAG_PRINTF(2, 3);

static int link_error(struct x64_ctx *C, const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	error_plain("%s", buf);
	C->errors++;
	return -1;
}

static int fits_i32(int64_t v)
{
	return v >= INT32_MIN && v <= INT32_MAX;
}

static size_t encode_mi1(const struct x64_mi *m, uint8_t *buf, int32_t disp);

/* One machine instruction into buf (16 bytes), disp the displacement of a
 * branch, call or rip-relative operand; returns its length. In a function
 * with YMM registers (vex) every legacy SSE instruction is its VEX.128
 * form (docs/simd.md §7). */
static size_t encode_mi(const struct x64_mi *m, uint8_t *buf, int32_t disp, int vex)
{
	size_t n = encode_mi1(m, buf, disp);
	switch (vex && n ? m->kind : XM_LABEL) {
	case XM_RAW: case XM_SSE_RR: case XM_SSE_RM: case XM_SSE_MR: case XM_SSE_RM_SYM:
	case XM_MOVD_XR: case XM_MOVD_RX: case XM_CVTSI2SS: case XM_CVTSI2SD: case XM_CVTTSS2SI:
	case XM_CVTTSD2SI: {
		uint8_t v[20];
		size_t k = x64_vex_of(buf, n, v);
		if (k && k <= 16) {
			memcpy(buf, v, k);
			return k;
		}
		return n;
	}
	default:
		return n;
	}
}

static size_t encode_mi1(const struct x64_mi *m, uint8_t *buf, int32_t disp)
{
	switch (m->kind) {
	case XM_LABEL:
	case XM_LINE:
	case XM_TRAPMARK:
	case XM_DEAD:
		return 0;
	case XM_RAW:
		memcpy(buf, &m->imm, m->sz);
		return m->sz;
	case XM_MOV_RR:
		return x64_mov_rr(buf, m->sz, m->rd, m->rs);
	case XM_MOV_RI:
		if (m->imm == 0)
			return x64_alu_rr(buf, X64_ALU_XOR, X64_SZ32, m->rd, m->rd);
		if (m->sz != X64_SZ64 || (m->imm >= 0 && m->imm <= (int64_t)UINT32_MAX))
			return x64_mov_ri32(buf, X64_SZ32, m->rd, (int32_t)(uint32_t)m->imm);
		if (fits_i32(m->imm))
			return x64_mov_ri32(buf, X64_SZ64, m->rd, (int32_t)m->imm);
		return x64_mov_ri64(buf, m->rd, (uint64_t)m->imm);
	case XM_MOV_RM:
		return x64_mov_rm(buf, m->sz, m->rd, m->mem);
	case XM_MOV_MR:
		return x64_mov_mr(buf, m->sz, m->mem, m->rs);
	case XM_MOV_MI:
		return x64_mov_mi(buf, m->sz, m->mem, (int32_t)m->imm);
	case XM_MOVZX_RR:
		if (m->aux == X64_SZ32)
			return x64_mov_rr(buf, X64_SZ32, m->rd, m->rs);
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
		return x64_lea(buf, m->sz ? m->sz : X64_SZ64, m->rd, m->mem);
	case XM_LEA_SYM:
	case XM_LEA_LBL:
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
	case XM_CRC32Q:
		return x64_crc32_rr(buf, X64_SZ64, X64_SZ64, m->rd, m->rs);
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
		return m->aux ? x64_jmp_rel8(buf, (int8_t)disp) : x64_jmp_rel32(buf, disp);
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
	case XM_INT3:
		return x64_int3(buf);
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

/* The padding XM_ALIGN m puts at offset pos */
static uint32_t align_pad(const struct x64_mi *m, uint32_t pos)
{
	uint32_t pad = (16u - (pos & 15u)) & 15u;
	return pad <= (uint32_t)m->imm ? pad : 0u;
}

/* n bytes of the recommended multi-byte nops (Intel SDM, NOP) */
static void nop_fill(uint8_t *out, uint32_t n)
{
	static const uint8_t forms[9][9] = {
		{0x90},
		{0x66, 0x90},
		{0x0f, 0x1f, 0x00},
		{0x0f, 0x1f, 0x40, 0x00},
		{0x0f, 0x1f, 0x44, 0x00, 0x00},
		{0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00},
		{0x0f, 0x1f, 0x80, 0x00, 0x00, 0x00, 0x00},
		{0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
		{0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00},
	};
	while (n) {
		uint32_t k = n > 9u ? 9u : n;
		memcpy(out, forms[k - 1u], k);
		out += k;
		n -= k;
	}
}

static int has_label(uint8_t k)
{
	return k == XM_JMP_LBL || k == XM_JCC_LBL || k == XM_LEA_LBL;
}

/* The branches of fn relaxed: short while they reach, long when not, to
 * a fixed point; fn->offs and fn->size. */
static int relax_fn(struct x64_ctx *C, struct x64_fn *fn)
{
	uint8_t buf[16];
	fn->offs = arena_alloc(C->a, (fn->nmi + 1u) * sizeof *fn->offs);
	for (uint32_t i = 0; i < fn->nmi; i++) {
		if (fn->mi[i].kind == XM_JMP_LBL || fn->mi[i].kind == XM_JCC_LBL)
			fn->mi[i].aux = 1;
		if (has_label(fn->mi[i].kind) &&
		    (fn->mi[i].target >= fn->nlabels || fn->label_mi[fn->mi[i].target] == UINT32_MAX))
			return link_error(C, "x86-64: a branch in %s goes to a label never placed", fn->name);
	}
	for (int round = 0;; round++) {
		uint32_t pos = 0;
		for (uint32_t i = 0; i < fn->nmi; i++) {
			fn->offs[i] = pos;
			if (fn->mi[i].kind == XM_ALIGN) {
				pos += align_pad(&fn->mi[i], pos);
				continue;
			}
			size_t n = encode_mi(&fn->mi[i], buf, 0, fn->vex);
			if (!n && fn->mi[i].kind != XM_LABEL && fn->mi[i].kind != XM_LINE &&
			    fn->mi[i].kind != XM_TRAPMARK && fn->mi[i].kind != XM_DEAD)
				return link_error(C, "x86-64: %s has an instruction the encoder refuses (kind %u)",
						  fn->name, fn->mi[i].kind);
			pos += (uint32_t)n;
		}
		fn->offs[fn->nmi] = pos;
		fn->size = pos;
		int changed = 0;
		for (uint32_t i = 0; i < fn->nmi; i++) {
			struct x64_mi *m = &fn->mi[i];
			if ((m->kind != XM_JMP_LBL && m->kind != XM_JCC_LBL) || !m->aux)
				continue;
			int64_t rel = (int64_t)fn->offs[fn->label_mi[m->target]] - (int64_t)(fn->offs[i] + 2u);
			if (rel < -128 || rel > 127) {
				m->aux = 0;
				changed = 1;
			}
		}
		if (!changed)
			return 0;
		if (round > 64)
			return link_error(C, "x86-64: the branches of %s do not settle", fn->name);
	}
}

static void pack_sections(struct x64_ctx *C)
{
	struct a64_image *img = C->img;
	uint32_t ro = 0, da = 0, bs = 0;
	for (uint32_t i = 0; i < C->nstatics; i++) {
		struct x64_static *st = &C->statics[i];
		uint32_t *pos = st->sect == HOST_SECT_RODATA ? &ro : st->sect == HOST_SECT_DATA ? &da : &bs;
		*pos = x64_align_up(*pos, st->align ? st->align : 1u);
		st->off = *pos;
		*pos += st->size;
	}
	ro = x64_align_up(ro, 16u);
	C->extra_ro_base = ro;
	ro += C->extra_ro_len;
	bs = x64_align_up(bs, 16u);
	C->extra_bss_base = bs;
	bs += C->extra_bss_len;
	img->rodata_size = ro;
	img->data_size = da;
	img->bss_size = bs;
	img->rodata = ro ? arena_alloc(C->a, ro) : NULL;
	img->data = da ? arena_alloc(C->a, da) : NULL;
	if (ro)
		memset(img->rodata, 0, ro);
	if (da)
		memset(img->data, 0, da);
	for (uint32_t i = 0; i < C->nstatics; i++) {
		const struct x64_static *st = &C->statics[i];
		if (!st->init || !st->size)
			continue;
		if (st->sect == HOST_SECT_RODATA)
			memcpy(img->rodata + st->off, st->init, st->size);
		else if (st->sect == HOST_SECT_DATA)
			memcpy(img->data + st->off, st->init, st->size);
	}
	if (C->extra_ro_len)
		memcpy(img->rodata + C->extra_ro_base, C->extra_ro, C->extra_ro_len);
}

/* .bss laid out again at its address, so that a static aligned to a page
 * starts on one (a64_out.c's realign_bss) */
static uint32_t realign_bss(struct x64_ctx *C, uint64_t bss_vaddr)
{
	uint32_t bs = 0;
	for (uint32_t i = 0; i < C->nstatics; i++) {
		struct x64_static *st = &C->statics[i];
		if (st->sect != HOST_SECT_BSS)
			continue;
		uint64_t a = st->align ? st->align : 1u;
		uint64_t at = (bss_vaddr + bs + a - 1u) / a * a;
		st->off = (uint32_t)(at - bss_vaddr);
		bs = st->off + st->size;
	}
	bs = x64_align_up(bs, 16u);
	C->extra_bss_base = bs;
	return bs + C->extra_bss_len;
}

static int sym_vaddr(struct x64_ctx *C, uint32_t sym, uint64_t *out)
{
	const struct a64_image *img = C->img;
	if (sym >= C->nsyms)
		return -1;
	const struct x64_sym *s = &C->syms[sym];
	switch (s->kind) {
	case X64SYM_FUNC:
		if (s->idx >= C->nfns)
			return -1;
		*out = C->fns[s->idx].vaddr;
		return 0;
	case X64SYM_STATIC: {
		const struct x64_static *st = &C->statics[s->idx];
		*out = (st->sect == HOST_SECT_RODATA ? img->rodata_vaddr
			: st->sect == HOST_SECT_DATA ? img->data_vaddr : img->bss_vaddr) + st->off;
		return 0;
	}
	case X64SYM_RODATA:
		*out = img->rodata_vaddr + C->extra_ro_base + s->idx;
		return 0;
	case X64SYM_BSS:
		*out = img->bss_vaddr + C->extra_bss_base + s->idx;
		return 0;
	case X64SYM_GOT:
		if (C->pe_iat) {   /* a PE's IAT slot (docs/windows.md §3.2) */
			*out = C->pe_iat[s->idx];
			return *out ? 0 : -1;
		}
		if (!img->got_vaddr)
			return -1;
		*out = img->got_vaddr + (uint64_t)s->idx * 8u;
		return 0;
	case X64SYM_MARK:
		if (s->idx == X64M_RW_START)
			*out = img->data_size ? img->data_vaddr : img->bss_vaddr;
		else if (s->idx == X64M_TEXT)
			*out = img->text_vaddr;
		else
			*out = img->bss_vaddr + img->bss_size;
		return 0;
	default:
		return -1;
	}
}

static int is_sym_ref(uint8_t k)
{
	return k == XM_JMP_SYM || k == XM_CALL_SYM || k == XM_LEA_SYM || k == XM_LOAD_SYM ||
	       k == XM_STORE_SYM || k == XM_CALL_GOT || k == XM_SSE_RM_SYM;
}

/* RIP points just past the disp32, while ELF's P points to its start.
 * Calls inside .text can still be resolved before the NDK link. */
static int object_ref(struct x64_ctx *C, struct elf64_obj_rel *r, const struct x64_mi *m, uint32_t off)
{
	const struct x64_sym *sym = &C->syms[m->target];
	*r = (struct elf64_obj_rel){off, 2, 0, UINT32_MAX, -4}; /* R_X86_64_PC32 */
	if (sym->kind == X64SYM_GOT) {
		r->kind = 9; /* R_X86_64_GOTPCREL */
		r->imp = sym->idx;
		return 0;
	}
	r->addend += m->imm;
	if (sym->kind == X64SYM_STATIC) {
		const struct x64_static *st = &C->statics[sym->idx];
		r->sect = SEC_RODATA + st->sect;
		r->addend += st->off;
	} else if (sym->kind == X64SYM_RODATA) {
		r->sect = SEC_RODATA;
		r->addend += C->extra_ro_base + sym->idx;
	} else if (sym->kind == X64SYM_BSS) {
		r->sect = SEC_BSS;
		r->addend += C->extra_bss_base + sym->idx;
	} else {
		return link_error(C, "x86-64: a relocatable object cannot provide the program's memory bounds");
	}
	return 0;
}

static int object_reloc(const struct x64_ctx *C, const struct x64_mi *m)
{
	if (!is_sym_ref(m->kind) || m->target >= C->nsyms)
		return 0;
	const struct x64_sym *sym = &C->syms[m->target];
	return sym->kind != X64SYM_FUNC && !(sym->kind == X64SYM_MARK && sym->idx == X64M_TEXT);
}

static int put_text(struct x64_ctx *C, struct elf64_obj_rel *rels)
{
	struct a64_image *img = C->img;
	uint8_t buf[16];
	for (uint32_t i = 0; i < C->nfns; i++) {
		struct x64_fn *fn = &C->fns[i];
		for (uint32_t k = 0; k < fn->nmi; k++) {
			const struct x64_mi *m = &fn->mi[k];
			if (m->kind == XM_ALIGN) {
				nop_fill(img->text + fn->text_off + fn->offs[k], fn->offs[k + 1u] - fn->offs[k]);
				continue;
			}
			size_t len = encode_mi(m, buf, 0, fn->vex);
			if (!len)
				continue;
			uint64_t pc = fn->vaddr + fn->offs[k];
			int32_t disp = 0;
			if (has_label(m->kind)) {
				disp = (int32_t)((int64_t)fn->offs[fn->label_mi[m->target]] - (int64_t)(fn->offs[k] + len));
			} else if (rels && object_reloc(C, m)) {
				if (object_ref(C, rels++, m, (uint32_t)(pc + len - 4u)))
					return -1;
			} else if (is_sym_ref(m->kind)) {
				uint64_t t;
				if (sym_vaddr(C, m->target, &t) != 0)
					return link_error(C, "x86-64: %s refers to a symbol that has no address", fn->name);
				t += (m->kind == XM_CALL_SYM || m->kind == XM_JMP_SYM || m->kind == XM_CALL_GOT)
				     ? 0 : (uint64_t)m->imm;
				int64_t rel = (int64_t)(t - (pc + len));
				if (!fits_i32(rel))
					return link_error(C, "x86-64: a reference in %s is out of rel32's range "
							  "(±2 GiB)", fn->name);
				disp = (int32_t)rel;
			}
			size_t n = encode_mi(m, img->text + fn->text_off + fn->offs[k], disp, fn->vex);
			if (n != len)
				return link_error(C, "x86-64: an instruction of %s changed its length", fn->name);
		}
	}
	return 0;
}

static void fill_tables(struct x64_ctx *C)
{
	struct a64_image *img = C->img;
	img->nfuncs = C->nfns;
	img->funcs = arena_alloc(C->a, (C->nfns ? C->nfns : 1u) * sizeof *img->funcs);
	uint32_t nlines = 0, ntraps = 0;
	for (uint32_t i = 0; i < C->nfns; i++) {
		const struct x64_fn *fn = &C->fns[i];
		img->funcs[i] = (struct host_func_rec){fn->name, fn->vaddr, fn->size, fn->stack_frame,
						       fn->is_export, 0, fn->depth, fn->ir, 0, 0, NULL, NULL};
		img->funcs[i].fb_off = fn->fb_off;
		img->funcs[i].body = fn->vaddr + (fn->offs && fn->body_mi < fn->nmi ? fn->offs[fn->body_mi] : 0);
		img->funcs[i].regs = fn->dbg_regs;
		img->funcs[i].slots = fn->dbg_slots;
		nlines += fn->nlines;
		ntraps += fn->ntraps;
	}
	img->nstatics = C->nstatics;
	img->statics = arena_alloc(C->a, (C->nstatics ? C->nstatics : 1u) * sizeof *img->statics);
	for (uint32_t i = 0; i < C->nstatics; i++) {
		const struct x64_static *st = &C->statics[i];
		img->statics[i] = (struct host_static_rec){st->name, st->vaddr, st->size, st->sect};
	}
	img->lines = arena_alloc(C->a, (nlines ? nlines : 1u) * sizeof *img->lines);
	img->nlines = 0;
	for (uint32_t i = 0; i < C->nfns; i++) {
		const struct x64_fn *fn = &C->fns[i];
		for (uint32_t k = 0; k < fn->nlines; k++) {
			const struct x64_line_mark *m = &fn->lines[k];
			if (!diag_file(m->sp.file))
				continue;
			struct host_line_rec *l = &img->lines[img->nlines++];
			l->vaddr = fn->vaddr + fn->offs[m->mi];
			l->file = m->sp.file;
			l->sp = m->sp;
			diag_line_col(m->sp.file, m->sp.start, &l->line, &l->col);
		}
	}
	img->traps = arena_alloc(C->a, (ntraps ? ntraps : 1u) * sizeof *img->traps);
	img->ntraps = 0;
	for (uint32_t i = 0; i < C->nfns; i++) {
		const struct x64_fn *fn = &C->fns[i];
		for (uint32_t k = 0; k < fn->ntraps; k++)
			img->traps[img->ntraps++] = (struct host_trap_rec){
				fn->vaddr + fn->offs[fn->traps[k].mi], fn->traps[k].reason, fn->traps[k].sp};
	}
	img->nimports = C->nimports;
	img->imports = arena_alloc(C->a, (C->nimports ? C->nimports : 1u) * sizeof *img->imports);
	for (uint32_t i = 0; i < C->nimports; i++)
		img->imports[i] = C->imports[i].name;
}

static int emit_object(struct x64_ctx *C)
{
	struct a64_image *img = C->img;
	uint32_t nrels = 0;
	for (uint32_t i = 0; i < C->nfns; i++) {
		struct x64_fn *fn = &C->fns[i];
		fn->vaddr = fn->text_off;
		for (uint32_t j = 0; j < fn->nmi; j++)
			if (object_reloc(C, &fn->mi[j]) && ++nrels > OBJ_MAX_RELS)
				return link_error(C, "x86-64: more than OBJ_MAX_RELS = %u relocations", OBJ_MAX_RELS);
	}
	for (uint32_t i = 0; i < C->nstatics; i++)
		C->statics[i].vaddr = C->statics[i].off;
	struct elf64_obj_rel *rels = nrels ? arena_alloc(C->a, nrels * sizeof *rels) : NULL;
	uint64_t *refs;
	uint32_t nrefs;
	uint8_t *sections;
	if (put_text(C, rels) || x64_patch_refs(C, &refs, &nrefs, &sections))
		return -1;
	fill_tables(C);
	return elf64_obj_write(img, rels, nrels, refs, sections, nrefs, img->soname ? img->soname : "a.o");
}

int x64_link_and_emit(struct x64_ctx *C)
{
	struct a64_image *img = C->img;
	uint32_t pos = 0;
	for (uint32_t i = 0; i < C->nfns; i++) {
		struct x64_fn *fn = &C->fns[i];
		if (relax_fn(C, fn) != 0)
			return -1;
		if (i > 0 && (C->flags & HOST_OPT_SPEED))
			pos = x64_align_up(pos, 16u);
		fn->text_off = pos;
		pos += fn->size;
	}
	img->text_size = pos;
	img->text = arena_alloc(C->a, pos ? pos : 1u);
	memset(img->text, 0xCC, pos);   /* int3 between functions */
	pack_sections(C);
	if (x64_win(C))   /* a PE32+ image (docs/windows.md §3) */
		return x64_win_link(C);
	if (C->is_lib && !img->is_shared)
		return emit_object(C);

	int dyn = C->nimports > 0;
	int debug = (C->flags & HOST_OPT_DEBUG) != 0;
	uint32_t ndbg = debug ? C->nfns + C->nstatics : 0;
	struct elf64_sym *dbg = arena_alloc(C->a, (ndbg ? ndbg : 1u) * sizeof *dbg);
	const char **imports = arena_alloc(C->a, (C->nimports ? C->nimports : 1u) * sizeof *imports);
	for (uint32_t i = 0; i < C->nimports; i++)
		imports[i] = C->imports[i].name;
	uint32_t k = 0;
	for (uint32_t i = 0; i < C->nfns && debug; i++)
		dbg[k++] = (struct elf64_sym){C->fns[i].name, 0, 0, ELF64_STB_LOCAL, ELF64_STT_FUNC, ELF64_SECT_TEXT};
	for (uint32_t i = 0; i < C->nstatics && debug; i++) {
		const struct x64_static *st = &C->statics[i];
		dbg[k++] = (struct elf64_sym){st->name, 0, st->size, ELF64_STB_LOCAL, ELF64_STT_OBJECT,
					      st->sect == HOST_SECT_RODATA ? ELF64_SECT_RODATA
					      : st->sect == HOST_SECT_DATA ? ELF64_SECT_DATA : ELF64_SECT_BSS};
	}

	struct elf64_image ei;
	memset(&ei, 0, sizeof ei);
	ei.machine = EM_X86_64;
	ei.text_size = img->text_size;
	ei.rodata_size = img->rodata_size;
	ei.data_size = img->data_size;
	ei.bss_size = img->bss_size;
	/* DT_NEEDED: the manifest's list, [c] shared's and the C library
	 * (docs/host.md §19.1), else what the imports named; PT_INTERP from
	 * HOST.loader (§19) */
	ei.needed = C->hm && C->hm->nneeded ? (const char **)C->hm->needed : C->needed;
	ei.nneeded = C->hm && C->hm->nneeded ? C->hm->nneeded : C->nneeded;
	if (C->pthreads) {
		ei.tbss_size = -X64_TLS_BLOCK;
		/* Before glibc 2.34 the pthread functions live in a separate DSO. */
		const char *lib = X64_PTHREAD_LIB;
		uint32_t i = 0;
		while (i < ei.nneeded && strcmp(ei.needed[i], lib))
			i++;
		if (i == ei.nneeded) {
			const char **needed = arena_alloc(C->a, (i + 1) * sizeof *needed);
			if (i)
				memcpy(needed, ei.needed, i * sizeof *needed);
			needed[i] = lib;
			ei.needed = needed;
			ei.nneeded++;
		}
	}
	ei.interp = C->hm && C->hm->loader && C->hm->loader[0] ? C->hm->loader : NULL;
	ei.imports = imports;
	ei.nimports = C->nimports;
	ei.debug = debug;
	ei.syms = dbg;
	ei.nsyms = ndbg;
	struct elf64_layout lay;
	int rc = dyn ? elf64_dynamic_layout(&ei, &lay) : elf64_static_layout(&ei, &lay);
	if (rc != 0)
		return link_error(C, "x86-64: the ELF64 writer refused the layout");
	uint32_t bs = realign_bss(C, lay.bss_vaddr);
	if (bs != img->bss_size) {
		img->bss_size = ei.bss_size = bs;
		rc = dyn ? elf64_dynamic_layout(&ei, &lay) : elf64_static_layout(&ei, &lay);
		if (rc != 0)
			return link_error(C, "x86-64: the ELF64 writer refused the layout");
	}
	img->text_vaddr = lay.text_vaddr;
	img->rodata_vaddr = lay.rodata_vaddr;
	img->data_vaddr = lay.data_vaddr;
	img->bss_vaddr = lay.bss_vaddr;
	img->got_vaddr = lay.got_vaddr;
	img->is_dynamic = dyn;
	for (uint32_t i = 0; i < C->nfns; i++)
		C->fns[i].vaddr = img->text_vaddr + C->fns[i].text_off;
	for (uint32_t i = 0; i < C->nstatics; i++) {
		struct x64_static *st = &C->statics[i];
		st->vaddr = (st->sect == HOST_SECT_RODATA ? img->rodata_vaddr
			     : st->sect == HOST_SECT_DATA ? img->data_vaddr : img->bss_vaddr) + st->off;
	}
	img->entry_vaddr = C->fns[C->start_fn_idx].vaddr;
	if (put_text(C, NULL) != 0)
		return -1;
	uint64_t *refs;   /* an executable is at its addresses (ET_EXEC) */
	uint32_t nrefs;
	if (x64_patch_refs(C, &refs, &nrefs, NULL) != 0)
		return -1;
	k = 0;
	for (uint32_t i = 0; i < C->nfns && debug; i++) {
		dbg[k].value = C->fns[i].vaddr;
		dbg[k++].size = C->fns[i].size;
	}
	for (uint32_t i = 0; i < C->nstatics && debug; i++)
		dbg[k++].value = C->statics[i].vaddr;
	if (debug) {   /* the DWARF of the image (docs/debug.md §14) */
		struct elf64_extra_sect *xs = NULL;
		uint32_t nx = 0;
		fill_tables(C);
		if (host_dbg_elf(C->a, img, C->ir, 1, &xs, &nx) != 0)
			return -1;
		ei.extra_sects = xs;
		ei.nextra_sects = nx;
	}
	ei.entry = img->entry_vaddr;
	ei.text = img->text;
	ei.rodata = img->rodata;
	ei.data = img->data;
	struct elf64_buf out = {0};
	rc = dyn ? elf64_write_dynamic(C->a, &ei, &out) : elf64_write_static(C->a, &ei, &out);
	if (rc != 0)
		return link_error(C, "x86-64: the ELF64 writer failed");
	img->bytes = out.bytes;
	img->size = out.size;
	/* the link as gyr size and gyr run read it (docs/host.md §19.5) */
	img->needed = dyn ? (const char **)ei.needed : NULL;
	img->nneeded = dyn ? ei.nneeded : 0;
	img->loader = dyn ? (ei.interp ? ei.interp : ELF64_INTERP_X86_64) : NULL;
	fill_tables(C);
	return 0;
}

/* The addresses the references in the statics' initial bytes refer to
 * (ir_ref), written into .data once every static has its address: the
 * offsets within .data of the words written in *offs (*n of them), for
 * the loader's rebases or relocations where the image moves. For ET_REL, also
 * record the target section of each section-relative offset. 0, or -1 after reporting. */
int x64_patch_refs(struct x64_ctx *C, uint64_t **offs, uint32_t *np, uint8_t **sections)
{
	uint32_t n = 0, k = 0;
	for (uint32_t i = 0; i < C->nstatics; i++)
		n += C->statics[i].nrelocs;
	*offs = NULL;
	*np = 0;
	if (sections) {
		if (n > OBJ_MAX_RELS)
			return link_error(C, "x86-64: more than OBJ_MAX_RELS = %u data relocations", OBJ_MAX_RELS);
		*sections = n ? arena_alloc(C->a, n * sizeof **sections) : NULL;
	}
	if (!n)
		return 0;
	*offs = arena_alloc(C->a, n * sizeof **offs);
	for (uint32_t i = 0; i < C->nstatics; i++) {
		const struct x64_static *st = &C->statics[i];
		for (uint32_t r = 0; r < st->nrelocs; r++) {
			const struct lay_reloc *x = &st->relocs[r];
			struct ir_static *t = ir_ref_static(st->ir, x->target);
			uint32_t j = t && t->id < C->nstatic_ids ? C->static_of_id[t->id] : UINT32_MAX;
			if (j == UINT32_MAX || j >= C->nstatics || x->ptr != 8 ||
			    st->sect != HOST_SECT_DATA) {
				error_at(st->ir->sp, "the initial value of static %s refers to a value the x86-64 backend "
					 "did not place", st->name);
				C->errors++;
				return -1;
			}
			uint64_t at = (uint64_t)st->off + x->off, v = C->statics[j].vaddr;
			for (uint32_t b = 0; b < 8; b++)
				C->img->data[at + b] = (uint8_t)(v >> (8 * b));
			if (sections)
				(*sections)[k] = C->statics[j].sect;
			(*offs)[k++] = at;
		}
	}
	*np = k;
	return 0;
}

/* what x64_win.c's PE link shares with the ELF one */
uint32_t x64_realign_bss(struct x64_ctx *C, uint64_t bss_vaddr)
{
	return realign_bss(C, bss_vaddr);
}

int x64_put_text(struct x64_ctx *C)
{
	return put_text(C, NULL);
}

void x64_fill_tables(struct x64_ctx *C)
{
	fill_tables(C);
}

/* ---- the dumps ----------------------------------------------------------------- */

void x64_print_asm(const struct a64_image *img, FILE *out)
{
	for (uint32_t i = 0; i < img->nfuncs; i++) {
		const struct host_func_rec *f = &img->funcs[i];
		fprintf(out, "%s%016" PRIx64 " <%s>:\n", i ? "\n" : "", f->vaddr, f->name);
		const uint8_t *p = img->text + (f->vaddr - img->text_vaddr);
		uint32_t off = 0;
		while (off < f->size) {
			char line[160], hex[64];
			size_t n = x64_disasm(p + off, f->size - off, f->vaddr + off, line, sizeof line);
			if (!n)
				n = 1;
			size_t h = 0;
			for (size_t b = 0; b < n && h + 4 < sizeof hex; b++)
				h += (size_t)snprintf(hex + h, sizeof hex - h, "%s%02x", b ? " " : "", p[off + b]);
			fprintf(out, "%8" PRIx64 ":\t%-30s\t%s\n", f->vaddr + off, hex, line);
			off += (uint32_t)n;
		}
	}
}

void x64_print_size(const struct a64_image *img, FILE *out)
{
	a64_print_size(img, out);
}
