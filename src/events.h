#ifndef MOTE_EVENTS_H
#define MOTE_EVENTS_H

#include "ir.h"

#include <stdio.h>

/* The two-waiters check (docs/exec.md §14.6): no event has two waiters at
 * once, on either executor. An event is the waker slot a wait registers
 * in (a call of exec.event.register); the pass follows every task from
 * its root through calls and futures, with what each parameter is bound
 * to, and refuses two tasks, or two instances of one task, that can
 * register in one slot. It runs as stage `events`, after checkfree and
 * before flatten, and returns the errors it reported. */

#define EV_MAX_TASKS 64        /* task contexts: a task per spawn site */
#define EV_MAX_WAITS 512       /* registrations in the whole program */
#define EV_MAX_DEPTH 32        /* calls and futures followed into */
#define EV_MAX_WORK 4000000    /* instructions visited, each round */
#define EV_MAX_MEM 1024        /* places a reference is stored into */
#define EV_MAX_ROUNDS 4        /* walks of every task while a stored reference changes */

int pass_events(struct ir_program *ir);

/* mote size --events: each task's events, as the pass sees them. */
void events_print(struct ir_program *ir, FILE *out);

#endif
