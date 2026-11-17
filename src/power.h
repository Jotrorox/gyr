#ifndef MOTE_POWER_H
#define MOTE_POWER_H

/* Sleep that resets (Phase 3 task 59; the specification is docs/power.md):
 * what the type checker reads of the manifest's POWER, where a static
 * lives (`in R` of a region of MEMORY), the check of those regions and the
 * warning for a static a reset-on-wake sleep forgets, and the kept
 * statics' addresses both images of a part with a loaded core agree on. */

#include "program.h"

#include <stdint.h>

struct ir_program;

/* Does POWER (the device module's constant, read from its literal) say
 * that waking from mode resets the part? */
int power_mode_resets(struct program *p, const char *mode);
/* A call of a #[wake(mode, wake_on)] function (hal.power's sleep) whose
 * mode is a constant variant of such a mode: its type is never
 * (docs/power.md §2). The mode's name, or NULL. */
const char *power_call_resets(struct program *p, const struct node *call);
/* Is `in NAME` of a static no memory space but (perhaps) a region of
 * MEMORY, which power_check checks once the manifest is read? */
int power_region_name(const char *space);
/* The region of MEMORY a static lives in, 1 + its index, or 0 for the
 * one the backend's statics go to (the region holding DEVICE.sram): its
 * `in R`, or for a shared static without one the region SHARED names
 * (docs/power.md §4, docs/cores.md §3). */
int power_static_region(const struct program *p, const struct decl *d);
/* After the manifest pass: every `in R` of a static names a writable
 * region the statics may live in, and the warning of docs/power.md §5.
 * Returns the errors. */
int power_check(struct program *p);
/* The kept statics' addresses (docs/power.md §4): each static of core 0's
 * program in a region other than the statics' own, from the top of that
 * region down; a loaded core's program (lp, or NULL) gets the same
 * address for the same static and leaves its initialisation to core 0's
 * image. Returns the lowest address placed in region k of lp's (its
 * shared statics' bottom: its own statics and stack go below), or 0. */
uint32_t power_place(struct program *p, struct ir_program *ir, struct ir_program *lp, int lp_region);

#endif
