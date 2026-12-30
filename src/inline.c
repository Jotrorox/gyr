/* pass_inline: the last middle-end stage (docs/passes.md §9). It inlines
 * calls, replaces slots whose address never escapes by registers, cleans
 * up the copies that leaves, and runs the constant folding of pass_mconst
 * again, so that what a call's arguments make constant (a pin, a mask, a
 * duration) reaches the instructions that use it.
 *
 * Layout of this file:
 *
 *   1. the call graph: call sites, recursion, the bottom-up order;
 *   2. inlining one call;
 *   3. scalar replacement of slots;
 *   4. copies: forwarding and folding;
 *   5. the pass, its report, and what --why needs.
 *
 * The pass keeps its tables in an arena it frees when it ends; what it
 * leaves on the program lives in the program's arena. Nothing recurses:
 * the walks are explicit stacks and worklists. */

#include "opt.h"
#include "rv32.h"
#include "manifest.h"
#include "ast.h"
#include "types_impl.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define DEAD_OP IR__COUNT   /* an instruction to delete, inside one step */
#define INL_FROM_PLAIN 0x80 /* a call's aux in stage flatten: copied in with a large plain body (§9.1) */

struct inl {
	struct ir_program *ir;
	arena a;
	uint32_t n;            /* functions at the start (f->mark indexes them) */
	uint32_t *sites;       /* per function: calls of it in the program */
	uint8_t *keep;         /* per function: an entry point or a machine's poll/cancel */
	uint8_t *rec;          /* per function: on a cycle of the call graph */
	uint32_t **hosts;      /* per function: where its body was copied */
	uint32_t *nhosts, *caphosts;
	uint32_t calls, slots, leaves, copies, unread;
	int pre;               /* stage flatten: before async lowering (docs/passes.md §9.1) */
	uint32_t small;        /* stage inline: the small budget, OPT_INLINE_SMALL or, with
				* [target] opt = "speed", OPT_INLINE_SPEED (§9) */
	uint32_t flat;         /* budget for a repeated call in an async body */
	int cancels;           /* pre: the program has a cancel instruction */
	uint32_t flattened;    /* pre: awaited calls copied into their callers */
};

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

static const char *plural(uint32_t n, const char *one, const char *many)
{
	return n == 1 ? one : many;
}

static const struct type *norm(const struct type *t)
{
	return t && t->kind == TY_BITS ? t->a : t;
}

static void compact(struct ir_func *f)
{
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		uint32_t w = 0;
		for (uint32_t i = 0; i < bb->n; i++)
			if (bb->ins[i].op != DEAD_OP)
				bb->ins[w++] = bb->ins[i];
		bb->n = w;
	}
}

static void count_regs(const struct ir_func *f, uint32_t *defs, uint32_t *uses)
{
	memset(defs, 0, f->nregs * sizeof *defs);
	memset(uses, 0, f->nregs * sizeof *uses);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG)
					uses[in->a[k].reg]++;
			if (in->sret != IR_NONE)
				uses[in->sret]++;
			if (in->dst != IR_NONE)
				defs[in->dst]++;
		}
}

/* ---- 1. the call graph ------------------------------------------------------- */

static int is_call(const struct ir_insn *in)
{
	return in->op == IR_CALL && in->callee;
}

/* A reference to a function that keeps it: a call, or (before async
 * lowering) the future or spawn of an async one. */
static int is_ref_insn(const struct ir_insn *in)
{
	return (in->op == IR_CALL || in->op == IR_FUTURE || in->op == IR_SPAWN ||
		in->op == IR_FNADDR) && in->callee;
}

/* Marks every function that can reach itself through calls: a member of
 * a strongly connected component of the call graph with more than one
 * function, or one that calls itself (Tarjan's algorithm, iterative, so
 * linear in the calls: a breadth-first walk from every function was
 * quadratic in a deep call chain, docs/cache.md §8). */
static void find_recursion(struct inl *S)
{
	struct ir_program *ir = S->ir;
	uint32_t n = S->n ? S->n : 1;
	uint32_t *index = arena_alloc(&S->a, n * sizeof *index);
	uint32_t *low = arena_alloc(&S->a, n * sizeof *low);
	uint8_t *on = arena_alloc(&S->a, n);
	uint32_t *stk = arena_alloc(&S->a, n * sizeof *stk);
	struct fr { uint32_t f, b, k; } *st = arena_alloc(&S->a, n * sizeof *st);
	uint32_t next = 1, nstk = 0;
	for (uint32_t r = 0; r < S->n; r++) {
		if (index[r])
			continue;
		uint32_t sp = 0;
		st[sp++] = (struct fr){r, 0, 0};
		index[r] = low[r] = next++;
		stk[nstk++] = r;
		on[r] = 1;
		while (sp) {
			struct fr *t = &st[sp - 1];
			struct ir_func *g = ir->funcs[t->f];
			uint32_t down = UINT32_MAX;
			while (down == UINT32_MAX && t->b < g->nblocks) {
				if (t->k >= g->blocks[t->b].n) {
					t->b++;
					t->k = 0;
					continue;
				}
				const struct ir_insn *in = &g->blocks[t->b].ins[t->k++];
				if (!is_call(in))
					continue;
				uint32_t c = in->callee->mark;
				if (c == t->f)
					S->rec[c] = 1;
				if (!index[c])
					down = c;
				else if (on[c] && index[c] < low[t->f])
					low[t->f] = index[c];
			}
			if (down != UINT32_MAX) {
				index[down] = low[down] = next++;
				stk[nstk++] = down;
				on[down] = 1;
				st[sp++] = (struct fr){down, 0, 0};
				continue;
			}
			uint32_t f = t->f;
			if (low[f] == index[f]) {
				uint32_t first = nstk;
				do
					on[stk[--first]] = 0;
				while (stk[first] != f);
				if (nstk - first > 1)
					for (uint32_t i = first; i < nstk; i++)
						S->rec[stk[i]] = 1;
				nstk = first;
			}
			sp--;
			if (sp && low[f] < low[st[sp - 1].f])
				low[st[sp - 1].f] = low[f];
		}
	}
}

/* The functions with callees before their callers (a postorder of the
 * call graph from every function; a call back into an unfinished
 * function is a cycle and does not order). */
static uint32_t *bottom_up(struct inl *S)
{
	struct ir_program *ir = S->ir;
	uint32_t n = S->n, done = 0;
	uint32_t *order = arena_alloc(&S->a, (n ? n : 1) * sizeof *order);
	uint8_t *state = arena_alloc(&S->a, n ? n : 1);
	struct fr { uint32_t f, b, k; } *st = arena_alloc(&S->a, (n ? n : 1) * sizeof *st);
	for (uint32_t r = 0; r < n; r++) {
		if (state[r])
			continue;
		uint32_t sp = 0;
		st[sp++] = (struct fr){r, 0, 0};
		state[r] = 1;
		while (sp) {
			struct fr *t = &st[sp - 1];
			struct ir_func *g = ir->funcs[t->f];
			uint32_t next = UINT32_MAX;
			while (next == UINT32_MAX && t->b < g->nblocks) {
				if (t->k >= g->blocks[t->b].n) {
					t->b++;
					t->k = 0;
					continue;
				}
				const struct ir_insn *in = &g->blocks[t->b].ins[t->k++];
				if (is_call(in) && !state[in->callee->mark])
					next = in->callee->mark;
			}
			if (next != UINT32_MAX) {
				state[next] = 1;
				st[sp++] = (struct fr){next, 0, 0};
			} else {
				state[t->f] = 2;
				order[done++] = t->f;
				sp--;
			}
		}
	}
	return order;
}

/* The cost of g's body when it is copied (docs/passes.md §9), and
 * whether it loops. */
static uint32_t body_cost(const struct ir_func *g, int *loops)
{
	uint32_t c = 0;
	*loops = 0;
	for (uint32_t b = 0; b < g->nblocks; b++)
		for (uint32_t k = 0; k < g->blocks[b].n; k++) {
			const struct ir_insn *in = &g->blocks[b].ins[k];
			for (uint32_t s = 0; s < in->nsucc; s++)
				if (in->succ[s] <= b)
					*loops = 1;
			switch (in->op) {
			case IR_BR: case IR_RET: case IR_COPY: case IR_FIELD: case IR_PAYLOAD:
			case IR_ADDR: case IR_GLOBAL:
				break;
			case IR_SHL: case IR_SHR:
				c += in->a[1].kind == IRO_IMM ? 1 : 4;
				break;
			case IR_MUL: case IR_DIV: case IR_REM: case IR_MEMCPY: case IR_FILL:
				c += 2;
				break;
			default:
				c++;
				break;
			}
		}
	return c;
}

/* The cost of what is left of g's body at a call that passes constants
 * (docs/passes.md §9, "small at the call"): from the entry, a branch on a
 * comparison of a parameter the call passes a constant for (and that the
 * body never writes) with a constant goes one way only, so the blocks it
 * skips cost nothing; a match on a pin number is one store at the call
 * with a constant pin. Returns UINT32_MAX when what is left loops. */
static uint32_t folded_cost(struct inl *S, const struct ir_func *g, const struct ir_insn *call)
{
	uint32_t base = g->sret ? 1 : 0, nb = g->nblocks;
	int64_t *val = arena_alloc(&S->a, (g->nregs + 1) * sizeof *val);
	uint8_t *known = arena_alloc(&S->a, g->nregs + 1);
	uint32_t *defs = arena_alloc(&S->a, (g->nregs + 1) * sizeof *defs);
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t k = 0; k < g->blocks[b].n; k++)
			if (g->blocks[b].ins[k].dst < g->nregs)
				defs[g->blocks[b].ins[k].dst]++;
	int any = 0;
	for (uint32_t k = 0; k < call->n && base + k < g->nparams; k++)
		if (call->a[k].kind == IRO_IMM && !defs[base + k]) {
			known[base + k] = 1;
			val[base + k] = call->a[k].imm;
			any = 1;
		}
	if (!any)
		return UINT32_MAX;
	uint8_t *seen = arena_alloc(&S->a, nb + 1);
	uint32_t *q = arena_alloc(&S->a, (nb + 1) * sizeof *q), qh = 0, qt = 0, cost = 0;
	q[qt++] = 0;
	seen[0] = 1;
	while (qh < qt) {
		uint32_t b = q[qh++];
		const struct ir_block *bl = &g->blocks[b];
		for (uint32_t k = 0; k < bl->n; k++) {
			const struct ir_insn *in = &bl->ins[k];
			int64_t x = 0, y = 0;
			int kx = in->n > 0 && (in->a[0].kind == IRO_IMM ||
					       (in->a[0].kind == IRO_REG && known[in->a[0].reg]));
			int ky = in->n > 1 && (in->a[1].kind == IRO_IMM ||
					       (in->a[1].kind == IRO_REG && known[in->a[1].reg]));
			if (kx)
				x = in->a[0].kind == IRO_IMM ? in->a[0].imm : val[in->a[0].reg];
			if (ky)
				y = in->a[1].kind == IRO_IMM ? in->a[1].imm : val[in->a[1].reg];
			/* a register set once from known values is known */
			if (in->dst < g->nregs && defs[in->dst] == 1 && kx) {
				if (in->op == IR_COPY || (in->op == IR_CAST && x >= 0 && x < 256)) {
					known[in->dst] = 1, val[in->dst] = x;
					continue;   /* folds away */
				}
				if ((in->op == IR_EQ || in->op == IR_NE) && ky) {
					known[in->dst] = 1, val[in->dst] = (x == y) == (in->op == IR_EQ);
					continue;
				}
			}
			if (in->op == IR_CBR && kx) {
				uint32_t to = in->succ[x ? 0 : 1];
				if (to <= b)
					return UINT32_MAX;
				if (!seen[to]) {
					seen[to] = 1;
					q[qt++] = to;
				}
				continue;
			}
			for (uint32_t s = 0; s < in->nsucc; s++) {
				if (in->succ[s] <= b)
					return UINT32_MAX;
				if (!seen[in->succ[s]]) {
					seen[in->succ[s]] = 1;
					q[qt++] = in->succ[s];
				}
			}
			/* opt = "speed": an element at a known index is an
			 * offset of the access, as a field is, and a check of
			 * known values folds */
			if (S->small == OPT_INLINE_SPEED &&
			    ((in->op == IR_ELEM && ky) || ((ir_op_flags(in->op) & IR_CHECK) &&
							   kx && (in->n < 2 || ky))))
				continue;
			switch (in->op) {
			case IR_BR: case IR_RET: case IR_COPY: case IR_FIELD: case IR_PAYLOAD:
			case IR_ADDR: case IR_GLOBAL:
				break;
			case IR_SHL: case IR_SHR:
				cost += in->a[1].kind == IRO_IMM ? 1 : 4;
				break;
			case IR_MUL: case IR_DIV: case IR_REM: case IR_MEMCPY: case IR_FILL:
				cost += 2;
				break;
			default:
				cost++;
				break;
			}
		}
	}
	return cost;
}

/* A #[ram] function stays a function of its own where its caller runs
 * from XIP flash: copied into the caller its code would run from flash
 * (docs/thumb.md §15). Into a #[ram] caller it may go. */
static int ram_split(const struct ir_func *f, const struct ir_func *g)
{
	return (g->flags & IRF_RAM) && !(f->flags & IRF_RAM);
}

/* The bytes of g's own slots. */
static uint32_t slot_bytes(const struct ir_func *g)
{
	uint32_t n = 0;
	for (uint32_t k = 0; k < g->nslots; k++)
		n += g->slots[k].ty ? g->slots[k].ty->size : 0;
	return n;
}

static int inlinable(struct inl *S, const struct ir_func *f, const struct ir_func *g,
		     const struct ir_insn *call)
{
	if (!(g->flags & IRF_LOWERED) || (g->flags & (IRF_MAIN | IRF_ISR | IRF_FAILED | IRF_NOINLINE)) ||
	    S->keep[g->mark] || S->rec[g->mark] || !g->nblocks || ram_split(f, g))
		return 0;
	/* Before async lowering, a callee whose slots hold more than
	 * OPT_FLAT_FRAME bytes stays a call from an async function: copied
	 * in, its slots would be the task's state for as long as the task
	 * lives; called, they are its frame while it runs (docs/passes.md
	 * §9.1). */
	if (S->pre && (f->flags & IRF_ASYNC) && slot_bytes(g) > OPT_FLAT_FRAME)
		return 0;
	/* Do not sum large callee stack frames into a caller that already has
	 * a large frame (e.g. a match dispatcher or test harness). */
	if (slot_bytes(g) > OPT_INLINE_FRAME && slot_bytes(f) > OPT_INLINE_FRAME)
		return 0;
	/* Called once: copied, unless callee and caller are both large. Then
	 * the call it saves is a few bytes against the larger function's
	 * cost: the slots of every body copied in add up in its frame, and
	 * its registers and constants spread over more code (a task's poll
	 * and a stack's input routine into the executor's loop, docs/passes.md
	 * §9). */
	if (S->sites[g->mark] == 1) {
		int lg, lf;
		return body_cost(g, &lg) <= OPT_INLINE_ONCE_BIG || body_cost(f, &lf) <= OPT_INLINE_ONCE_BIG;
	}
	/* An aggregate passed by value is a copy the caller makes at every
	 * call: inlining saves it. */
	uint32_t byval = 0;
	for (uint32_t p = g->sret ? 1 : 0; p < g->nparams; p++)
		byval += g->byval && g->byval[p];
	int loops;
	/* Before async lowering a value held across an await costs RAM in the
	 * task's state; copying a HAL function into an async function lets
	 * its constant arguments fold, so nothing is held (docs/passes.md
	 * §9.1). A plain function holds nothing across an await. A call
	 * copied in with a large plain function's body is still the plain
	 * function's: its body's budget is a plain caller's, unless its
	 * constant arguments fold it (a HAL pin's). */
	uint32_t small = S->pre && (f->flags & IRF_ASYNC) ? S->flat : S->small;
	uint32_t body = call->aux & INL_FROM_PLAIN ? S->small : small;
	if (body_cost(g, &loops) <= body + 2 * byval && !loops)
		return 1;
	return folded_cost(S, g, call) <= small + 2 * byval;
}

/* Is a value of type got a parameter of type want: the same type, or a
 * mutable reference where a shared one is taken, or (mapped: a part that
 * reads flash with RAM's loads, docs/passes.md §3) a flash reference where a
 * shared ram one is? */
static int passes_as(const struct type *want, const struct type *got, int mapped)
{
	if (want == got)
		return 1;
	if (!want || !got || want->kind != TY_REF || got->kind != TY_REF || want->a != got->a ||
	    want->b != got->b || (want->sub & REF_MUT))
		return 0;
	if (want->name == got->name)
		return 1;
	return mapped && ir_space_of(want->name) <= IRS_RAM && ir_space_of(got->name) == IRS_FLASH;
}

/* Do the call's operands have the callee's types? A call of an instance
 * that absorbed merged ones may pass types of the same representation
 * only (docs/passes.md §3); it is not inlined. */
static int exact_types(const struct inl *S, const struct ir_func *f, const struct ir_insn *in)
{
	int mapped = S->ir->p && manifest_bus_part(S->ir->p->manifest);
	const struct ir_func *g = in->callee;
	uint32_t base = g->sret ? 1 : 0;
	if (in->n + base != g->nparams)
		return 0;
	if (g->sret && (in->sret == IR_NONE || !passes_as(g->regs[0].ty, f->regs[in->sret].ty, 0)))
		return 0;
	for (uint32_t k = 0; k < in->n; k++)
		if (in->a[k].kind == IRO_REG && !passes_as(g->regs[base + k].ty, f->regs[in->a[k].reg].ty, mapped))
			return 0;
	if (in->dst != IR_NONE && f->regs[in->dst].ty != g->ret)
		return 0;
	return 1;
}

static uint32_t insn_count(const struct ir_func *f)
{
	uint32_t n = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		n += f->blocks[b].n;
	return n;
}

/* ---- 2. inlining one call ------------------------------------------------------ */

static void add_host(struct inl *S, uint32_t g, uint32_t f)
{
	for (uint32_t i = 0; i < S->nhosts[g]; i++)
		if (S->hosts[g][i] == f)
			return;
	S->hosts[g] = grow(&S->a, S->hosts[g], S->nhosts[g], &S->caphosts[g], sizeof **S->hosts);
	S->hosts[g][S->nhosts[g]++] = f;
}

/* Replaces the call at f's block b, instruction i by a copy of the
 * callee's body (docs/passes.md §9). */
static void inline_call(struct inl *S, struct ir_func *f, uint32_t b, uint32_t i)
{
	struct ir_program *ir = S->ir;
	struct ir_insn call = f->blocks[b].ins[i];
	struct ir_func *g = call.callee;
	uint32_t base = g->sret ? 1 : 0;

	/* A parameter the body never writes is the argument itself when the
	 * argument is a register; otherwise it gets a register of its own,
	 * set by a copy before the body. */
	uint32_t *defs = arena_alloc(&S->a, (g->nregs ? g->nregs : 1) * sizeof *defs);
	for (uint32_t gb = 0; gb < g->nblocks; gb++)
		for (uint32_t k = 0; k < g->blocks[gb].n; k++)
			if (g->blocks[gb].ins[k].dst < g->nregs)
				defs[g->blocks[gb].ins[k].dst]++;
	uint32_t *map = arena_alloc(&S->a, (g->nregs ? g->nregs : 1) * sizeof *map);
	struct ir_opnd *arg = arena_alloc(&S->a, (g->nparams ? g->nparams : 1) * sizeof *arg);
	for (uint32_t p = 0; p < g->nparams; p++) {
		if (g->sret && p == 0) {
			arg[p].kind = IRO_REG;
			arg[p].reg = call.sret;
			arg[p].imm = 0;
		} else {
			arg[p] = call.a[p - base];
		}
		map[p] = arg[p].kind == IRO_REG && !defs[p] && f->regs[arg[p].reg].ty == g->regs[p].ty
			? arg[p].reg : IR_NONE;
	}
	for (uint32_t r = 0; r < g->nregs; r++)
		if (r >= g->nparams || map[r] == IR_NONE)
			map[r] = ir_reg_new(ir, f, g->regs[r].ty, g->regs[r].name);
	uint32_t sbase = f->nslots;
	for (uint32_t s = 0; s < g->nslots; s++) {
		uint32_t k = ir_slot_new(ir, f, g->slots[s].ty, g->slots[s].name);
		f->slots[k].decl = g->slots[s].decl;
	}
	uint32_t bbase = f->nblocks;
	for (uint32_t gb = 0; gb < g->nblocks; gb++)
		ir_block_new(ir, f);
	uint32_t cont = ir_block_new(ir, f);

	/* The instructions after the call go to the continuation. */
	struct ir_block *bb = &f->blocks[b];
	for (uint32_t k = i + 1; k < bb->n; k++)
		ir_append(ir, f, cont, &bb->ins[k]);
	bb->n = i;
	struct ir_insn x;
	for (uint32_t p = 0; p < g->nparams; p++) {
		if (map[p] == (arg[p].kind == IRO_REG ? arg[p].reg : IR_NONE))
			continue;
		memset(&x, 0, sizeof x);
		x.op = IR_COPY;
		x.dst = map[p];
		x.sret = IR_NONE;
		x.n = 1;
		x.a = &arg[p];
		x.sp = call.sp;
		ir_append(ir, f, b, &x);
	}
	uint32_t entry = bbase;
	memset(&x, 0, sizeof x);
	x.op = IR_BR;
	x.dst = x.sret = IR_NONE;
	x.succ = &entry;
	x.nsucc = 1;
	x.sp = call.sp;
	ir_append(ir, f, b, &x);

	int gl;
	int big_plain = S->pre && !(g->flags & IRF_ASYNC) && body_cost(g, &gl) > OPT_INLINE_ONCE_BIG;
	/* The body, renamed. */
	struct ir_opnd ops[IR_MAX_ARGS + 4];
	uint32_t succ[64];
	for (uint32_t gb = 0; gb < g->nblocks; gb++) {
		const struct ir_block *src = &g->blocks[gb];
		for (uint32_t k = 0; k < src->n; k++) {
			const struct ir_insn *in = &src->ins[k];
			x = *in;
			struct ir_opnd *o = in->n <= IR_MAX_ARGS + 4 ? ops
				: arena_alloc(&S->a, in->n * sizeof *o);
			for (uint32_t j = 0; j < in->n; j++) {
				o[j] = in->a[j];
				if (o[j].kind == IRO_REG)
					o[j].reg = map[o[j].reg];
			}
			x.a = o;
			if (x.dst != IR_NONE)
				x.dst = map[x.dst];
			if (x.sret != IR_NONE)
				x.sret = map[x.sret];
			if (x.op == IR_ADDR)
				x.k += sbase;
			uint32_t *s = in->nsucc <= 64 ? succ : arena_alloc(&S->a, in->nsucc * sizeof *s);
			for (uint32_t j = 0; j < in->nsucc; j++)
				s[j] = bbase + in->succ[j];
			x.succ = s;
			if (in->op == IR_RET) {
				if (in->n == 1 && call.dst != IR_NONE) {
					struct ir_insn c;
					memset(&c, 0, sizeof c);
					c.op = IR_COPY;
					c.dst = call.dst;
					c.sret = IR_NONE;
					c.n = 1;
					c.a = o;
					c.sp = in->sp;
					ir_append(ir, f, bbase + gb, &c);
				}
				memset(&x, 0, sizeof x);
				x.op = IR_BR;
				x.dst = x.sret = IR_NONE;
				x.succ = &cont;
				x.nsucc = 1;
				x.sp = in->sp;
			}
			if (is_call(&x)) {
				S->sites[x.callee->mark]++;
				/* from a large plain body: a plain caller's budget (§9.1) */
				if (big_plain)
					x.aux |= INL_FROM_PLAIN;
			}
			ir_append(ir, f, bbase + gb, &x);
		}
	}
	S->sites[g->mark]--;
	add_host(S, g->mark, f->mark);
	S->calls++;
}

/* ---- 2b. flattening an awaited leaf wait (docs/passes.md §9.1) ----------- */

/* Is g an async function whose only suspensions are leaf waits
 * (Atomic<bool>.wait(), pending()): no nested future, spawn, select or
 * cancel, a scalar or no result, and no affine value? Awaiting it adds no
 * level of state: its body can be copied into the awaiting machine. */
static int leaf_wait(struct inl *S, const struct ir_func *g)
{
	if (!(g->flags & IRF_ASYNC) || !(g->flags & IRF_LOWERED) || (g->flags & IRF_FAILED) ||
	    S->keep[g->mark] || !g->nblocks || g->sret)
		return 0;
	for (uint32_t r = 0; r < g->nparams; r++) {
		const struct type *t = g->byval && g->byval[r] ? g->regs[r].ty->a : g->regs[r].ty;
		if (type_is_affine((struct type *)t))
			return 0;
	}
	for (uint32_t k = 0; k < g->nslots; k++)
		if (type_is_affine(g->slots[k].ty))
			return 0;
	for (uint32_t b = 0; b < g->nblocks; b++)
		for (uint32_t k = 0; k < g->blocks[b].n; k++) {
			const struct ir_insn *in = &g->blocks[b].ins[k];
			if (in->op == IR_FUTURE || in->op == IR_SPAWN || in->op == IR_SELECT ||
			    in->op == IR_CANCEL || (in->op == IR_INTRINSIC && in->aux == IRI_BLOCK))
				return 0;
			/* Every await is of a leaf wait made here (not of a handle). */
			if (in->op == IR_AWAIT_POINT) {
				if (in->n != 1 || in->a[0].kind != IRO_REG)
					return 0;
				int leaf = 0;
				for (uint32_t x = 0; x < g->nblocks; x++)
					for (uint32_t y = 0; y < g->blocks[x].n; y++) {
						const struct ir_insn *d = &g->blocks[x].ins[y];
						if (d->dst == in->a[0].reg)
							leaf = d->op == IR_INTRINSIC &&
							       (d->aux == IRI_WAIT || d->aux == IRI_PENDING);
					}
				if (!leaf)
					return 0;
			}
		}
	return 1;
}

/* f's block b ends in `await_point %fut -> R` for the future made at
 * instruction i, R starts with its await_take (or not, for a unit
 * result), and nothing else uses %fut: the await of a call. */
static int awaited_call(const struct ir_func *f, uint32_t b, uint32_t i, uint32_t *take)
{
	const struct ir_insn *in = &f->blocks[b].ins[i];
	if (in->op != IR_FUTURE || in->dst == IR_NONE || !in->callee)
		return 0;
	const struct ir_block *bb = &f->blocks[b];
	const struct ir_insn *t = &bb->ins[bb->n - 1];
	if (t->op != IR_AWAIT_POINT || t->n != 1 || t->a[0].kind != IRO_REG || t->a[0].reg != in->dst ||
	    t->nsucc != 1)
		return 0;
	const struct ir_block *rb = &f->blocks[t->succ[0]];
	*take = rb->n && rb->ins[0].op == IR_AWAIT_TAKE && rb->ins[0].a[0].reg == in->dst ? 1 : 0;
	if (*take && rb->ins[0].sret != IR_NONE)
		return 0;
	uint32_t uses = 0;
	for (uint32_t x = 0; x < f->nblocks; x++)
		for (uint32_t k = 0; k < f->blocks[x].n; k++) {
			const struct ir_insn *u = &f->blocks[x].ins[k];
			for (uint32_t j = 0; j < u->n; j++)
				uses += u->a[j].kind == IRO_REG && u->a[j].reg == in->dst;
		}
	return uses == 1u + *take;
}

/* Copies the body of the awaited leaf wait made at f's block b,
 * instruction i into f: its parameters are the future's arguments, its
 * waits become f's own points (with the span of the await, so the cancel
 * glue's owned values are the caller's there), and its `ret v` gives the
 * await_take's value and goes on after the await. */
static void flatten_call(struct inl *S, struct ir_func *f, uint32_t b, uint32_t i, int take)
{
	struct ir_program *ir = S->ir;
	struct ir_insn fut = f->blocks[b].ins[i];
	struct ir_func *g = fut.callee;
	struct ir_insn ap = f->blocks[b].ins[f->blocks[b].n - 1];
	uint32_t resume = ap.succ[0];
	uint32_t tdst = take ? f->blocks[resume].ins[0].dst : IR_NONE;
	if (take) {   /* the await_take goes: ret gives its value */
		struct ir_block *rb = &f->blocks[resume];
		memmove(rb->ins, rb->ins + 1, (rb->n - 1) * sizeof *rb->ins);
		rb->n--;
	}
	uint32_t *map = arena_alloc(&S->a, (g->nregs ? g->nregs : 1) * sizeof *map);
	for (uint32_t r = 0; r < g->nregs; r++)
		map[r] = ir_reg_new(ir, f, g->regs[r].ty, g->regs[r].name);
	uint32_t sbase = f->nslots;
	for (uint32_t k = 0; k < g->nslots; k++) {
		uint32_t n = ir_slot_new(ir, f, g->slots[k].ty, g->slots[k].name);
		f->slots[n].decl = g->slots[k].decl;
	}
	uint32_t bbase = f->nblocks;
	for (uint32_t gb = 0; gb < g->nblocks; gb++)
		ir_block_new(ir, f);
	/* Block b: the future goes; the parameters are set and the body runs. */
	struct ir_block *bb = &f->blocks[b];
	memmove(bb->ins + i, bb->ins + i + 1, (bb->n - i - 1) * sizeof *bb->ins);
	bb->n -= 2;   /* the future, and the await_point at the end */
	struct ir_insn x;
	for (uint32_t p = 0; p < g->nparams; p++) {
		memset(&x, 0, sizeof x);
		x.op = IR_COPY;
		x.dst = map[p];
		x.sret = IR_NONE;
		x.n = 1;
		x.a = &fut.a[p];
		x.sp = fut.sp;
		ir_append(ir, f, b, &x);
	}
	uint32_t entry = bbase;
	memset(&x, 0, sizeof x);
	x.op = IR_BR;
	x.dst = x.sret = IR_NONE;
	x.succ = &entry;
	x.nsucc = 1;
	x.sp = ap.sp;
	ir_append(ir, f, b, &x);
	struct ir_opnd ops[IR_MAX_ARGS + 4];
	uint32_t succ[64];
	for (uint32_t gb = 0; gb < g->nblocks; gb++) {
		const struct ir_block *src = &g->blocks[gb];
		for (uint32_t k = 0; k < src->n; k++) {
			const struct ir_insn *in = &src->ins[k];
			x = *in;
			struct ir_opnd *o = in->n <= IR_MAX_ARGS + 4 ? ops : arena_alloc(&S->a, in->n * sizeof *o);
			for (uint32_t j = 0; j < in->n; j++) {
				o[j] = in->a[j];
				if (o[j].kind == IRO_REG)
					o[j].reg = map[o[j].reg];
			}
			x.a = o;
			if (x.dst != IR_NONE)
				x.dst = map[x.dst];
			if (x.sret != IR_NONE)
				x.sret = map[x.sret];
			if (x.op == IR_ADDR)
				x.k += sbase;
			uint32_t *sc = in->nsucc <= 64 ? succ : arena_alloc(&S->a, in->nsucc * sizeof *sc);
			for (uint32_t j = 0; j < in->nsucc; j++)
				sc[j] = bbase + in->succ[j];
			x.succ = sc;
			if (in->op == IR_AWAIT_POINT)
				x.sp = ap.sp;
			if (in->op == IR_RET) {
				if (in->n == 1 && tdst != IR_NONE) {
					struct ir_insn c;
					memset(&c, 0, sizeof c);
					c.op = IR_COPY;
					c.dst = tdst;
					c.sret = IR_NONE;
					c.n = 1;
					c.a = o;
					c.sp = in->sp;
					ir_append(ir, f, bbase + gb, &c);
				}
				memset(&x, 0, sizeof x);
				x.op = IR_BR;
				x.dst = x.sret = IR_NONE;
				x.succ = &resume;
				x.nsucc = 1;
				x.sp = in->sp;
			}
			if (is_ref_insn(&x))
				S->sites[x.callee->mark]++;
			ir_append(ir, f, bbase + gb, &x);
		}
	}
	S->sites[g->mark]--;
	add_host(S, g->mark, f->mark);
	S->flattened++;
}

/* Await points are numbered from 0 in each function (docs/ir.md §2). */
static void renumber_points(struct ir_func *f)
{
	uint32_t k = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (f->blocks[b].ins[i].op == IR_AWAIT_POINT && f->blocks[b].ins[i].aux != 1)
				f->blocks[b].ins[i].k = k++;
}

/* Would f, of start instructions before it took any, be past a limit with
 * g's body in it? A microcontroller's register allocator refuses a function
 * past its *_MAX_LIVE_BITS, so there a call stays one well before that. */
static int too_large(const struct ir_func *f, const struct ir_func *g, uint32_t start)
{
	uint64_t nr = (uint64_t)f->nregs + g->nregs, nb = (uint64_t)f->nblocks + g->nblocks + 1;
	return nr > IR_MAX_REGS || nb > IR_MAX_BLOCKS ||
	       insn_count(f) + insn_count(g) > start + OPT_INLINE_MAX_INSNS ||
	       (!target_is_host && nr * nb > OPT_INLINE_MAX_LIVE_BITS);
}

/* Inlines every call in f whose callee qualifies, until none is left. */
static void inline_into(struct inl *S, struct ir_func *f)
{
	uint32_t start = insn_count(f);
	for (int found = 1; found;) {
		found = 0;
		for (uint32_t b = 0; b < f->nblocks && !found; b++)
			for (uint32_t i = 0; i < f->blocks[b].n && !found; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (!is_call(in) || in->callee == f || !inlinable(S, f, in->callee, in) ||
				    !exact_types(S, f, in))
					continue;
				const struct ir_func *g = in->callee;
				if (too_large(f, g, start))
					continue;
				inline_call(S, f, b, i);
				found = 1;
			}
		/* Before async lowering, awaited leaf waits too. */
		for (uint32_t b = 0; S->pre && (f->flags & IRF_ASYNC) && b < f->nblocks && !found; b++)
			for (uint32_t i = 0; i < f->blocks[b].n && !found; i++) {
				uint32_t take;
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->op != IR_FUTURE || !in->callee || in->callee == f ||
				    ram_split(f, in->callee) || !leaf_wait(S, in->callee) ||
				    !awaited_call(f, b, i, &take))
					continue;
				const struct ir_func *g = in->callee;
				if (too_large(f, g, start))
					continue;
				flatten_call(S, f, b, i, (int)take);
				found = 1;
			}
		if (found) {
			ir_prune(S->ir, f);
			if (S->pre)
				renumber_points(f);
		}
	}
}

/* ---- 1b. a recursive function's own calls, one level (docs/passes.md §9) ---- */

#define INL_SELF 0x40       /* a call's aux in unroll_self: a call of f to copy f's body into */

/* A copy of f's body as it is now, for inline_call to read while f grows:
 * its own registers', slots' and blocks' arrays and its instructions'
 * operands and successors. */
static struct ir_func *snapshot(struct inl *S, const struct ir_func *f)
{
	struct ir_func *g = arena_alloc(&S->a, sizeof *g);
	*g = *f;
	g->regs = arena_alloc(&S->a, (f->nregs ? f->nregs : 1) * sizeof *g->regs);
	if (f->nregs)
		memcpy(g->regs, f->regs, f->nregs * sizeof *g->regs);
	g->slots = arena_alloc(&S->a, (f->nslots ? f->nslots : 1) * sizeof *g->slots);
	if (f->nslots)
		memcpy(g->slots, f->slots, f->nslots * sizeof *g->slots);
	g->blocks = arena_alloc(&S->a, (f->nblocks ? f->nblocks : 1) * sizeof *g->blocks);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *src = &f->blocks[b];
		struct ir_block *dst = &g->blocks[b];
		dst->n = dst->cap = src->n;
		dst->ins = arena_alloc(&S->a, (src->n ? src->n : 1) * sizeof *dst->ins);
		for (uint32_t k = 0; k < src->n; k++) {
			struct ir_insn *in = &dst->ins[k];
			*in = src->ins[k];
			in->aux &= (uint8_t)(is_call(in) ? ~INL_SELF : 0xff);
			if (in->n) {
				in->a = arena_alloc(&S->a, in->n * sizeof *in->a);
				memcpy(in->a, src->ins[k].a, in->n * sizeof *in->a);
			}
			if (in->nsucc) {
				in->succ = arena_alloc(&S->a, in->nsucc * sizeof *in->succ);
				memcpy(in->succ, src->ins[k].succ, in->nsucc * sizeof *in->succ);
			}
		}
	}
	return g;
}

/* With [target] opt = "speed" on a host: a function that calls itself
 * (directly) at 1 to OPT_UNROLL_SITES places, whose body costs at most
 * OPT_UNROLL_COST, gets a copy of its body at each of those calls, once:
 * the copies' own calls stay calls of it. A tree walk's leaves are then
 * handled in their parent's frame, half the calls of a binary tree's
 * walk, as clang does to Goose's C (the leaf case is a function of its
 * own there, and inlined). Returns the calls copied. */
static uint32_t unroll_self(struct inl *S, struct ir_func *f)
{
	uint32_t nself = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t k = 0; k < f->blocks[b].n; k++) {
			const struct ir_insn *in = &f->blocks[b].ins[k];
			nself += is_call(in) && in->op == IR_CALL && in->callee == f;
		}
	int loops;
	if (!nself || nself > OPT_UNROLL_SITES || body_cost(f, &loops) > OPT_UNROLL_COST ||
	    (f->flags & (IRF_ASYNC | IRF_FAILED)) || !(f->flags & IRF_LOWERED))
		return 0;
	uint32_t n = insn_count(f);
	if ((uint64_t)f->nregs * (nself + 1) >= IR_MAX_REGS ||
	    (uint64_t)(f->nblocks + 1) * (nself + 1) >= IR_MAX_BLOCKS ||
	    (uint64_t)n * (nself + 1) > OPT_INLINE_MAX_INSNS)
		return 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t k = 0; k < f->blocks[b].n; k++) {
			struct ir_insn *in = &f->blocks[b].ins[k];
			if (is_call(in) && in->op == IR_CALL && in->callee == f && exact_types(S, f, in))
				in->aux |= INL_SELF;
		}
	struct ir_func *g = snapshot(S, f);
	uint32_t done = 0, nh = S->nhosts[f->mark];
	for (int found = 1; found;) {
		found = 0;
		for (uint32_t b = 0; b < f->nblocks && !found; b++)
			for (uint32_t k = 0; k < f->blocks[b].n && !found; k++) {
				struct ir_insn *in = &f->blocks[b].ins[k];
				if (!is_call(in) || !(in->aux & INL_SELF))
					continue;
				in->aux &= (uint8_t)~INL_SELF;
				in->callee = g;   /* read from the snapshot; its calls are f's */
				inline_call(S, f, b, k);
				S->nhosts[f->mark] = nh;   /* f is no host of itself */
				done++;
				found = 1;
			}
	}
	if (done)
		ir_prune(S->ir, f);
	return done;
}

/* May the entry block's instruction in run twice, at the call and again
 * in the callee, with the same effect as once: it reads (registers,
 * memory) and may trap, but writes no memory and calls nothing. */
static int base_entry_ok(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_LOAD: case IR_GET_TAG:
		return in->space != IRS_IO;
	case IR_COPY: case IR_ADD: case IR_SUB: case IR_MUL: case IR_AND: case IR_OR: case IR_XOR:
	case IR_SHL: case IR_SHR: case IR_NOT: case IR_NEG: case IR_EQ: case IR_NE: case IR_LT:
	case IR_LE: case IR_GT: case IR_GE: case IR_CAST: case IR_FIELD: case IR_ELEM: case IR_PAYLOAD:
	case IR_LEN: case IR_GLOBAL: case IR_MKSLICE:
	case IR_CHECK_ADD: case IR_CHECK_SUB: case IR_CHECK_MUL: case IR_CHECK_DIV: case IR_CHECK_NEG:
	case IR_CHECK_SHIFT: case IR_CHECK_LT: case IR_CHECK_LE:
		return 1;
	default:
		return 0;
	}
}

/* f's base case at its own calls (docs/passes.md §9, step 1c): when f's
 * entry block (as g0, f's body before step 1b, has it) only reads and
 * checks, and ends in a `cbr` one of whose successors B returns and calls
 * nothing, in at most OPT_BASE_COST instructions, a function of three
 * blocks — that entry, B, and a call of f with f's parameters whose
 * result it returns — that inline_call copies at each call of f in f: the
 * call runs only where the callee would not return at once (a leaf
 * pushed in its parent's frame: bintrees' make). NULL when f has no such
 * entry. */
static struct ir_func *base_func(struct inl *S, struct ir_func *f, const struct ir_func *g0)
{
	if (!g0->nblocks || g0->sret || (f->flags & (IRF_ASYNC | IRF_FAILED)))
		return NULL;
	for (uint32_t p = 0; p < g0->nparams; p++)
		if (f->byval && f->byval[p])
			return NULL;
	const struct ir_block *e = &g0->blocks[0];
	if (!e->n || e->ins[e->n - 1].op != IR_CBR || e->ins[e->n - 1].nsucc != 2)
		return NULL;
	for (uint32_t k = 0; k + 1 < e->n; k++)
		if (!base_entry_ok(&e->ins[k]))
			return NULL;
	const struct ir_insn *t = &e->ins[e->n - 1];
	uint32_t side = 2;
	for (uint32_t s = 0; s < 2 && side == 2; s++) {
		uint32_t bb = t->succ[s];
		if (bb == 0 || bb >= g0->nblocks || t->succ[1 - s] == bb)
			continue;
		const struct ir_block *B = &g0->blocks[bb];
		if (!B->n || B->n > OPT_BASE_COST || B->ins[B->n - 1].op != IR_RET)
			continue;
		int ok = 1;
		for (uint32_t k = 0; k < B->n && ok; k++) {
			const struct ir_insn *in = &B->ins[k];
			ok = !is_ref_insn(in) && in->op != IR_ADDR && in->op != IR_INTRINSIC &&
			     !(ir_op_flags(in->op) & IR_ASYNC);
		}
		if (ok)
			side = s;
	}
	if (side == 2)
		return NULL;
	/* the result's type: a call of f in f gives it */
	struct type *rty = NULL;
	int has_res = g0->blocks[t->succ[side]].ins[g0->blocks[t->succ[side]].n - 1].n == 1;
	for (uint32_t b = 0; b < g0->nblocks && has_res && !rty; b++)
		for (uint32_t k = 0; k < g0->blocks[b].n && !rty; k++) {
			const struct ir_insn *in = &g0->blocks[b].ins[k];
			if (is_call(in) && in->callee == f && in->dst != IR_NONE)
				rty = g0->regs[in->dst].ty;
		}
	if (has_res && !rty)
		return NULL;
	if (g0->nparams > IR_MAX_ARGS)
		return NULL;

	struct ir_func *g = arena_alloc(&S->a, sizeof *g);
	*g = *g0;
	g->nregs = g->capregs = g0->nregs + 1u;
	g->regs = arena_alloc(&S->a, g->nregs * sizeof *g->regs);
	memcpy(g->regs, g0->regs, g0->nregs * sizeof *g->regs);
	uint32_t res = g0->nregs;
	memset(&g->regs[res], 0, sizeof g->regs[res]);
	g->regs[res].ty = rty ? rty : g0->regs[0].ty;
	g->nblocks = g->capblocks = 3;
	g->blocks = arena_alloc(&S->a, 3 * sizeof *g->blocks);
	/* 0: the entry, its cbr to 1 (B) and 2 (the call) */
	struct ir_block *b0 = &g->blocks[0];
	*b0 = *e;
	b0->ins = arena_alloc(&S->a, e->n * sizeof *b0->ins);
	memcpy(b0->ins, e->ins, e->n * sizeof *b0->ins);
	struct ir_insn *nt = &b0->ins[e->n - 1];
	nt->succ = arena_alloc(&S->a, 2 * sizeof *nt->succ);
	nt->succ[side] = 1;
	nt->succ[1 - side] = 2;
	g->blocks[1] = g0->blocks[t->succ[side]];
	/* 2: the call, its result returned */
	struct ir_block *b2 = &g->blocks[2];
	memset(b2, 0, sizeof *b2);
	b2->n = b2->cap = 2;
	b2->ins = arena_alloc(&S->a, 2 * sizeof *b2->ins);
	memset(b2->ins, 0, 2 * sizeof *b2->ins);
	struct ir_insn *c = &b2->ins[0], *r = &b2->ins[1];
	c->op = IR_CALL;
	c->callee = f;
	c->dst = has_res ? res : IR_NONE;
	c->sret = IR_NONE;
	c->n = g0->nparams;
	c->a = arena_alloc(&S->a, (c->n ? c->n : 1) * sizeof *c->a);
	for (uint32_t p = 0; p < c->n; p++)
		c->a[p] = (struct ir_opnd){IRO_REG, p, 0};
	c->sp = t->sp;
	r->op = IR_RET;
	r->dst = r->sret = IR_NONE;
	r->sp = t->sp;
	if (has_res) {
		r->n = 1;
		r->a = arena_alloc(&S->a, sizeof *r->a);
		r->a[0] = (struct ir_opnd){IRO_REG, res, 0};
	}
	return g;
}

/* With [target] opt = "speed" on a host, after step 1b: each call of a
 * recursive f in f gets base_func's copy (once: the copies' own calls
 * stay calls). Returns the calls so guarded. */
static uint32_t base_self(struct inl *S, struct ir_func *f, const struct ir_func *g0)
{
	struct ir_func *g = base_func(S, f, g0);
	if (!g)
		return 0;
	uint32_t nself = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t k = 0; k < f->blocks[b].n; k++) {
			const struct ir_insn *in = &f->blocks[b].ins[k];
			nself += is_call(in) && in->callee == f;
		}
	uint32_t n = insn_count(f), gn = insn_count(g);
	if (!nself || nself > OPT_BASE_SITES || (uint64_t)f->nregs + (uint64_t)nself * g->nregs >= IR_MAX_REGS ||
	    (uint64_t)f->nblocks + (uint64_t)nself * 4u >= IR_MAX_BLOCKS ||
	    (uint64_t)n + (uint64_t)nself * gn > OPT_INLINE_MAX_INSNS)
		return 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t k = 0; k < f->blocks[b].n; k++) {
			struct ir_insn *in = &f->blocks[b].ins[k];
			if (is_call(in) && in->callee == f && exact_types(S, f, in))
				in->aux |= INL_SELF;
		}
	uint32_t done = 0, nh = S->nhosts[f->mark];
	for (int found = 1; found;) {
		found = 0;
		for (uint32_t b = 0; b < f->nblocks && !found; b++)
			for (uint32_t k = 0; k < f->blocks[b].n && !found; k++) {
				struct ir_insn *in = &f->blocks[b].ins[k];
				if (!is_call(in) || !(in->aux & INL_SELF))
					continue;
				in->aux &= (uint8_t)~INL_SELF;
				in->callee = g;   /* its call is f's, not marked: copied once */
				inline_call(S, f, b, k);
				S->nhosts[f->mark] = nh;
				done++;
				found = 1;
			}
	}
	if (done)
		ir_prune(S->ir, f);
	return done;
}

/* ---- 3. scalar replacement of slots -------------------------------------------- */

/* A node of a slot's type tree: the slot itself, a field of it, a field
 * of that, ...; the leaves are scalars. */
struct node_t {
	const struct type *ty;
	uint32_t parent;       /* UINT32_MAX for the slot */
	uint32_t field;        /* index in the parent */
	uint32_t first, n;     /* children (non-leaves) */
	uint32_t lo, hi;       /* the leaves under it: [lo, hi) */
	const char *name;      /* the field's name, or NULL (a tuple's) */
	uint8_t empty;         /* no bytes (`()`, a struct of them): no leaf, nothing to move */
};

struct tree {
	struct node_t *nd;
	uint32_t nn, cap;
	uint32_t nleaves;
	uint32_t *leaf_node;   /* leaf -> node */
	uint32_t *reg;         /* leaf -> its register */
	int ok;
};

/* The bytes of the tag of an enum without payloads (the whole value), or 0:
 * such a field is a leaf whose register holds its tag (get_tag, set_tag). */
static uint32_t enum_leaf(const struct type *t)
{
	t = norm(t);
	if (!t || t->kind != TY_ENUM || type_layout((struct type *)t) != 0)
		return 0;
	uint32_t nv = type_variant_count(t);
	uint32_t tsz = 0;
	for (uint32_t k = 0; k < nv; k++) {
		struct type *ft[1];
		uint32_t offs[1], sz = 0, poff = 0;
		int64_t tag;
		if (type_variant((struct type *)t, k, &tag, &sz, &poff, ft, offs, 1) != 0)
			return 0;   /* a payload */
		tsz = sz;
	}
	return nv && (tsz == 1 || tsz == 2) && t->size == tsz ? tsz : 0;
}

/* A scalar a register holds: an integer, a bool, a unit quantity, a
 * reference (a slice's too), or an enum without payloads (its tag). */
static int leaf_type(const struct type *t)
{
	t = norm(t);
	return t && (t->kind == TY_INT || t->kind == TY_BOOL || t->kind == TY_UNITQ ||
		     t->kind == TY_REF || enum_leaf(t));
}

/* Does a register of type got hold a leaf of type want? The same type,
 * or the same reference where one names no space (a ram one, docs/ir.md
 * §1) and the other ram. */
static int leaf_same(const struct type *want, const struct type *got)
{
	want = norm(want);
	got = norm(got);
	if (want == got)
		return 1;
	if (!want || !got || want->kind != TY_REF || got->kind != TY_REF || want->a != got->a ||
	    want->b != got->b || (want->sub & REF_MUT) != (got->sub & REF_MUT))
		return 0;
	int ws = ir_space_of(want->name), gs = ir_space_of(got->name);
	return (ws ? ws : IRS_RAM) == (gs ? gs : IRS_RAM);
}

/* The type of the register of a leaf of type t. */
static struct type *leaf_reg_type(const struct type *t)
{
	uint32_t e = enum_leaf(t);
	return e ? t_uint_bits(8 * e) : (struct type *)t;
}

static const char *field_name(const struct type *t, uint32_t k)
{
	if (t->kind == TY_STRUCT && t->decl && t->decl->node) {
		struct node *s = t->decl->node;
		uint32_t j = 0;
		for (uint32_t i = 0; i < s->n; i++)
			if (s->list[i]->kind == N_FIELD && j++ == k)
				return s->list[i]->name;
		return NULL;
	}
	if (t->kind == TY_TUPLE && type_is_busy(t))
		return busy_field_name(t, k);
	return NULL;
}

/* Builds the tree of t breadth first; tr->ok is 0 when t cannot be split
 * (a field that is not a scalar, a struct or a tuple; overlapping
 * fields; too many leaves). */
static void build_tree(arena *a, struct tree *tr, struct type *t)
{
	memset(tr, 0, sizeof *tr);
	tr->ok = 1;
	tr->nd = grow(a, tr->nd, tr->nn, &tr->cap, sizeof *tr->nd);
	tr->nd[tr->nn++] = (struct node_t){t, UINT32_MAX, 0, 0, 0, 0, 0, NULL, 0};
	for (uint32_t i = 0; i < tr->nn && tr->ok; i++) {
		const struct type *nt = norm(tr->nd[i].ty);
		if (leaf_type(nt)) {
			tr->nleaves++;
			continue;
		}
		if (nt && (nt->kind == TY_UNIT ||
			   ((nt->kind == TY_STRUCT || nt->kind == TY_TUPLE) && !(nt->kind == TY_TUPLE && nt->name) &&
			    type_layout((struct type *)nt) == 0 && nt->size == 0))) {
			tr->nd[i].empty = 1;   /* a channel's `z: ()` */
			continue;
		}
		if (!nt || (nt->kind != TY_STRUCT && nt->kind != TY_TUPLE) ||
		    (nt->kind == TY_TUPLE && nt->name) || type_layout((struct type *)nt) != 0) {
			tr->ok = 0;
			break;
		}
		struct type *ft[OPT_SROA_MAX_LEAVES + 1];
		uint32_t offs[OPT_SROA_MAX_LEAVES + 1];
		uint32_t nf = type_fields((struct type *)nt, ft, offs, OPT_SROA_MAX_LEAVES + 1);
		if (!nf || nf > OPT_SROA_MAX_LEAVES) {
			tr->ok = 0;
			break;
		}
		tr->nd[i].first = tr->nn;
		tr->nd[i].n = nf;
		for (uint32_t k = 0; k < nf; k++) {
			if (offs[k] == UINT32_MAX) {
				tr->ok = 0;
				break;
			}
			tr->nd = grow(a, tr->nd, tr->nn, &tr->cap, sizeof *tr->nd);
			/* Use the same reference type as the lowered field load. */
			if (ft[k]->kind == TY_REF)
				ft[k] = ir_gview(ft[k]);
			tr->nd[tr->nn++] = (struct node_t){ft[k], i, k, 0, 0, 0, 0, field_name(nt, k), 0};
		}
		if (tr->nn > 4 * OPT_SROA_MAX_LEAVES)
			tr->ok = 0;
	}
	if (!tr->ok || tr->nleaves > OPT_SROA_MAX_LEAVES || (!tr->nleaves && !tr->nd[0].empty)) {
		tr->ok = 0;
		return;
	}
	/* Leaves in depth-first order, so a node's leaves are a range. Nodes
	 * were made breadth first; walk them with an explicit stack. */
	tr->leaf_node = arena_alloc(a, (tr->nleaves + 1) * sizeof *tr->leaf_node);
	uint32_t *stack = arena_alloc(a, tr->nn * 2 * sizeof *stack);
	uint32_t sp = 0, nl = 0;
	stack[sp++] = 0;
	stack[sp++] = 0;   /* node, next child */
	tr->nd[0].lo = 0;
	while (sp) {
		uint32_t nd = stack[sp - 2], c = stack[sp - 1];
		struct node_t *x = &tr->nd[nd];
		if (x->empty) {
			x->lo = x->hi = nl;
			sp -= 2;
			continue;
		}
		if (!x->n) {
			x->lo = nl;
			tr->leaf_node[nl++] = nd;
			x->hi = nl;
			sp -= 2;
			continue;
		}
		if (c == 0)
			x->lo = nl;
		if (c == x->n) {
			x->hi = nl;
			sp -= 2;
			continue;
		}
		stack[sp - 1] = c + 1;
		stack[sp++] = x->first + c;
		stack[sp++] = 0;
	}
}

int opt_stays_in_memory(const struct ir_func *f, uint32_t r)
{
	if (!leaf_type(f->regs[r].ty->a))
		return 1;
	/* A parameter could be passed a promotable slot by any caller.
	 * Only recognize one definition, and no chains of copies. */
	if (r < f->nparams)
		return 0;
	const struct ir_insn *def = NULL;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (f->blocks[b].ins[i].dst == r) {
				if (def)
					return 0;
				def = &f->blocks[b].ins[i];
			}
	if (!def)
		return 0;
	if (def->op == IR_GLOBAL || def->op == IR_ELEM)
		return 1;
	if (def->op != IR_FIELD)
		return 0;
	/* A field of a record that cannot be split cannot be promoted,
	 * including when the record is a field of an even larger slot. */
	arena a = {0};
	struct tree tr;
	build_tree(&a, &tr, f->regs[def->a[0].reg].ty->a);
	arena_free(&a);
	return !tr.ok;
}

static int insn_reads(const struct ir_insn *in, uint32_t r)
{
	for (uint32_t k = 0; k < in->n; k++)
		if (in->a[k].kind == IRO_REG && in->a[k].reg == r)
			return 1;
	return in->sret == r;
}

static struct ir_insn mk(int op, span sp)
{
	struct ir_insn x;
	memset(&x, 0, sizeof x);
	x.op = (uint16_t)op;
	x.dst = x.sret = IR_NONE;
	x.sp = sp;
	return x;
}

/* A list of instructions that replaces one. */
struct seq {
	struct ir_insn *ins;
	uint32_t n, cap;
};

static void seq_add(arena *a, struct seq *q, const struct ir_insn *x, uint32_t nops)
{
	q->ins = grow(a, q->ins, q->n, &q->cap, sizeof *q->ins);
	struct ir_insn *c = &q->ins[q->n++];
	*c = *x;
	if (nops) {
		c->a = arena_alloc(a, nops * sizeof *c->a);
		memcpy(c->a, x->a, nops * sizeof *c->a);
	}
}

/* The register holding the address of leaf l's place below node nd of
 * an aggregate at the address in register p (fields followed from nd
 * down); new field instructions go to q. */
static uint32_t leaf_addr(struct inl *S, struct ir_func *f, const struct tree *tr, uint32_t nd,
			  uint32_t l, uint32_t p, span sp, struct seq *q)
{
	uint32_t path[4 * OPT_SROA_MAX_LEAVES];
	uint32_t np = 0;
	for (uint32_t x = tr->leaf_node[l]; x != nd; x = tr->nd[x].parent)
		path[np++] = x;
	uint32_t cur = p;
	while (np--) {
		const struct node_t *c = &tr->nd[path[np]];
		const struct type *pt = f->regs[cur].ty;
		struct type key;
		memset(&key, 0, sizeof key);
		key.kind = TY_REF;
		key.a = (struct type *)c->ty;
		key.sub = pt->sub;
		key.name = pt->name;
		key.b = pt->b;
		struct ir_insn x = mk(IR_FIELD, sp);
		struct ir_opnd o = {IRO_REG, cur, 0};
		x.dst = ir_reg_new(S->ir, f, type_intern(&key), NULL);
		x.a = &o;
		x.n = 1;
		x.k = c->field;
		x.name = c->name;
		seq_add(&S->ir->a, q, &x, 1);
		cur = x.dst;
	}
	return cur;
}

static void emit_copy(arena *a, struct seq *q, uint32_t dst, struct ir_opnd src, span sp)
{
	struct ir_insn x = mk(IR_COPY, sp);
	x.dst = dst;
	x.a = &src;
	x.n = 1;
	seq_add(a, q, &x, 1);
}

/* Replaces block b's instruction i by the instructions of q. */
static void splice(struct inl *S, struct ir_func *f, uint32_t b, uint32_t i, const struct seq *q)
{
	struct ir_block *bb = &f->blocks[b];
	uint32_t n = bb->n - 1 + q->n;
	struct ir_insn *ins = arena_alloc(&S->ir->a, (n ? n : 1) * sizeof *ins);
	if (i)
		memcpy(ins, bb->ins, i * sizeof *ins);
	if (q->n)
		memcpy(ins + i, q->ins, q->n * sizeof *ins);
	if (bb->n - i - 1)
		memcpy(ins + i + q->n, bb->ins + i + 1, (bb->n - i - 1) * sizeof *ins);
	bb->ins = ins;
	bb->n = bb->cap = n;
}

/* Leaves that some path may read before writing them get `copy 0` at the
 * entry (docs/ir.md §6, rule 2), a forward must-analysis over blocks. */
static void define_leaves(struct inl *S, struct ir_func *f, uint32_t lo, uint32_t hi)
{
	uint32_t nl = hi - lo, words = (nl + 63) / 64, nb = f->nblocks;
	if (!nl)
		return;
	uint64_t *in = arena_alloc(&S->a, (size_t)nb * words * 8);
	uint64_t *cur = arena_alloc(&S->a, words * 8);
	uint64_t *need = arena_alloc(&S->a, words * 8);
	uint8_t *seen = arena_alloc(&S->a, nb);
	for (uint32_t b = 1; b < nb; b++)
		memset(in + (size_t)b * words, 0xff, words * 8);
	seen[0] = 1;
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < nb; b++) {
			if (!seen[b])
				continue;
			memcpy(cur, in + (size_t)b * words, words * 8);
			const struct ir_block *bb = &f->blocks[b];
			for (uint32_t i = 0; i < bb->n; i++) {
				uint32_t d = bb->ins[i].dst;
				if (d != IR_NONE && d >= lo && d < hi)
					cur[(d - lo) / 64] |= 1ull << ((d - lo) % 64);
			}
			const struct ir_insn *t = &bb->ins[bb->n - 1];
			for (uint32_t s = 0; s < t->nsucc; s++) {
				uint64_t *si = in + (size_t)t->succ[s] * words;
				for (uint32_t w = 0; w < words; w++) {
					uint64_t v = seen[t->succ[s]] ? si[w] & cur[w] : cur[w];
					if (v != si[w] || !seen[t->succ[s]]) {
						si[w] = v;
						changed = 1;
					}
				}
				seen[t->succ[s]] = 1;
			}
		}
	}
	for (uint32_t b = 0; b < nb; b++) {
		if (!seen[b])
			continue;
		memcpy(cur, in + (size_t)b * words, words * 8);
		const struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			const struct ir_insn *x = &bb->ins[i];
			for (uint32_t k = 0; k < x->n; k++) {
				uint32_t r = x->a[k].kind == IRO_REG ? x->a[k].reg : IR_NONE;
				if (r != IR_NONE && r >= lo && r < hi &&
				    !(cur[(r - lo) / 64] >> ((r - lo) % 64) & 1))
					need[(r - lo) / 64] |= 1ull << ((r - lo) % 64);
			}
			if (x->dst != IR_NONE && x->dst >= lo && x->dst < hi)
				cur[(x->dst - lo) / 64] |= 1ull << ((x->dst - lo) % 64);
		}
	}
	struct seq q = {0};
	for (uint32_t l = 0; l < nl; l++)
		if (need[l / 64] >> (l % 64) & 1) {
			struct ir_opnd z = {IRO_IMM, 0, 0};
			emit_copy(&S->ir->a, &q, lo + l, z, f->sp);
		}
	if (!q.n)
		return;
	struct ir_block *bb = &f->blocks[0];
	struct ir_insn *ins = arena_alloc(&S->ir->a, (bb->n + q.n) * sizeof *ins);
	memcpy(ins, q.ins, q.n * sizeof *ins);
	memcpy(ins + q.n, bb->ins, bb->n * sizeof *ins);
	bb->ins = ins;
	bb->n = bb->cap = bb->n + q.n;
}

/* Replaces every slot of f whose address is only used to reach its
 * scalars (docs/passes.md §9) by one register per scalar. Returns how
 * many slots. */
static uint32_t sroa(struct inl *S, struct ir_func *f)
{
	uint32_t nr = f->nregs, ns = f->nslots;
	if (!ns)
		return 0;
	struct tree *tr = arena_alloc(&S->a, ns * sizeof *tr);
	uint8_t *bad = arena_alloc(&S->a, ns);
	uint32_t *defs = arena_alloc(&S->a, (nr ? nr : 1) * sizeof *defs);
	uint32_t *rs = arena_alloc(&S->a, (nr ? nr : 1) * sizeof *rs);   /* 1 + slot, or 0 */
	uint32_t *rn = arena_alloc(&S->a, (nr ? nr : 1) * sizeof *rn);   /* node */
	for (uint32_t s = 0; s < ns; s++) {
		build_tree(&S->a, &tr[s], f->slots[s].ty);
		bad[s] = !tr[s].ok;
		/* Before async lowering an affine local may have to be closed
		 * by the cancel glue, through its slot (docs/async.md §7). */
		if (S->pre && S->cancels && (f->flags & IRF_ASYNC) && type_is_affine(f->slots[s].ty))
			bad[s] = 1;
	}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (f->blocks[b].ins[i].dst < nr)
				defs[f->blocks[b].ins[i].dst]++;
	/* Which registers hold the address of a node of a slot: defined once,
	 * by addr, or by field or copy of such an address. */
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->dst >= nr || rs[in->dst])
					continue;
				if (in->op == IR_ADDR) {
					if (defs[in->dst] == 1) {
						rs[in->dst] = in->k + 1;
						rn[in->dst] = 0;
					} else {
						bad[in->k] = 1;
					}
					continue;
				}
				if ((in->op != IR_FIELD && in->op != IR_COPY) || in->a[0].kind != IRO_REG ||
				    !rs[in->a[0].reg])
					continue;
				uint32_t p = in->a[0].reg, s = rs[p] - 1;
				if (defs[in->dst] != 1 || bad[s]) {
					bad[s] = 1;
					continue;
				}
				const struct node_t *pn = &tr[s].nd[rn[p]];
				if (in->op == IR_FIELD && (in->k >= pn->n)) {
					bad[s] = 1;
					continue;
				}
				rs[in->dst] = s + 1;
				rn[in->dst] = in->op == IR_FIELD ? pn->first + in->k : rn[p];
			}
	/* Every use of such an address must be one the rewrite handles. */
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->sret != IR_NONE && in->sret < nr && rs[in->sret])
				bad[rs[in->sret] - 1] = 1;
			for (uint32_t k = 0; k < in->n; k++) {
				if (in->a[k].kind != IRO_REG || in->a[k].reg >= nr || !rs[in->a[k].reg])
					continue;
				uint32_t r = in->a[k].reg, s = rs[r] - 1;
				const struct node_t *nd = &tr[s].nd[rn[r]];
				int ok = 0;
				switch (in->op) {
				case IR_FIELD: case IR_COPY:
					ok = k == 0 && in->dst < nr && rs[in->dst] == s + 1;
					break;
				case IR_LOAD:
					ok = k == 0 && in->space == IRS_RAM && !nd->n && !nd->empty && !enum_leaf(nd->ty) &&
					     leaf_same(nd->ty, f->regs[in->dst].ty);
					break;
				case IR_STORE:
					ok = k == 0 && in->space == IRS_RAM && !nd->n && !nd->empty && !enum_leaf(nd->ty);
					break;
				case IR_GET_TAG:
					ok = k == 0 && in->space == IRS_RAM && !nd->n && enum_leaf(nd->ty) &&
					     f->regs[in->dst].ty == leaf_reg_type(nd->ty);
					break;
				case IR_SET_TAG:
					ok = k == 0 && !nd->n && enum_leaf(nd->ty);
					break;
				case IR_MEMCPY:
					ok = in->ty == nd->ty && (k == 0 || in->space == IRS_RAM);
					break;
				default:
					break;
				}
				if (!ok)
					bad[s] = 1;
			}
		}
	/* A memcpy between a slot that goes and memory loads or stores each
	 * leaf; an enum leaf's register holds its tag, which neither does, so
	 * its slot stays (until no more slots stay for this). */
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->op != IR_MEMCPY || in->n < 2)
					continue;
				uint32_t r[2] = {IR_NONE, IR_NONE};
				int g[2] = {0, 0};
				for (int k = 0; k < 2; k++) {
					if (in->a[k].kind == IRO_REG && in->a[k].reg < nr && rs[in->a[k].reg]) {
						r[k] = in->a[k].reg;
						g[k] = !bad[rs[r[k]] - 1];
					}
				}
				if (g[0] == g[1])
					continue;
				int k = g[0] ? 0 : 1;
				const struct tree *t = &tr[rs[r[k]] - 1];
				const struct node_t *nd = &t->nd[rn[r[k]]];
				for (uint32_t l = nd->lo; l < nd->hi; l++)
					if (enum_leaf(t->nd[t->leaf_node[l]].ty)) {
						bad[rs[r[k]] - 1] = 1;
						changed = 1;
						break;
					}
			}
	}
	uint32_t done = 0, lo = f->nregs;
	for (uint32_t s = 0; s < ns; s++) {
		if (bad[s])
			continue;
		struct tree *t = &tr[s];
		t->reg = arena_alloc(&S->a, (t->nleaves + 1) * sizeof *t->reg);
		for (uint32_t l = 0; l < t->nleaves; l++) {
			const char *sn = f->slots[s].name;
			const char *name = NULL;
			if (sn) {
				char buf[256];
				size_t k = (size_t)snprintf(buf, sizeof buf, "%s", sn);
				uint32_t parts[4 * OPT_SROA_MAX_LEAVES];
				uint32_t np = 0;
				for (uint32_t x = t->leaf_node[l]; x != 0; x = t->nd[x].parent)
					parts[np++] = x;
				while (np-- && k < sizeof buf) {
					const struct node_t *pn = &t->nd[parts[np]];
					if (pn->name)
						k += (size_t)snprintf(buf + k, sizeof buf - k, ".%s", pn->name);
					else
						k += (size_t)snprintf(buf + k, sizeof buf - k, ".%u", pn->field);
				}
				name = arena_strndup(&S->ir->a, buf, strlen(buf));
			}
			struct type *lt = leaf_reg_type(t->nd[t->leaf_node[l]].ty);
			/* a reference that names no space: the type its loads give (or
			 * its stores take), the same one with "ram", so that the
			 * copies the rewrite leaves coalesce */
			const struct type *nl = norm(lt);
			for (uint32_t b = 0; nl && nl->kind == TY_REF && !nl->name && b < f->nblocks; b++)
				for (uint32_t i = 0; i < f->blocks[b].n; i++) {
					const struct ir_insn *in = &f->blocks[b].ins[i];
					if ((in->op != IR_LOAD && in->op != IR_STORE) || in->a[0].kind != IRO_REG ||
					    in->a[0].reg >= nr || rs[in->a[0].reg] != s + 1 ||
					    rn[in->a[0].reg] != t->leaf_node[l])
						continue;
					const struct type *vt = in->op == IR_LOAD ? f->regs[in->dst].ty
						: in->a[1].kind == IRO_REG ? f->regs[in->a[1].reg].ty : NULL;
					if (vt && leaf_same(lt, vt)) {
						lt = (struct type *)vt;
						nl = NULL;
						break;
					}
				}
			t->reg[l] = ir_reg_new(S->ir, f, lt, name);
		}
		done++;
		S->leaves += t->nleaves;
	}
	if (!done)
		return 0;
	uint32_t hi = f->nregs;
	/* The rewrite. */
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			struct ir_insn *in = &f->blocks[b].ins[i];
			uint32_t r0 = in->n && in->a[0].kind == IRO_REG && in->a[0].reg < nr ? in->a[0].reg
				: IR_NONE;
			uint32_t r1 = in->n > 1 && in->a[1].kind == IRO_REG && in->a[1].reg < nr
				? in->a[1].reg : IR_NONE;
			int g0 = r0 != IR_NONE && rs[r0] && !bad[rs[r0] - 1];
			int g1 = r1 != IR_NONE && rs[r1] && !bad[rs[r1] - 1];
			struct seq q = {0};
			switch (in->op) {
			case IR_ADDR:
				if (in->dst < nr && rs[in->dst] && !bad[in->k])
					in->op = DEAD_OP;
				continue;
			case IR_FIELD: case IR_COPY:
				if (g0 && in->dst < nr && rs[in->dst])
					in->op = DEAD_OP;
				continue;
			case IR_LOAD:
				if (g0) {
					struct tree *t = &tr[rs[r0] - 1];
					in->op = IR_COPY;
					in->space = 0;
					in->a[0].reg = t->reg[t->nd[rn[r0]].lo];
				}
				continue;
			case IR_GET_TAG:   /* an enum leaf: its register holds the tag */
				if (g0) {
					struct tree *t = &tr[rs[r0] - 1];
					in->op = IR_COPY;
					in->space = 0;
					in->a[0].reg = t->reg[t->nd[rn[r0]].lo];
				}
				continue;
			case IR_SET_TAG:
				if (g0) {
					struct tree *t = &tr[rs[r0] - 1];
					struct ir_opnd v = {IRO_IMM, 0, (int64_t)in->k};
					emit_copy(&S->ir->a, &q, t->reg[t->nd[rn[r0]].lo], v, in->sp);
					splice(S, f, b, i, &q);
					i += q.n - 1;
				}
				continue;
			case IR_STORE:
				if (g0) {
					struct tree *t = &tr[rs[r0] - 1];
					struct ir_opnd v = in->a[1];
					emit_copy(&S->ir->a, &q, t->reg[t->nd[rn[r0]].lo], v, in->sp);
					splice(S, f, b, i, &q);
					i += q.n - 1;
				}
				continue;
			case IR_MEMCPY: {
				if (!g0 && !g1)
					continue;
				span sp = in->sp;
				int space = in->space;
				struct tree *td = g0 ? &tr[rs[r0] - 1] : NULL, *ts = g1 ? &tr[rs[r1] - 1] : NULL;
				const struct node_t *nd = td ? &td->nd[rn[r0]] : NULL;
				const struct node_t *nsrc = ts ? &ts->nd[rn[r1]] : NULL;
				uint32_t cnt = nd ? nd->hi - nd->lo : nsrc->hi - nsrc->lo;
				for (uint32_t l = 0; l < cnt; l++) {
					if (td && ts) {
						struct ir_opnd o = {IRO_REG, ts->reg[nsrc->lo + l], 0};
						emit_copy(&S->ir->a, &q, td->reg[nd->lo + l], o, sp);
					} else if (td) {
						uint32_t a = leaf_addr(S, f, td, rn[r0], nd->lo + l, r1, sp, &q);
						struct ir_insn x = mk(IR_LOAD, sp);
						struct ir_opnd o = {IRO_REG, a, 0};
						x.dst = td->reg[nd->lo + l];
						x.space = (uint8_t)space;
						x.a = &o;
						x.n = 1;
						seq_add(&S->ir->a, &q, &x, 1);
					} else {
						uint32_t a = leaf_addr(S, f, ts, rn[r1], nsrc->lo + l, r0, sp, &q);
						struct ir_insn x = mk(IR_STORE, sp);
						struct ir_opnd o[2] = {{IRO_REG, a, 0},
								       {IRO_REG, ts->reg[nsrc->lo + l], 0}};
						int dst_space = ir_space_of(f->regs[a].ty->name);
						x.space = (uint8_t)(dst_space ? dst_space : IRS_RAM);
						x.a = o;
						x.n = 2;
						seq_add(&S->ir->a, &q, &x, 2);
					}
				}
				splice(S, f, b, i, &q);
				i += q.n;
				i--;
				continue;
			}
			default:
				continue;
			}
		}
	compact(f);
	/* Slots nobody's address refers to any more go. */
	uint32_t *smap = arena_alloc(&S->a, ns * sizeof *smap);
	uint32_t m = 0;
	for (uint32_t s = 0; s < ns; s++) {
		smap[s] = m;
		if (bad[s])
			f->slots[m++] = f->slots[s];
	}
	f->nslots = m;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (f->blocks[b].ins[i].op == IR_ADDR)
				f->blocks[b].ins[i].k = smap[f->blocks[b].ins[i].k];
	define_leaves(S, f, lo, hi);
	S->slots += done;
	return done;
}

/* Addresses computed twice in a block (docs/passes.md §9): a later
 * `global @s` or `addr $k` (written only there) reads the earlier one's
 * register (written only there, of the same type). Returns how many. */
static uint32_t same_addresses(struct inl *S, struct ir_func *f)
{
	uint32_t nr = f->nregs, made = 0;
	if (!nr)
		return 0;
	uint32_t *defs = arena_alloc(&S->a, nr * sizeof *defs);
	uint32_t *uses = arena_alloc(&S->a, nr * sizeof *uses);
	uint32_t *to = arena_alloc(&S->a, nr * sizeof *to);
	count_regs(f, defs, uses);
	for (uint32_t r = 0; r < nr; r++)
		to[r] = r;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *x = &bb->ins[i];
			if ((x->op != IR_GLOBAL && x->op != IR_ADDR) || x->dst == IR_NONE || defs[x->dst] != 1)
				continue;
			for (uint32_t j = 0; j < i; j++) {
				const struct ir_insn *y = &bb->ins[j];
				if (y->op != x->op || y->dst == IR_NONE || defs[y->dst] != 1 ||
				    f->regs[y->dst].ty != f->regs[x->dst].ty ||
				    (x->op == IR_GLOBAL ? y->glob != x->glob : y->k != x->k))
					continue;
				to[x->dst] = y->dst;
				x->op = DEAD_OP;
				made++;
				break;
			}
		}
	}
	if (!made)
		return 0;
	compact(f);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			struct ir_insn *x = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < x->n; k++)
				if (x->a[k].kind == IRO_REG)
					x->a[k].reg = to[x->a[k].reg];
			if (x->sret != IR_NONE)
				x->sret = to[x->sret];
		}
	return made;
}

/* A tag just stored (docs/passes.md §9): in a block, `get_tag p` after
 * `set_tag p, k` with nothing between that writes memory (p one register,
 * or two addresses of one slot) is k. A fieldless enum passed by value
 * (input(pullup), Mode.Idle as u8) is a slot written by set_tag and read
 * by get_tag; once read here, nothing reads the slot. Returns how many. */
static uint32_t stored_tags(struct inl *S, struct ir_func *f)
{
	uint32_t nr = f->nregs, made = 0;
	if (!nr)
		return 0;
	uint32_t *defs = arena_alloc(&S->a, nr * sizeof *defs);
	uint32_t *uses = arena_alloc(&S->a, nr * sizeof *uses);
	count_regs(f, defs, uses);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		uint32_t at = IR_NONE, slot = IR_NONE;
		int64_t tag = 0;
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *x = &bb->ins[i];
			if (x->op == IR_GET_TAG && x->a[0].kind == IRO_REG && at != IR_NONE &&
			    x->dst < nr && f->regs[x->dst].ty && f->regs[x->dst].ty->kind == TY_INT) {
				uint32_t p = x->a[0].reg, ps = IR_NONE;
				for (uint32_t j = 0; j < i && slot != IR_NONE; j++)
					if (bb->ins[j].op == IR_ADDR && bb->ins[j].dst == p && defs[p] == 1)
						ps = bb->ins[j].k;
				if (p == at || (ps != IR_NONE && ps == slot)) {
					struct ir_opnd *o = arena_alloc(&S->ir->a, sizeof *o);
					o->kind = IRO_IMM;
					o->reg = 0;
					o->imm = tag;
					x->op = IR_COPY;
					x->a = o;
					x->n = 1;
					x->space = 0;
					made++;
					continue;
				}
			}
			if (x->op == IR_SET_TAG && x->a[0].kind == IRO_REG) {
				at = x->a[0].reg;
				tag = x->k;
				slot = IR_NONE;
				for (uint32_t j = 0; j < i; j++)
					if (bb->ins[j].op == IR_ADDR && bb->ins[j].dst == at && defs[at] == 1)
						slot = bb->ins[j].k;
				continue;
			}
			switch (x->op) {
			case IR_STORE: case IR_MEMCPY: case IR_FILL: case IR_SET_LEN: {
				/* A write into another slot of the frame leaves it. */
				uint32_t ds = IR_NONE, d = x->a[0].kind == IRO_REG ? x->a[0].reg : IR_NONE;
				/* d's slot: back through field, elem, payload and copy. */
				for (uint32_t hop = 0; hop < 8 && d != IR_NONE && slot != IR_NONE && ds == IR_NONE;
				     hop++) {
					uint32_t nd = IR_NONE;
					for (uint32_t j = 0; j < i; j++) {
						const struct ir_insn *y = &bb->ins[j];
						if (y->dst != d || defs[d] != 1)
							continue;
						if (y->op == IR_ADDR)
							ds = y->k;
						else if ((y->op == IR_FIELD || y->op == IR_ELEM || y->op == IR_PAYLOAD ||
							  y->op == IR_COPY) && y->a[0].kind == IRO_REG)
							nd = y->a[0].reg;
					}
					d = nd;
				}
				if (ds == IR_NONE || ds == slot)
					at = IR_NONE;
				break;
			}
			case IR_CALL: case IR_INTRINSIC: case IR_SPAWN: case IR_FUTURE:
				at = IR_NONE;
				break;
			default:
				if (x->dst == at)
					at = IR_NONE;
				break;
			}
		}
	}
	return made;
}

/* Slots nothing reads (docs/passes.md §9): every use of an address derived
 * from the slot (by copy, field, elem or payload) writes through it
 * (store, set_tag, memcpy or fill into it, set_len): the writes go, then
 * the slot. Returns how many slots. */
static uint32_t unread_slots(struct inl *S, struct ir_func *f)
{
	uint32_t ns = f->nslots, nr = f->nregs, gone = 0;
	if (!ns || !nr)
		return 0;
	uint32_t *slot = arena_alloc(&S->a, nr * sizeof *slot);   /* 1 + slot */
	uint8_t *read = arena_alloc(&S->a, ns);
	/* A branch join may select addresses of different slots. Only follow
	 * a unique definition, treating any address we lose track of as read. */
	uint32_t *defs = arena_alloc(&S->a, nr * sizeof *defs);
	uint32_t *uses = arena_alloc(&S->a, nr * sizeof *uses);
	count_regs(f, defs, uses);
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->dst == IR_NONE || in->dst < f->nparams || defs[in->dst] != 1)
					continue;
				if (in->op == IR_ADDR)
					slot[in->dst] = in->k + 1;
				else if ((in->op == IR_COPY || in->op == IR_FIELD || in->op == IR_ELEM ||
					  in->op == IR_PAYLOAD) && in->a[0].kind == IRO_REG &&
					 slot[in->a[0].reg])
					slot[in->dst] = slot[in->a[0].reg];
			}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->sret != IR_NONE && slot[in->sret])
				read[slot[in->sret] - 1] = 1;
			if (in->op == IR_ADDR && !slot[in->dst])
				read[in->k] = 1;
			for (uint32_t k = 0; k < in->n; k++) {
				if (in->a[k].kind != IRO_REG || !slot[in->a[k].reg])
					continue;
				int writes = k == 0 && (in->op == IR_STORE || in->op == IR_SET_TAG ||
							in->op == IR_MEMCPY || in->op == IR_FILL ||
							in->op == IR_SET_LEN);
				int derives = k == 0 && (in->op == IR_COPY || in->op == IR_FIELD ||
							 in->op == IR_ELEM || in->op == IR_PAYLOAD) &&
					      slot[in->dst] == slot[in->a[k].reg];
				if (!writes && !derives)
					read[slot[in->a[k].reg] - 1] = 1;
			}
		}
	for (uint32_t s = 0; s < ns; s++)
		gone += !read[s];
	if (!gone)
		return 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->n && in->a[0].kind == IRO_REG && slot[in->a[0].reg] &&
			    !read[slot[in->a[0].reg] - 1] &&
			    (in->op == IR_STORE || in->op == IR_SET_TAG || in->op == IR_MEMCPY ||
			     in->op == IR_FILL || in->op == IR_SET_LEN))
				in->op = DEAD_OP;
		}
	compact(f);
	opt_dce(f);
	/* The slots go when no addr names them any more. */
	uint8_t *named = arena_alloc(&S->a, ns);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (f->blocks[b].ins[i].op == IR_ADDR)
				named[f->blocks[b].ins[i].k] = 1;
	uint32_t *smap = arena_alloc(&S->a, ns * sizeof *smap), m = 0;
	for (uint32_t s = 0; s < ns; s++) {
		smap[s] = m;
		if (named[s])
			f->slots[m++] = f->slots[s];
	}
	f->nslots = m;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			if (f->blocks[b].ins[i].op == IR_ADDR)
				f->blocks[b].ins[i].k = smap[f->blocks[b].ins[i].k];
	S->unread += gone;
	return gone;
}

/* ---- 4. copies ------------------------------------------------------------------ */


/* Within a block (docs/passes.md §9):
 *
 *   forwarding  `%d = copy %s` where d is written only there and read
 *               only later in the same block, with s unchanged until the
 *               last read: the reads read s, and the copy goes;
 *   folding     `%t = OP …; …; %n = copy %t` where t is written and read
 *               only there and nothing between reads or writes n: OP
 *               writes n, and the copy goes.
 *
 * Returns how many copies went. */
static uint32_t copies(struct inl *S, struct ir_func *f)
{
	uint32_t nr = f->nregs, total = 0;
	if (!nr)
		return 0;
	uint32_t *defs = arena_alloc(&S->a, nr * sizeof *defs);
	uint32_t *uses = arena_alloc(&S->a, nr * sizeof *uses);
	for (int changed = 1; changed;) {
		changed = 0;
		count_regs(f, defs, uses);
		for (uint32_t b = 0; b < f->nblocks; b++) {
			struct ir_block *bb = &f->blocks[b];
			for (uint32_t i = 0; i < bb->n; i++) {
				struct ir_insn *c = &bb->ins[i];
				if (c->op != IR_COPY || c->a[0].kind != IRO_REG || c->dst == c->a[0].reg)
					continue;
				uint32_t d = c->dst, s = c->a[0].reg;
				if (f->regs[d].ty != f->regs[s].ty)
					continue;
				/* Folding: the copy's source was computed just for it. */
				if (defs[s] == 1 && uses[s] == 1 && s >= f->nparams) {
					uint32_t j = i;
					while (j-- > 0 && (bb->ins[j].op == DEAD_OP || bb->ins[j].dst != s))
						;
					int ok = j != UINT32_MAX;
					for (uint32_t k = j + 1; ok && k < i; k++)
						ok = bb->ins[k].op == DEAD_OP ||
						     (!insn_reads(&bb->ins[k], d) && bb->ins[k].dst != d);
					if (ok) {
						bb->ins[j].dst = d;
						c->op = DEAD_OP;
						changed = 1;
						total++;
						defs[s] = 0;
						continue;
					}
				}
				/* Forwarding: every read of d follows in this block. */
				if (defs[d] != 1 || d < f->nparams)
					continue;
				uint32_t reads = 0, last = i;
				int ok = 1;
				for (uint32_t k = i + 1; k < bb->n && ok; k++) {
					const struct ir_insn *x = &bb->ins[k];
					if (x->op == DEAD_OP)
						continue;
					if (insn_reads(x, d)) {
						for (uint32_t j = 0; j < x->n; j++)
							reads += x->a[j].kind == IRO_REG && x->a[j].reg == d;
						reads += x->sret == d;
						last = k;
					}
					if (reads == uses[d])
						break;
					if (x->dst == s)
						ok = 0;
				}
				if (!ok || reads != uses[d])
					continue;
				for (uint32_t k = i + 1; k <= last; k++) {
					struct ir_insn *x = &bb->ins[k];
					if (x->op == DEAD_OP)
						continue;
					for (uint32_t j = 0; j < x->n; j++)
						if (x->a[j].kind == IRO_REG && x->a[j].reg == d)
							x->a[j].reg = s;
					if (x->sret == d)
						x->sret = s;
				}
				c->op = DEAD_OP;
				changed = 1;
				total++;
				uses[s] += uses[d];
				uses[d] = 0;
				defs[d] = 0;
			}
		}
		compact(f);
	}
	S->copies += total;
	return total;
}

/* A slice of constant bounds (`%s = mkslice %p, lo, hi`, s written only
 * there, p written once): `len %s` is hi - lo, and `elem %s, i` is the
 * element lo + i of the array at p (docs/passes.md §9). Returns how many
 * instructions changed. */
static uint32_t slices(struct inl *S, struct ir_func *f)
{
	uint32_t nr = f->nregs, made = 0;
	if (!nr)
		return 0;
	uint32_t *defs = arena_alloc(&S->a, nr * sizeof *defs);
	uint32_t *uses = arena_alloc(&S->a, nr * sizeof *uses);
	const struct ir_insn **def = arena_alloc(&S->a, nr * sizeof *def);
	count_regs(f, defs, uses);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE)
				def[in->dst] = in;
		}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			struct ir_insn *in = &f->blocks[b].ins[i];
			if ((in->op != IR_LEN && in->op != IR_ELEM) || in->a[0].kind != IRO_REG)
				continue;
			uint32_t sr = in->a[0].reg;
			/* through copies: a slice a split aggregate held (sroa) */
			for (uint32_t hop = 0; hop < 8 && defs[sr] == 1 && def[sr] && def[sr]->op == IR_COPY &&
			     def[sr]->a[0].kind == IRO_REG; hop++)
				sr = def[sr]->a[0].reg;
			const struct ir_insn *m = def[sr];
			if (defs[sr] != 1 || !m || m->op != IR_MKSLICE || m->a[0].kind != IRO_REG ||
			    m->a[1].kind != IRO_IMM || m->a[2].kind != IRO_IMM ||
			    defs[m->a[0].reg] != 1)
				continue;
			const struct type *at = f->regs[m->a[0].reg].ty;
			if (!at || at->kind != TY_REF || !at->a || at->a->kind != TY_ARRAY ||
			    at->a->sub != ARR_FIXED)
				continue;
			int64_t lo = m->a[1].imm, hi = m->a[2].imm;
			if (in->op == IR_LEN) {
				struct ir_opnd *o = arena_alloc(&S->ir->a, sizeof *o);
				o->kind = IRO_IMM;
				o->imm = hi - lo;
				in->op = IR_COPY;
				in->a = o;
				in->n = 1;
				made++;
			} else if ((lo == 0 || in->a[1].kind == IRO_IMM) &&
				   /* not through a flash slice passed as a ram one (§5) */
				   (ir_space_of(at->name) == IRS_FLASH) ==
				   (ir_space_of(f->regs[in->a[0].reg].ty->name) == IRS_FLASH)) {
				struct ir_opnd *o = arena_alloc(&S->ir->a, 2 * sizeof *o);
				o[0].kind = IRO_REG;
				o[0].reg = m->a[0].reg;
				o[0].imm = 0;
				o[1] = in->a[1];
				if (lo)
					o[1].imm += lo;
				in->a = o;
				made++;
			}
		}
	return made;
}

/* Constants through a `var` within a block (docs/passes.md §9): a register
 * written more than once (`var c = 1 | …; if f { c |= 16 }`, its branches
 * folded) is not a constant to the folding, but between two of its writes
 * in one block its value is known; and/or/xor/add/sub/shl/shr of an
 * unsigned integer whose operands are then known become a `copy` of the
 * result, and a `store`'s or a `copy`'s operand the known value. Returns
 * how many instructions changed. */
static uint32_t block_consts(struct inl *S, struct ir_func *f)
{
	uint32_t nr = f->nregs, made = 0;
	if (!nr)
		return 0;
	uint8_t *known = arena_alloc(&S->a, nr);
	uint64_t *val = arena_alloc(&S->a, nr * sizeof *val);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		memset(known, 0, nr);
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			int op = in->op;
			int fold = op == IR_AND || op == IR_OR || op == IR_XOR || op == IR_ADD ||
				   op == IR_SUB || op == IR_SHL || op == IR_SHR;
			if ((fold && in->n == 2) || (op == IR_COPY && in->n == 1) ||
			    (op == IR_STORE && in->n == 2))
				for (uint32_t k = op == IR_STORE ? 1 : 0; k < in->n; k++) {
					struct ir_opnd *o = &in->a[k];
					if (o->kind != IRO_REG || o->reg >= nr || !known[o->reg])
						continue;
					struct ir_opnd *na = arena_alloc(&S->ir->a, in->n * sizeof *na);
					memcpy(na, in->a, in->n * sizeof *na);
					na[k].kind = IRO_IMM;
					na[k].imm = (int64_t)val[o->reg];
					na[k].reg = 0;
					in->a = na;
					made++;
				}
			uint32_t d = in->dst;
			if (d == IR_NONE || d >= nr)
				continue;
			known[d] = 0;
			const struct type *t = norm(f->regs[d].ty);
			if (!t || t->kind != TY_INT || t->bits == 0 || t->bits > 64 ||
			    (t->flags & (INT_SIGNED | INT_ENDIAN | INT_VAR | INT_FIXED)))
				continue;
			uint64_t m = t->bits == 64 ? ~0ull : (1ull << t->bits) - 1;
			if (op == IR_COPY && in->n == 1 && in->a[0].kind == IRO_IMM) {
				known[d] = 1;
				val[d] = (uint64_t)in->a[0].imm & m;
				continue;
			}
			if (!fold || in->n != 2 || in->a[0].kind != IRO_IMM || in->a[1].kind != IRO_IMM)
				continue;
			uint64_t x = (uint64_t)in->a[0].imm & m, y = (uint64_t)in->a[1].imm, r;
			switch (op) {
			case IR_AND: r = x & y; break;
			case IR_OR: r = x | y; break;
			case IR_XOR: r = x ^ y; break;
			case IR_ADD: r = x + y; break;
			case IR_SUB: r = x - y; break;
			case IR_SHL: if (y >= t->bits) continue; r = x << y; break;
			default: if (y >= t->bits) continue; r = x >> y; break;
			}
			r &= m;
			struct ir_opnd *o = arena_alloc(&S->ir->a, sizeof *o);
			o->kind = IRO_IMM;
			o->reg = 0;
			o->imm = (int64_t)r;
			in->op = IR_COPY;
			in->a = o;
			in->n = 1;
			known[d] = 1;
			val[d] = r;
			made++;
		}
	}
	return made;
}

/* Can block `to` be reached from block `from` (from itself counts only
 * when a path leads back to it) without passing block `avoid`? */
static int reaches(struct inl *S, const struct ir_func *f, uint32_t from, uint32_t to,
		   uint32_t avoid, int from_succ)
{
	uint32_t nb = f->nblocks, head = 0, tail = 0;
	uint8_t *seen = arena_alloc(&S->a, nb);
	uint32_t *q = arena_alloc(&S->a, nb * sizeof *q);
	if (from_succ) {
		const struct ir_insn *t = &f->blocks[from].ins[f->blocks[from].n - 1];
		for (uint32_t s = 0; s < t->nsucc; s++)
			if (t->succ[s] != avoid && !seen[t->succ[s]]) {
				seen[t->succ[s]] = 1;
				q[tail++] = t->succ[s];
			}
	} else if (from != avoid) {
		seen[from] = 1;
		q[tail++] = from;
	}
	while (head < tail) {
		uint32_t b = q[head++];
		if (b == to)
			return 1;
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t s = 0; s < t->nsucc; s++)
			if (t->succ[s] != avoid && !seen[t->succ[s]]) {
				seen[t->succ[s]] = 1;
				q[tail++] = t->succ[s];
			}
	}
	return 0;
}

static int is_unsigned_wide(const struct type *t)
{
	t = norm(t);
	return t && t->kind == TY_INT && !(t->flags & (INT_SIGNED | INT_ENDIAN | INT_VAR)) &&
	       t->bits > 8 && t->bits <= 64;
}

/* Loop counters to u8 (docs/passes.md §9): an unsigned register wider
 * than a byte, written only by `copy K` (K ≤ 255) and one `add r, D`
 * (D ≥ 1), read only by comparisons with immediates ≤ 255, by that add,
 * as an index (elem) and by casts, where every path to the add passes
 * the true edge of a guard `cbr (lt r, B)` with no other add between,
 * and max(B − 1, K) + D ≤ 255. Its values then never pass 255. Returns
 * how many registers. */
static uint32_t narrow(struct inl *S, struct ir_func *f)
{
	uint32_t nr = f->nregs, made = 0;
	if (!nr || !f->nblocks)
		return 0;
	uint32_t *defs = arena_alloc(&S->a, nr * sizeof *defs);
	uint32_t *uses = arena_alloc(&S->a, nr * sizeof *uses);
	count_regs(f, defs, uses);
	uint32_t *preds = arena_alloc(&S->a, f->nblocks * sizeof *preds);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t s = 0; s < t->nsucc; s++)
			preds[t->succ[s]]++;
	}
	for (uint32_t r = f->nparams; r < nr; r++) {
		if (!is_unsigned_wide(f->regs[r].ty) || !defs[r])
			continue;
		int64_t kmax = 0;
		uint32_t adds = 0, ab = 0, ai = 0, guards = 0, gb = 0;
		int64_t d = 0, bound = 0;
		int ok = 1;
		for (uint32_t b = 0; b < f->nblocks && ok; b++)
			for (uint32_t i = 0; i < f->blocks[b].n && ok; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->dst == r) {
					if (in->op == IR_COPY && in->a[0].kind == IRO_IMM && in->a[0].imm >= 0 &&
					    in->a[0].imm <= 255) {
						if (in->a[0].imm > kmax)
							kmax = in->a[0].imm;
					} else if (in->op == IR_ADD && in->a[0].kind == IRO_REG &&
						   in->a[0].reg == r && in->a[1].kind == IRO_IMM &&
						   in->a[1].imm >= 1 && in->a[1].imm <= 255) {
						adds++;
						ab = b;
						ai = i;
						d = in->a[1].imm;
					} else {
						ok = 0;
					}
					continue;
				}
				for (uint32_t k = 0; k < in->n && ok; k++) {
					if (in->a[k].kind != IRO_REG || in->a[k].reg != r)
						continue;
					unsigned fl = ir_op_flags(in->op);
					if (fl & IR_CMP) {
						const struct ir_opnd *o = &in->a[1 - k];
						ok = o->kind == IRO_IMM && o->imm >= 0 && o->imm <= 255;
						if (ok && in->op == IR_LT && k == 0 && i + 1 < f->blocks[b].n) {
							const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
							if (t->op == IR_CBR && t->a[0].kind == IRO_REG &&
							    t->a[0].reg == in->dst && uses[in->dst] == 1 &&
							    i + 2 == f->blocks[b].n) {
								guards++;
								gb = b;
								bound = o->imm;
							}
						}
					} else {
						ok = (in->op == IR_ELEM && k == 1) || in->op == IR_CAST;
					}
				}
				if (in->sret == r)
					ok = 0;
			}
		if (!ok || adds != 1 || guards != 1)
			continue;
		if ((bound > kmax + 1 ? bound - 1 : kmax) + d > 255)
			continue;
		const struct ir_insn *gt = &f->blocks[gb].ins[f->blocks[gb].n - 1];
		uint32_t tb = gt->succ[0], fb = gt->succ[1];
		if (tb == gb || tb == fb || preds[tb] != 1)
			continue;
		/* Every path to the add passes the guard's true edge last: the
		 * entry cannot reach it around T, the false edge cannot reach it
		 * around the guard, and it cannot reach itself around the guard. */
		if (reaches(S, f, 0, ab, tb, 0) || reaches(S, f, fb, ab, gb, 0) ||
		    reaches(S, f, ab, ab, gb, 1))
			continue;
		(void)ai;
		/* The register becomes a u8; an index use gets a cast to usize. */
		const struct type *wide = f->regs[r].ty;
		f->regs[r].ty = t_u8;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->op != IR_ELEM || in->a[1].kind != IRO_REG || in->a[1].reg != r)
					continue;
				uint32_t c = ir_reg_new(S->ir, f, (struct type *)wide, NULL);
				struct ir_insn x = mk(IR_CAST, in->sp);
				struct ir_opnd o = {IRO_REG, r, 0};
				x.dst = c;
				x.a = &o;
				x.n = 1;
				in->a[1].reg = c;
				struct seq q = {0};
				seq_add(&S->ir->a, &q, &x, 1);
				seq_add(&S->ir->a, &q, in, in->n);
				splice(S, f, b, i, &q);
				i++;
			}
		made++;
	}
	return made;
}

/* Registers nothing writes or reads any more (a parameter's copy, a
 * slot's scalar that folded away) lose their name, so the dump does not
 * list them. */
static void forget_unused(struct inl *S, struct ir_func *f)
{
	if (!f->nregs)
		return;
	uint32_t *defs = arena_alloc(&S->a, f->nregs * sizeof *defs);
	uint32_t *uses = arena_alloc(&S->a, f->nregs * sizeof *uses);
	count_regs(f, defs, uses);
	for (uint32_t r = f->nparams; r < f->nregs; r++)
		if (!defs[r] && !uses[r])
			f->regs[r].name = NULL;
}

/* ---- 5. the pass ------------------------------------------------------------------ */

static int name_cmp(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* After the folding (step 3): a function whose every call sat in a branch
 * the folding found dead, on a constant only async lowering knew (exec.full's
 * slots(), docs/passes.md §9), is called by nothing now and goes, and so
 * do the callees only it called. Entry points, handlers, the start, the
 * trap handler, the clock's init, a machine's poll and cancel and a function
 * without a body stay. Returns how many went. */
static uint32_t sweep_uncalled(struct inl *S)
{
	struct ir_program *ir = S->ir;
	uint32_t gone = 0, *refs = arena_alloc(&S->a, (S->n ? S->n : 1) * sizeof *refs);
	for (;;) {
		memset(refs, 0, (S->n ? S->n : 1) * sizeof *refs);
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			const struct ir_func *f = ir->funcs[i];
			for (uint32_t b = 0; b < f->nblocks; b++)
				for (uint32_t k = 0; k < f->blocks[b].n; k++) {
					const struct ir_insn *in = &f->blocks[b].ins[k];
					if (is_ref_insn(in) && in->callee != f && in->callee->mark < S->n)
						refs[in->callee->mark]++;
				}
		}
		uint32_t m = 0, before = ir->nfuncs;
		for (uint32_t i = 0; i < before; i++) {
			struct ir_func *f = ir->funcs[i];
			int keep = f->mark >= S->n || refs[f->mark] || S->keep[f->mark] ||
				   !(f->flags & IRF_LOWERED) ||
				   (f->flags & (IRF_ISR | IRF_MAIN | IRF_START | IRF_TRAP | IRF_INIT |
						IRF_CCALLBACK | IRF_RESET));
			for (uint32_t s = 0; !keep && s < ir->nstates; s++)
				keep = ir->states[s]->poll == f || ir->states[s]->cancel == f;
			if (keep)
				ir->funcs[m++] = f;
		}
		ir->nfuncs = m;
		gone += before - m;
		if (m == before)
			return gone;
	}
}

/* What each removed function's body went into, among the kept
 * functions, for --why (ir_program.inlined). */
static void record_inlined(struct inl *S, uint8_t *removed)
{
	struct ir_program *ir = S->ir;
	uint32_t n = 0;
	for (uint32_t g = 0; g < S->n; g++)
		n += removed[g];
	if (!n)
		return;
	struct ir_inlined *old = ir->inlined;   /* stage flatten's, kept */
	ir->inlined = arena_alloc(&ir->a, (ir->ninlined + n) * sizeof *ir->inlined);
	if (ir->ninlined)
		memcpy(ir->inlined, old, ir->ninlined * sizeof *ir->inlined);
	uint32_t *q = arena_alloc(&S->a, S->n * sizeof *q);
	uint32_t *stamp = arena_alloc(&S->a, S->n * sizeof *stamp);
	for (uint32_t i = 0; i < S->n; i++)
		stamp[i] = UINT32_MAX;
	for (uint32_t g = 0; g < S->n; g++) {
		if (!removed[g])
			continue;
		struct ir_inlined *r = &ir->inlined[ir->ninlined++];
		r->name = S->ir->funcs[g]->name;
		r->fn = S->ir->funcs[g];
		const char **into = arena_alloc(&ir->a, S->n * sizeof *into);
		uint32_t ni = 0, head = 0, tail = 0;
		q[tail++] = g;
		stamp[g] = g;
		while (head < tail) {
			uint32_t x = q[head++];
			for (uint32_t k = 0; k < S->nhosts[x]; k++) {
				uint32_t h = S->hosts[x][k];
				if (stamp[h] == g)
					continue;
				stamp[h] = g;
				if (removed[h])
					q[tail++] = h;
				else
					into[ni++] = S->ir->funcs[h]->name;
			}
		}
		qsort(into, ni, sizeof *into, name_cmp);
		r->into = into;
		r->ninto = ni;
	}
}

static int rv_size(const struct ir_program *ir)
{
	return ir->p && ir->p->opt == 1 && rv32_target(ir->p->manifest);
}

static int run_inline(struct ir_program *ir, int pre, int round)
{
	const char *who = pre ? "flatten" : "inline";
	if (ir->p && ir->p->opt == 3) {   /* [target] opt = "debug": every call stays */
		if (ir->log)
			fprintf(ir->log, "%s: off ([target] opt = \"debug\")\n", who);
		return 0;
	}
	struct inl S;
	memset(&S, 0, sizeof S);
	S.ir = ir;
	S.pre = pre;
	/* opt = "speed": a loop-free callee up to OPT_INLINE_SPEED is copied
	 * at every call after async lowering (docs/passes.md §9) */
	S.small = !pre && ir->p && ir->p->opt == 2 ? OPT_INLINE_SPEED : OPT_INLINE_SMALL;
	S.flat = OPT_INLINE_FLAT;
	/* A short RV32 call costs only 2 or 4 bytes. In explicit size mode
	 * don't duplicate larger helpers at every await. Keep the single-use
	 * rule and the allowance for by-value copies. */
	if (rv_size(ir))
		S.flat = S.small = 3;
	S.n = ir->nfuncs;
	uint32_t n = S.n ? S.n : 1;
	S.sites = arena_alloc(&S.a, n * sizeof *S.sites);
	S.keep = arena_alloc(&S.a, n);
	S.rec = arena_alloc(&S.a, n);
	S.hosts = arena_alloc(&S.a, n * sizeof *S.hosts);
	S.nhosts = arena_alloc(&S.a, n * sizeof *S.nhosts);
	S.caphosts = arena_alloc(&S.a, n * sizeof *S.caphosts);
	for (uint32_t i = 0; i < S.n; i++)
		ir->funcs[i]->mark = i;
	for (uint32_t i = 0; i < ir->nentries; i++)
		S.keep[ir->entries[i]->mark] = 1;
	for (uint32_t i = 0; i < ir->nvectors; i++)
		if (ir->vectors[i].fn)
			S.keep[ir->vectors[i].fn->mark] = 1;
	/* The machines' poll and cancel functions are entered from the task
	 * table; on the micro executor, exec.micro.run calls each task's poll
	 * once, and that call may take its body (docs/passes.md §9). */
	int executor = 0;
	for (uint32_t i = 0; i < S.n; i++)
		executor |= (ir->funcs[i]->flags & IRF_START) != 0;
	for (uint32_t i = 0; i < ir->nstates; i++) {
		if (ir->states[i]->poll && !executor)
			S.keep[ir->states[i]->poll->mark] = 1;
		if (ir->states[i]->cancel)
			S.keep[ir->states[i]->cancel->mark] = 1;
	}
	for (uint32_t i = 0; i < S.n; i++) {
		struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *in = &f->blocks[b].ins[k];
				if (pre ? is_ref_insn(in) : is_call(in))
					S.sites[in->callee->mark]++;
				S.cancels |= in->op == IR_CANCEL;
			}
	}
	find_recursion(&S);

	/* 1. Inline, callees first. */
	uint32_t *order = bottom_up(&S);
	for (uint32_t k = 0; k < S.n; k++) {
		struct ir_func *f = ir->funcs[order[k]];
		if (f->flags & IRF_LOWERED)
			inline_into(&S, f);
	}

	for (uint32_t i = 0; S.pre && i < S.n; i++)   /* the marks of step 1 go */
		for (uint32_t b = 0; b < ir->funcs[i]->nblocks; b++)
			for (uint32_t k = 0; k < ir->funcs[i]->blocks[b].n; k++)
				if (ir->funcs[i]->blocks[b].ins[k].op == IR_CALL)
					ir->funcs[i]->blocks[b].ins[k].aux &= (uint8_t)~INL_FROM_PLAIN;

	/* 1b. opt = "speed" on a host, the first round: a recursive
	 * function's own calls get its body once. */
	uint32_t unrolled = 0, based = 0;
	for (uint32_t i = 0; !pre && !round && ir->p && ir->p->opt == 2 && ir->p->host_mf && i < S.n; i++)
		if (S.rec[i] && !S.keep[i] && (ir->funcs[i]->flags & IRF_LOWERED)) {
			struct ir_func *g0 = snapshot(&S, ir->funcs[i]);
			unrolled += unroll_self(&S, ir->funcs[i]);
			based += base_self(&S, ir->funcs[i], g0);
		}

	/* 2. Functions nothing calls any more go. */
	uint8_t *removed = arena_alloc(&S.a, n);
	uint32_t m = 0, nremoved = 0;
	for (uint32_t i = 0; i < S.n; i++) {
		if (!S.sites[i] && !S.keep[i] && S.nhosts[i]) {
			removed[i] = 1;
			nremoved++;
		}
	}
	record_inlined(&S, removed);
	const char **names = arena_alloc(&S.a, n * sizeof *names);
	uint32_t nnames = 0;
	for (uint32_t i = 0; i < S.n; i++)
		if (S.nhosts[i])
			names[nnames++] = ir->funcs[i]->name;
	for (uint32_t i = 0; i < S.n; i++)
		if (!removed[i])
			ir->funcs[m++] = ir->funcs[i];
	ir->nfuncs = m;

	/* 3. Slots to registers and copies, then the constant folding again,
	 * and the copies it leaves. */
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (!(f->flags & IRF_LOWERED))
			continue;
		sroa(&S, f);
		slices(&S, f);
		same_addresses(&S, f);
		stored_tags(&S, f);
		copies(&S, f);
	}
	struct opt_fold st;
	memset(&st, 0, sizeof st);
	opt_fold(ir, &st);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (!(f->flags & IRF_LOWERED))
			continue;
		block_consts(&S, f);
		copies(&S, f);
		if (stored_tags(&S, f))
			copies(&S, f);
		opt_dce(f);
		unread_slots(&S, f);
		narrow(&S, f);
		forget_unused(&S, f);
	}
	/* 4. What the folding left uncalled. */
	if (!pre)
		nremoved += sweep_uncalled(&S);
	/* A constant the unread slots copied from flash is unused now. */
	st.statics += opt_sweep_statics(ir);
	/* Does a call pass a constant now that folds its callee small (a pin
	 * loaded from a manifest's constant before the folding)? Then one
	 * more round (pass_inline). */
	int again = 0;
	for (uint32_t i = 0; i < ir->nfuncs && !again && !pre; i++) {
		struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; f->flags & IRF_LOWERED && b < f->nblocks && !again; b++)
			for (uint32_t k = 0; k < f->blocks[b].n && !again; k++) {
				const struct ir_insn *in = &f->blocks[b].ins[k];
				if (!is_call(in) || in->callee == f || in->callee->mark >= S.n ||
				    !exact_types(&S, f, in))
					continue;
				const struct ir_func *g = in->callee;
				int loops;
				if (!(g->flags & IRF_LOWERED) || (g->flags & (IRF_MAIN | IRF_ISR | IRF_FAILED | IRF_NOINLINE)) ||
				    S.keep[g->mark] || S.rec[g->mark] || !g->nblocks || ram_split(f, g) ||
				    (slot_bytes(g) > OPT_INLINE_FRAME && slot_bytes(f) > OPT_INLINE_FRAME))
					continue;
				/* small now (its body folded after the round), or at the call */
				again = (body_cost(g, &loops) <= S.small && !loops) ||
					folded_cost(&S, g, in) <= S.small;
			}
	}

	if (ir->log) {
		fprintf(ir->log, "%s: inlined %u %s", who, S.calls, plural(S.calls, "call", "calls"));
		if (pre)
			fprintf(ir->log, " and %u awaited %s", S.flattened,
				plural(S.flattened, "leaf wait", "leaf waits"));
		fprintf(ir->log, " of %u %s", nnames, plural(nnames, "function", "functions"));
		for (uint32_t i = 0; i < nnames; i++)
			fprintf(ir->log, "%s%s", i ? ", " : ": ", names[i]);
		fprintf(ir->log, "; removed %u %s", nremoved, plural(nremoved, "function", "functions"));
		if (unrolled)
			fprintf(ir->log, "; %u recursive %s got the body once", unrolled,
				plural(unrolled, "call", "calls"));
		if (based)
			fprintf(ir->log, "; %u recursive %s got the base case", based,
				plural(based, "call", "calls"));
		fputc('\n', ir->log);
		fprintf(ir->log, "%s: %u %s became %u %s, %u unread %s went; %u %s went; folded "
			"%u %s of constants and %u %s; %u register %s became field_rmw; dropped %u %s\n",
			who, S.slots, plural(S.slots, "slot", "slots"), S.leaves,
			plural(S.leaves, "register", "registers"), S.unread,
			plural(S.unread, "slot", "slots"), S.copies,
			plural(S.copies, "copy", "copies"), st.loads, plural(st.loads, "load", "loads"),
			st.ops + st.branches, plural(st.ops + st.branches, "operation", "operations"),
			st.rmw, plural(st.rmw, "write", "writes"), st.statics,
			plural(st.statics, "static", "statics"));
	}
	arena_free(&S.a);
	return again;
}

int pass_inline(struct ir_program *ir)
{
	/* At most two more rounds (docs/passes.md §9, "small at the call"). */
	for (int round = 0; round < 3; round++)
		if (run_inline(ir, 0, round) <= 0)
			break;
	/* opt = "speed": check elimination once more, now that inlining has
	 * put the callers' constants and loop bounds before the callees'
	 * checks (docs/passes.md §9, step 5). On hosts, inlining can also
	 * expose a growing array's length updates to the range analysis
	 * once the reference in its enclosing record is a register. */
	if (ir->p && (ir->p->opt == 2 ||
	    (target_is_host && ir->ds_region && ir->ninlined && ir->p->opt != 3)))
		return pass_checks(ir);
	return 0;
}

/* Stage flatten (docs/passes.md §9.1): the same inlining before async
 * lowering, in a program with async functions, and the awaited leaf
 * waits copied into the machines that await them. */
int pass_flatten(struct ir_program *ir)
{
	int async = 0;
	for (uint32_t i = 0; i < ir->nfuncs && !async; i++)
		async = (ir->funcs[i]->flags & IRF_ASYNC) != 0;
	if (!async) {
		if (ir->log)
			fprintf(ir->log, "flatten: no async fn\n");
		return 0;
	}
	run_inline(ir, 1, 0);
	return 0;
}
