#ifndef MOTE_X64_IMPL_H
#define MOTE_X64_IMPL_H

/* Internal definitions shared across x64.c, x64_ra.c, x64_sel.c, x64_rt.c,
 * and x64_out.c. */

#include "x64.h"
#include "x64_enc.h"

#define X64_MAX_LIVE_BITS (1u << 27)
#define X64_BIT(r)        (1u << (r))

/* Scratch registers reserved from the register allocator. */
#define X64_SCR0  X64_R10
#define X64_SCR1  X64_R11
#define X64_FSCR0 X64_XMM14
#define X64_FSCR1 X64_XMM15

/* Symbol table kinds for RIP-relative and direct calls/references. */
enum x64_sym_kind {
	X64SYM_FN = 0,     /* index into img->fns */
	X64SYM_STATIC = 1, /* index into img->statics */
	X64SYM_IMPORT = 2, /* index into img->imports (GOT slot) */
};

struct x64_sym {
	uint8_t kind;
	uint32_t idx;
	const char *name;
};

/* Machine instruction opcodes (lowered to bytes by x64_out.c). */
enum x64_mi_kind {
	XM_LABEL = 0,    /* local label imm */
	XM_BLOCK,        /* IR block boundary imm */
	XM_MOV_RR,       /* mov rd, rs (sz) */
	XM_MOV_RI32,     /* mov rd, imm32 (sz) */
	XM_MOV_RI64,     /* movabs rd, imm64 */
	XM_MOV_RM,       /* mov rd, [mem] (sz) */
	XM_MOV_MR,       /* mov [mem], rs (sz) */
	XM_MOV_MI,       /* mov [mem], imm32 (sz) */
	XM_MOVZX_RR,     /* movzx rd, rs (sz=dst_sz, aux=src_sz) */
	XM_MOVZX_RM,     /* movzx rd, [mem] (sz=dst_sz, aux=src_sz) */
	XM_MOVSX_RR,     /* movsx rd, rs (sz=dst_sz, aux=src_sz) */
	XM_MOVSX_RM,     /* movsx rd, [mem] (sz=dst_sz, aux=src_sz) */
	XM_MOVSXD_RR,    /* movsxd rd, rs */
	XM_MOVSXD_RM,    /* movsxd rd, [mem] */
	XM_LEA,          /* lea rd, [mem] (sz) */
	XM_LEA_SYM,      /* lea rd, [rip + sym + imm32] */
	XM_LOAD_SYM,     /* mov rd, [rip + sym + imm32] (sz) */
	XM_STORE_SYM,    /* mov [rip + sym + imm32], rs (sz) */
	XM_PUSH_R,       /* push rd */
	XM_POP_R,        /* pop rd */
	XM_ALU_RR,       /* alu(aux) rd, rs (sz) */
	XM_ALU_RI,       /* alu(aux) rd, imm32 (sz) */
	XM_ALU_RM,       /* alu(aux) rd, [mem] (sz) */
	XM_ALU_MR,       /* alu(aux) [mem], rs (sz) */
	XM_ALU_MI,       /* alu(aux) [mem], imm32 (sz) */
	XM_TEST_RR,      /* test rd, rs (sz) */
	XM_TEST_RI,      /* test rd, imm32 (sz) */
	XM_UNARY_R,      /* unary(aux) rd (sz) */
	XM_IMUL_RR,      /* imul rd, rs (sz) */
	XM_IMUL_RRI,     /* imul rd, rs, imm32 (sz) */
	XM_CDQ,          /* cdq */
	XM_CQO,          /* cqo */
	XM_SHIFT_RI,     /* shift(aux) rd, imm8 (sz) */
	XM_SHIFT_RCL,    /* shift(aux) rd, cl (sz) */
	XM_BSWAP,        /* bswap rd (sz) */
	XM_CMOVCC,       /* cmov(aux) rd, rs (sz) */
	XM_SETCC,        /* set(aux) rd8 */
	XM_XCHG_MR,      /* xchg [mem], rs (sz) */
	XM_LOCK_CMPXCHG, /* lock cmpxchg [mem], rs (sz) */
	XM_LOCK_XADD,    /* lock xadd [mem], rs (sz) */
	XM_FENCE,        /* fence(aux) */
	XM_JMP_LBL,      /* jmp label (target=lbl, aux=short_ok) */
	XM_JCC_LBL,      /* jcc(cc) label (target=lbl, aux=short_ok) */
	XM_JMP_SYM,      /* jmp sym (rel32) */
	XM_CALL_SYM,     /* call sym (rel32) */
	XM_CALL_GOT,     /* call [rip + got_sym] */
	XM_CALL_R,       /* call rd */
	XM_JMP_R,        /* jmp rd */
	XM_RET,          /* ret */
	XM_SYSCALL,      /* syscall */
	XM_UD2,          /* ud2 */
	XM_NOP,          /* nop */
	XM_PAUSE,        /* pause */
	XM_SSE_RR,       /* sse(aux) xmm_rd, xmm_rs */
	XM_SSE_RM,       /* sse(aux) xmm_rd, [mem] */
	XM_SSE_MR,       /* sse(aux) [mem], xmm_rs */
	XM_SSE_RM_SYM,   /* sse(aux) xmm_rd, [rip + sym + imm32] */
	XM_MOVD_XR,      /* movd/movq xmm_rd, gpr_rs (sz=4/8) */
	XM_MOVD_RX,      /* movd/movq gpr_rd, xmm_rs (sz=4/8) */
	XM_CVTSI2SS,     /* cvtsi2ss xmm_rd, gpr_rs (sz=4/8) */
	XM_CVTSI2SD,     /* cvtsi2sd xmm_rd, gpr_rs (sz=4/8) */
	XM_CVTTSS2SI,    /* cvttss2si gpr_rd, xmm_rs (sz=4/8) */
	XM_CVTTSD2SI,    /* cvttsd2si gpr_rd, xmm_rs (sz=4/8) */
	XM_RAW,          /* sz (1..8) bytes already encoded, in imm (std.simd, docs/simd.md §7) */
};

struct x64_mi {
	uint8_t kind;     /* enum x64_mi_kind */
	uint8_t sz;       /* X64_SZ8/16/32/64 */
	uint8_t aux;      /* alu/shift/unary/sse/fence/src_sz/relaxed */
	uint8_t cc;       /* enum x64_cc for JCC/CMOV/SETCC */
	uint8_t rd;       /* destination reg */
	uint8_t rs;       /* source reg */
	uint32_t target;  /* label id or sym id */
	struct x64_mem mem;
	int64_t imm;
};

/* Location assigned to an IR virtual register by x64_ra.c. */
enum x64_loc_kind {
	X64L_NONE = 0,
	X64L_GPR,
	X64L_XMM,
	X64L_STACK,
};

struct x64_loc {
	uint8_t kind;     /* enum x64_loc_kind */
	uint8_t is_fp;    /* 1 for f32/f64 */
	uint8_t reg;      /* physical GPR or XMM */
	int32_t rbp_off;  /* negative offset from RBP when kind == X64L_STACK */
};

struct x64_ra {
	struct x64_loc *loc;
	uint32_t used_gprs;   /* bitmask of GPRs allocated */
	uint32_t used_xmms;   /* bitmask of XMMs allocated */
	uint32_t spill_bytes; /* bytes needed in stack spill area */
};

/* ABI description for one IR function (SysV64 or Win64). */
struct x64_abi {
	uint32_t np;
	int8_t reg[IR_MAX_ARGS + 1];     /* GPR or XMM arg reg, or -1 if stack */
	uint8_t is_fp[IR_MAX_ARGS + 1];  /* 1 if passed in XMM */
	uint8_t byref[IR_MAX_ARGS + 1];  /* 1 if aggregate passed by pointer */
	uint32_t stack_off[IR_MAX_ARGS + 1]; /* offset above caller RSP for stack args */
	uint32_t stack_bytes;            /* total stack bytes for outgoing args (excl. Win64 shadow) */
	uint8_t ret_kind;                /* 0=void, 1=GPR (rax), 2=XMM (xmm0), 3=sret */
	uint8_t sret_in_reg;             /* 1 if sret pointer is passed in arg reg 0 */
};

/* Calling convention constants derived from host ABI. */
struct x64_cc_info {
	uint8_t win64;
	uint8_t ngpr_args;
	uint8_t nxmm_args;
	uint8_t gpr_args[6];
	uint8_t xmm_args[8];
	uint32_t alloc_gprs;
	uint32_t saved_gprs;
	uint32_t alloc_xmms;
	uint32_t saved_xmms;
	uint32_t shadow_bytes; /* 0 on SysV64, 32 on Win64 */
};

/* Whole-image code generator state. */
struct x64_ctx {
	arena *a;
	struct ir_program *ir;
	struct x64_image *img;
	struct x64_cc_info abi_info;

	struct x64_abi *fn_abi;  /* indexed by ir_func->mark */
	uint32_t *fn_sym;        /* ir_func->mark -> x64_sym index */
	uint32_t *st_sym;        /* ir_static index -> x64_sym index */

	struct x64_sym *syms;
	uint32_t nsyms, capsyms;

	/* Currently emitting function. */
	struct x64_fn *cur;

	/* Runtime / startup symbols (UINT32_MAX until lazily created). */
	uint32_t start_sym;
	uint32_t trap_sym;
	uint32_t trap_msg_sym;
	uint32_t ds_base_sym;    /* static holding mmap'd data-stack base, if any */

	/* FP sign-bit constants in .rodata (lazily allocated). */
	uint32_t f32_neg_sym;
	uint32_t f64_neg_sym;
	uint32_t cpu_sym;        /* __mote_cpu (docs/simd.md §9.2), UINT32_MAX until needed */
};

/* Per-function codegen context passed to x64_sel.c. */
struct x64_cg {
	struct x64_ctx *C;
	struct ir_func *f;
	struct x64_fn *fn;
	const struct x64_abi *abi;
	struct x64_ra ra;
	int32_t *slot_off;       /* RBP-relative negative offset for each IR slot */
	int32_t spill_base;      /* RBP-relative negative base for spills */
	int32_t xmm_save_base;   /* RBP-relative negative base for Win64 XMM6..15 saves */
	uint32_t saved_gprs;     /* callee-saved GPR mask pushed in prologue */
	uint32_t saved_xmms;     /* callee-saved XMM mask saved in prologue (Win64) */
	uint32_t outgoing;       /* max outgoing stack args + Win64 shadow */
	uint32_t sub_rsp;        /* immediate for `sub rsp, N` in prologue */
	uint32_t *blk_lbl;       /* IR block index -> local label id */
	uint32_t epi_lbl;        /* epilogue label id */
};

/* ---- Type & layout helpers (x64.c) ---- */

uint32_t x64_type_size(struct type *t);
uint32_t x64_type_align(struct type *t);
uint8_t  x64_scalar_sz(const struct type *t);
int      x64_is_fp(const struct type *t);
int      x64_is_signed(const struct type *t);

/* ---- Symbol & emission helpers (x64.c) ---- */

struct x64_fn *x64_fn_add(struct x64_ctx *C, const char *name, uint8_t kind, struct ir_func *ir);
uint32_t x64_sym_add(struct x64_ctx *C, uint8_t kind, uint32_t idx, const char *name);
uint32_t x64_add_rodata(struct x64_ctx *C, const char *name, const void *bytes, uint32_t len, uint32_t align);
uint32_t x64_add_bss(struct x64_ctx *C, const char *name, uint32_t size, uint32_t align);
uint32_t x64_get_import_sym(struct x64_ctx *C, const char *name);

uint32_t x64_new_label(struct x64_ctx *C);
void     x64_place_label(struct x64_ctx *C, uint32_t lbl);
struct x64_mi *x64_emit(struct x64_ctx *C, uint8_t kind);

void x64_em_mov_rr(struct x64_ctx *C, uint8_t sz, uint8_t dst, uint8_t src);
void x64_em_mov_ri(struct x64_ctx *C, uint8_t sz, uint8_t dst, int64_t imm);
void x64_em_mov_rm(struct x64_ctx *C, uint8_t sz, uint8_t dst, struct x64_mem m);
void x64_em_mov_mr(struct x64_ctx *C, uint8_t sz, struct x64_mem m, uint8_t src);
void x64_em_alu_rr(struct x64_ctx *C, enum x64_alu op, uint8_t sz, uint8_t dst, uint8_t src);
void x64_em_alu_ri(struct x64_ctx *C, enum x64_alu op, uint8_t sz, uint8_t dst, int32_t imm);
void x64_em_alu_mi(struct x64_ctx *C, enum x64_alu op, uint8_t sz, struct x64_mem m, int32_t imm);
void x64_em_lea(struct x64_ctx *C, uint8_t dst, struct x64_mem m);
void x64_em_lea_sym(struct x64_ctx *C, uint8_t dst, uint32_t sym, int32_t addend);
void x64_em_jmp(struct x64_ctx *C, uint32_t lbl);
void x64_em_jcc(struct x64_ctx *C, enum x64_cc cc, uint32_t lbl);
void x64_em_call_sym(struct x64_ctx *C, uint32_t sym);
void x64_em_call_got(struct x64_ctx *C, uint32_t sym);
void x64_em_sse_rr(struct x64_ctx *C, enum x64_sse_op op, uint8_t dst, uint8_t src);
void x64_em_sse_rm(struct x64_ctx *C, enum x64_sse_op op, uint8_t dst, struct x64_mem m);
void x64_em_sse_mr(struct x64_ctx *C, enum x64_sse_op op, struct x64_mem m, uint8_t src);

int x64_calllike(const struct ir_insn *in);
/* Encoded bytes as XM_RAW, eight to a machine instruction. */
void x64_em_raw(struct x64_ctx *C, const uint8_t *bytes, size_t len);
/* The XMM move kind of a type (0 f32, 1 f64, 2 a 128-bit vector, 3 a
 * 256-bit one) and its moves (docs/simd.md §7). */
int x64_xkind(const struct type *t);
void x64_xmov_rr(struct x64_ctx *C, int kind, uint8_t dst, uint8_t src);
void x64_xmov_rm(struct x64_ctx *C, int kind, uint8_t dst, struct x64_mem m);
void x64_xmov_mr(struct x64_ctx *C, int kind, struct x64_mem m, uint8_t src);

/* ---- Register allocator (x64_ra.c) ---- */

int x64_ra_run(struct x64_ctx *C, struct ir_func *f, const struct x64_abi *abi,
	       arena *tmp, struct x64_ra *out);

/* ---- Instruction selection (x64_sel.c) ---- */

int x64_compile_func(struct x64_ctx *C, struct ir_func *f, struct x64_fn *fn, arena *tmp);
/* The vector instructions (x64_simd.c, docs/simd.md §7), and what they
 * read and write values through (x64_sel.c): a vector or float operand into
 * an XMM (scratch when it is not in one), a general one into a GPR; the
 * destination's register or scratch; the result put where it lives. */
void x64_gen_simd(struct x64_cg *g, const struct ir_insn *in);
uint8_t x64_v_src(struct x64_cg *g, struct ir_opnd o, uint8_t scratch);
uint8_t x64_v_dst(struct x64_cg *g, uint32_t v, uint8_t scratch);
void x64_v_put(struct x64_cg *g, uint32_t v, uint8_t reg);
uint8_t x64_x_src(struct x64_cg *g, struct ir_opnd o, uint8_t sz, uint8_t scratch);
uint8_t x64_x_dst(struct x64_cg *g, uint32_t v, uint8_t scratch);
void x64_x_put(struct x64_cg *g, uint32_t v, uint8_t sz, uint8_t reg);
/* Does the function use AVX2's 256-bit registers (a vzeroupper before its
 * calls and returns)? */
int x64_uses_ymm(const struct x64_cg *g);

/* ---- Runtime & startup (x64_rt.c) ---- */

uint32_t x64_trap_sym(struct x64_ctx *C);
uint32_t x64_cpu_sym(struct x64_ctx *C);
void     x64_emit_start(struct x64_ctx *C, uint32_t main_sym, int main_returns_int);
void     x64_emit_runtime(struct x64_ctx *C);

/* ---- Layout, encoding & ELF64 packaging (x64_out.c) ---- */

int x64_link_and_emit(struct x64_ctx *C);

#endif
