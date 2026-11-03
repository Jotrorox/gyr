#ifndef MOTE_ROOTS_H
#define MOTE_ROOTS_H

#include "resolve.h"

#include <stdio.h>

/* Root inference and truncation points. The specification is
 * docs/roots.md; this pass implements it and nothing else.
 *
 * Runs after types_check() reported no error. Every function with a body
 * is lowered once to a control-flow graph of root operations; a worklist
 * over that graph computes, for every program point, which roots each
 * tracked location may hold. Function summaries (what a call returns,
 * stores, truncates) are iterated over the whole program to a fixpoint,
 * then one reporting pass checks the store, return, escape, spawn and
 * truncation rules and specialises every call for its root pattern.
 *
 * With dump set, prints each function's summary and instances to out.
 * Returns the number of errors reported. */
int roots_check(struct program *p, int dump, FILE *out);

#endif
