/* The two-waiters check (docs/exec.md §14.6): doc.pdf, "Concurrency": "A
 * peripheral future … registers one waker per hardware event …; the
 * compiler checks that no event has two waiters at once."
 *
 * An event is a waker slot: the place a wait passes to
 * exec.event.register before it suspends (a pin's slot, the UART
 * receiver's, a PIO machine's FIFO, a Channel's receiver). The pass runs
 * on the IR after checkfree and before flatten, where the registrations
 * are still calls and the waits still futures. From every task — async fn
 * main, and each spawn site of each spawned function — it follows calls
 * and futures, down to EV_MAX_DEPTH, with an abstract value for every
 * register:
 *
 *   - an integer: a constant, or "the value at place P" (the bit of a pin
 *     handle is the value at main's `btn.bit`), or unknown;
 *   - a reference: a place, written as a path from its root (a static,
 *     or a slot of a task's frame) through fields and elements, whose
 *     index may be a constant, a value at a place, or unknown.
 *
 * A parameter is what its caller passed (a by-value aggregate counts as
 * its caller's place: the copy has its contents). Two places are the
 * same event when their paths are equal, or have the same root and an
 * unknown part. Pins are claimed once and their handles are affine, so a
 * pin's index "the value at main's btn.bit" names one pin, and two
 * handles never name the same one.
 *
 * Two registrations conflict when they can be pending at once: from two
 * tasks (two spawn sites are two tasks), or from one task with several
 * instances (#[pool(N)]) unless the place is the instance's own (its
 * frame). One task registering again, in sequence or in two arms of a
 * select, is one waiter.
 *
 * A reference stored into a place the pass can name (a field of a task's
 * frame, of a static) is remembered, with the join of every reference
 * stored there, and a reference loaded from that place is what was
 * stored; an aggregate copy copies what its source held. The tasks are
 * walked again until no remembered place changes. A registration whose
 * place the pass still cannot follow (a reference stored through one it
 * cannot name, or never stored by the program) is listed as unknown by
 * gyr size --events, and warned about: it is not checked (an error with
 * --strict-events).
 *
 * The pass keeps its tables in an arena it frees when it ends; the
 * recursion is bounded by EV_MAX_DEPTH, the work by EV_MAX_WORK. */

#include "events.h"
#include "cores.h"
#include "diag.h"
#include "intern.h"
#include "types_impl.h"

#include <stdarg.h>
#include <string.h>

enum { AV_NONE, AV_INT, AV_PTR, AV_ANY };

struct av {
	uint8_t kind;
	uint8_t known;     /* INT: k is the value */
	uint8_t local;     /* PTR, INT at a place: the place is the task instance's own */
	uint8_t unknown;   /* the place has a part the pass cannot tell */
	int64_t k;
	const char *root;  /* PTR, INT at a place: the static or slot it is in */
	const char *desc;  /* the place, or the value */
};

struct ectx {
	struct ir_func *f;
	struct av *env;
	uint32_t nenv;
	uint32_t ninst;    /* instances that can run at once */
	int main;
	const char *name;
	span site;         /* the spawn */
	const struct ir_insn *spawn;
};

struct ewait {
	uint32_t ctx;
	struct av key;
	span at;           /* the instruction of the task's own function that leads to it */
};

/* A place a reference was stored into, and what was stored (the join of
 * every store). */
struct emem {
	const char *place;
	struct av v;
};

#define EV_MEMO_SIZE 4096u   /* power of 2; direct-mapped + linear probe cache */

struct ememo {
	struct ir_func *f;
	uint32_t ctx;
	uint32_t mem_gen;
	uint32_t nenv;
	uint8_t record;
	struct av *env;
	struct av ret;
};

struct ev {
	struct ir_program *ir;
	struct emem *mem;
	uint32_t nmem, capmem;
	uint32_t mem_gen;  /* bumped whenever mem or taint changes */
	uint32_t hit_rec;  /* bumped when walk stops on a recursive call */
	int track_refs;    /* at least one call can register an event */
	int taint;         /* a reference was stored where the pass cannot tell */
	int grew;          /* this round changed a remembered place */
	arena *a;
	struct ectx ctx[EV_MAX_TASKS];
	uint32_t nctx;
	struct ewait w[EV_MAX_WAITS];
	uint32_t nw;
	uint64_t work;
	int over;          /* a limit was hit (reported once) */
	int errors;
	uint32_t cur;      /* the context being walked */
	uint8_t *mat;      /* per function of ir->funcs: does a call of it matter (find_matters) */
	uint32_t *ftab;    /* function pointer -> its index in ir->funcs + 1 */
	uint32_t fmask;
	struct ememo *memo;
	struct ir_func *path[EV_MAX_DEPTH + 2];   /* the functions being walked, outermost first */
};

static const char *fmt(struct ev *E, const char *f, ...) DIAG_PRINTF(2, 3);
static const char *fmt(struct ev *E, const char *f, ...)
{
	char tmp[512];
	va_list ap;
	va_start(ap, f);
	vsnprintf(tmp, sizeof tmp, f, ap);
	va_end(ap);
	return arena_strndup(E->a, tmp, strlen(tmp));
}

static struct av av_any(void)
{
	struct av v;
	memset(&v, 0, sizeof v);
	v.kind = AV_ANY;
	return v;
}

static struct av av_int(int64_t k)
{
	struct av v = av_any();
	v.kind = AV_INT;
	v.known = 1;
	v.k = k;
	return v;
}

static int same(const struct av *a, const struct av *b)
{
	if (a->kind != b->kind)
		return 0;
	if (a->kind == AV_INT && a->known)
		return b->known && a->k == b->k;
	if (a->kind == AV_INT || a->kind == AV_PTR)
		return !a->known && !b->known && a->desc && b->desc && !strcmp(a->desc, b->desc);
	return 1;
}

/* What a register holds over all its writes. */
static struct av join(const struct av *a, const struct av *b)
{
	if (a->kind == AV_NONE)
		return *b;
	if (b->kind == AV_NONE || same(a, b))
		return *a;
	return av_any();
}

/* Does a value of type t hold a reference somewhere? */
static int has_ref(const struct type *t, int depth)
{
	if (!t || depth > 16)
		return 1;
	switch (t->kind) {
	case TY_REF:
		return 1;
	case TY_ARRAY: case TY_OPTION: case TY_BITS:
		return has_ref(t->a, depth + 1);
	case TY_RESULT:
		return has_ref(t->a, depth + 1) || has_ref(t->b, depth + 1);
	case TY_TUPLE:
		for (uint32_t i = 0; i < t->n; i++)
			if (has_ref(t->list[i], depth + 1))
				return 1;
		return 0;
	case TY_STRUCT: {
		struct node *sn = struct_node(t);
		if (!sn)
			return 1;
		for (uint32_t i = 0; i < sn->n; i++)
			if (has_ref(field_type((struct type *)t, sn->list[i]), depth + 1))
				return 1;
		return 0;
	}
	case TY_ENUM: {
		/* Copying a fieldless error code through a future's result
		 * cannot overwrite a reference. Stay conservative for payloads. */
		const struct node *en = struct_node(t);
		if (!en)
			return 1;
		for (uint32_t i = 0; i < en->n; i++)
			if (en->list[i]->n)
				return 1;
		return 0;
	}
	default:
		return 0;
	}
}

static int over(struct ev *E, span at, const char *what, int lim);

/* Remembers that v was stored at place: joined with what was stored there
 * before. */
static void mem_put(struct ev *E, span at, const char *place, const struct av *v)
{
	for (uint32_t i = 0; i < E->nmem; i++)
		if (!strcmp(E->mem[i].place, place)) {
			struct av j = join(&E->mem[i].v, v);
			if (!same(&j, &E->mem[i].v) || j.kind != E->mem[i].v.kind) {
				E->mem[i].v = j;
				E->grew = 1;
				E->mem_gen++;
			}
			return;
		}
	if (E->nmem == EV_MAX_MEM) {
		over(E, at, "EV_MAX_MEM places holding references", EV_MAX_MEM);
		return;
	}
	if (E->nmem == E->capmem) {
		uint32_t cap = E->capmem ? E->capmem * 2 : 32;
		struct emem *m = arena_alloc(E->a, cap * sizeof *m);
		if (E->nmem)
			memcpy(m, E->mem, E->nmem * sizeof *m);
		E->mem = m;
		E->capmem = cap;
	}
	E->mem[E->nmem++] = (struct emem){place, *v};
	E->grew = 1;
	E->mem_gen++;
}

/* What was stored at place, or NULL. */
static const struct av *mem_get(const struct ev *E, const char *place)
{
	for (uint32_t i = 0; i < E->nmem; i++)
		if (!strcmp(E->mem[i].place, place))
			return &E->mem[i].v;
	return NULL;
}

/* A place the pass can name exactly: a reference with no unknown part. */
static int named(const struct av *p)
{
	return p->kind == AV_PTR && !p->unknown && p->desc;
}

static int over(struct ev *E, span at, const char *what, int lim)
{
	if (!E->over) {
		error_at(at, "the two-waiters check gives up: this program needs more than %s (%d)",
			 what, lim);
		E->errors++;
	}
	E->over = 1;
	return -1;
}

static int is_register_call(const struct ir_insn *in)
{
	return in->op == IR_CALL && in->callee && in->callee->name &&
	       ((in->callee->decl && in->callee->decl->mod && in->callee->decl->name &&
		 !strcmp(in->callee->decl->mod->name, "exec.event") &&
		 !strcmp(in->callee->decl->name, "register")) ||
		!strcmp(in->callee->name, "exec.event.register"));
}

static struct av opnd(const struct av *r, const struct ir_opnd *o)
{
	if (o->kind == IRO_IMM)
		return av_int(o->imm);
	return r[o->reg];
}

static struct av walk(struct ev *E, struct ir_func *f, const struct av *env, uint32_t nenv,
		      uint32_t depth, int record, span origin);

/* Where g is, or would be, in the table from function pointers to their
 * index in ir->funcs (open addressing, at most half full). */
static uint32_t func_slot(const struct ev *E, const struct ir_func *g)
{
	uint32_t h = (uint32_t)(((uintptr_t)g >> 4) * 2654435761u) & E->fmask;
	while (E->ftab[h] && E->ir->funcs[E->ftab[h] - 1] != g)
		h = (h + 1) & E->fmask;
	return h;
}

static int stores_ref(const struct ir_func *f, const struct ir_insn *in)
{
	if (in->op == IR_STORE)
		return in->n >= 2 && in->a[1].kind == IRO_REG &&
		       f->regs[in->a[1].reg].ty->kind == TY_REF;
	return in->op == IR_MEMCPY && in->n >= 2 && has_ref(in->ty, 0);
}

/* Finds the functions a call of which can matter to the recording walk:
 * those that register a waker, spawn, make a future, or store a reference
 * (docs/exec.md §14.6), and those that call one that does. The others give
 * the walk nothing but their result, so a call of one whose result is no
 * reference or integer is not walked: the plain arithmetic under a task
 * (std.tls's field multiplications) costs the check nothing. The calls are
 * gathered once and followed backwards until nothing changes, so functions
 * that call each other count only when one of them does something. */
static void find_matters(struct ev *E)
{
	struct ir_program *ir = E->ir;
	uint32_t cap = 16, ncall = 0, n = 0;
	while (cap < ir->nfuncs * 2)
		cap *= 2;
	E->fmask = cap - 1;
	E->ftab = arena_alloc(E->a, cap * sizeof *E->ftab);
	memset(E->ftab, 0, cap * sizeof *E->ftab);
	E->mat = arena_alloc(E->a, ir->nfuncs + 1);
	memset(E->mat, 0, ir->nfuncs + 1);
	for (uint32_t k = 0; k < ir->nfuncs; k++) {
		struct ir_func *f = ir->funcs[k];
		E->ftab[func_slot(E, f)] = k + 1;
		if (!(f->flags & IRF_LOWERED))
			continue;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				ncall += in->op == IR_CALL;
				int reg = is_register_call(in);
				E->track_refs |= reg;
				E->mat[k] |= (uint8_t)(reg || in->op == IR_SPAWN || in->op == IR_FUTURE);
			}
	}
	uint32_t (*call)[2] = arena_alloc(E->a, (ncall + 1) * sizeof *call);
	for (uint32_t k = 0; k < ir->nfuncs; k++) {
		struct ir_func *f = ir->funcs[k];
		if (!(f->flags & IRF_LOWERED) || E->mat[k])
			continue;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (E->track_refs && stores_ref(f, in))
					E->mat[k] = 1;
				uint32_t g = in->op == IR_CALL && in->callee
					? E->ftab[func_slot(E, in->callee)] : 0;
				if (g) {
					call[n][0] = k;
					call[n++][1] = g - 1;
				}
			}
	}
	for (int more = 1; more;) {
		more = 0;
		for (uint32_t i = 0; i < n; i++)
			if (E->mat[call[i][1]] && !E->mat[call[i][0]])
				E->mat[call[i][0]] = 1, more = 1;
	}
}

static int matters(const struct ev *E, const struct ir_func *g)
{
	uint32_t k = E->ftab[func_slot(E, g)];
	return !k || E->mat[k - 1];
}

/* The value of one instruction's result; with record, also what it
 * registers, spawns and awaits. */
static struct av step(struct ev *E, struct ir_func *f, const struct ir_insn *in, struct av *r,
		      uint32_t depth, int record, span origin)
{
	span at = depth == 0 ? in->sp : origin;
	struct av a = in->n ? opnd(r, &in->a[0]) : av_any();
	struct av v = av_any();
	switch (in->op) {
	case IR_COPY: case IR_CAST:
		return a;
	case IR_AND: case IR_OR: case IR_XOR: case IR_ADD: case IR_SUB: case IR_MUL:
	case IR_SHL: case IR_SHR: {
		/* Float immediates carry their bit patterns, not integer values. */
		if (f->regs[in->dst].ty->kind == TY_FLOAT)
			return v;
		struct av b = opnd(r, &in->a[1]);
		if (a.kind == AV_INT && b.kind == AV_INT && a.known && b.known) {
			/* Compute on unsigned bits so wrapping arithmetic is defined. */
			uint64_t x = (uint64_t)a.k, y = (uint64_t)b.k;
			uint64_t z = in->op == IR_AND ? (x & y) : in->op == IR_OR ? (x | y)
				: in->op == IR_XOR ? (x ^ y) : in->op == IR_ADD ? x + y
				: in->op == IR_SUB ? x - y : in->op == IR_MUL ? x * y
				: in->op == IR_SHL ? (y < 64 ? x << y : 0)
				: (y < 64 ? x >> y : 0);
			return av_int((int64_t)z);
		}
		/* A mask keeps what a value is (`bit & 31` is the pin's bit). */
		if (in->op == IR_AND && a.kind == AV_INT && b.kind == AV_INT && b.known)
			return a;
		return v;
	}
	case IR_GLOBAL:
		v.kind = AV_PTR;
		v.root = v.desc = fmt(E, "@%s", in->glob ? in->glob->name : "?");
		return v;
	case IR_ADDR: {
		const struct ectx *C = &E->ctx[E->cur];
		const char *sn = in->k < f->nslots && f->slots[in->k].name ? f->slots[in->k].name : NULL;
		v.kind = AV_PTR;
		v.root = v.desc = sn ? fmt(E, "%s:%s.%s", C->name, f->name, sn)
			: fmt(E, "%s:%s.$%u", C->name, f->name, in->k);
		v.local = !C->main;
		return v;
	}
	case IR_FIELD: case IR_PAYLOAD:
		if (a.kind != AV_PTR)
			return v;
		v = a;
		v.desc = in->op == IR_FIELD
			? (in->name ? fmt(E, "%s.%s", a.desc, in->name) : fmt(E, "%s.#%u", a.desc, in->k))
			: fmt(E, "%s.<%u>.#%u", a.desc, in->k, in->j);
		return v;
	case IR_ELEM: {
		if (a.kind != AV_PTR)
			return v;
		struct av i = opnd(r, &in->a[1]);
		v = a;
		if (i.kind == AV_INT && i.known) {
			v.desc = fmt(E, "%s[%lld]", a.desc, (long long)i.k);
		} else if (i.kind == AV_INT) {
			v.desc = fmt(E, "%s[%s]", a.desc, i.desc);
			v.unknown |= i.unknown;
		} else {
			v.desc = fmt(E, "%s[?]", a.desc);
			v.unknown = 1;
		}
		return v;
	}
	case IR_LOAD:
		if (a.kind != AV_PTR || in->dst == IR_NONE)
			return v;
		if (f->regs[in->dst].ty->kind == TY_REF) {
			/* a reference read from memory: what was stored there, when
			 * every store of a reference went to a place the pass names */
			const struct av *m = named(&a) && !E->taint ? mem_get(E, a.desc) : NULL;
			return m && m->kind == AV_PTR ? *m : v;
		}
		v = a;
		v.kind = AV_INT;
		v.known = 0;
		return v;
	case IR_STORE: {
		/* Even a program without waits needs its tasks enumerated for
		 * --events, but none of its references can identify a waiter. */
		if (!E->track_refs || in->n < 2 || in->a[1].kind != IRO_REG ||
		    f->regs[in->a[1].reg].ty->kind != TY_REF)
			return v;
		struct av x = opnd(r, &in->a[1]);
		if (named(&a))
			mem_put(E, at, a.desc, &x);
		else if (!E->taint) {
			E->taint = 1;
			E->mem_gen++;
		}
		return v;
	}
	case IR_MEMCPY: {
		if (!E->track_refs || in->n < 2 || !has_ref(in->ty, 0))
			return v;
		struct av src = opnd(r, &in->a[1]);
		if (!named(&a) || !named(&src)) {
			if (!E->taint) {
				E->taint = 1;
				E->mem_gen++;
			}
			return v;
		}
		size_t n = strlen(src.desc);
		for (uint32_t i = 0; i < E->nmem; i++) {
			const char *pl = E->mem[i].place;
			if (strncmp(pl, src.desc, n) || (pl[n] != '.' && pl[n] != '['))
				continue;
			struct av x = E->mem[i].v;
			mem_put(E, at, fmt(E, "%s%s", a.desc, pl + n), &x);
		}
		return v;
	}
	case IR_CALL: {
		struct ir_func *g = in->callee;
		if (is_register_call(in)) {
			if (record) {
				if (E->nw == EV_MAX_WAITS) {
					over(E, at, "EV_MAX_WAITS registrations", EV_MAX_WAITS);
					return v;
				}
				E->w[E->nw++] = (struct ewait){E->cur, a, at};
			}
			return v;
		}
		if (!g || !(g->flags & IRF_LOWERED) || !g->nblocks)
			return v;
		int mat = matters(E, g);
		if (!E->track_refs && !mat)
			return v;
		if ((!record || !mat) &&
		    (in->dst == IR_NONE || (f->regs[in->dst].ty->kind != TY_REF &&
					    f->regs[in->dst].ty->kind != TY_INT)))
			return v;
		struct av args[IR_MAX_ARGS + 1];
		uint32_t n = 0;
		/* A constructor can store a reference (e.g. a borrowed bus)
		 * directly into the caller's aggregate result. Follow it just
		 * like a store through an explicit output parameter. */
		if (g->sret)
			args[n++] = in->sret == IR_NONE ? av_any() : r[in->sret];
		for (uint32_t k = 0; k < in->n && n <= IR_MAX_ARGS; k++)
			args[n++] = opnd(r, &in->a[k]);
		return walk(E, g, args, n, depth + 1, record && mat, at);
	}
	case IR_FUTURE: {
		struct ir_func *g = in->callee;
		if (record && g && (g->flags & IRF_LOWERED) && g->nblocks) {
			struct av args[IR_MAX_ARGS + 1];
			uint32_t base = g->sret ? 1 : 0, n = 0;
			for (uint32_t k = 0; k < base; k++)
				args[n++] = av_any();
			for (uint32_t k = 0; k < in->n && n <= IR_MAX_ARGS; k++)
				args[n++] = opnd(r, &in->a[k]);
			walk(E, g, args, n, depth + 1, 1, at);
		}
		return v;
	}
	case IR_SPAWN: {
		if (!record || !in->callee)
			return v;
		for (uint32_t c = 0; c < E->nctx; c++)
			if (E->ctx[c].spawn == in && E->ctx[c].f == in->callee)
				return v;
		if (E->nctx == EV_MAX_TASKS) {
			over(E, at, "EV_MAX_TASKS tasks", EV_MAX_TASKS);
			return v;
		}
		struct ir_func *g = in->callee;
		struct ectx *C = &E->ctx[E->nctx];
		uint32_t base = g->sret ? 1 : 0, n = 0;
		C->env = arena_alloc(E->a, (in->n + base + 1) * sizeof *C->env);
		for (uint32_t k = 0; k < base; k++)
			C->env[n++] = av_any();
		for (uint32_t k = 0; k < in->n; k++)
			C->env[n++] = opnd(r, &in->a[k]);
		C->nenv = n;
		C->f = g;
		C->ninst = g->pool ? g->pool : 1;
		C->spawn = in;
		C->site = in->sp;
		uint32_t same_fn = 0;
		for (uint32_t c = 0; c < E->nctx; c++)
			same_fn += E->ctx[c].f == g;
		C->name = same_fn ? fmt(E, "%s#%u", g->name, same_fn + 1) : g->name;
		E->nctx++;
		return v;
	}
	default:
		return v;
	}
}

static int str_eq(const char *a, const char *b)
{
	if (a == b)
		return 1;
	return a && b && !strcmp(a, b);
}

static int av_eq(const struct av *a, const struct av *b)
{
	if (a->kind != b->kind || a->known != b->known || a->local != b->local ||
	    a->unknown != b->unknown || a->k != b->k)
		return 0;
	return str_eq(a->root, b->root) && str_eq(a->desc, b->desc);
}

static uint32_t hash_str(uint32_t h, const char *s)
{
	if (!s)
		return h * 16777619u;
	for (; *s; s++)
		h = (h ^ (uint8_t)*s) * 16777619u;
	return h;
}

static uint32_t memo_hash(struct ir_func *f, uint32_t ctx, uint32_t mem_gen, int record,
			  const struct av *env, uint32_t nenv)
{
	uintptr_t fp = (uintptr_t)f;
	uint32_t h = 2166136261u ^ (uint32_t)fp ^ (uint32_t)(fp >> 32);
	h = (h ^ ctx) * 16777619u;
	h = (h ^ mem_gen) * 16777619u;
	h = (h ^ (uint32_t)record) * 16777619u;
	h = (h ^ nenv) * 16777619u;
	for (uint32_t i = 0; i < nenv; i++) {
		uint32_t tag = (uint32_t)env[i].kind | ((uint32_t)env[i].known << 8) |
			       ((uint32_t)env[i].local << 16) | ((uint32_t)env[i].unknown << 24);
		h = (h ^ tag) * 16777619u;
		h = (h ^ (uint32_t)env[i].k) * 16777619u;
		h = hash_str(h, env[i].desc);
	}
	return h & (EV_MEMO_SIZE - 1u);
}

static int memo_get(struct ev *E, struct ir_func *f, int record, const struct av *env,
		    uint32_t nenv, struct av *out)
{
	if (!E->memo)
		return 0;
	uint32_t h = memo_hash(f, E->cur, E->mem_gen, record, env, nenv);
	for (uint32_t p = 0; p < 8; p++) {
		const struct ememo *m = &E->memo[(h + p) & (EV_MEMO_SIZE - 1u)];
		if (!m->f)
			return 0;
		if (m->f != f || m->ctx != E->cur || m->mem_gen != E->mem_gen ||
		    m->record != (uint8_t)record || m->nenv != nenv)
			continue;
		int eq = 1;
		for (uint32_t i = 0; i < nenv && eq; i++)
			if (!av_eq(&m->env[i], &env[i]))
				eq = 0;
		if (eq) {
			*out = m->ret;
			return 1;
		}
	}
	return 0;
}

static void memo_put(struct ev *E, struct ir_func *f, int record, const struct av *env,
		     uint32_t nenv, struct av ret)
{
	if (!E->memo) {
		E->memo = arena_alloc(E->a, EV_MEMO_SIZE * sizeof *E->memo);
		memset(E->memo, 0, EV_MEMO_SIZE * sizeof *E->memo);
	}
	uint32_t h = memo_hash(f, E->cur, E->mem_gen, record, env, nenv);
	struct ememo *slot = &E->memo[h];
	for (uint32_t p = 0; p < 8; p++) {
		struct ememo *m = &E->memo[(h + p) & (EV_MEMO_SIZE - 1u)];
		if (!m->f || m->mem_gen != E->mem_gen) {
			slot = m;
			break;
		}
	}
	struct av *copy = NULL;
	if (nenv) {
		copy = arena_alloc(E->a, nenv * sizeof *copy);
		memcpy(copy, env, nenv * sizeof *copy);
	}
	*slot = (struct ememo){f, E->cur, E->mem_gen, nenv, (uint8_t)record, copy, ret};
}

/* Walks f with its parameters bound to env: twice for the registers'
 * values (a register written in several places, or in a loop, gets the
 * join of its writes), then, with record, once more noting what it
 * registers, spawns and awaits. Gives what f returns. */
static struct av walk(struct ev *E, struct ir_func *f, const struct av *env, uint32_t nenv,
		      uint32_t depth, int record, span origin)
{
	if (depth > EV_MAX_DEPTH) {
		if (!record)   /* only its value: unknown */
			return av_any();
		over(E, f->sp, "EV_MAX_DEPTH nested calls", EV_MAX_DEPTH);
		return av_any();
	}
	/* A function already on the path: recursion, which calls.c (plain) and
	 * the async pass (async) report; it registers nothing new here. */
	for (uint32_t d = 0; d < depth; d++)
		if (E->path[d] == f) {
			E->hit_rec++;
			return av_any();
		}
	uint32_t narg = nenv < f->nparams ? nenv : f->nparams;
	struct av cached;
	if (depth > 0 && memo_get(E, f, record, env, narg, &cached))
		return cached;
	uint32_t gen0 = E->mem_gen, rec0 = E->hit_rec, nw0 = E->nw, nctx0 = E->nctx;
	E->path[depth] = f;
	struct av *r = arena_alloc(E->a, (f->nregs ? f->nregs : 1) * sizeof *r);
	memset(r, 0, (f->nregs ? f->nregs : 1) * sizeof *r);
	for (uint32_t p = 0; p < f->nparams && p < f->nregs; p++)
		r[p] = p < nenv ? env[p] : av_any();
	struct av ret = {AV_NONE, 0, 0, 0, 0, NULL, NULL};
	/* With no registrations, all that matters is enumerating spawn
	 * sites. Only the recording pass follows these calls and futures.
	 * No register values can influence which sites it visits. */
	for (int pass = E->track_refs ? 0 : 2; pass < (record ? 3 : 2); pass++)
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (!E->track_refs && in->op != IR_CALL && in->op != IR_FUTURE &&
				    in->op != IR_SPAWN)
					continue;
				if (++E->work > EV_MAX_WORK) {
					over(E, f->sp, "EV_MAX_WORK instructions visited", EV_MAX_WORK);
					return av_any();
				}
				struct av v = step(E, f, in, r, depth, record && pass == 2, origin);
				if (in->op == IR_RET && in->n) {
					struct av x = opnd(r, &in->a[0]);
					ret = join(&ret, &x);
				}
				if (in->dst == IR_NONE || in->dst >= f->nregs || in->dst < f->nparams)
					continue;
				if (pass == 0)
					r[in->dst] = join(&r[in->dst], &v);
				else if (!same(&r[in->dst], &v))
					r[in->dst] = r[in->dst].kind == AV_NONE ? v : join(&r[in->dst], &v);
			}
	struct av out = ret.kind == AV_NONE ? av_any() : ret;
	/* A walk that stopped on a recursive call depends on the path it was
	 * made from. For the value alone that is no matter: the recursive call
	 * gave "unknown", which stands for whatever it gives on another path,
	 * and the recording walk makes its own calls, so nothing stored or
	 * registered is lost. Without this a recursive-descent parser is walked
	 * once per path through its cycle, which is exponential. */
	if (depth > 0 && !E->over && E->mem_gen == gen0 && (!record || E->hit_rec == rec0) &&
	    E->nw == nw0 && E->nctx == nctx0)
		memo_put(E, f, record, env, narg, out);
	return out;
}

/* May two registrations name one slot? */
static int alias(const struct av *a, const struct av *b)
{
	if (a->kind != AV_PTR || b->kind != AV_PTR || strcmp(a->root, b->root))
		return 0;
	return !strcmp(a->desc, b->desc) || a->unknown || b->unknown;
}

/* Every task, from main, round after round while a remembered place
 * changes (what a later task stores may be what an earlier one loads), at
 * most EV_MAX_ROUNDS times. */
static void analyse(struct ev *E)
{
	struct ir_program *ir = E->ir;
	find_matters(E);
	for (int round = 0; round < EV_MAX_ROUNDS; round++) {
		E->nctx = 0;
		E->nw = 0;
		E->work = 0;
		E->grew = 0;
		E->taint = 0;
		E->mem_gen++;
		for (uint32_t i = 0; i < ir->nfuncs && !E->nctx; i++) {
			struct ir_func *f = ir->funcs[i];
			if ((f->flags & IRF_MAIN) && (f->flags & IRF_ASYNC) && (f->flags & IRF_LOWERED)) {
				E->ctx[0] = (struct ectx){f, NULL, 0, 1, 1, "main", f->sp, NULL};
				E->nctx = 1;
			}
		}
		for (uint32_t c = 0; c < E->nctx && !E->over; c++) {
			E->cur = c;
			struct ectx *C = &E->ctx[c];
			walk(E, C->f, C->env, C->nenv, 0, 1, C->f->sp);
		}
		if (!E->grew || E->over)
			return;
	}
}

/* A registration whose place the pass cannot name: a warning (an error
 * with --strict-events), once per wait. */
static void unfollowed(struct ev *E)
{
	int strict = E->ir->p && E->ir->p->strict_events;
	for (uint32_t i = 0; i < E->nw; i++) {
		const struct ewait *w = &E->w[i];
		int dup = 0;
		for (uint32_t j = 0; j < i && !dup; j++)
			dup = E->w[j].key.kind != AV_PTR && E->w[j].at.start == w->at.start &&
			      E->w[j].at.file == w->at.file;
		if (w->key.kind == AV_PTR || dup)
			continue;
		if (strict) {
			error_at(w->at, "the two-waiters check cannot tell which event this wait registers "
				 "in (a reference it does not follow), and --strict-events refuses an "
				 "unchecked wait (docs/stdlib.md)");
			E->errors++;
		} else {
			warning_at(w->at, "the two-waiters check cannot tell which event this wait "
				   "registers in (a reference it does not follow), so it is not checked "
				   "(docs/stdlib.md)");
		}
	}
}

static int checks(struct ev *E)
{
	/* One error per pair of tasks and event. */
	uint8_t *said = arena_alloc(E->a, (size_t)E->nctx * E->nctx);
	memset(said, 0, (size_t)E->nctx * E->nctx);
	for (uint32_t i = 0; i < E->nw; i++)
		for (uint32_t j = 0; j < i; j++) {
			const struct ewait *x = &E->w[j], *y = &E->w[i];
			if (!alias(&x->key, &y->key))
				continue;
			const struct ectx *cx = &E->ctx[x->ctx], *cy = &E->ctx[y->ctx];
			int pool = cx->f == cy->f && cy->ninst > 1;
			if (x->ctx == y->ctx && (!pool || (x->key.local && y->key.local)))
				continue;
			if (said[x->ctx * E->nctx + y->ctx])
				continue;
			said[x->ctx * E->nctx + y->ctx] = said[y->ctx * E->nctx + x->ctx] = 1;
			if (pool) {
				error_at(y->at, "the event %s has two waiters: task %s runs %u instances "
					 "(#[pool(%u)]), and each can wait for it at once; an event wakes "
					 "one waiter (docs/stdlib.md)", y->key.desc, cy->f->name, cy->ninst,
					 cy->ninst);
			} else {
				error_at(y->at, "the event %s has two waiters: task %s waits for it here, "
					 "and task %s can be waiting for it at the same time; an event "
					 "wakes one waiter, so give its waits to one task and hand on what "
					 "it sees through a Channel or a Signal (docs/stdlib.md)",
					 y->key.desc, cy->name, cx->name);
				note_at(x->at, "task %s waits for %s here", cx->name, x->key.desc);
			}
			E->errors++;
			break;
		}
	return E->errors;
}

static struct ev *ev_new(arena *a, struct ir_program *ir)
{
	struct ev *E = arena_alloc(a, sizeof *E);
	memset(E, 0, sizeof *E);
	E->a = a;
	E->ir = ir;
	return E;
}

int pass_events(struct ir_program *ir)
{
	arena a = {0};
	struct ev *E = ev_new(&a, ir);
	analyse(E);
	if (!E->over) {
		checks(E);
		unfollowed(E);
	}
	int errors = E->errors;
	arena_free(&a);
	return errors;
}

/* "file:line:col" of a span, the file by its last path component. */
static const char *where(struct ev *E, span sp)
{
	uint32_t line, col;
	diag_line_col(sp.file, sp.start, &line, &col);
	const char *name = diag_file(sp.file)->name, *slash = strrchr(name, '/');
	return fmt(E, "%s:%u:%u", slash ? slash + 1 : name, line, col);
}

static void print_program(struct ir_program *ir, int levels, FILE *out)
{
	arena a = {0};
	struct ev *E = ev_new(&a, ir);
	analyse(E);
	if (!E->nctx) {
		fprintf(out, "no tasks\n");
		arena_free(&a);
		return;
	}
	uint32_t unknown = 0, shown = 0;
	for (uint32_t c = 0; c < E->nctx; c++) {
		const struct ectx *C = &E->ctx[c];
		/* its executor, where the program has priority ones (docs/exec.md §15) */
		const char *lv = !levels ? "" : C->main || !C->f || !C->f->exec
			? ", executor low" : C->f->exec == 1 ? ", executor high" : ", executor mid";
		if (C->main)
			fprintf(out, "task main: 1 instance%s\n", lv);
		else
			fprintf(out, "task %s: %u instance%s, spawned at %s%s\n", C->name, C->ninst,
				C->ninst == 1 ? "" : "s", where(E, C->site), lv);
		for (uint32_t i = 0; i < E->nw; i++) {
			const struct ewait *w = &E->w[i];
			if (w->ctx != c)
				continue;
			int dup = 0;
			for (uint32_t j = 0; j < i && !dup; j++)
				dup = E->w[j].ctx == c && E->w[j].key.kind == w->key.kind &&
				      (w->key.kind != AV_PTR || !strcmp(E->w[j].key.desc, w->key.desc)) &&
				      E->w[j].at.start == w->at.start;
			if (dup)
				continue;
			shown++;
			if (w->key.kind != AV_PTR) {
				unknown++;
				fprintf(out, "  ? (a slot the check cannot follow), waited for at %s\n",
					where(E, w->at));
			} else {
				fprintf(out, "  %s%s, waited for at %s\n", w->key.desc,
					w->key.local ? " (the instance's own)" : "", where(E, w->at));
			}
		}
	}
	fprintf(out, "%u task%s, %u wait%s on events%s%s\n", E->nctx, E->nctx == 1 ? "" : "s",
		shown, shown == 1 ? "" : "s", unknown ? ", some not followed" : "",
		E->over ? " (the check gave up)" : "");
	arena_free(&a);
}

/* Each program's tasks and events (docs/cores.md §8): core 0's, then each
 * core block's that runs an executor, after "the program of core N:". */
void events_print(struct ir_program *ir, FILE *out)
{
	int full, levels;
	cores_exec(ir->p, 0, &full, &levels);
	print_program(ir, levels, out);
	for (uint32_t k = 1; k < 4; k++)
		for (struct ir_program *c = ir->linked; c; c = c->linked)
			if (c->core == k && cores_exec(ir->p, k, &full, &levels)) {
				fprintf(out, "the program of core %u:\n", k);
				print_program(c, levels, out);
			}
}
