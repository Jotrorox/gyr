#ifndef MOTE_ASYNC_H
#define MOTE_ASYNC_H

#include "ir.h"

#include <stdio.h>

/* Async lowering. The specification is docs/async.md.
 *
 * pass_async turns every async function instance into a state machine:
 * a state struct (a tuple type with a name and its own field offsets:
 * the tag byte, the result, the parameters and the locals live across a
 * suspension point, and the states of the futures it awaits, nested;
 * fields never live at the same time share bytes), a poll function
 * F.poll(s) -> bool and, when something can cancel it, a cancel function
 * F.cancel(s) that closes the affine values it holds. It lowers spawn to
 * static task slots, await on handles, select, Handle.cancel() and
 * .block(), records the task table on the program, and leaves no async
 * instruction behind. It runs after pass_checkfree and returns the number
 * of errors it reported. */

#define ASYNC_MAX_TASKS 8      /* task slots: the micro executor */
#define ASYNC_MAX_SELECT 2     /* arms of one select: the micro executor */
#define ASYNC_MAX_POINTS 125   /* suspension points of one function */
#define ASYNC_MAX_FIELDS 256   /* fields of one state struct */
#define ASYNC_MAX_NEST 32      /* nested states inside one another */
#define EXEC_MAX_WAKERS 32     /* wakers (ready bits) of the full executor */
#define EXEC_MAX_SELECT 16     /* arms of one select on the full executor */
#define EXEC_MAX_LEVELS 3      /* executors: thread mode's, high and mid (docs/exec.md §15) */

/* Tag values (docs/async.md §3). */
#define ASYNC_IDLE 0x00
#define ASYNC_START 0x01
#define ASYNC_POINT0 0x02      /* suspended at point p: ASYNC_POINT0 + p */
#define ASYNC_DONE 0x7f
#define ASYNC_CANCEL 0x80      /* bit: Handle.cancel() was called */

int pass_async(struct ir_program *ir);

/* mote size --tasks: the task table with each state field by field. */
void async_print_tasks(const struct ir_program *ir, FILE *out);

#endif
