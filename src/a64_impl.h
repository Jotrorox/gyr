#ifndef GYR_A64_IMPL_H
#define GYR_A64_IMPL_H

/* Internal definitions shared by the AArch64 backend modules:
 *   a64.c, a64_ra.c, a64_sel.c, a64_rt.c, a64_out.c */

#include "a64.h"
#include "a64_enc.h"

#include <stdint.h>

/* Reserved scratch registers (never allocated by linear-scan RA).
 * On Darwin (HOST_ABI_AAPCS64_DARWIN), x18 is also never allocated. */
#define A64_SCR0  A64_X16
#define A64_SCR1  A64_X17
#define A64_SCR2  A64_X15
#define A64_FSCR0 A64_V30
#define A64_FSCR1 A64_V31
#define A64_FSCR2 A64_V29   /* a third, for NEON's three-vector sequences (docs/simd.md §6) */

/* A fill of a constant up to this many bytes is stores (stp), not a loop
 * or __gyr_memset (docs/host.md §17; a64_ra.c's clobbers agree). */
#define A64_FILL_INLINE 256u
/* A copy (IR memcpy) up to this many bytes is loads and stores (ldp, stp of
 * q registers), not a call of __gyr_memcpy (a64_ra.c's clobbers agree). */
#define A64_COPY_INLINE 256u

/* Maximum virtual registers handled in one function. */
#define A64_MAX_SPILL_ALIGN 16u

/* Linux AArch64 syscall numbers (asm-generic/unistd.h). */
#define A64_LINUX_SYS_WRITE        64u
#define A64_LINUX_SYS_EXIT         93u
#define A64_LINUX_SYS_EXIT_GROUP   94u
#define A64_LINUX_SYS_FUTEX        98u
#define A64_LINUX_SYS_SIGALTSTACK  132u
#define A64_LINUX_SYS_RT_SIGACTION 134u
#define A64_LINUX_SYS_RT_SIGPROCMASK 135u
#define A64_LINUX_SYS_RT_SIGRETURN 139u
#define A64_LINUX_SYS_MUNMAP       215u
#define A64_LINUX_SYS_MMAP         222u
#define A64_LINUX_SYS_MPROTECT     226u
#define A64_LINUX_SYS_MINCORE      232u
#define A64_LINUX_SYS_CLONE3       435u

/* Threads (docs/threads.md §4, §5, §7): a thread's block starts with
 * A64_THREAD_HEADER bytes (its slot, data stacks, stack, entry, program),
 * then its program's statics; the offsets of std.thread's Slot the runtime
 * reads and writes. */
#define A64_THREAD_HEADER          64u
#define A64_TB_SLOT                0u
#define A64_TB_DS                  8u
#define A64_TB_DS_LEN              16u
#define A64_TB_GUARD               24u
#define A64_TB_LOW                 32u
#define A64_TB_TOP                 40u
#define A64_TB_ENTRY               48u
#define A64_TB_PROG                56u
#define A64_SLOT_STATE             0u
#define A64_SLOT_TID               4u
#define A64_SLOT_REASON            8u
#define A64_SLOT_FLAGS             12u
#define A64_SLOT_NOTIFY            16u
#define A64_SLOT_RESULT            24u
#define A64_SLOT_MAP               32u
#define A64_SLOT_MAP_LEN           40u
#define A64_SLOT_DS                48u
#define A64_SLOT_DS_LEN            56u
#define A64_SLOT_HANDLE            64u
#define A64_MAX_THREADS            16u   /* THREADS_MAX_PROGS */
#define A64_THREAD_RT_STACK        1088u /* below a thread's entry: __gyr_thread_entry's frame, its import stubs */

/* A trap exits with 128 + its reason (enum ir_trap), as the x86-64
 * backend's does (docs/x64.md); a failed root check exits with
 * 128 + IRT_BOUNDS, a guard-page hit with 128 + IRT_STACK. */
#define A64_TRAP_EXIT_BASE         128u

/* --check-roots' main stack (docs/host.md §13.2): its own mapping, sized
 * from the frames and the C calls' bounds plus A64_STACK_MARGIN, or
 * A64_STACK_DEFAULT when that is unbounded (recursion, a call through a
 * function value), with A64_STACK_GUARD bytes of PROT_NONE below it (at
 * least a page). The runtime's own boundary calls (write, _exit, mmap,
 * mprotect, sigaction: system-call stubs) count A64_RT_IMPORT_STACK. */
#define A64_STACK_DEFAULT          (8u << 20)
#define A64_STACK_MARGIN           256u
#define A64_STACK_GUARD            (64u << 10)
#define A64_RT_IMPORT_STACK        1024u

/* Size of the alternate signal stack the SIGSEGV/SIGBUS handler runs on in
 * --check-roots builds (above both Linux's SIGSTKSZ and Darwin's
 * MINSIGSTKSZ). */
#define A64_ALTSTACK_SIZE          65536u
#define A64_MINCORE_PAGES          4096u   /* pages __gyr_stacks asks mincore about at once */

/* What the kernel puts on the stack for a signal it delivers to an
 * #[isr(SIG)] handler (docs/host.md §16): the signal frame, which a
 * --check-roots main stack's bound adds to the deepest handler's. */
#define A64_SIGFRAME_STACK         (16u << 10)

/* Value register class. */
enum a64_rclass {
	A64C_NONE = 0,
	A64C_GPR  = 1, /* single 64-bit GPR (integers, bool, ptr, thin ref) */
	A64C_PAIR = 2, /* 2 GPRs: r[0]=ptr, r[1]=len (fat slice &[T] or Str) */
	A64C_F32  = 3, /* scalar single-precision float (sN) */
	A64C_F64  = 4, /* scalar double-precision float (dN) */
	A64C_V128 = 5, /* a native SIMD vector, 8 or 16 bytes (qN; docs/simd.md §6) */
};

/* Register allocator assignment for one IR virtual register. */
enum a64_loc_kind {
	A64L_NONE  = 0,
	A64L_REG   = 1,
	A64L_STACK = 2,
	A64L_REMAT = 3, /* a constant written once: made again where read, never stored (imm) */
};

struct a64_loc {
	uint8_t kind;  /* enum a64_loc_kind */
	uint8_t cls;   /* enum a64_rclass */
	uint8_t r[2];  /* physical GPR or V reg(s) when kind == A64L_REG */
	uint32_t off;  /* byte offset from spill_base when kind == A64L_STACK */
	uint64_t imm;  /* A64L_REMAT: the constant (its bits, normalised where read) */
};

struct a64_ra {
	struct a64_loc *loc;   /* length f->nregs */
	uint32_t *pos;         /* length f->nblocks: linear insn index of block start */
	uint32_t saved_gprs;   /* bitmask of callee-saved GPRs x19..x28 used */
	uint32_t saved_fprs;   /* bitmask of callee-saved FPRs v8..v15 used */
	uint32_t spill_bytes;  /* total bytes of spill slots (16-byte aligned) */
	int has_call;          /* 1 if function executes any call/trap/helper */
	/* A spilled value a loop reads and does not write, in a register free
	 * over the loop (docs/host.md §17): from position start to end it
	 * is in r[0] (and r[1], a pair), loaded at the end of block pre (its
	 * one way in, ending in a br). ovr_head: per IR register its first
	 * override, or UINT32_MAX; next links them. */
	struct a64_ovr {
		uint32_t reg, start, end, pre, next;   /* reg UINT32_MAX: a constant */
		uint32_t at;       /* loaded before block pre's instruction at (after its last call) */
		uint8_t r[2];
		uint8_t load;      /* 1: the loader (the root, loaded at pre's start) */
		uint8_t fp;        /* a float constant: r[0] is a V register */
		int64_t imm;       /* a constant's bits, as its type normalises them */
		struct type *ty;
	} *ovr;
	uint32_t novr;
	uint32_t *ovr_head;
};

/* Calling convention layout for one IR function (AAPCS64 / Darwin). */
struct a64_abi {
	uint32_t np;
	uint8_t cls[IR_MAX_ARGS + 1];
	uint8_t byval[IR_MAX_ARGS + 1];
	uint8_t byref[IR_MAX_ARGS + 1];  /* byval aggregate > 16B: ptr passed */
	uint8_t nwords[IR_MAX_ARGS + 1]; /* 1 or 2 GPRs, or 1 FPR */
	int8_t reg[IR_MAX_ARGS + 1];     /* first arg reg 0..7, or -1 if stack */
	uint32_t size[IR_MAX_ARGS + 1];  /* byte size of byval aggregate */
	uint32_t stk_off[IR_MAX_ARGS + 1];
	uint8_t stk_sz[IR_MAX_ARGS + 1]; /* bytes a scalar on the stack takes: 8, or less packed (Darwin) */
	uint32_t stack_args;             /* outgoing stack arg bytes */
	uint8_t ret_cls;                 /* enum a64_rclass */
	uint8_t ret_agg;                 /* 1 if sret <= 16B returned in x0(,x1) */
	uint8_t ret_x8;                  /* 1 if sret > 16B passed in x8 */
	uint32_t ret_size;               /* byte size of sret aggregate */
	/* A C function's homogeneous floating-point aggregates (AAPCS64
	 * §6.8.2, docs/cabi.md §4.2): a struct of 1 to 4 floats or doubles is
	 * passed in that many consecutive v registers and returned in v0..;
	 * hfa: its members (0: not one, or not in registers), hfa_d: doubles */
	uint8_t hfa[IR_MAX_ARGS + 1];
	uint8_t hfa_d[IR_MAX_ARGS + 1];
	uint8_t ret_hfa, ret_hfa_d;
};

/* Whether t is a homogeneous floating-point aggregate (AAPCS64 §6.8.2):
 * 1 to 4 members, after flattening structs and fixed arrays, all f32 or all
 * f64. Its member count (0: not one), *dbl: they are f64. */
uint32_t a64_hfa(struct type *t, int *dbl);

/* Runtime helper indices (emitted on demand). */
enum a64_helper {
	A64H_TRAP       = 0,
	A64H_MEMCPY     = 1,
	A64H_MEMSET     = 2,
	A64H_MEMCMP     = 3,
	A64H_ROOT_CHECK = 4,  /* __gyr_root_check (docs/host.md §13.3) */
	A64H_SIGSEGV    = 5,
	A64H_STATICS    = 6,
	A64H_ROOT_WHERE = 7,  /* __gyr_root_where: what an address is */
	A64H_EXIT       = 8,  /* __gyr_exit: the process ends (docs/host.md §9.1) */
	A64H_BENCH      = 9,  /* __gyr_bench: a bench image's line (docs/tools.md §2.9) */
	A64H_STACKS     = 10, /* __gyr_stacks: a test image's stacks line (docs/host.md §13.1) */
	A64H_SIGMASK    = 11, /* __gyr_sigmask: the handled signals blocked or let through */
	A64H_SIGRETURN  = 12, /* __gyr_sigreturn: a Linux handler's return (rt_sigreturn) */
	A64H_CPU        = 13, /* __gyr_cpu: the CPU's feature bits (docs/simd.md §9.2) */
	A64H_THREAD_SPAWN = 14,   /* __gyr_thread_spawn: a thread started (docs/threads.md §7) */
	A64H_THREAD_ENTRY = 15,   /* __gyr_thread_entry: where a new thread starts */
	A64H_THREAD_EXIT  = 16,   /* __gyr_thread_exit: the thread ends */
	A64H_THREAD_TRAPPED = 17, /* __gyr_thread_trapped: a contained thread's trap */
	A64H_THREAD_REAP  = 18,   /* __gyr_thread_reap: an ended thread's mappings unmapped */
	A64H_LIB_START  = 19,     /* __gyr_lib_start: a library's data stacks (docs/export.md §11.3) */
	/* gyr prof's runtime (docs/prof.md §2, src/a64_prof.c) */
	A64H_PROF_START = 20,     /* __gyr_prof_start: the buffer, the handler, the source */
	A64H_PROF_SIG   = 21,     /* __gyr_prof_sig: SIGPROF's handler, one record */
	A64H_PROF_DUMP  = 22,     /* __gyr_prof_dump: the samples to fd 2 */
	A64H_PROF_THREAD = 23,    /* __gyr_prof_thread: a new thread sampled */
	A64H_PROF_TERM  = 24,     /* __gyr_prof_term: SIGTERM ends a profiled run */
	A64H_PROF_PUT   = 25,     /* __gyr_prof_put: a hex number into the dump */
	A64H_PROF_TEXT  = 26,     /* __gyr_prof_text: text into the dump */
	A64H__COUNT     = 27,
};

/* Symbol kinds resolved during two-pass linking. */
enum a64_sym_kind {
	A64SYM_FUNC   = 0, /* idx into ctx->fns[] */
	A64SYM_STATIC = 1, /* idx into ctx->statics[] */
	A64SYM_RODATA = 2, /* byte offset into ctx->extra_ro */
	A64SYM_BSS    = 3, /* byte offset into ctx->extra_bss */
	A64SYM_GOT    = 4, /* idx into ctx->imports[] */
	A64SYM_MARK   = 5, /* enum a64_mark: an address the layout decides */
};

/* Addresses only the final layout knows (A64SYM_MARK). */
enum a64_mark {
	A64M_RW_START = 0, /* first byte of .data (or .bss when .data is empty) */
	A64M_RW_END   = 1, /* one past the last byte of .bss */
	A64M_TEXT     = 2, /* first byte of .text */
};

struct a64_sym {
	uint8_t kind;
	uint32_t idx;
};

/* Instruction fixup kinds inside an emitted function. */
enum a64_fixup_kind {
	A64FX_B26_LABEL     = 0,
	A64FX_BCOND19_LABEL = 1,
	A64FX_CBZ19_LABEL   = 2,
	A64FX_CBNZ19_LABEL  = 3,
	A64FX_TBZ14_LABEL   = 4,
	A64FX_TBNZ14_LABEL  = 5,
	A64FX_B26_SYM       = 6,
	A64FX_BL26_SYM      = 7,
	A64FX_ADRP_ADD      = 8,
	A64FX_ADRP_LDR_GOT  = 9,
	A64FX_ADRP_MEM      = 10,
};

struct a64_fixup {
	uint8_t kind;
	uint32_t word;    /* index in fn->words[] */
	uint32_t target;  /* local label index OR symbol index */
	int64_t addend;   /* byte addend for ADRP_ADD */
	uint32_t aux;     /* cond / rd / ((sf<<5)|rt) */
};

struct a64_line_mark {
	uint32_t word;
	span sp;
};

/* A call of __gyr_trap: the bl's word, the reason, the IR's place
 * (the image's trap sites, which gyr test names a trap by). */
struct a64_trap_mark {
	uint32_t word;
	uint8_t reason;
	span sp;
};

struct a64_fn {
	const char *name;
	struct ir_func *ir;
	int is_start;
	int is_helper;
	int is_export;
	int indirect;         /* calls through a function value (the stack bound) */
	uint32_t text_off;    /* byte offset inside .text */
	uint64_t vaddr;       /* final virtual address */
	uint32_t stack_frame; /* total frame bytes */
	uint64_t depth;       /* an export's worst-case stack (library mode), UINT64_MAX unbounded */

	uint32_t *words;
	uint32_t nwords, capwords;

	uint32_t *label_pos;  /* label -> word index */
	uint32_t nlabels, caplabels;

	struct a64_fixup *fixups;
	uint32_t nfixups, capfixups;

	struct a64_line_mark *lines;
	uint32_t nlines, caplines;

	struct a64_trap_mark *traps;
	uint32_t ntraps, captraps;
	/* HOST_OPT_DEBUG (docs/debug.md §14): the word after the prologue and the
	 * parameters' moves, the frame base, where each register and slot lives */
	uint32_t body_word, fb_off;
	struct host_loc *dbg_regs;
	uint32_t *dbg_slots;
};

struct lay_reloc;

struct a64_static {
	struct ir_static *ir;
	const char *name;
	uint8_t sect;         /* enum host_section */
	uint32_t align;
	uint32_t size;
	uint32_t off;         /* offset within its section */
	uint64_t vaddr;       /* final virtual address */
	uint8_t *init;        /* NULL for .bss */
	struct lay_reloc *relocs;   /* the references in init (thumb.h), patched once placed */
	uint32_t nrelocs;
};

struct a64_import {
	const char *name;     /* Mach-O: with leading '_', Linux: raw C name */
	const char *raw_name; /* unprefixed symbol name for lookup */
	const char *lib;      /* optional library path */
	uint32_t got_sym;     /* symbol index (A64SYM_GOT) */
};

/* Whole-image AArch64 build context. */
struct a64_ctx {
	arena *a;                 /* points to img->a */
	struct a64_image *img;
	struct ir_program *ir;
	const struct host_manifest *hm;
	unsigned flags;
	int darwin_abi;           /* AAPCS64 Darwin stack argument layout */
	int reserve_x18;          /* Darwin and Android platform register */
	int is_darwin;            /* Mach-O, libSystem and the Darwin runtime */
	int is_dynamic;
	int is_lib;
	int is_shared;            /* with is_lib: a .so or .dylib, not an object */
	int check_roots;
	int errors;

	/* Functions (user + _start + on-demand helpers). */
	struct a64_fn *fns;
	uint32_t nfns, capfns;
	uint32_t *fn_sym;         /* ir_func->mark -> sym idx */
	uint32_t *fn_idx;         /* ir_func->mark -> fns[] idx, or UINT32_MAX */
	struct a64_abi *abi;      /* ir_func->mark -> ABI */
	uint32_t start_fn_idx;    /* index in fns[] of _start, or UINT32_MAX */
	uint32_t main_sym;        /* sym idx of main function, or UINT32_MAX */

	/* Runtime helpers (created lazily on first reference). */
	uint32_t helper_sym[A64H__COUNT];
	uint8_t helper_used[A64H__COUNT];

	/* Statics. */
	struct a64_static *statics;
	uint32_t nstatics, capstatics;
	uint32_t *static_sym;     /* static index -> sym idx */
	uint32_t *static_of_id;   /* ir_static->id -> static index */
	uint32_t nstatic_ids;

	/* Symbols. */
	struct a64_sym *syms;
	uint32_t nsyms, capsyms;

	/* Dynamic imports (GOT slots). */
	struct a64_import *imports;
	uint32_t nimports, capimports;
	const char **needed;
	uint32_t nneeded, capneeded;

	/* Extra internal rodata (trap strings, root names) & bss (data stacks,
	 * test_case/test_verdict, root guard region table). */
	uint8_t *extra_ro;
	uint32_t extra_ro_len, extra_ro_cap;
	uint32_t extra_ro_base;   /* offset inside final .rodata */

	uint32_t extra_bss_len;
	uint32_t extra_bss_base;  /* offset inside final .bss */

	/* Runtime BSS slots (UINT32_MAX if not allocated). */
	uint32_t bss_ds_base_sym; /* [0] = base ptr, [8] = size of data stack */
	uint32_t bss_test_case_sym;
	const char *ident;               /* a Mach-O's signature identifier (NULL: "a.out") */
	uint32_t args_sym;               /* hal.host.ARGS: _start stores argc, argv, envp (docs/host.md §10.1) */
	uint32_t handled_sym;            /* hal.host.HANDLED: _start stores sigmask (docs/host.md §16) */
	uint64_t sigmask;                /* the signals #[isr(SIG)] handlers bind, bit SIG - 1 */
	uint32_t bss_test_verdict_sym;
	uint32_t bss_stack_sym;      /* --check-roots' main stack: guard, lowest byte, top */
	uint32_t bss_altstack_sym;   /* A64_ALTSTACK_SIZE bytes (--check-roots) */
	uint32_t stack_need_sym;     /* rodata: the main stack's mapping and top, patched */

	/* Runtime rodata (created lazily by a64_rt.c). */
	uint32_t trap_tab_sym;    /* per-reason (offset, length) table + messages */
	uint32_t test_msg_sym;    /* "gyr: test trap " (test images) */
	uint32_t bss_mincore_sym; /* __gyr_stacks' mincore vector, A64_MINCORE_PAGES bytes */
	uint32_t bss_bench_sym;   /* the counter before main (bench images, docs/tools.md §2.9) */
	uint32_t bss_cpu_sym;     /* Linux: AT_HWCAP, which _start finds (docs/simd.md §9.2) */

	/* Thread programs (docs/threads.md §4, §7): each one's block, statics
	 * by IR id (UINT32_MAX: not a thread's) and the template of its
	 * statics; its descriptor (rodata, patched by a64_finish_stack); the
	 * pthread key on macOS. */
	uint32_t nthreads;
	int linux_pthreads;   /* dynamic ELF: libc owns the thread pointer */
	uint32_t *tls_off_of_id;
	uint8_t *tls_prog_of_id;
	uint32_t tls_size[1 + A64_MAX_THREADS];
	uint8_t *tls_tmpl[1 + A64_MAX_THREADS];
	uint32_t tdesc_sym[1 + A64_MAX_THREADS];
	uint32_t bss_tkey_sym;
	/* gyr prof (docs/prof.md §2.1): the control block and the dump's buffer */
	uint32_t bss_prof_sym, bss_prof_out_sym;
};

/* A load of 2, 4 or 8 bytes that an or of byte loads is (a64_combine),
 * per linear position (the allocator's: block b's instruction i at
 * pos[b] + i, pos[0] = 1): the instructions it replaces, and at its root
 * the array's register, the index's (or -1) and the offset beside it. */
struct a64_comb {
	uint8_t skip, root, n, be;
	uint8_t is_store; /* root: combined byte stores of val (else combined load) */
	uint8_t adist;   /* a load or store at [p, #k] (p + idx × es first), its address instructions skipped */
	uint8_t addr;    /* adist of an address instruction: p + idx × es + k into its register */
	uint32_t p;
	uint32_t val;    /* combined store's value register */
	int32_t idx;
	uint32_t es;
	int64_t k;
};

/* Per-function codegen state. */
struct a64_cg {
	struct a64_ctx *C;
	struct ir_func *f;
	struct a64_fn *fn;
	struct a64_ra ra;
	const struct a64_abi *abi;

	/* Frame layout (offsets from SP after prologue sub sp, sp, #frame):
	 *   [0 .. outgoing)              outgoing stack args
	 *   [calltmp_base ..)            caller temp copies for byval aggregates
	 *   [res_slot ..)                local result slot for ret_agg (<=16B)
	 *   [psave_base ..)              callee copy area for register byval args
	 *   [slot_base ..)               IR slots (f->slots[])
	 *   [spill_base ..)              RA spill slots
	 *   [save_fpr_off ..)            saved d8..d15 pairs
	 *   [save_gpr_off ..)            saved x19..x28 pairs
	 *   [fp_off .. frame)            saved x29, x30 (16 bytes at top of frame) */
	uint32_t outgoing;
	uint32_t calltmp_base;
	uint32_t res_slot;
	uint32_t *psave;          /* per-param offset in frame */
	uint32_t *slot_off;       /* per IR slot offset in frame */
	uint32_t spill_base;
	uint32_t save_fpr_off;
	uint32_t save_gpr_off;
	uint32_t fp_off;
	uint32_t frame;           /* total 16-byte aligned stack frame */

	uint32_t *blk_lbl;        /* IR block -> local label */
	uint32_t epi_lbl;         /* epilogue label */
	uint32_t *uses;           /* per-reg use count (for cmp+cbr fusion) */
	uint8_t *lane0;           /* NEON: a float splat only fmul reads, by its lane 0 (a64_simd.c) */
	const uint8_t *sw_r;      /* shrink-wrapped: per block, 1 when it runs without the frame (its ret is ret) */
	uint32_t cur_block;
	uint32_t pos;
	int skip_next;
	int widened;              /* a folded load took the cast after it too (skip one more) */
	/* later instructions folds consumed (a64_simd.c's post-indexed pairs):
	 * their linear positions, A64_MAX_SKIP pending at most */
#define A64_MAX_SKIP 16
	uint32_t skip_at[A64_MAX_SKIP];
	uint32_t nskip;
	uint8_t *skip_pos;        /* per linear position: an address every reader folded (a64_simd_prepare) */
	span sp;
	/* A check's trap, out of line (docs/host.md §17): the label its
	 * conditional branch goes to, the reason and the check's place; the
	 * stubs are placed after the epilogue (or sooner, a64_trap_stubs). */
	struct a64_trap_stub {
		uint32_t lbl, word;
		uint8_t reason;
		span sp;
	} *stubs;
	uint32_t nstubs, capstubs;
	/* per register: a value of one or two bytes that only stores of its
	 * size read (round 2): it needs no normalising (NULL: none) */
	uint8_t *stored_only;
	/* each register's bound, an unsigned one's (a64_bounds; NULL: none) */
	uint64_t *ub;
	/* byte loads combined (a64_combine; NULL: none), per linear position */
	struct a64_comb *comb;
	/* per register: the slot whose address alone it holds (written once,
	 * by addr), else UINT32_MAX; made at the first byval argument */
	uint32_t *slot_of;
	/* per register: a float written once, by a copy of a constant (its
	 * bits, fconst_ok set); made at the first float multiply */
	uint64_t *fconst;
	uint8_t *fconst_ok;
};

/* ---- Type & scalar classification (a64.c) -------------------------------- */

uint32_t a64_align_up(uint32_t v, uint32_t a);
uint64_t a64_align_up64(uint64_t v, uint64_t a);
int a64_is_float(const struct type *t);
int a64_is_fat(const struct type *t);
int a64_is_signed(const struct type *t);
int a64_is_endian_be(const struct type *t);
uint32_t a64_scalar_size(const struct type *t);
/* The element size an element of the array ref points to multiplies its
 * register index by (madd: neither 2^k nor (2^s + 1) 2^t bytes), or 0
 * (a64_sel.c). */
uint32_t a64_elem_madd(struct type *ref);
enum a64_rclass a64_reg_class(const struct type *t);

/* ---- Function, symbol, rodata, import & emission helpers (a64.c) --------- */

uint32_t a64_add_sym(struct a64_ctx *C, uint8_t kind, uint32_t idx);
struct a64_fn *a64_new_fn(struct a64_ctx *C, const char *name, struct ir_func *ir,
			  uint32_t *out_fn_idx);
uint32_t a64_add_rodata(struct a64_ctx *C, const void *bytes, uint32_t len, uint32_t align);
uint32_t a64_add_bss(struct a64_ctx *C, uint32_t size, uint32_t align);
uint32_t a64_add_import(struct a64_ctx *C, const char *raw_name, const char *lib);
uint32_t a64_need_helper(struct a64_ctx *C, enum a64_helper h);
/* gyr prof's runtime helpers (src/a64_prof.c, docs/prof.md §2). */
void a64_prof_helper(struct a64_ctx *C, enum a64_helper h);

uint32_t a64_label_new(struct a64_ctx *C, struct a64_fn *fn);
void a64_label_place(struct a64_fn *fn, uint32_t lbl);
void a64_emit(struct a64_ctx *C, struct a64_fn *fn, uint32_t word);
void a64_mark_line(struct a64_ctx *C, struct a64_fn *fn, span sp);
void a64_mark_trap(struct a64_ctx *C, struct a64_fn *fn, int reason, span sp);
void a64_emit_b_lbl(struct a64_ctx *C, struct a64_fn *fn, uint32_t lbl);
void a64_emit_bcond_lbl(struct a64_ctx *C, struct a64_fn *fn, int cond, uint32_t lbl);
void a64_emit_cbz_lbl(struct a64_ctx *C, struct a64_fn *fn, int sf, int rt, uint32_t lbl);
void a64_emit_cbnz_lbl(struct a64_ctx *C, struct a64_fn *fn, int sf, int rt, uint32_t lbl);
void a64_emit_tbz_lbl(struct a64_ctx *C, struct a64_fn *fn, int rt, unsigned bit, uint32_t lbl);
void a64_emit_tbnz_lbl(struct a64_ctx *C, struct a64_fn *fn, int rt, unsigned bit, uint32_t lbl);
void a64_emit_bl_sym(struct a64_ctx *C, struct a64_fn *fn, uint32_t sym);
void a64_emit_b_sym(struct a64_ctx *C, struct a64_fn *fn, uint32_t sym);
void a64_emit_adrp_add(struct a64_ctx *C, struct a64_fn *fn, int rd, uint32_t sym, int64_t addend);
void a64_emit_adrp_ldr_got(struct a64_ctx *C, struct a64_fn *fn, int rd, uint32_t got_sym);
void a64_emit_adrp_mem(struct a64_ctx *C, struct a64_fn *fn, int rbase, uint32_t mem_insn,
		       uint32_t scale, uint32_t sym, int64_t addend);

/* Materialize any 64-bit / 32-bit immediate into rd (never uses x18). */
void a64_emit_mov_imm(struct a64_ctx *C, struct a64_fn *fn, int sf, int rd, uint64_t val);
/* rd = rn + imm (arbitrary signed 64-bit imm; tmp scratch if |imm| won't fit add/sub imm). */
void a64_emit_add_imm(struct a64_ctx *C, struct a64_fn *fn, int rd, int rn, int64_t imm, int tmp);
/* Load/store from [sp, #off] for GPR or FP/V, handling arbitrary offsets. */
void a64_emit_sp_load_gpr(struct a64_ctx *C, struct a64_fn *fn, int sf, int rt, uint32_t off, int tmp);
uint32_t a64_import_fixed(const struct a64_ctx *C, const char *name, uint32_t n);
void a64_emit_sp_store_gpr(struct a64_ctx *C, struct a64_fn *fn, int sf, int rt, uint32_t off, int tmp);
void a64_emit_sp_store_bytes(struct a64_ctx *C, struct a64_fn *fn, uint32_t n, int rt, uint32_t off, int tmp);
void a64_emit_sp_load_fp(struct a64_ctx *C, struct a64_fn *fn, int sz, int rt, uint32_t off, int tmp);
void a64_emit_sp_store_fp(struct a64_ctx *C, struct a64_fn *fn, int sz, int rt, uint32_t off, int tmp);
/* Call an imported C symbol (adds import automatically, loads via GOT + blr x16). */
void a64_emit_call_import(struct a64_ctx *C, struct a64_fn *fn, const char *raw_name, const char *lib);

/* ---- ABI & Register Allocation (a64.c, a64_ra.c) ------------------------- */

void a64_compute_abi(const struct a64_ctx *C, const struct ir_func *f, struct a64_abi *a);
void a64_ra_run(struct a64_ctx *C, const struct ir_func *f, const struct a64_abi *abi,
		const struct a64_comb *comb, struct a64_ra *out);

/* Shrink-wrapping (a64_ra.c, docs/host.md §17): f with its frameless
 * blocks R (*in_r, per block of the result) and a landing block, where
 * the prologue goes, before each block R branches to outside R; NULL
 * when f does not qualify. a64_sw_ok: R's values and the parameters got
 * caller-saved registers (or constants), so R runs without the frame. */
#define A64_SW_COPY 1u          /* the aux of a landing's copy: never one value with its source */
#define A64_SW_MAX_BLOCKS 4096u /* a larger function keeps its prologue at the entry */
#define A64_SW_TAIL 4u          /* a block of at most this many instructions ending in ret is copied into a br to it */
struct ir_func *a64_sw_prepare(struct a64_ctx *C, struct ir_func *f, const struct a64_abi *abi,
			       uint8_t **in_r);
int a64_sw_ok(const struct a64_ctx *C, const struct ir_func *f, const struct a64_ra *ra, const uint8_t *in_r);

/* ---- Instruction Selection (a64_sel.c) ----------------------------------- */

void a64_gen_entry(struct a64_cg *g);
void a64_gen_insn(struct a64_cg *g, uint32_t b, uint32_t i);
/* The pending out-of-line traps placed here (end: after the epilogue's
 * ret; else behind a branch over them, when the oldest branch to one is
 * A64_STUB_SPAN words back). */
void a64_trap_stubs(struct a64_cg *g, int end);
/* The constants a division (rem 0) or remainder (rem 1) of a dt by cv
 * makes in a register (its multiplier, a remainder's divisor): how many. */
uint32_t a64_div_consts(const struct type *dt, int rem, uint64_t cv, uint64_t out[2]);
/* g->ub: every unsigned register's bound over its writes (docs/host.md §17). */
void a64_bounds(struct a64_cg *g);
/* Before block b's instruction i, the loads of the values promoted in the loops it enters. */
void a64_ovr_loads(struct a64_cg *g, uint32_t b, uint32_t i);
/* g->comb: ors of byte loads that are one load of 2, 4 or 8 bytes (docs/host.md §17). */
void a64_combine(struct a64_cg *g);
#define A64_STUB_SPAN 65536u
/* What a64_simd.c reads operands and writes results through (a64_sel.c):
 * a vector or float operand into a V register (scratch if it is not in
 * one; t its type for an immediate), a general one into a GPR; the
 * destination's register, or scratch; the result put where it lives. */
int a64_v_src(struct a64_cg *g, const struct ir_opnd *o, struct type *t, int scratch);
int a64_v_dst(struct a64_cg *g, const struct ir_insn *in, int scratch);
void a64_v_put(struct a64_cg *g, const struct ir_insn *in, int reg);
int a64_x_src(struct a64_cg *g, const struct ir_opnd *o, struct type *t, int scratch);
int a64_x_dst(struct a64_cg *g, const struct ir_insn *in, int scratch);
void a64_x_put(struct a64_cg *g, const struct ir_insn *in, int reg);
/* NEON selection of intrinsic simd.OP (a64_simd.c, docs/simd.md §6). */
void a64_gen_simd(struct a64_cg *g, const struct ir_insn *in);
void a64_simd_prepare(struct a64_cg *g);

/* ---- Runtime & Startup (a64_rt.c) ---------------------------------------- */

void a64_emit_start(struct a64_ctx *C);
void a64_emit_helpers(struct a64_ctx *C);
/* After the helpers: the main stack's bound into _start's words
 * (--check-roots, docs/host.md §13.2). */
void a64_finish_stack(struct a64_ctx *C);
/* The bound itself, 0 when unbounded. */
uint64_t a64_stack_bound(struct a64_ctx *C);
/* --check-roots (docs/host.md §13.3): the rodata descriptor
 * __gyr_root_check takes in x2: u32 lengths of the place's text
 * ("FILE:LINE:COL") and of roots (0: none), then both texts. */
uint32_t a64_root_desc(struct a64_ctx *C, span sp, const char *roots);
/* rd = this thread's block (docs/threads.md §4), 0 on main's thread: Linux's
 * tpidr_el0 (static) or ELF TLS word (dynamic); macOS's TSD slot via tmp. */
void a64_emit_tls_base(struct a64_ctx *C, struct a64_fn *fn, int rd, int tmp);
/* The descriptors of the thread programs (rodata), made before the code. */
void a64_thread_descs(struct a64_ctx *C);

/* ---- Two-pass Linker & Output (a64_out.c) -------------------------------- */

int a64_link_and_emit(struct a64_ctx *C);
/* a64_out.c's steps the object writer shares: every function's and
 * static's address from the sections', the code into img->text. */
void a64_assign_vaddrs(struct a64_ctx *C);
void a64_fill_tables(struct a64_ctx *C);
void a64_put_text(struct a64_ctx *C);
/* Each reference in .data: its offset, and, for an object, the section
 * whose address the linker must add to it (enum host_section). */
int a64_patch_refs(struct a64_ctx *C, uint64_t **offs, uint32_t *np, uint8_t **sections, const char *refuse);
/* Library mode (a64_lib.c, docs/export.md §10): the image as a relocatable
 * object, a Mach-O MH_OBJECT or an ELF64 ET_REL; file: the name of its
 * STT_FILE symbol. */
int a64_emit_object(struct a64_ctx *C, const char *file);
/* Each export's worst-case stack into its host_func_rec (a64_rt.c). */
void a64_export_depths(struct a64_ctx *C);

#endif
