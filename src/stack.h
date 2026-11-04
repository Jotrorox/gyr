#ifndef MOTE_STACK_H
#define MOTE_STACK_H

/* The worst-case stack and cycle analysis: mote stack and mote timing.
 * The specification is docs/stack.md.
 *
 * Reads the AVR backend's records (frames, calls, blocks, loops: avr.h,
 * docs/avr.md §8) and the image's bytes, decoded with avr_decode and
 * timed with avr_cycles (sim_avr.h), the one cycle table of the tree.
 * avr_link runs it once per image, before the side table, which takes
 * its stack depths from it; the result lives in the image's arena. */

#include "avr.h"

#include <stdint.h>
#include <stdio.h>

#define STACK_INF UINT64_MAX      /* cycles or bytes without a bound */
#define STACK_NONE (-1)           /* no static depth (struct stack_part.body) */

enum stack_status {
	STS_EXACT,        /* best = worst */
	STS_DATA,         /* best < worst, both bounded */
	STS_UNBOUNDED,    /* worst unbounded */
	STS_NORETURN,     /* no path reaches a return */
};

/* A loop of a part as the timing saw it (for mote timing FN). */
struct stack_loop {
	uint32_t head;            /* byte address of its head */
	int64_t passes;           /* how often its back edges are taken, -1 unknown */
	uint8_t kind;             /* 0 counted, 1 at most, 2 unknown */
	uint64_t pass_lo, pass_hi;    /* the cycles of one pass */
};

/* Per part of the image (avr_image.fns, same index). */
struct stack_part {
	/* mote stack (docs/stack.md §3) */
	uint32_t frame;           /* ret_addr + pushed + locals */
	uint32_t maxargs;         /* the most stack-argument bytes one of its calls pushes */
	uint64_t depth;           /* the most stack it and its callees use */
	int32_t deep;             /* the calls[] index the deepest path takes, -1: none */
	int64_t body;             /* deepest depth of its body over every context, or STACK_NONE */
	uint8_t fixed;            /* every way reaches it at that one depth */
	uint32_t comp;            /* strongly connected component, numbered callees first */
	uint8_t recursive;        /* in a recursive component */
	uint8_t reached;          /* from main or an interrupt entry */
	uint32_t max_depth;       /* #[recursive(max_depth = N)], 0 if none */
	/* mote timing (docs/stack.md §4) */
	uint64_t best, worst;     /* executed cycles, first instruction to the end of ret */
	uint8_t status;           /* enum stack_status */
	const char *why;          /* STS_UNBOUNDED: the reason */
	int64_t budget;           /* an ISR's budget in cycles, -1 if none */
	struct stack_loop *loops;
	uint32_t nloops;
};

struct stack_info {
	struct stack_part *p;     /* per img->fns */
	uint32_t main_fn;         /* main's index in img->fns */
	uint64_t main_depth;      /* depth(main) */
	uint64_t isr_depth;       /* the deepest interrupt entry's depth, 0 without */
	uint64_t bound;           /* main_depth + isr_depth */
	uint32_t isr_deep;        /* that entry's index, UINT32_MAX without */
	uint32_t *entries;        /* the interrupt entries, in vector order */
	int *entry_vector;        /* their (first) vector numbers */
	uint32_t nentries;
	int cyclic;               /* main reaches a recursive component */
};

/* Analyses img (laid out, records made): sets img->stack and reports
 * recursion without #[recursive(max_depth = N)], a stack that does not
 * fit, ISRs over their budget (warnings; errors with strict) through
 * diag. Returns the number of errors it reported. */
int stack_analyse(struct avr_image *img, uint32_t main_fn, int strict);

/* mote stack: the depth of every entry point and the path to it. */
void stack_print(const struct avr_image *img, FILE *out);

/* mote timing: every part's cycles, or with fn only that part's, with
 * its blocks, loops and calls. Returns -1 when fn names no part. */
int timing_print(const struct avr_image *img, const char *fn, FILE *out);

#endif
