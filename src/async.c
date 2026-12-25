/* Async lowering: every async fn becomes a state machine. docs/async.md
 * is the spec; the section numbers below refer to it.
 *
 * Layout of this file:
 *
 *   1. common: types, the log, the pass's tables;
 *   2. scanning a function: where its futures and handles come from;
 *   3. analysing a machine: points, liveness, slots, owned affine values;
 *   4. state structs: which fields share bytes, in nesting order;
 *   5. tasks and spawn sites;
 *   6. cancellation: which machines need it, closers;
 *   7. emitting code: the rewrite of a body, poll and cancel functions;
 *   8. the pass, the dump of the task table, -v.
 *
 * The pass keeps its tables in an arena it frees when it ends; what it
 * leaves on the program (functions, states, the task table) lives in the
 * program's arena. Nothing recurses beyond the types it closes (bounded
 * by ASYNC_MAX_NEST): the analyses are worklists over blocks and the
 * nesting order is an explicit stack. */

#include "async.h"
#include "ast.h"
#include "cores.h"
#include "diag.h"
#include "host.h"
#include "intern.h"
#include "manifest.h"

#include <assert.h>
#include <inttypes.h>
#include <stdarg.h>
#include <string.h>

/* ---- 1. common ------------------------------------------------------------ */

enum { PT_AWAIT, PT_SELECT, PT_WAIT };      /* kinds of suspension point */
enum { FS_NESTED = 1, FS_WAIT, FS_PEND };   /* kinds of future (FS_PEND: pending()) */
enum { RM_NONE, RM_GLOBAL, RM_ADDR, RM_BYVAL, RM_SRET, RM_MANY };

struct mach;

/* A future made in a function: by `future` (a nested machine) or by
 * `intrinsic wait` (a flag). */
struct fsrc {
	uint8_t kind;
	struct mach *g;            /* FS_NESTED */
	const struct ir_insn *in;  /* the instruction that makes it */
	int32_t field;             /* in a machine: its field (nested state or flag), or -1 */
	uint32_t slot;             /* in a plain function: the slot of a nested state */
	uint32_t flagreg;          /* FS_WAIT: the flag's register (source numbering) */
	struct ir_static *flagglob;    /* FS_WAIT: the static the flag always is, or NULL */
};

/* Where the async values of one function come from. */
struct fscan {
	int32_t *fut;              /* per register: index into futs, -1 */
	struct mach **task;        /* per register of type Handle: its task's machine */
	struct fsrc *futs;
	uint32_t nfuts, capfuts;
	int busy;                  /* the function has async instructions or values */
};

struct point {
	uint8_t kind;              /* PT_* */
	uint32_t block;            /* the block it ends */
	const struct ir_insn *term;    /* its terminator (source) */
	const struct ir_insn *spawn;   /* PT_WAIT: the spawn that waits */
	uint64_t *live;            /* registers live across it */
	struct decl **owned;       /* affine locals owned there (affine.c) */
	uint32_t nowned;
	int32_t *cancels;          /* nested futures live there, the awaited first */
	uint32_t ncancels;
	uint32_t waitreg;          /* PT_WAIT: the found slot (poll numbering) */
	uint32_t reload, poll, pend;   /* blocks of the poll function */
};

struct mach {
	struct ir_func *f;
	struct fscan S;
	struct point *pts;
	uint32_t npts;
	int32_t *ptof;             /* per block: the point it ends, or -1 */
	uint32_t nw;               /* 64-bit words per register set */
	uint64_t *livein;          /* per block */
	uint8_t *remat;            /* per register: RM_* */
	uint8_t *pdef;             /* per parameter register: written in the body */
	uint32_t *rematk;          /* RM_ADDR: the slot */
	struct ir_static **rematg; /* RM_GLOBAL: the static */
	int32_t *regfield;         /* per register: the field holding it, or -1 */
	int32_t *slotfield;        /* per slot */
	uint8_t *held_start;       /* per register: a parameter held at START */
	int32_t retfield;
	struct ir_state_field *fl; /* the fields, in order */
	uint32_t nfl, capfl;
	struct ir_state *st;
	int mark;                  /* nesting order: 0 new, 1 on the stack, 2 done */
	int needed;                /* something may cancel it */
	/* what made it needed: the future instruction in the function that
	 * cancels it (or whose machine is needed), for the error of §7 */
	const struct ir_insn *why_in;
	struct ir_func *why_f;
	struct mach *why_m;
	int glue;                  /* cancelling it closes something: a cancel function */
	int flagged;               /* a handle may cancel it: the poll tests the bit */
	int bad;                   /* reported: no code for it */
	uint32_t depth;
	struct task *task;
};

struct site {
	const struct ir_insn *in;
	struct ir_func *f;
	int loop;
};

struct task {
	struct mach *m;
	struct site *sites;
	uint32_t nsites, capsites;
	uint32_t slots;
	int main;
	struct ir_static *st;
	uint32_t first;
	int auto_start;            /* on the executor, started by its first poll (§6) */
	uint32_t dyn, isize;       /* #[pool(dynamic)]: its data stack + 1, an instance's bytes */
};

struct closer {
	struct type *t;
	struct ir_func *fn;        /* NULL: none (reported) */
};

/* The affine values owned at one await or select (affine.c). */
struct owned {
	span sp;
	span inner;                /* await spawn: the spawned call's span */
	struct decl **d;
	uint32_t n;
};

struct ctx {
	struct ir_program *ir;
	arena a;
	struct type *u8, *usize, *tbool;
	struct type *hidx;         /* a handle: the index of a slot or instance, u8 (u16 on a host) */
	const char *ram;
	struct mach **m;
	uint32_t nm;
	struct task **tasks;
	uint32_t ntasks, nslots;
	int32_t *siteslot;         /* per spawn site: its fixed slot, or -1 (a pool) */
	struct closer *cl;
	uint32_t ncl, capcl;
	struct owned *ow;          /* scratch for affine_suspensions */
	uint32_t now, capow;
	int errors;
	/* The micro executor's hooks (docs/exec.md §3), when the program runs
	 * on it: exec.event.ready(slot) after a spawn, exec.event.wake() where
	 * something a task may wait for happens. */
	struct ir_func *ready, *wake;
	/* exec.event.main_end(), where the executor's exec.event has one (a
	 * host's, docs/exec.md §16): called when async fn main returns. */
	struct ir_func *main_end;
	/* .block() where no executor runs (docs/exec.md §3.3): on a future
	 * that suspends on exec.event.pending(), each turn of its loop calls
	 * exec.event.spin(), and when hal.timer.tick's handler is bound the
	 * loop starts the tick first with the manifest's tick_start(). */
	struct ir_func *spin, *tick;
	int executor;              /* the program runs an executor (micro or full) */
	/* The full executor (docs/exec.md §14): its wakers (one ready bit
	 * each: every static slot, then every dynamic pool), the ready mask
	 * as wide as they need, the timer queue's two arrays. */
	int full;
	uint32_t nwakers;
	struct ir_static *rdy, *tqwhen, *tqwho;
	struct type *u32;
	/* The executors (docs/exec.md §15): executor e's wakers (global ready
	 * bits) and its ready mask; [0] is thread mode's, whose mask is rdy.
	 * prio: the program has priority executors (1 high, 2 mid). */
	int prio;
	struct inst {
		uint32_t mask;
		struct ir_static *rdy;
	} inst[EXEC_MAX_LEVELS];
	struct ir_func *setcur;    /* exec.event.set_current, for poll_level */
	struct ir_static *curinst; /* a host's: the dynamic instance being polled + 1, 0 none */
};

static void vlog(const struct ir_program *ir, const char *fmt, ...) DIAG_PRINTF(2, 3);
static void vlog(const struct ir_program *ir, const char *fmt, ...)
{
	if (!ir->log)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(ir->log, fmt, ap);
	va_end(ap);
}

static void err(struct ctx *C, span sp, const char *fmt, ...) DIAG_PRINTF(3, 4);
static void err(struct ctx *C, span sp, const char *fmt, ...)
{
	char msg[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	error_at(sp, "%s", msg);
	C->errors++;
}

static void *grow(arena *a, void *p, uint32_t n, uint32_t *cap, size_t sz)
{
	if (n < *cap)
		return p;
	uint32_t nc = *cap ? *cap * 2 : 8;
	void *q = arena_alloc(a, nc * sz);
	if (p)
		memcpy(q, p, (size_t)*cap * sz);
	*cap = nc;
	return q;
}

static const char *pname(struct ctx *C, const char *fmt, ...) DIAG_PRINTF(2, 3);
static const char *pname(struct ctx *C, const char *fmt, ...)
{
	char tmp[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(tmp, sizeof tmp, fmt, ap);
	va_end(ap);
	return arena_strndup(&C->ir->a, tmp, strlen(tmp));
}

static const char *tstr(const struct type *t)
{
	static char bufs[4][160];
	static int k;
	k = (k + 1) & 3;
	return type_str(t, bufs[k], sizeof bufs[k]);
}

static const char *plural(uint32_t n, const char *one, const char *many)
{
	return n == 1 ? one : many;
}

static struct type *t_int(struct ctx *C, const char *name, int bits)
{
	struct type k = {.kind = TY_INT, .bits = (uint16_t)bits,
			 .name = intern_cstr(&C->ir->p->names, name)};
	return type_intern(&k);
}

static struct type *ref_to(struct ctx *C, struct type *t)
{
	struct type k = {.kind = TY_REF, .a = t, .sub = REF_MUT, .name = C->ram};
	return type_intern(&k);
}

static int is_fut(const struct type *t)
{
	return t && t->kind == TY_FUTURE;
}

static int is_ref_ty(const struct type *t)
{
	return t && t->kind == TY_REF;
}

static int is_handle(const struct type *t)
{
	return t && t->kind == TY_HANDLE;
}

/* Does t hold a handle at any depth (a Result<Handle<T>, Busy<f>>)? */
static int has_handle(const struct type *t, uint32_t depth)
{
	if (!t || depth > ASYNC_MAX_NEST)
		return 0;
	if (t->kind == TY_HANDLE)
		return 1;
	if (t->kind == TY_FN)
		return 0;
	if (has_handle(t->a, depth + 1) || has_handle(t->b, depth + 1))
		return 1;
	for (uint32_t i = 0; i < t->n; i++)
		if (has_handle(t->list[i], depth + 1))
			return 1;
	return 0;
}

/* t with every Handle<T> in it a u8 (a u16 on a host, docs/async.md
 * §6), the slot index it is after the pass (§6): the same layout, so a
 * Result<Handle<T>, Busy<f>> in memory keeps its bytes. */
static struct type *hmap(struct ctx *C, struct type *t, uint32_t depth)
{
	if (!t || !has_handle(t, depth))
		return t;
	if (t->kind == TY_HANDLE)
		return C->hidx;
	struct type k = *t;
	k.a = hmap(C, t->a, depth + 1);
	k.b = hmap(C, t->b, depth + 1);
	if (t->n) {
		k.list = arena_alloc(&C->a, t->n * sizeof *k.list);
		for (uint32_t i = 0; i < t->n; i++)
			k.list[i] = hmap(C, t->list[i], depth + 1);
	}
	return type_intern(&k);
}

static struct type *ht(struct ctx *C, struct type *t)
{
	return hmap(C, t, 0);
}

static int no_value(const struct type *t)
{
	return !t || t->kind == TY_UNIT || t->kind == TY_NEVER;
}

static int bit(const uint64_t *s, uint32_t i)
{
	return (int)(s[i / 64] >> (i % 64) & 1);
}

static void setbit(uint64_t *s, uint32_t i)
{
	s[i / 64] |= UINT64_C(1) << (i % 64);
}

static struct mach *mach_of(struct ctx *C, const struct ir_func *g)
{
	return g && g->mark && g->mark <= C->nm && C->m[g->mark - 1]->f == g ? C->m[g->mark - 1]
									      : NULL;
}

/* A name the pass makes must not be the name of a function or static the
 * program has already (a module whose path is the async function's). */
static int name_taken(struct ctx *C, const char *name, span at)
{
	for (uint32_t i = 0; i < C->ir->nfuncs; i++)
		if (!strcmp(C->ir->funcs[i]->name, name))
			goto taken;
	for (uint32_t i = 0; i < C->ir->nstatics; i++)
		if (!strcmp(C->ir->statics[i]->name, name))
			goto taken;
	return 0;
taken:
	err(C, at, "async lowering names a function or static '%s', which the program already "
	    "has", name);
	return 1;
}

static const char *unsupported = "is not supported by the Phase 1 async lowering";

/* ---- 2. scanning a function ----------------------------------------------- */

static int32_t new_fsrc(struct ctx *C, struct fscan *S, const struct ir_insn *in, int kind)
{
	S->futs = grow(&C->a, S->futs, S->nfuts, &S->capfuts, sizeof *S->futs);
	struct fsrc *s = &S->futs[S->nfuts];
	memset(s, 0, sizeof *s);
	s->kind = (uint8_t)kind;
	s->in = in;
	s->field = -1;
	s->slot = IR_NONE;
	s->flagreg = IR_NONE;
	return (int32_t)S->nfuts++;
}

enum { NO_SLOT = -1, MANY_SLOTS = -2 };

/* Joins slot s into *into: NO_SLOT adds nothing, two slots are many. */
static int join_slot(int32_t *into, int32_t s)
{
	if (s == NO_SLOT || *into == s || *into == MANY_SLOTS)
		return 0;
	*into = *into == NO_SLOT ? s : MANY_SLOTS;
	return 1;
}

/* Joins task g into *into; returns 1 if it changed, -1 for two tasks. */
static int join_task(struct mach **into, struct mach *g)
{
	if (!g || *into == g)
		return 0;
	if (*into)
		return -1;
	*into = g;
	return 1;
}

/* Where the handles in f's memory come from (§6): a spawn writes its
 * Result<Handle<T>, Busy<G>> into a slot, which match, `if let` and
 * or_else copy (memcpy) and read (load of the Ok payload); a handle may
 * be stored into a slot (an Option<Handle<T>>) and loaded back. Per
 * register, the one slot whose bytes it addresses (addr, then field,
 * elem, payload, copy); per slot, the task whose handles it holds. */
struct hmem {
	int32_t *rslot;            /* per register: NO_SLOT, a slot, MANY_SLOTS */
	struct mach **sorg;        /* per slot: the task of the handles in it */
};

/* One round over f: returns 1 if something changed, -1 after an error. */
static int mem_step(struct ctx *C, struct ir_func *f, struct fscan *S, struct hmem *H)
{
	uint32_t nr = f->nregs;
	int changed = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			uint32_t r0 = in->n && in->a[0].kind == IRO_REG && in->a[0].reg < nr
				? in->a[0].reg : IR_NONE;
			int32_t s0 = r0 != IR_NONE ? H->rslot[r0] : NO_SLOT;
			int rc = 0;
			switch (in->op) {
			case IR_ADDR:
				if (in->dst < nr)
					changed |= join_slot(&H->rslot[in->dst], (int32_t)in->k);
				break;
			case IR_COPY: case IR_FIELD: case IR_ELEM: case IR_PAYLOAD: case IR_NEXT_VARIANT:
				if (in->dst < nr && r0 != IR_NONE && is_ref_ty(f->regs[in->dst].ty))
					changed |= join_slot(&H->rslot[in->dst], s0);
				break;
			case IR_SPAWN:
				if (in->sret < nr && H->rslot[in->sret] >= 0)
					rc = join_task(&H->sorg[H->rslot[in->sret]], mach_of(C, in->callee));
				break;
			case IR_MEMCPY: {
				uint32_t r1 = in->a[1].kind == IRO_REG && in->a[1].reg < nr
					? in->a[1].reg : IR_NONE;
				int32_t s1 = r1 != IR_NONE ? H->rslot[r1] : NO_SLOT;
				if (s0 >= 0 && s1 >= 0 && has_handle(in->ty, 0))
					rc = join_task(&H->sorg[s0], H->sorg[s1]);
				break;
			}
			case IR_STORE:
				if (s0 >= 0 && in->a[1].kind == IRO_REG && in->a[1].reg < nr &&
				    is_handle(f->regs[in->a[1].reg].ty))
					rc = join_task(&H->sorg[s0], S->task[in->a[1].reg]);
				break;
			case IR_LOAD:
				if (s0 >= 0 && in->dst < nr && is_handle(f->regs[in->dst].ty))
					rc = join_task(&S->task[in->dst], H->sorg[s0]);
				break;
			default:
				break;
			}
			if (rc < 0) {
				err(C, in->sp, "a handle that may come from spawns of more than one "
				    "function %s", unsupported);
				return -1;
			}
			changed |= rc;
		}
	return changed;
}

/* A handle goes into memory only of a slot of its own (through an
 * address of one slot), and comes out only of one whose task is known. */
static int mem_check(struct ctx *C, struct ir_func *f, struct hmem *H)
{
	uint32_t nr = f->nregs;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			int32_t s0 = in->n && in->a[0].kind == IRO_REG && in->a[0].reg < nr
				? H->rslot[in->a[0].reg] : NO_SLOT;
			if (in->op == IR_STORE && in->a[1].kind == IRO_REG && in->a[1].reg < nr &&
			    is_handle(f->regs[in->a[1].reg].ty) && s0 < 0) {
				err(C, in->sp, "a handle stored outside the function's own memory %s",
				    unsupported);
				return -1;
			}
			if (in->op == IR_LOAD && in->dst < nr && is_handle(f->regs[in->dst].ty) &&
			    (s0 < 0 || !H->sorg[s0])) {
				err(C, in->sp, "a handle read from memory that no spawn of this function "
				    "wrote %s", unsupported);
				return -1;
			}
		}
	return 0;
}

static void two_sources(struct ctx *C, span sp)
{
	err(C, sp, "this future may come from more than one call, so which async fn it runs is not "
	    "known here: await each call where it is made (in each branch), or spawn it");
}

/* The futures and handles of f, traced from the instruction that makes
 * each through `copy` (and, for handles, through the function's own
 * memory, scan_mem). Reports a future or handle that comes from anywhere
 * else, or goes anywhere but await, select, cancel and block (or, a
 * handle, into a slot). Returns -1 after an error. */
static int scan_fn(struct ctx *C, struct ir_func *f, struct fscan *S)
{
	uint32_t nr = f->nregs;
	S->fut = arena_alloc(&C->a, (nr ? nr : 1) * sizeof *S->fut);
	S->task = arena_alloc(&C->a, (nr ? nr : 1) * sizeof *S->task);
	for (uint32_t r = 0; r < nr; r++) {
		S->fut[r] = -1;
		if (is_fut(f->regs[r].ty) || has_handle(f->regs[r].ty, 0))
			S->busy = 1;
	}
	for (uint32_t sl = 0; sl < f->nslots; sl++)
		if (has_handle(f->slots[sl].ty, 0))
			S->busy = 1;
	if (is_fut(f->ret) || has_handle(f->ret, 0)) {
		err(C, f->sp, "returning a future or a handle %s", unsupported);
		return -1;
	}
	for (uint32_t r = 0; r < f->nparams; r++)
		if (is_fut(f->regs[r].ty) || has_handle(f->regs[r].ty, 0)) {
			err(C, f->sp, "a future or a handle as a parameter %s", unsupported);
			return -1;
		}
	int bad = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if ((ir_op_flags(in->op) & IR_ASYNC) ||
			    (in->op == IR_INTRINSIC && (in->aux == IRI_BLOCK || in->aux == IRI_WAIT ||
							in->aux == IRI_PENDING)))
				S->busy = 1;
			if (in->op == IR_FUTURE && in->dst < nr) {
				int32_t k = new_fsrc(C, S, in, FS_NESTED), was = S->fut[in->dst];
				S->futs[k].g = mach_of(C, in->callee);
				/* a register two calls write (a copy made plain): its
				 * state is one field, so both are of one function */
				if (was >= 0 && (S->futs[was].kind != FS_NESTED ||
						 S->futs[was].g != S->futs[k].g)) {
					two_sources(C, in->sp);
					return -1;
				}
				S->fut[in->dst] = k;
			} else if (in->op == IR_INTRINSIC && in->aux == IRI_WAIT && in->dst < nr) {
				int32_t k = new_fsrc(C, S, in, FS_WAIT);
				S->futs[k].flagreg = in->a[0].reg;
				S->fut[in->dst] = k;
			} else if (in->op == IR_INTRINSIC && in->aux == IRI_PENDING && in->dst < nr) {
				S->fut[in->dst] = new_fsrc(C, S, in, FS_PEND);
			} else if (in->op == IR_SPAWN && in->dst < nr) {
				S->task[in->dst] = mach_of(C, in->callee);
			}
		}
	/* Copies, to a fixpoint (each pass settles at least one more), with
	 * the handles that come through memory. */
	struct hmem H;
	H.rslot = arena_alloc(&C->a, (nr ? nr : 1) * sizeof *H.rslot);
	H.sorg = arena_alloc(&C->a, (f->nslots ? f->nslots : 1) * sizeof *H.sorg);
	for (uint32_t r = 0; r < nr; r++)
		H.rslot[r] = NO_SLOT;
	for (int changed = 1; changed && !bad;) {
		int m = mem_step(C, f, S, &H);
		if (m < 0)
			return -1;
		changed = m;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->op != IR_COPY || in->dst >= nr || in->a[0].kind != IRO_REG)
					continue;
				uint32_t d = in->dst, s = in->a[0].reg;
				if (is_fut(f->regs[d].ty) && S->fut[s] >= 0 && S->fut[d] != S->fut[s]) {
					if (S->fut[d] >= 0) {
						two_sources(C, in->sp);
						bad = 1;
					}
					S->fut[d] = S->fut[s];
					changed = 1;
				}
				if (is_handle(f->regs[d].ty) && S->task[s] && S->task[d] != S->task[s]) {
					if (S->task[d]) {
						err(C, in->sp, "a handle that may come from spawns of more "
						    "than one function %s", unsupported);
						bad = 1;
					}
					S->task[d] = S->task[s];
					changed = 1;
				}
			}
	}
	if (bad || mem_check(C, f, &H))
		return -1;
	/* Definitions and uses. */
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			int ok_use = in->op == IR_AWAIT_POINT || in->op == IR_AWAIT_TAKE ||
				     in->op == IR_SELECT || in->op == IR_CANCEL || in->op == IR_COPY ||
				     (in->op == IR_INTRINSIC && in->aux == IRI_BLOCK);
			for (uint32_t k = 0; k < in->n; k++) {
				if (in->a[k].kind != IRO_REG || in->a[k].reg >= nr)
					continue;
				const struct type *t = f->regs[in->a[k].reg].ty;
				if ((is_fut(t) || is_handle(t)) && !ok_use &&
				    !(is_handle(t) && in->op == IR_STORE && k == 1)) {
					err(C, in->sp, "a future or a handle used as a value (passed, stored or "
					    "returned) %s", unsupported);
					return -1;
				}
				if ((is_fut(t) && S->fut[in->a[k].reg] < 0) ||
				    (is_handle(t) && !S->task[in->a[k].reg])) {
					err(C, in->sp, "a future or a handle that does not come from a call "
					    "or spawn in this function %s", unsupported);
					return -1;
				}
			}
			if (in->dst < nr && (is_fut(f->regs[in->dst].ty) ||
					     is_handle(f->regs[in->dst].ty)) &&
			    in->op != IR_FUTURE && in->op != IR_SPAWN && in->op != IR_COPY &&
			    !(in->op == IR_INTRINSIC && (in->aux == IRI_WAIT || in->aux == IRI_PENDING)) &&
			    !(in->op == IR_LOAD && is_handle(f->regs[in->dst].ty))) {
				err(C, in->sp, "a future or a handle read from memory %s", unsupported);
				return -1;
			}
			if (in->op == IR_INTRINSIC && in->aux == IRI_BLOCK && in->a[0].kind == IRO_REG &&
			    is_handle(f->regs[in->a[0].reg].ty)) {
				err(C, in->sp, "blocking on a handle %s", unsupported);
				return -1;
			}
		}
	for (uint32_t k = 0; k < S->nfuts; k++)
		if (S->futs[k].kind == FS_NESTED && !S->futs[k].g) {
			err(C, S->futs[k].in->sp, "a future of a function that is not lowered %s",
			    unsupported);
			return -1;
		}
	return 0;
}

/* ---- 3. analysing a machine ---------------------------------------------- */

/* Splits each `spawn … wait` of an async function off into a block of its
 * own, ended by a suspension point (an await_point without operands that
 * names the spawn's callee), so that every point ends a block. */
static void split_waits(struct ctx *C, struct ir_func *f)
{
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			if (bb->ins[i].op != IR_SPAWN || bb->ins[i].aux != 1)
				continue;
			uint32_t nb = ir_block_new(C->ir, f);
			bb = &f->blocks[b];
			for (uint32_t j = i; j < bb->n; j++)
				ir_append(C->ir, f, nb, &bb->ins[j]);
			f->blocks[nb].ins[0].aux = 2;  /* spawns into the slot the point found */
			struct ir_insn t = {0};
			t.op = IR_AWAIT_POINT;
			t.dst = t.sret = IR_NONE;
			t.aux = 1;
			t.callee = bb->ins[i].callee;
			t.k = bb->ins[i].k;
			t.sp = bb->ins[i].sp;
			t.succ = &nb;
			t.nsucc = 1;
			bb->n = i;
			ir_append(C->ir, f, b, &t);
			break;  /* the rest of the block is nb now, scanned in its turn */
		}
	}
}

static void uses_of(const struct ir_insn *in, uint32_t *r, uint32_t *n)
{
	*n = 0;
	for (uint32_t k = 0; k < in->n; k++)
		if (in->a[k].kind == IRO_REG)
			r[(*n)++] = in->a[k].reg;
	if (in->sret != IR_NONE)
		r[(*n)++] = in->sret;
}

/* Registers live on entry to each block: a backward dataflow, iterated
 * over the blocks from last to first until nothing changes. */
static void liveness(struct ctx *C, struct mach *M)
{
	struct ir_func *f = M->f;
	uint32_t nb = f->nblocks, nw = M->nw;
	uint64_t *use = arena_alloc(&C->a, (size_t)nb * nw * sizeof *use);
	uint64_t *def = arena_alloc(&C->a, (size_t)nb * nw * sizeof *def);
	uint64_t *cur = arena_alloc(&C->a, nw * sizeof *cur);
	uint32_t ops[IR_MAX_ARGS + 2], n;
	M->livein = arena_alloc(&C->a, (size_t)nb * nw * sizeof *M->livein);
	for (uint32_t b = 0; b < nb; b++) {
		uint64_t *u = use + (size_t)b * nw, *d = def + (size_t)b * nw;
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			uses_of(in, ops, &n);
			for (uint32_t k = 0; k < n; k++)
				if (ops[k] < f->nregs && !bit(d, ops[k]))
					setbit(u, ops[k]);
			if (in->dst < f->nregs)
				setbit(d, in->dst);
		}
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = nb; b-- > 0;) {
			const struct ir_block *bb = &f->blocks[b];
			const struct ir_insn *t = &bb->ins[bb->n - 1];
			memset(cur, 0, nw * sizeof *cur);
			for (uint32_t k = 0; k < t->nsucc; k++)
				for (uint32_t w = 0; w < nw; w++)
					cur[w] |= M->livein[(size_t)t->succ[k] * nw + w];
			uint64_t *li = M->livein + (size_t)b * nw;
			for (uint32_t w = 0; w < nw; w++) {
				uint64_t v = use[(size_t)b * nw + w] | (cur[w] & ~def[(size_t)b * nw + w]);
				if (v != li[w]) {
					li[w] = v;
					changed = 1;
				}
			}
		}
	}
}

/* Registers that are always the same address: every write is `global` of
 * one static, `addr` of one slot, or a `copy` of a register that is
 * (an optimistic fixpoint: a copy of a register not settled yet adds
 * nothing until it is); parameters held by address. A parameter that
 * some instruction writes is marked in pdef. */
static void find_remat(struct ctx *C, struct mach *M)
{
	struct ir_func *f = M->f;
	uint32_t nr = f->nregs ? f->nregs : 1;
	M->remat = arena_alloc(&C->a, nr);
	M->rematk = arena_alloc(&C->a, nr * sizeof *M->rematk);
	M->rematg = arena_alloc(&C->a, nr * sizeof *M->rematg);
	M->pdef = arena_alloc(&C->a, nr);
	uint8_t *copied = arena_alloc(&C->a, nr);  /* written by a copy of an unsettled one */
	for (uint32_t r = 0; r < f->nparams; r++) {
		if (f->sret && r == 0)
			M->remat[r] = RM_SRET;
		else if (f->byval && f->byval[r])
			M->remat[r] = RM_BYVAL;
		else
			M->remat[r] = RM_MANY;
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				uint32_t d = in->dst;
				if (d < f->nparams)
					M->pdef[d] = 1;
				if (d >= f->nregs || d < f->nparams || M->remat[d] == RM_MANY)
					continue;
				uint8_t kind = RM_MANY;
				struct ir_static *g = NULL;
				uint32_t k = 0;
				if (in->op == IR_GLOBAL) {
					kind = RM_GLOBAL;
					g = in->glob;
				} else if (in->op == IR_ADDR) {
					kind = RM_ADDR;
					k = in->k;
				} else if (in->op == IR_COPY && in->a[0].kind == IRO_REG) {
					uint32_t x = in->a[0].reg;
					kind = M->remat[x];
					g = M->rematg[x];
					k = M->rematk[x];
					if (kind == RM_NONE) {
						copied[d] = 1;
						continue;
					}
					if (kind != RM_GLOBAL && kind != RM_ADDR)
						kind = RM_MANY;
				}
				uint8_t *r = &M->remat[d];
				if (*r == RM_NONE) {
					*r = kind;
					M->rematg[d] = g;
					M->rematk[d] = k;
					changed = 1;
				} else if (*r != kind || M->rematg[d] != g || M->rematk[d] != k) {
					*r = RM_MANY;
					changed = 1;
				}
			}
	}
	for (uint32_t r = f->nparams; r < f->nregs; r++)
		if (M->remat[r] == RM_NONE && copied[r])
			M->remat[r] = RM_MANY;
}

/* Does this instruction use operand k as a plain address (§4), so a slot
 * address there does not escape? */
static int plain_use(const struct ir_insn *in, uint32_t k)
{
	switch (in->op) {
	case IR_LOAD: case IR_FIELD: case IR_ELEM: case IR_PAYLOAD: case IR_LEN: case IR_SET_LEN:
	case IR_GET_TAG: case IR_SET_TAG: case IR_MKSLICE: case IR_COPY: case IR_NEXT_VARIANT:
		return k == 0 || in->op == IR_ELEM || in->op == IR_MKSLICE;
	case IR_STORE: case IR_FILL:
		return k == 0;
	case IR_MEMCPY:
		return 1;
	case IR_EQ: case IR_NE:
		return 1;
	case IR_INTRINSIC:
		return k == 0 && in->aux != IRI_WAIT && in->aux != IRI_BLOCK;
	case IR_CALL: case IR_FUTURE: case IR_SPAWN: {
		const struct ir_func *g = in->callee;
		uint32_t r = k + (g && g->sret ? 1 : 0);
		return g && g->byval && r < g->nparams && g->byval[r];
	}
	default:
		return 0;
	}
}

/* The slot that in writes whole through operand k (or its sret, k ==
 * in->n), or IR_NONE: a call's or await's result in place, a memcpy or
 * fill of the whole slot, a store of a scalar slot, the tag of a slot with
 * no payload bytes. Only through a register that is always that slot's
 * address. */
static uint32_t kills(const struct mach *M, const struct ir_insn *in, uint32_t *k)
{
	const struct ir_func *f = M->f;
	uint32_t r = IR_NONE;
	*k = UINT32_MAX;
	switch (in->op) {
	case IR_CALL: case IR_AWAIT_TAKE: case IR_INTRINSIC: case IR_SPAWN:
		r = in->sret;
		*k = in->n;
		break;
	case IR_MEMCPY: case IR_FILL: case IR_STORE: case IR_SET_TAG:
		r = in->a[0].kind == IRO_REG ? in->a[0].reg : IR_NONE;
		*k = 0;
		break;
	default:
		return IR_NONE;
	}
	if (r >= f->nregs || M->remat[r] != RM_ADDR)
		return IR_NONE;
	uint32_t s = M->rematk[r];
	struct type *t = f->slots[s].ty;
	if (in->op == IR_STORE && !ir_is_scalar(t))
		return IR_NONE;
	if (in->op == IR_SET_TAG) {
		int64_t tag;
		uint32_t tsz = 1, poff;
		struct type *ft[4];
		uint32_t offs[4];
		if (type_layout(t) != 0 || t->kind == TY_RESULT)
			return IR_NONE;
		if (t->kind == TY_ENUM)
			type_variant(t, 0, &tag, &tsz, &poff, ft, offs, 4);
		else if (t->kind == TY_OPTION && t->a->kind == TY_UNIT)
			tsz = 1;
		else
			return IR_NONE;
		if (t->size != tsz)
			return IR_NONE;
	}
	return s;
}

/* Which slots live in the state (§4): live across a point (accessed
 * before it, and read after it before being written whole), escaping, or
 * holding an affine value owned at a point (done by the caller). */
static void find_slots(struct ctx *C, struct mach *M, uint8_t *in_state)
{
	struct ir_func *f = M->f;
	uint32_t ns = f->nslots, nr = f->nregs, nb = f->nblocks;
	if (!ns)
		return;
	uint32_t sw = (ns + 63) / 64;
	if ((uint64_t)nr * sw > (UINT64_C(1) << 20) || (uint64_t)nb * sw > (UINT64_C(1) << 20)) {
		memset(in_state, 1, ns);  /* too big to analyse: all of them, which is sound */
		return;
	}
	uint64_t *prov = arena_alloc(&C->a, (size_t)(nr ? nr : 1) * sw * sizeof *prov);
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < nb; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->dst >= nr)
					continue;
				uint64_t *d = prov + (size_t)in->dst * sw;
				const struct type *dt = f->regs[in->dst].ty;
				int derives = in->op == IR_FIELD || in->op == IR_ELEM || in->op == IR_PAYLOAD ||
					      in->op == IR_MKSLICE || in->op == IR_COPY ||
					      (dt && (dt->kind == TY_REF || dt->kind == TY_OPAQUE));
				if (in->op == IR_ADDR && in->k < ns && !bit(d, in->k)) {
					setbit(d, in->k);
					changed = 1;
				}
				if (!derives || in->op == IR_LOAD)
					continue;
				for (uint32_t k = 0; k < in->n; k++) {
					if (in->a[k].kind != IRO_REG || in->a[k].reg >= nr)
						continue;
					const uint64_t *src = prov + (size_t)in->a[k].reg * sw;
					for (uint32_t w = 0; w < sw; w++)
						if (src[w] & ~d[w]) {
							d[w] |= src[w];
							changed = 1;
						}
				}
			}
	}
	/* Per block: touched (any access), gen (read before written whole)
	 * and kill (written whole); escapes go straight in. */
	uint64_t *fresh = arena_alloc(&C->a, (size_t)nb * sw * sizeof *fresh);
	uint64_t *acc = arena_alloc(&C->a, (size_t)nb * sw * sizeof *acc);
	uint64_t *gen = arena_alloc(&C->a, (size_t)nb * sw * sizeof *gen);
	uint64_t *kill = arena_alloc(&C->a, (size_t)nb * sw * sizeof *kill);
	for (uint32_t b = 0; b < nb; b++) {
		uint64_t *ab = acc + (size_t)b * sw, *gb = gen + (size_t)b * sw;
		uint64_t *kb = kill + (size_t)b * sw;
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			/* A fresh expression temporary (unlike a new address of a
			 * local) cannot carry bytes from a previous loop iteration.
			 * Its result may be assembled field by field after a select.
			 * Discard earlier touches as well as incoming liveness. An
			 * escaped address or owned value still forces the slot. */
			if (in->op == IR_ADDR && in->aux) {
				setbit(fresh + (size_t)b * sw, in->k);
				ab[in->k / 64] &= ~(UINT64_C(1) << (in->k % 64));
				setbit(kb, in->k);
			}
			uint32_t kk, ks = kills(M, in, &kk);
			for (uint32_t k = 0; k <= in->n; k++) {
				uint32_t r = k < in->n ? (in->a[k].kind == IRO_REG ? in->a[k].reg : IR_NONE)
						       : in->sret;
				if (r >= nr)
					continue;
				const uint64_t *src = prov + (size_t)r * sw;
				int esc = k < in->n && !plain_use(in, k);
				for (uint32_t w = 0; w < sw; w++) {
					ab[w] |= src[w];
					if (k != kk)
						gb[w] |= src[w] & ~kb[w];
					if (esc)
						for (uint32_t j = 0; j < 64 && w * 64 + j < ns; j++)
							if (src[w] >> j & 1)
								in_state[w * 64 + j] = 1;
				}
			}
			if (ks != IR_NONE) {
				setbit(ab, ks);
				if (!bit(gb, ks))
					setbit(kb, ks);
			}
		}
	}
	/* Touched before (forward) and live after (backward), may. */
	uint64_t *bo = arena_alloc(&C->a, (size_t)nb * sw * sizeof *bo);
	uint64_t *li = arena_alloc(&C->a, (size_t)nb * sw * sizeof *li);
	uint64_t *cur = arena_alloc(&C->a, sw * sizeof *cur);
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < nb; b++) {  /* forward: out = (in & ~fresh) | acc */
			uint64_t *o = bo + (size_t)b * sw;
			for (uint32_t w = 0; w < sw; w++)
				if ((o[w] | acc[(size_t)b * sw + w]) != o[w]) {
					o[w] |= acc[(size_t)b * sw + w];
					changed = 1;
				}
			const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
			for (uint32_t k = 0; k < t->nsucc; k++) {
				uint64_t *so = bo + (size_t)t->succ[k] * sw;
				const uint64_t *reset = fresh + (size_t)t->succ[k] * sw;
				for (uint32_t w = 0; w < sw; w++)
					if (o[w] & ~reset[w] & ~so[w]) {
						so[w] |= o[w] & ~reset[w];
						changed = 1;
					}
			}
		}
		for (uint32_t b = nb; b-- > 0;) {  /* backward: in = gen | (out & ~kill) */
			const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
			memset(cur, 0, sw * sizeof *cur);
			for (uint32_t k = 0; k < t->nsucc; k++)
				for (uint32_t w = 0; w < sw; w++)
					cur[w] |= li[(size_t)t->succ[k] * sw + w];
			uint64_t *x = li + (size_t)b * sw;
			for (uint32_t w = 0; w < sw; w++) {
				uint64_t v = gen[(size_t)b * sw + w] | (cur[w] & ~kill[(size_t)b * sw + w]);
				if (v != x[w]) {
					x[w] = v;
					changed = 1;
				}
			}
		}
	}
	for (uint32_t p = 0; p < M->npts; p++) {
		const struct ir_insn *t = M->pts[p].term;
		const uint64_t *o = bo + (size_t)M->pts[p].block * sw;
		for (uint32_t k = 0; k < t->nsucc; k++) {
			const uint64_t *x = li + (size_t)t->succ[k] * sw;
			for (uint32_t sl = 0; sl < ns; sl++)
				if (bit(o, sl) && bit(x, sl))
					in_state[sl] = 1;
		}
	}
}

static void on_owned(void *ctx, struct node *x, struct decl **d, int n)
{
	struct ctx *C = ctx;
	C->ow = grow(&C->a, C->ow, C->now, &C->capow, sizeof *C->ow);
	struct owned *o = &C->ow[C->now++];
	memset(o, 0, sizeof *o);
	o->sp = x->sp;
	struct node *in = x->a;
	while (in && in->kind == N_PAREN)
		in = in->a;
	if (in && in->kind == N_SPAWN && in->a)
		o->inner = in->a->sp;
	o->n = (uint32_t)n;
	o->d = arena_alloc(&C->a, (n ? (size_t)n : 1) * sizeof *o->d);
	memcpy(o->d, d, (size_t)n * sizeof *d);
}

static int same_span(span a, span b)
{
	return a.file == b.file && a.start == b.start && a.end == b.end;
}

static void add_field(struct ctx *C, struct mach *M, const char *name, struct type *t, int kind)
{
	M->fl = grow(&C->ir->a, M->fl, M->nfl, &M->capfl, sizeof *M->fl);
	struct ir_state_field *x = &M->fl[M->nfl++];
	memset(x, 0, sizeof *x);
	x->name = name;
	x->ty = t;
	x->kind = (uint8_t)kind;
}

static const char *local_name(struct ctx *C, const char *name, char pre, uint32_t n)
{
	return name ? name : pname(C, "%c%u", pre, n);
}

/* The param register that holds parameter declaration d, or IR_NONE. */
static uint32_t param_reg(const struct ir_func *f, const struct decl *d)
{
	if (!f->fn)
		return IR_NONE;
	uint32_t off = f->sret ? 1 : 0;
	for (uint32_t i = 0; i < f->fn->n && i + off < f->nparams; i++)
		if (f->fn->list[i]->decl == d)
			return i + off;
	return IR_NONE;
}

static uint32_t slot_of(const struct ir_func *f, const struct decl *d)
{
	for (uint32_t s = 0; s < f->nslots; s++)
		if (f->slots[s].decl == d)
			return s;
	return IR_NONE;
}

/* Everything about one machine that does not need the states of others:
 * its points, liveness, what it holds, and its fields up to the nested
 * states. Returns -1 after an error. */
static int analyse(struct ctx *C, struct mach *M)
{
	struct ir_func *f = M->f;
	split_waits(C, f);
	if (scan_fn(C, f, &M->S))
		return -1;
	uint32_t nb = f->nblocks, nr = f->nregs;
	M->nw = (nr + 63) / 64 ? (nr + 63) / 64 : 1;
	M->ptof = arena_alloc(&C->a, nb * sizeof *M->ptof);
	for (uint32_t b = 0; b < nb; b++) {
		M->ptof[b] = -1;
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		if (t->op != IR_AWAIT_POINT && t->op != IR_SELECT)
			continue;
		if (M->npts == ASYNC_MAX_POINTS) {
			err(C, f->sp, "async fn %s has more than ASYNC_MAX_POINTS (%d) suspension points",
			    f->name, ASYNC_MAX_POINTS);
			return -1;
		}
		if (t->op == IR_SELECT && !C->full && t->n > ASYNC_MAX_SELECT) {
			err(C, t->sp, "a select with %u arms; the micro executor polls at most "
			    "ASYNC_MAX_SELECT (%d) (the full executor, [std] exec = \"full\", takes up "
			    "to EXEC_MAX_SELECT (%d))", t->n, ASYNC_MAX_SELECT, EXEC_MAX_SELECT);
			return -1;
		}
		if (t->op == IR_SELECT && C->full && t->n > EXEC_MAX_SELECT) {
			err(C, t->sp, "a select with %u arms; the full executor polls at most "
			    "EXEC_MAX_SELECT (%d)", t->n, EXEC_MAX_SELECT);
			return -1;
		}
		M->ptof[b] = (int32_t)M->npts++;
	}
	M->pts = arena_alloc(&C->a, (M->npts ? M->npts : 1) * sizeof *M->pts);
	for (uint32_t b = 0; b < nb; b++) {
		if (M->ptof[b] < 0)
			continue;
		struct point *p = &M->pts[M->ptof[b]];
		p->block = b;
		p->term = &f->blocks[b].ins[f->blocks[b].n - 1];
		p->kind = p->term->op == IR_SELECT ? PT_SELECT : p->term->aux == 1 ? PT_WAIT : PT_AWAIT;
		if (p->kind == PT_WAIT)
			p->spawn = &f->blocks[p->term->succ[0]].ins[0];
	}
	liveness(C, M);
	find_remat(C, M);
	for (uint32_t i = 0; i < M->npts; i++) {
		struct point *p = &M->pts[i];
		p->live = arena_alloc(&C->a, M->nw * sizeof *p->live);
		for (uint32_t k = 0; k < p->term->nsucc; k++)
			for (uint32_t w = 0; w < M->nw; w++)
				p->live[w] |= M->livein[(size_t)p->term->succ[k] * M->nw + w];
		/* The nested futures live here, the awaited ones first. */
		p->cancels = arena_alloc(&C->a, (M->S.nfuts ? M->S.nfuts : 1) * sizeof *p->cancels);
		for (uint32_t k = 0; k < p->term->n; k++) {
			uint32_t r = p->term->a[k].reg;
			int32_t s = r < nr && is_fut(f->regs[r].ty) ? M->S.fut[r] : -1;
			int dup = 0;
			for (uint32_t j = 0; j < p->ncancels; j++)
				dup |= p->cancels[j] == s;
			if (s >= 0 && M->S.futs[s].kind == FS_NESTED && !dup)
				p->cancels[p->ncancels++] = s;
		}
		for (uint32_t s = 0; s < M->S.nfuts; s++) {
			int live = 0, dup = 0;
			for (uint32_t r = 0; r < nr && !live; r++)
				live = bit(p->live, r) && M->S.fut[r] == (int32_t)s;
			for (uint32_t j = 0; j < p->ncancels; j++)
				dup |= p->cancels[j] == (int32_t)s;
			if (live && !dup && M->S.futs[s].kind == FS_NESTED)
				p->cancels[p->ncancels++] = (int32_t)s;
		}
	}
	/* Owned affine values, from the type checker's analysis. */
	C->now = 0;
	if (f->fn)
		affine_suspensions(f->fn, on_owned, C);
	uint8_t *forced_slot = arena_alloc(&C->a, f->nslots ? f->nslots : 1);
	M->held_start = arena_alloc(&C->a, nr ? nr : 1);
	for (uint32_t i = 0; i < M->npts; i++) {
		struct point *p = &M->pts[i];
		for (uint32_t k = 0; k < C->now; k++) {
			const struct owned *o = &C->ow[k];
			if (!same_span(o->sp, p->term->sp) &&
			    !(p->kind == PT_WAIT && (same_span(o->inner, p->spawn->sp))))
				continue;
			p->owned = o->d;
			p->nowned = o->n;
			break;
		}
		for (uint32_t k = 0; k < p->nowned; k++) {
			uint32_t s = slot_of(f, p->owned[k]), r = param_reg(f, p->owned[k]);
			if (s != IR_NONE && type_is_affine(f->slots[s].ty))
				forced_slot[s] = 1;
			else if (r != IR_NONE && f->byval && f->byval[r] && type_is_affine(f->regs[r].ty->a))
				M->held_start[r] = 1;
		}
	}
	/* Affine parameters are owned at START. */
	for (uint32_t r = f->sret ? 1 : 0; r < f->nparams; r++) {
		const struct type *t = f->byval && f->byval[r] ? f->regs[r].ty->a : f->regs[r].ty;
		if (type_is_affine(t) || bit(M->livein, r))
			M->held_start[r] = 1;
	}
	uint8_t *in_state = arena_alloc(&C->a, f->nslots ? f->nslots : 1);
	find_slots(C, M, in_state);
	/* The fields: tag, result, parameters, registers, slots. */
	M->regfield = arena_alloc(&C->a, (nr ? nr : 1) * sizeof *M->regfield);
	M->slotfield = arena_alloc(&C->a, (f->nslots ? f->nslots : 1) * sizeof *M->slotfield);
	for (uint32_t r = 0; r < nr; r++)
		M->regfield[r] = -1;
	for (uint32_t s = 0; s < f->nslots; s++)
		M->slotfield[s] = -1;
	add_field(C, M, "tag", C->u8, IRSF_TAG);
	M->retfield = -1;
	if (!no_value(f->ret)) {
		M->retfield = (int32_t)M->nfl;
		add_field(C, M, "ret", f->ret, IRSF_RET);
	}
	for (uint32_t r = f->sret ? 1 : 0; r < f->nparams; r++) {
		int across = 0;
		for (uint32_t i = 0; i < M->npts && !across; i++)
			across = bit(M->pts[i].live, r);
		int byval = f->byval && f->byval[r];
		if (!M->held_start[r] && !(across && !byval))
			continue;
		M->regfield[r] = (int32_t)M->nfl;
		add_field(C, M, local_name(C, f->regs[r].name, 'r', r),
			  byval ? f->regs[r].ty->a : f->regs[r].ty, IRSF_PARAM);
	}
	for (uint32_t r = f->nparams; r < nr; r++) {
		if (is_fut(f->regs[r].ty) || (M->remat[r] != RM_NONE && M->remat[r] != RM_MANY))
			continue;
		int across = 0;
		for (uint32_t i = 0; i < M->npts && !across; i++)
			across = bit(M->pts[i].live, r);
		if (!across)
			continue;
		M->regfield[r] = (int32_t)M->nfl;
		add_field(C, M, local_name(C, f->regs[r].name, 'r', r), ht(C, f->regs[r].ty), IRSF_REG);
	}
	for (uint32_t s = 0; s < f->nslots; s++) {
		if (!in_state[s] && !forced_slot[s])
			continue;
		M->slotfield[s] = (int32_t)M->nfl;
		add_field(C, M, local_name(C, f->slots[s].name, 's', s), ht(C, f->slots[s].ty),
			  IRSF_SLOT);
	}
	return 0;
}

/* ---- 4. state structs ------------------------------------------------------ */

/* Field names unique within a state: a repeated one gets ".N". */
static void unique_names(struct ctx *C, struct mach *M)
{
	for (uint32_t i = 1; i < M->nfl; i++) {
		int dup = 0;
		for (uint32_t j = 0; j < M->nfl && !dup; j++)
			dup = j != i && !strcmp(M->fl[i].name, M->fl[j].name);
		if (dup)
			M->fl[i].name = pname(C, "%s.%u", M->fl[i].name, i);
	}
}

static uint32_t closes_at(const struct mach *M, int32_t p, int32_t *out);

static void setbits(uint64_t *d, const uint64_t *s, uint32_t w)
{
	for (uint32_t i = 0; i < w; i++)
		d[i] |= s[i];
}

/* The fields one instruction of M touches in memory (acc) and writes
 * whole (kill), by the fields each register may point into (prov), and
 * the fields whose address escapes there (esc). */
static void touch(const struct mach *M, const struct ir_insn *in, const uint64_t *prov,
		  uint32_t fw, uint64_t *acc, uint64_t *kill, uint64_t *esc)
{
	const struct ir_func *f = M->f;
	memset(acc, 0, fw * sizeof *acc);
	memset(kill, 0, fw * sizeof *kill);
	for (uint32_t k = 0; k <= in->n; k++) {
		uint32_t r = k < in->n ? (in->a[k].kind == IRO_REG ? in->a[k].reg : IR_NONE) : in->sret;
		if (r >= f->nregs)
			continue;
		setbits(acc, prov + (size_t)r * fw, fw);
		if (k < in->n && !plain_use(in, k))
			setbits(esc, prov + (size_t)r * fw, fw);
		int32_t fs = M->S.fut[r];
		if (fs >= 0 && M->S.futs[fs].field >= 0)
			setbit(acc, (uint32_t)M->S.futs[fs].field);
	}
	if (in->op == IR_FUTURE && in->dst < f->nregs && M->S.fut[in->dst] >= 0)
		setbit(kill, (uint32_t)M->S.futs[M->S.fut[in->dst]].field);
	if (in->op == IR_INTRINSIC && in->aux == IRI_WAIT && in->dst < f->nregs) {
		const struct fsrc *s = &M->S.futs[M->S.fut[in->dst]];
		if (s->field >= 0 && s->field != M->regfield[s->flagreg])
			setbit(kill, (uint32_t)s->field);
	}
	if (in->op == IR_RET && M->retfield >= 0 && !f->sret) {  /* the result, stored whole */
		setbit(acc, (uint32_t)M->retfield);
		setbit(kill, (uint32_t)M->retfield);
	}
	uint32_t kk, ks = kills(M, in, &kk);
	if (ks != IR_NONE && M->slotfield[ks] >= 0)
		setbit(kill, (uint32_t)M->slotfield[ks]);
}

static void interfere_all(uint64_t *intf, uint32_t fw, const uint64_t *set, uint32_t nf)
{
	for (uint32_t i = 0; i < nf; i++)
		if (bit(set, i))
			setbits(intf + (size_t)i * fw, set, fw);
}

/* The offset of each field (§2): two fields share bytes only when they
 * never hold a value at the same time. Fields held in memory while the
 * poll function runs (slots, aggregate parameters, the result, nested
 * states, flags) get a liveness of their own, per instruction: an
 * instruction that touches a field interferes it with every field live
 * after it and with every other field it touches. Every field held across
 * a point (registers and scalar parameters too) interferes with every
 * other one held there; at START, the parameters the caller writes and
 * what is live on entry. A field whose address escapes interferes with
 * all. The tag is alone at offset 0; the others are placed first fit, in
 * field order. */
static void overlap(struct ctx *C, struct mach *M, struct type **ft, uint32_t *offs)
{
	struct ir_func *f = M->f;
	uint32_t nf = M->nfl, fw = (nf + 63) / 64, nb = f->nblocks, nr = f->nregs;
	uint64_t *intf = arena_alloc(&C->a, (size_t)nf * fw * sizeof *intf);
	uint64_t *prov = arena_alloc(&C->a, (size_t)(nr ? nr : 1) * fw * sizeof *prov);
	uint64_t *livein = arena_alloc(&C->a, (size_t)nb * fw * sizeof *livein);
	uint64_t *cur = arena_alloc(&C->a, fw * sizeof *cur), *esc = arena_alloc(&C->a, fw * 8);
	uint64_t *acc = arena_alloc(&C->a, fw * 8), *kill = arena_alloc(&C->a, fw * 8);
	uint64_t *set = arena_alloc(&C->a, fw * 8), *all = arena_alloc(&C->a, fw * 8);
	int32_t *flds = arena_alloc(&C->a, (ASYNC_MAX_FIELDS + IR_MAX_ARGS) * sizeof *flds);
	/* Which fields each register may point into. */
	for (uint32_t r = 0; r < f->nparams; r++) {
		if (M->remat[r] == RM_BYVAL && M->regfield[r] >= 0)
			setbit(prov + (size_t)r * fw, (uint32_t)M->regfield[r]);
		if (M->remat[r] == RM_SRET && M->retfield >= 0)
			setbit(prov + (size_t)r * fw, (uint32_t)M->retfield);
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < nb; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->dst >= nr)
					continue;
				uint64_t *d = prov + (size_t)in->dst * fw;
				const struct type *dt = f->regs[in->dst].ty;
				if (in->op == IR_ADDR && M->slotfield[in->k] >= 0 &&
				    !bit(d, (uint32_t)M->slotfield[in->k])) {
					setbit(d, (uint32_t)M->slotfield[in->k]);
					changed = 1;
				}
				int derives = in->op == IR_FIELD || in->op == IR_ELEM || in->op == IR_PAYLOAD ||
					      in->op == IR_MKSLICE || in->op == IR_COPY ||
					      (dt && (dt->kind == TY_REF || dt->kind == TY_OPAQUE));
				if (!derives || in->op == IR_LOAD)
					continue;
				for (uint32_t k = 0; k < in->n; k++) {
					if (in->a[k].kind != IRO_REG || in->a[k].reg >= nr)
						continue;
					const uint64_t *src = prov + (size_t)in->a[k].reg * fw;
					for (uint32_t w = 0; w < fw; w++)
						if (src[w] & ~d[w]) {
							d[w] |= src[w];
							changed = 1;
						}
				}
			}
	}
	/* Liveness in memory: a field is live where it may be touched later
	 * before it is written whole; a point touches what its cancel glue
	 * closes. */
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = nb; b-- > 0;) {
			const struct ir_block *bb = &f->blocks[b];
			const struct ir_insn *t = &bb->ins[bb->n - 1];
			memset(cur, 0, fw * sizeof *cur);
			for (uint32_t k = 0; k < t->nsucc; k++)
				setbits(cur, livein + (size_t)t->succ[k] * fw, fw);
			for (uint32_t i = bb->n; i-- > 0;) {
				touch(M, &bb->ins[i], prov, fw, acc, kill, esc);
				if (i == bb->n - 1 && M->ptof[b] >= 0) {
					uint32_t n = closes_at(M, M->ptof[b], flds);
					for (uint32_t k = 0; k < n; k++)
						setbit(acc, (uint32_t)flds[k]);
				}
				for (uint32_t w = 0; w < fw; w++)
					cur[w] = (cur[w] & ~kill[w]) | (acc[w] & ~kill[w]);
			}
			uint64_t *li = livein + (size_t)b * fw;
			if (memcmp(li, cur, fw * sizeof *cur)) {
				memcpy(li, cur, fw * sizeof *cur);
				changed = 1;
			}
		}
	}
	/* Interference: per instruction, per point, at START, escapes. */
	for (uint32_t b = 0; b < nb; b++) {
		const struct ir_block *bb = &f->blocks[b];
		const struct ir_insn *t = &bb->ins[bb->n - 1];
		memset(cur, 0, fw * sizeof *cur);
		for (uint32_t k = 0; k < t->nsucc; k++)
			setbits(cur, livein + (size_t)t->succ[k] * fw, fw);
		int32_t p = M->ptof[b];
		if (p >= 0) {
			memcpy(set, cur, fw * sizeof *set);
			touch(M, t, prov, fw, acc, kill, esc);
			setbits(set, acc, fw);
			uint32_t n = closes_at(M, p, flds);
			for (uint32_t k = 0; k < n; k++)
				setbit(set, (uint32_t)flds[k]);
			for (uint32_t r = 0; r < nr; r++)
				if (bit(M->pts[p].live, r) && M->regfield[r] >= 0)
					setbit(set, (uint32_t)M->regfield[r]);
			interfere_all(intf, fw, set, nf);
		}
		for (uint32_t i = bb->n; i-- > 0;) {
			touch(M, &bb->ins[i], prov, fw, acc, kill, esc);
			for (uint32_t w = 0; w < fw; w++)
				set[w] = acc[w] | kill[w];
			for (uint32_t x = 0; x < nf; x++)
				if (bit(set, x)) {
					setbits(intf + (size_t)x * fw, cur, fw);
					setbits(intf + (size_t)x * fw, set, fw);
				}
			for (uint32_t w = 0; w < fw; w++)
				cur[w] = (cur[w] & ~kill[w]) | (acc[w] & ~kill[w]);
		}
	}
	memcpy(set, livein, fw * sizeof *set);
	for (uint32_t r = 0; r < f->nparams; r++)
		if (M->regfield[r] >= 0 && M->held_start[r])
			setbit(set, (uint32_t)M->regfield[r]);
	interfere_all(intf, fw, set, nf);
	memset(all, 0xff, fw * sizeof *all);
	for (uint32_t x = 0; x < nf; x++)
		if (bit(esc, x)) {
			setbits(intf + (size_t)x * fw, all, fw);
			for (uint32_t y = 0; y < nf; y++)
				setbit(intf + (size_t)y * fw, x);
		}
	/* First fit, in field order, after the tag. */
	offs[0] = 0;
	for (uint32_t i = 1; i < nf; i++) {
		type_layout(ft[i]);
		/* on a 32- or 64-bit target a field keeps its alignment (docs/thumb.md §2) */
		uint32_t al = TARGET_PTR_SIZE >= 4 && ft[i]->align > 1 ? ft[i]->align : 1;
		uint32_t off = al, sz = ft[i]->size;
		for (int moved = 1; moved;) {
			moved = 0;
			for (uint32_t j = 1; j < i && sz; j++) {
				uint32_t sj = ft[j]->size;
				if (!sj || !bit(intf + (size_t)i * fw, j))
					continue;
				if (off < offs[j] + sj && offs[j] < off + sz) {
					off = (offs[j] + sj + al - 1) / al * al;
					moved = 1;
				}
			}
		}
		offs[i] = off;
	}
}

/* The nested fields and the state type of M, whose nested machines are
 * done. */
static int finish_state(struct ctx *C, struct mach *M)
{
	struct ir_func *f = M->f;
	for (uint32_t k = 0; k < M->S.nfuts; k++) {
		struct fsrc *s = &M->S.futs[k];
		if (s->kind == FS_NESTED) {
			if (s->g->depth + 1 > M->depth)
				M->depth = s->g->depth + 1;
			s->field = (int32_t)M->nfl;
			add_field(C, M, pname(C, "fut%u", k), s->g->st->ty, IRSF_NESTED);
			M->fl[M->nfl - 1].nested = s->g->st;
		} else if (s->kind == FS_PEND) {
			s->field = -1;          /* pending() holds nothing */
		} else if (M->remat[s->flagreg] == RM_GLOBAL) {
			s->flagglob = M->rematg[s->flagreg];
		} else if (s->flagreg < f->nparams && !M->pdef[s->flagreg] &&
			   M->regfield[s->flagreg] >= 0 && M->held_start[s->flagreg]) {
			s->field = M->regfield[s->flagreg];  /* the parameter's own field */
		} else {
			s->field = (int32_t)M->nfl;
			add_field(C, M, pname(C, "flag%u", k), f->regs[s->flagreg].ty, IRSF_FLAG);
		}
	}
	if (M->depth >= ASYNC_MAX_NEST) {
		err(C, f->sp, "async states nest deeper than ASYNC_MAX_NEST (%d) levels",
		    ASYNC_MAX_NEST);
		return -1;
	}
	if (M->nfl > ASYNC_MAX_FIELDS) {
		err(C, f->sp, "the state of async fn %s needs more than ASYNC_MAX_FIELDS (%d) fields",
		    f->name, ASYNC_MAX_FIELDS);
		return -1;
	}
	unique_names(C, M);
	struct type **ft = arena_alloc(&C->a, M->nfl * sizeof *ft);
	for (uint32_t i = 0; i < M->nfl; i++)
		ft[i] = M->fl[i].ty;
	uint32_t offs[ASYNC_MAX_FIELDS];
	struct type *got[ASYNC_MAX_FIELDS];
	for (uint32_t i = 0; i < M->nfl; i++)
		if (type_layout(ft[i]) != 0 || ft[i]->varsize) {
			err(C, f->sp, "the state of async fn %s has no fixed size %s", f->name,
			    unsupported);
			return -1;
		}
	overlap(C, M, ft, offs);
	struct type key = {.kind = TY_TUPLE, .list = ft, .n = M->nfl, .offs = offs,
			   .name = intern_cstr(&C->ir->p->names, pname(C, "%s.state", f->name))};
	struct type *t = type_intern(&key);
	if (type_layout(t) != 0 || t->varsize) {
		err(C, f->sp, "the state of async fn %s has no fixed size %s", f->name, unsupported);
		return -1;
	}
	type_fields(t, got, offs, ASYNC_MAX_FIELDS);
	for (uint32_t i = 0; i < M->nfl; i++)
		M->fl[i].off = offs[i];
	struct ir_state *st = arena_alloc(&C->ir->a, sizeof *st);
	st->name = f->name;
	st->ty = t;
	st->size = t->size;
	st->f = M->fl;
	st->nf = M->nfl;
	st->npoints = M->npts;
	M->st = st;
	return 0;
}

/* The states, callees first: a depth-first walk over the nesting edges
 * with an explicit stack. A machine met again while on the stack closes
 * a cycle. */
static int states(struct ctx *C)
{
	struct frame {
		struct mach *m;
		uint32_t next;
	} *stack = arena_alloc(&C->a, (C->nm ? C->nm : 1) * sizeof *stack);
	for (uint32_t i = 0; i < C->nm; i++) {
		if (C->m[i]->mark || C->m[i]->bad)
			continue;
		uint32_t sp = 0;
		stack[sp++] = (struct frame){C->m[i], 0};
		C->m[i]->mark = 1;
		while (sp) {
			struct frame *fr = &stack[sp - 1];
			struct mach *M = fr->m;
			if (fr->next < M->S.nfuts) {
				struct fsrc *s = &M->S.futs[fr->next++];
				if (s->kind != FS_NESTED)
					continue;
				struct mach *g = s->g;
				if (g->bad) {
					M->bad = 1;
				} else if (g->mark == 1) {
					if (g == M)
						err(C, s->in->sp, "async fn %s awaits itself; a recursive async fn "
						    "has no finite state", g->f->name);
					else
						err(C, s->in->sp, "async fn %s awaits itself (through %s); a "
						    "recursive async fn has no finite state", g->f->name,
						    M->f->name);
					return -1;
				} else if (g->mark == 0) {
					g->mark = 1;
					stack[sp++] = (struct frame){g, 0};
				}
				continue;
			}
			M->mark = 2;
			sp--;
			for (uint32_t k = 0; k < M->S.nfuts; k++)
				if (M->S.futs[k].kind == FS_NESTED && M->S.futs[k].g->bad)
					M->bad = 1;
			if (!M->bad && finish_state(C, M))
				return -1;
		}
	}
	return 0;
}

/* ---- 5. tasks and spawn sites ---------------------------------------------- */

/* Does block b of f lie on a cycle? */
static int on_cycle(struct ctx *C, const struct ir_func *f, uint32_t b)
{
	uint8_t *seen = arena_alloc(&C->a, f->nblocks);
	uint32_t *stack = arena_alloc(&C->a, f->nblocks * sizeof *stack), sp = 0;
	const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
	for (uint32_t k = 0; k < t->nsucc; k++)
		if (!seen[t->succ[k]]) {
			seen[t->succ[k]] = 1;
			stack[sp++] = t->succ[k];
		}
	while (sp) {
		uint32_t x = stack[--sp];
		if (x == b)
			return 1;
		const struct ir_insn *u = &f->blocks[x].ins[f->blocks[x].n - 1];
		for (uint32_t k = 0; k < u->nsucc; k++)
			if (!seen[u->succ[k]]) {
				seen[u->succ[k]] = 1;
				stack[sp++] = u->succ[k];
			}
	}
	return 0;
}

static struct task *task_of(struct ctx *C, struct mach *M)
{
	if (M->task)
		return M->task;
	struct task *T = arena_alloc(&C->a, sizeof *T);
	T->m = M;
	M->task = T;
	return T;
}

/* The full executor's statics (docs/exec.md §14.2), sized from the
 * program: the ready mask, an Atomic as wide as the wakers need (u8 up
 * to 8, u16 up to 16, else u32), and the timer queue, one entry per
 * waker (a waker has at most one deadline queued): @exec.tq_when the
 * deadlines in ticks, @exec.tq_who their wakers, kept sorted by deadline. */
/* The ready mask of an executor whose highest waker is bit w - 1: an
 * Atomic as wide as that needs. */
static struct ir_static *ready_mask(struct ctx *C, const char *name, uint32_t w)
{
	struct ir_program *ir = C->ir;
	int bits = w <= 8 ? 8 : w <= 16 ? 16 : 32;
	struct type *mt = t_int(C, bits == 8 ? "u8" : bits == 16 ? "u16" : "u32", bits);
	struct type *args[1] = {mt};
	struct type ak = {.kind = TY_OPAQUE, .name = intern_cstr(&ir->p->names, "Atomic"),
			  .list = args, .n = 1};
	struct ir_static *s = ir_static_new(ir, name, type_intern(&ak), IRS_RAM);
	s->var = 1;
	return s;
}

/* Bits 0 .. w - 1 of m: how many the highest set bit needs. */
static uint32_t width_of(uint32_t m)
{
	uint32_t w = 0;
	while (w < 32 && (m >> w))
		w++;
	return w;
}

static int full_statics(struct ctx *C)
{
	struct ir_program *ir = C->ir;
	uint32_t w = C->nwakers;
	static const char *const names[] = {"exec.ready", "exec.tq_when", "exec.tq_who",
					    "exec.ready.high", "exec.ready.mid"};
	for (int k = 0; k < (C->prio ? 5 : 3); k++)
		if (name_taken(C, names[k], (span){0, 0, 0}))
			return -1;
	/* Thread mode's mask, @exec.ready, as wide as its wakers need; each
	 * priority executor's (docs/exec.md §15) as wide as its highest. */
	C->rdy = ready_mask(C, names[0], C->prio ? width_of(C->inst[0].mask) : w);
	C->inst[0].rdy = C->rdy;
	for (int e = 1; C->prio && e < EXEC_MAX_LEVELS; e++)
		if (C->inst[e].mask)
			C->inst[e].rdy = ready_mask(C, names[2 + e], width_of(C->inst[e].mask));
	struct type wk = {.kind = TY_ARRAY, .a = C->u32, .sub = ARR_FIXED, .len = w ? w : 1};
	C->tqwhen = ir_static_new(ir, names[1], type_intern(&wk), IRS_RAM);
	struct type ok = {.kind = TY_ARRAY, .a = C->u8, .sub = ARR_FIXED, .len = w ? w : 1};
	C->tqwho = ir_static_new(ir, names[2], type_intern(&ok), IRS_RAM);
	C->tqwhen->var = C->tqwho->var = 1;
	for (uint32_t t = 0; ir->p->host_mf && t < C->ntasks && !C->curinst; t++) {
		if (!C->tasks[t]->dyn || C->tasks[t]->main)
			continue;
		if (name_taken(C, "exec.instance", (span){0, 0, 0}))
			return -1;
		C->curinst = ir_static_new(ir, "exec.instance", C->usize, IRS_RAM);
		C->curinst->var = 1;
	}
	return 0;
}

/* s is one of the program's statics again (a pass before this one may
 * have dropped it, nothing referring to it yet). */
static void keep_static(struct ir_program *ir, struct ir_static *s)
{
	for (uint32_t i = 0; i < ir->nstatics; i++)
		if (ir->statics[i] == s)
			return;
	ir->statics = grow(&ir->a, ir->statics, ir->nstatics, &ir->capstatics, sizeof *ir->statics);
	ir->statics[ir->nstatics++] = s;
}

/* A #[pool(dynamic, stack = …)] task (docs/stacks.md §11.1): its instances
 * are drawn from its pinned data stack, as many as the stack holds (at
 * most 255 on a part, a handle being a byte; 65535 on a host, where it is
 * a u16), each its state rounded up to the
 * part's word; a spawn takes a free one below the stack's top or moves
 * the top up by one, and the executor polls every one below the top. */
static int dyn_task(struct ctx *C, struct task *T)
{
	struct ir_program *ir = C->ir;
	struct ir_func *g = T->m->f;
	uint32_t k = T->dyn - 1;
	span at = T->nsites ? T->sites[0].in->sp : g->sp;
	if (!C->full) {
		err(C, at, "#[pool(dynamic, stack = …)] on async fn %s needs the full executor, "
		    "[std] exec = \"full\" in gyr.toml: the micro executor has no dynamic pools",
		    g->name);
		return -1;
	}
	if (type_is_affine(g->ret)) {
		err(C, at, "spawning async fn %s, whose result has affine type %s, %s", g->name,
		    tstr(g->ret), unsupported);
		return -1;
	}
	if (k >= ir->nds || !ir->ds_region || !ir->ds_top[k]) {
		err(C, g->sp, "the pinned data stack of async fn %s was not made", g->name);
		return -1;
	}
	keep_static(ir, ir->ds_region);
	keep_static(ir, ir->ds_top[k]);
	uint32_t a = TARGET_USIZE_BITS / 8;
	T->isize = (T->m->st->size + a - 1) / a * a;
	uint64_t cap = ir->ds_share[k] / T->isize;
	if (!cap) {
		err(C, g->sp, "the pinned stack of async fn %s's pool holds %" PRIu64 " bytes, less than "
		    "one instance (%u bytes)", g->name, ir->ds_share[k], T->isize);
		return -1;
	}
	uint32_t most = C->hidx == C->u8 ? 255 : 65535;
	T->slots = cap > most ? most : (uint32_t)cap;
	return 0;
}

static int tasks(struct ctx *C, struct ir_func **funcs, uint32_t nfuncs)
{
	struct ir_program *ir = C->ir;
	C->siteslot = arena_alloc(&C->a, (ir->nsites ? ir->nsites : 1) * sizeof *C->siteslot);
	for (uint32_t i = 0; i < C->nm; i++)
		if ((C->m[i]->f->flags & IRF_MAIN) && !C->m[i]->bad)
			task_of(C, C->m[i])->main = 1;
	for (uint32_t i = 0; i < nfuncs; i++) {
		struct ir_func *f = funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t j = 0; j < f->blocks[b].n; j++) {
				const struct ir_insn *in = &f->blocks[b].ins[j];
				struct mach *g = in->op == IR_SPAWN ? mach_of(C, in->callee) : NULL;
				if (!g || g->bad)
					continue;
				struct task *T = task_of(C, g);
				T->sites = grow(&C->a, T->sites, T->nsites, &T->capsites, sizeof *T->sites);
				T->sites[T->nsites++] = (struct site){in, f, on_cycle(C, f, b)};
			}
	}
	/* The table: main first, then in program order. */
	C->tasks = arena_alloc(&C->a, (C->nm ? C->nm : 1) * sizeof *C->tasks);
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t i = 0; i < C->nm; i++) {
			struct task *T = C->m[i]->task;
			if (T && T->main == !pass)
				C->tasks[C->ntasks++] = T;
		}
	/* The dynamic pools last: their wakers follow the static slots'. */
	{
		uint32_t n = 0;
		struct task **dyn = arena_alloc(&C->a, (C->ntasks ? C->ntasks : 1) * sizeof *dyn);
		uint32_t nd = 0;
		for (uint32_t t = 0; t < C->ntasks; t++) {
			struct task *T = C->tasks[t];
			T->dyn = T->m->f->dynstack;
			if (T->dyn && !T->main)
				dyn[nd++] = T;
			else
				C->tasks[n++] = T;
		}
		memcpy(C->tasks + n, dyn, nd * sizeof *dyn);
	}
	int bad = 0;
	for (uint32_t t = 0; t < C->ntasks; t++) {
		struct task *T = C->tasks[t];
		struct ir_func *g = T->m->f;
		uint32_t pool = g->pool;
		if (T->dyn && !T->main) {
			if (dyn_task(C, T) != 0)
				bad = 1;
			for (uint32_t s = 0; s < T->nsites; s++)
				C->siteslot[T->sites[s].in->k] = -1;
			continue;
		}
		T->first = C->nslots;
		T->slots = T->main ? 1 : 0;
		for (uint32_t s = 0; s < T->nsites; s++) {
			const struct site *x = &T->sites[s];
			if (type_is_affine(g->ret)) {
				err(C, x->in->sp, "spawning async fn %s, whose result has affine type %s, %s",
				    g->name, tstr(g->ret), unsupported);
				bad = 1;
			} else if (pool && s >= pool) {
				err(C, x->in->sp, "async fn %s has %u spawn sites but #[pool(%u)] reserves "
				    "only %u %s; raise N in #[pool(N)]", g->name, T->nsites, pool, pool,
				    plural(pool, "slot", "slots"));
				bad = 1;
			} else if (!pool && x->loop) {
				err(C, x->in->sp, "the spawn of %s is inside a loop, so it needs more than "
				    "one slot; add #[pool(N)] to async fn %s to reserve N slots", g->name,
				    g->name);
				bad = 1;
			}
			C->siteslot[x->in->k] = pool ? -1 : (int32_t)T->slots;
			if (!pool)
				T->slots++;
		}
		if (pool)
			T->slots = pool + (T->main ? 1 : 0);
		if (!bad && C->full && C->nslots + T->slots > EXEC_MAX_WAKERS) {
			span at = T->nsites ? T->sites[0].in->sp : g->sp;
			err(C, at, "the program needs %u task slots, more than the full executor's "
			    "EXEC_MAX_WAKERS (%d) ready bits; a #[pool(dynamic, stack = ...)] takes "
			    "one for all its instances", C->nslots + T->slots, EXEC_MAX_WAKERS);
			bad = 1;
		}
		if (!bad && !C->full && C->nslots + T->slots > ASYNC_MAX_TASKS) {
			span at = T->nsites ? T->sites[0].in->sp : g->sp;
			err(C, at, "the program needs %u task slots, more than the micro executor's "
			    "ASYNC_MAX_TASKS (%d)", C->nslots + T->slots, ASYNC_MAX_TASKS);
			bad = 1;
		}
		C->nslots += T->slots;
	}
	if (bad)
		return -1;
	/* Each dynamic pool's waker, after the static slots (§6, docs/exec.md
	 * §14.3). */
	uint32_t w = C->nslots;
	for (uint32_t t = 0; t < C->ntasks; t++)
		if (C->tasks[t]->dyn && !C->tasks[t]->main)
			C->tasks[t]->first = w++;
	C->nwakers = w;
	/* Each executor's wakers (docs/exec.md §15): a task's slots, or its
	 * dynamic pool's one waker, on the executor of its async fn. */
	for (uint32_t t = 0; t < C->ntasks; t++) {
		struct task *T = C->tasks[t];
		uint32_t e = C->prio && !T->main ? T->m->f->exec : 0;
		uint32_t n = T->dyn && !T->main ? 1 : T->slots;
		for (uint32_t k = 0; k < n && e < EXEC_MAX_LEVELS && T->first + k < 32; k++)
			C->inst[e].mask |= UINT32_C(1) << (T->first + k);
	}
	if (C->full && w > EXEC_MAX_WAKERS) {
		err(C, C->tasks[C->ntasks - 1]->m->f->sp, "the program needs %u wakers, more than the "
		    "full executor's EXEC_MAX_WAKERS (%d)", w, EXEC_MAX_WAKERS);
		return -1;
	}
	for (uint32_t t = 0; t < C->ntasks; t++) {
		struct task *T = C->tasks[t];
		if (T->dyn && !T->main)
			continue;
		struct type key = {.kind = TY_ARRAY, .a = T->m->st->ty, .sub = ARR_FIXED,
				   .len = T->slots};
		const char *name = pname(C, "%s.slots", T->m->f->name);
		if (name_taken(C, name, T->m->f->sp))
			return -1;
		T->st = ir_static_new(ir, name, type_intern(&key), IRS_RAM);
		T->st->var = 1;
		T->st->sp = T->m->f->sp;
	}
	return C->full ? full_statics(C) : 0;
}

/* The function NAME of module MOD, lowered, or NULL. */
static struct ir_func *mod_hook(struct ctx *C, const char *mod, const char *name)
{
	struct program *p = C->ir->p;
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strcmp(p->mods[i]->name, mod) != 0)
			continue;
		struct decl *d = symtab_get(&p->mods[i]->items, intern_cstr(&p->names, name));
		if (!d || d->kind != DK_FN || !d->node || !ir_lowered_alone(d->node))
			return NULL;
		struct ir_func *fn = ir_lower_entry(C->ir, d);
		if (fn && ir_lower_body(C->ir, fn) != 0)
			fn = NULL;
		return fn;
	}
	return NULL;
}

/* The function NAME of module exec.event, lowered, or NULL. */
static struct ir_func *exec_hook(struct ctx *C, const char *name)
{
	return mod_hook(C, "exec.event", name);
}

/* Does machine g suspend on exec.event.pending(), itself or in a machine
 * it nests: is it a wait on the executor's events (timer.after,
 * pin.edge)? */
static int reaches_pending(const struct mach *g, uint32_t depth)
{
	if (!g || depth > ASYNC_MAX_NEST)
		return 0;
	for (uint32_t k = 0; k < g->S.nfuts; k++)
		if (g->S.futs[k].kind == FS_PEND ||
		    (g->S.futs[k].kind == FS_NESTED && reaches_pending(g->S.futs[k].g, depth + 1)))
			return 1;
	return 0;
}

/* The block instructions of the program on waits of the executor's
 * events (docs/exec.md §3.3). doc.pdf: ".block() is allowed only outside
 * an executor": with the micro executor such a block is an error (it
 * would spin inside a poll, and the executor's round is what latches the
 * events); without it, the hooks the loop calls are found and lowered.
 * Returns -1 after an error. */
static int block_hooks(struct ctx *C, struct ir_func **funcs, uint32_t nfuncs,
		       struct fscan *scans)
{
	struct ir_program *ir = C->ir;
	int any = 0;
	span first = {0, 0, 0};
	for (uint32_t i = 0; i < nfuncs; i++)
		for (uint32_t b = 0; scans[i].fut && b < funcs[i]->nblocks; b++)
			for (uint32_t k = 0; k < funcs[i]->blocks[b].n; k++) {
				const struct ir_insn *in = &funcs[i]->blocks[b].ins[k];
				if (in->op != IR_INTRINSIC || in->aux != IRI_BLOCK ||
				    in->a[0].kind != IRO_REG || scans[i].fut[in->a[0].reg] < 0)
					continue;
				const struct fsrc *f = &scans[i].futs[scans[i].fut[in->a[0].reg]];
				if (f->kind != FS_NESTED || !reaches_pending(f->g, 0))
					continue;
				if (C->executor)
					err(C, in->sp, ".block() on %s, a wait on the micro executor's events, "
					    "is allowed only outside an executor, and this program runs async "
					    "fn main on it; await it instead", f->g->f->name);
				if (!any)
					first = in->sp;
				any = 1;
			}
	if (C->errors)
		return -1;
	if (!any)
		return 0;
	if (ir->core) {
		/* A core block's program has no executor and no tick (docs/cores.md
		 * §5): a wait there re-tests its condition at each turn, which a
		 * wait on the executor's events (time, a pin's edge) never sees. */
		int events = 0;
		for (uint32_t i = 0; i < ir->nstatics; i++)
			events |= !strcmp(ir->statics[i]->name, "exec.event.round");
		for (uint32_t i = 0; i < ir->nfuncs; i++)
			if (events || !strcmp(ir->funcs[i]->name, "exec.event.ticked") ||
			    !strcmp(ir->funcs[i]->name, "exec.event.changed")) {
				err(C, first, ".block() on a wait for the executor's events (time, a pin's "
				    "edge) never ends on core %u, which runs no executor and no tick: "
				    "poll the hardware there (docs/concept.md)", ir->core);
				return -1;
			}
		return 0;
	}
	C->spin = exec_hook(C, "spin");
	/* The tick, when the program binds hal.timer.tick's handler: what
	 * the executor's set-up does, docs/exec.md §4. */
	for (uint32_t v = 0; v < ir->nvectors && !C->tick; v++)
		if (ir->vectors[v].fn && !strncmp(ir->vectors[v].fn->name, "hal.timer.tick.", 15) &&
		    ir->p->manifest) {
			C->tick = mod_hook(C, ir->p->manifest->mod->name, "tick_start");
			if (!C->tick)
				err(C, first, ".block() on a wait for time needs the tick started, and "
				    "the manifest of %s has no fn tick_start()", ir->p->manifest->name);
		}
	return C->errors ? -1 : 0;
}

/* Tasks the executor starts without a store (§6): a task with one slot,
 * no parameter and a result of type never, spawned only by one spawn of
 * async fn main (which nothing spawns) that every path of main's first
 * poll passes before any suspension or return, in a program with no
 * cancel, and polled by nothing but the executor. Main is slot 0 and polled
 * first in the first round, where every slot is ready, so such a task's
 * slot is polled right after the spawn: its poll treats IDLE as START, as
 * main's does, and the spawn stores nothing. */
static void auto_starts(struct ctx *C, struct ir_func **funcs, uint32_t nfuncs,
			struct fscan *scans)
{
	if (!C->ready)
		return;
	for (uint32_t i = 0; i < nfuncs; i++)
		for (uint32_t b = 0; b < funcs[i]->nblocks; b++)
			for (uint32_t k = 0; k < funcs[i]->blocks[b].n; k++)
				if (funcs[i]->blocks[b].ins[k].op == IR_CANCEL)
					return;
	for (uint32_t t = 0; t < C->ntasks; t++) {
		struct task *T = C->tasks[t];
		const struct ir_func *g = T->m->f;
		if (T->main || T->slots != 1 || T->nsites != 1 || g->pool || g->nparams ||
		    !g->ret || g->ret->kind != TY_NEVER)
			continue;
		const struct site *x = &T->sites[0];
		struct mach *M = mach_of(C, x->f);
		if (!M || !M->task || !M->task->main || M->task->nsites || x->in->aux)
			continue;
		int nested = 0;
		for (uint32_t j = 0; j < nfuncs && !nested; j++)
			for (uint32_t k = 0; k < scans[j].nfuts && !nested; k++)
				nested = scans[j].futs[k].kind == FS_NESTED && scans[j].futs[k].g == T->m;
		if (nested)
			continue;
		/* The spawn's block, and whether a point or a return can be reached
		 * from main's entry without passing it. */
		const struct ir_func *f = x->f;
		uint32_t sb = UINT32_MAX;
		for (uint32_t b = 0; b < f->nblocks && sb == UINT32_MAX; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++)
				if (&f->blocks[b].ins[k] == x->in)
					sb = b;
		if (sb == UINT32_MAX)
			continue;
		uint8_t *seen = arena_alloc(&C->a, f->nblocks);
		uint32_t *q = arena_alloc(&C->a, f->nblocks * sizeof *q);
		uint32_t head = 0, tail = 0;
		int escapes = 0;
		if (sb != 0) {
			q[tail++] = 0;
			seen[0] = 1;
		}
		while (head < tail && !escapes) {
			const struct ir_block *bb = &f->blocks[q[head++]];
			const struct ir_insn *tm = &bb->ins[bb->n - 1];
			if (tm->op == IR_AWAIT_POINT || tm->op == IR_SELECT || tm->op == IR_RET)
				escapes = 1;
			for (uint32_t k = 0; k < tm->nsucc; k++)
				if (tm->succ[k] != sb && !seen[tm->succ[k]]) {
					seen[tm->succ[k]] = 1;
					q[tail++] = tm->succ[k];
				}
		}
		T->auto_start = !escapes;
	}
}

/* ---- 6. cancellation ------------------------------------------------------ */

/* The machine of function f, or NULL (a plain function). */
static struct mach *mach_by_func(struct ctx *C, const struct ir_func *f)
{
	for (uint32_t i = 0; i < C->nm; i++)
		if (C->m[i]->f == f)
			return C->m[i];
	return NULL;
}

/* Where the program's own code makes machine M cancellable: walking out
 * through what made each machine needed, the first future made in a
 * function of a module that is not the standard library's (the
 * with_timeout or select a user wrote around a library's wait); 0 when
 * the walk finds none. */
static int user_site(const struct mach *M, span *at)
{
	for (uint32_t hop = 0; M && M->why_in && hop < ASYNC_MAX_NEST; hop++) {
		const struct ir_func *f = M->why_f;
		if (f && f->decl && f->decl->mod && !f->decl->mod->std) {
			*at = M->why_in->sp;
			return 1;
		}
		M = M->why_m;
	}
	return 0;
}

static void mark_cancels(struct ctx *C, struct ir_func **funcs, uint32_t nfuncs,
			 struct fscan *scans)
{
	for (uint32_t i = 0; i < nfuncs; i++) {
		struct ir_func *f = funcs[i];
		struct fscan *S = &scans[i];
		if (!S->fut)
			continue;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t j = 0; j < f->blocks[b].n; j++) {
				const struct ir_insn *in = &f->blocks[b].ins[j];
				if (in->op != IR_CANCEL || in->a[0].kind != IRO_REG)
					continue;
				uint32_t r = in->a[0].reg;
				if (is_handle(f->regs[r].ty) && S->task[r]) {
					S->task[r]->flagged = 1;
					S->task[r]->needed = 1;
				} else if (S->fut[r] >= 0 && S->futs[S->fut[r]].kind == FS_NESTED) {
					struct mach *g = S->futs[S->fut[r]].g;
					if (!g->needed) {
						g->why_in = S->futs[S->fut[r]].in;
						g->why_f = f;
						g->why_m = mach_by_func(C, f);
					}
					g->needed = 1;
				}
			}
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t i = 0; i < C->nm; i++) {
			struct mach *M = C->m[i];
			if (!M->needed || M->bad)
				continue;
			for (uint32_t p = 0; p < M->npts; p++)
				for (uint32_t k = 0; k < M->pts[p].ncancels; k++) {
					struct mach *g = M->S.futs[M->pts[p].cancels[k]].g;
					if (!g->needed) {
						g->why_in = M->S.futs[M->pts[p].cancels[k]].in;
						g->why_f = M->f;
						g->why_m = M;
						g->needed = 1;
						changed = 1;
					}
				}
		}
	}
}

/* The closer of an affine struct type t (§7), lowered if it was not;
 * NULL if it has none. */
static struct ir_func *find_closer(struct ctx *C, struct type *t)
{
	for (uint32_t i = 0; i < C->ncl; i++)
		if (C->cl[i].t == t)
			return C->cl[i].fn;
	struct ir_func *fn = NULL;
	static const char *const names[] = {"close", "release"};
	struct module *mod = t->decl ? t->decl->mod : NULL;
	for (int k = 0; k < 2 && mod && !fn; k++) {
		struct decl *d = symtab_get(&mod->items, intern_cstr(&C->ir->p->names, names[k]));
		if (!d || d->kind != DK_FN || !d->node || !d->ty || d->ty->kind != TY_FN ||
		    d->ty->n != 1 || (d->node->flags & NF_ASYNC) ||
		    (d->ty->a && d->ty->a->kind == TY_NEVER))
			continue;
		/* a generic struct's closer is generic too (fn release<T>(g:
		 * Guard<T>)): the instance whose parameter is t */
		struct type *pt = d->ty->list[0];
		int generic = d->node->a && d->node->a->n;
		if (generic ? pt->kind != TY_STRUCT || pt->decl != t->decl
			    : pt != t || !ir_lowered_alone(d->node))
			continue;
		if (generic) {
			fn = ir_lower_closer(C->ir, d, t);
			continue;
		}
		fn = ir_lower_entry(C->ir, d);
		if (fn && ir_lower_body(C->ir, fn) != 0)
			fn = NULL;
	}
	C->cl = grow(&C->a, C->cl, C->ncl, &C->capcl, sizeof *C->cl);
	C->cl[C->ncl++] = (struct closer){t, fn};
	return fn;
}

/* Checks that a value of type t can be closed, reporting why not. */
static int can_close(struct ctx *C, struct type *t, span at, const char *who,
		     const char *where, const char *what, uint32_t depth)
{
	if (!type_is_affine(t))
		return 0;
	if (depth > ASYNC_MAX_NEST) {
		err(C, at, "closing %s nests deeper than ASYNC_MAX_NEST (%d) levels", what,
		    ASYNC_MAX_NEST);
		return -1;
	}
	switch (t->kind) {
	case TY_STRUCT:
		if (find_closer(C, t))
			return 0;
		err(C, at, "cancelling %s %s would drop '%s' of affine type %s, which has no close "
		    "or release function in its module", who, where, what, tstr(t));
		return -1;
	case TY_TUPLE: {
		int rc = 0;
		for (uint32_t i = 0; i < t->n; i++)
			rc |= can_close(C, t->list[i], at, who, where, what, depth + 1);
		return rc;
	}
	case TY_OPTION:
		return can_close(C, t->a, at, who, where, what, depth + 1);
	case TY_RESULT:
		return can_close(C, t->a, at, who, where, what, depth + 1) |
		       can_close(C, t->b, at, who, where, what, depth + 1);
	default:
		err(C, at, "cancelling %s %s would have to close '%s' of type %s, which %s", who,
		    where, what, tstr(t), unsupported);
		return -1;
	}
}

/* The fields a cancel path closes: START's affine parameters, a point's
 * owned values (and a waiting spawn's affine arguments). */
static uint32_t closes_at(const struct mach *M, int32_t p, int32_t *out)
{
	struct ir_func *f = M->f;
	uint32_t n = 0;
	if (p < 0) {
		for (uint32_t r = f->sret ? 1 : 0; r < f->nparams; r++)
			if (M->regfield[r] >= 0 && type_is_affine(M->fl[M->regfield[r]].ty))
				out[n++] = M->regfield[r];
		return n;
	}
	const struct point *pt = &M->pts[p];
	for (uint32_t k = 0; k < pt->nowned; k++) {
		uint32_t s = slot_of(f, pt->owned[k]), r = param_reg(f, pt->owned[k]);
		int32_t fld = s != IR_NONE ? M->slotfield[s] : r != IR_NONE ? M->regfield[r] : -1;
		if (fld >= 0 && type_is_affine(M->fl[fld].ty))
			out[n++] = fld;
	}
	if (pt->kind == PT_WAIT) {
		const struct ir_insn *in = pt->spawn;
		const struct ir_func *g = in->callee;
		for (uint32_t k = 0; k < in->n; k++) {
			uint32_t r = k + (g->sret ? 1 : 0);
			if (in->a[k].kind != IRO_REG || !g->byval || !g->byval[r] ||
			    !type_is_affine(g->regs[r].ty->a))
				continue;
			uint32_t a = in->a[k].reg;
			if (M->remat[a] == RM_ADDR && M->slotfield[M->rematk[a]] >= 0)
				out[n++] = M->slotfield[M->rematk[a]];
		}
	}
	return n;
}

/* Which cancellable machines have glue: an affine value to close at some
 * state, or a nested machine with glue. The others need no cancel
 * function: a cancelled state is simply dead. */
static void find_glue(struct ctx *C)
{
	int32_t *flds = arena_alloc(&C->a, (ASYNC_MAX_FIELDS + IR_MAX_ARGS) * sizeof *flds);
	for (uint32_t i = 0; i < C->nm; i++) {
		struct mach *M = C->m[i];
		for (int32_t p = -1; p < (int32_t)M->npts && M->needed && !M->glue; p++)
			M->glue = closes_at(M, p, flds) != 0;
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t i = 0; i < C->nm; i++) {
			struct mach *M = C->m[i];
			for (uint32_t p = 0; p < M->npts && M->needed && !M->glue; p++)
				for (uint32_t k = 0; k < M->pts[p].ncancels; k++)
					if (M->S.futs[M->pts[p].cancels[k]].g->glue) {
						M->glue = 1;
						changed = 1;
					}
		}
	}
}

static int check_closers(struct ctx *C)
{
	int rc = 0;
	int32_t *flds = arena_alloc(&C->a, (ASYNC_MAX_FIELDS + IR_MAX_ARGS) * sizeof *flds);
	for (uint32_t i = 0; i < C->nm; i++) {
		struct mach *M = C->m[i];
		if (!M->needed || M->bad)
			continue;
		uint8_t *seen = arena_alloc(&C->a, M->nfl);
		for (uint32_t q = 0; q <= M->npts; q++) {  /* the points, then START */
			int32_t p = q < M->npts ? (int32_t)q : -1;
			char where[64];
			if (p < 0)
				snprintf(where, sizeof where, "before its first poll");
			else
				snprintf(where, sizeof where, "at point %d", p);
			span at = p < 0 ? M->f->sp : M->pts[p].term->sp;
			uint32_t n = closes_at(M, p, flds);
			for (uint32_t k = 0; k < n; k++) {
				if (seen[flds[k]])
					continue;  /* one error per value */
				seen[flds[k]] = 1;
				/* in a library's wait, the error goes to the program's
				 * line that makes it cancellable, the note to the wait */
				span uat;
				int lib = M->f->decl && M->f->decl->mod && M->f->decl->mod->std &&
					  user_site(M, &uat);
				if (can_close(C, M->fl[flds[k]].ty, lib ? uat : at, M->f->name, where,
					      M->fl[flds[k]].name, 0)) {
					rc = -1;
					if (lib)
						note_at(at, "%s waits here holding '%s'", M->f->name,
							M->fl[flds[k]].name);
				}
			}
		}
	}
	return rc;
}

/* ---- 7. emitting code ------------------------------------------------------ */

struct em {
	struct ctx *C;
	struct ir_func *d;         /* the function being built */
	const struct ir_func *s;   /* the source: registers, slots, flags */
	const struct ir_block *sb; /* the source's blocks */
	uint32_t nsb;
	uint32_t *rmap;            /* source register -> d's, or IR_NONE */
	uint32_t *smap;            /* source slot -> d's, or IR_NONE (in the state) */
	uint32_t *bmap;            /* source block -> d's */
	uint32_t cur;
	struct mach *M;            /* building M's poll; NULL in a plain function */
	struct fscan *S;
};

static struct ir_insn mk(int op, span sp)
{
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	in.op = (uint16_t)op;
	in.dst = in.sret = IR_NONE;
	in.sp = sp;
	return in;
}

static struct ir_opnd R(uint32_t r)
{
	return (struct ir_opnd){IRO_REG, r, 0};
}

static struct ir_opnd IMM(int64_t v)
{
	return (struct ir_opnd){IRO_IMM, 0, v};
}

static uint32_t nreg(struct em *E, struct type *t)
{
	return ir_reg_new(E->C->ir, E->d, t, NULL);
}

static uint32_t nblock(struct em *E)
{
	return ir_block_new(E->C->ir, E->d);
}

static void put(struct em *E, const struct ir_insn *in)
{
	ir_append(E->C->ir, E->d, E->cur, in);
}

static uint32_t e_field(struct em *E, uint32_t base, const struct ir_state *st, int32_t k,
			span sp)
{
	assert(k >= 0 && (uint32_t)k < st->nf);
	struct ir_insn in = mk(IR_FIELD, sp);
	in.a = (struct ir_opnd[]){R(base)};
	in.n = 1;
	in.k = (uint32_t)k;
	in.name = st->f[k].name;
	in.dst = nreg(E, ref_to(E->C, st->f[k].ty));
	put(E, &in);
	return in.dst;
}

static uint32_t e_load(struct em *E, uint32_t p, struct type *t, span sp)
{
	struct ir_insn in = mk(IR_LOAD, sp);
	in.space = IRS_RAM;
	in.a = (struct ir_opnd[]){R(p)};
	in.n = 1;
	in.dst = nreg(E, t);
	put(E, &in);
	return in.dst;
}

static void e_store(struct em *E, uint32_t p, struct ir_opnd v, span sp)
{
	struct ir_insn in = mk(IR_STORE, sp);
	in.space = IRS_RAM;
	in.a = (struct ir_opnd[]){R(p), v};
	in.n = 2;
	put(E, &in);
}

static void e_copy(struct em *E, uint32_t d, struct ir_opnd v, span sp)
{
	struct ir_insn in = mk(IR_COPY, sp);
	in.a = &v;
	in.n = 1;
	in.dst = d;
	put(E, &in);
}

static void e_memcpy(struct em *E, uint32_t d, uint32_t s, struct type *t, span sp)
{
	struct ir_insn in = mk(IR_MEMCPY, sp);
	in.space = IRS_RAM;
	in.a = (struct ir_opnd[]){R(d), R(s)};
	in.n = 2;
	in.ty = t;
	put(E, &in);
}

static uint32_t e_op(struct em *E, int op, struct type *t, struct ir_opnd a, struct ir_opnd b,
		     span sp)
{
	struct ir_insn in = mk(op, sp);
	in.a = (struct ir_opnd[]){a, b};
	in.n = 2;
	in.dst = nreg(E, t);
	put(E, &in);
	return in.dst;
}

static void e_br(struct em *E, uint32_t b, span sp)
{
	struct ir_insn in = mk(IR_BR, sp);
	in.succ = &b;
	in.nsucc = 1;
	put(E, &in);
}

static void e_cbr(struct em *E, uint32_t c, uint32_t t, uint32_t f, span sp)
{
	struct ir_insn in = mk(IR_CBR, sp);
	in.a = (struct ir_opnd[]){R(c)};
	in.n = 1;
	in.succ = (uint32_t[]){t, f};
	in.nsucc = 2;
	put(E, &in);
}

static void e_ret(struct em *E, int has, int64_t v, span sp)
{
	struct ir_insn in = mk(IR_RET, sp);
	struct ir_opnd o = IMM(v);
	if (has && E->d->ret && E->d->ret->kind == TY_BOOL) {   /* a task's poll may give nothing */
		in.a = &o;
		in.n = 1;
	}
	put(E, &in);
}

static void e_trap(struct em *E, int reason, span sp)
{
	struct ir_insn in = mk(IR_TRAP, sp);
	in.aux = (uint8_t)reason;
	put(E, &in);
}

static uint32_t e_call(struct em *E, struct ir_func *g, uint32_t arg, span sp)
{
	struct ir_insn in = mk(IR_CALL, sp);
	in.callee = g;
	in.a = (struct ir_opnd[]){R(arg)};
	in.n = 1;
	if (g->sret) {
		uint32_t s = ir_slot_new(E->C->ir, E->d, g->ret, NULL);
		struct ir_insn a = mk(IR_ADDR, sp);
		a.k = s;
		a.dst = nreg(E, ref_to(E->C, g->ret));
		put(E, &a);
		in.sret = a.dst;
	} else if (!no_value(g->ret)) {
		in.dst = nreg(E, g->ret);
	}
	put(E, &in);
	return in.dst;
}

/* The tag of the state at p, and its low 7 bits. */
static uint32_t e_state(struct em *E, uint32_t p, uint32_t *tagp, uint32_t *tag, span sp,
			const struct ir_state *st)
{
	*tagp = e_field(E, p, st, 0, sp);
	*tag = e_load(E, *tagp, E->C->u8, sp);
	return e_op(E, IR_AND, E->C->u8, R(*tag), IMM(0x7f), sp);
}

/* Goes to yes when state s (low 7 bits) is IDLE or DONE, else to no. */
static void e_idle_or_done(struct em *E, uint32_t s, uint32_t yes, uint32_t no, span sp)
{
	uint32_t x = nblock(E);
	e_cbr(E, e_op(E, IR_EQ, E->C->tbool, R(s), IMM(ASYNC_IDLE), sp), yes, x, sp);
	E->cur = x;
	e_cbr(E, e_op(E, IR_EQ, E->C->tbool, R(s), IMM(ASYNC_DONE), sp), yes, no, sp);
}

/* The address of slot idx (a u8 register or an immediate) of task T. */
/* Instance i of a dynamic pool, at off = base + i × isize in the region
 * (docs/stacks.md §11.1): its state's address. */
static uint32_t e_dyn_at(struct em *E, struct task *T, struct ir_opnd off, span sp)
{
	struct ir_program *ir = E->C->ir;
	struct ir_insn g = mk(IR_GLOBAL, sp);
	g.glob = ir->ds_region;
	g.dst = nreg(E, ref_to(E->C, ir->ds_region->ty));
	put(E, &g);
	struct ir_insn el = mk(IR_ELEM, sp);
	el.a = (struct ir_opnd[]){R(g.dst), off};
	el.n = 2;
	el.dst = nreg(E, ref_to(E->C, ir->ds_region->ty->a));
	put(E, &el);
	struct ir_insn c = mk(IR_CAST, sp);
	c.a = (struct ir_opnd[]){R(el.dst)};
	c.n = 1;
	c.dst = nreg(E, ref_to(E->C, T->m->st->ty));
	put(E, &c);
	return c.dst;
}

static uint32_t e_global(struct em *E, struct ir_static *g, span sp);
static uint32_t e_cast(struct em *E, struct ir_opnd v, struct type *t, span sp);

static uint32_t e_slot(struct em *E, struct task *T, struct ir_opnd idx, span sp)
{
	if (T->dyn && !T->main) {
		uint64_t base = E->C->ir->ds_base[T->dyn - 1];
		if (idx.kind == IRO_IMM)
			return e_dyn_at(E, T, IMM(base + (int64_t)idx.imm * T->isize), sp);
		struct ir_insn c = mk(IR_CAST, sp);
		c.a = &idx;
		c.n = 1;
		c.dst = nreg(E, E->C->usize);
		put(E, &c);
		uint32_t m = e_op(E, IR_MUL, E->C->usize, R(c.dst), IMM(T->isize), sp);
		return e_dyn_at(E, T, R(e_op(E, IR_ADD, E->C->usize, R(m), IMM(base), sp)), sp);
	}
	struct ir_insn g = mk(IR_GLOBAL, sp);
	g.glob = T->st;
	g.dst = nreg(E, ref_to(E->C, T->st->ty));
	put(E, &g);
	struct ir_opnd ix = idx;
	if (idx.kind == IRO_REG) {
		struct ir_insn c = mk(IR_CAST, sp);
		c.a = &idx;
		c.n = 1;
		c.dst = nreg(E, E->C->usize);
		put(E, &c);
		ix = R(c.dst);
	}
	struct ir_insn el = mk(IR_ELEM, sp);
	el.a = (struct ir_opnd[]){R(g.dst), ix};
	el.n = 2;
	el.dst = nreg(E, ref_to(E->C, T->m->st->ty));
	put(E, &el);
	return el.dst;
}

static struct ir_opnd mo(struct em *E, struct ir_opnd o)
{
	if (o.kind == IRO_REG) {
		assert(E->rmap[o.reg] != IR_NONE);
		o.reg = E->rmap[o.reg];
	}
	return o;
}

/* The address of the nested state of future k. */
static uint32_t e_nested(struct em *E, int32_t k, span sp)
{
	const struct fsrc *s = &E->S->futs[k];
	if (E->M)
		return e_field(E, 0, E->M->st, s->field, sp);
	struct ir_insn a = mk(IR_ADDR, sp);
	a.k = s->slot;
	a.dst = nreg(E, ref_to(E->C, s->g->st->ty));
	put(E, &a);
	return a.dst;
}

/* Builds g's state at np from the arguments of a future or spawn. */
static void e_init(struct em *E, uint32_t np, struct mach *g, const struct ir_insn *in)
{
	const struct ir_func *gf = g->f;
	uint32_t off = gf->sret ? 1 : 0;
	for (uint32_t r = off; r < gf->nparams; r++) {
		int32_t k = g->regfield[r];
		if (k < 0 || !g->held_start[r])
			continue;
		uint32_t pf = e_field(E, np, g->st, k, in->sp);
		struct ir_opnd a = mo(E, in->a[r - off]);
		if (gf->byval && gf->byval[r])
			e_memcpy(E, pf, a.reg, g->fl[k].ty, in->sp);
		else
			e_store(E, pf, a, in->sp);
	}
	e_store(E, e_field(E, np, g->st, 0, in->sp), IMM(ASYNC_START), in->sp);
}

static int has_result(const struct mach *g, const struct ir_insn *in)
{
	return g->retfield >= 0 && (in->dst != IR_NONE || in->sret != IR_NONE);
}

/* The result of a ready state st (nested, or a task's slot) at np into
 * the destination of in (a register or an sret address). */
static void e_result(struct em *E, uint32_t np, struct mach *g, const struct ir_insn *in)
{
	if (!has_result(g, in))
		return;
	uint32_t rp = e_field(E, np, g->st, g->retfield, in->sp);
	struct type *t = g->fl[g->retfield].ty;
	if (in->sret != IR_NONE) {
		e_memcpy(E, E->rmap[in->sret], rp, t, in->sp);
	} else {
		struct ir_insn l = mk(IR_LOAD, in->sp);
		l.space = IRS_RAM;
		l.a = (struct ir_opnd[]){R(rp)};
		l.n = 1;
		l.dst = E->rmap[in->dst];
		put(E, &l);
	}
}

/* The flag of wait k, as a register. */
static uint32_t e_flag(struct em *E, int32_t k, span sp)
{
	const struct fsrc *s = &E->S->futs[k];
	if (!E->M)
		return E->rmap[s->flagreg];
	if (s->flagglob) {
		struct ir_insn g = mk(IR_GLOBAL, sp);
		g.glob = s->flagglob;
		g.dst = nreg(E, E->s->regs[s->flagreg].ty);
		put(E, &g);
		return g.dst;
	}
	return e_load(E, e_field(E, 0, E->M->st, s->field, sp), E->s->regs[s->flagreg].ty, sp);
}

/* Tests whether the future or handle in source register r is ready:
 * goes to yes or no. Polls a nested state, test-and-clears a flag,
 * reads a task's slot. */
static void e_ready(struct em *E, uint32_t r, uint32_t yes, uint32_t no, span sp)
{
	struct ctx *C = E->C;
	if (is_handle(E->s->regs[r].ty)) {
		struct task *T = E->S->task[r]->task;
		uint32_t tp, tag, st = e_slot(E, T, R(E->rmap[r]), sp);
		uint32_t s = e_state(E, st, &tp, &tag, sp, T->m->st);
		uint32_t x = nblock(E), tr = nblock(E);
		e_cbr(E, e_op(E, IR_EQ, C->tbool, R(s), IMM(ASYNC_DONE), sp), yes, x, sp);
		E->cur = x;
		e_cbr(E, e_op(E, IR_EQ, C->tbool, R(s), IMM(ASYNC_IDLE), sp), tr, no, sp);
		E->cur = tr;
		e_trap(E, IRT_CANCELLED, sp);
		return;
	}
	int32_t k = E->S->fut[r];
	const struct fsrc *s = &E->S->futs[k];
	if (s->kind == FS_NESTED) {
		uint32_t ok = e_call(E, s->g->st->poll, e_nested(E, k, sp), sp);
		e_cbr(E, ok, yes, no, sp);
		return;
	}
	if (s->kind == FS_PEND) {   /* polled again: ready (build_poll does the first poll) */
		e_br(E, yes, sp);
		return;
	}
	uint32_t p = e_flag(E, k, sp), clr = nblock(E);
	struct ir_insn l = mk(IR_INTRINSIC, sp);
	l.aux = IRI_ATOMIC_LOAD;
	l.a = (struct ir_opnd[]){R(p)};
	l.n = 1;
	l.dst = nreg(E, C->tbool);
	put(E, &l);
	e_cbr(E, l.dst, clr, no, sp);
	E->cur = clr;
	struct ir_insn st = mk(IR_INTRINSIC, sp);
	st.aux = IRI_ATOMIC_STORE;
	st.a = (struct ir_opnd[]){R(p), IMM(0)};
	st.n = 2;
	put(E, &st);
	e_br(E, yes, sp);
}

/* Searches the candidate slots of a spawn site for a free one. Leaves
 * the current block where one was found and returns its index; *none is
 * a new block reached when every candidate is busy. */
static void e_hook(struct em *E, struct ir_func *h, struct ir_opnd local, span sp);
static struct ir_opnd e_global_slot(struct em *E, struct task *T, struct ir_opnd idx, span sp);

static struct ir_opnd e_find(struct em *E, struct task *T, uint32_t site, uint32_t *none,
			     span sp)
{
	struct ctx *C = E->C;
	uint32_t found = nblock(E);
	*none = nblock(E);
	if (T->dyn && !T->main) {
		/* A dynamic pool (docs/stacks.md §11.1): the first free instance
		 * below the stack's top, else the top moved up by one instance
		 * when the stack has room (before the state is built there, so
		 * the write hook sees it below the top), else none. */
		struct ir_program *ir = C->ir;
		uint32_t k = T->dyn - 1;
		uint64_t base = ir->ds_base[k], end = base + (uint64_t)T->slots * T->isize;
		struct type *u16 = ir->ds_top[k]->ty;  /* a usize on a host (docs/host.md §13.1) */
		uint32_t i = nreg(E, C->hidx), off = nreg(E, C->usize);
		uint32_t head = nblock(E), body = nblock(E), next = nblock(E), up = nblock(E);
		uint32_t bump = nblock(E);
		e_copy(E, i, IMM(0), sp);
		e_copy(E, off, IMM(base), sp);
		e_br(E, head, sp);
		E->cur = head;
		uint32_t top = e_cast(E, R(e_load(E, e_global(E, ir->ds_top[k], sp), u16, sp)), C->usize,
				      sp);
		e_cbr(E, e_op(E, IR_LT, C->tbool, R(off), R(top), sp), body, up, sp);
		E->cur = body;
		uint32_t tp, tag, st = e_dyn_at(E, T, R(off), sp);
		uint32_t s = e_state(E, st, &tp, &tag, sp, T->m->st);
		e_idle_or_done(E, s, found, next, sp);
		E->cur = next;
		e_copy(E, i, R(e_op(E, IR_ADD, C->hidx, R(i), IMM(1), sp)), sp);
		e_copy(E, off, R(e_op(E, IR_ADD, C->usize, R(off), IMM(T->isize), sp)), sp);
		e_br(E, head, sp);
		E->cur = up;
		e_cbr(E, e_op(E, IR_LT, C->tbool, R(off), IMM(end), sp), bump, *none, sp);
		E->cur = bump;
		uint32_t nt = e_op(E, IR_ADD, C->usize, R(off), IMM(T->isize), sp);
		uint32_t ga = e_global(E, ir->ds_top[k], sp);
		uint32_t nv = e_cast(E, R(nt), u16, sp);
		if (ir->p->host_mf && ir->p->host_mf->os == HOST_OS_WINDOWS) {
			struct ir_insn grow = mk(IR_INTRINSIC, sp);
			grow.aux = IRI_DS_GROW;
			grow.a = (struct ir_opnd[]){IMM(k), R(nv)};
			grow.n = 2;
			put(E, &grow);
		}
		e_store(E, ga, R(nv), sp);
		e_br(E, found, sp);
		E->cur = found;
		return R(i);
	}
	int32_t fixed = C->siteslot[site];
	/* A site of async fn main outside any loop runs at most once, and only
	 * it spawns into its slot: the slot is free (docs/async.md §6). */
	if (fixed >= 0 && E->M && E->M->task && E->M->task->main && !E->M->task->nsites) {
		uint32_t n = 0;
		for (uint32_t k = 0; k < T->nsites; k++)
			n += T->sites[k].in->k == site;
		if (n == 1) {
			e_br(E, found, sp);
			E->cur = found;
			return IMM(fixed);
		}
	}
	if (fixed >= 0) {
		uint32_t tp, tag, st = e_slot(E, T, IMM(fixed), sp);
		uint32_t s = e_state(E, st, &tp, &tag, sp, T->m->st);
		e_idle_or_done(E, s, found, *none, sp);
		E->cur = found;
		return IMM(fixed);
	}
	uint32_t lo = T->main ? 1 : 0;
	uint32_t i = nreg(E, C->hidx), head = nblock(E), body = nblock(E), next = nblock(E);
	e_copy(E, i, IMM(lo), sp);
	e_br(E, head, sp);
	E->cur = head;
	e_cbr(E, e_op(E, IR_LT, C->tbool, R(i), IMM(T->slots), sp), body, *none, sp);
	E->cur = body;
	uint32_t tp, tag, st = e_slot(E, T, R(i), sp);
	uint32_t s = e_state(E, st, &tp, &tag, sp, T->m->st);
	e_idle_or_done(E, s, found, next, sp);
	E->cur = next;
	e_copy(E, i, R(e_op(E, IR_ADD, C->hidx, R(i), IMM(1), sp)), sp);
	e_br(E, head, sp);
	E->cur = found;
	return R(i);
}

static const struct point *point_of_spawn(const struct mach *M, const struct ir_insn *in)
{
	for (uint32_t p = 0; M && p < M->npts; p++)
		if (M->pts[p].spawn == in)
			return &M->pts[p];
	return NULL;
}

static void e_set_tag(struct em *E, uint32_t p, uint32_t tag, span sp)
{
	struct ir_insn in = mk(IR_SET_TAG, sp);
	in.a = (struct ir_opnd[]){R(p)};
	in.n = 1;
	in.k = tag;
	put(E, &in);
}

static uint32_t e_payload(struct em *E, uint32_t p, uint32_t var, struct type *t, span sp)
{
	struct ir_insn in = mk(IR_PAYLOAD, sp);
	in.a = (struct ir_opnd[]){R(p)};
	in.n = 1;
	in.k = var;
	in.j = 0;
	in.name = var ? "Err" : "Ok";
	in.dst = nreg(E, ref_to(E->C, t));
	put(E, &in);
	return in.dst;
}

/* A spawn: `spawn … wait` builds the state in the slot its point found
 * and gives the index; a plain spawn writes its Result in place, Ok(the
 * index) when it finds a free slot, else Err(Busy) with the arguments
 * moved into the Busy instead of the state (§6). */
static void e_spawn(struct em *E, const struct ir_insn *in)
{
	struct mach *g = mach_of(E->C, in->callee);
	struct task *T = g->task;
	const struct point *p = in->aux == 2 ? point_of_spawn(E->M, in) : NULL;
	assert(p || in->sret != IR_NONE);
	if (p) {
		struct ir_opnd idx = R(p->waitreg);
		e_init(E, e_slot(E, T, idx, in->sp), g, in);
		e_hook(E, E->C->ready, e_global_slot(E, T, idx, in->sp), in->sp);
		if (in->dst != IR_NONE && E->rmap[in->dst] != IR_NONE)
			e_copy(E, E->rmap[in->dst], idx, in->sp);
		return;
	}
	uint32_t none, res = E->rmap[in->sret];
	struct type *rt = E->d->regs[res].ty->a;
	struct ir_opnd idx = e_find(E, T, in->k, &none, in->sp);
	uint32_t join = nblock(E);
	if (!T->auto_start) {   /* else its slot needs nothing: its first poll starts it */
		e_init(E, e_slot(E, T, idx, in->sp), g, in);
		e_hook(E, E->C->ready, e_global_slot(E, T, idx, in->sp), in->sp);
	}
	e_set_tag(E, res, 0, in->sp);
	e_store(E, e_payload(E, res, 0, rt->a, in->sp), idx, in->sp);
	e_br(E, join, in->sp);
	E->cur = none;
	e_set_tag(E, res, 1, in->sp);
	uint32_t b = e_payload(E, res, 1, rt->b, in->sp);
	const struct ir_func *gf = g->f;
	uint32_t off = gf->sret ? 1 : 0;
	for (uint32_t r = off; r < gf->nparams; r++) {
		struct type *ft = rt->b->list[r - off];
		struct ir_insn fi = mk(IR_FIELD, in->sp);
		fi.a = (struct ir_opnd[]){R(b)};
		fi.n = 1;
		fi.k = r - off;
		fi.name = busy_field_name(rt->b, r - off);
		fi.dst = nreg(E, ref_to(E->C, ft));
		put(E, &fi);
		struct ir_opnd a = mo(E, in->a[r - off]);
		if (gf->byval && gf->byval[r])
			e_memcpy(E, fi.dst, a.reg, ft, in->sp);
		else
			e_store(E, fi.dst, a, in->sp);
	}
	e_br(E, join, in->sp);
	E->cur = join;
}

/* The index of T's slot idx in the whole task table. */
static struct ir_opnd e_global_slot(struct em *E, struct task *T, struct ir_opnd idx, span sp)
{
	if (T->dyn && !T->main)   /* one waker for every instance */
		return IMM(T->first);
	if (!E->C->ready || !T->first)
		return idx;
	if (idx.kind == IRO_IMM)
		return IMM(idx.imm + T->first);
	if (E->C->hidx != E->C->u8)   /* a static slot's handle, a u16 on a host */
		idx = R(e_cast(E, idx, E->C->u8, sp));
	return R(e_op(E, IR_ADD, E->C->u8, idx, IMM(T->first), sp));
}

/* A call of an executor hook (docs/exec.md §3): ready(slot) with the
 * global slot index, or wake(). Nothing without an executor. */
static void e_hook(struct em *E, struct ir_func *h, struct ir_opnd local, span sp)
{
	if (!h)
		return;
	struct ir_insn in = mk(IR_CALL, sp);
	in.callee = h;
	struct ir_opnd a = local;
	if (h->nparams == 1) {
		in.a = &a;
		in.n = 1;
	}
	put(E, &in);
}

/* Closes the affine value of type t at p (§7). */
static void e_close(struct em *E, uint32_t p, struct type *t, span sp, uint32_t depth)
{
	struct ctx *C = E->C;
	if (!type_is_affine(t) || depth > ASYNC_MAX_NEST)
		return;
	if (t->kind == TY_STRUCT) {
		struct ir_func *c = find_closer(C, t);
		if (c)
			e_call(E, c, p, sp);
		return;
	}
	if (t->kind == TY_TUPLE) {
		for (uint32_t i = 0; i < t->n; i++) {
			if (!type_is_affine(t->list[i]))
				continue;
			struct ir_insn in = mk(IR_FIELD, sp);
			in.a = (struct ir_opnd[]){R(p)};
			in.n = 1;
			in.k = i;
			in.dst = nreg(E, ref_to(C, t->list[i]));
			put(E, &in);
			e_close(E, in.dst, t->list[i], sp, depth + 1);
		}
		return;
	}
	if (t->kind != TY_OPTION && t->kind != TY_RESULT)
		return;
	struct ir_insn g = mk(IR_GET_TAG, sp);
	g.space = IRS_RAM;
	g.a = (struct ir_opnd[]){R(p)};
	g.n = 1;
	g.dst = nreg(E, C->u8);
	put(E, &g);
	uint32_t join = nblock(E);
	for (uint32_t v = 0; v < 2; v++) {
		struct type *pt = t->kind == TY_OPTION ? (v ? t->a : NULL) : (v ? t->b : t->a);
		if (!pt || !type_is_affine(pt))
			continue;
		uint32_t yes = nblock(E), no = nblock(E);
		e_cbr(E, e_op(E, IR_EQ, C->tbool, R(g.dst), IMM(v), sp), yes, no, sp);
		E->cur = yes;
		struct ir_insn pl = mk(IR_PAYLOAD, sp);
		pl.a = (struct ir_opnd[]){R(p)};
		pl.n = 1;
		pl.k = v;
		pl.j = 0;
		pl.name = t->kind == TY_OPTION ? "Some" : v ? "Err" : "Ok";
		pl.dst = nreg(E, ref_to(C, pt));
		put(E, &pl);
		e_close(E, pl.dst, pt, sp, depth + 1);
		e_br(E, join, sp);
		E->cur = no;
	}
	e_br(E, join, sp);
	E->cur = join;
}

/* One source instruction into the current block. */
static void rewrite(struct em *E, const struct ir_insn *in)
{
	struct ctx *C = E->C;
	struct mach *M = E->M;
	const struct ir_func *f = E->s;
	uint32_t r0 = in->n && in->a[0].kind == IRO_REG ? in->a[0].reg : IR_NONE;
	switch (in->op) {
	case IR_ADDR:
		if (M && M->slotfield[in->k] >= 0) {
			uint32_t x = e_field(E, 0, M->st, M->slotfield[in->k], in->sp);
			e_copy(E, E->rmap[in->dst], R(x), in->sp);
			return;
		}
		break;
	case IR_FUTURE:
		e_init(E, e_nested(E, E->S->fut[in->dst], in->sp), E->S->futs[E->S->fut[in->dst]].g, in);
		return;
	case IR_COPY:
		if (is_fut(f->regs[in->dst].ty))
			return;
		break;
	case IR_AWAIT_TAKE:
		if (is_handle(f->regs[r0].ty)) {
			struct task *T = E->S->task[r0]->task;
			uint32_t st = e_slot(E, T, R(E->rmap[r0]), in->sp);
			e_result(E, st, T->m, in);
			e_store(E, e_field(E, st, T->m->st, 0, in->sp), IMM(ASYNC_IDLE), in->sp);
		} else if (E->S->futs[E->S->fut[r0]].kind == FS_NESTED) {
			int32_t k = E->S->fut[r0];
			if (has_result(E->S->futs[k].g, in))
				e_result(E, e_nested(E, k, in->sp), E->S->futs[k].g, in);
		}
		return;
	case IR_CANCEL:
		if (is_handle(f->regs[r0].ty)) {
			struct task *T = E->S->task[r0]->task;
			uint32_t tp, tag, st = e_slot(E, T, R(E->rmap[r0]), in->sp);
			uint32_t s = e_state(E, st, &tp, &tag, in->sp, T->m->st);
			uint32_t set = nblock(E), join = nblock(E);
			e_idle_or_done(E, s, join, set, in->sp);
			E->cur = set;
			e_store(E, tp, R(e_op(E, IR_OR, C->u8, R(tag), IMM(ASYNC_CANCEL), in->sp)),
				in->sp);
			e_hook(E, C->wake, IMM(0), in->sp);   /* its next poll cancels it */
			e_br(E, join, in->sp);
			E->cur = join;
		} else if (E->S->futs[E->S->fut[r0]].kind == FS_NESTED) {
			int32_t k = E->S->fut[r0];
			struct mach *g = E->S->futs[k].g;
			if (g->st->cancel)
				e_call(E, g->st->cancel, e_nested(E, k, in->sp), in->sp);
		}
		return;
	case IR_SPAWN:
		e_spawn(E, in);
		return;
	case IR_INTRINSIC:
		if (in->aux == IRI_PENDING)
			return;
		if (in->aux == IRI_WAIT) {
			const struct fsrc *s = &E->S->futs[E->S->fut[in->dst]];
			if (M && s->field >= 0 && s->field != M->regfield[s->flagreg])
				e_store(E, e_field(E, 0, M->st, s->field, in->sp), mo(E, in->a[0]), in->sp);
			return;
		}
		if (in->aux == IRI_BLOCK) {  /* spin on the spot (§10) */
			int32_t k = E->S->fut[r0];
			uint32_t loop = nblock(E), done = nblock(E);
			/* A wait on the executor's events, where none runs: the
			 * tick started, and each turn latches the events first
			 * (docs/exec.md §3.3). */
			int events = E->S->futs[k].kind == FS_NESTED && reaches_pending(E->S->futs[k].g, 0);
			if (events)
				e_hook(E, C->tick, IMM(0), in->sp);
			e_br(E, loop, in->sp);
			E->cur = loop;
			if (events)
				e_hook(E, C->spin, IMM(0), in->sp);
			e_ready(E, r0, done, loop, in->sp);
			E->cur = done;
			if (E->S->futs[k].kind == FS_NESTED && has_result(E->S->futs[k].g, in))
				e_result(E, e_nested(E, k, in->sp), E->S->futs[k].g, in);
			return;
		}
		break;
	case IR_RET:
		if (M) {
			if (in->n && M->retfield >= 0)
				e_store(E, e_field(E, 0, M->st, M->retfield, in->sp), mo(E, in->a[0]), in->sp);
			e_store(E, e_field(E, 0, M->st, 0, in->sp), IMM(ASYNC_DONE), in->sp);
			if (M->task)   /* a task that finished: who joins it is polled (docs/exec.md §3) */
				e_hook(E, C->wake, IMM(0), in->sp);
			if (M->task && M->task->main && C->main_end)   /* a host's process ends (docs/exec.md §16) */
				e_hook(E, C->main_end, IMM(0), in->sp);
			e_ret(E, 1, 1, in->sp);
			return;
		}
		break;
	default:
		break;
	}
	assert(in->op != IR_AWAIT_POINT && in->op != IR_SELECT);  /* body() did those */
	/* Everything else, renumbered. */
	struct ir_insn c = *in;
	struct ir_opnd ops[IR_MAX_ARGS + 4];
	uint32_t succ[IR_MAX_ARGS + 4];
	assert(in->n <= IR_MAX_ARGS + 4 && in->nsucc <= IR_MAX_ARGS + 4);
	for (uint32_t k = 0; k < in->n; k++)
		ops[k] = mo(E, in->a[k]);
	for (uint32_t k = 0; k < in->nsucc; k++)
		succ[k] = E->bmap[in->succ[k]];
	c.a = in->n ? ops : NULL;
	c.succ = in->nsucc ? succ : NULL;
	c.ty = ht(C, c.ty);
	if (c.dst != IR_NONE)
		c.dst = E->rmap[c.dst];
	if (c.sret != IR_NONE)
		c.sret = E->rmap[c.sret];
	if (c.op == IR_ADDR)
		c.k = E->smap[c.k];
	put(E, &c);
}

/* The registers and slots of the function being built: the source's,
 * densely, without its futures (a handle becomes u8); slots in the state
 * are left out. */
static void copy_tables(struct em *E)
{
	struct ctx *C = E->C;
	const struct ir_func *f = E->s;
	E->rmap = arena_alloc(&C->a, (f->nregs ? f->nregs : 1) * sizeof *E->rmap);
	E->smap = arena_alloc(&C->a, (f->nslots ? f->nslots : 1) * sizeof *E->smap);
	for (uint32_t r = 0; r < f->nregs; r++) {
		struct type *t = f->regs[r].ty;
		if (is_fut(t)) {
			E->rmap[r] = IR_NONE;
			continue;
		}
		E->rmap[r] = ir_reg_new(C->ir, E->d, ht(C, t), f->regs[r].name);
	}
	for (uint32_t s = 0; s < f->nslots; s++) {
		if (E->M && E->M->slotfield[s] >= 0) {
			E->smap[s] = IR_NONE;
			continue;
		}
		E->smap[s] = ir_slot_new(C->ir, E->d, ht(C, f->slots[s].ty), f->slots[s].name);
		E->d->slots[E->smap[s]].decl = f->slots[s].decl;
	}
	if (!E->M)  /* a plain function's futures get slots for their states */
		for (uint32_t k = 0; k < E->S->nfuts; k++)
			if (E->S->futs[k].kind == FS_NESTED)
				E->S->futs[k].slot = ir_slot_new(C->ir, E->d, E->S->futs[k].g->st->ty, NULL);
}

static void body(struct em *E)
{
	for (uint32_t b = 0; b < E->nsb; b++) {
		E->cur = E->bmap[b];
		const struct ir_block *bb = &E->sb[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *in = &bb->ins[i];
			if ((in->op == IR_AWAIT_POINT || in->op == IR_SELECT) && E->M) {
				e_br(E, E->M->pts[E->M->ptof[b]].poll, in->sp);
				continue;
			}
			rewrite(E, in);
		}
	}
}

/* Reloads the value of source register r after a suspension. */
static void e_reload(struct em *E, uint32_t r, span sp)
{
	struct mach *M = E->M;
	uint32_t x;
	switch (M->remat[r]) {
	case RM_GLOBAL: {
		struct ir_insn g = mk(IR_GLOBAL, sp);
		g.glob = M->rematg[r];
		g.dst = nreg(E, ht(E->C, E->s->regs[r].ty));
		put(E, &g);
		x = g.dst;
		break;
	}
	case RM_ADDR:
		x = M->slotfield[M->rematk[r]] >= 0
			? e_field(E, 0, M->st, M->slotfield[M->rematk[r]], sp) : IR_NONE;
		if (x == IR_NONE) {  /* not held: only its slot's address, in the frame */
			struct ir_insn a = mk(IR_ADDR, sp);
			a.k = E->smap[M->rematk[r]];
			a.dst = nreg(E, ht(E->C, E->s->regs[r].ty));
			put(E, &a);
			x = a.dst;
		}
		break;
	case RM_SRET:
		x = e_field(E, 0, M->st, M->retfield, sp);
		break;
	case RM_BYVAL:
		x = e_field(E, 0, M->st, M->regfield[r], sp);
		break;
	default:
		assert(M->regfield[r] >= 0);
		x = e_load(E, e_field(E, 0, M->st, M->regfield[r], sp), M->fl[M->regfield[r]].ty, sp);
		break;
	}
	e_copy(E, E->rmap[r], R(x), sp);
}

/* Deletes instructions without side effects whose result nobody reads
 * (what a rewrite leaves behind: a flag's address, a dropped handle), to
 * a fixpoint. */
static void dce(struct ctx *C, struct ir_func *f)
{
	uint32_t *uses = arena_alloc(&C->a, (f->nregs ? f->nregs : 1) * sizeof *uses);
	for (int changed = 1; changed;) {
		changed = 0;
		memset(uses, 0, (f->nregs ? f->nregs : 1) * sizeof *uses);
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				uint32_t ops[IR_MAX_ARGS + 6], n;
				uses_of(&f->blocks[b].ins[i], ops, &n);
				for (uint32_t k = 0; k < n; k++)
					uses[ops[k]]++;
			}
		for (uint32_t b = 0; b < f->nblocks; b++) {
			struct ir_block *bb = &f->blocks[b];
			uint32_t m = 0;
			for (uint32_t i = 0; i < bb->n; i++) {
				const struct ir_insn *in = &bb->ins[i];
				int pure = in->op == IR_COPY || in->op == IR_ADDR || in->op == IR_GLOBAL ||
					   in->op == IR_FIELD || in->op == IR_ELEM || in->op == IR_PAYLOAD ||
					   in->op == IR_CAST || in->op == IR_LEN || in->op == IR_MKSLICE ||
					   (ir_op_flags(in->op) & (IR_BIN | IR_CMP)) ||
					   ((in->op == IR_LOAD || in->op == IR_GET_TAG) && in->space == IRS_RAM);
				if (pure && in->dst != IR_NONE && !uses[in->dst] && in->op != IR_DIV &&
				    in->op != IR_REM) {
					changed = 1;
					continue;
				}
				bb->ins[m++] = *in;
			}
			bb->n = m;
		}
	}
}

static void build_poll(struct ctx *C, struct mach *M)
{
	struct ir_func *P = M->st->poll, *f = M->f;
	struct em E = {C, P, f, f->blocks, f->nblocks, NULL, NULL, NULL, 0, M, &M->S};
	span sp = f->sp;
	copy_tables(&E);
	uint32_t entry = nblock(&E);
	E.bmap = arena_alloc(&C->a, f->nblocks * sizeof *E.bmap);
	for (uint32_t b = 0; b < f->nblocks; b++)
		E.bmap[b] = nblock(&E);
	for (uint32_t p = 0; p < M->npts; p++) {
		struct point *pt = &M->pts[p];
		pt->reload = nblock(&E);
		pt->poll = nblock(&E);
		pt->pend = nblock(&E);
		if (pt->kind == PT_WAIT)
			pt->waitreg = nreg(&E, C->hidx);
	}
	/* Entry: the cancel bit, then the tag. */
	E.cur = entry;
	uint32_t tp = e_field(&E, 0, M->st, 0, sp), tag = e_load(&E, tp, C->u8, sp);
	if (M->flagged) {
		uint32_t cb = nblock(&E), go = nblock(&E);
		uint32_t c = e_op(&E, IR_AND, C->u8, R(tag), IMM(ASYNC_CANCEL), sp);
		e_cbr(&E, e_op(&E, IR_NE, C->tbool, R(c), IMM(0), sp), cb, go, sp);
		E.cur = cb;
		if (M->st->cancel) {
			struct ir_insn call = mk(IR_CALL, sp);
			call.callee = M->st->cancel;
			call.a = (struct ir_opnd[]){R(0)};
			call.n = 1;
			put(&E, &call);
		} else {  /* nothing to close: cancelled is IDLE */
			e_store(&E, tp, IMM(ASYNC_IDLE), sp);
		}
		e_ret(&E, 1, 1, sp);
		E.cur = go;
	}
	uint32_t start = nblock(&E);
	/* async fn main on the executor is started by its first poll: its
	 * slot is zero-filled, and for main IDLE is START (docs/exec.md §3). */
	int main_starts = M->task && (M->task->main || M->task->auto_start) && C->ready;
	for (uint32_t p = 0; p <= M->npts; p++) {
		uint32_t next = nblock(&E);
		uint32_t to = p == 0 ? start : M->pts[p - 1].reload;
		int64_t v = p == 0 ? ASYNC_START : ASYNC_POINT0 + p - 1;
		e_cbr(&E, e_op(&E, p == 0 && main_starts ? IR_LE : IR_EQ, C->tbool, R(tag), IMM(v), sp),
		      to, next, sp);
		E.cur = next;
	}
	e_ret(&E, 1, 1, sp);
	/* START: the parameters. */
	E.cur = start;
	for (uint32_t r = 0; r < f->nparams; r++)
		if (M->remat[r] == RM_SRET || (M->regfield[r] >= 0 && M->held_start[r]))
			e_reload(&E, r, sp);
	e_br(&E, E.bmap[0], sp);
	body(&E);
	/* The points. */
	for (uint32_t p = 0; p < M->npts; p++) {
		struct point *pt = &M->pts[p];
		span psp = pt->term->sp;
		E.cur = pt->reload;
		for (uint32_t r = 0; r < f->nregs; r++)
			if (bit(pt->live, r) && E.rmap[r] != IR_NONE)
				e_reload(&E, r, psp);
		/* pending() (docs/exec.md §2): its first poll, from the body, is
		 * pending; polled again, from here, it is ready. */
		int pend = pt->kind == PT_AWAIT && pt->term->n == 1 &&
			   M->S.fut[pt->term->a[0].reg] >= 0 &&
			   M->S.futs[M->S.fut[pt->term->a[0].reg]].kind == FS_PEND;
		e_br(&E, pend ? E.bmap[pt->term->succ[0]] : pt->poll, psp);
		E.cur = pt->poll;
		if (pend) {
			e_br(&E, pt->pend, psp);
		} else if (pt->kind == PT_WAIT) {
			struct mach *g = mach_of(C, pt->term->callee);
			uint32_t none;
			struct ir_opnd idx = e_find(&E, g->task, pt->term->k, &none, psp);
			e_copy(&E, pt->waitreg, idx, psp);
			e_br(&E, E.bmap[pt->term->succ[0]], psp);
			E.cur = none;
			e_br(&E, pt->pend, psp);
		} else if (pt->kind == PT_AWAIT && pt->term->n > 1) {
			/* join (§8): every future is polled, and the point is ready
			 * when all of them are; one that is done already is ready
			 * at once when polled again. */
			uint32_t all = nreg(&E, C->tbool);
			e_copy(&E, all, IMM(1), psp);
			for (uint32_t k = 0; k < pt->term->n; k++) {
				uint32_t nx = nblock(&E), clr = nblock(&E);
				e_ready(&E, pt->term->a[k].reg, nx, clr, psp);
				E.cur = clr;
				e_copy(&E, all, IMM(0), psp);
				e_br(&E, nx, psp);
				E.cur = nx;
			}
			e_cbr(&E, all, E.bmap[pt->term->succ[0]], pt->pend, psp);
		} else {
			for (uint32_t k = 0; k < pt->term->n; k++) {
				uint32_t no = k + 1 < pt->term->n ? nblock(&E) : pt->pend;
				e_ready(&E, pt->term->a[k].reg, E.bmap[pt->term->succ[k]], no, psp);
				E.cur = no;
			}
		}
		E.cur = pt->pend;
		for (uint32_t r = 0; r < f->nregs; r++)
			if (bit(pt->live, r) && M->regfield[r] >= 0 && M->remat[r] != RM_BYVAL)
				e_store(&E, e_field(&E, 0, M->st, M->regfield[r], psp), R(E.rmap[r]), psp);
		e_store(&E, e_field(&E, 0, M->st, 0, psp), IMM(ASYNC_POINT0 + p), psp);
		e_ret(&E, 1, 0, psp);
	}
	P->flags |= IRF_LOWERED;
	dce(C, P);
	ir_prune(C->ir, P);
}

/* ---- the executor's built-ins (docs/exec.md §2, §3) ---------------------- */

/* The statics every Atomic<bool>.wait() of a machine waits on; *any is
 * set when one waits on a flag that is no static's. */
static int waited(struct ctx *C, const struct ir_static *g, int *any)
{
	int hit = 0;
	*any = 0;
	for (uint32_t i = 0; i < C->nm; i++)
		for (uint32_t k = 0; k < C->m[i]->S.nfuts; k++) {
			const struct fsrc *s = &C->m[i]->S.futs[k];
			if (s->kind != FS_WAIT)
				continue;
			if (!s->flagglob)
				*any = 1;
			else if (s->flagglob == g)
				hit = 1;
		}
	return hit;
}

/* The static whose address register r of f always holds, or NULL. */
static struct ir_static *glob_of(const struct ir_func *f, uint32_t r)
{
	struct ir_static *g = NULL;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != r)
				continue;
			if (in->op != IR_GLOBAL || (g && g != in->glob))
				return NULL;
			g = in->glob;
		}
	return g;
}

/* gyr prof (docs/prof.md §5): the address of the state polled next into
 * main's task pointer, or 0 after the poll; nothing outside a profiling
 * image, and nothing in a thread program (its statics are its blocks'). */
static void e_prof_task(struct em *E, struct ir_opnd v, span sp)
{
	struct ctx *C = E->C;
	struct ir_program *ir = C->ir;
	if (!ir->p || !ir->p->prof || ir->thread)
		return;
	if (!ir->prof_task) {
		ir->prof_task = ir_static_new(ir, "prof.task", C->usize, IRS_RAM);
		ir->prof_task->var = 1;
	}
	if (v.kind == IRO_REG)
		v = R(e_cast(E, v, C->usize, sp));
	e_store(E, e_global(E, ir->prof_task, sp), v, sp);
}

/* The poll of the instance of dynamic pool T at off. On a host the
 * instance is noted while it runs, off + 1, so that an operation it starts
 * wakes it alone (std.os.wake). */
static void e_poll_at(struct em *E, struct task *T, uint32_t off, span sp)
{
	struct ctx *C = E->C;
	uint32_t st = e_dyn_at(E, T, R(off), sp);
	if (C->curinst)
		e_store(E, e_global(E, C->curinst, sp),
			R(e_op(E, IR_ADD, C->usize, R(off), IMM(1), sp)), sp);
	e_prof_task(E, R(st), sp);
	e_call(E, T->m->st->poll, st, sp);
	e_prof_task(E, IMM(0), sp);
	if (C->curinst)
		e_store(E, e_global(E, C->curinst, sp), IMM(0), sp);
}

/* The poll of every instance of a dynamic pool below its stack's top
 * (docs/stacks.md §11.1): its one waker stands for them all, and each
 * polled instance tests its own condition (a free one returns at once). */
static void e_poll_dyn(struct em *E, struct task *T, span sp)
{
	struct ctx *C = E->C;
	struct ir_program *ir = C->ir;
	uint32_t k = T->dyn - 1;
	uint32_t off = nreg(E, C->usize), head = nblock(E), body = nblock(E), done = nblock(E);
	e_copy(E, off, IMM(ir->ds_base[k]), sp);
	e_br(E, head, sp);
	E->cur = head;
	uint32_t top = e_cast(E, R(e_load(E, e_global(E, ir->ds_top[k], sp), ir->ds_top[k]->ty, sp)),
			      C->usize, sp);
	e_cbr(E, e_op(E, IR_LT, C->tbool, R(off), R(top), sp), body, done, sp);
	E->cur = body;
	e_poll_at(E, T, off, sp);
	e_copy(E, off, R(e_op(E, IR_ADD, C->usize, R(off), IMM(T->isize), sp)), sp);
	e_br(E, head, sp);
	E->cur = done;
}

/* exec.event's instance(): the dynamic instance being polled + 1, 0 when
 * none is; and poll_instance(w, i): the poll of instance i of the pool
 * whose waker is w, when it still lies below its stack's top. */
static void e_instance_builtin(struct em *E, const struct ir_insn *in)
{
	struct ctx *C = E->C;
	struct ir_program *ir = C->ir;
	span sp = in->sp;
	if (in->aux == IRI_INSTANCE) {
		if (in->dst != IR_NONE)
			e_copy(E, in->dst, C->curinst
			       ? R(e_load(E, e_global(E, C->curinst, sp), C->usize, sp)) : IMM(0), sp);
		return;
	}
	uint32_t out = nblock(E);
	for (uint32_t t = 0; C->curinst && t < C->ntasks; t++) {
		struct task *T = C->tasks[t];
		if (!T->dyn || T->main)
			continue;
		uint32_t mine = nblock(E), live = nblock(E), next = nblock(E);
		e_cbr(E, e_op(E, IR_EQ, C->tbool, in->a[0], IMM(T->first), sp), mine, next, sp);
		E->cur = mine;
		uint32_t off = e_op(E, IR_SUB, C->usize, in->a[1], IMM(1), sp);
		struct ir_static *ts = ir->ds_top[T->dyn - 1];
		uint32_t top = e_cast(E, R(e_load(E, e_global(E, ts, sp), ts->ty, sp)), C->usize, sp);
		e_cbr(E, e_op(E, IR_LT, C->tbool, R(off), R(top), sp), live, out, sp);
		E->cur = live;
		e_poll_at(E, T, off, sp);
		e_br(E, out, sp);
		E->cur = next;
	}
	e_br(E, out, sp);
	E->cur = out;
}

/* The call of the poll of slot j of the task table, into register d. */
static void e_poll_slot(struct em *E, uint32_t j, uint32_t d, span sp)
{
	struct ctx *C = E->C;
	for (uint32_t t = 0; t < C->ntasks; t++) {
		struct task *T = C->tasks[t];
		if (T->dyn && !T->main) {
			if (j == T->first) {
				e_poll_dyn(E, T, sp);
				if (d != IR_NONE)
					e_copy(E, d, IMM(0), sp);
				return;
			}
			continue;
		}
		if (j < T->first || j >= T->first + T->slots)
			continue;
		uint32_t st = e_slot(E, T, IMM(j - T->first), sp);
		e_prof_task(E, R(st), sp);
		uint32_t r = e_call(E, T->m->st->poll, st, sp);
		e_prof_task(E, IMM(0), sp);
		if (d != IR_NONE)
			e_copy(E, d, r != IR_NONE ? R(r) : IMM(0), sp);
		return;
	}
	if (d != IR_NONE)
		e_copy(E, d, IMM(0), sp);
}

static uint32_t e_global(struct em *E, struct ir_static *g, span sp)
{
	struct ir_insn in = mk(IR_GLOBAL, sp);
	in.glob = g;
	in.dst = nreg(E, ref_to(E->C, g->ty));
	put(E, &in);
	return in.dst;
}

static uint32_t e_cast(struct em *E, struct ir_opnd v, struct type *t, span sp)
{
	struct ir_insn c = mk(IR_CAST, sp);
	c.a = &v;
	c.n = 1;
	c.dst = nreg(E, t);
	put(E, &c);
	return c.dst;
}

/* The full executor's built-ins (docs/exec.md §14.2), expanded at their
 * call: wake_bits(m) ORs m (cut to the wakers there are) into the ready
 * mask, take_ready() swaps it with 0 and gives it as a u32, tq_when(i),
 * tq_who(i) and their setters read and write entry i of the timer queue.
 * They are in the branch of exec.event that only a program on the full
 * executor lowers. */
static void e_prio_builtin(struct em *E, const struct ir_insn *in);

static void e_full_builtin(struct em *E, const struct ir_insn *in)
{
	struct ctx *C = E->C;
	span sp = in->sp;
	if (!C->rdy) {
		err(C, sp, "%s belongs to the full executor, which this program does not run",
		    ir_intrinsic_name(in->aux));
		return;
	}
	if (in->aux == IRI_TAKE_LEVEL || in->aux == IRI_POLL_LEVEL || in->aux == IRI_PEND_TOP ||
	    in->aux == IRI_LEVELS_START || (in->aux == IRI_WAKE_BITS && C->prio)) {
		e_prio_builtin(E, in);
		return;
	}
	struct type *mt = C->rdy->ty->list[0];
	if (in->aux == IRI_WAKE_BITS || in->aux == IRI_TAKE_READY) {
		uint32_t g = e_global(E, C->rdy, sp);
		if (in->aux == IRI_TAKE_READY) {
			/* The executor calls it with interrupts masked: a load and a
			 * store of 0, which nothing can come between. */
			struct ir_insn ld = mk(IR_INTRINSIC, sp);
			ld.aux = IRI_ATOMIC_LOAD;
			ld.a = (struct ir_opnd[]){R(g)};
			ld.n = 1;
			ld.dst = nreg(E, mt);
			put(E, &ld);
			struct ir_insn st = mk(IR_INTRINSIC, sp);
			st.aux = IRI_ATOMIC_STORE;
			st.a = (struct ir_opnd[]){R(g), IMM(0)};
			st.n = 2;
			put(E, &st);
			if (in->dst != IR_NONE) {
				if (mt == C->u32) {
					e_copy(E, in->dst, R(ld.dst), sp);
				} else {
					struct ir_insn c = mk(IR_CAST, sp);
					c.a = (struct ir_opnd[]){R(ld.dst)};
					c.n = 1;
					c.dst = in->dst;
					put(E, &c);
				}
			}
			return;
		}
		struct ir_insn at = mk(IR_INTRINSIC, sp);
		at.aux = in->aux == IRI_WAKE_BITS ? IRI_ATOMIC_OR : IRI_ATOMIC_SWAP;
		struct ir_opnd ops[2] = {R(g), IMM(0)};
		if (in->aux == IRI_WAKE_BITS) {
			uint64_t all = C->nwakers >= 32 ? 0xFFFFFFFFu : (UINT64_C(1) << C->nwakers) - 1;
			if (in->a[0].kind == IRO_IMM) {
				ops[1] = IMM((int64_t)((uint64_t)in->a[0].imm & all));
			} else {
				uint32_t m = e_op(E, IR_AND, C->u32, in->a[0], IMM((int64_t)all), sp);
				ops[1] = R(mt == C->u32 ? m : e_cast(E, R(m), mt, sp));
			}
		} else {
			at.dst = nreg(E, mt);
		}
		at.a = ops;
		at.n = 2;
		put(E, &at);
		if (in->aux == IRI_TAKE_READY && in->dst != IR_NONE) {
			if (mt == C->u32) {
				e_copy(E, in->dst, R(at.dst), sp);
			} else {
				struct ir_insn c = mk(IR_CAST, sp);
				c.a = (struct ir_opnd[]){R(at.dst)};
				c.n = 1;
				c.dst = in->dst;
				put(E, &c);
			}
		}
		return;
	}
	int when = in->aux == IRI_TQ_WHEN || in->aux == IRI_TQ_SET_WHEN;
	struct ir_static *s = when ? C->tqwhen : C->tqwho;
	uint32_t g = e_global(E, s, sp);
	struct ir_opnd ix = in->a[0];
	if (ix.kind == IRO_REG)
		ix = R(e_cast(E, ix, C->usize, sp));
	struct ir_insn el = mk(IR_ELEM, sp);
	el.a = (struct ir_opnd[]){R(g), ix};
	el.n = 2;
	el.dst = nreg(E, ref_to(C, s->ty->a));
	put(E, &el);
	if (in->aux == IRI_TQ_WHEN || in->aux == IRI_TQ_WHO) {
		struct ir_insn l = mk(IR_LOAD, sp);
		l.space = IRS_RAM;
		l.a = (struct ir_opnd[]){R(el.dst)};
		l.n = 1;
		l.dst = in->dst != IR_NONE ? in->dst : nreg(E, s->ty->a);
		put(E, &l);
	} else {
		e_store(E, el.dst, in->a[1], sp);
	}
}

/* ---- the priority executors (docs/exec.md §15) ---------------------------- */

/* A store of v into the System Control Space word at addr (the NVIC's and
 * the SCB's, ARMv6-M and ARMv8-M alike). */
static void e_scs(struct em *E, uint32_t addr, uint32_t v, const char *name, span sp)
{
	struct ir_insn st = mk(IR_STORE, sp);
	st.space = IRS_IO;
	st.a = (struct ir_opnd[]){IMM(addr), IMM(v)};
	st.n = 2;
	st.name = name;
	put(E, &st);
}

/* Pends executor e's software interrupt: PendSV through ICSR.PENDSVSET,
 * an external interrupt n through NVIC_ISPR. */
static void e_pend(struct em *E, int e, span sp)
{
	const struct mf_executor *x = &E->C->ir->p->manifest->executors[e - 1];
	if (x->vector == 13) {
		e_scs(E, 0xE000ED04u, UINT32_C(1) << 28, "ICSR", sp);
	} else {
		uint32_t n = x->vector - 15;
		e_scs(E, 0xE000E200u + 4 * (n / 32), UINT32_C(1) << (n % 32), "NVIC_ISPR", sp);
	}
}

/* The highest priority executor the program has (1 high, else 2 mid). */
static int top_level(const struct ctx *C)
{
	return C->inst[1].rdy ? 1 : 2;
}

static void e_prio_builtin(struct em *E, const struct ir_insn *in)
{
	struct ctx *C = E->C;
	span sp = in->sp;
	if (!C->prio) {
		err(C, sp, "%s belongs to the priority executors, which this program does not have",
		    ir_intrinsic_name(in->aux));
		return;
	}
	const struct manifest *m = C->ir->p->manifest;
	int e = in->n && in->a[0].kind == IRO_IMM ? (int)in->a[0].imm : 0;
	if ((in->aux == IRI_TAKE_LEVEL || in->aux == IRI_POLL_LEVEL) &&
	    (e < 1 || e >= EXEC_MAX_LEVELS || !C->inst[e].rdy)) {
		err(C, sp, "%s of executor %d, which the program does not have",
		    ir_intrinsic_name(in->aux), e);
		return;
	}
	switch (in->aux) {
	case IRI_WAKE_BITS: {
		/* Each executor's bits of m into its mask; a priority executor
		 * whose bits are there is pended, so its tasks run before what
		 * the interrupt or the lower executor was doing goes on. */
		struct ir_opnd mo = in->a[0];
		for (int k = 0; k < EXEC_MAX_LEVELS; k++) {
			struct inst *I = &C->inst[k];
			if (!I->rdy || !I->mask)
				continue;
			struct type *mt = I->rdy->ty->list[0];
			struct ir_opnd x;
			if (mo.kind == IRO_IMM) {
				uint64_t v = (uint64_t)mo.imm & I->mask;
				if (!v)
					continue;
				x = IMM((int64_t)v);
			} else {
				uint32_t r = e_op(E, IR_AND, C->u32, mo, IMM((int64_t)I->mask), sp);
				x = R(mt == C->u32 ? r : e_cast(E, R(r), mt, sp));
			}
			uint32_t g = e_global(E, I->rdy, sp);
			struct ir_insn at = mk(IR_INTRINSIC, sp);
			at.aux = IRI_ATOMIC_OR;
			at.a = (struct ir_opnd[]){R(g), x};
			at.n = 2;
			put(E, &at);
			if (!k)
				continue;
			if (mo.kind == IRO_IMM) {
				e_pend(E, k, sp);
				continue;
			}
			uint32_t yes = nblock(E), join = nblock(E);
			e_cbr(E, e_op(E, IR_NE, C->tbool, x, IMM(0), sp), yes, join, sp);
			E->cur = yes;
			e_pend(E, k, sp);
			e_br(E, join, sp);
			E->cur = join;
		}
		return;
	}
	case IRI_TAKE_LEVEL: {
		/* An interrupt may set bits at any time: one atomic swap. */
		struct ir_static *s = C->inst[e].rdy;
		struct type *mt = s->ty->list[0];
		struct ir_insn at = mk(IR_INTRINSIC, sp);
		at.aux = IRI_ATOMIC_SWAP;
		at.a = (struct ir_opnd[]){R(e_global(E, s, sp)), IMM(0)};
		at.n = 2;
		at.dst = nreg(E, mt);
		put(E, &at);
		if (in->dst != IR_NONE) {
			if (mt == C->u32)
				e_copy(E, in->dst, R(at.dst), sp);
			else {
				struct ir_insn c = mk(IR_CAST, sp);
				c.a = (struct ir_opnd[]){R(at.dst)};
				c.n = 1;
				c.dst = in->dst;
				put(E, &c);
			}
		}
		return;
	}
	case IRI_POLL_LEVEL: {
		/* For each of executor e's wakers whose bit m has, in waker
		 * order: the waker being polled, then its poll. */
		if (!C->setcur) {
			err(C, sp, "poll_level needs exec.event.set_current");
			return;
		}
		for (uint32_t j = 0; j < C->nwakers && j < 32; j++) {
			if (!(C->inst[e].mask >> j & 1))
				continue;
			uint32_t yes = nblock(E), no = nblock(E);
			uint32_t b = e_op(E, IR_AND, C->u32, in->a[1], IMM((int64_t)(UINT32_C(1) << j)), sp);
			e_cbr(E, e_op(E, IR_NE, C->tbool, R(b), IMM(0), sp), yes, no, sp);
			E->cur = yes;
			struct ir_insn sc = mk(IR_CALL, sp);
			sc.callee = C->setcur;
			sc.a = (struct ir_opnd[]){IMM(j)};
			sc.n = 1;
			put(E, &sc);
			e_poll_slot(E, j, IR_NONE, sp);
			e_br(E, no, sp);
			E->cur = no;
		}
		return;
	}
	case IRI_PEND_TOP:
		e_pend(E, top_level(C), sp);
		return;
	case IRI_LEVELS_START: {
		/* Each priority executor's priority (SHPR3 for PendSV, NVIC_IPR for
		 * an interrupt) and an interrupt's enable bit: whole words, which
		 * hold their reset 0 still (the executor's set-up runs first). */
		struct scsw { uint32_t addr, v; const char *name; } w[2 * MF_MAX_EXECUTORS];
		uint32_t nw = 0;
		for (int k = 1; k < EXEC_MAX_LEVELS; k++) {
			if (!C->inst[k].rdy)
				continue;
			const struct mf_executor *x = &m->executors[k - 1];
			uint32_t at[2], v[2], n = 0;
			const char *nm[2];
			if (x->vector == 13) {
				at[n] = 0xE000ED20u, v[n] = (uint32_t)x->priority << 16, nm[n++] = "SHPR3";
			} else {
				uint32_t q = x->vector - 15;
				at[n] = 0xE000E400u + 4 * (q / 4), v[n] = (uint32_t)x->priority << (8 * (q % 4));
				nm[n++] = "NVIC_IPR";
				at[n] = 0xE000E100u + 4 * (q / 32), v[n] = UINT32_C(1) << (q % 32);
				nm[n++] = "NVIC_ISER";
			}
			for (uint32_t i = 0; i < n; i++) {
				uint32_t j = 0;
				while (j < nw && w[j].addr != at[i])
					j++;
				if (j == nw)
					w[nw++] = (struct scsw){at[i], 0, nm[i]};
				w[j].v |= v[i];
			}
		}
		for (uint32_t j = 0; j < nw; j++)
			e_scs(E, w[j].addr, w[j].v, w[j].name, sp);
		return;
	}
	default:
		return;
	}
}

/* Rewrites the executor's built-ins in every function: slots() is the
 * number of task slots, poll(j) a call of slot j's poll function (a chain
 * of tests when j is not a constant), and a store of true into a flag
 * some task waits on is followed by wake(). */
static void exec_rewrite(struct ctx *C)
{
	struct ir_program *ir = C->ir;
	for (uint32_t fi = 0; fi < ir->nfuncs; fi++) {
		struct ir_func *f = ir->funcs[fi];
		if (!(f->flags & IRF_LOWERED))
			continue;
		struct em E = {C, f, f, NULL, 0, NULL, NULL, NULL, 0, NULL, NULL};
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				struct ir_insn in = f->blocks[b].ins[i];
				int any = 0;
				if (in.op == IR_INTRINSIC && (in.aux == IRI_SLOTS || in.aux == IRI_TOP)) {
					if (in.aux == IRI_TOP && !C->prio)
						err(C, in.sp, "top belongs to the priority executors, which this "
						    "program does not have");
					struct ir_insn c = mk(IR_COPY, in.sp);
					c.a = arena_alloc(&ir->a, sizeof *c.a);
					c.a[0] = IMM(in.aux == IRI_TOP ? (uint32_t)top_level(C)
						     : C->full ? C->nwakers : C->nslots);
					c.n = 1;
					c.dst = in.dst;
					f->blocks[b].ins[i] = c;
					continue;
				}
				/* not in wake() itself, whose own store of its flag would call
				 * it again */
				int store = in.op == IR_INTRINSIC && in.aux == IRI_ATOMIC_STORE && C->wake &&
					    f != C->wake && !(in.a[1].kind == IRO_IMM && in.a[1].imm == 0) &&
					    in.a[0].kind == IRO_REG && in.a[0].reg < f->nregs &&
					    f->regs[in.a[0].reg].ty->kind == TY_REF &&
					    f->regs[in.a[0].reg].ty->a->kind == TY_OPAQUE &&
					    f->regs[in.a[0].reg].ty->a->n == 1 &&
					    f->regs[in.a[0].reg].ty->a->list[0]->kind == TY_BOOL;
				if (store) {
					struct ir_static *g = glob_of(f, in.a[0].reg);
					int hit = waited(C, g, &any);
					store = hit || any;
				}
				int fx = in.op == IR_INTRINSIC &&
					 (in.aux == IRI_WAKE_BITS || in.aux == IRI_TAKE_READY ||
					  in.aux == IRI_TQ_WHEN || in.aux == IRI_TQ_SET_WHEN ||
					  in.aux == IRI_TQ_WHO || in.aux == IRI_TQ_SET_WHO ||
					  in.aux == IRI_TAKE_LEVEL || in.aux == IRI_POLL_LEVEL ||
					  in.aux == IRI_PEND_TOP || in.aux == IRI_LEVELS_START ||
					  in.aux == IRI_INSTANCE || in.aux == IRI_POLL_INSTANCE);
				if (!(in.op == IR_INTRINSIC && in.aux == IRI_POLL) && !store && !fx)
					continue;
				/* Split: the rest of the block goes on in cont. */
				uint32_t cont = ir_block_new(ir, f);
				struct ir_block *bb = &f->blocks[b];
				for (uint32_t k = i + 1; k < bb->n; k++)
					ir_append(ir, f, cont, &bb->ins[k]);
				bb->n = i;
				E.cur = b;
				if (fx && (in.aux == IRI_INSTANCE || in.aux == IRI_POLL_INSTANCE)) {
					e_instance_builtin(&E, &in);
				} else if (fx) {
					e_full_builtin(&E, &in);
				} else if (store) {
					ir_append(ir, f, b, &in);
					e_hook(&E, C->wake, IMM(0), in.sp);
				} else if (in.a[0].kind == IRO_IMM && C->prio &&
					   (in.a[0].imm >= 32 || !(C->inst[0].mask >> in.a[0].imm & 1))) {
					/* thread mode's loop polls its own wakers only (§15) */
					if (in.dst != IR_NONE)
						e_copy(&E, in.dst, IMM(0), in.sp);
				} else if (in.a[0].kind == IRO_IMM) {
					e_poll_slot(&E, (uint32_t)in.a[0].imm, in.dst, in.sp);
				} else {
					for (uint32_t j = 0; j < C->nslots; j++) {
						uint32_t yes = ir_block_new(ir, f), no = ir_block_new(ir, f);
						e_cbr(&E, e_op(&E, IR_EQ, C->tbool, in.a[0], IMM(j), in.sp), yes, no,
						      in.sp);
						E.cur = yes;
						e_poll_slot(&E, j, in.dst, in.sp);
						e_br(&E, cont, in.sp);
						E.cur = no;
					}
					if (in.dst != IR_NONE)
						e_copy(&E, in.dst, IMM(0), in.sp);
				}
				e_br(&E, cont, in.sp);
				break;   /* the rest is cont, a later block */
			}
		ir_prune(ir, f);
	}
}

static void build_cancel(struct ctx *C, struct mach *M)
{
	struct ir_func *K = M->st->cancel;
	struct em E = {C, K, M->f, NULL, 0, NULL, NULL, NULL, 0, M, &M->S};
	span sp = M->f->sp;
	int32_t *flds = arena_alloc(&C->a, (ASYNC_MAX_FIELDS + IR_MAX_ARGS) * sizeof *flds);
	E.cur = nblock(&E);
	uint32_t tp, tag, s = e_state(&E, 0, &tp, &tag, sp, M->st);
	uint32_t idle = nblock(&E);
	for (int32_t p = -1; p < (int32_t)M->npts; p++) {
		uint32_t n = closes_at(M, p, flds), nc = 0;
		for (uint32_t k = 0; p >= 0 && k < M->pts[p].ncancels; k++)
			nc += M->S.futs[M->pts[p].cancels[k]].g->glue;
		if (!n && !nc)
			continue;
		span psp = p < 0 ? sp : M->pts[p].term->sp;
		uint32_t glue = nblock(&E), next = nblock(&E);
		e_cbr(&E, e_op(&E, IR_EQ, C->tbool, R(s), IMM(p < 0 ? ASYNC_START : ASYNC_POINT0 + p),
			       psp), glue, next, psp);
		E.cur = glue;
		for (uint32_t k = 0; p >= 0 && k < M->pts[p].ncancels; k++) {
			const struct fsrc *f = &M->S.futs[M->pts[p].cancels[k]];
			if (f->g->st->cancel)
				e_call(&E, f->g->st->cancel, e_field(&E, 0, M->st, f->field, psp), psp);
		}
		for (uint32_t k = 0; k < n; k++)
			e_close(&E, e_field(&E, 0, M->st, flds[k], psp), M->fl[flds[k]].ty, psp, 0);
		e_br(&E, idle, psp);
		E.cur = next;
	}
	e_br(&E, idle, sp);
	E.cur = idle;
	e_store(&E, tp, IMM(ASYNC_IDLE), sp);
	e_ret(&E, 0, 0, sp);
	K->flags |= IRF_LOWERED;
	dce(C, K);
	ir_prune(C->ir, K);
}

/* A plain function that makes futures, blocks, spawns or cancels:
 * rebuilt in place. */
static void build_plain(struct ctx *C, struct ir_func *f, struct fscan *S)
{
	struct ir_func tmp;
	memset(&tmp, 0, sizeof tmp);
	struct em E = {C, &tmp, f, f->blocks, f->nblocks, NULL, NULL, NULL, 0, NULL, S};
	copy_tables(&E);
	E.bmap = arena_alloc(&C->a, f->nblocks * sizeof *E.bmap);
	for (uint32_t b = 0; b < f->nblocks; b++)
		E.bmap[b] = nblock(&E);
	body(&E);
	f->regs = tmp.regs;
	f->nregs = tmp.nregs;
	f->capregs = tmp.capregs;
	f->slots = tmp.slots;
	f->nslots = tmp.nslots;
	f->capslots = tmp.capslots;
	f->blocks = tmp.blocks;
	f->nblocks = tmp.nblocks;
	f->capblocks = tmp.capblocks;
	dce(C, f);
	ir_prune(C->ir, f);
}

static struct ir_func *new_fn(struct ctx *C, struct mach *M, const char *suffix, struct type *ret)
{
	struct ir_func *g = arena_alloc(&C->ir->a, sizeof *g);
	g->name = pname(C, "%s.%s", M->f->name, suffix);
	name_taken(C, g->name, M->f->sp);
	g->ret = ret;
	g->sp = M->f->sp;
	g->nparams = 1;
	/* #[ram] async fn: its poll function in SRAM; a flash reference
	 * passed in: it may read any flash constant (docs/passes.md §3) */
	g->flags = M->f->flags & (IRF_RAM | IRF_FLASHREF);
	g->byval = arena_alloc(&C->ir->a, 1);
	ir_reg_new(C->ir, g, ref_to(C, M->st->ty), "s");
	return g;
}

/* ---- 8. the pass ------------------------------------------------------------ */

static void report(struct ctx *C)
{
	struct ir_program *ir = C->ir;
	if (!ir->log)
		return;
	int32_t *flds = arena_alloc(&C->a, (ASYNC_MAX_FIELDS + IR_MAX_ARGS) * sizeof *flds);
	for (uint32_t i = 0; i < C->nm; i++) {
		struct mach *M = C->m[i];
		vlog(ir, "async: %s: state %u %s, %u %s%s\n", M->f->name, M->st->size,
		     plural(M->st->size, "byte", "bytes"), M->npts, plural(M->npts, "point", "points"),
		     M->st->cancel ? "; cancel function" : "");
		for (uint32_t p = 0; p < M->npts; p++) {
			const struct point *pt = &M->pts[p];
			uint32_t line = 0, col = 0;
			diag_line_col(pt->term->sp.file, pt->term->sp.start, &line, &col);
			const struct source_file *sf = diag_file(pt->term->sp.file);
			vlog(ir, "async:   point %u (tag %u) at %s:%u:%u: holds", p, ASYNC_POINT0 + p,
			     sf ? sf->name : "?", line, col);
			int any = 0;
			for (uint32_t r = 0; r < M->f->nregs; r++)
				if (bit(pt->live, r) && M->regfield[r] >= 0 && M->remat[r] != RM_BYVAL) {
					vlog(ir, "%s %s", any ? "," : "", M->fl[M->regfield[r]].name);
					any = 1;
				}
			if (!any)
				vlog(ir, " -");
			uint32_t n = closes_at(M, (int32_t)p, flds);
			for (uint32_t k = 0; k < n; k++)
				vlog(ir, "%s %s", k ? "," : "; affine", M->fl[flds[k]].name);
			vlog(ir, "\n");
		}
	}
	if (!C->ntasks)
		return;
	uint32_t bytes = 0;
	vlog(ir, "async: tasks:");
	for (uint32_t t = 0; t < C->ntasks; t++) {
		const struct task *T = C->tasks[t];
		bytes += T->slots * T->m->st->size;
		vlog(ir, "%s %s %u %s", t ? "," : "", T->m->f->name, T->slots,
		     plural(T->slots, "slot", "slots"));
	}
	vlog(ir, "; %u of %d slots, %u %s\n", C->nslots, ASYNC_MAX_TASKS, bytes,
	     plural(bytes, "byte", "bytes"));
}

/* ---- .block() and direct awaits of immediate calls (§10) ----------------- */

/* Does g, an async function, finish at its first poll whatever happens:
 * no await, select, spawn, cancel, nested future, wait or block in it?
 * And does its result come back as a call's would: none, a scalar, or an
 * aggregate through its sret parameter (a Result), which the block's
 * destination becomes? */
static int never_suspends(const struct ir_func *g)
{
	if (!(g->flags & IRF_ASYNC) || !(g->flags & IRF_LOWERED) || (g->flags & IRF_FAILED) ||
	    g->nawait)
		return 0;
	const struct type *r = g->ret;
	if (!g->sret && r && r->kind != TY_UNIT && r->kind != TY_INT && r->kind != TY_BOOL &&
	    r->kind != TY_UNITQ && r->kind != TY_REF)
		return 0;
	for (uint32_t b = 0; b < g->nblocks; b++)
		for (uint32_t i = 0; i < g->blocks[b].n; i++) {
			const struct ir_insn *in = &g->blocks[b].ins[i];
			if ((ir_op_flags(in->op) & IR_ASYNC) ||
			    (in->op == IR_INTRINSIC && (in->aux == IRI_BLOCK || in->aux == IRI_WAIT ||
							in->aux == IRI_PENDING || in->aux == IRI_SLOTS ||
							in->aux == IRI_POLL)))
				return 0;
		}
	return 1;
}

static uint32_t reg_uses(const struct ir_func *f, uint32_t r)
{
	uint32_t n = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				n += in->a[k].kind == IRO_REG && in->a[k].reg == r;
			n += in->sret == r;
		}
	return n;
}

/* Is the instruction at f's block b, index i, `block(%f)` right after
 * `%f = future @G(...)`, %f used nowhere else, G never suspending? */
static struct ir_func *plain_block(const struct ir_func *f, uint32_t b, uint32_t i)
{
	const struct ir_block *bl = &f->blocks[b];
	const struct ir_insn *in = &bl->ins[i], *fu = i ? &bl->ins[i - 1] : NULL;
	if (in->op != IR_INTRINSIC || in->aux != IRI_BLOCK || in->n != 1 ||
	    in->a[0].kind != IRO_REG || !fu || fu->op != IR_FUTURE || fu->dst != in->a[0].reg ||
	    !fu->callee || !never_suspends(fu->callee) || reg_uses(f, fu->dst) != 1)
		return NULL;
	return fu->callee;
}

/* The leaf-wait inliner handles scalars. An immediately awaited status
 * (e.g. a statically dispatched bus returning Result<(), E>) can use the same
 * calling convention as .block(): the resume block starts with just the
 * result address, if needed, and the take. Move the call to that take
 * only if the future has no other use and no instruction intervenes. */
static struct ir_insn *plain_take(struct ir_func *f, uint32_t b, uint32_t i)
{
	struct ir_block *bl = &f->blocks[b];
	struct ir_insn *fu = &bl->ins[i];
	if (fu->op != IR_FUTURE || !fu->callee || !fu->callee->sret || i + 2 != bl->n ||
	    fu->callee->ret->kind != TY_RESULT || fu->callee->ret->a->kind != TY_UNIT)
		return NULL;
	struct ir_insn *ap = &bl->ins[i + 1];
	if (ap->op != IR_AWAIT_POINT || ap->n != 1 || ap->a[0].kind != IRO_REG ||
	    ap->a[0].reg != fu->dst || ap->nsucc != 1 || !never_suspends(fu->callee))
		return NULL;
	struct ir_block *r = &f->blocks[ap->succ[0]];
	uint32_t k = r->n && r->ins[0].op == IR_ADDR;
	if (k >= r->n)
		return NULL;
	struct ir_insn *take = &r->ins[k];
	if (take->op != IR_AWAIT_TAKE || take->sret == IR_NONE || take->n != 1 ||
	    take->a[0].kind != IRO_REG || take->a[0].reg != fu->dst || reg_uses(f, fu->dst) != 2)
		return NULL;
	return take;
}

/* doc.pdf: "Code without an executor, and tests, call rx.read().block(),
 * which spins on the spot". When the function blocked on finishes at its
 * first poll (§10), the future and the block are the plain call: no state
 * slot, no poll. Do this only when every use is such a block or a direct
 * status await (plain_take), so no caller needs the state machine.
 * gyr size --traps lists the block all the same (it reads the IR before
 * this pass). Returns the number of calls simplified. */
static uint32_t plain_calls(struct ir_program *ir)
{
	uint32_t nf = ir->nfuncs, made = 0;
	if (!nf)
		return 0;
	/* `%f = future ; %d = addr $s ; block(%f) -> [%d]`, the destination of
	 * an aggregate result made between them, is the same with the addr
	 * first: it does not read %f. */
	for (uint32_t i = 0; i < nf; i++) {
		struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; f->flags & IRF_LOWERED && b < f->nblocks; b++) {
			struct ir_block *bl = &f->blocks[b];
			for (uint32_t k = 2; k < bl->n; k++) {
				struct ir_insn *in = &bl->ins[k], *ad = &bl->ins[k - 1], *fu = &bl->ins[k - 2];
				if (in->op == IR_INTRINSIC && in->aux == IRI_BLOCK && ad->op == IR_ADDR &&
				    fu->op == IR_FUTURE && fu->callee && never_suspends(fu->callee) &&
				    in->sret == ad->dst && in->n == 1 &&
				    in->a[0].kind == IRO_REG && in->a[0].reg == fu->dst) {
					struct ir_insn t = *ad;
					*ad = *fu;
					*fu = t;
				}
			}
		}
	}
	/* Per function: its futures, and how many can be plain calls. */
	arena ta = {0};
	uint32_t *futs = arena_alloc(&ta, nf * sizeof *futs), *plain = arena_alloc(&ta, nf * sizeof *plain);
	memset(futs, 0, nf * sizeof *futs);
	memset(plain, 0, nf * sizeof *plain);
	for (uint32_t i = 0; i < nf; i++)
		ir->funcs[i]->mark = i;
	for (uint32_t i = 0; i < nf; i++) {
		struct ir_func *f = ir->funcs[i];
		if (!(f->flags & IRF_LOWERED))
			continue;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *in = &f->blocks[b].ins[k];
				if ((in->op == IR_FUTURE || in->op == IR_SPAWN) && in->callee)
					futs[in->callee->mark]++;
				struct ir_func *g = plain_block(f, b, k);
				if (g)
					plain[g->mark]++;
				if (plain_take(f, b, k))
					plain[in->callee->mark]++;
			}
	}
	for (uint32_t i = 0; i < nf; i++) {
		struct ir_func *f = ir->funcs[i];
		if (!(f->flags & IRF_LOWERED))
			continue;
		for (uint32_t b = 0; b < f->nblocks; b++) {
			struct ir_block *bl = &f->blocks[b];
			for (uint32_t k = 0; k < bl->n; k++) {
				struct ir_insn *take = plain_take(f, b, k);
				if (take) {
					struct ir_insn *fu = &bl->ins[k];
					uint32_t j = fu->callee->mark;
					if (plain[j] == futs[j]) {
						fu->op = IR_CALL;
						fu->dst = IR_NONE;
						fu->sret = take->sret;
						*take = *fu;
						*fu = mk(IR_BR, fu[1].sp);
						fu->succ = fu[1].succ;
						fu->nsucc = 1;
						bl->n--;
						if (f->nawait)
							f->nawait--;
						made++;
					}
					continue;
				}
				struct ir_func *g = plain_block(f, b, k);
				if (!g || plain[g->mark] != futs[g->mark])
					continue;
				struct ir_insn *fu = &bl->ins[k - 1];
				fu->op = IR_CALL;
				fu->dst = bl->ins[k].dst;
				fu->sret = bl->ins[k].sret;   /* an aggregate result: the block's destination */
				memmove(&bl->ins[k], &bl->ins[k + 1], (bl->n - k - 1) * sizeof *bl->ins);
				bl->n--;
				k--;
				made++;
			}
		}
	}
	for (uint32_t i = 0; i < nf; i++)
		if (futs[i] && plain[i] == futs[i])
			ir->funcs[i]->flags &= ~(uint32_t)IRF_ASYNC;
	arena_free(&ta);
	if (made)
		vlog(ir, "async: %u immediate blocks or awaits made calls\n", made);
	return made;
}

int pass_async(struct ir_program *ir)
{
	/* A function whose only blocks were such calls is one too, once they
	 * are calls: again until nothing changes (each round makes at least
	 * one block a call, so at most as many rounds as blocks). */
	while (plain_calls(ir))
		;
	struct ctx Cx;
	struct ctx *C = &Cx;
	memset(C, 0, sizeof *C);
	C->ir = ir;
	C->u8 = t_int(C, "u8", 8);
	C->u32 = t_int(C, "u32", 32);
	C->usize = t_int(C, "usize", TARGET_USIZE_BITS);
	C->hidx = TARGET_USIZE_BITS == 64 ? t_int(C, "u16", 16) : C->u8;
	/* async fn main runs on the full executor (docs/exec.md §14) */
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		if ((ir->funcs[i]->flags & IRF_START) && ir->p->exec_full)
			C->full = 1;
	/* priority executors (docs/exec.md §15): calls_check has refused them
	 * anywhere but on the full executor of a part that names their vectors */
	C->prio = C->full && ir->p->exec_levels != 0;
	/* [std] tick (docs/exec.md §14.4): what the part's timer can make. An
	 * AVR's tick is Timer0's overflow, 256 counts of the clock divided by
	 * 8, 64, 256 or 1024 (both executors); on a Cortex-M part the micro
	 * executor's tick is an alarm every tick of the 1 µs count, at least
	 * 10 µs apart, and the full executor's clock is that count itself. */
	for (uint32_t i = 0; i < ir->nfuncs && ir->p->cfg.tick_us; i++) {
		if (!(ir->funcs[i]->flags & IRF_START))
			continue;
		int arm = ir->p->family && (!strcmp(ir->p->family, "arm") || !strcmp(ir->p->family, "nrf"));
		uint64_t us = ir->p->cfg.tick_us, hz = ir->p->manifest ? ir->p->manifest->clock_hz : 0;
		if (arm && C->full && us != 1) {
			err(C, ir->p->cfg.tick_sp, "[std] tick: the full executor counts the part's 1 µs "
			    "timer and its alarm interrupts only at a deadline, so a coarser tick would "
			    "save nothing and lose resolution; tick = \"1us\" is the one tick here "
			    "(docs/stdlib.md)");
		} else if (arm && !C->full && us < 10) {
			err(C, ir->p->cfg.tick_sp, "[std] tick: the micro executor's tick is an alarm "
			    "every tick, and one under 10us would leave the core no time between them; "
			    "tick = \"10us\" to \"1s\" (docs/stdlib.md)");
		} else if (!arm && hz) {
			static const uint32_t pre[4] = {8, 64, 256, 1024};
			int ok = 0;
			char list[160];
			size_t len = 0;
			list[0] = 0;
			for (int k = 0; k < 4; k++) {
				uint64_t num = 256000000ull * pre[k];
				ok |= us * hz == num;
				if (num % hz == 0)
					len += (size_t)snprintf(list + len, sizeof list - len, "%s\"%lluus\"",
								len ? (k == 3 ? " or " : ", ") : "",
								(unsigned long long)(num / hz));
			}
			if (!ok)
				err(C, ir->p->cfg.tick_sp, "[std] tick: the %s at %llu Hz counts Timer0's "
				    "overflow, 256 counts of its clock divided by 8, 64, 256 or 1024: tick = "
				    "%s (docs/stdlib.md)", ir->p->manifest->name,
				    (unsigned long long)hz, len ? list : "none of them in whole microseconds");
		}
		break;
	}
	C->ram = intern_cstr(&ir->p->names, "ram");
	{
		struct type k = {.kind = TY_BOOL};
		C->tbool = type_intern(&k);
	}
	uint32_t nfuncs = ir->nfuncs;
	struct ir_func **funcs = arena_alloc(&C->a, (nfuncs ? nfuncs : 1) * sizeof *funcs);
	if (nfuncs)
		memcpy(funcs, ir->funcs, nfuncs * sizeof *funcs);
	C->m = arena_alloc(&C->a, (nfuncs ? nfuncs : 1) * sizeof *C->m);
	for (uint32_t i = 0; i < nfuncs; i++) {
		funcs[i]->mark = 0;
		if ((funcs[i]->flags & IRF_ASYNC) && (funcs[i]->flags & IRF_LOWERED)) {
			struct mach *M = arena_alloc(&C->a, sizeof *M);
			M->f = funcs[i];
			C->m[C->nm++] = M;
			funcs[i]->mark = C->nm;
		}
	}
	/* A handle is a slot index of one function's spawns, traced in that
	 * function (§6): one in a static cannot be. */
	for (uint32_t i = 0; i < ir->nstatics; i++)
		if (has_handle(ir->statics[i]->ty, 0))
			err(C, ir->statics[i]->sp, "a handle in a static %s", unsupported);
	/* 3: each machine; then each plain function's futures and handles. */
	for (uint32_t i = 0; i < C->nm; i++)
		if (analyse(C, C->m[i]))
			C->m[i]->bad = 1;
	struct fscan *scans = arena_alloc(&C->a, (nfuncs ? nfuncs : 1) * sizeof *scans);
	for (uint32_t i = 0; i < nfuncs; i++) {
		struct mach *M = mach_of(C, funcs[i]);
		if (M)
			scans[i] = M->S;
		else if (funcs[i]->flags & IRF_LOWERED)
			scan_fn(C, funcs[i], &scans[i]);
	}
	if (C->errors)
		goto out;
	/* 4: states, callees first. */
	if (states(C))
		goto out;
	/* A machine that only the micro executor polls (a task no future
	 * awaits or blocks on) gives nothing back: the executor does not look
	 * (docs/exec.md §2). */
	int executor = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		executor |= (ir->funcs[i]->flags & IRF_START) != 0;
	for (uint32_t i = 0; i < C->nm; i++) {
		int nested = !executor;
		for (uint32_t j = 0; j < nfuncs && !nested; j++)
			for (uint32_t k = 0; k < scans[j].nfuts && !nested; k++)
				nested = scans[j].futs[k].kind == FS_NESTED && scans[j].futs[k].g == C->m[i];
		struct type *u = NULL;
		if (!nested) {
			struct type k = {.kind = TY_UNIT};
			u = type_intern(&k);
		}
		C->m[i]->st->poll = new_fn(C, C->m[i], "poll", nested ? C->tbool : u);
	}
	if (C->errors)
		goto out;
	/* 5, 6: tasks, cancellation, closers. */
	if (tasks(C, funcs, nfuncs))
		goto out;
	mark_cancels(C, funcs, nfuncs, scans);
	find_glue(C);
	for (uint32_t i = 0; i < C->nm; i++)
		if (C->m[i]->needed && C->m[i]->glue) {
			struct type k = {.kind = TY_UNIT};
			C->m[i]->st->cancel = new_fn(C, C->m[i], "cancel", type_intern(&k));
		}
	if (C->errors || check_closers(C) || diag_error_count())
		goto out;
	/* What the closers reach, lowered now; none of it may be async. */
	for (uint32_t i = nfuncs; i < ir->nfuncs; i++) {
		struct ir_func *g = ir->funcs[i];
		if (ir_lower_body(ir, g) == 0) {
			struct fscan S;
			memset(&S, 0, sizeof S);
			if ((g->flags & IRF_ASYNC) || (scan_fn(C, g, &S) == 0 && S.busy))
				err(C, g->sp, "a closer that reaches async code (%s) %s", g->name,
				    unsupported);
		}
	}
	if (C->errors || diag_error_count())
		goto out;
	/* The micro executor's hooks, when the program runs on it. */
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		if (ir->funcs[i]->flags & IRF_START) {
			C->executor = 1;
			C->ready = exec_hook(C, "ready");
			C->wake = exec_hook(C, "wake");
			C->main_end = exec_hook(C, "main_end");
		}
	if (block_hooks(C, funcs, nfuncs, scans) != 0)
		goto out;
	/* What the hooks call, lowered now (exec.event.spin calls latch on a
	 * Cortex-M part, tick_start the manifest's exec_tick): a function
	 * without a body would be a call into nothing. */
	for (uint32_t i = nfuncs; i < ir->nfuncs; i++) {
		struct ir_func *g = ir->funcs[i];
		if (g->flags & (IRF_LOWERED | IRF_FAILED))
			continue;
		if (g->ntargs || g->nspaces)
			err(C, g->sp, "the instance %s, which the executor's hooks need, %s", g->name,
			    unsupported);
		else
			ir_lower_body(ir, g);
	}
	if (C->errors || diag_error_count())
		goto out;
	auto_starts(C, funcs, nfuncs, scans);
	if (diag_error_count())
		goto out;
	/* 7: code. */
	for (uint32_t i = 0; i < C->nm; i++) {
		build_poll(C, C->m[i]);
		if (C->m[i]->st->cancel)
			build_cancel(C, C->m[i]);
	}
	for (uint32_t i = 0; i < nfuncs; i++)
		if (!mach_of(C, funcs[i]) && scans[i].busy)
			build_plain(C, funcs[i], &scans[i]);
	/* The program: each machine's functions where the async fn was. */
	{
		uint32_t total = ir->nfuncs + C->nm;
		struct ir_func **nf = arena_alloc(&ir->a, total * sizeof *nf);
		uint32_t n = 0;
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			struct mach *M = i < nfuncs ? mach_of(C, ir->funcs[i]) : NULL;
			if (!M) {
				nf[n++] = ir->funcs[i];
				continue;
			}
			nf[n++] = M->st->poll;
			if (M->st->cancel)
				nf[n++] = M->st->cancel;
		}
		/* async fn main's poll is an entry point; on the micro executor
		 * run calls it instead (docs/exec.md §2). */
		uint32_t ne = 0;
		for (uint32_t i = 0; i < ir->nentries; i++) {
			struct mach *M = mach_of(C, ir->entries[i]);
			if (M && C->ready)
				continue;
			ir->entries[ne++] = M ? M->st->poll : ir->entries[i];
		}
		ir->nentries = ne;
		ir->funcs = nf;
		ir->nfuncs = ir->capfuncs = n;
	}
	ir->states = arena_alloc(&ir->a, (C->nm ? C->nm : 1) * sizeof *ir->states);
	for (uint32_t i = 0; i < C->nm; i++)
		ir->states[ir->nstates++] = C->m[i]->st;
	ir->tasks = arena_alloc(&ir->a, (C->ntasks ? C->ntasks : 1) * sizeof *ir->tasks);
	for (uint32_t t = 0; t < C->ntasks; t++) {
		const struct task *T = C->tasks[t];
		ir->tasks[ir->ntasks++] = (struct ir_task){T->m->st, T->slots, T->first, T->st, T->main,
							  T->main ? 0 : T->dyn, T->isize,
							  (uint8_t)(C->prio && !T->main ? T->m->f->exec : 0)};
	}
	if (C->prio)   /* poll_level sets the waker being polled (docs/exec.md §15) */
		C->setcur = exec_hook(C, "set_current");
	exec_rewrite(C);
	/* A hook nothing calls goes (it was lowered for the rewrite). */
	struct ir_func *hooks[] = {C->ready, C->wake, C->spin, C->tick, C->main_end};
	for (int h = 0; h < 5; h++) {
		struct ir_func *g = hooks[h];
		int used = 0;
		for (uint32_t i = 0; g && i < ir->nfuncs && !used; i++)
			for (uint32_t b = 0; b < ir->funcs[i]->nblocks && !used; b++)
				for (uint32_t k = 0; k < ir->funcs[i]->blocks[b].n && !used; k++)
					used = ir->funcs[i]->blocks[b].ins[k].callee == g;
		for (uint32_t i = 0; g && i < ir->nentries; i++)
			used |= ir->entries[i] == g;
		uint32_t m = 0;
		for (uint32_t i = 0; i < ir->nfuncs; i++)
			if (used || ir->funcs[i] != g)
				ir->funcs[m++] = ir->funcs[i];
		ir->nfuncs = m;
	}
	ir->async_lowered = 1;
	report(C);
out:
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		ir->funcs[i]->mark = 0;
	arena_free(&C->a);
	return C->errors;
}

/* ---- gyr size --tasks ------------------------------------------------------ */

static void print_fields(FILE *out, const struct ir_state *st, uint32_t base, int indent,
			 uint32_t depth)
{
	char tb[256];
	for (uint32_t i = 0; i < st->nf; i++) {
		const struct ir_state_field *x = &st->f[i];
		type_layout(x->ty);
		fprintf(out, "%*s%3u %3u  %s: %s", indent, "", base + x->off, x->ty->size, x->name,
			type_str(x->ty, tb, sizeof tb));
		int shared = 0;
		for (uint32_t j = 0; j < i; j++) {  /* the earlier fields it overlaps */
			const struct ir_state_field *y = &st->f[j];
			if (x->ty->size && y->ty->size && x->off < y->off + y->ty->size &&
			    y->off < x->off + x->ty->size)
				fprintf(out, "%s%s", shared++ ? ", " : "  (shares bytes with ", y->name);
		}
		fputs(shared ? ")\n" : "\n", out);
		if (x->kind == IRSF_NESTED && x->nested && depth < ASYNC_MAX_NEST)
			print_fields(out, x->nested, base + x->off, indent + 9, depth + 1);
	}
}

/* ", executor high": a task's executor where the program has priority
 * executors (docs/exec.md §15); "" otherwise. */
static const char *level_text(int levels, uint8_t e)
{
	if (!levels)
		return "";
	return e == 1 ? ", executor high" : e == 2 ? ", executor mid" : ", executor low";
}

static void print_tasks(const struct ir_program *ir, int full, int levels, FILE *out)
{
	if (!ir->ntasks) {
		fputs("no tasks\n", out);
		return;
	}
	uint32_t bytes = 0, slots = 0, dyn = 0;
	for (uint32_t t = 0; t < ir->ntasks; t++) {
		const struct ir_task *T = &ir->tasks[t];
		if (T->dynstack) {   /* docs/stacks.md §11.1 */
			fprintf(out, "task %s: %u %s, up to %u instances of %u bytes in data stack %u "
				"(#[pool(dynamic)], waker %u, poll %s%s)\n", T->m->name, T->m->size,
				plural(T->m->size, "byte", "bytes"), T->slots, T->isize, T->dynstack - 1,
				T->first, T->m->poll->name, level_text(levels, T->exec));
			print_fields(out, T->m, 0, 0, 0);
			dyn++;
			continue;
		}
		uint32_t total = T->slots * T->m->size;
		fprintf(out, "task %s: %u %s x %u %s = %u %s (@%s, poll %s%s)\n", T->m->name, T->m->size,
			plural(T->m->size, "byte", "bytes"), T->slots, plural(T->slots, "slot", "slots"),
			total, plural(total, "byte", "bytes"), T->st->name, T->m->poll->name,
			level_text(levels, T->exec));
		print_fields(out, T->m, 0, 0, 0);
		bytes += total;
		slots += T->slots;
	}
	if (full && levels) {   /* docs/exec.md §15 */
		const struct manifest *m = ir->p->manifest;
		fprintf(out, "%u %s, %u %s, %u of %d wakers, %u %s; executors: low in thread mode",
			ir->ntasks, plural(ir->ntasks, "task", "tasks"), slots, plural(slots, "slot", "slots"),
			slots + dyn, EXEC_MAX_WAKERS, bytes, plural(bytes, "byte", "bytes"));
		for (uint32_t e = 1; m && e <= m->nexecutors; e++)
			if (levels >> e & 1)
				fprintf(out, ", %s in %s (priority 0x%02X)", m->executors[e - 1].level,
					m->vectors[m->executors[e - 1].vector], m->executors[e - 1].priority);
		fputc('\n', out);
	} else if (full) {   /* docs/exec.md §14.3 */
		fprintf(out, "%u %s, %u %s, %u of %d wakers (the full executor), %u %s\n", ir->ntasks,
			plural(ir->ntasks, "task", "tasks"), slots, plural(slots, "slot", "slots"),
			slots + dyn, EXEC_MAX_WAKERS, bytes, plural(bytes, "byte", "bytes"));
	} else {
		fprintf(out, "%u %s, %u of %d slots, %u %s\n", ir->ntasks,
			plural(ir->ntasks, "task", "tasks"), slots, ASYNC_MAX_TASKS, bytes,
			plural(bytes, "byte", "bytes"));
	}
}

/* Each program's tasks (docs/cores.md §8): core 0's, then each core
 * block's that runs an executor, after "the program of core N:". */
void async_print_tasks(const struct ir_program *ir, FILE *out)
{
	int full, levels;
	cores_exec(ir->p, 0, &full, &levels);
	print_tasks(ir, full, levels, out);
	for (uint32_t k = 1; k < 4; k++)
		for (const struct ir_program *c = ir->linked; c; c = c->linked)
			if (c->core == k && cores_exec(ir->p, k, &full, &levels)) {
				fprintf(out, "the program of core %u:\n", k);
				print_tasks(c, full, levels, out);
			}
}
