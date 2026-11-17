#ifndef MOTE_RV32_H
#define MOTE_RV32_H

/* The RV32 backend: RV32I and RV32E with M, A, C and Zba/Zbb/Zbs as the
 * part's manifest lists them. The specification is docs/rv32.md.
 *
 * It consumes the IR after stage inline, as the Thumb backend does, and
 * fills the same record, struct thumb_image (thumb.h), with thumb_image.rv
 * set: the driver, mote size, mote stack and mote timing, the ELF writer
 * and the simulator's loader read one record for every part on a 32-bit
 * bus. thumb_build hands a RISC-V part's program to rv32_build, and
 * thumb_print_asm prints such an image's instructions with rv32_print_insn.
 *
 * rv32.c holds the emission interface, the calling convention, frames and
 * the driver; rv32_sel.c instruction selection; rv32_ra.c liveness and the
 * linear-scan allocator; rv32_rt.c the startup, the trap entry with its
 * jump table, the trap handler and the helpers; rv32_out.c the encoder,
 * the compressed forms, relaxation, layout, the records and the listing. */

#include "ir.h"
#include "manifest.h"

#include <stdint.h>
#include <stdio.h>

struct thumb_image;

/* Is m a part this backend generates code for (arch Rv32)? */
int rv32_target(const struct manifest *m);
/* Builds the image of ir for p->manifest, a RISC-V part with RISCV
 * (docs/manifest.md §24); NULL after errors. opt as thumb_build's. */
struct thumb_image *rv32_build(struct ir_program *ir, int opt);
/* The image of a loaded core's program (docs/cores.md §11, docs/rv32.md
 * §16): view is the part's manifest as that core sees it (its code region
 * as flash and SRAM, RISCV.boot its vectors, RISCV.stack the top of its
 * own stack, view->view_core its CORES section), its statics from
 * statics_base. */
struct thumb_image *rv32_build_view(struct ir_program *ir, int opt, const struct manifest *view,
				    uint32_t statics_base);
/* One instruction of the listing (docs/rv32.md §9) at run address a, its
 * bytes at b: as llvm-objdump -d -M no-aliases prints it. Returns its
 * length. thumb_print_asm prints an RV32 image's parts with it. */
uint32_t rv32_print_insn(const uint8_t *b, uint32_t a, FILE *out);

struct obj_file;
/* The relocatable object of a library image (docs/rv32.md §15,
 * docs/export.md §7), in a; the root file's name for its STT_FILE symbol.
 * 0, or -1 after reporting. */
int rv32_object(const struct thumb_image *img, arena *a, const char *file, struct obj_file *o);

/* ---- the encoder (rv32_out.c), for the unit test of the compressed forms -------- */

/* The 32-bit encoding of base instruction op (enum rv_op, sim_rv32.h) with
 * its fields as struct rv_insn has them; 0 for fields its format cannot
 * hold. */
uint32_t rv32_encode(int op, int rd, int rs1, int rs2, int32_t imm, unsigned csr);
/* The compressed form of that instruction, when RV32C has one and e (an
 * RV32E core) allows its registers: its 16-bit encoding, else 0. Branches
 * and jumps take their offset in imm. */
uint16_t rv32_compress(int op, int rd, int rs1, int rs2, int32_t imm);
/* The table the pass walks: how many compressed forms it knows, and each
 * one's name. */
unsigned rv32_cforms(void);
const char *rv32_cform_name(unsigned k);
/* The form (an index below rv32_cforms()) rv32_compress chose for the
 * instruction, or -1. */
int rv32_cform_of(int op, int rd, int rs1, int rs2, int32_t imm);

#endif
