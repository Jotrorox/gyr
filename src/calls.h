#ifndef MOTE_CALLS_H
#define MOTE_CALLS_H

#include "resolve.h"

/* The front end's call graph; the specification is docs/calls.md.
 *
 * Runs after the manifest pass, on every function with a body: collects
 * the calls and the static touches of each body as the checker resolved
 * them, then checks two of doc.pdf's rules over the whole program:
 *
 *   - an ISR, and everything it calls, calls only #[isr_safe] functions
 *     and touches no plain static var (§2);
 *   - a function that a runtime entry point reaches may be recursive
 *     only with #[recursive(max_depth = N)] (§3).
 *
 * Returns the number of errors it reported. */
int calls_check(struct program *p);

#endif
