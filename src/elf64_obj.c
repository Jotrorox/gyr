/* ELF64 ET_REL, shared by the ARM64 and x86-64 native backends. */
#include "elf64_obj.h"
#include "a64.h"
#include "diag.h"
#include "elf.h"
#include "host.h"

#include <string.h>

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

/* Each Gyr object contributes a single contiguous .text and a small
 * DWARF 4 compilation unit. Relocate the base address and the section
 * offsets so that the NDK can merge it with the bridge's own DWARF.
 * Keep optimization independent of the request for a symbol archive. */
enum { ABBREV, INFO, LINE, INFO_RELS, LINE_RELS, DEBUG_COUNT };

static void patch32(struct dbuf *b, uint32_t off, uint32_t value)
{
	for (unsigned i = 0; i < 4; i++)
		b->b[off + i] = (uint8_t)(value >> (8 * i));
}

static void debug_ref(struct dbuf *b, struct dbuf *rels, uint32_t sym, int address, int x86)
{
	u64le(rels, b->n);
	/* R_X86_64_64 / R_X86_64_32 or R_AARCH64_ABS64 / R_AARCH64_ABS32 */
	uint32_t kind = x86 ? (address ? 1u : 10u) : (address ? 257u : 258u);
	u64le(rels, (uint64_t)sym << 32 | kind);
	u64le(rels, 0);
	dbuf_u32(b, 0);
	if (address)
		dbuf_u32(b, 0);
}

static void debug_lines(struct a64_image *img, struct dbuf *debug, uint32_t first, int x86)
{
	static const uint8_t abbrev[] = {
		1, 0x11, 0,    /* DW_TAG_compile_unit, no children */
		0x03, 0x08,    /* DW_AT_name: string */
		0x10, 0x17,    /* DW_AT_stmt_list: sec_offset */
		0x11, 0x01,    /* DW_AT_low_pc: addr */
		0x12, 0x07,    /* DW_AT_high_pc: data8 (size) */
		0, 0, 0,
	};
	for (unsigned i = 0; i < DEBUG_COUNT; i++)
		debug[i].a = &img->a;
	for (unsigned i = 0; i < sizeof abbrev; i++)
		dbuf_byte(&debug[ABBREV], abbrev[i]);
	struct dbuf *info = &debug[INFO], *line = &debug[LINE];
	dbuf_u32(info, 0);
	dbuf_u16(info, 4);
	debug_ref(info, &debug[INFO_RELS], first + ABBREV, 0, x86);
	dbuf_byte(info, 8);
	dbuf_byte(info, 1);
	dbuf_str(info, "Gyr");
	debug_ref(info, &debug[INFO_RELS], first + LINE, 0, x86);
	debug_ref(info, &debug[INFO_RELS], 2 + SEC_TEXT, 1, x86);
	u64le(info, img->text_size);
	patch32(info, 0, info->n - 4);

	dbuf_u32(line, 0);
	dbuf_u16(line, 4);
	dbuf_u32(line, 0);
	static const uint8_t header[] = {
		1, 1, 1, (uint8_t)DWARF_LINE_BASE, DWARF_LINE_RANGE, DWARF_OPCODE_BASE,
		0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1, 0, /* operand counts, no include directories */
	};
	for (unsigned i = 0; i < sizeof header; i++)
		dbuf_byte(line, header[i]);
	uint32_t *ids = arena_alloc(&img->a, diag_file_count() * sizeof *ids);
	uint32_t files = 0;
	for (uint32_t i = 0; i < img->nlines; i++) {
		uint32_t f = img->lines[i].file;
		const char *path = diag_file(f)->name;
		if (ids[f] || *path == '<')
			continue;
		ids[f] = ++files;
		/* Do not publish a developer's home path in Play metadata. */
		if (*path == '/') {
			const char *rel = strstr(path, "/std/");
			if (!rel)
				rel = strstr(path, "/lib/");
			if (!rel)
				rel = strstr(path, "/src/");
			path = (rel ? rel : strrchr(path, '/')) + 1;
		}
		dbuf_str(line, path);
		dbuf_byte(line, 0);
		dbuf_byte(line, 0);
		dbuf_byte(line, 0);
	}
	dbuf_byte(line, 0);
	patch32(line, 6, line->n - 10);
	dbuf_byte(line, 0);
	dbuf_byte(line, 9);
	dbuf_byte(line, DW_LNE_set_address);
	debug_ref(line, &debug[LINE_RELS], 2 + SEC_TEXT, 1, x86);
	uint64_t pc = 0;
	uint32_t file = 1, row = 1, col = 0;
	for (uint32_t i = 0; i < img->nlines; i++) {
		const struct host_line_rec *r = &img->lines[i];
		if (!ids[r->file] || r->vaddr < pc || r->vaddr >= img->text_size)
			continue;
		if (file != ids[r->file]) {
			dbuf_byte(line, DW_LNS_set_file);
			dbuf_uleb(line, file = ids[r->file]);
		}
		if (col != r->col) {
			dbuf_byte(line, DW_LNS_set_column);
			dbuf_uleb(line, col = r->col);
		}
		if (row != r->line) {
			dbuf_byte(line, DW_LNS_advance_line);
			dbuf_sleb(line, (int64_t)r->line - row);
			row = r->line;
		}
		if (pc != r->vaddr) {
			dbuf_byte(line, DW_LNS_advance_pc);
			dbuf_uleb(line, r->vaddr - pc);
			pc = r->vaddr;
		}
		dbuf_byte(line, DW_LNS_copy);
	}
	dbuf_byte(line, DW_LNS_advance_pc);
	dbuf_uleb(line, img->text_size - pc);
	dbuf_byte(line, 0);
	dbuf_byte(line, 1);
	dbuf_byte(line, DW_LNE_end_sequence);
	patch32(line, 0, line->n - 4);
}

int elf64_obj_write(struct a64_image *img, const struct elf64_obj_rel *rels, uint32_t nrels,
		  const uint64_t *refs, const uint8_t *sections, uint32_t nrefs, const char *file)
{
	const uint8_t *bytes[] = {img->text, img->rodata, img->data};
	uint64_t size[] = {img->text_size, img->rodata_size, img->data_size, img->bss_size};
	int x86 = img->host->arch == HOST_ARCH_X86_64;
	static const char *const secname[SEC__COUNT] = {".text", ".rodata", ".data", ".bss"};
	static const uint64_t secflags[SEC__COUNT] = {ELF_SHF_ALLOC | ELF_SHF_EXEC, ELF_SHF_ALLOC,
						      ELF_SHF_ALLOC | ELF_SHF_WRITE,
						      ELF_SHF_ALLOC | ELF_SHF_WRITE};
	arena *a = &img->a;
	/* Keep the first four sections and their local symbols in SEC_* order. */
	enum { SH_RELA = 5, SH_NOTE, SH_SYMTAB, SH_STRTAB, SH_SHSTR, SH_RELA_DATA, SH_DEBUG,
	       SH__COUNT = SH_DEBUG + DEBUG_COUNT };
	unsigned nd = img->object_lines && img->nlines ? DEBUG_COUNT : 0;
	struct dbuf debug[DEBUG_COUNT] = {0};
	img->nrelocs = nrels + nrefs;

	struct dbuf str = {a, NULL, 0, 0}, sym = {a, NULL, 0, 0};
	dbuf_byte(&str, 0);
	sym64(&sym, 0, 0, 0, 0, 0);
	uint32_t nsym = 1;
	sym64(&sym, str.n, ELF_STT_FILE, ELF_SHN_ABS, 0, 0);
	dbuf_str(&str, file);
	nsym++;
	for (int k = 0; k < SEC__COUNT; k++, nsym++)
		sym64(&sym, 0, ELF_STT_SECTION, (uint16_t)(k + 1), 0, 0);
	if (nd) {
		debug_lines(img, debug, nsym, x86);
		for (unsigned i = 0; i <= LINE; i++, nsym++)
			sym64(&sym, 0, ELF_STT_SECTION, SH_DEBUG + i, 0, 0);
	}
	for (uint32_t i = 0; i < img->nfuncs; i++) {
		if (img->funcs[i].is_export)
			continue;
		sym64(&sym, str.n, ELF_STT_FUNC, 1, img->funcs[i].vaddr, img->funcs[i].size);
		dbuf_str(&str, img->funcs[i].name);
		nsym++;
	}
	uint32_t first_global = nsym;
	for (uint32_t i = 0; i < img->nfuncs; i++) {
		if (!img->funcs[i].is_export)
			continue;
		sym64(&sym, str.n, (uint8_t)(ELF_STB_GLOBAL << 4 | ELF_STT_FUNC), 1, img->funcs[i].vaddr,
		      img->funcs[i].size);
		dbuf_str(&str, img->funcs[i].name);
		nsym++;
	}
	uint32_t first_imp = nsym;
	for (uint32_t i = 0; i < img->nimports; i++, nsym++) {
		sym64(&sym, str.n, (uint8_t)(ELF_STB_GLOBAL << 4), 0, 0, 0);
		dbuf_str(&str, img->imports[i]);
	}
	if (nsym > OBJ_MAX_SYMS) {
		error_plain("the object has more than OBJ_MAX_SYMS = %u symbols", OBJ_MAX_SYMS);
		return -1;
	}

	struct dbuf rela = {a, NULL, 0, 0};
	for (uint32_t i = 0; i < nrels; i++) {
		const struct elf64_obj_rel *r = &rels[i];
		uint32_t s = r->imp != UINT32_MAX ? first_imp + r->imp : 2u + r->sect;
		u64le(&rela, r->off);
		u64le(&rela, (uint64_t)s << 32 | r->kind);
		u64le(&rela, (uint64_t)r->addend);
	}

	/* RELA stores the addend in the relocation, not in the pointer.
	 * The backend supplied a little-endian offset within its section. */
	struct dbuf data_rela = {a, NULL, 0, 0};
	for (uint32_t i = 0; i < nrefs; i++) {
		uint32_t s = 2u + SEC_RODATA + sections[i];
		u64le(&data_rela, refs[i]);
		u64le(&data_rela, (uint64_t)s << 32 | (x86 ? 1u : 257u));
		for (unsigned j = 0; j < 8; j++) {
			dbuf_byte(&data_rela, img->data[refs[i] + j]);
			img->data[refs[i] + j] = 0;
		}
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

	if (nd || nrefs) {
		nm[SH_RELA_DATA] = shs.n;
		dbuf_str(&shs, ".rela.data");
	}
	static const char *const names[DEBUG_COUNT] = {
		".debug_abbrev", ".debug_info", ".debug_line", ".rela.debug_info", ".rela.debug_line",
	};
	for (unsigned i = 0; i < nd; i++) {
		nm[SH_DEBUG + i] = shs.n;
		dbuf_str(&shs, names[i]);
	}
	struct dbuf f = {a, NULL, 0, 0};
	static const uint8_t ident[16] = {0x7F, 'E', 'L', 'F', 2, 1, 1, 0};
	for (int i = 0; i < 16; i++)
		dbuf_byte(&f, ident[i]);
	dbuf_u16(&f, 1);      /* ET_REL */
	dbuf_u16(&f, x86 ? 62 : 183);    /* EM_X86_64 or EM_AARCH64 */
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
	dbuf_u16(&f, nd ? SH__COUNT : nrefs ? SH_DEBUG : SH_RELA_DATA);
	dbuf_u16(&f, SH_SHSTR);
	uint64_t off[SH__COUNT] = {0};
	for (int k = 0; k < SEC_BSS; k++) {
		pad_to(&f, 16);
		off[1 + k] = f.n;
		for (uint64_t i = 0; i < size[k]; i++)
			dbuf_byte(&f, bytes[k][i]);
	}
	off[1 + SEC_BSS] = f.n;
	pad_to(&f, 8);
	off[SH_RELA] = f.n;
	for (uint32_t i = 0; i < rela.n; i++)
		dbuf_byte(&f, rela.b[i]);
	off[SH_RELA_DATA] = f.n;
	for (uint32_t i = 0; i < data_rela.n; i++)
		dbuf_byte(&f, data_rela.b[i]);
	for (unsigned k = 0; k < nd; k++) {
		if (k >= INFO_RELS)
			pad_to(&f, 8);
		off[SH_DEBUG + k] = f.n;
		for (uint32_t i = 0; i < debug[k].n; i++)
			dbuf_byte(&f, debug[k].b[i]);
	}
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
		       off[1 + k], size[k], 0, 0, 16, 0);
	shdr64(&f, nm[SH_RELA], ELF_SHT_RELA, ELF_SHF_INFO_LINK, off[SH_RELA], rela.n, SH_SYMTAB, 1, 8,
	       24);
	shdr64(&f, nm[SH_NOTE], ELF_SHT_PROGBITS, 0, off[SH_NOTE], 0, 0, 0, 1, 0);
	shdr64(&f, nm[SH_SYMTAB], ELF_SHT_SYMTAB, 0, off[SH_SYMTAB], sym.n, SH_STRTAB, first_global, 8,
	       24);
	shdr64(&f, nm[SH_STRTAB], ELF_SHT_STRTAB, 0, off[SH_STRTAB], str.n, 0, 0, 1, 0);
	shdr64(&f, nm[SH_SHSTR], ELF_SHT_STRTAB, 0, off[SH_SHSTR], shs.n, 0, 0, 1, 0);
	if (nd || nrefs)
		shdr64(&f, nm[SH_RELA_DATA], ELF_SHT_RELA, ELF_SHF_INFO_LINK, off[SH_RELA_DATA], data_rela.n,
		       SH_SYMTAB, 1 + SEC_DATA, 8, 24);
	for (unsigned k = 0; k < nd; k++) {
		unsigned i = SH_DEBUG + k;
		if (k < INFO_RELS)
			shdr64(&f, nm[i], ELF_SHT_PROGBITS, 0, off[i], debug[k].n, 0, 0, 1, 0);
		else
			shdr64(&f, nm[i], ELF_SHT_RELA, ELF_SHF_INFO_LINK, off[i], debug[k].n,
			       SH_SYMTAB, SH_DEBUG + (k == INFO_RELS ? INFO : LINE), 8, 24);
	}
	for (int i = 0; i < 8; i++)
		f.b[shoff_at + (uint32_t)i] = (uint8_t)(shoff >> (8 * i));
	img->bytes = f.b;
	img->size = f.n;
	return 0;
}
