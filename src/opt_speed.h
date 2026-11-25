#ifndef MOTE_OPT_SPEED_H
#define MOTE_OPT_SPEED_H

#include "ir.h"

/* Speed-oriented whole-function IR passes (opt = "speed") shared by the
 * 64-bit native host backends (AArch64 and x86-64):
 *
 *   1. Loop-nesting block layout: dominator-based natural loop discovery,
 *      contiguous loop bodies with hot-edge fallthrough, and cold trap
 *      blocks moved to the end of the function.
 *   2. Simple Loop-Invariant Code Motion (LICM): hoists pure, non-trapping
 *      loop-invariant instructions out of single-preheader natural loops.
 *   3. Register-pressure-aware local instruction scheduling: reorders pure
 *      independent instructions within basic blocks to shorten live ranges
 *      and reduce peak register pressure while preserving exact RAW/WAR/WAW
 *      and memory/call ordering.
 *
 * Preserves all ir_verify() invariants. */
void opt_speed_run(struct ir_program *ir);

#endif
