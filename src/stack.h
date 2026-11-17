#ifndef MOTE_STACK_H
#define MOTE_STACK_H

/* The worst-case stack and cycle analysis: mote stack and mote timing.
 * The specification is docs/stack.md.
 *
 * Reads a backend's records (frames, calls, blocks, loops: avr.h and
 * docs/avr.md §8, thumb.h and docs/thumb.md §8) and the image's bytes,
 * decoded with the simulator's decoder and timed with its cycle table
 * (avr_decode/avr_cycles, cm_decode/cm_cycles), the one table of each
 * instruction set in the tree. Each backend's records are first copied
 * into the neutral form below (struct stack_image); the analysis and the
 * reports work on that alone. avr_link and thumb_build run it once per
 * image; the result lives in the image's arena. */

#include "avr.h"
#include "thumb.h"

#include <stdint.h>
#include <stdio.h>

#define STACK_INF UINT64_MAX      /* cycles or bytes without a bound */
#define STACK_NONE (-1)           /* no static depth (struct stack_part.body) */

enum stack_status {
	STS_EXACT,        /* best = worst */
	STS_DATA,         /* best < worst, both bounded */
	STS_UNBOUNDED,    /* worst unbounded */
	STS_NORETURN,     /* no path reaches a return */
};

/* ---- the neutral image (docs/stack.md §2) ------------------------------------ */

enum stack_isa { STACK_AVR, STACK_THUMB, STACK_RV32 };

enum stack_kind { STK_VECTORS, STK_INIT, STK_FUNC, STK_ISR, STK_RUNTIME, STK_HELPER, STK_CORE,
		  STK_CCALL };   /* the call of an extern "C" function (docs/stack.md §13) */

/* A call: the address of the call instruction, the callee (index into
 * stack_image.fns) and the bytes of stack arguments that lie below the
 * caller's frame while the callee runs (AVR: what the caller pushed;
 * Thumb: 0, its outgoing area is part of the caller's locals). */
struct stack_call {
	uint32_t at, fn, args;
};

struct stack_block {
	uint32_t ir, start, end;
};

/* A loop record, as the backends keep it (docs/avr.md §8). */
struct stack_lrec {
	uint32_t start, end, ir_head;
	int64_t trips;
	uint8_t bound;
};

/* Data inside a part's bytes (Thumb's literal pools). */
struct stack_range {
	uint32_t start, end;
};

struct stack_fn {
	const char *name;
	struct ir_func *ir;
	struct ir_func *cfn;      /* STK_CCALL: the extern "C" function its stub calls */
	uint8_t kind;             /* enum stack_kind */
	int vector;               /* STK_ISR: its vector */
	uint32_t addr, size;
	/* The frame: what its entry puts on the stack before its first
	 * instruction (AVR: the return address; Thumb ISR: the exception
	 * frame and its realignment), what its prologue pushes, its locals. */
	uint32_t entry, pushed, locals;
	uint32_t c_bound;         /* STK_CCALL: the stack the C function may use (docs/stack.md §13) */
	uint32_t lines;           /* cache lines of XIP flash its bytes span (0: not in XIP) */
	uint16_t prio;            /* Thumb, an interrupt entry: its NVIC priority byte (docs/stack.md §10.3) */
	/* Thumb, docs/stack.md §10.2: it runs from SRAM (.ramtext); the XIP
	 * lines of the flash constants its literal pools name, and the first */
	uint8_t ram;
	uint32_t data_lines;
	const char *data_name;
	const struct stack_call *calls;
	uint32_t ncalls;
	const struct stack_block *blocks;
	uint32_t nblocks;
	const struct stack_lrec *loops;
	uint32_t nloops;
	const struct stack_range *pools;
	uint32_t npools;
	const uint32_t *unal;     /* Thumb: loads and stores that may be unaligned, ascending */
	uint32_t nunal;
};

struct stack_image {
	uint8_t isa;              /* enum stack_isa */
	const struct manifest *m;
	const struct stack_fn *fns;
	uint32_t nfns;
	const uint8_t *bytes;     /* the image from base */
	uint32_t base, size;
	/* Thumb: the code in SRAM (.ramtext, docs/thumb.md §15) from
	 * ram_base, its bytes at ram_bytes (in the image's load image) */
	const uint8_t *ram_bytes;
	uint32_t ram_base, ram_size;
	uint32_t stack_top;       /* depths are bytes below it */
	uint32_t statics_end;     /* the end of .data and .bss */
	uint32_t statics;         /* their bytes */
	uint32_t reserved;        /* bytes kept above the stack top */
	uint8_t micronucleus;     /* AVR: behind micronucleus (docs/hw.md §3) */
	uint8_t nested;           /* Thumb: the program sets interrupt priorities */
	uint8_t v8m, fp;          /* Thumb: ARMv8-M Main; the image uses the FPU */
	uint16_t xip_miss, xip_line;  /* Thumb: the XIP cache's miss cost and line (0: none) */
	uint8_t rv_timing;        /* RV32: the cycle table (RV_TIMING_*, sim_rv32.h) */
	/* Thumb with core blocks (docs/cores.md §8): each other core's entry
	 * part (0: none) and its initial MSP. */
	uint32_t core_part[4], core_top[4];
	const char (*core_line)[224];   /* a loaded core's line (docs/cores.md §11), or NULL */
	/* [security] mpu = "guard" (docs/security.md §5): each core's stack
	 * limit, the end of the guard under its stack (0: no guard), its floor */
	uint32_t limit[4];
};

/* ---- the results ---------------------------------------------------------------- */

/* A loop of a part as the timing saw it (for mote timing FN). */
struct stack_loop {
	uint32_t head;            /* byte address of its head */
	int64_t passes;           /* how often its back edges are taken, -1 unknown */
	uint8_t kind;             /* 0 counted, 1 at most, 2 unknown */
	uint64_t pass_lo, pass_hi;    /* the cycles of one pass */
};

/* Per part of the image (stack_image.fns, same index). */
struct stack_part {
	/* mote stack (docs/stack.md §3) */
	uint32_t frame;           /* entry + pushed + locals */
	uint32_t maxargs;         /* the most stack-argument bytes one of its calls pushes */
	uint64_t depth;           /* the most stack it and its callees use */
	int32_t deep;             /* the calls[] index the deepest path takes, -1: none */
	int64_t body;             /* deepest depth of its body over every context, or STACK_NONE */
	uint8_t fixed;            /* every way reaches it at that one depth */
	uint32_t comp;            /* strongly connected component, numbered callees first */
	uint8_t recursive;        /* in a recursive component */
	uint8_t reached;          /* from main or an interrupt entry */
	uint32_t max_depth;       /* #[recursive(max_depth = N)], 0 if none */
	/* mote timing (docs/stack.md §4) */
	uint64_t best, worst;     /* executed cycles, first instruction to the end of ret */
	uint8_t status;           /* enum stack_status */
	const char *why;          /* STS_UNBOUNDED: the reason */
	int64_t budget;           /* an ISR's budget in cycles, -1 if none */
	uint64_t lines;           /* XIP lines it and its callees span: the misses it can take */
	/* docs/stack.md §10.2, with an XIP cache: resident, it and all it
	 * calls run from SRAM and read no flash constant (its numbers are
	 * exact as computed); otherwise xip = lines × the miss cost, which its
	 * worst case adds from flash, and why it is not resident (NULL: it
	 * runs from XIP flash itself) */
	uint8_t resident;
	uint64_t xip;
	const char *xip_why;
	struct stack_loop *loops;
	uint32_t nloops;
};

struct stack_info {
	const struct stack_image *img;
	struct stack_part *p;     /* per img->fns */
	uint32_t main_fn;         /* the root of the main path in img->fns */
	uint64_t main_depth;      /* depth(main) */
	uint64_t isr_depth;       /* the interrupt entries' depth on top of it, 0 without */
	uint64_t bound;           /* main_depth + isr_depth */
	uint32_t isr_deep;        /* the deepest entry's index, UINT32_MAX without */
	uint32_t nlevels;         /* interrupt levels counted (1, or up to 4 nested on Thumb) */
	/* Thumb with priority executors (docs/stack.md §10.3): the entries'
	 * priorities, the most urgent first, each with its deepest entry;
	 * nprio 0 otherwise. */
	struct stack_level {
		uint16_t prio;
		uint32_t entry;       /* index into img->fns */
		uint64_t depth;
	} *levels;
	uint32_t nprio;
	uint32_t forwarded;       /* the ISR micronucleus forwards (vector 2), UINT32_MAX without */
	uint32_t *entries;        /* the interrupt entries, in vector order */
	int *entry_vector;        /* their (first) vector numbers */
	uint32_t nentries;
	int cyclic;               /* main reaches a recursive component */
	/* Core blocks (docs/cores.md §8): each other core's worst case, from its
	 * entry part (stack_image.core_part), and the floor of each core's stack:
	 * the next core's top below it, or the statics' end. */
	uint64_t core_depth[4];
	/* the part of core_depth[k] its own interrupt entries add, and their levels
	 * (0: the core takes none) */
	uint64_t core_isr[4];
	uint32_t core_isr_levels[4];
	uint32_t core_floor[4];
};

/* Analyses img (laid out, records made): sets img->stack and reports
 * recursion without #[recursive(max_depth = N)], a stack that does not
 * fit, ISRs over their budget (warnings; errors with strict) through
 * diag. Returns the number of errors it reported. */
int stack_analyse(struct avr_image *img, uint32_t main_fn, int strict);
/* The same for a Thumb image (docs/stack.md §10); root is the part the
 * main path starts from (the startup, which calls the start-up hook and
 * falls into main). Sets img->stack and img->stack_bound. */
int stack_analyse_thumb(struct thumb_image *img, uint32_t root, int strict);

/* mote stack: the depth of every entry point and the path to it. */
void stack_print(const struct stack_info *si, FILE *out);
/* A part whose cores differ (CORES, docs/manifest.md §25) and an image
 * without core blocks: a line for the core the image runs on and one for
 * each core it loads, which has no program (docs/rv32.md §11); nothing on
 * any other part. */
void stack_print_cores(const struct manifest *m, const uint32_t core_part[4], const char (*lines)[224], FILE *out);

/* mote timing: every part's cycles, or with fn only that part's, with
 * its blocks, loops and calls. Returns -1 when fn names no part. */
int timing_print(const struct stack_info *si, const char *fn, FILE *out);

/* The cycles of the halfword ranges path (npairs start, end pairs) run in
 * order through a cpu engine routine (docs/program.md §17.3), decoded and
 * timed with the instruction set's own table: a range's last instruction is
 * a branch taken when the next range starts elsewhere (the last range's
 * when taken_last); the engine's delay loops count 3 cycles a pass; on
 * Thumb a load or store through r1 (the SIO) takes sio_cost. isa: enum
 * stack_isa; v8m: the core is ARMv8-M Main (the Cortex-M33), else an
 * instruction only ARMv8-M has is refused. Returns -1 with why for a path
 * outside the code or an instruction the core does not have. */
int stack_code_path(int isa, int v8m, const uint16_t *code, uint32_t n, const uint16_t *path, uint32_t npairs,
		    int taken_last, uint32_t sio_cost, uint64_t *cycles, char *why, size_t whysz);

#endif
