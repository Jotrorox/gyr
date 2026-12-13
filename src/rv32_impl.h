#ifndef GYR_RV32_IMPL_H
#define GYR_RV32_IMPL_H

/* Internals of the RV32 backend (docs/rv32.md). It builds on the Thumb
 * backend's builder: struct thumb, struct thumb_mi, struct cg and the
 * image record are thumb_impl.h's, with the fields read as noted here. */

#include "rv32.h"
#include "sim_rv32.h"
#include "thumb_impl.h"

/* Registers by their ABI names. */
enum {
	X_ZERO, X_RA, X_SP, X_GP, X_TP, X_T0, X_T1, X_T2, X_S0, X_S1,
	X_A0, X_A1, X_A2, X_A3, X_A4, X_A5, X_A6, X_A7,
	X_S2, X_S3, X_S4, X_S5, X_S6, X_S7, X_S8, X_S9, X_S10, X_S11,
	X_T3, X_T4, X_T5, X_T6
};
#define XBIT(r) (1u << (r))

/* A machine instruction is a struct thumb_mi:
 *   TK_OP     op (enum rv_op), rd, rn = rs1, rm = rs2, imm, list = the CSR;
 *             sh 1: emitted in its compressed form (rv32_out.c)
 *   TK_B      op: RV_BEQ..RV_BGEU on rn, rm, or RV_JAL (a jump) to label
 *             target (UINT32_MAX: to symbol imm); far 0: the compressed
 *             form, 1: the base form, 2: the inverse branch over a jal
 *   TK_BL     jal ra to symbol target; far 0: c.jal, 1: jal, 2: auipc and
 *             jalr (a callee beyond 1 MiB: between flash and SRAM); flags 1:
 *             never c.jal (a trap stub's call: the handler reads ra - 4)
 *   TK_LIT    rd <- the address of symbol target plus imm: auipc and addi
 *   TK_WORD, TK_LABEL, TK_BLOCK, TK_LOOP, TK_EPI as the Thumb backend's */

/* The calling convention of one IR function (docs/rv32.md §5). */
struct rv_abi {
	uint32_t np;
	uint32_t words[IR_MAX_ARGS + 1];   /* words passed (0: nothing) */
	int8_t reg[IR_MAX_ARGS + 1];       /* first argument register (X_A0..), or -1: on the stack */
	uint8_t nreg[IR_MAX_ARGS + 1];     /* words in registers */
	uint8_t byref[IR_MAX_ARGS + 1];    /* an aggregate of more than two words: its address is passed */
	uint32_t size[IR_MAX_ARGS + 1];    /* a byval aggregate's bytes */
	uint32_t off[IR_MAX_ARGS + 1];     /* its stacked words' offset in the argument area */
	uint32_t stack;                    /* bytes of stack arguments */
	uint32_t ret;                      /* words of a scalar result in a0/a1 */
	uint8_t retagg;                    /* an aggregate result of up to 8 bytes in a0/a1 */
	uint32_t retsize;
	uint8_t sret_reg;                  /* the result's address is passed in a0 */
};

/* Helpers by id (docs/rv32.md §6.6). */
enum {
	RH_MUL32, RH_UDIV32, RH_UREM32, RH_DIV32, RH_REM32,
	RH_MUL64, RH_UDIV64, RH_UREM64, RH_DIV64, RH_REM64,
	RH_OVF_UMUL64, RH_OVF_SMUL64, RH_SHL64, RH_SHR64, RH_SAR64,
	RH_SPIN, RH_MEMCPY, RH_FILL,
	RH__COUNT
};

struct rv32 {
	uint8_t e, m, a, c, zba, zbb, zbs, masked;
	uint8_t compress;         /* choose compressed forms: C and opt = size */
	uint8_t size_opt;         /* explicit opt = "size": favour flash over call overhead */
	uint8_t timing;           /* RV_TIMING_* */
	uint32_t alloc;           /* the registers values live in */
	uint32_t saved;           /* the callee-saved ones among them */
	uint32_t nargs;           /* argument registers: 8, or 6 on RV32E */
	uint32_t stack_align;     /* 16, or 4 on RV32E */
	struct rv_abi *abi;       /* per IR function (its mark) */
	uint32_t helper[RH__COUNT];
	uint32_t irq_sym;         /* __irq, the trap entry, or UINT32_MAX */
	uint32_t irq_frame;       /* bytes it stacks */
	uint8_t irq_full;         /* its jump table holds every source (an enable computed at run time) */
	/* an interrupt matrix (RISCV.irqc "c3", docs/rv32.md §4.1): the bound
	 * sources in the order the lines are given, line k + 1 to src[k] */
	uint8_t matrix;
	uint8_t lp;               /* a loaded core's one line (docs/rv32.md §16): view_core's */
	uint32_t vectors_part;    /* its vector table, the image's first part (UINT32_MAX: none) */
	uint32_t nlines;
	uint32_t line_src[32];
	const struct ir_func *line_fn[32];
	/* what t2 holds, within straight code (docs/rv32.md §6.9) */
	uint8_t t2_known;
	uint32_t t2_val;
	uint32_t masked_atomics;  /* read-modify-writes made with interrupts masked (gyr size -v) */
	uint32_t irq_written;     /* the registers the handlers write (emit_irq) */
	/* what t2 holds where each IR block starts, merged from every branch to
	 * its label within the function being generated (docs/rv32.md §6.9) */
	uint32_t nblk;
	uint8_t *blk_seen, *blk_known;
	uint32_t *blk_val;
	uint32_t imagedef_part;   /* __image_def, the boot ROM's block after __reset, or UINT32_MAX
				   * (docs/rv32.md §2) */
	/* [security] mpu = "guard" (docs/security.md §10): the bytes of the
	 * guard under the stack, the parts __pmp and __guard, the PMP entries
	 * __pmp writes, the registers' save area of __guard, whether the trap
	 * entry has a handler (mtvec is __irq, which sends exceptions on) */
	uint32_t stack_guard;
	uint32_t pmp_sym, guard_sym;
	uint32_t pmp_entries;
	uint32_t guard_save;
	uint8_t bound;
	/* gp holds the statics' base (docs/rv32.md §5): set by every startup and
	 * core entry, never written by Gyr code; an address within 2 KiB of it
	 * is gp and a 12-bit offset. t3 is then the code generator's fifth
	 * scratch register in gp's place (rv32_sel.c's XG). gp_live: function
	 * code is being generated (rv_li may use gp) */
	uint8_t gpbase, gp_live;
	uint32_t gp;
};

/* ---- emission (rv32.c) ---------------------------------------------------------- */

struct thumb_mi *rv_op(struct thumb *T, int op, int rd, int rs1, int rs2, int32_t imm);
struct thumb_mi *rv_csr(struct thumb *T, int op, int rd, int rs1, unsigned csr, int32_t uimm);
void rv_mv(struct thumb *T, int rd, int rs);
/* rd <- v in the fewest instructions. */
void rv_li(struct thumb *T, int rd, uint32_t v);
/* rd <- rs + k (k any 32-bit number; tmp is used when it does not fit 12 bits and rd == rs). */
void rv_addi(struct thumb *T, int rd, int rs, int32_t k, int tmp);
void rv_b(struct thumb *T, int op, int rs1, int rs2, uint32_t label);
void rv_j(struct thumb *T, uint32_t label);
void rv_jsym(struct thumb *T, uint32_t sym);
struct thumb_mi *rv_call(struct thumb *T, uint32_t sym);
void rv_la(struct thumb *T, int rd, uint32_t sym, int32_t addend);
void rv_place(struct thumb *T, uint32_t label);
/* Forget what t2 holds. */
void rv_t2_clobber(struct thumb *T);
/* Is v a 12-bit signed immediate? */
int rv_simm12(int64_t v);

/* ---- rv32.c: calls --------------------------------------------------------------- */

int rv_calllike(struct thumb *T, const struct ir_func *f, const struct ir_insn *in);

/* ---- rv32_ra.c ------------------------------------------------------------------- */

int rv_ra_run(struct thumb *T, struct ir_func *f, const int8_t *prefer, arena *tmp, struct thumb_ra *out);

/* ---- rv32_sel.c ------------------------------------------------------------------ */

void rv_gen_entry(struct cg *g);
/* g->remat: the IR registers that are constant addresses in SRAM (§6.2). */
void rv_remat(struct cg *g, arena *tmp);
void rv_gen_insn(struct cg *g, uint32_t b, uint32_t i);

/* ---- rv32_rt.c ------------------------------------------------------------------- */

uint32_t rv_helper(struct thumb *T, int id);
uint32_t rv_trap_stub(struct thumb *T, int reason);
void rv_emit_init(struct thumb *T, struct thumb_fn *init);
void rv_emit_runtime(struct thumb *T);
/* The exact delay of c core cycles inline, its counter in r: 0, or -1. */
int rv_emit_delay(struct thumb *T, uint64_t c, int r);
/* The guards (docs/security.md §10): the region table and its PMP entries
 * into the image, T->guard_word for TS_GUARD's literals. Returns the
 * number of errors. */
int rv_guard_table(struct thumb *T);

/* ---- rv32_out.c ------------------------------------------------------------------ */

int rv_link(struct thumb *T);

#endif
