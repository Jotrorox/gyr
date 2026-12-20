/* Comprehensive unit test for the AArch64 encoder and disassembler
 * (src/a64_enc.c). Golden 32-bit encodings are cross-checked against
 * LLVM 22 clang (--target=aarch64-linux-gnu) + llvm-objdump. */

#include "a64_enc.h"
#include "check.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t must_bm(uint64_t val, int sf)
{
	uint32_t imm13 = 0;
	int ok = a64_encode_bitmask(val, sf, &imm13);
	CHECK(ok == 1);
	uint64_t dec = 0;
	int dok = a64_decode_bitmask(sf, imm13, &dec);
	CHECK(dok == 1);
	uint64_t mask = sf ? UINT64_MAX : 0xFFFFFFFFULL;
	CHECK(dec == (val & mask));
	return imm13;
}

static void check_enc(uint32_t got, uint32_t want, const char *expect_prefix)
{
	char buf[128];
	CHECK(got == want);
	int n = a64_disasm(got, 0x10000ULL, buf, sizeof buf);
	CHECK(n > 0);
	CHECK(buf[0] != '.'); /* must decode, never fall back to .inst */
	if (expect_prefix != NULL && strncmp(buf, expect_prefix, strlen(expect_prefix)) != 0)
		fprintf(stderr, "%08x: \"%s\", want \"%s\"\n", got, buf, expect_prefix);
	if (expect_prefix != NULL)
		CHECK(strncmp(buf, expect_prefix, strlen(expect_prefix)) == 0);
}

static void test_bitmask_immediates(void)
{
	/* Unrepresentable: all-0 and all-1 in both widths. */
	CHECK(a64_encode_bitmask(0, 1, NULL) == 0);
	CHECK(a64_encode_bitmask(UINT64_MAX, 1, NULL) == 0);
	CHECK(a64_encode_bitmask(0, 0, NULL) == 0);
	CHECK(a64_encode_bitmask(0xFFFFFFFFULL, 0, NULL) == 0);

	/* Unrepresentable non-repeating / multi-run patterns. */
	CHECK(a64_encode_bitmask(0x15, 1, NULL) == 0);
	CHECK(a64_encode_bitmask(0x103, 0, NULL) == 0);
	CHECK(a64_encode_bitmask(0x12345678ULL, 1, NULL) == 0);

	/* Representable 64-bit and 32-bit masks (single runs, wrapped runs, repeating elements). */
	static const uint64_t good64[] = {
		1ULL,
		0xFFULL,
		0xFFFFULL,
		0xFFFFFFFFULL,
		0x8000000000000000ULL,
		0x8000000000000001ULL,
		0xF00000000000000FULL,
		0x5555555555555555ULL,
		0xAAAAAAAAAAAAAAAAULL,
		0x3333333333333333ULL,
		0x0F0F0F0F0F0F0F0FULL,
		0x00FF00FF00FF00FFULL,
		0x0000FFFF0000FFFFULL,
		0x00000000FFFF0000ULL,
		0xFFFFFFFFFFFFFFF0ULL,
		0x7FFFFFFFFFFFFFFFULL,
	};
	for (size_t i = 0; i < sizeof good64 / sizeof *good64; i++)
		(void)must_bm(good64[i], 1);

	static const uint64_t good32[] = {
		1U,
		0xFFU,
		0xFFFFU,
		0x80000000U,
		0x80000001U,
		0xF000000FU,
		0x55555555U,
		0xAAAAAAAAU,
		0x0F0F0F0FU,
		0x00FF00FFU,
		0xFFFFFFF0U,
		0x7FFFFFFFU,
	};
	for (size_t i = 0; i < sizeof good32 / sizeof *good32; i++)
		(void)must_bm(good32[i], 0);

	/* Exhaustive check of all 13-bit decoder inputs: valid ones re-encode to the same value. */
	int uniq64 = 0, uniq32 = 0;
	for (uint32_t imm = 0; imm < 8192u; imm++) {
		uint64_t v = 0;
		if (a64_decode_bitmask(1, imm, &v)) {
			uint32_t re = 0;
			uint64_t v2 = 0;
			CHECK(a64_encode_bitmask(v, 1, &re) == 1);
			CHECK(a64_decode_bitmask(1, re, &v2) == 1);
			CHECK(v2 == v);
			if (re == imm)
				uniq64++;
		}
		if (a64_decode_bitmask(0, imm, &v)) {
			uint32_t re = 0;
			uint64_t v2 = 0;
			CHECK(a64_encode_bitmask(v, 0, &re) == 1);
			CHECK(a64_decode_bitmask(0, re, &v2) == 1);
			CHECK(v2 == v);
			if (re == imm)
				uniq32++;
		}
	}
	/* Standard AArch64 distinct logical immediate counts: 5334 for 64-bit, 1302 for 32-bit. */
	CHECK(uniq64 == 5334);
	CHECK(uniq32 == 1302);
}

static void test_dp_imm(void)
{
	check_enc(a64_add_imm(1, A64_X0, A64_X1, 42, 0),      0x9100a820u, "add x0, x1, #42");
	check_enc(a64_add_imm(0, A64_W2, A64_W3, 100, 1),     0x11419062u, "add w2, w3, #100, lsl #12");
	check_enc(a64_adds_imm(1, A64_X4, A64_X5, 0xfff, 0),  0xb13ffca4u, "adds x4, x5, #4095");
	check_enc(a64_sub_imm(1, A64_SP, A64_SP, 32, 0),      0xd10083ffu, "sub sp, sp, #32");
	check_enc(a64_subs_imm(0, A64_W6, A64_W7, 1, 0),      0x710004e6u, "subs w6, w7, #1");
	check_enc(a64_cmp_imm(1, A64_X8, 123, 0),             0xf101ed1fu, "cmp x8, #123");
	check_enc(a64_cmn_imm(0, A64_W9, 7, 1),               0x31401d3fu, "cmn w9, #7, lsl #12");
	check_enc(a64_mov_sp(1, A64_X29, A64_SP),             0x910003fdu, "mov x29, sp");

	check_enc(a64_and_imm(1, A64_X0, A64_X1, must_bm(0xffULL, 1)),                 0x92401c20u, "and x0, x1, #0xff");
	check_enc(a64_and_imm(0, A64_W0, A64_W1, must_bm(0xffffULL, 0)),               0x12003c20u, "and w0, w1, #0xffff");
	check_enc(a64_orr_imm(1, A64_X2, A64_X3, must_bm(0x5555555555555555ULL, 1)),   0xb200f062u, "orr x2, x3, #0x5555555555555555");
	check_enc(a64_eor_imm(1, A64_X4, A64_X5, must_bm(0x8000000000000000ULL, 1)),   0xd24100a4u, "eor x4, x5, #0x8000000000000000");
	check_enc(a64_ands_imm(0, A64_W6, A64_W7, must_bm(0xf000000fU, 0)),            0x72041ce6u, "ands w6, w7, #0xf000000f");
	check_enc(a64_tst_imm(1, A64_X8, must_bm(0x100ULL, 1)),                        0xf278011fu, "tst x8, #0x100");

	check_enc(a64_movz(1, A64_X0, 0x1234, 0),  0xd2824680u, "mov x0, #4660");
	check_enc(a64_movz(1, A64_X1, 0xabcd, 2),  0xd2d579a1u, "mov x1, #188896956645376");
	check_enc(a64_movn(0, A64_W2, 0x5678, 1),  0x12aacf02u, "mov w2, #-1450704897");
	check_enc(a64_movk(1, A64_X3, 0x9999, 3),  0xf2f33323u, "movk x3, #39321, lsl #48");

	check_enc(a64_adr(A64_X0, 0),              0x10000000u, "adr x0, 0x10000");
	check_enc(a64_adr(A64_X1, 16),             0x10000081u, "adr x1, 0x10010");
	check_enc(a64_adr(A64_X2, -12),            0x10ffffa2u, "adr x2, 0xfff4");
	check_enc(a64_adrp(A64_X3, 0),             0x90000003u, "adrp x3, 0x10000");
	check_enc(a64_adrp(A64_X4, 4096 * 5),      0xb0000024u, "adrp x4, 0x15000");
	check_enc(a64_adrp(A64_X5, -4096 * 3),     0xb0ffffe5u, "adrp x5, 0xd000");

	check_enc(a64_lsl_imm(1, A64_X0, A64_X1, 7),      0xd379e020u, "lsl x0, x1, #7");
	check_enc(a64_lsl_imm(0, A64_W0, A64_W1, 3),      0x531d7020u, "lsl w0, w1, #3");
	check_enc(a64_lsr_imm(1, A64_X2, A64_X3, 12),     0xd34cfc62u, "lsr x2, x3, #12");
	check_enc(a64_asr_imm(0, A64_W4, A64_W5, 5),      0x13057ca4u, "asr w4, w5, #5");
	check_enc(a64_ubfx(1, A64_X6, A64_X7, 8, 16),     0xd3485ce6u, "ubfx x6, x7, #8, #16");
	check_enc(a64_sbfx(0, A64_W8, A64_W9, 4, 12),     0x13043d28u, "sbfx w8, w9, #4, #12");
	check_enc(a64_bfi(1, A64_X10, A64_X11, 16, 8),    0xb3701d6au, "bfi x10, x11, #16, #8");
	check_enc(a64_bfxil(0, A64_W12, A64_W13, 2, 6),   0x33021dacU, "bfxil w12, w13, #2, #6");
	check_enc(a64_sxtb(1, A64_X0, A64_W1),            0x93401c20u, "sxtb x0, w1");
	check_enc(a64_sxtb(0, A64_W0, A64_W1),            0x13001c20u, "sxtb w0, w1");
	check_enc(a64_sxth(1, A64_X2, A64_W3),            0x93403c62u, "sxth x2, w3");
	check_enc(a64_sxtw(A64_X4, A64_W5),               0x93407ca4u, "sxtw x4, w5");
	check_enc(a64_uxtb(A64_W6, A64_W7),               0x53001ce6u, "uxtb w6, w7");
	check_enc(a64_uxth(A64_W8, A64_W9),               0x53003d28u, "uxth w8, w9");
	check_enc(a64_extr(1, A64_X0, A64_X1, A64_X2, 13),0x93c23420u, "extr x0, x1, x2, #13");
	check_enc(a64_ror_imm(0, A64_W3, A64_W4, 7),      0x13841c83u, "ror w3, w4, #7");
}

static void test_dp_reg(void)
{
	check_enc(a64_add_reg(1, A64_X0, A64_X1, A64_X2, A64_LSL, 3),    0x8b020c20u, "add x0, x1, x2, lsl #3");
	check_enc(a64_adds_reg(0, A64_W3, A64_W4, A64_W5, A64_LSR, 1),   0x2b450483u, "adds w3, w4, w5, lsr #1");
	check_enc(a64_sub_reg(1, A64_X6, A64_X7, A64_X8, A64_ASR, 2),    0xcb8808e6u, "sub x6, x7, x8, asr #2");
	check_enc(a64_subs_reg(1, A64_X9, A64_X10, A64_X11, A64_LSL, 0), 0xeb0b0149u, "subs x9, x10, x11");
	check_enc(a64_cmp_reg(1, A64_X0, A64_X1, A64_LSL, 0),            0xeb01001fu, "cmp x0, x1");
	check_enc(a64_cmn_reg(0, A64_W2, A64_W3, A64_LSL, 4),            0x2b03105fu, "cmn w2, w3, lsl #4");
	check_enc(a64_neg_reg(1, A64_X4, A64_X5, A64_LSL, 0),            0xcb0503e4u, "neg x4, x5");
	check_enc(a64_negs_reg(0, A64_W6, A64_W7, A64_LSL, 0),           0x6b0703e6u, "negs w6, w7");

	check_enc(a64_add_ext(1, A64_X0, A64_SP, A64_W1, A64_SXTW, 2),   0x8b21cbe0u, "add x0, sp, w1, sxtw #2");
	check_enc(a64_adds_ext(1, A64_X2, A64_X3, A64_W4, A64_UXTH, 1),  0xab242462u, "adds x2, x3, w4, uxth #1");
	check_enc(a64_sub_ext(0, A64_W5, A64_WSP, A64_W6, A64_UXTB, 0),  0x4b2603e5u, "sub w5, wsp, w6, uxtb");
	check_enc(a64_subs_ext(1, A64_X7, A64_X8, A64_X9, A64_SXTX, 3),  0xeb29ed07u, "subs x7, x8, x9, sxtx #3");

	check_enc(a64_and_reg(1, A64_X0, A64_X1, A64_X2, A64_LSL, 0),    0x8a020020u, "and x0, x1, x2");
	check_enc(a64_bic_reg(0, A64_W3, A64_W4, A64_W5, A64_ROR, 5),    0x0ae51483u, "bic w3, w4, w5, ror #5");
	check_enc(a64_orr_reg(1, A64_X6, A64_X7, A64_X8, A64_LSR, 4),    0xaa4810e6u, "orr x6, x7, x8, lsr #4");
	check_enc(a64_orn_reg(1, A64_X9, A64_X10, A64_X11, A64_LSL, 0),  0xaa2b0149u, "orn x9, x10, x11");
	check_enc(a64_eor_reg(0, A64_W12, A64_W13, A64_W14, A64_ASR, 2), 0x4a8e09acu, "eor w12, w13, w14, asr #2");
	check_enc(a64_eon_reg(1, A64_X0, A64_X1, A64_X2, A64_LSL, 1),    0xca220420u, "eon x0, x1, x2, lsl #1");
	check_enc(a64_ands_reg(1, A64_X3, A64_X4, A64_X5, A64_LSL, 0),   0xea050083u, "ands x3, x4, x5");
	check_enc(a64_bics_reg(0, A64_W6, A64_W7, A64_W8, A64_LSL, 0),   0x6a2800e6u, "bics w6, w7, w8");
	check_enc(a64_mov_reg(1, A64_X0, A64_X19),                       0xaa1303e0u, "mov x0, x19");
	check_enc(a64_mvn_reg(0, A64_W1, A64_W2),                        0x2a2203e1u, "mvn w1, w2");
	check_enc(a64_tst_reg(1, A64_X3, A64_X4, A64_LSL, 0),            0xea04007fu, "tst x3, x4");

	check_enc(a64_udiv(1, A64_X0, A64_X1, A64_X2),                   0x9ac20820u, "udiv x0, x1, x2");
	check_enc(a64_sdiv(0, A64_W3, A64_W4, A64_W5),                   0x1ac50c83u, "sdiv w3, w4, w5");
	check_enc(a64_lslv(1, A64_X6, A64_X7, A64_X8),                   0x9ac820e6u, "lsl x6, x7, x8");
	check_enc(a64_lsrv(0, A64_W9, A64_W10, A64_W11),                 0x1acb2549u, "lsr w9, w10, w11");
	check_enc(a64_asrv(1, A64_X12, A64_X13, A64_X14),                0x9ace29acu, "asr x12, x13, x14");
	check_enc(a64_rorv(0, A64_W0, A64_W1, A64_W2),                   0x1ac22c20u, "ror w0, w1, w2");

	check_enc(a64_madd(1, A64_X0, A64_X1, A64_X2, A64_X3),           0x9b020c20u, "madd x0, x1, x2, x3");
	check_enc(a64_msub(0, A64_W4, A64_W5, A64_W6, A64_W7),           0x1b069ca4u, "msub w4, w5, w6, w7");
	check_enc(a64_mul(1, A64_X8, A64_X9, A64_X10),                   0x9b0a7d28u, "mul x8, x9, x10");
	check_enc(a64_smaddl(A64_X0, A64_W1, A64_W2, A64_X3),            0x9b220c20u, "smaddl x0, w1, w2, x3");
	check_enc(a64_umaddl(A64_X4, A64_W5, A64_W6, A64_X7),            0x9ba61ca4u, "umaddl x4, w5, w6, x7");
	check_enc(a64_smull(A64_X8, A64_W9, A64_W10),                    0x9b2a7d28u, "smull x8, w9, w10");
	check_enc(a64_umull(A64_X11, A64_W12, A64_W13),                  0x9bad7d8bu, "umull x11, w12, w13");
	check_enc(a64_smulh(A64_X0, A64_X1, A64_X2),                     0x9b427c20u, "smulh x0, x1, x2");
	check_enc(a64_umulh(A64_X3, A64_X4, A64_X5),                     0x9bc57c83u, "umulh x3, x4, x5");

	check_enc(a64_csel(1, A64_X0, A64_X1, A64_X2, A64_LT),           0x9a82b020u, "csel x0, x1, x2, lt");
	check_enc(a64_csinc(0, A64_W3, A64_W4, A64_W5, A64_NE),          0x1a851483u, "csinc w3, w4, w5, ne");
	check_enc(a64_csinv(1, A64_X6, A64_X7, A64_X8, A64_GE),          0xda88a0e6u, "csinv x6, x7, x8, ge");
	check_enc(a64_csneg(0, A64_W9, A64_W10, A64_W11, A64_HI),        0x5a8b8549u, "csneg w9, w10, w11, hi");
	check_enc(a64_cset(1, A64_X0, A64_EQ),                           0x9a9f17e0u, "cset x0, eq");
	check_enc(a64_csetm(0, A64_W1, A64_VS),                          0x5a9f73e1u, "csetm w1, vs");
	check_enc(a64_cinc(1, A64_X2, A64_X3, A64_LO),                   0x9a832462u, "cinc x2, x3, lo");

	check_enc(a64_rbit(1, A64_X0, A64_X1),                           0xdac00020u, "rbit x0, x1");
	check_enc(a64_rev(1, A64_X2, A64_X3),                            0xdac00c62u, "rev x2, x3");
	check_enc(a64_rev(0, A64_W4, A64_W5),                            0x5ac008a4u, "rev w4, w5");
	check_enc(a64_rev16(1, A64_X6, A64_X7),                          0xdac004e6u, "rev16 x6, x7");
	check_enc(a64_rev32(A64_X8, A64_X9),                             0xdac00928u, "rev32 x8, x9");
	check_enc(a64_clz(1, A64_X10, A64_X11),                          0xdac0116au, "clz x10, x11");
}

static void test_branches_sys(void)
{
	check_enc(a64_b(64),                                 0x14000010u, "b 0x10040");
	check_enc(a64_b(-16),                                0x17fffffcu, "b 0xfff0");
	check_enc(a64_bl(128),                               0x94000020u, "bl 0x10080");
	check_enc(a64_b_cond(A64_LE, -24),                   0x54ffff4du, "b.le 0xffe8");
	check_enc(a64_cbz(1, A64_X0, 32),                    0xb4000100u, "cbz x0, 0x10020");
	check_enc(a64_cbnz(0, A64_W5, -8),                   0x35ffffc5u, "cbnz w5, 0xfff8");
	check_enc(a64_tbz(A64_W3, 7, 16),                    0x36380083u, "tbz w3, #7, 0x10010");
	check_enc(a64_tbnz(A64_X4, 45, -12),                 0xb76fffa4u, "tbnz x4, #45, 0xfff4");
	check_enc(a64_br(A64_X16),                           0xd61f0200u, "br x16");
	check_enc(a64_blr(A64_X17),                          0xd63f0220u, "blr x17");
	check_enc(a64_ret(A64_LR),                           0xd65f03c0u, "ret");
	check_enc(a64_ret(A64_X10),                          0xd65f0140u, "ret x10");

	check_enc(a64_svc(0),                                0xd4000001u, "svc #0");
	check_enc(a64_svc(0x80),                             0xd4001001u, "svc #0x80");
	check_enc(a64_brk(1),                                0xd4200020u, "brk #0x1");
	check_enc(a64_nop(),                                 0xd503201fu, "nop");
	check_enc(a64_yield(),                               0xd503203fu, "yield");
	check_enc(a64_dmb(A64_BAR_ISH),                      0xd5033bbfu, "dmb ish");
	check_enc(a64_dsb(A64_BAR_SY),                       0xd5033f9fu, "dsb sy");
	check_enc(a64_isb(15),                               0xd5033fdfu, "isb");
	check_enc(a64_clrex(15),                             0xd5033f5fu, "clrex");
	check_enc(a64_mrs(A64_X0, A64_SYS_CNTVCT_EL0),       0xd53be040u, "mrs x0, CNTVCT_EL0");
	check_enc(a64_mrs(A64_X1, A64_SYS_TPIDR_EL0),        0xd53bd041u, "mrs x1, TPIDR_EL0");
	check_enc(a64_msr(A64_SYS_NZCV, A64_X2),             0xd51b4202u, "msr NZCV, x2");
}

static void test_loads_stores(void)
{
	check_enc(a64_ldr_uimm(1, A64_X0, A64_SP, 24),       0xf9400fe0u, "ldr x0, [sp, #24]");
	check_enc(a64_str_uimm(0, A64_W1, A64_X2, 16),       0xb9001041u, "str w1, [x2, #16]");
	check_enc(a64_ldrb_uimm(A64_W3, A64_X4, 7),          0x39401c83u, "ldrb w3, [x4, #7]");
	check_enc(a64_strb_uimm(A64_W5, A64_X6, 0),          0x390000c5u, "strb w5, [x6]");
	check_enc(a64_ldrh_uimm(A64_W7, A64_X8, 10),         0x79401507u, "ldrh w7, [x8, #10]");
	check_enc(a64_strh_uimm(A64_W9, A64_X10, 4),         0x79000949u, "strh w9, [x10, #4]");
	check_enc(a64_ldrsb_uimm(1, A64_X0, A64_X1, 3),      0x39800c20u, "ldrsb x0, [x1, #3]");
	check_enc(a64_ldrsb_uimm(0, A64_W0, A64_X1, 3),      0x39c00c20u, "ldrsb w0, [x1, #3]");
	check_enc(a64_ldrsh_uimm(1, A64_X2, A64_X3, 6),      0x79800c62u, "ldrsh x2, [x3, #6]");
	check_enc(a64_ldrsh_uimm(0, A64_W2, A64_X3, 6),      0x79c00c62u, "ldrsh w2, [x3, #6]");
	check_enc(a64_ldrsw_uimm(A64_X4, A64_X5, 12),        0xb9800ca4u, "ldrsw x4, [x5, #12]");

	check_enc(a64_ldur(1, A64_X0, A64_FP, -16),          0xf85f03a0u, "ldur x0, [x29, #-16]");
	check_enc(a64_stur(0, A64_W1, A64_FP, -4),           0xb81fc3a1u, "stur w1, [x29, #-4]");
	check_enc(a64_ldurb(A64_W2, A64_X3, -1),             0x385ff062u, "ldurb w2, [x3, #-1]");
	check_enc(a64_sturb(A64_W4, A64_X5, 5),              0x380050a4u, "sturb w4, [x5, #5]");
	check_enc(a64_ldurh(A64_W6, A64_X7, -2),             0x785fe0e6u, "ldurh w6, [x7, #-2]");
	check_enc(a64_sturh(A64_W8, A64_X9, -6),             0x781fa128u, "sturh w8, [x9, #-6]");
	check_enc(a64_ldursb(1, A64_X0, A64_X1, -8),         0x389f8020u, "ldursb x0, [x1, #-8]");
	check_enc(a64_ldursh(0, A64_W2, A64_X3, -10),        0x78df6062u, "ldursh w2, [x3, #-10]");
	check_enc(a64_ldursw(A64_X4, A64_X5, -12),           0xb89f40a4u, "ldursw x4, [x5, #-12]");

	check_enc(a64_ldr_pre(1, A64_X0, A64_SP, -16),       0xf85f0fe0u, "ldr x0, [sp, #-16]!");
	check_enc(a64_str_pre(0, A64_W1, A64_X2, -8),        0xb81f8c41u, "str w1, [x2, #-8]!");
	check_enc(a64_ldr_post(1, A64_X3, A64_X4, 8),        0xf8408483u, "ldr x3, [x4], #8");
	check_enc(a64_str_post(0, A64_W5, A64_X6, 4),        0xb80044c5u, "str w5, [x6], #4");

	check_enc(a64_ldr_reg(1, A64_X0, A64_X1, A64_X2, A64_UXTX, 1),   0xf8627820u, "ldr x0, [x1, x2, lsl #3]");
	check_enc(a64_str_reg(0, A64_W3, A64_X4, A64_W5, A64_SXTW, 1),   0xb825d883u, "str w3, [x4, w5, sxtw #2]");
	check_enc(a64_ldrb_reg(A64_W6, A64_X7, A64_X8, A64_UXTX, 0),     0x386868e6u, "ldrb w6, [x7, x8]");
	check_enc(a64_strb_reg(A64_W9, A64_X10, A64_W11, A64_UXTW, 0),   0x382b4949u, "strb w9, [x10, w11, uxtw]");
	check_enc(a64_ldrh_reg(A64_W0, A64_X1, A64_X2, A64_UXTX, 1),     0x78627820u, "ldrh w0, [x1, x2, lsl #1]");
	check_enc(a64_strh_reg(A64_W3, A64_X4, A64_X5, A64_UXTX, 0),     0x78256883u, "strh w3, [x4, x5]");
	check_enc(a64_ldrsb_reg(1, A64_X6, A64_X7, A64_X8, A64_UXTX, 0), 0x38a868e6u, "ldrsb x6, [x7, x8]");
	check_enc(a64_ldrsh_reg(0, A64_W9, A64_X10, A64_X11, A64_UXTX, 1), 0x78eb7949u, "ldrsh w9, [x10, x11, lsl #1]");
	check_enc(a64_ldrsw_reg(A64_X0, A64_X1, A64_X2, A64_UXTX, 1),    0xb8a27820u, "ldrsw x0, [x1, x2, lsl #2]");

	check_enc(a64_ldp(1, A64_X0, A64_X1, A64_SP, 16),             0xa94107e0u, "ldp x0, x1, [sp, #16]");
	check_enc(a64_stp(0, A64_W2, A64_W3, A64_X4, -8),             0x293f0c82u, "stp w2, w3, [x4, #-8]");
	check_enc(a64_stp_pre(1, A64_FP, A64_LR, A64_SP, -32),        0xa9be7bfdu, "stp x29, x30, [sp, #-32]!");
	check_enc(a64_ldp_post(1, A64_FP, A64_LR, A64_SP, 32),        0xa8c27bfdu, "ldp x29, x30, [sp], #32");
	check_enc(a64_ldp_pre(0, A64_W0, A64_W1, A64_X2, -16),        0x29fe0440u, "ldp w0, w1, [x2, #-16]!");
	check_enc(a64_stp_post(0, A64_W3, A64_W4, A64_X5, 16),        0x288210a3u, "stp w3, w4, [x5], #16");
	check_enc(a64_ldp_fp(A64_FP_D, A64_V8, A64_V9, A64_SP, 32),   0x6d4227e8u, "ldp d8, d9, [sp, #32]");
	check_enc(a64_stp_fp(A64_FP_S, A64_V0, A64_V1, A64_X2, -8),   0x2d3f0440u, "stp s0, s1, [x2, #-8]");
	check_enc(a64_stp_fp_pre(A64_FP_Q, A64_V2, A64_V3, A64_SP, -32), 0xadbf0fe2u, "stp q2, q3, [sp, #-32]!");
	check_enc(a64_ldp_fp_post(A64_FP_D, A64_V10, A64_V11, A64_SP, 16), 0x6cc12feau, "ldp d10, d11, [sp], #16");

	check_enc(a64_ldaxr(1, A64_X0, A64_X1),              0xc85ffc20u, "ldaxr x0, [x1]");
	check_enc(a64_stlxr(1, A64_W2, A64_X3, A64_X4),      0xc802fc83u, "stlxr w2, x3, [x4]");
	check_enc(a64_ldaxr(0, A64_W5, A64_X6),              0x885ffcc5u, "ldaxr w5, [x6]");
	check_enc(a64_stlxr(0, A64_W7, A64_W8, A64_X9),      0x8807fd28u, "stlxr w7, w8, [x9]");
	check_enc(a64_ldaxrb(A64_W0, A64_X1),                0x085ffc20u, "ldaxrb w0, [x1]");
	check_enc(a64_stlxrb(A64_W2, A64_W3, A64_X4),        0x0802fc83u, "stlxrb w2, w3, [x4]");
	check_enc(a64_ldaxrh(A64_W5, A64_X6),                0x485ffcc5u, "ldaxrh w5, [x6]");
	check_enc(a64_stlxrh(A64_W7, A64_W8, A64_X9),        0x4807fd28u, "stlxrh w7, w8, [x9]");
	check_enc(a64_ldar(1, A64_X0, A64_X1),               0xc8dffc20u, "ldar x0, [x1]");
	check_enc(a64_stlr(0, A64_W2, A64_X3),               0x889ffc62u, "stlr w2, [x3]");
	check_enc(a64_ldarb(A64_W4, A64_X5),                 0x08dffca4u, "ldarb w4, [x5]");
	check_enc(a64_stlrb(A64_W6, A64_X7),                 0x089ffce6u, "stlrb w6, [x7]");
	check_enc(a64_ldarh(A64_W8, A64_X9),                 0x48dffd28u, "ldarh w8, [x9]");
	check_enc(a64_stlrh(A64_W10, A64_X11),               0x489ffd6au, "stlrh w10, [x11]");

	check_enc(a64_ldr_fp_uimm(A64_FP_S, A64_V0, A64_X1, 12), 0xbd400c20u, "ldr s0, [x1, #12]");
	check_enc(a64_str_fp_uimm(A64_FP_D, A64_V2, A64_SP, 24), 0xfd000fe2u, "str d2, [sp, #24]");
	check_enc(a64_ldr_fp_uimm(A64_FP_Q, A64_V3, A64_X4, 32), 0x3dc00883u, "ldr q3, [x4, #32]");
	check_enc(a64_str_fp_uimm(A64_FP_Q, A64_V5, A64_X6, 0),  0x3d8000c5u, "str q5, [x6]");
	check_enc(a64_ldur_fp(A64_FP_D, A64_V7, A64_FP, -16),    0xfc5f03a7u, "ldur d7, [x29, #-16]");
	check_enc(a64_stur_fp(A64_FP_S, A64_V8, A64_FP, -4),     0xbc1fc3a8u, "stur s8, [x29, #-4]");
	check_enc(a64_ldr_fp_reg(A64_FP_D, A64_V0, A64_X1, A64_X2, A64_UXTX, 1), 0xfc627820u, "ldr d0, [x1, x2, lsl #3]");
	check_enc(a64_str_fp_reg(A64_FP_Q, A64_V3, A64_X4, A64_X5, A64_UXTX, 1), 0x3ca57883u, "str q3, [x4, x5, lsl #4]");
	check_enc(a64_ldr_fp_pre(A64_FP_D, A64_V6, A64_SP, -8),  0xfc5f8fe6u, "ldr d6, [sp, #-8]!");
	check_enc(a64_str_fp_post(A64_FP_S, A64_V7, A64_X8, 4),  0xbc004507u, "str s7, [x8], #4");
}

static void test_scalar_fp(void)
{
	check_enc(a64_fmov_reg(A64_FP_S, A64_V0, A64_V1),         0x1e204020u, "fmov s0, s1");
	check_enc(a64_fmov_reg(A64_FP_D, A64_V2, A64_V3),         0x1e604062u, "fmov d2, d3");
	check_enc(a64_fmov_gpr_to_fp(A64_FP_S, A64_V0, A64_W1),   0x1e270020u, "fmov s0, w1");
	check_enc(a64_fmov_gpr_to_fp(A64_FP_D, A64_V2, A64_X3),   0x9e670062u, "fmov d2, x3");
	check_enc(a64_fmov_fp_to_gpr(A64_FP_S, A64_W4, A64_V5),   0x1e2600a4u, "fmov w4, s5");
	check_enc(a64_fmov_fp_to_gpr(A64_FP_D, A64_X6, A64_V7),   0x9e6600e6u, "fmov x6, d7");
	check_enc(a64_fadd(A64_FP_S, A64_V0, A64_V1, A64_V2),     0x1e222820u, "fadd s0, s1, s2");
	check_enc(a64_fsub(A64_FP_D, A64_V3, A64_V4, A64_V5),     0x1e653883u, "fsub d3, d4, d5");
	check_enc(a64_fmul(A64_FP_D, A64_V6, A64_V7, A64_V8),     0x1e6808e6u, "fmul d6, d7, d8");
	check_enc(a64_fdiv(A64_FP_S, A64_V9, A64_V10, A64_V11),   0x1e2b1949u, "fdiv s9, s10, s11");
	check_enc(a64_fmin(A64_FP_D, A64_V0, A64_V1, A64_V2),     0x1e625820u, "fmin d0, d1, d2");
	check_enc(a64_fmax(A64_FP_S, A64_V3, A64_V4, A64_V5),     0x1e254883u, "fmax s3, s4, s5");
	check_enc(a64_fneg(A64_FP_D, A64_V6, A64_V7),             0x1e6140e6u, "fneg d6, d7");
	check_enc(a64_fabs(A64_FP_S, A64_V8, A64_V9),             0x1e20c128u, "fabs s8, s9");
	check_enc(a64_fsqrt(A64_FP_D, A64_V10, A64_V11),          0x1e61c16au, "fsqrt d10, d11");
	check_enc(a64_fmadd(A64_FP_D, A64_V0, A64_V1, A64_V2, A64_V3), 0x1f420c20u, "fmadd d0, d1, d2, d3");
	check_enc(a64_fmsub(A64_FP_S, A64_V4, A64_V5, A64_V6, A64_V7), 0x1f069ca4u, "fmsub s4, s5, s6, s7");
	check_enc(a64_fcmp(A64_FP_D, A64_V0, A64_V1),             0x1e612000u, "fcmp d0, d1");
	check_enc(a64_fcmp_zero(A64_FP_S, A64_V2),                0x1e202048u, "fcmp s2, #0.0");
	{
		/* the floats an fmov makes, and those it does not (0, 1/16, 33) */
		uint32_t i8 = 0;
		CHECK(a64_fp_imm8(A64_FP_S, 0x3f800000u, &i8) == 1 && i8 == 0x70u);   /* 1.0f */
		CHECK(a64_fp_imm8(A64_FP_S, 0x3f000000u, &i8) == 1 && i8 == 0x60u);   /* 0.5f */
		CHECK(a64_fp_imm8(A64_FP_D, 0xc004000000000000ull, &i8) == 1 && i8 == 0x84u);   /* -2.5 */
		CHECK(a64_fp_imm8(A64_FP_D, 0x403f000000000000ull, &i8) == 1 && i8 == 0x3fu);   /* 31.0 */
		CHECK(a64_fp_imm8(A64_FP_S, 0x00000000u, &i8) == 0);
		CHECK(a64_fp_imm8(A64_FP_S, 0x3d800000u, &i8) == 0);   /* 0.0625f */
		CHECK(a64_fp_imm8(A64_FP_D, 0x4040800000000000ull, &i8) == 0);   /* 33.0 */
		check_enc(a64_fmov_imm(A64_FP_S, A64_V7, 0x60u), 0x1e2c1007u, "fmov s7, #0.50000000");
	}
	check_enc(a64_fcsel(A64_FP_D, A64_V0, A64_V1, A64_V2, A64_GT), 0x1e62cc20u, "fcsel d0, d1, d2, gt");
	check_enc(a64_fcvt_s_to_d(A64_V0, A64_V1),                0x1e22c020u, "fcvt d0, s1");
	check_enc(a64_fcvt_d_to_s(A64_V2, A64_V3),                0x1e624062u, "fcvt s2, d3");
	check_enc(a64_scvtf(1, A64_FP_D, A64_V0, A64_X1),         0x9e620020u, "scvtf d0, x1");
	check_enc(a64_ucvtf(0, A64_FP_S, A64_V2, A64_W3),         0x1e230062u, "ucvtf s2, w3");
	check_enc(a64_fcvtzs(1, A64_FP_D, A64_X4, A64_V5),        0x9e7800a4u, "fcvtzs x4, d5");
	check_enc(a64_fcvtzu(0, A64_FP_S, A64_W6, A64_V7),        0x1e3900e6u, "fcvtzu w6, s7");
}

static void test_neon(void)
{
	check_enc(a64_vadd(A64_ARR_4S, A64_V0, A64_V1, A64_V2),         0x4ea28420u, "add v0.4s, v1.4s, v2.4s");
	check_enc(a64_vsub(A64_ARR_2D, A64_V3, A64_V4, A64_V5),         0x6ee58483u, "sub v3.2d, v4.2d, v5.2d");
	check_enc(a64_vmul(A64_ARR_8H, A64_V6, A64_V7, A64_V8),         0x4e689ce6u, "mul v6.8h, v7.8h, v8.8h");
	check_enc(a64_vmla(A64_ARR_4S, A64_V9, A64_V10, A64_V11),       0x4eab9549u, "mla v9.4s, v10.4s, v11.4s");
	check_enc(a64_vand(1, A64_V0, A64_V1, A64_V2),                  0x4e221c20u, "and v0.16b, v1.16b, v2.16b");
	check_enc(a64_vorr(1, A64_V3, A64_V4, A64_V5),                  0x4ea51c83u, "orr v3.16b, v4.16b, v5.16b");
	check_enc(a64_aese(A64_V4, A64_V5), 0x4e2848a4u, "aese v4.16b, v5.16b");
	check_enc(a64_aesd(A64_V4, A64_V5), 0x4e2858a4u, "aesd v4.16b, v5.16b");
	check_enc(a64_aesmc(A64_V4, A64_V5), 0x4e2868a4u, "aesmc v4.16b, v5.16b");
	check_enc(a64_aesimc(A64_V4, A64_V5), 0x4e2878a4u, "aesimc v4.16b, v5.16b");
	check_enc(a64_veor(0, A64_V6, A64_V7, A64_V8),                  0x2e281ce6u, "eor v6.8b, v7.8b, v8.8b");
	check_enc(a64_vbic(1, A64_V9, A64_V10, A64_V11),                0x4e6b1d49u, "bic v9.16b, v10.16b, v11.16b");
	check_enc(a64_vnot(1, A64_V0, A64_V1),                          0x6e205820u, "mvn v0.16b, v1.16b");
	check_enc(a64_vneg(A64_ARR_4S, A64_V2, A64_V3),                 0x6ea0b862u, "neg v2.4s, v3.4s");
	check_enc(a64_vabs(A64_ARR_16B, A64_V4, A64_V5),                0x4e20b8a4u, "abs v4.16b, v5.16b");
	check_enc(a64_vshl_imm(A64_ARR_4S, A64_V0, A64_V1, 5),          0x4f255420u, "shl v0.4s, v1.4s, #5");
	check_enc(a64_vushr_imm(A64_ARR_8H, A64_V2, A64_V3, 3),         0x6f1d0462u, "ushr v2.8h, v3.8h, #3");
	check_enc(a64_vsshr_imm(A64_ARR_2D, A64_V4, A64_V5, 7),         0x4f7904a4u, "sshr v4.2d, v5.2d, #7");
	check_enc(a64_vsshl(A64_ARR_4S, A64_V6, A64_V7, A64_V8),        0x4ea844e6u, "sshl v6.4s, v7.4s, v8.4s");
	check_enc(a64_vushl(A64_ARR_2D, A64_V9, A64_V10, A64_V11),      0x6eeb4549u, "ushl v9.2d, v10.2d, v11.2d");
	check_enc(a64_vsmin(A64_ARR_4S, A64_V0, A64_V1, A64_V2),        0x4ea26c20u, "smin v0.4s, v1.4s, v2.4s");
	check_enc(a64_vsmax(A64_ARR_8H, A64_V3, A64_V4, A64_V5),        0x4e656483u, "smax v3.8h, v4.8h, v5.8h");
	check_enc(a64_vumin(A64_ARR_16B, A64_V6, A64_V7, A64_V8),       0x6e286ce6u, "umin v6.16b, v7.16b, v8.16b");
	check_enc(a64_vumax(A64_ARR_4S, A64_V9, A64_V10, A64_V11),      0x6eab6549u, "umax v9.4s, v10.4s, v11.4s");

	check_enc(a64_vfadd(A64_ARR_4S, A64_V0, A64_V1, A64_V2),        0x4e22d420u, "fadd v0.4s, v1.4s, v2.4s");
	check_enc(a64_vfsub(A64_ARR_2D, A64_V3, A64_V4, A64_V5),        0x4ee5d483u, "fsub v3.2d, v4.2d, v5.2d");
	check_enc(a64_vfmul(A64_ARR_4S, A64_V6, A64_V7, A64_V8),        0x6e28dce6u, "fmul v6.4s, v7.4s, v8.4s");
	check_enc(a64_vfdiv(A64_ARR_2D, A64_V9, A64_V10, A64_V11),      0x6e6bfd49u, "fdiv v9.2d, v10.2d, v11.2d");
	check_enc(a64_vfmla(A64_ARR_4S, A64_V0, A64_V1, A64_V2),        0x4e22cc20u, "fmla v0.4s, v1.4s, v2.4s");
	check_enc(a64_vfneg(A64_ARR_2D, A64_V3, A64_V4),                0x6ee0f883u, "fneg v3.2d, v4.2d");
	check_enc(a64_vfabs(A64_ARR_4S, A64_V5, A64_V6),                0x4ea0f8c5u, "fabs v5.4s, v6.4s");
	check_enc(a64_vfsqrt(A64_ARR_4S, A64_V7, A64_V8),               0x6ea1f907u, "fsqrt v7.4s, v8.4s");
	check_enc(a64_vfmin(A64_ARR_2D, A64_V0, A64_V1, A64_V2),        0x4ee2f420u, "fmin v0.2d, v1.2d, v2.2d");
	check_enc(a64_vfmax(A64_ARR_4S, A64_V3, A64_V4, A64_V5),        0x4e25f483u, "fmax v3.4s, v4.4s, v5.4s");

	check_enc(a64_vcmeq(A64_ARR_4S, A64_V0, A64_V1, A64_V2),        0x6ea28c20u, "cmeq v0.4s, v1.4s, v2.4s");
	check_enc(a64_vcmgt(A64_ARR_4S, A64_V3, A64_V4, A64_V5),        0x4ea53483u, "cmgt v3.4s, v4.4s, v5.4s");
	check_enc(a64_vcmge(A64_ARR_2D, A64_V6, A64_V7, A64_V8),        0x4ee83ce6u, "cmge v6.2d, v7.2d, v8.2d");
	check_enc(a64_vcmhi(A64_ARR_8H, A64_V9, A64_V10, A64_V11),      0x6e6b3549u, "cmhi v9.8h, v10.8h, v11.8h");
	check_enc(a64_vcmhs(A64_ARR_16B, A64_V0, A64_V1, A64_V2),       0x6e223c20u, "cmhs v0.16b, v1.16b, v2.16b");
	check_enc(a64_vfcmeq(A64_ARR_4S, A64_V0, A64_V1, A64_V2),       0x4e22e420u, "fcmeq v0.4s, v1.4s, v2.4s");
	check_enc(a64_vfcmgt(A64_ARR_2D, A64_V3, A64_V4, A64_V5),       0x6ee5e483u, "fcmgt v3.2d, v4.2d, v5.2d");
	check_enc(a64_vfcmge(A64_ARR_4S, A64_V6, A64_V7, A64_V8),       0x6e28e4e6u, "fcmge v6.4s, v7.4s, v8.4s");

	check_enc(a64_vbsl(1, A64_V0, A64_V1, A64_V2),                  0x6e621c20u, "bsl v0.16b, v1.16b, v2.16b");
	check_enc(a64_vdup_gpr(A64_ARR_4S, A64_V0, A64_W1),             0x4e040c20u, "dup v0.4s, w1");
	check_enc(a64_vdup_gpr(A64_ARR_2D, A64_V2, A64_X3),             0x4e080c62u, "dup v2.2d, x3");
	check_enc(a64_vdup_lane(A64_ARR_4S, A64_V4, A64_V5, 2),         0x4e1404a4u, "dup v4.4s, v5.s[2]");
	check_enc(a64_vins_gpr(A64_ES_S, A64_V0, 3, A64_W1),            0x4e1c1c20u, "mov v0.s[3], w1");
	check_enc(a64_vins_gpr(A64_ES_D, A64_V2, 1, A64_X3),            0x4e181c62u, "mov v2.d[1], x3");
	check_enc(a64_vins_lane(A64_ES_S, A64_V4, 2, A64_V5, 1),        0x6e1424a4u, "mov v4.s[2], v5.s[1]");
	check_enc(a64_vumov(A64_ES_S, A64_W0, A64_V1, 2),               0x0e143c20u, "mov w0, v1.s[2]");
	check_enc(a64_vumov(A64_ES_D, A64_X2, A64_V3, 1),               0x4e183c62u, "mov x2, v3.d[1]");
	check_enc(a64_vsmov(1, A64_ES_H, A64_X4, A64_V5, 3),            0x4e0e2ca4u, "smov x4, v5.h[3]");
	check_enc(a64_vtbl(1, A64_V0, A64_V1, 2, A64_V3),               0x4e032020u, "tbl v0.16b, { v1.16b, v2.16b }, v3.16b");
	check_enc(a64_vext(1, A64_V4, A64_V5, A64_V6, 7),               0x6e0638a4u, "ext v4.16b, v5.16b, v6.16b, #7");
	check_enc(a64_vzip1(A64_ARR_4S, A64_V0, A64_V1, A64_V2),        0x4e823820u, "zip1 v0.4s, v1.4s, v2.4s");
	check_enc(a64_vzip2(A64_ARR_8H, A64_V3, A64_V4, A64_V5),        0x4e457883u, "zip2 v3.8h, v4.8h, v5.8h");
	check_enc(a64_vuzp1(A64_ARR_16B, A64_V6, A64_V7, A64_V8),       0x4e0818e6u, "uzp1 v6.16b, v7.16b, v8.16b");
	check_enc(a64_vuzp2(A64_ARR_2D, A64_V9, A64_V10, A64_V11),      0x4ecb5949u, "uzp2 v9.2d, v10.2d, v11.2d");
	check_enc(a64_vmovi(A64_ARR_16B, A64_V0, 0x5a, 0),              0x4f02e740u, "movi v0.16b, #90");
	check_enc(a64_vmovi(A64_ARR_4S, A64_V1, 0x12, 16),              0x4f004641u, "movi v1.4s, #18, lsl #16");
	check_enc(a64_vmovi(A64_ARR_2D, A64_V2, 0xaa, 0),               0x6f05e542u, "movi v2.2d, #0xff00ff00ff00ff00");

	check_enc(a64_vaddv(A64_ARR_4S, A64_V0, A64_V1),                0x4eb1b820u, "addv s0, v1.4s");
	check_enc(a64_vsmaxv(A64_ARR_8H, A64_V2, A64_V3),               0x4e70a862u, "smaxv h2, v3.8h");
	check_enc(a64_vsminv(A64_ARR_16B, A64_V4, A64_V5),              0x4e31a8a4u, "sminv b4, v5.16b");
	check_enc(a64_vumaxv(A64_ARR_4S, A64_V6, A64_V7),               0x6eb0a8e6u, "umaxv s6, v7.4s");
	check_enc(a64_vuminv(A64_ARR_8H, A64_V8, A64_V9),               0x6e71a928u, "uminv h8, v9.8h");
	check_enc(a64_vaddp(A64_ARR_4S, A64_V0, A64_V1, A64_V2),        0x4ea2bc20u, "addp v0.4s, v1.4s, v2.4s");
	check_enc(a64_vfaddp(A64_ARR_4S, A64_V3, A64_V4, A64_V5),       0x6e25d483u, "faddp v3.4s, v4.4s, v5.4s");
	check_enc(a64_vfmaxp(A64_ARR_2D, A64_V6, A64_V7, A64_V8),       0x6e68f4e6u, "fmaxp v6.2d, v7.2d, v8.2d");
	check_enc(a64_vfminp(A64_ARR_4S, A64_V9, A64_V10, A64_V11),     0x6eabf549u, "fminp v9.4s, v10.4s, v11.4s");

	check_enc(a64_ld1(A64_ARR_16B, A64_V0, 1, A64_X1),                 0x4c407020u, "ld1 { v0.16b }, [x1]");
	check_enc(a64_st1(A64_ARR_4S, A64_V2, 2, A64_X3),                  0x4c00a862u, "st1 { v2.4s, v3.4s }, [x3]");
	check_enc(a64_ld1_post_imm(A64_ARR_2D, A64_V4, 3, A64_X5),         0x4cdf6ca4u, "ld1 { v4.2d, v5.2d, v6.2d }, [x5], #48");
	check_enc(a64_st1_post_imm(A64_ARR_8H, A64_V7, 4, A64_X8),         0x4c9f2507u, "st1 { v7.8h, v8.8h, v9.8h, v10.8h }, [x8], #64");
	check_enc(a64_ld1_post_reg(A64_ARR_16B, A64_V0, 1, A64_X1, A64_X2),0x4cc27020u, "ld1 { v0.16b }, [x1], x2");
	check_enc(a64_st1_post_reg(A64_ARR_4S, A64_V3, 2, A64_X4, A64_X5), 0x4c85a883u, "st1 { v3.4s, v4.4s }, [x4], x5");
}

static void test_disasm_unknown(void)
{
	char buf[64];
	int n = a64_disasm(0x00000000u, 0, buf, sizeof buf);
	CHECK(n > 0);
	CHECK(strcmp(buf, "udf #0") == 0); /* the padding between functions */
	n = a64_disasm(0x00800000u, 0, buf, sizeof buf);
	CHECK(n > 0);
	CHECK(strcmp(buf, ".inst 0x00800000") == 0);
}

int main(void)
{
	test_bitmask_immediates();
	test_dp_imm();
	test_dp_reg();
	test_branches_sys();
	test_loads_stores();
	test_scalar_fp();
	test_neon();
	test_disasm_unknown();
	return CHECK_DONE();
}
