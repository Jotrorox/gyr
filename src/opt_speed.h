#ifndef GYR_OPT_SPEED_H
#define GYR_OPT_SPEED_H

#include "ir.h"

/* Speed-oriented whole-function IR passes (opt = "speed") shared by the
 * 64-bit native host backends (AArch64 and x86-64); docs/host.md §17 is
 * their specification. Preserves all ir_verify() invariants. */
void opt_speed_run(struct ir_program *ir);

/* Size-oriented subset after async lowering and inlining on RV32. */
void opt_size_run(struct ir_program *ir);

#endif
