#ifndef MOTE_PROGRAM_H
#define MOTE_PROGRAM_H

/* `program NAME { header lines; body }` (docs/program.md). The parser
 * keeps the header lines as PROG_* nodes and the body as tokens; the type
 * checker checks the header lines and types the handle (check.c); this
 * file's pass hands each body, as [Token], to std.program's parser
 * running in the comptime interpreter, and keeps the sequence AST it
 * returns on the PROGRAM node (node->val) for the engines. */

#include "comptime.h"

#include <stdio.h>

#define PROG_MAX_PINS 8        /* pin groups of one program */
#define PROG_MAX_STREAMS 4     /* streams of one program */
#define PROG_MAX_GROUP 32      /* pins in one group */
#define PROG_MAX_TOKENS 2048   /* tokens of one body */
#define PROG_TEXT_MAX 32       /* bytes of a token's text a body passes on */

/* PROG_PINS and PROG_STREAM: the direction word. */
enum prog_dir { PD_IN = 1, PD_OUT, PD_INOUT };
int prog_dir(const struct node *line);

/* Does the program use program blocks at all? (The driver loads
 * std.program only then, so a program without one checks as fast as
 * before.) */
int program_any(const struct program *p);

/* Parses every program body of the program through std.program (the
 * comptime interpreter's ev); with dump, prints each program's header and
 * its sequence AST (`mote check --programs`, docs/program.md §6) to out.
 * Called by comptime_run() after the constants. */
struct ct_ev;
void program_bodies(struct ct_ev *ev, struct program *p, int dump, FILE *out);

/* The engines (docs/program.md §10): each program's engine module
 * (hal.engines.NAME, from the part's CAPS.programs or [program.NAME]
 * engine), the Image its lower() made, the load call that loads it and
 * the place its assign() gave it. */
struct prog_use {
	struct node *x;            /* the PROGRAM node */
	struct decl *d;            /* its declaration */
	struct module *mod;        /* the module it is in */
	struct module *eng;        /* its engine's module; NULL: none */
	char engine[16];           /* the engine's name; "" for none */
	span asked;                /* [program.NAME] engine's value; end 0 when not asked */
	struct cval *img;          /* lower()'s Image; NULL until lowered */
	struct type *img_ty;       /* its type */
	struct node *load;         /* its P.load(...) call; NULL when never loaded */
	struct node *load_fn;      /* the fn whose body holds it (a driver's), or NULL */
	struct node *caller;       /* the first call of load_fn, NULL when none */
	struct module *caller_mod; /* the module that call is in */
	int pinned;                /* [program.NAME] block; -1 */
	int mode;                  /* [program.NAME] mode: 0 not given, 1 burst, 2 isr (docs/program.md §17.11) */
	span mode_sp;              /* its value; end 0 when not given */
	int block, machine, offset;   /* its place; -1 until assigned */
	const char *contract;      /* the cpu engine's contract, checked: mote timing's lines (contract.c) */
	int isr;                   /* the cpu engine runs it in isr mode (docs/program.md §17.11) */
	uint32_t allow;            /* its allowance for other interrupts, cycles */
};
struct prog_table {
	uint32_t n, cap;
	struct prog_use *v;
};

/* Loads the engine modules the program may need before it is resolved:
 * hal.engines.E for the device's CAPS.programs and each [program.NAME]
 * engine of mote.toml. */
void program_engines_load(struct program *p);

/* Program d's entry, or NULL. */
const struct prog_use *program_use(const struct program *p, const struct decl *d);

/* mote size's lines of the programs the image loads (docs/program.md §12.6). */
void program_print_size(const struct program *p, FILE *out);

#endif
