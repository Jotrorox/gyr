/* The relocatable object and archive writer (docs/export.md §3, §9)
 * against the linker's reader (link.c, which shares no code with it):
 * an Arm object with REL relocations (the addend in the word) and an RV32
 * object with RELA ones (the addend in the entry, what the RV32 follow-up
 * of §7 uses), each in an archive whose member names are long enough for
 * the long-name table; both linked at fixed addresses, the relocated
 * words checked against the relocations' formulas (ELF for the Arm
 * Architecture: R_ARM_ABS32 = S + A; the RISC-V psABI: R_RISCV_32 =
 * S + A); the archive walk pulls a member in by a global it defines; and
 * the limits. */

#define _XOPEN_SOURCE 700  /* POSIX: open_memstream */

#include "check.h"

#include "diag.h"
#include "elf.h"
#include "link.h"

#include <stdlib.h>
#include <string.h>

#define R_RISCV_32 1

static uint32_t rd32(const uint8_t *b)
{
	return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

/* An object: .text of 8 bytes (two words), .data of 8; text word 1 holds
 * the address of .data + 4 (REL: 4 in the word; RELA: 4 in the entry),
 * data word 0 the address of the global function f at .text + 0 (Arm:
 * its Thumb bit from the symbol); an undefined global ext; f global. */
static void make(arena *a, struct obj_file *o, int rv)
{
	static uint8_t text[8], data[8];
	memset(text, 0, sizeof text);
	memset(data, 0, sizeof data);
	if (!rv)
		text[4] = 4;   /* REL: the addend is the word's */
	memset(o, 0, sizeof *o);
	o->a = a;
	o->machine = rv ? EM_RISCV : EM_ARM;
	o->flags = rv ? 1 : ELF_EF_ARM_EABI5 | ELF_EF_ARM_SOFT_FLOAT;
	o->rela = (uint8_t)rv;
	o->file = rv ? "v.gyr" : "a.gyr";
	o->sects[o->nsects++] = (struct obj_sect){".text", ELF_SHT_PROGBITS, ELF_SHF_ALLOC | ELF_SHF_EXEC,
						  4, 8, text};
	o->sects[o->nsects++] = (struct obj_sect){".data", ELF_SHT_PROGBITS, ELF_SHF_ALLOC | ELF_SHF_WRITE,
						  4, 8, data};
	o->sects[o->nsects++] = (struct obj_sect){".bss", ELF_SHT_NOBITS, ELF_SHF_ALLOC | ELF_SHF_WRITE,
						  4, 12, NULL};
	o->syms = arena_alloc(a, 4 * sizeof *o->syms);
	o->syms[o->nsyms++] = (struct obj_sym){"f", rv ? 0 : 1, 8, ELF_STB_GLOBAL, ELF_STT_FUNC, 1};
	o->syms[o->nsyms++] = (struct obj_sym){"local_word", 4, 4, ELF_STB_LOCAL, ELF_STT_OBJECT, 2};
	o->syms[o->nsyms++] = (struct obj_sym){"ext", 0, 0, ELF_STB_GLOBAL, ELF_STT_NOTYPE, 0};
	o->syms[o->nsyms++] = (struct obj_sym){"hook", rv ? 4 : 5, 2, ELF_STB_WEAK, ELF_STT_FUNC, 1};
	o->rels = arena_alloc(a, 2 * sizeof *o->rels);
	o->rels[o->nrels++] = (struct obj_rel){0, 4, OBJ_SECT_SYM | 1, rv ? R_RISCV_32 : R_ARM_ABS32,
					       rv ? 4 : 0};
	o->rels[o->nrels++] = (struct obj_rel){1, 0, 0, rv ? R_RISCV_32 : R_ARM_ABS32, 0};
}

static void test_object(int rv)
{
	arena a = {0};
	struct obj_file o;
	make(&a, &o, rv);
	struct dbuf ob = {&a, NULL, 0, 0}, ab = {&a, NULL, 0, 0};
	CHECK(obj_encode(&o, &ob) == 0);
	/* the ELF header: ET_REL, the machine, no program headers */
	CHECK(ob.n > 52 && !memcmp(ob.b, "\177ELF\1\1\1", 7));
	CHECK(ob.b[16] == 1 && ob.b[17] == 0);
	CHECK((ob.b[18] | ob.b[19] << 8) == (rv ? EM_RISCV : EM_ARM));
	CHECK(rd32(ob.b + 28) == 0 && ob.b[44] == 0);
	/* an archive: two members, one name long enough for the "//" table */
	const char *syms_a[] = {"f", "hook"};
	struct ar_member m[2] = {
		{"a_member_with_a_long_name.o", ob.b, ob.n, syms_a, 2},
		{"odd.o", (const uint8_t *)"x", 1, NULL, 0},
	};
	CHECK(ar_encode(&a, m, 2, &ab) == 0);
	CHECK(!memcmp(ab.b, "!<arch>\n/ ", 10));
	CHECK(ab.n % 2 == 0);
	/* the reader takes the archive member apart */
	char *dump = NULL;
	size_t dn = 0;
	FILE *f = open_memstream(&dump, &dn);
	(void)link_dump_mem("t.a", ab.b, ab.n, f);   /* member 2 is no ELF file: said so */
	fclose(f);
	CHECK(dump && strstr(dump, "a_member_with_a_long_name.o"));
	CHECK(dump && strstr(dump, rv ? "R_RISCV_32" : "R_ARM_ABS32"));
	free(dump);
	/* linked: the walk pulls the member in for f; the words relocated */
	arena b = {0};
	struct link *L = link_new(&b, rv ? LINK_RV32 : LINK_THUMB, 0);
	struct ar_member one = {"a_member_with_a_long_name.o", ob.b, ob.n, syms_a, 2};
	struct dbuf ab1 = {&b, NULL, 0, 0};
	CHECK(ar_encode(&b, &one, 1, &ab1) == 0);
	CHECK(link_add_mem(L, "one.a", ab1.b, ab1.n) == 0);
	link_want(L, "f", "the test");
	link_want(L, "ext", "the test");
	CHECK(link_resolve(L) != 0);   /* ext: nothing defines it */
	arena c = {0};
	L = link_new(&c, rv ? LINK_RV32 : LINK_THUMB, 0);
	CHECK(link_add_mem(L, "one.a", ab1.b, ab1.n) == 0);
	link_want(L, "f", "the test");
	link_provide(L, "ext");
	CHECK(link_resolve(L) == 0);
	CHECK(link_size(L, LINK_FLASH) == 8 && link_size(L, LINK_DATA) == 8 &&
	      link_size(L, LINK_BSS) == 12);
	uint32_t base[LINK__NREGIONS] = {0x10000000u, 0x20000000u, 0x20000100u};
	CHECK(link_place(L, base) == 0);
	CHECK(link_define(L, "ext", 0x10000400u, 1) == 0);
	CHECK(link_relocate(L) == 0);
	const uint8_t *t = link_bytes(L, LINK_FLASH), *d = link_bytes(L, LINK_DATA);
	CHECK(t && rd32(t + 4) == 0x20000004u);                    /* .data + 4 */
	CHECK(d && rd32(d) == (rv ? 0x10000000u : 0x10000001u));   /* f, Thumb bit on Arm */
	uint32_t at = 0;
	CHECK(link_symbol(L, "hook", &at) == 0 && at == (rv ? 0x10000004u : 0x10000005u));
	arena_free(&a);
	arena_free(&b);
	arena_free(&c);
}

static void test_limits(void)
{
	arena a = {0};
	struct obj_file o;
	make(&a, &o, 0);
	struct dbuf ob = {&a, NULL, 0, 0};
	o.nsects = OBJ_MAX_SECTS + 1;
	CHECK(obj_encode(&o, &ob) == -1);
	make(&a, &o, 0);
	o.nsyms = OBJ_MAX_SYMS + 1;
	CHECK(obj_encode(&o, &ob) == -1);
	make(&a, &o, 0);
	o.nrels = OBJ_MAX_RELS + 1;
	CHECK(obj_encode(&o, &ob) == -1);
	struct ar_member m = {"x.o", (const uint8_t *)"", 0, NULL, 0};
	CHECK(ar_encode(&a, &m, AR_MAX_MEMBERS + 1, &ob) == -1);
	arena_free(&a);
}

int main(void)
{

	test_object(0);
	test_object(1);
	test_limits();
	return CHECK_DONE();
}
