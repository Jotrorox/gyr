#ifndef MOTE_TYPES_IMPL_H
#define MOTE_TYPES_IMPL_H

/* Internals shared by types.c (types, layouts, declarations, signatures)
 * and check.c (bodies), by comptime.c, which evaluates type expressions
 * as values, and by ir_lower.c, which substitutes and builds types while
 * lowering. Not for other passes. */

#include "types.h"

struct loopctx {
	struct loopctx *up;
	struct type *brk;    /* type of break values so far, NULL if none */
	int breaks;
	int value_ok;        /* loop {} (a break may carry a value) */
};

struct tc {
	struct program *p;
	struct module *mod;      /* module being checked */
	struct node *fn;         /* function whose body is checked, or NULL */
	struct type *ret;        /* its result type */
	int is_async;
	struct loopctx *loop;
	const char *underscore;
	/* N_SPAWN: the call being spawned, and the Busy<f> apply() builds
	 * for it from f's parameter types as the call instantiates them. */
	struct node *spawn_call;
	struct type *spawn_busy;
};

extern struct type *t_error, *t_unit, *t_never, *t_bool, *t_intlit, *t_usize, *t_u8, *t_type;

/* Constructors (interned). */
struct type *t_array(struct type *elem, int mode, uint32_t len, struct decl *lendecl);
struct type *t_ref(struct type *target, int mut, const char *space, struct type *link);
struct type *t_option(struct type *a);
struct type *t_result(struct type *ok, struct type *err);
struct type *t_tuple(struct type **elems, uint32_t n);
struct type *t_busy(struct decl *fn, struct type **params, uint32_t n);  /* types.h */
struct type *t_fn(struct type **params, uint32_t n, struct type *ret, int async);
struct type *t_named(int kind, struct decl *d, struct type **args, uint32_t n);
struct type *t_wrap(int kind, struct type *a);   /* FUTURE, HANDLE, RANGE */
struct type *t_opaque(const char *name, struct type **args, uint32_t n);
struct type *t_unitq(const char *name);
struct type *t_value(uint32_t v);                 /* TY_VALUE */
struct type *t_generic_of(struct decl *d);        /* TY_GENERIC of a parameter */
struct type *t_pool(struct type *elem, uint32_t n);  /* Pool(T, N) */
int is_pool(const struct type *t);
uint32_t pool_len_size(const struct type *t);     /* 1 or 2 */
struct type *t_fixed(uint32_t i, uint32_t f);     /* q<I,F>, or NULL */
/* The integer type of a value generic (<N: usize>), or NULL for a type
 * parameter or anything else. */
struct type *value_generic(const struct decl *d);
struct type *type_arg(struct tc *c, struct node *x);
/* Why t has no fixed-size byte image (to_bytes) or, with links, cannot be
 * verified from bytes (from_bytes: every in-array link needs an array of
 * its target around it), or NULL (docs/bytes.md §2). Messages may be
 * written into buf. */
const char *wire_why(struct type *t, int links, char *buf, size_t n);

/* Type expressions and declarations. */
struct type *ty_expr(struct tc *c, struct node *x);
struct type *decl_type(struct tc *c, struct decl *d);
int const_int(struct tc *c, struct node *x, int64_t *v, struct decl **sym);
int int_literal(const struct node *x, uint64_t *v);   /* N_INT text -> value */
int int_fits(const struct type *t, int64_t v, int neg_literal);

/* Generic substitution: replaces each TY_GENERIC whose decl is one of
 * gens->list[i]->decl by args[i]. */
struct type *subst(struct type *t, const struct node *gens, struct type **args, uint32_t n);
/* Field and variant payload types of a struct or enum type, with its
 * generic arguments applied. */
struct type *field_type(struct type *st, struct node *field);

/* Helpers. */
int ty_match(const struct type *want, const struct type *got);  /* ERROR is a wildcard */
struct type *strip_refs(struct type *t);
int is_int(const struct type *t);       /* INT or INTLIT */
int has_int_bound(const struct type *t);
const char *tys(const struct type *t);  /* type_str into a rotating buffer */
struct node *struct_node(const struct type *t);  /* STRUCT/ENUM declaring node */
struct node *find_field(struct node *s, const char *name);
struct node *find_variant(struct node *e, const char *name);
int known_space(const char *name);

/* check.c */
void check_fn_body(struct tc *c, struct node *fn);
struct type *check_init(struct tc *c, struct node *init, struct type *want);

/* manifest.c, the type checker's side of registers: builds d->reg from
 * the reg declaration (once) and returns the register's type; checks
 * every register read and write in a typed function body. */
struct type *reg_declare(struct tc *c, struct decl *d);
void reg_check_fn(struct tc *c, struct node *fn);

#endif
