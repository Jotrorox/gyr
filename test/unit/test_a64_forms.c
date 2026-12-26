/* Every instruction form of the AArch64 encoder (src/a64_enc.c) against
 * llvm-objdump (docs/host.md, Phase 4 task 79).
 *
 * The table below calls each encoder entry point of src/a64_enc.h in each
 * of its forms (both widths, every FP size and NEON arrangement it takes,
 * the shift and extend kinds, sp and zr, the offsets' ends) and states in
 * assembly what the call means. test/a64/objdump.sh assembled that text
 * with LLVM's assembler, disassembled the object with llvm-objdump and
 * committed the output as test/a64/forms.objdump. This test needs no LLVM:
 *
 *   test_a64_forms HEADER FIXTURE
 *     row i's word is the word at address 4*i of the fixture (the encoder
 *     makes what LLVM's assembler made of the text), a64_disasm prints
 *     what llvm-objdump printed (tabs as spaces, the <symbol> and // notes
 *     left out), and every `uint32_t a64_NAME(` of HEADER is called by
 *     some row (in the spirit of test_ir's every-opcode rule).
 *   test_a64_forms --source   the assembly source objdump.sh assembles
 *   test_a64_forms --list     gyr's own listing of the table
 *
 * A pc-relative page address cannot be resolved by an assembler without a
 * linker, so adrp's rows go to the assembler as .inst words with their
 * text in a comment; their decoding is still llvm-objdump's. */

#include "a64_enc.h"
#include "check.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FORMS_MAX 2048
#define TEXT_MAX 96
#define NAMES_MAX 512

struct form {
	char call[TEXT_MAX];
	char text[TEXT_MAX];
	uint32_t word;
	int raw; /* assemble as .inst (adrp) */
};

static struct form forms[FORMS_MAX];
static int nforms;

#if defined(__GNUC__)
#define PRINTF_LIKE(f, a) __attribute__((format(printf, f, a)))
#else
#define PRINTF_LIKE(f, a)
#endif

PRINTF_LIKE(4, 0) static void vrow(const char *call, uint32_t word, int raw, const char *fmt, va_list ap)
{
	if (nforms >= FORMS_MAX) {
		fprintf(stderr, "test_a64_forms: more than FORMS_MAX (%d) rows\n", FORMS_MAX);
		exit(2);
	}
	struct form *f = &forms[nforms++];
	snprintf(f->call, sizeof f->call, "%s", call);
	vsnprintf(f->text, sizeof f->text, fmt, ap);
	f->word = word;
	f->raw = raw;
}

PRINTF_LIKE(3, 4) static void row(const char *call, uint32_t word, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vrow(call, word, 0, fmt, ap);
	va_end(ap);
}

PRINTF_LIKE(3, 4) static void row_raw(const char *call, uint32_t word, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vrow(call, word, 1, fmt, ap);
	va_end(ap);
}

/* T(call, text...): one row whose name is the call's text. */
#define T(call, ...) row(#call, call, __VA_ARGS__)

static uint32_t bm(uint64_t v, int sf)
{
	uint32_t imm13 = 0;
	if (!a64_encode_bitmask(v, sf, &imm13)) {
		fprintf(stderr, "test_a64_forms: %#llx is no bitmask immediate\n", (unsigned long long)v);
		exit(2);
	}
	return imm13;
}

static const char *const arr_name[8] = {"8b", "16b", "4h", "8h", "2s", "4s", "1d", "2d"};
static const char es_char[4] = {'b', 'h', 's', 'd'};
static const char *const fp_char = "sdq";
static const char *const cond_name[16] = {"eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc",
					  "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"};
static const char *const shift_name[4] = {"lsl", "lsr", "asr", "ror"};
static const char *const ext_name[8] = {"uxtb", "uxth", "uxtw", "uxtx", "sxtb", "sxth", "sxtw", "sxtx"};

/* ---- 2. Data processing (immediate) ---------------------------------------- */

static void dp_imm(void)
{
	T(a64_add_imm(1, A64_X0, A64_X1, 42, 0), "add x0, x1, #42");
	T(a64_add_imm(0, A64_W2, A64_W3, 100, 1), "add w2, w3, #100, lsl #12");
	T(a64_add_imm(1, A64_SP, A64_X5, 4095, 0), "add sp, x5, #4095");
	T(a64_add_imm(1, A64_X29, A64_SP, 16, 0), "add x29, sp, #16");
	T(a64_adds_imm(1, A64_X4, A64_X5, 0xfff, 0), "adds x4, x5, #4095");
	T(a64_adds_imm(0, A64_W4, A64_WSP, 1, 1), "adds w4, wsp, #1, lsl #12");
	T(a64_sub_imm(1, A64_SP, A64_SP, 32, 0), "sub sp, sp, #32");
	T(a64_sub_imm(0, A64_W1, A64_W2, 0, 0), "sub w1, w2, #0");
	T(a64_sub_imm(1, A64_SP, A64_SP, 1, 1), "sub sp, sp, #1, lsl #12");
	T(a64_subs_imm(0, A64_W6, A64_W7, 1, 0), "subs w6, w7, #1");
	T(a64_subs_imm(1, A64_X6, A64_SP, 8, 0), "subs x6, sp, #8");
	T(a64_cmp_imm(1, A64_X8, 123, 0), "cmp x8, #123");
	T(a64_cmp_imm(0, A64_W8, 4095, 1), "cmp w8, #4095, lsl #12");
	T(a64_cmp_imm(1, A64_SP, 0, 0), "cmp sp, #0");
	T(a64_cmn_imm(0, A64_W9, 7, 1), "cmn w9, #7, lsl #12");
	T(a64_cmn_imm(1, A64_X9, 1, 0), "cmn x9, #1");
	T(a64_mov_sp(1, A64_X29, A64_SP), "mov x29, sp");
	T(a64_mov_sp(1, A64_SP, A64_X0), "mov sp, x0");
	T(a64_mov_sp(0, A64_WSP, A64_W3), "mov wsp, w3");

	T(a64_and_imm(1, A64_X0, A64_X1, bm(0xff, 1)), "and x0, x1, #0xff");
	T(a64_and_imm(0, A64_W0, A64_W1, bm(0xffff, 0)), "and w0, w1, #0xffff");
	T(a64_and_imm(1, A64_SP, A64_X1, bm(0xfffffffffffffff0ULL, 1)), "and sp, x1, #0xfffffffffffffff0");
	T(a64_and_imm(0, A64_W3, A64_W4, bm(0x80000001u, 0)), "and w3, w4, #0x80000001");
	T(a64_orr_imm(1, A64_X2, A64_X3, bm(0x5555555555555555ULL, 1)), "orr x2, x3, #0x5555555555555555");
	T(a64_orr_imm(0, A64_W2, A64_W3, bm(0x0f0f0f0fu, 0)), "orr w2, w3, #0xf0f0f0f");
	T(a64_orr_imm(1, A64_X5, A64_XZR, bm(0x00ff00ff00ff00ffULL, 1)), "orr x5, xzr, #0xff00ff00ff00ff");
	T(a64_eor_imm(1, A64_X4, A64_X5, bm(0x8000000000000000ULL, 1)), "eor x4, x5, #0x8000000000000000");
	T(a64_eor_imm(0, A64_W4, A64_W5, bm(1, 0)), "eor w4, w5, #0x1");
	T(a64_ands_imm(0, A64_W6, A64_W7, bm(0xf000000fu, 0)), "ands w6, w7, #0xf000000f");
	T(a64_ands_imm(1, A64_X6, A64_X7, bm(0x7fffffffffffffffULL, 1)), "ands x6, x7, #0x7fffffffffffffff");
	T(a64_tst_imm(1, A64_X8, bm(0x100, 1)), "tst x8, #0x100");
	T(a64_tst_imm(0, A64_W8, bm(0xaaaaaaaau, 0)), "tst w8, #0xaaaaaaaa");

	T(a64_movz(1, A64_X0, 0x1234, 0), "movz x0, #0x1234");
	T(a64_movz(1, A64_X1, 0xabcd, 2), "movz x1, #0xabcd, lsl #32");
	T(a64_movz(1, A64_X1, 0x8000, 3), "movz x1, #0x8000, lsl #48");
	T(a64_movz(0, A64_W1, 0xffff, 1), "movz w1, #0xffff, lsl #16");
	T(a64_movz(0, A64_W1, 0, 0), "movz w1, #0");
	T(a64_movz(1, A64_X2, 0, 1), "movz x2, #0, lsl #16");
	T(a64_movn(0, A64_W2, 0x5678, 1), "movn w2, #0x5678, lsl #16");
	T(a64_movn(1, A64_X2, 0, 0), "movn x2, #0");
	T(a64_movn(1, A64_X3, 0x1, 3), "movn x3, #1, lsl #48");
	T(a64_movn(0, A64_W3, 0xffff, 0), "movn w3, #0xffff");
	T(a64_movn(1, A64_X3, 0, 2), "movn x3, #0, lsl #32");
	T(a64_movk(1, A64_X3, 0x9999, 3), "movk x3, #0x9999, lsl #48");
	T(a64_movk(0, A64_W3, 0x1, 0), "movk w3, #0x1");
	T(a64_movk(1, A64_X30, 0xffff, 1), "movk x30, #0xffff, lsl #16");

	T(a64_adr(A64_X0, 0), "adr x0, .+0");
	T(a64_adr(A64_X1, 16), "adr x1, .+16");
	T(a64_adr(A64_X2, -12), "adr x2, .-12");
	T(a64_adr(A64_X3, 1048575), "adr x3, .+1048575");
	T(a64_adr(A64_X30, -1048576), "adr x30, .-1048576");
	T(a64_adr(A64_X4, 3), "adr x4, .+3");
	row_raw("a64_adrp(A64_X3, 0)", a64_adrp(A64_X3, 0), "adrp x3, page(.)");
	row_raw("a64_adrp(A64_X4, 4096 * 5)", a64_adrp(A64_X4, 4096 * 5), "adrp x4, page(.)+0x5000");
	row_raw("a64_adrp(A64_X5, -4096 * 3)", a64_adrp(A64_X5, -4096 * 3), "adrp x5, page(.)-0x3000");
	row_raw("a64_adrp(A64_X16, 0xfffff000)", a64_adrp(A64_X16, 0xfffff000LL), "adrp x16, page(.)+0xfffff000");
	row_raw("a64_adrp(A64_X17, -4294967296)", a64_adrp(A64_X17, -4294967296LL), "adrp x17, page(.)-0x100000000");

	T(a64_sbfm(1, A64_X0, A64_X1, 3, 10), "sbfm x0, x1, #3, #10");
	T(a64_sbfm(0, A64_W0, A64_W1, 10, 3), "sbfm w0, w1, #10, #3");
	T(a64_sbfm(1, A64_X0, A64_X1, 0, 31), "sbfm x0, x1, #0, #31");
	T(a64_bfm(1, A64_X2, A64_X3, 60, 7), "bfm x2, x3, #60, #7");
	T(a64_bfm(0, A64_W2, A64_W3, 4, 11), "bfm w2, w3, #4, #11");
	T(a64_ubfm(1, A64_X4, A64_X5, 63, 62), "ubfm x4, x5, #63, #62");
	T(a64_ubfm(0, A64_W4, A64_W5, 8, 15), "ubfm w4, w5, #8, #15");
	T(a64_ubfm(1, A64_X4, A64_X5, 5, 2), "ubfm x4, x5, #5, #2");

	T(a64_lsl_imm(1, A64_X0, A64_X1, 7), "lsl x0, x1, #7");
	T(a64_lsl_imm(0, A64_W0, A64_W1, 3), "lsl w0, w1, #3");
	T(a64_lsl_imm(1, A64_X0, A64_X1, 63), "lsl x0, x1, #63");
	T(a64_lsl_imm(0, A64_W0, A64_W1, 31), "lsl w0, w1, #31");
	T(a64_lsl_imm(1, A64_X0, A64_X1, 0), "lsr x0, x1, #0");
	T(a64_lsr_imm(1, A64_X2, A64_X3, 12), "lsr x2, x3, #12");
	T(a64_lsr_imm(0, A64_W2, A64_W3, 31), "lsr w2, w3, #31");
	T(a64_lsr_imm(1, A64_X2, A64_X3, 63), "lsr x2, x3, #63");
	T(a64_asr_imm(0, A64_W4, A64_W5, 5), "asr w4, w5, #5");
	T(a64_asr_imm(1, A64_X4, A64_X5, 63), "asr x4, x5, #63");
	T(a64_asr_imm(1, A64_X4, A64_X5, 1), "asr x4, x5, #1");
	T(a64_ubfx(1, A64_X6, A64_X7, 8, 16), "ubfx x6, x7, #8, #16");
	T(a64_ubfx(0, A64_W6, A64_W7, 0, 1), "ubfx w6, w7, #0, #1");
	T(a64_ubfx(1, A64_X6, A64_X7, 1, 63), "ubfx x6, x7, #1, #63");
	T(a64_ubfx(0, A64_W6, A64_W7, 31, 1), "ubfx w6, w7, #31, #1");
	T(a64_sbfx(1, A64_X8, A64_X9, 4, 4), "sbfx x8, x9, #4, #4");
	T(a64_sbfx(0, A64_W8, A64_W9, 0, 12), "sbfx w8, w9, #0, #12");
	T(a64_sbfx(1, A64_X8, A64_X9, 32, 32), "sbfx x8, x9, #32, #32");
	T(a64_bfi(1, A64_X10, A64_X11, 3, 5), "bfi x10, x11, #3, #5");
	T(a64_bfi(0, A64_W10, A64_W11, 16, 16), "bfi w10, w11, #16, #16");
	T(a64_bfi(1, A64_X10, A64_X11, 0, 8), "bfxil x10, x11, #0, #8");
	T(a64_bfi(0, A64_W10, A64_W11, 31, 1), "bfi w10, w11, #31, #1");
	T(a64_bfxil(1, A64_X12, A64_X13, 3, 5), "bfxil x12, x13, #3, #5");
	T(a64_bfxil(0, A64_W12, A64_W13, 0, 32), "bfxil w12, w13, #0, #32");
	T(a64_sxtb(1, A64_X0, A64_W1), "sxtb x0, w1");
	T(a64_sxtb(0, A64_W0, A64_W1), "sxtb w0, w1");
	T(a64_sxth(1, A64_X2, A64_W3), "sxth x2, w3");
	T(a64_sxth(0, A64_W2, A64_W3), "sxth w2, w3");
	T(a64_sxtw(A64_X4, A64_W5), "sxtw x4, w5");
	T(a64_uxtb(A64_W6, A64_W7), "uxtb w6, w7");
	T(a64_uxth(A64_W8, A64_W9), "uxth w8, w9");

	T(a64_extr(1, A64_X0, A64_X1, A64_X2, 13), "extr x0, x1, x2, #13");
	T(a64_extr(0, A64_W0, A64_W1, A64_W2, 31), "extr w0, w1, w2, #31");
	T(a64_extr(1, A64_X0, A64_X1, A64_X2, 0), "extr x0, x1, x2, #0");
	T(a64_ror_imm(1, A64_X3, A64_X4, 17), "ror x3, x4, #17");
	T(a64_ror_imm(0, A64_W3, A64_W4, 1), "ror w3, w4, #1");
}

/* ---- 3. Data processing (register) ------------------------------------------ */

static void dp_reg(void)
{
	static const struct {
		const char *name;
		uint32_t (*fn)(int, int, int, int, int, unsigned);
		int logical; /* takes ror */
	} three[] = {
		{"add", a64_add_reg, 0},  {"adds", a64_adds_reg, 0}, {"sub", a64_sub_reg, 0},
		{"subs", a64_subs_reg, 0}, {"and", a64_and_reg, 1},   {"bic", a64_bic_reg, 1},
		{"orr", a64_orr_reg, 1},  {"orn", a64_orn_reg, 1},   {"eor", a64_eor_reg, 1},
		{"eon", a64_eon_reg, 1},  {"ands", a64_ands_reg, 1}, {"bics", a64_bics_reg, 1},
	};
	char call[TEXT_MAX];
	for (size_t i = 0; i < sizeof three / sizeof *three; i++) {
		snprintf(call, sizeof call, "a64_%s_reg", three[i].name);
		row(call, three[i].fn(1, A64_X0, A64_X1, A64_X2, A64_LSL, 0), "%s x0, x1, x2", three[i].name);
		row(call, three[i].fn(0, A64_W3, A64_W4, A64_W5, A64_LSL, 0), "%s w3, w4, w5", three[i].name);
		int nshift = three[i].logical ? 4 : 3;
		for (int s = 0; s < nshift; s++) {
			row(call, three[i].fn(1, A64_X6, A64_X7, A64_X8, s, 63), "%s x6, x7, x8, %s #63",
			    three[i].name, shift_name[s]);
			row(call, three[i].fn(0, A64_W9, A64_W10, A64_W11, s, 1), "%s w9, w10, w11, %s #1",
			    three[i].name, shift_name[s]);
		}
	}
	T(a64_add_reg(1, A64_X30, A64_X29, A64_X28, A64_LSL, 4), "add x30, x29, x28, lsl #4");
	T(a64_sub_reg(0, A64_W0, A64_WZR, A64_W1, A64_LSL, 0), "neg w0, w1");
	T(a64_orr_reg(1, A64_X0, A64_XZR, A64_X1, A64_LSL, 0), "mov x0, x1");
	T(a64_orr_reg(1, A64_X0, A64_XZR, A64_X1, A64_LSL, 2), "orr x0, xzr, x1, lsl #2");
	T(a64_cmp_reg(1, A64_X0, A64_X1, A64_LSL, 0), "cmp x0, x1");
	T(a64_cmp_reg(0, A64_W0, A64_W1, A64_ASR, 3), "cmp w0, w1, asr #3");
	T(a64_cmn_reg(1, A64_X2, A64_X3, A64_LSL, 0), "cmn x2, x3");
	T(a64_cmn_reg(0, A64_W2, A64_W3, A64_LSR, 31), "cmn w2, w3, lsr #31");
	T(a64_neg_reg(1, A64_X4, A64_X5, A64_LSL, 0), "neg x4, x5");
	T(a64_neg_reg(0, A64_W4, A64_W5, A64_LSL, 2), "neg w4, w5, lsl #2");
	T(a64_negs_reg(1, A64_X6, A64_X7, A64_LSL, 0), "negs x6, x7");
	T(a64_negs_reg(0, A64_W6, A64_W7, A64_ASR, 5), "negs w6, w7, asr #5");
	T(a64_mov_reg(1, A64_X0, A64_X1), "mov x0, x1");
	T(a64_mov_reg(0, A64_W0, A64_W1), "mov w0, w1");
	T(a64_mov_reg(1, A64_X30, A64_XZR), "mov x30, xzr");
	T(a64_mvn_reg(1, A64_X2, A64_X3), "mvn x2, x3");
	T(a64_mvn_reg(0, A64_W2, A64_W3), "mvn w2, w3");
	T(a64_tst_reg(1, A64_X4, A64_X5, A64_LSL, 0), "tst x4, x5");
	T(a64_tst_reg(0, A64_W4, A64_W5, A64_ROR, 7), "tst w4, w5, ror #7");

	static const struct {
		const char *name;
		uint32_t (*fn)(int, int, int, int, int, unsigned);
	} ext[] = {
		{"add", a64_add_ext}, {"adds", a64_adds_ext}, {"sub", a64_sub_ext}, {"subs", a64_subs_ext}};
	for (size_t i = 0; i < sizeof ext / sizeof *ext; i++) {
		snprintf(call, sizeof call, "a64_%s_ext", ext[i].name);
		for (int e = 0; e < 8; e++) {
			char rm = (e & 3) == 3 ? 'x' : 'w';
			row(call, ext[i].fn(1, A64_X0, A64_X1, A64_X2, e, (unsigned)(e % 5)), "%s x0, x1, %c2, %s #%d",
			    ext[i].name, rm, ext_name[e], e % 5);
			row(call, ext[i].fn(0, A64_W3, A64_W4, A64_W5, e, 0), "%s w3, w4, w5, %s", ext[i].name,
			    ext_name[e]);
		}
	}
	T(a64_add_ext(1, A64_SP, A64_SP, A64_X1, A64_UXTX, 0), "add sp, sp, x1");
	T(a64_add_ext(1, A64_X0, A64_SP, A64_X1, A64_UXTX, 3), "add x0, sp, x1, lsl #3");
	T(a64_sub_ext(1, A64_SP, A64_SP, A64_X16, A64_UXTX, 0), "sub sp, sp, x16");
	T(a64_sub_ext(1, A64_X2, A64_X3, A64_W4, A64_SXTW, 0), "sub x2, x3, w4, sxtw");
	T(a64_sub_ext(0, A64_WSP, A64_WSP, A64_W4, A64_UXTW, 2), "sub wsp, wsp, w4, lsl #2");
	T(a64_adds_ext(1, A64_X0, A64_SP, A64_X1, A64_UXTX, 1), "adds x0, sp, x1, lsl #1");
	T(a64_subs_ext(1, A64_XZR, A64_SP, A64_X1, A64_UXTX, 0), "cmp sp, x1");

	static const struct {
		const char *name;
		uint32_t (*fn)(int, int, int, int);
	} dp2[] = {{"lsl", a64_lslv}, {"lsr", a64_lsrv}, {"asr", a64_asrv},
		   {"ror", a64_rorv}, {"udiv", a64_udiv}, {"sdiv", a64_sdiv}};
	for (size_t i = 0; i < sizeof dp2 / sizeof *dp2; i++) {
		snprintf(call, sizeof call, "a64_%s%s", dp2[i].name, i < 4 ? "v" : "");
		row(call, dp2[i].fn(1, A64_X0, A64_X1, A64_X2), "%s x0, x1, x2", dp2[i].name);
		row(call, dp2[i].fn(0, A64_W3, A64_W4, A64_W30), "%s w3, w4, w30", dp2[i].name);
	}

	T(a64_madd(1, A64_X0, A64_X1, A64_X2, A64_X3), "madd x0, x1, x2, x3");
	T(a64_madd(0, A64_W0, A64_W1, A64_W2, A64_W3), "madd w0, w1, w2, w3");
	T(a64_msub(1, A64_X4, A64_X5, A64_X6, A64_X7), "msub x4, x5, x6, x7");
	T(a64_msub(0, A64_W4, A64_W5, A64_W6, A64_W7), "msub w4, w5, w6, w7");
	T(a64_msub(1, A64_X4, A64_X5, A64_X6, A64_XZR), "mneg x4, x5, x6");
	T(a64_mul(1, A64_X8, A64_X9, A64_X10), "mul x8, x9, x10");
	T(a64_mul(0, A64_W8, A64_W9, A64_W10), "mul w8, w9, w10");
	T(a64_smaddl(A64_X0, A64_W1, A64_W2, A64_X3), "smaddl x0, w1, w2, x3");
	T(a64_umaddl(A64_X0, A64_W1, A64_W2, A64_X3), "umaddl x0, w1, w2, x3");
	T(a64_smull(A64_X4, A64_W5, A64_W6), "smull x4, w5, w6");
	T(a64_umull(A64_X4, A64_W5, A64_W6), "umull x4, w5, w6");
	T(a64_smulh(A64_X7, A64_X8, A64_X9), "smulh x7, x8, x9");
	T(a64_umulh(A64_X7, A64_X8, A64_X9), "umulh x7, x8, x9");

	for (int c = 0; c < 16; c++) {
		row("a64_csel", a64_csel(1, A64_X0, A64_X1, A64_X2, c), "csel x0, x1, x2, %s", cond_name[c]);
		if (c < 14) {
			row("a64_cset", a64_cset(0, A64_W3, c), "cset w3, %s", cond_name[c]);
			row("a64_csetm", a64_csetm(1, A64_X4, c), "csetm x4, %s", cond_name[c]);
			row("a64_cinc", a64_cinc(1, A64_X5, A64_X6, c), "cinc x5, x6, %s", cond_name[c]);
		}
	}
	T(a64_csel(0, A64_W0, A64_W1, A64_WZR, A64_GE), "csel w0, w1, wzr, ge");
	T(a64_csinc(1, A64_X0, A64_X1, A64_X2, A64_EQ), "csinc x0, x1, x2, eq");
	T(a64_csinc(0, A64_W0, A64_W1, A64_W2, A64_AL), "csinc w0, w1, w2, al");
	T(a64_csinc(1, A64_X0, A64_X1, A64_X1, A64_NV), "csinc x0, x1, x1, nv");
	T(a64_csinc(1, A64_X0, A64_XZR, A64_XZR, A64_AL), "csinc x0, xzr, xzr, al");
	T(a64_csinv(1, A64_X0, A64_XZR, A64_XZR, A64_EQ), "csetm x0, ne");
	T(a64_csneg(1, A64_X0, A64_XZR, A64_XZR, A64_EQ), "csneg x0, xzr, xzr, eq");
	T(a64_csinv(1, A64_X0, A64_X1, A64_X1, A64_AL), "csinv x0, x1, x1, al");
	T(a64_csinv(1, A64_X3, A64_X4, A64_X5, A64_LT), "csinv x3, x4, x5, lt");
	T(a64_csinv(0, A64_W3, A64_W4, A64_W4, A64_HI), "cinv w3, w4, ls");
	T(a64_csneg(1, A64_X6, A64_X7, A64_X8, A64_GT), "csneg x6, x7, x8, gt");
	T(a64_csneg(0, A64_W6, A64_W7, A64_W7, A64_MI), "cneg w6, w7, pl");
	T(a64_cset(1, A64_X3, A64_NE), "cset x3, ne");
	T(a64_csetm(0, A64_W4, A64_LO), "csetm w4, lo");
	T(a64_cinc(0, A64_W5, A64_W6, A64_VS), "cinc w5, w6, vs");

	T(a64_rbit(1, A64_X0, A64_X1), "rbit x0, x1");
	T(a64_rbit(0, A64_W0, A64_W1), "rbit w0, w1");
	T(a64_rev(1, A64_X2, A64_X3), "rev x2, x3");
	T(a64_rev(0, A64_W2, A64_W3), "rev w2, w3");
	T(a64_rev16(1, A64_X4, A64_X5), "rev16 x4, x5");
	T(a64_rev16(0, A64_W4, A64_W5), "rev16 w4, w5");
	T(a64_rev32(A64_X6, A64_X7), "rev32 x6, x7");
	T(a64_clz(1, A64_X8, A64_X9), "clz x8, x9");
	T(a64_clz(0, A64_W8, A64_W9), "clz w8, w9");
}

/* ---- 4. Branches, exceptions, system ---------------------------------------- */

static void branches(void)
{
	T(a64_b(0), "b .+0");
	T(a64_b(16), "b .+16");
	T(a64_b(-4), "b .-4");
	T(a64_b(134217724), "b .+134217724");
	T(a64_b(-134217728), "b .-134217728");
	T(a64_bl(0x100), "bl .+0x100");
	T(a64_bl(-0x2000), "bl .-0x2000");
	for (int c = 0; c < 16; c++)
		row("a64_b_cond", a64_b_cond(c, c & 1 ? -8 * c : 8 * c), "b.%s .%c%d", cond_name[c],
		    c & 1 ? '-' : '+', 8 * c);
	T(a64_b_cond(A64_EQ, 1048572), "b.eq .+1048572");
	T(a64_b_cond(A64_NE, -1048576), "b.ne .-1048576");
	T(a64_cbz(1, A64_X0, 8), "cbz x0, .+8");
	T(a64_cbz(0, A64_W1, -8), "cbz w1, .-8");
	T(a64_cbz(1, A64_X30, 1048572), "cbz x30, .+1048572");
	T(a64_cbnz(1, A64_X2, 12), "cbnz x2, .+12");
	T(a64_cbnz(0, A64_W3, -1048576), "cbnz w3, .-1048576");
	T(a64_tbz(A64_W4, 3, 12), "tbz w4, #3, .+12");
	T(a64_tbz(A64_X5, 63, -32768), "tbz x5, #63, .-32768");
	T(a64_tbz(A64_W5, 31, 32764), "tbz w5, #31, .+32764");
	T(a64_tbnz(A64_X6, 32, 4), "tbnz x6, #32, .+4");
	T(a64_tbnz(A64_W7, 0, -4), "tbnz w7, #0, .-4");

	T(a64_br(A64_X16), "br x16");
	T(a64_br(A64_X30), "br x30");
	T(a64_blr(A64_X17), "blr x17");
	T(a64_blr(A64_X0), "blr x0");
	T(a64_ret(A64_LR), "ret");
	T(a64_ret(A64_X1), "ret x1");

	T(a64_svc(0), "svc #0");
	T(a64_svc(0x80), "svc #0x80");
	T(a64_svc(0xffff), "svc #0xffff");
	T(a64_brk(0), "brk #0");
	T(a64_brk(0x3e8), "brk #0x3e8");
	T(a64_brk(0xf000), "brk #0xf000");
	T(a64_nop(), "nop");
	T(a64_yield(), "yield");
	static const struct {
		int opt;
		const char *name;
	} bar[] = {{A64_BAR_OSHLD, "oshld"}, {A64_BAR_OSHST, "oshst"}, {A64_BAR_OSH, "osh"},
		   {A64_BAR_NSHLD, "nshld"}, {A64_BAR_NSHST, "nshst"}, {A64_BAR_NSH, "nsh"},
		   {A64_BAR_ISHLD, "ishld"}, {A64_BAR_ISHST, "ishst"}, {A64_BAR_ISH, "ish"},
		   {A64_BAR_LD, "ld"},       {A64_BAR_ST, "st"},       {A64_BAR_SY, "sy"}};
	for (size_t i = 0; i < sizeof bar / sizeof *bar; i++) {
		row("a64_dmb", a64_dmb(bar[i].opt), "dmb %s", bar[i].name);
		row("a64_dsb", a64_dsb(bar[i].opt), "dsb %s", bar[i].name);
	}
	T(a64_dmb(0), "dmb #0");
	T(a64_dmb(12), "dmb #12");
	T(a64_isb(15), "isb");
	T(a64_isb(5), "isb #5");
	T(a64_clrex(15), "clrex");
	T(a64_clrex(3), "clrex #3");
	T(a64_mrs(A64_X0, A64_SYS_NZCV), "mrs x0, nzcv");
	T(a64_mrs(A64_X1, A64_SYS_TPIDR_EL0), "mrs x1, tpidr_el0");
	T(a64_mrs(A64_X2, A64_SYS_TPIDRRO_EL0), "mrs x2, tpidrro_el0");
	T(a64_mrs(A64_X3, A64_SYS_CNTFRQ_EL0), "mrs x3, cntfrq_el0");
	T(a64_mrs(A64_X4, A64_SYS_CNTVCT_EL0), "mrs x4, cntvct_el0");
	T(a64_mrs(A64_X5, A64_SYSREG(3, 3, 4, 4, 0)), "mrs x5, fpcr");
	T(a64_mrs(A64_X6, A64_SYSREG(3, 3, 4, 4, 1)), "mrs x6, fpsr");
	T(a64_mrs(A64_X7, A64_SYSREG(3, 3, 0, 0, 7)), "mrs x7, dczid_el0");
	T(a64_mrs(A64_X8, A64_SYSREG(3, 3, 0, 0, 1)), "mrs x8, ctr_el0");
	T(a64_mrs(A64_X9, A64_SYSREG(3, 0, 11, 6, 5)), "mrs x9, s3_0_c11_c6_5");
	T(a64_msr(A64_SYS_NZCV, A64_X0), "msr nzcv, x0");
	T(a64_msr(A64_SYS_TPIDR_EL0, A64_X1), "msr tpidr_el0, x1");
	T(a64_msr(A64_SYSREG(3, 3, 4, 4, 0), A64_X2), "msr fpcr, x2");
	T(a64_msr(A64_SYSREG(3, 3, 4, 4, 1), A64_XZR), "msr fpsr, xzr");
}

/* ---- 5. Loads and stores ------------------------------------------------------ */

static void loads_stores(void)
{
	T(a64_ldr_uimm(1, A64_X0, A64_X1, 0), "ldr x0, [x1]");
	T(a64_ldr_uimm(1, A64_X0, A64_SP, 8), "ldr x0, [sp, #8]");
	T(a64_ldr_uimm(1, A64_X0, A64_X1, 32760), "ldr x0, [x1, #32760]");
	T(a64_ldr_uimm(0, A64_W2, A64_X3, 16380), "ldr w2, [x3, #16380]");
	T(a64_ldr_uimm(0, A64_W2, A64_X3, 4), "ldr w2, [x3, #4]");
	T(a64_str_uimm(1, A64_X4, A64_SP, 16), "str x4, [sp, #16]");
	T(a64_str_uimm(0, A64_W5, A64_X6, 0), "str w5, [x6]");
	T(a64_str_uimm(1, A64_XZR, A64_X6, 24), "str xzr, [x6, #24]");
	T(a64_ldrb_uimm(A64_W0, A64_X1, 4095), "ldrb w0, [x1, #4095]");
	T(a64_ldrb_uimm(A64_W0, A64_SP, 0), "ldrb w0, [sp]");
	T(a64_strb_uimm(A64_W2, A64_X3, 1), "strb w2, [x3, #1]");
	T(a64_strb_uimm(A64_WZR, A64_X3, 0), "strb wzr, [x3]");
	T(a64_ldrh_uimm(A64_W4, A64_X5, 8190), "ldrh w4, [x5, #8190]");
	T(a64_ldrh_uimm(A64_W4, A64_X5, 0), "ldrh w4, [x5]");
	T(a64_strh_uimm(A64_W6, A64_X7, 2), "strh w6, [x7, #2]");
	T(a64_ldrsb_uimm(1, A64_X8, A64_X9, 1), "ldrsb x8, [x9, #1]");
	T(a64_ldrsb_uimm(0, A64_W8, A64_X9, 0), "ldrsb w8, [x9]");
	T(a64_ldrsh_uimm(1, A64_X10, A64_X11, 2), "ldrsh x10, [x11, #2]");
	T(a64_ldrsh_uimm(0, A64_W10, A64_X11, 8190), "ldrsh w10, [x11, #8190]");
	T(a64_ldrsw_uimm(A64_X12, A64_X13, 4), "ldrsw x12, [x13, #4]");
	T(a64_ldrsw_uimm(A64_X12, A64_SP, 0), "ldrsw x12, [sp]");

	T(a64_ldur(1, A64_X0, A64_X1, -8), "ldur x0, [x1, #-8]");
	T(a64_ldur(0, A64_W0, A64_X1, 255), "ldur w0, [x1, #255]");
	T(a64_ldur(1, A64_X0, A64_X1, 0), "ldur x0, [x1]");
	T(a64_stur(1, A64_X2, A64_X29, -256), "stur x2, [x29, #-256]");
	T(a64_stur(0, A64_W2, A64_SP, 3), "stur w2, [sp, #3]");
	T(a64_ldurb(A64_W3, A64_X4, -1), "ldurb w3, [x4, #-1]");
	T(a64_sturb(A64_W3, A64_X4, 7), "sturb w3, [x4, #7]");
	T(a64_ldurh(A64_W5, A64_X6, -2), "ldurh w5, [x6, #-2]");
	T(a64_sturh(A64_W5, A64_X6, 1), "sturh w5, [x6, #1]");
	T(a64_ldursb(1, A64_X7, A64_X8, -3), "ldursb x7, [x8, #-3]");
	T(a64_ldursb(0, A64_W7, A64_X8, 5), "ldursb w7, [x8, #5]");
	T(a64_ldursh(1, A64_X9, A64_X10, -6), "ldursh x9, [x10, #-6]");
	T(a64_ldursh(0, A64_W9, A64_X10, 9), "ldursh w9, [x10, #9]");
	T(a64_ldursw(A64_X11, A64_X12, -12), "ldursw x11, [x12, #-12]");

	T(a64_ldr_pre(1, A64_X0, A64_SP, -16), "ldr x0, [sp, #-16]!");
	T(a64_ldr_pre(0, A64_W0, A64_X1, 255), "ldr w0, [x1, #255]!");
	T(a64_str_pre(1, A64_X30, A64_SP, -16), "str x30, [sp, #-16]!");
	T(a64_str_pre(0, A64_W2, A64_X3, -256), "str w2, [x3, #-256]!");
	T(a64_ldr_post(1, A64_X30, A64_SP, 16), "ldr x30, [sp], #16");
	T(a64_ldr_post(0, A64_W4, A64_X5, -4), "ldr w4, [x5], #-4");
	T(a64_str_post(1, A64_X6, A64_X7, 8), "str x6, [x7], #8");
	T(a64_str_post(0, A64_W6, A64_X7, 0), "str w6, [x7], #0");

	static const struct {
		const char *name;
		int sf; /* -1: no sf argument */
		int size_log2;
		uint32_t (*fn_sf)(int, int, int, int, int, int);
		uint32_t (*fn)(int, int, int, int, int);
	} reg[] = {
		{"ldr", 1, 3, a64_ldr_reg, NULL},    {"ldr", 0, 2, a64_ldr_reg, NULL},
		{"str", 1, 3, a64_str_reg, NULL},    {"str", 0, 2, a64_str_reg, NULL},
		{"ldrb", -1, 0, NULL, a64_ldrb_reg}, {"strb", -1, 0, NULL, a64_strb_reg},
		{"ldrh", -1, 1, NULL, a64_ldrh_reg}, {"strh", -1, 1, NULL, a64_strh_reg},
		{"ldrsb", 1, 0, a64_ldrsb_reg, NULL}, {"ldrsb", 0, 0, a64_ldrsb_reg, NULL},
		{"ldrsh", 1, 1, a64_ldrsh_reg, NULL}, {"ldrsh", 0, 1, a64_ldrsh_reg, NULL},
		{"ldrsw", -1, 2, NULL, a64_ldrsw_reg},
	};
	static const int exts[4] = {A64_UXTW, A64_UXTX, A64_SXTW, A64_SXTX};
	char call[TEXT_MAX], amt[16];
	for (size_t i = 0; i < sizeof reg / sizeof *reg; i++) {
		snprintf(call, sizeof call, "a64_%s_reg", reg[i].name);
		char rt = reg[i].sf == 1 || !strcmp(reg[i].name, "ldrsw") ? 'x' : 'w';
		for (int e = 0; e < 4; e++)
			for (int s = 0; s < 2; s++) {
				int ext = exts[e];
				uint32_t w = reg[i].fn_sf ? reg[i].fn_sf(reg[i].sf, 1, 2, 3, ext, s)
							  : reg[i].fn(1, 2, 3, ext, s);
				char rm = ext == A64_UXTX || ext == A64_SXTX ? 'x' : 'w';
				const char *en = ext == A64_UXTX ? "lsl" : ext_name[ext];
				snprintf(amt, sizeof amt, " #%d", reg[i].size_log2);
				if (ext == A64_UXTX && !s)
					row(call, w, "%s %c1, [x2, x3]", reg[i].name, rt);
				else
					row(call, w, "%s %c1, [x2, %c3, %s%s]", reg[i].name, rt, rm, en,
					    s ? amt : "");
			}
	}
	T(a64_ldr_reg(1, A64_X0, A64_SP, A64_X30, A64_UXTX, 1), "ldr x0, [sp, x30, lsl #3]");
	T(a64_strb_reg(A64_WZR, A64_X0, A64_X1, A64_UXTX, 0), "strb wzr, [x0, x1]");

	T(a64_ldp(1, A64_X29, A64_X30, A64_SP, 0), "ldp x29, x30, [sp]");
	T(a64_ldp(1, A64_X19, A64_X20, A64_SP, 16), "ldp x19, x20, [sp, #16]");
	T(a64_ldp(0, A64_W0, A64_W1, A64_X2, -256), "ldp w0, w1, [x2, #-256]");
	T(a64_ldp(1, A64_X0, A64_X1, A64_X2, 504), "ldp x0, x1, [x2, #504]");
	T(a64_stp(1, A64_X29, A64_X30, A64_SP, 16), "stp x29, x30, [sp, #16]");
	T(a64_stp(0, A64_W3, A64_W4, A64_X5, 252), "stp w3, w4, [x5, #252]");
	T(a64_stp(1, A64_XZR, A64_XZR, A64_X5, -512), "stp xzr, xzr, [x5, #-512]");
	T(a64_ldp_pre(1, A64_X0, A64_X1, A64_SP, -16), "ldp x0, x1, [sp, #-16]!");
	T(a64_ldp_pre(0, A64_W0, A64_W1, A64_X2, 8), "ldp w0, w1, [x2, #8]!");
	T(a64_stp_pre(1, A64_X29, A64_X30, A64_SP, -16), "stp x29, x30, [sp, #-16]!");
	T(a64_stp_pre(1, A64_X29, A64_X30, A64_SP, -512), "stp x29, x30, [sp, #-512]!");
	T(a64_stp_pre(0, A64_W2, A64_W3, A64_X4, -4), "stp w2, w3, [x4, #-4]!");
	T(a64_ldp_post(1, A64_X29, A64_X30, A64_SP, 16), "ldp x29, x30, [sp], #16");
	T(a64_ldp_post(1, A64_X29, A64_X30, A64_SP, 496), "ldp x29, x30, [sp], #496");
	T(a64_ldp_post(0, A64_W5, A64_W6, A64_X7, -8), "ldp w5, w6, [x7], #-8");
	T(a64_stp_post(1, A64_X0, A64_X1, A64_X2, 32), "stp x0, x1, [x2], #32");
	T(a64_stp_post(0, A64_W0, A64_W1, A64_X2, 4), "stp w0, w1, [x2], #4");

	for (int sz = 0; sz < 3; sz++) {
		char r = fp_char[sz];
		int u = 4 << sz;
		row("a64_ldp_fp", a64_ldp_fp(sz, 8, 9, A64_SP, 2 * u), "ldp %c8, %c9, [sp, #%d]", r, r, 2 * u);
		row("a64_ldp_fp", a64_ldp_fp(sz, 0, 1, 2, -64 * u), "ldp %c0, %c1, [x2, #%d]", r, r, -64 * u);
		row("a64_ldp_fp", a64_ldp_fp(sz, 0, 31, 2, 0), "ldp %c0, %c31, [x2]", r, r);
		row("a64_stp_fp", a64_stp_fp(sz, 8, 9, A64_SP, 63 * u), "stp %c8, %c9, [sp, #%d]", r, r, 63 * u);
		row("a64_stp_fp", a64_stp_fp(sz, 10, 11, 3, 0), "stp %c10, %c11, [x3]", r, r);
		row("a64_ldp_fp_pre", a64_ldp_fp_pre(sz, 0, 1, A64_SP, -2 * u), "ldp %c0, %c1, [sp, #%d]!", r, r,
		    -2 * u);
		row("a64_stp_fp_pre", a64_stp_fp_pre(sz, 8, 9, A64_SP, -4 * u), "stp %c8, %c9, [sp, #%d]!", r, r,
		    -4 * u);
		row("a64_ldp_fp_post", a64_ldp_fp_post(sz, 8, 9, A64_SP, 4 * u), "ldp %c8, %c9, [sp], #%d", r, r,
		    4 * u);
		row("a64_stp_fp_post", a64_stp_fp_post(sz, 2, 3, 4, u), "stp %c2, %c3, [x4], #%d", r, r, u);
	}

	T(a64_ldaxr(1, A64_X0, A64_X1), "ldaxr x0, [x1]");
	T(a64_ldaxr(0, A64_W0, A64_SP), "ldaxr w0, [sp]");
	T(a64_stlxr(1, A64_W2, A64_X3, A64_X4), "stlxr w2, x3, [x4]");
	T(a64_stlxr(0, A64_W2, A64_W3, A64_X4), "stlxr w2, w3, [x4]");
	T(a64_ldaxrb(A64_W5, A64_X6), "ldaxrb w5, [x6]");
	T(a64_stlxrb(A64_W7, A64_W8, A64_X9), "stlxrb w7, w8, [x9]");
	T(a64_ldaxrh(A64_W10, A64_X11), "ldaxrh w10, [x11]");
	T(a64_stlxrh(A64_W12, A64_W13, A64_X14), "stlxrh w12, w13, [x14]");
	T(a64_ldar(1, A64_X0, A64_X1), "ldar x0, [x1]");
	T(a64_ldar(0, A64_W0, A64_X1), "ldar w0, [x1]");
	T(a64_stlr(1, A64_X2, A64_X3), "stlr x2, [x3]");
	T(a64_stlr(0, A64_WZR, A64_SP), "stlr wzr, [sp]");
	T(a64_ldarb(A64_W4, A64_X5), "ldarb w4, [x5]");
	T(a64_stlrb(A64_W6, A64_X7), "stlrb w6, [x7]");
	T(a64_ldarh(A64_W8, A64_X9), "ldarh w8, [x9]");
	T(a64_stlrh(A64_W10, A64_X11), "stlrh w10, [x11]");

	for (int sz = 0; sz < 3; sz++) {
		char r = fp_char[sz];
		int u = 4 << sz;
		row("a64_ldr_fp_uimm", a64_ldr_fp_uimm(sz, 0, 1, 0), "ldr %c0, [x1]", r);
		row("a64_ldr_fp_uimm", a64_ldr_fp_uimm(sz, 31, A64_SP, 4095 * u), "ldr %c31, [sp, #%d]", r, 4095 * u);
		row("a64_str_fp_uimm", a64_str_fp_uimm(sz, 2, 3, u), "str %c2, [x3, #%d]", r, u);
		row("a64_str_fp_uimm", a64_str_fp_uimm(sz, 8, A64_SP, 0), "str %c8, [sp]", r);
		row("a64_ldur_fp", a64_ldur_fp(sz, 4, 5, -256), "ldur %c4, [x5, #-256]", r);
		row("a64_ldur_fp", a64_ldur_fp(sz, 4, 5, 0), "ldur %c4, [x5]", r);
		row("a64_stur_fp", a64_stur_fp(sz, 6, 7, 255), "stur %c6, [x7, #255]", r);
		row("a64_ldr_fp_pre", a64_ldr_fp_pre(sz, 0, A64_SP, -u), "ldr %c0, [sp, #%d]!", r, -u);
		row("a64_str_fp_pre", a64_str_fp_pre(sz, 1, A64_SP, -16), "str %c1, [sp, #-16]!", r);
		row("a64_ldr_fp_post", a64_ldr_fp_post(sz, 2, A64_SP, 16), "ldr %c2, [sp], #16", r);
		row("a64_str_fp_post", a64_str_fp_post(sz, 3, 4, -255), "str %c3, [x4], #-255", r);
		for (int e = 0; e < 4; e++)
			for (int s = 0; s < 2; s++) {
				int ext = exts[e];
				char rm = ext == A64_UXTW || ext == A64_SXTW ? 'w' : 'x';
				const char *en = ext == A64_UXTX ? "lsl" : ext_name[ext];
				snprintf(amt, sizeof amt, " #%d", 2 + sz);
				uint32_t ld = a64_ldr_fp_reg(sz, 1, 2, 3, ext, s);
				uint32_t st = a64_str_fp_reg(sz, 1, 2, 3, ext, s);
				if (ext == A64_UXTX && !s) {
					row("a64_ldr_fp_reg", ld, "ldr %c1, [x2, x3]", r);
					row("a64_str_fp_reg", st, "str %c1, [x2, x3]", r);
				} else {
					row("a64_ldr_fp_reg", ld, "ldr %c1, [x2, %c3, %s%s]", r, rm, en, s ? amt : "");
					row("a64_str_fp_reg", st, "str %c1, [x2, %c3, %s%s]", r, rm, en, s ? amt : "");
				}
			}
	}
}

/* ---- 6. Scalar floating point ----------------------------------------------- */

static void scalar_fp(void)
{
	static const struct {
		const char *name;
		uint32_t (*fn)(int, int, int, int);
	} fp2[] = {{"fadd", a64_fadd}, {"fsub", a64_fsub}, {"fmul", a64_fmul},
		   {"fdiv", a64_fdiv}, {"fmin", a64_fmin}, {"fmax", a64_fmax}};
	static const struct {
		const char *name;
		uint32_t (*fn)(int, int, int);
	} fp1[] = {{"fmov", a64_fmov_reg}, {"fneg", a64_fneg}, {"fabs", a64_fabs}, {"fsqrt", a64_fsqrt}};
	char call[TEXT_MAX];
	for (int sz = 0; sz < 2; sz++) {
		char r = fp_char[sz];
		for (size_t i = 0; i < sizeof fp2 / sizeof *fp2; i++) {
			snprintf(call, sizeof call, "a64_%s", fp2[i].name);
			row(call, fp2[i].fn(sz, 0, 1, 2), "%s %c0, %c1, %c2", fp2[i].name, r, r, r);
			row(call, fp2[i].fn(sz, 31, 30, 29), "%s %c31, %c30, %c29", fp2[i].name, r, r, r);
		}
		for (size_t i = 0; i < sizeof fp1 / sizeof *fp1; i++) {
			snprintf(call, sizeof call, "a64_%s%s", fp1[i].name, i == 0 ? "_reg" : "");
			row(call, fp1[i].fn(sz, 3, 4), "%s %c3, %c4", fp1[i].name, r, r);
		}
		row("a64_fmadd", a64_fmadd(sz, 0, 1, 2, 3), "fmadd %c0, %c1, %c2, %c3", r, r, r, r);
		row("a64_fmsub", a64_fmsub(sz, 4, 5, 6, 7), "fmsub %c4, %c5, %c6, %c7", r, r, r, r);
		row("a64_fcmp", a64_fcmp(sz, 8, 9), "fcmp %c8, %c9", r, r);
		row("a64_fcmp_zero", a64_fcmp_zero(sz, 10), "fcmp %c10, #0.0", r);
		row("a64_fcsel", a64_fcsel(sz, 0, 1, 2, A64_GT), "fcsel %c0, %c1, %c2, gt", r, r, r);
		row("a64_fcsel", a64_fcsel(sz, 0, 1, 2, A64_NV), "fcsel %c0, %c1, %c2, nv", r, r, r);
		row("a64_fmov_gpr_to_fp", a64_fmov_gpr_to_fp(sz, 5, 6), "fmov %c5, %c6", r, sz ? 'x' : 'w');
		row("a64_fmov_gpr_to_fp", a64_fmov_gpr_to_fp(sz, 5, A64_XZR), "fmov %c5, %czr", r, sz ? 'x' : 'w');
		row("a64_fmov_fp_to_gpr", a64_fmov_fp_to_gpr(sz, 7, 8), "fmov %c7, %c8", sz ? 'x' : 'w', r);
		for (int sf = 0; sf < 2; sf++) {
			char g = sf ? 'x' : 'w';
			row("a64_scvtf", a64_scvtf(sf, sz, 0, 1), "scvtf %c0, %c1", r, g);
			row("a64_ucvtf", a64_ucvtf(sf, sz, 2, 3), "ucvtf %c2, %c3", r, g);
			row("a64_fcvtzs", a64_fcvtzs(sf, sz, 4, 5), "fcvtzs %c4, %c5", g, r);
			row("a64_fcvtzu", a64_fcvtzu(sf, sz, 6, 7), "fcvtzu %c6, %c7", g, r);
		}
	}
	T(a64_fcvt_s_to_d(0, 1), "fcvt d0, s1");
	T(a64_fcvt_d_to_s(2, 3), "fcvt s2, d3");
}

/* ---- 7. NEON ---------------------------------------------------------------------- */

typedef uint32_t (*v3_fn)(int, int, int, int);
typedef uint32_t (*v2_fn)(int, int, int);

static void v3(const char *name, const char *mn, v3_fn fn, unsigned arrs)
{
	char call[TEXT_MAX];
	snprintf(call, sizeof call, "a64_%s", name);
	for (int a = 0; a < 8; a++)
		if (arrs & (1u << a))
			row(call, fn(a, a, a + 8, 31 - a), "%s v%d.%s, v%d.%s, v%d.%s", mn, a, arr_name[a], a + 8,
			    arr_name[a], 31 - a, arr_name[a]);
}

static void v2(const char *name, const char *mn, v2_fn fn, unsigned arrs)
{
	char call[TEXT_MAX];
	snprintf(call, sizeof call, "a64_%s", name);
	for (int a = 0; a < 8; a++)
		if (arrs & (1u << a))
			row(call, fn(a, a, 16 + a), "%s v%d.%s, v%d.%s", mn, a, arr_name[a], 16 + a, arr_name[a]);
}

/* arrangement sets */
#define A_BHS 0x3fu   /* 8b..4s */
#define A_ALL 0xbfu   /* 8b..4s, 2d */
#define A_FP 0xb0u    /* 2s, 4s, 2d */
#define A_ACROSS 0x2fu /* 8b 16b 4h 8h 4s */

static void neon(void)
{
	v3("vadd", "add", a64_vadd, A_ALL);
	v3("vsub", "sub", a64_vsub, A_ALL);
	v3("vmul", "mul", a64_vmul, A_BHS);
	v3("vmla", "mla", a64_vmla, A_BHS);
	v3("vsshl", "sshl", a64_vsshl, A_ALL);
	v3("vushl", "ushl", a64_vushl, A_ALL);
	v3("vsmin", "smin", a64_vsmin, A_BHS);
	v3("vsmax", "smax", a64_vsmax, A_BHS);
	v3("vumin", "umin", a64_vumin, A_BHS);
	v3("vumax", "umax", a64_vumax, A_BHS);
	v3("vaddp", "addp", a64_vaddp, A_ALL);
	v3("vcmeq", "cmeq", a64_vcmeq, A_ALL);
	v3("vcmgt", "cmgt", a64_vcmgt, A_ALL);
	v3("vcmge", "cmge", a64_vcmge, A_ALL);
	v3("vcmhi", "cmhi", a64_vcmhi, A_ALL);
	v3("vcmhs", "cmhs", a64_vcmhs, A_ALL);
	v3("vfadd", "fadd", a64_vfadd, A_FP);
	v3("vfsub", "fsub", a64_vfsub, A_FP);
	v3("vfmul", "fmul", a64_vfmul, A_FP);
	v3("vfdiv", "fdiv", a64_vfdiv, A_FP);
	v3("vfmla", "fmla", a64_vfmla, A_FP);
	v3("vfmin", "fmin", a64_vfmin, A_FP);
	v3("vfmax", "fmax", a64_vfmax, A_FP);
	v3("vfcmeq", "fcmeq", a64_vfcmeq, A_FP);
	v3("vfcmgt", "fcmgt", a64_vfcmgt, A_FP);
	v3("vfcmge", "fcmge", a64_vfcmge, A_FP);
	v3("vfaddp", "faddp", a64_vfaddp, A_FP);
	v3("vfmaxp", "fmaxp", a64_vfmaxp, A_FP);
	v3("vfminp", "fminp", a64_vfminp, A_FP);
	v3("vzip1", "zip1", a64_vzip1, A_ALL);
	v3("vzip2", "zip2", a64_vzip2, A_ALL);
	v3("vuzp1", "uzp1", a64_vuzp1, A_ALL);
	v3("vuzp2", "uzp2", a64_vuzp2, A_ALL);
	v2("vneg", "neg", a64_vneg, A_ALL);
	v2("vabs", "abs", a64_vabs, A_ALL);
	v2("vfneg", "fneg", a64_vfneg, A_FP);
	v2("vfabs", "fabs", a64_vfabs, A_FP);
	v2("vfsqrt", "fsqrt", a64_vfsqrt, A_FP);

	static const struct {
		const char *name, *mn;
		uint32_t (*fn)(int, int, int, int);
	} bit[] = {{"vand", "and", a64_vand},
		   {"vorr", "orr", a64_vorr},
		   {"veor", "eor", a64_veor},
		   {"vbic", "bic", a64_vbic},
		   {"vbsl", "bsl", a64_vbsl}};
	char call[TEXT_MAX];
	for (size_t i = 0; i < sizeof bit / sizeof *bit; i++)
		for (int q = 0; q < 2; q++) {
			snprintf(call, sizeof call, "a64_%s", bit[i].name);
			const char *an = q ? "16b" : "8b";
			row(call, bit[i].fn(q, 0, 1, 2), "%s v0.%s, v1.%s, v2.%s", bit[i].mn, an, an, an);
		}
	T(a64_vorr(1, 3, 4, 4), "mov v3.16b, v4.16b");
	T(a64_vorr(0, 3, 4, 4), "mov v3.8b, v4.8b");
	T(a64_vnot(1, 5, 6), "mvn v5.16b, v6.16b");
	T(a64_vnot(0, 5, 6), "mvn v5.8b, v6.8b");

	for (int a = 0; a < 8; a++) {
		if (a == A64_ARR_1D)
			continue;
		unsigned esize = 8u << (a >> 1);
		const char *an = arr_name[a];
		row("a64_vshl_imm", a64_vshl_imm(a, 0, 1, 0), "shl v0.%s, v1.%s, #0", an, an);
		row("a64_vshl_imm", a64_vshl_imm(a, 0, 1, esize - 1), "shl v0.%s, v1.%s, #%u", an, an, esize - 1);
		row("a64_vushr_imm", a64_vushr_imm(a, 2, 3, 1), "ushr v2.%s, v3.%s, #1", an, an);
		row("a64_vushr_imm", a64_vushr_imm(a, 2, 3, esize), "ushr v2.%s, v3.%s, #%u", an, an, esize);
		row("a64_vsshr_imm", a64_vsshr_imm(a, 4, 5, 1), "sshr v4.%s, v5.%s, #1", an, an);
		row("a64_vsshr_imm", a64_vsshr_imm(a, 4, 5, esize), "sshr v4.%s, v5.%s, #%u", an, an, esize);
		static const char gpr[4] = {'w', 'w', 'w', 'x'};
		row("a64_vdup_gpr", a64_vdup_gpr(a, 6, 7), "dup v6.%s, %c7", an, gpr[a >> 1]);
		unsigned lanes = 16u >> (a >> 1);
		row("a64_vdup_lane", a64_vdup_lane(a, 8, 9, 0), "dup v8.%s, v9.%c[0]", an, es_char[a >> 1]);
		row("a64_vdup_lane", a64_vdup_lane(a, 8, 9, lanes - 1), "dup v8.%s, v9.%c[%u]", an,
		    es_char[a >> 1], lanes - 1);
	}
	for (int es = 0; es < 4; es++) {
		unsigned lanes = 16u >> es;
		char e = es_char[es], g = es == 3 ? 'x' : 'w';
		row("a64_vins_gpr", a64_vins_gpr(es, 0, 0, 1), "mov v0.%c[0], %c1", e, g);
		row("a64_vins_gpr", a64_vins_gpr(es, 0, lanes - 1, 1), "mov v0.%c[%u], %c1", e, lanes - 1, g);
		row("a64_vins_lane", a64_vins_lane(es, 2, 1, 3, 0), "mov v2.%c[1], v3.%c[0]", e, e);
		row("a64_vins_lane", a64_vins_lane(es, 2, 0, 3, lanes - 1), "mov v2.%c[0], v3.%c[%u]", e, e,
		    lanes - 1);
		row("a64_vumov", a64_vumov(es, 4, 5, 0), "umov %c4, v5.%c[0]", g, e);
		row("a64_vumov", a64_vumov(es, 4, 5, lanes - 1), "umov %c4, v5.%c[%u]", g, e, lanes - 1);
		if (es < 3)
			row("a64_vsmov", a64_vsmov(1, es, 6, 7, lanes - 1), "smov x6, v7.%c[%u]", e, lanes - 1);
		if (es < 2)
			row("a64_vsmov", a64_vsmov(0, es, 6, 7, 1), "smov w6, v7.%c[1]", e);
	}

	static const char *const regs4[4] = {"v1.16b", "v2.16b", "v3.16b", "v4.16b"};
	for (unsigned len = 1; len <= 4; len++)
		for (int q = 0; q < 2; q++) {
			char list[64] = "";
			for (unsigned k = 0; k < len; k++) {
				strcat(list, k ? ", " : "");
				strcat(list, regs4[k]);
			}
			const char *an = q ? "16b" : "8b";
			row("a64_vtbl", a64_vtbl(q, 0, 1, len, 5), "tbl v0.%s, { %s }, v5.%s", an, list, an);
		}
	T(a64_vtbl(1, 0, 31, 2, 5), "tbl v0.16b, { v31.16b, v0.16b }, v5.16b");
	T(a64_vext(1, 0, 1, 2, 0), "ext v0.16b, v1.16b, v2.16b, #0");
	T(a64_vext(1, 0, 1, 2, 15), "ext v0.16b, v1.16b, v2.16b, #15");
	T(a64_vext(0, 0, 1, 2, 7), "ext v0.8b, v1.8b, v2.8b, #7");
	T(a64_vrev64(A64_ARR_16B, 0, 1), "rev64 v0.16b, v1.16b");
	T(a64_vrev64(A64_ARR_8H, 2, 3), "rev64 v2.8h, v3.8h");
	T(a64_vrev64(A64_ARR_4S, 4, 5), "rev64 v4.4s, v5.4s");
	T(a64_vrev32(A64_ARR_16B, 0, 1), "rev32 v0.16b, v1.16b");
	T(a64_vrev32(A64_ARR_4H, 6, 7), "rev32 v6.4h, v7.4h");
	T(a64_vrev16(A64_ARR_16B, 0, 1), "rev16 v0.16b, v1.16b");
	T(a64_vrev16(A64_ARR_8B, 8, 9), "rev16 v8.8b, v9.8b");

	T(a64_vmovi(A64_ARR_8B, 0, 0x12, 0), "movi v0.8b, #0x12");
	T(a64_vmovi(A64_ARR_16B, 1, 0xff, 0), "movi v1.16b, #0xff");
	T(a64_vmovi(A64_ARR_4H, 2, 0x34, 0), "movi v2.4h, #0x34");
	T(a64_vmovi(A64_ARR_8H, 3, 0x34, 8), "movi v3.8h, #0x34, lsl #8");
	T(a64_vmovi(A64_ARR_2S, 4, 0x56, 0), "movi v4.2s, #0x56");
	T(a64_vmovi(A64_ARR_4S, 5, 0x56, 8), "movi v5.4s, #0x56, lsl #8");
	T(a64_vmovi(A64_ARR_4S, 6, 0x80, 16), "movi v6.4s, #0x80, lsl #16");
	T(a64_vmovi(A64_ARR_2S, 7, 0x1, 24), "movi v7.2s, #0x1, lsl #24");
	T(a64_vmovi(A64_ARR_2D, 8, 0xa5, 0), "movi v8.2d, #0xff00ff0000ff00ff");
	T(a64_vmovi(A64_ARR_2D, 9, 0xff, 0), "movi v9.2d, #0xffffffffffffffff");
	T(a64_vmovi(A64_ARR_2D, 10, 0, 0), "movi v10.2d, #0000000000000000");
	T(a64_vmovi(A64_ARR_2D, 12, 0x01, 0), "movi v12.2d, #0xff");
	T(a64_vmovi(A64_ARR_2D, 13, 0x80, 0), "movi v13.2d, #0xff00000000000000");
	T(a64_vmovi(A64_ARR_16B, 11, 0, 0), "movi v11.16b, #0x0");

	static const struct {
		const char *name, *mn;
		v2_fn fn;
	} across[] = {{"vaddv", "addv", a64_vaddv},
		      {"vsmaxv", "smaxv", a64_vsmaxv},
		      {"vsminv", "sminv", a64_vsminv},
		      {"vumaxv", "umaxv", a64_vumaxv},
		      {"vuminv", "uminv", a64_vuminv}};
	for (size_t i = 0; i < sizeof across / sizeof *across; i++) {
		snprintf(call, sizeof call, "a64_%s", across[i].name);
		for (int a = 0; a < 8; a++)
			if (A_ACROSS & (1u << a))
				row(call, across[i].fn(a, 0, 1), "%s %c0, v1.%s", across[i].mn, es_char[a >> 1],
				    arr_name[a]);
	}

	static const struct {
		const char *name, *mn;
		int post; /* 0 none, 1 imm, 2 reg */
		int load;
	} ldst[] = {{"ld1", "ld1", 0, 1},          {"st1", "st1", 0, 0},
		    {"ld1_post_imm", "ld1", 1, 1}, {"st1_post_imm", "st1", 1, 0},
		    {"ld1_post_reg", "ld1", 2, 1}, {"st1_post_reg", "st1", 2, 0}};
	for (size_t i = 0; i < sizeof ldst / sizeof *ldst; i++) {
		snprintf(call, sizeof call, "a64_%s", ldst[i].name);
		for (unsigned nr = 1; nr <= 4; nr++)
			for (int a = 0; a < 8; a++) {
				if (nr != 1 && nr != 4 && a != A64_ARR_4S && a != A64_ARR_16B)
					continue; /* every arrangement with one and four registers */
				char list[96] = "";
				for (unsigned k = 0; k < nr; k++) {
					char one[16];
					snprintf(one, sizeof one, "%sv%u.%s", k ? ", " : "", (30 + k) % 32, arr_name[a]);
					strcat(list, one);
				}
				uint32_t w;
				char tail[16] = "";
				int bytes = (int)nr * (a & 1 ? 16 : 8);
				if (ldst[i].post == 0)
					w = ldst[i].load ? a64_ld1(a, 30, nr, 3) : a64_st1(a, 30, nr, 3);
				else if (ldst[i].post == 1) {
					w = ldst[i].load ? a64_ld1_post_imm(a, 30, nr, 3) : a64_st1_post_imm(a, 30, nr, 3);
					snprintf(tail, sizeof tail, ", #%d", bytes);
				} else {
					w = ldst[i].load ? a64_ld1_post_reg(a, 30, nr, 3, 4) : a64_st1_post_reg(a, 30, nr, 3, 4);
					snprintf(tail, sizeof tail, ", x4");
				}
				row(call, w, "%s { %s }, [x3]%s", ldst[i].mn, list, tail);
			}
	}
	T(a64_ld1(A64_ARR_4S, 0, 1, A64_SP), "ld1 { v0.4s }, [sp]");
	T(a64_st1_post_imm(A64_ARR_2D, 0, 2, A64_SP), "st1 { v0.2d, v1.2d }, [sp], #32");
}

static void all_forms(void)
{
	dp_imm();
	dp_reg();
	branches();
	loads_stores();
	scalar_fp();
	neon();
	/* not an entry point: the padding between functions (a64_out.c) */
	row("padding", 0x00000000u, "udf #0");
	/* std.simd's (docs/simd.md §6), after the padding so that every row
	 * before keeps its place in the fixture */
	static const char wide_char[] = "hsd";
	for (int a = 0; a < 8; a++)
		if (A_ACROSS & (1u << a))
			row("a64_vuaddlv", a64_vuaddlv(a, 0, 1), "uaddlv %c0, v1.%s", wide_char[a >> 1],
			    arr_name[a]);
	for (int a = 0; a < 8; a++)
		if (A_ACROSS & (1u << a))
			row("a64_vsaddlv", a64_vsaddlv(a, 2, 3), "saddlv %c2, v3.%s", wide_char[a >> 1],
			    arr_name[a]);
	row("a64_vudot", a64_vudot(1, 0, 1, 2), "udot v0.4s, v1.16b, v2.16b");
	row("a64_vudot", a64_vudot(0, 29, 30, 31), "udot v29.2s, v30.8b, v31.8b");
	/* the stage vectorize's conversions and fir's multiply by a lane (docs/simd.md §6, §12) */
	static const char *const wider[3] = {"8h", "4s", "2d"};
	for (int a = 0; a < 6; a++) {
		row("a64_vxtl", a64_vxtl(1, a, 0, 1, 0), "ushll%s v0.%s, v1.%s, #0", (a & 1) ? "2" : "",
		    wider[a >> 1], arr_name[a]);
		row("a64_vxtl", a64_vxtl(0, a, 30, 31, 0), "sshll%s v30.%s, v31.%s, #0", (a & 1) ? "2" : "",
		    wider[a >> 1], arr_name[a]);
		row("a64_vxtn", a64_vxtn(a, 2, 3), "xtn%s v2.%s, v3.%s", (a & 1) ? "2" : "", arr_name[a],
		    wider[a >> 1]);
	}
	row("a64_vxtl", a64_vxtl(1, A64_ARR_16B, 4, 5, 2), "ushll2 v4.8h, v5.16b, #2");
	row("a64_vxtl", a64_vxtl(1, A64_ARR_8B, 6, 7, 7), "ushll v6.8h, v7.8b, #7");
	row("a64_vxtl", a64_vxtl(0, A64_ARR_4H, 8, 9, 15), "sshll v8.4s, v9.4h, #15");
	row("a64_vxtl", a64_vxtl(1, A64_ARR_4S, 10, 11, 31), "ushll2 v10.2d, v11.4s, #31");
	for (int a = 1; a < 6; a += 2) {
		row("a64_vshrn", a64_vshrn(a - 1, 3, 4, 1), "shrn v3.%s, v4.%s, #1", arr_name[a - 1],
		    wider[a >> 1]);
		row("a64_vshrn", a64_vshrn(a, 5, 6, 4u << (a >> 1)), "shrn2 v5.%s, v6.%s, #%u", arr_name[a],
		    wider[a >> 1], 4u << (a >> 1));
		row("a64_vaddw", a64_vaddw(1, a - 1, 7, 8, 9), "uaddw v7.%s, v8.%s, v9.%s", wider[a >> 1],
		    wider[a >> 1], arr_name[a - 1]);
		row("a64_vaddw", a64_vaddw(0, a, 29, 30, 31), "saddw2 v29.%s, v30.%s, v31.%s", wider[a >> 1],
		    wider[a >> 1], arr_name[a]);
	}
	row("a64_vfmul_elem", a64_vfmul_elem(A64_ARR_4S, 0, 1, 2, 0), "fmul v0.4s, v1.4s, v2.s[0]");
	row("a64_vfmul_elem", a64_vfmul_elem(A64_ARR_4S, 4, 5, 31, 3), "fmul v4.4s, v5.4s, v31.s[3]");
	row("a64_vfmul_elem", a64_vfmul_elem(A64_ARR_2S, 7, 8, 16, 1), "fmul v7.2s, v8.2s, v16.s[1]");
	row("a64_vfmul_elem", a64_vfmul_elem(A64_ARR_2D, 9, 10, 17, 1), "fmul v9.2d, v10.2d, v17.d[1]");
	/* a float constant in one instruction (docs/host.md §17, round 2); the
	 * words as Apple clang's assembler made them, the text llvm-objdump's */
	row("a64_fmov_imm", a64_fmov_imm(A64_FP_S, 0, 0x70), "fmov s0, #1.00000000");
	row("a64_fmov_imm", a64_fmov_imm(A64_FP_D, 31, 0x84), "fmov d31, #-2.50000000");
	row("a64_fmov_imm", a64_fmov_imm(A64_FP_S, 5, 0x40), "fmov s5, #0.12500000");
	row("a64_fmov_imm", a64_fmov_imm(A64_FP_D, 3, 0x3F), "fmov d3, #31.00000000");
	T(a64_crc32cx(3, 4, 5), "crc32cx w3, w4, x5");
	T(a64_aese(30, 31), "aese v30.16b, v31.16b");
	T(a64_aesd(30, 31), "aesd v30.16b, v31.16b");
	T(a64_aesmc(30, 31), "aesmc v30.16b, v31.16b");
	T(a64_aesimc(30, 31), "aesimc v30.16b, v31.16b");
}

/* ---- the fixture -------------------------------------------------------------- */

/* llvm-objdump's text as gyr's disassembler prints it: the <symbol> and
 * the // note dropped, every run of blanks one space, no blank at either end. */
static void normalise(const char *in, char *out, size_t n)
{
	size_t k = 0;
	int blank = 0;
	for (const char *p = in; *p && k + 1 < n; p++) {
		if (*p == '<') {
			while (*p && *p != '>')
				p++;
			if (!*p)
				break;
			continue;
		}
		if (p[0] == '/' && p[1] == '/')
			break;
		if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
			blank = 1;
			continue;
		}
		if (blank && k)
			out[k++] = ' ';
		blank = 0;
		out[k++] = *p;
	}
	out[k] = 0;
}

struct fixline {
	uint64_t addr;
	uint32_t word;
	char text[TEXT_MAX];
};

static struct fixline fix[FORMS_MAX];
static int nfix;

static int read_fixture(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "test_a64_forms: cannot open %s\n", path);
		return -1;
	}
	char line[512];
	while (fgets(line, sizeof line, f)) {
		char *p = line;
		while (*p == ' ')
			p++;
		char *end;
		unsigned long long addr = strtoull(p, &end, 16);
		if (end == p || *end != ':')
			continue;
		p = end + 1;
		while (*p == ' ' || *p == '\t')
			p++;
		unsigned long word = strtoul(p, &end, 16);
		if (end - p != 8)
			continue;
		if (nfix >= FORMS_MAX) {
			fprintf(stderr, "test_a64_forms: %s has more than FORMS_MAX lines\n", path);
			fclose(f);
			return -1;
		}
		fix[nfix].addr = addr;
		fix[nfix].word = (uint32_t)word;
		normalise(end, fix[nfix].text, sizeof fix[nfix].text);
		nfix++;
	}
	fclose(f);
	return 0;
}

/* every `uint32_t a64_NAME(` of the header is the name of some row */
static int check_entry_points(const char *header, int *nentries)
{
	FILE *f = fopen(header, "r");
	if (!f) {
		fprintf(stderr, "test_a64_forms: cannot open %s\n", header);
		return -1;
	}
	char line[512];
	int missing = 0;
	*nentries = 0;
	while (fgets(line, sizeof line, f)) {
		if (strncmp(line, "uint32_t a64_", 13) != 0)
			continue;
		char name[64];
		size_t k = 0;
		for (const char *p = line + 9; (isalnum((unsigned char)*p) || *p == '_') && k + 1 < sizeof name; p++)
			name[k++] = *p;
		name[k] = 0;
		(*nentries)++;
		int found = 0;
		for (int i = 0; i < nforms && !found; i++) {
			size_t m = strcspn(forms[i].call, "(");
			found = m == k && strncmp(forms[i].call, name, k) == 0;
		}
		if (!found) {
			fprintf(stderr, "test_a64_forms: %s (%s) is called by no row\n", name, header);
			missing++;
		}
	}
	fclose(f);
	return missing;
}

int main(int argc, char **argv)
{
	all_forms();
	if (argc == 2 && !strcmp(argv[1], "--source")) {
		printf("// The forms of test/unit/test_a64_forms.c, for test/a64/objdump.sh.\n");
		printf("\t.text\n\t.globl\tforms\nforms:\n");
		for (int i = 0; i < nforms; i++) {
			if (forms[i].raw)
				printf("\t.inst\t0x%08x\t// %s\n", forms[i].word, forms[i].text);
			else
				printf("\t%s\n", forms[i].text);
		}
		return 0;
	}
	if (argc == 2 && !strcmp(argv[1], "--list")) {
		for (int i = 0; i < nforms; i++) {
			char buf[128];
			a64_disasm(forms[i].word, 4u * (uint64_t)i, buf, sizeof buf);
			printf("%8x:\t%08x \t%s\n", 4 * i, forms[i].word, buf);
		}
		return 0;
	}
	if (argc != 3) {
		fprintf(stderr, "usage: test_a64_forms HEADER FIXTURE | --source | --list\n");
		return 2;
	}
	int nentries = 0;
	int missing = check_entry_points(argv[1], &nentries);
	CHECK(missing == 0);
	if (read_fixture(argv[2]) != 0)
		return 1;
	if (nfix != nforms)
		fprintf(stderr, "test_a64_forms: %d rows, %s has %d instructions (UPDATE with test/a64/objdump.sh)\n",
			nforms, argv[2], nfix);
	CHECK(nfix == nforms);
	int bad_word = 0, bad_text = 0;
	for (int i = 0; i < nforms && i < nfix; i++) {
		char buf[128], mine[TEXT_MAX];
		if (fix[i].addr != 4u * (uint64_t)i) {
			fprintf(stderr, "test_a64_forms: line %d of the fixture is at 0x%llx\n", i,
				(unsigned long long)fix[i].addr);
			bad_word++;
			continue;
		}
		if (forms[i].word != fix[i].word) {
			fprintf(stderr, "word  %4x %s: gyr %08x, llvm %08x (%s)\n", 4 * i, forms[i].call, forms[i].word,
				fix[i].word, forms[i].text);
			bad_word++;
		}
		a64_disasm(forms[i].word, 4u * (uint64_t)i, buf, sizeof buf);
		normalise(buf, mine, sizeof mine);
		if (strcmp(mine, fix[i].text) != 0) {
			fprintf(stderr, "text  %4x %s: gyr \"%s\", llvm-objdump \"%s\"\n", 4 * i, forms[i].call, mine,
				fix[i].text);
			bad_text++;
		}
	}
	CHECK(bad_word == 0);
	CHECK(bad_text == 0);
	if (!check_failures)
		printf("a64 forms: %d instructions as llvm-objdump prints them, %d entry points\n", nforms, nentries);
	return CHECK_DONE();
}
