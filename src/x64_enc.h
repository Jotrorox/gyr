#ifndef GYR_X64_ENC_H
#define GYR_X64_ENC_H

/* Table-driven x86-64 instruction encoder and disassembler (Phase 4, Task 69).
 *
 * Covers the integer ISA (REX, ModRM, SIB, RIP-relative addressing, atomics,
 * bit ops), SSE2 scalar floating point (ss/sd), SSE2 128-bit SIMD, SSE4.2,
 * and AVX2 256-bit SIMD (2-byte and 3-byte VEX prefixes).
 *
 * Every encoder function writes up to X64_MAX_INSN (15) bytes into `out` and
 * returns the encoded byte length (0 only on invalid arguments). */

#include <stddef.h>
#include <stdint.h>

#define X64_MAX_INSN 15u
#define X64_NO_REG   0xffu

/* General-purpose registers (0..15). */
enum x64_gpr {
	X64_RAX = 0,
	X64_RCX = 1,
	X64_RDX = 2,
	X64_RBX = 3,
	X64_RSP = 4,
	X64_RBP = 5,
	X64_RSI = 6,
	X64_RDI = 7,
	X64_R8  = 8,
	X64_R9  = 9,
	X64_R10 = 10,
	X64_R11 = 11,
	X64_R12 = 12,
	X64_R13 = 13,
	X64_R14 = 14,
	X64_R15 = 15,
};

/* Vector / floating-point registers (0..15, shared by XMM0..15 and YMM0..15). */
enum x64_xmm {
	X64_XMM0  = 0,
	X64_XMM1  = 1,
	X64_XMM2  = 2,
	X64_XMM3  = 3,
	X64_XMM4  = 4,
	X64_XMM5  = 5,
	X64_XMM6  = 6,
	X64_XMM7  = 7,
	X64_XMM8  = 8,
	X64_XMM9  = 9,
	X64_XMM10 = 10,
	X64_XMM11 = 11,
	X64_XMM12 = 12,
	X64_XMM13 = 13,
	X64_XMM14 = 14,
	X64_XMM15 = 15,
};

/* Operand byte sizes for integer instructions. */
enum x64_size {
	X64_SZ8  = 1,
	X64_SZ16 = 2,
	X64_SZ32 = 4,
	X64_SZ64 = 8,
};

/* x86-64 condition codes (low 4 bits of Jcc / CMOVcc / SETcc). */
enum x64_cc {
	X64_CC_O  = 0x0,
	X64_CC_NO = 0x1,
	X64_CC_B  = 0x2,  /* unsigned <  (C, NAE) */
	X64_CC_AE = 0x3,  /* unsigned >= (NB, NC) */
	X64_CC_E  = 0x4,  /* ==          (Z) */
	X64_CC_NE = 0x5,  /* !=          (NZ) */
	X64_CC_BE = 0x6,  /* unsigned <= (NA) */
	X64_CC_A  = 0x7,  /* unsigned >  (NBE) */
	X64_CC_S  = 0x8,
	X64_CC_NS = 0x9,
	X64_CC_P  = 0xa,  /* parity / unordered FP */
	X64_CC_NP = 0xb,
	X64_CC_L  = 0xc,  /* signed <    (NGE) */
	X64_CC_GE = 0xd,  /* signed >=   (NL) */
	X64_CC_LE = 0xe,  /* signed <=   (NG) */
	X64_CC_G  = 0xf,  /* signed >    (NLE) */
};

/* Memory addressing operand: [base + index*scale + disp] or [rip + disp32]. */
struct x64_mem {
	uint8_t base;    /* X64_RAX..X64_R15, or X64_NO_REG */
	uint8_t index;   /* X64_RAX..X64_R15 (not RSP), or X64_NO_REG */
	uint8_t scale;   /* 1, 2, 4, or 8 */
	uint8_t rip_rel; /* non-zero: [rip + disp] */
	int32_t disp;
};

static inline struct x64_mem x64_mem_disp(uint8_t base, int32_t disp)
{
	struct x64_mem m = { base, X64_NO_REG, 1, 0, disp };
	return m;
}

static inline struct x64_mem x64_mem_sib(uint8_t base, uint8_t index, uint8_t scale, int32_t disp)
{
	struct x64_mem m = { base, index, scale, 0, disp };
	return m;
}

static inline struct x64_mem x64_mem_rip(int32_t disp32)
{
	struct x64_mem m = { X64_NO_REG, X64_NO_REG, 1, 1, disp32 };
	return m;
}

/* Standard ALU opcode group (values equal ModRM /ext for 80/81/83 imm forms). */
enum x64_alu {
	X64_ALU_ADD = 0,
	X64_ALU_OR  = 1,
	X64_ALU_ADC = 2,
	X64_ALU_SBB = 3,
	X64_ALU_AND = 4,
	X64_ALU_SUB = 5,
	X64_ALU_XOR = 6,
	X64_ALU_CMP = 7,
};

/* Shift / rotate group (ModRM /ext for D0..D3, C0..C1). */
enum x64_shift {
	X64_SH_ROL = 0,
	X64_SH_ROR = 1,
	X64_SH_SHL = 4,
	X64_SH_SHR = 5,
	X64_SH_SAR = 7,
};

/* Bit-test group. */
enum x64_bt {
	X64_BT_BT  = 4,
	X64_BT_BTS = 5,
	X64_BT_BTR = 6,
	X64_BT_BTC = 7,
};

/* Unary group (F6/F7). */
enum x64_unary {
	X64_UN_NOT  = 2,
	X64_UN_NEG  = 3,
	X64_UN_MUL  = 4,
	X64_UN_IMUL = 5,
	X64_UN_DIV  = 6,
	X64_UN_IDIV = 7,
};

/* Fence kinds. */
enum x64_fence {
	X64_LFENCE = 5,
	X64_MFENCE = 6,
	X64_SFENCE = 7,
};

/* SSE2 / SSE4.2 2-operand vector & scalar FP opcode table keys. */
enum x64_sse_op {
	/* Scalar FP (ss/sd) */
	X64_SSE_MOVSS,
	X64_SSE_MOVSD,
	X64_SSE_ADDSS,
	X64_SSE_ADDSD,
	X64_SSE_SUBSS,
	X64_SSE_SUBSD,
	X64_SSE_MULSS,
	X64_SSE_MULSD,
	X64_SSE_DIVSS,
	X64_SSE_DIVSD,
	X64_SSE_SQRTSS,
	X64_SSE_SQRTSD,
	X64_SSE_MINSS,
	X64_SSE_MINSD,
	X64_SSE_MAXSS,
	X64_SSE_MAXSD,
	X64_SSE_UCOMISS,
	X64_SSE_UCOMISD,
	X64_SSE_CVTSS2SD,
	X64_SSE_CVTSD2SS,
	X64_SSE_XORPS,
	X64_SSE_XORPD,
	/* SSE2 128-bit SIMD */
	X64_SSE_MOVDQU,
	X64_SSE_MOVDQA,
	X64_SSE_MOVUPS,
	X64_SSE_MOVAPS,
	X64_SSE_PADDB,
	X64_SSE_PADDW,
	X64_SSE_PADDD,
	X64_SSE_PADDQ,
	X64_SSE_PSUBB,
	X64_SSE_PSUBW,
	X64_SSE_PSUBD,
	X64_SSE_PSUBQ,
	X64_SSE_PMULLW,
	X64_SSE_PAND,
	X64_SSE_POR,
	X64_SSE_PXOR,
	X64_SSE_PANDN,
	X64_SSE_PCMPEQB,
	X64_SSE_PCMPEQW,
	X64_SSE_PCMPEQD,
	X64_SSE_PCMPGTB,
	X64_SSE_PCMPGTW,
	X64_SSE_PCMPGTD,
	X64_SSE_ADDPS,
	X64_SSE_SUBPS,
	X64_SSE_MULPS,
	X64_SSE_DIVPS,
	X64_SSE_ADDPD,
	X64_SSE_SUBPD,
	X64_SSE_MULPD,
	X64_SSE_DIVPD,
	X64_SSE_MINPS,
	X64_SSE_MAXPS,
	/* SSE4.1 / SSE4.2 */
	X64_SSE_BLENDVPS,
	X64_SSE_PBLENDVB,
	X64_SSE_AESIMC,
	X64_SSE_AESENC,
	X64_SSE_AESENCLAST,
	X64_SSE_AESDEC,
	X64_SSE_AESDECLAST,
	X64_SSE_PMULLD,
	X64_SSE_PMINSB,
	X64_SSE_PMINSD,
	X64_SSE_PMINUW,
	X64_SSE_PMINUD,
	X64_SSE_PMAXSB,
	X64_SSE_PMAXSD,
	X64_SSE_PMAXUW,
	X64_SSE_PMAXUD,
	X64_SSE_PCMPEQQ,
	X64_SSE_PCMPGTQ,
	/* SSE2 / SSSE3, for std.simd (docs/simd.md §7) */
	X64_SSE_PSADBW,
	X64_SSE_PUNPCKLBW,
	X64_SSE_PUNPCKLWD,
	X64_SSE_PUNPCKLQDQ,
	X64_SSE_PMINUB,
	X64_SSE_PMAXUB,
	X64_SSE_PMINSW,
	X64_SSE_PMAXSW,
	X64_SSE_PSLLW_X,
	X64_SSE_PSLLD_X,
	X64_SSE_PSLLQ_X,
	X64_SSE_PSRLW_X,
	X64_SSE_PSRLD_X,
	X64_SSE_PSRLQ_X,
	X64_SSE_PSRAW_X,
	X64_SSE_PSRAD_X,
	X64_SSE_MINPD,
	X64_SSE_MAXPD,
	/* the conversions of the stage vectorize (docs/simd.md §7, §12) */
	X64_SSE_PUNPCKHBW,
	X64_SSE_PUNPCKHWD,
	X64_SSE_PUNPCKLDQ,
	X64_SSE_PUNPCKHDQ,
	X64_SSE_PACKUSWB,
	X64_SSE_PACKSSDW,
	X64_SSE__COUNT
};

/* SSE2 immediate packed shift ops. */
enum x64_pshift {
	X64_PSLLW,
	X64_PSLLD,
	X64_PSLLQ,
	X64_PSRLW,
	X64_PSRLD,
	X64_PSRLQ,
	X64_PSRAW,
	X64_PSRAD,
	X64_PSLLDQ,
	X64_PSRLDQ,
	X64_PSHIFT__COUNT
};

/* AVX / AVX2 256-bit VEX opcode table keys. */
enum x64_avx_op {
	/* 2-operand loads/stores and broadcasts (nds unused) */
	X64_AVX_VMOVDQU,
	X64_AVX_VMOVUPS,
	X64_AVX_VPBROADCASTB,
	X64_AVX_VPBROADCASTW,
	X64_AVX_VPBROADCASTD,
	X64_AVX_VPBROADCASTQ,
	X64_AVX_VBROADCASTSS,
	X64_AVX_VBROADCASTSD,
	/* 3-operand ALU (dst, src1, src2/m256) */
	X64_AVX_VPADDB,
	X64_AVX_VPADDW,
	X64_AVX_VPADDD,
	X64_AVX_VPADDQ,
	X64_AVX_VPSUBB,
	X64_AVX_VPSUBW,
	X64_AVX_VPSUBD,
	X64_AVX_VPSUBQ,
	X64_AVX_VPMULLD,
	X64_AVX_VPAND,
	X64_AVX_VPOR,
	X64_AVX_VPXOR,
	X64_AVX_VPCMPEQB,
	X64_AVX_VPCMPEQW,
	X64_AVX_VPCMPEQD,
	X64_AVX_VPCMPEQQ,
	X64_AVX_VPCMPGTB,
	X64_AVX_VPCMPGTW,
	X64_AVX_VPCMPGTD,
	X64_AVX_VPCMPGTQ,
	X64_AVX_VADDPS,
	X64_AVX_VSUBPS,
	X64_AVX_VMULPS,
	X64_AVX_VDIVPS,
	X64_AVX_VADDPD,
	X64_AVX_VSUBPD,
	X64_AVX_VMULPD,
	X64_AVX_VDIVPD,
	/* for std.simd (docs/simd.md §7) */
	X64_AVX_VPSADBW,
	X64_AVX_VPMULLW,
	X64_AVX_VPMINUB,
	X64_AVX_VPMAXUB,
	X64_AVX_VPMINSW,
	X64_AVX_VPMAXSW,
	X64_AVX_VPMINSB,
	X64_AVX_VPMAXSB,
	X64_AVX_VPMINUW,
	X64_AVX_VPMAXUW,
	X64_AVX_VPMINSD,
	X64_AVX_VPMAXSD,
	X64_AVX_VPMINUD,
	X64_AVX_VPMAXUD,
	X64_AVX_VMINPS,
	X64_AVX_VMAXPS,
	X64_AVX_VMINPD,
	X64_AVX_VMAXPD,
	X64_AVX_VPMOVSXBW,
	X64_AVX_VPMOVSXWD,
	X64_AVX_VPMOVSXDQ,
	X64_AVX_VPMOVZXBW,
	X64_AVX_VPMOVZXWD,
	X64_AVX_VPMOVZXDQ,
	X64_AVX_VPACKUSWB,
	X64_AVX_VPACKSSDW,
	X64_AVX_VPSLLW_X,
	X64_AVX_VPSLLD_X,
	X64_AVX_VPSLLQ_X,
	X64_AVX_VPSRLW_X,
	X64_AVX_VPSRLD_X,
	X64_AVX_VPSRLQ_X,
	X64_AVX_VPSRAW_X,
	X64_AVX_VPSRAD_X,
	X64_AVX__COUNT
};

/* ---- Integer data movement ---- */

size_t x64_mov_rr(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src);
size_t x64_mov_ri32(uint8_t *out, uint8_t sz, uint8_t dst, int32_t imm);
size_t x64_mov_ri64(uint8_t *out, uint8_t dst, uint64_t imm);
size_t x64_mov_rm(uint8_t *out, uint8_t sz, uint8_t dst, struct x64_mem src);
size_t x64_mov_mr(uint8_t *out, uint8_t sz, struct x64_mem dst, uint8_t src);
size_t x64_mov_mi(uint8_t *out, uint8_t sz, struct x64_mem dst, int32_t imm);

size_t x64_movzx_rr(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst, uint8_t src);
size_t x64_movzx_rm(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst, struct x64_mem src);
size_t x64_movsx_rr(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst, uint8_t src);
size_t x64_movsx_rm(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst, struct x64_mem src);
size_t x64_movsxd_rr(uint8_t *out, uint8_t dst, uint8_t src);
size_t x64_movsxd_rm(uint8_t *out, uint8_t dst, struct x64_mem src);

size_t x64_lea(uint8_t *out, uint8_t sz, uint8_t dst, struct x64_mem src);
size_t x64_push_r(uint8_t *out, uint8_t reg);
size_t x64_pop_r(uint8_t *out, uint8_t reg);
size_t x64_push_i(uint8_t *out, int32_t imm);

/* ---- Integer ALU, shifts, multiply/divide, bit ops, atomics ---- */

size_t x64_alu_rr(uint8_t *out, enum x64_alu op, uint8_t sz, uint8_t dst, uint8_t src);
size_t x64_alu_ri(uint8_t *out, enum x64_alu op, uint8_t sz, uint8_t dst, int32_t imm);
size_t x64_alu_rm(uint8_t *out, enum x64_alu op, uint8_t sz, uint8_t dst, struct x64_mem src);
size_t x64_alu_mr(uint8_t *out, enum x64_alu op, uint8_t sz, struct x64_mem dst, uint8_t src);
size_t x64_alu_mi(uint8_t *out, enum x64_alu op, uint8_t sz, struct x64_mem dst, int32_t imm);

size_t x64_test_rr(uint8_t *out, uint8_t sz, uint8_t a, uint8_t b);
size_t x64_test_ri(uint8_t *out, uint8_t sz, uint8_t a, int32_t imm);
size_t x64_test_mi(uint8_t *out, uint8_t sz, struct x64_mem a, int32_t imm);

size_t x64_unary_r(uint8_t *out, enum x64_unary op, uint8_t sz, uint8_t reg);
size_t x64_unary_m(uint8_t *out, enum x64_unary op, uint8_t sz, struct x64_mem m);

size_t x64_imul_rr(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src);
size_t x64_imul_rm(uint8_t *out, uint8_t sz, uint8_t dst, struct x64_mem src);
size_t x64_imul_rri(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src, int32_t imm);
size_t x64_cdq(uint8_t *out);
size_t x64_cqo(uint8_t *out);

size_t x64_shift_ri(uint8_t *out, enum x64_shift op, uint8_t sz, uint8_t dst, uint8_t imm8);
size_t x64_shift_rcl(uint8_t *out, enum x64_shift op, uint8_t sz, uint8_t dst);

size_t x64_bt_rr(uint8_t *out, enum x64_bt op, uint8_t sz, uint8_t dst, uint8_t bit_reg);
size_t x64_bt_ri(uint8_t *out, enum x64_bt op, uint8_t sz, uint8_t dst, uint8_t imm8);
size_t x64_bswap(uint8_t *out, uint8_t sz, uint8_t reg);
size_t x64_lzcnt_rr(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src);
size_t x64_tzcnt_rr(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src);
size_t x64_popcnt_rr(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src);

size_t x64_cmovcc_rr(uint8_t *out, enum x64_cc cc, uint8_t sz, uint8_t dst, uint8_t src);
size_t x64_setcc_r(uint8_t *out, enum x64_cc cc, uint8_t dst);

size_t x64_xchg_rr(uint8_t *out, uint8_t sz, uint8_t a, uint8_t b);
size_t x64_xchg_mr(uint8_t *out, uint8_t sz, struct x64_mem dst, uint8_t src);
size_t x64_lock_cmpxchg(uint8_t *out, uint8_t sz, struct x64_mem dst, uint8_t src);
size_t x64_lock_xadd(uint8_t *out, uint8_t sz, struct x64_mem dst, uint8_t src);
size_t x64_fence(uint8_t *out, enum x64_fence kind);

/* ---- Control flow & system ---- */

size_t x64_jmp_rel32(uint8_t *out, int32_t rel32);
size_t x64_jmp_rel8(uint8_t *out, int8_t rel8);
size_t x64_jcc_rel32(uint8_t *out, enum x64_cc cc, int32_t rel32);
size_t x64_jcc_rel8(uint8_t *out, enum x64_cc cc, int8_t rel8);
size_t x64_call_rel32(uint8_t *out, int32_t rel32);
size_t x64_call_r(uint8_t *out, uint8_t reg);
size_t x64_call_m(uint8_t *out, struct x64_mem target);
size_t x64_jmp_r(uint8_t *out, uint8_t reg);
size_t x64_jmp_m(uint8_t *out, struct x64_mem target);
size_t x64_ret(uint8_t *out);
size_t x64_syscall(uint8_t *out);
size_t x64_ud2(uint8_t *out);
size_t x64_int3(uint8_t *out);
size_t x64_nop(uint8_t *out);
size_t x64_rdtsc(uint8_t *out);
size_t x64_cpuid(uint8_t *out);
size_t x64_pause(uint8_t *out);

/* ---- SSE2 scalar FP, SSE2 128-bit SIMD, SSE4.2 ---- */

size_t x64_sse_rr(uint8_t *out, enum x64_sse_op op, uint8_t dst, uint8_t src);
size_t x64_sse_rm(uint8_t *out, enum x64_sse_op op, uint8_t dst, struct x64_mem src);
/* Store forms for MOVSS, MOVSD, MOVDQU, MOVDQA, MOVUPS, MOVAPS. */
size_t x64_sse_mr(uint8_t *out, enum x64_sse_op op, struct x64_mem dst, uint8_t src);

/* GPR <-> XMM moves (movd for sz=4, movq for sz=8). */
size_t x64_movd_xr(uint8_t *out, uint8_t sz, uint8_t dst_xmm, uint8_t src_gpr);
size_t x64_movd_rx(uint8_t *out, uint8_t sz, uint8_t dst_gpr, uint8_t src_xmm);

/* Integer <-> scalar FP conversions (src_sz/dst_sz = 4 or 8). */
size_t x64_cvtsi2ss(uint8_t *out, uint8_t src_sz, uint8_t dst_xmm, uint8_t src_gpr);
size_t x64_cvtsi2sd(uint8_t *out, uint8_t src_sz, uint8_t dst_xmm, uint8_t src_gpr);
size_t x64_cvttss2si(uint8_t *out, uint8_t dst_sz, uint8_t dst_gpr, uint8_t src_xmm);
size_t x64_cvttsd2si(uint8_t *out, uint8_t dst_sz, uint8_t dst_gpr, uint8_t src_xmm);

/* SSE2 / SSE4.2 special forms. */
size_t x64_pmovmskb(uint8_t *out, uint8_t dst_gpr, uint8_t src_xmm);
size_t x64_pshufd(uint8_t *out, uint8_t dst_xmm, uint8_t src_xmm, uint8_t imm8);
/* shufps xmm_dst, xmm_src, imm8: two lanes of each, dst's first. */
size_t x64_shufps(uint8_t *out, uint8_t dst_xmm, uint8_t src_xmm, uint8_t imm8);
size_t x64_pshift_ri(uint8_t *out, enum x64_pshift op, uint8_t dst_xmm, uint8_t imm8);
size_t x64_cmpps(uint8_t *out, uint8_t dst_xmm, uint8_t src_xmm, uint8_t imm8);
size_t x64_cmppd(uint8_t *out, uint8_t dst_xmm, uint8_t src_xmm, uint8_t imm8);
size_t x64_crc32_rr(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst_gpr, uint8_t src_gpr);
size_t x64_crc32_rm(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst_gpr, struct x64_mem src);

/* ---- AVX / AVX2 (VEX, 256-bit YMM when l256=1, 128-bit XMM when l256=0) ---- */

size_t x64_avx_rr(uint8_t *out, enum x64_avx_op op, int l256, uint8_t dst, uint8_t src1, uint8_t src2);
size_t x64_avx_rm(uint8_t *out, enum x64_avx_op op, int l256, uint8_t dst, uint8_t src1, struct x64_mem src2);
/* Store forms for VMOVDQU, VMOVUPS. */
size_t x64_avx_mr(uint8_t *out, enum x64_avx_op op, int l256, struct x64_mem dst, uint8_t src);
size_t x64_vpmovmskb(uint8_t *out, int l256, uint8_t dst_gpr, uint8_t src_vec);
/* vextracti128 xmm_dst, ymm_src, imm8 (AVX2): the high (1) or low (0) half. */
size_t x64_vextracti128(uint8_t *out, uint8_t dst_xmm, uint8_t src_ymm, uint8_t imm8);
size_t x64_vpshift_ri(uint8_t *out, enum x64_pshift op, int l256, uint8_t dst, uint8_t src, uint8_t imm8);
size_t x64_vcmpfp(uint8_t *out, int f64, int l256, uint8_t dst, uint8_t src1, uint8_t src2, uint8_t imm8);
size_t x64_vshufps(uint8_t *out, int l256, uint8_t dst, uint8_t src1, uint8_t src2, uint8_t imm8);
size_t x64_vpermq(uint8_t *out, uint8_t dst_ymm, uint8_t src_ymm, uint8_t imm8);
size_t x64_vpblendvb(uint8_t *out, int l256, uint8_t dst, uint8_t src1, uint8_t src2, uint8_t mask);
size_t x64_vblendvps(uint8_t *out, int l256, uint8_t dst, uint8_t src1, uint8_t src2, uint8_t mask);
/* xgetbv: edx:eax = XCR[ecx] */
size_t x64_xgetbv(uint8_t *out);
size_t x64_vzeroupper(uint8_t *out);
/* The VEX.128 form of the legacy SSE instruction in[0..n) into out (at
 * most n + 1 bytes): what a function with YMM registers runs (docs/simd.md
 * §7). 0 when the instruction is not one it rewrites. */
size_t x64_vex_of(const uint8_t *in, size_t n, uint8_t *out);

/* ---- Disassembler ---- */

/* Decodes one x86-64 instruction at code[0..len) at address pc, writes a
 * human-readable Intel-syntax assembly string into buf[0..n), and returns
 * the instruction length in bytes (0 if len == 0). */
size_t x64_disasm(const uint8_t *code, size_t len, uint64_t pc, char *buf, size_t n);

/* Register name helpers (for listings and diagnostics). */
const char *x64_gpr_name(uint8_t reg, uint8_t sz);
const char *x64_cc_name(enum x64_cc cc);

#endif
