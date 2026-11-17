/* A library image of the RV32 backend as a relocatable object
 * (docs/rv32.md §15, docs/export.md §7): .text from the image's code,
 * .rodata from its flash statics, .data and .bss from its RAM statics, a
 * symbol per part and static, the exports and the trap hook global, an
 * undefined global per extern "C" function the library calls, and for
 * each auipc + addi pair that makes an address the C project's linker
 * fills in an R_RISCV_PCREL_HI20 on the auipc and an R_RISCV_PCREL_LO12_I
 * on the addi, against a local label at the auipc (the psABI's medany
 * pair, as clang and gcc emit it). The addends are in the entries (RELA);
 * the fields they fill are written 0. Never R_RISCV_RELAX: nothing may be
 * relaxed, the code's size and timing are the analysis's. */

#include "rv32.h"
#include "diag.h"
#include "elf.h"
#include "sim_rv32.h"
#include "thumb_impl.h"

#include <stdio.h>
#include <string.h>

enum { SEC_TEXT, SEC_RODATA, SEC_DATA, SEC_BSS };

struct objb {
	struct obj_file *o;
	int sec[4];               /* section index, or -1 when absent */
	uint32_t base[4];         /* the image address each section starts at */
	uint32_t cap;
};

static uint32_t add_sym(struct objb *B, const char *name, uint32_t value, uint32_t size, int bind,
			int type, uint32_t sect)
{
	struct obj_file *o = B->o;
	if (o->nsyms == B->cap) {
		uint32_t cap = B->cap ? 2 * B->cap : 64;
		struct obj_sym *s = arena_alloc(o->a, cap * sizeof *s);
		if (o->nsyms)
			memcpy(s, o->syms, o->nsyms * sizeof *s);
		o->syms = s;
		B->cap = cap;
	}
	o->syms[o->nsyms] = (struct obj_sym){name, value, size, (uint8_t)bind, (uint8_t)type, sect};
	return o->nsyms++;
}

static void add_sect(struct objb *B, int which, const char *name, uint32_t type, uint32_t flags,
		     uint32_t base, uint32_t size, const uint8_t *bytes)
{
	struct obj_file *o = B->o;
	B->sec[which] = (int)o->nsects;
	B->base[which] = base;
	o->sects[o->nsects++] = (struct obj_sect){name, type, flags, 4, size, bytes};
}

static uint32_t get32(const uint8_t *b)
{
	return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static void put32(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)v;
	b[1] = (uint8_t)(v >> 8);
	b[2] = (uint8_t)(v >> 16);
	b[3] = (uint8_t)(v >> 24);
}

static int is_export(const struct thumb_image *img, uint32_t part)
{
	for (uint32_t k = 0; k < img->nexports; k++)
		if (img->exports[k] == part)
			return 1;
	return 0;
}

static void add_rel(struct obj_file *o, uint32_t sect, uint32_t off, uint32_t sym, uint32_t type,
		    int32_t addend)
{
	o->rels[o->nrels++] = (struct obj_rel){sect, off, sym, type, addend};
}

int rv32_object(const struct thumb_image *img, arena *a, const char *file, struct obj_file *o)
{
	memset(o, 0, sizeof *o);
	o->a = a;
	o->machine = EM_RISCV;
	/* the soft-float ABI (0); compressed forms when chosen, RVE on an E core */
	o->flags = (img->rv_compressed ? ELF_EF_RISCV_RVC : 0) | ((img->rv & RV_E) ? ELF_EF_RISCV_RVE : 0);
	o->rela = 1;
	o->file = file;
	struct objb B = {o, {-1, -1, -1, -1}, {0, 0, 0, 0}, 0};

	/* the sections: .text a copy of the code, whose relocated fields are
	 * cleared below */
	uint32_t tsize = img->code_end - img->base;
	uint8_t *text = arena_alloc(a, tsize + 1);
	memcpy(text, img->bytes, tsize);
	add_sect(&B, SEC_TEXT, ".text", ELF_SHT_PROGBITS, ELF_SHF_ALLOC | ELF_SHF_EXEC, img->base, tsize,
		 text);
	if (img->ro_end > img->ro_start)
		add_sect(&B, SEC_RODATA, ".rodata", ELF_SHT_PROGBITS, ELF_SHF_ALLOC, img->ro_start,
			 img->ro_end - img->ro_start, img->bytes + (img->ro_start - img->base));
	if (img->data_size) {
		uint8_t *data = arena_alloc(a, img->data_size);
		memset(data, 0, img->data_size);
		for (uint32_t i = 0; i < img->nstatics; i++) {
			const struct thumb_static *s = &img->statics[i];
			if (s->space == IRS_RAM && s->init)
				memcpy(data + (s->addr - img->data_start), s->init, s->size);
		}
		add_sect(&B, SEC_DATA, ".data", ELF_SHT_PROGBITS, ELF_SHF_ALLOC | ELF_SHF_WRITE,
			 img->data_start, img->data_size, data);
	}
	if (img->bss_size)
		add_sect(&B, SEC_BSS, ".bss", ELF_SHT_NOBITS, ELF_SHF_ALLOC | ELF_SHF_WRITE, img->bss_start,
			 img->bss_size, NULL);
	uint32_t text_sect = 1 + (uint32_t)B.sec[SEC_TEXT];

	/* the local symbols: the mapping symbol (all of .text is code),
	 * parts, statics */
	add_sym(&B, "$x", 0, 0, ELF_STB_LOCAL, ELF_STT_NOTYPE, text_sect);
	for (uint32_t i = 0; i < img->nfns; i++) {
		const struct thumb_fn *fn = &img->fns[i];
		if (!fn->size || is_export(img, i) || (img->trap_hook && i == img->trap_hook))
			continue;
		const char *name = fn->name;
		if (fn->kind == THF_CCALL) {   /* not the C function's own name, which is a global */
			size_t n = strlen(fn->name) + 9;
			char *c = arena_alloc(a, n);
			snprintf(c, n, "__ccall_%s", fn->name);
			name = c;
		}
		add_sym(&B, name, fn->addr - img->base, fn->size, ELF_STB_LOCAL, ELF_STT_FUNC, text_sect);
	}
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct thumb_static *s = &img->statics[i];
		int w = s->space == IRS_FLASH ? SEC_RODATA : s->init ? SEC_DATA : SEC_BSS;
		if (B.sec[w] < 0 || !s->size)
			continue;
		add_sym(&B, s->name, s->addr - B.base[w], s->size, ELF_STB_LOCAL, ELF_STT_OBJECT,
			1 + (uint32_t)B.sec[w]);
	}

	/* the globals: the exports, the trap hook, the C functions wanted */
	for (uint32_t k = 0; k < img->nexports; k++) {
		const struct thumb_fn *fn = &img->fns[img->exports[k]];
		add_sym(&B, fn->ir->decl ? fn->ir->decl->name : fn->name, fn->addr - img->base, fn->size,
			ELF_STB_GLOBAL, ELF_STT_FUNC, text_sect);
	}
	uint32_t hook = UINT32_MAX;
	if (img->trap_hook) {
		const struct thumb_fn *fn = &img->fns[img->trap_hook];
		hook = add_sym(&B, "mote_trap", fn->addr - img->base, fn->size, ELF_STB_WEAK, ELF_STT_FUNC,
			       text_sect);
	}
	uint32_t first_c = o->nsyms;

	/* the relocations: two per pair, one per word */
	o->rels = arena_alloc(a, (2 * img->nrelocs + 1) * sizeof *o->rels);
	uint32_t nlabels = 0;
	for (uint32_t i = 0; i < img->nrelocs; i++) {
		const struct thumb_reloc *r = &img->relocs[i];
		const struct thumb_sym *y = &img->syms[r->sym];
		uint32_t sym, addend;
		if (r->at < img->base || r->at + 4 > img->code_end) {
			error_plain("rv32: a relocated address at 0x%x lies outside the library's code", r->at);
			return -1;
		}
		switch (y->kind) {
		case TS_FN:   /* a word that holds a function's address */
			sym = OBJ_SECT_SYM | (uint32_t)B.sec[SEC_TEXT];
			addend = img->fns[y->idx].addr - img->base + r->value;
			break;
		case TS_STATIC: {
			const struct thumb_static *s = &img->statics[y->idx];
			int w = s->space == IRS_FLASH ? SEC_RODATA : s->init ? SEC_DATA : SEC_BSS;
			if (B.sec[w] < 0)   /* a static of no bytes: any address of its section's */
				w = B.sec[SEC_DATA] >= 0 ? SEC_DATA : SEC_TEXT;
			sym = OBJ_SECT_SYM | (uint32_t)B.sec[w];
			addend = s->addr - B.base[w] + r->value;
			break;
		}
		case TS_CSYM: {   /* an extern "C" function: undefined, the project's */
			const struct ir_func *f = NULL;
			for (uint32_t k = 0; k < img->nfns && !f; k++)
				if (img->fns[k].cfn && img->fns[k].cfn->mark == y->idx)
					f = img->fns[k].cfn;
			const char *name = f && f->decl ? f->decl->name : NULL;
			if (!name) {
				error_plain("rv32: a library's call stub names no extern \"C\" function");
				return -1;
			}
			sym = UINT32_MAX;
			for (uint32_t k = first_c; k < o->nsyms; k++)
				if (!strcmp(o->syms[k].name, name))
					sym = k;
			if (sym == UINT32_MAX)
				sym = add_sym(&B, name, 0, 0, ELF_STB_GLOBAL, ELF_STT_NOTYPE, 0);
			addend = r->value;
			break;
		}
		case TS_HOOK:
			sym = hook;
			addend = r->value;
			break;
		default:
			error_plain("rv32: a library's address names a symbol of kind %u, which no relocation "
				    "gives", y->kind);
			return -1;
		}
		uint8_t *at = text + (r->at - img->base);
		uint32_t sect = (uint32_t)B.sec[SEC_TEXT], off = r->at - img->base;
		struct rv_insn hi, lo;
		rv_decode(get32(at), &hi);
		if (hi.op != RV_AUIPC || hi.size != 4) {   /* a word: R_RISCV_32 */
			put32(at, 0);
			add_rel(o, sect, off, sym, R_RISCV_32, (int32_t)addend);
			continue;
		}
		rv_decode(r->at + 8 <= img->code_end ? get32(at + 4) : 0, &lo);
		if (lo.op != RV_ADDI || lo.size != 4 || lo.rs1 != hi.rd) {
			error_plain("rv32: the auipc at 0x%x of a library's address is not followed by its addi",
				    r->at);
			return -1;
		}
		char *label = arena_alloc(a, 24);
		snprintf(label, 24, ".Lpcrel_hi%u", nlabels++);
		uint32_t l = add_sym(&B, label, off, 0, ELF_STB_LOCAL, ELF_STT_NOTYPE, text_sect);
		put32(at, get32(at) & 0xFFFu);            /* auipc rd, 0 */
		put32(at + 4, get32(at + 4) & 0xFFFFFu);  /* addi rd, rd, 0 */
		add_rel(o, sect, off, sym, R_RISCV_PCREL_HI20, (int32_t)addend);
		add_rel(o, sect, off + 4, l, R_RISCV_PCREL_LO12_I, 0);
	}
	return 0;
}
