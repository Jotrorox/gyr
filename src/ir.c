/* The IR: builder, printer and verifier. docs/ir.md is the spec; the
 * section numbers below refer to it. ir_lower.c builds the IR from the
 * typed AST with the builder functions here. */

#include "ir.h"
#include "comptime.h"

#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- names --------------------------------------------------------------- */

static const struct {
	const char *name;
	unsigned flags;
} ops[IR__COUNT] = {
#define X(name, s, f) [IR_##name] = {s, f},
	IR_OPS(X)
#undef X
};

static const char *const trap_names[IRT__COUNT] = {
#define X(name, s) [IRT_##name] = s,
	IR_TRAPS(X)
#undef X
};

static const char *const intrinsic_names[IRI__COUNT] = {
#define X(name, s) [IRI_##name] = s,
	IR_INTRINSICS(X)
#undef X
};

static const char *const space_names[] = {"", "ram", "flash", "eeprom", "mapped", "io"};

const char *ir_op_name(int op)
{
	return op >= 0 && op < IR__COUNT ? ops[op].name : "?";
}

unsigned ir_op_flags(int op)
{
	return op >= 0 && op < IR__COUNT ? ops[op].flags : 0;
}

const char *ir_space_name(int space)
{
	return space >= 0 && space <= IRS_IO ? space_names[space] : "?";
}

int ir_space_of(const char *name)
{
	if (!name)
		return IRS_NONE;
	for (int i = IRS_RAM; i <= IRS_IO; i++)
		if (!strcmp(space_names[i], name))
			return i;
	return IRS_NONE;
}

const char *ir_trap_name(int reason)
{
	return reason >= 0 && reason < IRT__COUNT ? trap_names[reason] : "?";
}

const char *ir_intrinsic_name(int id)
{
	return id >= 0 && id < IRI__COUNT ? intrinsic_names[id] : "?";
}

int ir_is_scalar(const struct type *t)
{
	if (!t)
		return 0;
	switch (t->kind) {
	case TY_INT: case TY_BOOL: case TY_UNITQ: case TY_REF: case TY_BITS:
	case TY_FUTURE: case TY_HANDLE:
		return 1;
	case TY_OPAQUE:
		return t->n == 0 && t->name && !strcmp(t->name, "Str");
	default:
		return 0;
	}
}

/* A bits(uN) value is its uN in a register. */
static const struct type *norm(const struct type *t)
{
	return t && t->kind == TY_BITS ? t->a : t;
}

static int is_ref_t(const struct type *t)
{
	return t && t->kind == TY_REF;
}

static int rep_space(const struct type *t)
{
	int s = ir_space_of(t->name);
	return s ? s : IRS_RAM;
}

static int endian_suffix_eq(const struct type *a, const struct type *b)
{
	size_t la = a->name ? strlen(a->name) : 0, lb = b->name ? strlen(b->name) : 0;
	return la >= 2 && lb >= 2 && !strcmp(a->name + la - 2, b->name + lb - 2);
}

static int same_rep(const struct type *a, const struct type *b, int depth)
{
	a = norm(a);
	b = norm(b);
	if (a == b)
		return 1;
	if (!a || !b || a->kind != b->kind || depth > 32)
		return 0;
	struct type *fa[256], *fb[256];
	uint32_t oa[256], ob[256];
	switch (a->kind) {
	case TY_INT:
		if (!a->bits || a->bits != b->bits || ((a->flags | b->flags) & INT_VAR) ||
		    ((a->flags ^ b->flags) & INT_ENDIAN))
			return 0;
		return !(a->flags & INT_ENDIAN) || endian_suffix_eq(a, b);
	case TY_REF:
		return rep_space(a) == rep_space(b) && a->b == b->b && same_rep(a->a, b->a, depth + 1);
	case TY_ARRAY:
		return a->sub == b->sub && a->len == b->len && same_rep(a->a, b->a, depth + 1);
	case TY_STRUCT: case TY_TUPLE: {
		struct type *ta = (struct type *)a, *tb = (struct type *)b;
		if (type_layout(ta) != 0 || type_layout(tb) != 0 || ta->size != tb->size ||
		    ta->align != tb->align)
			return 0;
		uint32_t na = type_fields(ta, fa, oa, 256), nb = type_fields(tb, fb, ob, 256);
		if (na != nb || na > 256)
			return 0;
		for (uint32_t i = 0; i < na; i++)
			if (oa[i] != ob[i] || !same_rep(fa[i], fb[i], depth + 1))
				return 0;
		return 1;
	}
	case TY_OPTION: case TY_RESULT: {
		struct type *ta = (struct type *)a, *tb = (struct type *)b;
		if (type_layout(ta) != 0 || type_layout(tb) != 0 || ta->size != tb->size)
			return 0;
		return same_rep(a->a, b->a, depth + 1) &&
		       (a->kind == TY_OPTION || same_rep(a->b, b->b, depth + 1));
	}
	default:
		return 0;
	}
}

int ir_same_rep(const struct type *a, const struct type *b)
{
	return same_rep(a, b, 0);
}

/* ---- builder ------------------------------------------------------------- */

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

struct ir_program *ir_new(struct program *p)
{
	arena a = {0};
	struct ir_program *ir = arena_alloc(&a, sizeof *ir);
	ir->a = a;
	ir->p = p;
	ir->stage = "lower";
	return ir;
}

void ir_free(struct ir_program *ir)
{
	if (!ir)
		return;
	arena a = ir->a;  /* ir lives in its own arena */
	arena_free(&a);
}

struct ir_func *ir_func_new(struct ir_program *ir, const char *name)
{
	struct ir_func *f = arena_alloc(&ir->a, sizeof *f);
	f->name = name;
	ir->funcs = grow(&ir->a, ir->funcs, ir->nfuncs, &ir->capfuncs, sizeof *ir->funcs);
	ir->funcs[ir->nfuncs++] = f;
	return f;
}

uint32_t ir_reg_new(struct ir_program *ir, struct ir_func *f, struct type *ty, const char *name)
{
	f->regs = grow(&ir->a, f->regs, f->nregs, &f->capregs, sizeof *f->regs);
	f->regs[f->nregs].ty = ty;
	f->regs[f->nregs].name = name;
	return f->nregs++;
}

uint32_t ir_slot_new(struct ir_program *ir, struct ir_func *f, struct type *ty, const char *name)
{
	f->slots = grow(&ir->a, f->slots, f->nslots, &f->capslots, sizeof *f->slots);
	f->slots[f->nslots].ty = ty;
	f->slots[f->nslots].name = name;
	return f->nslots++;
}

uint32_t ir_block_new(struct ir_program *ir, struct ir_func *f)
{
	f->blocks = grow(&ir->a, f->blocks, f->nblocks, &f->capblocks, sizeof *f->blocks);
	memset(&f->blocks[f->nblocks], 0, sizeof *f->blocks);
	return f->nblocks++;
}

struct ir_insn *ir_append(struct ir_program *ir, struct ir_func *f, uint32_t b,
			  const struct ir_insn *in)
{
	assert(b < f->nblocks);
	struct ir_block *bb = &f->blocks[b];
	bb->ins = grow(&ir->a, bb->ins, bb->n, &bb->cap, sizeof *bb->ins);
	struct ir_insn *c = &bb->ins[bb->n++];
	*c = *in;
	if (in->n) {
		c->a = arena_alloc(&ir->a, in->n * sizeof *c->a);
		memcpy(c->a, in->a, in->n * sizeof *c->a);
	}
	if (in->nsucc) {
		c->succ = arena_alloc(&ir->a, in->nsucc * sizeof *c->succ);
		memcpy(c->succ, in->succ, in->nsucc * sizeof *c->succ);
	}
	return c;
}

struct ir_static *ir_static_new(struct ir_program *ir, const char *name, struct type *ty,
				int space)
{
	struct ir_static *s = arena_alloc(&ir->a, sizeof *s);
	s->name = name;
	s->ty = ty;
	s->space = (uint8_t)space;
	s->id = ir->nstatic_ids++;
	ir->statics = grow(&ir->a, ir->statics, ir->nstatics, &ir->capstatics,
			   sizeof *ir->statics);
	ir->statics[ir->nstatics++] = s;
	return s;
}

/* A block whose only predecessor ends in `br` to it joins that
 * predecessor. */
static void merge_blocks(struct ir_program *ir, struct ir_func *f, arena *a)
{
	uint32_t nb = f->nblocks;
	uint32_t *npred = arena_alloc(a, nb * sizeof *npred);
	for (uint32_t b = 0; b < nb; b++) {
		struct ir_block *bb = &f->blocks[b];
		struct ir_insn *t = bb->n ? &bb->ins[bb->n - 1] : NULL;
		for (uint32_t k = 0; t && (ir_op_flags(t->op) & IR_TERM) && k < t->nsucc; k++)
			if (t->succ[k] < nb)
				npred[t->succ[k]]++;
	}
	for (uint32_t b = 0; b < nb; b++) {
		struct ir_block *bb = &f->blocks[b];
		while (bb->n && bb->ins[bb->n - 1].op == IR_BR) {
			uint32_t s = bb->ins[bb->n - 1].succ[0];
			if (s == 0 || s == b || s >= nb || npred[s] != 1)
				break;
			struct ir_block *sb = &f->blocks[s];
			uint32_t n = bb->n - 1 + sb->n;
			struct ir_insn *ins = arena_alloc(&ir->a, (n ? n : 1) * sizeof *ins);
			memcpy(ins, bb->ins, (bb->n - 1) * sizeof *ins);
			memcpy(ins + bb->n - 1, sb->ins, sb->n * sizeof *ins);
			bb->ins = ins;
			bb->n = bb->cap = n;
			sb->n = 0;
			npred[s] = 0;
		}
	}
}

/* Drops unreachable blocks and numbers the rest in reverse postorder. */
static void order_blocks(struct ir_func *f)
{
	if (!f->nblocks)
		return;
	arena a = {0};
	uint32_t nb = f->nblocks;
	uint32_t *order = arena_alloc(&a, nb * sizeof *order);  /* postorder */
	uint32_t *map = arena_alloc(&a, nb * sizeof *map);
	uint32_t *stack = arena_alloc(&a, nb * sizeof *stack), *next = arena_alloc(&a, nb * sizeof *next);
	uint8_t *seen = arena_alloc(&a, nb);
	uint32_t sp = 0, n = 0;
	/* Depth first, successors last to first, so that the reverse
	 * postorder lists a branch's arms in order and a loop's body before
	 * its exit. */
	seen[0] = 1;
	stack[sp++] = 0;
	while (sp) {
		uint32_t b = stack[sp - 1];
		struct ir_block *bb = &f->blocks[b];
		struct ir_insn *t = bb->n && (ir_op_flags(bb->ins[bb->n - 1].op) & IR_TERM)
			? &bb->ins[bb->n - 1] : NULL;
		uint32_t ns = t ? t->nsucc : 0;
		if (next[b] < ns) {
			uint32_t s = t->succ[ns - 1 - next[b]++];
			if (s < nb && !seen[s]) {
				seen[s] = 1;
				stack[sp++] = s;
			}
			continue;
		}
		order[n++] = b;
		sp--;
	}
	struct ir_block *old = arena_alloc(&a, nb * sizeof *old);
	memcpy(old, f->blocks, nb * sizeof *old);
	for (uint32_t i = 0; i < nb; i++)
		map[i] = IR_NONE;
	for (uint32_t i = 0; i < n; i++) {
		map[order[n - 1 - i]] = i;
		f->blocks[i] = old[order[n - 1 - i]];
	}
	f->nblocks = n;
	for (uint32_t i = 0; i < n; i++)
		for (uint32_t j = 0; j < f->blocks[i].n; j++) {
			struct ir_insn *in = &f->blocks[i].ins[j];
			for (uint32_t k = 0; k < in->nsucc; k++)
				in->succ[k] = map[in->succ[k]];
		}
	arena_free(&a);
}

/* Branches to a block that only branches on go straight to where it
 * goes; a cbr whose arms meet becomes a br. */
static void thread_jumps(struct ir_func *f)
{
	uint32_t nb = f->nblocks;
	for (uint32_t b = 0; b < nb; b++) {
		struct ir_block *bb = &f->blocks[b];
		if (!bb->n || !(ir_op_flags(bb->ins[bb->n - 1].op) & IR_TERM))
			continue;
		struct ir_insn *t = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++) {
			uint32_t s = t->succ[k];
			for (uint32_t hops = 0; hops < nb && s < nb && s != 0; hops++) {
				struct ir_block *sb = &f->blocks[s];
				if (sb->n != 1 || sb->ins[0].op != IR_BR || sb->ins[0].succ[0] == s)
					break;
				s = sb->ins[0].succ[0];
			}
			t->succ[k] = s;
		}
		if (t->op == IR_CBR && t->succ[0] == t->succ[1]) {
			t->op = IR_BR;
			t->n = 0;
			t->nsucc = 1;
		}
	}
}

void ir_prune(struct ir_program *ir, struct ir_func *f)
{
	arena a = {0};
	thread_jumps(f);
	order_blocks(f);
	merge_blocks(ir, f, &a);
	order_blocks(f);
	arena_free(&a);
}

/* ---- printer ------------------------------------------------------------- */

struct sbuf {
	char *p;
	size_t n, len;
};

static void put(struct sbuf *b, const char *s)
{
	size_t l = strlen(s);
	if (b->len + 1 < b->n) {
		size_t room = b->n - 1 - b->len;
		memcpy(b->p + b->len, s, l < room ? l : room);
		b->p[b->len + (l < room ? l : room)] = 0;
	}
	b->len += l;
}

static void putf(struct sbuf *b, const char *fmt, ...) DIAG_PRINTF(2, 3);
static void putf(struct sbuf *b, const char *fmt, ...)
{
	char tmp[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(tmp, sizeof tmp, fmt, ap);
	va_end(ap);
	put(b, tmp);
}

static void put_type(struct sbuf *b, const struct type *t)
{
	char tmp[256];
	put(b, type_str(t, tmp, sizeof tmp));
}

static const struct type *reg_type(const struct ir_func *f, uint32_t r)
{
	return f && r < f->nregs ? f->regs[r].ty : NULL;
}

static void put_opnd(struct sbuf *b, const struct ir_func *f, const struct ir_opnd *o,
		     const struct type *as)
{
	if (o->kind == IRO_REG) {
		putf(b, "%%%u", o->reg);
	} else if (as && as->kind == TY_BOOL) {
		put(b, o->imm ? "true" : "false");
	} else {
		putf(b, "%lld", (long long)o->imm);
	}
	(void)f;
}

static void put_args(struct sbuf *b, const struct ir_func *f, const struct ir_insn *in,
		     uint32_t from)
{
	for (uint32_t i = from; i < in->n; i++) {
		if (i > from)
			put(b, ", ");
		put_opnd(b, f, &in->a[i], NULL);
	}
}

static void put_io(struct sbuf *b, const struct ir_insn *in)
{
	putf(b, "%s@0x%02llx", in->name ? in->name : "", (unsigned long long)in->a[0].imm);
}

static void put_span(struct sbuf *b, span sp)
{
	uint32_t line = 0, col = 0;
	if (diag_file(sp.file))
		diag_line_col(sp.file, sp.start, &line, &col);
	putf(b, " @%u:%u", line, col);
}

/* The type an immediate operand of in is printed as (for true/false). */
static const struct type *opnd_type(const struct ir_func *f, const struct ir_insn *in)
{
	if (in->dst != IR_NONE && in->op == IR_COPY)
		return reg_type(f, in->dst);
	if (in->op == IR_RET)
		return f ? f->ret : NULL;
	if (in->op == IR_CBR)
		return NULL;
	for (uint32_t i = 0; i < in->n; i++)
		if (in->a[i].kind == IRO_REG)
			return reg_type(f, in->a[i].reg);
	return NULL;
}

const char *ir_insn_str(const struct ir_func *f, const struct ir_insn *in, char *buf, size_t n)
{
	struct sbuf b = {buf, n, 0};
	if (n)
		buf[0] = 0;
	const struct type *ot = opnd_type(f, in);
	if (in->dst != IR_NONE) {
		putf(&b, "%%%u: ", in->dst);
		put_type(&b, reg_type(f, in->dst));
		put(&b, " = ");
	}
	put(&b, ir_op_name(in->op));
	switch (in->op) {
	case IR_LOAD: case IR_STORE: case IR_MEMCPY: case IR_GET_TAG: case IR_FIELD_RMW:
		putf(&b, ".%s", ir_space_name(in->space));
		break;
	default:
		break;
	}
	switch (in->op) {
	case IR_ADDR:
		putf(&b, " $%u", in->k);
		break;
	case IR_GLOBAL:
		putf(&b, " @%s", in->glob ? in->glob->name : "?");
		break;
	case IR_FIELD:
		put(&b, " ");
		put_opnd(&b, f, &in->a[0], NULL);
		if (in->name)
			putf(&b, ", %s", in->name);
		else
			putf(&b, ", %u", in->k);
		break;
	case IR_PAYLOAD:
		put(&b, " ");
		put_opnd(&b, f, &in->a[0], NULL);
		putf(&b, ", %s.%u", in->name ? in->name : "?", in->j);
		break;
	case IR_LOAD:
		put(&b, " ");
		if (in->space == IRS_IO && in->n && in->a[0].kind == IRO_IMM)
			put_io(&b, in);
		else
			put_args(&b, f, in, 0);
		break;
	case IR_STORE:
		put(&b, " ");
		if (in->space == IRS_IO && in->n && in->a[0].kind == IRO_IMM) {
			put_io(&b, in);
			if (in->n > 1) {
				put(&b, ", ");
				put_opnd(&b, f, &in->a[1], NULL);
			}
		} else {
			put_args(&b, f, in, 0);
		}
		break;
	case IR_MEMCPY: case IR_FILL:
		put(&b, " ");
		put_args(&b, f, in, 0);
		put(&b, " : ");
		put_type(&b, in->ty);
		break;
	case IR_SET_TAG:
		put(&b, " ");
		put_opnd(&b, f, &in->a[0], NULL);
		putf(&b, ", %u", in->k);
		break;
	case IR_CALL: case IR_FUTURE: case IR_SPAWN:
		putf(&b, " @%s(", in->callee ? in->callee->name : "?");
		put_args(&b, f, in, 0);
		put(&b, ")");
		if (in->op == IR_SPAWN)
			putf(&b, " site %u%s", in->k, in->aux ? " wait" : "");
		if (in->sret != IR_NONE)
			putf(&b, " -> [%%%u]", in->sret);
		break;
	case IR_INTRINSIC:
		putf(&b, " %s", ir_intrinsic_name(in->aux));
		if (in->name)
			putf(&b, ".%s", in->name);
		put(&b, "(");
		put_args(&b, f, in, 0);
		put(&b, ")");
		if (in->sret != IR_NONE)
			putf(&b, " -> [%%%u]", in->sret);
		break;
	case IR_AWAIT_TAKE:
		put(&b, " ");
		put_args(&b, f, in, 0);
		if (in->sret != IR_NONE)
			putf(&b, " -> [%%%u]", in->sret);
		break;
	case IR_CHECK_ADD: case IR_CHECK_SUB: case IR_CHECK_MUL: case IR_CHECK_DIV:
	case IR_CHECK_NEG: case IR_CHECK_SHIFT:
		put(&b, " ");
		put_args(&b, f, in, 0);
		put(&b, " : ");
		put_type(&b, in->ty);
		put_span(&b, in->sp);
		break;
	case IR_CHECK_LT: case IR_CHECK_LE:
		put(&b, " ");
		put_args(&b, f, in, 0);
		put_span(&b, in->sp);
		break;
	case IR_FIELD_RMW:
		put(&b, " ");
		if (in->n)
			put_io(&b, in);
		if (in->n > 1) {
			put(&b, ", ");
			put_opnd(&b, f, &in->a[1], NULL);
		}
		putf(&b, ", mask 0x%02x, shift %u, width %u, keep 0x%02x", in->mask, in->k, in->j,
		     in->keep);
		break;
	case IR_BR:
		putf(&b, " bb%u", in->nsucc ? in->succ[0] : 0);
		break;
	case IR_CBR:
		put(&b, " ");
		put_args(&b, f, in, 0);
		for (uint32_t i = 0; i < in->nsucc; i++)
			putf(&b, ", bb%u", in->succ[i]);
		break;
	case IR_TRAP:
		putf(&b, " %s", ir_trap_name(in->aux));
		put_span(&b, in->sp);
		break;
	case IR_AWAIT_POINT:
		putf(&b, " #%u ", in->k);
		put_args(&b, f, in, 0);
		if (in->nsucc)
			putf(&b, " -> bb%u", in->succ[0]);
		break;
	case IR_SELECT:
		for (uint32_t i = 0; i < in->n; i++) {
			put(&b, i ? ", " : " ");
			put_opnd(&b, f, &in->a[i], NULL);
			if (i < in->nsucc)
				putf(&b, " -> bb%u", in->succ[i]);
		}
		break;
	default:
		if (in->n) {
			put(&b, " ");
			for (uint32_t i = 0; i < in->n; i++) {
				if (i)
					put(&b, ", ");
				put_opnd(&b, f, &in->a[i], ot);
			}
		}
		break;
	}
	return buf;
}

void ir_print_func(FILE *out, const struct ir_func *f)
{
	char tb[256], ib[1024];
	for (uint32_t i = 0; i < f->nmerged; i++)
		fprintf(out, "%s%s%s", i ? ", " : "// merged: ", f->merged[i],
			i + 1 == f->nmerged ? "\n" : "");
	fprintf(out, "fn %s(", f->name);
	for (uint32_t i = 0; i < f->nparams && i < f->nregs; i++) {
		fprintf(out, "%s%%%u %s: %s", i ? ", " : "", i,
			f->regs[i].name ? f->regs[i].name : "_",
			type_str(f->regs[i].ty, tb, sizeof tb));
		if (f->sret && i == 0)
			fputs(" sret", out);
		else if (f->byval && f->byval[i])
			fputs(" byval", out);
	}
	fputs(")", out);
	if (f->ret && f->ret->kind != TY_UNIT)
		fprintf(out, " -> %s", type_str(f->ret, tb, sizeof tb));
	if (f->flags & IRF_ASYNC)
		fputs(" async", out);
	if (f->flags & IRF_ISR)
		fprintf(out, " isr(%s)", f->vector ? f->vector : "");
	if (f->flags & IRF_MAIN)
		fputs(" main", out);
	if (f->flags & IRF_START)
		fputs(" start", out);
	if (f->flags & IRF_TRAP)
		fputs(" trap", out);
	if (f->flags & IRF_CHECKFREE)
		fputs(" checkfree", out);
	if (f->pool)
		fprintf(out, " pool(%u)", f->pool);
	fputs(" {\n", out);
	if (!(f->flags & (IRF_LOWERED | IRF_FAILED))) {
		fputs("  // pending: instantiated by pass mono\n}\n", out);
		return;
	}
	for (uint32_t i = f->nparams; i < f->nregs; i++)
		if (f->regs[i].name)
			fprintf(out, "  var %%%u %s: %s\n", i, f->regs[i].name,
				type_str(f->regs[i].ty, tb, sizeof tb));
	for (uint32_t i = 0; i < f->nslots; i++)
		fprintf(out, "  slot $%u %s: %s\n", i, f->slots[i].name ? f->slots[i].name : "_",
			type_str(f->slots[i].ty, tb, sizeof tb));
	for (uint32_t i = 0; i < f->nblocks; i++) {
		fprintf(out, "bb%u:\n", i);
		for (uint32_t j = 0; j < f->blocks[i].n; j++)
			fprintf(out, "  %s\n", ir_insn_str(f, &f->blocks[i].ins[j], ib, sizeof ib));
	}
	fputs("}\n", out);
}

void ir_print(FILE *out, const struct ir_program *ir)
{
	char tb[256];
	for (uint32_t i = 0; i < ir->nvectors; i++) {
		const struct ir_vector *v = &ir->vectors[i];
		if (v->number >= 0)
			fprintf(out, "vector %d %s -> @%s\n", v->number, v->name, v->fn->name);
		else
			fprintf(out, "vector - %s -> @%s\n", v->name, v->fn->name);
	}
	if (ir->nvectors && (ir->nstatics || ir->nfuncs || ir->nstates))
		fputs("\n", out);
	/* After async lowering: the task table and the state structs. */
	for (uint32_t i = 0; i < ir->ntasks; i++) {
		const struct ir_task *t = &ir->tasks[i];
		fprintf(out, "task %u %s: %u slot%s from %u in @%s, poll @%s", i, t->m->name, t->slots,
			t->slots == 1 ? "" : "s", t->first, t->st->name, t->m->poll->name);
		if (t->m->cancel)
			fprintf(out, ", cancel @%s", t->m->cancel->name);
		fputs(t->main ? ", main\n" : "\n", out);
	}
	for (uint32_t i = 0; i < ir->nstates; i++) {
		const struct ir_state *st = ir->states[i];
		fprintf(out, "state %s: %u byte%s {\n", type_str(st->ty, tb, sizeof tb), st->size,
			st->size == 1 ? "" : "s");
		for (uint32_t k = 0; k < st->nf; k++) {
			const struct ir_state_field *x = &st->f[k];
			int shared = 0;
			fprintf(out, "  %u %s: %s", x->off, x->name, type_str(x->ty, tb, sizeof tb));
			for (uint32_t j = 0; j < k; j++) {  /* the earlier fields it overlaps */
				const struct ir_state_field *y = &st->f[j];
				if (x->ty->size && y->ty->size && x->off < y->off + y->ty->size &&
				    y->off < x->off + x->ty->size)
					fprintf(out, "%s%s", shared++ ? ", " : "  (shares bytes with ", y->name);
			}
			fputs(shared ? ")\n" : "\n", out);
		}
		fputs("}\n", out);
	}
	if ((ir->ntasks || ir->nstates) && (ir->nstatics || ir->nfuncs))
		fputs("\n", out);
	for (uint32_t i = 0; i < ir->nstatics; i++) {
		const struct ir_static *s = ir->statics[i];
		fprintf(out, "static %s@%s: %s in %s", s->var ? "var " : "", s->name,
			type_str(s->ty, tb, sizeof tb), ir_space_name(s->space));
		if (s->init) {
			fputs(" = ", out);
			comptime_print(out, s->init, 2);
		}
		fputs("\n", out);
	}
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		if (i || ir->nstatics)
			fputs("\n", out);
		ir_print_func(out, ir->funcs[i]);
	}
}

/* ---- verifier (§6) ------------------------------------------------------- */

struct vctx {
	const struct ir_func *f;
	uint32_t b, i;
	const struct ir_insn *in;
	char *msg;
	size_t n;
	int bad;
	int rep;               /* a call of a merged function: compare by representation */
};

static int fail(struct vctx *v, const char *fmt, ...) DIAG_PRINTF(2, 3);
static int fail(struct vctx *v, const char *fmt, ...)
{
	if (v->bad)
		return -1;
	v->bad = 1;
	char what[512], ib[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(what, sizeof what, fmt, ap);
	va_end(ap);
	if (v->in)
		snprintf(v->msg, v->n, "ir: fn %s, bb%u, instruction %u '%s': %s", v->f->name, v->b,
			 v->i, ir_insn_str(v->f, v->in, ib, sizeof ib), what);
	else
		snprintf(v->msg, v->n, "ir: fn %s, bb%u: %s", v->f->name, v->b, what);
	return -1;
}

static const char *ts(const struct type *t)
{
	static char bufs[4][160];
	static int k;
	k = (k + 1) & 3;
	return type_str(t, bufs[k], sizeof bufs[k]);
}

static int rspace(const struct type *t)
{
	int s = ir_space_of(t->name);
	return s ? s : IRS_RAM;
}

/* Equal types, where a reference that names no space is a ram one (§1)
 * and a &mut reference may stand for a & one. */
static int same_ty(const struct type *want, const struct type *got)
{
	want = norm(want);
	got = norm(got);
	if (want == got)
		return 1;
	if (!want || !got || want->kind != TY_REF || got->kind != TY_REF)
		return 0;
	if (want->b != got->b || rspace(want) != rspace(got))
		return 0;
	if ((want->sub & REF_MUT) && !(got->sub & REF_MUT))
		return 0;
	return want->a == got->a || (is_ref_t(want->a) && same_ty(want->a, got->a));
}

/* A reference held in one address: not a slice. */
static int thin_ref(const struct type *t)
{
	return t && t->kind == TY_REF && !t->b &&
	       !(t->a && t->a->kind == TY_ARRAY && t->a->sub != ARR_FIXED && t->a->sub != ARR_CAP);
}

static int is_intk(const struct type *t)
{
	return t && t->kind == TY_INT;
}

static int is_usize(const struct type *t)
{
	return is_intk(t) && t->name && !strcmp(t->name, "usize");
}

static int is_ref(const struct type *t)
{
	return t && t->kind == TY_REF;
}

static int is_async_val(const struct type *t)
{
	return t && (t->kind == TY_FUTURE || t->kind == TY_HANDLE);
}

/* The type of operand k of the current instruction: a register's type,
 * or NULL for an immediate. Reports a bad register. */
static const struct type *otype(struct vctx *v, uint32_t k)
{
	const struct ir_insn *in = v->in;
	if (k >= in->n) {
		fail(v, "operand %u is missing", k);
		return NULL;
	}
	const struct ir_opnd *o = &in->a[k];
	if (o->kind == IRO_IMM)
		return NULL;
	if (o->kind != IRO_REG || o->reg >= v->f->nregs) {
		fail(v, "operand %u is not a register of the function", k);
		return NULL;
	}
	return v->f->regs[o->reg].ty;
}

static int imm_fits(const struct type *t, int64_t x)
{
	t = norm(t);
	if (!t)
		return 1;
	if (t->kind == TY_BOOL)
		return x == 0 || x == 1;
	if (t->kind == TY_INT && t->bits && t->bits < 64) {
		int64_t lo = -(INT64_C(1) << (t->bits - 1));
		int64_t hi = (int64_t)((UINT64_C(1) << t->bits) - 1);
		return x >= lo && x <= hi;
	}
	return t->kind == TY_INT || t->kind == TY_UNITQ;
}

/* Operand k has type want: a register of exactly that type, or an
 * immediate of an integer, bool or unit type that fits. */
static int want_opnd(struct vctx *v, uint32_t k, const struct type *want, const char *what)
{
	want = norm(want);
	if (k >= v->in->n)
		return fail(v, "%s is missing", what);
	const struct type *t = otype(v, k);
	if (v->bad)
		return -1;
	if (!t) {
		if (!want || (want->kind != TY_INT && want->kind != TY_BOOL && want->kind != TY_UNITQ))
			return fail(v, "%s is an immediate, but must have type %s", what, ts(want));
		if (!imm_fits(want, v->in->a[k].imm))
			return fail(v, "the immediate %lld does not fit %s", (long long)v->in->a[k].imm,
				    ts(want));
		return 0;
	}
	if (same_ty(want, t) || (v->rep && ir_same_rep(want, t)))
		return 0;
	return fail(v, "%s has type %s, expected %s", what, ts(t), ts(want));
}

static const struct type *want_ref(struct vctx *v, uint32_t k, const char *what)
{
	const struct type *t = otype(v, k);
	if (v->bad)
		return NULL;
	if (!is_ref(t)) {
		fail(v, "%s must be a reference register, found %s", what, t ? ts(t) : "an immediate");
		return NULL;
	}
	return t;
}

static const struct type *dst_type(struct vctx *v)
{
	if (v->in->dst == IR_NONE) {
		fail(v, "the instruction needs a destination register");
		return NULL;
	}
	if (v->in->dst >= v->f->nregs) {
		fail(v, "the destination is not a register of the function");
		return NULL;
	}
	return v->f->regs[v->in->dst].ty;
}

static int want_dst_ref(struct vctx *v, const struct type *target, int space)
{
	const struct type *d = dst_type(v);
	if (!d)
		return -1;
	if (!is_ref(d) || !same_ty(d->a, target) || rspace(d) != space)
		return fail(v, "the result has type %s, expected a %s reference to %s", ts(d),
			    ir_space_name(space), ts(target));
	return 0;
}

/* Field k of struct or tuple t. */
static const struct type *field_of(const struct type *t, uint32_t k)
{
	struct type *ft[256];
	uint32_t offs[256];
	if (!t || (t->kind != TY_STRUCT && t->kind != TY_TUPLE))
		return NULL;
	if (type_layout((struct type *)t) != 0)
		return NULL;
	uint32_t n = type_fields((struct type *)t, ft, offs, 256);
	return k < n ? ft[k] : NULL;
}

static const struct type *payload_of(const struct type *t, uint32_t var, uint32_t k)
{
	if (!t)
		return NULL;
	if (t->kind == TY_OPTION)
		return var == 1 && k == 0 ? t->a : NULL;
	if (t->kind == TY_RESULT)
		return k == 0 && var < 2 ? (var ? t->b : t->a) : NULL;
	if (t->kind != TY_ENUM || type_layout((struct type *)t) != 0)
		return NULL;
	struct type *ft[256];
	uint32_t offs[256], tsz, poff;
	int64_t tag;
	struct node *e = t->decl ? t->decl->node : NULL;
	if (!e || var >= e->n)
		return NULL;
	uint32_t n = type_variant((struct type *)t, var, &tag, &tsz, &poff, ft, offs, 256);
	return k < n ? ft[k] : NULL;
}

static int is_tagged(const struct type *t)
{
	return t && (t->kind == TY_ENUM || t->kind == TY_OPTION || t->kind == TY_RESULT);
}

/* Arguments a[from..] against the parameters of callee g. */
static int call_args(struct vctx *v, const struct ir_func *g, uint32_t from)
{
	uint32_t np = g->nparams - (g->sret ? 1 : 0);
	if (v->in->n - from != np)
		return fail(v, "@%s takes %u argument%s, %u given", g->name, np, np == 1 ? "" : "s",
			    v->in->n - from);
	v->rep = g->nmerged != 0;
	for (uint32_t i = 0; i < np; i++) {
		char what[32];
		snprintf(what, sizeof what, "argument %u", i);
		if (want_opnd(v, from + i, g->regs[i + (g->sret ? 1 : 0)].ty, what)) {
			v->rep = 0;
			return -1;
		}
	}
	v->rep = 0;
	return 0;
}

/* The destination of a call-like instruction whose result has type r. */
static int result_dst(struct vctx *v, const struct type *r)
{
	const struct ir_insn *in = v->in;
	if (!r || r->kind == TY_UNIT || r->kind == TY_NEVER) {
		if (in->dst != IR_NONE || in->sret != IR_NONE)
			return fail(v, "a result of type %s has no destination", ts(r));
		return 0;
	}
	if (ir_is_scalar(r)) {
		if (in->sret != IR_NONE)
			return fail(v, "a scalar result is written to a register, not memory");
		if (in->dst != IR_NONE && norm(dst_type(v)) != norm(r) &&
		    !(v->rep && ir_same_rep(dst_type(v), r)))
			return fail(v, "the result has type %s, expected %s", ts(dst_type(v)), ts(r));
		return 0;
	}
	if (in->dst != IR_NONE)
		return fail(v, "an aggregate result of type %s is written in place, not to a "
			    "register", ts(r));
	if (in->sret == IR_NONE || in->sret >= v->f->nregs)
		return fail(v, "an aggregate result of type %s needs a destination address", ts(r));
	const struct type *d = v->f->regs[in->sret].ty;
	if (!is_ref(d) || (d->a != r && !(v->rep && ir_same_rep(d->a, r))) || rspace(d) != IRS_RAM)
		return fail(v, "the destination has type %s, expected a ram reference to %s", ts(d),
			    ts(r));
	return 0;
}

/* A spawn without wait writes its Result<Handle<T>, Busy<f>> in place:
 * T is g's result, and Busy<f> has one field per parameter, of the type
 * g takes it with (an aggregate passed byval: the type it points at). */
static int spawn_result(struct vctx *v, const struct ir_func *g)
{
	const struct ir_insn *in = v->in;
	if (in->dst != IR_NONE)
		return fail(v, "a spawn writes its Result in place, not to a register");
	if (in->sret == IR_NONE || in->sret >= v->f->nregs)
		return fail(v, "a spawn needs the address of its Result");
	const struct type *d = v->f->regs[in->sret].ty;
	if (!is_ref(d) || rspace(d) != IRS_RAM || !d->a || d->a->kind != TY_RESULT)
		return fail(v, "the destination has type %s, expected a ram reference to a Result", ts(d));
	const struct type *h = d->a->a, *b = d->a->b;
	int rep = g->nmerged != 0;
	if (!h || h->kind != TY_HANDLE || (h->a != g->ret && !(rep && ir_same_rep(h->a, g->ret))))
		return fail(v, "the Result holds %s, expected a Handle of %s", ts(h), ts(g->ret));
	uint32_t off = g->sret ? 1 : 0, np = g->nparams - off;
	if (!type_is_busy(b) || b->decl != g->decl || b->n != np)
		return fail(v, "the error of the Result is %s, expected the Busy of @%s", ts(b), g->name);
	for (uint32_t k = 0; k < np; k++) {
		const struct type *pt = g->regs[k + off].ty;
		if (g->byval && g->byval[k + off] && is_ref(pt))
			pt = pt->a;
		if (!same_ty(b->list[k], pt) && !ir_same_rep(b->list[k], pt))
			return fail(v, "field %u of %s has type %s, but @%s takes %s", k, ts(b),
				    ts(b->list[k]), g->name, ts(pt));
	}
	return 0;
}

static int check_insn(struct vctx *v, const struct ir_program *ir)
{
	const struct ir_insn *in = v->in;
	const struct ir_func *f = v->f;
	unsigned fl = ir_op_flags(in->op);
	const struct type *t, *d;

	if (in->op >= IR__COUNT)
		return fail(v, "unknown opcode %u", in->op);
	if (ir->async_lowered) {  /* rule 5 */
		if ((fl & IR_ASYNC) ||
		    (in->op == IR_INTRINSIC && (in->aux == IRI_BLOCK || in->aux == IRI_WAIT ||
						in->aux == IRI_PENDING || in->aux == IRI_SLOTS ||
						in->aux == IRI_POLL)))
			return fail(v, "an async instruction after async lowering");
		if (in->dst != IR_NONE && in->dst < f->nregs && is_async_val(f->regs[in->dst].ty))
			return fail(v, "a future or handle register after async lowering");
	}
	if (!(fl & IR_TERM) && in->nsucc)
		return fail(v, "only a terminator has successors");
	for (uint32_t k = 0; k < in->nsucc; k++)
		if (in->succ[k] >= f->nblocks)
			return fail(v, "successor bb%u is not a block of the function", in->succ[k]);
	if (fl & IR_BIN) {
		if (!(d = dst_type(v)))
			return -1;
		d = norm(d);
		if (!is_intk(d) && !(d->kind == TY_UNITQ && (in->op == IR_ADD || in->op == IR_SUB)))
			return fail(v, "'%s' needs an integer result, found %s", ir_op_name(in->op),
				    ts(d));
		if (in->n != 2)
			return fail(v, "'%s' takes two operands", ir_op_name(in->op));
		if (want_opnd(v, 0, d, "the left operand") || want_opnd(v, 1, d, "the right operand"))
			return -1;
		return 0;
	}
	if (fl & IR_CMP) {
		if (!(d = dst_type(v)))
			return -1;
		if (d->kind != TY_BOOL)
			return fail(v, "a comparison gives bool, not %s", ts(d));
		if (in->n != 2)
			return fail(v, "a comparison takes two operands");
		const struct type *l = otype(v, 0), *r = otype(v, 1);
		if (v->bad)
			return -1;
		const struct type *ty = l ? l : r;
		if (!ty)
			return 0;
		if (want_opnd(v, 0, ty, "the left operand") || want_opnd(v, 1, ty, "the right operand"))
			return -1;
		ty = norm(ty);
		int ordering = in->op != IR_EQ && in->op != IR_NE;
		if (ordering && !is_intk(ty) && ty->kind != TY_UNITQ)
			return fail(v, "'%s' orders numbers, not %s", ir_op_name(in->op), ts(ty));
		return 0;
	}
	if (fl & IR_CHECK) {
		if (in->aux >= IRT__COUNT)
			return fail(v, "unknown trap reason %u", in->aux);
		if (in->op == IR_CHECK_LT || in->op == IR_CHECK_LE) {
			if (in->n != 2)
				return fail(v, "a bounds check takes two operands");
			const struct type *us = NULL;
			for (uint32_t k = 0; k < 2 && !us; k++)
				if (otype(v, k) && is_usize(otype(v, k)))
					us = otype(v, k);
			if (v->bad)
				return -1;
			for (uint32_t k = 0; k < 2; k++) {
				const struct type *ok = otype(v, k);
				if (ok && !is_usize(ok))
					return fail(v, "a bounds check compares usize, not %s", ts(ok));
			}
			return 0;
		}
		t = norm(in->ty);
		if (!is_intk(t) && !(t && t->kind == TY_UNITQ))
			return fail(v, "a check needs an integer type, not %s", ts(t));
		if (in->op == IR_CHECK_NEG) {
			if (!(t->flags & INT_SIGNED))
				return fail(v, "check_neg is for signed integers, not %s", ts(t));
			return in->n == 1 ? want_opnd(v, 0, t, "the operand")
					  : fail(v, "check_neg takes one operand");
		}
		if (in->op == IR_CHECK_SHIFT) {
			if (in->n != 1)
				return fail(v, "check_shift takes the shift amount");
			const struct type *a = otype(v, 0);
			if (v->bad)
				return -1;
			if (a && !is_intk(norm(a)))
				return fail(v, "a shift amount is an integer, not %s", ts(a));
			return 0;
		}
		if (in->n != 2)
			return fail(v, "'%s' takes two operands", ir_op_name(in->op));
		return want_opnd(v, 0, t, "the left operand") || want_opnd(v, 1, t, "the right operand")
			? -1 : 0;
	}

	switch (in->op) {
	case IR_COPY:
		if (!(d = dst_type(v)))
			return -1;
		if (!ir_is_scalar(d))
			return fail(v, "a register cannot hold %s", ts(d));
		return in->n == 1 ? want_opnd(v, 0, d, "the source") : fail(v, "copy takes one operand");
	case IR_SHL: case IR_SHR:
		if (!(d = dst_type(v)))
			return -1;
		if (!is_intk(norm(d)))
			return fail(v, "a shift needs an integer, not %s", ts(d));
		if (in->n != 2)
			return fail(v, "a shift takes two operands");
		if (want_opnd(v, 0, d, "the shifted value"))
			return -1;
		t = otype(v, 1);
		if (v->bad)
			return -1;
		if (t && !is_intk(norm(t)))
			return fail(v, "a shift amount is an integer, not %s", ts(t));
		return 0;
	case IR_NEG: case IR_NOT:
		if (!(d = dst_type(v)))
			return -1;
		d = norm(d);
		if (!is_intk(d) && !(in->op == IR_NOT && d->kind == TY_BOOL))
			return fail(v, "'%s' needs an integer%s, not %s", ir_op_name(in->op),
				    in->op == IR_NOT ? " or bool" : "", ts(d));
		return in->n == 1 ? want_opnd(v, 0, d, "the operand")
				  : fail(v, "'%s' takes one operand", ir_op_name(in->op));
	case IR_CAST:
		if (!(d = dst_type(v)))
			return -1;
		if (in->n == 1 && d->kind == TY_REF && d->b) {
			/* A pool link from its integer (docs/bytes.md §5.1) */
			t = otype(v, 0);
			if (v->bad)
				return -1;
			if (!t || (t->kind == TY_INT && t->bits == d->b->bits))
				return 0;
			return fail(v, "cast gives the link %s from a %s, not %s", ts(d), ts(d->b), ts(t));
		}
		if (in->n == 1 && is_intk(d)) {
			t = otype(v, 0);
			if (v->bad)
				return -1;
			if (t && t->kind == TY_REF && t->b)  /* a link's integer */
				return t->b->bits == d->bits ? 0
					: fail(v, "cast gives a link's %s, not %s", ts(t->b), ts(d));
		}
		if (in->n == 1 && (thin_ref(d) || is_usize(d))) {
			/* An address as another type's in its space, or as a
			 * number, and back (§2): byte images, relative links. */
			t = otype(v, 0);
			if (v->bad)
				return -1;
			if (thin_ref(d) && thin_ref(t) && rspace(d) == rspace(t))
				return 0;
			if ((thin_ref(d) && (!t || is_usize(t))) || (is_usize(d) && thin_ref(t)))
				return 0;
			if (thin_ref(d))
				return fail(v, "cast gives %s from a reference of its space or a usize, "
					    "not %s", ts(d), ts(t));
		}
		if (!is_intk(norm(d)))
			return fail(v, "cast gives an integer, not %s", ts(d));
		if (in->n != 1)
			return fail(v, "cast takes one operand");
		t = otype(v, 0);
		if (v->bad)
			return -1;
		if (t && !is_intk(norm(t)) && t->kind != TY_BOOL && t->kind != TY_UNITQ)
			return fail(v, "cast converts integers, bool and unit quantities, not %s", ts(t));
		return 0;
	case IR_OVF_ADD: case IR_OVF_SUB: case IR_OVF_MUL:
		if (!(d = dst_type(v)))
			return -1;
		if (d->kind != TY_BOOL)
			return fail(v, "'%s' gives bool, not %s", ir_op_name(in->op), ts(d));
		if (in->n != 2)
			return fail(v, "'%s' takes two operands", ir_op_name(in->op));
		t = otype(v, 0) ? otype(v, 0) : otype(v, 1);
		if (v->bad)
			return -1;
		if (!t || !is_intk(norm(t)))
			return fail(v, "'%s' needs integer operands", ir_op_name(in->op));
		return want_opnd(v, 0, t, "the left operand") || want_opnd(v, 1, t, "the right operand")
			? -1 : 0;
	case IR_ADDR:
		if (in->k >= f->nslots)
			return fail(v, "$%u is not a slot of the function", in->k);
		return want_dst_ref(v, f->slots[in->k].ty, IRS_RAM);
	case IR_GLOBAL:
		if (!in->glob)
			return fail(v, "global names no static");
		return want_dst_ref(v, in->glob->ty, in->glob->space);
	case IR_FIELD: {
		const struct type *p = want_ref(v, 0, "the base");
		if (!p)
			return -1;
		const struct type *ft = field_of(p->a, in->k);
		if (!ft)
			return fail(v, "%s has no field %u", ts(p->a), in->k);
		return want_dst_ref(v, ft, rspace(p));
	}
	case IR_ELEM: {
		const struct type *p = want_ref(v, 0, "the base");
		if (!p)
			return -1;
		if (p->a->kind != TY_ARRAY)
			return fail(v, "elem needs a reference to an array, not %s", ts(p));
		t = otype(v, 1);
		if (v->bad)
			return -1;
		if (t && !is_usize(t))
			return fail(v, "an index is a usize, not %s", ts(t));
		return want_dst_ref(v, p->a->a, rspace(p));
	}
	case IR_PAYLOAD: {
		const struct type *p = want_ref(v, 0, "the base");
		if (!p)
			return -1;
		const struct type *ft = payload_of(p->a, in->k, in->j);
		if (!ft)
			return fail(v, "%s has no payload field %u in variant %u", ts(p->a), in->j, in->k);
		return want_dst_ref(v, ft, rspace(p));
	}
	case IR_LOAD:
		if (!(d = dst_type(v)))
			return -1;
		if (in->n != 1)
			return fail(v, "load takes an address");
		if (in->space == IRS_IO && in->a[0].kind == IRO_IMM) {
			if (!is_intk(norm(d)))
				return fail(v, "a register reads as an integer, not %s", ts(d));
			return 0;
		}
		if (!(t = want_ref(v, 0, "the address")))
			return -1;
		if (rspace(t) != in->space)
			return fail(v, "the address is a %s reference but the load reads %s",
				    ir_space_name(rspace(t)), ir_space_name(in->space));
		if (!ir_is_scalar(t->a) || !same_ty(d, t->a) || !same_ty(t->a, d))
			return fail(v, "a load through %s gives %s, not %s", ts(t), ts(norm(t->a)), ts(d));
		return 0;
	case IR_STORE:
		if (in->n != 2)
			return fail(v, "store takes an address and a value");
		if (in->space == IRS_IO && in->a[0].kind == IRO_IMM) {
			t = otype(v, 1);
			if (v->bad)
				return -1;
			if (t && !is_intk(norm(t)))
				return fail(v, "a register is written with an integer, not %s", ts(t));
			return 0;
		}
		if (!(t = want_ref(v, 0, "the address")))
			return -1;
		if (rspace(t) != in->space)
			return fail(v, "the address is a %s reference but the store writes %s",
				    ir_space_name(rspace(t)), ir_space_name(in->space));
		if (in->space == IRS_FLASH || in->space == IRS_EEPROM)
			return fail(v, "a store cannot write %s", ir_space_name(in->space));
		if (!ir_is_scalar(t->a))
			return fail(v, "a store writes a scalar, not %s", ts(t->a));
		return want_opnd(v, 1, t->a, "the value");
	case IR_MEMCPY: {
		if (in->n != 2 || !in->ty)
			return fail(v, "memcpy takes a destination, a source and a type");
		const struct type *dt = want_ref(v, 0, "the destination");
		if (!dt)
			return -1;
		const struct type *st = want_ref(v, 1, "the source");
		if (!st)
			return -1;
		if (rspace(dt) != IRS_RAM)
			return fail(v, "memcpy writes ram, not %s", ir_space_name(rspace(dt)));
		if (rspace(st) != in->space)
			return fail(v, "the source is a %s reference but memcpy reads %s",
				    ir_space_name(rspace(st)), ir_space_name(in->space));
		if (dt->a != in->ty || st->a != in->ty)
			return fail(v, "memcpy of %s between %s and %s", ts(in->ty), ts(dt), ts(st));
		return 0;
	}
	case IR_FILL: {
		const struct type *dt = want_ref(v, 0, "the destination");
		if (!dt)
			return -1;
		if (dt->a != in->ty || in->ty->kind != TY_ARRAY || in->ty->sub != ARR_FIXED)
			return fail(v, "fill writes a fixed array, not %s", ts(dt->a));
		if (ir_is_scalar(in->ty->a))
			return want_opnd(v, 1, in->ty->a, "the value");
		t = want_ref(v, 1, "the element");
		if (!t)
			return -1;
		return t->a == in->ty->a ? 0 : fail(v, "the element is %s, not %s", ts(t->a),
						      ts(in->ty->a));
	}
	case IR_LEN: {
		if (!(d = dst_type(v)))
			return -1;
		if (!is_usize(d))
			return fail(v, "len gives usize, not %s", ts(d));
		const struct type *p = want_ref(v, 0, "the array");
		if (!p)
			return -1;
		if (p->a->kind != TY_ARRAY || p->a->sub == ARR_FIXED)
			return fail(v, "len reads a slice or a [T; ..N], not %s", ts(p->a));
		return 0;
	}
	case IR_SET_LEN: {
		const struct type *p = want_ref(v, 0, "the array");
		if (!p)
			return -1;
		if (p->a->kind != TY_ARRAY || p->a->sub != ARR_CAP)
			return fail(v, "set_len writes a [T; ..N], not %s", ts(p->a));
		t = otype(v, 1);
		if (v->bad)
			return -1;
		if (t && !is_usize(t))
			return fail(v, "a length is a usize, not %s", ts(t));
		return 0;
	}
	case IR_MKSLICE: {
		const struct type *p = want_ref(v, 0, "the array");
		if (!p)
			return -1;
		if (p->a->kind != TY_ARRAY)
			return fail(v, "mkslice needs a reference to an array, not %s", ts(p));
		for (uint32_t k = 1; k < 3; k++) {
			t = otype(v, k);
			if (v->bad)
				return -1;
			if (t && !is_usize(t))
				return fail(v, "slice bounds are usize, not %s", ts(t));
		}
		if (!(d = dst_type(v)))
			return -1;
		if (!is_ref(d) || d->a->kind != TY_ARRAY || d->a->sub != ARR_FROZEN ||
		    d->a->a != p->a->a || rspace(d) != rspace(p))
			return fail(v, "the slice has type %s, expected a %s [%s]", ts(d),
				    ir_space_name(rspace(p)), ts(p->a->a));
		return 0;
	}
	case IR_GET_TAG: {
		if (!(d = dst_type(v)))
			return -1;
		if (!is_intk(d))
			return fail(v, "a tag is an integer, not %s", ts(d));
		const struct type *p = want_ref(v, 0, "the value");
		if (!p)
			return -1;
		if (!is_tagged(p->a))
			return fail(v, "%s has no tag", ts(p->a));
		if (rspace(p) != in->space)
			return fail(v, "the address is a %s reference but get_tag reads %s",
				    ir_space_name(rspace(p)), ir_space_name(in->space));
		return 0;
	}
	case IR_SET_TAG: {
		const struct type *p = want_ref(v, 0, "the value");
		if (!p)
			return -1;
		if (!is_tagged(p->a))
			return fail(v, "%s has no tag", ts(p->a));
		if (rspace(p) != IRS_RAM)
			return fail(v, "set_tag writes ram");
		return 0;
	}
	case IR_CALL: {
		if (!in->callee)
			return fail(v, "call names no function");
		if (call_args(v, in->callee, 0))
			return -1;
		v->rep = in->callee->nmerged != 0;
		int rc = result_dst(v, in->callee->ret);
		v->rep = 0;
		return rc;
	}
	case IR_FUTURE: case IR_SPAWN:
		if (!in->callee)
			return fail(v, "'%s' names no function", ir_op_name(in->op));
		if (!(in->callee->flags & IRF_ASYNC))
			return fail(v, "'%s' needs an async function; @%s is not", ir_op_name(in->op),
				    in->callee->name);
		if (call_args(v, in->callee, 0))
			return -1;
		if (in->op == IR_SPAWN && !in->aux)
			return spawn_result(v, in->callee);
		if (in->sret != IR_NONE)
			return fail(v, "'%s' gives a register, not memory", ir_op_name(in->op));
		if (!(d = dst_type(v)))
			return -1;
		if (d->kind != (in->op == IR_FUTURE ? TY_FUTURE : TY_HANDLE) || d->a != in->callee->ret)
			return fail(v, "the result has type %s, expected %s of %s", ts(d),
				    in->op == IR_FUTURE ? "a Future" : "a Handle", ts(in->callee->ret));
		return 0;
	case IR_INTRINSIC:
		if (in->aux >= IRI__COUNT)
			return fail(v, "unknown intrinsic %u", in->aux);
		switch (in->aux) {
		case IRI_ATOMIC_LOAD: case IRI_ATOMIC_STORE: case IRI_ATOMIC_ADD: case IRI_ATOMIC_SUB: {
			const struct type *p = want_ref(v, 0, "the atomic");
			if (!p)
				return -1;
			if (p->a->kind != TY_OPAQUE || !p->a->n)
				return fail(v, "%s is not an Atomic", ts(p->a));
			if (in->aux == IRI_ATOMIC_LOAD)
				return in->n == 1 ? result_dst(v, p->a->list[0])
						  : fail(v, "atomic_load takes the atomic");
			return in->n == 2 ? want_opnd(v, 1, p->a->list[0], "the value")
					  : fail(v, "the atomic and a value are needed");
		}
		case IRI_FITS:
			if (!(d = dst_type(v)))
				return -1;
			return d->kind == TY_BOOL && in->n == 1 ? 0
				: fail(v, "fits takes an integer and gives bool");
		case IRI_UNIT:
			if (!(d = dst_type(v)))
				return -1;
			return d->kind == TY_UNITQ && in->n == 1 ? 0
				: fail(v, "unit takes an integer and gives a unit quantity");
		case IRI_AS_STR:
			if (!(d = dst_type(v)) || !want_ref(v, 0, "the bytes"))
				return -1;
			return 0;
		case IRI_WAIT: {
			const struct type *p = in->n == 1 ? want_ref(v, 0, "the flag") : NULL;
			if (!p)
				return v->bad ? -1 : fail(v, "wait takes the flag");
			if (p->a->kind != TY_OPAQUE || p->a->n != 1 || p->a->list[0]->kind != TY_BOOL)
				return fail(v, "wait needs an Atomic<bool>, not %s", ts(p->a));
			if (!(d = dst_type(v)))
				return -1;
			return d->kind == TY_FUTURE && d->a && d->a->kind == TY_UNIT ? 0
				: fail(v, "wait gives a Future<()>, not %s", ts(d));
		}
		case IRI_SPIN:
			if (in->n != 1 || in->dst != IR_NONE)
				return fail(v, "spin takes a Duration and gives nothing");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_UNITQ ||
							 !t->name || strcmp(t->name, "Duration")))
				return v->bad ? -1 : fail(v, "spin takes a Duration");
			return 0;
		case IRI_ATOMIC_SWAP: {
			const struct type *p = want_ref(v, 0, "the atomic");
			if (!p)
				return -1;
			if (p->a->kind != TY_OPAQUE || !p->a->n)
				return fail(v, "%s is not an Atomic", ts(p->a));
			if (in->n != 2 || want_opnd(v, 1, p->a->list[0], "the value"))
				return v->bad ? -1 : fail(v, "atomic_swap takes the atomic and a value");
			return result_dst(v, p->a->list[0]);
		}
		case IRI_PENDING:  /* docs/exec.md §2: pending at its first poll */
			if (in->n || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "pending takes nothing");
			return d->kind == TY_FUTURE && d->a && d->a->kind == TY_UNIT ? 0
				: fail(v, "pending gives a Future<()>, not %s", ts(d));
		case IRI_SLOTS: case IRI_BOOT:
			if (in->n || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "%s takes nothing", ir_intrinsic_name(in->aux));
			return d->kind == TY_INT && d->bits == (in->aux == IRI_SLOTS ? 8 : 16) &&
				!(d->flags & INT_SIGNED) ? 0 : fail(v, "%s gives %s, not %s", ir_intrinsic_name(in->aux),
					   in->aux == IRI_SLOTS ? "u8" : "u16", ts(d));
		case IRI_POLL:
			if (in->n != 1 || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "poll takes a slot");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_INT || t->bits != 8))
				return v->bad ? -1 : fail(v, "poll takes a u8 slot");
			return d->kind == TY_BOOL ? 0 : fail(v, "poll gives bool, not %s", ts(d));
		case IRI_BOUND:   /* folded once its operand is a constant (docs/exec.md §2) */
			if (in->n != 1 || !(d = dst_type(v)) || d->kind != TY_BOOL)
				return v->bad ? -1 : fail(v, "bound takes a vector number and gives bool");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_INT || t->bits != 8))
				return v->bad ? -1 : fail(v, "bound takes a u8 vector number");
			return 0;
		case IRI_CLI: case IRI_SEI:
			return !in->n && in->dst == IR_NONE ? 0
				: fail(v, "%s takes and gives nothing", ir_intrinsic_name(in->aux));
		case IRI_SLEEP:
			return in->n == 1 && in->a[0].kind == IRO_IMM && in->dst == IR_NONE ? 0
				: fail(v, "sleep takes an immediate bool (sei first) and gives nothing");
		case IRI_BLOCK:
			t = otype(v, 0);
			if (v->bad)
				return -1;
			if (!is_async_val(t))
				return fail(v, "block waits for a future, not %s", t ? ts(t) : "an immediate");
			return result_dst(v, t->a);
		default:
			return 0;
		}
	case IR_AWAIT_TAKE:
		t = in->n == 1 ? otype(v, 0) : NULL;
		if (v->bad)
			return -1;
		if (!is_async_val(t))
			return fail(v, "await_take reads a future or handle");
		return result_dst(v, t->a);
	case IR_CANCEL:
		t = in->n == 1 ? otype(v, 0) : NULL;
		if (v->bad)
			return -1;
		return is_async_val(t) ? 0 : fail(v, "cancel takes a future or handle");
	case IR_FIELD_RMW:
		if (in->n != 2 || in->a[0].kind != IRO_IMM)
			return fail(v, "field_rmw takes a register address and a value");
		if (in->space != IRS_IO)
			return fail(v, "field_rmw writes a register (io)");
		if (!in->mask || in->j == 0 || in->k + in->j > 32 ||
		    in->mask != (uint32_t)(((UINT64_C(1) << in->j) - 1) << in->k) ||
		    (in->keep & in->mask))
			return fail(v, "mask, shift, width and keep do not agree");
		t = otype(v, 1);
		if (v->bad)
			return -1;
		if (t && !is_intk(norm(t)))
			return fail(v, "a field is written with an integer, not %s", ts(t));
		return 0;
	case IR_ISR_ENTER:
		if (!(f->flags & IRF_ISR))
			return fail(v, "isr_enter outside an #[isr] function");
		if (v->b != 0 || v->i != 0)
			return fail(v, "isr_enter must be the first instruction of the entry block");
		return 0;
	case IR_BR:
		return in->nsucc == 1 ? 0 : fail(v, "br has one successor");
	case IR_CBR:
		if (in->nsucc != 2 || in->n != 1)
			return fail(v, "cbr takes a condition and two successors");
		t = otype(v, 0);
		if (v->bad)
			return -1;
		if (t && t->kind != TY_BOOL)
			return fail(v, "a branch condition is a bool, not %s", ts(t));
		return 0;
	case IR_RET:
		if (f->flags & IRF_ISR)
			return fail(v, "an #[isr] function leaves with isr_exit, not ret");
		if (f->sret || !f->ret || f->ret->kind == TY_UNIT || f->ret->kind == TY_NEVER)
			return in->n == 0 ? 0 : fail(v, "this function returns no value in a register");
		return in->n == 1 ? want_opnd(v, 0, f->ret, "the result")
				  : fail(v, "ret needs a value of type %s", ts(f->ret));
	case IR_TRAP:
		return in->aux < IRT__COUNT ? 0 : fail(v, "unknown trap reason %u", in->aux);
	case IR_ISR_EXIT:
		return f->flags & IRF_ISR ? 0 : fail(v, "isr_exit outside an #[isr] function");
	case IR_AWAIT_POINT:
		if (!(f->flags & IRF_ASYNC))
			return fail(v, "an await point outside an async function");
		if (in->nsucc != 1 || in->n != 1)
			return fail(v, "await_point takes a future and its resume block");
		t = otype(v, 0);
		if (v->bad)
			return -1;
		return is_async_val(t) ? 0 : fail(v, "await_point waits for a future or handle");
	case IR_SELECT:
		if (!(f->flags & IRF_ASYNC))
			return fail(v, "select outside an async function");
		if (in->n == 0 || in->nsucc != in->n)
			return fail(v, "select takes one block per future");
		for (uint32_t k = 0; k < in->n; k++) {
			t = otype(v, k);
			if (v->bad)
				return -1;
			if (!is_async_val(t))
				return fail(v, "select waits for futures or handles");
		}
		return 0;
	default:
		return 0;
	}
}

/* Rule 2: definitions on every path, as a forward must-dataflow. */
static int check_defs(struct vctx *v)
{
	const struct ir_func *f = v->f;
	uint32_t nb = f->nblocks, nw = (f->nregs + 63) / 64;
	if (!nw)
		nw = 1;
	arena a = {0};
	uint64_t *in = arena_alloc(&a, (size_t)nb * nw * sizeof *in);
	uint64_t *out = arena_alloc(&a, (size_t)nb * nw * sizeof *out);
	uint64_t *cur = arena_alloc(&a, nw * sizeof *cur);
	uint8_t *reach = arena_alloc(&a, nb);
	uint32_t *stack = arena_alloc(&a, nb * sizeof *stack);
	uint32_t **preds = arena_alloc(&a, nb * sizeof *preds);
	uint32_t *npred = arena_alloc(&a, nb * sizeof *npred), *cpred = arena_alloc(&a, nb * sizeof *cpred);

	/* Reachability and predecessors. */
	uint32_t sp = 0;
	reach[0] = 1;
	stack[sp++] = 0;
	while (sp) {
		uint32_t b = stack[--sp];
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++) {
			uint32_t s = t->succ[k];
			npred[s]++;
			if (!reach[s]) {
				reach[s] = 1;
				stack[sp++] = s;
			}
		}
	}
	for (uint32_t b = 0; b < nb; b++)
		preds[b] = arena_alloc(&a, (npred[b] ? npred[b] : 1) * sizeof **preds);
	for (uint32_t b = 0; b < nb; b++) {
		if (!reach[b])
			continue;
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++)
			preds[t->succ[k]][cpred[t->succ[k]]++] = b;
	}

	/* Everything starts defined except at the entry, then shrinks. */
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t w = 0; w < nw; w++)
			out[b * nw + w] = ~UINT64_C(0);
	int changed = 1;
	while (changed) {
		changed = 0;
		for (uint32_t b = 0; b < nb; b++) {
			if (!reach[b])
				continue;
			uint64_t *bi = in + (size_t)b * nw;
			if (b == 0) {
				memset(bi, 0, nw * sizeof *bi);
				for (uint32_t r = 0; r < f->nparams; r++)
					bi[r / 64] |= UINT64_C(1) << (r % 64);
			} else {
				for (uint32_t w = 0; w < nw; w++)
					bi[w] = ~UINT64_C(0);
			}
			for (uint32_t k = 0; k < cpred[b]; k++)
				for (uint32_t w = 0; w < nw; w++)
					bi[w] &= out[(size_t)preds[b][k] * nw + w];
			memcpy(cur, bi, nw * sizeof *cur);
			const struct ir_block *bb = &f->blocks[b];
			for (uint32_t i = 0; i < bb->n; i++)
				if (bb->ins[i].dst < f->nregs)
					cur[bb->ins[i].dst / 64] |= UINT64_C(1) << (bb->ins[i].dst % 64);
			if (memcmp(cur, out + (size_t)b * nw, nw * sizeof *cur)) {
				memcpy(out + (size_t)b * nw, cur, nw * sizeof *cur);
				changed = 1;
			}
		}
	}

	/* The uses, in order, against what is defined before each. */
	int rc = 0;
	for (uint32_t b = 0; b < nb && !rc; b++) {
		if (!reach[b])
			continue;
		memcpy(cur, in + (size_t)b * nw, nw * sizeof *cur);
		const struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n && !rc; i++) {
			const struct ir_insn *x = &bb->ins[i];
			v->b = b;
			v->i = i;
			v->in = x;
			for (uint32_t k = 0; k < x->n && !rc; k++) {
				uint32_t r = x->a[k].reg;
				if (x->a[k].kind == IRO_REG && !(cur[r / 64] >> (r % 64) & 1))
					rc = fail(v, "register %%%u may be used before it is defined", r);
			}
			if (!rc && x->sret != IR_NONE && !(cur[x->sret / 64] >> (x->sret % 64) & 1))
				rc = fail(v, "register %%%u may be used before it is defined", x->sret);
			if (x->dst < f->nregs)
				cur[x->dst / 64] |= UINT64_C(1) << (x->dst % 64);
		}
	}
	arena_free(&a);
	return rc;
}

static int verify_func(const struct ir_program *ir, const struct ir_func *f, char *msg, size_t n)
{
	struct vctx v = {f, 0, 0, NULL, msg, n, 0, 0};
	if (!f->nblocks) {
		snprintf(msg, n, "ir: fn %s has no blocks", f->name);
		return -1;
	}
	if (f->nparams > f->nregs) {
		snprintf(msg, n, "ir: fn %s has more parameters than registers", f->name);
		return -1;
	}
	if (ir->async_lowered) {  /* rule 5 */
		if (f->flags & IRF_ASYNC) {
			snprintf(msg, n, "ir: fn %s is still async after async lowering", f->name);
			return -1;
		}
		for (uint32_t r = 0; r < f->nregs; r++)
			if (is_async_val(f->regs[r].ty)) {
				snprintf(msg, n, "ir: fn %s: register %%%u has type %s after async "
					 "lowering", f->name, r, ts(f->regs[r].ty));
				return -1;
			}
	}
	/* Rule 1: blocks and terminators; rules 3, 4 and 5 per instruction. */
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *bb = &f->blocks[b];
		v.b = b;
		v.in = NULL;
		if (!bb->n)
			return fail(&v, "the block is empty");
		for (uint32_t i = 0; i < bb->n; i++) {
			v.i = i;
			v.in = &bb->ins[i];
			int term = (ir_op_flags(v.in->op) & IR_TERM) != 0;
			if (term && i + 1 < bb->n)
				return fail(&v, "a terminator in the middle of the block");
			if (!term && i + 1 == bb->n)
				return fail(&v, "the block does not end in a terminator");
			if (v.in->dst != IR_NONE && v.in->dst >= f->nregs)
				return fail(&v, "the destination is not a register of the function");
			if (check_insn(&v, ir))
				return -1;
		}
	}
	return check_defs(&v);
}

int ir_verify(const struct ir_program *ir, const struct ir_func *f, char *msg, size_t n)
{
	if (n)
		msg[0] = 0;
	if (f)
		return verify_func(ir, f, msg, n);
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		if (ir->funcs[i]->flags & IRF_LOWERED)
			if (verify_func(ir, ir->funcs[i], msg, n))
				return -1;
	return 0;
}
