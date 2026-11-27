/* The relocatable object and archive writer (docs/export.md §3, §2):
 * an ELF32 little-endian ET_REL file of allocated sections, a symbol
 * table with the locals first, REL or RELA sections, and an attributes
 * section; and a System V/GNU ar archive of such files with its symbol
 * table. Nothing here knows an instruction set: the backends describe
 * their object as a struct obj_file (thumb_lib.c). The reader that checks
 * the result is link.c's (mote link --dump), which shares nothing with
 * this file. */

#include "elf.h"
#include "diag.h"

#include <assert.h>
#include <string.h>

static void put_shdr(struct dbuf *b, uint32_t name, uint32_t type, uint32_t flags, uint32_t off,
		     uint32_t size, uint32_t link, uint32_t info, uint32_t align, uint32_t entsize)
{
	dbuf_u32(b, name);
	dbuf_u32(b, type);
	dbuf_u32(b, flags);
	dbuf_u32(b, 0);         /* sh_addr: a relocatable object's sections are at 0 */
	dbuf_u32(b, off);
	dbuf_u32(b, size);
	dbuf_u32(b, link);
	dbuf_u32(b, info);
	dbuf_u32(b, align);
	dbuf_u32(b, entsize);
}

static void put_sym(struct dbuf *b, uint32_t name, uint32_t value, uint32_t size, uint32_t bind,
		    uint32_t type, uint32_t shndx)
{
	dbuf_u32(b, name);
	dbuf_u32(b, value);
	dbuf_u32(b, size);
	dbuf_byte(b, bind << 4 | type);
	dbuf_byte(b, 0);        /* st_other: default visibility */
	dbuf_u16(b, shndx);
}

/* A section of the file other than an allocated one. */
struct extra {
	const char *name;
	uint32_t type, flags, size, link, info, align, entsize;
	const uint8_t *bytes;
	uint32_t off;
};

int obj_encode(const struct obj_file *o, struct dbuf *out)
{
	arena *a = o->a;
	if (o->nsects > OBJ_MAX_SECTS || o->nsyms > OBJ_MAX_SYMS || o->nrels > OBJ_MAX_RELS) {
		error_plain("the object has more than %s", o->nsects > OBJ_MAX_SECTS
			    ? "OBJ_MAX_SECTS = 16 sections" : o->nsyms > OBJ_MAX_SYMS
			    ? "OBJ_MAX_SYMS = 65536 symbols" : "OBJ_MAX_RELS = 1048576 relocations");
		return -1;
	}
	uint32_t ns = o->nsects;
	/* the symbol table: null, the file, the sections', the locals, then
	 * the globals and weak ones; idx maps o->syms to it */
	uint32_t *idx = arena_alloc(a, (o->nsyms + 1) * sizeof *idx);
	struct dbuf sym = {a, NULL, 0, 0}, str = {a, NULL, 0, 0};
	dbuf_byte(&str, 0);
	put_sym(&sym, 0, 0, 0, 0, 0, 0);
	uint32_t n = 1;
	if (o->file) {
		put_sym(&sym, str.n, 0, 0, ELF_STB_LOCAL, ELF_STT_FILE, ELF_SHN_ABS);
		dbuf_str(&str, o->file);
		n++;
	}
	uint32_t sect_sym = n;
	for (uint32_t k = 0; k < ns; k++, n++)
		put_sym(&sym, 0, 0, 0, ELF_STB_LOCAL, ELF_STT_SECTION, 1 + k);
	for (int global = 0; global < 2; global++)
		for (uint32_t i = 0; i < o->nsyms; i++) {
			const struct obj_sym *s = &o->syms[i];
			if ((s->bind != ELF_STB_LOCAL) != global)
				continue;
			idx[i] = n++;
			put_sym(&sym, str.n, s->value, s->size, s->bind, s->type, s->sect);
			dbuf_str(&str, s->name);
		}
	uint32_t first_global = sect_sym + ns;
	for (uint32_t i = 0; i < o->nsyms; i++)
		first_global += o->syms[i].bind == ELF_STB_LOCAL;

	/* the relocation sections, one per section that has relocations */
	struct dbuf rel[OBJ_MAX_SECTS];
	for (uint32_t k = 0; k < ns; k++)
		rel[k] = (struct dbuf){a, NULL, 0, 0};
	for (uint32_t i = 0; i < o->nrels; i++) {
		const struct obj_rel *r = &o->rels[i];
		assert(r->sect < ns);
		uint32_t s = r->sym & OBJ_SECT_SYM ? sect_sym + (r->sym & ~OBJ_SECT_SYM) : idx[r->sym];
		dbuf_u32(&rel[r->sect], r->off);
		dbuf_u32(&rel[r->sect], s << 8 | (r->type & 0xFF));
		if (o->rela)
			dbuf_u32(&rel[r->sect], (uint32_t)r->addend);
	}

	/* the sections after the allocated ones */
	struct extra x[OBJ_MAX_SECTS + 5];
	uint32_t nx = 0;
	uint32_t symtab = 1 + ns;   /* counted below */
	for (uint32_t k = 0; k < ns; k++)
		symtab += rel[k].n != 0;
	symtab += o->attr_name != NULL;
	for (uint32_t k = 0; k < ns; k++) {
		if (!rel[k].n)
			continue;
		size_t ln = strlen(o->sects[k].name) + 6;
		char *name = arena_alloc(a, ln);
		snprintf(name, ln, "%s%s", o->rela ? ".rela" : ".rel", o->sects[k].name);
		x[nx++] = (struct extra){name, o->rela ? ELF_SHT_RELA : ELF_SHT_REL, ELF_SHF_INFO_LINK,
					 rel[k].n, symtab, 1 + k, 4, o->rela ? 12 : 8, rel[k].b, 0};
	}
	if (o->attr_name)
		x[nx++] = (struct extra){o->attr_name, o->attr_type, 0, o->attr_size, 0, 0, 1, 0, o->attr, 0};
	assert(1 + ns + nx == symtab);
	x[nx++] = (struct extra){".symtab", ELF_SHT_SYMTAB, 0, sym.n, symtab + 1, first_global, 4, 16,
				 sym.b, 0};
	x[nx++] = (struct extra){".strtab", ELF_SHT_STRTAB, 0, str.n, 0, 0, 1, 0, str.b, 0};
	struct dbuf shstr = {a, NULL, 0, 0};
	dbuf_byte(&shstr, 0);
	uint32_t names[OBJ_MAX_SECTS * 2 + 6];
	for (uint32_t k = 0; k < ns; k++) {
		names[1 + k] = shstr.n;
		dbuf_str(&shstr, o->sects[k].name);
	}
	for (uint32_t k = 0; k < nx; k++) {
		names[1 + ns + k] = shstr.n;
		dbuf_str(&shstr, x[k].name);
	}
	names[1 + ns + nx] = shstr.n;
	dbuf_str(&shstr, ".shstrtab");
	x[nx] = (struct extra){".shstrtab", ELF_SHT_STRTAB, 0, shstr.n, 0, 0, 1, 0, shstr.b, 0};
	uint32_t shstrndx = 1 + ns + nx;
	nx++;

	/* the file: the header, the sections' bytes, the section headers */
	struct dbuf *f = out;
	uint32_t start = f->n;
	static const uint8_t ident[16] = {0x7F, 'E', 'L', 'F', 1, 1, 1, 0};
	for (int i = 0; i < 16; i++)
		dbuf_byte(f, ident[i]);
	dbuf_u16(f, 1);         /* ET_REL */
	dbuf_u16(f, o->machine);
	dbuf_u32(f, 1);
	dbuf_u32(f, 0);         /* e_entry */
	dbuf_u32(f, 0);         /* e_phoff */
	uint32_t shoff_at = f->n;
	dbuf_u32(f, 0);         /* e_shoff, below */
	dbuf_u32(f, o->flags);
	dbuf_u16(f, 52);
	dbuf_u16(f, 0);         /* no program headers */
	dbuf_u16(f, 0);
	dbuf_u16(f, 40);
	dbuf_u16(f, 1 + ns + nx);
	dbuf_u16(f, shstrndx);
	uint32_t off[OBJ_MAX_SECTS];
	for (uint32_t k = 0; k < ns; k++) {
		const struct obj_sect *s = &o->sects[k];
		while ((f->n - start) % (s->align ? s->align : 1))
			dbuf_byte(f, 0);
		off[k] = f->n - start;
		if (s->type != ELF_SHT_NOBITS)
			for (uint32_t i = 0; i < s->size; i++)
				dbuf_byte(f, s->bytes[i]);
	}
	for (uint32_t k = 0; k < nx; k++) {
		while ((f->n - start) % x[k].align)
			dbuf_byte(f, 0);
		x[k].off = f->n - start;
		for (uint32_t i = 0; i < x[k].size; i++)
			dbuf_byte(f, x[k].bytes[i]);
	}
	while ((f->n - start) & 3)
		dbuf_byte(f, 0);
	uint32_t shoff = f->n - start;
	for (uint32_t i = 0; i < 40; i++)
		dbuf_byte(f, 0);
	for (uint32_t k = 0; k < ns; k++) {
		const struct obj_sect *s = &o->sects[k];
		put_shdr(f, names[1 + k], s->type, s->flags, off[k], s->size, 0, 0, s->align, 0);
	}
	for (uint32_t k = 0; k < nx; k++)
		put_shdr(f, names[1 + ns + k], x[k].type, x[k].flags, x[k].off, x[k].size, x[k].link,
			 x[k].info, x[k].align, x[k].entsize);
	f->b[shoff_at] = (uint8_t)shoff;
	f->b[shoff_at + 1] = (uint8_t)(shoff >> 8);
	f->b[shoff_at + 2] = (uint8_t)(shoff >> 16);
	f->b[shoff_at + 3] = (uint8_t)(shoff >> 24);
	return 0;
}

/* ---- archives ------------------------------------------------------------------------- */

/* A member header: name field (16 bytes at most: a longer name is in the
 * "//" member), size; date, owner, group 0, mode 644. */
static void ar_header(struct dbuf *b, const char *name, uint32_t size, int octal_mode)
{
	char h[61];
	snprintf(h, sizeof h, "%-16.16s%-12s%-6s%-6s%-8s%-10u`\n", name, "0", "0", "0",
		 octal_mode ? "644" : "0", size);
	for (int i = 0; i < 60; i++)
		dbuf_byte(b, (uint8_t)h[i]);
}

static void be32(struct dbuf *b, uint32_t v)
{
	dbuf_byte(b, v >> 24);
	dbuf_byte(b, (v >> 16) & 0xFF);
	dbuf_byte(b, (v >> 8) & 0xFF);
	dbuf_byte(b, v & 0xFF);
}

int ar_encode(arena *a, const struct ar_member *m, uint32_t n, struct dbuf *out)
{
	if (n > AR_MAX_MEMBERS) {
		error_plain("the archive has more than AR_MAX_MEMBERS = %d members", AR_MAX_MEMBERS);
		return -1;
	}
	/* the long-name table: names of 16 bytes or more with their '/' */
	struct dbuf longs = {a, NULL, 0, 0};
	uint32_t lname[AR_MAX_MEMBERS];
	for (uint32_t i = 0; i < n; i++) {
		lname[i] = UINT32_MAX;
		if (strlen(m[i].name) + 1 > 16) {
			lname[i] = longs.n;
			for (const char *c = m[i].name; *c; c++)
				dbuf_byte(&longs, (uint8_t)*c);
			dbuf_byte(&longs, '/');
			dbuf_byte(&longs, '\n');
		}
	}
	if (longs.n & 1)
		dbuf_byte(&longs, '\n');
	/* the symbol table's size, then each member's offset */
	uint32_t nsym = 0, strsz = 0;
	for (uint32_t i = 0; i < n; i++)
		for (uint32_t k = 0; k < m[i].nsyms; k++) {
			nsym++;
			strsz += (uint32_t)strlen(m[i].syms[k]) + 1;
		}
	uint32_t symsz = 4 + 4 * nsym + strsz;
	uint32_t pos = 8 + 60 + symsz + (symsz & 1);
	if (longs.n)
		pos += 60 + longs.n;
	uint32_t at[AR_MAX_MEMBERS];
	for (uint32_t i = 0; i < n; i++) {
		at[i] = pos;
		pos += 60 + m[i].size + (m[i].size & 1);
	}
	static const char magic[] = "!<arch>\n";
	for (int i = 0; i < 8; i++)
		dbuf_byte(out, (uint8_t)magic[i]);
	ar_header(out, "/", symsz, 0);
	be32(out, nsym);
	for (uint32_t i = 0; i < n; i++)
		for (uint32_t k = 0; k < m[i].nsyms; k++)
			be32(out, at[i]);
	for (uint32_t i = 0; i < n; i++)
		for (uint32_t k = 0; k < m[i].nsyms; k++)
			dbuf_str(out, m[i].syms[k]);
	if (symsz & 1)
		dbuf_byte(out, '\n');
	if (longs.n) {
		ar_header(out, "//", longs.n, 0);
		for (uint32_t i = 0; i < longs.n; i++)
			dbuf_byte(out, longs.b[i]);
	}
	for (uint32_t i = 0; i < n; i++) {
		char name[32];
		if (lname[i] != UINT32_MAX)
			snprintf(name, sizeof name, "/%u", lname[i]);
		else
			snprintf(name, sizeof name, "%s/", m[i].name);
		ar_header(out, name, m[i].size, 1);
		for (uint32_t k = 0; k < m[i].size; k++)
			dbuf_byte(out, m[i].bytes[k]);
		if (m[i].size & 1)
			dbuf_byte(out, '\n');
	}
	return 0;
}
