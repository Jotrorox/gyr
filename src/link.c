/* The archive reader and relocation linker (docs/link.md): the readers of
 * `ar` archives and ELF32 relocatable objects, symbol resolution with the
 * archive walk, and the placement of sections in the three regions of a
 * Mote image. The relocations are link_reloc.c's, the dumps
 * link_dump.c's. Every read is bounds-checked and every table has a
 * limit: the input is any file. */

#include "link_impl.h"

#include "diag.h"
#include "sha256.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

void lk_error(struct link *L, const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	L->errors++;
	error_plain("%s", buf);
}

/* A reader's complaint: `NAME: what`, unless quiet. Always -1. */
static int bad(int quiet, const char *name, const char *fmt, ...)
#if defined(__GNUC__)
	__attribute__((format(printf, 3, 4)))
#endif
	;

static int bad(int quiet, const char *name, const char *fmt, ...)
{
	if (quiet)
		return -1;
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	error_plain("%s: %s", name, buf);
	return -1;
}

const char *link_region_name(int region)
{
	static const char *const names[] = {"flash", "data", "bss"};
	return region >= 0 && region < LINK__NREGIONS ? names[region] : "?";
}

uint8_t *lk_read_file(arena *a, const char *path, size_t *size)
{
	FILE *fp = fopen(path, "rb");
	if (!fp) {
		error_plain("cannot open '%s': %s", path, strerror(errno));
		return NULL;
	}
	long n = -1;
	if (fseek(fp, 0, SEEK_END) == 0)
		n = ftell(fp);
	if (n < 0 || fseek(fp, 0, SEEK_SET) != 0) {
		fclose(fp);
		error_plain("cannot read '%s'", path);
		return NULL;
	}
	if ((unsigned long)n > LINK_MAX_FILE) {
		fclose(fp);
		error_plain("%s: %ld bytes, more than the linker reads (LINK_MAX_FILE, %u)", path, n,
			    LINK_MAX_FILE);
		return NULL;
	}
	uint8_t *b = arena_alloc(a, (size_t)n + 1);
	size_t got = fread(b, 1, (size_t)n, fp);
	fclose(fp);
	if (got != (size_t)n) {
		error_plain("cannot read '%s'", path);
		return NULL;
	}
	*size = got;
	return b;
}

/* ---- archives (docs/link.md §2) -------------------------------------------- */

/* The decimal number in a header field of n bytes, padded with spaces:
 * 0, or -1 when it is none. */
static int ar_number(const uint8_t *p, unsigned n, uint32_t *out)
{
	uint64_t v = 0;
	unsigned i = 0;
	for (; i < n && p[i] >= '0' && p[i] <= '9'; i++) {
		v = v * 10 + (uint64_t)(p[i] - '0');
		if (v > UINT32_MAX)
			return -1;
	}
	if (i == 0)
		return -1;
	for (; i < n; i++)
		if (p[i] != ' ')
			return -1;
	*out = (uint32_t)v;
	return 0;
}

static int arsym_cmp(const void *x, const void *y)
{
	const struct lk_arsym *a = x, *b = y;
	int c = strcmp(a->name, b->name);
	if (c)
		return c;
	return a->member < b->member ? -1 : a->member > b->member;
}

/* An archive without a symbol table: every member's defined global
 * symbols, read from the members themselves. */
static void ar_scan_symbols(arena *a, struct lk_input *in)
{
	uint32_t n = 0, cap = 64;
	struct lk_arsym *v = arena_alloc(a, cap * sizeof *v);
	for (uint32_t m = 0; m < in->nmembers; m++) {
		struct lk_obj *o = lk_read_object(a, in->members[m].name, in->data + in->members[m].off,
						  in->members[m].size, 0, 1);
		for (uint32_t k = 1; o && k < o->nsyms; k++) {
			const struct lk_sym *s = &o->syms[k];
			if (s->bind == LK_STB_LOCAL || s->shndx == LK_SHN_UNDEF || !s->name[0])
				continue;
			if (n == cap) {
				struct lk_arsym *w = arena_alloc(a, 2 * (size_t)cap * sizeof *w);
				memcpy(w, v, n * sizeof *v);
				v = w;
				cap *= 2;
			}
			v[n++] = (struct lk_arsym){s->name, m};
		}
	}
	in->syms = v;
	in->nsyms = n;
}

int lk_read_archive(arena *a, struct lk_input *in, int quiet)
{
	const uint8_t *d = in->data;
	size_t size = in->size;
	if (size >= 8 && !memcmp(d, "!<thin>\n", 8))
		return bad(quiet, in->name, "a thin archive, which holds no members: not supported");
	if (size < 8 || memcmp(d, "!<arch>\n", 8))
		return bad(quiet, in->name, "not an archive");
	/* count the headers first, so that the table has its size */
	uint32_t count = 0;
	for (size_t pos = 8; size - pos >= 60;) {
		uint32_t len;
		if (d[pos + 58] != '`' || d[pos + 59] != '\n' || ar_number(d + pos + 48, 10, &len) != 0)
			return bad(quiet, in->name, "member header at offset %zu is malformed", pos);
		if (len > size - pos - 60)
			return bad(quiet, in->name, "member at offset %zu runs past the end of the archive", pos);
		if (++count > LINK_MAX_MEMBERS + 3)
			return bad(quiet, in->name, "more members than the linker reads (LINK_MAX_MEMBERS, %d)",
				   LINK_MAX_MEMBERS);
		pos += 60 + (size_t)len + (len & 1);
		if (pos > size)
			pos = size;
	}
	in->members = arena_alloc(a, ((size_t)count + 1) * sizeof *in->members);
	uint32_t *hdr_off = arena_alloc(a, ((size_t)count + 1) * sizeof *hdr_off);
	const uint8_t *longnames = NULL, *symtab = NULL;
	uint32_t longnames_len = 0, symtab_len = 0;
	for (size_t pos = 8; size - pos >= 60;) {
		const uint8_t *h = d + pos;
		uint32_t len = 0;
		ar_number(h + 48, 10, &len);
		const uint8_t *body = h + 60;
		uint32_t blen = len;
		size_t next = pos + 60 + (size_t)len + (len & 1);
		const char *name = NULL;
		if (!memcmp(h, "/               ", 16)) {
			if (!symtab) {
				symtab = body;
				symtab_len = len;
			}
		} else if (!memcmp(h, "//              ", 16)) {
			longnames = body;
			longnames_len = len;
		} else if (!memcmp(h, "/SYM64/         ", 16)) {
			return bad(quiet, in->name, "a 64-bit symbol table (/SYM64/): not supported");
		} else if (h[0] == '/' && h[1] >= '0' && h[1] <= '9') {
			/* GNU: /N, a name in the long-name table, ended by "/\n" */
			uint32_t at;
			if (ar_number(h + 1, 15, &at) != 0 || !longnames || at >= longnames_len)
				return bad(quiet, in->name, "member at offset %zu names a long name that is not "
					   "in the table", pos);
			uint32_t e = at;
			while (e < longnames_len && longnames[e] != '\n' && longnames[e] != 0)
				e++;
			if (e > at && longnames[e - 1] == '/')
				e--;
			if (e - at > LINK_MAX_NAME)
				return bad(quiet, in->name, "a member name longer than LINK_MAX_NAME (%d)",
					   LINK_MAX_NAME);
			name = arena_strndup(a, (const char *)longnames + at, e - at);
		} else if (!memcmp(h, "#1/", 3)) {
			/* BSD: the name's bytes come first in the body */
			uint32_t nlen;
			if (ar_number(h + 3, 13, &nlen) != 0 || nlen > len || nlen > LINK_MAX_NAME)
				return bad(quiet, in->name, "member at offset %zu has a malformed BSD name", pos);
			uint32_t e = 0;
			while (e < nlen && body[e])
				e++;
			name = arena_strndup(a, (const char *)body, e);
			body += nlen;
			blen -= nlen;
			if (!strncmp(name, "__.SYMDEF", 9))
				name = NULL;    /* BSD's symbol table: the members are scanned instead */
		} else {
			uint32_t e = 0;
			while (e < 16 && h[e] != '/')
				e++;
			if (e == 16)        /* BSD: padded with spaces, no '/' */
				while (e > 0 && h[e - 1] == ' ')
					e--;
			name = arena_strndup(a, (const char *)h, e);
			if (!strncmp(name, "__.SYMDEF", 9))
				name = NULL;
		}
		if (name) {
			if (in->nmembers == LINK_MAX_MEMBERS)
				return bad(quiet, in->name, "more members than the linker reads "
					   "(LINK_MAX_MEMBERS, %d)", LINK_MAX_MEMBERS);
			hdr_off[in->nmembers] = (uint32_t)pos;
			in->members[in->nmembers++] =
				(struct lk_member){name, (uint32_t)(body - d), blen, 0};
		}
		pos = next > size ? size : next;
	}
	if (!symtab) {
		ar_scan_symbols(a, in);
	} else {
		/* GNU/SysV: a big-endian count, that many header offsets, that many names */
		if (symtab_len < 4)
			return bad(quiet, in->name, "the archive's symbol table is truncated");
		uint32_t n = (uint32_t)symtab[0] << 24 | (uint32_t)symtab[1] << 16 | (uint32_t)symtab[2] << 8 |
			     symtab[3];
		if (n > (symtab_len - 4) / 4)
			return bad(quiet, in->name, "the archive's symbol table is truncated");
		if (n > LINK_MAX_GLOBALS)
			return bad(quiet, in->name, "more symbols in the archive's table than the linker "
				   "reads (LINK_MAX_GLOBALS, %u)", LINK_MAX_GLOBALS);
		in->syms = arena_alloc(a, ((size_t)n + 1) * sizeof *in->syms);
		const uint8_t *p = symtab + 4 + 4 * (size_t)n, *end = symtab + symtab_len;
		for (uint32_t k = 0; k < n; k++) {
			const uint8_t *o = symtab + 4 + 4 * (size_t)k;
			uint32_t at = (uint32_t)o[0] << 24 | (uint32_t)o[1] << 16 | (uint32_t)o[2] << 8 | o[3];
			const uint8_t *z = memchr(p, 0, (size_t)(end - p));
			if (!z)
				return bad(quiet, in->name, "the archive's symbol table is truncated");
			if (z - p > LINK_MAX_NAME)
				return bad(quiet, in->name, "a symbol name longer than LINK_MAX_NAME (%d)",
					   LINK_MAX_NAME);
			uint32_t lo = 0, hi = in->nmembers;
			while (lo < hi) {
				uint32_t mid = lo + (hi - lo) / 2;
				if (hdr_off[mid] < at)
					lo = mid + 1;
				else
					hi = mid;
			}
			if (lo == in->nmembers || hdr_off[lo] != at)
				return bad(quiet, in->name, "the archive's symbol table names offset %u for "
					   "'%s', where no member starts", at, (const char *)p);
			in->syms[in->nsyms++] = (struct lk_arsym){(const char *)p, lo};
			p = z + 1;
		}
		in->has_symtab = 1;
	}
	qsort(in->syms, in->nsyms, sizeof *in->syms, arsym_cmp);
	return 0;
}

/* ---- objects (docs/link.md §3) ---------------------------------------------- */

/* The NUL-terminated string at off of string table st, or NULL. */
static const char *str_at(const struct lk_sec *st, uint32_t off)
{
	if (!st->data || off >= st->size)
		return NULL;
	const uint8_t *z = memchr(st->data + off, 0, st->size - off);
	if (!z || (size_t)(z - (st->data + off)) > LINK_MAX_NAME)
		return NULL;
	return (const char *)st->data + off;
}

struct lk_obj *lk_read_object(arena *a, const char *name, const uint8_t *d, size_t size,
			      int machine, int quiet)
{
	if (size < 52 || memcmp(d, "\177ELF", 4)) {
		bad(quiet, name, "not an ELF file");
		return NULL;
	}
	if (d[4] != 1 || d[5] != 1) {
		bad(quiet, name, "not a 32-bit little-endian ELF file (class %u, data %u)", d[4], d[5]);
		return NULL;
	}
	if (lk_rd16(d + 16) != LK_ET_REL) {
		bad(quiet, name, "not a relocatable object (e_type %u): the linker reads what a compiler "
		    "makes with -c, not a linked file", lk_rd16(d + 16));
		return NULL;
	}
	struct lk_obj *o = arena_alloc(a, sizeof *o);
	o->name = name;
	o->data = d;
	o->size = size;
	o->machine = (uint16_t)lk_rd16(d + 18);
	o->eflags = lk_rd32(d + 36);
	if (machine && o->machine != machine) {
		bad(quiet, name, "an object for machine %u, not %s (%d)", o->machine,
		    machine == LK_EM_ARM ? "Arm" : "RISC-V", machine);
		return NULL;
	}
	uint32_t shoff = lk_rd32(d + 32), shentsize = lk_rd16(d + 46), shnum = lk_rd16(d + 48);
	uint32_t shstrndx = lk_rd16(d + 50);
	if (shnum == 0 || shnum >= LK_SHN_LORESERVE || shnum > LINK_MAX_SECTIONS) {
		bad(quiet, name, "%u sections: none, or more than the linker reads (LINK_MAX_SECTIONS, %d)",
		    shnum, LINK_MAX_SECTIONS);
		return NULL;
	}
	if (shentsize != 40 || shoff > size || (size - shoff) / 40 < shnum) {
		bad(quiet, name, "the section header table is malformed or runs past the end of the file");
		return NULL;
	}
	o->nsecs = shnum;
	o->secs = arena_alloc(a, (size_t)shnum * sizeof *o->secs);
	uint32_t nrel = 0;
	for (uint32_t k = 0; k < shnum; k++) {
		const uint8_t *h = d + shoff + 40 * (size_t)k;
		struct lk_sec *s = &o->secs[k];
		s->type = lk_rd32(h + 4);
		s->flags = lk_rd32(h + 8);
		uint32_t off = lk_rd32(h + 16);
		s->size = lk_rd32(h + 20);
		s->link = lk_rd32(h + 24);
		s->info = lk_rd32(h + 28);
		s->align = lk_rd32(h + 32);
		s->entsize = lk_rd32(h + 36);
		s->region = LK_DISCARD;
		s->name = "";
		if (k == 0)
			continue;
		if (s->type != LK_SHT_NOBITS) {
			if (off > size || s->size > size - off) {
				bad(quiet, name, "section %u runs past the end of the file", k);
				return NULL;
			}
			s->data = d + off;
		}
		if (s->align == 0)
			s->align = 1;
		if ((s->align & (s->align - 1)) || s->align > LINK_MAX_ALIGN) {
			bad(quiet, name, "section %u is aligned to %u bytes: not a power of two, or more "
			    "than LINK_MAX_ALIGN (%d)", k, s->align, LINK_MAX_ALIGN);
			return NULL;
		}
		if (s->size > LINK_MAX_REGION) {
			bad(quiet, name, "section %u has %u bytes, more than a region holds "
			    "(LINK_MAX_REGION, %u)", k, s->size, LINK_MAX_REGION);
			return NULL;
		}
	}
	if (shstrndx >= shnum || o->secs[shstrndx].type != LK_SHT_STRTAB) {
		bad(quiet, name, "no section name table (e_shstrndx %u)", shstrndx);
		return NULL;
	}
	for (uint32_t k = 1; k < shnum; k++) {
		struct lk_sec *s = &o->secs[k];
		const char *n = str_at(&o->secs[shstrndx], lk_rd32(d + shoff + 40 * (size_t)k));
		if (!n) {
			bad(quiet, name, "section %u has a name outside the name table, or longer than "
			    "LINK_MAX_NAME (%d)", k, LINK_MAX_NAME);
			return NULL;
		}
		s->name = n;
		if (s->type == LK_SHT_SYMTAB) {
			if (o->symtab) {
				bad(quiet, name, "two symbol tables");
				return NULL;
			}
			o->symtab = k;
		}
		if (s->type == LK_SHT_SYMTAB_SHNDX) {
			bad(quiet, name, "an extended section index table (SHT_SYMTAB_SHNDX): more sections "
			    "than the linker reads");
			return NULL;
		}
		if (s->type == LK_SHT_REL || s->type == LK_SHT_RELA) {
			uint32_t es = s->type == LK_SHT_REL ? 8 : 12;
			if (s->entsize != es || s->size % es) {
				bad(quiet, name, "relocation section %s has entries of %u bytes, not %u", s->name,
				    s->entsize, es);
				return NULL;
			}
			if (s->size / es > LINK_MAX_RELOCS - nrel) {
				bad(quiet, name, "more relocations than the linker reads (LINK_MAX_RELOCS, %u)",
				    LINK_MAX_RELOCS);
				return NULL;
			}
			nrel += s->size / es;
		}
	}
	if (o->symtab) {
		const struct lk_sec *t = &o->secs[o->symtab];
		if (t->entsize != 16 || t->size % 16 || t->link >= shnum ||
		    o->secs[t->link].type != LK_SHT_STRTAB) {
			bad(quiet, name, "the symbol table is malformed");
			return NULL;
		}
		if (t->size / 16 > LINK_MAX_SYMBOLS) {
			bad(quiet, name, "more symbols than the linker reads (LINK_MAX_SYMBOLS, %u)",
			    LINK_MAX_SYMBOLS);
			return NULL;
		}
		o->nsyms = t->size / 16;
		o->syms = arena_alloc(a, ((size_t)o->nsyms + 1) * sizeof *o->syms);
		for (uint32_t k = 0; k < o->nsyms; k++) {
			const uint8_t *e = t->data + 16 * (size_t)k;
			struct lk_sym *s = &o->syms[k];
			s->name = str_at(&o->secs[t->link], lk_rd32(e));
			s->value = lk_rd32(e + 4);
			s->size = lk_rd32(e + 8);
			s->bind = e[12] >> 4;
			s->type = e[12] & 15;
			s->shndx = (uint16_t)lk_rd16(e + 14);
			if (!s->name) {
				bad(quiet, name, "symbol %u has a name outside the string table, or longer than "
				    "LINK_MAX_NAME (%d)", k, LINK_MAX_NAME);
				return NULL;
			}
			if (s->shndx >= shnum && s->shndx != LK_SHN_ABS && s->shndx != LK_SHN_COMMON) {
				bad(quiet, name, "symbol %u ('%s') is in section %u, which the object does not "
				    "have", k, s->name, s->shndx);
				return NULL;
			}
			if (s->bind > LK_STB_WEAK) {
				bad(quiet, name, "symbol %u ('%s') has binding %u, which the linker does not "
				    "know", k, s->name, s->bind);
				return NULL;
			}
			if (s->shndx && s->shndx < shnum && s->type != LK_STT_SECTION &&
			    (s->value & ~1u) > o->secs[s->shndx].size) {
				bad(quiet, name, "symbol %u ('%s') lies outside its section %s", k, s->name,
				    o->secs[s->shndx].name);
				return NULL;
			}
		}
	}
	struct lk_rel *unsorted = arena_alloc(a, ((size_t)nrel + 1) * sizeof *unsorted);
	o->rels = unsorted;
	for (uint32_t k = 1; k < shnum; k++) {
		const struct lk_sec *s = &o->secs[k];
		if (s->type != LK_SHT_REL && s->type != LK_SHT_RELA)
			continue;
		uint32_t es = s->type == LK_SHT_REL ? 8 : 12;
		if (s->info == 0 || s->info >= shnum || s->link != o->symtab || !o->symtab) {
			bad(quiet, name, "relocation section %s names section %u or symbol table %u, which "
			    "the object does not have", s->name, s->info, s->link);
			return NULL;
		}
		for (uint32_t i = 0; i < s->size / es; i++) {
			const uint8_t *e = s->data + (size_t)es * i;
			struct lk_rel *r = &o->rels[o->nrels++];
			uint32_t info = lk_rd32(e + 4);
			r->sec = s->info;
			r->off = lk_rd32(e);
			r->sym = info >> 8;
			r->type = (uint8_t)info;
			r->rela = es == 12;
			r->addend = es == 12 ? (int32_t)lk_rd32(e + 8) : 0;
			if (r->sym >= o->nsyms) {
				bad(quiet, name, "%s: relocation %u names symbol %u, which the object does not "
				    "have", s->name, i, r->sym);
				return NULL;
			}
			if (r->off > o->secs[r->sec].size) {
				bad(quiet, name, "%s: relocation %u is at offset 0x%x, outside %s", s->name, i,
				    r->off, o->secs[r->sec].name);
				return NULL;
			}
		}
	}
	/* by section, in the file's order within one (a counting sort) */
	for (uint32_t i = 0; i < o->nrels; i++)
		o->secs[unsorted[i].sec].nrel++;
	for (uint32_t k = 1, at = 0; k < shnum; k++) {
		o->secs[k].rel0 = at;
		at += o->secs[k].nrel;
		o->secs[k].nrel = 0;
	}
	o->rels = arena_alloc(a, ((size_t)nrel + 1) * sizeof *o->rels);
	for (uint32_t i = 0; i < o->nrels; i++) {
		struct lk_sec *s = &o->secs[unsorted[i].sec];
		o->rels[s->rel0 + s->nrel++] = unsorted[i];
	}
	return o;
}

/* ---- symbols ----------------------------------------------------------------- */

static uint32_t hash_name(const char *s)
{
	uint32_t h = 2166136261u;
	for (; *s; s++)
		h = (h ^ (uint8_t)*s) * 16777619u;
	return h;
}

struct lk_global *lk_global(struct link *L, const char *name, int make)
{
	uint32_t h = hash_name(name) % LK_HASH;
	for (struct lk_global *g = L->hash[h]; g; g = g->next)
		if (!strcmp(g->name, name))
			return g;
	if (!make)
		return NULL;
	if (L->nglobals == LINK_MAX_GLOBALS) {
		if (!L->errors)
			lk_error(L, "more global symbols than the linker holds (LINK_MAX_GLOBALS, %u)",
				 LINK_MAX_GLOBALS);
		return NULL;
	}
	if (L->nglobals == L->capglobals) {
		uint32_t cap = L->capglobals ? 2 * L->capglobals : 256;
		struct lk_global **v = arena_alloc(L->a, (size_t)cap * sizeof *v);
		if (L->nglobals)
			memcpy(v, L->globals, L->nglobals * sizeof *v);
		L->globals = v;
		L->capglobals = cap;
	}
	struct lk_global *g = arena_alloc(L->a, sizeof *g);
	g->name = name;
	g->next = L->hash[h];
	L->hash[h] = g;
	L->globals[L->nglobals++] = g;
	return g;
}

struct link *link_new(arena *a, int isa, int sub)
{
	struct link *L = arena_alloc(a, sizeof *L);
	L->a = a;
	L->isa = (uint8_t)isa;
	L->rve = (uint8_t)(isa == LINK_RV32 && sub);
	L->thumb2 = (uint8_t)(isa == LINK_THUMB && sub);
	for (int r = 0; r < LINK__NREGIONS; r++)
		L->align[r] = 1;
	return L;
}

void link_ram_sections(struct link *L, const char *pattern)
{
	if (L->nram_pat < sizeof L->ram_pat / sizeof L->ram_pat[0])
		L->ram_pat[L->nram_pat++] = pattern;
	else
		lk_error(L, "more than %zu [c] ram_sections patterns", sizeof L->ram_pat / sizeof L->ram_pat[0]);
}

int link_add_mem(struct link *L, const char *name, const uint8_t *data, size_t size)
{
	if (L->nin == LINK_MAX_INPUTS) {
		lk_error(L, "%s: more archives and objects than the linker takes (LINK_MAX_INPUTS, %d)",
			 name, LINK_MAX_INPUTS);
		return -1;
	}
	struct lk_input *in = &L->in[L->nin];
	memset(in, 0, sizeof *in);
	in->name = name;
	in->data = data;
	in->size = size;
	sha256(data, size, in->sha);
	if (size >= 8 && (!memcmp(data, "!<arch>\n", 8) || !memcmp(data, "!<thin>\n", 8))) {
		in->archive = 1;
		if (lk_read_archive(L->a, in, 0) != 0) {
			L->errors++;
			return -1;
		}
	} else if (size < 4 || memcmp(data, "\177ELF", 4)) {
		lk_error(L, "%s: neither an archive nor an ELF object", name);
		return -1;
	}
	L->nin++;
	return 0;
}

int link_add_file(struct link *L, const char *path)
{
	size_t size = 0;
	uint8_t *b = lk_read_file(L->a, path, &size);
	if (!b) {
		L->errors++;
		return -1;
	}
	/* the name without its directories: what a message and the map show */
	const char *base = strrchr(path, '/');
	return link_add_mem(L, arena_strndup(L->a, base ? base + 1 : path, strlen(base ? base + 1 : path)),
			    b, size);
}

/* ---- symbol files (docs/link.md §11) ------------------------------------------- */

struct symtok {
	const char *s;
	size_t i, n;
	uint32_t line;
};

/* Past blanks, newlines and comments: 0, or -1 at an unterminated comment. */
static int sym_ws(struct symtok *t)
{
	for (;;) {
		while (t->i < t->n && (t->s[t->i] == ' ' || t->s[t->i] == '\t' || t->s[t->i] == '\r' ||
				       t->s[t->i] == '\n'))
			t->line += t->s[t->i++] == '\n';
		if (t->i + 1 < t->n && t->s[t->i] == '/' && t->s[t->i + 1] == '*') {
			size_t k = t->i + 2;
			while (k + 1 < t->n && !(t->s[k] == '*' && t->s[k + 1] == '/'))
				t->line += t->s[k++] == '\n';
			if (k + 1 >= t->n)
				return -1;
			t->i = k + 2;
			continue;
		}
		if (t->i + 1 < t->n && t->s[t->i] == '/' && t->s[t->i + 1] == '/') {
			while (t->i < t->n && t->s[t->i] != '\n')
				t->i++;   /* a C++ comment: Espressif's scripts go through cpp */
			continue;
		}
		return 0;
	}
}

static int sym_ident_char(char c, int first)
{
	return c == '_' || c == '.' || c == '$' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
	       (!first && c >= '0' && c <= '9');
}

/* An identifier at t->i: its length (0: none). */
static size_t sym_ident(struct symtok *t)
{
	size_t k = t->i;
	if (k < t->n && sym_ident_char(t->s[k], 1))
		for (k++; k < t->n && sym_ident_char(t->s[k], 0); k++)
			;
	return k - t->i;
}

static int sym_punct(struct symtok *t, char c)
{
	if (sym_ws(t) != 0 || t->i >= t->n || t->s[t->i] != c)
		return -1;
	t->i++;
	return 0;
}

/* Reads the definitions of a symbol file into the link's globals: the
 * statements `NAME = VALUE;` and `PROVIDE(NAME = VALUE);`, VALUE a
 * number or a name another definition gives, with C comments between. */
static int read_symbols(struct link *L, struct lk_input *in)
{
	struct symtok t = {(const char *)in->data, 0, in->size, 1};
	for (;;) {
		if (sym_ws(&t) != 0) {
			lk_error(L, "%s:%u: a comment that does not end", in->name, t.line);
			return -1;
		}
		if (t.i >= t.n)
			return 0;
		uint32_t line = t.line;
		size_t n = sym_ident(&t);
		int provide = 0;
		if ((n == 7 && !memcmp(t.s + t.i, "PROVIDE", 7)) ||
		    (n == 14 && !memcmp(t.s + t.i, "PROVIDE_HIDDEN", 14))) {
			t.i += n;
			if (sym_punct(&t, '(') != 0)
				goto bad;
			provide = 1;
			sym_ws(&t);
			n = sym_ident(&t);
		}
		if (n == 0 || n >= LINK_MAX_NAME)
			goto bad;
		const char *name = arena_strndup(L->a, t.s + t.i, n);
		t.i += n;
		if (sym_punct(&t, '=') != 0)
			goto bad;
		sym_ws(&t);
		const char *alias = NULL;
		uint64_t v = 0;
		size_t m = sym_ident(&t);
		if (m) {
			if (m >= LINK_MAX_NAME)
				goto bad;
			alias = arena_strndup(L->a, t.s + t.i, m);
			t.i += m;
		} else {
			size_t a0 = t.i;
			int hex = t.i + 1 < t.n && t.s[t.i] == '0' && (t.s[t.i + 1] == 'x' || t.s[t.i + 1] == 'X');
			if (hex)
				t.i += 2;
			for (; t.i < t.n; t.i++) {
				char c = t.s[t.i];
				int d = c >= '0' && c <= '9' ? c - '0'
					: hex && c >= 'a' && c <= 'f' ? c - 'a' + 10
					: hex && c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
				if (d < 0)
					break;
				v = v * (hex ? 16 : 10) + (uint64_t)d;
				if (v > UINT32_MAX) {
					lk_error(L, "%s:%u: the value of '%s' does not fit in 32 bits", in->name, line,
						 name);
					return -1;
				}
			}
			if (t.i == a0 + (hex ? 2u : 0u))
				goto bad;
		}
		if (provide && sym_punct(&t, ')') != 0)
			goto bad;
		if (sym_punct(&t, ';') != 0)
			goto bad;
		struct lk_global *g = lk_global(L, name, 1);
		if (!g)
			return -1;
		/* a later definition replaces an earlier one, as a later assignment does */
		g->rom = 1;
		g->rom_set = 0;
		g->rom_provide = (uint8_t)provide;
		g->rom_file = in->name;
		g->rom_alias = alias;
		g->rom_addr = (uint32_t)v;
		in->ndefs++;
		continue;
bad:
		lk_error(L, "%s:%u: a symbol file holds NAME = ADDRESS; and PROVIDE(NAME = ADDRESS); "
			 "statements only (docs/link.md §11)", in->name, t.line);
		return -1;
	}
}

int link_add_symbols_mem(struct link *L, const char *name, const uint8_t *data, size_t size)
{
	if (L->nin == LINK_MAX_INPUTS) {
		lk_error(L, "%s: more archives, objects and symbol files than the linker takes "
			 "(LINK_MAX_INPUTS, %d)", name, LINK_MAX_INPUTS);
		return -1;
	}
	struct lk_input *in = &L->in[L->nin];
	memset(in, 0, sizeof *in);
	in->name = name;
	in->data = data;
	in->size = size;
	in->symbols = 1;
	sha256(data, size, in->sha);
	if (read_symbols(L, in) != 0)
		return -1;
	L->nin++;
	return 0;
}

int link_add_symbols(struct link *L, const char *path)
{
	size_t size = 0;
	uint8_t *b = lk_read_file(L->a, path, &size);
	if (!b) {
		L->errors++;
		return -1;
	}
	const char *base = strrchr(path, '/');
	return link_add_symbols_mem(L, arena_strndup(L->a, base ? base + 1 : path,
						     strlen(base ? base + 1 : path)), b, size);
}

/* The value of a symbol file's definition, through its aliases: 0, or -1
 * when an alias names nothing a symbol file defines (or goes round). */
static int rom_value(struct link *L, struct lk_global *g, uint32_t *v)
{
	for (int hops = 0; hops < 64; hops++) {
		if (!g || !g->rom)
			return -1;
		if (!g->rom_alias) {
			*v = g->rom_addr;
			return 0;
		}
		g = lk_global(L, g->rom_alias, 0);
	}
	return -1;
}

/* The symbol files' definitions as the archive walk sees them: an
 * assignment defines its symbol before any object is read (so no member
 * is pulled in for it, and an object's definition of it is ignored, as
 * ld's linker scripts have it); a PROVIDE is kept for after the walk. */
static void apply_symbols(struct link *L, int after_walk)
{
	for (uint32_t i = 0; i < L->nglobals; i++) {
		struct lk_global *g = L->globals[i];
		if (!g->rom || g->rom_set || g->state == LG_PROVIDED)
			continue;
		if (after_walk ? g->state != LG_UNDEF : g->rom_provide)
			continue;
		uint32_t v;
		if (rom_value(L, g, &v) != 0)
			continue;       /* an alias of nothing: undefined, listed if wanted */
		g->state = LG_ABS;
		g->addr = v;
		g->rom_set = 1;
	}
}

void link_heap(struct link *L, uint32_t size)
{
	L->heap_size = size;
}

uint32_t link_heap_size(const struct link *L, uint32_t *addr)
{
	const struct lk_global *g = lk_global((struct link *)L, LINK_HEAP_SYM, 0);
	if (addr)
		*addr = g && g->heap && L->placed ? g->addr : 0;
	return L->heap_size;
}

void link_want(struct link *L, const char *name, const char *who)
{
	struct lk_global *g = lk_global(L, name, 1);
	if (!g)
		return;
	g->strong_ref = 1;
	if (!g->who)
		g->who = who;
}

void link_provide(struct link *L, const char *name)
{
	struct lk_global *g = lk_global(L, name, 1);
	if (g)
		g->state = LG_PROVIDED;
}

static int matches(const char *pat, const char *name)
{
	size_t n = strlen(pat);
	if (n && pat[n - 1] == '*')
		return !strncmp(pat, name, n - 1);
	return !strcmp(pat, name);
}

static int starts(const char *s, const char *prefix)
{
	return !strncmp(s, prefix, strlen(prefix));
}

/* Where each section of o goes (docs/link.md §4). */
static void classify(struct link *L, struct lk_obj *o)
{
	for (uint32_t k = 1; k < o->nsecs; k++) {
		struct lk_sec *s = &o->secs[k];
		if (s->dropped || !(s->flags & LK_SHF_ALLOC))
			continue;
		if (s->type == LK_SHT_ARM_EXIDX || starts(s->name, ".ARM.exidx") ||
		    starts(s->name, ".ARM.extab") || starts(s->name, ".eh_frame"))
			continue;       /* unwind tables: nothing in a Mote image unwinds */
		if (s->type != LK_SHT_PROGBITS && s->type != LK_SHT_NOBITS &&
		    s->type != LK_SHT_INIT_ARRAY && s->type != LK_SHT_FINI_ARRAY &&
		    s->type != LK_SHT_PREINIT_ARRAY)
			continue;       /* notes, attributes: not part of the program */
		if (s->size == 0)
			continue;
		if (s->flags & LK_SHF_TLS) {
			lk_error(L, "%s: section %s is thread-local storage, which a Mote image does not "
				 "have", o->name, s->name);
			continue;
		}
		if (s->type == LK_SHT_INIT_ARRAY || s->type == LK_SHT_FINI_ARRAY ||
		    s->type == LK_SHT_PREINIT_ARRAY || starts(s->name, ".ctors") ||
		    starts(s->name, ".dtors") || !strcmp(s->name, ".init") || !strcmp(s->name, ".fini")) {
			lk_error(L, "%s: section %s holds constructors or destructors, which nothing in a "
				 "Mote image runs (docs/link.md §4)", o->name, s->name);
			continue;
		}
		if (s->type == LK_SHT_NOBITS)
			s->region = LINK_BSS;
		else if (s->flags & LK_SHF_WRITE)
			s->region = LINK_DATA;
		else
			s->region = LINK_FLASH;
		for (uint32_t i = 0; i < L->nram_pat && s->region == LINK_FLASH; i++)
			if (matches(L->ram_pat[i], s->name))
				s->region = LINK_DATA;
	}
}

static void wanted_by(struct lk_global *g, struct lk_obj *o)
{
	if (g->nwant < LINK_MAX_WANTERS)
		g->want[g->nwant] = o;
	g->nwant++;
}

/* Reads one object and enters its symbols (docs/link.md §5). */
static int add_object(struct link *L, const char *name, const uint8_t *data, size_t size)
{
	if (L->nobjs == LINK_MAX_OBJECTS) {
		lk_error(L, "%s: more objects than the linker links (LINK_MAX_OBJECTS, %d)", name,
			 LINK_MAX_OBJECTS);
		return -1;
	}
	struct lk_obj *o = lk_read_object(L->a, name, data, size,
					  L->isa == LINK_THUMB ? LK_EM_ARM : LK_EM_RISCV, 0);
	if (!o) {
		L->errors++;
		return -1;
	}
	if (L->isa == LINK_RV32) {
		if (o->eflags & LK_EF_RISCV_FLOAT_ABI) {
			lk_error(L, "%s: built for a hard-float ABI (ilp32f or ilp32d); a Mote image calls C "
				 "by ilp32 or ilp32e, with f32 in the integer registers (docs/cabi.md §5)", name);
			return -1;
		}
		if (!(o->eflags & LK_EF_RISCV_RVE) != !L->rve) {
			lk_error(L, "%s: built for %s, and the part is %s", name,
				 o->eflags & LK_EF_RISCV_RVE ? "RV32E (ilp32e)" : "RV32I (ilp32)",
				 L->rve ? "RV32E" : "RV32I");
			return -1;
		}
	}
	if (L->nobjs == L->capobjs) {
		uint32_t cap = L->capobjs ? 2 * L->capobjs : 16;
		struct lk_obj **v = arena_alloc(L->a, (size_t)cap * sizeof *v);
		if (L->nobjs)
			memcpy(v, L->objs, L->nobjs * sizeof *v);
		L->objs = v;
		L->capobjs = cap;
	}
	L->objs[L->nobjs++] = o;
	/* COMDAT groups: the first of a signature is linked, the others' sections dropped */
	for (uint32_t k = 1; k < o->nsecs; k++) {
		const struct lk_sec *s = &o->secs[k];
		if (s->type != LK_SHT_GROUP)
			continue;
		if (s->size < 4 || s->size % 4 || s->link != o->symtab || s->info >= o->nsyms) {
			lk_error(L, "%s: section group %s is malformed", name, s->name);
			return -1;
		}
		if (!(lk_rd32(s->data) & LK_GRP_COMDAT))
			continue;
		const struct lk_sym *sig = &o->syms[s->info];
		const char *sn = sig->name[0] ? sig->name
				: sig->shndx && sig->shndx < o->nsecs ? o->secs[sig->shndx].name : s->name;
		struct lk_global *g = lk_global(L, sn, 1);
		if (!g)
			return -1;
		int dup = g->comdat;
		g->comdat = 1;
		for (uint32_t i = 4; i < s->size; i += 4) {
			uint32_t m = lk_rd32(s->data + i);
			if (m == 0 || m >= o->nsecs) {
				lk_error(L, "%s: section group %s names section %u, which the object does not "
					 "have", name, s->name, m);
				return -1;
			}
			if (dup)
				o->secs[m].dropped = 1;
		}
	}
	classify(L, o);
	if (L->isa == LINK_RV32 && lk_riscv_align(L, o) != 0)
		return -1;
	for (uint32_t k = 1; k < o->nsyms; k++) {
		struct lk_sym *s = &o->syms[k];
		if (s->bind == LK_STB_LOCAL)
			continue;
		struct lk_global *g = lk_global(L, s->name, 1);
		if (!g)
			return -1;
		s->g = g;
		int dropped = s->shndx && s->shndx < o->nsecs && o->secs[s->shndx].dropped;
		if (s->shndx == LK_SHN_UNDEF || dropped) {
			if (s->bind == LK_STB_GLOBAL || dropped)
				g->strong_ref = 1;
			wanted_by(g, o);
		} else if (s->shndx == LK_SHN_COMMON) {
			if (s->value == 0 || (s->value & (s->value - 1)) || s->value > LINK_MAX_ALIGN) {
				lk_error(L, "%s: common symbol '%s' is aligned to %u bytes: not a power of two, "
					 "or more than LINK_MAX_ALIGN (%d)", name, s->name, s->value, LINK_MAX_ALIGN);
				return -1;
			}
			if (g->state == LG_PROVIDED) {
				lk_error(L, "%s: '%s' is a #[c_callback] function of the Mote image and a "
					 "common symbol here", name, s->name);
			} else if (g->state == LG_ABS) {
				/* a symbol file's assignment wins */
			} else if (g->state == LG_UNDEF || g->state == LG_COMMON ||
				   (g->state == LG_DEF && g->weak)) {
				if (g->state != LG_COMMON)
					g->size = g->align = 0;
				g->state = LG_COMMON;
				if (s->size > g->size)
					g->size = s->size;
				if (s->value > g->align)
					g->align = s->value;
			}
		} else if (g->state == LG_PROVIDED) {
			if (s->bind == LK_STB_GLOBAL)
				lk_error(L, "%s: '%s' is defined here and by a #[c_callback] function of the "
					 "Mote image", name, s->name);
		} else if (g->state == LG_ABS) {
			/* a symbol file's assignment wins (docs/link.md §11); the map
			 * says whose definition it replaced */
			if (!g->obj)
				g->obj = o;
		} else if (s->bind == LK_STB_WEAK) {
			if (g->state == LG_UNDEF) {
				g->state = LG_DEF;
				g->weak = 1;
				g->obj = o;
				g->sym = k;
			}
		} else if (g->state == LG_DEF && !g->weak) {
			lk_error(L, "%s: '%s' is defined twice: here and in %s", name, s->name, g->obj->name);
		} else {
			g->state = LG_DEF;
			g->weak = 0;
			g->obj = o;
			g->sym = k;
		}
	}
	return 0;
}

static const struct lk_arsym *ar_find(const struct lk_input *in, const char *name)
{
	uint32_t lo = 0, hi = in->nsyms;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (strcmp(in->syms[mid].name, name) < 0)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < in->nsyms && !strcmp(in->syms[lo].name, name) ? &in->syms[lo] : NULL;
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return (v + a - 1) & ~(a - 1);
}

static int name_cmp(const void *x, const void *y)
{
	const struct lk_global *const *a = x, *const *b = y;
	return strcmp((*a)->name, (*b)->name);
}

/* The unresolved symbols, all of them in one error, each with what wants
 * it (docs/link.md §5). */
static void report_unresolved(struct link *L)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < L->nglobals; i++)
		n += L->globals[i]->state == LG_UNDEF && L->globals[i]->strong_ref;
	if (!n)
		return;
	struct lk_global **v = arena_alloc(L->a, (size_t)n * sizeof *v);
	n = 0;
	for (uint32_t i = 0; i < L->nglobals; i++)
		if (L->globals[i]->state == LG_UNDEF && L->globals[i]->strong_ref)
			v[n++] = L->globals[i];
	qsort(v, n, sizeof *v, name_cmp);
	uint32_t shown = n < LINK_MAX_UNRESOLVED ? n : LINK_MAX_UNRESOLVED;
	size_t cap = 256 + (size_t)shown * (LINK_MAX_NAME + 64 + LINK_MAX_WANTERS * 300u), len = 0;
	char *buf = arena_alloc(L->a, cap);
	len += (size_t)snprintf(buf + len, cap - len, "%u undefined symbol%s in the C objects linked:", n,
				n == 1 ? "" : "s");
	for (uint32_t i = 0; i < shown && len < cap; i++) {
		const struct lk_global *g = v[i];
		len += (size_t)snprintf(buf + len, cap - len, "\n  %s: wanted by ", g->name);
		const char *sep = "";
		if (g->who && len < cap) {
			len += (size_t)snprintf(buf + len, cap - len, "%s", g->who);
			sep = ", ";
		}
		for (uint32_t k = 0; k < g->nwant && k < LINK_MAX_WANTERS && len < cap; k++) {
			len += (size_t)snprintf(buf + len, cap - len, "%s%.256s", sep, g->want[k]->name);
			sep = ", ";
		}
		if (g->nwant > LINK_MAX_WANTERS && len < cap)
			len += (size_t)snprintf(buf + len, cap - len, " and %u more",
						g->nwant - LINK_MAX_WANTERS);
	}
	if (n > shown && len < cap)
		snprintf(buf + len, cap - len, "\n  and %u more (LINK_MAX_UNRESOLVED, %d, are listed)",
			 n - shown, LINK_MAX_UNRESOLVED);
	L->errors++;
	error_plain("%s", buf);
}

int link_resolve(struct link *L)
{
	if (L->errors)
		return -1;
	apply_symbols(L, 0);
	/* the objects named, whole, in the order given */
	for (uint32_t i = 0; i < L->nin; i++)
		if (!L->in[i].archive && !L->in[i].symbols)
			add_object(L, L->in[i].name, L->in[i].data, L->in[i].size);
	/* the archive walk, to a fixed point over all the archives: a member is
	 * linked when it defines a symbol something linked references and
	 * nothing linked defines */
	for (int changed = 1; changed && !L->errors;) {
		changed = 0;
		for (uint32_t i = 0; i < L->nin && !L->errors; i++) {
			struct lk_input *in = &L->in[i];
			if (!in->archive)
				continue;   /* an object, or a symbol file */
			for (uint32_t k = 0; k < L->nglobals && !L->errors; k++) {
				const struct lk_global *g = L->globals[k];
				if (g->state != LG_UNDEF || !g->strong_ref)
					continue;
				const struct lk_arsym *s = ar_find(in, g->name);
				if (!s || in->members[s->member].loaded)
					continue;
				struct lk_member *m = &in->members[s->member];
				m->loaded = 1;
				size_t nl = strlen(in->name) + strlen(m->name) + 3;
				char *nm = arena_alloc(L->a, nl);
				snprintf(nm, nl, "%s(%s)", in->name, m->name);
				add_object(L, nm, in->data + m->off, m->size);
				changed = 1;
			}
		}
	}
	if (L->errors)
		return -1;
	apply_symbols(L, 1);
	if (L->heap_size) {
		/* the [c] blob_heap: a common symbol of its own (docs/link.md §12) */
		struct lk_global *g = lk_global(L, LINK_HEAP_SYM, 1);
		struct lk_global *e = lk_global(L, LINK_HEAP_SIZE_SYM, 1);
		if (!g || !e)
			return -1;
		if (g->state != LG_UNDEF || e->state != LG_UNDEF) {
			lk_error(L, "'%s' is a symbol of the [c] blob_heap, and something else in the link "
				 "defines it too",
				 g->state != LG_UNDEF ? LINK_HEAP_SYM : LINK_HEAP_SIZE_SYM);
			return -1;
		}
		g->state = LG_COMMON;
		g->heap = 1;
		g->size = L->heap_size;
		g->align = 16;
		e->state = LG_ABS;
		e->addr = L->heap_size;
	}
	report_unresolved(L);
	for (uint32_t i = 0; i < L->nobjs; i++) {
		struct lk_obj *o = L->objs[i];
		for (uint32_t k = 1; k < o->nsecs; k++) {
			struct lk_sec *s = &o->secs[k];
			if (s->region == LK_DISCARD)
				continue;
			int r = s->region;
			s->off = align_up(L->size[r], s->align);
			if (s->align > L->align[r])
				L->align[r] = s->align;
			if (s->off > LINK_MAX_REGION || s->size > LINK_MAX_REGION - s->off) {
				lk_error(L, "%s: section %s does not fit: the %s region would pass "
					 "LINK_MAX_REGION (%u bytes)", o->name, s->name, link_region_name(r),
					 LINK_MAX_REGION);
				return -1;
			}
			L->size[r] = s->off + s->size;
		}
	}
	/* common symbols, after every .bss, in the order first seen */
	for (uint32_t i = 0; i < L->nglobals; i++) {
		struct lk_global *g = L->globals[i];
		if (g->state != LG_COMMON)
			continue;
		g->addr = align_up(L->size[LINK_BSS], g->align);
		if (g->align > L->align[LINK_BSS])
			L->align[LINK_BSS] = g->align;
		if (g->addr > LINK_MAX_REGION || g->size > LINK_MAX_REGION - g->addr) {
			lk_error(L, "common symbol '%s' does not fit: the bss region would pass "
				 "LINK_MAX_REGION (%u bytes)", g->name, LINK_MAX_REGION);
			return -1;
		}
		L->size[LINK_BSS] = g->addr + g->size;
	}
	if (L->errors)
		return -1;
	L->resolved = 1;
	return 0;
}

uint32_t link_size(const struct link *L, int region)
{
	return L->size[region];
}

uint32_t link_align(const struct link *L, int region)
{
	return L->align[region];
}

int link_place(struct link *L, const uint32_t base[LINK__NREGIONS])
{
	if (!L->resolved || L->errors)
		return -1;
	for (int r = 0; r < LINK__NREGIONS; r++) {
		if (L->size[r] && (base[r] & (L->align[r] - 1))) {
			lk_error(L, "the %s region of the C objects is placed at 0x%08x, not a multiple of "
				 "its alignment %u", link_region_name(r), base[r], L->align[r]);
			return -1;
		}
		if (L->size[r] && base[r] > UINT32_MAX - L->size[r]) {
			lk_error(L, "the %s region of the C objects does not fit below 4 GiB at 0x%08x",
				 link_region_name(r), base[r]);
			return -1;
		}
		L->base[r] = base[r];
	}
	for (uint32_t i = 0; i < L->nobjs; i++)
		for (uint32_t k = 1; k < L->objs[i]->nsecs; k++) {
			struct lk_sec *s = &L->objs[i]->secs[k];
			if (s->region != LK_DISCARD)
				s->addr = L->base[s->region] + s->off;
		}
	for (uint32_t i = 0; i < L->nglobals; i++)
		if (L->globals[i]->state == LG_COMMON && !L->placed)
			L->globals[i]->addr += L->base[LINK_BSS];
	L->placed = 1;
	return 0;
}

int link_define(struct link *L, const char *name, uint32_t addr, int thumb)
{
	struct lk_global *g = lk_global(L, name, 0);
	if (!g || g->state != LG_PROVIDED) {
		lk_error(L, "'%s' is given an address without having been provided (link_provide)", name);
		return -1;
	}
	g->addr = addr & ~(thumb ? UINT32_C(1) : 0);
	g->thumb = thumb != 0;
	g->defined = 1;
	return 0;
}

int lk_sym_value(struct link *L, struct lk_obj *o, uint32_t k, uint32_t *addr, int *thumb, int *weak)
{
	const struct lk_sym *s = &o->syms[k];
	*thumb = 0;
	*weak = 0;
	const struct lk_global *g = s->g;
	if (g && g->state == LG_DEF) {
		o = g->obj;
		s = &o->syms[g->sym];
	} else if (g && g->state == LG_COMMON) {
		*addr = g->addr;
		return 0;
	} else if (g && g->state == LG_ABS) {
		*addr = g->addr;
		if (L->isa == LINK_THUMB) {
			*thumb = (int)(g->addr & 1);
			*addr &= ~1u;
		}
		return 0;
	} else if (g && g->state == LG_PROVIDED) {
		if (!g->defined) {
			lk_error(L, "'%s' is provided by the Mote image, which gave it no address", g->name);
			return -1;
		}
		*addr = g->addr;
		*thumb = g->thumb;
		return 0;
	} else if (g) {
		/* undefined: weak (a strong one was reported by link_resolve) */
		*addr = 0;
		*weak = 1;
		return 0;
	}
	if (s->shndx == LK_SHN_ABS) {
		*addr = s->value;
		return 0;
	}
	if (s->shndx == LK_SHN_UNDEF || s->shndx >= o->nsecs) {
		lk_error(L, "%s: local symbol %u ('%s') is undefined", o->name, k, s->name);
		return -1;
	}
	const struct lk_sec *sec = &o->secs[s->shndx];
	if (sec->region == LK_DISCARD) {
		lk_error(L, "%s: '%s' is in section %s, which is not part of the image (docs/link.md §4)",
			 o->name, s->name[0] ? s->name : sec->name, sec->name);
		return -1;
	}
	uint32_t v = s->value;
	if (L->isa == LINK_THUMB && s->type == LK_STT_FUNC) {
		*thumb = v & 1;
		v &= ~1u;
	}
	*addr = sec->addr + v;
	return 0;
}

int link_relocate(struct link *L)
{
	if (!L->placed || L->errors)
		return -1;
	for (int r = 0; r < LINK_BSS; r++) {
		L->bytes[r] = L->size[r] ? arena_alloc(L->a, L->size[r]) : NULL;
		/* padding between sections: 0 */
	}
	for (uint32_t i = 0; i < L->nobjs; i++)
		for (uint32_t k = 1; k < L->objs[i]->nsecs; k++) {
			const struct lk_sec *s = &L->objs[i]->secs[k];
			if (s->region < LINK_BSS && s->size)
				memcpy(L->bytes[s->region] + s->off, s->data, s->size);
		}
	if (lk_apply_relocs(L) != 0)
		return -1;
	L->relocated = 1;
	return 0;
}

int link_finish(struct link *L, const uint32_t base[LINK__NREGIONS],
		int (*lookup)(void *ctx, const char *name, uint32_t *addr, int *thumb), void *ctx)
{
	if (link_place(L, base) != 0)
		return -1;
	for (uint32_t i = 0; i < L->nglobals; i++) {
		struct lk_global *g = L->globals[i];
		if (g->state != LG_PROVIDED || (!g->nwant && !g->strong_ref))
			continue;
		uint32_t addr = 0;
		int thumb = 0;
		if (!lookup || lookup(ctx, g->name, &addr, &thumb) != 0) {
			lk_error(L, "'%s' is provided by the Mote image, which has no address for it", g->name);
			continue;
		}
		link_define(L, g->name, addr, thumb);
	}
	return L->errors ? -1 : link_relocate(L);
}

const uint8_t *link_bytes(const struct link *L, int region)
{
	return L->relocated && region < LINK_BSS ? L->bytes[region] : NULL;
}

int link_symbol(const struct link *L, const char *name, uint32_t *addr)
{
	struct lk_global *g = lk_global((struct link *)L, name, 0);
	if (!g || (g->state != LG_DEF && g->state != LG_COMMON && g->state != LG_ABS) || !L->placed)
		return -1;
	if (g->state == LG_COMMON || g->state == LG_ABS) {
		*addr = g->addr;
		return 0;
	}
	int thumb, weak;
	/* a defined global: lk_sym_value reports nothing for one in a linked section */
	if (g->obj->syms[g->sym].shndx < g->obj->nsecs &&
	    g->obj->secs[g->obj->syms[g->sym].shndx].region == LK_DISCARD)
		return -1;
	if (lk_sym_value((struct link *)L, g->obj, g->sym, addr, &thumb, &weak) != 0)
		return -1;
	*addr |= (uint32_t)thumb;
	return 0;
}

uint32_t link_nglobals(const struct link *L)
{
	return L->nglobals;
}

int link_function(const struct link *L, uint32_t k, const char **name, const char **obj,
		  uint32_t *addr)
{
	if (k >= L->nglobals)
		return -1;
	const struct lk_global *g = L->globals[k];
	if (g->state != LG_DEF || g->obj->syms[g->sym].type != LK_STT_FUNC ||
	    link_symbol(L, g->name, addr) != 0)
		return -1;
	*addr &= ~1u;
	*name = g->name;
	*obj = g->obj->name;
	return 0;
}

uint32_t link_nobjects(const struct link *L)
{
	return L->nobjs;
}

void link_object_info(const struct link *L, uint32_t k, struct link_object_info *out)
{
	const struct lk_obj *o = L->objs[k];
	memset(out, 0, sizeof *out);
	out->name = o->name;
	uint8_t seen[LINK__NREGIONS] = {0};
	for (uint32_t i = 1; i < o->nsecs; i++) {
		const struct lk_sec *s = &o->secs[i];
		if (s->region == LK_DISCARD)
			continue;
		out->size[s->region] += s->size;
		if (!seen[s->region]) {
			seen[s->region] = 1;
			out->addr[s->region] = L->base[s->region] + s->off;
		}
	}
}

uint32_t link_ninputs(const struct link *L)
{
	return L->nin;
}

const char *link_input(const struct link *L, uint32_t k, const uint8_t **sha, uint32_t *size)
{
	if (sha)
		*sha = L->in[k].sha;
	if (size)
		*size = (uint32_t)L->in[k].size;
	return L->in[k].name;
}

int link_referenced(const struct link *L, const char *name)
{
	const struct lk_global *g = lk_global((struct link *)L, name, 0);
	return g && g->state == LG_PROVIDED && g->nwant > 0;
}

uint32_t link_wanters(const struct link *L, const char *name, const char **out, uint32_t max)
{
	const struct lk_global *g = lk_global((struct link *)L, name, 0);
	if (!g)
		return 0;
	for (uint32_t i = 0; i < g->nwant && i < LINK_MAX_WANTERS && i < max; i++)
		out[i] = g->want[i]->name;
	return g->nwant;
}
