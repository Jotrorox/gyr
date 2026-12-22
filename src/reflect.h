#ifndef GYR_REFLECT_H
#define GYR_REFLECT_H

/* Compile-time reflection (docs/stdlib.md, std.reflect): what lets
 * std.encoding.json map a struct without knowing it. The type checker does
 * all of it, so every later pass sees ordinary functions.
 *
 * A #[reflect] fn is a template. A generic fn is checked once, for every
 * type; this one is checked for each type it is called with: its body is
 * copied, the type parameters stand for the call's types, and the call goes
 * to the copy, a fn without type parameters (reflect_instance).
 *
 * In code whose types are known (such a copy, or a fn that has no type
 * parameter) the checker replaces, before it checks them:
 *
 *   for f in reflect.fields(x) { … }   the body once for each field of x,
 *                                      f.name, f.index, f.value and f.Type
 *                                      the field's
 *   for v in reflect.variants<E>()     the body once for each variant
 *   for v in reflect.active(x)         a match on x, the body in every arm
 *   v.make { f => value }              the variant, a value for each field
 *   match reflect.kind<T>() { … }      the arm of T's kind
 *   if reflect.is<A, B>() { … }        the branch taken
 *   reflect.name<T>()                  a string
 *   reflect.fail<T>("why")             an error at the call that asked
 */

#include "types_impl.h"

#define REFLECT_MAX_BODIES 16384 /* field and variant loop bodies in one program */
#define REFLECT_MAX_DEPTH 64    /* copies calling copies, each for a new type */
#define REFLECT_MAX_COPIES 4096 /* copies in one program */

enum reflect_fn {
	RF_NONE, RF_KIND, RF_IS, RF_NAME, RF_FAIL, RF_FIELDS, RF_VARIANTS, RF_ACTIVE
};

/* What the loop variable of an unrolled loop stands for. */
struct reflected {
	int variant;            /* a variant, else a field */
	struct type *owner;     /* the struct, tuple or enum */
	struct type *ty;        /* a field's type */
	struct node *member;    /* the FIELD or VARIANT node; NULL in a tuple */
	uint32_t index;
	struct node *value;     /* a field's place, copied at each use; NULL while
				 * a variant is made */
	struct node **payload;  /* the names bound to the active variant's
				 * payload; NULL for a variant of variants() */
};

/* A copy of a #[reflect] fn. */
struct instance {
	struct decl *fn;        /* the copy */
	struct decl *of;
	struct type **args;     /* what the type parameters stand for */
	uint32_t n, depth;
	struct instance *from;  /* the copy whose body called for it, or NULL */
	const struct reflected *via;  /* the field it was called for, or NULL */
	span at;                /* the call */
	struct instance *next;  /* of the same fn */
	struct instance *queue; /* made after it */
};

/* Is d a #[reflect] fn? Its body is no code of its own. */
int reflect_template(const struct decl *d);
/* Moves the bodies of the program's #[reflect] fns out of the way. */
void reflect_begin(struct program *p);
/* The copy of d for these arguments, made if it is new: a fn whose type is
 * known and whose body is checked later (reflect_finish). NULL after an
 * error at the call. */
struct decl *reflect_instance(struct tc *c, struct decl *d, struct type **args, uint32_t n, span at);
/* Checks the bodies of the copies, which may ask for more, and adds them to
 * the program: a file of its own in each module that has some. */
void reflect_finish(struct tc *c);

/* The checker's hooks, before it looks at x itself: 1 when x was one of the
 * forms above, replaced and checked, its type in *t. */
int reflect_for(struct tc *c, struct node *x, struct type **t);
int reflect_match(struct tc *c, struct node *x, struct type *want, struct type **t);
int reflect_if(struct tc *c, struct node *x, struct type *want, struct type **t);
int reflect_call(struct tc *c, struct node *x, struct type *want, struct type **t);
int reflect_member(struct tc *c, struct node *x, struct type *want, struct type **t);
/* The type f.Type names, or NULL when x is no such name. */
struct type *reflect_type(const struct node *x);

/* check.c, for reflect.c. */
struct type *check_expr(struct tc *c, struct node *x, struct type *want);
struct type *check_dropped(struct tc *c, struct node *x);

#endif
