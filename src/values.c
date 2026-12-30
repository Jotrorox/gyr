/* What a value at run time can be (docs/concept.md, function values).
 *
 * The comptime interpreter holds anything: a table of functions, a range,
 * a type, two arrays compared with ==. A program cannot: a function value
 * is expanded where it is called, a future is part of the async fn that
 * awaits it, a range is the bounds of a loop or a slice. The type checker
 * types both alike, so this pass, after the comptime pass, holds the
 * functions that run in the program to what it can do, where the lowering
 * would otherwise be the first to find out.
 *
 * A function runs in the program unless only comptime code names it: a
 * first walk follows what const and static initialisers, `comptime`
 * expressions and #[comptime] functions name; every function outside that
 * set runs, and so does what those name in turn, whose bodies are checked
 * on the way. What an instance alone decides (a T that is a function) is
 * checked at the call that settles it. */

#include "calls.h"
#include "comptime.h"
#include "types_impl.h"
#include "values.h"

#include <string.h>

#define VALUES_MAX_DEPTH 4096   /* the walks follow the tree, which parse.c bounds */
#define VALUES_TYPE_DEPTH 16    /* and a type's nesting, as the IR's == does */

/* Where a value goes. */
enum { V_CALLED, V_USED, V_RETURNED, V_STORED, V_VAR };

struct vfn {
	struct node *fn;
	struct module *mod;
	uint8_t ct, rt;   /* comptime code names it; it runs in the program */
};

struct vc {
	struct program *p;
	arena a;
	struct vfn *f;
	uint32_t n;
	struct node **keys;   /* open addressing: fn node -> index */
	uint32_t *vals, mask;
	uint32_t *todo, ntodo;
	struct vfn *cur;
	const char *underscore;
	int errors;
};

/* ---- the functions -------------------------------------------------------- */

static struct decl *real(struct decl *d)
{
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	return d;
}

static struct node *unparen(struct node *x)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	return x;
}

static struct decl *named(const struct node *x)
{
	return x && (x->kind == N_IDENT || x->kind == N_MEMBER) ? real(x->decl) : NULL;
}

static int has_attr(const struct node *x, int kind)
{
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++)
		if (x->attrs->list[i]->op == kind + 1)
			return 1;
	return 0;
}

static uint32_t slot_of(const struct vc *V, const struct node *fn)
{
	uintptr_t v = (uintptr_t)fn;
	uint32_t h = (uint32_t)(v >> 4) * 0x9E3779B1u;
	for (h = (h ^ (h >> 15)) & V->mask; V->keys[h] && V->keys[h] != fn; h = (h + 1) & V->mask)
		;
	return h;
}

static void add_fn(struct vc *V, struct node *fn, struct module *m)
{
	if (fn->kind != N_FN || !fn->c)
		return;
	if (V->f) {
		uint32_t h = slot_of(V, fn);
		V->keys[h] = fn;
		V->vals[h] = V->n;
		V->f[V->n] = (struct vfn){.fn = fn, .mod = m};
	}
	V->n++;
}

static void collect(struct vc *V)
{
	V->n = 0;
	for (uint32_t i = 0; i < V->p->nmods; i++) {
		struct module *m = V->p->mods[i];
		for (uint32_t j = 0; j < m->nfiles; j++) {
			struct node *root = m->files[j].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				add_fn(V, x, m);
				for (uint32_t t = 0; x->kind == N_TRAIT && t < x->n; t++)
					add_fn(V, x->list[t], m);
			}
		}
	}
}

/* Function d is named: by comptime code (rt 0), or by code that runs. */
static void mark(struct vc *V, const struct decl *d, int rt)
{
	if (!d || d->kind != DK_FN || !d->node)
		return;
	uint32_t h = slot_of(V, d->node);
	if (!V->keys[h])
		return;
	struct vfn *F = &V->f[V->vals[h]];
	uint8_t *seen = rt ? &F->rt : &F->ct;
	if (*seen)
		return;
	*seen = 1;
	V->todo[V->ntodo++] = V->vals[h];
}

/* The function a call or a name x reaches in module m, a method's
 * included. */
static struct decl *target(const struct vc *V, const struct node *x, struct module *m)
{
	struct decl *d = named(x);
	if (d || x->kind != N_MEMBER || !x->a || !x->a->ty)
		return d;
	(void)V;
	return calls_method(m, x->a->ty, x->name);
}

/* Marks what comptime code names. all: x is comptime code; otherwise only
 * its `comptime` expressions and constants are. */
static void comptime_names(struct vc *V, struct node *x, struct module *m, int all, int depth)
{
	if (!x || depth > VALUES_MAX_DEPTH)
		return;
	if ((x->kind == N_UNARY && x->op == TOK_KW_COMPTIME) ||
	    (x->kind == N_BINDING && (x->op == TOK_KW_CONST || x->op == TOK_KW_STATIC)))
		all = 1;
	if (all && (x->kind == N_IDENT || x->kind == N_MEMBER))
		mark(V, target(V, x, m), 0);
	comptime_names(V, x->a, m, all, depth + 1);
	comptime_names(V, x->b, m, all, depth + 1);
	comptime_names(V, x->c, m, all, depth + 1);
	comptime_names(V, x->d, m, all, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		comptime_names(V, x->list[i], m, all, depth + 1);
}

/* ---- types ---------------------------------------------------------------- */

static int compile_only(const struct type *t)
{
	return t->kind == TY_FN || t->kind == TY_FUTURE || t->kind == TY_RANGE || t->kind == TY_TYPE;
}

/* The part of type t that no value holds (a function, a future, a range, a
 * type; a growing array, which is a local of its own), or NULL. A named
 * type's own fields are checked where it is declared, its arguments here. */
static const struct type *held_part(const struct type *t, int depth)
{
	if (!t || depth > VALUES_TYPE_DEPTH)
		return NULL;
	if (depth && compile_only(t))
		return t;
	const struct type *h = NULL;
	switch (t->kind) {
	case TY_ARRAY:
		if (depth && (t->sub == ARR_GROW || t->sub == ARR_SHRINK))
			return t;
		return held_part(t->a, depth + 1);
	case TY_REF:   /* of a growing array: how one is passed */
		return t->a && t->a->kind == TY_ARRAY ? held_part(t->a->a, depth + 1)
						      : held_part(t->a, depth + 1);
	case TY_OPTION:
		return held_part(t->a, depth + 1);
	case TY_RESULT:
		h = held_part(t->a, depth + 1);
		return h ? h : held_part(t->b, depth + 1);
	case TY_TUPLE: case TY_STRUCT: case TY_ENUM:
		if (t->kind == TY_TUPLE && type_is_busy(t))
			return NULL;
		for (uint32_t i = 0; i < t->n && !h; i++)
			h = held_part(t->list[i], depth + 1);
		return h;
	default:
		return NULL;
	}
}

static const char *part_name(const struct type *h)
{
	return h->kind == TY_FN ? "a function" : h->kind == TY_FUTURE ? "a future"
		: h->kind == TY_RANGE ? "a range" : h->kind == TY_TYPE ? "a type" : "a growing array";
}

/* Reports a type written at sp whose values cannot exist at run time. */
static int check_type(struct vc *V, const struct type *t, span sp)
{
	const struct type *h = held_part(t, 0);
	if (!h)
		return 0;
	error_at(sp, "%s cannot be stored in another value, so there is no value of type %s at run "
		 "time", part_name(h), tys(t));
	V->errors++;
	return 1;
}

/* The part of t that == does not compare at run time, or NULL: it compares
 * numbers, bools and units, and structs, tuples, Options, Results and
 * enums of those (docs/ir.md §2, equality of aggregates). */
static const struct type *no_eq(struct type *t, int depth)
{
	if (!t || depth > VALUES_TYPE_DEPTH)
		return NULL;
	switch (t->kind) {
	case TY_REF: case TY_ARRAY:
		return t;
	case TY_UNIT:
		return depth ? NULL : t;
	case TY_OPAQUE:
		return !strcmp(t->name, "Str") ? t : NULL;
	case TY_OPTION:
		return no_eq(t->a, depth + 1);
	case TY_RESULT: {
		const struct type *e = no_eq(t->a, depth + 1);
		return e ? e : no_eq(t->b, depth + 1);
	}
	case TY_TUPLE:
		for (uint32_t i = 0; i < t->n; i++) {
			const struct type *e = no_eq(t->list[i], depth + 1);
			if (e)
				return e;
		}
		return NULL;
	case TY_STRUCT: case TY_ENUM: {
		struct node *s = struct_node(t);
		for (uint32_t i = 0; s && i < s->n; i++) {
			struct node *f = s->list[i];
			if (f->kind == N_FIELD) {
				const struct type *e = no_eq(field_type(t, f), depth + 1);
				if (e)
					return e;
				continue;
			}
			for (uint32_t k = 0; f->kind == N_VARIANT && k < f->n; k++) {
				const struct type *e = no_eq(field_type(t, f->list[k]), depth + 1);
				if (e)
					return e;
			}
		}
		return NULL;
	}
	default:
		return NULL;
	}
}

/* ---- the walk ------------------------------------------------------------- */

static void walk(struct vc *V, struct node *x, int where, int depth);
static void check_static(struct vc *V, struct node *x);

static void fn_error(struct vc *V, span sp, const char *name, int where)
{
	V->errors++;
	switch (where) {
	case V_RETURNED:
		error_at(sp, "'%s' is a function, which cannot be returned: a function value is known "
			 "at compile time, and what a call returns is not", name);
		break;
	case V_STORED:
		error_at(sp, "'%s' is a function, which cannot be stored; it can be called, passed for "
			 "a fn parameter or bound with let", name);
		break;
	default:
		error_at(sp, "'%s' is a function, which is a compile-time value: it can be called, "
			 "passed for a fn parameter or bound with let", name);
		break;
	}
}

static int is_value_stmt(const struct node *s)
{
	return s->kind != N_BINDING && s->kind != N_ASSIGN && s->kind != N_WHILE &&
	       s->kind != N_FOR && s->kind != N_OPAQUE;
}

static void walk_block(struct vc *V, struct node *b, int tail, int depth)
{
	for (uint32_t i = 0; i < b->n; i++)
		walk(V, b->list[i], i + 1 == b->n && is_value_stmt(b->list[i]) ? tail : V_USED, depth + 1);
}

/* A range where one belongs (a for, an index), under rev() and step_by():
 * its bounds. Any other x is an ordinary value. loop: it is counted. */
static void walk_range(struct vc *V, struct node *x, int loop, int depth)
{
	struct node *r = unparen(x);
	while (r && r->kind == N_CALL && r->a->kind == N_MEMBER && !r->a->decl && r->ty &&
	       r->ty->kind == TY_RANGE) {
		for (uint32_t i = 0; i < r->n; i++)
			walk(V, r->list[i], V_USED, depth + 1);
		r = unparen(r->a->a);
	}
	if (!r || r->kind != N_RANGE) {
		walk(V, x, V_USED, depth);
		return;
	}
	const struct type *e = r->ty && r->ty->kind == TY_RANGE ? r->ty->a : NULL;
	if (loop && !(r->a && r->b)) {
		error_at(r->sp, "a 'for' counts from one bound to another: write both, as in a..b");
		V->errors++;
	} else if (loop && e && e->kind == TY_INT && (e->flags & (INT_FIXED | INT_ENDIAN | INT_VAR))) {
		error_at(r->sp, "a 'for' counts in plain integers, not %s; convert the bounds with 'as'",
			 tys(e));
		V->errors++;
	}
	walk(V, r->a, V_USED, depth + 1);
	walk(V, r->b, V_USED, depth + 1);
}

/* A constant in a pattern is compared by value: a number, a bool or an
 * enum's variant, not an aggregate. */
static void walk_pattern(struct vc *V, struct node *x, int depth)
{
	if (!x || depth > VALUES_MAX_DEPTH)
		return;
	struct decl *d = named(x);
	if (d && d->kind == DK_CONST && d->ty && d->val && d->val->kind == CV_ENUM && !d->val->u.agg.n)
		return;   /* a variant without payload: its tag */
	if (d && d->kind == DK_CONST && d->ty) {
		struct type *t = strip_refs(d->ty);
		if (t->kind == TY_ARRAY || t->kind == TY_STRUCT || t->kind == TY_ENUM ||
		    t->kind == TY_OPTION || t->kind == TY_RESULT || t->kind == TY_TUPLE) {
			error_at(x->sp, "the constant '%s' is a %s, which a pattern does not compare; write "
				 "the value out as a pattern", x->name, tys(d->ty));
			V->errors++;
		}
		return;
	}
	if (x->kind == N_MEMBER)
		return;
	if (x->kind == N_RANGE && x->ty) {
		const struct type *t = strip_refs(x->ty);
		if (t->kind == TY_INT && (t->flags & (INT_ENDIAN | INT_VAR))) {
			error_at(x->sp, "a range orders its values, and %s has a storage order; convert "
				 "the matched value with 'as'", tys(t));
			V->errors++;
			return;
		}
	}
	if (x->kind != N_CALL && x->kind != N_STRUCT_LIT)
		walk_pattern(V, x->a, depth + 1);
	walk_pattern(V, x->b, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		walk_pattern(V, x->list[i], depth + 1);
}

/* Does call x make a value that holds its arguments: Some(v), Ok(v),
 * Err(v), Enum.Variant(v)? */
static int is_constructor(const struct node *x)
{
	const struct node *f = x->a;
	if (f->kind == N_IDENT && f->decl && f->decl->kind == DK_BUILTIN)
		return !strcmp(f->name, "Some") || !strcmp(f->name, "Ok") || !strcmp(f->name, "Err");
	return f->kind == N_MEMBER && !f->decl && x->ty && x->ty->kind == TY_ENUM && f->a->ty == t_type;
}

/* The type arguments of a call of generic function fn: each one told by
 * the call, and none a type a parameter of the instance cannot have. */
static void check_instance(struct vc *V, struct node *x, struct node *callee, struct node *recv,
			   struct decl *fd)
{
	struct node *fn = fd->node, *gens = fn->a;
	struct type *ft = fd->ty, *ga[GENERICS_MAX] = {0};
	struct node *arg[64] = {0};
	uint32_t np = fn->n < 64 ? fn->n : 64, ng = gens->n, pos = 0;
	if (ng > GENERICS_MAX || ft->n < np)
		return;
	if (callee->kind == N_INST)
		for (uint32_t i = 0; i < callee->n && i < ng; i++)
			ga[i] = callee->list[i]->ty;
	if (recv && np)
		arg[pos++] = recv;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i];
		if (a->kind == N_NAMED_ARG) {
			for (uint32_t j = 0; j < np; j++)
				if (fn->list[j]->name == a->name)
					arg[j] = a->a;
			for (uint32_t j = 0; j < ng; j++)
				if (gens->list[j]->name == a->name && a->ty && a->ty->kind == TY_VALUE)
					ga[j] = a->ty;
			continue;
		}
		while (pos < np && arg[pos])
			pos++;
		if (pos < np)
			arg[pos++] = a;
	}
	int lit = 0;
	for (uint32_t j = 0; j < np; j++) {
		if (!arg[j] || !arg[j]->ty || (arg[j]->kind == N_TRAILING && arg[j]->op != TOK_KW_FN))
			continue;
		if (arg[j]->ty->kind == TY_ERROR)
			return;
		lit |= arg[j]->ty->kind == TY_INTLIT && ft->list[j]->kind == TY_GENERIC;
		type_unify(ft->list[j], arg[j]->ty, gens, ga);
	}
	struct type *rt = x->ty;
	if (rt && rt->kind == TY_FUTURE && (fn->flags & NF_ASYNC))
		rt = rt->a;
	if (!rt || rt->kind == TY_ERROR)
		rt = NULL;
	if (rt)
		type_unify(ft->a, rt, gens, ga);
	for (uint32_t i = 0; i < ng; i++) {
		const char *g = gens->list[i]->name;
		if (!ga[i]) {
			error_at(x->sp, "cannot tell %s of %s from this call%s; write it, as in %s<%s>(…)", g,
				 fd->name, lit ? ": an integer literal has no width of its own" : "", fd->name,
				 lit ? "u32" : "…");
			note_at(gens->list[i]->nsp, "generic parameter '%s' declared here", g);
			V->errors++;
			return;
		}
		int bare = 0;   /* a parameter of type T itself */
		for (uint32_t j = 0; j < np; j++)
			bare |= ft->list[j]->kind == TY_GENERIC && ft->list[j]->decl == gens->list[i]->decl;
		if (compile_only(ga[i]) || (ga[i]->kind == TY_UNIT && bare)) {
			error_at(x->sp, "%s of %s cannot be %s here: %s", g, fd->name, tys(ga[i]),
				 ga[i]->kind == TY_UNIT ? "a parameter of type () carries nothing"
				 : "no value of that type exists at run time");
			V->errors++;
			return;
		}
	}
}

/* A call of a function a program cannot make: one that takes types, and an
 * awaited or spawned async fn with a fn parameter, which would have to be
 * expanded where it is called and be a task's state at once. */
static void check_callee(struct vc *V, struct node *x, struct decl *fd)
{
	const struct node *fn = fd->node;
	for (uint32_t i = 0; i < fn->n; i++) {
		const struct node *prm = fn->list[i];
		if (!prm->ty)
			continue;
		if (prm->ty->kind == TY_TYPE) {
			error_at(x->sp, "'%s' takes a type, so it runs at compile time only: call it as "
				 "comptime %s(…)", fd->name, fd->name);
			V->errors++;
			return;
		}
		if (prm->ty->kind == TY_FN && (fn->flags & NF_ASYNC)) {
			error_at(x->sp, "'%s' is async and takes the function '%s', which is expanded where "
				 "it is called: such a call cannot be awaited or spawned", fd->name, prm->name);
			V->errors++;
			return;
		}
	}
}

static void walk_call(struct vc *V, struct node *x, int depth)
{
	struct node *callee = unparen(x->a), *base = callee;
	if (base->kind == N_INST)
		base = unparen(base->a);
	struct decl *d = named(base);
	if (d && d->kind == DK_BUILTIN && !strcmp(d->name, "is_reachable"))
		return;   /* its argument is a declaration */
	struct node *recv = NULL;
	struct decl *fd = d;
	if (d) {
		walk(V, callee, V_CALLED, depth + 1);
	} else if (base->kind == N_MEMBER) {
		fd = target(V, base, V->cur->mod);
		mark(V, fd, 1);
		if (base->a->ty != t_type) {
			recv = base->a;
			walk_range(V, base->a, 0, depth + 1);
		} else if (base->a->decl && base->a->decl->kind == DK_BUILTIN && !strcmp(base->name, "new") &&
			   (!strcmp(base->a->decl->name, "Atomic") ||
			    !strcmp(base->a->decl->name, "Critical"))) {
			error_at(x->sp, "%s.new makes a static's first value; a local is one function's own "
				 "and needs no %s", base->a->decl->name, base->a->decl->name);
			V->errors++;
			return;
		}
	} else {
		walk(V, callee, V_CALLED, depth + 1);
	}
	int fn = fd && (fd->kind == DK_FN || fd->kind == DK_LOCAL || fd->kind == DK_PARAM);
	if (fd && fd->kind == DK_FN && fd->mod && fd->mod->std && fd->node && !fd->node->c &&
	    (!strcmp(fd->name, "has") || !strcmp(fd->name, "require")))
		return;   /* hw.has(Trait), cpu.has(F): a declaration */
	int where = fn ? V_CALLED : is_constructor(x) ? V_STORED : V_USED;
	int before = V->errors;
	for (uint32_t i = 0; i < x->n; i++)
		if (!(x->list[i]->ty && x->list[i]->ty->kind == TY_VALUE))
			walk(V, x->list[i]->kind == N_NAMED_ARG ? x->list[i]->a : x->list[i], where, depth + 1);
	walk(V, x->b, V_CALLED, depth + 1);
	if (V->errors != before || !fd || fd->kind != DK_FN || !fd->node || fd->node->kind != N_FN ||
	    !fd->ty || fd->ty->kind != TY_FN)
		return;
	check_callee(V, x, fd);
	if (V->errors == before && fd->node->a && fd->node->a->n && fd->node->c)
		check_instance(V, x, callee, recv, fd);
}

static void walk_binding(struct vc *V, struct node *x, int depth)
{
	if (x->op == TOK_KW_STATIC && x->b && x->b->ty)
		check_static(V, x);
	if (x->op == TOK_KW_CONST || x->op == TOK_KW_STATIC)
		return;   /* a constant initialiser */
	struct node *v = unparen(x->c);
	const struct type *t = x->b ? x->b->ty : v ? v->ty : NULL;
	if (v && v->kind == N_UNDEFINED && t && t->kind == TY_FN) {
		error_at(v->sp, "a function value is known at compile time, so it cannot be filled in "
			 "later; bind the function itself with let");
		V->errors++;
		return;
	}
	int before = V->errors;
	walk(V, x->c, x->a->kind == N_IDENT ? x->op == TOK_KW_VAR ? V_VAR : V_CALLED : V_STORED,
	     depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		walk(V, x->list[i], V_USED, depth + 1);
	if (V->errors != before || !t)
		return;
	if (x->b && check_type(V, t, x->b->sp))
		return;
	if (!x->b && t->kind == TY_RESULT && (t->a->kind == TY_ERROR || t->b->kind == TY_ERROR) &&
	    v->kind == N_CALL && is_constructor(v)) {
		int ok = t->b->kind == TY_ERROR;
		error_at(v->sp, "cannot tell the %s type of this Result; give the binding a type: "
			 "'Result<%s, %s>'", ok ? "error" : "Ok", ok ? tys(t->a) : "…", ok ? "…" : tys(t->b));
		V->errors++;
	}
}

static int64_t literal(struct node *x)
{
	int64_t v = 0;
	x = unparen(x);
	if (!x || (x->kind != N_INT && x->kind != N_UNARY && !(named(x) && named(x)->kind == DK_CONST)))
		return 0;
	return const_int(NULL, x, &v, NULL) == 0 ? v : 0;
}

static void walk(struct vc *V, struct node *x, int where, int depth)
{
	if (!x || depth > VALUES_MAX_DEPTH)
		return;
	int before = V->errors;
	if (where == V_STORED && x->ty && x->ty->kind == TY_FUTURE) {
		error_at(x->sp, "a future cannot be stored: its state is part of the async fn that awaits "
			 "it; await it, bind it with let, or spawn it and keep the handle");
		V->errors++;
		return;
	}
	switch (x->kind) {
	case N_PAREN:
		walk(V, x->a, where, depth + 1);
		return;
	case N_IDENT: case N_MEMBER: {
		struct decl *d = named(x);
		if (!d) {
			if (x->kind == N_MEMBER && x->a && x->a->ty != t_type)
				walk(V, x->a, V_USED, depth + 1);
			return;
		}
		mark(V, d, 1);
		if (x->ty == t_type) {
			error_at(x->sp, "'%s' is a type, not a value", x->name);
			V->errors++;
		} else if (x->ty && x->ty->kind == TY_FN && !d->lambda && where != V_CALLED && where != V_VAR) {
			fn_error(V, x->sp, x->name, where);
		} else if (d->kind == DK_CONST && x->ty && (x->ty->kind == TY_FN || held_part(x->ty, 0))) {
			error_at(x->sp, "the constant '%s' holds %s, which only comptime code can use", x->name,
				 x->ty->kind == TY_FN ? "a function" : part_name(held_part(x->ty, 0)));
			V->errors++;
		}
		return;
	}
	case N_CALL:
		walk_call(V, x, depth);
		break;
	case N_SPAWN:
		if (x->a && x->a->kind == N_CALL)
			walk_call(V, x->a, depth + 1);
		else
			walk(V, x->a, V_USED, depth + 1);
		return;
	case N_UNARY:
		if (x->op == TOK_KW_COMPTIME) {
			if (x->ty && x->ty->kind == TY_FN) {
				error_at(x->sp, "a function computed by comptime cannot be used at run time");
				V->errors++;
				return;
			}
			if (!x->val) {
				error_at(x->sp, "comptime runs once for a generic function, not for each "
					 "instance, so this cannot use the function's parameters; pass the "
					 "value in, or compute it in the caller");
				V->errors++;
				return;
			}
			break;   /* its value: the interpreter ran the rest */
		}
		walk(V, x->a, V_USED, depth + 1);
		if (x->op == TOK_AMP && x->a->ty && x->a->ty->kind == TY_UNIT && V->errors == before) {
			error_at(x->sp, "there is nothing to borrow: this is ()");
			V->errors++;
		}
		if (x->op == TOK_TILDE && x->ty && x->ty->kind == TY_INTLIT && V->errors == before) {
			error_at(x->sp, "'~' flips the bits of a width, and this literal has none; give it "
				 "one, as in ~(5 as u8)");
			V->errors++;
		}
		return;
	case N_BINARY: {
		walk(V, x->a, V_USED, depth + 1);
		walk(V, x->b, V_USED, depth + 1);
		if ((x->op != TOK_EQ_EQ && x->op != TOK_BANG_EQ) || V->errors != before || !x->a->ty)
			return;
		struct type *t = strip_refs(x->a->ty);
		const struct type *e = no_eq(t, 0);
		if (!e)
			return;
		if (e->kind == TY_UNIT)
			error_at(x->sp, "there is nothing to compare: both sides are ()");
		else
			error_at(x->sp, "'%s' does not compare %s%s%s at run time; compare the %s", tok_spelling(x->op),
				 tys(e), e == t ? "" : ", which is part of ", e == t ? "" : tys(t),
				 e->kind == TY_REF && !(e->a && e->a->kind == TY_ARRAY) ? "values they point to"
				 : "elements, or bytes with std.str.eq");
		V->errors++;
		return;
	}
	case N_BINDING:
		walk_binding(V, x, depth);
		return;
	case N_RETURN:
		walk(V, x->a, V_RETURNED, depth + 1);
		return;
	case N_ASSIGN:
		if (!(x->a->ty && x->a->ty->kind == TY_FN))
			walk(V, x->a, V_USED, depth + 1);
		walk(V, x->b, x->b && x->b->ty && x->b->ty->kind == TY_FUTURE ? V_USED : V_STORED, depth + 1);
		return;
	case N_STRUCT_LIT: case N_ARRAY: case N_TUPLE: case N_ARRAY_REPEAT: case N_FIELD_INIT:
		if (x->kind != N_STRUCT_LIT)
			walk(V, x->a, V_STORED, depth + 1);
		walk(V, x->b, V_USED, depth + 1);
		for (uint32_t i = 0; i < x->n; i++)
			walk(V, x->list[i], V_STORED, depth + 1);
		break;
	case N_BLOCK:
		walk_block(V, x, where == V_RETURNED ? where : V_USED, depth);
		return;
	case N_TRAILING:
		if (x->a && x->a->kind == N_BLOCK)
			walk_block(V, x->a, V_USED, depth + 1);
		else
			walk(V, x->a, V_USED, depth + 1);
		return;
	case N_RANGE:
		error_at(x->sp, "a range is not a value at run time: it is written in a 'for', an index or "
			 "a match pattern; keep its two bounds instead");
		V->errors++;
		return;
	case N_FOR:
		walk_pattern(V, x->a, depth + 1);
		walk_range(V, x->b, 1, depth + 1);
		walk(V, x->c, V_USED, depth + 1);
		return;
	case N_INDEX:
		walk(V, x->a, V_USED, depth + 1);
		walk_range(V, x->b, 0, depth + 1);
		for (int i = 0; i < 2 && V->errors == before; i++) {
			struct node *r = unparen(x->b), *e = r->kind != N_RANGE ? i ? NULL : r : i ? r->b : r->a;
			if (e && literal(e) < 0) {
				error_at(e->sp, "an index counts from 0, so it is never negative; count from the "
					 "end with xs.len - 1");
				V->errors++;
			}
		}
		return;
	case N_LET_COND: case N_SELECT_ARM: case N_ARM:
		walk_pattern(V, x->a, depth + 1);
		walk(V, x->b, V_USED, depth + 1);
		walk(V, x->c, where == V_RETURNED ? where : V_USED, depth + 1);
		return;
	case N_CAST:
		walk(V, x->a, V_USED, depth + 1);
		return;
	case N_INST:
		walk(V, x->a, where, depth + 1);
		return;
	case N_TY_ARRAY: case N_TY_REF: case N_TY_OPT: case N_TY_TUPLE: case N_TY_FN:
	case N_TY_BITS: case N_TY_SHARED: case N_TY_VARMODE: case N_TY_PTR: case N_OPAQUE:
		return;
	default:
		walk(V, x->a, V_USED, depth + 1);
		walk(V, x->b, V_USED, depth + 1);
		walk(V, x->c, V_USED, depth + 1);
		walk(V, x->d, V_USED, depth + 1);
		for (uint32_t i = 0; i < x->n; i++)
			walk(V, x->list[i], x->kind == N_MATCH && where == V_RETURNED ? where : V_USED, depth + 1);
		return;
	}
	const struct type *h = V->errors == before ? held_part(x->ty, 0) : NULL;
	if (h) {
		error_at(x->sp, "this makes a %s, and %s cannot be stored in another value at run time",
			 tys(x->ty), part_name(h));
		V->errors++;
	}
}

static void check_static(struct vc *V, struct node *x)
{
	if (x->b->ty->kind != TY_FN) {
		check_type(V, x->b->ty, x->b->sp);
		return;
	}
	error_at(x->b->sp, "a function value is known at compile time, so a static does not hold one; "
		 "call the function by its name");
	V->errors++;
}

static void check_fn(struct vc *V, struct vfn *F)
{
	struct node *fn = F->fn;
	V->cur = F;
	for (uint32_t i = 0; i < fn->n; i++) {
		struct node *prm = fn->list[i];
		if (!prm->ty || !prm->a)
			continue;
		if (prm->ty->kind == TY_TYPE || prm->ty->kind == TY_RANGE)
			return;   /* the interpreter's: its calls are refused */
		if (prm->ty->kind == TY_UNIT) {
			error_at(prm->a->sp, "a parameter of type () carries nothing; leave '%s' out", prm->name);
			V->errors++;
		} else {
			check_type(V, prm->ty, prm->a->sp);
		}
	}
	const struct type *ft = fn->decl ? fn->decl->ty : NULL, *ret = ft && ft->kind == TY_FN ? ft->a : NULL;
	if (ret == t_type)
		return;
	if (fn->b && ret)
		check_type(V, ret, fn->b->sp);
	if (fn->c->kind == N_BLOCK)
		walk_block(V, fn->c, ret && ret->kind == TY_FN ? V_RETURNED : V_USED, 0);
	else
		walk(V, fn->c, V_RETURNED, 0);
}

int values_check(struct program *p)
{
	struct vc Vx, *V = &Vx;
	memset(V, 0, sizeof *V);
	V->p = p;
	collect(V);
	uint32_t n = V->n, cap = 16;
	while (cap < 2 * n + 2)
		cap *= 2;
	V->f = arena_alloc(&V->a, (n ? n : 1) * sizeof *V->f);
	V->keys = arena_alloc(&V->a, cap * sizeof *V->keys);
	V->vals = arena_alloc(&V->a, cap * sizeof *V->vals);
	V->todo = arena_alloc(&V->a, (n ? n : 1) * sizeof *V->todo);
	V->mask = cap - 1;
	collect(V);
	/* what comptime code names, and what that names */
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t j = 0; j < p->mods[i]->nfiles; j++) {
			struct node *root = p->mods[i]->files[j].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				comptime_names(V, x, p->mods[i], 0, 0);
				if (x->kind == N_BINDING && x->op == TOK_KW_STATIC && x->b && x->b->ty)
					check_static(V, x);
			}
		}
	for (uint32_t i = 0; i < V->n; i++)
		if (has_attr(V->f[i].fn, ATTR_COMPTIME) && !V->f[i].ct)
			mark(V, V->f[i].fn->decl, 0);
	while (V->ntodo) {
		struct vfn *F = &V->f[V->todo[--V->ntodo]];
		comptime_names(V, F->fn->c, F->mod, 1, 0);
	}
	/* the rest runs, and what it names in turn */
	for (uint32_t i = V->n; i-- > 0;)   /* a stack: the first function's errors first */
		if (!V->f[i].ct && !V->f[i].rt) {
			V->f[i].rt = 1;
			V->todo[V->ntodo++] = i;
		}
	while (V->ntodo) {
		struct vfn *F = &V->f[V->todo[--V->ntodo]];
		if (!has_attr(F->fn, ATTR_COMPTIME))   /* calling one is the lowering's error */
			check_fn(V, F);
	}
	arena_free(&V->a);
	return V->errors;
}
