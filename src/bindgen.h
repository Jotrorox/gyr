/* mote bindgen (docs/bindgen.md): the declarations the bundled C parser
 * reads from headers (docs/cparse.md) as a Mote module: extern "C"
 * declarations, c-layout structs, enums with their values, type aliases
 * and constants, every name the header's. What cannot be written in Mote
 * is a comment in the module and a line of the report.
 *
 * bindgen_run() is the generator; cmd_bindgen (driver.h) is the command,
 * and bindgen_module() is what `use c.NAME` runs while a program loads
 * (src/module.c). */
#ifndef MOTE_BINDGEN_H
#define MOTE_BINDGEN_H

#include "arena.h"
#include "cparse.h"

#include <stddef.h>
#include <stdint.h>

#define BINDGEN_MAX_TYPE 1024     /* bytes of one Mote type as text */
#define BINDGEN_MAX_PARAMS 64     /* parameters of one function (docs/cabi.md §9) */
#define BINDGEN_MAX_HEADERS 32    /* headers of one run */

struct bindgen_opts {
	struct cparse_opts cp;             /* the ABI, search path, -D */
	const char *const *headers;        /* as given to the parser */
	int nheaders;
	const char *command;               /* the command line the module's first comment
					    * names; NULL: none */
};

struct bindgen_out {
	char *text;                        /* the Mote module (arena) */
	size_t len;
	char *report;                      /* the report: a line per unsupported declaration,
					    * then the summary (arena) */
	size_t report_len;
	uint32_t ntypes, nstructs, nenums, nfuncs, nconsts, nunsupported;
	const char **files;                /* the files the parser read that are no bundled
					    * header, in the order first read (arena) */
	uint32_t nfiles;
};

/* Runs the parser over the headers and generates the module and report
 * into a. Errors (a header not found, a preprocessor error) go through
 * diag.h; returns 0, or -1 when no header could be read. */
int bindgen_run(arena *a, const struct bindgen_opts *o, struct bindgen_out *out);

struct program;
struct opts;

/* What mote cparse makes of its command line and the first header's
 * project (docs/cparse.md §7): -I, then [c] headers, into co->dirs; -D,
 * then [c] defines, into co->defs; the ABI of --abi, else --target's or
 * [target] device's manifest, with the arch's macros in arch_defines
 * (cap bytes). 0, or the exit code after reporting (src/cparse_cmd.c). */
int cparse_setup(const struct opts *o, arena *a, struct cparse_opts *co, char *arch_defines, size_t cap);

/* `use c.SEG…` (docs/bindgen.md §5): the header SEG/….h found in the
 * [c] headers of the project's mote.toml, generated into the source of a
 * module named "c.SEG…" (the text in *text, its file's name in *name,
 * both in p's arena), and its files recorded as [[header]] entries
 * appended to p->lock_deps, checked against mote.lock (with locked, a
 * header the lock does not record, or records with another hash, is
 * refused). Returns 0; -1 after reporting why (no [c] headers, no such
 * header, a refusal), with *text NULL; 1 without a word when p is loaded
 * for another family than the part's, which the driver loads again. */
int bindgen_module(struct program *p, const char *const *segs, uint32_t nsegs, const char *target,
		   int locked, const char **name, const char **text, size_t *len);

#endif
