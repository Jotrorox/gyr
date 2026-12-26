/* Lower the phi-free control-flow graph to Wasm's lexical labels. A
 * forward jump exits a block, a back edge continues a loop. The common
 * path needs no program counter, no dispatch loop, and no recursion. */
#include "wasm_impl.h"
#include "opt_speed.h"

struct scope {
	uint32_t start, end, depth;
	struct scope *next;
	int loop;
};

struct plan {
	struct scope *forward, *back;
	struct scope **open, **active;
	uint8_t *choice, *removed;
	struct w_table **tables;
	uint32_t depth;
};

static const struct ir_insn *term(struct ir_func *f, uint32_t b)
{
	const struct ir_block *block = &f->blocks[b];
	return &block->ins[block->n - 1];
}

static struct w_table *new_table(struct w_gen *g, uint32_t n)
{
	struct w_table *t = arena_alloc(g->m->a, sizeof *t + (n + 1) * sizeof *t->target);
	t->n = n;
	return t;
}

/* Find dense integer matches before opening scopes. Every case needs
 * a label, including the first arm next to the branch. A hole in the
 * range jumps to the same target as an out-of-range index. */
static void tables(struct w_gen *g, struct plan *p, const uint32_t *pred)
{
	struct ir_func *f = g->f;
	arena *a = &g->m->tmp;
	uint32_t *uses = arena_alloc(a, f->nregs * sizeof *uses);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t j = 0; j < in->n; j++)
				if (in->a[j].kind == IRO_REG)
					uses[in->a[j].reg]++;
			if (in->sret != IR_NONE)
				uses[in->sret]++;
		}
	struct opt_switch *s = arena_alloc(a, sizeof *s);
	uint8_t *seen = arena_alloc(a, f->nblocks);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		if (!opt_switch_chain(f, b, uses, pred, seen, s))
			continue;
		/* Avoid rescanning every suffix of a long sparse chain. */
		for (uint32_t k = 0; k < s->n; k++)
			seen[s->cases[k].from] = 1;
		if (!s->width)
			continue;
		int forward = 1;
		for (uint32_t k = 1; k < s->n; k++)
			if (s->cases[k].from <= b)
				forward = 0;
		if (!forward)
			continue;
		struct w_table *t = p->tables[b] = new_table(g, s->width);
		t->reg = s->reg;
		t->base = (uint32_t)s->low;
		for (uint32_t k = 0; k <= t->n; k++)
			t->target[k] = s->end;
		for (uint32_t k = 0; k < s->n; k++) {
			const struct opt_case *c = &s->cases[k];
			t->target[(uint32_t)c->k - t->base] = c->to;
			if (k)
				p->removed[c->from] = 1;
		}
	}
}

/* A diamond may choose existing values with select or compute the
 * chosen value in a typed if. Each arm must belong solely to this
 * branch. Never speculate a load, a call or a trapping expression. */
enum choice { CH_NONE, CH_SELECT, CH_IF };

static int choice(struct ir_func *f, uint32_t i, const uint32_t *pred)
{
	const struct ir_insn *br = term(f, i);
	if (br->op != IR_CBR || i + 2 >= f->nblocks ||
	    !((br->succ[0] == i + 1 && br->succ[1] == i + 2) ||
	      (br->succ[0] == i + 2 && br->succ[1] == i + 1)) ||
	    pred[i + 1] != 1 || pred[i + 2] != 1)
		return CH_NONE;
	const struct ir_block *a = &f->blocks[i + 1], *b = &f->blocks[i + 2];
	const struct ir_insn *x = term(f, i + 1), *y = term(f, i + 2);
	if (x->op == IR_RET && y->op == IR_RET && x->n == y->n && !w_pair(f->ret))
		return a->n == 1 && b->n == 1 && x->n ? CH_SELECT : CH_IF;
	if (x->op != IR_BR || y->op != IR_BR || x->succ[0] != i + 3 || y->succ[0] != i + 3)
		return CH_NONE;
	if (a->n == 2 && b->n == 2 && a->ins->op == IR_COPY && b->ins->op == IR_COPY &&
	    a->ins->dst == b->ins->dst && !w_pair(f->regs[a->ins->dst].ty))
		return CH_SELECT;
	return CH_IF;
}

/* Visit intervals in order of increasing end. The active stack holds
 * disjoint intervals already laid out. When a forward block would cross
 * another scope, open it earlier, around that scope. A loop's header
 * cannot move this way: an edge into its middle needs general dispatch. */
static int place(struct plan *p, struct scope *s)
{
	while (p->depth && p->active[p->depth - 1]->end > s->start) {
		struct scope *prev = p->active[--p->depth];
		if (prev->start < s->start) {
			if (s->loop)
				return 0;
			s->start = prev->start;
		}
	}
	p->active[p->depth++] = s;
	s->next = p->open[s->start];
	p->open[s->start] = s;
	return 1;
}

static int plan(struct w_gen *g, struct plan *p)
{
	struct ir_func *f = g->f;
	uint32_t n = f->nblocks;
	arena *a = &g->m->tmp;
	p->forward = arena_alloc(a, n * sizeof *p->forward);
	p->back = arena_alloc(a, n * sizeof *p->back);
	p->open = arena_alloc(a, n * sizeof *p->open);
	p->active = arena_alloc(a, 2 * n * sizeof *p->active);
	struct scope **end = arena_alloc(a, (n + 1) * sizeof *end);
	p->choice = arena_alloc(a, n);
	p->removed = arena_alloc(a, n);
	p->tables = arena_alloc(a, n * sizeof *p->tables);
	if (g->m->optimize && n >= 3) {
		uint32_t *pred = arena_alloc(a, n * sizeof *pred);
		for (uint32_t i = 0; i < n; i++) {
			const struct ir_insn *br = term(f, i);
			for (uint32_t j = 0; j < br->nsucc; j++)
				pred[br->succ[j]]++;
		}
		for (uint32_t i = 0; i < n; i++)
			p->choice[i] = choice(f, i, pred);
		if (n >= 5)
			tables(g, p, pred);
	}
	for (uint32_t i = 0; i < n; i++) {
		if (p->removed[i])
			continue;
		if (p->choice[i]) {
			i += 2;
			continue;
		}
		const struct ir_insn *br = term(f, i);
		const struct w_table *table = p->tables[i];
		uint32_t nsucc = table ? table->n + 1 : br->nsucc;
		for (uint32_t j = 0; j < nsucc; j++) {
			uint32_t t = table ? table->target[j] : br->succ[j];
			if (t <= i) {
				struct scope *s = &p->back[t];
				s->start = t;
				s->end = i + 1;
				s->loop = 1;
			} else if ((table || t != i + 1) && !p->forward[t].end) {
				p->forward[t].start = i;
				p->forward[t].end = t;
			}
		}
	}
	for (uint32_t i = 0; i < n; i++) {
		struct scope *s = &p->back[i];
		if (s->end) {
			s->next = end[s->end];
			end[s->end] = s;
		}
	}
	for (uint32_t i = 1; i <= n; i++) {
		/* At one end, place innermost loops first. A branch to this
		 * position exits all of them. */
		for (struct scope *s = end[i], *next; s; s = next) {
			next = s->next;
			if (!place(p, s))
				return 0;
		}
		if (i < n && p->forward[i].end && !place(p, &p->forward[i]))
			return 0;
	}
	p->depth = 0;
	return 1;
}

static uint32_t label(struct plan *p, uint32_t i, uint32_t target)
{
	struct scope *s = target <= i ? &p->back[target] : &p->forward[target];
	assert(s->depth && s->depth <= p->depth && p->active[s->depth - 1] == s);
	return p->depth - s->depth;
}

static void body(struct w_gen *g, uint32_t i, int skip_compare)
{
	const struct ir_block *b = &g->f->blocks[i];
	uint32_t n = b->n - 1 - skip_compare;
	for (uint32_t j = 0; j < n; j++) {
		g->sp = b->ins[j].sp;
		if (g->m->optimize && j + 1 < n && w_fuse_check(g, &b->ins[j], &b->ins[j + 1]))
			j++;
		else
			w_select(g, &b->ins[j]);
	}
	g->sp = term(g->f, i)->sp;
}

/* Return the common final assignment through the Wasm operand stack.
 * Earlier uses of the same IR register in either arm are unaffected. */
static void conditional(struct w_gen *g, const struct ir_insn *br)
{
	struct ir_func *f = g->f;
	const struct ir_block *a = &f->blocks[br->succ[0]], *b = &f->blocks[br->succ[1]];
	const struct ir_insn *x = term(f, br->succ[0]), *y = term(f, br->succ[1]);
	uint32_t dst = IR_NONE;
	uint8_t type = W_VOID;
	if (x->op == IR_RET) {
		if (x->n)
			type = w_type(f->ret);
	} else if (a->n >= 2 && b->n >= 2 && x[-1].dst != IR_NONE && x[-1].dst == y[-1].dst &&
		   !w_pair(w_regty(g, x[-1].dst))) {
		dst = x[-1].dst;
		type = w_type(w_regty(g, dst));
	}
	w_value(g, br->a[0], NULL);
	w_emit(g, W_IF, type);
	for (uint32_t k = 0; k < 2; k++) {
		if (k)
			w_op(g, W_ELSE);
		uint32_t start = g->fn->n;
		body(g, br->succ[k], 0);
		if (x->op == IR_RET && x->n) {
			w_value(g, (k ? y : x)->a[0], f->ret);
		} else if (dst != IR_NONE) {
			struct w_ins *last = &g->fn->ins[g->fn->n - 1];
			if (g->fn->n > start && last->op == W_LOCAL_SET && last->imm == g->reg[dst])
				g->fn->n--;
			else
				w_get(g, g->reg[dst]);
		}
	}
	w_end(g);
	if (x->op == IR_RET)
		w_return(g);
	else if (dst != IR_NONE)
		w_set(g, g->reg[dst]);
}

static void structured(struct w_gen *g, struct plan *p)
{
	for (uint32_t i = 0; i <= g->f->nblocks; i++) {
		while (p->depth && p->active[p->depth - 1]->end == i) {
			w_end(g);
			p->depth--;
		}
		if (i == g->f->nblocks)
			break;
		for (struct scope *s = p->open[i]; s; s = s->next) {
			p->active[p->depth++] = s;
			s->depth = p->depth;
			w_emit(g, s->loop ? W_LOOP : W_BLOCK, W_VOID);
		}
		if (p->removed[i])
			continue;
		struct w_table *t = p->tables[i];
		body(g, i, t != NULL);
		if (t) {
			w_get(g, g->reg[t->reg]);
			if (t->base) {
				w_i32(g, t->base);
				w_op(g, W_I32_SUB);
			}
			for (uint32_t j = 0; j <= t->n; j++)
				t->target[j] = label(p, i, t->target[j]);
			w_emit(g, W_BR_TABLE, (uintptr_t)t);
			continue;
		}
		const struct ir_insn *br = term(g->f, i);
		if (p->choice[i] == CH_IF) {
			conditional(g, br);
			i += 2;
			continue;
		}
		if (p->choice[i] == CH_SELECT) {
			const struct ir_insn *yes = g->f->blocks[br->succ[0]].ins;
			const struct ir_insn *no = g->f->blocks[br->succ[1]].ins;
			struct type *ty = yes->op == IR_RET ? g->f->ret : w_regty(g, yes->dst);
			w_value(g, yes->a[0], ty);
			w_value(g, no->a[0], ty);
			w_value(g, br->a[0], NULL);
			w_op(g, W_SELECT);
			if (yes->op == IR_RET)
				w_return(g);
			else
				w_set(g, g->reg[yes->dst]);
			i += 2;
			continue;
		}
		if (br->op != IR_BR && br->op != IR_CBR) {
			w_select(g, br);
			continue;
		}
		uint32_t to = br->succ[0];
		if (br->op == IR_CBR && to != br->succ[1]) {
			w_value(g, br->a[0], NULL);
			if (to == i + 1) {
				w_op(g, W_I32_EQZ);
				w_emit(g, W_BR_IF, label(p, i, br->succ[1]));
				continue;
			}
			w_emit(g, W_BR_IF, label(p, i, to));
			to = br->succ[1];
		}
		if (to != i + 1)
			w_emit(g, W_BR, label(p, i, to));
	}
	assert(!p->depth);
}

/* Multiple-entry loops can arise after lowering a state machine. A
 * br_table selects the next block in constant time. No graph edges are
 * duplicated and every case ends in a transfer. */
static void dispatch(struct w_gen *g)
{
	struct ir_func *f = g->f;
	uint32_t n = f->nblocks;
	g->pc = w_local(g, W_I32);
	w_emit(g, W_LOOP, W_VOID);
	for (uint32_t i = 0; i <= n; i++)
		w_emit(g, W_BLOCK, W_VOID);
	w_get(g, g->pc);
	struct w_table *t = new_table(g, n);
	for (uint32_t i = 0; i <= n; i++)
		t->target[i] = i;
	w_emit(g, W_BR_TABLE, (uintptr_t)t);
	for (uint32_t i = 0; i < n; i++) {
		w_end(g);
		body(g, i, 0);
		const struct ir_insn *br = term(f, i);
		if (br->op == IR_BR || br->op == IR_CBR) {
			w_i32(g, br->succ[0]);
			if (br->op == IR_CBR) {
				w_i32(g, br->succ[1]);
				w_value(g, br->a[0], NULL);
				w_op(g, W_SELECT);
			}
			w_set(g, g->pc);
			w_emit(g, W_BR, n - i);
		} else {
			w_select(g, br);
		}
	}
	w_end(g);
	w_op(g, W_UNREACHABLE);
	w_end(g);
}

static void prologue(struct w_gen *g)
{
	struct ir_func *f = g->f;
	arena *a = &g->m->tmp;
	g->reg = arena_alloc(a, f->nregs * sizeof *g->reg);
	for (uint32_t r = 0; r < f->nregs; r++) {
		struct type *t = f->regs[r].ty;
		g->reg[r] = w_local(g, w_type(t));
		if (w_pair(t))
			w_local(g, W_I32);
	}
	uint32_t size = g->fn->frame;
	if (size && !g->m->fixed) {
		g->fp = w_local(g, W_I32);
		w_emit(g, W_GLOBAL_GET, W_SP);
		w_tee(g, g->fp);
		w_emit(g, W_GLOBAL_GET, W_HEAP);
		w_i32(g, size);
		w_op(g, W_I32_SUB);
		w_op(g, W_I32_GT_U);
		w_check(g, IRT_STACK);
		w_get(g, g->fp);
		w_i32(g, size);
		w_op(g, W_I32_ADD);
		w_emit(g, W_GLOBAL_SET, W_SP);
	}
	for (uint32_t r = 0; r < f->nparams; r++) {
		struct type *t = f->regs[r].ty;
		if (f->byval && f->byval[r]) {
			/* A by-value parameter is an address in the IR. Make its
			 * private copy before any writes through other arguments. */
			uint32_t tmp = w_local(g, W_I32);
			w_frame_addr(g, g->fn->copy[r]);
			w_tee(g, tmp);
			w_get(g, g->reg[r]);
			w_i32(g, w_size(t->a));
			w_op(g, W_MEMORY_COPY);
			w_get(g, tmp);
			w_set(g, g->reg[r]);
		} else if (g->fn->export_as && w_size(t) < 4) {
			/* The embedder supplies full i32s, including for u8 and bool. */
			w_get(g, g->reg[r]);
			w_norm(g, t);
			w_set(g, g->reg[r]);
		}
	}
}

void w_compile(struct w_gen *g)
{
	struct plan p = {0};
	prologue(g);
	if (diag_error_count())
		return;
	int simple = plan(g, &p);
	if (simple)
		structured(g, &p);
	else
		dispatch(g);
	if (g->m->ir->log)
		fprintf(g->m->ir->log, "wasm32: %s: %u blocks, %s, frame %u\n", g->f->name,
			g->f->nblocks, simple ? "structured" : "br_table", g->fn->frame);
	/* A loop with no reachable exit may end a value-returning function.
	 * The validator treats the instruction after its end as reachable. */
	if (g->fn->n && g->fn->ins[g->fn->n - 1].op == W_RETURN)
		g->fn->n--;
	else if (g->m->types[g->fn->type].nr &&
		 (!g->fn->n || g->fn->ins[g->fn->n - 1].op != W_UNREACHABLE))
		w_op(g, W_UNREACHABLE);
}
