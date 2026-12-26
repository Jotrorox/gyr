#ifndef GYR_A64_ENC_H
#define GYR_A64_ENC_H

/* AArch64 (ARMv8-A) fixed-width 32-bit instruction encoder and disassembler.
 *
 * All branch and memory offsets passed to encoders are byte offsets (matching
 * assembly syntax) and are asserted for alignment and range.
 *
 * Conventions:
 *   sf   : 0 = 32-bit (wN), 1 = 64-bit (xN)
 *   sz   : enum a64_fp_size (A64_FP_S = 0, A64_FP_D = 1, A64_FP_Q = 2)
 *   arr  : enum a64_arr (NEON arrangement: .8b/.16b/.4h/.8h/.2s/.4s/.1d/.2d)
 *   es   : enum a64_esize (element size: B=0, H=1, S=2, D=3)
 *   q    : 0 = 64-bit vector (.8b), 1 = 128-bit vector (.16b)
 */

#include <stddef.h>
#include <stdint.h>

/* ---- Registers ---------------------------------------------------------------- */

enum a64_reg {
	A64_X0 = 0,   A64_X1 = 1,   A64_X2 = 2,   A64_X3 = 3,
	A64_X4 = 4,   A64_X5 = 5,   A64_X6 = 6,   A64_X7 = 7,
	A64_X8 = 8,   A64_X9 = 9,   A64_X10 = 10, A64_X11 = 11,
	A64_X12 = 12, A64_X13 = 13, A64_X14 = 14, A64_X15 = 15,
	A64_X16 = 16, A64_X17 = 17, A64_X18 = 18, A64_X19 = 19,
	A64_X20 = 20, A64_X21 = 21, A64_X22 = 22, A64_X23 = 23,
	A64_X24 = 24, A64_X25 = 25, A64_X26 = 26, A64_X27 = 27,
	A64_X28 = 28, A64_X29 = 29, A64_X30 = 30,
	A64_FP = 29,  A64_LR = 30,  A64_SP = 31,  A64_XZR = 31,

	A64_W0 = 0,   A64_W1 = 1,   A64_W2 = 2,   A64_W3 = 3,
	A64_W4 = 4,   A64_W5 = 5,   A64_W6 = 6,   A64_W7 = 7,
	A64_W8 = 8,   A64_W9 = 9,   A64_W10 = 10, A64_W11 = 11,
	A64_W12 = 12, A64_W13 = 13, A64_W14 = 14, A64_W15 = 15,
	A64_W16 = 16, A64_W17 = 17, A64_W18 = 18, A64_W19 = 19,
	A64_W20 = 20, A64_W21 = 21, A64_W22 = 22, A64_W23 = 23,
	A64_W24 = 24, A64_W25 = 25, A64_W26 = 26, A64_W27 = 27,
	A64_W28 = 28, A64_W29 = 29, A64_W30 = 30,
	A64_WSP = 31, A64_WZR = 31
};

enum a64_vreg {
	A64_V0 = 0,   A64_V1 = 1,   A64_V2 = 2,   A64_V3 = 3,
	A64_V4 = 4,   A64_V5 = 5,   A64_V6 = 6,   A64_V7 = 7,
	A64_V8 = 8,   A64_V9 = 9,   A64_V10 = 10, A64_V11 = 11,
	A64_V12 = 12, A64_V13 = 13, A64_V14 = 14, A64_V15 = 15,
	A64_V16 = 16, A64_V17 = 17, A64_V18 = 18, A64_V19 = 19,
	A64_V20 = 20, A64_V21 = 21, A64_V22 = 22, A64_V23 = 23,
	A64_V24 = 24, A64_V25 = 25, A64_V26 = 26, A64_V27 = 27,
	A64_V28 = 28, A64_V29 = 29, A64_V30 = 30, A64_V31 = 31
};

/* Condition codes (0..15). Invert any condition with (cond ^ 1). */
enum a64_cond {
	A64_EQ = 0,
	A64_NE = 1,
	A64_CS = 2, A64_HS = 2,
	A64_CC = 3, A64_LO = 3,
	A64_MI = 4,
	A64_PL = 5,
	A64_VS = 6,
	A64_VC = 7,
	A64_HI = 8,
	A64_LS = 9,
	A64_GE = 10,
	A64_LT = 11,
	A64_GT = 12,
	A64_LE = 13,
	A64_AL = 14,
	A64_NV = 15
};

/* Shift types for shifted-register data processing. */
enum a64_shift {
	A64_LSL = 0,
	A64_LSR = 1,
	A64_ASR = 2,
	A64_ROR = 3
};

/* Extend types for extended-register arithmetic and register-offset loads/stores.
 * For register-offset loads/stores: A64_UXTW (2), A64_UXTX/LSL (3),
 * A64_SXTW (6), A64_SXTX (7). */
enum a64_extend {
	A64_UXTB = 0,
	A64_UXTH = 1,
	A64_UXTW = 2,
	A64_UXTX = 3,
	A64_SXTB = 4,
	A64_SXTH = 5,
	A64_SXTW = 6,
	A64_SXTX = 7
};

/* Scalar FP and FP/SIMD load/store widths. */
enum a64_fp_size {
	A64_FP_S = 0, /* 32-bit single (sN) */
	A64_FP_D = 1, /* 64-bit double (dN) */
	A64_FP_Q = 2  /* 128-bit quad  (qN), load/store only */
};

/* NEON vector arrangements: bit 0 is Q (0=64-bit, 1=128-bit), bits 2:1 are size. */
enum a64_arr {
	A64_ARR_8B  = 0,
	A64_ARR_16B = 1,
	A64_ARR_4H  = 2,
	A64_ARR_8H  = 3,
	A64_ARR_2S  = 4,
	A64_ARR_4S  = 5,
	A64_ARR_1D  = 6,
	A64_ARR_2D  = 7
};

/* Element sizes for lane copy/insert/extract instructions. */
enum a64_esize {
	A64_ES_B = 0,
	A64_ES_H = 1,
	A64_ES_S = 2,
	A64_ES_D = 3
};

/* Memory barrier domain/access options (4-bit CRm field). */
enum a64_barrier {
	A64_BAR_OSHLD = 1,
	A64_BAR_OSHST = 2,
	A64_BAR_OSH   = 3,
	A64_BAR_NSHLD = 5,
	A64_BAR_NSHST = 6,
	A64_BAR_NSH   = 7,
	A64_BAR_ISHLD = 9,
	A64_BAR_ISHST = 10,
	A64_BAR_ISH   = 11,
	A64_BAR_LD    = 13,
	A64_BAR_ST    = 14,
	A64_BAR_SY    = 15
};

/* System register encoding: (op0<<14)|(op1<<11)|(CRn<<7)|(CRm<<3)|op2. */
#define A64_SYSREG(op0, op1, crn, crm, op2) \
	((((uint32_t)(op0) & 3u) << 14) | (((uint32_t)(op1) & 7u) << 11) | \
	 (((uint32_t)(crn) & 15u) << 7) | (((uint32_t)(crm) & 15u) << 3) | \
	 ((uint32_t)(op2) & 7u))

#define A64_SYS_NZCV        A64_SYSREG(3, 3, 4, 2, 0)
#define A64_SYS_TPIDR_EL0   A64_SYSREG(3, 3, 13, 0, 2)
#define A64_SYS_TPIDRRO_EL0 A64_SYSREG(3, 3, 13, 0, 3)
#define A64_SYS_CNTFRQ_EL0  A64_SYSREG(3, 3, 14, 0, 0)
#define A64_SYS_CNTVCT_EL0  A64_SYSREG(3, 3, 14, 0, 2)

/* ---- Bitmask immediate encoder/decoder ---------------------------------------- */

/* Encodes val as a 13-bit AArch64 logical bitmask immediate:
 *   *out = (N << 12) | (immr << 6) | imms.
 * Returns 1 if representable for width sf (0 = 32-bit, 1 = 64-bit), else 0. */
int a64_encode_bitmask(uint64_t val, int sf, uint32_t *out);

/* Decodes a 13-bit (N << 12) | (immr << 6) | imms logical immediate for width sf.
 * Returns 1 if valid, else 0. */
int a64_decode_bitmask(int sf, uint32_t imm13, uint64_t *out);

/* ---- 2. Data processing (immediate) ------------------------------------------- */

uint32_t a64_add_imm(int sf, int rd, int rn, uint32_t imm12, int shift12);
uint32_t a64_adds_imm(int sf, int rd, int rn, uint32_t imm12, int shift12);
uint32_t a64_sub_imm(int sf, int rd, int rn, uint32_t imm12, int shift12);
uint32_t a64_subs_imm(int sf, int rd, int rn, uint32_t imm12, int shift12);
uint32_t a64_cmp_imm(int sf, int rn, uint32_t imm12, int shift12);
uint32_t a64_cmn_imm(int sf, int rn, uint32_t imm12, int shift12);
uint32_t a64_mov_sp(int sf, int rd, int rn);

uint32_t a64_and_imm(int sf, int rd, int rn, uint32_t imm13);
uint32_t a64_orr_imm(int sf, int rd, int rn, uint32_t imm13);
uint32_t a64_eor_imm(int sf, int rd, int rn, uint32_t imm13);
uint32_t a64_ands_imm(int sf, int rd, int rn, uint32_t imm13);
uint32_t a64_tst_imm(int sf, int rn, uint32_t imm13);

uint32_t a64_movz(int sf, int rd, uint16_t imm16, unsigned hw);
uint32_t a64_movn(int sf, int rd, uint16_t imm16, unsigned hw);
uint32_t a64_movk(int sf, int rd, uint16_t imm16, unsigned hw);

/* adr: signed 21-bit byte offset [-1048576, 1048575].
 * adrp: signed 4096-byte aligned offset (encodes imm21 = off >> 12). */
uint32_t a64_adr(int rd, int32_t off);
uint32_t a64_adrp(int rd, int64_t off);

uint32_t a64_sbfm(int sf, int rd, int rn, unsigned immr, unsigned imms);
uint32_t a64_bfm(int sf, int rd, int rn, unsigned immr, unsigned imms);
uint32_t a64_ubfm(int sf, int rd, int rn, unsigned immr, unsigned imms);

uint32_t a64_lsl_imm(int sf, int rd, int rn, unsigned shift);
uint32_t a64_lsr_imm(int sf, int rd, int rn, unsigned shift);
uint32_t a64_asr_imm(int sf, int rd, int rn, unsigned shift);
uint32_t a64_ubfx(int sf, int rd, int rn, unsigned lsb, unsigned width);
uint32_t a64_sbfx(int sf, int rd, int rn, unsigned lsb, unsigned width);
uint32_t a64_bfi(int sf, int rd, int rn, unsigned lsb, unsigned width);
uint32_t a64_bfxil(int sf, int rd, int rn, unsigned lsb, unsigned width);
uint32_t a64_sxtb(int sf, int rd, int rn);
uint32_t a64_sxth(int sf, int rd, int rn);
uint32_t a64_sxtw(int rd, int rn);
uint32_t a64_uxtb(int rd, int rn);
uint32_t a64_uxth(int rd, int rn);

uint32_t a64_extr(int sf, int rd, int rn, int rm, unsigned lsb);
uint32_t a64_ror_imm(int sf, int rd, int rn, unsigned shift);

/* ---- 3. Data processing (register) -------------------------------------------- */

uint32_t a64_add_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_adds_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_sub_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_subs_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_cmp_reg(int sf, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_cmn_reg(int sf, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_neg_reg(int sf, int rd, int rm, int shift, unsigned imm6);
uint32_t a64_negs_reg(int sf, int rd, int rm, int shift, unsigned imm6);

uint32_t a64_add_ext(int sf, int rd, int rn, int rm, int ext, unsigned imm3);
uint32_t a64_adds_ext(int sf, int rd, int rn, int rm, int ext, unsigned imm3);
uint32_t a64_sub_ext(int sf, int rd, int rn, int rm, int ext, unsigned imm3);
uint32_t a64_subs_ext(int sf, int rd, int rn, int rm, int ext, unsigned imm3);

uint32_t a64_and_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_bic_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_orr_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_orn_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_eor_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_eon_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_ands_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_bics_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6);
uint32_t a64_mov_reg(int sf, int rd, int rm);
uint32_t a64_mvn_reg(int sf, int rd, int rm);
uint32_t a64_tst_reg(int sf, int rn, int rm, int shift, unsigned imm6);

uint32_t a64_lslv(int sf, int rd, int rn, int rm);
uint32_t a64_lsrv(int sf, int rd, int rn, int rm);
uint32_t a64_asrv(int sf, int rd, int rn, int rm);
uint32_t a64_rorv(int sf, int rd, int rn, int rm);
uint32_t a64_crc32cx(int rd, int rn, int rm);
uint32_t a64_udiv(int sf, int rd, int rn, int rm);
uint32_t a64_sdiv(int sf, int rd, int rn, int rm);

uint32_t a64_madd(int sf, int rd, int rn, int rm, int ra);
uint32_t a64_msub(int sf, int rd, int rn, int rm, int ra);
uint32_t a64_mul(int sf, int rd, int rn, int rm);
uint32_t a64_smaddl(int rd, int rn, int rm, int ra);
uint32_t a64_umaddl(int rd, int rn, int rm, int ra);
uint32_t a64_smull(int rd, int rn, int rm);
uint32_t a64_umull(int rd, int rn, int rm);
uint32_t a64_smulh(int rd, int rn, int rm);
uint32_t a64_umulh(int rd, int rn, int rm);

uint32_t a64_csel(int sf, int rd, int rn, int rm, int cond);
uint32_t a64_csinc(int sf, int rd, int rn, int rm, int cond);
uint32_t a64_csinv(int sf, int rd, int rn, int rm, int cond);
uint32_t a64_csneg(int sf, int rd, int rn, int rm, int cond);
uint32_t a64_cset(int sf, int rd, int cond);
uint32_t a64_csetm(int sf, int rd, int cond);
uint32_t a64_cinc(int sf, int rd, int rn, int cond);

uint32_t a64_rbit(int sf, int rd, int rn);
uint32_t a64_rev(int sf, int rd, int rn);
uint32_t a64_rev16(int sf, int rd, int rn);
uint32_t a64_rev32(int rd, int rn);
uint32_t a64_clz(int sf, int rd, int rn);

/* ---- 4. Branches, exceptions, system ------------------------------------------ */

uint32_t a64_b(int32_t off);
uint32_t a64_bl(int32_t off);
uint32_t a64_b_cond(int cond, int32_t off);
uint32_t a64_cbz(int sf, int rt, int32_t off);
uint32_t a64_cbnz(int sf, int rt, int32_t off);
uint32_t a64_tbz(int rt, unsigned bit, int32_t off);
uint32_t a64_tbnz(int rt, unsigned bit, int32_t off);

uint32_t a64_br(int rn);
uint32_t a64_blr(int rn);
uint32_t a64_ret(int rn);

uint32_t a64_svc(uint16_t imm16);
uint32_t a64_brk(uint16_t imm16);
uint32_t a64_nop(void);
uint32_t a64_yield(void);
uint32_t a64_dmb(int opt);
uint32_t a64_dsb(int opt);
uint32_t a64_isb(int opt);
uint32_t a64_clrex(int crm);
uint32_t a64_mrs(int rt, uint32_t sysreg);
uint32_t a64_msr(uint32_t sysreg, int rt);

/* ---- 5. Loads & stores -------------------------------------------------------- */

/* Unsigned scaled offset: [rn, #off]. */
uint32_t a64_ldr_uimm(int sf, int rt, int rn, uint32_t off);
uint32_t a64_str_uimm(int sf, int rt, int rn, uint32_t off);
uint32_t a64_ldrb_uimm(int rt, int rn, uint32_t off);
uint32_t a64_strb_uimm(int rt, int rn, uint32_t off);
uint32_t a64_ldrh_uimm(int rt, int rn, uint32_t off);
uint32_t a64_strh_uimm(int rt, int rn, uint32_t off);
uint32_t a64_ldrsb_uimm(int sf, int rt, int rn, uint32_t off);
uint32_t a64_ldrsh_uimm(int sf, int rt, int rn, uint32_t off);
uint32_t a64_ldrsw_uimm(int rt, int rn, uint32_t off);

/* Unscaled signed 9-bit offset: [rn, #simm9] (-256..255). */
uint32_t a64_ldur(int sf, int rt, int rn, int32_t off);
uint32_t a64_stur(int sf, int rt, int rn, int32_t off);
uint32_t a64_ldurb(int rt, int rn, int32_t off);
uint32_t a64_sturb(int rt, int rn, int32_t off);
uint32_t a64_ldurh(int rt, int rn, int32_t off);
uint32_t a64_sturh(int rt, int rn, int32_t off);
uint32_t a64_ldursb(int sf, int rt, int rn, int32_t off);
uint32_t a64_ldursh(int sf, int rt, int rn, int32_t off);
uint32_t a64_ldursw(int rt, int rn, int32_t off);

/* Pre-index [rn, #simm9]! and post-index [rn], #simm9 (-256..255). */
uint32_t a64_ldr_pre(int sf, int rt, int rn, int32_t off);
uint32_t a64_str_pre(int sf, int rt, int rn, int32_t off);
uint32_t a64_ldr_post(int sf, int rt, int rn, int32_t off);
uint32_t a64_str_post(int sf, int rt, int rn, int32_t off);

/* Register offset: [rn, rm{, ext {#scale}}].
 * ext is one of A64_UXTW, A64_UXTX (LSL), A64_SXTW, A64_SXTX; scale is 0 or 1. */
uint32_t a64_ldr_reg(int sf, int rt, int rn, int rm, int ext, int scale);
uint32_t a64_str_reg(int sf, int rt, int rn, int rm, int ext, int scale);
uint32_t a64_ldrb_reg(int rt, int rn, int rm, int ext, int scale);
uint32_t a64_strb_reg(int rt, int rn, int rm, int ext, int scale);
uint32_t a64_ldrh_reg(int rt, int rn, int rm, int ext, int scale);
uint32_t a64_strh_reg(int rt, int rn, int rm, int ext, int scale);
uint32_t a64_ldrsb_reg(int sf, int rt, int rn, int rm, int ext, int scale);
uint32_t a64_ldrsh_reg(int sf, int rt, int rn, int rm, int ext, int scale);
uint32_t a64_ldrsw_reg(int rt, int rn, int rm, int ext, int scale);

/* Pair load/store (GPR 32/64 and FP/SIMD S/D/Q): signed offset, pre, post. */
uint32_t a64_ldp(int sf, int rt, int rt2, int rn, int32_t off);
uint32_t a64_stp(int sf, int rt, int rt2, int rn, int32_t off);
uint32_t a64_ldp_pre(int sf, int rt, int rt2, int rn, int32_t off);
uint32_t a64_stp_pre(int sf, int rt, int rt2, int rn, int32_t off);
uint32_t a64_ldp_post(int sf, int rt, int rt2, int rn, int32_t off);
uint32_t a64_stp_post(int sf, int rt, int rt2, int rn, int32_t off);

uint32_t a64_ldp_fp(int sz, int rt, int rt2, int rn, int32_t off);
uint32_t a64_stp_fp(int sz, int rt, int rt2, int rn, int32_t off);
uint32_t a64_ldp_fp_pre(int sz, int rt, int rt2, int rn, int32_t off);
uint32_t a64_stp_fp_pre(int sz, int rt, int rt2, int rn, int32_t off);
uint32_t a64_ldp_fp_post(int sz, int rt, int rt2, int rn, int32_t off);
uint32_t a64_stp_fp_post(int sz, int rt, int rt2, int rn, int32_t off);

/* Exclusive and acquire/release loads/stores. */
uint32_t a64_ldaxr(int sf, int rt, int rn);
uint32_t a64_stlxr(int sf, int rs, int rt, int rn);
uint32_t a64_ldaxrb(int rt, int rn);
uint32_t a64_stlxrb(int rs, int rt, int rn);
uint32_t a64_ldaxrh(int rt, int rn);
uint32_t a64_stlxrh(int rs, int rt, int rn);
uint32_t a64_ldar(int sf, int rt, int rn);
uint32_t a64_stlr(int sf, int rt, int rn);
uint32_t a64_ldarb(int rt, int rn);
uint32_t a64_stlrb(int rt, int rn);
uint32_t a64_ldarh(int rt, int rn);
uint32_t a64_stlrh(int rt, int rn);

/* FP/SIMD loads & stores (sz: A64_FP_S, A64_FP_D, A64_FP_Q). */
uint32_t a64_ldr_fp_uimm(int sz, int rt, int rn, uint32_t off);
uint32_t a64_str_fp_uimm(int sz, int rt, int rn, uint32_t off);
uint32_t a64_ldur_fp(int sz, int rt, int rn, int32_t off);
uint32_t a64_stur_fp(int sz, int rt, int rn, int32_t off);
uint32_t a64_ldr_fp_reg(int sz, int rt, int rn, int rm, int ext, int scale);
uint32_t a64_str_fp_reg(int sz, int rt, int rn, int rm, int ext, int scale);
uint32_t a64_ldr_fp_pre(int sz, int rt, int rn, int32_t off);
uint32_t a64_str_fp_pre(int sz, int rt, int rn, int32_t off);
uint32_t a64_ldr_fp_post(int sz, int rt, int rn, int32_t off);
uint32_t a64_str_fp_post(int sz, int rt, int rn, int32_t off);

/* ---- 6. Scalar floating-point (sz: A64_FP_S or A64_FP_D) ---------------------- */

uint32_t a64_fmov_reg(int sz, int rd, int rn);
/* FMOV (scalar, immediate): imm8 as VFPExpandImm reads it; a64_fp_imm8
 * gives 1 and the imm8 of a float's bits (an f32's in the low 32) when
 * it is ±n/16 × 2^r, n 16..31, r −3..4, else 0. */
uint32_t a64_fmov_imm(int sz, int rd, uint32_t imm8);
int a64_fp_imm8(int sz, uint64_t bits, uint32_t *imm8);
uint32_t a64_fmov_gpr_to_fp(int sz, int rd, int rn);
uint32_t a64_fmov_fp_to_gpr(int sz, int rd, int rn);

uint32_t a64_fadd(int sz, int rd, int rn, int rm);
uint32_t a64_fsub(int sz, int rd, int rn, int rm);
uint32_t a64_fmul(int sz, int rd, int rn, int rm);
uint32_t a64_fdiv(int sz, int rd, int rn, int rm);
uint32_t a64_fmin(int sz, int rd, int rn, int rm);
uint32_t a64_fmax(int sz, int rd, int rn, int rm);
uint32_t a64_fneg(int sz, int rd, int rn);
uint32_t a64_fabs(int sz, int rd, int rn);
uint32_t a64_fsqrt(int sz, int rd, int rn);
uint32_t a64_fmadd(int sz, int rd, int rn, int rm, int ra);
uint32_t a64_fmsub(int sz, int rd, int rn, int rm, int ra);

uint32_t a64_fcmp(int sz, int rn, int rm);
uint32_t a64_fcmp_zero(int sz, int rn);
uint32_t a64_fcsel(int sz, int rd, int rn, int rm, int cond);
uint32_t a64_fcvt_s_to_d(int rd, int rn);
uint32_t a64_fcvt_d_to_s(int rd, int rn);

uint32_t a64_scvtf(int sf, int sz, int rd, int rn);
uint32_t a64_ucvtf(int sf, int sz, int rd, int rn);
uint32_t a64_fcvtzs(int sf, int sz, int rd, int rn);
uint32_t a64_fcvtzu(int sf, int sz, int rd, int rn);

/* ---- 7. NEON SIMD ------------------------------------------------------------- */

/* Integer vector. */
uint32_t a64_vadd(int arr, int rd, int rn, int rm);
uint32_t a64_vsub(int arr, int rd, int rn, int rm);
uint32_t a64_vmul(int arr, int rd, int rn, int rm);
uint32_t a64_vmla(int arr, int rd, int rn, int rm);
uint32_t a64_vand(int q, int rd, int rn, int rm);
uint32_t a64_vorr(int q, int rd, int rn, int rm);
uint32_t a64_aese(int rd, int rn);
uint32_t a64_aesd(int rd, int rn);
uint32_t a64_aesmc(int rd, int rn);
uint32_t a64_aesimc(int rd, int rn);
uint32_t a64_veor(int q, int rd, int rn, int rm);
uint32_t a64_vbic(int q, int rd, int rn, int rm);
uint32_t a64_vnot(int q, int rd, int rn);
uint32_t a64_vneg(int arr, int rd, int rn);
uint32_t a64_vabs(int arr, int rd, int rn);
uint32_t a64_vshl_imm(int arr, int rd, int rn, unsigned shift);
uint32_t a64_vushr_imm(int arr, int rd, int rn, unsigned shift);
uint32_t a64_vsshr_imm(int arr, int rd, int rn, unsigned shift);
uint32_t a64_vsshl(int arr, int rd, int rn, int rm);
uint32_t a64_vushl(int arr, int rd, int rn, int rm);
uint32_t a64_vsmin(int arr, int rd, int rn, int rm);
uint32_t a64_vsmax(int arr, int rd, int rn, int rm);
uint32_t a64_vumin(int arr, int rd, int rn, int rm);
uint32_t a64_vumax(int arr, int rd, int rn, int rm);

/* Float vector (.2s, .4s, .2d). */
uint32_t a64_vfadd(int arr, int rd, int rn, int rm);
uint32_t a64_vfsub(int arr, int rd, int rn, int rm);
uint32_t a64_vfmul(int arr, int rd, int rn, int rm);
uint32_t a64_vfdiv(int arr, int rd, int rn, int rm);
uint32_t a64_vfmla(int arr, int rd, int rn, int rm);
uint32_t a64_vfneg(int arr, int rd, int rn);
uint32_t a64_vfabs(int arr, int rd, int rn);
uint32_t a64_vfsqrt(int arr, int rd, int rn);
uint32_t a64_vfmin(int arr, int rd, int rn, int rm);
uint32_t a64_vfmax(int arr, int rd, int rn, int rm);

/* Comparisons. */
uint32_t a64_vcmeq(int arr, int rd, int rn, int rm);
uint32_t a64_vcmgt(int arr, int rd, int rn, int rm);
uint32_t a64_vcmge(int arr, int rd, int rn, int rm);
uint32_t a64_vcmhi(int arr, int rd, int rn, int rm);
uint32_t a64_vcmhs(int arr, int rd, int rn, int rm);
uint32_t a64_vfcmeq(int arr, int rd, int rn, int rm);
uint32_t a64_vfcmgt(int arr, int rd, int rn, int rm);
uint32_t a64_vfcmge(int arr, int rd, int rn, int rm);

/* Select & permute. */
uint32_t a64_vbsl(int q, int rd, int rn, int rm);
uint32_t a64_vdup_gpr(int arr, int rd, int rn);
uint32_t a64_vdup_lane(int arr, int rd, int rn, unsigned lane);
uint32_t a64_vins_gpr(int es, int rd, unsigned lane, int rn);
uint32_t a64_vins_lane(int es, int rd, unsigned dst_lane, int rn, unsigned src_lane);
uint32_t a64_vumov(int es, int rd, int rn, unsigned lane);
uint32_t a64_vsmov(int sf, int es, int rd, int rn, unsigned lane);
uint32_t a64_vtbl(int q, int rd, int rn, unsigned len, int rm);
uint32_t a64_vext(int q, int rd, int rn, int rm, unsigned idx);
uint32_t a64_vzip1(int arr, int rd, int rn, int rm);
uint32_t a64_vzip2(int arr, int rd, int rn, int rm);
uint32_t a64_vuzp1(int arr, int rd, int rn, int rm);
uint32_t a64_vuzp2(int arr, int rd, int rn, int rm);
uint32_t a64_vrev64(int arr, int rd, int rn);
uint32_t a64_vrev32(int arr, int rd, int rn);
uint32_t a64_vrev16(int arr, int rd, int rn);
uint32_t a64_vmovi(int arr, int rd, uint8_t imm8, unsigned lsl_bits);

/* Reductions. */
uint32_t a64_vaddv(int arr, int rd, int rn);
uint32_t a64_vsmaxv(int arr, int rd, int rn);
uint32_t a64_vsminv(int arr, int rd, int rn);
uint32_t a64_vumaxv(int arr, int rd, int rn);
uint32_t a64_vuminv(int arr, int rd, int rn);
uint32_t a64_vuaddlv(int arr, int rd, int rn);
uint32_t a64_vsaddlv(int arr, int rd, int rn);
uint32_t a64_vudot(int q, int rd, int rn, int rm);
/* Conversions and a multiply by a lane (docs/simd.md §6). */
uint32_t a64_vxtl(int u, int src_arr, int rd, int rn, unsigned shift);
uint32_t a64_vxtn(int dst_arr, int rd, int rn);
uint32_t a64_vshrn(int dst_arr, int rd, int rn, unsigned shift);
uint32_t a64_vaddw(int u, int src_arr, int rd, int rn, int rm);
uint32_t a64_vfmul_elem(int arr, int rd, int rn, int rm, unsigned lane);
uint32_t a64_vaddp(int arr, int rd, int rn, int rm);
uint32_t a64_vfaddp(int arr, int rd, int rn, int rm);
uint32_t a64_vfmaxp(int arr, int rd, int rn, int rm);
uint32_t a64_vfminp(int arr, int rd, int rn, int rm);

/* Vector load/store (nregs: 1..4). */
uint32_t a64_ld1(int arr, int rt, unsigned nregs, int rn);
uint32_t a64_st1(int arr, int rt, unsigned nregs, int rn);
uint32_t a64_ld1_post_imm(int arr, int rt, unsigned nregs, int rn);
uint32_t a64_st1_post_imm(int arr, int rt, unsigned nregs, int rn);
uint32_t a64_ld1_post_reg(int arr, int rt, unsigned nregs, int rn, int rm);
uint32_t a64_st1_post_reg(int arr, int rt, unsigned nregs, int rn, int rm);

/* ---- Disassembler ------------------------------------------------------------- */

/* Disassembles one 32-bit AArch64 instruction at address pc into buf[0..n-1].
 * Returns the length that would have been written (excluding NUL), as snprintf. */
int a64_disasm(uint32_t insn, uint64_t pc, char *buf, size_t n);

#endif
