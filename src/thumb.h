#ifndef GYR_THUMB_H
#define GYR_THUMB_H

/* The Thumb backend for ARMv6-M (Cortex-M0+). The specification is
 * docs/thumb.md.
 *
 * Consumes the IR after the last middle-end stage (inline) and produces an
 * image for a Cortex-M part: the vector table at the manifest's
 * CORTEX.vectors, the startup, the functions with their literal pools, the
 * runtime parts they need (trap handler, arithmetic helpers) and the flash
 * data, laid out and encoded, every instruction checked against the
 * simulator's decoder (cm_decode). Besides the bytes it keeps the records
 * of docs/thumb.md §8: per function its address, size, frame, callees,
 * blocks, loops and literal pools; per static its address; and the write
 * hook's side table (docs/thumb.md §9).
 *
 * thumb.c holds instruction selection, frames and the driver; thumb_ra.c
 * the liveness analysis and the linear-scan register allocator;
 * thumb_rt.c the vector table, the startup and the runtime; thumb_out.c
 * layout, literal pools, branch relaxation, encoding, the records and the
 * writers. Everything is allocated in the image's arena. */

#include "arena.h"
#include "ir.h"

#include <stdint.h>
#include <stdio.h>

struct stack_info;
struct link;
struct guard_table;
struct guard_pmsav8;
struct thumb_sym;
struct obj_file;
struct guard_pmp;

#define THUMB_MAX_FRAME (1u << 20)    /* bytes of one frame */
#define THUMB_MAX_MI (1u << 20)       /* machine instructions of one function */
#define THUMB_MAX_LIVE_BITS (1u << 27)    /* blocks x registers in one liveness */
#define THUMB_MAX_REGIONS 1024        /* side-table regions */
#define THUMB_MAX_LITS 4096           /* distinct literals of one function */

enum thumb_fn_kind {
	THF_VECTORS,      /* the vector table */
	THF_INIT,         /* the startup, __reset */
	THF_FUNC,         /* an IR function */
	THF_ISR,          /* an IR function bound to a vector */
	THF_RUNTIME,      /* trap handler, trap stubs, __bad_interrupt */
	THF_HELPER,       /* an arithmetic or delay helper */
	THF_CORE,         /* a core's entry, __coreK: calls its block (docs/cores.md §6) */
	THF_CCALL,        /* the call of an extern "C" function: SP realigned to 8 bytes, the
			   * C function called through its address (docs/thumb.md §17) */
};

/* A basic block of an IR function: its machine code's byte range. */
struct thumb_block {
	uint32_t ir;              /* IR block number */
	uint32_t start, end;      /* byte addresses, [start, end) */
};

/* A call: the byte address of the BL, the callee (index into
 * thumb_image.fns), and the bytes of stack arguments it passes (in the
 * caller's outgoing area, part of the caller's locals). */
struct thumb_call {
	uint32_t at;
	uint32_t fn;
	uint32_t args;
};

/* A loop, as struct avr_loop (docs/avr.md §8): the byte range of its body,
 * its IR header block (UINT32_MAX for a loop the backend made), how often
 * the body runs (-1 unknown), and whether that is only a bound. */
struct thumb_loop {
	uint32_t start, end;
	uint32_t ir_head;
	int64_t trips;
	uint8_t bound;
};

/* A literal pool in a function's bytes: data, not instructions. */
struct thumb_pool {
	uint32_t start, end;      /* byte addresses, [start, end), padding included */
};

/* One part of the image (docs/thumb.md §2, §8). */
struct thumb_fn {
	const char *name;         /* main, crc16.compute, __reset, __udiv32 */
	struct ir_func *ir;       /* THF_FUNC, THF_ISR; NULL otherwise */
	struct ir_func *cfn;      /* THF_CCALL: the extern "C" function it calls */
	uint32_t c_bound;         /* and the stack that call may use (docs/cabi.md §7) */
	uint8_t kind;             /* enum thumb_fn_kind */
	int vector;               /* THF_ISR: the vector number (VECTORS index) */
	uint32_t addr, size;      /* bytes; the size includes the literal pools */
	/* The frame: bytes the prologue pushes (r4-r11 it uses and lr), its
	 * locals (slots, spills and the outgoing argument area), and the
	 * exception frame the core stacks before an ISR runs (32; 0 for any
	 * other part: a BL leaves the return address in lr). */
	uint32_t pushed, locals, exc_frame;
	uint32_t spill;           /* bytes of spills in the stack (part of locals) */
	uint32_t outgoing;        /* bytes of the outgoing argument area (part of locals) */
	uint8_t saves_lr;         /* the prologue pushes lr */
	/* .ramtext (docs/thumb.md §15): the part runs from SRAM at addr, its
	 * bytes loaded from flash at load (addr itself for a part in flash);
	 * far: it makes a call between flash and SRAM (push, ldr, mov ip, pop,
	 * blx ip), whose push the frame record counts as 4 locals */
	uint8_t ram, far;
	uint32_t load;
	struct thumb_call *calls;
	uint32_t ncalls;
	struct thumb_block *blocks;
	uint32_t nblocks;
	struct thumb_loop *loops;
	uint32_t nloops;
	struct thumb_pool *pools;
	uint32_t npools;
	uint32_t *unal;           /* addresses of its loads and stores that may be unaligned */
	uint32_t nunal;
	/* Code (before layout: machine instructions; after: in thumb_image). */
	struct thumb_mi *mi;
	uint32_t nmi, capmi;
	uint32_t nlabels;
	uint32_t *label_at;       /* label -> index into mi */
	struct thumb_lit *lits;   /* its literal values */
	uint32_t nlits, caplits;
};

struct thumb_static {
	struct ir_static *ir;
	const char *name;
	uint8_t space;            /* enum ir_space: ram or flash */
	uint32_t addr, size;      /* bus address */
	uint8_t *init;            /* the initial bytes, or NULL (zero-filled) */
	uint8_t cores;            /* bit k: a function of core k's program uses it (docs/cores.md §8) */
	uint8_t kept;             /* at its fixed address in a kept region (docs/power.md §4); 2: another image's */
	struct lay_reloc *relocs; /* the references in init, their addresses written by thumb_patch_refs */
	uint32_t nrelocs;
};

/* A literal word of a library's code that holds an address (docs/export.md
 * §3): at, its address; sym, the symbol (thumb_impl.h's thumb_sym index);
 * value, what was added to the symbol's address. */
struct thumb_reloc {
	uint32_t at;
	uint32_t sym;
	uint32_t value;
};

struct thumb_region {
	uint32_t pc_lo, pc_hi;    /* code addresses, [lo, hi) */
	uint32_t lo, hi;          /* data addresses, [lo, hi) */
	const char *name;
	uint8_t tail, len_bytes;
	uint32_t len_addr, elem0, esize;
};

/* A call of a trap stub (docs/thumb.md §7): its address, the reason and
 * the source span of the check. */
struct thumb_trap_site {
	uint32_t at;
	uint8_t reason;
	span sp;
};

struct thumb_image {
	arena a;
	const struct manifest *m;
	int opt;                  /* enum avr_opt's values: size, speed, debug */
	struct thumb_fn *fns;     /* in image order (docs/thumb.md §2) */
	uint32_t nfns, capfns;
	struct thumb_static *statics;
	uint32_t nstatics;
	uint32_t base;            /* the image's load address: CORTEX.vectors */
	uint8_t *bytes;           /* the image, from base */
	uint32_t size;            /* bytes used */
	uint32_t code_end;        /* end of code: flash data starts here (an address) */
	uint32_t data_start, data_size;   /* .data in SRAM */
	uint32_t data_load;       /* its initial bytes in flash (an address) */
	uint32_t bss_start, bss_size;
	/* .ramtext (docs/thumb.md §15): the #[ram] functions and the runtime
	 * parts they call, in SRAM from ramtext_start (after .bss), their
	 * bytes in flash at ramtext_load (after the .data image); size 0:
	 * nothing runs from SRAM */
	uint32_t ramtext_start, ramtext_size, ramtext_load;
	/* The kept statics this image initialises (docs/power.md §4): from
	 * kept_start, their bytes in flash at kept_load (after .ramtext's),
	 * copied by the startup at every boot that is no wake (WAKE_RESET);
	 * size 0: none. A loaded core's image (docs/cores.md §11): its code
	 * region's base, and 1 when it is one. */
	uint32_t kept_start, kept_size, kept_load;
	uint8_t loaded;
	/* .ramtext's run address where SRAM is fetched from another window
	 * (docs/rv32.md §8: the C3's iram, dram's bytes again); 0: ramtext_start */
	uint32_t ramtext_exec;
	/* The flash data read through a data window (docs/rv32.md §2.1, the
	 * C3's drom): the image's bytes from offset ro_at - base on are at
	 * ro_addr, where its flash statics, .data's and .ramtext's load images
	 * have their addresses; ro_addr 0: the bytes follow the code */
	uint32_t ro_at, ro_addr;
	uint32_t ram_end;         /* the end of SRAM */
	uint32_t stack_top;       /* the initial MSP: CORTEX.stacks[0] less the reserved bytes */
	uint32_t reserved;        /* bytes kept below CORTEX.stacks[0] (docs/thumb.md §7) */
	uint32_t net_connections; /* [memory] net's connections, or net.mem's own (docs/net.md §3) */
	uint32_t tls_connections; /* [memory] tls's connections, or tls.mem's own (docs/tls.md §7) */
	uint32_t trap_word;       /* address of the trap word, 0 when there is none */
	uint32_t vec_words;       /* words of the vector table (the MSP included) */
	uint8_t v8m;              /* built for Thumb-2: ARMv8-M Main or ARMv7E-M (docs/thumb.md §6.10) */
	uint8_t v7em;             /* of those, ARMv7E-M (the Cortex-M4F): its ELF attributes */
	/* built by the RV32 backend (docs/rv32.md): RV_ON and the core's flags
	 * (sim_rv32.h), its cycle table, and the bytes the trap entry stacks */
	uint8_t rv, rv_timing;
	uint8_t rv_compressed;    /* its compressed forms are chosen (C and opt = "size") */
	uint32_t rv_irq_frame;
	uint8_t uses_fp;          /* the image uses the FPU (docs/stack.md §10.1) */
	uint32_t imagedef_words;  /* the IMAGE_DEF block's words after them (docs/thumb.md §2.1), 0: none */
	struct thumb_region *regions;
	uint32_t nregions;
	struct thumb_trap_site *traps;   /* every call of a trap stub, in address order */
	uint32_t ntraps;
	/* A test image (docs/thumb.md §7): the addresses of the selected test
	 * and of the verdict; 0 in any other image. */
	uint32_t test_case, test_verdict;
	uint64_t stack_bound;     /* the worst-case stack once gyr stack knows it (0: n/a) */
	/* The other cores (docs/cores.md §6): core k's entry part (index into
	 * fns, 0 when it has none), its initial MSP, and its worst-case stack
	 * once gyr stack knows it. */
	uint32_t core_part[4], core_top[4];
	uint64_t core_bound[4];
	/* A loaded core's image (docs/cores.md §11), built before this one and
	 * embedded in it, owned by it; its line in gyr size and gyr stack. */
	struct thumb_image *loaded_img[4];
	char core_line[4][224];
	struct stack_info *stack; /* gyr stack and gyr timing (docs/stack.md §10) */
	/* [security] mpu = "guard" (docs/security.md): the region table and its
	 * MPU encoding; NULL in an image without guards. guard_flash: the bytes
	 * of __mpu, __guard and the startup's calls of __mpu. */
	struct guard_table *guard;
	struct guard_pmsav8 *guard_mpu;
	struct guard_pmp *guard_pmp;   /* an RV32 image's PMP entries instead (docs/security.md §10) */
	/* The second-stage loader (docs/thumb.md §2): the manifest's BOOT2
	 * bytes at boot2_at (DEVICE.flash.start), the flash from their end to
	 * base 0xFF; boot2_size 0 when the image has none (an image for the
	 * simulator, or a part without BOOT2). */
	const uint8_t *boot2;
	uint32_t boot2_at, boot2_size, boot2_code;
	const char *boot2_name;
	/* The C objects linked into the image (docs/thumb.md §17, docs/link.md
	 * §7): NULL when the program calls no C; where each region of them is
	 * (LINK_FLASH after the flash statics, LINK_DATA at the end of .data,
	 * LINK_BSS at the end of .bss). */
	struct link *clink;
	uint32_t c_base[3], c_size[3];
	/* gyr build --lib (docs/thumb.md §18, docs/export.md §6): no vectors,
	 * no startup, the code from 0; each literal word that holds an address
	 * of the image or of a symbol outside it, in address order; the parts
	 * of the exports (indices into fns, in the program's order) and of the
	 * trap hook gyr_trap (0: none); the flash statics' range */
	uint8_t lib;
	struct thumb_reloc *relocs;
	uint32_t nrelocs, caprelocs;
	uint32_t *exports;
	uint32_t nexports;
	uint32_t trap_hook;
	uint32_t ro_start, ro_end;
	const struct thumb_sym *syms;   /* the symbols relocs name */
};

/* Builds the image of ir, which must have passed stage inline with no
 * error, for p->manifest, a Cortex-M part (docs/thumb.md §1). Errors go
 * through diag; the image is NULL when there were any. ir_func.size
 * becomes bytes. opt: from [target] opt, or -1 for the default. */
struct thumb_image *thumb_build(struct ir_program *ir, int opt);
void thumb_free(struct thumb_image *img);
/* Per-source attribution survives inlining. Includes flash constants,
 * excludes the .data image and instructions without a source. */
struct thumb_file_size {
	uint32_t code, flash;
};
struct thumb_file_size *thumb_file_sizes(const struct thumb_image *img, arena *a, uint32_t nfiles);
/* The bytes of the image whose source is one of the files (files[k] for
 * source file k): docs/drivers.md §4, as avr_bytes_of_files. */
uint32_t thumb_bytes_of_files(const struct thumb_image *img, const uint8_t *files, uint32_t nfiles);

/* The relocatable object of a library image (docs/export.md §3), in a;
 * the root file's name for its STT_FILE symbol. 0, or -1 after reporting. */
int thumb_object(const struct thumb_image *img, arena *a, const char *file, struct obj_file *o);

/* Is m a part this backend generates code for (an Arm architecture)? */
int thumb_target(const struct manifest *m);

/* A static's initial value v of type t laid out into b (t->size bytes,
 * zeroed by the caller), little-endian, as the part backends place it:
 * 0, -1 when it cannot be laid out, -2 when it holds a reference. The
 * AArch64 backend uses it too (a Critical<T>'s or an Atomic's value). */
int thumb_lay(struct cval *v, struct type *t, uint8_t *b);

/* A reference in a static's initial bytes: at off, the address of what
 * it refers to (target, the value after cderef; ir_ref_static names its
 * static), ptr bytes wide. */
struct lay_reloc {
	uint32_t off;
	uint8_t ptr;
	const struct cval *target;
};

struct lay_relocs {
	arena *a;
	const uint8_t *base;   /* the static's first byte */
	struct lay_reloc *r;
	uint32_t n, cap;
};

/* thumb_lay that lays out references too: each one's length (a slice's)
 * written, its address left 0 and recorded in rs, for the backend to
 * write once every static has its address. */
int thumb_lay_relocs(struct cval *v, struct type *t, uint8_t *b, struct lay_relocs *rs);

/* Writers (docs/thumb.md §11). */
void thumb_write_hex(const struct thumb_image *img, FILE *out);
void thumb_write_bin(const struct thumb_image *img, FILE *out);
void thumb_write_uf2(const struct thumb_image *img, FILE *out);
/* Where the image's flash starts (boot2_at, else base) and its bytes from
 * there: the second-stage loader, the gap to base, the image. */
uint32_t thumb_flash_start(const struct thumb_image *img);
uint32_t thumb_flash_size(const struct thumb_image *img);
/* Byte k of the flash from thumb_flash_start. */
uint8_t thumb_flash_byte(const struct thumb_image *img, uint32_t k);
void thumb_write_regions(const struct thumb_image *img, FILE *out);
void thumb_print_asm(const struct thumb_image *img, FILE *out);
void thumb_print_bar(const struct thumb_image *img, FILE *out);
void thumb_print_size(const struct thumb_image *img, FILE *out);

/* The image's bytes as runs at their bus addresses: one, or two with a
 * data window (the code, then the flash data at ro_addr); the count. */
struct thumb_run {
	uint32_t addr;
	const uint8_t *bytes;
	uint32_t len;
};
uint32_t thumb_image_runs(const struct thumb_image *img, struct thumb_run run[2]);
/* .ramtext's run address (ramtext_exec, else ramtext_start). */
uint32_t thumb_ramtext_exec(const struct thumb_image *img);
/* The offset into bytes of image address a (code at base, the flash data
 * at ro_addr): a - base without a data window. */
uint32_t thumb_image_off(const struct thumb_image *img, uint32_t a);

/* The image byte at run address a (a part in .ramtext reads its load
 * image), or NULL outside the image. */
const uint8_t *thumb_bytes_at(const struct thumb_image *img, uint32_t a);

/* The fn of the image that holds address pc, or NULL. */
const struct thumb_fn *thumb_fn_at(const struct thumb_image *img, uint32_t pc);

#endif
