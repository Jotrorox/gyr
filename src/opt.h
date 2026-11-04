#ifndef MOTE_OPT_H
#define MOTE_OPT_H

#include "ir.h"

#include <stdio.h>

/* The whole-program passes. The specification is docs/passes.md.
 *
 * Each pass takes the IR program, changes it in place, leaves an IR the
 * verifier accepts, and returns the number of errors it reported (through
 * diag). They run in this order, each only if the ones before it reported
 * nothing:
 *
 *   pass_reach      lowers what the entry points reach and drops the rest
 *   pass_mono       instantiates reached generics, merges identical ones
 *   pass_mconst     folds constants and manifest facts into immediates
 *   pass_checks     deletes the checks a range analysis proves
 *   pass_checkfree  refuses a #[checkfree] function that still has one
 *
 * With ir->log set (mote -v), each pass reports what it did there. */

#define OPT_MONO_BUDGET 256              /* default [build] mono_budget */
#define OPT_RANGE_MAX_CELLS (1u << 22)   /* register states of one function */

int pass_reach(struct ir_program *ir);
int pass_mono(struct ir_program *ir);
int pass_mconst(struct ir_program *ir);
int pass_checks(struct ir_program *ir);
int pass_checkfree(struct ir_program *ir);

/* mote size --why: prints the call chain from an entry point that keeps
 * the function named name alive (docs/passes.md §7). Returns 0 when it
 * printed a chain or that the function is not kept, -1 when the program
 * has no function of that name (nothing is printed). */
int opt_why(const struct ir_program *ir, const char *name, FILE *out);

/* mote size --checks: every check pass_checks left, then the total. */
void opt_print_checks(const struct ir_program *ir, FILE *out);

#endif
