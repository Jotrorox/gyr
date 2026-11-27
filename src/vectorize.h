#ifndef MOTE_VECTORIZE_H
#define MOTE_VECTORIZE_H

#include "ir.h"

/* The stage vectorize (docs/simd.md §12): on a host at opt = "speed", the
 * innermost counted loops of one body block made SIMD code (simd<T, N>
 * registers and intrinsic simd operations, which the stage simd then
 * lowers), or versioned: a copy without the bounds checks a guard before
 * the loop proves. Reports each loop to ir->log. Returns 0. */
int pass_vectorize(struct ir_program *ir);

#endif
