#ifndef GYR_OPT_H
#define GYR_OPT_H

#include "arena.h"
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
 *   (pass_async, async.h: state machines)
 *   pass_inline     inlines calls, replaces slots by registers, folds again
 *
 * With ir->log set (gyr -v), each pass reports what it did there. */

#define OPT_MONO_BUDGET 256              /* default [build] mono_budget */
#define OPT_RANGE_MAX_CELLS (1u << 22)   /* register states of one function: a register past them
					  * is unknown where a block begins (§5) */
#define OPT_INLINE_SMALL 5               /* cost of a function inlined at every call */
#define OPT_INLINE_FLAT 24               /* the same, before async lowering (§9.1) */
#define OPT_INLINE_SPEED 64              /* the same with [target] opt = "speed" (§9) */
#define OPT_INLINE_ONCE_BIG 300          /* cost above which a callee called once from a caller
					  * as large stays a call (§9) */
#define OPT_UNROLL_SITES 8               /* a recursive fn's own calls that get its body once (§9) */
#define OPT_UNROLL_COST 96               /* the cost of a body copied so */
#define OPT_BASE_SITES 16                /* a recursive fn's own calls that get its base case (§9) */
#define OPT_BASE_COST 24                 /* instructions of a base case copied so */
#define OPT_FLAT_FRAME 64               /* slot bytes of a callee kept a call from an async fn (§9.1) */
#define OPT_INLINE_FRAME 16384          /* slot bytes above which two large frames are not summed
					 * by inlining a callee into a caller */
#define OPT_INLINE_MAX_INSNS 65536       /* instructions a function may grow to by inlining */
#define OPT_INLINE_MAX_LIVE_BITS (1u << 26) /* blocks x registers inlining may make on a
					 * microcontroller: half of *_MAX_LIVE_BITS */
#define OPT_SROA_MAX_LEAVES 32           /* scalars of one slot replaced by registers */

int pass_reach(struct ir_program *ir);
int pass_mono(struct ir_program *ir);
int pass_mconst(struct ir_program *ir);
int pass_checks(struct ir_program *ir);
int pass_checkfree(struct ir_program *ir);
void opt_checks_again(struct ir_program *ir, struct ir_func *f);  /* §5, quietly, after opt_speed's CSE */
/* §5's analysis on one function without changing it (the loop versioning
 * of docs/host.md §17 asks it): which instructions compute their exact
 * value (an add, sub or mul that cannot wrap, a cast that keeps its
 * value) and each register's interval before a block's terminator. NULL
 * over OPT_RANGE_MAX_CELLS. Allocated in a. */
struct opt_ranges;
struct opt_ranges *opt_ranges_build(struct ir_program *ir, struct ir_func *f, arena *a);
int opt_ranges_exact(const struct opt_ranges *g, uint32_t b, uint32_t i);
/* 1 and r's bounds at the end of block b when they are known, else 0 */
int opt_ranges_end(const struct opt_ranges *g, uint32_t b, uint32_t r, int64_t *lo, int64_t *hi);
/* the same just before instruction i of block b */
int opt_ranges_at(const struct opt_ranges *g, uint32_t b, uint32_t i, uint32_t r, int64_t *lo,
		  int64_t *hi);
int pass_inline(struct ir_program *ir);   /* inline.c */
int pass_flatten(struct ir_program *ir);  /* inline.c: before async (§9.1) */
/* True when flatten cannot promote a store through address register r,
 * even after inlining its function into a caller. */
int opt_stays_in_memory(const struct ir_func *f, uint32_t r);

/* What a run of the constant folding of pass_mconst did. */
struct opt_fold {
	uint32_t loads, ops, branches, params, results, checks, rmw, statics;
};

/* The constant folding of pass_mconst again (docs/passes.md §4), for
 * pass_inline (§9): the machines' poll and cancel functions count as
 * entry points, no function is dropped, and unreferenced statics are.
 * Quiet: the caller reports st. */
void opt_fold(struct ir_program *ir, struct opt_fold *st);

/* Drops the statics no function references; returns how many. */
uint32_t opt_sweep_statics(struct ir_program *ir);

/* Deletes f's instructions without side effects whose result nobody
 * reads (§4). Returns how many. */
uint32_t opt_dce(struct ir_func *f);

/* gyr size --why: prints the call chain from an entry point that keeps
 * the function named name alive (docs/passes.md §7). Returns 0 when it
 * printed a chain or that the function is not kept, -1 when the program
 * has no function of that name (nothing is printed). */
int opt_why(const struct ir_program *ir, const char *name, FILE *out);

/* gyr size --why, after pass_inline: for each function named name (or
 * merged into one, or an instance of name) that pass_inline removed, a
 * line saying which functions its body went into (docs/passes.md §7). */
void opt_why_inlined(const struct ir_program *ir, const char *name, FILE *out);

/* gyr size --checks: every check pass_checks left, then the total. */
void opt_print_checks(const struct ir_program *ir, FILE *out);

/* gyr size --traps (docs/passes.md §7): opt_block_sites() records the
 * .block() sites before async lowering replaces them (in a);
 * opt_print_traps() prints every trap site of ir (its checks and traps,
 * after async lowering) and those blocks, sorted, then the totals. */
struct opt_site {
	const char *fn;
	span sp;
	int reason;            /* enum ir_trap, or -1 for a .block() */
	uint32_t i;            /* the order it was found in, for ties */
};
struct opt_sites {
	struct opt_site *v;
	uint32_t n, cap;
};
void opt_block_sites(const struct ir_program *ir, arena *a, struct opt_sites *out);
void opt_print_traps(const struct ir_program *ir, const struct opt_sites *blocks, FILE *out);

#endif
