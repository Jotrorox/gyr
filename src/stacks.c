/* Data stacks. docs/stacks.md is the spec; the section numbers below
 * refer to it.
 *
 * Layout of this file:
 *
 *   1. sets, the per-function record, helpers;
 *   2. the walk: one pass over each function body collects its growing
 *      arrays, the references through which it pushes, its pushes and
 *      calls (each with the arrays in scope there), its awaits, and the
 *      shapes §2 refuses;
 *   3. the graph: reachability, contexts (§3.3), components (recursion);
 *   4. resolution: what each push and each growing call pushes onto;
 *   5. the one-on-top rule: summaries, interference, merges, the check,
 *      and the colouring (§3);
 *   6. bounds: element counts and high-water marks (§4);
 *   7. the region and its split (§5), and gyr size --stacks (§6). */

#include "stacks.h"
#include "comptime.h"
#include "guard.h"
#include "host.h"
#include "manifest.h"
#include "threads.h"
#include "types_impl.h"

#include <assert.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define DS_MAX_PARAMS 63       /* parameters a push can reach through (bit DS_RET is the result) */
#define DS_MAX_REFS 64         /* local references per function */
#define DS_MAX_CONTEXTS 64     /* main, the trap hook, the ISRs */
#define DS_MAX_ROOTS 64        /* task roots (§3.4) */
#define DS_MAX_RES_STEPS 4096  /* work per projection through branches and calls */
#define DS_RES_DEPTH 64        /* references to references, followed */

/* ---- 1. sets, records, helpers ------------------------------------------ */

#define VW (DS_MAX_VALUES / 64)
typedef struct { uint64_t w[VW]; } vset;

static void vs_put(vset *s, uint32_t i) { s->w[i >> 6] |= 1ull << (i & 63); }
static int vs_get(const vset *s, uint32_t i) { return (int)((s->w[i >> 6] >> (i & 63)) & 1); }
static int vs_or(vset *a, const vset *b)
{
	int ch = 0;
	for (int k = 0; k < VW; k++) {
		uint64_t n = a->w[k] | b->w[k];
		ch |= n != a->w[k];
		a->w[k] = n;
	}
	return ch;
}

/* What an expression names, among the arrays of one function: its own
 * growing arrays (bits of local indices), its parameters (bits), its
 * result (DS_RET), or something the pass cannot follow. */
struct sym {
	uint64_t vals;
	uint64_t params;       /* bit DS_RET: the returned local */
	uint8_t bad;
	span badsp;
};

enum { EV_PUSH, EV_CALL, EV_VALUE };

/* The calls a trailing block is given to, innermost first: their callees
 * run it, with their own arrays above the caller's (§3.2). */
struct tbc {
	struct node *call;
	uint32_t callee;
	struct tbc *up;
};

struct ev {
	uint8_t kind;
	uint8_t tb;            /* inside a trailing block */
	uint8_t query;         /* EV_PUSH: checks capacity without growing */
	span sp;
	struct node *x;        /* EV_PUSH: the receiver; EV_CALL: the N_CALL */
	uint64_t scope;        /* the function's growing arrays in scope here */
	struct tbc *tbc;       /* inside trailing blocks: the calls they are given to */
	uint32_t callee;       /* EV_CALL, EV_VALUE: function index or UINT32_MAX */
	struct sym s;          /* EV_PUSH: the receiver, resolved */
	struct sym *args;      /* EV_CALL: per parameter, resolved (NULL when the callee pushes none) */
	uint32_t nargs;
	int init;              /* EV_CALL: the local a growing result initialises, or -1 */
	uint8_t spawn, select; /* EV_CALL: run by a spawn; an arm's future (select number + 1) */
	uint8_t unknown;       /* EV_CALL: through a function value or a bound */
};

struct lval {              /* a growing array of the function */
	struct decl *decl;
	struct node *bind;     /* its N_BINDING */
	uint32_t g;            /* global index, once reachable */
};

struct lref {              /* a local reference (or struct holding references) to a growing array */
	struct decl *decl;
	struct node *init[8];  /* its initial value and what it is assigned */
	uint8_t init_slot[8];  /* starting gref slot assigned (0 for whole value) */
	uint8_t init_cnt[8];   /* number of gref slots assigned (0xFF for whole value) */
	uint32_t ninit;
	int too_many;
	struct sym s;
	int state;             /* 0 unresolved, 1 resolving, 2 done (single-slot cache) */
};

struct msg {
	span sp;
	const char *text;
};

struct return_expr {
	struct node *value;
	struct return_expr *next;
};

/* A named callback, possibly renamed by one or more let bindings. */
struct fn_alias {
	struct decl *local, *target;
	struct fn_alias *next;
};

struct sfn {
	struct fn_alias *aliases;
	struct return_expr *returns;
	struct node *fn;
	struct module *mod;
	struct lval v[DS_MAX_FN_VALUES];
	uint32_t nv;
	struct decl *ret;      /* the local a function returning a growing array returns */
	struct lref r[DS_MAX_REFS];
	uint32_t nr;
	struct ev *ev;
	uint32_t nev, capev;
	struct msg *msg;       /* shapes §2 refuses: reported when reachable */
	uint32_t nmsg, capmsg;
	uint64_t held;         /* arrays in scope at an await */
	uint32_t nselect;
	/* the graph */
	uint8_t reached, onstack, recursive, is_root, is_main_ctx;
	uint64_t ctx;          /* contexts that reach it (§3.3) */
	uint64_t roots;        /* task roots that reach it through awaits (§3.4) */
	uint32_t index, low, comp;
	/* summaries */
	uint64_t pushed;       /* bits: parameters, DS_RET */
	uint64_t queried;      /* subset whose remaining capacity is observed */
	uint64_t queried_locals;
	uint8_t generic_store; /* may overwrite a destination hidden inside T */
	vset above[DS_RET + 1];
	vset all;              /* its arrays and its callees' */
	uint32_t cnt[DS_RET + 1];
	uint32_t peak[DS_MAX_STACKS];
	uint8_t done;
};

/* Translate a returned slot directly into the caller, including a generic
 * identity function whose formal type has no slots until instantiated. */
struct projection {
	struct sfn *caller;
	struct node *call;
	struct projection *up;
};

struct sctx {
	struct projection *projection;
	uint32_t res_steps;
	struct program *p;
	arena a;
	struct sfn *f;
	uint32_t n;
	struct node **keys;
	uint32_t *vals, mask;
	struct ds_info *ds;
	/* global values: function and local index */
	uint32_t gfn[DS_MAX_VALUES], gloc[DS_MAX_VALUES];
	uint32_t ng;
	uint32_t uf[DS_MAX_VALUES];
	vset adj[DS_MAX_VALUES];
	vset reported[DS_MAX_VALUES];   /* one-on-top errors: once per pair */
	int colour[DS_MAX_VALUES];
	uint64_t ctx[DS_MAX_VALUES];
	uint32_t count[DS_MAX_VALUES], bytes[DS_MAX_VALUES], max[DS_MAX_VALUES];
	uint32_t cprev[DS_MAX_VALUES];   /* the count of the round before (§4) */
	uint8_t mcheck[DS_MAX_VALUES];
	uint32_t ncontexts, nroots;
	struct node *ctxfn[DS_MAX_CONTEXTS];
	uint8_t ctxlvl[DS_MAX_CONTEXTS];   /* a priority executor's context: its level (§3.3) */
	int errors;
	/* the walk */
	struct sfn *cur;
	uint64_t scope;
	struct tbc *tbc;
	int select;
};

static struct node *attr(struct node *fn, int kind)
{
	for (uint32_t i = 0; fn && fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == kind + 1)
			return fn->attrs->list[i];
	return NULL;
}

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

static struct type *strip(struct type *t)
{
	while (t && t->kind == TY_REF)
		t = t->a;
	return t;
}

static int is_async(const struct node *fn)
{
	return fn && (fn->flags & NF_ASYNC);
}

/* The executor an async fn's tasks run on (docs/exec.md §15): 0 thread
 * mode, 1 high, 2 mid (calls_check refused a malformed attribute). */
static int level_of(struct node *fn)
{
	struct node *a = attr(fn, ATTR_EXECUTOR);
	struct node *v = a && a->n == 1 && a->list[0]->kind == N_NAMED_ARG ? unparen(a->list[0]->a)
		: NULL;
	if (!is_async(fn) || !v || v->kind != N_IDENT || !v->name)
		return 0;
	return !strcmp(v->name, "high") ? 1 : !strcmp(v->name, "mid") ? 2 : 0;
}

static int growing(const struct type *t)
{
	return t && t->kind == TY_ARRAY && (t->sub == ARR_GROW || t->sub == ARR_SHRINK);
}

static int ref_growing(const struct type *t)
{
	return t && t->kind == TY_REF && !t->b && growing(t->a);
}

static uint32_t gref_count_rec(const struct type *t, int depth)
{
	if (!t || depth > 8)
		return 0;
	while (t && t->kind == TY_REF && !t->b && !growing(t->a))
		t = t->a;
	if (ref_growing(t))
		return 1;
	if (!t)
		return 0;
	if (t->kind == TY_ARRAY && t->sub == ARR_FIXED) {
		uint32_t n = gref_count_rec(t->a, depth + 1);
		return n && t->len > DS_MAX_FN_VALUES / n ? DS_MAX_FN_VALUES + 1 : n * t->len;
	}
	if (t->kind == TY_STRUCT) {
		struct node *s = struct_node((struct type *)t);
		uint32_t n = 0;
		for (uint32_t i = 0; s && i < s->n; i++) {
			struct node *f = s->list[i];
			if (f->kind != N_FIELD)
				continue;
			n += gref_count_rec(field_type((struct type *)t, f), depth + 1);
			if (n > DS_MAX_FN_VALUES)
				return DS_MAX_FN_VALUES + 1;
		}
		return n;
	}
	if (t->kind == TY_TUPLE) {
		uint32_t n = 0;
		for (uint32_t i = 0; i < t->n; i++) {
			n += gref_count_rec(t->list[i], depth + 1);
			if (n > DS_MAX_FN_VALUES)
				return DS_MAX_FN_VALUES + 1;
		}
		return n;
	}
	return 0;
}

uint32_t ds_gref_count(const struct type *t)
{
	return gref_count_rec(t, 0);
}

static int ds_gref_field_offset(const struct type *agg, const char *name, uint32_t *off)
{
	while (agg && agg->kind == TY_REF && !agg->b && !growing(agg->a))
		agg = agg->a;
	if (!agg || agg->kind != TY_STRUCT || !name)
		return 0;
	struct node *s = struct_node((struct type *)agg);
	uint32_t cur = 0;
	for (uint32_t i = 0; s && i < s->n; i++) {
		struct node *f = s->list[i];
		if (f->kind != N_FIELD)
			continue;
		uint32_t c = ds_gref_count(field_type((struct type *)agg, f));
		if (f->name == name || (f->name && !strcmp(f->name, name))) {
			if (!c)
				return 0;
			*off = cur;
			return 1;
		}
		cur += c;
	}
	return 0;
}

static int ds_gref_elem_offset(const struct type *agg, uint32_t idx, uint32_t *off)
{
	while (agg && agg->kind == TY_REF && !agg->b && !growing(agg->a))
		agg = agg->a;
	if (!agg || agg->kind != TY_TUPLE || idx >= agg->n)
		return 0;
	uint32_t cur = 0;
	for (uint32_t i = 0; i < agg->n; i++) {
		uint32_t c = ds_gref_count(agg->list[i]);
		if (i == idx) {
			if (!c)
				return 0;
			*off = cur;
			return 1;
		}
		cur += c;
	}
	return 0;
}

static int has_mut_gref_rec(const struct type *t, int depth)
{
	if (!t || depth > 8)
		return 0;
	while (t && t->kind == TY_REF && !t->b && !growing(t->a))
		t = t->a;
	if (ref_growing(t))
		return (t->sub & REF_MUT) != 0;
	if (!t)
		return 0;
	if (t->kind == TY_ARRAY && t->sub == ARR_FIXED)
		return has_mut_gref_rec(t->a, depth + 1);
	if (t->kind == TY_STRUCT) {
		struct node *s = struct_node((struct type *)t);
		for (uint32_t i = 0; s && i < s->n; i++) {
			struct node *f = s->list[i];
			if (f->kind == N_FIELD && has_mut_gref_rec(field_type((struct type *)t, f), depth + 1))
				return 1;
		}
		return 0;
	}
	if (t->kind == TY_TUPLE) {
		for (uint32_t i = 0; i < t->n; i++)
			if (has_mut_gref_rec(t->list[i], depth + 1))
				return 1;
		return 0;
	}
	return 0;
}

int ds_has_mut_gref(const struct type *t)
{
	return has_mut_gref_rec(t, 0);
}

/* Whether a callee given t can overwrite a mutable growing-array reference
 * inside it. A growing array passed itself (as a slice, say) can only have
 * its elements overwritten: what matters is what they hold. */
static int writes_mut_gref(const struct type *t)
{
	if (t && t->kind == TY_REF && t->a && growing(t->a))
		return has_mut_gref_rec(t->a->a, 1);
	return ds_has_mut_gref(t);
}

static uint32_t param_slot_base(const struct node *fn, uint32_t idx)
{
	uint32_t base = 0;
	for (uint32_t i = 0; i < idx && i < fn->n; i++) {
		struct decl *d = fn->list[i]->decl;
		base += d ? ds_gref_count(d->ty) : 0;
	}
	return base;
}

static uint32_t fn_slot_count(const struct node *fn)
{
	return param_slot_base(fn, fn->n);
}

static uint32_t hash_ptr(const void *p)
{
	uintptr_t v = (uintptr_t)p;
	v ^= v >> 17;
	v *= 0x9E3779B1u;
	return (uint32_t)(v ^ (v >> 15));
}

static uint32_t index_of(struct sctx *S, const struct node *fn)
{
	if (!fn || !S->mask)
		return UINT32_MAX;
	for (uint32_t h = hash_ptr(fn) & S->mask;; h = (h + 1) & S->mask) {
		if (!S->keys[h])
			return UINT32_MAX;
		if (S->keys[h] == fn)
			return S->vals[h];
	}
}

static const char *aprintf(struct sctx *S, const char *fmt, ...) DIAG_PRINTF(2, 3);
static const char *aprintf(struct sctx *S, const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	return arena_strndup(&S->a, buf, strlen(buf));
}

/* A shape §2 refuses, reported if the function is reachable. */
static void refuse(struct sctx *S, span sp, const char *text)
{
	struct sfn *F = S->cur;
	if (F->nmsg == F->capmsg) {
		uint32_t cap = F->capmsg ? F->capmsg * 2 : 4;
		struct msg *m = arena_alloc(&S->a, cap * sizeof *m);
		if (F->nmsg)
			memcpy(m, F->msg, F->nmsg * sizeof *m);
		F->msg = m;
		F->capmsg = cap;
	}
	F->msg[F->nmsg].sp = sp;
	F->msg[F->nmsg].text = text;
	F->nmsg++;
}

static struct ev *add_ev(struct sctx *S, int kind, span sp, struct node *x)
{
	struct sfn *F = S->cur;
	if (F->nev == F->capev) {
		uint32_t cap = F->capev ? F->capev * 2 : 8;
		struct ev *e = arena_alloc(&S->a, cap * sizeof *e);
		if (F->nev)
			memcpy(e, F->ev, F->nev * sizeof *e);
		F->ev = e;
		F->capev = cap;
	}
	struct ev *e = &F->ev[F->nev++];
	memset(e, 0, sizeof *e);
	e->kind = (uint8_t)kind;
	e->sp = sp;
	e->x = x;
	e->scope = S->scope;
	e->callee = UINT32_MAX;
	e->init = -1;
	e->tb = (uint8_t)(S->tbc != NULL);
	e->tbc = S->tbc;
	return e;
}

static int local_of(const struct sfn *F, const struct decl *d)
{
	for (uint32_t i = 0; i < F->nv; i++)
		if (F->v[i].decl == d)
			return (int)i;
	return -1;
}

static int param_of(const struct sfn *F, const struct decl *d)
{
	struct node *fn = F->fn;
	for (uint32_t i = 0; i < fn->n; i++)
		if (fn->list[i]->decl == d)
			return (int)i;
	return -1;
}

static struct lref *ref_of(struct sfn *F, const struct decl *d)
{
	for (uint32_t i = 0; i < F->nr; i++)
		if (F->r[i].decl == d)
			return &F->r[i];
	return NULL;
}

static const char *vname(struct sctx *S, uint32_t g)
{
	return S->f[S->gfn[g]].v[S->gloc[g]].decl->name;
}

static span vspan(struct sctx *S, uint32_t g)
{
	return S->f[S->gfn[g]].v[S->gloc[g]].decl->sp;
}

static const char *fname(const struct sfn *F)
{
	return F->fn->name ? F->fn->name : "?";
}

/* A constant: a literal, a const, comptime; -1 when not one. */
static int64_t cint(struct node *x)
{
	x = unparen(x);
	if (!x)
		return -1;
	if (x->kind == N_INT) {
		uint64_t v = 0;
		const struct source_file *f = diag_file(x->sp.file);
		for (uint32_t i = x->sp.start; f && i < x->sp.end; i++) {
			char c = f->text[i];
			if (c == '_')
				continue;
			if (c < '0' || c > '9')
				return x->val && x->val->kind == CV_INT ? (int64_t)x->val->u.i : -1;
			if (v > 0xFFFFFFFFull)
				return -1;
			v = v * 10 + (uint64_t)(c - '0');
		}
		return (int64_t)v;
	}
	if (x->kind == N_UNARY && x->op == TOK_KW_COMPTIME)
		return x->val && x->val->kind == CV_INT ? (int64_t)x->val->u.i : -1;
	if (x->kind == N_IDENT || x->kind == N_MEMBER) {
		struct decl *d = real(x->decl);
		if (d && d->kind == DK_CONST && d->val && d->val->kind == CV_INT)
			return (int64_t)d->val->u.i;
		return -1;
	}
	if (x->kind == N_BINARY) {
		int64_t a = cint(x->a), b = cint(x->b);
		if (a < 0 || b < 0)
			return -1;
		switch (x->op) {
		case TOK_PLUS: return a <= UINT32_MAX && b <= UINT32_MAX - a ? a + b : -1;
		case TOK_MINUS: return a >= b ? a - b : -1;
		case TOK_STAR: return !b || a <= UINT32_MAX / b ? a * b : -1;
		default: return -1;
		}
	}
	return -1;
}

static uint32_t sat_add(uint32_t a, uint32_t b)
{
	return a == DS_INF || b == DS_INF || (uint64_t)a + b >= DS_INF ? DS_INF : a + b;
}

static uint32_t sat_mul(uint32_t a, uint32_t b)
{
	if (!a || !b)
		return 0;
	return a == DS_INF || b == DS_INF || (uint64_t)a * b >= DS_INF ? DS_INF : a * b;
}

/* ---- 2. the walk ---------------------------------------------------------- */

static void walk(struct sctx *S, struct node *x, int depth);

static void walk_children(struct sctx *S, struct node *x, int depth)
{
	walk(S, x->a, depth + 1);
	walk(S, x->b, depth + 1);
	walk(S, x->c, depth + 1);
	walk(S, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		walk(S, x->list[i], depth + 1);
}

/* The function x.name() calls, as the checker found it. */
static struct decl *method_decl(struct sfn *F, struct type *t, const char *name)
{
	t = strip(t);
	if (!t || (t->kind != TY_STRUCT && t->kind != TY_ENUM) || !t->decl)
		return NULL;
	struct module *mods[2] = {t->decl->mod, F->mod};
	for (int i = 0; i < 2; i++) {
		struct decl *m = mods[i] ? symtab_get(&mods[i]->items, name) : NULL;
		if (!m || m->kind != DK_FN || !m->node || m->node->n == 0)
			continue;
		struct type *ft = m->ty;
		if (ft && ft->kind == TY_FN && ft->n) {
			struct type *p0 = strip(ft->list[0]);
			if (p0 && p0->kind == t->kind && p0->decl == t->decl)
				return m;
		}
	}
	return NULL;
}

/* Does the function return a growing array? */
static int returns_growing(const struct node *fn)
{
	struct type *ft = fn && fn->decl ? fn->decl->ty : NULL;
	return ft && ft->kind == TY_FN && growing(ft->a);
}

/* The fn literal a node names (docs/concept.md, function values): the
 * literal, or a let binding of one. Its body is walked where it runs,
 * at each call (or, handed to a function, as a trailing block), never
 * where it is written. */
static struct node *lambda_of(struct node *a)
{
	a = unparen(a);
	if (!a)
		return NULL;
	if (a->kind == N_TRAILING && a->op == TOK_KW_FN)
		return a;
	if (a->kind == N_IDENT && a->decl && a->decl->kind == DK_LOCAL)
		return a->decl->lambda;
	return NULL;
}

static int is_fn_lit(const struct node *x)
{
	return x && x->kind == N_TRAILING && x->op == TOK_KW_FN;
}

static void walk_call(struct sctx *S, struct node *x, int depth, int spawn, int init)
{
	struct sfn *F = S->cur;
	struct node *callee = unparen(x->a), *base = callee;
	if (base && base->kind == N_INST)
		base = unparen(base->a);
	struct decl *d = base && (base->kind == N_IDENT || base->kind == N_MEMBER)
		? real(base->decl) : NULL;
	struct node *recv = NULL;
	struct decl *fd = NULL;
	int unknown = 0;
	if (d && d->kind == DK_FN && d->node) {
		fd = d;
	} else if (d && d->kind == DK_LOCAL && d->lambda) {
		/* a local fn: its body runs here, in this scope */
		for (uint32_t i = 0; i < x->n; i++)
			walk(S, x->list[i], depth + 1);
		walk(S, d->lambda->a, depth + 1);
		return;
	} else if (d && (d->kind == DK_LOCAL || d->kind == DK_PARAM || d->kind == DK_STATIC ||
			 d->kind == DK_CONST)) {
		struct type *t = strip(d->ty);
		unknown = t && t->kind == TY_FN;
	} else if (!d && base && base->kind == N_MEMBER) {
		struct type *t = strip(base->a ? base->a->ty : NULL);
		recv = base->a;
		/* A capacity query needs the very same stack placement and
		 * specialization as a push, but adds no units in cw_call. */
		if (growing(t) && (!strcmp(base->name, "push") || !strcmp(base->name, "extend") ||
				   !strcmp(base->name, "try_reserve"))) {
			/* The push happens before its argument is built (the slot
			 * is reserved first, docs/ir.md §4): its scope is here; an
			 * extend is pushes (§8.1). */
			add_ev(S, EV_PUSH, x->sp, recv)->query = !strcmp(base->name, "try_reserve");
			walk(S, recv, depth + 1);
			for (uint32_t i = 0; i < x->n; i++)
				walk(S, x->list[i], depth + 1);
			return;
		}
		fd = t ? method_decl(F, t, base->name) : NULL;
		unknown = !fd && t && t->kind == TY_GENERIC;
	}
	if (fd && fd->node && returns_growing(fd->node) && !is_async(fd->node) && init < 0)
		refuse(S, x->sp, aprintf(S, "the growing array '%s' returns is built in place in a "
					 "local: initialise one with it (var xs = %s(...))", fd->name,
					 fd->name));
	if (fd || unknown) {
		struct ev *e = add_ev(S, EV_CALL, x->sp, x);
		e->callee = fd ? index_of(S, fd->node) : UINT32_MAX;
		e->unknown = (uint8_t)unknown;
		e->spawn = (uint8_t)spawn;
		e->init = init;
		e->select = (uint8_t)S->select;
	}
	if (recv)
		walk(S, recv, depth + 1);
	else if (!fd)
		walk(S, callee, depth + 1);
	if (x->b) {  /* a trailing block runs inside its callee (§3.2) */
		struct tbc *t = arena_alloc(&S->a, sizeof *t);
		t->call = x;
		t->callee = fd ? index_of(S, fd->node) : UINT32_MAX;
		t->up = S->tbc;
		S->tbc = t;
		walk(S, x->b, depth + 1);
		S->tbc = t->up;
	}
	int save_sel = S->select;
	S->select = 0;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *lam = lambda_of(x->list[i]);
		if (!lam) {
			walk(S, x->list[i], depth + 1);
			continue;
		}
		/* a local fn handed over runs inside its callee, as a block */
		struct tbc *t = arena_alloc(&S->a, sizeof *t);
		t->call = x;
		t->callee = fd ? index_of(S, fd->node) : UINT32_MAX;
		t->up = S->tbc;
		S->tbc = t;
		walk(S, lam->a, depth + 1);
		S->tbc = t->up;
	}
	S->select = save_sel;
}

/* Is x a value a growing array may be initialised with (§2)? */
static int growing_init(struct sctx *S, struct node *x, int *call)
{
	x = unparen(x);
	*call = 0;
	if (!x)
		return 0;
	if (x->kind == N_ARRAY || x->kind == N_ARRAY_REPEAT || x->kind == N_STRING ||
	    x->kind == N_BYTES)
		return 1;
	if (x->kind == N_CALL) {
		struct node *c = unparen(x->a);
		if (c && c->kind == N_INST)
			c = unparen(c->a);
		struct decl *d = c && (c->kind == N_IDENT || c->kind == N_MEMBER) ? real(c->decl) : NULL;
		if (d && d->kind == DK_FN && d->node && returns_growing(d->node)) {
			*call = 1;
			return 1;
		}
	}
	(void)S;
	return 0;
}

/* The named function passed to a fn parameter (see bind_fn_arg in
 * ir_lower.c). For a forwarded parameter the original call site already
 * includes its callback; a local fn is handled by lambda_of instead. */
static struct decl *named_fn(struct sfn *F, struct node *x)
{
	if (x && x->kind == N_NAMED_ARG)
		x = x->a;
	x = unparen(x);
	if (x && x->kind == N_INST)
		x = unparen(x->a);
	struct decl *d = x && (x->kind == N_IDENT || x->kind == N_MEMBER) ? real(x->decl) : NULL;
	if (d && d->kind == DK_FN && d->node)
		return d;
	if (d && d->kind == DK_LOCAL && d->ty && d->ty->kind == TY_FN)
		for (struct fn_alias *a = F->aliases; a; a = a->next)
			if (a->local == d)
				return a->target;
	return NULL;
}

static void binding(struct sctx *S, struct node *x, int depth)
{
	struct sfn *F = S->cur;
	struct node *p = x->a;
	struct decl *d = p && p->kind == N_IDENT ? real(p->decl) : NULL;
	struct type *t = d ? d->ty : NULL;
	if (t && t->kind == TY_FN && x->op == TOK_KW_LET) {
		struct decl *target = named_fn(F, x->c);
		if (target) {
			struct fn_alias *a = arena_alloc(&S->a, sizeof *a);
			*a = (struct fn_alias){d, target, F->aliases};
			F->aliases = a;
		}
	}
	if (d && growing(t)) {
		int call = 0;
		struct type *e = t->a;
		if (e && e->kind != TY_GENERIC && !is_varenum(e) && type_layout(e) == 0 && e->varsize)
			refuse(S, x->sp, aprintf(S, "'%s' holds %s, whose size is not fixed: a growing "
						 "array's elements are sized (docs/concept.md)", d->name,
						 tys(e)));
		if (!x->c || !growing_init(S, x->c, &call)) {
			refuse(S, x->c ? x->c->sp : x->sp,
			       aprintf(S, "a growing array starts empty ([]), from a literal, or from a "
				       "call that returns one; '%s' cannot be a copy of another value",
				       d->name));
		}
		if (d == F->ret) {  /* built in place in the caller's array */
			if (call)
				refuse(S, x->c->sp, aprintf(S, "'%s' is the array '%s' returns, built in its "
							   "caller's variable; it starts empty or from a "
							   "literal", d->name, fname(F)));
			struct node *c0 = unparen(x->c);
			if (c0 && ((c0->kind == N_ARRAY && c0->n) || c0->kind == N_ARRAY_REPEAT ||
				   c0->kind == N_STRING || c0->kind == N_BYTES))
				add_ev(S, EV_PUSH, x->sp, x->a);  /* the literal grows the caller's array */
			walk(S, x->c, depth + 1);
			return;
		}
		int k = -1;
		if (F->nv == DS_MAX_FN_VALUES) {
			refuse(S, x->sp, aprintf(S, "'%s' declares more than DS_MAX_FN_VALUES (%d) growing "
						 "arrays", fname(F), DS_MAX_FN_VALUES));
		} else {
			k = (int)F->nv++;
			F->v[k].decl = d;
			F->v[k].bind = x;
			F->v[k].g = UINT32_MAX;
		}
		struct node *c = unparen(x->c);
		if (call && c)
			walk_call(S, c, depth + 1, 0, k);
		else
			walk(S, x->c, depth + 1);
		if (k >= 0)
			S->scope |= 1ull << k;
		return;
	}
	if (d && (ds_gref_count(t) > 0 || (t && strip(t)->kind == TY_GENERIC && !d->mut))) {
		struct lref *r = ref_of(F, d);
		if (!r && F->nr < DS_MAX_REFS) {
			r = &F->r[F->nr++];
			r->decl = d;
		}
		if (r && x->c) {
			if (r->ninit < 8) {
				r->init_slot[r->ninit] = 0;
				r->init_cnt[r->ninit] = 0xFF;
				r->init[r->ninit++] = x->c;
			} else {
				r->too_many = 1;
			}
		}
	}
	walk(S, x->c, depth + 1);
}

static void assignment(struct sctx *S, struct node *x, int depth)
{
	struct sfn *F = S->cur;
	struct node *t = unparen(x->a);
	struct decl *d = t && t->kind == N_IDENT ? real(t->decl) : NULL;
	if (t && x->op == TOK_EQ && type_has_generic(t->ty))
		F->generic_store = 1;
	if (d && growing(d->ty) && (d->kind == DK_LOCAL || d->kind == DK_PARAM))
		refuse(S, x->sp, aprintf(S, "a growing array is not assigned: '%s' grows with push "
					 "and shrinks at the end of its scope (or with pop and clear)",
					 d->name));
	if (d && d->ty && d->ty->kind == TY_REF && ds_gref_count(d->ty) && x->b->ty &&
	    x->b->ty->kind != TY_REF && x->op == TOK_EQ)
		refuse(S, t->sp, "cannot overwrite growing-array storage through a reference");
	else if (d && d->kind == DK_LOCAL && ds_gref_count(d->ty) > 0 && x->op == TOK_EQ) {
		struct lref *r = ref_of(F, d);
		if (r) {
			if (r->ninit < 8) {
				r->init_slot[r->ninit] = 0;
				r->init_cnt[r->ninit] = 0xFF;
				r->init[r->ninit++] = x->b;
			} else {
				r->too_many = 1;
			}
		}
	} else if (t && t->kind == N_MEMBER && !t->decl && x->op == TOK_EQ &&
		   ds_gref_count(t->ty) > 0) {
		/* Field assignment d.buf = ... or d.sub.buf = ... */
		uint32_t off = 0, cnt = ds_gref_count(t->ty);
		struct node *cur = t;
		int ok = 1;
		while (cur && cur->kind == N_MEMBER && !cur->decl) {
			uint32_t foff = 0;
			if (!cur->a || !cur->a->ty || cur->a->ty->kind == TY_REF ||
			    !ds_gref_field_offset(cur->a->ty, cur->name, &foff)) {
				ok = 0;
				break;
			}
			off += foff;
			cur = unparen(cur->a);
		}
		struct decl *bd = ok && cur && cur->kind == N_IDENT ? real(cur->decl) : NULL;
		struct lref *r = bd && bd->kind == DK_LOCAL ? ref_of(F, bd) : NULL;
		if (r && off < 0xFF && cnt < 0xFF) {
			if (r->ninit < 8) {
				r->init_slot[r->ninit] = (uint8_t)off;
				r->init_cnt[r->ninit] = (uint8_t)cnt;
				r->init[r->ninit++] = x->b;
			} else {
				r->too_many = 1;
			}
		} else {
			refuse(S, t->sp, "cannot rebind a growing-array field through an alias; "
			       "pass the destination array directly");
		}
	} else if (t && x->op == TOK_EQ && ds_gref_count(t->ty) &&
		   (t->kind == N_INDEX || (d && d->kind == DK_PARAM))) {
		refuse(S, t->sp, "cannot replace a growing-array reference through a parameter "
		       "or index; pass the destination array directly");
	}
	walk(S, x->a, depth + 1);
	walk(S, x->b, depth + 1);
}

static void ret_value(struct sctx *S, struct node *v, span sp)
{
	struct sfn *F = S->cur;
	struct node *x = unparen(v);
	struct decl *d = x && x->kind == N_IDENT ? real(x->decl) : NULL;
	if (!d || d != F->ret)
		refuse(S, v ? v->sp : sp, aprintf(S, "'%s' returns a growing array, which is built in "
						  "place in its caller's variable: every return gives "
						  "the same local, declared in its outer block",
						  fname(F)));
}

/* Bounded by the AST, which the parser bounds (MAX_DEPTH). */
static void walk(struct sctx *S, struct node *x, int depth)
{
	if (!x || depth > 1000 || is_fn_lit(x))   /* a literal: walked where it runs */
		return;
	switch (x->kind) {
	case N_UNARY:
		if (x->op == TOK_KW_COMPTIME)
			return;
		if (x->op == TOK_KW_AWAIT) {
			walk(S, x->a, depth + 1);
			S->cur->held |= S->scope;
			return;
		}
		break;
	case N_BINDING:
		if (x->op == TOK_KW_CONST || x->op == TOK_KW_STATIC)
			return;
		binding(S, x, depth);
		return;
	case N_ASSIGN:
		assignment(S, x, depth);
		return;
	case N_BLOCK: case N_TRAILING: {
		uint64_t save = S->scope;
		walk_children(S, x, depth);
		S->scope = save;
		return;
	}
	case N_ARM: case N_SELECT_ARM: {
		uint64_t save = S->scope;
		if (x->kind == N_SELECT_ARM) {
			int sel = S->select;
			S->select = (int)S->cur->nselect;
			walk(S, x->b, depth + 1);
			S->select = sel;
			walk(S, x->a, depth + 1);
			walk(S, x->c, depth + 1);
		} else {
			walk_children(S, x, depth);
		}
		S->scope = save;
		return;
	}
	case N_SELECT:
		S->cur->nselect++;
		walk_children(S, x, depth);
		S->cur->held |= S->scope;
		return;
	case N_CALL:
		walk_call(S, x, depth, 0, -1);
		return;
	case N_SPAWN:
		if (x->a && x->a->kind == N_CALL) {
			walk_call(S, x->a, depth + 1, 1, -1);
			return;
		}
		break;
	case N_RETURN:
		if (x->a && !x->b) {
			struct return_expr *r = arena_alloc(&S->a, sizeof *r);
			*r = (struct return_expr){x->a, S->cur->returns};
			S->cur->returns = r;
		}
		if (S->cur->ret && !x->b)
			ret_value(S, x->a, x->sp);
		walk(S, x->a, depth + 1);
		return;
	case N_IDENT: case N_MEMBER: {
		struct decl *d = real(x->decl);
		if (d && d->kind == DK_FN && d->node) {
			struct ev *e = add_ev(S, EV_VALUE, x->sp, x);
			e->callee = index_of(S, d->node);
			return;
		}
		if (d)
			return;
		break;
	}
	case N_TY_ARRAY: case N_TY_REF: case N_TY_OPT: case N_TY_TUPLE: case N_TY_FN:
	case N_TY_BITS: case N_TY_SHARED: case N_TY_VARMODE:
		return;
	default:
		break;
	}
	walk_children(S, x, depth);
}

static int is_value_stmt(struct node *s)
{
	return s->kind != N_BINDING && s->kind != N_ASSIGN && s->kind != N_WHILE &&
	       s->kind != N_FOR && s->kind != N_OPAQUE;
}

/* The local a function returning a growing array returns: the name its
 * body's value gives, or its first return's. */
static struct decl *find_ret(struct node *x, int depth)
{
	if (!x || depth > 1000)
		return NULL;
	if (x->kind == N_RETURN && !x->b) {
		struct node *v = unparen(x->a);
		return v && v->kind == N_IDENT ? real(v->decl) : NULL;
	}
	if (x->kind == N_FN || x->kind == N_TRAILING)
		return NULL;
	struct node *k[4] = {x->a, x->b, x->c, x->d};
	for (int i = 0; i < 4; i++) {
		struct decl *d = find_ret(k[i], depth + 1);
		if (d)
			return d;
	}
	for (uint32_t i = 0; i < x->n; i++) {
		struct decl *d = find_ret(x->list[i], depth + 1);
		if (d)
			return d;
	}
	return NULL;
}

static void walk_fn(struct sctx *S, struct sfn *F)
{
	S->cur = F;
	S->scope = 0;
	S->tbc = NULL;
	S->select = 0;
	struct node *fn = F->fn, *body = fn->c;
	uint32_t pslots = 0;
	for (uint32_t i = 0; i < fn->n; i++) {
		struct node *prm = fn->list[i];
		uint32_t cnt = prm->decl ? ds_gref_count(prm->decl->ty) : 0;
		if (prm->decl && growing(prm->decl->ty))
			refuse(S, prm->sp, aprintf(S, "a growing array is passed by reference: write "
						   "'%s: &mut %s'", prm->name, tys(prm->decl->ty)));
		else if (cnt && pslots + cnt > DS_MAX_PARAMS)
			refuse(S, prm->sp, aprintf(S, "a reference to a growing array as parameter %u "
						   "(the pass follows %d)", i + 1, DS_MAX_PARAMS));
		pslots += cnt;
	}
	if (returns_growing(fn) && is_async(fn))
		refuse(S, fn->nsp, aprintf(S, "an async fn cannot return a growing array: its result "
					   "would live in its task's state, not on a data stack"));
	else if (returns_growing(fn)) {
		struct node *tail = body && body->kind == N_BLOCK && body->n &&
			is_value_stmt(body->list[body->n - 1]) ? unparen(body->list[body->n - 1]) : NULL;
		struct decl *d = tail && tail->kind == N_IDENT ? real(tail->decl) : NULL;
		if (!d)
			d = find_ret(body, 0);
		int outer = 0;
		for (uint32_t i = 0; d && body && body->kind == N_BLOCK && i < body->n; i++) {
			struct node *s = body->list[i];
			if (s->kind == N_BINDING && s->a && s->a->kind == N_IDENT && real(s->a->decl) == d)
				outer = 1;
		}
		F->ret = d && outer && growing(d->ty) ? d : NULL;
		if (!F->ret)
			refuse(S, fn->nsp, aprintf(S, "'%s' returns a growing array, which is built in place "
						   "in its caller's variable: it returns one local, "
						   "declared in its outer block", fname(F)));
		else if (tail && tail->kind != N_IDENT)
			ret_value(S, tail, tail->sp);
		else if (!tail && body && body->kind == N_BLOCK && body->n &&
			 is_value_stmt(body->list[body->n - 1]) &&
			 body->list[body->n - 1]->kind != N_RETURN)
			ret_value(S, body->list[body->n - 1], body->list[body->n - 1]->sp);
	}
	walk(S, body, 0);
}

/* ---- 3. the graph --------------------------------------------------------- */

static void add_fn(struct sctx *S, struct node *fn, struct module *m)
{
	if (!fn->c)
		return;
	if (S->f) {
		struct sfn *F = &S->f[S->n];
		F->fn = fn;
		F->mod = m;
		F->comp = F->index = UINT32_MAX;
		uint32_t h = hash_ptr(fn) & S->mask;
		while (S->keys[h])
			h = (h + 1) & S->mask;
		S->keys[h] = fn;
		S->vals[h] = S->n;
	}
	S->n++;
}

static void collect(struct sctx *S)
{
	for (uint32_t i = 0; i < S->p->nmods; i++) {
		struct module *m = S->p->mods[i];
		for (uint32_t j = 0; j < m->nfiles; j++) {
			struct node *root = m->files[j].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind == N_FN)
					add_fn(S, x, m);
				else if (x->kind == N_TRAIT)
					for (uint32_t t = 0; t < x->n; t++)
						if (x->list[t]->kind == N_FN)
							add_fn(S, x->list[t], m);
			}
		}
	}
}


/* Breadth first from v over calls and values, setting bit in the mask
 * (ctx, or roots with only_async). */
static void spread(struct sctx *S, uint32_t v, uint64_t bit, int roots, uint32_t *q, int lvl)
{
	uint32_t qh = 0, qt = 0;
	q[qt++] = v;
	if (roots)
		S->f[v].roots |= bit;
	else
		S->f[v].ctx |= bit;
	while (qh < qt) {
		struct sfn *F = &S->f[q[qh++]];
		F->reached = 1;
		for (uint32_t i = 0; i < F->nev; i++) {
			struct ev *e = &F->ev[i];
			uint32_t w = e->callee;
			if (e->kind == EV_PUSH || w == UINT32_MAX)
				continue;
			if (roots && (!is_async(S->f[w].fn) || e->spawn))
				continue;  /* a task root's own tree: awaited async code */
			if (!roots && lvl >= 0 && e->spawn && level_of(S->f[w].fn) != lvl)
				continue;  /* a task of another executor: its context (§3.3) */
			uint64_t *m = roots ? &S->f[w].roots : &S->f[w].ctx;
			if (!(*m & bit)) {
				*m |= bit;
				q[qt++] = w;
			}
		}
	}
}

static void reach(struct sctx *S)
{
	uint32_t *q = arena_alloc(&S->a, (S->n + 1) * sizeof *q);
	/* Contexts (§3.3): main (bit 0), each #[trap] and #[isr] function. */
	S->ncontexts = 1;
	for (uint32_t i = 0; i < S->n; i++) {
		struct sfn *F = &S->f[i];
		/* a thread program runs as main's does, on data stacks of its
		 * own (each thread maps its own, docs/threads.md §7): nothing
		 * preempts it, so it is main's context for the assignment */
		int main = (F->mod == S->p->mods[0] && F->fn->name && !strcmp(F->fn->name, "main")) ||
			   threads_index(S->p, F->fn) ||
			   ((S->p->lib || (S->p->host_mf && S->p->host_mf->arch == HOST_ARCH_WASM32)) &&
			    fn_is_c_export(F->fn));
		int other = attr(F->fn, ATTR_ISR) || attr(F->fn, ATTR_TRAP) || attr(F->fn, ATTR_THREAD) ||
			F->fn->op == TOK_KW_CORE;   /* a core block's program (docs/cores.md §2) */;
		if (!main && !other)
			continue;
		uint32_t c = main ? 0 : S->ncontexts < DS_MAX_CONTEXTS ? S->ncontexts : DS_MAX_CONTEXTS - 1;
		if (!main && S->ncontexts < DS_MAX_CONTEXTS)
			S->ncontexts++;
		if (main) {
			F->is_main_ctx = 1;
			if (!S->ctxfn[0] || (F->mod == S->p->mods[0] && F->fn->name && !strcmp(F->fn->name, "main")))
				S->ctxfn[0] = F->fn;
		} else {
			S->ctxfn[c] = F->fn;
		}
		spread(S, i, 1ull << c, 0, q, main ? 0 : -1);
	}
	/* Each priority executor (docs/exec.md §15) is a context: it preempts
	 * thread mode's tasks, and the other executor's, anywhere; its tasks
	 * do not preempt each other. */
	for (int lvl = 1; lvl <= 2; lvl++) {
		uint32_t c = UINT32_MAX;
		for (uint32_t i = 0; i < S->n; i++) {
			if (level_of(S->f[i].fn) != lvl)
				continue;
			if (c == UINT32_MAX) {
				c = S->ncontexts < DS_MAX_CONTEXTS ? S->ncontexts : DS_MAX_CONTEXTS - 1;
				if (S->ncontexts < DS_MAX_CONTEXTS)
					S->ncontexts++;
				S->ctxfn[c] = NULL;
				S->ctxlvl[c] = (uint8_t)lvl;
			}
			spread(S, i, 1ull << c, 0, q, lvl);
		}
	}
	/* Task roots (§3.4): async main and every async fn a spawn runs. */
	for (uint32_t i = 0; i < S->n; i++) {
		struct sfn *F = &S->f[i];
		if (!F->reached)
			continue;
		for (uint32_t k = 0; k < F->nev; k++) {
			struct ev *e = &F->ev[k];
			if (e->kind == EV_CALL && e->spawn && e->callee != UINT32_MAX)
				S->f[e->callee].is_root = 1;
		}
		if (is_async(F->fn) && F->fn->name && F->mod == S->p->mods[0] &&
		    (!strcmp(F->fn->name, "main") || F->fn->op == TOK_KW_CORE))
			F->is_root = 1;   /* a core's async main too (docs/cores.md §1) */
	}
	for (uint32_t i = 0; i < S->n; i++)
		if (S->f[i].is_root && S->nroots < DS_MAX_ROOTS)
			spread(S, i, 1ull << S->nroots++, 1, q, -1);
}

/* Tarjan's components with explicit stacks; fills order[] callee first. */
static uint32_t components(struct sctx *S, uint32_t *order)
{
	uint32_t n = S->n, idx = 0, no = 0, comps = 0;
	uint32_t *stk = arena_alloc(&S->a, (n + 1) * sizeof *stk), sp = 0;
	uint32_t *cs = arena_alloc(&S->a, (n + 1) * sizeof *cs), *ce = arena_alloc(&S->a,
										(n + 1) * sizeof *ce);
	for (uint32_t r = 0; r < n; r++) {
		if (!S->f[r].reached || S->f[r].index != UINT32_MAX)
			continue;
		uint32_t top = 0;
		cs[top] = r;
		ce[top] = 0;
		S->f[r].index = S->f[r].low = idx++;
		stk[sp++] = r;
		S->f[r].onstack = 1;
		while (1) {
			uint32_t v = cs[top];
			struct sfn *F = &S->f[v];
			if (ce[top] < F->nev) {
				struct ev *e = &F->ev[ce[top]++];
				uint32_t w = e->callee;
				if (e->kind == EV_PUSH || w == UINT32_MAX || !S->f[w].reached)
					continue;
				if (w == v)
					F->recursive = 1;
				if (S->f[w].index == UINT32_MAX) {
					S->f[w].index = S->f[w].low = idx++;
					stk[sp++] = w;
					S->f[w].onstack = 1;
					cs[++top] = w;
					ce[top] = 0;
				} else if (S->f[w].onstack && S->f[w].index < F->low) {
					F->low = S->f[w].index;
				}
				continue;
			}
			if (F->low == F->index) {
				uint32_t first = no, w;
				do {
					w = stk[--sp];
					S->f[w].onstack = 0;
					S->f[w].comp = comps;
					order[no++] = w;
				} while (w != v);
				if (no - first > 1)
					for (uint32_t k = first; k < no; k++)
						S->f[order[k]].recursive = 1;
				comps++;
			}
			if (top == 0)
				break;
			top--;
			struct sfn *P = &S->f[cs[top]];
			if (F->low < P->low)
				P->low = F->low;
		}
	}
	return no;
}

/* ---- 4. resolution -------------------------------------------------------- */

static struct sym res(struct sctx *S, struct sfn *F, struct node *x, int depth);

static struct sym sym_or(struct sym a, struct sym b)
{
	a.vals |= b.vals;
	a.params |= b.params;
	if (b.bad && !a.bad) {
		a.bad = b.bad;
		a.badsp = b.badsp;
	}
	return a;
}

static struct sym bad_sym(span sp)
{
	struct sym s = {0, 0, 1, sp};
	return s;
}

static struct node *tail_of(struct node *x)
{
	x = unparen(x);
	while (x && x->kind == N_BLOCK) {
		if (!x->n || !is_value_stmt(x->list[x->n - 1]))
			return NULL;
		x = unparen(x->list[x->n - 1]);
	}
	return x;
}

static struct sym res_slot(struct sctx *S, struct sfn *F, struct node *x, uint32_t slot,
			   int depth);
static struct node *arg_for(struct node *x, struct node *fn, uint32_t i);

static struct sym res_ref_slot(struct sctx *S, struct sfn *F, struct lref *r, uint32_t slot,
			       int depth)
{
	struct sym s = {0, 0, 0, {0, 0, 0}};
	int single = !S->projection && ds_gref_count(r->decl->ty) == 1 && slot == 0;
	if (single && r->state == 2)
		return r->s;
	if (r->state == 1 || depth > DS_RES_DEPTH)
		return bad_sym(r->decl->sp);
	int prev = r->state;
	r->state = 1;
	int any = 0;
	for (uint32_t i = 0; i < r->ninit; i++) {
		if (r->init_cnt[i] == 0xFF) {
			s = sym_or(s, res_slot(S, F, r->init[i], slot, depth + 1));
			any = 1;
		} else if (slot >= r->init_slot[i] && slot < (uint32_t)r->init_slot[i] + r->init_cnt[i]) {
			s = sym_or(s, res_slot(S, F, r->init[i], slot - r->init_slot[i], depth + 1));
			any = 1;
		}
	}
	if (r->too_many || !any)
		s = sym_or(s, bad_sym(r->decl->sp));
	if (single) {
		r->s = s;
		r->state = 2;
	} else {
		r->state = prev;
	}
	return s;
}

/* What slot `slot` of x names among F's arrays (§3.1). */
static struct sym res_slot(struct sctx *S, struct sfn *F, struct node *x, uint32_t slot,
			   int depth)
{
	struct sym s = {0, 0, 0, {0, 0, 0}};
	x = unparen(x);
	if (!depth)
		S->res_steps = 0;
	if (!x)
		return bad_sym(F->fn->sp);
	if (depth > DS_RES_DEPTH || ++S->res_steps > DS_MAX_RES_STEPS) {
		s = bad_sym(x->sp);
		s.bad = depth > DS_RES_DEPTH ? 2 : 3;
		return s;
	}
	switch (x->kind) {
	case N_UNARY:
		if (x->op == TOK_AMP)
			return res_slot(S, F, x->a, slot, depth + 1);
		break;
	case N_IDENT: case N_SELF: {
		struct decl *d = real(x->decl);
		if (x->kind == N_SELF && F->fn->n && (F->fn->list[0]->flags & NF_SELF))
			d = F->fn->list[0]->decl;
		if (!d)
			break;
		int k = local_of(F, d);
		if (S->projection && (k >= 0 || d == F->ret))
			return bad_sym(x->sp);
		if (k >= 0 && slot == 0) {
			s.vals = 1ull << k;
			return s;
		}
		if (d == F->ret && slot == 0) {
			s.params = 1ull << DS_RET;
			return s;
		}
		k = param_of(F, d);
		if (k >= 0 && S->projection) {
			if (d->mut)
				return bad_sym(x->sp);
			struct projection *p = S->projection;
			struct node *arg = arg_for(p->call, F->fn, (uint32_t)k);
			S->projection = p->up;
			s = arg ? res_slot(S, p->caller, arg, slot, depth + 1) : bad_sym(p->call->sp);
			S->projection = p;
			return s;
		}
		if (k >= 0 && slot < ds_gref_count(d->ty)) {
			uint32_t bit = param_slot_base(F->fn, (uint32_t)k) + slot;
			if (bit < DS_MAX_PARAMS) {
				s.params = 1ull << bit;
				return s;
			}
		}
		struct lref *r = ref_of(F, d);
		if (r)
			return res_ref_slot(S, F, r, slot, depth);
		break;
	}
	case N_IF: {
		struct node *a = tail_of(x->b), *b = tail_of(x->c);
		if (!a || !b)
			break;
		return sym_or(res_slot(S, F, a, slot, depth + 1), res_slot(S, F, b, slot, depth + 1));
	}
	case N_BLOCK: {
		struct node *t = tail_of(x);
		if (t)
			return res_slot(S, F, t, slot, depth + 1);
		break;
	}
	case N_MATCH: {
		int any = 0;
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *t = tail_of(x->list[i]->c);
			if (!t)
				return bad_sym(x->sp);
			s = sym_or(s, res_slot(S, F, t, slot, depth + 1));
			any = 1;
		}
		if (any)
			return s;
		break;
	}
	case N_STRUCT_LIT: {
		struct type *st = x->ty;
		while (st && st->kind == TY_REF && !st->b && !growing(st->a))
			st = st->a;
		struct node *sn = st && st->kind == TY_STRUCT ? struct_node(st) : NULL;
		uint32_t cur = 0;
		for (uint32_t i = 0; sn && i < sn->n; i++) {
			struct node *f = sn->list[i];
			if (f->kind != N_FIELD)
				continue;
			uint32_t c = ds_gref_count(field_type(st, f));
			if (c && slot >= cur && slot < cur + c) {
				for (uint32_t j = 0; j < x->n; j++)
					if (x->list[j]->name == f->name)
						return res_slot(S, F, x->list[j]->a, slot - cur, depth + 1);
				break;
			}
			cur += c;
		}
		break;
	}
	case N_TUPLE: {
		struct type *tt = x->ty;
		uint32_t cur = 0;
		for (uint32_t i = 0; tt && tt->kind == TY_TUPLE && i < tt->n && i < x->n; i++) {
			uint32_t c = ds_gref_count(tt->list[i]);
			if (c && slot >= cur && slot < cur + c)
				return res_slot(S, F, x->list[i], slot - cur, depth + 1);
			cur += c;
		}
		break;
	}
	case N_MEMBER: {
		if (!x->decl && x->a) {
			uint32_t foff = 0;
			if (ds_gref_field_offset(x->a->ty, x->name, &foff))
				return res_slot(S, F, x->a, foff + slot, depth + 1);
			/* tuple element .0, .1, ... */
			struct type *bt = x->a->ty;
			while (bt && bt->kind == TY_REF && !bt->b && !growing(bt->a))
				bt = bt->a;
			if (bt && bt->kind == TY_TUPLE && x->name && x->name[0] >= '0' && x->name[0] <= '9') {
				uint32_t idx = (uint32_t)atoi(x->name);
				if (ds_gref_elem_offset(bt, idx, &foff))
					return res_slot(S, F, x->a, foff + slot, depth + 1);
			}
		}
		break;
	}
	case N_ARRAY: {
		struct type *t = x->ty;
		uint32_t n = t && t->kind == TY_ARRAY ? ds_gref_count(t->a) : 0;
		if (n && slot / n < x->n)
			return res_slot(S, F, x->list[slot / n], slot % n, depth + 1);
		break;
	}
	case N_INDEX: {
		struct type *t = strip(x->a->ty);
		int64_t i = cint(x->b);
		if (t && t->kind == TY_ARRAY && t->sub == ARR_FIXED && i >= 0 &&
		    i < t->len && ds_gref_count(t) <= DS_MAX_FN_VALUES)
			return res_slot(S, F, x->a, (uint32_t)i * ds_gref_count(t->a) + slot, depth + 1);
		break;
	}
	case N_CALL: {
		struct node *callee = unparen(x->a), *base = callee;
		if (base && base->kind == N_INST)
			base = unparen(base->a);
		struct decl *d = base && (base->kind == N_IDENT || base->kind == N_MEMBER)
			? real(base->decl) : NULL;
		struct decl *fd = d && d->kind == DK_FN && d->node ? d : NULL;
		if (!d && base && base->kind == N_MEMBER) {
			struct type *t = strip(base->a ? base->a->ty : NULL);
			fd = t ? method_decl(F, t, base->name) : NULL;
		}
		uint32_t ci = fd ? index_of(S, fd->node) : UINT32_MAX;
		struct sfn *C = ci != UINT32_MAX ? &S->f[ci] : NULL;
		struct node *tail = C && C->fn->c ? tail_of(C->fn->c) : NULL;
		if (C && (tail || C->returns)) {
			struct type *ft = C->fn->decl ? C->fn->decl->ty : NULL;
			struct type *rt = ft && ft->kind == TY_FN ? ft->a : NULL;
			if (rt && strip(rt)->kind != TY_GENERIC &&
			    ds_gref_count(rt) != ds_gref_count(x->ty))
				return bad_sym(x->sp);
			struct projection p = {F, x, S->projection};
			S->projection = &p;
			if (tail && tail->kind != N_RETURN && (!tail->ty || tail->ty->kind != TY_NEVER))
				s = res_slot(S, C, tail, slot, depth + 1);
			for (struct return_expr *r = C->returns; r && !s.bad; r = r->next)
				s = sym_or(s, res_slot(S, C, r->value, slot, depth + 1));
			S->projection = p.up;
			if (s.bad || s.vals || s.params)
				return s;
		}
		break;
	}
	default:
		break;
	}
	return bad_sym(x->sp);
}

/* What x names among F's arrays (§3.1). */
static struct sym res(struct sctx *S, struct sfn *F, struct node *x, int depth)
{
	return res_slot(S, F, x, 0, depth);
}

static int popcount64(uint64_t v)
{
	int n = 0;
	for (; v; v &= v - 1)
		n++;
	return n;
}

/* The argument of call x for parameter i of fn (a method's receiver is
 * parameter 0), or NULL. */
static struct node *arg_for(struct node *x, struct node *fn, uint32_t i)
{
	struct node *callee = unparen(x->a), *base = callee;
	if (base && base->kind == N_INST)
		base = unparen(base->a);
	/* x.f(args): the receiver is f's first parameter, `self` or a
	 * parameter of x's type (re.replace(&mut out, …)), as ir_lower's
	 * method calls pass it; T.f(args) on a type is no method call */
	int method = base && base->kind == N_MEMBER && !base->decl && fn->n &&
		     ((fn->list[0]->flags & NF_SELF) ||
		      (base->a && base->a->ty && base->a->ty != t_type && base->a->ty != t_error));
	if (method) {
		if (i == 0)
			return base->a;
		i--;
	}
	const char *pname = i + (method ? 1 : 0) < fn->n ? fn->list[i + (method ? 1 : 0)]->name : NULL;
	for (uint32_t k = 0; k < x->n; k++)
		if (x->list[k]->kind == N_NAMED_ARG && x->list[k]->name == pname)
			return x->list[k]->a;
	uint32_t pos = 0;
	for (uint32_t k = 0; k < x->n; k++) {
		if (x->list[k]->kind == N_NAMED_ARG)
			continue;
		if (pos++ == i)
			return x->list[k];
	}
	return NULL;
}

/* Resolves the receivers of pushes and the arguments a callee may push
 * onto; reports what cannot be followed (§3.1). */
static void resolve_events(struct sctx *S, struct sfn *F)
{
	for (uint32_t k = 0; k < F->nev; k++) {
		struct ev *e = &F->ev[k];
		if (e->kind == EV_PUSH) {
			e->s = res(S, F, e->x, 0);
			continue;
		}
		if (e->kind != EV_CALL)
			continue;
		if (e->callee == UINT32_MAX) {
			F->generic_store = 1;
			for (uint32_t i = 0; i < e->x->n; i++) {
				struct node *a = e->x->list[i];
				struct type *t = a->ty;
				if (ds_has_mut_gref(t)) {
					error_at(a->sp, "cannot tell whether this call grows the array: it "
						 "goes through %s",
						 e->unknown ? "a function value or a trait bound"
						 : "a function the pass cannot see");
					S->errors++;
				}
			}
			continue;
		}
		struct node *fn = S->f[e->callee].fn;
		uint32_t nslots = fn_slot_count(fn);
		e->nargs = nslots < DS_MAX_PARAMS ? nslots : DS_MAX_PARAMS;
		e->args = arena_alloc(&S->a, (e->nargs + 1) * sizeof *e->args);
		uint32_t pbase = 0;
		for (uint32_t i = 0; i < fn->n; i++) {
			struct decl *pd = fn->list[i]->decl;
			uint32_t cnt = pd ? ds_gref_count(pd->ty) : 0;
			if (!cnt)
				continue;
			struct node *a = arg_for(e->x, fn, i);
			/* A generic field that expands into extra slots would shift
			 * the following fields relative to this function's summary. */
			if (a && ds_gref_count(a->ty) != cnt && !growing(a->ty)) {
				error_at(a->sp, "generic substitution changes the growing-array fields "
					 "of '%s'; pass the destination directly", pd->name);
				S->errors++;
			}
			for (uint32_t ps = 0; ps < cnt && pbase + ps < e->nargs; ps++)
				e->args[pbase + ps] = a ? res_slot(S, F, a, ps, 0) : bad_sym(e->sp);
			pbase += cnt;
		}
	}
}

/* ---- 5. the one-on-top rule ----------------------------------------------- */

static uint32_t find(struct sctx *S, uint32_t v)
{
	while (S->uf[v] != v) {
		S->uf[v] = S->uf[S->uf[v]];
		v = S->uf[v];
	}
	return v;
}

static void unite(struct sctx *S, uint32_t a, uint32_t b)
{
	a = find(S, a);
	b = find(S, b);
	if (a != b) {
		if (a < b)
			S->uf[b] = a;
		else
			S->uf[a] = b;
	}
}

/* The global values of a scope mask of F. */
static vset gscope(struct sctx *S, struct sfn *F, uint64_t m)
{
	vset r;
	memset(&r, 0, sizeof r);
	for (uint32_t k = 0; k < F->nv; k++)
		if ((m >> k & 1) && F->v[k].g != UINT32_MAX)
			vs_put(&r, F->v[k].g);
	return r;
}

/* What the callees of the trailing blocks around e keep above (§3.2). */
static vset tb_above(struct sctx *S, const struct ev *e)
{
	vset r;
	memset(&r, 0, sizeof r);
	for (struct tbc *t = e->tbc; t; t = t->up)
		if (t->callee != UINT32_MAX)
			vs_or(&r, &S->f[t->callee].all);
	return r;
}

/* The symbol a pushed bit b of callee c lands on at call e. */
static struct sym arg_sym(struct sfn *F, const struct ev *e, uint32_t b)
{
	struct sym s = {0, 0, 0, {0, 0, 0}};
	if (b == DS_RET) {
		if (e->init >= 0)
			s.vals = 1ull << e->init;
		else
			s.params = 0;
		return s;
	}
	(void)F;
	return b < e->nargs ? e->args[b] : s;
}

/* Even a proven array can share a larger stack. Preserve its explicit
 * max for capacity queries, including through a helper's parameter. */
static int query_of(struct sfn *F, struct sym s)
{
	uint64_t old = F->queried;
	F->queried |= s.params;
	F->queried_locals |= s.vals;
	return F->queried != old;
}

/* One round of F's summary from its events; returns whether it changed. */
static int summarise(struct sctx *S, struct sfn *F)
{
	int ch = 0;
	for (uint32_t k = 0; k < F->nev; k++) {
		struct ev *e = &F->ev[k];
		vset up = gscope(S, F, e->scope), tb = tb_above(S, e);
		vs_or(&up, &tb);
		if (e->kind == EV_PUSH) {
			if (e->query)
				ch |= query_of(F, e->s);
			for (uint32_t b = 0; b <= DS_RET; b++)
				if (e->s.params >> b & 1) {
					ch |= !(F->pushed >> b & 1);
					F->pushed |= 1ull << b;
					ch |= vs_or(&F->above[b], &up);
				}
			continue;
		}
		if (e->kind != EV_CALL || e->callee == UINT32_MAX)
			continue;
		struct sfn *C = &S->f[e->callee];
		if (C->generic_store && !F->generic_store) {
			F->generic_store = 1;
			ch = 1;
		}
		for (uint32_t b = 0; b <= DS_RET; b++) {
			if (!(C->pushed >> b & 1))
				continue;
			struct sym a = arg_sym(F, e, b);
			if (C->queried >> b & 1)
				ch |= query_of(F, a);
			vset w = up;
			vs_or(&w, &C->above[b]);
			for (uint32_t pb = 0; pb <= DS_RET; pb++)
				if (a.params >> pb & 1) {
					ch |= !(F->pushed >> pb & 1);
					F->pushed |= 1ull << pb;
					ch |= vs_or(&F->above[pb], &w);
				}
		}
	}
	return ch;
}

static void one_on_top(struct sctx *S, struct sfn *F, const struct ev *e, uint32_t v, uint32_t w,
		       const char *how)
{
	if (find(S, v) != find(S, w)) {
		vs_put(&S->adj[v], w);
		vs_put(&S->adj[w], v);
		return;
	}
	if (vs_get(&S->reported[v], w))
		return;
	vs_put(&S->reported[v], w);
	if (e->kind == EV_PUSH)
		error_at(e->sp, "push onto '%s' while '%s' is on top of its data stack", vname(S, v),
			 vname(S, w));
	else
		error_at(e->sp, "this call of '%s' pushes onto '%s' while '%s' is on top of its data "
			 "stack", fname(&S->f[e->callee]), vname(S, v), vname(S, w));
	if (v == w)
		note_at(vspan(S, w), "'%s' of an outer call of '%s' is below the one this call "
			"declares, on the same stack%s", vname(S, w), fname(&S->f[S->gfn[w]]), how);
	else
		note_at(vspan(S, w), "'%s' is declared after '%s' and is still in scope; the two "
			"share a stack because %s", vname(S, w), vname(S, v), how);
	S->errors++;
	(void)F;
}

/* Why v's class is one stack: the reason for a message. */
static const char *why_shared(struct sctx *S, uint32_t v)
{
	(void)S;
	(void)v;
	return "one reference may point to either (docs/concept.md)";
}

/* wide: 0 the arrays in scope after it are above; 1 (an async callee,
 * whose future may run later) every other array of F; 2 (a spawned task)
 * every other array of the program. */
static void edges_from(struct sctx *S, struct sfn *F, const struct ev *e, struct sym s,
		       const vset *above, int wide)
{
	for (uint32_t k = 0; k < F->nv; k++) {
		if (!(s.vals >> k & 1) || F->v[k].g == UINT32_MAX)
			continue;
		uint32_t v = F->v[k].g;
		for (uint32_t j = wide ? 0 : k + 1; j < F->nv; j++)
			if (j != k && (wide || (e->scope >> j & 1)) && F->v[j].g != UINT32_MAX)
				one_on_top(S, F, e, v, F->v[j].g, why_shared(S, v));
		for (uint32_t w = 0; wide == 2 && w < S->ng; w++)
			if (S->gfn[w] != (uint32_t)(F - S->f))
				one_on_top(S, F, e, v, w, why_shared(S, v));
		for (uint32_t w = 0; w < S->ng; w++)
			if (vs_get(above, w))
				one_on_top(S, F, e, v, w, why_shared(S, v));
	}
}

static void interference(struct sctx *S, struct sfn *F)
{
	for (uint32_t k = 0; k < F->nev; k++) {
		struct ev *e = &F->ev[k];
		vset tb = tb_above(S, e);
		if (e->kind == EV_PUSH) {
			edges_from(S, F, e, e->s, &tb, 0);
			continue;
		}
		if (e->kind != EV_CALL || e->callee == UINT32_MAX)
			continue;
		struct sfn *C = &S->f[e->callee];
		for (uint32_t b = 0; b <= DS_RET; b++) {
			if (!(C->pushed >> b & 1))
				continue;
			vset w = tb;
			vs_or(&w, &C->above[b]);
			edges_from(S, F, e, arg_sym(F, e, b), &w,
				   e->spawn ? 2 : is_async(C->fn) && b != DS_RET ? 1 : 0);
		}
	}
}

/* Checks what a push or a growing call pushes onto can be followed:
 * one stack, known here (§3.1). */
static void check_syms(struct sctx *S, struct sfn *F)
{
	for (uint32_t k = 0; k < F->nev; k++) {
		struct ev *e = &F->ev[k];
		struct sym s[DS_RET + 1];
		uint32_t ns = 0;
		if (e->kind == EV_PUSH) {
			s[ns++] = e->s;
		} else if (e->kind == EV_CALL && e->callee != UINT32_MAX) {
			struct sfn *C = &S->f[e->callee];
			/* A write through &mut T could replace a reference inside
			 * the caller's record without changing its local binding.
			 * Transparent forwarding has no such effect. */
			for (uint32_t j = 0; C->generic_store && j < C->fn->n; j++) {
				struct decl *d = C->fn->list[j]->decl;
				if (!d || !type_has_generic(d->ty) || ds_gref_count(d->ty))
					continue;
				struct node *a = arg_for(e->x, C->fn, j);
				if (a && writes_mut_gref(a->ty)) {
					error_at(a->sp, "generic call of '%s' may replace a growing-array "
						 "reference hidden in '%s'", fname(C), d->name);
					note_at(d->sp, "pass the growing array directly or use a parameter "
						"that exposes its fields");
					S->errors++;
					break;
				}
			}
			for (uint32_t b = 0; b < DS_RET && b < e->nargs; b++)
				if (C->pushed >> b & 1)
					s[ns++] = e->args[b];
		}
		for (uint32_t i = 0; i < ns; i++) {
			struct sym *y = &s[i];
			const char *what = e->kind == EV_PUSH ? "this push" : "this call";
			if (y->bad || (!y->vals && !y->params)) {
				error_at(y->bad ? y->badsp : e->sp, "cannot determine the data stack for %s", what);
				if (y->bad == 2)
					note_at(e->sp, "following the destination exceeds DS_RES_DEPTH (%d)",
						DS_RES_DEPTH);
				else if (y->bad == 3)
					note_at(e->sp, "following the destination exceeds DS_MAX_RES_STEPS (%d)",
						DS_MAX_RES_STEPS);
				else
					note_at(e->sp, "pass the destination directly or use a constant index "
						"into a fixed array");
				S->errors++;
			} else if ((y->vals && y->params) || popcount64(y->params) > 1) {
				error_at(e->sp, "%s may grow a parameter's array or another one; a "
					 "reference that is pushed through names one of them", what);
				note_at(e->sp, "the destinations may use different stacks or bounds; pass one "
					"destination directly");
				S->errors++;
			} else if (popcount64(y->vals) > 1) {
				uint32_t first = UINT32_MAX;
				for (uint32_t j = 0; j < F->nv; j++)
					if ((y->vals >> j & 1) && F->v[j].g != UINT32_MAX) {
						if (first == UINT32_MAX)
							first = F->v[j].g;
						else
							unite(S, first, F->v[j].g);
					}
			}
		}
	}
}

/* Contexts, tasks and their instances (§3.3, §3.4): what cannot share a
 * stack whatever the scopes say. */
static const char *ctx_name(struct sctx *S, uint64_t m, char *buf, size_t n)
{
	int c = 0;
	while (c < 63 && !(m >> c & 1))
		c++;
	if (c == 0)
		snprintf(buf, n, "main");
	else if (S->ctxlvl[c])
		snprintf(buf, n, "the %s executor's tasks", S->ctxlvl[c] == 1 ? "high" : "mid");
	else if (S->ctxfn[c] && S->ctxfn[c]->op == TOK_KW_CORE)
		snprintf(buf, n, "the program of %s", S->ctxfn[c]->name);
	else
		snprintf(buf, n, "%s '%s'", attr(S->ctxfn[c], ATTR_ISR) ? "ISR" : "the trap hook",
			 S->ctxfn[c] && S->ctxfn[c]->name ? S->ctxfn[c]->name : "?");
	return buf;
}

/* Does the awaited tree of function c reach t? */
static int reaches(struct sctx *S, uint32_t c, uint32_t t, uint32_t *q, uint8_t *seen)
{
	memset(seen, 0, S->n);
	uint32_t qh = 0, qt = 0;
	q[qt++] = c;
	seen[c] = 1;
	while (qh < qt) {
		uint32_t v = q[qh++];
		if (v == t)
			return 1;
		struct sfn *F = &S->f[v];
		for (uint32_t i = 0; i < F->nev; i++) {
			uint32_t w = F->ev[i].callee;
			if (F->ev[i].kind != EV_CALL || w == UINT32_MAX || seen[w] || F->ev[i].spawn ||
			    !is_async(S->f[w].fn))
				continue;
			seen[w] = 1;
			q[qt++] = w;
		}
	}
	return 0;
}

static void contexts(struct sctx *S)
{
	uint32_t *q = arena_alloc(&S->a, (S->n + 1) * sizeof *q);
	uint8_t *seen = arena_alloc(&S->a, S->n + 1);
	for (uint32_t i = 0; i < S->n; i++) {
		struct sfn *F = &S->f[i];
		if (!F->reached || !F->nv)
			continue;
		if (popcount64(F->ctx) > 1) {
			char a[96], b[96];
			uint64_t lo = F->ctx & -F->ctx;
			error_at(F->fn->nsp, "'%s' declares the growing array '%s' and runs both in %s and "
				 "in %s: arrays of two contexts never share a stack (docs/concept.md)",
				 fname(F), F->v[0].decl->name, ctx_name(S, lo, a, sizeof a),
				 ctx_name(S, F->ctx & ~lo, b, sizeof b));
			S->errors++;
			continue;
		}
		if (!F->held)
			continue;
		uint32_t k = 0;
		while (!(F->held >> k & 1))
			k++;
		const char *hv = F->v[k].decl->name;
		if (popcount64(F->roots) > 1) {
			error_at(F->v[k].decl->sp, "'%s' is held across an await in '%s', which more than "
				 "one task runs; their arrays would share one stack (docs/concept.md"
				 ")", hv, fname(F));
			S->errors++;
			continue;
		}
		for (uint32_t r = 0; r < S->n; r++) {
			struct sfn *R = &S->f[r];
			struct node *pa = R->is_root && (F->roots & R->roots & ~(R->roots - 1))
				? attr(R->fn, ATTR_POOL) : NULL;
			int64_t n = pa && pa->n ? cint(pa->list[0]) : 1;
			if (pa && n != 1 && reaches(S, r, i, q, seen)) {
				error_at(F->v[k].decl->sp, "'%s' is held across an await in '%s', and task "
					 "'%s' runs several instances (#[pool]); their arrays would share "
					 "one stack (docs/concept.md)", hv, fname(F), fname(R));
				S->errors++;
				break;
			}
		}
		/* two arms of one select that both run it */
		for (uint32_t g = 0; g < S->n; g++) {
			struct sfn *G = &S->f[g];
			if (!G->reached)
				continue;
			for (uint32_t s = 1; s <= G->nselect; s++) {
				uint32_t hits = 0;
				span at = {0, 0, 0};
				for (uint32_t e = 0; e < G->nev; e++) {
					struct ev *ev = &G->ev[e];
					if (ev->kind == EV_CALL && ev->select == s && ev->callee != UINT32_MAX &&
					    reaches(S, ev->callee, i, q, seen)) {
						hits++;
						at = ev->sp;
					}
				}
				if (hits > 1) {
					error_at(at, "two arms of this select run '%s', which holds '%s' "
						 "across an await; their arrays would share one stack "
						 "(docs/concept.md)", fname(F), hv);
					S->errors++;
				}
			}
		}
	}
	/* edges: values of different contexts; a held value and every other
	 * function's */
	for (uint32_t v = 0; v < S->ng; v++)
		for (uint32_t w = v + 1; w < S->ng; w++) {
			struct sfn *A = &S->f[S->gfn[v]], *B = &S->f[S->gfn[w]];
			int held = (A != B) && ((A->held >> S->gloc[v] & 1) || (B->held >> S->gloc[w] & 1));
			if (S->ctx[v] != S->ctx[w] || held) {
				vs_put(&S->adj[v], w);
				vs_put(&S->adj[w], v);
			}
		}
}

/* Greedy, in declaration order; a bounded array does not join an
 * unbounded one's stack, nor the other way round, so that the bounded
 * stay proven (§3.6). */
static void colour(struct sctx *S)
{
	int warned = 0;
	uint8_t kind[DS_MAX_STACKS] = {0};   /* 0 unused, 1 bounded, 2 unbounded */
	for (uint32_t v = 0; v < S->ng; v++)
		S->colour[v] = -1;
	for (uint32_t v = 0; v < S->ng; v++) {
		if (find(S, v) != v)
			continue;
		uint64_t used = 0;
		uint8_t mine = 1;
		for (uint32_t m = 0; m < S->ng; m++) {
			if (find(S, m) != v)
				continue;
			if (S->bytes[m] == DS_INF)
				mine = 2;
			for (uint32_t w = 0; w < S->ng; w++)
				if (vs_get(&S->adj[m], w) && S->colour[find(S, w)] >= 0)
					used |= UINT64_C(1) << S->colour[find(S, w)];
		}
		for (int c = 0; c < DS_MAX_STACKS; c++)
			if (kind[c] && kind[c] != mine)
				used |= UINT64_C(1) << c;
		int c = 0;
		while (c < DS_MAX_STACKS && (used >> c & 1))
			c++;
		if (c == DS_MAX_STACKS) {
			if (!warned)
				error_at(vspan(S, v), "the program needs more than DS_MAX_STACKS (%d) data "
					 "stacks for '%s' and the arrays live and growing beside it",
					 DS_MAX_STACKS, vname(S, v));
			warned = 1;
			S->errors++;
			c = 0;
		}
		S->colour[v] = c;
		kind[c] = mine;
	}
	for (uint32_t v = 0; v < S->ng; v++)
		S->colour[v] = S->colour[find(S, v)];
}

/* ---- 6. bounds -------------------------------------------------------------- */

/* Bytes of a string or byte-string literal (escapes are one byte). */
static uint32_t lit_len(struct node *x)
{
	const struct source_file *f = diag_file(x->sp.file);
	uint32_t n = 0;
	if (!f || x->sp.end < x->sp.start + 2)
		return 0;
	uint32_t i = x->sp.start, e = x->sp.end - 1;
	while (i < e && f->text[i] != '"')
		i++;
	for (i++; i < e; i++, n++)
		if (f->text[i] == '\\') {
			i++;
			if (i < e && f->text[i] == 'x')
				i += 2;
		}
	return n;
}

static void vec_add(uint32_t *a, const uint32_t *b, uint32_t n, uint32_t times)
{
	for (uint32_t i = 0; i < n; i++)
		if (b[i])
			a[i] = sat_add(a[i], sat_mul(b[i], times));
}

static void vec_max(uint32_t *a, const uint32_t *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		if (b[i] > a[i])
			a[i] = b[i];
}

static void sym_add(struct sfn *F, uint32_t *acc, struct sym s, uint32_t n)
{
	for (uint32_t k = 0; k < F->nv; k++)
		if (s.vals >> k & 1)
			acc[k] = sat_add(acc[k], n);
	for (uint32_t b = 0; b <= DS_RET; b++)
		if (s.params >> b & 1)
			acc[F->nv + b] = sat_add(acc[F->nv + b], n);
}

static void cw(struct sctx *S, struct sfn *F, struct node *x, uint32_t *acc, int depth);

/* What pushing arg onto an array of type t adds to its count: one
 * element; for a sequential array the bytes of the variant pushed, the
 * largest when arg does not write one out (docs/enums.md §7). */
static uint32_t push_units(struct type *t, struct node *arg)
{
	if (!is_seq(t))
		return 1;
	int k = written_variant(arg, t->a);
	if (k >= 0)
		return type_variant_size(t->a, (uint32_t)k);
	return type_layout(t->a) == 0 ? t->a->size : DS_INF;
}

/* The elements an extend appends: the length of a fixed array it is given
 * (by reference, `&buf`), else not known. */
static uint32_t extend_units(struct node *arg)
{
	struct type *t = strip(arg ? arg->ty : NULL);
	if (t && t->kind == TY_REF)
		t = strip(t->a);
	return t && t->kind == TY_ARRAY && t->sub == ARR_FIXED ? t->len : DS_INF;
}

static uint32_t *vec_new(struct sctx *S, struct sfn *F)
{
	uint32_t n = F->nv + DS_RET + 1;
	uint32_t *v = arena_alloc(&S->a, n * sizeof *v);
	return v;
}

static void cw_children(struct sctx *S, struct sfn *F, struct node *x, uint32_t *acc, int depth)
{
	cw(S, F, x->a, acc, depth + 1);
	cw(S, F, x->b, acc, depth + 1);
	cw(S, F, x->c, acc, depth + 1);
	cw(S, F, x->d, acc, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		cw(S, F, x->list[i], acc, depth + 1);
}

static void cw_call(struct sctx *S, struct sfn *F, struct node *x, uint32_t *acc, int depth,
		    int init)
{
	uint32_t n = F->nv + DS_RET + 1;
	struct node *callee = unparen(x->a), *base = callee;
	if (base && base->kind == N_INST)
		base = unparen(base->a);
	struct decl *d = base && (base->kind == N_IDENT || base->kind == N_MEMBER)
		? real(base->decl) : NULL;
	struct decl *fd = d && d->kind == DK_FN && d->node ? d : NULL;
	if (d && d->kind == DK_LOCAL && d->lambda) {   /* a local fn: its body, here */
		for (uint32_t i = 0; i < x->n; i++)
			cw(S, F, x->list[i], acc, depth + 1);
		cw(S, F, d->lambda->a, acc, depth + 1);
		return;
	}
	if (!d && base && base->kind == N_MEMBER) {
		struct type *t = strip(base->a ? base->a->ty : NULL);
		cw(S, F, base->a, acc, depth + 1);
		if (growing(t) && !strcmp(base->name, "extend")) {
			sym_add(F, acc, res(S, F, base->a, 0), extend_units(x->n ? x->list[0] : NULL));
			for (uint32_t i = 0; i < x->n; i++)
				cw(S, F, x->list[i], acc, depth + 1);
			return;
		}
		if (growing(t) && !strcmp(base->name, "push")) {
			sym_add(F, acc, res(S, F, base->a, 0), push_units(t, x->n ? x->list[0] : NULL));
			for (uint32_t i = 0; i < x->n; i++)
				cw(S, F, x->list[i], acc, depth + 1);
			return;
		}
		fd = t ? method_decl(F, t, base->name) : NULL;
	}
	for (uint32_t i = 0; i < x->n; i++)
		cw(S, F, x->list[i], acc, depth + 1);
	uint32_t c = fd ? index_of(S, fd->node) : UINT32_MAX;
	if (x->b) {  /* the callee runs it as often as it likes */
		uint32_t *t = vec_new(S, F);
		cw(S, F, x->b, t, depth + 1);
		vec_add(acc, t, n, DS_INF);
	}
	for (uint32_t i = 0; i < x->n; i++) {   /* so does it a local fn */
		struct node *lam = lambda_of(x->list[i]);
		if (!lam)
			continue;
		uint32_t *t = vec_new(S, F);
		cw(S, F, lam->a, t, depth + 1);
		vec_add(acc, t, n, DS_INF);
	}
	if (c == UINT32_MAX || !S->f[c].reached)
		return;
	struct sfn *C = &S->f[c];
	uint32_t pbase = 0;
	for (uint32_t i = 0; i < C->fn->n; i++) {
		struct decl *pd = C->fn->list[i]->decl;
		uint32_t cnt = pd ? ds_gref_count(pd->ty) : 0;
		if (!cnt)
			continue;
		struct node *a = arg_for(x, C->fn, i);
		for (uint32_t ps = 0; ps < cnt && pbase + ps < DS_RET; ps++) {
			uint32_t b = pbase + ps;
			if (!(C->pushed >> b & 1))
				continue;
			struct sym s = a ? res_slot(S, F, a, ps, 0) : (struct sym){0, 0, 0, {0, 0, 0}};
			sym_add(F, acc, s, C->cnt[b]);
		}
		pbase += cnt;
	}
	if (C->pushed >> DS_RET & 1) {
		struct sym s = {0, 0, 0, {0, 0, 0}};
		if (init >= 0)
			s.vals = 1ull << init;
		sym_add(F, acc, s, C->cnt[DS_RET]);
	}
}

/* The trips of a for loop: a range of constants, a fixed array, a growing
 * array of the function (its count from the round before); else DS_INF. */
static uint32_t trips(struct sctx *S, struct sfn *F, struct node *it)
{
	it = unparen(it);
	struct node *v = it && it->kind == N_UNARY && it->op == TOK_AMP ? unparen(it->a) : it;
	struct decl *d = v && v->kind == N_IDENT ? real(v->decl) : NULL;
	int k = d ? local_of(F, d) : -1;
	if (k >= 0 && F->v[k].g != UINT32_MAX)
		return S->cprev[F->v[k].g];
	int down, ahi, ns;
	struct node *step, *rg = it ? for_range(it, &down, &ahi, &step, &ns) : NULL;
	if (rg) {   /* (a..b).rev() and .step_by(s) too: ceil((hi - lo) / s) */
		int64_t lo = cint(rg->a), hi = rg->b ? cint(rg->b) : -1, s = step ? cint(step) : 1;
		if (lo < 0 || hi < 0 || s <= 0)
			return DS_INF;
		return hi > lo ? (uint32_t)((hi - lo + s - 1) / s) : 0;
	}
	struct type *t = it ? strip(it->ty) : NULL;
	if (t && t->kind == TY_ARRAY && !t->decl && (t->sub == ARR_FIXED || t->sub == ARR_CAP))
		return t->len;
	return DS_INF;
}

/* Adds to acc the pushes running x once makes (§4): a sequence adds, a
 * branch takes the larger, a loop multiplies by its trips. */
static void cw(struct sctx *S, struct sfn *F, struct node *x, uint32_t *acc, int depth)
{
	if (is_fn_lit(x))   /* walked where it runs (lambda_of) */
		return;
	if (!x || depth > 1000)
		return;
	uint32_t n = F->nv + DS_RET + 1;
	switch (x->kind) {
	case N_UNARY:
		if (x->op == TOK_KW_COMPTIME)
			return;
		break;
	case N_BINDING: {
		if (x->op == TOK_KW_CONST || x->op == TOK_KW_STATIC)
			return;
		struct decl *d = x->a && x->a->kind == N_IDENT ? real(x->a->decl) : NULL;
		int k = d ? local_of(F, d) : -1;
		int target = k >= 0 ? k : d && d == F->ret ? (int)(F->nv + DS_RET) : -1;
		struct node *c = unparen(x->c);
		if (target >= 0 && c) {
			uint32_t lit = c->kind == N_ARRAY ? c->n : c->kind == N_ARRAY_REPEAT
				? (cint(c->b) >= 0 ? (uint32_t)cint(c->b) : DS_INF)
				: c->kind == N_STRING || c->kind == N_BYTES ? lit_len(c) : 0;
			if (c->kind == N_ARRAY && is_seq(d->ty)) {  /* the bytes of its variants */
				lit = 0;
				for (uint32_t i = 0; i < c->n; i++)
					lit = sat_add(lit, push_units(d->ty, c->list[i]));
			}
			acc[target] = sat_add(acc[target], lit);
			if (c->kind == N_CALL) {
				cw_call(S, F, c, acc, depth + 1, k);
				return;
			}
		}
		cw(S, F, x->c, acc, depth + 1);
		return;
	}
	case N_BLOCK: case N_TRAILING: {
		cw_children(S, F, x, acc, depth);
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *s = x->list[i];
			struct decl *d = s->kind == N_BINDING && s->a && s->a->kind == N_IDENT
				? real(s->a->decl) : NULL;
			int k = d ? local_of(F, d) : -1;
			if (k < 0)
				continue;
			if (F->v[k].g != UINT32_MAX && acc[k] > S->count[F->v[k].g])
				S->count[F->v[k].g] = acc[k];
			acc[k] = 0;  /* freed at the end of its block: not multiplied */
		}
		return;
	}
	case N_CALL:
		cw_call(S, F, x, acc, depth, -1);
		return;
	case N_SPAWN:
		if (x->a && x->a->kind == N_CALL) {
			for (uint32_t i = 0; i < x->a->n; i++)
				cw(S, F, x->a->list[i], acc, depth + 1);
			return;
		}
		break;
	case N_IF: {
		cw(S, F, x->a, acc, depth + 1);
		uint32_t *t = vec_new(S, F), *e = vec_new(S, F);
		cw(S, F, x->b, t, depth + 1);
		cw(S, F, x->c, e, depth + 1);
		vec_max(t, e, n);
		vec_add(acc, t, n, 1);
		return;
	}
	case N_MATCH: case N_SELECT: {
		cw(S, F, x->a, acc, depth + 1);
		uint32_t *m = vec_new(S, F);
		for (uint32_t i = 0; i < x->n; i++) {
			uint32_t *t = vec_new(S, F);
			cw(S, F, x->list[i], t, depth + 1);
			vec_max(m, t, n);
		}
		vec_add(acc, m, n, 1);
		return;
	}
	case N_WHILE: case N_LOOP: case N_FOR: {
		struct node *body = x->kind == N_WHILE ? x->b : x->kind == N_LOOP ? x->a : x->c;
		uint32_t k = x->kind == N_FOR ? trips(S, F, x->b) : DS_INF;
		if (x->kind == N_WHILE)
			cw(S, F, x->a, acc, depth + 1);
		if (x->kind == N_FOR)
			cw(S, F, x->b, acc, depth + 1);
		uint32_t *t = vec_new(S, F);
		if (x->kind == N_WHILE)
			cw(S, F, x->a, t, depth + 1);
		cw(S, F, body, t, depth + 1);
		vec_add(acc, t, n, k);
		return;
	}
	case N_IDENT: case N_MEMBER:
		if (x->decl)
			return;
		break;
	case N_TY_ARRAY: case N_TY_REF: case N_TY_OPT: case N_TY_TUPLE: case N_TY_FN:
	case N_TY_BITS: case N_TY_SHARED: case N_TY_VARMODE:
		return;
	default:
		break;
	}
	cw_children(S, F, x, acc, depth);
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

/* A value's part of its stack: padding, the length and its elements. */
static uint32_t value_bytes(struct sctx *S, uint32_t g, uint32_t bound)
{
	struct decl *d = S->f[S->gfn[g]].v[S->gloc[g]].decl;
	struct type *e = d->ty->a;
	/* A finite push count does not prove a byte bound when the stride
	 * depends on the instance. Generic placeholders have size zero. */
	if (bound == DS_INF || !e || type_has_generic(e) || type_layout(e) != 0)
		return DS_INF;
	if (is_varenum(e))  /* a sequential array: a byte array (docs/enums.md §7) */
		e = t_u8;
	if (e->varsize)
		return DS_INF;
	uint32_t stride = align_up(e->size, e->align);
	uint32_t hdr = align_up(target_is_host ? 4 : 2, e->align);   /* the length (§4.3) */
	uint64_t b = (uint64_t)(S->ds->align - 1) + hdr + (uint64_t)bound * stride;
	return b >= DS_INF ? DS_INF : (uint32_t)b;
}

static void pw(struct sctx *S, struct sfn *F, struct node *x, uint32_t *occ, int depth);

static void pw_note(struct sfn *F, const uint32_t *occ)
{
	for (uint32_t k = 0; k < DS_MAX_STACKS; k++)
		if (occ[k] > F->peak[k])
			F->peak[k] = occ[k];
}

static void pw_call(struct sctx *S, struct sfn *F, struct node *x, uint32_t *occ, int depth,
		    int spawn)
{
	struct node *callee = unparen(x->a), *base = callee;
	if (base && base->kind == N_INST)
		base = unparen(base->a);
	struct decl *d = base && (base->kind == N_IDENT || base->kind == N_MEMBER)
		? real(base->decl) : NULL;
	struct decl *fd = named_fn(F, base);
	if (d && d->kind == DK_LOCAL && d->lambda) {   /* a local fn: its body, here */
		for (uint32_t i = 0; i < x->n; i++)
			pw(S, F, x->list[i], occ, depth + 1);
		pw(S, F, d->lambda->a, occ, depth + 1);
		return;
	}
	if (!d && base && base->kind == N_MEMBER) {
		struct type *t = strip(base->a ? base->a->ty : NULL);
		pw(S, F, base->a, occ, depth + 1);
		fd = t ? method_decl(F, t, base->name) : NULL;
	}
	for (uint32_t i = 0; i < x->n; i++)
		pw(S, F, x->list[i], occ, depth + 1);
	uint32_t c = fd ? index_of(S, fd->node) : UINT32_MAX;
	struct sfn *C = c != UINT32_MAX && S->f[c].reached ? &S->f[c] : NULL;
	/* Named callbacks have their own frames. They run above the helper's
	 * arrays, even when it forwards them to another helper. Reserve all
	 * callbacks passed together, since the helper can nest their calls. */
	uint32_t o[DS_MAX_STACKS];
	for (uint32_t k = 0; k < DS_MAX_STACKS; k++)
		o[k] = sat_add(occ[k], C && !spawn ? C->peak[k] : 0);
	for (uint32_t i = 0; i < x->n; i++) {
		struct decl *cb = named_fn(F, x->list[i]);
		if (!cb || threads_index(S->p, cb->node))
			continue;  /* a thread has its own stacks */
		uint32_t j = index_of(S, cb->node);
		if (j != UINT32_MAX && S->f[j].reached)
			for (uint32_t k = 0; k < DS_MAX_STACKS; k++)
				o[k] = sat_add(o[k], S->f[j].peak[k]);
	}
	pw_note(F, o);
	if (x->b)
		pw(S, F, x->b, o, depth + 1);
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *lam = lambda_of(x->list[i]);
		if (lam)
			pw(S, F, lam->a, o, depth + 1);
	}
}

/* The high-water mark of each stack while x runs, on top of occ (§4). */
static void pw(struct sctx *S, struct sfn *F, struct node *x, uint32_t *occ, int depth)
{
	if (is_fn_lit(x))   /* walked where it runs (lambda_of) */
		return;
	if (!x || depth > 1000)
		return;
	switch (x->kind) {
	case N_UNARY:
		if (x->op == TOK_KW_COMPTIME)
			return;
		break;
	case N_BINDING: {
		if (x->op == TOK_KW_CONST || x->op == TOK_KW_STATIC)
			return;
		struct decl *d = x->a && x->a->kind == N_IDENT ? real(x->a->decl) : NULL;
		int k = d ? local_of(F, d) : -1;
		struct node *c = unparen(x->c);
		if (k >= 0 && F->v[k].g != UINT32_MAX) {
			uint32_t g = F->v[k].g;
			/* the array is in place before its initialiser runs */
			occ[S->colour[g]] = sat_add(occ[S->colour[g]], S->bytes[g]);
			pw_note(F, occ);
		}
		if (c && c->kind == N_CALL)
			pw_call(S, F, c, occ, depth + 1, 0);
		else
			pw(S, F, x->c, occ, depth + 1);
		return;
	}
	case N_BLOCK: case N_TRAILING: {
		uint32_t save[DS_MAX_STACKS];
		memcpy(save, occ, sizeof save);
		for (uint32_t i = 0; i < x->n; i++)
			pw(S, F, x->list[i], occ, depth + 1);
		memcpy(occ, save, sizeof save);
		return;
	}
	case N_CALL:
		pw_call(S, F, x, occ, depth, 0);
		return;
	case N_SPAWN:
		if (x->a && x->a->kind == N_CALL) {
			pw_call(S, F, x->a, occ, depth + 1, 1);
			return;
		}
		break;
	case N_IDENT: case N_MEMBER:
		if (x->decl)
			return;
		break;
	case N_TY_ARRAY: case N_TY_REF: case N_TY_OPT: case N_TY_TUPLE: case N_TY_FN:
	case N_TY_BITS: case N_TY_SHARED: case N_TY_VARMODE:
		return;
	default:
		break;
	}
	pw(S, F, x->a, occ, depth + 1);
	pw(S, F, x->b, occ, depth + 1);
	pw(S, F, x->c, occ, depth + 1);
	pw(S, F, x->d, occ, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		pw(S, F, x->list[i], occ, depth + 1);
}

/* ---- 7. the region, the split, the result ------------------------------------ */

static void check_statics(struct sctx *S)
{
	for (uint32_t i = 0; i < S->p->nmods; i++) {
		struct module *m = S->p->mods[i];
		for (uint32_t j = 0; j < m->nfiles; j++) {
			struct node *root = m->files[j].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind != N_BINDING || x->op != TOK_KW_STATIC || !x->a ||
				    x->a->kind != N_IDENT || !x->a->decl || !growing(x->a->decl->ty))
					continue;
				error_at(x->a->sp, "a static cannot be a growing array: '%s' would hold its "
					 "data stack for the whole program; declare it in main, or use "
					 "[T; ..N] (docs/concept.md)", x->a->name);
				S->errors++;
			}
		}
	}
}

/* The stacks' high-water marks from the entry points (§4): main's, one
 * task's poll above it, and each other context's. */
static void needs(struct sctx *S, uint32_t *need)
{
	/* one task's poll per executor: they nest (docs/exec.md §15) */
	uint32_t taskmax[3][DS_MAX_STACKS] = {{0}};
	memset(need, 0, DS_MAX_STACKS * sizeof *need);
	/* Context 0 holds main, each thread program (which maps its own data
	 * stacks), and each C export of a library: they do not preempt one
	 * another, so context 0 needs the maximum peak across all of them. */
	for (uint32_t i = 0; i < S->n; i++) {
		if (!S->f[i].is_main_ctx)
			continue;
		for (uint32_t k = 0; k < DS_MAX_STACKS; k++)
			if (S->f[i].peak[k] > need[k])
				need[k] = S->f[i].peak[k];
	}
	for (uint32_t c = 1; c < S->ncontexts; c++) {
		uint32_t f = index_of(S, S->ctxfn[c]);
		if (f == UINT32_MAX)
			continue;
		for (uint32_t k = 0; k < DS_MAX_STACKS; k++)
			need[k] = sat_add(need[k], S->f[f].peak[k]);
	}
	for (uint32_t i = 0; i < S->n; i++) {
		if (!S->f[i].is_root || S->f[i].is_main_ctx)
			continue;
		int lvl = level_of(S->f[i].fn);
		for (uint32_t k = 0; k < DS_MAX_STACKS; k++)
			if (S->f[i].peak[k] > taskmax[lvl][k])
				taskmax[lvl][k] = S->f[i].peak[k];
	}
	for (int lvl = 0; lvl < 3; lvl++)
		for (uint32_t k = 0; k < DS_MAX_STACKS; k++)
			need[k] = sat_add(need[k], taskmax[lvl][k]);
}

/* An AArch64 host (docs/host.md §13.1): no split. Each checked stack
 * reserves ds->declared, a proven stack its need, a pinned stack its size;
 * a guard of G above each (the page, or the largest element or header of
 * the program's arrays rounded up to the page), the stack's end against
 * it; all of it one mapping, which must fit in half the host's address
 * space. */
static void reserve(struct sctx *S, uint32_t ns, span at)
{
	struct ds_info *ds = S->ds;
	const struct host_manifest *hm = S->p->host_mf;
	uint64_t page = hm->page_size ? hm->page_size : 4096u, g = page, base = 0;
	for (uint32_t v = 0; v < S->ng; v++) {
		uint32_t one = value_bytes(S, v, 1);
		if (one != DS_INF && one > g)
			g = one;
	}
	g = (g + page - 1) / page * page;
	ds->guard = (uint32_t)g;
	for (uint32_t k = 0; k < ns; k++) {
		struct ds_stack *s = &ds->s[k];
		s->share = s->checked ? ds->declared : s->need;
		for (uint32_t v = 0; s->checked && v < S->ng; v++) {
			uint32_t one = (uint32_t)S->colour[v] == k ? value_bytes(S, v, 1) : 0;
			if (one != DS_INF && one > s->share) {
				error_at(at, "data stack %u reserves %" PRIu64 " bytes, and one element of "
					 "'%s' takes %u: raise [memory] data", k, s->share,
					 S->f[S->gfn[v]].v[S->gloc[v]].decl->name, one);
				S->errors++;
				return;
			}
		}
		s->guard_at = (base + s->share + g - 1) / g * g;
		s->base = s->guard_at - s->share;
		base = s->guard_at + g;
	}
	ds->region = base;
	uint64_t half = 1ull << (hm->va_bits > 1 ? hm->va_bits - 1 : 0);
	if (base > half) {
		error_at(at, "the data stacks reserve %" PRIu64 " bytes of address space with their "
			 "guards, more than half of %s's (2^%u bytes, HOST.va_bits %u): lower [memory] "
			 "data", base, hm->name, hm->va_bits, hm->va_bits);
		S->errors++;
	}
}

static void split(struct sctx *S, uint32_t ns, const uint32_t *need, span at)
{
	struct ds_info *ds = S->ds;
	uint32_t a = ds->align, proven = 0, nchecked = 0;
	for (uint32_t k = 0; k < ns; k++) {
		struct ds_stack *s = &ds->s[k];
		int finite = need[k] != DS_INF;
		for (uint32_t v = 0; v < S->ng; v++)
			if ((uint32_t)S->colour[v] == k) {
				s->nvalues++;
				if (S->bytes[v] == DS_INF)
					finite = 0;
			}
		s->checked = (uint8_t)!finite;
		s->need = finite ? align_up(need[k], a) : DS_INF;
		if (finite)
			proven = sat_add(proven, s->need);
		else
			nchecked++;
	}
	if (!ds->has_region)
		return;
	if (ds->reserved) {
		reserve(S, ns, at);
		return;
	}
	if (proven > ds->declared) {
		char buf[256];
		size_t o = 0;
		for (uint32_t k = 0; k < ns && o < sizeof buf; k++)
			if (!ds->s[k].checked)
				o += (size_t)snprintf(buf + o, sizeof buf - o, "%sstack %u %u", o ? ", " : "",
						      k, ds->s[k].need);
		error_at(at, "the proven data stacks need %u bytes and the region has %" PRIu64 " (%s)",
			 proven, ds->declared, buf);
		S->errors++;
		return;
	}
	uint32_t rest = (uint32_t)ds->declared - proven, each = nchecked ? rest / nchecked / a * a : 0;
	uint32_t extra = nchecked ? rest - each * nchecked : 0;
	uint64_t base = 0;
	/* [security] mpu = "guard" (docs/security.md §3): a guard of the unit's
	 * granule above each stack, the stack's end on the granule, so that the
	 * first byte past it is the guard's */
	ds->guard = guard_granule(S->p);
	if (!S->p->manifest && S->p->host_mf && S->p->host_mf->caps.mmu)   /* a host's pages (docs/host.md §13.1) */
		ds->guard = (uint32_t)S->p->host_mf->page_size;
	for (uint32_t k = 0; k < ns; k++) {
		struct ds_stack *s = &ds->s[k];
		s->base = base;
		if (!s->checked) {
			s->share = s->need;
		} else {
			s->share = each;
			if (extra >= a) {
				s->share += a;
				extra -= a;
			}
			uint32_t least = 0;
			for (uint32_t v = 0; v < S->ng; v++)
				if ((uint32_t)S->colour[v] == k) {
					uint32_t one = value_bytes(S, v, 1);
					if (one != DS_INF && one > least)
						least = one;
				}
			if (s->share < least || !s->share) {
				error_at(at, "no room for data stack %u: the proven stacks take %u of the "
					 "region's %" PRIu64 " bytes and %u checked stack%s share the rest", k,
					 proven, ds->declared, nchecked, nchecked == 1 ? "" : "s");
				S->errors++;
				return;
			}
		}
		base += s->share;
		if (ds->guard) {
			s->guard_at = (base + ds->guard - 1) / ds->guard * ds->guard;
			s->base = s->guard_at - s->share;
			base = s->guard_at + ds->guard;
		}
	}
	ds->region = base;
}

static void add_entry(struct sctx *S, struct ds_value e)
{
	struct ds_info *ds = S->ds;
	static const uint32_t step = 16;
	if (ds->nv % step == 0) {
		struct ds_value *v = arena_alloc(&S->p->a, (ds->nv + step) * sizeof *v);
		if (ds->nv)
			memcpy(v, ds->v, ds->nv * sizeof *v);
		ds->v = v;
	}
	ds->v[ds->nv++] = e;
}

/* Keep the proof for lowering. Re-walking a constructor there used to
 * guess the first branch and lose aliases, explicit returns and bounds. */
static void record_use(struct sctx *S, struct sfn *F, struct node *x, uint32_t slot, struct sym s)
{
	struct decl *root = NULL;
	uint32_t off = 0;
	if (s.params >> DS_RET)
		root = F->ret;
	else if (s.params) {
		uint32_t bit = 0;
		while (!(s.params >> bit & 1))
			bit++;
		for (uint32_t i = 0; i < F->fn->n; i++) {
			struct decl *d = F->fn->list[i]->decl;
			uint32_t n = d ? ds_gref_count(d->ty) : 0;
			if (bit < n) {
				root = d;
				off = bit;
				break;
			}
			bit -= n;
		}
	} else {
		uint32_t first = UINT32_MAX;
		for (uint32_t i = 0; i < F->nv; i++) {
			if (!(s.vals >> i & 1))
				continue;
			uint32_t g = F->v[i].g;
			if (!root) {
				first = g;
				root = F->v[i].decl;
			} else if (S->colour[first] != S->colour[g] || S->max[first] != S->max[g] ||
				   S->mcheck[first] != S->mcheck[g]) {
				error_at(x->sp, "'%s' and '%s' need different data stacks or bounds; "
					 "pass one destination directly", root->name, vname(S, g));
				S->errors++;
				return;
			}
		}
	}
	if (!root || !x)
		return;
	uint32_t h = hash_ptr(x) & S->ds->use_mask;
	struct ds_use *u = arena_alloc(&S->p->a, sizeof *u);
	*u = (struct ds_use){x, slot, root, off, S->ds->uses[h]};
	S->ds->uses[h] = u;
}

const struct ds_use *ds_use_of(const struct program *p, const struct node *x, uint32_t slot)
{
	const struct ds_info *ds = p->stacks;
	if (ds && ds->uses)
		for (const struct ds_use *u = ds->uses[hash_ptr(x) & ds->use_mask]; u; u = u->next)
			if (u->expr == x && u->slot == slot)
				return u;
	return NULL;
}

static void result(struct sctx *S)
{
	struct ds_info *ds = S->ds;
	ds->use_mask = S->mask;
	ds->uses = arena_alloc(&S->p->a, (ds->use_mask + 1) * sizeof *ds->uses);
	for (uint32_t i = 0; i < S->n; i++) {
		struct sfn *F = &S->f[i];
		if (!F->reached)
			continue;
		for (uint32_t k = 0; k < F->nv; k++) {
			uint32_t g = F->v[k].g;
			struct ds_value e = {F->v[k].decl, F->fn, DSV_VALUE, (uint8_t)S->colour[g],
					     S->mcheck[g], (uint8_t)(F->held >> k & 1), F->v[k].decl->ty->a,
					     S->count[g], S->max[g], S->bytes[g]};
			add_entry(S, e);
		}
		if (F->ret) {
			struct ds_value e = {F->ret, F->fn, DSV_RET, 0, 0, 0, F->ret->ty->a, 0, 0, 0};
			add_entry(S, e);
		}
		for (uint32_t k = 0; k < F->nev; k++) {
			struct ev *e = &F->ev[k];
			if (e->kind == EV_PUSH)
				record_use(S, F, e->x, 0, e->s);
			if (e->kind != EV_CALL || e->callee == UINT32_MAX)
				continue;
			struct sfn *C = &S->f[e->callee];
			uint32_t bit = 0;
			for (uint32_t j = 0; j < C->fn->n && bit < e->nargs; j++) {
				struct decl *d = C->fn->list[j]->decl;
				uint32_t n = d ? ds_gref_count(d->ty) : 0;
				for (uint32_t ps = 0; ps < n && bit < e->nargs; ps++, bit++)
					if (C->pushed >> bit & 1)
						record_use(S, F, arg_for(e->x, C->fn, j), ps, e->args[bit]);
			}
		}
		if (F->pushed) {
			if (ds->npfn % 16 == 0) {
				struct node **pf = arena_alloc(&S->p->a, (ds->npfn + 16) * sizeof *pf);
				uint64_t *pm = arena_alloc(&S->p->a, (ds->npfn + 16) * sizeof *pm);
				if (ds->npfn) {
					memcpy(pf, ds->pfn, ds->npfn * sizeof *pf);
					memcpy(pm, ds->pmask, ds->npfn * sizeof *pm);
				}
				ds->pfn = pf;
				ds->pmask = pm;
			}
			ds->pfn[ds->npfn] = F->fn;
			ds->pmask[ds->npfn++] = F->pushed;
		}
	}
}

/* #[pool(dynamic, stack = NAME)] (§11.1): NAME; "" for #[pool(dynamic)]
 * without a stack; NULL when fn has no dynamic pool. *at is the
 * attribute. */
static const char *dyn_stack(const struct node *fn, const struct node **at)
{
	for (uint32_t i = 0; fn->attrs && i < fn->attrs->n; i++) {
		const struct node *a = fn->attrs->list[i];
		if (a->op != ATTR_POOL + 1 || !a->n || a->list[0]->kind != N_IDENT ||
		    strcmp(a->list[0]->name, "dynamic"))
			continue;
		*at = a;
		for (uint32_t k = 1; k < a->n; k++)
			if (a->list[k]->kind == N_NAMED_ARG && !strcmp(a->list[k]->name, "stack") &&
			    a->list[k]->a && a->list[k]->a->kind == N_IDENT)
				return a->list[k]->a->name;
		return "";
	}
	return NULL;
}

/* The pinned stacks (§11.1): one per [memory] stacks entry, after the
 * arrays' stacks, each holding the one #[pool(dynamic, stack = NAME)]
 * that names it, its need its declared size. */
static void pinned(struct sctx *S, uint32_t *need)
{
	struct program *p = S->p;
	struct ds_info *ds = S->ds;
	const struct node *pool[CFG_MAX_PINNED] = {0};
	const struct manifest *m = p->manifest;
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k], *at = NULL;
				const char *name = x->kind == N_FN ? dyn_stack(x, &at) : NULL;
				if (!name)
					continue;
				uint32_t s = 0;
				while (s < p->cfg.npinned && strcmp(p->cfg.pinned[s].name, name))
					s++;
				if (!*name) {
					error_at(at->sp, "#[pool(dynamic)] names the stack its instances come "
						 "from: #[pool(dynamic, stack = NAME)], NAME in gyr.toml's "
						 "[memory] stacks");
				} else if (!(x->flags & NF_ASYNC)) {
					error_at(at->sp, "#[pool(dynamic, stack = %s)] is for an async fn's task "
						 "instances; fn %s is not async", name, x->name);
				} else if (m && !m->caps.datastacks) {
					error_at(at->sp, "#[pool(dynamic, stack = %s)] draws from a data stack, "
						 "and the %s has none (CAPS.datastacks is false): use #[pool(N)]",
						 name, m->name);
				} else if (s == p->cfg.npinned) {
					error_at(at->sp, "no stack '%s' in gyr.toml: name it in [memory], as in "
						 "stacks = { %s = \"1 KB\" }", name, name);
				} else if (pool[s]) {
					error_at(at->sp, "the stack '%s' holds the pool of async fn %s already; a "
						 "pinned stack holds one pool for the program's life (docs/concept.md)", name,
						  pool[s]->name);
				} else {
					pool[s] = x;
					continue;
				}
				S->errors++;
			}
		}
	for (uint32_t s = 0; s < p->cfg.npinned && !S->errors; s++) {
		if (!pool[s]) {
			error_at(p->cfg.pinned[s].sp, "the stack '%s' holds no #[pool(dynamic, stack = "
				 "%s)]: a pinned stack is a task pool's", p->cfg.pinned[s].name,
				 p->cfg.pinned[s].name);
			S->errors++;
			continue;
		}
		if (m && p->cfg.pinned[s].bytes > 65535) {
			/* the toml pass let it through, the part not named there */
			error_at(p->cfg.pinned[s].sp, "the stack '%s' is %u bytes, and a part's pinned "
				 "stack is at most 65535 (its tops are u16 offsets)",
				 p->cfg.pinned[s].name, p->cfg.pinned[s].bytes);
			S->errors++;
			continue;
		}
		if (ds->ns == DS_MAX_STACKS) {
			error_at(p->cfg.pinned[s].sp, "the program needs more than DS_MAX_STACKS (%d) data "
				 "stacks", DS_MAX_STACKS);
			S->errors++;
			return;
		}
		struct ds_stack *st = &ds->s[ds->ns];
		st->pinned = p->cfg.pinned[s].name;
		st->pool = pool[s];
		need[ds->ns++] = p->cfg.pinned[s].bytes;
	}
}

int stacks_check(struct program *p)
{
	struct sctx *S = calloc(1, sizeof *S);
	if (!S)
		return 1;
	S->p = p;
	collect(S);  /* count */
	uint32_t cap = 16;
	while (cap < 2 * S->n + 2)
		cap *= 2;
	S->f = arena_alloc(&S->a, (S->n + 1) * sizeof *S->f);
	S->keys = arena_alloc(&S->a, cap * sizeof *S->keys);
	S->vals = arena_alloc(&S->a, cap * sizeof *S->vals);
	S->mask = cap - 1;
	S->n = 0;
	collect(S);  /* fill */
	S->ds = arena_alloc(&p->a, sizeof *S->ds);
	p->stacks = S->ds;
	check_statics(S);
	for (uint32_t i = 0; i < S->n; i++)
		walk_fn(S, &S->f[i]);
	reach(S);
	for (uint32_t i = 0; i < S->n; i++) {
		struct sfn *F = &S->f[i];
		if (!F->reached)
			continue;
		for (uint32_t k = 0; k < F->nmsg; k++) {
			error_at(F->msg[k].sp, "%s", F->msg[k].text);
			S->errors++;
		}
		for (uint32_t k = 0; k < F->nv; k++) {
			if (S->ng == DS_MAX_VALUES) {
				error_at(F->v[k].decl->sp, "the program declares more than DS_MAX_VALUES "
					 "(%d) growing arrays", DS_MAX_VALUES);
				S->errors++;
				break;
			}
			uint32_t g = S->ng++;
			S->cprev[g] = DS_INF;
			F->v[k].g = g;
			S->gfn[g] = i;
			S->gloc[g] = k;
			S->uf[g] = g;
			S->ctx[g] = F->ctx;
		}
	}
	struct ds_info *ds = S->ds;
	struct manifest *m = p->manifest;
	ds->align = (uint8_t)(TARGET_PTR_SIZE >= 4 ? TARGET_PTR_SIZE : 1);
	if (S->ng && m && m->caps.present && !m->caps.datastacks) {
		error_at(vspan(S, 0), "'%s' needs a data stack, and the %s has none (CAPS.datastacks is "
			 "false): use [T; ..N]", vname(S, 0), m->name);
		S->errors++;
	}
	uint32_t *order = arena_alloc(&S->a, (S->n + 1) * sizeof *order), no = 0;
	if (!S->errors) {
		no = components(S, order);
		for (uint32_t i = 0; i < no; i++)
			resolve_events(S, &S->f[order[i]]);
		for (uint32_t i = 0; i < no; i++) {
			struct sfn *F = &S->f[order[i]];
			/* doc.pdf: a recursive function cannot hold a growable value
			 * across the recursive call (§3.5) */
			for (uint32_t k = 0; F->recursive && k < F->nev; k++) {
				struct ev *e = &F->ev[k];
				if (e->kind != EV_CALL || e->callee == UINT32_MAX || !e->scope ||
				    S->f[e->callee].comp != F->comp)
					continue;
				uint32_t j = 0;
				while (!(e->scope >> j & 1))
					j++;
				error_at(e->sp, "a recursive function cannot hold a growing array across "
					 "its recursive call: '%s' is in scope at this call of '%s'",
					 F->v[j].decl->name, fname(&S->f[e->callee]));
				S->errors++;
			}
		}
	}
	if (!S->errors) {
		/* what each function and its callees declare, then the summaries,
		 * a component at a time, callee first */
		for (uint32_t i = 0; i < no;) {
			uint32_t j = i;
			while (j < no && S->f[order[j]].comp == S->f[order[i]].comp)
				j++;
			for (int ch = 1; ch;) {
				ch = 0;
				for (uint32_t k = i; k < j; k++) {
					struct sfn *F = &S->f[order[k]];
					vset a = gscope(S, F, ~0ull);
					for (uint32_t e = 0; e < F->nev; e++)
						if (F->ev[e].callee != UINT32_MAX && F->ev[e].kind != EV_PUSH)
							vs_or(&a, &S->f[F->ev[e].callee].all);
					ch |= vs_or(&F->all, &a);
				}
			}
			for (int ch = 1; ch;) {
				ch = 0;
				for (uint32_t k = i; k < j; k++)
					ch |= summarise(S, &S->f[order[k]]);
			}
			i = j;
		}
		for (uint32_t i = 0; i < no; i++)
			check_syms(S, &S->f[order[i]]);
	}
	if (!S->errors) {
		for (uint32_t i = 0; i < no; i++)
			interference(S, &S->f[order[i]]);
		contexts(S);
	}
	if (!S->errors) {
		/* counts, a component at a time, callee first (§4) */
		for (uint32_t i = 0; i < no;) {
			uint32_t j = i;
			while (j < no && S->f[order[j]].comp == S->f[order[i]].comp)
				j++;
			for (uint32_t k = i; k < j; k++) {
				struct sfn *F = &S->f[order[k]];
				if (F->recursive)
					for (uint32_t b = 0; b <= DS_RET; b++)
						F->cnt[b] = F->pushed >> b & 1 ? DS_INF : 0;
			}
			/* rounds: a loop over an array of the function takes the
			 * array's count of the round before (DS_INF in the first) */
			for (int round = 0, ch = 1; ch && round < 4; round++) {
				ch = 0;
				for (uint32_t k = i; k < j; k++) {
					struct sfn *F = &S->f[order[k]];
					for (uint32_t v = 0; v < F->nv; v++)
						S->count[F->v[v].g] = 0;
					uint32_t *acc = vec_new(S, F);
					cw(S, F, F->fn->c, acc, 0);
					if (!F->recursive)
						for (uint32_t b = 0; b <= DS_RET; b++)
							F->cnt[b] = acc[F->nv + b];
					for (uint32_t v = 0; v < F->nv; v++) {
						uint32_t g = F->v[v].g;
						ch |= S->count[g] != S->cprev[g];
						S->cprev[g] = S->count[g];
					}
				}
			}
			i = j;
		}
		for (uint32_t g = 0; g < S->ng; g++) {
			struct lval *lv = &S->f[S->gfn[g]].v[S->gloc[g]];
			int64_t mx = lv->bind->n ? cint(lv->bind->list[0]) : 0;
			if (lv->bind->n && mx <= 0) {
				error_at(lv->bind->list[0]->sp, "max = needs a constant above 0");
				S->errors++;
				mx = 0;
			}
			int64_t lmax = target_is_host ? 0xFFFFFFFFll : 65535;   /* the length's */
			S->max[g] = mx > lmax ? (uint32_t)lmax : (uint32_t)mx;
			if (S->max[g] && (S->f[S->gfn[g]].queried_locals >> S->gloc[g] & 1))
				S->mcheck[g] = 1;
			uint32_t bound = S->count[g];
			if (S->max[g] && bound > S->max[g]) {
				bound = S->max[g];
				S->mcheck[g] = 1;
			}
			S->bytes[g] = value_bytes(S, g, bound);
		}
		colour(S);
		for (uint32_t v = 0; v < S->ng; v++)
			if ((uint32_t)S->colour[v] + 1 > ds->ns)
				ds->ns = (uint32_t)S->colour[v] + 1;
		/* high-water marks, iterated over recursive components */
		for (uint32_t i = 0; i < no;) {
			uint32_t j = i;
			while (j < no && S->f[order[j]].comp == S->f[order[i]].comp)
				j++;
			for (int round = 0, ch = 1; ch; round++) {
				ch = 0;
				for (uint32_t k = i; k < j; k++) {
					struct sfn *F = &S->f[order[k]];
					uint32_t before[DS_MAX_STACKS], occ[DS_MAX_STACKS] = {0};
					memcpy(before, F->peak, sizeof before);
					pw(S, F, F->fn->c, occ, 0);
					if (round > 32)
						for (uint32_t s = 0; s < DS_MAX_STACKS; s++)
							if (F->peak[s] != before[s])
								F->peak[s] = DS_INF;
					ch |= memcmp(before, F->peak, sizeof before) != 0;
				}
			}
			i = j;
		}
		uint32_t need[DS_MAX_STACKS];
		needs(S, need);
		pinned(S, need);
		const struct host_manifest *hm = p->host_mf;
		if (m && p->cfg.data > 65535) {
			/* a part's tops are u16 offsets (§5); a host's region may be
			 * larger (docs/host.md §13.1) */
			error_at(p->cfg.data_sp, "[memory] data is %" PRIu64 " bytes, and a part's region is "
				 "at most 65535 (its data stacks' tops are u16 offsets)", p->cfg.data);
			S->errors++;
		} else if (m && m->caps.datastacks && (S->ng || p->cfg.npinned)) {
			ds->has_region = 1;
			ds->declared = (uint32_t)p->cfg.data;
			ds->from_toml = p->cfg.data != 0;
			if (!ds->declared) {
				uint32_t q = m->sram.size / 4;
				ds->declared = q > 65535 ? 65535 : q;
			}
			ds->declared = ds->declared / ds->align * ds->align;
		} else if (!m && hm && hm->caps.datastacks && (S->ng || p->cfg.npinned)) {
			/* a host (docs/host.md §13.1): each checked stack reserves
			 * [memory] data or the manifest's data_stack, rounded up to
			 * the page, with a guard above each stack, all of it mapped
			 * at the start (both backends, AArch64 and x86-64) */
			ds->has_region = 1;
			/* Linear memory has no guard pages. Split one bounded region
			 * and use the explicit limit checks in the IR. */
			ds->reserved = hm->caps.mmu;
			ds->declared = p->cfg.data;
			ds->from_toml = p->cfg.data != 0;
			uint64_t most = ds->reserved ? DS_HOST_RESERVE_MAX : DS_HOST_REGION_MAX;
			if (ds->declared > most && !ds->reserved) {
				error_at(p->cfg.data_sp, "[memory] data exceeds DS_HOST_REGION_MAX = %u on %s",
					 DS_HOST_REGION_MAX, hm->name);
				S->errors++;
				ds->declared = most;
			}
			if (!ds->declared)
				ds->declared = hm->data_stack > most ? most : hm->data_stack;
			if (ds->reserved) {
				uint64_t page = hm->page_size ? hm->page_size : 4096u;
				ds->declared = (ds->declared + page - 1) / page * page;
			} else {
				ds->declared = ds->declared / ds->align * ds->align;
			}
		}
		span at = ds->from_toml ? p->cfg.data_sp : S->ng ? vspan(S, 0) : (span){0, 0, 0};
		split(S, ds->ns, need, at);
		result(S);
	}
	int errors = S->errors;
	arena_free(&S->a);
	free(S);
	return errors;
}

const struct ds_value *ds_value_of(const struct program *p, const struct decl *d)
{
	const struct ds_info *ds = p->stacks;
	for (uint32_t i = 0; ds && i < ds->nv; i++)
		if (ds->v[i].decl == d)
			return &ds->v[i];
	return NULL;
}

uint64_t ds_pushed(const struct program *p, const struct node *fn)
{
	const struct ds_info *ds = p->stacks;
	for (uint32_t i = 0; ds && i < ds->npfn; i++)
		if (ds->pfn[i] == fn)
			return ds->pmask[i];
	return 0;
}

/* ---- gyr size --stacks (§6) ------------------------------------------------ */

static void print_values(const struct program *p, uint32_t k, FILE *out)
{
	const struct ds_info *ds = p->stacks;
	for (uint32_t i = 0; i < ds->nv; i++) {
		const struct ds_value *v = &ds->v[i];
		if (v->kind != DSV_VALUE || v->stack != k)
			continue;
		struct type *e = v->elem;
		char esz[16] = "?";
		if (is_varenum(e) && type_layout(e) == 0) {  /* a sequential array counts bytes */
			uint32_t lo = UINT32_MAX;
			for (uint32_t j = 0; j < type_variant_count(e); j++)
				if (type_variant_size(e, j) < lo)
					lo = type_variant_size(e, j);
			snprintf(esz, sizeof esz, "%u-%u", lo, e->size);
		} else if (e && !type_has_generic(e) && type_layout(e) == 0 && !e->varsize) {
			snprintf(esz, sizeof esz, "%u", e->size);
		}
		char bound[64];
		if (v->max && v->max_check)
			snprintf(bound, sizeof bound, "max %u (checked)", v->max);
		else if (v->count == DS_INF)
			snprintf(bound, sizeof bound, "unbounded");
		else
			snprintf(bound, sizeof bound, "%u (%s)", v->count, v->max ? "max, counted"
				 : "counted");
		const struct source_file *f = diag_file(v->decl->sp.file);
		uint32_t line = 1, col = 1;
		for (uint32_t c = 0; f && c < v->decl->sp.start && c < f->len; c++) {
			if (f->text[c] == '\n') {
				line++;
				col = 1;
			} else {
				col++;
			}
		}
		const char *path = f ? f->name : "?";
		const char *base = strrchr(path, '/');
		fprintf(out, "  %-12s %-14s %-14s elem %-3s %-22s%s%s:%u:%u\n", v->decl->name,
			v->fn && v->fn->name ? v->fn->name : "?", tys(v->decl->ty), esz, bound,
			v->held ? "held  " : "", base ? base + 1 : path, line, col);
	}
}

void stacks_print(const struct program *p, FILE *out)
{
	const struct ds_info *ds = p->stacks;
	if (!ds || !ds->ns) {
		fprintf(out, "data     no growing arrays: no data stacks\n");
		return;
	}
	uint32_t np = 0, nc = 0;
	uint64_t bp = 0, bc = 0;
	for (uint32_t k = 0; k < ds->ns; k++) {
		if (ds->s[k].checked) {
			nc++;
			bc += ds->s[k].share;
		} else {
			np++;
			bp += ds->s[k].share;
		}
	}
	const char *src = ds->from_toml ? "[memory] data" : p->host_mf && !p->manifest
		? "the host's data_stack" : "a quarter of the RAM";
	if (ds->reserved)   /* docs/host.md §13.1 */
		fprintf(out, "data     %" PRIu64 " bytes reserved for each checked stack (%s), %u stack%s: "
			"%u proven (%" PRIu64 " bytes), %u checked (%" PRIu64 " bytes); %" PRIu64 " bytes of "
			"address space with the guards, at most 2^%u (half of %s's)\n", ds->declared, src,
			ds->ns, ds->ns == 1 ? "" : "s", np, bp, nc, bc, ds->region,
			p->host_mf->va_bits - 1u, p->host_mf->name);
	else if (ds->has_region)
		fprintf(out, "data     %" PRIu64 " of %" PRIu64 " bytes (%s), %u stack%s: %u proven (%" PRIu64
			" bytes), %u checked (%" PRIu64 " bytes)\n", bp + bc, ds->declared, src, ds->ns,
			ds->ns == 1 ? "" : "s", np, bp, nc, bc);
	else
		fprintf(out, "data     no part with data stacks: %u stack%s, no region\n", ds->ns,
			ds->ns == 1 ? "" : "s");
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t k = 0; k < ds->ns; k++) {
			const struct ds_stack *s = &ds->s[k];
			if (s->checked != pass)
				continue;
			if (s->pinned && !pass) {   /* §11.1 */
				fprintf(out, "pinned   stack %u  at +%-5" PRIu64 " %" PRIu64 " bytes, '%s': the task "
					"pool of async fn %s, instances drawn from it for the program's life\n", k,
					s->base, s->share, s->pinned, s->pool->name);
				continue;
			}
			if (!ds->has_region)
				fprintf(out, "%-8s stack %u\n", pass ? "checked" : "proven", k);
			else if (pass && ds->reserved)
				fprintf(out, "checked  stack %u  at +%-5" PRIu64 " %" PRIu64 " bytes reserved, its "
					"guard the bound (no compare)\n", k, s->base, s->share);
			else if (pass)
				fprintf(out, "checked  stack %u  at +%-5" PRIu64 " %" PRIu64 " bytes, each push "
					"compares with the limit\n", k, s->base, s->share);
			else
				fprintf(out, "proven   stack %u  at +%-5" PRIu64 " %" PRIu64 " bytes, the high-water "
					"mark\n", k, s->base, s->share);
			print_values(p, k, out);
		}
	if (ds->has_region && ds->guard)   /* docs/security.md §3 */
		fprintf(out, "guards   %" PRIu64 " bytes: a guard of %u bytes above each stack, the stack's "
			"end on a %u-byte boundary (%s)\n", ds->region - bp - bc, ds->guard, ds->guard,
			p->host_mf && !p->manifest ? "the host's pages, mapped PROT_NONE"
			: "[security] mpu = \"guard\"");
}
