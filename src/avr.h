#ifndef GYR_AVR_H
#define GYR_AVR_H

/* The AVR backend. The specification is docs/avr.md.
 *
 * Consumes the IR after the last middle-end stage (async) and produces an
 * image for an avr25 part: the vector table, the startup, the functions,
 * the runtime parts it needs (trap handler, arithmetic helpers) and the
 * flash data, laid out and encoded, with every word checked against the
 * simulator's decoder (avr_decode). Besides the bytes it keeps the records
 * of docs/avr.md §8: per function its address, size, frame, callees,
 * blocks and loops; per static its address; and the write hook's side
 * table (docs/avr.md §9).
 *
 * avr.c holds instruction selection, the runtime, layout, encoding and
 * the printers; avr_ra.c the liveness analysis and the linear-scan
 * register allocator. Everything is allocated in the image's arena. */

#include "arena.h"
#include "ir.h"

#include <stdint.h>
#include <stdio.h>

struct stack_info;

#define AVR_MAX_SPILL 63          /* bytes of spills in one frame */
#define AVR_MAX_FRAME 32767       /* bytes of one frame */
#define AVR_MAX_MI (1u << 20)     /* machine instructions of one function */
#define AVR_MAX_LIVE_BITS (1u << 27)  /* blocks x registers in one liveness */
#define AVR_MAX_REGIONS 1024      /* side-table regions */

enum avr_opt { AVR_OPT_SIZE, AVR_OPT_SPEED, AVR_OPT_DEBUG };

enum avr_fn_kind {
	AVRF_VECTORS,     /* the vector table */
	AVRF_INIT,        /* the startup, __init */
	AVRF_FUNC,        /* an IR function */
	AVRF_ISR,         /* an IR function bound to a vector */
	AVRF_RUNTIME,     /* trap handler, trap stubs, __bad_interrupt */
	AVRF_HELPER,      /* an arithmetic or delay helper */
};

/* A basic block of an IR function: its machine code's byte range. */
struct avr_block {
	uint32_t ir;              /* IR block number */
	uint32_t start, end;      /* byte addresses, [start, end) */
};

/* A call: the byte address of the rcall, the callee (index into
 * avr_image.fns), and the bytes of arguments the caller pushed for it
 * (docs/avr.md §5: they are on the stack during the call, below the
 * caller's frame, and the caller pops them after it). */
struct avr_call {
	uint32_t at;
	uint32_t fn;
	uint32_t args;
};

/* A loop: the byte range of its body (from the head to the backward
 * branch, inclusive), its IR header block (UINT32_MAX for a loop the
 * backend made: a delay, a copy), and how often the body runs: a
 * constant, or -1 when unknown (an IR loop's header test runs once more;
 * the backend's loops test at the bottom). With bound set the constant
 * is an upper bound only (a multiply loop, a shift by a register). */
struct avr_loop {
	uint32_t start, end;
	uint32_t ir_head;
	int64_t trips;
	uint8_t bound;            /* trips is an upper bound, not the count */
};

/* One part of the image (docs/avr.md §2, §8). */
struct avr_fn {
	const char *name;         /* main, crc16.compute, __init, __mul2 */
	struct ir_func *ir;       /* AVRF_FUNC, AVRF_ISR; NULL otherwise */
	uint8_t kind;             /* enum avr_fn_kind */
	int vector;               /* AVRF_ISR: the vector number */
	uint32_t addr, size;      /* bytes */
	/* The frame (task 17): bytes pushed by the prologue (saved
	 * registers, Y, an ISR's r0, r1 and SREG), locals (spills and slots,
	 * F) and the return address its callers push (2; 0 for main, which
	 * the startup jumps to, and for parts reached by rjmp). */
	uint32_t pushed, locals, ret_addr;
	uint32_t spill;           /* bytes of spills (part of locals) */
	struct avr_call *calls;
	uint32_t ncalls;
	struct avr_block *blocks;
	uint32_t nblocks;
	struct avr_loop *loops;
	uint32_t nloops;
	/* Code (before layout: machine instructions; after: in avr_image). */
	struct avr_mi *mi;
	uint32_t nmi, capmi;
	uint32_t nlabels;
	uint32_t *label_at;       /* label -> index into mi (filled by the emitter) */
};

struct avr_static {
	struct ir_static *ir;
	const char *name;
	uint8_t space;            /* enum ir_space: ram or flash */
	uint32_t addr, size;      /* data address (ram) or byte address (flash) */
	uint8_t *init;            /* the initial bytes, or NULL (zero-filled) */
};

struct avr_region {
	uint32_t pc_lo, pc_hi;    /* byte addresses, [lo, hi) */
	uint32_t lo, hi;          /* data addresses, [lo, hi) */
	const char *name;
	/* A tail (docs/avr.md §9): lo is elem0 + len x esize, len being the
	 * len_bytes-byte length at len_addr when the store happens. */
	uint8_t tail, len_bytes;
	uint32_t len_addr, elem0, esize;
};

/* A soft UART transmitter of the image (docs/avr.md §6.9). */
#define AVR_MAX_UARTS 4
struct avr_uart {
	int pin;                  /* port B bit, or -1 when the mask is not a constant bit */
	uint32_t baud;
	uint32_t cycles;          /* per bit */
};

/* A call of a trap stub (docs/avr.md §7): its byte address, the IR
 * trap or check's reason (IRT_ASSERT, though it shares unreachable's
 * code) and the source span of the check. gyr test names a trap's site
 * with it (docs/tools.md §2.4). */
struct avr_trap_site {
	uint32_t at;
	uint8_t reason;
	span sp;
};

struct avr_image {
	arena a;
	const struct manifest *m;
	enum avr_opt opt;
	struct avr_fn *fns;       /* in image order (docs/avr.md §2) */
	uint32_t nfns, capfns;
	struct avr_static *statics;
	uint32_t nstatics;
	uint8_t *flash;           /* the image bytes */
	uint32_t flash_size;      /* bytes used */
	uint32_t code_end;        /* end of code: flash data starts here */
	uint32_t data_start, data_size;   /* .data in SRAM */
	uint32_t data_load;       /* its initial bytes in flash */
	uint32_t bss_start, bss_size;
	uint32_t sram_end;        /* RAMEND + 1 */
	uint32_t reserved;        /* bytes at the top of SRAM */
	uint32_t stack_top;       /* RAMEND - reserved: SP before main's frame */
	uint32_t sp0;             /* the SP the startup sets: below main's frame */
	struct avr_region *regions;
	uint32_t nregions;
	uint8_t sets_sp;          /* the startup sets SP (docs/avr.md §3) */
	uint8_t micronucleus;     /* for a micronucleus 1.x bootloader (docs/hw.md §4) */
	uint8_t bootloader;       /* behind a bootloader that leaves SP below RAMEND */
	/* The soft UARTs the image sends on (docs/avr.md §6.9): each pin and
	 * baud a uart_tx names, in the order met. */
	struct avr_uart uarts[AVR_MAX_UARTS];
	uint32_t nuarts;
	struct stack_info *stack; /* gyr stack and gyr timing (docs/stack.md) */
	struct avr_trap_site *traps;  /* every call of a trap stub, in address order */
	uint32_t ntraps;
	/* A test image (docs/tools.md §2.2): the data addresses of the selected
	 * test and of the verdict below the manifest's reserved bytes. The
	 * difference is the selector width. Both are 0 in any other image. */
	uint32_t test_case, test_verdict;
};

/* Builds the image of ir, which must have passed stage async with no
 * error, for p->manifest. Errors (docs/avr.md §10) go through diag; the
 * image is NULL when there were any. ir_func.size becomes bytes, and the
 * monomorphisation budget is checked (docs/passes.md §3). opt: from
 * [target] opt, or -1 for the default. */
struct avr_image *avr_build(struct ir_program *ir, int opt);
void avr_free(struct avr_image *img);

/* Writers (docs/avr.md §11). */
void avr_write_hex(const struct avr_image *img, FILE *out);
void avr_write_regions(const struct avr_image *img, FILE *out);
void avr_print_asm(const struct avr_image *img, FILE *out);
/* The one-line bar of gyr build and the first line of gyr size: flash,
 * static RAM (with the reserved bytes) and the worst-case stack
 * (docs/avr.md §11). */
void avr_print_bar(const struct avr_image *img, FILE *out);
void avr_print_size(const struct avr_image *img, FILE *out);

/* The bytes of flash whose source is in the files marked in files[0 ..
 * nfiles) (by source-map id): each machine instruction counts for the
 * file of the IR instruction it was selected for, wherever the middle end
 * copied it (a prologue and an epilogue for their function's), and each
 * static in flash for its declaration's. gyr size --driver measures a
 * driver with it (docs/drivers.md §4). */
uint32_t avr_bytes_of_files(const struct avr_image *img, const uint8_t *files, uint32_t nfiles);

/* The fn of the image that holds byte address pc, or NULL. */
const struct avr_fn *avr_fn_at(const struct avr_image *img, uint32_t pc);

#endif
