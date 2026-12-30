#ifndef GYR_IR_H
#define GYR_IR_H

#include "resolve.h"
#include "types.h"

#include <stdint.h>
#include <stdio.h>

/* The intermediate representation. The specification is docs/ir.md.
 *
 * A typed three-address code: one struct ir_func per monomorphised
 * function, a list of basic blocks of instructions each. Registers hold
 * scalars and keep one Gyr type for life; the form is phi-free (a loop
 * writes the same register again), not SSA. Aggregates live in slots and
 * statics and are handled by address. Every memory access names its
 * space, every call its destination, and checks are instructions.
 *
 * ir.c holds the builder, the printer and the verifier; ir_lower.c turns
 * the typed AST into IR. Everything is allocated in the IR program's
 * arena, freed by ir_free(). */

#define IR_MAX_INLINE 8
#define IR_MAX_ARGS 64
#define IR_MAX_FUNCS 32768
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
	X(NEXT_VARIANT, "next_variant", 0)          \
	X(SET_TAG, "set_tag", 0)                    \
	X(CALL, "call", 0)                          \
	X(FNADDR, "fnaddr", 0)                      \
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
	X(UNWRAP, "unwrap") X(ASSERT, "assert") X(STALE, "stale") X(STACK, "stack")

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
	X(SLEEP, "cpu_sleep") X(BOOT, "boot") X(BOUND, "bound")  \
	X(UART_TX, "uart_tx") X(RESTART, "restart")                  \
	X(TEST_CASE, "test_case") X(TEST_VERDICT, "test_verdict")      \
	X(LDREX, "ldrex") X(STREX, "strex")                            \
	X(ATOMIC_OR, "atomic_or") X(ATOMIC_AND, "atomic_and")          \
	X(WAKE_BITS, "wake_bits") X(TAKE_READY, "take_ready")          \
	X(TQ_WHEN, "tq_when") X(TQ_SET_WHEN, "tq_set_when")          \
	X(TQ_WHO, "tq_who") X(TQ_SET_WHO, "tq_set_who")              \
	X(MASK, "mask") X(UNMASK, "unmask")                            \
	X(RUN_CODE, "run_code")                                        \
	X(TAKE_LEVEL, "take_level") X(POLL_LEVEL, "poll_level")        \
	X(INSTANCE, "instance") X(POLL_INSTANCE, "poll_instance")      \
	X(PEND_TOP, "pend_top") X(LEVELS_START, "levels_start")        \
	X(TOP, "top") X(MASK_TO, "mask_to") X(UNMASK_TO, "unmask_to")      \
	X(SEV, "sev") X(WFE, "wfe") X(FENCE, "fence")                  \
	X(ROM_U16, "rom_u16") X(ROM_CALL, "rom_call")                  \
	X(CORE_LOAD, "core_load")                                      \
	X(SYSCALL, "syscall") X(IMPORT, "import")                      \
	X(ROOT_CHECK, "root_check") X(EXIT, "exit")                    \
	X(SIMD, "simd") X(CPU, "cpu") X(CALL_PTR, "call_ptr")          \
	X(THREAD_START, "thread_start") X(THREAD_REAP, "thread_reap")  \
	X(THREAD_EXIT, "thread_exit")                                \
	X(AES_ENC, "aes_enc") X(AES_DEC, "aes_dec") X(AES_FEEDBACK, "aes_feedback") \
	X(CRC32C64, "crc32c64") X(FSQRT, "fsqrt") X(REACHABLE, "is_reachable") \
	X(TEST_CASE_WIDE, "test_case_wide") X(DS_GROW, "ds_grow")     \
	X(WASM_SIZE, "memory_size") X(WASM_GROW, "memory_grow")         \
	X(WASM_HEAP, "heap_base") X(WASM_FILL, "memory_fill")          \
	X(WASM_COPY, "memory_copy") X(WASM_MOVE, "wasm_move")          \
	X(POPCNT, "popcnt") X(CLZ, "clz") X(CTZ, "ctz")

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
	uint8_t space;         /* LOAD, STORE, MEMCPY (source), GET_TAG, NEXT_VARIANT,
				* FIELD_RMW */
	uint8_t aux;           /* checks, TRAP: enum ir_trap; INTRINSIC: enum
				* ir_intrinsic; SPAWN: 1 = wait for a slot;
				 * ADDR: 1 = starts a fresh temporary */
	uint32_t dst;          /* result register, or IR_NONE */
	struct type *ty;       /* checks: the checked type; MEMCPY, FILL: the
				* aggregate; bit counts: the operand type */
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
	struct ir_func *callee;    /* CALL, FUTURE, SPAWN; FNADDR: the function whose address */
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
	IRF_INIT = 256,        /* a Cortex-M manifest's fn clock_init(): the startup calls it
				 * before main (docs/thumb.md §3) */
	IRF_RAM = 512,         /* #[ram]: its code runs from SRAM on a part with XIP flash
				 * (docs/thumb.md §15) */
	IRF_CORE = 1024,       /* a core block's function: the entry of that core's program
				 * (docs/cores.md §2); ir_func.core is the core */
	IRF_LAUNCH = 2048,     /* the manifest's fn core_launch(): the startup calls it to
				 * start the other cores (docs/cores.md §6) */
	IRF_SHARED = 4096,     /* core 0's function that every program calls: ir_merge_copies
				 * found core k's copy the same and removed it (docs/cores.md §2) */
	IRF_EXTERN = 8192,     /* an extern "C" function (docs/cabi.md §4): a signature without
				 * a body, C symbol decl->name, called by the C convention */
	IRF_CCALLBACK = 16384, /* a #[c_callback] fn (docs/cabi.md §6): C may call it, by the
				 * address fnaddr gives or by its name, so it is an entry point */
	IRF_EXPORT = 32768,    /* pub extern "C" fn (docs/export.md §1): exported by its name,
				 * a library's entry point; IRF_CCALLBACK too */
	IRF_CLEAF = 65536,     /* #[c_leaf] on an extern "C" fn (docs/cabi.md §7): it calls no
				 * #[c_callback] fn, so its calls add no callback below them */
	IRF_FLASHREF = 131072, /* on a part that reads flash with RAM's loads, it absorbed an
				* instance with a parameter in flash (docs/passes.md §3): it
				* may read any flash constant */
	IRF_RESET = 262144,    /* a Cortex-M manifest's fn system_reset(): the trap handler
				 * and hal.cpu.restart reset the part through it (docs/thumb.md §7) */
	IRF_DISPATCH = 524288, /* a #[dispatch] body (docs/simd.md §8): compiled for feats, reached
				* through its dispatcher's pointer, an entry point never inlined */
	IRF_NOLENW = 1048576,  /* opt = "speed" on a host: a call of it changes no capacity
				* array's length its caller can see (docs/passes.md §5.1),
				* set by opt_speed_run for its passes */
	IRF_NOINLINE = 2097152, /* #[noinline] (docs/passes.md §9): a call of it is never
				 * replaced by its body (a shader's kernel, docs/shader.md §15) */
};

struct ir_func {
	const char *name;      /* sum<u8>, first[flash], crc16.compute */
	struct decl *decl;
	struct node *fn;
	struct type **targs;   /* type arguments (generic parameters in order) */
	uint32_t ntargs;
	uint8_t *spaces;       /* enum ir_space of each space-generic parameter */
	uint32_t nspaces;
	uint64_t *dskey;       /* per parameter a push reaches through (docs/stacks.md
				* §7): its stack | the max it checks << 8 */
	uint32_t ndskey;
	struct type *ret;      /* the Gyr result type */
	uint32_t nparams;      /* registers 0 .. nparams-1 are the parameters */
	uint8_t *byval;        /* per parameter: an aggregate passed by address */
	int sret;              /* register 0 is the address of the result */
	uint32_t flags;        /* IRF_* */
	const char *vector;    /* #[isr(VECTOR)] */
	uint32_t pool;         /* #[pool(N)], 0 if none */
	uint32_t dynstack;     /* #[pool(dynamic, stack = …)]: its data stack + 1, 0 if none */
	/* The executor (docs/exec.md §15): of an async fn, the one its tasks run
	 * on, #[executor(priority = …)] (0 thread mode, 1 high, 2 mid); of
	 * exec.full's run_high or run_mid, which pass_reach binds to the
	 * manifest's EXECUTORS vector, the one it runs (1, 2); else 0. */
	uint8_t exec;
	/* The program (core) it belongs to (docs/cores.md §2): 0 for fn main's,
	 * k for the block of core k, set when the programs are linked. */
	uint8_t core;
	/* The thread program it belongs to (docs/threads.md §2): 0, or K for
	 * p->threads[K - 1]'s, set when the programs are linked. */
	uint8_t thread;
	/* IRF_EXTERN: the stack its calls may use, #[stack_bound(N)], or 0 for
	 * [c] stack_bound's (docs/cabi.md §7). */
	uint32_t c_stack;
	/* IRF_EXTERN: the C symbol #[link_name("…")] names (docs/cabi.md §4.1),
	 * or NULL: the decl's own name. */
	const char *csym;
	/* IRF_EXTERN: #[link("NAME")], the library of [c] shared it is
	 * imported from (docs/cabi.md §1.1), else NULL; and the file the host
	 * resolved for it (a Windows image's DLL, docs/windows.md §2.1) */
	const char *c_lib;
	const char *c_dll;
	/* The CPU features its body is compiled for beyond the program's
	 * baseline (docs/simd.md §5.1, a mask of its arch's bits): a #[dispatch]
	 * body's feature, else 0. */
	uint32_t feats;
	struct ir_reg *regs;
	uint32_t nregs, capregs;
	struct ir_slot *slots;
	uint32_t nslots, capslots;
	struct ir_block *blocks;
	uint32_t nblocks, capblocks;
	uint32_t nawait;       /* await points */
	span sp;
	/* An instance: the call that first asked for it and the function that
	 * call is in (NULL for an entry), so that a diagnostic in a generic
	 * body can name the caller's line. */
	span inst_at;
	struct ir_func *inst_from;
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
	uint8_t thread;        /* a thread program's own: in its block, through the TLS base (docs/threads.md §4) */
	uint8_t align;         /* flash: start at a multiple of it (a program's Image holds code, docs/program.md §17) */
	/* docs/power.md §4: the region of MEMORY it lives in (1 + its index; 0:
	 * the statics' own), its fixed address there (0: the backend places
	 * it), and whether another image initialises it (a loaded core's view
	 * of a shared static); a loaded core's image as a flash constant (blob) */
	uint8_t region, ext;
	uint32_t addr;
	const uint8_t *blob;
	uint32_t blob_len;
	struct cval *init;     /* NULL: zero-filled */
	struct ir_ref *refs;   /* what init's references refer to (a static of its own each) */
	uint32_t nrefs;
	span sp;
	uint32_t id;           /* creation order in the program */
};

/* The flash static that holds what a reference in s's initial value
 * refers to (target: the value, references followed), or NULL. */
struct ir_static *ir_ref_static(const struct ir_static *s, const struct cval *target);

/* A reference in a static's initial value (static NAMES: [&[u8]; 3] =
 * ["a", "b", "c"]): the value it refers to, a cell of the initial value
 * after its references are followed (thumb.c's cderef), and the flash
 * static that holds it, whose address the backend writes there. */
struct ir_ref {
	const struct cval *target;
	struct ir_static *s;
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
	/* #[pool(dynamic, stack = …)] (docs/stacks.md §11.1): its data stack + 1
	 * (0: none), the bytes of an instance there; slots is the capacity,
	 * first the waker of them all, st NULL. */
	uint32_t dynstack, isize;
	uint8_t exec;          /* its executor (docs/exec.md §15): 0 thread mode, 1 high, 2 mid */
};

/* pass_inline (docs/passes.md §9): a function inlined at every call and
 * removed, and the kept functions its body went into (sorted). */
struct ir_inlined {
	const char *name;
	const struct ir_func *fn;  /* the removed function (its merged list) */
	const char **into;
	uint32_t ninto;
};

#define IR_MAX_DS 64   /* data stacks: DS_MAX_STACKS (stacks.h) */

struct ir_program {
	arena a;
	struct program *p;
	/* The core whose program this is (docs/cores.md §2): 0, fn main's; k, the
	 * block of core k, which pass_reach roots alone. */
	uint8_t core;
	/* The thread program this is (docs/threads.md §2): 0, or K, the
	 * program of p->threads[K - 1], which pass_reach roots alone. */
	uint8_t thread;
	/* After the link: each thread program's entry, the function its
	 * threads start in (the thread fn, or its exec.full.run), and its data
	 * stacks' region and tops, which are its block's (NULL: none). */
	struct ir_func *thread_entry[1 + THREADS_MAX_PROGS];
	struct ir_static *tds_region[1 + THREADS_MAX_PROGS];
	struct ir_static *tds_top[1 + THREADS_MAX_PROGS][IR_MAX_DS];
	uint32_t nthreads;
	struct ir_func **funcs;
	uint32_t nfuncs, capfuncs;
	struct decl **queries;  /* IRI_REACHABLE: indexed by in.k, no call edge */
	uint32_t nqueries, capqueries;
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
	/* Data stacks (docs/stacks.md §7): the region and each stack's top
	 * (a u16 offset into it), made on first use; a stack's base and share
	 * in the region. ds_top[k] is NULL for a stack no lowered code uses. */
	struct ir_static *ds_region, *ds_top[IR_MAX_DS];
	uint64_t ds_base[IR_MAX_DS], ds_share[IR_MAX_DS];
	uint32_t nds;
	/* The core programs ir_link moved into this one (docs/cores.md §2), freed
	 * with it. */
	struct ir_program *linked;
	/* a loaded core's program (docs/cores.md §11): not linked, its own image */
	struct ir_program *loaded[4];
	/* The stage simd (docs/simd.md §5.5): its splits and fallbacks, a line
	 * each, for gyr size --why and -v. */
	struct ir_simd_note *simd_notes;
	uint32_t nsimd_notes, capsimd_notes;
	/* gyr prof (docs/prof.md §5): main's task pointer, which the async
	 * lowering stores around each poll of a profiling image; NULL else. */
	struct ir_static *prof_task;
};

struct ir_simd_note {
	const char *fn;        /* the function's IR name */
	const char *text;      /* "simd<u8, 32> is 2 x simd<u8, 16> (...)" */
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
/* The instance of fn whose space-generic parameters have the spaces of
 * like's (a function of the same signature: an accelerated trait's
 * engine standing in for its software, docs/accel.md §2.4), its signature
 * made; NULL as ir_lower_entry, or when the counts differ. */
struct ir_func *ir_lower_like(struct ir_program *ir, struct decl *fn, const struct ir_func *like);
int ir_lower_body(struct ir_program *ir, struct ir_func *g);

/* Editor checks on a clean program. The caller has rechecked fresh_fn
 * and excluded edits visible to comptime, roots and stack inference.
 * The first accepts runtime literal edits, the second a pure scalar
 * leaf expression. Return 0 to repeat the whole check. Neither retains
 * the temporary IR or lowers any callee's body. */
int ir_relower_fn(struct program *p, struct node *old_fn, struct node *fresh_fn);
int ir_relower_leaf(struct program *p, struct node *fresh_fn);

/* The closer fn (docs/async.md §7: `close` or `release` of a struct's
 * module, one parameter) for a value of type t, which may be an instance
 * of a generic struct: fn's type arguments unified from t, the instance
 * lowered, its callees' signatures made. NULL if it cannot be. */
struct ir_func *ir_lower_closer(struct ir_program *ir, struct decl *fn, struct type *t);

/* Does the function node get an IR function of its own (§5): not
 * generic, with a body, no fn or type parameter, not a type function? */
int ir_lowered_alone(const struct node *fn);
/* Is d the standard library's from_bytes, whose body lowering makes per
 * type (docs/bytes.md §2)? */
int ir_is_from_bytes(const struct decl *d);
/* Rewrites every next_variant into what it stands for (docs/enums.md §8):
 * what both backends run first. */
void ir_select_variants(struct ir_program *ir);

/* ---- ir.c: builder ----------------------------------------------------------- */

struct ir_program *ir_new(struct program *p);
void ir_free(struct ir_program *ir);

/* Links the program of core k (pass_reach rooted it at the core's block, every
 * stage ran) into ir, core 0's (docs/cores.md §2): its functions, named
 * coreK.NAME (its block keeps core.K), each with core = k; its statics, but
 * one of a declaration ir has too (shared, immutable: the same), and the data
 * stacks' region and tops, which are the one region's; its checks, machines and
 * inlined functions. k is freed with ir. */
void ir_link(struct ir_program *ir, struct ir_program *k);
/* After every link: each function of a core program whose body is the same
 * as core 0's instance of it (calling the same, or copies found the same,
 * and touching the same statics, so none of a program's own) is dropped,
 * its calls going to core 0's, flagged IRF_SHARED (docs/cores.md §2).
 * Returns how many it dropped. */
uint32_t ir_merge_copies(struct ir_program *ir);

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
/* Lower a growing array or its reference to the target's capped IR view. */
struct type *ir_gview(struct type *t);
int ir_space_of(const char *name);   /* "flash" -> IRS_FLASH; NULL -> IRS_NONE */
const char *ir_trap_name(int reason);
const char *ir_intrinsic_name(int id);
/* The scale of a unit intrinsic's method ("unit.us": 1000, a Duration
 * being nanoseconds; "unit.khz": 1000, a Frequency hertz); 1 when unknown. */
int64_t ir_unit_scale(const char *name);
/* Is t a scalar (a register value) in the IR? */
int ir_is_scalar(const struct type *t);
/* Layout shared by host instruction selectors. t is the pointee of
 * the first operand of a field, payload or tag instruction. */
int ir_is_niche(const struct type *t);
uint32_t ir_field_offset(struct type *t, const struct ir_insn *in);
uint32_t ir_tag_size(struct type *t);
/* Do a and b have the same machine representation (docs/ir.md §6):
 * integers of one width and byte order whatever their sign, references
 * of one space to the same representation, and so on? */
int ir_same_rep(const struct type *a, const struct type *b);
/* The same, where a flash reference is a ram one: a part that reads flash
 * with RAM's loads (docs/passes.md §3). */
int ir_same_rep_mapped(const struct type *a, const struct type *b);
/* Does the program's part read flash with RAM's loads: a bus part (Cortex-M,
 * RISC-V) or a host, where a literal is in read-only data? A flash
 * reference may then stand where a shared ram one is taken. */
int ir_flash_is_ram(const struct program *p);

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

/* An extern function's C symbol: its #[link_name], else its decl's name
 * (docs/cabi.md §4.1). */
static inline const char *ir_csym(const struct ir_func *f)
{
	return f->csym ? f->csym : f->decl && f->decl->name ? f->decl->name : f->name;
}

#endif
