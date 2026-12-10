/* The reader of gyr debug --dump (docs/debug.md §8): an ELF file's
 * sections, segments, symbols and attributes, its DWARF units, line
 * tables and call frames, decoded from the bytes with nothing shared with
 * the writer (elf.c, dwarf.c) but the constants of elf.h, and the checks
 * of §8 on the line table. Every read is bounds-checked: the input is
 * any file. */

#define _XOPEN_SOURCE 700  /* POSIX: getcwd */

#include "elf.h"
#include "path.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define RD_MAX_SECT 64
#define RD_MAX_ABBREV 64
#define RD_MAX_ATTR 24
#define RD_MAX_FILES 256
#define RD_MAX_FUNCS 4096
#define RD_MAX_ROWS (1u << 18)
#define RD_MAX_MAP 8192

struct cur {
	const uint8_t *p, *end;
	int bad;
};

static uint64_t rd_n(struct cur *c, unsigned n)
{
	if ((size_t)(c->end - c->p) < n) {
		c->bad = 1;
		c->p = c->end;
		return 0;
	}
	uint64_t v = 0;
	for (unsigned i = 0; i < n; i++)
		v |= (uint64_t)c->p[i] << (8 * i);
	c->p += n;
	return v;
}

static uint64_t rd_uleb(struct cur *c)
{
	uint64_t v = 0;
	for (unsigned sh = 0;; sh += 7) {
		if (c->p >= c->end) {
			c->bad = 1;
			return v;
		}
		uint8_t x = *c->p++;
		if (sh < 64)
			v |= (uint64_t)(x & 0x7F) << sh;
		if (!(x & 0x80))
			return v;
	}
}

static int64_t rd_sleb(struct cur *c)
{
	uint64_t v = 0;
	unsigned sh = 0;
	uint8_t x;
	do {
		if (c->p >= c->end) {
			c->bad = 1;
			return 0;
		}
		x = *c->p++;
		if (sh < 64)
			v |= (uint64_t)(x & 0x7F) << sh;
		sh += 7;
	} while (x & 0x80);
	if (sh < 64 && (x & 0x40))
		v |= ~(uint64_t)0 << sh;
	return (int64_t)v;
}

static const char *rd_cstr(struct cur *c)
{
	const uint8_t *s = c->p;
	while (c->p < c->end && *c->p)
		c->p++;
	if (c->p >= c->end) {
		c->bad = 1;
		return "";
	}
	c->p++;
	return (const char *)s;
}

/* ---- the file -------------------------------------------------------------------- */

struct rsect {
	const char *name;
	uint32_t type, flags, addr, off, size, link, info, entsize;
	const uint8_t *data;     /* NULL for NOBITS or out of the file */
};

struct relf {
	const uint8_t *b;
	size_t n;
	uint16_t machine;
	uint32_t entry, flags;
	struct rsect s[RD_MAX_SECT];
	uint32_t ns;
	uint32_t phoff, phnum;
};

/* A NUL-terminated string at off of a section, or "?" */
static const char *sect_str(const struct rsect *s, uint32_t off)
{
	if (!s || !s->data || off >= s->size)
		return "?";
	if (!memchr(s->data + off, 0, s->size - off))
		return "?";
	return (const char *)s->data + off;
}

static const struct rsect *find_sect(const struct relf *e, const char *name)
{
	for (uint32_t i = 1; i < e->ns; i++)
		if (!strcmp(e->s[i].name, name))
			return &e->s[i];
	return NULL;
}

static int read_elf(struct relf *e, const uint8_t *b, size_t n, FILE *out)
{
	memset(e, 0, sizeof *e);
	e->b = b;
	e->n = n;
	if (n < 52 || memcmp(b, "\177ELF", 4) || b[4] != 1 || b[5] != 1) {
		fprintf(out, "not a 32-bit little-endian ELF file\n");
		return -1;
	}
	struct cur c = {b + 16, b + n, 0};
	uint32_t type = (uint32_t)rd_n(&c, 2);
	e->machine = (uint16_t)rd_n(&c, 2);
	rd_n(&c, 4);
	e->entry = (uint32_t)rd_n(&c, 4);
	e->phoff = (uint32_t)rd_n(&c, 4);
	uint32_t shoff = (uint32_t)rd_n(&c, 4);
	e->flags = (uint32_t)rd_n(&c, 4);
	rd_n(&c, 2);
	uint32_t phentsize = (uint32_t)rd_n(&c, 2);
	e->phnum = (uint32_t)rd_n(&c, 2);
	uint32_t shentsize = (uint32_t)rd_n(&c, 2);
	uint32_t shnum = (uint32_t)rd_n(&c, 2);
	uint32_t shstrndx = (uint32_t)rd_n(&c, 2);
	if (type != 2 || phentsize != 32 || shentsize != 40 || shnum > RD_MAX_SECT ||
	    shstrndx >= shnum || shoff > n || (size_t)shnum * 40 > n - shoff ||
	    e->phoff > n || (size_t)e->phnum * 32 > n - e->phoff) {
		fprintf(out, "not an executable whose headers gyr can read\n");
		return -1;
	}
	e->ns = shnum;
	for (uint32_t i = 0; i < shnum; i++) {
		struct cur h = {b + shoff + 40 * i, b + n, 0};
		struct rsect *s = &e->s[i];
		uint32_t name = (uint32_t)rd_n(&h, 4);
		s->name = (const char *)(uintptr_t)name;   /* resolved below */
		s->type = (uint32_t)rd_n(&h, 4);
		s->flags = (uint32_t)rd_n(&h, 4);
		s->addr = (uint32_t)rd_n(&h, 4);
		s->off = (uint32_t)rd_n(&h, 4);
		s->size = (uint32_t)rd_n(&h, 4);
		s->link = (uint32_t)rd_n(&h, 4);
		s->info = (uint32_t)rd_n(&h, 4);
		rd_n(&h, 4);
		s->entsize = (uint32_t)rd_n(&h, 4);
		if (s->type != ELF_SHT_NOBITS && s->off <= n && s->size <= n - s->off)
			s->data = b + s->off;
	}
	for (uint32_t i = 0; i < shnum; i++)
		e->s[i].name = sect_str(&e->s[shstrndx], (uint32_t)(uintptr_t)e->s[i].name);
	return 0;
}

static void dump_headers(const struct relf *e, FILE *out)
{
	fprintf(out, "elf32 %s executable, entry 0x%08x, flags 0x%08x\n",
		e->machine == EM_ARM ? "arm" : e->machine == EM_AVR ? "avr" : e->machine == EM_RISCV ? "riscv"
		: "unknown-machine",
		e->entry, e->flags);
	fprintf(out, "sections:\n");
	for (uint32_t i = 1; i < e->ns; i++) {
		const struct rsect *s = &e->s[i];
		const char *t = s->type == ELF_SHT_PROGBITS ? "progbits" : s->type == ELF_SHT_NOBITS ? "nobits"
			: s->type == ELF_SHT_SYMTAB ? "symtab" : s->type == ELF_SHT_STRTAB ? "strtab"
			: s->type == ELF_SHT_ARM_ATTRIBUTES ? "attributes" : "other";
		char fl[4] = "";
		int k = 0;
		if (s->flags & ELF_SHF_ALLOC)
			fl[k++] = 'a';
		if (s->flags & ELF_SHF_WRITE)
			fl[k++] = 'w';
		if (s->flags & ELF_SHF_EXEC)
			fl[k++] = 'x';
		/* the paths' table holds the build's directory: its size is the machine's */
		if (!strcmp(s->name, ".debug_line_str"))
			fprintf(out, "  %2u %-16s %-10s %-3s 0x%08x  paths\n", i, s->name, t, fl, s->addr);
		else
			fprintf(out, "  %2u %-16s %-10s %-3s 0x%08x %6u\n", i, s->name, t, fl, s->addr, s->size);
	}
	fprintf(out, "segments:\n");
	for (uint32_t i = 0; i < e->phnum; i++) {
		struct cur h = {e->b + e->phoff + 32 * i, e->b + e->n, 0};
		uint32_t type = (uint32_t)rd_n(&h, 4);
		rd_n(&h, 4);
		uint32_t va = (uint32_t)rd_n(&h, 4), pa = (uint32_t)rd_n(&h, 4);
		uint32_t fs = (uint32_t)rd_n(&h, 4), ms = (uint32_t)rd_n(&h, 4), fl = (uint32_t)rd_n(&h, 4);
		fprintf(out, "  %s vma 0x%08x lma 0x%08x file %u mem %u %c%c%c\n", type == 1 ? "load" : "other",
			va, pa, fs, ms, fl & 4 ? 'r' : '-', fl & 2 ? 'w' : '-', fl & 1 ? 'x' : '-');
	}
}

/* ---- symbols ----------------------------------------------------------------------- */

struct rsym {
	const char *name;
	uint32_t value, size;
	uint8_t type, bind;
	uint16_t shndx;
};

static uint32_t read_syms(const struct relf *e, struct rsym *y, uint32_t max)
{
	const struct rsect *st = find_sect(e, ".symtab");
	if (!st || !st->data || st->link >= e->ns)
		return 0;
	uint32_t n = 0;
	for (uint32_t off = 16; off + 16 <= st->size && n < max; off += 16) {
		struct cur c = {st->data + off, st->data + st->size, 0};
		uint32_t name = (uint32_t)rd_n(&c, 4);
		y[n].value = (uint32_t)rd_n(&c, 4);
		y[n].size = (uint32_t)rd_n(&c, 4);
		uint32_t info = (uint32_t)rd_n(&c, 1);
		rd_n(&c, 1);
		y[n].shndx = (uint16_t)rd_n(&c, 2);
		y[n].type = (uint8_t)(info & 15);
		y[n].bind = (uint8_t)(info >> 4);
		y[n].name = sect_str(&e->s[st->link], name);
		n++;
	}
	return n;
}

static int by_value(const void *a, const void *b)
{
	const struct rsym *x = a, *y = b;
	if (x->value != y->value)
		return x->value < y->value ? -1 : 1;
	return strcmp(x->name, y->name);
}

static void dump_syms(struct rsym *y, uint32_t n, FILE *out)
{
	qsort(y, n, sizeof *y, by_value);
	fprintf(out, "symbols:\n");
	for (uint32_t i = 0; i < n; i++)
		if (y[i].name[0] != '$')
			fprintf(out, "  0x%08x %6u %-6s %-6s %s\n", y[i].value, y[i].size,
				y[i].type == ELF_STT_FUNC ? "func" : y[i].type == ELF_STT_OBJECT ? "object" : "notype",
				y[i].bind ? "global" : "local", y[i].name);
	int any = 0;
	for (uint32_t i = 0; i < n; i++)
		if (y[i].name[0] == '$') {
			fprintf(out, "%s%s 0x%08x", any ? (any % 6 ? ", " : ",\n  ") : "  mapping: ", y[i].name,
				y[i].value);
			any++;
		}
	if (any)
		fputc('\n', out);
}

static void dump_attributes(const struct relf *e, FILE *out)
{
	const struct rsect *s = find_sect(e, ".ARM.attributes");
	if (!s || !s->data)
		return;
	struct cur c = {s->data, s->data + s->size, 0};
	if (rd_n(&c, 1) != 'A')
		return;
	uint32_t len = (uint32_t)rd_n(&c, 4);
	const char *vendor = rd_cstr(&c);
	uint32_t tag = (uint32_t)rd_n(&c, 1), flen = (uint32_t)rd_n(&c, 4);
	fprintf(out, "attributes: %s, length %u, file tag %u length %u:", vendor, len, tag, flen);
	while (!c.bad && c.p < c.end) {
		uint32_t t = (uint32_t)rd_uleb(&c);
		if (t == 5)
			fprintf(out, " %u=\"%s\"", t, rd_cstr(&c));
		else
			fprintf(out, " %u=%u", t, (uint32_t)rd_uleb(&c));
	}
	fputc('\n', out);
}

/* ---- .debug_info ---------------------------------------------------------------------- */

struct abbrev {
	uint32_t code, tag;
	uint8_t children;
	uint32_t n;
	uint32_t at[RD_MAX_ATTR], form[RD_MAX_ATTR];
};

static uint32_t read_abbrevs(const struct relf *e, uint32_t off, struct abbrev *ab)
{
	const struct rsect *s = find_sect(e, ".debug_abbrev");
	if (!s || !s->data || off >= s->size)
		return 0;
	struct cur c = {s->data + off, s->data + s->size, 0};
	uint32_t n = 0;
	while (!c.bad && n < RD_MAX_ABBREV) {
		uint32_t code = (uint32_t)rd_uleb(&c);
		if (!code)
			break;
		ab[n].code = code;
		ab[n].tag = (uint32_t)rd_uleb(&c);
		ab[n].children = (uint8_t)rd_n(&c, 1);
		ab[n].n = 0;
		for (;;) {
			uint32_t at = (uint32_t)rd_uleb(&c), form = (uint32_t)rd_uleb(&c);
			if ((!at && !form) || c.bad)
				break;
			if (ab[n].n < RD_MAX_ATTR) {
				ab[n].at[ab[n].n] = at;
				ab[n].form[ab[n].n++] = form;
			}
		}
		n++;
	}
	return n;
}

/* An attribute's value: a number, or a string. */
struct aval {
	uint64_t u;
	const char *s;
	int ok;
};

static struct aval read_form(const struct relf *e, struct cur *c, uint32_t form)
{
	struct aval v = {0, NULL, 1};
	switch (form) {
	case 0x01: v.u = rd_n(c, 4); break;                  /* addr (4 bytes) */
	case 0x0b: v.u = rd_n(c, 1); break;                  /* data1 */
	case 0x05: v.u = rd_n(c, 2); break;                  /* data2 */
	case 0x06: case 0x17: v.u = rd_n(c, 4); break;       /* data4, sec_offset */
	case 0x07: v.u = rd_n(c, 8); break;                  /* data8 */
	case 0x0f: v.u = rd_uleb(c); break;                  /* udata */
	case 0x0d: v.u = (uint64_t)rd_sleb(c); break;        /* sdata */
	case 0x0c: v.u = rd_n(c, 1); break;                  /* flag */
	case 0x19: v.u = 1; break;                           /* flag_present */
	case 0x08: v.s = rd_cstr(c); break;                  /* string */
	case 0x0e: v.s = sect_str(find_sect(e, ".debug_str"), (uint32_t)rd_n(c, 4)); break;
	case 0x1f: v.s = sect_str(find_sect(e, ".debug_line_str"), (uint32_t)rd_n(c, 4)); break;
	default: v.ok = 0; c->bad = 1;
	}
	return v;
}

/* A subprogram as the units list it. */
struct rfunc {
	const char *name;
	uint32_t lo, hi;
	uint32_t unit;
	uint32_t rows;          /* rows of the line table in it (the check) */
};

struct runit {
	const char *name, *dir, *producer;
	uint32_t lang, stmt, ranges;
	int has_stmt, has_ranges;
};

#define DW_AT_name_ 0x03
#define DW_AT_stmt_list_ 0x10
#define DW_AT_low_pc_ 0x11
#define DW_AT_high_pc_ 0x12
#define DW_AT_language_ 0x13
#define DW_AT_comp_dir_ 0x1b
#define DW_AT_producer_ 0x25
#define DW_AT_decl_column_ 0x39
#define DW_AT_decl_file_ 0x3a
#define DW_AT_decl_line_ 0x3b
#define DW_AT_ranges_ 0x55

/* A path as the dump prints it: an absolute one relative to the reader's
 * working directory (with ../ where it leaves it), so that the dump of a
 * build does not depend on where the tree is. */
static const char *cwd_now;
static const char *rel(const char *d)
{
	static char buf[4][4200];
	static int k;
	if (!d)
		return "?";
	if (!cwd_now || !path_same_root(d, cwd_now))
		return d;
	char *out = buf[k++ % 4];
	size_t common = 0, i = 0, n = 0;
	while (cwd_now[i] && cwd_now[i] == d[i]) {
		i++;
		if ((cwd_now[i] == '/' || !cwd_now[i]) && (d[i] == '/' || !d[i]))
			common = i;
	}
	if (!cwd_now[path_root_len(cwd_now)])   /* the working directory is a root */
		common = 0;
	if (cwd_now[common])   /* each component of the working directory past the common part */
		for (const char *s = cwd_now + common; *s; s++)
			if (*s == '/' && n + 4 < sizeof buf[0]) {
				memcpy(out + n, "../", 3);
				n += 3;
			}
	const char *rest = d + common;
	if (*rest == '/')
		rest++;
	snprintf(out + n, sizeof buf[0] - n, "%s", *rest ? rest : n ? "" : ".");
	if (n && !*rest)
		out[n - 1] = 0;
	return out;
}

static void dump_ranges(const struct relf *e, uint32_t off, FILE *out)
{
	const struct rsect *s = find_sect(e, ".debug_rnglists");
	fprintf(out, "    ranges");
	if (!s || !s->data || off >= s->size) {
		fprintf(out, " (none)\n");
		return;
	}
	struct cur c = {s->data + off, s->data + s->size, 0};
	for (int k = 0; k < 4096 && !c.bad; k++) {
		uint32_t kind = (uint32_t)rd_n(&c, 1);
		if (kind == 0)
			break;
		if (kind == 7) {        /* start_length */
			uint32_t lo = (uint32_t)rd_n(&c, 4);
			uint32_t len = (uint32_t)rd_uleb(&c);
			fprintf(out, " 0x%08x..0x%08x", lo, lo + len);
		} else if (kind == 6) { /* start_end */
			uint32_t lo = (uint32_t)rd_n(&c, 4), hi = (uint32_t)rd_n(&c, 4);
			fprintf(out, " 0x%08x..0x%08x", lo, hi);
		} else {
			fprintf(out, " (entry kind %u)", kind);
			break;
		}
	}
	fputc('\n', out);
}

static uint32_t read_units(const struct relf *e, struct runit *u, uint32_t maxu, struct rfunc *f,
			   uint32_t *nf, FILE *out)
{
	const struct rsect *s = find_sect(e, ".debug_info");
	*nf = 0;
	if (!s || !s->data)
		return 0;
	uint32_t nu = 0;
	struct cur c = {s->data, s->data + s->size, 0};
	if (out)
		fprintf(out, "units:\n");
	while (!c.bad && c.p < c.end && nu < maxu) {
		uint32_t len = (uint32_t)rd_n(&c, 4);
		if (len > (uint32_t)(c.end - c.p)) {
			if (out)
				fprintf(out, "  a unit's length runs past the section\n");
			break;
		}
		struct cur uc = {c.p, c.p + len, 0};
		c.p += len;
		uint32_t ver = (uint32_t)rd_n(&uc, 2);
		uint32_t ut = (uint32_t)rd_n(&uc, 1), asz = (uint32_t)rd_n(&uc, 1);
		uint32_t aoff = (uint32_t)rd_n(&uc, 4);
		if (ver != 5 || ut != 1 || asz != 4) {
			if (out)
				fprintf(out, "  a unit of version %u, type %u, address size %u\n", ver, ut, asz);
			continue;
		}
		struct abbrev ab[RD_MAX_ABBREV];
		uint32_t nab = read_abbrevs(e, aoff, ab);
		struct runit *un = &u[nu];
		memset(un, 0, sizeof *un);
		int depth = 0;
		while (!uc.bad && uc.p < uc.end) {
			uint32_t code = (uint32_t)rd_uleb(&uc);
			if (!code) {
				if (--depth <= 0)
					break;
				continue;
			}
			const struct abbrev *a = NULL;
			for (uint32_t i = 0; i < nab && !a; i++)
				if (ab[i].code == code)
					a = &ab[i];
			if (!a) {
				if (out)
					fprintf(out, "  abbreviation %u is not in .debug_abbrev\n", code);
				break;
			}
			const char *name = NULL;
			uint64_t lo = 0, hi = 0, dline = 0, dcol = 0, dfile = 0;
			int hi_len = 0;
			for (uint32_t i = 0; i < a->n; i++) {
				struct aval v = read_form(e, &uc, a->form[i]);
				if (!v.ok) {
					if (out)
						fprintf(out, "  form 0x%x is not one gyr reads\n", a->form[i]);
					break;
				}
				switch (a->at[i]) {
				case DW_AT_name_: name = v.s; break;
				case DW_AT_comp_dir_: un->dir = v.s; break;
				case DW_AT_producer_: un->producer = v.s; break;
				case DW_AT_language_: un->lang = (uint32_t)v.u; break;
				case DW_AT_stmt_list_: un->stmt = (uint32_t)v.u, un->has_stmt = 1; break;
				case DW_AT_ranges_: un->ranges = (uint32_t)v.u, un->has_ranges = 1; break;
				case DW_AT_low_pc_: lo = v.u; break;
				case DW_AT_high_pc_: hi = v.u, hi_len = a->form[i] != 0x01; break;
				case DW_AT_decl_line_: dline = v.u; break;
				case DW_AT_decl_column_: dcol = v.u; break;
				case DW_AT_decl_file_: dfile = v.u; break;
				default: break;
				}
			}
			if (a->tag == 0x11) {
				un->name = name;
				if (out) {
					fprintf(out, "  %s (dir %s, producer %s, language 0x%04x)\n", rel(name),
						rel(un->dir), un->producer ? un->producer : "?", un->lang);
					if (un->has_ranges)
						dump_ranges(e, un->ranges, out);
				}
			} else if (a->tag == 0x2e) {
				uint32_t h = (uint32_t)(hi_len ? lo + hi : hi);
				if (out)
					fprintf(out, "    fn %s 0x%08x..0x%08x decl %u:%u:%u\n", name ? name : "?",
						(uint32_t)lo, h, (uint32_t)dfile, (uint32_t)dline, (uint32_t)dcol);
				if (*nf < RD_MAX_FUNCS)
					f[(*nf)++] = (struct rfunc){name ? name : "?", (uint32_t)lo, h, nu, 0};
			}
			if (a->children)
				depth++;
			if (depth <= 0)
				break;
		}
		nu++;
	}
	return nu;
}

/* ---- .debug_line ------------------------------------------------------------------------ */

int elf_line_rows(const uint8_t *prog, size_t n, uint32_t min_inst, int line_base,
		  uint32_t line_range, uint32_t opcode_base, const uint8_t *lengths,
		  struct elf_lrow *rows, uint32_t max)
{
	struct cur c = {prog, prog + n, 0};
	uint32_t nr = 0;
	struct elf_lrow st;
	memset(&st, 0, sizeof st);
	st.file = st.line = 1;
	st.stmt = 1;
	int pend = 0;
	if (!line_range)
		return -1;
	while (c.p < c.end && !c.bad) {
		uint32_t op = (uint32_t)rd_n(&c, 1);
		int emit = 0;
		if (op >= opcode_base) {
			uint32_t adj = op - opcode_base;
			st.addr += (adj / line_range) * min_inst;
			st.line = (uint32_t)((int64_t)st.line + line_base + (int64_t)(adj % line_range));
			emit = 1;
		} else if (op == 0) {
			uint64_t len = rd_uleb(&c);
			if (!len || len > (uint64_t)(c.end - c.p))
				return -1;
			const uint8_t *next = c.p + len;
			uint32_t ext = (uint32_t)rd_n(&c, 1);
			if (ext == DW_LNE_end_sequence) {
				st.end = 1;
				emit = 1;
			} else if (ext == DW_LNE_set_address) {
				st.addr = (uint32_t)rd_n(&c, (unsigned)(len - 1 > 8 ? 8 : len - 1));
			}
			c.p = next;
		} else if (op == DW_LNS_copy) {
			emit = 1;
		} else if (op == DW_LNS_advance_pc) {
			st.addr += (uint32_t)rd_uleb(&c) * min_inst;
		} else if (op == DW_LNS_advance_line) {
			st.line = (uint32_t)((int64_t)st.line + rd_sleb(&c));
		} else if (op == DW_LNS_set_file) {
			st.file = (uint32_t)rd_uleb(&c);
		} else if (op == DW_LNS_set_column) {
			st.col = (uint32_t)rd_uleb(&c);
		} else if (op == DW_LNS_negate_stmt) {
			st.stmt = !st.stmt;
		} else if (op == DW_LNS_const_add_pc) {
			st.addr += ((255 - opcode_base) / line_range) * min_inst;
		} else if (op == DW_LNS_set_prologue_end) {
			pend = 1;
		} else {
			for (uint32_t k = 0; lengths && k < lengths[op - 1]; k++)
				rd_uleb(&c);
		}
		if (emit) {
			if (nr < max) {
				rows[nr] = st;
				rows[nr].prologue_end = (uint8_t)pend;
			}
			nr++;
			pend = 0;
			if (st.end) {
				memset(&st, 0, sizeof st);
				st.file = st.line = 1;
				st.stmt = 1;
			}
		}
	}
	return c.bad ? -1 : (int)(nr > max ? max : nr);
}

/* One unit's line table: its header, its file names and rows. */
struct rlines {
	const char *dirs[RD_MAX_FILES];
	uint32_t ndirs;
	const char *files[RD_MAX_FILES];
	uint32_t fdir[RD_MAX_FILES];
	uint32_t nfiles;
	struct elf_lrow *rows;
	int nrows;
};

static int read_lines(const struct relf *e, uint32_t off, struct rlines *L, struct elf_lrow *buf,
		      uint32_t max, FILE *out)
{
	const struct rsect *s = find_sect(e, ".debug_line");
	L->nfiles = L->ndirs = 0;
	L->nrows = 0;
	L->rows = buf;
	if (!s || !s->data || off >= s->size)
		return -1;
	struct cur c = {s->data + off, s->data + s->size, 0};
	uint32_t len = (uint32_t)rd_n(&c, 4);
	if (len > (uint32_t)(c.end - c.p))
		return -1;
	c.end = c.p + len;
	uint32_t ver = (uint32_t)rd_n(&c, 2);
	uint32_t asz = (uint32_t)rd_n(&c, 1);
	rd_n(&c, 1);
	uint32_t hl = (uint32_t)rd_n(&c, 4);
	if (ver != 5 || asz != 4 || hl > (uint32_t)(c.end - c.p)) {
		if (out)
			fprintf(out, "    a line table of version %u, address size %u\n", ver, asz);
		return -1;
	}
	const uint8_t *prog = c.p + hl;
	uint32_t min_inst = (uint32_t)rd_n(&c, 1);
	rd_n(&c, 1);
	uint32_t def_stmt = (uint32_t)rd_n(&c, 1);
	int line_base = (int8_t)rd_n(&c, 1);
	uint32_t line_range = (uint32_t)rd_n(&c, 1), opbase = (uint32_t)rd_n(&c, 1);
	uint8_t lengths[256];
	memset(lengths, 0, sizeof lengths);
	for (uint32_t i = 1; i < opbase && i < 256; i++)
		lengths[i - 1] = (uint8_t)rd_n(&c, 1);
	if (out)
		fprintf(out, "    header: min_inst %u, default_is_stmt %u, line_base %d, line_range %u, "
			"opcode_base %u\n", min_inst, def_stmt, line_base, line_range, opbase);
	/* the directories, then the files: each a list of (content, form) */
	for (int pass = 0; pass < 2 && !c.bad; pass++) {
		uint32_t nfmt = (uint32_t)rd_n(&c, 1);
		uint32_t ct[8], fm[8];
		for (uint32_t i = 0; i < nfmt; i++) {
			uint32_t a = (uint32_t)rd_uleb(&c), b = (uint32_t)rd_uleb(&c);
			if (i < 8)
				ct[i] = a, fm[i] = b;
		}
		uint32_t count = (uint32_t)rd_uleb(&c);
		for (uint32_t k = 0; k < count && !c.bad; k++) {
			const char *path = "?";
			uint32_t dir = 0;
			for (uint32_t i = 0; i < nfmt && i < 8; i++) {
				struct aval v = read_form(e, &c, fm[i]);
				if (ct[i] == 1 && v.s)
					path = v.s;
				if (ct[i] == 2)
					dir = (uint32_t)v.u;
			}
			if (pass == 0) {
				if (out)
					fprintf(out, "    dir %u %s\n", k, rel(path));
				if (L->ndirs < RD_MAX_FILES)
					L->dirs[L->ndirs++] = path;
			}
			if (pass == 1) {
				if (out)
					fprintf(out, "    file %u %s (dir %u)\n", k, path, dir);
				if (L->nfiles < RD_MAX_FILES) {
					L->fdir[L->nfiles] = dir;
					L->files[L->nfiles++] = path;
				}
			}
		}
	}
	if (c.bad || prog > c.end)
		return -1;
	L->nrows = elf_line_rows(prog, (size_t)(c.end - prog), min_inst, line_base, line_range, opbase,
				 lengths, buf, max);
	return L->nrows < 0 ? -1 : 0;
}

static const char *base_name(const char *p)
{
	const char *b = strrchr(p, '/');
	return b ? b + 1 : p;
}

/* ---- .debug_frame -------------------------------------------------------------------------- */

static void dump_cfa_ops(struct cur *c, uint32_t loc, int caf, int daf, FILE *out)
{
	while (c->p < c->end && !c->bad) {
		uint32_t op = (uint32_t)rd_n(c, 1);
		uint32_t hi = op & 0xC0, lo = op & 0x3F;
		if (hi == 0x40) {
			loc += lo * (uint32_t)caf;
			fprintf(out, " @0x%08x", loc);
		} else if (hi == 0x80) {
			int64_t n = (int64_t)rd_uleb(c) * daf;
			fprintf(out, " r%u@cfa%+" PRId64, lo, n);
		} else if (hi == 0xC0) {
			fprintf(out, " restore r%u", lo);
		} else if (op == 0x00) {
			continue;   /* nop */
		} else if (op >= 0x02 && op <= 0x04) {
			loc += (uint32_t)rd_n(c, op == 2 ? 1 : op == 3 ? 2 : 4) * (uint32_t)caf;
			fprintf(out, " @0x%08x", loc);
		} else if (op == 0x07) {
			fprintf(out, " undefined r%u", (uint32_t)rd_uleb(c));
		} else if (op == 0x08) {
			fprintf(out, " same r%u", (uint32_t)rd_uleb(c));
		} else if (op == 0x0c) {
			uint32_t r = (uint32_t)rd_uleb(c);
			fprintf(out, " cfa r%u%+d", r, (int)rd_uleb(c));
		} else if (op == 0x0d) {
			fprintf(out, " cfa r%u", (uint32_t)rd_uleb(c));
		} else if (op == 0x0e) {
			fprintf(out, " cfa %u", (uint32_t)rd_uleb(c));
		} else {
			fprintf(out, " (op 0x%02x)", op);
			return;
		}
	}
}

static void dump_frames(const struct relf *e, FILE *out)
{
	const struct rsect *s = find_sect(e, ".debug_frame");
	if (!s || !s->data)
		return;
	fprintf(out, "frames:\n");
	struct cur c = {s->data, s->data + s->size, 0};
	int caf = 1, daf = 1;
	while (!c.bad && c.p < c.end) {
		uint32_t off = (uint32_t)(c.p - s->data);
		uint32_t len = (uint32_t)rd_n(&c, 4);
		if (len > (uint32_t)(c.end - c.p))
			break;
		struct cur r = {c.p, c.p + len, 0};
		c.p += len;
		uint32_t id = (uint32_t)rd_n(&r, 4);
		if (id == 0xFFFFFFFFu) {
			uint32_t ver = (uint32_t)rd_n(&r, 1);
			const char *aug = rd_cstr(&r);
			uint32_t asz = (uint32_t)rd_n(&r, 1);
			rd_n(&r, 1);
			caf = (int)rd_uleb(&r);
			daf = (int)rd_sleb(&r);
			uint32_t ra = (uint32_t)rd_uleb(&r);
			fprintf(out, "  cie @%u: version %u, augmentation \"%s\", address size %u, code %d, "
				"data %d, return r%u:", off, ver, aug, asz, caf, daf, ra);
			dump_cfa_ops(&r, 0, caf, daf, out);
			fputc('\n', out);
		} else {
			uint32_t lo = (uint32_t)rd_n(&r, 4), size = (uint32_t)rd_n(&r, 4);
			fprintf(out, "  fde 0x%08x..0x%08x (cie @%u):", lo, lo + size, id);
			dump_cfa_ops(&r, lo, caf, daf, out);
			fputc('\n', out);
		}
	}
}

/* ---- the dump and its checks (docs/debug.md §8) ----------------------------------------------- */

static int lookup(const char *q, const struct rlines *L, const struct rfunc *f, uint32_t nf,
		  uint32_t unit, FILE *out)
{
	const char *colon = strrchr(q, ':');
	if (!colon)
		return 0;
	size_t fl = (size_t)(colon - q);
	uint32_t line = (uint32_t)strtoul(colon + 1, NULL, 10);
	int found = 0;
	uint32_t prev_file = 0, prev_line = 0;
	int prev_end = 1;
	for (int i = 0; i < L->nrows; i++) {
		const struct elf_lrow *r = &L->rows[i];
		char full[4300];
		const char *path = r->file < L->nfiles ? L->files[r->file] : "?";
		if (r->file < L->nfiles && !path_is_abs(path) && L->fdir[r->file] < L->ndirs) {
			snprintf(full, sizeof full, "%s/%s", L->dirs[L->fdir[r->file]], path);
			path = full;
		}
		size_t pl = strlen(path);
		int match = r->line == line && !r->end && r->stmt &&
			    ((pl == fl && !strncmp(path, q, fl)) ||
			     (pl > fl && path[pl - fl - 1] == '/' && !strncmp(path + pl - fl, q, fl)));
		/* the first row of each run of the line: where a breakpoint goes */
		if (match && (prev_end || prev_file != r->file || prev_line != r->line)) {
			const char *fn = "?";
			for (uint32_t k = 0; k < nf; k++)
				if (f[k].unit == unit && r->addr >= f[k].lo && r->addr < f[k].hi)
					fn = f[k].name;
			fprintf(out, "%s:%u: 0x%08x in %s\n", base_name(path), line, r->addr, fn);
			found++;
		}
		prev_file = r->file;
		prev_line = r->line;
		prev_end = r->end;
	}
	return found;
}

int elf_dump(const uint8_t *b, size_t n, FILE *out, const char *query)
{
	arena a = {0};
	struct relf *e = arena_alloc(&a, sizeof *e);
	struct rsym *y = arena_alloc(&a, RD_MAX_FUNCS * 2 * sizeof *y);
	struct runit *u = arena_alloc(&a, RD_MAX_FUNCS * sizeof *u);
	struct rfunc *f = arena_alloc(&a, RD_MAX_FUNCS * sizeof *f);
	struct elf_lrow *rows = arena_alloc(&a, RD_MAX_ROWS * sizeof *rows);
	struct rlines *L = arena_alloc(&a, sizeof *L);
	char cwdb[4096];
	cwd_now = getcwd(cwdb, sizeof cwdb);
	int bad = 0, found = 0;
	if (read_elf(e, b, n, out) != 0) {
		bad = 1;
		goto done;
	}
	FILE *dump = query ? NULL : out;
	uint32_t ny = read_syms(e, y, RD_MAX_FUNCS * 2);
	if (dump) {
		dump_headers(e, dump);
		dump_syms(y, ny, dump);
		dump_attributes(e, dump);
	}
	uint32_t nf;
	uint32_t nu = read_units(e, u, RD_MAX_FUNCS, f, &nf, dump);
	if (dump)
		fprintf(dump, "lines:\n");
	uint32_t nrows_all = 0;
	for (uint32_t k = 0; k < nu; k++) {
		if (!u[k].has_stmt)
			continue;
		if (dump)
			fprintf(dump, "  unit %s\n", rel(u[k].name));
		if (read_lines(e, u[k].stmt, L, rows, RD_MAX_ROWS, dump) != 0) {
			fprintf(out, "check: the line table of unit %u cannot be read\n", k);
			bad = 1;
			continue;
		}
		if (query) {
			found += lookup(query, L, f, nf, k, out);
			continue;
		}
		/* the rows, and the checks: ascending within each sequence;
		 * every row in one of the unit's functions; each function's
		 * code (its literal pools left out) covered exactly once */
		uint32_t seq_start = 0;
		for (int i = 0; i < L->nrows; i++) {
			const struct elf_lrow *r = &L->rows[i];
			if (r->end) {
				fprintf(dump, "    0x%08x end\n", r->addr);
			} else {
				const char *path = r->file < L->nfiles ? L->files[r->file] : "?";
				fprintf(dump, "    0x%08x %s:%u:%u%s%s\n", r->addr, base_name(path), r->line, r->col,
					r->stmt ? "" : " not-stmt", r->prologue_end ? " prologue_end" : "");
			}
			if (i > (int)seq_start && r->addr <= L->rows[i - 1].addr) {
				fprintf(out, "check: row 0x%08x does not ascend\n", r->addr);
				bad = 1;
			}
			if (r->end) {
				seq_start = (uint32_t)i + 1;
				continue;
			}
			uint32_t hi = i + 1 < L->nrows ? L->rows[i + 1].addr : r->addr;
			uint32_t k2 = 0;
			while (k2 < nf && !(f[k2].unit == k && r->addr >= f[k2].lo && r->addr < f[k2].hi))
				k2++;
			if (k2 == nf || hi > f[k2].hi) {
				fprintf(out, "check: row 0x%08x..0x%08x is not inside one function of its unit\n",
					r->addr, hi);
				bad = 1;
			} else {
				f[k2].rows += hi - r->addr;
			}
		}
		nrows_all += (uint32_t)L->nrows;
	}
	if (!query) {
		/* each function's bytes: covered by rows, or data by a $d mapping symbol */
		for (uint32_t k = 0; k < nf; k++) {
			uint32_t data = 0;
			for (uint32_t i = 0; i < ny; i++) {
				if (strcmp(y[i].name, "$d") || y[i].value < f[k].lo || y[i].value >= f[k].hi)
					continue;
				uint32_t end = f[k].hi;
				for (uint32_t j = 0; j < ny; j++)
					if (!strcmp(y[j].name, "$t") && y[j].value > y[i].value && y[j].value < end)
						end = y[j].value;
				data += end - y[i].value;
			}
			if (f[k].rows + data != f[k].hi - f[k].lo) {
				fprintf(out, "check: fn %s: %u bytes of code, %u covered by line rows\n", f[k].name,
					f[k].hi - f[k].lo - data, f[k].rows);
				bad = 1;
			}
		}
		dump_frames(e, out);
		if (!bad)
			fprintf(out, "check: ok, %u units, %u functions, %u rows\n", nu, nf, nrows_all);
	} else if (!found) {
		fprintf(out, "%s: no line table row\n", query);
		bad = 1;
	}
done:
	arena_free(&a);
	return bad;
}
