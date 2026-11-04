/* The worst-case stack and cycle analysis behind mote stack and mote
 * timing. The specification is docs/stack.md.
 *
 * The parts of the image are the nodes of a call graph (calls from the
 * records, tail transfers from the decoded code), split into strongly
 * connected components by an iterative Tarjan walk; both analyses go
 * through the components callees first. The timing of one part works on
 * its decoded instructions: natural loops from a depth-first walk,
 * summarised innermost first by a longest and a shortest path over the
 * loop body, then the same over the whole part. Every walk uses explicit
 * stacks or queues (AGENTS.md: no recursion deeper than the AST); every
 * table lives in the image's arena or in a scratch arena freed at the
 * end. */

#include "stack.h"

#include "ast.h"
#include "diag.h"
#include "ir.h"
#include "manifest.h"
#include "resolve.h"
#include "sim_avr.h"
#include "types_impl.h"

#include <assert.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define TN_RET UINT32_MAX         /* the successor "leaves the part by a return" */

/* ---- saturating cycle arithmetic ------------------------------------------- */

static uint64_t sat_add(uint64_t a, uint64_t b)
{
	if (a == STACK_INF || b == STACK_INF || a > STACK_INF - b)
		return STACK_INF;
	return a + b;
}

static uint64_t sat_mul(uint64_t n, uint64_t x)
{
	if (n == 0)
		return 0;
	if (x == STACK_INF || x > STACK_INF / n)
		return STACK_INF;
	return n * x;
}

/* ---- the decoded parts ----------------------------------------------------- */

struct tins {
	uint32_t addr;
	struct avr_insn in;
	uint8_t n;                /* successors */
	uint32_t to[2];           /* instruction index, or TN_RET */
	uint64_t lo[2], hi[2];    /* the cycles of that way through it */
};

struct tpart {
	struct tins *ins;
	uint32_t n;
	uint32_t *at;             /* (addr - fn->addr) / 2 -> index, UINT32_MAX inside a word */
};

struct ctx {
	struct avr_image *img;
	struct stack_info *si;
	arena *a;                 /* the image's arena: results */
	arena *t;                 /* scratch */
	struct tpart *tp;
	uint32_t *part_at;        /* flash word -> the part starting there, UINT32_MAX */
	uint32_t *comp_start;     /* component k: members comp_list[comp_start[k] .. comp_start[k+1]) */
	uint32_t *comp_list;
	uint32_t ncomp;
};

static const struct stack_part *P(const struct ctx *c, uint32_t i)
{
	return &c->si->p[i];
}

static uint32_t part_starting(const struct ctx *c, uint32_t addr)
{
	if (addr & 1 || addr >= c->img->flash_size)
		return UINT32_MAX;
	return c->part_at[addr / 2];
}

static void decode_part(struct ctx *c, uint32_t f)
{
	const struct avr_fn *fn = &c->img->fns[f];
	struct tpart *tp = &c->tp[f];
	uint32_t words = fn->size / 2;
	tp->ins = arena_alloc(c->t, (words + 1) * sizeof *tp->ins);
	tp->at = arena_alloc(c->t, (words + 1) * sizeof *tp->at);
	for (uint32_t k = 0; k <= words; k++)
		tp->at[k] = UINT32_MAX;
	const uint8_t *b = c->img->flash;
	for (uint32_t a = fn->addr; a < fn->addr + fn->size;) {
		uint16_t w0 = (uint16_t)(b[a] | b[a + 1] << 8);
		uint16_t w1 = a + 3 < c->img->flash_size ? (uint16_t)(b[a + 2] | b[a + 3] << 8) : 0;
		struct tins *t = &tp->ins[tp->n];
		t->addr = a;
		avr_decode(w0, w1, &t->in);
		tp->at[(a - fn->addr) / 2] = tp->n++;
		a += 2u * t->in.words;
	}
}

/* The byte address a relative jump of t lands on. */
static uint32_t rel_target(const struct ctx *c, const struct tins *t)
{
	int32_t w = (int32_t)(t->addr / 2) + 1 + t->in.rel;
	uint32_t words = c->img->m->flash.size / 2;
	return 2u * ((uint32_t)(w + (int32_t)words) % words);
}

/* The part a tail transfer of instruction t of part f goes to (an rjmp
 * out of the part, or running off its end), or UINT32_MAX. */
static uint32_t tail_of(const struct ctx *c, uint32_t f, const struct tins *t)
{
	const struct avr_fn *fn = &c->img->fns[f];
	uint32_t end = fn->addr + fn->size, next = t->addr + 2u * t->in.words;
	if (t->in.op == AVR_RJMP) {
		uint32_t to = rel_target(c, t);
		return to >= fn->addr && to < end ? UINT32_MAX : part_starting(c, to);
	}
	if (next != end)
		return UINT32_MAX;
	switch (t->in.op) {
	case AVR_RET: case AVR_RETI: case AVR_BREAK: case AVR_IJMP:
		return UINT32_MAX;
	default:
		return part_starting(c, end);
	}
}

/* ---- the call graph and its components ------------------------------------- */

static void components(struct ctx *c)
{
	struct avr_image *img = c->img;
	uint32_t n = img->nfns;
	/* Edges: calls, then tail transfers. */
	uint32_t *start = arena_alloc(c->t, (n + 1) * sizeof *start), ne = 0;
	for (uint32_t f = 0; f < n; f++) {
		start[f] = ne;
		ne += img->fns[f].ncalls;
		for (uint32_t i = 0; i < c->tp[f].n; i++)
			ne += tail_of(c, f, &c->tp[f].ins[i]) != UINT32_MAX;
	}
	start[n] = ne;
	uint32_t *adj = arena_alloc(c->t, (ne + 1) * sizeof *adj);
	for (uint32_t f = 0, k = 0; f < n; f++) {
		for (uint32_t i = 0; i < img->fns[f].ncalls; i++)
			adj[k++] = img->fns[f].calls[i].fn;
		for (uint32_t i = 0; i < c->tp[f].n; i++) {
			uint32_t g = tail_of(c, f, &c->tp[f].ins[i]);
			if (g != UINT32_MAX)
				adj[k++] = g;
		}
	}
	/* Tarjan, iteratively: components complete callees first. */
	uint32_t *idx = arena_alloc(c->t, (n + 1) * sizeof *idx);
	uint32_t *low = arena_alloc(c->t, (n + 1) * sizeof *low);
	uint32_t *pos = arena_alloc(c->t, (n + 1) * sizeof *pos);
	uint8_t *on = arena_alloc(c->t, n + 1);
	uint32_t *stk = arena_alloc(c->t, (n + 1) * sizeof *stk), nstk = 0;
	uint32_t *dfs = arena_alloc(c->t, (n + 1) * sizeof *dfs), ndfs = 0;
	uint32_t counter = 1, nlist = 0;
	c->comp_start = arena_alloc(c->t, (n + 2) * sizeof *c->comp_start);
	c->comp_list = arena_alloc(c->t, (n + 1) * sizeof *c->comp_list);
	for (uint32_t r = 0; r < n; r++) {
		if (idx[r])
			continue;
		idx[r] = low[r] = counter++;
		pos[r] = start[r];
		stk[nstk++] = r;
		on[r] = 1;
		dfs[ndfs++] = r;
		while (ndfs) {
			uint32_t v = dfs[ndfs - 1];
			if (pos[v] < start[v + 1]) {
				uint32_t w = adj[pos[v]++];
				if (!idx[w]) {
					idx[w] = low[w] = counter++;
					pos[w] = start[w];
					stk[nstk++] = w;
					on[w] = 1;
					dfs[ndfs++] = w;
				} else if (on[w] && idx[w] < low[v]) {
					low[v] = idx[w];
				}
				continue;
			}
			ndfs--;
			if (ndfs && low[v] < low[dfs[ndfs - 1]])
				low[dfs[ndfs - 1]] = low[v];
			if (low[v] != idx[v])
				continue;
			c->comp_start[c->ncomp] = nlist;
			uint32_t w;
			do {
				w = stk[--nstk];
				on[w] = 0;
				c->si->p[w].comp = c->ncomp;
				c->comp_list[nlist++] = w;
			} while (w != v);
			c->ncomp++;
		}
	}
	c->comp_start[c->ncomp] = nlist;
	/* Recursive: more than one part, or a part that reaches itself. */
	for (uint32_t k = 0; k < c->ncomp; k++) {
		uint32_t s = c->comp_start[k], e = c->comp_start[k + 1];
		int rec = e - s > 1;
		for (uint32_t i = start[c->comp_list[s]]; !rec && i < start[c->comp_list[s] + 1]; i++)
			rec = adj[i] == c->comp_list[s];
		for (uint32_t m = s; m < e; m++)
			c->si->p[c->comp_list[m]].recursive = (uint8_t)rec;
	}
}

/* ---- attributes -------------------------------------------------------------- */

static struct node *attr_of(const struct node *fn, int kind)
{
	for (uint32_t i = 0; fn && fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == kind + 1)
			return fn->attrs->list[i];
	return NULL;
}

static struct node *named_arg(const struct node *at, const char *name)
{
	for (uint32_t i = 0; at && i < at->n; i++)
		if (at->list[i]->kind == N_NAMED_ARG && !strcmp(at->list[i]->name, name))
			return at->list[i]->a;
	return NULL;
}

static struct node *unparen_(struct node *x)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	return x;
}

/* #[recursive(max_depth = N)]: N, or 0. */
static uint32_t max_depth_of(const struct avr_fn *fn)
{
	if (!fn->ir)
		return 0;
	struct node *v = unparen_(named_arg(attr_of(fn->ir->fn, ATTR_RECURSIVE), "max_depth"));
	uint64_t n;
	if (!v || v->kind != N_INT || int_literal(v, &n) != 0)
		return 0;
	return n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}

/* #[isr(V, budget = …)]: the budget in cycles, -1 when none, -2 when
 * the expression is not a constant number of cycles or a duration. */
static int64_t budget_of(const struct avr_image *img, const struct avr_fn *fn, span *sp)
{
	struct node *at = fn->ir ? attr_of(fn->ir->fn, ATTR_ISR) : NULL;
	struct node *v = unparen_(named_arg(at, "budget"));
	if (!v)
		return -1;
	*sp = v->sp;
	static const struct {
		const char *unit;
		uint64_t per_s;   /* units in a second; 0: cycles */
	} units[] = {{"cycles", 0}, {"ns", 1000000000ull}, {"us", 1000000ull}, {"ms", 1000ull},
		     {"s", 1}};
	struct node *m = v->kind == N_CALL && v->n == 0 ? v->a : NULL;
	struct node *num = m && m->kind == N_MEMBER ? unparen_(m->a) : NULL;
	uint64_t n;
	if (!num || num->kind != N_INT || int_literal(num, &n) != 0)
		return -2;
	for (size_t k = 0; k < sizeof units / sizeof *units; k++) {
		if (strcmp(units[k].unit, m->name))
			continue;
		if (!units[k].per_s)
			return n > INT64_MAX ? INT64_MAX : (int64_t)n;
		/* n units at clock_hz, rounded down, without overflowing. */
		uint64_t hz = img->m->clock_hz, s = n / units[k].per_s, r = n % units[k].per_s;
		uint64_t c = sat_add(sat_mul(s, hz), sat_mul(r, hz) == STACK_INF ? STACK_INF
								 : r * hz / units[k].per_s);
		return c > INT64_MAX ? INT64_MAX : (int64_t)c;
	}
	return -2;
}

/* ---- mote stack (docs/stack.md §3) -------------------------------------------- */

/* "a calls b, which calls a": a cycle through f inside its component. */
static void cycle_text(struct ctx *c, uint32_t f, char *buf, size_t size)
{
	struct avr_image *img = c->img;
	uint32_t n = img->nfns, comp = P(c, f)->comp;
	uint32_t *prev = arena_alloc(c->t, (n + 1) * sizeof *prev);
	uint32_t *q = arena_alloc(c->t, (n + 1) * sizeof *q), qh = 0, qt = 0;
	for (uint32_t i = 0; i < n; i++)
		prev[i] = UINT32_MAX;
	q[qt++] = f;
	uint32_t last = UINT32_MAX;
	while (qh < qt && last == UINT32_MAX) {
		uint32_t v = q[qh++];
		for (uint32_t k = 0; k < img->fns[v].ncalls; k++) {
			uint32_t w = img->fns[v].calls[k].fn;
			if (P(c, w)->comp != comp)
				continue;
			if (w == f) {
				last = v;
				break;
			}
			if (prev[w] == UINT32_MAX) {
				prev[w] = v;
				q[qt++] = w;
			}
		}
	}
	/* The path f -> … -> last -> f, collected backwards. */
	uint32_t *path = arena_alloc(c->t, (n + 2) * sizeof *path), np = 0;
	for (uint32_t v = last; v != f && v != UINT32_MAX && np < n; v = prev[v])
		path[np++] = v;
	size_t len = (size_t)snprintf(buf, size, "%s calls ", img->fns[f].name);
	for (uint32_t k = np; k-- > 0 && len < size;)
		len += (size_t)snprintf(buf + len, size - len, "%s, which calls ", img->fns[path[k]].name);
	if (len < size)
		snprintf(buf + len, size - len, "%s", img->fns[f].name);
}

static int stack_depths(struct ctx *c)
{
	struct avr_image *img = c->img;
	int errors = 0;
	for (uint32_t k = 0; k < c->ncomp; k++) {
		uint32_t s = c->comp_start[k], e = c->comp_start[k + 1];
		uint32_t f0 = c->comp_list[s];
		if (!P(c, f0)->recursive) {
			const struct avr_fn *fn = &img->fns[f0];
			struct stack_part *p = &c->si->p[f0];
			uint64_t most = p->maxargs;
			p->deep = -1;
			for (uint32_t i = 0; i < fn->ncalls; i++) {
				uint64_t d = sat_add(fn->calls[i].args, P(c, fn->calls[i].fn)->depth);
				if (d > most) {
					most = d;
					p->deep = (int32_t)i;
				}
			}
			p->depth = sat_add(p->frame, most);
			/* A tail transfer runs the part there on this frame (a trap
			 * stub's rjmp to __trap, which calls the #[trap] hook). */
			for (uint32_t i = 0; i < c->tp[f0].n; i++) {
				uint32_t g = tail_of(c, f0, &c->tp[f0].ins[i]);
				if (g != UINT32_MAX && g != f0 && P(c, g)->comp != k &&
				    sat_add(p->frame, P(c, g)->depth) > p->depth)
					p->depth = sat_add(p->frame, P(c, g)->depth);
			}
			continue;
		}
		uint64_t sum = 0, out = 0;
		int32_t deep = -1;
		uint32_t deep_from = f0;
		for (uint32_t m = s; m < e; m++) {
			uint32_t g = c->comp_list[m];
			const struct avr_fn *fn = &img->fns[g];
			struct stack_part *p = &c->si->p[g];
			p->max_depth = max_depth_of(fn);
			if (!p->max_depth) {
				char text[512];
				cycle_text(c, g, text, sizeof text);
				span sp = fn->ir ? fn->ir->sp : (span){0, 0, 0};
				if (fn->ir)
					error_at(sp, "recursion without a bound: %s; #[recursive(max_depth = N)] tells "
						 "mote stack how deep it goes", text);
				else
					error_plain("recursion without a bound: %s", text);
				errors++;
			}
			sum = sat_add(sum, sat_mul(p->max_depth ? p->max_depth : 1, p->frame + p->maxargs));
			for (uint32_t i = 0; i < fn->ncalls; i++) {
				uint32_t h = fn->calls[i].fn;
				if (P(c, h)->comp == k)
					continue;
				uint64_t d = sat_add(fn->calls[i].args, P(c, h)->depth);
				if (d > out) {
					out = d;
					deep = (int32_t)i;
					deep_from = g;
				}
			}
		}
		for (uint32_t m = s; m < e; m++) {
			struct stack_part *p = &c->si->p[c->comp_list[m]];
			p->depth = sat_add(sum, out);
			p->deep = c->comp_list[m] == deep_from ? deep : -1;
		}
	}
	return errors;
}

/* The interrupt entries: the parts the vectors jump to (other than the
 * startup), when the program binds a vector and so runs with I set. */
static void interrupt_entries(struct ctx *c)
{
	struct avr_image *img = c->img;
	struct stack_info *si = c->si;
	int any = 0;
	for (uint32_t f = 0; f < img->nfns; f++)
		any |= img->fns[f].kind == AVRF_ISR;
	si->entries = arena_alloc(c->a, (img->m->nvectors + 1) * sizeof *si->entries);
	si->entry_vector = arena_alloc(c->a, (img->m->nvectors + 1) * sizeof *si->entry_vector);
	if (!any || !img->nfns || img->fns[0].kind != AVRF_VECTORS)
		return;
	const struct tpart *vt = &c->tp[0];
	for (uint32_t v = 1; v < vt->n && v < img->m->nvectors; v++) {
		const struct tins *t = &vt->ins[v];
		if (t->in.op != AVR_RJMP)
			continue;
		uint32_t g = part_starting(c, rel_target(c, t));
		if (g == UINT32_MAX || g == 0 || img->fns[g].kind == AVRF_INIT)
			continue;
		int seen = 0;
		for (uint32_t k = 0; k < si->nentries; k++)
			seen |= si->entries[k] == g;
		if (seen)
			continue;
		si->entry_vector[si->nentries] = (int)v;
		si->entries[si->nentries++] = g;
	}
}

/* The deepest depth of each part's body over every way it is reached
 * (docs/stack.md §3, for the side table), callers first. */
static void body_depths(struct ctx *c)
{
	struct avr_image *img = c->img;
	struct stack_info *si = c->si;
	uint32_t n = img->nfns;
	int64_t *at = arena_alloc(c->t, (n + 1) * sizeof *at);
	int64_t *atmin = arena_alloc(c->t, (n + 1) * sizeof *atmin);
	uint8_t *ns = arena_alloc(c->t, n + 1);
	for (uint32_t f = 0; f < n; f++) {
		at[f] = atmin[f] = -1;
		si->p[f].body = STACK_NONE;
	}
	at[si->main_fn] = atmin[si->main_fn] = 0;
	/* Does main reach a recursive component? (Components complete
	 * callees first, so walk them backwards: callers first.) */
	uint8_t *reach = arena_alloc(c->t, n + 1);
	reach[si->main_fn] = 1;
	for (uint32_t k = c->ncomp; k-- > 0;)
		for (uint32_t m = c->comp_start[k]; m < c->comp_start[k + 1]; m++) {
			uint32_t f = c->comp_list[m];
			if (!reach[f])
				continue;
			si->cyclic |= P(c, f)->recursive;
			for (uint32_t i = 0; i < img->fns[f].ncalls; i++)
				reach[img->fns[f].calls[i].fn] = 1;
			for (uint32_t m2 = c->comp_start[k]; m2 < c->comp_start[k + 1]; m2++)
				reach[c->comp_list[m2]] = 1;
		}
	for (uint32_t k = 0; k < si->nentries; k++) {
		uint32_t g = si->entries[k];
		at[g] = atmin[g] = (int64_t)(si->main_depth == STACK_INF ? 0 : si->main_depth);
		if (si->cyclic)
			ns[g] = 1;
	}
	for (uint32_t k = c->ncomp; k-- > 0;) {
		uint32_t s = c->comp_start[k], e = c->comp_start[k + 1];
		int rec = P(c, c->comp_list[s])->recursive, any = 0;
		for (uint32_t m = s; m < e; m++)
			any |= at[c->comp_list[m]] >= 0 || ns[c->comp_list[m]];
		if (!any)
			continue;
		for (uint32_t m = s; m < e; m++) {
			uint32_t f = c->comp_list[m];
			const struct avr_fn *fn = &img->fns[f];
			si->p[f].reached = 1;
			if (rec)
				ns[f] = 1;
			if (!ns[f] && at[f] >= 0) {
				si->p[f].body = at[f] + si->p[f].frame;
				si->p[f].fixed = atmin[f] == at[f];
			}
			for (uint32_t i = 0; i < fn->ncalls; i++) {
				uint32_t g = fn->calls[i].fn;
				if (ns[f]) {
					ns[g] = 1;
					continue;
				}
				int64_t d = si->p[f].body + (int64_t)fn->calls[i].args;
				int64_t dmin = si->p[f].fixed ? d : -2;   /* not fixed: never equal */
				if (d > at[g])
					at[g] = d;
				if (atmin[g] == -1 || dmin < atmin[g])
					atmin[g] = dmin;
			}
		}
	}
}

/* ---- mote timing (docs/stack.md §4) ---------------------------------------------- */

struct tloop {
	uint32_t h;               /* head instruction */
	uint32_t *body;           /* instructions, h first */
	uint32_t nbody;
	/* The summary: leaving through each way out. */
	uint32_t *ex_to;
	uint64_t *ex_lo, *ex_hi;
	uint32_t nex;
	/* For the report. */
	uint64_t pass_lo, pass_hi;
	int64_t passes;           /* B, or -1 */
	uint8_t kind;             /* 0 counted, 1 at most, 2 unknown */
	uint32_t ir_head;         /* the record's head block, or UINT32_MAX */
};

struct ttime {
	uint64_t best, worst;
	int returns;
	const char *why;
	uint32_t why_at;          /* address of the reason, to pick the first */
	struct tloop *loops;
	uint32_t nloops;
};

static void reason(struct ctx *c, struct ttime *r, uint32_t at, const char *fmt, ...)
	DIAG_PRINTF(4, 5);

static void reason(struct ctx *c, struct ttime *r, uint32_t at, const char *fmt, ...)
{
	if (r->why && r->why_at <= at)
		return;
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	r->why = arena_strndup(c->a, buf, strlen(buf));
	r->why_at = at;
}

/* The edges of part f's instructions, with the callees' cycles. */
static void edges(struct ctx *c, uint32_t f, struct ttime *r)
{
	const struct avr_fn *fn = &c->img->fns[f];
	struct tpart *tp = &c->tp[f];
	uint32_t end = fn->addr + fn->size;
	for (uint32_t i = 0; i < tp->n; i++) {
		struct tins *t = &tp->ins[i];
		uint32_t next = t->addr + 2u * t->in.words;
		uint64_t cyc = avr_cycles(&t->in, 0, 0);
		uint32_t dest[2];
		uint64_t lo[2], hi[2];
		int nd = 0, ret = 0;
		switch (t->in.op) {
		case AVR_BRBS: case AVR_BRBC:
			dest[0] = next, lo[0] = hi[0] = cyc;
			dest[1] = rel_target(c, t), lo[1] = hi[1] = avr_cycles(&t->in, 1, 0);
			nd = 2;
			break;
		case AVR_SBRC: case AVR_SBRS: case AVR_SBIC: case AVR_SBIS: case AVR_CPSE: {
			uint32_t k = tp->at[(next - fn->addr) / 2];
			unsigned w = next < end && k != UINT32_MAX ? tp->ins[k].in.words : 1;
			dest[0] = next, lo[0] = hi[0] = cyc;
			dest[1] = next + 2u * w, lo[1] = hi[1] = avr_cycles(&t->in, 0, w);
			nd = 2;
			break;
		}
		case AVR_RJMP:
			dest[0] = rel_target(c, t), lo[0] = hi[0] = cyc;
			nd = 1;
			break;
		case AVR_RCALL: {
			uint32_t to = rel_target(c, t), g = part_starting(c, to);
			if (g == UINT32_MAX) {
				reason(c, r, t->addr, "a call at 0x%04" PRIx32 " to 0x%04" PRIx32 ", which "
				       "starts no function", t->addr, to);
				dest[0] = next, lo[0] = cyc, hi[0] = STACK_INF;
				nd = 1;
			} else if (P(c, g)->comp == P(c, f)->comp) {
				reason(c, r, t->addr, "recursive");
				dest[0] = next, lo[0] = cyc, hi[0] = STACK_INF;
				nd = 1;
			} else if (P(c, g)->status != STS_NORETURN) {
				if (P(c, g)->worst == STACK_INF)
					reason(c, r, t->addr, "calls %s, which is unbounded", c->img->fns[g].name);
				dest[0] = next;
				lo[0] = sat_add(cyc, P(c, g)->best);
				hi[0] = sat_add(cyc, P(c, g)->worst);
				nd = 1;
			}
			break;
		}
		case AVR_RET: case AVR_RETI:
			ret = 1;
			break;
		case AVR_BREAK:
			break;
		case AVR_IJMP: case AVR_ICALL: case AVR_JMP: case AVR_CALL: case AVR_EIJMP:
		case AVR_EICALL: case AVR_UNDEF:
			reason(c, r, t->addr, "%s at 0x%04" PRIx32 ", which the analysis cannot follow",
			       t->in.op == AVR_UNDEF ? "an undefined word" : avr_op_name(t->in.op), t->addr);
			dest[0] = next, lo[0] = cyc, hi[0] = STACK_INF;
			nd = 1;
			break;
		default:
			dest[0] = next, lo[0] = hi[0] = cyc;
			nd = 1;
			break;
		}
		t->n = 0;
		if (ret) {
			t->to[0] = TN_RET;
			t->lo[0] = t->hi[0] = cyc;
			t->n = 1;
			continue;
		}
		for (int k = 0; k < nd; k++) {
			uint32_t to = dest[k];
			if (to >= fn->addr && to < end) {
				uint32_t idx = tp->at[(to - fn->addr) / 2];
				if (idx == UINT32_MAX) {
					reason(c, r, t->addr, "a jump at 0x%04" PRIx32 " into the middle of an "
					       "instruction", t->addr);
					continue;
				}
				t->to[t->n] = idx, t->lo[t->n] = lo[k], t->hi[t->n] = hi[k];
				t->n++;
				continue;
			}
			/* A tail transfer: the part there runs and returns for us. */
			uint32_t g = part_starting(c, to);
			if (g == UINT32_MAX) {
				reason(c, r, t->addr, "a jump at 0x%04" PRIx32 " to 0x%04" PRIx32 ", which starts "
				       "no function", t->addr, to);
				t->to[t->n] = TN_RET, t->lo[t->n] = lo[k], t->hi[t->n] = STACK_INF;
				t->n++;
			} else if (P(c, g)->comp == P(c, f)->comp) {
				reason(c, r, t->addr, "recursive");
				t->to[t->n] = TN_RET, t->lo[t->n] = lo[k], t->hi[t->n] = STACK_INF;
				t->n++;
			} else if (P(c, g)->status != STS_NORETURN) {
				if (P(c, g)->worst == STACK_INF)
					reason(c, r, t->addr, "goes on in %s, which is unbounded", c->img->fns[g].name);
				t->to[t->n] = TN_RET;
				t->lo[t->n] = sat_add(lo[k], P(c, g)->best);
				t->hi[t->n] = sat_add(hi[k], P(c, g)->worst);
				t->n++;
			}
		}
	}
}

/* How often the back edges of the loop with head address `head` are
 * taken, from the records (docs/stack.md §4): *kind 0 counted, 1 at
 * most, 2 unknown. Also returns, through test_lo and test_hi (a byte
 * range) the instructions that may leave a counted loop. */
static int64_t loop_count(const struct avr_fn *fn, uint32_t head, uint8_t *kind, uint32_t *test_lo,
			  uint32_t *test_hi, uint32_t *ir_head)
{
	int64_t b = -1;
	int found = 0, bounded = 0, differ = 0, unknown = 0;
	*ir_head = UINT32_MAX;
	*test_lo = *test_hi = 0;
	for (uint32_t k = 0; k < fn->nloops; k++) {
		const struct avr_loop *l = &fn->loops[k];
		if (l->start != head)
			continue;
		if (l->trips < 0) {
			unknown = 1;
			found = 1;
			if (l->ir_head != UINT32_MAX)
				*ir_head = l->ir_head;
			continue;
		}
		int64_t bk = l->ir_head == UINT32_MAX ? (l->trips > 0 ? l->trips - 1 : 0) : l->trips;
		if (found && !unknown && bk != b)
			differ = 1;
		if (bk > b)
			b = bk;
		bounded |= l->bound;
		if (l->ir_head != UINT32_MAX) {
			*ir_head = l->ir_head;
			for (uint32_t i = 0; i < fn->nblocks; i++)
				if (fn->blocks[i].ir == l->ir_head) {
					*test_lo = fn->blocks[i].start;
					*test_hi = fn->blocks[i].end;
				}
		} else if (!found || *test_hi == 0) {
			*test_lo = l->end >= 2 ? l->end - 2 : 0;   /* the backward branch (one word) */
			*test_hi = l->end;
		}
		found = 1;
	}
	if (!found || unknown) {
		*kind = 2;
		return -1;
	}
	*kind = (uint8_t)(bounded || differ);
	return b;
}

/* Longest and shortest paths over one region: a loop's body (head h) or
 * the whole part (h = UINT32_MAX, entry 0). Inner loops are items
 * through their summaries. Fills the loop's summary, or for the whole
 * part its best and worst; returns -1 when the region still has a cycle. */
struct region {
	uint32_t *nodes;
	uint32_t n;
	uint32_t h;               /* the loop head, or UINT32_MAX */
	uint32_t entry;
};

struct dp {
	uint32_t n;               /* instructions */
	int32_t *owner;           /* the outermost summarised loop holding an instruction, -1 */
	struct tloop *loops;
	uint32_t *inreg;          /* region stamp per instruction */
	uint32_t stamp;
	uint64_t *dlo, *dhi;
	uint8_t *reached;
	uint32_t *indeg;
	uint32_t *queue;
	/* Ways out of the current region, by target (n: TN_RET). */
	uint64_t *xlo, *xhi;
	uint32_t *xstamp;
	uint32_t *xlist;
	uint32_t nx;
	uint8_t x_from_test;      /* every way out leaves from the count's test */
	uint64_t it_lo, it_hi;
	int it_any;
};

static uint32_t item_of(const struct dp *d, uint32_t i)
{
	return d->owner[i] < 0 ? i : d->loops[d->owner[i]].h;
}

/* Calls fn(d, item, to, lo, hi, from) for each way out of item. */
struct way {
	uint32_t to;
	uint64_t lo, hi;
	uint32_t from;            /* the instruction it leaves from, UINT32_MAX from a summary */
};

static uint32_t ways_of(const struct dp *d, const struct tpart *tp, uint32_t item, struct way *w,
			uint32_t cap)
{
	uint32_t n = 0;
	if (d->owner[item] < 0) {
		const struct tins *t = &tp->ins[item];
		for (uint32_t k = 0; k < t->n && n < cap; k++)
			w[n++] = (struct way){t->to[k], t->lo[k], t->hi[k], item};
		return n;
	}
	const struct tloop *l = &d->loops[d->owner[item]];
	for (uint32_t k = 0; k < l->nex && n < cap; k++)
		w[n++] = (struct way){l->ex_to[k], l->ex_lo[k], l->ex_hi[k], UINT32_MAX};
	return n;
}

static int region_dp(struct dp *d, const struct tpart *tp, const struct region *rg,
		     uint32_t test_lo, uint32_t test_hi, arena *t)
{
	d->stamp++;
	for (uint32_t k = 0; k < rg->n; k++)
		d->inreg[rg->nodes[k]] = d->stamp;
	d->nx = 0;
	d->x_from_test = 1;
	d->it_any = 0;
	d->it_lo = STACK_INF;
	d->it_hi = 0;
	uint32_t cap = 2;
	for (uint32_t k = 0; k < rg->n; k++)
		if (d->owner[rg->nodes[k]] >= 0 && d->loops[d->owner[rg->nodes[k]]].nex + 2 > cap)
			cap = d->loops[d->owner[rg->nodes[k]]].nex + 2;
	struct way *w = arena_alloc(t, cap * sizeof *w);
	/* Reachable items from the entry, then in-degrees (back edges to the
	 * head left out). */
	uint32_t qh = 0, qt = 0;
	for (uint32_t k = 0; k < rg->n; k++) {
		uint32_t i = rg->nodes[k];
		d->reached[i] = 0;
		d->indeg[i] = 0;
		d->dlo[i] = STACK_INF;
		d->dhi[i] = 0;
	}
	d->reached[rg->entry] = 1;
	d->queue[qt++] = rg->entry;
	while (qh < qt) {
		uint32_t it = d->queue[qh++];
		uint32_t nw = ways_of(d, tp, it, w, cap);
		for (uint32_t k = 0; k < nw; k++) {
			if (w[k].to == TN_RET || d->inreg[w[k].to] != d->stamp)
				continue;
			uint32_t to = item_of(d, w[k].to);
			if (to == rg->h)
				continue;
			d->indeg[to]++;
			if (!d->reached[to]) {
				d->reached[to] = 1;
				d->queue[qt++] = to;
			}
		}
	}
	uint32_t nitems = qt, done = 0;
	qh = qt = 0;
	d->queue[qt++] = rg->entry;
	d->dlo[rg->entry] = d->dhi[rg->entry] = 0;
	while (qh < qt) {
		uint32_t it = d->queue[qh++];
		done++;
		uint32_t nw = ways_of(d, tp, it, w, cap);
		for (uint32_t k = 0; k < nw; k++) {
			uint64_t lo = sat_add(d->dlo[it], w[k].lo), hi = sat_add(d->dhi[it], w[k].hi);
			uint32_t to = w[k].to;
			if (to != TN_RET && d->inreg[to] == d->stamp) {
				uint32_t ti = item_of(d, to);
				if (ti == rg->h) {           /* a back edge */
					d->it_any = 1;
					if (lo < d->it_lo)
						d->it_lo = lo;
					if (hi > d->it_hi)
						d->it_hi = hi;
					continue;
				}
				if (lo < d->dlo[ti])
					d->dlo[ti] = lo;
				if (hi > d->dhi[ti])
					d->dhi[ti] = hi;
				if (--d->indeg[ti] == 0)
					d->queue[qt++] = ti;
				continue;
			}
			/* A way out of the region. */
			uint32_t key = to == TN_RET ? d->n : to;
			if (w[k].from == UINT32_MAX || tp->ins[w[k].from].addr < test_lo ||
			    tp->ins[w[k].from].addr >= test_hi)
				d->x_from_test = 0;
			if (d->xstamp[key] != d->stamp) {
				d->xstamp[key] = d->stamp;
				d->xlo[key] = lo;
				d->xhi[key] = hi;
				d->xlist[d->nx++] = key;
			} else {
				if (lo < d->xlo[key])
					d->xlo[key] = lo;
				if (hi > d->xhi[key])
					d->xhi[key] = hi;
			}
		}
	}
	return done == nitems ? 0 : -1;
}

/* The cycles of part f (its callees done): best, worst, whether it
 * returns, why it is unbounded, and its loops for the report. */
static void time_part(struct ctx *c, uint32_t f, struct ttime *r)
{
	const struct avr_fn *fn = &c->img->fns[f];
	struct tpart *tp = &c->tp[f];
	arena *t = c->t;
	memset(r, 0, sizeof *r);
	edges(c, f, r);
	uint32_t n = tp->n;
	if (!n) {
		r->returns = 0;
		return;
	}
	/* Depth-first from the entry: back edges and their heads. */
	uint8_t *color = arena_alloc(t, n + 1);
	uint32_t *stk = arena_alloc(t, (n + 1) * sizeof *stk), *pos = arena_alloc(t, (n + 1) * sizeof *pos);
	uint8_t *is_head = arena_alloc(t, n + 1);
	uint32_t *backsrc = arena_alloc(t, (2 * n + 1) * sizeof *backsrc), *backdst =
		arena_alloc(t, (2 * n + 1) * sizeof *backdst), nback = 0;
	uint32_t ns = 0;
	stk[ns++] = 0;
	color[0] = 1;
	pos[0] = 0;
	while (ns) {
		uint32_t v = stk[ns - 1];
		const struct tins *x = &tp->ins[v];
		if (pos[v] < x->n) {
			uint32_t w = x->to[pos[v]++];
			if (w == TN_RET)
				continue;
			if (color[w] == 1) {
				backsrc[nback] = v;
				backdst[nback++] = w;
				is_head[w] = 1;
			} else if (!color[w]) {
				color[w] = 1;
				pos[w] = 0;
				stk[ns++] = w;
			}
			continue;
		}
		color[v] = 2;
		ns--;
	}
	/* Predecessors among reached instructions (CSR). */
	uint32_t *pstart = arena_alloc(t, (n + 2) * sizeof *pstart);
	for (uint32_t i = 0; i < n; i++)
		if (color[i])
			for (uint32_t k = 0; k < tp->ins[i].n; k++)
				if (tp->ins[i].to[k] != TN_RET)
					pstart[tp->ins[i].to[k] + 1]++;
	for (uint32_t i = 0; i < n; i++)
		pstart[i + 1] += pstart[i];
	uint32_t *pfill = arena_alloc(t, (n + 1) * sizeof *pfill);
	uint32_t *pred = arena_alloc(t, (pstart[n] + 1) * sizeof *pred);
	for (uint32_t i = 0; i < n; i++)
		if (color[i])
			for (uint32_t k = 0; k < tp->ins[i].n; k++) {
				uint32_t w = tp->ins[i].to[k];
				if (w != TN_RET)
					pred[pstart[w] + pfill[w]++] = i;
			}
	/* Natural loops, one per head. */
	uint32_t nheads = 0;
	for (uint32_t i = 0; i < n; i++)
		nheads += is_head[i];
	struct tloop *loops = arena_alloc(t, (nheads + 1) * sizeof *loops);
	uint32_t nl = 0;
	uint32_t *mark = arena_alloc(t, (n + 1) * sizeof *mark), *q = arena_alloc(t, (n + 1) * sizeof *q);
	for (uint32_t h = 0; h < n; h++) {
		if (!is_head[h])
			continue;
		struct tloop *l = &loops[nl++];
		l->h = h;
		uint32_t qt = 0, stampv = nl;
		mark[h] = stampv;
		for (uint32_t k = 0; k < nback; k++)
			if (backdst[k] == h && mark[backsrc[k]] != stampv) {
				mark[backsrc[k]] = stampv;
				q[qt++] = backsrc[k];
			}
		for (uint32_t qh = 0; qh < qt; qh++)
			for (uint32_t k = pstart[q[qh]]; k < pstart[q[qh] + 1]; k++)
				if (mark[pred[k]] != stampv) {
					mark[pred[k]] = stampv;
					q[qt++] = pred[k];
				}
		l->body = arena_alloc(t, (qt + 1) * sizeof *l->body);
		l->body[l->nbody++] = h;
		for (uint32_t k = 0; k < qt; k++)
			l->body[l->nbody++] = q[k];
	}
	/* Innermost first: by body size (nested bodies are smaller). */
	for (uint32_t i = 1; i < nl; i++)
		for (uint32_t j = i; j > 0 && loops[j - 1].nbody > loops[j].nbody; j--) {
			struct tloop x = loops[j];
			loops[j] = loops[j - 1];
			loops[j - 1] = x;
		}
	struct dp d;
	memset(&d, 0, sizeof d);
	d.n = n;
	d.loops = loops;
	d.owner = arena_alloc(t, (n + 1) * sizeof *d.owner);
	for (uint32_t i = 0; i < n; i++)
		d.owner[i] = -1;
	d.inreg = arena_alloc(t, (n + 1) * sizeof *d.inreg);
	d.dlo = arena_alloc(t, (n + 1) * sizeof *d.dlo);
	d.dhi = arena_alloc(t, (n + 1) * sizeof *d.dhi);
	d.reached = arena_alloc(t, n + 1);
	d.indeg = arena_alloc(t, (n + 1) * sizeof *d.indeg);
	d.queue = arena_alloc(t, (n + 1) * sizeof *d.queue);
	d.xlo = arena_alloc(t, (n + 2) * sizeof *d.xlo);
	d.xhi = arena_alloc(t, (n + 2) * sizeof *d.xhi);
	d.xstamp = arena_alloc(t, (n + 2) * sizeof *d.xstamp);
	d.xlist = arena_alloc(t, (n + 2) * sizeof *d.xlist);
	int broken = 0;
	for (uint32_t li = 0; li < nl && !broken; li++) {
		struct tloop *l = &loops[li];
		/* Every way into the body goes through the head (reducible). */
		d.stamp++;
		for (uint32_t k = 0; k < l->nbody; k++)
			d.inreg[l->body[k]] = d.stamp;
		for (uint32_t k = 1; k < l->nbody && !broken; k++)
			for (uint32_t p = pstart[l->body[k]]; p < pstart[l->body[k] + 1]; p++)
				if (d.inreg[pred[p]] != d.stamp)
					broken = 1;
		if (broken)
			break;
		uint32_t head = tp->ins[l->h].addr, tlo, thi;
		l->passes = loop_count(fn, head, &l->kind, &tlo, &thi, &l->ir_head);
		struct region rg = {l->body, l->nbody, l->h, l->h};
		if (region_dp(&d, tp, &rg, tlo, thi, t) != 0) {
			broken = 1;
			break;
		}
		if (l->kind == 0 && !d.x_from_test)
			l->kind = 1;
		l->pass_lo = d.it_any ? d.it_lo : 0;
		l->pass_hi = d.it_any ? d.it_hi : 0;
		uint64_t b = l->passes < 0 ? 0 : (uint64_t)l->passes;
		l->ex_to = arena_alloc(t, (d.nx + 1) * sizeof *l->ex_to);
		l->ex_lo = arena_alloc(t, (d.nx + 1) * sizeof *l->ex_lo);
		l->ex_hi = arena_alloc(t, (d.nx + 1) * sizeof *l->ex_hi);
		for (uint32_t k = 0; k < d.nx; k++) {
			uint32_t key = d.xlist[k];
			l->ex_to[k] = key == n ? TN_RET : key;
			if (l->kind == 0) {
				l->ex_lo[k] = sat_add(sat_mul(b, l->pass_lo), d.xlo[key]);
				l->ex_hi[k] = sat_add(sat_mul(b, l->pass_hi), d.xhi[key]);
			} else {
				l->ex_lo[k] = d.xlo[key];
				l->ex_hi[k] = l->kind == 1 ? sat_add(sat_mul(b, l->pass_hi), d.xhi[key])
					: STACK_INF;
			}
		}
		l->nex = d.nx;
		if (l->kind == 2 && d.nx) {
			if (l->ir_head != UINT32_MAX)
				reason(c, r, head, "the loop at 0x%04" PRIx32 " (bb%" PRIu32 ") has no constant "
				       "trip count", head, l->ir_head);
			else
				reason(c, r, head, "the loop at 0x%04" PRIx32 " has no constant trip count", head);
		}
		for (uint32_t k = 0; k < l->nbody; k++)
			d.owner[l->body[k]] = (int32_t)li;
	}
	r->loops = loops;
	r->nloops = nl;
	if (!broken) {
		uint32_t *all = arena_alloc(t, (n + 1) * sizeof *all), na = 0;
		for (uint32_t i = 0; i < n; i++)
			if (color[i])
				all[na++] = i;
		struct region rg = {all, na, UINT32_MAX, 0};
		if (region_dp(&d, tp, &rg, 0, 0, t) != 0)
			broken = 1;
	}
	if (broken) {
		reason(c, r, 0, "its control flow has a cycle that is not a loop");
		r->returns = 1;
		r->best = 0;
		r->worst = STACK_INF;
		return;
	}
	if (d.xstamp[n] != d.stamp) {
		r->returns = 0;
		return;
	}
	r->returns = 1;
	r->best = d.xlo[n];
	r->worst = d.xhi[n];
}

static void timing(struct ctx *c)
{
	struct avr_image *img = c->img;
	for (uint32_t k = 0; k < c->ncomp; k++)
		for (uint32_t m = c->comp_start[k]; m < c->comp_start[k + 1]; m++) {
			uint32_t f = c->comp_list[m];
			struct stack_part *p = &c->si->p[f];
			if (img->fns[f].kind == AVRF_VECTORS) {
				p->status = STS_NORETURN;
				continue;
			}
			struct ttime r;
			time_part(c, f, &r);
			p->best = r.best;
			p->worst = r.worst;
			p->loops = arena_alloc(c->a, (r.nloops + 1) * sizeof *p->loops);
			for (uint32_t j = 0; j < r.nloops; j++) {
				const struct tloop *l = &r.loops[j];
				struct stack_loop *o = &p->loops[p->nloops++];
				o->head = c->tp[f].ins[l->h].addr;
				o->passes = l->passes;
				o->kind = l->kind;
				o->pass_lo = l->pass_lo;
				o->pass_hi = l->pass_hi;
			}
			if (!r.returns) {
				p->status = STS_NORETURN;
				p->best = p->worst = 0;
			} else if (r.worst == STACK_INF) {
				p->status = STS_UNBOUNDED;
				p->why = r.why ? r.why : "unbounded";
			} else {
				p->status = r.best == r.worst ? STS_EXACT : STS_DATA;
			}
		}
}

/* ---- the checks (docs/stack.md §3, §5) --------------------------------------------- */

static const char *vector_name(const struct avr_image *img, int v)
{
	return v >= 0 && (uint32_t)v < img->m->nvectors && img->m->vectors[v] ? img->m->vectors[v] : "?";
}

static int checks(struct ctx *c, int strict)
{
	struct avr_image *img = c->img;
	struct stack_info *si = c->si;
	int errors = 0;
	uint32_t statics = img->data_size + img->bss_size;
	if (si->bound != STACK_INF && img->bss_start + img->bss_size + si->bound > img->stack_top) {
		error_plain("the worst-case stack (%" PRIu64 " bytes, mote stack) and the statics (%u bytes) "
			    "do not fit the %u bytes of SRAM below the reserved bytes", si->bound, statics,
			    img->m->sram.size - img->reserved);
		errors++;
	}
	/* The startup sets SP exactly when something beyond main's frame can
	 * be on the stack (docs/stack.md §3). */
	if (!si->cyclic)
		assert(img->sets_sp == (si->bound > img->fns[si->main_fn].locals &&
					img->sp0 != img->sram_end - 1));
	for (uint32_t f = 0; f < img->nfns; f++) {
		const struct avr_fn *fn = &img->fns[f];
		struct stack_part *p = &si->p[f];
		p->budget = -1;
		if (fn->kind != AVRF_ISR || !fn->ir)
			continue;
		span sp = fn->ir->sp;
		int64_t b = budget_of(img, fn, &sp);
		if (b == -2) {
			error_at(sp, "the budget of an #[isr] is a constant number of cycles, as in budget = "
				 "40.cycles()");
			errors++;
			continue;
		}
		p->budget = b;
		if (b < 0)
			continue;
		void (*report)(span, const char *, ...) = strict ? error_at : warning_at;
		const char *v = fn->ir->vector ? fn->ir->vector : vector_name(img, fn->vector);
		if (p->status == STS_UNBOUNDED) {
			report(fn->ir->sp, "the isr %s (%s) has no bound on its cycles (%s), so its budget of "
			       "%" PRId64 " cycles cannot be checked", fn->name, v, p->why, b);
		} else if (p->status != STS_NORETURN && p->worst > (uint64_t)b) {
			report(fn->ir->sp, "the isr %s (%s) takes %s%" PRIu64 " cycles, over its budget of "
			       "%" PRId64 " cycles", fn->name, v, p->status == STS_DATA ? "up to " : "",
			       p->worst, b);
		} else {
			continue;
		}
		if (strict)
			errors++;
	}
	return errors;
}

/* ---- the driver --------------------------------------------------------------------- */

int stack_analyse(struct avr_image *img, uint32_t main_fn, int strict)
{
	arena scratch = {0};
	struct ctx c;
	memset(&c, 0, sizeof c);
	c.img = img;
	c.a = &img->a;
	c.t = &scratch;
	struct stack_info *si = arena_alloc(c.a, sizeof *si);
	c.si = si;
	img->stack = si;
	uint32_t n = img->nfns;
	si->p = arena_alloc(c.a, (n + 1) * sizeof *si->p);
	si->main_fn = main_fn;
	si->isr_deep = UINT32_MAX;
	c.tp = arena_alloc(c.t, (n + 1) * sizeof *c.tp);
	c.part_at = arena_alloc(c.t, (img->flash_size / 2 + 1) * sizeof *c.part_at);
	for (uint32_t w = 0; w <= img->flash_size / 2; w++)
		c.part_at[w] = UINT32_MAX;
	for (uint32_t f = 0; f < n; f++) {
		const struct avr_fn *fn = &img->fns[f];
		if (fn->size && fn->addr / 2 < img->flash_size / 2 + 1 && c.part_at[fn->addr / 2] == UINT32_MAX)
			c.part_at[fn->addr / 2] = f;
		struct stack_part *p = &si->p[f];
		p->frame = fn->ret_addr + fn->pushed + fn->locals;
		for (uint32_t i = 0; i < fn->ncalls; i++)
			if (fn->calls[i].args > p->maxargs)
				p->maxargs = fn->calls[i].args;
		p->budget = -1;
		decode_part(&c, f);
	}
	components(&c);
	int errors = stack_depths(&c);
	interrupt_entries(&c);
	si->main_depth = si->p[main_fn].depth;
	for (uint32_t k = 0; k < si->nentries; k++)
		if (si->isr_deep == UINT32_MAX || si->p[si->entries[k]].depth > si->isr_depth) {
			si->isr_depth = si->p[si->entries[k]].depth;
			si->isr_deep = si->entries[k];
		}
	si->bound = sat_add(si->main_depth, si->isr_depth);
	body_depths(&c);
	timing(&c);
	if (!errors)
		errors += checks(&c, strict);
	arena_free(&scratch);
	return errors;
}

/* ---- the reports ------------------------------------------------------------------- */

static void frame_text(const struct avr_fn *fn, uint32_t args, int isr, char *buf, size_t size)
{
	size_t len = 0;
	buf[0] = 0;
	if (args)
		len += (size_t)snprintf(buf + len, size - len, "%u stack argument%s", args,
					args == 1 ? "" : "s");
	if (fn->ret_addr && len < size)
		len += (size_t)snprintf(buf + len, size - len, "%s%u %sreturn address", len ? ", " : "",
					fn->ret_addr, isr ? "interrupt " : "");
	if (fn->pushed && len < size)
		len += (size_t)snprintf(buf + len, size - len, "%s%u pushed", len ? ", " : "", fn->pushed);
	if (fn->locals && len < size)
		len += (size_t)snprintf(buf + len, size - len, "%s%u locals", len ? ", " : "", fn->locals);
	if (!len)
		snprintf(buf, size, "no frame");
}

/* A recursive component, one line: each member × its max_depth (docs/
 * stack.md §3). Returns its bytes; *next and *nargs: the call out of it
 * the deepest path takes (UINT32_MAX: none). */
static uint64_t print_comp(const struct avr_image *img, uint32_t comp, uint32_t args,
			   uint32_t *next, uint32_t *nargs, FILE *out)
{
	const struct stack_info *si = img->stack;
	uint64_t sum = 0;
	size_t len = 0, tl = 0;
	char names[256], terms[256];
	names[0] = terms[0] = 0;
	*next = UINT32_MAX;
	*nargs = 0;
	for (uint32_t g = 0; g < img->nfns; g++) {
		const struct stack_part *q = &si->p[g];
		if (q->comp != comp)
			continue;
		uint32_t md = q->max_depth ? q->max_depth : 1;
		sum += (uint64_t)md * (q->frame + q->maxargs);
		if (len < sizeof names)
			len += (size_t)snprintf(names + len, sizeof names - len, "%s%s ×%u", len ? ", " : "",
						img->fns[g].name, md);
		if (tl < sizeof terms)
			tl += (size_t)snprintf(terms + tl, sizeof terms - tl, "%s%u × %u", tl ? " + " : "",
					       md, q->frame + q->maxargs);
		if (q->deep >= 0) {
			*next = img->fns[g].calls[q->deep].fn;
			*nargs = img->fns[g].calls[q->deep].args;
		}
	}
	char pre[48] = "";
	if (args)
		snprintf(pre, sizeof pre, "%u stack argument%s, ", args, args == 1 ? "" : "s");
	fprintf(out, "  %5" PRIu64 "  %-15s %srecursive: %s bytes (each activation's frame and the "
		"stack arguments it pushes)\n", sum + args, names, pre, terms);
	return sum;
}

/* The path from root that reaches its depth; marks the recursive
 * components it shows. */
static void print_path(const struct avr_image *img, uint32_t root, int isr, uint8_t *shown, FILE *out)
{
	const struct stack_info *si = img->stack;
	uint32_t f = root, args = 0;
	for (uint32_t steps = 0; steps <= img->nfns; steps++) {
		const struct stack_part *p = &si->p[f];
		char text[160];
		if (p->recursive) {
			uint32_t next, nargs;
			print_comp(img, p->comp, args, &next, &nargs, out);
			shown[p->comp] = 1;
			if (next == UINT32_MAX)
				return;
			f = next;
			args = nargs;
			continue;
		}
		frame_text(&img->fns[f], args, isr && f == root, text, sizeof text);
		uint64_t own = p->frame + args;
		if (p->deep < 0 && p->maxargs) {
			own += p->maxargs;
			snprintf(text + strlen(text), sizeof text - strlen(text),
				 ", %u bytes of stack arguments for a call", p->maxargs);
		}
		fprintf(out, "  %5" PRIu64 "  %-15s %s\n", own, img->fns[f].name, text);
		if (p->deep < 0)
			return;
		args = img->fns[f].calls[p->deep].args;
		f = img->fns[f].calls[p->deep].fn;
	}
}

void stack_print(const struct avr_image *img, FILE *out)
{
	const struct stack_info *si = img->stack;
	arena a = {0};
	uint8_t *shown = arena_alloc(&a, img->nfns + 1);
	fprintf(out, "stack of main: %" PRIu64 " bytes\n", si->main_depth);
	print_path(img, si->main_fn, 0, shown, out);
	for (uint32_t k = 0; k < si->nentries; k++) {
		uint32_t g = si->entries[k];
		const struct avr_fn *fn = &img->fns[g];
		if (fn->kind == AVRF_ISR)
			fprintf(out, "stack of isr %s (vector %d): %" PRIu64 " bytes\n",
				fn->ir && fn->ir->vector ? fn->ir->vector : vector_name(img, fn->vector),
				fn->vector, si->p[g].depth);
		else
			fprintf(out, "stack of %s (unused vectors): %" PRIu64 " bytes\n", fn->name,
				si->p[g].depth);
		print_path(img, g, 1, shown, out);
	}
	/* The other recursive components, off the deepest paths. */
	for (uint32_t f = 0; f < img->nfns; f++) {
		const struct stack_part *p = &si->p[f];
		if (!p->recursive || !p->reached || shown[p->comp])
			continue;
		uint32_t next, nargs;
		fprintf(out, "recursion off the deepest paths: %" PRIu64 " bytes with what it calls\n",
			p->depth);
		print_comp(img, p->comp, 0, &next, &nargs, out);
		shown[p->comp] = 1;
	}
	if (si->isr_deep == UINT32_MAX) {
		fprintf(out, "worst case %" PRIu64 " bytes: main (no interrupts)\n", si->bound);
	} else {
		const struct avr_fn *fn = &img->fns[si->isr_deep];
		char what[96];
		if (fn->kind == AVRF_ISR)
			snprintf(what, sizeof what, "isr %s",
				 fn->ir && fn->ir->vector ? fn->ir->vector : vector_name(img, fn->vector));
		else
			snprintf(what, sizeof what, "%s", fn->name);
		fprintf(out, "worst case %" PRIu64 " bytes: main %" PRIu64 " + %s %" PRIu64 " (one interrupt "
			"level)\n", si->bound, si->main_depth, what, si->isr_depth);
	}
	uint32_t end = img->bss_start + img->bss_size;
	fprintf(out, "stack from 0x%04x down to 0x%04" PRIx64 "; statics end at 0x%04x, %" PRId64
		" bytes spare\n", img->stack_top, (uint64_t)img->stack_top - si->bound, end,
		(int64_t)img->stack_top - (int64_t)si->bound - (int64_t)end);
	arena_free(&a);
}

static void cycles_text(const struct stack_part *p, char *best, char *worst, size_t size)
{
	if (p->status == STS_NORETURN) {
		snprintf(best, size, "-");
		snprintf(worst, size, "-");
		return;
	}
	snprintf(best, size, "%" PRIu64, p->best);
	if (p->worst == STACK_INF)
		snprintf(worst, size, "-");
	else
		snprintf(worst, size, "%" PRIu64, p->worst);
}

static void timing_line(const struct avr_image *img, uint32_t f, FILE *out)
{
	const struct stack_part *p = &img->stack->p[f];
	char b[24], w[24];
	cycles_text(p, b, w, sizeof b);
	static const char *const st[] = {"exact", "data-dependent", "unbounded", "does not return"};
	fprintf(out, "  %7s %7s  %-20s %s%s%s\n", b, w, img->fns[f].name, st[p->status],
		p->status == STS_UNBOUNDED ? ": " : "", p->status == STS_UNBOUNDED ? p->why : "");
}

static void isr_lines(const struct avr_image *img, FILE *out)
{
	for (uint32_t f = 0; f < img->nfns; f++) {
		const struct avr_fn *fn = &img->fns[f];
		const struct stack_part *p = &img->stack->p[f];
		if (fn->kind != AVRF_ISR)
			continue;
		fprintf(out, "isr %s %s: ", fn->ir && fn->ir->vector ? fn->ir->vector
			: vector_name(img, fn->vector), fn->name);
		if (p->status == STS_UNBOUNDED)
			fprintf(out, "unbounded");
		else if (p->status == STS_EXACT)
			fprintf(out, "%" PRIu64 " cycles, exact", p->worst);
		else
			fprintf(out, "%" PRIu64 "..%" PRIu64 " cycles", p->best, p->worst);
		if (p->budget >= 0)
			fprintf(out, "; budget %" PRId64 " cycles%s", p->budget,
				p->status != STS_UNBOUNDED && p->worst <= (uint64_t)p->budget ? ", met" : ", not met");
		fprintf(out, " (interrupt response and vector jump: 6 more)\n");
	}
}

/* The details of one part: blocks, loops, calls (docs/stack.md §4). */
static void timing_detail(const struct avr_image *img, uint32_t f, FILE *out)
{
	const struct avr_fn *fn = &img->fns[f];
	const struct stack_part *p = &img->stack->p[f];
	const uint8_t *b = img->flash;
	uint32_t first = fn->nblocks ? fn->blocks[0].start : fn->addr + fn->size;
	if (first > fn->addr) {
		uint64_t sum = 0;
		for (uint32_t a = fn->addr; a < first;) {
			struct avr_insn in;
			uint16_t w0 = (uint16_t)(b[a] | b[a + 1] << 8);
			uint16_t w1 = a + 3 < img->flash_size ? (uint16_t)(b[a + 2] | b[a + 3] << 8) : 0;
			avr_decode(w0, w1, &in);
			sum += avr_cycles(&in, 0, 0);
			a += 2u * in.words;
		}
		fprintf(out, "  %-6s 0x%04" PRIx32 "..0x%04" PRIx32 "  %" PRIu64 " cycles\n",
			fn->nblocks ? "entry" : "code", fn->addr, first, sum);
	}
	for (uint32_t k = 0; k < fn->nblocks; k++) {
		const struct avr_block *bl = &fn->blocks[k];
		uint64_t sum = 0;
		for (uint32_t a = bl->start; a < bl->end;) {
			struct avr_insn in;
			uint16_t w0 = (uint16_t)(b[a] | b[a + 1] << 8);
			uint16_t w1 = a + 3 < img->flash_size ? (uint16_t)(b[a + 2] | b[a + 3] << 8) : 0;
			avr_decode(w0, w1, &in);
			sum += avr_cycles(&in, 0, 0);
			a += 2u * in.words;
		}
		fprintf(out, "  bb%-4" PRIu32 " 0x%04" PRIx32 "..0x%04" PRIx32 "  %" PRIu64 " cycles\n",
			bl->ir, bl->start, bl->end, sum);
	}
	for (uint32_t k = 0; k < fn->nloops; k++) {
		const struct avr_loop *l = &fn->loops[k];
		fprintf(out, "  loop  0x%04" PRIx32 "..0x%04" PRIx32, l->start, l->end);
		if (l->ir_head != UINT32_MAX)
			fprintf(out, " (bb%" PRIu32 ")", l->ir_head);
		if (l->trips < 0)
			fprintf(out, ": trips unknown");
		else
			fprintf(out, ": %s%" PRId64 " trips", l->bound ? "at most " : "", l->trips);
		for (uint32_t i = 0; i < p->nloops; i++) {
			const struct stack_loop *sl = &p->loops[i];
			if (sl->head != l->start)
				continue;
			static const char *const kinds[] = {"counted", "at most", "unknown"};
			fprintf(out, ", ");
			if (sl->pass_lo == sl->pass_hi)
				fprintf(out, "%" PRIu64, sl->pass_hi);
			else
				fprintf(out, "%" PRIu64 "..%" PRIu64, sl->pass_lo, sl->pass_hi);
			fprintf(out, " cycles a pass (%s)", kinds[sl->kind]);
		}
		fputc('\n', out);
	}
	for (uint32_t k = 0; k < fn->ncalls; k++) {
		const struct avr_call *cl = &fn->calls[k];
		const struct stack_part *q = &img->stack->p[cl->fn];
		char bs[24], ws[24];
		cycles_text(q, bs, ws, sizeof bs);
		fprintf(out, "  call  0x%04" PRIx32 " %s: 3 + ", cl->at, img->fns[cl->fn].name);
		if (q->status == STS_NORETURN)
			fprintf(out, "does not return\n");
		else if (q->status == STS_EXACT)
			fprintf(out, "%s cycles\n", ws);
		else
			fprintf(out, "%s..%s cycles\n", bs, ws);
	}
}

int timing_print(const struct avr_image *img, const char *fn, FILE *out)
{
	uint32_t only = UINT32_MAX;
	if (fn) {
		for (uint32_t f = 0; f < img->nfns && only == UINT32_MAX; f++)
			if (!strcmp(img->fns[f].name, fn) && img->fns[f].kind != AVRF_VECTORS)
				only = f;
		if (only == UINT32_MAX)
			return -1;
	}
	fprintf(out, "cycles on the %s at %" PRIu64 " Hz, from a function's first instruction to its return\n",
		img->m->name, img->m->clock_hz);
	fprintf(out, "     best   worst  function\n");
	for (uint32_t f = 0; f < img->nfns; f++)
		if (img->fns[f].kind != AVRF_VECTORS && (only == UINT32_MAX || only == f))
			timing_line(img, f, out);
	if (only == UINT32_MAX)
		isr_lines(img, out);
	else
		timing_detail(img, only, out);
	return 0;
}
