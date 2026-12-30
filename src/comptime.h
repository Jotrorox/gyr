#ifndef GYR_COMPTIME_H
#define GYR_COMPTIME_H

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
 * read is hashed into gyr.lock beside gyr.toml. io.exec is refused. */

enum cval_kind {
	CV_UNIT,
	CV_BOOL,     /* u.i: 0 or 1 */
	CV_INT,      /* u.i: the bits; ty: the integer type (NULL: a literal) */
	CV_FLOAT,    /* u.i: IEEE-754 bits (f32 in low 32, f64 in 64); ty: f32 or f64 */
	CV_QTY,      /* u.i: Duration in ns, Frequency in Hz, Voltage in mV, Cycles */
	CV_TYPE,     /* u.t */
	CV_ARRAY,    /* u.agg: the elements; ty: the array type if known */
	CV_TUPLE,    /* u.agg */
	CV_STRUCT,   /* u.agg: the fields in declaration order; ty */
	CV_ENUM,     /* tag: variant index; u.agg: payload in order; ty */
	CV_OPTION,   /* tag: 0 None, 1 Some; u.agg: 0 or 1 element */
	CV_RESULT,   /* tag: 0 Ok, 1 Err; u.agg: 1 element */
	CV_FN,       /* u.fn: the N_FN node; or a fn literal (a TRAILING, op
		      * TOK_KW_FN), tag the first binding of the call that
		      * made it, whose locals its body reads */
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

/* Defaults when gyr.toml does not say. */
#define CT_DEFAULT_BUDGET 10000000u     /* steps per evaluation */
#define CT_DEFAULT_MEMORY (64u << 20)   /* bytes per evaluation */

struct comptime_opts {
	uint64_t budget;  /* steps per evaluation; 0: [comptime] budget, else default */
	uint64_t memory;  /* bytes per evaluation; 0: [comptime] memory, else default */
	int dump;         /* print every evaluated const and comptime expression */
	int no_lock;      /* do not write gyr.lock (tests) */
	int programs;     /* print each program's header and sequence AST (docs/program.md §6) */
	int shaders;      /* print each shader's lane AST (docs/shader.md §6) */
	int opt;          /* command-line profile: 0 project, -1 default, 1 size, 2 speed, 3 debug */
	int debug;        /* --debug: build.DEBUG is true (as under [target] opt = "debug") */
	FILE *out;        /* where dump goes; NULL: stdout */
};

/* Evaluates the program's consts and comptime expressions. Returns the
 * number of errors reported. o may be NULL. */
int comptime_run(struct program *p, const struct comptime_opts *o);

/* Top-level initializers with a stable type and no implicit inputs. */
int comptime_scalar_binding(const struct program *p, const struct node *x);

/* Check a replacement scalar literal against a known binding type. */
struct cval *comptime_literal(struct program *p, struct decl *d, struct node *x);

/* What program.c needs of the interpreter (docs/comptime.md §7): one
 * evaluation at a time on comptime_run()'s state, ct_begin() starting it
 * (budgets reset, origin for the note under errors, m for names). Values
 * made here live in the evaluation's scratch level, like the
 * interpreter's own; ct_keep() copies one into the program's arena. */
struct ct_ev;
void ct_begin(struct ct_ev *c, span origin, const char *what, const char *name,
	      struct module *m);
int ct_failed(const struct ct_ev *c);   /* the evaluation reported an error */
struct cval *ct_eval(struct ct_ev *c, struct node *x, struct type *t);
struct cval *ct_call(struct ct_ev *c, span at, struct node *fn, struct cval **args, uint32_t n);
struct cval *ct_agg(struct ct_ev *c, int kind, struct type *ty, uint32_t n, uint32_t cap,
		    span at);
struct cval *ct_scalar(struct ct_ev *c, int kind, uint64_t bits, struct type *ty, span at);
struct cval *ct_ref(struct ct_ev *c, struct cval *to, struct type *ty, span at);
int ct_store(struct ct_ev *c, struct cval *slot, const struct cval *v, span at);
struct cval *ct_keep(struct ct_ev *c, const struct cval *v, span at);
/* 375.ns(), 1.5.us(): digits (a decimal literal's text) and the unit
 * method, as a value in the base unit (ns, Hz, mV, cycles) and the
 * unit's name ("Duration"); -1 if method is no unit, -2 if the value is
 * not a whole number of the base unit or too large. */
int ct_quantity(const char *method, const char *digits, size_t len, int64_t *base,
		const char **unit);

/* Steps the last evaluation of d's initialiser took (0 if it did not
 * run); for the budget tests. */
uint64_t comptime_steps(const struct decl *d);

/* Prints v as Gyr source (arrays longer than 16 elements wrap, indented
 * by indent spaces). */
void comptime_print(FILE *out, const struct cval *v, int indent);

/* Serialises v, of type t, in the target's layout (AVR: little-endian
 * unless the integer type says be). Returns the number of bytes, or -1
 * if t has no fixed layout comptime can produce or cap is too small. A
 * [T] or [T; ..N] at the top writes its elements (with the length prefix
 * for ..N). */
long comptime_to_bytes(const struct cval *v, struct type *t, uint8_t *buf, size_t cap);

/* ---- comptime_io.c: project settings, file reads, gyr.lock ---------------- */

#define CT_MAX_ALLOW 16
#define CT_MAX_READS 256
#define CT_MAX_PATH 1024

struct ct_read {
	char *path;          /* as written in gyr.lock: relative to the project */
	char *real;          /* canonical path, for deduplication */
	uint64_t size;
	uint8_t sha256[32];
};

struct ct_project {
	char *dir;                    /* canonical project directory */
	const char *prefix;           /* the same as a prefix relative to cwd */
	char *allow[CT_MAX_ALLOW];    /* canonical directories from [comptime] allow */
	int nallow;
	uint64_t budget, memory;      /* 0 if gyr.toml does not set them */
	uint64_t mono_budget;         /* [build] mono_budget; 0 if not set */
	int opt;                      /* [target] opt: 0 if not set, 1 size, 2 speed, 3 debug */
	struct project_cfg cfg;       /* [target] device and clock, [flash] */
	const char *lock_deps;        /* the [[dep]] entries of gyr.lock (docs/deps.md §5), or NULL */
	struct sha256 *read_hash;      /* image cache: contents of every read, in evaluation order */
	struct ct_read reads[CT_MAX_READS];
	int nreads;
};

/* Reads [comptime] (and [build] mono_budget, [target], [flash]) from the
 * project's gyr.toml, if any. Errors go through diag; returns 0 or -1. */
int ct_project_load(struct ct_project *pr, const struct program *p);

/* [target] device of the project's gyr.toml into buf ("" when there is
 * none), without reporting anything: the driver needs the part before
 * the program is resolved, and ct_project_load() reports what is wrong
 * with the file later. */
void ct_toml_device(const struct program *p, char *buf, size_t cap);
/* [target] host of the project's gyr.toml into buf ("" when none). */
void ct_toml_host(const struct program *p, char *buf, size_t cap);
/* [target] arch: "riscv" or "arm", else "" (docs/manifest.md §24.10). */
void ct_toml_arch(const struct program *p, char *buf, size_t cap);
int ct_toml_exec(const struct program *p, uint32_t core);
/* [shader] engine, read quietly: "" when not given (docs/shader.md §11.1). */
void ct_toml_shader_engine(const struct program *p, char *buf, size_t cap);
struct project_cfg;
void ct_toml_net(const struct program *p, struct project_cfg *cfg);
/* [threads] max, workers and queue of the project's gyr.toml into cfg,
 * before anything is resolved (docs/threads.md §5.1); the full reader
 * (ct_project_load) checks the table and reports its errors. */
void ct_toml_threads(const struct program *p, struct project_cfg *cfg);
void ct_toml_features(const struct program *p, struct project_cfg *cfg);
void ct_toml_tls(const struct program *p, struct project_cfg *cfg);

/* gyr.toml's [program.NAME] tables (docs/program.md §10.2) into v (at
 * most max): the engine a program asks for and the block it is pinned
 * to. With report, what is wrong is an error at the file (and the rest
 * is read); returns the number of tables read. */
#define CT_MAX_PROGRAMS 16
struct ct_program_cfg {
	char name[32];
	char engine[16];     /* "" when not given */
	int block;           /* -1 when not given */
	int mode;            /* 0 not given, 1 "burst", 2 "isr" (the cpu engine's, docs/program.md §17.11) */
	span sp, engine_sp, mode_sp;  /* the table's name, the engine's value, the mode's */
};
int ct_toml_programs(const struct program *p, struct ct_program_cfg *v, int max, int report);

/* Parses a clock as gyr.toml writes it ("16.5MHz", "8MHz", "128kHz",
 * "1000000Hz") into Hz; returns 0, or -1 when it is not one (or not a
 * whole number of Hz from 1 to 2^32 - 1). */
int ct_parse_clock(const char *s, uint32_t *hz);
void ct_project_free(struct ct_project *pr);

/* Reads path (as given in Gyr source: relative to the project
 * directory) if the policy allows it, and records it for gyr.lock. On
 * success returns a buffer of *len bytes in arena a; on failure returns
 * NULL with a message in err (no diagnostics are printed here). max bounds
 * the size read. */
uint8_t *ct_read_file(struct ct_project *pr, arena *a, const char *path, size_t max,
		      size_t *len, char *err, size_t errlen);

/* Writes gyr.lock in the project directory if any file was read or a
 * lock exists already; leaves the file untouched when its content would
 * not change. Returns 0, or -1 after reporting an error. */
int ct_write_lock(struct ct_project *pr);

/* The text gyr.lock would hold; malloc'd. */
char *ct_lock_text(const struct ct_project *pr, size_t *len);

void ct_sha256(const uint8_t *data, size_t len, uint8_t out[32]);

/* A package's gyr.toml (docs/drivers.md §1): [package], [size] and
 * [hardware]. Limits: CT_MAX_PKG entries per list, each an error naming
 * the limit when passed. */
#define CT_MAX_PKG 16
struct ct_package {
	char name[64], version[32], description[128];
	char features[CT_MAX_PKG][96];
	int nfeatures;
	char device_test[96], fixtures[CT_MAX_PKG][96];
	int nfixtures;
	int tier;                         /* -1 when not given */
	char requires[CT_MAX_PKG][96];    /* "hal.I2cBus", "hal.I2cBus | hal.SpiBus" */
	int nrequires;
	/* [project] requires: what a test project's suite needs of the part
	 * gyr test runs it on (a part without it skips the suite, docs/
	 * toolchain.md); never a build's error */
	char proj_requires[CT_MAX_PKG][96];
	int nproj_requires;
	span tier_sp, requires_sp;        /* the keys, for messages (0 when absent) */
	struct ct_budget {
		char part[40];                /* a [size] key: the part (or host) it is for */
		uint64_t bytes;               /* "500 B", "1.5 KB" (KB = 1024 bytes) */
		span sp;                      /* the key, for messages */
	} size[CT_MAX_PKG];
	int nsize;
	uint64_t ram;                     /* [size] ram, 0 when not given */
	char tested_on[CT_MAX_PKG][40];   /* [hardware] tested_on: the parts it ran on */
	int ntested;
	char boards[CT_MAX_PKG][64];      /* [hardware] boards */
	int nboards;
	/* [examples] NAME = ["part", ...]: examples/NAME.gyr is built for those
	 * parts only (docs/drivers.md §4); an example not listed, for every
	 * part of [size] */
	struct ct_example {
		char name[64];
		char parts[CT_MAX_PKG][40];
		int nparts;
	} examples[CT_MAX_PKG];
	int nexamples;
};

/* Reads the package manifest at path (a gyr.toml) into pk. Keys of other
 * tables ([target], [build], ...) are the project's and skipped here.
 * Errors are diagnostics at the file's lines; returns 0 or -1. */
int ct_package_load(const char *path, struct ct_package *pk);
/* A size as doc.pdf writes one, "500 B", "1.5 KB" (K = 1024), into bytes,
 * rounded down: 0, or -1. */
int ct_parse_size(const char *v, uint64_t *out);

/* One entry of a [deps] table (docs/deps.md §2). */
#define CT_MAX_DEPS 32
struct ct_dep {
	char name[64];                    /* the key, a '-' written as '_' */
	char src[CT_MAX_PATH];            /* path = "...", git = "..." or lib = "..." as written */
	char tag[128], rev[72];           /* git: one of them */
	int git;
	int lib;                          /* lib = "NAME": the package NAME of the lib/ beside std */
	span sp;                          /* the key */
};

/* The [deps] table of the gyr.toml at path into deps (at most max
 * entries, CT_MAX_DEPS). Errors are diagnostics at the file's lines;
 * returns 0 or -1 (the entries without errors are still in deps). */
int ct_deps_load(const char *path, struct ct_dep *deps, int max, int *n);

#endif
