/* Stackify straight-line expressions after selection, then pack the
 * local declarations. No scheduler moves an instruction past a load,
 * store, call or trap: the only things removed are local traffic and
 * operations whose inputs prove them redundant. */
#include "wasm_impl.h"

static const int8_t arity[] = {
#define X(id, code, name, inputs, form) [code] = inputs,
	WASM_OPS(X)
#undef X
};

struct loc {
	uint32_t reads, writes, last, first, end, number, next;
};

static int local(unsigned op)
{
	return op >= W_LOCAL_GET && op <= W_LOCAL_TEE;
}

static void count(const struct w_func *f, struct loc *l)
{
	memset(l, 0, f->nlocals * sizeof *l);
	for (uint32_t i = 0; i < f->n; i++) {
		const struct w_ins *v = &f->ins[i];
		if (!local(v->op))
			continue;
		assert(v->imm < f->nlocals);
		struct loc *r = &l[v->imm];
		if (!r->first)
			r->first = i + 1;
		r->end = i + 1;
		if (v->op == W_LOCAL_GET)
			r->reads++;
		else
			r->writes++;
	}
}

static void compact(struct w_func *f)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < f->n; i++)
		if (f->ins[i].op != W_DEAD)
			f->ins[n++] = f->ins[i];
	f->n = n;
}

/* A local written once can stand for an immutable parameter or a
 * small constant. Forward it if every path to a later use passes
 * through its definition. A loop's header executes on entry, but an
 * if or a branch can skip to the end of an enclosing block. Track
 * the outermost such label. At its end all skipped paths rejoin. */
static void forward_values(struct w_func *f, struct loc *l, uint32_t np)
{
	count(f, l);
	uint32_t depth = 0, skip = 0;
	int before_loop = 1;
	for (uint32_t i = 0; i < f->n; i++) {
		struct w_ins *v = &f->ins[i];
		if (v->op == W_LOCAL_GET && l[v->imm].next) {
			*v = f->ins[l[v->imm].next - 1];
			continue;
		}
		switch (v->op) {
		case W_LOOP:
			before_loop = 0;
			depth++;
			break;
		case W_BLOCK:
			depth++;
			break;
		case W_IF:
			depth++;
			if (!skip)
				skip = depth;
			break;
		case W_BR: case W_BR_IF: {
			uint32_t label = depth - (uint32_t)v->imm;
			if (label && (!skip || label < skip))
				skip = label;
			break;
		}
		case W_BR_TABLE:
			skip = 1;   /* conservatively cover every possible exit */
			break;
		case W_END:
			if (skip == depth)
				skip = 0;
			depth--;
			break;
		}
		if (!i || (v->op != W_LOCAL_SET && v->op != W_LOCAL_TEE))
			continue;
		struct loc *r = &l[v->imm];
		if (v->imm < np || r->first != i + 1)
			continue;
		struct w_ins *a = v - 1;
		/* A fresh local is already zero. A loop may need to reset it. */
		if (a->op >= W_I32_CONST && a->op <= W_F64_CONST && !a->imm && (before_loop || r->writes == 1)) {
			if (v->op == W_LOCAL_SET)
				a->op = W_DEAD;
			v->op = W_DEAD;
		} else if (!skip && r->writes == 1 &&
			   ((a->op == W_LOCAL_GET && !l[a->imm].writes) ||
			    (a->op == W_I32_CONST && (uint32_t)(a->imm + 64) < 128) ||
			    (a->op == W_I64_CONST && a->imm + 64 < 128))) {
			r->next = i;
		}
	}
	compact(f);
}

/* Within a straight-line expression, the result consumed by a set
 * stays on top until the next instruction. It can replace a later get
 * exactly when no operand below that point was used in between and the
 * stack has returned to the same height. A second use still needs tee.
 * Track only the most recent candidate at each height. */
static int stackify(struct w_func *f, struct loc *l, uint32_t *at)
{
	uint32_t h = 0;
	at[0] = 0;
	int changed = 0, before_loop = 1;
	for (uint32_t i = 0; i < f->n; i++) {
		struct w_ins *v = &f->ins[i];
		unsigned op = v->op;
		if (op == W_LOOP)
			before_loop = 0;
		if (local(op)) {
			struct loc *r = &l[v->imm];
			if (op == W_LOCAL_GET) {
				if (r->last && at[h] == r->last) {
					struct w_ins *set = &f->ins[r->last - 1];
					set->op = r->reads == 1 && r->writes == 1 ? W_DEAD : W_LOCAL_TEE;
					v->op = W_DEAD;
					at[h] = 0;
					changed = 1;
				}
				at[++h] = 0;
				continue;
			}
			r->last = 0;
			/* A final write before the first loop cannot reach an
			 * earlier read, even when reusing a parameter local. */
			if (!r->reads || (before_loop && r->end == i + 1)) {
				v->op = op == W_LOCAL_SET ? W_DROP : W_DEAD;
				changed = 1;
				if (op == W_LOCAL_TEE)
					continue;
			} else if (op == W_LOCAL_SET) {
				/* Calls and result blocks reset our known stack
				 * height, but their results can still be forwarded. */
				if (h)
					h--;
				at[h] = r->last = i + 1;
				continue;
			}
		}
		int inputs = arity[op];
		if (inputs < 0 || (uint32_t)inputs > h) {
			h = 0;
			at[0] = 0;
		} else {
			h -= (uint32_t)inputs;
			at[++h] = 0;
		}
	}
	compact(f);
	return changed;
}

static int load(unsigned op)
{
	return (op >= W_I32_LOAD && op <= W_I64_LOAD32_U) ||
	       (op >= W_V128_LOAD && op <= W_V128_LOAD64_SPLAT);
}

static int store(unsigned op)
{
	return (op >= W_I32_STORE && op <= W_I64_STORE32) || op == W_V128_STORE;
}

/* Preserve the width of the actual memory access, including for a
 * signed narrow load followed by an unsigned conversion to i64. */
static unsigned extended_load(unsigned op, int sign)
{
	switch (op) {
	case W_I32_LOAD: return sign ? W_I64_LOAD32_S : W_I64_LOAD32_U;
	case W_I32_LOAD8_U: return W_I64_LOAD8_U;
	case W_I32_LOAD16_U: return W_I64_LOAD16_U;
	case W_I32_LOAD8_S: return sign ? W_I64_LOAD8_S : 0;
	case W_I32_LOAD16_S: return sign ? W_I64_LOAD16_S : 0;
	default: return 0;
	}
}

/* Broadcast one scalar directly from memory. The two operations must
 * agree on their width: an extended byte is not a four-byte load. */
static unsigned splat_load(unsigned op, unsigned splat)
{
	switch (splat) {
	case W_I8X16_SPLAT: return op == W_I32_LOAD8_U || op == W_I32_LOAD8_S ? W_V128_LOAD8_SPLAT : 0;
	case W_I16X8_SPLAT: return op == W_I32_LOAD16_U || op == W_I32_LOAD16_S ? W_V128_LOAD16_SPLAT : 0;
	case W_I32X4_SPLAT: return op == W_I32_LOAD ? W_V128_LOAD32_SPLAT : 0;
	case W_I64X2_SPLAT: return op == W_I64_LOAD ? W_V128_LOAD64_SPLAT : 0;
	case W_F32X4_SPLAT: return op == W_F32_LOAD ? W_V128_LOAD32_SPLAT : 0;
	case W_F64X2_SPLAT: return op == W_F64_LOAD ? W_V128_LOAD64_SPLAT : 0;
	default: return 0;
	}
}

/* Fetch a store's address before computing its value, or both values
 * of a select before its condition. Only cross a complete expression
 * that cannot change any of the fetched locals. */
static int lift_reads(struct w_ins *ins, uint32_t n, unsigned count)
{
	struct w_ins reads[2], set = ins[n - count - 1];
	for (unsigned k = 0; k < count; k++) {
		struct w_ins v = ins[n - count + k];
		if (v.op == W_LOCAL_GET ? v.imm == set.imm :
		    (v.op < W_I32_CONST || v.op > W_F64_CONST) && v.op != W_V128_CONST)
			return 0;
		reads[k] = v;
	}
	uint32_t need = 1;
	for (uint32_t j = n - count - 1; j && n - j <= 32;) {
		struct w_ins v = ins[--j];
		int inputs = arity[v.op];
		if (inputs < 0)
			break;
		if (v.op == W_LOCAL_TEE)
			for (unsigned k = 0; k < count; k++)
				if (reads[k].op == W_LOCAL_GET && v.imm == reads[k].imm)
					return 0;
		need = need - 1 + (uint32_t)inputs;
		if (!need) {
			memmove(ins + j + count, ins + j, (n - count - 1 - j) * sizeof *ins);
			memcpy(ins + j, reads, count * sizeof *ins);
			ins[n - 1] = (struct w_ins){W_LOCAL_TEE, 0, set.imm};
			return 1;
		}
	}
	return 0;
}

/* Constant expressions can reappear when a loop has been unrolled.
 * Use unsigned arithmetic at both widths. Leave trapping operations
 * and floating point (including NaN payloads) to the Wasm engine. */
static int fold(struct w_ins *a, const struct w_ins *b, unsigned op)
{
	if (a->op != b->op || (a->op != W_I32_CONST && a->op != W_I64_CONST))
		return 0;
	int wide = a->op == W_I64_CONST;
	if (wide) {
		if (op < W_I64_ADD || op > W_I64_SHR_U)
			return 0;
		op -= W_I64_ADD - W_I32_ADD;
	} else if (op < W_I32_ADD || op > W_I32_SHR_U) {
		return 0;
	}
	uint64_t x = a->imm, y = b->imm, z;
	switch (op) {
	case W_I32_ADD: z = x + y; break;
	case W_I32_SUB: z = x - y; break;
	case W_I32_MUL: z = x * y; break;
	case W_I32_AND: z = x & y; break;
	case W_I32_OR: z = x | y; break;
	case W_I32_XOR: z = x ^ y; break;
	case W_I32_SHL: z = x << (y & (wide ? 63 : 31)); break;
	case W_I32_SHR_U: z = x >> (y & (wide ? 63 : 31)); break;
	default: return 0;
	}
	a->imm = wide ? z : (uint32_t)z;
	return 1;
}

/* Complementary logical shifts put their bits in disjoint positions.
 * The first occurrence may still be a tee of a computed value. */
static int rotate(struct w_ins *p, unsigned combine)
{
	int wide = combine == W_I64_OR || combine == W_I64_XOR || combine == W_I64_ADD;
	if (!wide && combine != W_I32_OR && combine != W_I32_XOR && combine != W_I32_ADD)
		return 0;
	unsigned width = wide ? 64 : 32;
	if ((p[0].op != W_LOCAL_GET && p[0].op != W_LOCAL_TEE) ||
	    p[3].op != W_LOCAL_GET || p[0].imm != p[3].imm ||
	    p[1].op != (wide ? W_I64_CONST : W_I32_CONST) || p[4].op != p[1].op ||
	    !p[1].imm || p[1].imm >= width || p[4].imm != width - p[1].imm)
		return 0;
	unsigned left = wide ? W_I64_SHL : W_I32_SHL, right = wide ? W_I64_SHR_U : W_I32_SHR_U;
	if (p[2].op == left && p[5].op == right)
		p[2].op = wide ? W_I64_ROTL : W_I32_ROTL;
	else if (p[2].op == right && p[5].op == left)
		p[2].op = wide ? W_I64_ROTR : W_I32_ROTR;
	else
		return 0;
	return 1;
}

static int peephole(struct w_func *f)
{
	uint32_t n = 0;
	int changed = 0;
	for (uint32_t i = 0; i < f->n; i++) {
		struct w_ins v = f->ins[i];
		struct w_ins *a = n > 1 ? &f->ins[n - 2] : NULL;
		struct w_ins *b = n ? &f->ins[n - 1] : NULL;
		if (a && v.op == W_LOCAL_GET && a->op == W_LOCAL_SET &&
		    a->imm == v.imm && lift_reads(f->ins, n, 1)) {
			changed = 1;
			continue;
		}
		if (n >= 3 && v.op == W_LOCAL_GET && i + 1 < f->n && f->ins[i + 1].op == W_SELECT &&
		    f->ins[n - 3].op == W_LOCAL_SET && f->ins[n - 3].imm == v.imm && lift_reads(f->ins, n, 2)) {
			changed = 1;
			continue;
		}
		if (a && a->op == W_I32_CONST && !a->imm && b->op == W_I32_NE &&
		    (v.op == W_IF || v.op == W_BR_IF || v.op == W_SELECT)) {
			/* Wasm conditions already mean nonzero. */
			n -= 2;
			f->ins[n++] = v;
			changed = 1;
			continue;
		}
		if (a && fold(a, b, v.op)) {
			n--;
			changed = 1;
			continue;
		}
		if (n >= 6 && rotate(f->ins + n - 6, v.op)) {
			n -= 3;
			changed = 1;
			continue;
		}
		if (b && ((v.op == W_DROP && (b->op == W_LOCAL_GET || b->op == W_GLOBAL_GET ||
		    (b->op >= W_I32_CONST && b->op <= W_F64_CONST))) ||
		    (v.op == W_LOCAL_SET && b->op == W_LOCAL_GET && b->imm == v.imm))) {
			n--;
			changed = 1;
			continue;
		}
		if (b && v.op == W_I32_EQZ && ((b->op >= W_I32_EQ && b->op <= W_I32_GE_U) ||
						  (b->op >= W_I64_EQ && b->op <= W_I64_GE_U))) {
			/* Invert only integer comparisons. With floats the
			 * unordered case makes !(a < b) differ from a >= b. */
			unsigned eq = b->op >= W_I64_EQ ? W_I64_EQ : W_I32_EQ;
			unsigned k = b->op - eq;
			b->op = eq + (k < 2 ? k ^ 1 : 2 + ((k - 2) ^ 6));
			changed = 1;
			continue;
		}
		if (b && ((v.op == W_I32_EQ && b->op == W_I32_CONST && !(uint32_t)b->imm) ||
			  (v.op == W_I64_EQ && b->op == W_I64_CONST && !b->imm))) {
			b->op = v.op == W_I32_EQ ? W_I32_EQZ : W_I64_EQZ;
			changed = 1;
			continue;
		}
		if (b && v.op == W_I32_WRAP_I64 &&
		    (b->op == W_I64_EXTEND_I32_U || b->op == W_I64_EXTEND_I32_S)) {
			n--;
			changed = 1;
			continue;
		}
		if (b && (v.op == W_I64_EXTEND_I32_U || v.op == W_I64_EXTEND_I32_S)) {
			unsigned op = extended_load(b->op, v.op == W_I64_EXTEND_I32_S);
			if (op) {
				b->op = op;
				changed = 1;
				continue;
			}
		}
		if (b && v.op >= W_I8X16_SPLAT && v.op <= W_F64X2_SPLAT) {
			unsigned op = splat_load(b->op, v.op);
			if (op) {
				b->op = op;
				changed = 1;
				continue;
			}
		}
		if (a && b->op == W_I32_AND && a->op == W_I32_CONST &&
		    ((v.op == W_I32_STORE8 && a->imm == 255) ||
		     (v.op == W_I32_STORE16 && a->imm == 65535))) {
			n -= 2;
			b = n ? &f->ins[n - 1] : NULL;
			a = n > 1 ? &f->ins[n - 2] : NULL;
			changed = 1;
		}
		if (b && b->op == W_I32_WRAP_I64 &&
		    (v.op == W_I32_STORE || v.op == W_I32_STORE8 || v.op == W_I32_STORE16)) {
			v.op = v.op == W_I32_STORE ? W_I64_STORE32 :
			       v.op == W_I32_STORE8 ? W_I64_STORE8 : W_I64_STORE16;
			n--;
			b = a;
			a = n > 1 ? &f->ins[n - 2] : NULL;
			changed = 1;
		}
		if (b && !b->imm && ((b->op == W_I32_CONST &&
		    (v.op == W_I32_ADD || v.op == W_I32_SUB || v.op == W_I32_SHL || v.op == W_I32_OR ||
		     v.op == W_I32_SHR_U || v.op == W_I32_SHR_S || v.op == W_I32_XOR)) ||
		    (b->op == W_I64_CONST &&
		    (v.op == W_I64_ADD || v.op == W_I64_SUB || v.op == W_I64_SHL || v.op == W_I64_OR ||
		     v.op == W_I64_SHR_U || v.op == W_I64_SHR_S || v.op == W_I64_XOR)))) {
			n--;
			changed = 1;
			continue;
		}
		/* A nonnegative displacement on a valid reference belongs in
		 * the memarg. For a store, keep the value above its address. */
		if (a && a->op == W_I32_CONST && b->op == W_I32_ADD && load(v.op) &&
		    a->imm <= INT32_MAX && v.imm <= INT32_MAX - a->imm) {
			v.imm += a->imm;
			n -= 2;
			changed = 1;
		} else if (n >= 3 && store(v.op) && a->op == W_I32_ADD &&
			   (b->op == W_LOCAL_GET || b->op == W_GLOBAL_GET || b->op == W_V128_CONST ||
			    (b->op >= W_I32_CONST && b->op <= W_F64_CONST))) {
			struct w_ins *c = &f->ins[n - 3];
			if (c->op == W_I32_CONST && c->imm <= INT32_MAX && v.imm <= INT32_MAX - c->imm) {
				v.imm += c->imm;
				*c = *b;
				n -= 2;
				changed = 1;
			}
		}
		f->ins[n++] = v;
	}
	f->n = n;
	return changed;
}

/* A temporary may share a local with an earlier one if it is defined
 * before its first read and all its accesses are inside a single basic
 * block. In particular, never infer liveness across loop back edges
 * from the textual order of instructions. */
static void pack(struct w_gen *g, struct loc *l, uint32_t np)
{
	struct w_func *f = g->fn;
	uint32_t n = f->nlocals;
	uint32_t *free = arena_alloc(&g->m->tmp, 256 * sizeof *free);
	for (uint32_t r = 0; r < n; r++)
		l[r].number = r;
	uint32_t block = 0;
	for (uint32_t i = 0; i < f->n; i++) {
		const struct w_ins *v = &f->ins[i];
		if (v->op <= W_BR_TABLE || v->op == W_RETURN)
			block = i + 1;
		if (local(v->op) && l[v->imm].end == i + 1)
			l[v->imm].last = block;
	}
	for (uint32_t i = 0; i < f->n; i++) {
		const struct w_ins *v = &f->ins[i];
		if (!local(v->op))
			continue;
		uint32_t r = (uint32_t)v->imm;
		if (r < np || l[r].writes != 1 || l[r].first <= l[r].last ||
		    f->ins[l[r].first - 1].op == W_LOCAL_GET)
			continue;
		uint8_t t = f->local[r];
		if (l[r].first == i + 1) {
			if (free[t]) {
				uint32_t k = free[t] - 1;
				free[t] = l[k].next;
				l[r].number = k;
			}
		}
		if (l[r].end == i + 1) {
			uint32_t k = l[r].number;
			l[k].next = free[t];
			free[t] = k + 1;
		}
	}
	for (uint32_t i = 0; i < f->n; i++)
		if (local(f->ins[i].op))
			f->ins[i].imm = l[f->ins[i].imm].number;
}

void w_optimize(struct w_gen *g)
{
	struct w_func *f = g->fn;
	uint32_t np = g->m->types[f->type].np;
	assert(f->nlocals >= np);
	struct loc *l = arena_alloc(&g->m->tmp, (f->nlocals + 1) * sizeof *l);
	if (g->m->optimize) {
		uint32_t *at = arena_alloc(&g->m->tmp, (f->n + 1) * sizeof *at);
		forward_values(f, l, np);
		/* Each round can expose another expression to stackification.
		 * Cap the work for deep expressions. */
		for (unsigned i = 0; i < 8; i++) {
			count(f, l);
			int changed = stackify(f, l, at);
			if (!(changed | peephole(f)))
				break;
		}
		count(f, l);
		if (!g->m->debug)
			pack(g, l, np);
	}
	count(f, l);
	/* Group equal types in one local declaration. Keep the parameters
	 * in ABI order. */
	uint32_t n = np;
	for (uint32_t r = 0; r < np; r++)
		l[r].number = r;
	uint8_t *types = arena_alloc(&g->m->tmp, f->nlocals + 1);
	if (np)
		memcpy(types, f->local, np);
	for (int t = W_I32; t >= W_V128; t--)
		for (uint32_t r = np; r < f->nlocals; r++)
			if (f->local[r] == t && l[r].first) {
				l[r].number = n;
				types[n++] = (uint8_t)t;
			}
	for (uint32_t i = 0; i < f->n; i++)
		if (local(f->ins[i].op))
			f->ins[i].imm = l[f->ins[i].imm].number;
	if (g->m->debug && g->f) {
		f->local_name = arena_alloc(g->m->a, n * sizeof *f->local_name);
		for (uint32_t r = 0; r < g->f->nregs; r++) {
			const char *nm = g->f->regs[r].name;
			if (!nm || !*nm)
				continue;
			uint32_t k = g->reg[r];
			if (k < np || l[k].first)
				f->local_name[l[k].number] = nm;
			if (w_pair(g->f->regs[r].ty) && (k + 1 < np || l[k + 1].first)) {
				size_t len = strlen(nm) + sizeof ".len";
				char *suffix = arena_alloc(g->m->a, len);
				snprintf(suffix, len, "%s.len", nm);
				f->local_name[l[k + 1].number] = suffix;
			}
		}
		if (f->frame && l[g->fp].first)
			f->local_name[l[g->fp].number] = "__frame_pointer";
	}
	f->local = types;
	f->nlocals = n;
}
