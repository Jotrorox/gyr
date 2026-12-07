#ifndef GYR_STACKS_H
#define GYR_STACKS_H

#include "resolve.h"

#include <stdio.h>

/* Data stacks: the specification is docs/stacks.md.
 *
 * Runs after calls_check() (it needs the manifest's capabilities, gyr.toml's
 * [memory] data and the constants comptime computed), on the functions an
 * entry point reaches. It finds every growing array ([T; >..], [T; >..<])
 * a function declares, resolves what each push and each call that grows
 * an array pushes onto, works out which arrays can be live and growing at
 * once (the one-on-top rule, §3), colours them onto as few stacks as that
 * allows, bounds each array's element count (§4) and splits the region
 * among the stacks (§5). p->stacks holds the result for the IR's lowering
 * (docs/ir.md §4) and for gyr size --stacks. Returns the number of errors
 * it reported. */
int stacks_check(struct program *p);

#define DS_MAX_STACKS 16      /* data stacks per program */
#define DS_HOST_REGION_MAX (1u << 30)  /* the span of a host's array view (docs/host.md §13.1) */
#define DS_HOST_RESERVE_MAX (1ull << 40) /* a host's reservation of one checked stack */
#define DS_MAX_VALUES 256     /* growing arrays per program */
#define DS_MAX_FN_VALUES 64   /* growing arrays per function */
#define DS_INF UINT32_MAX     /* an unbounded count or size */
#define DS_RET 31             /* bit of a function's result in ds_pushed() */

enum { DSV_VALUE, DSV_RET, DSV_REF };

/* A local the lowering needs to know about: a growing array the function
 * declares (DSV_VALUE), the local a function returning a growing array
 * returns (DSV_RET: it is the caller's array, built in place), or a local
 * reference through which something is pushed (DSV_REF: onto stack, or,
 * when param >= 0, onto what that parameter points to). */
struct ds_value {
	struct decl *decl;
	struct node *fn;
	uint8_t kind;
	int8_t param;          /* DSV_REF to a parameter's array; else -1 */
	uint8_t stack;
	uint8_t max_check;     /* each push compares the length with max */
	uint8_t held;          /* live across an await (§3.4) */
	struct type *elem;
	uint32_t count;        /* elements it can reach (§4); DS_INF unknown */
	uint32_t max;          /* max = N; 0 without */
	uint32_t bytes;        /* its part of the stack: padding, length and
				* elements; DS_INF unbounded */
};

struct ds_stack {
	uint64_t base, share;  /* in the region: offset and bytes (on an AArch64 host a
				* checked stack's share is its reservation) */
	uint64_t guard_at;     /* with ds_info.guard: where its guard starts, the stack's end */
	uint32_t need;         /* proven high-water mark; DS_INF for a checked stack */
	uint8_t checked;       /* every push compares the top with the limit */
	const char *pinned;    /* a named stack of [memory] stacks: its name (§11.1) */
	const struct node *pool;  /* the async fn whose #[pool(dynamic)] it holds */
	uint32_t nvalues;
};

struct ds_info {
	struct ds_value *v;    /* values of every kind, in function and declaration order */
	uint32_t nv;
	struct ds_stack s[DS_MAX_STACKS];
	uint32_t ns;
	uint64_t region;       /* bytes the region static holds (the shares), or an AArch64
				* host's mapping (the reservations and their guards) */
	uint64_t declared;     /* [memory] data, or the default (§5); on an AArch64 host
				* each checked stack's reservation */
	uint8_t reserved;      /* an AArch64 host: each stack a reservation of address space,
				* its guard the bound, no compares (docs/host.md §13.1) */
	uint8_t from_toml;     /* declared by gyr.toml */
	uint8_t has_region;    /* a part with datastacks: shares and the region exist */
	uint8_t align;         /* a value's header is aligned to this (1 or 4) */
	uint32_t guard;        /* [security] mpu = "guard": the bytes of the guard above each
				* stack (docs/security.md §3); 0: none */
	/* Per function with a body that pushes through a parameter or its
	 * result: the bits of ds_pushed(). */
	struct node **pfn;
	uint32_t *pmask;
	uint32_t npfn;
};

/* The entry of a local (a growing array, a returned local, a reference
 * pushed through) or NULL. */
const struct ds_value *ds_value_of(const struct program *p, const struct decl *d);

/* The parameters of fn a push may reach through (bit i: parameter i, a
 * reference to a growing array; bit DS_RET: the array fn returns). The
 * lowering makes one instance of fn per stack (and max) of each. */
uint32_t ds_pushed(const struct program *p, const struct node *fn);

/* Growing-array reference slots inside a type (&[T; >..], or a struct/tuple
 * containing them, directly or through references). */
uint32_t ds_gref_count(const struct type *t);
int ds_gref_field_offset(const struct type *agg, const char *name, uint32_t *off);
int ds_gref_elem_offset(const struct type *agg, uint32_t idx, uint32_t *off);
int ds_has_mut_gref(const struct type *t);

/* gyr size --stacks (docs/stacks.md §6). */
void stacks_print(const struct program *p, FILE *out);

#endif
