#ifndef GYR_OPT_ALIAS_H
#define GYR_OPT_ALIAS_H

#include "arena.h"
#include "ir.h"

/* Which array a register's address is in, and what may change the length
 * of a `[T; ..N]` (a capacity array, and every growing array's view): the
 * facts the range analysis (docs/passes.md §5.1) and opt = "speed"'s
 * passes (docs/host.md §17) keep about lengths across instructions. The
 * specification is docs/passes.md §5.1.
 *
 * A register's *root* follows the one write of each register through
 * `copy`, `cast` of an address, `field`, `elem`, `payload` and `mkslice`
 * to what the address is in: a slot (`addr`), a static (`global`), a
 * parameter never written in the body, a data stack's allocation (the
 * `cast` of an element of a data stack's region to a growing array's
 * view: a growing array's declaration), or nothing known. */

enum { AR_UNKNOWN, AR_SLOT, AR_STATIC, AR_PARAM, AR_FRESH };

struct opt_roots {
	const struct ir_func *f;
	uint32_t nr;           /* f's registers when the roots were found (later ones: unknown) */
	uint8_t *kind;         /* register -> AR_* */
	uint32_t *id;          /* slot, parameter register, fresh view's register, static's index */
	uint8_t *esc;          /* register -> its root (a slot or fresh view) escapes: a call may
				* reach it */
	uint8_t *shared;       /* register -> its root is a `static shared` */
	const void **gl;       /* register -> its root's struct ir_static (AR_STATIC) */
	uint8_t *typed;        /* register -> an address of an object of its type, not a
				* cast: an element's, a field's, a slot's, a static's (through
				* copies), or a reference parameter never written */
};

/* The roots of f's registers (in a), with ir's data stack regions. */
void opt_roots_build(arena *a, const struct ir_program *ir, const struct ir_func *f,
		     struct opt_roots *R);

/* May the arrays at registers x and y be the same memory? */
int opt_roots_may_alias(const struct opt_roots *R, uint32_t x, uint32_t y);

/* May a call or impure intrinsic write through r, including by its
 * return slot? IRF_NOLENW applies only to a length read. */
int opt_call_kill(const struct opt_roots *R, const struct ir_insn *in, uint32_t r, int length);

/* May in change the length of the capacity array whose address register r
 * holds? (set_len through what may alias it; memcpy or fill into what may
 * alias it; a result written through an aliasing sret; otherwise a
 * call or an intrinsic that is not pure, unless r's root is a
 * slot or fresh view that does not escape.) */
int opt_len_kill(const struct opt_roots *R, const struct ir_insn *in, uint32_t r);

/* Marks IRF_NOLENW on the functions whose calls change no length their
 * caller can see (opt = "speed" on a host, before opt_speed_run's passes);
 * opt_len_kill still checks the call's result destination. */
void opt_mark_nolenw(struct ir_program *ir);

/* May in change some capacity array's length at all (the instructions
 * opt_len_kill looks at)? */
int opt_len_writer(const struct ir_insn *in);

/* May facts about the length of the array at r be kept from one
 * instruction to the next: not a `static shared` (which another core may
 * push to between any two instructions; an ISR or a signal's handler
 * touches no plain static var, docs/calls.md §2)? */
int opt_roots_stable(const struct opt_roots *R, uint32_t r);

#endif
