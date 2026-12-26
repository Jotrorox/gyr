#ifndef GYR_OPT_SPEED_H
#define GYR_OPT_SPEED_H

#include "ir.h"

/* Speed-oriented whole-function IR passes (opt = "speed") shared by the
 * host backends. Preserves all ir_verify() invariants. */
void opt_speed_run(struct ir_program *ir);

/* Size-oriented subset after async lowering and inlining. */
void opt_size_run(struct ir_program *ir);

/* Pre-vectorization cleanup (LICM, memfwd, promote, niche, copyprop,
 * opt_checks_again) so loops become countable and clean before pass_vectorize. */
void opt_pre_vectorize(struct ir_program *ir);

/* A chain of single-use comparisons of one register with constants.
 * The native search pass and Wasm table selector use the same proof. */
#define OPT_SWITCH_MAX 256u
struct opt_case {
	int64_t k;
	uint32_t to, from;
};

struct opt_switch {
	struct opt_case cases[OPT_SWITCH_MAX];
	uint32_t n, reg, end;
	int64_t low;
	uint32_t width;  /* nonzero for a dense table indexed by an i32 */
};

int opt_switch_chain(const struct ir_func *f, uint32_t b, const uint32_t *nuse, const uint32_t *npred,
		     const uint8_t *used, struct opt_switch *s);

#endif
