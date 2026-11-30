/* The DWARF encoders (docs/debug.md §5, §10): LEB128 against a decoder
 * of this file's own, the line program against the reader's decoder
 * (elf_read.c, which shares no code with the writer) on the edge cases —
 * line steps outside the special opcodes' range, address advances past
 * it and past const_add_pc's, file numbers above 127, gaps that end a
 * sequence, instructions with no position, the prologue's end — and a
 * whole ELF file of a made-up image, written and read back with its
 * checks passing. */

#define _XOPEN_SOURCE 700  /* POSIX: open_memstream */

#include "check.h"

#include "diag.h"
#include "elf.h"

#include <stdlib.h>
#include <string.h>

static uint64_t uleb(const uint8_t *b, uint32_t *i)
{
	uint64_t v = 0;
	for (unsigned sh = 0;; sh += 7) {
		uint8_t x = b[(*i)++];
		v |= (uint64_t)(x & 0x7F) << sh;
		if (!(x & 0x80))
			return v;
	}
}

static int64_t sleb(const uint8_t *b, uint32_t *i)
{
	int64_t v = 0;
	unsigned sh = 0;
	uint8_t x;
	do {
		x = b[(*i)++];
		v |= (int64_t)((uint64_t)(x & 0x7F) << sh);
		sh += 7;
	} while (x & 0x80);
	if (sh < 64 && (x & 0x40))
		v |= (int64_t)(~(uint64_t)0 << sh);
	return v;
}

static void test_leb(arena *a)
{
	static const uint64_t us[] = {0, 1, 127, 128, 129, 255, 16383, 16384, 624485, 0xFFFFFFFFu,
				      0xFFFFFFFFFFFFFFFFull};
	static const int64_t ss[] = {0, 1, -1, 63, 64, -64, -65, 127, -128, 8191, -8192, -123456,
				     INT64_MAX, INT64_MIN};
	struct dbuf b = {a, NULL, 0, 0};
	for (size_t i = 0; i < sizeof us / sizeof us[0]; i++)
		dbuf_uleb(&b, us[i]);
	for (size_t i = 0; i < sizeof ss / sizeof ss[0]; i++)
		dbuf_sleb(&b, ss[i]);
	uint32_t k = 0;
	for (size_t i = 0; i < sizeof us / sizeof us[0]; i++)
		CHECK(uleb(b.b, &k) == us[i]);
	for (size_t i = 0; i < sizeof ss / sizeof ss[0]; i++)
		CHECK(sleb(b.b, &k) == ss[i]);
	CHECK(k == b.n);
	/* the encodings themselves (DWARF 5, §7.6's examples) */
	struct dbuf c = {a, NULL, 0, 0};
	dbuf_uleb(&c, 624485);
	CHECK(c.n == 3 && c.b[0] == 0xE5 && c.b[1] == 0x8E && c.b[2] == 0x26);
	struct dbuf d = {a, NULL, 0, 0};
	dbuf_sleb(&d, -123456);
	CHECK(d.n == 3 && d.b[0] == 0xC0 && d.b[1] == 0xBB && d.b[2] == 0x78);
	struct dbuf e = {a, NULL, 0, 0};
	dbuf_sleb(&e, -128);
	CHECK(e.n == 2 && e.b[0] == 0x80 && e.b[1] == 0x7F);
}

static const uint8_t lengths[DWARF_OPCODE_BASE - 1] = {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};

static int decode(const struct dbuf *b, struct elf_lrow *rows, uint32_t max)
{
	return elf_line_rows(b->b, b->n, DWARF_MIN_INST, DWARF_LINE_BASE, DWARF_LINE_RANGE,
			     DWARF_OPCODE_BASE, lengths, rows, max);
}

static struct dbg_row row(uint32_t addr, uint32_t size, uint32_t file, uint32_t line, uint32_t col)
{
	struct dbg_row r = {addr, (uint8_t)size, 0, file, line, col};
	return r;
}

static void test_lines(arena *a)
{
	struct dbg_row r[400];
	uint32_t n = 0;
	r[n++] = row(0x1000, 2, 1, 10, 5);
	r[n] = row(0x1002, 2, 1, 10, 5);      /* the same position: no row of its own */
	r[n++].flags = DBG_PROLOGUE_END;      /* but the prologue's end gets one */
	r[n++] = row(0x1004, 4, 1, 110, 1);   /* +100 lines: advance_line */
	r[n++] = row(0x1008, 2, 1, 60, 2);    /* -50 */
	r[n++] = row(0x100A, 2, 200, 61, 3);  /* file 200: a two-byte LEB128 */
	r[n++] = row(0x100C, 2, DBG_NONE, 0, 0);  /* no position: covered by the row before */
	for (uint32_t i = 0; i < 20; i++)     /* 40 bytes on one line ... */
		r[n++] = row(0x100E + 2 * i, 2, 200, 62, 3);
	r[n++] = row(0x1036, 2, 1, 63, 4);    /* ... then a step of 20 units: const_add_pc */
	for (uint32_t i = 0; i < 200; i++)    /* 800 bytes on one line ... */
		r[n++] = row(0x1038 + 4 * i, 4, 1, 64, 4);
	r[n++] = row(0x1358, 2, 1, 63, 4);    /* ... then 400 units: advance_pc */
	r[n++] = row(0x2000, 2, 1, 70, 1);    /* a gap: a second sequence */
	r[n++] = row(0x2002, 2, 1, 70, 1);
	struct dbuf b = {a, NULL, 0, 0};
	dwarf_line_program(&b, r, n);
	struct elf_lrow out[64];
	int k = decode(&b, out, 64);
	static const struct {
		uint32_t addr, file, line, col;
		uint8_t end, pe;
	} want[] = {
		{0x1000, 1, 10, 5, 0, 0}, {0x1002, 1, 10, 5, 0, 1}, {0x1004, 1, 110, 1, 0, 0},
		{0x1008, 1, 60, 2, 0, 0}, {0x100A, 200, 61, 3, 0, 0}, {0x100E, 200, 62, 3, 0, 0},
		{0x1036, 1, 63, 4, 0, 0}, {0x1038, 1, 64, 4, 0, 0}, {0x1358, 1, 63, 4, 0, 0},
		{0x135A, 1, 63, 4, 1, 0}, {0x2000, 1, 70, 1, 0, 0}, {0x2004, 1, 70, 1, 1, 0},
	};
	CHECK(k == (int)(sizeof want / sizeof want[0]));
	for (int i = 0; i < k && i < (int)(sizeof want / sizeof want[0]); i++) {
		CHECK(out[i].addr == want[i].addr);
		CHECK(out[i].end == want[i].end);
		CHECK(out[i].prologue_end == want[i].pe);
		if (!want[i].end) {
			CHECK(out[i].file == want[i].file);
			CHECK(out[i].line == want[i].line);
			CHECK(out[i].col == want[i].col);
		}
	}
	/* every opcode form appears: advance_line, set_file's LEB128, const_add_pc, advance_pc */
	int saw_cadd = 0, saw_apc = 0;
	for (uint32_t i = 0; i < b.n; i++) {
		saw_cadd |= b.b[i] == DW_LNS_const_add_pc;
		saw_apc |= b.b[i] == DW_LNS_advance_pc;
	}
	CHECK(saw_cadd && saw_apc);
	/* a malformed program: an extended opcode longer than the bytes */
	static const uint8_t bad[] = {0, 9, DW_LNE_set_address, 1, 2};
	CHECK(elf_line_rows(bad, sizeof bad, 2, -5, 14, 13, lengths, out, 64) < 0);
}

/* A made-up image: two functions in one file, the second with a literal
 * pool, a .data, a .bss and a static; written, then read back. */
static void test_elf(arena *a)
{
	static const char src[] = "fn f() {\n    x\n}\nfn g() {\n    y\n    z\n}\n";
	uint32_t file = diag_add_file("unit.gyr", src, sizeof src - 1);
	static uint8_t text[64], data[4] = {1, 2, 3, 4};
	struct dbg_image d;
	memset(&d, 0, sizeof d);
	d.a = a;
	d.machine = EM_ARM;
	d.flags = ELF_EF_ARM_EABI5 | ELF_EF_ARM_SOFT_FLOAT;
	d.entry = 0x10000001;
	d.comp_dir = "/nowhere";
	d.producer = "gyr";
	d.sects[d.nsects++] = (struct dbg_sect){".text", 0, 1, 0, 0x10000000, 0x10000000, 40, text};
	d.sects[d.nsects++] = (struct dbg_sect){".data", 0, 0, 1, 0x20000000, 0x10000028, 4, data};
	d.sects[d.nsects++] = (struct dbg_sect){".bss", 1, 0, 1, 0x20000004, 0x20000004, 8, NULL};
	struct dbg_func fns[2];
	memset(fns, 0, sizeof fns);
	struct dbg_row r1[3] = {row(0x10000000, 2, file, 1, 4), row(0x10000002, 2, file, 2, 5),
				row(0x10000004, 2, file, 3, 1)};
	r1[1].flags = DBG_PROLOGUE_END;
	struct dbg_row r2[4] = {row(0x10000008, 2, file, 5, 5), row(0x1000000a, 4, file, 6, 5),
				row(0x1000000e, 2, file, 6, 5), row(0x10000018, 2, file, 7, 1)};
	struct dbg_range pool = {0x10000010, 0x10000018};
	struct dbg_cfi cfi = {0x1000000a, 8, (1u << 4) | (1u << 14), {0}};
	cfi.at[4] = 2;
	cfi.at[14] = 1;
	fns[0] = (struct dbg_func){"f", 0x10000000, 6, 0, 1, 0, file, 1, 4, r1, 3, NULL, 0, NULL, 0};
	fns[1] = (struct dbg_func){"g", 0x10000008, 0x12, 0, 1, 0, file, 4, 4, r2, 4, &pool, 1, &cfi, 1};
	d.funcs = fns;
	d.nfuncs = 2;
	struct dbg_static st = {"counter", 0x20000004, 4, 2};
	d.statics = &st;
	d.nstatics = 1;
	char *text_out = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&text_out, &len);
	CHECK(f && elf_write(&d, f) == 0);
	fclose(f);
	char *dump = NULL;
	size_t dl = 0;
	FILE *o = open_memstream(&dump, &dl);
	CHECK(elf_dump((const uint8_t *)text_out, len, o, NULL) == 0);
	fclose(o);
	CHECK(strstr(dump, "check: ok, 1 units, 2 functions") != NULL);
	CHECK(strstr(dump, "fn g 0x10000008..0x1000001a decl 1:4:4") != NULL);
	CHECK(strstr(dump, "0x10000002 unit.gyr:2:5 prologue_end") != NULL);
	CHECK(strstr(dump, "load vma 0x20000000 lma 0x10000028 file 4 mem 4 rw-") != NULL);
	CHECK(strstr(dump, "r4@cfa-8 r14@cfa-4") != NULL);
	CHECK(strstr(dump, "0x20000004      4 object global counter") != NULL);
	if (check_failures)
		fputs(dump, stderr);
	free(dump);
	/* a lookup by file and line, and one that finds nothing */
	o = open_memstream(&dump, &dl);
	CHECK(elf_dump((const uint8_t *)text_out, len, o, "unit.gyr:6") == 0);
	CHECK(elf_dump((const uint8_t *)text_out, len, o, "unit.gyr:99") == 1);
	fclose(o);
	CHECK(strstr(dump, "unit.gyr:6: 0x1000000a in g") != NULL);
	CHECK(strstr(dump, "unit.gyr:99: no line table row") != NULL);
	free(dump);
	/* a check that fails: g's rows stop short of its code */
	free(text_out);
	text_out = NULL;
	fns[1].nrows = 2;
	f = open_memstream(&text_out, &len);
	elf_write(&d, f);
	fclose(f);
	o = open_memstream(&dump, &dl);
	CHECK(elf_dump((const uint8_t *)text_out, len, o, NULL) == 1);
	fclose(o);
	CHECK(strstr(dump, "check: fn g: 10 bytes of code, 6 covered by line rows") != NULL);
	free(dump);
	/* not an ELF file */
	o = open_memstream(&dump, &dl);
	CHECK(elf_dump((const uint8_t *)"hello", 5, o, NULL) == 1);
	fclose(o);
	free(dump);
	free(text_out);
}

int main(void)
{
	arena a = {0};
	test_leb(&a);
	test_lines(&a);
	test_elf(&a);
	arena_free(&a);
	diag_reset();
	return CHECK_DONE();
}
