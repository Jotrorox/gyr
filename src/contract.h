#ifndef GYR_CONTRACT_H
#define GYR_CONTRACT_H

/* The cpu engine's cycle contract (docs/program.md §17.3): what its
 * contract() says each pin event and loop pass of a routine takes,
 * counted again with the instruction set's own cycle table (stack.c's
 * stack_code_path); a difference is an error at the statement. */

#include "program.h"

#include <stdio.h>

/* Checks the Contract value c of program u (the engine's contract()),
 * keeps gyr timing's lines on u->contract; returns the errors it
 * reported. */
int contract_check(struct program *p, struct prog_use *u, const struct cval *c);

/* gyr timing's contract lines of every loaded program that has them, and for
 * a program in isr mode its jitter from the image's other interrupts (si). */
struct stack_info;
void contract_print(const struct program *p, const struct stack_info *si, FILE *out);

#endif
