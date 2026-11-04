#ifndef MOTE_COMPTIME_H
#define MOTE_COMPTIME_H

#include "resolve.h"

#include <stdint.h>
#include <stdio.h>

/* The comptime interpreter. The specification is docs/comptime.md.
 *
 * A tree-walking interpreter over the typed AST: it runs after
 * roots_check() reported nothing, so every expression it meets has a type
 * and every name a decl. It evaluates every const initialiser (lazily, so
 * declaration order does not matter, with a cycle guard) and every
 * `comptime` expression in a function body, and leaves the results on
 * decl->val and node->val for the passes after it.
 *
 * Values are tagged (struct cval) and live in the program's arena. Each
 * top-level evaluation has a budget of steps (one per evaluated node) and
 * of bytes (values made plus files read); going over either aborts that
 * evaluation with an error that names the budget.
 *
 * io.read, io.read_bytes and io.read_csv read files under the project
 * directory and the directories listed in [comptime] allow; every file
 * read is hashed into mote.lock beside mote.toml. io.exec is refused. */

enum cval_kind {
	CV_UNIT,
	CV_BOOL,     /* u.i: 0 or 1 */
	CV_INT,      /* u.i: the bits; ty: the integer type (NULL: a literal) */
	CV_QTY,      /* u.i: Duration in ns, Frequency in Hz, Voltage in mV, Cycles */
	CV_TYPE,     /* u.t */
	CV_ARRAY,    /* u.agg: the elements; ty: the array type if known */
	CV_TUPLE,    /* u.agg */
	CV_STRUCT,   /* u.agg: the fields in declaration order; ty */
	CV_ENUM,     /* tag: variant index; u.agg: payload in order; ty */
	CV_OPTION,   /* tag: 0 None, 1 Some; u.agg: 0 or 1 element */
	CV_RESULT,   /* tag: 0 Ok, 1 Err; u.agg: 1 element */
	CV_FN,       /* u.fn: the N_FN node */
	CV_REF,      /* u.ref: the referenced cell */
	CV_RANGE,    /* u.agg: lo, hi; tag: 1 has lo, 2 has hi */
};

enum { CVF_TEXT = 1 };  /* a byte array that came from text: printed as "..." */

struct cval {
	uint8_t kind;
	uint8_t flags;
	uint8_t lvl;     /* internal: the arena level that owns this cell */
	uint32_t tag;
	struct type *ty;
	union {
		int64_t i;
		struct type *t;
		struct node *fn;
		struct cval *ref;
		struct {
			struct cval *e;
			uint32_t n, cap;
		} agg;
	} u;
};

/* Defaults when mote.toml does not say. */
#define CT_DEFAULT_BUDGET 10000000u     /* steps per evaluation */
#define CT_DEFAULT_MEMORY (64u << 20)   /* bytes per evaluation */

struct comptime_opts {
	uint64_t budget;  /* steps per evaluation; 0: [comptime] budget, else default */
	uint64_t memory;  /* bytes per evaluation; 0: [comptime] memory, else default */
	int dump;         /* print every evaluated const and comptime expression */
	int no_lock;      /* do not write mote.lock (tests) */
	FILE *out;        /* where dump goes; NULL: stdout */
};

/* Evaluates the program's consts and comptime expressions. Returns the
 * number of errors reported. o may be NULL. */
int comptime_run(struct program *p, const struct comptime_opts *o);

/* Steps the last evaluation of d's initialiser took (0 if it did not
 * run); for the budget tests. */
uint64_t comptime_steps(const struct decl *d);

/* Prints v as Mote source (arrays longer than 16 elements wrap, indented
 * by indent spaces). */
void comptime_print(FILE *out, const struct cval *v, int indent);

/* Serialises v, of type t, in the target's layout (AVR: little-endian
 * unless the integer type says be). Returns the number of bytes, or -1
 * if t has no fixed layout comptime can produce or cap is too small. A
 * [T] or [T; ..N] at the top writes its elements (with the length prefix
 * for ..N). */
long comptime_to_bytes(const struct cval *v, struct type *t, uint8_t *buf, size_t cap);

/* ---- comptime_io.c: project settings, file reads, mote.lock ---------------- */

#define CT_MAX_ALLOW 16
#define CT_MAX_READS 256
#define CT_MAX_PATH 1024

struct ct_read {
	char *path;          /* as written in mote.lock: relative to the project */
	char *real;          /* canonical path, for deduplication */
	uint64_t size;
	uint8_t sha256[32];
};

struct ct_project {
	char *dir;                    /* canonical project directory */
	const char *prefix;           /* the same as a prefix relative to cwd */
	char *allow[CT_MAX_ALLOW];    /* canonical directories from [comptime] allow */
	int nallow;
	uint64_t budget, memory;      /* 0 if mote.toml does not set them */
	uint64_t mono_budget;         /* [build] mono_budget; 0 if not set */
	int opt;                      /* [target] opt: 0 if not set, 1 size, 2 speed, 3 debug */
	struct ct_read reads[CT_MAX_READS];
	int nreads;
};

/* Reads [comptime] (and [build] mono_budget) from the project's
 * mote.toml, if any. Errors go through diag; returns 0 or -1. */
int ct_project_load(struct ct_project *pr, const struct program *p);
void ct_project_free(struct ct_project *pr);

/* Reads path (as given in Mote source: relative to the project
 * directory) if the policy allows it, and records it for mote.lock. On
 * success returns a buffer of *len bytes in arena a; on failure returns
 * NULL with a message in err (no diagnostics are printed here). max bounds
 * the size read. */
uint8_t *ct_read_file(struct ct_project *pr, arena *a, const char *path, size_t max,
		      size_t *len, char *err, size_t errlen);

/* Writes mote.lock in the project directory if any file was read or a
 * lock exists already; leaves the file untouched when its content would
 * not change. Returns 0, or -1 after reporting an error. */
int ct_write_lock(struct ct_project *pr);

/* The text mote.lock would hold; malloc'd. */
char *ct_lock_text(const struct ct_project *pr, size_t *len);

void ct_sha256(const uint8_t *data, size_t len, uint8_t out[32]);

#endif
