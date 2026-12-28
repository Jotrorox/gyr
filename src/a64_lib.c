/* The AArch64 backend's library mode (docs/export.md §10, Phase 4 task
 * 78): the image laid out from address 0 and written as a relocatable
 * object for the host's own C toolchain, a Mach-O MH_OBJECT on Darwin
 * and an ELF64 ET_REL on Linux.
 *
 * Every reference inside .text is PC-relative: a b/bl between two
 * functions of the object is resolved here, since they lie in one
 * section. What the C program's linker places is the address of a
 * section (an adrp + add pair to a static, the runtime's rodata or bss,
 * or a function's address) and the GOT slot of an imported function
 * (the trap's write and _exit on Darwin, an extern "C" function): each
 * gets a relocation pair, against the section's local symbol with the
 * offset as addend, or against the undefined global. A Mach-O also
 * carries the pointers in .data as ARM64_RELOC_UNSIGNED relocations. */

#include "a64_impl.h"

#include "diag.h"
#include "elf.h"
#include "macho.h"

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define B26_RANGE  (INT64_C(1) << 27)
#define ADDEND_MAX (INT64_C(1) << 23)     /* ARM64_RELOC_ADDEND: a signed 24-bit field */

enum { SEC_TEXT, SEC_RODATA, SEC_DATA, SEC_BSS, SEC__COUNT };

enum rk {
	RK_PAGE21,      /* adrp of a section offset */
	RK_PAGEOFF12,   /* the add after it */
	RK_GOT_PAGE21,  /* adrp of an import's GOT slot */
	RK_GOT_LO12,    /* the ldr after it */
};

struct rel {
	uint32_t off;      /* in .text */
	uint8_t kind;      /* enum rk */
	uint8_t sect;      /* SEC_*, when imp is UINT32_MAX */
	uint32_t imp;      /* import index, or UINT32_MAX */
	int64_t addend;
};

static int lib_error(struct a64_ctx *C, const char *fmt, ...) DIAG_PRINTF(2, 3);

static int lib_error(struct a64_ctx *C, const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	error_plain("build --lib: %s", buf);
	C->errors++;
	return -1;
}

static uint8_t static_section(uint8_t kind)
{
	return kind == HOST_SECT_RODATA ? SEC_RODATA : kind == HOST_SECT_DATA ? SEC_DATA : SEC_BSS;
}

/* The section and offset of symbol sym. */
static int sym_place(struct a64_ctx *C, uint32_t sym, uint8_t *sect, uint64_t *off)
{
	const struct a64_sym *s = &C->syms[sym];
	switch (s->kind) {
	case A64SYM_FUNC:
		*sect = SEC_TEXT;
		*off = C->fns[s->idx].text_off;
		return 0;
	case A64SYM_STATIC: {
		const struct a64_static *st = &C->statics[s->idx];
		*sect = static_section(st->sect);
		*off = st->off;
		return 0;
	}
	case A64SYM_RODATA:
		*sect = SEC_RODATA;
		*off = C->extra_ro_base + s->idx;
		return 0;
	case A64SYM_BSS:
		*sect = SEC_BSS;
		*off = C->extra_bss_base + s->idx;
		return 0;
	case A64SYM_MARK:
		if (s->idx == A64M_TEXT) {
			*sect = SEC_TEXT;
			*off = 0;
			return 0;
		}
		return lib_error(C, "the runtime asked for the bounds of the statics, which a library's "
				 "C program places (docs/toolchain.md)");
	default:
		return -1;
	}
}

static struct rel *add_rel(struct a64_ctx *C, struct rel **rels, uint32_t *n, uint32_t *cap)
{
	if (*n == *cap) {
		uint32_t nc = *cap ? *cap * 2u : 64u;
		if (nc > OBJ_MAX_RELS) {
			lib_error(C, "the object has more than OBJ_MAX_RELS = %u relocations", OBJ_MAX_RELS);
			return NULL;
		}
		struct rel *r = arena_alloc(C->a, nc * sizeof *r);
		if (*n)
			memcpy(r, *rels, *n * sizeof *r);
		*rels = r;
		*cap = nc;
	}
	return &(*rels)[(*n)++];
}

/* Resolves what lies in .text and records the rest. */
static int relocate(struct a64_ctx *C, struct rel **rels, uint32_t *nrels)
{
	uint32_t cap = 0;
	*nrels = 0;
	*rels = NULL;
	for (uint32_t f = 0; f < C->nfns; f++) {
		struct a64_fn *fn = &C->fns[f];
		for (uint32_t i = 0; i < fn->nfixups; i++) {
			const struct a64_fixup *fx = &fn->fixups[i];
			if (fx->kind < A64FX_B26_SYM)
				continue;
			uint32_t at = fn->text_off + fx->word * 4u;
			const struct a64_sym *s = &C->syms[fx->target];
			int rd = (int)(fx->aux & 31u);
			if (fx->kind == A64FX_B26_SYM || fx->kind == A64FX_BL26_SYM) {
				if (s->kind != A64SYM_FUNC)
					return lib_error(C, "%s branches to a symbol outside .text", fn->name);
				int64_t off = (int64_t)C->fns[s->idx].text_off + fx->addend - (int64_t)at;
				if (off < -B26_RANGE || off >= B26_RANGE)
					return lib_error(C, "a call in %s is out of the range of b/bl "
							 "(±128 MiB)", fn->name);
				fn->words[fx->word] = fx->kind == A64FX_BL26_SYM ? a64_bl((int32_t)off)
										 : a64_b((int32_t)off);
				continue;
			}
			if (fx->word + 1u >= fn->nwords)
				return lib_error(C, "a truncated adrp pair in %s", fn->name);
			struct rel *hi = add_rel(C, rels, nrels, &cap);
			struct rel *lo = hi ? add_rel(C, rels, nrels, &cap) : NULL;
			if (!lo)
				return -1;
			hi = lo - 1;
			if (fx->kind == A64FX_ADRP_LDR_GOT) {
				if (s->kind != A64SYM_GOT)
					return lib_error(C, "%s loads a GOT slot of no import", fn->name);
				*hi = (struct rel){at, RK_GOT_PAGE21, 0, s->idx, 0};
				*lo = (struct rel){at + 4u, RK_GOT_LO12, 0, s->idx, 0};
				fn->words[fx->word] = a64_adrp(rd, 0);
				fn->words[fx->word + 1u] = a64_ldr_uimm(1, rd, rd, 0);
				continue;
			}
			uint8_t sect = SEC__COUNT;
			uint64_t off = 0;
			if (sym_place(C, fx->target, &sect, &off) != 0)
				return C->errors ? -1 : lib_error(C, "%s refers to a symbol that has no "
								 "place", fn->name);
			assert(sect < SEC__COUNT);
			int64_t addend = (int64_t)off + fx->addend;
			if (C->is_darwin && addend < -ADDEND_MAX)
				return lib_error(C, "an address in %s lies %lld bytes into its section, past "
						 "ARM64_RELOC_ADDEND's 24 bits", fn->name, (long long)addend);
			*hi = (struct rel){at, RK_PAGE21, sect, UINT32_MAX, addend};
			*lo = (struct rel){at + 4u, RK_PAGEOFF12, sect, UINT32_MAX, addend};
			fn->words[fx->word] = a64_adrp(rd, 0);
			fn->words[fx->word + 1u] = a64_add_imm(1, rd, rd, 0, 0);
		}
	}
	return 0;
}

/* ---- bytes ---------------------------------------------------------------------- */

static void u64le(struct dbuf *b, uint64_t v)
{
	dbuf_u32(b, (uint32_t)v);
	dbuf_u32(b, (uint32_t)(v >> 32));
}

static void pad_to(struct dbuf *b, uint32_t align)
{
	while (b->n % align)
		dbuf_byte(b, 0);
}

static void name16(struct dbuf *b, const char *s)
{
	size_t n = strlen(s);
	for (size_t i = 0; i < 16; i++)
		dbuf_byte(b, i < n ? (uint8_t)s[i] : 0);
}

/* The four sections' bytes and sizes (bss: NULL). */
struct sects {
	const uint8_t *bytes[SEC__COUNT];
	uint64_t size[SEC__COUNT];
};

static int cmp_name(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* ---- Mach-O MH_OBJECT --------------------------------------------------------------- */

#define ARM64_RELOC_UNSIGNED            0u
#define ARM64_RELOC_PAGE21              3u
#define ARM64_RELOC_PAGEOFF12           4u
#define ARM64_RELOC_GOT_LOAD_PAGE21     5u
#define ARM64_RELOC_GOT_LOAD_PAGEOFF12  6u
#define ARM64_RELOC_ADDEND              10u
#define MH_OBJECT                       1u
#define N_EXT                           0x01u
#define N_SECT                          0x0eu

static void macho_rel(struct dbuf *b, uint32_t addr, uint32_t symnum, int pcrel, int ext, uint32_t type)
{
	dbuf_u32(b, addr);
	uint32_t len = type == ARM64_RELOC_UNSIGNED ? 3u : 2u;  /* pointer or instruction */
	dbuf_u32(b, (symnum & 0xFFFFFFu) | (uint32_t)pcrel << 24 | len << 25 | (uint32_t)ext << 27 |
		    type << 28);
}

struct msym {
	const char *name;
	uint8_t type, sect;
	uint64_t value;
};

static void nlist(struct dbuf *b, uint32_t strx, const struct msym *s)
{
	dbuf_u32(b, strx);
	dbuf_byte(b, s->type);
	dbuf_byte(b, s->sect);
	dbuf_u16(b, 0);
	u64le(b, s->value);
}

/* ARM64_RELOC_ADDEND is signed and only 24 bits wide. In a large
 * section use a local symbol every 8 MiB and encode the remainder. */
static int64_t macho_addend(const struct rel *r)
{
	return r->addend < 0 ? r->addend : r->addend % ADDEND_MAX;
}

static int write_macho(struct a64_ctx *C, const struct sects *S, const struct rel *rels, uint32_t nrels)
{
	static const char *const secname[SEC__COUNT] = {"__text", "__const", "__data", "__bss"};
	static const char *const segname[SEC__COUNT] = {"__TEXT", "__TEXT", "__DATA", "__DATA"};
	static const uint32_t secflags[SEC__COUNT] = {0x80000400u, 0, 0, 1u /* S_ZEROFILL */};
	arena *a = C->a;
	uint64_t *refs;
	uint8_t *sections;
	uint32_t nrefs;
	if (a64_patch_refs(C, &refs, &nrefs, &sections, NULL) != 0)
		return -1;
	C->img->nrelocs += nrefs;

	/* symbols: a local at each section's start (ltmpN, as clang names
	 * them), each function that is not exported; then the exports and
	 * the imports, each group sorted by name */
	uint32_t nloc = 0, next = 0, nund = 0;
	uint32_t first[SEC__COUNT], anchors = 0;
	for (int k = 0; k < SEC__COUNT; k++) {
		first[k] = anchors;
		anchors += 1u + (uint32_t)(S->size[k] / ADDEND_MAX);
	}
	struct msym *loc = arena_alloc(a, (anchors + C->nfns) * sizeof *loc);
	const char **ext = arena_alloc(a, (C->nfns + 1u) * sizeof *ext);
	const char **und = arena_alloc(a, (C->nimports + 1u) * sizeof *und);
	uint64_t addr[SEC__COUNT];
	addr[SEC_TEXT] = C->img->text_vaddr;
	addr[SEC_RODATA] = C->img->rodata_vaddr;
	addr[SEC_DATA] = C->img->data_vaddr;
	addr[SEC_BSS] = C->img->bss_vaddr;
	for (int k = 0; k < SEC__COUNT; k++) {
		for (uint64_t off = 0; off <= S->size[k]; off += ADDEND_MAX) {
			char *nm = arena_alloc(a, 16);
			snprintf(nm, 16, "ltmp%u", nloc);
			loc[nloc++] = (struct msym){nm, N_SECT, (uint8_t)(k + 1), addr[k] + off};
		}
	}
	assert(nloc == anchors);
	for (uint32_t i = 0; i < C->nfns; i++) {
		size_t n = strlen(C->fns[i].name);
		char *nm = arena_alloc(a, n + 2);
		nm[0] = '_';
		memcpy(nm + 1, C->fns[i].name, n + 1);
		if (C->fns[i].is_export)
			ext[next++] = nm;
		else
			loc[nloc++] = (struct msym){nm, N_SECT, 1, C->fns[i].vaddr};
	}
	for (uint32_t i = 0; i < C->nimports; i++)
		und[nund++] = C->imports[i].name;
	qsort(ext, next, sizeof *ext, cmp_name);
	qsort(und, nund, sizeof *und, cmp_name);
	uint32_t nsyms = nloc + next + nund;
	if (nsyms > OBJ_MAX_SYMS)
		return lib_error(C, "the object has more than OBJ_MAX_SYMS = %u symbols", OBJ_MAX_SYMS);
	/* an import's symbol number */
	uint32_t *imp_sym = arena_alloc(a, (C->nimports + 1u) * sizeof *imp_sym);
	for (uint32_t i = 0; i < C->nimports; i++)
		for (uint32_t k = 0; k < nund; k++)
			if (!strcmp(und[k], C->imports[i].name))
				imp_sym[i] = nloc + next + k;

	/* the load commands */
	uint32_t ncmds = 4;
	uint32_t seg_size = 72 + 80 * SEC__COUNT, sizeofcmds = seg_size + 24 + 24 + 80;
	uint32_t hdr = 32 + sizeofcmds;
	uint32_t foff[SEC__COUNT] = {0};
	uint32_t pos = hdr;
	for (int k = 0; k < SEC_BSS; k++) {
		pos = (pos + 15u) & ~15u;
		foff[k] = pos;
		pos += (uint32_t)S->size[k];
	}
	uint32_t seg_filesize = pos - hdr;
	pos = (pos + 7u) & ~7u;
	uint32_t reloff = pos, nrel_entries = 0;
	for (uint32_t i = 0; i < nrels; i++)
		nrel_entries += 1u + (rels[i].imp == UINT32_MAX && macho_addend(&rels[i]) != 0);
	pos += nrel_entries * 8u;
	uint32_t data_reloff = pos;
	pos += nrefs * 8u;
	uint32_t symoff = pos;
	pos += nsyms * 16u;
	uint32_t stroff = pos;

	struct dbuf str = {a, NULL, 0, 0};
	dbuf_byte(&str, ' ');
	dbuf_byte(&str, 0);
	struct dbuf syms = {a, NULL, 0, 0};
	for (uint32_t i = 0; i < nloc; i++) {
		nlist(&syms, str.n, &loc[i]);
		dbuf_str(&str, loc[i].name);
	}
	for (uint32_t i = 0; i < next; i++) {
		uint64_t v = 0;
		for (uint32_t f = 0; f < C->nfns; f++)
			if (C->fns[f].is_export && !strcmp(ext[i] + 1, C->fns[f].name))
				v = C->fns[f].vaddr;
		struct msym s = {ext[i], N_SECT | N_EXT, 1, v};
		nlist(&syms, str.n, &s);
		dbuf_str(&str, ext[i]);
	}
	for (uint32_t i = 0; i < nund; i++) {
		struct msym s = {und[i], N_EXT, 0, 0};
		nlist(&syms, str.n, &s);
		dbuf_str(&str, und[i]);
	}
	pad_to(&str, 8);

	struct dbuf f = {a, NULL, 0, 0};
	dbuf_u32(&f, MACHO_MAGIC_64);
	dbuf_u32(&f, MACHO_CPU_TYPE_ARM64);
	dbuf_u32(&f, MACHO_CPU_SUBTYPE_ARM64_ALL);
	dbuf_u32(&f, MH_OBJECT);
	dbuf_u32(&f, ncmds);
	dbuf_u32(&f, sizeofcmds);
	dbuf_u32(&f, 0);
	dbuf_u32(&f, 0);
	/* LC_SEGMENT_64: one unnamed segment, as an object has */
	dbuf_u32(&f, MACHO_LC_SEGMENT_64);
	dbuf_u32(&f, seg_size);
	name16(&f, "");
	u64le(&f, 0);
	u64le(&f, addr[SEC_BSS] + S->size[SEC_BSS]);
	u64le(&f, hdr);
	u64le(&f, seg_filesize);
	dbuf_u32(&f, 7);
	dbuf_u32(&f, 7);
	dbuf_u32(&f, SEC__COUNT);
	dbuf_u32(&f, 0);
	for (int k = 0; k < SEC__COUNT; k++) {
		name16(&f, secname[k]);
		name16(&f, segname[k]);
		u64le(&f, addr[k]);
		u64le(&f, S->size[k]);
		dbuf_u32(&f, k == SEC_BSS ? 0 : foff[k]);
		dbuf_u32(&f, 4);   /* 2^4 */
		dbuf_u32(&f, k == SEC_TEXT && nrel_entries ? reloff : k == SEC_DATA && nrefs ? data_reloff : 0);
		dbuf_u32(&f, k == SEC_TEXT ? nrel_entries : k == SEC_DATA ? nrefs : 0);
		dbuf_u32(&f, secflags[k]);
		dbuf_u32(&f, 0);
		dbuf_u32(&f, 0);
		dbuf_u32(&f, 0);
	}
	/* LC_BUILD_VERSION distinguishes all three arm64 platforms. The
	 * application linker supplies the SDK version at the final link. */
	uint32_t platform = C->hm->os == HOST_OS_IOS ? MACHO_PLATFORM_IOS
		: C->hm->os == HOST_OS_IOS_SIM ? MACHO_PLATFORM_IOSSIMULATOR : MACHO_PLATFORM_MACOS;
	uint32_t minos = C->hm->macho_minos;
	if (!minos)
		minos = host_is_ios(C->hm) ? MACHO_IOS_DEFAULT_MINOS : MACHO_DEFAULT_MINOS;
	dbuf_u32(&f, MACHO_LC_BUILD_VERSION);
	dbuf_u32(&f, 24);
	dbuf_u32(&f, platform);
	dbuf_u32(&f, minos);
	dbuf_u32(&f, 0);
	dbuf_u32(&f, 0);
	/* LC_SYMTAB */
	dbuf_u32(&f, MACHO_LC_SYMTAB);
	dbuf_u32(&f, 24);
	dbuf_u32(&f, symoff);
	dbuf_u32(&f, nsyms);
	dbuf_u32(&f, stroff);
	dbuf_u32(&f, str.n);
	/* LC_DYSYMTAB */
	dbuf_u32(&f, MACHO_LC_DYSYMTAB);
	dbuf_u32(&f, 80);
	dbuf_u32(&f, 0);
	dbuf_u32(&f, nloc);
	dbuf_u32(&f, nloc);
	dbuf_u32(&f, next);
	dbuf_u32(&f, nloc + next);
	dbuf_u32(&f, nund);
	for (int i = 0; i < 12; i++)
		dbuf_u32(&f, 0);
	assert(f.n == hdr);
	for (int k = 0; k < SEC_BSS; k++) {
		while (f.n < foff[k])
			dbuf_byte(&f, 0);
		for (uint64_t i = 0; i < S->size[k]; i++)
			dbuf_byte(&f, S->bytes[k][i]);
	}
	pad_to(&f, 8);
	assert(f.n == reloff);
	for (uint32_t i = 0; i < nrels; i++) {
		const struct rel *r = &rels[i];
		uint32_t type = r->kind == RK_PAGE21 ? ARM64_RELOC_PAGE21
			: r->kind == RK_PAGEOFF12 ? ARM64_RELOC_PAGEOFF12
			: r->kind == RK_GOT_PAGE21 ? ARM64_RELOC_GOT_LOAD_PAGE21
			: ARM64_RELOC_GOT_LOAD_PAGEOFF12;
		int pcrel = r->kind == RK_PAGE21 || r->kind == RK_GOT_PAGE21;
		if (r->imp != UINT32_MAX) {
			macho_rel(&f, r->off, imp_sym[r->imp], pcrel, 1, type);
			continue;
		}
		uint32_t sym = first[r->sect];
		if (r->addend >= ADDEND_MAX) {
			if ((uint64_t)r->addend > S->size[r->sect])
				return lib_error(C, "a relocation lies outside %s", secname[r->sect]);
			sym += (uint32_t)(r->addend / ADDEND_MAX);
		}
		int64_t addend = macho_addend(r);
		if (addend)
			macho_rel(&f, r->off, (uint32_t)(int32_t)addend, 0, 0, ARM64_RELOC_ADDEND);
		macho_rel(&f, r->off, sym, pcrel, 1, type);
	}
	assert(f.n == data_reloff);
	for (uint32_t i = 0; i < nrefs; i++)
		macho_rel(&f, (uint32_t)refs[i], first[static_section(sections[i])], 0, 1, ARM64_RELOC_UNSIGNED);
	assert(f.n == symoff);
	for (uint32_t i = 0; i < syms.n; i++)
		dbuf_byte(&f, syms.b[i]);
	for (uint32_t i = 0; i < str.n; i++)
		dbuf_byte(&f, str.b[i]);
	C->img->bytes = f.b;
	C->img->size = f.n;
	return 0;
}

/* ---- ELF64 ET_REL ---------------------------------------------------------------------- */

#define R_AARCH64_ADR_PREL_PG_HI21  275u
#define R_AARCH64_ADD_ABS_LO12_NC   277u
#define R_AARCH64_ADR_GOT_PAGE      311u
#define R_AARCH64_LD64_GOT_LO12_NC  312u

static void shdr64(struct dbuf *b, uint32_t name, uint32_t type, uint64_t flags, uint64_t off,
		   uint64_t size, uint32_t link, uint32_t info, uint64_t align, uint64_t entsize)
{
	dbuf_u32(b, name);
	dbuf_u32(b, type);
	u64le(b, flags);
	u64le(b, 0);
	u64le(b, off);
	u64le(b, size);
	dbuf_u32(b, link);
	dbuf_u32(b, info);
	u64le(b, align);
	u64le(b, entsize);
}

static void sym64(struct dbuf *b, uint32_t name, uint8_t info, uint16_t shndx, uint64_t value,
		  uint64_t size)
{
	dbuf_u32(b, name);
	dbuf_byte(b, info);
	dbuf_byte(b, 0);
	dbuf_u16(b, shndx);
	u64le(b, value);
	u64le(b, size);
}

static int write_elf(struct a64_ctx *C, const struct sects *S, const struct rel *rels, uint32_t nrels,
		     const char *file)
{
	static const char *const secname[SEC__COUNT] = {".text", ".rodata", ".data", ".bss"};
	static const uint64_t secflags[SEC__COUNT] = {ELF_SHF_ALLOC | ELF_SHF_EXEC, ELF_SHF_ALLOC,
						      ELF_SHF_ALLOC | ELF_SHF_WRITE,
						      ELF_SHF_ALLOC | ELF_SHF_WRITE};
	arena *a = C->a;
	/* section indices: 1-4 the four, 5 .rela.text, 6 .note.GNU-stack, 7
	 * .symtab, 8 .strtab, 9 .shstrtab */
	enum { SH_RELA = 5, SH_NOTE, SH_SYMTAB, SH_STRTAB, SH_SHSTR, SH__COUNT };

	struct dbuf str = {a, NULL, 0, 0}, sym = {a, NULL, 0, 0};
	dbuf_byte(&str, 0);
	sym64(&sym, 0, 0, 0, 0, 0);
	uint32_t nsym = 1;
	sym64(&sym, str.n, ELF_STT_FILE, ELF_SHN_ABS, 0, 0);
	dbuf_str(&str, file);
	nsym++;
	for (int k = 0; k < SEC__COUNT; k++, nsym++)
		sym64(&sym, 0, ELF_STT_SECTION, (uint16_t)(k + 1), 0, 0);
	for (uint32_t i = 0; i < C->nfns; i++) {
		if (C->fns[i].is_export)
			continue;
		sym64(&sym, str.n, ELF_STT_FUNC, 1, C->fns[i].vaddr, C->fns[i].nwords * 4u);
		dbuf_str(&str, C->fns[i].name);
		nsym++;
	}
	uint32_t first_global = nsym;
	for (uint32_t i = 0; i < C->nfns; i++) {
		if (!C->fns[i].is_export)
			continue;
		sym64(&sym, str.n, (uint8_t)(ELF_STB_GLOBAL << 4 | ELF_STT_FUNC), 1, C->fns[i].vaddr,
		      C->fns[i].nwords * 4u);
		dbuf_str(&str, C->fns[i].name);
		nsym++;
	}
	uint32_t first_imp = nsym;
	for (uint32_t i = 0; i < C->nimports; i++, nsym++) {
		sym64(&sym, str.n, (uint8_t)(ELF_STB_GLOBAL << 4), 0, 0, 0);
		dbuf_str(&str, C->imports[i].name);
	}
	if (nsym > OBJ_MAX_SYMS)
		return lib_error(C, "the object has more than OBJ_MAX_SYMS = %u symbols", OBJ_MAX_SYMS);

	struct dbuf rela = {a, NULL, 0, 0};
	for (uint32_t i = 0; i < nrels; i++) {
		const struct rel *r = &rels[i];
		uint32_t type = r->kind == RK_PAGE21 ? R_AARCH64_ADR_PREL_PG_HI21
			: r->kind == RK_PAGEOFF12 ? R_AARCH64_ADD_ABS_LO12_NC
			: r->kind == RK_GOT_PAGE21 ? R_AARCH64_ADR_GOT_PAGE : R_AARCH64_LD64_GOT_LO12_NC;
		uint32_t s = r->imp != UINT32_MAX ? first_imp + r->imp : 2u + r->sect;
		u64le(&rela, r->off);
		u64le(&rela, (uint64_t)s << 32 | type);
		u64le(&rela, (uint64_t)r->addend);
	}

	struct dbuf shs = {a, NULL, 0, 0};
	uint32_t nm[SH__COUNT] = {0};
	dbuf_byte(&shs, 0);
	static const char *const extra[] = {".rela.text", ".note.GNU-stack", ".symtab", ".strtab",
					    ".shstrtab"};
	for (int k = 0; k < SEC__COUNT; k++) {
		nm[1 + k] = shs.n;
		dbuf_str(&shs, secname[k]);
	}
	for (int k = 0; k < 5; k++) {
		nm[SH_RELA + k] = shs.n;
		dbuf_str(&shs, extra[k]);
	}

	struct dbuf f = {a, NULL, 0, 0};
	static const uint8_t ident[16] = {0x7F, 'E', 'L', 'F', 2, 1, 1, 0};
	for (int i = 0; i < 16; i++)
		dbuf_byte(&f, ident[i]);
	dbuf_u16(&f, 1);      /* ET_REL */
	dbuf_u16(&f, 183);    /* EM_AARCH64 */
	dbuf_u32(&f, 1);
	u64le(&f, 0);
	u64le(&f, 0);
	uint32_t shoff_at = f.n;
	u64le(&f, 0);
	dbuf_u32(&f, 0);
	dbuf_u16(&f, 64);
	dbuf_u16(&f, 0);
	dbuf_u16(&f, 0);
	dbuf_u16(&f, 64);
	dbuf_u16(&f, SH__COUNT);
	dbuf_u16(&f, SH_SHSTR);
	uint64_t off[SH__COUNT] = {0};
	for (int k = 0; k < SEC_BSS; k++) {
		pad_to(&f, 16);
		off[1 + k] = f.n;
		for (uint64_t i = 0; i < S->size[k]; i++)
			dbuf_byte(&f, S->bytes[k][i]);
	}
	off[1 + SEC_BSS] = f.n;
	pad_to(&f, 8);
	off[SH_RELA] = f.n;
	for (uint32_t i = 0; i < rela.n; i++)
		dbuf_byte(&f, rela.b[i]);
	off[SH_NOTE] = f.n;
	pad_to(&f, 8);
	off[SH_SYMTAB] = f.n;
	for (uint32_t i = 0; i < sym.n; i++)
		dbuf_byte(&f, sym.b[i]);
	off[SH_STRTAB] = f.n;
	for (uint32_t i = 0; i < str.n; i++)
		dbuf_byte(&f, str.b[i]);
	off[SH_SHSTR] = f.n;
	for (uint32_t i = 0; i < shs.n; i++)
		dbuf_byte(&f, shs.b[i]);
	pad_to(&f, 8);
	uint64_t shoff = f.n;
	for (int i = 0; i < 64; i++)
		dbuf_byte(&f, 0);
	for (int k = 0; k < SEC__COUNT; k++)
		shdr64(&f, nm[1 + k], k == SEC_BSS ? ELF_SHT_NOBITS : ELF_SHT_PROGBITS, secflags[k],
		       off[1 + k], S->size[k], 0, 0, 16, 0);
	shdr64(&f, nm[SH_RELA], ELF_SHT_RELA, ELF_SHF_INFO_LINK, off[SH_RELA], rela.n, SH_SYMTAB, 1, 8,
	       24);
	shdr64(&f, nm[SH_NOTE], ELF_SHT_PROGBITS, 0, off[SH_NOTE], 0, 0, 0, 1, 0);
	shdr64(&f, nm[SH_SYMTAB], ELF_SHT_SYMTAB, 0, off[SH_SYMTAB], sym.n, SH_STRTAB, first_global, 8,
	       24);
	shdr64(&f, nm[SH_STRTAB], ELF_SHT_STRTAB, 0, off[SH_STRTAB], str.n, 0, 0, 1, 0);
	shdr64(&f, nm[SH_SHSTR], ELF_SHT_STRTAB, 0, off[SH_SHSTR], shs.n, 0, 0, 1, 0);
	for (int i = 0; i < 8; i++)
		f.b[shoff_at + (uint32_t)i] = (uint8_t)(shoff >> (8 * i));
	C->img->bytes = f.b;
	C->img->size = f.n;
	return 0;
}

/* ---- the object ---------------------------------------------------------------------- */

int a64_emit_object(struct a64_ctx *C, const char *file)
{
	struct a64_image *img = C->img;
	img->text_vaddr = 0;
	img->rodata_vaddr = a64_align_up64(img->text_size, 16u);
	img->data_vaddr = a64_align_up64(img->rodata_vaddr + img->rodata_size, 16u);
	img->bss_vaddr = a64_align_up64(img->data_vaddr + img->data_size, 16u);
	img->got_vaddr = 0;
	a64_assign_vaddrs(C);
	struct rel *rels;
	uint32_t nrels;
	if (relocate(C, &rels, &nrels) != 0)
		return -1;
	a64_put_text(C);
	struct sects S = {{img->text, img->rodata, img->data, NULL},
			  {img->text_size, img->rodata_size, img->data_size, img->bss_size}};
	img->nrelocs = nrels;
	return C->is_darwin ? write_macho(C, &S, rels, nrels) : write_elf(C, &S, rels, nrels, file);
}
