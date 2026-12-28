/* Lowering: the typed AST to IR. docs/ir.md is the spec; the section
 * numbers below refer to it.
 *
 * Layout of this file:
 *
 *   1. state: values, destinations, bindings, frames;
 *   2. small builders over ir.c (one instruction each);
 *   3. types: substitution per frame, concrete spaces, what the IR can
 *      hold;
 *   4. functions: instances (§5) and their signatures;
 *   5. statics and constants (§3);
 *   6. values: coercions between what an expression gives and what its
 *      context wants;
 *   7. places: variables, fields, elements, registers;
 *   8. expressions, calls and built-ins (§4);
 *   9. patterns;
 *  10. statements and control flow;
 *  11. the program.
 *
 * Lowering recurses over the AST only; an inline expansion (§4) lowers
 * another function's body at most IR_MAX_INLINE deep. An unsupported
 * construct (§8) is reported and abandons the function through longjmp;
 * its IR is left out. */

#include "ir.h"
#include "simd.h"
#include "power.h"
#include "host.h"
#include "manifest.h"
#include "comptime.h"
#include "calls.h"
#include "manifest.h"
#include "program.h"
#include "roots.h"
#include "stacks.h"
#include "threads.h"
#include "cores.h"
#include "types_impl.h"

#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- 1. state ------------------------------------------------------------ */

enum { V_NONE, V_REG, V_IMM, V_MEM };

/* What an expression gives: nothing (unit, never), a register, an
 * immediate, or a value of type ty in memory at the address in reg. A
 * loose value is an untyped integer (a literal-bounded loop counter) held
 * in a usize register; it converts to the integer type its use wants.
 * LOOSE_RANGED: it is known to lie in lo..=hi (empty when lo > hi), and a
 * use that wants a narrower type is refused at compile time if the range
 * does not fit; LOOSE_ANY: the range is not known and the conversion is
 * checked at run time. Either way no conversion truncates silently. */
enum { LOOSE_ANY = 1, LOOSE_RANGED };

struct val {
	uint8_t kind;
	uint8_t loose;
	uint32_t reg;
	int64_t imm;
	struct type *ty;
	int64_t lo, hi;        /* LOOSE_RANGED */
};

enum { D_REG = 1, D_MEM };

/* Where a result goes: into register reg, or into memory at the address
 * in register reg; ty is the type the destination holds. */
struct dest {
	uint8_t kind;
	uint32_t reg;
	struct type *ty;
};

enum { B_REG = 1, B_MEM, B_IMM, B_FN, B_BLOCK };

struct frame;
struct loop;

struct binding {
	struct decl *d;
	uint8_t kind;
	uint8_t loose;         /* a loose value (struct val), and its range */
	int64_t lo, hi;
	uint32_t reg;          /* B_REG: the register; B_MEM: the address */
	uint32_t slot;         /* B_MEM made by new_local: its slot + 1; 0 otherwise */
	int64_t imm;           /* B_IMM */
	struct type *ty;
	struct decl *fn;       /* B_FN: the function */
	struct type **fargs;   /* B_FN: its type arguments */
	uint32_t nfargs;
	struct node *tb;       /* B_BLOCK: the trailing block */
	struct frame *tbf;     /* the frame it was written in */
	struct loop *tbl;      /* the loops around it there */
	int ds;                /* a growing array, or a reference a push goes
				* through: its data stack; -1 none (docs/stacks.md §7) */
	uint32_t dsmax;        /* the max its pushes compare with; 0 none */
	int8_t *dss;           /* multi-slot struct holding growing-array refs */
	uint32_t *dsmaxs;
	uint32_t ndss;
};

struct loop {
	struct loop *up;
	uint32_t brk, cont;
	struct dest d;         /* break values */
	uint32_t dsn;          /* the data-stack marks made before it */
};

enum { R_NONE, R_REG, R_MEM };

/* One function body being lowered: the IR function's own, or an inline
 * expansion of a function with fn parameters. */
struct frame {
	struct frame *up;
	struct node *fn;
	struct module *mod;
	const struct node *gens;
	struct type **targs;
	uint32_t ntargs;
	struct binding *b;
	uint32_t nb, capb;
	int depth;             /* inline expansions this frame is inside */
	int inl;
	struct type *ret;      /* the concrete result type */
	int rkind;             /* R_*: how a result is returned */
	struct dest rd;        /* inline R_REG, and R_MEM: where it goes */
	uint32_t rblock;       /* inline: the block after the expansion */
	int retspace;          /* a result `&T` with no space: its space */
	struct loop *loop;
	int hidden;            /* a member of a `return … from` chain: ret is
				* its own T, the IR result Result<T, payload> */
	uint32_t dsn;          /* the data-stack marks made before it */
};

struct glob {
	const void *key;   /* a declaration or a string literal node */
	struct ir_static *s;
};

struct lower {
	struct ir_program *ir;
	struct program *p;
	struct ir_func *f;
	uint32_t cur;
	struct frame *fr;
	jmp_buf fail;
	struct decl **addressed;
	uint32_t naddr, capaddr;
	struct glob *gl;
	uint32_t ngl, capgl;
	const char *underscore;
	const char *sp_names[IRS_IO + 1];
	struct type *spawn_rt;  /* N_SPAWN: the Result type of the spawn being lowered */
	/* Data stacks (docs/stacks.md §7): the marks of the growing arrays in
	 * scope, innermost last; the array a growing call's result builds. */
	struct dsmark {
		uint32_t mark;     /* u16: the top before it */
		int stack;
	} *dsm;
	uint32_t ndsm, capdsm;
	int dsret;
	uint32_t dsretmax;
};

/* ---- errors -------------------------------------------------------------- */

static void stop(struct lower *L)
{
	longjmp(L->fail, 1);
}

static void unsupported(struct lower *L, span sp, const char *fmt, ...) DIAG_PRINTF(3, 4);
static void unsupported(struct lower *L, span sp, const char *fmt, ...)
{
	char what[400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(what, sizeof what, fmt, ap);
	va_end(ap);
	error_at(sp, "%s is not supported by the IR yet", what);
	stop(L);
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

static const char *aprintf(struct lower *L, const char *fmt, ...) DIAG_PRINTF(2, 3);
static const char *aprintf(struct lower *L, const char *fmt, ...)
{
	char tmp[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(tmp, sizeof tmp, fmt, ap);
	va_end(ap);
	return arena_strndup(&L->ir->a, tmp, strlen(tmp));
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

/* ---- 2. builders --------------------------------------------------------- */

static struct ir_opnd OR(uint32_t r)
{
	struct ir_opnd o = {IRO_REG, r, 0};
	return o;
}

static struct ir_opnd OI(int64_t v)
{
	struct ir_opnd o = {IRO_IMM, 0, v};
	return o;
}

static struct ir_opnd opnd(struct val v)
{
	assert(v.kind == V_REG || v.kind == V_IMM);
	return v.kind == V_REG ? OR(v.reg) : OI(v.imm);
}

static struct ir_insn mk(int op, span sp)
{
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	in.op = (uint16_t)op;
	in.dst = IR_NONE;
	in.sret = IR_NONE;
	in.sp = sp;
	return in;
}

static int ended(struct lower *L)
{
	struct ir_block *b = &L->f->blocks[L->cur];
	return b->n && (ir_op_flags(b->ins[b->n - 1].op) & IR_TERM);
}

static uint32_t new_block(struct lower *L)
{
	if (L->f->nblocks >= IR_MAX_BLOCKS) {
		error_at(L->f->sp, "function '%s' needs more than IR_MAX_BLOCKS (%d) blocks",
			 L->f->name, IR_MAX_BLOCKS);
		stop(L);
	}
	return ir_block_new(L->ir, L->f);
}

/* Appends to the current block; after a terminator, code is dead and
 * goes to a new block that ir_prune() drops. */
static struct ir_insn *emit(struct lower *L, const struct ir_insn *in)
{
	if (ended(L))
		L->cur = new_block(L);
	return ir_append(L->ir, L->f, L->cur, in);
}

static uint32_t new_reg(struct lower *L, struct type *t, const char *name)
{
	if (L->f->nregs >= IR_MAX_REGS) {
		error_at(L->f->sp, "function '%s' needs more than IR_MAX_REGS (%d) registers",
			 L->f->name, IR_MAX_REGS);
		stop(L);
	}
	return ir_reg_new(L->ir, L->f, ir_gview(t), name);
}

static struct type *rty(struct lower *L, uint32_t r)
{
	return L->f->regs[r].ty;
}

static void set_cur(struct lower *L, uint32_t b)
{
	L->cur = b;
}

static void br(struct lower *L, uint32_t b, span sp)
{
	struct ir_insn in = mk(IR_BR, sp);
	in.succ = &b;
	in.nsucc = 1;
	emit(L, &in);
}

static void cbr(struct lower *L, struct val c, uint32_t t, uint32_t f, span sp)
{
	if (c.kind == V_IMM) {
		br(L, c.imm ? t : f, sp);
		return;
	}
	uint32_t s[2] = {t, f};
	struct ir_opnd o = opnd(c);
	struct ir_insn in = mk(IR_CBR, sp);
	in.a = &o;
	in.n = 1;
	in.succ = s;
	in.nsucc = 2;
	emit(L, &in);
}

static void trap(struct lower *L, int reason, span sp)
{
	struct ir_insn in = mk(IR_TRAP, sp);
	in.aux = (uint8_t)reason;
	emit(L, &in);
}

static uint32_t op2(struct lower *L, int op, struct type *t, struct val a, struct val b, span sp)
{
	struct ir_opnd o[2] = {opnd(a), opnd(b)};
	struct ir_insn in = mk(op, sp);
	in.dst = new_reg(L, t, NULL);
	in.a = o;
	in.n = 2;
	emit(L, &in);
	return in.dst;
}

static uint32_t op1(struct lower *L, int op, struct type *t, struct val a, span sp)
{
	struct ir_opnd o = opnd(a);
	struct ir_insn in = mk(op, sp);
	in.dst = new_reg(L, t, NULL);
	in.a = &o;
	in.n = 1;
	emit(L, &in);
	return in.dst;
}

static void copy_to(struct lower *L, uint32_t dst, struct val v, span sp)
{
	struct ir_opnd o = opnd(v);
	struct ir_insn in = mk(IR_COPY, sp);
	in.dst = dst;
	in.a = &o;
	in.n = 1;
	emit(L, &in);
}

static void check(struct lower *L, int op, int reason, struct type *t, struct val a,
		  struct val *b, span sp)
{
	struct ir_opnd o[2] = {opnd(a), b ? opnd(*b) : OI(0)};
	struct ir_insn in = mk(op, sp);
	in.aux = (uint8_t)reason;
	in.ty = t;
	in.a = o;
	in.n = b ? 2 : 1;
	emit(L, &in);
}

static struct val vreg(uint32_t r, struct type *t)
{
	struct val v = {V_REG, 0, r, 0, t, 0, 0};
	return v;
}

static struct val vimm(int64_t x, struct type *t)
{
	struct val v = {V_IMM, 0, 0, x, t, 0, 0};
	return v;
}

static struct val vmem(uint32_t addr, struct type *t)
{
	struct val v = {V_MEM, 0, addr, 0, t, 0, 0};
	return v;
}

static struct val vnone(void)
{
	struct val v = {V_NONE, 0, 0, 0, NULL, 0, 0};
	return v;
}

/* ---- 3. types ------------------------------------------------------------ */

static int growing(const struct type *t)
{
	return t && t->kind == TY_ARRAY && (t->sub == ARR_GROW || t->sub == ARR_SHRINK);
}

/* A growing array's view on a host: [T; ..N], N the most elements of T the
 * region holds and at least 65536, so its length is four bytes (docs/host.md
 * §13.1) and the view's size fits a u32. */
static uint32_t gview_host_len(struct type *e)
{
	if (type_layout(e) != 0)
		return 0x10000u;
	uint32_t stride = e->align > 1 ? (e->size + e->align - 1) / e->align * e->align : e->size;
	uint32_t n = stride ? DS_HOST_REGION_MAX / stride : 0xFFFFFFFFu;
	return n > 0x10000u ? n : 0x10000u;
}

/* A growing array in the IR is the [T; ..65535] it is laid out as: a
 * length and its elements, on a data stack (docs/stacks.md §7); on a host
 * a longer view with a four-byte length (gview_host_len). */
struct type *ir_gview(struct type *t)
{
	if (growing(t))
		return t_array(t->a, ARR_CAP, target_is_host ? gview_host_len(t->a) : 65535u, NULL);
	if (t && t->kind == TY_REF && !t->b && growing(t->a))
		return t_ref(ir_gview(t->a), t->sub & REF_MUT, t->name, NULL);
	return t;
}

static struct type *T(struct lower *L, struct type *t)
{
	struct frame *F = L->fr;
	if (F && F->ntargs && t)
		t = subst(t, F->gens, F->targs, F->ntargs);
	return ir_gview(t);
}

static struct type *nty(struct lower *L, struct node *x)
{
	return x && x->ty ? T(L, x->ty) : t_error;
}

static struct type *norm(struct type *t)
{
	return t && t->kind == TY_BITS ? t->a : t;
}

static struct type *ity(struct lower *L, const char *name)
{
	int sign = name[0] == 'i';
	struct type k = {.kind = TY_INT, .bits = (uint16_t)atoi(name + 1),
			 .flags = (uint8_t)(sign ? INT_SIGNED : 0),
			 .name = intern_cstr(&L->p->names, name)};
	if (!strcmp(name, "usize"))
		return t_usize;
	return type_intern(&k);
}

static int is_ref(const struct type *t)
{
	return t && t->kind == TY_REF;
}

static int rsp(const struct type *t)
{
	int s = ir_space_of(t ? t->name : NULL);
	return s ? s : IRS_RAM;
}

static const char *spname(struct lower *L, int s)
{
	return L->sp_names[s ? s : IRS_RAM];
}

/* A reference to target in space s; mutable unless s is read-only. */
static struct type *ref_to(struct lower *L, struct type *target, int s, int mut)
{
	if (s == IRS_FLASH || s == IRS_EEPROM)
		mut = 0;
	return t_ref(target, mut, spname(L, s), NULL);
}

/* The declared type with the space of the actual reference, when the
 * declaration names none (a space-generic `&T`). */
static struct type *concrete(struct lower *L, struct type *decl, struct type *actual)
{
	if (is_ref(decl) && !decl->name && !decl->b)
		return t_ref(decl->a, decl->sub & REF_MUT, spname(L, actual && is_ref(actual)
								 ? rsp(actual) : IRS_RAM), NULL);
	return decl;
}

/* Whether the target has a single-precision FPU (CAPS.fpu32): f32 values
 * and arithmetic in the IR (docs/ir.md §2.6). */
static int fpu32(struct lower *L)
{
	const struct manifest *m = L->p->manifest;
	if (m && m->caps.present && m->caps.fpu32)
		return 1;
	return L->p->host_mf && L->p->host_mf->caps.fpu32;
}

/* Whether the target has a double-precision FPU (CAPS.fpu64): f64 values
 * and arithmetic in the IR (docs/host.md). */
static int fpu64(struct lower *L)
{
	const struct manifest *m = L->p->manifest;
	if (m && m->caps.present && m->caps.fpu64)
		return 1;
	return L->p->host_mf && L->p->host_mf->caps.fpu64;
}

/* An f32's bits as an immediate, and back. */
static int64_t f32_bits(float x)
{
	uint32_t w;
	memcpy(&w, &x, 4);
	return w;
}

static float f32_of(int64_t b)
{
	uint32_t w = (uint32_t)b;
	float x;
	memcpy(&x, &w, 4);
	return x;
}

/* An f64's bits as an immediate, and back. */
static int64_t f64_bits(double x)
{
	uint64_t w;
	memcpy(&w, &x, 8);
	return (int64_t)w;
}

static double f64_of(int64_t b)
{
	uint64_t w = (uint64_t)b;
	double x;
	memcpy(&x, &w, 8);
	return x;
}

/* Why the IR cannot hold a value of type t, or NULL (f32/f64: whether the
 * target has single/double-precision FPU). */
static const char *bad_type(struct type *t, int depth, int f32, int f64)
{
	if (!t || depth > 64)
		return NULL;
	switch (t->kind) {
	case TY_ERROR: return "a value whose type the checker left unresolved (an internal error)";
	case TY_INTLIT: return "an integer without a width (give the binding a type)";
	case TY_GENERIC: return "a value of a generic type outside an instance";
	case TY_FLOAT:  /* f32/f64 on a target with an FPU (docs/ir.md §2.6, docs/host.md) */
		if (t->bits == 64)
			return f64 ? NULL : "f64 (it needs the capability fpu64, which no part has, and there is "
					    "no software floating point)";
		return f32 ? NULL : "f32 on a part without a single-precision FPU (CAPS.fpu32)";
	case TY_TYPE: return "a type as a value";
	case TY_RANGE: return "a range as a value";
	case TY_FN: return "a function value outside a call";
	case TY_REF:  /* a link lives in its field; read, it is a reference */
		if (t->b && (t->flags & REF_POOL))
			return NULL;  /* a slot number: a value anywhere (docs/bytes.md §5.1) */
		if (t->b)
			return depth == 0 ? "a relative link outside a field" : NULL;
		if (growing(t->a))
			return bad_type(t->a->a, depth + 1, f32, f64);
		return bad_type(t->a, depth + 1, f32, f64);
	case TY_ARRAY:
		if (t->sub == ARR_GROW || t->sub == ARR_SHRINK)
			return "a growable array (a data stack)";
		if (t->decl)
			return "an array sized by a comptime parameter";
		return bad_type(t->a, depth + 1, f32, f64);
	case TY_OPTION:
		if (depth == 0 && t->a->kind == TY_REF && t->a->b && !(t->a->flags & REF_POOL))
			return "a relative link outside a field";
		return bad_type(t->a, depth + 1, f32, f64);
	case TY_FUTURE: case TY_HANDLE:
		return bad_type(t->a, depth + 1, f32, f64);
	case TY_SIMD:   /* its lanes' (docs/simd.md §2.1) */
		return t->len ? bad_type(t->a, depth + 1, f32, f64)
			: "a vector whose length is a generic outside an instance";
	case TY_RESULT: {
		const char *w = bad_type(t->a, depth + 1, f32, f64);
		return w ? w : bad_type(t->b, depth + 1, f32, f64);
	}
	case TY_TUPLE: case TY_OPAQUE:
		for (uint32_t i = 0; i < t->n; i++) {
			const char *w = bad_type(t->list[i], depth + 1, f32, f64);
			if (w)
				return w;
		}
		return NULL;
	case TY_STRUCT: case TY_ENUM: {
		struct node *s = struct_node(t);
		for (uint32_t i = 0; s && i < s->n; i++) {
			struct node *f = s->list[i];
			if (t->kind == TY_STRUCT) {
				if (f->kind != N_FIELD)
					continue;
				const char *w = bad_type(field_type(t, f), depth + 1, f32, f64);
				if (w)
					return w;
			} else {
				for (uint32_t j = 0; j < f->n; j++) {
					const char *w = bad_type(field_type(t, f->list[j]), depth + 1, f32, f64);
					if (w)
						return w;
				}
			}
		}
		return NULL;
	}
	default:
		return NULL;
	}
}

/* Only plain data may be read directly out of arbitrary bytes. In
 * particular a fixed layout alone is insufficient for booleans, tags,
 * references, affine handles and arrays with an in-band length. */
static int plain_data(struct type *t)
{
	if (!t || type_layout(t) != 0 || t->varsize || !t->size || type_is_affine(t))
		return 0;
	/* Layout sizes are uint32_t. Check the payload independently in
	 * wider arithmetic before using a size as an allocation stride. */
	uint64_t payload = 0;
	switch (t->kind) {
	case TY_INT: return !(t->flags & INT_VAR);
	case TY_FLOAT: return 1;
	case TY_ARRAY:
		return t->sub == ARR_FIXED && plain_data(t->a) &&
		       (uint64_t)t->a->size * t->len == t->size;
	case TY_TUPLE:
		for (uint32_t i = 0; i < t->n; i++) {
			if (!plain_data(t->list[i]))
				return 0;
			payload += t->list[i]->size;
		}
		return payload <= t->size;
	case TY_STRUCT: {
		struct node *s = struct_node(t);
		for (uint32_t i = 0; s && i < s->n; i++) {
			struct node *f = s->list[i];
			if (f->kind != N_FIELD)
				continue;
			struct type *ft = field_type(t, f);
			if (!plain_data(ft))
				return 0;
			payload += ft->size;
		}
		return s && payload <= t->size;
	}
	default: return 0;
	}
}

static void need_type(struct lower *L, struct type *t, span sp)
{
	const char *w = bad_type(t, 0, fpu32(L), fpu64(L));
	if (w)
		unsupported(L, sp, "%s", w);
	if (!ir_is_scalar(t) && t->kind != TY_UNIT && t->kind != TY_NEVER &&
	    (type_layout(t) != 0 || t->varsize))
		unsupported(L, sp, "a value of type %s, whose size is not fixed", tys(t));
}

static uint32_t temp(struct lower *L, struct type *t, const char *name, span sp)
{
	need_type(L, t, sp);
	uint32_t s = ir_slot_new(L->ir, L->f, t, name);
	struct ir_insn in = mk(IR_ADDR, sp);
	in.dst = new_reg(L, ref_to(L, t, IRS_RAM, 1), NULL);
	in.k = s;
	in.aux = name == NULL;   /* a new temporary on every evaluation */
	emit(L, &in);
	return in.dst;
}

/* ---- 4. functions -------------------------------------------------------- */

static struct node *attr(struct node *fn, int kind)
{
	for (uint32_t i = 0; fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == kind + 1)
			return fn->attrs->list[i];
	return NULL;
}

static int map_int_key(const struct type *t);
static int map_str_key(const struct type *t);
static int map_flat_key(const struct type *t);

/* A struct of the standard library declared #[sync] (docs/exec.md §14.7). */
static int sync_type(const struct type *t)
{
	return t && t->kind == TY_STRUCT && t->decl && t->decl->node && attr(t->decl->node, ATTR_SYNC);
}

/* One declared #[empty]: T.new() is its zero (docs/collections.md §2). */
static int empty_type(const struct type *t)
{
	return t && t->kind == TY_STRUCT && t->decl && t->decl->node && attr(t->decl->node, ATTR_EMPTY);
}

static struct ir_static *ds_top(struct lower *L, int k, span sp);
struct dest;
static struct decl *wait_fn_of(struct node *call);
static struct val await_wait_fn(struct lower *L, struct node *call, struct decl *fd, struct dest *d,
				span sp);

static int is_type_fn(struct node *fn)
{
	return fn->b && fn->b->kind == N_IDENT && !strcmp(fn->b->name, "type");
}

/* A function with a parameter of fn type is expanded inline (§4). */
static int has_fn_param(struct type *ft)
{
	for (uint32_t i = 0; ft && ft->kind == TY_FN && i < ft->n; i++)
		if (ft->list[i]->kind == TY_FN)
			return 1;
	return 0;
}

static int has_type_param(struct type *ft)
{
	for (uint32_t i = 0; ft && ft->kind == TY_FN && i < ft->n; i++)
		if (ft->list[i]->kind == TY_TYPE)
			return 1;
	return 0;
}

/* Is parameter type t space-generic: a reference that names no space? */
static int space_generic(const struct type *t)
{
	return is_ref(t) && !t->name && !t->b;
}

static const char *fn_name(struct lower *L, struct decl *fd, struct type **targs, uint32_t nt,
			   const uint8_t *spaces, uint32_t ns, const uint64_t *dskey, uint32_t nk)
{
	char buf[1024];
	size_t n = 0;
	struct module *m = fd->mod;
	if (m && strcmp(m->name, "main"))
		n += (size_t)snprintf(buf + n, sizeof buf - n, "%s.", m->name);
	n += (size_t)snprintf(buf + n, sizeof buf - n, "%s", fd->name);
	for (uint32_t i = 0; i < nt && n < sizeof buf; i++)
		n += (size_t)snprintf(buf + n, sizeof buf - n, "%s%s", i ? ", " : "<", tys(targs[i]));
	if (nt && n < sizeof buf)
		n += (size_t)snprintf(buf + n, sizeof buf - n, ">");
	int any = 0;
	for (uint32_t i = 0; i < ns; i++)
		any |= spaces[i] != IRS_RAM;
	for (uint32_t i = 0; any && i < ns && n < sizeof buf; i++)
		n += (size_t)snprintf(buf + n, sizeof buf - n, "%s%s", i ? "," : "[",
				      ir_space_name(spaces[i]));
	if (any && n < sizeof buf)
		n += (size_t)snprintf(buf + n, sizeof buf - n, "]");
	/* the data stacks its pushes reach (docs/stacks.md §7) */
	for (uint32_t i = 0; i < nk && n < sizeof buf; i++) {
		n += (size_t)snprintf(buf + n, sizeof buf - n, "%sds%u", i ? "," : "{", (unsigned)(dskey[i] & 0xFF));
		if (dskey[i] >> 8 && n < sizeof buf)
			n += (size_t)snprintf(buf + n, sizeof buf - n, " max %u", (unsigned)(dskey[i] >> 8));
	}
	if (nk && n < sizeof buf)
		snprintf(buf + n, sizeof buf - n, "}");
	return aprintf(L, "%s", buf);
}

/* The instance of fd for these type arguments and parameter spaces,
 * created (with its signature, not yet its body) if it is new. NULL
 * after an error. */
/* What a register holds for a function C calls: an address (docs/ir.md §2). */
static struct type *c_fn_ptr(void)
{
	return t_ptr(t_u8, 0);
}

/* A generic body may copy a parameter that only becomes affine in
 * this instance. This applies equally to bodies expanded at the call. */
static int affine_instance_ok(struct decl *fd, struct type **args, uint32_t n, span at)
{
	for (uint32_t i = 0; fd->node->c && i < n; i++) {
		if (!type_is_affine(args[i]))
			continue;
		int before = diag_error_count();
		affine_check_instance(fd->node, args, n);
		if (diag_error_count() != before) {
			note_at(at, "in this instance of '%s'", fd->name);
			return 0;
		}
		break;
	}
	return 1;
}

static struct ir_func *instance_k(struct lower *L, struct decl *fd, struct type **targs,
				  uint32_t nt, const uint8_t *spaces, uint32_t ns,
				  const uint64_t *dskey, uint32_t nk, span at)
{
	struct ir_program *ir = L->ir;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *g = ir->funcs[i];
		if (g->decl != fd || g->ntargs != nt || g->nspaces != ns || g->ndskey != nk ||
		    (g->flags & IRF_DISPATCH))   /* a #[dispatch] body (docs/simd.md §8) */
			continue;
		int same = 1;
		for (uint32_t k = 0; k < nt && same; k++)
			same = g->targs[k] == targs[k];
		for (uint32_t k = 0; k < ns && same; k++)
			same = g->spaces[k] == spaces[k];
		for (uint32_t k = 0; k < nk && same; k++)
			same = g->dskey[k] == dskey[k];
		if (same)
			return g->flags & IRF_FAILED ? NULL : g;
	}
	if (ir->nfuncs >= IR_MAX_FUNCS) {
		error_at(at, "the program needs more than IR_MAX_FUNCS (%d) functions",
			 IR_MAX_FUNCS);
		return NULL;
	}
	struct node *fn = fd->node;
	struct ir_func *g = ir_func_new(ir, fn_name(L, fd, targs, nt, spaces, ns, dskey, nk));
	g->decl = fd;
	g->fn = fn;
	g->sp = fn->nsp;
	g->inst_at = at;
	g->inst_from = L->f;
	g->ntargs = nt;
	if (nt) {
		g->targs = arena_alloc(&ir->a, nt * sizeof *g->targs);
		memcpy(g->targs, targs, nt * sizeof *targs);
	}
	if (!affine_instance_ok(fd, targs, nt, at)) {
		g->flags |= IRF_FAILED;
		return NULL;
	}
	g->nspaces = ns;
	if (ns) {
		g->spaces = arena_alloc(&ir->a, ns);
		memcpy(g->spaces, spaces, ns);
	}
	g->ndskey = nk;
	if (nk) {
		g->dskey = arena_alloc(&ir->a, nk * sizeof *g->dskey);
		memcpy(g->dskey, dskey, nk * sizeof *dskey);
	}
	if (fn->flags & NF_ASYNC)
		g->flags |= IRF_ASYNC;
	struct node *a;
	if ((a = attr(fn, ATTR_ISR))) {
		g->flags |= IRF_ISR;
		struct node *v = a->n ? unparen(a->list[0]) : NULL;
		g->vector = v && v->kind == N_IDENT ? v->name : NULL;
	}
	if (attr(fn, ATTR_CHECKFREE))
		g->flags |= IRF_CHECKFREE;
	/* #[ram]: code in SRAM where code otherwise runs from XIP flash, a
	 * Cortex-M part (docs/thumb.md §15); an AVR backend warns instead */
	if (attr(fn, ATTR_RAM) && L->p->manifest && manifest_bus_part(L->p->manifest))
		g->flags |= IRF_RAM;
	if (attr(fn, ATTR_NOINLINE))
		g->flags |= IRF_NOINLINE;
	if (attr(fn, ATTR_TRAP))   /* the trap handler's hook: it must not trap (§8) */
		g->flags |= IRF_TRAP | IRF_CHECKFREE;
	if ((a = attr(fn, ATTR_EXECUTOR)) && a->n == 1 && a->list[0]->kind == N_NAMED_ARG) {
		/* #[executor(priority = high | mid)] (docs/exec.md §15; calls_check
		 * refused any other form) */
		struct node *v = unparen(a->list[0]->a);
		if (v && v->kind == N_IDENT && v->name)
			g->exec = !strcmp(v->name, "high") ? 1 : !strcmp(v->name, "mid") ? 2 : 0;
	}
	if ((a = attr(fn, ATTR_POOL)) && a->n) {
		struct node *v = unparen(a->list[0]);
		uint64_t n;
		if (v && v->kind == N_INT && int_literal(v, &n) == 0)
			g->pool = (uint32_t)n;
		const struct ds_info *ds = L->p->stacks;   /* docs/stacks.md §11.1 */
		for (uint32_t k = 0; v && v->kind == N_IDENT && ds && k < ds->ns; k++)
			if (ds->s[k].pool == fn) {
				g->dynstack = k + 1;
				ds_top(L, (int)k, fn->sp);
			}
	}
	if (!strcmp(fd->name, "main") && fd->mod && !strcmp(fd->mod->name, "main"))
		g->flags |= IRF_MAIN;
	/* docs/cabi.md §4, §6: C's function, a signature whose body is linked; a
	 * function C may call. */
	int is_extern = (fn->flags & NF_EXTERN) && !fn->c && !attr(fn, ATTR_INTRINSIC);
	if (is_extern) {
		g->flags |= IRF_EXTERN | IRF_LOWERED;
		uint64_t n;
		if ((a = attr(fn, ATTR_STACK_BOUND)) && a->n == 1 && a->list[0]->kind == N_INT &&
		    int_literal(a->list[0], &n) == 0)
			g->c_stack = (uint32_t)n;
		if (attr(fn, ATTR_C_LEAF))
			g->flags |= IRF_CLEAF;
		/* #[link_name("sym")] (docs/cabi.md §4.1): the fn's own, after its
		 * block's, wins */
		for (uint32_t i = 0; fn->attrs && i < fn->attrs->n; i++) {
			const struct node *la = fn->attrs->list[i];
			if (la->op != ATTR_LINK_NAME + 1 || la->n != 1 || la->list[0]->kind != N_STRING)
				continue;
			const struct source_file *sf = diag_file(la->list[0]->sp.file);
			const char *t = sf->text + la->list[0]->sp.start + 1;
			size_t len = la->list[0]->sp.end - la->list[0]->sp.start - 2;
			char buf[128];
			if (len < sizeof buf) {
				memcpy(buf, t, len);
				buf[len] = 0;
				g->csym = intern_cstr(&L->p->names, buf);
			}
		}
		if ((a = attr(fn, ATTR_LINK)) && a->n == 1 && a->list[0]->kind == N_STRING) {
			uint32_t cap = a->list[0]->sp.end - a->list[0]->sp.start + 1;
			char *lib = arena_alloc(&L->ir->a, cap + 1);
			lib[lex_unescape(a->list[0]->sp, (uint8_t *)lib, cap)] = '\0';
			g->c_lib = lib;
		}
	}
	if (attr(fn, ATTR_C_CALLBACK))
		g->flags |= IRF_CCALLBACK;
	if (fn_is_c_export(fn))   /* docs/export.md §1: C calls it by its name */
		g->flags |= IRF_CCALLBACK | IRF_EXPORT;

	/* The signature, in the instance's types. */
	struct type *ft = fd->ty;
	const struct node *gens = fn->a;
	struct type *ret = subst(ft->a, gens, targs, nt);
	uint32_t si = 0, k = 0;
	if (space_generic(ret)) {
		int s = IRS_RAM, seen = 0;
		for (uint32_t i = 0; i < ns; i++) {
			if (seen && spaces[i] != s)
				s = IRS_NONE;
			else if (!seen)
				s = spaces[i];
			seen = 1;
		}
		ret = t_ref(ret->a, ret->sub & REF_MUT, spname(L, s ? s : IRS_RAM), NULL);
	}
	/* On a `return … from` chain: Result<T, payload> (§2, "return …
	 * from"); a member that never returns plainly has Result<(), …>. */
	const struct rfrom *rm = rfrom_find(L->p, fn, 0);
	if (rm && !(fn->flags & NF_ASYNC))
		ret = t_result(ret->kind == TY_NEVER ? t_unit : ret, rm->payload);
	ret = ir_gview(ret);  /* a growing result: built in the caller's array */
	g->ret = ret;
	const char *w = bad_type(ret, 0, fpu32(L), fpu64(L));
	if (!w && !ir_is_scalar(ret) && ret->kind != TY_UNIT && ret->kind != TY_NEVER &&
	    (type_layout(ret) != 0 || ret->varsize))
		w = "a result whose size is not fixed";
	if (w) {
		error_at(fn->b ? fn->b->sp : fn->nsp, "%s is not supported by the IR yet", w);
		g->flags |= IRF_FAILED;
		return NULL;
	}
	g->byval = arena_alloc(&ir->a, ft->n + 1);
	if (!ir_is_scalar(ret) && ret->kind != TY_UNIT && ret->kind != TY_NEVER) {
		g->sret = 1;
		ir_reg_new(ir, g, ref_to(L, ret, IRS_RAM, 1), "ret");
		k++;
	}
	for (uint32_t i = 0; i < ft->n; i++) {
		struct node *prm = fn->list[i];
		struct type *pt = subst(ft->list[i], gens, targs, nt);
		if (space_generic(ft->list[i]))
			pt = t_ref(pt->a, pt->sub & REF_MUT, spname(L, si < ns ? spaces[si++] : IRS_RAM),
				   NULL);
		pt = ir_gview(pt);
		if (is_extern && pt->kind == TY_FN)   /* a function's address */
			pt = c_fn_ptr();
		w = bad_type(pt, 0, fpu32(L), fpu64(L));
		if (!w && pt->kind == TY_UNIT)
			w = "a parameter of type ()";
		if (!w && !ir_is_scalar(pt) && (type_layout(pt) != 0 || pt->varsize))
			w = "a parameter whose size is not fixed";
		if (w) {
			error_at(prm->sp, "%s is not supported by the IR yet", w);
			g->flags |= IRF_FAILED;
			return NULL;
		}
		if (ir_is_scalar(pt)) {
			ir_reg_new(ir, g, pt, prm->name);
		} else {
			g->byval[k] = 1;
			ir_reg_new(ir, g, ref_to(L, pt, IRS_RAM, 1), prm->name);
		}
		k++;
	}
	g->nparams = k;
	return g;
}

static struct ir_func *instance(struct lower *L, struct decl *fd, struct type **targs, uint32_t nt,
				const uint8_t *spaces, uint32_t ns, span at)
{
	return instance_k(L, fd, targs, nt, spaces, ns, NULL, 0, at);
}

/* ---- 5. statics and constants -------------------------------------------- */

static struct ir_static *find_glob(struct lower *L, const void *key)
{
	for (uint32_t i = 0; i < L->ngl; i++)
		if (L->gl[i].key == key)
			return L->gl[i].s;
	return NULL;
}

static void add_glob(struct lower *L, const void *key, struct ir_static *s)
{
	L->gl = grow(&L->ir->a, L->gl, L->ngl, &L->capgl, sizeof *L->gl);
	L->gl[L->ngl].key = key;
	L->gl[L->ngl].s = s;
	L->ngl++;
}

static const char *glob_name(struct lower *L, struct decl *d)
{
	if (d->mod && strcmp(d->mod->name, "main"))
		return aprintf(L, "%s.%s", d->mod->name, d->name);
	return d->name;
}

static struct cval *cv(struct lower *L, int kind, struct type *t)
{
	struct cval *v = arena_alloc(&L->ir->a, sizeof *v);
	v->kind = (uint8_t)kind;
	v->ty = t;
	return v;
}

static struct cval *cv_agg(struct lower *L, int kind, struct type *t, uint32_t n)
{
	struct cval *v = cv(L, kind, t);
	v->u.agg.n = v->u.agg.cap = n;
	v->u.agg.e = arena_alloc(&L->ir->a, (n ? n : 1) * sizeof *v->u.agg.e);
	return v;
}

static struct cval *text_cval(struct lower *L, struct node *x, uint32_t *len)
{
	const struct source_file *f = diag_file(x->sp.file);
	uint32_t cap = x->sp.end - x->sp.start + 1;
	uint8_t *buf = arena_alloc(&L->ir->a, cap);
	(void)f;
	uint32_t n = lex_unescape(x->sp, buf, cap);
	struct cval *v = cv_agg(L, CV_ARRAY, t_array(t_u8, ARR_FIXED, n, NULL), n);
	v->flags = CVF_TEXT;
	for (uint32_t i = 0; i < n; i++) {
		v->u.agg.e[i].kind = CV_INT;
		v->u.agg.e[i].ty = t_u8;
		v->u.agg.e[i].u.i = buf[i];
	}
	*len = n;
	return v;
}

/* A literal has one backing static across all instantiations of its
 * source node. Distinct globals would prevent otherwise identical
 * instances from merging, including their nested async machines. */
static struct ir_static *string_static(struct lower *L, struct node *x, uint32_t *len)
{
	struct ir_static *old = find_glob(L, x);
	if (old) {
		*len = old->init->u.agg.n;
		return old;
	}
	struct cval *v = text_cval(L, x, len);
	struct ir_static *s = ir_static_new(L->ir, aprintf(L, "str.%u", L->ir->nstrings++),
					    v->ty, IRS_FLASH);
	s->init = v;
	s->sp = x->sp;
	add_glob(L, x, s);
	return s;
}

static void ref_statics(struct lower *L, struct ir_static *s, struct cval *v, struct type *t,
			int depth);

/* An aggregate constant (or a scalar one whose address is taken) as a
 * flash static named after it, once. */
static struct ir_static *const_static(struct lower *L, struct decl *d, span at)
{
	struct ir_static *s = find_glob(L, d);
	if (s)
		return s;
	if (!d->val)
		unsupported(L, at, "constant '%s' without a compile-time value", d->name);
	/* A [T] constant has the length of its value: `const PAGE: [u8] =
	 * comptime io.read_bytes("index.html")` is a [u8; N] in flash, N the
	 * file's bytes (docs/comptime.md §4), as a [T] local is its literal's. */
	struct type *t = d->ty;
	if (t && t->kind == TY_ARRAY && t->sub == ARR_FROZEN && !t->node && !t->decl &&
	    d->val->kind == CV_ARRAY)
		t = t_array(t->a, ARR_FIXED, d->val->u.agg.n, NULL);
	need_type(L, t, at);
	s = ir_static_new(L->ir, glob_name(L, d), t, IRS_FLASH);
	s->decl = d;
	s->init = d->val;
	s->sp = d->sp;
	add_glob(L, d, s);
	ref_statics(L, s, s->init, t, 0);
	return s;
}

static int variant_index(struct node *e, const char *name)
{
	for (uint32_t i = 0; e && i < e->n; i++)
		if (e->list[i]->name == name)
			return (int)i;
	return -1;
}

/* The enum declaration a MEMBER names a variant of (E.V), or NULL. */
static struct decl *variant_enum(struct node *callee)
{
	if (!callee || callee->kind != N_MEMBER || callee->decl)
		return NULL;
	struct decl *d = callee->a->kind == N_IDENT || callee->a->kind == N_MEMBER
		? real(callee->a->decl) : NULL;
	return d && d->kind == DK_ENUM ? d : NULL;
}

static int is_builtin(struct node *x, const char *name)
{
	struct decl *d = x && (x->kind == N_IDENT || x->kind == N_MEMBER) ? real(x->decl) : NULL;
	return d && d->kind == DK_BUILTIN && !strcmp(d->name, name);
}

static int field_index(struct node *s, const char *name)
{
	for (uint32_t i = 0, k = 0; s && i < s->n; i++) {
		if (s->kind == N_STRUCT && s->list[i]->kind != N_FIELD)
			continue;
		if (s->list[i]->name == name)
			return (int)k;
		k++;
	}
	return -1;
}

/* An immediate of a big-endian type (u16be ...) holds the value as the
 * type's registers do: its bytes in memory order, so the bytes reversed
 * from the value's (docs/ir.md §2, cast). be_swap turns a value into
 * that, and back. */
static int is_be_type(const struct type *t)
{
	size_t n;
	return t && t->kind == TY_INT && (t->flags & INT_ENDIAN) && t->name &&
	       (n = strlen(t->name)) >= 2 && !strcmp(t->name + n - 2, "be");
}

static int64_t be_swap(const struct type *t, int64_t v)
{
	if (!is_be_type(t))
		return v;
	uint64_t u = (uint64_t)v, r = 0;
	for (uint32_t k = 0; k < t->bits / 8; k++)
		r = r << 8 | ((u >> (8 * k)) & 0xff);
	if ((t->flags & INT_SIGNED) && t->bits < 64 && ((r >> (t->bits - 1)) & 1))
		return (int64_t)(r - (UINT64_C(1) << t->bits));  /* as fits() reads a signed type */
	return (int64_t)r;
}

/* An integer as the raw bits of the fixed-point type t (q<I,F>: v << F). */
static int64_t fixed_raw(const struct type *t, int64_t v)
{
	return (int64_t)((uint64_t)v << t->len);
}

/* A decimal literal as the raw bits of the fixed-point type t, rounded to
 * the nearest step (half away from zero). */
static int64_t decimal_raw(struct node *x, const struct type *t)
{
	const struct source_file *f = diag_file(x->sp.file);
	const char *s = f->text + x->sp.start, *e = f->text + x->sp.end;
	int64_t ip = 0, fp = 0, fd = 1;
	int frac = 0;
	for (; s < e; s++) {
		if (*s == '_')
			continue;
		if (*s == '.') {
			frac = 1;
			continue;
		}
		if (*s < '0' || *s > '9' || fd > INT64_C(100000000000))
			break;
		if (frac) {
			fp = fp * 10 + (*s - '0');
			fd *= 10;
		} else {
			ip = ip * 10 + (*s - '0');
		}
	}
	int64_t one = INT64_C(1) << t->len;
	return ip * one + (fp * one * 2 + fd) / (2 * fd);
}

/* A decimal as the nearest f32 (docs/ir.md §2.6), its digits without
 * the separators. */
static int64_t decimal_f32(struct node *x)
{
	const struct source_file *f = diag_file(x->sp.file);
	char t[80];
	size_t n = 0;
	for (const char *s = f->text + x->sp.start, *e = f->text + x->sp.end;
	     s < e && n + 1 < sizeof t; s++)
		if (*s != '_')
			t[n++] = *s;
	t[n] = 0;
	return f32_bits(strtof(t, NULL));
}

/* A decimal as the nearest f64, its digits without underscores. */
static int64_t decimal_f64(struct node *x)
{
	const struct source_file *f = diag_file(x->sp.file);
	char t[80];
	size_t n = 0;
	for (const char *s = f->text + x->sp.start, *e = f->text + x->sp.end;
	     s < e && n + 1 < sizeof t; s++)
		if (*s != '_')
			t[n++] = *s;
	t[n] = 0;
	return f64_bits(strtod(t, NULL));
}

/* An f64 constant as an integer of type t: toward zero, saturating at t's
 * bounds, NaN 0. */
static int64_t f64_to_int(int64_t bits, const struct type *t)
{
	double x = f64_of(bits);
	unsigned w = t->bits ? t->bits : TARGET_USIZE_BITS;   /* usize, isize: the address width */
	if (x != x)
		return 0;
	if (w == 64) {
		if (t->flags & INT_SIGNED) {
			if (x <= -9223372036854775808.0)
				return INT64_MIN;
			if (x >= 9223372036854775808.0)
				return INT64_MAX;
			return (int64_t)x;
		}
		if (x <= 0.0)
			return 0;
		if (x >= 18446744073709551616.0)
			return (int64_t)UINT64_MAX;
		return (int64_t)(uint64_t)x;
	}
	double p = (double)(INT64_C(1) << (w - 1));
	double lo = t->flags & INT_SIGNED ? -p : 0, hi = t->flags & INT_SIGNED ? p - 1 : 2 * p - 1;
	return (int64_t)(x <= lo ? lo : x >= hi ? hi : x);
}

/* An f32 constant as an integer of type t (docs/ir.md §2.6): as the f64 of
 * the same value (which holds every f32 exactly) converts, so that a 64-bit
 * t saturates at its own bounds rather than at bounds worked out with a
 * shift of 63 bits. */
static int64_t f32_to_int(int64_t bits, const struct type *t)
{
	return f64_to_int(f64_bits((double)f32_of(bits)), t);
}

static int literal_int(struct node *x, int64_t *v)
{
	uint64_t u;
	x = unparen(x);
	if (!x)
		return 0;
	if (x->kind == N_INT && int_literal(x, &u) == 0) {
		*v = (int64_t)u;
		return 1;
	}
	if (x->kind == N_BYTE) {
		uint8_t b[4];
		*v = lex_unescape(x->sp, b, 4) ? b[0] : 0;
		return 1;
	}
	if (x->kind == N_UNARY && x->op == TOK_MINUS && literal_int(x->a, v)) {
		*v = -*v;
		return 1;
	}
	if (x->kind == N_UNARY && x->op == TOK_KW_COMPTIME && x->val &&
	    (x->val->kind == CV_INT || x->val->kind == CV_BOOL)) {
		*v = x->val->u.i;
		return 1;
	}
	struct decl *d = (x->kind == N_IDENT || x->kind == N_MEMBER) ? real(x->decl) : NULL;
	if (d && d->kind == DK_CONST && d->val && d->val->kind == CV_INT) {
		*v = d->val->u.i;
		return 1;
	}
	int64_t a, b;
	if (x->kind == N_BINARY && literal_int(x->a, &a) && literal_int(x->b, &b)) {
		switch (x->op) {
		case TOK_PLUS: case TOK_PLUS_WRAP: *v = (int64_t)((uint64_t)a + (uint64_t)b); return 1;
		case TOK_MINUS: case TOK_MINUS_WRAP: *v = (int64_t)((uint64_t)a - (uint64_t)b); return 1;
		case TOK_STAR: case TOK_STAR_WRAP: *v = (int64_t)((uint64_t)a * (uint64_t)b); return 1;
		case TOK_SLASH: if (!b) return 0; *v = a / b; return 1;
		case TOK_PERCENT: if (!b) return 0; *v = a % b; return 1;
		case TOK_AMP: *v = a & b; return 1;
		case TOK_PIPE: *v = a | b; return 1;
		case TOK_CARET: *v = a ^ b; return 1;
		case TOK_SHL: if (b < 0 || b > 62) return 0; *v = (int64_t)((uint64_t)a << b); return 1;
		case TOK_SHR: if (b < 0 || b > 62) return 0; *v = a >> b; return 1;
		default: return 0;
		}
	}
	return 0;
}

/* The initial value of a static (§3). */
static struct cval *fold(struct lower *L, struct node *x, struct type *t)
{
	x = unparen(x);
	int64_t iv;
	if (x->val)   /* computed by the comptime pass (static_sites) */
		return x->val;
	switch (x->kind) {
	case N_UNDEFINED:
		return NULL;
	case N_BOOL: {
		struct cval *v = cv(L, CV_BOOL, t_bool);
		v->u.i = x->op == TOK_KW_TRUE;
		return v;
	}
	case N_STRING: case N_BYTES: {
		uint32_t n;
		if (t->kind == TY_ARRAY && t->a == t_u8)
			return text_cval(L, x, &n);
		/* a reference to its bytes (static NAMES: [&[u8]; 3] = ["a", ...]):
		 * ref_statics puts them in a flash static of their own */
		if (t->kind == TY_REF && !t->b && t->a->kind == TY_ARRAY && t->a->a == t_u8 &&
		    t->a->sub != ARR_CAP) {
			struct cval *r = cv(L, CV_REF, t);
			r->u.ref = text_cval(L, x, &n);
			return r;
		}
		break;
	}
	case N_ARRAY: case N_ARRAY_REPEAT: {
		if (t->kind != TY_ARRAY)
			break;
		int64_t count = (int64_t)x->n;
		if (x->kind == N_ARRAY_REPEAT && !literal_int(x->b, &count))
			break;
		struct cval *v = cv_agg(L, CV_ARRAY, t, (uint32_t)count);
		for (uint32_t i = 0; i < (uint32_t)count; i++) {
			struct cval *e = fold(L, x->kind == N_ARRAY ? x->list[i] : x->a, t->a);
			if (e)
				v->u.agg.e[i] = *e;
			else
				v->u.agg.e[i].kind = CV_INT, v->u.agg.e[i].ty = t->a;
		}
		return v;
	}
	case N_TUPLE: {
		if (t->kind != TY_TUPLE || t->n != x->n)
			break;
		struct cval *v = cv_agg(L, CV_TUPLE, t, x->n);
		for (uint32_t i = 0; i < x->n; i++) {
			struct cval *e = fold(L, x->list[i], t->list[i]);
			if (!e)
				break;
			v->u.agg.e[i] = *e;
		}
		return v;
	}
	case N_STRUCT_LIT: {
		if (t->kind != TY_STRUCT || variant_enum(x->a))
			break;
		struct node *s = struct_node(t);
		uint32_t nf = 0;
		for (uint32_t i = 0; i < s->n; i++)
			nf += s->list[i]->kind == N_FIELD;
		struct cval *v = cv_agg(L, CV_STRUCT, t, nf);
		for (uint32_t i = 0, k = 0; i < s->n; i++) {
			struct node *f = s->list[i];
			if (f->kind != N_FIELD)
				continue;
			struct node *init = NULL;
			for (uint32_t j = 0; j < x->n; j++)
				if (x->list[j]->name == f->name)
					init = x->list[j]->a;
			struct type *ftp = field_type(t, f);
			struct cval *e = init ? fold(L, init, ftp) : cv(L, CV_OPTION, ftp);
			if (e)
				v->u.agg.e[k] = *e;
			k++;
		}
		return v;
	}
	case N_IDENT: case N_MEMBER: {
		struct decl *d = real(x->decl);
		if (d && d->kind == DK_CONST && d->val)
			return d->val;
		if (is_builtin(x, "None"))
			return cv(L, CV_OPTION, t);
		struct decl *ed = variant_enum(x);
		if (ed) {
			struct cval *v = cv_agg(L, CV_ENUM, t, 0);
			v->tag = (uint32_t)variant_index(ed->node, x->name);
			return v;
		}
		break;
	}
	case N_CALL: {
		struct node *c = x->a;
		if (is_builtin(c, "Some") || is_builtin(c, "Ok") || is_builtin(c, "Err")) {
			int some = is_builtin(c, "Some"), err = is_builtin(c, "Err");
			struct type *in = some ? t->a : err ? t->b : t->a;
			struct cval *v = cv_agg(L, some ? CV_OPTION : CV_RESULT, t, 1);
			v->tag = some ? 1 : err ? 1 : 0;
			struct cval *e = x->n == 1 ? fold(L, x->list[0], in) : NULL;
			if (!e)
				break;
			v->u.agg.e[0] = *e;
			return v;
		}
		struct decl *ed = variant_enum(c);
		if (ed) {
			struct cval *v = cv_agg(L, CV_ENUM, t, x->n);
			int k = variant_index(ed->node, c->name);
			v->tag = (uint32_t)k;
			for (uint32_t i = 0; i < x->n; i++) {
				struct cval *e = fold(L, x->list[i],
						      field_type(t, ed->node->list[k]->list[i]));
				if (!e)
					return NULL;
				v->u.agg.e[i] = *e;
			}
			return v;
		}
		if (c->kind == N_MEMBER && !c->decl && c->a->decl && is_pool(t) &&
		    !strcmp(real(c->a->decl)->name, "Pool") && !strcmp(c->name, "new") && x->n == 0)
			return NULL;  /* zero-filled: length 0 */
		if (c->kind == N_MEMBER && !c->decl && c->a->decl && (sync_type(t) || empty_type(t)) &&
		    !strcmp(c->name, "new") && x->n == 0)
			return NULL;  /* a sync primitive's zero value (docs/exec.md §14.7), an
				       * empty container (docs/collections.md §2) */
		if (c->kind == N_MEMBER && !c->decl && c->a->decl &&
		    (!strcmp(real(c->a->decl)->name, "Atomic") ||
		     !strcmp(real(c->a->decl)->name, "Critical")) && !strcmp(c->name, "new") &&
		    x->n == 1 && t->kind == TY_OPAQUE && t->n)
			return fold(L, x->list[0], t->list[0]);
		break;
	}
	case N_UNARY:
		if (x->op == TOK_KW_COMPTIME && x->val)
			return x->val;
		/* &[2, 3, 5]: a reference to a constant value (ref_statics puts
		 * it in a flash static of its own) */
		if (x->op == TOK_AMP && t->kind == TY_REF && !t->b) {
			struct cval *e = fold(L, x->a, t->a);
			if (!e)
				break;
			struct cval *r = cv(L, CV_REF, t);
			r->u.ref = e;
			return r;
		}
		if (x->op == TOK_MINUS && t->kind == TY_FLOAT) {
			struct cval *v = fold(L, x->a, t);
			if (v && v->kind == CV_FLOAT) {
				uint64_t sign = t->bits == 64 ? UINT64_C(1) << 63 : UINT64_C(1) << 31;
				v->u.i = (int64_t)((uint64_t)v->u.i ^ sign);
				return v;
			}
			break;
		}
		/* fall through */
	case N_INT: case N_BYTE: case N_BINARY:
		if (literal_int(x, &iv) && (t->kind == TY_INT || t->kind == TY_BITS)) {
			struct cval *v = cv(L, CV_INT, norm(t));
			v->u.i = t->kind == TY_INT && (t->flags & INT_FIXED) ? fixed_raw(t, iv) : iv;
			return v;
		}
		break;
	case N_DECIMAL:
		if (t->kind == TY_INT && (t->flags & INT_FIXED)) {
			struct cval *v = cv(L, CV_INT, t);
			v->u.i = decimal_raw(x, t);
			return v;
		}
		if (t->kind == TY_FLOAT && t->bits == 32 && fpu32(L)) {  /* its bits */
			struct cval *v = cv(L, CV_FLOAT, t);
			v->u.i = decimal_f32(x);
			return v;
		}
		if (t->kind == TY_FLOAT && t->bits == 64 && fpu64(L)) {
			struct cval *v = cv(L, CV_FLOAT, t);
			v->u.i = decimal_f64(x);
			return v;
		}
		break;
	case N_CAST:
		if (literal_int(x->a, &iv) && t->kind == TY_INT) {
			struct cval *v = cv(L, CV_INT, t);
			v->u.i = t->bits < 64 ? (int64_t)((uint64_t)iv & ((UINT64_C(1) << t->bits) - 1))
					      : iv;
			return v;
		}
		if (literal_int(x->a, &iv) && t->kind == TY_FLOAT &&
		    ((t->bits == 32 && fpu32(L)) || (t->bits == 64 && fpu64(L)))) {
			struct cval *v = cv(L, CV_FLOAT, t);
			v->u.i = t->bits == 64 ? f64_bits((double)iv) : f32_bits((float)iv);
			return v;
		}
		break;
	default:
		break;
	}
	error_at(x->sp, "a static's first value is known at compile time, and this is not: a static "
		 "cannot start as another static, or as a reference to one; set it at the start of main");
	stop(L);
	return NULL;
}

/* What the references in s's initial value v (of type t) refer to, each
 * in a flash static of its own, recorded in s->refs (ir_ref) for the
 * backend, which writes their addresses there: a static or a constant
 * table of strings or slices. A reference to an array of no fixed length
 * ([T]) is to an array of the length its value has. Depth bounds the
 * walk as it bounds the value. */
static void ref_statics(struct lower *L, struct ir_static *s, struct cval *v, struct type *t,
			int depth)
{
	struct type *ft[256];
	uint32_t offs[256];
	if (!v || !t || depth > 64)
		return;
	struct cval *tg = v;
	while (tg && tg->kind == CV_REF)
		tg = tg->u.ref;
	if (!tg)
		return;
	switch (t->kind) {
	case TY_REF: {
		if (t->b || ir_ref_static(s, tg))
			return;
		struct type *at = t->a;
		if (at->kind == TY_ARRAY && at->sub == ARR_FROZEN) {
			if (tg->kind != CV_ARRAY)
				return;
			at = t_array(at->a, ARR_FIXED, tg->u.agg.n, NULL);
		}
		need_type(L, at, s->sp);
		struct ir_static *r = ir_static_new(L->ir, aprintf(L, "ref.%u", L->ir->nstrings++), at,
						    IRS_FLASH);
		r->init = tg;
		r->sp = s->sp;
		struct ir_ref *nr = arena_alloc(&L->ir->a, (s->nrefs + 1) * sizeof *nr);
		if (s->nrefs)
			memcpy(nr, s->refs, s->nrefs * sizeof *nr);
		nr[s->nrefs].target = tg;
		nr[s->nrefs].s = r;
		s->refs = nr;
		s->nrefs++;
		ref_statics(L, r, tg, at, depth + 1);
		return;
	}
	case TY_ARRAY:
		if (tg->kind == CV_ARRAY)
			for (uint32_t i = 0; i < tg->u.agg.n; i++)
				ref_statics(L, s, &tg->u.agg.e[i], t->a, depth + 1);
		return;
	case TY_TUPLE: case TY_STRUCT: {
		if ((tg->kind != CV_TUPLE && tg->kind != CV_STRUCT) || type_layout(t) != 0)
			return;
		uint32_t n = type_fields(t, ft, offs, 256);
		for (uint32_t i = 0; i < n && i < tg->u.agg.n; i++)
			ref_statics(L, s, &tg->u.agg.e[i], ft[i], depth + 1);
		return;
	}
	case TY_ENUM: {
		int64_t tag;
		uint32_t ts, po;
		if (tg->kind != CV_ENUM || type_layout(t) != 0)
			return;
		uint32_t n = type_variant(t, tg->tag, &tag, &ts, &po, ft, offs, 256);
		for (uint32_t i = 0; i < n && i < tg->u.agg.n; i++)
			ref_statics(L, s, &tg->u.agg.e[i], ft[i], depth + 1);
		return;
	}
	case TY_OPTION: case TY_RESULT:
		if ((tg->kind == CV_OPTION || tg->kind == CV_RESULT) && tg->u.agg.n)
			ref_statics(L, s, &tg->u.agg.e[0],
				    t->kind == TY_OPTION || tg->tag == 0 ? t->a : t->b, depth + 1);
		return;
	case TY_OPAQUE:
		if (t->n)
			ref_statics(L, s, tg, t->list[0], depth + 1);
		return;
	default:
		return;
	}
}

static struct ir_static *static_of(struct lower *L, struct decl *d)
{
	struct ir_static *s = find_glob(L, d);
	if (s)
		return s;
	struct node *x = d->node;
	need_type(L, d->ty, d->sp);
	int space = x && x->d ? ir_space_of(x->d->name) : IRS_RAM;
	s = ir_static_new(L->ir, glob_name(L, d), d->ty, space ? space : IRS_RAM);
	s->decl = d;
	s->var = d->mut != 0 || sync_type(d->ty);   /* a primitive changes (docs/exec.md §14.7) */
	s->shared = x && (x->flags & NF_SHARED);
	s->region = (uint8_t)power_static_region(L->p, d);   /* docs/power.md §4 */
	s->sp = d->sp;
	add_glob(L, d, s);
	if (x && x->c && !is_seq(d->ty))  /* a sequential one starts empty: zeros */
		s->init = fold(L, x->c, d->ty);
	ref_statics(L, s, s->init, d->ty, 0);
	return s;
}

static uint32_t global(struct lower *L, struct ir_static *s, span sp)
{
	struct ir_insn in = mk(IR_GLOBAL, sp);
	int atomic = s->ty->kind == TY_OPAQUE && s->ty->n;
	in.dst = new_reg(L, ref_to(L, s->ty, s->space, s->var || atomic), NULL);
	in.glob = s;
	emit(L, &in);
	return in.dst;
}

/* ---- memory builders ----------------------------------------------------- */

static uint32_t field_addr(struct lower *L, uint32_t base, uint32_t k, const char *name,
			   struct type *ft, span sp)
{
	struct type *bt = rty(L, base);
	struct ir_opnd o = OR(base);
	struct ir_insn in = mk(IR_FIELD, sp);
	/* a sync primitive's fields are written through any reference (docs/exec.md §14.7) */
	int mut = (bt->sub & REF_MUT) || (bt->kind == TY_REF && sync_type(bt->a));
	in.dst = new_reg(L, ref_to(L, ir_gview(ft), rsp(bt), mut), NULL);
	in.a = &o;
	in.n = 1;
	in.k = k;
	in.name = name;
	emit(L, &in);
	return in.dst;
}

static uint32_t elem_addr(struct lower *L, uint32_t base, struct val i, span sp)
{
	struct type *bt = rty(L, base);
	struct ir_opnd o[2] = {OR(base), opnd(i)};
	struct ir_insn in = mk(IR_ELEM, sp);
	in.dst = new_reg(L, ref_to(L, bt->a->a, rsp(bt), bt->sub & REF_MUT), NULL);
	in.a = o;
	in.n = 2;
	emit(L, &in);
	return in.dst;
}

/* The tag of variant k of the enum, Option or Result t. */
static int64_t tag_of(struct type *t, uint32_t k)
{
	if (t->kind != TY_ENUM)
		return k;
	struct type *ft[256];
	uint32_t offs[256], tsz, poff;
	int64_t tag = k;
	if (type_layout(t) == 0)
		type_variant(t, k, &tag, &tsz, &poff, ft, offs, 256);
	return tag;
}

static struct type *tag_type(struct lower *L, struct type *t)
{
	if (t->kind != TY_ENUM)
		return t_u8;
	struct type *ft[256];
	uint32_t offs[256], tsz = 1, poff;
	int64_t tag;
	if (type_layout(t) == 0)
		type_variant(t, 0, &tag, &tsz, &poff, ft, offs, 256);
	return tsz == 2 ? ity(L, "u16") : t_u8;
}

static const char *variant_name(struct type *t, uint32_t k)
{
	if (t->kind == TY_OPTION)
		return k ? "Some" : "None";
	if (t->kind == TY_RESULT)
		return k ? "Err" : "Ok";
	struct node *e = struct_node(t);
	return e && k < e->n ? e->list[k]->name : "?";
}

static struct type *payload_type(struct type *t, uint32_t var, uint32_t k)
{
	if (t->kind == TY_OPTION)
		return t->a;
	if (t->kind == TY_RESULT)
		return var ? t->b : t->a;
	struct node *e = struct_node(t);
	return field_type(t, e->list[var]->list[k]);
}

static uint32_t payload_addr(struct lower *L, uint32_t base, uint32_t var, uint32_t k, span sp)
{
	struct type *bt = rty(L, base), *t = bt->a;
	struct ir_opnd o = OR(base);
	struct ir_insn in = mk(IR_PAYLOAD, sp);
	in.dst = new_reg(L, ref_to(L, payload_type(t, var, k), rsp(bt), bt->sub & REF_MUT), NULL);
	in.a = &o;
	in.n = 1;
	in.k = var;
	in.j = k;
	in.name = variant_name(t, var);
	emit(L, &in);
	return in.dst;
}

static uint32_t load(struct lower *L, uint32_t addr, span sp)
{
	struct type *at = rty(L, addr);
	struct type *t = norm(at->a);
	if (is_ref(t) && !t->name)
		t = concrete(L, t, NULL);
	struct ir_opnd o = OR(addr);
	struct ir_insn in = mk(IR_LOAD, sp);
	in.space = (uint8_t)rsp(at);
	in.dst = new_reg(L, t, NULL);
	in.a = &o;
	in.n = 1;
	emit(L, &in);
	return in.dst;
}

/* Is f a function of the standard library? */
static int std_func(const struct ir_func *f)
{
	return f->decl && f->decl->mod && f->decl->mod->std;
}

/* A reference of space vs stored where the type names no space, on a part
 * where that space is not RAM's (docs/targets.md). Inside the standard
 * library (str.lines(s) keeping s in its Split) the error is at the
 * program's call that passed the literal, the library's line a note. */
static void unstorable_ref(struct lower *L, span sp, int vs)
{
	const char *space = ir_space_name(vs);
	const struct ir_func *f = L->f, *callee = NULL;
	for (uint32_t d = 0; f && std_func(f) && f->inst_from && d < IR_MAX_FUNCS; d++) {
		callee = f;
		f = f->inst_from;
	}
	if (!callee || !f || std_func(f)) {
		unsupported(L, sp, "storing a %s reference where the type names no space (write the "
			    "space in the type)", space);
		return;
	}
	const struct module *m = callee->decl->mod;
	error_at(callee->inst_at, "%s.%s keeps a reference to this %s data, which this part does "
		 "not read with RAM's loads: copy it into an array first (let a: [u8; N] = \"...\")",
		 m->name, callee->decl->name, space);
	note_at(sp, "the reference is kept here");
	stop(L);
}

static void store(struct lower *L, uint32_t addr, struct val v, span sp)
{
	struct type *at = rty(L, addr);
	/* A reference stored where the type names no space is a ram one
	 * (§1): anything else would be read back with the wrong load, unless
	 * the part reads flash with RAM's loads (a string literal kept in a
	 * Split on a host or a Cortex-M part). */
	int vs = v.kind == V_REG ? rsp(rty(L, v.reg)) : IRS_RAM;
	if (is_ref(at->a) && !at->a->name && vs != IRS_RAM &&
	    !(vs == IRS_FLASH && !(at->a->sub & REF_MUT) && ir_flash_is_ram(L->p)))
		unstorable_ref(L, sp, vs);
	struct ir_opnd o[2] = {OR(addr), opnd(v)};
	struct ir_insn in = mk(IR_STORE, sp);
	in.space = (uint8_t)rsp(at);
	in.a = o;
	in.n = 2;
	emit(L, &in);
}

static void mcopy(struct lower *L, uint32_t dst, uint32_t src, struct type *t, span sp)
{
	struct ir_opnd o[2] = {OR(dst), OR(src)};
	struct ir_insn in = mk(IR_MEMCPY, sp);
	in.space = (uint8_t)rsp(rty(L, src));
	in.ty = t;
	in.a = o;
	in.n = 2;
	emit(L, &in);
}

static uint32_t glink_tag(struct lower *L, uint32_t addr, span sp);

static uint32_t get_tag(struct lower *L, uint32_t addr, span sp)
{
	struct type *at = rty(L, addr);
	if (at->a->kind == TY_OPTION && at->a->a->kind == TY_REF && (at->a->a->flags & REF_GEN))
		return glink_tag(L, addr, sp);  /* docs/bytes.md §5.2 */
	struct ir_opnd o = OR(addr);
	struct ir_insn in = mk(IR_GET_TAG, sp);
	in.space = (uint8_t)rsp(at);
	in.dst = new_reg(L, tag_type(L, at->a), NULL);
	in.a = &o;
	in.n = 1;
	emit(L, &in);
	return in.dst;
}

static void set_tag(struct lower *L, uint32_t addr, uint32_t var, span sp)
{
	struct ir_opnd o = OR(addr);
	struct ir_insn in = mk(IR_SET_TAG, sp);
	in.a = &o;
	in.n = 1;
	in.k = (uint32_t)tag_of(rty(L, addr)->a, var);
	emit(L, &in);
}

/* Does the value at addr have variant var? A bool register. */
static struct val is_variant(struct lower *L, uint32_t addr, uint32_t var, span sp)
{
	uint32_t t = get_tag(L, addr, sp);
	return vreg(op2(L, IR_EQ, t_bool, vreg(t, rty(L, t)), vimm(tag_of(rty(L, addr)->a, var),
							     rty(L, t)), sp), t_bool);
}

static struct val len_of(struct lower *L, uint32_t addr, span sp)
{
	struct type *at = rty(L, addr)->a;
	if (at->sub == ARR_FIXED)
		return vimm(at->len, t_usize);
	struct ir_opnd o = OR(addr);
	struct ir_insn in = mk(IR_LEN, sp);
	in.dst = new_reg(L, t_usize, NULL);
	in.a = &o;
	in.n = 1;
	emit(L, &in);
	return vreg(in.dst, t_usize);
}

static void set_len(struct lower *L, uint32_t addr, struct val n, span sp)
{
	struct ir_opnd o[2] = {OR(addr), opnd(n)};
	struct ir_insn in = mk(IR_SET_LEN, sp);
	in.a = o;
	in.n = 2;
	emit(L, &in);
}

static uint32_t mkslice(struct lower *L, uint32_t addr, struct val lo, struct val hi, span sp)
{
	struct type *at = rty(L, addr);
	struct ir_opnd o[3] = {OR(addr), opnd(lo), opnd(hi)};
	struct ir_insn in = mk(IR_MKSLICE, sp);
	in.dst = new_reg(L, ref_to(L, t_array(at->a->a, ARR_FROZEN, 0, NULL), rsp(at),
				   at->sub & REF_MUT), NULL);
	in.a = o;
	in.n = 3;
	emit(L, &in);
	return in.dst;
}

static uint32_t intrinsic(struct lower *L, int id, const char *suffix, struct type *t,
			  struct ir_opnd *a, uint32_t n, uint32_t sret, span sp)
{
	struct ir_insn in = mk(IR_INTRINSIC, sp);
	in.aux = (uint8_t)id;
	in.name = suffix;
	in.dst = t ? new_reg(L, t, NULL) : IR_NONE;
	in.sret = sret;
	in.a = a;
	in.n = n;
	emit(L, &in);
	return in.dst;
}

/* Does the target have exclusive loads and stores (ARMv7-M's and ARMv8-M
 * Main's LDREX and STREX)? Its Atomic add, sub and swap of up to a word
 * are then a loop of them (docs/ir.md §2.4), not a critical section. */
static int exclusives(struct lower *L)
{
	const struct manifest *m = L->p->manifest;
	return m && manifest_arm_mainline(m->arch);
}

/* ---- 6. values ----------------------------------------------------------- */

static struct val ex(struct lower *L, struct node *x, struct dest *d);
static void into(struct lower *L, struct node *x, uint32_t addr, struct type *t);

static int fits(const struct type *t, int64_t v)
{
	t = norm((struct type *)t);
	if (t && t->kind == TY_UNITQ && type_layout((struct type *)t) == 0 && t->size < 8)
		return v >= 0 && (uint64_t)v < (UINT64_C(1) << (t->size * 8));
	if (!t || t->kind != TY_INT || t->bits == 0 || t->bits >= 64)
		return 1;
	if (t->flags & INT_SIGNED) {
		int64_t lo = -(INT64_C(1) << (t->bits - 1)), hi = (INT64_C(1) << (t->bits - 1)) - 1;
		return v >= lo && v <= hi;
	}
	return v >= 0 && (uint64_t)v <= (UINT64_C(1) << t->bits) - 1;
}

/* ---- Pool(T, N) (docs/bytes.md §5.1) --------------------------------------
 * The N slots, then the length (1 byte up to 255 slots, else 2); slots
 * are numbered from 1, and a pool link holds the number. */

static struct type *pool_len_type(struct lower *L, struct type *pt)
{
	return pool_len_size(pt) == 1 ? t_u8 : ity(L, "u16");
}

/* The address of the length of the pool at p. */
static uint32_t pool_len_addr(struct lower *L, uint32_t p, span sp)
{
	struct type *at = rty(L, p), *pt = at->a, *us = t_usize;
	struct type *lt = pool_len_type(L, pt);
	struct val a = vreg(op1(L, IR_CAST, us, vreg(p, at), sp), us);
	struct val e = vreg(op2(L, IR_ADD, us, a, vimm(pt->size - pool_len_size(pt), us), sp), us);
	return op1(L, IR_CAST, ref_to(L, lt, rsp(at), at->sub & REF_MUT), e, sp);
}

static struct val pool_len(struct lower *L, uint32_t p, span sp)
{
	uint32_t n = load(L, pool_len_addr(L, p, sp), sp);
	return vreg(op1(L, IR_CAST, t_usize, vreg(n, rty(L, n)), sp), t_usize);
}

/* ---- Pool(T, N, gen) (docs/bytes.md §5.2) ---------------------------------
 * After the N slots, N generation bytes, one per slot, then the length. A
 * slot is live while its generation is odd. A link is a u16: the slot
 * number in its low byte, the generation in its high one. */

/* The address of generation byte i (a usize from 0, below N) of the
 * Pool(T, N, gen) at p. */
static uint32_t pool_gen_addr(struct lower *L, uint32_t p, struct val i, span sp)
{
	struct type *at = rty(L, p), *pt = at->a, *us = t_usize;
	uint32_t n = pt->list[1]->len;
	struct type *arr = t_array(t_u8, ARR_FIXED, n, NULL);
	struct val a = vreg(op1(L, IR_CAST, us, vreg(p, at), sp), us);
	struct val e = vreg(op2(L, IR_ADD, us, a, vimm(pt->list[0]->size * n, us), sp), us);
	uint32_t g = op1(L, IR_CAST, ref_to(L, arr, rsp(at), at->sub & REF_MUT), e, sp);
	return elem_addr(L, g, i, sp);
}

/* The generation a link of a Pool(T, N, gen) carries: its high byte. */
static struct val glink_gen(struct lower *L, struct val v, span sp)
{
	struct type *w = ity(L, "u16");
	struct val n = vreg(op1(L, IR_CAST, w, v, sp), w);
	n = vreg(op2(L, IR_SHR, w, n, vimm(8, w), sp), w);
	return vreg(op1(L, IR_CAST, t_u8, n, sp), t_u8);
}

/* Goes on when generation byte i of the pool at p is g, or with no g
 * when it is odd (a live slot); else traps (stale). */
static void pool_need_gen(struct lower *L, uint32_t p, struct val i, struct val *g, span sp)
{
	struct val cur = vreg(load(L, pool_gen_addr(L, p, i, sp), sp), t_u8);
	struct val ok = g ? vreg(op2(L, IR_EQ, t_bool, cur, *g, sp), t_bool)
		: vreg(op2(L, IR_NE, t_bool, vreg(op2(L, IR_AND, t_u8, cur, vimm(1, t_u8), sp), t_u8),
			   vimm(0, t_u8), sp), t_bool);
	uint32_t yes = new_block(L), no = new_block(L);
	cbr(L, ok, yes, no, sp);
	set_cur(L, no);
	trap(L, IRT_STALE, sp);
	set_cur(L, yes);
}

/* The address of slot k (1 ..= len, checked unless unchecked) of the pool
 * at p; k a usize. Checked, a slot of a Pool(T, N, gen) must also be live:
 * of generation g, the one of the link it was named by, or with no g, any
 * live one (§5.2). */
static uint32_t pool_slot_gen(struct lower *L, uint32_t p, struct val k, int checked,
			      struct val *g, span sp)
{
	struct type *at = rty(L, p), *pt = at->a, *us = t_usize;
	struct type *arr = t_array(pt->list[0], ARR_FIXED, pt->list[1]->len, NULL);
	struct val i = k.kind == V_IMM ? vimm(k.imm - 1, us)
		: vreg(op2(L, IR_SUB, us, k, vimm(1, us), sp), us);
	if (checked) {  /* k - 1 < len: slot 0 wraps to a huge index */
		struct val n = pool_len(L, p, sp);
		if (i.kind == V_IMM && i.imm < 0)
			i = vimm((int64_t)(uint16_t)i.imm, us);
		check(L, IR_CHECK_LT, IRT_BOUNDS, NULL, i, &n, sp);
		if (pool_gen(pt))
			pool_need_gen(L, p, i, g, sp);
	}
	uint32_t s = op1(L, IR_CAST, ref_to(L, arr, rsp(at), at->sub & REF_MUT), vreg(p, at), sp);
	return elem_addr(L, s, i, sp);
}

static uint32_t pool_slot(struct lower *L, uint32_t p, struct val k, int checked, span sp)
{
	return pool_slot_gen(L, p, k, checked, NULL, sp);
}

/* The slot number a pool link holds, as a usize (a generational link's
 * low byte). */
static struct val link_slot(struct lower *L, struct val v, span sp)
{
	struct type *lt = v.kind == V_REG ? rty(L, v.reg) : v.ty;
	if (v.kind == V_IMM)
		return vimm(v.imm, t_usize);
	struct val n = vreg(op1(L, IR_CAST, lt->b, v, sp), lt->b);
	if (lt->flags & REF_GEN)
		n = vreg(op1(L, IR_CAST, t_u8, n, sp), t_u8);
	return vreg(op1(L, IR_CAST, t_usize, n, sp), t_usize);
}

/* The address of the slot the pool link v (a register) names in the pool
 * at p, checked against its length and, for a generational link, its
 * generation. */
static uint32_t pool_at_link(struct lower *L, uint32_t p, struct val v, span sp)
{
	struct type *lt = rty(L, v.reg);
	if (!(lt->flags & REF_GEN))
		return pool_slot(L, p, link_slot(L, v, sp), 1, sp);
	struct val g = glink_gen(L, v, sp);
	return pool_slot_gen(L, p, link_slot(L, v, sp), 1, &g, sp);
}

/* The static pool a pool link's type names. */
static uint32_t link_pool(struct lower *L, struct type *lt, span sp)
{
	if (!lt->decl || lt->decl->kind != DK_STATIC)
		unsupported(L, sp, "a link into a pool that is not a static");
	return global(L, static_of(L, lt->decl), sp);
}

/* The address of the slot the pool link v (a register) names, in the
 * static pool its type names, checked against its length. */
static uint32_t pool_deref(struct lower *L, struct val v, span sp)
{
	return pool_at_link(L, link_pool(L, rty(L, v.reg), sp), v, sp);
}

/* The tag of the Option<link of a Pool(T, N, gen)> at addr: Some (1) while
 * the link is not null and its slot is live in the generation it carries,
 * else None (0): the ? form reads a stale link as None (§5.2). */
static uint32_t glink_tag(struct lower *L, uint32_t addr, span sp)
{
	struct type *lt = rty(L, addr)->a->a, *u16 = ity(L, "u16");
	struct val v = vreg(load(L, payload_addr(L, addr, 1, 0, sp), sp), lt);
	uint32_t tag = new_reg(L, t_u8, NULL);
	copy_to(L, tag, vimm(0, t_u8), sp);
	/* in bytes, as N <= 255: slot - 1 < len, which null (255) never is */
	struct val k = vreg(op1(L, IR_CAST, t_u8, vreg(op1(L, IR_CAST, u16, v, sp), u16), sp), t_u8);
	struct val i = vreg(op2(L, IR_SUB, t_u8, k, vimm(1, t_u8), sp), t_u8);
	uint32_t p = link_pool(L, lt, sp);
	struct val n = vreg(load(L, pool_len_addr(L, p, sp), sp), t_u8);
	uint32_t in = new_block(L), live = new_block(L), join = new_block(L);
	cbr(L, vreg(op2(L, IR_LT, t_bool, i, n, sp), t_bool), in, join, sp);
	set_cur(L, in);
	i = vreg(op1(L, IR_CAST, t_usize, i, sp), t_usize);
	struct val cur = vreg(load(L, pool_gen_addr(L, p, i, sp), sp), t_u8);
	cbr(L, vreg(op2(L, IR_EQ, t_bool, cur, glink_gen(L, v, sp), sp), t_bool), live, join, sp);
	set_cur(L, live);
	copy_to(L, tag, vimm(1, t_u8), sp);
	br(L, join, sp);
	set_cur(L, join);
	return tag;
}

static struct val deliver(struct lower *L, struct val v, struct dest *d, span sp);

/* push on the Pool(T, N, gen) at p: slot len + 1 while there is one, else
 * the first free slot (an even generation), else a trap (bounds); the
 * slot's generation goes up to the next odd number, v goes in, and the
 * link carries both (docs/bytes.md §5.2). */
static struct val pool_push_gen(struct lower *L, uint32_t p, struct val v, struct type *rt,
				struct dest *d, span sp)
{
	struct type *pt = rty(L, p)->a, *us = t_usize, *w = ity(L, "u16");
	uint32_t cap = pt->list[1]->len;
	uint32_t k = new_reg(L, us, NULL), i = new_reg(L, us, NULL);
	uint32_t app = new_block(L), full = new_block(L), head = new_block(L), body = new_block(L);
	uint32_t step = new_block(L), found = new_block(L), none = new_block(L), have = new_block(L);
	struct val n = pool_len(L, p, sp);
	cbr(L, vreg(op2(L, IR_LT, t_bool, n, vimm(cap, us), sp), t_bool), app, full, sp);
	set_cur(L, app);
	copy_to(L, k, vreg(op2(L, IR_ADD, us, n, vimm(1, us), sp), us), sp);
	uint32_t la = pool_len_addr(L, p, sp);
	uint32_t ku = op1(L, IR_CAST, t_u8, vreg(k, us), sp);
	store(L, la, vreg(ku, t_u8), sp);
	br(L, have, sp);
	set_cur(L, full);
	copy_to(L, i, vimm(0, us), sp);
	br(L, head, sp);
	set_cur(L, head);
	cbr(L, vreg(op2(L, IR_LT, t_bool, vreg(i, us), vimm(cap, us), sp), t_bool), body, none, sp);
	set_cur(L, body);
	struct val g = vreg(load(L, pool_gen_addr(L, p, vreg(i, us), sp), sp), t_u8);
	struct val odd = vreg(op2(L, IR_AND, t_u8, g, vimm(1, t_u8), sp), t_u8);
	cbr(L, vreg(op2(L, IR_EQ, t_bool, odd, vimm(0, t_u8), sp), t_bool), found, step, sp);
	set_cur(L, step);
	copy_to(L, i, vreg(op2(L, IR_ADD, us, vreg(i, us), vimm(1, us), sp), us), sp);
	br(L, head, sp);
	set_cur(L, found);
	copy_to(L, k, vreg(op2(L, IR_ADD, us, vreg(i, us), vimm(1, us), sp), us), sp);
	br(L, have, sp);
	set_cur(L, none);
	trap(L, IRT_BOUNDS, sp);
	set_cur(L, have);
	struct val j = vreg(op2(L, IR_SUB, us, vreg(k, us), vimm(1, us), sp), us);
	uint32_t ga = pool_gen_addr(L, p, j, sp);
	struct val ng = vreg(op2(L, IR_ADD, t_u8, vreg(load(L, ga, sp), t_u8), vimm(1, t_u8), sp),
			     t_u8);
	ng = vreg(op2(L, IR_OR, t_u8, ng, vimm(1, t_u8), sp), t_u8);
	store(L, ga, ng, sp);
	struct dest ed = {D_MEM, pool_slot(L, p, vreg(k, us), 0, sp), pt->list[0]};
	deliver(L, v, &ed, sp);
	if (!rt || rt->kind != TY_REF)
		return vnone();
	struct val hi = vreg(op1(L, IR_CAST, w, ng, sp), w);
	hi = vreg(op2(L, IR_SHL, w, hi, vimm(8, w), sp), w);
	struct val lo = vreg(op1(L, IR_CAST, w, vreg(k, us), sp), w);
	struct val r = vreg(op1(L, IR_CAST, rt, vreg(op2(L, IR_OR, w, hi, lo, sp), w), sp), rt);
	return deliver(L, r, d, sp);
}

static int is_pool_link(const struct type *t)
{
	return t && t->kind == TY_REF && t->b && (t->flags & REF_POOL);
}

/* The values v can have, for an untyped integer: an immediate's, or a
 * loose register's known range. 0 if not known. */
static int loose_range(struct val v, int64_t *lo, int64_t *hi)
{
	if (v.kind == V_IMM) {
		*lo = *hi = v.imm;
		return 1;
	}
	if (v.kind == V_REG && v.loose == LOOSE_RANGED) {
		*lo = v.lo;
		*hi = v.hi;
		return 1;
	}
	return 0;
}

/* The smallest 2^k - 1 at or above v (v >= 0). */
static int64_t ones_above(int64_t v)
{
	uint64_t m = 0;
	while (m < (uint64_t)v)
		m = m << 1 | 1;
	return (int64_t)m;
}

/* The range of a op b over untyped integers, computed in usize: the
 * operands' ranges give its bounds; a result below 0 traps, so the range
 * starts at 0 at the least. 0 if not known (an overflowing bound, a
 * wrapping operator). */
static int loose_op(int op, struct val a, struct val b, int64_t *lo, int64_t *hi)
{
	int64_t al, ah, bl, bh;
	if (!loose_range(a, &al, &ah) || !loose_range(b, &bl, &bh))
		return 0;
	if (al > ah || bl > bh) {  /* never runs */
		*lo = 0;
		*hi = -1;
		return 1;
	}
	if (al < 0 || bl < 0)
		return 0;
	const int64_t big = INT64_C(1) << 62;  /* bounds stay far from overflow */
	if (ah >= big || bh >= big)
		return 0;
	int64_t l, h;
	switch (op) {
	case TOK_PLUS: case TOK_PLUS_TRY:
		l = al + bl;
		h = ah + bh;
		break;
	case TOK_MINUS: case TOK_MINUS_TRY:
		l = al - bh;
		h = ah - bl;
		break;
	case TOK_STAR: case TOK_STAR_TRY:
		if (ah && bh > big / ah)
			return 0;
		l = al * bl;
		h = ah * bh;
		break;
	case TOK_SLASH:
		if (bh == 0)
			return 0;
		l = al / bh;
		h = bl ? ah / bl : ah;
		break;
	case TOK_PERCENT:
		l = 0;
		h = bh ? (ah < bh - 1 ? ah : bh - 1) : ah;
		break;
	case TOK_AMP:
		l = 0;
		h = ah < bh ? ah : bh;
		break;
	case TOK_PIPE: case TOK_CARET:
		l = 0;
		h = ones_above(ah > bh ? ah : bh);
		break;
	case TOK_SHR:
		l = bh >= 63 ? 0 : al >> bh;
		h = bl >= 63 ? 0 : ah >> bl;
		break;
	case TOK_SHL:
		if (bh >= 62 || ah > (big >> bh))
			return 0;
		l = al << bl;
		h = ah << bh;
		break;
	default:
		return 0;
	}
	if (h < 0)
		return 0;  /* always traps */
	*lo = l < 0 ? 0 : l;
	*hi = h;
	return 1;
}

static struct val coerce(struct lower *L, struct val v, struct type *to, span sp)
{
	if (!to || v.kind == V_NONE || to->kind == TY_ERROR || to->kind == TY_INTLIT)
		return v;
	to = norm(to);
	if (!ir_is_scalar(to)) {
		if (to->kind == TY_UNIT || to->kind == TY_NEVER)
			return v;
		while (v.kind == V_REG && is_ref(rty(L, v.reg))) {
			struct type *rt = rty(L, v.reg);
			if (!is_ref(rt->a))
				return vmem(v.reg, to);
			v = vreg(load(L, v.reg, sp), NULL);
		}
		if (v.kind == V_MEM) {
			if (is_ref(v.ty) && !is_ref(to)) {  /* a reference in memory, to a value */
				v = vreg(load(L, v.reg, sp), NULL);
				return vmem(v.reg, to);
			}
			v.ty = to;
			return v;
		}
		unsupported(L, sp, "using a %s where %s is expected", tys(v.ty), tys(to));
	}
	if (v.kind == V_MEM) {
		if (!ir_is_scalar(v.ty) && is_ref(to))
			return vreg(v.reg, rty(L, v.reg));  /* auto-borrow */
		v = vreg(load(L, v.reg, sp), NULL);
		v.ty = rty(L, v.reg);
	}
	if (v.kind == V_IMM) {
		if (to->kind == TY_INT && (to->flags & INT_FIXED) && v.ty && v.ty->kind == TY_INTLIT)
			v.imm = fixed_raw(to, v.imm);  /* 1 as a q<8,8> is 0x0100 */
		if (is_be_type(to) && v.ty && v.ty->kind == TY_INTLIT) {
			if (!fits(to, v.imm)) {
				error_at(sp, "the value %lld does not fit in %s", (long long)v.imm, tys(to));
				stop(L);
			}
			v.imm = be_swap(to, v.imm);
		}
		if (to->kind == TY_UNITQ && !fits(to, v.imm))
			unsupported(L, sp, "the quantity %lld (in the unit's base) that does not fit the "
				    "%u bytes of %s", (long long)v.imm, to->size, tys(to));
		if (to->kind == TY_INT && !fits(to, v.imm)) {
			error_at(sp, "the value %lld does not fit in %s", (long long)v.imm, tys(to));
			stop(L);
		}
		if (to->kind == TY_INT || to->kind == TY_BOOL || to->kind == TY_UNITQ) {
			v.ty = to;
			v.loose = 0;
			return v;
		}
		if (to->kind == TY_FLOAT && v.ty && (v.ty == to || v.ty->kind == TY_INTLIT)) {
			if (v.ty != to)  /* 2 as an f32 or f64 */
				v.imm = to->bits == 64 ? f64_bits((double)v.imm) : f32_bits((float)v.imm);
			v.ty = to;
			v.loose = 0;
			return v;
		}
		unsupported(L, sp, "an immediate of type %s", tys(to));
	}
	struct type *vt = rty(L, v.reg);
	/* A reference where a raw pointer is wanted (an if's arms, a let of
	 * raw type): the same word, as an extern call's argument is
	 * (docs/cabi.md §2), never the value it names. */
	if (to->kind == TY_PTR && is_ref(vt))
		return vreg(op1(L, IR_CAST, to, v, sp), to);
	/* References read as their target. */
	while (is_ref(vt) && !is_ref(to)) {
		v = vreg(load(L, v.reg, sp), NULL);
		vt = rty(L, v.reg);
	}
	if (is_pool_link(vt) && is_ref(to) && !to->b)  /* cur = n: the slot it names */
		return vreg(pool_deref(L, v, sp), NULL);
	if (is_ref(vt) && is_ref(to)) {
		if (is_ref(vt->a) && !is_ref(to->a)) {
			v = vreg(load(L, v.reg, sp), NULL);
			vt = rty(L, v.reg);
		}
		/* The array family, borrowed, is a slice. */
		if (to->a->kind == TY_ARRAY && to->a->sub == ARR_FROZEN && vt->a->kind == TY_ARRAY &&
		    vt->a->sub != ARR_FROZEN)
			return vreg(mkslice(L, v.reg, vimm(0, t_usize), len_of(L, v.reg, sp), sp), NULL);
		return v;
	}
	if (v.loose && to->kind == TY_INT && to != vt) {
		/* An untyped counter takes its use's type, but only when every
		 * value it can have fits: Gyr never truncates implicitly. */
		if (v.loose == LOOSE_RANGED && v.lo <= v.hi && (!fits(to, v.lo) || !fits(to, v.hi))) {
			error_at(sp, "this value ranges from %lld to %lld (it counts over a range of "
				 "untyped literals), which does not fit in %s; convert it with 'as %s' "
				 "to truncate, or count in a typed range", (long long)v.lo,
				 (long long)v.hi, tys(to), tys(to));
			stop(L);
		}
		if (v.loose == LOOSE_ANY && to->bits && to->bits < TARGET_USIZE_BITS + (to->flags & INT_SIGNED ? 1 : 0)) {
			uint64_t m = to->flags & INT_SIGNED ? (UINT64_C(1) << (to->bits - 1)) - 1
							   : (UINT64_C(1) << to->bits) - 1;
			struct val max = vimm((int64_t)m, t_usize);
			v.loose = 0;
			check(L, IR_CHECK_LE, IRT_OVERFLOW, t_usize, v, &max, sp);
		}
		return vreg(op1(L, IR_CAST, to, v, sp), to);
	}
	v.ty = vt;
	return v;
}

/* The value of x as a scalar of type want (or its own type), or, for an
 * aggregate, where it is in memory. */
static struct val rv(struct lower *L, struct node *x, struct type *want)
{
	struct val v = ex(L, x, NULL);
	if (want)
		return coerce(L, v, want, x->sp);
	if (v.kind == V_MEM && ir_is_scalar(v.ty))
		return coerce(L, v, v.ty, x->sp);
	return v;
}

/* Whether references a and b are one value though their spaces differ:
 * shared flash and shared ram ones on a part that reads both with the
 * same loads (a host, a Cortex-M part; docs/passes.md §3), as in
 * `if c { "literal" } else { slice }`. */
static int mapped_refs(struct lower *L, const struct type *a, const struct type *b)
{
	return ir_flash_is_ram(L->p) && !(a->sub & REF_MUT) && !(b->sub & REF_MUT) &&
	       rsp(a) <= IRS_FLASH && rsp(b) <= IRS_FLASH;
}

static struct val deliver(struct lower *L, struct val v, struct dest *d, span sp)
{
	if (!d || !d->kind || v.kind == V_NONE)
		return v;
	if (d->kind == D_REG) {
		v = coerce(L, v, d->ty, sp);
		struct type *dt = rty(L, d->reg);
		if (v.kind == V_REG && is_ref(dt) && is_ref(rty(L, v.reg))) {
			struct type *vt = rty(L, v.reg);
			if (!dt->name)
				L->f->regs[d->reg].ty = d->ty = concrete(L, dt, vt);
			else if (rsp(dt) != rsp(vt) && !mapped_refs(L, dt, vt))
				unsupported(L, sp, "mixing references to %s and %s in one value",
					    ir_space_name(rsp(dt)), ir_space_name(rsp(rty(L, v.reg))));
		}
		if (!(v.kind == V_REG && v.reg == d->reg))
			copy_to(L, d->reg, v, sp);
		return vreg(d->reg, d->ty);
	}
	if (ir_is_scalar(norm(d->ty))) {
		v = coerce(L, v, d->ty, sp);
		store(L, d->reg, v, sp);
	} else {
		v = coerce(L, v, d->ty, sp);
		if (v.kind == V_MEM && v.reg != d->reg)
			mcopy(L, d->reg, v.reg, d->ty, sp);
	}
	return vmem(d->reg, d->ty);
}

/* A destination for a result of type t: d if given, else a new register
 * or temporary. */
static struct dest need_dest(struct lower *L, struct type *t, struct dest *d, span sp)
{
	struct dest r = {0, 0, t};
	if (d && d->kind)
		return *d;
	if (!t || t->kind == TY_UNIT || t->kind == TY_NEVER)
		return r;
	need_type(L, t, sp);
	if (ir_is_scalar(norm(t))) {
		r.kind = D_REG;
		r.ty = norm(t);
		r.reg = new_reg(L, r.ty, NULL);
	} else {
		r.kind = D_MEM;
		r.reg = temp(L, t, NULL, sp);
	}
	return r;
}

/* The result pointer in the call ABI is always in RAM. For a mapped
 * destination, deliver() copies the completed temporary into place. */
static struct dest call_dest(struct lower *L, struct type *r, struct dest *d, span sp)
{
	if (d && d->kind == D_MEM && !ir_is_scalar(norm(r)) && d->ty == r &&
	    rsp(rty(L, d->reg)) == IRS_RAM)
		return *d;
	if (d && d->kind == D_REG && ir_is_scalar(norm(r)) && rty(L, d->reg) == norm(r))
		return *d;
	return need_dest(L, r, NULL, sp);
}

static struct val dest_val(struct dest *d)
{
	if (!d->kind)
		return vnone();
	return d->kind == D_REG ? vreg(d->reg, d->ty) : vmem(d->reg, d->ty);
}

static void into(struct lower *L, struct node *x, uint32_t addr, struct type *t)
{
	struct dest d = {D_MEM, addr, t};
	ex(L, x, &d);
}

/* ---- bindings ------------------------------------------------------------ */

static struct binding *lookup(struct lower *L, struct decl *d)
{
	struct frame *F = L->fr;
	for (uint32_t i = F->nb; i-- > 0;)
		if (F->b[i].d == d)
			return &F->b[i];
	return NULL;
}

static struct binding *bind(struct lower *L, struct frame *F, struct decl *d, int kind)
{
	F->b = grow(&L->ir->a, F->b, F->nb, &F->capb, sizeof *F->b);
	struct binding *b = &F->b[F->nb++];
	memset(b, 0, sizeof *b);
	b->d = d;
	b->kind = (uint8_t)kind;
	b->ds = -1;
	return b;
}

static int addressed(struct lower *L, struct decl *d)
{
	for (uint32_t i = 0; i < L->naddr; i++)
		if (L->addressed[i] == d)
			return 1;
	return 0;
}

/* Marks every local whose address is taken (`&x`, `&x.f`, `&x[i]`): it
 * lives in a slot, not a register. */
static void scan_addressed(struct lower *L, struct node *x)
{
	if (!x)
		return;
	if (x->kind == N_UNARY && x->op == TOK_AMP) {
		struct node *b = unparen(x->a);
		while (b && (b->kind == N_MEMBER || b->kind == N_INDEX) && !b->decl &&
		       !is_ref(b->a->ty))
			b = unparen(b->a);
		struct decl *d = b && b->kind == N_IDENT ? real(b->decl) : NULL;
		if (d && (d->kind == DK_LOCAL || d->kind == DK_PARAM) && !addressed(L, d)) {
			L->addressed = grow(&L->ir->a, L->addressed, L->naddr, &L->capaddr,
					    sizeof *L->addressed);
			L->addressed[L->naddr++] = d;
		}
	}
	scan_addressed(L, x->a);
	scan_addressed(L, x->b);
	scan_addressed(L, x->c);
	scan_addressed(L, x->d);
	for (uint32_t i = 0; i < x->n; i++)
		scan_addressed(L, x->list[i]);
}

/* Binds local d to a value of type t: a register, or a slot when it is
 * aggregate or its address is taken. Returns the binding (uninitialised). */
static struct binding *new_local(struct lower *L, struct decl *d, struct type *t, span sp)
{
	need_type(L, t, sp);
	struct binding *b;
	if (ir_is_scalar(norm(t)) && !addressed(L, d)) {
		b = bind(L, L->fr, d, B_REG);
		b->ty = norm(t);
		b->reg = new_reg(L, b->ty, d->name);
	} else {
		b = bind(L, L->fr, d, B_MEM);
		b->ty = t;
		b->reg = temp(L, t, d->name, sp);
		b->slot = L->f->nslots;
		L->f->slots[b->slot - 1].decl = d;
	}
	return b;
}

/* Binds d to the value v (of type vt): copies it into the new local. */
static void bind_val(struct lower *L, struct decl *d, struct val v, struct type *vt, span sp)
{
	struct type *t = T(L, d->ty);
	if (space_generic(t))
		t = concrete(L, t, v.kind == V_REG ? rty(L, v.reg) : NULL);
	if (t->kind == TY_INTLIT) {
		v = coerce(L, v, NULL, sp);
		if (v.kind == V_IMM) {
			struct binding *b = bind(L, L->fr, d, B_IMM);
			b->imm = v.imm;
			b->ty = t;
			return;
		}
		if (v.kind == V_REG && v.loose) {
			struct binding *b = bind(L, L->fr, d, B_REG);
			b->ty = t_usize;
			b->loose = v.loose;
			b->lo = v.lo;
			b->hi = v.hi;
			b->reg = new_reg(L, t_usize, d->name);
			copy_to(L, b->reg, v, sp);
			return;
		}
	}
	(void)vt;
	struct binding *b = lookup(L, d);
	if (!b || (b->kind != B_REG && b->kind != B_MEM) || b->ty != (b->kind == B_REG ? norm(t) : t)) {
		b = new_local(L, d, t, sp);
	} else if (b->kind == B_MEM && b->slot) {
		/* Take the address on each path (also on repeated expansions of
		 * a fn literal). Keep one register for the binding so a guard or
		 * body after a | pattern can use it whichever side matched. */
		struct ir_insn in = mk(IR_ADDR, sp);
		in.dst = b->reg;
		in.k = b->slot - 1;
		emit(L, &in);
	}
	struct dest dd = {b->kind == B_REG ? D_REG : D_MEM, b->reg, b->ty};
	deliver(L, v, &dd, sp);
}

/* ---- 7. places ----------------------------------------------------------- */

enum { PL_VAL, PL_VAR, PL_MEM, PL_IO, PL_BITS };

struct place {
	uint8_t kind;
	struct val v;          /* PL_VAL */
	uint32_t reg;          /* PL_VAR: the register; PL_MEM: the address */
	struct type *ty;       /* the value's type */
	struct binding *b;     /* PL_VAR */
	/* PL_IO: a hardware register, or one field of it */
	uint32_t addr;
	const char *name;
	struct reg_info *ri;
	int field;             /* -1: the whole register */
	/* PL_BITS: a field of a bits value held in base */
	struct place *base;
	uint32_t lsb, width;
};

static void pl(struct lower *L, struct node *x, struct place *P);

/* ---- relative links (docs/bytes.md §5) ------------------------------------
 * A link field holds W bits, a signed displacement from the field's own
 * address to its target (0: null); reading the field gives the reference
 * it stands for, writing a reference stores the displacement. */

static int is_link(const struct type *t)
{
	return t && ((t->kind == TY_REF && t->b && !(t->flags & REF_POOL)) ||
		     (t->kind == TY_OPTION && t->a->kind == TY_REF && t->a->b &&
		      !(t->a->flags & REF_POOL)));
}

/* The reference the link of type lt (not the Option) stands for, in the
 * field's space. */
static struct type *link_ref(struct lower *L, uint32_t field, struct type *lt)
{
	return ref_to(L, lt->a, rsp(rty(L, field)), lt->sub & REF_MUT);
}

/* The Option a ?&<uW> T field stands for, as memory holds it: a ram
 * reference names no space there (§1). */
static struct type *link_opt(struct lower *L, uint32_t field, struct type *lt)
{
	if (rsp(rty(L, field)) == IRS_RAM)
		return t_option(t_ref(lt->a, lt->sub & REF_MUT, NULL, NULL));
	return t_option(link_ref(L, field, lt));
}

static void link_width(struct lower *L, struct type *w, span sp)
{
	if (w->bits != 8 && w->bits != 16)
		unsupported(L, sp, "a link of %s (Phase 1 has u8 and u16 links)", tys(w));
}

static struct val link_read(struct lower *L, uint32_t field, struct type *t, span sp)
{
	struct type *lt = t->kind == TY_OPTION ? t->a : t, *w = lt->b, *us = t_usize;
	struct type *rt = link_ref(L, field, lt);
	link_width(L, w, sp);
	struct type *ft = rty(L, field);
	uint32_t raw = load(L, op1(L, IR_CAST, ref_to(L, w, rsp(ft), 0), vreg(field, ft), sp), sp);
	struct val off = vreg(raw, w);
	if (w->bits < TARGET_USIZE_BITS) {   /* a signed displacement of W bits */
		struct type *sw = ity(L, w->bits == 8 ? "i8" : "i16");
		off = vreg(op1(L, IR_CAST, sw, off, sp), sw);
	}
	off = vreg(op1(L, IR_CAST, us, off, sp), us);
	struct val at = vreg(op1(L, IR_CAST, us, vreg(field, ft), sp), us);
	struct val tg = vreg(op2(L, IR_ADD, us, at, off, sp), us);
	if (t->kind != TY_OPTION)
		return vreg(op1(L, IR_CAST, rt, tg, sp), rt);
	struct type *ot = link_opt(L, field, lt);
	uint32_t tmp = temp(L, ot, NULL, sp);
	uint32_t sb = new_block(L), nb = new_block(L), join = new_block(L);
	cbr(L, vreg(op2(L, IR_NE, t_bool, vreg(raw, w), vimm(0, w), sp), t_bool), sb, nb, sp);
	set_cur(L, sb);
	set_tag(L, tmp, 1, sp);
	uint32_t pa = payload_addr(L, tmp, 1, 0, sp);
	uint32_t rv = op1(L, IR_CAST, rt, tg, sp);
	store(L, pa, vreg(rv, rt), sp);
	br(L, join, sp);
	set_cur(L, nb);
	set_tag(L, tmp, 0, sp);
	br(L, join, sp);
	set_cur(L, join);
	return vmem(tmp, ot);
}

/* Stores the reference r (a register) into the link field: its
 * displacement, which must fit W bits and not be 0 (the null). */
static void link_put(struct lower *L, uint32_t field, struct type *w, struct val r, span sp)
{
	struct type *us = t_usize, *ft = rty(L, field);
	struct val tg = vreg(op1(L, IR_CAST, us, r, sp), us);
	struct val at = vreg(op1(L, IR_CAST, us, vreg(field, ft), sp), us);
	struct val dd = vreg(op2(L, IR_SUB, us, tg, at, sp), us);
	struct val ok = vreg(op2(L, IR_NE, t_bool, dd, vimm(0, us), sp), t_bool);
	uint32_t no = new_block(L), yes = new_block(L);
	cbr(L, ok, yes, no, sp);
	set_cur(L, no);
	trap(L, IRT_OVERFLOW, sp);
	set_cur(L, yes);
	if (w->bits < TARGET_USIZE_BITS) {
		struct type *si = ity(L, TARGET_USIZE_BITS == 16 ? "i16" : TARGET_USIZE_BITS == 32 ? "i32" : "i64");
		struct ir_opnd o = opnd(vreg(op1(L, IR_CAST, si, dd, sp), si));
		struct val f = vreg(intrinsic(L, IRI_FITS, w->bits == 8 ? "i8" : "i16", t_bool, &o, 1,
					      IR_NONE, sp), t_bool);
		uint32_t fits = new_block(L);
		cbr(L, f, fits, no, sp);
		set_cur(L, fits);
	}
	uint32_t dp = op1(L, IR_CAST, ref_to(L, w, rsp(ft), 1), vreg(field, ft), sp);
	uint32_t dv = op1(L, IR_CAST, w, dd, sp);
	store(L, dp, vreg(dv, w), sp);
}

static void link_store(struct lower *L, uint32_t field, struct type *t, struct node *v, span sp)
{
	struct type *lt = t->kind == TY_OPTION ? t->a : t, *w = lt->b;
	struct type *rt = link_ref(L, field, lt), *ft = rty(L, field);
	link_width(L, w, sp);
	if (t->kind != TY_OPTION) {
		struct val r = rv(L, v, rt);
		if (r.kind != V_REG)
			unsupported(L, sp, "storing this into a link");
		link_put(L, field, w, r, sp);
		return;
	}
	struct type *ot = link_opt(L, field, lt);
	uint32_t tmp = temp(L, ot, NULL, sp);
	into(L, v, tmp, ot);
	uint32_t sb = new_block(L), nb = new_block(L), join = new_block(L);
	cbr(L, is_variant(L, tmp, 1, sp), sb, nb, sp);
	set_cur(L, sb);
	link_put(L, field, w, vreg(load(L, payload_addr(L, tmp, 1, 0, sp), sp), rt), sp);
	br(L, join, sp);
	set_cur(L, nb);
	store(L, op1(L, IR_CAST, ref_to(L, w, rsp(ft), 1), vreg(field, ft), sp), vimm(0, w), sp);
	br(L, join, sp);
	set_cur(L, join);
}

static struct val pl_read(struct lower *L, struct place *P, span sp)
{
	switch (P->kind) {
	case PL_VAL:
		return P->v;
	case PL_VAR: {
		struct val v = vreg(P->reg, P->ty);
		if (P->b && P->b->loose) {
			v.loose = P->b->loose;
			v.lo = P->b->lo;
			v.hi = P->b->hi;
		}
		return v;
	}
	case PL_MEM:
		if (is_link(P->ty))
			return link_read(L, P->reg, P->ty, sp);
		return vmem(P->reg, P->ty);
	case PL_IO: {
		struct type *it = norm(P->ty);
		struct ir_opnd o = OI(P->addr);
		struct ir_insn in = mk(IR_LOAD, sp);
		in.space = IRS_IO;
		in.dst = new_reg(L, it, NULL);
		in.a = &o;
		in.n = 1;
		in.name = P->name;
		emit(L, &in);
		struct val v = vreg(in.dst, it);
		if (P->field >= 0) {
			struct reg_field *f = &P->ri->f[P->field];
			if (f->lsb)
				v = vreg(op2(L, IR_SHR, it, v, vimm(f->lsb, it), sp), it);
			if (f->width < it->bits)
				v = vreg(op2(L, IR_AND, it, v,
					     vimm((int64_t)((UINT64_C(1) << f->width) - 1), it), sp), it);
		}
		return v;
	}
	case PL_BITS: {
		struct type *it = norm(P->ty);
		struct val v = coerce(L, pl_read(L, P->base, sp), it, sp);
		if (P->lsb)
			v = vreg(op2(L, IR_SHR, it, v, vimm(P->lsb, it), sp), it);
		if (P->width < it->bits)
			v = vreg(op2(L, IR_AND, it, v, vimm((int64_t)((UINT64_C(1) << P->width) - 1), it),
				     sp), it);
		return v;
	}
	default:
		return vnone();
	}
}

/* The bits of a register that a field write keeps: its other rw bits. */
static uint32_t rw_keep(struct reg_info *ri, int field)
{
	uint32_t keep = 0;
	for (uint32_t i = 0; i < ri->n; i++)
		if ((int)i != field && ri->f[i].access == RA_RW && strcmp(ri->f[i].name, "_"))
			keep |= (uint32_t)(((UINT64_C(1) << ri->f[i].width) - 1) << ri->f[i].lsb);
	return keep;
}

static void pl_write(struct lower *L, struct place *P, struct val v, span sp)
{
	switch (P->kind) {
	case PL_VAR: {
		struct dest d = {D_REG, P->reg, P->ty};
		deliver(L, v, &d, sp);
		return;
	}
	case PL_MEM: {
		struct dest d = {D_MEM, P->reg, P->ty};
		deliver(L, v, &d, sp);
		return;
	}
	case PL_IO: {
		struct type *it = norm(P->ty);
		v = coerce(L, v, it, sp);
		if (P->field < 0) {
			struct ir_opnd o[2] = {OI(P->addr), opnd(v)};
			struct ir_insn in = mk(IR_STORE, sp);
			in.space = IRS_IO;
			in.a = o;
			in.n = 2;
			in.name = P->name;
			emit(L, &in);
			return;
		}
		struct reg_field *f = &P->ri->f[P->field];
		struct ir_opnd o[2] = {OI(P->addr), opnd(v)};
		struct ir_insn in = mk(IR_FIELD_RMW, sp);
		in.space = IRS_IO;
		in.a = o;
		in.n = 2;
		in.name = P->name;
		in.k = f->lsb;
		in.j = f->width;
		in.mask = (uint32_t)(((UINT64_C(1) << f->width) - 1) << f->lsb);
		in.keep = rw_keep(P->ri, P->field);
		emit(L, &in);
		return;
	}
	case PL_BITS: {
		struct type *it = norm(P->ty);
		uint32_t mask = (uint32_t)(((UINT64_C(1) << P->width) - 1) << P->lsb);
		struct val old = coerce(L, pl_read(L, P->base, sp), it, sp);
		v = coerce(L, v, it, sp);
		struct val cl = vreg(op2(L, IR_AND, it, old, vimm((int64_t)(~mask & ((UINT64_C(1) << it->bits) - 1)), it), sp), it);
		struct val sh = P->lsb ? vreg(op2(L, IR_SHL, it, v, vimm(P->lsb, it), sp), it) : v;
		struct val m = vreg(op2(L, IR_AND, it, sh, vimm(mask, it), sp), it);
		pl_write(L, P->base, vreg(op2(L, IR_OR, it, cl, m, sp), it), sp);
		return;
	}
	default:
		unsupported(L, sp, "assigning to this expression");
	}
}

/* The address of the aggregate x stands for (through references), and
 * its type. */
static uint32_t agg_addr(struct lower *L, struct node *x, struct type **target)
{
	struct type *t = nty(L, x);
	if (is_ref(t)) {
		struct val v = rv(L, x, NULL);
		if (v.kind == V_MEM)
			v = vreg(load(L, v.reg, x->sp), NULL);
		if (is_pool_link(rty(L, v.reg)))  /* n.key through a pool link */
			v = vreg(pool_deref(L, v, x->sp), NULL);
		while (is_ref(rty(L, v.reg)->a))
			v = vreg(load(L, v.reg, x->sp), NULL);
		*target = rty(L, v.reg)->a;
		return v.reg;
	}
	struct place P;
	pl(L, x, &P);
	if (P.kind == PL_MEM && is_link(P.ty)) {  /* ?&<uW> T: the Option it stands for */
		struct val v = link_read(L, P.reg, P.ty, x->sp);
		*target = v.ty;
		return v.reg;
	}
	if (P.kind == PL_MEM) {
		*target = P.ty;
		return P.reg;
	}
	if (P.kind == PL_VAL && P.v.kind == V_MEM) {
		*target = P.v.ty;
		return P.v.reg;
	}
	if (P.kind == PL_VAL && P.v.kind == V_REG && is_ref(rty(L, P.v.reg))) {
		*target = rty(L, P.v.reg)->a;
		return P.v.reg;
	}
	unsupported(L, x->sp, "taking the address of this expression");
	return 0;
}

/* An index or slice bound: any integer, as a usize. */
static struct val index_val(struct lower *L, struct node *x)
{
	struct type *t = norm(strip_refs(nty(L, x)));
	struct val v = rv(L, x, t->kind == TY_INT ? t : t_usize);
	if (v.kind == V_IMM) {
		if (v.imm < 0)
			unsupported(L, x->sp, "a negative index");
		v.ty = t_usize;
		return v;
	}
	if (rty(L, v.reg) != t_usize)
		v = vreg(op1(L, IR_CAST, t_usize, v, x->sp), t_usize);
	return v;
}

static struct reg_info *reg_of(struct decl *d)
{
	return d && d->kind == DK_REG ? d->reg : NULL;
}

static void pl(struct lower *L, struct node *x, struct place *P)
{
	memset(P, 0, sizeof *P);
	P->field = -1;
	x = unparen(x);
	struct decl *d = (x->kind == N_IDENT || x->kind == N_MEMBER) ? real(x->decl) : NULL;
	if (d) {
		switch (d->kind) {
		case DK_LOCAL: case DK_PARAM: {
			struct binding *b = lookup(L, d);
			if (!b)
				unsupported(L, x->sp, "'%s' here", d->name);
			if (b->kind == B_REG) {
				P->kind = PL_VAR;
				P->reg = b->reg;
				P->ty = b->ty;
				P->b = b;
				return;
			}
			if (b->kind == B_MEM) {
				P->kind = PL_MEM;
				P->reg = b->reg;
				P->ty = b->ty;
				return;
			}
			if (b->kind == B_IMM) {
				P->kind = PL_VAL;
				P->v = vimm(b->imm, b->ty);
				return;
			}
			unsupported(L, x->sp, "using the function value '%s' other than by calling it",
				    d->name);
			return;
		}
		case DK_STATIC: {
			struct ir_static *s = static_of(L, d);
			P->kind = PL_MEM;
			P->reg = global(L, s, x->sp);
			P->ty = s->ty;
			return;
		}
		case DK_CONST: {
			struct type *t = d->ty;
			if (ir_is_scalar(norm(t)) || t->kind == TY_INTLIT) {
				if (d->val && (d->val->kind == CV_INT || d->val->kind == CV_BOOL ||
					       d->val->kind == CV_QTY || d->val->kind == CV_FLOAT)) {
					if (norm(t)->kind == TY_FLOAT)
						need_type(L, norm(t), x->sp);
					P->kind = PL_VAL;
					P->v = vimm(be_swap(norm(t), d->val->u.i), norm(t));
					return;
				}
			}
			/* A reference to an array, `const INPUT = "3 4\n"` (its
			 * value the array, or a reference to it): the array in
			 * flash and the reference to it, as the literal itself
			 * would be (no static holds the address) */
			struct type *nt = norm(t);
			struct cval *arr = d->val && d->val->kind == CV_REF ? d->val->u.ref : d->val;
			if (is_ref(nt) && nt->a && nt->a->kind == TY_ARRAY && nt->a->sub != ARR_CAP &&
			    arr && arr->kind == CV_ARRAY) {
				uint32_t n = arr->u.agg.n;
				struct ir_static *s = find_glob(L, d);
				if (!s) {
					struct type *at = t_array(nt->a->a, ARR_FIXED, n, NULL);
					need_type(L, at, x->sp);
					s = ir_static_new(L->ir, glob_name(L, d), at, IRS_FLASH);
					s->decl = d;
					s->init = arr;
					s->sp = d->sp;
					add_glob(L, d, s);
					ref_statics(L, s, arr, at, 0);
				}
				uint32_t g = global(L, s, x->sp);
				if (nt->a->sub == ARR_FROZEN)
					g = mkslice(L, g, vimm(0, t_usize), vimm(n, t_usize), x->sp);
				P->kind = PL_VAL;
				P->v = vreg(g, rty(L, g));
				return;
			}
			struct ir_static *s = const_static(L, d, x->sp);
			P->kind = PL_MEM;
			P->reg = global(L, s, x->sp);
			P->ty = s->ty;
			return;
		}
		case DK_REG: {
			struct reg_info *ri = reg_of(d);
			if (!ri || !d->val)
				unsupported(L, x->sp, "register '%s' without an address", d->name);
			P->kind = PL_IO;
			P->addr = (uint32_t)d->val->u.i;
			P->name = d->name;
			P->ri = ri;
			P->ty = norm(ri->ty);
			return;
		}
		default:
			break;
		}
	}
	if (x->kind == N_MEMBER && !x->decl && !variant_enum(x)) {
		struct type *bt = strip_refs(nty(L, x->a));
		/* A field of a register. */
		struct node *bx = unparen(x->a);
		struct decl *bd = bx->kind == N_IDENT || bx->kind == N_MEMBER ? real(bx->decl) : NULL;
		if (bd && bd->kind == DK_REG) {
			pl(L, bx, P);
			for (uint32_t i = 0; i < P->ri->n; i++)
				if (!strcmp(P->ri->f[i].name, x->name))
					P->field = (int)i;
			if (P->field < 0)
				unsupported(L, x->sp, "register field '%s'", x->name);
			return;
		}
		if (bt->kind == TY_BITS) {
			struct place *base = arena_alloc(&L->ir->a, sizeof *base);
			pl(L, x->a, base);
			uint32_t lsb = 0;
			struct node *bn = bt->node;
			for (uint32_t i = 0; i < bn->n; i++) {
				struct node *f = bn->list[i];
				int64_t w = 1;
				literal_int(f->a, &w);
				if (f->name == x->name) {
					P->kind = PL_BITS;
					P->base = base;
					P->lsb = lsb;
					P->width = (uint32_t)w;
					P->ty = norm(bt);
					return;
				}
				lsb += (uint32_t)w;
			}
			unsupported(L, x->sp, "bit field '%s'", x->name);
		}
		if (is_pool(bt) && !strcmp(x->name, "len")) {
			struct type *at;
			uint32_t a = agg_addr(L, x->a, &at);
			P->kind = PL_VAL;
			P->v = pool_len(L, a, x->sp);
			return;
		}
		if (bt->kind == TY_ARRAY && !strcmp(x->name, "len")) {
			struct type *at;
			uint32_t a = agg_addr(L, x->a, &at);
			P->kind = PL_VAL;
			P->v = len_of(L, a, x->sp);
			return;
		}
		if (bt->kind == TY_STRUCT || bt->kind == TY_TUPLE) {
			struct type *at;
			uint32_t a = agg_addr(L, x->a, &at);
			int k;
			struct type *ft;
			if (at->kind == TY_STRUCT) {
				struct node *s = struct_node(at);
				k = field_index(s, x->name);
				if (k < 0)
					unsupported(L, x->sp, "field '%s'", x->name);
				struct node *fnode = NULL;
				for (uint32_t i = 0, j = 0; i < s->n; i++)
					if (s->list[i]->kind == N_FIELD && (int)j++ == k)
						fnode = s->list[i];
				ft = field_type(at, fnode);
			} else {
				k = tuple_field(at, x->name);  /* 0, 1, ...; a Busy's parameter names */
				if (k < 0)
					unsupported(L, x->sp, "field '%s'", x->name);
				ft = at->list[k];
			}
			ft = ir_gview(ft);
			P->kind = PL_MEM;
			P->reg = field_addr(L, a, (uint32_t)k, x->name, ft, x->sp);
			P->ty = ft;
			return;
		}
	}
	if (x->kind == N_INDEX) {
		struct type *at;
		uint32_t a = agg_addr(L, x->a, &at);
		if (is_pool(at)) {  /* pool[k], pool[link] */
			struct type *it = nty(L, x->b);
			P->kind = PL_MEM;
			if (is_pool_link(it)) {
				struct val lv = rv(L, x->b, NULL);
				P->reg = lv.kind == V_REG ? pool_at_link(L, a, lv, x->sp)
					: pool_slot(L, a, link_slot(L, lv, x->sp), 1, x->sp);
			} else {
				P->reg = pool_slot(L, a, index_val(L, x->b), 1, x->sp);
			}
			P->ty = at->list[0];
			return;
		}
		if (at->kind != TY_ARRAY)
			unsupported(L, x->sp, "indexing %s", tys(at));
		if (at->sub == ARR_GROW || at->sub == ARR_SHRINK)
			unsupported(L, x->sp, "a growable array (a data stack)");
		struct node *ix = x->b;
		if (ix->kind == N_RANGE) {
			struct val lo = ix->a ? index_val(L, ix->a) : vimm(0, t_usize);
			struct val n = len_of(L, a, x->sp);
			struct val hi = ix->b ? index_val(L, ix->b) : n;
			if (!(lo.kind == V_IMM && lo.imm == 0) &&
			    !(lo.kind == V_IMM && hi.kind == V_IMM && lo.imm <= hi.imm))
				check(L, IR_CHECK_LE, IRT_BOUNDS, NULL, lo, &hi, x->sp);
			if (ix->b && !(hi.kind == V_IMM && n.kind == V_IMM && hi.imm <= n.imm))
				check(L, IR_CHECK_LE, IRT_BOUNDS, NULL, hi, &n, x->sp);
			P->kind = PL_VAL;
			P->v = vreg(mkslice(L, a, lo, hi, x->sp), NULL);
			P->v.ty = rty(L, P->v.reg);
			return;
		}
		struct val i = index_val(L, ix);
		struct val n = len_of(L, a, x->sp);
		if (!(i.kind == V_IMM && n.kind == V_IMM && i.imm >= 0 && i.imm < n.imm))
			check(L, IR_CHECK_LT, IRT_BOUNDS, NULL, i, &n, x->sp);
		P->kind = PL_MEM;
		P->reg = elem_addr(L, a, i, x->sp);
		P->ty = at->a;
		return;
	}
	/* Not a place: its value. */
	P->kind = PL_VAL;
	P->v = ex(L, x, NULL);
	P->ty = P->v.ty;
}

/* ---- 7b. data stacks (docs/stacks.md §7) --------------------------------- */

static int mentions(struct node *x, struct decl *d);
static struct type *seq_sub(struct lower *L, struct type *t);
static uint32_t seq_view(struct lower *L, uint32_t a, span sp);
static struct val seq_push(struct lower *L, uint32_t h, struct type *st, int stack, uint32_t max,
			   struct node *arg, struct type *rt, struct dest *d, span sp);

static uint32_t ds_align(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

/* A stack's top: a u16 offset into the region on a part, a usize one on a
 * host, whose region is larger than 64 KB with its guard pages (docs/host.md
 * §13.1). */
static struct type *ds_tty(struct lower *L)
{
	return target_is_host ? t_usize : ity(L, "u16");
}

/* The region, made on first use: a [u8; N] in .bss holding every stack. */
static struct ir_static *ds_region(struct lower *L, span sp)
{
	struct ir_program *ir = L->ir;
	const struct ds_info *ds = L->p->stacks;
	if (ir->ds_region)
		return ir->ds_region;
	if (!ds || !ds->has_region || !ds->region)
		unsupported(L, sp, "a growing array without a part that has data stacks (give "
			    "--target or [target] device)");
	assert(ds->ns <= IR_MAX_DS);
	/* an AArch64 host's mapping may pass 4 GiB (docs/host.md §13.1): its
	 * type is nominal there, the startup maps ds->region */
	uint32_t len = ds->region > 0x7FFFFFFFu ? 0x7FFFFFFFu : (uint32_t)ds->region;
	ir->ds_region = ir_static_new(ir, "ds.region", t_array(t_u8, ARR_FIXED, len, NULL), IRS_RAM);
	ir->ds_region->var = 1;
	ir->nds = ds->ns;
	for (uint32_t k = 0; k < ds->ns; k++) {
		ir->ds_base[k] = ds->s[k].base;
		ir->ds_share[k] = ds->s[k].share;
	}
	return ir->ds_region;
}

/* Stack k's top: a u16 offset into the region, starting at the stack's base. */
static struct ir_static *ds_top(struct lower *L, int k, span sp)
{
	struct ir_program *ir = L->ir;
	ds_region(L, sp);
	if (k < 0 || (uint32_t)k >= ir->nds)
		unsupported(L, sp, "a push onto a caller's growing array in a function lowered "
			    "without a call (its instances are per data stack, docs/concept.md)");
	if (!ir->ds_top[k]) {
		struct type *u16 = ds_tty(L);
		struct ir_static *s = ir_static_new(ir, aprintf(L, "ds.top%d", k), u16, IRS_RAM);
		s->var = 1;
		if (ir->ds_base[k]) {
			s->init = cv(L, CV_INT, u16);
			s->init->u.i = ir->ds_base[k];
		}
		ir->ds_top[k] = s;
	}
	return ir->ds_top[k];
}

/* Whether a push onto stack k compares the top with its limit: on a
 * checked stack, but on an AArch64 host, whose stacks are reservations with
 * a guard above, the bound (docs/host.md §13.1). */
static int ds_checked(struct lower *L, int k)
{
	const struct ds_info *ds = L->p->stacks;
	return ds && !ds->reserved && k >= 0 && (uint32_t)k < ds->ns && ds->s[k].checked;
}

static void bind_set_ds(struct lower *L, struct binding *b, uint32_t slot, int k, uint32_t mx,
			uint32_t total)
{
	if (!b)
		return;
	if (total <= 1) {
		b->ds = k;
		b->dsmax = mx;
		return;
	}
	if (!b->dss || b->ndss < total) {
		b->dss = arena_alloc(&L->ir->a, total * sizeof *b->dss);
		b->dsmaxs = arena_alloc(&L->ir->a, total * sizeof *b->dsmaxs);
		for (uint32_t i = 0; i < total; i++) {
			b->dss[i] = -1;
			b->dsmaxs[i] = 0;
		}
		b->ndss = total;
	}
	if (slot < b->ndss) {
		b->dss[slot] = (int8_t)k;
		b->dsmaxs[slot] = mx;
	}
}

/* The stack pass has resolved this exact use, including every return arm.
 * Only a formal's stack and bound depend on the current instance. */
static int ds_of_slot(struct lower *L, struct node *x, uint32_t slot, uint32_t *max)
{
	const struct ds_use *u = ds_use_of(L->p, x, slot);
	struct binding *b = u ? lookup(L, u->root) : NULL;
	if (!b)
		return -1;
	if (b->dss && u->root_slot < b->ndss) {
		*max = b->dsmaxs[u->root_slot];
		return b->dss[u->root_slot];
	}
	*max = b->dsmax;
	return b->ds;
}

/* The marks from index from on, reset: one store per stack, of the
 * outermost mark (the scope exit is the one-store free, §7). */
static void ds_reset(struct lower *L, uint32_t from, span sp)
{
	if (ended(L) || from >= L->ndsm)
		return;
	for (int k = 0; k < IR_MAX_DS; k++)
		for (uint32_t i = from; i < L->ndsm; i++)
			if (L->dsm[i].stack == k) {
				uint32_t t = global(L, ds_top(L, k, sp), sp);
				store(L, t, vreg(L->dsm[i].mark, ds_tty(L)), sp);
				break;
			}
}

/* Windows reservations need explicit commitment before the first write.
 * Cover the entire allocation, including bulk copies. A scope exit only
 * resets the top and keeps the pages available for reuse. */
static void ds_grow(struct lower *L, int k, uint32_t top, struct val end, span sp)
{
	if (L->p->host_mf && L->p->host_mf->os == HOST_OS_WINDOWS) {
		struct ir_opnd o[2] = {OI(k), opnd(end)};
		intrinsic(L, IRI_DS_GROW, NULL, NULL, o, 2, IR_NONE, sp);
	}
	store(L, top, end, sp);
}

/* A new growing array on stack k: its mark, its header aligned, the top
 * past the header (stored before the header is written, so the write
 * hook sees it below the top), length 0. Returns the header's address. */
static uint32_t ds_alloc(struct lower *L, int k, struct type *view, span sp)
{
	struct type *u16 = ds_tty(L), *et = view->a;
	const struct ds_info *ds = L->p->stacks;
	type_layout(et);
	uint32_t hdr = ds_align(cap_len_size(view->len), et->align), a = ds ? ds->align : 1;
	uint32_t top = global(L, ds_top(L, k, sp), sp);
	uint32_t mark = load(L, top, sp);
	struct val m = vreg(mark, u16);
	if (t_usize != u16 && rty(L, mark) != t_usize)
		m = vreg(op1(L, IR_CAST, t_usize, m, sp), t_usize);
	else
		m.ty = t_usize;
	if (a > 1) {
		m = vreg(op2(L, IR_ADD, t_usize, m, vimm(a - 1, t_usize), sp), t_usize);
		m = vreg(op2(L, IR_AND, t_usize, m, vimm(-(int64_t)a, t_usize), sp), t_usize);
	}
	struct val nt = vreg(op2(L, IR_ADD, t_usize, m, vimm(hdr, t_usize), sp), t_usize);
	if (ds_checked(L, k)) {
		struct val lim = vimm(L->ir->ds_base[k] + L->ir->ds_share[k], t_usize);
		check(L, IR_CHECK_LE, IRT_STACK, NULL, nt, &lim, sp);
	}
	struct val nt16 = rty(L, nt.reg) == u16 ? nt : vreg(op1(L, IR_CAST, u16, nt, sp), u16);
	ds_grow(L, k, top, nt16, sp);
	uint32_t r = global(L, ds_region(L, sp), sp);
	uint32_t at = elem_addr(L, r, m, sp);
	uint32_t h = op1(L, IR_CAST, ref_to(L, view, IRS_RAM, 1), vreg(at, NULL), sp);
	set_len(L, h, vimm(0, t_usize), sp);
	L->dsm = grow(&L->ir->a, L->dsm, L->ndsm, &L->capdsm, sizeof *L->dsm);
	L->dsm[L->ndsm].mark = mark;
	L->dsm[L->ndsm].stack = k;
	L->ndsm++;
	return h;
}

/* A growing array already owns a fixed reservation. Compare counts
 * before multiplying or adding, even for an additional count of usize.MAX.
 * Compute the end from the length: pop can leave the stack top higher. */
static struct val ds_fits(struct lower *L, uint32_t h, int k, uint32_t max, struct val add, span sp)
{
	struct type *view = rty(L, h)->a, *et = view->a;
	type_layout(et);
	uint32_t sz = ds_align(et->size, et->align);
	struct val n = len_of(L, h, sp);
	uint32_t cap = max && max < view->len ? max : view->len;
	struct val room = vreg(op2(L, IR_SUB, t_usize, vimm(cap, t_usize), n, sp), t_usize);
	struct val fits = vreg(op2(L, IR_LE, t_bool, add, room, sp), t_bool);
	if (!sz)
		return fits;
	uint32_t result = new_reg(L, t_bool, NULL);
	uint32_t check_bytes = new_block(L), done = new_block(L);
	copy_to(L, result, vimm(0, t_bool), sp);
	cbr(L, fits, check_bytes, done, sp);
	set_cur(L, check_bytes);
	uint32_t r = global(L, ds_region(L, sp), sp);
	uint32_t a = elem_addr(L, h, n, sp);
	struct val ai = vreg(op1(L, IR_CAST, t_usize, vreg(a, NULL), sp), t_usize);
	struct val bi = vreg(op1(L, IR_CAST, t_usize, vreg(r, NULL), sp), t_usize);
	struct val used = vreg(op2(L, IR_SUB, t_usize, ai, bi, sp), t_usize);
	struct val lim = vimm(L->ir->ds_base[k] + L->ir->ds_share[k], t_usize);
	struct val bytes = vreg(op2(L, IR_SUB, t_usize, lim, used, sp), t_usize);
	struct val slots = vreg(op2(L, IR_DIV, t_usize, bytes, vimm(sz, t_usize), sp), t_usize);
	struct val ok = vreg(op2(L, IR_LE, t_bool, add, slots, sp), t_bool);
	copy_to(L, result, ok, sp);
	br(L, done, sp);
	set_cur(L, done);
	return vreg(result, t_bool);
}

/* push(v) onto the array at h, on stack k (§7): the length, the max and
 * limit checks, the top past the new element (first: the slot is the
 * array's before anything is built in it), the element built in place,
 * the length. */
static uint32_t ds_push_slot(struct lower *L, uint32_t h, int k, uint32_t max, struct val *len,
			     span sp)
{
	struct type *u16 = ds_tty(L), *et = rty(L, h)->a->a;
	type_layout(et);
	uint32_t sz = ds_align(et->size, et->align);
	const struct ds_info *ds = L->p->stacks;
	/* A generic element's stride first becomes known here. Check it
	 * before forming offsets, including on targets with a 16-bit usize. */
	if (ds && k >= 0 && (uint32_t)k < ds->ns && ds->s[k].checked &&
	    ds->has_region && sz > ds->s[k].share) {
		error_at(sp, "one element takes %u bytes, more than data stack %d holds", sz, k);
		stop(L);
	}
	struct val n = len_of(L, h, sp);
	*len = n;
	if (max) {
		struct val mx = vimm(max, t_usize);
		check(L, IR_CHECK_LT, IRT_STACK, NULL, n, &mx, sp);
	} else if (target_is_host && sz == 0) {
		/* a host's length is a u32 (docs/host.md §13.1): the top's check
		 * or the guard bounds it, but for elements of no bytes, which
		 * never move the top */
		struct val mx = vimm(0xFFFFFFFFu, t_usize);
		check(L, IR_CHECK_LT, IRT_STACK, NULL, n, &mx, sp);
	} else if (TARGET_PTR_SIZE == 8 && L->p->stacks && L->p->stacks->reserved && k >= 0 &&
		   (uint32_t)k < L->p->stacks->ns &&
		   L->p->stacks->s[k].share / sz > rty(L, h)->a->len) {
		/* a reservation that holds more elements than the view's N */
		struct val mx = vimm(rty(L, h)->a->len, t_usize);
		check(L, IR_CHECK_LT, IRT_STACK, NULL, n, &mx, sp);
	}
	uint32_t a = elem_addr(L, h, n, sp);
	struct val ai = vreg(op1(L, IR_CAST, t_usize, vreg(a, NULL), sp), t_usize);
	uint32_t r = global(L, ds_region(L, sp), sp);
	struct val bi = vreg(op1(L, IR_CAST, t_usize, vreg(r, NULL), sp), t_usize);
	struct val o = vreg(op2(L, IR_SUB, t_usize, ai, bi, sp), t_usize);
	struct val o2 = vreg(op2(L, IR_ADD, t_usize, o, vimm(sz, t_usize), sp), t_usize);
	/* A generic stride can exceed the guard chosen before specialization. */
	if (ds_checked(L, k) || (ds && ds->reserved && sz > ds->guard)) {
		struct val lim = vimm(L->ir->ds_base[k] + L->ir->ds_share[k], t_usize);
		check(L, IR_CHECK_LE, IRT_STACK, NULL, o2, &lim, sp);
	}
	struct val o16 = t_usize == u16 ? o2 : vreg(op1(L, IR_CAST, u16, o2, sp), u16);
	ds_grow(L, k, global(L, ds_top(L, k, sp), sp), o16, sp);
	return a;
}

/* push(v) of a scalar v already evaluated (an extend's loop, §8.1). */
static void ds_push_val(struct lower *L, uint32_t h, int k, uint32_t max, struct val v, span sp)
{
	struct val n;
	uint32_t a = ds_push_slot(L, h, k, max, &n, sp);
	store(L, a, v, sp);
	set_len(L, h, vreg(op2(L, IR_ADD, t_usize, n, vimm(1, t_usize), sp), t_usize), sp);
}

static void ds_push(struct lower *L, uint32_t h, int k, uint32_t max, struct node *arg,
		    struct decl *root, span sp)
{
	struct type *et = rty(L, h)->a->a;
	type_layout(et);
	int scalar = ir_is_scalar(norm(et));
	struct val v = scalar ? rv(L, arg, et) : vnone();
	if (scalar && v.kind == V_MEM)
		v = coerce(L, v, et, sp);
	if (scalar) {
		ds_push_val(L, h, k, max, v, sp);
		return;
	}
	struct val n;
	uint32_t a = ds_push_slot(L, h, k, max, &n, sp);
	if (root && mentions(arg, root)) {
		uint32_t tmp = temp(L, et, NULL, sp);
		into(L, arg, tmp, et);
		mcopy(L, a, tmp, et, sp);
	} else {
		into(L, arg, a, et);
	}
	set_len(L, h, vreg(op2(L, IR_ADD, t_usize, n, vimm(1, t_usize), sp), t_usize), sp);
}

/* The most bytes an extend of a known count copies without a loop. */
#define COPY_UNROLL 64

/* The w bytes at src + off copied to dst + off (usize addresses, w 1, 2, 4
 * or 8): one load and one store of an integer of w bytes, at any
 * alignment (an extend's copy on a host, §8.1). */
static void copy_word(struct lower *L, struct val dst, struct val src, struct val off, uint32_t w,
		      int space, span sp)
{
	struct type *it = t_uint_bits(w * 8);
	struct val sa = off.kind == V_IMM && !off.imm ? src
		: vreg(op2(L, IR_ADD, t_usize, src, off, sp), t_usize);
	struct val da = off.kind == V_IMM && !off.imm ? dst
		: vreg(op2(L, IR_ADD, t_usize, dst, off, sp), t_usize);
	uint32_t from = op1(L, IR_CAST, ref_to(L, it, space, 0), sa, sp);
	uint32_t to = op1(L, IR_CAST, ref_to(L, it, IRS_RAM, 1), da, sp);
	store(L, to, vreg(load(L, from, sp), it), sp);
}

/* The bytes [0, n) of src copied to dst, upward (§8.1): 8 at a time while
 * more than 8 are left, then the last 8 (overlapping what is copied); 8
 * to 16, the first 8 and the last 8; under 8, the first and the last 4, 2
 * or 1 the same way. Every store
 * starts at or below the end of the one before, so a copy past the end of
 * a reservation stores into its guard before it stores beyond it. */
static void copy_up(struct lower *L, struct val dst, struct val src, struct val n, int space,
		    span sp)
{
	if (L->p->host_mf && L->p->host_mf->arch == HOST_ARCH_WASM32) {
		struct ir_opnd args[] = {opnd(dst), opnd(src), opnd(n)};
		intrinsic(L, IRI_WASM_MOVE, NULL, NULL, args, 3, IR_NONE, sp);
		return;
	}
	if (n.kind == V_IMM && n.imm >= 0 && n.imm <= COPY_UNROLL) {
		/* a known count (`xs.extend(b"…")`): the same words, unrolled */
		uint64_t c = (uint64_t)n.imm, o = 0;
		uint32_t w = c >= 8 ? 8 : c >= 4 ? 4 : c >= 2 ? 2 : 1;
		for (; c && o + w < c; o += w)
			copy_word(L, dst, src, vimm((int64_t)o, t_usize), w, space, sp);
		if (c)
			copy_word(L, dst, src, vimm((int64_t)(c - w), t_usize), w, space, sp);
		return;
	}
	uint32_t done = new_block(L);
	for (uint32_t w = 8; w >= 1; w /= 2) {
		uint32_t big = new_block(L), next = new_block(L);
		cbr(L, vreg(op2(L, IR_GE, t_bool, n, vimm(w, t_usize), sp), t_bool), big, next, sp);
		set_cur(L, big);
		struct val last = vreg(op2(L, IR_SUB, t_usize, n, vimm(w, t_usize), sp), t_usize);
		if (w == 8) {
			/* 8 to 16 bytes: the first 8 and the last 8, no loop */
			uint32_t two = new_block(L), many = new_block(L);
			cbr(L, vreg(op2(L, IR_LE, t_bool, n, vimm(16, t_usize), sp), t_bool), two, many, sp);
			set_cur(L, two);
			copy_word(L, dst, src, vimm(0, t_usize), 8, space, sp);
			copy_word(L, dst, src, last, 8, space, sp);
			br(L, done, sp);
			set_cur(L, many);
			uint32_t i = new_reg(L, t_usize, NULL);
			copy_to(L, i, vimm(0, t_usize), sp);
			uint32_t head = new_block(L), body = new_block(L), tail = new_block(L);
			br(L, head, sp);
			set_cur(L, head);
			cbr(L, vreg(op2(L, IR_LT, t_bool, vreg(i, t_usize), last, sp), t_bool), body, tail,
			    sp);
			set_cur(L, body);
			copy_word(L, dst, src, vreg(i, t_usize), 8, space, sp);
			struct ir_opnd o[2] = {OR(i), OI(8)};
			struct ir_insn in = mk(IR_ADD, sp);
			in.dst = i;
			in.a = o;
			in.n = 2;
			emit(L, &in);
			br(L, head, sp);
			set_cur(L, tail);
		} else if (w > 1) {
			copy_word(L, dst, src, vimm(0, t_usize), w, space, sp);
		}
		copy_word(L, dst, src, last, w, space, sp);
		br(L, done, sp);
		set_cur(L, next);
	}
	br(L, done, sp);
	set_cur(L, done);
}

/* The slice an extend appends (§8.1), its address in *s; its length, an
 * immediate when a fixed array was made the slice (a literal, `&buf`). */
static struct val extend_src(struct lower *L, struct node *arg, uint32_t *s, span sp)
{
	struct type *st;
	*s = agg_addr(L, arg, &st);
	struct val n = len_of(L, *s, sp);
	if (n.kind == V_REG && L->f->blocks[L->cur].n >= 2) {
		const struct ir_block *b = &L->f->blocks[L->cur];
		const struct ir_insn *mk = &b->ins[b->n - 2];
		if (mk->op == IR_MKSLICE && mk->dst == *s && mk->a[1].kind == IRO_IMM &&
		    mk->a[2].kind == IRO_IMM && mk->a[2].imm >= mk->a[1].imm)
			n = vimm(mk->a[2].imm - mk->a[1].imm, t_usize);
	}
	return n;
}

/* extend(s) onto the capped array at a, of type t (§8.1): Some(()) with
 * all of s appended when it fits, else None and nothing appended. One
 * compare; the elements copied upward by copy_up on a host (no
 * --check-roots), else one by one. */
static struct val cap_extend(struct lower *L, uint32_t a, struct type *t, struct node *arg,
			     struct type *rt, struct dest *d, span sp)
{
	uint32_t s;
	struct val n = extend_src(L, arg, &s, sp);
	struct type *et = t->a;
	type_layout(et);
	uint32_t sz = ds_align(et->size, et->align);
	struct dest dd = need_dest(L, rt, d, sp);
	struct val len = len_of(L, a, sp);
	struct val room = vreg(op2(L, IR_SUB, t_usize, vimm(t->len, t_usize), len, sp), t_usize);
	uint32_t fits = op2(L, IR_LE, t_bool, n, room, sp);
	uint32_t pb = new_block(L), nb = new_block(L), join = new_block(L);
	cbr(L, vreg(fits, t_bool), pb, nb, sp);
	set_cur(L, pb);
	if (target_is_host && !L->p->check_roots && sz) {
		struct val ai = vreg(op1(L, IR_CAST, t_usize, vreg(elem_addr(L, a, len, sp), NULL), sp),
				     t_usize);
		struct val si = vreg(op1(L, IR_CAST, t_usize,
					 vreg(elem_addr(L, s, vimm(0, t_usize), sp), NULL), sp), t_usize);
		struct val bytes = sz == 1 ? n
			: vreg(op2(L, IR_MUL, t_usize, n, vimm(sz, t_usize), sp), t_usize);
		copy_up(L, ai, si, bytes, rsp(rty(L, s)), sp);
	} else {
		uint32_t i = new_reg(L, t_usize, NULL);
		copy_to(L, i, vimm(0, t_usize), sp);
		uint32_t head = new_block(L), body = new_block(L), exit = new_block(L);
		br(L, head, sp);
		set_cur(L, head);
		cbr(L, vreg(op2(L, IR_LT, t_bool, vreg(i, t_usize), n, sp), t_bool), body, exit, sp);
		set_cur(L, body);
		struct val v = vreg(load(L, elem_addr(L, s, vreg(i, t_usize), sp), sp), et);
		struct val at = vreg(op2(L, IR_ADD, t_usize, len, vreg(i, t_usize), sp), t_usize);
		store(L, elem_addr(L, a, at, sp), v, sp);
		struct ir_opnd o[2] = {OR(i), OI(1)};
		struct ir_insn in = mk(IR_ADD, sp);
		in.dst = i;
		in.a = o;
		in.n = 2;
		emit(L, &in);
		br(L, head, sp);
		set_cur(L, exit);
	}
	set_len(L, a, vreg(op2(L, IR_ADD, t_usize, len, n, sp), t_usize), sp);
	set_tag(L, dd.reg, 1, sp);
	br(L, join, sp);
	set_cur(L, nb);
	set_tag(L, dd.reg, 0, sp);
	br(L, join, sp);
	set_cur(L, join);
	return dest_val(&dd);
}

/* extend(s) onto the array at h, on stack k (docs/stacks.md §8.1): the
 * slice's elements appended in order. On a host whose stacks are
 * reservations (and no --check-roots build, whose stores are each checked)
 * one copy: the length and max checks a push makes, for all of them at
 * once, the top past the last, the bytes copied upward (copy_up), the
 * length. Elsewhere a loop of pushes, each with its own checks, as
 * `for b in s { xs.push(b) }`. */
static void ds_extend(struct lower *L, uint32_t h, int k, uint32_t max, struct node *arg, span sp)
{
	struct type *u16 = ds_tty(L), *et = rty(L, h)->a->a;
	type_layout(et);
	uint32_t sz = ds_align(et->size, et->align);
	uint32_t s;
	struct val n = extend_src(L, arg, &s, sp);
	const struct ds_info *ds = L->p->stacks;
	int wasm = L->p->host_mf && L->p->host_mf->arch == HOST_ARCH_WASM32;
	if (!ds || (!ds->reserved && !wasm) || L->p->check_roots || !sz) {
		uint32_t i = new_reg(L, t_usize, NULL);
		copy_to(L, i, vimm(0, t_usize), sp);
		uint32_t head = new_block(L), body = new_block(L), exit = new_block(L);
		br(L, head, sp);
		set_cur(L, head);
		cbr(L, vreg(op2(L, IR_LT, t_bool, vreg(i, t_usize), n, sp), t_bool), body, exit, sp);
		set_cur(L, body);
		struct val v = vreg(load(L, elem_addr(L, s, vreg(i, t_usize), sp), sp), et);
		ds_push_val(L, h, k, max, v, sp);
		struct ir_opnd o[2] = {OR(i), OI(1)};
		struct ir_insn in = mk(IR_ADD, sp);
		in.dst = i;
		in.a = o;
		in.n = 2;
		emit(L, &in);
		br(L, head, sp);
		set_cur(L, exit);
		return;
	}
	struct val len = len_of(L, h, sp);
	uint32_t vn = rty(L, h)->a->len;
	if (max || (k >= 0 && (uint32_t)k < ds->ns && ds->s[k].share / sz > vn)) {
		/* the max, or the view's N when the reservation holds more: n
		 * at most what is left (len is at most it) */
		struct val room = vreg(op2(L, IR_SUB, t_usize, vimm(max ? max : vn, t_usize), len, sp),
				       t_usize);
		check(L, IR_CHECK_LE, IRT_STACK, NULL, n, &room, sp);
	}
	uint32_t a = elem_addr(L, h, len, sp);
	struct val ai = vreg(op1(L, IR_CAST, t_usize, vreg(a, NULL), sp), t_usize);
	uint32_t r = global(L, ds_region(L, sp), sp);
	struct val bi = vreg(op1(L, IR_CAST, t_usize, vreg(r, NULL), sp), t_usize);
	struct val bytes = sz == 1 ? n : vreg(op2(L, IR_MUL, t_usize, n, vimm(sz, t_usize), sp), t_usize);
	struct val o = vreg(op2(L, IR_SUB, t_usize, ai, bi, sp), t_usize);
	if (wasm) {
		/* No guard pages. Check n in elements before using bytes:
		 * the product alone could have wrapped on wasm32. */
		struct val limit = vimm(L->ir->ds_base[k] + L->ir->ds_share[k], t_usize);
		struct val left = vreg(op2(L, IR_SUB, t_usize, limit, o, sp), t_usize);
		if (sz > 1)
			left = vreg(op2(L, IR_DIV, t_usize, left, vimm(sz, t_usize), sp), t_usize);
		check(L, IR_CHECK_LE, IRT_STACK, NULL, n, &left, sp);
	}
	struct val o2 = vreg(op2(L, IR_ADD, t_usize, o, bytes, sp), t_usize);
	struct val o16 = t_usize == u16 ? o2 : vreg(op1(L, IR_CAST, u16, o2, sp), u16);
	ds_grow(L, k, global(L, ds_top(L, k, sp), sp), o16, sp);
	uint32_t src = elem_addr(L, s, vimm(0, t_usize), sp);
	struct val si = vreg(op1(L, IR_CAST, t_usize, vreg(src, NULL), sp), t_usize);
	copy_up(L, ai, si, bytes, rsp(rty(L, s)), sp);
	set_len(L, h, vreg(op2(L, IR_ADD, t_usize, len, n, sp), t_usize), sp);
}

/* The initial value of a growing array (§2): [], a literal, a string. */
static void ds_init(struct lower *L, uint32_t h, int k, uint32_t max, struct node *init,
		    struct decl *d, span sp)
{
	init = unparen(init);
	if (!init || (init->kind == N_ARRAY && !init->n))
		return;
	if (init->kind == N_ARRAY && d && is_seq(d->ty)) {  /* docs/enums.md §8 */
		struct type *st = seq_sub(L, d->ty);
		uint32_t bv = seq_view(L, h, sp);
		for (uint32_t i = 0; i < init->n; i++)
			seq_push(L, bv, st, k, max, init->list[i], NULL, NULL, init->list[i]->sp);
		return;
	}
	if (init->kind == N_ARRAY) {
		for (uint32_t i = 0; i < init->n; i++)
			ds_push(L, h, k, max, init->list[i], d, init->list[i]->sp);
		return;
	}
	if (init->kind == N_STRING || init->kind == N_BYTES) {
		/* the bytes copied from flash in one go, the top past them */
		uint32_t len;
		struct ir_static *str = string_static(L, init, &len);
		if (!len)
			return;
		struct type *u16 = ds_tty(L), *bt = t_array(t_u8, ARR_FIXED, len, NULL);
		uint32_t a = elem_addr(L, h, vimm(0, t_usize), sp);
		struct val ai = vreg(op1(L, IR_CAST, t_usize, vreg(a, NULL), sp), t_usize);
		uint32_t r = global(L, ds_region(L, sp), sp);
		struct val bi = vreg(op1(L, IR_CAST, t_usize, vreg(r, NULL), sp), t_usize);
		struct val o = vreg(op2(L, IR_SUB, t_usize, ai, bi, sp), t_usize);
		struct val o2 = vreg(op2(L, IR_ADD, t_usize, o, vimm(len, t_usize), sp), t_usize);
		if (max && len > max)
			unsupported(L, sp, "a string longer than the max = of the array it starts");
		if (ds_checked(L, k)) {
			struct val lim = vimm(L->ir->ds_base[k] + L->ir->ds_share[k], t_usize);
			check(L, IR_CHECK_LE, IRT_STACK, NULL, o2, &lim, sp);
		}
		struct val o16 = t_usize == u16 ? o2 : vreg(op1(L, IR_CAST, u16, o2, sp), u16);
		ds_grow(L, k, global(L, ds_top(L, k, sp), sp), o16, sp);
		uint32_t dst = op1(L, IR_CAST, ref_to(L, bt, IRS_RAM, 1), vreg(a, NULL), sp);
		uint32_t src = op1(L, IR_CAST, ref_to(L, bt, IRS_FLASH, 0),
				   vreg(global(L, str, sp), NULL), sp);
		mcopy(L, dst, src, bt, sp);
		set_len(L, h, vimm(len, t_usize), sp);
		(void)d;
		return;
	}
	if (init->kind == N_ARRAY_REPEAT) {
		/* ds_push constructs aggregates directly in each new slot. */
		struct val cnt = rv(L, init->b, t_usize);
		uint32_t i = new_reg(L, t_usize, NULL);
		copy_to(L, i, vimm(0, t_usize), sp);
		uint32_t head = new_block(L), body = new_block(L), exit = new_block(L);
		br(L, head, sp);
		set_cur(L, head);
		cbr(L, vreg(op2(L, IR_LT, t_bool, vreg(i, t_usize), cnt, sp), t_bool), body, exit, sp);
		set_cur(L, body);
		ds_push(L, h, k, max, init->a, d, sp);
		struct ir_opnd o[2] = {OR(i), OI(1)};
		struct ir_insn in = mk(IR_ADD, sp);
		in.dst = i;
		in.a = o;
		in.n = 2;
		emit(L, &in);
		br(L, head, sp);
		set_cur(L, exit);
		return;
	}
	unsupported(L, sp, "this initial value of a growing array");
}

/* ---- 7b. the variable mode (docs/enums.md §8) -------------------------------
 * A sequential array keeps its own type in the IR ([E..; ..N], a growing
 * one's [E..; ..65535], a slice &[E..]): laid out as [u8; ..N], its length
 * counts bytes and element 0 is its first element. Elsewhere it is reached
 * through its bytes view (a cast to [u8; ..N]); an element is a &S E..,
 * read with get_tag and payload, stepped over with next_variant. */

/* The sequential array type t names, with the frame's type arguments. */
static struct type *seq_sub(struct lower *L, struct type *t)
{
	struct frame *F = L->fr;
	t = strip_refs(t);
	if (F && F->ntargs && t)
		t = subst(t, F->gens, F->targs, F->ntargs);
	return t;
}

/* The bytes view of the [E..; ..N] at a. */
static uint32_t seq_view(struct lower *L, uint32_t a, span sp)
{
	struct type *at = rty(L, a);
	if (!is_seq(at->a))
		return a;
	struct type *bt = t_array(t_u8, ARR_CAP, at->a->len, NULL);
	return op1(L, IR_CAST, ref_to(L, bt, rsp(at), at->sub & REF_MUT), vreg(a, at), sp);
}

/* The element at byte offset off of the bytes view h, a reference to e. */
static uint32_t seq_at(struct lower *L, uint32_t h, struct val off, struct type *e, int mut,
		       span sp)
{
	struct type *ht = rty(L, h);
	uint32_t b = elem_addr(L, h, off, sp);
	return op1(L, IR_CAST, ref_to(L, e, rsp(ht), mut && (ht->sub & REF_MUT)), vreg(b, NULL), sp);
}

/* The element after the one at p (docs/ir.md §2). */
static uint32_t next_variant(struct lower *L, uint32_t p, span sp)
{
	struct type *pt = rty(L, p);
	struct ir_opnd o = OR(p);
	struct ir_insn in = mk(IR_NEXT_VARIANT, sp);
	in.space = (uint8_t)rsp(pt);
	in.dst = new_reg(L, pt, NULL);
	in.a = &o;
	in.n = 1;
	emit(L, &in);
	return in.dst;
}

/* Writes variant k at e (a &ram E..): built by arg, which writes it out,
 * or (arg NULL) copied field by field from the fixed-mode value at src. */
static void seq_write(struct lower *L, uint32_t e, struct type *ev, uint32_t k, struct node *arg,
		      uint32_t src, span sp)
{
	if (arg) {
		into(L, arg, e, ev);
		return;
	}
	set_tag(L, e, k, sp);
	struct node *en = struct_node(ev);
	struct type *st = rty(L, src)->a;
	for (uint32_t j = 0; j < en->list[k]->n; j++) {
		struct type *ft = payload_type(st, k, j);
		if (ft->kind == TY_UNIT)
			continue;
		uint32_t fa = payload_addr(L, src, k, j, sp), da = payload_addr(L, e, k, j, sp);
		if (ir_is_scalar(norm(ft)))
			store(L, da, vreg(load(L, fa, sp), NULL), sp);
		else
			mcopy(L, da, fa, ft, sp);
	}
}

/* Pushes variant k (written by arg, or copied from src) onto the
 * sequential array whose bytes view is at h: onto a [E..; ..N] (stack <
 * 0) when it fits, the Option<()> at res saying whether it did; onto
 * data stack `stack` with its checks (docs/stacks.md §7, in bytes). */
static void seq_push_k(struct lower *L, uint32_t h, struct type *ev, int stack, uint32_t max,
		       uint32_t k, struct node *arg, uint32_t src, uint32_t res, span sp)
{
	struct type *u16 = ds_tty(L);
	uint32_t sz = type_variant_size(ev, k);
	struct val n = len_of(L, h, sp);
	if (stack < 0) {
		uint32_t cap = rty(L, h)->a->len;
		uint32_t yes = new_block(L), no = new_block(L), join = new_block(L);
		struct val fits = sz > cap ? vimm(0, t_bool)
			: vreg(op2(L, IR_LE, t_bool, n, vimm(cap - sz, t_usize), sp), t_bool);
		cbr(L, fits, yes, no, sp);
		set_cur(L, yes);
		seq_write(L, seq_at(L, h, n, ev, 1, sp), ev, k, arg, src, sp);
		set_len(L, h, vreg(op2(L, IR_ADD, t_usize, n, vimm(sz, t_usize), sp), t_usize), sp);
		set_tag(L, res, 1, sp);
		br(L, join, sp);
		set_cur(L, no);
		set_tag(L, res, 0, sp);
		br(L, join, sp);
		set_cur(L, join);
		return;
	}
	if (max) {  /* max = counts bytes; the check names it (opt.c, its reason) */
		struct val mx = vimm(sz > max ? 0 : max - sz, t_usize);
		check(L, sz > max ? IR_CHECK_LT : IR_CHECK_LE, IRT_STACK, NULL, n, &mx, sp);
		struct ir_block *bb = &L->f->blocks[L->cur];
		bb->ins[bb->n - 1].name = aprintf(L, "%u", max);
	}
	uint32_t a = elem_addr(L, h, n, sp);
	struct val ai = vreg(op1(L, IR_CAST, t_usize, vreg(a, NULL), sp), t_usize);
	uint32_t r = global(L, ds_region(L, sp), sp);
	struct val bi = vreg(op1(L, IR_CAST, t_usize, vreg(r, NULL), sp), t_usize);
	struct val o = vreg(op2(L, IR_SUB, t_usize, ai, bi, sp), t_usize);
	struct val o2 = vreg(op2(L, IR_ADD, t_usize, o, vimm(sz, t_usize), sp), t_usize);
	if (ds_checked(L, stack)) {
		struct val lim = vimm(L->ir->ds_base[stack] + L->ir->ds_share[stack], t_usize);
		check(L, IR_CHECK_LE, IRT_STACK, NULL, o2, &lim, sp);
	}
	struct val o16 = t_usize == u16 ? o2 : vreg(op1(L, IR_CAST, u16, o2, sp), u16);
	ds_grow(L, stack, global(L, ds_top(L, stack, sp), sp), o16, sp);
	uint32_t e = op1(L, IR_CAST, ref_to(L, ev, IRS_RAM, 1), vreg(a, NULL), sp);
	seq_write(L, e, ev, k, arg, src, sp);
	set_len(L, h, vreg(op2(L, IR_ADD, t_usize, n, vimm(sz, t_usize), sp), t_usize), sp);
}

/* push(arg) onto the sequential array of type st whose bytes view is at
 * h (§3): the variant arg writes out, or the tag of the fixed-mode value
 * it gives tested variant by variant. */
static struct val seq_push(struct lower *L, uint32_t h, struct type *st, int stack, uint32_t max,
			   struct node *arg, struct type *rt, struct dest *d, span sp)
{
	struct type *ev = st->a, *fe = t_fixed_of(ev);
	struct dest dd = {0, 0, NULL};
	if (stack < 0)
		dd = need_dest(L, rt, d, sp);
	uint32_t res = stack < 0 ? dd.reg : IR_NONE;
	int k = written_variant(arg, fe);
	if (k >= 0) {
		seq_push_k(L, h, ev, stack, max, (uint32_t)k, arg, IR_NONE, res, sp);
	} else {
		uint32_t tmp = temp(L, fe, NULL, sp);
		into(L, arg, tmp, fe);
		uint32_t tag = get_tag(L, tmp, sp), join = new_block(L), nv = type_variant_count(ev);
		struct type *tt = rty(L, tag);
		for (uint32_t j = 0; j < nv; j++) {
			uint32_t next = IR_NONE;
			if (j + 1 < nv) {  /* the last variant is what remains */
				uint32_t hit = new_block(L);
				next = new_block(L);
				cbr(L, vreg(op2(L, IR_EQ, t_bool, vreg(tag, tt), vimm(tag_of(fe, j), tt), sp),
					    t_bool), hit, next, sp);
				set_cur(L, hit);
			}
			seq_push_k(L, h, ev, stack, max, j, NULL, tmp, res, sp);
			br(L, join, sp);
			if (next != IR_NONE)
				set_cur(L, next);
		}
		set_cur(L, join);
	}
	return stack < 0 ? dest_val(&dd) : vnone();
}

/* The literal [E.A { … }, E.B, …] of a sequential array, at dest d:
 * the variants one after another (each written out, check.c). */
static struct val seq_lit(struct lower *L, struct node *x, struct type *st, struct dest *d)
{
	span sp = x->sp;
	struct dest dd = need_dest(L, st, d, sp);
	uint32_t h = seq_view(L, dd.reg, sp), off = 0;
	struct type *fe = t_fixed_of(st->a);
	for (uint32_t i = 0; i < x->n; i++) {
		int k = written_variant(x->list[i], fe);
		if (k < 0)
			unsupported(L, x->list[i]->sp, "this element of a sequential array's literal");
		seq_write(L, seq_at(L, h, vimm(off, t_usize), st->a, 1, sp), st->a, (uint32_t)k,
			  x->list[i], IR_NONE, sp);
		off += type_variant_size(st->a, (uint32_t)k);
	}
	set_len(L, h, vimm(off, t_usize), sp);
	return dest_val(&dd);
}

/* ---- 8. expressions ------------------------------------------------------ */

static struct val block(struct lower *L, struct node *x, struct dest *d);
static void pat(struct lower *L, struct node *p, struct val v, struct type *t, uint32_t fail);
static struct val call(struct lower *L, struct node *x, struct dest *d, int mode);

/* A call; a spawn, whose Result<Handle<T>, Busy<f>> it writes in place
 * (the async pass fills it, docs/async.md §6); `await spawn`, whose
 * handle it gives. */
enum { M_CALL, M_SPAWN, M_WAIT };

/* Folds an operation on two untyped integers, as comptime would. */
static int64_t fold_int(struct lower *L, int op, int64_t a, int64_t b, span sp)
{
	switch (op) {
	case TOK_PLUS: case TOK_PLUS_WRAP: return (int64_t)((uint64_t)a + (uint64_t)b);
	case TOK_MINUS: case TOK_MINUS_WRAP: return (int64_t)((uint64_t)a - (uint64_t)b);
	case TOK_STAR: case TOK_STAR_WRAP: return (int64_t)((uint64_t)a * (uint64_t)b);
	case TOK_SLASH: case TOK_PERCENT:
		if (b == 0) {
			error_at(sp, "division by zero");
			stop(L);
		}
		return op == TOK_SLASH ? a / b : a % b;
	case TOK_AMP: return a & b;
	case TOK_PIPE: return a | b;
	case TOK_CARET: return a ^ b;
	case TOK_SHL: return b >= 0 && b < 63 ? (int64_t)((uint64_t)a << b) : 0;
	case TOK_SHR: return b >= 0 && b < 63 ? a >> b : 0;
	case TOK_EQ_EQ: return a == b;
	case TOK_BANG_EQ: return a != b;
	case TOK_LT: return a < b;
	case TOK_LT_EQ: return a <= b;
	case TOK_GT: return a > b;
	case TOK_GT_EQ: return a >= b;
	default:
		unsupported(L, sp, "'%s' on untyped integers", tok_spelling(op));
		return 0;
	}
}

static int arith_op(int op)
{
	switch (op) {
	case TOK_PLUS: case TOK_PLUS_WRAP: case TOK_PLUS_TRY: return IR_ADD;
	case TOK_MINUS: case TOK_MINUS_WRAP: case TOK_MINUS_TRY: return IR_SUB;
	case TOK_STAR: case TOK_STAR_WRAP: case TOK_STAR_TRY: return IR_MUL;
	case TOK_SLASH: return IR_DIV;
	case TOK_PERCENT: return IR_REM;
	case TOK_AMP: return IR_AND;
	case TOK_PIPE: return IR_OR;
	case TOK_CARET: return IR_XOR;
	case TOK_SHL: return IR_SHL;
	case TOK_SHR: return IR_SHR;
	case TOK_EQ_EQ: return IR_EQ;
	case TOK_BANG_EQ: return IR_NE;
	case TOK_LT: return IR_LT;
	case TOK_LT_EQ: return IR_LE;
	case TOK_GT: return IR_GT;
	case TOK_GT_EQ: return IR_GE;
	default: return -1;
	}
}

/* a op b on t, with the check the operator needs (§2, checks). */
static struct val arith(struct lower *L, int op, struct type *t, struct val a, struct val b,
			span sp)
{
	int iop = arith_op(op);
	if (iop < 0)
		unsupported(L, sp, "operator '%s'", tok_spelling(op));
	if (t->kind == TY_FLOAT) {  /* f32: IEEE arithmetic, no checks (§2.6) */
		if (iop != IR_ADD && iop != IR_SUB && iop != IR_MUL && iop != IR_DIV)
			unsupported(L, sp, "operator '%s' on %s", tok_spelling(op), tys(t));
		return vreg(op2(L, iop, t, a, b, sp), t);
	}
	int checked = op == TOK_PLUS || op == TOK_MINUS || op == TOK_STAR;
	if (a.kind == V_IMM && b.kind == V_IMM && t->kind == TY_UNITQ && (iop == IR_ADD || iop == IR_SUB)) {
		int64_t r = iop == IR_ADD ? a.imm + b.imm : a.imm - b.imm;
		if (fits(t, r))
			return vimm(r, t);
	}
	if (a.kind == V_IMM && b.kind == V_IMM && t->kind == TY_INT && t->bits < 64 &&
	    !((iop == IR_DIV || iop == IR_REM) && b.imm == 0) &&
	    !((iop == IR_SHL || iop == IR_SHR) && (b.imm < 0 || b.imm >= t->bits))) {
		/* Both known: the value, when it cannot trap. */
		int64_t r = fold_int(L, op == TOK_PLUS_WRAP ? TOK_PLUS : op == TOK_MINUS_WRAP ? TOK_MINUS
				     : op == TOK_STAR_WRAP ? TOK_STAR : op, a.imm, b.imm, sp);
		if (!checked || fits(t, r)) {
			uint64_t m = (UINT64_C(1) << t->bits) - 1;
			r = (int64_t)((uint64_t)r & m);
			if ((t->flags & INT_SIGNED) && (r >> (t->bits - 1)) & 1)
				r -= (int64_t)(UINT64_C(1) << t->bits);
			return vimm(r, t);
		}
	}
	if (checked)
		check(L, iop == IR_ADD ? IR_CHECK_ADD : iop == IR_SUB ? IR_CHECK_SUB : IR_CHECK_MUL,
		      IRT_OVERFLOW, t, a, &b, sp);
	if ((iop == IR_DIV || iop == IR_REM) &&
	    !(b.kind == V_IMM && b.imm != 0 && (!(t->flags & INT_SIGNED) || b.imm != -1)))
		check(L, IR_CHECK_DIV, IRT_DIV_ZERO, t, a, &b, sp);
	if ((iop == IR_SHL || iop == IR_SHR) && !(b.kind == V_IMM && b.imm >= 0 && b.imm < t->bits))
		check(L, IR_CHECK_SHIFT, IRT_SHIFT, t, b, NULL, sp);
	return vreg(op2(L, iop, t, a, b, sp), t);
}

/* Structural equality of the values at pa and pb of type t (docs/ir.md
 * §2, "Equality of aggregates"): branches to yes when they are equal,
 * else to no. A scalar compares its loaded values; a struct or tuple its
 * fields in order; an enum, Option or Result its tags, then, when they
 * are the same variant, that variant's payload fields. References,
 * slices, Str and arrays inside are not compared (an error). The depth
 * is the type's nesting, bounded by EQ_MAX_DEPTH. */
#define EQ_MAX_DEPTH 16
static void eq_at(struct lower *L, uint32_t pa, uint32_t pb, struct type *t, uint32_t yes,
		  uint32_t no, span sp, int depth)
{
	t = norm(t);
	if (depth > EQ_MAX_DEPTH) {
		unsupported(L, sp, "comparing values nested deeper than EQ_MAX_DEPTH (%d)", EQ_MAX_DEPTH);
		br(L, no, sp);
		return;
	}
	if (t->kind == TY_UNIT) {
		br(L, yes, sp);
		return;
	}
	if (ir_is_scalar(t) && t->kind != TY_REF && t->kind != TY_OPAQUE) {
		uint32_t a = load(L, pa, sp), b = load(L, pb, sp);
		cbr(L, vreg(op2(L, IR_EQ, t_bool, vreg(a, t), vreg(b, t), sp), t_bool), yes, no, sp);
		return;
	}
	if (t->kind == TY_STRUCT || t->kind == TY_TUPLE) {
		struct node *s = t->kind == TY_STRUCT ? struct_node(t) : NULL;
		uint32_t nf = 0;
		for (uint32_t i = 0; s && i < s->n; i++)
			nf += s->list[i]->kind == N_FIELD;
		if (!s)
			nf = t->n;
		for (uint32_t i = 0, k = 0; k < nf; i++) {
			if (s && s->list[i]->kind != N_FIELD)
				continue;
			struct type *ft = s ? field_type(t, s->list[i]) : t->list[k];
			const char *fname = s ? s->list[i]->name : NULL;
			uint32_t next = k + 1 < nf ? new_block(L) : yes;
			uint32_t fa = field_addr(L, pa, k, fname, ft, sp);
			uint32_t fb = field_addr(L, pb, k, fname, ft, sp);
			eq_at(L, fa, fb, ft, next, no, sp, depth + 1);
			if (k + 1 < nf)
				set_cur(L, next);
			k++;
		}
		if (!nf)
			br(L, yes, sp);
		return;
	}
	if (t->kind == TY_ENUM || t->kind == TY_OPTION || t->kind == TY_RESULT) {
		struct node *e = t->kind == TY_ENUM ? struct_node(t) : NULL;
		uint32_t nvar = e ? e->n : 2;
		uint32_t ta = get_tag(L, pa, sp), tb = get_tag(L, pb, sp);
		struct type *tt = rty(L, ta);
		uint32_t same = new_block(L);
		cbr(L, vreg(op2(L, IR_EQ, t_bool, vreg(ta, tt), vreg(tb, tt), sp), t_bool), same, no, sp);
		set_cur(L, same);
		for (uint32_t v = 0; v < nvar; v++) {
			uint32_t nf = e ? e->list[v]->n : t->kind == TY_OPTION ? v : 1;
			int any = 0;
			for (uint32_t k = 0; k < nf; k++)
				any |= norm(payload_type(t, v, k))->kind != TY_UNIT;
			if (!any)
				continue;
			uint32_t hit = new_block(L), miss = new_block(L);
			cbr(L, vreg(op2(L, IR_EQ, t_bool, vreg(ta, tt), vimm(tag_of(t, v), tt), sp), t_bool),
			    hit, miss, sp);
			set_cur(L, hit);
			for (uint32_t k = 0; k < nf; k++) {
				struct type *ft = payload_type(t, v, k);
				uint32_t next = k + 1 < nf ? new_block(L) : yes;
				uint32_t fa = payload_addr(L, pa, v, k, sp);
				uint32_t fb = payload_addr(L, pb, v, k, sp);
				eq_at(L, fa, fb, ft, next, no, sp, depth + 1);
				if (k + 1 < nf)
					set_cur(L, next);
			}
			set_cur(L, miss);
		}
		br(L, yes, sp);   /* the same variant, and it carries nothing to compare */
		return;
	}
	unsupported(L, sp, "comparing %s values", tys(t));
	br(L, no, sp);
}

/* A struct, tuple, fixed array or enum key of collections.map (docs/stdlib.md),
 * walked scalar by scalar (its integers and bools, never its padding),
 * in acc's type: a u32, or a u64 when a scalar is wider than 32 bits (so
 * a key of small fields costs a 32-bit core no 64-bit arithmetic). eq (pb
 * names the other key): acc ORs in a ^ b, so the keys are equal when it
 * is 0. Else acc is the hash so far, h * K + a for each scalar a (the map
 * mixes the result as it mixes an integer key). At most KEY_MAX_LEAVES
 * scalars (the type checker's MAP_KEY_MAX_LEAVES), nested at most
 * EQ_MAX_DEPTH deep. */
#define KEY_MAX_LEAVES 64
static int key_enum(const struct type *t)
{
	return (t->kind == TY_ENUM && !is_varenum(t)) || t->kind == TY_OPTION ||
	       t->kind == TY_RESULT;
}

/* The number of payload fields of variant v of the key enum t (e its
 * declaration, NULL for an Option or a Result). */
static uint32_t key_nfields(struct type *t, struct node *e, uint32_t v)
{
	return e ? e->list[v]->n : t->kind == TY_OPTION ? v : 1;
}

static int key_wide(struct type *t, int depth)
{
	t = norm(t);
	if (depth > EQ_MAX_DEPTH)
		return 0;
	if (t->kind == TY_INT)
		return t->bits > 32;
	if (t->kind == TY_ARRAY && t->sub == ARR_FIXED)
		return key_wide(t->a, depth + 1);
	struct node *s = t->kind == TY_STRUCT ? struct_node(t) : NULL;
	for (uint32_t i = 0; s && i < s->n; i++)
		if (s->list[i]->kind == N_FIELD && key_wide(field_type(t, s->list[i]), depth + 1))
			return 1;
	for (uint32_t i = 0; t->kind == TY_TUPLE && i < t->n; i++)
		if (key_wide(t->list[i], depth + 1))
			return 1;
	if (key_enum(t)) {   /* the tag is a u8 or a u16; the payloads may be wider */
		struct node *e = t->kind == TY_ENUM ? struct_node(t) : NULL;
		for (uint32_t v = 0; v < (e ? e->n : 2u); v++)
			for (uint32_t k = 0; k < key_nfields(t, e, v); k++)
				if (key_wide(payload_type(t, v, k), depth + 1))
					return 1;
	}
	return 0;
}

static struct val key_walk(struct lower *L, uint32_t pa, uint32_t pb, int eq, struct type *t,
			   struct val acc, span sp, int depth, uint32_t *leaves)
{
	struct type *w = acc.ty;
	t = norm(t);
	if (depth > EQ_MAX_DEPTH)
		unsupported(L, sp, "a map key nested deeper than EQ_MAX_DEPTH (%d)", EQ_MAX_DEPTH);
	if (map_int_key(t)) {
		if (++*leaves > KEY_MAX_LEAVES) {
			error_at(sp, "a map key of more than KEY_MAX_LEAVES (%d) integers and bools",
				 KEY_MAX_LEAVES);
			stop(L);
		}
		int first = acc.kind == V_IMM;
		struct val a = vreg(load(L, pa, sp), t);
		if (eq) {
			struct val b = vreg(load(L, pb, sp), t);
			struct val x;
			if (t->kind == TY_BOOL) {
				a = vreg(op1(L, IR_CAST, w, a, sp), w);
				b = vreg(op1(L, IR_CAST, w, b, sp), w);
				x = vreg(op2(L, IR_XOR, w, a, b, sp), w);
			} else {
				x = vreg(op2(L, IR_XOR, t, a, b, sp), t);
				if (t != w)
					x = vreg(op1(L, IR_CAST, w, x, sp), w);
			}
			return first ? x : vreg(op2(L, IR_OR, w, acc, x, sp), w);
		}
		if (t != w)
			a = vreg(op1(L, IR_CAST, w, a, sp), w);
		if (first)
			return a;
		int64_t k = w->bits > 32 ? (int64_t)0x9E3779B97F4A7C15ull : (int64_t)0x9E3779B9;
		struct val h = vreg(op2(L, IR_MUL, w, acc, vimm(k, w), sp), w);
		return vreg(op2(L, IR_ADD, w, h, a, sp), w);
	}
	if (t->kind == TY_ARRAY && t->sub == ARR_FIXED) {
		for (uint32_t i = 0; i < t->len; i++) {
			uint32_t before = *leaves;
			uint32_t ea = elem_addr(L, pa, vimm(i, t_usize), sp);
			uint32_t eb = eq ? elem_addr(L, pb, vimm(i, t_usize), sp) : 0;
			acc = key_walk(L, ea, eb, eq, t->a, acc, sp, depth + 1, leaves);
			if (*leaves == before)   /* elements without scalars: nothing to walk */
				break;
		}
		return acc;
	}
	if (t->kind == TY_STRUCT || (t->kind == TY_TUPLE && !t->decl && !t->name)) {
		struct node *s = t->kind == TY_STRUCT ? struct_node(t) : NULL;
		uint32_t nf = s ? s->n : t->n;
		for (uint32_t i = 0, k = 0; i < nf; i++) {
			if (s && s->list[i]->kind != N_FIELD)
				continue;
			struct type *ft = s ? field_type(t, s->list[i]) : t->list[i];
			const char *fname = s ? s->list[i]->name : NULL;
			uint32_t fa = field_addr(L, pa, k, fname, ft, sp);
			uint32_t fb = eq ? field_addr(L, pb, k, fname, ft, sp) : 0;
			acc = key_walk(L, fa, fb, eq, ft, acc, sp, depth + 1, leaves);
			k++;
		}
		return acc;
	}
	/* A fixed-mode enum, an Option or a Result: the tag, then a switch on
	 * it to the active variant's payload, so neither another variant's
	 * bytes nor the padding are read. eq: r is the tags' a ^ b, nonzero
	 * when they differ (and the payloads are not looked at), else the
	 * payloads' OR of a ^ b. Else r is the hash with the tag folded in,
	 * then the active payload. The tag and the largest variant count
	 * towards the cap, as the type checker counts them. */
	if (key_enum(t)) {
		struct node *e = t->kind == TY_ENUM ? struct_node(t) : NULL;
		uint32_t nv = e ? e->n : 2;
		if (++*leaves > KEY_MAX_LEAVES) {
			error_at(sp, "a map key of more than KEY_MAX_LEAVES (%d) integers and bools",
				 KEY_MAX_LEAVES);
			stop(L);
		}
		uint32_t ta = get_tag(L, pa, sp);
		struct type *tt = rty(L, ta);
		struct val tag = vreg(ta, tt);
		struct val x = tag.ty != w ? vreg(op1(L, IR_CAST, w, tag, sp), w) : tag;
		struct val r0;
		uint32_t tb = 0;
		if (eq) {
			tb = get_tag(L, pb, sp);
			struct val b = vreg(tb, tt);
			if (b.ty != w)
				b = vreg(op1(L, IR_CAST, w, b, sp), w);
			r0 = vreg(op2(L, IR_XOR, w, x, b, sp), w);
		} else if (acc.kind == V_IMM) {
			r0 = x;
		} else {
			int64_t k = w->bits > 32 ? (int64_t)0x9E3779B97F4A7C15ull : (int64_t)0x9E3779B9;
			struct val h = vreg(op2(L, IR_MUL, w, acc, vimm(k, w), sp), w);
			r0 = vreg(op2(L, IR_ADD, w, h, x, sp), w);
		}
		int payloads = 0;
		for (uint32_t v = 0; v < nv && !payloads; v++)
			for (uint32_t k = 0; k < key_nfields(t, e, v); k++)
				payloads |= norm(payload_type(t, v, k))->kind != TY_UNIT;
		uint32_t base = *leaves, most = base;
		struct val r = r0;
		if (payloads) {
			uint32_t rr = new_reg(L, w, NULL), join = new_block(L);
			copy_to(L, rr, r0, sp);
			if (eq) {   /* different tags: r0 is nonzero, and that is the answer */
				uint32_t same = new_block(L);
				cbr(L, vreg(op2(L, IR_EQ, t_bool, vreg(ta, tt), vreg(tb, tt), sp),
					    t_bool), same, join, sp);
				set_cur(L, same);
			}
			for (uint32_t v = 0; v < nv; v++) {
				uint32_t nf = key_nfields(t, e, v);
				int any = 0;
				for (uint32_t k = 0; k < nf; k++)
					any |= norm(payload_type(t, v, k))->kind != TY_UNIT;
				if (!any)
					continue;
				uint32_t hit = new_block(L), miss = new_block(L);
				cbr(L, vreg(op2(L, IR_EQ, t_bool, vreg(ta, tt), vimm(tag_of(t, v), tt), sp),
					    t_bool), hit, miss, sp);
				set_cur(L, hit);
				*leaves = base;
				struct val pv = eq ? vimm(0, w) : r0;
				for (uint32_t k = 0; k < nf; k++) {
					struct type *ft = payload_type(t, v, k);
					if (norm(ft)->kind == TY_UNIT)
						continue;
					uint32_t fa = payload_addr(L, pa, v, k, sp);
					uint32_t fb = eq ? payload_addr(L, pb, v, k, sp) : 0;
					pv = key_walk(L, fa, fb, eq, ft, pv, sp, depth + 1, leaves);
				}
				if (*leaves > most)
					most = *leaves;
				if (pv.kind != V_IMM)
					copy_to(L, rr, pv, sp);
				else if (eq)   /* a payload without scalars: equal */
					copy_to(L, rr, vimm(0, w), sp);
				br(L, join, sp);
				set_cur(L, miss);
			}
			br(L, join, sp);   /* a variant that carries nothing: r0 stands */
			set_cur(L, join);
			r = vreg(rr, w);
		}
		*leaves = most;
		if (!eq || acc.kind == V_IMM)
			return r;
		return vreg(op2(L, IR_OR, w, acc, r, sp), w);
	}
	error_at(sp, "%s cannot be in a map's key: a struct, tuple, array or enum key holds only "
		 "integers, bools and such structs, tuples, arrays and fixed-mode enums "
		 "(docs/stdlib.md)", tys(t));
	stop(L);
	return acc;
}

/* ---- simd (docs/simd.md §4.4) ------------------------------------------- */

static uint32_t simd_l(struct lower *L, int op, struct type *t, struct ir_opnd *o, uint32_t n,
		       span sp)
{
	struct ir_insn in = mk(IR_INTRINSIC, sp);
	in.aux = IRI_SIMD;
	in.k = (uint32_t)op;
	in.name = simd_op_name(op);
	in.dst = new_reg(L, t, NULL);
	in.a = o;
	in.n = n;
	emit(L, &in);
	return in.dst;
}

/* Operand x of an operation on vectors of type v: a vector, or a lane
 * value splatted. */
static struct ir_opnd simd_operand(struct lower *L, struct node *x, struct type *v)
{
	struct type *t = norm(strip_refs(nty(L, x)));
	if (t->kind == TY_SIMD) {
		struct val a = rv(L, x, t);
		return opnd(a);
	}
	struct val a = rv(L, x, v->a);
	struct ir_opnd o = opnd(a);
	return OR(simd_l(L, SIMD_SPLAT, v, &o, 1, x->sp));
}

/* A shift count of v's lanes as a u32: checked below the width unless it
 * is an immediate below it (docs/ir.md §2 checks). */
static struct ir_opnd simd_count(struct lower *L, struct node *x, struct type *v)
{
	struct type *u32 = t_uint_bits(32);
	struct val n = index_val(L, x);
	if (n.kind == V_IMM) {
		if ((uint64_t)n.imm >= v->a->bits) {
			check(L, IR_CHECK_SHIFT, IRT_SHIFT, v->a, vimm(n.imm, t_usize), NULL, x->sp);
			return OI(0);
		}
		return OI(n.imm);
	}
	check(L, IR_CHECK_SHIFT, IRT_SHIFT, v->a, n, NULL, x->sp);
	return OR(op1(L, IR_CAST, u32, n, x->sp));
}

static int simd_binop(int op)
{
	switch (op) {
	case TOK_PLUS: case TOK_PLUS_WRAP: case TOK_PLUS_EQ: case TOK_PLUS_WRAP_EQ: return SIMD_ADD;
	case TOK_MINUS: case TOK_MINUS_WRAP: case TOK_MINUS_EQ: case TOK_MINUS_WRAP_EQ: return SIMD_SUB;
	case TOK_STAR: case TOK_STAR_WRAP: case TOK_STAR_EQ: case TOK_STAR_WRAP_EQ: return SIMD_MUL;
	case TOK_SLASH: case TOK_SLASH_EQ: return SIMD_DIV;
	case TOK_AMP: case TOK_AMP_EQ: return SIMD_AND;
	case TOK_PIPE: case TOK_PIPE_EQ: return SIMD_OR;
	case TOK_CARET: case TOK_CARET_EQ: return SIMD_XOR;
	case TOK_SHL: case TOK_SHL_EQ: return SIMD_SHL;
	case TOK_SHR: case TOK_SHR_EQ: return SIMD_SHR;
	case TOK_EQ_EQ: return SIMD_EQ;
	case TOK_BANG_EQ: return SIMD_NE;
	case TOK_LT: return SIMD_LT;
	case TOK_LT_EQ: return SIMD_LE;
	case TOK_GT: return SIMD_GT;
	case TOK_GT_EQ: return SIMD_GE;
	default: return -1;
	}
}

/* a OP b on vectors of type v (or a vector and a lane value): its value. */
static uint32_t simd_arith(struct lower *L, int tok, struct type *v, struct node *a, struct node *b,
			   span sp)
{
	int op = simd_binop(tok);
	struct ir_opnd o[2];
	o[0] = simd_operand(L, a, v);
	if (op == SIMD_SHL || op == SIMD_SHR) {
		o[1] = simd_count(L, b, v);
		return simd_l(L, op, v, o, 2, sp);
	}
	o[1] = simd_operand(L, b, v);
	struct type *rt = op >= SIMD_EQ && op <= SIMD_GE ? t_simd(v->a, v->len, 1, NULL) : v;
	if (rt != v && (v->flags & SIMD_MASK))
		rt = v;   /* m1 == m2: lanes of a mask */
	return simd_l(L, op, rt, o, 2, sp);
}

/* The vector type of a binary operation's operands. */
static struct type *simd_of(struct lower *L, struct node *a, struct node *b)
{
	struct type *l = norm(strip_refs(nty(L, a))), *r = norm(strip_refs(nty(L, b)));
	return l->kind == TY_SIMD ? l : r->kind == TY_SIMD ? r : NULL;
}

/* lanes of a slice s from i: the checks of V.load and v.store (§3.2) and
 * the element's address as one to the vector. */
static uint32_t simd_at(struct lower *L, struct node *s, struct node *i, struct type *v, span sp)
{
	struct type *at;
	uint32_t base = agg_addr(L, s, &at);
	struct val n = len_of(L, base, sp);
	struct val iv = index_val(L, i);
	struct val nv = vimm(v->len, t_usize);
	if (!(n.kind == V_IMM && iv.kind == V_IMM && (uint64_t)iv.imm + v->len <= (uint64_t)n.imm)) {
		check(L, IR_CHECK_LE, IRT_BOUNDS, t_usize, nv, &n, sp);
		struct val lim = n.kind == V_IMM ? vimm(n.imm >= (int64_t)v->len ? n.imm - v->len : 0, t_usize)
			: vreg(op2(L, IR_SUB, t_usize, n, nv, sp), t_usize);
		check(L, IR_CHECK_LE, IRT_BOUNDS, t_usize, iv, &lim, sp);
	}
	uint32_t e = elem_addr(L, base, iv, sp);
	struct type *et = rty(L, e);
	return op1(L, IR_CAST, ref_to(L, v, rsp(et), et->sub & REF_MUT), vreg(e, et), sp);
}

/* V.splat(x), V.from(a), V.load(s, i), V.gather(s, idx) (§3.2). */
static struct val simd_assoc(struct lower *L, struct node *x, struct dest *d)
{
	const char *m = x->a->name;
	struct type *v = norm(nty(L, x));
	span sp = x->sp;
	if (!strcmp(m, "splat")) {
		struct ir_opnd o = opnd(rv(L, x->list[0], v->a));
		return deliver(L, vreg(simd_l(L, SIMD_SPLAT, v, &o, 1, sp), v), d, sp);
	}
	if (!strcmp(m, "from")) {
		struct type *at;
		uint32_t a = agg_addr(L, x->list[0], &at);
		struct type *pt = rty(L, a);
		uint32_t p = op1(L, IR_CAST, ref_to(L, v, rsp(pt), pt->sub & REF_MUT), vreg(a, pt), sp);
		return deliver(L, vreg(load(L, p, sp), v), d, sp);
	}
	if (!strcmp(m, "load"))
		return deliver(L, vreg(load(L, simd_at(L, x->list[0], x->list[1], v, sp), sp), v), d, sp);
	if (!strcmp(m, "gather")) {
		struct type *at;
		uint32_t base = agg_addr(L, x->list[0], &at);
		struct ir_opnd idx = opnd(rv(L, x->list[1], t_simd(t_uint_bits(32), v->len, 0, NULL)));
		struct val n = len_of(L, base, sp);
		uint32_t mx = simd_l(L, SIMD_REDUCE_MAX, t_uint_bits(32), &idx, 1, sp);
		struct val mu = vreg(op1(L, IR_CAST, t_usize, vreg(mx, t_uint_bits(32)), sp), t_usize);
		check(L, IR_CHECK_LT, IRT_BOUNDS, t_usize, mu, &n, sp);
		uint32_t e = elem_addr(L, base, vimm(0, t_usize), sp);
		struct ir_opnd o[2] = {OR(e), idx};
		return deliver(L, vreg(simd_l(L, SIMD_GATHER, v, o, 2, sp), v), d, sp);
	}
	unsupported(L, sp, "'%s' of %s", m, tys(v));
	return vnone();
}

static int simd_imm(struct node *a)
{
	int64_t k = 0;
	literal_int(a, &k);
	if (a && a->val && a->val->kind == CV_INT)
		k = (int64_t)a->val->u.i;
	return (int)k;
}

/* The methods of §3.3 on a vector or mask receiver. */
static struct val simd_method(struct lower *L, struct node *x, struct type *t, struct dest *d)
{
	struct node *recv = x->a->a;
	const char *m = x->a->name;
	span sp = x->sp;
	struct ir_opnd o[65];
	struct type *rt = norm(nty(L, x));
	o[0] = opnd(rv(L, recv, t));
	int op = !strcmp(m, "select") ? SIMD_SELECT : !strcmp(m, "any") ? SIMD_ANY
		: !strcmp(m, "all") ? SIMD_ALL : !strcmp(m, "count") ? SIMD_COUNT
		: !strcmp(m, "bits") ? SIMD_BITS : !strcmp(m, "lane") ? SIMD_LANE
		: !strcmp(m, "with_lane") ? SIMD_WITH_LANE : !strcmp(m, "min") ? SIMD_MIN
		: !strcmp(m, "max") ? SIMD_MAX : !strcmp(m, "reduce_add") ? SIMD_REDUCE_ADD
		: !strcmp(m, "reduce_min") ? SIMD_REDUCE_MIN : !strcmp(m, "reduce_max") ? SIMD_REDUCE_MAX
		: !strcmp(m, "reduce_and") ? SIMD_REDUCE_AND : !strcmp(m, "reduce_or") ? SIMD_REDUCE_OR
		: !strcmp(m, "reduce_xor") ? SIMD_REDUCE_XOR : !strcmp(m, "sum") ? SIMD_SUM
		: !strcmp(m, "shuffle") ? SIMD_SHUFFLE : !strcmp(m, "dot_add") ? SIMD_DOT_ADD : -1;
	uint32_t n = 1;
	switch (op) {
	case SIMD_SELECT: {
		struct type *vt = t_simd(t->a, t->len, 0, NULL);
		o[1] = opnd(rv(L, x->list[0], vt));
		o[2] = opnd(rv(L, x->list[1], vt));
		n = 3;
		break;
	}
	case SIMD_LANE:
		o[1] = OI(simd_imm(x->list[0]));
		n = 2;
		break;
	case SIMD_WITH_LANE:
		o[1] = OI(simd_imm(x->list[0]));
		o[2] = opnd(rv(L, x->list[1], t->a));
		n = 3;
		break;
	case SIMD_MIN: case SIMD_MAX:
		o[1] = opnd(rv(L, x->list[0], t));
		n = 2;
		break;
	case SIMD_DOT_ADD: {
		struct type *bt = t_simd(t_u8, t->len * 4, 0, NULL);
		o[1] = opnd(rv(L, x->list[0], bt));
		o[2] = opnd(rv(L, x->list[1], bt));
		n = 3;
		break;
	}
	case SIMD_SHUFFLE: {
		struct node *a = unparen(x->list[0]);
		for (uint32_t i = 0; a && i < a->n && i < 64; i++)
			o[1 + i] = OI(simd_imm(a->list[i]));
		n = 1 + t->len;
		break;
	}
	case -1:
		if (!strcmp(m, "store")) {
			uint32_t p = simd_at(L, x->list[0], x->list[1], t, sp);
			store(L, p, vreg(o[0].reg, t), sp);
			return vnone();
		}
		if (!strcmp(m, "to_array")) {
			struct dest dd = need_dest(L, rt, d, sp);
			struct type *pt = rty(L, dd.reg);
			uint32_t p = op1(L, IR_CAST, ref_to(L, t, rsp(pt), 1), vreg(dd.reg, pt), sp);
			store(L, p, vreg(o[0].reg, t), sp);
			return dest_val(&dd);
		}
		unsupported(L, sp, "'%s' of %s", m, tys(t));
		return vnone();
	default:
		break;
	}
	return deliver(L, vreg(simd_l(L, op, rt, o, n, sp), rt), d, sp);
}

static struct type *operand_type(struct lower *L, struct node *a, struct node *b)
{
	struct type *l = norm(strip_refs(nty(L, a))), *r = norm(strip_refs(nty(L, b)));
	if (l->kind == TY_INTLIT || l->kind == TY_NEVER)
		return r;
	return l;
}

static struct val binary(struct lower *L, struct node *x, struct dest *d)
{
	int op = x->op;
	span sp = x->sp;
	if (op == TOK_AND_AND || op == TOK_OR_OR) {
		uint32_t r = new_reg(L, t_bool, NULL);
		struct val a = rv(L, x->a, t_bool);
		copy_to(L, r, a, sp);
		uint32_t rhs = new_block(L), join = new_block(L);
		if (op == TOK_AND_AND)
			cbr(L, vreg(r, t_bool), rhs, join, sp);
		else
			cbr(L, vreg(r, t_bool), join, rhs, sp);
		set_cur(L, rhs);
		struct val b = rv(L, x->b, t_bool);
		copy_to(L, r, b, sp);
		br(L, join, sp);
		set_cur(L, join);
		return deliver(L, vreg(r, t_bool), d, sp);
	}
	struct type *vt = simd_of(L, x->a, x->b);
	if (vt)   /* lane by lane (docs/simd.md §4.4) */
		return deliver(L, vreg(simd_arith(L, op, vt, x->a, x->b, sp), norm(nty(L, x))), d, sp);
	int cmp = op == TOK_EQ_EQ || op == TOK_BANG_EQ || op == TOK_LT || op == TOK_LT_EQ ||
		  op == TOK_GT || op == TOK_GT_EQ;
	int tryop = op == TOK_PLUS_TRY || op == TOK_MINUS_TRY || op == TOK_STAR_TRY;
	struct type *t;
	if (cmp)
		t = operand_type(L, x->a, x->b);
	else {
		t = norm(nty(L, x));
		if (tryop && t->kind == TY_OPTION)
			t = t->a;
	}
	if ((t->kind == TY_ENUM || t->kind == TY_OPTION || t->kind == TY_RESULT ||
	     t->kind == TY_TUPLE) && (op == TOK_EQ_EQ || op == TOK_BANG_EQ)) {
		struct node *e = t->kind == TY_ENUM ? struct_node(t) : NULL;
		int payloads = !e;
		for (uint32_t i = 0; e && i < e->n; i++)
			payloads |= e->list[i]->n != 0;
		struct type *at, *bt;
		uint32_t pa = agg_addr(L, x->a, &at), pb = agg_addr(L, x->b, &bt);
		if (!payloads) {   /* a plain enum: its tags */
			uint32_t ta = get_tag(L, pa, sp), tb = get_tag(L, pb, sp);
			return deliver(L, vreg(op2(L, op == TOK_EQ_EQ ? IR_EQ : IR_NE, t_bool,
						   vreg(ta, rty(L, ta)), vreg(tb, rty(L, tb)), sp), t_bool), d, sp);
		}
		uint32_t r = new_reg(L, t_bool, NULL);
		uint32_t yes = new_block(L), no = new_block(L), join = new_block(L);
		eq_at(L, pa, pb, t, yes, no, sp, 0);
		set_cur(L, yes);
		copy_to(L, r, vimm(op == TOK_EQ_EQ, t_bool), sp);
		br(L, join, sp);
		set_cur(L, no);
		copy_to(L, r, vimm(op != TOK_EQ_EQ, t_bool), sp);
		br(L, join, sp);
		set_cur(L, join);
		return deliver(L, vreg(r, t_bool), d, sp);
	}
	if (cmp && !ir_is_scalar(t) && t->kind != TY_INTLIT)
		unsupported(L, sp, "comparing %s values", tys(t));
	if (t->kind == TY_INTLIT) {
		struct val a = rv(L, x->a, NULL), b = rv(L, x->b, NULL);
		if (a.kind == V_IMM && b.kind == V_IMM) {
			int64_t r = fold_int(L, op, a.imm, b.imm, sp);
			return deliver(L, vimm(r, cmp ? t_bool : t_intlit), d, sp);
		}
		/* A loose counter: computed in usize. */
		a = coerce(L, a, t_usize, sp);
		b = coerce(L, b, t_usize, sp);
		struct val r = cmp ? vreg(op2(L, arith_op(op), t_bool, a, b, sp), t_bool)
				   : arith(L, op, t_usize, a, b, sp);
		if (!cmp) {
			r.loose = loose_op(op, a, b, &r.lo, &r.hi) ? LOOSE_RANGED : LOOSE_ANY;
		}
		return deliver(L, r, d, sp);
	}
	if (op == TOK_SLASH && t->kind == TY_INT) {
		struct type *ut = operand_type(L, x->a, x->b);
		if (ut->kind == TY_UNITQ) {   /* a ratio of quantities (docs/exec.md §2) */
			struct val a = rv(L, x->a, ut), b = rv(L, x->b, ut);
			if (a.kind == V_IMM && b.kind == V_IMM && b.imm)
				return deliver(L, vimm((int64_t)((uint64_t)a.imm / (uint64_t)b.imm), t), d, sp);
			a = a.kind == V_IMM ? vimm(a.imm, t) : vreg(op1(L, IR_CAST, t, a, sp), t);
			b = b.kind == V_IMM ? vimm(b.imm, t) : vreg(op1(L, IR_CAST, t, b, sp), t);
			return deliver(L, arith(L, op, t, a, b, sp), d, sp);
		}
	}
	struct val a = rv(L, x->a, t);
	struct val b = rv(L, x->b, (op == TOK_SHL || op == TOK_SHR) ? NULL : t);
	if (op == TOK_SHL || op == TOK_SHR) {
		if (b.kind == V_IMM && b.ty && b.ty->kind == TY_INTLIT)
			b.ty = t;
		if (b.kind == V_REG && b.loose)
			b.loose = 0;
	}
	if (cmp && a.kind == V_IMM && b.kind == V_IMM && t->kind == TY_FLOAT) {
		int r;
		if (t->bits == 64) {
			double fa = f64_of(a.imm), fb = f64_of(b.imm);
			r = op == TOK_EQ_EQ ? fa == fb : op == TOK_BANG_EQ ? fa != fb
				: op == TOK_LT ? fa < fb : op == TOK_LT_EQ ? fa <= fb
				: op == TOK_GT ? fa > fb : fa >= fb;
		} else {
			float fa = f32_of(a.imm), fb = f32_of(b.imm);  /* IEEE: NaN is unordered */
			r = op == TOK_EQ_EQ ? fa == fb : op == TOK_BANG_EQ ? fa != fb
				: op == TOK_LT ? fa < fb : op == TOK_LT_EQ ? fa <= fb
				: op == TOK_GT ? fa > fb : fa >= fb;
		}
		return deliver(L, vimm(r, t_bool), d, sp);
	}
	if (cmp && a.kind == V_IMM && b.kind == V_IMM)
		return deliver(L, vimm(fold_int(L, op, a.imm, b.imm, sp), t_bool), d, sp);
	if (cmp)
		return deliver(L, vreg(op2(L, arith_op(op), t_bool, a, b, sp), t_bool), d, sp);
	if (tryop) {
		struct type *ot = nty(L, x);
		struct dest dd = need_dest(L, ot, d, sp);
		int iop = arith_op(op);
		uint32_t o = op2(L, iop == IR_ADD ? IR_OVF_ADD : iop == IR_SUB ? IR_OVF_SUB : IR_OVF_MUL,
				 t_bool, a, b, sp);
		uint32_t nb = new_block(L), sb = new_block(L), join = new_block(L);
		cbr(L, vreg(o, t_bool), nb, sb, sp);
		set_cur(L, nb);
		set_tag(L, dd.reg, 0, sp);
		br(L, join, sp);
		set_cur(L, sb);
		set_tag(L, dd.reg, 1, sp);
		uint32_t pa = payload_addr(L, dd.reg, 1, 0, sp);
		uint32_t res = op2(L, iop, t, a, b, sp);
		store(L, pa, vreg(res, t), sp);
		br(L, join, sp);
		set_cur(L, join);
		return dest_val(&dd);
	}
	return deliver(L, arith(L, op, t, a, b, sp), d, sp);
}

static struct val unary(struct lower *L, struct node *x, struct dest *d)
{
	span sp = x->sp;
	struct type *t;
	switch (x->op) {
	case TOK_MINUS: {
		int64_t v;
		/* negated as unsigned: -9223372036854775808 is i64's least */
		if (literal_int(x->a, &v) && unparen(x->a)->kind == N_INT)
			return deliver(L, vimm((int64_t)(0 - (uint64_t)v), nty(L, x)), d, sp);
		t = norm(strip_refs(nty(L, x)));
		if (t->kind == TY_SIMD) {
			struct ir_opnd o = opnd(rv(L, x->a, t));
			return deliver(L, vreg(simd_l(L, SIMD_NEG, t, &o, 1, sp), t), d, sp);
		}
		struct val a = rv(L, x->a, t);
		if (t->kind == TY_INTLIT) {
			if (a.kind == V_IMM)
				return deliver(L, vimm((int64_t)(0 - (uint64_t)a.imm), t), d, sp);
			t = t_usize;
		}
		if (t->kind == TY_FLOAT && a.kind == V_IMM) {  /* -1.5: the sign bit */
			uint64_t sb = t->bits == 64 ? UINT64_C(0x8000000000000000) : UINT64_C(0x80000000);
			return deliver(L, vimm((int64_t)((uint64_t)a.imm ^ sb), t), d, sp);
		}
		if (t->kind == TY_INT && (t->flags & INT_SIGNED))
			check(L, IR_CHECK_NEG, IRT_OVERFLOW, t, a, NULL, sp);
		return deliver(L, vreg(op1(L, IR_NEG, t, a, sp), t), d, sp);
	}
	case TOK_TILDE:
		t = norm(strip_refs(nty(L, x)));
		if (t->kind == TY_INTLIT)
			unsupported(L, sp, "'~' on an untyped integer");
		if (t->kind == TY_SIMD) {   /* docs/simd.md §4.4 */
			struct ir_opnd o = opnd(rv(L, x->a, t));
			return deliver(L, vreg(simd_l(L, SIMD_NOT, t, &o, 1, sp), t), d, sp);
		}
		return deliver(L, vreg(op1(L, IR_NOT, t, rv(L, x->a, t), sp), t), d, sp);
	case TOK_BANG: {
		t = norm(strip_refs(nty(L, x)));
		if (t->kind == TY_SIMD) {   /* a mask's lanes */
			struct ir_opnd o = opnd(rv(L, x->a, t));
			return deliver(L, vreg(simd_l(L, SIMD_NOT, t, &o, 1, sp), t), d, sp);
		}
		struct val a = rv(L, x->a, t_bool);
		if (a.kind == V_IMM)
			return deliver(L, vimm(!a.imm, t_bool), d, sp);
		return deliver(L, vreg(op1(L, IR_NOT, t_bool, a, sp), t_bool), d, sp);
	}
	case TOK_AMP: {
		struct node *in = unparen(x->a);
		if (in->kind == N_STRING || in->kind == N_BYTES)
			return ex(L, in, d);
		struct place P;
		pl(L, x->a, &P);
		struct val r;
		if (P.kind == PL_MEM && is_link(P.ty))
			unsupported(L, sp, "a reference to a link field (read it, or assign to it)");
		if (P.kind == PL_MEM) {
			r = vreg(P.reg, rty(L, P.reg));
		} else if (P.kind == PL_VAL && P.v.kind == V_MEM) {
			r = vreg(P.v.reg, rty(L, P.v.reg));
		} else if (P.kind == PL_VAL && P.v.kind == V_REG && is_ref(rty(L, P.v.reg)) &&
			   !is_ref(nty(L, x->a))) {
			r = P.v;  /* &a[i..j]: the slice is the reference */
		} else if (P.kind == PL_VAL && P.v.kind != V_NONE) {
			struct type *vt = norm(nty(L, x->a));
			uint32_t a = temp(L, vt, NULL, sp);
			store(L, a, coerce(L, P.v, vt, sp), sp);
			r = vreg(a, rty(L, a));
		} else {
			unsupported(L, sp, "borrowing this expression");
			return vnone();
		}
		return deliver(L, r, d, sp);
	}
	case TOK_KW_AWAIT: {
		struct node *in = unparen(x->a);
		if (in->kind == N_SPAWN) {  /* await spawn: waits for a free slot */
			struct val h = call(L, in->a, NULL, M_WAIT);
			return deliver(L, h, d, sp);
		}
		struct decl *wf = in->kind == N_CALL ? wait_fn_of(in) : NULL;
		if (wf)
			return await_wait_fn(L, in, wf, d, sp);
		struct val f = rv(L, x->a, NULL);
		if (f.kind != V_REG)
			unsupported(L, sp, "awaiting this expression");
		uint32_t resume = new_block(L);
		struct ir_opnd o = opnd(f);
		struct ir_insn in2 = mk(IR_AWAIT_POINT, sp);
		in2.a = &o;
		in2.n = 1;
		in2.k = L->f->nawait++;
		in2.succ = &resume;
		in2.nsucc = 1;
		emit(L, &in2);
		set_cur(L, resume);
		struct type *rt = rty(L, f.reg)->a;
		struct dest dd = need_dest(L, rt, d && d->kind && norm(d->ty) == norm(rt) ? d : NULL, sp);
		struct ir_insn tk = mk(IR_AWAIT_TAKE, sp);
		tk.a = &o;
		tk.n = 1;
		if (dd.kind == D_REG)
			tk.dst = dd.reg;
		else if (dd.kind == D_MEM)
			tk.sret = dd.reg;
		emit(L, &tk);
		return deliver(L, dest_val(&dd), d, sp);
	}
	case TOK_KW_COMPTIME: {
		struct cval *v = x->val;
		if (!v)
			unsupported(L, sp, "'comptime' inside a generic function");
		t = nty(L, x);
		if (v->kind == CV_INT || v->kind == CV_BOOL || v->kind == CV_QTY ||
		    v->kind == CV_FLOAT) {
			if (norm(t)->kind == TY_FLOAT)
				need_type(L, norm(t), sp);
			return deliver(L, vimm(v->u.i, norm(t)), d, sp);
		}
		need_type(L, t, sp);
		struct ir_static *s = ir_static_new(L->ir, aprintf(L, "comptime.%u", L->ir->nstrings++),
						    t, IRS_FLASH);
		s->init = v;
		s->sp = sp;
		return deliver(L, vmem(global(L, s, sp), t), d, sp);
	}
	default:
		return ex(L, x->a, d);
	}
}

static struct val cast(struct lower *L, struct node *x, struct dest *d)
{
	struct type *to = norm(nty(L, x));
	struct type *from = norm(strip_refs(nty(L, x->a)));
	span sp = x->sp;
	if (from->kind == TY_ENUM) {
		struct type *at;
		uint32_t a = agg_addr(L, x->a, &at);
		uint32_t tg = get_tag(L, a, sp);
		if (rty(L, tg) == to)
			return deliver(L, vreg(tg, to), d, sp);
		return deliver(L, vreg(op1(L, IR_CAST, to, vreg(tg, rty(L, tg)), sp), to), d, sp);
	}
	if (to->kind == TY_FLOAT || from->kind == TY_FLOAT) {
		/* f32 to and from an integer of at most 32 bits (§2.6), or f32/f64
		 * to and from up to 64-bit integers and each other on an fpu64 target. */
		struct type *ft = to->kind == TY_FLOAT ? to : from;
		struct type *it = to->kind == TY_FLOAT ? from : to;
		if (to->kind == TY_FLOAT)
			need_type(L, to, sp);
		if (from->kind == TY_FLOAT)
			need_type(L, from, sp);
		unsigned max_bits = fpu64(L) ? 64 : 32;
		if (it->kind == TY_INT && (it->bits > max_bits || (it->flags & (INT_FIXED | INT_ENDIAN |
										INT_VAR))))
			unsupported(L, sp, "converting between %s and %s", tys(ft), tys(it));
		struct val f = rv(L, x->a, from->kind == TY_INTLIT ? NULL : from);
		if (f.kind == V_IMM && from == to)
			return deliver(L, f, d, sp);
		if (f.kind == V_IMM && to->kind == TY_FLOAT) {
			double dv;
			if (from->kind == TY_FLOAT)
				dv = from->bits == 64 ? f64_of(f.imm) : (double)f32_of(f.imm);
			else if (from->kind == TY_INT && !(from->flags & INT_SIGNED))
				dv = (double)(uint64_t)f.imm;
			else
				dv = (double)f.imm;
			int64_t bits = to->bits == 64 ? f64_bits(dv) : f32_bits((float)dv);
			return deliver(L, vimm(bits, to), d, sp);
		}
		if (f.kind == V_IMM) {
			int64_t iv = from->bits == 64 ? f64_to_int(f.imm, to) : f32_to_int(f.imm, to);
			return deliver(L, vimm(iv, to), d, sp);
		}
		if (rty(L, f.reg) == to)
			return deliver(L, f, d, sp);
		return deliver(L, vreg(op1(L, IR_CAST, to, f, sp), to), d, sp);
	}
	struct val v = rv(L, x->a, from->kind == TY_INTLIT ? NULL : from);
	if (v.kind == V_IMM) {
		int64_t iv = be_swap(from, v.imm);  /* the value, whatever its byte order */
		if (to->kind == TY_INT && to->bits < 64) {
			uint64_t m = (UINT64_C(1) << to->bits) - 1;
			iv = (int64_t)((uint64_t)iv & m);
			if ((to->flags & INT_SIGNED) && (iv >> (to->bits - 1)) & 1)
				iv -= (int64_t)(UINT64_C(1) << to->bits);
		}
		return deliver(L, vimm(be_swap(to, iv), to), d, sp);
	}
	struct type *vt = rty(L, v.reg);
	if (vt == to)
		return deliver(L, vreg(v.reg, to), d, sp);
	return deliver(L, vreg(op1(L, IR_CAST, to, v, sp), to), d, sp);
}

static struct val string_lit(struct lower *L, struct node *x, struct dest *d)
{
	struct type *t = nty(L, x);
	span sp = x->sp;
	uint32_t n;
	struct ir_static *s = string_static(L, x, &n);
	if (is_ref(t) || (t->kind == TY_OPAQUE && !t->n)) {
		uint32_t g = global(L, s, sp);
		uint32_t sl = mkslice(L, g, vimm(0, t_usize), vimm(n, t_usize), sp);
		if (is_ref(t))
			return deliver(L, vreg(sl, rty(L, sl)), d, sp);
		struct ir_opnd o = OR(sl);
		uint32_t r = intrinsic(L, IRI_AS_STR, NULL, t, &o, 1, IR_NONE, sp);
		return deliver(L, vreg(r, t), d, sp);
	}
	if (t->kind != TY_ARRAY || t->a != t_u8)
		unsupported(L, sp, "a string as %s", tys(t));
	struct dest dd = need_dest(L, t, d, sp);
	if (t->sub == ARR_FIXED && t->len == n) {
		mcopy(L, dd.reg, global(L, s, sp), t, sp);
	} else if (t->sub == ARR_CAP) {
		set_len(L, dd.reg, vimm(n, t_usize), sp);
		for (uint32_t i = 0; i < n; i++)
			store(L, elem_addr(L, dd.reg, vimm(i, t_usize), sp),
			      vimm(s->init->u.agg.e[i].u.i, t_u8), sp);
	} else {
		unsupported(L, sp, "a string as %s", tys(t));
	}
	return dest_val(&dd);
}

static struct val array_lit(struct lower *L, struct node *x, struct dest *d)
{
	struct type *t = d && d->kind == D_MEM ? d->ty : nty(L, x);
	span sp = x->sp;
	if (is_seq(t))
		return seq_lit(L, x, seq_sub(L, t), d);
	if (t->kind == TY_ARRAY && t->sub == ARR_FROZEN)  /* [5, 6] as a [u8]: its elements */
		t = t_array(t->a, ARR_FIXED, x->n, NULL);
	if (t->kind != TY_ARRAY || (t->sub != ARR_FIXED && t->sub != ARR_CAP))
		unsupported(L, sp, "an array literal of type %s", tys(t));
	struct dest dd = need_dest(L, t, d, sp);
	if (t->sub == ARR_CAP)
		set_len(L, dd.reg, vimm(x->n, t_usize), sp);
	for (uint32_t i = 0; i < x->n; i++)
		into(L, x->list[i], elem_addr(L, dd.reg, vimm(i, t_usize), sp), t->a);
	return dest_val(&dd);
}

/* Every byte of the t at addr zero: a fill of it seen as bytes. */
static void zero_fill(struct lower *L, uint32_t addr, struct type *t, span sp)
{
	if (type_layout(t) != 0 || t->varsize)
		unsupported(L, sp, "a zero value of %s, which has no fixed size", tys(t));
	struct type *u8 = ity(L, "u8");
	struct type *bytes = t_array(u8, ARR_FIXED, t->size, NULL);
	uint32_t b = op1(L, IR_CAST, ref_to(L, bytes, IRS_RAM, 1), vreg(addr, NULL), sp);
	struct ir_opnd o[2];
	o[0] = OR(b);
	o[1] = opnd(vimm(0, u8));
	struct ir_insn in = mk(IR_FILL, sp);
	in.ty = bytes;
	in.a = o;
	in.n = 2;
	emit(L, &in);
}

static struct val repeat_lit(struct lower *L, struct node *x, struct dest *d)
{
	struct type *t = d && d->kind == D_MEM ? d->ty : nty(L, x);
	span sp = x->sp;
	if (t->kind != TY_ARRAY || t->sub != ARR_FIXED)
		unsupported(L, sp, "a repeated array of type %s", tys(t));
	struct dest dd = need_dest(L, t, d, sp);
	struct ir_opnd o[2];
	o[0] = OR(dd.reg);
	if (ir_is_scalar(norm(t->a))) {
		struct val v = rv(L, x->a, t->a);
		/* each element a store of v: a reference kept where the type
		 * names no space is a ram one, as store's (§1) */
		int vs = v.kind == V_REG ? rsp(rty(L, v.reg)) : IRS_RAM;
		if (is_ref(t->a) && !t->a->name && vs != IRS_RAM &&
		    !(vs == IRS_FLASH && !(t->a->sub & REF_MUT) && ir_flash_is_ram(L->p)))
			unstorable_ref(L, x->a->sp, vs);
		o[1] = opnd(v);
	} else {
		uint32_t e = temp(L, t->a, NULL, sp);
		into(L, x->a, e, t->a);
		o[1] = OR(e);
	}
	struct ir_insn in = mk(IR_FILL, sp);
	in.ty = t;
	in.a = o;
	in.n = 2;
	emit(L, &in);
	return dest_val(&dd);
}

static struct val tuple_lit(struct lower *L, struct node *x, struct dest *d)
{
	struct type *t = d && d->kind == D_MEM ? d->ty : nty(L, x);
	if (x->n == 0)
		return vnone();
	if (t->kind != TY_TUPLE)
		unsupported(L, x->sp, "a tuple of type %s", tys(t));
	struct dest dd = need_dest(L, t, d, x->sp);
	for (uint32_t i = 0; i < x->n && i < t->n; i++) {
		struct type *et = ir_gview(t->list[i]);
		into(L, x->list[i], field_addr(L, dd.reg, i, NULL, et, x->sp), et);
	}
	return dest_val(&dd);
}

static struct val struct_lit(struct lower *L, struct node *x, struct dest *d)
{
	struct type *t = nty(L, x);
	span sp = x->sp;
	struct dest dd = need_dest(L, t, d, sp);
	struct decl *ed = variant_enum(x->a);
	if (ed) {
		int k = variant_index(ed->node, x->a->name);
		struct node *v = ed->node->list[k];
		set_tag(L, dd.reg, (uint32_t)k, sp);
		for (uint32_t i = 0; i < v->n; i++) {
			struct node *init = NULL;
			for (uint32_t j = 0; j < x->n; j++)
				if (x->list[j]->name == v->list[i]->name)
					init = x->list[j]->a;
			uint32_t p = payload_addr(L, dd.reg, (uint32_t)k, i, sp);
			struct type *pt = payload_type(t, (uint32_t)k, i);
			if (init)
				into(L, init, p, pt);
			else
				set_tag(L, p, 0, sp);
		}
		return dest_val(&dd);
	}
	struct node *s = struct_node(t);
	for (uint32_t i = 0, k = 0; i < s->n; i++) {
		struct node *f = s->list[i];
		if (f->kind != N_FIELD)
			continue;
		struct node *init = NULL;
		for (uint32_t j = 0; j < x->n; j++)
			if (x->list[j]->name == f->name)
				init = x->list[j]->a;
		struct type *ft = ir_gview(field_type(t, f));
		uint32_t fa = field_addr(L, dd.reg, k, f->name, ft, sp);
		if (init)
			into(L, init, fa, ft);
		else
			set_tag(L, fa, 0, sp);  /* an Option field left out is None */
		k++;
	}
	return dest_val(&dd);
}

/* Some(x), Ok(x), Err(e), Enum.V(args), None, Enum.V. */
static struct val construct(struct lower *L, struct node *x, struct type *t, uint32_t var,
			    struct node **args, uint32_t n, struct dest *d)
{
	struct dest dd = need_dest(L, t, d, x->sp);
	set_tag(L, dd.reg, var, x->sp);
	for (uint32_t i = 0; i < n; i++) {
		struct type *pt = ir_gview(payload_type(t, var, i));
		if (pt->kind == TY_UNIT) {
			/* nothing to store, but Ok(f(x)) still calls f */
			ex(L, args[i], NULL);
			continue;
		}
		into(L, args[i], payload_addr(L, dd.reg, var, i, x->sp), pt);
	}
	return dest_val(&dd);
}

static struct val name_val(struct lower *L, struct node *x, struct dest *d)
{
	struct decl *dl = real(x->decl);
	if (dl && dl->kind == DK_BUILTIN && !strcmp(dl->name, "None"))
		return construct(L, x, d && d->kind == D_MEM ? d->ty : nty(L, x), 0, NULL, 0, d);
	if (dl && dl->kind == DK_FN)
		unsupported(L, x->sp, "using function '%s' as a value other than as an argument of a "
			    "fn parameter", dl->name);
	if (dl && dl->kind == DK_GENERIC && value_generic(dl)) {  /* <N: usize>: the instance's */
		struct type *v = T(L, t_generic_of(dl));
		if (!v || v->kind != TY_VALUE)
			unsupported(L, x->sp, "the value parameter '%s' outside an instance", dl->name);
		return deliver(L, vimm(v->len, value_generic(dl)), d, x->sp);
	}
	if (!dl || (dl->kind != DK_LOCAL && dl->kind != DK_PARAM && dl->kind != DK_STATIC &&
		    dl->kind != DK_CONST && dl->kind != DK_REG))
		unsupported(L, x->sp, "'%s' as a value", x->name ? x->name : "this");
	struct place P;
	pl(L, x, &P);
	return deliver(L, pl_read(L, &P, x->sp), d, x->sp);
}

static struct val member(struct lower *L, struct node *x, struct dest *d)
{
	if (x->decl)
		return name_val(L, x, d);
	struct decl *ed = variant_enum(x);
	if (ed)
		return construct(L, x, nty(L, x), (uint32_t)variant_index(ed->node, x->name), NULL, 0, d);
	struct type *bt = strip_refs(nty(L, x->a));
	if (bt->kind == TY_OPAQUE && bt->decl && bt->decl->kind == DK_PROGRAM) {
		struct node *r = unparen(x->a);   /* h.tx: a handle carries nothing (§14) */
		while (r && r->kind == N_MEMBER)
			r = unparen(r->a);
		if (r && r->kind == N_CALL)
			ex(L, r, NULL);
		return vnone();
	}
	struct place P;
	pl(L, x, &P);
	return deliver(L, pl_read(L, &P, x->sp), d, x->sp);
}

/* ---- calls --------------------------------------------------------------- */

static void unify(const struct type *p, struct type *a, const struct node *gens, struct type **out)
{
	if (!p || !a || a->kind == TY_ERROR)
		return;
	if (p->kind == TY_GENERIC) {
		for (uint32_t i = 0; i < gens->n; i++)
			if (gens->list[i]->decl == p->decl) {
				if (!out[i] && a->kind != TY_INTLIT && a->kind != TY_NEVER)
					out[i] = a;
				return;
			}
		return;
	}
	if (p->kind == TY_REF && a->kind != TY_REF) {
		unify(p->a, a, gens, out);
		return;
	}
	if (p->kind == TY_ARRAY && a->kind == TY_ARRAY) {
		const struct node *n = unparen(p->node);
		if (n && n->kind == N_IDENT && p->sub == a->sub && !a->node && !a->decl)
			for (uint32_t i = 0; i < gens->n; i++)
				if (gens->list[i]->decl == n->decl && !out[i])
					out[i] = t_value(a->len);
		unify(p->a, a->a, gens, out);
		return;
	}
	if (p->kind != a->kind)
		return;
	unify(p->a, a->a, gens, out);
	unify(p->b, a->b, gens, out);
	for (uint32_t i = 0; i < p->n && i < a->n; i++)
		unify(p->list[i], a->list[i], gens, out);
}

static int has_generic(const struct type *t)
{
	if (!t)
		return 0;
	if (t->kind == TY_GENERIC || t->kind == TY_ERROR || t->kind == TY_INTLIT)
		return 1;
	if (t->kind == TY_ARRAY && t->node)  /* sized by a value generic */
		return 1;
	if (has_generic(t->a) || has_generic(t->b))
		return 1;
	for (uint32_t i = 0; i < t->n; i++)
		if (has_generic(t->list[i]))
			return 1;
	return 0;
}

static void lower_body(struct lower *L, struct node *body);

/* An argument for a fn parameter: what f(x) in the expansion calls. */
static void bind_fn_arg(struct lower *L, struct frame *F, struct decl *pd, struct node *a)
{
	a = unparen(a);
	if (a->kind == N_TRAILING) {
		struct binding *b = bind(L, F, pd, B_BLOCK);
		b->tb = a;
		b->tbf = L->fr;
		b->tbl = L->fr->loop;
		return;
	}
	struct node *n = a->kind == N_INST ? a->a : a;
	struct decl *d = (n->kind == N_IDENT || n->kind == N_MEMBER) ? real(n->decl) : NULL;
	if (d && d->kind == DK_FN && d->node && d->node->kind == N_FN) {
		struct binding *b = bind(L, F, pd, B_FN);
		b->fn = d;
		if (a->kind == N_INST) {
			b->nfargs = a->n;
			b->fargs = arena_alloc(&L->ir->a, (a->n ? a->n : 1) * sizeof *b->fargs);
			for (uint32_t i = 0; i < a->n; i++)
				b->fargs[i] = T(L, a->list[i]->ty);
		}
		return;
	}
	if (d && (d->kind == DK_LOCAL || d->kind == DK_PARAM)) {
		struct binding *src = lookup(L, d);
		if (src && (src->kind == B_FN || src->kind == B_BLOCK)) {
			struct binding *b = bind(L, F, pd, src->kind);
			struct decl *keep = b->d;
			*b = *src;
			b->d = keep;
			return;
		}
	}
	unsupported(L, a->sp, "this function value (only a named function or a trailing block "
		    "can be passed for a fn parameter)");
}

/* Arguments in parameter order: recv first for a method call, named
 * arguments in their place, the trailing block last. */
static void arg_slots(struct node *fnode, struct node *x, struct node *recv, struct node **slot,
		      uint32_t np)
{
	uint32_t pos = 0;
	for (uint32_t j = 0; j < np; j++)
		slot[j] = NULL;
	if (recv && np) {
		slot[0] = recv;
		pos = 1;
	}
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i];
		if (a->kind == N_NAMED_ARG) {
			for (uint32_t j = 0; j < np; j++)
				if (fnode->list[j]->name == a->name)
					slot[j] = a->a;
			continue;
		}
		while (pos < np && slot[pos])
			pos++;
		if (pos < np)
			slot[pos++] = a;
	}
	if (x->b && np && !slot[np - 1])
		slot[np - 1] = x->b;
}

/* The value of argument a for a parameter of type pt: a scalar operand,
 * or the address of a copy the callee may own. */
static struct ir_opnd arg_val(struct lower *L, struct node *a, struct type *pt, int is_recv,
			      struct type **actual)
{
	struct type *at = nty(L, a);
	if (is_recv && is_ref(pt) && !is_ref(at)) {  /* auto-borrow */
		struct type *tg;
		uint32_t r = agg_addr(L, a, &tg);
		*actual = rty(L, r);
		return OR(r);
	}
	if (ir_is_scalar(norm(pt))) {
		struct val v = rv(L, a, pt);
		*actual = v.kind == V_REG ? rty(L, v.reg) : pt;
		return opnd(v);
	}
	uint32_t t = temp(L, pt, NULL, a->sp);
	into(L, a, t, pt);
	*actual = rty(L, t);
	return OR(t);
}

static struct val expand(struct lower *L, struct node *x, struct decl *fd, struct type **targs,
			 uint32_t nt, struct node **slot, struct dest *d);
static int is_core_call(const struct node *c);
static int exec_full_cond(struct lower *L, const struct node *c);

/* core.NAME.start() (docs/cores.md §11): the built-in core_load of the
 * loaded core's image, a flash constant of this program that the driver
 * fills once the core's own program is built (`@core.NAME.image`,
 * ir_static.blob), into its code region, then the manifest's core_start. */
static struct val core_start_call(struct lower *L, struct node *arg, span sp)
{
	while (arg && arg->kind == N_PAREN)
		arg = arg->a;
	const struct manifest *m = L->p->manifest;
	struct decl *cd = arg && (arg->kind == N_IDENT || arg->kind == N_MEMBER) ? arg->decl : NULL;
	int k = -1;
	for (uint32_t i = 0; m && cd && cd->name && !strncmp(cd->name, "CORE_", 5) && i < m->ncores; i++) {
		const char *a = cd->name + 5, *b = m->cores[i].name;
		while (*a && *b && (*a == *b || *a + 32 == *b))
			a++, b++;
		if (!*a && !*b)
			k = (int)i;
	}
	if (k < 0 || m->cores[k].loaded_by < 0) {
		error_at(sp, "start() starts a core this one loads, core.NAME.start() with a core whose CORES "
			 "section says loaded_by(…) (docs/concept.md)");
		stop(L);
	}
	if (m->cores[k].loaded_by != (int)L->ir->core) {
		error_at(sp, "core %s is loaded by core %s: core.%s.start() belongs in that core's program",
			 m->cores[k].name, m->cores[m->cores[k].loaded_by].name, m->cores[k].name);
		stop(L);
	}
	if ((size_t)k >= sizeof L->p->cores / sizeof *L->p->cores || !L->p->cores[k]) {
		error_at(sp, "core.%s.start(): the program has no core %s { … } block, so there is no image to "
			 "start", m->cores[k].name, m->cores[k].name);
		stop(L);
	}
	struct decl *cs = symtab_get(&m->mod->items, intern_cstr(&L->p->names, "core_start"));
	if (!cs || cs->kind != DK_FN || !cs->node || !cs->ty || cs->ty->kind != TY_FN || cs->ty->n != 0) {
		error_at(sp, "the %s's manifest has no fn core_start(), which starts a loaded core once its "
			 "image is in its code region (docs/toolchain.md)", m->name);
		stop(L);
	}
	char name[64];
	snprintf(name, sizeof name, "core.%s.image", m->cores[k].name);
	struct ir_static *img = NULL;
	for (uint32_t i = 0; i < L->ir->nstatics && !img; i++)
		if (!strcmp(L->ir->statics[i]->name, name))
			img = L->ir->statics[i];
	struct type *u32 = ity(L, "u32");
	if (!img) {
		img = ir_static_new(L->ir, arena_strndup(&L->ir->a, name, strlen(name)), u32, IRS_FLASH);
		img->sp = sp;
	}
	struct ir_func *g = instance(L, cs, NULL, 0, NULL, 0, sp);
	if (!g)
		stop(L);
	struct ir_insn ga = mk(IR_GLOBAL, sp);
	ga.dst = new_reg(L, ref_to(L, u32, IRS_FLASH, 0), NULL);
	ga.glob = img;
	emit(L, &ga);
	struct ir_opnd img_ref[1] = {OR(ga.dst)};
	intrinsic(L, IRI_CORE_LOAD, m->cores[k].name, NULL, img_ref, 1, IR_NONE, sp);
	struct ir_insn in = mk(IR_CALL, sp);
	in.callee = g;
	emit(L, &in);
	return vnone();
}

/* A call of a standard-library built-in, `#[intrinsic] fn NAME(...)`
 * without a body (docs/exec.md §2): the IR intrinsic of that name, with
 * the arguments as scalar operands. An async one gives a future. */
/* ---- the host boundary (docs/host.md §9, docs/ir.md §4) ------------------ */

/* A struct of exactly one integer or bool field (hal.host's Fd, Errno,
 * Prot, MapFlags): that field's type, else NULL. Such a struct crosses
 * the boundary as its field. */
static struct type *handle_field_n(struct type *t, const char **name)
{
	struct node *s = struct_node(t);
	if (!t || t->kind != TY_STRUCT || !s)
		return NULL;
	struct node *f = NULL;
	for (uint32_t i = 0; i < s->n; i++) {
		if (s->list[i]->kind != N_FIELD)
			continue;
		if (f)
			return NULL;
		f = s->list[i];
	}
	struct type *ft = f ? norm(field_type(t, f)) : NULL;
	if (name && f)
		*name = f->name;
	return ft && (ft->kind == TY_INT || ft->kind == TY_BOOL) ? ft : NULL;
}

static struct type *handle_field(struct type *t)
{
	return handle_field_n(t, NULL);
}

/* v as the i64 word the boundary carries: an integer or bool extended by
 * its own signedness, a reference as its address. */
static struct val host_word(struct lower *L, struct val v, span sp)
{
	struct type *i64 = ity(L, "i64");
	if (v.kind == V_IMM)
		return vimm(v.imm, i64);
	struct type *t = rty(L, v.reg);
	if (is_ref(t)) {
		v = vreg(op1(L, IR_CAST, t_usize, v, sp), t_usize);
		t = t_usize;
	}
	return t == i64 ? v : vreg(op1(L, IR_CAST, i64, v, sp), i64);
}

/* The field of a handle (a one-field struct) at address a, as a word. */
static struct val handle_word(struct lower *L, uint32_t a, struct type *hf, span sp)
{
	const char *fname = NULL;
	struct type *rt = rty(L, a);
	handle_field_n(is_ref(rt) ? rt->a : NULL, &fname);
	return host_word(L, vreg(load(L, field_addr(L, a, 0, fname, hf, sp), sp), hf), sp);
}

/* Stores the word w into the value of type t at address a: an integer
 * cast to t, a handle's field. */
static void host_put(struct lower *L, uint32_t a, struct type *t, struct val w, span sp)
{
	const char *fname = NULL;
	struct type *hf = handle_field_n(t, &fname);
	if (hf)
		a = field_addr(L, a, 0, fname, hf, sp);
	struct type *to = hf ? hf : norm(t);
	store(L, a, vreg(op1(L, IR_CAST, to, w, sp), to), sp);
}

static int host_scalar(const struct type *t)
{
	return t && (t->kind == TY_INT || t->kind == TY_BOOL) && !(t->flags & (INT_VAR | INT_FIXED | INT_ENDIAN));
}

#define HOST_MAX_WORDS 8   /* register arguments of the AAPCS64 and SysV calls */
#define HOST_MAX_WORDS_WIN 12   /* a Win64 import: four in registers, the rest on the stack (docs/windows.md §2) */

/* A call of a host manifest's `#[intrinsic] fn sys_NAME` (docs/host.md §9):
 * the arguments flattened into i64 words, the raw call (`intrinsic
 * syscall.NAME(nr, …)` on a Syscall host, the number from SYSCALLS;
 * `intrinsic import.SYMBOL(…)` on an Import host, the symbol from
 * IMPORTS), and its i64 result made into the declared type: a
 * Result<T, Errno> from the kernel's -errno (Linux) or from -1 and errno
 * (libSystem's __error()). */
static struct val host_call(struct lower *L, struct node *x, struct decl *fd, struct node **slot,
			    struct dest *d, int mode)
{
	const struct host_manifest *hm = L->p->host_mf;
	struct type *ft = fd->ty, *i64 = ity(L, "i64");
	span sp = x->sp;
	const char *bname = fd->name + 4;
	const struct host_syscall *sc = NULL;
	const struct host_import *im = NULL;
	if (mode != M_CALL)
		unsupported(L, sp, "spawning a call of the host boundary");
	if (hm->boundary == HOST_BOUNDARY_SYSCALL) {
		sc = host_syscall(hm, bname);
		if (!sc) {
			error_at(sp, "'%s' is a system call of host %s, but its manifest's SYSCALLS has no "
				 "entry '%s'", fd->name, hm->name, bname);
			stop(L);
		}
	} else {
		im = host_import(hm, bname);
		if (!im) {
			error_at(sp, "'%s' is an import of host %s, but its manifest's IMPORTS has no "
				 "entry '%s'", fd->name, hm->name, bname);
			stop(L);
		}
	}
	struct ir_opnd w[HOST_MAX_WORDS_WIN + 1];
	uint32_t n = sc ? 1 : 0, lim = sc ? 6 : hm->os == HOST_OS_WINDOWS ? HOST_MAX_WORDS_WIN : HOST_MAX_WORDS;
	for (uint32_t j = 0; j < ft->n; j++) {
		struct type *pt = norm(ft->list[j]), *hf;
		struct val a[2];
		uint32_t k = 0;
		if (!slot[j])
			unsupported(L, sp, "a call with a missing argument");
		if ((hf = handle_field(pt))) {   /* a handle by value: its field */
			struct val v = rv(L, slot[j], pt);
			a[k++] = handle_word(L, v.reg, hf, sp);
		} else if (host_scalar(pt)) {
			a[k++] = host_word(L, rv(L, slot[j], pt), sp);
		} else if (is_ref(pt) && (hf = handle_field(pt->a))) {   /* &Fd: the field */
			a[k++] = handle_word(L, rv(L, slot[j], pt).reg, hf, sp);
		} else if (is_ref(pt) && pt->a->kind == TY_ARRAY && pt->a->sub == ARR_FROZEN) {
			/* a slice: its address and its length */
			struct val s = rv(L, slot[j], pt);
			a[k++] = host_word(L, vreg(elem_addr(L, s.reg, vimm(0, t_usize), sp), NULL), sp);
			a[k++] = host_word(L, len_of(L, s.reg, sp), sp);
		} else if (is_ref(pt) && (host_scalar(pt->a) || pt->a->kind == TY_ARRAY ||
					   pt->a->kind == TY_STRUCT)) {
			a[k++] = host_word(L, rv(L, slot[j], pt), sp);   /* an address */
		} else {
			error_at(sp, "'%s' takes a %s, which does not cross the host boundary (an integer, a "
				 "slice, a one-field struct or a reference does; a Str has no NUL terminator: "
				 "docs/targets.md)", fd->name, tys(pt));
			stop(L);
		}
		for (uint32_t i = 0; i < k; i++) {
			if (n >= lim + (sc ? 1 : 0)) {
				error_at(sp, "'%s' passes more than %u words at the host boundary", fd->name, lim);
				stop(L);
			}
			w[n++] = opnd(a[i]);
		}
	}
	uint32_t words = n - (sc ? 1 : 0), want = sc ? sc->args : im->args;
	if (words != want) {
		error_at(sp, "'%s' passes %u word%s at the host boundary, but the manifest's %s entry "
			 "'%s' takes %u", fd->name, words, words == 1 ? "" : "s", sc ? "SYSCALLS" : "IMPORTS",
			 bname, want);
		stop(L);
	}
	const char *cname = NULL;
	if (sc) {
		w[0] = opnd(vimm(sc->nr, i64));
	} else {   /* the C name: the Mach-O symbol without its leading underscore */
		cname = im->symbol && im->symbol[0] == '_' ? im->symbol + 1 : im->symbol;
		if (!cname || !*cname)
			cname = im->name;
	}
	struct type *rt = norm(ft->a);
	int none = !rt || rt->kind == TY_UNIT || rt->kind == TY_NEVER;
	uint32_t r = intrinsic(L, sc ? IRI_SYSCALL : IRI_IMPORT, sc ? sc->name : cname, i64, w, n,
			       IR_NONE, sp);
	struct val raw = vreg(r, i64);
	if (none)
		return vnone();
	if (host_scalar(rt))
		return deliver(L, vreg(op1(L, IR_CAST, rt, raw, sp), rt), d, sp);
	if (handle_field(rt)) {
		struct dest dd = need_dest(L, rt, d, sp);
		host_put(L, dd.reg, rt, raw, sp);
		return dest_val(&dd);
	}
	struct type *ok = rt->kind == TY_RESULT ? norm(rt->a) : NULL;
	struct type *ef = rt->kind == TY_RESULT ? handle_field(rt->b) : NULL;
	if (!ok || !ef || !(ok->kind == TY_UNIT || host_scalar(ok) || handle_field(ok))) {
		error_at(sp, "'%s' gives a %s, which the host boundary does not make (an integer, a "
			 "one-field struct, or a Result of one of them or () with Errno does: docs/targets.md)",
			 fd->name, tys(rt));
		stop(L);
	}
	/* Result<T, Errno>: which words are errors, and the errno. */
	struct dest dd = need_dest(L, rt, d, sp);
	struct val iserr, okw = raw;
	if (sc) {   /* the kernel's -4095..-1 */
		struct type *u64 = ity(L, "u64");
		struct val u = vreg(op1(L, IR_CAST, u64, raw, sp), u64);
		iserr = vreg(op2(L, IR_GE, t_bool, u, vimm(-4095, u64), sp), t_bool);
	} else if (host_scalar(ok) && ok->bits == 64) {   /* ssize_t, off_t, a pointer: -1 */
		iserr = vreg(op2(L, IR_EQ, t_bool, raw, vimm(-1, i64), sp), t_bool);
	} else {   /* an int: -1 in its low 32 bits */
		struct type *i32 = ity(L, "i32");
		struct val lo = vreg(op1(L, IR_CAST, i32, raw, sp), i32);
		iserr = vreg(op2(L, IR_EQ, t_bool, lo, vimm(-1, i32), sp), t_bool);
		okw = vreg(op1(L, IR_CAST, i64, lo, sp), i64);
	}
	uint32_t eb = new_block(L), ob = new_block(L), join = new_block(L);
	cbr(L, iserr, eb, ob, sp);
	set_cur(L, eb);
	set_tag(L, dd.reg, 1, sp);
	struct val code;
	if (sc) {
		code = vreg(op1(L, IR_NEG, i64, raw, sp), i64);
	} else {   /* libSystem: *__error() */
		const struct host_import *ei = host_import(hm, "__error");
		if (!ei) {
			error_at(sp, "'%s' gives a Result<_, Errno>, but host %s's manifest has no IMPORTS "
				 "entry '__error' to read errno with", fd->name, hm->name);
			stop(L);
		}
		const char *en = ei->symbol && ei->symbol[0] == '_' ? ei->symbol + 1 : ei->name;
		uint32_t p = intrinsic(L, IRI_IMPORT, en, i64, NULL, 0, IR_NONE, sp);
		struct type *i32 = ity(L, "i32");
		struct val pa = vreg(op1(L, IR_CAST, t_usize, vreg(p, i64), sp), t_usize);
		struct type *rt32 = ref_to(L, i32, IRS_RAM, 0);
		uint32_t at = op1(L, IR_CAST, rt32, pa, sp);
		code = host_word(L, vreg(load(L, at, sp), i32), sp);
	}
	host_put(L, payload_addr(L, dd.reg, 1, 0, sp), rt->b, code, sp);
	br(L, join, sp);
	set_cur(L, ob);
	set_tag(L, dd.reg, 0, sp);
	if (ok->kind != TY_UNIT)
		host_put(L, payload_addr(L, dd.reg, 0, 0, sp), ok, okw, sp);
	br(L, join, sp);
	set_cur(L, join);
	return dest_val(&dd);
}

/* ---- std.thread (docs/threads.md §5, §6) --------------------------------- */

static struct decl *thread_decl(struct lower *L, const char *name)
{
	for (uint32_t i = 0; i < L->p->nmods; i++)
		if (L->p->mods[i]->std && (!strcmp(L->p->mods[i]->name, "thread") ||
		    !strcmp(L->p->mods[i]->name, "std.thread")))
			return symtab_get(&L->p->mods[i]->items, intern_cstr(&L->p->names, name));
	return NULL;
}

/* call @thread.NAME(q): a u32 when ret. */
static uint32_t thread_rt_call(struct lower *L, const char *name, uint32_t q, int ret, span sp)
{
	struct decl *fd = thread_decl(L, name);
	if (!fd || fd->kind != DK_FN || !fd->node) {
		error_at(sp, "std.thread has no fn %s, which a queue's lowering calls (docs/stdlib.md)",
			 name);
		stop(L);
	}
	struct ir_func *g = instance(L, fd, NULL, 0, NULL, 0, sp);
	if (!g)
		stop(L);
	struct ir_opnd o[1] = {OR(q)};
	struct ir_insn c = mk(IR_CALL, sp);
	c.callee = g;
	c.a = o;
	c.n = 1;
	c.dst = ret ? new_reg(L, ity(L, "u32"), NULL) : IR_NONE;
	emit(L, &c);
	return c.dst;
}

/* The linker merges shared statics by name. Keep the readable spelling
 * when unique, but disambiguate equal (or truncated) display names from
 * distinct modules and generic specializations. */
struct queue_name {
	struct type *ty;
	char name[96];
	uint32_t id;
	struct queue_name *next;
};

static const char *thread_queue_name(struct program *p, struct type *t)
{
	char display[96];
	type_str(t, display, sizeof display);
	int collision = 0;
	for (struct queue_name *q = p->queue_names; q; q = q->next) {
		if (q->ty == t)
			return q->name;
		if (!strcmp(q->name, display))
			collision = 1;
	}
	struct queue_name *q = arena_alloc(&p->a, sizeof *q);
	q->ty = t;
	q->next = p->queue_names;
	q->id = q->next ? q->next->id + 1 : 0;
	if (threads_owner(t) || collision)
		snprintf(q->name, sizeof q->name, "typed.%u", q->id);
	else
		strcpy(q->name, display);
	p->queue_names = q;
	return q->name;
}

/* The queue of t (§6): its head, a QHead, or its buffer, [T; QUEUE]. */
static struct ir_static *thread_queue(struct lower *L, struct type *t, int buf, span sp)
{
	char name[160];
	snprintf(name, sizeof name, buf ? "thread.q.%s.buf" : "thread.q.%s", thread_queue_name(L->p, t));
	for (uint32_t i = 0; i < L->ir->nstatics; i++)
		if (!L->ir->statics[i]->decl && !strcmp(L->ir->statics[i]->name, name))
			return L->ir->statics[i];
	struct decl *qd = thread_decl(L, buf ? "QUEUE" : "QHead");
	struct type *ty = NULL;
	if (buf && qd && qd->kind == DK_CONST && qd->val && qd->val->kind == CV_INT)
		ty = t_array(t, ARR_FIXED, (uint32_t)qd->val->u.i, NULL);
	else if (!buf && qd && qd->kind == DK_STRUCT)
		ty = t_named(TY_STRUCT, qd, NULL, 0);
	if (!ty) {
		error_at(sp, "std.thread has no %s, which a queue's lowering needs (docs/stdlib.md)",
			 buf ? "const QUEUE" : "struct QHead");
		stop(L);
	}
	need_type(L, ty, sp);
	struct ir_static *s = ir_static_new(L->ir, arena_strndup(&L->ir->a, name, strlen(name)), ty,
					    IRS_RAM);
	s->var = 1;
	s->shared = 1;
	s->sp = sp;
	return s;
}

/* The thread fn an argument names: the fn itself, or a fn parameter of an
 * expansion bound to one (thread.spawn's f). */
static struct decl *thread_fn_of(struct lower *L, struct node *a)
{
	a = unparen(a);
	struct decl *d = a && (a->kind == N_IDENT || a->kind == N_MEMBER) ? real(a->decl) : NULL;
	if (d && (d->kind == DK_PARAM || d->kind == DK_LOCAL)) {
		struct binding *b = lookup(L, d);
		d = b && b->kind == B_FN ? b->fn : NULL;
	}
	return d && d->kind == DK_FN && d->node && threads_index(L->p, d->node) ? d : NULL;
}

static struct val thread_intrinsic(struct lower *L, struct node *x, struct decl *fd,
				   struct node **slot, struct dest *d)
{
	span sp = x->sp;
	const char *m = fd->name;
	struct type *u32 = ity(L, "u32");
	if (!strcmp(m, "start") || !strcmp(m, "start_value") || !strcmp(m, "start_async")) {
		/* intrinsic thread_start.NAME(slot), k the program (§5) */
		struct decl *td = thread_fn_of(L, slot[0]);
		if (!td) {
			error_at(slot[0] ? slot[0]->sp : sp, "thread.start starts a #[thread] fn's program, "
				 "and this names none (docs/stdlib.md)");
			stop(L);
		}
		struct type *i64 = ity(L, "i64");
		struct ir_opnd a[1] = {opnd(rv(L, slot[1], t_usize))};
		struct ir_insn in = mk(IR_INTRINSIC, sp);
		in.aux = IRI_THREAD_START;
		in.name = td->name;
		in.k = threads_index(L->p, td->node);
		in.dst = new_reg(L, i64, NULL);
		in.a = a;
		in.n = 1;
		emit(L, &in);
		return deliver(L, vreg(in.dst, i64), d, sp);
	}
	if (!strcmp(m, "reap")) {
		struct ir_opnd a[1] = {opnd(rv(L, slot[0], t_usize))};
		intrinsic(L, IRI_THREAD_REAP, NULL, NULL, a, 1, IR_NONE, sp);
		return vnone();
	}
	int put = !strcmp(m, "qput"), get = !strcmp(m, "qget"), poll = !strcmp(m, "qpoll");
	int offer = !strcmp(m, "qoffer");
	if (!put && !get && !poll && !offer) {
		error_at(sp, "'%s' is declared #[intrinsic] in std.thread, and the lowering has no "
			 "built-in of that name", m);
		stop(L);
	}
	struct type *t = get ? nty(L, x) : nty(L, slot[0]);
	if (poll && t->kind == TY_REF)
		t = t->a;
	t = norm(t);
	/* Generic wrappers may only reveal the payload at specialization. */
	if (poll || offer || !threads_owner(t)) {
		char path[192];
		type_str(t, path, sizeof path);
		const char *why = cores_not_flat(t, path, sizeof path);
		if (why) {
			error_at(sp, "%s cannot transfer %s: %s", m, path, why);
			stop(L);
		}
	}
	uint32_t h = global(L, thread_queue(L, t, 0, sp), sp);
	if (put) {
		/* put_begin waits for room and gives the slot, the lock held */
		struct val v = rv(L, slot[0], t);
		uint32_t i = thread_rt_call(L, "put_begin", h, 1, sp);
		uint32_t b = global(L, thread_queue(L, t, 1, sp), sp);
		uint32_t at = elem_addr(L, b, vreg(op1(L, IR_CAST, t_usize, vreg(i, u32), sp), t_usize), sp);
		struct dest ed = {D_MEM, at, t};
		deliver(L, v, &ed, sp);
		thread_rt_call(L, "put_end", h, 0, sp);
		return vnone();
	}
	if (get) {
		struct dest dd = need_dest(L, t, d, sp);
		uint32_t i = thread_rt_call(L, "get_begin", h, 1, sp);
		uint32_t b = global(L, thread_queue(L, t, 1, sp), sp);
		uint32_t at = elem_addr(L, b, vreg(op1(L, IR_CAST, t_usize, vreg(i, u32), sp), t_usize), sp);
		deliver(L, ir_is_scalar(t) ? vreg(load(L, at, sp), t) : vmem(at, t), &dd, sp);
		thread_rt_call(L, "get_end", h, 0, sp);
		return dest_val(&dd);
	}
	/* Neither nonblocking operation holds the lock on failure. Evaluate
	 * the argument before taking it, including any nested queue calls. */
	struct val arg = rv(L, slot[0], nty(L, slot[0]));
	struct decl *qd = thread_decl(L, "QUEUE");
	int64_t qn = qd && qd->val && qd->val->kind == CV_INT ? qd->val->u.i : 0;
	uint32_t r = new_reg(L, t_bool, NULL);
	uint32_t i = thread_rt_call(L, offer ? "offer_begin" : "poll_begin", h, 1, sp);
	uint32_t some = new_block(L), none = new_block(L), join = new_block(L);
	cbr(L, vreg(op2(L, IR_EQ, t_bool, vreg(i, u32), vimm(qn, u32), sp), t_bool), none, some, sp);
	set_cur(L, some);
	uint32_t b = global(L, thread_queue(L, t, 1, sp), sp);
	uint32_t at = elem_addr(L, b, vreg(op1(L, IR_CAST, t_usize, vreg(i, u32), sp), t_usize), sp);
	if (offer) {
		struct dest ed = {D_MEM, at, t};
		deliver(L, arg, &ed, sp);
		thread_rt_call(L, "put_end", h, 0, sp);
	} else {
		struct dest od = {D_MEM, arg.reg, t};
		deliver(L, ir_is_scalar(t) ? vreg(load(L, at, sp), t) : vmem(at, t), &od, sp);
		thread_rt_call(L, "get_end", h, 0, sp);
	}
	copy_to(L, r, vimm(1, t_bool), sp);
	br(L, join, sp);
	set_cur(L, none);
	copy_to(L, r, vimm(0, t_bool), sp);
	br(L, join, sp);
	set_cur(L, join);
	return deliver(L, vreg(r, t_bool), d, sp);
}

static struct val intrinsic_call(struct lower *L, struct node *x, struct decl *fd,
				 struct node **slot, struct dest *d, int mode)
{
	static const int known[] = {IRI_PENDING, IRI_SLOTS, IRI_POLL, IRI_CLI, IRI_SEI, IRI_SLEEP,
				    IRI_BOOT, IRI_BOUND, IRI_UART_TX, IRI_RESTART,
				    IRI_TEST_CASE, IRI_TEST_CASE_WIDE, IRI_TEST_VERDICT,
				    IRI_WAKE_BITS, IRI_TAKE_READY,
				    IRI_TQ_WHEN, IRI_TQ_SET_WHEN, IRI_TQ_WHO, IRI_TQ_SET_WHO,
				    IRI_MASK, IRI_UNMASK, IRI_RUN_CODE, IRI_TAKE_LEVEL, IRI_POLL_LEVEL,
				    IRI_INSTANCE, IRI_POLL_INSTANCE,
				    IRI_PEND_TOP, IRI_LEVELS_START, IRI_TOP, IRI_MASK_TO, IRI_UNMASK_TO,
				    IRI_SEV, IRI_WFE, IRI_FENCE, IRI_ROM_U16, IRI_ROM_CALL};
	struct type *ft = fd->ty;
	span sp = x->sp;
	int id = -1;
	int folded = exec_full_cond(L, x);
	if (folded >= 0)   /* a constant (docs/exec.md §14.1, §15) */
		return deliver(L, vimm(folded, t_bool), d, sp);
	if (is_core_call(x))   /* hal.cpu.core_number(): the program's core (docs/cores.md §2) */
		return deliver(L, vimm(L->ir->core, ity(L, "u8")), d, sp);
	/* hal.traits.addr_of(r): the bus address a reference holds, as a u32
	 * (docs/dma.md §2): a cast, no built-in of its own. */
	if (!strcmp(fd->name, "addr_of") && ft->n == 1 && slot[0] && mode == M_CALL &&
	    fd->mod && !strcmp(fd->mod->name, "hal.traits")) {
		struct type *u32 = ity(L, "u32");
		struct val r = rv(L, slot[0], nty(L, slot[0]));
		struct val a = vreg(op1(L, IR_CAST, t_usize, r, sp), t_usize);
		if (norm(t_usize) != u32)
			a = vreg(op1(L, IR_CAST, u32, a, sp), u32);
		return deliver(L, a, d, sp);
	}
	/* sync.word(v) and sync.of_word<T>(w): an integer of at most 4 bytes
	 * as the u32 a FIFO carries, and back (docs/cores.md §4): casts. */
	if ((!strcmp(fd->name, "word") || !strcmp(fd->name, "of_word")) && ft->n == 1 && slot[0] &&
	    mode == M_CALL && fd->mod && !strcmp(fd->mod->name, "sync")) {
		struct type *u32 = ity(L, "u32");
		int to_word = fd->name[0] == 'w';
		struct type *t = to_word ? nty(L, slot[0]) : nty(L, x);
		if (t->kind != TY_INT || t->bits > 32)
			unsupported(L, sp, "a FIFO word of a type that is not an integer of at most 4 bytes");
		struct val r = rv(L, slot[0], to_word ? t : u32);
		struct val a = t == u32 ? r : vreg(op1(L, IR_CAST, to_word ? u32 : t, r, sp),
						   to_word ? u32 : t);
		return deliver(L, a, d, sp);
	}
	/* collections.map.key_bits(k) and key_bytes(k): a map's key as the
	 * integer it hashes and compares by, or the bytes of a byte-string key
	 * (docs/stdlib.md): casts. key_str<K>() folds (exec_full_cond),
	 * so only one of them is lowered per instance. */
	/* collections.map.key_mix(k) and key_eq(a, b): a struct, tuple or fixed
	 * array key's hash, before the final mix, and whether two are equal,
	 * scalar by scalar (key_walk; docs/stdlib.md). key_flat<K>() folds. */
	if ((!strcmp(fd->name, "key_mix") || !strcmp(fd->name, "key_eq")) &&
	    ft->n == (fd->name[4] == 'e' ? 2u : 1u) && slot[0] && (ft->n == 1 || slot[1]) &&
	    mode == M_CALL && fd->mod && fd->mod->std &&
	    (!strcmp(fd->mod->name, "collections.map") || !strcmp(fd->mod->name, "std.collections.map"))) {
		struct type *at, *bt, *u64 = ity(L, "u64");
		uint32_t leaves = 0, pa = agg_addr(L, slot[0], &at);
		struct type *w = key_wide(at, 0) ? u64 : ity(L, "u32");
		if (ft->n == 1) {
			struct val h = key_walk(L, pa, 0, 0, at, vimm(0, w), sp, 0, &leaves);
			if (h.kind != V_IMM && w != u64)
				h = vreg(op1(L, IR_CAST, u64, h, sp), u64);
			return deliver(L, h.kind == V_IMM ? vimm(0, u64) : h, d, sp);
		}
		uint32_t pb = agg_addr(L, slot[1], &bt);
		struct val ne = key_walk(L, pa, pb, 1, at, vimm(0, w), sp, 0, &leaves);
		if (ne.kind == V_IMM)   /* no scalars at all: always equal */
			return deliver(L, vimm(1, t_bool), d, sp);
		return deliver(L, vreg(op2(L, IR_EQ, t_bool, ne, vimm(0, ne.ty), sp), t_bool), d, sp);
	}
	if ((!strcmp(fd->name, "key_bits") || !strcmp(fd->name, "key_bytes")) && ft->n == 1 &&
	    slot[0] && mode == M_CALL && fd->mod && fd->mod->std &&
	    (!strcmp(fd->mod->name, "collections.map") || !strcmp(fd->mod->name, "std.collections.map"))) {
		struct type *t = nty(L, slot[0]);
		if (fd->name[4] == 'b' && fd->name[5] == 'i') {
			struct type *u64 = ity(L, "u64");
			if (!map_int_key(t))
				error_at(sp, "%s cannot be a map's key: a key is an integer, a bool, a "
					 "byte string (&[u8]), or a struct, tuple, fixed array or "
					 "fixed-mode enum of integers and bools (docs/stdlib.md)", tys(t));
			struct val r = rv(L, slot[0], t);
			if (t->kind == TY_BOOL || (t->kind == TY_INT && norm(t) != u64))
				r = vreg(op1(L, IR_CAST, u64, r, sp), u64);
			return deliver(L, r, d, sp);
		}
		return deliver(L, rv(L, slot[0], t), d, sp);
	}
	if (!strcmp(fd->name, "start") && ft->n == 1 && slot[0] && mode == M_CALL && fd->mod &&
	    !strcmp(fd->mod->name, "hal.device"))   /* core.NAME.start() (docs/cores.md §11) */
		return core_start_call(L, slot[0], sp);
	/* A host manifest's system call or import (docs/host.md §9). A shared
	 * boundary, e.g. Darwin libSystem, re-exports its wrappers through the
	 * manifest. Only intrinsics of this host can cross the boundary. */
	if (L->p->host_mf && L->p->host_mf->mod && !strncmp(fd->name, "sys_", 4) &&
	    real(symtab_get(&L->p->host_mf->mod->items, fd->name)) == fd)
		return host_call(L, x, fd, slot, d, mode);
	/* Linear memory indices count 64 KiB pages. memory.grow has a
	 * side effect even when the caller ignores the old size. */
	if (mode == M_CALL && fd->mod && !strcmp(fd->mod->name, "hal.wasm")) {
		for (int op = IRI_WASM_SIZE; op <= IRI_WASM_COPY; op++) {
			if (strcmp(fd->name, ir_intrinsic_name(op)))
				continue;
			if (!L->p->host_mf || L->p->host_mf->arch != HOST_ARCH_WASM32) {
				error_at(sp, "hal.wasm.%s requires a WebAssembly target (--host wasm32 or wasm32-wasi)",
					 fd->name);
				stop(L);
			}
			struct ir_opnd args[2];
			assert(ft->n <= 2);
			for (uint32_t j = 0; j < ft->n; j++)
				args[j] = opnd(rv(L, slot[j], ft->list[j]));
			struct type *result = op == IRI_WASM_FILL || op == IRI_WASM_COPY ? NULL : t_usize;
			uint32_t r = intrinsic(L, op, NULL, result, args, ft->n, IR_NONE, sp);
			return result ? deliver(L, vreg(r, result), d, sp) : vnone();
		}
	}
	/* hal.host's views of the process's own memory (docs/host.md §9.1):
	 * mem_u8(a) and mem_word(a), a load at an address the OS gave (argv,
	 * envp), as the errno of an import is read: a cast and a load. */
	if (L->p->host_mf && fd->mod && !strcmp(fd->mod->name, "hal.host") && ft->n == 1 && slot[0] &&
	    mode == M_CALL && (!strcmp(fd->name, "mem_u8") || !strcmp(fd->name, "mem_u32") ||
			       !strcmp(fd->name, "mem_u64") || !strcmp(fd->name, "mem_word"))) {
		/* mem_u32: one 32-bit load, an io_uring ring's index (docs/os.md §3.4) */
		struct type *t = !strcmp(fd->name, "mem_u8") ? ity(L, "u8") :
			!strcmp(fd->name, "mem_u32") ? ity(L, "u32") :
			!strcmp(fd->name, "mem_u64") ? ity(L, "u64") : t_usize;
		struct val a = rv(L, slot[0], t_usize);
		uint32_t at = op1(L, IR_CAST, ref_to(L, t, IRS_RAM, 0), a, sp);
		return deliver(L, vreg(load(L, at, sp), t), d, sp);
	}
	/* hal.host's addr(b): the address of a slice's first byte, a usize */
	if (L->p->host_mf && fd->mod && !strcmp(fd->mod->name, "hal.host") && ft->n == 1 && slot[0] &&
	    mode == M_CALL && !strcmp(fd->name, "addr")) {
		struct val b = rv(L, slot[0], ft->list[0]);
		struct val a = vreg(elem_addr(L, b.reg, vimm(0, t_usize), sp), NULL);
		uint32_t r = op1(L, IR_CAST, t_usize, a, sp);
		return deliver(L, vreg(r, t_usize), d, sp);
	}
	if (L->p->host_mf && fd->mod && !strcmp(fd->mod->name, "hal.host") &&
	    mode == M_CALL && !strcmp(fd->name, "invalidate") && ft->n == 1 && slot[0]) {
		(void)rv(L, slot[0], nty(L, slot[0]));
		return vnone();
	}
	/* hal.host's size_of<T>(): T's bytes in its layout, an immediate
	 * (docs/host.md §9.1): what std.gpu copies into a mapped buffer per
	 * element (docs/gpu.md §5.3) */
	if (L->p->host_mf && fd->mod && !strcmp(fd->mod->name, "hal.host") && ft->n == 0 &&
	    mode == M_CALL && (!strcmp(fd->name, "size_of") || !strcmp(fd->name, "plain_align")) &&
	    x->a && x->a->kind == N_INST && x->a->n == 1) {
		struct type *t = T(L, x->a->list[0]->ty);
		if (!strcmp(fd->name, "plain_align")) {
			if (!plain_data(t)) {
				char buf[160];
				error_at(sp, "cannot map %s as plain data; use a nonempty fixed layout "
					 "of numbers, arrays or records that fits in 32 bits", type_str(t, buf, sizeof buf));
				stop(L);
			}
			return deliver(L, vimm(t->align, t_usize), d, sp);
		}
		if (!t || type_layout(t) != 0 || t->varsize)
			unsupported(L, sp, "size_of of a type with no fixed size");
		return deliver(L, vimm(t ? t->size : 0, t_usize), d, sp);
	}
	/* hal.host's addr_of(r): the address a reference holds, a usize */
	if (L->p->host_mf && fd->mod && !strcmp(fd->mod->name, "hal.host") && ft->n == 1 && slot[0] &&
	    mode == M_CALL && !strcmp(fd->name, "addr_of")) {
		struct val r = rv(L, slot[0], nty(L, slot[0]));
		return deliver(L, vreg(op1(L, IR_CAST, t_usize, r, sp), t_usize), d, sp);
	}
	/* hal.host's view(owner, addr, len) and view_mut: len bytes the OS
	 * mapped at addr as a slice (docs/os.md §9): a cast to a reference in
	 * the mapped space and a slice of it; owner is for root inference */
	if (L->p->host_mf && fd->mod && !strcmp(fd->mod->name, "hal.host") && ft->n == 3 &&
	    slot[1] && slot[2] && mode == M_CALL &&
	    (!strcmp(fd->name, "view") || !strcmp(fd->name, "view_mut"))) {
		int mut = fd->name[4] == '_';
		if (slot[0])
			(void)rv(L, slot[0], nty(L, slot[0]));
		struct val a = rv(L, slot[1], t_usize), n = rv(L, slot[2], t_usize);
		struct type *u8 = ity(L, "u8");
		uint32_t at = op1(L, IR_CAST, ref_to(L, t_array(u8, ARR_FIXED, 1, NULL), IRS_MAPPED, mut),
				  a, sp);
		return deliver(L, vreg(mkslice(L, at, vimm(0, t_usize), n, sp), NULL), d, sp);
	}
	/* hal.host's view_as<E, T>(owner, addr, count) and view_mut_as: count
	 * values of E at addr, view's typed form (docs/host.md §9.1, std.gpu's
	 * buffers as slices, docs/gpu.md §11) */
	if (L->p->host_mf && fd->mod && !strcmp(fd->mod->name, "hal.host") && ft->n == 3 &&
	    slot[1] && slot[2] && mode == M_CALL && x->a && x->a->kind == N_INST && x->a->n == 2 &&
	    (!strcmp(fd->name, "view_as") || !strcmp(fd->name, "view_mut_as"))) {
		int mut = fd->name[4] == '_';
		struct type *e = T(L, x->a->list[0]->ty);
		if (!e || type_layout(e) != 0 || e->varsize)
			unsupported(L, sp, "view_as of a type with no fixed size");
		if (slot[0])
			(void)rv(L, slot[0], nty(L, slot[0]));
		struct val a = rv(L, slot[1], t_usize), n = rv(L, slot[2], t_usize);
		uint32_t at = op1(L, IR_CAST, ref_to(L, t_array(e, ARR_FIXED, 1, NULL), IRS_MAPPED, mut),
				  a, sp);
		return deliver(L, vreg(mkslice(L, at, vimm(0, t_usize), n, sp), NULL), d, sp);
	}
	/* hal.host's exit(status): the process ends (docs/host.md §9.1); its
	 * end(status): the program does, which is the process in main's and
	 * the thread in a thread program's (docs/threads.md §2) */
	if ((!strcmp(fd->name, "exit") || !strcmp(fd->name, "end")) && ft->n == 1 && slot[0] &&
	    mode == M_CALL && fd->mod && !strcmp(fd->mod->name, "hal.host")) {
		struct ir_opnd a[1] = {opnd(rv(L, slot[0], ity(L, "i32")))};
		int iid = fd->name[0] == 'e' && fd->name[1] == 'n' && L->ir->thread ? IRI_THREAD_EXIT
			: IRI_EXIT;
		intrinsic(L, iid, NULL, NULL, a, 1, IR_NONE, sp);
		trap(L, IRT_UNREACHABLE, sp);
		return vnone();
	}
	/* std.thread's built-ins (docs/threads.md §5, §6) */
	if (L->p->host_mf && fd->mod && fd->mod->std &&
	    (!strcmp(fd->mod->name, "thread") || !strcmp(fd->mod->name, "thread.blocking") ||
	     !strcmp(fd->mod->name, "std.thread") || !strcmp(fd->mod->name, "std.thread.blocking")) &&
	    mode == M_CALL)
		return thread_intrinsic(L, x, fd, slot, d);
	/* Private to the dispatched bodies of std.crypto.aes128. */
	if (L->p->host_mf && fd->mod && fd->mod->std &&
	    (!strcmp(fd->mod->name, "crypto.aes128") || !strcmp(fd->mod->name, "std.crypto.aes128"))) {
		if (!strcmp(fd->name, "aes_enc")) id = IRI_AES_ENC;
		if (!strcmp(fd->name, "aes_dec")) id = IRI_AES_DEC;
		if (!strcmp(fd->name, "aes_feedback")) id = IRI_AES_FEEDBACK;
	}
	/* Private to std.math.crc32c's feature-dispatched host loop. */
	if (L->p->host_mf && fd->mod && fd->mod->std && !strcmp(fd->name, "crc32c64") &&
	    (!strcmp(fd->mod->name, "math.crc32c") || !strcmp(fd->mod->name, "std.math.crc32c")))
		id = IRI_CRC32C64;
	for (size_t k = 0; k < sizeof known / sizeof *known; k++)
		if (!strcmp(ir_intrinsic_name(known[k]), fd->name))
			id = known[k];
	if (id < 0) {
		error_at(sp, "'%s' is declared #[intrinsic], but the IR has no built-in of that name",
			 fd->name);
		stop(L);
	}
	if (mode != M_CALL)
		unsupported(L, sp, "spawning a built-in");
	struct ir_opnd args[IR_MAX_ARGS];
	for (uint32_t j = 0; j < ft->n; j++) {
		if (!slot[j])
			unsupported(L, sp, "a call with a missing argument");
		args[j] = opnd(rv(L, slot[j], ft->list[j]));
	}
	struct type *rt = fd->node->flags & NF_ASYNC ? t_wrap(TY_FUTURE, ft->a)
		: ft->a->kind == TY_UNIT ? NULL : norm(ft->a);
	uint32_t r = intrinsic(L, id, NULL, rt, args, ft->n, IR_NONE, sp);
	return rt ? deliver(L, vreg(r, rt), d, sp) : vnone();
}

/* ---- return … from (§2): the chain's hidden Result ---------------------- */

static void leave(struct lower *L, span sp);
static void ret_val(struct lower *L, struct val v, span sp);
static struct val emit_return(struct lower *L, struct node *value, span sp);
static void copy_payload(struct lower *L, uint32_t src, uint32_t var, struct dest *dst, span sp);

/* fd's role as a member of a `return … from` chain: an IR function whose
 * result is Result<T, payload>. NULL when it has none (a function with
 * fn parameters is expanded inline and unwinds with its caller). */
static const struct rfrom *member_of(struct lower *L, struct decl *fd)
{
	if (!fd || !fd->node || (fd->node->flags & NF_ASYNC) || has_fn_param(fd->ty))
		return NULL;
	return rfrom_find(L->p, fd->node, 0);
}

/* The frame that a return to target lands in: target's own (the IR
 * function, or an expansion of it), else NULL: the IR function must be
 * a member of target's chain. */
static struct frame *target_frame(struct lower *L, struct node *target)
{
	for (struct frame *F = L->fr; F; F = F->inl ? F->up : NULL)
		if (F->fn == target)
			return F;
	return NULL;
}

/* A chain member returns its Err (leave() would set Ok). */
static void unwind_ret(struct lower *L, span sp)
{
	ds_reset(L, 0, sp);
	struct ir_insn in = mk(IR_RET, sp);
	emit(L, &in);
}

/* An unwind reached the frame it returns from or passes through: in the
 * target, the payload at a (variant 1 of a Result there) is the result,
 * as Err(payload) when it wraps; in a member, it goes on up as the
 * member's own Err. */
static void unwind(struct lower *L, uint32_t a, struct node *target, span sp)
{
	struct frame *save = L->fr;
	struct frame *F = target_frame(L, target);
	const struct rfrom *tr = rfrom_find(L->p, target, 1);
	if (F) {
		L->fr = F;
		if (tr && tr->wrap) {
			set_tag(L, F->rd.reg, 1, sp);
			struct dest ed = {D_MEM, payload_addr(L, F->rd.reg, 1, 0, sp), F->ret->b};
			if (F->ret->b->kind != TY_UNIT)
				copy_payload(L, a, 1, &ed, sp);
			leave(L, sp);
		} else if (F->rkind == R_NONE) {
			leave(L, sp);
		} else if (F->rkind == R_MEM || F->inl) {
			copy_payload(L, a, 1, &F->rd, sp);
			leave(L, sp);
		} else {
			struct dest dd = need_dest(L, F->ret, NULL, sp);
			copy_payload(L, a, 1, &dd, sp);
			ret_val(L, dest_val(&dd), sp);
		}
		L->fr = save;
		return;
	}
	const struct rfrom *rm = member_of(L, L->f->decl);
	if (!rm || rm->target != target)
		unsupported(L, sp, "a return to '%s' from '%s', which is not on its chain",
			    target->name, L->f->name);
	struct type *p = rm->payload;
	if (p->kind != TY_UNIT) {
		struct dest ed = {D_MEM, payload_addr(L, 0, 1, 0, sp), p};
		copy_payload(L, a, 1, &ed, sp);
	}
	set_tag(L, 0, 1, sp);
	unwind_ret(L, sp);
}

/* A call of a chain member: its Result in a temporary, the check `?`
 * makes, and its own T. */
static struct val chain_call(struct lower *L, struct ir_insn *in, struct ir_func *g,
			     struct node *target, int never, struct dest *d, span sp)
{
	uint32_t a = temp(L, g->ret, NULL, sp);
	in->sret = a;
	emit(L, in);
	uint32_t okb = new_block(L), errb = new_block(L);
	cbr(L, is_variant(L, a, 0, sp), okb, errb, sp);
	set_cur(L, errb);
	unwind(L, a, target, sp);
	set_cur(L, okb);
	if (never) {
		trap(L, IRT_UNREACHABLE, sp);
		return vnone();
	}
	struct type *t = g->ret->a;
	if (t->kind == TY_UNIT)
		return vnone();
	return deliver(L, vmem(payload_addr(L, a, 0, 0, sp), t), d, sp);
}

/* return e from f: in f (or an expansion of it) a return, of Err(e) when
 * the checker marked it so (x->op); in a member of f's chain, the
 * member's Err with e as the payload f's chain carries. */
static struct val return_from(struct lower *L, struct node *x)
{
	span sp = x->sp;
	struct node *fx = unparen(x->b);
	struct decl *fd = fx ? real(fx->decl) : NULL;
	struct node *target = fd ? fd->node : NULL;
	const struct rfrom *tr = target ? rfrom_find(L->p, target, 1) : NULL;
	if (!tr)
		unsupported(L, sp, "a 'return ... from' that gyr check did not see");
	struct frame *save = L->fr;
	struct frame *F = target_frame(L, target);
	if (F) {
		L->fr = F;
		if (x->op == 1) {
			struct type *et = F->ret->b;
			struct dest ed = {D_MEM, payload_addr(L, F->rd.reg, 1, 0, sp), et};
			ex(L, x->a, et->kind == TY_UNIT ? NULL : &ed);
			if (!ended(L)) {
				set_tag(L, F->rd.reg, 1, sp);
				leave(L, sp);
			}
		} else {
			emit_return(L, x->a, sp);
		}
		L->fr = save;
		return vnone();
	}
	const struct rfrom *rm = member_of(L, L->f->decl);
	if (!rm || rm->target != target)
		unsupported(L, sp, "a return to '%s' from '%s', which is not on its chain",
			    target->name, L->f->name);
	struct type *p = rm->payload;
	if (x->a && p->kind != TY_UNIT) {
		struct dest ed = {D_MEM, payload_addr(L, 0, 1, 0, sp), p};
		if (x->op == 1 && !tr->wrap) {  /* Err(e) as the payload */
			struct dest ed2 = {D_MEM, payload_addr(L, ed.reg, 1, 0, sp), p->b};
			ex(L, x->a, p->b->kind == TY_UNIT ? NULL : &ed2);
			if (!ended(L))
				set_tag(L, ed.reg, 1, sp);
		} else {
			ex(L, x->a, &ed);
		}
	} else if (x->a) {
		ex(L, x->a, NULL);
	}
	if (ended(L))
		return vnone();
	set_tag(L, 0, 1, sp);
	unwind_ret(L, sp);
	return vnone();
}

static struct val direct_call(struct lower *L, struct node *x, struct decl *fd, struct node *recv,
			      struct type **xargs, uint32_t nx, struct dest *d, int mode)
{
	struct node *fnode = fd->node;
	struct type *ft = fd->ty;
	span sp = x->sp;
	struct type *spawn_rt = mode == M_SPAWN ? L->spawn_rt : NULL;
	int dsret = L->dsret;  /* the growing array a growing result builds */
	uint32_t dsretmax = L->dsretmax;
	L->dsret = -1;
	if (attr(fnode, ATTR_COMPTIME)) {
		error_at(sp, "'%s' is #[comptime]: it runs only at compile time, and this call is "
			 "not inside a comptime evaluation", fd->name);
		stop(L);
	}
	/* std.cpu's has(F): the function's instruction set, known now (docs/simd.md §9) */
	if (!fnode->c && fd->mod && fd->mod->std && !strcmp(fd->name, "has") && x->n == 1 &&
	    (!strcmp(fd->mod->name, "cpu") || !strcmp(fd->mod->name, "std.cpu"))) {
		struct node *a = unparen(x->list[0]);
		struct decl *fe = a ? real(a->decl) : NULL;
		int bit = 0, arch = fe ? simd_feature(fe->name, &bit) : SIMD_ARCH_NONE;
		uint32_t set = simd_baseline(L->p) | L->f->feats;
		if (arch == SIMD_ARCH_X86_64 && (set & 4u))
			set |= 2u;   /* avx2 has SSE4.2 */
		int on = arch != SIMD_ARCH_NONE && arch == simd_target_arch(L->p) && (set >> bit & 1u);
		return deliver(L, vimm(on, t_bool), d, sp);
	}
	int is_extern = (fnode->flags & NF_EXTERN) && !fnode->c && !attr(fnode, ATTR_INTRINSIC);
	if (!fnode->c && !attr(fnode, ATTR_INTRINSIC) && !is_extern)
		unsupported(L, sp, "calling '%s', which has no body", fd->name);
	if (is_type_fn(fnode) || has_type_param(ft))
		unsupported(L, sp, "calling '%s', which takes or returns types", fd->name);
	if (ft->n > IR_MAX_ARGS) {
		error_at(sp, "'%s' takes more than IR_MAX_ARGS (%d) arguments", fd->name, IR_MAX_ARGS);
		stop(L);
	}
	/* A wait of exec.full's sync primitives registers a waker of the full
	 * executor: in a program on the micro executor nothing would wake it
	 * (docs/exec.md §14.7; a core block beside a full core 0 is how a
	 * program meets the module, docs/cores.md §2). */
	if ((fnode->flags & NF_ASYNC) && L->p->has_exec && !L->p->exec_full && fd->mod &&
	    !strcmp(fd->mod->name, "exec.full")) {
		error_at(sp, "exec.full's %s waits on a waker of the full executor, and core %u's program "
			 "runs the micro executor: %s (docs/stdlib.md)", fd->name,
			 (unsigned)L->ir->core, L->ir->core ? "[core.N] exec = \"full\" in gyr.toml "
			 "or --exec N=full" : "[std] exec = \"full\" in gyr.toml or --exec full");
		stop(L);
	}
	/* An awaited end of a sync.Spsc, in a program with an executor, waits
	 * on the SIO FIFO's interrupt: a call of sync.wake's plain wanted()
	 * binds its handler (docs/cores.md §5), as a program's wait does
	 * (docs/program.md §14.2): an instance's callees are reached only
	 * after library handlers are bound. */
	if ((fnode->flags & NF_ASYNC) && L->p->has_exec && fd->mod && !strcmp(fd->mod->name, "sync")) {
		struct decl *wd = NULL;
		for (uint32_t i = 0; i < L->p->nmods && !wd; i++)
			if (!strcmp(L->p->mods[i]->name, "sync.wake"))
				wd = symtab_get(&L->p->mods[i]->items, intern_cstr(&L->p->names, "wanted"));
		if (wd && wd->kind == DK_FN && wd->node && ir_lowered_alone(wd->node)) {
			struct ir_func *wf = instance(L, wd, NULL, 0, NULL, 0, sp);
			if (!wf)
				stop(L);
			struct ir_insn wc = mk(IR_CALL, sp);
			wc.callee = wf;
			emit(L, &wc);
		}
	}
	struct node *slot[IR_MAX_ARGS];
	uint32_t np = ft->n;
	arg_slots(fnode, x, recv, slot, np);
	if (!fnode->c && attr(fnode, ATTR_INTRINSIC) && !ir_is_from_bytes(fd))
		return intrinsic_call(L, x, fd, slot, d, mode);

	/* Type arguments: given, or recomputed as the checker unified them. */
	const struct node *gens = fnode->a;
	uint32_t nt = gens ? gens->n : 0;
	struct type *targs[16] = {0};
	if (nt > 16)
		unsupported(L, sp, "more than 16 type arguments");
	for (uint32_t i = 0; i < nx && i < nt; i++)
		targs[i] = xargs[i];
	for (uint32_t k = 0; k < x->n; k++) {  /* a value generic named: max = 32 */
		struct node *a = x->list[k];
		if (a->kind == N_NAMED_ARG && a->ty && a->ty->kind == TY_VALUE)
			for (uint32_t i = 0; i < nt; i++)
				if (gens->list[i]->name == a->name)
					targs[i] = a->ty;
	}
	if (nt) {
		for (uint32_t j = 0; j < np; j++)
			if (slot[j] && slot[j]->kind != N_TRAILING)
				unify(ft->list[j], nty(L, slot[j]), gens, targs);
		unify(ft->a, fnode->flags & NF_ASYNC && nty(L, x)->kind == TY_FUTURE
		      ? nty(L, x)->a : nty(L, x), gens, targs);
		for (uint32_t i = 0; i < nt; i++)
			if (!targs[i] || has_generic(targs[i]))
				unsupported(L, sp, "a call of '%s' whose type argument '%s' cannot be told "
					    "from the call", fd->name, gens->list[i]->name);
	}
	if (has_fn_param(ft) && !is_extern) {
		if (mode != M_CALL || (fnode->flags & NF_ASYNC))
			unsupported(L, sp, "spawning or awaiting a function with fn parameters");
		if (!affine_instance_ok(fd, targs, nt, sp))
			stop(L);
		return expand(L, x, fd, targs, nt, slot, d);
	}

	struct ir_opnd args[IR_MAX_ARGS];
	uint8_t spaces[IR_MAX_ARGS];
	uint32_t ns = 0;
	for (uint32_t j = 0; j < np; j++) {
		struct type *pt = subst(ft->list[j], gens, targs, nt), *actual = NULL;
		if (!slot[j])
			unsupported(L, sp, "a call with a missing argument");
		if (is_extern && pt->kind == TY_FN) {
			/* A #[c_callback] fn handed to C: its address (docs/cabi.md §6). */
			struct node *v = unparen(slot[j]);
			struct decl *cd = v && (v->kind == N_IDENT || v->kind == N_MEMBER) ? real(v->decl) : NULL;
			struct ir_func *cb = cd && cd->kind == DK_FN && cd->node && ir_lowered_alone(cd->node)
				? instance(L, cd, NULL, 0, NULL, 0, slot[j]->sp) : NULL;
			if (!cb || !(cb->flags & IRF_CCALLBACK))
				unsupported(L, slot[j]->sp, "passing C a function that is not a #[c_callback] fn");
			struct ir_insn fa = mk(IR_FNADDR, slot[j]->sp);
			fa.callee = cb;
			fa.dst = new_reg(L, c_fn_ptr(), NULL);
			emit(L, &fa);
			args[j] = OR(fa.dst);
			continue;
		}
		if (is_extern && pt->kind == TY_PTR) {
			/* A raw pointer: the reference or pointer given, as it is
			 * (docs/cabi.md §2). */
			struct type *at = nty(L, slot[j]);
			struct val v = rv(L, slot[j], at);
			if (v.kind != V_REG)
				unsupported(L, slot[j]->sp, "this argument for a raw pointer");
			args[j] = rty(L, v.reg) == pt ? opnd(v) : OR(op1(L, IR_CAST, pt, v, slot[j]->sp));
			continue;
		}
		args[j] = arg_val(L, slot[j], pt, slot[j] == recv, &actual);
		if (space_generic(ft->list[j]))
			spaces[ns++] = (uint8_t)rsp(actual);
	}
	/* One instance per data stack (and max) of each array its pushes
	 * reach (docs/stacks.md §7). */
	uint64_t pushed = ds_pushed(L->p, fnode);
	uint32_t nk = 0;
	uint64_t dskey[DS_RET + 1];
	uint32_t pbase = 0;
	for (uint32_t i = 0; i < np && i < fnode->n; i++) {
		struct decl *pd = fnode->list[i]->decl;
		uint32_t cnt = pd ? ds_gref_count(pd->ty) : 0;
		for (uint32_t ps = 0; ps < cnt && pbase + ps < DS_RET; ps++) {
			if (!(pushed >> (pbase + ps) & 1))
				continue;
			uint32_t mx = 0;
			int k = ds_of_slot(L, slot[i], ps, &mx);
			if (k < 0)
				unsupported(L, sp, "a call of '%s' whose growing array the data-stack pass did "
					    "not place", fd->name);
			dskey[nk++] = (uint32_t)k | (uint64_t)mx << 8;
		}
		pbase += cnt;
	}
	if (pushed >> DS_RET & 1) {
		if (dsret < 0)
			unsupported(L, sp, "a call of '%s' whose growing array the data-stack pass did "
				    "not place", fd->name);
		dskey[nk++] = (uint32_t)dsret | (uint64_t)dsretmax << 8;
	}
	struct ir_func *g = instance_k(L, fd, targs, nt, spaces, ns, dskey, nk, sp);
	if (!g)
		stop(L);
	struct ir_insn in = mk(IR_CALL, sp);
	in.callee = g;
	in.a = args;
	in.n = np;
	if (g->flags & IRF_ASYNC) {
		in.op = mode == M_CALL ? IR_FUTURE : IR_SPAWN;
		if (mode != M_CALL)
			in.k = L->ir->nsites++;
		if (mode == M_SPAWN) {  /* the Result, in place (§2, calls) */
			if (!spawn_rt || spawn_rt->kind != TY_RESULT)
				unsupported(L, sp, "this spawn");
			struct dest dd = call_dest(L, spawn_rt, d, sp);
			in.sret = dd.reg;
			emit(L, &in);
			return deliver(L, dest_val(&dd), d, sp);
		}
		in.aux = mode == M_WAIT;
		in.dst = new_reg(L, t_wrap(mode == M_WAIT ? TY_HANDLE : TY_FUTURE, g->ret), NULL);
		emit(L, &in);
		return deliver(L, vreg(in.dst, rty(L, in.dst)), d, sp);
	}
	if (mode != M_CALL)
		unsupported(L, sp, "spawning a function that is not async");
	const struct rfrom *rm = member_of(L, fd);
	if (rm)
		return chain_call(L, &in, g, rm->target, fd->ty->a->kind == TY_NEVER, d, sp);
	struct type *r = g->ret;
	struct dest dd = call_dest(L, r, d, sp);
	if (dd.kind == D_REG)
		in.dst = dd.reg;
	else if (dd.kind == D_MEM)
		in.sret = dd.reg;
	emit(L, &in);
	/* a sleep that resets is typed never though its function returns
	 * nothing (docs/power.md §2) */
	if (r->kind == TY_NEVER || (x->ty && x->ty->kind == TY_NEVER)) {
		trap(L, IRT_UNREACHABLE, sp);
		return vnone();
	}
	return deliver(L, dest_val(&dd), d, sp);
}

/* A call of a function with fn parameters, expanded in place (§4). */
static struct val expand(struct lower *L, struct node *x, struct decl *fd, struct type **targs,
			 uint32_t nt, struct node **slot, struct dest *d)
{
	struct node *fnode = fd->node;
	struct type *ft = fd->ty;
	span sp = x->sp;
	if (L->fr->depth >= IR_MAX_INLINE) {
		error_at(sp, "expanding '%s' here nests more than IR_MAX_INLINE (%d) calls of functions "
			 "with fn parameters", fd->name, IR_MAX_INLINE);
		stop(L);
	}
	struct frame *F = arena_alloc(&L->ir->a, sizeof *F);
	F->up = L->fr;
	F->fn = fnode;
	F->mod = fd->mod;
	F->gens = fnode->a;
	F->ntargs = nt;
	if (nt) {
		F->targs = arena_alloc(&L->ir->a, nt * sizeof *F->targs);
		memcpy(F->targs, targs, nt * sizeof *targs);
	}
	F->depth = L->fr->depth + 1;
	F->inl = 1;
	F->dsn = L->ndsm;
	/* Arguments are evaluated in the caller. */
	for (uint32_t j = 0; j < ft->n; j++) {
		struct node *prm = fnode->list[j];
		struct type *pt = subst(ft->list[j], F->gens, F->targs, nt);
		if (!slot[j])
			unsupported(L, sp, "a call with a missing argument");
		if (pt->kind == TY_FN) {
			bind_fn_arg(L, F, prm->decl, slot[j]);
			continue;
		}
		struct val v = rv(L, slot[j], pt);
		uint32_t cnt = ds_gref_count(pt);
		int ks[32];
		uint32_t mxs[32];
		for (uint32_t s = 0; s < cnt && s < 32; s++) {
			mxs[s] = 0;
			ks[s] = ds_of_slot(L, slot[j], s, &mxs[s]);
		}
		struct frame *save = L->fr;
		L->fr = F;
		bind_val(L, prm->decl, v, pt, slot[j]->sp);
		struct binding *pb = lookup(L, prm->decl);
		if (pb) {
			for (uint32_t s = 0; s < cnt && s < 32; s++)
				bind_set_ds(L, pb, s, ks[s], mxs[s], cnt);
		}
		L->fr = save;
	}
	scan_addressed(L, fnode->c);
	struct frame *save = L->fr;
	L->fr = F;
	F->ret = T(L, ft->a);
	F->rblock = new_block(L);
	struct dest rd = need_dest(L, F->ret, NULL, sp);
	F->rd = rd;
	F->rkind = rd.kind == D_REG ? R_REG : rd.kind == D_MEM ? R_MEM : R_NONE;
	lower_body(L, fnode->c);
	br(L, F->rblock, sp);
	set_cur(L, F->rblock);
	L->fr = save;
	if (F->ret->kind == TY_NEVER) {
		trap(L, IRT_UNREACHABLE, sp);
		return vnone();
	}
	return deliver(L, dest_val(&rd), d, sp);
}

/* The body of a fn literal (docs/concept.md, function values), called:
 * expanded in the frame it was written in (L->fr, its parameters bound
 * there), where it reads and writes the locals around it, but as a
 * function of its own: a `return` in it ends the literal (an inline
 * result into rd, then the block after it), the data-stack marks it makes
 * go when it does, and no loop is around it. Restores L->fr to save and
 * its loop to sl. */
static struct val call_fn_lit(struct lower *L, struct node *tb, struct type *rt, struct loop *sl,
			      struct frame *save, struct dest *d, span sp)
{
	struct frame *F = L->fr;
	struct frame keep = *F;
	if (F->depth >= IR_MAX_INLINE) {
		error_at(sp, "expanding this local fn here nests more than IR_MAX_INLINE (%d) "
			 "expansions", IR_MAX_INLINE);
		stop(L);
	}
	F->depth++;
	F->inl = 1;
	F->hidden = 0;
	F->retspace = 0;
	F->loop = NULL;
	F->dsn = L->ndsm;
	F->ret = rt;
	F->rblock = new_block(L);
	struct dest rd = need_dest(L, rt, NULL, sp);
	F->rd = rd;
	F->rkind = rd.kind == D_REG ? R_REG : rd.kind == D_MEM ? R_MEM : R_NONE;
	lower_body(L, tb->a);
	br(L, F->rblock, sp);
	set_cur(L, F->rblock);
	F->depth = keep.depth;
	F->inl = keep.inl;
	F->hidden = keep.hidden;
	F->retspace = keep.retspace;
	F->dsn = keep.dsn;
	F->ret = keep.ret;
	F->rblock = keep.rblock;
	F->rd = keep.rd;
	F->rkind = keep.rkind;
	F->loop = sl;
	L->fr = save;
	if (rt->kind == TY_NEVER) {
		trap(L, IRT_UNREACHABLE, sp);
		return vnone();
	}
	return deliver(L, dest_val(&rd), d, sp);
}

/* f(args) where f is a fn parameter of an expansion. */
static struct val call_fn_value(struct lower *L, struct node *x, struct binding *b, struct dest *d)
{
	if (b->kind == B_FN)
		return direct_call(L, x, b->fn, NULL, b->fargs, b->nfargs, d, M_CALL);
	struct node *tb = b->tb;
	span sp = x->sp;
	struct val vals[IR_MAX_ARGS];
	struct type *fty = tb->ty && tb->ty->kind == TY_FN ? tb->ty : NULL;
	if (x->n > IR_MAX_ARGS)
		unsupported(L, sp, "a block call with more than %d arguments", IR_MAX_ARGS);
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i]->kind == N_NAMED_ARG ? x->list[i]->a : x->list[i];
		vals[i] = rv(L, a, NULL);
		if (vals[i].kind == V_MEM) {  /* the block gets its own copy */
			uint32_t t = temp(L, vals[i].ty, NULL, sp);
			mcopy(L, t, vals[i].reg, vals[i].ty, sp);
			vals[i] = vmem(t, vals[i].ty);
		}
	}
	struct frame *save = L->fr;
	struct loop *sl = b->tbf->loop;
	L->fr = b->tbf;
	L->fr->loop = b->tbl;
	for (uint32_t i = 0; i < tb->n && i < x->n; i++) {
		struct decl *pd = tb->list[i]->decl;
		if (pd)
			bind_val(L, pd, vals[i], fty && i < fty->n ? fty->list[i] : vals[i].ty, sp);
	}
	struct type *rt = fty ? T(L, fty->a) : t_unit;
	if (tb->op == TOK_KW_FN)
		return call_fn_lit(L, tb, rt, sl, save, d, sp);
	struct dest dd = need_dest(L, rt, NULL, sp);
	block(L, tb->a, dd.kind ? &dd : NULL);
	L->fr->loop = sl;
	L->fr = save;
	return deliver(L, dest_val(&dd), d, sp);
}

static struct decl *find_method(struct lower *L, struct type *t, const char *name)
{
	t = strip_refs(t);
	if (!t || (t->kind != TY_STRUCT && t->kind != TY_ENUM))
		return NULL;
	struct module *mods[2] = {t->decl->mod, L->fr->mod};
	for (int i = 0; i < 2; i++) {
		struct decl *m = mods[i] ? symtab_get(&mods[i]->items, name) : NULL;
		if (!m || m->kind != DK_FN || !m->node || m->node->n == 0 || !m->ty)
			continue;
		struct type *ft = m->ty;
		if (ft->kind == TY_FN && ft->n) {
			struct type *p0 = strip_refs(ft->list[0]);
			if (p0->kind == t->kind && p0->decl == t->decl)
				return m;
		}
	}
	return NULL;
}

static const struct {
	const char *name;
	int64_t scale;
} unit_scales[] = {
	{"ns", 1}, {"us", 1000}, {"ms", 1000000}, {"s", 1000000000}, {"min", 60000000000},
	{"h", 3600000000000}, {"hz", 1}, {"khz", 1000}, {"mhz", 1000000}, {"baud", 1},
	{"v", 1000}, {"mv", 1}, {"cycles", 1},
};

static int unit_scale(const char *m, int64_t *scale)
{
	for (size_t i = 0; i < sizeof unit_scales / sizeof *unit_scales; i++)
		if (!strcmp(unit_scales[i].name, m)) {
			*scale = unit_scales[i].scale;
			return 1;
		}
	return 0;
}

/* A decimal literal times scale, exactly (3.3 * 1000 = 3300). */
static int64_t decimal_times(struct node *x, int64_t scale)
{
	const struct source_file *f = diag_file(x->sp.file);
	const char *s = f->text + x->sp.start, *e = f->text + x->sp.end;
	int64_t ip = 0, fp = 0, fd = 1;
	int frac = 0;
	for (; s < e; s++) {
		if (*s == '_')
			continue;
		if (*s == '.') {
			frac = 1;
			continue;
		}
		if (*s < '0' || *s > '9')
			break;
		if (frac) {
			fp = fp * 10 + (*s - '0');
			fd *= 10;
		} else {
			ip = ip * 10 + (*s - '0');
		}
	}
	return ip * scale + fp * scale / fd;
}

/* Where an Option or Result value starts: the address of its tag. */
static uint32_t opt_addr(struct lower *L, struct node *x, struct type **t)
{
	return agg_addr(L, x, t);
}

/* Copies payload (var, k) of the value at src into dst (of type t). */
static void copy_payload(struct lower *L, uint32_t src, uint32_t var, struct dest *dst, span sp)
{
	uint32_t p = payload_addr(L, src, var, 0, sp);
	deliver(L, vmem(p, rty(L, p)->a), dst, sp);
}

static struct val block(struct lower *L, struct node *x, struct dest *d);

/* r.or_else { e => body }: Some(v) for Ok(v); for Err(e), the block with
 * e bound to a copy of the error, then None. Nothing is built when the
 * value is dropped. */
static struct val or_else(struct lower *L, struct node *x, struct dest *d)
{
	span sp = x->sp;
	struct node *tb = x->b;
	struct type *ot;
	uint32_t a = opt_addr(L, x->a->a, &ot);
	struct dest dd = {0, 0, NULL};
	if (d && d->kind)
		dd = need_dest(L, nty(L, x), d, sp);
	uint32_t ob = new_block(L), eb = new_block(L), join = new_block(L);
	cbr(L, is_variant(L, a, 0, sp), ob, eb, sp);
	set_cur(L, ob);
	if (dd.kind) {
		set_tag(L, dd.reg, 1, sp);  /* Some(v) */
		struct dest pd = {D_MEM, payload_addr(L, dd.reg, 1, 0, sp), NULL};
		pd.ty = rty(L, pd.reg)->a;
		copy_payload(L, a, 0, &pd, sp);
	}
	br(L, join, sp);
	set_cur(L, eb);
	if (tb->n && tb->list[0]->decl) {
		uint32_t p = payload_addr(L, a, 1, 0, sp);
		bind_val(L, tb->list[0]->decl, vmem(p, rty(L, p)->a), rty(L, p)->a, tb->sp);
	}
	ex(L, tb->a, NULL);
	if (dd.kind)
		set_tag(L, dd.reg, 0, sp);  /* None */
	br(L, join, sp);
	set_cur(L, join);
	return dest_val(&dd);
}

/* v.to_bytes(): v's bytes as a [u8; size] (docs/bytes.md §2): its address
 * viewed as the array's, and the copy any value makes. */
static struct val to_bytes(struct lower *L, struct node *x, struct dest *d)
{
	struct type *rt = nty(L, x), *at;
	uint32_t a = agg_addr(L, x->a->a, &at);
	if (type_layout(at) != 0 || rt->kind != TY_ARRAY || rt->len != at->size)
		unsupported(L, x->sp, "to_bytes of %s", tys(at));
	struct type *pt = rty(L, a);
	uint32_t r = op1(L, IR_CAST, ref_to(L, rt, rsp(pt), 0), vreg(a, pt), x->sp);
	return deliver(L, vmem(r, rt), d, x->sp);
}

/* ---- a program's handle (docs/program.md §14) ------------------------------ */

/* The program's Image as a flash static, `P.image`, once. */
static struct ir_static *program_image(struct lower *L, const struct prog_use *u, span at)
{
	struct ir_static *s = find_glob(L, u->d);
	if (s)
		return s;
	need_type(L, u->img_ty, at);
	s = ir_static_new(L->ir, aprintf(L, "%s.image", glob_name(L, u->d)), u->img_ty, IRS_FLASH);
	s->init = u->img;
	s->sp = u->x->aux;
	s->align = 2;
	add_glob(L, u->d, s);
	return s;
}

/* The index among lines of kind k of the program's header line `line`. */
static uint32_t prog_index(struct decl *pd, uint32_t line, int kind)
{
	uint32_t n = 0;
	for (uint32_t i = 0; pd->node && i < line && i < pd->node->n; i++)
		n += pd->node->list[i]->kind == kind;
	return n;
}

/* load's pins: the first pin (the Pin's bit) of group g < 4 in bits
 * 8g..8g+7 of the first word, of groups 4 to 7 in the second's. */
static void program_pins(struct lower *L, struct node *x, struct decl *pd, struct val *w)
{
	struct type *u32 = ity(L, "u32");
	w[0] = w[1] = vimm(0, u32);
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i];
		uint32_t k;
		for (k = 0; pd->node && k < pd->node->n; k++)
			if (pd->node->list[k]->kind == N_PROG_PINS && pd->node->list[k]->name == a->name)
				break;
		uint32_t g = prog_index(pd, k, N_PROG_PINS);
		struct type *pt = strip_refs(nty(L, a->a));
		struct node *s = pt->kind == TY_STRUCT ? struct_node(pt) : NULL;
		uint32_t f = 0;
		while (s && f < s->n && strcmp(s->list[f]->name, "bit"))
			f++;
		if (!s || f == s->n || g >= 8)
			unsupported(L, a->sp, "a pin without a 'bit'");
		struct type *ft = field_type(pt, s->list[f]);
		uint32_t base = agg_addr(L, a->a, &pt);
		struct val bit = vreg(load(L, field_addr(L, base, f, "bit", ft, a->sp), a->sp), ft);
		struct val v = vreg(op1(L, IR_CAST, u32, bit, a->sp), u32);
		/* A port letter (an AVR pin): its PINx register's I/O address
		 * times 8 beside the bit (docs/program.md §14), the one place the
		 * cpu engine's runtime learns which port it drives. */
		uint32_t pf = 0;
		while (pf < s->n && strcmp(s->list[pf]->name, "port"))
			pf++;
		for (char letter = 'A'; pf < s->n && L->p->manifest && letter <= 'L'; letter++) {
			char rn[8];
			snprintf(rn, sizeof rn, "PIN%c", letter);
			const struct mf_reg *pr = manifest_reg(L->p->manifest, rn);
			if (!pr || pr->addr < 0x20 || pr->addr >= 0x40)
				continue;
			struct type *pft = field_type(pt, s->list[pf]);
			struct val port = vreg(load(L, field_addr(L, base, pf, "port", pft, a->sp), a->sp), pft);
			struct val is = vreg(op2(L, IR_EQ, t_bool, port, vimm((uint64_t)letter, pft), a->sp),
					     t_bool);
			struct val io = vreg(op1(L, IR_CAST, u32, is, a->sp), u32);
			io = vreg(op1(L, IR_NEG, u32, io, a->sp), u32);
			io = vreg(op2(L, IR_AND, u32, io, vimm((pr->addr - 0x20) << 3, u32), a->sp), u32);
			v = vreg(op2(L, IR_OR, u32, v, io, a->sp), u32);
		}
		if (g % 4)
			v = vreg(op2(L, IR_SHL, u32, v, vimm(8 * (g % 4), t_u8), a->sp), u32);
		struct val *acc = &w[g / 4];
		*acc = acc->kind == V_IMM && acc->imm == 0 ? v : vreg(op2(L, IR_OR, u32, *acc, v, a->sp), u32);
	}
}

/* P.load(...), h.start(), h.tx.push(v), ...: a call of the engine's
 * runtime function of that name for the program's place, `<block,
 * machine, offset>(&P.image, ...)`; the receiver's own calls first. */
static struct val program_call(struct lower *L, struct node *x, struct type *t, struct dest *d,
			       int mode, int block)
{
	struct node *callee = x->a, *recv = unparen(callee->a);
	const char *m = callee->name;
	span sp = x->sp;
	const struct prog_use *u = program_use(L->p, t->decl);
	if (!u || !u->eng || !u->img || u->block < 0)
		unsupported(L, callee->nsp, "'%s' on program '%s' (it needs an engine)", m,
			    t->decl->name);
	while (recv && recv->kind == N_MEMBER)
		recv = unparen(recv->a);
	if (recv && recv->kind == N_CALL)
		ex(L, recv, NULL);
	char name[16];
	int fifo = t->sub == PT_FIFO_IN || t->sub == PT_FIFO_OUT;
	if (t->sub == PT_FIFO_OUT && strcmp(m, "dma_from"))
		snprintf(name, sizeof name, "%s_u%u", m, t->a ? t->a->bits : 32);
	else
		snprintf(name, sizeof name, "%s", m);
	struct decl *fd = symtab_get(&u->eng->items, intern_cstr(&L->p->names, name));
	if (block) {  /* .block() of a wait: the engine's plain NAME_block, which spins */
		char bn[24];
		snprintf(bn, sizeof bn, "%s_block", name);
		struct decl *bd = symtab_get(&u->eng->items, intern_cstr(&L->p->names, bn));
		if (bd && bd->kind == DK_FN)
			fd = bd;
	}
	if (!fd || fd->kind != DK_FN || !fd->node || !fd->ty || fd->ty->kind != TY_FN ||
	    fd->ty->n < 1 || fd->ty->n > 3)
		unsupported(L, callee->nsp, "'%s' on program '%s': engine %s has no fn %s", m,
			    t->decl->name, u->eng->name, name);
	struct ir_opnd args[3];
	uint32_t np = 1;
	args[0] = OR(global(L, program_image(L, u, sp), sp));
	if (t->sub == PT_DECL) {
		struct val w[2];
		program_pins(L, x, t->decl, w);
		args[np++] = opnd(w[0]);
		args[np++] = opnd(w[1]);
	} else if (fifo) {
		struct type *u32 = ity(L, "u32");
		uint32_t k = prog_index(t->decl, t->len, N_PROG_STREAM);
		args[np++] = opnd(vimm(k, u32));
		if (t->sub == PT_FIFO_IN && x->n == 1) {
			struct val v = rv(L, x->list[0], t->a);
			if (v.kind == V_IMM)
				v = vimm(v.imm, u32);
			else if (norm(t->a) != u32)
				v = vreg(op1(L, IR_CAST, u32, v, sp), u32);
			args[np++] = opnd(v);
		}
	} else if (x->n == 1) {
		args[np++] = opnd(rv(L, x->list[0], fd->ty->list[1]));
	}
	if (np != fd->ty->n)
		unsupported(L, callee->nsp, "'%s' on program '%s': engine %s's %s takes %u arguments",
			    m, t->decl->name, u->eng->name, name, fd->ty->n);
	struct type *targs[3] = {t_value((uint32_t)u->block), t_value((uint32_t)u->machine),
				 t_value((uint32_t)u->offset)};
	uint8_t spaces[1] = {IRS_FLASH};
	struct ir_func *g = instance(L, fd, targs, 3, spaces,
				     space_generic(fd->ty->list[0]) ? 1 : 0, sp);
	if (!g)
		stop(L);
	if (t->sub == PT_DECL) {
		/* A program its engine runs from an interrupt binds the handler at
		 * its load: the engine's plain `fn loadedN()` for block N, when it
		 * has one (the cpu engine's isr mode, docs/program.md §17.11), as
		 * wantedN() does for a wait. */
		char ln[16];
		snprintf(ln, sizeof ln, "loaded%d", u->block);
		struct decl *ld = symtab_get(&u->eng->items, intern_cstr(&L->p->names, ln));
		if (ld && ld->kind == DK_FN && ld->node && ld->ty && ld->ty->kind == TY_FN &&
		    ld->ty->n == 0 && ir_lowered_alone(ld->node)) {
			struct ir_func *lf = instance(L, ld, NULL, 0, NULL, 0, sp);
			if (!lf)
				stop(L);
			struct ir_insn lc = mk(IR_CALL, sp);
			lc.callee = lf;
			emit(L, &lc);
		}
	}
	struct ir_insn in = mk(IR_CALL, sp);
	in.callee = g;
	in.a = args;
	in.n = np;
	if (g->flags & IRF_ASYNC) {
		if (mode == M_SPAWN)
			unsupported(L, sp, "spawning '%s' of a program", m);
		/* A wait uses the block's interrupt: a call of the engine's plain
		 * `fn wantedN()` for block N, when it has one, binds its handler
		 * (docs/program.md §14.2): an instance's callees are reached
		 * only after library handlers are bound (docs/passes.md §2). */
		char wn[16];
		snprintf(wn, sizeof wn, "wanted%d", u->block);
		struct decl *wd = symtab_get(&u->eng->items, intern_cstr(&L->p->names, wn));
		if (wd && wd->kind == DK_FN && wd->node && wd->ty && wd->ty->kind == TY_FN &&
		    wd->ty->n == 0 && ir_lowered_alone(wd->node)) {
			struct ir_func *wf = instance(L, wd, NULL, 0, NULL, 0, sp);
			if (!wf)
				stop(L);
			struct ir_insn wc = mk(IR_CALL, sp);
			wc.callee = wf;
			emit(L, &wc);
		}
		in.op = IR_FUTURE;
		if (mode != M_CALL)
			in.k = L->ir->nsites++;
		in.aux = mode == M_WAIT;
		in.dst = new_reg(L, t_wrap(mode == M_WAIT ? TY_HANDLE : TY_FUTURE, g->ret), NULL);
		emit(L, &in);
		return deliver(L, vreg(in.dst, rty(L, in.dst)), d, sp);
	}
	struct type *r = g->ret;
	if (r->kind == TY_UNIT) {   /* the handle itself carries nothing */
		emit(L, &in);
		return vnone();
	}
	struct dest dd = call_dest(L, r, d, sp);
	if (dd.kind == D_REG)
		in.dst = dd.reg;
	else if (dd.kind == D_MEM)
		in.sret = dd.reg;
	emit(L, &in);
	return deliver(L, dest_val(&dd), d, sp);
}

/* ---- methods of an integer (enum int_method) ---------------------------- */

static struct val cmp(struct lower *L, int op, struct val a, struct val b, span sp)
{
	return vreg(op2(L, op, t_bool, a, b, sp), t_bool);
}

/* c ? a : b, in a new register of type t. */
static struct val pick(struct lower *L, struct val c, struct val a, struct val b, struct type *t,
		       span sp)
{
	uint32_t r = new_reg(L, t, NULL), yb = new_block(L), nb = new_block(L), join = new_block(L);
	cbr(L, c, yb, nb, sp);
	set_cur(L, yb);
	copy_to(L, r, a, sp);
	br(L, join, sp);
	set_cur(L, nb);
	copy_to(L, r, b, sp);
	br(L, join, sp);
	set_cur(L, join);
	return vreg(r, t);
}

/* |a| of the integer type t as its unsigned type ut (MIN's is 2^(w-1)). */
static struct val magnitude(struct lower *L, struct val a, struct type *t, struct type *ut, span sp)
{
	if (!(t->flags & INT_SIGNED))
		return a;
	struct val n = vreg(op1(L, IR_NEG, t, a, sp), t);   /* MIN stays MIN: its bits are 2^(w-1) */
	struct val m = pick(L, cmp(L, IR_LT, a, vimm(0, t), sp), n, a, t, sp);
	return vreg(op1(L, IR_CAST, ut, m, sp), ut);
}

/* Euclid's gcd of x and y, unsigned of type ut. */
static struct val gcd_of(struct lower *L, struct val x0, struct val y0, struct type *ut, span sp)
{
	uint32_t x = new_reg(L, ut, NULL), y = new_reg(L, ut, NULL);
	copy_to(L, x, x0, sp);
	copy_to(L, y, y0, sp);
	uint32_t head = new_block(L), body = new_block(L), done = new_block(L);
	br(L, head, sp);
	set_cur(L, head);
	cbr(L, cmp(L, IR_NE, vreg(y, ut), vimm(0, ut), sp), body, done, sp);
	set_cur(L, body);
	struct val t = vreg(op2(L, IR_REM, ut, vreg(x, ut), vreg(y, ut), sp), ut);
	copy_to(L, x, vreg(y, ut), sp);
	copy_to(L, y, t, sp);
	br(L, head, sp);
	set_cur(L, done);
	return vreg(x, ut);
}

/* v, unsigned of type ut, as the signed t: an overflow trap when it does
 * not fit (gcd(MIN, 0) is 2^(w-1)). */
static struct val to_signed(struct lower *L, struct val v, struct type *t, span sp)
{
	struct val s = vreg(op1(L, IR_CAST, t, v, sp), t);
	uint32_t bad = new_block(L), ok = new_block(L);
	cbr(L, cmp(L, IR_LT, s, vimm(0, t), sp), bad, ok, sp);
	set_cur(L, bad);
	trap(L, IRT_OVERFLOW, sp);
	set_cur(L, ok);
	return s;
}

/* A loop counting n (u32) while cond(u) holds: u = step(u), n += 1. The
 * three bit counts (count_ones, leading_zeros, trailing_zeros). */
static struct val count_bits(struct lower *L, int k, struct val v, struct type *ut, uint32_t w,
			     span sp)
{
	struct type *u32 = t_uint_bits(32);
	if (L->p->host_mf && L->p->host_mf->arch == HOST_ARCH_WASM32) {
		/* Preserve the original width even if the operand becomes an
		 * immediate in a later pass. All three methods return u32. */
		struct ir_insn in = mk(IR_INTRINSIC, sp);
		in.aux = k == IM_COUNT_ONES ? IRI_POPCNT : k == IM_LEADING_ZEROS ? IRI_CLZ : IRI_CTZ;
		in.ty = ut;
		in.name = ut->name;
		in.dst = new_reg(L, u32, NULL);
		struct ir_opnd a = opnd(v);
		in.a = &a;
		in.n = 1;
		emit(L, &in);
		return vreg(in.dst, u32);
	}
	uint32_t u = new_reg(L, ut, NULL), n = new_reg(L, u32, NULL);
	copy_to(L, u, v, sp);
	copy_to(L, n, vimm(k == IM_COUNT_ONES ? 0 : w, u32), sp);
	uint32_t head = new_block(L), body = new_block(L), done = new_block(L);
	struct val uv = vreg(u, ut), zero = vimm(0, ut);
	if (k == IM_COUNT_ONES) {
		br(L, head, sp);
	} else {   /* 0 has w of them; else count from 0 */
		uint32_t start = new_block(L);
		cbr(L, cmp(L, IR_NE, uv, zero, sp), start, done, sp);
		set_cur(L, start);
		copy_to(L, n, vimm(0, u32), sp);
		br(L, head, sp);
	}
	set_cur(L, head);
	struct val c;
	if (k == IM_COUNT_ONES) {
		c = cmp(L, IR_NE, uv, zero, sp);
	} else {
		uint64_t bit = k == IM_TRAILING_ZEROS ? 1 : UINT64_C(1) << (w - 1);
		struct val m = vreg(op2(L, IR_AND, ut, uv, vimm((int64_t)bit, ut), sp), ut);
		c = cmp(L, IR_EQ, m, zero, sp);
	}
	cbr(L, c, body, done, sp);
	set_cur(L, body);
	struct val s;
	if (k == IM_COUNT_ONES)   /* clears the lowest set bit */
		s = vreg(op2(L, IR_AND, ut, uv,
			     vreg(op2(L, IR_SUB, ut, uv, vimm(1, ut), sp), ut), sp), ut);
	else
		s = vreg(op2(L, k == IM_TRAILING_ZEROS ? IR_SHR : IR_SHL, ut, uv, vimm(1, ut), sp), ut);
	copy_to(L, u, s, sp);
	copy_to(L, n, vreg(op2(L, IR_ADD, u32, vreg(n, u32), vimm(1, u32), sp), u32), sp);
	br(L, head, sp);
	set_cur(L, done);
	return vreg(n, u32);
}

/* ---- methods of a float (enum float_method) ------------------------------ */

/* The float t's value x as an immediate. */
static struct val fimm(double x, struct type *t)
{
	return vimm(t->bits == 64 ? f64_bits(x) : f32_bits((float)x), t);
}

/* x toward zero: x itself from 2^52 (f64) or 2^23 (f32) up, where every
 * value is whole, and for NaN and the infinities; below, x through the
 * integer as wide as the float and back, and a zero takes x's sign
 * (x * 0.0: -0.3 gives -0.0). Plain casts, so every FPU target has it. */
static struct val ftrunc(struct lower *L, struct val x, struct type *t, span sp)
{
	int f64 = t->bits == 64;
	struct type *it = f64 ? t_int_signed64() : t_int_signed32();
	double lim = f64 ? 4503599627370496.0 : 8388608.0;
	uint32_t r = new_reg(L, t, NULL), in = new_block(L), mid = new_block(L), join = new_block(L);
	copy_to(L, r, x, sp);
	cbr(L, cmp(L, IR_LT, x, fimm(lim, t), sp), mid, join, sp);
	set_cur(L, mid);
	cbr(L, cmp(L, IR_GT, x, fimm(-lim, t), sp), in, join, sp);
	set_cur(L, in);
	struct val i = vreg(op1(L, IR_CAST, it, x, sp), it);
	struct val w = vreg(op1(L, IR_CAST, t, i, sp), t);
	struct val z = vreg(op2(L, IR_MUL, t, x, fimm(0.0, t), sp), t);
	copy_to(L, r, pick(L, cmp(L, IR_EQ, w, fimm(0.0, t), sp), z, w, t, sp), sp);
	br(L, join, sp);
	set_cur(L, join);
	return vreg(r, t);
}

/* x.sqrt(), x.abs(), x.floor(), ... (enum float_method): sqrt is the
 * intrinsic fsqrt; abs, min and max compares (abs gives +0.0 for -0.0,
 * min and max the other operand when one is NaN, as IEEE minNum and
 * maxNum); trunc ftrunc's casts; floor, ceil and round (half away from
 * zero) trunc and a step of one, x - trunc(x) being exact. */
static struct val float_method(struct lower *L, struct node *x, int k, struct dest *d)
{
	struct node *recv = x->a->a;
	span sp = x->sp;
	struct type *t = norm(nty(L, x));
	struct val v[2] = {rv(L, recv, t)};
	if (x->n)
		v[1] = rv(L, x->list[0], t);
	for (uint32_t i = 0; i <= x->n && i < 2; i++)
		if (v[i].kind == V_IMM) {   /* registers to compare and branch on */
			uint32_t ri = new_reg(L, t, NULL);
			copy_to(L, ri, v[i], sp);
			v[i] = vreg(ri, t);
		}
	struct val a = v[0], b = v[1], res, one = fimm(1.0, t);
	switch (k) {
	case FM_SQRT: {
		struct ir_opnd o = opnd(a);
		res = vreg(intrinsic(L, IRI_FSQRT, NULL, t, &o, 1, IR_NONE, sp), t);
		break;
	}
	case FM_ABS: {
		/* the compare before the neg, whatever order a C compiler
		 * evaluates arguments in */
		struct val below = cmp(L, IR_LT, a, fimm(0.0, t), sp);
		res = pick(L, below, vreg(op1(L, IR_NEG, t, a, sp), t), a, t, sp);
		res = pick(L, cmp(L, IR_EQ, res, fimm(0.0, t), sp), fimm(0.0, t), res, t, sp);
		break;
	}
	case FM_MIN: case FM_MAX:
		res = pick(L, cmp(L, k == FM_MIN ? IR_LT : IR_GT, a, b, sp), a, b, t, sp);
		res = pick(L, cmp(L, IR_NE, b, b, sp), a, res, t, sp);
		break;
	case FM_TRUNC:
		res = ftrunc(L, a, t, sp);
		break;
	case FM_FLOOR: case FM_CEIL: {
		struct val w = ftrunc(L, a, t, sp);
		int fl = k == FM_FLOOR;
		struct val s = vreg(op2(L, fl ? IR_SUB : IR_ADD, t, w, one, sp), t);
		res = pick(L, cmp(L, fl ? IR_GT : IR_LT, w, a, sp), s, w, t, sp);
		break;
	}
	default: {   /* FM_ROUND */
		struct val w = ftrunc(L, a, t, sp);
		struct val f = vreg(op2(L, IR_SUB, t, a, w, sp), t);
		struct val dn = vreg(op2(L, IR_SUB, t, w, one, sp), t);
		struct val up = vreg(op2(L, IR_ADD, t, w, one, sp), t);
		res = pick(L, cmp(L, IR_LE, f, fimm(-0.5, t), sp), dn, w, t, sp);
		res = pick(L, cmp(L, IR_GE, f, fimm(0.5, t), sp), up, res, t, sp);
		break;
	}
	}
	return deliver(L, res, d, sp);
}

/* x.abs(), a.min(b), b.pow(e), ... (enum int_method): folded when every
 * operand is known and nothing traps, else plain IR (§2): compares and
 * branches, loops for pow, gcd and the bit counts, and the overflow and
 * division checks the operators use. */
static struct val int_method(struct lower *L, struct node *x, int k, struct dest *d)
{
	struct node *recv = x->a->a;
	span sp = x->sp;
	struct type *rt = norm(nty(L, x)), *t = norm(strip_refs(nty(L, recv))), *ot = t;
	int same = k != IM_ABS_DIFF && k != IM_COUNT_ONES && k != IM_LEADING_ZEROS &&
		k != IM_TRAILING_ZEROS;
	if (ot->kind != TY_INT) {   /* untyped: its use's type, else its argument's */
		struct type *at = x->n && k != IM_POW ? norm(strip_refs(nty(L, x->list[0]))) : NULL;
		ot = same && rt->kind == TY_INT ? rt : at && at->kind == TY_INT ? at : ot;
	}
	struct val v[3] = {rv(L, recv, ot->kind == TY_INT ? ot : NULL)};
	for (uint32_t i = 0; i < x->n && i < 2; i++)
		v[i + 1] = rv(L, x->list[i], k == IM_POW ? t_uint_bits(32) : ot->kind == TY_INT ? ot : NULL);
	int known = 1;
	for (uint32_t i = 0; i <= x->n && i < 3; i++)
		known &= v[i].kind == V_IMM;
	uint64_t r;
	if (known && int_method_eval(k, ot->kind != TY_INT ? 0 : ot->bits ? ot->bits : (int)TARGET_USIZE_BITS,
				     ot->kind != TY_INT || (ot->flags & INT_SIGNED), (uint64_t)v[0].imm,
				     (uint64_t)v[1].imm, (uint64_t)v[2].imm, &r) &&
	    fits(rt, (int64_t)r))
		return deliver(L, vimm((int64_t)r, rt), d, sp);
	if (ot->kind != TY_INT) {   /* a loose counter, or a literal whose value traps */
		ot = v[0].kind == V_REG ? t_usize : t_int_signed64();
		for (uint32_t i = 0; i <= x->n && i < 3; i++)
			if (k != IM_POW || i == 0)
				v[i] = coerce(L, v[i], ot, sp);
	}
	int sign = (ot->flags & INT_SIGNED) != 0;
	uint32_t w = ot->bits ? ot->bits : TARGET_USIZE_BITS;
	struct type *ut = sign ? (ot->bits ? t_uint_bits(ot->bits) : t_usize) : ot;
	for (uint32_t i = 0; i <= x->n && i < 3; i++)
		if (v[i].kind == V_IMM) {   /* registers to compare and branch on */
			struct type *vt = k == IM_POW && i ? t_uint_bits(32) : ot;
			uint32_t ri = new_reg(L, vt, NULL);
			copy_to(L, ri, v[i], sp);
			v[i] = vreg(ri, vt);
		}
	struct val a = v[0], b = v[1], res;
	switch (k) {
	case IM_ABS: case IM_SIGNUM: {
		uint32_t r0 = new_reg(L, ot, NULL);
		if (k == IM_ABS) {
			copy_to(L, r0, a, sp);
		} else {
			res = pick(L, cmp(L, IR_GT, a, vimm(0, ot), sp), vimm(1, ot), vimm(0, ot), ot, sp);
			copy_to(L, r0, res, sp);
		}
		if (sign) {
			uint32_t nb = new_block(L), join = new_block(L);
			cbr(L, cmp(L, IR_LT, a, vimm(0, ot), sp), nb, join, sp);
			set_cur(L, nb);
			if (k == IM_ABS) {
				check(L, IR_CHECK_NEG, IRT_OVERFLOW, ot, a, NULL, sp);
				copy_to(L, r0, vreg(op1(L, IR_NEG, ot, a, sp), ot), sp);
			} else {
				copy_to(L, r0, vimm(-1, ot), sp);
			}
			br(L, join, sp);
			set_cur(L, join);
		}
		res = vreg(r0, ot);
		break;
	}
	case IM_MIN: case IM_MAX:
		res = pick(L, cmp(L, k == IM_MIN ? IR_LT : IR_GT, b, a, sp), b, a, ot, sp);
		break;
	case IM_CLAMP:
		res = pick(L, cmp(L, IR_LT, a, b, sp), b, a, ot, sp);
		res = pick(L, cmp(L, IR_GT, res, v[2], sp), v[2], res, ot, sp);
		break;
	case IM_POW: {
		/* square and multiply; base is squared only while bits remain,
		 * so it overflows only when the power does */
		struct type *u32 = t_uint_bits(32);
		uint32_t pr = new_reg(L, ot, NULL), base = new_reg(L, ot, NULL), e = new_reg(L, u32, NULL);
		copy_to(L, pr, vimm(1, ot), sp);
		copy_to(L, base, a, sp);
		copy_to(L, e, b, sp);
		uint32_t head = new_block(L), odd = new_block(L), shift = new_block(L), sq = new_block(L),
			 done = new_block(L);
		struct val ev = vreg(e, u32);
		br(L, head, sp);
		set_cur(L, head);
		struct val low = vreg(op2(L, IR_AND, u32, ev, vimm(1, u32), sp), u32);
		cbr(L, cmp(L, IR_NE, low, vimm(0, u32), sp), odd, shift, sp);
		set_cur(L, odd);
		copy_to(L, pr, arith(L, TOK_STAR, ot, vreg(pr, ot), vreg(base, ot), sp), sp);
		br(L, shift, sp);
		set_cur(L, shift);
		copy_to(L, e, vreg(op2(L, IR_SHR, u32, ev, vimm(1, u32), sp), u32), sp);
		cbr(L, cmp(L, IR_NE, ev, vimm(0, u32), sp), sq, done, sp);
		set_cur(L, sq);
		copy_to(L, base, arith(L, TOK_STAR, ot, vreg(base, ot), vreg(base, ot), sp), sp);
		br(L, head, sp);
		set_cur(L, done);
		res = vreg(pr, ot);
		break;
	}
	case IM_GCD: case IM_LCM: {
		struct val ua = magnitude(L, a, ot, ut, sp), ub = magnitude(L, b, ot, ut, sp);
		if (k == IM_GCD) {
			res = gcd_of(L, ua, ub, ut, sp);
		} else {   /* 0 when either is 0, else |a| / gcd * |b| */
			uint32_t l = new_reg(L, ut, NULL), nz = new_block(L), nz2 = new_block(L),
				 join = new_block(L);
			copy_to(L, l, vimm(0, ut), sp);
			cbr(L, cmp(L, IR_NE, ua, vimm(0, ut), sp), nz, join, sp);
			set_cur(L, nz);
			cbr(L, cmp(L, IR_NE, ub, vimm(0, ut), sp), nz2, join, sp);
			set_cur(L, nz2);
			struct val g = gcd_of(L, ua, ub, ut, sp);
			struct val q = vreg(op2(L, IR_DIV, ut, ua, g, sp), ut);
			copy_to(L, l, arith(L, TOK_STAR, ut, q, ub, sp), sp);
			br(L, join, sp);
			set_cur(L, join);
			res = vreg(l, ut);
		}
		if (sign)
			res = to_signed(L, res, ot, sp);
		break;
	}
	case IM_REM_EUCLID: case IM_DIV_EUCLID: {
		/* the operator's checks: division by zero, MIN by -1 */
		res = arith(L, k == IM_REM_EUCLID ? TOK_PERCENT : TOK_SLASH, ot, a, b, sp);
		if (!sign)
			break;
		struct val m = k == IM_REM_EUCLID ? res : vreg(op2(L, IR_REM, ot, a, b, sp), ot);
		uint32_t r0 = new_reg(L, ot, NULL), neg = new_block(L), up = new_block(L),
			 down = new_block(L), join = new_block(L);
		copy_to(L, r0, res, sp);
		cbr(L, cmp(L, IR_LT, m, vimm(0, ot), sp), neg, join, sp);
		set_cur(L, neg);
		/* rem: m - b or m + b (|m| < |b|, so it fits); div: q + 1 or q - 1 */
		cbr(L, cmp(L, IR_LT, b, vimm(0, ot), sp), up, down, sp);
		set_cur(L, up);
		copy_to(L, r0, k == IM_REM_EUCLID ? vreg(op2(L, IR_SUB, ot, m, b, sp), ot)
			: vreg(op2(L, IR_ADD, ot, res, vimm(1, ot), sp), ot), sp);
		br(L, join, sp);
		set_cur(L, down);
		copy_to(L, r0, k == IM_REM_EUCLID ? vreg(op2(L, IR_ADD, ot, m, b, sp), ot)
			: vreg(op2(L, IR_SUB, ot, res, vimm(1, ot), sp), ot), sp);
		br(L, join, sp);
		set_cur(L, join);
		res = vreg(r0, ot);
		break;
	}
	case IM_ABS_DIFF: {
		struct val ua = sign ? vreg(op1(L, IR_CAST, ut, a, sp), ut) : a;
		struct val ub = sign ? vreg(op1(L, IR_CAST, ut, b, sp), ut) : b;
		struct val lo = vreg(op2(L, IR_SUB, ut, ub, ua, sp), ut);  /* wraps to the distance */
		struct val hi = vreg(op2(L, IR_SUB, ut, ua, ub, sp), ut);
		res = pick(L, cmp(L, IR_LT, a, b, sp), lo, hi, ut, sp);
		break;
	}
	default: {   /* count_ones, leading_zeros, trailing_zeros */
		struct val u = sign ? vreg(op1(L, IR_CAST, ut, a, sp), ut) : a;
		res = count_bits(L, k, u, ut, w, sp);
		break;
	}
	}
	return deliver(L, res, d, sp);
}

/* xs.filter() { it > 0 } (docs/concept.md): a loop over xs that runs the
 * block in this frame with its parameter bound to each element, and
 * appends the elements it keeps to the result, a [T; ..N] with room for
 * all of them. The length of xs is read before the result's is cleared,
 * so ys = ys.filter() { ... } keeps in place (each element moves down). */
static struct val array_filter(struct lower *L, struct node *x, struct type *rt, struct dest *d)
{
	span sp = x->sp;
	struct node *tb = x->b;
	struct type *at;
	uint32_t a = agg_addr(L, x->a->a, &at);
	struct type *et = at->a;
	struct val n = len_of(L, a, sp);
	struct dest dd = need_dest(L, rt, d, sp);
	set_len(L, dd.reg, vimm(0, t_usize), sp);
	uint32_t k = new_reg(L, t_usize, NULL);
	copy_to(L, k, vimm(0, t_usize), sp);
	uint32_t head = new_block(L), body = new_block(L), keep = new_block(L), step = new_block(L);
	uint32_t exit = new_block(L);
	br(L, head, sp);
	set_cur(L, head);
	cbr(L, vreg(op2(L, IR_LT, t_bool, vreg(k, t_usize), n, sp), t_bool), body, exit, sp);
	set_cur(L, body);
	struct val ev = vmem(elem_addr(L, a, vreg(k, t_usize), sp), et);
	if (ir_is_scalar(norm(et)))
		ev = coerce(L, ev, et, sp);
	if (tb->n && tb->list[0]->decl)
		bind_val(L, tb->list[0]->decl, ev, et, sp);
	struct dest kd = need_dest(L, t_bool, NULL, sp);
	block(L, tb->a, &kd);
	cbr(L, dest_val(&kd), keep, step, sp);
	set_cur(L, keep);
	struct val m = len_of(L, dd.reg, sp);
	struct dest ed = {D_MEM, elem_addr(L, dd.reg, m, sp), et};
	deliver(L, ev, &ed, sp);
	set_len(L, dd.reg, vreg(op2(L, IR_ADD, t_usize, m, vimm(1, t_usize), sp), t_usize), sp);
	br(L, step, sp);
	set_cur(L, step);
	copy_to(L, k, vreg(op2(L, IR_ADD, t_usize, vreg(k, t_usize), vimm(1, t_usize), sp), t_usize),
		sp);
	br(L, head, sp);
	set_cur(L, exit);
	return dest_val(&dd);
}

static struct val method(struct lower *L, struct node *x, struct dest *d, int mode)
{
	struct node *callee = x->a, *recv = callee->a;
	const char *m = callee->name;
	span sp = x->sp;
	int64_t scale;
	struct type *rt = nty(L, x);

	if (!x->n && unit_scale(m, &scale) && recv->kind == N_DECIMAL)
		return deliver(L, vimm(decimal_times(recv, scale), rt), d, sp);
	struct type *t = norm(strip_refs(nty(L, recv)));
	if (t->kind == TY_SIMD)   /* docs/simd.md §4.4 */
		return simd_method(L, x, t, d);
	if (is_seq(strip_refs(recv->ty)) && strcmp(m, "to_bytes")) {
		/* a sequential array (docs/enums.md §8) */
		struct type *st = seq_sub(L, recv->ty), *at;
		uint32_t h = seq_view(L, agg_addr(L, recv, &at), sp);
		if (!strcmp(m, "push") && x->n == 1) {
			uint32_t mx = 0;
			int k = -1;
			if (growing(st) && (k = ds_of_slot(L, recv, 0, &mx)) < 0)
				unsupported(L, sp, "a push onto a caller's growing array in a function "
					    "lowered without a call (its instances are per data stack, "
					    "docs/concept.md)");
			return seq_push(L, h, st, k, mx, x->list[0], rt, d, sp);
		}
		if (!strcmp(m, "clear")) {
			set_len(L, h, vimm(0, t_usize), sp);
			return vnone();
		}
		struct val n = len_of(L, h, sp);
		if (!strcmp(m, "byte_len"))
			return deliver(L, n, d, sp);
		if (!strcmp(m, "is_empty"))
			return deliver(L, vreg(op2(L, IR_EQ, t_bool, n, vimm(0, t_usize), sp), t_bool), d,
				       sp);
		unsupported(L, sp, "'%s' on a sequential array", m);
	}
	if (growing(strip_refs(recv->ty)) && !strcmp(m, "try_reserve") && x->n == 1) {
		struct type *at;
		uint32_t h = agg_addr(L, recv, &at), mx = 0;
		int k = ds_of_slot(L, recv, 0, &mx);
		if (k < 0)
			unsupported(L, sp, "try_reserve without a resolved data stack");
		struct val add = rv(L, x->list[0], t_usize);
		return deliver(L, ds_fits(L, h, k, mx, add, sp), d, sp);
	}
	if (growing(strip_refs(recv->ty)) && !strcmp(m, "push") && x->n == 1) {
		/* push onto a data stack (docs/stacks.md §7) */
		struct type *at;
		uint32_t h = agg_addr(L, recv, &at), mx = 0;
		int k = ds_of_slot(L, recv, 0, &mx);
		if (k < 0)
			unsupported(L, sp, "a push onto a caller's growing array in a function lowered "
				    "without a call (its instances are per data stack, docs/concept.md)");
		struct node *rn = unparen(recv);
		ds_push(L, h, k, mx, x->list[0], rn->kind == N_IDENT ? real(rn->decl) : NULL, sp);
		return vnone();
	}
	if (growing(strip_refs(recv->ty)) && !strcmp(m, "extend") && x->n == 1) {
		struct type *at;
		uint32_t h = agg_addr(L, recv, &at), mx = 0;
		int k = ds_of_slot(L, recv, 0, &mx);
		if (k < 0)
			unsupported(L, sp, "an extend of a caller's growing array in a function lowered "
				    "without a call (its instances are per data stack, docs/concept.md)");
		ds_extend(L, h, k, mx, x->list[0], sp);
		return vnone();
	}
	/* A program's handle is an engine's (docs/program.md §14): a call of
	 * its runtime for the program's place. */
	if (t->kind == TY_OPAQUE && t->decl && t->decl->kind == DK_PROGRAM)
		return program_call(L, x, t, d, mode, 0);
	/* A shader's handle that is still opaque here: its engine made no
	 * source (a GPU engine's runtime calls are its own, docs/shader.md
	 * §11, §13). */
	if (t->kind == TY_OPAQUE && t->decl && t->decl->kind == DK_SHADER) {
		unsupported(L, sp, "a shader's handle on an engine that writes no Gyr source "
			    "(docs/stdlib.md)");
		return vnone();
	}
	switch (t->kind) {
	case TY_FLOAT:
		if (float_method_of(m))
			return float_method(L, x, float_method_of(m), d);
		break;
	case TY_INT: case TY_INTLIT:
		if (int_method_of(m) && (x->n || !unit_scale(m, &scale)))   /* 5.min() is minutes */
			return int_method(L, x, int_method_of(m), d);
		if (unit_scale(m, &scale)) {
			struct val v = rv(L, recv, t->kind == TY_INTLIT ? NULL : t);
			if (v.kind == V_IMM)
				return deliver(L, vimm(v.imm * scale, rt), d, sp);
			struct ir_opnd o = opnd(v);
			return deliver(L, vreg(intrinsic(L, IRI_UNIT, m, rt, &o, 1, IR_NONE, sp), rt), d, sp);
		}
		if (!strcmp(m, "try_into") && rt->kind == TY_OPTION) {
			struct type *to = norm(rt->a);
			struct val v = rv(L, recv, t->kind == TY_INTLIT ? NULL : t);
			if (v.kind == V_IMM)
				v = coerce(L, v, t->kind == TY_INTLIT ? t_usize : t, sp);
			struct dest dd = need_dest(L, rt, d, sp);
			struct ir_opnd o = opnd(v);
			uint32_t ok = intrinsic(L, IRI_FITS, to->name, t_bool, &o, 1, IR_NONE, sp);
			uint32_t sb = new_block(L), nb = new_block(L), join = new_block(L);
			cbr(L, vreg(ok, t_bool), sb, nb, sp);
			set_cur(L, sb);
			set_tag(L, dd.reg, 1, sp);
			struct val c = v.kind == V_REG && rty(L, v.reg) == to ? v
				: vreg(op1(L, IR_CAST, to, v, sp), to);
			store(L, payload_addr(L, dd.reg, 1, 0, sp), c, sp);
			br(L, join, sp);
			set_cur(L, nb);
			set_tag(L, dd.reg, 0, sp);
			br(L, join, sp);
			set_cur(L, join);
			return dest_val(&dd);
		}
		break;
	case TY_FUTURE:
		if (!strcmp(m, "block")) {
			/* A program handle's wait, blocked on: the engine's spinning
			 * form, no future (docs/program.md §14.2) */
			struct node *rc = unparen(recv);
			if (rc->kind == N_CALL && rc->a && rc->a->kind == N_MEMBER) {
				struct type *ht = norm(strip_refs(nty(L, rc->a->a)));
				if (ht->kind == TY_OPAQUE && ht->decl && ht->decl->kind == DK_PROGRAM)
					return program_call(L, rc, ht, d, M_CALL, 1);
			}
			struct val f = rv(L, recv, NULL);
			struct ir_opnd o = opnd(f);
			struct type *r = t->a;
			if (f.kind == V_REG && rty(L, f.reg)->kind == TY_FUTURE)
				r = rty(L, f.reg)->a;  /* the instance's result, its spaces concrete */
			struct dest dd = need_dest(L, r, NULL, sp);
			intrinsic(L, IRI_BLOCK, NULL, NULL, &o, 1, dd.kind == D_MEM ? dd.reg : IR_NONE, sp);
			struct ir_block *b = &L->f->blocks[L->cur];
			if (dd.kind == D_REG)
				b->ins[b->n - 1].dst = dd.reg;
			return deliver(L, dest_val(&dd), d, sp);
		}
		break;
	case TY_UNITQ:
		if (!strcmp(m, "spin")) {  /* d.spin() (§4) */
			struct val v = rv(L, recv, t);
			struct ir_opnd o = opnd(v);
			intrinsic(L, IRI_SPIN, NULL, NULL, &o, 1, IR_NONE, sp);
			return vnone();
		}
		break;
	case TY_PTR:
		if (!strcmp(m, "is_null")) {   /* docs/cabi.md §2 */
			struct val v = rv(L, recv, t);
			struct val z = vreg(op1(L, IR_CAST, t_usize, v, sp), t_usize);
			return deliver(L, vreg(op2(L, IR_EQ, t_bool, z, vimm(0, t_usize), sp), t_bool), d, sp);
		}
		break;
	case TY_HANDLE:
		if (!strcmp(m, "cancel")) {
			struct val h = rv(L, recv, NULL);
			struct ir_opnd o = opnd(h);
			struct ir_insn in = mk(IR_CANCEL, sp);
			in.a = &o;
			in.n = 1;
			emit(L, &in);
			return vnone();
		}
		break;
	case TY_OPTION: case TY_RESULT: {
		int opt = t->kind == TY_OPTION;
		if (is_or_else(x))
			return or_else(L, x, d);
		if (!strcmp(m, "is_some") || !strcmp(m, "is_none") || !strcmp(m, "is_ok") ||
		    !strcmp(m, "is_err")) {
			struct type *ot;
			uint32_t a = opt_addr(L, recv, &ot);
			uint32_t var = !strcmp(m, "is_some") || !strcmp(m, "is_err");
			return deliver(L, is_variant(L, a, var, sp), d, sp);
		}
		if (!strcmp(m, "unwrap_or") && x->n == 1) {
			struct type *ot;
			uint32_t a = opt_addr(L, recv, &ot);
			struct dest dd = need_dest(L, rt, d, sp);
			uint32_t hb = new_block(L), eb = new_block(L), join = new_block(L);
			cbr(L, is_variant(L, a, opt ? 1 : 0, sp), hb, eb, sp);
			set_cur(L, hb);
			copy_payload(L, a, opt ? 1 : 0, &dd, sp);
			br(L, join, sp);
			set_cur(L, eb);
			ex(L, x->list[0], &dd);
			br(L, join, sp);
			set_cur(L, join);
			return dest_val(&dd);
		}
		if (opt && !strcmp(m, "map") && x->b) {
			/* Some(block(v)) or None: the block expanded in the Some arm,
			 * making the new payload in place */
			struct node *tb = x->b;
			struct type *ot;
			uint32_t a = opt_addr(L, recv, &ot);
			struct dest dd = need_dest(L, rt, d, sp);
			uint32_t hb = new_block(L), eb = new_block(L), join = new_block(L);
			cbr(L, is_variant(L, a, 1, sp), hb, eb, sp);
			set_cur(L, hb);
			uint32_t p = payload_addr(L, a, 1, 0, sp);
			struct type *et = rty(L, p)->a;
			struct val pv = vmem(p, et);
			if (ir_is_scalar(norm(et)))
				pv = coerce(L, pv, et, sp);
			if (tb->n && tb->list[0]->decl)
				bind_val(L, tb->list[0]->decl, pv, et, sp);
			set_tag(L, dd.reg, 1, sp);
			struct dest pd = {D_MEM, payload_addr(L, dd.reg, 1, 0, sp), NULL};
			pd.ty = rty(L, pd.reg)->a;
			block(L, tb->a, &pd);
			br(L, join, sp);
			set_cur(L, eb);
			set_tag(L, dd.reg, 0, sp);
			br(L, join, sp);
			set_cur(L, join);
			return dest_val(&dd);
		}
		if ((!strcmp(m, "unwrap") && !x->n) || (!strcmp(m, "expect") && x->n == 1)) {
			/* None or Err traps; expect's message is dropped (§4). */
			struct type *ot;
			uint32_t a = opt_addr(L, recv, &ot);
			struct dest dd = need_dest(L, rt, d, sp);
			uint32_t hb = new_block(L), eb = new_block(L);
			cbr(L, is_variant(L, a, opt ? 1 : 0, sp), hb, eb, sp);
			set_cur(L, eb);
			trap(L, IRT_UNWRAP, sp);
			set_cur(L, hb);
			copy_payload(L, a, opt ? 1 : 0, &dd, sp);
			return dest_val(&dd);
		}
		if ((opt && !strcmp(m, "ok_or") && x->n == 1) ||
		    (!opt && (!strcmp(m, "ok") || !strcmp(m, "err")))) {
			struct type *ot;
			uint32_t a = opt_addr(L, recv, &ot);
			struct dest dd = need_dest(L, rt, d, sp);
			uint32_t from = opt ? 1 : !strcmp(m, "ok") ? 0 : 1;
			uint32_t hb = new_block(L), eb = new_block(L), join = new_block(L);
			cbr(L, is_variant(L, a, from, sp), hb, eb, sp);
			set_cur(L, hb);
			set_tag(L, dd.reg, opt ? 0 : 1, sp);  /* Ok(v) or Some(v) */
			uint32_t to = opt ? 0 : 1;
			struct dest pd = {D_MEM, payload_addr(L, dd.reg, to, 0, sp), NULL};
			pd.ty = rty(L, pd.reg)->a;
			copy_payload(L, a, from, &pd, sp);
			br(L, join, sp);
			set_cur(L, eb);
			if (opt) {
				set_tag(L, dd.reg, 1, sp);  /* Err(e) */
				into(L, x->list[0], payload_addr(L, dd.reg, 1, 0, sp), rt->b);
			} else {
				set_tag(L, dd.reg, 0, sp);  /* None */
			}
			br(L, join, sp);
			set_cur(L, join);
			return dest_val(&dd);
		}
		break;
	}
	case TY_ARRAY: {
		if (t->sub == ARR_GROW || t->sub == ARR_SHRINK)
			unsupported(L, sp, "a growable array (a data stack)");
		if (!strcmp(m, "len") || !strcmp(m, "is_empty")) {
			struct type *at;
			uint32_t a = agg_addr(L, recv, &at);
			struct val n = len_of(L, a, sp);
			if (m[0] == 'l')
				return deliver(L, n, d, sp);
			if (n.kind == V_IMM)
				return deliver(L, vimm(n.imm == 0, t_bool), d, sp);
			return deliver(L, vreg(op2(L, IR_EQ, t_bool, n, vimm(0, t_usize), sp), t_bool), d, sp);
		}
		if (!strcmp(m, "to_bytes"))
			return to_bytes(L, x, d);
		if (!strcmp(m, "filter") && x->b)
			return array_filter(L, x, rt, d);
		if (!strcmp(m, "as_str")) {
			struct type *at;
			uint32_t a = agg_addr(L, recv, &at);
			uint32_t s = mkslice(L, a, vimm(0, t_usize), len_of(L, a, sp), sp);
			struct ir_opnd o = OR(s);
			return deliver(L, vreg(intrinsic(L, IRI_AS_STR, NULL, rt, &o, 1, IR_NONE, sp), rt), d,
				       sp);
		}
		if (t->sub != ARR_CAP)
			break;
		if (!strcmp(m, "clear")) {
			struct type *at;
			set_len(L, agg_addr(L, recv, &at), vimm(0, t_usize), sp);
			return vnone();
		}
		if (!strcmp(m, "extend") && x->n == 1) {
			struct type *at;
			uint32_t a = agg_addr(L, recv, &at);
			return cap_extend(L, a, t, x->list[0], rt, d, sp);
		}
		if (!strcmp(m, "push") && x->n == 1) {
			struct val v;
			if (ir_is_scalar(norm(t->a))) {
				v = rv(L, x->list[0], t->a);
			} else {
				uint32_t tmp = temp(L, t->a, NULL, sp);
				into(L, x->list[0], tmp, t->a);
				v = vmem(tmp, t->a);
			}
			struct type *at;
			uint32_t a = agg_addr(L, recv, &at);
			struct dest dd = need_dest(L, rt, d, sp);
			struct val n = len_of(L, a, sp);
			uint32_t full = op2(L, IR_GE, t_bool, n, vimm(t->len, t_usize), sp);
			uint32_t nb = new_block(L), pb = new_block(L), join = new_block(L);
			cbr(L, vreg(full, t_bool), nb, pb, sp);
			set_cur(L, pb);
			struct dest ed = {D_MEM, elem_addr(L, a, n, sp), t->a};
			deliver(L, v, &ed, sp);
			set_len(L, a, vreg(op2(L, IR_ADD, t_usize, n, vimm(1, t_usize), sp), t_usize), sp);
			set_tag(L, dd.reg, 1, sp);
			br(L, join, sp);
			set_cur(L, nb);
			set_tag(L, dd.reg, 0, sp);
			br(L, join, sp);
			set_cur(L, join);
			return dest_val(&dd);
		}
		if (!strcmp(m, "pop")) {
			struct type *at;
			uint32_t a = agg_addr(L, recv, &at);
			struct dest dd = need_dest(L, rt, d, sp);
			struct val n = len_of(L, a, sp);
			uint32_t empty = op2(L, IR_EQ, t_bool, n, vimm(0, t_usize), sp);
			uint32_t nb = new_block(L), pb = new_block(L), join = new_block(L);
			cbr(L, vreg(empty, t_bool), nb, pb, sp);
			set_cur(L, pb);
			struct val n1 = vreg(op2(L, IR_SUB, t_usize, n, vimm(1, t_usize), sp), t_usize);
			set_len(L, a, n1, sp);
			set_tag(L, dd.reg, 1, sp);
			struct dest pd = {D_MEM, payload_addr(L, dd.reg, 1, 0, sp), t->a};
			deliver(L, vmem(elem_addr(L, a, n1, sp), t->a), &pd, sp);
			br(L, join, sp);
			set_cur(L, nb);
			set_tag(L, dd.reg, 0, sp);
			br(L, join, sp);
			set_cur(L, join);
			return dest_val(&dd);
		}
		break;
	}
	case TY_OPAQUE:
		if (is_pool(t) && !strcmp(m, "to_bytes"))
			return to_bytes(L, x, d);
		if (is_pool(t) && !strcmp(m, "push") && x->n == 1) {
			/* Fills slot len + 1 and gives its link; a full pool traps
			 * (bounds), as Phase 1 has no free (docs/bytes.md §5.1). */
			struct type *e = t->list[0], *us = t_usize;
			struct val v;
			if (ir_is_scalar(norm(e))) {
				v = rv(L, x->list[0], e);
			} else {
				uint32_t tmp = temp(L, e, NULL, sp);
				into(L, x->list[0], tmp, e);
				v = vmem(tmp, e);
			}
			struct type *at;
			uint32_t a = agg_addr(L, recv, &at);
			if (pool_gen(t))
				return pool_push_gen(L, a, v, rt, d, sp);
			struct val n = pool_len(L, a, sp), cap = vimm(t->list[1]->len, us);
			check(L, IR_CHECK_LT, IRT_BOUNDS, NULL, n, &cap, sp);
			struct val k = vreg(op2(L, IR_ADD, us, n, vimm(1, us), sp), us);
			struct dest ed = {D_MEM, pool_slot(L, a, k, 0, sp), e};
			deliver(L, v, &ed, sp);
			struct type *lt = pool_len_type(L, t);
			uint32_t la = pool_len_addr(L, a, sp);
			uint32_t kv = op1(L, IR_CAST, lt, k, sp);
			store(L, la, vreg(kv, lt), sp);
			if (!rt || rt->kind != TY_REF)
				return vnone();
			struct val r = vreg(op1(L, IR_CAST, rt, vreg(op1(L, IR_CAST, rt->b, k, sp), rt->b),
					        sp), rt);
			return deliver(L, r, d, sp);
		}
		if (pool_gen(t) && !strcmp(m, "free") && x->n == 1) {
			/* The slot's generation goes up by one, to even: free
			 * (docs/bytes.md §5.2); a stale link traps. */
			struct val lv = rv(L, x->list[0], NULL);
			struct type *at;
			uint32_t a = agg_addr(L, recv, &at);
			if (lv.kind != V_REG)
				unsupported(L, sp, "freeing this link");
			struct val g = glink_gen(L, lv, sp);
			struct val i = vreg(op2(L, IR_SUB, t_usize, link_slot(L, lv, sp), vimm(1, t_usize),
						 sp), t_usize);
			struct val n = pool_len(L, a, sp);
			check(L, IR_CHECK_LT, IRT_BOUNDS, NULL, i, &n, sp);
			pool_need_gen(L, a, i, &g, sp);
			struct val ng = vreg(op2(L, IR_ADD, t_u8, g, vimm(1, t_u8), sp), t_u8);
			store(L, pool_gen_addr(L, a, i, sp), ng, sp);
			return vnone();
		}
		if (t->n && (!strcmp(t->name, "Atomic") || !strcmp(t->name, "Critical"))) {
			/* Critical<T>.get/set are an Atomic's load/store: the bytes
			 * move with interrupts masked (docs/exec.md §12). */
			struct type *at;
			uint32_t a = agg_addr(L, recv, &at);
			struct ir_opnd o[2] = {OR(a), OI(0)};
			struct type *in = t->list[0];
			if (t->name[0] == 'C')
				m = !strcmp(m, "get") ? "load" : !strcmp(m, "set") ? "store" : m;
			if (!strcmp(m, "load"))
				return deliver(L, vreg(intrinsic(L, IRI_ATOMIC_LOAD, NULL, norm(in), o, 1,
								 IR_NONE, sp), norm(in)), d, sp);
			if (!strcmp(m, "wait")) {  /* the leaf wait (docs/async.md §9) */
				struct type *ft = t_wrap(TY_FUTURE, t_unit);
				return deliver(L, vreg(intrinsic(L, IRI_WAIT, NULL, ft, o, 1, IR_NONE, sp),
						       ft), d, sp);
			}
			int rmw = !strcmp(m, "swap") || !strcmp(m, "add") || !strcmp(m, "sub") ||
				  !strcmp(m, "or") || !strcmp(m, "and");
			uint32_t isz = norm(in)->size;
			if (rmw && x->n == 1 && t->name[0] == 'A' && exclusives(L) &&
			    (isz == 1 || isz == 2 || isz == 4)) {
				/* ARMv8-M Main (docs/ir.md §2.4): ldrex, the new value,
				 * strex, again while the store failed */
				struct type *nt = norm(in), *u32 = t_uint_bits(32);
				struct val v = rv(L, x->list[0], in);
				uint32_t again = new_block(L), done = new_block(L);
				br(L, again, sp);
				set_cur(L, again);
				struct ir_opnd lo[1] = {OR(a)};
				uint32_t old = intrinsic(L, IRI_LDREX, NULL, nt, lo, 1, IR_NONE, sp);
				int op = !strcmp(m, "add") ? IR_ADD : !strcmp(m, "sub") ? IR_SUB
					: !strcmp(m, "or") ? IR_OR : IR_AND;
				struct val nv = m[1] == 'w' ? v : vreg(op2(L, op, nt, vreg(old, nt), v, sp), nt);
				struct ir_opnd so[2] = {OR(a), opnd(nv)};
				uint32_t st = intrinsic(L, IRI_STREX, NULL, u32, so, 2, IR_NONE, sp);
				cbr(L, vreg(op2(L, IR_NE, t_bool, vreg(st, u32), vimm(0, u32), sp), t_bool), again,
				    done, sp);
				set_cur(L, done);
				return m[1] == 'w' ? deliver(L, vreg(old, nt), d, sp) : vnone();
			}
			if (!strcmp(m, "swap") && x->n == 1) {
				o[1] = opnd(rv(L, x->list[0], in));
				return deliver(L, vreg(intrinsic(L, IRI_ATOMIC_SWAP, NULL, norm(in), o, 2,
								 IR_NONE, sp), norm(in)), d, sp);
			}
			int id = !strcmp(m, "store") ? IRI_ATOMIC_STORE : !strcmp(m, "add") ? IRI_ATOMIC_ADD
				: !strcmp(m, "sub") ? IRI_ATOMIC_SUB : !strcmp(m, "or") ? IRI_ATOMIC_OR
				: !strcmp(m, "and") ? IRI_ATOMIC_AND : -1;
			if (id >= 0 && x->n == 1) {
				o[1] = opnd(rv(L, x->list[0], in));
				intrinsic(L, id, NULL, NULL, o, 2, IR_NONE, sp);
				return vnone();
			}
		}
		break;
	case TY_STRUCT: case TY_ENUM: {
		struct decl *fd = find_method(L, t, m);
		if (fd)
			return direct_call(L, x, fd, recv, NULL, 0, d, mode);
		if (!strcmp(m, "to_bytes"))
			return to_bytes(L, x, d);
		if (!strcmp(m, "leak")) {
			ex(L, recv, NULL);
			return vnone();
		}
		break;
	}
	default:
		break;
	}
	unsupported(L, callee->nsp, "method '%s' on %s", m, tys(t));
	return vnone();
}

static struct val call(struct lower *L, struct node *x, struct dest *d, int mode)
{
	struct node *callee = x->a;
	span sp = x->sp;
	struct decl *cd = (callee->kind == N_IDENT || callee->kind == N_MEMBER)
		? real(callee->decl) : NULL;
	if (x->n > IR_MAX_ARGS) {
		error_at(sp, "a call with more than IR_MAX_ARGS (%d) arguments", IR_MAX_ARGS);
		stop(L);
	}
	if (is_builtin(callee, "is_reachable")) {
		struct ir_program *ir = L->ir;
		struct decl *target = real(x->list[0]->decl);
		uint32_t k = 0;
		while (k < ir->nqueries && ir->queries[k] != target)
			k++;
		if (k == ir->nqueries) {
			ir->queries = grow(&ir->a, ir->queries, k, &ir->capqueries, sizeof *ir->queries);
			ir->queries[ir->nqueries++] = target;
		}
		struct ir_insn in = mk(IR_INTRINSIC, sp);
		in.aux = IRI_REACHABLE;
		in.k = k;
		in.name = target->name;
		in.dst = new_reg(L, t_bool, NULL);
		emit(L, &in);
		return deliver(L, vreg(in.dst, t_bool), d, sp);
	}
	if (cd && cd->kind == DK_BUILTIN && !strcmp(cd->name, "assert") && x->n == 1) {
		/* assert(c): a false c traps with reason assert at the call
		 * (docs/ir.md §4, docs/tools.md §2.3). */
		uint32_t ok = new_block(L), bad = new_block(L);
		cbr(L, rv(L, x->list[0], t_bool), ok, bad, sp);
		set_cur(L, bad);
		trap(L, IRT_ASSERT, sp);
		set_cur(L, ok);
		return vnone();
	}
	if (cd && cd->kind == DK_BUILTIN) {
		int some = !strcmp(cd->name, "Some"), ok = !strcmp(cd->name, "Ok"),
		    err = !strcmp(cd->name, "Err");
		if ((some || ok || err) && x->n == 1) {
			struct type *t = d && d->kind == D_MEM ? d->ty : nty(L, x);
			return construct(L, x, t, some || err ? 1 : 0, x->list, 1, d);
		}
		unsupported(L, sp, "calling '%s'", cd->name);
	}
	if (callee->kind == N_MEMBER && !cd && callee->a->ty == t_type &&
	    norm(nty(L, x))->kind == TY_SIMD)   /* V.splat(0) (docs/simd.md §4.4) */
		return simd_assoc(L, x, d);
	if (callee->kind == N_MEMBER && !cd) {
		struct decl *ed = variant_enum(callee);
		if (ed) {
			struct type *t = d && d->kind == D_MEM ? d->ty : nty(L, x);
			return construct(L, x, t, (uint32_t)variant_index(ed->node, callee->name), x->list,
					 x->n, d);
		}
		struct decl *rd = callee->a->kind == N_IDENT || callee->a->kind == N_MEMBER
			? real(callee->a->decl) : NULL;
		if (rd && rd->kind == DK_BUILTIN && (!strcmp(rd->name, "Atomic") ||
						      !strcmp(rd->name, "Critical")))
			unsupported(L, sp, "'%s.%s' outside a static initialiser", rd->name, callee->name);
		if (rd && rd->kind == DK_BUILTIN && !strcmp(rd->name, "Pool") &&
		    !strcmp(callee->name, "new")) {  /* an empty pool: length 0 */
			struct type *t = d && d->kind == D_MEM ? d->ty : nty(L, x);
			struct dest dd = need_dest(L, t, d, sp);
			struct type *lt = pool_len_type(L, t);
			store(L, pool_len_addr(L, dd.reg, sp), vimm(0, lt), sp);
			return dest_val(&dd);
		}
		if (rd && rd->kind == DK_STRUCT && !strcmp(callee->name, "new") && x->n == 0 &&
		    empty_type(d && d->kind == D_MEM ? d->ty : nty(L, x))) {
			/* an empty container, its bytes zero (docs/collections.md §2) */
			struct type *t = d && d->kind == D_MEM ? d->ty : nty(L, x);
			struct dest dd = need_dest(L, t, d, sp);
			zero_fill(L, dd.reg, t, sp);
			return dest_val(&dd);
		}
		if (rd && (rd->kind == DK_BUILTIN || rd->kind == DK_STRUCT || rd->kind == DK_ENUM ||
			   rd->kind == DK_TYPE || rd->kind == DK_GENERIC))
			unsupported(L, sp, "'%s.%s'", rd->name, callee->name);
		return method(L, x, d, mode);
	}
	if (callee->kind == N_INST) {
		struct decl *fd = callee->a->kind == N_IDENT || callee->a->kind == N_MEMBER
			? real(callee->a->decl) : NULL;
		if (fd && fd->kind == DK_FN && fd->node && fd->node->kind == N_FN) {
			struct type *xa[16];
			uint32_t n = callee->n < 16 ? callee->n : 16;
			for (uint32_t i = 0; i < n; i++)
				xa[i] = T(L, callee->list[i]->ty);
			return direct_call(L, x, fd, NULL, xa, n, d, mode);
		}
	}
	if (cd && cd->kind == DK_FN && cd->node && cd->node->kind == N_FN)
		return direct_call(L, x, cd, NULL, NULL, 0, d, mode);
	if (cd && (cd->kind == DK_LOCAL || cd->kind == DK_PARAM)) {
		struct binding *b = lookup(L, cd);
		if (b && (b->kind == B_FN || b->kind == B_BLOCK)) {
			if (mode != M_CALL)
				unsupported(L, sp, "spawning through a function value");
			return call_fn_value(L, x, b, d);
		}
	}
	if (callee->kind == N_TRAILING && callee->op == TOK_KW_FN && mode == M_CALL) {
		/* (fn(x: T) -> R { … })(v): a fn literal called where it is written */
		struct binding b = {.kind = B_BLOCK, .tb = callee, .tbf = L->fr, .tbl = L->fr->loop};
		return call_fn_value(L, x, &b, d);
	}
	unsupported(L, sp, "this call (only named functions and fn parameters bound at compile "
		    "time can be called)");
	return vnone();
}

/* ---- the expression switch ----------------------------------------------- */

static struct val emit_return(struct lower *L, struct node *value, span sp);
static struct val if_expr(struct lower *L, struct node *x, struct dest *d);
static struct val match_expr(struct lower *L, struct node *x, struct dest *d);
static struct val select_expr(struct lower *L, struct node *x, struct dest *d);
static void while_loop(struct lower *L, struct node *x);
static void for_loop(struct lower *L, struct node *x);
static struct val loop_expr(struct lower *L, struct node *x, struct dest *d);
static void binding_stmt(struct lower *L, struct node *x);
static void assign(struct lower *L, struct node *x);
static struct val try_expr(struct lower *L, struct node *x, struct dest *d);

static struct val ex1(struct lower *L, struct node *x, struct dest *d)
{
	int64_t v;
	switch (x->kind) {
	case N_INT: {
		uint64_t u;
		struct type *t = norm(nty(L, x));
		if (int_literal(x, &u) != 0)
			unsupported(L, x->sp, "this integer literal");
		if (t->kind == TY_INT && (t->flags & INT_FIXED))
			return deliver(L, vimm(fixed_raw(t, (int64_t)u), t), d, x->sp);
		return deliver(L, vimm(be_swap(t, (int64_t)u), t), d, x->sp);
	}
	case N_BYTE:
		literal_int(x, &v);
		return deliver(L, vimm(v, t_u8), d, x->sp);
	case N_BOOL:
		return deliver(L, vimm(x->op == TOK_KW_TRUE, t_bool), d, x->sp);
	case N_DECIMAL: {
		struct type *t = norm(nty(L, x));
		if (t->kind == TY_INT && (t->flags & INT_FIXED))  /* 21.5 as a q<8,8> */
			return deliver(L, vimm(decimal_raw(x, t), t), d, x->sp);
		if (t->kind == TY_FLOAT) {  /* 1.5 as an f32 or f64: its bits */
			need_type(L, t, x->sp);
			return deliver(L, vimm(t->bits == 64 ? decimal_f64(x) : decimal_f32(x), t),
				       d, x->sp);
		}
		unsupported(L, x->sp, "a decimal number other than with a unit method or as fixed "
			    "point");
		break;
	}
	case N_STRING: case N_BYTES:
		return string_lit(L, x, d);
	case N_UNDEFINED:
		return vnone();
	case N_IDENT:
		return name_val(L, x, d);
	case N_PAREN:
		return ex(L, x->a, d);
	case N_TUPLE:
		return tuple_lit(L, x, d);
	case N_ARRAY:
		return array_lit(L, x, d);
	case N_ARRAY_REPEAT:
		return repeat_lit(L, x, d);
	case N_STRUCT_LIT:
		return struct_lit(L, x, d);
	case N_BINARY:
		return binary(L, x, d);
	case N_UNARY:
		return unary(L, x, d);
	case N_CAST:
		return cast(L, x, d);
	case N_TRY:
		return try_expr(L, x, d);
	case N_CALL:
		return call(L, x, d, M_CALL);
	case N_SPAWN:
		if (!x->a || x->a->kind != N_CALL)
			unsupported(L, x->sp, "spawn of something other than a call");
		L->spawn_rt = nty(L, x);
		return call(L, x->a, d, M_SPAWN);
	case N_MEMBER:
		return member(L, x, d);
	case N_INDEX: {
		struct place P;
		pl(L, x, &P);
		return deliver(L, pl_read(L, &P, x->sp), d, x->sp);
	}
	case N_BLOCK:
		return block(L, x, d);
	case N_BINDING:
		binding_stmt(L, x);
		return vnone();
	case N_ASSIGN:
		assign(L, x);
		return vnone();
	case N_RETURN:
		if (x->b)
			return return_from(L, x);
		return emit_return(L, x->a, x->sp);
	case N_BREAK: {
		struct loop *lp = L->fr->loop;
		if (!lp)
			unsupported(L, x->sp, "'break' here");
		if (x->a) {
			if (lp->d.kind)
				ex(L, x->a, &lp->d);
			else
				ex(L, x->a, NULL);
		}
		ds_reset(L, lp->dsn, x->sp);
		br(L, lp->brk, x->sp);
		return vnone();
	}
	case N_CONTINUE: {
		struct loop *lp = L->fr->loop;
		if (!lp)
			unsupported(L, x->sp, "'continue' here");
		ds_reset(L, lp->dsn, x->sp);
		br(L, lp->cont, x->sp);
		return vnone();
	}
	case N_IF:
		return if_expr(L, x, d);
	case N_WHILE:
		while_loop(L, x);
		return vnone();
	case N_FOR:
		for_loop(L, x);
		return vnone();
	case N_LOOP:
		return loop_expr(L, x, d);
	case N_MATCH:
		return match_expr(L, x, d);
	case N_SELECT:
		return select_expr(L, x, d);
	case N_OPAQUE:
		unsupported(L, x->sp, "a '%s' block", x->aux.end > x->aux.start ? "core/program/shader"
			    : "opaque");
		break;
	case N_RANGE:
		unsupported(L, x->sp, "a range used as a value");
		break;
	default:
		unsupported(L, x->sp, "this expression (%s)", node_kind_name((enum node_kind)x->kind));
		break;
	}
	return vnone();
}

static struct val ex(struct lower *L, struct node *x, struct dest *d)
{
	if (!x)
		return vnone();
	struct type *t = x->ty;
	if (t && t->kind == TY_ERROR && x->kind != N_BINDING && x->kind != N_ASSIGN &&
	    x->kind != N_UNDEFINED)
		unsupported(L, x->sp, "this expression, whose type the checker left unresolved (an "
			    "internal error),");
	return ex1(L, x, d);
}

/* ---- 9. patterns --------------------------------------------------------- */

/* v (of type t) as a scalar register or immediate. */
static struct val scalar(struct lower *L, struct val v, struct type *t, span sp)
{
	struct type *s = norm(strip_refs(t));
	return coerce(L, v, s, sp);
}

/* v as the address of an aggregate value (through references). */
static uint32_t addr_of(struct lower *L, struct val v, struct type **t, span sp)
{
	while (v.kind == V_REG && is_ref(rty(L, v.reg)) && is_ref(rty(L, v.reg)->a))
		v = vreg(load(L, v.reg, sp), NULL);
	if (v.kind == V_REG && is_ref(rty(L, v.reg))) {
		*t = rty(L, v.reg)->a;
		return v.reg;
	}
	if (v.kind == V_MEM) {
		if (is_ref(v.ty)) {
			v = vreg(load(L, v.reg, sp), NULL);
			return addr_of(L, v, t, sp);
		}
		*t = v.ty;
		return v.reg;
	}
	assert(0);
	return 0;
}

static void test(struct lower *L, struct val c, uint32_t fail, span sp)
{
	if (fail == IR_NONE)
		return;
	uint32_t ok = new_block(L);
	cbr(L, c, ok, fail, sp);
	set_cur(L, ok);
}

/* A test only where a pattern can fail (fail is a block). */
#define TEST(c, f, s) do { if ((f) != IR_NONE) test(L, (c), (f), (s)); } while (0)

static int is_wild(struct lower *L, struct node *p)
{
	p = unparen(p);
	return p->kind == N_IDENT && p->name == L->underscore;
}

/* A name bound to a payload field of a variable-mode value is the field
 * itself: a binding in memory at the field's address (docs/enums.md §5). */
static int alias_bind(struct lower *L, struct node *p, uint32_t fa, struct type *ft)
{
	if (p->kind == N_FIELD_INIT && p->a)
		p = p->a;
	p = unparen(p);
	struct decl *d = p->decl;
	if (!d || !d->payload)
		return 0;
	/* Alternatives can name fields at different offsets. Pass the
	 * selected address through the shared binding for in-place edits. */
	struct binding *b = lookup(L, d);
	if (b && b->kind == B_MEM && !b->slot && rty(L, b->reg) == rty(L, fa)) {
		copy_to(L, b->reg, vreg(fa, rty(L, fa)), p->sp);
		return 1;
	}
	b = bind(L, L->fr, d, B_MEM);
	b->ty = ft;
	b->reg = fa;
	return 1;
}

static void pat_fields(struct lower *L, struct node *p, uint32_t a, struct type *t, uint32_t var,
		       int payload, uint32_t fail)
{
	/* Positional sub-patterns of a tuple or variant call, with `..`. */
	uint32_t n = 0;
	for (uint32_t i = 0; i < p->n; i++) {
		struct node *e = p->list[i];
		if (e->kind == N_REST)
			continue;
		if (is_wild(L, e)) {
			n++;
			continue;
		}
		uint32_t fa;
		struct type *ft;
		if (payload) {
			ft = payload_type(t, var, n);
			if (ft->kind == TY_UNIT) {
				n++;
				continue;
			}
			fa = payload_addr(L, a, var, n, e->sp);
		} else {
			ft = t->list[n];
			fa = field_addr(L, a, n, NULL, ft, e->sp);
		}
		if (!(payload && alias_bind(L, e, fa, ft)))
			pat(L, e, vmem(fa, ft), ft, fail);
		n++;
	}
}

static void pat_record(struct lower *L, struct node *p, uint32_t a, struct type *t,
		       struct node *fields, int var, uint32_t fail)
{
	for (uint32_t i = 0; i < p->n; i++) {
		struct node *fp = p->list[i];
		if (fp->kind != N_FIELD_INIT || (fp->a && is_wild(L, fp->a)))
			continue;
		int k = field_index(fields, fp->name);
		if (k < 0)
			unsupported(L, fp->sp, "field '%s' in this pattern", fp->name);
		struct type *ft;
		uint32_t fa;
		if (var >= 0) {
			ft = payload_type(t, (uint32_t)var, (uint32_t)k);
			fa = payload_addr(L, a, (uint32_t)var, (uint32_t)k, fp->sp);
		} else {
			struct node *fnode = NULL;
			for (uint32_t j = 0, c = 0; j < fields->n; j++)
				if (fields->list[j]->kind == N_FIELD && (int)c++ == k)
					fnode = fields->list[j];
			ft = field_type(t, fnode);
			fa = field_addr(L, a, (uint32_t)k, fp->name, ft, fp->sp);
		}
		if (var >= 0 && alias_bind(L, fp, fa, ft))
			continue;
		if (fp->a)
			pat(L, fp->a, vmem(fa, ft), ft, fail);
		else if (fp->decl)
			bind_val(L, fp->decl, vmem(fa, ft), ft, fp->sp);
	}
}

/* Compares the slice or array at v with the bytes of a string pattern. */
static void pat_string(struct lower *L, struct node *p, struct val v, struct type *t,
		       uint32_t fail)
{
	span sp = p->sp;
	uint32_t n = lex_unescape(p->sp, NULL, 0);
	uint8_t *buf = arena_alloc(&L->ir->a, n + 1);
	lex_unescape(p->sp, buf, n);
	struct type *at;
	uint32_t a = addr_of(L, v, &at, sp);
	(void)t;
	struct val len = len_of(L, a, sp);
	TEST(vreg(op2(L, IR_EQ, t_bool, len, vimm(n, t_usize), sp), t_bool), fail, sp);
	for (uint32_t i = 0; i < n; i++) {
		uint32_t e = load(L, elem_addr(L, a, vimm(i, t_usize), sp), sp);
		TEST(vreg(op2(L, IR_EQ, t_bool, vreg(e, t_u8), vimm(buf[i], t_u8), sp), t_bool), fail,
		     sp);
	}
}

/* Does pattern p bind a name? */
static int binds(struct node *p)
{
	if (!p)
		return 0;
	if (p->kind == N_IDENT)
		return is_binding_ident(p);
	if (p->kind == N_REST || p->kind == N_FIELD_INIT)
		return p->decl != NULL || binds(p->a);
	if (p->kind == N_BINARY)
		return binds(p->a) || binds(p->b);
	if (p->kind == N_RANGE)
		return 0;
	if (binds(p->a))
		return 1;
	for (uint32_t i = 0; i < p->n; i++)
		if (binds(p->list[i]))
			return 1;
	return 0;
}

static void pat(struct lower *L, struct node *p, struct val v, struct type *t, uint32_t fail)
{
	span sp = p->sp;
	struct type *s = norm(strip_refs(t));
	if (fail == IR_NONE && !binds(p))
		return;  /* nothing to test and nothing to bind */
	switch (p->kind) {
	case N_PAREN:
		pat(L, p->a, v, t, fail);
		return;
	case N_IDENT: {
		if (p->name == L->underscore)
			return;
		if (is_binding_ident(p)) {
			bind_val(L, real(p->decl), v, t, sp);
			return;
		}
		if (is_builtin(p, "None")) {
			struct type *ot;
			uint32_t a = addr_of(L, v, &ot, sp);
			TEST(is_variant(L, a, 0, sp), fail, sp);
			return;
		}
		break;
	}
	case N_MEMBER: {
		struct decl *ed = variant_enum(p);
		if (ed) {
			struct type *et;
			uint32_t a = addr_of(L, v, &et, sp);
			TEST(is_variant(L, a, (uint32_t)variant_index(ed->node, p->name), sp), fail, sp);
			return;
		}
		break;
	}
	case N_RANGE: {
		struct val x = scalar(L, v, t, sp);
		if (p->a) {
			struct val lo = rv(L, p->a, s);
			TEST(vreg(op2(L, IR_GE, t_bool, x, lo, sp), t_bool), fail, sp);
		}
		if (p->b) {
			struct val hi = rv(L, p->b, s);
			TEST(vreg(op2(L, IR_LT, t_bool, x, hi, sp), t_bool), fail, sp);
		}
		return;
	}
	case N_STRING: case N_BYTES:
		pat_string(L, p, v, t, fail);
		return;
	case N_BINARY:
		if (p->op == TOK_PIPE) {
			uint32_t ok = new_block(L), other = new_block(L);
			pat(L, p->a, v, t, other);
			br(L, ok, sp);
			set_cur(L, other);
			pat(L, p->b, v, t, fail);
			br(L, ok, sp);
			set_cur(L, ok);
			return;
		}
		break;
	case N_TUPLE: {
		struct type *tt;
		uint32_t a = addr_of(L, v, &tt, sp);
		pat_fields(L, p, a, tt, 0, 0, fail);
		return;
	}
	case N_ARRAY: {
		struct type *at;
		uint32_t a = addr_of(L, v, &at, sp);
		uint32_t fixed = 0, rest = UINT32_MAX;
		for (uint32_t i = 0; i < p->n; i++)
			if (p->list[i]->kind == N_REST)
				rest = i;
			else
				fixed++;
		struct val n = len_of(L, a, sp);
		if (n.kind == V_REG)
			TEST(vreg(op2(L, rest == UINT32_MAX ? IR_EQ : IR_GE, t_bool, n,
					 vimm(fixed, t_usize), sp), t_bool), fail, sp);
		else if (rest == UINT32_MAX ? n.imm != fixed : n.imm < fixed)
			TEST(vimm(0, t_bool), fail, sp);
		uint32_t tail = rest == UINT32_MAX ? 0 : p->n - rest - 1;
		for (uint32_t i = 0; i < p->n; i++) {
			struct node *e = p->list[i];
			if (e->kind == N_REST) {
				if (!e->decl)
					continue;
				struct val hi = n.kind == V_IMM ? vimm(n.imm - tail, t_usize)
					: (tail ? vreg(op2(L, IR_SUB, t_usize, n, vimm(tail, t_usize), sp),
						       t_usize) : n);
				uint32_t sl = mkslice(L, a, vimm(rest, t_usize), hi, e->sp);
				bind_val(L, real(e->decl), vreg(sl, rty(L, sl)), rty(L, sl), e->sp);
				continue;
			}
			if (is_wild(L, e))
				continue;
			struct val at_i;
			if (rest == UINT32_MAX || i < rest)
				at_i = vimm(i, t_usize);
			else if (n.kind == V_IMM)
				at_i = vimm(n.imm - tail + (i - rest - 1), t_usize);
			else
				at_i = vreg(op2(L, IR_SUB, t_usize, n, vimm(tail - (i - rest - 1), t_usize), sp),
					    t_usize);
			uint32_t ea = elem_addr(L, a, at_i, e->sp);
			pat(L, e, vmem(ea, at->a), at->a, fail);
		}
		return;
	}
	case N_CALL: {
		struct node *c = p->a;
		int some = is_builtin(c, "Some"), ok = is_builtin(c, "Ok"), err = is_builtin(c, "Err");
		struct decl *ed = variant_enum(c);
		if (!some && !ok && !err && !ed)
			break;
		struct type *et;
		uint32_t a = addr_of(L, v, &et, sp);
		uint32_t var = some || err ? 1 : ok ? 0 : (uint32_t)variant_index(ed->node, c->name);
		TEST(is_variant(L, a, var, sp), fail, sp);
		pat_fields(L, p, a, et, var, 1, fail);
		return;
	}
	case N_STRUCT_LIT: {
		struct type *st;
		uint32_t a = addr_of(L, v, &st, sp);
		struct decl *ed = variant_enum(p->a);
		if (ed) {
			int k = variant_index(ed->node, p->a->name);
			TEST(is_variant(L, a, (uint32_t)k, sp), fail, sp);
			pat_record(L, p, a, st, ed->node->list[k], k, fail);
		} else {
			pat_record(L, p, a, st, struct_node(st), -1, fail);
		}
		return;
	}
	default:
		break;
	}
	/* A constant that is a variant without payload, `pub const Get: Method =
	 * Method.Get` (docs/http.md §3): the tag's test, as the variant's. */
	if (s->kind == TY_ENUM && (p->kind == N_IDENT || p->kind == N_MEMBER)) {
		struct cval *cvl = fold(L, p, s);
		if (cvl && cvl->kind == CV_ENUM && cvl->u.agg.n == 0) {
			struct type *et;
			uint32_t a = addr_of(L, v, &et, sp);
			TEST(is_variant(L, a, cvl->tag, sp), fail, sp);
			return;
		}
	}
	/* A value to compare with: a literal or a constant. */
	if (!ir_is_scalar(s))
		unsupported(L, sp, "this pattern on %s", tys(s));
	struct val x = scalar(L, v, t, sp);
	struct val k = rv(L, p, s);
	TEST(vreg(op2(L, IR_EQ, t_bool, x, k, sp), t_bool), fail, sp);
}

/* ---- 10. statements and control flow ------------------------------------- */

static int is_value_stmt(struct node *s)
{
	return s->kind != N_BINDING && s->kind != N_ASSIGN && s->kind != N_WHILE &&
	       s->kind != N_FOR && s->kind != N_OPAQUE;
}

static struct val block(struct lower *L, struct node *x, struct dest *d)
{
	if (!x)
		return vnone();
	if (x->kind != N_BLOCK)
		return ex(L, x, d);
	struct val v = vnone();
	uint32_t n0 = L->ndsm;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *s = x->list[i];
		if (i + 1 == x->n && is_value_stmt(s))
			v = ex(L, s, d);
		else
			ex(L, s, NULL);
	}
	ds_reset(L, n0, x->sp);  /* the scope's growing arrays: one store per stack */
	L->ndsm = n0;
	return v;
}

/* Leaves the function the current frame belongs to, with its result
 * already in place. */
static void leave(struct lower *L, span sp)
{
	struct frame *F = L->fr;
	ds_reset(L, F->dsn, sp);
	if (F->inl) {
		br(L, F->rblock, sp);
		return;
	}
	if (F->hidden)  /* a plain return of a chain member: Ok */
		set_tag(L, 0, 0, sp);
	struct ir_insn in = mk(L->f->flags & IRF_ISR ? IR_ISR_EXIT : IR_RET, sp);
	emit(L, &in);
}

static void ret_val(struct lower *L, struct val v, span sp)
{
	struct frame *F = L->fr;
	if (F->rkind == R_NONE || v.kind == V_NONE) {
		leave(L, sp);
		return;
	}
	if (F->hidden && !F->inl) {  /* a chain member's scalar T: Ok(v) */
		v = coerce(L, v, F->ret, sp);
		store(L, payload_addr(L, 0, 0, 0, sp), v, sp);
		leave(L, sp);
		return;
	}
	if (F->inl || F->rkind == R_MEM) {
		deliver(L, v, &F->rd, sp);
		leave(L, sp);
		return;
	}
	v = coerce(L, v, F->ret, sp);
	if (is_ref(F->ret) && v.kind == V_REG && rsp(rty(L, v.reg)) != rsp(F->ret) &&
	    !mapped_refs(L, F->ret, rty(L, v.reg)))
		unsupported(L, sp, "returning a %s reference from '%s', whose result type does not "
			    "name the space", ir_space_name(rsp(rty(L, v.reg))), L->f->name);
	struct ir_opnd o = opnd(v);
	ds_reset(L, F->dsn, sp);
	struct ir_insn in = mk(IR_RET, sp);
	in.a = &o;
	in.n = 1;
	emit(L, &in);
}

static struct val emit_return(struct lower *L, struct node *value, span sp)
{
	struct frame *F = L->fr;
	if (!value) {
		leave(L, sp);
		return vnone();
	}
	struct val v = ex(L, value, F->rkind == R_MEM || (F->inl && F->rkind == R_REG) ? &F->rd
			  : NULL);
	if (v.kind == V_NONE && ended(L))
		return vnone();
	if (F->rkind == R_MEM || (F->inl && F->rkind == R_REG))
		leave(L, sp);
	else
		ret_val(L, v, sp);
	return vnone();
}

/* e?: an Err goes back to the caller as the function's own Err. */
static struct val try_expr(struct lower *L, struct node *x, struct dest *d)
{
	span sp = x->sp;
	struct val r = ex(L, x->a, NULL);
	struct type *rt;
	uint32_t a = addr_of(L, r, &rt, sp);
	uint32_t okb = new_block(L), errb = new_block(L);
	cbr(L, is_variant(L, a, 0, sp), okb, errb, sp);
	set_cur(L, errb);
	struct frame *F = L->fr;
	if (F->rkind != R_MEM || F->ret->kind != TY_RESULT)
		unsupported(L, sp, "'?' here");
	set_tag(L, F->rd.reg, 1, sp);
	struct dest ed = {D_MEM, payload_addr(L, F->rd.reg, 1, 0, sp), F->ret->b};
	if (F->ret->b->kind != TY_UNIT)
		copy_payload(L, a, 1, &ed, sp);
	leave(L, sp);
	set_cur(L, okb);
	if (rt->a->kind == TY_UNIT)
		return vnone();
	uint32_t p = payload_addr(L, a, 0, 0, sp);
	return deliver(L, vmem(p, rt->a), d, sp);
}

static void cond_branch(struct lower *L, struct node *c, uint32_t t, uint32_t f)
{
	if (c->kind == N_LET_COND) {
		struct val v = ex(L, c->b, NULL);
		pat(L, c->a, v, nty(L, c->b), f);
		br(L, t, c->sp);
		return;
	}
	cbr(L, rv(L, c, t_bool), t, f, c->sp);
}

/* A map key hashed and compared as the integer it is: an integer of a
 * fixed width (not a varint, an endian or a fixed-point one) or a bool;
 * one hashed as its bytes: &[u8]; and one hashed and compared field by
 * field: a struct, tuple, fixed array or fixed-mode enum (Option and
 * Result too) of those integers and bools
 * (key_walk; docs/stdlib.md). */
static int map_int_key(const struct type *t)
{
	return t && (t->kind == TY_BOOL ||
		     (t->kind == TY_INT && t->bits && t->bits <= 64 &&
		      !(t->flags & (INT_ENDIAN | INT_VAR | INT_FIXED))));
}

static int map_str_key(const struct type *t)
{
	return t && t->kind == TY_REF && !t->b && t->a && t->a->kind == TY_ARRAY &&
	       t->a->sub == ARR_FROZEN && t->a->a && t->a->a->kind == TY_INT &&
	       t->a->a->bits == 8 && !(t->a->a->flags & INT_SIGNED);
}

static int map_flat_key(const struct type *t)
{
	return t && (t->kind == TY_STRUCT || (t->kind == TY_TUPLE && !t->decl && !t->name) ||
		     (t->kind == TY_ARRAY && t->sub == ARR_FIXED) ||
		     (t->kind == TY_ENUM && !is_varenum(t)) || t->kind == TY_OPTION ||
		     t->kind == TY_RESULT);
}

/* exec.event.exec_full(), the standard library's `#[intrinsic] fn
 * exec_full() -> bool`: whether async fn main runs on the full executor
 * (docs/exec.md §14.1). 1 or 0 when cond is a call of it, else -1. The
 * HAL writes `if event.exec_full() { … } else { … }`, and only the branch
 * the program's executor takes is lowered, so a program on the micro
 * executor gets exactly the IR it got before the full executor existed. */
static int is_core_call(const struct node *c)
{
	while (c && c->kind == N_PAREN)
		c = c->a;
	struct decl *fd = c && c->kind == N_CALL && !c->n && c->a ? real(c->a->decl) : NULL;
	return fd && fd->kind == DK_FN && fd->node && !fd->node->c && fd->name &&
	       !strcmp(fd->name, "core_number") && fd->mod && !strcmp(fd->mod->name, "hal.cpu") &&
	       attr(fd->node, ATTR_INTRINSIC);
}

static int exec_full_cond(struct lower *L, const struct node *c)
{
	while (c && c->kind == N_PAREN)
		c = c->a;
	/* hal.cpu.core_number() == K, != K: the program's core (docs/cores.md §2),
	 * folded so that the HAL's per-core registers cost a program nothing */
	if (c && c->kind == N_BINARY && (c->op == TOK_EQ_EQ || c->op == TOK_BANG_EQ) &&
	    c->b && c->b->kind == N_INT && is_core_call(c->a)) {
		uint64_t k;
		if (int_literal(c->b, &k) == 0)
			return (k == L->ir->core) == (c->op == TOK_EQ_EQ);
	}
	if (!c || c->kind != N_CALL || c->n || !c->a)
		return -1;
	const struct node *callee = c->a;
	struct type *targ = NULL;
	if (callee->kind == N_INST && callee->n == 1 && callee->a) {
		targ = T(L, callee->list[0]->ty);
		callee = callee->a;
	}
	struct decl *fd = real(callee->decl);
	if (!fd || fd->kind != DK_FN || !fd->node || fd->node->c || !fd->name ||
	    (strcmp(fd->name, "exec_full") && strcmp(fd->name, "prio") &&
	     strcmp(fd->name, "executor") && strcmp(fd->name, "word_sized") &&
	     strcmp(fd->name, "wake_ring") && strcmp(fd->name, "prof_gpu") &&
	     strcmp(fd->name, "gpu_debug") && strcmp(fd->name, "app_loop") &&
	     strcmp(fd->name, "instances") &&
	     strcmp(fd->name, "key_str") && strcmp(fd->name, "key_flat")) ||
	    !attr(fd->node, ATTR_INTRINSIC))
		return -1;
	/* hal.host.wake_ring(): whether the program's wake source is io_uring
	 * (docs/os.md §3.4), the host manifest's first wake kind or [target]
	 * wake / --wake: Linux's os.wake keeps one source's code */
	if (!strcmp(fd->name, "wake_ring"))
		return L->p->host_mf && L->p->host_mf->wake_sel == HOST_WAKE_IO_URING;
	/* hal.host.app_loop(): only programs importing std.win need
	 * AppKit, the Windows message queue or the Linux SDL wait. */
	if (!strcmp(fd->name, "app_loop")) {
		if (!L->p->host_mf)
			return 0;
		for (uint32_t i = 0; i < L->p->nmods; i++)
			if (L->p->mods[i]->std && !strcmp(L->p->mods[i]->name, "win"))
				return 1;
		return 0;
	}
	/* hal.host.prof_gpu(): whether gyr prof --gpu built the image
	 * (docs/gpu.md §7): std.gpu's frame lines fold away otherwise */
	if (!strcmp(fd->name, "prof_gpu"))
		return L->p->prof_gpu != 0;
	if (!strcmp(fd->name, "gpu_debug"))
		return L->p->gpu_debug != 0;
	/* exec.event.executor(): whether the program runs an executor at all;
	 * sync.word_sized<T>(): whether T is an integer of at most 4 bytes,
	 * which a Spsc carries in a FIFO word (docs/cores.md §4) */
	if (!strcmp(fd->name, "executor"))
		return L->p->has_exec != 0;
	/* collections.map.key_str<K>(): whether K is a key hashed as a byte
	 * string; key_flat<K>(): whether it is a struct, tuple, fixed array or enum
	 * hashed and compared field by field (docs/stdlib.md) */
	if (!strcmp(fd->name, "key_str"))
		return map_str_key(targ);
	if (!strcmp(fd->name, "key_flat"))
		return map_flat_key(targ);
	if (!strcmp(fd->name, "word_sized"))
		return targ && targ->kind == TY_INT && targ->bits && targ->bits <= 32 &&
		       !(targ->flags & INT_ENDIAN);
	/* exec.event.instances(): whether a completion can wake one instance of
	 * a dynamic pool: a host's program that has such a pool */
	if (!strcmp(fd->name, "instances")) {
		const struct ds_info *ds = L->p->stacks;
		for (uint32_t k = 0; L->p->host_mf && ds && k < ds->ns; k++)
			if (ds->s[k].pool)
				return 1;
		return 0;
	}
	/* exec.event.prio(): whether the program has priority executors
	 * (docs/exec.md §15), folded the same way */
	if (!strcmp(fd->name, "prio"))
		return L->p->exec_levels != 0;
	return L->p->exec_full != 0;
}

/* exec.full's with_timeout or join, when call calls it (docs/exec.md
 * §14.8). */
static struct decl *wait_fn_of(struct node *call)
{
	struct node *c = call->a;
	struct decl *fd = c && (c->kind == N_IDENT || c->kind == N_MEMBER) ? real(c->decl) : NULL;
	if (!fd || fd->kind != DK_FN || !fd->node || fd->node->c || !fd->mod ||
	    strcmp(fd->mod->name, "exec.full") ||
	    (strcmp(fd->name, "with_timeout") && strcmp(fd->name, "join")))
		return NULL;
	return fd;
}

/* The await of `R = await_take f` into its place: a register, or the
 * address an aggregate goes to. */
static void take_into(struct lower *L, struct ir_opnd *f, struct type *rt, uint32_t addr, span sp)
{
	struct ir_insn tk = mk(IR_AWAIT_TAKE, sp);
	tk.a = f;
	tk.n = 1;
	if (rt->kind == TY_UNIT || rt->kind == TY_NEVER || addr == IR_NONE) {
		emit(L, &tk);
	} else if (ir_is_scalar(norm(rt))) {
		tk.dst = new_reg(L, norm(rt), NULL);
		emit(L, &tk);
		store(L, addr, vreg(tk.dst, norm(rt)), sp);
	} else {
		tk.sret = addr;
		emit(L, &tk);
	}
}

/* await with_timeout(d, f): a select of f and exec.full's
 * timeout_wait(d) (hal.timer.after), Ok(f's result) in the one arm and
 * Err(Timeout.Elapsed) in the other, the losing future cancelled. await
 * join(a, b, …): one await point on all the futures (docs/ir.md §2),
 * their results into the tuple's fields. Both are awaited where they are
 * called; the futures they take are built right there. */
static struct val await_wait_fn(struct lower *L, struct node *call, struct decl *fd, struct dest *d,
				span sp)
{
	struct type *ft = nty(L, call), *rt = ft && ft->kind == TY_FUTURE ? ft->a : NULL;
	if (!rt)
		unsupported(L, sp, "this %s", fd->name);
	struct dest dd = need_dest(L, rt, d && d->kind && norm(d->ty) == norm(rt) ? d : NULL, sp);
	if (dd.kind != D_MEM)
		unsupported(L, sp, "this %s", fd->name);
	if (!strcmp(fd->name, "join")) {
		struct ir_opnd fs[IR_MAX_ARGS];
		if (call->n > IR_MAX_ARGS)
			unsupported(L, sp, "a join of more than %d futures", IR_MAX_ARGS);
		for (uint32_t i = 0; i < call->n; i++) {
			struct val f = rv(L, call->list[i], NULL);
			if (f.kind != V_REG)
				unsupported(L, call->list[i]->sp, "this future");
			fs[i] = opnd(f);
		}
		uint32_t resume = new_block(L);
		struct ir_insn ap = mk(IR_AWAIT_POINT, sp);
		ap.a = fs;
		ap.n = call->n;
		ap.k = L->f->nawait++;
		ap.succ = &resume;
		ap.nsucc = 1;
		emit(L, &ap);
		set_cur(L, resume);
		for (uint32_t i = 0; i < call->n; i++) {
			struct type *et = rt->list[i];
			uint32_t fa = et->kind == TY_UNIT ? IR_NONE : field_addr(L, dd.reg, i, NULL, et, sp);
			take_into(L, &fs[i], et, fa, sp);
		}
		return dest_val(&dd);
	}
	struct decl *td = symtab_get(&fd->mod->items, intern_cstr(&L->p->names, "timeout_wait"));
	if (!td || td->kind != DK_FN || !td->node || !ir_lowered_alone(td->node))
		unsupported(L, sp, "with_timeout without exec.full's timeout_wait");
	struct val dv = rv(L, call->list[0], fd->ty->list[0]);
	struct val f = rv(L, call->list[1], NULL);
	if (f.kind != V_REG)
		unsupported(L, call->list[1]->sp, "this future");
	struct ir_func *tg = instance(L, td, NULL, 0, NULL, 0, sp);
	if (!tg)
		stop(L);
	struct ir_opnd ta = opnd(dv);
	struct ir_insn fi = mk(IR_FUTURE, sp);
	fi.callee = tg;
	fi.a = &ta;
	fi.n = 1;
	fi.dst = new_reg(L, t_wrap(TY_FUTURE, tg->ret), NULL);
	emit(L, &fi);
	struct ir_opnd fs[2] = {opnd(f), OR(fi.dst)};
	uint32_t arms[2] = {new_block(L), new_block(L)}, join = new_block(L);
	struct ir_insn sel = mk(IR_SELECT, sp);
	sel.a = fs;
	sel.n = 2;
	sel.succ = arms;
	sel.nsucc = 2;
	emit(L, &sel);
	struct type *ok = rt->a;
	for (uint32_t k = 0; k < 2; k++) {
		set_cur(L, arms[k]);
		if (k == 0) {
			uint32_t pa = ok->kind == TY_UNIT ? IR_NONE : payload_addr(L, dd.reg, 0, 0, sp);
			take_into(L, &fs[0], ok, pa, sp);
		} else {
			take_into(L, &fs[1], t_unit, IR_NONE, sp);
			set_tag(L, payload_addr(L, dd.reg, 1, 0, sp), 0, sp);   /* Timeout.Elapsed */
		}
		struct ir_insn cn = mk(IR_CANCEL, sp);
		cn.a = &fs[1 - k];
		cn.n = 1;
		emit(L, &cn);
		set_tag(L, dd.reg, k, sp);
		br(L, join, sp);
	}
	set_cur(L, join);
	return dest_val(&dd);
}

static struct val if_expr(struct lower *L, struct node *x, struct dest *d)
{
	span sp = x->sp;
	int full = exec_full_cond(L, x->a);
	if (full == 1)
		return block(L, x->b, d);
	if (full == 0)
		return x->c ? block(L, x->c, d) : vnone();
	struct type *t = nty(L, x);
	struct dest dd = {0, 0, NULL};
	if (x->c)
		dd = need_dest(L, t, d, sp);
	uint32_t tb = new_block(L), eb = new_block(L), join = new_block(L);
	cond_branch(L, x->a, tb, eb);
	set_cur(L, tb);
	block(L, x->b, dd.kind ? &dd : NULL);
	br(L, join, sp);
	set_cur(L, eb);
	if (x->c)
		block(L, x->c, dd.kind ? &dd : NULL);
	br(L, join, sp);
	set_cur(L, join);
	return dest_val(&dd);
}

static void while_loop(struct lower *L, struct node *x)
{
	uint32_t head = new_block(L), body = new_block(L), exit = new_block(L);
	br(L, head, x->sp);
	set_cur(L, head);
	cond_branch(L, x->a, body, exit);
	set_cur(L, body);
	struct loop lp = {L->fr->loop, exit, head, {0, 0, NULL}, L->ndsm};
	L->fr->loop = &lp;
	block(L, x->b, NULL);
	L->fr->loop = lp.up;
	br(L, head, x->sp);
	set_cur(L, exit);
}

static struct val loop_expr(struct lower *L, struct node *x, struct dest *d)
{
	struct type *t = nty(L, x);
	struct dest dd = need_dest(L, t, d, x->sp);
	uint32_t head = new_block(L), exit = new_block(L);
	br(L, head, x->sp);
	set_cur(L, head);
	struct loop lp = {L->fr->loop, exit, head, dd, L->ndsm};
	L->fr->loop = &lp;
	block(L, x->a, NULL);
	L->fr->loop = lp.up;
	br(L, head, x->sp);
	set_cur(L, exit);
	if (t->kind == TY_NEVER)
		return vnone();
	return dest_val(&dd);
}

/* for s in xs over a sequential array (docs/enums.md §8): a reference
 * to each element in turn, the next one by next_variant, up to the byte
 * length taken once. */
static void seq_for(struct lower *L, struct node *x)
{
	struct node *it = unparen(x->b);
	span sp = x->sp;
	struct type *st = seq_sub(L, it->ty), *at;
	uint32_t h = agg_addr(L, it, &at);
	struct type *ht = rty(L, h), *pt = x->a ? x->a->ty : NULL;
	int mut = pt && pt->kind == TY_REF && (pt->sub & REF_MUT) && (ht->sub & REF_MUT);
	struct type *et = ref_to(L, st->a, rsp(ht), mut);
	uint32_t head = new_block(L), body = new_block(L), step = new_block(L), exit = new_block(L);
	struct val n = len_of(L, h, sp);
	uint32_t e0 = elem_addr(L, h, vimm(0, t_usize), sp);
	uint32_t cur = new_reg(L, et, NULL);
	copy_to(L, cur, vreg(rty(L, e0) == et ? e0 : op1(L, IR_CAST, et, vreg(e0, NULL), sp), et), sp);
	uint32_t ix = IR_NONE;
	if (x->d) {   /* for i, s in xs: the elements counted from 0 */
		ix = new_reg(L, t_usize, NULL);
		copy_to(L, ix, vimm(0, t_usize), sp);
	}
	struct val b0 = vreg(op1(L, IR_CAST, t_usize, vreg(cur, et), sp), t_usize);
	struct val end = vreg(op2(L, IR_ADD, t_usize, b0, n, sp), t_usize);
	br(L, head, sp);
	set_cur(L, head);
	struct val at_ = vreg(op1(L, IR_CAST, t_usize, vreg(cur, et), sp), t_usize);
	cbr(L, vreg(op2(L, IR_LT, t_bool, at_, end, sp), t_bool), body, exit, sp);
	set_cur(L, body);
	if (x->d)
		pat(L, x->d, vreg(ix, t_usize), t_usize, IR_NONE);
	pat(L, x->a, vreg(cur, et), et, IR_NONE);
	struct loop lp = {L->fr->loop, exit, step, {0, 0, NULL}, L->ndsm};
	L->fr->loop = &lp;
	block(L, x->c, NULL);
	L->fr->loop = lp.up;
	br(L, step, sp);
	set_cur(L, step);
	copy_to(L, cur, vreg(next_variant(L, cur, sp), et), sp);
	if (x->d)
		copy_to(L, ix, vreg(op2(L, IR_ADD, t_usize, vreg(ix, t_usize), vimm(1, t_usize), sp),
				    t_usize), sp);
	br(L, head, sp);
	set_cur(L, exit);
}

/* v as a value of the unsigned type u of its width: a constant is put in
 * a register of its own type first, so the cast keeps its bits. */
static struct val as_unsigned(struct lower *L, struct val v, struct type *t, struct type *u,
			      span sp)
{
	if (t == u)
		return v;
	if (v.kind == V_IMM) {
		uint32_t r = new_reg(L, t, NULL);
		copy_to(L, r, v, sp);
		v = vreg(r, t);
	}
	return vreg(op1(L, IR_CAST, u, v, sp), u);
}

/* for k in (a..b).rev(), (a..b).step_by(s) and their combinations
 * (docs/concept.md): the counter is lo + j for an offset j in the
 * unsigned type of its width, so no step overflows. The last offset is
 * n = hi - 1 - lo; the offsets are taken s apart from 0 (anchor lo) or
 * from n (anchor hi), and visited upwards or downwards; j stops before it
 * would pass either end. A step that is not above 0 traps. */
static void adapted_for(struct lower *L, struct node *x, struct node *rg, int down, int ahi,
			struct node *step)
{
	span sp = x->sp;
	struct type *et = norm(nty(L, rg)->a);
	if (!rg->a || !rg->b)
		unsupported(L, rg->sp, "a 'for' over a range without both bounds");
	struct val lo = rv(L, rg->a, et->kind == TY_INTLIT ? NULL : et);
	struct val hi = rv(L, rg->b, et->kind == TY_INTLIT ? NULL : et);
	int loose = 0;
	int64_t klo = 0, khi = -1;
	if (et->kind == TY_INTLIT) {  /* an untyped counter: counts in usize */
		lo = coerce(L, lo, t_usize, sp);
		hi = coerce(L, hi, t_usize, sp);
		et = t_usize;
		int64_t llo, lhi, hlo, hhi;
		loose = loose_range(lo, &llo, &lhi) && loose_range(hi, &hlo, &hhi)
			? LOOSE_RANGED : LOOSE_ANY;
		if (loose == LOOSE_RANGED) {
			klo = llo;
			khi = hhi - 1;
		}
	}
	struct type *u = NULL;
	if (et->kind == TY_INT && !(et->flags & (INT_ENDIAN | INT_VAR | INT_FIXED)))
		u = !(et->flags & INT_SIGNED) ? et : !strcmp(et->name, "isize") ? t_usize
			: t_uint_bits(et->bits);
	if (!u) {
		unsupported(L, rg->sp, "a reversed or stepped range of %s", tys(et));
		return;
	}
	struct val s = step ? rv(L, step, et) : vimm(1, et);
	if (s.kind != V_IMM) {   /* step_by(0) and a negative step trap */
		uint32_t ok = new_block(L), bad = new_block(L);
		cbr(L, vreg(op2(L, IR_GT, t_bool, s, vimm(0, et), sp), t_bool), ok, bad, sp);
		set_cur(L, bad);
		trap(L, IRT_ASSERT, sp);
		set_cur(L, ok);
	}
	uint32_t go = new_block(L), body = new_block(L), next = new_block(L), more = new_block(L);
	uint32_t exit = new_block(L);
	cbr(L, vreg(op2(L, IR_LT, t_bool, lo, hi, sp), t_bool), go, exit, sp);
	set_cur(L, go);
	struct val lou = as_unsigned(L, lo, et, u, sp), hiu = as_unsigned(L, hi, et, u, sp);
	struct val su = as_unsigned(L, s, et, u, sp);
	struct val n = vreg(op2(L, IR_SUB, u, vreg(op2(L, IR_SUB, u, hiu, lou, sp), u), vimm(1, u),
			       sp), u);
	int one = s.kind == V_IMM && s.imm == 1;
	uint32_t j = new_reg(L, u, NULL);
	if (down == ahi || one) {
		copy_to(L, j, down ? n : vimm(0, u), sp);
	} else {
		struct val r = vreg(op2(L, IR_REM, u, n, su, sp), u);   /* n % s */
		copy_to(L, j, down ? vreg(op2(L, IR_SUB, u, n, r, sp), u) : r, sp);
	}
	br(L, body, sp);
	set_cur(L, body);
	struct val k = vreg(op2(L, IR_ADD, u, lou, vreg(j, u), sp), u);
	if (u != et)
		k = vreg(op1(L, IR_CAST, et, k, sp), et);
	k.loose = (uint8_t)loose;
	k.lo = klo;
	k.hi = khi;
	pat(L, x->a, k, loose ? t_usize : et, IR_NONE);
	struct loop lp = {L->fr->loop, exit, next, {0, 0, NULL}, L->ndsm};
	L->fr->loop = &lp;
	block(L, x->c, NULL);
	L->fr->loop = lp.up;
	br(L, next, sp);
	set_cur(L, next);
	/* room for one more step: j >= s going down, n - j >= s going up */
	struct val room = down ? vreg(j, u) : vreg(op2(L, IR_SUB, u, n, vreg(j, u), sp), u);
	cbr(L, vreg(op2(L, IR_GE, t_bool, room, su, sp), t_bool), more, exit, sp);
	set_cur(L, more);
	copy_to(L, j, vreg(op2(L, down ? IR_SUB : IR_ADD, u, vreg(j, u), su, sp), u), sp);
	br(L, body, sp);
	set_cur(L, exit);
}

static void for_loop(struct lower *L, struct node *x)
{
	struct node *it = unparen(x->b);
	span sp = x->sp;
	if (is_seq(strip_refs(it->ty))) {
		seq_for(L, x);
		return;
	}
	{
		int down, ahi, ns;
		struct node *step;
		struct node *rg = for_range(x->b, &down, &ahi, &step, &ns);
		if (rg && (down || step)) {
			adapted_for(L, x, rg, down, ahi, step);
			return;
		}
		if (rg)
			it = rg;
	}
	uint32_t head = new_block(L), body = new_block(L), step = new_block(L), exit = new_block(L);
	uint32_t k;
	struct val hi, elem_addr_base = vnone();
	struct type *et = NULL, *at = NULL;
	int loose = 0;
	int64_t klo = 0, khi = -1;
	if (it->kind == N_RANGE) {
		struct type *rt = nty(L, it);
		et = norm(rt->a);
		if (!it->a || !it->b)
			unsupported(L, it->sp, "a 'for' over a range without both bounds");
		struct val lo = rv(L, it->a, et->kind == TY_INTLIT ? NULL : et);
		hi = rv(L, it->b, et->kind == TY_INTLIT ? NULL : et);
		if (et->kind == TY_INTLIT) {  /* an untyped counter: counts in usize */
			lo = coerce(L, lo, t_usize, sp);
			hi = coerce(L, hi, t_usize, sp);
			et = t_usize;
			/* its values: lo .. hi - 1, from the bounds' ranges */
			int64_t llo, lhi, hlo, hhi;
			loose = loose_range(lo, &llo, &lhi) && loose_range(hi, &hlo, &hhi)
				? LOOSE_RANGED : LOOSE_ANY;
			if (loose == LOOSE_RANGED) {
				klo = llo;
				khi = hhi - 1;
			}
		}
		k = new_reg(L, et, NULL);
		copy_to(L, k, lo, sp);
	} else {
		uint32_t a = agg_addr(L, it, &at);
		if (at->kind != TY_ARRAY || at->sub == ARR_GROW || at->sub == ARR_SHRINK)
			unsupported(L, it->sp, "a 'for' over %s", tys(at));
		elem_addr_base = vreg(a, rty(L, a));
		hi = len_of(L, a, sp);
		et = t_usize;
		k = new_reg(L, t_usize, NULL);
		copy_to(L, k, vimm(0, t_usize), sp);
	}
	br(L, head, sp);
	set_cur(L, head);
	cbr(L, vreg(op2(L, IR_LT, t_bool, vreg(k, et), hi, sp), t_bool), body, exit, sp);
	set_cur(L, body);
	struct val ev;
	if (it->kind == N_RANGE) {
		ev = vreg(k, et);
		ev.loose = (uint8_t)loose;
		ev.lo = klo;
		ev.hi = khi;
		pat(L, x->a, ev, loose ? t_usize : et, IR_NONE);
	} else {
		uint32_t ea = elem_addr(L, elem_addr_base.reg, vreg(k, t_usize), sp);
		ev = vmem(ea, at->a);
		if (x->d)   /* for i, x in xs: the index, a copy the step leaves alone */
			pat(L, x->d, vreg(op1(L, IR_COPY, t_usize, vreg(k, t_usize), sp), t_usize),
			    t_usize, IR_NONE);
		pat(L, x->a, ev, at->a, IR_NONE);
	}
	struct loop lp = {L->fr->loop, exit, step, {0, 0, NULL}, L->ndsm};
	L->fr->loop = &lp;
	block(L, x->c, NULL);
	L->fr->loop = lp.up;
	br(L, step, sp);
	set_cur(L, step);
	struct ir_opnd o[2] = {OR(k), OI(1)};
	struct ir_insn in = mk(IR_ADD, sp);
	in.dst = k;
	in.a = o;
	in.n = 2;
	emit(L, &in);
	br(L, head, sp);
	set_cur(L, exit);
}

static struct val match_expr(struct lower *L, struct node *x, struct dest *d)
{
	span sp = x->sp;
	struct type *t = nty(L, x), *st = nty(L, x->a);
	struct val v = ex(L, x->a, NULL);
	if (v.kind == V_MEM && ir_is_scalar(norm(v.ty)))
		v = coerce(L, v, v.ty, sp);
	struct dest dd = need_dest(L, t, d, sp);
	uint32_t join = new_block(L);
	uint32_t next = new_block(L);
	br(L, next, sp);
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *arm = x->list[i];
		set_cur(L, next);
		int last = i + 1 == x->n;
		next = new_block(L);
		pat(L, arm->a, v, st, last && !arm->b ? IR_NONE : next);
		if (arm->b) {
			uint32_t body = new_block(L);
			cbr(L, rv(L, arm->b, t_bool), body, next, arm->b->sp);
			set_cur(L, body);
		}
		block(L, arm->c, dd.kind ? &dd : NULL);
		br(L, join, sp);
	}
	set_cur(L, next);
	trap(L, IRT_UNREACHABLE, sp);
	set_cur(L, join);
	return dest_val(&dd);
}

static struct val select_expr(struct lower *L, struct node *x, struct dest *d)
{
	span sp = x->sp;
	struct type *t = nty(L, x);
	if (x->n > IR_MAX_ARGS)
		unsupported(L, sp, "a select with more than %d arms", IR_MAX_ARGS);
	struct ir_opnd fs[IR_MAX_ARGS];
	uint32_t blocks[IR_MAX_ARGS];
	for (uint32_t i = 0; i < x->n; i++) {
		struct val f = rv(L, x->list[i]->b, NULL);
		if (f.kind != V_REG)
			unsupported(L, x->list[i]->b->sp, "this select arm");
		fs[i] = opnd(f);
	}
	struct dest dd = need_dest(L, t, d, sp);
	for (uint32_t i = 0; i < x->n; i++)
		blocks[i] = new_block(L);
	uint32_t join = new_block(L);
	struct ir_insn in = mk(IR_SELECT, sp);
	in.a = fs;
	in.n = x->n;
	in.succ = blocks;
	in.nsucc = x->n;
	emit(L, &in);
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *arm = x->list[i];
		set_cur(L, blocks[i]);
		struct type *ft = rty(L, fs[i].reg), *rt = ft->a;
		struct dest rd = need_dest(L, rt, NULL, arm->sp);
		struct ir_insn tk = mk(IR_AWAIT_TAKE, arm->sp);
		tk.a = &fs[i];
		tk.n = 1;
		if (rd.kind == D_REG)
			tk.dst = rd.reg;
		else if (rd.kind == D_MEM)
			tk.sret = rd.reg;
		emit(L, &tk);
		for (uint32_t j = 0; j < x->n; j++) {
			if (j == i || rty(L, fs[j].reg)->kind != TY_FUTURE)
				continue;
			struct ir_insn c = mk(IR_CANCEL, arm->sp);
			c.a = &fs[j];
			c.n = 1;
			emit(L, &c);
		}
		if (arm->a && rd.kind)
			pat(L, arm->a, dest_val(&rd), rt, IR_NONE);
		block(L, arm->c, dd.kind ? &dd : NULL);
		br(L, join, sp);
	}
	set_cur(L, join);
	return dest_val(&dd);
}

/* let (a, (b, c)) = (x, (y, z)): element by element, so a literal
 * element binds a constant each use widens, as `let a = 1` does. Returns
 * whether p and init were tuples of one length. Recursion follows the
 * pattern's depth, bounded by MAX_DEPTH in the parser. */
static int tuple_parts(struct lower *L, struct node *p, struct node *init, span sp)
{
	init = unparen(init);
	if (p->kind != N_TUPLE || !init || init->kind != N_TUPLE || init->n != p->n)
		return 0;
	for (uint32_t i = 0; i < p->n; i++) {
		struct node *e = p->list[i];
		if (e->kind == N_REST)
			unsupported(L, e->sp, "'..' in this pattern");
		if (tuple_parts(L, e, init->list[i], sp))
			continue;
		struct val v = ex(L, init->list[i], NULL);
		if (v.kind == V_MEM && ir_is_scalar(norm(v.ty)))
			v = coerce(L, v, v.ty, sp);
		pat(L, e, v, nty(L, init->list[i]), IR_NONE);
	}
	return 1;
}

static void binding_stmt(struct lower *L, struct node *x)
{
	if (x->op == TOK_KW_CONST)
		return;  /* its value is on its decl */
	if (x->op == TOK_KW_STATIC) {
		if (x->a->decl)
			static_of(L, real(x->a->decl));
		return;
	}
	struct node *p = x->a;
	span sp = x->sp;
	if (tuple_parts(L, p, x->c, sp))
		return;
	struct node *init = unparen(x->c);
	if (p->kind == N_IDENT && p->name == L->underscore && init && nty(L, init)->kind == TY_FN)
		return;  /* let _ = f: nothing to compute */
	if (is_binding_ident(p)) {
		struct decl *d = real(p->decl);
		if (growing(d->ty)) {  /* a growing array (docs/stacks.md §7) */
			const struct ds_value *dv = ds_value_of(L->p, d);
			if (!dv)
				unsupported(L, sp, "a growing array in a function no entry point reaches "
					    "(docs/concept.md)");
			struct type *view = T(L, d->ty);
			struct binding *b = bind(L, L->fr, d, B_MEM);
			b->ty = view;
			if (dv->kind == DSV_RET) {  /* the caller's array, built in place */
				b->reg = 0;
				int last = (ds_pushed(L->p, L->f->fn) >> DS_RET & 1) && L->f->ndskey;
				b->ds = last ? (int)(L->f->dskey[L->f->ndskey - 1] & 0xFF) : -1;
				b->dsmax = last ? L->f->dskey[L->f->ndskey - 1] >> 8 : 0;
				ds_init(L, 0, b->ds, b->dsmax, x->c, d, sp);
				return;
			}
			b->ds = dv->stack;
			b->dsmax = dv->max_check ? dv->max : 0;
			b->reg = ds_alloc(L, dv->stack, view, sp);
			struct node *c = unparen(x->c);
			if (c && c->kind == N_CALL) {
				int save = L->dsret;
				uint32_t savem = L->dsretmax;
				L->dsret = b->ds;
				L->dsretmax = b->dsmax;
				struct dest dd = {D_MEM, b->reg, view};
				ex(L, c, &dd);
				L->dsret = save;
				L->dsretmax = savem;
				return;
			}
			ds_init(L, b->reg, b->ds, b->dsmax, c, d, sp);
			return;
		}
		struct type *t = T(L, d->ty);
		if (t->kind == TY_ARRAY && t->sub == ARR_FROZEN && init &&
		    (init->kind == N_ARRAY || init->kind == N_STRING || init->kind == N_BYTES)) {
			uint32_t n = init->n;
			if (init->kind != N_ARRAY) {
				uint8_t buf[1];
				n = lex_unescape(init->sp, buf, 0);
			}
			t = t_array(t->a, ARR_FIXED, n, NULL);
		}
		if (t->kind == TY_FN) {
			if (!x->c)
				unsupported(L, sp, "a function value without a value");
			bind_fn_arg(L, L->fr, d, x->c);
			return;
		}
		if (!x->c || x->c->kind == N_UNDEFINED) {
			struct binding *b = new_local(L, d, t, sp);
			if (b->kind == B_REG)  /* defined, so every path defines it */
				copy_to(L, b->reg, vimm(0, b->ty), sp);
			return;
		}
		if (t->kind == TY_INTLIT || space_generic(t)) {
			bind_val(L, d, rv(L, x->c, t->kind == TY_INTLIT ? NULL : t), t, sp);
			return;
		}
		struct binding *b = new_local(L, d, t, sp);
		struct dest dd = {b->kind == B_REG ? D_REG : D_MEM, b->reg, b->ty};
		ex(L, x->c, &dd);
		return;
	}
	struct type *t = x->b ? T(L, x->b->ty) : nty(L, x->c);
	struct val v = ex(L, x->c, NULL);
	if (v.kind == V_MEM && ir_is_scalar(norm(v.ty)))
		v = coerce(L, v, v.ty, sp);
	pat(L, p, v, t, IR_NONE);
}

/* Does x mention local d (so writing d in place while x runs is unsafe)? */
static int mentions(struct node *x, struct decl *d)
{
	if (!x)
		return 0;
	if ((x->kind == N_IDENT || x->kind == N_MEMBER) && real(x->decl) == d)
		return 1;
	if (mentions(x->a, d) || mentions(x->b, d) || mentions(x->c, d) || mentions(x->d, d))
		return 1;
	for (uint32_t i = 0; i < x->n; i++)
		if (mentions(x->list[i], d))
			return 1;
	return 0;
}

static struct decl *root_decl(struct node *x)
{
	x = unparen(x);
	while (x && (x->kind == N_MEMBER || x->kind == N_INDEX) && !x->decl)
		x = unparen(x->a);
	return x && (x->kind == N_IDENT || x->kind == N_MEMBER) ? real(x->decl) : NULL;
}

static int compound_op(int op)
{
	switch (op) {
	case TOK_PLUS_EQ: return TOK_PLUS;
	case TOK_MINUS_EQ: return TOK_MINUS;
	case TOK_STAR_EQ: return TOK_STAR;
	case TOK_SLASH_EQ: return TOK_SLASH;
	case TOK_PERCENT_EQ: return TOK_PERCENT;
	case TOK_AMP_EQ: return TOK_AMP;
	case TOK_PIPE_EQ: return TOK_PIPE;
	case TOK_CARET_EQ: return TOK_CARET;
	case TOK_SHL_EQ: return TOK_SHL;
	case TOK_SHR_EQ: return TOK_SHR;
	case TOK_PLUS_WRAP_EQ: return TOK_PLUS_WRAP;
	case TOK_MINUS_WRAP_EQ: return TOK_MINUS_WRAP;
	case TOK_STAR_WRAP_EQ: return TOK_STAR_WRAP;
	default: return 0;
	}
}

/* --check-roots (docs/host.md §13.3): the extent of root r at this point,
 * as two usize registers, [lo, hi); 0 when the function cannot say. An
 * interior root that is a capped or growing array is its elements below
 * the length, a whole growing array its header and those elements; an
 * interior root that is no array (a map's handle) none; any other root
 * its whole object. */
static int root_extent(struct lower *L, const struct root_ref *r, struct ir_opnd *lo,
		       struct ir_opnd *hi, span sp)
{
	uint32_t base;
	struct type *t;
	int grows = 0;
	if (r->kind == RSR_STATIC) {
		if (r->decl->kind != DK_STATIC)
			return 0;
		struct ir_static *s = static_of(L, r->decl);
		if (s->space != IRS_RAM)
			return 0;
		base = global(L, s, sp);
		t = s->ty;
	} else {
		struct binding *b = lookup(L, r->decl);
		if (!b || b->kind != B_MEM || !b->ty)
			return 0;
		base = b->reg;
		t = b->ty;
		grows = growing(r->decl->ty);
	}
	struct type *rt = rty(L, base);
	if (!rt || rt->kind != TY_REF || !rt->a)
		return 0;
	t = rt->a;
	if (type_layout(t) != 0 || !t->size)
		return 0;
	/* an interior root that is no array: memory the object owns elsewhere,
	 * as an Mmap owns its map (hal.host.view, docs/os.md §9), which its
	 * own bytes do not bound */
	if (r->interior && t->kind != TY_ARRAY)
		return 0;
	uint32_t a, e;
	if ((r->interior || grows) && t->kind == TY_ARRAY && t->sub == ARR_CAP) {
		/* its elements below the length (a growing array's header too,
		 * when the reference is to the whole array: it never moves) */
		a = r->interior ? elem_addr(L, base, vimm(0, t_usize), sp) : base;
		e = elem_addr(L, base, len_of(L, base, sp), sp);
	} else {
		a = base;
		e = IR_NONE;
	}
	uint32_t ai = op1(L, IR_CAST, t_usize, vreg(a, NULL), sp);
	uint32_t ei = e != IR_NONE ? op1(L, IR_CAST, t_usize, vreg(e, NULL), sp)
		: op2(L, IR_ADD, t_usize, vreg(ai, t_usize), vimm(t->size, t_usize), sp);
	*lo = OR(ai);
	*hi = OR(ei);
	return 1;
}

/* --check-roots (docs/host.md §13.3): before the store of assignment x,
 * of a t at address a, the check of a against the current extents of the
 * roots root inference found for x's place: intrinsic root_check(a, size,
 * lo, hi, …) "roots". With a root whose extent this function does not
 * know, no bounds: the backend's check of what is live remains. */
static void root_check(struct lower *L, struct node *x, uint32_t a, struct type *t, span sp)
{
	if (!L->p->check_roots || !L->p->host_mf || ended(L))
		return;
	const struct root_site *rs = roots_site(L->p, x);
	if (!rs || !t || type_layout(t) != 0)
		return;
	struct ir_opnd o[2 + 2 * ROOTS_SITE_MAX];
	uint32_t n = 2;
	o[0] = OR(op1(L, IR_CAST, t_usize, vreg(a, NULL), sp));
	o[1] = OI(t->size ? t->size : 1);
	for (uint32_t k = 0; !rs->other && k < rs->n; k++) {
		if (!root_extent(L, &rs->r[k], &o[n], &o[n + 1], sp)) {
			n = 2;
			break;
		}
		n += 2;
	}
	if (rs->other)
		n = 2;
	intrinsic(L, IRI_ROOT_CHECK, rs->names, NULL, o, n, IR_NONE, sp);
}

static void assign(struct lower *L, struct node *x)
{
	/* `_ = v`: v for what it does, its value dropped (docs/async.md §10.1). */
	if (x->op == TOK_EQ && x->a->kind == N_IDENT && x->a->name && !strcmp(x->a->name, "_")) {
		ex(L, x->b, NULL);
		return;
	}
	span sp = x->sp;
	struct type *ta = nty(L, x->a), *tb = nty(L, x->b);
	int op = compound_op(x->op);
	struct place P;
	pl(L, x->a, &P);
	if (P.kind == PL_MEM && is_link(P.ty) && !op) {  /* n.next = Some(&a[2]) */
		link_store(L, P.reg, P.ty, x->b, sp);
		return;
	}
	if (op) {
		struct type *t = norm(strip_refs(ta));
		struct val cur = scalar(L, pl_read(L, &P, sp), P.ty ? P.ty : t, sp);
		if (P.kind == PL_VAR || P.kind == PL_MEM)
			t = norm(strip_refs(P.ty));
		struct val r;
		if (t->kind == TY_SIMD) {   /* acc +%= v (docs/simd.md §4.4) */
			int sop = simd_binop(op);
			struct ir_opnd o[2] = {opnd(cur), OI(0)};
			o[1] = sop == SIMD_SHL || sop == SIMD_SHR ? simd_count(L, x->b, t)
				: simd_operand(L, x->b, t);
			r = vreg(simd_l(L, sop, t, o, 2, sp), t);
		} else {
			struct val b = rv(L, x->b, (op == TOK_SHL || op == TOK_SHR) ? NULL : t);
			if ((op == TOK_SHL || op == TOK_SHR) && b.kind == V_IMM)
				b.ty = t;
			r = arith(L, op, t, cur, b, sp);
		}
		if (is_ref(P.ty) && P.kind != PL_IO) {  /* through the reference */
			struct type *tg;
			uint32_t a = addr_of(L, pl_read(L, &P, sp), &tg, sp);
			root_check(L, x, a, tg, sp);
			store(L, a, r, sp);
			return;
		}
		if (P.kind == PL_MEM)
			root_check(L, x, P.reg, norm(P.ty), sp);
		pl_write(L, &P, r, sp);
		return;
	}
	if (assigns_through(ta, tb) && tb->kind == TY_REF) {   /* a &U into a &mut &U */
		struct val r = coerce(L, pl_read(L, &P, sp), P.ty ? P.ty : ta, sp);
		struct type *tg = rty(L, r.reg)->a;
		struct val v = rv(L, x->b, tg);
		root_check(L, x, r.reg, tg, sp);
		store(L, r.reg, v, sp);
		return;
	}
	if (assigns_through(ta, tb)) {
		struct type *tg;
		uint32_t a = addr_of(L, pl_read(L, &P, sp), &tg, sp);
		root_check(L, x, a, tg, sp);
		into(L, x->b, a, tg);
		return;
	}
	if (P.kind == PL_MEM && !ir_is_scalar(norm(P.ty))) {
		struct decl *rd = root_decl(x->a);
		if (rd && mentions(x->b, rd)) {  /* the value reads what it overwrites */
			uint32_t t = temp(L, P.ty, NULL, sp);
			into(L, x->b, t, P.ty);
			root_check(L, x, P.reg, P.ty, sp);
			mcopy(L, P.reg, t, P.ty, sp);
			return;
		}
		root_check(L, x, P.reg, P.ty, sp);
		into(L, x->b, P.reg, P.ty);
		return;
	}
	if (P.kind == PL_VAR) {
		struct dest dd = {D_REG, P.reg, P.ty};
		ex(L, x->b, &dd);
		return;
	}
	struct val v = rv(L, x->b, norm(P.ty ? P.ty : ta));
	if (P.kind == PL_MEM)
		root_check(L, x, P.reg, norm(P.ty ? P.ty : ta), sp);
	pl_write(L, &P, v, sp);
}

/* A function body: its value is the result. */
static void lower_body(struct lower *L, struct node *body)
{
	struct frame *F = L->fr;
	struct val v;
	if (F->rkind == R_MEM || (F->inl && F->rkind == R_REG)) {
		v = block(L, body, &F->rd);
		if (!ended(L))
			leave(L, body->sp);
		return;
	}
	v = block(L, body, NULL);
	if (ended(L))
		return;
	if (F->rkind == R_REG && v.kind != V_NONE)
		ret_val(L, v, body->sp);
	else
		leave(L, body->sp);
}

static void synth_from_bytes(struct lower *L, struct ir_func *g);

/* A #[dispatch] function (docs/simd.md §8): a body per feature of the
 * target's arch in the attribute, each an IR function of g's signature
 * compiled with that feature, and g itself the dispatcher: the body's
 * address from @g.fn, resolved from the CPU's features at its first call,
 * then call_ptr. */
static void synth_dispatcher(struct lower *L, struct ir_func *g)
{
	struct ir_program *ir = L->ir;
	struct node *a = attr(g->fn, ATTR_DISPATCH);
	span sp = g->sp;
	int arch = simd_target_arch(L->p);
	struct ir_func *body[SIMD_MAX_FEATURES];
	int bit[SIMD_MAX_FEATURES];
	uint32_t nb = 0;
	for (uint32_t i = 0; a && i < a->n && nb < SIMD_MAX_FEATURES; i++) {
		int b;
		struct node *f = a->list[i];
		if (f->kind != N_IDENT || simd_feature(f->name, &b) != arch)
			continue;
		struct ir_func *h = ir_func_new(ir, aprintf(L, "%s[%s]", g->name, f->name));
		h->decl = g->decl;
		h->fn = g->fn;
		h->sp = g->sp;
		h->targs = g->targs;
		h->ntargs = g->ntargs;
		h->spaces = g->spaces;
		h->nspaces = g->nspaces;
		h->dskey = g->dskey;
		h->ndskey = g->ndskey;
		h->ret = g->ret;
		h->sret = g->sret;
		h->flags = IRF_DISPATCH | (g->flags & IRF_CHECKFREE);
		h->feats = b ? 1u << b : 0;
		h->byval = arena_alloc(&ir->a, g->nparams + 1);
		memcpy(h->byval, g->byval, g->nparams);
		for (uint32_t k = 0; k < g->nparams; k++)
			ir_reg_new(ir, h, g->regs[k].ty, g->regs[k].name);
		h->nparams = g->nparams;
		body[nb] = h;
		bit[nb++] = b;
	}
	if (!nb) {
		unsupported(L, sp, "a #[dispatch] function with no body for the target");
		return;
	}
	struct ir_static *ptr = ir_static_new(ir, aprintf(L, "%s.fn", g->name), t_usize, IRS_RAM);
	ptr->var = 1;
	uint32_t go = new_block(L), resolve = new_block(L);
	uint32_t p0 = load(L, global(L, ptr, sp), sp);
	cbr(L, vreg(op2(L, IR_EQ, t_bool, vreg(p0, t_usize), vimm(0, t_usize), sp), t_bool), resolve,
	    go, sp);
	set_cur(L, resolve);
	struct type *u64 = t_uint_bits(64);
	uint32_t m = intrinsic(L, IRI_CPU, NULL, u64, NULL, 0, IR_NONE, sp);
	for (uint32_t i = 0; i < nb; i++) {
		uint32_t next = i + 1 < nb ? new_block(L) : IR_NONE;
		if (next != IR_NONE) {
			uint32_t set = new_block(L);
			uint32_t h = op2(L, IR_AND, u64, vreg(m, u64), vimm(1ll << bit[i], u64), sp);
			cbr(L, vreg(op2(L, IR_NE, t_bool, vreg(h, u64), vimm(0, u64), sp), t_bool), set, next,
			    sp);
			set_cur(L, set);
		}
		struct ir_insn fa = mk(IR_FNADDR, sp);
		fa.dst = new_reg(L, c_fn_ptr(), NULL);
		fa.callee = body[i];
		emit(L, &fa);
		uint32_t w = op1(L, IR_CAST, t_usize, vreg(fa.dst, c_fn_ptr()), sp);
		store(L, global(L, ptr, sp), vreg(w, t_usize), sp);
		br(L, go, sp);
		if (next != IR_NONE)
			set_cur(L, next);
	}
	set_cur(L, go);
	uint32_t q = load(L, global(L, ptr, sp), sp);
	struct ir_opnd o[IR_MAX_ARGS + 1];
	uint32_t n = 0, first = g->sret ? 1 : 0;
	o[n++] = OR(q);
	for (uint32_t k = first; k < g->nparams; k++)
		o[n++] = OR(k);
	struct ir_insn cp = mk(IR_INTRINSIC, sp);
	cp.aux = IRI_CALL_PTR;
	cp.callee = body[nb - 1];
	cp.a = o;
	cp.n = n;
	int scalar = ir_is_scalar(g->ret);
	if (g->sret)
		cp.sret = 0;
	else if (scalar)
		cp.dst = new_reg(L, g->ret, NULL);
	emit(L, &cp);
	struct ir_insn r = mk(IR_RET, sp);
	struct ir_opnd ro = OR(cp.dst);
	if (scalar && !g->sret) {
		r.a = &ro;
		r.n = 1;
	}
	emit(L, &r);
}

static void lower_func(struct lower *L, struct ir_func *g)
{
	struct frame root;
	memset(&root, 0, sizeof root);
	struct node *fn = g->fn;
	L->f = g;
	L->fr = &root;
	root.fn = fn;
	root.mod = g->decl->mod;
	root.gens = fn->a;
	root.targs = g->targs;
	root.ntargs = g->ntargs;
	root.ret = g->ret;
	L->naddr = 0;
	if (setjmp(L->fail)) {
		g->flags |= IRF_FAILED;
		g->nblocks = 0;
		L->fr = NULL;
		return;
	}
	L->cur = new_block(L);
	if (g->flags & IRF_ISR) {
		struct ir_insn in = mk(IR_ISR_ENTER, g->sp);
		emit(L, &in);
	}
	scan_addressed(L, fn->c);
	if (g->sret && member_of(L, g->decl)) {
		/* Its own T, as Ok: an aggregate built in place in the payload,
		 * a scalar stored there when it returns; every plain return
		 * sets the tag Ok, an unwind Err (§2, "return … from"). */
		root.hidden = 1;
		root.ret = g->ret->a;
		if (ir_is_scalar(root.ret)) {
			root.rkind = R_REG;
		} else if (root.ret->kind != TY_UNIT) {
			root.rkind = R_MEM;
			root.rd.kind = D_MEM;
			root.rd.reg = payload_addr(L, 0, 0, 0, g->sp);
			root.rd.ty = root.ret;
		}
	} else if (g->sret) {
		root.rkind = R_MEM;
		root.rd.kind = D_MEM;
		root.rd.reg = 0;
		root.rd.ty = g->ret;
	} else if (ir_is_scalar(g->ret)) {
		root.rkind = R_REG;
	}
	for (uint32_t i = 0, k = g->sret ? 1 : 0; i < fn->n; i++, k++) {
		struct decl *d = fn->list[i]->decl;
		if (!d)
			continue;
		struct type *pt = g->regs[k].ty;
		if (g->byval[k]) {
			struct binding *b = bind(L, &root, d, B_MEM);
			b->reg = k;
			b->ty = pt->a;
		} else if (addressed(L, d)) {
			struct binding *b = bind(L, &root, d, B_MEM);
			b->ty = pt;
			b->reg = temp(L, pt, d->name, fn->list[i]->sp);
			store(L, b->reg, vreg(k, pt), fn->list[i]->sp);
		} else {
			struct binding *b = bind(L, &root, d, B_REG);
			b->reg = k;
			b->ty = pt;
		}
	}
	/* the stacks of the arrays its pushes reach, from the instance */
	uint64_t pushed = ds_pushed(L->p, fn);
	uint32_t ki = 0, pbase = 0;
	for (uint32_t i = 0; i < fn->n; i++) {
		struct decl *pd = fn->list[i]->decl;
		uint32_t cnt = pd ? ds_gref_count(pd->ty) : 0;
		struct binding *b = pd ? lookup(L, pd) : NULL;
		for (uint32_t ps = 0; ps < cnt && pbase + ps < DS_RET; ps++) {
			if (!(pushed >> (pbase + ps) & 1))
				continue;
			if (b && ki < g->ndskey)
				bind_set_ds(L, b, ps, (int)(g->dskey[ki] & 0xFF), g->dskey[ki] >> 8, cnt);
			ki++;
		}
		pbase += cnt;
	}
	L->ndsm = 0;
	if (ir_is_from_bytes(g->decl))
		synth_from_bytes(L, g);
	else if (attr(fn, ATTR_DISPATCH) && !(g->flags & IRF_DISPATCH) &&
		 simd_target_arch(L->p) != SIMD_ARCH_WASM32)
		synth_dispatcher(L, g);
	else
		lower_body(L, fn->c);
	ir_prune(L->ir, g);
	g->flags |= IRF_LOWERED;
	L->fr = NULL;
}

/* ---- 10b. from_bytes<T>: the verifier, made per type (docs/bytes.md §2) --- */

enum { FB_SHORT, FB_TAG, FB_LENGTH, FB_LINK, FB_NULL, FB_N };
static const char *const fb_names[FB_N] = {"Short", "Tag", "Length", "Link", "Null"};

/* An array the walk is inside: where its element 0 is (a usize), its
 * element type and size, and how many elements are live. */
struct fb_arr {
	struct type *elem;
	struct val base, count;
	uint32_t stride;
	int pool;                  /* a Pool: its links are slot numbers 1 ..= count */
};

struct fb {
	uint32_t ret;               /* the Result's address (sret) */
	struct type *err;           /* bytes.Error */
	uint32_t errb[FB_N];        /* the block that returns Err(k), made on first use */
	struct fb_arr arrs[64];
	uint32_t narrs;
	span sp;
};

static uint32_t fb_fail(struct lower *L, struct fb *F, int k)
{
	if (F->errb[k])
		return F->errb[k];
	uint32_t keep = L->cur, b = new_block(L);
	set_cur(L, b);
	set_tag(L, F->ret, 1, F->sp);
	uint32_t e = payload_addr(L, F->ret, 1, 0, F->sp);
	int v = variant_index(struct_node(F->err), intern_cstr(&L->p->names, fb_names[k]));
	if (v < 0) {
		error_at(F->sp, "bytes.Error has no variant '%s', which from_bytes reports", fb_names[k]);
		stop(L);
	}
	set_tag(L, e, (uint32_t)v, F->sp);
	struct ir_insn in = mk(IR_RET, F->sp);
	emit(L, &in);
	set_cur(L, keep);
	return F->errb[k] = b;
}

/* Fails with k unless c holds; carries on in a new block. */
static void fb_need(struct lower *L, struct fb *F, struct val c, int k)
{
	uint32_t ok = new_block(L);
	cbr(L, c, ok, fb_fail(L, F, k), F->sp);
	set_cur(L, ok);
}

/* Does a value of t need any test? */
static int fb_tests(struct type *t, uint32_t depth)
{
	struct type *ft[256];
	uint32_t offs[256];
	if (!t || depth > 64)
		return 0;
	switch (t->kind) {
	case TY_BOOL: case TY_ENUM: case TY_OPTION: case TY_RESULT:
		return 1;
	case TY_OPAQUE:
		return is_pool(t);
	case TY_REF:
		return t->b != NULL;
	case TY_ARRAY:
		return t->sub == ARR_CAP || fb_tests(t->a, depth + 1);
	case TY_STRUCT: case TY_TUPLE: {
		uint32_t n = type_fields(t, ft, offs, 256);
		for (uint32_t i = 0; i < n; i++)
			if (fb_tests(ft[i], depth + 1))
				return 1;
		return 0;
	}
	default:
		return 0;
	}
}

/* The address p as another type's in its space. */
static uint32_t fb_view(struct lower *L, uint32_t p, struct type *t, span sp)
{
	struct type *pt = rty(L, p);
	return op1(L, IR_CAST, ref_to(L, t, rsp(pt), 0), vreg(p, pt), sp);
}

static void fb_walk(struct lower *L, struct fb *F, uint32_t p, struct type *t, uint32_t depth);

/* The link at p (&<uW> T or ?&<uW> T): null only when opt; else its
 * target lands on an element of the innermost array of T around it. */
/* The pool link at p: null only when opt; else a slot number at most the
 * length of the innermost Pool of T around it. */
static void fb_pool_link(struct lower *L, struct fb *F, uint32_t p, struct type *lt, int opt)
{
	span sp = F->sp;
	struct type *w = lt->b, *us = t_usize;
	uint32_t raw = load(L, fb_view(L, p, w, sp), sp);
	uint32_t check = new_block(L), done = new_block(L);
	struct val nz = vreg(op2(L, IR_NE, t_bool, vreg(raw, w), vimm(0, w), sp), t_bool);
	if (opt) {
		cbr(L, nz, check, done, sp);
		set_cur(L, check);
	} else {
		fb_need(L, F, nz, FB_NULL);
	}
	struct fb_arr *a = NULL;
	for (uint32_t i = F->narrs; i-- > 0;)
		if (F->arrs[i].elem == lt->a && F->arrs[i].pool) {
			a = &F->arrs[i];
			break;
		}
	if (!a)  /* the checker refused it (wire_why) */
		unsupported(L, sp, "a pool link with no Pool of its target around it");
	if (lt->flags & REF_GEN) {
		/* slot 1 ..= count in the low byte, an odd generation in the
		 * high one: a link push made (docs/bytes.md §5.2) */
		struct val v = vreg(op1(L, IR_CAST, lt, vreg(raw, w), sp), lt);
		struct val i = vreg(op2(L, IR_SUB, us, link_slot(L, v, sp), vimm(1, us), sp), us);
		fb_need(L, F, vreg(op2(L, IR_LT, t_bool, i, a->count, sp), t_bool), FB_LINK);
		struct val odd = vreg(op2(L, IR_AND, t_u8, glink_gen(L, v, sp), vimm(1, t_u8), sp), t_u8);
		fb_need(L, F, vreg(op2(L, IR_NE, t_bool, odd, vimm(0, t_u8), sp), t_bool), FB_LINK);
		br(L, done, sp);
		set_cur(L, done);
		return;
	}
	struct val k = vreg(op1(L, IR_CAST, us, vreg(raw, w), sp), us);
	fb_need(L, F, vreg(op2(L, IR_LE, t_bool, k, a->count, sp), t_bool), FB_LINK);
	br(L, done, sp);
	set_cur(L, done);
}

static void fb_link(struct lower *L, struct fb *F, uint32_t p, struct type *lt, int opt)
{
	span sp = F->sp;
	struct type *w = lt->b, *us = t_usize;
	if (lt->flags & REF_POOL) {
		fb_pool_link(L, F, p, lt, opt);
		return;
	}
	uint32_t raw = load(L, fb_view(L, p, w, sp), sp);
	uint32_t check = new_block(L), done = new_block(L);
	struct val nz = vreg(op2(L, IR_NE, t_bool, vreg(raw, w), vimm(0, w), sp), t_bool);
	if (opt) {
		cbr(L, nz, check, done, sp);
		set_cur(L, check);
	} else {
		fb_need(L, F, nz, FB_NULL);
	}
	struct val off;
	if (w->bits < TARGET_USIZE_BITS) {  /* a signed displacement of W bits */
		struct type *sw = ity(L, w->bits == 8 ? "i8" : "i16");
		off = vreg(op1(L, IR_CAST, us, vreg(op1(L, IR_CAST, sw, vreg(raw, w), sp), sw), sp), us);
	} else {
		off = vreg(op1(L, IR_CAST, us, vreg(raw, w), sp), us);
	}
	struct val at = vreg(op1(L, IR_CAST, us, vreg(p, rty(L, p)), sp), us);
	struct val tg = vreg(op2(L, IR_ADD, us, at, off, sp), us);
	struct fb_arr *a = NULL;
	for (uint32_t i = F->narrs; i-- > 0;)
		if (F->arrs[i].elem == lt->a && !F->arrs[i].pool) {
			a = &F->arrs[i];
			break;
		}
	if (!a) {  /* the checker refused it (wire_why) */
		unsupported(L, sp, "a link with no array of its target around it");
	}
	struct val rel = vreg(op2(L, IR_SUB, us, tg, a->base, sp), us);
	struct val span_ = a->count.kind == V_IMM ? vimm(a->count.imm * a->stride, us)
		: a->stride == 1 ? a->count
		: vreg(op2(L, IR_MUL, us, a->count, vimm(a->stride, us), sp), us);
	fb_need(L, F, vreg(op2(L, IR_LT, t_bool, rel, span_, sp), t_bool), FB_LINK);
	if (a->stride > 1) {
		struct val r = vreg(op2(L, IR_REM, us, rel, vimm(a->stride, us), sp), us);
		fb_need(L, F, vreg(op2(L, IR_EQ, t_bool, r, vimm(0, us), sp), t_bool), FB_LINK);
	}
	br(L, done, sp);
	set_cur(L, done);
}

/* The elements of the array at p, count of them, each walked. */
static void fb_elems(struct lower *L, struct fb *F, uint32_t p, struct type *at, struct val count,
		     uint32_t depth, int pool)
{
	span sp = F->sp;
	struct type *e = at->a;
	if (F->narrs >= 64)
		unsupported(L, sp, "arrays nested this deep in from_bytes");
	if (type_layout(e) != 0)
		unsupported(L, sp, "an element without a size");
	uint32_t e0 = elem_addr(L, p, vimm(0, t_usize), sp);
	struct fb_arr *a = &F->arrs[F->narrs++];
	a->elem = e;
	a->stride = e->size;
	a->count = count;
	a->pool = pool;
	a->base = vreg(op1(L, IR_CAST, t_usize, vreg(e0, rty(L, e0)), sp), t_usize);
	if (fb_tests(e, depth + 1)) {
		uint32_t i = new_reg(L, t_usize, NULL);
		copy_to(L, i, vimm(0, t_usize), sp);
		uint32_t head = new_block(L), body = new_block(L), out = new_block(L);
		br(L, head, sp);
		set_cur(L, head);
		cbr(L, vreg(op2(L, IR_LT, t_bool, vreg(i, t_usize), count, sp), t_bool), body, out, sp);
		set_cur(L, body);
		fb_walk(L, F, elem_addr(L, p, vreg(i, t_usize), sp), e, depth + 1);
		copy_to(L, i, vreg(op2(L, IR_ADD, t_usize, vreg(i, t_usize), vimm(1, t_usize), sp),
				    t_usize), sp);
		br(L, head, sp);
		set_cur(L, out);
	}
	F->narrs--;
}

/* A sequential array (docs/enums.md §9): its length within N, then
 * element by element a tag that names a variant, the element (next_variant)
 * ending within the length, and the payload of a variant that needs a
 * test walked; the last element ends at the length. */
static void fb_seq(struct lower *L, struct fb *F, uint32_t p, struct type *t, uint32_t depth)
{
	span sp = F->sp;
	struct type *ev = t->a, *us = t_usize;
	uint32_t h = seq_view(L, p, sp), nv = type_variant_count(ev);
	struct val n = len_of(L, h, sp);
	fb_need(L, F, vreg(op2(L, IR_LE, t_bool, n, vimm(t->len, us), sp), t_bool), FB_LENGTH);
	struct type *et = ref_to(L, ev, rsp(rty(L, h)), 0);
	uint32_t cur = new_reg(L, et, NULL);
	copy_to(L, cur, vreg(seq_at(L, h, vimm(0, us), ev, 0, sp), et), sp);
	struct val end = vreg(op2(L, IR_ADD, us, vreg(op1(L, IR_CAST, us, vreg(cur, et), sp), us), n,
				  sp), us);
	uint32_t head = new_block(L), body = new_block(L), out = new_block(L);
	br(L, head, sp);
	set_cur(L, head);
	struct val at = vreg(op1(L, IR_CAST, us, vreg(cur, et), sp), us);
	cbr(L, vreg(op2(L, IR_LT, t_bool, at, end, sp), t_bool), body, out, sp);
	set_cur(L, body);
	uint32_t tag = get_tag(L, cur, sp);
	struct type *tt = rty(L, tag);
	int dense = 1;
	for (uint32_t k = 0; k < nv; k++)
		dense &= tag_of(ev, k) == (int64_t)k;
	if (dense) {  /* tags 0 .. nv - 1 */
		fb_need(L, F, vreg(op2(L, IR_LT, t_bool, vreg(tag, tt), vimm(nv, tt), sp), t_bool), FB_TAG);
	} else {
		uint32_t known = new_block(L);
		for (uint32_t k = 0; k < nv; k++) {
			uint32_t next = new_block(L);
			cbr(L, vreg(op2(L, IR_EQ, t_bool, vreg(tag, tt), vimm(tag_of(ev, k), tt), sp),
				    t_bool), known, next, sp);
			set_cur(L, next);
		}
		br(L, fb_fail(L, F, FB_TAG), sp);
		set_cur(L, known);
	}
	uint32_t nx = next_variant(L, cur, sp);
	struct val nxu = vreg(op1(L, IR_CAST, us, vreg(nx, et), sp), us);
	fb_need(L, F, vreg(op2(L, IR_LE, t_bool, nxu, end, sp), t_bool), FB_LENGTH);
	for (uint32_t k = 0; k < nv; k++) {
		uint32_t np = struct_node(ev)->list[k]->n, any = 0;
		for (uint32_t j = 0; j < np; j++)
			any |= (uint32_t)fb_tests(payload_type(ev, k, j), depth + 1);
		if (!any)
			continue;
		uint32_t hit = new_block(L), next = new_block(L);
		cbr(L, vreg(op2(L, IR_EQ, t_bool, vreg(tag, tt), vimm(tag_of(ev, k), tt), sp), t_bool),
		    hit, next, sp);
		set_cur(L, hit);
		for (uint32_t j = 0; j < np; j++)
			if (fb_tests(payload_type(ev, k, j), depth + 1))
				fb_walk(L, F, payload_addr(L, cur, k, j, sp), payload_type(ev, k, j), depth + 1);
		br(L, next, sp);
		set_cur(L, next);
	}
	copy_to(L, cur, vreg(nx, et), sp);
	br(L, head, sp);
	set_cur(L, out);
}

static void fb_walk(struct lower *L, struct fb *F, uint32_t p, struct type *t, uint32_t depth)
{
	span sp = F->sp;
	struct type *ft[256];
	uint32_t offs[256];
	if (depth > 64)
		unsupported(L, sp, "a type nested this deep in from_bytes");
	if (!fb_tests(t, depth))
		return;
	switch (t->kind) {
	case TY_BOOL: {  /* 0 or 1 */
		uint32_t b = load(L, fb_view(L, p, t_u8, sp), sp);
		fb_need(L, F, vreg(op2(L, IR_LE, t_bool, vreg(b, t_u8), vimm(1, t_u8), sp), t_bool),
			FB_TAG);
		return;
	}
	case TY_REF:
		fb_link(L, F, p, t, 0);
		return;
	case TY_OPTION:
		if (is_ref(t->a)) {  /* ?&<uW> T: 0 is None */
			fb_link(L, F, p, t->a, 1);
			return;
		}
		/* fall through */
	case TY_RESULT: case TY_ENUM: {
		struct node *e = struct_node(t);
		uint32_t nv = t->kind == TY_ENUM ? (e ? e->n : 0) : 2;
		uint32_t tag = get_tag(L, p, sp);
		struct type *tt = rty(L, tag);
		uint32_t join = new_block(L);
		for (uint32_t k = 0; k < nv; k++) {
			uint32_t np = t->kind == TY_ENUM ? e->list[k]->n
				: t->kind == TY_OPTION ? k : 1;
			uint32_t hit = new_block(L), next = new_block(L);
			cbr(L, vreg(op2(L, IR_EQ, t_bool, vreg(tag, tt), vimm(tag_of(t, k), tt), sp),
				    t_bool), hit, next, sp);
			set_cur(L, hit);
			for (uint32_t j = 0; j < np; j++)
				if (fb_tests(payload_type(t, k, j), depth + 1))
					fb_walk(L, F, payload_addr(L, p, k, j, sp), payload_type(t, k, j),
						depth + 1);
			br(L, join, sp);
			set_cur(L, next);
		}
		br(L, fb_fail(L, F, FB_TAG), sp);
		set_cur(L, join);
		return;
	}
	case TY_STRUCT: case TY_TUPLE: {
		uint32_t n = type_fields(t, ft, offs, 256);
		struct node *s = t->kind == TY_STRUCT ? struct_node(t) : NULL;
		for (uint32_t i = 0, j = 0; i < n; i++) {
			const char *name = NULL;
			while (s && j < s->n && s->list[j]->kind != N_FIELD)
				j++;
			if (s && j < s->n)
				name = s->list[j++]->name;
			if (fb_tests(ft[i], depth + 1))
				fb_walk(L, F, field_addr(L, p, i, name, ft[i], sp), ft[i], depth + 1);
		}
		return;
	}
	case TY_ARRAY:
		if (is_seq(t)) {
			fb_seq(L, F, p, t, depth);
			return;
		}
		if (t->sub == ARR_CAP) {  /* the length within the capacity */
			struct val n = len_of(L, p, sp);
			fb_need(L, F, vreg(op2(L, IR_LE, t_bool, n, vimm(t->len, t_usize), sp), t_bool),
				FB_LENGTH);
			fb_elems(L, F, p, t, n, depth, 0);
		} else {
			fb_elems(L, F, p, t, vimm(t->len, t_usize), depth, 0);
		}
		return;
	case TY_OPAQUE: {  /* a Pool: its length within N, then its slots in use */
		if (!is_pool(t))
			return;
		uint32_t pn = t->list[1]->len;
		struct val n = pool_len(L, p, sp);
		fb_need(L, F, vreg(op2(L, IR_LE, t_bool, n, vimm(pn, t_usize), sp), t_bool),
			FB_LENGTH);
		struct type *arr = t_array(t->list[0], ARR_FIXED, pn, NULL);
		fb_elems(L, F, fb_view(L, p, arr, sp), arr, n, depth, 1);
		return;
	}
	default:
		return;
	}
}

/* The body of bytes.from_bytes<T>(data: &[u8]) -> Result<T, Error>: data
 * holds at least T's bytes, and they verify; then T is copied out. */
static void synth_from_bytes(struct lower *L, struct ir_func *g)
{
	span sp = g->sp;
	struct type *rt = g->ret, *t = g->ntargs == 1 ? g->targs[0] : NULL;
	char buf[160];
	const char *why = t ? wire_why(t, 1, buf, sizeof buf) : "no type";
	if (why || rt->kind != TY_RESULT || !rt->b || rt->b->kind != TY_ENUM || !g->sret ||
	    g->nparams != 2 || type_layout(t) != 0) {
		error_at(sp, "from_bytes cannot verify %s: %s", t ? tys(t) : "this",
			 why ? why : "its signature is not (data: &[u8]) -> Result<T, Error>");
		stop(L);
	}
	struct fb F;
	memset(&F, 0, sizeof F);
	F.ret = 0;
	F.err = rt->b;
	F.sp = sp;
	uint32_t data = 1;
	struct val n = len_of(L, data, sp);
	fb_need(L, &F, vreg(op2(L, IR_GE, t_bool, n, vimm(t->size, t_usize), sp), t_bool), FB_SHORT);
	if (t->size) {
		uint32_t b0 = elem_addr(L, data, vimm(0, t_usize), sp);
		uint32_t p = fb_view(L, b0, t, sp);
		fb_walk(L, &F, p, t, 0);
		mcopy(L, payload_addr(L, F.ret, 0, 0, sp), p, t, sp);
	}
	set_tag(L, F.ret, 0, sp);
	struct ir_insn in = mk(IR_RET, sp);
	emit(L, &in);
}

int ir_is_from_bytes(const struct decl *d)
{
	return d && d->kind == DK_FN && d->node && !d->node->c && d->mod && d->mod->std &&
	       !strcmp(d->name, "from_bytes") && attr(d->node, ATTR_INTRINSIC);
}

/* ---- 10c. next_variant for the backends (docs/enums.md §8) -----------------
 * The backends see next_variant as what it stands for, rewritten here
 * before they run: the element's tag, its size from the enum's size table
 * (the flash static @E..sizes: one entry per tag value up to the largest,
 * a u8, or a u16 when a variant passes 255 bytes), added to the address.
 * When every variant has one size there is no table: the address plus
 * that size. */

static struct lower *lower_new(struct ir_program *ir, struct program *p);

static struct ir_insn sel_insn(struct ir_program *ir, int op, uint32_t dst, struct ir_opnd *a,
			       uint32_t n, span sp)
{
	(void)ir;
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	in.op = (uint16_t)op;
	in.dst = dst;
	in.a = a;
	in.n = n;
	in.sret = IR_NONE;
	in.sp = sp;
	return in;
}

static struct ir_static *size_table(struct lower *L, struct type *ev)
{
	struct ir_program *ir = L->ir;
	for (uint32_t i = 0; i < ir->nstatics; i++)
		if (ir->statics[i]->decl == NULL && ir->statics[i]->space == IRS_FLASH &&
		    ir->statics[i]->ty->kind == TY_ARRAY && ir->statics[i]->init &&
		    ir->statics[i]->init->ty == ev)
			return ir->statics[i];
	struct node *en = struct_node(ev);
	int64_t top = 0;
	uint32_t big = 0;
	for (uint32_t k = 0; k < en->n; k++) {
		if (tag_of(ev, k) > top)
			top = tag_of(ev, k);
		if (type_variant_size(ev, k) > 0xff)
			big = 1;
	}
	struct type *et = big ? ity(L, "u16") : t_u8;
	struct type *t = t_array(et, ARR_FIXED, (uint32_t)top + 1, NULL);
	const char *mod = ev->decl->mod && strcmp(ev->decl->mod->name, "main") ? ev->decl->mod->name
		: NULL;
	struct ir_static *st = ir_static_new(ir, mod ? aprintf(L, "%s.%ssizes", mod, tys(ev))
					     : aprintf(L, "%ssizes", tys(ev)), t, IRS_FLASH);
	struct cval *v = cv_agg(L, CV_ARRAY, t, (uint32_t)top + 1);
	v->ty = ev;  /* finds it again; the backends read the elements */
	for (uint32_t i = 0; i <= (uint32_t)top; i++) {
		v->u.agg.e[i].kind = CV_INT;
		v->u.agg.e[i].ty = et;
		v->u.agg.e[i].u.i = 0;
	}
	for (uint32_t k = 0; k < en->n; k++)
		v->u.agg.e[tag_of(ev, k)].u.i = type_variant_size(ev, k);
	st->init = v;
	return st;
}

static void select_one(struct lower *L, struct ir_func *f, uint32_t b, const struct ir_insn *nv)
{
	struct ir_program *ir = L->ir;
	struct type *pt = f->regs[nv->a[0].reg].ty, *ev = pt->a, *us = t_usize;
	span sp = nv->sp;
	uint32_t n = type_variant_count(ev), same = type_variant_size(ev, 0);
	for (uint32_t k = 1; k < n; k++)
		if (type_variant_size(ev, k) != same)
			same = 0;
	struct ir_opnd o[2];
	struct ir_insn in;
	uint32_t pu = ir_reg_new(ir, f, us, NULL);
	o[0] = nv->a[0];
	in = sel_insn(ir, IR_CAST, pu, o, 1, sp);
	ir_append(ir, f, b, &in);
	struct ir_opnd size = OI(same);
	if (!same) {
		uint32_t tag = ir_reg_new(ir, f, t_u8, NULL), ix = ir_reg_new(ir, f, us, NULL);
		o[0] = nv->a[0];
		in = sel_insn(ir, IR_GET_TAG, tag, o, 1, sp);
		in.space = nv->space;
		ir_append(ir, f, b, &in);
		o[0] = OR(tag);
		in = sel_insn(ir, IR_CAST, ix, o, 1, sp);
		ir_append(ir, f, b, &in);
		struct ir_static *st = size_table(L, ev);
		uint32_t g = ir_reg_new(ir, f, ref_to(L, st->ty, IRS_FLASH, 0), NULL);
		in = sel_insn(ir, IR_GLOBAL, g, NULL, 0, sp);
		in.glob = st;
		ir_append(ir, f, b, &in);
		uint32_t e = ir_reg_new(ir, f, ref_to(L, st->ty->a, IRS_FLASH, 0), NULL);
		o[0] = OR(g);
		o[1] = OR(ix);
		in = sel_insn(ir, IR_ELEM, e, o, 2, sp);
		ir_append(ir, f, b, &in);
		uint32_t sz = ir_reg_new(ir, f, st->ty->a, NULL);
		o[0] = OR(e);
		in = sel_insn(ir, IR_LOAD, sz, o, 1, sp);
		in.space = IRS_FLASH;
		ir_append(ir, f, b, &in);
		uint32_t su = ir_reg_new(ir, f, us, NULL);
		o[0] = OR(sz);
		in = sel_insn(ir, IR_CAST, su, o, 1, sp);
		ir_append(ir, f, b, &in);
		size = OR(su);
	}
	uint32_t q = ir_reg_new(ir, f, us, NULL);
	o[0] = OR(pu);
	o[1] = size;
	in = sel_insn(ir, IR_ADD, q, o, 2, sp);
	ir_append(ir, f, b, &in);
	o[0] = OR(q);
	in = sel_insn(ir, IR_CAST, nv->dst, o, 1, sp);
	ir_append(ir, f, b, &in);
}

void ir_select_variants(struct ir_program *ir)
{
	struct lower *L = ir->L ? ir->L : lower_new(ir, ir->p);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++) {
			struct ir_block *bb = &f->blocks[b];
			uint32_t k = 0;
			while (k < bb->n && bb->ins[k].op != IR_NEXT_VARIANT)
				k++;
			if (k == bb->n)
				continue;
			struct ir_insn *old = bb->ins;
			uint32_t n = bb->n;
			bb->ins = NULL;
			bb->n = bb->cap = 0;
			for (k = 0; k < n; k++) {
				if (old[k].op == IR_NEXT_VARIANT)
					select_one(L, f, b, &old[k]);
				else
					ir_append(ir, f, b, &old[k]);
			}
		}
	}
}

/* ---- 11. the program ----------------------------------------------------- */

static void lower_pending(struct lower *L)
{
	for (uint32_t i = 0; i < L->ir->nfuncs; i++) {
		struct ir_func *g = L->ir->funcs[i];
		if (!(g->flags & (IRF_LOWERED | IRF_FAILED)))
			lower_func(L, g);
	}
}

static struct lower *lower_new(struct ir_program *ir, struct program *p)
{
	struct lower *L = arena_alloc(&ir->a, sizeof *L);
	L->ir = ir;
	L->p = p;
	L->underscore = intern_cstr(&p->names, "_");
	L->dsret = -1;
	for (int s = IRS_RAM; s <= IRS_IO; s++)
		L->sp_names[s] = intern_cstr(&p->names, ir_space_name(s));
	ir->L = L;
	return L;
}

/* Does the function get an IR function of its own (§5)? */
int ir_lowered_alone(const struct node *fn)
{
	struct decl *d = fn->decl;
	return d && d->ty && d->ty->kind == TY_FN && fn->c && !(fn->a && fn->a->n) &&
	       !is_type_fn((struct node *)fn) && !has_fn_param(d->ty) && !has_type_param(d->ty) &&
	       !attr((struct node *)fn, ATTR_COMPTIME);  /* only the interpreter runs it (docs/comptime.md §7) */
}

/* The all-ram spaces of fd's space-generic parameters. */
static uint32_t ram_spaces(struct decl *fd, uint8_t *spaces)
{
	uint32_t ns = 0;
	for (uint32_t j = 0; j < fd->ty->n && ns < IR_MAX_ARGS; j++)
		if (space_generic(fd->ty->list[j]))
			spaces[ns++] = IRS_RAM;
	return ns;
}

/* One static, its failure caught here (so that no variable of the
 * caller lives across the setjmp). */
static void lower_static(struct lower *L, struct decl *d)
{
	if (!setjmp(L->fail))
		static_of(L, d);
}

/* Does fn type t name a float the target has no FPU for (docs/ir.md §8)?
 * The eager lowering leaves such a function to a call that reaches it. */
static int float_less(struct lower *L, const struct type *t)
{
	int f32 = fpu32(L), f64 = fpu64(L);
	if (!t || t->kind != TY_FN)
		return 0;
	for (uint32_t i = 0; i <= t->n; i++) {
		const struct type *a = i < t->n ? t->list[i] : t->a;
		if (a && a->kind == TY_FLOAT && bad_type((struct type *)a, 0, f32, f64))
			return 1;
	}
	return 0;
}

static int has_growing_param(const struct type *t)
{
	if (!t || t->kind != TY_FN)
		return 0;
	for (uint32_t i = 0; i < t->n; i++) {
		if (ds_has_mut_gref(t->list[i]))
			return 1;
	}
	return 0;
}

struct ir_program *ir_lower(struct program *p)
{
	struct ir_program *ir = ir_new(p);
	struct lower *L = lower_new(ir, p);
	/* Statics first, in declaration order. */
	struct frame none;
	memset(&none, 0, sizeof none);
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++) {
			struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind == N_BINDING && x->op == TOK_KW_STATIC && x->decl) {
					L->fr = &none;
					lower_static(L, x->decl);
					L->fr = NULL;
				}
			}
		}
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++) {
			struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind != N_FN || !ir_lowered_alone(x) || float_less(L, x->decl->ty) ||
				    ds_pushed(L->p, x) || has_growing_param(x->decl->ty))
					continue;
				uint8_t spaces[IR_MAX_ARGS];
				uint32_t ns = ram_spaces(x->decl, spaces);
				instance(L, x->decl, NULL, 0, spaces, ns, x->nsp);
			}
		}
	lower_pending(L);
	return ir;
}

struct ir_func *ir_lower_fn(struct ir_program *ir, struct decl *fn, struct type **targs,
			    uint32_t n)
{
	struct lower *L = ir->L ? ir->L : lower_new(ir, ir->p);
	fn = real(fn);
	if (!fn || fn->kind != DK_FN || !fn->node || !fn->ty || has_fn_param(fn->ty))
		return NULL;
	uint8_t spaces[IR_MAX_ARGS];
	uint32_t ns = ram_spaces(fn, spaces);
	struct ir_func *g = instance(L, fn, targs, n, spaces, ns, fn->sp);
	if (g)
		lower_pending(L);
	return g && (g->flags & IRF_LOWERED) ? g : NULL;
}

struct ir_func *ir_lower_closer(struct ir_program *ir, struct decl *fn, struct type *t)
{
	struct lower *L = ir->L ? ir->L : lower_new(ir, ir->p);
	fn = real(fn);
	if (!fn || fn->kind != DK_FN || !fn->node || !fn->node->c || !fn->ty ||
	    fn->ty->kind != TY_FN || fn->ty->n != 1 || has_fn_param(fn->ty) ||
	    is_type_fn(fn->node))
		return NULL;
	const struct node *gens = fn->node->a;
	uint32_t nt = gens ? gens->n : 0;
	struct type *targs[16] = {0};
	if (nt > 16)
		return NULL;
	if (nt)
		unify(fn->ty->list[0], t, gens, targs);
	for (uint32_t i = 0; i < nt; i++)
		if (!targs[i] || has_generic(targs[i]))
			return NULL;
	uint8_t spaces[IR_MAX_ARGS];
	uint32_t ns = ram_spaces(fn, spaces);
	struct ir_func *g = instance(L, fn, targs, nt, spaces, ns, fn->node->nsp);
	if (g && !(g->flags & (IRF_LOWERED | IRF_FAILED)))
		lower_func(L, g);
	return g && (g->flags & IRF_LOWERED) ? g : NULL;
}

struct ir_program *ir_lower_start(struct program *p)
{
	struct ir_program *ir = ir_new(p);
	lower_new(ir, p);
	return ir;
}

struct ir_func *ir_lower_entry(struct ir_program *ir, struct decl *fn)
{
	struct lower *L = ir->L ? ir->L : lower_new(ir, ir->p);
	fn = real(fn);
	if (!fn || fn->kind != DK_FN || !fn->node || !ir_lowered_alone(fn->node))
		return NULL;
	uint8_t spaces[IR_MAX_ARGS];
	uint32_t ns = ram_spaces(fn, spaces);
	return instance(L, fn, NULL, 0, spaces, ns, fn->node->nsp);
}

struct ir_func *ir_lower_like(struct ir_program *ir, struct decl *fn, const struct ir_func *like)
{
	struct lower *L = ir->L ? ir->L : lower_new(ir, ir->p);
	fn = real(fn);
	if (!fn || fn->kind != DK_FN || !fn->node || !ir_lowered_alone(fn->node))
		return NULL;
	uint8_t spaces[IR_MAX_ARGS];
	uint32_t ns = ram_spaces(fn, spaces);
	if (ns != like->nspaces)
		return NULL;
	if (ns)
		memcpy(spaces, like->spaces, ns);
	return instance(L, fn, NULL, 0, spaces, ns, fn->node->nsp);
}

int ir_lower_body(struct ir_program *ir, struct ir_func *g)
{
	struct lower *L = ir->L ? ir->L : lower_new(ir, ir->p);
	if (!(g->flags & (IRF_LOWERED | IRF_FAILED)))
		lower_func(L, g);
	return g->flags & IRF_FAILED ? -1 : 0;
}
