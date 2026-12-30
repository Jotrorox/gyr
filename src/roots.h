#ifndef GYR_ROOTS_H
#define GYR_ROOTS_H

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

/* roots_check_quiet(): the same pass, its rules' errors computed and not
 * reported (the test flag --no-root-check, docs/host.md §13.3); its limits'
 * errors still are. Returns the number of errors reported. */
int roots_check_quiet(struct program *p);

/* A store through a reference (docs/host.md §13.3): the assignment and the
 * roots of the place it writes, at that point, as the reporting round finds
 * them; --check-roots checks each against the current extent of its
 * roots. A root that is no static and no local of the function (a
 * parameter's target, data behind one, a temporary, "a static") has no
 * extent the function knows: `other`. */
#define ROOTS_SITE_MAX 4
enum { RSR_STATIC, RSR_LOCAL };
struct root_ref {
	uint8_t kind;          /* RSR_* */
	uint8_t interior;
	struct decl *decl;
};
struct root_site {
	const struct node *at;  /* the N_ASSIGN */
	struct root_ref r[ROOTS_SITE_MAX];
	uint8_t n;
	uint8_t other;          /* some root has no extent here, or more than ROOTS_SITE_MAX */
	const char *names;      /* every root as messages name them, joined by ", " */
};
struct root_sites {
	struct root_site *s;   /* sorted by at */
	uint32_t n, cap;
};

/* The site of the assignment at, or NULL. */
const struct root_site *roots_site(const struct program *p, const struct node *at);

/* The language server's session-local summary store. Disabling releases
 * it. Hits count modules reused since enabling, including cycle members. */
void roots_cache_enable(int on);
uint32_t roots_cache_hits(void);

/* gyr lsp's hover (docs/lsp.md §6): when set, the reporting pass calls
 * fn for every binding of a local that holds references and every
 * assignment to one, with the local's decl and the roots it holds there,
 * named as messages name them ("local 'buf'", "static 'BUS'", "the target
 * of parameter 'p'", an interior one followed by " (interior)"), joined
 * by ", ". NULL turns it off. */
typedef void (*roots_observer_fn)(void *ctx, struct decl *local, const char *roots);
void roots_observe(roots_observer_fn fn, void *ctx);

#endif
