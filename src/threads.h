#ifndef GYR_THREADS_H
#define GYR_THREADS_H

#include "resolve.h"

/* Threads on a host, the front end's part; the specification is
 * docs/threads.md.
 *
 * threads_check runs after host_check, on a host whose manifest has
 * CAPS.threads: it collects every #[thread] fn of the program's modules
 * into p->threads (thread program K is p->threads[K - 1]) and holds each
 * to its form (§1). calls_check then refuses a thread fn named other
 * than as thread.spawn's argument, an unsupported queue payload,
 * and a static two programs reach (docs/calls.md §7). Returns the number
 * of errors. */
int threads_check(struct program *p);

/* Only standalone owners of independent host mappings can move through
 * qput/qget. qpoll would overwrite a live owner. */
int threads_owner(const struct type *t);

/* Whether fn node x is a #[thread] fn. */
int threads_is_thread(const struct node *x);

/* The thread program of #[thread] fn x (1-based), or 0. */
uint32_t threads_index(const struct program *p, const struct node *x);

/* What the result of thread fn x is: 0 nothing or never, 1 an i64 (a
 * thread.blocking fn, docs/threads.md §5.2). */
int threads_gives_value(const struct node *x);

#endif
