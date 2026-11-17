#ifndef MOTE_LOADED_H
#define MOTE_LOADED_H

/* A core another core loads (the ESP32-C6's LP core, Phase 3 task 59):
 * its block's program built as an image of its own in its code region,
 * under its CORES section, and embedded in core 0's image as the flash
 * constant core.NAME.start() copies. The specification is docs/cores.md
 * §11 and docs/rv32.md §16. */

#include "ir.h"
#include "program.h"

struct thumb_image;

/* The kept statics' addresses (docs/power.md §4) and each loaded core's
 * image (li[k], NULL for a core without one), its bytes put into ir's
 * @core.NAME.image. Returns the errors. */
int loaded_build(struct program *p, struct ir_program *ir, int opt, struct thumb_image *li[4]);
/* Gives core k's image to img (which frees it) and writes its line of
 * mote size and mote stack. */
void loaded_attach(struct thumb_image *img, struct thumb_image *lk, int k);

#endif
