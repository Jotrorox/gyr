#ifndef GYR_X64_IMPL_H
#define GYR_X64_IMPL_H

/* Internal definitions shared by the x86-64 backend's modules (Phase 4,
 * task 69; the spec is docs/x64.md): x64.c, x64_ra.c, x64_sel.c,
 * x64_simd.c, x64_rt.c and x64_out.c. The backend mirrors the AArch64
 * one (a64_impl.h): the same value classes, frame layout from rsp up,
 * the same runtime helpers, and the image it makes is the same struct
 * a64_image the driver reads (docs/host.md §10). */

#include "a64.h"
#include "x64.h"
#include "x64_enc.h"

#include <stdint.h>

/* Scratch registers, never allocated: rax, rcx and rdx are the fixed
 * operands of div, the shifts by a register, the returns and the system
 * call's number, so the allocator keeps them for the selection (docs/x64.md
 * §4); r10 and r11 are the other two. */
#define X64_SCR0  X64_RAX
#define X64_SCR1  X64_RCX
#define X64_SCR2  X64_RDX
#define X64_SCR3  X64_R11
#define X64_SCR4  X64_R10
#define X64_FSCR0 X64_XMM14
#define X64_FSCR1 X64_XMM15
#define X64_FSCR2 X64_XMM13

#define X64_BIT(r) (1u << (r))

/* Does a function keep rbp as its frame pointer (push rbp; mov rbp, rsp)?
 * Only where something walks or reads the frame chain: gyr prof's sampler
 * (docs/prof.md §2) and the DWARF of --debug (docs/debug.md §14). Elsewhere
 * rbp is a callee-saved register the allocator hands out (docs/x64.md §4). */
#define X64_KEEPS_FP(C) (((C)->flags & (HOST_OPT_PROF | HOST_OPT_DEBUG)) != 0)
/* The callee-saved GPRs as a mask, rbp among them when it is no frame pointer */
#define X64_CALLEE_MASK(C) (X64_BIT(X64_RBX) | X64_BIT(X64_R12) | X64_BIT(X64_R13) | X64_BIT(X64_R14) | \
			    X64_BIT(X64_R15) | (X64_KEEPS_FP(C) ? 0u : X64_BIT(X64_RBP)))

/* Linux x86-64 system call numbers (arch/x86/entry/syscalls/syscall_64.tbl). */
#define X64_SYS_READ          0u
#define X64_SYS_WRITE         1u
#define X64_SYS_MMAP          9u
#define X64_SYS_MPROTECT      10u
#define X64_SYS_MUNMAP        11u
#define X64_SYS_RT_SIGACTION  13u
#define X64_SYS_RT_SIGPROCMASK 14u
#define X64_SYS_RT_SIGRETURN  15u
#define X64_SYS_MINCORE       27u
#define X64_SYS_EXIT          60u
#define X64_SYS_SIGALTSTACK   131u
#define X64_SYS_ARCH_PRCTL    158u
#define X64_SYS_FUTEX         202u
#define X64_SYS_EXIT_GROUP    231u
#define X64_SYS_CLONE         56u
#define X64_SYS_CLONE3        435u
#define X64_ARCH_SET_FS       0x1002u

/* Threads (docs/threads.md §4, §7): the block layout of a64_impl.h, and
 * at X64_TB_SELF the block's own address, which fs:[X64_TB_SELF] reads (0
 * in main's thread's small block). */
#define X64_TB_SLOT            0u
#define X64_TB_DS              8u
#define X64_TB_DS_LEN          16u
#define X64_TB_GUARD           24u
#define X64_TB_LOW             32u
#define X64_TB_TOP             40u
#define X64_TB_ENTRY           48u
#define X64_TB_PROG            56u
#define X64_TB_SELF            64u
#define X64_TB_PTHREAD_SP      X64_TB_SELF  /* in a pthread, the saved native stack replaces SELF */
#define X64_TLS_BLOCK          (-8) /* one local-exec TLS word below the thread pointer */
#define X64_PTHREAD_LIB        "libpthread.so.0"
#define X64_THREAD_HEADER      72u
#define X64_THREAD_RT_STACK    1088u
#define X64_MAX_THREADS        16u

#define X64_TRAP_EXIT_BASE     128u
#define X64_STACK_DEFAULT      (8u << 20)
#define X64_STACK_MARGIN       256u
#define X64_STACK_GUARD        (64u << 10)
#define X64_RT_IMPORT_STACK    1024u
#define X64_ALTSTACK_SIZE      65536u
#define X64_MINCORE_PAGES      4096u
#define X64_SIGFRAME_STACK     (16u << 10)
#define X64_UW_MAX             16u   /* a prologue's unwind operations (push rbp, the frame, saves) */
#define X64_WIN_PROBE          4080u /* a frame this large probes its pages on Windows (x64.c) */

/* Value register classes (as a64_rclass). */
enum x64_rclass {
	X64C_NONE = 0,
	X64C_GPR  = 1, /* one GPR: integers, bool, pointers, thin references */
	X64C_PAIR = 2, /* two GPRs: r[0] the pointer, r[1] the length (&[T], Str) */
	X64C_F32  = 3,
	X64C_F64  = 4,
	X64C_V128 = 5, /* a vector in an XMM register (docs/simd.md §7) */
	X64C_V256 = 6, /* a vector in a YMM register (AVX2 bodies) */
};

enum x64_loc_kind {
	X64L_NONE  = 0,
	X64L_REG   = 1,
	X64L_STACK = 2,
	X64L_FRAME = 3, /* the address of slot `off`: no register, rematerialised (§4) */
};

struct x64_loc {
	uint8_t kind;
	uint8_t cls;
	uint8_t r[2];
	uint32_t off;   /* from the spill area's base when kind == X64L_STACK, the slot when X64L_FRAME */
	int32_t disp;   /* X64L_FRAME: the bytes into the slot */
};

/* A spilled value kept in registers through a loop (§4): r[1] a pair's second */
struct x64_promo {
	uint32_t reg;       /* IR_NONE: a constant, imm */
	uint8_t r[2];
	int64_t imm;
};

/* Byte loads combined into one (§5): from [base + idx + disp], width bytes */
struct x64_comb {
	uint32_t base, idx;   /* idx IR_NONE: none */
	int32_t disp;
	uint8_t width;        /* 0: an address forwarded to its access */
	uint8_t bswap;        /* big-endian: the load or the stored value byte-swapped */
	uint32_t val;         /* combined stores: the value whose bytes they store (else IR_NONE) */
};

/* An edge out of a loop that is a hole in some values' intervals: their
 * registers loaded back from their slots on the way (§4) */
struct x64_pad {
	uint32_t from, to;
	uint32_t lbl;       /* set by the selection */
	uint32_t r0, n;     /* the values: padreg[r0 .. r0 + n) */
	uint8_t merged;     /* loaded at to's start instead (pad_at), no pad of its own */
};

struct x64_ploop {
	uint32_t head;      /* its first block */
	uint32_t p0, np;    /* its values: promo[p0 .. p0 + np) */
};

struct x64_ra {
	struct x64_loc *loc;
	uint32_t *pos;          /* per block: the linear position of its first instruction */
	uint32_t saved_gprs;    /* callee-saved GPRs used (rbx, r12..r15) */
	uint32_t spill_bytes;
	int has_call;
	uint32_t *ploop;        /* per block: its loop in loops[], UINT32_MAX none (NULL: none at all) */
	uint8_t *pentry;        /* per block: entered from outside its loop's blocks, it loads */
	struct x64_ploop *loops;
	uint32_t nloops;
	struct x64_promo *promo;
	uint8_t *cskip;         /* per position: left out, part of a combined load (NULL: none) */
	uint32_t *croot;        /* per position: its combined load in comb[], UINT32_MAX none */
	struct x64_comb *comb;
	uint32_t ncomb;
	uint32_t *ev;           /* per register: the slot a value with holes is stored to, UINT32_MAX none (NULL: none) */
	struct x64_pad *pads;   /* sorted by (from, to) */
	uint32_t npads;
	uint32_t *padreg;
	/* per block: the pad whose loads its start makes for every edge into
	 * it (all of them from holes, the same values), UINT32_MAX none (NULL:
	 * none at all) */
	uint32_t *pad_at;
};

/* A check's trap call placed after the function's blocks (§5) */
struct x64_stub {
	uint32_t lbl;
	int reason;
	span sp;
};

/* A function's predecessors and immediate dominators (x64_ra.c) */
struct x64_cfg {
	uint32_t nb;
	uint32_t *idom;     /* UINT32_MAX: unreachable */
	uint32_t *pstart;   /* block b's predecessors: pred[pstart[b] .. pstart[b + 1]) */
	uint32_t *pred;
};

/* The calling convention of one IR function (System V AMD64). */
struct x64_abi {
	uint32_t np;
	uint8_t cls[IR_MAX_ARGS + 1];
	uint8_t byval[IR_MAX_ARGS + 1];
	uint8_t byref[IR_MAX_ARGS + 1];   /* a byval aggregate over 16 bytes: its copy's address */
	uint8_t nwords[IR_MAX_ARGS + 1];
	int8_t reg[IR_MAX_ARGS + 1];      /* the first register (a GPR or an XMM), -1 on the stack */
	uint8_t reg2[IR_MAX_ARGS + 1];    /* a pair's second GPR */
	uint8_t split[IR_MAX_ARGS + 1];   /* Win64: a pair's first word in r9, its second at stk_off */
	uint32_t size[IR_MAX_ARGS + 1];
	uint32_t stk_off[IR_MAX_ARGS + 1];
	uint32_t stack_args;
	uint8_t ret_cls;
	uint8_t ret_agg;                  /* an aggregate of at most 16 bytes in rax (and rdx) */
	uint8_t ret_mem;                  /* a larger one: its address in rdi, returned in rax */
	uint32_t ret_size;
};

/* Runtime helpers, emitted on demand (as a64_helper). */
enum x64_helper {
	X64H_TRAP = 0,
	X64H_ROOT_CHECK,
	X64H_SIGSEGV,
	X64H_STATICS,
	X64H_ROOT_WHERE,
	X64H_EXIT,
	X64H_BENCH,
	X64H_STACKS,
	X64H_SIGMASK,
	X64H_SIGRETURN,
	X64H_CPU,
	X64H_THREAD_SPAWN,
	X64H_THREAD_ENTRY,
	X64H_THREAD_EXIT,
	X64H_THREAD_TRAPPED,
	X64H_THREAD_REAP,
	/* gyr prof's runtime (docs/prof.md §2, src/x64_prof.c) */
	X64H_PROF_START,
	X64H_PROF_SIG,
	X64H_PROF_DUMP,
	X64H_PROF_THREAD,
	X64H_PROF_TERM,
	X64H_PROF_PUT,
	X64H_PROF_TEXT,
	/* the Windows runtime (docs/windows.md §4, src/x64_win.c): the OS
	 * primitives the helpers above call where Linux has a system call */
	X64H_W_WRITE,
	X64H_W_EXIT,
	X64H_W_EXIT_THREAD,
	X64H_W_MMAP,
	X64H_W_DS_RESERVE,
	X64H_W_DS_GROW,
	X64H_W_MPROTECT,
	X64H_W_MUNMAP,
	X64H_W_RESIDENT,
	X64H_W_CLOCK,
	X64H_W_FAULT,         /* the unhandled-exception filter: a fault as a signal's end */
	X64H_W_CTRL,          /* the console control handler: the #[isr(SIG)] fns */
	X64H_LIB_START,       /* a library's data stacks, on its first call (docs/export.md §11.3) */
	X64H__COUNT
};

enum x64_sym_kind {
	X64SYM_FUNC   = 0,
	X64SYM_STATIC = 1,
	X64SYM_RODATA = 2,
	X64SYM_BSS    = 3,
	X64SYM_GOT    = 4,
	X64SYM_MARK   = 5,
};

enum x64_mark {
	X64M_RW_START = 0,
	X64M_RW_END   = 1,
	X64M_TEXT     = 2,
};

struct x64_sym {
	uint8_t kind;
	uint32_t idx;
};

/* Machine instructions, encoded by x64_out.c once branches are relaxed. */
enum x64_mi_kind {
	XM_LABEL = 0,    /* target: the label */
	XM_LINE,         /* a line record (imm: index into fn->lines) */
	XM_TRAPMARK,     /* the next call is a trap site (imm: index into fn->traps) */
	XM_MOV_RR,
	XM_MOV_RI,       /* the shortest mov of imm (sz 4: 32 bits; 8: 64) */
	XM_MOV_RM,
	XM_MOV_MR,
	XM_MOV_MI,
	XM_MOVZX_RR,     /* sz the destination's, aux the source's */
	XM_MOVZX_RM,
	XM_MOVSX_RR,
	XM_MOVSX_RM,
	XM_MOVSXD_RR,
	XM_MOVSXD_RM,
	XM_LEA,
	XM_LEA_SYM,      /* lea rd, [rip + sym + imm] */
	XM_LOAD_SYM,     /* mov rd, [rip + sym + imm] */
	XM_STORE_SYM,    /* mov [rip + sym + imm], rs */
	XM_PUSH_R,
	XM_POP_R,
	XM_ALU_RR,
	XM_ALU_RI,
	XM_ALU_RM,
	XM_ALU_MR,
	XM_ALU_MI,
	XM_TEST_RR,
	XM_TEST_RI,
	XM_UNARY_R,
	XM_IMUL_RR,
	XM_IMUL_RRI,
	XM_CDQ,
	XM_CQO,
	XM_SHIFT_RI,
	XM_SHIFT_RCL,
	XM_BSWAP,
	XM_CRC32Q,
	XM_CMOVCC,
	XM_SETCC,
	XM_XCHG_MR,
	XM_LOCK_CMPXCHG,
	XM_LOCK_XADD,
	XM_FENCE,
	XM_JMP_LBL,      /* aux: 1 while short */
	XM_JCC_LBL,
	XM_JMP_SYM,
	XM_CALL_SYM,
	XM_CALL_GOT,
	XM_CALL_R,
	XM_JMP_R,
	XM_RET,
	XM_SYSCALL,
	XM_UD2,
	XM_INT3,
	XM_PAUSE,
	XM_SSE_RR,
	XM_SSE_RM,
	XM_SSE_MR,
	XM_SSE_RM_SYM,
	XM_MOVD_XR,
	XM_MOVD_RX,
	XM_CVTSI2SS,
	XM_CVTSI2SD,
	XM_CVTTSS2SI,
	XM_CVTTSD2SI,
	XM_RAW,          /* sz bytes already encoded, in imm */
	XM_LEA_LBL,      /* lea rd, [rip + label] */
	XM_ALIGN,        /* nops up to the next multiple of 16 when at most imm bytes (a loop's head) */
	XM_DEAD,         /* nothing: an instruction a peephole removed */
};

struct x64_mi {
	uint8_t kind;
	uint8_t sz;
	uint8_t aux;
	uint8_t cc;
	uint8_t rd;
	uint8_t rs;
	uint32_t target;
	struct x64_mem mem;
	int64_t imm;
};

struct x64_line_mark {
	uint32_t mi;
	span sp;
};

struct x64_trap_mark {
	uint32_t mi;     /* the call's machine instruction */
	uint8_t reason;
	span sp;
};

struct x64_fn {
	const char *name;
	struct ir_func *ir;
	int is_start;
	int is_helper;
	int is_export;
	int indirect;
	int vex;                /* it has YMM registers: its SSE instructions are VEX.128 (docs/simd.md §7) */
	uint32_t text_off;
	uint64_t vaddr;
	uint32_t size;
	uint32_t stack_frame;   /* the bytes it puts below its caller's sp, the return address too */
	uint64_t depth;

	struct x64_mi *mi;
	uint32_t nmi, capmi;
	uint32_t *label_mi;     /* label -> its XM_LABEL */
	uint32_t nlabels, caplabels;
	struct x64_line_mark *lines;
	uint32_t nlines, caplines;
	struct x64_trap_mark *traps;
	uint32_t ntraps, captraps;
	uint32_t *offs;         /* after relaxation: each instruction's offset */
	/* HOST_OPT_DEBUG (docs/debug.md §14): the instruction after the prologue
	 * and the parameters' moves, the frame base, where each register and slot lives */
	uint32_t body_mi, fb_off;
	struct host_loc *dbg_regs;
	uint32_t *dbg_slots;
	/* a PE image's unwind record (docs/windows.md §3.3): the prologue's
	 * instructions that move rsp or save a register, each by its machine
	 * instruction (its end is the code offset), kind (enum pe_unwind_kind),
	 * register and size; none for a leaf without a frame */
	uint8_t nuw;
	uint8_t uw_kind[X64_UW_MAX], uw_reg[X64_UW_MAX];
	uint32_t uw_mi[X64_UW_MAX], uw_size[X64_UW_MAX];
};

struct lay_reloc;

struct x64_static {
	struct ir_static *ir;
	const char *name;
	uint8_t sect;
	uint32_t align;
	uint32_t size;
	uint32_t off;
	uint64_t vaddr;
	uint8_t *init;
	struct lay_reloc *relocs;   /* the references in init (thumb.h), patched once placed */
	uint32_t nrelocs;
};

struct x64_import {
	const char *name;
	const char *lib;
	uint32_t got_sym;
};

struct x64_ctx {
	arena *a;
	struct a64_image *img;
	struct ir_program *ir;
	const struct host_manifest *hm;
	unsigned flags;
	int check_roots;
	int is_lib;               /* HOST_OPT_LIB: a DLL (docs/windows.md §3.4) */
	uint32_t *wthunk_sym;     /* Windows: ir_func->mark -> its Win64 thunk's symbol, or UINT32_MAX */
	int errors;

	struct x64_fn *fns;
	uint32_t nfns, capfns;
	struct x64_fn *cur;       /* the function the emitters append to */
	uint32_t *fn_sym;         /* ir_func->mark -> sym */
	uint32_t *fn_idx;         /* ir_func->mark -> fns[] index or UINT32_MAX */
	struct x64_abi *abi;      /* ir_func->mark -> its convention */
	uint32_t start_fn_idx;
	uint32_t main_sym;

	uint32_t helper_sym[X64H__COUNT];
	uint8_t helper_used[X64H__COUNT];

	struct x64_static *statics;
	uint32_t nstatics, capstatics;
	uint32_t *static_sym;
	uint32_t *static_of_id;
	uint32_t nstatic_ids;

	struct x64_sym *syms;
	uint32_t nsyms, capsyms;

	struct x64_import *imports;
	uint32_t nimports, capimports;
	const char **needed;
	uint32_t nneeded, capneeded;

	uint8_t *extra_ro;
	uint32_t extra_ro_len, extra_ro_cap;
	uint32_t extra_ro_base;
	uint32_t extra_bss_len;
	uint32_t extra_bss_base;

	uint32_t bss_ds_base_sym;     /* base, size, then Windows' committed ends */
	uint32_t bss_test_case_sym;
	uint32_t bss_test_verdict_sym;
	uint32_t args_sym;            /* hal.host.ARGS (docs/host.md §10.1) */
	uint32_t handled_sym;         /* hal.host.HANDLED (docs/host.md §16) */
	uint64_t sigmask;
	uint32_t bss_stack_sym;
	uint32_t bss_altstack_sym;
	uint32_t stack_need_sym;
	uint32_t trap_tab_sym;
	uint32_t test_msg_sym;
	uint32_t bss_mincore_sym;
	uint32_t bss_bench_sym;
	uint32_t bss_cpu_sym;
	uint32_t bss_main_tcb_sym;    /* main's thread's block: its self word 0 (threads) */
	uint32_t f32_neg_sym, f64_neg_sym;

	int pthreads;                /* dynamically linked Linux threads */
	uint32_t nthreads;
	uint32_t *tls_off_of_id;
	uint8_t *tls_prog_of_id;
	uint32_t tls_size[1 + X64_MAX_THREADS];
	uint8_t *tls_tmpl[1 + X64_MAX_THREADS];
	uint32_t tdesc_sym[1 + X64_MAX_THREADS];
	/* gyr prof (docs/prof.md §2.1): the control block and the dump's buffer */
	uint32_t bss_prof_sym, bss_prof_out_sym;
	uint32_t bss_prof_thr_sym;   /* Windows: the sampled threads' table (docs/windows.md §4.7) */
	/* Windows (docs/windows.md, src/x64_win.c): each import's IAT slot once
	 * the PE is laid out (NULL elsewhere), the TLS slot's gs offset, the
	 * console handler's lock and the IOCP the handler wakes */
	uint64_t *pe_iat;
	uint32_t bss_tls_off_sym;
	uint32_t bss_ctrl_lock_sym;
	uint32_t wake_port_sym;
	uint32_t ctrl_handler_sym;
};

struct x64_cg {
	struct x64_ctx *C;
	struct ir_func *f;
	struct x64_fn *fn;
	struct x64_ra ra;
	const struct x64_abi *abi;

	/* Frame layout, offsets from rsp after the prologue:
	 *   [0 .. outgoing)       outgoing stack arguments
	 *   [calltmp_base ..)     copies of byval aggregates for calls
	 *   [res_slot ..)         an aggregate result of at most 16 bytes
	 *   [psave ..)            byval parameters that arrived in registers
	 *   [slot_off ..)         the IR's slots
	 *   [spill_base ..)       the allocator's spills
	 *   [save_gpr_off ..)     callee-saved GPRs
	 *   frame                 (16-byte multiple) rbp pushed above, then the return address */
	uint32_t outgoing;
	uint32_t calltmp_base;
	uint32_t res_slot;
	uint32_t *psave;
	uint32_t *slot_off;
	uint32_t spill_base;
	uint32_t saved_bytes;     /* 8 * number of pushed callee-saved GPRs */
	uint32_t frame;
	int has_frame;            /* push/sub/pop/add frame */
	int fp;                   /* rbp is the frame pointer (X64_KEEPS_FP) */

	uint32_t *blk_lbl;
	uint32_t *body_lbl;     /* per block that loads a loop's registers: past the loads */
	uint32_t *next_of;      /* per block: the block emitted after it, UINT32_MAX for the last */
	uint32_t *epos;         /* per block: its place in the emission order */
	uint32_t epi_lbl;
	uint32_t *uses;
	uint8_t *foreign;   /* per register: it may come from C with its upper bits not cleared */
	uint64_t *ub;       /* per register: unsigned upper bound (x64_bounds) */
	uint8_t *stored_only; /* per register: 1- or 2-byte value read only by stores of its size */
	uint32_t cur_block;
	int skip_next;
	const struct ir_insn *fwd_in;   /* its result goes straight to fwd_dst (the copy after it) */
	uint32_t alias_from, alias_to;   /* alias_from reads as alias_to (an index's widening left out) */
	const struct ir_insn *alias_in;  /* the instruction it holds for */
	uint8_t alias_word;              /* 1: alias_to's second word (a length) */
	int64_t alias_disp;              /* an element index's constant, left out of its add */
	struct x64_stub *stubs;          /* opt = "speed": the checks' trap calls, out of line */
	uint32_t nstubs, capstubs;
	uint32_t fwd_dst;
	uint8_t **skip_blk;       /* per block and instruction: an address every reader folded (x64_simd_prepare) */
	uint32_t **fold_blk;      /* per block and instruction: 1 + the load folded into it as its memory operand */
	span sp;
};

/* ---- x64.c ------------------------------------------------------------------ */

uint32_t x64_align_up(uint32_t v, uint32_t a);
uint64_t x64_align_up64(uint64_t v, uint64_t a);
int x64_is_float(const struct type *t);
int x64_is_fat(const struct type *t);
int x64_is_signed(const struct type *t);
int x64_is_endian_be(const struct type *t);
uint32_t x64_scalar_size(const struct type *t);
enum x64_rclass x64_reg_class(const struct type *t);
int x64_is_fp(const struct type *t);   /* in an XMM register: floats and vectors */

uint32_t x64_add_sym(struct x64_ctx *C, uint8_t kind, uint32_t idx);
struct x64_fn *x64_new_fn(struct x64_ctx *C, const char *name, struct ir_func *ir, uint32_t *idx);
uint32_t x64_add_rodata(struct x64_ctx *C, const void *bytes, uint32_t len, uint32_t align);
uint32_t x64_add_bss(struct x64_ctx *C, uint32_t size, uint32_t align);
uint32_t x64_add_import(struct x64_ctx *C, const char *name, const char *lib);
uint32_t x64_need_helper(struct x64_ctx *C, enum x64_helper h);

uint32_t x64_new_label(struct x64_ctx *C);
void x64_place_label(struct x64_ctx *C, uint32_t lbl);
struct x64_mi *x64_emit(struct x64_ctx *C, uint8_t kind);
void x64_mark_line(struct x64_ctx *C, span sp);
void x64_mark_trap(struct x64_ctx *C, int reason, span sp);

void x64_em_mov_rr(struct x64_ctx *C, uint8_t sz, uint8_t dst, uint8_t src);
void x64_em_mov_ri(struct x64_ctx *C, uint8_t sz, uint8_t dst, int64_t imm);
void x64_em_mov_rm(struct x64_ctx *C, uint8_t sz, uint8_t dst, struct x64_mem m);
void x64_em_mov_mr(struct x64_ctx *C, uint8_t sz, struct x64_mem m, uint8_t src);
void x64_em_load(struct x64_ctx *C, uint32_t size, int sgn, uint8_t dst, struct x64_mem m);
void x64_em_store(struct x64_ctx *C, uint32_t size, struct x64_mem m, uint8_t src);
void x64_em_alu_rr(struct x64_ctx *C, enum x64_alu op, uint8_t sz, uint8_t dst, uint8_t src);
void x64_em_alu_ri(struct x64_ctx *C, enum x64_alu op, uint8_t sz, uint8_t dst, int64_t imm);
void x64_em_alu_mi(struct x64_ctx *C, enum x64_alu op, uint8_t sz, struct x64_mem m, int32_t imm);
void x64_em_alu_rm(struct x64_ctx *C, enum x64_alu op, uint8_t sz, uint8_t dst, struct x64_mem m);
void x64_em_shift_ri(struct x64_ctx *C, enum x64_shift op, uint8_t sz, uint8_t dst, uint8_t k);
void x64_em_unary(struct x64_ctx *C, enum x64_unary op, uint8_t sz, uint8_t reg);
void x64_em_test_rr(struct x64_ctx *C, uint8_t sz, uint8_t a, uint8_t b);
void x64_em_setcc(struct x64_ctx *C, enum x64_cc cc, uint8_t dst);   /* dst = cc ? 1 : 0, 32 bits */
void x64_em_movzx(struct x64_ctx *C, uint8_t dsz, uint8_t ssz, uint8_t dst, uint8_t src);
void x64_em_movsx(struct x64_ctx *C, uint8_t dsz, uint8_t ssz, uint8_t dst, uint8_t src);
void x64_em_lea(struct x64_ctx *C, uint8_t dst, struct x64_mem m);
void x64_em_add_imm(struct x64_ctx *C, uint8_t dst, uint8_t src, int64_t imm);   /* 64 bits */
void x64_em_lea_sym(struct x64_ctx *C, uint8_t dst, uint32_t sym, int32_t addend);
void x64_em_load_sym(struct x64_ctx *C, uint8_t sz, uint8_t dst, uint32_t sym, int32_t addend);
void x64_em_store_sym(struct x64_ctx *C, uint8_t sz, uint32_t sym, int32_t addend, uint8_t src);
void x64_em_jmp(struct x64_ctx *C, uint32_t lbl);
void x64_em_jcc(struct x64_ctx *C, enum x64_cc cc, uint32_t lbl);
void x64_em_call_sym(struct x64_ctx *C, uint32_t sym);
void x64_em_call_got(struct x64_ctx *C, uint32_t sym);
void x64_em_push(struct x64_ctx *C, uint8_t r);
void x64_em_pop(struct x64_ctx *C, uint8_t r);
void x64_em_syscall(struct x64_ctx *C, uint32_t nr);   /* eax = nr; syscall */
void x64_em_sse_rr(struct x64_ctx *C, enum x64_sse_op op, uint8_t dst, uint8_t src);
void x64_em_sse_rm(struct x64_ctx *C, enum x64_sse_op op, uint8_t dst, struct x64_mem m);
void x64_em_sse_mr(struct x64_ctx *C, enum x64_sse_op op, struct x64_mem m, uint8_t src);
void x64_em_movd_xr(struct x64_ctx *C, uint8_t sz, uint8_t xmm, uint8_t gpr);
void x64_em_movd_rx(struct x64_ctx *C, uint8_t sz, uint8_t gpr, uint8_t xmm);
void x64_em_raw(struct x64_ctx *C, const uint8_t *bytes, size_t len);
/* An XMM move by kind (0 f32, 1 f64, 2 a 128-bit vector, 3 a 256-bit one). */
int x64_xkind(const struct type *t);
void x64_xmov_rr(struct x64_ctx *C, int kind, uint8_t dst, uint8_t src);
void x64_xmov_rm(struct x64_ctx *C, int kind, uint8_t dst, struct x64_mem m);
void x64_xmov_mr(struct x64_ctx *C, int kind, struct x64_mem m, uint8_t src);

void x64_compute_abi(const struct x64_ctx *C, const struct ir_func *f, struct x64_abi *a);

/* ---- x64_ra.c ------------------------------------------------------------- */

uint32_t x64_succ_label(const struct x64_cg *g, uint32_t from, uint32_t to);
void x64_emit_stubs(struct x64_cg *g);
void x64_ra_run(struct x64_ctx *C, const struct ir_func *f, const struct x64_abi *abi,
		struct x64_ra *out);
/* Does insn in make the allocator keep values in callee-saved registers
 * across it (a call, a helper, a system call)? */
int x64_insn_clobbers(const struct x64_ctx *C, const struct ir_insn *in);
void x64_cfg_build(arena *a, const struct ir_func *f, struct x64_cfg *g);
int x64_dominates(const struct x64_cfg *g, uint32_t h, uint32_t b);
int x64_addr_const(const struct ir_func *f, const struct ir_insn *in, int64_t *off);
uint32_t x64_insn_scratch(const struct x64_ctx *C, const struct ir_func *f, const struct ir_block *bl,
			  uint32_t i);

/* ---- x64_sel.c ------------------------------------------------------------ */

void x64_gen_entry(struct x64_cg *g);
void x64_bounds(struct x64_cg *g);
void x64_gen_insn(struct x64_cg *g, uint32_t b, uint32_t i);
/* What x64_simd.c reads and writes values through. */
void x64_gen_simd(struct x64_cg *g, const struct ir_insn *in);
uint8_t x64_v_src(struct x64_cg *g, struct ir_opnd o, uint8_t scratch);
uint8_t x64_v_dst(struct x64_cg *g, uint32_t v, uint8_t scratch);
void x64_v_put(struct x64_cg *g, uint32_t v, uint8_t reg);
uint8_t x64_x_src(struct x64_cg *g, struct ir_opnd o, uint8_t sz, uint8_t scratch);
uint8_t x64_x_dst(struct x64_cg *g, uint32_t v, uint8_t scratch);
void x64_x_put(struct x64_cg *g, uint32_t v, uint8_t sz, uint8_t reg);
int x64_uses_ymm(const struct x64_cg *g);
void x64_simd_prepare(struct x64_cg *g);

/* ---- x64_rt.c ------------------------------------------------------------- */

void x64_emit_start(struct x64_ctx *C);
void x64_emit_helpers(struct x64_ctx *C);
void x64_finish_stack(struct x64_ctx *C);
uint64_t x64_stack_bound(struct x64_ctx *C);
/* the worst-case stack below function fi, 0 when unbounded */
uint64_t x64_fn_bound(struct x64_ctx *C, uint32_t fi);
uint32_t x64_root_desc(struct x64_ctx *C, span sp, const char *roots);
void x64_emit_tls_base(struct x64_ctx *C, uint8_t rd);
void x64_thread_descs(struct x64_ctx *C);
/* x64_threads.c: the thread runtime (docs/threads.md §7) */
void x64_emit_thread_helpers(struct x64_ctx *C, enum x64_helper h);
void x64_emit_thread_start(struct x64_ctx *C);
/* gyr prof's runtime helpers (src/x64_prof.c, docs/prof.md §2). */
void x64_prof_helper(struct x64_ctx *C, enum x64_helper h);
uint32_t x64_prof_cb(struct x64_ctx *C);         /* the control block's symbol */
uint32_t x64_prof_rate(const struct x64_ctx *C); /* the samples a second asked for */
uint32_t x64_prof_task(const struct x64_ctx *C); /* prof.task's symbol, or UINT32_MAX */
/* Windows's sampler (x64_win.c, docs/windows.md §4.7): 1 when it emitted h */
int x64_win_prof_helper(struct x64_ctx *C, enum x64_helper h);
void x64_win_prof_stop(struct x64_ctx *C);       /* the dump's: the sampler thread ended */
void x64_win_prof_cpu(struct x64_ctx *C);        /* rax = the process's CPU time in us */
void x64_finish_threads(struct x64_ctx *C);

/* ---- x64_win.c: Windows (docs/windows.md) ------------------------------------ */

int x64_win(const struct x64_ctx *C);          /* the host is Windows */
extern const uint8_t x64_win_args[4];          /* rcx, rdx, r8, r9 */
uint32_t x64_win_outgoing(uint32_t nargs);     /* a Win64 call's outgoing bytes, 16-aligned */
void x64_win_compute_abi(const struct ir_func *f, struct x64_abi *a);   /* a C function's Win64 convention */
void x64_win_thunk_syms(struct x64_ctx *C);
void x64_export_depths(struct x64_ctx *C);    /* a library's exports' stacks (x64_rt.c) */
void x64_win_thunks(struct x64_ctx *C);
/* x64_em_syscall on Windows: a call of the primitive standing for system call nr */
void x64_win_os_call(struct x64_ctx *C, uint32_t nr);
uint32_t x64_win_ds_table(const struct x64_ctx *C, uint32_t thread);
void x64_win_ds_grow(struct x64_ctx *C, uint32_t thread, uint32_t k, uint8_t top);
void x64_win_helper(struct x64_ctx *C, enum x64_helper h);
/* _start's steps (x64_rt.c calls them where Linux has its own) */
void x64_win_start_entry(struct x64_ctx *C);
void x64_win_test_arg(struct x64_ctx *C);
void x64_win_guard_handler(struct x64_ctx *C);
void x64_win_main_stack(struct x64_ctx *C);
void x64_win_signal_handlers(struct x64_ctx *C);
void x64_win_sigmask_helper(struct x64_ctx *C);
void x64_win_thread_start(struct x64_ctx *C);
void x64_win_thread_helpers(struct x64_ctx *C, enum x64_helper h);
void x64_win_tls_base(struct x64_ctx *C, uint8_t rd);
/* the PE image (x64_out.c): every function's unwind record, the layout and the file */
int x64_win_link(struct x64_ctx *C);

/* ---- x64_out.c ------------------------------------------------------------ */

int x64_link_and_emit(struct x64_ctx *C);
/* shared with x64_win.c's PE link */
int x64_patch_refs(struct x64_ctx *C, uint64_t **offs, uint32_t *np, const char *refuse);
uint32_t x64_realign_bss(struct x64_ctx *C, uint64_t bss_vaddr);
int x64_put_text(struct x64_ctx *C);
void x64_fill_tables(struct x64_ctx *C);

#endif
