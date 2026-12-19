/* Affine values: each must be consumed exactly once on every path.
 *
 * A dataflow pass over the control flow of one function, run after its
 * body type-checked cleanly. The state is one cell per tracked local (a
 * binding or parameter whose type holds an affine value): OWNED, MOVED,
 * or not in scope. Control flow is the AST's: sequencing threads the
 * state, branches (if, match, select) copy it and join at the end, loops
 * run their body from the entry state and require the state at every
 * back edge (end of body, continue) to equal it, break and return carry
 * their state to the loop exit and the function exit. Since the language
 * has no goto, this is exactly a forward dataflow over the CFG, with the
 * join at each merge point and the loop fixpoint reached in one step
 * (a back edge that changes the state is the error).
 *
 * Consuming uses: the value of a tracked local in a value position (a
 * call argument, a returned or assigned value, a field of a literal, a
 * destructuring binding, a method that takes it by value such as
 * .leak()). Borrowing uses (& and &mut, field reads, methods taking a
 * reference) need it OWNED but leave it so.
 *
 * A Busy<f> (types.h), the arguments a spawn hands back, is tracked
 * field by field: each affine field is a cell of its own, `b.sock` in a
 * value position consumes that field, and `b` consumes every field. The
 * error of `spawn f(..)` is the only way to get one, so its fields are
 * independent values, closed one by one (`it.sock.close()`).
 *
 * `r.or_else { e => body }` on a Result consumes r and runs the block at
 * most once, with e owned: a branch joined with the path that skips it.
 *
 * The errors:
 *
 *   - a use after the value was consumed (a double close);
 *   - an affine value moved out of a field or an element (destructure
 *     the container instead, which consumes it and binds the parts);
 *   - a scope end, return or `?` with the value still OWNED (a leak),
 *     or a call that may return early through a `return … from` chain
 *     (affine_check_unwind(), docs/calls.md §5.2);
 *   - a join where one path consumed it and another did not;
 *   - a loop body that consumes a value from outside the loop;
 *   - an expression whose affine value is dropped: a statement (or a
 *     block's last expression whose value nobody takes: the body of a
 *     function returning (), a loop body, an `if` without else, an
 *     or_else block), a `_` pattern, the variant an `if let` or
 *     `while let` on a Result does not match;
 *   - a Busy partly consumed at an await or a select (its cancel glue could not tell
 *     which fields to close). */

#include "types_impl.h"

#include <stdio.h>
#include <string.h>

#define MAX_TRACKED 64

enum { S_OUT = 0, S_OWNED, S_MOVED };

struct state {
	uint8_t s[MAX_TRACKED];
	int live;  /* the path reaches here */
};

struct floop {
	struct floop *up;
	struct state brk;   /* joined states at break */
	struct state cont;  /* joined states at continue */
	int has_brk, has_cont;
};

struct af {
	const struct node *gens;
	struct type **args;
	uint32_t nargs;
	struct decl *d[MAX_TRACKED];
	int16_t fld[MAX_TRACKED];  /* -1: the whole value; k: field k of a Busy */
	uint8_t reported[MAX_TRACKED];
	/* Where each value was last consumed, and the binding the consuming
	 * expression initialises when that holds an affine value too (the
	 * transfer `t` of `let t = ch.start(buf, …)`, docs/dma.md §1). */
	struct node *mv_at[MAX_TRACKED];
	const char *mv_into[MAX_TRACKED];
	const char *into;
	int n;
	struct floop *loop;
	const char *underscore;
	/* The function is the program's async fn main (docs/async.md §6). */
	int async_main;
	/* affine_suspensions(): report owned values, print nothing. */
	int quiet;
	void (*at)(void *ctx, struct node *x, struct decl **d, int n);
	void *ctx;
	/* affine_check_unwind(): the calls that may return early through a
	 * `return … from` chain (docs/calls.md §5), and what each says. */
	struct node *const *unw;
	const char *const *unw_how;
	uint32_t nunw;
	/* The local fn whose body is flowing (docs/concept.md): a return or
	 * `?` in it ends it, its state joined into out; mark is its first
	 * tracked cell (its parameters'). */
	struct flam {
		struct state out;
		int has, mark;
	} *lam;
	int nlam;
};

enum { M_VALUE, M_PLACE };

static void flow(struct af *A, struct node *x, struct state *st, int mode);

/* The first cell of d (its only one unless it is a Busy). */
static int idx(struct af *A, struct decl *d)
{
	for (int i = 0; i < A->n; i++)
		if (A->d[i] == d)
			return i;
	return -1;
}

/* The cell of field k of Busy d, or -1. */
static int idx_field(struct af *A, struct decl *d, int k)
{
	for (int i = 0; i < A->n; i++)
		if (A->d[i] == d && A->fld[i] == k)
			return i;
	return -1;
}

/* What a message calls cell i: the local, or local.field. */
static const char *cell_name(struct af *A, int i)
{
	static char buf[2][160];
	static int k;
	if (A->fld[i] < 0)
		return A->d[i]->name;
	k ^= 1;
	snprintf(buf[k], sizeof buf[k], "%s.%s", A->d[i]->name,
		 busy_field_name(A->d[i]->ty, (uint32_t)A->fld[i]));
	return buf[k];
}

static struct type *concrete(struct af *A, struct type *t)
{
	return A->nargs ? subst(t, A->gens, A->args, A->nargs) : t;
}

static struct type *cell_ty(struct af *A, int i)
{
	return concrete(A, A->fld[i] < 0 ? A->d[i]->ty : A->d[i]->ty->list[A->fld[i]]);
}

/* Does t mention a generic parameter, so that an instance of the
 * function may make it affine? */
static int has_generic(const struct type *t, int depth)
{
	if (!t || depth > 32)
		return 0;
	if (t->kind == TY_GENERIC)
		return 1;
	if (has_generic(t->a, depth + 1) || has_generic(t->b, depth + 1))
		return 1;
	for (uint32_t i = 0; i < t->n; i++)
		if (has_generic(t->list[i], depth + 1))
			return 1;
	return 0;
}

/* affine_suspensions() also follows generic values: an instance of the
 * function may be affine there, which its caller tells. */
static int followed(struct af *A, struct type *t)
{
	return t && (type_is_affine(concrete(A, t)) || (A->quiet && has_generic(t, 0)));
}

static void track_cell(struct af *A, struct decl *d, int k, struct state *st)
{
	int i = k < 0 ? idx(A, d) : idx_field(A, d, k);
	if (i < 0) {
		if (A->n == MAX_TRACKED) {
			if (!A->quiet)
				error_at(d->sp, "too many affine values in one function (limit %d)",
					 MAX_TRACKED);
			return;
		}
		i = A->n++;
		A->d[i] = d;
		A->fld[i] = (int16_t)k;
	}
	st->s[i] = S_OWNED;
}

static void track(struct af *A, struct decl *d, struct state *st)
{
	if (!d || !followed(A, d->ty))
		return;
	if (type_is_busy(d->ty)) {
		for (uint32_t k = 0; k < d->ty->n && k < 0x7fff; k++)
			if (followed(A, d->ty->list[k]))
				track_cell(A, d, (int)k, st);
		return;
	}
	track_cell(A, d, -1, st);
}

/* Reports once per local, so one mistake gives one error. */
static int first(struct af *A, int i)
{
	if (A->quiet || A->reported[i])
		return 0;
	A->reported[i] = 1;
	return 1;
}

static void leak_check(struct af *A, struct state *st, int from, span at, const char *how)
{
	if (!st->live)
		return;
	for (int i = from; i < A->n; i++) {
		if (st->s[i] != S_OWNED || !first(A, i))
			continue;
		if (how)
			error_at(at, "%s while '%s' still holds an affine %s; consume it first", how,
				 cell_name(A, i), cell_ty(A, i)->name ? cell_ty(A, i)->name : "value");
		else
			error_at(A->d[i]->sp, "'%s' holds an affine value that is not consumed on "
				 "every path; pass it on, close it or call .leak()", cell_name(A, i));
	}
}

/* Leaves scope for locals tracked from index `from` on. */
static void scope_end(struct af *A, struct state *st, int from)
{
	leak_check(A, st, from, (span){0, 0, 0}, NULL);
	for (int i = from; i < A->n; i++)
		st->s[i] = S_OUT;
}

static void join(struct af *A, struct state *into, const struct state *b, struct node *at,
		 const char *what)
{
	if (!b->live)
		return;
	if (!into->live) {
		*into = *b;
		return;
	}
	for (int i = 0; i < A->n; i++) {
		if (into->s[i] == b->s[i])
			continue;
		if (into->s[i] != S_OUT && b->s[i] != S_OUT && first(A, i))
			error_at(at->sp, "'%s' is consumed on some paths through this %s but not on "
				 "others", cell_name(A, i), what);
		into->s[i] = S_MOVED;
	}
}

/* Does a spawn always find its slot free? A spawn site of the program's
 * async fn main outside any loop runs at most once, and a function
 * without #[pool(N)] gives each of its sites a static slot of its own,
 * so the spawn is always Ok (docs/async.md §6): doc.pdf's "A spawn site
 * that runs once gets a static slot and needs no annotation", and its
 * `spawn blink(gpio.pin(GP25).output())` as a statement. Its Result can be
 * dropped although the Busy it never gives would hold affine arguments. */
static int always_ok(struct af *A, struct node *x)
{
	if (!A->async_main || A->loop || !x->a || x->a->kind != N_CALL)
		return 0;
	struct node *callee = x->a->a;
	while (callee && callee->kind == N_PAREN)
		callee = callee->a;
	struct decl *fd = callee && (callee->kind == N_IDENT || callee->kind == N_MEMBER)
		? callee->decl : NULL;
	if (!fd || fd->kind != DK_FN || !fd->node)
		return 0;
	struct node *attrs = fd->node->attrs;
	for (uint32_t i = 0; attrs && i < attrs->n; i++)
		if (attrs->list[i]->op == ATTR_POOL + 1)
			return 0;
	return 1;
}

/* An affine value no one takes: x is a statement, a block's last
 * expression whose value is dropped, or a `_` pattern. */
static void discard(struct af *A, struct node *x, const struct state *st)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	if (!x || !x->ty || !st->live || A->quiet || !type_is_affine(concrete(A, x->ty)))
		return;
	char buf[160];
	type_str(concrete(A, x->ty), buf, sizeof buf);
	if (x->kind == N_SPAWN && x->ty->kind == TY_RESULT && type_is_busy(x->ty->b) &&
	    always_ok(A, x))
		return;
	if (x->kind == N_SPAWN && x->ty->kind == TY_RESULT && type_is_busy(x->ty->b))
		error_at(x->sp, "the result of this spawn is dropped, but its error %s holds the "
			 "affine arguments when no slot is free; handle it with .or_else { ... } or "
			 "match, or write 'await spawn' to wait for a slot",
			 type_str(x->ty->b, buf, sizeof buf));
	else if (x->kind == N_IDENT && x->decl == NULL)
		error_at(x->sp, "'_' drops a value of affine type %s; bind it and consume it", buf);
	else
		error_at(x->sp, "this drops a value of affine type %s; pass it on, close it or call "
			 ".leak()", buf);
}

/* The last expression of a block (or the expression) body, whose value
 * nobody takes. */
static void discard_tail(struct af *A, struct node *body, const struct state *st)
{
	if (body && body->kind == N_BLOCK)
		body = body->n ? body->list[body->n - 1] : NULL;
	discard(A, body, st);
}

/* `if let P = e` or `while let P = e` on a Result: the variant P does
 * not match is dropped. */
static void let_drops(struct af *A, struct node *cnd, const struct state *st)
{
	struct node *p = cnd->a, *e = cnd->b;
	while (p && p->kind == N_PAREN)
		p = p->a;
	if (!p || !e || !e->ty || e->ty->kind != TY_RESULT || A->quiet || !st->live ||
	    p->kind != N_CALL || p->a->kind != N_IDENT || !p->a->decl ||
	    p->a->decl->kind != DK_BUILTIN)
		return;
	int ok = !strcmp(p->a->decl->name, "Ok");
	if (!ok && strcmp(p->a->decl->name, "Err"))
		return;
	struct type *other = concrete(A, ok ? e->ty->b : e->ty->a);
	if (!type_is_affine(other))
		return;
	char buf[160];
	type_str(other, buf, sizeof buf);
	error_at(cnd->sp, "this drops the %s value, of affine type %s, when the pattern does not "
		 "match; use match to handle both cases", ok ? "Err" : "Ok", buf);
}

/* Does a pattern match a value of type t by value (so a `_` in it drops
 * what it matches), rather than through a reference? */
static int by_value(const struct type *t)
{
	return t && t->kind != TY_REF;
}

/* Declares the affine variables a pattern binds; byval: it matches a
 * value, not a reference. */
static void bind(struct af *A, struct node *x, struct state *st, int byval)
{
	if (!x)
		return;
	if (x->kind == N_IDENT && !x->decl && x->name && !strcmp(x->name, "_")) {
		if (byval)
			discard(A, x, st);
		return;
	}
	if (x->kind == N_IDENT && x->decl && x->decl->kind == DK_LOCAL && x->decl->node == x) {
		track(A, x->decl, st);
		return;
	}
	if (x->kind == N_REST || (x->kind == N_FIELD_INIT && !x->a)) {
		track(A, x->decl, st);
		return;
	}
	bind(A, x->a, st, byval);
	if (x->kind == N_BINARY) {  /* a | b binds the same names */
		return;
	}
	for (uint32_t i = 0; i < x->n; i++)
		bind(A, x->list[i], st, byval);
}

/* A suspension point (affine_suspensions): the values owned there. */
static void suspend(struct af *A, struct node *x, const struct state *st)
{
	struct decl *d[MAX_TRACKED];
	int n = 0;
	if (!st->live)
		return;
	/* A Busy with some fields consumed and others owned: the glue
	 * closes values whole, so it would close a field twice. */
	for (int i = 0; i < A->n; i++) {
		if (A->fld[i] < 0 || st->s[i] != S_OWNED)
			continue;
		for (int j = 0; j < A->n; j++)
			if (A->d[j] == A->d[i] && st->s[j] == S_MOVED && first(A, j)) {
				error_at(x->sp, "'%s' is consumed but '%s' is still owned here; a "
					 "suspension point needs all of a Busy, or none of it",
					 cell_name(A, j), cell_name(A, i));
				break;
			}
	}
	if (!A->at)
		return;
	for (int i = 0; i < A->n; i++) {
		if (st->s[i] != S_OWNED || (A->fld[i] >= 0 && idx(A, A->d[i]) != i &&
					     st->s[idx(A, A->d[i])] == S_OWNED))
			continue;
		d[n++] = A->d[i];
	}
	A->at(A->ctx, x, d, n);
}

static void use_cell(struct af *A, int i, struct node *x, struct state *st, int mode)
{
	if (i < 0 || st->s[i] == S_OUT)
		return;
	if (st->s[i] == S_MOVED) {
		if (!first(A, i))
			return;
		if (A->mv_into[i]) {
			error_at(x->sp, "'%s' is used after it moved into '%s', which holds it now; it "
				 "is not there to use until '%s' gives it back", cell_name(A, i),
				 A->mv_into[i], A->mv_into[i]);
			note_at(A->mv_at[i]->sp, "'%s' moves into '%s' here", cell_name(A, i),
				A->mv_into[i]);
		} else {
			error_at(x->sp, "'%s' is used after it was consumed", cell_name(A, i));
		}
		return;
	}
	if (mode == M_VALUE) {
		if (!A->quiet && !A->nargs && x->kind == N_IDENT)
			x->moved = 1;
		st->s[i] = S_MOVED;
		A->mv_at[i] = x;
		A->mv_into[i] = A->into;
	}
}

static void use_ident(struct af *A, struct node *x, struct state *st, int mode)
{
	if (!x->decl)
		return;
	for (int i = 0; i < A->n; i++)
		if (A->d[i] == x->decl)
			use_cell(A, i, x, st, mode);
}

/* b.name of a Busy b tracked field by field: that field's cell. Returns
 * 0 when x is not such a field. */
static int use_busy_field(struct af *A, struct node *x, struct state *st, int mode)
{
	struct node *b = x->a;
	while (b && b->kind == N_PAREN)
		b = b->a;
	if (!b || b->kind != N_IDENT || !b->decl || !type_is_busy(b->decl->ty) ||
	    b->decl->ty != b->ty)
		return 0;
	int k = tuple_field(b->ty, x->name);
	if (k < 0)
		return 0;
	use_cell(A, idx_field(A, b->decl, k), x, st, mode);
	return 1;
}

static void body_once(struct af *A, struct node *body, struct state *st, int from_scope);

/* A loop body: runs from the entry state; every back edge must bring
 * the state back to it. */
static void loop_flow(struct af *A, struct node *x, struct node *pattern, int byval,
		      struct node *body, struct state *st, int exits_normally)
{
	struct floop fl = {.up = A->loop};
	struct state entry = *st, in = *st;
	int mark = A->n;
	A->loop = &fl;
	bind(A, pattern, &in, byval);
	flow(A, body, &in, M_VALUE);
	discard_tail(A, body, &in);
	scope_end(A, &in, mark);
	A->loop = fl.up;
	if (fl.has_cont)
		join(A, &in, &fl.cont, x, "loop");
	if (in.live) {
		for (int i = 0; i < mark; i++)
			if (entry.s[i] == S_OWNED && in.s[i] == S_MOVED && first(A, i))
				error_at(A->d[i]->sp, "'%s' is consumed inside a loop, so the next "
					 "iteration would use it again", cell_name(A, i));
	}
	struct state out = entry;
	out.live = exits_normally && entry.live;
	if (fl.has_brk)
		join(A, &out, &fl.brk, x, "loop");
	for (int i = mark; i < A->n; i++)
		out.s[i] = S_OUT;
	*st = out;
}

/* A block or expression that is its own scope. */
static void body_once(struct af *A, struct node *body, struct state *st, int from_scope)
{
	flow(A, body, st, M_VALUE);
	scope_end(A, st, from_scope);
}

#define AF_MAX_LAMBDA 8   /* local fn bodies flowing inside each other */

/* The fn literal a node names: the literal, or a let binding of one. */
static struct node *lambda_of(struct node *a)
{
	while (a && a->kind == N_PAREN)
		a = a->a;
	if (!a)
		return NULL;
	if (a->kind == N_TRAILING && a->op == TOK_KW_FN)
		return a;
	if (a->kind == N_IDENT && a->decl && a->decl->kind == DK_LOCAL)
		return a->decl->lambda;
	return NULL;
}

/* A local fn's body (docs/concept.md, function values), where it runs:
 * once, called here, or, with many, handed to a function that may call it
 * any number of times (as a trailing block), so it may consume nothing it
 * did not make. */
static void flow_lam(struct af *A, struct node *tb, struct state *st, int many, struct node *at)
{
	if (A->nlam >= AF_MAX_LAMBDA || !tb->a)
		return;
	struct state in = *st;
	struct flam lam;
	memset(&lam, 0, sizeof lam);
	lam.mark = A->n;
	struct flam *up = A->lam;
	A->lam = &lam;
	A->nlam++;
	for (uint32_t i = 0; i < tb->n; i++)
		track(A, tb->list[i]->decl, &in);
	flow(A, tb->a, &in, M_VALUE);
	if (in.live)
		scope_end(A, &in, lam.mark);
	if (lam.has) {
		if (in.live)
			join(A, &lam.out, &in, at, "local fn");
		in = lam.out;
	}
	A->nlam--;
	A->lam = up;
	if (!many) {   /* a body that never ends leaves st dead */
		*st = in;
		return;
	}
	for (int i = 0; i < lam.mark && in.live; i++)
		if (st->s[i] == S_OWNED && in.s[i] == S_MOVED && first(A, i))
			error_at(A->d[i]->sp, "'%s' is consumed inside a local fn that may run any "
				 "number of times", cell_name(A, i));
}

/* A return or the Err of `?` leaving the local fn being flowed. */
static void lam_leave(struct af *A, struct state *st, span at, const char *how)
{
	leak_check(A, st, A->lam->mark, at, how);
	struct state out = *st;
	for (int i = A->lam->mark; i < A->n; i++)
		out.s[i] = S_OUT;
	if (A->lam->has) {
		struct node n0;
		memset(&n0, 0, sizeof n0);
		n0.sp = at;
		join(A, &A->lam->out, &out, &n0, "local fn");
	} else {
		A->lam->out = out;
		A->lam->has = 1;
	}
}

static void branch_flow(struct af *A, struct node *x, struct state *st)
{
	/* if: the condition, then the two arms, joined. */
	struct state t = *st, e;
	int mark = A->n;
	struct node *cnd = x->a;
	if (cnd->kind == N_LET_COND) {
		flow(A, cnd->b, &t, M_VALUE);
		let_drops(A, cnd, &t);
		e = t;
		bind(A, cnd->a, &t, by_value(cnd->b->ty));
	} else {
		flow(A, cnd, &t, M_VALUE);
		e = t;
	}
	if (!x->c)
		discard_tail(A, x->b, &t);
	body_once(A, x->b, &t, mark);
	if (x->c)
		body_once(A, x->c, &e, A->n);
	struct state out = t;
	out.live = 0;
	join(A, &out, &t, x, "if");
	join(A, &out, &e, x, "if");
	*st = out;
}

static int consumes_receiver(struct node *callee)
{
	return callee->kind == N_MEMBER && callee->op == 1;
}

/* An affine value is never moved out of a field or an element: the
 * container would be left holding a value that was already consumed, and
 * the per-local state could not tell. Destructuring consumes the whole
 * container and binds each part, so that is the way to take parts out. */
static void move_out(struct af *A, struct node *x, int mode, const char *what)
{
	if (mode != M_VALUE || !x->ty || !type_is_affine(concrete(A, x->ty)))
		return;
	if (x->kind == N_INDEX)
		error_at(x->sp, "cannot move an affine value out of %s; take the array apart "
			 "with a pattern instead ([a, b] = value)", what);
	else
		error_at(x->sp, "cannot move an affine value out of %s; destructure the struct "
			 "instead (let Name { field, .. } = value)", what);
}

static void flow(struct af *A, struct node *x, struct state *st, int mode)
{
	if (!x || !st->live)
		return;
	switch (x->kind) {
	case N_IDENT:
		use_ident(A, x, st, mode);
		return;
	case N_PAREN:
		flow(A, x->a, st, mode);
		return;
	case N_UNARY:
		flow(A, x->a, st, x->op == TOK_AMP ? M_PLACE : M_VALUE);
		if (x->op == TOK_KW_AWAIT)
			suspend(A, x, st);
		return;
	case N_MEMBER:
		if (!x->decl && !use_busy_field(A, x, st, mode)) {
			move_out(A, x, mode, "a field");
			flow(A, x->a, st, M_PLACE);
		}
		return;
	case N_INDEX:
		move_out(A, x, mode, "an element");
		flow(A, x->a, st, M_PLACE);
		flow(A, x->b, st, M_VALUE);
		return;
	case N_CALL: {
		struct node *callee = x->a;
		if (is_or_else(x)) {  /* a branch: the block runs at most once */
			flow(A, callee->a, st, M_VALUE);
			struct state in = *st, out = *st;
			int mark = A->n;
			for (uint32_t i = 0; i < x->b->n; i++)
				track(A, x->b->list[i]->decl, &in);
			flow(A, x->b->a, &in, M_VALUE);
			discard_tail(A, x->b->a, &in);
			scope_end(A, &in, mark);
			out.live = 0;
			join(A, &out, st, x, "or_else");
			join(A, &out, &in, x, "or_else");
			*st = out;
			return;
		}
		if (callee->kind == N_MEMBER && !callee->decl)
			flow(A, callee->a, st, consumes_receiver(callee) ? M_VALUE : M_PLACE);
		else if (callee->kind != N_IDENT && callee->kind != N_MEMBER)
			flow(A, callee, st, M_PLACE);
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *a = x->list[i];
			flow(A, a->kind == N_NAMED_ARG ? a->a : a, st, M_VALUE);
		}
		for (uint32_t i = 0; i < x->n; i++) {   /* a local fn handed over */
			struct node *a = x->list[i];
			struct node *lam = lambda_of(a->kind == N_NAMED_ARG ? a->a : a);
			if (lam)
				flow_lam(A, lam, st, 1, x);
		}
		if (callee->kind == N_IDENT && callee->decl && callee->decl->kind == DK_LOCAL &&
		    callee->decl->lambda)   /* a local fn called: its body runs here */
			flow_lam(A, callee->decl->lambda, st, 0, x);
		if (x->b) {  /* a block that may run any number of times */
			struct state in = *st;
			int mark = A->n;
			for (uint32_t i = 0; i < x->b->n; i++)
				track(A, x->b->list[i]->decl, &in);
			body_once(A, x->b->a, &in, mark);
			for (int i = 0; i < mark && in.live; i++)
				if (st->s[i] == S_OWNED && in.s[i] == S_MOVED && first(A, i))
					error_at(A->d[i]->sp, "'%s' is consumed inside a block that may run "
						 "any number of times", cell_name(A, i));
		}
		for (uint32_t i = 0; i < A->nunw; i++)
			if (A->unw[i] == x)
				leak_check(A, st, 0, x->sp, A->unw_how[i]);
		if (x->ty && x->ty->kind == TY_NEVER)
			st->live = 0;
		return;
	}
	case N_TRY:
		flow(A, x->a, st, M_VALUE);
		if (A->lam)
			lam_leave(A, st, x->sp, "'?' may return early");
		else
			leak_check(A, st, 0, x->sp, "'?' may return early");
		return;
	case N_BLOCK: {
		int mark = A->n;
		for (uint32_t i = 0; i < x->n && st->live; i++) {
			flow(A, x->list[i], st, M_VALUE);
			if (i + 1 < x->n)
				discard(A, x->list[i], st);
		}
		scope_end(A, st, mark);
		return;
	}
	case N_BINDING: {
		const char *outer = A->into;
		struct node *pat = x->a;
		while (pat && pat->kind == N_PAREN)
			pat = pat->a;
		A->into = pat && pat->kind == N_IDENT && x->c && x->c->ty && type_is_affine(concrete(A, x->c->ty))
			? pat->name : NULL;
		flow(A, x->c, st, M_VALUE);
		A->into = outer;
		bind(A, x->a, st, x->c && by_value(x->c->ty));
		return;
	}
	case N_ASSIGN:
		flow(A, x->b, st, M_VALUE);
		if (x->op == TOK_EQ && x->a->kind == N_IDENT && x->a->decl &&
		    idx(A, x->a->decl) >= 0) {
			for (int i = 0; i < A->n; i++) {
				if (A->d[i] != x->a->decl)
					continue;
				if (st->s[i] == S_OWNED && first(A, i))
					error_at(x->sp, "assigning to '%s' drops the affine value it holds; "
						 "consume it first", x->a->name);
				st->s[i] = S_OWNED;
			}
			return;
		}
		flow(A, x->a, st, M_PLACE);
		return;
	case N_RETURN:
		flow(A, x->a, st, M_VALUE);
		if (A->lam)
			lam_leave(A, st, x->sp, "returning here");
		else
			leak_check(A, st, 0, x->sp, "returning here");
		st->live = 0;
		return;
	case N_BREAK:
		flow(A, x->a, st, M_VALUE);
		if (A->loop) {
			if (A->loop->has_brk)
				join(A, &A->loop->brk, st, x, "loop");
			else
				A->loop->brk = *st;
			A->loop->has_brk = 1;
		}
		st->live = 0;
		return;
	case N_CONTINUE:
		if (A->loop) {
			if (A->loop->has_cont)
				join(A, &A->loop->cont, st, x, "loop");
			else
				A->loop->cont = *st;
			A->loop->has_cont = 1;
		}
		st->live = 0;
		return;
	case N_IF:
		branch_flow(A, x, st);
		return;
	case N_WHILE: {
		struct node *cnd = x->a;
		if (cnd->kind == N_LET_COND) {
			flow(A, cnd->b, st, M_VALUE);
			let_drops(A, cnd, st);
			loop_flow(A, x, cnd->a, by_value(cnd->b->ty), x->b, st, 1);
		} else {
			flow(A, cnd, st, M_VALUE);
			loop_flow(A, x, NULL, 0, x->b, st, 1);
		}
		return;
	}
	case N_FOR:
		flow(A, x->b, st, M_PLACE);
		loop_flow(A, x, x->a, 0, x->c, st, 1);
		return;
	case N_LOOP:
		loop_flow(A, x, NULL, 0, x->a, st, 0);
		return;
	case N_MATCH: case N_SELECT: {
		int sel = x->kind == N_SELECT;
		if (!sel)
			flow(A, x->a, st, M_VALUE);
		if (sel) {  /* every arm's future is built before it waits */
			struct state all = *st;
			for (uint32_t i = 0; i < x->n; i++)
				flow(A, x->list[i]->b, &all, M_VALUE);
			suspend(A, x, &all);
		}
		struct state out = *st;
		out.live = 0;
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *arm = x->list[i];
			struct state in = *st;
			int mark = A->n;
			if (sel)
				flow(A, arm->b, &in, M_VALUE);
			bind(A, arm->a, &in, sel || by_value(x->a->ty));
			if (!sel)
				flow(A, arm->b, &in, M_VALUE);
			body_once(A, arm->c, &in, mark);
			join(A, &out, &in, x, sel ? "select" : "match");
		}
		*st = out;
		return;
	}
	case N_ARRAY_REPEAT:
		if (!A->quiet && x->a && type_is_affine(concrete(A, x->a->ty)))
			error_at(x->sp, "cannot repeat an affine value; construct each element separately");
		flow(A, x->a, st, M_VALUE);
		return;
	case N_STRUCT_LIT:
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *f = x->list[i];
			if (!A->quiet && f->kind == N_FIELD_INIT && x->ty && x->ty->kind == TY_STRUCT &&
			    !type_is_affine(x->ty) && type_is_affine(concrete(A, f->ty)))
				error_at(f->sp, "field '%s' holds an affine value; declare '%s' affine",
					 f->name, x->ty->decl->name);
			flow(A, f->a, st, M_VALUE);
		}
		return;
	case N_FIELD_INIT: case N_NAMED_ARG:
		flow(A, x->a, st, M_VALUE);
		return;
	case N_OPAQUE: case N_TRAILING:
		return;
	default:
		flow(A, x->a, st, M_VALUE);
		flow(A, x->b, st, M_VALUE);
		for (uint32_t i = 0; i < x->n; i++)
			flow(A, x->list[i], st, M_VALUE);
		return;
	}
}

static void run(struct node *fn, int quiet, int async_main,
		void (*at)(void *, struct node *, struct decl **, int), void *ctx,
		struct node *const *unw, const char *const *how, uint32_t nunw,
		struct type **args, uint32_t nargs)
{
	struct af A;
	struct state st;
	memset(&A, 0, sizeof A);
	A.gens = fn->a;
	A.args = args;
	A.nargs = nargs;
	A.unw = unw;
	A.unw_how = how;
	A.nunw = nunw;
	A.quiet = quiet;
	A.async_main = async_main;
	A.at = at;
	A.ctx = ctx;
	memset(&st, 0, sizeof st);
	st.live = 1;
	for (uint32_t i = 0; i < fn->n; i++)
		track(&A, fn->list[i]->decl, &st);
	flow(&A, fn->c, &st, M_VALUE);
	struct type *ft = fn->decl && fn->decl->ty ? fn->decl->ty : fn->ty;
	if (ft && ft->kind == TY_FN && ft->a && ft->a->kind == TY_UNIT)
		discard_tail(&A, fn->c, &st);
	leak_check(&A, &st, 0, (span){0, 0, 0}, NULL);
}

void affine_check_fn(struct node *fn, int async_main)
{
	run(fn, 0, async_main, NULL, NULL, NULL, NULL, 0, NULL, 0);
}

void affine_check_instance(struct node *fn, struct type **args, uint32_t n)
{
	run(fn, 0, 0, NULL, NULL, NULL, NULL, 0, args, n);
}

void affine_check_unwind(struct node *fn, int async_main, struct node *const *calls,
			 const char *const *how, uint32_t n)
{
	run(fn, 0, async_main, NULL, NULL, calls, how, n, NULL, 0);
}

void affine_suspensions(struct node *fn,
			void (*at)(void *ctx, struct node *x, struct decl **d, int n), void *ctx)
{
	run(fn, 1, 0, at, ctx, NULL, NULL, 0, NULL, 0);
}
