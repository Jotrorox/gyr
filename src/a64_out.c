/* AArch64 linking and image output (Phase 4, tasks 70, 79, 81, 82, 83).
 *
 * Every instruction is 4 bytes and every reference has a fixed form, so
 * linking is two steps with no relaxation:
 *  1. lay out .text (functions in order, _start first so a static ELF's
 *     entry is the start of .text), resolve the branches inside each
 *     function, and pack .rodata, .data and .bss (the statics first, then the
 *     runtime's own rodata and bss, a64_rt.c);
 *  2. ask the image writer for its layout (elf64_*_layout or macho_layout),
 *     which fixes every section's address, then patch the cross-function
 *     branches (b/bl, ±128 MiB), the adrp + add address pairs and the
 *     adrp + ldr GOT loads (±4 GiB), and write the image: a static or
 *     dynamic ELF64 executable or a shared object on linux-aarch64, a signed
 *     Mach-O executable or dylib on macos-aarch64 (macho.c embeds the ad-hoc
 *     signature of sign.c).
 *
 * A reference out of range is an error that names its limit. The image's
 * function, static and line tables are filled for a64_print_asm,
 * a64_print_size and the debug symbols. */

#include "a64_impl.h"

#include "diag.h"
#include "elf.h"
#include "elf64.h"
#include "host_dbg.h"
#include "macho.h"
#include "thumb.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define B26_RANGE  (INT64_C(1) << 27) /* b, bl: ±128 MiB */
#define B19_RANGE  (INT64_C(1) << 20) /* b.cond, cbz, cbnz: ±1 MiB */
#define ADRP_RANGE (INT64_C(1) << 32) /* adrp: ±4 GiB */

static int link_error(struct a64_ctx *C, const char *fmt, ...) DIAG_PRINTF(2, 3);

static int link_error(struct a64_ctx *C, const char *fmt, ...)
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

/* ---- Step 1: branches inside a function ----------------------------------- */

static int in_range(int64_t off, int64_t range)
{
	return off >= -range && off < range && (off & 3) == 0;
}

static int resolve_labels(struct a64_ctx *C, struct a64_fn *fn)
{
	for (uint32_t i = 0; i < fn->nfixups; i++) {
		const struct a64_fixup *fx = &fn->fixups[i];
		int64_t range;
		switch (fx->kind) {
		case A64FX_B26_LABEL:
			range = B26_RANGE;
			break;
		case A64FX_BCOND19_LABEL:
		case A64FX_CBZ19_LABEL:
		case A64FX_CBNZ19_LABEL:
			range = B19_RANGE;
			break;
		case A64FX_TBZ14_LABEL:
		case A64FX_TBNZ14_LABEL:
			range = 32768;
			break;
		default:
			continue;
		}
		if (fx->target >= fn->nlabels || fn->label_pos[fx->target] == UINT32_MAX)
			return link_error(C, "AArch64: a branch in %s goes to a label never placed",
					  fn->name);
		int64_t off = ((int64_t)fn->label_pos[fx->target] - (int64_t)fx->word) * 4;
		if (!in_range(off, range))
			return link_error(C, "AArch64: a branch in %s is out of its range (%s)",
					  fn->name, range == B26_RANGE ? "±128 MiB" : range == B19_RANGE ? "±1 MiB" : "±32 KiB");
		int sf = (int)((fx->aux >> 5) & 1u), rt = (int)(fx->aux & 31u);
		unsigned bit = (fx->aux >> 5) & 63u;
		uint32_t w;
		switch (fx->kind) {
		case A64FX_B26_LABEL:
			w = a64_b((int32_t)off);
			break;
		case A64FX_BCOND19_LABEL:
			w = a64_b_cond((int)fx->aux, (int32_t)off);
			break;
		case A64FX_CBZ19_LABEL:
			w = a64_cbz(sf, rt, (int32_t)off);
			break;
		case A64FX_CBNZ19_LABEL:
			w = a64_cbnz(sf, rt, (int32_t)off);
			break;
		case A64FX_TBZ14_LABEL:
			w = a64_tbz(rt, bit, (int32_t)off);
			break;
		default:
			w = a64_tbnz(rt, bit, (int32_t)off);
			break;
		}
		fn->words[fx->word] = w;
	}
	return 0;
}

/* ---- Step 1: data sections ------------------------------------------------ */

static void pack_sections(struct a64_ctx *C)
{
	struct a64_image *img = C->img;
	uint32_t ro = 0, da = 0, bs = 0;

	for (uint32_t i = 0; i < C->nstatics; i++) {
		struct a64_static *st = &C->statics[i];
		uint32_t *pos = st->sect == HOST_SECT_RODATA ? &ro : st->sect == HOST_SECT_DATA ? &da : &bs;
		*pos = a64_align_up(*pos, st->align ? st->align : 1u);
		st->off = *pos;
		*pos += st->size;
	}
	if (C->extra_ro_len) {
		ro = a64_align_up(ro, 16u);
		C->extra_ro_base = ro;
		ro += C->extra_ro_len;
	} else {
		C->extra_ro_base = ro;
	}
	if (C->extra_bss_len) {
		bs = a64_align_up(bs, 16u);
		C->extra_bss_base = bs;
		bs += C->extra_bss_len;
	} else {
		C->extra_bss_base = bs;
	}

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
		const struct a64_static *st = &C->statics[i];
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

/* The .bss statics laid out again once the section's address is known, so
 * that one aligned to a page or more (a64.c's place_statics) starts on
 * such an address and not just at such an offset. Returns the new size;
 * .bss is the last section, so its address does not move. */
static uint32_t realign_bss(struct a64_ctx *C, uint64_t bss_vaddr)
{
	uint32_t bs = 0;
	for (uint32_t i = 0; i < C->nstatics; i++) {
		struct a64_static *st = &C->statics[i];
		if (st->sect != HOST_SECT_BSS)
			continue;
		uint64_t a = st->align ? st->align : 1u;
		uint64_t at = (bss_vaddr + bs + a - 1u) / a * a;
		st->off = (uint32_t)(at - bss_vaddr);
		bs = st->off + st->size;
	}
	if (C->extra_bss_len) {
		bs = a64_align_up(bs, 16u);
		C->extra_bss_base = bs;
		bs += C->extra_bss_len;
	} else {
		C->extra_bss_base = bs;
	}
	return bs;
}

/* ---- Step 2: addresses ---------------------------------------------------- */

static int sym_vaddr(struct a64_ctx *C, uint32_t sym, uint64_t *out)
{
	const struct a64_image *img = C->img;
	if (sym >= C->nsyms)
		return -1;
	const struct a64_sym *s = &C->syms[sym];
	switch (s->kind) {
	case A64SYM_FUNC:
		if (s->idx >= C->nfns)
			return -1;
		*out = C->fns[s->idx].vaddr;
		return 0;
	case A64SYM_STATIC: {
		if (s->idx >= C->nstatics)
			return -1;
		const struct a64_static *st = &C->statics[s->idx];
		uint64_t base = st->sect == HOST_SECT_RODATA ? img->rodata_vaddr
				: st->sect == HOST_SECT_DATA ? img->data_vaddr
							     : img->bss_vaddr;
		*out = base + st->off;
		return 0;
	}
	case A64SYM_RODATA:
		*out = img->rodata_vaddr + C->extra_ro_base + s->idx;
		return 0;
	case A64SYM_BSS:
		*out = img->bss_vaddr + C->extra_bss_base + s->idx;
		return 0;
	case A64SYM_GOT:
		if (s->idx >= C->nimports || !img->got_vaddr)
			return -1;
		*out = img->got_vaddr + (uint64_t)s->idx * 8u;
		return 0;
	case A64SYM_MARK:
		if (s->idx == A64M_RW_START)
			*out = img->data_size ? img->data_vaddr : img->bss_vaddr;
		else if (s->idx == A64M_TEXT)
			*out = img->text_vaddr;
		else
			*out = img->bss_vaddr + img->bss_size;
		return 0;
	default:
		return -1;
	}
}

static int patch_fn(struct a64_ctx *C, struct a64_fn *fn)
{
	for (uint32_t i = 0; i < fn->nfixups; i++) {
		const struct a64_fixup *fx = &fn->fixups[i];
		if (fx->kind < A64FX_B26_SYM)
			continue;
		uint64_t target;
		if (sym_vaddr(C, fx->target, &target) != 0)
			return link_error(C, "AArch64: %s refers to a symbol that has no address", fn->name);
		target += (uint64_t)fx->addend;
		uint64_t pc = fn->vaddr + (uint64_t)fx->word * 4u;
		int64_t off = (int64_t)(target - pc);
		int rd = (int)(fx->aux & 31u);
		switch (fx->kind) {
		case A64FX_B26_SYM:
		case A64FX_BL26_SYM:
			if (!in_range(off, B26_RANGE))
				return link_error(C, "AArch64: a call in %s is out of the range of "
						  "b/bl (±128 MiB)", fn->name);
			fn->words[fx->word] = fx->kind == A64FX_BL26_SYM ? a64_bl((int32_t)off)
									 : a64_b((int32_t)off);
			break;
		case A64FX_ADRP_ADD:
		case A64FX_ADRP_LDR_GOT:
		case A64FX_ADRP_MEM: {
			int64_t page = (int64_t)((target & ~UINT64_C(0xfff)) - (pc & ~UINT64_C(0xfff)));
			if (page < -ADRP_RANGE || page >= ADRP_RANGE)
				return link_error(C, "AArch64: an address in %s is out of the range "
						  "of adrp (±4 GiB)", fn->name);
			uint32_t lo12 = (uint32_t)(target & 0xfffu);
			if (fx->word + 1u >= fn->nwords)
				return link_error(C, "AArch64: a truncated adrp pair in %s", fn->name);
			fn->words[fx->word] = a64_adrp(rd, page);
			if (fx->kind == A64FX_ADRP_ADD) {
				fn->words[fx->word + 1u] = a64_add_imm(1, rd, rd, lo12, 0);
			} else if (fx->kind == A64FX_ADRP_LDR_GOT) {
				if (lo12 & 7u)
					return link_error(C, "AArch64: a GOT slot used in %s is not "
							  "8-byte aligned", fn->name);
				fn->words[fx->word + 1u] = a64_ldr_uimm(1, rd, rd, lo12);
			} else {
				uint32_t scale = fx->aux >> 5;
				if (lo12 & ((1u << scale) - 1u))
					return link_error(C, "AArch64: an adrp memory access in %s is misaligned",
							  fn->name);
				fn->words[fx->word + 1u] |= ((lo12 >> scale) & 0xfffu) << 10;
			}
			break;
		}
		default:
			break;
		}
	}
	return 0;
}

void a64_assign_vaddrs(struct a64_ctx *C)
{
	struct a64_image *img = C->img;
	for (uint32_t i = 0; i < C->nfns; i++)
		C->fns[i].vaddr = img->text_vaddr + C->fns[i].text_off;
	for (uint32_t i = 0; i < C->nstatics; i++) {
		struct a64_static *st = &C->statics[i];
		uint64_t base = st->sect == HOST_SECT_RODATA ? img->rodata_vaddr
				: st->sect == HOST_SECT_DATA ? img->data_vaddr
							     : img->bss_vaddr;
		st->vaddr = base + st->off;
	}
	img->entry_vaddr = C->start_fn_idx != UINT32_MAX ? C->fns[C->start_fn_idx].vaddr
							 : img->text_vaddr;
}

/* ---- The image's own tables ----------------------------------------------- */

static void fill_tables(struct a64_ctx *C)
{
	struct a64_image *img = C->img;

	img->nfuncs = C->nfns;
	img->funcs = arena_alloc(C->a, (C->nfns ? C->nfns : 1u) * sizeof *img->funcs);
	uint32_t nlines = 0, ntraps = 0;
	for (uint32_t i = 0; i < C->nfns; i++) {
		const struct a64_fn *fn = &C->fns[i];
		struct host_func_rec *r = &img->funcs[i];
		r->name = fn->name;
		r->vaddr = fn->vaddr;
		r->size = fn->nwords * 4u;
		r->instrs = fn->nwords;
		r->stack_frame = fn->stack_frame;
		r->is_export = fn->is_export;
		r->depth = fn->depth;
		r->ir_fn = fn->ir;
		r->fb_off = fn->fb_off;
		r->body = fn->vaddr + (uint64_t)fn->body_word * 4u;
		r->regs = fn->dbg_regs;
		r->slots = fn->dbg_slots;
		nlines += fn->nlines;
		ntraps += fn->ntraps;
	}

	img->nstatics = C->nstatics;
	img->statics = arena_alloc(C->a, (C->nstatics ? C->nstatics : 1u) * sizeof *img->statics);
	for (uint32_t i = 0; i < C->nstatics; i++) {
		const struct a64_static *st = &C->statics[i];
		img->statics[i] = (struct host_static_rec){st->name, st->vaddr, st->size, st->sect};
	}

	img->lines = arena_alloc(C->a, (nlines ? nlines : 1u) * sizeof *img->lines);
	img->nlines = 0;
	for (uint32_t i = 0; i < C->nfns; i++) {
		const struct a64_fn *fn = &C->fns[i];
		for (uint32_t k = 0; k < fn->nlines; k++) {
			const struct a64_line_mark *m = &fn->lines[k];
			if (!diag_file(m->sp.file))
				continue;
			struct host_line_rec *l = &img->lines[img->nlines++];
			l->vaddr = fn->vaddr + (uint64_t)m->word * 4u;
			l->file = m->sp.file;
			l->sp = m->sp;
			diag_line_col(m->sp.file, m->sp.start, &l->line, &l->col);
		}
	}

	img->traps = arena_alloc(C->a, (ntraps ? ntraps : 1u) * sizeof *img->traps);
	img->ntraps = 0;
	for (uint32_t i = 0; i < C->nfns; i++) {
		const struct a64_fn *fn = &C->fns[i];
		for (uint32_t k = 0; k < fn->ntraps; k++)
			img->traps[img->ntraps++] = (struct host_trap_rec){
				fn->vaddr + (uint64_t)fn->traps[k].word * 4u, fn->traps[k].reason, fn->traps[k].sp};
	}

	img->nimports = C->nimports;
	img->imports = arena_alloc(C->a, (C->nimports ? C->nimports : 1u) * sizeof *img->imports);
	for (uint32_t i = 0; i < C->nimports; i++)
		img->imports[i] = C->imports[i].name;
}

void a64_put_text(struct a64_ctx *C)
{
	struct a64_image *img = C->img;
	for (uint32_t i = 0; i < C->nfns; i++) {
		const struct a64_fn *fn = &C->fns[i];
		uint8_t *p = img->text + fn->text_off;
		for (uint32_t k = 0; k < fn->nwords; k++) {
			uint32_t w = fn->words[k];
			p[4 * k + 0] = (uint8_t)w;
			p[4 * k + 1] = (uint8_t)(w >> 8);
			p[4 * k + 2] = (uint8_t)(w >> 16);
			p[4 * k + 3] = (uint8_t)(w >> 24);
		}
	}
}

/* ---- Linux: ELF64 ---------------------------------------------------------- */

enum { MODE_STATIC, MODE_DYNAMIC, MODE_SHARED };

static char *prefixed(struct a64_ctx *C, const char *name)
{
	size_t n = strlen(name);
	char *s = arena_alloc(C->a, n + 2);
	s[0] = '_';
	memcpy(s + 1, name, n + 1);
	return s;
}

/* The addresses the references in the statics' initial bytes refer to
 * (ir_ref), written into .data once every static has its address: the
 * offsets within .data of the words written in *offs (*n of them), for
 * the loader's rebases or relocations where the image moves. For a
 * relocatable Mach-O, write section-relative addends and give the linker
 * the corresponding sections. refuse: the kind of image that cannot
 * carry them (an ELF object or library), or NULL. */
int a64_patch_refs(struct a64_ctx *C, uint64_t **offs, uint32_t *np, uint8_t **sections, const char *refuse)
{
	uint32_t n = 0, k = 0;
	for (uint32_t i = 0; i < C->nstatics; i++)
		n += C->statics[i].nrelocs;
	*offs = NULL;
	*np = 0;
	if (sections)
		*sections = NULL;
	if (!n)
		return 0;
	if (sections) {
		if (n > OBJ_MAX_RELS)
			return link_error(C, "AArch64: more than OBJ_MAX_RELS = %u data relocations", OBJ_MAX_RELS);
		*sections = arena_alloc(C->a, n * sizeof **sections);
	}
	*offs = arena_alloc(C->a, n * sizeof **offs);
	for (uint32_t i = 0; i < C->nstatics; i++) {
		const struct a64_static *st = &C->statics[i];
		for (uint32_t r = 0; r < st->nrelocs; r++) {
			const struct lay_reloc *x = &st->relocs[r];
			struct ir_static *t = ir_ref_static(st->ir, x->target);
			uint32_t j = t && t->id < C->nstatic_ids ? C->static_of_id[t->id] : UINT32_MAX;
			if (refuse || j == UINT32_MAX || j >= C->nstatics || x->ptr != 8 ||
			    st->sect != HOST_SECT_DATA) {
				error_at(st->ir->sp, refuse ? "the initial value of static %s holds a reference, "
					 "which %s cannot carry (it has no relocations for data)"
					 : "the initial value of static %s refers to a value the AArch64 backend "
					 "did not place", st->name, refuse);
				C->errors++;
				return -1;
			}
			uint64_t at = (uint64_t)st->off + x->off, v = C->statics[j].vaddr;
			if (sections) {
				(*sections)[k] = C->statics[j].sect;
				v = C->statics[j].off;
			}
			for (uint32_t b = 0; b < 8; b++)
				C->img->data[at + b] = (uint8_t)(v >> (8 * b));
			(*offs)[k++] = at;
		}
	}
	*np = k;
	return 0;
}

static int emit_elf(struct a64_ctx *C)
{
	struct a64_image *img = C->img;
	int mode = C->is_shared ? MODE_SHARED : (C->is_dynamic || C->nimports) ? MODE_DYNAMIC : MODE_STATIC;
	int debug = (C->flags & HOST_OPT_DEBUG) != 0;

	uint32_t nexp = 0;
	for (uint32_t i = 0; i < C->nfns; i++)
		nexp += mode == MODE_SHARED && C->fns[i].is_export;
	struct elf64_sym *exports = arena_alloc(C->a, (nexp ? nexp : 1u) * sizeof *exports);
	uint32_t ndbg = debug ? C->nfns + C->nstatics : 0;
	struct elf64_sym *dbg = arena_alloc(C->a, (ndbg ? ndbg : 1u) * sizeof *dbg);
	const char **imports = arena_alloc(C->a, (C->nimports ? C->nimports : 1u) * sizeof *imports);
	for (uint32_t i = 0; i < C->nimports; i++)
		imports[i] = C->imports[i].name;

	/* The names fix .dynstr's and .strtab's sizes: set them before the
	 * layout, the addresses after. */
	uint32_t k = 0;
	for (uint32_t i = 0; i < C->nfns && nexp; i++) {
		if (!C->fns[i].is_export)
			continue;
		exports[k++] = (struct elf64_sym){C->fns[i].name, 0, 0, ELF64_STB_GLOBAL,
						  ELF64_STT_FUNC, ELF64_SECT_TEXT};
	}
	if (debug) {
		k = 0;
		for (uint32_t i = 0; i < C->nfns; i++)
			dbg[k++] = (struct elf64_sym){C->fns[i].name, 0, 0,
						      C->fns[i].is_export ? ELF64_STB_GLOBAL : ELF64_STB_LOCAL,
						      ELF64_STT_FUNC, ELF64_SECT_TEXT};
		for (uint32_t i = 0; i < C->nstatics; i++) {
			const struct a64_static *st = &C->statics[i];
			dbg[k++] = (struct elf64_sym){st->name, 0, st->size, ELF64_STB_LOCAL, ELF64_STT_OBJECT,
						      st->sect == HOST_SECT_RODATA ? ELF64_SECT_RODATA
						      : st->sect == HOST_SECT_DATA ? ELF64_SECT_DATA
										   : ELF64_SECT_BSS};
		}
	}

	struct elf64_image ei;
	memset(&ei, 0, sizeof ei);
	ei.machine = EM_AARCH64;
	ei.text_size = img->text_size;
	ei.rodata_size = img->rodata_size;
	ei.data_size = img->data_size;
	ei.bss_size = img->bss_size;
	ei.tbss_size = C->linux_pthreads ? 8u : 0u;
	/* the libraries only an image that imports needs (docs/host.md §19.1) */
	ei.needed = C->nimports || mode == MODE_DYNAMIC ? C->needed : NULL;
	ei.nneeded = C->nimports || mode == MODE_DYNAMIC ? C->nneeded : 0;
	ei.interp = C->hm->loader && C->hm->loader[0] ? C->hm->loader : NULL;
	ei.soname = mode == MODE_SHARED ? C->ident : NULL;
	ei.imports = imports;
	ei.nimports = C->nimports;
	ei.exports = exports;
	ei.nexports = nexp;
	ei.debug = debug;
	ei.syms = dbg;
	ei.nsyms = ndbg;

	struct elf64_layout lay;
	int rc = mode == MODE_SHARED	? elf64_shared_layout(&ei, &lay)
		 : mode == MODE_DYNAMIC ? elf64_dynamic_layout(&ei, &lay)
					: elf64_static_layout(&ei, &lay);
	if (rc != 0)
		return link_error(C, "AArch64: the ELF64 writer refused the layout");
	uint32_t bs = realign_bss(C, lay.bss_vaddr);
	if (bs != img->bss_size) {   /* the larger .bss, at the same address */
		img->bss_size = ei.bss_size = bs;
		rc = mode == MODE_SHARED ? elf64_shared_layout(&ei, &lay)
		     : mode == MODE_DYNAMIC ? elf64_dynamic_layout(&ei, &lay)
					    : elf64_static_layout(&ei, &lay);
		if (rc != 0)
			return link_error(C, "AArch64: the ELF64 writer refused the layout");
	}
	img->text_vaddr = lay.text_vaddr;
	img->rodata_vaddr = lay.rodata_vaddr;
	img->data_vaddr = lay.data_vaddr;
	img->bss_vaddr = lay.bss_vaddr;
	img->got_vaddr = lay.got_vaddr;
	img->is_dynamic = mode != MODE_STATIC;
	img->needed = ei.needed ? (const char **)ei.needed : NULL;
	img->nneeded = ei.nneeded;
	img->loader = mode == MODE_DYNAMIC ? (ei.interp ? ei.interp : ELF64_INTERP_AARCH64) : NULL;
	img->soname = ei.soname;

	a64_assign_vaddrs(C);
	for (uint32_t i = 0; i < C->nfns; i++) {
		if (patch_fn(C, &C->fns[i]) != 0)
			return -1;
	}
	a64_put_text(C);
	/* an executable is at its addresses (ET_EXEC): no relocations */
	uint64_t *refs;
	uint32_t nrefs;
	if (a64_patch_refs(C, &refs, &nrefs, NULL, mode == MODE_SHARED ? "an ELF library" : NULL) != 0)
		return -1;

	k = 0;
	for (uint32_t i = 0; i < C->nfns && nexp; i++) {
		if (!C->fns[i].is_export)
			continue;
		exports[k].value = C->fns[i].vaddr;
		exports[k].size = C->fns[i].nwords * 4u;
		k++;
	}
	if (debug) {
		k = 0;
		for (uint32_t i = 0; i < C->nfns; i++) {
			dbg[k].value = C->fns[i].vaddr;
			dbg[k].size = C->fns[i].nwords * 4u;
			k++;
		}
		for (uint32_t i = 0; i < C->nstatics; i++)
			dbg[k++].value = C->statics[i].vaddr;
	}

	if (debug) {   /* the DWARF of the image (docs/debug.md §14) */
		struct elf64_extra_sect *xs = NULL;
		uint32_t nx = 0;
		fill_tables(C);
		if (host_dbg_elf(C->a, img, C->ir, 0, &xs, &nx) != 0)
			return -1;
		ei.extra_sects = xs;
		ei.nextra_sects = nx;
	}
	ei.entry = mode == MODE_SHARED ? 0 : img->entry_vaddr;
	ei.text = img->text;
	ei.rodata = img->rodata;
	ei.data = img->data;
	struct elf64_buf out = {0};
	rc = mode == MODE_SHARED    ? elf64_write_shared(C->a, &ei, &out)
	     : mode == MODE_DYNAMIC ? elf64_write_dynamic(C->a, &ei, &out)
				    : elf64_write_static(C->a, &ei, &out);
	if (rc != 0)
		return link_error(C, "AArch64: the ELF64 writer failed");
	img->bytes = out.bytes;
	img->size = out.size;
	return 0;
}

/* ---- macOS: Mach-O ---------------------------------------------------------- */

static int emit_macho(struct a64_ctx *C)
{
	struct a64_image *img = C->img;
	int debug = (C->flags & HOST_OPT_DEBUG) != 0;
	char err[256];

	struct macho_import *imports =
		arena_alloc(C->a, (C->nimports ? C->nimports : 1u) * sizeof *imports);
	for (uint32_t i = 0; i < C->nimports; i++) {
		/* an import of any library: libSystem's when it is the only one,
		 * else whichever image defines it (docs/host.md §19.3) */
		uint32_t ord = C->nneeded > 1 ? MACHO_ORDINAL_FLAT : 1u;
		for (uint32_t d = 0; C->imports[i].lib && d < C->nneeded; d++) {
			if (!strcmp(C->needed[d], C->imports[i].lib)) {
				ord = d + 1u;
				break;
			}
		}
		imports[i] = (struct macho_import){C->imports[i].name, ord};
	}

	uint32_t nexp = 0;
	for (uint32_t i = 0; i < C->nfns; i++)
		nexp += C->is_shared && C->fns[i].is_export;
	struct macho_export *exports = arena_alloc(C->a, (nexp ? nexp : 1u) * sizeof *exports);
	uint32_t nloc = debug ? C->nfns + C->nstatics : 0;
	struct macho_sym *locals = arena_alloc(C->a, (nloc ? nloc : 1u) * sizeof *locals);

	struct macho_input in;
	memset(&in, 0, sizeof in);
	in.filetype = C->is_shared ? MACHO_DYLIB : MACHO_EXECUTE;
	in.ident = C->ident;   /* the file's name, as codesign gives it (docs/host.md §11) */
	/* a C program linked against it finds it on its run paths (docs/export.md §11.2) */
	char *install = NULL;
	if (C->is_shared) {
		const char *id = C->ident ? C->ident : "libgyr.dylib";
		install = arena_alloc(C->a, strlen(id) + 8);
		snprintf(install, strlen(id) + 8, "@rpath/%s", id);
	}
	in.install_name = install;
	in.text_size = img->text_size;
	in.rodata_size = img->rodata_size;
	in.entry_offset = C->start_fn_idx != UINT32_MAX ? C->fns[C->start_fn_idx].text_off : 0;
	in.data_size = img->data_size;
	in.bss_size = img->bss_size;
	in.dylibs = C->nneeded ? C->needed : NULL;
	in.ndylibs = C->nneeded;
	in.imports = imports;
	in.nimports = C->nimports;

	struct macho_layout lay;
	if (macho_layout(&in, &lay, err, sizeof err) != 0)
		return link_error(C, "AArch64: Mach-O layout: %s", err);
	uint32_t bs = realign_bss(C, lay.bss_vmaddr);
	if (bs != img->bss_size) {   /* the larger .bss, at the same address */
		img->bss_size = in.bss_size = bs;
		if (macho_layout(&in, &lay, err, sizeof err) != 0)
			return link_error(C, "AArch64: Mach-O layout: %s", err);
	}
	img->text_vaddr = lay.text_vmaddr;
	img->rodata_vaddr = lay.const_vmaddr;
	img->data_vaddr = lay.data_vmaddr;
	img->bss_vaddr = lay.bss_vmaddr;
	img->got_vaddr = C->nimports ? lay.got_vmaddr : 0;
	img->is_dynamic = 1;
	img->needed = C->needed;
	img->nneeded = C->nneeded;
	img->loader = C->is_shared ? NULL : MACHO_DEFAULT_DYLINKER;
	img->soname = install;

	a64_assign_vaddrs(C);
	for (uint32_t i = 0; i < C->nfns; i++) {
		if (patch_fn(C, &C->fns[i]) != 0)
			return -1;
	}
	a64_put_text(C);
	/* the image slides when loaded: dyld rebases each address in .data,
	 * offsets within the __DATA segment (the GOT before .data) */
	uint64_t *refs;
	uint32_t nrefs;
	if (a64_patch_refs(C, &refs, &nrefs, NULL, NULL) != 0)
		return -1;
	for (uint32_t i = 0; i < nrefs; i++)
		refs[i] += lay.data_vmaddr - lay.data_seg_vmaddr;
	in.rebases = refs;
	in.nrebases = nrefs;

	uint32_t k = 0;
	for (uint32_t i = 0; i < C->nfns && nexp; i++) {
		if (C->fns[i].is_export)
			exports[k++] = (struct macho_export){prefixed(C, C->fns[i].name), C->fns[i].vaddr};
	}
	if (debug) {
		k = 0;
		for (uint32_t i = 0; i < C->nfns; i++)
			locals[k++] = (struct macho_sym){prefixed(C, C->fns[i].name), C->fns[i].vaddr};
		for (uint32_t i = 0; i < C->nstatics; i++)
			locals[k++] = (struct macho_sym){prefixed(C, C->statics[i].name), C->statics[i].vaddr};
	}

	in.text = img->text;
	in.rodata = img->rodata;
	in.data = img->data;
	in.exports = exports;
	in.nexports = nexp;
	in.locals = locals;
	in.nlocals = nloc;

	struct macho_layout lay2;
	uint8_t *bytes = NULL;
	size_t len = 0;
	if (macho_write(C->a, &in, &bytes, &len, &lay2, err, sizeof err) != 0)
		return link_error(C, "AArch64: Mach-O writer: %s", err);
	if (lay2.text_vmaddr != lay.text_vmaddr || lay2.const_vmaddr != lay.const_vmaddr ||
	    lay2.data_vmaddr != lay.data_vmaddr || lay2.bss_vmaddr != lay.bss_vmaddr ||
	    lay2.got_vmaddr != lay.got_vmaddr)
		return link_error(C, "AArch64: the Mach-O layout moved between the query and the "
				  "write (exports or symbols changed the header)");
	img->bytes = bytes;
	img->size = len;
	return 0;
}

int a64_link_and_emit(struct a64_ctx *C)
{
	struct a64_image *img = C->img;

	/* 1. .text: functions in order, each at a multiple of 4 (16 for speed). */
	uint32_t pos = 0;
	for (uint32_t i = 0; i < C->nfns; i++) {
		struct a64_fn *fn = &C->fns[i];
		if (i > 0 && (C->flags & HOST_OPT_SPEED))
			pos = a64_align_up(pos, 16u);
		fn->text_off = pos;
		if ((uint64_t)pos + (uint64_t)fn->nwords * 4u > UINT32_MAX)
			return link_error(C, "AArch64: .text is over 4 GiB at %s", fn->name);
		pos += fn->nwords * 4u;
		if (resolve_labels(C, fn) != 0)
			return -1;
	}
	img->text_size = pos;
	if (!pos)
		return link_error(C, "AArch64: the program has no code");
	img->text = arena_alloc(C->a, pos);
	/* padding between functions: udf #0 (all zeros) */
	memset(img->text, 0, pos);

	pack_sections(C);

	/* 2. the writer's layout, the addresses, the image. */
	if (C->is_lib && !C->is_shared && !C->is_darwin) {   /* ELF objects lack data relocations */
		uint64_t *refs;
		uint32_t nrefs;
		if (a64_patch_refs(C, &refs, &nrefs, NULL, "an object file") != 0)
			return -1;
	}
	int rc = C->is_lib && !C->is_shared ? a64_emit_object(C, C->ident ? C->ident : "a.o")
		 : C->is_darwin ? emit_macho(C) : emit_elf(C);
	if (rc != 0)
		return -1;
	fill_tables(C);
	return 0;
}

/* ---- Dumps ------------------------------------------------------------------ */

void a64_print_asm(const struct a64_image *img, FILE *out)
{
	for (uint32_t i = 0; i < img->nfuncs; i++) {
		const struct host_func_rec *f = &img->funcs[i];
		fprintf(out, "%s%016" PRIx64 " <%s>:\n", i ? "\n" : "", f->vaddr, f->name);
		const uint8_t *p = img->text + (f->vaddr - img->text_vaddr);
		for (uint32_t k = 0; k + 4u <= f->size; k += 4u) {
			uint32_t w = (uint32_t)p[k] | (uint32_t)p[k + 1] << 8 | (uint32_t)p[k + 2] << 16 |
				     (uint32_t)p[k + 3] << 24;
			char buf[128];
			a64_disasm(w, f->vaddr + k, buf, sizeof buf);
			fprintf(out, "%8" PRIx64 ":\t%08x \t%s\n", f->vaddr + k, w, buf);
		}
	}
}

void a64_print_size(const struct a64_image *img, FILE *out)
{
	static const char *const sect[] = {"rodata", "data", "bss"};
	fprintf(out, "%-40s %8s %8s\n", "function", "bytes", "frame");
	for (uint32_t i = 0; i < img->nfuncs; i++) {
		const struct host_func_rec *f = &img->funcs[i];
		fprintf(out, "%-40s %8u %8u%s\n", f->name, f->size, f->stack_frame,
			f->is_export ? "  export" : "");
	}
	if (img->nstatics) {
		fprintf(out, "\n%-40s %8s %8s\n", "static", "bytes", "section");
		for (uint32_t i = 0; i < img->nstatics; i++) {
			const struct host_static_rec *s = &img->statics[i];
			fprintf(out, "%-40s %8u %8s\n", s->name, s->size,
				s->section < 3 ? sect[s->section] : "?");
		}
	}
	fprintf(out, "\ntext %zu, rodata %zu, data %zu, bss %zu, imports %u; image %zu bytes\n",
		img->text_size, img->rodata_size, img->data_size, img->bss_size, img->nimports,
		img->size);
	uint64_t tls = 0;   /* std.tls's RAM per connection (docs/tls.md §7) */
	int any_tls = 0;
	for (uint32_t i = 0; i < img->nstatics; i++)
		if (!strncmp(img->statics[i].name, "tls.mem.", 8)) {
			tls += img->statics[i].size;
			any_tls = 1;
		}
	if (any_tls) {
		uint32_t n = img->tls_connections ? img->tls_connections : 1;
		fprintf(out, "tls ram %" PRIu64 " bytes: %u connection%s x %" PRIu64 "\n", tls, n,
			n == 1 ? "" : "s", tls / n);
	}
	if (img->ds_region)   /* docs/host.md §13.1 */
		fprintf(out, "data stacks: %" PRIu64 " bytes of address space reserved at the start "
			"(MAP_NORESERVE), a guard of %u bytes above each of its %u stack%s\n",
			img->ds_region, img->ds_guard,
			img->ds_guards, img->ds_guards == 1 ? "" : "s");
	if (img->stack_size) {   /* docs/host.md §13.2 */
		if (img->stack_bound)
			fprintf(out, "main stack: %" PRIu64 " bytes (the frames and C calls' bound %" PRIu64
				" and %u more), a guard of %" PRIu64 " bytes below\n", img->stack_size,
				img->stack_bound, A64_STACK_MARGIN, img->stack_guard);
		else
			fprintf(out, "main stack: %" PRIu64 " bytes (unbounded: recursion or a call "
				"through a function value), a guard of %" PRIu64 " bytes below\n",
				img->stack_size, img->stack_guard);
	}
	for (uint32_t k = 0; k < img->nthreads; k++) {   /* docs/threads.md §8 */
		const struct a64_thread_rec *t = &img->threads[k];
		if (t->bound)
			fprintf(out, "thread %s: stack %" PRIu64 " bytes (the frames' bound %" PRIu64 " and %u "
				"more, a page multiple)", t->name, t->stack, t->bound,
				A64_STACK_MARGIN + A64_THREAD_RT_STACK);
		else
			fprintf(out, "thread %s: stack %" PRIu64 " bytes (unbounded: recursion or a call "
				"through a function value)", t->name, t->stack);
		fprintf(out, ", a guard of %" PRIu64 " bytes below; %u bytes of block (%u of header, %u of "
			"statics, %u initialised)\n", t->guard, t->block, img->thread_header ? img->thread_header : A64_THREAD_HEADER, t->statics,
			t->init);
	}
}
