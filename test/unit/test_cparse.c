/* The bundled C parser's interface, src/cparse.h, as tasks 52 and 54 use
 * it (docs/cparse.md §7.5, §10): the literal helpers against C11 6.4.4,
 * the ABIs by name and by arch, and the table of a run over the golden
 * headers. argv[1] is test/cparse. */

#include "check.h"
#include "cparse.h"

#include <string.h>

/* C11 6.4.4.1p5: the type of an integer constant is the first of its
 * list in which its value can be represented. */
static void test_integer_constants(void)
{
	const struct cabi *ilp32 = cabi_default(), *avr = cabi_find("avr");
	static const struct {
		const char *abi, *text;
		int rc, kind;
		uint64_t value;
	} cases[] = {
		{"ilp32", "0", 0, CT_INT, 0},
		{"ilp32", "2147483647", 0, CT_INT, 2147483647u},
		{"ilp32", "2147483648", 0, CT_LLONG, 2147483648u},      /* decimal: never unsigned */
		{"ilp32", "0x7fffffff", 0, CT_INT, 0x7fffffffu},
		{"ilp32", "0x80000000", 0, CT_UINT, 0x80000000u},       /* hexadecimal: unsigned int next */
		{"ilp32", "0xFFFFFFFF", 0, CT_UINT, 0xffffffffu},
		{"ilp32", "0x100000000", 0, CT_LLONG, 0x100000000u},
		{"ilp32", "0xFFFFFFFFFFFFFFFF", 0, CT_ULLONG, UINT64_MAX},
		{"ilp32", "017", 0, CT_INT, 15},
		{"ilp32", "0b101", 0, CT_INT, 5},
		{"ilp32", "1u", 0, CT_UINT, 1},
		{"ilp32", "1L", 0, CT_LONG, 1},
		{"ilp32", "1UL", 0, CT_ULONG, 1},
		{"ilp32", "1lu", 0, CT_ULONG, 1},
		{"ilp32", "1ll", 0, CT_LLONG, 1},
		{"ilp32", "1ULL", 0, CT_ULLONG, 1},
		{"ilp32", "4294967296u", 0, CT_ULLONG, 4294967296u},
		{"ilp32", "4294967296L", 0, CT_LLONG, 4294967296u},
		{"ilp32", "0xFFFFFFFFL", 0, CT_ULONG, 0xffffffffu},
		{"avr", "32767", 0, CT_INT, 32767},
		{"avr", "32768", 0, CT_LONG, 32768},                    /* int is 16 bits */
		{"avr", "0x8000", 0, CT_UINT, 0x8000},
		{"avr", "0xFFFF", 0, CT_UINT, 0xffff},
		{"avr", "0x10000", 0, CT_LONG, 0x10000},
		{"avr", "40000U", 0, CT_UINT, 40000},
		{"avr", "100000U", 0, CT_ULONG, 100000},
		{"avr", "2147483648", 0, CT_LLONG, 2147483648u},
		{"ilp32", "1.5", -1, 0, 0},
		{"ilp32", "1e5", -1, 0, 0},
		{"ilp32", "12abc", -1, 0, 0},
		{"ilp32", "0x", -1, 0, 0},
		{"ilp32", "1lL", -1, 0, 0},
		{"ilp32", "1uu", -1, 0, 0},
		{"ilp32", "08", -1, 0, 0},
		{"ilp32", "99999999999999999999999", -2, 0, 0},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		uint64_t v = 0;
		int kind = 0;
		int rc = cnum_int(cases[i].abi[0] == 'a' ? avr : ilp32, cases[i].text, &v, &kind);
		int as_expected = rc == cases[i].rc && (rc != 0 || (kind == cases[i].kind && v == cases[i].value));
		if (!as_expected)
			fprintf(stderr, "cnum_int(%s, %s): %d, %s, %llu\n", cases[i].abi, cases[i].text, rc,
				ctype_kind_name(kind), (unsigned long long)v);
		CHECK(as_expected);
	}
}

/* C11 6.4.4.4: escapes, and a plain char's value as the ABI's char. */
static void test_characters_and_strings(void)
{
	const struct cabi *sig = cabi_default(), *uns = cabi_find("arm");
	int64_t v;
	CHECK(cchar_value(sig, "'a'", &v) == 0 && v == 97);
	CHECK(cchar_value(sig, "'\\n'", &v) == 0 && v == 10);
	CHECK(cchar_value(sig, "'\\0'", &v) == 0 && v == 0);
	CHECK(cchar_value(sig, "'\\x41'", &v) == 0 && v == 65);
	CHECK(cchar_value(sig, "'\\101'", &v) == 0 && v == 65);
	CHECK(cchar_value(sig, "'\\''", &v) == 0 && v == 39);
	CHECK(cchar_value(sig, "'\\377'", &v) == 0 && v == -1);
	CHECK(cchar_value(uns, "'\\377'", &v) == 0 && v == 255);
	CHECK(cchar_value(sig, "L'\\xff'", &v) == 0 && v == 255);
	CHECK(cchar_value(sig, "'ab'", &v) == 0 && v == 0x6162);
	CHECK(cchar_value(sig, "''", &v) != 0);
	CHECK(cchar_value(sig, "'a", &v) != 0);
	CHECK(cchar_value(sig, "'\\q'", &v) != 0);
	CHECK(cchar_value(sig, "'\\x'", &v) != 0);
	CHECK(cchar_value(sig, "x", &v) != 0);

	char buf[32];
	size_t n = 0;
	CHECK(cstring_bytes("\"a\\tb\\x41\\101\\0z\"", buf, sizeof buf, &n) == 0 && n == 7 &&
	      !memcmp(buf, "a\tbAA\0z", 7));
	CHECK(cstring_bytes("u8\"\\u00e9\"", buf, sizeof buf, &n) == 0 && n == 9 && !memcmp(buf + 7, "\xc3\xa9", 2));
	n = 0;
	CHECK(cstring_bytes("\"\\u20ac\\U0001F600\"", buf, sizeof buf, &n) == 0 && n == 7 &&
	      !memcmp(buf, "\xe2\x82\xac\xf0\x9f\x98\x80", 7));
	n = 0;
	CHECK(cstring_bytes("\"unterminated", buf, sizeof buf, &n) != 0);
	CHECK(cstring_bytes("\"bad \\q\"", buf, sizeof buf, &n) != 0);
	CHECK(cstring_bytes("no quote", buf, sizeof buf, &n) != 0);
	CHECK(cstring_bytes("\"too long for the buffer\"", buf, 4, &n) != 0);
}

static void test_abis(void)
{
	char defs[200];
	CHECK(!strcmp(cabi_default()->name, "ilp32"));
	CHECK(cabi_find("avr") && cabi_find("avr")->size[CT_INT] == 2 && cabi_find("avr")->ptr_size == 2);
	CHECK(cabi_find("rv32") && cabi_find("rv32")->size[CT_LDOUBLE] == 16);
	CHECK(cabi_find("arm") && cabi_find("arm")->short_enums && !cabi_find("arm")->char_signed);
	CHECK(cabi_find("vax") == NULL);
	CHECK(cabi_of_arch("Avr25") == cabi_find("avr"));
	CHECK(cabi_of_arch("Avr5") == cabi_find("avr"));
	CHECK(cabi_of_arch("ArmV6m") == cabi_find("arm"));
	CHECK(cabi_of_arch("ArmV8mMain") == cabi_find("arm"));
	CHECK(cabi_of_arch("Rv32imc") == cabi_find("rv32"));
	CHECK(cabi_of_arch("Riscv32") == cabi_find("rv32"));
	CHECK(cabi_of_arch("X86") == NULL);
	cabi_arch_defines("ArmV6m", defs, sizeof defs);
	CHECK(strstr(defs, "#define __ARM_ARCH 6\n") && strstr(defs, "__ARM_ARCH_6M__"));
	cabi_arch_defines("ArmV8mMain", defs, sizeof defs);
	CHECK(strstr(defs, "__ARM_ARCH_8M_MAIN__"));
	cabi_arch_defines("ArmV8mBase", defs, sizeof defs);
	CHECK(strstr(defs, "__ARM_ARCH_8M_BASE__"));
	cabi_arch_defines("Avr25", defs, sizeof defs);
	CHECK(!strcmp(defs, "#define __AVR_ARCH__ 25\n"));
	cabi_arch_defines("Rv32imac", defs, sizeof defs);
	CHECK(strstr(defs, "__riscv_mul") && strstr(defs, "__riscv_atomic") && strstr(defs, "__riscv_compressed") &&
	      !strstr(defs, "__riscv_32e"));
	cabi_arch_defines("Rv32ec", defs, sizeof defs);
	CHECK(strstr(defs, "__riscv_32e") && strstr(defs, "__riscv_compressed") && !strstr(defs, "__riscv_mul"));
	cabi_arch_defines("Mips", defs, sizeof defs);
	CHECK(defs[0] == 0);
	CHECK(!strcmp(ctype_kind_name(CT_ULLONG), "unsigned long long") && !strcmp(ctype_kind_name(99), "?"));
	CHECK(cparse_builtin_header("stdint.h") && cparse_builtin_header("sys/cdefs.h") &&
	      !cparse_builtin_header("windows.h"));
}

/* The table of a run, read the way a consumer reads it. */
static void test_table(const char *dir)
{
	char path[1200], path2[1200], text[400];
	snprintf(path, sizeof path, "%s/layout/inc/basic.h", dir);
	snprintf(path2, sizeof path2, "%s/decl/function_pointers.h", dir);
	const char *headers[] = {path, path2};
	const char *defs[] = {"FROM_TEST=7", "FLAG"};
	struct cparse_opts o = {.abi = cabi_find("arm"), .defs = defs, .ndefs = 2};
	struct cparse t;
	diag_reset();
	CHECK(cparse_run(&t, &o, headers, 2) == 0);
	CHECK(diag_error_count() == 0);
	CHECK(t.abi == cabi_find("arm"));
	CHECK(t.nfiles == 2 && t.ntokens > 100);

	/* struct padding_tail { int i; char c; }: AAPCS32, 8 bytes aligned to 4 */
	const struct cdecl *d = cparse_find(&t, "padding_tail", CD_STRUCT);
	CHECK(d && d->type->kind == CT_STRUCT);
	if (d) {
		const struct crecord *r = d->type->rec;
		uint64_t size;
		uint32_t align;
		CHECK(r->complete && r->laid_out && r->size == 8 && r->align == 4 && r->nfields == 2);
		CHECK(!strcmp(r->fields[1].name, "c") && r->fields[1].offset == 4 && r->fields[1].bit_width == -1);
		CHECK(ctype_layout(&t, d->type, &size, &align) == 0 && size == 8 && align == 4);
		CHECK(!d->builtin);
	}
	/* enum small { SMALL_A, SMALL_B } is one byte where enums are short */
	d = cparse_find(&t, "small", CD_ENUM);
	CHECK(d && d->type->en->underlying == CT_UCHAR && d->type->en->nitems == 2 &&
	      d->type->en->items[1].value == 1);
	/* typedef int vector_t[5]; */
	d = cparse_find(&t, "vector_t", CD_TYPEDEF);
	CHECK(d && d->type->kind == CT_TYPEDEF && ctype_resolve(d->type)->kind == CT_ARRAY &&
	      ctype_resolve(d->type)->count == 5);
	/* void (*signal(int sig, void (*func)(int)))(int); */
	d = cparse_find(&t, "signal", CD_FUNC);
	CHECK(d && d->type->kind == CT_FUNC && d->type->nparams == 2 && !d->type->variadic);
	if (d) {
		CHECK(!strcmp(ctype_text(d->type, d->name, text, sizeof text),
			      "void (*signal(int sig, void (*func)(int)))(int)"));
		CHECK(d->type->base->kind == CT_PTR && d->type->base->base->kind == CT_FUNC);
		CHECK(!strcmp(ctype_text(d->type->params[1].type, NULL, text, sizeof text), "void (*)(int)"));
		uint64_t size;
		uint32_t align;
		CHECK(ctype_layout(&t, d->type, &size, &align) != 0);   /* a function has no size */
		CHECK(ctype_layout(&t, d->type->base, &size, &align) == 0 && size == 4);
	}
	CHECK(cparse_find(&t, "signal", CD_VAR) == NULL);
	CHECK(cparse_find(&t, "signal", -1) != NULL);
	CHECK(cparse_find(&t, "no_such_name", -1) == NULL);
	/* a macro of the command line is no declaration of the headers */
	CHECK(cparse_find(&t, "FROM_TEST", -1) == NULL);
	/* <stdint.h> was not included: nothing of it is in the table */
	CHECK(cparse_find(&t, "uint32_t", -1) == NULL);
	cparse_free(&t);

	/* a header that is not there: -1, and an error through diag */
	const char *missing[] = {"/no/such/dir/header.h"};
	diag_reset();
	CHECK(cparse_run(&t, &o, missing, 1) == -1);
	CHECK(diag_error_count() == 1);
	CHECK(t.ndecls == 0);
	cparse_free(&t);
	diag_reset();
}

static void test_toml(const char *dir)
{
	char path[1200], want[1300];
	const char *dirs[4];
	arena a = {0};
	diag_reset();
	snprintf(path, sizeof path, "%s/proj/mote.toml", dir);
	CHECK(cparse_toml_headers(path, &a, dirs, 4) == 2);
	snprintf(want, sizeof want, "%s/proj/inc", dir);
	CHECK(!strcmp(dirs[0], want));
	snprintf(want, sizeof want, "%s/proj/inc/more", dir);
	CHECK(!strcmp(dirs[1], want));
	/* more directories than the caller has room for: an error naming the limit */
	CHECK(cparse_toml_headers(path, &a, dirs, 1) == -1);
	CHECK(diag_error_count() == 1);
	diag_reset();
	snprintf(path, sizeof path, "%s/proj_bad/mote.toml", dir);
	CHECK(cparse_toml_headers(path, &a, dirs, 4) == -1);
	diag_reset();
	snprintf(path, sizeof path, "%s/no_such_project/mote.toml", dir);
	CHECK(cparse_toml_headers(path, &a, dirs, 4) == -1);
	diag_reset();
	arena_free(&a);
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: test_cparse TEST_CPARSE_DIR\n");
		return 2;
	}
	test_integer_constants();
	test_characters_and_strings();
	test_abis();
	test_table(argv[1]);
	test_toml(argv[1]);
	return CHECK_DONE();
}
