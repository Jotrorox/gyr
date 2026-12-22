#ifndef GYR_TYPES_IMPL_H
#define GYR_TYPES_IMPL_H

/* Internals shared by types.c (types, layouts, declarations, signatures)
 * and check.c (bodies), by comptime.c, which evaluates type expressions
 * as values, and by affine.c and ir_lower.c, which substitute concrete
 * types during specialization. */

#include "types.h"

#define TYPE_FN_DEPTH 8     /* type functions calling type functions */
#define TYPE_FN_PARAMS 32   /* parameters bound at once over that depth */

struct loopctx {
	struct loopctx *up;
	struct type *brk;    /* type of break values so far, NULL if none */
	int breaks;
	int value_ok;        /* loop {} (a break may carry a value) */
	int unrolled;        /* a loop over a type's fields (reflect.h): no loop at run time */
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
	/* A raw pointer type may be written here: an extern "C" or #[c_callback]
	 * signature, a field of a c-layout struct (docs/cabi.md §2). */
	int c_ok;
	/* A type function called where a type is written (docs/simd.md §2.2):
	 * its parameters bound to the arguments while its body is read. */
	struct decl *tf_param[TYPE_FN_PARAMS];
	struct type *tf_arg[TYPE_FN_PARAMS];
	uint32_t ntf, tf_depth;
	/* The expression being checked was wanted as a type that is already
	 * an error (reported): a leaf that cannot type itself, as None, stays
	 * quiet rather than cascade. */
	int want_lost;
	int has_owned;          /* a struct declares an owned growing field */
	/* fn literals whose bodies are being checked (docs/concept.md) */
	int in_lambda;
	int discard_branches;  /* the next if or match is a statement: its value nobody takes */
	/* The copies of #[reflect] fns (reflect.h): the one whose body is being
	 * checked and the field its loop is at; all, in the order made. */
	struct instance *inst;
	const struct reflected *inst_via;
	struct instance *insts, **inst_tail;
	uint32_t ninst, nunrolled;
	int inst_full;         /* a limit on them was reported */
	int failed;            /* reflect.fail()s reported */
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
struct type *t_ptr(struct type *target, int mut);   /* *T, *mut T (docs/cabi.md §2) */
/* Why a value of type t cannot cross extern "C" (docs/cabi.md §2), into
 * buf, or NULL when it can. ret: as a result; field: inside a c-layout
 * struct or behind a pointer. */
const char *c_repr_why(struct type *t, int ret, int field, char *buf, size_t n);
/* Does fn carry #[c_callback]? */
int fn_is_c_callback(const struct node *fn);
struct type *t_opaque(const char *name, struct type **args, uint32_t n);
struct type *t_unitq(const char *name);
/* Program types (docs/program.md §4); state is one of PT_*. */
enum { PT_DECL, PT_LOADED, PT_RUNNING, PT_FIFO_IN, PT_FIFO_OUT };
struct type *t_program(struct decl *d, int state, struct type *elem, uint32_t line);
/* Shader types (docs/shader.md §4): the declaration, its handle. */

struct type *t_shader(struct decl *d, int state);
/* The shader whose handle a struct represents (S__Lanes, docs/shader.md §13), or NULL. */
struct decl *shader_of_rep(const struct type *t);
struct type *t_value(uint32_t v);                 /* TY_VALUE */
struct type *t_generic_of(struct decl *d);        /* TY_GENERIC of a parameter */
struct type *t_pool(struct type *elem, uint32_t n, int gen);  /* Pool(T, N[, gen]) */
int is_pool(const struct type *t);
int pool_gen(const struct type *t);               /* Pool(T, N, gen) */
int pool_decl_gen(const struct decl *d);          /* a static declared Pool(T, N, gen) */
int pool_flag_arg(const struct node *x);          /* the bare flag gen */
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

/* The variant x writes out (E.V { … }, E.V(…), E.V) of enum e, or -1. */
int written_variant(struct node *x, const struct type *e);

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

/* An owned growing field is represented by a reference after type checking. */
static inline int owned_field(const struct node *f)
{
	return f && f->kind == N_FIELD && (f->op == TOK_GROW || f->op == TOK_GROW_SHRINK);
}
int owns_arrays(struct type *t);

/* check.c */
int type_has_generic(const struct type *t);
/* Matches a parameter's type p against an argument's a: sets out[i], where
 * it is NULL, to what gens->list[i] stands for. */
void type_unify(const struct type *p, struct type *a, const struct node *gens, struct type **out);
void check_fn_body(struct tc *c, struct node *fn);
struct type *check_init(struct tc *c, struct node *init, struct type *want);
int untyped_value(struct node *at, struct type *t, const char *kw, const char *name,
		  const char *then);
/* A program's header lines (check.c, docs/program.md §3). */
void program_header(struct tc *c, struct node *x);
/* A shader's bindings and stage headers (check.c, docs/shader.md §3). */
void shader_header(struct tc *c, struct node *x);
/* Why t cannot be a field of a gpu struct (std430), or NULL (docs/shader.md §3.2). */
const char *gpu_field_why(struct type *t, int depth);

/* manifest.c, the type checker's side of registers: builds d->reg from
 * the reg declaration (once) and returns the register's type; checks
 * every register read and write in a typed function body. */
struct type *reg_declare(struct tc *c, struct decl *d);
void reg_check_fn(struct tc *c, struct node *fn);

#endif
