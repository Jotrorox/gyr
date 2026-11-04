#ifndef MOTE_IR_H
#define MOTE_IR_H

#include "resolve.h"
#include "types.h"

#include <stdint.h>
#include <stdio.h>

/* The intermediate representation. The specification is docs/ir.md.
 *
 * A typed three-address code: one struct ir_func per monomorphised
 * function, a list of basic blocks of instructions each. Registers hold
 * scalars and keep one Mote type for life; the form is phi-free (a loop
 * writes the same register again), not SSA. Aggregates live in slots and
 * statics and are handled by address. Every memory access names its
 * space, every call its destination, and checks are instructions.
 *
 * ir.c holds the builder, the printer and the verifier; ir_lower.c turns
 * the typed AST into IR. Everything is allocated in the IR program's
 * arena, freed by ir_free(). */

#define IR_MAX_INLINE 8
#define IR_MAX_ARGS 64
#define IR_MAX_FUNCS 4096
#define IR_MAX_REGS 65536
#define IR_MAX_BLOCKS 65536

#define IR_NONE UINT32_MAX   /* no register, no block */

enum ir_space {
	IRS_NONE,
	IRS_RAM,
	IRS_FLASH,
	IRS_EEPROM,
	IRS_MAPPED,
	IRS_IO,
};

/* X(NAME, "dump name", flags) */
#define IR_TERM 1u     /* ends a block */
#define IR_BIN 2u      /* binary arithmetic: dst = a op b, all of one type */
#define IR_CMP 4u      /* comparison: bool = a op b */
#define IR_CHECK 8u    /* traps when its condition fails; carries a span */
#define IR_ASYNC 16u   /* pre-lowering async form (task 13 removes it) */

#define IR_OPS(X)                                   \
	X(COPY, "copy", 0)                          \
	X(ADD, "add", IR_BIN)                       \
	X(SUB, "sub", IR_BIN)                       \
	X(MUL, "mul", IR_BIN)                       \
	X(DIV, "div", IR_BIN)                       \
	X(REM, "rem", IR_BIN)                       \
	X(AND, "and", IR_BIN)                       \
	X(OR, "or", IR_BIN)                         \
	X(XOR, "xor", IR_BIN)                       \
	X(SHL, "shl", 0)                            \
	X(SHR, "shr", 0)                            \
	X(NEG, "neg", 0)                            \
	X(NOT, "not", 0)                            \
	X(EQ, "eq", IR_CMP)                         \
	X(NE, "ne", IR_CMP)                         \
	X(LT, "lt", IR_CMP)                         \
	X(LE, "le", IR_CMP)                         \
	X(GT, "gt", IR_CMP)                         \
	X(GE, "ge", IR_CMP)                         \
	X(CAST, "cast", 0)                          \
	X(OVF_ADD, "ovf_add", 0)                    \
	X(OVF_SUB, "ovf_sub", 0)                    \
	X(OVF_MUL, "ovf_mul", 0)                    \
	X(ADDR, "addr", 0)                          \
	X(GLOBAL, "global", 0)                      \
	X(FIELD, "field", 0)                        \
	X(ELEM, "elem", 0)                          \
	X(PAYLOAD, "payload", 0)                    \
	X(LOAD, "load", 0)                          \
	X(STORE, "store", 0)                        \
	X(MEMCPY, "memcpy", 0)                      \
	X(FILL, "fill", 0)                          \
	X(LEN, "len", 0)                            \
	X(SET_LEN, "set_len", 0)                    \
	X(MKSLICE, "mkslice", 0)                    \
	X(GET_TAG, "get_tag", 0)                    \
	X(SET_TAG, "set_tag", 0)                    \
	X(CALL, "call", 0)                          \
	X(INTRINSIC, "intrinsic", 0)                \
	X(CHECK_ADD, "check_add", IR_CHECK)         \
	X(CHECK_SUB, "check_sub", IR_CHECK)         \
	X(CHECK_MUL, "check_mul", IR_CHECK)         \
	X(CHECK_DIV, "check_div", IR_CHECK)         \
	X(CHECK_NEG, "check_neg", IR_CHECK)         \
	X(CHECK_SHIFT, "check_shift", IR_CHECK)     \
	X(CHECK_LT, "check_lt", IR_CHECK)           \
	X(CHECK_LE, "check_le", IR_CHECK)           \
	X(FIELD_RMW, "field_rmw", 0)                \
	X(ISR_ENTER, "isr_enter", 0)                \
	X(FUTURE, "future", IR_ASYNC)               \
	X(AWAIT_TAKE, "await_take", IR_ASYNC)       \
	X(SPAWN, "spawn", IR_ASYNC)                 \
	X(CANCEL, "cancel", IR_ASYNC)               \
	X(BR, "br", IR_TERM)                        \
	X(CBR, "cbr", IR_TERM)                      \
	X(RET, "ret", IR_TERM)                      \
	X(TRAP, "trap", IR_TERM)                    \
	X(ISR_EXIT, "isr_exit", IR_TERM)            \
	X(AWAIT_POINT, "await_point", IR_TERM | IR_ASYNC) \
	X(SELECT, "select", IR_TERM | IR_ASYNC)

enum ir_op {
#define X(name, s, f) IR_##name,
	IR_OPS(X)
#undef X
	IR__COUNT
};

/* Why a check or trap fires; stored in ir_insn.aux. */
#define IR_TRAPS(X) \
	X(OVERFLOW, "overflow") X(DIV_ZERO, "div_zero") X(SHIFT, "shift") \
	X(BOUNDS, "bounds") X(UNREACHABLE, "unreachable") X(CANCELLED, "cancelled") \
	X(UNWRAP, "unwrap")

enum ir_trap {
#define X(name, s) IRT_##name,
	IR_TRAPS(X)
#undef X
	IRT__COUNT
};

/* Intrinsics the backend expands; stored in ir_insn.aux. */
#define IR_INTRINSICS(X)                                              \
	X(ATOMIC_LOAD, "atomic_load") X(ATOMIC_STORE, "atomic_store")  \
	X(ATOMIC_ADD, "atomic_add") X(ATOMIC_SUB, "atomic_sub")        \
	X(FITS, "fits") X(UNIT, "unit") X(AS_STR, "as_str")            \
	X(BLOCK, "block") X(WAIT, "wait") X(SPIN, "spin")                \
	X(ATOMIC_SWAP, "atomic_swap") X(PENDING, "pending")              \
	X(SLOTS, "slots") X(POLL, "poll") X(CLI, "cli") X(SEI, "sei")    \
	X(SLEEP, "cpu_sleep") X(BOOT, "boot") X(BOUND, "bound")

enum ir_intrinsic {
#define X(name, s) IRI_##name,
	IR_INTRINSICS(X)
#undef X
	IRI__COUNT
};

enum { IRO_REG = 1, IRO_IMM = 2 };

struct ir_opnd {
	uint8_t kind;      /* IRO_REG or IRO_IMM */
	uint32_t reg;
	int64_t imm;       /* the bits; bool: 0 or 1 */
};

struct ir_func;
struct ir_static;

struct ir_insn {
	uint16_t op;           /* enum ir_op */
	uint8_t space;         /* LOAD, STORE, MEMCPY (source), GET_TAG, FIELD_RMW */
	uint8_t aux;           /* checks, TRAP: enum ir_trap; INTRINSIC: enum
				* ir_intrinsic; SPAWN: 1 = wait for a slot */
	uint32_t dst;          /* result register, or IR_NONE */
	struct type *ty;       /* checks: the checked type; MEMCPY, FILL: the
				* aggregate; others: unused (the dst's type) */
	uint32_t n;            /* operands */
	struct ir_opnd *a;
	uint32_t k;            /* ADDR: slot; FIELD: field index; PAYLOAD:
				* variant; SET_TAG: tag; SPAWN: site;
				* AWAIT_POINT: index; FIELD_RMW: shift */
	uint32_t j;            /* PAYLOAD: field; FIELD_RMW: width */
	uint32_t mask, keep;   /* FIELD_RMW */
	uint32_t sret;         /* CALL, AWAIT_TAKE: destination address
				* register of an aggregate result, or IR_NONE */
	uint32_t *succ;        /* terminators: successor blocks */
	uint32_t nsucc;
	struct ir_func *callee;    /* CALL, FUTURE, SPAWN */
	struct ir_static *glob;    /* GLOBAL */
	const char *name;      /* LOAD/STORE/FIELD_RMW io: the register;
				* FIELD, PAYLOAD: the field or variant;
				* INTRINSIC: a suffix (fits.u8, unit.ms) */
	span sp;
};

struct ir_block {
	struct ir_insn *ins;
	uint32_t n, cap;
};

struct ir_reg {
	struct type *ty;
	const char *name;      /* the local or parameter it holds, or NULL */
};

struct ir_slot {
	struct type *ty;
	const char *name;      /* the local it holds, or NULL for a temporary */
	struct decl *decl;     /* the local or parameter it holds, or NULL */
};

enum {
	IRF_ASYNC = 1,
	IRF_ISR = 2,
	IRF_MAIN = 4,          /* fn main in the root module: an entry point */
	IRF_CHECKFREE = 8,
	IRF_LOWERED = 16,      /* the body is built */
	IRF_FAILED = 32,       /* lowering reported an error */
	IRF_START = 64,        /* exec.micro.run: what the reset runs when main is async
				* (docs/exec.md §1) */
	IRF_TRAP = 128,        /* #[trap] fn on_trap(t: Trap): the trap handler calls it */
};

struct ir_func {
	const char *name;      /* sum<u8>, first[flash], crc16.compute */
	struct decl *decl;
	struct node *fn;
	struct type **targs;   /* type arguments (generic parameters in order) */
	uint32_t ntargs;
	uint8_t *spaces;       /* enum ir_space of each space-generic parameter */
	uint32_t nspaces;
	struct type *ret;      /* the Mote result type */
	uint32_t nparams;      /* registers 0 .. nparams-1 are the parameters */
	uint8_t *byval;        /* per parameter: an aggregate passed by address */
	int sret;              /* register 0 is the address of the result */
	uint32_t flags;        /* IRF_* */
	const char *vector;    /* #[isr(VECTOR)] */
	uint32_t pool;         /* #[pool(N)], 0 if none */
	struct ir_reg *regs;
	uint32_t nregs, capregs;
	struct ir_slot *slots;
	uint32_t nslots, capslots;
	struct ir_block *blocks;
	uint32_t nblocks, capblocks;
	uint32_t nawait;       /* await points */
	span sp;
	/* Task 12 (docs/passes.md). */
	uint32_t size;         /* pass_mono: the size estimate (IR instructions) */
	const char **merged;   /* pass_mono: the instances merged into this one */
	uint32_t nmerged;
	uint32_t mark;         /* scratch for a pass; meaningless between passes */
};

struct ir_static {
	const char *name;      /* module-qualified outside the root module */
	struct decl *decl;     /* NULL for string literals */
	struct type *ty;
	uint8_t space;         /* enum ir_space */
	uint8_t var;           /* static var */
	uint8_t shared;        /* static shared */
	struct cval *init;     /* NULL: zero-filled */
	span sp;
	uint32_t id;           /* creation order in the program */
};

/* A vector an #[isr] binds (pass_reach). */
struct ir_vector {
	const char *name;      /* TIMER0_OVF */
	int number;            /* in the device's VECTORS; -1 without a device */
	struct ir_func *fn;
};

/* A check pass_checks could not prove (docs/passes.md §5). */
struct ir_check {
	struct ir_func *f;
	uint16_t op;           /* IR_CHECK_* */
	uint8_t reason;        /* enum ir_trap */
	span sp;
	const char *why;       /* the reason, naming the expression and intervals */
};

/* Task 13 (docs/async.md): the state struct of a machine, field by
 * field, and the task table. */
enum {
	IRSF_TAG,              /* the tag byte, offset 0 */
	IRSF_RET,              /* the result */
	IRSF_PARAM,            /* a parameter held in the state */
	IRSF_REG,              /* a register live across a suspension point */
	IRSF_SLOT,             /* a slot that lives in the state */
	IRSF_NESTED,           /* the state of an awaited machine */
	IRSF_FLAG,             /* the flag address of an Atomic<bool>.wait() */
};

struct ir_state;

struct ir_state_field {
	const char *name;
	struct type *ty;
	uint32_t off;          /* byte offset in the state */
	uint8_t kind;          /* IRSF_* */
	struct ir_state *nested;   /* IRSF_NESTED: the awaited machine */
};

/* One machine: an async function instance after pass_async. */
struct ir_state {
	const char *name;      /* the async function's IR name */
	struct type *ty;       /* the state struct: a tuple type with a name */
	uint32_t size;         /* bytes */
	struct ir_state_field *f;
	uint32_t nf;
	uint32_t npoints;      /* suspension points */
	struct ir_func *poll;  /* F.poll(s) -> bool */
	struct ir_func *cancel;    /* F.cancel(s), or NULL if nothing cancels it */
};

/* A task: a spawned machine or async fn main, with its static slots. */
struct ir_task {
	struct ir_state *m;
	uint32_t slots;        /* static instances of its state */
	uint32_t first;        /* global index of its first slot */
	struct ir_static *st;  /* static var @F.slots: [F.state; slots] */
	int main;              /* async fn main: task 0, slot 0 */
};

/* pass_inline (docs/passes.md §9): a function inlined at every call and
 * removed, and the kept functions its body went into (sorted). */
struct ir_inlined {
	const char *name;
	const struct ir_func *fn;  /* the removed function (its merged list) */
	const char **into;
	uint32_t ninto;
};

struct ir_program {
	arena a;
	struct program *p;
	struct ir_func **funcs;
	uint32_t nfuncs, capfuncs;
	struct ir_static **statics;
	uint32_t nstatics, capstatics;
	uint32_t nsites;       /* spawn sites */
	uint32_t nstrings;     /* string literal statics */
	uint32_t nstatic_ids;  /* statics ever made (ir_static.id) */
	const char *stage;     /* the last stage that ran: "lower", "reach", ... */
	struct lower *L;       /* ir_lower.c's state, for ir_lower_fn() */
	/* Task 12 (docs/passes.md). */
	FILE *log;             /* -v: where the passes report; NULL: quiet */
	struct ir_func **entries;  /* pass_reach: the entry points, in order */
	uint32_t nentries;
	int library;           /* no fn main: the root module's functions are entries */
	struct ir_vector *vectors; /* pass_reach: bound vectors, by number */
	uint32_t nvectors;
	struct ir_check *checks;   /* pass_checks: the checks that remain */
	uint32_t nchecks, capchecks;
	/* Task 13 (docs/async.md). */
	int async_lowered;     /* pass_async ran: no async instruction remains */
	struct ir_state **states;  /* the machines, in program order */
	uint32_t nstates;
	struct ir_task *tasks;     /* the task table: async main first */
	uint32_t ntasks;
	/* pass_inline (docs/passes.md §9). */
	struct ir_inlined *inlined;    /* the functions it removed */
	uint32_t ninlined;
};

/* ---- ir_lower.c ------------------------------------------------------------ */

/* Lowers the program the front end accepted (types, roots, comptime and
 * manifest reported nothing): every non-generic function with a body,
 * and every instance the lowered calls reach. Errors (constructs the
 * Phase 1 IR does not support) go through diag. Returns the program;
 * check diag_error_count(). */
struct ir_program *ir_lower(struct program *p);

/* The instance of fn with the given type arguments (and all-ram spaces),
 * lowered now if it was not yet, with every instance it reaches (and so
 * every pending function of the program). NULL if it cannot be lowered.
 * The passes use ir_lower_entry and ir_lower_body below instead. */
struct ir_func *ir_lower_fn(struct ir_program *ir, struct decl *fn, struct type **targs,
			    uint32_t n);

/* Lowering on demand (docs/passes.md §1). ir_lower_start makes an empty
 * program: nothing is lowered until a pass asks. ir_lower_entry makes the
 * all-ram instance of fn with its signature, not its body (NULL if fn
 * gets no IR function of its own or its signature is not supported,
 * which is reported). ir_lower_body lowers g's body if it is not lowered
 * yet; a call in it makes its callee's signature, nothing more. Returns
 * 0, or -1 if lowering g reported an error. */
struct ir_program *ir_lower_start(struct program *p);
struct ir_func *ir_lower_entry(struct ir_program *ir, struct decl *fn);
int ir_lower_body(struct ir_program *ir, struct ir_func *g);

/* Does the function node get an IR function of its own (§5): not
 * generic, with a body, no fn or type parameter, not a type function? */
int ir_lowered_alone(const struct node *fn);
/* Is d the standard library's from_bytes, whose body lowering makes per
 * type (docs/bytes.md §2)? */
int ir_is_from_bytes(const struct decl *d);

/* ---- ir.c: builder ----------------------------------------------------------- */

struct ir_program *ir_new(struct program *p);
void ir_free(struct ir_program *ir);

struct ir_func *ir_func_new(struct ir_program *ir, const char *name);
uint32_t ir_reg_new(struct ir_program *ir, struct ir_func *f, struct type *ty, const char *name);
uint32_t ir_slot_new(struct ir_program *ir, struct ir_func *f, struct type *ty, const char *name);
uint32_t ir_block_new(struct ir_program *ir, struct ir_func *f);
/* Appends a copy of in (its operand and successor arrays are copied too)
 * to block b; returns the copy. */
struct ir_insn *ir_append(struct ir_program *ir, struct ir_func *f, uint32_t b,
			  const struct ir_insn *in);
struct ir_static *ir_static_new(struct ir_program *ir, const char *name, struct type *ty,
				int space);

/* Joins a block to its predecessor when that is its only one and ends in
 * a br to it, drops blocks no path from the entry reaches, and numbers the
 * rest in reverse postorder (a branch's arms in order, a loop's body
 * before its exit). */
void ir_prune(struct ir_program *ir, struct ir_func *f);

/* ---- ir.c: queries ------------------------------------------------------------ */

const char *ir_op_name(int op);
unsigned ir_op_flags(int op);
const char *ir_space_name(int space);
int ir_space_of(const char *name);   /* "flash" -> IRS_FLASH; NULL -> IRS_NONE */
const char *ir_trap_name(int reason);
const char *ir_intrinsic_name(int id);
/* Is t a scalar (a register value) in the IR? */
int ir_is_scalar(const struct type *t);
/* Do a and b have the same machine representation (docs/ir.md §6):
 * integers of one width and byte order whatever their sign, references
 * of one space to the same representation, and so on? */
int ir_same_rep(const struct type *a, const struct type *b);

/* ---- ir.c: printer and verifier ----------------------------------------------- */

/* The instruction as the dump prints it, without indentation. */
const char *ir_insn_str(const struct ir_func *f, const struct ir_insn *in, char *buf,
			size_t n);
void ir_print_func(FILE *out, const struct ir_func *f);
void ir_print(FILE *out, const struct ir_program *ir);

/* Checks f (or every function, f == NULL) against docs/ir.md §6. Returns
 * 0, or -1 with the first violation in msg, naming the function, block
 * and instruction. */
int ir_verify(const struct ir_program *ir, const struct ir_func *f, char *msg, size_t n);

#endif
