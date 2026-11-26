/* Root inference and truncation points. docs/roots.md is the spec; the
 * section numbers below (§3, S1, T1, ...) refer to it.
 *
 * Layout of this file:
 *
 *   1. sets: root sets (two bits per root: as-is/whole, interior) and
 *      location sets;
 *   2. the per-function universe of roots and locations, and summaries;
 *   3. lowering: the AST of one function becomes a CFG of root operations
 *      (borrow constants, loads, stores, truncations, calls, returns);
 *   4. analysis: a worklist over the CFG to a fixpoint, then one final
 *      pass that reports errors and collects the summary;
 *   5. calls: summaries applied to the caller's root pattern;
 *   6. the program: summaries iterated to a fixpoint, the reporting
 *      round, the static truncation check (T4), and the dump. */

#include "roots.h"
#include "types.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* roots_check(…, ROOTS_QUIET): the rules' errors are computed and not
 * reported (mote --no-root-check, docs/host.md §13.3); the limits' are. */
static int quiet;
#define error_at(...) do { if (!quiet) (error_at)(__VA_ARGS__); } while (0)
#define note_at(...) do { if (!quiet) (note_at)(__VA_ARGS__); } while (0)

#define ROOTS_MAX 128           /* roots and locations per function */
#define ROOTS_MAX_BLOCKS 4096
#define ROOTS_MAX_TEMPS 16384
#define ROOTS_MAX_SUMMARY 64    /* entries per summary list */
#define ROOTS_MAX_INSTANCES 32  /* root patterns per function */
#define ROOTS_MAX_LOCALS 1024   /* local declarations per function */
#define ROOTS_MAX_EVENTS 4096   /* static truncations and escapes */
#define ROOTS_MAX_PARAMS 32
#define ROOTS_MAX_TEV 64        /* truncations per block, for T3 */
#define ROOTS_MAX_FNVALS 256    /* functions used as values */

/* ---- 1. sets ------------------------------------------------------------ */

#define RW (2 * ROOTS_MAX / 64)
#define LW (ROOTS_MAX / 64)

/* Bit 2i: root i as-is (whole); bit 2i+1: root i interior. */
typedef struct { uint64_t w[RW]; } rset;
typedef struct { uint64_t w[LW]; } lset;

static const rset rs_none;

static int rs_get(const rset *r, int i, int in)
{
	int b = 2 * i + in;
	return (int)((r->w[b >> 6] >> (b & 63)) & 1);
}

static void rs_put(rset *r, int i, int in)
{
	int b = 2 * i + in;
	r->w[b >> 6] |= 1ull << (b & 63);
}

static int rs_has(const rset *r, int i)
{
	return rs_get(r, i, 0) || rs_get(r, i, 1);
}

static int rs_or(rset *a, const rset *b)
{
	int ch = 0;
	for (int k = 0; k < RW; k++) {
		uint64_t n = a->w[k] | b->w[k];
		ch |= n != a->w[k];
		a->w[k] = n;
	}
	return ch;
}

static rset rs_interior(rset r)
{
	for (int k = 0; k < RW; k++) {
		uint64_t whole = r.w[k] & 0x5555555555555555ull;
		r.w[k] = (r.w[k] & 0xAAAAAAAAAAAAAAAAull) | (whole << 1);
	}
	return r;
}

static int ls_get(const lset *s, int i)
{
	return (int)((s->w[i >> 6] >> (i & 63)) & 1);
}

static void ls_put(lset *s, int i)
{
	s->w[i >> 6] |= 1ull << (i & 63);
}

static int ls_or(lset *a, const lset *b)
{
	int ch = 0;
	for (int k = 0; k < LW; k++) {
		uint64_t n = a->w[k] | b->w[k];
		ch |= n != a->w[k];
		a->w[k] = n;
	}
	return ch;
}

static int ls_empty(const lset *s)
{
	for (int k = 0; k < LW; k++)
		if (s->w[k])
			return 0;
	return 1;
}

/* The locations a root set names. */
static lset rs_idx(const rset *r, int n)
{
	lset s = {{0}};
	for (int i = 0; i < n; i++)
		if (rs_has(r, i))
			ls_put(&s, i);
	return s;
}

/* ---- 2. universe and summaries ------------------------------------------ */

enum ent_kind {
	E_ANY,     /* "a static": what any static's contents point to */
	E_STATIC,  /* a static or const */
	E_PARG,    /* what parameter p's argument points to */
	E_PCONT,   /* what references stored behind p point to */
	E_LOCAL,   /* a local or parameter variable */
	E_HIDDEN,  /* a temporary, a loop's iterator, a borrowed rvalue */
};

struct entry {
	uint8_t kind;
	uint16_t depth;       /* E_LOCAL, E_HIDDEN */
	uint16_t param;       /* E_PARG, E_PCONT */
	struct decl *decl;    /* E_STATIC, E_LOCAL; E_PARG/E_PCONT: the parameter */
	const char *what;     /* E_HIDDEN: how messages call it */
};

enum sym_kind { SY_PARG, SY_PCONT, SY_STATIC, SY_ANY };

/* A root in a summary, in terms the caller can translate. */
struct sym {
	uint8_t kind, in;
	uint16_t param;
	struct decl *decl;    /* SY_STATIC */
};

enum { SE_STORE, SE_SPAWN, SE_LINK };  /* SE_LINK: a store of links only */

struct sentry {
	struct sym a, b;      /* stores: a -> b; truncs: a; alias: a truncated, b in use */
	uint8_t why;
	span sp, sp2;         /* where, inside the function (sp2: alias truncation) */
};

struct summary {
	struct sym ret[ROOTS_MAX_SUMMARY];
	struct sentry st[ROOTS_MAX_SUMMARY], tr[ROOTS_MAX_SUMMARY], al[ROOTS_MAX_SUMMARY];
	uint32_t nret, nst, ntr, nal;
};

enum op_kind {
	O_SET,       /* dst = c | a | b | args */
	O_INTERIOR,  /* dst = interior(a) */
	O_LOAD,      /* dst = contents of the locations in a (checks T1) */
	O_DEF,       /* ent = a: a binding (strong, no S1: it is in scope) */
	O_STORE,     /* locations a (or local ent, strongly) = b (S1) */
	O_TRUNC,     /* truncation point of the locations in a (T1) */
	O_CALL,      /* dst = callee(args), through its summary (§4) */
	O_CALLX,     /* dst = an unknown callee(args) */
	O_CALLV,     /* dst = a function value(args): every function used as a value (§4) */
	O_RET,       /* return a (S2) */
	O_ESCAPE,    /* a leaves the scope of depth ent (S3) */
	O_SPAWN,     /* args go to a spawned task (S4) */
	O_SITE,      /* a store through a reference into the locations in a, at the
		      * assignment at: recorded for --check-roots (docs/host.md §13.3) */
};

enum { LD_PLAIN, LD_ITER, LD_LINK, LD_UNKNOWN };  /* O_LOAD flag: how the value is typed */
enum { ESC_BLOCK, ESC_ARM, ESC_BREAK };  /* O_ESCAPE flag */

struct rfn;

struct op {
	uint8_t k, flag;
	int dst, a, b, ent;
	int *args;
	uint32_t n;
	struct rfn *callee;
	struct type *fty;     /* O_CALLV: the type of the function value */
	const char *what;     /* O_TRUNC: the method; O_CALL: the callee */
	struct node *at;      /* O_SITE: the assignment */
	span sp;
	rset c;
};

struct blk {
	struct op *ops;
	uint32_t n, cap;
	int *succ;
	uint32_t nsucc, capsucc;
};

struct cfg {
	struct blk *b;
	uint32_t nb, capb;
	struct entry ent[ROOTS_MAX];
	int nent;
	int full;             /* a limit was hit (reported) */
	int ntemps;
	uint32_t captemps;
	int *tblk, *top, *tslot;  /* temp: defining block, op index, state slot */
	int nparams;
	int pent[ROOTS_MAX_PARAMS], parg[ROOTS_MAX_PARAMS], pcont[ROOTS_MAX_PARAMS];
};

struct rfn {
	struct node *fn;
	struct module *mod;
	struct cfg *g;
	struct summary *s;
	char *inst[ROOTS_MAX_INSTANCES];
	int ninst;
	int full;             /* summary limit hit (reported) */
	int async_main;
};

struct event {
	struct decl *s;       /* NULL: some static, reached through a static */
	span sp;
	const char *dest;     /* escapes: where the reference went */
};

struct lctx;

struct rctx {
	struct program *p;
	arena a, scratch;
	struct rfn *fns;
	uint32_t nfns;
	struct rfn **hash;
	uint32_t hcap;
	int report, changed;
	struct event trunc[ROOTS_MAX_EVENTS], esc[ROOTS_MAX_EVENTS];
	uint32_t ntrunc, nesc;
	int ev_full;
	struct decl *fnval[ROOTS_MAX_FNVALS];  /* functions used as values */
	uint32_t nfnval;
	int fnval_full;
	struct lctx *L;
};

static void *grow(arena *a, void *p, uint32_t n, uint32_t *cap, size_t sz)
{
	if (n < *cap)
		return p;
	uint32_t nc = *cap ? *cap * 2 : 8;
	void *q = arena_alloc(a, nc * sz);
	if (p)
		memcpy(q, p, n * sz);
	*cap = nc;
	return q;
}

/* ---- types --------------------------------------------------------------- */

/* A reference, a relative link included: both are transparent. */
static int is_ref(const struct type *t)
{
	return t && t->kind == TY_REF;
}

static struct type *strip(struct type *t)
{
	while (t && t->kind == TY_REF)
		t = t->a;
	return t;
}

enum { RB_REF = 1, RB_LINK = 2, RB_UNK = 4 };  /* RB_UNK: a type not known yet */

static int ref_bits(const struct type *t, int depth);

static int list_bits(struct type **l, uint32_t n, int depth)
{
	int b = 0;
	for (uint32_t i = 0; i < n; i++)
		b |= ref_bits(l[i], depth + 1);
	return b;
}

/* Which references a value of type t can hold: RB_REF for references,
 * RB_LINK for relative links, RB_UNK where the type is not known (a
 * generic parameter, a Pool before std types it), which may be either. */
static int ref_bits(const struct type *t, int depth)
{
	if (!t || depth > 12)
		return RB_UNK;
	switch (t->kind) {
	case TY_REF:
		return t->b ? RB_LINK : RB_REF;
	case TY_ERROR: case TY_GENERIC:
		return RB_UNK;
	case TY_ARRAY: case TY_OPTION: case TY_FUTURE: case TY_HANDLE:
		return ref_bits(t->a, depth + 1);
	case TY_RESULT:
		return ref_bits(t->a, depth + 1) | ref_bits(t->b, depth + 1);
	case TY_TUPLE:
		return list_bits(t->list, t->n, depth);
	case TY_OPAQUE:
		return (!strcmp(t->name, "Str") ? RB_REF : 0) | list_bits(t->list, t->n, depth);
	case TY_STRUCT: case TY_ENUM: {
		int b = list_bits(t->list, t->n, depth);
		struct node *s = t->decl ? t->decl->node : NULL;
		if (!s)
			return RB_UNK;
		for (uint32_t i = 0; i < s->n; i++) {
			struct node *f = s->list[i];
			if (t->kind == TY_STRUCT) {
				if (f->kind == N_FIELD)
					b |= ref_bits(f->a ? f->a->ty : NULL, depth + 1);
				continue;
			}
			for (uint32_t j = 0; j < f->n; j++) {
				struct node *pl = f->list[j];
				struct node *tn = pl->kind == N_FIELD ? pl->a : pl;
				b |= ref_bits(tn ? tn->ty : NULL, depth + 1);
			}
		}
		return b;
	}
	default:
		return 0;
	}
}

static int has_refs(const struct type *t)
{
	return ref_bits(t, 0) != 0;
}

/* Holds links and no references: reading it after a truncation is fine,
 * a stale link reads a valid value of the right type (§1). */
static int link_only(const struct type *t)
{
	return ref_bits(t, 0) == RB_LINK;
}

/* How a stored value is typed, for T4: 1 links only, 2 not known. */
static int store_kind(const struct type *t)
{
	int b = ref_bits(t, 0);
	return b == RB_LINK ? 1 : (b & RB_UNK) ? 2 : 0;
}

/* Can the length of this array go down (§5)? Unknown types (a Pool is
 * not modelled by the checker yet) are assumed to. */
static int shrinkable(struct type *t)
{
	t = strip(t);
	if (!t)
		return 1;
	if (t->kind == TY_ARRAY)
		return t->sub == ARR_SHRINK || t->sub == ARR_CAP;
	return t->kind == TY_ERROR || t->kind == TY_GENERIC || t->kind == TY_OPAQUE;
}

static int keep(const struct type *t, int v)
{
	return v >= 0 && has_refs(t) ? v : -1;
}

/* ---- universe ------------------------------------------------------------ */

static int is_extish(int k)
{
	return k == E_PARG || k == E_PCONT || k == E_STATIC || k == E_ANY;
}

static int is_staticish(int k)
{
	return k == E_STATIC || k == E_ANY;
}

static int is_localish(int k)
{
	return k == E_LOCAL || k == E_HIDDEN;
}

static void limit_hit(struct cfg *g, struct node *fn, const char *what, int lim)
{
	if (g->full)
		return;
	g->full = 1;
	(error_at)(fn->nsp, "too many %s in function '%s' for root inference (limit %d)", what,
		   fn->name ? fn->name : "?", lim);
}

static struct node *cur_fn;  /* for limit messages */

static int new_ent(struct cfg *g, int kind, int depth, int param, struct decl *d,
		   const char *what)
{
	if (g->nent == ROOTS_MAX) {
		limit_hit(g, cur_fn, "roots", ROOTS_MAX);
		return 0;
	}
	struct entry *e = &g->ent[g->nent];
	e->kind = (uint8_t)kind;
	e->depth = (uint16_t)depth;
	e->param = (uint16_t)param;
	e->decl = d;
	e->what = what;
	return g->nent++;
}

static int static_ent(struct cfg *g, struct decl *d)
{
	for (int i = 0; i < g->nent; i++)
		if (g->ent[i].kind == E_STATIC && g->ent[i].decl == d)
			return i;
	return new_ent(g, E_STATIC, 0, 0, d, NULL);
}

/* Messages name roots this way (a rotating buffer, like tys()). */
static const char *desc(struct cfg *g, int i)
{
	static char buf[6][160];
	static int k;
	char *b = buf[k = (k + 1) % 6];
	struct entry *e = &g->ent[i];
	const char *nm = e->decl && e->decl->name ? e->decl->name : "?";
	switch (e->kind) {
	case E_ANY: return "a static";
	case E_STATIC:
		snprintf(b, sizeof buf[0], "%s '%s'", e->decl && e->decl->kind == DK_CONST ? "constant"
			 : "static", nm);
		return b;
	case E_PARG: snprintf(b, sizeof buf[0], "the target of parameter '%s'", nm); return b;
	case E_PCONT: snprintf(b, sizeof buf[0], "data behind parameter '%s'", nm); return b;
	case E_LOCAL:
		snprintf(b, sizeof buf[0], "%s '%s'", e->decl && e->decl->kind == DK_PARAM
			 ? "parameter" : "local", nm);
		return b;
	default:
		return e->what;
	}
}

static struct sym sym_of(struct cfg *g, int i, int in)
{
	struct entry *e = &g->ent[i];
	struct sym s = {0, (uint8_t)in, 0, NULL};
	switch (e->kind) {
	case E_PARG: s.kind = SY_PARG; s.param = e->param; break;
	case E_PCONT: s.kind = SY_PCONT; s.param = e->param; break;
	case E_STATIC: s.kind = SY_STATIC; s.decl = e->decl; break;
	default: s.kind = SY_ANY; break;
	}
	return s;
}

static int sym_eq(const struct sym *a, const struct sym *b)
{
	return a->kind == b->kind && a->in == b->in && a->param == b->param && a->decl == b->decl;
}

static void summary_full(struct rfn *F)
{
	if (F->full)
		return;
	F->full = 1;
	error_at(F->fn->nsp, "the root summary of '%s' is too large (limit %d entries per list)",
		 F->fn->name, ROOTS_MAX_SUMMARY);
}

static void add_ret(struct rctx *R, struct rfn *F, struct sym s)
{
	struct summary *S = F->s;
	for (uint32_t i = 0; i < S->nret; i++)
		if (sym_eq(&S->ret[i], &s))
			return;
	if (S->nret == ROOTS_MAX_SUMMARY) {
		summary_full(F);
		return;
	}
	S->ret[S->nret++] = s;
	R->changed = 1;
}

static void add_entry(struct rctx *R, struct rfn *F, struct sentry *list, uint32_t *n,
		      struct sentry e, int with_b)
{
	for (uint32_t i = 0; i < *n; i++)
		if (sym_eq(&list[i].a, &e.a) && (!with_b || sym_eq(&list[i].b, &e.b)) &&
		    list[i].why == e.why)
			return;
	if (*n == ROOTS_MAX_SUMMARY) {
		summary_full(F);
		return;
	}
	list[(*n)++] = e;
	R->changed = 1;
}

/* ---- 3. lowering --------------------------------------------------------- */

struct lloop {
	struct lloop *up;
	int head, exit, res, depth;
};

struct lctx {
	struct rctx *R;
	struct rfn *F;
	struct cfg *g;
	int cur, depth;
	struct lloop *loop;
	struct { struct decl *d; int depth, ent; } loc[ROOTS_MAX_LOCALS];
	uint32_t nloc;
};

static int lv(struct lctx *L, struct node *x);
static int lv_or_loc(struct lctx *L, struct node *x, int *isplace);
static int lblock(struct lctx *L, struct node *x, int esc);
static void bind_pat(struct lctx *L, struct node *p, int v, int l);

static int new_block(struct lctx *L)
{
	struct cfg *g = L->g;
	if (g->nb == ROOTS_MAX_BLOCKS) {
		limit_hit(g, L->F->fn, "blocks", ROOTS_MAX_BLOCKS);
		return L->cur;
	}
	g->b = grow(&L->R->a, g->b, g->nb, &g->capb, sizeof *g->b);
	memset(&g->b[g->nb], 0, sizeof g->b[0]);
	return (int)g->nb++;
}

static void edge(struct lctx *L, int from, int to)
{
	struct blk *b = &L->g->b[from];
	for (uint32_t i = 0; i < b->nsucc; i++)
		if (b->succ[i] == to)
			return;
	b->succ = grow(&L->R->a, b->succ, b->nsucc, &b->capsucc, sizeof *b->succ);
	b->succ[b->nsucc++] = to;
}

/* Code after return, break, continue or a call that never returns. */
static void dead(struct lctx *L)
{
	L->cur = new_block(L);
}

static void cross(struct lctx *L, int t)
{
	struct cfg *g = L->g;
	if (g->tslot[t] < 0)
		g->tslot[t] = new_ent(g, E_HIDDEN, L->depth, 0, NULL, "a temporary");
}

static int new_temp(struct lctx *L)
{
	struct cfg *g = L->g;
	if (g->ntemps == ROOTS_MAX_TEMPS) {
		limit_hit(g, L->F->fn, "temporaries", ROOTS_MAX_TEMPS);
		return -1;
	}
	uint32_t cap = g->captemps, n = (uint32_t)g->ntemps;
	g->tblk = grow(&L->R->a, g->tblk, n, &cap, sizeof(int));
	cap = g->captemps;
	g->top = grow(&L->R->a, g->top, n, &cap, sizeof(int));
	cap = g->captemps;
	g->tslot = grow(&L->R->a, g->tslot, n, &cap, sizeof(int));
	g->captemps = cap;
	g->tblk[n] = g->top[n] = g->tslot[n] = -1;
	return g->ntemps++;
}

/* Appends an op to the current block; returns its index there. Op
 * pointers are not kept across emits (the array grows). */
static uint32_t emit(struct lctx *L, int k, span sp)
{
	struct blk *b = &L->g->b[L->cur];
	b->ops = grow(&L->R->a, b->ops, b->n, &b->cap, sizeof *b->ops);
	struct op *o = &b->ops[b->n];
	memset(o, 0, sizeof *o);
	o->k = (uint8_t)k;
	o->dst = o->a = o->b = o->ent = -1;
	o->sp = sp;
	return b->n++;
}

static struct op *opat(struct lctx *L, uint32_t i)
{
	return &L->g->b[L->cur].ops[i];
}

static void use_temp(struct lctx *L, int t)
{
	if (t >= 0 && L->g->tblk[t] != L->cur)
		cross(L, t);
}

static void def_temp(struct lctx *L, int t, uint32_t at)
{
	struct cfg *g = L->g;
	if (t < 0)
		return;
	if (g->tblk[t] < 0) {
		g->tblk[t] = L->cur;
		g->top[t] = (int)at;
	} else if (g->tblk[t] != L->cur) {
		cross(L, t);
	}
}

static int e_set(struct lctx *L, span sp, const rset *c, int a, int b, int into)
{
	int dst = into >= 0 ? into : new_temp(L);
	if (dst < 0)
		return -1;
	use_temp(L, a);
	use_temp(L, b);
	uint32_t i = emit(L, O_SET, sp);
	struct op *o = opat(L, i);
	if (c)
		o->c = *c;
	o->a = a;
	o->b = b;
	o->dst = dst;
	def_temp(L, dst, i);
	return dst;
}

static int e_union(struct lctx *L, span sp, int a, int b)
{
	if (a < 0)
		return b;
	if (b < 0 || a == b)
		return a;
	return e_set(L, sp, NULL, a, b, -1);
}

static int e_root(struct lctx *L, span sp, int ent, int in)
{
	rset c = rs_none;
	rs_put(&c, ent, in);
	return e_set(L, sp, &c, -1, -1, -1);
}

static int e_unary(struct lctx *L, int k, span sp, int a, int flag)
{
	if (a < 0)
		return -1;
	int dst = new_temp(L);
	if (dst < 0)
		return -1;
	use_temp(L, a);
	uint32_t i = emit(L, k, sp);
	struct op *o = opat(L, i);
	o->a = a;
	o->dst = dst;
	o->flag = (uint8_t)flag;
	def_temp(L, dst, i);
	return dst;
}

static int e_interior(struct lctx *L, span sp, int a)
{
	return e_unary(L, O_INTERIOR, sp, a, 0);
}

/* Loads what the locations in a hold, as a value of type t. */
static int e_load(struct lctx *L, span sp, int a, const struct type *t)
{
	int k = store_kind(t);
	return e_unary(L, O_LOAD, sp, a, k == 1 ? LD_LINK : k == 2 ? LD_UNKNOWN : LD_PLAIN);
}

static void e_check(struct lctx *L, span sp, int a, int flag)
{
	if (a < 0)
		return;
	use_temp(L, a);
	uint32_t i = emit(L, O_LOAD, sp);
	opat(L, i)->a = a;
	opat(L, i)->flag = (uint8_t)flag;
}

static void e_def(struct lctx *L, span sp, int ent, int v)
{
	use_temp(L, v);
	uint32_t i = emit(L, O_DEF, sp);
	opat(L, i)->ent = ent;
	opat(L, i)->a = v;
}

static void e_store(struct lctx *L, span sp, int locs, int v, int strong, int link)
{
	if (strong < 0 && (locs < 0 || v < 0))
		return;  /* a weak store of nothing changes nothing */
	use_temp(L, locs);
	use_temp(L, v);
	uint32_t i = emit(L, O_STORE, sp);
	struct op *o = opat(L, i);
	o->a = locs;
	o->b = v;
	o->ent = strong;
	o->flag = (uint8_t)link;
}

static void e_site(struct lctx *L, struct node *at, int locs)
{
	if (locs < 0)
		return;
	use_temp(L, locs);
	uint32_t i = emit(L, O_SITE, at->sp);
	opat(L, i)->a = locs;
	opat(L, i)->at = at;
}

/* Whether the place x is reached through a reference: a field or element
 * of what a reference (or slice) points to (docs/host.md §13.3). */
static int through_ref(struct node *x, int depth)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	if (!x || depth > 64 || (x->kind != N_MEMBER && x->kind != N_INDEX))
		return 0;
	if (x->kind == N_MEMBER && x->decl)
		return 0;  /* a module's item */
	struct node *base = x->a;
	if (!base || (base->ty && base->ty->kind == TY_TYPE))
		return 0;
	return is_ref(base->ty) || through_ref(base, depth + 1);
}

static void e_trunc(struct lctx *L, span sp, int locs, const char *what)
{
	if (locs < 0)
		return;
	use_temp(L, locs);
	uint32_t i = emit(L, O_TRUNC, sp);
	opat(L, i)->a = locs;
	opat(L, i)->what = what;
}

static void e_ret(struct lctx *L, span sp, int v)
{
	if (v < 0)
		return;
	use_temp(L, v);
	uint32_t i = emit(L, O_RET, sp);
	opat(L, i)->a = v;
}

static void e_escape(struct lctx *L, span sp, int v, int depth, int flag)
{
	if (v < 0)
		return;
	use_temp(L, v);
	uint32_t i = emit(L, O_ESCAPE, sp);
	opat(L, i)->a = v;
	opat(L, i)->ent = depth;
	opat(L, i)->flag = (uint8_t)flag;
}

/* ---- locals -------------------------------------------------------------- */

static struct decl *real_decl(struct decl *d)
{
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	return d;
}

static void declare(struct lctx *L, struct decl *d, int depth)
{
	if (!d)
		return;
	for (uint32_t i = 0; i < L->nloc; i++)
		if (L->loc[i].d == d)
			return;
	if (L->nloc == ROOTS_MAX_LOCALS) {
		limit_hit(L->g, L->F->fn, "locals", ROOTS_MAX_LOCALS);
		return;
	}
	L->loc[L->nloc].d = d;
	L->loc[L->nloc].depth = depth;
	L->loc[L->nloc].ent = -1;
	L->nloc++;
}

static int local_ent(struct lctx *L, struct decl *d)
{
	for (uint32_t i = 0; i < L->nloc; i++)
		if (L->loc[i].d == d) {
			if (L->loc[i].ent < 0)
				L->loc[i].ent = new_ent(L->g, E_LOCAL, L->loc[i].depth, 0, d, NULL);
			return L->loc[i].ent;
		}
	declare(L, d, L->depth > 0 ? L->depth : 1);
	return L->nloc && L->loc[L->nloc - 1].d == d ? local_ent(L, d) : 0;
}

/* The decl a name expression denotes; `self` is the self parameter. */
static struct decl *name_decl(struct lctx *L, struct node *x)
{
	if (x->kind == N_IDENT || x->kind == N_MEMBER)
		return real_decl(x->decl);
	if (x->kind == N_SELF) {
		struct node *fn = L->F->fn;
		for (uint32_t i = 0; i < fn->n; i++)
			if (fn->list[i]->flags & NF_SELF)
				return fn->list[i]->decl;
	}
	return NULL;
}

static int is_bind(struct node *x)
{
	return x->kind == N_IDENT && x->decl && x->decl->kind == DK_LOCAL && x->decl->node &&
	       x->decl->node->kind == N_IDENT && x->decl->node->name == x->name;
}

/* A hidden local of the current scope: a borrowed rvalue lives until the
 * end of the enclosing block. */
static int hidden(struct lctx *L, const char *what)
{
	return new_ent(L->g, E_HIDDEN, L->depth > 0 ? L->depth : 1, 0, NULL, what);
}

/* ---- places and values --------------------------------------------------- */

/* A name bound to a payload field of a variable-mode value (check.c,
 * docs/enums.md §6) holds the reference to the element it was matched
 * through: reading or writing the field reads that reference, so the
 * truncation rule (T1) applies to it. Returns the element's locations. */
static int alias_locs(struct lctx *L, struct decl *d, span sp)
{
	return e_unary(L, O_LOAD, sp, e_root(L, sp, local_ent(L, d), 0), LD_PLAIN);
}

/* For a place expression: a temp holding the set of locations the place
 * is stored in (*isplace = 1). Otherwise its value (*isplace = 0). */
static int lv_or_loc(struct lctx *L, struct node *x, int *isplace)
{
	*isplace = 0;
	if (!x)
		return -1;
	switch (x->kind) {
	case N_PAREN:
		return lv_or_loc(L, x->a, isplace);
	case N_IDENT: case N_SELF: case N_MEMBER: {
		struct decl *d = name_decl(L, x);
		if (d && d->payload) {  /* the payload's locations (docs/enums.md §6) */
			*isplace = 1;
			return alias_locs(L, d, x->sp);
		}
		if (d && (d->kind == DK_LOCAL || d->kind == DK_PARAM)) {
			*isplace = 1;
			return e_root(L, x->sp, local_ent(L, d), 0);
		}
		if (d && (d->kind == DK_STATIC || d->kind == DK_CONST)) {
			*isplace = 1;
			return e_root(L, x->sp, static_ent(L->g, d), 0);
		}
		if (d || x->kind != N_MEMBER)
			return -1;
		struct node *base = x->a;
		if (base->ty && base->ty->kind == TY_TYPE)
			return -1;  /* Enum.Variant, Type.item */
		if (is_ref(base->ty)) {
			*isplace = 1;
			return lv(L, base);
		}
		return lv_or_loc(L, base, isplace);
	}
	case N_INDEX: {
		struct node *base = x->a;
		int t, bp = 0;
		if (is_ref(base->ty)) {
			t = lv(L, base);
			bp = 1;
		} else {
			t = lv_or_loc(L, base, &bp);
		}
		lv(L, x->b);
		if (!bp)
			return t;
		*isplace = 1;
		return shrinkable(base->ty) ? e_interior(L, x->sp, t) : t;
	}
	default:
		return lv(L, x);
	}
}

/* The root of a link read from x (a field or element) stored at locs:
 * the pool its type names, else the array that holds it. */
static int link_root(struct lctx *L, struct node *x, int locs)
{
	struct type *bt = x->kind == N_MEMBER ? strip(x->a->ty) : NULL;
	if (bt && bt->kind == TY_STRUCT && bt->decl && bt->decl->node) {
		struct node *s = bt->decl->node;
		for (uint32_t i = 0; i < s->n; i++) {
			struct node *f = s->list[i];
			if (f->kind != N_FIELD || f->name != x->name)
				continue;
			struct node *tn = f->a;
			while (tn && tn->kind == N_TY_OPT)
				tn = tn->a;
			struct decl *pd = tn && tn->kind == N_TY_REF && tn->d ? real_decl(tn->d->decl)
				: NULL;
			if (pd && (pd->kind == DK_STATIC || pd->kind == DK_LOCAL || pd->kind == DK_PARAM))
				return e_root(L, x->sp, pd->kind == DK_STATIC ? static_ent(L->g, pd)
					      : local_ent(L, pd), 1);
		}
	}
	return e_interior(L, x->sp, locs);
}

/* The value of type t stored at locs (read by x): what the locations
 * hold, and for a link also the pool it points into. */
static int load_place(struct lctx *L, struct node *x, int locs, struct type *t)
{
	int v = e_load(L, x->sp, locs, t);
	if (link_only(t)) {
		/* A pool link names its pool in its type (Pool, docs/bytes.md
		 * §5.1): wherever it is read from, that is its root. */
		struct type *u = t && t->kind == TY_OPTION ? t->a : t;
		struct decl *pd = u && u->kind == TY_REF && (u->flags & REF_POOL) ? real_decl(u->decl)
			: NULL;
		if (pd && pd->kind == DK_STATIC)
			return e_union(L, x->sp, v, e_root(L, x->sp, static_ent(L->g, pd), 1));
		v = e_union(L, x->sp, v, link_root(L, x, locs));
	}
	return v;
}

/* A subject (of let, match, if let): its value and, for a place, where
 * it is stored. */
static void subject(struct lctx *L, struct node *e, int *v, int *l)
{
	int isp;
	int t = lv_or_loc(L, e, &isp);
	if (isp) {
		*l = t;
		*v = has_refs(e->ty) ? load_place(L, e, t, e->ty) : -1;
	} else {
		*l = -1;
		*v = t;
	}
}

/* Where an array's elements are stored, for push/pop/clear/free. */
static int storage(struct lctx *L, struct node *recv)
{
	if (is_ref(recv->ty))
		return lv(L, recv);
	int isp;
	return lv_or_loc(L, recv, &isp);
}

/* ---- calls --------------------------------------------------------------- */

#define MAX_ARGS 64

static struct rfn *find_rfn(struct rctx *R, struct node *fn)
{
	if (!fn || !R->hcap)
		return NULL;
	uint32_t h = (uint32_t)(((uintptr_t)fn >> 4) * 2654435761u) & (R->hcap - 1);
	while (R->hash[h]) {
		if (R->hash[h]->fn == fn)
			return R->hash[h];
		h = (h + 1) & (R->hcap - 1);
	}
	return NULL;
}

/* A function named other than as a callee: a call through a function
 * value may reach it (§4). The program is whole, so this set is complete. */
static void fn_value(struct rctx *R, struct decl *d, span sp)
{
	for (uint32_t i = 0; i < R->nfnval; i++)
		if (R->fnval[i] == d)
			return;
	if (R->nfnval == ROOTS_MAX_FNVALS) {
		if (!R->fnval_full)
			error_at(sp, "too many functions used as values (limit %d)", ROOTS_MAX_FNVALS);
		R->fnval_full = 1;
		return;
	}
	R->fnval[R->nfnval++] = d;
}

/* Every function the program names other than as the callee of a call.
 * The AST is bounded in depth by the parser, so plain recursion is fine. */
static void find_fn_values(struct rctx *R, struct node *x)
{
	if (!x)
		return;
	if (x->kind == N_IDENT || x->kind == N_MEMBER) {
		struct decl *d = real_decl(x->decl);
		if (d && d->kind == DK_FN)
			fn_value(R, d, x->sp);
	}
	if (x->kind == N_CALL && x->a && (x->a->kind == N_IDENT || x->a->kind == N_MEMBER)) {
		struct decl *d = real_decl(x->a->decl);
		if (!d || d->kind != DK_FN)
			find_fn_values(R, x->a);
		else if (x->a->kind == N_MEMBER)
			find_fn_values(R, x->a->a);
	} else {
		find_fn_values(R, x->a);
	}
	find_fn_values(R, x->b);
	find_fn_values(R, x->c);
	find_fn_values(R, x->d);
	for (uint32_t i = 0; i < x->n; i++)
		find_fn_values(R, x->list[i]);
}

/* The function x.name() calls, as the checker found it (find_method). */
static struct decl *method_decl(struct lctx *L, struct type *t, const char *name)
{
	t = strip(t);
	if (!t || (t->kind != TY_STRUCT && t->kind != TY_ENUM) || !t->decl)
		return NULL;
	struct module *mods[2] = {t->decl->mod, L->F->mod};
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

static int is_type_fn(struct node *fn)
{
	return fn->b && fn->b->kind == N_IDENT && !strcmp(fn->b->name, "type");
}

/* An unknown callee: the result may hold anything reachable from the
 * arguments, and statics (§4). */
static int lcallx(struct lctx *L, struct node *x, int *args, uint32_t n)
{
	int dst = has_refs(x->ty) ? new_temp(L) : -1;
	int *a = arena_alloc(&L->R->a, (n ? n : 1) * sizeof(int));
	for (uint32_t i = 0; i < n; i++) {
		a[i] = args[i];
		use_temp(L, args[i]);
	}
	uint32_t i = emit(L, O_CALLX, x->sp);
	struct op *o = opat(L, i);
	o->args = a;
	o->n = n;
	o->dst = dst;
	def_temp(L, dst, i);
	if (x->ty && x->ty->kind == TY_NEVER)
		dead(L);
	return dst;
}

/* A call through a function value: at analysis, the summary of every
 * function of that type used as a value anywhere in the program (§4). */
static int lcallv(struct lctx *L, struct node *x, struct type *fty, int *args, uint32_t n)
{
	int dst = has_refs(x->ty) ? new_temp(L) : -1;
	int *a = arena_alloc(&L->R->a, (n ? n : 1) * sizeof(int));
	for (uint32_t i = 0; i < n; i++) {
		a[i] = args[i];
		use_temp(L, args[i]);
	}
	uint32_t i = emit(L, O_CALLV, x->sp);
	struct op *o = opat(L, i);
	o->args = a;
	o->n = n;
	o->dst = dst;
	o->fty = fty;
	o->what = x->a->kind == N_IDENT || x->a->kind == N_MEMBER ? x->a->name : NULL;
	def_temp(L, dst, i);
	if (x->ty && x->ty->kind == TY_NEVER)
		dead(L);
	return dst;
}

/* A trailing block: it runs any number of times inside the call. Its
 * parameters get whatever the callee can reach from its arguments. */
static int ltrailing(struct lctx *L, struct node *tb, int *slot, uint32_t n)
{
	int pre = L->cur, head = new_block(L), body = new_block(L), after = new_block(L);
	edge(L, pre, head);
	edge(L, head, body);
	edge(L, head, after);
	int pv = -1;
	for (uint32_t i = 0; i < n; i++)
		pv = e_union(L, tb->sp, pv, slot[i]);
	if (pv >= 0) {
		pv = e_union(L, tb->sp, pv, e_interior(L, tb->sp, pv));
		pv = e_union(L, tb->sp, pv, e_load(L, tb->sp, pv, NULL));
	}
	pv = e_union(L, tb->sp, pv, e_root(L, tb->sp, 0, 0));
	L->cur = body;
	L->depth++;
	for (uint32_t i = 0; i < tb->n; i++) {
		struct decl *d = tb->list[i]->decl;
		declare(L, d, L->depth);
		if (d && has_refs(d->ty))
			e_def(L, tb->list[i]->sp, local_ent(L, d), pv);
	}
	int v = tb->a && tb->a->kind == N_BLOCK ? lblock(L, tb->a, 0) : lv(L, tb->a);
	int res = -1;
	if (v >= 0) {
		e_escape(L, tb->sp, v, L->depth, ESC_BLOCK);
		res = new_temp(L);
		if (res >= 0)
			e_set(L, tb->sp, NULL, v, -1, res);
	}
	L->depth--;
	edge(L, L->cur, head);
	L->cur = after;
	return res;
}

/* A call of a function declared in the program: arguments in parameter
 * order (recv first for a method call), then the summary at analysis. */
/* The O_TRUNC of a move (§5): an affine local or parameter moved — taken
 * by value by a call, bound to another name, assigned, or put in a struct
 * literal — and the references into it end there. */
static const char MOVED[] = "a move";

static void move_of(struct lctx *L, struct node *a)
{
	while (a && a->kind == N_PAREN)
		a = a->a;
	if (!a || a->kind != N_IDENT || !a->ty || is_ref(a->ty) || !type_is_affine(a->ty))
		return;
	struct decl *d = name_decl(L, a);
	if (d && !d->payload && (d->kind == DK_LOCAL || d->kind == DK_PARAM))
		e_trunc(L, a->sp, e_root(L, a->sp, local_ent(L, d), 0), MOVED);
}

static void moves(struct lctx *L, struct node *x, struct type *ft, int recv)
{
	for (uint32_t i = 0; ft && i < x->n; i++) {
		struct node *a = x->list[i];
		if (a->kind == N_NAMED_ARG)
			continue;
		struct type *pt = i + (uint32_t)recv < ft->n ? ft->list[i + (uint32_t)recv] : NULL;
		if (pt && !is_ref(pt))
			move_of(L, a);
	}
}

/* hal.host.view and view_mut (docs/os.md §9): a slice of memory the OS
 * mapped, rooted at what its first argument (the handle that owns the
 * mapping) points to, interior, so that moving the handle (os.mmap's
 * unmap) ends it. */
static int host_view(const struct decl *fd)
{
	return fd->mod && !strcmp(fd->mod->name, "hal.host") && fd->name &&
	       (!strcmp(fd->name, "view") || !strcmp(fd->name, "view_mut"));
}

static int lapply(struct lctx *L, struct node *x, struct decl *fd, struct node *recv, int spawn)
{
	struct node *fnode = fd->node;
	if (host_view(fd) && x->n == 3 && !recv) {
		int owner = lv(L, x->list[0]);
		lv(L, x->list[1]);
		lv(L, x->list[2]);
		return owner < 0 ? -1 : e_interior(L, x->sp, owner);
	}
	struct type *ft = fd->ty && fd->ty->kind == TY_FN ? fd->ty : NULL;
	uint32_t np = fnode->n < MAX_ARGS ? fnode->n : MAX_ARGS;
	int slot[MAX_ARGS], extra[MAX_ARGS];
	uint32_t nextra = 0, pos = 0;
	for (uint32_t j = 0; j < MAX_ARGS; j++)
		slot[j] = -2;
	if (recv) {
		struct type *pt = ft && ft->n ? ft->list[0] : NULL;
		int t;
		if (is_ref(pt) && !is_ref(recv->ty)) {  /* auto-borrow */
			int isp;
			t = lv_or_loc(L, recv, &isp);
			if (!isp) {
				int h = hidden(L, "a temporary");
				if (t >= 0)
					e_def(L, recv->sp, h, t);
				t = e_root(L, recv->sp, h, 0);
			}
		} else {
			t = lv(L, recv);
		}
		if (np)
			slot[0] = t;
		pos = 1;
	}
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i];
		if (a->kind == N_NAMED_ARG) {
			int v = lv(L, a->a);
			uint32_t j = 0;
			while (j < np && fnode->list[j]->name != a->name)
				j++;
			if (j < np && slot[j] == -2)
				slot[j] = v;
			else if (nextra < MAX_ARGS)
				extra[nextra++] = v;
			continue;
		}
		while (pos < np && slot[pos] != -2)
			pos++;
		int v = lv(L, a);
		if (pos < np)
			slot[pos++] = v;
		else if (nextra < MAX_ARGS)
			extra[nextra++] = v;
	}
	for (uint32_t j = 0; j < np; j++)
		if (slot[j] == -2)
			slot[j] = -1;
	int bv = x->b ? ltrailing(L, x->b, slot, np) : -1;
	struct rfn *f = find_rfn(L->R, fnode);
	if (!f || !fnode->c || is_type_fn(fnode) || np > ROOTS_MAX_PARAMS || nextra) {
		for (uint32_t i = 0; i < nextra && np + i < MAX_ARGS; i++)
			slot[np + i] = extra[i];
		int r = lcallx(L, x, slot, np + (nextra < MAX_ARGS - np ? nextra : 0));
		moves(L, x, ft, recv != NULL);
		return e_union(L, x->sp, r, bv);
	}
	int dst = has_refs(x->ty) ? new_temp(L) : -1;
	int *args = arena_alloc(&L->R->a, (np ? np : 1) * sizeof(int));
	for (uint32_t j = 0; j < np; j++) {
		args[j] = slot[j];
		use_temp(L, slot[j]);
	}
	uint32_t i = emit(L, O_CALL, x->sp);
	struct op *o = opat(L, i);
	o->args = args;
	o->n = np;
	o->callee = f;
	o->what = fd->name;
	o->dst = dst;
	o->flag = (uint8_t)((fnode->flags & NF_ASYNC) != 0);
	def_temp(L, dst, i);
	int res = e_union(L, x->sp, dst, bv);
	if (!spawn)
		moves(L, x, ft, recv != NULL);
	if (spawn) {
		i = emit(L, O_SPAWN, x->sp);
		o = opat(L, i);
		o->args = args;
		o->n = np;
		/* The spawn's Result: its Busy hands the arguments back. */
		for (uint32_t j = 0; j < np; j++)
			res = e_union(L, x->sp, res, slot[j]);
	}
	if (x->ty && x->ty->kind == TY_NEVER)
		dead(L);
	return res;
}

static int args_union(struct lctx *L, struct node *x, int v)
{
	for (uint32_t i = 0; i < x->n; i++)
		v = e_union(L, x->sp, v, lv(L, x->list[i]));
	return v;
}

/* r.or_else { e => body } on a Result: the block runs at most once, with
 * e (the error) holding what r holds; the value is r's Ok part. */
static int lor_else(struct lctx *L, struct node *x)
{
	struct node *tb = x->b;
	int rv = lv(L, x->a->a);
	int pre = L->cur, body = new_block(L), after = new_block(L);
	edge(L, pre, body);
	edge(L, pre, after);
	L->cur = body;
	L->depth++;
	for (uint32_t i = 0; i < tb->n; i++) {
		struct decl *d = tb->list[i]->decl;
		declare(L, d, L->depth);
		if (d && has_refs(d->ty) && rv >= 0)
			e_def(L, tb->list[i]->sp, local_ent(L, d), rv);
	}
	if (tb->a && tb->a->kind == N_BLOCK)
		lblock(L, tb->a, 0);
	else
		lv(L, tb->a);
	L->depth--;
	edge(L, L->cur, after);
	L->cur = after;
	return keep(x->ty, rv);
}

static int lmethod(struct lctx *L, struct node *x, int spawn)
{
	struct node *callee = x->a, *recv = callee->a;
	const char *m = callee->name;
	struct type *t = strip(recv->ty);
	if (is_or_else(x))
		return lor_else(L, x);
	if (t && (t->kind == TY_STRUCT || t->kind == TY_ENUM)) {
		struct decl *md = method_decl(L, t, m);
		if (md)
			return lapply(L, x, md, recv, spawn);
		lv(L, recv);  /* .leak() */
		args_union(L, x, -1);
		return -1;
	}
	int arr = t && t->kind == TY_ARRAY;
	if (!t || arr || t->kind == TY_ERROR || t->kind == TY_OPAQUE || t->kind == TY_GENERIC) {
		int push = !strcmp(m, "push"), pop = !strcmp(m, "pop");
		if (push || pop || !strcmp(m, "clear") || (!arr && !strcmp(m, "free"))) {
			int locs = storage(L, recv);
			int v = args_union(L, x, -1);
			if (push) {
				e_store(L, x->sp, locs, v, -1, x->n ? store_kind(x->list[0]->ty) : 0);
				/* Pool.push returns a link into the pool */
				return arr || !has_refs(x->ty) ? -1 : e_interior(L, x->sp, locs);
			}
			int res = pop && has_refs(x->ty) ? load_place(L, x, locs, x->ty) : -1;
			e_trunc(L, callee->nsp, locs, m);
			return res;
		}
		if (arr && (!strcmp(m, "len") || !strcmp(m, "is_empty"))) {
			lv(L, recv);
			return -1;
		}
		if (arr && !strcmp(m, "as_str"))
			return e_interior(L, x->sp, storage(L, recv));
		int args[MAX_ARGS];
		uint32_t n = 0;
		args[n++] = lv(L, recv);
		for (uint32_t i = 0; i < x->n && n < MAX_ARGS; i++)
			args[n++] = lv(L, x->list[i]);
		if (x->b)
			ltrailing(L, x->b, args, n);
		return lcallx(L, x, args, n);
	}
	/* Option, Result, futures, handles, numbers: parts of the receiver
	 * and the arguments. */
	int v = args_union(L, x, lv(L, recv));
	return keep(x->ty, v);
}

static int lcall(struct lctx *L, struct node *x, int spawn)
{
	struct node *callee = x->a;
	struct decl *cd = (callee->kind == N_IDENT || callee->kind == N_MEMBER)
		? real_decl(callee->decl) : NULL;
	if (cd && cd->kind == DK_BUILTIN)  /* Some, Ok, Err */
		return keep(x->ty, args_union(L, x, -1));
	if (callee->kind == N_MEMBER && !cd) {
		if (callee->a->ty && callee->a->ty->kind == TY_TYPE)  /* variants, Pool.new() */
			return keep(x->ty, args_union(L, x, -1));
		return lmethod(L, x, spawn);
	}
	if (cd && cd->kind == DK_FN && cd->node && cd->node->kind == N_FN)
		return lapply(L, x, cd, NULL, spawn);
	if (callee->kind != N_IDENT && callee->kind != N_MEMBER)
		lv(L, callee);
	int args[MAX_ARGS];
	uint32_t n = 0;
	for (uint32_t i = 0; i < x->n && n < MAX_ARGS; i++) {
		struct node *a = x->list[i];
		args[n++] = lv(L, a->kind == N_NAMED_ARG ? a->a : a);
	}
	if (x->b) {
		int bv = ltrailing(L, x->b, args, n);
		if (n < MAX_ARGS)
			args[n++] = bv;
	}
	if (callee->ty && callee->ty->kind == TY_FN && !x->b && n <= ROOTS_MAX_PARAMS)
		return lcallv(L, x, callee->ty, args, n);
	return lcallx(L, x, args, n);
}

/* ---- statements and control flow ----------------------------------------- */

static int is_value_stmt(struct node *s)
{
	return s->kind != N_BINDING && s->kind != N_ASSIGN && s->kind != N_WHILE &&
	       s->kind != N_FOR && s->kind != N_OPAQUE;
}

/* A block: one scope deeper. With esc, its value may not refer to what
 * it declares (S3). */
static int lblock(struct lctx *L, struct node *x, int esc)
{
	L->depth++;
	int v = -1;
	struct node *last = x;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *s = x->list[i];
		if (i + 1 == x->n && is_value_stmt(s)) {
			v = lv(L, s);
			last = s;
		} else {
			lv(L, s);
		}
	}
	v = keep(x->ty, v);
	if (esc)
		e_escape(L, last->sp, v, L->depth, ESC_BLOCK);
	L->depth--;
	return v;
}

/* Where an arm's value comes from, for messages: its tail expression. */
static span tail_sp(struct node *x)
{
	if (x->kind == N_BLOCK && x->n && is_value_stmt(x->list[x->n - 1]))
		return tail_sp(x->list[x->n - 1]);
	return x->sp;
}

/* An arm body (if, match, select): its scope is checked by the caller. */
static int lbody(struct lctx *L, struct node *x)
{
	if (x && x->kind == N_BLOCK)
		return lblock(L, x, 0);
	return lv(L, x);
}

static void bind_one(struct lctx *L, struct decl *d, span sp, int v)
{
	if (!d)
		return;
	declare(L, d, L->depth);
	if (has_refs(d->ty) || d->payload)
		e_def(L, sp, local_ent(L, d), v);
}

/* Binds the names in a pattern matched against a value v stored at l
 * (-1: not a place). Destructuring through a reference reads behind it. */
static void bind_pat(struct lctx *L, struct node *p, int v, int l)
{
	if (!p)
		return;
	switch (p->kind) {
	case N_IDENT:
		if (is_bind(p))
			bind_one(L, p->decl, p->sp, v);
		return;
	case N_PAREN:
		bind_pat(L, p->a, v, l);
		return;
	case N_BINARY:
		if (p->op == TOK_PIPE) {
			bind_pat(L, p->a, v, l);
			bind_pat(L, p->b, v, l);
		}
		return;
	case N_TUPLE: case N_ARRAY: case N_CALL: case N_STRUCT_LIT: {
		int cv = v, cl = l;
		if (is_ref(p->ty)) {
			cl = v;
			cv = e_load(L, p->sp, v, p->ty->a);
		}
		/* payload fields of a variable-mode value: names hold the
		 * reference (the element's locations, cl) */
		int vm = is_ref(p->ty) && strip(p->ty)->kind == TY_ENUM && (strip(p->ty)->flags & ENUM_VAR);
		for (uint32_t i = 0; i < p->n; i++) {
			struct node *e = p->list[i];
			struct node *q = e->kind == N_FIELD_INIT ? e->a : e;
			while (q && q->kind == N_PAREN)
				q = q->a;
			if (vm && ((q && is_bind(q) && q->decl->payload) ||
				   (e->kind == N_FIELD_INIT && !e->a && e->decl && e->decl->payload))) {
				bind_one(L, q ? q->decl : e->decl, e->sp, cl);
				continue;
			}
			if (p->kind == N_STRUCT_LIT) {
				if (e->kind != N_FIELD_INIT)
					continue;
				if (e->a)
					bind_pat(L, e->a, cv, cl);
				else
					bind_one(L, e->decl, e->sp, cv);
			} else if (e->kind == N_REST) {
				if (!e->decl)
					continue;
				int src = cl >= 0 ? cl : cv;  /* the rest borrows the array */
				declare(L, e->decl, L->depth);
				if (has_refs(e->decl->ty))
					e_def(L, e->sp, local_ent(L, e->decl),
					      shrinkable(p->ty) ? e_interior(L, e->sp, src) : src);
			} else {
				bind_pat(L, e, cv, cl);
			}
		}
		return;
	}
	default:
		return;
	}
}

static int lif(struct lctx *L, struct node *x)
{
	struct node *c = x->a;
	int sv = -1, sl = -1, letc = c->kind == N_LET_COND;
	if (letc)
		subject(L, c->b, &sv, &sl);
	else
		lv(L, c);
	int want = x->c && has_refs(x->ty);
	int res = want ? new_temp(L) : -1;
	int pre = L->cur, tb = new_block(L), eb = new_block(L), jb = new_block(L);
	edge(L, pre, tb);
	edge(L, pre, eb);
	L->cur = tb;
	L->depth++;
	if (letc)
		bind_pat(L, c->a, sv, sl);
	int v = lbody(L, x->b);
	if (res >= 0 && v >= 0) {
		e_escape(L, tail_sp(x->b), v, L->depth, ESC_ARM);
		e_set(L, x->b->sp, NULL, v, -1, res);
	}
	L->depth--;
	edge(L, L->cur, jb);
	L->cur = eb;
	if (x->c) {
		L->depth++;
		v = lbody(L, x->c);
		if (res >= 0 && v >= 0) {
			e_escape(L, tail_sp(x->c), v, L->depth, ESC_ARM);
			e_set(L, x->c->sp, NULL, v, -1, res);
		}
		L->depth--;
	}
	edge(L, L->cur, jb);
	L->cur = jb;
	return res;
}

static int lmatch(struct lctx *L, struct node *x)
{
	int sel = x->kind == N_SELECT;
	int sv = -1, sl = -1;
	if (!sel)
		subject(L, x->a, &sv, &sl);
	int res = has_refs(x->ty) ? new_temp(L) : -1;
	int pre = L->cur, jb = new_block(L);
	int *ab = arena_alloc(&L->R->a, (x->n ? x->n : 1) * sizeof(int));
	for (uint32_t i = 0; i < x->n; i++) {
		ab[i] = new_block(L);
		edge(L, pre, ab[i]);
	}
	if (!x->n)
		edge(L, pre, jb);
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *arm = x->list[i];
		L->cur = ab[i];
		L->depth++;
		int av = sv, al = sl;
		if (sel) {
			av = keep(arm->a ? arm->a->ty : NULL, lv(L, arm->b));
			al = -1;
		}
		bind_pat(L, arm->a, av, al);
		if (!sel && arm->b) {  /* a guard that fails goes on to the next arm */
			lv(L, arm->b);
			int body = new_block(L);
			edge(L, L->cur, body);
			edge(L, L->cur, i + 1 < x->n ? ab[i + 1] : jb);
			L->cur = body;
		}
		int v = lbody(L, arm->c);
		if (res >= 0 && v >= 0) {
			e_escape(L, tail_sp(arm->c), v, L->depth, ESC_ARM);
			e_set(L, arm->c->sp, NULL, v, -1, res);
		}
		L->depth--;
		edge(L, L->cur, jb);
	}
	L->cur = jb;
	return res;
}

static void loop_body(struct lctx *L, struct node *body, struct lloop *lp)
{
	lp->up = L->loop;
	L->loop = lp;
	lbody(L, body);
	L->loop = lp->up;
	edge(L, L->cur, lp->head);
}

static int lwhile(struct lctx *L, struct node *x)
{
	int pre = L->cur, head = new_block(L);
	edge(L, pre, head);
	L->cur = head;
	struct node *c = x->a;
	int sv = -1, sl = -1, letc = c->kind == N_LET_COND;
	if (letc)
		subject(L, c->b, &sv, &sl);
	else
		lv(L, c);
	int body = new_block(L), exit = new_block(L);
	edge(L, L->cur, body);
	edge(L, L->cur, exit);
	L->cur = body;
	L->depth++;
	if (letc)
		bind_pat(L, c->a, sv, sl);
	struct lloop lp = {NULL, head, exit, -1, L->depth};
	loop_body(L, x->b, &lp);
	L->depth--;
	L->cur = exit;
	return -1;
}

static int lloop_(struct lctx *L, struct node *x)
{
	int pre = L->cur, head = new_block(L), exit = new_block(L);
	edge(L, pre, head);
	L->cur = head;
	L->depth++;
	struct lloop lp = {NULL, head, exit, has_refs(x->ty) ? new_temp(L) : -1, L->depth};
	loop_body(L, x->a, &lp);
	L->depth--;
	L->cur = exit;
	return lp.res;
}

/* for x in a: the elements are read from a's storage, and a shrinkable a
 * stays borrowed for the whole loop (T2). */
static int lfor(struct lctx *L, struct node *x)
{
	struct node *it = x->b;
	int isp;
	int t = lv_or_loc(L, it, &isp);
	int elocs = -1, evals = -1;
	struct type *s = strip(it->ty);
	if (s && s->kind == TY_RANGE) {
		/* integers */
	} else if (isp) {
		elocs = is_ref(it->ty) ? e_load(L, it->sp, t, it->ty) : t;
	} else if (is_ref(it->ty)) {
		elocs = t;
	} else {
		evals = t;
	}
	int slot = -1;
	if (elocs >= 0 && shrinkable(it->ty)) {
		slot = hidden(L, "the loop");
		e_def(L, it->sp, slot, e_interior(L, it->sp, elocs));
	}
	struct type *et = x->a ? x->a->ty : NULL;
	int seq = s && s->kind == TY_ARRAY && s->a && s->a->kind == TY_ENUM &&
		  (s->a->flags & ENUM_VAR);
	int ev = elocs >= 0 && has_refs(et) && !seq ? load_place(L, it, elocs, et) : evals;
	int iref = slot >= 0 ? e_root(L, it->sp, slot, 0) : -1;
	int pre = L->cur, head = new_block(L), body = new_block(L), exit = new_block(L);
	edge(L, pre, head);
	L->cur = head;
	e_check(L, it->sp, iref, LD_ITER);
	edge(L, head, body);
	edge(L, head, exit);
	L->cur = body;
	L->depth++;
	if (seq)  /* each element: a reference into the array (docs/enums.md §6) */
		ev = elocs >= 0 ? e_interior(L, it->sp, elocs) : -1;
	bind_pat(L, x->a, ev, elocs >= 0 ? e_interior(L, it->sp, elocs) : -1);
	struct lloop lp = {NULL, head, exit, -1, L->depth};
	loop_body(L, x->c, &lp);
	L->depth--;
	L->cur = exit;
	return -1;
}

static void lassign(struct lctx *L, struct node *x)
{
	struct node *a = x->a;
	if (x->op != TOK_EQ) {  /* += and friends: integers */
		lv(L, x->b);
		int isp;
		int locs = lv_or_loc(L, a, &isp);
		if (isp && (through_ref(a, 0) || is_ref(a->ty)))
			e_site(L, x, locs);
		return;
	}
	int v = lv(L, x->b);
	move_of(L, x->b);
	struct type *ta = a->ty, *tb = x->b->ty;
	/* r = v for r: &mut T rebinds r when v is a reference, and stores
	 * through it when v is a T (check.c, assign); for r: &mut &U a &U is
	 * the T. */
	int through = is_ref(ta) && tb && tb->kind != TY_ERROR &&
		      (tb->kind != TY_REF || (is_ref(ta->a) && tb->a == ta->a->a));
	if (through) {
		int locs = lv(L, a);
		e_store(L, x->b->sp, locs, v, -1, store_kind(tb));
		e_site(L, x, locs);
		return;
	}
	if (!has_refs(ta)) {
		int isp;
		int locs = lv_or_loc(L, a, &isp);
		if (isp && through_ref(a, 0))
			e_site(L, x, locs);
		return;
	}
	struct node *t = a;
	while (t->kind == N_PAREN)
		t = t->a;
	struct decl *d = name_decl(L, t);
	if (d && (d->kind == DK_LOCAL || d->kind == DK_PARAM)) {
		e_store(L, x->b->sp, -1, v, local_ent(L, d), store_kind(tb));
		return;
	}
	int isp;
	int locs = lv_or_loc(L, a, &isp);
	if (isp)
		e_store(L, x->b->sp, locs, v, -1, store_kind(tb));
	if (isp && through_ref(a, 0))
		e_site(L, x, locs);
}

static int lbinary(struct lctx *L, struct node *x)
{
	if (x->op == TOK_AND_AND || x->op == TOK_OR_OR) {
		lv(L, x->a);
		int pre = L->cur, rhs = new_block(L), jb = new_block(L);
		edge(L, pre, rhs);
		edge(L, pre, jb);
		L->cur = rhs;
		lv(L, x->b);
		edge(L, L->cur, jb);
		L->cur = jb;
		return -1;
	}
	int a = lv(L, x->a), b = lv(L, x->b);
	return keep(x->ty, e_union(L, x->sp, a, b));
}

static int lunary(struct lctx *L, struct node *x)
{
	if (x->op == TOK_AMP) {
		if (x->a->kind == N_STRING || x->a->kind == N_BYTES)
			return -1;
		int isp;
		int t = lv_or_loc(L, x->a, &isp);
		if (isp)
			return t;
		int h = hidden(L, "a temporary");
		if (t >= 0)
			e_def(L, x->sp, h, t);
		return e_root(L, x->sp, h, 0);
	}
	return keep(x->ty, lv(L, x->a));
}

static int lv(struct lctx *L, struct node *x)
{
	if (!x)
		return -1;
	switch (x->kind) {
	case N_INT: case N_DECIMAL: case N_STRING: case N_BYTE: case N_BYTES: case N_BOOL:
	case N_UNDEFINED: case N_OPAQUE: case N_TRAILING: case N_ERROR:
		return -1;
	case N_IDENT: case N_SELF: {
		struct decl *d = name_decl(L, x);
		if (d && d->payload) {  /* a payload field: read through its reference */
			int t = alias_locs(L, d, x->sp);
			return has_refs(x->ty) ? load_place(L, x, t, x->ty) : -1;
		}
		if (!d || !has_refs(x->ty))
			return -1;
		if (d->kind == DK_LOCAL || d->kind == DK_PARAM)
			return e_load(L, x->sp, e_root(L, x->sp, local_ent(L, d), 0), x->ty);
		if (d->kind == DK_STATIC || d->kind == DK_CONST)
			return e_root(L, x->sp, 0, 0);
		return -1;
	}
	case N_PAREN:
		return lv(L, x->a);
	case N_MEMBER: case N_INDEX: {
		int isp;
		int t = lv_or_loc(L, x, &isp);
		if (!has_refs(x->ty))
			return -1;
		return isp ? load_place(L, x, t, x->ty) : t;
	}
	case N_TUPLE: case N_ARRAY:
		return keep(x->ty, args_union(L, x, -1));
	case N_ARRAY_REPEAT:
		return keep(x->ty, lv(L, x->a));
	case N_STRUCT_LIT: {
		int v = -1;
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_FIELD_INIT)
				v = e_union(L, x->sp, v, lv(L, x->list[i]->a));
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_FIELD_INIT)
				move_of(L, x->list[i]->a);
		return keep(x->ty, v);
	}
	case N_FIELD_INIT: case N_NAMED_ARG:
		return lv(L, x->a);
	case N_BINARY:
		return lbinary(L, x);
	case N_UNARY:
		return lunary(L, x);
	case N_CAST:
		return keep(x->ty, lv(L, x->a));
	case N_RANGE:
		lv(L, x->a);
		lv(L, x->b);
		return -1;
	case N_TRY: {  /* e?: the error goes back to the caller (S2) */
		int v = lv(L, x->a);
		if (v >= 0) {
			int pre = L->cur, rb = new_block(L), cb = new_block(L);
			edge(L, pre, rb);
			edge(L, pre, cb);
			L->cur = rb;
			e_ret(L, x->sp, v);
			L->cur = cb;
		}
		return keep(x->ty, v);
	}
	case N_CALL:
		return lcall(L, x, 0);
	case N_SPAWN:  /* Result<Handle, Busy>: the Busy holds the arguments */
		return keep(x->ty, x->a && x->a->kind == N_CALL ? lcall(L, x->a, 1) : lv(L, x->a));
	case N_BLOCK:
		return lblock(L, x, 1);
	case N_BINDING: {
		if (x->op == TOK_KW_STATIC || x->op == TOK_KW_CONST)
			return -1;  /* evaluated at compile time */
		int sv = -1, sl = -1;
		if (x->c)
			subject(L, x->c, &sv, &sl);
		bind_pat(L, x->a, sv, sl);
		move_of(L, x->c);
		return -1;
	}
	case N_ASSIGN:
		lassign(L, x);
		return -1;
	case N_RETURN: {
		int v = lv(L, x->a);
		e_ret(L, x->sp, v);
		dead(L);
		return -1;
	}
	case N_BREAK: {
		int v = lv(L, x->a);
		if (L->loop) {
			if (v >= 0 && L->loop->res >= 0) {
				e_escape(L, x->sp, v, L->loop->depth, ESC_BREAK);
				e_set(L, x->sp, NULL, v, -1, L->loop->res);
			}
			edge(L, L->cur, L->loop->exit);
		}
		dead(L);
		return -1;
	}
	case N_CONTINUE:
		if (L->loop)
			edge(L, L->cur, L->loop->head);
		dead(L);
		return -1;
	case N_IF:
		return lif(L, x);
	case N_WHILE:
		return lwhile(L, x);
	case N_FOR:
		return lfor(L, x);
	case N_LOOP:
		return lloop_(L, x);
	case N_MATCH: case N_SELECT:
		return lmatch(L, x);
	case N_LET_COND: {
		int sv, sl;
		subject(L, x->b, &sv, &sl);
		return -1;
	}
	default:
		lv(L, x->a);
		lv(L, x->b);
		for (uint32_t i = 0; i < x->n; i++)
			lv(L, x->list[i]);
		return -1;
	}
}

static void lower_fn(struct rctx *R, struct rfn *F)
{
	struct node *fn = F->fn;
	struct cfg *g = arena_alloc(&R->a, sizeof *g);
	struct lctx *L = R->L;
	F->g = g;
	cur_fn = fn;
	memset(L, 0, sizeof *L);
	L->R = R;
	L->F = F;
	L->g = g;
	g->nent = 1;  /* E_ANY */
	L->cur = new_block(L);
	L->depth = 1;
	g->nparams = (int)fn->n;
	if (fn->n > ROOTS_MAX_PARAMS) {
		limit_hit(g, fn, "parameters", ROOTS_MAX_PARAMS);
		return;
	}
	for (uint32_t i = 0; i < fn->n; i++) {
		struct decl *d = fn->list[i]->decl;
		g->pent[i] = g->parg[i] = g->pcont[i] = -1;
		if (!d)
			continue;
		declare(L, d, 1);
		if (has_refs(d->ty)) {
			g->pent[i] = local_ent(L, d);
			g->parg[i] = new_ent(g, E_PARG, 0, (int)i, d, NULL);
			g->pcont[i] = new_ent(g, E_PCONT, 0, (int)i, d, NULL);
		}
	}
	L->depth = 0;
	struct node *body = fn->c;
	int v = body->kind == N_BLOCK ? lblock(L, body, 0) : lv(L, body);
	struct type *ft = fn->decl ? fn->decl->ty : fn->ty;
	struct type *ret = ft && ft->kind == TY_FN ? ft->a : NULL;
	if (ret && ret->kind != TY_UNIT && ret->kind != TY_NEVER) {
		struct node *tail = body->kind == N_BLOCK && body->n ? body->list[body->n - 1] : body;
		e_ret(L, tail->sp, v);
	}
}

/* ---- 4. analysis --------------------------------------------------------- */

struct st {
	rset held[ROOTS_MAX];    /* roots of the references each location holds */
	lset dpo;                /* locations holding a truncated interior reference */
	lset cpo[ROOTS_MAX];     /* caller roots truncated while the location held
				  * caller roots (maybe the same memory) */
	int16_t troot[ROOTS_MAX];  /* for messages: which root was truncated, */
	span tsp[ROOTS_MAX];       /* and where; -1 if none */
	uint8_t tmv[ROOTS_MAX];    /* and whether by a move of an affine value (§5) */
	uint8_t live;
};

struct tev {
	uint32_t pos;
	lset t;
	span sp;
	int root;
};

struct an {
	struct rctx *R;
	struct rfn *F;
	struct cfg *g;
	struct st *in;
	struct st cur;
	rset *tv;
	int final, report;
	int blk;
	uint32_t pos;
	uint8_t rep[ROOTS_MAX];   /* T1 reported for this location */
	int op_reported;
	struct tev tev[ROOTS_MAX_TEV];
	int ntev;
};

static void st_init(struct an *A, struct st *s)
{
	struct cfg *g = A->g;
	memset(s, 0, sizeof *s);
	s->live = 1;
	for (int i = 0; i < ROOTS_MAX; i++)
		s->troot[i] = -1;
	for (int i = 0; i < g->nparams && i < ROOTS_MAX_PARAMS; i++) {
		if (g->parg[i] < 0)
			continue;
		rs_put(&s->held[g->pent[i]], g->parg[i], 0);
		rs_put(&s->held[g->parg[i]], g->pcont[i], 0);
		rs_put(&s->held[g->pcont[i]], g->pcont[i], 0);
	}
}

static int st_join(struct st *into, const struct st *b)
{
	if (!b->live)
		return 0;
	if (!into->live) {
		*into = *b;
		return 1;
	}
	int ch = ls_or(&into->dpo, &b->dpo);
	for (int i = 0; i < ROOTS_MAX; i++) {
		ch |= rs_or(&into->held[i], &b->held[i]);
		ch |= ls_or(&into->cpo[i], &b->cpo[i]);
		if (into->troot[i] < 0 && b->troot[i] >= 0) {
			into->troot[i] = b->troot[i];
			into->tsp[i] = b->tsp[i];
			into->tmv[i] = b->tmv[i];
		}
	}
	return ch;
}

static void clear_poison(struct st *s, int ent)
{
	s->dpo.w[ent >> 6] &= ~(1ull << (ent & 63));
	memset(&s->cpo[ent], 0, sizeof s->cpo[ent]);
	s->troot[ent] = -1;
}

static rset content(struct an *A, int i)
{
	int k = A->g->ent[i].kind;
	if (is_staticish(k)) {
		rset r = rs_none;
		rs_put(&r, 0, 0);
		return r;
	}
	return A->cur.held[i];
}

/* Everything reachable behind the locations in v (for p.*). */
static rset closure(struct an *A, const rset *v)
{
	int n = A->g->nent;
	lset seen = rs_idx(v, n), todo = seen;
	rset res = rs_none;
	while (!ls_empty(&todo)) {
		lset next = {{0}};
		for (int i = 0; i < n; i++) {
			if (!ls_get(&todo, i))
				continue;
			rset c = content(A, i);
			rs_or(&res, &c);
			for (int j = 0; j < n; j++)
				if (rs_has(&c, j) && !ls_get(&seen, j)) {
					ls_put(&seen, j);
					ls_put(&next, j);
				}
		}
		todo = next;
	}
	return res;
}

static uint32_t line_of(span sp)
{
	uint32_t line, col;
	diag_line_col(sp.file, sp.start, &line, &col);
	return line;
}

/* T1: reading location ent. Definite: report. Conditional: an alias
 * entry for the caller (§4). */
static void check_read(struct an *A, int ent, span sp, int flag)
{
	struct cfg *g = A->g;
	struct st *s = &A->cur;
	if (flag == LD_LINK)
		return;
	if (ls_get(&s->dpo, ent)) {
		if (A->report && !A->rep[ent]) {
			A->rep[ent] = 1;
			int r = s->troot[ent] >= 0 ? s->troot[ent] : 0;
			struct entry *e = &g->ent[ent];
			uint32_t ln = line_of(s->tsp[ent]);
			if (s->tmv[ent] && e->kind == E_LOCAL)
				error_at(sp, "'%s' is used after %s was moved on line %u, which ends "
					 "the references into it", e->decl->name, desc(g, r), ln);
			else if (s->tmv[ent])
				error_at(sp, "a reference into %s is used after it was moved on line "
					 "%u, which ends the references into it", desc(g, r), ln);
			else if (flag == LD_ITER)
				error_at(sp, "the loop continues over %s after it was truncated on line %u",
					 desc(g, r), ln);
			else if (e->kind == E_LOCAL)
				error_at(sp, "'%s' is used after %s was truncated on line %u",
					 e->decl->name, desc(g, r), ln);
			else if (e->kind == E_HIDDEN)
				error_at(sp, "a temporary reference into %s is used after it was truncated "
					 "on line %u", desc(g, r), ln);
			else
				error_at(sp, "a reference held by %s is used after %s was truncated on "
					 "line %u", desc(g, ent), desc(g, r), ln);
			note_at(s->tsp[ent], s->tmv[ent] ? "%s is moved here" : "%s is truncated here",
				desc(g, r));
		}
	}
	if (!A->final || ls_empty(&s->cpo[ent]))
		return;
	const rset *h = &s->held[ent];
	for (int t = 0; t < g->nent; t++) {
		if (!ls_get(&s->cpo[ent], t))
			continue;
		for (int x = 0; x < g->nent; x++) {
			int kx = g->ent[x].kind, kt = g->ent[t].kind;
			if (!is_extish(kx) || !rs_has(h, x))
				continue;
			if (is_staticish(kx) && is_staticish(kt))
				continue;
			for (int in = 0; in < 2; in++) {
				if (!rs_get(h, x, in) || (x == t && in))
					continue;
				struct sentry e = {sym_of(g, t, 0), sym_of(g, x, in), 0, sp, s->tsp[ent]};
				add_entry(A->R, A->F, A->F->s->al, &A->F->s->nal, e, 1);
			}
		}
	}
}

static rset read_temp(struct an *A, int t, span sp)
{
	struct cfg *g = A->g;
	if (t < 0)
		return rs_none;
	int s = g->tslot[t];
	if (s >= 0) {
		check_read(A, s, sp, LD_PLAIN);
		return A->cur.held[s];
	}
	if (A->report && A->ntev && !A->op_reported && g->tblk[t] == A->blk) {
		/* T3: a truncation between the definition and this use */
		rset in = A->tv[t];
		for (int e = 0; e < A->ntev; e++) {
			if (A->tev[e].pos <= (uint32_t)g->top[t])
				continue;
			for (int i = 0; i < g->nent; i++)
				if (rs_get(&in, i, 1) && ls_get(&A->tev[e].t, i)) {
					A->op_reported = 1;
					error_at(sp, "a reference into %s is still in use here after it was "
						 "truncated", desc(g, i));
					note_at(A->tev[e].sp, "%s is truncated here", desc(g, i));
					return A->tv[t];
				}
		}
	}
	return A->tv[t];
}

static void write_temp(struct an *A, int t, const rset *v)
{
	if (t < 0)
		return;
	A->tv[t] = *v;
	int s = A->g->tslot[t];
	if (s >= 0) {
		A->cur.held[s] = *v;
		clear_poison(&A->cur, s);
	}
}

/* Outlives (§3): 1 yes, 0 no, 2 depends on the caller. */
static int outl(struct cfg *g, int r, int d)
{
	if (r == d)
		return 1;
	struct entry *er = &g->ent[r], *ed = &g->ent[d];
	if (is_staticish(er->kind))
		return 1;
	if (is_localish(er->kind))
		return is_localish(ed->kind) && er->depth <= ed->depth;
	if (is_localish(ed->kind))
		return 1;
	if (er->kind == E_PCONT && ed->kind == E_PARG && er->param == ed->param)
		return 1;
	return 2;
}

static void event(struct rctx *R, struct event *list, uint32_t *n, struct decl *s, span sp,
		  const char *dest)
{
	if (*n == ROOTS_MAX_EVENTS) {
		if (!R->ev_full)
			error_at(sp, "too many static truncations and escapes for root inference "
				 "(limit %d)", ROOTS_MAX_EVENTS);
		R->ev_full = 1;
		return;
	}
	list[*n].s = s;
	list[*n].sp = sp;
	list[*n].dest = dest ? arena_strndup(&R->a, dest, strlen(dest)) : NULL;
	(*n)++;
}

struct via {        /* a store or truncation that happens inside a callee */
	const char *fn;
	span sp;
	int why;
};

/* S1 for a store of v into location d. */
static void s1(struct an *A, const rset *v, int d, span sp, const struct via *via, int link)
{
	struct cfg *g = A->g;
	int kd = g->ent[d].kind;
	for (int i = 0; i < g->nent; i++) {
		for (int in = 0; in < 2; in++) {
			if (!rs_get(v, i, in))
				continue;
			/* T4 escapes; links are exempt, and so is an untyped value
			 * stored into the static it points into (a pool's own links) */
			if (in && g->ent[i].kind == E_STATIC && is_staticish(kd) && A->report &&
			    link != 1 && !(link == 2 && (i == d || kd == E_ANY)))
				event(A->R, A->R->esc, &A->R->nesc, g->ent[i].decl, sp, desc(g, d));
			int o = outl(g, i, d);
			if (o == 1)
				continue;
			if (o == 2) {
				if (A->final) {
					int why = via ? via->why : link == 1 ? SE_LINK : SE_STORE;
					struct sentry e = {sym_of(g, i, in), sym_of(g, d, 0), (uint8_t)why,
							   sp, sp};
					add_entry(A->R, A->F, A->F->s->st, &A->F->s->nst, e, 1);
				}
				continue;
			}
			if (!A->report || A->op_reported)
				continue;
			A->op_reported = 1;
			if (via && via->why == SE_SPAWN)
				error_at(sp, "the call of '%s' passes a reference to %s to a spawned task, "
					 "which may outlive it", via->fn, desc(g, i));
			else if (via)
				error_at(sp, "the call of '%s' stores a reference to %s in %s, which "
					 "outlives it", via->fn, desc(g, i), desc(g, d));
			else
				error_at(sp, "cannot store a reference to %s in %s, which outlives it",
					 desc(g, i), desc(g, d));
			if (via)
				note_at(via->sp, via->why == SE_SPAWN ? "spawned here" : "stored here");
			else if (g->ent[i].kind == E_LOCAL && g->ent[i].decl)
				note_at(g->ent[i].decl->sp, "%s is declared here", desc(g, i));
		}
	}
}

static void store_effect(struct an *A, int d, const rset *v)
{
	if (!is_staticish(A->g->ent[d].kind))
		rs_or(&A->cur.held[d], v);
}

/* A truncation point of the locations in T (§5); moved: a move of an
 * affine value, for the messages. */
static void truncate_at(struct an *A, const lset *T, span sp, int moved)
{
	struct cfg *g = A->g;
	struct st *s = &A->cur;
	lset ext = {{0}};
	int first = -1;
	for (int t = 0; t < g->nent; t++) {
		if (!ls_get(T, t))
			continue;
		if (first < 0)
			first = t;
		int k = g->ent[t].kind;
		if (is_extish(k))
			ls_put(&ext, t);
		if (A->final && is_extish(k)) {
			struct sentry e = {sym_of(g, t, 0), {0, 0, 0, NULL}, 0, sp, sp};
			add_entry(A->R, A->F, A->F->s->tr, &A->F->s->ntr, e, 0);
		}
		if (A->report && is_staticish(k))
			event(A->R, A->R->trunc, &A->R->ntrunc, k == E_STATIC ? g->ent[t].decl : NULL,
			      sp, NULL);
	}
	if (first < 0)
		return;
	for (int l = 0; l < g->nent; l++) {
		int k = g->ent[l].kind;
		if (is_staticish(k))
			continue;
		const rset *h = &s->held[l];
		int hit = -1, anyext = 0;
		for (int t = 0; t < g->nent; t++) {
			if (ls_get(T, t) && rs_get(h, t, 1) && hit < 0)
				hit = t;
			if (rs_has(h, t) && is_extish(g->ent[t].kind))
				anyext = 1;
		}
		if (hit >= 0) {
			ls_put(&s->dpo, l);
			s->troot[l] = (int16_t)hit;
			s->tsp[l] = sp;
			s->tmv[l] = (uint8_t)moved;
		}
		if (anyext && !ls_empty(&ext)) {
			ls_or(&s->cpo[l], &ext);
			if (s->troot[l] < 0) {
				s->troot[l] = (int16_t)first;
				s->tsp[l] = sp;
				s->tmv[l] = (uint8_t)moved;
			}
		}
	}
	if (A->final && A->ntev == ROOTS_MAX_TEV)
		limit_hit(g, A->F->fn, "truncations in one block", ROOTS_MAX_TEV);
	if (A->final && A->ntev < ROOTS_MAX_TEV) {
		A->tev[A->ntev].pos = A->pos;
		A->tev[A->ntev].t = *T;
		A->tev[A->ntev].sp = sp;
		A->tev[A->ntev].root = first;
		A->ntev++;
	}
}

/* ---- 5. calls ------------------------------------------------------------ */

/* A callee's summary symbol in the caller's terms. */
static rset image(struct an *A, const struct sym *s, const rset *av)
{
	rset r = rs_none;
	switch (s->kind) {
	case SY_PARG: r = av[s->param]; break;
	case SY_PCONT: r = closure(A, &av[s->param]); break;
	case SY_STATIC: rs_put(&r, static_ent(A->g, s->decl), 0); break;
	default: rs_put(&r, 0, 0); break;
	}
	return s->in ? rs_interior(r) : r;
}

/* Appends a, b and c to buf at *o. */
static void app(char *buf, size_t n, size_t *o, const char *a, const char *b, const char *c)
{
	if (*o >= n)
		return;
	int k = snprintf(buf + *o, n - *o, "%s%s%s", a, b, c);
	*o = k < 0 ? n : *o + (size_t)k;
}

/* The root pattern of a call, as a key (§4: instances). */
static void pattern(struct an *A, struct rfn *f, const rset *av, char *buf, size_t n)
{
	struct cfg *g = A->g, *fg = f->g;
	int ids[ROOTS_MAX], nids = 0, depths[ROOTS_MAX], nd = 0;
	for (int j = 0; j < fg->nparams && j < ROOTS_MAX_PARAMS; j++) {
		if (fg->parg[j] < 0)
			continue;
		for (int i = 0; i < g->nent; i++) {
			if (!rs_has(&av[j], i))
				continue;
			int seen = 0;
			for (int k = 0; k < nids; k++)
				seen |= ids[k] == i;
			if (!seen)
				ids[nids++] = i;
			if (is_localish(g->ent[i].kind)) {
				int dd = g->ent[i].depth, k = 0;
				while (k < nd && depths[k] != dd)
					k++;
				if (k == nd)
					depths[nd++] = dd;
			}
		}
	}
	size_t o = 0;
	app(buf, n, &o, "(", "", "");
	int firstp = 1;
	for (int j = 0; j < fg->nparams && j < ROOTS_MAX_PARAMS; j++) {
		if (fg->parg[j] < 0)
			continue;
		app(buf, n, &o, firstp ? "" : ", ", f->fn->list[j]->name, ": ");
		firstp = 0;
		int any = 0;
		for (int k = 0; k < nids; k++) {
			int i = ids[k];
			if (!rs_has(&av[j], i))
				continue;
			int kind = g->ent[i].kind;
			char lab[32];
			if (is_staticish(kind)) {
				snprintf(lab, sizeof lab, "S");
			} else if (kind == E_PARG || kind == E_PCONT) {
				snprintf(lab, sizeof lab, "P%c", 'a' + k % 26);
			} else {
				int rank = 0;
				for (int q = 0; q < nd; q++)
					rank += depths[q] < g->ent[i].depth;
				snprintf(lab, sizeof lab, "L%d%c", rank, 'a' + k % 26);
			}
			app(buf, n, &o, any ? "|" : "", lab, rs_get(&av[j], i, 1) ? "*" : "");
			any = 1;
		}
		if (!any)
			app(buf, n, &o, "-", "", "");
	}
	app(buf, n, &o, ")", "", "");
	buf[n - 1] = 0;
}

static void instance(struct an *A, struct rfn *f, const rset *av, span sp)
{
	int refs = 0;
	for (int j = 0; j < f->g->nparams && j < ROOTS_MAX_PARAMS; j++)
		refs |= f->g->parg[j] >= 0;
	if (!refs)
		return;
	char key[512];
	pattern(A, f, av, key, sizeof key);
	for (int i = 0; i < f->ninst; i++)
		if (!strcmp(f->inst[i], key))
			return;
	if (f->ninst == ROOTS_MAX_INSTANCES) {
		if (!A->op_reported)
			error_at(sp, "'%s' would need more than %d root specialisations; this call adds "
				 "%s", f->fn->name, ROOTS_MAX_INSTANCES, key);
		A->op_reported = 1;
		return;
	}
	f->inst[f->ninst++] = arena_strndup(&A->R->a, key, strlen(key));
}

static rset call(struct an *A, struct op *o)
{
	struct cfg *g = A->g;
	struct rfn *f = o->callee;
	struct summary *S = f->s;
	rset av[ROOTS_MAX_PARAMS];
	for (uint32_t j = 0; j < o->n && j < ROOTS_MAX_PARAMS; j++)
		av[j] = read_temp(A, o->args[j], o->sp);
	for (uint32_t j = o->n; j < ROOTS_MAX_PARAMS; j++)
		av[j] = rs_none;
	rset res = rs_none;
	for (uint32_t i = 0; i < S->nret; i++) {
		rset r = image(A, &S->ret[i], av);
		rs_or(&res, &r);
	}
	if (o->flag)  /* an async call's future holds its arguments */
		for (uint32_t j = 0; j < o->n && j < ROOTS_MAX_PARAMS; j++)
			rs_or(&res, &av[j]);
	write_temp(A, o->dst, &res);
	for (uint32_t i = 0; i < S->nst; i++) {
		struct sentry *e = &S->st[i];
		rset src = image(A, &e->a, av), dst = image(A, &e->b, av);
		struct via via = {o->what, e->sp, e->why};
		for (int d = 0; d < g->nent; d++) {
			if (!rs_has(&dst, d))
				continue;
			s1(A, &src, d, o->sp, &via, e->why == SE_LINK);
			store_effect(A, d, &src);
		}
	}
	for (uint32_t i = 0; i < S->ntr; i++) {
		rset t = image(A, &S->tr[i].a, av);
		lset T = rs_idx(&t, g->nent);
		truncate_at(A, &T, o->sp, 0);
	}
	for (uint32_t i = 0; i < S->nal; i++) {
		struct sentry *e = &S->al[i];
		rset t = image(A, &e->a, av), x = image(A, &e->b, av);
		lset T = rs_idx(&t, g->nent);
		for (int k = 0; k < g->nent && A->report && !A->op_reported; k++)
			if (rs_get(&x, k, 1) && ls_get(&T, k)) {
				A->op_reported = 1;
				error_at(o->sp, "the call of '%s' truncates %s while a reference into it "
					 "is still in use", o->what, desc(g, k));
				note_at(e->sp2, "truncated here");
				note_at(e->sp, "the reference is used here");
			}
		if (!A->final)
			continue;
		for (int tt = 0; tt < g->nent; tt++) {
			int kt = g->ent[tt].kind;
			if (!ls_get(&T, tt) || !is_extish(kt))
				continue;
			for (int xx = 0; xx < g->nent; xx++) {
				int kx = g->ent[xx].kind;
				if (!is_extish(kx) || (is_staticish(kx) && is_staticish(kt)))
					continue;
				for (int in = 0; in < 2; in++)
					if (rs_get(&x, xx, in) && !(xx == tt && in)) {
						struct sentry ne = {sym_of(g, tt, 0), sym_of(g, xx, in), 0,
								    o->sp, o->sp};
						add_entry(A->R, A->F, A->F->s->al, &A->F->s->nal, ne, 1);
					}
			}
		}
	}
	if (A->report)
		instance(A, f, av, o->sp);
	return res;
}

/* What an unknown callee may return: anything reachable from its
 * arguments, and statics (§4). */
static rset callx(struct an *A, struct op *o)
{
	rset v = rs_none, w;
	rs_put(&v, 0, 0);
	for (uint32_t j = 0; j < o->n; j++) {
		w = read_temp(A, o->args[j], o->sp);
		rs_or(&v, &w);
		rset in = rs_interior(w), c = closure(A, &w);
		rs_or(&v, &in);
		rs_or(&v, &c);
	}
	return v;
}

/* A call through a function value is a call of each function of its type
 * that the program uses as a value; one without a summary (no body, a
 * type function, too many parameters) counts as an unknown callee. */
static void callv(struct an *A, struct op *o)
{
	struct rctx *R = A->R;
	rset res = rs_none;
	int unknown = 0, any = 0;
	for (uint32_t i = 0; i < R->nfnval; i++) {
		struct decl *d = R->fnval[i];
		if (d->ty != o->fty)
			continue;
		any = 1;
		struct node *fn = d->node;
		struct rfn *f = fn && fn->kind == N_FN ? find_rfn(R, fn) : NULL;
		if (!f || !fn->c || is_type_fn(fn) || fn->n != o->n || !f->g) {
			unknown = 1;
			continue;
		}
		struct op c = *o;
		c.k = O_CALL;
		c.callee = f;
		c.what = fn->name;
		c.dst = -1;
		c.flag = (uint8_t)((fn->flags & NF_ASYNC) != 0);
		rset r = call(A, &c);
		rs_or(&res, &r);
	}
	if (unknown || !any) {
		rset r = callx(A, o);
		rs_or(&res, &r);
	}
	write_temp(A, o->dst, &res);
}

static roots_observer_fn observer;  /* mote lsp's hover */
static void *observer_ctx;

void roots_observe(roots_observer_fn fn, void *ctx)
{
	observer = fn;
	observer_ctx = ctx;
}

/* Tells the observer what local ent holds after a binding or store. */
static void observe(struct an *A, int ent, const rset *v)
{
	struct cfg *g = A->g;
	if (!observer || !A->report || ent < 0 || g->ent[ent].kind != E_LOCAL || !g->ent[ent].decl)
		return;
	char buf[512];
	size_t n = 0;
	buf[0] = '\0';
	for (int i = 0; i < g->nent; i++)
		for (int in = 0; in < 2; in++)
			if (rs_get(v, i, in) && n < sizeof buf)
				n += (size_t)snprintf(buf + n, sizeof buf - n, "%s%s%s", n ? ", " : "",
						      desc(g, i), in ? " (interior)" : "");
	observer(observer_ctx, g->ent[ent].decl, buf);
}

/* O_SITE in the reporting round: the roots of the locations a store
 * through a reference writes (docs/host.md §13.3), into p->root_sites. */
static void record_site(struct an *A, struct op *o)
{
	struct cfg *g = A->g;
	struct program *p = A->R->p;
	int t = o->a, sl = t >= 0 ? g->tslot[t] : -1;
	rset v = t < 0 ? rs_none : sl >= 0 ? A->cur.held[sl] : A->tv[t];
	struct root_sites *S = p->root_sites;
	if (!S) {
		S = p->root_sites = arena_alloc(&p->a, sizeof *S);
		memset(S, 0, sizeof *S);
	}
	struct root_site *e = NULL;
	for (uint32_t k = S->n; k > 0 && !e; k--)   /* a block analysed again */
		if (S->s[k - 1].at == o->at)
			e = &S->s[k - 1];
	if (!e) {
		S->s = grow(&p->a, S->s, S->n, &S->cap, sizeof *S->s);
		e = &S->s[S->n++];
		memset(e, 0, sizeof *e);
		e->at = o->at;
	}
	char buf[512];
	size_t n = 0;
	buf[0] = '\0';
	if (e->names)
		n = (size_t)snprintf(buf, sizeof buf, "%s", e->names);
	for (int i = 0; i < g->nent; i++)
		for (int in = 0; in < 2; in++) {
			if (!rs_get(&v, i, in))
				continue;
			struct entry *en = &g->ent[i];
			int kind = en->kind == E_STATIC ? RSR_STATIC : en->kind == E_LOCAL ? RSR_LOCAL : -1;
			int dup = 0;
			for (uint32_t j = 0; j < e->n; j++)
				dup |= kind >= 0 && e->r[j].kind == kind && e->r[j].decl == en->decl &&
				       e->r[j].interior == in;
			if (dup)
				continue;
			if (kind < 0 || !en->decl || e->n == ROOTS_SITE_MAX)
				e->other = 1;
			else
				e->r[e->n++] = (struct root_ref){(uint8_t)kind, (uint8_t)in, en->decl};
			if (n < sizeof buf)
				n += (size_t)snprintf(buf + n, sizeof buf - n, "%s%s%s", n ? ", " : "",
						      desc(g, i), in ? " (interior)" : "");
		}
	e->names = arena_strndup(&p->a, buf, n < sizeof buf ? n : sizeof buf - 1);
}

static int cmp_site(const void *a, const void *b)
{
	uintptr_t x = (uintptr_t)((const struct root_site *)a)->at;
	uintptr_t y = (uintptr_t)((const struct root_site *)b)->at;
	return x < y ? -1 : x > y;
}

const struct root_site *roots_site(const struct program *p, const struct node *at)
{
	const struct root_sites *S = p->root_sites;
	uint32_t lo = 0, hi = S ? S->n : 0;
	while (lo < hi) {
		uint32_t m = lo + (hi - lo) / 2;
		uintptr_t x = (uintptr_t)S->s[m].at;
		if (x == (uintptr_t)at)
			return &S->s[m];
		if (x < (uintptr_t)at)
			lo = m + 1;
		else
			hi = m;
	}
	return NULL;
}

static void exec(struct an *A, struct op *o)
{
	struct cfg *g = A->g;
	struct st *s = &A->cur;
	rset v, w;
	A->op_reported = 0;
	switch (o->k) {
	case O_SET:
		v = o->c;
		w = read_temp(A, o->a, o->sp);
		rs_or(&v, &w);
		w = read_temp(A, o->b, o->sp);
		rs_or(&v, &w);
		write_temp(A, o->dst, &v);
		return;
	case O_INTERIOR:
		v = read_temp(A, o->a, o->sp);
		v = rs_interior(v);
		write_temp(A, o->dst, &v);
		return;
	case O_LOAD:
		w = read_temp(A, o->a, o->sp);
		v = rs_none;
		for (int i = 0; i < g->nent; i++) {
			if (!rs_has(&w, i))
				continue;
			check_read(A, i, o->sp, o->flag);
			rset c = content(A, i);
			rs_or(&v, &c);
			/* A link read out of a pool points into the pool (§1). */
			struct entry *e = &g->ent[i];
			if ((o->flag == LD_LINK || o->flag == LD_UNKNOWN) && e->kind == E_STATIC &&
			    shrinkable(e->decl->ty))
				rs_put(&v, i, 1);
		}
		write_temp(A, o->dst, &v);
		return;
	case O_DEF:
		s->held[o->ent] = read_temp(A, o->a, o->sp);
		clear_poison(s, o->ent);
		observe(A, o->ent, &s->held[o->ent]);
		return;
	case O_STORE:
		v = read_temp(A, o->b, o->sp);
		if (o->ent >= 0) {
			s1(A, &v, o->ent, o->sp, NULL, o->flag);
			s->held[o->ent] = v;
			observe(A, o->ent, &v);
			clear_poison(s, o->ent);
			return;
		}
		w = read_temp(A, o->a, o->sp);
		for (int d = 0; d < g->nent; d++) {
			if (!rs_has(&w, d))
				continue;
			s1(A, &v, d, o->sp, NULL, o->flag);
			store_effect(A, d, &v);
		}
		return;
	case O_TRUNC: {
		w = read_temp(A, o->a, o->sp);
		lset T = rs_idx(&w, g->nent);
		truncate_at(A, &T, o->sp, o->what == MOVED);
		return;
	}
	case O_CALL:
		(void)call(A, o);
		return;
	case O_CALLX:
		v = callx(A, o);
		write_temp(A, o->dst, &v);
		return;
	case O_CALLV:
		callv(A, o);
		return;
	case O_RET:
		v = read_temp(A, o->a, o->sp);
		for (int i = 0; i < g->nent; i++) {
			if (!rs_has(&v, i))
				continue;
			if (is_localish(g->ent[i].kind)) {
				if (A->report && !A->op_reported) {
					A->op_reported = 1;
					error_at(o->sp, "cannot return a reference to %s from '%s': it ends "
						 "when '%s' returns", desc(g, i), A->F->fn->name,
						 A->F->fn->name);
				}
				continue;
			}
			if (A->final)
				for (int in = 0; in < 2; in++)
					if (rs_get(&v, i, in))
						add_ret(A->R, A->F, sym_of(g, i, in));
		}
		return;
	case O_ESCAPE:
		v = read_temp(A, o->a, o->sp);
		for (int i = 0; i < g->nent && A->report && !A->op_reported; i++)
			if (rs_has(&v, i) && is_localish(g->ent[i].kind) && g->ent[i].depth >= o->ent) {
				A->op_reported = 1;
				error_at(o->sp, o->flag == ESC_BREAK
					 ? "this break value refers to %s, which ends with the loop body"
					 : o->flag == ESC_ARM
					 ? "this branch's value refers to %s, which ends with the branch"
					 : "this block's value refers to %s, which ends with the block",
					 desc(g, i));
			}
		return;
	case O_SITE:
		if (A->report)
			record_site(A, o);
		return;
	case O_SPAWN:
		for (uint32_t j = 0; j < o->n; j++) {
			v = read_temp(A, o->args[j], o->sp);
			for (int i = 0; i < g->nent; i++) {
				int k = g->ent[i].kind;
				if (!rs_has(&v, i))
					continue;
				if (is_localish(k)) {
					if (A->F->async_main && g->ent[i].depth <= 1)
						continue;
					if (A->report && !A->op_reported) {
						A->op_reported = 1;
						error_at(o->sp, "the spawned task may outlive %s; spawn arguments "
							 "must be rooted at a static or at a local of "
							 "'async fn main'", desc(g, i));
					}
				} else if (k == E_STATIC) {
					if (A->report && rs_get(&v, i, 1))
						event(A->R, A->R->esc, &A->R->nesc, g->ent[i].decl, o->sp,
						      "a spawned task");
				} else if (k != E_ANY && A->final) {
					for (int in = 0; in < 2; in++)
						if (rs_get(&v, i, in)) {
							struct sentry e = {sym_of(g, i, in), {SY_ANY, 0, 0, NULL},
									   SE_SPAWN, o->sp, o->sp};
							add_entry(A->R, A->F, A->F->s->st, &A->F->s->nst, e, 1);
						}
				}
			}
		}
		return;
	default:
		return;
	}
}

static void run_block(struct an *A, int b)
{
	struct blk *bk = &A->g->b[b];
	A->blk = b;
	A->ntev = 0;
	for (uint32_t i = 0; i < bk->n && A->cur.live; i++) {
		A->pos = i;
		exec(A, &bk->ops[i]);
	}
}

static void analyse(struct rctx *R, struct rfn *F)
{
	struct cfg *g = F->g;
	if (!g || g->full)
		return;
	cur_fn = F->fn;
	arena_reset(&R->scratch);
	struct an *A = arena_alloc(&R->scratch, sizeof *A);
	A->R = R;
	A->F = F;
	A->g = g;
	A->in = arena_alloc(&R->scratch, g->nb * sizeof *A->in);
	A->tv = arena_alloc(&R->scratch, (g->ntemps ? (size_t)g->ntemps : 1) * sizeof(rset));
	int *q = arena_alloc(&R->scratch, (g->nb + 1) * sizeof(int));
	uint8_t *inq = arena_alloc(&R->scratch, g->nb);
	uint32_t qh = 0, qn = 0, cap = g->nb + 1;
	st_init(A, &A->in[0]);
	q[0] = 0;
	inq[0] = 1;
	qn = 1;
	while (qn) {  /* the worklist (§6) */
		int b = q[qh];
		qh = (qh + 1) % cap;
		qn--;
		inq[b] = 0;
		A->cur = A->in[b];
		run_block(A, b);
		struct blk *bk = &g->b[b];
		for (uint32_t i = 0; i < bk->nsucc; i++) {
			int s = bk->succ[i];
			if (st_join(&A->in[s], &A->cur) && !inq[s]) {
				inq[s] = 1;
				q[(qh + qn) % cap] = s;
				qn++;
			}
		}
	}
	A->final = 1;
	A->report = R->report;
	for (uint32_t b = 0; b < g->nb; b++) {
		if (!A->in[b].live)
			continue;
		A->cur = A->in[b];
		run_block(A, (int)b);
	}
}

/* ---- 6. the program ------------------------------------------------------ */

static void add_fn(struct rctx *R, struct node *fn, struct module *m, uint32_t *n)
{
	if (!fn->c || is_type_fn(fn))
		return;
	if (R->fns) {
		struct rfn *F = &R->fns[*n];
		F->fn = fn;
		F->mod = m;
		F->s = arena_alloc(&R->a, sizeof *F->s);
		F->async_main = (fn->flags & NF_ASYNC) && fn->name && !strcmp(fn->name, "main") &&
				m == R->p->mods[0];
	}
	(*n)++;
}

static uint32_t collect(struct rctx *R)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < R->p->nmods; i++) {
		struct module *m = R->p->mods[i];
		for (uint32_t j = 0; j < m->nfiles; j++) {
			struct node *root = m->files[j].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind == N_FN)
					add_fn(R, x, m, &n);
				else if (x->kind == N_TRAIT)
					for (uint32_t t = 0; t < x->n; t++)
						if (x->list[t]->kind == N_FN)
							add_fn(R, x->list[t], m, &n);
			}
		}
	}
	return n;
}

static void print_sym(FILE *out, struct rfn *F, const struct sym *s)
{
	switch (s->kind) {
	case SY_PARG: fprintf(out, "%s", F->fn->list[s->param]->name); break;
	case SY_PCONT: fprintf(out, "%s.*", F->fn->list[s->param]->name); break;
	case SY_STATIC: fprintf(out, "%s", s->decl->name); break;
	default: fprintf(out, "static"); break;
	}
	if (s->in)
		fprintf(out, "[]");
}

static void dump_fn(FILE *out, struct rfn *F)
{
	struct summary *S = F->s;
	struct cfg *g = F->g;
	fprintf(out, "fn %s(", F->fn->name ? F->fn->name : "?");
	int first = 1;
	for (int i = 0; g && i < g->nparams && i < ROOTS_MAX_PARAMS; i++)
		if (g->parg[i] >= 0) {
			fprintf(out, "%s%s", first ? "" : ", ", F->fn->list[i]->name);
			first = 0;
		}
	fprintf(out, ")\n");
	if (S->nret) {
		fprintf(out, "  returns ");
		for (uint32_t i = 0; i < S->nret; i++) {
			if (i)
				fprintf(out, ", ");
			print_sym(out, F, &S->ret[i]);
		}
		fputc('\n', out);
	}
	for (uint32_t i = 0; i < S->nst; i++) {
		fprintf(out, "  %s ", S->st[i].why == SE_SPAWN ? "spawns" : "stores");
		print_sym(out, F, &S->st[i].a);
		if (S->st[i].why != SE_SPAWN) {
			fprintf(out, " -> ");
			print_sym(out, F, &S->st[i].b);
		}
		fputc('\n', out);
	}
	for (uint32_t i = 0; i < S->ntr; i++) {
		fprintf(out, "  truncates ");
		print_sym(out, F, &S->tr[i].a);
		fputc('\n', out);
	}
	for (uint32_t i = 0; i < S->nal; i++) {
		fprintf(out, "  alias ");
		print_sym(out, F, &S->al[i].a);
		fprintf(out, " ~ ");
		print_sym(out, F, &S->al[i].b);
		fputc('\n', out);
	}
	for (int i = 0; i < F->ninst; i++)
		fprintf(out, "  instance %s\n", F->inst[i]);
}

/* T4: a static truncated anywhere may not have an interior reference
 * stored in a static or a spawned task anywhere. */
static void static_check(struct rctx *R)
{
	for (uint32_t i = 0; i < R->ntrunc; i++) {
		struct event *t = &R->trunc[i];
		for (uint32_t j = 0; j < R->nesc; j++) {
			struct event *e = &R->esc[j];
			if (t->s && e->s != t->s)
				continue;
			if (t->s)
				error_at(t->sp, "static '%s' is truncated here, but a reference into it is "
					 "kept in %s, which may still use it", t->s->name, e->dest);
			else
				error_at(t->sp, "a static is truncated here, but a reference into static "
					 "'%s' is kept in %s, which may still use it", e->s->name, e->dest);
			note_at(e->sp, "the reference is kept here");
			break;
		}
	}
}

/* The functions in callee-first order: a post-order over the call graph
 * (O_CALL edges), iterative so a deep chain of calls cannot overflow the
 * C stack. Functions in a cycle come out in some order inside it. */
static struct rfn **callee_order(struct rctx *R)
{
	struct rfn **order = arena_alloc(&R->a, (R->nfns ? R->nfns : 1) * sizeof *order);
	uint8_t *seen = arena_alloc(&R->a, R->nfns ? R->nfns : 1);
	struct frame { struct rfn *f; uint32_t b, o; } *st =
		arena_alloc(&R->a, (R->nfns ? R->nfns : 1) * sizeof *st);
	uint32_t n = 0;
	for (uint32_t r = 0; r < R->nfns; r++) {
		if (seen[r])
			continue;
		seen[r] = 1;
		uint32_t sp = 0;
		st[sp++] = (struct frame){ &R->fns[r], 0, 0 };
		while (sp) {
			struct frame *t = &st[sp - 1];
			struct cfg *g = t->f->g;
			struct rfn *next = NULL;
			while (g && !next && t->b < g->nb) {
				struct blk *b = &g->b[t->b];
				if (t->o >= b->n) {
					t->b++;
					t->o = 0;
					continue;
				}
				struct op *o = &b->ops[t->o++];
				if (o->k == O_CALL && o->callee && !seen[o->callee - R->fns])
					next = o->callee;
			}
			if (next) {
				seen[next - R->fns] = 1;
				st[sp++] = (struct frame){ next, 0, 0 };
			} else {
				order[n++] = t->f;
				sp--;
			}
		}
	}
	assert(n == R->nfns);
	return order;
}

int roots_check(struct program *p, int dump, FILE *out)
{
	int before = diag_error_count();
	arena ctx = {0};  /* holds the context itself; R->a and R->scratch the rest */
	struct rctx *R = arena_alloc(&ctx, sizeof *R);
	R->p = p;
	R->L = arena_alloc(&R->a, sizeof *R->L);
	R->nfns = collect(R);
	R->fns = arena_alloc(&R->a, (R->nfns ? R->nfns : 1) * sizeof *R->fns);
	collect(R);
	R->hcap = 16;
	while (R->hcap < 2 * R->nfns)
		R->hcap *= 2;
	R->hash = arena_alloc(&R->a, R->hcap * sizeof *R->hash);
	for (uint32_t i = 0; i < R->nfns; i++) {
		uint32_t h = (uint32_t)(((uintptr_t)R->fns[i].fn >> 4) * 2654435761u) & (R->hcap - 1);
		while (R->hash[h])
			h = (h + 1) & (R->hcap - 1);
		R->hash[h] = &R->fns[i];
	}
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t j = 0; j < p->mods[i]->nfiles; j++)
			find_fn_values(R, p->mods[i]->files[j].root);
	for (uint32_t i = 0; i < R->nfns; i++)
		lower_fn(R, &R->fns[i]);
	if (diag_error_count() == before) {
		/* Summaries only grow (add_ret, add_entry) and every list is
		 * bounded, so each round that changes something adds at least one
		 * entry: the loop ends after at most nfns * 4 * ROOTS_MAX_SUMMARY
		 * changing rounds. Callees first, so an acyclic call graph settles
		 * in one round plus the confirming one, however deep it is. */
		struct rfn **order = callee_order(R);
		uint64_t round = 0, bound = (uint64_t)R->nfns * 4 * ROOTS_MAX_SUMMARY + 1;
		do {
			R->changed = 0;
			for (uint32_t i = 0; i < R->nfns; i++)
				analyse(R, order[i]);
		} while (R->changed && ++round <= bound);
		assert(!R->changed);
		R->report = 1;
		for (uint32_t i = 0; i < R->nfns; i++)
			analyse(R, &R->fns[i]);
		static_check(R);
	}
	if (dump && diag_error_count() == before)
		for (uint32_t i = 0; i < R->nfns; i++)
			dump_fn(out, &R->fns[i]);
	arena_free(&R->scratch);
	arena_free(&R->a);
	arena_free(&ctx);
	if (p->root_sites && p->root_sites->n)
		qsort(p->root_sites->s, p->root_sites->n, sizeof *p->root_sites->s, cmp_site);
	return diag_error_count() - before;
}

int roots_check_quiet(struct program *p)
{
	quiet = 1;
	int n = roots_check(p, 0, NULL);
	quiet = 0;
	return n;
}
