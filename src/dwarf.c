/* DWARF 5: the debug sections of a debug image (docs/debug.md §5, §6).
 *
 * One compile unit per source file that declares a function with code;
 * in it a subprogram per function instance, its range and declaration;
 * a line program per unit with one sequence per contiguous run of a
 * function's instructions (its literal pools split it); the units'
 * ranges in .debug_rnglists and .debug_aranges; and on Arm a CIE and an
 * FDE per part whose frame the backend described. Everything is
 * allocated in the image's arena. */

#define _XOPEN_SOURCE 700  /* POSIX: realpath */

#include "elf.h"

#include "diag.h"
#include "path.h"

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* ---- the byte buffer ----------------------------------------------------------- */

static void grow(struct dbuf *b, uint32_t more)
{
	if (b->n + more <= b->cap)
		return;
	uint32_t cap = b->cap ? b->cap : 256;
	while (cap < b->n + more)
		cap *= 2;
	uint8_t *n = arena_alloc(b->a, cap);
	if (b->n)
		memcpy(n, b->b, b->n);
	b->b = n;
	b->cap = cap;
}

void dbuf_byte(struct dbuf *b, uint32_t v)
{
	grow(b, 1);
	b->b[b->n++] = (uint8_t)v;
}

void dbuf_u16(struct dbuf *b, uint32_t v)
{
	dbuf_byte(b, v & 0xFF);
	dbuf_byte(b, (v >> 8) & 0xFF);
}

void dbuf_u32(struct dbuf *b, uint32_t v)
{
	dbuf_u16(b, v & 0xFFFF);
	dbuf_u16(b, v >> 16);
}

void dbuf_uleb(struct dbuf *b, uint64_t v)
{
	do {
		uint32_t x = v & 0x7F;
		v >>= 7;
		dbuf_byte(b, x | (v ? 0x80 : 0));
	} while (v);
}

void dbuf_sleb(struct dbuf *b, int64_t v)
{
	for (;;) {
		uint32_t x = (uint32_t)(v & 0x7F);
		/* an arithmetic shift, written so that it does not depend on the
		 * compiler's choice for negative numbers */
		v = v < 0 ? ~(~v >> 7) : v >> 7;
		int done = (v == 0 && !(x & 0x40)) || (v == -1 && (x & 0x40));
		dbuf_byte(b, x | (done ? 0 : 0x80));
		if (done)
			return;
	}
}

void dbuf_str(struct dbuf *b, const char *s)
{
	size_t n = strlen(s) + 1;
	grow(b, (uint32_t)n);
	memcpy(b->b + b->n, s, n);
	b->n += (uint32_t)n;
}

static void put_u32_at(struct dbuf *b, uint32_t at, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		b->b[at + (uint32_t)i] = (uint8_t)(v >> (8 * i));
}

/* A string table with each string once (.debug_str, .debug_line_str). */
struct strtab {
	struct dbuf b;
	uint32_t *off;
	uint32_t n, cap;
};

static uint32_t str_add(struct strtab *t, const char *s)
{
	for (uint32_t i = 0; i < t->n; i++)
		if (!strcmp((const char *)t->b.b + t->off[i], s))
			return t->off[i];
	if (t->n == t->cap) {
		uint32_t cap = t->cap ? 2 * t->cap : 32;
		uint32_t *n = arena_alloc(t->b.a, cap * sizeof *n);
		if (t->n)
			memcpy(n, t->off, t->n * sizeof *n);
		t->off = n;
		t->cap = cap;
	}
	uint32_t at = t->b.n;
	dbuf_str(&t->b, s);
	t->off[t->n++] = at;
	return at;
}

/* A source file's name as the units give it: the source map's, an
 * absolute one without its . and .. (std/ found beside the binary is
 * BIN/../std), so the name does not depend on where gyr was run from. */
static const char *src_name(arena *a, uint32_t file)
{
	const char *n = diag_file(file)->name;
	char buf[PATH_MAX];
	if (path_is_abs(n) && (strstr(n, "/./") || strstr(n, "/../")) && realpath(n, buf))
		return arena_strndup(a, buf, strlen(buf));
	return n;
}

/* ---- the line program (docs/debug.md §5.2) --------------------------------------- */

struct lstate {
	uint32_t addr, file, line, col;
};

static void lreset(struct lstate *s)
{
	s->addr = 0;
	s->file = 1;
	s->line = 1;
	s->col = 0;
}

/* Advances the address by adv instructions' units and the line by dl,
 * and appends a row. */
static void ladvance(struct dbuf *b, uint32_t adv, int64_t dl)
{
	if (dl < DWARF_LINE_BASE || dl >= DWARF_LINE_BASE + DWARF_LINE_RANGE) {
		dbuf_byte(b, DW_LNS_advance_line);
		dbuf_sleb(b, dl);
		dl = 0;
	}
	uint32_t base = (uint32_t)(dl - DWARF_LINE_BASE) + DWARF_OPCODE_BASE;
	uint32_t cadd = (255 - DWARF_OPCODE_BASE) / DWARF_LINE_RANGE;   /* const_add_pc's advance */
	if (base + (uint64_t)DWARF_LINE_RANGE * adv <= 255) {
		dbuf_byte(b, base + DWARF_LINE_RANGE * adv);
		return;
	}
	if (adv >= cadd && base + (uint64_t)DWARF_LINE_RANGE * (adv - cadd) <= 255) {
		dbuf_byte(b, DW_LNS_const_add_pc);
		dbuf_byte(b, base + DWARF_LINE_RANGE * (adv - cadd));
		return;
	}
	dbuf_byte(b, DW_LNS_advance_pc);
	dbuf_uleb(b, adv);
	dbuf_byte(b, base);
}

static void lend(struct dbuf *b, struct lstate *s, uint32_t end)
{
	assert(end >= s->addr && (end - s->addr) % DWARF_MIN_INST == 0);
	if (end > s->addr) {
		dbuf_byte(b, DW_LNS_advance_pc);
		dbuf_uleb(b, (end - s->addr) / DWARF_MIN_INST);
	}
	dbuf_byte(b, 0);
	dbuf_uleb(b, 1);
	dbuf_byte(b, DW_LNE_end_sequence);
	lreset(s);
}

void dwarf_line_program(struct dbuf *b, const struct dbg_row *rows, uint32_t n)
{
	struct lstate s;
	lreset(&s);
	int open = 0;
	uint32_t end = 0;       /* the end of the open sequence's last instruction */
	struct lstate last = s; /* the position of its last row */
	for (uint32_t i = 0; i < n; i++) {
		const struct dbg_row *r = &rows[i];
		if (r->file == DBG_NONE) {
			/* no position of its own: the row before covers it */
			if (open && r->addr == end)
				end = r->addr + r->size;
			continue;
		}
		if (open && r->addr != end) {
			lend(b, &s, end);
			open = 0;
		}
		if (!open) {
			assert(r->addr % DWARF_MIN_INST == 0);
			dbuf_byte(b, 0);
			dbuf_uleb(b, 5);
			dbuf_byte(b, DW_LNE_set_address);
			dbuf_u32(b, r->addr);
			s.addr = r->addr;
			open = 1;
		} else if (r->file == last.file && r->line == last.line && r->col == last.col &&
			   !r->flags) {
			end = r->addr + r->size;
			continue;
		}
		if (r->file != s.file) {
			dbuf_byte(b, DW_LNS_set_file);
			dbuf_uleb(b, r->file);
			s.file = r->file;
		}
		if (r->col != s.col) {
			dbuf_byte(b, DW_LNS_set_column);
			dbuf_uleb(b, r->col);
			s.col = r->col;
		}
		if (r->flags & DBG_PROLOGUE_END)
			dbuf_byte(b, DW_LNS_set_prologue_end);
		assert(r->addr >= s.addr && (r->addr - s.addr) % DWARF_MIN_INST == 0);
		ladvance(b, (r->addr - s.addr) / DWARF_MIN_INST, (int64_t)r->line - (int64_t)s.line);
		s.addr = r->addr;
		s.line = r->line;
		last = s;
		end = r->addr + r->size;
	}
	if (open)
		lend(b, &s, end);
}

/* ---- units ------------------------------------------------------------------------ */

#define DW_TAG_compile_unit 0x11
#define DW_TAG_subprogram 0x2e
#define DW_AT_name 0x03
#define DW_AT_stmt_list 0x10
#define DW_AT_low_pc 0x11
#define DW_AT_high_pc 0x12
#define DW_AT_language 0x13
#define DW_AT_comp_dir 0x1b
#define DW_AT_producer 0x25
#define DW_AT_decl_column 0x39
#define DW_AT_decl_file 0x3a
#define DW_AT_decl_line 0x3b
#define DW_AT_external 0x3f
#define DW_AT_ranges 0x55
#define DW_FORM_addr 0x01
#define DW_FORM_data2 0x05
#define DW_FORM_data4 0x06
#define DW_FORM_strp 0x0e
#define DW_FORM_udata 0x0f
#define DW_FORM_sec_offset 0x17
#define DW_FORM_flag_present 0x19
#define DW_FORM_line_strp 0x1f
#define DW_LANG_C99 0x000c
#define DW_UT_compile 1
#define DW_LNCT_path 1
#define DW_LNCT_directory_index 2
#define DW_RLE_end_of_list 0
#define DW_RLE_start_length 7

/* A compile unit: the functions declared in one file, and the files its
 * line program names (0 and 1: its own). */
struct unit {
	uint32_t src;           /* source-map id */
	uint32_t *fn;           /* indices into d->funcs, ascending */
	uint32_t nfn;
	uint32_t *files;        /* source-map ids by file number */
	uint32_t nfiles, capfiles;
};

static uint32_t file_number(struct unit *u, arena *a, uint32_t src)
{
	for (uint32_t i = 1; i < u->nfiles; i++)
		if (u->files[i] == src)
			return i;
	if (u->nfiles == u->capfiles) {
		uint32_t cap = 2 * u->capfiles;
		uint32_t *n = arena_alloc(a, cap * sizeof *n);
		memcpy(n, u->files, u->nfiles * sizeof *n);
		u->files = n;
		u->capfiles = cap;
	}
	u->files[u->nfiles] = src;
	return u->nfiles++;
}

static uint32_t begin_unit(struct dbuf *b)
{
	uint32_t at = b->n;
	dbuf_u32(b, 0);   /* unit_length, patched by end_unit */
	return at;
}

static void end_unit(struct dbuf *b, uint32_t at)
{
	put_u32_at(b, at, b->n - at - 4);
}

static void abbrevs(struct dbuf *b)
{
	static const uint16_t cu[] = {
		DW_AT_producer, DW_FORM_strp, DW_AT_language, DW_FORM_data2,
		DW_AT_name, DW_FORM_line_strp, DW_AT_comp_dir, DW_FORM_line_strp,
		DW_AT_low_pc, DW_FORM_addr, DW_AT_ranges, DW_FORM_sec_offset,
		DW_AT_stmt_list, DW_FORM_sec_offset, 0, 0,
	};
	static const uint16_t sub[] = {
		DW_AT_name, DW_FORM_strp, DW_AT_decl_file, DW_FORM_udata,
		DW_AT_decl_line, DW_FORM_udata, DW_AT_decl_column, DW_FORM_udata,
		DW_AT_external, DW_FORM_flag_present, DW_AT_low_pc, DW_FORM_addr,
		DW_AT_high_pc, DW_FORM_data4, 0, 0,
	};
	dbuf_uleb(b, 1);
	dbuf_uleb(b, DW_TAG_compile_unit);
	dbuf_byte(b, 1);   /* children */
	for (size_t i = 0; i < sizeof cu / sizeof cu[0]; i++)
		dbuf_uleb(b, cu[i]);
	dbuf_uleb(b, 2);
	dbuf_uleb(b, DW_TAG_subprogram);
	dbuf_byte(b, 0);
	for (size_t i = 0; i < sizeof sub / sizeof sub[0]; i++)
		dbuf_uleb(b, sub[i]);
	dbuf_byte(b, 0);
}

/* The line program unit of u (its header: docs/debug.md §5.2). */
static void line_unit(struct dbuf *b, struct strtab *ls, const struct dbg_image *d,
		      struct unit *u, arena *a)
{
	/* the file numbers first: the header lists every file the rows name */
	struct dbg_row **rows = arena_alloc(a, (u->nfn + 1) * sizeof *rows);
	for (uint32_t k = 0; k < u->nfn; k++) {
		const struct dbg_func *f = &d->funcs[u->fn[k]];
		rows[k] = arena_alloc(a, (f->nrows + 1) * sizeof **rows);
		for (uint32_t i = 0; i < f->nrows; i++) {
			rows[k][i] = f->rows[i];
			if (f->rows[i].file != DBG_NONE)
				rows[k][i].file = file_number(u, a, f->rows[i].file);
		}
	}
	uint32_t at = begin_unit(b);
	dbuf_u16(b, 5);
	dbuf_byte(b, 4);        /* address_size */
	dbuf_byte(b, 0);        /* segment_selector_size */
	uint32_t hl = b->n;
	dbuf_u32(b, 0);         /* header_length, patched below */
	dbuf_byte(b, DWARF_MIN_INST);
	dbuf_byte(b, 1);        /* maximum_operations_per_instruction */
	dbuf_byte(b, 1);        /* default_is_stmt */
	dbuf_byte(b, (uint8_t)(int8_t)DWARF_LINE_BASE);
	dbuf_byte(b, DWARF_LINE_RANGE);
	dbuf_byte(b, DWARF_OPCODE_BASE);
	static const uint8_t lengths[DWARF_OPCODE_BASE - 1] = {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};
	for (int i = 0; i < DWARF_OPCODE_BASE - 1; i++)
		dbuf_byte(b, lengths[i]);
	/* the directories: the compilation's, then each file's own (its path up
	 * to the last slash, as the source map names it); the files by their
	 * last component and directory */
	const char **dirs = arena_alloc(a, (u->nfiles + 1) * sizeof *dirs);
	uint32_t *dlen = arena_alloc(a, (u->nfiles + 1) * sizeof *dlen);
	uint32_t *fdir = arena_alloc(a, (u->nfiles + 1) * sizeof *fdir);
	uint32_t nd = 1;
	dirs[0] = d->comp_dir;
	dlen[0] = (uint32_t)strlen(d->comp_dir);
	for (uint32_t i = 0; i < u->nfiles; i++) {
		const char *path = src_name(a, u->files[i]);
		const char *slash = strrchr(path, '/');
		fdir[i] = 0;
		if (!slash)
			continue;
		uint32_t l = (uint32_t)(slash - path);
		uint32_t k = 1;
		while (k < nd && !(dlen[k] == l && !strncmp(dirs[k], path, l)))
			k++;
		if (k == nd) {
			dirs[nd] = path;
			dlen[nd++] = l;
		}
		fdir[i] = k;
	}
	dbuf_byte(b, 1);        /* directory_entry_format: the path */
	dbuf_uleb(b, DW_LNCT_path);
	dbuf_uleb(b, DW_FORM_line_strp);
	dbuf_uleb(b, nd);
	for (uint32_t k = 0; k < nd; k++)
		dbuf_u32(b, str_add(ls, arena_strndup(a, dirs[k], dlen[k])));
	dbuf_byte(b, 2);        /* file_name_entry_format: path, directory */
	dbuf_uleb(b, DW_LNCT_path);
	dbuf_uleb(b, DW_FORM_line_strp);
	dbuf_uleb(b, DW_LNCT_directory_index);
	dbuf_uleb(b, DW_FORM_udata);
	dbuf_uleb(b, u->nfiles);
	for (uint32_t i = 0; i < u->nfiles; i++) {
		const char *path = src_name(a, u->files[i]);
		const char *slash = strrchr(path, '/');
		dbuf_u32(b, str_add(ls, slash ? slash + 1 : path));
		dbuf_uleb(b, fdir[i]);
	}
	put_u32_at(b, hl, b->n - hl - 4);
	for (uint32_t k = 0; k < u->nfn; k++)
		dwarf_line_program(b, rows[k], d->funcs[u->fn[k]].nrows);
	end_unit(b, at);
}

/* ---- call frames (docs/debug.md §6) -------------------------------------------------- */

#define DW_CFA_advance_loc 0x40
#define DW_CFA_offset 0x80
#define DW_CFA_restore 0xc0
#define DW_CFA_advance_loc1 0x02
#define DW_CFA_advance_loc2 0x03
#define DW_CFA_advance_loc4 0x04
#define DW_CFA_undefined 0x07
#define DW_CFA_def_cfa 0x0c
#define DW_CFA_def_cfa_offset 0x0e
#define ARM_SP 13
#define ARM_LR 14

static void pad4(struct dbuf *b, uint32_t at)
{
	while ((b->n - at) % 4)
		dbuf_byte(b, 0);   /* DW_CFA_nop */
}

static void frames(struct dbuf *b, const struct dbg_image *d)
{
	/* the return address and the stack pointer: lr and sp on Arm, ra (x1)
	 * and sp (x2) on RISC-V */
	unsigned ra = d->machine == EM_RISCV ? 1 : ARM_LR, sp = d->machine == EM_RISCV ? 2 : ARM_SP;
	uint32_t cie = begin_unit(b);
	dbuf_u32(b, 0xFFFFFFFFu);   /* CIE_id */
	dbuf_byte(b, 4);            /* version */
	dbuf_byte(b, 0);            /* augmentation "" */
	dbuf_byte(b, 4);            /* address_size */
	dbuf_byte(b, 0);            /* segment_selector_size */
	dbuf_uleb(b, DWARF_MIN_INST);
	dbuf_sleb(b, -4);
	dbuf_uleb(b, ra);
	dbuf_byte(b, DW_CFA_def_cfa);
	dbuf_uleb(b, sp);
	dbuf_uleb(b, 0);
	pad4(b, cie);
	end_unit(b, cie);
	for (uint32_t i = 0; i < d->nfuncs; i++) {
		const struct dbg_func *f = &d->funcs[i];
		if (!f->has_cfi)
			continue;
		uint32_t at = begin_unit(b);
		dbuf_u32(b, cie);
		dbuf_u32(b, f->addr);
		dbuf_u32(b, f->size);
		if (f->ra_undef) {
			dbuf_byte(b, DW_CFA_undefined);
			dbuf_uleb(b, ra);
		}
		struct dbg_cfi prev;
		memset(&prev, 0, sizeof prev);
		prev.addr = f->addr;
		for (uint32_t k = 0; k < f->ncfi; k++) {
			const struct dbg_cfi *c = &f->cfi[k];
			assert(c->addr >= prev.addr && (c->addr - prev.addr) % DWARF_MIN_INST == 0);
			uint32_t adv = (c->addr - prev.addr) / DWARF_MIN_INST;
			if (adv && adv < 64) {
				dbuf_byte(b, DW_CFA_advance_loc | adv);
			} else if (adv && adv < 256) {
				dbuf_byte(b, DW_CFA_advance_loc1);
				dbuf_byte(b, adv);
			} else if (adv && adv < 65536) {
				dbuf_byte(b, DW_CFA_advance_loc2);
				dbuf_u16(b, adv);
			} else if (adv) {
				dbuf_byte(b, DW_CFA_advance_loc4);
				dbuf_u32(b, adv);
			}
			if (c->cfa != prev.cfa) {
				dbuf_byte(b, DW_CFA_def_cfa_offset);
				dbuf_uleb(b, c->cfa);
			}
			for (uint32_t r = 0; r < DBG_CFI_REGS; r++) {
				int was = (prev.saved >> r) & 1, is = (c->saved >> r) & 1;
				if (is && (!was || prev.at[r] != c->at[r])) {
					dbuf_byte(b, DW_CFA_offset | r);
					dbuf_uleb(b, c->at[r]);
				} else if (was && !is) {
					dbuf_byte(b, DW_CFA_restore | r);
				}
			}
			prev = *c;
		}
		pad4(b, at);
		end_unit(b, at);
	}
}

/* ---- the sections ------------------------------------------------------------------- */

uint32_t dwarf_encode(const struct dbg_image *d, struct dwarf_out *out)
{
	arena *a = d->a;
	/* the units, in the order of their first function */
	struct unit *u = arena_alloc(a, (d->nfuncs + 1) * sizeof *u);
	uint32_t nu = 0;
	for (uint32_t i = 0; i < d->nfuncs; i++) {
		const struct dbg_func *f = &d->funcs[i];
		if (f->file == DBG_NONE || !f->size)
			continue;
		uint32_t k = 0;
		while (k < nu && u[k].src != f->file)
			k++;
		if (k == nu) {
			memset(&u[nu], 0, sizeof u[nu]);
			u[nu].src = f->file;
			u[nu].fn = arena_alloc(a, (d->nfuncs + 1) * sizeof *u[nu].fn);
			u[nu].capfiles = 8;
			u[nu].files = arena_alloc(a, u[nu].capfiles * sizeof *u[nu].files);
			u[nu].files[0] = u[nu].files[1] = f->file;
			u[nu].nfiles = 2;
			nu++;
		}
		u[k].fn[u[k].nfn++] = i;
	}
	struct dbuf abbrev = {a, NULL, 0, 0}, info = {a, NULL, 0, 0}, line = {a, NULL, 0, 0},
		    ar = {a, NULL, 0, 0}, rng = {a, NULL, 0, 0}, frame = {a, NULL, 0, 0};
	struct strtab str, lstr;
	memset(&str, 0, sizeof str);
	memset(&lstr, 0, sizeof lstr);
	str.b.a = lstr.b.a = a;
	abbrevs(&abbrev);

	uint32_t rl = begin_unit(&rng);
	dbuf_u16(&rng, 5);
	dbuf_byte(&rng, 4);
	dbuf_byte(&rng, 0);
	dbuf_u32(&rng, 0);      /* offset_entry_count */
	for (uint32_t k = 0; k < nu; k++) {
		uint32_t stmt = line.n;
		line_unit(&line, &lstr, d, &u[k], a);
		uint32_t ranges = rng.n;
		for (uint32_t j = 0; j < u[k].nfn;) {
			uint32_t lo = d->funcs[u[k].fn[j]].addr;
			uint32_t hi = lo + d->funcs[u[k].fn[j]].size;
			for (j++; j < u[k].nfn && d->funcs[u[k].fn[j]].addr == hi; j++)
				hi += d->funcs[u[k].fn[j]].size;
			dbuf_byte(&rng, DW_RLE_start_length);
			dbuf_u32(&rng, lo);
			dbuf_uleb(&rng, hi - lo);
		}
		dbuf_byte(&rng, DW_RLE_end_of_list);

		uint32_t cu = begin_unit(&info);
		dbuf_u16(&info, 5);
		dbuf_byte(&info, DW_UT_compile);
		dbuf_byte(&info, 4);
		dbuf_u32(&info, 0);     /* debug_abbrev_offset */
		dbuf_uleb(&info, 1);
		dbuf_u32(&info, str_add(&str, d->producer));
		dbuf_u16(&info, DW_LANG_C99);
		dbuf_u32(&info, str_add(&lstr, src_name(a, u[k].src)));
		dbuf_u32(&info, str_add(&lstr, d->comp_dir));
		dbuf_u32(&info, 0);     /* low_pc: the base of no offset pair */
		dbuf_u32(&info, ranges);
		dbuf_u32(&info, stmt);
		for (uint32_t j = 0; j < u[k].nfn; j++) {
			const struct dbg_func *f = &d->funcs[u[k].fn[j]];
			dbuf_uleb(&info, 2);
			dbuf_u32(&info, str_add(&str, f->name));
			dbuf_uleb(&info, 1);    /* declared in the unit's own file */
			dbuf_uleb(&info, f->line);
			dbuf_uleb(&info, f->col);
			dbuf_u32(&info, f->addr);
			dbuf_u32(&info, f->size);
		}
		dbuf_byte(&info, 0);    /* the end of the unit's children */

		uint32_t aa = begin_unit(&ar);
		dbuf_u16(&ar, 2);
		dbuf_u32(&ar, cu);
		dbuf_byte(&ar, 4);
		dbuf_byte(&ar, 0);
		dbuf_u32(&ar, 0);       /* padding to twice the address size */
		for (uint32_t j = 0; j < u[k].nfn; j++) {
			dbuf_u32(&ar, d->funcs[u[k].fn[j]].addr);
			dbuf_u32(&ar, d->funcs[u[k].fn[j]].size);
		}
		dbuf_u32(&ar, 0);
		dbuf_u32(&ar, 0);
		end_unit(&ar, aa);
		end_unit(&info, cu);
	}
	end_unit(&rng, rl);
	uint32_t n = 0;
	out[n++] = (struct dwarf_out){".debug_abbrev", abbrev.b, abbrev.n};
	out[n++] = (struct dwarf_out){".debug_info", info.b, info.n};
	out[n++] = (struct dwarf_out){".debug_str", str.b.b, str.b.n};
	out[n++] = (struct dwarf_out){".debug_line_str", lstr.b.b, lstr.b.n};
	out[n++] = (struct dwarf_out){".debug_line", line.b, line.n};
	out[n++] = (struct dwarf_out){".debug_aranges", ar.b, ar.n};
	out[n++] = (struct dwarf_out){".debug_rnglists", rng.b, rng.n};
	int any = 0;
	for (uint32_t i = 0; i < d->nfuncs; i++)
		any |= d->funcs[i].has_cfi;
	if (any) {
		frames(&frame, d);
		out[n++] = (struct dwarf_out){".debug_frame", frame.b, frame.n};
	}
	assert(n <= DWARF_NSECT);
	return n;
}
