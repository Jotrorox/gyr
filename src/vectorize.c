/* The stage vectorize: counted loops made SIMD code, and the bounds checks
 * of counted loops proven once before the loop. The specification is
 * docs/simd.md §12.
 *
 * Runs after inline and before simd, on a host at opt = "speed" only.
 * Per function, every innermost loop of one header block (a comparison of
 * an induction register with an invariant bound, and the cbr on it) and
 * one body block (ending in the br back) is looked at:
 *
 *   - vectorized (§12.2) when every instruction of the body is one the
 *     stage can do on lanes: loads and stores at an index that is the
 *     induction register plus an invariant (contiguous elements), integer
 *     and float arithmetic, integer casts (widening and narrowing, the
 *     intrinsic simd.convert), and integer sums into a register (a
 *     reduction, its overflow check proven by a bound on the sum); the
 *     vector loop runs over the largest multiple of VF iterations and the
 *     original loop, unchanged, does the rest;
 *   - else versioned (§12.3) when the body has a bounds check of such an
 *     index: a copy of the loop without the checks the guard proves.
 *
 * Either way a guard before the loop evaluates every such index at the
 * first and the last iteration, and goes on to the new loop only when all
 * of the checks pass there, no index wraps between, and no store's
 * elements overlap another access's (§12.1); otherwise the original loop
 * runs, and traps where it would have. */

#include "vectorize.h"
#include "arena.h"
#include "opt.h"
#include "opt_speed.h"
#include "simd.h"
#include "types_impl.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define VEC_MAX_BODY 256      /* instructions of a body the stage looks at */
#define VEC_MAX_DEPTH 32      /* links of an index's chain the guard copies */
#define VEC_MAX_ACCESS 32     /* loads and stores of a vectorized body */
#define VEC_MAX_RED 8         /* reductions of a vectorized body */
#define VEC_PTRS_A64 12       /* the vector loop's pointers on AArch64 (31 registers) */
#define VEC_PTRS_X64 4        /* and on x86-64 (16) */

enum { K_NONE, K_UNI, K_AFF, K_PTR, K_VAR };

struct access {
	uint32_t ptr;          /* the elem register (K_PTR) */
	uint32_t base, idx;    /* its array and index registers */
	uint32_t esz;          /* the element's bytes */
	int store;
};

struct red {
	uint32_t acc;          /* the accumulator */
	uint32_t add;          /* body index of acc = add acc, v */
	uint32_t chk;          /* body index of its check_add, or IR_NONE */
	uint32_t v;            /* the addend */
	uint32_t vacc;         /* the vector accumulator */
};

struct vl {
	struct ir_program *ir;
	struct ir_func *f;
	arena *a;
	uint32_t h, b, x;      /* header, body, exit */
	uint32_t iv;
	struct type *ivt;
	struct ir_opnd bound;
	int le;                /* the condition: E <= bound (else E < bound) */
	int64_t c;             /* E = iv + c */
	int64_t step;
	uint32_t inc;          /* body index of iv = add iv, step */
	uint32_t nr;           /* the function's registers before the loop was rewritten */
	uint32_t *nw;          /* writes of each register in the loop */
	uint32_t *def;         /* body index of a register's one write */
	uint8_t *kind;
	uint8_t *removable;    /* per body index: a check the guard proves */
	struct access acc[VEC_MAX_ACCESS];
	uint32_t nacc;
	struct red red[VEC_MAX_RED];
	uint32_t nred;
	uint32_t nchecks;      /* checks the guard proves */
	const char *why;       /* why the loop is not vectorized */
	int bad;               /* an invariant could not be copied before the vector loop */
	span sp;
	uint32_t cur;          /* the block being written */
	/* the vector loop */
	uint32_t vf;
	uint32_t *vmap;        /* a register's vector register */
	uint32_t *smap;        /* an invariant's splat */
	uint32_t *cmap;        /* clone of a register at the guard (per pass) */
	uint8_t *out;          /* a register read outside the loop's body */
	uint32_t *ren;         /* a body temporary's register in the new loop */
	uint32_t cgen, *cmark;
	int arch;
	uint32_t feats;
};

struct vstats {
	uint32_t loops, vectorized, versioned, checks;
};

/* ---- the IR helpers -------------------------------------------------------- */

static struct ir_opnd R(uint32_t r)
{
	struct ir_opnd o = {IRO_REG, r, 0};
	return o;
}

static struct ir_opnd I(int64_t v)
{
	struct ir_opnd o = {IRO_IMM, 0, v};
	return o;
}

static struct type *rty(const struct vl *L, uint32_t r)
{
	return L->f->regs[r].ty;
}

static uint32_t nreg(struct vl *L, struct type *t)
{
	return ir_reg_new(L->ir, L->f, t, NULL);
}

static struct ir_insn mk(const struct vl *L, int op)
{
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	in.op = (uint16_t)op;
	in.dst = IR_NONE;
	in.sret = IR_NONE;
	in.sp = L->sp;
	return in;
}

static void put(struct vl *L, const struct ir_insn *in)
{
	ir_append(L->ir, L->f, L->cur, in);
}

static uint32_t emit(struct vl *L, int op, struct type *t, const struct ir_opnd *o, uint32_t n)
{
	struct ir_insn in = mk(L, op);
	in.dst = t ? nreg(L, t) : IR_NONE;
	in.a = (struct ir_opnd *)o;
	in.n = n;
	put(L, &in);
	return in.dst;
}

static uint32_t e1(struct vl *L, int op, struct type *t, struct ir_opnd a)
{
	return emit(L, op, t, &a, 1);
}

static uint32_t e2(struct vl *L, int op, struct type *t, struct ir_opnd a, struct ir_opnd b)
{
	struct ir_opnd o[2] = {a, b};
	return emit(L, op, t, o, 2);
}

static void copy_into(struct vl *L, uint32_t dst, struct ir_opnd v)
{
	struct ir_insn in = mk(L, IR_COPY);
	in.dst = dst;
	in.a = &v;
	in.n = 1;
	put(L, &in);
}

static void br(struct vl *L, uint32_t to)
{
	struct ir_insn in = mk(L, IR_BR);
	in.succ = &to;
	in.nsucc = 1;
	put(L, &in);
}

static void cbr(struct vl *L, uint32_t c, uint32_t t, uint32_t f)
{
	struct ir_insn in = mk(L, IR_CBR);
	struct ir_opnd o = R(c);
	uint32_t s[2] = {t, f};
	in.a = &o;
	in.n = 1;
	in.succ = s;
	in.nsucc = 2;
	put(L, &in);
}

/* A new block, the one being written from now on. */
static uint32_t block(struct vl *L)
{
	return L->cur = ir_block_new(L->ir, L->f);
}

/* Goes on in a new block when c holds; to `fail` (the original loop) when
 * it does not. */
static void guard(struct vl *L, uint32_t c, uint32_t fail)
{
	/* a comparison of a value with itself that holds: no test (the span of
	 * an index that is the counter itself against the counter's) */
	struct ir_block *cb = &L->f->blocks[L->cur];
	if (cb->n) {
		const struct ir_insn *x = &cb->ins[cb->n - 1];
		if (x->dst == c && x->n == 2 && (x->op == IR_EQ || x->op == IR_LE || x->op == IR_GE) &&
		    x->a[0].kind == x->a[1].kind &&
		    (x->a[0].kind == IRO_IMM ? x->a[0].imm == x->a[1].imm : x->a[0].reg == x->a[1].reg)) {
			cb->n--;
			return;
		}
		/* two constants that hold (a bound of 32 against 1): no test either */
		if (x->dst == c && x->n == 2 && x->a[0].kind == IRO_IMM && x->a[1].kind == IRO_IMM &&
		    (x->op == IR_LE || x->op == IR_GE || x->op == IR_LT || x->op == IR_GT)) {
			int64_t a = x->a[0].imm, b = x->a[1].imm;
			int s = a >= 0 && b >= 0;   /* the same in either signedness */
			if (s && (x->op == IR_LE ? a <= b : x->op == IR_GE ? a >= b : x->op == IR_LT ? a < b : a > b)) {
				cb->n--;
				return;
			}
		}
	}
	uint32_t from = L->cur, next = ir_block_new(L->ir, L->f);
	L->cur = from;
	cbr(L, c, next, fail);
	L->cur = next;
}

static uint32_t simd_op(struct vl *L, int op, struct type *t, const struct ir_opnd *o, uint32_t n,
			uint32_t dst)
{
	struct ir_insn in = mk(L, IR_INTRINSIC);
	in.aux = IRI_SIMD;
	in.k = (uint32_t)op;
	in.name = simd_op_name(op);
	in.dst = dst != IR_NONE ? dst : t ? nreg(L, t) : IR_NONE;
	in.a = (struct ir_opnd *)o;
	in.n = n;
	put(L, &in);
	return in.dst;
}

static int lane_int(const struct type *t)
{
	return t && t->kind == TY_INT && t->bits >= 8 && t->bits <= 64 && !(t->flags & (INT_ENDIAN | INT_VAR | INT_FIXED)) &&
	       t->bits % 8 == 0;
}

static int is_lane(const struct type *t)
{
	return lane_int(t) || (t && t->kind == TY_FLOAT && (t->bits == 32 || t->bits == 64));
}

static int is_signed(const struct type *t)
{
	return t->kind == TY_INT && (t->flags & INT_SIGNED);
}

/* The type's largest value as the IR's immediate bits. */
static int64_t tmax(const struct type *t)
{
	if (is_signed(t))
		return t->bits == 64 ? INT64_MAX : (int64_t)((UINT64_C(1) << (t->bits - 1)) - 1);
	return t->bits == 64 ? -1 : (int64_t)((UINT64_C(1) << t->bits) - 1);
}

static uint32_t type_bytes(struct type *t)
{
	type_layout(t);
	return t->size;
}

/* The lanes one conversion step from s toward t: t itself when it is one
 * width away, else twice or half s's width (unsigned: a zero extension or
 * a truncation goes on the same; a signed source more than a step away is
 * not converted). NULL when there is none. */
static struct type *step_toward(struct type *s, struct type *t)
{
	if (s->bits * 2 == t->bits || s->bits == t->bits * 2 || s->bits == t->bits)
		return t;
	if (s->bits < t->bits)
		return is_signed(s) ? NULL : t_uint_bits(s->bits * 2);
	return t_uint_bits(s->bits / 2);
}

/* ---- recognising the loop ---------------------------------------------------- */

/* The loop of header h, or 0. */
static int find_loop(struct vl *L, uint32_t h, const uint32_t *npred)
{
	const struct ir_func *f = L->f;
	const struct ir_block *hb = &f->blocks[h];
	if (hb->n < 2 || hb->n > 3)
		return 0;
	const struct ir_insn *t = &hb->ins[hb->n - 1], *c = &hb->ins[hb->n - 2];
	if (t->op != IR_CBR || t->nsucc != 2 || t->a[0].kind != IRO_REG || t->a[0].reg != c->dst)
		return 0;
	uint32_t b = t->succ[0], x = t->succ[1];
	if (b == h || x == h || b >= f->nblocks || npred[b] != 1)
		return 0;
	const struct ir_block *bb = &f->blocks[b];
	if (!bb->n || bb->ins[bb->n - 1].op != IR_BR || bb->ins[bb->n - 1].succ[0] != h ||
	    bb->n > VEC_MAX_BODY)
		return 0;
	if ((c->op != IR_LT && c->op != IR_LE) || c->n != 2 || c->a[0].kind != IRO_REG)
		return 0;
	uint32_t e = c->a[0].reg, iv = e;
	int64_t k = 0;
	if (hb->n == 3) {   /* E = iv + c, an immediate */
		const struct ir_insn *ad = &hb->ins[0];
		if (ad->op != IR_ADD || ad->dst != e || ad->a[0].kind != IRO_REG ||
		    ad->a[1].kind != IRO_IMM || ad->a[1].imm < 0 || ad->a[1].imm > 4096)
			return 0;
		iv = ad->a[0].reg;
		k = ad->a[1].imm;
	} else if (c->op == IR_LE) {
		return 0;
	}
	struct type *ivt = f->regs[iv].ty;
	if (!lane_int(ivt) || is_signed(ivt))
		return 0;
	L->h = h;
	L->b = b;
	L->x = x;
	L->iv = iv;
	L->ivt = ivt;
	L->bound = c->a[1];
	L->le = c->op == IR_LE;
	L->c = k;
	L->sp = t->sp;
	return 1;
}

/* Does the loop run a constant count of at most VEC_UNROLLED_TRIPS times
 * (its bound an immediate, its counter set to one in the one block that
 * enters it)? Then docs/host.md §17's pass_unroll copies it out, which a
 * vector loop (a guard that a count below the lanes fails) or a versioned
 * copy would keep from it. */
#define VEC_UNROLLED_TRIPS 16
#define VEC_SMALL_LANES 8     /* of them, a count still tried in lanes first */

static int64_t small_count(const struct vl *L)
{
	const struct ir_func *f = L->f;
	if (L->bound.kind != IRO_IMM || L->step <= 0)
		return -1;
	uint32_t pre = IR_NONE, nout = 0;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		if (b == L->b || !f->blocks[b].n)
			continue;
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t k = 0; (ir_op_flags(t->op) & IR_TERM) && k < t->nsucc; k++)
			if (t->succ[k] == L->h)
				pre = b, nout++;
	}
	if (nout != 1)
		return -1;
	const struct ir_block *pb = &f->blocks[pre];
	uint32_t k = pb->n;
	while (k-- > 0 && pb->ins[k].dst != L->iv)
		;
	if (k == UINT32_MAX || pb->ins[k].op != IR_COPY || pb->ins[k].n != 1 ||
	    pb->ins[k].a[0].kind != IRO_IMM)
		return -1;
	uint64_t mask = L->ivt->bits >= 64 ? UINT64_MAX : (UINT64_C(1) << L->ivt->bits) - 1;
	uint64_t iv0 = (uint64_t)pb->ins[k].a[0].imm & mask, b = (uint64_t)L->bound.imm & mask;
	uint64_t end = b + (L->le ? 1 : 0);   /* iv + c < end */
	if (end <= (uint64_t)L->c + iv0)
		return 0;   /* no iteration */
	uint64_t trips = (end - (uint64_t)L->c - iv0 + (uint64_t)L->step - 1) / (uint64_t)L->step;
	return trips <= VEC_UNROLLED_TRIPS ? (int64_t)trips : -1;
}

static void count_writes(struct vl *L)
{
	const struct ir_func *f = L->f;
	memset(L->nw, 0, L->nr * sizeof *L->nw);
	uint32_t bl[2] = {L->h, L->b};
	for (int q = 0; q < 2; q++) {
		const struct ir_block *bb = &f->blocks[bl[q]];
		for (uint32_t i = 0; i < bb->n; i++) {
			uint32_t d = bb->ins[i].dst;
			if (d != IR_NONE && d < L->nr) {
				L->nw[d]++;
				if (q == 1)
					L->def[d] = i;
			}
		}
	}
}

/* The kind of operand o read at body index i. */
static int okind(const struct vl *L, const struct ir_opnd *o, uint32_t i)
{
	if (o->kind == IRO_IMM)
		return K_UNI;
	uint32_t r = o->reg;
	if (r == L->iv)
		return i < L->inc ? K_AFF : K_NONE;
	if (!L->nw[r])
		return K_UNI;
	if (L->nw[r] == 1 && L->def[r] < i && L->kind[r] != K_NONE)
		return L->kind[r];
	return K_VAR;   /* carried from the iteration before */
}

/* Is in an operation the guard may run before the loop: pure, cannot trap? */
static int clonable(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_COPY: case IR_ADD: case IR_SUB: case IR_MUL: case IR_AND: case IR_OR: case IR_XOR:
	case IR_SHL: case IR_SHR: case IR_NEG: case IR_NOT: case IR_EQ: case IR_NE: case IR_LT:
	case IR_LE: case IR_GT: case IR_GE: case IR_CAST: case IR_ADDR: case IR_GLOBAL:
	case IR_FIELD: case IR_ELEM: case IR_LEN:
		return 1;
	default:
		return 0;
	}
}

/* The kinds of the body's registers (§12.1); 0, or -1 when the body has an
 * instruction that rules both modes out. */
static int classify(struct vl *L)
{
	struct ir_func *f = L->f;
	struct ir_block *bb = &f->blocks[L->b];
	L->inc = IR_NONE;
	if (L->nw[L->iv] != 1)
		return -1;
	for (uint32_t i = 0; i + 1 < bb->n; i++) {
		const struct ir_insn *in = &bb->ins[i];
		if (in->dst == L->iv) {
			if (in->op != IR_ADD || in->a[0].kind != IRO_REG || in->a[0].reg != L->iv ||
			    in->a[1].kind != IRO_IMM || in->a[1].imm <= 0 || in->a[1].imm > 4096)
				return -1;
			L->inc = i;
			L->step = in->a[1].imm;
		}
	}
	if (L->inc == IR_NONE)
		return -1;
	/* every read of iv in the body before its increment */
	for (uint32_t i = L->inc + 1; i + 1 < bb->n; i++)
		for (uint32_t q = 0; q < bb->ins[i].n; q++)
			if (bb->ins[i].a[q].kind == IRO_REG && bb->ins[i].a[q].reg == L->iv)
				return -1;
	if (L->bound.kind == IRO_REG && L->nw[L->bound.reg])
		return -1;
	memset(L->kind, 0, L->nr);
	for (uint32_t i = 0; i + 1 < bb->n; i++) {
		const struct ir_insn *in = &bb->ins[i];
		switch (in->op) {
		case IR_CALL: case IR_SET_LEN: case IR_MEMCPY: case IR_FILL: case IR_FIELD_RMW:
		case IR_FUTURE: case IR_AWAIT_TAKE: case IR_SPAWN: case IR_CANCEL: case IR_ISR_ENTER:
		case IR_NEXT_VARIANT: case IR_SET_TAG:
			return -1;
		case IR_INTRINSIC:
			if (in->aux != IRI_SIMD)
				return -1;
			break;
		default:
			break;
		}
		if (in->dst == IR_NONE || in->dst == L->iv)
			continue;
		int k = K_VAR, ka = in->n > 0 ? okind(L, &in->a[0], i) : K_UNI;
		int kb = in->n > 1 ? okind(L, &in->a[1], i) : K_UNI;
		int all_uni = 1;
		for (uint32_t q = 0; q < in->n; q++)
			all_uni &= okind(L, &in->a[q], i) == K_UNI;
		if (ka == K_NONE || kb == K_NONE) {
			k = K_NONE;
		} else if (all_uni && clonable(in)) {
			k = K_UNI;
		} else if (in->op == IR_ADD && lane_int(rty(L, in->dst)) &&
			   ((ka == K_AFF && kb == K_UNI) || (ka == K_UNI && kb == K_AFF))) {
			k = K_AFF;
		} else if (in->op == IR_SUB && lane_int(rty(L, in->dst)) && ka == K_AFF && kb == K_UNI) {
			k = K_AFF;
		} else if ((in->op == IR_CAST || in->op == IR_COPY) && ka == K_AFF &&
			   lane_int(rty(L, in->dst))) {
			k = K_AFF;
		} else if (in->op == IR_ELEM && ka == K_UNI && kb == K_AFF) {
			k = K_PTR;
		}
		L->kind[in->dst] = (uint8_t)k;
	}
	return 0;
}

/* Is in a bounds check the guard proves: check_lt/le E, len, E the
 * induction register plus an invariant, len an invariant? */
/* (§12.1) Also an unsigned check_add of such an index and an invariant,
 * and a check_lt, check_le or unsigned check_add of invariants alone,
 * which has the same outcome on every iteration. */
static int affine_check(const struct vl *L, const struct ir_insn *in, uint32_t i)
{
	if (in->n != 2)
		return 0;
	int ka = okind(L, &in->a[0], i), kb = okind(L, &in->a[1], i);
	if (in->op == IR_CHECK_LT || in->op == IR_CHECK_LE)
		return (ka == K_AFF || ka == K_UNI) && kb == K_UNI;
	if (in->op == IR_CHECK_ADD && in->ty && lane_int(in->ty) && !is_signed(in->ty))
		return (ka == K_UNI && kb == K_UNI) || (ka == K_AFF && kb == K_UNI) ||
		       (ka == K_UNI && kb == K_AFF);
	return 0;
}

/* The operand of removable check in that is an index (K_AFF), or -1. */
static int check_index(const struct vl *L, const struct ir_insn *in, uint32_t i)
{
	for (uint32_t q = 0; q < 2; q++)
		if (okind(L, &in->a[q], i) == K_AFF)
			return (int)q;
	return -1;
}

/* ---- the guard ----------------------------------------------------------------- */

/* The value of register r (an invariant, iv plus an invariant, or an
 * element's address at such an index) when iv holds ivv, computed in the
 * block being written from copies of the body's instructions. */
static uint32_t clone_at(struct vl *L, uint32_t r, uint32_t ivv, int depth)
{
	if (r == L->iv)
		return ivv;
	if (!L->nw[r])
		return r;
	if (L->cmark[r] == L->cgen)
		return L->cmap[r];
	if (depth > VEC_MAX_DEPTH)
		return IR_NONE;
	const struct ir_insn *in = &L->f->blocks[L->b].ins[L->def[r]];
	struct ir_opnd o[2];
	if (in->n > 2 || !clonable(in))
		return IR_NONE;
	for (uint32_t q = 0; q < in->n; q++) {
		o[q] = in->a[q];
		if (o[q].kind == IRO_REG) {
			uint32_t c = clone_at(L, o[q].reg, ivv, depth + 1);
			if (c == IR_NONE)
				return IR_NONE;
			o[q] = R(c);
		}
	}
	/* the source instruction may have moved: blocks grew */
	in = &L->f->blocks[L->b].ins[L->def[r]];
	struct ir_insn c = *in;
	c.dst = nreg(L, rty(L, r));
	c.a = o;
	c.sp = L->sp;
	put(L, &c);
	L->cmark[r] = L->cgen;
	L->cmap[r] = c.dst;
	return c.dst;
}

/* o's value when iv holds ivv; *bad set when it cannot be copied. */
static struct ir_opnd clone_opnd(struct vl *L, struct ir_opnd o, uint32_t ivv, int *bad)
{
	if (o.kind == IRO_IMM)
		return o;
	uint32_t c = clone_at(L, o.reg, ivv, 0);
	if (c == IR_NONE) {
		*bad = 1;
		return I(0);
	}
	return R(c);
}

/* A fresh pass of clones: values at another iv. */
static void clone_reset(struct vl *L)
{
	L->cgen++;
}

/* Which registers a block other than the body reads (out), and a fresh
 * register for each temporary of the body: written once there, read only
 * after that write, read nowhere else. The new loop writes its own, so
 * that its temporaries' lives do not span the original loop too (the IR
 * is not SSA: one register in both loops would be one interval). */
static void temporaries(struct vl *L)
{
	struct ir_func *f = L->f;
	memset(L->out, 0, L->nr);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		if (b == L->b)
			continue;
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t q = 0; q < in->n; q++)
				if (in->a[q].kind == IRO_REG && in->a[q].reg < L->nr)
					L->out[in->a[q].reg] = 1;
			if (in->sret != IR_NONE && in->sret < L->nr)
				L->out[in->sret] = 1;
		}
	}
	const struct ir_block *bb = &f->blocks[L->b];
	for (uint32_t r = 0; r < L->nr; r++)
		L->ren[r] = r;
	for (uint32_t i = 0; i + 1 < bb->n; i++) {
		uint32_t d = bb->ins[i].dst;
		if (d == IR_NONE || d >= L->nr || d == L->iv || L->nw[d] != 1 || L->out[d])
			continue;
		int early = 0;   /* read before its write: carried */
		for (uint32_t j = 0; j <= i && !early; j++)
			for (uint32_t q = 0; q < bb->ins[j].n; q++)
				early |= bb->ins[j].a[q].kind == IRO_REG && bb->ins[j].a[q].reg == d;
		if (!early)
			L->ren[d] = nreg(L, rty(L, d));
	}
}

/* in with its registers renamed as the new loop's (temporaries). */
static void renamed(const struct vl *L, struct ir_insn *in, struct ir_opnd *o)
{
	for (uint32_t q = 0; q < in->n && q < IR_MAX_ARGS; q++) {
		o[q] = in->a[q];
		if (o[q].kind == IRO_REG && o[q].reg < L->nr)
			o[q].reg = L->ren[o[q].reg];
	}
	in->a = o;
	if (in->dst != IR_NONE && in->dst < L->nr)
		in->dst = L->ren[in->dst];
	if (in->sret != IR_NONE && in->sret < L->nr)
		in->sret = L->ren[in->sret];
}

/* Is r iv plus or minus invariants through copies, adds and subs in iv's
 * own type alone (no cast)? Then index(ivmax) - index(iv0) is ivmax - iv0
 * in that type's wrapping arithmetic whatever the values: the guard's
 * test of it holds always and is not made (round 3 of task 87: conv2d's
 * nine per row). */
static int same_type_affine(const struct vl *L, uint32_t r, int depth)
{
	if (r == L->iv)
		return 1;
	if (depth > VEC_MAX_DEPTH || r >= L->nr || !L->nw[r] || rty(L, r) != L->ivt)
		return 0;
	const struct ir_insn *in = &L->f->blocks[L->b].ins[L->def[r]];
	if (in->op == IR_COPY && in->n == 1 && in->a[0].kind == IRO_REG)
		return same_type_affine(L, in->a[0].reg, depth + 1);
	if ((in->op != IR_ADD && in->op != IR_SUB) || in->n != 2)
		return 0;
	for (uint32_t q = 0; q < 2; q++) {
		const struct ir_opnd *a = &in->a[q], *b = &in->a[1 - q];
		if (in->op == IR_SUB && q == 1)
			break;   /* invariant - index: the index's coefficient is -1 */
		int binv = b->kind == IRO_IMM || (b->reg < L->nr && !L->nw[b->reg] && rty(L, b->reg) == L->ivt);
		if (a->kind == IRO_REG && binv && same_type_affine(L, a->reg, depth + 1))
			return 1;
	}
	return 0;
}

/* The checks of the guard at iv0 and ivmax (registers of the iv's type,
 * iv0 <= ivmax): every index of a removable check and every access does
 * not wrap between them, every removable check holds at ivmax, and no
 * store's elements overlap another array's accessed elements. Writes the
 * blocks; each failure goes to `fail`. Returns 0, or -1 when an index
 * cannot be copied (nothing usable was written). */
static int guard_checks(struct vl *L, uint32_t iv0, uint32_t ivmax, uint32_t fail)
{
	struct ir_block *bb;
	uint32_t n = L->f->blocks[L->b].n;
	struct type *us = t_usize;
	uint32_t dspan = e2(L, IR_SUB, L->ivt, R(ivmax), R(iv0));
	/* the indices: each removable check's and each access's */
	uint32_t idx[VEC_MAX_BODY + VEC_MAX_ACCESS], nidx = 0;
	uint32_t *cpos = arena_alloc(L->a, n * sizeof *cpos);   /* a check's index in idx */
	for (uint32_t i = 0; i + 1 < n; i++) {
		bb = &L->f->blocks[L->b];
		cpos[i] = IR_NONE;
		int q = L->removable[i] ? check_index(L, &bb->ins[i], i) : -1;
		if (q >= 0 && nidx < VEC_MAX_BODY) {
			cpos[i] = nidx;
			idx[nidx++] = bb->ins[i].a[q].reg;
		}
	}
	for (uint32_t k = 0; k < L->nacc; k++)
		idx[nidx++] = L->acc[k].idx;
	uint32_t *at0 = arena_alloc(L->a, (nidx + 1) * sizeof *at0);
	uint32_t *at1 = arena_alloc(L->a, (nidx + 1) * sizeof *at1);
	clone_reset(L);
	for (uint32_t k = 0; k < nidx; k++)
		if ((at0[k] = clone_at(L, idx[k], iv0, 0)) == IR_NONE)
			return -1;
	clone_reset(L);
	for (uint32_t k = 0; k < nidx; k++)
		if ((at1[k] = clone_at(L, idx[k], ivmax, 0)) == IR_NONE)
			return -1;
	/* no wrap: index(ivmax) - index(iv0) == ivmax - iv0 */
	for (uint32_t k = 0; k < nidx; k++) {
		int dup = 0;
		for (uint32_t j = 0; j < k && !dup; j++)
			dup = idx[j] == idx[k];
		if (dup || same_type_affine(L, idx[k], 0))
			continue;
		struct type *t = rty(L, at1[k]);
		uint32_t d = e2(L, IR_SUB, t, R(at1[k]), R(at0[k]));
		uint32_t s = t == L->ivt ? dspan : e1(L, IR_CAST, t, R(dspan));
		if (t->bits < L->ivt->bits) {   /* a narrower index: the span must fit it */
			uint32_t fits = e2(L, IR_LE, t_bool, R(dspan), I(tmax(t)));
			guard(L, fits, fail);
		}
		guard(L, e2(L, IR_EQ, t_bool, R(d), R(s)), fail);
	}
	/* the checks, at the last iteration */
	clone_reset(L);
	for (uint32_t i = 0; i + 1 < n; i++) {
		bb = &L->f->blocks[L->b];
		if (!L->removable[i])
			continue;
		struct ir_insn ck = bb->ins[i];
		struct ir_opnd o[2];
		int bad = 0;
		for (uint32_t q = 0; q < 2; q++) {
			int is_idx = cpos[i] != IR_NONE && ck.a[q].kind == IRO_REG && ck.a[q].reg == idx[cpos[i]] &&
				     okind(L, &ck.a[q], i) == K_AFF;
			o[q] = is_idx ? R(at1[cpos[i]]) : clone_opnd(L, ck.a[q], ivmax, &bad);
		}
		if (bad)
			return -1;
		if (ck.op == IR_CHECK_ADD) {   /* a + b <= max: a <= max - b */
			int64_t mx = tmax(ck.ty);
			uint32_t room = o[1].kind == IRO_IMM
				? IR_NONE : e2(L, IR_SUB, ck.ty, I(mx), o[1]);
			struct ir_opnd r = room == IR_NONE ? I((int64_t)((uint64_t)mx - (uint64_t)o[1].imm)) : R(room);
			if (o[0].kind == IRO_IMM) {   /* an immediate first: b <= max - a */
				r = I((int64_t)((uint64_t)mx - (uint64_t)o[0].imm));
				o[0] = o[1];
				if (o[0].kind == IRO_IMM)
					continue;   /* two constants: folded long before */
			}
			guard(L, e2(L, IR_LE, t_bool, o[0], r), fail);
			continue;
		}
		guard(L, e2(L, ck.op == IR_CHECK_LT ? IR_LT : IR_LE, t_bool, o[0], o[1]), fail);
	}
	/* stores against other arrays' accesses (in lanes: a versioned loop
	 * keeps its order) */
	for (uint32_t s = 0; s < L->nacc && L->vf; s++) {
		if (!L->acc[s].store)
			continue;
		for (uint32_t o = 0; o < L->nacc; o++) {
			if (o == s || (L->acc[o].store && o < s))
				continue;
			const struct access *A = &L->acc[s], *B = &L->acc[o];
			if (A->base == B->base)
				continue;   /* the same index: checked when the accesses were taken */
			uint32_t ka = (uint32_t)(nidx - L->nacc + s), kb = (uint32_t)(nidx - L->nacc + o);
			struct ir_opnd ea[2], eb[2];
			uint32_t r[4];
			/* the arrays: copies when the body computes them (an invariant there) */
			uint32_t ba = clone_at(L, A->base, iv0, 0), bb2 = clone_at(L, B->base, iv0, 0);
			if (ba == IR_NONE || bb2 == IR_NONE)
				return -1;
			ea[0] = R(ba); ea[1] = R(at0[ka]);
			eb[0] = R(bb2); eb[1] = R(at0[kb]);
			struct type *pa = rty(L, A->ptr), *pb = rty(L, B->ptr);
			r[0] = e1(L, IR_CAST, us, R(emit(L, IR_ELEM, pa, ea, 2)));
			r[1] = e1(L, IR_CAST, us, R(emit(L, IR_ELEM, pb, eb, 2)));
			ea[1] = R(at1[ka]);
			eb[1] = R(at1[kb]);
			r[2] = e2(L, IR_ADD, us, R(e1(L, IR_CAST, us, R(emit(L, IR_ELEM, pa, ea, 2)))),
				  I(A->esz * (L->vf ? 1 : 1)));
			r[3] = e2(L, IR_ADD, us, R(e1(L, IR_CAST, us, R(emit(L, IR_ELEM, pb, eb, 2)))),
				  I(B->esz));
			/* disjoint: A's end <= B's start, or B's end <= A's start */
			uint32_t one = ir_block_new(L->ir, L->f), two = ir_block_new(L->ir, L->f);
			uint32_t ok = ir_block_new(L->ir, L->f);
			cbr(L, e2(L, IR_LE, t_bool, R(r[2]), R(r[1])), ok, one);
			L->cur = one;
			cbr(L, e2(L, IR_LE, t_bool, R(r[3]), R(r[0])), ok, two);
			L->cur = two;
			br(L, fail);
			L->cur = ok;
		}
	}
	return 0;
}

/* ivmax, the largest iv the body runs with when it runs from iv0, in the
 * block being written; each case where no such bound is safe goes to
 * fail (§12.1). */
static uint32_t guard_ivmax(struct vl *L, uint32_t iv0, uint32_t fail)
{
	struct type *t = L->ivt;
	int64_t lt = L->le ? 0 : 1, c = L->c, s = L->step;
	uint64_t mx = (uint64_t)tmax(t) & (t->bits == 64 ? UINT64_MAX : ((UINT64_C(1) << t->bits) - 1));
	struct ir_opnd b = L->bound;
	/* bound >= c + lt: else the body runs only by a wrap of iv + c */
	if (c + lt > 0)
		guard(L, e2(L, IR_GE, t_bool, b, I(c + lt)), fail);
	/* bound <= max - s + lt: no wrap of iv + c up to the first iv past ivmax */
	if (s - lt > 0)
		guard(L, e2(L, IR_LE, t_bool, b, I((int64_t)(mx - (uint64_t)(s - lt)))), fail);
	uint32_t ivmax = c + lt ? e2(L, IR_SUB, t, b, I(c + lt)) : e1(L, IR_COPY, t, b);
	guard(L, e2(L, IR_LE, t_bool, R(iv0), R(ivmax)), fail);
	return ivmax;
}

/* Every edge into h from outside the loop now goes to g. */
static void redirect(struct vl *L, uint32_t g)
{
	struct ir_func *f = L->f;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		if (b == L->b || b == g || !f->blocks[b].n)
			continue;
		struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		if (!(ir_op_flags(t->op) & IR_TERM))
			continue;
		for (uint32_t k = 0; k < t->nsucc; k++)
			if (t->succ[k] == L->h)
				t->succ[k] = g;
	}
}

/* The guard g could not be finished: it goes straight to the original
 * loop (the blocks written after it are left unreached, ir_prune drops
 * them). */
static void abandon(struct vl *L, uint32_t g)
{
	L->f->blocks[g].n = 0;
	L->cur = g;
	br(L, L->h);
}

/* The body's instructions the new loop leaves out (gone[i], or a pure
 * temporary only those or other such read: dead), as a new array. reads,
 * when given, says which instructions' operands count as reads (the
 * vector loop's lane operations read invariants from their splats, made
 * before the loop, not from the body's copies). */
static uint8_t *dead_of(struct vl *L, const uint8_t *gone, const uint8_t *reads)
{
	uint32_t n = L->f->blocks[L->b].n;
	uint8_t *dead = arena_alloc(L->a, n);
	for (uint32_t i = 0; i < n; i++)
		dead[i] = gone[i];
	for (uint32_t i = n - 1; i-- > 0;) {
		const struct ir_insn *in = &L->f->blocks[L->b].ins[i];
		uint32_t d = in->dst;
		if (dead[i] || d == IR_NONE || d >= L->nr || L->ren[d] == d || !clonable(in) ||
		    (reads && !reads[i]))   /* a lane operation stays */
			continue;
		int used = 0;
		for (uint32_t j = i + 1; j < n && !used; j++) {
			if (dead[j] || (reads && !reads[j]))
				continue;
			const struct ir_insn *u = &L->f->blocks[L->b].ins[j];
			for (uint32_t q = 0; q < u->n; q++)
				used |= u->a[q].kind == IRO_REG && u->a[q].reg == d;
		}
		dead[i] = (uint8_t)!used;
	}
	return dead;
}

/* Are registers a and b (read in the body) one value: one register, or
 * each written once in the body by the same pure operation of operands
 * that are one value (the body computes r + x once per access)? */
static int same_value(const struct vl *L, uint32_t a, uint32_t b, int depth)
{
	if (a == b)
		return 1;
	if (depth > 6 || a >= L->nr || b >= L->nr || L->nw[a] != 1 || L->nw[b] != 1 || a == L->iv ||
	    b == L->iv)
		return 0;
	const struct ir_insn *x = &L->f->blocks[L->b].ins[L->def[a]];
	const struct ir_insn *y = &L->f->blocks[L->b].ins[L->def[b]];
	if (x->op != y->op || x->n != y->n || !clonable(x) || x->op == IR_LEN ||
	    L->f->regs[a].ty != L->f->regs[b].ty)
		return 0;
	if (x->op == IR_FIELD && x->k != y->k)
		return 0;
	for (uint32_t q = 0; q < x->n; q++) {
		if (x->a[q].kind != y->a[q].kind)
			return 0;
		if (x->a[q].kind == IRO_IMM ? x->a[q].imm != y->a[q].imm
		    : !same_value(L, x->a[q].reg, y->a[q].reg, depth + 1))
			return 0;
	}
	return 1;
}

/* An index as root + c: through casts to as wide an unsigned integer and
 * add or sub of an immediate, back to an index (iv, or a register the walk
 * does not follow). The guard then checks that the index at iv0 is root's
 * plus c, zero-extended, and that root does not wrap: so in the whole loop
 * (§12.2). 0 when the walk ends elsewhere. */
static int split_index(const struct vl *L, uint32_t idx, uint32_t *root, int64_t *c)
{
	uint32_t r = idx;
	int64_t k = 0;
	for (int depth = 0; depth < 8 && r != L->iv; depth++) {
		if (r >= L->nr || L->nw[r] != 1 || L->kind[r] != K_AFF)
			return 0;
		const struct ir_insn *d = &L->f->blocks[L->b].ins[L->def[r]];
		if (d->op == IR_CAST && d->a[0].kind == IRO_REG && lane_int(rty(L, r)) &&
		    !is_signed(rty(L, r)) && lane_int(rty(L, d->a[0].reg)) &&
		    !is_signed(rty(L, d->a[0].reg)) && rty(L, r)->bits >= rty(L, d->a[0].reg)->bits)
			r = d->a[0].reg;
		else if (d->op == IR_ADD && d->a[1].kind == IRO_IMM && d->a[0].kind == IRO_REG)
			k += d->a[1].imm, r = d->a[0].reg;
		else if (d->op == IR_ADD && d->a[0].kind == IRO_IMM && d->a[1].kind == IRO_REG)
			k += d->a[0].imm, r = d->a[1].reg;
		else if (d->op == IR_SUB && d->a[1].kind == IRO_IMM && d->a[0].kind == IRO_REG)
			k -= d->a[1].imm, r = d->a[0].reg;
		else
			break;
		if (k > (INT64_C(1) << 40) || k < -(INT64_C(1) << 40))
			return 0;
	}
	if (r != L->iv && (r >= L->nr || L->kind[r] != K_AFF))
		return 0;
	*root = r;
	*c = k;
	return 1;
}

/* ---- §12.3: a copy of the loop without the checks the guard proves -------- */

/* A sum's check in a loop to version (§12.3): `check_add acc, v : T`
 * right before `acc = add acc, v` (or sub), acc written in the loop there
 * alone, T signed or of at most 32 bits, v within [vlo, vhi] there by
 * docs/passes.md §5's analysis (built once per loop, on demand), each
 * bound within VEC_MAX_STEP. Its delta per iteration in *dlo, *dhi. */
#define VEC_MAX_STEP (INT64_C(1) << 31)    /* |what a guarded sum adds| per iteration */
#define VEC_MAX_TRIPS (INT64_C(1) << 31)   /* iterations a guarded sum may take */

static int sum_check(struct vl *L, uint32_t i, struct opt_ranges **rg, int64_t *dlo, int64_t *dhi)
{
	const struct ir_block *bb = &L->f->blocks[L->b];
	const struct ir_insn *c = &bb->ins[i], *in = &bb->ins[i + 1];
	if ((c->op != IR_CHECK_ADD && c->op != IR_CHECK_SUB) || i + 2 >= bb->n)
		return 0;
	int op = c->op == IR_CHECK_ADD ? IR_ADD : IR_SUB;
	if (in->op != op || c->n != 2 || in->n != 2 || c->a[0].kind != IRO_REG ||
	    in->a[0].kind != IRO_REG || c->a[0].reg != in->a[0].reg || in->dst != c->a[0].reg ||
	    c->a[1].kind != in->a[1].kind || (c->a[1].kind == IRO_REG && c->a[1].reg != in->a[1].reg) ||
	    (c->a[1].kind == IRO_IMM && c->a[1].imm != in->a[1].imm))
		return 0;
	uint32_t acc = in->dst;
	if (acc >= L->nr || acc < L->f->nparams || acc == L->iv || L->nw[acc] != 1 ||
	    !lane_int(rty(L, acc)) || (!is_signed(rty(L, acc)) && rty(L, acc)->bits > 32) ||
	    (c->a[1].kind == IRO_REG && c->a[1].reg == acc))
		return 0;
	int64_t vlo, vhi;
	if (c->a[1].kind == IRO_IMM) {
		vlo = vhi = c->a[1].imm;
	} else {
		if (!*rg && !(*rg = opt_ranges_build(L->ir, L->f, L->a)))
			return 0;
		if (!opt_ranges_at(*rg, L->b, i, c->a[1].reg, &vlo, &vhi))
			return 0;
	}
	if (vlo < -VEC_MAX_STEP || vhi > VEC_MAX_STEP)
		return 0;
	*dlo = op == IR_ADD ? vlo : -vhi;
	*dhi = op == IR_ADD ? vhi : -vlo;
	return 1;
}

static int version(struct vl *L)
{
	uint32_t n = L->f->blocks[L->b].n, nrem = 0, nsum = 0;
	uint32_t sumi[VEC_MAX_RED];
	int64_t sumlo[VEC_MAX_RED], sumhi[VEC_MAX_RED];
	struct opt_ranges *rg = NULL;
	for (uint32_t i = 0; i + 1 < n; i++) {
		const struct ir_insn *in = &L->f->blocks[L->b].ins[i];
		L->removable[i] = (uint8_t)affine_check(L, in, i);
		nrem += L->removable[i];
	}
	/* the sums' checks, guarded by the trips: the copy is versioned once,
	 * and pass_version after it finds nothing left to guard */
	for (uint32_t i = 0; i + 1 < n && nsum < VEC_MAX_RED; i++)
		if (!L->removable[i] && sum_check(L, i, &rg, &sumlo[nsum], &sumhi[nsum]))
			sumi[nsum++] = i;
	if (!nrem && !nsum)
		return 0;
	L->nacc = 0;
	L->vf = 0;
	/* a vector's addresses (every reader a cast to a reference to a vector)
	 * in groups, as in lanes (§12.2): one pointer per array and root, when
	 * that is at most the budget and fewer than the accesses; a scalar
	 * access keeps its index, which the selectors fold */
	uint32_t budget = L->arch == SIMD_ARCH_AARCH64 ? VEC_PTRS_A64 : VEC_PTRS_X64;
	uint32_t ngrp = 0, nvacc = 0;
	uint32_t *gid = arena_alloc(L->a, L->nr * sizeof *gid);
	int64_t *goff = arena_alloc(L->a, L->nr * sizeof *goff);
	uint32_t gbase[VEC_MAX_ACCESS], groot[VEC_MAX_ACCESS], gmin[VEC_MAX_ACCESS], gesz[VEC_MAX_ACCESS];
	int64_t gc[VEC_MAX_ACCESS];
	uint8_t *gone = arena_alloc(L->a, n);
	for (uint32_t r = 0; r < L->nr; r++)
		gid[r] = IR_NONE;
	for (uint32_t i = 0; i < n; i++) {
		const struct ir_insn *in = &L->f->blocks[L->b].ins[i];
		gone[i] = L->removable[i];
		if (in->op != IR_ELEM || in->dst >= L->nr || L->kind[in->dst] != K_PTR ||
		    in->a[0].kind != IRO_REG || in->a[1].kind != IRO_REG)
			continue;
		int vec = 1;
		for (uint32_t j = i + 1; vec && j < n; j++) {
			const struct ir_insn *u = &L->f->blocks[L->b].ins[j];
			for (uint32_t q = 0; q < u->n; q++)
				if (u->a[q].kind == IRO_REG && u->a[q].reg == in->dst) {
					const struct type *ut = u->dst != IR_NONE ? rty(L, u->dst) : NULL;
					vec &= u->op == IR_CAST && ut && ut->kind == TY_REF && ut->a &&
					       ut->a->kind == TY_SIMD;
				}
		}
		uint32_t root;
		int64_t c;
		if (!vec || !split_index(L, in->a[1].reg, &root, &c))
			continue;
		uint32_t esz = type_bytes(rty(L, in->dst)->a), g2 = 0;
		while (g2 < ngrp && !(same_value(L, gbase[g2], in->a[0].reg, 0) &&
				      same_value(L, groot[g2], root, 0) && gesz[g2] == esz))
			g2++;
		if (g2 == ngrp) {
			if (ngrp == VEC_MAX_ACCESS)
				continue;
			gbase[g2] = in->a[0].reg;
			groot[g2] = root;
			gesz[g2] = esz;
			gmin[g2] = in->dst;
			gc[g2] = c;
			ngrp++;
		}
		if (c < gc[g2])
			gc[g2] = c, gmin[g2] = in->dst;
		gid[in->dst] = g2;
		goff[in->dst] = c;
		nvacc++;
	}
	int use_grp = ngrp && ngrp <= budget && ngrp <= nvacc;
	uint32_t g = block(L);
	redirect(L, g);   /* before any new edge into h */
	uint32_t iv0 = e1(L, IR_COPY, L->ivt, R(L->iv));
	uint32_t ivmax = guard_ivmax(L, iv0, L->h);
	if (guard_checks(L, iv0, ivmax, L->h) < 0) {
		abandon(L, g);
		return 0;
	}
	if (nsum) {
		/* the trips, (ivmax - iv0) / step + 1, below VEC_MAX_TRIPS; each
		 * sum's start within what that many deltas leave, in i64 */
		struct type *i64 = t_int_signed64(), *u64 = t_uint_bits(64);
		uint32_t sp = e2(L, IR_SUB, L->ivt, R(ivmax), R(iv0));
		uint32_t spu = L->ivt == u64 ? sp : e1(L, IR_CAST, u64, R(sp));
		if (L->step > 1)
			spu = e2(L, IR_DIV, u64, R(spu), I(L->step));
		guard(L, e2(L, IR_LT, t_bool, R(spu), I(VEC_MAX_TRIPS)), L->h);
		uint32_t trips = e2(L, IR_ADD, i64, R(e1(L, IR_CAST, i64, R(spu))), I(1));
		for (uint32_t k = 0; k < nsum; k++) {
			const struct ir_insn *ck = &L->f->blocks[L->b].ins[sumi[k]];
			uint32_t ar = ck->a[0].reg;
			struct type *at = rty(L, ar);
			int64_t amax = tmax(at), amin = is_signed(at) ? -amax - 1 : 0;
			uint32_t acc = at == i64 ? ar : e1(L, IR_CAST, i64, R(ar));
			if (sumhi[k] > 0) {   /* acc <= max - trips * dhi */
				uint32_t m = e2(L, IR_MUL, i64, R(trips), I(sumhi[k]));
				guard(L, e2(L, IR_LE, t_bool, R(acc), R(e2(L, IR_SUB, i64, I(amax), R(m)))), L->h);
			}
			if (sumlo[k] < 0) {   /* acc >= min + trips * -dlo */
				uint32_t m = e2(L, IR_MUL, i64, R(trips), I(-sumlo[k]));
				guard(L, e2(L, IR_GE, t_bool, R(acc), R(e2(L, IR_ADD, i64, R(m), I(amin)))), L->h);
			}
			gone[sumi[k]] = 1;
		}
	}
	uint32_t pg[VEC_MAX_ACCESS];
	for (uint32_t i = 0; i < n && use_grp; i++) {   /* index(iv0) == root(iv0) + c, root without wrap */
		const struct ir_insn *in = &L->f->blocks[L->b].ins[i];
		if (in->op != IR_ELEM || in->dst >= L->nr || gid[in->dst] == IR_NONE)
			continue;
		uint32_t g2 = gid[in->dst];
		clone_reset(L);
		uint32_t e0 = clone_at(L, in->a[1].reg, iv0, 0), r0 = clone_at(L, groot[g2], iv0, 0);
		clone_reset(L);
		uint32_t r1 = clone_at(L, groot[g2], ivmax, 0);
		if (e0 == IR_NONE || r0 == IR_NONE || r1 == IR_NONE) {
			abandon(L, g);
			return 0;
		}
		struct type *rt = rty(L, r0), *t = L->ivt;
		uint32_t gsp = e2(L, IR_SUB, t, R(ivmax), R(iv0));
		if (rt->bits < t->bits)
			guard(L, e2(L, IR_LE, t_bool, R(gsp), I(tmax(rt))), L->h);
		uint32_t rs = rt == t ? gsp : e1(L, IR_CAST, rt, R(gsp));
		guard(L, e2(L, IR_EQ, t_bool, R(e2(L, IR_SUB, rt, R(r1), R(r0))), R(rs)), L->h);
		uint32_t eu = rty(L, e0) == t_usize ? e0 : e1(L, IR_CAST, t_usize, R(e0));
		uint32_t ru = rt == t_usize ? r0 : e1(L, IR_CAST, t_usize, R(r0));
		guard(L, e2(L, IR_EQ, t_bool, R(eu), R(e2(L, IR_ADD, t_usize, R(ru), I(goff[in->dst])))),
		      L->h);
		gone[i] = 1;
	}
	clone_reset(L);
	for (uint32_t g2 = 0; g2 < ngrp && use_grp; g2++) {
		uint32_t c = clone_at(L, gmin[g2], iv0, 0);
		if (c == IR_NONE) {
			abandon(L, g);
			return 0;
		}
		pg[g2] = e1(L, IR_CAST, t_usize, R(c));
	}
	temporaries(L);
	uint32_t fh = ir_block_new(L->ir, L->f), fb = ir_block_new(L->ir, L->f);
	br(L, fh);
	L->cur = fh;
	/* the header's own registers (E, the comparison): the new loop's */
	uint32_t hren[3] = {IR_NONE, IR_NONE, IR_NONE}, hold[3] = {IR_NONE, IR_NONE, IR_NONE};
	for (uint32_t i = 0; i < L->f->blocks[L->h].n; i++) {
		struct ir_insn in = L->f->blocks[L->h].ins[i];
		struct ir_opnd o[2];
		uint32_t s[2];
		for (uint32_t q = 0; q < in.n && q < 2; q++) {
			o[q] = in.a[q];
			for (int k = 0; k < 3; k++)
				if (o[q].kind == IRO_REG && hold[k] == o[q].reg)
					o[q].reg = hren[k];
		}
		in.a = o;
		if (in.dst != IR_NONE && in.dst != L->iv && i < 3) {
			hold[i] = in.dst;
			in.dst = hren[i] = nreg(L, rty(L, in.dst));
		}
		if (in.op == IR_CBR) {
			s[0] = fb;
			s[1] = L->x;
			in.succ = s;
		}
		put(L, &in);
	}
	L->cur = fb;
	/* what only a removed check read goes too (pure, a temporary) */
	uint8_t *dead = dead_of(L, gone, NULL);
	for (uint32_t i = 0; i < n; i++) {
		struct ir_insn in = L->f->blocks[L->b].ins[i];
		struct ir_opnd o[IR_MAX_ARGS];
		uint32_t s = fh;
		if (use_grp && in.op == IR_ELEM && in.dst < L->nr && gid[in.dst] != IR_NONE) {
			/* the address: the group's pointer at the access's distance */
			uint32_t g2 = gid[in.dst];
			int64_t d = (goff[in.dst] - gc[g2]) * (int64_t)gesz[g2];
			uint32_t pr = d ? e2(L, IR_ADD, t_usize, R(pg[g2]), I(d)) : pg[g2];
			struct ir_insn c = mk(L, IR_CAST);
			struct ir_opnd o1 = R(pr);
			c.dst = L->ren[in.dst];
			c.a = &o1;
			c.n = 1;
			put(L, &c);
			continue;
		}
		if (dead[i])
			continue;
		if (in.op == IR_BR)
			in.succ = &s;
		if (in.n <= IR_MAX_ARGS)
			renamed(L, &in, o);
		put(L, &in);
		if (i == L->inc)
			for (uint32_t g2 = 0; g2 < ngrp && use_grp; g2++) {
				struct ir_insn ad = mk(L, IR_ADD);
				struct ir_opnd a2[2] = {R(pg[g2]), I((int64_t)(gesz[g2] * (uint64_t)L->step))};
				ad.dst = pg[g2];
				ad.a = a2;
				ad.n = 2;
				put(L, &ad);
			}
	}
	L->nchecks = nrem + nsum;
	return 1;
}

/* ---- §12.2: the vector loop ---------------------------------------------------- */

static struct type *vty(struct vl *L, struct type *lane)
{
	return t_simd(lane, L->vf, 0, NULL);
}

/* Is the body one the vector loop can do? Fills the accesses and the
 * reductions; sets why when not. */
static int vec_ok(struct vl *L)
{
	struct ir_block *bb = &L->f->blocks[L->b];
	uint32_t n = bb->n;
	L->nacc = L->nred = 0;
	if (L->step != 1 || L->c != 0 || L->le) {
		L->why = "its induction register does not step by 1 to a bound";
		return 0;
	}
	/* reductions first: acc = add acc, v with acc carried */
	for (uint32_t i = 0; i + 1 < n; i++) {
		const struct ir_insn *in = &bb->ins[i];
		if (in->op != IR_ADD || in->dst == IR_NONE || in->dst == L->iv || L->nw[in->dst] != 1 ||
		    in->a[0].kind != IRO_REG || in->a[0].reg != in->dst || in->a[1].kind != IRO_REG)
			continue;
		uint32_t acc = in->dst;
		if (!lane_int(rty(L, acc)))
			continue;
		if (L->nred == VEC_MAX_RED) {
			L->why = "it has too many reductions";
			return 0;
		}
		struct red *r = &L->red[L->nred++];
		r->acc = acc;
		r->add = i;
		r->v = in->a[1].reg;
		r->chk = IR_NONE;
	}
	for (uint32_t i = 0; i + 1 < n; i++) {
		const struct ir_insn *in = &bb->ins[i];
		/* an accumulator is read by its add and its check alone */
		for (uint32_t q = 0; q < in->n; q++) {
			if (in->a[q].kind != IRO_REG)
				continue;
			for (uint32_t k = 0; k < L->nred; k++) {
				struct red *r = &L->red[k];
				if (in->a[q].reg != r->acc || (i == r->add && q == 0))
					continue;
				if (in->op == IR_CHECK_ADD && q == 0 && in->n == 2 && in->a[1].kind == IRO_REG &&
				    in->a[1].reg == r->v && r->chk == IR_NONE && i < r->add) {
					r->chk = i;
					continue;
				}
				L->why = "an accumulator is read in the body";
				return 0;
			}
		}
	}
	uint32_t minb = 0, maxb = 0;
	for (uint32_t i = 0; i + 1 < n; i++) {
		const struct ir_insn *in = &bb->ins[i];
		int isred = 0;
		for (uint32_t k = 0; k < L->nred; k++)
			isred |= L->red[k].add == i || L->red[k].chk == i;
		if (isred || i == L->inc)
			continue;
		if (ir_op_flags(in->op) & IR_CHECK) {
			if (affine_check(L, in, i)) {
				L->removable[i] = 1;
				continue;
			}
			int uni = 1;
			for (uint32_t q = 0; q < in->n; q++)
				uni &= okind(L, &in->a[q], i) == K_UNI;
			if (!uni) {
				L->why = "it has a check of a value that changes";
				return 0;
			}
			continue;
		}
		if (in->op == IR_STORE) {
			if (in->n != 2 || okind(L, &in->a[0], i) != K_PTR) {
				L->why = "it stores other than to consecutive elements";
				return 0;
			}
			int kv = okind(L, &in->a[1], i);
			if ((kv != K_VAR && kv != K_UNI) || in->space != IRS_RAM) {
				L->why = "it stores other than a value of lanes";
				return 0;
			}
		}
		if (in->dst == IR_NONE && in->op != IR_STORE)
			continue;
		int k = in->op == IR_STORE ? K_VAR : L->kind[in->dst];
		if (k == K_UNI || k == K_AFF || k == K_PTR)
			continue;
		if (k != K_VAR) {
			L->why = "it reads its induction register after the step";
			return 0;
		}
		struct type *t = in->op == IR_STORE ? rty(L, in->a[0].reg)->a : rty(L, in->dst);
		if (!is_lane(t)) {
			L->why = "a value has no lanes (not an integer or a float)";
			return 0;
		}
		uint32_t bytes = type_bytes(t);
		minb = !minb || bytes < minb ? bytes : minb;
		maxb = bytes > maxb ? bytes : maxb;
		/* the operation */
		for (uint32_t q = 0; q < in->n; q++) {
			int kq = okind(L, &in->a[q], i);
			if (kq == K_AFF || kq == K_NONE || (kq == K_PTR && !((in->op == IR_LOAD ||
									     in->op == IR_STORE) && q == 0))) {
				L->why = "an index is used as a value";
				return 0;
			}
			if (kq == K_VAR && in->a[q].kind == IRO_REG && L->nw[in->a[q].reg] &&
			    L->def[in->a[q].reg] >= i) {
				L->why = "a value is carried from one iteration to the next";
				return 0;
			}
		}
		switch (in->op) {
		case IR_LOAD:
			if (okind(L, &in->a[0], i) != K_PTR || in->space != IRS_RAM) {
				L->why = "it loads other than consecutive elements";
				return 0;
			}
			/* fallthrough */
		case IR_STORE: {
			if (L->nacc == VEC_MAX_ACCESS) {
				L->why = "it has too many loads and stores";
				return 0;
			}
			const struct ir_insn *e = &bb->ins[L->def[in->a[0].reg]];
			struct access *A = &L->acc[L->nacc++];
			A->ptr = in->a[0].reg;
			A->base = e->a[0].reg;
			A->idx = e->a[1].reg;
			A->esz = bytes;
			A->store = in->op == IR_STORE;
			if (e->a[0].kind != IRO_REG || e->a[1].kind != IRO_REG) {
				L->why = "an element's array or index is not a register";
				return 0;
			}
			break;
		}
		case IR_ADD: case IR_SUB: case IR_MUL: case IR_AND: case IR_OR: case IR_XOR:
			if (in->op != IR_ADD && in->op != IR_SUB && in->op != IR_MUL &&
			    t->kind == TY_FLOAT) {
				L->why = "a float operation has no lanes";
				return 0;
			}
			break;
		case IR_DIV:
			if (t->kind != TY_FLOAT) {
				L->why = "an integer division has no lanes";
				return 0;
			}
			break;
		case IR_SHL: case IR_SHR:
			if (in->a[1].kind != IRO_IMM || in->a[1].imm < 0 || in->a[1].imm >= t->bits) {
				L->why = "a shift's count is not a constant";
				return 0;
			}
			break;
		case IR_NEG: case IR_NOT: case IR_COPY:
			break;
		case IR_CAST: {
			struct type *s = in->a[0].kind == IRO_REG ? rty(L, in->a[0].reg) : NULL;
			if (!s || !lane_int(s) || !lane_int(t)) {
				L->why = "a cast other than between integers";
				return 0;
			}
			uint32_t sb = type_bytes(s);
			minb = sb < minb ? sb : minb;
			maxb = sb > maxb ? sb : maxb;
			break;
		}
		default:
			L->why = "an operation has no lanes";
			return 0;
		}
	}
	if (!L->nacc) {
		L->why = "it accesses no elements";
		return 0;
	}
	/* two accesses of one array: the same index, or not vectorized */
	for (uint32_t s = 0; s < L->nacc; s++)
		for (uint32_t o = 0; o < L->nacc; o++)
			if (L->acc[s].store && o != s && L->acc[o].base == L->acc[s].base &&
			    L->acc[o].idx != L->acc[s].idx) {
				L->why = "it stores to an array it accesses at another index";
				return 0;
			}
	/* a checked sum needs a bound on its addend */
	for (uint32_t k = 0; k < L->nred; k++) {
		struct red *r = &L->red[k];
		struct type *at = rty(L, r->acc);
		if (rty(L, r->v) != at && !(lane_int(rty(L, r->v)) && rty(L, r->v)->bits == at->bits)) {
			L->why = "a sum's addend is not of the sum's type";
			return 0;
		}
		uint32_t bytes = type_bytes(at);
		maxb = bytes > maxb ? bytes : maxb;
		if (r->chk != IR_NONE) {
			const struct ir_insn *d = L->nw[r->v] == 1 ? &bb->ins[L->def[r->v]] : NULL;
			const struct type *s = d && d->op == IR_CAST && d->a[0].kind == IRO_REG
				? rty(L, d->a[0].reg) : NULL;
			if (!s || !lane_int(s) || s->bits >= at->bits) {
				L->why = "a checked sum's addend has no bound narrower than the sum";
				return 0;
			}
		}
	}
	/* VF: the widest register over the narrowest lane, twice when it fits */
	uint32_t w = simd_vec_bytes(L->arch, L->feats);
	if (!w || !minb) {
		L->why = "the instruction set has no vector registers";
		return 0;
	}
	L->vf = w / minb;
	if (L->vf < 2) {
		L->why = "a lane is as wide as a register";
		return 0;
	}
	if (maxb * L->vf * 2 <= 64)
		L->vf *= 2;
	if (maxb * L->vf > 64) {
		L->why = "its widest lanes make a vector over 64 bytes";
		return 0;
	}
	/* every operation in the set's registers, none in scalar code */
	for (uint32_t i = 0; i + 1 < n; i++) {
		const struct ir_insn *in = &bb->ins[i];
		if (in->dst == IR_NONE || in->dst == L->iv || L->kind[in->dst] != K_VAR)
			continue;
		struct type *t = rty(L, in->dst), *v = vty(L, t);
		int op = -1;
		switch (in->op) {
		case IR_ADD: op = SIMD_ADD; break;
		case IR_SUB: op = SIMD_SUB; break;
		case IR_MUL:
			op = in->a[1].kind == IRO_IMM && t->kind == TY_INT && in->a[1].imm > 0 &&
				!(in->a[1].imm & (in->a[1].imm - 1)) ? SIMD_SHL : SIMD_MUL;
			break;
		case IR_DIV: op = SIMD_DIV; break;
		case IR_AND: op = SIMD_AND; break;
		case IR_OR: op = SIMD_OR; break;
		case IR_XOR: op = SIMD_XOR; break;
		case IR_SHL: op = SIMD_SHL; break;
		case IR_SHR: op = SIMD_SHR; break;
		case IR_NEG: op = SIMD_NEG; break;
		case IR_NOT: op = SIMD_NOT; break;
		default: break;
		}
		if (op >= 0 && !simd_lowers(L->arch, L->feats, op, v, NULL)) {
			L->why = "the instruction set lacks an operation on its lanes";
			return 0;
		}
		if (in->op == IR_CAST) {
			struct type *s = rty(L, in->a[0].reg);
			while (s != t) {
				struct type *n2 = step_toward(s, t);
				if (!n2 || !simd_lowers(L->arch, L->feats, SIMD_CONVERT, vty(L, n2), vty(L, s))) {
					L->why = "the instruction set lacks a conversion of its lanes";
					return 0;
				}
				s = n2;
			}
		}
	}
	for (uint32_t k = 0; k < L->nred; k++)
		if (!simd_lowers(L->arch, L->feats, SIMD_ADD, vty(L, rty(L, L->red[k].acc)), NULL)) {
			L->why = "the instruction set lacks the sum's add";
			return 0;
		}
	return 1;
}

/* The splat of invariant operand o, made in the vector loop's preheader. */
static uint32_t splat_of(struct vl *L, struct ir_opnd o, struct type *lane, uint32_t pre)
{
	uint32_t save = L->cur;
	L->cur = pre;
	struct ir_opnd x = o;
	if (o.kind == IRO_REG) {
		if (L->smap[o.reg] != IR_NONE && rty(L, L->smap[o.reg])->a == lane) {
			L->cur = save;
			return L->smap[o.reg];
		}
		x = clone_opnd(L, o, L->iv, &L->bad);
	}
	uint32_t r = simd_op(L, SIMD_SPLAT, vty(L, lane), &x, 1, IR_NONE);
	if (o.kind == IRO_REG)
		L->smap[o.reg] = r;
	L->cur = save;
	return r;
}

/* Vector operand q of in (of lane type t). */
static struct ir_opnd vop(struct vl *L, const struct ir_insn *in, uint32_t q, uint32_t i,
			  struct type *t, uint32_t pre)
{
	struct ir_opnd o = in->a[q];
	if (okind(L, &o, i) == K_VAR)
		return R(L->vmap[o.reg]);
	return R(splat_of(L, o, t, pre));
}

/* v (lanes of s) converted to lanes of t, a step of a width at a time. */
static uint32_t convert(struct vl *L, uint32_t v, struct type *s, struct type *t)
{
	while (s != t) {
		struct type *n2 = step_toward(s, t);
		struct ir_opnd o = R(v);
		v = simd_op(L, SIMD_CONVERT, vty(L, n2), &o, 1, IR_NONE);
		s = n2;
	}
	return v;
}

/* The bound a checked sum needs before the vector loop (§12.2): the m
 * elements it adds, each in the addend's source type's range, keep every
 * prefix of the sum within its type. */
static void guard_sum(struct vl *L, const struct red *r, uint32_t m, uint32_t fail)
{
	const struct ir_insn *d = &L->f->blocks[L->b].ins[L->def[r->v]];
	struct type *s = rty(L, d->a[0].reg), *at = rty(L, r->acc);
	uint64_t hi = (uint64_t)tmax(s) & ((s->bits == 64 ? UINT64_MAX : (UINT64_C(1) << s->bits) - 1));
	uint64_t lo = is_signed(s) ? hi + 1 : 0;   /* |min| */
	uint64_t big = hi > lo ? hi : lo, amax = (uint64_t)tmax(at);
	if (!is_signed(at))
		amax = at->bits == 64 ? UINT64_MAX : (UINT64_C(1) << at->bits) - 1;
	uint64_t lim = amax / big;
	uint64_t ivm = L->ivt->bits == 64 ? UINT64_MAX : (UINT64_C(1) << L->ivt->bits) - 1;
	if (lim < ivm)
		guard(L, e2(L, IR_LE, t_bool, R(m), I((int64_t)lim)), fail);
	uint32_t ma = rty(L, m) == at ? m : e1(L, IR_CAST, at, R(m));
	if (hi) {   /* acc <= max - m * hi */
		uint32_t top = e2(L, IR_SUB, at, I((int64_t)amax), R(e2(L, IR_MUL, at, R(ma), I((int64_t)hi))));
		guard(L, e2(L, IR_LE, t_bool, R(r->acc), R(top)), fail);
	}
	if (lo) {   /* acc >= min + m * |lo| */
		uint32_t bot = e2(L, IR_ADD, at, I(is_signed(at) ? (at->bits == 64 ? INT64_MIN
								      : -(INT64_C(1) << (at->bits - 1))) : 0),
				  R(e2(L, IR_MUL, at, R(ma), I((int64_t)lo))));
		guard(L, e2(L, IR_GE, t_bool, R(r->acc), R(bot)), fail);
	}
}

static int vectorize(struct vl *L)
{
	if (!vec_ok(L))
		return 0;
	/* nothing of the body but iv and the sums is read after the loop: the
	 * vector loop sets nothing else */
	temporaries(L);
	const struct ir_block *body = &L->f->blocks[L->b];
	for (uint32_t i = 0; i + 1 < body->n; i++) {
		uint32_t r = body->ins[i].dst;
		int sum = 0;
		for (uint32_t k = 0; k < L->nred; k++)
			sum |= L->red[k].acc == r;
		if (r != IR_NONE && r < L->nr && L->out[r] && r != L->iv && !sum) {
			L->why = "a value of the body is read after the loop";
			return 0;
		}
	}
	struct ir_func *f = L->f;
	uint32_t n = f->blocks[L->b].n;
	struct type *t = L->ivt;
	for (uint32_t i = 0; i + 1 < n; i++)
		if (L->removable[i])
			L->nchecks++;
	/* the guard: iv < bound, m = (bound - iv) rounded down to VF, m > 0 */
	uint32_t g = block(L);
	redirect(L, g);   /* before any new edge into h */
	uint32_t iv0 = e1(L, IR_COPY, t, R(L->iv));
	guard(L, e2(L, IR_LT, t_bool, R(iv0), L->bound), L->h);
	uint32_t cnt = e2(L, IR_SUB, t, L->bound, R(iv0));
	int64_t mask = (int64_t)(~(uint64_t)(L->vf - 1) &
				 (t->bits == 64 ? UINT64_MAX : (UINT64_C(1) << t->bits) - 1));
	uint32_t m = e2(L, IR_AND, t, R(cnt), I(mask));
	guard(L, e2(L, IR_NE, t_bool, R(m), I(0)), L->h);
	uint32_t ivend = e2(L, IR_ADD, t, R(iv0), R(m));
	uint32_t ivmax = e2(L, IR_SUB, t, R(ivend), I(1));
	if (guard_checks(L, iv0, ivmax, L->h) < 0) {
		abandon(L, g);
		return 0;
	}
	for (uint32_t k = 0; k < L->nred; k++)
		if (L->red[k].chk != IR_NONE)
			guard_sum(L, &L->red[k], m, L->h);
	/* over the pointers' budget: one pointer per array and root, its
	 * accesses at constant distances from it (§12.2), when the guard
	 * proves each index its root's plus a constant */
	uint32_t budget = L->arch == SIMD_ARCH_AARCH64 ? VEC_PTRS_A64 : VEC_PTRS_X64;
	uint32_t nptr = 0, ngrp = 0;
	uint32_t *gid = arena_alloc(L->a, L->nr * sizeof *gid);
	int64_t *goff = arena_alloc(L->a, L->nr * sizeof *goff);
	uint32_t gbase[VEC_MAX_ACCESS], groot[VEC_MAX_ACCESS], gmin[VEC_MAX_ACCESS], gesz[VEC_MAX_ACCESS];
	int64_t gc[VEC_MAX_ACCESS];
	for (uint32_t r = 0; r < L->nr; r++)
		gid[r] = IR_NONE;
	for (uint32_t i = 0; i < n; i++) {
		const struct ir_insn *in = &f->blocks[L->b].ins[i];
		nptr += in->op == IR_ELEM && in->dst < L->nr && L->kind[in->dst] == K_PTR;
	}
	int use_ptr = nptr <= budget, use_grp = 0;
	for (uint32_t i = 0; i < n && !use_ptr; i++) {
		const struct ir_insn *in = &f->blocks[L->b].ins[i];
		uint32_t root;
		int64_t c;
		if (in->op != IR_ELEM || in->dst >= L->nr || L->kind[in->dst] != K_PTR)
			continue;
		if (!split_index(L, in->a[1].reg, &root, &c)) {
			ngrp = VEC_MAX_ACCESS + 1;
			break;
		}
		uint32_t esz = type_bytes(rty(L, in->dst)->a), g2 = 0;
		while (g2 < ngrp && !(same_value(L, gbase[g2], in->a[0].reg, 0) &&
				      same_value(L, groot[g2], root, 0) && gesz[g2] == esz))
			g2++;
		if (g2 == ngrp) {
			if (ngrp == VEC_MAX_ACCESS)
				break;
			gbase[g2] = in->a[0].reg;
			groot[g2] = root;
			gesz[g2] = esz;
			gmin[g2] = in->dst;
			gc[g2] = c;
			ngrp++;
		}
		if (c < gc[g2])
			gc[g2] = c, gmin[g2] = in->dst;
		gid[in->dst] = g2;
		goff[in->dst] = c;
	}
	if (!use_ptr && ngrp && ngrp <= budget && ngrp < nptr) {
		use_grp = 1;
		for (uint32_t i = 0; i < n; i++) {   /* index(iv0) == root(iv0) + c, root without wrap */
			const struct ir_insn *in = &f->blocks[L->b].ins[i];
			if (in->op != IR_ELEM || in->dst >= L->nr || gid[in->dst] == IR_NONE)
				continue;
			uint32_t g2 = gid[in->dst];
			clone_reset(L);
			uint32_t e0 = clone_at(L, in->a[1].reg, iv0, 0), r0 = clone_at(L, groot[g2], iv0, 0);
			clone_reset(L);
			uint32_t r1 = clone_at(L, groot[g2], ivmax, 0);
			if (e0 == IR_NONE || r0 == IR_NONE || r1 == IR_NONE) {
				abandon(L, g);
				return 0;
			}
			struct type *rt = rty(L, r0);
			uint32_t gsp = e2(L, IR_SUB, t, R(ivmax), R(iv0));
			if (rt->bits < t->bits)
				guard(L, e2(L, IR_LE, t_bool, R(gsp), I(tmax(rt))), L->h);
			uint32_t rs = rt == t ? gsp : e1(L, IR_CAST, rt, R(gsp));
			guard(L, e2(L, IR_EQ, t_bool, R(e2(L, IR_SUB, rt, R(r1), R(r0))), R(rs)), L->h);
			uint32_t eu = rty(L, e0) == t_usize ? e0 : e1(L, IR_CAST, t_usize, R(e0));
			uint32_t ru = rt == t_usize ? r0 : e1(L, IR_CAST, t_usize, R(r0));
			guard(L, e2(L, IR_EQ, t_bool, R(eu), R(e2(L, IR_ADD, t_usize, R(ru), I(goff[in->dst])))),
			      L->h);
		}
	}
	/* the preheader: splats (made as needed) and zero sums */
	uint32_t pre = L->cur;
	for (uint32_t r = 0; r < L->nr; r++)   /* the registers the body had */
		L->smap[r] = IR_NONE;
	for (uint32_t k = 0; k < L->nred; k++) {
		struct ir_opnd z = I(0);
		L->red[k].vacc = simd_op(L, SIMD_SPLAT, vty(L, rty(L, L->red[k].acc)), &z, 1, IR_NONE);
	}
	/* each element's address a register of its own, stepped by the
	 * lanes' bytes (the guard proved the elements consecutive), and what
	 * the body computed it and the removed checks from left out */
	uint8_t *gone = arena_alloc(L->a, n), *reads = arena_alloc(L->a, n);
	uint32_t *pu = arena_alloc(L->a, L->nr * sizeof *pu);
	for (uint32_t r = 0; r < L->nr; r++)
		pu[r] = IR_NONE;
	clone_reset(L);
	/* as many as the set's registers can hold beside the loop's values
	 * (VEC_PTRS_*), one per access, or one per group of accesses (above);
	 * else every access keeps its index, which an x86-64 address folds */
	uint32_t pg[VEC_MAX_ACCESS];
	for (uint32_t g2 = 0; g2 < ngrp && use_grp; g2++) {
		uint32_t c = clone_at(L, gmin[g2], iv0, 0);
		if (c == IR_NONE) {
			L->bad = 1;
			pg[g2] = IR_NONE;
			continue;
		}
		pg[g2] = e1(L, IR_CAST, t_usize, R(c));
	}
	for (uint32_t i = 0; i < n; i++) {
		const struct ir_insn *in = &f->blocks[L->b].ins[i];
		int chk = 0, var = in->op == IR_STORE || (in->dst != IR_NONE && in->dst < L->nr &&
							     in->dst != L->iv && L->kind[in->dst] == K_VAR);
		for (uint32_t k = 0; k < L->nred; k++)
			chk |= L->red[k].chk == i, var |= L->red[k].add == i;
		int ptr = (use_ptr || use_grp) && in->op == IR_ELEM && in->dst < L->nr &&
			  L->kind[in->dst] == K_PTR;
		gone[i] = (uint8_t)(L->removable[i] || chk || ptr);
		/* a lane operation reads invariants from their splats; but without
		 * the pointers a load or store reads its address, the body's copy */
		reads[i] = (uint8_t)(!var || (!use_ptr && !use_grp && (in->op == IR_LOAD ||
									in->op == IR_STORE)));
		if (use_grp)
			continue;
		if (ptr && pu[in->dst] == IR_NONE) {
			uint32_t c = clone_at(L, in->dst, iv0, 0);
			if (c == IR_NONE) {
				L->bad = 1;
				continue;
			}
			pu[in->dst] = e1(L, IR_CAST, t_usize, R(c));
		}
	}
	/* the body's invariants, made once before the loop (clone_at's copies,
	 * which the body's copies of its indices then read) */
	for (uint32_t i = 0; i + 1 < n; i++) {
		const struct ir_insn *in = &f->blocks[L->b].ins[i];
		uint32_t d = in->dst;
		if (gone[i] || d == IR_NONE || d >= L->nr || d == L->iv || L->kind[d] != K_UNI ||
		    !clonable(in) || L->ren[d] == d)
			continue;
		uint32_t c = clone_at(L, d, iv0, 0);
		if (c == IR_NONE)
			continue;
		L->ren[d] = c;
		gone[i] = 1;
	}
	uint8_t *dead = dead_of(L, gone, reads);
	/* a widening cast whose one reader multiplies it by 2^k (or shifts
	 * it left by k, below the narrow lanes' width): one convert with the
	 * shift (§12.2), made at the reader */
	uint32_t *fused = arena_alloc(L->a, n * sizeof *fused);   /* the reader's cast, or IR_NONE */
	uint8_t *skip = arena_alloc(L->a, n);
	for (uint32_t i = 0; i < n; i++) {
		fused[i] = IR_NONE;
		skip[i] = 0;
	}
	for (uint32_t i = 0; i + 1 < n; i++) {
		const struct ir_insn *in = &f->blocks[L->b].ins[i];
		int sh = in->op == IR_SHL && in->a[1].kind == IRO_IMM ? (int)in->a[1].imm : -1;
		if (in->op == IR_MUL && in->a[1].kind == IRO_IMM && in->a[1].imm > 1 &&
		    !(in->a[1].imm & (in->a[1].imm - 1)))
			for (sh = 0; (INT64_C(1) << sh) < in->a[1].imm; sh++)
				;
		if (sh <= 0 || in->dst == IR_NONE || in->dst >= L->nr || L->kind[in->dst] != K_VAR ||
		    in->a[0].kind != IRO_REG || in->a[0].reg >= L->nr || L->nw[in->a[0].reg] != 1 ||
		    L->out[in->a[0].reg])
			continue;
		uint32_t c = L->def[in->a[0].reg];
		const struct ir_insn *ci = &f->blocks[L->b].ins[c];
		if (c >= i || ci->op != IR_CAST || ci->a[0].kind != IRO_REG || ci->a[0].reg >= L->nr ||
		    L->kind[ci->dst] != K_VAR)
			continue;
		struct type *st = rty(L, ci->a[0].reg), *dt2 = rty(L, ci->dst);
		if (!lane_int(st) || !lane_int(dt2) || st->bits * 2 != dt2->bits || sh >= (int)st->bits)
			continue;
		uint32_t reads_of = 0;
		for (uint32_t j = 0; j < n; j++)
			for (uint32_t q = 0; q < f->blocks[L->b].ins[j].n; q++)
				reads_of += f->blocks[L->b].ins[j].a[q].kind == IRO_REG &&
					    f->blocks[L->b].ins[j].a[q].reg == ci->dst;
		if (reads_of != 1)
			continue;
		struct type *vd2 = vty(L, dt2), *vs2 = vty(L, st);
		if (!simd_lowers(L->arch, L->feats, SIMD_CONVERT, vd2, vs2))
			continue;
		fused[i] = c;
		skip[c] = 1;
	}
	/* a narrowing cast of a shift right by k (at most the narrow lanes'
	 * width) read there alone: one convert with the shift, made at the cast */
	for (uint32_t i = 0; i + 1 < n; i++) {
		const struct ir_insn *in = &f->blocks[L->b].ins[i];
		if (in->op != IR_CAST || in->dst == IR_NONE || in->dst >= L->nr ||
		    L->kind[in->dst] != K_VAR || in->a[0].kind != IRO_REG || in->a[0].reg >= L->nr ||
		    L->nw[in->a[0].reg] != 1 || L->out[in->a[0].reg] || skip[i])
			continue;
		uint32_t c = L->def[in->a[0].reg];
		const struct ir_insn *si = &f->blocks[L->b].ins[c];
		struct type *st = rty(L, in->a[0].reg), *dt2 = rty(L, in->dst);
		if (c >= i || si->op != IR_SHR || si->a[1].kind != IRO_IMM || si->a[0].kind != IRO_REG ||
		    L->kind[si->dst] != K_VAR || fused[c] != IR_NONE || !lane_int(st) || !lane_int(dt2) ||
		    dt2->bits * 2 != st->bits || si->a[1].imm < 1 || si->a[1].imm > dt2->bits)
			continue;
		uint32_t reads_of = 0;
		for (uint32_t j = 0; j < n; j++)
			for (uint32_t q = 0; q < f->blocks[L->b].ins[j].n; q++)
				reads_of += f->blocks[L->b].ins[j].a[q].kind == IRO_REG &&
					    f->blocks[L->b].ins[j].a[q].reg == si->dst;
		if (reads_of != 1 || !simd_lowers(L->arch, L->feats, SIMD_CONVERT, vty(L, dt2), vty(L, st)))
			continue;
		fused[i] = c;
		skip[c] = 1;
	}
	/* an add (a sum's too) of a widening cast by one step that it alone
	 * reads (a sum's check aside, which the guard replaced): simd.addw, the
	 * widening in the add (§12.2) */
	uint32_t *wcast = arena_alloc(L->a, n * sizeof *wcast);   /* the add's cast, or IR_NONE */
	uint8_t *wq = arena_alloc(L->a, n);
	for (uint32_t i = 0; i < n; i++)
		wcast[i] = IR_NONE;
	for (uint32_t i = 0; i + 1 < n; i++) {
		const struct ir_insn *in = &f->blocks[L->b].ins[i];
		if (in->op != IR_ADD || in->dst == IR_NONE || in->dst >= L->nr || fused[i] != IR_NONE ||
		    !lane_int(rty(L, in->dst)) || (L->kind[in->dst] != K_VAR && !gone[i]))
			continue;
		int sum = 0;
		for (uint32_t k = 0; k < L->nred; k++)
			sum |= L->red[k].add == i;
		if (!sum && L->kind[in->dst] != K_VAR)
			continue;
		for (uint32_t q = sum ? 1 : 0; q < 2 && wcast[i] == IR_NONE; q++) {
			uint32_t r = in->a[q].kind == IRO_REG ? in->a[q].reg : IR_NONE;
			if (r >= L->nr || L->nw[r] != 1 || L->out[r] || L->def[r] >= i)
				continue;
			uint32_t c = L->def[r];
			const struct ir_insn *ci = &f->blocks[L->b].ins[c];
			if (ci->op != IR_CAST || skip[c] || ci->a[0].kind != IRO_REG || ci->a[0].reg >= L->nr ||
			    L->kind[r] != K_VAR)
				continue;
			struct type *st = rty(L, ci->a[0].reg), *dt2 = rty(L, r);
			if (!lane_int(st) || !lane_int(dt2) || st->bits * 2 != dt2->bits)
				continue;
			uint32_t reads_of = 0;
			for (uint32_t j = 0; j < n; j++) {
				int chk = 0;
				for (uint32_t k = 0; k < L->nred; k++)
					chk |= L->red[k].chk == j;
				for (uint32_t qq = 0; qq < f->blocks[L->b].ins[j].n && !chk; qq++)
					reads_of += f->blocks[L->b].ins[j].a[qq].kind == IRO_REG &&
						    f->blocks[L->b].ins[j].a[qq].reg == r;
			}
			if (reads_of != 1 || !simd_lowers(L->arch, L->feats, SIMD_ADDW, vty(L, dt2), vty(L, st)))
				continue;
			wcast[i] = c;
			wq[i] = (uint8_t)q;
			skip[c] = 1;
		}
	}
	uint32_t vh = ir_block_new(L->ir, f), vb = ir_block_new(L->ir, f), vx = ir_block_new(L->ir, f);
	L->cur = vh;
	cbr(L, e2(L, IR_LT, t_bool, R(L->iv), R(ivend)), vb, vx);
	L->cur = vb;
	clone_reset(L);
	for (uint32_t i = 0; i + 1 < n; i++) {
		struct ir_insn in = f->blocks[L->b].ins[i];
		int isred = -1;
		for (uint32_t k = 0; k < L->nred; k++)
			if (L->red[k].add == i)
				isred = (int)k;
			else if (L->red[k].chk == i)
				isred = -2;
		if (isred == -2 || dead[i] || skip[i])
			continue;
		if (isred >= 0) {
			struct red *r = &L->red[isred];
			struct ir_opnd o[2] = {R(r->vacc), R(L->vmap[r->v])};
			if (wcast[i] != IR_NONE)   /* the addend's widening in the add */
				o[1] = R(L->vmap[f->blocks[L->b].ins[wcast[i]].a[0].reg]);
			simd_op(L, wcast[i] != IR_NONE ? SIMD_ADDW : SIMD_ADD, NULL, o, 2, r->vacc);
			continue;
		}
		if (i == L->inc) {
			struct ir_opnd o[2] = {R(L->iv), I(L->vf)};
			in.a = o;
			put(L, &in);
			for (uint32_t g2 = 0; g2 < ngrp && use_grp; g2++) {
				struct ir_insn ad = mk(L, IR_ADD);
				struct ir_opnd a2[2] = {R(pg[g2]), I((int64_t)(gesz[g2] * L->vf))};
				ad.dst = pg[g2];
				ad.a = a2;
				ad.n = 2;
				put(L, &ad);
			}
			for (uint32_t r = 0; r < L->nr; r++)
				if (pu[r] != IR_NONE) {
					struct ir_insn ad = mk(L, IR_ADD);
					struct ir_opnd a2[2] = {R(pu[r]), I((int64_t)(type_bytes(rty(L, r)->a) * L->vf))};
					ad.dst = pu[r];
					ad.a = a2;
					ad.n = 2;
					put(L, &ad);
				}
			continue;
		}
		int k = in.op == IR_STORE ? K_VAR : in.dst == IR_NONE ? K_UNI : L->kind[in.dst];
		if (k != K_VAR) {   /* scalar, as it was: an invariant, an index, an address, a check */
			struct ir_opnd ro[IR_MAX_ARGS];
			if (in.n <= IR_MAX_ARGS)
				renamed(L, &in, ro);
			put(L, &in);
			continue;
		}
		struct type *dt = in.dst != IR_NONE ? rty(L, in.dst) : NULL;
		if (in.op == IR_LOAD || in.op == IR_STORE) {
			struct type *pt = rty(L, in.a[0].reg);
			struct type *vt = vty(L, pt->a);
			struct type *vp = t_ref(vt, pt->sub & REF_MUT, pt->name, NULL);
			uint32_t pr = pu[in.a[0].reg] != IR_NONE ? pu[in.a[0].reg] : L->ren[in.a[0].reg];
			if (use_grp) {   /* the group's pointer, at the access's distance */
				uint32_t g2 = gid[in.a[0].reg];
				int64_t d = (goff[in.a[0].reg] - gc[g2]) * (int64_t)gesz[g2];
				pr = d ? e2(L, IR_ADD, t_usize, R(pg[g2]), I(d)) : pg[g2];
			}
			uint32_t p = e1(L, IR_CAST, vp, R(pr));
			if (in.op == IR_LOAD) {
				struct ir_insn ld = mk(L, IR_LOAD);
				struct ir_opnd o = R(p);
				ld.space = in.space;
				ld.dst = L->vmap[in.dst] = nreg(L, vt);
				ld.a = &o;
				ld.n = 1;
				put(L, &ld);
			} else {
				struct ir_insn st = mk(L, IR_STORE);
				struct ir_opnd o[2] = {R(p), vop(L, &in, 1, i, pt->a, pre)};
				st.space = in.space;
				st.a = o;
				st.n = 2;
				put(L, &st);
			}
			continue;
		}
		uint32_t vd = L->vmap[in.dst] = nreg(L, vty(L, dt));
		struct ir_opnd o[3];
		if (fused[i] != IR_NONE && in.op == IR_CAST) {   /* the shift right and the narrowing */
			const struct ir_insn *si = &f->blocks[L->b].ins[fused[i]];
			o[0] = R(L->vmap[si->a[0].reg]);
			o[1] = I(si->a[1].imm);
			simd_op(L, SIMD_CONVERT, NULL, o, 2, vd);
			continue;
		}
		if (fused[i] != IR_NONE) {   /* the widening and the shift in one */
			const struct ir_insn *ci = &f->blocks[L->b].ins[fused[i]];
			int sh = 0;
			if (in.op == IR_SHL)
				sh = (int)in.a[1].imm;
			else
				while ((INT64_C(1) << sh) < in.a[1].imm)
					sh++;
			o[0] = R(L->vmap[ci->a[0].reg]);
			o[1] = I(0);
			o[2] = I(sh);
			simd_op(L, SIMD_CONVERT, NULL, o, 3, vd);
			continue;
		}
		if (wcast[i] != IR_NONE) {   /* the other operand plus the widening */
			o[0] = vop(L, &in, 1 - wq[i], i, dt, pre);
			o[1] = R(L->vmap[f->blocks[L->b].ins[wcast[i]].a[0].reg]);
			simd_op(L, SIMD_ADDW, NULL, o, 2, vd);
			continue;
		}
		switch (in.op) {
		case IR_COPY:
			copy_into(L, vd, vop(L, &in, 0, i, dt, pre));
			break;
		case IR_CAST: {
			uint32_t c = convert(L, L->vmap[in.a[0].reg], rty(L, in.a[0].reg), dt);
			copy_into(L, vd, R(c));
			break;
		}
		case IR_SHL: case IR_SHR:
			o[0] = vop(L, &in, 0, i, dt, pre);
			o[1] = in.a[1];
			simd_op(L, in.op == IR_SHL ? SIMD_SHL : SIMD_SHR, NULL, o, 2, vd);
			break;
		case IR_NEG: case IR_NOT:
			o[0] = vop(L, &in, 0, i, dt, pre);
			simd_op(L, in.op == IR_NEG ? SIMD_NEG : SIMD_NOT, NULL, o, 1, vd);
			break;
		case IR_MUL:
			if (in.a[1].kind == IRO_IMM && dt->kind == TY_INT && in.a[1].imm > 0 &&
			    !(in.a[1].imm & (in.a[1].imm - 1))) {
				int sh = 0;
				while ((INT64_C(1) << sh) < in.a[1].imm)
					sh++;
				o[0] = vop(L, &in, 0, i, dt, pre);
				o[1] = I(sh);
				simd_op(L, SIMD_SHL, NULL, o, 2, vd);
				break;
			}
			/* fallthrough */
		default: {
			int op = in.op == IR_ADD ? SIMD_ADD : in.op == IR_SUB ? SIMD_SUB : in.op == IR_MUL
				? SIMD_MUL : in.op == IR_DIV ? SIMD_DIV : in.op == IR_AND ? SIMD_AND
				: in.op == IR_OR ? SIMD_OR : SIMD_XOR;
			o[0] = vop(L, &in, 0, i, dt, pre);
			o[1] = vop(L, &in, 1, i, dt, pre);
			simd_op(L, op, NULL, o, 2, vd);
			break;
		}
		}
	}
	br(L, vh);
	/* the sums into their accumulators, then the original loop for the rest */
	L->cur = vx;
	for (uint32_t k = 0; k < L->nred; k++) {
		struct red *r = &L->red[k];
		struct ir_opnd o = R(r->vacc);
		uint32_t s = simd_op(L, SIMD_REDUCE_ADD, rty(L, r->acc), &o, 1, IR_NONE);
		struct ir_insn ad = mk(L, IR_ADD);
		struct ir_opnd a2[2] = {R(r->acc), R(s)};
		ad.dst = r->acc;
		ad.a = a2;
		ad.n = 2;
		put(L, &ad);
	}
	br(L, L->h);
	L->cur = pre;
	br(L, vh);
	if (L->bad) {   /* the vector loop is left unreached */
		L->why = "an invariant's computation is too long to copy";
		abandon(L, g);
		return 0;
	}
	return 1;
}

/* ---- the stage ------------------------------------------------------------------ */

static void vec_func(struct ir_program *ir, struct ir_func *f, struct vstats *st)
{
	arena tmp = {0};
	struct vl L;
	memset(&L, 0, sizeof L);
	L.ir = ir;
	L.f = f;
	L.a = &tmp;
	L.arch = simd_target_arch(ir->p);
	L.feats = simd_baseline(ir->p) | f->feats;
	uint32_t nb0 = f->nblocks;
	for (uint32_t h = 0; h < nb0; h++) {
		uint32_t nr = f->nregs;
		uint32_t *npred = arena_alloc(&tmp, f->nblocks * sizeof *npred);
		memset(npred, 0, f->nblocks * sizeof *npred);
		for (uint32_t b = 0; b < f->nblocks; b++) {
			const struct ir_block *bb = &f->blocks[b];
			if (!bb->n)
				continue;
			const struct ir_insn *t = &bb->ins[bb->n - 1];
			if (ir_op_flags(t->op) & IR_TERM)
				for (uint32_t k = 0; k < t->nsucc; k++)
					npred[t->succ[k]]++;
		}
		if (!find_loop(&L, h, npred))
			continue;
		st->loops++;
		L.nr = nr;
		L.nw = arena_alloc(&tmp, nr * sizeof *L.nw);
		L.def = arena_alloc(&tmp, nr * sizeof *L.def);
		L.kind = arena_alloc(&tmp, nr);
		L.vmap = arena_alloc(&tmp, nr * sizeof *L.vmap);
		L.smap = arena_alloc(&tmp, nr * sizeof *L.smap);
		L.cmap = arena_alloc(&tmp, nr * sizeof *L.cmap);
		L.cmark = arena_alloc(&tmp, nr * sizeof *L.cmark);
		L.out = arena_alloc(&tmp, nr);
		L.ren = arena_alloc(&tmp, nr * sizeof *L.ren);
		memset(L.cmark, 0, nr * sizeof *L.cmark);
		L.cgen = 0;
		L.removable = arena_alloc(&tmp, f->blocks[L.b].n);
		memset(L.removable, 0, f->blocks[L.b].n);
		L.nchecks = 0;
		L.why = NULL;
		L.bad = 0;
		count_writes(&L);
		if (classify(&L) < 0)
			continue;
		int64_t small = small_count(&L);
		if (small >= 0 && (small < VEC_SMALL_LANES || !vectorize(&L))) {
			if (ir->log)
				fprintf(ir->log, "vectorize: %s: the loop at bb%u left alone: a constant count of "
					"%lld, copied out at opt = \"speed\" (docs/targets.md)\n", f->name, h,
					(long long)small);
			continue;
		}
		if (small >= 0 || vectorize(&L)) {   /* small: in lanes already */
			st->vectorized++;
			st->checks += L.nchecks;
			if (ir->log)
				fprintf(ir->log, "vectorize: %s: the loop at bb%u in lanes of %u, %u %s in its guard%s\n",
					f->name, h, L.vf, L.nchecks, L.nchecks == 1 ? "check" : "checks",
					L.nred ? ", with a sum" : "");
			continue;
		}
		memset(L.removable, 0, f->blocks[L.b].n);
		L.nchecks = 0;
		const char *why = L.why;
		if (version(&L)) {
			st->versioned++;
			st->checks += L.nchecks;
			if (ir->log)
				fprintf(ir->log, "vectorize: %s: the loop at bb%u versioned, %u %s in its guard "
					"(not in lanes: %s)\n", f->name, h, L.nchecks,
					L.nchecks == 1 ? "check" : "checks", why ? why : "?");
		} else if (ir->log && why) {
			fprintf(ir->log, "vectorize: %s: the loop at bb%u not in lanes: %s\n", f->name, h, why);
		}
	}
	if (f->nblocks != nb0)
		ir_prune(ir, f);
	arena_free(&tmp);
}

int pass_vectorize(struct ir_program *ir)
{
	struct vstats st = {0, 0, 0, 0};
	if (!ir->p || !ir->p->host_mf || ir->p->opt != 2 || simd_target_arch(ir->p) == SIMD_ARCH_NONE)
		return 0;   /* a host at opt = "speed" only, and silent elsewhere (as the stage simd is) */
	opt_pre_vectorize(ir);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if ((f->flags & IRF_LOWERED) && !(f->flags & IRF_EXTERN) && f->nblocks)
			vec_func(ir, f, &st);
	}
	if (ir->log)
		fprintf(ir->log, "vectorize: %u counted %s: %u in lanes, %u versioned; %u %s proven in "
			"guards\n", st.loops, st.loops == 1 ? "loop" : "loops", st.vectorized, st.versioned,
			st.checks, st.checks == 1 ? "check" : "checks");
	return 0;
}
