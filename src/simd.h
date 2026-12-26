#ifndef GYR_SIMD_H
#define GYR_SIMD_H

#include "ir.h"

#include <stdint.h>
#include <stdio.h>

/* SIMD lanes, the stage simd, CPU features and #[dispatch]. The
 * specification is docs/simd.md.
 *
 * Every SIMD operation in the IR is `intrinsic simd.OP(...)`: aux
 * IRI_SIMD, name the operation's name, k its enum simd_op (§4.2).
 * load and store are the stage's own (§5.2): a part of a split vector at
 * an immediate byte offset from a reference to the whole, which a backend
 * makes one load or store with that offset.
 *
 * pass_simd (the last IR stage) rewrites each function's SIMD registers
 * and instructions into what its instruction set has: native, split into
 * parts, or scalar code per lane (§5). */

#define SIMD_OPS(X)                                                        \
	X(SPLAT, "splat") X(ADD, "add") X(SUB, "sub") X(MUL, "mul")        \
	X(DIV, "div") X(AND, "and") X(OR, "or") X(XOR, "xor")              \
	X(MIN, "min") X(MAX, "max") X(NEG, "neg") X(NOT, "not")            \
	X(SHL, "shl") X(SHR, "shr")                                        \
	X(EQ, "eq") X(NE, "ne") X(LT, "lt") X(LE, "le") X(GT, "gt")        \
	X(GE, "ge") X(SELECT, "select") X(BITS, "bits") X(LANE, "lane")    \
	X(WITH_LANE, "with_lane") X(SHUFFLE, "shuffle")                    \
	X(REDUCE_ADD, "reduce_add") X(REDUCE_MIN, "reduce_min")            \
	X(REDUCE_MAX, "reduce_max") X(REDUCE_AND, "reduce_and")            \
	X(REDUCE_OR, "reduce_or") X(REDUCE_XOR, "reduce_xor")              \
	X(SUM, "sum") X(ANY, "any") X(ALL, "all") X(COUNT, "count")        \
	X(DOT_ADD, "dot_add") X(GATHER, "gather")                         \
	X(LOAD, "load") X(STORE, "store") X(CONVERT, "convert") X(ADDW, "addw")

enum simd_op {
#define X(name, s) SIMD_##name,
	SIMD_OPS(X)
#undef X
	SIMD__COUNT
};

const char *simd_op_name(int op);

/* ---- CPU features (§5.1) -------------------------------------------------- */

enum simd_arch { SIMD_ARCH_NONE, SIMD_ARCH_X86_64, SIMD_ARCH_AARCH64, SIMD_ARCH_WASM32 };

/* The feature bits of §5.1, per arch: what __gyr_cpu gives. */
enum {
	SIMD_F_SSE2 = 0, SIMD_F_SSE42 = 1, SIMD_F_AVX2 = 2, SIMD_F_AESNI = 3,   /* x86-64 */
};
enum {
	SIMD_F_NEON = 0, SIMD_F_DOTPROD = 1, SIMD_F_CRC32 = 2, SIMD_F_AES = 3,
	SIMD_F_SHA2 = 4,                                      /* AArch64 */
};
#define SIMD_MAX_FEATURES 8

/* The arch a feature name belongs to and its bit, or SIMD_ARCH_NONE when
 * no table knows it ("sse4.2" is sse42). */
int simd_feature(const char *name, int *bit);
/* The name of feature bit of arch. */
const char *simd_feature_name(int arch, int bit);
/* The known features, for messages: "sse2, sse42, avx2, aesni (x86-64) and neon,
 * ... (AArch64)". */
const char *simd_feature_list(void);
/* The target's arch (a host's; SIMD_ARCH_NONE for a part). */
int simd_target_arch(const struct program *p);
/* "x86-64", "AArch64" */
const char *simd_arch_name(int arch);
/* The program's baseline feature mask: the arch's baseline and every
 * feature of cpu.require and [cpu] require (§9). */
uint32_t simd_baseline(const struct program *p);

/* The front end's checks after the manifest (§8, §9): every #[dispatch]'s
 * features, and cpu.require's into p->cpu_feats. Returns the errors. */
int simd_check(struct program *p);

/* ---- the stage (§5) ------------------------------------------------------- */

/* Rewrites every function's SIMD registers and instructions (docs/simd.md
 * §5); records its splits and fallbacks for simd_print_why. Returns 0. */
int pass_simd(struct ir_program *ir);

/* gyr size --why FN (§5.5): the splits and fallbacks of the functions
 * named name (or whose name starts with "name["), and with name NULL all. */
void simd_print_why(const struct ir_program *ir, const char *name, FILE *out);

/* Does the instruction set (arch, feature mask) hold V natively, in one
 * register? The backends ask it for the register class of a type. */
int simd_native(int arch, uint32_t feats, const struct type *v);

/* The widest vector register of the instruction set in bytes (0: none). */
uint32_t simd_vec_bytes(int arch, uint32_t feats);
/* Does the stage lower op on v to the set's instructions, native or part
 * by part, with no scalar code (§5.2)? For SIMD_CONVERT and SIMD_ADDW v is
 * the result and src the (narrow) operand's type (§4.2); else src is NULL. The stage
 * vectorize asks it before it makes a loop's lanes (§12.2). */
int simd_lowers(int arch, uint32_t feats, int op, const struct type *v, const struct type *src);

#endif
