#ifndef GYR_HOST_DBG_H
#define GYR_HOST_DBG_H

/* The DWARF of a host image and gyr debug's printers for it (Phase 4,
 * task 85, docs/debug.md §14): every Gyr type the program's functions and
 * statics use, each function with its variables where the allocator put
 * them, each async function's state struct as a named type with the
 * task's locals, and the await chain as inlined subroutines, encoded by
 * src/dwarf64.c; in a Linux image's ELF64 file (non-allocated sections),
 * or for a Mach-O in a dSYM bundle beside it (PROG.dSYM, §14.3). */

#include "a64.h"
#include "dwarf64.h"
#include "elf64.h"

#include <stdio.h>

/* The image's DWARF into out (memory of a). x86 selects the x86-64
 * register numbers and a byte line unit. 0, or -1 after reporting. */
int host_dbg_build(arena *a, const struct a64_image *img, const struct ir_program *ir, int x86,
		   struct dwarf64_bundle *out);

/* The same as an ELF64 writer's extra sections (*sects in a's memory). */
int host_dbg_elf(arena *a, const struct a64_image *img, const struct ir_program *ir, int x86,
		 struct elf64_extra_sect **sects, uint32_t *n);

/* PATH.dSYM/Contents/Resources/DWARF/NAME beside the Mach-O image written
 * at path (img->bytes): an MH_DSYM file with the image's UUID and
 * segments and a __DWARF segment (§14.3). If bundle is set, the dSYM
 * sits beside the entire app bundle. 0, or -1 after reporting. */
int host_dbg_dsym(const struct a64_image *img, const struct ir_program *ir, const char *path, const char *bundle);

/* gyr debug's pretty-printer file for gdb (lldb set: for lldb), in the
 * debugger's own command language, no Python (§14.4). */
void host_dbg_printers(FILE *out, const struct a64_image *img, const struct ir_program *ir,
		       int lldb);

#endif
