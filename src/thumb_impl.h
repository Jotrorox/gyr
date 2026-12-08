#ifndef GYR_THUMB_IMPL_H
#define GYR_THUMB_IMPL_H

/* Internals shared by thumb.c (selection, frames, driver), thumb_ra.c
 * (liveness and register allocation), thumb_rt.c (vectors, startup,
 * runtime) and thumb_out.c (layout, encoding, records, writers). Not for
 * other passes; the interface is thumb.h. The specification is
 * docs/thumb.md. */

#include "manifest.h"
#include "sim_cm.h"
#include "thumb.h"
#include "types.h"

/* Registers with a role (docs/thumb.md §5). */
enum { R0, R1, R2, R3, R4, R5, R6, R7, R8, R9, R10, R11, R12, RSP, RLR, RPC };

#define TBIT(r) (1u << (r))
#define T_LOW 0x00ffu              /* r0..r7 */
#define T_CALLER 0x100fu           /* r0..r3, r12: what a call may change */
#define T_SAVED_LOW 0x00f0u        /* r4..r7 */
#define T_SAVED_HIGH 0x0f00u       /* r8..r11 */

/* Conditions of B<c>. */
enum { C_EQ, C_NE, C_HS, C_LO, C_MI, C_PL, C_VS, C_VC, C_HI, C_LS, C_GE, C_LT, C_GT, C_LE, C_AL };

/* A machine instruction before layout. */
enum {
	TK_OP,        /* an instruction: op (enum cm_op), rd, rn, rm, imm, list */
	TK_LABEL,     /* defines label `target` */
	TK_B,         /* B<cond> (C_AL: B) to label `target` */
	TK_BL,        /* BL to symbol `target` */
	TK_LIT,       /* LDR rd, [pc, #...] of literal `target` of the part */
	TK_BLOCK,     /* IR block `target` starts here */
	TK_LOOP,      /* a loop of the backend: from label `target` to here, `trips` */
	TK_MARK,      /* a side-table mark (docs/thumb.md §9): index `target` */
	TK_EPI,       /* the epilogue of the function, expanded after its body */
	TK_POOL,      /* a literal pool placed here by layout (pool index in `target`) */
	TK_WORD,      /* a data word: symbol `target`'s address (+1 with rd: Thumb code), or
		       * imm when target is UINT32_MAX */
	TK_FARCALL,   /* BLX ip to symbol `target`, a part in the other of flash and SRAM
		       * (docs/thumb.md §15): after push {r0} ; ldr r0, =target+1 ;
		       * mov ip, r0 ; pop {r0} */
};

#define TB_CB 1       /* TK_B flags: CBZ (eq) or CBNZ (ne) of register rn */

struct thumb_mi {
	uint8_t kind;
	uint8_t op;           /* TK_OP: enum cm_op */
	uint8_t rd, rn, rm;
	uint8_t cond;         /* TK_B */
	uint8_t bound;        /* TK_LOOP: trips is a bound */
	uint8_t far;          /* TK_B, after relaxation: 0 short, 1 B<!c> over B, 2 by BL, 3 the
			       * 32-bit B.W or B<c>.W (ARMv8-M Main, docs/thumb.md §2); with
			       * TB_CB in flags 0 is CBZ or CBNZ, 1 `cmp rn, #0` and B<c>, 3
			       * the compare and B<c>.W */
	/* TK_OP on ARMv8-M Main: the 32-bit forms' other fields, as struct cm_insn has them */
	uint8_t ra, sh, shn, width, flags, fp;
	uint16_t list;        /* PUSH/POP/LDM/STM */
	int32_t imm;
	uint32_t target;
	uint8_t fix;          /* the immediate (TK_OP) or literal (TK_LIT) is an offset from SP
			       * that the bytes pushed by the prologue are added to */
	uint32_t site;        /* TK_BL of a trap stub: 1 + its index in T->sites */
	uint32_t file;        /* 1 + the source file of the IR instruction (0: the runtime's) */
	uint32_t pos;         /* 1 + the byte offset of its span in file, 0: none (docs/debug.md §4) */
	uint8_t pro;          /* 1: part of the prologue, 2: of an epilogue (docs/debug.md §4) */
	uint8_t unal;         /* a load or store whose address may be unaligned (ARMv8-M Main,
			       * docs/thumb.md §6.2): gyr timing allows it its extra cycle */
	int64_t trips;
	/* Filled by layout. */
	uint32_t addr;        /* byte offset in the part */
	uint8_t size;         /* bytes */
};

/* A literal: a 32-bit value, or the address of symbol sym plus value. */
struct thumb_lit {
	uint32_t value;
	uint32_t sym;         /* UINT32_MAX: a plain value */
	uint8_t fix;          /* an SP offset the pushed bytes are added to (TK_LIT fix) */
};

/* The words of a guard build that depend on the layout (TS_GUARD's idx):
 * region k's RBAR and RLAR, core c's stack limit, row k's start and end. */
#define TG_RBAR(k) (k)
#define TG_RLAR(k) (16 + (k))
#define TG_LIMIT(c) (32 + (c))
#define TG_ROW_START(k) (36 + (k))
#define TG_ROW_END(k) (68 + (k))
#define TG__COUNT 100

/* Global symbols that TK_BL and literals name. */
enum { TS_FN, TS_STATIC, TS_ABS, TS_DATALOAD, TS_RAMLOAD, TS_RAMEND,   /* .ramtext: where its
									      * bytes are, where it ends */
       TS_CSYM,      /* a function of the linked C objects: idx the IR function that names it,
		      * its address with the Thumb bit (docs/thumb.md §17) */
       TS_GUARD,     /* a word of the guards' MPU table (docs/security.md) */
       TS_HOOK,      /* a library's trap hook gyr_trap: idx its part (docs/thumb.md §18) */
       TS_KEPTLOAD };   /* the kept statics' bytes in flash (docs/power.md §4) */
struct thumb_sym {
	uint8_t kind;
	uint32_t idx;         /* fns or statics index; TS_ABS: the value */
};

/* Where a virtual register lives (docs/thumb.md §5): one or two words, in
 * low registers, in high registers (r8..r12), or in the frame's spill
 * area at off. */
enum { TL_NONE, TL_REG, TL_HIGH, TL_STACK };
struct thumb_loc {
	uint8_t kind;
	uint8_t n;            /* words: 1, or 2 for an 8-byte value */
	uint8_t r[2];
	uint32_t off;         /* TL_STACK: byte offset in the spill area */
};

/* The calling convention of one IR function (docs/thumb.md §5), indexed
 * by its mark. */
struct thumb_abi {
	uint32_t np;                       /* parameters described */
	uint32_t words[IR_MAX_ARGS + 1];   /* words passed (0: nothing: an sret in r0's place) */
	int8_t reg[IR_MAX_ARGS + 1];       /* first register, or -1: wholly on the stack */
	uint8_t nreg[IR_MAX_ARGS + 1];     /* words in registers (a split aggregate: the rest stacked) */
	uint32_t off[IR_MAX_ARGS + 1];     /* the offset of its stacked words in the argument area */
	uint32_t stack;                    /* bytes of stack arguments */
	uint32_t ret;                      /* words of the result in r0/r1 (0: none or sret) */
	uint8_t retagg;                    /* an aggregate result of 1..4 bytes, in r0 */
	uint32_t retsize;                  /* its bytes */
	uint8_t sret_reg;                  /* the result's address is passed in r0 */
};

struct thumb_ra {
	struct thumb_loc *loc;   /* per IR register */
	uint32_t spill;          /* bytes of the spill area */
	uint32_t used;           /* registers assigned (bit mask) */
	uint32_t *occ;           /* per position (0 .. npos): registers live there */
	uint32_t *pos;           /* per block: the position of its first instruction */
	uint32_t npos;
};

struct thumb_mark {
	uint32_t fn;
	uint32_t mi_from, mi_to;
	uint32_t lo, hi;
	uint32_t sym;            /* static symbol, or UINT32_MAX for an absolute address */
	const char *name;
	uint8_t tail;
	uint8_t len_bytes;
	uint32_t len_off, esize;
};

/* The builder's state. */
struct thumb {
	struct thumb_image *img;
	struct ir_program *ir;
	struct program *p;
	const struct manifest *m;
	arena *a;
	int errors;
	struct thumb_sym *syms;
	uint32_t nsyms, capsyms;
	uint32_t trap_sym[IRT__COUNT];
	uint32_t trap_main;
	uint32_t sym_bad;
	uint32_t helper_sym[64];
	uint32_t helper_ram_sym[64];   /* their copies in .ramtext (docs/thumb.md §15) */
	uint32_t trap_ram_sym[IRT__COUNT];
	uint32_t reset_sym;
	uint32_t *fn_sym;        /* per IR function: its symbol */
	uint32_t init_hook;      /* the IRF_INIT function's symbol, or UINT32_MAX */
	uint32_t on_trap;        /* the #[trap] function's symbol, or UINT32_MAX */
	uint32_t launch_hook;    /* the IRF_LAUNCH function's symbol, or UINT32_MAX (docs/cores.md §6) */
	uint32_t reset_hook;     /* the IRF_RESET function's symbol, or UINT32_MAX (§7) */
	struct ir_func *reset_ir;      /* the IRF_RESET function, made a part only when called */
	struct thumb_fn *reset_part;   /* its part once made, else NULL */
	uint32_t core_sym[4];    /* each core block's function's symbol, or UINT32_MAX */
	struct thumb_fn *cur;
	uint32_t src_file;
	uint32_t src_pos;        /* thumb_mi.pos of what is emitted now */
	uint32_t nparts_max;
	uint8_t **pused;
	struct thumb_abi *abi;
	uint32_t main_fn;
	int main_never;
	int boot_record;
	int vec_full;            /* keep every vector (docs/thumb.md §4) */
	uint8_t v8m;             /* ARMv8-M Main: Thumb-2 selection (docs/thumb.md §6.10) */
	uint8_t fpu;             /* and the FPU (CAPS.fpu32): f32 on it */
	uint8_t uses_fp;         /* an FP instruction was emitted: the startup enables CP10/CP11 */
	char vec_why[200];
	uint32_t vec_last;       /* the last vector the table must hold */
	uint32_t *static_of_id;
	uint32_t nids;
	uint32_t *static_sym;
	struct thumb_mark *marks;
	uint32_t nmarks, capmarks;
	struct thumb_trap_site *sites;
	uint32_t nsites, capsites;
	const char *backend;      /* "Thumb", or "RV32" (docs/rv32.md): for the errors both share */
	struct rv32 *rvx;         /* the RV32 backend's own state (rv32_impl.h), else NULL */
	uint32_t statics_base;    /* where the RAM statics start; 0: DEVICE.sram (a loaded core's image, docs/cores.md §11) */
	uint8_t has_ram;          /* a #[ram] function: the image has .ramtext */
	/* [security] mpu = "guard" (docs/security.md): the granule (0: no
	 * guards), the parts __mpu and __guard, and the words their literals
	 * (symbols of kind TS_GUARD, by TG_*) get once the layout is known */
	uint32_t guard;
	uint32_t mpu_sym, guard_sym;
	uint32_t guard_rows, guard_regions;   /* what the code was emitted for */
	uint32_t guard_word[TG__COUNT];
	uint32_t ram_loop;        /* the startup's TK_LOOP of its copy (its trips after layout) */
};

/* ---- emission (thumb.c), into T->cur ---------------------------------------- */

struct thumb_mi *thumb_mi(struct thumb *T, int kind);
/* An instruction of enum cm_op with its fields (unused ones 0). */
void thumb_op(struct thumb *T, int op, int rd, int rn, int rm, int32_t imm);
void thumb_list(struct thumb *T, int op, int rn, uint16_t list);
/* An ARMv8-M Main instruction with the decoder's fields (rd, rn, rm, ra,
 * imm, sh, shn, width, flags, fp, cond, list as struct cm_insn has them). */
struct thumb_mi *thumb_t2(struct thumb *T, const struct cm_insn *i);
uint32_t thumb_label(struct thumb *T);
void thumb_place(struct thumb *T, uint32_t label);
void thumb_b(struct thumb *T, int cond, uint32_t label);
int thumb_mod_imm(uint32_t v);   /* a Thumb-2 modified immediate (ARMv8-M Main) */
void thumb_bl(struct thumb *T, uint32_t sym);
/* rd <- the literal value (or the address of sym plus value). */
void thumb_lit(struct thumb *T, int rd, uint32_t value, uint32_t sym);
/* rd <- v, in the fewest instructions; flags: may set the flags. */
void thumb_imm(struct thumb *T, int rd, uint32_t v, int flags);
void thumb_loop_mark(struct thumb *T, uint32_t head, int64_t trips, int bound);

struct thumb_fn *thumb_part(struct thumb *T, const char *name, int kind);
uint32_t thumb_sym(struct thumb *T, int kind, uint32_t idx);
uint32_t thumb_part_index(struct thumb *T, const struct thumb_fn *fn);
/* What the RV32 backend shares (docs/rv32.md §1): the statics' layout in
 * SRAM, the parameters each function reads, the IR's loops with their
 * trip counts, whether the image keeps a trap word, and whether f is an
 * instance of a generic function. */
void thumb_layout_statics(struct thumb *T);
int thumb_patch_refs(struct thumb *T);
void thumb_params_used(struct thumb *T);
void thumb_ir_loops(struct thumb *T, struct ir_func *f, struct thumb_fn *fn);
int thumb_needs_trap_word(const struct ir_program *ir);
int thumb_is_instance(const struct ir_func *f);

/* ---- thumb_rt.c ------------------------------------------------------------------ */

/* The guards (docs/security.md): the image's region table and its MPU
 * encoding into img (with the layout as it is now: before thumb_link the
 * code in SRAM counts as one granule), and after layout the words of
 * T->guard_word. Returns the number of errors. */
int thumb_guard_table(struct thumb *T);

/* Helpers by id (docs/thumb.md §6.6). */
enum {
	TH_UDIV32, TH_UREM32, TH_DIV32, TH_REM32,
	TH_UDIV64, TH_UREM64, TH_DIV64, TH_REM64,
	TH_MUL64, TH_UMULL, TH_OVF_UMUL32, TH_OVF_SMUL32, TH_OVF_UMUL64, TH_OVF_SMUL64,
	TH_SHL64, TH_SHR64, TH_SAR64, TH_SPIN, TH_MEMCPY, TH_MEMSET,
	TH__COUNT
};
uint32_t thumb_helper(struct thumb *T, int id);
uint32_t thumb_trap_stub(struct thumb *T, int reason);
uint32_t thumb_reset_hook(struct thumb *T);
void thumb_emit_vectors(struct thumb *T, struct thumb_fn *vec);
void thumb_emit_init(struct thumb *T, struct thumb_fn *init);
void thumb_emit_runtime(struct thumb *T);
/* The exact delay of c core cycles, inline into T->cur, its counter in
 * register r. 0, or -1 when c is beyond the longest delay. */
int thumb_emit_delay(struct thumb *T, uint64_t c, int r);

/* ---- thumb_out.c ------------------------------------------------------------------- */

/* Lays the image out (literal pools, branch relaxation), resolves the
 * symbols, encodes and checks every instruction against cm_decode, and
 * fills the records. 0, or -1 after an error. */
int thumb_link(struct thumb *T);

/* ---- thumb_peep.c ------------------------------------------------------------------ */

/* The machine-level clean-up of every function after selection
 * (docs/thumb.md §6.13); not with opt = "speed". */
void thumb_peephole(struct thumb *T);

/* ---- thumb_ra.c -------------------------------------------------------------------- */

/* Does in call a function or a helper (so r0-r3, r12 and lr do not
 * survive it)? */
int thumb_calllike(struct thumb *T, const struct ir_func *f, const struct ir_insn *in);
/* Bytes of a scalar of type t (docs/thumb.md §2). */
uint32_t thumb_scalar_size(const struct type *t);
/* Register preference hooks: the register an IR register would like (-1:
 * none), from its use as a parameter, a call's result or a returned value. */
int thumb_ra_run(struct thumb *T, struct ir_func *f, const int8_t *prefer, arena *tmp,
		 struct thumb_ra *out);

/* ---- the code generator of one function (thumb.c, thumb_sel.c) ------------------- */

struct cg {
	struct thumb *T;
	struct ir_func *f;
	struct thumb_fn *fn;
	struct thumb_ra ra;
	/* The frame, as offsets from SP after the prologue: the outgoing
	 * arguments at 0, the call temporaries, the spills, then the slots. */
	uint32_t outgoing, calltmp, spill_base, frame;
	uint32_t *slot_off;      /* per IR slot */
	uint32_t res_slot;       /* the result slot of an aggregate result in r0, or UINT32_MAX */
	uint32_t *psave;         /* per parameter: SP offset of its save area, or UINT32_MAX */
	uint32_t pos;            /* the position of the IR instruction (thumb_ra) */
	uint32_t freem;          /* low registers free at pos */
	uint32_t taken;          /* scratch handed out for the current IR instruction */
	uint32_t written;        /* registers the body writes */
	uint32_t *uses;          /* per IR register: operands that read it */
	uint8_t *align;          /* per IR register: the known alignment of a reference */
	int sp_adj;              /* bytes a borrow pushed: SP-relative offsets add them */
	int borrowed;            /* the frame record's extra bytes for borrows */
	int is_main, is_isr, no_saves;
	int lr_needed;           /* a BL that returns */
	span sp;
	uint32_t cur_block;
	/* A compare whose result only the cbr right after it reads. */
	int fused, fcond;
	/* An address the next load or store reads through: base register
	 * (or SP) plus off, for the IR register pa_reg (0: none). */
	uint32_t pa_reg;
	int pa_base;             /* a low register, or RSP */
	uint32_t pa_off;
	uint32_t pa_align;
	int check_fused;         /* the add/sub right after a fused check skips its normalisation */
	int skip_next;           /* the next IR instructions emitted with this one: how many */
	uint8_t *skip_block;     /* per IR block: left without code (an io_switch's chain) */
	uint32_t *npred;         /* per IR block: its predecessors (io_switch; NULL until asked) */
	uint32_t *remat;         /* RV32: per IR register, the SRAM address its one definition, a
				  * global, makes, used in place of the register (0: none; docs/rv32.md §6.2) */
	uint8_t *rot;            /* per IR block: a loop header whose test went to its latch */
	uint8_t *join;           /* per IR block: a short-circuit's join, without code (thumb_bool_joins) */
};

/* thumb_sel.c: the blocks left without code because their predecessors
 * branch past them (thumb_bool_joins, docs/thumb.md §6.1), before the body. */
void thumb_bool_joins(struct cg *g);
/* thumb_sel.c: one IR instruction (block b, index i). */
void thumb_gen_insn(struct cg *g, uint32_t b, uint32_t i);
/* The entry: parameters from where they arrive to where they live. */
void thumb_gen_entry(struct cg *g);
/* The known alignment of every reference register (docs/thumb.md §6.2). */
void thumb_alignments(struct cg *g, arena *a);
int thumb_is_signed(const struct type *t);

#endif
