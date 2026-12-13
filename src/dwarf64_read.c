/* gyr debug --dump of a host image's DWARF (docs/debug.md §14.7): an
 * independent reader of what src/dwarf64.c writes. */

#include "dwarf64_read.h"
#include "path.h"

#include <inttypes.h>
#include <string.h>

#define RD_MAX_ABBREV 512    /* abbreviations of the unit */
#define RD_MAX_ATTR   24     /* attributes of one abbreviation */
#define RD_MAX_DIES   65536  /* entries of the unit, for the reference check */
#define RD_MAX_DEPTH  64     /* nesting of entries */
#define RD_MAX_FILES  256    /* files of the line table */

struct sect {
	const uint8_t *p;
	uint64_t n;
};

struct rd {
	FILE *out;
	const char *cwd;
	struct sect abbrev, info, str, line, line_str, aranges;
	int fails;
	uint32_t ndies, nrows;
};

static uint64_t le(const uint8_t *p, int n)
{
	uint64_t v = 0;
	for (int i = n - 1; i >= 0; i--)
		v = v << 8 | p[i];
	return v;
}

/* LEB128 at *at in s; past the end reads as 0 and marks it. */
static uint64_t uleb(const struct sect *s, uint64_t *at, int *bad)
{
	uint64_t v = 0;
	for (int sh = 0; *at < s->n; sh += 7) {
		uint8_t c = s->p[(*at)++];
		if (sh < 64)
			v |= (uint64_t)(c & 0x7f) << sh;
		if (!(c & 0x80))
			return v;
	}
	*bad = 1;
	return v;
}

static int64_t sleb(const struct sect *s, uint64_t *at, int *bad)
{
	int64_t v = 0;
	int sh = 0;
	uint8_t c = 0x80;
	while (*at < s->n && (c & 0x80)) {
		c = s->p[(*at)++];
		if (sh < 64)
			v |= (int64_t)(c & 0x7f) << sh;
		sh += 7;
	}
	if (c & 0x80)
		*bad = 1;
	if (sh < 64 && (c & 0x40))
		v |= -((int64_t)1 << sh);
	return v;
}

static const char *cstr(const struct sect *s, uint64_t off)
{
	if (off >= s->n || !memchr(s->p + off, 0, s->n - off))
		return "<bad string offset>";
	return (const char *)s->p + off;
}

/* A path relative to the reader's directory, as Phase 2's dump prints. */
static void put_path(struct rd *R, const char *p)
{
	const char *c = R->cwd;
	if (!c || !path_same_root(p, c)) {
		fprintf(R->out, "\"%s\"", p);
		return;
	}
	size_t i = 0, last = 0;   /* the last common directory boundary */
	while (p[i] && c[i] && p[i] == c[i]) {
		if (p[i] == '/')
			last = i;
		i++;
	}
	if (!c[i] && (p[i] == '/' || !p[i]))
		last = i;
	fputc('"', R->out);
	for (const char *q = c + last; *q; q++)
		if (*q == '/')
			fputs("../", R->out);
	fprintf(R->out, "%s\"", p[last] == '/' ? p + last + 1 : p[last] ? p + last : ".");
}

static const char *tag_name(uint64_t t)
{
	switch (t) {
	case 0x01: return "array_type";
	case 0x04: return "enumeration_type";
	case 0x05: return "formal_parameter";
	case 0x0d: return "member";
	case 0x0f: return "pointer_type";
	case 0x11: return "compile_unit";
	case 0x13: return "structure_type";
	case 0x16: return "typedef";
	case 0x17: return "union_type";
	case 0x1d: return "inlined_subroutine";
	case 0x21: return "subrange_type";
	case 0x24: return "base_type";
	case 0x28: return "enumerator";
	case 0x2e: return "subprogram";
	case 0x33: return "variant_part";
	case 0x34: return "variable";
	case 0x3b: return "unspecified_type";
	default: return NULL;
	}
}

static const char *at_name(uint64_t a)
{
	switch (a) {
	case 0x02: return "location";
	case 0x03: return "name";
	case 0x0b: return "byte_size";
	case 0x0d: return "bit_size";
	case 0x10: return "stmt_list";
	case 0x11: return "low_pc";
	case 0x12: return "high_pc";
	case 0x13: return "language";
	case 0x15: return "discr";
	case 0x16: return "discr_value";
	case 0x1b: return "comp_dir";
	case 0x1c: return "const_value";
	case 0x20: return "inline";
	case 0x25: return "producer";
	case 0x31: return "abstract_origin";
	case 0x37: return "count";
	case 0x38: return "data_member_location";
	case 0x39: return "decl_column";
	case 0x3a: return "decl_file";
	case 0x3b: return "decl_line";
	case 0x3e: return "encoding";
	case 0x3f: return "external";
	case 0x40: return "frame_base";
	case 0x49: return "type";
	case 0x57: return "call_column";
	case 0x58: return "call_file";
	case 0x59: return "call_line";
	case 0x5b: return "binary_scale";
	case 0x65: return "endianity";
	case 0x6b: return "data_bit_offset";
	default: return NULL;
	}
}

/* A location expression, by its operators (DWARF 5 §2.5). */
static void put_expr(struct rd *R, const uint8_t *p, uint64_t n)
{
	struct sect s = {p, n};
	uint64_t at = 0;
	int bad = 0;
	while (at < n && !bad) {
		uint8_t op = p[at++];
		if (at > 1)
			fputs("; ", R->out);
		if (op >= 0x50 && op <= 0x6f) {
			fprintf(R->out, "reg%u", op - 0x50);
		} else if (op >= 0x70 && op <= 0x8f) {
			fprintf(R->out, "breg%u %+" PRId64, op - 0x70, sleb(&s, &at, &bad));
		} else if (op == 0x91) {
			fprintf(R->out, "fbreg %+" PRId64, sleb(&s, &at, &bad));
		} else if (op == 0x90) {
			fprintf(R->out, "regx %" PRIu64, uleb(&s, &at, &bad));
		} else if (op == 0x92) {
			uint64_t r = uleb(&s, &at, &bad);
			fprintf(R->out, "bregx %" PRIu64 " %+" PRId64, r, sleb(&s, &at, &bad));
		} else if (op == 0x93) {
			fprintf(R->out, "piece %" PRIu64, uleb(&s, &at, &bad));
		} else if (op == 0x23) {
			fprintf(R->out, "plus_uconst %" PRIu64, uleb(&s, &at, &bad));
		} else if (op == 0x06) {
			fputs("deref", R->out);
		} else if ((op == 0x03 || op == 0x0e) && at + 8 <= n) {
			fprintf(R->out, "%s 0x%" PRIx64, op == 0x03 ? "addr" : "const8u", le(p + at, 8));
			at += 8;
		} else {
			fprintf(R->out, "op 0x%02x?", op);
			bad = 1;
		}
	}
	if (bad) {
		fputs(" <bad expression>", R->out);
		R->fails++;
	}
}

static void fail(struct rd *R, const char *why, uint64_t at)
{
	fprintf(R->out, "check: %s at 0x%" PRIx64 "\n", why, at);
	R->fails++;
}

struct abbrev {
	uint64_t code, tag;
	int children;
	uint32_t n;
	uint16_t at[RD_MAX_ATTR], form[RD_MAX_ATTR];
};

static int read_abbrevs(struct rd *R, uint64_t off, struct abbrev *ab, uint32_t *nab)
{
	int bad = 0;
	*nab = 0;
	for (uint64_t at = off; at < R->abbrev.n && !bad;) {
		uint64_t code = uleb(&R->abbrev, &at, &bad);
		if (!code)
			return 0;
		if (*nab >= RD_MAX_ABBREV) {
			fail(R, "over RD_MAX_ABBREV abbreviations", off);
			return -1;
		}
		struct abbrev *a = &ab[(*nab)++];
		a->code = code;
		a->tag = uleb(&R->abbrev, &at, &bad);
		a->children = at < R->abbrev.n && R->abbrev.p[at++];
		a->n = 0;
		for (;;) {
			uint64_t x = uleb(&R->abbrev, &at, &bad), f = uleb(&R->abbrev, &at, &bad);
			if ((!x && !f) || bad)
				break;
			if (a->n >= RD_MAX_ATTR) {
				fail(R, "over RD_MAX_ATTR attributes", at);
				return -1;
			}
			a->at[a->n] = (uint16_t)x;
			a->form[a->n++] = (uint16_t)f;
		}
	}
	fail(R, "the abbreviations run past .debug_abbrev", off);
	return -1;
}

static void dump_info(struct rd *R, uint64_t *starts, uint64_t *refs, uint32_t *nrefs)
{
	static struct abbrev ab[RD_MAX_ABBREV];
	uint64_t at = 0;
	int bad = 0;
	while (at + 11 < R->info.n) {
		uint64_t unit = at, len = le(R->info.p + at, 4), end = at + 4 + len;
		unsigned ver = (unsigned)le(R->info.p + at + 4, 2), asz = R->info.p[at + 7];
		uint64_t aoff = le(R->info.p + at + 8, 4);
		fprintf(R->out, "unit at 0x%" PRIx64 ": version %u, address size %u, %" PRIu64 " bytes\n", unit,
			ver, asz, len);
		uint32_t nab = 0;
		if (end > R->info.n || ver != 5 || asz != 8 || read_abbrevs(R, aoff, ab, &nab) != 0) {
			fail(R, "a unit this reader does not take", unit);
			return;
		}
		at += 12;
		int depth = 0;
		while (at < end && !bad) {
			uint64_t die = at, code = uleb(&R->info, &at, &bad);
			if (!code) {
				depth--;
				continue;
			}
			const struct abbrev *a = NULL;
			for (uint32_t i = 0; i < nab && !a; i++)
				if (ab[i].code == code)
					a = &ab[i];
			if (!a) {
				fail(R, "an entry with no abbreviation", die);
				return;
			}
			if (R->ndies < RD_MAX_DIES)
				starts[R->ndies] = die - unit;
			R->ndies++;
			const char *tn = tag_name(a->tag);
			fprintf(R->out, "<%" PRIx64 ">%*s ", die - unit, 2 * depth, "");
			if (tn)
				fputs(tn, R->out);
			else
				fprintf(R->out, "tag 0x%" PRIx64, a->tag);
			fputc('\n', R->out);
			for (uint32_t i = 0; i < a->n && !bad; i++) {
				const char *an = at_name(a->at[i]);
				fprintf(R->out, "%*s    ", 2 * depth, "");
				if (an)
					fprintf(R->out, "%s: ", an);
				else
					fprintf(R->out, "at 0x%x: ", a->at[i]);
				uint64_t v = 0;
				switch (a->form[i]) {
				case 0x01: /* addr */
					v = le(R->info.p + at, 8);
					at += 8;
					fprintf(R->out, "0x%" PRIx64, v);
					break;
				case 0x0b: case 0x05: case 0x06: case 0x07: { /* data1, 2, 4, 8 */
					int w = a->form[i] == 0x0b ? 1 : a->form[i] == 0x05 ? 2 : a->form[i] == 0x06 ? 4 : 8;
					v = le(R->info.p + at, w);
					at += (uint64_t)w;
					fprintf(R->out, "%s0x%" PRIx64, a->at[i] == 0x12 ? "+" : "", v);
					break;
				}
				case 0x0f: /* udata */
					v = uleb(&R->info, &at, &bad);
					if (a->at[i] == 0x3a || a->at[i] == 0x58)
						fprintf(R->out, "file %" PRIu64, v);
					else
						fprintf(R->out, "%" PRIu64, v);
					break;
				case 0x0d: /* sdata */
					fprintf(R->out, "%" PRId64, sleb(&R->info, &at, &bad));
					break;
				case 0x0e: /* strp */
					fprintf(R->out, "\"%s\"", cstr(&R->str, le(R->info.p + at, 4)));
					at += 4;
					break;
				case 0x1f: /* line_strp */
					put_path(R, cstr(&R->line_str, le(R->info.p + at, 4)));
					at += 4;
					break;
				case 0x13: /* ref4 */
					v = le(R->info.p + at, 4);
					at += 4;
					fprintf(R->out, "<%" PRIx64 ">", v);
					if (*nrefs < RD_MAX_DIES)
						refs[(*nrefs)++] = v;
					break;
				case 0x17: /* sec_offset */
					fprintf(R->out, "0x%" PRIx64, le(R->info.p + at, 4));
					at += 4;
					break;
				case 0x18: { /* exprloc */
					uint64_t l = uleb(&R->info, &at, &bad);
					if (at + l > end) {
						bad = 1;
						break;
					}
					put_expr(R, R->info.p + at, l);
					at += l;
					break;
				}
				case 0x19: /* flag_present */
					fputs("yes", R->out);
					break;
				default:
					fprintf(R->out, "form 0x%x?", a->form[i]);
					bad = 1;
				}
				fputc('\n', R->out);
			}
			if (a->children && ++depth > RD_MAX_DEPTH) {
				fail(R, "entries nested over RD_MAX_DEPTH", die);
				return;
			}
		}
		if (bad) {
			fail(R, "an entry runs past its unit", at);
			return;
		}
		at = end;
	}
}

static void dump_lines(struct rd *R)
{
	const struct sect *s = &R->line;
	int bad = 0;
	uint64_t at = 0;
	fputs("lines:\n", R->out);
	while (at + 4 < s->n && !bad) {
		uint64_t len = le(s->p + at, 4), end = at + 4 + len;
		if (end > s->n || le(s->p + at + 4, 2) != 5) {
			fail(R, "a line program this reader does not take", at);
			return;
		}
		uint64_t hl = le(s->p + at + 8, 4), prog = at + 12 + hl;
		uint8_t mi = s->p[at + 12], lb = s->p[at + 15], lr = s->p[at + 16], ob = s->p[at + 17];
		int8_t line_base = (int8_t)lb;
		uint64_t p = at + 18 + (ob - 1u);
		/* directories, then files: each a path (line_strp), files a directory index */
		const char *dirs[RD_MAX_FILES], *files[RD_MAX_FILES];
		uint64_t fdir[RD_MAX_FILES];
		uint32_t nd = 0, nf = 0;
		for (int pass = 0; pass < 2 && !bad; pass++) {
			uint8_t nfmt = s->p[p++];
			uint64_t fmt[8];
			for (uint8_t k = 0; k < nfmt && k < 4; k++) {
				fmt[2 * k] = uleb(s, &p, &bad);
				fmt[2 * k + 1] = uleb(s, &p, &bad);
			}
			uint64_t cnt = uleb(s, &p, &bad);
			for (uint64_t e = 0; e < cnt && !bad; e++) {
				const char *path = "?";
				uint64_t di = 0;
				for (uint8_t k = 0; k < nfmt && k < 4; k++) {
					if (fmt[2 * k + 1] == 0x1f) {
						path = cstr(&R->line_str, le(s->p + p, 4));
						p += 4;
					} else {
						di = uleb(s, &p, &bad);
					}
				}
				if (pass == 0 && nd < RD_MAX_FILES)
					dirs[nd++] = path;
				else if (pass == 1 && nf < RD_MAX_FILES) {
					fdir[nf] = di;
					files[nf++] = path;
				}
			}
		}
		for (uint32_t f = 0; f < nf; f++) {
			fprintf(R->out, "  file %u: ", f);
			const char *file = files[f] ? files[f] : "?";
			if (path_is_abs(file)) {
				put_path(R, file);
			} else {
				const char *dir = fdir[f] < nd ? dirs[fdir[f]] : "?";
				char full[2048];
				snprintf(full, sizeof full, "%s/%s", dir, file);
				put_path(R, full);
			}
			fputc('\n', R->out);
		}
		/* the program */
		uint64_t addr = 0, last = 0;
		uint64_t file = 1, line = 1, col = 0;
		int pe = 0, seq = 0;
		for (p = prog; p < end && !bad;) {
			uint8_t op = s->p[p++];
			int row = 0;
			if (op >= ob) {
				uint8_t adj = (uint8_t)(op - ob);
				addr += (uint64_t)(adj / lr) * mi;
				line += (uint64_t)(int64_t)(line_base + adj % lr);
				row = 1;
			} else if (op == 0) {
				uint64_t l = uleb(s, &p, &bad), q = p + l;
				uint8_t ex = p < end ? s->p[p++] : 0;
				if (ex == 1) {   /* end_sequence */
					fprintf(R->out, "  0x%" PRIx64 " end\n", addr);
					addr = 0, file = 1, line = 1, col = 0, pe = 0, seq = 0;
				} else if (ex == 2) {
					addr = le(s->p + p, 8);
					if (seq && addr < last)
						fail(R, "a sequence's rows not in address order", addr);
				}
				p = q;
			} else if (op == 1) {
				row = 1;
			} else if (op == 2) {
				addr += uleb(s, &p, &bad) * mi;
			} else if (op == 3) {
				line += (uint64_t)sleb(s, &p, &bad);
			} else if (op == 4) {
				file = uleb(s, &p, &bad);
			} else if (op == 5) {
				col = uleb(s, &p, &bad);
			} else if (op == 8) {
				addr += (uint64_t)((255u - ob) / lr) * mi;
			} else if (op == 10) {
				pe = 1;
			} else {
				fail(R, "a line opcode this reader does not take", p - 1);
				return;
			}
			if (row) {
				if (seq && addr < last)
					fail(R, "a sequence's rows not in address order", addr);
				const char *fn = file < nf ? files[file] : "?";
				fprintf(R->out, "  0x%" PRIx64 " %s:%" PRIu64 ":%" PRIu64 "%s\n", addr,
					strrchr(fn, '/') ? strrchr(fn, '/') + 1 : fn, line, col,
					pe ? " prologue_end" : "");
				pe = 0;
				seq = 1;
				last = addr;
				R->nrows++;
			}
		}
		at = end;
	}
}

/* The sections of an ELF64 file or a Mach-O's __DWARF segment. */
static int find_sects(struct rd *R, const uint8_t *b, size_t n)
{
	struct {
		const char *elf, *macho;
		struct sect *s;
	} want[] = {{".debug_abbrev", "__debug_abbrev", &R->abbrev}, {".debug_info", "__debug_info", &R->info},
		    {".debug_str", "__debug_str", &R->str}, {".debug_line", "__debug_line", &R->line},
		    {".debug_line_str", "__debug_line_str", &R->line_str},
		    {".debug_aranges", "__debug_aranges", &R->aranges}};
	size_t nw = sizeof want / sizeof want[0];
	if (n >= 64 && !memcmp(b, "\177ELF", 4) && b[4] == 2) {
		uint64_t shoff = le(b + 40, 8);
		unsigned shentsize = (unsigned)le(b + 58, 2), shnum = (unsigned)le(b + 60, 2);
		unsigned shstrndx = (unsigned)le(b + 62, 2);
		if (shoff + (uint64_t)shnum * shentsize > n || shstrndx >= shnum)
			return -1;
		const uint8_t *ss = b + shoff + (uint64_t)shstrndx * shentsize;
		uint64_t stroff = le(ss + 24, 8);
		unsigned machine = (unsigned)le(b + 18, 2);
		fprintf(R->out, "elf64 %s %s\n", machine == 183 ? "aarch64" : machine == 62 ? "x86-64" : "?",
			le(b + 16, 2) == 3 ? "shared object" : "executable");
		for (unsigned i = 0; i < shnum; i++) {
			const uint8_t *sh = b + shoff + (uint64_t)i * shentsize;
			const char *nm = (const char *)b + stroff + le(sh, 4);
			uint64_t off = le(sh + 24, 8), sz = le(sh + 32, 8);
			for (size_t k = 0; k < nw; k++)
				if (stroff + le(sh, 4) < n && !strcmp(nm, want[k].elf) && off + sz <= n)
					*want[k].s = (struct sect){b + off, sz};
		}
		return R->info.n ? 0 : -1;
	}
	if (n >= 32 && le(b, 4) == 0xfeedfacfu) {
		uint32_t ncmds = (uint32_t)le(b + 16, 4), ft = (uint32_t)le(b + 12, 4);
		fprintf(R->out, "macho64 arm64 %s\n", ft == 0xa ? "dsym" : ft == 2 ? "executable" : "file");
		uint64_t lc = 32;
		for (uint32_t i = 0; i < ncmds && lc + 8 <= n; i++) {
			uint32_t cmd = (uint32_t)le(b + lc, 4), sz = (uint32_t)le(b + lc + 4, 4);
			if (cmd == 0x19 && !memcmp(b + lc + 8, "__DWARF", 8) && lc + 72 <= n) {
				uint32_t ns = (uint32_t)le(b + lc + 64, 4);
				for (uint32_t k = 0; k < ns && lc + 72 + 80 * (k + 1) <= n; k++) {
					const uint8_t *sc = b + lc + 72 + 80 * k;
					char nm[17] = {0};
					memcpy(nm, sc, 16);
					uint64_t off = le(sc + 48, 4), ssz = le(sc + 40, 8);
					for (size_t w = 0; w < nw; w++)
						if (!strcmp(nm, want[w].macho) && off + ssz <= n)
							*want[w].s = (struct sect){b + off, ssz};
				}
			}
			if (!sz)
				break;
			lc += sz;
		}
		return R->info.n ? 0 : -1;
	}
	if (n >= 0x40 && b[0] == 'M' && b[1] == 'Z') {
		/* a PE32+ image (docs/windows.md §3.5): its sections by name, a long
		 * one "/N" at offset N of the string table after the COFF symbols */
		uint64_t pe = le(b + 0x3c, 4);
		if (pe + 24 > n || memcmp(b + pe, "PE\0\0", 4))
			return -1;
		unsigned nsec = (unsigned)le(b + pe + 6, 2), optsz = (unsigned)le(b + pe + 20, 2);
		uint64_t symoff = le(b + pe + 12, 4), nsym = le(b + pe + 16, 4);
		uint64_t stroff = symoff ? symoff + 18 * nsym : 0, strsz = 0;
		if (stroff && stroff + 4 <= n)
			strsz = le(b + stroff, 4);
		if (stroff + strsz > n)
			strsz = 0;
		uint64_t sh = pe + 24 + optsz;
		fprintf(R->out, "pe32+ %s %s\n", le(b + pe + 4, 2) == 0x8664 ? "x86-64" : "?",
			le(b + pe + 22, 2) & 0x2000 ? "dll" : "executable");
		for (unsigned i = 0; i < nsec && sh + 40 * (i + 1) <= n; i++) {
			const uint8_t *sc = b + sh + 40 * i;
			char nm[65] = {0};
			memcpy(nm, sc, 8);
			if (nm[0] == '/') {
				uint64_t so = 0;
				for (unsigned k = 1; k < 8 && nm[k] >= '0' && nm[k] <= '9'; k++)
					so = so * 10 + (uint64_t)(nm[k] - '0');
				memset(nm, 0, sizeof nm);
				for (unsigned k = 0; k + 1 < sizeof nm && so >= 4 && so + k < strsz && b[stroff + so + k]; k++)
					nm[k] = (char)b[stroff + so + k];
			}
			uint64_t vsz = le(sc + 8, 4), off = le(sc + 20, 4);
			for (size_t w = 0; w < nw; w++)
				if (!strcmp(nm, want[w].elf) && off + vsz <= n)
					*want[w].s = (struct sect){b + off, vsz};
		}
		return R->info.n ? 0 : -1;
	}
	return -1;
}

int dwarf64_dump(FILE *out, const uint8_t *b, size_t n, const char *cwd)
{
	struct rd R;
	memset(&R, 0, sizeof R);
	R.out = out;
	R.cwd = cwd;
	if (find_sects(&R, b, n) != 0) {
		fprintf(out, "no DWARF: not an ELF64 or Mach-O file with .debug_info (a Mach-O's is in "
			"its dSYM, docs/targets.md)\n");
		return -1;
	}
	static uint64_t starts[RD_MAX_DIES], refs[RD_MAX_DIES];
	uint32_t nrefs = 0;
	dump_info(&R, starts, refs, &nrefs);
	/* every reference is to the start of an entry of the unit */
	for (uint32_t i = 0; i < nrefs; i++) {
		uint32_t lo = 0, hi = R.ndies < RD_MAX_DIES ? R.ndies : RD_MAX_DIES;
		while (lo < hi) {
			uint32_t mid = (lo + hi) / 2;
			if (starts[mid] < refs[i])
				lo = mid + 1;
			else
				hi = mid;
		}
		if (lo >= R.ndies || starts[lo] != refs[i])
			fail(&R, "a reference to no entry", refs[i]);
	}
	dump_lines(&R);
	if (!R.aranges.n)
		fail(&R, "no .debug_aranges (lldb finds a dSYM's units by it)", 0);
	if (!R.fails)
		fprintf(out, "check: ok, %u entries, %u rows\n", R.ndies, R.nrows);
	return R.fails;
}
