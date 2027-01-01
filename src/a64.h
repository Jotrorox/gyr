#ifndef GYR_A64_H
#define GYR_A64_H

/* The AArch64 native host backend (Phase 4, Task 79).
 *
 * Consumes Gyr IR after the middle-end passes and emits native AArch64
 * machine code packaged into either:
 *   - Linux AArch64 ELF64 (static, dynamic, or shared library via elf64.h),
 *   - relocatable Mach-O (macOS, iOS device or iOS Simulator) or ELF64
 *     (Linux) objects for an external linker, or
 *   - macOS Apple Silicon Mach-O 64 (PIE executable or dylib via macho.h,
 *     automatically ad-hoc code signed via sign.h).
 *
 * Files:
 *   src/a64_enc.h/.c  AArch64 fixed-width instruction encoder & disassembler
 *   src/opt_speed.h/.c shared opt = "speed" IR passes (LICM, layout, schedule)
 *   src/a64.h         the a64_image record and public backend API
 *   src/a64_impl.h    internal codegen, ABI, symbol, and fixup structures
 *   src/a64.c         driver, AAPCS64 / Darwin ABI, frame layout, helpers
 *   src/a64_ra.c      backward liveness and linear-scan register allocator
 *   src/a64_sel.c     IR instruction selection & --check-roots instrumentation
 *   src/a64_rt.c      _start entry, data stacks, SIGSEGV guard, trap, helpers
 *   src/a64_out.c     two-pass linker, ELF64/Mach-O emission, asm/size dump */

#include "arena.h"
#include "host.h"
#include "ir.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum host_build_flags {
	HOST_OPT_LINES       = 1u << 11, /* relocatable native symbol archive */
	HOST_OPT_MEASURE     = 1u << 10, /* collect main stack bound for library reports */
	HOST_OPT_SPEED       = 1u << 0,
	HOST_OPT_DEBUG       = 1u << 1,
	HOST_OPT_CHECK_ROOTS = 1u << 2,
	HOST_OPT_LIB         = 1u << 3,
	HOST_OPT_DYNAMIC     = 1u << 4,
	HOST_OPT_TEST        = 1u << 5,
	HOST_OPT_BENCH       = 1u << 6,
	HOST_OPT_STATICS     = 1u << 7, /* gyr run --statics (docs/host.md §10) */
	HOST_OPT_SHARED      = 1u << 8, /* with LIB: a .so or .dylib (docs/export.md §11) */
	HOST_OPT_PROF        = 1u << 9, /* gyr prof's profiling image (docs/prof.md §2) */
};

enum host_section {
	HOST_SECT_RODATA = 0,
	HOST_SECT_DATA   = 1,
	HOST_SECT_BSS    = 2,
};

/* Where a value lives in a function's body, for the DWARF of a host image
 * (docs/debug.md §14): in one register or a pair (a fat reference's
 * pointer and length), by DWARF register number, or in the frame, bytes
 * above the stack pointer the prologue leaves. */
enum host_loc_kind { HOST_LOC_NONE = 0, HOST_LOC_REG = 1, HOST_LOC_FRAME = 2 };
struct host_loc {
	uint8_t kind;     /* enum host_loc_kind */
	uint8_t n;        /* HOST_LOC_REG: 1 or 2 registers */
	uint16_t r[2];    /* DWARF register numbers */
	uint32_t off;     /* HOST_LOC_FRAME */
};

struct host_func_rec {
	const char *name;
	uint64_t vaddr;
	uint32_t size;
	uint32_t stack_frame;
	int is_export;
	uint32_t instrs;  /* encoded instruction count, or zero to decode x86-64 on demand */
	uint64_t depth;   /* an export's worst-case stack, UINT64_MAX unbounded (library mode) */
	struct ir_func *ir_fn;
	/* HOST_OPT_DEBUG (docs/debug.md §14): the frame pointer minus fb_off is
	 * the stack pointer after the prologue; body, the first instruction
	 * after the prologue and the parameters' moves; per IR register and
	 * slot of ir_fn, where it lives (NULL: not recorded). */
	uint32_t fb_off;
	uint64_t body;
	struct host_loc *regs;
	uint32_t *slots;
};

struct host_static_rec {
	const char *name;
	uint64_t vaddr;
	uint32_t size;
	uint8_t section; /* enum host_section */
};

struct host_line_rec {
	uint64_t vaddr;
	uint32_t file;
	uint32_t line;
	uint32_t col;
	span sp;   /* the IR's place, line and col's */
};

/* A call of the trap helper: the bl's address, the reason (enum ir_trap)
 * and the IR's place. A test image's trap prints the bl's offset from
 * .text, which gyr test looks up here (docs/tools.md §2.8). */
struct host_trap_rec {
	uint64_t vaddr;
	uint8_t reason;
	span sp;
};

/* Common output record shared by the host backends. */
struct a64_image {
	arena a;
	const struct host_manifest *host;

	/* Complete packaged executable or shared library image (ELF64 / Mach-O). */
	uint8_t *bytes;
	size_t size;
	uint64_t entry_vaddr;

	/* Raw section contents and their final virtual addresses. */
	uint8_t *text;
	size_t text_size;
	uint64_t text_vaddr;

	uint8_t *rodata;
	size_t rodata_size;
	uint64_t rodata_vaddr;

	uint8_t *data;
	size_t data_size;
	uint64_t data_vaddr;

	size_t bss_size;
	uint32_t wasm_pages, wasm_max_pages, wasm_data;  /* linear memory limits and initial data */
	uint64_t bss_vaddr;

	uint64_t got_vaddr;
	uint32_t nimports;
	const char **imports;

	uint32_t nfuncs;
	struct host_func_rec *funcs;

	uint32_t nstatics;
	struct host_static_rec *statics;

	uint32_t nlines;
	struct host_line_rec *lines;

	uint32_t ntraps;
	struct host_trap_rec *traps;

	int is_dynamic;
	int is_lib;       /* a relocatable object for the host's C toolchain (docs/export.md §10) */
	int is_shared;    /* with is_lib: a shared library, ET_DYN or MH_DYLIB (docs/export.md §11) */
	const char **needed;   /* the libraries the loader loads first (docs/host.md §19) */
	uint32_t nneeded;
	const char *loader;    /* PT_INTERP's, LC_LOAD_DYLINKER's: NULL for a static image */
	const char *soname;    /* a shared library's DT_SONAME or LC_ID_DYLIB */
	uint32_t nrelocs; /* its relocations */
	int object_lines;
	int check_roots;

	/* docs/host.md §13: the data stacks' region _start maps (0: none), its
	 * guard pages; --check-roots' main stack: its bound (0: unbounded), the
	 * bytes below its top, its guard. */
	uint64_t ds_region;
	uint32_t tls_connections;   /* [memory] tls's, or tls.mem's own (docs/tls.md §7) */
	uint32_t ds_guards, ds_guard;
	uint64_t stack_bound, stack_size, stack_guard;

	/* docs/threads.md §7, §8: each thread program's stack (its bound, 0:
	 * unbounded; the bytes mapped; the guard) and block (header and
	 * statics; the statics' bytes; those initialised from its template). */
	uint32_t nthreads;
	uint32_t thread_header;   /* a block's header bytes; 0: the AArch64 backend's */
	struct a64_thread_rec {
		const char *name;
		uint64_t bound, stack, guard;
		uint32_t block, statics, init;
	} threads[16];
};

/* Builds a complete AArch64 native host image for IR program `ir` targeting `hm`.
 * ident: a Mach-O's signature identifier, the last part of the path its
 * file will have (docs/host.md §11; NULL: "a.out"). Returns NULL if an
 * error is reported via diag. Free with a64_image_free(). */
struct a64_image *a64_build(struct ir_program *ir, const struct host_manifest *hm, unsigned flags,
			    const char *ident);

/* Releases all memory owned by an a64_image. */
void a64_image_free(struct a64_image *img);

/* Disassembles every function in img in arm64 objdump-style format. */
void a64_print_asm(const struct a64_image *img, FILE *out);

/* Prints a per-function, per-static, and per-section byte size summary. */
void a64_print_size(const struct a64_image *img, FILE *out);

#endif
