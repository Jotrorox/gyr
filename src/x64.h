#ifndef MOTE_X64_H
#define MOTE_X64_H

/* The x86-64 native host backend (Phase 4, Task 69).
 *
 * Consumes Mote IR after the middle-end passes and emits native x86-64
 * machine code packaged into a Linux ELF64 executable or shared library
 * (via src/elf64.h), supporting System V AMD64 ABI and Win64 ABI mode.
 *
 *   src/x64_enc.h/.c  table-driven x86-64 encoder and disassembler
 *   src/x64.c         driver, calling convention (SysV64 & Win64), frames
 *   src/x64_ra.c      liveness analysis and linear-scan register allocator
 *   src/x64_sel.c     IR instruction selection and two-operand lowering
 *   src/x64_rt.c      _start entry stub, trap handler, runtime helpers
 *   src/x64_out.c     branch relaxation, RIP-relative linking, ELF64 output */

#include "arena.h"
#include "elf64.h"
#include "host.h"
#include "ir.h"

#include <stdint.h>
#include <stdio.h>

/* Build option flags for x64_build(). */
enum x64_flags {
	X64_F_DYNAMIC   = 1u << 0, /* emit dynamic ELF64 with PT_INTERP & GLOB_DAT GOT */
	X64_F_SHARED    = 1u << 1, /* emit ET_DYN shared library (.so) */
	X64_F_DEBUG     = 1u << 2, /* emit ELF64 section headers & .symtab */
	X64_F_OPT_SIZE  = 1u << 3, /* optimize for code size */
	X64_F_OPT_SPEED = 1u << 4, /* optimize for speed */
};

enum x64_fn_kind {
	X64F_START,   /* _start entry point */
	X64F_FUNC,    /* compiled IR function */
	X64F_RUNTIME, /* trap handler, helpers */
};

struct x64_block {
	uint32_t ir;
	uint64_t start, end; /* virtual addresses [start, end) */
};

struct x64_mi;

struct x64_fn {
	const char *name;
	struct ir_func *ir;
	uint8_t kind;         /* enum x64_fn_kind */
	uint8_t exported;     /* exported in .dynsym for shared libraries */
	uint64_t vaddr;       /* final virtual address in .text */
	uint32_t text_off;    /* byte offset inside .text */
	uint32_t size;        /* encoded byte length */
	uint32_t frame_size;  /* stack bytes allocated (locals + spills + outgoing) */
	uint32_t saved_gprs;  /* bitmask of pushed callee-saved GPRs */
	uint32_t saved_xmms;  /* bitmask of saved callee-saved XMMs (Win64) */
	uint32_t spill_bytes; /* bytes used by register spills */
	struct x64_block *blocks;
	uint32_t nblocks;
	/* Pre-link machine instructions (valid during codegen). */
	struct x64_mi *mi;
	uint32_t nmi, capmi;
	uint32_t nlabels;
	uint32_t *label_at;   /* label -> mi index */
};

enum x64_sect {
	X64S_RODATA = 0,
	X64S_DATA   = 1,
	X64S_BSS    = 2,
};

struct x64_static {
	struct ir_static *ir;
	const char *name;
	uint8_t sect;         /* enum x64_sect */
	uint32_t align;
	uint64_t vaddr;       /* final virtual address */
	uint32_t off;         /* offset within its section */
	uint32_t size;        /* byte size */
	uint8_t *init;        /* initial bytes (NULL for .bss) */
};

struct x64_image {
	arena a;
	const struct host_manifest *hm;
	unsigned flags;
	uint8_t win64;        /* 1 when hm->abi == HOST_ABI_WIN64 */

	struct x64_fn *fns;
	uint32_t nfns, capfns;
	struct x64_static *statics;
	uint32_t nstatics, capstatics;

	/* Dynamic linking metadata. */
	const char **needed;
	uint32_t nneeded;
	const char **imports;
	uint32_t nimports;

	/* Final section bytes and virtual addresses. */
	uint64_t base_vaddr;
	uint64_t entry_vaddr;
	uint64_t text_vaddr;
	uint64_t rodata_vaddr;
	uint64_t got_vaddr;
	uint64_t data_vaddr;
	uint64_t bss_vaddr;

	uint8_t *text;
	uint64_t text_size;
	uint8_t *rodata;
	uint64_t rodata_size;
	uint8_t *data;
	uint64_t data_size;
	uint64_t bss_size;

	/* Complete packaged ELF64 file buffer (for Elf64 hosts). */
	struct elf64_buf elf;

	uint32_t trap_sites;
	uint8_t has_data_stacks;
};

/* Builds a complete x86-64 image for IR program `ir` targeting host `hm`.
 * Returns NULL if an error is reported through diag. Free with x64_free(). */
struct x64_image *x64_build(struct ir_program *ir, const struct host_manifest *hm, unsigned flags);

/* Releases all memory owned by img. */
void x64_free(struct x64_image *img);

/* Writes the packaged ELF64 image to a FILE* or path (0 on success, -1 on error). */
int x64_write_fp(const struct x64_image *img, FILE *fp);
int x64_write_file(const struct x64_image *img, const char *path);

/* Prints a disassembled listing of every function in img. */
void x64_print_asm(const struct x64_image *img, FILE *out);

/* Prints a per-function and per-section size summary. */
void x64_print_size(const struct x64_image *img, FILE *out);

#endif
