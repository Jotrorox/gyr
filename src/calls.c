/* The front end's call graph: ISR safety and recursion; the rules are
 * docs/calls.md.
 *
 * One walk over every function body records its sites: the functions it
 * calls (or names as values), the statics an ISR may not touch, and the
 * calls the front end cannot follow (through a function value, through a
 * trait bound). Two checks then run over that graph without recursing:
 * a breadth-first walk from each ISR (§2), Tarjan's components over
 * the functions the runtime entry points reach (§3), and the chain of
 * each function some `return … from` names, a breadth-first walk back
 * through the callers (§5), all with explicit stacks in the pass's
 * arena. */

#include "calls.h"
#include "cache.h"
#include "comptime.h"
#include "cores.h"
#include "manifest.h"
#include "threads.h"
#include "types.h"

#include <stdio.h>
#include <string.h>

#define CALLS_PATH_TEXT 256   /* a path or a cycle as text; longer is cut */

enum site_kind {
	S_CALL,      /* a call of fn: to its index, or UINT32_MAX without a body */
	S_VALUE,     /* fn named as a value (fn parameter, spawn of a value, ...) */
	S_STATIC,    /* a static var, or a static Pool */
	S_INDIRECT,  /* a call through a function value */
	S_BOUND,     /* a method call through a trait bound */
	S_RFROM,     /* return e from f: d is f, call the N_RETURN */
	S_CELL,      /* a cell (Atomic, Critical), a sync primitive or a shared static:
		      * no error for an ISR; the statics rule's (§7) */
	S_PLAIN,     /* an immutable static: listed by §7's dump */
};

/* What a method call on a shared Spsc does (§7): push or try_push, pop or
 * try_pop, and whether it is the awaited form. */
enum { ROLE_PUSH = 1, ROLE_POP = 2, ROLE_WAIT = 4 };

struct site {
	uint8_t kind;
	uint32_t to;          /* S_CALL, S_VALUE: function index or UINT32_MAX */
	struct decl *d;       /* S_CALL, S_VALUE: the function; S_STATIC: the static */
	const char *name;     /* S_BOUND: the method */
	struct decl *bound;   /* S_BOUND: the generic parameter */
	/* S_CALL, S_BOUND, S_INDIRECT: the N_CALL; S_VALUE: the call it is
	 * an argument of, or NULL; S_RFROM: the N_RETURN. */
	struct node *call;
	uint8_t spawn;        /* S_CALL: the call a spawn runs */
	uint8_t role;         /* S_CELL: ROLE_* (§7) */
	uint8_t cond;         /* the `if` on a folded built-in it is under (§7), 0 if none */
	span sp;
};

struct cfn {
	struct node *fn;
	struct module *mod;
	struct site *s;
	uint32_t ns, cap;
	/* §2: the ISR whose walk reached it first, and from where. */
	uint32_t isr, prev;
	/* §3: reached from an entry point; Tarjan's numbers. */
	uint8_t reached, onstack;
	uint32_t index, low, comp;
	/* §5: the target whose chain it is on; the walk back from the
	 * returns (the walk's stamp, the member it reached this one from,
	 * and the site of that call); as a target, what its chain carries. */
	uint32_t chain, cseen, cprev;
	struct site *csite;
	struct type *payload;
	uint8_t target, wrap;
};

struct cg {
	struct program *p;
	arena a;
	struct cfn *f;
	uint32_t n;
	struct node **keys;   /* open addressing: fn node -> index */
	uint32_t *vals, mask;
	int errors;
	int selecting;          /* include compile-time dependencies for test selection */
	struct node *cur_call;  /* the walk: the call whose arguments it is in */
	int spawn;              /* the walk: the next call is a spawn's */
	uint8_t cond;           /* the walk: inside an `if` on a folded built-in (§7): its kind << 1 | the branch */
	uint32_t *rev;          /* §5: the edges into function i, from rev[i] */
	struct redge *re;
};

struct redge {
	uint32_t from;
	struct site *s;
};

/* ---- helpers -------------------------------------------------------------- */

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

static uint32_t hash_ptr(const void *p)
{
	uintptr_t v = (uintptr_t)p;
	v ^= v >> 17;
	v *= 0x9E3779B1u;
	return (uint32_t)(v ^ (v >> 15));
}

static uint32_t index_of(struct cg *g, const struct node *fn)
{
	if (!fn)
		return UINT32_MAX;
	for (uint32_t h = hash_ptr(fn) & g->mask;; h = (h + 1) & g->mask) {
		if (!g->keys[h])
			return UINT32_MAX;
		if (g->keys[h] == fn)
			return g->vals[h];
	}
}

static int is_async(const struct node *fn)
{
	return fn && (fn->flags & NF_ASYNC);
}

/* ---- §1 the graph --------------------------------------------------------- */

static void add_site(struct cg *g, struct cfn *F, struct site s)
{
	s.cond = g->cond;
	if (F->ns == F->cap) {  /* doubles in the pass's arena */
		uint32_t cap = F->cap ? F->cap * 2 : 8;
		struct site *v = arena_alloc(&g->a, cap * sizeof *v);
		if (F->ns)
			memcpy(v, F->s, F->ns * sizeof *v);
		F->s = v;
		F->cap = cap;
	}
	F->s[F->ns++] = s;
}

static void add_fn_site(struct cg *g, struct cfn *F, int kind, struct decl *d, span sp,
			struct node *call)
{
	struct site s = {.kind = (uint8_t)kind, .d = d, .sp = sp, .call = call};
	s.to = index_of(g, d->node);
	add_site(g, F, s);
}

struct decl *calls_method(struct module *from, struct type *t, const char *name)
{
	t = strip(t);
	if (!t || (t->kind != TY_STRUCT && t->kind != TY_ENUM) || !t->decl)
		return NULL;
	struct module *mods[2] = {t->decl->mod, from};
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

static int shared_static(struct decl *d)
{
	if (!d || d->kind != DK_STATIC)
		return 0;
	struct type *t = d->ty;
	const char *k = t && t->kind == TY_OPAQUE ? t->name : NULL;
	if (k && (!strcmp(k, "Atomic") || !strcmp(k, "Critical")))
		return 0;  /* what an ISR shares, `static var` or not */
	if (d->node && (d->node->flags & NF_VAR))
		return 1;
	return k && !strcmp(k, "Pool");  /* grows through push, with no lock */
}

/* A struct of the standard library declared #[sync] (with cores: #[sync(cores)],
 * one made for two cores, docs/cores.md §4). */
static int sync_struct(const struct type *t, int cores)
{
	const struct node *n = t && t->kind == TY_STRUCT && t->decl ? t->decl->node : NULL;
	for (uint32_t i = 0; n && n->attrs && i < n->attrs->n; i++) {
		const struct node *a = n->attrs->list[i];
		if (a->op == ATTR_SYNC + 1 && (!cores || (a->n == 1 && a->list[0]->name &&
							  !strcmp(a->list[0]->name, "cores"))))
			return 1;
	}
	return 0;
}

/* Whether t holds an Atomic, a Critical or a sync primitive at any depth
 * of arrays (what changes though the static is not `var`). */
static int cell_type(const struct type *t, int depth)
{
	t = strip((struct type *)t);
	if (!t || depth > 32)
		return 0;
	if (t->kind == TY_OPAQUE && t->name &&
	    (!strcmp(t->name, "Atomic") || !strcmp(t->name, "Critical")))
		return 1;
	if (t->kind == TY_ARRAY)
		return cell_type(t->a, depth + 1);
	return sync_struct(t, 0);
}

/* A static declared shared: `static S: shared T` or `static shared S: T`. */
int calls_shared_decl(const struct decl *d)
{
	const struct node *x = d && d->kind == DK_STATIC ? d->node : NULL;
	return x && x->kind == N_BINDING && ((x->flags & NF_SHARED) || (x->b && x->b->kind == N_TY_SHARED));
}

static int cell_static(struct decl *d)
{
	return d && d->kind == DK_STATIC && !shared_static(d) &&
	       (calls_shared_decl(d) || cell_type(d->ty, 0));
}

static void walk(struct cg *g, struct cfn *F, struct node *x, int depth);

/* An `if` condition the lowering folds per program (docs/exec.md §14.1,
 * docs/cores.md §5): exec.event's executor() 1, exec_full() 2, prio() 3;
 * 0 for anything else. */
static int folded_cond(struct node *c)
{
	c = unparen(c);
	if (!c || c->kind != N_CALL || c->n || !c->a)
		return 0;
	struct decl *d = real(c->a->decl);
	if (!d || d->kind != DK_FN || !d->node || d->node->c || !d->mod ||
	    strcmp(d->mod->name, "exec.event") || !attr(d->node, ATTR_INTRINSIC))
		return 0;
	return !strcmp(d->name, "executor") ? 1 : !strcmp(d->name, "exec_full") ? 2
		: !strcmp(d->name, "prio") ? 3 : 0;
}

/* Whether a site under cond is in program k's lowering. */
static int cond_holds(const struct program *p, uint8_t cond, uint32_t k)
{
	if (!cond)
		return 1;
	int full, levels, has = cores_exec(p, k, &full, &levels);
	int v = (cond >> 1) == 1 ? has : (cond >> 1) == 2 ? full != 0 : levels != 0;
	return v == (cond & 1);
}

static void walk_children(struct cg *g, struct cfn *F, struct node *x, int depth)
{
	walk(g, F, x->a, depth + 1);
	walk(g, F, x->b, depth + 1);
	walk(g, F, x->c, depth + 1);
	walk(g, F, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		walk(g, F, x->list[i], depth + 1);
}

static void walk_call(struct cg *g, struct cfn *F, struct node *x, int depth)
{
	int spawn = g->spawn;
	g->spawn = 0;
	struct node *callee = unparen(x->a), *base = callee;
	if (g->selecting && callee && callee->kind == N_INST)
		for (uint32_t i = 0; i < callee->n; i++)
			walk(g, F, callee->list[i], depth + 1);
	if (base && base->kind == N_INST)
		base = unparen(base->a);
	struct decl *d = base && (base->kind == N_IDENT || base->kind == N_MEMBER)
		? real(base->decl) : NULL;
	if (d && d->kind == DK_BUILTIN && !strcmp(d->name, "is_reachable")) {
		if (g->selecting)
			g->errors++;  /* depends on reachability in the entire image */
		return;  /* the argument is a declaration, not a function value */
	}
	if (d && d->kind == DK_FN && d->node) {
		add_fn_site(g, F, S_CALL, d, x->sp, x);
		F->s[F->ns - 1].spawn = (uint8_t)spawn;
	} else if (d && (d->kind == DK_LOCAL || d->kind == DK_PARAM || d->kind == DK_STATIC ||
			 d->kind == DK_CONST)) {
		struct type *t = strip(d->ty);
		/* a local fn's body is walked where it is written: its calls are
		 * this function's (docs/concept.md, function values) */
		if (t && t->kind == TY_FN && !(d->kind == DK_LOCAL && d->lambda))
			add_site(g, F, (struct site){.kind = S_INDIRECT, .call = x, .sp = x->sp});
		walk(g, F, callee, depth + 1);
	} else if (!d && base && base->kind == N_MEMBER) {
		/* recv.m(...): a method of the receiver's type, a method through
		 * a trait bound, or a built-in method (none of the graph's). */
		struct type *t = strip(base->a ? base->a->ty : NULL);
		struct decl *md = t ? calls_method(F->mod, t, base->name) : NULL;
		struct node *recv = unparen(base->a);
		struct decl *rd = recv && (recv->kind == N_IDENT || recv->kind == N_MEMBER)
			? real(recv->decl) : NULL;
		if (md && cell_static(rd) && sync_struct(strip(rd->ty), 1)) {
			/* frames.try_push(v): the end of a shared Spsc this
			 * function works (§7) */
			const char *m = base->name;
			/* Spsc's, Channel's and Watch's ends (docs/cores.md §4, §4a) */
			uint8_t role = !strcmp(m, "push") || !strcmp(m, "send") ? ROLE_PUSH | ROLE_WAIT
				: !strcmp(m, "try_push") || !strcmp(m, "try_send") || !strcmp(m, "set")
				? ROLE_PUSH : !strcmp(m, "pop") || !strcmp(m, "recv") ||
				!strcmp(m, "changed") || !strcmp(m, "newer") ? ROLE_POP | ROLE_WAIT : !strcmp(m, "try_pop") ||
				!strcmp(m, "try_recv") || !strcmp(m, "get") || !strcmp(m, "version")
				? ROLE_POP : 0;
			add_site(g, F, (struct site){.kind = S_CELL, .d = rd, .role = role,
						     .call = x, .sp = recv->sp});
		}
		if (md)
			add_fn_site(g, F, S_CALL, md, x->sp, x);
		else if (t && t->kind == TY_GENERIC)
			add_site(g, F, (struct site){.kind = S_BOUND, .name = base->name,
						     .bound = t->decl, .call = x, .sp = x->sp});
		walk(g, F, base->a, depth + 1);
	} else if (!d) {
		walk(g, F, callee, depth + 1);
	}
	struct node *outer = g->cur_call;
	g->cur_call = x;
	walk(g, F, x->b, depth + 1);  /* a trailing block */
	for (uint32_t i = 0; i < x->n; i++)
		walk(g, F, x->list[i], depth + 1);
	g->cur_call = outer;
}

/* Bounded by the AST, which the parser bounds (MAX_DEPTH). */
static void walk(struct cg *g, struct cfn *F, struct node *x, int depth)
{
	if (!x)
		return;
	if (depth > 1000) {
		if (g->selecting)
			g->errors++;
		return;
	}
	if (g->selecting) {
		/* Include patterns and shorthand fields as well as ordinary reads. */
		struct decl *d = real(x->decl);
		if (d && (d->kind == DK_CONST || d->kind == DK_STATIC) &&
		    index_of(g, d->node) != UINT32_MAX)
			add_fn_site(g, F, S_VALUE, d, x->sp, NULL);
		walk(g, F, x->attrs, depth + 1);
	}
	switch (x->kind) {
	case N_IF: {
		/* if event.executor() / exec_full() / prio(): the lowering keeps
		 * one branch, which differs between programs (§7) */
		int k = folded_cond(x->a);
		if (k) {
			uint8_t saved = g->cond;
			g->cond = (uint8_t)(k << 1 | 1);
			walk(g, F, x->b, depth + 1);
			g->cond = (uint8_t)(k << 1);
			walk(g, F, x->c, depth + 1);
			g->cond = saved;
			return;
		}
		break;
	}
	case N_UNARY:
		if (!g->selecting && x->op == TOK_KW_COMPTIME)
			return;  /* run by the compiler, not by the program */
		break;
	case N_BINDING:
		if (!g->selecting && (x->op == TOK_KW_CONST || x->op == TOK_KW_STATIC))
			return;  /* a constant initialiser */
		break;
	case N_CALL:
		walk_call(g, F, x, depth);
		return;
	case N_SPAWN:
		if (x->a && x->a->kind == N_CALL) {
			g->spawn = 1;
			walk_call(g, F, x->a, depth + 1);
			return;
		}
		break;
	case N_RETURN: {
		struct node *fx = unparen(x->b);
		struct decl *d = fx ? real(fx->decl) : NULL;
		if (d && d->kind == DK_FN && d->node) {  /* not a value of f */
			add_fn_site(g, F, S_RFROM, d, x->sp, x);
			walk(g, F, x->a, depth + 1);
			return;
		}
		break;
	}
	case N_IDENT: case N_MEMBER: {
		struct decl *d = real(x->decl);
		if (d && d->kind == DK_FN && d->node) {
			add_fn_site(g, F, S_VALUE, d, x->sp, g->cur_call);
			return;
		}
		if (shared_static(d)) {
			add_site(g, F, (struct site){.kind = S_STATIC, .d = d, .sp = x->sp});
			return;
		}
		if (d && d->kind == DK_STATIC) {
			add_site(g, F, (struct site){.kind = cell_static(d) ? S_CELL : S_PLAIN,
						     .d = d, .sp = x->sp});
			return;
		}
		if (d)
			return;  /* a module item: nothing below it is evaluated */
		break;
	}
	case N_TY_ARRAY: case N_TY_REF: case N_TY_OPT: case N_TY_TUPLE: case N_TY_FN:
	case N_TY_BITS: case N_TY_SHARED: case N_TY_VARMODE:
		if (!g->selecting)
			return;
		break;
	default:
		break;
	}
	walk_children(g, F, x, depth);
}

static void add_fn(struct cg *g, struct node *fn, struct module *m)
{
	if (!fn->c)
		return;  /* no body */
	if (g->f) {
		struct cfn *F = &g->f[g->n];
		F->fn = fn;
		F->mod = m;
		F->isr = F->prev = F->comp = UINT32_MAX;
		F->chain = F->cprev = UINT32_MAX;
		uint32_t h = hash_ptr(fn) & g->mask;
		while (g->keys[h])
			h = (h + 1) & g->mask;
		g->keys[h] = fn;
		g->vals[h] = g->n;
	}
	g->n++;
}

static void collect(struct cg *g)
{
	for (uint32_t i = 0; i < g->p->nmods; i++) {
		struct module *m = g->p->mods[i];
		for (uint32_t j = 0; j < m->nfiles; j++) {
			struct node *root = m->files[j].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind == N_FN || (g->selecting && comptime_scalar_binding(g->p, x)))
					add_fn(g, x, m);
				else if (x->kind == N_TRAIT)
					for (uint32_t t = 0; t < x->n; t++)
						if (x->list[t]->kind == N_FN)
							add_fn(g, x->list[t], m);
			}
		}
	}
}

static void index_functions(struct cg *g)
{
	collect(g);  /* count */
	uint32_t n = g->n, cap = 16;
	while (cap < 2 * n + 2)
		cap *= 2;
	g->f = arena_alloc(&g->a, (n ? n : 1) * sizeof *g->f);
	g->keys = arena_alloc(&g->a, cap * sizeof *g->keys);
	g->vals = arena_alloc(&g->a, cap * sizeof *g->vals);
	g->mask = cap - 1;
	g->n = 0;
	collect(g);  /* fill */
}

static void build(struct cg *g)
{
	index_functions(g);
	for (uint32_t i = 0; i < g->n; i++)
		walk(g, &g->f[i], g->f[i].fn->c, 0);
}

/* ---- §2 ISR safety -------------------------------------------------------- */

static const char *fn_name(const struct cfn *F)
{
	return F->fn->name ? F->fn->name : "?";
}

/* "a -> f -> g" for the functions from the ISR to v, then " -> last". */
static const char *path_text(struct cg *g, uint32_t v, const char *last, char *buf, size_t size)
{
	uint32_t *chain = arena_alloc(&g->a, (g->n + 1) * sizeof *chain), n = 0;
	for (uint32_t u = v; u != UINT32_MAX && n <= g->n; u = g->f[u].prev)
		chain[n++] = u;
	size_t len = 0;
	buf[0] = '\0';
	while (n-- > 0 && len < size)
		len += (size_t)snprintf(buf + len, size - len, "%s%s", len ? " -> " : "",
					fn_name(&g->f[chain[n]]));
	if (last && len < size)
		snprintf(buf + len, size - len, " -> %s", last);
	return buf;
}

static int isr_safe(const struct decl *d)
{
	return d && d->node && attr(d->node, ATTR_ISR_SAFE) != NULL;
}

/* The sites of v, reached from ISR isr; enqueues the #[isr_safe]
 * functions it calls that no ISR's walk reached yet. */
static void isr_sites(struct cg *g, uint32_t isr, uint32_t v, uint32_t *q, uint32_t *qt)
{
	struct cfn *F = &g->f[v];
	const char *in = fn_name(&g->f[isr]);
	char path[CALLS_PATH_TEXT];
	for (uint32_t i = 0; i < F->ns; i++) {
		struct site *s = &F->s[i];
		switch (s->kind) {
		case S_CALL: case S_VALUE:
			if (!isr_safe(s->d)) {
				error_at(s->sp, "ISR '%s' %s '%s', which is not #[isr_safe] (%s)", in,
					 s->kind == S_VALUE ? "uses" : "calls", s->d->name, path_text(g, v, s->d->name, path, sizeof path));
				note_at(s->d->node->nsp, "#[isr_safe] on '%s' would say it touches no "
					"static var and calls only #[isr_safe] functions", s->d->name);
				g->errors++;
			} else if (s->to != UINT32_MAX && g->f[s->to].isr == UINT32_MAX) {
				g->f[s->to].isr = isr;
				g->f[s->to].prev = v;
				q[(*qt)++] = s->to;
			}
			break;
		case S_STATIC: {
			int seen = 0;  /* one error per static and function */
			for (uint32_t j = 0; j < i && !seen; j++)
				seen = F->s[j].kind == S_STATIC && F->s[j].d == s->d;
			if (seen)
				break;
			int pool = !(s->d->node && (s->d->node->flags & NF_VAR));
			error_at(s->sp, "ISR '%s' touches %s '%s' (%s); data an ISR shares must be an "
				 "Atomic<T> or a Critical<T>", in, pool ? "the Pool" : "static var",
				 s->d->name, path_text(g, v, s->d->name, path, sizeof path));
			g->errors++;
			break;
		}
		case S_INDIRECT:
			error_at(s->sp, "ISR '%s' calls through a function value, which cannot be "
				 "checked for #[isr_safe] (%s)", in, path_text(g, v, NULL, path, sizeof path));
			g->errors++;
			break;
		case S_BOUND:
			error_at(s->sp, "ISR '%s' calls '%s' through the bound of '%s', which cannot be "
				 "checked for #[isr_safe] (%s)", in, s->name, s->bound ? s->bound->name : "?",
				 path_text(g, v, NULL, path, sizeof path));
			g->errors++;
			break;
		case S_RFROM:  /* §5 refuses an ISR on a chain */
		case S_CELL: case S_PLAIN:
			break;
		}
	}
}

static void check_isrs(struct cg *g)
{
	uint32_t *q = arena_alloc(&g->a, (g->n + 1) * sizeof *q);
	for (uint32_t i = 0; i < g->n; i++) {
		if (!attr(g->f[i].fn, ATTR_ISR) || g->f[i].isr != UINT32_MAX)
			continue;
		uint32_t qh = 0, qt = 0;
		g->f[i].isr = i;
		q[qt++] = i;
		while (qh < qt)
			isr_sites(g, i, q[qh++], q, &qt);
	}
}

/* ---- §3 recursion --------------------------------------------------------- */

/* A call edge of the stack: to a function with a body that is not async
 * (an async call makes a future; awaiting itself is async lowering's). */
static uint32_t stack_edge(const struct cg *g, const struct site *s)
{
	if ((s->kind != S_CALL && s->kind != S_VALUE) || s->to == UINT32_MAX ||
	    is_async(g->f[s->to].fn))
		return UINT32_MAX;
	return s->to;
}

static int entry_point(const struct cg *g, const struct cfn *F)
{
	if (attr(F->fn, ATTR_ISR) || attr(F->fn, ATTR_THREAD) || attr(F->fn, ATTR_TRAP) ||
	    F->fn->op == TOK_KW_CORE)
		return 1;
	return F->mod == g->p->mods[0] && F->fn->name && !strcmp(F->fn->name, "main");
}

static void reach(struct cg *g)
{
	uint32_t *q = arena_alloc(&g->a, (g->n + 1) * sizeof *q), qh = 0, qt = 0;
	for (uint32_t i = 0; i < g->n; i++)
		if (entry_point(g, &g->f[i])) {
			g->f[i].reached = 1;
			q[qt++] = i;
		}
	while (qh < qt) {
		struct cfn *F = &g->f[q[qh++]];
		for (uint32_t i = 0; i < F->ns; i++) {
			uint32_t w = F->s[i].to;
			if ((F->s[i].kind == S_CALL || F->s[i].kind == S_VALUE) && w != UINT32_MAX &&
			    !g->f[w].reached) {
				g->f[w].reached = 1;
				q[qt++] = w;
			}
		}
	}
}

/* "f calls g, which calls f": the shortest cycle from v back to v inside
 * its component (the wording of docs/stack.md §2). */
static const char *cycle_text(struct cg *g, uint32_t v, char *buf, size_t size)
{
	uint32_t *prev = arena_alloc(&g->a, (g->n + 1) * sizeof *prev);
	uint32_t *q = arena_alloc(&g->a, (g->n + 1) * sizeof *q), qh = 0, qt = 0;
	for (uint32_t i = 0; i < g->n; i++)
		prev[i] = UINT32_MAX;
	q[qt++] = v;
	uint32_t last = UINT32_MAX;
	while (qh < qt && last == UINT32_MAX) {
		struct cfn *F = &g->f[q[qh++]];
		uint32_t u = q[qh - 1];
		for (uint32_t i = 0; i < F->ns; i++) {
			uint32_t w = stack_edge(g, &F->s[i]);
			if (w == UINT32_MAX || g->f[w].comp != g->f[v].comp)
				continue;
			if (w == v) {
				last = u;
				break;
			}
			if (prev[w] == UINT32_MAX) {
				prev[w] = u;
				q[qt++] = w;
			}
		}
	}
	uint32_t *path = arena_alloc(&g->a, (g->n + 1) * sizeof *path), np = 0;
	for (uint32_t u = last; u != v && u != UINT32_MAX && np < g->n; u = prev[u])
		path[np++] = u;
	size_t len = (size_t)snprintf(buf, size, "%s calls ", fn_name(&g->f[v]));
	for (uint32_t k = np; k-- > 0 && len < size;)
		len += (size_t)snprintf(buf + len, size - len, "%s, which calls ",
					fn_name(&g->f[path[k]]));
	if (len < size)
		snprintf(buf + len, size - len, "%s", fn_name(&g->f[v]));
	return buf;
}

static int has_bound(struct node *fn)
{
	struct node *a = attr(fn, ATTR_RECURSIVE);
	for (uint32_t i = 0; a && i < a->n; i++)
		if (a->list[i]->kind == N_NAMED_ARG && a->list[i]->name &&
		    !strcmp(a->list[i]->name, "max_depth"))
			return 1;
	return 0;
}

/* One component: reports each member without a bound, when it recurses. */
static void component(struct cg *g, uint32_t *members, uint32_t n)
{
	int rec = n > 1;
	for (uint32_t i = 0; i < g->f[members[0]].ns && !rec; i++)
		rec = stack_edge(g, &g->f[members[0]].s[i]) == members[0];
	if (!rec)
		return;
	for (uint32_t i = 1; i < n; i++)  /* into declaration order */
		for (uint32_t k = i; k > 0 && members[k - 1] > members[k]; k--) {
			uint32_t t = members[k];
			members[k] = members[k - 1];
			members[k - 1] = t;
		}
	char text[CALLS_PATH_TEXT];
	for (uint32_t k = 0; k < n; k++) {
		struct cfn *F = &g->f[members[k]];
		if (has_bound(F->fn))
			continue;
		error_at(F->fn->nsp, "recursion without a bound: %s; #[recursive(max_depth = N)] "
			 "tells gyr stack how deep it goes", cycle_text(g, members[k], text, sizeof text));
		g->errors++;
	}
}

/* Tarjan's strongly connected components with an explicit stack: a frame
 * per open function and the site it continues at. */
static void check_recursion(struct cg *g)
{
	reach(g);
	uint32_t *fv = arena_alloc(&g->a, (g->n + 1) * sizeof *fv);
	uint32_t *fi = arena_alloc(&g->a, (g->n + 1) * sizeof *fi);
	uint32_t *st = arena_alloc(&g->a, (g->n + 1) * sizeof *st);
	uint32_t *members = arena_alloc(&g->a, (g->n + 1) * sizeof *members);
	uint32_t next = 1, nst = 0, ncomp = 0;
	for (uint32_t r = 0; r < g->n; r++) {
		if (!g->f[r].reached || g->f[r].index)
			continue;
		uint32_t nf = 0;
		fv[nf] = r;
		fi[nf++] = 0;
		g->f[r].index = g->f[r].low = next++;
		st[nst++] = r;
		g->f[r].onstack = 1;
		while (nf) {
			uint32_t v = fv[nf - 1];
			struct cfn *F = &g->f[v];
			if (fi[nf - 1] < F->ns) {
				uint32_t w = stack_edge(g, &F->s[fi[nf - 1]++]);
				if (w == UINT32_MAX)
					continue;
				if (!g->f[w].index) {
					g->f[w].index = g->f[w].low = next++;
					st[nst++] = w;
					g->f[w].onstack = 1;
					fv[nf] = w;
					fi[nf++] = 0;
				} else if (g->f[w].onstack && g->f[w].index < F->low) {
					F->low = g->f[w].index;
				}
				continue;
			}
			if (F->low == F->index) {
				uint32_t n = 0, w;
				do {
					w = st[--nst];
					g->f[w].onstack = 0;
					g->f[w].comp = ncomp;
					members[n++] = w;
				} while (w != v);
				ncomp++;
				component(g, members, n);
			}
			nf--;
			if (nf && F->low < g->f[fv[nf - 1]].low)
				g->f[fv[nf - 1]].low = F->low;
		}
	}
}

/* ---- §5 return … from ------------------------------------------------------ */

/* A function whose first parameter is a struct or enum (or a reference
 * to one): what a call through a trait bound may run. */
static int is_method(const struct cfn *F)
{
	struct type *ft = F->fn->decl ? F->fn->decl->ty : NULL;
	struct type *p0 = ft && ft->kind == TY_FN && ft->n ? strip(ft->list[0]) : NULL;
	return p0 && (p0->kind == TY_STRUCT || p0->kind == TY_ENUM);
}

/* The edges of site s of F (index from): a call or value to its function,
 * a bound call to every method of that name. Counts, or fills g->re. */
static void site_edges(struct cg *g, uint32_t from, struct site *s, uint32_t *fill)
{
	if ((s->kind == S_CALL || s->kind == S_VALUE) && s->to != UINT32_MAX) {
		if (fill)
			g->re[fill[s->to]++] = (struct redge){from, s};
		else
			g->rev[s->to + 1]++;
		return;
	}
	if (s->kind != S_BOUND)
		return;
	for (uint32_t i = 0; i < g->n; i++) {
		if (g->f[i].fn->name != s->name || !is_method(&g->f[i]))
			continue;
		if (fill)
			g->re[fill[i]++] = (struct redge){from, s};
		else
			g->rev[i + 1]++;
	}
}

static void build_rev(struct cg *g)
{
	g->rev = arena_alloc(&g->a, (g->n + 2) * sizeof *g->rev);
	memset(g->rev, 0, (g->n + 2) * sizeof *g->rev);
	for (uint32_t i = 0; i < g->n; i++)
		for (uint32_t k = 0; k < g->f[i].ns; k++)
			site_edges(g, i, &g->f[i].s[k], NULL);
	for (uint32_t i = 0; i < g->n; i++)
		g->rev[i + 1] += g->rev[i];
	uint32_t *fill = arena_alloc(&g->a, (g->n + 1) * sizeof *fill);
	memcpy(fill, g->rev, (g->n + 1) * sizeof *fill);
	g->re = arena_alloc(&g->a, (g->rev[g->n] + 1) * sizeof *g->re);
	for (uint32_t i = 0; i < g->n; i++)
		for (uint32_t k = 0; k < g->f[i].ns; k++)
			site_edges(g, i, &g->f[i].s[k], fill);
}

/* ---- gyr test --affected -------------------------------------------------
 *
 * A passing suite records a common digest and one digest per body or
 * independent scalar initializer, in declaration order. Everything else,
 * including the declaration kind and signature, stays in the common key.
 * Keep the lengths of its pieces so moving a boundary changes the key. */
static void hash_piece(struct sha256 *s, const char *text, size_t len)
{
	sha256_update(s, &len, sizeof len);
	sha256_update(s, text, len);
}

static int body_digests(struct cg *g, uint32_t first, struct cache_buf *record)
{
	uint32_t n = diag_file_count() - first;
	uint32_t *offset = arena_alloc(&g->a, n * sizeof *offset);
	struct sha256 common;
	sha256_init(&common);
	if (g->n >= (CACHE_MAX_ENTRY - CACHE_HEADER_LEN - record->n) / SHA256_LEN)
		return 0;  /* still cache the exact suite */
	size_t start = record->n;
	cache_reserve(record, (size_t)(1 + g->n) * SHA256_LEN);
	record->n += SHA256_LEN;
	for (uint32_t i = 0; i < g->n; i++) {
		span sp = g->f[i].fn->c->sp;
		uint32_t id = sp.file - first;
		const struct source_file *f = id < n ? diag_file(sp.file) : NULL;
		if (!f || sp.start < offset[id] || sp.end <= sp.start || sp.end > f->len ||
		    (g->f[i].fn->decl && g->f[i].fn->decl->tmpl)) {
			/* E.g. overlapping spans from reflection or generated code. */
			record->n = start;
			return 0;
		}
		sha256_update(&common, &id, sizeof id);
		sha256_update(&common, &g->f[i].fn->kind, sizeof g->f[i].fn->kind);
		hash_piece(&common, f->text + offset[id], sp.start - offset[id]);
		offset[id] = sp.end;
		sha256(f->text + sp.start, sp.end - sp.start, record->b + record->n);
		record->n += SHA256_LEN;
	}
	for (uint32_t i = 0; i < n; i++) {
		const struct source_file *f = diag_file(first + i);
		hash_piece(&common, f->name, strlen(f->name));
		hash_piece(&common, f->text + offset[i], f->len - offset[i]);
	}
	sha256_final(&common, record->b + start);
	return 1;
}

/* The generated main represents shared inputs. Omit its dispatch to the tests,
 * but keep the test runtime and add references from globals and signatures. */
static void shared_inputs(struct cg *g, struct cfn *main_fn)
{
	uint32_t keep = 0;
	for (uint32_t k = 0; k < main_fn->ns; k++) {
		struct site *s = &main_fn->s[k];
		if (s->kind == S_CALL && s->to != UINT32_MAX && attr(g->f[s->to].fn, ATTR_TEST))
			continue;
		main_fn->s[keep++] = *s;
	}
	main_fn->ns = keep;
	for (uint32_t i = 0; i < g->p->nmods; i++) {
		struct module *m = g->p->mods[i];
		main_fn->mod = m;
		for (uint32_t j = 0; j < m->nfiles; j++) {
			struct node *root = m->files[j].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind == N_BINDING && index_of(g, x) != UINT32_MAX) {
					/* The name declares the binding. Its type is shared. */
					walk(g, main_fn, x->b, 0);
					continue;
				}
				if (x->kind != N_FN) {
					walk(g, main_fn, x, 0);
					continue;
				}
				walk(g, main_fn, x->attrs, 0);
				walk(g, main_fn, x->a, 0);
				walk(g, main_fn, x->b, 0);
				for (uint32_t t = 0; t < x->n; t++)
					walk(g, main_fn, x->list[t], 0);
			}
		}
	}
	main_fn->mod = g->p->mods[0];
}

/* Walk the current graph backwards. Removing a call always changes the
 * caller's own body, so the former edge is not needed. */
static void affected_callers(struct cg *g, const uint8_t *now, const uint8_t *old,
			     const struct node *const *tests, uint32_t count, uint8_t *skip)
{
	uint32_t *queue = arena_alloc(&g->a, g->n * sizeof *queue), tail = 0;
	int harness = 0;
	for (uint32_t i = 0; i < g->n; i++) {
		struct cfn *F = &g->f[i];
		walk(g, F, F->fn->c, 0);
		if (F->mod == g->p->mods[0] && !strcmp(fn_name(F), "main")) {
			shared_inputs(g, F);
			harness = 1;
		}
		for (uint32_t k = 0; k < F->ns; k++)
			if (F->s[k].kind == S_INDIRECT)
				return;  /* a function value may have escaped */
		if (memcmp(now + i * SHA256_LEN, old + i * SHA256_LEN, SHA256_LEN)) {
			F->reached = 1;
			queue[tail++] = i;
		}
	}
	if (!harness || g->errors)
		return;
	build_rev(g);
	for (uint32_t head = 0; head < tail; head++) {
		uint32_t i = queue[head];
		struct cfn *F = &g->f[i];
		if (entry_point(g, F) || attr(F->fn, ATTR_C_CALLBACK) || attr(F->fn, ATTR_DISPATCH))
			return;
		for (uint32_t k = g->rev[i]; k < g->rev[i + 1]; k++) {
			uint32_t from = g->re[k].from;
			if (!g->f[from].reached) {
				g->f[from].reached = 1;
				queue[tail++] = from;
			}
		}
	}
	for (uint32_t i = 0; i < count; i++) {
		uint32_t v = index_of(g, tests[i]);
		skip[i] = v != UINT32_MAX && !g->f[v].reached;
	}
}

void calls_affected(struct program *p, uint32_t first_file, struct cache_buf *record,
		    const uint8_t *old, size_t nold, const struct node *const *tests,
		    uint32_t count, uint8_t *skip)
{
	struct cg g = {.p = p, .selecting = 1};
	index_functions(&g);
	size_t start = record->n;
	if (body_digests(&g, first_file, record) && record->n - start == nold &&
	    !memcmp(record->b + start, old, SHA256_LEN))
		affected_callers(&g, record->b + start + SHA256_LEN, old + SHA256_LEN, tests, count, skip);
	arena_free(&g.a);
}

/* "main -> g -> h": from v down the walk to the function that returns. */
static const char *chain_text(struct cg *g, uint32_t v, char *buf, size_t size)
{
	size_t len = 0;
	buf[0] = '\0';
	for (uint32_t u = v, k = 0; u != UINT32_MAX && k <= g->n && len < size;
	     u = g->f[u].cprev, k++)
		len += (size_t)snprintf(buf + len, size - len, "%s%s", len ? " -> " : "",
					fn_name(&g->f[u]));
	return buf;
}

/* Where no call of the target can be active: main, a thread, the trap
 * hook, a test. */
static int chain_entry(const struct cg *g, const struct cfn *F)
{
	return entry_point(g, F) || attr(F->fn, ATTR_TEST);
}

/* The function on t's chain that site s runs, or UINT32_MAX. */
static uint32_t chain_callee(struct cg *g, const struct site *s, uint32_t t)
{
	if (s->kind == S_CALL || s->kind == S_VALUE)
		return s->to != UINT32_MAX && g->f[s->to].chain == t ? s->to : UINT32_MAX;
	for (uint32_t i = 0; s->kind == S_BOUND && i < g->n; i++)
		if (g->f[i].fn->name == s->name && is_method(&g->f[i]) && g->f[i].chain == t)
			return i;
	return UINT32_MAX;
}

/* Entry point m reached t's chain: each of its returns to t and each of
 * its calls into the chain escapes. */
static void chain_escapes(struct cg *g, uint32_t t, uint32_t m)
{
	const char *tn = fn_name(&g->f[t]), *mn = fn_name(&g->f[m]);
	char path[CALLS_PATH_TEXT];
	for (uint32_t k = 0; k < g->f[m].ns; k++) {
		struct site *s = &g->f[m].s[k];
		if (s->kind == S_RFROM && s->to == t) {
			error_at(s->sp, "'return ... from %s' outside any call of '%s': '%s' does not "
				 "run inside one", tn, tn, mn);
			g->errors++;
			continue;
		}
		uint32_t c = chain_callee(g, s, t);
		if (c != UINT32_MAX) {
			size_t len = (size_t)snprintf(path, sizeof path, "%s -> ", mn);
			if (len < sizeof path)
				chain_text(g, c, path + len, sizeof path - len);
			error_at(s->sp, "call of '%s' outside any call of '%s': '%s' can return from it "
				 "(%s)", fn_name(&g->f[c]), tn, fn_name(&g->f[c]), path);
			g->errors++;
		}
	}
}

/* The walk back from the returns to target t: every function on the way
 * that is not t is on its chain, unless it is a boundary (an ISR, an
 * async fn) or a function no call of t is around (an entry point). */
static void chain(struct cg *g, uint32_t t, uint32_t *q, uint32_t *entries)
{
	const char *tn = fn_name(&g->f[t]);
	char path[CALLS_PATH_TEXT];
	uint32_t qh = 0, qt = 0, ne = 0, stamp = t + 1;
	int wrap = 1;
	for (uint32_t i = 0; i < g->n; i++)
		for (uint32_t k = 0; k < g->f[i].ns; k++) {
			struct site *s = &g->f[i].s[k];
			if (s->kind != S_RFROM || s->to != t)
				continue;
			wrap &= s->call->op == 1;
			if (i == t || g->f[i].cseen == stamp)
				continue;
			g->f[i].cseen = stamp;
			g->f[i].cprev = UINT32_MAX;
			g->f[i].csite = s;
			q[qt++] = i;
		}
	struct type *ft = g->f[t].fn->decl ? g->f[t].fn->decl->ty : NULL;
	struct type *r = ft && ft->kind == TY_FN ? ft->a : NULL;
	g->f[t].target = 1;
	g->f[t].wrap = (uint8_t)(wrap && r && r->kind == TY_RESULT);
	g->f[t].payload = g->f[t].wrap ? r->b : r;
	while (qh < qt) {
		uint32_t m = q[qh++];
		struct cfn *M = &g->f[m];
		chain_text(g, m, path, sizeof path);
		/* a #[c_callback] fn is a boundary (doc.pdf, docs/cabi.md §6):
		 * C's frames may lie between it and any call of t; so is a
		 * #[dispatch] fn, whose bodies its pointer calls (docs/simd.md §8) */
		if (attr(M->fn, ATTR_DISPATCH)) {
			error_at(M->fn->nsp, "'return ... from %s' cannot cross the #[dispatch] fn '%s' "
				 "(%s): its body is called through a pointer", tn, fn_name(M), path);
			g->errors++;
			continue;
		}
		if (attr(M->fn, ATTR_C_CALLBACK)) {
			error_at(M->fn->nsp, "'return ... from %s' cannot cross the #[c_callback] fn '%s' "
				 "(%s): C called it, and C's frames lie between it and any call of '%s'", tn,
				 fn_name(M), path, tn);
			g->errors++;
			continue;
		}
		if (fn_is_c_export(M->fn)) {   /* docs/export.md §1: the same boundary */
			error_at(M->fn->nsp, "'return ... from %s' cannot cross the exported fn '%s' (%s): "
				 "C called it, and C's frames lie between it and any call of '%s'", tn,
				 fn_name(M), path, tn);
			g->errors++;
			continue;
		}
		if (attr(M->fn, ATTR_ISR)) {
			error_at(M->fn->nsp, "'return ... from %s' cannot cross the ISR '%s' (%s): an "
				 "interrupt returns into whatever it interrupted", tn, fn_name(M), path);
			g->errors++;
			continue;
		}
		if (is_async(M->fn)) {
			for (uint32_t k = g->rev[m]; k < g->rev[m + 1]; k++) {
				struct site *s = g->re[k].s;
				if (s->spawn)
					error_at(s->sp, "'return ... from %s' cannot cross a spawn: '%s' runs as "
						 "a task of its own (%s)", tn, fn_name(M), path);
				else
					error_at(s->sp, "'return ... from %s' cannot cross an await: '%s' is "
						 "async (%s)", tn, fn_name(M), path);
				g->errors++;
			}
			if (g->rev[m] == g->rev[m + 1]) {
				error_at(M->fn->nsp, "'return ... from %s' cannot cross an await: '%s' is "
					 "async (%s)", tn, fn_name(M), path);
				g->errors++;
			}
			continue;
		}
		if (chain_entry(g, M)) {  /* reported when the chain is known */
			entries[ne++] = m;
			continue;
		}
		if (M->chain != UINT32_MAX && M->chain != t) {
			error_at(M->fn->nsp, "'%s' is on the chains of both '%s' and '%s' (%s); a "
				 "function can carry one 'return ... from'", fn_name(M),
				 fn_name(&g->f[M->chain]), tn, path);
			g->errors++;
			continue;
		}
		M->chain = t;
		for (uint32_t k = g->rev[m]; k < g->rev[m + 1]; k++) {
			uint32_t c = g->re[k].from;
			if (c == t || g->f[c].cseen == stamp)
				continue;
			g->f[c].cseen = stamp;
			g->f[c].cprev = m;
			g->f[c].csite = g->re[k].s;
			q[qt++] = c;
		}
	}
	for (uint32_t i = 0; i < ne; i++)
		chain_escapes(g, t, entries[i]);
}

/* Affine values (types.h): in a function on a chain or a target, each
 * call that runs a function of that chain may return early. */
static void chain_affine(struct cg *g, uint32_t i)
{
	struct cfn *F = &g->f[i];
	struct node **calls = arena_alloc(&g->a, (F->ns + 1) * sizeof *calls);
	const char **how = arena_alloc(&g->a, (F->ns + 1) * sizeof *how);
	uint32_t n = 0;
	int loose = 0;  /* a member bound to a local, called through it */
	for (uint32_t k = 0; k < F->ns; k++) {
		struct site *s = &F->s[k];
		uint32_t t = chain_callee(g, s, i) != UINT32_MAX ? i : F->chain != UINT32_MAX &&
			chain_callee(g, s, F->chain) != UINT32_MAX ? F->chain : UINT32_MAX;
		if (t == UINT32_MAX)
			continue;
		if (!s->call) {
			loose = 1;
			continue;
		}
		char text[CALLS_PATH_TEXT];
		snprintf(text, sizeof text, "'%s' may return from '%s'",
			 s->kind == S_BOUND ? s->name : s->d->name, fn_name(&g->f[t]));
		calls[n] = s->call;
		how[n++] = arena_strndup(&g->a, text, strlen(text));
	}
	for (uint32_t k = 0; loose && k < F->ns; k++)
		if (F->s[k].kind == S_INDIRECT) {
			calls[n] = F->s[k].call;
			how[n++] = "a call through a function value may return early";
		}
	if (n)
		affine_check_unwind(F->fn, F->mod == g->p->mods[0] && F->fn->name &&
				    !strcmp(F->fn->name, "main") && is_async(F->fn),
				    (struct node *const *)calls, how, n);
}

static void check_chains(struct cg *g)
{
	build_rev(g);
	uint32_t *q = arena_alloc(&g->a, (g->n + 1) * sizeof *q);
	uint32_t *entries = arena_alloc(&g->a, (g->n + 1) * sizeof *entries);
	for (uint32_t i = 0; i < g->n; i++)
		for (uint32_t k = 0; k < g->f[i].ns; k++) {
			struct site *s = &g->f[i].s[k];
			if (s->kind == S_RFROM && s->to != UINT32_MAX && !g->f[s->to].target)
				chain(g, s->to, q, entries);
		}
	if (g->errors)
		return;
	struct program *p = g->p;
	uint32_t n = 0;
	for (uint32_t i = 0; i < g->n; i++)
		n += (g->f[i].chain != UINT32_MAX) + g->f[i].target;
	if (!n)
		return;
	p->rfrom = arena_alloc(&p->a, n * sizeof *p->rfrom);
	for (uint32_t i = 0; i < g->n; i++) {
		struct cfn *F = &g->f[i];
		if (F->chain != UINT32_MAX)
			p->rfrom[p->nrfrom++] = (struct rfrom){F->fn, g->f[F->chain].fn,
							       g->f[F->chain].payload, 0, 0};
		if (F->target)
			p->rfrom[p->nrfrom++] = (struct rfrom){F->fn, F->fn, F->payload, 1, F->wrap};
	}
	int before = diag_error_count();
	for (uint32_t i = 0; i < g->n; i++)
		if (g->f[i].chain != UINT32_MAX || g->f[i].target)
			chain_affine(g, i);
	g->errors += diag_error_count() - before;
}

const struct rfrom *rfrom_find(const struct program *p, const struct node *fn, int is_target)
{
	for (uint32_t i = 0; p && i < p->nrfrom; i++)
		if (p->rfrom[i].fn == fn && p->rfrom[i].is_target == (is_target != 0))
			return &p->rfrom[i];
	return NULL;
}

/* ---- the pass --------------------------------------------------------------- */

/* ---- §6 executor levels ---------------------------------------------------- */

/* The executor #[executor(priority = …)] names on fn: 0 low (thread mode,
 * also without the attribute), 1 high, 2 mid; -1 for a malformed one. */
static int level_of(struct node *fn)
{
	struct node *a = attr(fn, ATTR_EXECUTOR);
	if (!a)
		return 0;
	struct node *v = a->n == 1 && a->list[0]->kind == N_NAMED_ARG && a->list[0]->name &&
		!strcmp(a->list[0]->name, "priority") ? unparen(a->list[0]->a) : NULL;
	if (!v || v->kind != N_IDENT || !v->name)
		return -1;
	return !strcmp(v->name, "low") ? 0 : !strcmp(v->name, "high") ? 1
		: !strcmp(v->name, "mid") ? 2 : -1;
}

static const char *const level_names[3] = {"low", "high", "mid"};

/* Some program of the image runs the full executor (docs/cores.md §2:
 * core 0's is exec_full, a core block's core_full). */
static int any_full(const struct program *p)
{
	int full, levels, any = 0;
	for (uint32_t k = 0; k < 4; k++)
		any |= cores_exec(p, k, &full, &levels) && full;
	return any;
}

/* The attribute where it stands (docs/exec.md §15.1). */
static void check_attrs(struct cg *g)
{
	const struct manifest *m = g->p->manifest;
	for (uint32_t i = 0; i < g->n; i++) {
		struct cfn *F = &g->f[i];
		struct node *a = attr(F->fn, ATTR_EXECUTOR);
		if (!a)
			continue;
		int e = level_of(F->fn);
		struct node *v = a->n == 1 && a->list[0]->kind == N_NAMED_ARG ? unparen(a->list[0]->a)
			: NULL;
		char what[64] = "?";
		if (v && v->kind == N_IDENT && v->name)
			snprintf(what, sizeof what, "%s", v->name);
		else if (v && v->kind == N_INT)
			snprintf(what, sizeof what, "%.*s", (int)(v->sp.end - v->sp.start),
				 diag_file(v->sp.file)->text + v->sp.start);
		if (e < 0 && v && a->list[0]->name && !strcmp(a->list[0]->name, "priority")) {
			error_at(a->nsp, "#[executor(priority = %s)]: there are three executor levels, "
				 "low (thread mode, the default), mid and high (docs/stdlib.md)", what);
		} else if (e < 0) {
			error_at(a->nsp, "#[executor] names a task's level: #[executor(priority = low | "
				 "mid | high)]");
		} else if (!is_async(F->fn)) {
			error_at(a->nsp, "#[executor] places an async fn's tasks on an executor; fn %s is "
				 "not async", fn_name(F));
		} else if (F->fn->name && !strcmp(F->fn->name, "main") && F->mod == g->p->mods[0]) {
			error_at(a->nsp, "async fn main is the first task of thread mode's executor; "
				 "#[executor(priority = …)] goes on the tasks it spawns");
		} else if (e && !any_full(g->p)) {
			error_at(a->nsp, "#[executor(priority = %s)] needs the full executor, and this "
				 "program does not run it (the micro executor has one level): async fn "
				 "main and [std] exec = \"full\" in gyr.toml", level_names[e]);
		} else if (e && (!m || m->nexecutors < (uint32_t)e)) {
			error_at(a->nsp, "#[executor(priority = %s)]: %s names no software interrupt for "
				 "the %s executor (EXECUTORS in its manifest, docs/toolchain.md), so it "
				 "runs one level%s", level_names[e], m ? m->name : "the part",
				 level_names[e], m && m->nexecutors ? " more than thread mode's" : "");
		} else {
			continue;
		}
		g->errors++;
	}
}

/* What tasks of two executors share (docs/exec.md §15.5): a higher
 * executor preempts a lower one in the middle of anything, so a plain
 * static var of the program that tasks of two levels touch is an error,
 * as an ISR's is (§2). Each level is what its tasks reach through calls,
 * awaits and spawns of tasks of its own level (an async fn awaited runs
 * on its caller's): low from main, high and mid from their async fns. The standard library's statics are its own
 * (the executor's are kept under event.lock()). */
static void check_levels(struct cg *g)
{
	if (!g->p->exec_levels)
		return;
	uint8_t *lv = arena_alloc(&g->a, g->n + 1);
	uint32_t *from = arena_alloc(&g->a, 3 * (g->n + 1) * sizeof *from);
	uint32_t *q = arena_alloc(&g->a, (g->n + 1) * sizeof *q);
	memset(lv, 0, g->n + 1);
	for (int e = 0; e < 3; e++) {
		uint32_t qh = 0, qt = 0;
		for (uint32_t i = 0; i < g->n; i++) {
			struct cfn *F = &g->f[i];
			int root = e ? is_async(F->fn) && level_of(F->fn) == e
				: F->fn->name && !strcmp(F->fn->name, "main") && F->mod == g->p->mods[0];
			from[e * (g->n + 1) + i] = UINT32_MAX;
			if (root) {
				lv[i] |= (uint8_t)(1u << e);
				from[e * (g->n + 1) + i] = i;
				q[qt++] = i;
			}
		}
		while (qh < qt) {
			struct cfn *F = &g->f[q[qh++]];
			for (uint32_t k = 0; k < F->ns; k++) {
				struct site *s = &F->s[k];
				uint32_t t = s->to;
				if ((s->kind != S_CALL && s->kind != S_VALUE) || t == UINT32_MAX ||
				    (lv[t] >> e & 1))
					continue;
				if (s->kind == S_CALL && s->spawn && level_of(g->f[t].fn) != e)
					continue;   /* a task of another executor (awaited, it runs here) */
				lv[t] |= (uint8_t)(1u << e);
				from[e * (g->n + 1) + t] = from[e * (g->n + 1) + (uint32_t)(F - g->f)];
				q[qt++] = t;
			}
		}
	}
	for (uint32_t i = 0; i < g->n; i++) {
		struct cfn *F = &g->f[i];
		if (!(lv[i] & (lv[i] - 1)))
			continue;
		for (uint32_t k = 0; k < F->ns; k++) {
			struct site *s = &F->s[k];
			if (s->kind != S_STATIC || !s->d->mod || s->d->mod->std)
				continue;
			int seen = 0;   /* one error per static */
			for (uint32_t j = 0; j < i && !seen; j++)
				for (uint32_t t = 0; t < g->f[j].ns && !seen; t++)
					seen = (lv[j] & (lv[j] - 1)) && g->f[j].s[t].kind == S_STATIC &&
						g->f[j].s[t].d == s->d;
			for (uint32_t t = 0; t < k && !seen; t++)
				seen = F->s[t].kind == S_STATIC && F->s[t].d == s->d;
			if (seen)
				continue;
			int a = 0;
			while (!(lv[i] >> a & 1))
				a++;
			int b = a + 1;
			while (!(lv[i] >> b & 1))
				b++;
			error_at(s->sp, "static var '%s' is touched by tasks of two executors, %s (task "
				 "%s) and %s (task %s), through %s; a higher executor preempts a lower one "
				 "anywhere, so what their tasks share must be an Atomic<T>, a Critical<T> or "
				 "a sync primitive (docs/stdlib.md)", s->d->name, level_names[a],
				 fn_name(&g->f[from[a * (g->n + 1) + i]]), level_names[b],
				 fn_name(&g->f[from[b * (g->n + 1) + i]]), fn_name(F));
			g->errors++;
		}
	}
}

/* ---- §7 programs: the statics rule (docs/cores.md §3) ---------------------- */

#define CALLS_MAX_PROGS 4   /* core 0's program and the core blocks' (p->cores) */

/* Program 0's roots: main of the root module, every ISR, trap hook and
 * thread; program k's: the block of core k. */
static int prog_root(const struct cg *g, const struct cfn *F, uint32_t k)
{
	if (k)
		return F->fn == g->p->cores[k] || cores_item_core(F->fn) == k;
	if (F->fn->op == TOK_KW_CORE || cores_item_core(F->fn))
		return 0;
	return entry_point(g, F);
}

static const char *prog_path(struct cg *g, const uint32_t *from, uint32_t v, char *buf, size_t size)
{
	uint32_t *chain = arena_alloc(&g->a, (g->n + 1) * sizeof *chain), n = 0;
	for (uint32_t u = v; u != UINT32_MAX && n <= g->n; u = from[u] == u ? UINT32_MAX : from[u])
		chain[n++] = u;
	size_t len = 0;
	buf[0] = '\0';
	while (n-- > 0 && len < size)
		len += (size_t)snprintf(buf + len, size - len, "%s%s", len ? " -> " : "",
					fn_name(&g->f[chain[n]]));
	return buf;
}

/* The two programs a and b of mask m (the lowest two bits). */
static void two_of(uint8_t m, uint32_t *a, uint32_t *b)
{
	*a = 0;
	while (!(m >> *a & 1))
		(*a)++;
	*b = *a + 1;
	while (!(m >> *b & 1))
		(*b)++;
}

struct cstat_ext {
	uint32_t first[CALLS_MAX_PROGS];   /* the first function of each program to touch it */
	span sp[CALLS_MAX_PROGS];
	uint32_t pfirst[CALLS_MAX_PROGS], cfirst[CALLS_MAX_PROGS];  /* its first push, pop */
};

static void check_cores(struct cg *g)
{
	struct program *p = g->p;
	uint32_t np = 1;
	for (uint32_t k = 1; k < CALLS_MAX_PROGS && k < sizeof p->cores / sizeof *p->cores; k++)
		if (p->cores[k])
			np = k + 1;
	uint32_t *from = arena_alloc(&g->a, (size_t)np * (g->n + 1) * sizeof *from);
	uint32_t *q = arena_alloc(&g->a, (g->n + 1) * sizeof *q);
	uint32_t cap = 16;
	struct core_static *cs = arena_alloc(&p->a, cap * sizeof *cs);
	struct cstat_ext *ce = arena_alloc(&g->a, cap * sizeof *ce);
	uint32_t ncs = 0;
	/* The priority levels each core block's program spawns tasks on
	 * (cores_exec): its async fns that a spawn it reaches starts. */
	int mixed = any_full(p);
	for (uint32_t k = 0; k < np; k++) {
		uint8_t lv = 0;
		uint32_t qh = 0, qt = 0;
		uint8_t *seen = arena_alloc(&g->a, g->n + 1);
		memset(seen, 0, g->n + 1);
		int kf, kl, khas = cores_exec(p, k, &kf, &kl);
		for (uint32_t i = 0; i < g->n; i++)
			if ((p->cores[k] || !k) && prog_root(g, &g->f[i], k)) {
				seen[i] = 1;
				q[qt++] = i;
			}
		while (qh < qt) {
			struct cfn *F = &g->f[q[qh++]];
			for (uint32_t j = 0; j < F->ns; j++) {
				uint32_t w = F->s[j].to;
				if ((F->s[j].kind != S_CALL && F->s[j].kind != S_VALUE) || w == UINT32_MAX)
					continue;
				int e = F->s[j].spawn ? level_of(g->f[w].fn) : 0;
				/* a program on the micro executor beside one on the
				 * full one: its tasks have one level (docs/cores.md §2) */
				if (e > 0 && mixed && khas && !kf && !(lv >> e & 1)) {
					error_at(F->s[j].sp, "core %u's program runs the micro executor, "
						 "which has one level, and spawns %s, a task of "
						 "#[executor(priority = %s)]: give the core the full "
						 "executor (%s) or spawn the task from a program that "
						 "runs it (docs/concept.md)", k, fn_name(&g->f[w]),
						 level_names[e], k ? "[core.N] exec = \"full\"" :
						 "[std] exec = \"full\"");
					g->errors++;
				}
				if (e > 0)
					lv |= (uint8_t)(1u << e);
				if (!seen[w]) {
					seen[w] = 1;
					q[qt++] = w;
				}
			}
		}
		if (k)
			p->core_levels[k] = lv;
	}
	for (uint32_t k = 0; k < np; k++) {
		uint32_t *fr = from + (size_t)k * (g->n + 1), qh = 0, qt = 0;
		for (uint32_t i = 0; i < g->n; i++) {
			fr[i] = UINT32_MAX;
			if ((k == 0 || p->cores[k]) && prog_root(g, &g->f[i], k)) {
				fr[i] = i;
				q[qt++] = i;
			}
		}
		while (qh < qt) {
			uint32_t v = q[qh++];
			struct cfn *F = &g->f[v];
			for (uint32_t j = 0; j < F->ns; j++) {
				struct site *s = &F->s[j];
				if (!cond_holds(p, s->cond, k))
					continue;   /* a branch this program's lowering drops */
				if (s->kind == S_STATIC || s->kind == S_CELL || s->kind == S_PLAIN) {
					uint32_t c = 0;
					while (c < ncs && cs[c].d != s->d)
						c++;
					if (c == ncs) {
						if (ncs == cap) {
							struct core_static *n2 = arena_alloc(&p->a, 2 * cap * sizeof *n2);
							struct cstat_ext *e2 = arena_alloc(&g->a, 2 * cap * sizeof *e2);
							memcpy(n2, cs, cap * sizeof *cs);
							memcpy(e2, ce, cap * sizeof *ce);
							cs = n2;
							ce = e2;
							cap *= 2;
						}
						memset(&cs[c], 0, sizeof cs[c]);
						cs[c].d = s->d;
						cs[c].kind = s->kind == S_STATIC ? 0 : s->kind == S_CELL ? 1 : 2;
						for (uint32_t t = 0; t < CALLS_MAX_PROGS; t++)
							ce[c].first[t] = ce[c].pfirst[t] = ce[c].cfirst[t] = UINT32_MAX;
						ncs++;
					}
					if (!(cs[c].progs >> k & 1)) {
						cs[c].progs |= (uint8_t)(1u << k);
						ce[c].first[k] = v;
						ce[c].sp[k] = s->sp;
					}
					if ((s->role & ROLE_PUSH) && !(cs[c].producers >> k & 1)) {
						cs[c].producers |= (uint8_t)(1u << k);
						ce[c].pfirst[k] = v;
					}
					if ((s->role & ROLE_POP) && !(cs[c].consumers >> k & 1)) {
						cs[c].consumers |= (uint8_t)(1u << k);
						ce[c].cfirst[k] = v;
					}
					/* an awaited end parks a task of an executor, where
					 * the program runs one (docs/cores.md §5) */
					int fu, lv;
					if ((s->role & ROLE_WAIT) && cores_exec(p, k, &fu, &lv))
						cs[c].waiters |= (uint8_t)(s->role & ROLE_PUSH ? 1u << (k + 4)
									  : 1u << k);
					continue;
				}
				uint32_t w = s->to;
				if ((s->kind != S_CALL && s->kind != S_VALUE) || w == UINT32_MAX ||
				    fr[w] != UINT32_MAX)
					continue;
				fr[w] = v;
				q[qt++] = w;
			}
		}
	}
	p->cstatics = cs;
	p->ncstatics = ncs;
	char pa[CALLS_PATH_TEXT], pb[CALLS_PATH_TEXT];
	for (uint32_t c = 0; c < ncs; c++) {
		struct core_static *S = &cs[c];
		struct decl *d = S->d;
		uint32_t a, b;
		/* the standard library's own statics are each program's: its code is
		 * compiled into each, and ir_link keeps a copy per program (§2) */
		if ((S->progs & (S->progs - 1)) &&
		    !(d->mod && d->mod->std && !calls_shared_decl(d))) {
			two_of(S->progs, &a, &b);
			uint32_t *fa = from + (size_t)a * (g->n + 1), *fb = from + (size_t)b * (g->n + 1);
			prog_path(g, fa, ce[c].first[a], pa, sizeof pa);
			prog_path(g, fb, ce[c].first[b], pb, sizeof pb);
			char ty[96];
			type_str(d->ty, ty, sizeof ty);
			if (S->kind == 0) {
				error_at(ce[c].sp[b], "static var '%s' is touched by two programs, core %u (%s) "
					 "and core %u (%s); each core runs a program of its own, so a static "
					 "belongs to one of them: what two cores share goes through a shared "
					 "static of sync.Spsc (docs/concept.md)", d->name, a, pa, b, pb);
				g->errors++;
			} else if (S->kind == 1 && !calls_shared_decl(d) && sync_struct(strip(d->ty), 1)) {
				error_at(ce[c].sp[b], "'%s' is reached by two programs, core %u (%s) and core "
					 "%u (%s); a static two cores share is declared shared: static %s: shared "
					 "%s (docs/concept.md)", d->name, a, pa, b, pb, d->name, ty);
				g->errors++;
			} else if (S->kind == 1 && !sync_struct(strip(d->ty), 1)) {
				error_at(ce[c].sp[b], "'%s' (%s) is reached by two programs, core %u (%s) and "
					 "core %u (%s); Atomic and Critical serve an ISR and its program on one "
					 "core, the executor's sync primitives the tasks of one program: between "
					 "cores use a shared sync.Spsc (docs/concept.md)", d->name, ty, a, pa, b,
					 pb);
				g->errors++;
			}
		}
		/* a Spsc has one end of each, a Channel one receiver, a Watch one
		 * writer (docs/cores.md §4, §4a) */
		int kind = cores_shared_kind(d);
		static const char *const rule[4] = {
			"", "a Spsc has one producing program and one consuming program (docs/concept.md)",
			"a Channel shared by cores has any number of sending programs and one receiving "
			"program (docs/concept.md)",
			"a Watch shared by cores has one writing program and any number of reading "
			"programs (docs/concept.md)"};
		if ((S->producers & (S->producers - 1)) && kind != 2) {
			two_of(S->producers, &a, &b);
			error_at(d->sp, "'%s' has two %s, core %u (%s) and core %u (%s); %s", d->name,
				 kind == 3 ? "writers" : "producers",
				 a, prog_path(g, from + (size_t)a * (g->n + 1), ce[c].pfirst[a], pa, sizeof pa),
				 b, prog_path(g, from + (size_t)b * (g->n + 1), ce[c].pfirst[b], pb, sizeof pb),
				 rule[kind]);
			g->errors++;
		}
		if ((S->consumers & (S->consumers - 1)) && kind != 3) {
			two_of(S->consumers, &a, &b);
			error_at(d->sp, "'%s' has two %s, core %u (%s) and core %u (%s); %s", d->name,
				 kind == 2 ? "receivers" : "consumers",
				 a, prog_path(g, from + (size_t)a * (g->n + 1), ce[c].cfirst[a], pa, sizeof pa),
				 b, prog_path(g, from + (size_t)b * (g->n + 1), ce[c].cfirst[b], pb, sizeof pb),
				 rule[kind]);
			g->errors++;
		}
	}
}

/* ---- §7 thread programs (docs/threads.md §1, §3, §6) ----------------------- */

/* Whether call is std.thread's NAME(…) for one of the names. */
static int thread_call(const struct node *call, const char *const *names, int n)
{
	struct node *c = call ? unparen(call->a) : NULL;
	if (c && c->kind == N_INST)
		c = unparen(c->a);
	struct decl *d = c && (c->kind == N_IDENT || c->kind == N_MEMBER) ? real(c->decl) : NULL;
	if (!d || d->kind != DK_FN || !d->mod || !d->mod->std ||
	    (strcmp(d->mod->name, "thread") && strcmp(d->mod->name, "thread.blocking") &&
	     strcmp(d->mod->name, "std.thread") && strcmp(d->mod->name, "std.thread.blocking")))
		return 0;
	for (int i = 0; i < n; i++)
		if (!strcmp(d->name, names[i]))
			return 1;
	return 0;
}

/* Whether a site under cond is in thread program k's lowering: the
 * program runs an executor when its thread fn is async (docs/threads.md
 * §2); main's is core 0's. */
static int thread_cond_holds(const struct program *p, uint8_t cond, uint32_t k)
{
	if (!k)
		return cond_holds(p, cond, 0);
	if (!cond)
		return 1;
	int has = is_async(p->threads[k - 1]);
	int v = (cond >> 1) == 1 ? has : (cond >> 1) == 2 ? has : 0;
	return v == (cond & 1);
}

static const char *prog_label(const struct program *p, uint32_t k, char *buf, size_t n)
{
	if (!k)
		snprintf(buf, n, "main");
	else
		snprintf(buf, n, "thread %s", p->threads[k - 1]->name);
	return buf;
}

static void check_thread_progs(struct cg *g)
{
	struct program *p = g->p;
	static const char *const starts[] = {"spawn", "spawn_contained", "spawn_async", "start"};
	static const char *const queues[] = {"qput", "qget", "qpoll", "qoffer"};
	/* a thread fn is named as thread.spawn's argument and nowhere else (§1);
	 * a queue copies a flat value or moves a host mapping (§6) */
	for (uint32_t i = 0; i < g->n; i++) {
		struct cfn *F = &g->f[i];
		for (uint32_t j = 0; j < F->ns; j++) {
			struct site *s = &F->s[j];
			if ((s->kind == S_CALL || s->kind == S_VALUE) && s->d && s->d->node &&
			    threads_index(p, s->d->node) &&
			    !(s->kind == S_VALUE && thread_call(s->call, starts, 4))) {
				const char *nm = s->d->name;
				error_at(s->sp, "%s is a #[thread] fn: its program starts it, through "
					 "thread.spawn(%s) (spawn_contained, spawn_async) or blocking.start(%s), "
					 "and nothing calls it or takes its value otherwise (docs/stdlib.md)",
					 nm, nm, nm);
				g->errors++;
			}
			if (s->kind != S_CALL || !thread_call(s->call, queues, 4) || (F->mod && F->mod->std))
				continue;
			const char *q = s->d->name;
			int poll = !strcmp(q, "qpoll");
			struct type *t = !strcmp(q, "qget") ? s->call->ty
				: s->call->n ? s->call->list[0]->ty : NULL;
			/* qpoll takes &mut T. Remove just this outer borrow. */
			if (poll && t && t->kind == TY_REF)
				t = t->a;
			else if (!poll && strcmp(q, "qoffer") && threads_owner(t))
				continue;
			char path[192];
			type_str(t, path, sizeof path);
			const char *w = t ? cores_not_flat(t, path, sizeof path) : NULL;
			if (w) {
				error_at(s->sp, "%s's T crosses threads, and what crosses must be flat, with no "
					 "reference at any depth: %s is %s (docs/stdlib.md)", q, path, w);
				g->errors++;
			}
		}
	}
	/* the statics rule (§3): each program's walk, which enters no thread
	 * fn but its own */
	uint32_t np = 1 + p->nthreads;
	uint32_t *from = arena_alloc(&g->a, (size_t)np * (g->n + 1) * sizeof *from);
	uint32_t *q = arena_alloc(&g->a, (g->n + 1) * sizeof *q);
	uint32_t cap = 16, ncs = 0;
	struct tstat {
		struct decl *d;
		uint32_t progs;   /* bit k: program k */
		uint8_t kind;     /* 0 static var or Pool, 1 a cell, 2 immutable */
		uint32_t first[1 + THREADS_MAX_PROGS];
		span sp[1 + THREADS_MAX_PROGS];
	} *ts = arena_alloc(&g->a, cap * sizeof *ts);
	for (uint32_t k = 0; k < np; k++) {
		uint32_t *fr = from + (size_t)k * (g->n + 1), qh = 0, qt = 0;
		for (uint32_t i = 0; i < g->n; i++) {
			struct cfn *F = &g->f[i];
			int root = k ? F->fn == p->threads[k - 1]
				: entry_point(g, F) && !threads_index(p, F->fn) && F->fn->op != TOK_KW_CORE;
			fr[i] = root ? i : UINT32_MAX;
			if (root)
				q[qt++] = i;
		}
		while (qh < qt) {
			uint32_t v = q[qh++];
			struct cfn *F = &g->f[v];
			for (uint32_t j = 0; j < F->ns; j++) {
				struct site *s = &F->s[j];
				if (!thread_cond_holds(p, s->cond, k))
					continue;
				if (s->kind == S_STATIC || s->kind == S_CELL || s->kind == S_PLAIN) {
					uint32_t c = 0;
					while (c < ncs && ts[c].d != s->d)
						c++;
					if (c == ncs) {
						if (ncs == cap) {
							struct tstat *n2 = arena_alloc(&g->a, 2 * cap * sizeof *n2);
							memcpy(n2, ts, cap * sizeof *ts);
							ts = n2;
							cap *= 2;
						}
						memset(&ts[c], 0, sizeof ts[c]);
						ts[c].d = s->d;
						ts[c].kind = s->kind == S_STATIC ? 0 : s->kind == S_CELL ? 1 : 2;
						ncs++;
					}
					if (!(ts[c].progs >> k & 1)) {
						ts[c].progs |= 1u << k;
						ts[c].first[k] = v;
						ts[c].sp[k] = s->sp;
					}
					continue;
				}
				uint32_t w = s->to;
				if ((s->kind != S_CALL && s->kind != S_VALUE) || w == UINT32_MAX ||
				    fr[w] != UINT32_MAX || threads_index(p, g->f[w].fn))
					continue;
				fr[w] = v;
				q[qt++] = w;
			}
		}
	}
	char pa[CALLS_PATH_TEXT], pb[CALLS_PATH_TEXT], la[64], lb[64];
	for (uint32_t c = 0; c < ncs; c++) {
		struct tstat *S = &ts[c];
		struct decl *d = S->d;
		if (!(S->progs & (S->progs - 1)) || S->kind == 2 || (d->mod && d->mod->std))
			continue;
		uint32_t a = 0, b;
		while (!(S->progs >> a & 1))
			a++;
		b = a + 1;
		while (!(S->progs >> b & 1))
			b++;
		prog_path(g, from + (size_t)a * (g->n + 1), S->first[a], pa, sizeof pa);
		prog_path(g, from + (size_t)b * (g->n + 1), S->first[b], pb, sizeof pb);
		prog_label(p, a, la, sizeof la);
		prog_label(p, b, lb, sizeof lb);
		if (S->kind == 0) {
			error_at(S->sp[b], "static var '%s' is touched by two programs, %s (%s) and %s (%s); "
				 "each thread runs a program of its own, so a static belongs to one of them: "
				 "what two programs share crosses through qput and qget (docs/stdlib.md)",
				 d->name, la, pa, lb, pb);
		} else {
			char ty[96];
			type_str(d->ty, ty, sizeof ty);
			error_at(S->sp[b], "'%s' (%s) is reached by two programs, %s (%s) and %s (%s); "
				 "Atomic and Critical serve a signal handler and its program, not two threads: "
				 "what two programs share crosses through qput and qget (docs/stdlib.md)",
				 d->name, ty, la, pa, lb, pb);
		}
		g->errors++;
	}
}

int calls_check(struct program *p)
{
	struct cg g = {.p = p};
	p->rfrom = NULL;
	p->nrfrom = 0;
	build(&g);
	check_isrs(&g);
	check_recursion(&g);
	check_chains(&g);
	check_attrs(&g);
	if (!g.errors)
		check_levels(&g);
	p->cstatics = NULL;
	p->ncstatics = 0;
	if (p->ncores)
		check_cores(&g);
	if (p->nthreads)
		check_thread_progs(&g);
	arena_free(&g.a);
	return g.errors;
}
