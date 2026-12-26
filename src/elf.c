/* The ELF container (docs/debug.md §2, §3) and what goes in it from each
 * backend (§4, §6): a debug image of an avr_image or a thumb_image, and
 * the writer of a 32-bit little-endian executable with its program
 * headers, sections, symbols, mapping symbols, attributes and the DWARF
 * sections dwarf.c encodes. */

#define _XOPEN_SOURCE 700  /* POSIX: getcwd */

#include "elf.h"

#include "avr.h"
#include "avr_impl.h"
#include "diag.h"
#include "sim_rv32.h"
#include "thumb.h"
#include "thumb_impl.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- the debug image of a backend's result (docs/debug.md §4) ------------------------ */

static uint32_t add_sect(struct dbg_image *d, const char *name, uint32_t vma, uint32_t lma,
			 uint32_t size, const uint8_t *bytes, int exec, int write)
{
	assert(d->nsects < DBG_MAX_SECTS);
	struct dbg_sect *s = &d->sects[d->nsects];
	s->name = name;
	s->vma = vma;
	s->lma = lma;
	s->size = size;
	s->bytes = bytes;
	s->nobits = bytes == NULL;
	s->exec = (uint8_t)exec;
	s->write = (uint8_t)write;
	return d->nsects++;
}

static uint8_t sect_of(const struct dbg_image *d, uint32_t addr)
{
	for (uint32_t i = 0; i < d->nsects; i++)
		if (addr >= d->sects[i].vma && addr - d->sects[i].vma < d->sects[i].size)
			return (uint8_t)i;
	return 0xFF;
}

/* The section header index of the section holding addr (SHN_ABS when none does). */
static uint32_t shndx_of(const struct dbg_image *d, uint32_t addr)
{
	uint8_t s = sect_of(d, addr);
	return s == 0xFF ? 0xFFF1 : 1u + s;
}

/* The row of one instruction from its source file and position. */
static void set_row(struct dbg_row *r, uint32_t addr, uint32_t size, uint32_t file, uint32_t pos)
{
	r->addr = addr;
	r->size = (uint8_t)size;
	r->flags = 0;
	if (!file || !pos || file - 1 >= diag_file_count()) {
		r->file = DBG_NONE;
		r->line = r->col = 0;
		return;
	}
	r->file = file - 1;
	diag_line_col(r->file, pos - 1, &r->line, &r->col);
}

static void set_decl(struct dbg_func *f, const struct ir_func *ir)
{
	f->file = DBG_NONE;
	if (!ir || ir->sp.file >= diag_file_count())
		return;
	f->file = ir->sp.file;
	diag_line_col(f->file, ir->sp.start, &f->line, &f->col);
}

static void init_image(struct dbg_image *d, arena *a, uint32_t nfuncs, uint32_t nstatics)
{
	memset(d, 0, sizeof *d);
	d->a = a;
	d->funcs = arena_alloc(a, (nfuncs + 1) * sizeof *d->funcs);
	d->statics = arena_alloc(a, (nstatics + 1) * sizeof *d->statics);
	d->producer = "gyr";
	static char cwd[4096];
	d->comp_dir = getcwd(cwd, sizeof cwd) ? cwd : ".";
}

/* The prologue's end: the first instruction of the body gets the flag. */
static void mark_prologue_end(struct dbg_func *f, uint32_t body)
{
	for (uint32_t i = 0; i < f->nrows; i++)
		if (f->rows[i].addr >= body) {
			f->rows[i].flags |= DBG_PROLOGUE_END;
			return;
		}
}

void dbg_from_avr(struct dbg_image *d, arena *a, const struct avr_image *img)
{
	init_image(d, a, img->nfns, img->nstatics);
	d->machine = EM_AVR;
	const char *arch = img->m->arch ? img->m->arch : "";
	d->flags = !strncmp(arch, "Avr", 3) ? (uint32_t)strtoul(arch + 3, NULL, 10) : 0;
	/* .text up to .data's initial bytes or the first flash static, .rodata after them */
	uint32_t ro = img->flash_size;
	for (uint32_t i = 0; i < img->nstatics; i++)
		if (img->statics[i].space == IRS_FLASH && img->statics[i].addr < ro)
			ro = img->statics[i].addr;
	if (img->data_size && ro < img->data_load + img->data_size)
		ro = img->data_load + img->data_size;
	add_sect(d, ".text", 0, 0, img->data_size ? img->data_load : ro, img->flash, 1, 0);
	if (img->data_size)
		add_sect(d, ".data", AVR_DATA_OFFSET + img->data_start, img->data_load, img->data_size,
			 img->flash + img->data_load, 0, 1);
	if (img->flash_size > ro)
		add_sect(d, ".rodata", ro, ro, img->flash_size - ro, img->flash + ro, 0, 0);
	if (img->bss_size)
		add_sect(d, ".bss", AVR_DATA_OFFSET + img->bss_start, AVR_DATA_OFFSET + img->bss_start,
			 img->bss_size, NULL, 0, 1);
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct avr_fn *fn = &img->fns[i];
		if (!fn->size)
			continue;
		struct dbg_func *f = &d->funcs[d->nfuncs++];
		f->name = fn->kind == AVRF_VECTORS ? "__vectors" : fn->name;
		f->addr = fn->addr;
		f->size = fn->size;
		set_decl(f, fn->kind == AVRF_FUNC || fn->kind == AVRF_ISR ? fn->ir : NULL);
		if (f->file == DBG_NONE)
			continue;
		f->rows = arena_alloc(a, (fn->nmi + 1) * sizeof *f->rows);
		uint32_t body = fn->addr + fn->size;
		for (uint32_t k = 0; k < fn->nmi; k++) {
			const struct avr_mi *m = &fn->mi[k];
			if (!m->words)
				continue;
			set_row(&f->rows[f->nrows++], fn->addr + m->addr, 2u * m->words, m->file, m->pos);
			if (!m->pro && fn->addr + m->addr < body)
				body = fn->addr + m->addr;
		}
		mark_prologue_end(f, body);
	}
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct avr_static *st = &img->statics[i];
		struct dbg_static *s = &d->statics[d->nstatics++];
		s->name = st->name;
		s->addr = st->space == IRS_FLASH ? st->addr : AVR_DATA_OFFSET + st->addr;
		s->size = st->size;
		s->sect = sect_of(d, s->addr);
	}
}

/* The frame of a Thumb function from its prologue and epilogues
 * (docs/debug.md §6): pushes, the moves of r8..r11 to the low registers
 * the second push saves, and the stack pointer's moves. */
static void thumb_cfi(struct dbg_func *f, const struct thumb_fn *fn, arena *a)
{
	f->cfi = arena_alloc(a, (2 * fn->nmi + 2) * sizeof *f->cfi);
	struct dbg_cfi st, body;
	memset(&st, 0, sizeof st);
	memset(&body, 0, sizeof body);
	int8_t moved[8];            /* low register k holds high register moved[k] (-1: itself) */
	memset(moved, -1, sizeof moved);
	int32_t lit = 0;            /* the literal the last ldr loaded */
	int in_epi = 0;
	for (uint32_t k = 0; k < fn->nmi; k++) {
		const struct thumb_mi *m = &fn->mi[k];
		uint32_t size = m->size;
		if (!size)
			continue;
		uint32_t end = m->addr + size;   /* Thumb MIs have absolute addresses */
		if (in_epi && m->pro != 2) {
			/* the code after an epilogue: the body's frame again */
			st = body;
			st.addr = m->addr;
			f->cfi[f->ncfi++] = st;
			in_epi = 0;
		}
		if (!m->pro && m->kind == TK_OP && (m->op == CM_PUSH || m->op == CM_POP) &&
		    !(m->list & 0xC000)) {
			/* a push in the body that a pop undoes (a far call keeps r0 so,
			 * docs/thumb.md §15): the CFA moves, no register is saved */
			uint32_t n = 4 * (uint32_t)__builtin_popcount(m->list);
			st.cfa = m->op == CM_PUSH ? st.cfa + n : st.cfa - n;
			st.addr = end;
			if (f->ncfi && f->cfi[f->ncfi - 1].addr == end)
				f->ncfi--;
			f->cfi[f->ncfi++] = st;
			continue;
		}
		if (!m->pro)
			continue;
		in_epi = m->pro == 2;
		struct dbg_cfi was = st;
		if (m->kind == TK_LIT) {
			lit = (int32_t)fn->lits[m->target].value;
		} else if (m->kind == TK_OP && m->op == CM_MOV_HI && m->rd < 8 && m->rm >= 8) {
			moved[m->rd] = (int8_t)m->rm;
		} else if (m->kind == TK_OP &&
			   (m->op == CM_PUSH || (m->op == CM_STM_W && m->rn == 13))) {
			uint32_t n = (uint32_t)__builtin_popcount(m->list);
			st.cfa += 4 * n;
			uint32_t i = 0;
			for (uint32_t r = 0; r < 16; r++) {
				if (!(m->list & (1u << r)))
					continue;
				uint32_t reg = r < 8 && moved[r] >= 0 ? (uint32_t)moved[r] : r;
				st.saved |= 1u << reg;
				st.at[reg] = (uint8_t)((st.cfa - 4 * i) / 4);
				i++;
			}
		} else if (m->kind == TK_OP &&
			   (m->op == CM_POP || (m->op == CM_LDM_W && m->rn == 13))) {
			st.cfa -= 4 * (uint32_t)__builtin_popcount(m->list);
			for (uint32_t r = 0; r < 16; r++)
				if (m->list & (1u << r)) {
					uint32_t reg = r < 8 && moved[r] >= 0 ? (uint32_t)moved[r] : r;
					st.saved &= ~(1u << (r == 15 ? 14 : reg));
				}
		} else if (m->kind == TK_OP && (m->op == CM_SUB_SP || m->op == CM_ADD_SP)) {
			st.cfa = m->op == CM_SUB_SP ? st.cfa + (uint32_t)m->imm : st.cfa - (uint32_t)m->imm;
		} else if (m->kind == TK_OP && m->op == CM_ADD_HI && m->rd == 13 && m->rn == 13) {
			st.cfa = (uint32_t)((int32_t)st.cfa - lit);
		}
		if (st.cfa != was.cfa || st.saved != was.saved) {
			st.addr = end;
			if (f->ncfi && f->cfi[f->ncfi - 1].addr == end)
				f->ncfi--;
			f->cfi[f->ncfi++] = st;
		}
		if (m->pro == 1)
			body = st;
	}
	f->has_cfi = 1;
}

/* The frame of an RV32 function from its prologue and epilogues
 * (docs/rv32.md §5, docs/debug.md §6): addi sp, sp, -F (or li t0, F ; sub
 * sp, sp, t0), the stores of ra and the saved registers at sp + k, and
 * the epilogue's loads and the add back. DWARF numbers x0..x31 as they are. */
static void rv_cfi(struct dbg_func *f, const struct thumb_fn *fn, arena *a)
{
	f->cfi = arena_alloc(a, (2 * fn->nmi + 2) * sizeof *f->cfi);
	struct dbg_cfi st, body;
	memset(&st, 0, sizeof st);
	memset(&body, 0, sizeof body);
	uint32_t t0 = 0;            /* what the prologue's li put in t0 */
	int in_epi = 0;
	for (uint32_t k = 0; k < fn->nmi; k++) {
		const struct thumb_mi *m = &fn->mi[k];
		uint32_t size = m->size;
		if (!size)
			continue;
		uint32_t end = m->addr + size;
		if (in_epi && m->pro != 2) {
			st = body;
			st.addr = m->addr;
			f->cfi[f->ncfi++] = st;
			in_epi = 0;
		}
		if (!m->pro || m->kind != TK_OP)
			continue;
		in_epi = m->pro == 2;
		struct dbg_cfi was = st;
		if (m->op == RV_LUI && m->rd == 5)
			t0 = (uint32_t)m->imm << 12;
		else if (m->op == RV_ADDI && m->rd == 5)
			t0 = (m->rn == 5 ? t0 : 0) + (uint32_t)m->imm;
		else if (m->op == RV_ADDI && m->rd == 2 && m->rn == 2)
			st.cfa = (uint32_t)((int32_t)st.cfa - m->imm);
		else if ((m->op == RV_SUB || m->op == RV_ADD) && m->rd == 2 && m->rn == 2 && m->rm == 5)
			st.cfa = m->op == RV_SUB ? st.cfa + t0 : st.cfa - t0;
		else if (m->op == RV_SW && m->rn == 2 && m->rm < DBG_CFI_REGS) {
			st.saved |= 1u << m->rm;
			st.at[m->rm] = (uint8_t)((st.cfa - (uint32_t)m->imm) / 4);
		} else if (m->op == RV_LW && m->rn == 2 && m->rd < DBG_CFI_REGS)
			st.saved &= ~(1u << m->rd);
		if (st.cfa != was.cfa || st.saved != was.saved) {
			st.addr = end;
			if (f->ncfi && f->cfi[f->ncfi - 1].addr == end)
				f->ncfi--;
			f->cfi[f->ncfi++] = st;
		}
		if (m->pro == 1)
			body = st;
	}
	f->has_cfi = 1;
}

/* A runtime part's or a helper's frame: it pushes once, at its entry
 * (docs/thumb.md §8), with a 16-bit PUSH; or not at all. */
static void thumb_rt_cfi(struct dbg_func *f, const struct thumb_fn *fn,
			 const struct thumb_image *img, arena *a)
{
	if (!fn->pushed) {
		f->has_cfi = 1;
		return;
	}
	const uint8_t *at = thumb_bytes_at(img, fn->addr);   /* a copy in .ramtext reads its image */
	if (!at)
		return;
	uint32_t hw = at[0] | (uint32_t)at[1] << 8;
	if ((hw & 0xFE00) != 0xB400)
		return;
	uint32_t list = (hw & 0xFF) | (hw & 0x100 ? 0x4000 : 0);
	if (4u * (uint32_t)__builtin_popcount(list) != fn->pushed)
		return;
	f->cfi = arena_alloc(a, sizeof *f->cfi);
	struct dbg_cfi *c = &f->cfi[f->ncfi++];
	memset(c, 0, sizeof *c);
	c->addr = fn->addr + 2;
	c->cfa = fn->pushed;
	uint32_t i = 0;
	for (uint32_t r = 0; r < 16; r++)
		if (list & (1u << r)) {
			c->saved |= 1u << r;
			c->at[r] = (uint8_t)((c->cfa - 4 * i) / 4);
			i++;
		}
	f->has_cfi = 1;
}

void dbg_from_thumb(struct dbg_image *d, arena *a, const struct thumb_image *img)
{
	init_image(d, a, img->nfns + 1, img->nstatics);
	d->machine = img->rv ? EM_RISCV : EM_ARM;
	d->flags = !img->rv ? ELF_EF_ARM_EABI5 | ELF_EF_ARM_SOFT_FLOAT
		: (img->rv_compressed ? ELF_EF_RISCV_RVC : 0) | (img->rv & RV_E ? ELF_EF_RISCV_RVE : 0);
	d->v8m = img->v8m;
	d->v7em = img->v7em;
	d->fpu = img->uses_fp;
	if (img->boot2_size) {
		uint32_t n = img->base - img->boot2_at;
		uint8_t *b = arena_alloc(a, n);
		for (uint32_t k = 0; k < n; k++)
			b[k] = thumb_flash_byte(img, k);
		add_sect(d, ".boot2", img->boot2_at, img->boot2_at, n, b, 1, 0);
		struct dbg_func *f = &d->funcs[d->nfuncs++];
		f->name = "__boot2";
		f->addr = img->boot2_at;
		f->size = img->boot2_size;
		f->file = DBG_NONE;
		f->pools = arena_alloc(a, sizeof *f->pools);
		f->pools[0] = (struct dbg_range){img->boot2_at + img->boot2_code, img->boot2_at + img->boot2_size};
		f->npools = img->boot2_code < img->boot2_size;
	}
	/* the end of the flash data (docs/rv32.md §2.1: read at ro_addr) */
	uint32_t fend = img->ro_addr ? img->ro_addr + (img->size - (img->ro_at - img->base)) : img->base + img->size;
	uint32_t ro = fend;
	for (uint32_t i = 0; i < img->nstatics; i++)
		if (img->statics[i].space == IRS_FLASH && img->statics[i].addr < ro)
			ro = img->statics[i].addr;
	if (img->data_size && ro < img->data_load + img->data_size)
		ro = img->data_load + img->data_size;
	if (img->ramtext_size && ro < img->ramtext_load + img->ramtext_size)
		ro = img->ramtext_load + img->ramtext_size;
	uint32_t text_end = img->ro_addr ? img->ro_at : img->data_size ? img->data_load
		: img->ramtext_size ? img->ramtext_load : ro;
	add_sect(d, ".text", img->base, img->base, text_end - img->base, img->bytes, 1, 0);
	if (img->data_size)
		add_sect(d, ".data", img->data_start, img->data_load, img->data_size,
			 img->bytes + thumb_image_off(img, img->data_load), 0, 1);
	/* .ramtext (docs/thumb.md §15): code run from SRAM, its image in flash
	 * after .data's, so its program header's LMA is not its VMA */
	if (img->ramtext_size)
		add_sect(d, ".ramtext", thumb_ramtext_exec(img), img->ramtext_load, img->ramtext_size,
			 img->bytes + thumb_image_off(img, img->ramtext_load), 1, 0);
	if (fend > ro)
		add_sect(d, ".rodata", ro, ro, fend - ro, img->bytes + thumb_image_off(img, ro), 0, 0);
	if (img->bss_size)
		add_sect(d, ".bss", img->bss_start, img->bss_start, img->bss_size, NULL, 0, 1);
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct thumb_fn *fn = &img->fns[i];
		if (!fn->size)
			continue;
		struct dbg_func *f = &d->funcs[d->nfuncs++];
		f->name = fn->kind == THF_VECTORS ? "__vectors" : fn->name;
		f->addr = fn->addr;
		f->size = fn->size;
		f->data = fn->kind == THF_VECTORS;
		f->pools = arena_alloc(a, (fn->npools + 1) * sizeof *f->pools);
		for (uint32_t k = 0; k < fn->npools; k++)
			f->pools[f->npools++] = (struct dbg_range){fn->pools[k].start, fn->pools[k].end};
		if (fn->kind == THF_INIT)
			d->entry = fn->addr | (img->rv ? 0 : 1);
		int code = fn->kind == THF_FUNC || fn->kind == THF_ISR;
		set_decl(f, code ? fn->ir : NULL);
		if (fn->kind == THF_INIT || fn->kind == THF_CORE) {
			f->has_cfi = f->ra_undef = 1;   /* the outermost frame (a core's too) */
		} else if (img->rv) {
			/* RV32 (docs/rv32.md §5): every part's frame from its instructions */
			if (fn->kind == THF_RUNTIME || fn->kind == THF_HELPER || code)
				rv_cfi(f, fn, a);
			if (code)
				f->ra_undef = (fn->ir->flags & (IRF_MAIN | IRF_START)) && !fn->saves_lr;
		} else if (fn->kind == THF_RUNTIME || fn->kind == THF_HELPER) {
			thumb_rt_cfi(f, fn, img, a);
		} else if (code) {
			thumb_cfi(f, fn, a);
			f->ra_undef = (fn->ir->flags & (IRF_MAIN | IRF_START)) && !fn->saves_lr;
		}
		if (f->file == DBG_NONE)
			continue;
		f->rows = arena_alloc(a, (2 * fn->nmi + 1) * sizeof *f->rows);
		uint32_t body = fn->addr + fn->size, at = fn->addr, p = 0;
		for (uint32_t k = 0; k <= fn->nmi; k++) {
			const struct thumb_mi *m = k < fn->nmi ? &fn->mi[k] : NULL;
			if (m && (!m->size || m->kind == TK_WORD))
				continue;
			/* code layout put between instructions: the branch over an
			 * island (docs/thumb.md §2) is the row before's */
			uint32_t next = m ? m->addr : fn->addr + fn->size;
			while (p < fn->npools && fn->pools[p].end <= at)
				p++;
			if (at < next && f->nrows && !(p < fn->npools && fn->pools[p].start <= at)) {
				uint32_t gap = (p < fn->npools && fn->pools[p].start < next ? fn->pools[p].start : next) - at;
				set_row(&f->rows[f->nrows++], at, gap, 0, 0);
			}
			if (!m)
				break;
			set_row(&f->rows[f->nrows++], m->addr, m->size, m->file, m->pos);
			at = m->addr + m->size;
			if (!m->pro && m->addr < body)
				body = m->addr;
		}
		mark_prologue_end(f, body);
	}
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct thumb_static *st = &img->statics[i];
		struct dbg_static *s = &d->statics[d->nstatics++];
		s->name = st->name;
		s->addr = st->addr;
		s->size = st->size;
		s->sect = sect_of(d, s->addr);
	}
}

/* ---- the writer (docs/debug.md §2, §3) ----------------------------------------------- */

/* A section of the file: an allocated one, or one of the others. */
struct osect {
	const char *name;
	uint32_t type, flags, addr, off, size, link, info, align, entsize;
	const uint8_t *bytes;
};

#define ELF_MAX_OSECT (DBG_MAX_SECTS + DWARF_NSECT + 5)

static void put_shdr(struct dbuf *b, const struct osect *s, uint32_t name)
{
	dbuf_u32(b, name);
	dbuf_u32(b, s->type);
	dbuf_u32(b, s->flags);
	dbuf_u32(b, s->addr);
	dbuf_u32(b, s->off);
	dbuf_u32(b, s->size);
	dbuf_u32(b, s->link);
	dbuf_u32(b, s->info);
	dbuf_u32(b, s->align);
	dbuf_u32(b, s->entsize);
}

static void put_sym(struct dbuf *b, uint32_t name, uint32_t value, uint32_t size, int global,
		    int type, uint32_t shndx)
{
	dbuf_u32(b, name);
	dbuf_u32(b, value);
	dbuf_u32(b, size);
	dbuf_byte(b, (uint32_t)(global ? 0x10 : 0) | (uint32_t)type);
	dbuf_byte(b, 0);
	dbuf_u16(b, shndx);
}

/* The minimal .ARM.attributes that makes objdump and gdb pick the right
 * instruction set (docs/debug.md §2). */
static void arm_attributes(struct dbuf *b, const struct dbg_image *d)
{
	elf_arm_attributes(b, d->a, !d->v8m ? ELF_ARCH_V6M : d->v7em ? ELF_ARCH_V7EM : ELF_ARCH_V8M, d->fpu);
}

void elf_arm_attributes(struct dbuf *b, arena *a, int arch, int fpu)
{
	struct dbuf t = {a, NULL, 0, 0};
	int v8m = arch != ELF_ARCH_V6M;   /* Thumb-2 */
	dbuf_byte(&t, 5);       /* Tag_CPU_name */
	dbuf_str(&t, arch == ELF_ARCH_V8M ? "8-M.MAIN" : arch == ELF_ARCH_V7EM ? "7E-M" : "6S-M");
	dbuf_byte(&t, 6);       /* Tag_CPU_arch: v8-M.mainline, v7E-M, v6S-M */
	dbuf_byte(&t, arch == ELF_ARCH_V8M ? 17 : arch == ELF_ARCH_V7EM ? 13 : 12);
	dbuf_byte(&t, 7);       /* Tag_CPU_arch_profile: microcontroller */
	dbuf_byte(&t, 'M');
	dbuf_byte(&t, 8);       /* Tag_ARM_ISA_use: no */
	dbuf_byte(&t, 0);
	dbuf_byte(&t, 9);       /* Tag_THUMB_ISA_use: Thumb-1, or as the architecture has it */
	dbuf_byte(&t, arch == ELF_ARCH_V8M ? 3 : v8m ? 2 : 1);
	if (fpu) {
		dbuf_byte(&t, 10);  /* Tag_FP_arch: FPv5-SP-D16, FPv4-SP-D16 (VFPv4-D16) */
		dbuf_byte(&t, arch == ELF_ARCH_V8M ? 8 : 6);
		dbuf_byte(&t, 27);  /* Tag_ABI_HardFP_use: single precision */
		dbuf_byte(&t, 1);
	}
	dbuf_byte(b, 'A');
	dbuf_u32(b, 4 + 6 + 5 + t.n);
	dbuf_str(b, "aeabi");
	dbuf_byte(b, 1);        /* Tag_File */
	dbuf_u32(b, 5 + t.n);
	for (uint32_t i = 0; i < t.n; i++)
		dbuf_byte(b, t.b[i]);
}

int elf_write(const struct dbg_image *d, FILE *out)
{
	arena *a = d->a;
	struct osect s[ELF_MAX_OSECT];
	uint32_t ns = 1;
	memset(s, 0, sizeof s);
	struct dbuf f = {a, NULL, 0, 0};
	uint32_t nph = d->nsects;
	uint32_t hdr = 52 + 32 * nph;
	for (uint32_t i = 0; i < hdr; i++)
		dbuf_byte(&f, 0);
	/* the allocated sections, each at an offset congruent to its address mod 4 */
	for (uint32_t i = 0; i < d->nsects; i++) {
		const struct dbg_sect *x = &d->sects[i];
		struct osect *o = &s[ns++];
		o->name = x->name;
		o->type = x->nobits ? ELF_SHT_NOBITS : ELF_SHT_PROGBITS;
		o->flags = ELF_SHF_ALLOC | (x->exec ? ELF_SHF_EXEC : 0) | (x->write ? ELF_SHF_WRITE : 0);
		o->addr = x->vma;
		o->size = x->size;
		o->align = (x->vma & 3) ? ((x->vma & 1) ? 1 : 2) : 4;
		while ((f.n & 3) != (x->vma & 3))
			dbuf_byte(&f, 0);
		o->off = f.n;
		if (!x->nobits)
			for (uint32_t k = 0; k < x->size; k++)
				dbuf_byte(&f, x->bytes[k]);
	}
	/* the attributes and the debug sections */
	struct dbuf attr = {a, NULL, 0, 0};
	if (d->machine == EM_ARM) {
		arm_attributes(&attr, d);
		s[ns++] = (struct osect){".ARM.attributes", ELF_SHT_ARM_ATTRIBUTES, 0, 0, 0, attr.n, 0, 0, 1, 0,
					 attr.b};
	}
	struct dwarf_out dw[DWARF_NSECT];
	uint32_t ndw = dwarf_encode(d, dw);
	for (uint32_t i = 0; i < ndw; i++)
		s[ns++] = (struct osect){dw[i].name, ELF_SHT_PROGBITS, 0, 0, 0, dw[i].size, 0, 0, 1, 0,
					 dw[i].bytes};
	/* the symbols: locals (the mapping symbols) first */
	struct dbuf sym = {a, NULL, 0, 0}, str = {a, NULL, 0, 0};
	dbuf_byte(&str, 0);
	for (uint32_t i = 0; i < 16; i++)
		dbuf_byte(&sym, 0);
	uint32_t nsym = 1;
	uint32_t map_t = 0, map_d = 0;
	if (d->machine == EM_ARM) {
		map_t = str.n;
		dbuf_str(&str, "$t");
		map_d = str.n;
		dbuf_str(&str, "$d");
		for (uint32_t i = 0; i < d->nfuncs; i++) {
			const struct dbg_func *fn = &d->funcs[i];
			uint32_t sh = shndx_of(d, fn->addr);
			put_sym(&sym, fn->data ? map_d : map_t, fn->addr, 0, 0, ELF_STT_NOTYPE, sh);
			nsym++;
			for (uint32_t k = 0; k < fn->npools; k++) {
				put_sym(&sym, map_d, fn->pools[k].lo, 0, 0, ELF_STT_NOTYPE, sh);
				nsym++;
				if (fn->pools[k].hi < fn->addr + fn->size) {
					put_sym(&sym, map_t, fn->pools[k].hi, 0, 0, ELF_STT_NOTYPE, sh);
					nsym++;
				}
			}
		}
	}
	uint32_t first_global = nsym;
	for (uint32_t i = 0; i < d->nfuncs; i++) {
		const struct dbg_func *fn = &d->funcs[i];
		uint32_t name = str.n;
		dbuf_str(&str, fn->name);
		int thumb = d->machine == EM_ARM && !fn->data;
		put_sym(&sym, name, fn->addr | (thumb ? 1u : 0u), fn->size, 1,
			fn->data ? ELF_STT_OBJECT : ELF_STT_FUNC, shndx_of(d, fn->addr));
		nsym++;
	}
	for (uint32_t i = 0; i < d->nstatics; i++) {
		const struct dbg_static *st = &d->statics[i];
		uint32_t name = str.n;
		dbuf_str(&str, st->name);
		put_sym(&sym, name, st->addr, st->size, 1, ELF_STT_OBJECT,
			st->sect == 0xFF ? 0xFFF1 : 1u + st->sect);
		nsym++;
	}
	uint32_t symtab = ns;
	s[ns++] = (struct osect){".symtab", ELF_SHT_SYMTAB, 0, 0, 0, sym.n, symtab + 1, first_global, 4, 16,
				 sym.b};
	s[ns++] = (struct osect){".strtab", ELF_SHT_STRTAB, 0, 0, 0, str.n, 0, 0, 1, 0, str.b};
	struct dbuf shstr = {a, NULL, 0, 0};
	dbuf_byte(&shstr, 0);
	uint32_t shname[ELF_MAX_OSECT];
	shname[0] = 0;
	uint32_t shstrndx = ns;
	s[ns++] = (struct osect){".shstrtab", ELF_SHT_STRTAB, 0, 0, 0, 0, 0, 0, 1, 0, NULL};
	assert(ns <= ELF_MAX_OSECT);
	for (uint32_t i = 1; i < ns; i++) {
		shname[i] = shstr.n;
		dbuf_str(&shstr, s[i].name);
	}
	s[shstrndx].size = shstr.n;
	s[shstrndx].bytes = shstr.b;
	for (uint32_t i = 1 + d->nsects; i < ns; i++) {
		while (f.n % s[i].align)
			dbuf_byte(&f, 0);
		s[i].off = f.n;
		for (uint32_t k = 0; k < s[i].size; k++)
			dbuf_byte(&f, s[i].bytes[k]);
	}
	while (f.n & 3)
		dbuf_byte(&f, 0);
	uint32_t shoff = f.n;
	for (uint32_t i = 0; i < ns; i++)
		put_shdr(&f, &s[i], shname[i]);

	/* the ELF header and the program headers, at the start */
	struct dbuf h = {a, NULL, 0, 0};
	static const uint8_t ident[16] = {0x7F, 'E', 'L', 'F', 1, 1, 1, 0};
	for (int i = 0; i < 16; i++)
		dbuf_byte(&h, ident[i]);
	dbuf_u16(&h, 2);        /* ET_EXEC */
	dbuf_u16(&h, d->machine);
	dbuf_u32(&h, 1);
	dbuf_u32(&h, d->entry);
	dbuf_u32(&h, 52);       /* e_phoff */
	dbuf_u32(&h, shoff);
	dbuf_u32(&h, d->flags);
	dbuf_u16(&h, 52);
	dbuf_u16(&h, 32);
	dbuf_u16(&h, nph);
	dbuf_u16(&h, 40);
	dbuf_u16(&h, ns);
	dbuf_u16(&h, shstrndx);
	for (uint32_t i = 0; i < d->nsects; i++) {
		const struct dbg_sect *x = &d->sects[i];
		dbuf_u32(&h, 1);    /* PT_LOAD */
		dbuf_u32(&h, s[1 + i].off);
		dbuf_u32(&h, x->vma);
		dbuf_u32(&h, x->lma);
		dbuf_u32(&h, x->nobits ? 0 : x->size);
		dbuf_u32(&h, x->size);
		dbuf_u32(&h, 4u | (x->write ? 2u : 0u) | (x->exec ? 1u : 0u));
		dbuf_u32(&h, s[1 + i].align);
	}
	assert(h.n == hdr);
	memcpy(f.b, h.b, hdr);
	return fwrite(f.b, 1, f.n, out) == f.n ? 0 : -1;
}

/* ---- PROG.elf beside the image ------------------------------------------------------- */

static int elf_path(char *buf, size_t n, const char *path)
{
	size_t pl = strlen(path);
	if (pl < 4 || (strcmp(path + pl - 4, ".hex") && strcmp(path + pl - 4, ".bin") &&
		       strcmp(path + pl - 4, ".uf2")))
		return 0;
	snprintf(buf, n, "%.*s.elf", (int)(pl - 4), path);
	return 1;
}

static int write_file(const struct dbg_image *d, const char *path)
{
	FILE *f = fopen(path, "wb");
	if (!f || elf_write(d, f) != 0 || fclose(f) != 0) {
		error_plain("cannot write '%s'", path);
		return -1;
	}
	return 0;
}

int elf_beside_avr(const struct avr_image *img, const char *path)
{
	char ep[4300];
	if (!elf_path(ep, sizeof ep, path))
		return 0;
	arena a = {0};
	struct dbg_image d;
	dbg_from_avr(&d, &a, img);
	int rc = write_file(&d, ep);
	arena_free(&a);
	return rc;
}

int elf_beside_thumb(const struct thumb_image *img, const char *path)
{
	char ep[4300];
	if (!elf_path(ep, sizeof ep, path))
		return 0;
	arena a = {0};
	struct dbg_image d;
	dbg_from_thumb(&d, &a, img);
	int rc = write_file(&d, ep);
	arena_free(&a);
	return rc;
}
