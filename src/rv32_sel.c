/* Instruction selection of the RV32 backend (docs/rv32.md §6): one IR
 * instruction at a time into machine instructions (struct thumb_mi with
 * enum rv_op, rv32_impl.h). Values live where rv32_ra.c put them; t0 and
 * t1 hold the operands and the result of the instruction at hand, t2 an
 * address, tp and gp (t3 when gp is the statics' base, §5) what a sequence
 * needs beyond them (the trap entry saves those the handlers write). An
 * instruction reads its operands before it writes its result, so a result
 * may share an operand's register. */

#include "rv32_impl.h"
#include "diag.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define T0 X_T0
#define T1 X_T1
#define T2 X_T2
/* the fifth scratch register: gp, or t3 when gp holds the statics' base (§5) */
#define XG (g->T->rvx->gpbase ? X_T3 : X_GP)
#define OP(op, rd, rs1, rs2, imm) rv_op(g->T, (op), (rd), (rs1), (rs2), (int32_t)(imm))

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

static int is_endian(const struct type *t)
{
	if (t && t->kind == TY_BITS)
		t = t->a;
	if (!t || t->kind != TY_INT || !(t->flags & INT_ENDIAN) || !t->name)
		return 0;
	size_t n = strlen(t->name);
	return n >= 2 && !strcmp(t->name + n - 2, "be");
}

static struct type *rty(const struct cg *g, uint32_t r)
{
	return g->f->regs[r].ty;
}

static uint32_t ssize(const struct type *t)
{
	return thumb_scalar_size(t);
}

static uint32_t nwords(const struct type *t)
{
	uint32_t s = ssize(t);
	return s > 4 ? 2 : s ? 1 : 0;
}

static struct type *otype(const struct cg *g, const struct ir_opnd *o, struct type *dflt)
{
	return o->kind == IRO_REG ? rty(g, o->reg) : dflt;
}

static void unsupported(struct cg *g, const char *what)
{
	error_at(g->sp, "%s is not supported by the RV32 backend", what);
	g->T->errors++;
}

static int log2_exact(uint64_t v)
{
	if (!v || (v & (v - 1)))
		return -1;
	return __builtin_ctzll(v);
}

static const struct ir_insn *cur_insn(const struct cg *g)
{
	return &g->f->blocks[g->cur_block].ins[g->pos - g->ra.pos[g->cur_block]];
}

/* ---- values ------------------------------------------------------------------------ */

enum { V_NONE, V_REG, V_STACK, V_IMM };

struct val {
	uint8_t kind, n;
	uint8_t r[2];
	uint32_t off;
	uint64_t imm;
};

/* An immediate as the registers of type t hold it (normalised). */
static uint64_t norm_imm(uint64_t v, const struct type *t)
{
	if (t && t->kind == TY_BOOL)
		return v != 0;
	uint32_t s = ssize(t);
	if (s >= 8 || s == 0)
		return v;
	uint64_t m = s >= 4 ? 0xffffffffull : (1ull << (8 * s)) - 1;
	v &= m;
	if (s < 4 && thumb_is_signed(t) && (v >> (8 * s - 1) & 1))
		v = (v | ~m) & 0xffffffffull;
	return v;
}

static struct val val_imm(uint64_t x, uint32_t n);

static struct val val_reg(const struct cg *g, uint32_t r)
{
	if (g->remat && g->remat[r])   /* a static's address, made where it is used (§6.2) */
		return val_imm(g->remat[r], 1);
	const struct thumb_loc *l = &g->ra.loc[r];
	struct val v;
	memset(&v, 0, sizeof v);
	v.n = l->n ? l->n : (uint8_t)nwords(rty(g, r));
	v.kind = l->kind == TL_REG ? V_REG : l->kind == TL_STACK ? V_STACK : V_NONE;
	v.r[0] = l->r[0];
	v.r[1] = l->r[1];
	v.off = g->spill_base + l->off;
	return v;
}

static struct val val_imm(uint64_t x, uint32_t n)
{
	struct val v;
	memset(&v, 0, sizeof v);
	v.kind = V_IMM;
	v.n = (uint8_t)(n ? n : 1);
	v.imm = x;
	return v;
}

static struct val val_of(const struct cg *g, const struct ir_opnd *o, const struct type *t)
{
	if (o->kind == IRO_REG)
		return val_reg(g, o->reg);
	return val_imm(norm_imm((uint64_t)o->imm, t), nwords(t));
}

static struct val val_none(void)
{
	struct val v;
	memset(&v, 0, sizeof v);
	v.kind = V_NONE;
	v.n = 1;
	return v;
}

static struct val dst_val(const struct cg *g, const struct ir_insn *in)
{
	if (in->dst == IR_NONE || in->dst >= g->f->nregs)
		return val_none();
	return val_reg(g, in->dst);
}

/* Word w of v as a value of its own. */
static struct val word_of(const struct val *v, int w)
{
	struct val x = *v;
	x.n = 1;
	x.r[0] = v->r[w];
	x.off = v->off + 4u * (uint32_t)w;
	x.imm = (uint32_t)(v->imm >> (32 * w));
	return x;
}

/* The frame: a word at sp + off. Beyond a 12-bit offset the load goes
 * through its own register, the store and the address through tp. */
static void sp_load(struct cg *g, int r, uint32_t off)
{
	if (off <= 2047) {
		OP(RV_LW, r, X_SP, 0, off);
		return;
	}
	rv_li(g->T, r, off);
	OP(RV_ADD, r, r, X_SP, 0);
	OP(RV_LW, r, r, 0, 0);
}

static void sp_store(struct cg *g, int r, uint32_t off)
{
	if (off <= 2047) {
		OP(RV_SW, 0, X_SP, r, off);
		return;
	}
	int t = r == X_TP ? XG : X_TP;
	rv_li(g->T, t, off);
	OP(RV_ADD, t, t, X_SP, 0);
	OP(RV_SW, 0, t, r, 0);
}

static void sp_addr(struct cg *g, int rd, uint32_t off)
{
	rv_addi(g->T, rd, X_SP, (int32_t)off, X_TP);
}

/* Word w of v in a register: its own, zero for 0, else loaded into s. */
static int rw(struct cg *g, const struct val *v, int w, int s)
{
	switch (v->kind) {
	case V_REG:
		return v->r[w];
	case V_STACK:
		sp_load(g, s, v->off + 4u * (uint32_t)w);
		return s;
	case V_IMM: {
		uint32_t x = (uint32_t)(v->imm >> (32 * w));
		if (!x)
			return X_ZERO;
		rv_li(g->T, s, x);
		return s;
	}
	default:
		return X_ZERO;
	}
}

/* The register to compute word w of d into: its own, else s. */
static int dr(const struct val *d, int w, int s)
{
	return d->kind == V_REG ? d->r[w] : s;
}

/* Word w of d <- register r. */
static void put(struct cg *g, const struct val *d, int w, int r)
{
	if (d->kind == V_REG)
		rv_mv(g->T, d->r[w], r);
	else if (d->kind == V_STACK)
		sp_store(g, r, d->off + 4u * (uint32_t)w);
}

/* d <- the pair lo, hi, registers of tp and gp among them: a store far
 * from sp needs one of the two as its scratch, so they go through t0, t1. */
static void put2(struct cg *g, const struct val *d, int lo, int hi)
{
	if (d->kind == V_STACK && d->off + 4 > 2047) {
		rv_mv(g->T, T0, lo);
		rv_mv(g->T, T1, hi);
		lo = T0;
		hi = T1;
	}
	put(g, d, 0, lo);
	put(g, d, 1, hi);
}

static void copy_val(struct cg *g, const struct val *d, const struct val *s)
{
	if (d->kind == V_NONE)
		return;
	uint32_t n = d->n < s->n ? d->n : s->n;
	if (n == 2 && d->kind == V_REG && s->kind == V_REG && d->r[0] == s->r[1]) {
		if (d->r[1] == s->r[0]) {   /* swapped */
			rv_mv(g->T, T0, s->r[0]);
			rv_mv(g->T, d->r[0], s->r[1]);
			rv_mv(g->T, d->r[1], T0);
			return;
		}
		rv_mv(g->T, d->r[1], s->r[1]);
		rv_mv(g->T, d->r[0], s->r[0]);
		return;
	}
	for (uint32_t w = 0; w < n; w++) {
		int r = rw(g, s, (int)w, dr(d, (int)w, T0));
		put(g, d, (int)w, r);
	}
	if (d->n == 2 && n == 1)   /* a word into a pair: the high word 0 */
		put(g, d, 1, X_ZERO);
}

/* rd <- rs as type t holds it: zero- or sign-extended from its width
 * (docs/rv32.md §6: scalars are normalised). */
static void norm_from(struct cg *g, int rd, int rs, const struct type *t)
{
	const struct rv32 *R = g->T->rvx;
	uint32_t s = !t || t->kind == TY_BOOL ? 4 : ssize(t);
	int sg = thumb_is_signed(t);
	if (s == 1 && !sg) {
		OP(RV_ANDI, rd, rs, 0, 255);
	} else if (s == 1 || s == 2) {
		if (R->zbb) {
			OP(s == 1 ? RV_SEXT_B : sg ? RV_SEXT_H : RV_PACK, rd, rs, 0, 0);   /* pack rd, rs, zero: zext.h */
		} else {
			OP(RV_SLLI, rd, rs, 0, 32 - 8 * s);
			OP(sg ? RV_SRAI : RV_SRLI, rd, rd, 0, 32 - 8 * s);
		}
	} else {
		rv_mv(g->T, rd, rs);
	}
}

static void norm(struct cg *g, int r, const struct type *t)
{
	norm_from(g, r, r, t);
}

/* ---- arithmetic -------------------------------------------------------------------- */

static int rv_alu(int irop)
{
	switch (irop) {
	case IR_ADD: return RV_ADD;
	case IR_SUB: return RV_SUB;
	case IR_AND: return RV_AND;
	case IR_OR: return RV_OR;
	case IR_XOR: return RV_XOR;
	default: return RV_MUL;
	}
}

/* d <- a op b on words (add, sub, and, or, xor, and mul on a core with M):
 * the result's register (d's own, else t0), not yet put. */
static int bin32(struct cg *g, int op, const struct val *d, const struct val *a, const struct val *b)
{
	const struct rv32 *R = g->T->rvx;
	int rd = dr(d, 0, T0);
	const struct val *x = a, *y = b;
	if (a->kind == V_IMM && b->kind != V_IMM && op != IR_SUB) {
		x = b;
		y = a;
	}
	int rx = rw(g, x, 0, T0);
	if (y->kind == V_IMM) {
		uint32_t k = (uint32_t)y->imm;
		int32_t sk = (int32_t)k;
		switch (op) {
		case IR_ADD:
			if (rv_simm12(sk)) {
				OP(RV_ADDI, rd, rx, 0, sk);
				return rd;
			}
			break;
		case IR_SUB:
			if (rv_simm12(-(int64_t)sk)) {
				OP(RV_ADDI, rd, rx, 0, -sk);
				return rd;
			}
			break;
		case IR_AND:
			if (rv_simm12(sk)) {
				OP(RV_ANDI, rd, rx, 0, sk);
				return rd;
			}
			if (R->zbs && !(~k & (~k - 1))) {
				OP(RV_BCLRI, rd, rx, 0, __builtin_ctz(~k));
				return rd;
			}
			if (!(k & (k + 1))) {   /* 2^n - 1: two shifts */
				int n = __builtin_ctz(k + 1);
				if (n == 16 && R->zbb) {
					OP(RV_PACK, rd, rx, 0, 0);
					return rd;
				}
				OP(RV_SLLI, rd, rx, 0, 32 - n);
				OP(RV_SRLI, rd, rd, 0, 32 - n);
				return rd;
			}
			if (!(~k & (~k + 1))) {   /* a run of high bits */
				int n = __builtin_ctz(k);
				OP(RV_SRLI, rd, rx, 0, n);
				OP(RV_SLLI, rd, rd, 0, n);
				return rd;
			}
			break;
		case IR_OR: case IR_XOR:
			if (rv_simm12(sk)) {
				OP(op == IR_OR ? RV_ORI : RV_XORI, rd, rx, 0, sk);
				return rd;
			}
			if (R->zbs && !(k & (k - 1))) {
				OP(op == IR_OR ? RV_BSETI : RV_BINVI, rd, rx, 0, __builtin_ctz(k));
				return rd;
			}
			break;
		default:
			break;
		}
	}
	int ry = rw(g, y, 0, T1);
	OP(rv_alu(op), rd, rx, ry, 0);
	return rd;
}

/* d <- a op b on pairs. Each word of d is written after the words of a
 * and b it depends on are read; the carry or borrow is in t2. */
static void bin64(struct cg *g, int op, const struct val *d, const struct val *a, const struct val *b)
{
	if (op == IR_AND || op == IR_OR || op == IR_XOR) {
		for (int w = 0; w < 2; w++) {
			struct val dw = word_of(d, w), aw = word_of(a, w), bw = word_of(b, w);
			int r = bin32(g, op, &dw, &aw, &bw);
			put(g, &dw, 0, r);
		}
		return;
	}
	int ra = rw(g, a, 0, T0), rb = rw(g, b, 0, T1);
	int rd = dr(d, 0, T0);
	if (op == IR_ADD) {
		if (rb == X_ZERO) {
			rv_mv(g->T, rd, ra);
			OP(RV_ADDI, T2, X_ZERO, 0, 0);
		} else if (rd != rb) {
			OP(RV_ADD, rd, ra, rb, 0);
			OP(RV_SLTU, T2, rd, rb, 0);
		} else if (rd != ra) {
			OP(RV_ADD, rd, ra, rb, 0);
			OP(RV_SLTU, T2, rd, ra, 0);
		} else {   /* x + x into x */
			OP(RV_SRLI, T2, ra, 0, 31);
			OP(RV_ADD, rd, ra, rb, 0);
		}
	} else {
		OP(RV_SLTU, T2, ra, rb, 0);
		OP(RV_SUB, rd, ra, rb, 0);
	}
	put(g, d, 0, rd);
	ra = rw(g, a, 1, T0);
	rb = rw(g, b, 1, T1);
	rd = dr(d, 1, T0);
	OP(op == IR_ADD ? RV_ADD : RV_SUB, rd, ra, rb, 0);
	OP(op == IR_ADD ? RV_ADD : RV_SUB, rd, rd, T2, 0);
	put(g, d, 1, rd);
}

static void shift_imm(struct cg *g, int left, int arith, const struct val *d, const struct val *a,
		      uint32_t k, const struct type *ty)
{
	if (d->n == 1) {
		int ra = rw(g, a, 0, T0), rd = dr(d, 0, T0);
		if (k == 0)
			rv_mv(g->T, rd, ra);
		else if (k >= 32 && !arith)
			OP(RV_ADDI, rd, X_ZERO, 0, 0);
		else
			OP(left ? RV_SLLI : arith ? RV_SRAI : RV_SRLI, rd, ra, 0, k > 31 ? 31 : k);
		if (left && k)
			norm(g, rd, ty);
		put(g, d, 0, rd);
		return;
	}
	k &= 63;
	if (k == 0) {
		copy_val(g, d, a);
		return;
	}
	if (left) {
		if (k >= 32) {
			int ra = rw(g, a, 0, T0), rd = dr(d, 1, T0);
			if (k == 32)
				rv_mv(g->T, rd, ra);
			else
				OP(RV_SLLI, rd, ra, 0, k - 32);
			put(g, d, 1, rd);
			put(g, d, 0, X_ZERO);
			return;
		}
		int ra = rw(g, a, 0, T0);
		OP(RV_SRLI, T2, ra, 0, 32 - k);
		int rh = rw(g, a, 1, T1), rd = dr(d, 1, T1);
		OP(RV_SLLI, rd, rh, 0, k);
		OP(RV_OR, rd, rd, T2, 0);
		put(g, d, 1, rd);
		ra = rw(g, a, 0, T0);
		rd = dr(d, 0, T0);
		OP(RV_SLLI, rd, ra, 0, k);
		put(g, d, 0, rd);
		return;
	}
	int sop = arith ? RV_SRAI : RV_SRLI;
	if (k >= 32) {
		int rh = rw(g, a, 1, T0), rd = dr(d, 0, T1);
		if (k == 32)
			rv_mv(g->T, rd, rh);
		else
			OP(sop, rd, rh, 0, k - 32);
		/* the high word from the source's, read before the low word lands
		 * (they are different registers: rd is d's low word or t1) */
		int r1 = dr(d, 1, T0);
		if (arith)
			OP(RV_SRAI, T2, rh, 0, 31);
		put(g, d, 0, rd);
		if (arith)
			rv_mv(g->T, r1, T2);
		else
			OP(RV_ADDI, r1, X_ZERO, 0, 0);
		put(g, d, 1, r1);
		return;
	}
	int rh = rw(g, a, 1, T0);
	OP(RV_SLLI, T2, rh, 0, 32 - k);
	int rl = rw(g, a, 0, T1), rd = dr(d, 0, T1);
	OP(RV_SRLI, rd, rl, 0, k);
	OP(RV_OR, rd, rd, T2, 0);
	put(g, d, 0, rd);
	rh = rw(g, a, 1, T0);
	rd = dr(d, 1, T0);
	OP(sop, rd, rh, 0, k);
	put(g, d, 1, rd);
}

/* ---- comparisons ------------------------------------------------------------------- */

static int inv_cmp(int op)
{
	switch (op) {
	case IR_EQ: return IR_NE;
	case IR_NE: return IR_EQ;
	case IR_LT: return IR_GE;
	case IR_GE: return IR_LT;
	case IR_GT: return IR_LE;
	default: return IR_GT;
	}
}

/* Branches to label `to` when a op b holds, values of type t; falls
 * through when it does not. */
static void cmp_br(struct cg *g, int op, const struct type *t, struct val a, struct val b, uint32_t to)
{
	struct thumb *T = g->T;
	int sgn = thumb_is_signed(t);
	if (op == IR_GT || op == IR_LE) {   /* a > b is b < a */
		struct val x = a;
		a = b;
		b = x;
		op = op == IR_GT ? IR_LT : IR_GE;
	}
	if (a.n < 2 && b.n < 2) {
		int ra = rw(g, &a, 0, T0), rb = rw(g, &b, 0, T1);
		rv_b(T, op == IR_EQ ? RV_BEQ : op == IR_NE ? RV_BNE : op == IR_LT ? (sgn ? RV_BLT : RV_BLTU)
			: (sgn ? RV_BGE : RV_BGEU), ra, rb, to);
		return;
	}
	if (op == IR_EQ || op == IR_NE) {
		int r1 = rw(g, &a, 0, T0), r2 = rw(g, &b, 0, T1);
		int lo = r1;
		if (r2 != X_ZERO) {
			OP(RV_XOR, T0, r1, r2, 0);
			lo = T0;
		}
		int r3 = rw(g, &a, 1, T1), r4 = rw(g, &b, 1, T2);
		if (r4 != X_ZERO) {
			OP(RV_XOR, T1, r3, r4, 0);
			r3 = T1;
		}
		OP(RV_OR, T0, lo, r3, 0);
		rv_b(T, op == IR_EQ ? RV_BEQ : RV_BNE, T0, X_ZERO, to);
		return;
	}
	uint32_t skip = thumb_label(T);
	int ah = rw(g, &a, 1, T0), bh = rw(g, &b, 1, T1);
	if (op == IR_LT) {
		rv_b(T, sgn ? RV_BLT : RV_BLTU, ah, bh, to);
		rv_b(T, RV_BNE, ah, bh, skip);
		int al = rw(g, &a, 0, T0), bl = rw(g, &b, 0, T1);
		rv_b(T, RV_BLTU, al, bl, to);
	} else {
		rv_b(T, sgn ? RV_BLT : RV_BLTU, ah, bh, skip);
		rv_b(T, RV_BNE, ah, bh, to);
		int al = rw(g, &a, 0, T0), bl = rw(g, &b, 0, T1);
		rv_b(T, RV_BGEU, al, bl, to);
	}
	rv_place(T, skip);
}

/* d <- (a op b), a bool. */
static void cmp_set(struct cg *g, int op, const struct type *t, struct val a, struct val b, const struct val *d)
{
	struct thumb *T = g->T;
	int sgn = thumb_is_signed(t);
	int rd = dr(d, 0, T0);
	if (a.n < 2 && b.n < 2) {
		int flip = 0;
		if (op == IR_GT || op == IR_LE) {
			struct val x = a;
			a = b;
			b = x;
			op = op == IR_GT ? IR_LT : IR_GE;
		}
		if (op == IR_EQ || op == IR_NE) {
			int ra = rw(g, &a, 0, T0), x = ra;
			if (b.kind == V_IMM && rv_simm12(-(int64_t)(int32_t)b.imm)) {
				if (b.imm) {
					OP(RV_ADDI, T0, ra, 0, -(int32_t)b.imm);
					x = T0;
				}
			} else {
				int rb = rw(g, &b, 0, T1);
				OP(RV_XOR, T0, ra, rb, 0);
				x = T0;
			}
			if (op == IR_EQ)
				OP(RV_SLTIU, rd, x, 0, 1);
			else
				OP(RV_SLTU, rd, X_ZERO, x, 0);
			put(g, d, 0, rd);
			return;
		}
		flip = op == IR_GE;
		int ra = rw(g, &a, 0, T0);
		if (b.kind == V_IMM && rv_simm12((int32_t)b.imm)) {
			OP(sgn ? RV_SLTI : RV_SLTIU, rd, ra, 0, (int32_t)b.imm);
		} else {
			int rb = rw(g, &b, 0, T1);
			OP(sgn ? RV_SLT : RV_SLTU, rd, ra, rb, 0);
		}
		if (flip)
			OP(RV_XORI, rd, rd, 0, 1);
		put(g, d, 0, rd);
		return;
	}
	uint32_t yes = thumb_label(T), end = thumb_label(T);
	cmp_br(g, op, t, a, b, yes);
	OP(RV_ADDI, rd, X_ZERO, 0, 0);
	rv_j(T, end);
	rv_place(T, yes);
	OP(RV_ADDI, rd, X_ZERO, 0, 1);
	rv_place(T, end);
	put(g, d, 0, rd);
}

/* The two-way branch of a comparison: to t when it holds, else to f. */
static void branch2(struct cg *g, int op, const struct type *ty, struct val a, struct val b, uint32_t t,
		    uint32_t f, uint32_t next)
{
	if (t == next) {
		cmp_br(g, inv_cmp(op), ty, a, b, f);
		return;
	}
	cmp_br(g, op, ty, a, b, t);
	if (f != next)
		rv_j(g->T, f);
}

/* ---- casts ---------------------------------------------------------------------------- */

/* The bytes of register rs (a value of n bytes, 2 or 4) reversed, into
 * rd; rs is no scratch register but tp. */
static void rev_bytes(struct cg *g, int rd, int rs, uint32_t n, int sgn)
{
	const struct rv32 *R = g->T->rvx;
	if (R->zbb) {
		OP(RV_REV8, rd, rs, 0, 0);
		if (n == 2)
			OP(sgn ? RV_SRAI : RV_SRLI, rd, rd, 0, 16);
		return;
	}
	if (n == 2) {
		OP(RV_SRLI, T1, rs, 0, 8);
		OP(RV_SLLI, T0, rs, 0, 8);
		OP(RV_OR, T0, T0, T1, 0);
		if (sgn) {
			OP(RV_SLLI, rd, T0, 0, 16);
			OP(RV_SRAI, rd, rd, 0, 16);
		} else {
			norm_from(g, rd, T0, t_uint_bits(16));
		}
		return;
	}
	OP(RV_SLLI, T0, rs, 0, 24);
	OP(RV_SRLI, T1, rs, 0, 24);
	OP(RV_OR, T0, T0, T1, 0);
	rv_li(g->T, T2, 0xFF00);
	OP(RV_SRLI, T1, rs, 0, 8);
	OP(RV_AND, T1, T1, T2, 0);
	OP(RV_OR, T0, T0, T1, 0);
	OP(RV_AND, T1, rs, T2, 0);
	OP(RV_SLLI, T1, T1, 0, 8);
	OP(RV_OR, rd, T0, T1, 0);
}

static void byte_swap(struct cg *g, const struct val *d, const struct val *a, uint32_t n, int sgn)
{
	if (n <= 4) {
		int ra = rw(g, a, 0, X_TP), rd = dr(d, 0, T0);
		rev_bytes(g, rd, ra, n, sgn);
		put(g, d, 0, rd);
		return;
	}
	/* 8 bytes: each word reversed, the words swapped */
	int ra = rw(g, a, 0, X_TP);
	rev_bytes(g, XG, ra, 4, 0);
	ra = rw(g, a, 1, X_TP);
	rev_bytes(g, T0, ra, 4, 0);
	put(g, d, 0, T0);
	put(g, d, 1, XG);
}

static void gen_cast(struct cg *g, const struct val *d, const struct val *a, const struct type *ft,
		     const struct type *tt)
{
	if ((ft && ft->kind == TY_FLOAT) || (tt && tt->kind == TY_FLOAT)) {
		unsupported(g, "f32 (no part of this backend has an FPU, CAPS.fpu32)");
		return;
	}
	uint32_t fs = ssize(ft), ts = ssize(tt);
	if (!fs || !ts)
		return;
	if (is_endian(ft) && fs > 1) {
		/* through the native integer of the source's width */
		if (fs == ts && !is_endian(tt)) {
			byte_swap(g, d, a, fs, thumb_is_signed(tt));
			return;
		}
		struct val nat;   /* the swapped value, native, of width fs: in gp (and t0) */
		memset(&nat, 0, sizeof nat);
		nat.kind = V_REG;
		nat.n = (uint8_t)(fs > 4 ? 2 : 1);
		if (fs > 4) {
			int ra = rw(g, a, 0, X_TP);
			rev_bytes(g, XG, ra, 4, 0);
			ra = rw(g, a, 1, X_TP);
			rev_bytes(g, T0, ra, 4, 0);
			nat.r[0] = T0;
			nat.r[1] = XG;
		} else {
			int ra = rw(g, a, 0, X_TP);
			rev_bytes(g, XG, ra, fs, 0);
			nat.r[0] = XG;
		}
		if (ts <= 4) {
			int rd = dr(d, 0, T0);
			rv_mv(g->T, T0, nat.r[0]);
			if (is_endian(tt) && ts > 1) {
				rv_mv(g->T, X_TP, T0);
				rev_bytes(g, T0, X_TP, ts, 0);
			} else if (ts < 4) {
				norm(g, T0, ts == 2 ? t_uint_bits(16) : t_uint_bits(8));
			}
			rv_mv(g->T, rd, T0);
			put(g, d, 0, rd);
		} else {
			if (fs <= 4) {
				put(g, d, 0, nat.r[0]);
				put(g, d, 1, X_ZERO);
			} else {
				put(g, d, 0, nat.r[0]);
				put(g, d, 1, nat.r[1]);
			}
		}
		return;
	}
	if (is_endian(tt) && ts > 1) {
		/* native of width ts (after the width change), then swapped */
		if (ts > 4) {
			if (fs > 4) {
				byte_swap(g, d, a, 8, 0);
				return;
			}
			/* widened: the low word becomes the high one, reversed */
			int ra = rw(g, a, 0, X_TP);
			if (thumb_is_signed(ft))
				OP(RV_SRAI, XG, ra, 0, 31);
			rev_bytes(g, T0, ra, 4, 0);
			put(g, d, 1, T0);
			put(g, d, 0, thumb_is_signed(ft) ? XG : X_ZERO);
			return;
		}
		int ra = rw(g, a, 0, X_TP), rd = dr(d, 0, T0);
		if (fs != ts && ts < 4) {
			norm_from(g, X_TP, ra, ts == 2 ? t_uint_bits(16) : t_uint_bits(8));
			ra = X_TP;
		}
		rev_bytes(g, rd, ra, ts, 0);
		put(g, d, 0, rd);
		return;
	}
	if (ts <= 4) {
		int ra = rw(g, a, 0, T0), rd = dr(d, 0, T0);
		int same_sign = thumb_is_signed(ft) == thumb_is_signed(tt) || (ft && ft->kind == TY_BOOL);
		if (ts < 4 && (ts < fs || !same_sign || fs > 4))
			norm_from(g, rd, ra, tt);
		else
			rv_mv(g->T, rd, ra);
		put(g, d, 0, rd);
		return;
	}
	if (fs > 4) {
		copy_val(g, d, a);
		return;
	}
	/* widening to 8 bytes: the high word 0 or the sign */
	int ra = rw(g, a, 0, T0);
	if (thumb_is_signed(ft)) {
		OP(RV_SRAI, T2, ra, 0, 31);
		put(g, d, 0, ra);
		put(g, d, 1, T2);
	} else {
		put(g, d, 0, ra);
		put(g, d, 1, X_ZERO);
	}
}

/* ---- addresses ----------------------------------------------------------------------- */

static int is_fat(const struct type *ref)
{
	const struct type *t = ref && ref->kind == TY_REF ? ref->a : NULL;
	return t && t->kind == TY_ARRAY && t->sub != ARR_FIXED && t->sub != ARR_CAP;
}

static int ref_space(const struct type *ref)
{
	int s = ref && ref->kind == TY_REF ? ir_space_of(ref->name) : IRS_NONE;
	return s == IRS_NONE ? IRS_RAM : s;
}

static struct type *pointee(const struct cg *g, const struct ir_opnd *o)
{
	if (o->kind != IRO_REG)
		return NULL;
	struct type *t = rty(g, o->reg);
	return t && t->kind == TY_REF ? t->a : NULL;
}

static uint32_t cap_prefix(const struct type *arr, uint32_t *pre)
{
	*pre = cap_len_size(arr->len);
	return align_up(*pre, arr->a->align);
}

static int is_niche(const struct type *t)
{
	return t && t->kind == TY_OPTION && t->a->kind == TY_REF;
}

static uint32_t field_off(struct type *t, const struct ir_insn *in)
{
	struct type *ft[256];
	uint32_t offs[256];
	type_layout(t);
	if (in->op == IR_FIELD) {
		uint32_t n = type_fields(t, ft, offs, 256);
		return in->k < n && offs[in->k] != UINT32_MAX ? offs[in->k] : 0;
	}
	if (t->kind == TY_OPTION || t->kind == TY_RESULT)
		return is_niche(t) ? 0 : align_up(1, t->align);
	int64_t tag;
	uint32_t ts, po;
	uint32_t n = type_variant(t, in->k, &tag, &ts, &po, ft, offs, 256);
	return po + (in->j < n ? offs[in->j] : 0);
}

static uint32_t tag_size(struct type *t)
{
	if (t->kind == TY_ENUM) {
		int64_t tag;
		uint32_t ts, po;
		struct type *ft[256];
		uint32_t offs[256];
		type_variant(t, 0, &tag, &ts, &po, ft, offs, 256);
		return ts;
	}
	return 1;
}

/* An address: base + off, base a register (a value's, sp, or a scratch). */
struct addr {
	int base;
	int32_t off;
	uint32_t align;
};

static int pending(const struct cg *g, const struct ir_opnd *o)
{
	return g->pa_reg && o->kind == IRO_REG && o->reg + 1 == g->pa_reg;
}

/* The address operand o holds (a folded one from the instruction before,
 * §6.2), its pointer loaded into s when it is spilled. */
static int abs_base(struct cg *g, uint32_t addr, int32_t *lo);

static struct addr addr_of(struct cg *g, const struct ir_opnd *o, int s)
{
	struct addr a;
	if (pending(g, o)) {
		a.base = g->pa_base;
		a.off = (int32_t)g->pa_off;
		a.align = g->pa_align;
		g->pa_reg = 0;
		return a;
	}
	struct val p = val_of(g, o, t_uint_bits(32));
	if (p.kind == V_IMM && s == T2 && o->kind == IRO_REG) {
		/* a static in SRAM (§6.2): t2's upper part and the offset */
		a.base = abs_base(g, (uint32_t)p.imm, &a.off);
		a.align = g->align[o->reg];
		return a;
	}
	a.base = rw(g, &p, 0, s);
	a.off = 0;
	a.align = o->kind == IRO_REG ? g->align[o->reg] : 4;
	return a;
}

/* Makes [off, off + len) of a reachable with 12-bit offsets: else the
 * address goes into s (a's own base when that is a scratch already). */
static void reach(struct cg *g, struct addr *a, uint32_t len, int s)
{
	if (rv_simm12(a->off) && rv_simm12((int64_t)a->off + len))
		return;
	if (a->base == T2 || a->base == X_TP)
		s = a->base;
	rv_addi(g->T, s, a->base, a->off, s == T1 ? T0 : T1);
	a->base = s;
	a->off = 0;
}

/* rd <- the n bytes (1, 2, 4) at a + off; rd is not t1. An access that
 * may be unaligned goes byte by byte (these cores trap on one). */
static void load_n(struct cg *g, const struct addr *a, uint32_t off, uint32_t n, int rd, int sgn)
{
	int32_t o = a->off + (int32_t)off;
	if (n == 1 || a->align >= n || (a->align >= 2 && n == 2)) {
		OP(n == 1 ? (sgn ? RV_LB : RV_LBU) : n == 2 ? (sgn ? RV_LH : RV_LHU) : RV_LW, rd, a->base, 0, o);
		return;
	}
	int acc = rd == a->base ? T0 : rd;
	assert(acc != T1 && a->base != T1);
	OP(RV_LBU, acc, a->base, 0, o);
	for (uint32_t i = 1; i < n; i++) {
		OP(i == n - 1 && sgn ? RV_LB : RV_LBU, T1, a->base, 0, o + (int32_t)i);
		OP(RV_SLLI, T1, T1, 0, 8 * i);
		OP(RV_OR, acc, acc, T1, 0);
	}
	rv_mv(g->T, rd, acc);
}

/* The n bytes (1..4) at a + off <- rv; rv is not t1. */
static void store_n(struct cg *g, const struct addr *a, uint32_t off, uint32_t n, int rv)
{
	int32_t o = a->off + (int32_t)off;
	if (n == 1 || (n == 2 && a->align >= 2) || (n == 4 && a->align >= 4)) {
		OP(n == 1 ? RV_SB : n == 2 ? RV_SH : RV_SW, 0, a->base, rv, o);
		return;
	}
	assert(rv != T1 && a->base != T1);
	if (n == 3 && a->align >= 2) {
		OP(RV_SH, 0, a->base, rv, o);
		OP(RV_SRLI, T1, rv, 0, 16);
		OP(RV_SB, 0, a->base, T1, o + 2);
		return;
	}
	if (n == 4 && a->align >= 2) {
		OP(RV_SH, 0, a->base, rv, o);
		OP(RV_SRLI, T1, rv, 0, 16);
		OP(RV_SH, 0, a->base, T1, o + 2);
		return;
	}
	OP(RV_SB, 0, a->base, rv, o);
	for (uint32_t i = 1; i < n; i++) {
		OP(RV_SRLI, T1, rv, 0, 8 * i);
		OP(RV_SB, 0, a->base, T1, o + (int32_t)i);
	}
}

/* An absolute address (an io register, a static in SRAM): its upper part
 * in t2, which keeps it for the accesses that follow (§6.9); *lo is the
 * 12-bit offset to add. */
static int abs_base(struct cg *g, uint32_t addr, int32_t *lo)
{
	struct rv32 *R = g->T->rvx;
	/* the Arm family's HAL and registers on a RISC-V part (docs/rv32.md §4):
	 * the private peripheral bus is a Cortex-M's own, no memory of an RV32
	 * core; only the enable words of IRQ_ENABLES have a meaning there */
	if (addr >= 0xE0000000u && addr < 0xE0100000u) {
		error_at(g->sp, "an access to 0x%08X, in the Cortex-M private peripheral bus (SysTick, the "
			 "NVIC, the SCB), is not supported by the RV32 backend: a RISC-V core has none", addr);
		g->T->errors++;
	}
	/* a static within 2 KiB of gp, the statics' base (§5) */
	if (R->gpbase && rv_simm12((int64_t)addr - R->gp)) {
		*lo = (int32_t)(addr - R->gp);
		return X_GP;
	}
	int32_t l = (int32_t)(addr << 20) >> 20;
	uint32_t hi = addr - (uint32_t)l;
	*lo = l;
	if (R->t2_known && R->t2_val == hi)
		return T2;
	rv_op(g->T, RV_LUI, T2, 0, 0, (int32_t)(hi >> 12));
	R->t2_known = 1;
	R->t2_val = hi;
	return T2;
}

static int space_ok(struct cg *g, int sp)
{
	if (sp == IRS_EEPROM || sp == IRS_MAPPED) {
		unsupported(g, sp == IRS_EEPROM ? "eeprom memory" : "mapped memory");
		return 0;
	}
	return 1;
}

/* ---- the controller's enable words (docs/rv32.md §4, docs/manifest.md §24) ------------ */

/* Is addr one of the manifest's enable words: 1 set, 2 clear; *w its number. */
static int irq_word(const struct cg *g, uint32_t addr, uint32_t *w)
{
	const struct mf_rvhal *rv = &g->T->m->rvhal;
	uint32_t n = (g->T->m->nvectors + 31u) / 32u;
	if (rv->irq_set && addr >= rv->irq_set && addr < rv->irq_set + 4 * n && !(addr & 3)) {
		*w = (addr - rv->irq_set) / 4;
		return 1;
	}
	if (rv->irq_clear && addr >= rv->irq_clear && addr < rv->irq_clear + 4 * n && !(addr & 3)) {
		*w = (addr - rv->irq_clear) / 4;
		return 2;
	}
	return 0;
}

/* A store of v to enable word w: Xh3irq's meiea, whose bits 31:16 are the
 * 16 interrupts of the window its low bits name, set by csrrs and cleared
 * by csrrc. */
static void irq_store(struct cg *g, int kind, uint32_t w, const struct val *v)
{
	int op = kind == 1 ? RV_CSRRS : RV_CSRRC;
	for (uint32_t h = 0; h < 2; h++) {
		uint32_t win = 2 * w + h;
		if (v->kind == V_IMM) {
			uint32_t half = (uint32_t)(v->imm >> (16 * h)) & 0xFFFF;
			if (!half)
				continue;
			rv_li(g->T, T1, half << 16 | win);
			rv_csr(g->T, op, X_ZERO, T1, RV_CSR_MEIEA, 0);
			continue;
		}
		int rv = rw(g, v, 0, T0);
		if (h == 0) {
			OP(RV_SLLI, T1, rv, 0, 16);
		} else {
			OP(RV_SRLI, T1, rv, 0, 16);
			OP(RV_SLLI, T1, T1, 0, 16);
		}
		if (win)
			OP(RV_ORI, T1, T1, 0, win);
		rv_csr(g->T, op, X_ZERO, T1, RV_CSR_MEIEA, 0);
	}
}

/* rd <- enable word w: the two windows read with csrrs of their index. */
static void irq_load(struct cg *g, uint32_t w, int rd)
{
	rv_li(g->T, T1, 2 * w + 1);
	rv_csr(g->T, RV_CSRRS, T1, T1, RV_CSR_MEIEA, 0);
	OP(RV_SRLI, T1, T1, 0, 16);
	OP(RV_SLLI, T1, T1, 0, 16);
	if (2 * w != 0) {
		rv_li(g->T, T0, 2 * w);
		rv_csr(g->T, RV_CSRRS, T0, T0, RV_CSR_MEIEA, 0);
	} else {
		rv_csr(g->T, RV_CSRRS, T0, X_ZERO, RV_CSR_MEIEA, 0);
	}
	OP(RV_SRLI, T0, T0, 0, 16);
	OP(RV_OR, rd, T0, T1, 0);
}

/* ---- loads and stores ------------------------------------------------------------------ */

static void gen_load(struct cg *g, const struct ir_insn *in)
{
	struct val d = dst_val(g, in);
	struct type *t = rty(g, in->dst);
	uint32_t n = ssize(t);
	int sgn = n < 4 && thumb_is_signed(t);
	if (in->space == IRS_IO || in->a[0].kind == IRO_IMM) {
		uint32_t w, addr = (uint32_t)in->a[0].imm;
		int rd = dr(&d, 0, T0);
		if (irq_word(g, addr, &w)) {
			irq_load(g, w, rd);
			put(g, &d, 0, rd);
			return;
		}
		int32_t lo;
		int b = abs_base(g, addr, &lo);
		uint32_t wn = n > 4 ? 4 : n;
		OP(wn == 1 ? (sgn ? RV_LB : RV_LBU) : wn == 2 ? (sgn ? RV_LH : RV_LHU) : RV_LW, rd, b, 0, lo);
		put(g, &d, 0, rd);
		return;
	}
	if (!space_ok(g, in->space))
		return;
	struct addr a = addr_of(g, &in->a[0], T2);
	if (d.kind == V_NONE)
		return;
	if (n > 4) {
		reach(g, &a, 8, T2);
		int r0 = dr(&d, 0, T0), r1 = d.kind == V_REG ? d.r[1] : T0;
		if (d.kind == V_REG && r0 == a.base) {
			load_n(g, &a, 4, 4, r1, 0);
			load_n(g, &a, 0, 4, r0, 0);
			return;
		}
		load_n(g, &a, 0, 4, r0, 0);
		put(g, &d, 0, r0);
		load_n(g, &a, 4, 4, r1, 0);
		put(g, &d, 1, r1);
		return;
	}
	reach(g, &a, n, T2);
	int rd = dr(&d, 0, T0);
	load_n(g, &a, 0, n, rd, sgn);
	put(g, &d, 0, rd);
}

static void gen_store(struct cg *g, const struct ir_insn *in)
{
	struct type *t = otype(g, &in->a[1], NULL);
	if (!t && in->a[0].kind == IRO_REG)
		t = pointee(g, &in->a[0]);
	if (in->space == IRS_IO || in->a[0].kind == IRO_IMM) {
		const struct mf_reg *mr = in->name ? manifest_reg(g->T->m, in->name) : NULL;
		uint32_t n = mr ? mr->size : t ? ssize(t) : 4, w, addr = (uint32_t)in->a[0].imm;
		struct val v = val_of(g, &in->a[1], t ? t : t_uint_bits(32));
		int kind = irq_word(g, addr, &w);
		if (kind) {
			irq_store(g, kind, w, &v);
			return;
		}
		int rv = rw(g, &v, 0, T0);
		int32_t lo;
		int b = abs_base(g, addr, &lo);
		OP(n == 1 ? RV_SB : n == 2 ? RV_SH : RV_SW, 0, b, rv, lo);
		return;
	}
	if (!space_ok(g, in->space))
		return;
	uint32_t n = ssize(t);
	struct val v = val_of(g, &in->a[1], t);
	struct addr a = addr_of(g, &in->a[0], T2);
	reach(g, &a, n > 4 ? 8 : n, T2);
	for (uint32_t w = 0; w < (n > 4 ? 2u : 1u); w++) {
		int rv = rw(g, &v, (int)w, T0);
		store_n(g, &a, 4 * w, n > 4 ? 4 : n, rv);
	}
}

/* ---- calls ---------------------------------------------------------------------------- */

enum { PM_REG, PM_IND, PM_SP, PM_IMM, PM_SPADDR };

struct pm {
	int dst;
	int kind;        /* PM_REG: src; PM_IND: the word at src + off; PM_SP: the word at sp + off;
			  * PM_IMM: imm; PM_SPADDR: sp + off */
	int src;
	uint32_t off;
	uint32_t imm;
	int done;
};

/* The parallel move of words into registers (docs/rv32.md §5): the moves
 * that read registers first, in an order that reads each before it is
 * written, cycles broken through t0 (t1, t2); then the loads, addresses
 * and constants. */
static void pmove(struct cg *g, struct pm *m, int n)
{
	struct thumb *T = g->T;
	const int temps[] = {T0, T1, T2, X_TP, XG};
	int left = 0;
	for (int i = 0; i < n; i++) {
		m[i].done = m[i].kind == PM_REG && m[i].dst == m[i].src;
		left += !m[i].done && (m[i].kind == PM_REG || m[i].kind == PM_IND);
	}
	while (left) {
		int progress = 0;
		for (int i = 0; i < n; i++) {
			if (m[i].done || (m[i].kind != PM_REG && m[i].kind != PM_IND))
				continue;
			int blocked = 0;
			for (int j = 0; j < n && !blocked; j++)
				blocked = j != i && !m[j].done && (m[j].kind == PM_REG || m[j].kind == PM_IND) &&
					  m[j].src == m[i].dst;
			if (blocked)
				continue;
			if (m[i].kind == PM_REG)
				rv_mv(T, m[i].dst, m[i].src);
			else
				rv_op(T, RV_LW, m[i].dst, m[i].src, 0, (int32_t)m[i].off);
			m[i].done = 1;
			left--;
			progress = 1;
		}
		if (progress)
			continue;
		/* a cycle: one source into a scratch register */
		int k = 0;
		while (m[k].done || (m[k].kind != PM_REG && m[k].kind != PM_IND))
			k++;
		int s = m[k].src, tmp = -1;
		for (size_t q = 0; q < sizeof temps / sizeof *temps && tmp < 0; q++) {
			int busy = 0;
			for (int j = 0; j < n; j++)
				busy |= !m[j].done && (m[j].kind == PM_REG || m[j].kind == PM_IND) && m[j].src == temps[q];
			if (!busy)
				tmp = temps[q];
		}
		assert(tmp >= 0);
		rv_mv(T, tmp, s);
		for (int j = 0; j < n; j++)
			if (!m[j].done && (m[j].kind == PM_REG || m[j].kind == PM_IND) && m[j].src == s)
				m[j].src = tmp;
	}
	for (int i = 0; i < n; i++) {
		if (m[i].done)
			continue;
		if (m[i].kind == PM_SP)
			sp_load(g, m[i].dst, m[i].off);
		else if (m[i].kind == PM_IMM)
			rv_li(T, m[i].dst, m[i].imm);
		else if (m[i].kind == PM_SPADDR)
			sp_addr(g, m[i].dst, m[i].off);
	}
}

/* Adds the moves of `words` words of v into registers base, base + 1. */
static int pm_add(struct pm *m, int k, const struct val *v, uint32_t words, int base)
{
	for (uint32_t w = 0; w < words; w++) {
		struct pm *x = &m[k++];
		memset(x, 0, sizeof *x);
		x->dst = base + (int)w;
		if (w >= v->n) {
			x->kind = PM_IMM;
			x->imm = 0;
			continue;
		}
		switch (v->kind) {
		case V_REG:
			x->kind = PM_REG;
			x->src = v->r[w];
			break;
		case V_STACK:
			x->kind = PM_SP;
			x->off = v->off + 4 * w;
			break;
		default:
			x->kind = PM_IMM;
			x->imm = (uint32_t)(v->imm >> (32 * w));
			break;
		}
	}
	return k;
}

/* d <- a0 (a1). */
static void from_a0(struct cg *g, const struct val *d)
{
	if (d->kind == V_NONE)
		return;
	if (d->kind == V_REG) {
		struct pm m[2];
		struct val r;
		memset(&r, 0, sizeof r);
		r.kind = V_REG;
		r.n = d->n;
		r.r[0] = X_A0;
		r.r[1] = X_A1;
		int k = 0;
		for (int w = 0; w < d->n; w++) {
			struct val rw_ = word_of(&r, w);
			k = pm_add(m, k, &rw_, 1, d->r[w]);
		}
		pmove(g, m, k);
		return;
	}
	for (int w = 0; w < d->n; w++)
		put(g, d, w, X_A0 + w);
}

/* A call of a helper with its arguments' words in a0.. and its result in
 * a0 (a1). */
static void call_helper(struct cg *g, int id, const struct val *ops, const uint32_t *words, uint32_t nops)
{
	assert(rv_calllike(g->T, g->f, cur_insn(g)));
	struct pm m[8];
	int k = 0, reg = X_A0;
	for (uint32_t i = 0; i < nops; i++) {
		k = pm_add(m, k, &ops[i], words[i], reg);
		reg += (int)words[i];
	}
	pmove(g, m, k);
	rv_call(g->T, rv_helper(g->T, id));
}

/* Copies n bytes from src to dst, both of the given alignment, inline:
 * the data through t0. */
static void copy_inline(struct cg *g, const struct addr *dst, const struct addr *src, uint32_t n)
{
	uint32_t al = dst->align < src->align ? dst->align : src->align;
	for (uint32_t o = 0; o < n;) {
		uint32_t step = n - o >= 4 && al >= 4 ? 4 : n - o >= 2 && al >= 2 ? 2 : 1;
		int op = step == 4 ? RV_LW : step == 2 ? RV_LHU : RV_LBU;
		OP(op, T0, src->base, 0, src->off + (int32_t)o);
		OP(step == 4 ? RV_SW : step == 2 ? RV_SH : RV_SB, 0, dst->base, T0, dst->off + (int32_t)o);
		o += step;
	}
}

/* Copies an aggregate of n bytes at address p (alignment al) into the
 * frame at sp + off, before a call: inline up to 32 bytes, else a loop
 * over t1 (the source), t2 (the destination) and ra (the source's end; a
 * function that calls has saved it). */
static void copy_to_frame(struct cg *g, const struct val *p, uint32_t al, uint32_t off, uint32_t n)
{
	struct thumb *T = g->T;
	struct addr src, dst;
	src.base = rw(g, p, 0, T1);
	src.off = 0;
	src.align = al;
	dst.base = X_SP;
	dst.off = (int32_t)off;
	dst.align = 4;
	uint32_t step = al >= 4 ? 4 : 1;
	if (n <= 32 || n / step <= 8) {
		reach(g, &dst, n, T2);
		copy_inline(g, &dst, &src, n);
		return;
	}
	uint32_t whole = n / step * step;
	rv_mv(T, T1, src.base);
	sp_addr(g, T2, off);
	rv_addi(T, X_RA, T1, (int32_t)whole, T0);
	uint32_t l = thumb_label(T);
	rv_place(T, l);
	OP(step == 4 ? RV_LW : RV_LBU, T0, T1, 0, 0);
	OP(step == 4 ? RV_SW : RV_SB, 0, T2, T0, 0);
	OP(RV_ADDI, T1, T1, 0, step);
	OP(RV_ADDI, T2, T2, 0, step);
	rv_b(T, RV_BNE, T1, X_RA, l);
	thumb_loop_mark(T, l, whole / step, 0);
	for (uint32_t o = whole; o < n; o++) {
		OP(RV_LBU, T0, T1, 0, (int32_t)(o - whole));
		OP(RV_SB, 0, T2, T0, (int32_t)(o - whole));
	}
}

static void gen_memcpy(struct cg *g, const struct ir_insn *in)
{
	struct type *t = in->ty;
	if (type_layout(t) != 0)
		return;
	uint32_t n = t->size;
	if (!space_ok(g, in->space) || !n)
		return;
	if (rv_calllike(g->T, g->f, in)) {
		struct val ops[3] = {val_of(g, &in->a[0], t_uint_bits(32)), val_of(g, &in->a[1], t_uint_bits(32)),
				     val_imm(n, 1)};
		uint32_t w[3] = {1, 1, 1};
		if (pending(g, &in->a[0]) || pending(g, &in->a[1])) {
			/* a folded address: made whole first, in t2 */
			int k = pending(g, &in->a[0]) ? 0 : 1;
			struct addr a = addr_of(g, &in->a[k], T2);
			rv_addi(g->T, T2, a.base, a.off, T1);
			memset(&ops[k], 0, sizeof ops[k]);
			ops[k].kind = V_REG;
			ops[k].n = 1;
			ops[k].r[0] = T2;
		}
		call_helper(g, RH_MEMCPY, ops, w, 3);
		return;
	}
	int p1 = pending(g, &in->a[1]);
	struct addr dst = addr_of(g, &in->a[0], p1 ? X_TP : T2);
	struct addr src = addr_of(g, &in->a[1], X_TP);
	reach(g, &dst, n, p1 ? X_TP : T2);
	reach(g, &src, n, X_TP);
	copy_inline(g, &dst, &src, n);
}

static void trap_call(struct cg *g, int reason)
{
	struct thumb *T = g->T;
	struct thumb_mi *m = rv_call(T, rv_trap_stub(T, reason));
	m->flags = 1;   /* never c.jal: the handler reads ra - 4 */
	if (T->nsites == T->capsites) {
		uint32_t cap = T->capsites ? 2 * T->capsites : 16;
		struct thumb_trap_site *ns = arena_alloc(T->a, cap * sizeof *ns);
		if (T->nsites)
			memcpy(ns, T->sites, T->nsites * sizeof *ns);
		T->sites = ns;
		T->capsites = cap;
	}
	T->sites[T->nsites] = (struct thumb_trap_site){0, (uint8_t)reason, g->sp};
	T->nsites++;
	m->site = T->nsites;
}

static void gen_call(struct cg *g, const struct ir_insn *in)
{
	struct thumb *T = g->T;
	const struct rv32 *R = T->rvx;
	struct ir_func *cf = in->callee;
	const struct rv_abi *ca = &R->abi[cf->mark];
	const uint8_t *used = T->pused[cf->mark];
	uint32_t po = cf->sret ? 1 : 0;
	/* 1. aggregates: a copy in the call temporaries, whose address (by
	 *    reference) or words (up to two) are passed */
	uint32_t ct = g->outgoing, ctoff[IR_MAX_ARGS + 1];
	for (uint32_t k = 0; k < in->n && k + po < ca->np; k++) {
		uint32_t j = k + po;
		ctoff[j] = UINT32_MAX;
		if (!ca->words[j] || !(cf->byval && cf->byval[j]) || !used[j])
			continue;
		struct val p = val_of(g, &in->a[k], t_uint_bits(32));
		uint32_t al = in->a[k].kind == IRO_REG ? g->align[in->a[k].reg] : 4;
		ctoff[j] = ct;
		if (pending(g, &in->a[k])) {
			struct addr a = addr_of(g, &in->a[k], T1);
			rv_addi(T, T1, a.base, a.off, T0);
			memset(&p, 0, sizeof p);
			p.kind = V_REG;
			p.n = 1;
			p.r[0] = T1;
			al = a.align;
		}
		copy_to_frame(g, &p, al, ct, ca->size[j]);
		ct += align_up(ca->size[j], 8);
	}
	/* 2. the stacked words */
	for (uint32_t k = 0; k < in->n && k + po < ca->np; k++) {
		uint32_t j = k + po;
		uint32_t nst = ca->words[j] - (ca->reg[j] >= 0 ? ca->nreg[j] : 0);
		if (!ca->words[j] || !nst || !used[j])
			continue;
		uint32_t first = ca->words[j] - nst;
		for (uint32_t w = first; w < ca->words[j]; w++) {
			uint32_t to = ca->off[j] + 4 * (w - first);
			if (ctoff[j] != UINT32_MAX && ca->byref[j]) {
				sp_addr(g, T0, ctoff[j]);
				sp_store(g, T0, to);
			} else if (ctoff[j] != UINT32_MAX) {
				sp_load(g, T0, ctoff[j] + 4 * w);
				sp_store(g, T0, to);
			} else {
				struct val v = val_of(g, &in->a[k], otype(g, &in->a[k], cf->regs[j].ty));
				int r = rw(g, &v, (int)w, T0);
				sp_store(g, r, to);
			}
		}
	}
	/* 3. the words in registers, at once */
	struct pm m[IR_MAX_ARGS + 2];
	int nm = 0;
	if (ca->sret_reg && in->sret != IR_NONE) {
		struct val s = val_reg(g, in->sret);
		nm = pm_add(m, nm, &s, 1, X_A0);
	}
	for (uint32_t k = 0; k < in->n && k + po < ca->np; k++) {
		uint32_t j = k + po;
		if (!ca->words[j] || ca->reg[j] < 0 || !used[j])
			continue;
		if (ctoff[j] != UINT32_MAX) {
			for (uint32_t w = 0; w < ca->nreg[j]; w++) {
				struct pm *x = &m[nm++];
				memset(x, 0, sizeof *x);
				x->dst = ca->reg[j] + (int)w;
				x->kind = ca->byref[j] ? PM_SPADDR : PM_SP;
				x->off = ctoff[j] + (ca->byref[j] ? 0 : 4 * w);
			}
			continue;
		}
		struct val v = val_of(g, &in->a[k], otype(g, &in->a[k], cf->regs[j].ty));
		nm = pm_add(m, nm, &v, ca->nreg[j], ca->reg[j]);
	}
	pmove(g, m, nm);
	rv_call(T, T->fn_sym[cf->mark]);
	/* 4. the result */
	if (ca->retagg && in->sret != IR_NONE) {
		struct val s = val_reg(g, in->sret);
		struct addr a;
		a.base = rw(g, &s, 0, T2);
		a.off = 0;
		a.align = g->align[in->sret];
		uint32_t n = ca->retsize;
		if (n)
			store_n(g, &a, 0, n > 4 ? 4 : n, X_A0);
		if (n > 4)
			store_n(g, &a, 4, n - 4, X_A1);
		return;
	}
	struct val d = dst_val(g, in);
	if (ca->ret)
		from_a0(g, &d);
}

/* The entry: parameters from where they arrive to where they live. */
void rv_gen_entry(struct cg *g)
{
	struct thumb *T = g->T;
	const struct rv32 *R = T->rvx;
	const struct ir_func *f = g->f;
	const struct rv_abi *fa = &R->abi[f->mark];
	const uint8_t *used = T->pused[f->mark];
	struct pm m[2 * (IR_MAX_ARGS + 2)];
	int nm = 0;
	g->pos = 0;
	g->cur_block = 0;
	uint32_t in_base = g->frame;   /* the caller's argument area */
	for (uint32_t j = 0; j < fa->np && j < f->nregs; j++) {
		struct val l = val_reg(g, j);
		int byval = f->byval && f->byval[j] && !fa->byref[j];
		if (j == 0 && f->sret && fa->retagg) {
			/* the result is built in the frame's result slot */
			if (l.kind == V_REG) {
				struct pm *x = &m[nm++];
				memset(x, 0, sizeof *x);
				x->dst = l.r[0];
				x->kind = PM_SPADDR;
				x->off = g->res_slot;
			} else if (l.kind == V_STACK) {
				sp_addr(g, T0, g->res_slot);
				sp_store(g, T0, l.off);
			}
			continue;
		}
		if (!fa->words[j])
			continue;
		uint32_t nreg = fa->reg[j] >= 0 ? fa->nreg[j] : 0;
		if (byval) {
			uint32_t at;   /* where the aggregate is */
			if (nreg) {
				at = g->psave[j];
				for (uint32_t w = 0; w < nreg; w++)
					sp_store(g, fa->reg[j] + (int)w, at + 4 * w);
				for (uint32_t w = nreg; w < fa->words[j]; w++) {
					sp_load(g, T0, in_base + fa->off[j] + 4 * (w - nreg));
					sp_store(g, T0, at + 4 * w);
				}
			} else {
				at = in_base + fa->off[j];
			}
			if (l.kind == V_REG) {
				struct pm *x = &m[nm++];
				memset(x, 0, sizeof *x);
				x->dst = l.r[0];
				x->kind = PM_SPADDR;
				x->off = at;
			} else if (l.kind == V_STACK && (j >= f->nparams || used[j])) {
				sp_addr(g, T0, at);
				sp_store(g, T0, l.off);
			}
			continue;
		}
		if (l.kind == V_NONE || (j < f->nparams && !used[j]))
			continue;
		for (uint32_t w = 0; w < fa->words[j] && w < l.n; w++) {
			if (w < nreg) {
				int src = fa->reg[j] + (int)w;
				if (l.kind == V_REG) {
					struct pm *x = &m[nm++];
					memset(x, 0, sizeof *x);
					x->dst = l.r[w];
					x->kind = PM_REG;
					x->src = src;
				} else {
					sp_store(g, src, l.off + 4 * w);
				}
				continue;
			}
			uint32_t from = in_base + fa->off[j] + 4 * (w - nreg);
			if (l.kind == V_REG) {
				struct pm *x = &m[nm++];
				memset(x, 0, sizeof *x);
				x->dst = l.r[w];
				x->kind = PM_SP;
				x->off = from;
			} else {
				sp_load(g, T0, from);
				sp_store(g, T0, l.off + 4 * w);
			}
		}
	}
	pmove(g, m, nm);
}

/* ---- checks --------------------------------------------------------------------------- */

static void trap_unless_br(struct cg *g, int op, int ra, int rb, int reason)
{
	uint32_t ok = thumb_label(g->T);
	rv_b(g->T, op, ra, rb, ok);
	trap_call(g, reason);
	rv_place(g->T, ok);
}

/* a op b (add or sub) of type t with its overflow check: traps when the
 * result leaves t's range; the result goes to d when d is not NULL. */
static void checked_arith(struct cg *g, int op, const struct type *t, const struct val *a,
			  const struct val *b, const struct val *d, int reason)
{
	uint32_t n = ssize(t);
	int sgn = thumb_is_signed(t);
	if (n > 4) {
		if (!sgn && op == IR_SUB) {
			/* a - b borrows when a < b */
			uint32_t ok = thumb_label(g->T);
			cmp_br(g, IR_GE, t, *a, *b, ok);
			trap_call(g, reason);
			rv_place(g->T, ok);
			if (d)
				bin64(g, IR_SUB, d, a, b);
			return;
		}
		/* the low words and their carry or borrow (t2), then the high
		 * words: the sum's sign against the operands', or its carry */
		int ra = rw(g, a, 0, T0), rb = rw(g, b, 0, T1);
		if (op == IR_ADD) {
			OP(RV_ADD, T0, ra, rb, 0);
			OP(RV_SLTU, T2, T0, rb, 0);
		} else {
			OP(RV_SLTU, T2, ra, rb, 0);
			OP(RV_SUB, T0, ra, rb, 0);
		}
		rv_mv(g->T, XG, T0);   /* the low word, kept for d */
		ra = rw(g, a, 1, T0);
		rb = rw(g, b, 1, T1);
		if (sgn) {
			OP(op == IR_ADD ? RV_ADD : RV_SUB, X_TP, ra, rb, 0);
			OP(op == IR_ADD ? RV_ADD : RV_SUB, X_TP, X_TP, T2, 0);
			/* add: overflow when a and b agree in sign and the sum does
			 * not; sub: when they differ and the difference's is not a's */
			OP(RV_XOR, T2, X_TP, ra, 0);
			OP(RV_XOR, T1, op == IR_ADD ? X_TP : ra, rb, 0);
			OP(RV_AND, T2, T2, T1, 0);
			trap_unless_br(g, RV_BGE, T2, X_ZERO, reason);
		} else {
			OP(RV_ADD, X_TP, ra, rb, 0);
			OP(RV_SLTU, T1, X_TP, rb, 0);
			OP(RV_ADD, X_TP, X_TP, T2, 0);
			OP(RV_SLTU, T2, X_TP, T2, 0);
			OP(RV_OR, T1, T1, T2, 0);
			trap_unless_br(g, RV_BEQ, T1, X_ZERO, reason);
		}
		if (d)
			put2(g, d, XG, X_TP);
		return;
	}
	int ra = rw(g, a, 0, T0), rb = rw(g, b, 0, T1);
	/* the result in tp: both operands stay as they were for the test */
	int r = X_TP;
	if (b->kind == V_IMM && rv_simm12(op == IR_ADD ? (int32_t)b->imm : -(int64_t)(int32_t)b->imm))
		OP(RV_ADDI, r, ra, 0, op == IR_ADD ? (int32_t)b->imm : -(int32_t)b->imm);
	else
		OP(op == IR_ADD ? RV_ADD : RV_SUB, r, ra, rb, 0);
	if (n == 4 && !sgn) {
		if (op == IR_ADD)
			trap_unless_br(g, RV_BGEU, r, rb == X_ZERO ? ra : rb, reason);   /* no carry: sum >= b */
		else
			trap_unless_br(g, RV_BGEU, ra, rb, reason);                    /* no borrow: a >= b */
	} else if (n == 4) {
		/* add: (b < 0) == (sum < a); sub: (b < 0) == (a < diff) */
		if (op == IR_ADD)
			OP(RV_SLT, T2, r, ra, 0);
		else
			OP(RV_SLT, T2, ra, r, 0);
		if (b->kind == V_IMM) {
			if ((int32_t)b->imm < 0)
				trap_unless_br(g, RV_BNE, T2, X_ZERO, reason);
			else
				trap_unless_br(g, RV_BEQ, T2, X_ZERO, reason);
		} else {
			OP(RV_SLT, T1, rb, X_ZERO, 0);
			trap_unless_br(g, RV_BEQ, T2, T1, reason);
		}
	} else if (!sgn) {
		/* narrower: the 32-bit result against the type's range */
		if (op == IR_SUB) {
			trap_unless_br(g, RV_BGE, r, X_ZERO, reason);
		} else {
			OP(RV_SRLI, T2, r, 0, 8 * n);
			trap_unless_br(g, RV_BEQ, T2, X_ZERO, reason);
		}
	} else {
		norm_from(g, T2, r, t);
		trap_unless_br(g, RV_BEQ, T2, r, reason);
	}
	if (d)
		put(g, d, 0, r);
}

/* Is the product a * b outside type t? Leaves "it fits" as a branch
 * condition: *op, *r1, *r2 (the branch that holds when it fits). */
static void mul_fits(struct cg *g, const struct type *t, const struct val *a, const struct val *b, int *op,
		     int *r1, int *r2)
{
	const struct rv32 *R = g->T->rvx;
	uint32_t n = ssize(t);
	int sgn = thumb_is_signed(t);
	if (n > 4) {
		struct val ops[2] = {*a, *b};
		uint32_t w[2] = {2, 2};
		call_helper(g, sgn ? RH_OVF_SMUL64 : RH_OVF_UMUL64, ops, w, 2);
		*op = RV_BEQ, *r1 = X_A0, *r2 = X_ZERO;
		return;
	}
	if (!R->m) {
		/* the 64-bit product of the operands, extended to pairs */
		struct val ops[2] = {*a, *b};
		struct pm m[4];
		int k = pm_add(m, 0, &ops[0], 1, X_A0);
		k = pm_add(m, k, &ops[1], 1, X_A2);
		assert(rv_calllike(g->T, g->f, cur_insn(g)));
		pmove(g, m, k);
		if (sgn) {
			OP(RV_SRAI, X_A1, X_A0, 0, 31);
			OP(RV_SRAI, X_A3, X_A2, 0, 31);
		} else {
			OP(RV_ADDI, X_A1, X_ZERO, 0, 0);
			OP(RV_ADDI, X_A3, X_ZERO, 0, 0);
		}
		rv_call(g->T, rv_helper(g->T, RH_MUL64));
		if (n < 4) {
			if (sgn) {
				norm_from(g, T0, X_A0, t);
				*op = RV_BEQ, *r1 = T0, *r2 = X_A0;
			} else {
				OP(RV_SRLI, T0, X_A0, 0, 8 * n);
				*op = RV_BEQ, *r1 = T0, *r2 = X_ZERO;
			}
		} else if (sgn) {
			OP(RV_SRAI, T0, X_A0, 0, 31);
			*op = RV_BEQ, *r1 = T0, *r2 = X_A1;
		} else {
			*op = RV_BEQ, *r1 = X_A1, *r2 = X_ZERO;
		}
		return;
	}
	int ra = rw(g, a, 0, T0), rb = rw(g, b, 0, T1);
	if (n < 4) {
		OP(RV_MUL, T0, ra, rb, 0);
		if (sgn) {
			norm_from(g, T1, T0, t);
			*op = RV_BEQ, *r1 = T1, *r2 = T0;
		} else {
			OP(RV_SRLI, T1, T0, 0, 8 * n);
			*op = RV_BEQ, *r1 = T1, *r2 = X_ZERO;
		}
	} else if (sgn) {
		OP(RV_MULH, T2, ra, rb, 0);
		OP(RV_MUL, T0, ra, rb, 0);
		OP(RV_SRAI, T0, T0, 0, 31);
		*op = RV_BEQ, *r1 = T2, *r2 = T0;
	} else {
		OP(RV_MULHU, T2, ra, rb, 0);
		*op = RV_BEQ, *r1 = T2, *r2 = X_ZERO;
	}
}

static void gen_check(struct cg *g, const struct ir_insn *in)
{
	struct thumb *T = g->T;
	struct type *t = in->ty;
	uint32_t n = t ? ssize(t) : 4;
	int sgn = thumb_is_signed(t);
	switch (in->op) {
	case IR_CHECK_ADD: case IR_CHECK_SUB: {
		struct val a = val_of(g, &in->a[0], t), b = val_of(g, &in->a[1], t);
		checked_arith(g, in->op == IR_CHECK_ADD ? IR_ADD : IR_SUB, t, &a, &b, NULL, in->aux);
		break;
	}
	case IR_CHECK_MUL: {
		struct val a = val_of(g, &in->a[0], t), b = val_of(g, &in->a[1], t);
		int op, r1, r2;
		mul_fits(g, t, &a, &b, &op, &r1, &r2);
		trap_unless_br(g, op, r1, r2, in->aux);
		break;
	}
	case IR_CHECK_DIV: {
		struct val a = val_of(g, &in->a[0], t), b = val_of(g, &in->a[1], t);
		uint64_t m1 = n >= 8 ? ~0ull : (1ull << (8 * n)) - 1;
		if (b.kind != V_IMM) {
			if (n > 4) {
				int rl = rw(g, &b, 0, T0), rh = rw(g, &b, 1, T1);
				OP(RV_OR, T0, rl, rh, 0);
				trap_unless_br(g, RV_BNE, T0, X_ZERO, in->aux);
			} else {
				int rb = rw(g, &b, 0, T0);
				trap_unless_br(g, RV_BNE, rb, X_ZERO, in->aux);
			}
		} else if (!(b.imm & m1)) {
			trap_call(g, in->aux);
		}
		if (!sgn)
			break;
		uint64_t all = n >= 8 ? ~0ull : 0xffffffffull, min = n >= 8 ? 1ull << 63 : norm_imm((m1 >> 1) + 1, t);
		if ((b.kind == V_IMM && (b.imm & m1) != (m1 & all)) || (a.kind == V_IMM && a.imm != min))
			break;
		uint32_t okl = thumb_label(T);
		if (b.kind != V_IMM)
			cmp_br(g, IR_NE, t, b, val_imm(all, n > 4 ? 2 : 1), okl);
		if (a.kind != V_IMM)
			cmp_br(g, IR_NE, t, a, val_imm(min, n > 4 ? 2 : 1), okl);
		trap_call(g, in->aux);
		rv_place(T, okl);
		break;
	}
	case IR_CHECK_NEG: {
		if (!sgn)
			break;
		struct val a = val_of(g, &in->a[0], t);
		uint64_t m1 = n >= 8 ? ~0ull : (1ull << (8 * n)) - 1;
		uint64_t min = n >= 8 ? 1ull << 63 : norm_imm((m1 >> 1) + 1, t);
		uint32_t ok = thumb_label(T);
		cmp_br(g, IR_NE, t, a, val_imm(min, n > 4 ? 2 : 1), ok);
		trap_call(g, in->aux);
		rv_place(T, ok);
		break;
	}
	case IR_CHECK_SHIFT: {
		struct type *nt = otype(g, &in->a[0], t);
		struct val a = val_of(g, &in->a[0], nt), w = val_imm(8 * n, nwords(nt));
		uint32_t ok = thumb_label(T);
		cmp_br(g, IR_LT, nwords(nt) > 1 ? t_uint_bits(64) : t_uint_bits(32), a, w, ok);
		trap_call(g, in->aux);
		rv_place(T, ok);
		break;
	}
	default: {   /* check_lt, check_le: unsigned, on usize */
		struct val a = val_of(g, &in->a[0], t_uint_bits(32)), b = val_of(g, &in->a[1], t_uint_bits(32));
		uint32_t ok = thumb_label(T);
		cmp_br(g, in->op == IR_CHECK_LT ? IR_LT : IR_LE, t_uint_bits(32), a, b, ok);
		trap_call(g, in->aux);
		rv_place(T, ok);
		break;
	}
	}
}

/* Is in an add, sub or mul whose check came right before it on the same
 * operands? */
static int checked_before(const struct cg *g, const struct ir_insn *in, uint32_t b, uint32_t i)
{
	if (i == 0)
		return 0;
	const struct ir_insn *c = &g->f->blocks[b].ins[i - 1];
	int want = in->op == IR_ADD ? IR_CHECK_ADD : in->op == IR_SUB ? IR_CHECK_SUB : IR_CHECK_MUL;
	if (c->op != want || c->n < 2 || in->n < 2)
		return 0;
	for (int k = 0; k < 2; k++) {
		if (c->a[k].kind != in->a[k].kind)
			return 0;
		if (c->a[k].kind == IRO_REG ? c->a[k].reg != in->a[k].reg : c->a[k].imm != in->a[k].imm)
			return 0;
	}
	return 1;
}

/* A check_add/check_sub right before the add/sub it guards, on the same
 * operands: computed once, into the destination. 1 when both were emitted. */
static int fuse_check(struct cg *g, uint32_t b, uint32_t i)
{
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *c = &bl->ins[i];
	if (i + 1 >= bl->n || (c->op != IR_CHECK_ADD && c->op != IR_CHECK_SUB))
		return 0;
	const struct ir_insn *x = &bl->ins[i + 1];
	if (x->op != (c->op == IR_CHECK_ADD ? IR_ADD : IR_SUB) || !checked_before(g, x, b, i + 1) || x->dst == IR_NONE)
		return 0;
	struct type *t = c->ty;
	if (!t || ssize(rty(g, x->dst)) != ssize(t))
		return 0;
	struct val a = val_of(g, &c->a[0], t), bb = val_of(g, &c->a[1], t), d = dst_val(g, x);
	if (d.kind == V_NONE)
		return 0;
	checked_arith(g, x->op, t, &a, &bb, &d, c->aux);
	return 1;
}

/* ---- field_rmw -------------------------------------------------------------------------- */

static const struct mf_reg *reg_at(const struct manifest *m, uint32_t addr)
{
	uint32_t lo = 0, hi = m->nregs;
	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;
		if (m->regs[mid].addr < addr)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < m->nregs && m->regs[lo].addr == addr ? &m->regs[lo] : NULL;
}

/* Does writing back the value read leave every bit outside keep | mask
 * alone (no w1c or w1t field among them)? */
static int rmw_bic_safe(const struct mf_reg *r, uint32_t keep, uint32_t mask)
{
	if (!r || !r->decl || !r->decl->reg)
		return 0;
	const struct reg_info *ri = r->decl->reg;
	if (!ri->n)
		return ri->access != RA_W1C && ri->access != RA_W1T;
	for (uint32_t k = 0; k < ri->n; k++) {
		const struct reg_field *fl = &ri->f[k];
		uint32_t bits = (fl->width >= 32 ? 0xffffffffu : ((1u << fl->width) - 1)) << fl->lsb;
		if (!(bits & ~(keep | mask)))
			continue;
		if (fl->access == RA_W1C || fl->access == RA_W1T)
			return 0;
	}
	return 1;
}

/* rd <- rs & k, or rs | k, with whatever instruction is shortest. */
static void and_or_imm(struct cg *g, int op, int rd, int rs, uint32_t k)
{
	struct val d, a, b = val_imm(k, 1);
	memset(&d, 0, sizeof d);
	d.kind = V_REG;
	d.n = 1;
	d.r[0] = (uint8_t)rd;
	a = d;
	a.r[0] = (uint8_t)rs;
	int r = bin32(g, op, &d, &a, &b);
	rv_mv(g->T, rd, r);
}

static void gen_field_rmw(struct cg *g, const struct ir_insn *in)
{
	struct thumb *T = g->T;
	const struct rv32 *R = T->rvx;
	uint32_t addr = (uint32_t)in->a[0].imm, mask = in->mask, keep = in->keep, w;
	const struct mf_reg *r = reg_at(T->m, addr);
	uint32_t n = r ? r->size : 4;
	const struct ir_opnd *vo = &in->a[1];
	int stop = n == 1 ? RV_SB : n == 2 ? RV_SH : RV_SW, ldop = n == 1 ? RV_LBU : n == 2 ? RV_LHU : RV_LW;
	int32_t lo;
	int kind = irq_word(g, addr, &w);
	if (vo->kind == IRO_IMM) {
		uint32_t bits = (uint32_t)((uint64_t)vo->imm << in->k) & mask;
		if (kind) {
			struct val v = val_imm(bits, 1);
			irq_store(g, kind, w, &v);
		} else if (!keep) {
			struct val v = val_imm(bits, 1);
			int rv = rw(g, &v, 0, T0);
			int b = abs_base(g, addr, &lo);
			OP(stop, 0, b, rv, lo);
		} else if (r && r->set && r->clr && n == 4) {
			/* the atomic aliases: one store each, no read */
			uint32_t clr = mask & ~bits;
			if (clr) {
				rv_li(T, T0, clr);
				int b = abs_base(g, r->clr, &lo);
				OP(RV_SW, 0, b, T0, lo);
			}
			if (bits) {
				rv_li(T, T0, bits);
				int b = abs_base(g, r->set, &lo);
				OP(RV_SW, 0, b, T0, lo);
			}
		} else {
			int b = abs_base(g, addr, &lo);
			OP(ldop, T0, b, 0, lo);
			if (rmw_bic_safe(r, keep, mask)) {
				if (mask & ~bits)
					and_or_imm(g, IR_AND, T0, T0, ~(mask & ~bits));
			} else {
				and_or_imm(g, IR_AND, T0, T0, keep);
			}
			if (bits)
				and_or_imm(g, IR_OR, T0, T0, bits);
			OP(stop, 0, b, T0, lo);
		}
		return;
	}
	/* a value computed at run time: (v << shift) & mask, in t0 */
	struct type *vt = otype(g, vo, t_uint_bits(32));
	struct val v = val_of(g, vo, vt);
	int rv = rw(g, &v, 0, T0);
	if (in->k)
		OP(RV_SLLI, T0, rv, 0, in->k);
	else
		rv_mv(T, T0, rv);
	if (mask != (n >= 4 ? 0xffffffffu : (1u << (8 * n)) - 1) && (in->k + in->j < 32 || in->j == 0))
		and_or_imm(g, IR_AND, T0, T0, mask);
	if (kind) {
		struct val bv;
		memset(&bv, 0, sizeof bv);
		bv.kind = V_REG;
		bv.n = 1;
		bv.r[0] = T0;
		rv_mv(g->T, X_TP, T0);
		bv.r[0] = X_TP;
		irq_store(g, kind, w, &bv);
	} else if (!keep) {
		int b = abs_base(g, addr, &lo);
		OP(stop, 0, b, T0, lo);
	} else if (r && r->set && r->clr && n == 4) {
		int b = abs_base(g, r->set, &lo);
		OP(RV_SW, 0, b, T0, lo);
		/* the field's other bits: mask & ~bits, which is mask ^ bits */
		if (R->zbb) {
			rv_li(T, T1, mask);
			OP(RV_ANDN, T0, T1, T0, 0);
		} else if (rv_simm12((int32_t)mask)) {
			OP(RV_XORI, T0, T0, 0, (int32_t)mask);
		} else {
			rv_li(T, T1, mask);
			OP(RV_XOR, T0, T0, T1, 0);
		}
		b = abs_base(g, r->clr, &lo);
		OP(RV_SW, 0, b, T0, lo);
	} else {
		int b = abs_base(g, addr, &lo);
		OP(ldop, X_TP, b, 0, lo);
		rv_mv(g->T, XG, T0);   /* the bits: and_or_imm works in t0, t1 */
		and_or_imm(g, IR_AND, X_TP, X_TP, rmw_bic_safe(r, keep, mask) ? ~mask : keep);
		OP(RV_OR, X_TP, X_TP, XG, 0);
		OP(stop, 0, b, X_TP, lo);
	}
}

/* ---- aggregates: tags, lengths, slices ---------------------------------------------------- */

static struct type *agg_at(const struct cg *g, const struct ir_opnd *o, int *sp)
{
	struct type *rt = o->kind == IRO_REG ? rty(g, o->reg) : NULL;
	*sp = ref_space(rt);
	return rt && rt->kind == TY_REF ? rt->a : NULL;
}

static void gen_get_tag(struct cg *g, const struct ir_insn *in)
{
	struct val d = dst_val(g, in);
	int sp;
	struct type *t = agg_at(g, &in->a[0], &sp);
	if (!space_ok(g, sp) || !t)
		return;
	struct addr a = addr_of(g, &in->a[0], T2);
	int rd = dr(&d, 0, T0);
	if (is_niche(t)) {
		uint32_t sz = type_layout(t->a) == 0 ? t->a->size : 4;
		sz = sz == 1 ? 1 : sz == 2 ? 2 : 4;
		reach(g, &a, sz, T2);
		load_n(g, &a, 0, sz, rd, 0);
		OP(RV_SLTU, rd, X_ZERO, rd, 0);   /* 0 is None: the tag is x != 0 */
		put(g, &d, 0, rd);
		return;
	}
	uint32_t ts = tag_size(t);
	ts = ts > 4 ? 4 : ts;
	reach(g, &a, ts, T2);
	load_n(g, &a, 0, ts, rd, 0);
	put(g, &d, 0, rd);
}

static void gen_set_tag(struct cg *g, const struct ir_insn *in)
{
	int sp;
	struct type *t = agg_at(g, &in->a[0], &sp);
	if (!t)
		return;
	if (is_niche(t)) {
		if (in->k == 0) {
			struct addr a = addr_of(g, &in->a[0], T2);
			uint32_t sz = type_layout(t->a) == 0 ? t->a->size : 4;
			sz = sz == 1 ? 1 : sz == 2 ? 2 : 4;
			reach(g, &a, sz, T2);
			if (sz == 1 || a.align >= sz) {
				store_n(g, &a, 0, sz, X_ZERO);
			} else {
				for (uint32_t i = 0; i < sz; i++)
					OP(RV_SB, 0, a.base, X_ZERO, a.off + (int32_t)i);
			}
		} else if (pending(g, &in->a[0])) {
			g->pa_reg = 0;
		}
		return;
	}
	uint32_t ts = tag_size(t);
	ts = ts > 4 ? 4 : ts;
	struct addr a = addr_of(g, &in->a[0], T2);
	reach(g, &a, ts, T2);
	struct val k = val_imm(in->k, 1);
	int rk = rw(g, &k, 0, T0);
	if (rk == X_ZERO && ts > 1 && a.align < ts) {
		for (uint32_t i = 0; i < ts; i++)
			OP(RV_SB, 0, a.base, X_ZERO, a.off + (int32_t)i);
		return;
	}
	store_n(g, &a, 0, ts, rk);
}

static void gen_len(struct cg *g, const struct ir_insn *in)
{
	struct val d = dst_val(g, in);
	struct type *rt = in->a[0].kind == IRO_REG ? rty(g, in->a[0].reg) : NULL;
	if (is_fat(rt) || (rt && rt->kind == TY_OPAQUE)) {
		struct val p = val_of(g, &in->a[0], rt), hi = word_of(&p, 1);
		copy_val(g, &d, &hi);
		return;
	}
	int sp;
	struct type *arr = agg_at(g, &in->a[0], &sp);
	if (!arr || arr->kind != TY_ARRAY || arr->sub != ARR_CAP) {
		struct val k = val_imm(arr && arr->kind == TY_ARRAY ? arr->len : 0, 1);
		copy_val(g, &d, &k);
		return;
	}
	if (!space_ok(g, sp))
		return;
	uint32_t pre;
	cap_prefix(arr, &pre);
	struct addr a = addr_of(g, &in->a[0], T2);
	reach(g, &a, pre, T2);
	int rd = dr(&d, 0, T0);
	load_n(g, &a, 0, pre, rd, 0);
	put(g, &d, 0, rd);
}

static void gen_set_len(struct cg *g, const struct ir_insn *in)
{
	int sp;
	struct type *arr = agg_at(g, &in->a[0], &sp);
	if (!arr || arr->kind != TY_ARRAY || arr->sub != ARR_CAP)
		return;
	uint32_t pre;
	cap_prefix(arr, &pre);
	struct val v = val_of(g, &in->a[1], t_uint_bits(32));
	struct addr a = addr_of(g, &in->a[0], T2);
	reach(g, &a, pre, T2);
	int rv = rw(g, &v, 0, T0);
	if (rv == X_ZERO && pre > 1 && a.align < pre) {
		for (uint32_t i = 0; i < pre; i++)
			OP(RV_SB, 0, a.base, X_ZERO, a.off + (int32_t)i);
		return;
	}
	store_n(g, &a, 0, pre, rv);
}

static void gen_fill(struct cg *g, const struct ir_insn *in)
{
	struct thumb *T = g->T;
	struct type *at = in->ty;
	if (!at || at->kind != TY_ARRAY || type_layout(at->a) != 0)
		return;
	struct type *et = at->a;
	uint32_t es = align_up(et->size, et->align), cnt = at->len;
	if (!cnt || !es)
		return;
	int scalar = ir_is_scalar(et);
	if (!rv_calllike(T, g->f, in)) {
		struct val v = val_of(g, &in->a[1], et);
		struct addr a = addr_of(g, &in->a[0], T2);
		reach(g, &a, es * cnt, T2);
		for (uint32_t w = 0; w < (es > 4 ? 2u : 1u); w++) {
			int rv = rw(g, &v, (int)w, T0);
			if (rv == X_ZERO && es > 1 && a.align < (es > 4 ? 4 : es)) {
				for (uint32_t i = 0; i < es * cnt; i++)
					OP(RV_SB, 0, a.base, X_ZERO, a.off + (int32_t)i);
				return;
			}
			for (uint32_t i = 0; i < cnt; i++)
				store_n(g, &a, i * es + 4 * w, es > 4 ? 4 : es, rv);
		}
		return;
	}
	/* __fill(dst, &element, size, count); a scalar element goes through
	 * the call temporaries */
	struct val dst = val_of(g, &in->a[0], t_uint_bits(32));
	if (pending(g, &in->a[0])) {
		struct addr a = addr_of(g, &in->a[0], T2);
		rv_addi(T, T2, a.base, a.off, T1);
		memset(&dst, 0, sizeof dst);
		dst.kind = V_REG;
		dst.n = 1;
		dst.r[0] = T2;
	}
	struct pm m[4];
	int k = pm_add(m, 0, &dst, 1, X_A0);
	if (scalar) {
		struct val v = val_of(g, &in->a[1], et);
		for (uint32_t w = 0; w < (es > 4 ? 2u : 1u); w++) {
			int rv = rw(g, &v, (int)w, T0);
			sp_store(g, rv, g->outgoing + 4 * w);
		}
		memset(&m[k], 0, sizeof m[k]);
		m[k].dst = X_A1;
		m[k].kind = PM_SPADDR;
		m[k].off = g->outgoing;
		k++;
	} else {
		struct val e = val_of(g, &in->a[1], t_uint_bits(32));
		k = pm_add(m, k, &e, 1, X_A1);
	}
	struct val se = val_imm(es, 1), sc = val_imm(cnt, 1);
	k = pm_add(m, k, &se, 1, X_A2);
	k = pm_add(m, k, &sc, 1, X_A3);
	pmove(g, m, k);
	rv_call(T, rv_helper(T, RH_FILL));
}

/* ---- intrinsics ----------------------------------------------------------------------------- */

static void int_range(const char *name, uint32_t *bits, int *sgn)
{
	const char *u = name ? strrchr(name, '.') : NULL;
	u = u ? u + 1 : name ? name : "u8";
	*sgn = u[0] == 'i';
	*bits = !strcmp(u, "usize") || !strcmp(u, "isize") ? TARGET_USIZE_BITS : (uint32_t)atoi(u + 1);
	if (!*bits)
		*bits = 8;
}

static void gen_fits(struct cg *g, const struct ir_insn *in)
{
	struct thumb *T = g->T;
	struct val d = dst_val(g, in);
	struct type *xt = otype(g, &in->a[0], NULL);
	uint32_t ub;
	int us;
	int_range(in->name, &ub, &us);
	uint32_t n = xt ? ssize(xt) : 8;
	uint32_t tb = 8 * n;
	int ts = thumb_is_signed(xt);
	int has_lo = ts && (!us || ub < tb), has_hi;
	uint64_t lo = 0, hi;
	uint64_t tmask = n >= 8 ? ~0ull : (1ull << (8 * n)) - 1;
	if (us)
		hi = ub - 1 < 64 ? (1ull << (ub - 1)) - 1 : ~0ull >> 1;
	else
		hi = ub < 64 ? (1ull << ub) - 1 : ~0ull;
	uint64_t tmax = ts ? tmask >> 1 : tmask;
	has_hi = hi < tmax;
	if (has_lo && us)
		lo = (uint64_t)0 - (1ull << (ub - 1));
	if (in->a[0].kind == IRO_IMM) {
		int64_t x = in->a[0].imm;
		int ok = (!has_lo || (us ? x >= (int64_t)lo : x >= 0)) &&
			 (!has_hi || (ts ? x <= (int64_t)hi : (uint64_t)x <= hi));
		struct val k = val_imm((uint64_t)ok, 1);
		copy_val(g, &d, &k);
		return;
	}
	struct val x = val_of(g, &in->a[0], xt);
	uint32_t no = thumb_label(T), end = thumb_label(T);
	if (has_lo)
		cmp_br(g, IR_LT, xt, x, val_imm(norm_imm(lo, xt), x.n), no);
	if (has_hi)
		cmp_br(g, IR_GT, xt, x, val_imm(hi, x.n), no);
	int rd = dr(&d, 0, T0);
	OP(RV_ADDI, rd, X_ZERO, 0, 1);
	rv_j(T, end);
	rv_place(T, no);
	OP(RV_ADDI, rd, X_ZERO, 0, 0);
	rv_place(T, end);
	put(g, &d, 0, rd);
}

/* An Atomic's operations (docs/rv32.md §6.5). */
static void gen_atomic(struct cg *g, const struct ir_insn *in)
{
	struct thumb *T = g->T;
	struct rv32 *R = T->rvx;
	struct type *t = in->aux == IRI_ATOMIC_STORE ? otype(g, &in->a[1], NULL)
		: in->dst != IR_NONE ? rty(g, in->dst) : NULL;
	if (!t)
		t = pointee(g, &in->a[0]);
	if (t && t->kind == TY_OPAQUE && t->n)
		t = t->list[0];
	uint32_t n = t ? ssize(t) : 1;
	int sgn = n < 4 && thumb_is_signed(t);
	uint32_t words = n > 4 ? 2 : 1, wn = n > 4 ? 4 : n;
	struct val d = dst_val(g, in);
	int plain = n <= 4 && (in->aux == IRI_ATOMIC_LOAD || in->aux == IRI_ATOMIC_STORE);
	if (plain) {
		struct addr a = addr_of(g, &in->a[0], T2);
		reach(g, &a, wn, T2);
		if (in->aux == IRI_ATOMIC_LOAD) {
			int rd = dr(&d, 0, T0);
			load_n(g, &a, 0, wn, rd, sgn);
			put(g, &d, 0, rd);
		} else {
			struct val v = val_of(g, &in->a[1], t);
			int rv = rw(g, &v, 0, T0);
			store_n(g, &a, 0, wn, rv);
		}
		return;
	}
	struct val v = in->aux == IRI_ATOMIC_LOAD ? val_none() : val_of(g, &in->a[1], t);
	int op = in->aux == IRI_ATOMIC_ADD ? IR_ADD : in->aux == IRI_ATOMIC_OR ? IR_OR
		: in->aux == IRI_ATOMIC_AND ? IR_AND : IR_SUB;
	if (R->a && n == 4) {
		/* a word: the AMO that matches; add, sub, or and and give the new
		 * value, swap the old one */
		struct addr a = addr_of(g, &in->a[0], T2);
		if (a.off) {
			rv_addi(T, T2, a.base, a.off, T1);
			a.base = T2;
		}
		int rv;
		if (op == IR_SUB && in->aux != IRI_ATOMIC_SWAP && v.kind == V_IMM) {
			rv_li(T, T1, (uint32_t)-v.imm);   /* the negated constant */
			rv = T1;
		} else {
			rv = rw(g, &v, 0, T1);
		}
		if (in->aux == IRI_ATOMIC_SWAP) {
			OP(RV_AMOSWAP, T0, a.base, rv, 0);
			put(g, &d, 0, T0);
			return;
		}
		if (op == IR_SUB && rv != T1) {
			OP(RV_SUB, T1, X_ZERO, rv, 0);
			rv = T1;
		}
		OP(op == IR_OR ? RV_AMOOR : op == IR_AND ? RV_AMOAND : RV_AMOADD, T0, a.base, rv, 0);
		if (d.kind != V_NONE) {
			OP(op == IR_OR ? RV_OR : op == IR_AND ? RV_AND : RV_ADD, T0, T0, rv, 0);
			put(g, &d, 0, T0);
		}
		return;
	}
	if (R->a && n < 4) {
		/* narrower than a word, on the word that holds it (docs/rv32.md
		 * §6.5): t2 the word's address, the field's shift a constant when
		 * the address is one (a static, §6.2), else in tp; gp the field's
		 * mask in place, t1 the operand in place */
		uint32_t mask = n == 1 ? 0xFF : 0xFFFF;
		struct val av = val_of(g, &in->a[0], t_uint_bits(32));
		int csh = av.kind == V_IMM ? (int)(8 * ((uint32_t)av.imm & 3)) : -1;
		if (csh >= 0) {
			int32_t lo;
			int base = abs_base(g, (uint32_t)av.imm & ~3u, &lo);
			if (lo || base != T2)
				OP(RV_ADDI, T2, base, 0, lo);
			rv_t2_clobber(T);
		} else {
			struct addr a = addr_of(g, &in->a[0], T2);
			rv_addi(T, T2, a.base, a.off, T1);
			rv_t2_clobber(T);
			OP(RV_ANDI, X_TP, T2, 0, 3);
			OP(RV_SLLI, X_TP, X_TP, 0, 3);
			OP(RV_ANDI, T2, T2, 0, -4);
		}
		uint32_t fm = csh >= 0 ? mask << csh : 0;   /* the mask in place, when known */
		int sub = op == IR_SUB && in->aux != IRI_ATOMIC_SWAP;
		int zswap = in->aux == IRI_ATOMIC_SWAP && v.kind == V_IMM && ((uint64_t)v.imm & mask) == 0;
		if (csh >= 0 && v.kind == V_IMM &&
		    (((op == IR_OR || op == IR_AND) && in->aux != IRI_ATOMIC_SWAP) || zswap)) {
			/* field and operand known: the AMO's operand one constant, the
			 * other bytes' bits 0 (or) or 1 (and); a swap of 0 an and */
			int isand = op == IR_AND || zswap;
			uint32_t bits = ((uint32_t)v.imm & mask) << csh;
			rv_li(T, T1, isand ? bits | ~fm : bits);
			OP(isand ? RV_AMOAND : RV_AMOOR, d.kind == V_NONE ? X_ZERO : T0, T2, T1, 0);
			if (d.kind == V_NONE)
				return;
			if (!zswap)   /* the new value (the old one for a swap) */
				OP(isand ? RV_AND : RV_OR, T0, T0, T1, 0);
			if (csh)
				OP(RV_SRLI, T0, T0, 0, csh);
			if (csh + 8 * (int)n < 32)
				norm_from(g, T0, T0, n == 1 ? t_uint_bits(8) : t_uint_bits(16));
			if (sgn)
				norm(g, T0, t);
			put(g, &d, 0, T0);
			return;
		}
		/* t1 <- the operand (negated for sub) in place, under the mask */
		if (v.kind == V_IMM && csh >= 0) {
			rv_li(T, T1, (((uint32_t)(sub ? -v.imm : v.imm) & mask) << csh));
		} else {
			int rv;
			if (sub && v.kind == V_IMM) {
				rv_li(T, T1, (uint32_t)-v.imm);
				rv = T1;
			} else {
				rv = rw(g, &v, 0, T1);
				if (sub) {
					OP(RV_SUB, T1, X_ZERO, rv, 0);
					rv = T1;
				}
			}
			if (n == 1)
				OP(RV_ANDI, T1, rv, 0, 0xFF);
			else if (R->zbb)
				OP(RV_PACK, T1, rv, 0, 0);   /* zext.h */
			else {
				OP(RV_SLLI, T1, rv, 0, 16);
				OP(RV_SRLI, T1, T1, 0, 16);
			}
			if (csh > 0)
				OP(RV_SLLI, T1, T1, 0, csh);
			else if (csh < 0)
				OP(RV_SLL, T1, T1, X_TP, 0);
		}
		/* gp <- the mask in place */
		int need_gp = !((op == IR_OR && in->aux != IRI_ATOMIC_SWAP) && d.kind == V_NONE);
		if (need_gp) {
			if (csh >= 0) {
				rv_li(T, XG, fm);
			} else {
				rv_li(T, XG, mask);
				OP(RV_SLL, XG, XG, X_TP, 0);
			}
		}
		int zero_swap = in->aux == IRI_ATOMIC_SWAP && v.kind == V_IMM && ((uint64_t)v.imm & mask) == 0;
		if (((op == IR_OR || op == IR_AND) && in->aux != IRI_ATOMIC_SWAP) || zero_swap) {
			/* one AMO: or with the other bytes' bits 0, and with them 1;
			 * a swap of 0 is an and of the field's complement */
			if (op == IR_AND || zero_swap) {
				OP(RV_XORI, T0, XG, 0, -1);
				OP(RV_OR, T1, T1, T0, 0);
			}
			OP(op == IR_OR && !zero_swap ? RV_AMOOR : RV_AMOAND, d.kind == V_NONE ? X_ZERO : T0, T2, T1, 0);
			if (d.kind != V_NONE) {
				/* the new field (the old one for a swap) from the old word */
				if (!zero_swap)
					OP(op == IR_OR ? RV_OR : RV_AND, T0, T0, T1, 0);
				OP(RV_AND, T0, T0, XG, 0);
				if (csh > 0)
					OP(RV_SRLI, T0, T0, 0, csh);
				else if (csh < 0)
					OP(RV_SRL, T0, T0, X_TP, 0);
				if (sgn)
					norm(g, T0, t);
				put(g, &d, 0, T0);
			}
			return;
		}
		/* an lr.w/sc.w loop: t0 the word read, ra the word to store (the
		 * prologue saved ra: rv32.c) */
		uint32_t l = thumb_label(T);
		rv_place(T, l);
		OP(RV_LR_W, T0, T2, 0, 0);
		if (in->aux == IRI_ATOMIC_SWAP) {
			OP(RV_XOR, X_RA, T0, T1, 0);
		} else {
			OP(RV_ADD, X_RA, T0, T1, 0);
			OP(RV_XOR, X_RA, X_RA, T0, 0);
		}
		/* merge under the mask: t0 ^ ((t0 ^ new) & mask) */
		OP(RV_AND, X_RA, X_RA, XG, 0);
		OP(RV_XOR, X_RA, X_RA, T0, 0);
		OP(RV_SC_W, X_RA, T2, X_RA, 0);
		rv_b(T, RV_BNE, X_RA, X_ZERO, l);
		thumb_loop_mark(T, l, 1, 0);
		if (d.kind != V_NONE) {
			if (in->aux != IRI_ATOMIC_SWAP)
				OP(RV_ADD, T0, T0, T1, 0);
			OP(RV_AND, T0, T0, XG, 0);
			if (csh > 0)
				OP(RV_SRLI, T0, T0, 0, csh);
			else if (csh < 0)
				OP(RV_SRL, T0, T0, X_TP, 0);
			if (sgn)
				norm(g, T0, t);
			put(g, &d, 0, T0);
		}
		return;
	}
	/* interrupts masked around the read-modify-write: a pair on any part,
	 * and every one on a part without A (RISCV.atomics = "masked") */
	if (!R->a)
		R->masked_atomics++;
	struct addr a = addr_of(g, &in->a[0], T2);
	reach(g, &a, n > 4 ? 8 : wn, T2);
	rv_csr(T, RV_CSRRCI, XG, 0, RV_CSR_MSTATUS, 8);
	switch (in->aux) {
	case IRI_ATOMIC_LOAD:
		for (uint32_t w = 0; w < words; w++) {
			load_n(g, &a, 4 * w, wn, T0, 0);
			put(g, &d, (int)w, T0);
		}
		break;
	case IRI_ATOMIC_STORE:
		for (uint32_t w = 0; w < words; w++) {
			int rv = rw(g, &v, (int)w, T0);
			store_n(g, &a, 4 * w, wn, rv);
		}
		break;
	case IRI_ATOMIC_SWAP:
		for (uint32_t w = 0; w < words; w++) {
			load_n(g, &a, 4 * w, wn, X_TP, sgn);
			int rv = rw(g, &v, (int)w, T0);
			store_n(g, &a, 4 * w, wn, rv);
			rv_mv(T, T0, X_TP);
			put(g, &d, (int)w, T0);
		}
		break;
	default:
		if (words == 1) {
			load_n(g, &a, 0, wn, T0, 0);
			int rb = rw(g, &v, 0, T1);
			OP(rv_alu(op), T0, T0, rb, 0);
			if (n < 4)
				norm(g, T0, t);
			store_n(g, &a, 0, wn, T0);
			put(g, &d, 0, T0);
		} else if (op == IR_OR || op == IR_AND) {
			for (uint32_t w = 0; w < 2; w++) {
				load_n(g, &a, 4 * w, 4, T0, 0);
				int rb = rw(g, &v, (int)w, T1);
				OP(rv_alu(op), T0, T0, rb, 0);
				store_n(g, &a, 4 * w, 4, T0);
				put(g, &d, (int)w, T0);
			}
		} else {
			/* the carry or borrow through two words, in tp */
			load_n(g, &a, 0, 4, T0, 0);
			int rb = rw(g, &v, 0, T1);
			if (op == IR_ADD) {
				OP(RV_ADD, T0, T0, rb, 0);
				OP(RV_SLTU, X_TP, T0, rb, 0);
			} else {
				OP(RV_SLTU, X_TP, T0, rb, 0);
				OP(RV_SUB, T0, T0, rb, 0);
			}
			store_n(g, &a, 0, 4, T0);
			load_n(g, &a, 4, 4, T0, 0);
			rb = rw(g, &v, 1, T1);
			OP(op == IR_ADD ? RV_ADD : RV_SUB, T0, T0, rb, 0);
			OP(op == IR_ADD ? RV_ADD : RV_SUB, T0, T0, X_TP, 0);
			store_n(g, &a, 4, 4, T0);
			put(g, &d, 1, T0);
			if (d.kind != V_NONE) {   /* the low word again: the carry had tp */
				load_n(g, &a, 0, 4, T0, 0);
				put(g, &d, 0, T0);
			}
		}
		break;
	}
	rv_csr(T, RV_CSRRW, X_ZERO, XG, RV_CSR_MSTATUS, 0);
}

static void gen_muldiv(struct cg *g, const struct ir_insn *in);

/* 64-bit wrapping multiply on RV32M: lo = mul(a0, b0), hi = mulhu(a0, b0) +
 * a0*b1 + a1*b0. Keeps a0/b0 live until cross products finish. */
static void mul64_rv32m(struct cg *g, const struct val *d, const struct val *a, const struct val *b)
{
	int a0 = rw(g, a, 0, T0);
	int b0 = rw(g, b, 0, T1);
	int lo = d->kind == V_REG && d->r[0] != a0 && d->r[0] != b0 &&
		 (a->kind != V_REG || d->r[0] != a->r[1]) &&
		 (b->kind != V_REG || d->r[0] != b->r[1]) ? d->r[0] : X_TP;
	int hi = d->kind == V_REG && d->r[1] != a0 && d->r[1] != b0 && d->r[1] != lo &&
		 (a->kind != V_REG || d->r[1] != a->r[1]) &&
		 (b->kind != V_REG || d->r[1] != b->r[1]) ? d->r[1] : T2;
	OP(RV_MULHU, hi, a0, b0, 0);
	OP(RV_MUL, lo, a0, b0, 0);
	if (b->kind != V_IMM || (uint32_t)(b->imm >> 32) != 0) {
		int b1 = rw(g, b, 1, XG);
		OP(RV_MUL, XG, a0, b1, 0);
		OP(RV_ADD, hi, hi, XG, 0);
	}
	if (a->kind != V_IMM || (uint32_t)(a->imm >> 32) != 0) {
		int a1 = rw(g, a, 1, XG);
		OP(RV_MUL, XG, a1, b0, 0);
		OP(RV_ADD, hi, hi, XG, 0);
	}
	put2(g, d, lo, hi);
}

static void gen_intrinsic(struct cg *g, const struct ir_insn *in)
{
	struct thumb *T = g->T;
	const struct rv32 *R = T->rvx;
	switch (in->aux) {
	case IRI_SEV:
		/* Hazard3's h3.unblock, slt x0, x0, x1: the other core's h3.block
		 * ends (docs/rv32.md §6.13); another core has no event to signal */
		if (R->timing == RV_TIMING_HAZARD3)
			OP(RV_SLT, X_ZERO, X_ZERO, X_RA, 0);
		return;
	case IRI_WFE:
		/* h3.block, slt x0, x0, x0: asleep until an h3.unblock or an
		 * interrupt; elsewhere wfi */
		if (R->timing == RV_TIMING_HAZARD3)
			OP(RV_SLT, X_ZERO, X_ZERO, X_ZERO, 0);
		else
			OP(RV_WFI, 0, 0, 0, 0);
		return;
	case IRI_FENCE:
		OP(RV_FENCE, 0, 0, 0, 0xFF);
		return;
	case IRI_ATOMIC_LOAD: case IRI_ATOMIC_STORE: case IRI_ATOMIC_ADD: case IRI_ATOMIC_SUB:
	case IRI_ATOMIC_SWAP: case IRI_ATOMIC_OR: case IRI_ATOMIC_AND:
		gen_atomic(g, in);
		return;
	case IRI_CLI: case IRI_SEI:
		rv_csr(T, in->aux == IRI_CLI ? RV_CSRRCI : RV_CSRRSI, X_ZERO, 0, RV_CSR_MSTATUS, 8);
		return;
	case IRI_SLEEP:
		/* With sei: wfi with interrupts still off, which a pending
		 * interrupt ends all the same, then mstatus.MIE on takes it: no
		 * interrupt is lost between the test and the sleep. */
		OP(RV_WFI, 0, 0, 0, 0);
		if (in->n && in->a[0].kind == IRO_IMM && in->a[0].imm)
			rv_csr(T, RV_CSRRSI, X_ZERO, 0, RV_CSR_MSTATUS, 8);
		return;
	case IRI_RESTART: {
		const struct mf_rvhal *rv = &T->m->rvhal;
		if (!rv->reset_reg) {
			unsupported(g, "hal.cpu.restart on a part whose RISCV names no reset register (reset_reg)");
			return;
		}
		int32_t lo;
		rv_li(T, T0, rv->reset_value);
		int b = abs_base(g, rv->reset_reg, &lo);
		OP(RV_SW, 0, b, T0, lo);
		return;
	}
	case IRI_MASK: case IRI_MASK_TO: {   /* mstatus.MIE as it was, then off */
		struct val d = dst_val(g, in);
		int rd = dr(&d, 0, T0);
		rv_csr(T, RV_CSRRCI, rd, 0, RV_CSR_MSTATUS, 8);
		OP(RV_ANDI, rd, rd, 0, 8);
		put(g, &d, 0, rd);
		return;
	}
	case IRI_UNMASK: case IRI_UNMASK_TO: {   /* MIE back on if it was */
		struct val v = val_of(g, &in->a[0], NULL);
		int rs = rw(g, &v, 0, T0);
		OP(RV_ANDI, T0, rs, 0, 8);
		rv_csr(T, RV_CSRRS, X_ZERO, T0, RV_CSR_MSTATUS, 0);
		return;
	}
	case IRI_BOOT: {
		if (T->img->lib) {
			error_at(in->sp, "build --lib: hal.cpu.boot() reads the trap word the image's startup "
				 "checks, and a library has none (docs/toolchain.md)");
			T->errors++;
			return;
		}
		struct val d = dst_val(g, in);
		T->boot_record = 1;
		int rd = dr(&d, 0, T0);
		int32_t lo;
		int b = abs_base(g, T->img->trap_word, &lo);
		OP(RV_LHU, rd, b, 0, lo);
		put(g, &d, 0, rd);
		return;
	}
	case IRI_TEST_CASE: case IRI_TEST_CASE_WIDE: case IRI_TEST_VERDICT: {
		if (!T->img->test_case) {
			error_at(in->sp, "%s reaches the test block, which only an image gyr test builds has",
				 ir_intrinsic_name(in->aux));
			T->errors++;
			return;
		}
		int32_t lo;
		if (in->aux == IRI_TEST_VERDICT) {
			struct val v = val_of(g, &in->a[0], t_uint_bits(8));
			int rv = rw(g, &v, 0, T0);
			int b = abs_base(g, T->img->test_verdict, &lo);
			OP(RV_SB, 0, b, rv, lo);
		} else {
			struct val d = dst_val(g, in);
			int rd = dr(&d, 0, T0);
			int b = abs_base(g, T->img->test_case, &lo);
			OP(in->aux == IRI_TEST_CASE ? RV_LBU : RV_LW, rd, b, 0, lo);
			put(g, &d, 0, rd);
		}
		return;
	}
	case IRI_FITS:
		gen_fits(g, in);
		return;
	case IRI_AS_STR: {
		struct val d = dst_val(g, in), s = val_of(g, &in->a[0], otype(g, &in->a[0], NULL));
		copy_val(g, &d, &s);
		return;
	}
	case IRI_UNIT: {
		struct val d = dst_val(g, in);
		struct type *xt = otype(g, &in->a[0], NULL), *dt = rty(g, in->dst);
		struct val x = val_of(g, &in->a[0], xt ? xt : dt);
		int64_t s = ir_unit_scale(in->name);
		int k = log2_exact((uint64_t)s);
		if (d.kind == V_NONE)
			return;
		if (k >= 0 || R->m) {
			gen_cast(g, &d, &x, xt ? xt : dt, dt);
			if (k > 0) {
				shift_imm(g, 1, 0, &d, &d, (uint32_t)k, dt);
			} else if (k < 0) {
				struct val sv = val_imm((uint64_t)s, d.n);
				if (d.n == 1) {
					int r = bin32(g, IR_MUL, &d, &d, &sv);
					norm(g, r, dt);
					put(g, &d, 0, r);
				} else {
					mul64_rv32m(g, &d, &d, &sv);
				}
			}
			return;
		}
		/* a helper: the operand widened in a0 (a1), the scale after it */
		struct pm m[4];
		int nm = pm_add(m, 0, &x, 1, X_A0);
		assert(rv_calllike(T, g->f, in));
		if (d.n == 1) {
			struct val sv = val_imm((uint64_t)s, 1);
			nm = pm_add(m, nm, &sv, 1, X_A1);
			pmove(g, m, nm);
			rv_call(T, rv_helper(T, RH_MUL32));
			norm(g, X_A0, dt);
		} else {
			struct val sv = val_imm((uint64_t)s, 2);
			if (x.n == 2)
				nm = pm_add(m, 0, &x, 2, X_A0);
			nm = pm_add(m, nm, &sv, 2, X_A2);
			pmove(g, m, nm);
			if (x.n < 2) {
				if (thumb_is_signed(xt ? xt : dt))
					OP(RV_SRAI, X_A1, X_A0, 0, 31);
				else
					OP(RV_ADDI, X_A1, X_ZERO, 0, 0);
			}
			rv_call(T, rv_helper(T, RH_MUL64));
		}
		from_a0(g, &d);
		return;
	}
	case IRI_SPIN: {
		if (in->a[0].kind == IRO_IMM) {
			uint64_t ns = (uint64_t)in->a[0].imm, hz = T->m->clock_hz;
			uint64_t whole = ns / 1000000000u, part = ns % 1000000000u;
			if (whole && hz > UINT64_MAX / whole) {
				unsupported(g, "a delay this long");
				return;
			}
			uint64_t c = whole * hz + (part * hz + 999999999u) / 1000000000u;
			if (rv_emit_delay(T, c, T0) != 0)
				unsupported(g, "a delay of more than 2^32 passes of its loop");
			return;
		}
		struct val d = val_of(g, &in->a[0], NULL);
		d.n = 2;
		uint32_t w = 2;
		call_helper(g, RH_SPIN, &d, &w, 1);
		return;
	}
	case IRI_UART_TX:
		unsupported(g, "the soft UART transmitter (intrinsic uart_tx, an AVR port's)");
		return;
	case IRI_RUN_CODE:
		unsupported(g, "the cpu engine's routine (intrinsic run_code: the engine has no RV32 code yet)");
		return;
	case IRI_ROM_U16: {   /* a halfword the program does not own (docs/rv32.md §6.7) */
		struct val d = dst_val(g, in);
		struct val a = val_of(g, &in->a[0], NULL);
		int r = rw(g, &a, 0, T0);
		OP(RV_LHU, T0, r, 0, 0);
		put(g, &d, 0, T0);
		return;
	}
	case IRI_CORE_LOAD: {
		/* a loaded core's image into its code region (docs/cores.md §11,
		 * docs/rv32.md §16): the flash constant holds its address, its
		 * words and its bytes; a word at a time, as a call clobbers */
		struct val a = val_of(g, &in->a[0], NULL);
		struct pm m[1];
		int k = pm_add(m, 0, &a, 1, X_A0);
		pmove(g, m, k);
		uint32_t words = 0;
		for (uint32_t i = 0; i < T->ir->nstatics; i++) {
			const struct ir_static *s = T->ir->statics[i];
			if (s->blob && s->blob_len >= 8 && in->name && !strncmp(s->name, "core.", 5) &&
			    !strncmp(s->name + 5, in->name, strlen(in->name)))
				words = (uint32_t)s->blob[4] | (uint32_t)s->blob[5] << 8 | (uint32_t)s->blob[6] << 16 |
					(uint32_t)s->blob[7] << 24;
		}
		uint32_t loop = thumb_label(T), done = thumb_label(T);
		OP(RV_LW, X_A1, X_A0, 0, 0);
		OP(RV_LW, X_A2, X_A0, 0, 4);
		OP(RV_ADDI, X_A0, X_A0, 0, 8);
		rv_b(T, RV_BEQ, X_A2, X_ZERO, done);
		rv_place(T, loop);
		OP(RV_LW, X_A3, X_A0, 0, 0);
		OP(RV_SW, 0, X_A1, X_A3, 0);
		OP(RV_ADDI, X_A0, X_A0, 0, 4);
		OP(RV_ADDI, X_A1, X_A1, 0, 4);
		OP(RV_ADDI, X_A2, X_A2, 0, -1);
		rv_b(T, RV_BNE, X_A2, X_ZERO, loop);
		thumb_loop_mark(T, loop, words, 0);
		rv_place(T, done);
		return;
	}
	case IRI_ROM_CALL: {   /* a function at an address, by the standard convention */
		struct val ops[5];
		for (int k = 0; k < 5; k++)
			ops[k] = val_of(g, &in->a[k], NULL);
		struct val d = dst_val(g, in);
		struct pm m[5];
		int k = 0;
		for (int j = 0; j < 4; j++)
			k = pm_add(m, k, &ops[1 + j], 1, X_A0 + j);
		k = pm_add(m, k, &ops[0], 1, X_A4);   /* a caller-saved register of RV32E too */
		pmove(g, m, k);
		OP(RV_JALR, X_RA, X_A4, 0, 0);
		from_a0(g, &d);
		return;
	}
	default:
		unsupported(g, "this intrinsic");
		return;
	}
}

/* ---- division and multiplication --------------------------------------------------------- */

static void gen_muldiv(struct cg *g, const struct ir_insn *in)
{
	const struct rv32 *R = g->T->rvx;
	struct type *t = rty(g, in->dst);
	struct val d = dst_val(g, in);
	struct val a = val_of(g, &in->a[0], t), b = val_of(g, &in->a[1], t);
	uint32_t n = ssize(t);
	int sgn = thumb_is_signed(t);
	if (d.kind == V_NONE)
		return;
	/* by a power of two (unsigned): a shift or a mask */
	if (b.kind == V_IMM && !sgn && in->op != IR_MUL) {
		int k = log2_exact(b.imm);
		if (k >= 0) {
			if (in->op == IR_DIV) {
				shift_imm(g, 0, 0, &d, &a, (uint32_t)k, t);
			} else if (n <= 4) {
				struct val mk = val_imm(b.imm - 1, 1);
				int r = bin32(g, IR_AND, &d, &a, &mk);
				put(g, &d, 0, r);
			} else {
				struct val mk = val_imm(b.imm - 1, 2);
				bin64(g, IR_AND, &d, &a, &mk);
			}
			return;
		}
	}
	if (in->op == IR_MUL) {
		if (b.kind == V_IMM && log2_exact(b.imm) >= 0) {
			shift_imm(g, 1, 0, &d, &a, (uint32_t)log2_exact(b.imm), t);
			return;
		}
		if (a.kind == V_IMM && log2_exact(a.imm) >= 0) {
			shift_imm(g, 1, 0, &d, &b, (uint32_t)log2_exact(a.imm), t);
			return;
		}
	}
	if (in->op == IR_MUL && n > 4 && R->m) {
		mul64_rv32m(g, &d, &a, &b);
		return;
	}
	if (n <= 4 && R->m) {
		if (in->op == IR_MUL) {
			int r = bin32(g, IR_MUL, &d, &a, &b);
			norm(g, r, t);
			put(g, &d, 0, r);
			return;
		}
		int ra = rw(g, &a, 0, T0), rb = rw(g, &b, 0, T1), rd = dr(&d, 0, T0);
		OP(in->op == IR_DIV ? (sgn ? RV_DIV : RV_DIVU) : (sgn ? RV_REM : RV_REMU), rd, ra, rb, 0);
		if (sgn && n < 4 && in->op == IR_DIV)
			norm(g, rd, t);
		put(g, &d, 0, rd);
		return;
	}
	int id = in->op == IR_MUL ? (n > 4 ? RH_MUL64 : RH_MUL32)
		: n > 4 ? (in->op == IR_DIV ? (sgn ? RH_DIV64 : RH_UDIV64) : (sgn ? RH_REM64 : RH_UREM64))
		: (in->op == IR_DIV ? (sgn ? RH_DIV32 : RH_UDIV32) : (sgn ? RH_REM32 : RH_UREM32));
	struct val ops[2] = {a, b};
	uint32_t w[2] = {n > 4 ? 2u : 1u, n > 4 ? 2u : 1u};
	call_helper(g, id, ops, w, 2);
	if (n < 4 && (in->op == IR_MUL || (sgn && in->op == IR_DIV)))
		norm(g, X_A0, t);
	from_a0(g, &d);
}

/* ---- the instruction ------------------------------------------------------------------------ */

/* Can the address that instruction i of block b makes be folded into the
 * access right after it, its only reader? */
static int fold_addr(struct cg *g, uint32_t b, uint32_t i)
{
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	if (i + 1 >= bl->n || in->dst == IR_NONE || g->uses[in->dst] != 1)
		return 0;
	const struct ir_insn *nx = &bl->ins[i + 1];
	switch (nx->op) {
	case IR_LOAD:
		return nx->space != IRS_IO && nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst;
	case IR_STORE:
		return nx->space != IRS_IO && nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst &&
		       !(nx->a[1].kind == IRO_REG && nx->a[1].reg == in->dst);
	case IR_GET_TAG: case IR_SET_TAG: case IR_LEN: case IR_SET_LEN: {
		struct type *rt = rty(g, in->dst);
		if (nx->op == IR_LEN && (is_fat(rt) || (rt && rt->kind == TY_OPAQUE)))
			return 0;
		return nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst &&
		       !(nx->n > 1 && nx->a[1].kind == IRO_REG && nx->a[1].reg == in->dst);
	}
	case IR_FIELD: case IR_PAYLOAD:
		/* a field of a field, itself folded into the access after it */
		return nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst && fold_addr(g, b, i + 1);
	default:
		return 0;
	}
}

static void set_pending(struct cg *g, uint32_t reg, int base, int32_t off, uint32_t align)
{
	g->pa_reg = reg + 1;
	g->pa_base = base;
	g->pa_off = (uint32_t)off;
	g->pa_align = align;
}

/* [shr s = x, k ;] and a = s, 1 << n ; eq/ne a, 0 ; cbr: the bit into the
 * sign (or bexti with Zbs) and one branch. Returns how many instructions
 * after i it took, 0 when the pattern is not there. */
static int bit_test(struct cg *g, uint32_t b, uint32_t i, uint32_t next)
{
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	if (in->op != IR_AND || i + 2 >= bl->n || in->dst == IR_NONE || g->uses[in->dst] != 1)
		return 0;
	if (in->a[0].kind != IRO_REG || in->a[1].kind != IRO_IMM || ssize(rty(g, in->dst)) > 4)
		return 0;
	uint32_t k = (uint32_t)in->a[1].imm;
	if (!k || (k & (k - 1)) || rv_simm12((int32_t)k))
		return 0;
	const struct ir_insn *c = &bl->ins[i + 1], *br = &bl->ins[i + 2];
	if ((c->op != IR_EQ && c->op != IR_NE) || c->a[0].kind != IRO_REG || c->a[0].reg != in->dst ||
	    c->a[1].kind != IRO_IMM || c->a[1].imm != 0 || c->dst == IR_NONE || g->uses[c->dst] != 1)
		return 0;
	if (br->op != IR_CBR || br->a[0].kind != IRO_REG || br->a[0].reg != c->dst)
		return 0;
	struct val x = val_reg(g, in->a[0].reg);
	int rx = rw(g, &x, 0, T0), bit = __builtin_ctz(k);
	int set_op, clr_op, r1 = T0;
	if (g->T->rvx->zbs) {
		OP(RV_BEXTI, T0, rx, 0, bit);
		set_op = RV_BNE, clr_op = RV_BEQ;
	} else {
		if (bit < 31)
			OP(RV_SLLI, T0, rx, 0, 31 - bit);
		else
			r1 = rx;
		set_op = RV_BLT, clr_op = RV_BGE;
	}
	/* ne: to succ[0] when the bit is set */
	uint32_t t = br->succ[c->op == IR_NE ? 0 : 1], f = br->succ[c->op == IR_NE ? 1 : 0];
	if (t == next) {
		rv_b(g->T, clr_op, r1, X_ZERO, f);
	} else {
		rv_b(g->T, set_op, r1, X_ZERO, t);
		if (f != next)
			rv_j(g->T, f);
	}
	return 2;
}

/* ---- an io store chain as one indexed store (docs/rv32.md §6.4) ----------------------------- */

#define IO_SWITCH_MAX 256   /* cases of one chain */

/* Block s as one arm of a chain: a store of an io register and a branch. */
static const struct ir_insn *chain_arm(const struct cg *g, uint32_t s, uint32_t *join)
{
	const struct ir_block *bl = &g->f->blocks[s];
	if (bl->n != 2 || bl->ins[1].op != IR_BR || bl->ins[0].op != IR_STORE || bl->ins[0].a[0].kind != IRO_IMM)
		return NULL;
	*join = bl->ins[1].succ[0];
	return &bl->ins[0];
}

static uint32_t io_store_size(const struct cg *g, const struct ir_insn *st)
{
	const struct mf_reg *mr = st->name ? manifest_reg(g->T->m, st->name) : NULL;
	struct type *t = otype(g, &st->a[1], NULL);
	return mr ? mr->size : t ? ssize(t) : 4;
}

static int same_opnd(const struct ir_opnd *a, const struct ir_opnd *b)
{
	return a->kind == b->kind && (a->kind == IRO_REG ? a->reg == b->reg : a->imm == b->imm);
}

/* The predecessors of every IR block, counted once. */
static void preds(struct cg *g)
{
	const struct ir_func *f = g->f;
	if (g->npred)
		return;
	g->npred = arena_alloc(g->T->a, (f->nblocks + 1) * sizeof *g->npred);
	memset(g->npred, 0, (f->nblocks + 1) * sizeof *g->npred);
	for (uint32_t k = 0; k < f->nblocks; k++) {
		const struct ir_insn *t = &f->blocks[k].ins[f->blocks[k].n - 1];
		for (uint32_t s = 0; s < t->nsucc; s++)
			g->npred[t->succ[s]]++;
	}
}

/* `if x == k0 { R0 = v } else if x == k0 + 1 { R1 = v } ...` as the
 * Thumb backend's io_switch finds it (docs/thumb.md §6.4): each test
 * after the first a block of its own, each arm one store of the same v to
 * a register and a branch to one join after them all, the addresses a
 * progression by 1, 2, 4 or 8 bytes. One range check and an indexed store:
 *     [addi t0, x, -k0] ; li t1, n ; bgeu t0, t1, else ; li t2, R0 ;
 *     sh{k}add t0, t0, t2 (slli and add without Zba) ; s{b,h,w} v, 0(t0)
 * The eq at (b, i) with the cbr after it; 1 when it was made so. */
static int io_switch(struct cg *g, uint32_t b, uint32_t i)
{
	const struct ir_func *f = g->f;
	const struct ir_block *bl = &f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	if (!g->skip_block || g->T->img->opt == 2 || in->op != IR_EQ || in->a[0].kind != IRO_REG ||
	    in->a[1].kind != IRO_IMM || in->a[1].imm < 0 || in->a[1].imm > 7 || nwords(rty(g, in->a[0].reg)) != 1)
		return 0;
	preds(g);
	uint32_t x = in->a[0].reg, k0 = (uint32_t)in->a[1].imm;
	uint32_t skip[2 * IO_SWITCH_MAX], nskip = 0, n = 0, join = 0, size = 0, a0 = 0, els;
	int64_t stride = 0;
	const struct ir_insn *br = &bl->ins[i + 1], *st0 = NULL;
	for (;;) {
		uint32_t s = br->succ[0], j;
		els = br->succ[1];
		const struct ir_insn *st = s > b && g->npred[s] == 1 ? chain_arm(g, s, &j) : NULL;
		if (!st || n == IO_SWITCH_MAX)
			break;
		if (!n) {
			st0 = st, join = j, size = io_store_size(g, st), a0 = (uint32_t)st->a[0].imm;
		} else {
			int64_t d = st->a[0].imm - (int64_t)a0;
			if (n == 1)
				stride = d;
			if (j != join || !same_opnd(&st->a[1], &st0->a[1]) || io_store_size(g, st) != size ||
			    d != stride * (int64_t)n)
				break;
		}
		skip[nskip++] = s;
		n++;
		const struct ir_block *nb = &f->blocks[els];
		if (els <= b || g->npred[els] != 1 || nb->n != 2 || nb->ins[0].op != IR_EQ ||
		    nb->ins[1].op != IR_CBR || nb->ins[0].a[0].kind != IRO_REG || nb->ins[0].a[0].reg != x ||
		    nb->ins[0].a[1].kind != IRO_IMM || nb->ins[0].a[1].imm != (int64_t)(k0 + n) ||
		    nb->ins[1].a[0].kind != IRO_REG || nb->ins[1].a[0].reg != nb->ins[0].dst ||
		    g->uses[nb->ins[0].dst] != 1)
			break;
		uint32_t s2 = nb->ins[1].succ[0], j2;
		const struct ir_insn *st2 = s2 > b && g->npred[s2] == 1 ? chain_arm(g, s2, &j2) : NULL;
		int64_t d2 = st2 ? st2->a[0].imm - (int64_t)a0 : 0;
		if (!st2 || j2 != join || !same_opnd(&st2->a[1], &st0->a[1]) || io_store_size(g, st2) != size ||
		    (n >= 2 && d2 != stride * (int64_t)n) || n == IO_SWITCH_MAX)
			break;
		skip[nskip++] = els;
		br = &nb->ins[1];
	}
	int sh = stride == 1 ? 0 : stride == 2 ? 1 : stride == 4 ? 2 : stride == 8 ? 3 : -1;
	if (n < 3 || sh < 0 || (int64_t)size > stride || n > 255 || join <= b || (size != 1 && size != 2 && size != 4))
		return 0;
	/* the enable words become CSR writes, and the rest of the private
	 * peripheral bus is refused, store by store (§4) */
	if ((uint64_t)a0 + (uint64_t)stride * n > 0xE0000000u && a0 < 0xE0100000u)
		return 0;
	for (uint32_t k = 0; k < nskip; k++)
		if (skip[k] >= join)
			return 0;   /* a skipped block after the join: a loop might end there */
	struct thumb *T = g->T;
	const struct rv32 *R = T->rvx;
	struct val xv = val_reg(g, x);
	int ri = rw(g, &xv, 0, T0);
	if (k0) {
		OP(RV_ADDI, T0, ri, 0, -(int32_t)k0);
		ri = T0;
	}
	rv_li(T, T1, n);
	rv_b(T, RV_BGEU, ri, T1, els);
	rv_t2_clobber(T);
	rv_li(T, T2, a0);
	if (!sh)
		OP(RV_ADD, T0, ri, T2, 0);
	else if (R->zba)
		OP(sh == 1 ? RV_SH1ADD : sh == 2 ? RV_SH2ADD : RV_SH3ADD, T0, ri, T2, 0);
	else {
		OP(RV_SLLI, T0, ri, 0, sh);
		OP(RV_ADD, T0, T0, T2, 0);
	}
	rv_t2_clobber(T);
	struct type *vt = otype(g, &st0->a[1], t_uint_bits(32));
	struct val v = val_of(g, &st0->a[1], vt);
	int rv = rw(g, &v, 0, T1);
	OP(size == 1 ? RV_SB : size == 2 ? RV_SH : RV_SW, 0, T0, rv, 0);
	for (uint32_t k = 0; k < nskip; k++)
		g->skip_block[skip[k]] = 1;
	uint32_t nx = b + 1;
	while (nx < f->nblocks && g->skip_block[nx])
		nx++;
	if (join != nx)
		rv_j(T, join);
	return 1;
}

void rv_remat(struct cg *g, arena *tmp)
{
	const struct ir_func *f = g->f;
	struct thumb *T = g->T;
	g->remat = arena_alloc(tmp, (f->nregs + 1) * sizeof *g->remat);
	memset(g->remat, 0, (f->nregs + 1) * sizeof *g->remat);
	uint8_t *defs = arena_alloc(tmp, f->nregs + 1);
	memset(defs, 0, f->nregs + 1);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			uint32_t r = f->blocks[b].ins[i].dst;
			if (r != IR_NONE && r < f->nregs && defs[r] < 2)
				defs[r]++;
		}
	/* to a fixed point: a field of a static's address may come before the
	 * address's definition in the blocks' order */
	for (int more = 1, round = 0; more && round < 8; round++) {
		more = 0;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				uint32_t r = in->dst, a = 0;
				if (r == IR_NONE || r >= f->nregs || r < f->nparams || defs[r] != 1 || g->remat[r])
					continue;
				if (in->op == IR_GLOBAL && in->glob && in->glob->id < T->nids && !T->img->lib) {
					/* a library's statics move (§15): their addresses stay relocated */
					uint32_t si = T->static_of_id[in->glob->id];
					if (si != UINT32_MAX && T->img->statics[si].space == IRS_RAM)
						a = T->img->statics[si].addr;
				} else if ((in->op == IR_FIELD || in->op == IR_PAYLOAD) && in->a[0].kind == IRO_REG &&
					   in->a[0].reg < f->nregs && g->remat[in->a[0].reg]) {
					struct type *t = pointee(g, &in->a[0]);
					if (t)
						a = g->remat[in->a[0].reg] + field_off(t, in);
				} else if (in->op == IR_ELEM && in->a[0].kind == IRO_REG && in->a[1].kind == IRO_IMM &&
					   in->a[0].reg < f->nregs && g->remat[in->a[0].reg]) {
					struct type *prt = otype(g, &in->a[0], NULL), *at = pointee(g, &in->a[0]);
					if (at && at->kind == TY_ARRAY && !is_fat(prt) && at->sub != ARR_CAP) {
						type_layout(at->a);
						uint32_t es = align_up(at->a->size, at->a->align);
						a = g->remat[in->a[0].reg] + (uint32_t)in->a[1].imm * es;
					}
				} else if (in->op == IR_COPY && T->rvx->gpbase && in->a[0].kind == IRO_REG &&
					   in->a[0].reg < f->nregs && g->remat[in->a[0].reg]) {
					/* a copy of one, when gp makes its uses free (§5) */
					a = g->remat[in->a[0].reg];
				}
				if (a) {
					g->remat[r] = a;
					more = 1;
				}
			}
	}
}

void rv_gen_insn(struct cg *g, uint32_t b, uint32_t i)
{
	struct thumb *T = g->T;
	const struct rv32 *R = T->rvx;
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	uint32_t next = b + 1;
	while (g->skip_block && next < g->f->nblocks && g->skip_block[next])
		next++;
	g->sp = in->sp;
	g->cur_block = b;
	T->src_file = in->sp.file + 1;
	T->src_pos = in->sp.start + 1;
	g->pos = g->ra.pos[b] + i;
	struct type *dt = in->dst != IR_NONE ? rty(g, in->dst) : NULL;
	uint32_t was_pending = g->pa_reg;
	if (dt && dt->kind == TY_FLOAT) {
		unsupported(g, "f32 (no part of this backend has an FPU, CAPS.fpu32)");
		return;
	}
	/* a constant address in SRAM, made where it is used (§6.2) */
	if (in->dst != IR_NONE && g->remat && g->remat[in->dst] &&
	    (in->op == IR_GLOBAL || in->op == IR_FIELD || in->op == IR_PAYLOAD || in->op == IR_ELEM ||
	     in->op == IR_COPY))
		return;
	if (in->op == IR_AND && (g->skip_next = bit_test(g, b, i, next)) != 0)
		return;
	switch (in->op) {
	case IR_COPY: {
		struct val d = dst_val(g, in), s = val_of(g, &in->a[0], dt);
		copy_val(g, &d, &s);
		break;
	}
	case IR_ADD: case IR_SUB: case IR_AND: case IR_OR: case IR_XOR: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct val a = val_of(g, &in->a[0], dt), c = val_of(g, &in->a[1], dt);
		if (d.n == 2) {
			bin64(g, in->op, &d, &a, &c);
			break;
		}
		int r = bin32(g, in->op, &d, &a, &c);
		if (in->op == IR_ADD || in->op == IR_SUB)
			norm(g, r, dt);
		put(g, &d, 0, r);
		break;
	}
	case IR_MUL: case IR_DIV: case IR_REM:
		gen_muldiv(g, in);
		break;
	case IR_SHL: case IR_SHR: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct val a = val_of(g, &in->a[0], dt);
		int left = in->op == IR_SHL, arith = !left && thumb_is_signed(dt);
		if (in->a[1].kind == IRO_IMM) {
			shift_imm(g, left, arith, &d, &a, (uint32_t)in->a[1].imm, dt);
			break;
		}
		struct type *nt = otype(g, &in->a[1], NULL);
		struct val c = val_of(g, &in->a[1], nt);
		if (d.n == 2) {
			struct val ops[2] = {a, c};
			uint32_t w[2] = {2, 1};
			call_helper(g, left ? RH_SHL64 : arith ? RH_SAR64 : RH_SHR64, ops, w, 2);
			from_a0(g, &d);
			break;
		}
		int ra = rw(g, &a, 0, T0), rn = rw(g, &c, 0, T1), rd = dr(&d, 0, T0);
		OP(left ? RV_SLL : arith ? RV_SRA : RV_SRL, rd, ra, rn, 0);
		if (left)
			norm(g, rd, dt);
		put(g, &d, 0, rd);
		break;
	}
	case IR_NEG: {
		struct val d = dst_val(g, in), a = val_of(g, &in->a[0], dt), z = val_imm(0, a.n);
		if (d.kind == V_NONE)
			break;
		if (d.n == 2) {
			bin64(g, IR_SUB, &d, &z, &a);
			break;
		}
		int ra = rw(g, &a, 0, T0), rd = dr(&d, 0, T0);
		OP(RV_SUB, rd, X_ZERO, ra, 0);
		norm(g, rd, dt);
		put(g, &d, 0, rd);
		break;
	}
	case IR_NOT: {
		struct val d = dst_val(g, in), a = val_of(g, &in->a[0], dt);
		if (d.kind == V_NONE)
			break;
		/* ~x read once, by the and (or, xor) after it: andn, orn, xnor (Zbb) */
		const struct ir_insn *nx = i + 1 < bl->n ? &bl->ins[i + 1] : NULL;
		if (R->zbb && nx && dt->kind != TY_BOOL && d.n == 1 && g->uses[in->dst] == 1 && nx->dst != IR_NONE &&
		    (nx->op == IR_AND || ((nx->op == IR_OR || nx->op == IR_XOR) && ssize(dt) == 4)) &&
		    nx->a[0].kind == IRO_REG && nx->a[1].kind == IRO_REG &&
		    (nx->a[0].reg == in->dst) != (nx->a[1].reg == in->dst)) {
			const struct ir_opnd *oo = &nx->a[nx->a[0].reg == in->dst ? 1 : 0];
			struct val o = val_of(g, oo, dt), nd = dst_val(g, nx);
			int ro = rw(g, &o, 0, T1), ra = rw(g, &a, 0, T0), rd = dr(&nd, 0, T0);
			OP(nx->op == IR_AND ? RV_ANDN : nx->op == IR_OR ? RV_ORN : RV_XNOR, rd, ro, ra, 0);
			put(g, &nd, 0, rd);
			g->skip_next = 1;
			break;
		}
		if (dt->kind == TY_BOOL) {
			int ra = rw(g, &a, 0, T0), rd = dr(&d, 0, T0);
			OP(RV_XORI, rd, ra, 0, 1);
			put(g, &d, 0, rd);
			break;
		}
		for (int w = 0; w < d.n; w++) {
			int ra = rw(g, &a, w, T0), rd = dr(&d, w, T0);
			OP(RV_XORI, rd, ra, 0, -1);
			if (d.n == 1 && !thumb_is_signed(dt))
				norm(g, rd, dt);
			put(g, &d, w, rd);
		}
		break;
	}
	case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE: {
		struct type *t = otype(g, &in->a[0], otype(g, &in->a[1], t_uint_bits(32)));
		if (t && t->kind == TY_FLOAT) {
			unsupported(g, "f32 (no part of this backend has an FPU, CAPS.fpu32)");
			break;
		}
		struct val a = val_of(g, &in->a[0], t), c = val_of(g, &in->a[1], t);
		const struct ir_insn *nx = i + 1 < bl->n ? &bl->ins[i + 1] : NULL;
		if (nx && nx->op == IR_CBR && nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst &&
		    g->uses[in->dst] == 1 && io_switch(g, b, i)) {
			g->skip_next = 1;
			break;
		}
		if (nx && nx->op == IR_CBR && nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst &&
		    g->uses[in->dst] == 1) {
			branch2(g, in->op, t, a, c, nx->succ[0], nx->succ[1], next);
			g->skip_next = 1;
			break;
		}
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		cmp_set(g, in->op, t, a, c, &d);
		break;
	}
	case IR_CAST: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct type *ft = otype(g, &in->a[0], dt);
		struct val a = val_of(g, &in->a[0], ft);
		gen_cast(g, &d, &a, ft, dt);
		break;
	}
	case IR_OVF_ADD: case IR_OVF_SUB: {
		/* the bool "it overflowed": the checked form with a flag for a trap */
		struct type *t = otype(g, &in->a[0], otype(g, &in->a[1], NULL));
		struct val a = val_of(g, &in->a[0], t), c = val_of(g, &in->a[1], t), d = dst_val(g, in);
		uint32_t n = ssize(t);
		int sgn = thumb_is_signed(t), add = in->op == IR_OVF_ADD;
		if (d.kind == V_NONE)
			break;
		if (n > 4 && !sgn && !add) {
			cmp_set(g, IR_LT, t, a, c, &d);
			break;
		}
		if (n > 4) {
			int ra = rw(g, &a, 0, T0), rb = rw(g, &c, 0, T1);
			if (add) {
				OP(RV_ADD, T0, ra, rb, 0);
				OP(RV_SLTU, T2, T0, rb, 0);
			} else {
				OP(RV_SLTU, T2, ra, rb, 0);
			}
			ra = rw(g, &a, 1, T0);
			rb = rw(g, &c, 1, T1);
			if (sgn) {
				OP(add ? RV_ADD : RV_SUB, X_TP, ra, rb, 0);
				OP(add ? RV_ADD : RV_SUB, X_TP, X_TP, T2, 0);
				OP(RV_XOR, T2, X_TP, ra, 0);
				OP(RV_XOR, T1, add ? X_TP : ra, rb, 0);
				OP(RV_AND, T2, T2, T1, 0);
				OP(RV_SRLI, T0, T2, 0, 31);
			} else {
				OP(RV_ADD, X_TP, ra, rb, 0);
				OP(RV_SLTU, T1, X_TP, rb, 0);
				OP(RV_ADD, X_TP, X_TP, T2, 0);
				OP(RV_SLTU, T2, X_TP, T2, 0);
				OP(RV_OR, T0, T1, T2, 0);
			}
			put(g, &d, 0, T0);
			break;
		}
		int ra = rw(g, &a, 0, T0), rb = rw(g, &c, 0, T1);
		OP(add ? RV_ADD : RV_SUB, X_TP, ra, rb, 0);
		if (n == 4 && !sgn) {
			if (add)
				OP(RV_SLTU, T0, X_TP, rb, 0);
			else
				OP(RV_SLTU, T0, ra, rb, 0);
		} else if (n == 4) {
			if (add)
				OP(RV_SLT, T2, X_TP, ra, 0);
			else
				OP(RV_SLT, T2, ra, X_TP, 0);
			OP(RV_SLT, T1, rb, X_ZERO, 0);
			OP(RV_XOR, T0, T2, T1, 0);
		} else if (!sgn) {
			if (add) {
				OP(RV_SRLI, T0, X_TP, 0, 8 * n);
				OP(RV_SLTU, T0, X_ZERO, T0, 0);
			} else {
				OP(RV_SRLI, T0, X_TP, 0, 31);
			}
		} else {
			norm_from(g, T2, X_TP, t);
			OP(RV_XOR, T0, T2, X_TP, 0);
			OP(RV_SLTU, T0, X_ZERO, T0, 0);
		}
		put(g, &d, 0, T0);
		break;
	}
	case IR_OVF_MUL: {
		struct type *t = otype(g, &in->a[0], otype(g, &in->a[1], NULL));
		struct val a = val_of(g, &in->a[0], t), c = val_of(g, &in->a[1], t), d = dst_val(g, in);
		int op, r1, r2;
		mul_fits(g, t, &a, &c, &op, &r1, &r2);
		/* fits: r1 == r2; overflowed: they differ */
		if (r2 == X_ZERO) {
			OP(RV_SLTU, T0, X_ZERO, r1, 0);
		} else {
			OP(RV_XOR, T0, r1, r2, 0);
			OP(RV_SLTU, T0, X_ZERO, T0, 0);
		}
		put(g, &d, 0, T0);
		break;
	}
	case IR_ADDR: {
		uint32_t off = g->slot_off[in->k];
		if (fold_addr(g, b, i)) {
			set_pending(g, in->dst, X_SP, (int32_t)off, 4);
			break;
		}
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		int rd = dr(&d, 0, T0);
		sp_addr(g, rd, off);
		put(g, &d, 0, rd);
		break;
	}
	case IR_GLOBAL: {
		struct val d = dst_val(g, in);
		uint32_t si = in->glob && in->glob->id < T->nids ? T->static_of_id[in->glob->id] : UINT32_MAX;
		if (si == UINT32_MAX)
			break;
		const struct thumb_static *st = &T->img->statics[si];
		/* a library's statics move: every address pc-relative, relocated
		 * (docs/rv32.md §15) */
		if (st->space == IRS_RAM && !T->img->lib) {
			/* in SRAM: an address known now (the statics are placed before
			 * selection), lui and a 12-bit offset the access takes; made at
			 * each use when this is the register's one definition */
			if (fold_addr(g, b, i)) {
				int32_t lo;
				int base = abs_base(g, st->addr, &lo);
				set_pending(g, in->dst, base, lo, g->align[in->dst]);
				break;
			}
			if (d.kind == V_NONE)
				break;
			int rd = dr(&d, 0, T0);
			rv_li(T, rd, st->addr);
			put(g, &d, 0, rd);
			break;
		}
		if (d.kind == V_NONE)
			break;
		int rd = dr(&d, 0, T0);
		rv_la(T, rd, T->static_sym[si], 0);   /* in the image: pc-relative */
		put(g, &d, 0, rd);
		break;
	}
	case IR_FNADDR: {   /* the address C calls a #[c_callback] fn at (docs/rv32.md §14) */
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE || !in->callee)
			break;
		int rd = dr(&d, 0, T0);
		rv_la(T, rd, T->fn_sym[in->callee->mark], 0);
		put(g, &d, 0, rd);
		break;
	}
	case IR_FIELD: case IR_PAYLOAD: {
		struct type *t = pointee(g, &in->a[0]);
		uint32_t off = t ? field_off(t, in) : 0;
		if (fold_addr(g, b, i)) {
			if (pending(g, &in->a[0])) {
				g->pa_reg = in->dst + 1;   /* a field of a folded address */
				g->pa_off += off;
				g->pa_align = g->align[in->dst];
				break;
			}
			struct val p = val_of(g, &in->a[0], t_uint_bits(32));
			if (p.kind == V_REG) {
				set_pending(g, in->dst, p.r[0], (int32_t)off, g->align[in->dst]);
				break;
			}
		}
		struct val d = dst_val(g, in);
		if (pending(g, &in->a[0])) {
			struct addr a = addr_of(g, &in->a[0], T2);
			int rd = dr(&d, 0, T0);
			rv_addi(T, rd, a.base, a.off + (int32_t)off, T1);
			put(g, &d, 0, rd);
			break;
		}
		if (d.kind == V_NONE)
			break;
		struct val p = val_of(g, &in->a[0], t_uint_bits(32));
		int rp = rw(g, &p, 0, T0), rd = dr(&d, 0, T0);
		rv_addi(T, rd, rp, (int32_t)off, T1);
		put(g, &d, 0, rd);
		break;
	}
	case IR_ELEM: case IR_MKSLICE: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct type *prt = otype(g, &in->a[0], NULL);
		struct type *at = pointee(g, &in->a[0]);
		assert(at && at->kind == TY_ARRAY);
		type_layout(at->a);
		uint32_t es = align_up(at->a->size, at->a->align), pre = 0, off = 0;
		if (at->sub == ARR_CAP)
			off = cap_prefix(at, &pre);
		struct val p = val_of(g, &in->a[0], prt);
		if (in->op == IR_ELEM && in->a[1].kind == IRO_IMM && fold_addr(g, b, i) && !is_fat(prt) &&
		    p.kind == V_REG) {
			set_pending(g, in->dst, p.r[0], (int32_t)(off + (uint32_t)in->a[1].imm * es), g->align[in->dst]);
			break;
		}
		/* the element's address in t0: base + index * size + prefix */
		if (in->a[1].kind == IRO_IMM) {
			int rp = rw(g, &p, 0, T0);
			rv_addi(T, T0, rp, (int32_t)(off + (uint32_t)in->a[1].imm * es), T1);
		} else {
			struct val ix = val_of(g, &in->a[1], t_uint_bits(32));
			int ri = rw(g, &ix, 0, T1), rp = rw(g, &p, 0, T0);
			int k = log2_exact(es);
			if (k >= 1 && k <= 3 && R->zba) {
				OP(k == 1 ? RV_SH1ADD : k == 2 ? RV_SH2ADD : RV_SH3ADD, T0, ri, rp, 0);
			} else {
				if (k > 0) {
					OP(RV_SLLI, T1, ri, 0, k);
					ri = T1;
				} else if (k < 0 && R->m) {
					rv_li(T, T2, es);
					OP(RV_MUL, T1, ri, T2, 0);
					ri = T1;
				} else if (k < 0) {
					/* no M: shifts and adds of the index, one per set bit of the size */
					rv_mv(g->T, T2, ri);
					OP(RV_ADDI, T1, X_ZERO, 0, 0);
					for (uint32_t e = es, sh = 0; e; e >>= 1, sh++) {
						if (e & 1) {
							if (sh) {
								OP(RV_SLLI, X_TP, T2, 0, sh);
								OP(RV_ADD, T1, T1, X_TP, 0);
							} else {
								OP(RV_ADD, T1, T1, T2, 0);
							}
						}
					}
					ri = T1;
				}
				OP(RV_ADD, T0, rp, ri, 0);
			}
			if (off)
				OP(RV_ADDI, T0, T0, 0, off);
		}
		if (in->op == IR_ELEM) {
			put(g, &d, 0, T0);
			break;
		}
		/* mkslice: the address of element lo, and hi - lo */
		struct val l = val_of(g, &in->a[1], t_uint_bits(32)), h = val_of(g, &in->a[2], t_uint_bits(32));
		rv_mv(g->T, XG, T0);
		struct val nv = val_none();
		int rl = bin32(g, IR_SUB, &nv, &h, &l);
		rv_mv(g->T, X_TP, rl);
		put2(g, &d, XG, X_TP);
		break;
	}
	case IR_LOAD:
		gen_load(g, in);
		break;
	case IR_STORE:
		gen_store(g, in);
		break;
	case IR_MEMCPY:
		gen_memcpy(g, in);
		break;
	case IR_FILL:
		gen_fill(g, in);
		break;
	case IR_LEN:
		gen_len(g, in);
		break;
	case IR_SET_LEN:
		gen_set_len(g, in);
		break;
	case IR_GET_TAG:
		gen_get_tag(g, in);
		break;
	case IR_SET_TAG:
		gen_set_tag(g, in);
		break;
	case IR_CALL:
		gen_call(g, in);
		break;
	case IR_INTRINSIC:
		gen_intrinsic(g, in);
		break;
	case IR_CHECK_ADD: case IR_CHECK_SUB: case IR_CHECK_MUL: case IR_CHECK_DIV:
	case IR_CHECK_NEG: case IR_CHECK_SHIFT: case IR_CHECK_LT: case IR_CHECK_LE:
		if (fuse_check(g, b, i)) {
			g->skip_next = 1;
			break;
		}
		gen_check(g, in);
		break;
	case IR_FIELD_RMW:
		gen_field_rmw(g, in);
		break;
	case IR_ISR_ENTER:
		break;
	case IR_BR:
		if (in->succ[0] != next)
			rv_j(T, in->succ[0]);
		break;
	case IR_CBR: {
		if (in->a[0].kind == IRO_IMM) {
			uint32_t t = in->succ[in->a[0].imm ? 0 : 1];
			if (t != next)
				rv_j(T, t);
			break;
		}
		struct val c = val_of(g, &in->a[0], NULL);
		int r = rw(g, &c, 0, T0);
		if (in->succ[0] == next) {
			rv_b(T, RV_BEQ, r, X_ZERO, in->succ[1]);
		} else {
			rv_b(T, RV_BNE, r, X_ZERO, in->succ[0]);
			if (in->succ[1] != next)
				rv_j(T, in->succ[1]);
		}
		break;
	}
	case IR_RET: {
		const struct rv_abi *fa = &R->abi[g->f->mark];
		if (in->n && fa->ret) {
			struct pm m[2];
			struct val v = val_of(g, &in->a[0], g->f->ret);
			int k = pm_add(m, 0, &v, fa->ret, X_A0);
			pmove(g, m, k);
		} else if (fa->retagg && g->res_slot != UINT32_MAX) {
			sp_load(g, X_A0, g->res_slot);
			if (fa->retsize > 4)
				sp_load(g, X_A1, g->res_slot + 4);
		}
		thumb_mi(T, TK_EPI);
		break;
	}
	case IR_ISR_EXIT:
		thumb_mi(T, TK_EPI);
		break;
	case IR_TRAP: {
		const struct ir_insn *pv = i ? &bl->ins[i - 1] : NULL;
		if (in->aux == IRT_UNREACHABLE && pv && pv->op == IR_CALL && pv->callee->ret &&
		    pv->callee->ret->kind == TY_NEVER)
			break;
		trap_call(g, in->aux);
		break;
	}
	default: {
		char buf[128];
		snprintf(buf, sizeof buf, "the IR instruction '%s'", ir_op_name(in->op));
		unsupported(g, buf);
		break;
	}
	}
	/* a folded address is for the next instruction only */
	if (g->pa_reg && g->pa_reg == was_pending)
		g->pa_reg = 0;
}
