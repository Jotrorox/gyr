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

/* mote lsp's hover (docs/lsp.md §6): when set, the reporting pass calls
 * fn for every binding of a local that holds references and every
 * assignment to one, with the local's decl and the roots it holds there,
 * named as messages name them ("local 'buf'", "static 'BUS'", "the target
 * of parameter 'p'", an interior one followed by " (interior)"), joined
 * by ", ". NULL turns it off. */
typedef void (*roots_observer_fn)(void *ctx, struct decl *local, const char *roots);
void roots_observe(roots_observer_fn fn, void *ctx);

#endif
