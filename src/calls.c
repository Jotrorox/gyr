/* The front end's call graph: ISR safety and recursion; the rules are
 * docs/calls.md.
 *
 * One walk over every function body records its sites: the functions it
 * calls (or names as values), the statics an ISR may not touch, and the
 * calls the front end cannot follow (through a function value, through a
 * trait bound). Two checks then run over that graph without recursing:
 * a breadth-first walk from each ISR (§2), and Tarjan's components over
 * the functions the runtime entry points reach (§3), both with explicit
 * stacks in the pass's arena. */

#include "calls.h"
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
};

struct site {
	uint8_t kind;
	uint32_t to;          /* S_CALL, S_VALUE: function index or UINT32_MAX */
	struct decl *d;       /* S_CALL, S_VALUE: the function; S_STATIC: the static */
	const char *name;     /* S_BOUND: the method */
	struct decl *bound;   /* S_BOUND: the generic parameter */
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
};

struct cg {
	struct program *p;
	arena a;
	struct cfn *f;
	uint32_t n;
	struct node **keys;   /* open addressing: fn node -> index */
	uint32_t *vals, mask;
	int errors;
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

static void add_fn_site(struct cg *g, struct cfn *F, int kind, struct decl *d, span sp)
{
	struct site s = {.kind = (uint8_t)kind, .d = d, .sp = sp};
	s.to = index_of(g, d->node);
	add_site(g, F, s);
}

/* The function x.name() calls, as the checker found it (find_method). */
static struct decl *method_decl(struct cfn *F, struct type *t, const char *name)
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

static void walk(struct cg *g, struct cfn *F, struct node *x, int depth);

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
	struct node *callee = unparen(x->a), *base = callee;
	if (base && base->kind == N_INST)
		base = unparen(base->a);
	struct decl *d = base && (base->kind == N_IDENT || base->kind == N_MEMBER)
		? real(base->decl) : NULL;
	if (d && d->kind == DK_FN && d->node) {
		add_fn_site(g, F, S_CALL, d, x->sp);
	} else if (d && (d->kind == DK_LOCAL || d->kind == DK_PARAM || d->kind == DK_STATIC ||
			 d->kind == DK_CONST)) {
		struct type *t = strip(d->ty);
		if (t && t->kind == TY_FN)
			add_site(g, F, (struct site){.kind = S_INDIRECT, .sp = x->sp});
		walk(g, F, callee, depth + 1);
	} else if (!d && base && base->kind == N_MEMBER) {
		/* recv.m(...): a method of the receiver's type, a method through
		 * a trait bound, or a built-in method (none of the graph's). */
		struct type *t = strip(base->a ? base->a->ty : NULL);
		struct decl *md = t ? method_decl(F, t, base->name) : NULL;
		if (md)
			add_fn_site(g, F, S_CALL, md, x->sp);
		else if (t && t->kind == TY_GENERIC)
			add_site(g, F, (struct site){.kind = S_BOUND, .name = base->name,
						     .bound = t->decl, .sp = x->sp});
		walk(g, F, base->a, depth + 1);
	} else if (!d) {
		walk(g, F, callee, depth + 1);
	}
	walk(g, F, x->b, depth + 1);  /* a trailing block */
	for (uint32_t i = 0; i < x->n; i++)
		walk(g, F, x->list[i], depth + 1);
}

/* Bounded by the AST, which the parser bounds (MAX_DEPTH). */
static void walk(struct cg *g, struct cfn *F, struct node *x, int depth)
{
	if (!x || depth > 1000)
		return;
	switch (x->kind) {
	case N_UNARY:
		if (x->op == TOK_KW_COMPTIME)
			return;  /* run by the compiler, not by the program */
		break;
	case N_BINDING:
		if (x->op == TOK_KW_CONST || x->op == TOK_KW_STATIC)
			return;  /* a constant initialiser */
		break;
	case N_CALL:
		walk_call(g, F, x, depth);
		return;
	case N_IDENT: case N_MEMBER: {
		struct decl *d = real(x->decl);
		if (d && d->kind == DK_FN && d->node) {
			add_fn_site(g, F, S_VALUE, d, x->sp);
			return;
		}
		if (shared_static(d)) {
			add_site(g, F, (struct site){.kind = S_STATIC, .d = d, .sp = x->sp});
			return;
		}
		if (d)
			return;  /* a module item: nothing below it is evaluated */
		break;
	}
	case N_TY_ARRAY: case N_TY_REF: case N_TY_OPT: case N_TY_TUPLE: case N_TY_FN:
	case N_TY_BITS: case N_TY_SHARED: case N_TY_VARMODE:
		return;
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
				if (x->kind == N_FN)
					add_fn(g, x, m);
				else if (x->kind == N_TRAIT)
					for (uint32_t t = 0; t < x->n; t++)
						if (x->list[t]->kind == N_FN)
							add_fn(g, x->list[t], m);
			}
		}
	}
}

static void build(struct cg *g)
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
	if (attr(F->fn, ATTR_ISR) || attr(F->fn, ATTR_THREAD) || attr(F->fn, ATTR_TRAP))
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
			 "tells mote stack how deep it goes", cycle_text(g, members[k], text, sizeof text));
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

/* ---- the pass --------------------------------------------------------------- */

int calls_check(struct program *p)
{
	struct cg g = {.p = p};
	build(&g);
	check_isrs(&g);
	check_recursion(&g);
	arena_free(&g.a);
	return g.errors;
}
