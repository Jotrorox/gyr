#ifndef MOTE_RESOLVE_H
#define MOTE_RESOLVE_H

#include "ast.h"

/* Modules and name resolution.
 *
 * A module is a directory; all .mt files directly in it form one module and
 * share one namespace. `use a.b` names the module in directory a/b, looked
 * up relative to the project root, then the standard library root, then the
 * standard library's drivers/ (so `use sht40` finds drivers/sht40). When
 * a/b is not a module but a is, `use a.b` imports item b of module a. The
 * project root is the nearest directory upwards from the first input that
 * holds a mote.toml (its src/ if that exists), else the input's directory.
 * The files named on the command line form the root module.
 *
 * Resolution has two passes so declaration order never matters: every
 * module declares all of its items first, then imports are bound, then
 * every signature and body is resolved. Each identifier that names
 * something gets node->decl; a MEMBER that selects an item of a module
 * (frame.Sample) gets it too. Identifiers that are not references (field
 * and argument names, memory spaces, layouts) keep decl == NULL.
 *
 * Rules: items are private to their module unless pub; a name is defined
 * once per module and imported once per file; a local may not shadow an
 * imported name; attributes must be known (they carry semantics). */

enum decl_kind {
	DK_BUILTIN,  /* u8, bool, Option, Some, ... (until core/ exists) */
	DK_MODULE,   /* a module; mod is the module it names */
	DK_FN,
	DK_STRUCT,
	DK_ENUM,
	DK_TYPE,     /* type alias */
	DK_TRAIT,
	DK_CONST,
	DK_STATIC,
	DK_REG,      /* a hardware register (reg declaration) */
	DK_PROGRAM,  /* program or shader */
	DK_IMPORT,   /* a `use` binding in a file; target is what it names */
	DK_LOCAL,    /* let/var binding or pattern variable */
	DK_PARAM,
	DK_GENERIC,
	DK_ERROR,    /* what a failed import binds, so its uses are quiet */
};

struct module;
struct reg_info;
struct manifest;

struct decl {
	enum decl_kind kind;
	int pub;
	const char *name;    /* interned */
	span sp;             /* where it is declared (a builtin: none) */
	struct node *node;   /* the declaring node, NULL for builtins/modules */
	struct module *mod;  /* owning module; for DK_MODULE the module named */
	struct decl *target; /* DK_IMPORT only */
	struct type *ty;     /* set by the type checker */
	int busy;            /* type checker: computing ty (cycle guard) */
	int mut;             /* type checker: a var binding, var parameter
			      * or static var (assignable) */
	/* Set by the comptime interpreter (comptime.h): a const's value, and
	 * its state: 0 not evaluated, 1 evaluating, 2 done, 3 failed. */
	struct cval *val;
	int cstate;
	uint64_t csteps;     /* steps its evaluation took */
	/* DK_REG: its fields and their access, set by the type checker
	 * (types.h); its address is val, set by the comptime interpreter. */
	struct reg_info *reg;
};

/* Open-addressing map from interned name to decl. */
struct symtab {
	struct decl **slots;
	uint32_t cap, count;
};

struct src_file {
	struct node *root;
	struct symtab imports;
};

struct module {
	const char *name;    /* dotted path as first imported; "main" for root */
	char *dir;           /* canonical path (realpath) of the directory */
	struct src_file *files;
	uint32_t nfiles;
	struct symtab items;
	struct decl self;    /* DK_MODULE decl naming this module */
	int std;             /* loaded from the standard library */
};

struct program {
	arena a;
	intern_table names;
	const char *root;    /* project root as a path prefix: "" or "../" */
	const char *proj;    /* directory of mote.toml as a path prefix, else
			      * the first input's directory */
	int toml;            /* proj holds a mote.toml */
	const char *std;     /* standard library root, NULL if none */
	struct module **mods;
	uint32_t nmods, capmods;
	struct symtab builtins;
	struct decl error;   /* the one DK_ERROR decl */
	int parse_errors;    /* lex/parse errors while loading */
	/* The target's device facts, set by the manifest pass (manifest.h);
	 * NULL when the program loads no device manifest. */
	struct manifest *manifest;
	/* [build] mono_budget of mote.toml (docs/passes.md §3), set by
	 * comptime_run() when it reads mote.toml; 0 when not given. */
	uint64_t mono_budget;
	/* [target] opt of mote.toml (docs/avr.md §1): 0 when not given, else
	 * 1 + enum avr_opt (1 size, 2 speed, 3 debug); set with mono_budget. */
	int opt;
	/* --strict-timing (docs/stack.md §5): an ISR over its budget is an
	 * error, not a warning; set by the driver. */
	int strict_timing;
};

/* Loads the root module from files (and, when imports are bound, every
 * module it uses), declares all items and binds imports. Errors go through
 * diag. std may be NULL. Returns 0, or -1 if an input cannot be read.
 * With no files the root module is empty, rooted in the current
 * directory, for program_add_module() to add to. */
int program_load(struct program *p, const char *const *files, int nfiles, const char *std);

/* Resolves all signatures and bodies. Call only if program_load() reported
 * no lex or parse errors (p->parse_errors == 0). */
void program_resolve(struct program *p);

/* Loads the module named by a dotted path (hal.devices.attiny85) as if a
 * file had imported it, and binds its imports. Call after program_load()
 * and before program_resolve(). Returns the module, or NULL if no
 * candidate directory holds one (nothing is reported). */
struct module *program_add_module(struct program *p, const char *dotted);

void program_free(struct program *p);

/* Known attributes; ATTR nodes get op = ATTR_x + 1 after resolution. */
#define ATTR_NAMES(X) \
	X(BENCH, "bench") X(CHECKFREE, "checkfree") X(CLAIM, "claim") \
	X(DISPATCH, "dispatch") \
	X(EXECUTOR, "executor") X(INTRINSIC, "intrinsic") X(ISR, "isr") \
	X(ISR_SAFE, "isr_safe") X(POOL, "pool") X(RAM, "ram") X(RECURSIVE, "recursive") \
	X(SECURE, "secure") X(SENSE, "sense") X(TEST, "test") X(THREAD, "thread") \
	X(TRAP, "trap") X(WAKE, "wake")

enum attr_kind {
#define X(name, s) ATTR_##name,
	ATTR_NAMES(X)
#undef X
	ATTR__COUNT
};

struct decl *symtab_get(const struct symtab *t, const char *name);

/* Shared by module.c and resolve.c: reports name declared at sp, already
 * declared at first. */
void resolve_dup(const char *name, span sp, span first);

#endif
