/* Type checker, part 2: function bodies. Every expression is checked
 * against an expected type when the context gives one (so [], "...",
 * None and integer literals take their type from it) and gets node->ty.
 * Locals get decl->ty when their binding is checked. */

#include "power.h"
#include "types_impl.h"
#include "calls.h"
#include "fmt.h"
#include "program.h"
#include "reflect.h"
#include "shader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


/* A UART's type (docs/fmt.md §4): a struct whose first generic parameter
 * is a value named `baud` (hal.uart's SoftTx<baud>, a serial port's
 * Usart<baud>), given here as a value. */
static int uart_type(const struct type *t)
{
	const struct node *s = t && t->kind == TY_STRUCT && t->decl ? t->decl->node : NULL;
	const struct node *g = s && s->kind == N_STRUCT ? s->a : NULL;
	return g && g->n && g->list[0]->name && !strcmp(g->list[0]->name, "baud") && t->n &&
	       t->list[0]->kind == TY_VALUE;
}

static struct type *expr(struct tc *c, struct node *x, struct type *want);
static struct type *block(struct tc *c, struct node *x, struct type *want);
static struct type *block_in(struct tc *c, struct node *x, struct type *want, int discard);
static int branches_discarded(const struct node *s);
static void dropped_future(struct node *s, struct type *t);
static struct type *fn_lit(struct tc *c, struct node *x);
static struct type *discarded_block(struct tc *c, struct node *x);
static void bind_pattern(struct tc *c, struct node *x, struct type *t);

static const char *sp_ram, *sp_flash, *sp_eeprom;

static const char *iname(struct tc *c, const char *s)
{
	return intern_cstr(&c->p->names, s);
}

/* ---- coercion ------------------------------------------------------------ */

static int assignable(struct type *g, struct type *w)
{
	if (ty_match(w, g) || g->kind == TY_NEVER)
		return 1;
	/* A bits(uN) value is a uN with named fields: a number may be stored. */
	if (w->kind == TY_BITS && (g->kind == TY_INTLIT || ty_match(w->a, g)))
		return 1;
	if (g->kind == TY_INTLIT)
		return (w->kind == TY_INT && !(w->flags & INT_VAR)) || has_int_bound(w);
	if (w->kind == TY_PTR) {
		/* A raw pointer of C (docs/cabi.md §2) takes a pointer, a reference
		 * to what it points at, or a ?&T; a *mut T only what may be written. */
		const struct type *r = g->kind == TY_OPTION ? g->a : g;
		if (g->kind == TY_PTR)
			return ty_match(w->a, g->a) && (!(w->sub & REF_MUT) || (g->sub & REF_MUT));
		if (r->kind != TY_REF || r->b || !ty_match(w->a, r->a))
			return 0;
		if ((w->sub & REF_MUT) && !(r->sub & REF_MUT))
			return 0;
		return !r->name || !strcmp(r->name, "ram") || (!strcmp(r->name, "flash") && !(w->sub & REF_MUT));
	}
	if (g->kind != w->kind) {
		/* References are transparent: a &T reads as a T. */
		return g->kind == TY_REF && !g->b && w->kind != TY_REF && ty_match(w, g->a) &&
		       !type_is_affine(w);
	}
	switch (w->kind) {
	case TY_REF:
		/* A pool link is a reference into its pool's slot. */
		if (!w->b && g->b && (g->flags & REF_POOL) && ty_match(w->a, g->a))
			return 1;
		if (w->b || g->b)
			return 0;
		if ((w->sub & REF_MUT) && !(g->sub & REF_MUT))
			return 0;
		if (w->name && w->name != g->name)  /* spaces never convert */
			return 0;
		if (ty_match(w->a, g->a))
			return 1;
		/* The array family: any member, borrowed, is a &[T]; a grow-shrink
		 * array, borrowed, is also a grow-only one (it is laid out the
		 * same, and a grow-only one is only pushed: docs/collections.md
		 * §5). */
		if (w->a->kind == TY_ARRAY && w->a->sub == ARR_GROW && g->a->kind == TY_ARRAY &&
		    g->a->sub == ARR_SHRINK && ty_match(w->a->a, g->a->a))
			return 1;
		return w->a->kind == TY_ARRAY && w->a->sub == ARR_FROZEN &&
		       g->a->kind == TY_ARRAY && ty_match(w->a->a, g->a->a);
	case TY_OPTION:
		return assignable(g->a, w->a) && (g->a->kind == TY_REF || ty_match(w->a, g->a) ||
						   g->a->kind == TY_INTLIT || g->a->kind == TY_NEVER);
	case TY_RESULT:
		return assignable(g->a, w->a) && assignable(g->b, w->b);
	case TY_TUPLE:
		if (g->n != w->n || g->decl != w->decl)
			return 0;
		for (uint32_t i = 0; i < w->n; i++)
			if (!assignable(g->list[i], w->list[i]))
				return 0;
		return 1;
	default:
		return 0;
	}
}

/* The value of an integer literal expression (5, -5, (5)). */
static int literal_value(struct node *x, int64_t *v)
{
	uint64_t u;
	while (x && x->kind == N_PAREN)
		x = x->a;
	if (!x)
		return 0;
	if (x->kind == N_INT && int_literal(x, &u) == 0 && u <= INT64_MAX) {
		*v = (int64_t)u;
		return 1;
	}
	if (x->kind == N_UNARY && x->op == TOK_MINUS && literal_value(x->a, v)) {
		*v = -*v;
		return 1;
	}
	return 0;
}

static int coerce(struct tc *c, struct node *x, struct type *g, struct type *w)
{
	(void)c;
	if (!w || assignable(g, w)) {
		int64_t v;
		struct type *iw = w && w->kind == TY_BITS ? w->a : w;
		if (iw && g->kind == TY_INTLIT && iw->kind == TY_INT && literal_value(x, &v) &&
		    !int_fits(iw, v, v < 0)) {
			error_at(x->sp, "integer literal %lld does not fit in %s", (long long)v, tys(iw));
			return 0;
		}
		return 1;
	}
	if (w->kind == TY_UNITQ && is_int(g))
		error_at(x->sp, "expected %s, found %s; say what the number is, as in 500.ms()",
			 tys(w), tys(g));
	else if (w->kind == TY_INT && g->kind == TY_INT)
		error_at(x->sp, "expected %s, found %s; Gyr never converts integers implicitly, "
			 "write 'as %s'", tys(w), tys(g), tys(w));
	else if (w->kind == TY_REF && g->kind == TY_ARRAY)
		error_at(x->sp, "expected %s, found %s; borrow it with '&'", tys(w), tys(g));
	else if (w->kind == TY_REF && g->kind == TY_REF && w->name && w->name != g->name &&
		 ty_match(w->a, g->a))
		error_at(x->sp, "expected %s, found %s; memory spaces do not convert", tys(w), tys(g));
	else if (w->kind == TY_REF && g->kind == TY_REF && (w->sub & REF_MUT) &&
		 !(g->sub & REF_MUT))
		error_at(x->sp, "expected %s, found %s; borrow it with '&mut'", tys(w), tys(g));
	else
		error_at(x->sp, "expected %s, found %s", tys(w), tys(g));
	return 0;
}

static struct type *expect(struct tc *c, struct node *x, struct type *want)
{
	struct type *g = expr(c, x, want);
	if (!want)
		return g;
	coerce(c, x, g, want);
	return g->kind == TY_NEVER ? g : want;
}

/* ---- places -------------------------------------------------------------- */

struct place {
	int ok;              /* names a location */
	int mut;
	const char *space;   /* NULL: any (a space-generic reference) */
	struct decl *root;   /* the binding, when not through a reference */
	int via_ref;
};

/* A struct of the standard library declared #[sync]: one of the full
 * executor's primitives (docs/exec.md §14.7). */
static int sync_type(const struct type *t)
{
	const struct node *n = t && t->kind == TY_STRUCT && t->decl ? t->decl->node : NULL;
	for (uint32_t i = 0; n && n->attrs && i < n->attrs->n; i++)
		if (n->attrs->list[i]->op == ATTR_SYNC + 1)
			return 1;
	return 0;
}

/* A container of the standard library declared #[empty]: its zero is
 * its empty value, made by T.new() (docs/collections.md §2). */
static int empty_type(const struct type *t)
{
	const struct node *n = t && t->kind == TY_STRUCT && t->decl ? t->decl->node : NULL;
	for (uint32_t i = 0; n && n->attrs && i < n->attrs->n; i++)
		if (n->attrs->list[i]->op == ATTR_EMPTY + 1)
			return 1;
	return 0;
}

static void place_of(struct tc *c, struct node *x, struct place *pl)
{
	memset(pl, 0, sizeof *pl);
	while (x && x->kind == N_PAREN)
		x = x->a;
	if (!x)
		return;
	struct decl *d = (x->kind == N_IDENT || x->kind == N_MEMBER) ? x->decl : NULL;
	if (d) {
		pl->root = d;
		switch (d->kind) {
		case DK_LOCAL: case DK_PARAM:
			pl->ok = 1;
			pl->mut = d->mut;
			pl->space = sp_ram;
			return;
		case DK_STATIC:
			pl->ok = 1;
			pl->mut = d->mut;
			pl->space = d->node && d->node->d && !calls_shared_decl(d) &&
				!power_region_name(d->node->d->name) ? iname(c, d->node->d->name)
				: sp_ram;   /* a shared static's `in`, or a static's region (docs/power.md §4), names a region of RAM */
			return;
		case DK_CONST:
			pl->ok = 1;
			pl->space = sp_flash;
			return;
		case DK_REG:  /* access rules: reg_check_fn() */
			pl->ok = pl->mut = 1;
			return;
		default:
			pl->root = NULL;
			return;
		}
	}
	if (x->kind == N_MEMBER || x->kind == N_INDEX) {
		struct type *bt = x->a->ty;
		if (bt && x->kind == N_MEMBER && sync_type(strip_refs(bt))) {
			/* A sync primitive's fields are written through any
			 * reference to it (docs/exec.md §14.7): only its module's
			 * functions can name them. */
			place_of(c, x->a, pl);
			pl->ok = pl->mut = 1;
			pl->via_ref = 0;
			if (pl->space != sp_flash && pl->space != sp_eeprom)
				pl->space = sp_ram;
			return;
		}
		if (bt && x->kind == N_INDEX && is_pool(strip_refs(bt))) {
			/* A pool's slots are written through it, as an Atomic's
			 * value is: doc.pdf's `static pool` takes push and &mut
			 * pool[1]. Its space still counts. */
			place_of(c, x->a, pl);
			pl->ok = pl->mut = 1;
			return;
		}
		if (bt && bt->kind == TY_REF && (bt->flags & REF_POOL)) {  /* through a pool link */
			pl->ok = pl->mut = 1;
			pl->space = sp_ram;
			return;
		}
		if (bt && bt->kind == TY_REF) {
			pl->ok = 1;
			pl->via_ref = 1;
			pl->mut = (bt->sub & REF_MUT) != 0;
			pl->space = bt->name;
			return;
		}
		if (bt && bt->kind == TY_ERROR) {
			pl->ok = pl->mut = 1;
			return;
		}
		place_of(c, x->a, pl);
	}
}

/* Reports why the place cannot be written ("assign to", "borrow ... as
 * &mut", "modify"). Returns 1 if it can. */
static int check_writable(struct tc *c, struct node *x, const char *verb)
{
	struct place pl;
	place_of(c, x, &pl);
	if (!pl.ok) {
		error_at(x->sp, "cannot %s this expression: it is not a variable, field or element",
			 verb);
		return 0;
	}
	if (pl.space == sp_flash) {
		if (pl.via_ref)
			error_at(x->sp, "cannot write through a &flash reference: flash is read-only");
		else
			error_at(x->sp, "cannot %s '%s': it lives in flash, which is read-only", verb,
				 pl.root ? pl.root->name : "this");
		return 0;
	}
	if (pl.space == sp_eeprom) {
		error_at(x->sp, "cannot write through a &eeprom reference; write EEPROM with "
			 "eeprom.write");
		return 0;
	}
	if (pl.mut)
		return 1;
	if (pl.via_ref) {
		error_at(x->sp, "cannot write through a & reference; it needs &mut");
	} else if (pl.root) {
		struct decl *d = pl.root;
		if (d->payload)
			error_at(x->sp, "cannot %s payload field '%s': it is reached through a & "
				 "reference; match on a &mut", verb, d->name);
		else if (d->kind == DK_PARAM && d->node && d->node->kind == N_PARAM)
			error_at(x->sp, "cannot %s parameter '%s'; declare it 'var %s'", verb, d->name,
				 d->name);
		else if (d->kind == DK_PARAM)
			error_at(x->sp, "cannot %s block parameter '%s'", verb, d->name);
		else if (d->kind == DK_STATIC)
			error_at(x->sp, "cannot %s static '%s'; declare it 'static var'", verb, d->name);
		else if (d->kind == DK_CONST)
			error_at(x->sp, "cannot %s constant '%s'", verb, d->name);
		else
			error_at(x->sp, "cannot %s '%s': it is declared with let; declare it with var",
				 verb, d->name);
	}
	return 0;
}

/* ---- names --------------------------------------------------------------- */

/* The type a name denotes when it is used as a value that names a type
 * (Level in Level.Hot, Atomic in Atomic.new). NULL if it is not one. */
static struct type *named_type(struct tc *c, struct node *x)
{
	if (!x || (x->kind != N_IDENT && x->kind != N_MEMBER) || !x->decl)
		return NULL;
	struct decl *d = x->decl;
	switch (d->kind) {
	case DK_STRUCT: case DK_ENUM: {
		struct type *args[16];
		uint32_t n = d->node->a ? d->node->a->n : 0;
		for (uint32_t i = 0; i < n && i < 16; i++)
			args[i] = t_error;
		return t_named(d->kind == DK_STRUCT ? TY_STRUCT : TY_ENUM, d, args, n);
	}
	case DK_TYPE: case DK_GENERIC:
		return t_type;
	case DK_BUILTIN: {
		const char *s = d->name;
		if (!strcmp(s, "Some") || !strcmp(s, "None") || !strcmp(s, "Ok") || !strcmp(s, "Err") ||
		    !strcmp(s, "core") || !strcmp(s, "io") || !strcmp(s, "assert") ||
		    !strcmp(s, "is_reachable"))
			return NULL;
		return t_type;
	}
	default:
		return NULL;
	}
}

static struct type *ident(struct tc *c, struct node *x, struct type *want)
{
	struct decl *d = x->decl;
	if (!d)
		return t_error;
	switch (d->kind) {
	case DK_LOCAL: case DK_PARAM:
		if (!d->ty && d->node && (d->node->flags & NF_IMPLICIT)) {
			if (d->node->op == 0)
				error_at(x->sp, "'it' names the one value a block is given, but this "
					 "block is given none");
			else
				error_at(x->sp, "'it' names the one value a block is given, but this "
					 "block is given %u; name them, as in { a, b => ... }",
					 d->node->op);
			return t_error;
		}
		return d->ty ? d->ty : t_error;
	case DK_CONST: case DK_STATIC: case DK_FN: case DK_REG: case DK_PROGRAM: case DK_SHADER:
		return decl_type(c, d);
	case DK_BUILTIN:
		if (!strcmp(d->name, "None")) {
			if (want && want->kind == TY_OPTION)
				return want;
			if (want && want->kind != TY_ERROR) {
				error_at(x->sp, "expected %s, found None", tys(want));
				return t_error;
			}
			if (!want && !c->want_lost)
				error_at(x->sp, "cannot tell which Option 'None' is; give the binding a type");
			return t_error;
		}
		if (!strcmp(d->name, "core") || !strcmp(d->name, "io"))
			return t_error;
		if (!strcmp(d->name, "is_reachable")) {
			error_at(x->sp, "is_reachable needs a function name, as in is_reachable(start)");
			return t_error;
		}
		if (!strcmp(d->name, "assert")) {
			error_at(x->sp, "'assert' is called with the condition, as in assert(x == 1)");
			return t_error;
		}
		if (!strcmp(d->name, "Some") || !strcmp(d->name, "Ok") || !strcmp(d->name, "Err")) {
			error_at(x->sp, "'%s' needs its value, as in %s(x)", d->name, d->name);
			return t_error;
		}
		return t_type;
	case DK_GENERIC: {
		struct type *vt = value_generic(d);  /* <N: usize>: a constant of the instance */
		return vt ? vt : t_type;
	}
	case DK_STRUCT: case DK_ENUM: case DK_TYPE:
		return t_type;
	case DK_MODULE:
		error_at(x->sp, "module '%s' is not a value", d->name);
		return t_error;
	default:
		return t_error;
	}
}

/* ---- methods ------------------------------------------------------------- */

#define MAX_ARGS 64

static const struct {
	const char *name, *unit;
} unit_methods[] = {
	{"ns", "Duration"}, {"us", "Duration"}, {"ms", "Duration"}, {"s", "Duration"},
	{"min", "Duration"}, {"h", "Duration"},
	{"hz", "Frequency"}, {"khz", "Frequency"}, {"mhz", "Frequency"}, {"baud", "Frequency"},
	{"v", "Voltage"}, {"mv", "Voltage"},
	{"cycles", "Cycles"},
};

static const char *unit_of(const char *method)
{
	for (size_t i = 0; i < sizeof unit_methods / sizeof *unit_methods; i++)
		if (!strcmp(unit_methods[i].name, method))
			return unit_methods[i].unit;
	return NULL;
}

static void args_loose(struct tc *c, struct node *x)
{
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i];
		expr(c, a->kind == N_NAMED_ARG ? a->a : a, NULL);
	}
	if (x->b) {
		struct node *tb = x->b;
		for (uint32_t i = 0; i < tb->n; i++)
			if (tb->list[i]->decl)
				tb->list[i]->decl->ty = t_error;
		block(c, tb->a, NULL);
	}
}

static int argc_is(struct node *x, uint32_t n, const char *what)
{
	if (x->n == n)
		return 1;
	error_at(x->sp, "%s takes %u argument%s but %u %s given", what, n, n == 1 ? "" : "s",
		 x->n, x->n == 1 ? "was" : "were");
	return 0;
}

static struct type *apply(struct tc *c, struct node *x, struct decl *fd, struct type *ft,
			  struct node *recv, struct type *want);

static struct decl *find_method(struct tc *c, struct type *t, const char *name)
{
	t = strip_refs(t);
	if (!t || (t->kind != TY_STRUCT && t->kind != TY_ENUM))
		return NULL;
	struct module *mods[2] = {t->decl->mod, c->mod};
	for (int i = 0; i < 2; i++) {
		struct decl *m = mods[i] ? symtab_get(&mods[i]->items, name) : NULL;
		if (!m || m->kind != DK_FN || !m->node || m->node->n == 0)
			continue;
		struct type *ft = decl_type(c, m);
		if (ft->kind == TY_FN && ft->n) {
			struct type *p0 = strip_refs(ft->list[0]);
			if (p0->kind == t->kind && p0->decl == t->decl)
				return m;
		}
	}
	return NULL;
}

/* r.or_else { e => body } on a Result<T, E>: when r is Err(e), runs the
 * block with the error (named, or `it`); the value is Some(v) for Ok(v),
 * else None after the block. It takes r by value, and the block's own
 * value is dropped. */
static struct type *or_else(struct tc *c, struct node *x, struct type *rt, struct type *t)
{
	struct node *tb = x->b;
	if (x->n || !tb) {
		error_at(x->sp, "'or_else' takes a block, as in r.or_else { e => ... }");
		args_loose(c, x);
		return t_error;
	}
	if (rt->kind == TY_REF)
		error_at(x->a->a->sp, "'or_else' takes the Result by value, not %s", tys(rt));
	if (tb->n != 1)
		error_at(tb->sp, "the block of 'or_else' takes the error, one parameter; it names %u",
			 tb->n);
	for (uint32_t i = 0; i < tb->n; i++) {
		struct node *prm = tb->list[i];
		prm->ty = i == 0 ? t->b : t_error;
		if (prm->decl)
			prm->decl->ty = prm->ty;
	}
	tb->ty = t_error;
	block(c, tb->a, NULL);
	x->a->op = 1;  /* takes the receiver by value (affine.c) */
	return t_option(t->a);
}

/* v.to_bytes() on a wire value of fixed size: its bytes, [u8; size], a
 * copy of the value as it is laid out (docs/bytes.md §2). */
static struct type *to_bytes(struct tc *c, struct node *x, struct type *t)
{
	char buf[160];
	argc_is(x, 0, "to_bytes");
	const char *why = wire_why(t, 0, buf, sizeof buf);
	if (why) {
		error_at(x->a->nsp, "%s has no byte image for to_bytes: %s", tys(t), why);
		return t_error;
	}
	if (t->kind == TY_ERROR || t->kind == TY_GENERIC || type_layout(t) != 0)
		return t_error;
	(void)c;
	return t_array(t_u8, ARR_FIXED, t->size, NULL);
}

/* pool.free(link) on a static Pool(T, N, gen), link one of its own
 * (docs/bytes.md §5.2); a plain Pool has no free (§5.1). */
static struct type *pool_free(struct tc *c, struct node *x, struct node *recv, struct type *t)
{
	if (!pool_gen(t)) {
		error_at(x->a->nsp, "free needs Pool(T, N, gen): %s is push-only, and a slot freed "
			 "under a live link would read the next occupant", tys(t));
		args_loose(c, x);
		return t_unit;
	}
	struct node *r = recv;
	while (r && r->kind == N_PAREN)
		r = r->a;
	struct decl *pd = r && (r->kind == N_IDENT || r->kind == N_MEMBER) ? r->decl : NULL;
	struct type *lt = expr(c, x->list[0], NULL);
	if (lt->kind == TY_ERROR)
		return t_unit;
	if (lt->kind != TY_REF || !(lt->flags & REF_GEN) || lt->a != t->list[0]) {
		error_at(x->list[0]->sp, "free takes a link to a slot of %s, not %s", tys(t), tys(lt));
		return t_unit;
	}
	if (!pd || pd->kind != DK_STATIC || lt->decl != pd)
		error_at(x->list[0]->sp, "free takes a link into the pool it frees, and %s is a link "
			 "into '%s'", tys(lt), lt->decl ? lt->decl->name : "?");
	return t_unit;
}

/* o.unwrap(), r.expect("why"): the payload of Some or Ok, else a trap
 * (docs/bytes.md §2). expect's message is a string literal; a part drops
 * it, comptime prints it. Both take the receiver by value. */
static struct type *unwrap(struct tc *c, struct node *x, struct type *t)
{
	const char *m = x->a->name;
	if (!argc_is(x, m[0] == 'u' ? 0 : 1, m)) {
		args_loose(c, x);
	} else if (m[0] == 'e') {
		struct node *msg = x->list[0];
		expr(c, msg, NULL);
		if (msg->kind != N_STRING)
			error_at(msg->sp, "expect takes the message as a string literal, as in "
				 ".expect(\"ble init\")");
	}
	x->a->op = 1;
	return t->a;
}

/* ---- log calls (docs/fmt.md §3) ------------------------------------------ */

static int fn_has_attr(const struct node *fn, int kind)
{
	for (uint32_t i = 0; fn && fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == kind + 1)
			return 1;
	return 0;
}

/* The record kind of a log argument's type, or -1. */
static int log_kind(const struct type *t)
{
	if (t->kind == TY_BOOL)
		return FK_BOOL;
	if (t->kind == TY_INT && (t->flags & INT_FIXED))   /* q<I,F>: its raw bits */
		return t->bits == 8 ? FK_Q8 : t->bits == 16 ? FK_Q16 : t->bits == 32 ? FK_Q32 : -1;
	if (t->kind != TY_INT || (t->flags & (INT_ENDIAN | INT_VAR | INT_FIXED)) ||
	    t->name == t_usize->name || !strcmp(t->name, "isize"))
		return -1;
	int k = t->bits == 8 ? 0 : t->bits == 16 ? 1 : t->bits == 32 ? 2 : t->bits == 64 ? 3 : -1;
	return k < 0 ? -1 : (t->flags & INT_SIGNED) ? FK_I8 + k : FK_U8 + k;
}

static struct node *synth(struct tc *c, int kind, span sp)
{
	struct node *n = arena_alloc(&c->p->a, sizeof *n);
	memset(n, 0, sizeof *n);
	n->kind = (uint16_t)kind;
	n->sp = n->nsp = sp;
	return n;
}

/* recv.NAME(args) as a method call node. */
static struct node *synth_call(struct tc *c, struct node *recv, const char *name, struct node **args,
			       uint32_t n, span sp)
{
	struct node *r = synth(c, N_IDENT, sp);
	*r = *recv;
	struct node *m = synth(c, N_MEMBER, sp);
	m->a = r;
	m->name = iname(c, name);
	struct node *x = synth(c, N_CALL, sp);
	x->a = m;
	x->list = arena_alloc(&c->p->a, (n + 1) * sizeof *x->list);
	for (uint32_t i = 0; i < n; i++)
		x->list[i] = args[i];
	x->n = n;
	return x;
}

/* log.info("x = {}", x): a call of a #[format] level of std.fmt is a
 * deferred log record. Checks the format string against the arguments,
 * gives the call the next ID in the program's log table, and becomes the
 * block { log.start(ID); log.put_u16(x) } that sends it. */
static struct type *log_call(struct tc *c, struct node *x, struct decl *fd)
{
	struct node *callee = x->a, *recv = callee->a, *f = x->n ? x->list[0] : NULL;
	char err[256];
	if (!f || f->kind != N_STRING) {
		error_at(f ? f->sp : x->sp, "a log call's first argument is its format string, a "
			 "string literal, as in %s(\"t = {}\", t)", fd->name);
		args_loose(c, x);
		return t_error;
	}
	const struct source_file *sf = diag_file(f->sp.file);
	const char *ts = sf->text + f->sp.start, *te = sf->text + f->sp.end;
	while (ts < te && *ts != '"')
		ts++;
	ts++;
	te--;
	int holes = te - ts > FMT_MAX_TEXT ? -2 : fmt_scan(ts, (size_t)(te - ts), err, sizeof err);
	if (holes < 0) {
		if (holes == -2)
			error_at(f->sp, "a format string longer than FMT_MAX_TEXT = %d bytes", FMT_MAX_TEXT);
		else
			error_at(f->sp, "%s", err);
		args_loose(c, x);
		return t_error;
	}
	uint32_t nargs = x->n - 1;
	if ((uint32_t)holes != nargs) {
		error_at(x->sp, "the format string has %d placeholder%s, and the call gives %u "
			 "argument%s", holes, holes == 1 ? "" : "s", nargs, nargs == 1 ? "" : "s");
		args_loose(c, x);
		return t_error;
	}
	if (nargs > FMT_MAX_ARGS) {
		error_at(x->sp, "a log call takes at most FMT_MAX_ARGS = %d arguments", FMT_MAX_ARGS);
		args_loose(c, x);
		return t_error;
	}
	struct node *r = recv;
	while (r->kind == N_MEMBER || r->kind == N_PAREN)
		r = r->a;
	if (r->kind != N_IDENT && r->kind != N_SELF) {
		error_at(recv->sp, "log through a variable or a field: the call writes to the logger "
			 "once per argument");
		args_loose(c, x);
		return t_error;
	}
	uint8_t kinds[FMT_MAX_ARGS], fracs[FMT_MAX_ARGS];
	int bad = 0;
	for (uint32_t i = 0; i < nargs; i++) {
		struct node *a = x->list[i + 1];
		struct type *t = expr(c, a, NULL);
		int k = t->kind == TY_ERROR ? -2 : log_kind(t);
		if (t->kind == TY_INTLIT) {
			error_at(a->sp, "the type of log argument %u is not known: give it one, as in (5 "
				 "as u16)", i + 1);
			bad = 1;
		} else if (k == -1) {
			error_at(a->sp, "log argument %u is %s; a record carries u8 .. u64, i8 .. i64, "
				 "bool and q<I,F> of 8, 16 or 32 bits", i + 1, tys(t));
			bad = 1;
		} else if (k < 0) {
			bad = 1;
		} else {
			kinds[i] = (uint8_t)k;
			fracs[i] = k >= FK_Q8 ? (uint8_t)t->len : 0;
		}
	}
	if (bad)
		return t_error;
	if (!c->p->logs) {
		c->p->logs = arena_alloc(&c->p->a, sizeof *c->p->logs);
		memset(c->p->logs, 0, sizeof *c->p->logs);
		c->p->logs->a = &c->p->a;
	}
	uint32_t line, col;
	diag_line_col(x->sp.file, x->sp.start, &line, &col);
	const char *fname = diag_file(x->sp.file)->name, *slash = strrchr(fname, '/');
	char loc[300];
	snprintf(loc, sizeof loc, "%s:%u:%u", slash ? slash + 1 : fname, line, col);
	int level = 0;
	for (int k = 0; k < FL__COUNT; k++)
		if (!strcmp(fmt_level_names[k], fd->name))
			level = k;
	struct fmt_site *s = fmt_add(c->p->logs, level, ts, (size_t)(te - ts), loc);
	if (!s) {
		error_at(x->sp, "the program makes more than FMT_MAX_SITES = %d log calls",
			 FMT_MAX_SITES);
		return t_error;
	}
	s->nargs = (uint8_t)nargs;
	memcpy(s->args, kinds, nargs);
	memcpy(s->frac, fracs, nargs);
	/* The logger's baud, when its sink is a UART (docs/fmt.md §4). */
	struct type *lt = strip_refs(recv->ty), *st = lt && lt->n ? lt->list[0] : NULL;
	if (uart_type(st) && !c->p->logs->baud) {
		c->p->logs->baud = st->list[0]->len;
		c->p->logs->sink = st->decl;
	}
	/* or the part's console, hal.usbjtag's port (docs/fmt.md §5) */
	if (st && st->kind == TY_STRUCT && st->decl && st->decl->mod && !strcmp(st->decl->mod->name, "hal.usbjtag") &&
	    !c->p->logs->baud && !c->p->logs->console[0])
		snprintf(c->p->logs->console, sizeof c->p->logs->console, "usb-serial-jtag");

	/* The record: the ID as an integer literal (its digits are a source
	 * file of their own), then the arguments. */
	char digits[8];
	int dl = snprintf(digits, sizeof digits, "%u", s->id);
	struct node *id = synth(c, N_INT, x->sp);
	id->sp = (span){diag_add_file("<log ID>", digits, (size_t)dl), 0, (uint32_t)dl};
	struct node **stmts = arena_alloc(&c->p->a, (nargs + 1) * sizeof *stmts);
	stmts[0] = synth_call(c, recv, "start", &id, 1, x->sp);
	for (uint32_t i = 0; i < nargs; i++) {
		char name[16];
		struct node *arg = x->list[i + 1];
		int k = kinds[i];
		if (k >= FK_Q8) {
			/* a q<I,F> goes as its raw bits: put_iN(arg as iN) */
			k = FK_I8 + (k - FK_Q8);
			struct node *cast = synth(c, N_CAST, arg->sp), *ty = synth(c, N_IDENT, arg->sp);
			ty->name = iname(c, fmt_kind_names[k]);
			ty->decl = symtab_get(&c->p->builtins, ty->name);
			cast->a = arg;
			cast->b = ty;
			arg = cast;
		}
		snprintf(name, sizeof name, "put_%s", fmt_kind_names[k]);
		stmts[i + 1] = synth_call(c, recv, name, &arg, 1, arg->sp);
	}
	x->kind = N_BLOCK;
	x->flags = 0;
	x->a = x->b = NULL;
	x->list = stmts;
	x->n = nargs + 1;
	for (uint32_t i = 0; i <= nargs; i++)
		expr(c, stmts[i], NULL);
	x->ty = t_unit;
	return t_unit;
}

/* ---- format calls (docs/fmt.md §9) ---------------------------------------- */

/* What a #[format] function that is no log level declares as its last
 * parameter: 1 for the block of a format call, fn(&mut Writer) (*st: the
 * Writer); 2 for a Text<n> (*st: it); 3 for push/format_into taking a
 * single &mut [u8; >..] or &mut [u8; >..<] and returning usize; 0 for neither. */
static int format_tail(struct tc *c, struct decl *fd, struct type **st)
{
	struct type *ft = decl_type(c, fd);
	if (!ft || ft->kind != TY_FN || !ft->n)
		return 0;
	struct type *l = ft->list[ft->n - 1];
	if (l->kind == TY_FN && l->n == 1) {
		struct type *w = strip_refs(l->list[0]);
		if (w && w->kind == TY_STRUCT && w->name && !strcmp(w->name, "Writer")) {
			*st = w;
			return 1;
		}
	}
	if (ft->n == 1 && ft->a == t_usize && l->kind == TY_REF && (l->sub & REF_MUT)) {
		struct type *w = l->a;
		if (w && w->kind == TY_ARRAY && w->a == t_u8 &&
		    (w->sub == ARR_GROW || w->sub == ARR_SHRINK)) {
			*st = l;
			return 3;
		}
	}
	if (l->kind == TY_STRUCT && l->name && !strcmp(l->name, "Text") && l->n == 1 &&
	    l->list[0]->kind == TY_VALUE) {
		*st = l;
		return 2;
	}
	return 0;
}

/* A node whose text is its own source file: a number or a string the
 * checker writes (the pieces of a format string, a q's fraction bits). */
static struct node *synth_text(struct tc *c, int kind, const char *text, size_t len)
{
	struct node *n = synth(c, kind, (span){0, 0, 0});
	n->sp = n->nsp = (span){diag_add_file("<format>", text, len), 0, (uint32_t)len};
	return n;
}

static struct node *synth_cast(struct tc *c, struct node *arg, const char *to)
{
	struct node *cast = synth(c, N_CAST, arg->sp), *ty = synth(c, N_IDENT, arg->sp);
	ty->name = iname(c, to);
	ty->decl = symtab_get(&c->p->builtins, ty->name);
	cast->a = arg;
	cast->b = ty;
	return cast;
}

static struct node *synth_u8(struct tc *c, uint32_t v)
{
	char digits[12];
	int dl = snprintf(digits, sizeof digits, "%u", v);
	return synth_text(c, N_INT, digits, (size_t)dl);
}

static struct node *synth_bool(struct tc *c, int v, span sp)
{
	struct node *b = synth(c, N_BOOL, sp);
	b->op = (uint16_t)(v ? TOK_KW_TRUE : TOK_KW_FALSE);
	return b;
}

static struct type *builtin_ty(struct tc *c, const char *name)
{
	struct node id;
	memset(&id, 0, sizeof id);
	id.kind = N_IDENT;
	id.name = iname(c, name);
	id.decl = symtab_get(&c->p->builtins, id.name);
	return id.decl ? ty_expr(c, &id) : NULL;
}

static int is_decimal_lit(const struct node *x)
{
	while (x && (x->kind == N_PAREN || (x->kind == N_UNARY && x->op == TOK_MINUS)))
		x = x->a;
	return x && x->kind == N_DECIMAL;
}

static int is_println_fn(const struct decl *fd)
{
	if (!fd || !fd->name)
		return 0;
	size_t n = strlen(fd->name);
	return n >= 7 && strcmp(fd->name + n - 7, "println") == 0;
}

/* Default concrete integer type for an untyped integer literal in a #[format] call. */
static struct type *format_intlit_type(struct tc *c, struct node **arg, const struct fmt_spec *spec)
{
	const struct node *u_node = *arg;
	while (u_node && u_node->kind == N_PAREN)
		u_node = u_node->a;
	int64_t v = 0;
	uint64_t u = 0;
	if (spec->kind != 'd') {
		if (literal_value(*arg, &v)) {
			if (v >= 0 && v <= 0xFFFFFFFFLL)
				return builtin_ty(c, "u32");
			if (v < 0)
				*arg = synth_cast(c, *arg, "i64");
			return builtin_ty(c, "u64");
		}
		if (u_node && u_node->kind == N_INT && int_literal(u_node, &u) == 0 && u > 0xFFFFFFFFULL)
			return builtin_ty(c, "u64");
		return builtin_ty(c, "u32");
	}
	if (literal_value(*arg, &v)) {
		if (v >= -2147483648LL && v <= 2147483647LL)
			return builtin_ty(c, "i32");
		return builtin_ty(c, "i64");
	}
	if (u_node && u_node->kind == N_INT && int_literal(u_node, &u) == 0 && u > (uint64_t)INT64_MAX)
		return builtin_ty(c, "u64");
	return builtin_ty(c, "i32");
}

/* The conversion of a format argument of type t with specifier spec: the
 * Writer's method, and the arguments as that method takes them (in out[0..*nout]).
 * Returns NULL when t/spec is invalid (writing a diagnostic to err when err[0] is set). */
static const char *format_arg(struct tc *c, struct node **arg, struct type *t,
			      const struct fmt_spec *spec, struct node **out, uint32_t *nout,
			      char *err, size_t errlen)
{
	struct type *s = strip_refs(t);
	int plain = spec->kind == 'd' && spec->width == 0 && spec->prec < 0;
	err[0] = 0;
	*nout = 1;
	if (spec->plus && (t->kind == TY_BOOL || (s && s->kind == TY_ARRAY && s->a == t_u8))) {
		snprintf(err, errlen, "'+' requires a numeric argument, found %s", tys(t));
		return NULL;
	}
	if (spec->kind == 'e' || spec->kind == 'E') {   /* scientific: fmt.float's */
		if (t->kind != TY_FLOAT) {
			snprintf(err, errlen, "format specifier ':%c' requires a float, found %s",
				 spec->kind, tys(t));
			return NULL;
		}
		out[0] = *arg;
		out[1] = synth_u8(c, spec->prec >= 0 ? (uint32_t)spec->prec : 255u);
		out[2] = synth_bool(c, spec->kind == 'E', (*arg)->sp);
		*nout = 3;
		return t->bits == 64 ? "add_f64_exp" : "add_f32_exp";
	}
	if (spec->kind != 'd') {
		if (spec->prec >= 0) {
			snprintf(err, errlen, "precision '.%d' cannot be combined with ':%c'",
				 spec->prec, spec->kind);
			return NULL;
		}
		if (t->kind != TY_INT || (t->flags & (INT_ENDIAN | INT_VAR | INT_FIXED))) {
			snprintf(err, errlen, "format specifier ':%c' requires an integer, found %s",
				 spec->kind, tys(t));
			return NULL;
		}
		int sgn = (t->flags & INT_SIGNED) != 0;
		uint32_t base = spec->kind == 'b' ? 2 : 16;
		int upper = spec->kind == 'X';
		if (t->bits == 64) {
			if (strcmp(t->name, "u64") != 0)
				*arg = synth_cast(c, *arg, "u64");
			out[0] = *arg;
			out[1] = synth_u8(c, base);
			out[2] = synth_bool(c, upper, (*arg)->sp);
			out[3] = synth_u8(c, spec->width);
			out[4] = synth_bool(c, spec->zero != 0, (*arg)->sp);
			*nout = 5;
			return "add_u64_fmt";
		}
		if (sgn && (t->bits == 8 || t->bits == 16))
			*arg = synth_cast(c, *arg, t->bits == 8 ? "u8" : "u16");
		if (strcmp(t->name, "u32") != 0)
			*arg = synth_cast(c, *arg, "u32");
		out[0] = *arg;
		out[1] = synth_u8(c, base);
		out[2] = synth_bool(c, upper, (*arg)->sp);
		out[3] = synth_u8(c, spec->width);
		out[4] = synth_bool(c, spec->zero != 0, (*arg)->sp);
		*nout = 5;
		return "add_u32_fmt";
	}
	if (t->kind == TY_FLOAT) {
		if (plain) {
			out[0] = *arg;
			return t->bits == 64 ? "add_f64" : "add_f32";
		}
		out[0] = *arg;
		out[1] = synth_u8(c, spec->prec >= 0 ? (uint32_t)spec->prec : 255u);
		out[2] = synth_u8(c, spec->width);
		out[3] = synth_bool(c, spec->zero != 0, (*arg)->sp);
		*nout = 4;
		return t->bits == 64 ? "add_f64_fmt" : "add_f32_fmt";
	}
	if (t->kind == TY_INT && (t->flags & INT_FIXED)) {   /* q<I,F>: its raw bits and F */
		if (t->bits != 8 && t->bits != 16 && t->bits != 32)
			return NULL;
		if (t->bits != 32)
			*arg = synth_cast(c, *arg, t->bits == 8 ? "i8" : "i16");
		*arg = synth_cast(c, *arg, "i32");
		out[0] = *arg;
		out[1] = synth_u8(c, t->len);
		if (plain) {
			*nout = 2;
			return "add_q";
		}
		out[2] = synth_u8(c, spec->prec >= 0 ? (uint32_t)spec->prec : 255u);
		out[3] = synth_u8(c, spec->width);
		out[4] = synth_bool(c, spec->zero != 0, (*arg)->sp);
		*nout = 5;
		return "add_q_fmt";
	}
	if (spec->prec >= 0) {
		snprintf(err, errlen, "precision '.%d' requires a float or fixed-point argument, found %s",
			 spec->prec, tys(t));
		return NULL;
	}
	if (t->kind == TY_BOOL) {
		if (spec->zero) {
			snprintf(err, errlen, "zero-padding requires a numeric argument, found bool");
			return NULL;
		}
		out[0] = *arg;
		if (plain)
			return "add_bool";
		out[1] = synth_u8(c, spec->width);
		*nout = 2;
		return "add_bool_pad";
	}
	if (t->kind == TY_INT && !(t->flags & (INT_ENDIAN | INT_VAR))) {
		int sgn = (t->flags & INT_SIGNED) != 0;
		if (t->bits == 64) {   /* usize and isize too on a 64-bit host */
			if (strcmp(t->name, sgn ? "i64" : "u64"))
				*arg = synth_cast(c, *arg, sgn ? "i64" : "u64");
			out[0] = *arg;
			if (plain)
				return sgn ? "add_i64" : "add_u64";
			if (sgn) {
				out[1] = synth_u8(c, spec->width);
				out[2] = synth_bool(c, spec->zero != 0, (*arg)->sp);
				*nout = 3;
				return "add_i64_fmt";
			}
			out[1] = synth_u8(c, 10);
			out[2] = synth_bool(c, 0, (*arg)->sp);
			out[3] = synth_u8(c, spec->width);
			out[4] = synth_bool(c, spec->zero != 0, (*arg)->sp);
			*nout = 5;
			return "add_u64_fmt";
		}
		if (strcmp(t->name, sgn ? "i32" : "u32"))   /* narrower, or the address width */
			*arg = synth_cast(c, *arg, sgn ? "i32" : "u32");
		out[0] = *arg;
		if (plain)
			return sgn ? "add_i32" : "add_u32";
		if (sgn) {
			out[1] = synth_u8(c, spec->width);
			out[2] = synth_bool(c, spec->zero != 0, (*arg)->sp);
			*nout = 3;
			return "add_i32_fmt";
		}
		out[1] = synth_u8(c, 10);
		out[2] = synth_bool(c, 0, (*arg)->sp);
		out[3] = synth_u8(c, spec->width);
		out[4] = synth_bool(c, spec->zero != 0, (*arg)->sp);
		*nout = 5;
		return "add_u32_fmt";
	}
	if (s && s->kind == TY_ARRAY && s->a == t_u8 && !is_seq(s)) {
		if (spec->zero) {
			snprintf(err, errlen, "zero-padding requires a numeric argument, found %s", tys(t));
			return NULL;
		}
		if (t->kind != TY_REF) {   /* an array by value: its bytes where it is */
			struct node *amp = synth(c, N_UNARY, (*arg)->sp);
			amp->op = TOK_AMP;
			amp->a = *arg;
			*arg = amp;
		}
		out[0] = *arg;
		if (plain)
			return "add_str";
		out[1] = synth_u8(c, spec->width);
		*nout = 2;
		return "add_str_pad";
	}
	return NULL;
}

static struct node *mod_fn_call(struct tc *c, const struct module *md, struct node *w,
				const char *m, struct node **args, uint32_t nargs)
{
	const char *name = iname(c, m);
	struct decl *fd = md ? symtab_get(&md->items, name) : NULL;
	if (!fd || fd->kind != DK_FN)
		return NULL;
	struct node *call = synth(c, N_CALL, args[0]->sp), *fn = synth(c, N_IDENT, args[0]->sp);
	struct node *r = w;
	if (w->kind == N_IDENT) {
		r = synth(c, N_IDENT, args[0]->sp);
		*r = *w;
	}
	fn->name = name;
	fn->decl = fd;
	call->a = fn;
	call->list = arena_alloc(&c->p->a, (nargs + 1) * sizeof *call->list);
	call->list[0] = r;
	for (uint32_t k = 0; k < nargs; k++)
		call->list[k + 1] = args[k];
	call->n = nargs + 1;
	return call;
}

static const struct module *find_std_mod(const struct program *p, const char *suffix)
{
	size_t slen = strlen(suffix);
	for (uint32_t i = 0; i < p->nmods; i++) {
		const struct module *md = p->mods[i];
		size_t n = md->name ? strlen(md->name) : 0;
		if (md->std && n >= slen && !strcmp(md->name + n - slen, suffix))
			return md;
	}
	return NULL;
}

/* A format argument's float conversion m ("add_f32", "add_f64", "add_f32_fmt",
 * "add_f64_fmt") on the Writer w of type st: w.m(args...) when the Writer's module
 * has an m (fmt.sink's), else the call m(w, args...) of the module fmt.float when
 * the program loaded it, which keeps the float code and fmt.ryu out of every
 * program that formats no float (docs/fmt.md §11.3). NULL: neither. */
static struct node *float_call(struct tc *c, struct type *st, struct node *w, const char *m,
			       struct node **args, uint32_t nargs)
{
	const char *name = iname(c, m);
	if (st && st->decl && st->decl->mod && symtab_get(&st->decl->mod->items, name))
		return synth_call(c, w, m, args, nargs, args[0]->sp);
	return mod_fn_call(c, find_std_mod(c->p, "fmt.float"), w, m, args, nargs);
}

/* ---- printing values whole: {} and {:?} of an aggregate (docs/stdlib.md) ---
 *
 * A format argument that is a tuple, struct, enum, Option, Result or an
 * array of other than u8 is written at the call site as the statements
 * that print it: the literal pieces ("P { x: ", ", ", ")"), one leaf
 * conversion per scalar or string inside, a loop over an array's
 * elements, a branch on an Option's or Result's variant and a match on an
 * enum's. Nothing is added to a program that prints no aggregate, and
 * std.fmt only gives the leaf conversions it has for {}. References are
 * read through. Nesting is bounded by FMT_SHOW_DEPTH. */
#define FMT_SHOW_DEPTH 8

struct fmt_out {
	int tail;                  /* format_tail's */
	const struct module *bmd;  /* tail 3: fmt.buf */
	struct type *st;           /* the Writer */
	struct node *prm;          /* the Writer (or the buffer, tail 3) */
	uint32_t ai;               /* the argument's number, for errors */
	struct type *top;          /* the argument's type, for errors */
	span sp;                   /* the argument's span */
	uint32_t ntemp;            /* temporaries made */
	int deep;                  /* FMT_SHOW_DEPTH reported */
	int inner;                 /* the text an add_aligned pads: leaves go plainly */
};

struct node_list {
	struct node **v;
	uint32_t n, cap;
};

static void node_push(struct tc *c, struct node_list *l, struct node *x)
{
	if (!x)
		return;
	if (l->n == l->cap) {
		uint32_t cap = l->cap ? l->cap * 2 : 8;
		struct node **v = arena_alloc(&c->p->a, cap * sizeof *v);
		if (l->n)
			memcpy(v, l->v, l->n * sizeof *v);
		l->v = v;
		l->cap = cap;
	}
	l->v[l->n++] = x;
}

static struct node *fmt_block(struct tc *c, struct node_list *l, span sp)
{
	struct node *b = synth(c, N_BLOCK, sp);
	b->list = l->v;
	b->n = l->n;
	return b;
}

/* The statement that writes one piece: w.m(args) on the Writer, m(dst,
 * args) of fmt.buf, a float through float_call. NULL after an error. */
static struct node *fmt_emit(struct tc *c, struct fmt_out *o, const char *m, struct node **args,
			     uint32_t na)
{
	if (o->tail == 3) {
		struct node *bc = mod_fn_call(c, o->bmd, o->prm, m, args, na);
		if (!bc)
			error_at(o->sp, "format argument %u: module fmt.buf has no '%s'", o->ai, m);
		return bc;
	}
	if (!strncmp(m, "add_f", 5)) {
		/* a float: the Writer's own conversion (fmt.sink's), else
		 * fmt.float's, which the program imports (docs/fmt.md §11.3) */
		struct node *fc = float_call(c, o->st, o->prm, m, args, na);
		if (!fc)
			error_at(o->sp, "format argument %u is %s: formatting a float needs "
				 "`use fmt.float` (docs/stdlib.md)", o->ai, m[5] == '3' ? "f32" : "f64");
		return fc;
	}
	return synth_call(c, o->prm, m, args, na, args[0]->sp);
}

/* A literal piece of what is printed. */
static struct node *fmt_lit(struct tc *c, struct fmt_out *o, const char *text)
{
	size_t n = strlen(text);
	char *buf = arena_alloc(&c->p->a, n + 3);
	buf[0] = '"';
	memcpy(buf + 1, text, n);
	buf[n + 1] = '"';
	struct node *s = synth_text(c, N_STRING, buf, n + 2);
	return fmt_emit(c, o, "add_str", &s, 1);
}

/* Can x be written again for each part of what it holds (no call or
 * other effect in it, and cheap)? */
static int fmt_reusable(const struct node *x)
{
	switch (x->kind) {
	case N_IDENT: case N_SELF: case N_INT:
		return 1;
	case N_PAREN:
		return fmt_reusable(x->a);
	case N_MEMBER:
		return x->decl || fmt_reusable(x->a);
	case N_INDEX:
		return fmt_reusable(x->a) && (x->b->kind == N_IDENT || x->b->kind == N_INT);
	default:
		return 0;
	}
}

/* A copy of a reusable x, so each use is its own node. */
static struct node *fmt_clone(struct tc *c, const struct node *x)
{
	struct node *n = synth(c, N_IDENT, x->sp);
	*n = *x;
	if ((x->kind == N_PAREN || x->kind == N_INDEX || (x->kind == N_MEMBER && !x->decl)) && x->a)
		n->a = fmt_clone(c, x->a);
	if (x->kind == N_INDEX && x->b)
		n->b = fmt_clone(c, x->b);
	return n;
}

/* A local the expansion binds: its decl, and the name that declares it. */
static struct node *fmt_local(struct tc *c, struct fmt_out *o, const char *stem)
{
	char nm[32];
	snprintf(nm, sizeof nm, "__fmt_%s%u", stem, o->ntemp++);
	struct node *id = synth(c, N_IDENT, o->sp);
	struct decl *d = arena_alloc(&c->p->a, sizeof *d);
	memset(d, 0, sizeof *d);
	id->name = iname(c, nm);
	d->kind = DK_LOCAL;
	d->name = id->name;
	d->sp = o->sp;
	d->node = id;
	d->mod = c->mod;
	id->decl = d;
	return id;
}

static struct node *fmt_member(struct tc *c, const struct node *v, const char *name, span sp)
{
	struct node *m = synth(c, N_MEMBER, sp);
	m->a = fmt_clone(c, v);
	m->name = iname(c, name);
	return m;
}

static int fmt_value(struct tc *c, struct fmt_out *o, struct node_list *out, struct node *v,
		     struct type *t, const struct fmt_spec *spec, int depth);

/* The std module named exactly name (fmt, not fmt.float). */
static const struct module *std_mod_named(const struct program *p, const char *name)
{
	for (uint32_t i = 0; i < p->nmods; i++) {
		const struct module *md = p->mods[i];
		if (md->std && md->name && !strcmp(md->name, name))
			return md;
	}
	return NULL;
}

/* The function name of module md, or NULL. */
static struct decl *mod_fn(struct tc *c, const struct module *md, const char *name)
{
	struct decl *fd = md ? symtab_get(&md->items, iname(c, name)) : NULL;
	return fd && fd->kind == DK_FN ? fd : NULL;
}

/* A leaf whose spec has an alignment, a '+' or ':e' (docs/stdlib.md): its
 * text made on an fmt.Writer over a buffer of the writer's add_aligned
 * (FMT_ALIGN_MAX bytes, more than any scalar's text), then padded to the
 * width with the fill, the sign where '=' puts zeros after it:
 *
 *     w.add_aligned(fill, align, width, plus) { t => t.add_i32(v) }
 *
 * A string is padded as it is, any length: w.add_padded(s, fill, align,
 * width, false). Returns 1 after an error (reported). */
static int fmt_aligned(struct tc *c, struct fmt_out *o, struct node_list *out, struct node *v,
		       struct type *t, int str, int numeric, const struct fmt_spec *spec, int depth)
{
	struct fmt_spec in = *spec;
	in.width = 0;
	in.zero = 0;
	in.align = 0;
	in.plus = 0;
	in.fill = ' ';
	char align = spec->align ? spec->align : numeric ? '>' : '<', fill = spec->fill;
	if (spec->zero) {   /* {:+05}: the zeros after the sign */
		align = '=';
		fill = '0';
	}
	struct node *args[6];
	args[0] = synth_u8(c, (uint8_t)fill);
	args[1] = synth_u8(c, (uint8_t)align);
	args[2] = synth_u8(c, spec->width);
	args[3] = synth_bool(c, spec->plus != 0, o->sp);
	if (str) {
		struct node *sargs[6], *arg = v;
		uint32_t na = 1;
		char aerr[256];
		if (!format_arg(c, &arg, t, &in, sargs, &na, aerr, sizeof aerr)) {
			error_at(o->sp, "format argument %u: %s", o->ai, aerr[0] ? aerr : "not a string");
			return 1;
		}
		struct node *pargs[5] = {sargs[0], args[0], args[1], args[2], args[3]};
		struct node *e = fmt_emit(c, o, "add_padded", pargs, 5);
		node_push(c, out, e);
		return !e;
	}
	const struct module *fm = std_mod_named(c->p, "fmt");
	struct decl *wf = mod_fn(c, fm, "writer");
	struct type *wft = wf ? decl_type(c, wf) : NULL;
	if (!wft || wft->kind != TY_FN || !wft->a) {
		error_at(o->sp, "format argument %u: an alignment, '+' or ':e' needs the module fmt "
			 "(use fmt)", o->ai);
		return 1;
	}
	char nm[32];
	snprintf(nm, sizeof nm, "__fmt_t%u", o->ntemp++);
	struct node *prm = synth(c, N_IDENT, o->sp);
	struct decl *pd = arena_alloc(&c->p->a, sizeof *pd);
	memset(pd, 0, sizeof *pd);
	prm->name = iname(c, nm);
	pd->kind = DK_PARAM;
	pd->name = prm->name;
	pd->sp = o->sp;
	pd->node = prm;
	pd->mod = c->mod;
	prm->decl = pd;
	struct fmt_out io = {1, NULL, wft->a, prm, o->ai, o->top, o->sp, o->ntemp, o->deep, 1};
	struct node_list body = {0};
	int bad = fmt_value(c, &io, &body, v, t, &in, depth);
	o->ntemp = io.ntemp;
	o->deep = io.deep;
	if (bad)
		return 1;
	struct node *call = fmt_emit(c, o, "add_aligned", args, 4);
	if (!call)
		return 1;
	struct node *tb = synth(c, N_TRAILING, o->sp);
	tb->a = fmt_block(c, &body, o->sp);
	tb->list = arena_alloc(&c->p->a, sizeof *tb->list);
	tb->list[0] = prm;
	tb->n = 1;
	call->b = tb;
	node_push(c, out, call);
	return 0;
}

/* {} of a struct or enum whose module has `display` (and {:?}, `debug`),
 * or display_<type> (display_date_time for DateTime), taking the value or
 * a reference to it and giving a Text<n> of the module fmt or a byte
 * string: let d = display(&v); then its bytes, as a string, padded and
 * aligned as the spec says. 0: no such function (nothing emitted);
 * 1: emitted; -1: an error (reported). */
static int fmt_shown(struct tc *c, struct fmt_out *o, struct node_list *out, struct node *v,
		     struct type *t, struct type *s, const struct fmt_spec *spec, int depth)
{
	if (!s->decl || !s->decl->mod || !s->decl->name)
		return 0;
	/* display, or display_date_time for DateTime when its module has
	 * several types to show (a module has one function of a name) */
	const char *stem = spec->debug ? "debug" : "display";
	char nm[96];
	size_t k = (size_t)snprintf(nm, sizeof nm, "%s_", stem);
	for (const char *q = s->decl->name; *q && k + 2 < sizeof nm; q++) {
		int up = *q >= 'A' && *q <= 'Z';
		if (up && q != s->decl->name && ((q[-1] >= 'a' && q[-1] <= 'z') || (q[-1] >= '0' && q[-1] <= '9')))
			nm[k++] = '_';
		nm[k++] = up ? (char)(*q - 'A' + 'a') : *q;
	}
	nm[k] = 0;
	struct decl *fd = NULL;
	struct type *ft = NULL, *pt = NULL;
	for (int pass = 0; pass < 2 && !fd; pass++) {
		struct decl *d = mod_fn(c, s->decl->mod, pass ? nm : stem);
		struct type *dt = d ? decl_type(c, d) : NULL;
		if (!dt || dt->kind != TY_FN || dt->n != 1)
			continue;
		struct type *ps = strip_refs(dt->list[0]);
		if (!ps || ps->decl != s->decl)
			continue;
		fd = d;
		ft = dt;
		pt = dt->list[0];
	}
	if (!fd)
		return 0;
	struct type *rt = ft->a, *rs = rt ? strip_refs(rt) : NULL;
	int slice = rt && rt->kind == TY_REF && rs && rs->kind == TY_ARRAY && rs->a == t_u8 &&
		    !is_seq(rs);
	if (!slice && (!rt || rt->kind != TY_STRUCT || !rt->name || strcmp(rt->name, "Text") ||
		       !rt->decl || !rt->decl->mod)) {
		error_at(o->sp, "format argument %u is %s, whose module's '%s' gives %s; {} takes a "
			 "fmt.Text<n> or a byte string (&[u8]) from it", o->ai, tys(o->top), fd->name,
			 rt ? tys(rt) : "nothing");
		note_at(fd->sp, "'%s' is declared here", fd->name);
		return -1;
	}
	struct decl *bd = slice ? NULL : mod_fn(c, rt->decl->mod, "bytes");
	struct type *bt = bd ? decl_type(c, bd) : NULL;
	if (!slice && (!bt || bt->kind != TY_FN || !bt->a))
		return 0;
	struct node *arg = v;
	if (pt->kind == TY_REF && t->kind != TY_REF) {
		struct node *amp = synth(c, N_UNARY, o->sp);
		amp->op = TOK_AMP;
		amp->a = v;
		arg = amp;
	}
	struct node *call = synth(c, N_CALL, o->sp), *fn = synth(c, N_IDENT, o->sp);
	fn->name = fd->name;
	fn->decl = fd;
	call->a = fn;
	call->list = arena_alloc(&c->p->a, sizeof *call->list);
	call->list[0] = arg;
	call->n = 1;
	struct fmt_spec in = *spec;
	in.debug = 0;
	if (slice)   /* the bytes it gives, as they are */
		return fmt_value(c, o, out, call, rt, &in, depth + 1) ? -1 : 1;
	struct node *tmp = fmt_local(c, o, "d"), *let_s = synth(c, N_BINDING, o->sp);
	let_s->op = TOK_KW_LET;
	let_s->a = tmp;
	let_s->c = call;
	node_push(c, out, let_s);
	struct node *bytes = synth_call(c, tmp, "bytes", NULL, 0, o->sp);
	return fmt_value(c, o, out, bytes, bt->a, &in, depth + 1) ? -1 : 1;
}

/* x.is_some() and the like, as a condition. */
static struct node *fmt_test(struct tc *c, const struct node *v, const char *m, span sp)
{
	return synth_call(c, fmt_clone(c, v), m, NULL, 0, sp);
}

/* "Name(" payload ")" for the payload value p of type pt. */
static int fmt_wrapped(struct tc *c, struct fmt_out *o, struct node_list *l, const char *name,
		       struct node *p, struct type *pt, const struct fmt_spec *spec, int depth)
{
	char head[80];
	snprintf(head, sizeof head, "%s(", name);
	node_push(c, l, fmt_lit(c, o, head));
	int r = fmt_value(c, o, l, p, pt, spec, depth + 1);
	node_push(c, l, fmt_lit(c, o, ")"));
	return r;
}

/* The arms of a match that prints a value of enum type s: one per
 * variant, its name, then its payload as a tuple or record. */
static int fmt_enum(struct tc *c, struct fmt_out *o, struct node_list *out, struct node *v,
		    struct type *s, const struct fmt_spec *spec, int depth)
{
	struct node *en = s->decl->node;
	struct node *mx = synth(c, N_MATCH, o->sp);
	mx->a = fmt_clone(c, v);
	mx->list = arena_alloc(&c->p->a, (en->n + 1) * sizeof *mx->list);
	int bad = 0;
	for (uint32_t i = 0; i < en->n; i++) {
		struct node *var = en->list[i];
		if (var->kind != N_VARIANT)
			continue;
		struct node *ty = synth(c, N_IDENT, o->sp), *callee = synth(c, N_MEMBER, o->sp);
		ty->name = s->decl->name;
		ty->decl = s->decl;
		callee->a = ty;
		callee->name = var->name;
		struct node_list body = {0};
		struct node *pat = callee;
		if (var->n && (var->flags & NF_RECORD)) {
			pat = synth(c, N_STRUCT_LIT, o->sp);
			pat->a = callee;
			pat->list = arena_alloc(&c->p->a, var->n * sizeof *pat->list);
			char head[80];
			snprintf(head, sizeof head, "%s { ", var->name);
			node_push(c, &body, fmt_lit(c, o, head));
			for (uint32_t k = 0; k < var->n; k++) {
				struct node *fi = synth(c, N_FIELD_INIT, o->sp), *b = fmt_local(c, o, "p");
				fi->name = var->list[k]->name;
				fi->nsp = o->sp;
				fi->a = b;
				pat->list[pat->n++] = fi;
				char lab[80];
				snprintf(lab, sizeof lab, "%s%s: ", k ? ", " : "", var->list[k]->name);
				node_push(c, &body, fmt_lit(c, o, lab));
				bad |= fmt_value(c, o, &body, b, field_type(s, var->list[k]), spec, depth + 1);
			}
			node_push(c, &body, fmt_lit(c, o, " }"));
		} else if (var->n) {
			pat = synth(c, N_CALL, o->sp);
			pat->a = callee;
			pat->list = arena_alloc(&c->p->a, var->n * sizeof *pat->list);
			char head[80];
			snprintf(head, sizeof head, "%s(", var->name);
			node_push(c, &body, fmt_lit(c, o, head));
			for (uint32_t k = 0; k < var->n; k++) {
				struct node *b = fmt_local(c, o, "p");
				pat->list[pat->n++] = b;
				if (k)
					node_push(c, &body, fmt_lit(c, o, ", "));
				bad |= fmt_value(c, o, &body, b, field_type(s, var->list[k]), spec, depth + 1);
			}
			node_push(c, &body, fmt_lit(c, o, ")"));
		} else {
			node_push(c, &body, fmt_lit(c, o, var->name));
		}
		struct node *arm = synth(c, N_ARM, o->sp);
		arm->a = pat;
		arm->c = fmt_block(c, &body, o->sp);
		mx->list[mx->n++] = arm;
	}
	node_push(c, out, mx);
	return bad;
}

/* Appends to out the statements that print v, of type t, as spec says.
 * Returns 1 after an error (reported). */
static int fmt_value(struct tc *c, struct fmt_out *o, struct node_list *out, struct node *v,
		     struct type *t, const struct fmt_spec *spec, int depth)
{
	struct type *s = t;
	while (s && s->kind == TY_REF && !s->b && s->a)
		s = s->a;  /* references are read through */
	if (!s || s->kind == TY_ERROR)
		return 1;
	int str = s->kind == TY_ARRAY && s->a == t_u8 && !is_seq(s);
	if (str || s->kind == TY_INT || s->kind == TY_BOOL || s->kind == TY_FLOAT) {
		struct node *args[6], *arg = v;
		uint32_t na = 1;
		char aerr[256];
		struct type *lt = s;
		if (str && t->kind == TY_REF)
			lt = t->a->kind == TY_REF ? s : t;   /* a slice: as it is */
		if (spec->zero && spec->align) {
			error_at(o->sp, "format argument %u: '0' cannot be combined with an alignment "
				 "(write {:0N} or {:%cN})", o->ai, spec->align);
			return 1;
		}
		if (str && spec->debug && spec->align) {
			error_at(o->sp, "format argument %u: an alignment cannot be combined with ':?' on "
				 "a string", o->ai);
			return 1;
		}
		if (!o->inner && (spec->align || spec->plus || spec->kind == 'e' || spec->kind == 'E')) {
			if (spec->plus && (str || s->kind == TY_BOOL)) {
				error_at(o->sp, "format argument %u: '+' requires a numeric argument, found %s",
					 o->ai, tys(t));
				return 1;
			}
			if ((spec->kind == 'e' || spec->kind == 'E') && s->kind != TY_FLOAT) {
				error_at(o->sp, "format argument %u: format specifier ':%c' requires a float, "
					 "found %s", o->ai, spec->kind, tys(s));
				return 1;
			}
			return fmt_aligned(c, o, out, v, lt, str, s->kind != TY_BOOL && !str, spec, depth);
		}
		const char *m = format_arg(c, &arg, lt, spec, args, &na, aerr, sizeof aerr);
		if (!m) {
			if (aerr[0])
				error_at(o->sp, "format argument %u: %s", o->ai, aerr);
			else if (depth)
				error_at(o->sp, "format argument %u is %s, which holds %s; that cannot be "
					 "printed", o->ai, tys(o->top), tys(s));
			else
				error_at(o->sp, "format argument %u is %s; the buffer formatter takes "
					 "u8 .. u64, i8 .. i64, usize, bool, q<I,F> of 8, 16 or 32 bits, f32, "
					 "f64, u8 arrays and slices (a string), and tuples, structs, enums, "
					 "Option, Result and arrays of these", o->ai, tys(s));
			return 1;
		}
		if (str && spec->debug) {
			if (strcmp(m, "add_str")) {
				error_at(o->sp, "format argument %u: a width cannot be combined with ':?' on a "
					 "string", o->ai);
				return 1;
			}
			m = "add_str_debug";
		}
		struct node *e = fmt_emit(c, o, m, args, na);
		node_push(c, out, e);
		return !e;
	}
	if (depth >= FMT_SHOW_DEPTH) {
		if (o->deep++)
			return 1;   /* said once per argument, not once per path */
		error_at(o->sp, "format argument %u is %s, which nests deeper than FMT_SHOW_DEPTH = %d "
			 "levels to print (a type that holds itself through a reference cannot be "
			 "printed whole)", o->ai, tys(o->top), FMT_SHOW_DEPTH);
		return 1;
	}
	if (s->kind == TY_STRUCT || s->kind == TY_ENUM) {   /* the type's own text */
		int r = fmt_shown(c, o, out, v, t, s, spec, depth);
		if (r)
			return r < 0;
	}
	int agg = s->kind == TY_TUPLE || s->kind == TY_STRUCT || s->kind == TY_ARRAY ||
		  s->kind == TY_OPTION || s->kind == TY_RESULT || s->kind == TY_ENUM;
	if (!agg || (s->kind == TY_ARRAY && is_seq(s)) ||
	    (s->kind == TY_STRUCT && type_is_affine(s))) {
		if (depth)
			error_at(o->sp, "format argument %u is %s, which holds %s; that cannot be printed",
				 o->ai, tys(o->top), tys(s));
		else
			error_at(o->sp, "format argument %u is %s; the buffer formatter takes u8 .. u64, "
				 "i8 .. i64, usize, bool, q<I,F> of 8, 16 or 32 bits, f32, f64, u8 arrays "
				 "and slices (a string), and tuples, structs, enums, Option, Result and "
				 "arrays of these", o->ai, tys(s));
		return 1;
	}
	if (!fmt_reusable(v)) {   /* computed once, into a local */
		struct node *tmp = fmt_local(c, o, "v"), *let_s = synth(c, N_BINDING, o->sp);
		let_s->op = TOK_KW_LET;
		let_s->a = tmp;
		let_s->c = v;
		node_push(c, out, let_s);
		v = tmp;
	}
	int bad = 0;
	switch (s->kind) {
	case TY_TUPLE:
		node_push(c, out, fmt_lit(c, o, "("));
		for (uint32_t i = 0; i < s->n; i++) {
			char k[12];
			snprintf(k, sizeof k, "%u", i);
			if (i)
				node_push(c, out, fmt_lit(c, o, ", "));
			bad |= fmt_value(c, o, out, fmt_member(c, v, k, o->sp), s->list[i], spec, depth + 1);
		}
		node_push(c, out, fmt_lit(c, o, s->n == 1 ? ",)" : ")"));
		return bad;
	case TY_STRUCT: {
		struct node *sn = s->decl->node;
		int own = s->decl->mod == c->mod, shown = 0, hidden = 0;
		for (uint32_t i = 0; sn && i < sn->n; i++) {
			struct node *f = sn->list[i];
			if (f->kind != N_FIELD)
				continue;
			if (!own && !(f->flags & NF_PUB)) {
				hidden = 1;
				continue;
			}
			char lab[128];
			if (shown)
				snprintf(lab, sizeof lab, ", %s: ", f->name);
			else   /* the name before the first field */
				snprintf(lab, sizeof lab, "%s { %s: ", s->decl->name, f->name);
			node_push(c, out, fmt_lit(c, o, lab));
			shown++;
			struct type *ft = field_type(s, f);
			if (ft->kind == TY_REF && ft->b) {
				error_at(o->sp, "format argument %u is %s, which holds a relative link (field "
					 "'%s'); that cannot be printed", o->ai, tys(o->top), f->name);
				bad = 1;
				continue;
			}
			bad |= fmt_value(c, o, out, fmt_member(c, v, f->name, o->sp), ft, spec, depth + 1);
		}
		if (!shown) {
			char nm[96];
			snprintf(nm, sizeof nm, "%s%s", s->decl->name, hidden ? " { .. }" : "");
			node_push(c, out, fmt_lit(c, o, nm));
		} else {
			node_push(c, out, fmt_lit(c, o, hidden ? ", .. }" : " }"));
		}
		return bad;
	}
	case TY_ARRAY: {
		/* [a, b, c]: for i in 0..v.len() { if i > 0 { ", " } v[i] } */
		struct node *i = fmt_local(c, o, "i"), *loop = synth(c, N_FOR, o->sp);
		struct node *rg = synth(c, N_RANGE, o->sp), *idx = synth(c, N_INDEX, o->sp);
		struct node *gt = synth(c, N_BINARY, o->sp), *iff = synth(c, N_IF, o->sp);
		rg->a = synth_u8(c, 0);
		rg->b = synth_call(c, fmt_clone(c, v), "len", NULL, 0, o->sp);
		struct node *iu = fmt_clone(c, i), *ic = fmt_clone(c, i);
		gt->op = TOK_GT;
		gt->a = iu;
		gt->b = synth_u8(c, 0);
		struct node_list sep = {0}, body = {0};
		node_push(c, &sep, fmt_lit(c, o, ", "));
		iff->a = gt;
		iff->b = fmt_block(c, &sep, o->sp);
		node_push(c, &body, iff);
		idx->a = fmt_clone(c, v);
		idx->b = ic;
		bad = fmt_value(c, o, &body, idx, s->a, spec, depth + 1);
		loop->a = i;
		loop->b = rg;
		loop->c = fmt_block(c, &body, o->sp);
		node_push(c, out, fmt_lit(c, o, "["));
		node_push(c, out, loop);
		node_push(c, out, fmt_lit(c, o, "]"));
		return bad;
	}
	case TY_OPTION: case TY_RESULT: {
		int opt = s->kind == TY_OPTION;
		struct node_list yes = {0}, no = {0};
		struct node *iff = synth(c, N_IF, o->sp);
		iff->a = fmt_test(c, v, opt ? "is_some" : "is_ok", o->sp);
		bad |= fmt_wrapped(c, o, &yes, opt ? "Some" : "Ok", fmt_test(c, v, "unwrap", o->sp), s->a,
				   spec, depth);
		if (opt) {
			node_push(c, &no, fmt_lit(c, o, "None"));
		} else {
			struct node *e = synth_call(c, fmt_test(c, v, "err", o->sp), "unwrap", NULL, 0, o->sp);
			bad |= fmt_wrapped(c, o, &no, "Err", e, s->b, spec, depth);
		}
		iff->b = fmt_block(c, &yes, o->sp);
		iff->c = fmt_block(c, &no, o->sp);
		node_push(c, out, iff);
		return bad;
	}
	case TY_ENUM:
		return fmt_enum(c, o, out, v, s, spec, depth);
	default:
		return 1;
	}
}

/* fmt.write(&mut buf, "seq {}", seq): a call of a #[format] function gives
 * a format string and its arguments where the function declares its last
 * parameter. Checks the string against the arguments and puts in their
 * place what the parameter is: the block { w => w.add_str("seq ");
 * w.add_u32(seq as u32) } for a fn(&mut Writer), or for a Text<n> the
 * call text(n = N) of that block. The call is then checked like any
 * other. Returns 0 after an error (the arguments are checked). */
static int format_call(struct tc *c, struct node *x, struct decl *fd, int recv)
{
	struct type *st = NULL, *ft = decl_type(c, fd);
	int tail = format_tail(c, fd, &st);
	char err[256];
	if (!tail)
		return 1;
	/* where the format string goes: the last parameter's place among the
	 * arguments given by position (for tail == 3, right after dst) */
	uint32_t want = (tail == 3 ? ft->n : ft->n - 1) - (recv ? 1 : 0), fi = 0, pos = 0;
	for (fi = 0; fi < x->n; fi++) {
		if (x->list[fi]->kind == N_NAMED_ARG)
			continue;
		if (pos++ == want)
			break;
	}
	if (x->b && fi == x->n)
		return 1;   /* the block itself: the call as this function leaves it */
	struct node *f = fi < x->n ? x->list[fi] : NULL;
	/* Allow empty println() / eprintln() / file.println(&mut f) without a format string. */
	if (!f && !x->b && tail == 1 && is_println_fn(fd)) {
		struct node *prm = synth(c, N_IDENT, x->sp);
		struct decl *wd = arena_alloc(&c->p->a, sizeof *wd);
		memset(wd, 0, sizeof *wd);
		prm->name = iname(c, "w");
		wd->kind = DK_PARAM;
		wd->name = prm->name;
		wd->sp = x->sp;
		wd->node = prm;
		wd->mod = c->mod;
		prm->decl = wd;
		struct node *body = synth(c, N_BLOCK, x->sp), *tb = synth(c, N_TRAILING, x->sp);
		tb->a = body;
		tb->list = arena_alloc(&c->p->a, sizeof *tb->list);
		tb->list[0] = prm;
		tb->n = 1;
		if (!c->p->format_used) {
			c->p->format_used = 1;
			c->p->format_sp = x->sp;
			char nm[200];
			snprintf(nm, sizeof nm, "%s.%s", fd->mod ? fd->mod->name : "?", fd->name);
			c->p->format_fn = arena_strndup(&c->p->a, nm, strlen(nm));
		}
		x->b = tb;
		x->n = fi;
		return 1;
	}
	if (!f || f->kind != N_STRING || x->b) {
		error_at(f ? f->sp : x->sp, "%s.%s takes a format string here, a string literal, then "
			 "its arguments, as in %s(…, \"t = {}\", t)", fd->mod ? fd->mod->name : "?",
			 fd->name, fd->name);
		args_loose(c, x);
		return 0;
	}
	const struct source_file *sf = diag_file(f->sp.file);
	const char *ts = sf->text + f->sp.start, *te = sf->text + f->sp.end;
	while (ts < te && *ts != '"')
		ts++;
	ts++;
	te--;
	int holes = te - ts > FMT_MAX_TEXT ? -2 : fmt_scan_buf(ts, (size_t)(te - ts), err, sizeof err);
	uint32_t nargs = x->n - fi - 1;
	if (holes == -2)
		error_at(f->sp, "a format string longer than FMT_MAX_TEXT = %d bytes", FMT_MAX_TEXT);
	else if (holes < 0)
		error_at(f->sp, "%s", err);
	else if ((uint32_t)holes != nargs)
		error_at(x->sp, "the format string has %d placeholder%s, and the call gives %u "
			 "argument%s", holes, holes == 1 ? "" : "s", nargs, nargs == 1 ? "" : "s");
	else if (nargs > FMT_MAX_ARGS)
		error_at(x->sp, "a format call takes at most FMT_MAX_ARGS = %d arguments", FMT_MAX_ARGS);
	else
		holes = -3;   /* fine */
	if (holes != -3) {
		args_loose(c, x);
		return 0;
	}

	/* The block's parameter (or dst_arg directly for tail == 3) and statements. */
	struct node *prm = synth(c, N_IDENT, x->sp);
	struct decl *wd = arena_alloc(&c->p->a, sizeof *wd);
	memset(wd, 0, sizeof *wd);
	prm->name = iname(c, "w");
	wd->kind = DK_PARAM;
	wd->name = prm->name;
	wd->sp = x->sp;
	wd->node = prm;
	wd->mod = c->mod;
	prm->decl = wd;
	struct node_list sl = {0};
	uint32_t ai = 0, ntemp = 0;
	const struct module *bmd = tail == 3 ? find_std_mod(c->p, "fmt.buf") : NULL;
	struct node *svar = NULL;
	if (tail == 3) {
		if (!bmd)
			bmd = fd->mod;
		if (fi < 1) {
			error_at(x->sp, "%s.%s takes a destination buffer before its format string",
				 fd->mod ? fd->mod->name : "?", fd->name);
			args_loose(c, x);
			return 0;
		}
		prm = x->list[0];
		expect(c, prm, st);

		svar = synth(c, N_IDENT, x->sp);
		struct decl *sd_start = arena_alloc(&c->p->a, sizeof *sd_start);
		memset(sd_start, 0, sizeof *sd_start);
		svar->name = iname(c, "__fmt_start");
		sd_start->kind = DK_LOCAL;
		sd_start->name = svar->name;
		sd_start->sp = x->sp;
		sd_start->node = svar;
		sd_start->mod = c->mod;
		svar->decl = sd_start;
		const char *begin_fn = fd->name && !strcmp(fd->name, "format_into")
			? "begin_format_into" : "begin_push";
		struct node *bargs[1] = {prm};
		struct node *bcall = mod_fn_call(c, bmd, prm, begin_fn, bargs, 0);
		if (!bcall) {
			error_at(x->sp, "fmt.buf has no '%s'", begin_fn);
			return 0;
		}
		struct node *let_s = synth(c, N_BINDING, x->sp);
		let_s->op = TOK_KW_LET;
		let_s->a = svar;
		let_s->c = bcall;
		node_push(c, &sl, let_s);
	}
	char *piece = arena_alloc(&c->p->a, FMT_MAX_TEXT + 2);
	const char *q = ts;
	size_t pn = 0;
	struct fmt_spec spec;
	int bad = 0, k;
	while ((k = fmt_piece_buf(&q, te, piece + 1, FMT_MAX_TEXT, &pn, &spec)) != 0) {
		struct node *arg;
		if (k == 1) {
			piece[0] = piece[pn + 1] = '"';
			arg = synth_text(c, N_STRING, piece, pn + 2);
			struct fmt_out o = {tail, bmd, st, prm, ai, NULL, x->sp, 0, 0, 0};
			struct node *e = fmt_emit(c, &o, "add_str", &arg, 1);
			if (!e)
				bad = 1;
			node_push(c, &sl, e);
		} else {
			uint32_t at = fi + 1 + ai++;
			arg = x->list[at];
			struct type *dwant = NULL;
			if (arg->kind != N_NAMED_ARG && is_decimal_lit(arg))
				dwant = builtin_ty(c, target_is_host ? "f64" : "f32");
			struct type *t = arg->kind == N_NAMED_ARG ? NULL : expr(c, arg, dwant);
			if (dwant && t && t->kind == TY_FLOAT)
				arg = synth_cast(c, arg, dwant->name);
			if (!t) {
				error_at(arg->sp, "format argument %u is given by name; the arguments of "
					 "a format string go by position", ai);
				expr(c, arg->a, NULL);
				bad = 1;
				continue;
			}
			if (t->kind == TY_INTLIT)
				t = format_intlit_type(c, &arg, &spec);
			if (!t || t->kind == TY_ERROR) {
				bad = 1;
				continue;
			}
			struct fmt_out o = {tail, bmd, st, prm, ai, t, arg->sp, ntemp, 0, 0};
			struct node_list l = {0};
			if (fmt_value(c, &o, &l, arg, t, &spec, 0)) {
				bad = 1;
				continue;
			}
			ntemp = o.ntemp;
			for (uint32_t i = 0; i < l.n; i++)
				node_push(c, &sl, l.v[i]);
		}
	}
	if (bad) {
		for (uint32_t i = 0; i < fi; i++)
			expr(c, x->list[i]->kind == N_NAMED_ARG ? x->list[i]->a : x->list[i], NULL);
		return 0;
	}
	if (!c->p->format_used) {   /* the Tier 1 formatter's first use (manifest.c) */
		c->p->format_used = 1;
		c->p->format_sp = x->sp;
		char nm[200];
		snprintf(nm, sizeof nm, "%s.%s", fd->mod ? fd->mod->name : "?", fd->name);
		c->p->format_fn = arena_strndup(&c->p->a, nm, strlen(nm));
	}
	if (tail == 3) {
		struct node *sref = synth(c, N_IDENT, x->sp);
		*sref = *svar;
		struct node *eargs[1] = {sref};
		struct node *ecall = mod_fn_call(c, bmd, prm, "end_push", eargs, 1);
		if (!ecall) {
			error_at(x->sp, "fmt.buf has no 'end_push'");
			return 0;
		}
		node_push(c, &sl, ecall);
		x->kind = N_BLOCK;
		x->flags = 0;
		x->a = x->b = NULL;
		x->list = sl.v;
		x->n = sl.n;
		struct type *rt = block(c, x, t_usize);
		x->ty = rt;
		return 2;
	}
	struct node *body = synth(c, N_BLOCK, x->sp), *tb = synth(c, N_TRAILING, x->sp);
	body->list = sl.v;
	body->n = sl.n;
	tb->a = body;
	tb->list = arena_alloc(&c->p->a, sizeof *tb->list);
	tb->list[0] = prm;
	tb->n = 1;
	if (tail == 1) {
		x->b = tb;
		x->n = fi;
		return 1;
	}
	/* a Text<n>: text(n = N) { w => … }, of the Text's module */
	char digits[12];
	int dl = snprintf(digits, sizeof digits, "%u", (unsigned)st->list[0]->len);
	struct node *call = synth(c, N_CALL, x->sp), *fn = synth(c, N_IDENT, x->sp);
	struct node *na = synth(c, N_NAMED_ARG, x->sp);
	fn->name = iname(c, "text");
	fn->decl = st->decl && st->decl->mod ? symtab_get(&st->decl->mod->items, fn->name) : NULL;
	if (!fn->decl || fn->decl->kind != DK_FN) {
		error_at(x->sp, "%s declares a Text<n> for its format string, and the module of Text "
			 "has no fn text to make one", fd->name);
		args_loose(c, x);
		return 0;
	}
	na->name = iname(c, "n");
	na->a = synth_text(c, N_INT, digits, (size_t)dl);
	call->a = fn;
	call->list = arena_alloc(&c->p->a, sizeof *call->list);
	call->list[0] = na;
	call->n = 1;
	call->b = tb;
	x->list[fi] = call;
	x->n = fi + 1;
	return 1;
}

/* ---- programs (docs/program.md §3, §4) ------------------------------------ */

/* The header lines: one clock, a Frequency; pin groups of 1 to 32 pins;
 * streams of u8, u16 or u32 that shift 1 to their width of bits. */
void program_header(struct tc *c, struct node *x)
{
	struct node *clock = NULL;
	uint32_t npins = 0, nstreams = 0;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *h = x->list[i];
		uint64_t v = 0;
		switch (h->kind) {
		case N_PROG_CLOCK:
			if (clock) {
				error_at(h->sp, "a program has one clock line");
				note_at(clock->sp, "the first is here");
			}
			clock = h;
			check_init(c, h->a, t_unitq("Frequency"));
			break;
		case N_PROG_PINS:
			if (++npins > PROG_MAX_PINS)
				error_at(h->sp, "a program has at most PROG_MAX_PINS = %d pin groups",
					 PROG_MAX_PINS);
			if (int_literal(h->a, &v) != 0 || v < 1 || v > PROG_MAX_GROUP)
				error_at(h->a->sp, "a pin group has 1 to %d pins", PROG_MAX_GROUP);
			break;
		case N_PROG_STREAM: {
			struct type *t = ty_expr(c, h->a);
			h->ty = t;
			if (++nstreams > PROG_MAX_STREAMS)
				error_at(h->sp, "a program has at most PROG_MAX_STREAMS = %d streams",
					 PROG_MAX_STREAMS);
			if (prog_dir(h) == PD_INOUT) {
				error_at(h->aux, "a stream is 'in' (from the CPU) or 'out' (to the CPU); "
					 "'inout' is for pins");
				break;
			}
			if (t->kind == TY_ERROR)
				break;
			if (t->kind != TY_INT || (t->flags & (INT_SIGNED | INT_ENDIAN | INT_VAR | INT_FIXED)) ||
			    (t->bits != 8 && t->bits != 16 && t->bits != 32)) {
				error_at(h->a->sp, "a stream carries u8, u16 or u32, not %s", tys(t));
				break;
			}
			if (h->c && (int_literal(h->c, &v) != 0 || v < 1 || v > t->bits))
				error_at(h->c->sp, "a %s stream shifts 1 to %u bits", tys(t), t->bits);
			break;
		}
		default:
			break;
		}
	}
}

/* The header line of program d named name, or NULL. */
static struct node *prog_line(struct decl *d, const char *name, uint32_t *index)
{
	struct node *x = d->node;
	for (uint32_t i = 0; x && i < x->n; i++)
		if (x->list[i]->name == name &&
		    (x->list[i]->kind == N_PROG_PINS || x->list[i]->kind == N_PROG_STREAM)) {
			if (index)
				*index = i;
			return x->list[i];
		}
	return NULL;
}

/* The names of program d's lines of one kind, "'a', 'b'", for messages. */
static const char *prog_names(struct decl *d, int kind, char *buf, size_t n)
{
	size_t len = 0;
	buf[0] = 0;
	for (uint32_t i = 0; d->node && i < d->node->n && len + 1 < n; i++)
		if (d->node->list[i]->kind == kind)
			len += (size_t)snprintf(buf + len, n - len, "%s'%s'", len ? ", " : "",
						d->node->list[i]->name);
	return len ? buf : "none";
}

/* P.load(PIN = pin, ...): every pin group of the header, by name, once. */
static struct type *prog_load_call(struct tc *c, struct node *x, struct decl *d)
{
	char names[256];
	struct node *given[64] = {0};
	int bad = 0;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i];
		uint32_t k = 0;
		struct node *line = a->kind == N_NAMED_ARG ? prog_line(d, a->name, &k) : NULL;
		struct type *t = expr(c, a->kind == N_NAMED_ARG ? a->a : a, NULL);
		if (a->kind != N_NAMED_ARG) {
			const char *first = "NAME";
			for (uint32_t j = 0; d->node && j < d->node->n; j++)
				if (d->node->list[j]->kind == N_PROG_PINS) {
					first = d->node->list[j]->name;
					break;
				}
			error_at(a->sp, "load takes the pins by name, as in load(%s = PIN)", first);
			bad = 1;
			continue;
		}
		if (!line || line->kind != N_PROG_PINS) {
			error_at(a->sp, "program '%s' has no pin group '%s'; its pins are %s", d->name,
				 a->name, prog_names(d, N_PROG_PINS, names, sizeof names));
			bad = 1;
			continue;
		}
		if (k < 64 && given[k]) {
			error_at(a->sp, "pin group '%s' is given twice", a->name);
			bad = 1;
			continue;
		}
		if (k < 64)
			given[k] = a;
		struct type *st = strip_refs(t);
		if (st->kind != TY_ERROR && (st->kind != TY_STRUCT || strcmp(st->name, "Pin"))) {
			error_at(a->a->sp, "pin group '%s' takes a Pin, not %s", a->name, tys(t));
			bad = 1;
		}
	}
	for (uint32_t i = 0; !bad && d->node && i < d->node->n && i < 64; i++)
		if (d->node->list[i]->kind == N_PROG_PINS && !given[i])
			error_at(x->sp, "load needs pin group '%s' of program '%s'",
				 d->node->list[i]->name, d->name);
	if (x->b)
		args_loose(c, x);
	return t_program(d, PT_LOADED, NULL, 0);
}

/* h.NAME: a stream of the program, on a Loaded or Running handle. */
static struct type *program_member(struct node *x, struct type *t)
{
	struct decl *d = t->decl;
	uint32_t k;
	struct node *line = t->sub == PT_LOADED || t->sub == PT_RUNNING
		? prog_line(d, x->name, &k) : NULL;
	char names[256];
	if (line && line->kind == N_PROG_STREAM && line->ty)
		return t_program(d, prog_dir(line) == PD_IN ? PT_FIFO_IN : PT_FIFO_OUT, line->ty, k);
	if (line && line->kind == N_PROG_PINS)
		error_at(x->nsp, "'%s' is a pin group of program '%s', not a stream; the CPU reaches "
			 "the program through its streams: %s", x->name, d->name,
			 prog_names(d, N_PROG_STREAM, names, sizeof names));
	else if (t->sub == PT_LOADED || t->sub == PT_RUNNING)
		error_at(x->nsp, "program '%s' has no stream '%s'; its streams are %s", d->name,
			 x->name, prog_names(d, N_PROG_STREAM, names, sizeof names));
	else
		error_at(x->nsp, "%s has no field '%s'", tys(t), x->name);
	return t_error;
}

/* The handle's methods (docs/program.md §4): name, state, arguments. */
static struct type *program_method(struct tc *c, struct node *x, struct type *t)
{
	static const char *const methods[] = {
		"load", "start, set_clock, irq_set, irq_clear",
		"stop, restart, set_clock, irq, irq_set, irq_clear",
		"push, try_push, dma_to", "pop, try_pop, dma_from",
	};
	struct node *callee = x->a;
	const char *m = callee->name;
	struct decl *d = t->decl;
	int s = t->sub, handle = s == PT_LOADED || s == PT_RUNNING;
	if (s == PT_DECL && !strcmp(m, "load"))
		return prog_load_call(c, x, d);
	if (handle && !strcmp(m, s == PT_LOADED ? "start" : "stop"))
		return argc_is(x, 0, m) ? t_program(d, s == PT_LOADED ? PT_RUNNING : PT_LOADED,
						    NULL, 0) : t_error;
	if (handle && !strcmp(m, "set_clock")) {
		if (argc_is(x, 1, m))
			expect(c, x->list[0], t_unitq("Frequency"));
		return t_unit;
	}
	if (s == PT_RUNNING && !strcmp(m, "restart")) {
		argc_is(x, 0, m);
		return t_unit;
	}
	int irq = s == PT_RUNNING && !strcmp(m, "irq");
	if (irq || (handle && (!strcmp(m, "irq_set") || !strcmp(m, "irq_clear")))) {
		uint64_t n;
		if (argc_is(x, 1, m)) {
			expect(c, x->list[0], t_u8);
			struct node *a = x->list[0];
			if (a->kind == N_INT && int_literal(a, &n) == 0 && n > 7)
				error_at(a->sp, "a program has flags 0 to 7 (irq N in its body), not %llu",
					 (unsigned long long)n);
		}
		return irq ? t_wrap(TY_FUTURE, t_unit) : t_unit;
	}
	if (s == PT_FIFO_IN && (!strcmp(m, "push") || !strcmp(m, "try_push"))) {
		if (argc_is(x, 1, m))
			expect(c, x->list[0], t->a);
		return m[0] == 'p' ? t_wrap(TY_FUTURE, t_unit) : t_bool;
	}
	if (s == PT_FIFO_OUT && (!strcmp(m, "pop") || !strcmp(m, "try_pop"))) {
		argc_is(x, 0, m);
		return m[0] == 'p' ? t_wrap(TY_FUTURE, t->a) : t_option(t->a);
	}
	/* the FIFO as a DMA's other end (docs/program.md §14.4): hal.traits'
	 * DmaTarget, loaded with the engines */
	if ((s == PT_FIFO_IN && !strcmp(m, "dma_to")) || (s == PT_FIFO_OUT && !strcmp(m, "dma_from"))) {
		argc_is(x, 0, m);
		for (uint32_t i = 0; i < c->p->nmods; i++) {
			struct decl *td = strcmp(c->p->mods[i]->name, "hal.traits") ? NULL
				: symtab_get(&c->p->mods[i]->items, intern_cstr(&c->p->names, "DmaTarget"));
			if (td && td->kind == DK_STRUCT)
				return t_named(TY_STRUCT, td, NULL, 0);
		}
		error_at(callee->nsp, "'%s' gives a hal.traits.DmaTarget, and no hal.traits with one "
			 "is loaded", m);
		return t_error;
	}
	error_at(callee->nsp, "%s has no method '%s'; its methods are %s", tys(t), m,
		 methods[s]);
	args_loose(c, x);
	return t_error;
}

/* ---- shaders (docs/shader.md §3, §4) -------------------------------------- */

/* A gpu struct (docs/shader.md §3.2)? */
static int gpu_struct(const struct type *t)
{
	const struct node *s = t && t->kind == TY_STRUCT ? struct_node(t) : NULL;
	return s && s->b && s->b->name && !strcmp(s->b->name, "gpu");
}

/* A stage's built-in inputs: name, the stage kinds it belongs to, type. */
static const struct { const char *name; int stage; const char *type; } sh_builtins[] = {
	{"id", SHS_COMPUTE, "u32"}, {"local_id", SHS_COMPUTE, "u32"},
	{"workgroup_id", SHS_COMPUTE, "u32"}, {"id", SHS_VERTEX, "u32"}, {"v", SHS_VERTEX, "u32"},
	{"pixel", SHS_FRAGMENT, "simd<f32, 4>"},
};

static const char *sh_builtin_type(int stage, const char *name)
{
	for (size_t i = 0; i < sizeof sh_builtins / sizeof *sh_builtins; i++)
		if (sh_builtins[i].stage == stage && !strcmp(sh_builtins[i].name, name))
			return sh_builtins[i].type;
	return NULL;
}

static const char *sh_builtin_names(int stage, char *buf, size_t n)
{
	size_t len = 0;
	buf[0] = 0;
	for (size_t i = 0; i < sizeof sh_builtins / sizeof *sh_builtins && len + 1 < n; i++)
		if (sh_builtins[i].stage == stage)
			len += (size_t)snprintf(buf + len, n - len, "%s%s", len ? ", " : "",
						sh_builtins[i].name);
	return buf;
}

/* A varying's type: f32, i32, u32, simd<f32|i32|u32, 2..4>. */
static int sh_varying_type(const char *s)
{
	static const char *const ok[] = {"f32", "i32", "u32"};
	for (int i = 0; i < 3; i++) {
		char v[24];
		if (!strcmp(s, ok[i]))
			return 1;
		for (int n = 2; n <= 4; n++) {
			snprintf(v, sizeof v, "simd<%s, %d>", ok[i], n);
			if (!strcmp(s, v))
				return 1;
		}
	}
	return 0;
}

static int sh_mrt_struct(const struct type *t)
{
	if (!gpu_struct(t))
		return 0;
	const struct node *s = struct_node(t);
	if (!s || s->n < 1 || s->n > 4)
		return 0;
	struct type *ft[8];
	uint32_t offs[8];
	uint32_t nf = type_fields((struct type *)t, ft, offs, 8);
	if (nf < 1 || nf > 4)
		return 0;
	for (uint32_t i = 0; i < nf; i++)
		if (!ft[i] || ft[i]->kind != TY_SIMD || ft[i]->len != 4 ||
		    !ft[i]->a || ft[i]->a->kind != TY_FLOAT || ft[i]->a->bits != 32)
			return 0;
	return 1;
}

static void shader_stage_header(struct tc *c, struct node *x, struct node *st)
{
	int k = sh_stage_kind(st);
	char buf[64], names[128];
	if (k == SHS_COMPUTE) {
		if (st->b && st->b->kind == N_TUPLE) {
			if (st->b->n < 2 || st->b->n > 3) {
				error_at(st->b->sp, "a workgroup tuple has 2 or 3 dimensions, as in workgroup (8, 8)");
			} else {
				uint64_t prod = 1;
				int bad = 0;
				for (uint32_t d = 0; d < st->b->n; d++) {
					uint64_t v = 0;
					if (int_literal(st->b->list[d], &v) != 0 || v < 1 || v > SHADER_MAX_WORKGROUP)
						bad = 1;
					else
						prod *= v;
				}
				if (bad || prod < 1 || prod > SHADER_MAX_WORKGROUP)
					error_at(st->b->sp, "a workgroup has 1 to %d invocations, not %llu",
						 SHADER_MAX_WORKGROUP, (unsigned long long)prod);
			}
		} else if (st->b) {
			uint64_t n = 0;
			if (int_literal(st->b, &n) != 0 || n < 1 || n > SHADER_MAX_WORKGROUP)
				error_at(st->b->sp, "a workgroup has 1 to %d invocations, not %llu",
					 SHADER_MAX_WORKGROUP, (unsigned long long)n);
		}
	} else if (k == SHS_VERTEX && st->a) {
		const char *s = sh_type_spell(st->a, buf, sizeof buf);
		if (!s || strcmp(s, "Position"))
			error_at(st->a->sp, "a vertex stage returns Position: its clip position and its "
				 "@varyings (docs/stdlib.md)");
	} else if (k == SHS_FRAGMENT && st->a) {
		const char *s = sh_type_spell(st->a, buf, sizeof buf);
		if (s && !strcmp(s, "simd<f32, 4>")) {
			/* single colour output */
		} else if (st->a->kind == N_IDENT || st->a->kind == N_MEMBER) {
			struct type *rt = ty_expr(c, st->a);
			if (rt->kind != TY_ERROR && sh_mrt_struct(rt))
				st->ty = rt;
			else if (rt->kind != TY_ERROR)
				error_at(st->a->sp, "a fragment stage returns simd<f32, 4> or a gpu struct of 1 to 4 simd<f32, 4> fields");
		} else {
			error_at(st->a->sp, "a fragment stage returns simd<f32, 4>, the colour");
		}
	}
	if (st->n > SHADER_MAX_PARAMS)
		error_at(st->list[SHADER_MAX_PARAMS]->sp, "a stage has at most SHADER_MAX_PARAMS = %d "
			 "inputs", SHADER_MAX_PARAMS);
	for (uint32_t i = 0; i < st->n; i++) {
		struct node *pm = st->list[i];
		for (uint32_t j = 0; j < i; j++)
			if (st->list[j]->name == pm->name) {
				error_at(pm->nsp, "stage '%s' takes input '%s' twice", st->name, pm->name);
				note_at(st->list[j]->nsp, "the first is here");
			}
		const char *want = sh_builtin_type(k, pm->name);
		const char *s = pm->a ? sh_type_spell(pm->a, buf, sizeof buf) : NULL;
		int compute_vec_ok = k == SHS_COMPUTE && want && s &&
			(!strcmp(s, "simd<u32, 2>") || !strcmp(s, "simd<u32, 3>"));
		if (want && (!s || (strcmp(s, want) && !compute_vec_ok)))
			error_at(pm->a ? pm->a->sp : pm->sp, "stage input '%s' of a %s stage is %s, not %s",
				 pm->name, sh_stage_word(k), want, s ? s : "that");
		else if (!want && k != SHS_FRAGMENT)
			error_at(pm->nsp, "'%s' is not an input of a %s stage; its inputs are %s",
				 pm->name, sh_stage_word(k), sh_builtin_names(k, names, sizeof names));
		else if (!want && (!s || !sh_varying_type(s)))
			error_at(pm->a ? pm->a->sp : pm->sp, "varying '%s' of fragment stage '%s' is f32, "
				 "i32, u32 or a simd<…, 2..4> of them, not %s", pm->name, st->name,
				 s ? s : "that");
	}
	(void)x;
}

/* The binding lines and the stage headers (docs/shader.md §3). */
void shader_header(struct tc *c, struct node *x)
{
	struct node *push = NULL;
	uint32_t nb = 0, ns = 0;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *l = x->list[i];
		if (l->kind == N_SH_STAGE) {
			if (++ns > SHADER_MAX_STAGES)
				error_at(l->nsp, "a shader has at most SHADER_MAX_STAGES = %d stages",
					 SHADER_MAX_STAGES);
			shader_stage_header(c, x, l);
			continue;
		}
		if (l->kind != N_SH_BIND)
			continue;
		int k = sh_bind_kind(l);
		if (++nb > SHADER_MAX_BINDINGS)
			error_at(l->nsp, "a shader has at most SHADER_MAX_BINDINGS = %d bindings",
				 SHADER_MAX_BINDINGS);
		if (k == SHB_SAMPLER)
			continue;
		if (k == SHB_TEXTURE) {
			struct node *t = l->a;
			static const char *const fmts[] = {"f32x4", "u8x4", "f32", "u32", "u8", "f16x4", "f16"};
			int ok = 0;
			if (t && t->kind == N_INST && t->a && t->a->kind == N_IDENT &&
			    !strcmp(t->a->name, "texture") && t->n == 1 && t->list[0]->kind == N_IDENT)
				for (int f = 0; f < 7; f++)
					ok |= !strcmp(t->list[0]->name, fmts[f]);
			if (!ok)
				error_at(t ? t->sp : l->sp, "a texture binding is texture<F>, F one of f32x4, "
					 "u8x4, f32, u32, u8, f16x4 or f16 (docs/stdlib.md)");
			continue;
		}
		struct type *t = l->ty = l->a ? ty_expr(c, l->a) : t_error;
		if (t->kind == TY_ERROR)
			continue;
		if (k == SHB_PUSH) {
			if (push) {
				error_at(l->nsp, "a shader has one push block, '%s' (push constants are one "
					 "range)", push->name);
				note_at(push->nsp, "'%s' is here", push->name);
			}
			push = l;
		}
		if (k == SHB_UNIFORM || k == SHB_PUSH) {
			if (!gpu_struct(t))
				error_at(l->a->sp, "a%s binding takes a struct with the gpu layout, as in "
					 "struct %s gpu { … }; %s has none", k == SHB_PUSH ? " push" : " uniform",
					 t->kind == TY_STRUCT ? t->decl->name : "Frame", tys(t));
			continue;
		}
		/* storage: [T] or &[T], T a gpu struct or a gpu scalar or vector */
		struct type *arr = t->kind == TY_REF && !(t->sub & REF_MUT) ? t->a : t;
		if (arr->kind != TY_ARRAY || arr->sub != ARR_FROZEN) {
			error_at(l->a->sp, "a storage binding is an array without a length, as in "
				 "[Particle] (or &[Particle], read-only): its length is the bound buffer's");
			continue;
		}
		const char *why = gpu_field_why(arr->a, 0);
		if (why)
			error_at(l->a->sp, "a storage binding holds gpu structs, scalars or vectors; %s is "
				 "%s (docs/stdlib.md)", tys(arr->a), why);
	}
}

/* The stage of the handle's shader a dispatch or draw names, or NULL
 * (reported). kind: the stage kind it must be. */
static struct node *sh_stage_arg(struct node *a, struct decl *d, int kind, const char *method)
{
	char names[256];
	size_t len = 0;
	if (a->kind != N_IDENT) {
		error_at(a->sp, "%s names a stage of shader '%s', as in %s(%s, …)", method, d->name,
			 method, kind == SHS_COMPUTE ? "step" : "corner");
		return NULL;
	}
	struct node *st = sh_stage(d->node, a->name);
	if (!st) {
		names[0] = 0;
		for (uint32_t i = 0; d->node && i < d->node->n && len + 1 < sizeof names; i++)
			if (d->node->list[i]->kind == N_SH_STAGE)
				len += (size_t)snprintf(names + len, sizeof names - len, "%s'%s'",
							len ? ", " : "", d->node->list[i]->name);
		error_at(a->sp, "shader '%s' has no stage '%s'; its stages are %s", d->name, a->name,
			 len ? names : "none");
		return NULL;
	}
	a->ty = t_unit;
	if (sh_stage_kind(st) != kind) {
		error_at(a->sp, "'%s' is a %s stage: %s takes a %s stage there", a->name,
			 sh_stage_word(sh_stage_kind(st)), method, sh_stage_word(kind));
		return NULL;
	}
	return st;
}

/* A named argument of a draw that must be a variant of std.gpu's enum
 * `name` (blend = gpu.Blend.Alpha, cull = gpu.Cull.Back): the engine's
 * generated function takes that type, which the second pass checks. */
static void sh_enum_arg(struct tc *c, struct node *a, const char *name, const char *method)
{
	struct type *t = expr(c, a->a, NULL);
	if (t->kind == TY_ERROR)
		return;
	if (t->kind != TY_ENUM || !t->decl || strcmp(t->decl->name, name))
		error_at(a->a->sp, "%s's '%s' is a gpu.%s, as in gpu.%s.%s, not %s", method, a->name,
			 name, name, !strcmp(name, "Blend") ? "Alpha" : "Back", tys(t));
}

/* draw_indexed's indices = &buf: a reference to a std.gpu buffer of
 * indices (its element type is the engine's: the second pass checks it). */
static void sh_index_arg(struct tc *c, struct node *a, const char *method)
{
	struct type *t = expr(c, a->a, NULL);
	if (t->kind == TY_ERROR)
		return;
	struct type *g = t->kind == TY_REF ? t->a : NULL;
	if (!g || g->kind != TY_STRUCT || !g->decl || strcmp(g->decl->name, "Buffer"))
		error_at(a->a->sp, "%s's 'indices' is a reference to a gpu.Buffer<u32>, as in "
			 "indices = &buf, not %s", method, tys(t));
}

/* bind(B = &value, ...): each a binding of the shader, once, each a
 * reference of the binding's type (docs/shader.md §4). */
static void sh_bind_call(struct tc *c, struct node *x, struct decl *d)
{
	struct node *given[SHADER_MAX_BINDINGS] = {0};
	char names[256];
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i];
		struct type *t = expr(c, a->kind == N_NAMED_ARG ? a->a : a, NULL);
		if (a->kind != N_NAMED_ARG) {
			error_at(a->sp, "bind takes the bindings by name, as in bind(frame = &frame)");
			continue;
		}
		uint32_t k;
		struct node *b = sh_binding(d->node, a->name, &k);
		if (!b) {
			size_t len = 0;
			names[0] = 0;
			for (uint32_t j = 0; d->node && j < d->node->n && len + 1 < sizeof names; j++)
				if (d->node->list[j]->kind == N_SH_BIND)
					len += (size_t)snprintf(names + len, sizeof names - len, "%s'%s'",
								len ? ", " : "", d->node->list[j]->name);
			error_at(a->sp, "shader '%s' has no binding '%s'; its bindings are %s", d->name,
				 a->name, len ? names : "none");
			continue;
		}
		if (k < SHADER_MAX_BINDINGS && given[k]) {
			error_at(a->sp, "binding '%s' is given twice", a->name);
			note_at(given[k]->sp, "the first is here");
			continue;
		}
		if (k < SHADER_MAX_BINDINGS)
			given[k] = a;
		if (t->kind == TY_ERROR)
			continue;
		int bk = sh_bind_kind(b);
		struct type *bt = b->ty;
		if (bk == SHB_TEXTURE || bk == SHB_SAMPLER) {
			const char *want = bk == SHB_TEXTURE ? "Texture" : "Sampler";
			struct type *g = t->kind == TY_REF ? t->a : NULL;
			if (!g || g->kind != TY_STRUCT || strcmp(g->decl->name, want))
				error_at(a->a->sp, "binding '%s' of shader '%s' takes a reference to a %s, not "
					 "%s", a->name, d->name, want, tys(t));
			continue;
		}
		if (!bt || bt->kind == TY_ERROR)
			continue;
		if (bk == SHB_UNIFORM || bk == SHB_PUSH) {
			if (t->kind != TY_REF || !ty_match(bt, t->a) || t->a->kind != bt->kind)
				error_at(a->a->sp, "binding '%s' of shader '%s' takes &%s, not %s", a->name,
					 d->name, tys(bt), tys(t));
			continue;
		}
		/* storage */
		int writable = bt->kind != TY_REF;
		struct type *elem = writable ? bt->a : bt->a->a;
		struct type *g = t->kind == TY_REF ? t->a : NULL;
		int ok = 0;
		/* a GPU engine's buffers are GPU memory: std.gpu's alone
		 * (docs/gpu.md §4.4, §10); host memory is the CPU-lanes engine's */
		const char *eng = shader_engine(c->p);
		int gpu_only = !strcmp(eng, "spirv") || !strcmp(eng, "msl");
		/* a program with std.gpu binds std.gpu's buffers on every engine,
		 * so that it runs unchanged on each (docs/shader.md §13) */
		int gpu_prog = !gpu_only && *eng && shader_uses_gpu(c->p);
		if (!gpu_only && !gpu_prog && g && g->kind == TY_ARRAY &&
		    (g->sub == ARR_FIXED || g->sub == ARR_FROZEN))
			ok = ty_match(elem, g->a) && g->a->kind == elem->kind;
		else if (g && g->kind == TY_STRUCT && !strcmp(g->decl->name, "Buffer") && g->n >= 1)
			ok = ty_match(elem, g->list[0]);
		if (!ok && gpu_only)
			error_at(a->a->sp, "binding '%s' of shader '%s' takes &%sgpu.Buffer<%s> on engine "
				 "'%s', whose storage is GPU memory, not %s", a->name, d->name,
				 writable ? "mut " : "", tys(elem), eng, tys(t));
		else if (!ok && gpu_prog)
			error_at(a->a->sp, "binding '%s' of shader '%s' takes &%sgpu.Buffer<%s>: a program "
				 "that uses std.gpu binds its buffers on every engine, '%s' too, not %s",
				 a->name, d->name, writable ? "mut " : "", tys(elem), eng, tys(t));
		else if (!ok)
			error_at(a->a->sp, "binding '%s' of shader '%s' takes &%s[%s], a slice or an array "
				 "of %s (or a gpu.Buffer<%s>), not %s", a->name, d->name,
				 writable ? "mut " : "", tys(elem), tys(elem), tys(elem), tys(t));
		else if (writable && !(t->sub & REF_MUT))
			error_at(a->a->sp, "binding '%s' of shader '%s' is read-write: it takes &mut %s "
				 "(declare it &[%s] for a read-only buffer)", a->name, d->name, tys(t->a),
				 tys(elem));
	}
	if (x->b)
		args_loose(c, x);
}

/* ---- the second pass (docs/shader.md §13): a handle's method as a call
 * of the function the engine's source declares for it ----------------- */

static struct node *sh_node(struct tc *c, int kind, span sp)
{
	struct node *x = arena_alloc(&c->p->a, sizeof *x);
	memset(x, 0, sizeof *x);
	x->kind = (uint16_t)kind;
	x->sp = sp;
	return x;
}

/* The generated function S__WHAT[_ARG] of shader d, as a callee; NULL when
 * the engine's source has none. */
/* The generated function S__WHAT[_ARG] of shader d, or NULL. */
static struct decl *sh_glue_decl(struct tc *c, struct decl *d, const char *what, const char *arg)
{
	char buf[200];
	snprintf(buf, sizeof buf, "%s__%s%s%s", d->name, what, arg ? "_" : "", arg ? arg : "");
	struct decl *fd = d->mod ? symtab_get(&d->mod->items, intern_cstr(&c->p->names, buf)) : NULL;
	return fd && fd->kind == DK_FN ? fd : NULL;
}

static struct node *sh_glue(struct tc *c, struct decl *d, const char *what, const char *arg,
			    span sp)
{
	char buf[200];
	snprintf(buf, sizeof buf, "%s__%s%s%s", d->name, what, arg ? "_" : "", arg ? arg : "");
	const char *name = intern_cstr(&c->p->names, buf);
	struct decl *fd = d->mod ? symtab_get(&d->mod->items, name) : NULL;
	if (!fd || fd->kind != DK_FN) {
		error_at(sp, "the source engine '%s' made for shader '%s' has no fn %s (an engine's bug, "
			 "docs/stdlib.md)", shader_engine(c->p), d->name, buf);
		return NULL;
	}
	struct node *f = sh_node(c, N_IDENT, sp);
	f->name = name;
	f->decl = fd;
	return f;
}

/* A copy of a place expression (a handle's receiver, used once a call). */
static struct node *sh_clone(struct tc *c, const struct node *x, int depth)
{
	struct node *y = sh_node(c, x->kind, x->sp);
	*y = *x;
	if (depth < 32 && (x->kind == N_MEMBER || x->kind == N_INDEX || x->kind == N_PAREN ||
			   x->kind == N_UNARY) && x->a)
		y->a = sh_clone(c, x->a, depth + 1);
	return y;
}

/* The generated constant S__NAME (a topology's number, a draw's default
 * count, docs/gpu.md §4.4) as an expression. */
static struct node *sh_const(struct tc *c, struct decl *d, const char *name, span sp)
{
	char buf[200];
	snprintf(buf, sizeof buf, "%s__%s", d->name, name);
	const char *nm = intern_cstr(&c->p->names, buf);
	struct decl *k = d->mod ? symtab_get(&d->mod->items, nm) : NULL;
	if (!k) {
		error_at(sp, "the source engine '%s' made for shader '%s' has no %s (an engine's bug, "
			 "docs/stdlib.md)", shader_engine(c->p), d->name, buf);
		return NULL;
	}
	struct node *f = sh_node(c, N_IDENT, sp);
	f->name = nm;
	f->decl = k;
	return f;
}

static struct node *sh_bool(struct tc *c, int v, span sp)
{
	struct node *n = sh_node(c, N_BOOL, sp);
	n->op = v ? TOK_KW_TRUE : TOK_KW_FALSE;
	return n;
}

static struct node *sh_call(struct tc *c, struct node *fn, struct node *recv, int mut,
			    struct node *arg, span sp)
{
	struct node *x = sh_node(c, N_CALL, sp), *amp = sh_node(c, N_UNARY, recv->sp);
	amp->op = TOK_AMP;
	amp->flags = mut ? NF_MUT : 0;
	amp->a = sh_clone(c, recv, 0);
	x->a = fn;
	x->n = arg ? 2 : 1;
	x->list = arena_alloc(&c->p->a, x->n * sizeof *x->list);
	x->list[0] = amp;
	if (arg)
		x->list[1] = arg;
	return x;
}

static struct type *shader_glue_call(struct tc *c, struct node *x, struct decl *d,
				     struct type *want)
{
	struct node *callee = x->a, *recv = callee->a, *fn;
	const char *m = callee->name;
	if (!strcmp(m, "load")) {   /* the device is the GPU engines' */
		if (!(fn = sh_glue(c, d, "load", NULL, callee->nsp)))
			return t_error;
		/* S__load(dev) when the engine's load takes the device (docs/gpu.md
		 * §4.4), else S__load() and the argument dropped */
		struct node *n = fn->decl->node;
		int takes = n && n->n == 1;
		if (takes && x->n != 1) {
			error_at(callee->nsp, "shader '%s' runs on engine '%s', which takes the device it runs "
				 "on: load(&mut gpu) (docs/stdlib.md)", d->name, shader_engine(c->p));
			return t_error;
		}
		x->a = fn;
		if (takes) {
			if (x->list[0]->kind == N_NAMED_ARG)
				x->list[0] = x->list[0]->a;
		} else {
			x->n = 0;
			x->list = NULL;
		}
		return expr(c, x, want);
	}
	if (!strcmp(m, "bind")) {
		struct node *calls[SHADER_MAX_BINDINGS];
		uint32_t k = 0;
		for (uint32_t i = 0; i < x->n && k < SHADER_MAX_BINDINGS; i++) {
			struct node *a = x->list[i];
			if (a->kind != N_NAMED_ARG || !(fn = sh_glue(c, d, "bind", a->name, a->sp)))
				return t_error;
			calls[k++] = sh_call(c, fn, recv, 1, a->a, a->sp);
		}
		if (k == 1) {
			*x = *calls[0];
		} else {
			x->kind = N_BLOCK;
			x->a = x->b = NULL;
			x->n = k;
			x->list = arena_alloc(&c->p->a, (k ? k : 1) * sizeof *x->list);
			memcpy(x->list, calls, k * sizeof *calls);
		}
		return expr(c, x, want);
	}
	if (!strcmp(m, "dispatch")) {
		struct node *stage = NULL, *groups = NULL;
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *a = x->list[i];
			if (a->kind == N_NAMED_ARG)
				groups = a->a;
			else if (!stage)
				stage = a;
			else
				groups = a;
		}
		if (!stage || !groups || stage->kind != N_IDENT ||
		    !(fn = sh_glue(c, d, "run", stage->name, stage->sp)))
			return t_error;
		const struct node *fnn = fn->decl->node;
		if (fnn && fnn->n == 4) {
			struct node *one = sh_const(c, d, "INSTANCES", x->sp);
			struct node *gx = groups, *gy = one, *gz = one;
			if (groups->kind == N_TUPLE && groups->n >= 2) {
				gx = groups->list[0];
				gy = groups->list[1];
				if (groups->n >= 3)
					gz = groups->list[2];
			}
			struct node *args[4];
			args[0] = sh_call(c, fn, recv, 1, NULL, x->sp)->list[0];
			args[1] = gx;
			args[2] = gy;
			args[3] = gz;
			if (!args[1] || !args[2] || !args[3])
				return t_error;
			x->kind = N_CALL;
			x->a = fn;
			x->n = 4;
			x->list = arena_alloc(&c->p->a, 4 * sizeof *x->list);
			memcpy(x->list, args, 4 * sizeof *args);
			return expr(c, x, want);
		}
		*x = *sh_call(c, fn, recv, 1, groups, x->sp);
		return expr(c, x, want);
	}
	if (!strcmp(m, "reload")) {
		if (!argc_is(x, 1, m) || !(fn = sh_glue(c, d, "reload", NULL, callee->nsp)))
			return t_error;
		*x = *sh_call(c, fn, recv, 1, x->list[0], x->sp);
		return expr(c, x, want);
	}
	if (!strcmp(m, "readback")) {
		if (!(fn = sh_glue(c, d, "readback", NULL, callee->nsp)))
			return t_error;
		/* by the reference the engine's readback takes: a GPU engine's
		 * submits through the handle's device (docs/gpu.md §4.4) */
		const struct node *n = fn->decl->node;
		int mut = n && n->n >= 1 && n->list[0]->a && (n->list[0]->a->flags & NF_MUT);
		*x = *sh_call(c, fn, recv, mut, NULL, x->sp);
		return expr(c, x, want);
	}
	if ((!strcmp(m, "draw") || !strcmp(m, "draw_indexed")) && sh_glue_decl(c, d, "load", NULL)) {
		/* S__draw_V_F(&mut h, instances, vertices, topology, blend, depth, cull)
		 * and S__draw_indexed_V_F(&mut h, instances, count, first, base,
		 * topology, blend, depth, cull, &indices) (docs/gpu.md §4.4); the
		 * topology as Vulkan numbers it */
		int indexed = !strcmp(m, "draw_indexed");
		struct node *st[2] = {NULL, NULL}, *a_inst = NULL, *a_vert = NULL, *a_top = NULL,
			    *a_blend = NULL, *a_depth = NULL, *a_cull = NULL, *a_idx = NULL,
			    *a_count = NULL, *a_first = NULL, *a_base = NULL;
		uint32_t pos = 0;
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *a = x->list[i];
			if (a->kind != N_NAMED_ARG) {
				if (pos < 2)
					st[pos] = a;
				pos++;
			} else if (!strcmp(a->name, "instances")) {
				a_inst = a->a;
			} else if (!strcmp(a->name, "vertices")) {
				a_vert = a->a;
			} else if (!strcmp(a->name, "topology")) {
				a_top = a->a;
			} else if (!strcmp(a->name, "blend")) {
				a_blend = a->a;
			} else if (!strcmp(a->name, "depth")) {
				a_depth = a->a;
			} else if (!strcmp(a->name, "cull")) {
				a_cull = a->a;
			} else if (!strcmp(a->name, "indices")) {
				a_idx = a->a;
			} else if (!strcmp(a->name, "count")) {
				a_count = a->a;
			} else if (!strcmp(a->name, "first")) {
				a_first = a->a;
			} else if (!strcmp(a->name, "base")) {
				a_base = a->a;
			}
		}
		if (!st[0] || !st[1] || st[0]->kind != N_IDENT || st[1]->kind != N_IDENT)
			return t_error;
		char vf[120];
		snprintf(vf, sizeof vf, "%s_%s", st[0]->name, st[1]->name);
		if (!(fn = sh_glue(c, d, indexed ? "draw_indexed" : "draw",
				   intern_cstr(&c->p->names, vf), x->sp)))
			return t_error;
		const char *top = "TOP_TriangleList";
		char tb[64];
		if (a_top && a_top->kind == N_IDENT) {
			snprintf(tb, sizeof tb, "TOP_%s", a_top->name);
			top = tb;
		}
		struct node *args[10];
		memset(args, 0, sizeof args);
		args[0] = sh_call(c, fn, recv, 1, NULL, x->sp)->list[0];
		if (indexed) {
			args[1] = a_inst ? a_inst : sh_const(c, d, "INSTANCES", x->sp);
			args[2] = a_count;
			args[3] = a_first ? a_first : sh_const(c, d, "FIRST", x->sp);
			args[4] = a_base ? a_base : sh_const(c, d, "BASE", x->sp);
			args[5] = sh_const(c, d, top, a_top ? a_top->sp : x->sp);
			args[6] = a_blend ? a_blend : sh_const(c, d, "BLEND", x->sp);
			args[7] = a_depth ? a_depth : sh_bool(c, 0, x->sp);
			args[8] = a_cull ? a_cull : sh_const(c, d, "CULL", x->sp);
			args[9] = a_idx;
			for (int k = 1; k < 10; k++)
				if (!args[k])
					return t_error;   /* the first pass named what is missing */
			x->n = 10;
		} else {
			args[1] = a_inst ? a_inst : sh_const(c, d, "INSTANCES", x->sp);
			args[2] = a_vert ? a_vert : sh_const(c, d, "VERTICES", x->sp);
			args[3] = sh_const(c, d, top, a_top ? a_top->sp : x->sp);
			args[4] = a_blend ? a_blend : sh_const(c, d, "BLEND", x->sp);
			args[5] = a_depth ? a_depth : sh_bool(c, 0, x->sp);
			args[6] = a_cull ? a_cull : sh_const(c, d, "CULL", x->sp);
			for (int k = 1; k < 7; k++)
				if (!args[k])
					return t_error;
			x->n = 7;
		}
		x->kind = N_CALL;
		x->a = fn;
		x->list = arena_alloc(&c->p->a, x->n * sizeof *x->list);
		memcpy(x->list, args, x->n * sizeof *args);
		return expr(c, x, want);
	}
	if (!strcmp(m, "submit") && sh_glue_decl(c, d, "submit", NULL)) {
		if (!(fn = sh_glue(c, d, "submit", NULL, callee->nsp)))
			return t_error;
		*x = *sh_call(c, fn, recv, 1, NULL, x->sp);
		return expr(c, x, want);
	}
	if (!strcmp(m, "submit")) {   /* every method completed already (§14) */
		x->kind = N_BLOCK;
		x->a = x->b = NULL;
		x->n = 0;
		x->list = NULL;
		return expr(c, x, want);
	}
	error_at(callee->nsp, "shader '%s' on engine '%s' has no method '%s' (docs/stdlib.md"
		 ")", d->name, shader_engine(c->p), m);
	return t_error;
}

/* The handle's methods (docs/shader.md §4). */
static struct type *shader_method(struct tc *c, struct node *x, struct type *t)
{
	struct node *callee = x->a;
	const char *m = callee->name;
	struct decl *d = t->decl;
	if (t->sub == SH_DECL && !strcmp(m, "load") && x->n <= 1 &&
	    t_shader(d, SH_LOADED)->kind == TY_STRUCT)
		return shader_glue_call(c, x, d, NULL);
	if (t->sub == SH_DECL) {
		if (strcmp(m, "load")) {
			error_at(callee->nsp, "%s has no method '%s'; its method is load", tys(t), m);
			args_loose(c, x);
			return t_error;
		}
		if (x->n > 1)
			error_at(x->sp, "load takes the device the engine runs on, or nothing: load(&gpu)");
		for (uint32_t i = 0; i < x->n; i++) {
			struct type *g = expr(c, x->list[i]->kind == N_NAMED_ARG ? x->list[i]->a
					      : x->list[i], NULL);
			if (g->kind != TY_REF && g->kind != TY_ERROR)
				error_at(x->list[i]->sp, "load takes a reference to the device, as in "
					 "load(&gpu), not %s", tys(g));
		}
		return t_shader(d, SH_LOADED);
	}
	if (!strcmp(m, "bind")) {
		sh_bind_call(c, x, d);
		return t_unit;
	}
	if (!strcmp(m, "dispatch") || !strcmp(m, "draw") || !strcmp(m, "draw_indexed")) {
		int draw = m[1] == 'r';
		int indexed = !strcmp(m, "draw_indexed");
		uint32_t pos = 0;
		int has_indices = 0, has_count = 0;
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *a = x->list[i];
			if (a->kind != N_NAMED_ARG) {
				if (pos < (draw ? 2u : 1u))
					sh_stage_arg(a, d, draw ? (pos ? SHS_FRAGMENT : SHS_VERTEX) : SHS_COMPUTE,
						     m);
				else if (!draw && pos == 1) {
					if (a->kind == N_TUPLE && (a->n == 2 || a->n == 3)) {
						for (uint32_t g = 0; g < a->n; g++)
							expect(c, a->list[g], t_uint_bits(32));
					} else {
						expect(c, a, t_uint_bits(32));   /* dispatch(step, n) */
					}
				}
				else
					error_at(a->sp, "%s takes %s; the rest by name", m,
						 draw ? "the vertex and fragment stages" : "the stage");
				pos++;
				continue;
			}
			const char *n = a->name;
			if (!draw && !strcmp(n, "groups")) {
				if (a->a->kind == N_TUPLE && (a->a->n == 2 || a->a->n == 3)) {
					for (uint32_t g = 0; g < a->a->n; g++)
						expect(c, a->a->list[g], t_uint_bits(32));
				} else {
					expect(c, a->a, t_uint_bits(32));
				}
			}
			else if (draw && (!strcmp(n, "instances") || !strcmp(n, "vertices")))
				expect(c, a->a, t_uint_bits(32));
			else if (indexed && (!strcmp(n, "count") || !strcmp(n, "first") || !strcmp(n, "base"))) {
				expect(c, a->a, t_uint_bits(32));
				has_count |= !strcmp(n, "count");
			} else if (draw && !strcmp(n, "depth"))
				expect(c, a->a, t_bool);
			else if (draw && !strcmp(n, "blend"))
				sh_enum_arg(c, a, "Blend", m);
			else if (draw && !strcmp(n, "cull"))
				sh_enum_arg(c, a, "Cull", m);
			else if (indexed && !strcmp(n, "indices")) {
				sh_index_arg(c, a, m);
				has_indices = 1;
			} else if (draw && !strcmp(n, "topology")) {
				static const char *const tops[] = {"TriangleList", "TriangleStrip", "LineList",
								   "LineStrip", "PointList"};
				int ok = 0;
				for (int k = 0; k < 5 && a->a->kind == N_IDENT; k++)
					ok |= !strcmp(a->a->name, tops[k]);
				if (!ok)
					error_at(a->a->sp, "a topology is TriangleList, TriangleStrip, LineList, "
						 "LineStrip or PointList");
				a->a->ty = t_unit;
			} else {
				error_at(a->sp, "%s takes %s, not '%s'", m, draw
					 ? (indexed ? "indices, count, first, base, instances, topology, blend, "
						      "depth and cull by name"
						    : "instances, vertices, topology, blend, depth and cull by name")
					 : "groups by name", n);
				expr(c, a->a, NULL);
			}
		}
		if (pos < (draw ? 2u : 1u))
			error_at(x->sp, draw ? "draw takes the vertex and the fragment stage, as in "
				 "draw(corner, shade, instances = N, vertices = 4)"
				 : "dispatch takes the compute stage and its groups, as in dispatch(step, "
				   "groups = N)");
		else if (indexed && !has_indices)
			error_at(x->sp, "draw_indexed takes indices = &buf, a gpu.Buffer<u32> of the indices "
				 "it draws");
		else if (indexed && !has_count)
			error_at(x->sp, "draw_indexed takes count = N, the indices it draws");
		else if (!draw && pos < 2) {
			int named = 0;
			for (uint32_t i = 0; i < x->n; i++)
				named |= x->list[i]->kind == N_NAMED_ARG && !strcmp(x->list[i]->name, "groups");
			if (!named)
				error_at(x->sp, "dispatch needs groups = N, the workgroups it runs");
		}
		return t_unit;
	}
	if (!strcmp(m, "reload")) {
		if (argc_is(x, 1, m))
			expr(c, x->list[0], NULL);
		return t_bool;
	}
	if (!strcmp(m, "submit")) {
		argc_is(x, 0, m);
		return t_unit;
	}
	if (!strcmp(m, "readback")) {
		if (argc_is(x, 1, m)) {
			struct type *g = expr(c, x->list[0], NULL);
			if (g->kind != TY_REF && g->kind != TY_ERROR)
				error_at(x->list[0]->sp, "readback takes a reference to the buffer, as in "
					 "readback(&buf), not %s", tys(g));
		}
		return t_wrap(TY_FUTURE, t_unit);
	}
	error_at(callee->nsp, "%s has no method '%s'; its methods are bind, dispatch, draw, "
		 "draw_indexed, submit, readback, reload", tys(t), m);
	args_loose(c, x);
	return t_error;
}

/* ---- the variable mode (docs/enums.md) ------------------------------------ */

/* Is t of alignment 1 on every target, so that a reference into a packed
 * payload is never unaligned (docs/enums.md §5)? */
static int align_one(struct type *t, int depth)
{
	if (!t || depth > 32)
		return 0;
	switch (t->kind) {
	case TY_BOOL:
		return 1;
	case TY_INT:
		return t->bits == 8;
	case TY_BITS:
		return align_one(t->a, depth + 1);
	case TY_ARRAY:
		return (t->sub == ARR_FIXED || (t->sub == ARR_CAP && t->len <= 0xff)) &&
		       align_one(t->a, depth + 1);
	case TY_STRUCT: {
		struct node *sn = struct_node(t);
		const char *l = sn && sn->b ? sn->b->name : NULL;
		return l && (!strcmp(l, "wire") || !strcmp(l, "packed"));
	}
	case TY_TUPLE: case TY_ENUM: case TY_OPTION: {
		if (t->kind == TY_TUPLE) {
			for (uint32_t i = 0; i < t->n; i++)
				if (!align_one(t->list[i], depth + 1))
					return 0;
			return 1;
		}
		if (t->kind == TY_OPTION)
			return t->a->kind != TY_REF && align_one(t->a, depth + 1);
		struct node *e = struct_node(t);
		int64_t tag;
		uint32_t ts, po, offs[256];
		struct type *ft[256];
		for (uint32_t k = 0; e && k < e->n; k++) {
			uint32_t n = type_variant(t, k, &tag, &ts, &po, ft, offs, 256);
			if (ts != 1)
				return 0;
			for (uint32_t i = 0; i < n; i++)
				if (!align_one(ft[i], depth + 1))
					return 0;
		}
		return 1;
	}
	default:
		return 0;
	}
}

/* May the place x (of type t) be borrowed? Not a payload field of a
 * variable-mode value, or a part of one, that may be unaligned or is not
 * in ram (docs/enums.md §5); reported at sp. */
static int payload_borrow(struct node *x, struct type *t, span sp)
{
	struct node *r = x;
	while (r->kind == N_PAREN ||
	       ((r->kind == N_MEMBER || r->kind == N_INDEX) && !r->decl && r->a->ty &&
		r->a->ty->kind != TY_REF))
		r = r->a;
	if (r->kind != N_IDENT || !r->decl || !r->decl->payload ||
	    (r->decl->payload != 3 && align_one(t, 0)))
		return 1;
	if (r->decl->payload == 3)
		error_at(sp, "cannot borrow payload field '%s': it is reached through a reference that "
			 "names no ram; copy it out", r->name);
	else
		error_at(sp, "cannot borrow payload field '%s' (%s): a payload is packed, so it may be "
			 "unaligned; copy it out, or give the field a type of alignment 1", r->name, tys(t));
	return 0;
}

/* xs.extend(s) (docs/stacks.md §8.1): the elements of the slice s
 * appended, in order, as many pushes would; on a capped array all of them
 * or none, Some(()) or None. Its elements are copied as bytes, so they are
 * scalars: no reference (a push records its roots) and nothing affine. */
static struct type *extend_method(struct tc *c, struct node *x, struct node *recv,
				  struct type *rt, struct type *t)
{
	struct node *callee = x->a;
	if (t->sub != ARR_GROW && t->sub != ARR_SHRINK && t->sub != ARR_CAP) {
		error_at(callee->nsp, "cannot extend %s: the length of %s is fixed", tys(t), tys(t));
		args_loose(c, x);
		return t_error;
	}
	struct type *e = t->a;
	if (!e || !(e->kind == TY_BOOL || e->kind == TY_FLOAT || e->kind == TY_UNITQ ||
		    (e->kind == TY_INT && e->bits))) {
		if (e && e->kind != TY_ERROR)
			error_at(callee->nsp, "extend copies elements of a scalar type, not %s; "
				 "push each element", tys(t->a));
		args_loose(c, x);
		return t_error;
	}
	if (rt->kind == TY_REF) {
		if (!(rt->sub & REF_MUT))
			error_at(recv->sp, "cannot write through a & reference; it needs &mut");
	} else {
		check_writable(c, recv, "modify");
	}
	if (argc_is(x, 1, "extend"))
		expect(c, x->list[0], t_ref(t_array(t->a, ARR_FROZEN, 0, NULL), 0, NULL, NULL));
	return t->sub == ARR_CAP ? t_option(t_unit) : t_unit;
}

/* Methods of a sequential array (docs/enums.md §3). */
static struct type *seq_method(struct tc *c, struct node *x, struct type *rt, struct type *t)
{
	struct node *callee = x->a, *recv = callee->a;
	const char *m = callee->name;
	if (!strcmp(m, "is_empty") && argc_is(x, 0, m))
		return t_bool;
	if (!strcmp(m, "byte_len") && argc_is(x, 0, m))
		return t_usize;
	if (!strcmp(m, "to_bytes"))
		return to_bytes(c, x, t);
	if (!strcmp(m, "len")) {
		error_at(callee->nsp, "a sequential array of %s counts bytes, not elements: count "
			 "them in a for loop, or take byte_len()", tys(t->a));
		args_loose(c, x);
		return t_error;
	}
	if (!strcmp(m, "pop")) {
		error_at(callee->nsp, "a sequential array cannot pop: the size of its last element "
			 "is not stored; clear() it, or keep the fixed mode, [%s; ..N]",
			 tys(t_fixed_of(t->a)));
		args_loose(c, x);
		return t_error;
	}
	if (!strcmp(m, "push") || !strcmp(m, "clear")) {
		int push = m[0] == 'p';
		if (t->sub == ARR_FROZEN) {
			error_at(callee->nsp, "cannot %s: the length of %s is fixed", m, tys(t));
			args_loose(c, x);
			return t_error;
		}
		if (!push && t->sub == ARR_GROW) {
			error_at(callee->nsp, "cannot clear a grow-only array %s; use [%s; >..<]", tys(t),
				 tys(t->a));
			return t_error;
		}
		if (rt->kind == TY_REF) {
			if (!(rt->sub & REF_MUT))
				error_at(recv->sp, "cannot write through a & reference; it needs &mut");
		} else {
			check_writable(c, recv, "modify");
		}
		if (!push) {
			argc_is(x, 0, m);
			return t_unit;
		}
		if (argc_is(x, 1, m))
			expect(c, x->list[0], t_fixed_of(t->a));
		return t->sub == ARR_CAP ? t_option(t_unit) : t_unit;
	}
	error_at(callee->nsp, "%s has no method '%s' (a sequential array has push, clear, "
		 "is_empty, byte_len and to_bytes, and is iterated)", tys(t), m);
	args_loose(c, x);
	return t_error;
}

/* ---- simd (docs/simd.md §3) ---------------------------------------------- */

static struct type *t_slice_of(struct type *e, int mut)
{
	return t_ref(t_array(e, ARR_FROZEN, 0, NULL), mut, NULL, NULL);
}

/* The lanes' source or destination of V.load, V.gather and v.store: a
 * slice of T, or a reference to a fixed [T; N] taken as it is (no slice
 * is made of it; its length is known, docs/simd.md §3.2). */
static void simd_lanes_arg(struct tc *c, struct node *a, struct type *lane, int mut)
{
	struct type *t = expr(c, a, t_slice_of(lane, mut));
	if (t->kind == TY_REF && t->a->kind == TY_ARRAY && t->a->sub == ARR_FIXED && t->a->a == lane &&
	    (!mut || (t->sub & REF_MUT)))
		return;
	coerce(c, a, t, t_slice_of(lane, mut));
}

/* [T; N] of simd<T, N> */
static struct type *simd_array(struct type *v)
{
	return t_array(v->a, ARR_FIXED, v->len, v->len ? NULL : v->b ? v->b->decl : NULL);
}

/* A constant lane number below N, as `v.lane(i)` takes. */
static int simd_lane_arg(struct tc *c, struct node *a, struct type *v)
{
	int64_t k;
	struct decl *sym = NULL;
	expect(c, a, t_usize);
	if (const_int(c, a, &k, &sym) != 0 || k < 0 || (v->len && (uint64_t)k >= v->len)) {
		error_at(a->sp, "a lane of %s is a constant below %u", tys(v), v->len);
		return 0;
	}
	return 1;
}

static struct type *simd_method(struct tc *c, struct node *x, struct type *t, struct type *want)
{
	struct node *callee = x->a;
	const char *m = callee->name;
	struct type *lane = t->a;
	int isint = lane->kind == TY_INT, fixed = isint && (lane->flags & INT_FIXED);
	(void)want;
	if (t->flags & SIMD_MASK) {
		struct type *v = t_simd(lane, t->len, 0, t->b);
		if (!strcmp(m, "select") && argc_is(x, 2, m)) {
			expect(c, x->list[0], v);
			expect(c, x->list[1], v);
			return v;
		}
		if ((!strcmp(m, "any") || !strcmp(m, "all")) && argc_is(x, 0, m))
			return t_bool;
		if (!strcmp(m, "count") && argc_is(x, 0, m))
			return t_uint_bits(32);
		if (!strcmp(m, "bits") && argc_is(x, 0, m))
			return simd_bits_type(t);
		if (strcmp(m, "select") && strcmp(m, "any") && strcmp(m, "all") && strcmp(m, "count") &&
		    strcmp(m, "bits"))
			error_at(callee->nsp, "%s has no method '%s' (it has select, any, all, count and "
				 "bits)", tys(t), m);
		args_loose(c, x);
		return t_error;
	}
	if (!strcmp(m, "lane") && argc_is(x, 1, m))
		return simd_lane_arg(c, x->list[0], t) ? lane : t_error;
	if (!strcmp(m, "with_lane") && argc_is(x, 2, m)) {
		int ok = simd_lane_arg(c, x->list[0], t);
		expect(c, x->list[1], lane);
		return ok ? t : t_error;
	}
	if (!strcmp(m, "store") && argc_is(x, 2, m)) {
		simd_lanes_arg(c, x->list[0], lane, 1);
		expect(c, x->list[1], t_usize);
		return t_unit;
	}
	if (!strcmp(m, "to_array") && argc_is(x, 0, m))
		return simd_array(t);
	if ((!strcmp(m, "min") || !strcmp(m, "max")) && argc_is(x, 1, m)) {
		expect(c, x->list[0], t);
		return t;
	}
	if ((!strcmp(m, "reduce_add") || !strcmp(m, "reduce_min") || !strcmp(m, "reduce_max")) &&
	    argc_is(x, 0, m))
		return lane;
	if (!strcmp(m, "reduce_and") || !strcmp(m, "reduce_or") || !strcmp(m, "reduce_xor") ||
	    !strcmp(m, "sum")) {
		if (!isint || (fixed && m[0] == 'r')) {
			error_at(callee->nsp, "'%s' needs integer lanes, found %s", m, tys(t));
			args_loose(c, x);
			return t_error;
		}
		argc_is(x, 0, m);
		if (m[0] == 's')
			return (lane->flags & INT_SIGNED) ? t_int_signed64() : t_uint_bits(64);
		return lane;
	}
	if (!strcmp(m, "shuffle") && argc_is(x, 1, m)) {
		struct node *a = x->list[0];
		while (a && a->kind == N_PAREN)
			a = a->a;
		expect(c, x->list[0], t_array(t_usize, ARR_FIXED, t->len, NULL));
		int ok = a && a->kind == N_ARRAY && a->n == t->len;
		for (uint32_t i = 0; ok && i < a->n; i++) {
			int64_t k;
			struct decl *sym = NULL;
			ok = const_int(c, a->list[i], &k, &sym) == 0 && k >= 0 && (uint64_t)k < t->len;
		}
		if (!ok) {
			error_at(x->list[0]->sp, "shuffle takes an array of %u constant lane numbers "
				 "below %u, as in [3, 2, 1, 0]", t->len, t->len);
			return t_error;
		}
		return t;
	}
	if (!strcmp(m, "dot_add") && argc_is(x, 2, m)) {
		struct type *bytes = t->len ? t_simd(t_u8, t->len * 4, 0, NULL) : NULL;
		if (!isint || lane->bits != 32 || (lane->flags & (INT_SIGNED | INT_FIXED)) || !bytes ||
		    simd_shape_why(t_u8, t->len * 4, (char[160]){0}, 160)) {
			error_at(callee->nsp, "dot_add accumulates into simd<u32, M> from two simd<u8, "
				 "4M>, not into %s", tys(t));
			args_loose(c, x);
			return t_error;
		}
		expect(c, x->list[0], bytes);
		expect(c, x->list[1], bytes);
		return t;
	}
	error_at(callee->nsp, "%s has no method '%s'", tys(t), m);
	args_loose(c, x);
	return t_error;
}

/* V.splat(x), V.from(a), V.load(s, i), V.gather(s, idx) (docs/simd.md §3.2). */
static struct type *simd_assoc(struct tc *c, struct node *x, struct type *v)
{
	struct node *callee = x->a;
	const char *m = callee->name;
	callee->a->ty = t_type;
	if (v->flags & SIMD_MASK) {
		error_at(callee->nsp, "%s has no associated function '%s': a mask is what a "
			 "comparison gives", tys(v), m);
		args_loose(c, x);
		return t_error;
	}
	if (!strcmp(m, "splat") && argc_is(x, 1, m)) {
		expect(c, x->list[0], v->a);
		return v;
	}
	if (!strcmp(m, "from") && argc_is(x, 1, m)) {
		expect(c, x->list[0], simd_array(v));
		return v;
	}
	if (!strcmp(m, "load") && argc_is(x, 2, m)) {
		simd_lanes_arg(c, x->list[0], v->a, 0);
		expect(c, x->list[1], t_usize);
		return v;
	}
	if (!strcmp(m, "gather") && argc_is(x, 2, m)) {
		simd_lanes_arg(c, x->list[0], v->a, 0);
		expect(c, x->list[1], t_simd(t_uint_bits(32), v->len, 0, v->b));
		return v;
	}
	if (strcmp(m, "splat") && strcmp(m, "from") && strcmp(m, "load") && strcmp(m, "gather"))
		error_at(callee->nsp, "%s has no associated function '%s' (it has splat, from, load "
			 "and gather)", tys(v), m);
	args_loose(c, x);
	return t_error;
}

/* The simd type a callee's receiver names, V in V.splat(0): an alias of
 * one, simd<u8, 16> itself; else NULL. */
static struct type *simd_named(struct tc *c, struct node *r)
{
	while (r && r->kind == N_PAREN)
		r = r->a;
	if (!r)
		return NULL;
	struct decl *d = (r->kind == N_IDENT || r->kind == N_MEMBER) ? r->decl : NULL;
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	int named = d && d->kind == DK_TYPE;
	int inst = r->kind == N_INST && r->a && r->a->kind == N_IDENT && r->a->name &&
		   (!strcmp(r->a->name, "simd") || !strcmp(r->a->name, "mask"));
	if (!named && !inst)
		return NULL;
	struct type *t = ty_expr(c, r);
	return t->kind == TY_SIMD ? t : NULL;
}

/* The unsigned integer as wide as t (abs_diff's result). */
static struct type *unsigned_of(struct type *t)
{
	if (!(t->flags & INT_SIGNED))
		return t;
	return t->bits ? t_uint_bits(t->bits) : t_usize;
}

/* x.abs(), a.min(b), b.pow(e), ...: a method of an integer (enum
 * int_method, docs/concept.md "Type system"). t is the receiver's type;
 * an untyped receiver takes the type its use wants, else its argument's. */
static struct type *int_method_check(struct tc *c, struct node *x, struct type *t, int k,
				     struct type *want)
{
	struct node *callee = x->a;
	const char *m = callee->name;
	unsigned n = int_method_args(k);
	int same = k != IM_ABS_DIFF && k != IM_COUNT_ONES && k != IM_LEADING_ZEROS &&
		k != IM_TRAILING_ZEROS;
	if (t->kind == TY_INT && (t->flags & (INT_ENDIAN | INT_VAR | INT_FIXED))) {
		error_at(callee->nsp, "'%s' takes a plain integer, not %s; convert it with 'as' first",
			 m, tys(t));
		args_loose(c, x);
		return t_error;
	}
	if (!argc_is(x, n, m)) {
		args_loose(c, x);
		return t_error;
	}
	struct type *ot = t;
	uint32_t from = 0;   /* the arguments checked so far */
	if (t->kind == TY_INTLIT) {
		if (same && want && want->kind == TY_INT &&
		    !(want->flags & (INT_ENDIAN | INT_VAR | INT_FIXED))) {
			ot = want;
		} else if (n && k != IM_POW) {
			struct type *a = expr(c, x->list[0], NULL);
			from = 1;
			if (a->kind == TY_INT)
				ot = a;
			else if (a->kind != TY_INTLIT && a->kind != TY_ERROR)
				error_at(x->list[0]->sp, "'%s' takes an integer, found %s", m, tys(a));
		}
	}
	for (uint32_t i = from; i < n; i++) {
		if (k == IM_POW) {
			expect(c, x->list[i], t_uint_bits(32));
		} else if (ot->kind == TY_INT) {
			expect(c, x->list[i], ot);
		} else {
			struct type *a = expr(c, x->list[i], NULL);
			if (a->kind != TY_INTLIT && a->kind != TY_ERROR)
				error_at(x->list[i]->sp, "'%s' takes an integer, found %s", m, tys(a));
		}
	}
	if ((k == IM_ABS || k == IM_SIGNUM) && ot->kind == TY_INT && !(ot->flags & INT_SIGNED)) {
		error_at(callee->nsp, "%s is never negative: '%s' takes a signed integer", tys(ot), m);
		return t_error;
	}
	if (k == IM_COUNT_ONES || k == IM_LEADING_ZEROS || k == IM_TRAILING_ZEROS) {
		if (ot->kind != TY_INT) {
			error_at(callee->nsp, "'%s' counts the bits of a typed integer; give this one a "
				 "type, as in (x as u32).%s()", m, m);
			return t_error;
		}
		return t_uint_bits(32);
	}
	if (k == IM_ABS_DIFF)
		return ot->kind == TY_INT ? unsigned_of(ot) : ot;
	return ot;
}

/* x.sqrt(), a.min(b), x.floor(), ...: a method of an f32 or f64 (enum
 * float_method, docs/concept.md "Type system"); the receiver's type. */
static struct type *float_method_check(struct tc *c, struct node *x, struct type *t, int k)
{
	const char *m = x->a->name;
	if (!argc_is(x, float_method_args(k), m)) {
		args_loose(c, x);
		return t_error;
	}
	for (uint32_t i = 0; i < x->n; i++)
		expect(c, x->list[i], t);
	return t;
}

static void trailing(struct tc *c, struct node *tb, struct type *pt);

static int holds_ref(const struct type *t, int depth);

/* xs.filter() { it > 0 } (docs/concept.md): the elements the block keeps,
 * in order, in an array with room for all of xs, [T; ..N]: inline, so it
 * needs no data stack and runs on every tier. */
static struct type *filter_method(struct tc *c, struct node *x, struct type *t)
{
	struct node *callee = x->a;
	struct type *el = t->a;
	if (x->n || !x->b) {
		error_at(x->n ? x->list[0]->sp : callee->nsp, "filter takes a block that says "
			 "whether to keep an element, as in xs.filter() { it > 0 }");
		args_loose(c, x);
		return t_error;
	}
	trailing(c, x->b, t_fn(&el, 1, t_bool, 0));
	if (t->sub != ARR_FIXED && t->sub != ARR_CAP) {
		error_at(callee->nsp, "filter keeps up to as many elements as %s holds, and that "
			 "is not known at compile time; push the ones to keep onto a [%s; >..] in a "
			 "for loop, or keep them in place with vec.retain(&mut xs) { ... }", tys(t),
			 tys(el));
		return t_error;
	}
	if (el && el->kind != TY_ERROR && (holds_ref(el, 0) || type_is_affine(el) || el->varsize ||
					   el->kind == TY_OPAQUE || el->kind == TY_GENERIC)) {
		error_at(callee->nsp, "filter copies the elements it keeps, so they are plain "
			 "values: %s holds a reference or a resource", tys(el));
		return t_error;
	}
	struct type k = *t;
	k.sub = ARR_CAP;
	return type_intern(&k);
}

/* o.map() { it * 2 } (docs/concept.md): Some of what the block makes of
 * the value, or None; the block is expanded in place, as a match would
 * be written. Option<U>, U the block's type (or the Option's the use
 * wants). */
static struct type *option_map(struct tc *c, struct node *x, struct type *t, struct type *want)
{
	struct node *callee = x->a, *tb = x->b;
	struct type *el = t->a;
	struct type *uw = want && want->kind == TY_OPTION ? want->a : NULL;
	if (x->n || !tb) {
		error_at(x->n ? x->list[0]->sp : callee->nsp, "map takes a block that makes the new "
			 "value from the old, as in o.map() { it * 2 }");
		args_loose(c, x);
		return t_error;
	}
	struct type *u;
	if (tb->op == TOK_KW_FN) {   /* fn(x: T) -> U { … }: typed by itself */
		struct type *ft = expr(c, tb, NULL);
		if (ft->kind != TY_FN || ft->n != 1) {
			if (ft->kind != TY_ERROR)
				error_at(tb->sp, "map's fn takes the value, one parameter of type %s",
					 tys(el));
			return t_error;
		}
		coerce(c, tb, ft, t_fn(&el, 1, ft->a, 0));
		u = ft->a;
	} else {
		if (tb->n > 1) {
			error_at(tb->sp, "the block takes %u parameters but map passes 1", tb->n);
			return t_error;
		}
		for (uint32_t i = 0; i < tb->n; i++) {
			tb->list[i]->ty = el;
			if (tb->list[i]->decl)
				tb->list[i]->decl->ty = el;
		}
		u = block(c, tb->a, uw);
		tb->ty = t_fn(&el, 1, u, 0);
	}
	if (u->kind == TY_ERROR)
		return t_error;
	if (u->kind == TY_INTLIT || u->kind == TY_NEVER || u->kind == TY_UNIT) {
		error_at(tb->sp, "map makes an Option of the block's value, and %s; give the block "
			 "a value of a written type, as in o.map() { it as u32 }",
			 u->kind == TY_INTLIT ? "an integer literal has no width"
			 : u->kind == TY_NEVER ? "this block never ends"
					       : "this block's value is ()");
		return t_error;
	}
	return t_option(u);
}

/* (a..b).rev(), (a..b).step_by(k) (docs/concept.md): a range a for loop
 * counts over backwards, or k apart; still the range's type. */
static struct type *range_method(struct tc *c, struct node *x, struct type *t)
{
	struct node *callee = x->a;
	const char *m = callee->name;
	if (!strcmp(m, "rev")) {
		argc_is(x, 0, m);
		return t;
	}
	if (!strcmp(m, "step_by")) {
		if (!argc_is(x, 1, m)) {
			args_loose(c, x);
			return t_error;
		}
		int down, hi, n;
		struct node *step;
		if (for_range(x, &down, &hi, &step, &n) && n > 1)
			error_at(callee->nsp, "a range takes one step_by; multiply the steps instead");
		struct type *e = t->a && t->a->kind == TY_INT ? t->a : t_usize;
		expect(c, x->list[0], e);
		int64_t v;
		struct decl *sym = NULL;
		if (const_int(c, x->list[0], &v, &sym) == 0 && v <= 0)
			error_at(x->list[0]->sp, "step_by takes a step above 0, not %lld", (long long)v);
		return t;
	}
	error_at(callee->nsp, "%s has no method '%s' (a range has rev and step_by)", tys(t), m);
	args_loose(c, x);
	return t_error;
}

static struct type *method(struct tc *c, struct node *x, struct type *want)
{
	struct node *callee = x->a, *recv = callee->a;
	const char *m = callee->name;
	const char *unit = unit_of(m);
	int im = int_method_of(m);

	/* a.min(b) is the integer method; 5.min() the unit minutes. */
	if (unit && im && x->n)
		unit = NULL;
	if (unit && x->n && (recv->kind == N_DECIMAL || recv->kind == N_INT)) {
		error_at(callee->nsp, "'%s' makes a %s from a number and takes no arguments, as in "
			 "5.%s()", m, unit, m);
		args_loose(c, x);
		return t_error;
	}
	/* 500.ms(), 3.3.v(): the only way to make a unit. */
	if (unit && recv->kind == N_DECIMAL) {
		recv->ty = t_error;
		argc_is(x, 0, m);
		return t_unitq(unit);
	}
	/* 2.0.sqrt() takes the float type its use wants */
	int fm = float_method_of(m);
	struct type *rt = expr(c, recv, fm && is_decimal_lit(recv) && want && want->kind == TY_FLOAT
			       ? want : NULL);
	struct type *t = strip_refs(rt);

	if (t->kind == TY_OPAQUE && t->decl && t->decl->kind == DK_PROGRAM)
		return program_method(c, x, t);
	if (t->kind == TY_OPAQUE && t->decl && t->decl->kind == DK_SHADER)
		return shader_method(c, x, t);
	struct decl *shd = shader_of_rep(t);
	if (shd)   /* the second pass: the engine's struct stands for the handle */
		return shader_glue_call(c, x, shd, want);
	/* a stage name the resolver left for a shader's handle (resolve.c):
	 * on any other receiver it names nothing */
	if (!strcmp(m, "dispatch") || !strcmp(m, "draw") || !strcmp(m, "draw_indexed"))
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_IDENT && !x->list[i]->decl &&
			    strcmp(x->list[i]->name, "_"))
				error_at(x->list[i]->sp, "'%s' is not defined", x->list[i]->name);
	if (t->kind == TY_SIMD)
		return simd_method(c, x, t, want);
	switch (t->kind) {
	case TY_INT: case TY_INTLIT:
		if (unit) {
			if (t->kind == TY_INT && (t->flags & (INT_ENDIAN | INT_VAR)))
				break;
			if (x->n) {
				error_at(callee->nsp, "'%s' makes a %s from a number and takes no "
					 "arguments, as in n.%s()", m, unit, m);
				args_loose(c, x);
				return t_error;
			}
			return t_unitq(unit);
		}
		if (im)
			return int_method_check(c, x, t, im, want);
		if (!strcmp(m, "try_into")) {
			argc_is(x, 0, m);
			if (want && want->kind == TY_OPTION && is_int(want->a))
				return want;
			return t_option(t_error);
		}
		break;
	case TY_FUTURE:
		if (!strcmp(m, "block")) {
			if (c->is_async)
				error_at(callee->nsp, "'.block()' spins in place; in an async fn write "
					 "'await' instead");
			argc_is(x, 0, m);
			return t->a;
		}
		break;
	case TY_HANDLE:
		if (!strcmp(m, "cancel")) {
			argc_is(x, 0, m);
			return t_unit;
		}
		error_at(callee->nsp, "%s has no method '%s' (it has cancel)", tys(t), m);
		args_loose(c, x);
		return t_error;
	case TY_PTR:   /* all Gyr does with a raw pointer but pass it on (docs/cabi.md §2) */
		if (!strcmp(m, "is_null")) {
			argc_is(x, 0, m);
			return t_bool;
		}
		break;
	case TY_OPTION:
		if (!strcmp(m, "unwrap") || !strcmp(m, "expect"))
			return unwrap(c, x, t);
		if (!strcmp(m, "is_some") || !strcmp(m, "is_none")) {
			argc_is(x, 0, m);
			return t_bool;
		}
		if (!strcmp(m, "unwrap_or") && argc_is(x, 1, m)) {
			expect(c, x->list[0], t->a);
			return t->a;
		}
		if (!strcmp(m, "map"))
			return option_map(c, x, t, want);
		if (!strcmp(m, "ok_or") && argc_is(x, 1, m))
			return t_result(t->a, expr(c, x->list[0], want && want->kind == TY_RESULT
						   ? want->b : NULL));
		break;
	case TY_RESULT:
		if (!strcmp(m, "unwrap") || !strcmp(m, "expect"))
			return unwrap(c, x, t);
		if (!strcmp(m, "is_ok") || !strcmp(m, "is_err")) {
			argc_is(x, 0, m);
			return t_bool;
		}
		if (!strcmp(m, "ok") && argc_is(x, 0, m))
			return t_option(t->a);
		if (!strcmp(m, "err") && argc_is(x, 0, m))
			return t_option(t->b);
		if (!strcmp(m, "unwrap_or") && argc_is(x, 1, m)) {
			expect(c, x->list[0], t->a);
			return t->a;
		}
		if (!strcmp(m, "or_else"))
			return or_else(c, x, rt, t);
		if (type_is_busy(t->b) && !strcmp(m, "cancel")) {
			error_at(callee->nsp, "%s has no method 'cancel'; the handle of a spawn is its "
				 "Ok value: match it first", tys(t));
			args_loose(c, x);
			return t_error;
		}
		break;
	case TY_ARRAY:
		if (is_seq(t))
			return seq_method(c, x, rt, t);
		if (!strcmp(m, "len") && argc_is(x, 0, m))
			return t_usize;
		if (!strcmp(m, "is_empty") && argc_is(x, 0, m))
			return t_bool;
		if (!strcmp(m, "try_reserve") && (t->sub == ARR_GROW || t->sub == ARR_SHRINK)) {
			if (rt->kind != TY_REF)
				check_writable(c, recv, "reserve");
			else if (!(rt->sub & REF_MUT))
				error_at(recv->sp, "cannot reserve through a & reference; it needs &mut");
			if (argc_is(x, 1, m))
				expect(c, x->list[0], t_usize);
			return t_bool;
		}
		if (!strcmp(m, "push") || !strcmp(m, "pop") || !strcmp(m, "clear")) {
			int push = m[1] == 'u', pop = m[1] == 'o';
			if (t->sub == ARR_FIXED || t->sub == ARR_FROZEN) {
				error_at(callee->nsp, "cannot %s: the length of %s is fixed", m, tys(t));
				args_loose(c, x);
				return t_error;
			}
			if (!push && t->sub == ARR_GROW) {
				error_at(callee->nsp, "cannot %s a grow-only array %s; use [T; >..<]", m,
					 tys(t));
				return t_error;
			}
			if (rt->kind == TY_REF) {  /* through the reference */
				if (!(rt->sub & REF_MUT))
					error_at(recv->sp, "cannot write through a & reference; it needs &mut");
			} else {
				check_writable(c, recv, "modify");
			}
			if (push) {
				if (argc_is(x, 1, m))
					expect(c, x->list[0], t->a);
				return t->sub == ARR_CAP ? t_option(t_unit) : t_unit;
			}
			argc_is(x, 0, m);
			return pop ? t_option(t->a) : t_unit;
		}
		if (!strcmp(m, "extend"))
			return extend_method(c, x, recv, rt, t);
		if (!strcmp(m, "as_str") && argc_is(x, 0, m))
			return t_opaque("Str", NULL, 0);
		if (!strcmp(m, "to_bytes"))
			return to_bytes(c, x, t);
		if (!strcmp(m, "filter"))
			return filter_method(c, x, t);
		if (!strcmp(m, "as")) {  /* bytes.as(T), run by comptime (comptime.c) */
			args_loose(c, x);
			return t_error;
		}
		error_at(callee->nsp, "%s has no method '%s' (an array has len, is_empty, filter, "
			 "as_str and to_bytes%s; loop over one with for x in xs or for i, x in xs)",
			 tys(t), m, t->sub == ARR_FIXED || t->sub == ARR_FROZEN ? ""
			 : ", push, pop, clear and extend");
		args_loose(c, x);
		return t_error;
	case TY_RANGE:
		return range_method(c, x, t);
	case TY_OPAQUE:
		if (is_pool(t)) {
			if (!strcmp(m, "to_bytes"))
				return to_bytes(c, x, t);
			if (!strcmp(m, "push") && argc_is(x, 1, m)) {
				/* The link to the slot it filled names the pool: the
				 * receiver is a static (docs/bytes.md §5.1). */
				expect(c, x->list[0], t->list[0]);
				struct node *r = recv;
				while (r && r->kind == N_PAREN)
					r = r->a;
				struct decl *pd = r && (r->kind == N_IDENT || r->kind == N_MEMBER) ? r->decl
					: NULL;
				if (!pd || pd->kind != DK_STATIC) {
					error_at(recv->sp, "push gives a link that names its pool, so the "
						 "pool must be a static");
					return t_error;
				}
				if (pd->node && pd->node->d && strcmp(pd->node->d->name, "ram")) {
					error_at(recv->sp, "cannot push into a pool in %s; a Pool that "
						 "grows lives in ram", pd->node->d->name);
					return t_error;
				}
				/* a generational link: slot and generation (§5.2) */
				struct type k = *t_ref(t->list[0], 0, NULL,
						       t_uint_bits(pool_gen(t) ? 16 : pool_len_size(t) * 8));
				k.flags = REF_POOL | (pool_gen(t) ? REF_GEN : 0);
				k.decl = pd;
				return type_intern(&k);
			}
			if (!strcmp(m, "free") && argc_is(x, 1, m))
				return pool_free(c, x, recv, t);
			error_at(callee->nsp, "%s has no method '%s' in Phase 1 (it has push, len, "
				 "indexing%s and to_bytes)", tys(t), m, pool_gen(t) ? ", free" : "");
			args_loose(c, x);
			return t_error;
		}
		if (t->n && !strcmp(t->name, "Atomic")) {
			if (!strcmp(m, "load") && argc_is(x, 0, m))
				return t->list[0];
			if (!strcmp(m, "wait")) {  /* the leaf wait (docs/async.md §9) */
				argc_is(x, 0, m);
				if (t->list[0] != t_bool) {
					error_at(callee->nsp, "'wait' waits on an Atomic<bool> flag, not %s",
						 tys(t));
					return t_error;
				}
				return t_wrap(TY_FUTURE, t_unit);
			}
			if ((!strcmp(m, "store") || !strcmp(m, "add") || !strcmp(m, "sub") ||
			     !strcmp(m, "or") || !strcmp(m, "and")) && argc_is(x, 1, m)) {
				expect(c, x->list[0], t->list[0]);
				return t_unit;
			}
			if (!strcmp(m, "swap") && argc_is(x, 1, m)) {  /* doc.pdf: changed.swap(false) */
				expect(c, x->list[0], t->list[0]);
				return t->list[0];
			}
			error_at(callee->nsp, "%s has no method '%s' (it has load, store, add, sub, or, "
				 "and, swap and, on Atomic<bool>, wait)", tys(t), m);
			args_loose(c, x);
			return t_error;
		}
		if (t->n && !strcmp(t->name, "Critical")) {  /* docs/exec.md §12 */
			if (!strcmp(m, "get") && argc_is(x, 0, m))
				return t->list[0];
			if (!strcmp(m, "set") && argc_is(x, 1, m)) {
				expect(c, x->list[0], t->list[0]);
				return t_unit;
			}
			if (strcmp(m, "get") && strcmp(m, "set"))
				error_at(callee->nsp, "%s has no method '%s' (it has get and set)", tys(t), m);
			args_loose(c, x);
			return t_error;
		}
		if (t->n)
			break;
		args_loose(c, x);
		return t_error;
	case TY_STRUCT: case TY_ENUM: {
		struct decl *fd = find_method(c, t, m);
		if (fd && fn_has_attr(fd->node, ATTR_FORMAT)) {
			struct type *wt;
			if (!format_tail(c, fd, &wt))
				return log_call(c, x, fd);
			if (!format_call(c, x, fd, 1))
				return t_error;
		}
		if (fd && reflect_template(fd)) {   /* f(&x, …): its copy is no method to find */
			struct type *p0 = decl_type(c, fd)->list[0];
			if (p0->kind == TY_REF && rt->kind != TY_REF) {
				struct node *b = synth(c, N_UNARY, recv->sp);
				b->op = TOK_AMP;
				b->flags = p0->sub & REF_MUT ? NF_MUT : 0;
				b->a = recv;
				recv = b;
			}
			struct node **l = arena_alloc(&c->p->a, (x->n + 1) * sizeof *l);
			l[0] = recv;
			if (x->n)
				memcpy(l + 1, x->list, x->n * sizeof *l);
			x->list = l;
			x->n++;
			callee->kind = N_IDENT;
			callee->a = NULL;
			callee->decl = fd;
			return apply(c, x, fd, decl_type(c, fd), NULL, want);
		}
		if (fd) {
			struct type *ft = decl_type(c, fd);
			if (rt->kind != TY_REF && ft->kind == TY_FN && ft->n && ft->list[0]->kind == TY_REF &&
			    !payload_borrow(recv, rt, recv->sp)) {  /* the receiver borrowed */
				args_loose(c, x);
				return t_error;
			}
			return apply(c, x, fd, ft, recv, want);
		}
		if (!strcmp(m, "to_bytes"))
			return to_bytes(c, x, t);
		if (!strcmp(m, "leak") && type_is_affine(t)) {
			argc_is(x, 0, m);
			callee->op = 1;
			return t_unit;
		}
		error_at(callee->nsp, "%s has no method '%s'", tys(t), m);
		args_loose(c, x);
		return t_error;
	}
	case TY_UNITQ:
		/* d.spin(): busy-waits d (docs/ir.md §4, docs/avr.md §6.8). */
		if (!strcmp(m, "spin") && t->name && !strcmp(t->name, "Duration")) {
			argc_is(x, 0, m);
			return t_unit;
		}
		break;
	case TY_GENERIC: {
		/* R: UartRx: the trait's signature, with self a reference to R;
		 * each instance calls the method of its own type (static
		 * dispatch, docs/bytes.md §6.1). */
		struct node *b = t->decl->node ? t->decl->node->a : NULL;
		struct decl *td = b && b->decl && b->decl->kind == DK_TRAIT ? b->decl : NULL;
		struct node *tm = NULL;
		for (uint32_t i = 0; td && i < td->node->n; i++)
			if (td->node->list[i]->kind == N_FN && td->node->list[i]->name == m)
				tm = td->node->list[i];
		struct type *ft = tm ? tm->ty : NULL;
		if (!ft || ft->kind != TY_FN || !ft->n || !tm->n ||
		    !(tm->list[0]->flags & NF_SELF)) {
			if (td)
				error_at(callee->nsp, "'%s' is bounded by %s, which has no method '%s' "
					 "taking self", t->decl->name, td->name, m);
			else
				error_at(callee->nsp, "'%s' has no bound that gives it a method '%s'; "
					 "bound it by a trait, as in <%s: Trait>", t->decl->name, m,
					 t->decl->name);
			args_loose(c, x);
			return t_error;
		}
		struct type *ps[MAX_ARGS];
		uint32_t n = ft->n < MAX_ARGS ? ft->n : MAX_ARGS;
		memcpy(ps, ft->list, n * sizeof *ps);
		uint32_t sf = tm->list[0]->flags;
		ps[0] = sf & NF_REF ? t_ref(t, (sf & NF_MUT) != 0, NULL, NULL) : t;
		return apply(c, x, NULL, t_fn(ps, n, ft->a, (ft->sub & FN_ASYNC) != 0), recv, want);
	}
	case TY_BOOL: case TY_UNIT:
		break;
	case TY_FLOAT:
		if (fm)
			return float_method_check(c, x, t, fm);
		error_at(callee->nsp, "%s has no method '%s' (a float has sqrt, abs, floor, ceil, "
			 "round, trunc, min and max)", tys(t), m);
		args_loose(c, x);
		return t_error;
	case TY_TUPLE: case TY_BITS:   /* values without methods */
		break;
	default:   /* a type function's value (Pool.new()), checked where it goes */
		args_loose(c, x);
		return t_error;
	}
	error_at(callee->nsp, "%s has no method '%s'", tys(t), m);
	args_loose(c, x);
	return t_error;
}

/* ---- calls --------------------------------------------------------------- */

int type_has_generic(const struct type *t)
{
	if (!t)
		return 0;
	if (t->kind == TY_GENERIC)
		return 1;
	if (t->kind == TY_ARRAY && t->node)  /* sized by a value generic */
		return 1;
	if (type_has_generic(t->a) || type_has_generic(t->b))
		return 1;
	for (uint32_t i = 0; i < t->n; i++)
		if (type_has_generic(t->list[i]))
			return 1;
	return 0;
}

/* [T; N] against an array of a known length: N is that length. Against
 * one sized by a value generic of the caller's own, [T; ..M] where the
 * caller has <M: usize>, N is M (as an explicit f<M> would give it), so
 * that a generic function passes its array on without spelling out <M>. */
static void unify_len(const struct type *p, const struct type *a, const struct node *gens,
		      struct type **out)
{
	const struct node *x = p->node;
	while (x && x->kind == N_PAREN)
		x = x->a;
	if (!x || x->kind != N_IDENT || p->sub != a->sub)
		return;
	struct type *v = NULL;
	if (!a->node && !a->decl) {
		v = t_value(a->len);
	} else if (a->node) {
		const struct node *y = a->node;
		while (y && y->kind == N_PAREN)
			y = y->a;
		if (!y || y->kind != N_IDENT || !y->decl || y->decl->kind != DK_GENERIC)
			return;
		v = t_generic_of(y->decl);
	} else {
		return;
	}
	for (uint32_t i = 0; i < gens->n; i++)
		if (gens->list[i]->decl == x->decl && !out[i])
			out[i] = v;
}

void type_unify(const struct type *p, struct type *a, const struct node *gens, struct type **out)
{
	if (!p || !a || a->kind == TY_ERROR)
		return;
	if (p->kind == TY_GENERIC) {
		for (uint32_t i = 0; i < gens->n; i++)
			if (gens->list[i]->decl == p->decl) {
				if (!out[i] && a->kind != TY_INTLIT && a->kind != TY_NEVER)
					out[i] = a;
				return;
			}
		return;
	}
	if (p->kind == TY_REF && a->kind != TY_REF) {  /* transparent */
		type_unify(p->a, a, gens, out);
		return;
	}
	if (p->kind == TY_ARRAY && a->kind == TY_ARRAY) {
		unify_len(p, a, gens, out);
		type_unify(p->a, a->a, gens, out);
		return;
	}
	if (p->kind != a->kind)
		return;
	type_unify(p->a, a->a, gens, out);
	type_unify(p->b, a->b, gens, out);
	for (uint32_t i = 0; i < p->n && i < a->n; i++)
		type_unify(p->list[i], a->list[i], gens, out);
}

static const struct decl *named_callee(const struct node *x)
{
	const struct decl *d = x->a->kind == N_IDENT || x->a->kind == N_MEMBER ? x->a->decl : NULL;
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	return d;
}

/* Expressions that already have a type can settle a sibling's context.
 * Check each expression once: expr can rewrite calls and allocate copies
 * of reflective functions. This order has no effect on evaluation order. */
static int inference_order(const struct node *x)
{
	while (x && (x->kind == N_PAREN || x->kind == N_UNARY))
		x = x->a;
	if (!x)
		return 0;
	switch (x->kind) {
	case N_IDENT:
		return x->decl && x->decl->kind == DK_BUILTIN && !strcmp(x->name, "None") ? 2 : 0;
	case N_DECIMAL: case N_UNDEFINED:
		return 2;
	case N_ARRAY:
		return x->n ? 1 : 2;
	case N_CALL: {
		const struct decl *d = named_callee(x);
		if (x->a->kind == N_INST || (d && d->kind == DK_FN && d->node && !d->node->a))
			return 0;
		return x->n ? 1 : 2;
	}
	case N_STRUCT_LIT: case N_ARRAY_REPEAT: case N_TUPLE: case N_IF: case N_MATCH:
	case N_TRY: case N_BLOCK:
		return 1;
	default:
		return 0;
	}
}

/* An incomplete type like Option<error> must never be supplied to a
 * constructor as its destination. It would suppress inference inside. */
static int incomplete_hint(const struct type *t)
{
	if (!t)
		return 0;
	if (t->kind == TY_ERROR || t->kind == TY_INTLIT || t->kind == TY_NEVER ||
	    (t->kind == TY_ARRAY && t->node))
		return 1;
	if (incomplete_hint(t->a) || incomplete_hint(t->b))
		return 1;
	for (uint32_t i = 0; i < t->n; i++)
		if (incomplete_hint(t->list[i]))
			return 1;
	return 0;
}

struct inference {
	struct type *args[GENERICS_MAX];
	struct node *from[GENERICS_MAX];
};

/* Expected results provide hints, without taking precedence over the
 * actual argument types. A fixed array literal can also supply N while
 * another argument or the result provides T. */
static void infer_argument(struct tc *c, struct type **hints, const struct node *gens,
			   struct type *pattern, struct node *arg, struct type **done,
			   struct type *result, struct type *want, int contextual)
{
	if (!*done) {
		struct type *hint = NULL;
		if (contextual) {
			struct type *args[GENERICS_MAX];
			memcpy(args, hints, sizeof args);
			if (result && want)
				type_unify(result, want, gens, args);
			if (pattern->kind == TY_ARRAY && pattern->node && pattern->sub == ARR_FIXED &&
			    arg->kind == N_ARRAY)
				unify_len(pattern, t_array(t_error, ARR_FIXED, arg->n, NULL), gens, args);
			hint = subst(pattern, gens, args, gens->n);
			if (incomplete_hint(hint))
				hint = NULL;
		}
		*done = expr(c, arg, hint);
	}
	type_unify(pattern, *done, gens, hints);
}

static void inference_note(const struct inference *in, const struct node *gens,
			   struct type *pattern, struct type *actual)
{
	struct type *conflict[GENERICS_MAX] = {0};
	type_unify(pattern, actual, gens, conflict);
	for (uint32_t i = 0; i < gens->n; i++)
		if (in->from[i] && conflict[i] && !ty_match(in->args[i], conflict[i])) {
			note_at(in->from[i]->sp, "this argument fixed '%s' as %s",
				gens->list[i]->name, tys(in->args[i]));
			return;
		}
}

/* The implicit `it` of a block whose function passes n != 1 values: the
 * block takes no parameter, and a use of `it` in it is an error. */
static void drop_it(struct node *tb, uint32_t n)
{
	struct node *it = tb->list[0];
	it->op = (uint16_t)(n < 0xffff ? n : 0xffff);
	if (it->decl)
		it->decl->ty = NULL;
	tb->n = 0;
}

/* A trailing block passed for a parameter of type fn(...) -> R. */
static void trailing(struct tc *c, struct node *tb, struct type *pt)
{
	if (tb->op == TOK_KW_FN) {   /* fn(x: T) -> R { … }: typed by itself */
		struct type *t = expr(c, tb, NULL);
		if (pt)
			coerce(c, tb, t, pt);
		return;
	}
	struct type *fnt = pt && pt->kind == TY_FN ? pt : NULL;
	if (pt && !fnt && pt->kind != TY_ERROR)
		error_at(tb->sp, "a block was given where %s is expected", tys(pt));
	if (fnt && fnt->n != 1 && tb->n == 1 && (tb->list[0]->flags & NF_IMPLICIT))
		drop_it(tb, fnt->n);
	if (fnt && tb->n && tb->n != fnt->n)
		error_at(tb->sp, "the block takes %u parameter%s but the function passes %u",
			 tb->n, tb->n == 1 ? "" : "s", fnt->n);
	for (uint32_t i = 0; i < tb->n; i++) {
		struct node *prm = tb->list[i];
		struct type *t = fnt && i < fnt->n ? fnt->list[i] : t_error;
		prm->ty = t;
		if (prm->decl)
			prm->decl->ty = t;
	}
	tb->ty = fnt ? fnt : t_error;
	block(c, tb->a, fnt ? fnt->a : NULL);
}


/* A generic bounded by a trait, given a struct or enum: the type has a
 * method for each of the trait's methods without a default (static
 * dispatch: a type implements a trait by having its methods). */
/* std.collections.map's Key: a bound the map's functions put on K, met by
 * the types the map hashes (an integer of a fixed width, a bool, &[u8],
 * or a flat composite of integers and bools), which have no methods of
 * their own to implement a trait with (docs/stdlib.md, std.collections). */
static int map_key_trait(const struct decl *td)
{
	return td->name && !strcmp(td->name, "Key") && td->mod && td->mod->std &&
	       (!strcmp(td->mod->name, "collections.map") ||
		!strcmp(td->mod->name, "std.collections.map"));
}

static int map_int_key(const struct type *t)
{
	if (t->kind == TY_BOOL)
		return 1;
	return t->kind == TY_INT && t->bits && t->bits <= 64 &&
	       !(t->flags & (INT_ENDIAN | INT_VAR | INT_FIXED));
}

/* A composite key: a struct, a tuple, a fixed array [T; N] or a fixed-mode
 * enum (an Option, a Result) whose fields, elements or payloads are
 * integers, bools or such composites, at most
 * MAP_KEY_MAX_LEAVES scalars in all (the lowering hashes and compares them
 * one by one, never the padding). NULL when t may be one, else the part
 * of it that may not. A generic part is checked again where it is lowered. */
#define MAP_KEY_MAX_LEAVES 64
#define MAP_KEY_MAX_DEPTH 16
static const struct type *map_key_part(const struct type *t, int depth, uint32_t *leaves)
{
	if (t->kind == TY_BITS && t->a)
		t = t->a;
	if (t->kind == TY_GENERIC || t->kind == TY_ERROR)
		return NULL;
	if (depth > MAP_KEY_MAX_DEPTH)
		return t;
	if (map_int_key(t)) {
		++*leaves;
		return NULL;
	}
	if (t->kind == TY_ARRAY && t->sub == ARR_FIXED && t->a && !t->node && !t->decl) {
		uint32_t before = *leaves;
		const struct type *bad = map_key_part(t->a, depth + 1, leaves);
		if (bad)
			return bad;
		uint64_t all = (uint64_t)(*leaves - before) * t->len;   /* clamped past the cap */
		*leaves = before + (all > MAP_KEY_MAX_LEAVES ? MAP_KEY_MAX_LEAVES + 1 : (uint32_t)all);
		return NULL;
	}
	if (t->kind == TY_TUPLE && !t->decl && !t->name) {
		for (uint32_t i = 0; i < t->n; i++) {
			const struct type *bad = map_key_part(t->list[i], depth + 1, leaves);
			if (bad)
				return bad;
		}
		return NULL;
	}
	if (t->kind == TY_STRUCT) {
		struct node *s = struct_node(t);
		if (!s || s->kind != N_STRUCT)
			return t;
		for (uint32_t i = 0; i < s->n; i++) {
			if (s->list[i]->kind != N_FIELD)
				continue;
			const struct type *bad = map_key_part(field_type((struct type *)t, s->list[i]),
							      depth + 1, leaves);
			if (bad)
				return bad;
		}
		return NULL;
	}
	/* A fixed-mode enum, an Option or a Result: its tag and the active
	 * variant's payload (the lowering switches on the tag), so the tag and
	 * the largest variant count towards the cap. A unit payload holds
	 * nothing. (The variable mode E.. has no size of its own: it is no
	 * generic argument and no field, so it never gets here.) */
	if ((t->kind == TY_ENUM && !is_varenum(t)) || t->kind == TY_OPTION ||
	    t->kind == TY_RESULT) {
		struct node *e = t->kind == TY_ENUM ? struct_node(t) : NULL;
		if (t->kind == TY_ENUM && (!e || e->kind != N_ENUM))
			return t;
		uint32_t nv = e ? e->n : 2, most = 0;
		for (uint32_t v = 0; v < nv; v++) {
			uint32_t np = e ? e->list[v]->n : t->kind == TY_OPTION ? v : 1;
			uint32_t n = 0;
			for (uint32_t k = 0; k < np; k++) {
				const struct type *pt = e ? field_type((struct type *)t, e->list[v]->list[k])
						    : t->kind == TY_OPTION || !v ? t->a : t->b;
				if (pt && pt->kind == TY_UNIT)
					continue;
				const struct type *bad = map_key_part(pt, depth + 1, &n);
				if (bad)
					return bad;
				if (n > MAP_KEY_MAX_LEAVES)
					break;
			}
			if (n > most)
				most = n;
		}
		*leaves += 1 + most;
		return NULL;
	}
	return t;
}

/* Reports why a cannot be a map's key: 0 when it can be one. */
static int map_key_error(span sp, const struct type *a)
{
	if (map_int_key(a))
		return 0;
	if (a->kind == TY_REF && !a->b && a->a && a->a->kind == TY_ARRAY &&
	    a->a->sub == ARR_FROZEN && a->a->a && a->a->a->kind == TY_INT &&
	    a->a->a->bits == 8 && !(a->a->a->flags & INT_SIGNED))
		return 0;
	uint32_t leaves = 0;
	const struct type *bad = map_key_part(a, 0, &leaves);
	if (!bad && leaves <= MAP_KEY_MAX_LEAVES)
		return 0;
	if (bad == a)
		error_at(sp, "%s cannot be a map's key: a key is an integer, a bool, a byte string "
			 "(&[u8]), or a struct, tuple, fixed array or fixed-mode enum of integers and "
			 "bools (docs/stdlib.md)", tys(a));
	else if (bad)
		error_at(sp, "%s cannot be a map's key: it holds a %s, and a struct, tuple, array or "
			 "enum key holds only integers, bools and such structs, tuples, arrays and "
			 "enums (no references, slices or floats; docs/stdlib.md)", tys(a), tys(bad));
	else
		error_at(sp, "%s cannot be a map's key: it holds more than MAP_KEY_MAX_LEAVES (%d) "
			 "integers and bools", tys(a), MAP_KEY_MAX_LEAVES);
	return 1;
}

static void bound_met(struct tc *c, struct node *x, struct node *g, struct type *a)
{
	struct node *b = g->a;
	struct decl *td = b && b->decl && b->decl->kind == DK_TRAIT ? b->decl : NULL;
	struct type *t = strip_refs(a);
	if (td && map_key_trait(td) && a && a->kind != TY_ERROR && a->kind != TY_GENERIC &&
	    map_key_error(x->sp, a))
		return;
	if (!td || !t || (t->kind != TY_STRUCT && t->kind != TY_ENUM))
		return;
	for (uint32_t i = 0; i < td->node->n; i++) {
		struct node *m = td->node->list[i];
		if (m->kind != N_FN || m->c || !m->name)
			continue;
		if (!find_method(c, t, m->name)) {
			error_at(x->sp, "%s does not implement %s, which '%s' needs: it has no method "
				 "'%s'", tys(t), td->name, g->name, m->name);
			return;
		}
	}
}

/* The name x of a #[reflect] fn becomes that of its copy fd. */
static struct type *to_instance(struct node *x, struct decl *fd)
{
	/* Keep the spelling and span of the source name for editor queries. */
	struct node *base = x->kind == N_INST ? x->a : x;
	x->name = base->name;
	x->sp = base->nsp.end > base->nsp.start ? base->nsp : base->sp;
	x->kind = N_IDENT;
	x->decl = fd;
	x->a = NULL;
	x->list = NULL;
	x->n = 0;
	return x->ty = fd->ty;
}

/* Checks a call of a function of type ft (fd: its decl, for parameter
 * names and generics; recv: the receiver of a method call, passed as
 * the first argument). */
static struct type *apply(struct tc *c, struct node *x, struct decl *fd, struct type *ft,
			  struct node *recv, struct type *want)
{
	struct node *fnode = fd && fd->node && fd->node->kind == N_FN ? fd->node : NULL;
	const char *what = fd ? fd->name : "the function";
	struct node *slot[MAX_ARGS] = {0};
	struct type *done[MAX_ARGS] = {0};
	uint32_t np = ft->n < MAX_ARGS ? ft->n : MAX_ARGS, pos = 0, given = 0;
	int bad = 0, before = diag_error_count();
	struct node *gnamed[GENERICS_MAX] = {0};  /* value generics given by name: max = 32 */

	if (recv) {
		slot[0] = recv;
		done[0] = recv->ty;
		pos = 1;
		given++;
	}
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i];
		given++;
		if (a->kind == N_NAMED_ARG) {
			uint32_t k = np;
			for (uint32_t j = 0; fnode && j < np; j++)
				if (fnode->list[j]->name == a->name)
					k = j;
			int gi = -1;
			for (uint32_t j = 0; k == np && fnode && fnode->a && j < fnode->a->n && j < GENERICS_MAX; j++)
				if (fnode->a->list[j]->name == a->name &&
				    value_generic(fnode->a->list[j]->decl))
					gi = (int)j;
			if (gi >= 0 && !gnamed[gi]) {
				gnamed[gi] = a;
				given--;
				continue;
			}
			if (k == np) {
				error_at(a->sp, "%s has no parameter '%s'", what, a->name);
				expr(c, a->a, NULL);
				bad = 1;
			} else if (slot[k]) {
				error_at(a->sp, "parameter '%s' is given twice", a->name);
				bad = 1;
			} else {
				slot[k] = a->a;
			}
			continue;
		}
		while (pos < np && slot[pos])
			pos++;
		if (pos < np)
			slot[pos++] = a;
		else
			bad = 2;
	}
	if (x->b) {
		given++;
		if (np && !slot[np - 1])
			slot[np - 1] = x->b;
		else
			bad = 2;
	}
	/* A parameter left out takes its default (docs/exec.md §2): the call
	 * gets the argument `name = default`, so every later pass sees it as
	 * if it were written there. */
	for (uint32_t j = 0; !bad && fnode && j < np && j < fnode->n; j++) {
		struct node *prm = fnode->list[j];
		if (slot[j] || !prm->b || prm->kind != N_PARAM)
			continue;
		struct node *na = arena_alloc(&c->p->a, sizeof *na);
		na->kind = N_NAMED_ARG;
		na->sp = x->sp;
		na->name = prm->name;
		na->nsp = x->sp;
		na->a = prm->b;
		struct node **nl = arena_alloc(&c->p->a, (x->n + 1) * sizeof *nl);
		if (x->n)
			memcpy(nl, x->list, x->n * sizeof *nl);
		nl[x->n] = na;
		x->list = nl;
		x->n++;
		slot[j] = prm->b;
		if (prm->b->ty)   /* checked already (here or at the declaration) */
			done[j] = j < ft->n ? ft->list[j] : prm->b->ty;
		given++;
	}
	if (bad || given != np) {
		uint32_t need = np - (recv ? 1 : 0), got = given - (recv ? 1 : 0);
		if (bad == 1) {
			/* reported above; check what was given and stop */
		} else if (bad == 2 || got > need) {
			error_at(x->sp, "%s takes %u argument%s but %u %s given", what, need,
				 need == 1 ? "" : "s", got, got == 1 ? "was" : "were");
		} else {
			for (uint32_t j = 0; j < np; j++)
				if (!slot[j]) {
					if (fnode)
						error_at(x->sp, "missing argument '%s' in the call of %s",
							 fnode->list[j]->name, what);
					else
						error_at(x->sp, "%s takes %u argument%s but %u %s given", what,
							 need, need == 1 ? "" : "s", got, got == 1 ? "was" : "were");
					break;
				}
		}
		for (uint32_t j = 0; j < np; j++)
			if (slot[j] && slot[j] != recv) {
				if (slot[j]->kind == N_TRAILING)
					trailing(c, slot[j], NULL);
				else
					expr(c, slot[j], NULL);
			}
		for (uint32_t i = 0; i < x->n; i++)
			if (!x->list[i]->ty && x->list[i]->kind != N_NAMED_ARG)
				expr(c, x->list[i], NULL);
		return ft->sub & FN_ASYNC ? t_wrap(TY_FUTURE, ft->a) : ft->a;
	}

	/* Generic parameters: unify against the arguments that settle them. */
	struct type *ps[MAX_ARGS], *ret = ft->a;
	for (uint32_t j = 0; j < np; j++)
		ps[j] = ft->list[j];
	const struct node *gens = fnode ? fnode->a : NULL;
	struct inference in = {0};
	if (gens && gens->n) {
		struct type **ga = in.args;
		uint32_t ng = gens->n;
		for (uint32_t i = 0; i < ng; i++) {
			struct node *a = gnamed[i];
			int64_t v;
			if (!a)
				continue;
			expr(c, a->a, value_generic(gens->list[i]->decl));
			if (const_int(c, a->a, &v, NULL) != 0 || v < 0 || v > 0xffffff) {
				error_at(a->a->sp, "'%s' sizes a type, so it takes a constant", a->name);
				continue;
			}
			/* The named argument binds the value generic: later passes
			 * skip it (its type, a TY_VALUE, says so). */
			ga[i] = a->ty = t_value((uint32_t)v);
			in.from[i] = a;
		}
		struct type *hints[GENERICS_MAX];
		memcpy(hints, ga, sizeof hints);
		for (int order = 0; order <= 2; order++) {
			for (uint32_t j = 0; j < np; j++) {
				struct node *a = slot[j];
				if (!a || (a->kind == N_TRAILING && a->op != TOK_KW_FN) ||
				    inference_order(a) != order || !type_has_generic(ps[j]))
					continue;
				infer_argument(c, hints, gens, ps[j], a, &done[j], ret, want, order);
			}
		}
		/* Bind in parameter order, as instance selection does. A later
		 * string literal, for example, must not narrow &[u8] to &flash [u8]. */
		for (uint32_t j = 0; j < np; j++) {
			if (!done[j] || !type_has_generic(ps[j]))
				continue;
			type_unify(ps[j], done[j], gens, ga);
			for (uint32_t i = 0; i < ng; i++)
				if (ga[i] && !in.from[i])
					in.from[i] = slot[j];
		}
		if (want && type_has_generic(ret))
			type_unify(ret, want, gens, ga);
		/* An integer literal argument settles nothing; it takes the type
		 * the other arguments give. */
		for (uint32_t i = 0; i < ng; i++)
			if (!ga[i])
				ga[i] = t_error;
		for (uint32_t i = 0; i < ng; i++) {
			if (is_varenum(ga[i])) {  /* its body would index and copy it (docs/enums.md §1) */
				error_at(x->sp, "a generic parameter cannot stand for the variable mode %s: "
					 "write the function for %s", tys(ga[i]), tys(ga[i]));
				ga[i] = t_error;
			}
			bound_met(c, x, gens->list[i], ga[i]);
		}
		if (reflect_template(fd)) {
			for (uint32_t i = 0; i < ng && diag_error_count() == before; i++)
				if (ga[i]->kind == TY_ERROR)
					error_at(x->sp, "cannot tell which %s this call of %s is for: write %s<…>(…)",
						 gens->list[i]->name, what, what);
			struct decl *cp = reflect_instance(c, fd, ga, ng, x->sp);
			if (cp) {
				to_instance(x->a, cp);
				fd = cp;
				uint32_t m = 0;   /* its value generics are known: `max = 32` is no argument */
				for (uint32_t i = 0; i < x->n; i++) {
					int gen = 0;
					for (uint32_t j = 0; j < ng; j++)
						gen |= gnamed[j] == x->list[i];
					if (!gen)
						x->list[m++] = x->list[i];
				}
				x->n = m;
			}
		}
		for (uint32_t j = 0; j < np; j++)
			ps[j] = subst(ps[j], gens, ga, ng);
		ret = subst(ret, gens, ga, ng);
	}

	for (uint32_t j = 0; j < np; j++) {
		struct node *a = slot[j];
		if (a->kind == N_TRAILING && a->op != TOK_KW_FN) {
			if (fnode && (fnode->flags & NF_EXTERN))
				error_at(a->sp, "a block cannot be passed to C: %s takes a #[c_callback] fn, by "
					 "its name", what);
			trailing(c, a, ps[j]);
			continue;
		}
		if (a == recv) {
			/* Auto-borrow the receiver: x.f() for f(self: &mut T). */
			struct type *pt = ps[j];
			if (pt->kind == TY_REF && done[j]->kind != TY_REF) {
				if ((pt->sub & REF_MUT))
					check_writable(c, recv, "borrow as &mut");
				if (!ty_match(strip_refs(pt), done[j]))
					coerce(c, a, done[j], pt);
			} else if (pt->kind == TY_REF && done[j]->kind == TY_REF) {
				coerce(c, a, done[j], pt);
			} else {
				coerce(c, a, done[j], pt);
				x->a->op = 1;  /* takes the receiver by value (affine.c) */
			}
			continue;
		}
		/* A place of type T for a parameter &T is borrowed, as a receiver
		 * is (docs/exec.md §2): pcint.enable(btn) keeps btn. The call gets
		 * the `&` written out, so later passes see a borrow. */
		struct type *pt = ps[j];
		if (pt->kind == TY_REF && !(pt->sub & REF_MUT) && !done[j] &&
		    (a->kind == N_IDENT || a->kind == N_MEMBER || a->kind == N_INDEX) && a->decl != NULL &&
		    (a->decl->kind == DK_LOCAL || a->decl->kind == DK_PARAM || a->decl->kind == DK_STATIC)) {
			struct type *at = expr(c, a, NULL);
			if (at->kind != TY_REF && at->kind != TY_ERROR && ty_match(strip_refs(pt), at)) {
				struct node *b = arena_alloc(&c->p->a, sizeof *b);
				b->kind = N_UNARY;
				b->op = TOK_AMP;
				b->sp = a->sp;
				b->a = a;
				for (uint32_t i = 0; i < x->n; i++) {
					if (x->list[i] == a)
						x->list[i] = b;
					else if (x->list[i]->kind == N_NAMED_ARG && x->list[i]->a == a)
						x->list[i]->a = b;
				}
				slot[j] = a = b;
			}
		}
		if (done[j]) {
			if (!coerce(c, a, done[j], ps[j]) && gens && gens->n)
				inference_note(&in, gens, ft->list[j], done[j]);
		} else {
			expect(c, a, ps[j]);
		}
		/* A function C is handed (docs/cabi.md §6): a #[c_callback] fn, by name. */
		if (fnode && (fnode->flags & NF_EXTERN) && ps[j]->kind == TY_FN) {
			struct node *v = a;
			while (v->kind == N_PAREN && v->a)
				v = v->a;
			struct decl *d = v->kind == N_IDENT || v->kind == N_MEMBER ? v->decl : NULL;
			while (d && d->kind == DK_IMPORT && d->target)
				d = d->target;
			if (!d || d->kind != DK_FN || !d->node ||
			    (!fn_is_c_callback(d->node) && !fn_is_c_export(d->node)))
				error_at(a->sp, "argument '%s' of %s is a function C will call: only a fn "
					 "marked #[c_callback] can be passed, by its name",
					 j < fnode->n ? fnode->list[j]->name : "?", what);
		}
	}
	if (x == c->spawn_call && fnode && (ft->sub & FN_ASYNC))
		c->spawn_busy = t_busy(fd, ps, np);
	return ft->sub & FN_ASYNC ? t_wrap(TY_FUTURE, ret) : ret;
}

/* io.read, io.read_bytes and io.read_csv, which the comptime interpreter
 * runs (and restricts to the project); io.exec is parsed but refused in
 * Phase 1, wherever it appears. */
static struct type *io_call(struct tc *c, struct node *x)
{
	struct node *callee = x->a;
	const char *m = callee->name;
	struct type *str = t_opaque("Str", NULL, 0), *ret;
	callee->a->ty = t_error;
	if (!strcmp(m, "exec")) {
		error_at(x->sp, "io.exec is refused in Phase 1: comptime code may read files but "
			 "not run programs");
		args_loose(c, x);
		return t_error;
	}
	if (!strcmp(m, "read")) {
		ret = str;
	} else if (!strcmp(m, "read_bytes")) {
		ret = t_array(t_u8, ARR_FROZEN, 0, NULL);
	} else if (!strcmp(m, "read_csv")) {
		ret = t_array(t_array(str, ARR_FROZEN, 0, NULL), ARR_FROZEN, 0, NULL);
	} else {
		error_at(callee->nsp, "io has no function '%s'; it has read, read_bytes and read_csv",
			 m);
		args_loose(c, x);
		return t_error;
	}
	char what[32];
	snprintf(what, sizeof what, "io.%s", m);
	if (!argc_is(x, 1, what) || x->list[0]->kind == N_NAMED_ARG || x->b) {
		args_loose(c, x);
		return ret;
	}
	struct type *t = strip_refs(expr(c, x->list[0], NULL));
	if (t != str && t->kind != TY_ERROR && !(t->kind == TY_ARRAY && t->a == t_u8))
		error_at(x->list[0]->sp, "%s takes a path as a string, found %s", what, tys(t));
	return ret;
}

/* Some(x), Ok(x), Err(e): typed by context. */
static struct type *constructor(struct tc *c, struct node *x, const char *name, struct type *want)
{
	if (!argc_is(x, 1, name)) {
		args_loose(c, x);
		return t_error;
	}
	struct node *a = x->list[0];
	if (!strcmp(name, "Some")) {
		if (want && want->kind == TY_OPTION) {
			expect(c, a, want->a);
			return want;
		}
		return t_option(expr(c, a, NULL));
	}
	int ok = name[0] == 'O';
	if (want && want->kind == TY_RESULT) {
		expect(c, a, ok ? want->a : want->b);
		return want;
	}
	struct type *t = expr(c, a, NULL);
	return ok ? t_result(t, t_error) : t_result(t_error, t);
}

/* Enum.Variant(args) and Enum.Variant { fields }: the variant node, and
 * the enum type (arguments from want when it is the same enum). */
static struct node *variant_of(struct tc *c, struct node *callee, struct type *want,
			       struct type **et)
{
	if (!callee || callee->kind != N_MEMBER || callee->decl)
		return NULL;
	struct type *t = named_type(c, callee->a);
	if (!t || t->kind != TY_ENUM)
		return NULL;
	if (want && want->kind == TY_ENUM && want->decl == t->decl)
		t = want;
	*et = t;
	struct node *v = find_variant(t->decl->node, callee->name);
	if (!v) {
		error_at(callee->nsp, "enum '%s' has no variant '%s'", t->decl->name, callee->name);
		*et = t_error;
	}
	callee->a->ty = t_type;
	return v;
}

/* Is d the standard library's built-in from_bytes (std/bytes)? */
static int is_from_bytes(const struct decl *d)
{
	return d && d->kind == DK_FN && d->node && !d->node->c && d->mod && d->mod->std &&
	       !strcmp(d->name, "from_bytes");
}

/* with_timeout(d, f): a Future<Result<T, Timeout>> for f a Future<T>, d
 * a Duration (the declaration's parameter); join(a, b, …): a
 * Future<(A, B, …)> for two to EXEC_JOIN_MAX futures. */
#define EXEC_JOIN_MAX 8
static struct type *wait_fn(struct tc *c, struct node *x, struct decl *sd)
{
	int wt = !strcmp(sd->name, "with_timeout");
	x->a->ty = sd->ty;
	if (x->b)
		error_at(x->b->sp, "%s takes no block", sd->name);
	if (wt) {
		if (!argc_is(x, 2, sd->name) || x->list[0]->kind == N_NAMED_ARG ||
		    x->list[1]->kind == N_NAMED_ARG || !sd->ty->n || !sd->ty->a ||
		    sd->ty->a->kind != TY_RESULT) {
			args_loose(c, x);
			return t_error;
		}
		expect(c, x->list[0], sd->ty->list[0]);
		struct type *f = expr(c, x->list[1], NULL);
		if (f->kind == TY_ERROR)
			return t_error;
		if (f->kind != TY_FUTURE) {
			error_at(x->list[1]->sp, "with_timeout waits for a future (an async call), not "
				 "%s", tys(f));
			return t_error;
		}
		return t_wrap(TY_FUTURE, t_result(f->a, sd->ty->a->b));
	}
	if (x->n < 2 || x->n > EXEC_JOIN_MAX) {
		error_at(x->sp, "join waits for 2 to %d futures, not %u", EXEC_JOIN_MAX, x->n);
		args_loose(c, x);
		return t_error;
	}
	struct type *el[EXEC_JOIN_MAX];
	for (uint32_t i = 0; i < x->n; i++) {
		struct type *f = x->list[i]->kind == N_NAMED_ARG ? t_error : expr(c, x->list[i], NULL);
		if (f->kind == TY_ERROR)
			return t_error;
		if (f->kind != TY_FUTURE) {
			error_at(x->list[i]->sp, "join waits for futures (async calls), not %s", tys(f));
			return t_error;
		}
		el[i] = f->a;
	}
	return t_wrap(TY_FUTURE, t_tuple(el, x->n));
}

static struct type *call(struct tc *c, struct node *x, struct type *want)
{
	struct node *callee = x->a;
	while (callee->kind == N_PAREN && callee->a)
		callee = callee->a;
	if ((callee->kind == N_IDENT || callee->kind == N_MEMBER) && !callee->decl)
		callee = x->a;   /* (v.f)(x) calls no method */
	x->a = callee;
	struct decl *cd = (callee->kind == N_IDENT || callee->kind == N_MEMBER) ? callee->decl : NULL;
	struct type *rt;
	if (reflect_call(c, x, want, &rt))
		return rt;

	if (cd && cd->kind == DK_BUILTIN &&
	    (!strcmp(cd->name, "Some") || !strcmp(cd->name, "Ok") || !strcmp(cd->name, "Err")))
		return constructor(c, x, cd->name, want);

	/* A declaration query, never a call or a function pointer. */
	if (cd && cd->kind == DK_BUILTIN && !strcmp(cd->name, "is_reachable")) {
		struct node *arg = x->n == 1 ? x->list[0] : NULL;
		struct decl *d = arg && (arg->kind == N_IDENT || arg->kind == N_MEMBER) ? arg->decl : NULL;
		while (d && d->kind == DK_IMPORT)
			d = d->target;
		if (!d || d->kind != DK_FN || x->b)
			error_at(x->sp, "is_reachable expects one function name");
		else
			arg->ty = t_type;
		return t_bool;
	}

	/* assert(c): c is a bool; a false one traps (docs/tools.md §2.3). */
	if (cd && cd->kind == DK_BUILTIN && !strcmp(cd->name, "assert")) {
		if (x->b)
			error_at(x->b->sp, "assert takes no block");
		if (argc_is(x, 1, "assert") && x->list[0]->kind != N_NAMED_ARG)
			expect(c, x->list[0], t_bool);
		else
			args_loose(c, x);
		return t_unit;
	}

	/* exec.full's with_timeout(d, f) and join(a, b, …) take futures
	 * (docs/exec.md §14.8): a future cannot be a parameter's type, so
	 * they are typed here and lowered where they are awaited. */
	{
		struct decl *sd = cd;
		while (sd && sd->kind == DK_IMPORT)
			sd = sd->target;
		if (sd && sd->kind == DK_FN && sd->node && !sd->node->c && sd->mod &&
		    !strcmp(sd->mod->name, "exec.full") && sd->ty && sd->ty->kind == TY_FN &&
		    (!strcmp(sd->name, "with_timeout") || !strcmp(sd->name, "join")))
			return wait_fn(c, x, sd);
		/* std.hw's has(T) (docs/accel.md §7): its argument names a
		 * trait, which is no value; the comptime interpreter asks the
		 * part's manifest. */
		if (sd && sd->kind == DK_FN && sd->node && !sd->node->c && sd->mod && sd->mod->std &&
		    (!strcmp(sd->mod->name, "hw") || !strcmp(sd->mod->name, "std.hw")) &&
		    !strcmp(sd->name, "has")) {
			struct node *a = x->n == 1 ? x->list[0] : NULL;
			while (a && a->kind == N_PAREN)
				a = a->a;
			struct decl *td = a && (a->kind == N_IDENT || a->kind == N_MEMBER) ? a->decl : NULL;
			while (td && td->kind == DK_IMPORT)
				td = td->target;
			if (!td || td->kind != DK_TRAIT)
				error_at(a ? a->sp : x->sp, "hw.has takes a trait, as in hw.has(Sha256) "
					 "(docs/concept.md)");
			else
				a->decl = td, a->ty = t_type;
			return t_bool;
		}
		/* std.cpu's require(F) and has(F) (docs/simd.md §9): F a feature
		 * constant of std.cpu, named bare; require is a build fact the
		 * program keeps for simd_check. */
		if (sd && sd->kind == DK_FN && sd->node && !sd->node->c && sd->mod && sd->mod->std &&
		    (!strcmp(sd->mod->name, "cpu") || !strcmp(sd->mod->name, "std.cpu")) &&
		    (!strcmp(sd->name, "require") || !strcmp(sd->name, "has"))) {
			struct node *a = x->n == 1 ? x->list[0] : NULL;
			while (a && a->kind == N_PAREN)
				a = a->a;
			struct decl *fd = a && (a->kind == N_IDENT || a->kind == N_MEMBER) ? a->decl : NULL;
			while (fd && fd->kind == DK_IMPORT)
				fd = fd->target;
			if (!fd || fd->kind != DK_CONST || fd->mod != sd->mod) {
				error_at(a ? a->sp : x->sp, "cpu.%s takes a CPU feature named bare, as in "
					 "cpu.%s(avx2): one of std.cpu's (docs/stdlib.md)", sd->name, sd->name);
				args_loose(c, x);
				return sd->name[0] == 'h' ? t_bool : t_unit;
			}
			expect(c, x->list[0], t_opaque("Str", NULL, 0));
			if (sd->name[0] == 'r' && c->p->ncpu_req < 8) {
				c->p->cpu_req[c->p->ncpu_req] = fd->name;
				c->p->cpu_req_sp[c->p->ncpu_req++] = x->sp;
			}
			return sd->name[0] == 'h' ? t_bool : t_unit;
		}
		/* a format call (docs/fmt.md §9): its string and arguments become
		 * the function's last argument, then it is a call like any other */
		if (sd && sd->kind == DK_FN && sd->node && fn_has_attr(sd->node, ATTR_FORMAT)) {
			int fc = format_call(c, x, sd, 0);
			if (fc == 0)
				return t_error;
			if (fc == 2)
				return x->ty;
		}
	}

	if (callee->kind == N_MEMBER && !cd) {
		struct type *vt = simd_named(c, callee->a);
		if (vt)
			return simd_assoc(c, x, vt);
		struct type *et = NULL;
		struct node *v = variant_of(c, callee, want, &et);
		if (et) {
			if (!v) {
				args_loose(c, x);
				return t_error;
			}
			if (!(v->flags & NF_TUPLE)) {
				error_at(x->sp, "'%s.%s' takes no arguments in parentheses",
					 et->decl->name, v->name);
				args_loose(c, x);
				return et;
			}
			if (argc_is(x, v->n, v->name))
				for (uint32_t i = 0; i < v->n; i++)
					expect(c, x->list[i], field_type(et, v->list[i]));
			else
				args_loose(c, x);
			return et;
		}
		struct decl *rd = callee->a->kind == N_IDENT ? callee->a->decl : NULL;
		if (rd && rd->kind == DK_BUILTIN && !strcmp(rd->name, "io"))
			return io_call(c, x);
		struct type *tt = named_type(c, callee->a);
		if (tt) {  /* Atomic.new(0), Pool.new(): associated functions */
			callee->a->ty = t_type;
			if (tt->kind == TY_TYPE && callee->a->decl &&
			    !strcmp(callee->a->decl->name, "Pool") && !strcmp(callee->name, "new") &&
			    argc_is(x, 0, "Pool.new")) {  /* an empty pool */
				if (want && is_pool(want))
					return want;
				error_at(x->sp, "Pool.new() takes its type from where it goes, as in "
					 "static pool: Pool(Node, 64) = Pool.new()");
				return t_error;
			}
			const char *cell = callee->a->decl ? callee->a->decl->name : NULL;
			if (cell && strcmp(cell, "Atomic") && strcmp(cell, "Critical"))
				cell = NULL;
			if (tt->kind == TY_TYPE && cell && !strcmp(callee->name, "new") &&
			    argc_is(x, 1, cell[0] == 'A' ? "Atomic.new" : "Critical.new")) {
				struct type *in = want && want->kind == TY_OPAQUE && want->n &&
					!strcmp(want->name, cell) ? want->list[0] : NULL;
				struct type *a = expect(c, x->list[0], in);
				return in ? want : t_opaque(cell, &a, 1);
			}
			if (tt->kind == TY_STRUCT && (sync_type(tt) || empty_type(tt)) &&
			    !strcmp(callee->name, "new") && argc_is(x, 0, "new")) {
				/* a sync primitive's zero value (docs/exec.md §14.7), an
				 * empty container (docs/collections.md §2) */
				if (want && want->kind == TY_STRUCT && want->decl == tt->decl)
					return want;
				error_at(x->sp, "%s.new() takes its type from where it goes, as in "
					 "static s: %s<…> = %s.new()", tt->decl->name, tt->decl->name,
					 tt->decl->name);
				return t_error;
			}
			if (tt->kind == TY_TYPE && cell && strcmp(callee->name, "new")) {
				error_at(callee->nsp, "%s has no associated function '%s'; a %s is made "
					 "with %s.new(v)", cell, callee->name, cell, cell);
				args_loose(c, x);
				return t_error;
			}
			args_loose(c, x);
			return t_error;
		}
		return method(c, x, want);
	}

	struct type *ft = expr(c, callee, NULL);
	if (ft->kind == TY_FN && callee->kind == N_INST && is_from_bytes(callee->a->decl)) {
		/* bytes.from_bytes<T>: T must be a wire value the verifier can walk
		 * (docs/bytes.md §2). */
		struct type *r = apply(c, x, NULL, ft, NULL, want);
		struct type *tt = callee->n == 1 ? callee->list[0]->ty : NULL;
		char buf[160];
		const char *why = wire_why(tt, 1, buf, sizeof buf);
		if (why)
			error_at(callee->sp, "from_bytes cannot verify %s: %s", tys(tt), why);
		return r;
	}
	if (callee->kind == N_IDENT && callee->decl && callee->decl->tmpl)
		cd = callee->decl;   /* f<T>, a #[reflect] fn: its copy for T */
	if (ft->kind == TY_FN)
		return apply(c, x, cd && cd->kind == DK_FN ? cd : NULL, ft, NULL, want);
	if (ft->kind != TY_ERROR && ft->kind != TY_TYPE)
		error_at(callee->sp, "%s is not a function", tys(ft));
	args_loose(c, x);
	return t_error;
}

/* ---- operators ----------------------------------------------------------- */

static int is_compare(int op)
{
	/* == != < <= > >= */
	return op == TOK_EQ_EQ || op == TOK_BANG_EQ || op == TOK_LT || op == TOK_LT_EQ ||
	       op == TOK_GT || op == TOK_GT_EQ;
}

static int is_try_op(int op)
{
	return op == TOK_PLUS_TRY || op == TOK_MINUS_TRY || op == TOK_STAR_TRY;
}

static int is_wrap_op(int op)
{
	return op == TOK_PLUS_WRAP || op == TOK_MINUS_WRAP || op == TOK_STAR_WRAP;
}

/* The operator a compound assignment applies (+= is +). */
static int compound_op(int op)
{
	switch (op) {
	case TOK_PLUS_EQ: return TOK_PLUS;
	case TOK_MINUS_EQ: return TOK_MINUS;
	case TOK_STAR_EQ: return TOK_STAR;
	case TOK_SLASH_EQ: return TOK_SLASH;
	case TOK_PERCENT_EQ: return TOK_PERCENT;
	case TOK_AMP_EQ: return TOK_AMP;
	case TOK_PIPE_EQ: return TOK_PIPE;
	case TOK_CARET_EQ: return TOK_CARET;
	case TOK_SHL_EQ: return TOK_SHL;
	case TOK_SHR_EQ: return TOK_SHR;
	case TOK_PLUS_WRAP_EQ: return TOK_PLUS_WRAP;
	case TOK_MINUS_WRAP_EQ: return TOK_MINUS_WRAP;
	case TOK_STAR_WRAP_EQ: return TOK_STAR_WRAP;
	default: return 0;
	}
}

static int is_compare(int op);

/* An operand's type: references read as their target, and a bits(uN)
 * value as its uN. */
static struct type *operand_type(struct type *t)
{
	t = strip_refs(t);
	return t->kind == TY_BITS ? t->a : t;
}

/* Both operands of an arithmetic, bitwise or comparison operator: one
 * type for both, a literal taking the other side's. Returns that type;
 * reports a mismatch at x. */
static struct type *operands(struct tc *c, struct node *x, struct node *a, struct node *b,
			     struct type *want, int op)
{
	struct type *hint = want && (is_int(want) || has_int_bound(want)) ? want : NULL;
	struct type *r;
	if (op != TOK_SHL && op != TOK_SHR && is_decimal_lit(a) && !is_decimal_lit(b)) {
		/* 1.5 * d: a decimal has no type of its own, so the other side
		 * gives it one, as d * 1.5 gives the literal on the right; a
		 * vector's lane type for a splat (docs/simd.md §3.1) */
		struct type *fw = want && want->kind == TY_FLOAT ? want : hint;
		r = operand_type(expr(c, b, fw));
		struct type *lw = r->kind == TY_SIMD && !(r->flags & SIMD_MASK) ? r->a : r;
		if (lw->kind == TY_FLOAT || (lw->kind == TY_INT && (lw->flags & INT_FIXED))) {
			struct type *l = operand_type(expr(c, a, lw));
			return l->kind == TY_ERROR ? l : r;
		}
		/* no float there: the literal says what it needs */
		operand_type(expr(c, a, NULL));
		return r->kind == TY_ERROR ? r : t_error;
	}
	if (op != TOK_SHL && op != TOK_SHR && is_decimal_lit(a) && want && want->kind == TY_FLOAT)
		hint = want;   /* 1.5 + 2.5 where an f64 is wanted */
	struct type *l = operand_type(expr(c, a, hint));
	if (op == TOK_SHL || op == TOK_SHR) {
		r = operand_type(expr(c, b, NULL));
		if (!is_int(r) && r->kind != TY_ERROR && !has_int_bound(r))
			error_at(b->sp, "a shift amount must be an integer, not %s", tys(r));
		return l;
	}
	if (l->kind == TY_SIMD) {  /* a lane value or literal is splatted (docs/simd.md §3.1) */
		r = operand_type(expr(c, b, l->a));
		if (r->kind == TY_INTLIT)
			return coerce(c, b, r, l->a) ? l : t_error;
		if (r == l || r->kind == TY_ERROR || r->kind == TY_NEVER ||
		    (!(l->flags & SIMD_MASK) && ty_match(l->a, r)))
			return l;
		error_at(x->sp, "mismatched types: %s %s %s", tys(l), tok_spelling(op), tys(r));
		return t_error;
	}
	if (l->kind == TY_INTLIT) {
		r = operand_type(expr(c, b, hint));
		if (r->kind == TY_SIMD)
			return coerce(c, a, l, r->a) ? r : t_error;
		if (r->kind != TY_INTLIT && r->kind != TY_NEVER) {
			coerce(c, a, l, r);
			return r;
		}
		return l;
	}
	if (is_varenum(l)) {  /* docs/enums.md §4 */
		error_at(x->sp, "a variable-mode value has no operators: match it");
		expr(c, b, NULL);
		return t_error;
	}
	r = operand_type(expr(c, b, l->kind == TY_ERROR ? NULL : l));
	if (r->kind == TY_INTLIT && l->kind == TY_UNITQ && op != TOK_PLUS && op != TOK_MINUS &&
	    !is_compare(op))
		return l;  /* d * 2: arith_ok explains that units are opaque */
	if (r->kind == TY_INTLIT) {
		return coerce(c, b, r, l) ? l : t_error;
	}
	if (r->kind == TY_SIMD && !(r->flags & SIMD_MASK) && ty_match(l, r->a))
		return r;  /* a lane value, splatted */
	if (!ty_match(l, r) && r->kind != TY_NEVER && l->kind != TY_NEVER) {
		const char *opname = tok_spelling(op);
		if (is_int(l) && is_int(r))
			error_at(x->sp, "mismatched integer types: %s %s %s; Gyr never widens "
				 "implicitly, convert one side with 'as'", tys(l), opname, tys(r));
		else
			error_at(x->sp, "mismatched types: %s %s %s", tys(l), opname, tys(r));
		return t_error;
	}
	return l->kind == TY_ERROR ? r : l;
}

/* Is the simd or mask type t usable with the operator op (docs/simd.md
 * §3.1)? Reports at x if not. */
static int simd_op_ok(struct node *x, struct type *t, int op)
{
	const char *s = tok_spelling(op);
	struct type *lane = t->a;
	if (t->flags & SIMD_MASK) {
		if (op == TOK_AMP || op == TOK_PIPE || op == TOK_CARET || op == TOK_EQ_EQ ||
		    op == TOK_BANG_EQ)
			return 1;
		error_at(x->sp, "%s has '&', '|', '^', '!', '==' and '!=', not '%s'", tys(t), s);
		return 0;
	}
	if (is_compare(op))
		return 1;
	if (lane->kind == TY_FLOAT) {
		if (op == TOK_PLUS || op == TOK_MINUS || op == TOK_STAR || op == TOK_SLASH)
			return 1;
		error_at(x->sp, "'%s' needs integer lanes, found %s", s, tys(t));
		return 0;
	}
	if (lane->kind != TY_INT)
		return 1;
	int fixed = (lane->flags & INT_FIXED) != 0;
	if (op == TOK_PLUS || op == TOK_MINUS || op == TOK_STAR) {
		error_at(x->sp, "%s's integer lanes wrap: write %s%% (a SIMD lane does not trap on "
			 "overflow)", tys(t), s);
		return 0;
	}
	if (op == TOK_PLUS_WRAP || op == TOK_MINUS_WRAP)
		return 1;
	if (!fixed && (op == TOK_STAR_WRAP || op == TOK_AMP || op == TOK_PIPE || op == TOK_CARET ||
		       op == TOK_SHL || op == TOK_SHR))
		return 1;
	if (fixed)
		error_at(x->sp, "%s's lanes are fixed point: they have +%%, -%% and comparisons, not "
			 "'%s'", tys(t), s);
	else
		error_at(x->sp, "%s has no '%s'", tys(t), s);
	return 0;
}

/* Is t usable with the arithmetic operator op? Reports at x if not. */
static int arith_ok(struct node *x, struct type *t, int op)
{
	const char *s = tok_spelling(op);
	switch (t->kind) {
	case TY_ERROR: case TY_INTLIT: case TY_NEVER:
		return 1;
	case TY_INT:
		if (t->flags & INT_ENDIAN) {
			error_at(x->sp, "%s has a byte order; convert it with 'as' before using '%s'",
				 tys(t), s);
			return 0;
		}
		if (t->flags & INT_VAR) {
			error_at(x->sp, "varint is a storage format; convert it with 'as' before "
				 "using '%s'", s);
			return 0;
		}
		if ((t->flags & INT_FIXED) && op != TOK_PLUS && op != TOK_MINUS &&
		    op != TOK_PLUS_WRAP && op != TOK_MINUS_WRAP && op != TOK_PLUS_TRY &&
		    op != TOK_MINUS_TRY && !is_compare(op)) {
			error_at(x->sp, "%s is fixed point: Phase 1 gives it + and - and comparisons, "
				 "not '%s'", tys(t), s);
			return 0;
		}
		return 1;
	case TY_GENERIC:
		if (has_int_bound(t))
			return 1;
		error_at(x->sp, "'%s' needs integers; '%s' is not bounded by Int", s,
			 t->decl->name);
		return 0;
	case TY_UNITQ:
		if (op == TOK_PLUS || op == TOK_MINUS)
			return 1;
		error_at(x->sp, "%s is an opaque unit: only + and - with another %s are allowed",
			 tys(t), tys(t));
		return 0;
	case TY_FLOAT:
		if (op == TOK_PLUS || op == TOK_MINUS || op == TOK_STAR || op == TOK_SLASH)
			return 1;
		break;
	case TY_SIMD:
		return simd_op_ok(x, t, op);
	default:
		break;
	}
	error_at(x->sp, "'%s' needs integers, found %s", s, tys(t));
	return 0;
}

static struct type *binary(struct tc *c, struct node *x, struct type *want)
{
	int op = x->op;
	if (op == TOK_AND_AND || op == TOK_OR_OR) {
		expect(c, x->a, t_bool);
		expect(c, x->b, t_bool);
		return t_bool;
	}
	if (is_compare(op)) {
		struct type *t = operands(c, x, x->a, x->b, NULL, op);
		int ordering = op != TOK_EQ_EQ && op != TOK_BANG_EQ;
		if (t->kind == TY_SIMD)  /* lane by lane: a mask (docs/simd.md §3.1) */
			return simd_op_ok(x, t, op) ? t_simd(t->a, t->len, 1, t->b) : t_error;
		if (ordering && t->kind != TY_ERROR && !is_int(t) && t->kind != TY_UNITQ &&
		    t->kind != TY_FLOAT && !has_int_bound(t))
			error_at(x->sp, "'%s' orders numbers; %s has no order", tok_spelling(op), tys(t));
		else if (t->kind == TY_INT && (t->flags & (INT_ENDIAN | INT_VAR)))
			arith_ok(x, t, op);
		else if (!ordering && (t->kind == TY_STRUCT || type_is_affine(t)))
			error_at(x->sp, "cannot compare %s values with '%s'", tys(t), tok_spelling(op));
		return t_bool;
	}
	struct type *hint = want;
	if (is_try_op(op) && want && want->kind == TY_OPTION)
		hint = want->a;
	struct type *t = operands(c, x, x->a, x->b, hint, op);
	if (op == TOK_SLASH && t->kind == TY_UNITQ) {
		/* A ratio of two quantities of one unit is a plain number: how many
		 * b fit in a, rounded down, in the unit's representation
		 * (docs/exec.md §2): d / TICK, clock / 1.hz(). */
		struct type *r = type_layout(t) == 0 ? t_uint_bits(t->size * 8) : NULL;
		return r ? r : t_error;
	}
	if ((is_wrap_op(op) || is_try_op(op) || op == TOK_AMP || op == TOK_PIPE ||
	     op == TOK_CARET || op == TOK_SHL || op == TOK_SHR || op == TOK_PERCENT) &&
	    (t->kind == TY_UNITQ || t->kind == TY_FLOAT)) {
		error_at(x->sp, "'%s' needs integers, found %s", tok_spelling(op), tys(t));
		return t_error;
	}
	if (!arith_ok(x, t, op))
		return t_error;
	return is_try_op(op) ? t_option(t) : t;
}

static struct type *unary(struct tc *c, struct node *x, struct type *want)
{
	struct type *t;
	switch (x->op) {
	case TOK_MINUS: {
		int64_t v;
		if (literal_value(x->a, &v)) {  /* -5: a literal, range-checked by context */
			x->a->ty = t_intlit;
			return t_intlit;
		}
		t = strip_refs(expr(c, x->a, want && (is_int(want) || want->kind == TY_FLOAT) ? want
				    : NULL));
		if (t->kind == TY_SIMD) {  /* docs/simd.md §3.1 */
			if ((t->flags & SIMD_MASK) || (t->a->kind == TY_INT &&
						       !(t->a->flags & INT_SIGNED))) {
				error_at(x->sp, "cannot negate %s: its lanes are unsigned", tys(t));
				return t_error;
			}
			return t;
		}
		if (t->kind == TY_INT && !(t->flags & INT_SIGNED) && !(t->flags & INT_ENDIAN)) {
			error_at(x->sp, "cannot negate %s: it is unsigned", tys(t));
			return t_error;
		}
		if (t->kind != TY_FLOAT && !arith_ok(x, t, TOK_MINUS))
			return t_error;
		return t;
	}
	case TOK_TILDE:
		t = operand_type(expr(c, x->a, want && is_int(want) ? want : NULL));
		if (t->kind == TY_SIMD) {  /* integer lanes, bitwise (docs/simd.md §3.1) */
			if ((t->flags & SIMD_MASK) || t->a->kind != TY_INT || (t->a->flags & INT_FIXED)) {
				error_at(x->sp, "'~' needs integer lanes, found %s%s", tys(t),
					 t->flags & SIMD_MASK ? "; a mask is negated with '!'" : "");
				return t_error;
			}
			return t;
		}
		if (t->kind == TY_UNITQ) {
			error_at(x->sp, "'~' needs an integer, found %s", tys(t));
			return t_error;
		}
		return arith_ok(x, t, TOK_TILDE) ? t : t_error;
	case TOK_BANG:
		t = strip_refs(expr(c, x->a, t_bool));
		if (t->kind == TY_SIMD && (t->flags & SIMD_MASK))
			return t;  /* lane by lane (docs/simd.md §3.1) */
		if (t->kind != TY_BOOL && t->kind != TY_ERROR) {
			error_at(x->sp, "'!' needs a bool, found %s%s", tys(t),
				 is_int(t) ? "; for bits write '~'" : "");
			return t_error;
		}
		return t_bool;
	case TOK_AMP: {
		struct type *inner = want && want->kind == TY_REF ? want->a : NULL;
		t = expr(c, x->a, inner);
		int mut = (x->flags & NF_MUT) != 0;
		if (!payload_borrow(x->a, t, x->sp))
			return t_error;
		if (mut && !check_writable(c, x->a, "borrow as &mut"))
			return t_ref(t, 1, NULL, NULL);  /* reported; no second error */
		struct place pl;
		place_of(c, x->a, &pl);
		const char *space = pl.ok ? pl.space : sp_ram;
		if (x->a->kind == N_STRING || x->a->kind == N_BYTES)
			return t;
		return t_ref(t, mut, space, NULL);
	}
	case TOK_KW_AWAIT:
		if (!c->is_async)
			error_at(x->sp, "'await' is only allowed in an async fn%s",
				 c->fn ? "; call .block() to wait here" : "");
		t = expr(c, x->a, NULL);
		if (x->a->kind == N_SPAWN) {  /* await spawn: waits for a free slot, never fails */
			if (t->kind == TY_RESULT)
				x->a->ty = t = t->a;
			return t;
		}
		if (t->kind == TY_FUTURE || t->kind == TY_HANDLE)
			return t->a;
		if (t->kind == TY_RESULT && type_is_busy(t->b))
			error_at(x->a->sp, "'await' needs a future, found %s; the handle of a spawn is "
				 "its Ok value: match it, or write 'await spawn' to wait for a slot",
				 tys(t));
		else if (t->kind != TY_ERROR)
			error_at(x->a->sp, "'await' needs a future, found %s", tys(t));
		return t_error;
	case TOK_KW_COMPTIME:
		return expr(c, x->a, want);
	default:
		return expr(c, x->a, NULL);
	}
}

static struct type *cast(struct tc *c, struct node *x)
{
	struct type *to = ty_expr(c, x->b);
	struct type *want = to->kind == TY_FLOAT && is_decimal_lit(x->a) ? to : NULL;
	struct type *from = strip_refs(expr(c, x->a, want));
	if (from->kind == TY_ERROR || to->kind == TY_ERROR)
		return to;
	if (to->kind == TY_INT && from->kind == TY_INT &&
	    ((to->flags | from->flags) & INT_FIXED) && from != to) {
		/* q<I,F> and an integer of its width: the raw bits (docs/bytes.md §4) */
		if (to->bits != from->bits || ((to->flags & from->flags) & INT_FIXED) ||
		    ((to->flags | from->flags) & (INT_ENDIAN | INT_VAR)))
			error_at(x->sp, "'as' converts %s only to and from an integer of its %u bits "
				 "(its raw bits); cannot convert %s to %s",
				 tys(to->flags & INT_FIXED ? to : from),
				 (to->flags & INT_FIXED ? to : from)->bits, tys(from), tys(to));
		return to;
	}
	if (to->kind == TY_INT && (to->flags & INT_FIXED) && from->kind != TY_INT) {
		error_at(x->sp, "'as' converts %s only to and from an integer of its %u bits",
			 tys(to), to->bits);
		return to;
	}
	const struct type *odd = to->kind == TY_FLOAT ? from : from->kind == TY_FLOAT ? to : NULL;
	if (odd && odd->kind == TY_INT && (odd->flags & (INT_FIXED | INT_ENDIAN | INT_VAR))) {
		error_at(x->sp, "'as' converts between %s and a plain integer only; %s", tys(to->kind == TY_FLOAT ? to : from),
			 odd->flags & INT_FIXED ? "scale the value and convert its raw bits"
			 : "convert to one first");
		return to;
	}
	if (to->kind == TY_INT &&
	    (from->kind == TY_INT || from->kind == TY_INTLIT || from->kind == TY_BOOL ||
	     from->kind == TY_BITS))
		return to;
	if (to->kind == TY_BITS && (from->kind == TY_INT || from->kind == TY_INTLIT))
		return to;
	if ((to->kind == TY_FLOAT && (from->kind == TY_INT || from->kind == TY_INTLIT ||
				      from->kind == TY_FLOAT)) ||
	    (from->kind == TY_FLOAT && to->kind == TY_INT))
		return to;  /* a float and a number (docs/ir.md §2.6) */
	if (to->kind == TY_INT && from->kind == TY_ENUM) {
		struct node *e = struct_node(from);
		int payload = 0;
		for (uint32_t i = 0; i < e->n; i++)
			payload |= e->list[i]->n > 0;
		if (!payload)
			return to;
	}
	if (from == to)
		return to;
	if (from->kind == TY_UNITQ || to->kind == TY_UNITQ)
		error_at(x->sp, "cannot convert %s to %s with 'as': units are opaque and made only "
			 "by unit methods", tys(from), tys(to));
	else
		error_at(x->sp, "'as' converts between integer types only; cannot convert %s to %s",
			 tys(from), tys(to));
	return to;
}

/* ---- literals ------------------------------------------------------------ */

static uint32_t string_len(struct node *x)
{
	const struct source_file *f = diag_file(x->sp.file);
	const char *s = f->text + x->sp.start, *e = f->text + x->sp.end;
	while (s < e && *s != '"')
		s++;
	s++;
	e--;
	uint32_t n = 0;
	while (s < e) {
		if (*s == '\\' && s + 1 < e && s[1] == 'u') {
			/* \u{...}: the code point's UTF-8 length, as comptime encodes it */
			uint32_t cp = 0;
			for (s += 3; s < e && *s != '}'; s++)
				cp = cp * 16 + (uint32_t)(*s <= '9' ? *s - '0' : (*s | 0x20) - 'a' + 10);
			s++;
			n += cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
			continue;
		}
		if (*s == '\\') {
			s++;
			if (s < e && *s == 'x')
				s += 2;
		}
		s++;
		n++;
	}
	return n;
}

/* "..." and b"...": a [u8] in flash, or whatever u8 array the context
 * asks for. */
static struct type *string(struct tc *c, struct node *x, struct type *want)
{
	struct type *w = want;
	struct type *flash_slice = t_ref(t_array(t_u8, ARR_FROZEN, 0, NULL), 0, sp_flash, NULL);
	if (!w)
		return flash_slice;
	if (w->kind == TY_OPAQUE && !strcmp(w->name, "Str"))
		return w;
	struct type *arr = w->kind == TY_REF ? w->a : w;
	if (arr->kind != TY_ARRAY || arr->a != t_u8)
		return flash_slice;
	if (w->kind == TY_REF) {
		if ((w->sub & REF_MUT) || (w->name && w->name != sp_flash))
			return flash_slice;
		return arr->sub == ARR_FROZEN ? w : flash_slice;
	}
	uint32_t n = string_len(x);
	if (arr->sub == ARR_FIXED && !arr->decl && n != arr->len) {
		error_at(x->sp, "the string has %u bytes but %s holds exactly %u", n, tys(arr),
			 arr->len);
		return t_error;
	}
	if (arr->sub == ARR_CAP && !arr->decl && n > arr->len) {
		error_at(x->sp, "the string has %u bytes but %s holds at most %u", n, tys(arr),
			 arr->len);
		return t_error;
	}
	return w;
}

static struct type *array_lit(struct tc *c, struct node *x, struct type *want)
{
	struct type *arr = want && want->kind == TY_ARRAY ? want : NULL;
	if (x->n == 0) {
		if (!arr) {
			if (!want)
				error_at(x->sp, "cannot tell which array '[]' is; give the binding a type");
			else if (want->kind != TY_ERROR)
				error_at(x->sp, "expected %s, found an empty array", tys(want));
			return t_error;
		}
		if (arr->sub == ARR_FIXED && arr->len && !arr->decl) {
			error_at(x->sp, "[] is empty but %s has %u elements", tys(arr), arr->len);
			return t_error;
		}
		return arr;
	}
	if (arr && is_seq(arr)) {  /* each element a variant written out (docs/enums.md §3) */
		struct type *fe = t_fixed_of(arr->a);
		uint32_t bytes = 0;
		if (!c->fn) {
			error_at(x->sp, "a static or constant sequential array starts empty ([]) and is "
				 "filled at run time");
			return arr;
		}
		for (uint32_t i = 0; i < x->n; i++) {
			expect(c, x->list[i], fe);
			int k = written_variant(x->list[i], fe);
			if (k < 0) {
				error_at(x->list[i]->sp, "an element of a sequential array's literal is a "
					 "variant written out (as in %s.%s); push other values", fe->name,
					 struct_node(fe)->list[0]->name);
				continue;
			}
			bytes += type_variant_size(arr->a, (uint32_t)k);
		}
		if (arr->sub == ARR_CAP && !arr->decl && bytes > arr->len)
			error_at(x->sp, "the elements take %u bytes but %s holds at most %u", bytes,
				 tys(arr), arr->len);
		if (arr->sub == ARR_FROZEN)
			error_at(x->sp, "a literal of %s needs a capacity: [%s; ..N] or [%s; >..]",
				 tys(arr), tys(arr->a), tys(arr->a));
		return arr;
	}
	if (arr) {
		if (arr->sub == ARR_FIXED && !arr->decl && x->n != arr->len)
			error_at(x->sp, "the array has %u elements but %s needs %u", x->n, tys(arr),
				 arr->len);
		else if (arr->sub == ARR_CAP && !arr->decl && x->n > arr->len)
			error_at(x->sp, "the array has %u elements but %s holds at most %u", x->n,
				 tys(arr), arr->len);
		for (uint32_t i = 0; i < x->n; i++)
			expect(c, x->list[i], arr->a);
		return arr;
	}
	struct type *el = expr(c, x->list[0], NULL);
	for (uint32_t i = 1; i < x->n; i++) {
		struct type *t = expr(c, x->list[i], el->kind == TY_INTLIT ? NULL : el);
		if (el->kind == TY_INTLIT && t->kind != TY_INTLIT)
			el = t;
		else
			coerce(c, x->list[i], t, el);
	}
	return t_array(el, ARR_FIXED, x->n, NULL);
}

/* A literal of a generic struct with neither its arguments written
 * (Slot<u32, i64> { … }) nor a type it is expected to have: the arguments
 * come from the fields' values, as a call's come from its arguments. The
 * values' types are kept in done[] for struct_lit to coerce, so each value
 * is checked once. A parameter no value settles (only integer literals
 * stand for it) is an error: its fields would have no type, and a value
 * once went through without one and was dropped. */
#define STRUCT_LIT_INFER_MAX 64
static struct type *struct_lit_infer(struct tc *c, struct node *x, struct decl *d,
				     struct type **done)
{
	struct node *gens = d->node->a;
	struct type *ga[GENERICS_MAX] = {0}, *hints[GENERICS_MAX] = {0};
	uint32_t ng = gens->n;
	for (int order = 0; order <= 2; order++) {
		for (uint32_t i = 0; i < x->n && i < STRUCT_LIT_INFER_MAX; i++) {
			struct node *fi = x->list[i];
			if (inference_order(fi->a) != order)
				continue;
			struct node *f = find_field(d->node, fi->name);
			if (!f || !f->ty || !type_has_generic(f->ty))
				continue;
			if (!fi->a && fi->decl)
				done[i] = fi->decl->ty;
			if (fi->a || done[i])
				infer_argument(c, hints, gens, f->ty, fi->a ? fi->a : fi,
					       &done[i], NULL, NULL, order);
		}
	}
	for (uint32_t i = 0; i < x->n && i < STRUCT_LIT_INFER_MAX; i++)
		if (done[i])
			type_unify(find_field(d->node, x->list[i]->name)->ty, done[i], gens, ga);
	char miss[128] = "";
	size_t used = 0;
	for (uint32_t i = 0; i < ng; i++)
		if (!ga[i]) {
			int w = snprintf(miss + used, sizeof miss - used, "%s%s", used ? ", " : "",
					 gens->list[i]->name);
			if (w > 0 && (size_t)w < sizeof miss - used)
				used += (size_t)w;
			ga[i] = t_error;
		}
	if (used)
		error_at(x->sp, "cannot tell %s of %s from this literal's fields: write its "
			 "arguments (%s<…> { … }) or give the value a type", miss, d->name, d->name);
	return t_named(TY_STRUCT, d, ga, ng);
}

static struct type *struct_lit(struct tc *c, struct node *x, struct type *want)
{
	struct type *done[STRUCT_LIT_INFER_MAX] = {0};
	struct type *t = NULL, *et = NULL;
	struct node *fields = NULL, *v = variant_of(c, x->a, want, &et);
	if (et) {
		if (!v)
			return t_error;
		if (!(v->flags & NF_RECORD)) {
			error_at(x->sp, "'%s.%s' has no named fields", et->decl->name, v->name);
			return et;
		}
		t = et;
		fields = v;
	} else {
		struct node *n = x->a->kind == N_INST ? x->a->a : x->a;
		struct decl *d = n->decl;
		if (!d || d->kind != DK_STRUCT) {
			if (d && d->kind != DK_ERROR)
				error_at(x->a->sp, "'%s' is not a struct", d->name);
			for (uint32_t i = 0; i < x->n; i++)
				if (x->list[i]->a)
					expr(c, x->list[i]->a, NULL);
			return t_error;
		}
		if (x->a->kind == N_INST)
			t = ty_expr(c, x->a);
		else if (want && want->kind == TY_STRUCT && want->decl == d)
			t = want;
		else if (d->node->a && d->node->a->n)
			t = struct_lit_infer(c, x, d, done);
		else
			t = named_type(c, n);
		fields = d->node;
	}
	x->a->ty = t;
	struct module *owner = t->decl->mod;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *fi = x->list[i];
		struct node *f = find_field(fields, fi->name);
		for (uint32_t j = 0; j < i; j++)
			if (x->list[j]->name == fi->name) {
				error_at(fi->nsp, "field '%s' is given twice", fi->name);
				break;
			}
		if (!f) {
			error_at(fi->nsp, "%s has no field '%s'", tys(t), fi->name);
			if (fi->a)
				expr(c, fi->a, NULL);
			continue;
		}
		if (owner != c->mod && !(f->flags & NF_PUB) && !et)
			error_at(fi->nsp, "field '%s' of %s is private to module '%s'", fi->name,
				 tys(t), owner->name);
		struct type *ft = field_type(t, f);
		fi->ty = ft;
		if (owned_field(f)) {
			if (!c->fn || c->in_lambda)
				error_at(fi->sp, "owned growing field '%s' needs a local in an enclosing "
					 "function", f->name);
			ft = ft->a;
		} else if (ft->kind == TY_ARRAY && (ft->sub == ARR_GROW || ft->sub == ARR_SHRINK)) {
			error_at(fi->sp, "field '%s' hides a growing array in a type parameter; "
				 "declare the growing field explicitly or store a reference", f->name);
		}
		if (fi->a && i < STRUCT_LIT_INFER_MAX && done[i])
			coerce(c, fi->a, done[i], ft);
		else if (fi->a)
			expect(c, fi->a, ft);
		/* an in-array link's displacement depends on where the field is,
		 * so a literal takes None for it (docs/bytes.md §5): a value
		 * once went through and was stored as an address */
		struct type *lt = ft->kind == TY_OPTION ? ft->a : ft;
		struct node *v0 = fi->a;
		while (v0 && v0->kind == N_PAREN)
			v0 = v0->a;
		if (v0 && lt && lt->kind == TY_REF && lt->b && !(lt->flags & REF_POOL) &&
		    !(v0->kind == N_IDENT && v0->decl && v0->decl->kind == DK_BUILTIN &&
		      !strcmp(v0->decl->name, "None")))
			error_at(fi->a->sp, "field '%s' is a relative link: a literal takes None for it, and "
				 "the link is set by assignment in place, where its displacement is known "
				 "(docs/stdlib.md)", fi->name);
	}
	for (uint32_t i = 0; i < fields->n; i++) {
		struct node *f = fields->list[i];
		uint32_t j = 0;
		while (j < x->n && x->list[j]->name != f->name)
			j++;
		if (j == x->n && field_type(t, f)->kind != TY_OPTION)
			error_at(x->sp, "missing field '%s' in %s", f->name, tys(t));
	}
	return t;
}

/* ---- member and index ---------------------------------------------------- */

/* The reference a link (&<uW> T, ?&<uW> T) stands for, in space sp; any
 * other type as it is. */
static struct type *delink(struct type *t, const char *sp)
{
	if (t && t->kind == TY_REF && t->b && !(t->flags & REF_POOL))
		return t_ref(t->a, t->sub & REF_MUT, sp, NULL);
	if (t && t->kind == TY_OPTION && t->a->kind == TY_REF && t->a->b &&
	    !(t->a->flags & REF_POOL))
		return t_option(t_ref(t->a->a, t->a->sub & REF_MUT, sp, NULL));
	return t;  /* a pool link stays one: Pool is not typed in Phase 1 */
}

/* t with u32 in place of each integer literal inside its fixed arrays,
 * tuples and options, or NULL if it holds none ([u32; 2] for [1, 2],
 * (u32, u8) for (1, x)). A bare literal is not one: `let x = 5` is a
 * constant every use widens. */
#define WIDEN_MAX_ELEMS 64
static struct type *widened(struct type *t, int depth)
{
	if (!t || depth > 16)
		return NULL;
	switch (t->kind) {
	case TY_INTLIT:
		return depth ? t_uint_bits(32) : NULL;
	case TY_ARRAY: {
		if (t->sub != ARR_FIXED || t->decl)
			return NULL;
		struct type *e = widened(t->a, depth + 1);
		return e ? t_array(e, ARR_FIXED, t->len, NULL) : NULL;
	}
	case TY_OPTION: {
		struct type *e = widened(t->a, depth + 1);
		return e ? t_option(e) : NULL;
	}
	case TY_TUPLE: {
		struct type *es[WIDEN_MAX_ELEMS];
		int any = 0;
		if (t->decl || t->name || t->n > WIDEN_MAX_ELEMS)
			return NULL;
		for (uint32_t i = 0; i < t->n; i++) {
			es[i] = widened(t->list[i], depth + 1);
			any |= es[i] != NULL;
			if (!es[i])
				es[i] = t->list[i];
		}
		return any ? t_tuple(es, t->n) : NULL;
	}
	default:
		return NULL;
	}
}

/* A value of integer literals with no type to take ([125, 17],
 * [[1, 2], [3, 4]], [0; 4], (1, 2), Some(1)) holds integers of no width:
 * it cannot be stored or iterated. Gyr has no default integer type, so a
 * binding, a const or a 'for' that would hold one reports it here, at the
 * value, and suggests its type with u32 in place of the missing width.
 * Returns 1 if it did. */
int untyped_value(struct node *at, struct type *t, const char *kw, const char *name,
		  const char *then)
{
	struct type *w = widened(t, 0);
	if (!w)
		return 0;
	const char *what = t->kind == TY_ARRAY ? "this array's elements"
		: t->kind == TY_TUPLE ? "this tuple's elements" : "this value";
	error_at(at->sp, "cannot infer the integer width of %s; give it a type: '%s %s: %s = "
		 "...'%s%s%s", what, kw, name, tys(w), then ? ", then '" : "", then ? then : "",
		 then ? "'" : "");
	return 1;
}

/* An aggregate of literals used in place (matched, indexed, a field
 * read): the suggestion binds it to v first, then uses v as `then`. */
static int untyped_operand(struct node *at, struct type *t, const char *then)
{
	return untyped_value(at, t, "let", t->kind == TY_ARRAY ? "xs" : "v", then);
}

/* The 'if', 'match' or 'loop' that picks a value of integer literals at
 * run time ({ if c { 1 } else { 2 } }, (match a { ... }) + 1), or NULL. Such
 * a value is no constant a use could widen, and has no width of its own. */
static struct node *chosen_at_run_time(struct node *x, int depth)
{
	if (!x || depth > 64)
		return NULL;
	switch (x->kind) {
	case N_IF: case N_MATCH: case N_LOOP:
		return x;
	case N_PAREN:
		return chosen_at_run_time(x->a, depth + 1);
	case N_UNARY:
		return x->op == TOK_KW_COMPTIME ? NULL : chosen_at_run_time(x->a, depth + 1);
	case N_BINARY: {
		struct node *r = chosen_at_run_time(x->a, depth + 1);
		return r ? r : chosen_at_run_time(x->b, depth + 1);
	}
	case N_BLOCK:
		return x->n ? chosen_at_run_time(x->list[x->n - 1], depth + 1) : NULL;
	default:
		return NULL;
	}
}

/* The source of a pattern of names and tuples ("n", "(a, (b, c))") into
 * buf, for a suggestion; 0 if p is another pattern or does not fit. */
static int pattern_text(const struct node *p, char *buf, size_t cap, int depth)
{
	while (p->kind == N_PAREN)
		p = p->a;
	if (p->kind == N_IDENT)
		return (size_t)snprintf(buf, cap, "%s", p->name) < cap;
	if (p->kind != N_TUPLE || !p->n || depth > 8 || cap < 3)
		return 0;
	size_t n = 0;
	buf[n++] = '(';
	for (uint32_t i = 0; i < p->n; i++) {
		if (i) {
			if (n + 2 >= cap)
				return 0;
			buf[n++] = ',';
			buf[n++] = ' ';
		}
		if (!pattern_text(p->list[i], buf + n, cap - n, depth + 1))
			return 0;
		n += strlen(buf + n);
	}
	if (n + 2 > cap)
		return 0;
	buf[n++] = ')';
	buf[n] = 0;
	return 1;
}

/* Reports a value of integer literals that nothing gives a width: an
 * aggregate of them (untyped_value), or an 'if', 'match' or 'loop' that
 * picks one at run time, which is no constant a use could widen. It is
 * bound by `kw pat = at`, or dropped (`let _ = ...`, `_ = ...`, a
 * statement), which still computes it. Returns 1 if it reported. */
static int untyped_result(struct node *at, struct type *t, const char *kw, const char *pat)
{
	struct type *w = t->kind == TY_INTLIT ? t_uint_bits(32) : widened(t, 0);
	if (!w)
		return 0;
	struct node *r = chosen_at_run_time(at, 0);
	if (!r)
		return untyped_value(at, t, kw, pat, NULL);
	error_at(r->sp, "cannot infer the integer width of this '%s': it picks integer literals at "
		 "run time, which have no width; give it a type: '%s %s: %s = ...'",
		 r->kind == N_IF ? "if" : r->kind == N_MATCH ? "match" : "loop", kw, pat, tys(w));
	return 1;
}

/* Checks what pattern p binds from init, of type t, for integers of no
 * width. A tuple pattern of a tuple literal binds each element on its
 * own, so `let (a, b) = (1, 2)` binds two constants. Returns 1 if it
 * reported. */
static int untyped_binding(struct node *p, struct node *init, struct type *t, const char *kw,
			   int depth)
{
	char pt[96];
	struct node *in = init;
	while (p->kind == N_PAREN)
		p = p->a;
	while (in->kind == N_PAREN)
		in = in->a;
	if (p->kind == N_TUPLE && in->kind == N_TUPLE && t->kind == TY_TUPLE && p->n == t->n &&
	    in->n == p->n && depth < 16) {
		int bad = 0;
		for (uint32_t i = 0; i < p->n; i++)
			bad |= untyped_binding(p->list[i], in->list[i], t->list[i], kw, depth + 1);
		return bad;
	}
	if (t->kind == TY_INTLIT && p->kind != N_IDENT)
		return 0;
	return untyped_result(init, t, kw, pattern_text(p, pt, sizeof pt, 0) ? pt
			      : t->kind == TY_ARRAY ? "xs" : "x");
}

/* A statement's value nobody takes, of integer literals with no width. */
static void dropped_untyped(struct node *s, struct type *t)
{
	if (t)
		untyped_result(s, t, "let", "_");
}

static struct type *member(struct tc *c, struct node *x, struct type *want)
{
	struct type *rt;
	if (reflect_member(c, x, want, &rt))   /* f.name, f.value */
		return rt;
	if (x->decl)  /* an item of a module */
		return ident(c, x, want);
	struct type *et = NULL;
	struct node *v = variant_of(c, x, want, &et);
	if (et) {
		if (!v)
			return t_error;
		if (v->n)
			error_at(x->sp, "'%s.%s' needs its payload", et->decl->name, v->name);
		return et;
	}
	struct type *bt = expr(c, x->a, NULL);
	if (bt->kind == TY_TYPE)
		return t_error;  /* associated items of a type: with std */
	char then[96];
	snprintf(then, sizeof then, "%s.%s", bt->kind == TY_ARRAY ? "xs" : "v",
		 x->name ? x->name : "0");
	if (untyped_operand(x->a, bt, then))
		return t_error;
	struct type *t = strip_refs(bt);
	switch (t->kind) {
	case TY_STRUCT: {
		struct node *f = find_field(t->decl->node, x->name);
		if (!f)
			break;
		if (t->decl->mod != c->mod && !((f->flags | x->flags) & NF_PUB))
			error_at(x->nsp, "field '%s' of %s is private to module '%s'", x->name, tys(t),
				 t->decl->mod->name);
		/* A relative link reads and writes as the reference it stores
		 * (docs/bytes.md §5): n.next is a ?&Node. */
		if (owned_field(f))
			return field_type(t, f)->a;
		return delink(field_type(t, f), bt->kind == TY_REF ? bt->name : NULL);
	}
	case TY_TUPLE: {
		int k = tuple_field(t, x->name);
		if (k >= 0)
			return t->list[k];
		if (type_is_busy(t)) {
			char names[256];
			size_t len = 0;
			names[0] = 0;
			for (uint32_t i = 0; i < t->n && len + 1 < sizeof names; i++)
				len += (size_t)snprintf(names + len, sizeof names - len, "%s'%s'",
							i ? ", " : "", busy_field_name(t, i));
			if (t->n)
				error_at(x->nsp, "%s has no field '%s'; its fields are the parameters of "
					 "%s: %s", tys(t), x->name, t->decl->name, names);
			else
				error_at(x->nsp, "%s has no field '%s'; %s takes no parameters", tys(t),
					 x->name, t->decl->name);
			return t_error;
		}
		break;
	}
	case TY_ARRAY:
		if (!strcmp(x->name, "len") && is_seq(t)) {
			error_at(x->nsp, "a sequential array of %s counts bytes, not elements: count "
				 "them in a for loop, or take byte_len()", tys(t->a));
			return t_error;
		}
		if (!strcmp(x->name, "len"))
			return t_usize;
		break;
	case TY_BITS:
		for (uint32_t i = 0; i < t->node->n; i++)
			if (t->node->list[i]->name == x->name)
				return t->a;
		break;
	case TY_OPAQUE:
		if (t->decl && t->decl->kind == DK_PROGRAM)
			return program_member(x, t);
		if (t->decl && t->decl->kind == DK_SHADER)
			break;
		if (is_pool(t) && !strcmp(x->name, "len"))
			return t_usize;  /* the slots in use, numbered 1 ..= len */
		if (is_pool(t))
			break;
		return t_error;
	case TY_ERROR: case TY_GENERIC:
		return t_error;
	default:
		break;
	}
	error_at(x->nsp, "%s has no field '%s'", tys(t), x->name);
	return t_error;
}

static struct type *index_expr(struct tc *c, struct node *x)
{
	struct type *t = strip_refs(expr(c, x->a, NULL));
	struct type *it = expr(c, x->b, x->b->kind == N_RANGE ? NULL : t_usize);
	if (untyped_operand(x->a, t, "xs[...]"))
		return t_error;
	if (is_pool(t)) {  /* pool[1], pool[link]: slots count from 1 (docs/bytes.md §5.1) */
		if (it->kind == TY_REF && (it->flags & REF_POOL) && it->a == t->list[0] &&
		    !(it->flags & REF_GEN) != !pool_gen(t)) {  /* §5.2 */
			error_at(x->b->sp, "%s is indexed by a link into a %s pool, and %s is a link "
				 "into a %s one", tys(t), pool_gen(t) ? "generational" : "plain", tys(it),
				 pool_gen(t) ? "plain" : "generational");
			return t_error;
		}
		if (!is_int(it) && it->kind != TY_ERROR &&
		    !(it->kind == TY_REF && (it->flags & REF_POOL) && it->a == t->list[0])) {
			error_at(x->b->sp, "a Pool is indexed by a slot number from 1 or a link to "
				 "its %s, not %s", tys(t->list[0]), tys(it));
			return t_error;
		}
		return t->list[0];
	}
	if (it->kind != TY_REF || !(it->flags & REF_POOL))
		it = strip_refs(it);
	if (t->kind == TY_ERROR || t->kind == TY_OPAQUE || t->kind == TY_GENERIC)
		return t_error;
	if (t->kind != TY_ARRAY) {
		error_at(x->a->sp, "cannot index %s", tys(t));
		return t_error;
	}
	if (is_seq(t)) {  /* docs/enums.md §3 */
		struct node *r = x->a;
		while (r->kind == N_PAREN || (r->kind == N_UNARY && r->op == TOK_AMP))
			r = r->a;
		const char *nm = r->kind == N_IDENT ? r->name : "xs";
		error_at(x->sp, "cannot index %s: a sequential array's elements differ in size, so "
			 "it is iterated, not indexed; build an index array of references while "
			 "iterating (var idx: [&%s; ..N] = []; for s in &%s { idx.push(s) }) and index "
			 "that", tys(t), tys(t->a), nm);
		return t_error;
	}
	if (it->kind == TY_RANGE)
		return t_array(t->a, ARR_FROZEN, 0, NULL);
	return t->a;
}

/* ---- control flow -------------------------------------------------------- */

/* The type of two branches: one that never finishes takes the other's. */
static struct type *join(struct tc *c, struct node *at, struct type *a, struct type *b)
{
	if (!a || a->kind == TY_NEVER)
		return b;
	if (b->kind == TY_NEVER)
		return a;
	if (assignable(b, a))
		return a->kind == TY_INTLIT ? b : a;
	if (assignable(a, b))
		return b;
	error_at(at->sp, "the branches have different types: %s and %s", tys(a), tys(b));
	return t_error;
}

static void cond(struct tc *c, struct node *x)
{
	if (x->kind == N_LET_COND) {
		struct type *t = expr(c, x->b, NULL);
		untyped_operand(x->b, t, "let ... = v");  /* its pattern still checks */
		bind_pattern(c, x->a, t);
		x->ty = t_bool;
	} else {
		expect(c, x, t_bool);
	}
}

static struct type *if_expr(struct tc *c, struct node *x, struct type *want)
{
	struct type *rt;
	if (reflect_if(c, x, want, &rt))
		return rt;
	int discard = c->discard_branches;
	c->discard_branches = 0;
	cond(c, x->a);
	if (!x->c) {
		discarded_block(c, x->b);
		return t_unit;
	}
	if (discard) {   /* a statement: each branch's value is dropped */
		struct type *a = discarded_block(c, x->b), *b;
		struct node *e = x->c;
		while (e->kind == N_PAREN)
			e = e->a;
		if (e->kind == N_IF) {
			c->discard_branches = 1;
			b = expr(c, x->c, NULL);
			c->discard_branches = 0;
		} else {
			b = discarded_block(c, x->c);
		}
		return a->kind == TY_NEVER && b->kind == TY_NEVER ? t_never : t_unit;
	}
	struct type *a = expr(c, x->b, want);
	struct type *b = expr(c, x->c, want ? want : (a->kind == TY_NEVER ||
						     a->kind == TY_INTLIT ? NULL : a));
	return join(c, x->c, a, b);
}

static struct type *loop_body(struct tc *c, struct node *body, int value_ok, struct loopctx *lc)
{
	memset(lc, 0, sizeof *lc);
	lc->up = c->loop;
	lc->value_ok = value_ok;
	c->loop = lc;
	discarded_block(c, body);
	c->loop = lc->up;
	return lc->brk;
}

static struct type *element_of(struct tc *c, struct node *at, struct type *t)
{
	struct type *s = strip_refs(t);
	switch (s->kind) {
	case TY_RANGE: return s->a;
	case TY_ARRAY:
		if (is_seq(s))  /* references into the payloads (docs/enums.md §4) */
			return t_ref(s->a, t->kind == TY_REF && (t->sub & REF_MUT),
				     t->kind == TY_REF ? t->name : sp_ram, NULL);
		return s->a;
	case TY_ERROR: case TY_OPAQUE: case TY_GENERIC: return t_error;
	default:
		error_at(at->sp, "cannot iterate over %s", tys(s));
		return t_error;
	}
}

/* ---- patterns ------------------------------------------------------------ */

static void var_names(struct node *p);

static int is_wild(struct tc *c, struct node *x)
{
	while (x->kind == N_PAREN)
		x = x->a;
	return (x->kind == N_IDENT && x->name == c->underscore) || is_binding_ident(x);
}

/* Alternative patterns share a declaration. Each path must give it the
 * same type and agree on whether it aliases a variable-mode field. */
static void bind_decl(struct node *x, struct type *t, int payload)
{
	struct decl *d = x->decl;
	if (!d)
		return;
	if (d->node != x && d->ty && d->ty != t_error && t != t_error) {
		if (d->ty != t)
			error_at(x->sp, "pattern alternatives bind '%s' with different types: %s and %s",
				 d->name, tys(d->ty), tys(t));
		else if (d->payload != payload)
			error_at(x->sp, "pattern alternatives must agree on whether '%s' is an in-place field",
				 d->name);
		return;
	}
	d->ty = t;
	d->payload = payload;
	if (payload)
		d->mut = payload == 2;
}

/* A name bound to a payload field of the variable-mode value t points
 * at: the field itself, in place (docs/enums.md §5). Returns 0 when p is
 * not a plain name. */
static int payload_bind(struct node *p, struct type *ft, struct type *t)
{
	if (p->kind == N_FIELD_INIT && p->a)
		p = p->a;
	while (p->kind == N_PAREN)
		p = p->a;
	if (!is_binding_ident(p) && !(p->kind == N_FIELD_INIT && p->decl))
		return 0;
	p->ty = ft;
	int mut = t->kind == TY_REF && (t->sub & REF_MUT);
	bind_decl(p, ft, mut ? 2 : t->kind == TY_REF && t->name == sp_ram ? 1 : 3);
	return 1;
}

static void bind_pattern(struct tc *c, struct node *x, struct type *t)
{
	if (!x)
		return;
	x->ty = t;
	struct type *s = strip_refs(t);
	switch (x->kind) {
	case N_IDENT:
		if (x->name == c->underscore)
			return;
		if (is_binding_ident(x)) {
			bind_decl(x, t, 0);
			return;
		}
		if (x->decl && x->decl->kind == DK_BUILTIN && !strcmp(x->decl->name, "None")) {
			if (s->kind != TY_OPTION && s->kind != TY_ERROR)
				error_at(x->sp, "None matches an Option, not %s", tys(s));
			return;
		}
		coerce(c, x, expr(c, x, s), s);
		return;
	case N_PAREN:
		bind_pattern(c, x->a, t);
		return;
	case N_INT: case N_UNARY: case N_BYTE: case N_BOOL: case N_STRING: case N_BYTES:
		expect(c, x, x->kind == N_STRING || x->kind == N_BYTES ? t : s);
		return;
	case N_RANGE:
		if (x->a)
			expect(c, x->a, s);
		if (x->b)
			expect(c, x->b, s);
		if (!is_int(s) && s->kind != TY_ERROR)
			error_at(x->sp, "a range pattern needs an integer, not %s", tys(s));
		return;
	case N_TUPLE:
		if (s->kind == TY_ERROR) {
			for (uint32_t i = 0; i < x->n; i++)
				bind_pattern(c, x->list[i], t_error);
			return;
		}
		if (s->kind != TY_TUPLE || s->n != x->n) {
			error_at(x->sp, "a tuple pattern of %u elements cannot match %s", x->n, tys(s));
			return;
		}
		for (uint32_t i = 0; i < x->n; i++)
			bind_pattern(c, x->list[i], s->list[i]);
		return;
	case N_ARRAY: {
		struct type *el = s->kind == TY_ARRAY ? s->a : t_error;
		if (s->kind != TY_ARRAY && s->kind != TY_ERROR)
			error_at(x->sp, "a slice pattern cannot match %s", tys(s));
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *e = x->list[i];
			if (e->kind == N_REST) {
				e->ty = t_ref(t_array(el, ARR_FROZEN, 0, NULL), 0,
					      t->kind == TY_REF ? t->name : sp_ram, NULL);
				bind_decl(e, e->ty, 0);
			} else {
				bind_pattern(c, e, el);
			}
		}
		return;
	}
	case N_CALL: {
		struct node *callee = x->a;
		struct decl *d = callee->decl;
		if (d && d->kind == DK_BUILTIN) {
			int some = !strcmp(d->name, "Some"), ok = !strcmp(d->name, "Ok"),
			    err = !strcmp(d->name, "Err");
			struct type *in = t_error;
			if (some && s->kind == TY_OPTION)
				in = s->a;
			else if ((ok || err) && s->kind == TY_RESULT)
				in = ok ? s->a : s->b;
			else if (s->kind != TY_ERROR && (some || ok || err))
				error_at(x->sp, "%s(...) cannot match %s", d->name, tys(s));
			for (uint32_t i = 0; i < x->n; i++)
				bind_pattern(c, x->list[i], in);
			return;
		}
		struct type *et = NULL;
		struct node *v = variant_of(c, callee, s, &et);
		if (!et || !v) {
			if (!et && !(d && d->kind == DK_ERROR))
				error_at(callee->sp, "expected a variant in the pattern");
			for (uint32_t i = 0; i < x->n; i++)
				bind_pattern(c, x->list[i], t_error);
			return;
		}
		if (s->kind != TY_ERROR && (s->kind != TY_ENUM || s->decl != et->decl))
			error_at(x->sp, "%s.%s cannot match %s", et->decl->name, v->name, tys(s));
		uint32_t k = 0;
		for (uint32_t i = 0; i < x->n; i++) {
			if (x->list[i]->kind == N_REST)
				continue;
			struct type *ft = k < v->n ? field_type(is_varenum(s) ? s : et, v->list[k]) : t_error;
			if (!(is_varenum(s) && payload_bind(x->list[i], ft, t)))
				bind_pattern(c, x->list[i], ft);
			k++;
		}
		if (k > v->n || (k < v->n && !(x->n && x->list[x->n - 1]->kind == N_REST)))
			error_at(x->sp, "%s.%s has %u payload value%s, the pattern gives %u",
				 et->decl->name, v->name, v->n, v->n == 1 ? "" : "s", k);
		return;
	}
	case N_STRUCT_LIT: {
		struct type *et = NULL, *st = NULL;
		struct node *fields = NULL, *v = variant_of(c, x->a, s, &et);
		if (et) {
			st = et;
			fields = v;
		} else if (x->a->decl && x->a->decl->kind == DK_STRUCT) {
			st = s->kind == TY_STRUCT && s->decl == x->a->decl ? s : named_type(c, x->a);
			fields = x->a->decl->node;
		}
		if (st && s->kind != TY_ERROR && (s->kind != st->kind || s->decl != st->decl))
			error_at(x->sp, "a %s pattern cannot match %s", tys(st), tys(s));
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *fp = x->list[i];
			if (fp->kind != N_FIELD_INIT)
				continue;
			struct node *f = fields ? find_field(fields, fp->name) : NULL;
			struct type *ft = f ? field_type(is_varenum(s) && et ? s : st, f) : t_error;
			if (fields && !f)
				error_at(fp->nsp, "%s has no field '%s'", tys(st), fp->name);
			if (is_varenum(s) && et && payload_bind(fp, ft, t))
				;
			else if (fp->a)
				bind_pattern(c, fp->a, ft);
			else
				bind_decl(fp, ft, 0);
			fp->ty = ft;
		}
		return;
	}
	case N_MEMBER:
		coerce(c, x, expr(c, x, s), s);
		return;
	case N_BINARY:  /* a | b */
		bind_pattern(c, x->a, t);
		bind_pattern(c, x->b, t);
		return;
	default:
		return;
	}
}

/* Can the pattern fail for a value of type t? */
static int refutable(struct tc *c, struct node *x, struct type *t)
{
	struct type *s = strip_refs(t);
	if (!x || is_wild(c, x))
		return 0;
	switch (x->kind) {
	case N_PAREN:
		return refutable(c, x->a, t);
	case N_TUPLE:
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind != N_REST &&
			    refutable(c, x->list[i], s->kind == TY_TUPLE && i < s->n ? s->list[i] : NULL))
				return 1;
		return 0;
	case N_STRUCT_LIT:
		if (!x->a->decl || x->a->decl->kind != DK_STRUCT)
			return 1;  /* a variant */
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_FIELD_INIT && x->list[i]->a &&
			    refutable(c, x->list[i]->a, x->list[i]->ty))
				return 1;
		return 0;
	case N_ARRAY: {
		uint32_t fixed = 0;
		int rest = 0;
		for (uint32_t i = 0; i < x->n; i++) {
			if (x->list[i]->kind == N_REST)
				rest = 1;
			else if (refutable(c, x->list[i], s->kind == TY_ARRAY ? s->a : NULL))
				return 1;
			else
				fixed++;
		}
		if (s->kind != TY_ARRAY || s->sub != ARR_FIXED || s->decl)
			return !(rest && fixed == 0);
		return rest ? fixed > s->len : fixed != s->len;
	}
	case N_BINARY:
		return refutable(c, x->a, t) && refutable(c, x->b, t);
	default:
		return 1;
	}
}

/* ---- exhaustiveness ------------------------------------------------------ */

#define MAX_PATS 512

/* The cases of a type that can be listed: enum variants, Some/None,
 * Ok/Err, true/false. Returns the count, 0 if the type has none. */
static uint32_t ncases(struct type *s)
{
	switch (s->kind) {
	case TY_ENUM: return s->decl->node->n;
	case TY_OPTION: case TY_RESULT: case TY_BOOL: return 2;
	default: return 0;
	}
}

/* Which case does pattern x name (-1: none it can name)? */
static int case_of(struct node *x, struct type *s)
{
	struct node *head = x->kind == N_CALL || x->kind == N_STRUCT_LIT ? x->a : x;
	const char *name = head->kind == N_MEMBER || head->kind == N_IDENT ? head->name : NULL;
	switch (s->kind) {
	case TY_ENUM:
		if (head->kind == N_MEMBER && !head->decl)
			for (uint32_t i = 0; i < s->decl->node->n; i++)
				if (s->decl->node->list[i]->name == name)
					return (int)i;
		return -1;
	case TY_OPTION:
		if (name && !strcmp(name, "Some") && x->kind == N_CALL)
			return 0;
		return name && !strcmp(name, "None") && x->kind == N_IDENT ? 1 : -1;
	case TY_RESULT:
		if (!name || x->kind != N_CALL)
			return -1;
		return !strcmp(name, "Ok") ? 0 : !strcmp(name, "Err") ? 1 : -1;
	case TY_BOOL:
		return x->kind == N_BOOL ? (x->op == TOK_KW_TRUE ? 0 : 1) : -1;
	default:
		return -1;
	}
}

/* Payload types of case k. */
static uint32_t case_payload(struct type *s, uint32_t k, struct type **out)
{
	switch (s->kind) {
	case TY_ENUM: {
		struct node *v = s->decl->node->list[k];
		for (uint32_t i = 0; i < v->n && i < 16; i++)
			out[i] = field_type(s, v->list[i]);
		return v->n < 16 ? v->n : 16;
	}
	case TY_OPTION:
		out[0] = s->a;
		return k == 0;
	case TY_RESULT:
		out[0] = k == 0 ? s->a : s->b;
		return 1;
	default:
		return 0;
	}
}

/* Flattens a | b into its alternatives. */
static void alternatives(struct node *x, struct node **out, uint32_t *n)
{
	while (x->kind == N_PAREN)
		x = x->a;
	if (x->kind == N_BINARY && x->op == TOK_PIPE) {
		alternatives(x->a, out, n);
		alternatives(x->b, out, n);
	} else if (*n < MAX_PATS) {
		out[(*n)++] = x;
	}
}

static int slice_covered(struct tc *c, struct node **pats, uint32_t n, struct type *el);

/* Exhaustiveness and reachability: the usefulness algorithm over pattern
 * matrices (Maranget, "Warnings for pattern matching"). A row is a vector
 * of patterns, one per column, NULL for a wildcard; useful(P, q) asks
 * whether some value matches q and no row of P. A match is exhaustive if
 * the wildcard vector is not useful against its arms, and an arm is
 * unreachable if it is not useful against the arms above it. Listable
 * cases (enum variants, Some/None, Ok/Err, true/false), tuples and structs
 * are taken apart; integers, ranges and slices are not, so a column of
 * them is covered only by wildcards (or, for slices alone, by lengths).
 * Where the algorithm cannot tell, it errs towards "not covered", never
 * towards accepting a match that misses a value. */

#define MX_MAXCOL 32
#define MX_STEPS 200000

struct mx {
	struct tc *c;
	arena *a;
	uint32_t steps;
	int over;   /* too large to decide: report, never accept */
};

static struct node *mx_norm(struct tc *c, struct node *x)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	return !x || is_wild(c, x) ? NULL : x;
}

/* Sub-patterns of a positional list (tuple, variant call) with an optional
 * `..`: n slots, the elements before the rest first, after it last. */
static void mx_positional(struct mx *M, struct node *x, uint32_t n, struct node **out)
{
	for (uint32_t i = 0; i < n; i++)
		out[i] = NULL;
	uint32_t rest = x->n;
	for (uint32_t i = 0; i < x->n; i++)
		if (x->list[i]->kind == N_REST)
			rest = i;
	for (uint32_t i = 0; i < rest && i < n; i++)
		out[i] = mx_norm(M->c, x->list[i]);
	uint32_t after = rest < x->n ? x->n - rest - 1 : 0;
	for (uint32_t i = 0; i < after && i < n; i++)
		out[n - after + i] = mx_norm(M->c, x->list[rest + 1 + i]);
}

/* Named fields `{a: p, b, ..}` into the slots of fields (by name). */
static void mx_named(struct mx *M, struct node *x, struct node **fields, uint32_t n,
		     struct node **out)
{
	for (uint32_t i = 0; i < n; i++)
		out[i] = NULL;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *fp = x->list[i];
		if (fp->kind != N_FIELD_INIT || !fp->a)
			continue;
		for (uint32_t j = 0; j < n; j++)
			if (fields[j]->name == fp->name)
				out[j] = mx_norm(M->c, fp->a);
	}
}

/* The constructor of a type with one (tuple, struct): its field types. */
static uint32_t mx_fields(struct type *s, struct type **ft)
{
	if (s->kind == TY_TUPLE) {
		for (uint32_t i = 0; i < s->n && i < 16; i++)
			ft[i] = s->list[i];
		return s->n < 16 ? s->n : 16;
	}
	if (s->kind == TY_STRUCT && s->decl && s->decl->node) {
		struct node *d = s->decl->node;
		uint32_t n = 0;
		for (uint32_t i = 0; i < d->n && n < 16; i++)
			if (d->list[i]->kind == N_FIELD)
				ft[n++] = field_type(s, d->list[i]);
		return n;
	}
	return 0;
}

/* Expands pattern x (of type s, case k) into np sub-patterns; 0 if x is not
 * that constructor (a constant, a literal: the row then covers nothing). */
static int mx_sub(struct mx *M, struct node *x, struct type *s, int k, uint32_t np,
		  struct node **out)
{
	if (s->kind == TY_TUPLE) {
		if (x->kind != N_TUPLE)
			return 0;
		mx_positional(M, x, np, out);
		return 1;
	}
	if (s->kind == TY_STRUCT) {
		if (x->kind != N_STRUCT_LIT || !x->a->decl || x->a->decl->kind != DK_STRUCT)
			return 0;
		struct node *d = s->decl->node, *fl[16];
		uint32_t n = 0;
		for (uint32_t i = 0; i < d->n && n < 16; i++)
			if (d->list[i]->kind == N_FIELD)
				fl[n++] = d->list[i];
		mx_named(M, x, fl, n, out);
		return 1;
	}
	if (case_of(x, s) != k)
		return 0;
	for (uint32_t i = 0; i < np; i++)
		out[i] = NULL;
	if (x->kind == N_CALL)
		mx_positional(M, x, np, out);
	else if (x->kind == N_STRUCT_LIT && s->kind == TY_ENUM)
		mx_named(M, x, s->decl->node->list[k]->list, np, out);
	return 1;
}

static const char *mx_join(struct mx *M, const char *a, const char *b, const char *c2)
{
	size_t n = strlen(a) + strlen(b) + strlen(c2) + 1;
	char *r = arena_alloc(M->a, n);
	snprintf(r, n, "%s%s%s", a, b, c2);
	return r;
}

/* How a witness value of case k (with sub-witnesses w) is written. */
static const char *mx_show(struct mx *M, struct type *s, int k, const char **w, uint32_t np)
{
	const char *head = "", *open = "(", *close = ")";
	struct node *fields = NULL;
	char buf[128];
	switch (s->kind) {
	case TY_ENUM: {
		struct node *v = s->decl->node->list[k];
		snprintf(buf, sizeof buf, "%s.%s", s->decl->name, v->name);
		head = buf;
		if (np && v->list[0]->name) {  /* a struct-like variant */
			fields = v;
			open = " { ";
			close = " }";
		}
		break;
	}
	case TY_OPTION: head = k == 0 ? "Some" : "None"; break;
	case TY_RESULT: head = k == 0 ? "Ok" : "Err"; break;
	case TY_BOOL: return k == 0 ? "true" : "false";
	case TY_STRUCT:
		head = s->decl->name;
		fields = s->decl->node;
		open = " { ";
		close = " }";
		break;
	default: break;
	}
	int all_wild = 1;
	for (uint32_t i = 0; i < np; i++)
		all_wild &= !strcmp(w[i], "_");
	if (s->kind == TY_ENUM && all_wild)  /* Shape.Rect, not Shape.Rect(_, _) */
		return mx_join(M, head, "", "");
	const char *r = mx_join(M, head, np || s->kind == TY_TUPLE ? open : "", "");
	int shown = 0, elided = 0;
	for (uint32_t i = 0; i < np; i++) {
		const char *name = NULL;
		if (fields) {
			name = i < fields->n ? fields->list[i]->name : NULL;
			if (!strcmp(w[i], "_")) {
				elided = 1;
				continue;
			}
		}
		r = mx_join(M, r, shown++ ? ", " : "", "");
		r = name ? mx_join(M, r, name, mx_join(M, ": ", w[i], "")) : mx_join(M, r, w[i], "");
	}
	if (fields && elided)
		r = mx_join(M, r, shown ? ", .." : "..", "");
	if (np || s->kind == TY_TUPLE)
		r = mx_join(M, r, close, "");
	return r;
}

static int mx_useful(struct mx *M, struct node ***P, uint32_t nr, struct node **q,
		     struct type **ty, uint32_t nc, const char ***wit);

/* The rows of P (and q) specialised to constructor k of s with np fields:
 * then useful() of the result. */
static int mx_spec(struct mx *M, struct node ***P, uint32_t nr, struct node **q,
		   struct type **ty, uint32_t nc, struct type *s, int k, uint32_t np,
		   struct type **pt, const char ***wit)
{
	uint32_t nn = nc - 1 + np;
	if (nn > MX_MAXCOL) {
		M->over = 1;
		return 1;
	}
	struct node ***R = arena_alloc(M->a, (nr ? nr : 1) * sizeof *R);
	uint32_t n = 0;
	for (uint32_t i = 0; i < nr; i++) {
		struct node **row = arena_alloc(M->a, (nn ? nn : 1) * sizeof *row);
		if (P[i][0] && !mx_sub(M, P[i][0], s, k, np, row))
			continue;
		if (!P[i][0])
			for (uint32_t j = 0; j < np; j++)
				row[j] = NULL;
		for (uint32_t j = 1; j < nc; j++)
			row[np + j - 1] = P[i][j];
		R[n++] = row;
	}
	struct node **qq = arena_alloc(M->a, (nn ? nn : 1) * sizeof *qq);
	if (q[0])
		mx_sub(M, q[0], s, k, np, qq);
	else
		for (uint32_t j = 0; j < np; j++)
			qq[j] = NULL;
	for (uint32_t j = 1; j < nc; j++)
		qq[np + j - 1] = q[j];
	struct type **tt = arena_alloc(M->a, (nn ? nn : 1) * sizeof *tt);
	for (uint32_t j = 0; j < np; j++)
		tt[j] = pt[j];
	for (uint32_t j = 1; j < nc; j++)
		tt[np + j - 1] = ty[j];
	const char **w = NULL;
	if (!mx_useful(M, R, n, qq, tt, nn, wit ? &w : NULL))
		return 0;
	if (wit) {
		const char **out = arena_alloc(M->a, (nc ? nc : 1) * sizeof *out);
		out[0] = mx_show(M, s, k, w, np);
		for (uint32_t j = 1; j < nc; j++)
			out[j] = w[np + j - 1];
		*wit = out;
	}
	return 1;
}

/* The rows whose first column is a wildcard, without that column. */
static int mx_default(struct mx *M, struct node ***P, uint32_t nr, struct node **q,
		      struct type **ty, uint32_t nc, const char *shown, const char ***wit)
{
	struct node ***R = arena_alloc(M->a, (nr ? nr : 1) * sizeof *R);
	uint32_t n = 0;
	for (uint32_t i = 0; i < nr; i++)
		if (!P[i][0])
			R[n++] = P[i] + 1;
	const char **w = NULL;
	if (!mx_useful(M, R, n, q + 1, ty + 1, nc - 1, wit ? &w : NULL))
		return 0;
	if (wit) {
		const char **out = arena_alloc(M->a, (nc ? nc : 1) * sizeof *out);
		out[0] = shown;
		for (uint32_t j = 1; j < nc; j++)
			out[j] = w[j - 1];
		*wit = out;
	}
	return 1;
}

/* Rows with `a | b` in the first column become one row per alternative. */
static struct node ***mx_expand(struct mx *M, struct node ***P, uint32_t *nr, uint32_t nc)
{
	uint32_t total = 0;
	for (uint32_t i = 0; i < *nr; i++) {
		struct node *alts[MAX_PATS];
		uint32_t na = 0;
		if (P[i][0])
			alternatives(P[i][0], alts, &na);
		total += na > 1 ? na : 1;
	}
	if (total == *nr)
		return P;
	struct node ***R = arena_alloc(M->a, total * sizeof *R);
	uint32_t n = 0;
	for (uint32_t i = 0; i < *nr; i++) {
		struct node *alts[MAX_PATS];
		uint32_t na = 0;
		if (P[i][0])
			alternatives(P[i][0], alts, &na);
		if (na <= 1) {
			R[n++] = P[i];
			continue;
		}
		for (uint32_t a = 0; a < na; a++) {
			struct node **row = arena_alloc(M->a, nc * sizeof *row);
			memcpy(row, P[i], nc * sizeof *row);
			row[0] = mx_norm(M->c, alts[a]);
			R[n++] = row;
		}
	}
	*nr = n;
	return R;
}

static int mx_same_literal(struct node *a, struct node *b)
{
	if (a->kind != b->kind || (a->kind != N_INT && a->kind != N_BYTE && a->kind != N_STRING &&
				   a->kind != N_MEMBER && a->kind != N_IDENT))
		return 0;
	if (a->kind == N_MEMBER || a->kind == N_IDENT)
		return a->decl && a->decl == b->decl && a->name == b->name;
	const struct source_file *f = diag_file(a->sp.file), *g = diag_file(b->sp.file);
	uint32_t la = a->sp.end - a->sp.start, lb = b->sp.end - b->sp.start;
	return la == lb && !memcmp(f->text + a->sp.start, g->text + b->sp.start, la);
}

static int mx_useful(struct mx *M, struct node ***P, uint32_t nr, struct node **q,
		     struct type **ty, uint32_t nc, const char ***wit)
{
	if (M->over || ++M->steps > MX_STEPS) {
		M->over = 1;
		return 1;
	}
	if (nc == 0) {
		if (wit)
			*wit = NULL;
		return nr == 0;
	}
	P = mx_expand(M, P, &nr, nc);
	if (q[0]) {  /* q with alternatives: useful if any alternative is */
		struct node *alts[MAX_PATS];
		uint32_t na = 0;
		alternatives(q[0], alts, &na);
		if (na > 1) {
			struct node **qq = arena_alloc(M->a, nc * sizeof *qq);
			memcpy(qq, q, nc * sizeof *qq);
			for (uint32_t a = 0; a < na; a++) {
				qq[0] = mx_norm(M->c, alts[a]);
				if (mx_useful(M, P, nr, qq, ty, nc, wit))
					return 1;
			}
			return 0;
		}
	}
	struct type *s = ty[0] ? strip_refs(ty[0]) : t_error;
	if (s->kind == TY_ERROR || s->kind == TY_NEVER)
		return 0;   /* nothing to cover */
	uint32_t ncs = ncases(s);
	struct type *pt[16] = {0};

	if (s->kind == TY_TUPLE || (s->kind == TY_STRUCT && s->decl && s->decl->node)) {
		int wild = !q[0];
		for (uint32_t i = 0; i < nr && wild; i++)
			wild = !P[i][0];
		if (wild)
			return mx_default(M, P, nr, q, ty, nc, "_", wit);
		uint32_t np = mx_fields(s, pt);
		struct node *scratch[16];
		if (q[0] && !mx_sub(M, q[0], s, 0, np, scratch))  /* a constant */
			return mx_default(M, P, nr, q, ty, nc, "_", wit);
		return mx_spec(M, P, nr, q, ty, nc, s, 0, np, pt, wit);
	}
	if (ncs) {
		if (q[0]) {
			int k = case_of(q[0], s);
			if (k < 0)  /* a constant: only wildcard rows are known to cover it */
				return mx_default(M, P, nr, q, ty, nc, "_", wit);
			uint32_t np = case_payload(s, (uint32_t)k, pt);
			return mx_spec(M, P, nr, q, ty, nc, s, k, np, pt, wit);
		}
		/* q is a wildcard: is every case named in the first column? */
		uint8_t named[256] = {0};
		uint32_t nnamed = 0;
		for (uint32_t i = 0; i < nr; i++) {
			int k = P[i][0] ? case_of(P[i][0], s) : -1;
			if (k >= 0 && k < 256 && !named[k]) {
				named[k] = 1;
				nnamed++;
			}
		}
		if (nnamed == ncs || ncs > 256) {
			for (uint32_t k = 0; k < ncs; k++) {
				uint32_t np = case_payload(s, k, pt);
				if (mx_spec(M, P, nr, q, ty, nc, s, (int)k, np, pt, wit))
					return 1;
			}
			return 0;
		}
		/* Some case is never named: only the wildcard rows can cover it. */
		uint32_t miss = 0;
		while (named[miss])
			miss++;
		const char *w[16];
		uint32_t np = case_payload(s, miss, pt);
		for (uint32_t j = 0; j < np; j++)
			w[j] = "_";
		return mx_default(M, P, nr, q, ty, nc, mx_show(M, s, (int)miss, w, np), wit);
	}
	if (s->kind == TY_ARRAY && !q[0] && nc == 1) {
		struct node *pats[MAX_PATS];
		uint32_t n = 0;
		for (uint32_t i = 0; i < nr && n < MAX_PATS; i++) {
			if (!P[i][0])
				return 0;
			pats[n++] = P[i][0];
		}
		if (slice_covered(M->c, pats, n, s->a))
			return 0;
		if (wit) {
			const char **out = arena_alloc(M->a, sizeof *out);
			out[0] = "_";
			*wit = out;
		}
		return 1;
	}
	if (q[0]) {  /* a literal: the rows with a wildcard or the same literal */
		struct node ***R = arena_alloc(M->a, (nr ? nr : 1) * sizeof *R);
		uint32_t n = 0;
		for (uint32_t i = 0; i < nr; i++)
			if (!P[i][0] || mx_same_literal(P[i][0], q[0]))
				R[n++] = P[i];
		for (uint32_t i = 0; i < n; i++)
			R[i] = R[i] + 1;
		return mx_useful(M, R, n, q + 1, ty + 1, nc - 1, NULL);
	}
	return mx_default(M, P, nr, q, ty, nc, "_", wit);
}

/* Is a value of type t matched by none of the patterns? The first missing
 * value is written to *wit (as Gyr source, "_" for "anything"). */
static int mx_missing(struct mx *M, struct node **pats, uint32_t n, struct type *t,
		      const char **wit)
{
	struct node ***P = arena_alloc(M->a, (n ? n : 1) * sizeof *P);
	for (uint32_t i = 0; i < n; i++) {
		P[i] = arena_alloc(M->a, sizeof **P);
		P[i][0] = mx_norm(M->c, pats[i]);
	}
	struct node *q[1] = {NULL};
	struct type *ty[1] = {t};
	const char **w = NULL;
	int u = mx_useful(M, P, n, q, ty, 1, &w);
	*wit = u && w ? w[0] : "_";
	return u;
}

/* Slices: [] and [x, ..] cover every length. lens[k]: length k covered;
 * from: lengths from this one on are covered by a rest pattern. */
static int slice_covered(struct tc *c, struct node **pats, uint32_t n, struct type *el)
{
	char lens[64] = {0};
	uint32_t from = UINT32_MAX;
	for (uint32_t a = 0; a < n; a++) {
		struct node *x = pats[a];
		if (x->kind != N_ARRAY)
			continue;
		uint32_t fixed = 0;
		int rest = 0, refut = 0;
		for (uint32_t i = 0; i < x->n; i++) {
			if (x->list[i]->kind == N_REST)
				rest = 1;
			else if (refutable(c, x->list[i], el))
				refut = 1;
			else
				fixed++;
		}
		if (refut)
			continue;
		if (rest && fixed < from)
			from = fixed;
		else if (!rest && fixed < 64)
			lens[fixed] = 1;
	}
	if (from == UINT32_MAX)
		return 0;
	for (uint32_t k = 0; k < from && k < 64; k++)
		if (!lens[k])
			return 0;
	return 1;
}

static void exhaustive(struct tc *c, struct node *m, struct type *t)
{
	struct type *s = strip_refs(t);
	arena a = {0};
	struct mx M = {c, &a, 0, 0};
	struct node *pats[MAX_PATS];
	uint32_t n = 0;
	/* Each arm against the unguarded arms above it (a guard can fail). */
	for (uint32_t i = 0; i < m->n && n < MAX_PATS && !M.over; i++) {
		struct node *arm = m->list[i];
		struct node ***P = arena_alloc(&a, (n ? n : 1) * sizeof *P);
		for (uint32_t j = 0; j < n; j++) {
			P[j] = arena_alloc(&a, sizeof **P);
			P[j][0] = mx_norm(c, pats[j]);
		}
		struct node *q[1] = {mx_norm(c, arm->a)};
		struct type *ty[1] = {t};
		if (!mx_useful(&M, P, n, q, ty, 1, NULL) && !M.over) {
			error_at(arm->a->sp, "this arm can never match: the arms above it cover "
				 "every value it matches");
			arena_free(&a);
			return;
		}
		if (!arm->b)
			pats[n++] = arm->a;
	}
	const char *wit = "_";
	int miss = !M.over && mx_missing(&M, pats, n, t, &wit);
	if (M.over)
		error_at(m->sp, "match on %s is too large to check for missing cases; add a '_' "
			 "arm", tys(s));
	else if (miss && s->kind == TY_ARRAY)
		error_at(m->sp, "match on %s does not cover every length; add a '_' arm", tys(s));
	else if (miss && !strcmp(wit, "_"))
		error_at(m->sp, "match on %s needs a '_' arm: its values cannot all be listed",
			 tys(s));
	else if (miss && ncases(s)) {
		/* Every missing case, as before: one witness per case. */
		char all[400] = "";
		size_t len = 0;
		struct type *pt[16];
		for (uint32_t k = 0; k < ncases(s) && len < sizeof all; k++) {
			struct node ***P = arena_alloc(&a, (n ? n : 1) * sizeof *P);
			for (uint32_t j = 0; j < n; j++) {
				P[j] = arena_alloc(&a, sizeof **P);
				P[j][0] = mx_norm(c, pats[j]);
			}
			struct node *q[1] = {NULL};
			struct type *ty[1] = {t};
			const char **w = NULL;
			uint32_t np = case_payload(s, k, pt);
			if (mx_spec(&M, P, n, q, ty, 1, s, (int)k, np, pt, &w))
				len += (size_t)snprintf(all + len, sizeof all - len, "%s%s",
							len ? ", " : "", w[0]);
		}
		error_at(m->sp, "match on %s does not cover %s", tys(s), all);
	} else if (miss) {
		error_at(m->sp, "match on %s does not cover %s", tys(s), wit);
	}
	arena_free(&a);
}

static struct type *match_expr(struct tc *c, struct node *x, struct type *want)
{
	struct type *rt;
	if (reflect_match(c, x, want, &rt))
		return rt;
	int discard = c->discard_branches;
	c->discard_branches = 0;
	struct type *st = expr(c, x->a, NULL);
	struct type *res = NULL;
	untyped_operand(x->a, st, "match v");  /* its patterns still check */
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *arm = x->list[i];
		bind_pattern(c, arm->a, st);
		if (arm->b)
			expect(c, arm->b, t_bool);
		struct type *t;
		if (discard) {   /* a statement: each arm's value is dropped */
			struct node *e = arm->c;
			while (e->kind == N_PAREN)
				e = e->a;
			c->discard_branches = branches_discarded(e);
			t = discarded_block(c, arm->c);
			c->discard_branches = 0;
			if (arm->c->kind != N_BLOCK)
				dropped_future(arm->c, t);
			arm->ty = t;
			res = res && res->kind == TY_NEVER && t->kind == TY_NEVER ? t_never
				: !res ? (t->kind == TY_NEVER ? t_never : t_unit) : t_unit;
			continue;
		}
		t = expr(c, arm->c, want ? want : (res && res->kind != TY_INTLIT ? res : NULL));
		arm->ty = t;
		res = join(c, arm->c, res, t);
	}
	exhaustive(c, x, st);
	return res ? res : t_never;
}

static struct type *select_expr(struct tc *c, struct node *x, struct type *want)
{
	if (!c->is_async)
		error_at(x->sp, "'select' is only allowed in an async fn");
	struct type *res = NULL;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *arm = x->list[i];
		struct type *ft = expr(c, arm->b, NULL);
		struct type *in = t_error;
		if (ft->kind == TY_FUTURE || ft->kind == TY_HANDLE)
			in = ft->a;
		else if (ft->kind != TY_ERROR)
			error_at(arm->b->sp, "a select arm needs a future, found %s", tys(ft));
		bind_pattern(c, arm->a, in);
		struct type *t = expr(c, arm->c, want);
		res = join(c, arm->c, res, t);
	}
	return res ? res : t_never;
}

/* ---- statements ---------------------------------------------------------- */

/* Does an untyped `let x = init` (or var) bind init's value rather than
 * the reference init is (docs/concept.md, References)? References are
 * transparent, so a name or field that is a plain reference to a scalar
 * (an integer, bool, float, bits value or unit quantity) is read as
 * that scalar, and the binding is a copy that later writes through the
 * reference do not change. A reference written as one (&x, &mut x), a
 * call's result (a function that hands out a reference means it), a
 * relative link, and a reference to an aggregate or slice (a view) stay
 * references. */
static int copies_through(struct node *init, const struct type *v)
{
	while (init->kind == N_PAREN)
		init = init->a;
	if (init->kind != N_IDENT && init->kind != N_MEMBER && init->kind != N_INDEX &&
	    init->kind != N_SELF)
		return 0;
	if (!v || v->kind != TY_REF || v->b || !v->a)
		return 0;
	switch (v->a->kind) {
	case TY_INT:
		return !(v->a->flags & INT_VAR);
	case TY_BOOL: case TY_FLOAT: case TY_UNITQ: case TY_BITS:
		return 1;
	default:
		return 0;
	}
}

static void local_binding(struct tc *c, struct node *x)
{
	struct type *t = x->b ? ty_expr(c, x->b) : NULL;
	if (x->d && x->op != TOK_KW_STATIC && x->op != TOK_KW_CONST)
		error_at(x->d->sp, "'in %s' places statics and constants; a local lives on the "
			 "stack", x->d->name);
	struct type *v = x->c ? expr(c, x->c, t) : t;
	if (t && x->c)
		coerce(c, x->c, v, t);
	if (!t && x->c && x->a->kind == N_IDENT && copies_through(x->c, v))
		t = v->a;  /* let start = i, i: &mut usize: start is i's value now */
	if (!t)
		t = v ? v : t_error;
	if (x->c && x->c->kind == N_UNDEFINED && !x->b)
		t = t_error;
	if (x->op == TOK_KW_VAR && t->kind == TY_INTLIT && x->a->kind == N_IDENT)
		error_at(x->a->sp, "'%s' needs a type: an integer literal has no width; write "
			 "'var %s: u8 = ...'", x->a->name, x->a->name);
	if ((x->op == TOK_KW_LET || (x->op == TOK_KW_VAR && t->kind != TY_INTLIT)) && x->c &&
	    !x->b && untyped_binding(x->a, x->c, t, x->op == TOK_KW_VAR ? "var" : "let", 0))
		t = t_error;  /* reported once, at the value, not again at each use */
	if (refutable(c, x->a, t))
		error_at(x->a->sp, "this pattern can fail; use 'if let' or 'match'");
	if (x->n) {  /* max = N: the bound of a growing array (docs/stacks.md §2) */
		struct node *m = x->list[0];
		while (m->kind == N_PAREN)
			m = m->a;
		expect(c, x->list[0], t_usize);
		struct decl *md = m->kind == N_IDENT || m->kind == N_MEMBER ? m->decl : NULL;
		while (md && md->kind == DK_IMPORT)
			md = md->target;
		if (t->kind != TY_ARRAY || (t->sub != ARR_GROW && t->sub != ARR_SHRINK)) {
			if (t->kind != TY_ERROR)
				error_at(m->sp, "'max =' bounds a growing array ([T; >..] or [T; >..<]), "
					 "not %s", tys(t));
		} else if (m->kind != N_INT && !(m->kind == N_UNARY && m->op == TOK_KW_COMPTIME) && !(md && md->kind == DK_CONST)) {
			error_at(m->sp, "'max =' needs a constant: a literal, a const or comptime");
		}
	}
	if (c->in_lambda && x->op != TOK_KW_STATIC && x->op != TOK_KW_CONST && t->kind == TY_ARRAY &&
	    (t->sub == ARR_GROW || t->sub == ARR_SHRINK))
		error_at(x->a->sp, "a growing array cannot be declared in a local fn, which is "
			 "expanded at each call; declare it in the enclosing function and push "
			 "onto it here");
	bind_pattern(c, x->a, t);
	int mut = x->op == TOK_KW_VAR || (x->op == TOK_KW_STATIC && (x->flags & NF_VAR));
	if (is_binding_ident(x->a))
		x->a->decl->mut = mut;
	else if (mut && x->op == TOK_KW_VAR)
		var_names(x->a);  /* var (a, b) = …: a and b are both var */
	/* let f = fn(…) { … }, a local fn, let g = f: calls of the name expand
	 * the literal (docs/concept.md, function values) */
	struct node *lv = x->c;
	while (lv && lv->kind == N_PAREN)
		lv = lv->a;
	if (is_binding_ident(x->a) && lv && x->op == TOK_KW_LET && lv->kind == N_STRUCT_LIT)
		x->a->decl->literal = lv;
	if (is_binding_ident(x->a) && lv && x->op != TOK_KW_STATIC && x->op != TOK_KW_CONST)
		x->a->decl->lambda = lv->kind == N_TRAILING && lv->op == TOK_KW_FN ? lv
			: lv->kind == N_IDENT && lv->decl ? lv->decl->lambda : NULL;
	x->ty = t_unit;
}

/* The names a `var` tuple pattern binds, `var (w, (dev, n)) = …`, made
 * assignable as a `var` name is. */
static void var_names(struct node *p)
{
	while (p && p->kind == N_PAREN)
		p = p->a;
	if (!p)
		return;
	if (is_binding_ident(p)) {
		p->decl->mut = 1;
		if (p->decl->ty && p->decl->ty->kind == TY_INTLIT)
			error_at(p->sp, "'%s' needs a type: an integer literal has no width; write "
				 "the pattern's type, 'var (a, b): (u8, u8) = ...'", p->name);
		return;
	}
	if (p->kind == N_TUPLE)
		for (uint32_t i = 0; i < p->n; i++)
			var_names(p->list[i]);
}

static void assign(struct tc *c, struct node *x)
{
	/* `_ = v`: v is evaluated and dropped, on purpose (docs/async.md
	 * §10.1): how a future is dropped without the error of a bare call.
	 * An affine value cannot be dropped this way. */
	if (x->op == TOK_EQ && x->a->kind == N_IDENT && x->a->name == c->underscore) {
		struct type *t = expr(c, x->b, NULL);
		x->a->ty = t;
		dropped_untyped(x->b, t);
		if (type_is_affine(t))
			error_at(x->b->sp, "%s is affine and cannot be dropped with '_ ='; pass it on, close "
				 "it or call .leak()", tys(t));
		return;
	}
	struct type *tt = expr(c, x->a, NULL);
	int op = compound_op(x->op);
	if (op) {
		struct type *t = operands(c, x, x->a, x->b, NULL, op);
		arith_ok(x, t, op);
		/* r += v for r: &mut T stores through r, as r = r + v does */
		if (tt->kind == TY_REF && !tt->b && (tt->sub & REF_MUT) && tt->name != sp_flash &&
		    tt->name != sp_eeprom && !is_varenum(tt->a))
			return;
		if (tt->kind == TY_REF && !tt->b && !(tt->sub & REF_MUT) && !is_varenum(tt->a)) {
			error_at(x->a->sp, "cannot write through %s: it is a shared reference; take a "
				 "&mut %s", tys(tt), tys(tt->a));
			return;
		}
		check_writable(c, x->a, "assign to");
		return;
	}
	/* r = v for r: &mut T rebinds r when v is a reference, and stores
	 * through it when v is a T. */
	if (tt->kind == TY_REF && !tt->b) {
		struct type *v = expr(c, x->b, tt);
		if (assignable(v, tt) && v->kind == TY_REF) {
			check_writable(c, x->a, "assign to");
			return;
		}
		if (!(tt->sub & REF_MUT)) {
			coerce(c, x->b, v, tt);
			check_writable(c, x->a, "assign to");
			return;
		}
		if (is_varenum(tt->a)) {
			error_at(x->sp, "a variable-mode value never changes variant: write its payload "
				 "fields in place (match %s { %s.V { f } => f = … })",
				 x->a->kind == N_IDENT ? x->a->name : "it", tt->a->name);
			return;
		}
		if (tt->name == sp_flash || tt->name == sp_eeprom) {
			error_at(x->a->sp, tt->name == sp_flash
				 ? "cannot assign through a &flash reference: flash is read-only"
				 : "cannot assign through a &eeprom reference; write EEPROM with "
				   "eeprom.write");
			return;
		}
		coerce(c, x->b, v, tt->a);
		return;
	}
	expect(c, x->b, tt);
	check_writable(c, x->a, "assign to");
}

static int is_value_stmt(struct node *s)
{
	return s->kind != N_BINDING && s->kind != N_ASSIGN && s->kind != N_WHILE &&
	       s->kind != N_FOR && s->kind != N_OPAQUE;
}

/* A statement whose value, a future, nobody takes (docs/async.md
 * §10.1): a call of an async fn or an async trait method that is not
 * awaited, blocked on, spawned, bound or passed on would never run. */
static void dropped_future(struct node *s, struct type *t)
{
	dropped_untyped(s, t);
	while (s->kind == N_PAREN)
		s = s->a;
	if (!t || t->kind != TY_FUTURE || s->kind != N_CALL)
		return;
	const struct node *callee = s->a;
	while (callee && callee->kind == N_INST)
		callee = callee->a;
	const char *name = callee && (callee->kind == N_IDENT || callee->kind == N_MEMBER)
		? callee->name : NULL;
	error_at(s->sp, "the future of %s is dropped: await it, call .block() on it, or spawn it",
		 name ? name : "this call");
}

/* A block whose value nobody takes (a unit or never function's body, a
 * loop's body, an if without else): its last statement is a statement. */
static struct type *discarded_block(struct tc *c, struct node *x)
{
	struct type *t = block_in(c, x, NULL, 1);
	if (x && x->kind == N_BLOCK && x->n && is_value_stmt(x->list[x->n - 1]))
		dropped_future(x->list[x->n - 1], x->list[x->n - 1]->ty);
	return t;
}

/* An if with an else, or a match, whose value nobody takes: its branches
 * are statements, checked as a unit function's body is, so that one
 * ending in a call whose result is not wanted (gui.col(ui, gap), an id)
 * need not agree with another that ends in none. */
static int branches_discarded(const struct node *s)
{
	while (s && s->kind == N_PAREN)
		s = s->a;
	return s && ((s->kind == N_IF && s->c) || s->kind == N_MATCH);
}

static struct type *block_in(struct tc *c, struct node *x, struct type *want, int discard)
{
	if (!x)
		return t_unit;
	if (x->kind != N_BLOCK)
		return expr(c, x, want);
	int diverged = 0;
	struct type *t = t_unit;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *s = x->list[i];
		if (i + 1 == x->n && is_value_stmt(s) && !(discard && branches_discarded(s)) &&
		    !(want && want->kind == TY_UNIT && branches_discarded(s))) {
			t = want ? expect(c, s, want) : expr(c, s, NULL);
			if (want && want->kind == TY_UNIT)
				dropped_future(s, s->ty);
			break;
		}
		c->discard_branches = branches_discarded(s);
		struct type *st = expr(c, s, NULL);
		c->discard_branches = 0;
		dropped_future(s, st);
		if (st->kind == TY_NEVER)
			diverged = 1;
	}
	t = diverged ? t_never : t;
	x->ty = t;
	return t;
}

static struct type *block(struct tc *c, struct node *x, struct type *want)
{
	return block_in(c, x, want, 0);
}

/* ---- expressions --------------------------------------------------------- */

/* Is fn a program's async fn main: `async fn main` of the root module, or
 * the block of a core whose program starts at one (docs/cores.md §1)? */
static int is_async_main(const struct module *mod, const struct node *fn)
{
	return mod && !strcmp(mod->name, "main") && fn->name && (fn->flags & NF_ASYNC) &&
	       (!strcmp(fn->name, "main") || (fn->kind == N_FN && fn->op == TOK_KW_CORE));
}

/* Does a value of type t hold a reference? (A `return … from` value may
 * not: it outlives every frame it leaves, docs/calls.md §5.) */
static int holds_ref(const struct type *t, int depth)
{
	if (!t || depth > 16)
		return 0;
	switch (t->kind) {
	case TY_REF:
		return 1;
	case TY_ARRAY: case TY_OPTION:
		return holds_ref(t->a, depth + 1);
	case TY_RESULT:
		return holds_ref(t->a, depth + 1) || holds_ref(t->b, depth + 1);
	case TY_OPAQUE:
		if (!strcmp(t->name, "Str"))
			return 1;
		/* fall through */
	case TY_TUPLE:
		for (uint32_t i = 0; i < t->n; i++)
			if (holds_ref(t->list[i], depth + 1))
				return 1;
		return 0;
	case TY_STRUCT: case TY_ENUM: {
		const struct node *sn = t->decl ? t->decl->node : NULL;
		for (uint32_t i = 0; sn && i < sn->n; i++) {
			const struct node *m = sn->list[i];
			if (m->kind == N_FIELD && m->a && holds_ref(m->a->ty, depth + 1))
				return 1;
			for (uint32_t k = 0; m->kind == N_VARIANT && k < m->n; k++) {
				const struct node *f = m->list[k];
				const struct node *ty = f->kind == N_FIELD ? f->a : f;
				if (ty && holds_ref(ty->ty, depth + 1))
					return 1;
			}
		}
		return 0;
	}
	default:
		return 0;
	}
}

/* `return e from f` (docs/calls.md §5): f is a function with a body and
 * no type parameters; e has f's result type R, or, when R is
 * Result<T, E>, the type E, which returns Err(e) (x->op = 1 records it);
 * what it carries holds no reference. Whether the return can reach an
 * active f is calls_check()'s. */
static void return_from(struct tc *c, struct node *x)
{
	struct node *fx = x->b;
	while (fx && fx->kind == N_PAREN)
		fx = fx->a;
	struct decl *d = fx && (fx->kind == N_IDENT || fx->kind == N_MEMBER) ? fx->decl : NULL;
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	x->op = 0;
	if (!d || d->kind != DK_FN || !d->node) {
		error_at(x->b->sp, "'return ... from' names the function to return from");
		if (x->a)
			expr(c, x->a, NULL);
		return;
	}
	struct type *ft = decl_type(c, d);
	if (d->node->a && d->node->a->n) {
		error_at(x->b->sp, "'return ... from' cannot name the generic function '%s': which "
			 "instance is active is not known where it returns", d->name);
		ft = NULL;
	} else if (!d->node->c) {
		error_at(x->b->sp, "'return ... from' cannot name '%s', which has no body", d->name);
		ft = NULL;
	}
	if (!ft || ft->kind != TY_FN) {
		if (x->a)
			expr(c, x->a, NULL);
		return;
	}
	fx->ty = ft;
	struct type *r = ft->a, *carried = r;
	if (!x->a) {
		if (r->kind != TY_UNIT && r->kind != TY_ERROR)
			error_at(x->sp, "'return from %s' needs a value of type %s", d->name, tys(r));
		return;
	}
	struct type *t = expr(c, x->a, r);
	if (t->kind == TY_ERROR || r->kind == TY_ERROR)
		return;
	if (!assignable(t, r) && r->kind == TY_RESULT && assignable(t, r->b)) {
		coerce(c, x->a, t, r->b);
		x->op = 1;  /* Err(e) */
		carried = r->b;
	} else if (!assignable(t, r)) {
		if (r->kind == TY_RESULT)
			error_at(x->a->sp, "'return ... from %s' needs %s or its error %s, found %s",
				 d->name, tys(r), tys(r->b), tys(t));
		else
			coerce(c, x->a, t, r);
		return;
	} else {
		coerce(c, x->a, t, r);
	}
	if (holds_ref(carried, 0))
		error_at(x->a->sp, "'return ... from %s' cannot carry %s, which holds a reference: "
			 "it outlives every frame it leaves", d->name, tys(carried));
}

/* Is x a call of a generic fn by its name, without type arguments? */
static int generic_call(const struct node *x)
{
	const struct decl *d = named_callee(x);
	return d && d->kind == DK_FN && d->node && d->node->a && d->node->a->n;
}

static struct type *expr1(struct tc *c, struct node *x, struct type *want)
{
	struct loopctx lc;
	struct type *t;
	switch (x->kind) {
	case N_INT:
		if (want && (want->kind == TY_INT || has_int_bound(want)))
			return coerce(c, x, t_intlit, want) ? want : t_error;
		return t_intlit;
	case N_DECIMAL:
		if (want && want->kind == TY_FLOAT)
			return want;
		if (want && want->kind == TY_INT && (want->flags & INT_FIXED)) {
			/* 21.5 as a q<8,8>: rounded to the nearest step (docs/bytes.md §4) */
			int64_t ip = 0;
			const struct source_file *f = diag_file(x->sp.file);
			for (const char *p = f->text + x->sp.start, *e = f->text + x->sp.end;
			     p < e && *p != '.' && ip < INT64_C(1) << 62; p++)
				if (*p >= '0' && *p <= '9')
					ip = ip * 10 + (*p - '0');
			if (!int_fits(want, ip + 1, 0) && !int_fits(want, ip, 0)) {
				error_at(x->sp, "%.*s does not fit in %s", (int)(x->sp.end - x->sp.start),
					 f->text + x->sp.start, tys(want));
				return t_error;
			}
			return want;
		}
		error_at(x->sp, "a decimal literal needs a unit or a float type, as in 3.3.v()");
		return t_error;
	case N_STRING: case N_BYTES:
		return string(c, x, want);
	case N_BYTE:
		return t_u8;
	case N_BOOL:
		return t_bool;
	case N_UNDEFINED:
		if (want)
			return want;
		error_at(x->sp, "'undefined' needs a type: write 'var x: T = undefined'");
		return t_error;
	case N_IDENT:
		return ident(c, x, want);
	case N_SELF:
		return t_error;
	case N_PAREN:
		return expr(c, x->a, want);
	case N_TUPLE: {
		struct type *el[16];
		uint32_t n = x->n < 16 ? x->n : 16;
		for (uint32_t i = 0; i < n; i++)
			el[i] = expr(c, x->list[i],
				     want && want->kind == TY_TUPLE && i < want->n ? want->list[i] : NULL);
		return t_tuple(el, n);
	}
	case N_ARRAY:
		return array_lit(c, x, want);
	case N_ARRAY_REPEAT: {
		struct type *arr = want && want->kind == TY_ARRAY ? want : NULL;
		struct type *el = expr(c, x->a, arr ? arr->a : NULL);
		int64_t n = 0;
		if (const_int(c, x->b, &n, NULL) != 0 || n < 0) {
			expr(c, x->b, t_usize);
			if (arr)
				return arr;
			error_at(x->b->sp, "the repeat count must be a constant");
			return t_error;
		}
		x->b->ty = t_usize;
		if (arr && arr->sub == ARR_FIXED && !arr->decl && arr->len != (uint32_t)n)
			error_at(x->sp, "the array has %lld elements but %s needs %u", (long long)n,
				 tys(arr), arr->len);
		return arr ? arr : t_array(el, ARR_FIXED, (uint32_t)n, NULL);
	}
	case N_STRUCT_LIT:
		return struct_lit(c, x, want);
	case N_BINARY:
		return binary(c, x, want);
	case N_UNARY:
		return unary(c, x, want);
	case N_CAST:
		return cast(c, x);
	case N_RANGE: {
		struct type *e = NULL;
		if (x->a)
			e = strip_refs(expr(c, x->a, NULL));
		if (x->b) {
			struct type *h = strip_refs(expr(c, x->b, e && e->kind != TY_INTLIT ? e : NULL));
			e = e ? join(c, x, e, h) : h;
		}
		if (e && !is_int(e) && e->kind != TY_ERROR && !has_int_bound(e))
			error_at(x->sp, "a range needs integers, not %s", tys(e));
		return t_wrap(TY_RANGE, e ? e : t_error);
	}
	case N_TRY: {
		struct type *ret = c->ret;
		/* `let c: Config = json.decode(v)?`: what is wanted of the value
		 * tells a generic call its type */
		t = expr(c, x->a, want && x->a->kind == N_CALL && generic_call(x->a) && ret &&
			 ret->kind == TY_RESULT ? t_result(want, ret->b) : NULL);
		if (t->kind == TY_ERROR)
			return t_error;
		if (t->kind == TY_OPTION) {
			error_at(x->sp, "'?' applies to a Result; turn the Option into one with "
				 ".ok_or(e)");
			return t->a;
		}
		if (t->kind != TY_RESULT) {
			error_at(x->sp, "'?' applies to a Result, not %s", tys(t));
			return t_error;
		}
		if (!ret || (ret->kind != TY_RESULT && ret->kind != TY_ERROR))
			error_at(x->sp, "'?' returns early with the error, but the enclosing function "
				 "returns %s, not a Result", ret ? tys(ret) : "no value");
		else if (ret->kind == TY_RESULT && !ty_match(ret->b, t->b))
			error_at(x->sp, "'?' would return the error %s, but the function returns %s",
				 tys(t->b), tys(ret));
		return t->a;
	}
	case N_CALL: {
		struct type *ct = call(c, x, want);
		/* a sleep that resets the part on waking does not return
		 * (docs/power.md §2) */
		return ct && ct->kind == TY_UNIT && power_call_resets(c->p, x) ? t_never : ct;
	}
	case N_MEMBER:
		return member(c, x, want);
	case N_INDEX:
		return index_expr(c, x);
	case N_INST: {  /* f<T> as a value: explicit generic arguments */
		t = expr(c, x->a, NULL);
		struct decl *d = x->a->decl;
		while (d && d->kind == DK_IMPORT && d->target)
			d = d->target;
		if (t->kind == TY_FN && d && d->kind == DK_FN && d->node->a) {
			struct type *ga[16];
			uint32_t n = x->n < 16 ? x->n : 16;
			for (uint32_t i = 0; i < n; i++)
				ga[i] = type_arg(c, x->list[i]);
			if (n != d->node->a->n) {
				error_at(x->sp, "'%s' takes %u type argument%s, found %u", d->name,
					 d->node->a->n, d->node->a->n == 1 ? "" : "s", n);
				return t_error;
			}
			if (reflect_template(d)) {
				struct decl *fd = reflect_instance(c, d, ga, n, x->sp);
				return fd ? to_instance(x, fd) : t_error;
			}
			return subst(t, d->node->a, ga, n);
		}
		return t_error;
	}
	case N_BLOCK:
		return block(c, x, want);
	case N_BINDING:
		local_binding(c, x);
		return t_unit;
	case N_ASSIGN:
		assign(c, x);
		return t_unit;
	case N_RETURN:
		if (x->b && c->in_lambda) {
			error_at(x->sp, "'return … from' cannot be written in a local fn: it returns from "
				 "the local fn, which is expanded where it is called");
			if (x->a)
				expr(c, x->a, NULL);
			return t_never;
		}
		if (x->b) {
			return_from(c, x);
			return t_never;
		}
		if (x->a) {
			if (c->ret)
				expect(c, x->a, c->ret);
			else
				expr(c, x->a, NULL);
		} else if (c->ret && c->ret->kind != TY_UNIT && c->ret->kind != TY_ERROR) {
			error_at(x->sp, "'return' needs a value of type %s", tys(c->ret));
		}
		return t_never;
	case N_BREAK:
		if (c->loop && c->loop->unrolled) {
			error_at(x->sp, "'break' cannot leave a loop over a type's fields or variants: its "
				 "body is compiled once for each, not run in a loop");
			return t_never;
		}
		if (!c->loop) {
			error_at(x->sp, "'break' outside a loop");
			return t_never;
		}
		c->loop->breaks = 1;
		if (x->a) {
			if (!c->loop->value_ok) {
				error_at(x->sp, "only 'loop' can break with a value");
				expr(c, x->a, NULL);
			} else {
				t = expr(c, x->a, c->loop->brk);
				c->loop->brk = c->loop->brk ? join(c, x->a, c->loop->brk, t) : t;
			}
		} else if (c->loop->value_ok) {
			c->loop->brk = c->loop->brk ? join(c, x, c->loop->brk, t_unit) : t_unit;
		}
		return t_never;
	case N_CONTINUE:
		if (c->loop && c->loop->unrolled)
			error_at(x->sp, "'continue' cannot leave a loop over a type's fields or variants: "
				 "its body is compiled once for each, not run in a loop; use an if");
		if (!c->loop)
			error_at(x->sp, "'continue' outside a loop");
		return t_never;
	case N_IF:
		return if_expr(c, x, want);
	case N_WHILE:
		cond(c, x->a);
		loop_body(c, x->b, 0, &lc);
		return t_unit;
	case N_FOR: {
		if (reflect_for(c, x, &t))
			return t;
		struct type *it = expr(c, x->b, NULL);
		char then[96];
		snprintf(then, sizeof then, "for %s in xs", x->a->kind == N_IDENT ? x->a->name : "x");
		if (untyped_value(x->b, it, "let", "xs", then))
			it = t_error;
		if (x->d) {   /* for i, x in xs: i counts the elements from 0 */
			if (strip_refs(it)->kind == TY_RANGE)
				error_at(x->d->sp, "a range has no index besides its counter; write "
					 "for %s in a..b", x->a->kind == N_IDENT ? x->a->name : "i");
			bind_pattern(c, x->d, t_usize);
		}
		bind_pattern(c, x->a, element_of(c, x->b, it));
		loop_body(c, x->c, 0, &lc);
		return t_unit;
	}
	case N_LOOP:
		t = loop_body(c, x->a, 1, &lc);
		return lc.breaks ? (t ? t : t_unit) : t_never;
	case N_MATCH:
		return match_expr(c, x, want);
	case N_SELECT:
		return select_expr(c, x, want);
	case N_SPAWN: {
		/* Result<Handle<T>, Busy<f>>: Busy hands the arguments back when
		 * no slot is free (docs/async.md §6). */
		struct node *saved = c->spawn_call;
		c->spawn_call = x->a;
		c->spawn_busy = NULL;
		t = expr(c, x->a, NULL);
		struct type *busy = c->spawn_busy ? c->spawn_busy : t_error;
		c->spawn_call = saved;
		{
			/* async fn main is the first task (doc.pdf); nothing spawns
			 * it, so its once-run spawns are always Ok (docs/async.md §6). */
			struct node *cal = x->a->kind == N_CALL ? x->a->a : x->a;
			struct decl *cd = cal && (cal->kind == N_IDENT || cal->kind == N_MEMBER)
				? cal->decl : NULL;
			if (cd && cd->kind == DK_FN && cd->node && cd->mod && is_async_main(cd->mod, cd->node))
				error_at(x->sp, "async fn main is the program's first task; it cannot be "
					 "spawned");
		}
		if (t->kind == TY_FUTURE)
			return t_result(t_wrap(TY_HANDLE, t->a), busy);
		if (t->kind != TY_ERROR) {
			struct node *cal = x->a->kind == N_CALL ? x->a->a : x->a;
			const char *nm = cal->kind == N_IDENT || cal->kind == N_MEMBER ? cal->name : NULL;
			if (nm)
				error_at(x->sp, "spawn needs a call of an async fn; '%s' is not async", nm);
			else
				error_at(x->sp, "spawn needs a call of an async fn");
		}
		return t_error;
	}
	case N_LET_COND:
		cond(c, x);
		return t_bool;
	case N_OPAQUE:
		return t_unit;
	case N_NAMED_ARG:
		expr(c, x->a, NULL);
		return t_error;
	case N_TRAILING:
		if (x->op == TOK_KW_FN)
			return fn_lit(c, x);
		trailing(c, x, NULL);
		return t_error;
	default:
		return t_error;
	}
}

static struct type *expr(struct tc *c, struct node *x, struct type *want)
{
	if (!x)
		return t_unit;
	c->want_lost = want && want->kind == TY_ERROR;
	if (c->want_lost)
		want = NULL;
	struct type *t = expr1(c, x, want);
	if (!t)
		t = t_error;
	x->ty = t;
	return t;
}

struct type *check_expr(struct tc *c, struct node *x, struct type *want)
{
	return expr(c, x, want);
}

struct type *check_dropped(struct tc *c, struct node *x)
{
	return discarded_block(c, x);
}

/* ---- entry points -------------------------------------------------------- */

static void init_spaces(struct tc *c)
{
	sp_ram = iname(c, "ram");
	sp_flash = iname(c, "flash");
	sp_eeprom = iname(c, "eeprom");
}

struct type *check_init(struct tc *c, struct node *init, struct type *want)
{
	init_spaces(c);
	return expect(c, init, want);
}

/* A function that returns `type` is a type function, evaluated by the
 * comptime interpreter; its body is a type expression. */
static int is_type_fn(struct node *fn)
{
	return fn->b && fn->b->kind == N_IDENT && !strcmp(fn->b->name, "type");
}

/* ---- fn literals and local fns (docs/concept.md, function values) ------- */

/* fn(x: T) -> R { body }: a compile-time function value, its body checked
 * here, where it is written (it reads and writes the locals around it),
 * with its own result type and no loop around it. Without `-> R` it
 * returns (). */
static struct type *fn_lit(struct tc *c, struct node *x)
{
	struct type *ps[MAX_ARGS];
	uint32_t n = x->n < MAX_ARGS ? x->n : MAX_ARGS;
	if (x->n > MAX_ARGS)
		error_at(x->sp, "a fn literal takes at most %d parameters (MAX_ARGS)", MAX_ARGS);
	if (!c->fn)
		error_at(x->sp, "a fn literal belongs in a function body; outside one, declare a fn");
	for (uint32_t i = 0; i < n; i++) {
		struct node *prm = x->list[i];
		if (prm->flags & NF_SELF)
			error_at(prm->sp, "a local fn takes no 'self'");
		if (prm->b)
			error_at(prm->b->sp, "a parameter of a local fn has no default value");
		struct type *t = prm->a ? ty_expr(c, prm->a) : t_error;
		prm->ty = t;
		if (prm->decl) {
			prm->decl->ty = t;
			prm->decl->mut = (prm->flags & NF_VAR) != 0;
		}
		ps[i] = t;
	}
	struct type *ret = x->b ? ty_expr(c, x->b) : t_unit;
	struct type *ft = t_fn(ps, n, ret, 0);
	x->ty = ft;
	struct type *sret = c->ret;
	struct loopctx *sloop = c->loop;
	c->ret = ret;
	c->loop = NULL;
	c->in_lambda++;
	struct node *body = x->a;
	if (body) {
		int tail = body->kind == N_BLOCK && body->n && is_value_stmt(body->list[body->n - 1]);
		if (ret->kind == TY_NEVER) {
			struct type *t = discarded_block(c, body);
			if (t->kind != TY_NEVER && t->kind != TY_ERROR)
				error_at(x->sp, "this local fn is declared '-> never' but its body can "
					 "finish; end it with a loop");
		} else if (ret->kind == TY_UNIT || ret->kind == TY_ERROR) {
			discarded_block(c, body);
		} else {
			struct type *t = block(c, body, tail ? ret : NULL);
			if (!tail && t->kind != TY_NEVER)
				error_at(x->sp, "this local fn returns %s but its body ends without a "
					 "value", tys(ret));
		}
	}
	c->in_lambda--;
	c->ret = sret;
	c->loop = sloop;
	return ft;
}

/* Where a local fn or fn literal may appear: called, passed for a fn
 * parameter of a Gyr function, or bound with let. It is expanded where it
 * is called, so it never outlives the locals it uses: anything else would
 * let it escape. */
enum { FV_OK, FV_VALUE, FV_RETURN, FV_STORE, FV_VAR, FV_SPAWN };
#define FN_USES_MAX_DEPTH 4096   /* the walk follows the tree, which parse.c bounds */

static void fn_use_error(span sp, const char *name, int ctx)
{
	char who[96];
	if (name)
		snprintf(who, sizeof who, "'%s' is a local fn, which", name);
	else
		snprintf(who, sizeof who, "a fn literal");
	switch (ctx) {
	case FV_RETURN:
		error_at(sp, "%s cannot be returned: it is expanded where it is called, and the "
			 "locals it uses live only in this function", who);
		break;
	case FV_STORE:
		error_at(sp, "%s cannot be stored; it can be called, passed for a fn parameter or "
			 "bound with let", who);
		break;
	case FV_VAR:
		error_at(sp, "%s cannot be held in a var; bind it with let", who);
		break;
	case FV_SPAWN:
		error_at(sp, "%s cannot be passed to spawn: the task would outlive the locals it "
			 "uses", who);
		break;
	default:
		error_at(sp, "%s is a compile-time value: it can be called, passed for a fn "
			 "parameter or bound with let", who);
		break;
	}
}

/* Do the arguments of call x go to a Gyr function, whose fn parameters
 * take a function value (not a built-in method)? */
static int fn_args_ok(struct tc *c, struct node *x)
{
	struct node *callee = x->a;
	if (callee->kind == N_INST)
		callee = callee->a;
	struct decl *d = callee->kind == N_IDENT || callee->kind == N_MEMBER ? callee->decl : NULL;
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	if (d)
		return d->kind == DK_FN || d->kind == DK_LOCAL || d->kind == DK_PARAM;
	if (callee->kind == N_MEMBER && callee->a && callee->a->ty) {
		struct type *t = strip_refs(callee->a->ty);
		return (t->kind == TY_STRUCT || t->kind == TY_ENUM) && find_method(c, t, callee->name);
	}
	return 0;
}

static void fn_uses(struct tc *c, struct node *x, int ctx, int depth);

static void fn_uses_block(struct tc *c, struct node *b, int tail_ctx, int depth)
{
	if (!b)
		return;
	if (b->kind != N_BLOCK) {
		fn_uses(c, b, tail_ctx, depth + 1);
		return;
	}
	for (uint32_t i = 0; i < b->n; i++)
		fn_uses(c, b->list[i], i + 1 == b->n && is_value_stmt(b->list[i]) ? tail_ctx : FV_VALUE,
			depth + 1);
}

static void fn_uses(struct tc *c, struct node *x, int ctx, int depth)
{
	if (!x || depth > FN_USES_MAX_DEPTH)
		return;
	switch (x->kind) {
	case N_PAREN:
		fn_uses(c, x->a, ctx, depth + 1);
		return;
	case N_IDENT:
		if (x->decl && x->decl->lambda && ctx != FV_OK)
			fn_use_error(x->sp, x->name, ctx);
		return;
	case N_TRAILING:
		if (x->op == TOK_KW_FN && ctx != FV_OK)
			fn_use_error(x->sp, NULL, ctx);
		fn_uses_block(c, x->a, x->op == TOK_KW_FN ? FV_RETURN : FV_VALUE, depth + 1);
		return;
	case N_CALL: case N_SPAWN: {
		int spawn = x->kind == N_SPAWN;
		if (spawn && (!x->a || x->a->kind != N_CALL)) {
			fn_uses(c, x->a, FV_VALUE, depth + 1);
			return;
		}
		struct node *call = spawn ? x->a : x;
		struct node *callee = call->a;
		if (callee && callee->kind == N_MEMBER && !callee->decl)
			fn_uses(c, callee->a, FV_VALUE, depth + 1);
		else
			fn_uses(c, callee, FV_OK, depth + 1);
		int ok = fn_args_ok(c, call);
		int actx = spawn ? FV_SPAWN : ok ? FV_OK : FV_VALUE;
		for (uint32_t i = 0; i < call->n; i++) {
			struct node *a = call->list[i];
			fn_uses(c, a->kind == N_NAMED_ARG ? a->a : a, actx, depth + 1);
		}
		fn_uses(c, call->b, FV_OK, depth + 1);
		return;
	}
	case N_BINDING: {
		int local = x->op == TOK_KW_LET || x->op == TOK_KW_FN;
		int vctx = local && x->a && x->a->kind == N_IDENT ? FV_OK
			: x->op == TOK_KW_VAR ? FV_VAR : FV_STORE;
		fn_uses(c, x->c, vctx, depth + 1);
		for (uint32_t i = 0; i < x->n; i++)
			fn_uses(c, x->list[i], FV_VALUE, depth + 1);
		return;
	}
	case N_RETURN:
		fn_uses(c, x->a, FV_RETURN, depth + 1);
		return;
	case N_ASSIGN:
		fn_uses(c, x->a, FV_VALUE, depth + 1);
		fn_uses(c, x->b, FV_STORE, depth + 1);
		return;
	case N_STRUCT_LIT: case N_ARRAY: case N_TUPLE: case N_ARRAY_REPEAT: case N_FIELD_INIT:
		fn_uses(c, x->a, x->kind == N_STRUCT_LIT ? FV_VALUE : FV_STORE, depth + 1);
		fn_uses(c, x->b, FV_VALUE, depth + 1);
		for (uint32_t i = 0; i < x->n; i++)
			fn_uses(c, x->list[i], FV_STORE, depth + 1);
		return;
	case N_BLOCK:
		fn_uses_block(c, x, FV_VALUE, depth + 1);
		return;
	case N_TY_ARRAY: case N_TY_REF: case N_TY_OPT: case N_TY_TUPLE: case N_TY_FN:
	case N_TY_BITS: case N_TY_SHARED: case N_TY_VARMODE: case N_TY_PTR: case N_OPAQUE:
		return;
	default:
		fn_uses(c, x->a, FV_VALUE, depth + 1);
		fn_uses(c, x->b, FV_VALUE, depth + 1);
		fn_uses(c, x->c, FV_VALUE, depth + 1);
		fn_uses(c, x->d, FV_VALUE, depth + 1);
		for (uint32_t i = 0; i < x->n; i++)
			fn_uses(c, x->list[i], FV_VALUE, depth + 1);
		return;
	}
}

/* ---- Owned growing fields ------------------------------------------------
 *
 * Type checking sees the array as a place. Before root inference, split a
 * local literal into ordinary growing locals in the same lexical block and
 * a fixed record borrowing them. Nothing about allocation, stack colouring,
 * scope exits (including break/return) or the calling convention is new. */

static struct node *owned_unparen(struct node *x)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	return x;
}

/* Only side-effect-free literals can be lifted past the other fields. */
static int array_literal(struct node *x)
{
	x = owned_unparen(x);
	if (!x)
		return 0;
	if (x->kind == N_STRING || x->kind == N_BYTES)
		return 1;
	if (x->kind != N_ARRAY)
		return 0;
	for (uint32_t i = 0; i < x->n; i++) {
		switch (owned_unparen(x->list[i])->kind) {
		case N_BYTE: case N_INT: case N_BOOL: case N_DECIMAL:
			break;
		default:
			return 0;
		}
	}
	return 1;
}

static const char *owned_path(struct tc *c, const char *base, const char *field, uint32_t idx)
{
	size_t n = strlen(base) + (field ? strlen(field) : 12) + 2;
	char *name = arena_alloc(&c->p->a, n);
	if (field)
		snprintf(name, n, "%s.%s", base, field);
	else
		snprintf(name, n, "%s[%u]", base, idx);
	return iname(c, name);
}

static struct node *ctor_literal(struct tc *c, const struct node *init, struct type *t);

static void owned_init(struct tc *c, struct node_list *out, const char *path, struct type *t,
		       struct node *init)
{
	struct node *x = owned_unparen(init);
	struct node *lit = ctor_literal(c, x, t);   /* an owner inside another's literal */
	if (lit)
		*x = *lit;
	if (t->kind == TY_ARRAY && t->sub != ARR_FIXED) {
		error_at(init->sp, "a collection of %s owners needs a fixed length and a literal "
			 "for each element", tys(t->a));
		return;
	}
	if (t->kind == TY_ARRAY && x && x->kind == N_ARRAY) {
		for (uint32_t i = 0; i < x->n; i++)
			owned_init(c, out, owned_path(c, path, NULL, i), t->a, x->list[i]);
		return;
	}
	if (!x || x->kind != N_STRUCT_LIT || t->kind != TY_STRUCT) {
		error_at(init->sp, "'%s' owns growing arrays and cannot be copied; initialise it "
			 "with a literal or borrow the original", path);
		return;
	}
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *fi = x->list[i], *f = find_field(struct_node(t), fi->name);
		struct type *ft = field_type(t, f);
		if (!owned_field(f)) {
			if (owns_arrays(ft))
				owned_init(c, out, owned_path(c, path, f->name, 0), ft, fi->a);
			continue;
		}
		const char *name = owned_path(c, path, f->name, 0);
		if (owns_arrays(ft->a->a)) {
			error_at(fi->sp, "growing field '%s' cannot contain owners of growing arrays; "
				 "use a fixed array of local owners", name);
			continue;
		}
		if (!array_literal(fi->a)) {
			error_at(fi->sp, "owned field '%s' starts with [] or a literal of scalar "
				 "constants; use push or extend for other values", name);
			continue;
		}
		struct node *id = synth(c, N_IDENT, fi->nsp);
		struct decl *d = arena_alloc(&c->p->a, sizeof *d);
		*d = (struct decl){.kind = DK_LOCAL, .name = name, .node = id, .sp = fi->nsp,
				   .mod = c->mod, .ty = ft->a, .mut = 1};
		id->decl = d;
		id->name = name;
		id->ty = d->ty;
		struct node *b = synth(c, N_BINDING, fi->sp);
		b->op = TOK_KW_VAR;
		b->a = id;
		b->c = fi->a;
		b->ty = t_unit;
		node_push(c, out, b);
		struct node *r = synth(c, N_UNARY, fi->sp);
		r->op = TOK_AMP;
		r->flags = NF_MUT;
		r->ty = ft;
		r->a = synth(c, N_IDENT, fi->nsp);
		*r->a = *id;
		fi->a = r;
	}
}

/* A direct, immutable association between a local's field and its backing
 * local lets roots distinguish sibling arrays even when both shrink. */
struct node *literal_field_init(struct node *x, int owned)
{
	x = owned_unparen(x);
	if (!x)
		return NULL;
	if (x->kind == N_IDENT) {
		struct decl *d = x->decl;
		return d && d->kind == DK_LOCAL && (owned || !d->mut) ? d->literal : NULL;
	}
	if (x->kind != N_MEMBER || x->decl || !x->a || !x->a->ty || x->a->ty->kind == TY_REF)
		return NULL;
	struct node *v = owned_unparen(literal_field_init(x->a, owned));
	for (uint32_t i = 0; v && v->kind == N_STRUCT_LIT && i < v->n; i++)
		if (v->list[i]->name == x->name)
			return v->list[i]->a;
	return NULL;
}

enum owned_use { OWN_VALUE, OWN_PLACE, OWN_INIT };

/* An owner's constructor: a function of no parameters and no generics
 * whose body is the owner's literal, `pub fn table() -> Table { Table {
 * hits: [], total: 0 } }`. An owner is never returned by value: `var t =
 * m.table()` takes the literal in place, so a module can give out owners
 * whose fields are private. A field of another owner's literal does too. */
static struct node *owner_ctor(const struct node *fn)
{
	if (!fn || fn->kind != N_FN || fn->n || (fn->a && fn->a->n) || !fn->c ||
	    fn->c->kind != N_BLOCK || fn->c->n != 1)
		return NULL;
	struct node *x = owned_unparen(fn->c->list[0]);
	return x && x->kind == N_STRUCT_LIT ? x : NULL;
}

/* The constructor a binding's initializer calls, if it is one. */
static struct node *owner_ctor_call(const struct node *init)
{
	const struct node *x = owned_unparen((struct node *)init);
	if (!x || x->kind != N_CALL || x->n || x->b || !x->a || !x->a->decl ||
	    x->a->decl->kind != DK_FN)
		return NULL;
	return owner_ctor(x->a->decl->node) ? x->a->decl->node : NULL;
}

/* A copy of a constructor's literal for one binding: the nodes it owns
 * copied (the decls, types and tokens they point to shared). Its depth is
 * the literal's, which the parser bounds (MAX_DEPTH). */
static struct node *copy_literal(struct tc *c, const struct node *x)
{
	if (!x)
		return NULL;
	struct node *y = arena_alloc(&c->p->a, sizeof *y);
	*y = *x;
	y->a = copy_literal(c, x->a);
	y->b = copy_literal(c, x->b);
	y->c = copy_literal(c, x->c);
	y->d = copy_literal(c, x->d);
	if (x->n) {
		y->list = arena_alloc(&c->p->a, x->n * sizeof *y->list);
		for (uint32_t i = 0; i < x->n; i++)
			y->list[i] = copy_literal(c, x->list[i]);
	}
	return y;
}

/* The literal of the constructor init calls, checked as its module sees
 * it (its private fields); NULL when init is no constructor's call. */
static struct node *ctor_literal(struct tc *c, const struct node *init, struct type *t)
{
	struct node *fn = owner_ctor_call(init);
	if (!fn)
		return NULL;
	struct node *lit = copy_literal(c, owner_ctor(fn));
	struct module *mod = c->mod;
	if (fn->decl && fn->decl->mod)
		c->mod = fn->decl->mod;
	expr(c, lit, t);
	c->mod = mod;
	return lit;
}

static void lower_owned(struct tc *c, struct node *x, enum owned_use use)
{
	if (!x)
		return;
	if (x->kind == N_BLOCK) {
		struct node_list out = {0};
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *s = x->list[i];
			if (s->kind == N_BINDING && owns_arrays(s->a->ty)) {
				if (s->a->kind != N_IDENT || !s->a->decl || !s->c ||
				    (s->op != TOK_KW_VAR && s->op != TOK_KW_LET)) {
					error_at(s->sp, "an owner of growing arrays needs a named local literal");
					continue;
				}
				if (!out.v)
					for (uint32_t j = 0; j < i; j++)
						node_push(c, &out, x->list[j]);
				int before = diag_error_count();
				owned_init(c, &out, s->a->name, s->a->ty, s->c);
				if (diag_error_count() == before) {
					s->a->decl->literal = s->c;
					lower_owned(c, s->c, OWN_INIT);
				}
			} else {
				lower_owned(c, s, OWN_VALUE);
			}
			if (out.v)
				node_push(c, &out, s);
		}
		if (out.v) {
			x->list = out.v;
			x->n = out.n;
		}
		return;
	}
	if (x->kind == N_PAREN) {
		struct type *before = x->a->ty;
		lower_owned(c, x->a, use);
		if (before != x->a->ty)
			x->ty = x->a->ty;
		return;
	}
	if (x->kind == N_FOR) {
		lower_owned(c, x->b, owns_arrays(x->b->ty) ? OWN_VALUE : OWN_PLACE);
		lower_owned(c, x->c, OWN_VALUE);
		return;
	}
	if (x->kind == N_ASSIGN && owns_arrays(x->a->ty)) {
		error_at(x->sp, "%s owns growing arrays and cannot be reassigned; modify its fields "
			 "in place", tys(x->a->ty));
		return;
	}
	if ((use == OWN_VALUE || (use == OWN_PLACE && x->kind != N_IDENT &&
	     x->kind != N_MEMBER && x->kind != N_INDEX && x->kind != N_SELF)) && owns_arrays(x->ty)) {
		error_at(x->sp, "%s owns growing arrays and cannot be copied or reassigned; "
			 "use a reference", tys(x->ty));
		return;
	}
	if (x->kind == N_MEMBER || x->kind == N_INDEX) {
		if (x->kind == N_MEMBER && !x->decl && x->a && x->a->ty &&
		    x->ty && x->ty->kind == TY_ARRAY &&
		    (x->ty->sub == ARR_GROW || x->ty->sub == ARR_SHRINK)) {
			if (use != OWN_PLACE) {
				error_at(x->sp, "cannot copy or reassign growing field '%s'; borrow it "
					 "or modify it in place", x->name);
				return;
			}
			struct node *r = owned_unparen(literal_field_init(x, 1));
			if (r && r->kind == N_UNARY && r->op == TOK_AMP) {
				span sp = x->sp;
				*x = *r->a;
				x->sp = sp;
				return;
			}
			x->ty = t_ref(x->ty, 1, NULL, NULL);
		}
		lower_owned(c, x->a, x->kind == N_MEMBER && x->op == 1 ? OWN_VALUE : OWN_PLACE);
		lower_owned(c, x->b, OWN_VALUE);
		return;
	}
	if (x->kind == N_UNARY && x->op == TOK_AMP) {
		struct type *before = x->a->ty;
		lower_owned(c, x->a, OWN_PLACE);
		if (before && before->kind == TY_ARRAY && x->a->ty->kind == TY_REF)
			x->kind = N_PAREN;  /* the field already stores the address */
		return;
	}
	if (x->kind == N_BINDING) {
		lower_owned(c, x->c, OWN_VALUE);
		return;
	}
	if (x->kind == N_STRUCT_LIT || x->kind == N_ARRAY) {
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *v = x->list[i];
			if (v->kind == N_FIELD_INIT)
				v = v->a;
			lower_owned(c, v, use == OWN_INIT && v && owns_arrays(v->ty) ? OWN_INIT : OWN_VALUE);
		}
		return;
	}
	if (x->kind == N_INST) {
		lower_owned(c, x->a, OWN_VALUE);
		return;
	}
	if (x->kind == N_TY_ARRAY || x->kind == N_TY_REF ||
	    x->kind == N_TY_FN || x->kind == N_TY_TUPLE || x->kind == N_TY_OPT)
		return;
	lower_owned(c, x->a, OWN_VALUE);
	lower_owned(c, x->b, OWN_VALUE);
	lower_owned(c, x->c, OWN_VALUE);
	lower_owned(c, x->d, OWN_VALUE);
	for (uint32_t i = 0; i < x->n; i++)
		lower_owned(c, x->list[i], OWN_VALUE);
}

void check_fn_body(struct tc *c, struct node *fn)
{
	init_spaces(c);
	if (is_type_fn(fn))
		return;
	struct type *ft = fn->decl ? decl_type(c, fn->decl) : fn->ty;
	if (!ft || ft->kind != TY_FN)
		return;
	int before = diag_error_count();
	c->fn = fn;
	c->ret = ft->a;
	c->is_async = (fn->flags & NF_ASYNC) != 0;
	c->loop = NULL;
	struct node *body = fn->c;
	struct type *ret = ft->a;
	struct type *t;
	int tail = body->n && is_value_stmt(body->list[body->n - 1]);
	if (ret->kind == TY_NEVER) {
		t = discarded_block(c, body);
		if (t->kind != TY_NEVER && t->kind != TY_ERROR)
			error_at(fn->nsp, "function '%s' is declared '-> never' but its body can "
				 "finish; end it with a loop", fn->name);
	} else if (ret->kind == TY_UNIT || ret->kind == TY_ERROR) {
		discarded_block(c, body);
	} else {
		t = block(c, body, tail ? ret : NULL);
		if (!tail && t->kind != TY_NEVER)
			error_at(fn->nsp, "function '%s' returns %s but its body ends without a value",
				 fn->name, tys(ret));
	}
	if (diag_error_count() == before)
		fn_uses_block(c, body, FV_RETURN, 0);
	if (c->has_owned && diag_error_count() == before) {
		for (uint32_t i = 0; i < ft->n; i++)
			if (owns_arrays(ft->list[i]))
				error_at(fn->list[i]->sp, "%s owns growing arrays; pass it by reference",
					 tys(ft->list[i]));
		int ctor = owns_arrays(ret) && owner_ctor(fn);
		if (owns_arrays(ret) && !ctor)
			error_at(fn->b ? fn->b->sp : fn->sp, "%s owns growing arrays and cannot be "
				 "returned by value; a function of no parameters whose body is the "
				 "literal is a constructor (`var x = f()`)", tys(ret));
		/* a constructor's body is taken whole by each binding that calls it */
		if (diag_error_count() == before && !ctor)
			lower_owned(c, body, OWN_VALUE);
	}
	c->fn = NULL;
	c->ret = NULL;
	c->is_async = 0;
	if (diag_error_count() == before)
		reg_check_fn(c, fn);
	if (diag_error_count() == before)
		affine_check_fn(fn, is_async_main(c->mod, fn));
}
