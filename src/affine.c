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
 * reference) need it OWNED but leave it so. The errors:
 *
 *   - a use after the value was consumed (a double close);
 *   - an affine value moved out of a field or an element (destructure
 *     the container instead, which consumes it and binds the parts);
 *   - a scope end, return or `?` with the value still OWNED (a leak);
 *   - a join where one path consumed it and another did not;
 *   - a loop body that consumes a value from outside the loop. */

#include "types.h"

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
	struct decl *d[MAX_TRACKED];
	uint8_t reported[MAX_TRACKED];
	int n;
	struct floop *loop;
	const char *underscore;
};

enum { M_VALUE, M_PLACE };

static void flow(struct af *A, struct node *x, struct state *st, int mode);

static int idx(struct af *A, struct decl *d)
{
	for (int i = 0; i < A->n; i++)
		if (A->d[i] == d)
			return i;
	return -1;
}

static void track(struct af *A, struct decl *d, struct state *st)
{
	if (!d || !d->ty || !type_is_affine(d->ty))
		return;
	int i = idx(A, d);
	if (i < 0) {
		if (A->n == MAX_TRACKED) {
			error_at(d->sp, "too many affine values in one function (limit %d)",
				 MAX_TRACKED);
			return;
		}
		i = A->n++;
		A->d[i] = d;
	}
	st->s[i] = S_OWNED;
}

/* Reports once per local, so one mistake gives one error. */
static int first(struct af *A, int i)
{
	if (A->reported[i])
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
				 A->d[i]->name, A->d[i]->ty->name ? A->d[i]->ty->name : "value");
		else
			error_at(A->d[i]->sp, "'%s' holds an affine value that is not consumed on "
				 "every path; pass it on, close it or call .leak()", A->d[i]->name);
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
				 "others", A->d[i]->name, what);
		into->s[i] = S_MOVED;
	}
}

/* Declares the affine variables a pattern binds. */
static void bind(struct af *A, struct node *x, struct state *st)
{
	if (!x)
		return;
	if (x->kind == N_IDENT && x->decl && x->decl->kind == DK_LOCAL && x->decl->node == x) {
		track(A, x->decl, st);
		return;
	}
	if (x->kind == N_REST || (x->kind == N_FIELD_INIT && !x->a)) {
		track(A, x->decl, st);
		return;
	}
	bind(A, x->a, st);
	if (x->kind == N_BINARY) {  /* a | b binds the same names */
		return;
	}
	for (uint32_t i = 0; i < x->n; i++)
		bind(A, x->list[i], st);
}

static void use_ident(struct af *A, struct node *x, struct state *st, int mode)
{
	int i = x->decl ? idx(A, x->decl) : -1;
	if (i < 0 || st->s[i] == S_OUT)
		return;
	if (st->s[i] == S_MOVED) {
		if (first(A, i))
			error_at(x->sp, "'%s' is used after it was consumed", x->name);
		return;
	}
	if (mode == M_VALUE)
		st->s[i] = S_MOVED;
}

static void body_once(struct af *A, struct node *body, struct state *st, int from_scope);

/* A loop body: runs from the entry state; every back edge must bring
 * the state back to it. */
static void loop_flow(struct af *A, struct node *x, struct node *pattern, struct node *body,
		      struct state *st, int exits_normally)
{
	struct floop fl = {.up = A->loop};
	struct state entry = *st, in = *st;
	int mark = A->n;
	A->loop = &fl;
	bind(A, pattern, &in);
	body_once(A, body, &in, mark);
	A->loop = fl.up;
	if (fl.has_cont)
		join(A, &in, &fl.cont, x, "loop");
	if (in.live) {
		for (int i = 0; i < mark; i++)
			if (entry.s[i] == S_OWNED && in.s[i] == S_MOVED && first(A, i))
				error_at(A->d[i]->sp, "'%s' is consumed inside a loop, so the next "
					 "iteration would use it again", A->d[i]->name);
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

static void branch_flow(struct af *A, struct node *x, struct state *st)
{
	/* if: the condition, then the two arms, joined. */
	struct state t = *st, e;
	int mark = A->n;
	struct node *cnd = x->a;
	if (cnd->kind == N_LET_COND) {
		flow(A, cnd->b, &t, M_VALUE);
		e = t;
		bind(A, cnd->a, &t);
	} else {
		flow(A, cnd, &t, M_VALUE);
		e = t;
	}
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
static void move_out(struct node *x, int mode, const char *what)
{
	if (mode != M_VALUE || !x->ty || !type_is_affine(x->ty))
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
		return;
	case N_MEMBER:
		if (!x->decl) {
			move_out(x, mode, "a field");
			flow(A, x->a, st, M_PLACE);
		}
		return;
	case N_INDEX:
		move_out(x, mode, "an element");
		flow(A, x->a, st, M_PLACE);
		flow(A, x->b, st, M_VALUE);
		return;
	case N_CALL: {
		struct node *callee = x->a;
		if (callee->kind == N_MEMBER && !callee->decl)
			flow(A, callee->a, st, consumes_receiver(callee) ? M_VALUE : M_PLACE);
		else if (callee->kind != N_IDENT && callee->kind != N_MEMBER)
			flow(A, callee, st, M_PLACE);
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *a = x->list[i];
			flow(A, a->kind == N_NAMED_ARG ? a->a : a, st, M_VALUE);
		}
		if (x->b) {  /* a block that may run any number of times */
			struct state in = *st;
			int mark = A->n;
			for (uint32_t i = 0; i < x->b->n; i++)
				track(A, x->b->list[i]->decl, &in);
			body_once(A, x->b->a, &in, mark);
			for (int i = 0; i < mark && in.live; i++)
				if (st->s[i] == S_OWNED && in.s[i] == S_MOVED && first(A, i))
					error_at(A->d[i]->sp, "'%s' is consumed inside a block that may run "
						 "any number of times", A->d[i]->name);
		}
		if (x->ty && x->ty->kind == TY_NEVER)
			st->live = 0;
		return;
	}
	case N_TRY:
		flow(A, x->a, st, M_VALUE);
		leak_check(A, st, 0, x->sp, "'?' may return early");
		return;
	case N_BLOCK: {
		int mark = A->n;
		for (uint32_t i = 0; i < x->n && st->live; i++)
			flow(A, x->list[i], st, M_VALUE);
		scope_end(A, st, mark);
		return;
	}
	case N_BINDING:
		flow(A, x->c, st, M_VALUE);
		bind(A, x->a, st);
		return;
	case N_ASSIGN:
		flow(A, x->b, st, M_VALUE);
		if (x->op == TOK_EQ && x->a->kind == N_IDENT && x->a->decl) {
			int i = idx(A, x->a->decl);
			if (i >= 0) {
				if (st->s[i] == S_OWNED && first(A, i))
					error_at(x->sp, "assigning to '%s' drops the affine value it holds; "
						 "consume it first", x->a->name);
				st->s[i] = S_OWNED;
				return;
			}
		}
		flow(A, x->a, st, M_PLACE);
		return;
	case N_RETURN:
		flow(A, x->a, st, M_VALUE);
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
			loop_flow(A, x, cnd->a, x->b, st, 1);
		} else {
			flow(A, cnd, st, M_VALUE);
			loop_flow(A, x, NULL, x->b, st, 1);
		}
		return;
	}
	case N_FOR:
		flow(A, x->b, st, M_PLACE);
		loop_flow(A, x, x->a, x->c, st, 1);
		return;
	case N_LOOP:
		loop_flow(A, x, NULL, x->a, st, 0);
		return;
	case N_MATCH: case N_SELECT: {
		int sel = x->kind == N_SELECT;
		if (!sel)
			flow(A, x->a, st, M_VALUE);
		struct state out = *st;
		out.live = 0;
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *arm = x->list[i];
			struct state in = *st;
			int mark = A->n;
			if (sel)
				flow(A, arm->b, &in, M_VALUE);
			bind(A, arm->a, &in);
			if (!sel)
				flow(A, arm->b, &in, M_VALUE);
			body_once(A, arm->c, &in, mark);
			join(A, &out, &in, x, sel ? "select" : "match");
		}
		*st = out;
		return;
	}
	case N_STRUCT_LIT:
		for (uint32_t i = 0; i < x->n; i++)
			flow(A, x->list[i]->a, st, M_VALUE);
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

void affine_check_fn(struct node *fn)
{
	struct af A;
	struct state st;
	memset(&A, 0, sizeof A);
	memset(&st, 0, sizeof st);
	st.live = 1;
	for (uint32_t i = 0; i < fn->n; i++)
		track(&A, fn->list[i]->decl, &st);
	flow(&A, fn->c, &st, M_VALUE);
	leak_check(&A, &st, 0, (span){0, 0, 0}, NULL);
}
