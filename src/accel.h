#ifndef MOTE_ACCEL_H
#define MOTE_ACCEL_H

/* Accelerated traits (docs/accel.md): which implementation each one the
 * program uses resolves to, decided before names are resolved (the
 * engine's module is loaded then) and applied by pass_reach. */

#include "resolve.h"

/* Finds the accelerated traits among the loaded modules of the standard
 * library (a top-level `pub const ACCEL: Str = "NAME"`), reads the
 * part's engines from its manifest's tree (`ACCEL: [Accel]`) and [accel]
 * of mote.toml, and loads hal.accel.ENGINE for each trait that resolves
 * to hardware. Returns the errors it reported. */
int accel_load(struct program *p);
/* After the types are checked: every #[accel] function of a chosen engine
 * has the signature of the trait module's #[accel] function of its name.
 * Returns the errors. */
int accel_check(struct program *p);
/* The function a call of fn reaches: the chosen engine's #[accel] function
 * of fn's name when fn is an #[accel] function of a trait module that
 * resolved to hardware, else NULL. */
struct decl *accel_target(const struct program *p, const struct decl *fn);
/* Whether some module but engine itself refers to an #[accel] function
 * of the trait module engine (a hal.accel module) was chosen for: when
 * none does, the engine is not used, and its claims are not the
 * program's (manifest.c's claim check skips it). */
int accel_called(const struct program *p, const struct module *engine);
/* hw.has(T): 1 when the part's manifest lists an engine for the
 * accelerated trait T is declared with (d: T's declaration), 0 when it
 * lists none, -1 when T is not a trait of an accelerated-trait module. */
int accel_has(const struct program *p, const struct decl *d);
/* The part's engine for the trait NAME as its manifest's tree lists it,
 * into buf; 0 when it lists none (or the program has no device). */
int accel_engine(const struct program *p, const char *name, char *buf, size_t n);
/* The names the part's manifest lists, in its order: the kth into buf; 0
 * past the last. */
int accel_listed(const struct program *p, uint32_t k, char *buf, size_t n);
/* Why trait a resolved as it did, for mote size --accel. */
void accel_why(const struct program *p, const struct accel_choice *a, char *buf, size_t n);

#endif
