#ifndef MOTE_X64_H
#define MOTE_X64_H

/* The x86-64 native host backend (Phase 4, task 69; docs/x64.md).
 *
 * Takes the IR after the middle end and makes a Linux x86-64 static ELF64
 * executable (System V AMD64), as the AArch64 backend makes its images:
 * the same struct a64_image (a64.h), which the driver reads for mote run's
 * statics, mote test's trap sites and the dumps.
 *
 *   src/x64_enc.h/.c  the table-driven encoder and disassembler
 *   src/x64.c         driver, the convention, statics, frames
 *   src/x64_ra.c      liveness and the linear-scan allocator
 *   src/x64_sel.c     instruction selection
 *   src/x64_simd.c    std.simd on SSE2, SSE4.2 and AVX2
 *   src/x64_rt.c      _start and the runtime helpers
 *   src/x64_out.c     branch relaxation, linking, the ELF64 image, dumps */

#include "a64.h"
#include "host.h"
#include "ir.h"

#include <stdio.h>

/* Builds the image of ir for host hm; flags are a64.h's HOST_OPT_*; ident
 * a DLL's file name, its export directory's (HOST_OPT_LIB on Windows,
 * docs/windows.md §3.4), else NULL. NULL after errors reported through
 * diag. Free with a64_image_free(). */
struct a64_image *x64_build(struct ir_program *ir, const struct host_manifest *hm, unsigned flags,
			    const char *ident);

/* The listing (llvm-objdump's Intel syntax) and the size table. */
void x64_print_asm(const struct a64_image *img, FILE *out);
void x64_print_size(const struct a64_image *img, FILE *out);

#endif
