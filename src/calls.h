#ifndef GYR_CALLS_H
#define GYR_CALLS_H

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
 *     only with #[recursive(max_depth = N)] (§3);
 *   - every `return e from f` runs inside an active f: the functions
 *     between them form f's chain, which crosses no ISR, spawn or await
 *     (§5).
 *
 * Returns the number of errors it reported. On success, p->rfrom holds
 * the chains for the IR's lowering (docs/ir.md §2, "return … from"). */
int calls_check(struct program *p);

/* Append a suite's source, body and initializer digests to record. Set
 * skip[i] for tests unaffected by edits since the last successful record. */
struct cache_buf;
void calls_affected(struct program *p, uint32_t first_file, struct cache_buf *record,
		    const uint8_t *old, size_t nold, const struct node *const *tests,
		    uint32_t count, uint8_t *skip);

/* The function x.name() calls for an x of type t in module from, as the
 * checker found it (find_method), or NULL. */
struct type;
struct decl *calls_method(struct module *from, struct type *t, const char *name);

/* Whether static d is declared shared (`static S: shared T`, `static
 * shared S: T`; docs/cores.md §3). */
int calls_shared_decl(const struct decl *d);

/* One role of a function in a `return … from` chain (§5): a member of
 * target's chain (its IR result is Result<T, payload>, T its own), or
 * the target itself (is_target; wrap: payload is the E of its result
 * Result<T, E>, so the value it returns is Err(payload)). */
struct rfrom {
	struct node *fn;
	struct node *target;
	struct type *payload;
	uint8_t is_target, wrap;
};

/* The member role of fn, or its target role (is_target), in p->rfrom;
 * NULL when it has none. */
const struct rfrom *rfrom_find(const struct program *p, const struct node *fn, int is_target);

#endif
