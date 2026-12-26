/* Instruction selection for the Thumb backend (docs/thumb.md §6): one IR
 * instruction at a time, into the part being emitted (T->cur), over the
 * locations the register allocator chose (thumb_ra.c).
 *
 * Every scalar lives in one 32-bit register (two for an 8-byte value),
 * normalised: a value narrower than a word is zero-extended, or
 * sign-extended when its type is signed, so that comparisons and
 * widening casts need nothing. An operand that is not in a low register
 * (an immediate, a value in a high register or in the frame) is fetched
 * into a scratch register: at every position the allocator leaves at
 * least two low registers free, which `scratch` hands out. */

#include "thumb_impl.h"
#include "diag.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

int thumb_is_signed(const struct type *t)
{
	if (t && t->kind == TY_BITS)
		t = t->a;
	return t && t->kind == TY_INT && (t->flags & INT_SIGNED) && !(t->flags & INT_ENDIAN);
}

/* A big-endian byte-order type (u16be, u32be): its bytes are reversed
 * against a register's. A little-endian one (u16le, u32le) is the core's
 * own order, a plain unsigned integer here (docs/thumb.md §6.1). */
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
	error_at(g->sp, "%s is not supported by the Thumb backend", what);
	g->T->errors++;
}

static int log2_exact(uint64_t v)
{
	if (!v || (v & (v - 1)))
		return -1;
	int k = 0;
	while (!(v & 1)) {
		v >>= 1;
		k++;
	}
	return k;
}

/* ---- scratch ------------------------------------------------------------------ */

static void take(struct cg *g, int r)
{
	g->taken |= TBIT(r);
	g->written |= TBIT(r);
}

/* A low register free at this position and not yet handed out: the
 * caller-saved ones first, then callee-saved ones the function saves
 * anyway. */
static int try_scratch(struct cg *g)
{
	uint32_t avail = g->freem & ~g->taken & T_LOW;
	uint32_t saved = (g->ra.used | g->written) & T_SAVED_LOW;
	for (int r = 0; r < 4; r++)
		if (avail & TBIT(r)) {
			take(g, r);
			return r;
		}
	for (int r = 4; r < 8; r++)
		if (avail & saved & TBIT(r)) {
			take(g, r);
			return r;
		}
	for (int r = 4; r < 8; r++)
		if (avail & TBIT(r)) {
			take(g, r);
			return r;
		}
	return -1;
}

/* How many low registers try_scratch could still hand out. */
static int try_scratch_free(const struct cg *g)
{
	uint32_t avail = g->freem & ~g->taken & T_LOW;
	int n = 0;
	for (int r = 0; r < 8; r++)
		n += (avail >> r) & 1;
	return n;
}

static int scratch(struct cg *g)
{
	int r = try_scratch(g);
	if (r >= 0)
		return r;
	{
		char b[200];
		const struct ir_insn *x = &g->f->blocks[g->cur_block].ins[g->pos - g->ra.pos[g->cur_block]];
		fprintf(stderr, "thumb: no scratch in %s at %s (free 0x%x taken 0x%x)\n", g->f->name,
			ir_insn_str(g->f, x, b, sizeof b), g->freem, g->taken);
	}
	assert(!"thumb: no scratch register");
	return R3;
}

static int is_scratch(const struct cg *g, int r)
{
	return r >= 0 && r < 8 && (g->taken & TBIT(r));
}

static void release(struct cg *g, int r)
{
	if (is_scratch(g, r))
		g->taken &= ~TBIT(r);
}

/* A low register to push and use when no scratch is left (docs/thumb.md
 * §5): not in avoid. SP-relative offsets account for the push. */
static int borrow(struct cg *g, uint32_t avoid, int force)
{
	uint32_t avail = g->freem & ~g->taken & T_LOW & ~avoid;
	if (force)
		avoid |= g->freem & ~g->taken & T_LOW;
	for (int r = 0; r < 8 && !force; r++)
		if (avail & TBIT(r)) {
			take(g, r);
			return r | 0x100;   /* not pushed */
		}
	for (int r = 7; r >= 0; r--)
		if (!(avoid & TBIT(r))) {
			thumb_list(g->T, CM_PUSH, 0, (uint16_t)TBIT(r));
			g->sp_adj += 4;
			if (g->borrowed < g->sp_adj)
				g->borrowed = g->sp_adj;
			g->written |= TBIT(r);
			return r;
		}
	assert(!"thumb: nothing to borrow");
	return R7;
}

static void unborrow(struct cg *g, int b)
{
	if (b & 0x100) {
		release(g, b & 0xff);
		return;
	}
	thumb_list(g->T, CM_POP, 0, (uint16_t)TBIT(b));
	g->sp_adj -= 4;
}

/* A scratch register not in avoid, else a borrowed one (unborrow it). */
static int pick_or_borrow(struct cg *g, uint32_t avoid)
{
	return borrow(g, avoid, 0);
}

/* ---- the frame ------------------------------------------------------------------- */

/* An ARMv8-M Main instruction of three registers and one more (Ra, RdHi). */
static struct thumb_mi *t2_op(struct cg *g, int op, int rd, int rn, int rm, int ra)
{
	struct cm_insn i;
	memset(&i, 0, sizeof i);
	i.op = (uint8_t)op;
	i.rd = (uint8_t)rd, i.rn = (uint8_t)rn, i.rm = (uint8_t)rm, i.ra = (uint8_t)ra;
	g->written |= TBIT(rd);
	if (op == CM_UMULL || op == CM_SMULL || op == CM_UMLAL || op == CM_SMLAL)
		g->written |= TBIT(ra);
	return thumb_t2(g->T, &i);
}

static void mov(struct cg *g, int d, int s)
{
	if (d != s)
		thumb_op(g->T, CM_MOV_HI, d, d, s, 0);
}

/* rt <- the word at SP + off. */
static void sp_ldr(struct cg *g, int rt, uint32_t off)
{
	off += (uint32_t)g->sp_adj;
	if (off <= 1020 && !(off & 3)) {
		thumb_op(g->T, CM_LDR_SP, rt, RSP, 0, (int32_t)off);
		return;
	}
	thumb_lit(g->T, rt, off, UINT32_MAX);
	thumb_op(g->T, CM_ADD_HI, rt, rt, RSP, 0);
	thumb_op(g->T, CM_LDR_I, rt, rt, 0, 0);
}

/* rd <- SP + off. */
static void sp_addr(struct cg *g, int rd, uint32_t off)
{
	off += (uint32_t)g->sp_adj;
	if (off <= 1020 && !(off & 3)) {
		thumb_op(g->T, CM_ADD_RSP, rd, RSP, 0, (int32_t)off);
		return;
	}
	thumb_lit(g->T, rd, off, UINT32_MAX);
	thumb_op(g->T, CM_ADD_HI, rd, rd, RSP, 0);
}

/* The word at SP + off <- rt. */
static void sp_str(struct cg *g, int rt, uint32_t off)
{
	if (off + (uint32_t)g->sp_adj <= 1020 && !((off + (uint32_t)g->sp_adj) & 3)) {
		thumb_op(g->T, CM_STR_SP, rt, RSP, 0, (int32_t)(off + (uint32_t)g->sp_adj));
		return;
	}
	int b = borrow(g, TBIT(rt), 0);
	sp_addr(g, b & 0xff, off);
	thumb_op(g->T, CM_STR_I, rt, b & 0xff, 0, 0);
	unborrow(g, b);
}

/* ---- values ------------------------------------------------------------------- */

enum { V_NONE, V_IMM, V_REG, V_HIGH, V_STACK };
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

static struct val val_reg(const struct cg *g, uint32_t r)
{
	const struct thumb_loc *l = &g->ra.loc[r];
	struct val v;
	memset(&v, 0, sizeof v);
	v.n = l->n ? l->n : (uint8_t)nwords(rty(g, r));
	switch (l->kind) {
	case TL_REG: v.kind = V_REG; break;
	case TL_HIGH: v.kind = V_HIGH; break;
	case TL_STACK: v.kind = V_STACK; break;
	default: v.kind = V_NONE; break;
	}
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

static struct val dst_val(const struct cg *g, const struct ir_insn *in)
{
	if (in->dst == IR_NONE || in->dst >= g->f->nregs) {
		struct val v;
		memset(&v, 0, sizeof v);
		v.kind = V_NONE;
		v.n = 1;
		return v;
	}
	return val_reg(g, in->dst);
}

/* Word w of v in register r (nf: keep the flags). */
static void get_into(struct cg *g, const struct val *v, int w, int r, int nf)
{
	switch (v->kind) {
	case V_REG: mov(g, r, v->r[w]); break;
	case V_HIGH: mov(g, r, v->r[w]); break;
	case V_STACK: sp_ldr(g, r, v->off + 4u * (uint32_t)w); break;
	case V_IMM: thumb_imm(g->T, r, (uint32_t)(v->imm >> (32 * w)), !nf); break;
	default: break;
	}
}

/* A low register holding word w of v: its own, or a scratch. */
static int get(struct cg *g, const struct val *v, int w, int nf)
{
	if (v->kind == V_REG)
		return v->r[w];
	int s = scratch(g);
	get_into(g, v, w, s, nf);
	return s;
}

/* The register to compute word w of d into: its own, else pref when that
 * is a scratch of this instruction, else a new scratch. */
static int dreg(struct cg *g, const struct val *d, int w, int pref)
{
	if (d->kind == V_REG)
		return d->r[w];
	if (is_scratch(g, pref))
		return pref;
	return scratch(g);
}

/* Word w of d <- register r (flags kept). */
static void put(struct cg *g, const struct val *d, int w, int r)
{
	switch (d->kind) {
	case V_REG: mov(g, d->r[w], r); break;
	case V_HIGH: mov(g, d->r[w], r); break;
	case V_STACK: sp_str(g, r, d->off + 4u * (uint32_t)w); break;
	default: break;
	}
}

static void alu(struct cg *g, int op, int rdn, int rm);

static void copy_val(struct cg *g, const struct val *d, const struct val *s)
{
	if (d->kind == V_NONE)
		return;
	uint32_t n = d->n < s->n ? d->n : s->n;
	if (n == 2 && d->kind == V_REG && s->kind != V_IMM && s->kind != V_STACK &&
	    d->r[0] == s->r[1]) {
		if (d->r[1] == s->r[0]) {   /* swapped: three eors (both are low) */
			alu(g, CM_EOR, d->r[0], d->r[1]);
			alu(g, CM_EOR, d->r[1], d->r[0]);
			alu(g, CM_EOR, d->r[0], d->r[1]);
			return;
		}
		/* the low word lands on the source's high one: the high word first */
		mov(g, d->r[1], s->r[1]);
		mov(g, d->r[0], s->r[0]);
		return;
	}
	for (uint32_t w = 0; w < n; w++) {
		if (d->kind == V_REG) {
			get_into(g, s, (int)w, d->r[w], 0);
		} else if (s->kind == V_REG || s->kind == V_HIGH) {
			if (s->kind == V_HIGH && d->kind == V_HIGH) {
				mov(g, d->r[w], s->r[w]);
				continue;
			}
			int r = get(g, s, (int)w, 0);
			put(g, d, (int)w, r);
			release(g, r);
		} else {
			int r = get(g, s, (int)w, 0);
			put(g, d, (int)w, r);
			release(g, r);
		}
	}
	if (d->n == 2 && n == 1) {   /* a word into a pair: the high word 0 */
		struct val z = val_imm(0, 1);
		if (d->kind == V_REG) {
			get_into(g, &z, 0, d->r[1], 0);
		} else {
			int r = get(g, &z, 0, 0);
			put(g, d, 1, r);
			release(g, r);
		}
	}
}

/* Normalises register r to type t (docs/thumb.md §6.1). */
static void norm(struct cg *g, int r, const struct type *t)
{
	if (!t || t->kind == TY_BOOL)
		return;
	uint32_t s = ssize(t);
	int sg = thumb_is_signed(t);
	if (s == 1)
		thumb_op(g->T, sg ? CM_SXTB : CM_UXTB, r, 0, r, 0);
	else if (s == 2)
		thumb_op(g->T, sg ? CM_SXTH : CM_UXTH, r, 0, r, 0);
}

/* An ALU instruction of the 0x4000 group: rdn <- rdn op rm. */
static void alu(struct cg *g, int op, int rdn, int rm)
{
	thumb_op(g->T, op, rdn, rdn, rm, 0);
}

/* ---- arithmetic ------------------------------------------------------------------- */

static int is_commutative(int op)
{
	return op == IR_ADD || op == IR_AND || op == IR_OR || op == IR_XOR || op == IR_MUL;
}

static int alu_op(int irop)
{
	switch (irop) {
	case IR_AND: return CM_AND;
	case IR_OR: return CM_ORR;
	case IR_XOR: return CM_EOR;
	case IR_MUL: return CM_MUL;
	default: return CM_UNDEF;
	}
}

/* rd <- ra + k (k a 32-bit constant), with flags. */
static void add_imm(struct cg *g, int rd, int ra, uint32_t k)
{
	int32_t s = (int32_t)k;
	if (s >= 0 && s <= 7) {
		thumb_op(g->T, CM_ADD_I3, rd, ra, 0, s);
	} else if (s < 0 && s >= -7) {
		thumb_op(g->T, CM_SUB_I3, rd, ra, 0, -s);
	} else if (s >= 0 && s <= 255) {
		mov(g, rd, ra);
		thumb_op(g->T, CM_ADD_I8, rd, rd, 0, s);
	} else if (s < 0 && s >= -255) {
		mov(g, rd, ra);
		thumb_op(g->T, CM_SUB_I8, rd, rd, 0, -s);
	} else {
		/* the constant in a scratch register; with none left, in rd
		 * itself, else in a borrowed one (docs/thumb.md §5) */
		int t = try_scratch(g);
		if (t >= 0) {
			thumb_imm(g->T, t, k, 1);
			thumb_op(g->T, CM_ADD_R, rd, ra, t, 0);
			release(g, t);
		} else if (rd != ra && rd < 8 && ra < 8) {
			thumb_imm(g->T, rd, k, 1);
			thumb_op(g->T, CM_ADD_R, rd, rd, ra, 0);
		} else {
			int b = borrow(g, (rd < 8 ? TBIT(rd) : 0u) | (ra < 8 ? TBIT(ra) : 0u), 1);
			thumb_imm(g->T, b, k, 1);
			thumb_op(g->T, CM_ADD_R, rd, ra, b, 0);
			unborrow(g, b);
		}
	}
}

/* A 32-bit binary operation d <- a op b (op an IR opcode among add, sub,
 * and, or, xor, mul), without normalisation. Returns the register that
 * holds the result (written to d by the caller with put). */
/* The operands' scratch registers, read for the last time: free again for
 * what the expansion still needs (a range test after the operation). */
static int ops_done(struct cg *g, int rd, int ra, int rb)
{
	if (ra != rd)
		release(g, ra);
	if (rb != rd && rb != ra)
		release(g, rb);
	return rd;
}

/* A 32-bit data-processing instruction of a modified immediate (no flags
 * set; a compare sets them). */
static void t2_op_imm(struct cg *g, int op, int rd, int rn, uint32_t k)
{
	struct cm_insn i;
	memset(&i, 0, sizeof i);
	i.op = (uint8_t)op;
	i.rd = (uint8_t)rd, i.rn = (uint8_t)rn;
	i.imm = (int32_t)k;
	if (op != CM_CMP_W && op != CM_CMN_W && op != CM_TST_W)
		g->written |= TBIT(rd);
	thumb_t2(g->T, &i);
}

static int bin32(struct cg *g, int op, const struct val *d, const struct val *a,
		 const struct val *b)
{
	if (a->kind == V_IMM && is_commutative(op)) {
		const struct val *t = a;
		a = b;
		b = t;
	}
	if (op == IR_ADD || op == IR_SUB) {
		if (b->kind == V_IMM) {
			uint32_t k = (uint32_t)b->imm;
			if (op == IR_SUB)
				k = 0u - k;
			int ra = get(g, a, 0, 0);
			int rd = dreg(g, d, 0, ra);
			add_imm(g, rd, ra, k);
			return ops_done(g, rd, ra, -1);
		}
		int ra = get(g, a, 0, 0), rb = get(g, b, 0, 0);
		int rd = dreg(g, d, 0, is_scratch(g, ra) ? ra : rb);
		thumb_op(g->T, op == IR_ADD ? CM_ADD_R : CM_SUB_R, rd, ra, rb, 0);
		return ops_done(g, rd, ra, rb);
	}
	if (op == IR_AND && b->kind == V_IMM) {
		uint32_t k = (uint32_t)b->imm;
		int lz = __builtin_clz(k | 1), tz = k ? __builtin_ctz(k) : 0;
		if (k == 0xff || k == 0xffff) {
			int ra = get(g, a, 0, 0);
			int rd = dreg(g, d, 0, ra);
			thumb_op(g->T, k == 0xff ? CM_UXTB : CM_UXTH, rd, 0, ra, 0);
			return rd;
		}
		if (k && k != 0xffffffffu && log2_exact((uint64_t)k + 1) >= 0) {   /* 2^n - 1 */
			int ra = get(g, a, 0, 0);
			int rd = dreg(g, d, 0, ra);
			thumb_op(g->T, CM_LSL_I, rd, 0, ra, lz);
			thumb_op(g->T, CM_LSR_I, rd, 0, rd, lz);
			return rd;
		}
		if (k && k != 0xffffffffu && (k >> tz) == (0xffffffffu >> tz)) {   /* high bits */
			int ra = get(g, a, 0, 0);
			int rd = dreg(g, d, 0, ra);
			thumb_op(g->T, CM_LSR_I, rd, 0, ra, tz);
			thumb_op(g->T, CM_LSL_I, rd, 0, rd, tz);
			return rd;
		}
		if (~k <= 255) {   /* bics with the complement */
			int ra = get(g, a, 0, 0);
			int t = scratch(g);
			thumb_op(g->T, CM_MOV_I, t, t, 0, (int32_t)~k);
			int rd = dreg(g, d, 0, ra);
			mov(g, rd, ra);
			alu(g, CM_BIC, rd, t);
			release(g, t);
			return rd;
		}
	}
	if (g->T->v8m && b->kind == V_IMM && (op == IR_AND || op == IR_OR || op == IR_XOR)) {
		/* AND.W, BIC.W, ORR.W, EOR.W of a modified immediate (docs/thumb.md §6.10) */
		uint32_t k = (uint32_t)b->imm;
		int t2 = thumb_mod_imm(k) ? (op == IR_AND ? CM_AND_W : op == IR_OR ? CM_ORR_W : CM_EOR_W)
			: op == IR_AND && thumb_mod_imm(~k) ? CM_BIC_W : -1;
		if (t2 >= 0) {
			int ra = get(g, a, 0, 0);
			int rd = dreg(g, d, 0, is_scratch(g, ra) ? ra : -1);
			t2_op_imm(g, t2, rd, ra, t2 == CM_BIC_W ? ~k : k);
			return ops_done(g, rd, ra, -1);
		}
	}
	int ra = get(g, a, 0, 0), rb = get(g, b, 0, 0);
	int aop = alu_op(op);
	int rd = dreg(g, d, 0, is_scratch(g, ra) ? ra : rb);
	if (rd == rb && rd != ra) {
		alu(g, aop, rd, ra);   /* commutative */
	} else {
		mov(g, rd, ra);
		alu(g, aop, rd, rb);
	}
	return ops_done(g, rd, ra, rb);
}

/* Is the instruction just before (block b, index i) a check that has
 * already made sure this add/sub fits its type (so it needs no
 * normalisation)? */
static int checked_before(const struct cg *g, const struct ir_insn *in, uint32_t b, uint32_t i)
{
	if (!i)
		return 0;
	const struct ir_insn *c = &g->f->blocks[b].ins[i - 1];
	int want = in->op == IR_ADD ? IR_CHECK_ADD : in->op == IR_SUB ? IR_CHECK_SUB : IR_CHECK_MUL;
	if (c->op != want || c->n != 2 || in->n != 2)
		return 0;
	for (int k = 0; k < 2; k++) {
		const struct ir_opnd *x = &c->a[k], *y = &in->a[k];
		if (x->kind != y->kind || (x->kind == IRO_REG ? x->reg != y->reg : x->imm != y->imm))
			return 0;
	}
	return 1;
}

static void gen_bin64(struct cg *g, int op, const struct val *d, const struct val *a,
		      const struct val *b)
{
	if (op == IR_AND || op == IR_OR || op == IR_XOR) {
		for (int w = 0; w < 2; w++) {
			struct val aw = *a, bw = *b, dw = *d;
			if (aw.kind == V_IMM)
				aw.imm >>= 32 * w;
			if (bw.kind == V_IMM)
				bw.imm >>= 32 * w;
			aw.imm &= 0xffffffffu;
			bw.imm &= 0xffffffffu;
			if (aw.kind != V_IMM) {
				aw.r[0] = aw.r[w];
				aw.off += 4u * (uint32_t)w;
			}
			if (bw.kind != V_IMM) {
				bw.r[0] = bw.r[w];
				bw.off += 4u * (uint32_t)w;
			}
			dw.r[0] = dw.r[w];
			dw.off += 4u * (uint32_t)w;
			uint32_t mark = g->taken;
			int r = bin32(g, op, &dw, &aw, &bw);
			put(g, &dw, 0, r);
			g->taken = mark;
		}
		return;
	}
	/* add, sub: the low words set the carry, the high words use it;
	 * nothing in between may change the flags (mov, ldr, str do not). */
	for (int w = 0; w < 2; w++) {
		uint32_t mark = g->taken;
		int ra = get(g, a, w, w > 0), rb = get(g, b, w, w > 0);
		int rd = dreg(g, d, w, is_scratch(g, ra) ? ra : -1);
		if (w == 0) {
			thumb_op(g->T, op == IR_ADD ? CM_ADD_R : CM_SUB_R, rd, ra, rb, 0);
		} else if (rd == rb && rd != ra) {
			if (op == IR_ADD) {
				alu(g, CM_ADC, rd, ra);
			} else {
				int t = is_scratch(g, ra) ? ra : scratch(g);
				mov(g, t, ra);
				alu(g, CM_SBC, t, rb);
				mov(g, rd, t);
			}
		} else {
			mov(g, rd, ra);
			alu(g, op == IR_ADD ? CM_ADC : CM_SBC, rd, rb);
		}
		put(g, d, w, rd);
		g->taken = mark;
	}
}

/* d <- a shifted by the constant k (left, or right: arith for a signed
 * type). */
static void shift_imm(struct cg *g, int left, int arith, const struct val *d, const struct val *a,
		      uint32_t k, const struct type *ty)
{
	if (d->n == 1) {
		uint32_t mark = g->taken;
		int ra = get(g, a, 0, 0);
		int rd = dreg(g, d, 0, ra);
		if (k == 0)
			mov(g, rd, ra);
		else if (k >= 32 && !arith)
			thumb_op(g->T, CM_MOV_I, rd, rd, 0, 0);
		else
			thumb_op(g->T, left ? CM_LSL_I : arith ? CM_ASR_I : CM_LSR_I, rd, 0, ra,
				 (int32_t)(k > 31 ? (left ? 31 : 32) : k));
		if (left)
			norm(g, rd, ty);
		put(g, d, 0, rd);
		g->taken = mark;
		return;
	}
	k &= 63;
	if (k == 0) {
		copy_val(g, d, a);
		return;
	}
	uint32_t mark = g->taken;
	if (left) {
		if (k >= 32) {
			int ra = get(g, a, 0, 0);
			int rd = dreg(g, d, 1, ra);
			thumb_op(g->T, CM_LSL_I, rd, 0, ra, (int32_t)(k - 32));
			put(g, d, 1, rd);
			g->taken = mark;
			int z = dreg(g, d, 0, -1);
			thumb_op(g->T, CM_MOV_I, z, z, 0, 0);
			put(g, d, 0, z);
		} else {
			int ra = get(g, a, 0, 0);
			int t = scratch(g);
			thumb_op(g->T, CM_LSR_I, t, 0, ra, (int32_t)(32 - k));
			release(g, ra);
			int rh = get(g, a, 1, 0);
			int rd = dreg(g, d, 1, rh);
			thumb_op(g->T, CM_LSL_I, rd, 0, rh, (int32_t)k);
			alu(g, CM_ORR, rd, t);
			put(g, d, 1, rd);
			g->taken = mark;
			ra = get(g, a, 0, 0);
			rd = dreg(g, d, 0, ra);
			thumb_op(g->T, CM_LSL_I, rd, 0, ra, (int32_t)k);
			put(g, d, 0, rd);
		}
	} else {
		int sop = arith ? CM_ASR_I : CM_LSR_I;
		if (k >= 32) {
			int rh = get(g, a, 1, 0);
			int rd = dreg(g, d, 0, rh);
			if (k == 32)
				mov(g, rd, rh);
			else
				thumb_op(g->T, sop, rd, 0, rh, (int32_t)(k - 32));
			put(g, d, 0, rd);
			g->taken = mark;
			rh = get(g, a, 1, 0);
			rd = dreg(g, d, 1, rh);
			if (arith)
				thumb_op(g->T, CM_ASR_I, rd, 0, rh, 32);
			else
				thumb_op(g->T, CM_MOV_I, rd, rd, 0, 0);
			put(g, d, 1, rd);
		} else {
			int rh = get(g, a, 1, 0);
			int t = scratch(g);
			thumb_op(g->T, CM_LSL_I, t, 0, rh, (int32_t)(32 - k));
			release(g, rh);
			int rl = get(g, a, 0, 0);
			int rd = dreg(g, d, 0, rl);
			thumb_op(g->T, CM_LSR_I, rd, 0, rl, (int32_t)k);
			alu(g, CM_ORR, rd, t);
			put(g, d, 0, rd);
			g->taken = mark;
			rh = get(g, a, 1, 0);
			rd = dreg(g, d, 1, rh);
			thumb_op(g->T, sop, rd, 0, rh, (int32_t)k);
			put(g, d, 1, rd);
		}
	}
	g->taken = mark;
}

/* ---- conditions ------------------------------------------------------------------- */

static int cond_of(int irop, int sgn)
{
	switch (irop) {
	case IR_EQ: return C_EQ;
	case IR_NE: return C_NE;
	case IR_LT: return sgn ? C_LT : C_LO;
	case IR_LE: return sgn ? C_LE : C_LS;
	case IR_GT: return sgn ? C_GT : C_HI;
	default: return sgn ? C_GE : C_HS;
	}
}

static int invert(int c)
{
	return c ^ 1;
}

/* Compares a with b (of type t) for op; returns the condition that holds
 * when op is true. */
static int fcompare(struct cg *g, int op, const struct type *ty, struct val a, struct val b);
static int io_switch(struct cg *g, uint32_t b, uint32_t i);
static void preds(struct cg *g);
static int is_cmp(int op);
static struct thumb_loop *rotated(struct cg *g, uint32_t h, int *stay);
static int iv_fits(const struct cg *g, const struct ir_insn *in, uint32_t b);

static int compare(struct cg *g, int op, const struct type *ty, struct val a, struct val b)
{
	if (ty && ty->kind == TY_FLOAT)
		return fcompare(g, op, ty, a, b);
	int sgn = thumb_is_signed(ty);
	uint32_t mark = g->taken;
	if (a.n == 2 || b.n == 2) {
		a.n = b.n = 2;
		if (op == IR_EQ || op == IR_NE) {
			uint32_t done = thumb_label(g->T);
			for (int w = 0; w < 2; w++) {
				int ra = get(g, &a, w, 0);
				if (b.kind == V_IMM && ((b.imm >> (32 * w)) & 0xffffffffu) <= 255) {
					thumb_op(g->T, CM_CMP_I, ra, ra, 0, (int32_t)((b.imm >> (32 * w)) & 0xff));
				} else {
					int rb = get(g, &b, w, 0);
					thumb_op(g->T, CM_CMP_R, ra, ra, rb, 0);
				}
				g->taken = mark;
				if (w == 0)
					thumb_b(g->T, C_NE, done);
			}
			thumb_place(g->T, done);
			return op == IR_EQ ? C_EQ : C_NE;
		}
		if (op == IR_GT || op == IR_LE) {   /* b < a, b >= a */
			struct val x = a;
			a = b;
			b = x;
			op = op == IR_GT ? IR_LT : IR_GE;
		}
		int ra = get(g, &a, 0, 0);
		if (b.kind == V_IMM && (b.imm & 0xffffffffu) <= 255) {
			thumb_op(g->T, CM_CMP_I, ra, ra, 0, (int32_t)(b.imm & 0xff));
		} else {
			int rb = get(g, &b, 0, 0);
			thumb_op(g->T, CM_CMP_R, ra, ra, rb, 0);
			release(g, rb);
		}
		release(g, ra);
		int s = scratch(g);
		get_into(g, &a, 1, s, 1);
		int rb = get(g, &b, 1, 1);
		alu(g, CM_SBC, s, rb);
		g->taken = mark;
		return op == IR_LT ? (sgn ? C_LT : C_LO) : (sgn ? C_GE : C_HS);
	}
	if (a.kind == V_IMM && b.kind != V_IMM) {
		struct val x = a;
		a = b;
		b = x;
		op = op == IR_LT ? IR_GT : op == IR_GT ? IR_LT : op == IR_LE ? IR_GE : op == IR_GE ? IR_LE : op;
	}
	int ra = get(g, &a, 0, 0);
	if (b.kind == V_IMM && (uint32_t)b.imm <= 255) {
		thumb_op(g->T, CM_CMP_I, ra, ra, 0, (int32_t)b.imm);
	} else if (g->T->v8m && b.kind == V_IMM && thumb_mod_imm((uint32_t)b.imm)) {
		t2_op_imm(g, CM_CMP_W, ra, ra, (uint32_t)b.imm);   /* cmp.w */
	} else if (g->T->v8m && b.kind == V_IMM && thumb_mod_imm(0u - (uint32_t)b.imm)) {
		t2_op_imm(g, CM_CMN_W, ra, ra, 0u - (uint32_t)b.imm);   /* cmn.w */
	} else if (b.kind == V_IMM && (uint32_t)(0u - (uint32_t)b.imm) <= 255 &&
		   (op == IR_EQ || op == IR_NE)) {
		int t = scratch(g);
		thumb_op(g->T, CM_MOV_I, t, t, 0, (int32_t)(0u - (uint32_t)b.imm));
		thumb_op(g->T, CM_CMN, ra, ra, t, 0);
	} else {
		int rb = get(g, &b, 0, 0);
		thumb_op(g->T, CM_CMP_R, ra, ra, rb, 0);
	}
	g->taken = mark;
	return cond_of(op, sgn);
}

/* d <- 1 when cond holds (the flags of the instruction just before), else 0. */
static void seNULL(struct cg *g, const struct val *d, int cond)
{
	if (d->kind == V_NONE)
		return;
	uint32_t mark = g->taken;
	int rd = dreg(g, d, 0, -1);
	if (g->T->v8m) {
		/* ite c ; movc rd, #1 ; mov!c rd, #0 (the 16-bit MOVS, which an IT
		 * block keeps from setting the flags: docs/thumb.md §6.10) */
		struct cm_insn it;
		memset(&it, 0, sizeof it);
		it.op = CM_IT;
		it.cond = (uint8_t)cond;
		it.imm = (int32_t)((~(unsigned)cond & 1) << 3 | 4);
		thumb_t2(g->T, &it);
		thumb_op(g->T, CM_MOV_I, rd, rd, 0, 1);
		thumb_op(g->T, CM_MOV_I, rd, rd, 0, 0);
		put(g, d, 0, rd);
		g->taken = mark;
		return;
	}
	uint32_t yes = thumb_label(g->T), done = thumb_label(g->T);
	thumb_b(g->T, cond, yes);
	thumb_op(g->T, CM_MOV_I, rd, rd, 0, 0);
	thumb_b(g->T, C_AL, done);
	thumb_place(g->T, yes);
	thumb_op(g->T, CM_MOV_I, rd, rd, 0, 1);
	thumb_place(g->T, done);
	put(g, d, 0, rd);
	g->taken = mark;
}

/* Branches to t when cond holds, else to f; next is the block that follows. */
/* B<cond>; on ARMv8-M Main, after `cmp rn, #0` with eq or ne, CBZ or
 * CBNZ in its place (docs/thumb.md §6.10), which layout turns back into
 * the compare and B<cond> when the target is behind it or more than 126
 * bytes ahead. The flags of the compare are read by this branch alone. */
static void cbranch(struct cg *g, int cond, uint32_t label)
{
	struct thumb *T = g->T;
	struct thumb_fn *fn = T->cur;
	struct thumb_mi *p = fn->nmi ? &fn->mi[fn->nmi - 1] : NULL;
	if (T->v8m && (cond == C_EQ || cond == C_NE) && p && p->kind == TK_OP &&
	    p->op == CM_CMP_I && p->imm == 0 && p->rd < 8) {
		uint8_t r = p->rd;
		fn->nmi--;
		thumb_b(T, cond, label);
		fn->mi[fn->nmi - 1].flags = TB_CB;
		fn->mi[fn->nmi - 1].rn = r;
		return;
	}
	thumb_b(T, cond, label);
}

static void branch2(struct cg *g, int cond, uint32_t t, uint32_t f, uint32_t next)
{
	if (t == next) {
		cbranch(g, invert(cond), f);
		return;
	}
	cbranch(g, cond, t);
	if (f != next)
		thumb_b(g->T, C_AL, f);
}

/* ---- casts --------------------------------------------------------------------------- */

/* Reverses the bytes of the n-byte value of a (one or two words) into d. */
static void byte_swap(struct cg *g, const struct val *d, const struct val *a, uint32_t n, int sgn)
{
	uint32_t mark = g->taken;
	if (n <= 4) {
		int ra = get(g, a, 0, 0);
		int rd = dreg(g, d, 0, ra);
		thumb_op(g->T, n == 2 ? (sgn ? CM_REVSH : CM_REV16) : CM_REV, rd, 0, ra, 0);
		if (n == 2 && !sgn)
			thumb_op(g->T, CM_UXTH, rd, 0, rd, 0);
		put(g, d, 0, rd);
		g->taken = mark;
		return;
	}
	/* 8 bytes: each word reversed, the words swapped */
	int ra = get(g, a, 0, 0);
	int t = scratch(g);
	thumb_op(g->T, CM_REV, t, 0, ra, 0);
	release(g, ra);
	int rh = get(g, a, 1, 0);
	int rd = dreg(g, d, 0, rh);
	thumb_op(g->T, CM_REV, rd, 0, rh, 0);
	put(g, d, 0, rd);
	put(g, d, 1, t);
	g->taken = mark;
}

/* ---- f32 on the FPU (docs/thumb.md §6.11) ----------------------------------------- */

/* An f32 lives in a core register, as an integer of its bits does (the
 * base procedure call standard: arguments, results, slots and spills are
 * the integer ones). An operation moves its operands to s0 and s1,
 * computes into s0 and moves the result back, so the FPU's registers
 * hold nothing across instructions of the IR. */
static void vfp(struct cg *g, int op, int rd, int rn, int rm, uint8_t flags, uint8_t fp)
{
	struct cm_insn i;
	memset(&i, 0, sizeof i);
	i.op = (uint8_t)op;
	i.rd = (uint8_t)rd, i.rn = (uint8_t)rn, i.rm = (uint8_t)rm;
	i.flags = flags, i.fp = fp;
	thumb_t2(g->T, &i);
	if (op == CM_VMOV_RS)
		g->written |= TBIT(rd);
}

/* add, sub, mul, div and neg of f32 (neg flips the sign bit, as VNEG). */
static void gen_fop(struct cg *g, const struct ir_insn *in, struct type *dt)
{
	struct val d = dst_val(g, in);
	if (d.kind == V_NONE)
		return;
	uint32_t mark = g->taken;
	struct val a = val_of(g, &in->a[0], dt);
	int ra = get(g, &a, 0, 0), rd;
	if (in->op == IR_NEG) {
		rd = dreg(g, &d, 0, is_scratch(g, ra) ? ra : -1);
		struct cm_insn i;
		memset(&i, 0, sizeof i);
		i.op = CM_EOR_W;
		i.rd = (uint8_t)rd, i.rn = (uint8_t)ra;
		i.imm = (int32_t)0x80000000u;
		thumb_t2(g->T, &i);
		g->written |= TBIT(rd);
	} else {
		static const uint8_t ops[] = {[IR_ADD] = CM_VADD, [IR_SUB] = CM_VSUB,
					      [IR_MUL] = CM_VMUL, [IR_DIV] = CM_VDIV};
		struct val c = val_of(g, &in->a[1], dt);
		vfp(g, CM_VMOV_SR, ra, 0, 0, 0, 0);
		release(g, ra);   /* in s0 now: its scratch serves again */
		int rc = get(g, &c, 0, 0);
		vfp(g, CM_VMOV_SR, rc, 1, 0, 0, 0);
		release(g, rc);
		vfp(g, ops[in->op], 0, 0, 1, 0, 0);
		rd = dreg(g, &d, 0, -1);
		vfp(g, CM_VMOV_RS, rd, 0, 0, 0, 0);
	}
	put(g, &d, 0, rd);
	g->taken = mark;
}

/* Compares two f32: VCMP and the FPU's flags to APSR. The conditions are
 * false when either is NaN except for ne: lt is mi, le ls, gt and ge
 * the signed ones. */
static int fcompare(struct cg *g, int op, const struct type *ty, struct val a, struct val b)
{
	uint32_t mark = g->taken;
	int ra = get(g, &a, 0, 0);
	vfp(g, CM_VMOV_SR, ra, 0, 0, 0, 0);
	release(g, ra);
	if (b.kind == V_IMM && b.imm == 0) {
		vfp(g, CM_VCMP, 0, 0, 0, CMF_Z, 0);   /* vcmp.f32 s0, #0.0 */
	} else {
		int rb = get(g, &b, 0, 0);
		vfp(g, CM_VMOV_SR, rb, 1, 0, 0, 0);
		vfp(g, CM_VCMP, 0, 0, 1, 0, 0);
	}
	vfp(g, CM_VMRS, 15, 0, 0, 0, 0);          /* vmrs APSR_nzcv, fpscr */
	g->taken = mark;
	(void)ty;
	switch (op) {
	case IR_EQ: return C_EQ;
	case IR_NE: return C_NE;
	case IR_LT: return C_MI;
	case IR_LE: return C_LS;
	case IR_GT: return C_GT;
	default: return C_GE;
	}
}

/* An f32 from an integer of at most 32 bits, or an integer from an f32
 * (toward zero, saturating at the integer's bounds, NaN 0: VCVT for a
 * word, VCVT.S32 and SSAT or USAT for a narrower one). */
static void gen_fcast(struct cg *g, const struct val *d, const struct val *a, const struct type *ft,
		      const struct type *tt)
{
	uint32_t mark = g->taken;
	struct val av = *a;
	int ra = get(g, &av, 0, 0);
	vfp(g, CM_VMOV_SR, ra, 0, 0, 0, 0);
	release(g, ra);
	uint32_t bits = tt->kind == TY_FLOAT ? 32 : 8 * ssize(tt);
	if (tt->kind == TY_FLOAT)
		vfp(g, CM_VCVT_TOF, 0, 0, 0, thumb_is_signed(ft) ? CMF_SGN : 0, 0);
	else   /* a narrower integer: the signed word, then saturated */
		vfp(g, CM_VCVT_TOI, 0, 0, 0, thumb_is_signed(tt) || bits < 32 ? CMF_SGN : 0, CMFR_Z);
	int rd = dreg(g, d, 0, -1);
	vfp(g, CM_VMOV_RS, rd, 0, 0, 0, 0);
	if (bits < 32) {
		struct cm_insn i;
		memset(&i, 0, sizeof i);
		i.op = thumb_is_signed(tt) ? CM_SSAT : CM_USAT;
		i.rd = (uint8_t)rd, i.rm = (uint8_t)rd;
		i.width = (uint8_t)bits;
		thumb_t2(g->T, &i);
	}
	put(g, d, 0, rd);
	g->taken = mark;
}

static void gen_cast(struct cg *g, const struct val *d, const struct val *a, const struct type *ft,
		     const struct type *tt)
{
	if ((ft && ft->kind == TY_FLOAT) != (tt && tt->kind == TY_FLOAT)) {
		gen_fcast(g, d, a, ft, tt);
		return;
	}
	uint32_t fs = ssize(ft), ts = ssize(tt);
	if (!fs || !ts)
		return;
	if (is_endian(ft) || is_endian(tt)) {
		/* through the native integer of the source's width */
		if (is_endian(ft) && fs > 1) {
			struct val t = *d;
			if (fs == ts && !is_endian(tt)) {
				byte_swap(g, d, a, fs, thumb_is_signed(tt));
				return;
			}
			byte_swap(g, &t, a, fs, 0);
			struct val b = t;
			if (fs != ts || is_endian(tt)) {
				/* the swapped value, now native, of width fs, as tt */
				uint32_t mark = g->taken;
				if (ts <= 4 && fs <= 4) {
					int r = get(g, &b, 0, 0);
					int rd = dreg(g, d, 0, r);
					mov(g, rd, r);
					if (is_endian(tt) && ts > 1)
						thumb_op(g->T, ts == 2 ? CM_REV16 : CM_REV, rd, 0, rd, 0);
					if (ts < 4)
						norm(g, rd, ts == 2 ? t_uint_bits(16) : t_uint_bits(8));
					put(g, d, 0, rd);
				} else {
					copy_val(g, d, &b);
				}
				g->taken = mark;
			}
			return;
		}
		if (is_endian(tt) && ts > 1) {
			/* native (of width ts after the width change) then swapped */
			struct val t = *d;
			if (fs != ts) {
				uint32_t mark = g->taken;
				if (ts <= 4 && fs <= 4) {
					int r = get(g, a, 0, 0);
					int rd = dreg(g, d, 0, r);
					mov(g, rd, r);
					if (ts < 4)
						norm(g, rd, ts == 2 ? t_uint_bits(16) : t_uint_bits(8));
					put(g, d, 0, rd);
					g->taken = mark;
					byte_swap(g, d, &t, ts, 0);
					return;
				}
				g->taken = mark;
			}
			byte_swap(g, d, a, ts, 0);
			return;
		}
	}
	uint32_t mark = g->taken;
	if (ts <= 4) {
		int ra = get(g, a, 0, 0);   /* the low word */
		int rd = dreg(g, d, 0, ra);
		mov(g, rd, ra);
		int same_sign = thumb_is_signed(ft) == thumb_is_signed(tt) || (ft && ft->kind == TY_BOOL);
		if (ts < 4 && (ts < fs || !same_sign || fs > 4))
			norm(g, rd, tt);
		put(g, d, 0, rd);
		g->taken = mark;
		return;
	}
	if (fs > 4) {
		copy_val(g, d, a);
		return;
	}
	/* widening to 8 bytes */
	int ra = get(g, a, 0, 0);
	if (d->kind == V_REG) {
		mov(g, d->r[0], ra);
		if (thumb_is_signed(ft))
			thumb_op(g->T, CM_ASR_I, d->r[1], 0, d->r[0], 32);
		else
			thumb_op(g->T, CM_MOV_I, d->r[1], d->r[1], 0, 0);
	} else {
		put(g, d, 0, ra);
		int h = is_scratch(g, ra) ? ra : scratch(g);
		if (thumb_is_signed(ft))
			thumb_op(g->T, CM_ASR_I, h, 0, ra, 32);
		else
			thumb_op(g->T, CM_MOV_I, h, h, 0, 0);
		put(g, d, 1, h);
	}
	g->taken = mark;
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

/* rd <- p + off (p a word). */
static void addr_plus(struct cg *g, const struct val *d, const struct val *p, uint32_t off)
{
	uint32_t mark = g->taken;
	int rp = get(g, p, 0, 0);
	int rd = dreg(g, d, 0, rp);
	if (off)
		add_imm(g, rd, rp, off);
	else
		mov(g, rd, rp);
	put(g, d, 0, rd);
	g->taken = mark;
}

/* The address of element idx of the array or slice at po, into a
 * register (returned, a scratch or rd_pref). */
static int elem_addr(struct cg *g, const struct ir_opnd *po, const struct ir_opnd *io, int rd_pref)
{
	struct type *rt = po->kind == IRO_REG ? rty(g, po->reg) : NULL;
	struct type *arr = rt && rt->kind == TY_REF ? rt->a : NULL;
	assert(arr && arr->kind == TY_ARRAY);
	type_layout(arr->a);
	uint32_t es = align_up(arr->a->size, arr->a->align), pre = 0, off = 0;
	if (arr->sub == ARR_CAP)
		off = cap_prefix(arr, &pre);
	struct val p = val_of(g, po, rt);
	if (io->kind == IRO_IMM) {
		int rp = get(g, &p, 0, 0);
		int rd = rd_pref >= 0 ? rd_pref : is_scratch(g, rp) ? rp : scratch(g);
		add_imm(g, rd, rp, off + (uint32_t)io->imm * es);
		return rd;
	}
	struct val ix = val_of(g, io, t_uint_bits(32));
	int ri = get(g, &ix, 0, 0);
	int t = is_scratch(g, ri) ? ri : (rd_pref >= 0 && rd_pref != (p.kind == V_REG ? p.r[0] : -1)
					 ? rd_pref : scratch(g));
	int k = log2_exact(es);
	if (k > 0) {
		thumb_op(g->T, CM_LSL_I, t, 0, ri, k);
	} else if (k < 0) {
		int c = scratch(g);
		thumb_imm(g->T, c, es, 1);
		mov(g, t, ri);
		alu(g, CM_MUL, t, c);
		release(g, c);
	} else {
		mov(g, t, ri);
	}
	int rp = get(g, &p, 0, 0);
	int rd = rd_pref >= 0 ? rd_pref : t;
	thumb_op(g->T, CM_ADD_R, rd, t, rp, 0);
	if (rp != rd)
		release(g, rp);
	if (t != rd)
		release(g, t);
	if (off)
		add_imm(g, rd, rd, off);
	return rd;
}

/* ---- memory ----------------------------------------------------------------------------- */

static uint32_t align_of_reg(const struct cg *g, const struct ir_opnd *o)
{
	if (o->kind != IRO_REG)
		return 4;
	return g->align[o->reg];
}

static uint32_t gcd32(uint32_t a, uint32_t b)
{
	while (b) {
		uint32_t t = a % b;
		a = b;
		b = t;
	}
	return a;
}

/* The base register of an access through operand o (with a pending
 * address folded into it): its register, SP, and the offset to add. */
struct addr {
	int base;        /* a low register, or RSP */
	uint32_t off;
	uint32_t align;  /* the known alignment of base + off */
};

static struct addr addr_of(struct cg *g, const struct ir_opnd *o)
{
	struct addr a;
	if (g->pa_reg && o->kind == IRO_REG && o->reg + 1 == g->pa_reg) {
		a.base = g->pa_base;
		a.off = g->pa_off;
		a.align = g->pa_align;
		g->pa_reg = 0;
		return a;
	}
	struct val p = val_of(g, o, t_uint_bits(32));
	a.base = get(g, &p, 0, 0);
	a.off = 0;
	a.align = align_of_reg(g, o);
	return a;
}

static int ld_op(uint32_t n, int imm)
{
	return n == 1 ? (imm ? CM_LDRB_I : CM_LDRB_R) : n == 2 ? (imm ? CM_LDRH_I : CM_LDRH_R)
		: (imm ? CM_LDR_I : CM_LDR_R);
}

static int st_op(uint32_t n, int imm)
{
	return n == 1 ? (imm ? CM_STRB_I : CM_STRB_R) : n == 2 ? (imm ? CM_STRH_I : CM_STRH_R)
		: (imm ? CM_STR_I : CM_STR_R);
}

/* The base register for an access of n bytes at a.base + off: a.base when
 * the offset is encodable, else a scratch holding a.base + off (*off
 * then 0). SP takes only words. */
/* The register an access computes its address in: a scratch, else (no
 * scratch left: a spilled base and a spilled value hold both) the
 * destination dst of a load, which the load overwrites anyway, else a
 * borrowed register, *bor then what unborrow takes (docs/thumb.md §5). */
static int access_tmp(struct cg *g, struct addr *a, int avoid, int dst, int *bor)
{
	int t = try_scratch(g);
	if (t == avoid && t >= 0)
		t = try_scratch(g);
	if (t >= 0)
		return t;
	if (dst >= 0 && dst < 8)
		return dst;
	*bor = borrow(g, (avoid >= 0 && avoid < 8 ? TBIT(avoid) : 0u) | (a->base < 8 ? TBIT(a->base) : 0u), 1);
	return *bor;
}

static int access_base(struct cg *g, struct addr *a, uint32_t off, uint32_t n, uint32_t *o, int avoid, int dst,
		       int *bor)
{
	*bor = -1;
	uint32_t lim = n == 1 ? 31 : n == 2 ? 62 : 124;
	if (a->base == RSP) {
		uint32_t so = off + (uint32_t)g->sp_adj;
		if (n == 4 && so <= 1020 && !(so & 3)) {
			*o = so;
			return RSP;
		}
		int t = access_tmp(g, a, avoid, dst, bor);
		sp_addr(g, t, off);
		*o = 0;
		return t;
	}
	/* ARMv8-M Main: any offset up to 4095, the 32-bit form (thumb_op) */
	if ((off <= lim && !(off % n)) || (g->T->v8m && off <= 4095)) {
		*o = off;
		return a->base;
	}
	int t = is_scratch(g, a->base) && a->base != avoid ? a->base : access_tmp(g, a, avoid, dst, bor);
	add_imm(g, t, a->base, off);
	if (t != a->base) {
		*o = 0;
		return t;
	}
	a->off -= off;   /* the base moved */
	*o = 0;
	return t;
}

/* r <- the n bytes (1, 2, 4) at a + off, zero-extended, honouring the
 * alignment (bytewise when it is not known to be enough). */
static void load_n(struct cg *g, struct addr *a, uint32_t off, uint32_t n, int r)
{
	uint32_t al = gcd32(a->align ? a->align : 1, a->off + off);
	if (al == 0)
		al = a->align;
	int unal = n > 1 && (a->align < n || ((a->off + off) % n) != 0);
	if (unal && !g->T->v8m) {
		/* bytewise, little-endian, the high byte first; the address in a
		 * register of its own when the base is SP or r itself */
		uint32_t o0 = a->off + off;
		int base = a->base, bb = -1, tb = -1;
		if (base == RSP || base == r || o0 + n > 32) {
			bb = pick_or_borrow(g, TBIT(r) | (base < 8 ? TBIT(base) : 0u));
			if (base == RSP)
				sp_addr(g, bb & 0xff, o0);
			else
				add_imm(g, bb & 0xff, base, o0);
			base = bb & 0xff;
			o0 = 0;
		}
		tb = pick_or_borrow(g, TBIT(r) | TBIT(base));
		int t = tb & 0xff;
		for (uint32_t k = n; k-- > 0;) {
			thumb_op(g->T, CM_LDRB_I, k == n - 1 ? r : t, base, 0, (int32_t)(o0 + k));
			if (k != n - 1) {
				thumb_op(g->T, CM_LSL_I, r, 0, r, 8);
				alu(g, CM_ORR, r, t);
			}
		}
		unborrow(g, tb);
		if (bb >= 0)
			unborrow(g, bb);
		return;
	}
	uint32_t o;
	int bor;
	int b = access_base(g, a, a->off + off, n, &o, r, r, &bor);
	if (b == RSP)
		thumb_op(g->T, CM_LDR_SP, r, RSP, 0, (int32_t)o);
	else
		thumb_op(g->T, ld_op(n, 1), r, b, 0, (int32_t)o);
	/* ARMv8-M Main: Normal memory takes an unaligned word or halfword
	 * (one cycle more, which gyr timing allows) */
	g->T->cur->mi[g->T->cur->nmi - 1].unal = (uint8_t)unal;
	if (bor >= 0)
		unborrow(g, bor);
	else if (b != a->base && b != r)
		release(g, b);
}

/* The n bytes at a + off <- r. */
static void store_n(struct cg *g, struct addr *a, uint32_t off, uint32_t n, int r)
{
	int unal = n > 1 && (a->align < n || ((a->off + off) % n) != 0);
	if (unal && !g->T->v8m) {
		uint32_t o0 = a->off + off;
		int base = a->base, bb = -1;
		if (base == RSP || o0 + n > 32) {
			bb = pick_or_borrow(g, TBIT(r) | (base < 8 ? TBIT(base) : 0u));
			if (base == RSP)
				sp_addr(g, bb & 0xff, o0);
			else
				add_imm(g, bb & 0xff, base, o0);
			base = bb & 0xff;
			o0 = 0;
		}
		int tb = pick_or_borrow(g, TBIT(r) | TBIT(base)), t = tb & 0xff;
		for (uint32_t k = 0; k < n; k++) {
			if (k)
				thumb_op(g->T, CM_LSR_I, t, 0, r, (int32_t)(8 * k));
			thumb_op(g->T, CM_STRB_I, k ? t : r, base, 0, (int32_t)(o0 + k));
		}
		unborrow(g, tb);
		if (bb >= 0)
			unborrow(g, bb);
		return;
	}
	uint32_t o;
	int bor;
	int b = access_base(g, a, a->off + off, n, &o, r, -1, &bor);
	if (b == RSP)
		thumb_op(g->T, CM_STR_SP, r, RSP, 0, (int32_t)o);
	else
		thumb_op(g->T, st_op(n, 1), r, b, 0, (int32_t)o);
	g->T->cur->mi[g->T->cur->nmi - 1].unal = (uint8_t)unal;
	if (bor >= 0)
		unborrow(g, bor);
	else if (b != a->base)
		release(g, b);
}

/* The bus address of an io operand of n bytes, in a register, plus *off:
 * a literal of the function already within an access's reach below it
 * serves as the base, so the registers of one block share one pool word
 * (docs/thumb.md §6.2). */
static int io_addr(struct cg *g, uint32_t addr, uint32_t n, uint32_t *off)
{
	const struct thumb_fn *fn = g->T->cur;
	uint32_t lim = n == 1 ? 31 : n == 2 ? 62 : 124, best = addr, bd = UINT32_MAX;
	for (uint32_t i = 0; i < fn->nlits; i++) {
		const struct thumb_lit *L = &fn->lits[i];
		if (L->sym != UINT32_MAX || L->fix || L->value > addr || addr - L->value > lim ||
		    (addr - L->value) % n)
			continue;
		if (addr - L->value < bd) {
			bd = addr - L->value;
			best = L->value;
		}
	}
	/* ARMv8-M Main: a literal within 4 KB below it, the access then a
	 * 32-bit one (docs/thumb.md §6.10) */
	for (uint32_t i = 0; g->T->v8m && bd == UINT32_MAX && i < fn->nlits; i++) {
		const struct thumb_lit *L = &fn->lits[i];
		if (L->sym == UINT32_MAX && !L->fix && L->value <= addr && addr - L->value <= 4095 &&
		    (bd == UINT32_MAX || addr - L->value < bd)) {
			bd = addr - L->value;
			best = L->value;
		}
	}
	/* No literal reaches it: a new one at the start of the access's
	 * window (128 bytes for a word), so that the block's other registers,
	 * before or after it, share it (docs/thumb.md §2). */
	if (bd == UINT32_MAX)
		best = addr - addr % (n == 1 ? 32u : n == 2 ? 64u : 128u);
	int t = scratch(g);
	thumb_lit(g->T, t, best, UINT32_MAX);
	*off = addr - best;
	return t;
}

static int space_ok(struct cg *g, int sp)
{
	if (sp == IRS_EEPROM || sp == IRS_MAPPED) {
		unsupported(g, sp == IRS_EEPROM ? "eeprom memory" : "mapped memory");
		return 0;
	}
	return 1;
}

static void gen_load(struct cg *g, const struct ir_insn *in)
{
	struct val d = dst_val(g, in);
	struct type *t = rty(g, in->dst);
	uint32_t n = ssize(t);
	uint32_t mark = g->taken;
	if (in->space == IRS_IO || in->a[0].kind == IRO_IMM) {
		uint32_t o;
		int b = io_addr(g, (uint32_t)in->a[0].imm, n > 4 ? 4 : n, &o);
		int rd = dreg(g, &d, 0, b);
		thumb_op(g->T, ld_op(n > 4 ? 4 : n, 1), rd, b, 0, (int32_t)o);
		put(g, &d, 0, rd);
		g->taken = mark;
		return;
	}
	if (!space_ok(g, in->space))
		return;
	struct addr a = addr_of(g, &in->a[0]);
	if (d.kind == V_NONE) {
		g->taken = mark;
		return;
	}
	if (n > 4) {
		/* two words; the low word last when it lands on the base */
		int r0 = dreg(g, &d, 0, -1);
		int r1 = d.kind == V_REG ? d.r[1] : -1;
		if (d.kind == V_REG && r0 == a.base) {
			load_n(g, &a, 4, 4, r1);
			load_n(g, &a, 0, 4, r0);
			g->taken = mark;
			return;
		}
		load_n(g, &a, 0, 4, r0);
		put(g, &d, 0, r0);
		if (r1 < 0)
			r1 = r0;
		load_n(g, &a, 4, 4, r1);
		put(g, &d, 1, r1);
		g->taken = mark;
		return;
	}
	int rd = dreg(g, &d, 0, is_scratch(g, a.base) ? a.base : -1);
	load_n(g, &a, 0, n, rd);
	if (n < 4 && thumb_is_signed(t))
		norm(g, rd, t);
	put(g, &d, 0, rd);
	g->taken = mark;
}

static void gen_store(struct cg *g, const struct ir_insn *in)
{
	struct type *t = otype(g, &in->a[1], NULL);
	if (!t && in->a[0].kind == IRO_REG) {
		struct type *pt = pointee(g, &in->a[0]);
		t = pt;
	}
	uint32_t mark = g->taken;
	if (in->space == IRS_IO || in->a[0].kind == IRO_IMM) {
		const struct mf_reg *mr = in->name ? manifest_reg(g->T->m, in->name) : NULL;
		uint32_t n = mr ? mr->size : t ? ssize(t) : 4;
		struct val v = val_of(g, &in->a[1], t ? t : t_uint_bits(32));
		int rv = get(g, &v, 0, 0);
		uint32_t o;
		int b = io_addr(g, (uint32_t)in->a[0].imm, n > 4 ? 4 : n, &o);
		thumb_op(g->T, st_op(n > 4 ? 4 : n, 1), rv, b, 0, (int32_t)o);
		g->taken = mark;
		return;
	}
	if (!space_ok(g, in->space))
		return;
	if (!t) {
		struct type *pt = pointee(g, &in->a[0]);
		t = pt;
	}
	uint32_t n = ssize(t);
	struct val v = val_of(g, &in->a[1], t);
	struct addr a = addr_of(g, &in->a[0]);
	for (uint32_t w = 0; w < (n > 4 ? 2u : 1u); w++) {
		int rv = get(g, &v, (int)w, 0);
		store_n(g, &a, 4 * w, n > 4 ? 4 : n, rv);
		release(g, rv);
	}
	g->taken = mark;
}

/* Copies n bytes from src to dst, both of the given alignment, inline. */
static void copy_inline(struct cg *g, struct addr *dst, struct addr *src, uint32_t n)
{
	int t = scratch(g);
	uint32_t al = dst->align < src->align ? dst->align : src->align;
	for (uint32_t o = 0; o < n;) {
		uint32_t step = n - o >= 4 && al >= 4 ? 4 : n - o >= 2 && al >= 2 ? 2 : 1;
		load_n(g, src, o, step, t);
		store_n(g, dst, o, step, t);
		o += step;
	}
	release(g, t);
}

/* A call of a helper with up to four words of arguments (r0..r3) and its
 * result in r0 (and r1). */
static void call_helper(struct cg *g, int id, const struct val *ops, const uint32_t *words, uint32_t nops);

static void gen_memcpy(struct cg *g, const struct ir_insn *in)
{
	struct type *t = in->ty;
	if (type_layout(t) != 0)
		return;
	uint32_t n = t->size;
	if (!space_ok(g, in->space) || !n)
		return;
	uint32_t mark = g->taken;
	if (n > 16) {
		struct val ops[3] = {val_of(g, &in->a[0], t_uint_bits(32)), val_of(g, &in->a[1], t_uint_bits(32)),
				     val_imm(n, 1)};
		uint32_t w[3] = {1, 1, 1};
		call_helper(g, TH_MEMCPY, ops, w, 3);
		return;
	}
	/* both addresses in registers: borrow one when they need scratch */
	struct val pd = val_of(g, &in->a[0], t_uint_bits(32)), ps = val_of(g, &in->a[1], t_uint_bits(32));
	int bor = -1;
	int dfold = g->pa_reg && in->a[0].kind == IRO_REG && in->a[0].reg + 1 == g->pa_reg;
	int sfold = g->pa_reg && in->a[1].kind == IRO_REG && in->a[1].reg + 1 == g->pa_reg;
	int need = 1 + (pd.kind != V_REG && !dfold) + (ps.kind != V_REG && !sfold);
	if (need > __builtin_popcount(g->freem & ~g->taken & T_LOW) && !sfold) {
		bor = borrow(g, (pd.kind == V_REG ? TBIT(pd.r[0]) : 0u) | (ps.kind == V_REG ? TBIT(ps.r[0]) : 0u), 1);
		get_into(g, &ps, 0, bor & 0xff, 0);
	}
	struct addr src;
	if (bor >= 0) {
		src.base = bor & 0xff;
		src.off = 0;
		src.align = align_of_reg(g, &in->a[1]);
	} else {
		src = addr_of(g, &in->a[1]);
	}
	struct addr dst = addr_of(g, &in->a[0]);
	copy_inline(g, &dst, &src, n);
	if (bor >= 0)
		unborrow(g, bor);
	g->taken = mark;
}

/* ---- calls ---------------------------------------------------------------------------- */

struct pm {
	int dst;
	int kind;        /* V_REG (any register), V_STACK, V_IMM */
	int src;
	uint32_t off;
	uint32_t imm;
};

/* The parallel move of up to 8 words into registers (docs/thumb.md §5):
 * register sources first, cycles broken through r12, then the loads and
 * the constants. */
static void pmove(struct cg *g, struct pm *m, int n)
{
	int done[16] = {0};
	for (int i = 0; i < n; i++)
		if (m[i].kind == V_REG && m[i].src == m[i].dst)
			done[i] = 1;
	for (int progress = 1; progress;) {
		progress = 0;
		for (int i = 0; i < n; i++) {
			if (done[i] || m[i].kind != V_REG)
				continue;
			int blocked = 0;
			for (int j = 0; j < n && !blocked; j++)
				blocked = j != i && !done[j] && m[j].kind == V_REG && m[j].src == m[i].dst;
			if (blocked)
				continue;
			mov(g, m[i].dst, m[i].src);
			done[i] = 1;
			progress = 1;
		}
		if (progress)
			continue;
		/* a cycle: move one destination's value aside */
		for (int i = 0; i < n; i++) {
			if (done[i] || m[i].kind != V_REG)
				continue;
			mov(g, R12, m[i].dst);
			for (int j = 0; j < n; j++)
				if (!done[j] && m[j].kind == V_REG && m[j].src == m[i].dst)
					m[j].src = R12;
			progress = 1;
			break;
		}
	}
	for (int i = 0; i < n; i++) {
		if (m[i].kind == V_STACK)
			sp_ldr(g, m[i].dst, m[i].off);
		else if (m[i].kind == V_IMM)
			thumb_imm(g->T, m[i].dst, m[i].imm, 1);
	}
}

/* Adds the words of v as sources of registers base.. to the move. */
static int pm_add(struct pm *m, int k, const struct val *v, uint32_t words, int base)
{
	for (uint32_t w = 0; w < words && w < 2; w++) {
		struct pm *x = &m[k++];
		x->dst = base + (int)w;
		switch (v->kind) {
		case V_REG: case V_HIGH:
			x->kind = V_REG;
			x->src = v->r[w < v->n ? w : 0];
			break;
		case V_STACK:
			x->kind = V_STACK;
			x->off = v->off + 4 * w;
			break;
		default:
			x->kind = V_IMM;
			x->imm = (uint32_t)(v->imm >> (32 * w));
			break;
		}
	}
	return k;
}

/* Word w of the result of a call (r0, r1) into d. */
static void from_r0(struct cg *g, const struct val *d)
{
	if (d->kind == V_NONE)
		return;
	if (d->kind == V_REG) {
		struct pm m[2];
		int k = 0;
		for (uint32_t w = 0; w < d->n; w++) {
			m[k].dst = d->r[w];
			m[k].kind = V_REG;
			m[k].src = (int)w;
			k++;
		}
		pmove(g, m, k);
		return;
	}
	for (uint32_t w = 0; w < d->n; w++)
		put(g, d, (int)w, (int)w);
}

static void call_helper(struct cg *g, int id, const struct val *ops, const uint32_t *words, uint32_t nops)
{
	struct pm m[8];
	int k = 0, reg = 0;
	for (uint32_t i = 0; i < nops; i++) {
		if (words[i] == 2 && (reg & 1))
			reg++;
		k = pm_add(m, k, &ops[i], words[i], reg);
		reg += (int)words[i];
	}
	assert(reg <= 4);
	pmove(g, m, k);
	thumb_bl(g->T, thumb_helper(g->T, id));
	g->lr_needed = 1;
}

/* The operand a call passes for its callee's parameter j. */
static struct ir_opnd call_arg(const struct ir_insn *in, uint32_t j)
{
	struct ir_opnd o;
	if (in->callee->sret && j == 0) {
		o.kind = IRO_REG;
		o.reg = in->sret;
		o.imm = 0;
		return o;
	}
	return in->a[j - (in->callee->sret ? 1 : 0)];
}

/* A low register for gen_call's copy of stacked argument words: a
 * scratch, or, where every low register is live at the call (a call deep
 * in a large function), one other than `avoid` with its value parked in
 * r12, *parked set to it so the caller moves it back (docs/thumb.md §6.3). */
static int call_tmp(struct cg *g, int avoid, int *parked)
{
	int t = try_scratch(g);
	if (t >= 0)
		return t;
	t = avoid == R0 ? R1 : R0;
	mov(g, R12, t);
	*parked = t;
	return t;
}

static void gen_call(struct cg *g, const struct ir_insn *in)
{
	struct thumb *T = g->T;
	struct ir_func *c = in->callee;
	const struct thumb_abi *ca = &T->abi[c->mark];
	const uint8_t *used = T->pused[c->mark];
	uint32_t np = ca->np;
	/* 1. The stacked words, into the outgoing area. */
	for (uint32_t j = 0; j < np; j++) {
		if (!ca->words[j] || ca->nreg[j] == ca->words[j] || !used[j])
			continue;
		struct ir_opnd o = call_arg(in, j);
		uint32_t mark = g->taken;
		uint32_t first = ca->nreg[j];
		int parked = -1;
		int pending = g->pa_reg && o.kind == IRO_REG && o.reg + 1 == g->pa_reg;
		struct val p = val_of(g, &o, t_uint_bits(32));
		if (c->byval && c->byval[j] && !pending && p.kind != V_REG && try_scratch_free(g) < 2) {
			/* its address spilled and at most one low register free:
			 * the address loaded again for each word into the one
			 * register that also carries the word */
			int t = call_tmp(g, -1, &parked);
			struct addr a;
			a.base = t;
			a.off = 0;
			a.align = align_of_reg(g, &o);
			for (uint32_t w = first; w < ca->words[j]; w++) {
				get_into(g, &p, 0, t, 0);
				load_n(g, &a, 4 * w, 4, t);
				sp_str(g, t, ca->off[j] + 4 * (w - first));
			}
		} else if (c->byval && c->byval[j]) {
			struct addr a = addr_of(g, &o);
			int t = call_tmp(g, a.base, &parked);
			for (uint32_t w = first; w < ca->words[j]; w++) {
				load_n(g, &a, 4 * w, 4, t);
				sp_str(g, t, ca->off[j] + 4 * (w - first));
			}
		} else {
			struct val v = val_of(g, &o, c->regs[j].ty);
			int t = v.kind == V_REG ? -1 : call_tmp(g, -1, &parked);
			for (uint32_t w = first; w < ca->words[j]; w++) {
				int r = t;
				if (t < 0)
					r = v.r[w];
				else
					get_into(g, &v, (int)w, t, 0);
				sp_str(g, r, ca->off[j] + 4 * (w - first));
			}
		}
		if (parked >= 0)
			mov(g, parked, R12);
		g->taken = mark;
	}
	/* 2. The addresses of aggregates passed in registers that a register
	 * move would overwrite, aside into the call temporaries. */
	uint32_t dests = 0;
	for (uint32_t j = 0; j < np; j++)
		if (ca->words[j] && ca->reg[j] >= 0 && used[j])
			for (uint32_t w = 0; w < ca->nreg[j]; w++)
				dests |= TBIT(ca->reg[j] + (int)w);
	uint32_t tmps = 0;
	int8_t aside[IR_MAX_ARGS + 1];
	for (uint32_t j = 0; j < np; j++) {
		aside[j] = 0;
		if (!ca->words[j] || ca->reg[j] < 0 || !used[j] || !(c->byval && c->byval[j]))
			continue;
		struct ir_opnd o = call_arg(in, j);
		struct val p = val_of(g, &o, t_uint_bits(32));
		if (p.kind == V_REG && !(dests & TBIT(p.r[0])))
			continue;
		if (p.kind == V_STACK) {
			aside[j] = 2;   /* loaded from its spill slot later */
			continue;
		}
		uint32_t mark = g->taken;
		int r = get(g, &p, 0, 0);
		sp_str(g, r, g->outgoing + 4 * tmps);
		g->taken = mark;
		aside[j] = 1;
		tmps++;
	}
	/* 3. The register words of scalars. */
	struct pm m[8];
	int k = 0;
	for (uint32_t j = 0; j < np; j++) {
		if (!ca->words[j] || ca->reg[j] < 0 || !used[j] || (c->byval && c->byval[j]))
			continue;
		struct ir_opnd o = call_arg(in, j);
		struct val v = val_of(g, &o, c->regs[j].ty);
		k = pm_add(m, k, &v, ca->nreg[j], ca->reg[j]);
	}
	pmove(g, m, k);
	/* 4. The register words of aggregates, loaded through their address
	 * (aside or in place) into their registers, the address in the last
	 * of them until it is read. */
	tmps = 0;
	for (uint32_t j = 0; j < np; j++) {
		if (!ca->words[j] || ca->reg[j] < 0 || !used[j] || !(c->byval && c->byval[j]))
			continue;
		struct ir_opnd o = call_arg(in, j);
		int last = ca->reg[j] + ca->nreg[j] - 1;
		struct addr a;
		a.off = 0;
		a.align = align_of_reg(g, &o);
		if (aside[j] == 1) {
			sp_ldr(g, last, g->outgoing + 4 * tmps++);
			a.base = last;
		} else if (aside[j] == 2) {
			struct val p = val_of(g, &o, t_uint_bits(32));
			get_into(g, &p, 0, last, 0);
			a.base = last;
		} else {
			a.base = val_of(g, &o, t_uint_bits(32)).r[0];
		}
		uint32_t mark = g->taken;
		g->freem &= ~dests;
		for (uint32_t w = 0; w < ca->nreg[j]; w++) {
			int r = ca->reg[j] + (int)w;
			if (r == a.base)
				continue;
			load_n(g, &a, 4 * w, 4, r);
		}
		if (a.base == last)
			load_n(g, &a, 4 * (ca->nreg[j] - 1), 4, last);
		g->taken = mark;
	}
	thumb_bl(T, T->fn_sym[c->mark]);
	g->lr_needed = 1;
	/* 5. The result. */
	if (in->dst != IR_NONE) {
		struct val d = dst_val(g, in);
		from_r0(g, &d);
	} else if (ca->retagg && in->sret != IR_NONE) {
		/* an aggregate of up to four bytes in r0, into its destination */
		struct ir_opnd o = {IRO_REG, in->sret, 0};
		uint32_t mark = g->taken;
		/* no low register left for the address: after the bl,
		 * r1..r3 hold nothing (a value live across a call sits in
		 * r4..r7 or is spilled, thumb_ra.c; the call's arguments are
		 * dead), docs/thumb.md §6.3 */
		g->freem &= ~TBIT(R0);
		if (!(g->freem & ~g->taken & T_LOW))
			g->freem |= TBIT(R1) | TBIT(R2) | TBIT(R3);
		struct addr a = addr_of(g, &o);
		uint32_t n = ca->retsize;
		if (n == 3) {
			store_n(g, &a, 0, 2, R0);
			thumb_op(T, CM_LSR_I, R0, 0, R0, 16);
			store_n(g, &a, 2, 1, R0);
		} else if (n) {
			store_n(g, &a, 0, n == 4 ? 4 : n, R0);
		}
		g->taken = mark;
	}
}

void thumb_gen_entry(struct cg *g)
{
	struct thumb *T = g->T;
	struct ir_func *f = g->f;
	const struct thumb_abi *fa = &T->abi[f->mark];
	uint32_t np = fa->np;
	/* r4..r7 are free here: the prologue saved what it must, and no
	 * parameter has moved yet. */
	g->freem = T_LOW & ~0x0fu;
	g->taken = 0;
	uint32_t mark = g->taken;
	/* 1. Aggregates in registers into their save areas; a split one's
	 * stacked words after them. */
	for (uint32_t j = 0; j < np; j++) {
		if (!fa->words[j] || fa->reg[j] < 0 || g->psave[j] == UINT32_MAX)
			continue;
		for (uint32_t w = 0; w < fa->nreg[j]; w++)
			sp_str(g, fa->reg[j] + (int)w, g->psave[j] + 4 * w);
		for (uint32_t w = fa->nreg[j]; w < fa->words[j]; w++) {
			int t = scratch(g);
			struct thumb_mi *x;
			uint32_t so = g->frame + fa->off[j] + 4 * (w - fa->nreg[j]);
			if (so + 40 <= 1020) {
				x = thumb_mi(T, TK_OP);
				x->op = CM_LDR_SP;
				x->rd = (uint8_t)t;
				x->rn = RSP;
				x->imm = (int32_t)so;
				x->fix = 1;
			} else {
				thumb_lit(T, t, so, UINT32_MAX);
				T->cur->mi[T->cur->nmi - 1].fix = 1;
				thumb_op(T, CM_ADD_HI, t, t, RSP, 0);
				thumb_op(T, CM_LDR_I, t, t, 0, 0);
			}
			sp_str(g, t, g->psave[j] + 4 * w);
			release(g, t);
		}
	}
	g->taken = mark;
	/* 2. Scalars arriving in registers that live in high registers or
	 * the frame; aggregates get their save area's address after the
	 * register moves. */
	struct pm m[8];
	int k = 0;
	for (uint32_t j = 0; j < np && j < f->nregs; j++) {
		const struct thumb_loc *l = &g->ra.loc[j];
		if (!fa->words[j] || fa->reg[j] < 0 || l->kind == TL_NONE || g->psave[j] != UINT32_MAX)
			continue;
		struct val d = val_reg(g, j);
		if (l->kind == TL_REG) {
			struct val s;
			memset(&s, 0, sizeof s);
			s.kind = V_REG;
			s.n = (uint8_t)fa->nreg[j];
			s.r[0] = (uint8_t)fa->reg[j];
			s.r[1] = (uint8_t)(fa->reg[j] + 1);
			k = pm_add(m, k, &s, fa->nreg[j], 0);
			for (uint32_t w = 0; w < fa->nreg[j] && w < 2; w++)
				m[k - (int)fa->nreg[j] + (int)w].dst = d.r[w];
			continue;
		}
		for (uint32_t w = 0; w < fa->nreg[j] && w < 2; w++)
			put(g, &d, (int)w, fa->reg[j] + (int)w);
	}
	pmove(g, m, k);
	/* 3. Stacked parameters and the addresses of aggregates. */
	g->freem = T_LOW & ~g->ra.occ[0];
	for (uint32_t j = 0; j < np && j < f->nregs; j++) {
		const struct thumb_loc *l = &g->ra.loc[j];
		if ((!fa->words[j] && !(j == 0 && f->sret && fa->retagg)) || l->kind == TL_NONE)
			continue;
		struct val d = val_reg(g, j);
		uint32_t mark2 = g->taken;
		if (j == 0 && f->sret && fa->retagg && g->res_slot != UINT32_MAX) {
			/* the result comes back in r0: its address is the result slot's */
			int rd = dreg(g, &d, 0, -1);
			sp_addr(g, rd, g->res_slot);
			put(g, &d, 0, rd);
		} else if (g->psave[j] != UINT32_MAX) {   /* its save area */
			int rd = dreg(g, &d, 0, -1);
			sp_addr(g, rd, g->psave[j]);
			put(g, &d, 0, rd);
		} else if (fa->reg[j] < 0 || (fa->nreg[j] < fa->words[j] && !(f->byval && f->byval[j]))) {
			/* wholly stacked, or a pair split between r3 and the stack
			 * (its second word: AAPCS C.5), whose register word step 2
			 * moved */
			uint32_t first = fa->reg[j] < 0 ? 0 : fa->nreg[j];
			uint32_t so = g->frame + fa->off[j] - 4 * first;
			int byval = f->byval && f->byval[j];
			for (uint32_t w = first; w < (byval ? 1 : fa->words[j]); w++) {
				int rd = dreg(g, &d, (int)w, -1);
				struct thumb_mi *x;
				if (so + 4 * w + 40 <= 1020) {
					x = thumb_mi(T, TK_OP);
					x->op = byval ? CM_ADD_RSP : CM_LDR_SP;
					x->rd = (uint8_t)rd;
					x->rn = RSP;
					x->imm = (int32_t)(so + 4 * w);
					x->fix = 1;
				} else {
					thumb_lit(T, rd, so + 4 * w, UINT32_MAX);
					T->cur->mi[T->cur->nmi - 1].fix = 1;
					thumb_op(T, CM_ADD_HI, rd, rd, RSP, 0);
					if (!byval)
						thumb_op(T, CM_LDR_I, rd, rd, 0, 0);
				}
				put(g, &d, (int)w, rd);
			}
		}
		g->taken = mark2;
	}
}

/* ---- checks and traps ------------------------------------------------------------------- */

static void trap_call(struct cg *g, int reason)
{
	struct thumb *T = g->T;
	thumb_bl(T, thumb_trap_stub(T, reason));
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
	T->cur->mi[T->cur->nmi - 1].site = T->nsites;
}

static void trap_unless(struct cg *g, int ok, int reason)
{
	uint32_t l = thumb_label(g->T);
	thumb_b(g->T, ok, l);
	trap_call(g, reason);
	thumb_place(g->T, l);
}

/* The flags of a op b (add or sub) of type t, n words; returns the
 * condition that holds when it does not overflow. */
static int arith_ok(struct cg *g, int op, const struct type *t, const struct val *a,
		    const struct val *b, int keep, const struct val *d)
{
	uint32_t n = ssize(t);
	int sgn = thumb_is_signed(t);
	uint32_t mark = g->taken;
	if (n > 4) {
		struct val tmp;
		memset(&tmp, 0, sizeof tmp);
		const struct val *dd = keep && d ? d : NULL;
		if (!dd) {
			/* into scratch: the two words of the result are not kept */
			tmp.kind = V_NONE;
			tmp.n = 2;
			dd = &tmp;
		}
		for (int w = 0; w < 2; w++) {
			uint32_t m2 = g->taken;
			int ra = get(g, a, w, w > 0), rb = get(g, b, w, w > 0);
			int rd = dd->kind == V_REG ? dd->r[w] : is_scratch(g, ra) ? ra : scratch(g);
			if (w == 0) {
				thumb_op(g->T, op == IR_ADD ? CM_ADD_R : CM_SUB_R, rd, ra, rb, 0);
			} else if (rd == rb && rd != ra) {
				if (op == IR_ADD) {
					alu(g, CM_ADC, rd, ra);
				} else {
					int t2 = is_scratch(g, ra) ? ra : scratch(g);
					mov(g, t2, ra);
					alu(g, CM_SBC, t2, rb);
					mov(g, rd, t2);
				}
			} else {
				mov(g, rd, ra);
				alu(g, op == IR_ADD ? CM_ADC : CM_SBC, rd, rb);
			}
			put(g, dd, w, rd);
			g->taken = m2;
		}
		g->taken = mark;
		return sgn ? C_VC : op == IR_ADD ? C_LO : C_HS;
	}
	struct val dv;
	memset(&dv, 0, sizeof dv);
	dv.kind = V_NONE;
	const struct val *dd = keep && d ? d : &dv;
	int r;
	if (dd->kind == V_NONE) {
		struct val s;
		memset(&s, 0, sizeof s);
		s.kind = V_NONE;
		r = bin32(g, op, &s, a, b);
	} else {
		r = bin32(g, op, dd, a, b);
	}
	if (n == 4) {
		put(g, dd, 0, r);
		g->taken = mark;
		return sgn ? C_VC : op == IR_ADD ? C_LO : C_HS;
	}
	/* narrower: the 32-bit result against the type's range */
	int cond;
	if (!sgn) {
		if (op == IR_SUB) {
			cond = C_PL;   /* a - b of zero-extended values: negative when it borrows */
			thumb_op(g->T, CM_CMP_I, r, r, 0, 0);
		} else {
			/* The test's register is never the sum's: the sum is the
			 * destination when the check is fused (fuse_check), and the
			 * register allocator counts a destination free here. */
			int t2 = pick_or_borrow(g, r >= 0 && r < 8 ? TBIT(r) : 0);
			thumb_op(g->T, CM_LSR_I, t2 & 0xff, 0, r, (int32_t)(8 * n));
			unborrow(g, t2);   /* a pop keeps the flags */
			cond = C_EQ;
		}
	} else {
		int t2 = pick_or_borrow(g, r >= 0 && r < 8 ? TBIT(r) : 0);
		thumb_op(g->T, n == 1 ? CM_SXTB : CM_SXTH, t2 & 0xff, 0, r, 0);
		thumb_op(g->T, CM_CMP_R, t2 & 0xff, t2 & 0xff, r, 0);
		unborrow(g, t2);
		cond = C_EQ;
	}
	put(g, dd, 0, r);
	g->taken = mark;
	return cond;
}

/* The overflow flag of a 32-bit (or narrower) multiplication, or of a
 * 64-bit one, as a condition that holds when it fits: for narrow types
 * the product fits a word and is checked against the range, else a
 * helper tells. */
static int mul_ok(struct cg *g, const struct type *t, const struct val *a, const struct val *b)
{
	uint32_t n = ssize(t);
	int sgn = thumb_is_signed(t);
	if (n >= 4) {
		struct val ops[2] = {*a, *b};
		uint32_t w[2] = {n > 4 ? 2u : 1u, n > 4 ? 2u : 1u};
		call_helper(g, n > 4 ? (sgn ? TH_OVF_SMUL64 : TH_OVF_UMUL64)
			    : (sgn ? TH_OVF_SMUL32 : TH_OVF_UMUL32), ops, w, 2);
		thumb_op(g->T, CM_CMP_I, R0, R0, 0, 0);
		return C_EQ;
	}
	uint32_t mark = g->taken;
	struct val s;
	memset(&s, 0, sizeof s);
	s.kind = V_NONE;
	int r = bin32(g, IR_MUL, &s, a, b);
	int t2 = is_scratch(g, r) && 0 ? r : scratch(g);
	if (sgn) {
		thumb_op(g->T, n == 1 ? CM_SXTB : CM_SXTH, t2, 0, r, 0);
		thumb_op(g->T, CM_CMP_R, t2, t2, r, 0);
	} else {
		thumb_op(g->T, CM_LSR_I, t2, 0, r, (int32_t)(8 * n));
	}
	g->taken = mark;
	return C_EQ;
}

static void gen_check(struct cg *g, const struct ir_insn *in)
{
	struct type *t = in->ty;
	uint32_t n = t ? ssize(t) : 4;
	int sgn = thumb_is_signed(t);
	uint32_t mark = g->taken;
	switch (in->op) {
	case IR_CHECK_ADD: case IR_CHECK_SUB: {
		struct val a = val_of(g, &in->a[0], t), b = val_of(g, &in->a[1], t);
		int ok = arith_ok(g, in->op == IR_CHECK_ADD ? IR_ADD : IR_SUB, t, &a, &b, 0, NULL);
		trap_unless(g, ok, in->aux);
		break;
	}
	case IR_CHECK_MUL: {
		struct val a = val_of(g, &in->a[0], t), b = val_of(g, &in->a[1], t);
		int ok = mul_ok(g, t, &a, &b);
		trap_unless(g, ok, in->aux);
		break;
	}
	case IR_CHECK_DIV: {
		struct val a = val_of(g, &in->a[0], t), b = val_of(g, &in->a[1], t);
		uint64_t m1 = n >= 8 ? ~0ull : (1ull << (8 * n)) - 1;
		if (b.kind != V_IMM) {
			if (n > 4) {
				int rl = get(g, &b, 0, 0);
				int t2 = scratch(g);
				mov(g, t2, rl);
				release(g, rl);
				int rh = get(g, &b, 1, 0);
				alu(g, CM_ORR, t2, rh);
			} else {
				int rb = get(g, &b, 0, 0);
				thumb_op(g->T, CM_CMP_I, rb, rb, 0, 0);
			}
			g->taken = mark;
			trap_unless(g, C_NE, in->aux);
		} else if (!((b.imm) & m1)) {
			trap_call(g, in->aux);
		}
		if (!sgn)
			break;
		uint64_t all = n >= 8 ? ~0ull : 0xffffffffull, min = n >= 8 ? 1ull << 63
			: norm_imm((m1 >> 1) + 1, t);
		if ((b.kind == V_IMM && (b.imm & m1) != (m1 & all)) ||
		    (a.kind == V_IMM && a.imm != min))
			break;
		uint32_t okl = thumb_label(g->T);
		if (b.kind != V_IMM) {
			struct val mo = val_imm(all, n > 4 ? 2 : 1);
			thumb_b(g->T, invert(compare(g, IR_EQ, t, b, mo)), okl);
		}
		if (a.kind != V_IMM) {
			struct val mn = val_imm(min, n > 4 ? 2 : 1);
			thumb_b(g->T, invert(compare(g, IR_EQ, t, a, mn)), okl);
		}
		trap_call(g, in->aux);
		thumb_place(g->T, okl);
		break;
	}
	case IR_CHECK_NEG: {
		if (!sgn)
			break;
		struct val a = val_of(g, &in->a[0], t);
		uint64_t m1 = n >= 8 ? ~0ull : (1ull << (8 * n)) - 1;
		uint64_t min = n >= 8 ? 1ull << 63 : norm_imm((m1 >> 1) + 1, t);
		struct val mn = val_imm(min, n > 4 ? 2 : 1);
		trap_unless(g, invert(compare(g, IR_EQ, t, a, mn)), in->aux);
		break;
	}
	case IR_CHECK_SHIFT: {
		struct type *nt = otype(g, &in->a[0], t);
		struct val a = val_of(g, &in->a[0], nt), w = val_imm(8 * n, nwords(nt));
		struct type *ut = nwords(nt) > 1 ? t_uint_bits(64) : t_uint_bits(32);
		trap_unless(g, compare(g, IR_LT, ut, a, w), in->aux);
		break;
	}
	case IR_CHECK_LT: {
		struct val a = val_of(g, &in->a[0], t_uint_bits(32)), b = val_of(g, &in->a[1], t_uint_bits(32));
		trap_unless(g, compare(g, IR_LT, t_uint_bits(32), a, b), in->aux);
		break;
	}
	default: {
		struct val a = val_of(g, &in->a[0], t_uint_bits(32)), b = val_of(g, &in->a[1], t_uint_bits(32));
		trap_unless(g, compare(g, IR_LE, t_uint_bits(32), a, b), in->aux);
		break;
	}
	}
	g->taken = mark;
}

/* A check_add/check_sub right before the add/sub it guards, on the same
 * operands: the operation computes into its destination and its own
 * flags (or range test) decide the check. 1 when both were emitted. */
static int fuse_check(struct cg *g, uint32_t b, uint32_t i)
{
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *c = &bl->ins[i];
	if (i + 1 >= bl->n || (c->op != IR_CHECK_ADD && c->op != IR_CHECK_SUB))
		return 0;
	const struct ir_insn *x = &bl->ins[i + 1];
	if (x->op != (c->op == IR_CHECK_ADD ? IR_ADD : IR_SUB) || !checked_before(g, x, b, i + 1) ||
	    x->dst == IR_NONE)
		return 0;
	/* the destination must not be an operand (both are read after it is written) */
	for (int k = 0; k < 2; k++)
		if (c->a[k].kind == IRO_REG && c->a[k].reg == x->dst)
			return 0;
	struct type *t = c->ty;
	if (!t || ssize(t) > 4 || ssize(rty(g, x->dst)) != ssize(t))
		return 0;
	struct val a = val_of(g, &c->a[0], t), bb = val_of(g, &c->a[1], t), d = dst_val(g, x);
	if (d.kind == V_NONE)
		return 0;
	int ok = arith_ok(g, x->op, t, &a, &bb, 1, &d);
	trap_unless(g, ok, c->aux);
	return 1;
}

/* ---- field_rmw ---------------------------------------------------------------------------- */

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

/* A bit-field instruction (BFI, BFC) of ARMv8-M Main: rd's bits lsb ..
 * lsb + width - 1 from rn's low bits, or cleared. */
static void t2_bf(struct cg *g, int op, int rd, int rn, uint32_t lsb, uint32_t width)
{
	struct cm_insn i;
	memset(&i, 0, sizeof i);
	i.op = (uint8_t)op;
	i.rd = (uint8_t)rd, i.rn = (uint8_t)rn;
	i.shn = (uint8_t)lsb, i.width = (uint8_t)width;
	g->written |= TBIT(rd);
	thumb_t2(g->T, &i);
}

/* field_rmw by BFI (docs/thumb.md §6.10): a read, one instruction, the
 * write, when the field is contiguous and every other bit is kept as
 * read. 1 when done. */
static int field_bfi(struct cg *g, const struct ir_insn *in, uint32_t n)
{
	struct thumb *T = g->T;
	uint32_t addr = (uint32_t)in->a[0].imm, mask = in->mask, keep = in->keep;
	uint32_t all = n >= 4 ? 0xFFFFFFFFu : (1u << (8 * n)) - 1;
	if (!T->v8m || !keep || in->k >= 32 || ((~mask & all) != (keep & all)) || !mask)
		return 0;
	uint32_t f = mask >> in->k, w = 0;
	while (w < 32 && (f >> w & 1))
		w++;
	if ((f >> w) || (mask & ((1u << in->k) - 1)) || !w)
		return 0;   /* not one run of bits at the shift */
	const struct ir_opnd *vo = &in->a[1];
	uint32_t o;
	int b = io_addr(g, addr, n, &o);
	int t = scratch(g);
	thumb_op(T, ld_op(n, 1), t, b, 0, (int32_t)o);
	if (vo->kind == IRO_IMM) {
		uint32_t fv = (uint32_t)(((uint64_t)vo->imm << in->k) & mask) >> in->k;
		if (!fv) {
			t2_bf(g, CM_BFC, t, 15, in->k, w);
		} else {
			int c = scratch(g);
			thumb_imm(T, c, fv, 1);
			t2_bf(g, CM_BFI, t, c, in->k, w);
		}
	} else {
		struct type *vt = otype(g, vo, t_uint_bits(32));
		struct val v = val_of(g, vo, vt);
		int rv = get(g, &v, 0, 0);
		t2_bf(g, CM_BFI, t, rv, in->k, w);
	}
	thumb_op(T, st_op(n, 1), t, b, 0, (int32_t)o);
	return 1;
}

static void gen_field_rmw(struct cg *g, const struct ir_insn *in)
{
	struct thumb *T = g->T;
	uint32_t addr = (uint32_t)in->a[0].imm, mask = in->mask, keep = in->keep;
	const struct mf_reg *r = reg_at(T->m, addr);
	uint32_t n = r ? r->size : 4;
	const struct ir_opnd *vo = &in->a[1];
	uint32_t mark = g->taken;
	if (keep && !(r && r->set && r->clr && n == 4) && field_bfi(g, in, n)) {
		g->taken = mark;
		return;
	}
	if (vo->kind == IRO_IMM) {
		uint32_t bits = (uint32_t)((uint64_t)vo->imm << in->k) & mask;
		if (!keep) {
			uint32_t o;
			int b = io_addr(g, addr, n, &o);
			int t = scratch(g);
			thumb_imm(T, t, bits, 1);
			thumb_op(T, st_op(n, 1), t, b, 0, (int32_t)o);
		} else if (r && r->set && r->clr && n == 4) {
			/* the atomic aliases: one store each, no read (docs/thumb.md §6.4) */
			uint32_t clr = mask & ~bits;
			int t = scratch(g);
			if (clr) {
				uint32_t o;
				int b = io_addr(g, r->clr, 4, &o);
				thumb_imm(T, t, clr, 1);
				thumb_op(T, CM_STR_I, t, b, 0, (int32_t)o);
				release(g, b);
			}
			if (bits) {
				uint32_t o;
				int b = io_addr(g, r->set, 4, &o);
				thumb_imm(T, t, bits, 1);
				thumb_op(T, CM_STR_I, t, b, 0, (int32_t)o);
			}
		} else {
			uint32_t o;
			int b = io_addr(g, addr, n, &o);
			int t = scratch(g);
			thumb_op(T, ld_op(n, 1), t, b, 0, (int32_t)o);
			int c = scratch(g);
			if (rmw_bic_safe(r, keep, mask)) {
				if (mask & ~bits) {
					thumb_imm(T, c, mask & ~bits, 1);
					alu(g, CM_BIC, t, c);
				}
			} else {
				thumb_imm(T, c, keep, 1);
				alu(g, CM_AND, t, c);
			}
			if (bits) {
				thumb_imm(T, c, bits, 1);
				alu(g, CM_ORR, t, c);
			}
			thumb_op(T, st_op(n, 1), t, b, 0, (int32_t)o);
		}
		g->taken = mark;
		return;
	}
	/* a value computed at run time: (v << shift) & mask */
	struct type *vt = otype(g, vo, t_uint_bits(32));
	struct val v = val_of(g, vo, vt);
	int rv = get(g, &v, 0, 0);
	int bits = is_scratch(g, rv) ? rv : scratch(g);
	if (in->k)
		thumb_op(T, CM_LSL_I, bits, 0, rv, (int32_t)in->k);
	else
		mov(g, bits, rv);
	if (mask != (n >= 4 ? 0xffffffffu : (1u << (8 * n)) - 1) &&
	    (in->k + in->j < 32 || in->j == 0)) {
		struct val bv;
		memset(&bv, 0, sizeof bv);
		bv.kind = V_REG;
		bv.n = 1;
		bv.r[0] = (uint8_t)bits;
		struct val mv = val_imm(mask, 1);
		int rr = bin32(g, IR_AND, &bv, &bv, &mv);
		mov(g, bits, rr);
	}
	if (!keep) {
		uint32_t o;
		int b = io_addr(g, addr, n, &o);
		thumb_op(T, st_op(n, 1), bits, b, 0, (int32_t)o);
	} else if (r && r->set && r->clr && n == 4) {
		uint32_t o;
		int b = io_addr(g, r->set, 4, &o);
		thumb_op(T, CM_STR_I, bits, b, 0, (int32_t)o);
		release(g, b);
		b = io_addr(g, r->clr, 4, &o);
		thumb_op(T, CM_MOV_HI, R12, R12, b, 0);
		thumb_imm(T, b, mask, 1);
		alu(g, CM_BIC, b, bits);
		thumb_op(T, CM_MOV_HI, bits, bits, R12, 0);
		thumb_op(T, CM_STR_I, b, bits, 0, (int32_t)o);
	} else {
		int b = borrow(g, TBIT(bits), __builtin_popcount(g->freem & ~g->taken & T_LOW) < 2);
		int bb = b & 0xff;
		thumb_lit(T, bb, addr, UINT32_MAX);
		int t = scratch(g);
		thumb_op(T, ld_op(n, 1), t, bb, 0, 0);
		if (rmw_bic_safe(r, keep, mask)) {
			struct val tv;
			memset(&tv, 0, sizeof tv);
			tv.kind = V_REG;
			tv.n = 1;
			tv.r[0] = (uint8_t)t;
			struct val nm = val_imm(~mask, 1);
			int rr = bin32(g, IR_AND, &tv, &tv, &nm);
			mov(g, t, rr);
		} else {
			struct val tv;
			memset(&tv, 0, sizeof tv);
			tv.kind = V_REG;
			tv.n = 1;
			tv.r[0] = (uint8_t)t;
			struct val km = val_imm(keep, 1);
			int rr = bin32(g, IR_AND, &tv, &tv, &km);
			mov(g, t, rr);
		}
		alu(g, CM_ORR, t, bits);
		thumb_op(T, st_op(n, 1), t, bb, 0, 0);
		unborrow(g, b);
	}
	g->taken = mark;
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
	uint32_t mark = g->taken;
	struct addr a = addr_of(g, &in->a[0]);
	if (is_niche(t)) {
		int one = type_layout(t->a) == 0 && t->a->size == 1;
		int two = type_layout(t->a) == 0 && t->a->size == 2;
		int rd = dreg(g, &d, 0, is_scratch(g, a.base) ? a.base : -1);
		load_n(g, &a, 0, one ? 1 : two ? 2 : 4, rd);
		/* 0 is None: the tag is (x != 0) */
		int t2 = scratch(g);
		thumb_op(g->T, CM_SUB_I3, t2, rd, 0, 1);   /* t2 = x - 1: C set when x != 0 */
		alu(g, CM_SBC, rd, t2);                    /* rd = x - (x - 1) - !C = C */
		put(g, &d, 0, rd);
		g->taken = mark;
		return;
	}
	uint32_t ts = tag_size(t);
	int rd = dreg(g, &d, 0, is_scratch(g, a.base) ? a.base : -1);
	load_n(g, &a, 0, ts > 4 ? 4 : ts, rd);
	put(g, &d, 0, rd);
	g->taken = mark;
}

static void gen_set_tag(struct cg *g, const struct ir_insn *in)
{
	int sp;
	struct type *t = agg_at(g, &in->a[0], &sp);
	if (!t)
		return;
	uint32_t mark = g->taken;
	if (is_niche(t)) {
		if (in->k == 0) {
			struct addr a = addr_of(g, &in->a[0]);
			int z = scratch(g);
			thumb_op(g->T, CM_MOV_I, z, z, 0, 0);
			uint32_t sz = type_layout(t->a) == 0 ? t->a->size : 4;
			store_n(g, &a, 0, sz == 1 ? 1 : sz == 2 ? 2 : 4, z);
		} else if (g->pa_reg && in->a[0].kind == IRO_REG && in->a[0].reg + 1 == g->pa_reg) {
			g->pa_reg = 0;
		}
		g->taken = mark;
		return;
	}
	uint32_t ts = tag_size(t);
	struct addr a = addr_of(g, &in->a[0]);
	int k = scratch(g);
	thumb_imm(g->T, k, in->k, 1);
	store_n(g, &a, 0, ts > 4 ? 4 : ts, k);
	g->taken = mark;
}

static void gen_len(struct cg *g, const struct ir_insn *in)
{
	struct val d = dst_val(g, in);
	struct type *rt = in->a[0].kind == IRO_REG ? rty(g, in->a[0].reg) : NULL;
	if (is_fat(rt) || (rt && rt->kind == TY_OPAQUE)) {
		struct val p = val_of(g, &in->a[0], rt), hi = p;
		if (hi.kind == V_REG || hi.kind == V_HIGH)
			hi.r[0] = hi.r[1];
		else if (hi.kind == V_STACK)
			hi.off += 4;
		else
			hi.imm >>= 32;
		hi.n = 1;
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
	uint32_t pre, mark = g->taken;
	cap_prefix(arr, &pre);
	struct addr a = addr_of(g, &in->a[0]);
	int rd = dreg(g, &d, 0, is_scratch(g, a.base) ? a.base : -1);
	load_n(g, &a, 0, pre, rd);
	put(g, &d, 0, rd);
	g->taken = mark;
}

static void gen_set_len(struct cg *g, const struct ir_insn *in)
{
	int sp;
	struct type *arr = agg_at(g, &in->a[0], &sp);
	if (!arr || arr->kind != TY_ARRAY || arr->sub != ARR_CAP)
		return;
	uint32_t pre, mark = g->taken;
	cap_prefix(arr, &pre);
	struct val v = val_of(g, &in->a[1], t_uint_bits(32));
	int rv = get(g, &v, 0, 0);
	struct addr a = addr_of(g, &in->a[0]);
	store_n(g, &a, 0, pre, rv);
	g->taken = mark;
}

static void gen_fill(struct cg *g, const struct ir_insn *in)
{
	struct type *at = in->ty;
	if (!at || at->kind != TY_ARRAY || type_layout(at->a) != 0)
		return;
	struct type *et = at->a;
	uint32_t es = align_up(et->size, et->align), cnt = at->len;
	if (!cnt || !es)
		return;
	uint32_t mark = g->taken;
	int scalar = ir_is_scalar(et);
	if (scalar && es * cnt <= 32 && (es == 1 || es == 2 || es == 4 || es == 8)) {
		struct val v = val_of(g, &in->a[1], et);
		struct addr a = addr_of(g, &in->a[0]);
		for (uint32_t w = 0; w < (es > 4 ? 2u : 1u); w++) {
			int rv = get(g, &v, (int)w, 0);
			for (uint32_t i = 0; i < cnt; i++)
				store_n(g, &a, i * es + 4 * w, es > 4 ? 4 : es, rv);
			release(g, rv);
		}
		g->taken = mark;
		return;
	}
	/* a helper: __fill(dst, &element, size, count); a scalar element goes
	 * through the call temporaries */
	struct val ops[4];
	ops[0] = val_of(g, &in->a[0], t_uint_bits(32));
	if (scalar) {
		struct val v = val_of(g, &in->a[1], et);
		for (uint32_t w = 0; w < (es > 4 ? 2u : 1u); w++) {
			int rv = get(g, &v, (int)w, 0);
			sp_str(g, rv, g->outgoing + 4 * w);
			release(g, rv);
		}
		/* its address: SP + outgoing, made in r1 after the move */
		ops[1] = val_imm(0, 1);
	} else {
		ops[1] = val_of(g, &in->a[1], t_uint_bits(32));
	}
	ops[2] = val_imm(es, 1);
	ops[3] = val_imm(cnt, 1);
	uint32_t w[4] = {1, 1, 1, 1};
	struct pm m[8];
	int k = 0;
	for (int i = 0; i < 4; i++)
		k = pm_add(m, k, &ops[i], 1, i);
	if (scalar) {
		k--;   /* r1 is not moved: it is SP + outgoing, below */
		memmove(&m[1], &m[2], 2 * sizeof m[0]);
		k = 3;
	}
	pmove(g, m, k);
	if (scalar) {
		/* r1 <- SP + outgoing (after r0, r2, r3 are in place) */
		sp_addr(g, R1, g->outgoing);
	}
	(void)w;
	thumb_bl(g->T, thumb_helper(g->T, TH_MEMSET));
	g->lr_needed = 1;
	g->taken = mark;
}

/* ---- intrinsics ---------------------------------------------------------------------------- */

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
	uint32_t mark = g->taken;
	uint32_t no = thumb_label(g->T), end = thumb_label(g->T);
	if (has_lo) {
		struct val k = val_imm(norm_imm(lo, xt), x.n);
		thumb_b(g->T, compare(g, IR_LT, xt, x, k), no);
	}
	if (has_hi) {
		struct val k = val_imm(hi, x.n);
		thumb_b(g->T, compare(g, IR_GT, xt, x, k), no);
	}
	int rd = dreg(g, &d, 0, -1);
	thumb_op(g->T, CM_MOV_I, rd, rd, 0, 1);
	thumb_b(g->T, C_AL, end);
	thumb_place(g->T, no);
	thumb_op(g->T, CM_MOV_I, rd, rd, 0, 0);
	thumb_place(g->T, end);
	put(g, &d, 0, rd);
	g->taken = mark;
}

/* ldrex and strex (ARMv8-M Main, docs/thumb.md §6.10): LDREX/LDREXB/LDREXH
 * of the Atomic at a[0], and STREX of a[1] there with its status (0: it
 * stored) in a register that is neither the value's nor the address's. */
static void gen_excl(struct cg *g, const struct ir_insn *in)
{
	struct type *t = pointee(g, &in->a[0]);
	if (t && t->kind == TY_OPAQUE && t->n)
		t = t->list[0];
	uint32_t n = t ? ssize(t) : 4, mark = g->taken;
	struct val p = val_of(g, &in->a[0], rty(g, in->a[0].reg));
	int rn = get(g, &p, 0, 0);
	struct val d = dst_val(g, in);
	struct cm_insn i;
	memset(&i, 0, sizeof i);
	i.width = (uint8_t)n;
	i.rn = (uint8_t)rn;
	if (in->aux == IRI_LDREX) {
		int rd = dreg(g, &d, 0, -1);
		i.op = CM_LDREX;
		i.rd = (uint8_t)rd;
		thumb_t2(g->T, &i);
		g->written |= TBIT(rd);
		if (n < 4 && thumb_is_signed(t))
			norm(g, rd, t);
		put(g, &d, 0, rd);
	} else {
		struct val v = val_of(g, &in->a[1], t);
		int rv = get(g, &v, 0, 0);
		int rs = d.kind == V_REG ? d.r[0] : -1;
		int b = -1;
		if (rs < 0 || rs == rv || rs == rn) {
			b = pick_or_borrow(g, TBIT(rv) | TBIT(rn));
			rs = b & 0xFF;
		}
		i.op = CM_STREX;
		i.rd = (uint8_t)rv;
		i.ra = (uint8_t)rs;
		thumb_t2(g->T, &i);
		g->written |= TBIT(rs);
		put(g, &d, 0, rs);
		if (b >= 0)
			unborrow(g, b);
	}
	g->taken = mark;
}

static void gen_atomic(struct cg *g, const struct ir_insn *in)
{
	struct type *t = in->aux == IRI_ATOMIC_STORE ? otype(g, &in->a[1], NULL)
		: in->dst != IR_NONE ? rty(g, in->dst) : NULL;
	if (!t)
		t = pointee(g, &in->a[0]);
	if (t && t->kind == TY_OPAQUE && t->n)
		t = t->list[0];
	uint32_t n = t ? ssize(t) : 1;
	uint32_t mark = g->taken;
	int plain = n <= 4 && (in->aux == IRI_ATOMIC_LOAD || in->aux == IRI_ATOMIC_STORE);
	int pm_reg = -1;
	if (!plain) {
		/* PRIMASK goes into r12 by way of a scratch (MRS writes a low or high register) */
		pm_reg = R12;
		thumb_op(g->T, CM_MRS, R12, 0, 0, 16);
		thumb_op(g->T, CM_CPS, 0, 0, 0, 2);
		g->T->cur->mi[g->T->cur->nmi - 1].cond = 1;
	}
	struct addr a = addr_of(g, &in->a[0]);
	uint32_t words = n > 4 ? 2 : 1, wn = n > 4 ? 4 : n;
	switch (in->aux) {
	case IRI_ATOMIC_LOAD: {
		struct val d = dst_val(g, in);
		for (uint32_t w = 0; w < words; w++) {
			int rd = dreg(g, &d, (int)w, -1);
			load_n(g, &a, 4 * w, wn, rd);
			if (n < 4 && thumb_is_signed(t))
				norm(g, rd, t);
			put(g, &d, (int)w, rd);
			if (!is_scratch(g, rd) || d.kind != V_REG)
				release(g, rd);
		}
		break;
	}
	case IRI_ATOMIC_STORE: {
		struct val v = val_of(g, &in->a[1], t);
		for (uint32_t w = 0; w < words; w++) {
			int rv = get(g, &v, (int)w, 0);
			store_n(g, &a, 4 * w, wn, rv);
			release(g, rv);
		}
		break;
	}
	case IRI_ATOMIC_SWAP: {
		struct val v = val_of(g, &in->a[1], t), d = dst_val(g, in);
		for (uint32_t w = 0; w < words; w++) {
			uint32_t m2 = g->taken;
			/* The new value first, then the old one straight into the
			 * result's register when it holds neither the address nor the
			 * new value, else a scratch or a borrowed register (a swap
			 * under pressure has no third scratch). */
			int rv = get(g, &v, (int)w, 0);
			uint32_t avoid = (a.base >= 0 && a.base < 8 ? TBIT(a.base) : 0) |
					 (rv >= 0 && rv < 8 ? TBIT(rv) : 0);
			int b = -1, old;
			if (d.kind == V_REG && d.r[w] < 8 && !(avoid & TBIT(d.r[w]))) {
				old = d.r[w];
			} else {
				b = pick_or_borrow(g, avoid);
				old = b & 0xff;
			}
			load_n(g, &a, 4 * w, wn, old);
			store_n(g, &a, 4 * w, wn, rv);
			if (n < 4 && thumb_is_signed(t))
				norm(g, old, t);
			put(g, &d, (int)w, old);
			if (b >= 0)
				unborrow(g, b);
			g->taken = m2;
		}
		break;
	}
	default: {   /* add, sub, or, and: the new value; the old one is not given */
		struct val v = val_of(g, &in->a[1], t), d = dst_val(g, in);
		int op = in->aux == IRI_ATOMIC_ADD ? IR_ADD : in->aux == IRI_ATOMIC_OR ? IR_OR
			: in->aux == IRI_ATOMIC_AND ? IR_AND : IR_SUB;
		if (words > 1 && (op == IR_OR || op == IR_AND)) {
			/* 64-bit or / and: word by word, no carry */
			for (uint32_t w = 0; w < 2; w++) {
				int x = scratch(g);
				load_n(g, &a, 4 * w, 4, x);
				int rb = get(g, &v, (int)w, 1);
				alu(g, op == IR_OR ? CM_ORR : CM_AND, x, rb);
				release(g, rb);
				store_n(g, &a, 4 * w, 4, x);
				release(g, x);
			}
			break;
		}
		if (words == 1) {
			/* At most three registers: the address, the operand (an
			 * add or sub of 0..255 needs none) and the value, which is
			 * borrowed when the instruction leaves no scratch. */
			int64_t k = v.kind == V_IMM ? (int64_t)v.imm : -1;
			int small = (op == IR_ADD || op == IR_SUB) && v.kind == V_IMM && k >= 0 && k <= 255;
			int rb = small ? -1 : get(g, &v, 0, 0);
			uint32_t avoid = (a.base >= 0 && a.base < 8 ? TBIT(a.base) : 0) |
					 (rb >= 0 && rb < 8 ? TBIT(rb) : 0);
			int b = pick_or_borrow(g, avoid), x = b & 0xff;
			load_n(g, &a, 0, wn, x);
			if (small)
				thumb_op(g->T, op == IR_ADD ? CM_ADD_I8 : CM_SUB_I8, x, x, 0, (int32_t)k);
			else if (op == IR_ADD || op == IR_SUB)
				thumb_op(g->T, op == IR_ADD ? CM_ADD_R : CM_SUB_R, x, x, rb, 0);
			else
				alu(g, op == IR_OR ? CM_ORR : CM_AND, x, rb);
			if (rb >= 0)
				release(g, rb);
			if (n < 4)
				norm(g, x, t);
			store_n(g, &a, 0, wn, x);
			if (in->dst != IR_NONE)
				put(g, &d, 0, x);
			unborrow(g, b);
		} else {
			/* 64-bit: the carry through two words */
			int x = scratch(g);
			load_n(g, &a, 0, 4, x);
			int rb = get(g, &v, 0, 0);
			thumb_op(g->T, op == IR_ADD ? CM_ADD_R : CM_SUB_R, x, x, rb, 0);
			release(g, rb);
			store_n(g, &a, 0, 4, x);
			if (in->dst != IR_NONE)
				put(g, &d, 0, x);
			load_n(g, &a, 4, 4, x);
			rb = get(g, &v, 1, 1);
			alu(g, op == IR_ADD ? CM_ADC : CM_SBC, x, rb);
			release(g, rb);
			store_n(g, &a, 4, 4, x);
			if (in->dst != IR_NONE)
				put(g, &d, 1, x);
		}
		break;
	}
	}
	if (pm_reg >= 0)
		thumb_op(g->T, CM_MSR, 0, R12, 0, 16);
	g->taken = mark;
}

/* A register (r0..r11) holding word w of v for Thumb-2 ops: its own if
 * V_REG/V_HIGH, else a scratch/borrowed low register. Unborrow via t2_unget. */
static int t2_get(struct cg *g, const struct val *v, int w, uint32_t avoid)
{
	if (v->kind == V_REG || v->kind == V_HIGH)
		return v->r[w] | 0x200;
	int r = pick_or_borrow(g, avoid);
	get_into(g, v, w, r & 0xFF, 0);
	return r;
}

static void t2_unget(struct cg *g, int r)
{
	if (!(r & 0x200))
		unborrow(g, r);
}

/* Inline 64-bit wrapping multiply on ARMv8-M Main: umull + up to two mla. */
static void mul64_v8m(struct cg *g, const struct val *d, const struct val *a, const struct val *b)
{
	int need_b1 = b->kind != V_IMM || (uint32_t)(b->imm >> 32) != 0;
	int need_a1 = a->kind != V_IMM || (uint32_t)(a->imm >> 32) != 0;
	uint32_t dmask = (d->kind == V_REG || d->kind == V_HIGH) ? (TBIT(d->r[0]) | TBIT(d->r[1])) : 0;
	int a0 = t2_get(g, a, 0, dmask);
	int ra0 = a0 & 0xFF;
	int b0 = t2_get(g, b, 0, dmask | TBIT(ra0));
	int rb0 = b0 & 0xFF;
	uint32_t keep = 0;
	if (need_b1) {
		keep |= TBIT(ra0);
		if (b->kind == V_REG || b->kind == V_HIGH)
			keep |= TBIT(b->r[1]);
	}
	if (need_a1) {
		keep |= TBIT(rb0);
		if (a->kind == V_REG || a->kind == V_HIGH)
			keep |= TBIT(a->r[1]);
	}
	int lo = (d->kind == V_REG || d->kind == V_HIGH) && !(keep & TBIT(d->r[0]))
		? (d->r[0] | 0x200)
		: pick_or_borrow(g, dmask | keep | TBIT(ra0) | TBIT(rb0));
	int rlo = lo & 0xFF;
	int hi = (d->kind == V_REG || d->kind == V_HIGH) && d->r[1] != rlo && !(keep & TBIT(d->r[1]))
		? (d->r[1] | 0x200)
		: pick_or_borrow(g, dmask | keep | TBIT(ra0) | TBIT(rb0) | TBIT(rlo));
	int rhi = hi & 0xFF;
	t2_op(g, CM_UMULL, rlo, ra0, rb0, rhi);
	if (need_b1) {
		int b1 = t2_get(g, b, 1, keep | TBIT(rlo) | TBIT(rhi));
		t2_op(g, CM_MLA, rhi, ra0, b1 & 0xFF, rhi);
		t2_unget(g, b1);
	}
	if (need_a1) {
		int a1 = t2_get(g, a, 1, keep | TBIT(rlo) | TBIT(rhi));
		t2_op(g, CM_MLA, rhi, a1 & 0xFF, rb0, rhi);
		t2_unget(g, a1);
	}
	put(g, d, 0, rlo);
	put(g, d, 1, rhi);
	t2_unget(g, hi);
	t2_unget(g, lo);
	t2_unget(g, b0);
	t2_unget(g, a0);
}

static void gen_intrinsic(struct cg *g, const struct ir_insn *in)
{
	struct thumb *T = g->T;
	switch (in->aux) {
	case IRI_SEV:   /* hal.cpu.sev, .wfe, .fence (docs/cores.md §5) */
		thumb_op(T, CM_SEV, 0, 0, 0, 4);
		return;
	case IRI_WFE:
		thumb_op(T, CM_WFE, 0, 0, 0, 2);
		return;
	case IRI_FENCE:
		thumb_op(T, CM_DMB, 0, 0, 0, 15);
		return;
	case IRI_LDREX: case IRI_STREX:
		gen_excl(g, in);
		return;
	case IRI_ATOMIC_LOAD: case IRI_ATOMIC_STORE: case IRI_ATOMIC_ADD: case IRI_ATOMIC_SUB:
	case IRI_ATOMIC_SWAP: case IRI_ATOMIC_OR: case IRI_ATOMIC_AND:
		gen_atomic(g, in);
		return;
	case IRI_CLI: case IRI_SEI:
		thumb_op(T, CM_CPS, 0, 0, 0, 2);
		T->cur->mi[T->cur->nmi - 1].cond = in->aux == IRI_CLI;
		return;
	case IRI_SLEEP:
		/* With sei: wfi with interrupts still masked, which a pending
		 * interrupt wakes all the same (ARMv6-M B1.5.19), then cpsie i takes
		 * it: no interrupt is lost between the test and the sleep
		 * (docs/thumb.md §6.5). */
		thumb_op(T, CM_WFI, 0, 0, 0, 3);
		if (in->n && in->a[0].kind == IRO_IMM && in->a[0].imm) {
			thumb_op(T, CM_CPS, 0, 0, 0, 2);
			T->cur->mi[T->cur->nmi - 1].cond = 0;
		}
		return;
	case IRI_RESTART: {   /* SYSRESETREQ through the architecture's AIRCR */
		uint32_t hook = thumb_reset_hook(T);
		if (hook != UINT32_MAX) {
			/* the manifest's fn system_reset(), which does not return
			 * (docs/thumb.md §6.5) */
			thumb_bl(T, hook);
			return;
		}
		uint32_t mark = g->taken;
		int b = scratch(g), v = scratch(g);
		thumb_lit(T, b, 0xE000ED0Cu, UINT32_MAX);
		thumb_lit(T, v, 0x05FA0004u, UINT32_MAX);
		thumb_op(T, CM_DSB, 0, 0, 0, 15);
		thumb_op(T, CM_STR_I, v, b, 0, 0);
		thumb_op(T, CM_DSB, 0, 0, 0, 15);
		g->taken = mark;
		return;
	}
	case IRI_MASK: {   /* PRIMASK, then cpsid i (docs/exec.md §14.7) */
		struct val d = dst_val(g, in);
		uint32_t mark = g->taken;
		int rd = dreg(g, &d, 0, -1);
		thumb_op(T, CM_MRS, rd, 0, 0, 16);
		put(g, &d, 0, rd);
		thumb_op(T, CM_CPS, 0, 0, 0, 2);
		T->cur->mi[T->cur->nmi - 1].cond = 1;
		g->taken = mark;
		return;
	}
	case IRI_UNMASK: {   /* PRIMASK back */
		uint32_t mark = g->taken;
		struct val v = val_of(g, &in->a[0], NULL);
		int rs = get(g, &v, 0, 0);
		thumb_op(T, CM_MSR, 0, rs, 0, 16);
		release(g, rs);
		g->taken = mark;
		return;
	}
	case IRI_MASK_TO: {   /* BASEPRI raised to the priority on ARMv8-M Main, else PRIMASK
			       * (docs/exec.md §15.4) */
		struct val d = dst_val(g, in);
		uint32_t mark = g->taken;
		int rd = dreg(g, &d, 0, -1);
		if (T->v8m) {
			struct val v = val_of(g, &in->a[0], NULL);
			int rs = get(g, &v, 0, 0);
			thumb_op(T, CM_MRS, rd, 0, 0, 17);
			thumb_op(T, CM_MSR, 0, rs, 0, 18);   /* BASEPRI_MAX: only raises */
			release(g, rs);
			put(g, &d, 0, rd);
		} else {
			thumb_op(T, CM_MRS, rd, 0, 0, 16);
			put(g, &d, 0, rd);
			thumb_op(T, CM_CPS, 0, 0, 0, 2);
			T->cur->mi[T->cur->nmi - 1].cond = 1;
		}
		g->taken = mark;
		return;
	}
	case IRI_UNMASK_TO: {   /* BASEPRI, or PRIMASK, back */
		uint32_t mark = g->taken;
		struct val v = val_of(g, &in->a[0], NULL);
		int rs = get(g, &v, 0, 0);
		thumb_op(T, CM_MSR, 0, rs, 0, T->v8m ? 17 : 16);
		release(g, rs);
		g->taken = mark;
		return;
	}
	case IRI_BOOT: {   /* the boot record (docs/thumb.md §7) */
		if (T->img->lib) {
			error_at(in->sp, "build --lib: hal.cpu.boot() reads the trap word the image's startup "
				 "checks, and a library has none (docs/toolchain.md)");
			T->errors++;
			return;
		}
		struct val d = dst_val(g, in);
		uint32_t mark = g->taken;
		T->boot_record = 1;
		int rd = dreg(g, &d, 0, -1);
		thumb_lit(T, rd, T->img->trap_word, UINT32_MAX);
		thumb_op(T, CM_LDRH_I, rd, rd, 0, 0);
		put(g, &d, 0, rd);
		g->taken = mark;
		return;
	}
	case IRI_TEST_CASE: case IRI_TEST_CASE_WIDE: case IRI_TEST_VERDICT: {
		if (!T->img->test_case) {
			error_at(in->sp, "%s reaches the test block, which only an image gyr test builds "
				 "has", ir_intrinsic_name(in->aux));
			T->errors++;
			return;
		}
		uint32_t mark = g->taken;
		int b = scratch(g);
		if (in->aux == IRI_TEST_VERDICT) {
			struct val v = val_of(g, &in->a[0], t_uint_bits(8));
			int rv = get(g, &v, 0, 0);
			thumb_lit(T, b, T->img->test_verdict, UINT32_MAX);
			thumb_op(T, CM_STRB_I, rv, b, 0, 0);
		} else {
			struct val d = dst_val(g, in);
			thumb_lit(T, b, T->img->test_case, UINT32_MAX);
			int rd = dreg(g, &d, 0, b);
			thumb_op(T, in->aux == IRI_TEST_CASE ? CM_LDRB_I : CM_LDR_I, rd, b, 0, 0);
			put(g, &d, 0, rd);
		}
		g->taken = mark;
		return;
	}
	case IRI_FITS:
		gen_fits(g, in);
		return;
	case IRI_FSQRT: {   /* vsqrt.f32 s0, s0 (docs/concept.md, float methods) */
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			return;
		uint32_t mark = g->taken;
		struct type *dt = rty(g, in->dst);
		struct val a = val_of(g, &in->a[0], dt);
		int ra = get(g, &a, 0, 0);
		vfp(g, CM_VMOV_SR, ra, 0, 0, 0, 0);
		release(g, ra);
		vfp(g, CM_VSQRT, 0, 0, 0, 0, 0);
		int rd = dreg(g, &d, 0, -1);
		vfp(g, CM_VMOV_RS, rd, 0, 0, 0, 0);
		put(g, &d, 0, rd);
		g->taken = mark;
		return;
	}
	case IRI_AS_STR: {
		struct val d = dst_val(g, in), s = val_of(g, &in->a[0], otype(g, &in->a[0], NULL));
		copy_val(g, &d, &s);
		return;
	}
	case IRI_UNIT: {
		struct val d = dst_val(g, in);
		struct type *xt = otype(g, &in->a[0], NULL), *dt = rty(g, in->dst);
		struct val x = val_of(g, &in->a[0], xt ? xt : dt);
		gen_cast(g, &d, &x, xt ? xt : dt, dt);
		int64_t s = ir_unit_scale(in->name);
		int k = log2_exact((uint64_t)s);
		if (k == 0 || d.kind == V_NONE)
			return;
		if (k > 0) {
			shift_imm(g, 1, 0, &d, &d, (uint32_t)k, dt);
			return;
		}
		if (d.n == 1) {
			struct val sv = val_imm((uint64_t)s, 1);
			uint32_t mark = g->taken;
			int r = bin32(g, IR_MUL, &d, &d, &sv);
			norm(g, r, dt);
			put(g, &d, 0, r);
			g->taken = mark;
			return;
		}
		if (T->v8m) {
			struct val sv = val_imm((uint64_t)s, 2);
			uint32_t mark = g->taken;
			mul64_v8m(g, &d, &d, &sv);
			g->taken = mark;
			return;
		}
		struct val ops[2] = {d, val_imm((uint64_t)s, 2)};
		uint32_t w[2] = {2, 2};
		call_helper(g, TH_MUL64, ops, w, 2);
		from_r0(g, &d);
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
			uint32_t mark = g->taken;
			int r = scratch(g);
			if (thumb_emit_delay(T, c, r) != 0)
				unsupported(g, "a delay of more than 3 x 2^32 cycles");
			g->taken = mark;
			return;
		}
		struct val d = val_of(g, &in->a[0], NULL);
		d.n = 2;
		uint32_t w = 2;
		call_helper(g, TH_SPIN, &d, &w, 1);
		return;
	}
	case IRI_UART_TX:
		unsupported(g, "the soft UART transmitter (intrinsic uart_tx, an AVR port's)");
		return;
	case IRI_RUN_CODE: {   /* the cpu engine's routine (docs/thumb.md §6.10) */
		struct val ops[2] = {val_of(g, &in->a[0], otype(g, &in->a[0], NULL)),
				     val_of(g, &in->a[1], otype(g, &in->a[1], NULL))};
		struct val d = dst_val(g, in);
		struct pm m[4];
		int k = pm_add(m, 0, &ops[0], 1, 0);
		k = pm_add(m, k, &ops[1], 1, 1);
		pmove(g, m, k);
		thumb_op(T, CM_ADD_I8, 1, 1, 0, 1);   /* the Thumb bit */
		thumb_op(T, CM_BLX, 0, 0, 1, 0);
		g->lr_needed = 1;
		from_r0(g, &d);
		return;
	}
	case IRI_ROM_U16: {   /* a halfword of the boot ROM (docs/thumb.md §6.14) */
		struct val d = dst_val(g, in);
		uint32_t mark = g->taken;
		int rd = dreg(g, &d, 0, -1);
		struct val a = val_of(g, &in->a[0], otype(g, &in->a[0], NULL));
		get_into(g, &a, 0, rd, 0);
		thumb_op(T, CM_LDRH_I, rd, rd, 0, 0);
		put(g, &d, 0, rd);
		g->taken = mark;
		return;
	}
	case IRI_ROM_CALL: {   /* a boot ROM function, by the AAPCS (docs/thumb.md §6.14) */
		struct val ops[5];
		for (int k = 0; k < 5; k++)
			ops[k] = val_of(g, &in->a[k], otype(g, &in->a[k], NULL));
		struct val d = dst_val(g, in);
		uint32_t mark = g->taken;
		/* the function in one of r4..r7 (free, else pushed and popped
		 * after), the four words in r0..r3, all at once */
		int b = borrow(g, 0x0Fu, 0), x = b & 0xff;
		struct pm m[5];
		int k = 0;
		for (int j = 0; j < 4; j++)
			k = pm_add(m, k, &ops[1 + j], 1, j);
		k = pm_add(m, k, &ops[0], 1, x);
		pmove(g, m, k);
		thumb_op(T, CM_BLX, 0, 0, x, 0);   /* the address as the ROM gives it: Thumb bit set */
		g->lr_needed = 1;
		unborrow(g, b);
		from_r0(g, &d);
		g->taken = mark;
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
	struct type *t = rty(g, in->dst);
	struct val d = dst_val(g, in);
	struct val a = val_of(g, &in->a[0], t), b = val_of(g, &in->a[1], t);
	uint32_t n = ssize(t);
	int sgn = thumb_is_signed(t);
	uint32_t mark = g->taken;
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
				gen_bin64(g, IR_AND, &d, &a, &mk);
			}
			g->taken = mark;
			return;
		}
	}
	if (in->op == IR_MUL) {
		if (b.kind == V_IMM && log2_exact(b.imm) >= 0) {
			shift_imm(g, 1, 0, &d, &a, (uint32_t)log2_exact(b.imm), t);
			g->taken = mark;
			return;
		}
		if (a.kind == V_IMM && log2_exact(a.imm) >= 0) {
			shift_imm(g, 1, 0, &d, &b, (uint32_t)log2_exact(a.imm), t);
			g->taken = mark;
			return;
		}
		if (n <= 4) {
			int r = bin32(g, IR_MUL, &d, &a, &b);
			if (!g->check_fused)
				norm(g, r, t);
			put(g, &d, 0, r);
			g->taken = mark;
			return;
		}
		if (g->T->v8m) {
			mul64_v8m(g, &d, &a, &b);
			g->taken = mark;
			return;
		}
		struct val ops[2] = {a, b};
		uint32_t w[2] = {2, 2};
		call_helper(g, TH_MUL64, ops, w, 2);
		from_r0(g, &d);
		return;
	}
	if (g->T->v8m && n <= 4) {
		/* ARMv8-M Main's divide (docs/thumb.md §6.10): SDIV/UDIV, and the
		 * remainder a - (a / b) * b by MLS; no helper */
		int ra = get(g, &a, 0, 0), rb = get(g, &b, 0, 0);
		int op = sgn ? CM_SDIV : CM_UDIV;
		if (in->op == IR_DIV) {
			int rd = dreg(g, &d, 0, ra);
			t2_op(g, op, rd, ra, rb, 0);
			put(g, &d, 0, rd);
		} else {
			int q = pick_or_borrow(g, TBIT(ra) | TBIT(rb));
			t2_op(g, op, q & 0xFF, ra, rb, 0);
			int rd = dreg(g, &d, 0, ra);
			t2_op(g, CM_MLS, rd, q & 0xFF, rb, ra);
			unborrow(g, q);
			put(g, &d, 0, rd);
		}
		g->taken = mark;
		return;
	}
	int id = n > 4 ? (in->op == IR_DIV ? (sgn ? TH_DIV64 : TH_UDIV64) : (sgn ? TH_REM64 : TH_UREM64))
		: (in->op == IR_DIV ? (sgn ? TH_DIV32 : TH_UDIV32) : (sgn ? TH_REM32 : TH_UREM32));
	struct val ops[2] = {a, b};
	uint32_t w[2] = {n > 4 ? 2u : 1u, n > 4 ? 2u : 1u};
	call_helper(g, id, ops, w, 2);
	if (n < 4 && in->op == IR_DIV && sgn) {
		/* MIN / -1 cannot reach here (check_div); the quotient fits */
	}
	from_r0(g, &d);
}

/* ---- the instruction ------------------------------------------------------------------------ */

/* Can the address that instruction i of block b makes be folded into the
 * load or store right after it (the only reader)? Returns that offset in
 * *off and its base in *base. */
static int fold_addr(struct cg *g, uint32_t b, uint32_t i)
{
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	if (i + 1 >= bl->n || in->dst == IR_NONE || g->uses[in->dst] != 1)
		return 0;
	const struct ir_insn *nx = &bl->ins[i + 1];
	int reads = 0;
	switch (nx->op) {
	case IR_LOAD:
		reads = nx->space != IRS_IO && nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst;
		break;
	case IR_STORE:
		reads = nx->space != IRS_IO && nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst &&
			!(nx->a[1].kind == IRO_REG && nx->a[1].reg == in->dst);
		break;
	case IR_GET_TAG: case IR_SET_TAG: case IR_LEN: case IR_SET_LEN:
		reads = nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst &&
			!(nx->n > 1 && nx->a[1].kind == IRO_REG && nx->a[1].reg == in->dst);
		break;
	default:
		break;
	}
	return reads;
}

/* A bit test (docs/thumb.md §6.1): `[shr s = x, k ;] and a = s, 1 << n ;
 * eq/ne c = a, 0 (or the mask) ; cbr c`, each value read once, in a row.
 * Bit n + k of x goes into N by one lsls, and the cbr branches on it.
 * Returns the instructions folded (to skip after this one), or 0. */
static int bit_test(struct cg *g, uint32_t b, uint32_t i)
{
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	uint32_t k = 0, j = i;
	const struct ir_opnd *x = NULL;
	if (in->op == IR_SHR && in->a[1].kind == IRO_IMM && in->dst != IR_NONE &&
	    !thumb_is_signed(rty(g, in->dst)) && ssize(rty(g, in->dst)) <= 4 && g->uses[in->dst] == 1) {
		k = (uint32_t)in->a[1].imm;
		x = &in->a[0];
		j++;
		if (j >= bl->n)
			return 0;
		in = &bl->ins[j];
		if (in->op != IR_AND || in->a[0].kind != IRO_REG || in->a[0].reg != bl->ins[i].dst)
			return 0;
	} else if (in->op == IR_AND) {
		x = &in->a[0];
	} else {
		return 0;
	}
	if (in->op != IR_AND || in->a[1].kind != IRO_IMM || in->dst == IR_NONE || g->uses[in->dst] != 1 ||
	    x->kind != IRO_REG || ssize(rty(g, in->dst)) > 4)
		return 0;
	int n = log2_exact((uint64_t)in->a[1].imm & 0xffffffffu);
	if (n < 0 || n + (int)k > 31 || j + 2 >= bl->n)
		return 0;
	const struct ir_insn *c = &bl->ins[j + 1], *t = &bl->ins[j + 2];
	if ((c->op != IR_EQ && c->op != IR_NE) || c->a[0].kind != IRO_REG || c->a[0].reg != in->dst ||
	    c->a[1].kind != IRO_IMM || (c->a[1].imm != 0 && c->a[1].imm != in->a[1].imm) ||
	    c->dst == IR_NONE || g->uses[c->dst] != 1 || t->op != IR_CBR || t->a[0].kind != IRO_REG ||
	    t->a[0].reg != c->dst)
		return 0;
	struct val xv = val_of(g, x, rty(g, x->reg));
	int rx = get(g, &xv, 0, 0);
	int sh = 31 - (n + (int)k);
	if (g->T->v8m && !sh) {
		/* the sign bit: cmp, which keeps every register (docs/thumb.md §6.10) */
		thumb_op(g->T, CM_CMP_I, rx, rx, 0, 0);
	} else {
		/* on ARMv8-M Main x itself when this is its one use, in the block
		 * that defines it, so the scratch keeps what it holds */
		int own = 0;
		for (uint32_t q = 0; g->T->v8m && q < i; q++)
			own |= bl->ins[q].dst == x->reg;
		int s = is_scratch(g, rx) || (own && g->uses[x->reg] == 1) ? rx : scratch(g);
		thumb_op(g->T, CM_LSL_I, s, 0, rx, sh);
	}
	int set = (c->op == IR_NE) == (c->a[1].imm == 0);
	g->fused = 1;
	g->fcond = set ? C_MI : C_PL;
	return (int)(j + 1 - i);
}

/* Thumb-2 UBFX/SBFX bitfield extraction:
 *   1. (x >> lsb) & ((1 << w) - 1)  ->  ubfx rd, x, #lsb, #w
 *   2. (x << shl_k) >> shr_k        ->  sbfx/ubfx rd, x, #(shr_k-shl_k), #(32-shr_k)
 * Returns 1 when it consumed instruction i and i+1, else 0. */
static int fold_bfx(struct cg *g, uint32_t b, uint32_t i)
{
	if (!g->T->v8m)
		return 0;
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	if (i + 1 >= bl->n || in->dst == IR_NONE || g->uses[in->dst] != 1)
		return 0;
	if (in->a[1].kind != IRO_IMM)
		return 0;
	const struct ir_insn *nx = &bl->ins[i + 1];
	struct type *dt = rty(g, in->dst);
	if (!dt || ssize(dt) > 4 || dt->kind == TY_FLOAT)
		return 0;
	if (nx->dst == IR_NONE)
		return 0;
	struct type *nt = rty(g, nx->dst);
	if (!nt || ssize(nt) > 4 || nt->kind == TY_FLOAT)
		return 0;
	int op = 0;
	uint32_t lsb = 0, w = 0;
	if (in->op == IR_SHR && nx->op == IR_AND) {
		uint32_t sh = (uint32_t)in->a[1].imm;
		const struct ir_opnd *mo = NULL;
		if (nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst && nx->a[1].kind == IRO_IMM)
			mo = &nx->a[1];
		else if (nx->a[1].kind == IRO_REG && nx->a[1].reg == in->dst && nx->a[0].kind == IRO_IMM)
			mo = &nx->a[0];
		if (!mo)
			return 0;
		uint64_t mask = (uint64_t)mo->imm & 0xffffffffull;
		if (!mask || (mask & (mask + 1)))
			return 0;
		w = (uint32_t)__builtin_popcountll(mask);
		if (sh >= 32 || w == 0 || sh + w > 32)
			return 0;
		/* If nt is signed and narrower than 32 bits, a mask reaching its
		 * sign bit would need sign-extension; skip narrow signed targets. */
		if (ssize(nt) < 4 && thumb_is_signed(nt) && w >= 8 * ssize(nt))
			return 0;
		op = CM_UBFX;
		lsb = sh;
	} else if (in->op == IR_SHL && nx->op == IR_SHR &&
		   nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst && nx->a[1].kind == IRO_IMM) {
		if (ssize(dt) != 4 || ssize(nt) != 4)
			return 0;
		uint32_t shl_k = (uint32_t)in->a[1].imm, shr_k = (uint32_t)nx->a[1].imm;
		if (shl_k >= 32 || shr_k >= 32 || shr_k < shl_k)
			return 0;
		lsb = shr_k - shl_k;
		w = 32 - shr_k;
		op = thumb_is_signed(nt) ? CM_SBFX : CM_UBFX;
	} else {
		return 0;
	}
	struct val d = dst_val(g, nx);
	if (d.kind == V_NONE)
		return 1;
	struct val a = val_of(g, &in->a[0], dt);
	int ra = (a.kind == V_REG || a.kind == V_HIGH) ? a.r[0] : get(g, &a, 0, 0);
	int rd = (d.kind == V_REG || d.kind == V_HIGH) ? d.r[0] : dreg(g, &d, 0, ra);
	struct cm_insn ci;
	memset(&ci, 0, sizeof ci);
	ci.op = (uint8_t)op;
	ci.rd = (uint8_t)rd;
	ci.rn = (uint8_t)ra;
	ci.shn = (uint8_t)lsb;
	ci.width = (uint8_t)w;
	g->written |= TBIT(rd);
	thumb_t2(g->T, &ci);
	put(g, &d, 0, rd);
	return 1;
}

void thumb_gen_insn(struct cg *g, uint32_t b, uint32_t i)
{
	struct thumb *T = g->T;
	const struct ir_block *bl = &g->f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	uint32_t next = b + 1;
	while (g->skip_block && next < g->f->nblocks && g->skip_block[next])
		next++;   /* blocks left without code (io_switch) */
	g->sp = in->sp;
	g->cur_block = b;
	T->src_file = in->sp.file + 1;
	T->src_pos = in->sp.start + 1;
	g->pos = g->ra.pos[b] + i;
	g->freem = T_LOW & ~g->ra.occ[g->pos];
	g->taken = 0;
	struct type *dt = in->dst != IR_NONE ? rty(g, in->dst) : NULL;
	int fused_check = g->check_fused;
	uint32_t pending = g->pa_reg;
	g->check_fused = 0;
	if ((in->op == IR_SHR || in->op == IR_AND) && (g->skip_next = bit_test(g, b, i)) != 0)
		return;
	if ((in->op == IR_SHR || in->op == IR_SHL) && (g->skip_next = fold_bfx(g, b, i)) != 0)
		return;
	switch (in->op) {
	case IR_COPY: {
		struct val d = dst_val(g, in), s = val_of(g, &in->a[0], dt);
		copy_val(g, &d, &s);
		break;
	}
	case IR_ADD: case IR_SUB: case IR_AND: case IR_OR: case IR_XOR: {
		if (dt && dt->kind == TY_FLOAT) {
			gen_fop(g, in, dt);
			break;
		}
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct val a = val_of(g, &in->a[0], dt), c = val_of(g, &in->a[1], dt);
		if (d.n == 2) {
			gen_bin64(g, in->op, &d, &a, &c);
			break;
		}
		int r = bin32(g, in->op, &d, &a, &c);
		if ((in->op == IR_ADD || in->op == IR_SUB) && !fused_check && !checked_before(g, in, b, i) &&
		    !iv_fits(g, in, b))
			norm(g, r, dt);
		put(g, &d, 0, r);
		break;
	}
	case IR_MUL: case IR_DIV: case IR_REM:
		if (dt && dt->kind == TY_FLOAT) {
			gen_fop(g, in, dt);
			break;
		}
		g->check_fused = in->op == IR_MUL && checked_before(g, in, b, i);
		gen_muldiv(g, in);
		g->check_fused = 0;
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
			call_helper(g, left ? TH_SHL64 : arith ? TH_SAR64 : TH_SHR64, ops, w, 2);
			from_r0(g, &d);
			break;
		}
		int ra = get(g, &a, 0, 0), rn = get(g, &c, 0, 0);
		int rd = dreg(g, &d, 0, is_scratch(g, ra) ? ra : -1);
		if (rd == rn && rd != ra) {
			int t = scratch(g);
			mov(g, t, ra);
			alu(g, left ? CM_LSL_R : arith ? CM_ASR_R : CM_LSR_R, t, rn);
			mov(g, rd, t);
		} else {
			mov(g, rd, ra);
			alu(g, left ? CM_LSL_R : arith ? CM_ASR_R : CM_LSR_R, rd, rn);
		}
		if (left)
			norm(g, rd, dt);
		put(g, &d, 0, rd);
		break;
	}
	case IR_NEG: {
		if (dt && dt->kind == TY_FLOAT) {
			gen_fop(g, in, dt);
			break;
		}
		struct val d = dst_val(g, in), a = val_of(g, &in->a[0], dt);
		if (d.kind == V_NONE)
			break;
		if (d.n == 2) {
			int z = scratch(g);
			thumb_op(T, CM_MOV_I, z, z, 0, 0);
			int ra = get(g, &a, 0, 0);
			int rd = dreg(g, &d, 0, ra);
			thumb_op(T, CM_RSB, rd, rd, ra, 0);
			put(g, &d, 0, rd);
			release(g, rd);
			release(g, ra);
			int rh = get(g, &a, 1, 1);
			alu(g, CM_SBC, z, rh);
			put(g, &d, 1, z);
			break;
		}
		int ra = get(g, &a, 0, 0);
		int rd = dreg(g, &d, 0, ra);
		thumb_op(T, CM_RSB, rd, rd, ra, 0);
		norm(g, rd, dt);
		put(g, &d, 0, rd);
		break;
	}
	case IR_NOT: {
		struct val d = dst_val(g, in), a = val_of(g, &in->a[0], dt);
		if (d.kind == V_NONE)
			break;
		if (dt->kind == TY_BOOL) {
			struct val one = val_imm(1, 1);
			int r = bin32(g, IR_XOR, &d, &a, &one);
			put(g, &d, 0, r);
			break;
		}
		for (uint32_t w = 0; w < d.n; w++) {
			uint32_t mark = g->taken;
			int ra = get(g, &a, (int)w, 0);
			int rd = dreg(g, &d, (int)w, ra);
			thumb_op(T, CM_MVN, rd, rd, ra, 0);
			if (d.n == 1 && !thumb_is_signed(dt))
				norm(g, rd, dt);
			put(g, &d, (int)w, rd);
			g->taken = mark;
		}
		break;
	}
	case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE: {
		struct type *t = otype(g, &in->a[0], otype(g, &in->a[1], t_uint_bits(32)));
		struct val a = val_of(g, &in->a[0], t), c = val_of(g, &in->a[1], t);
		const struct ir_insn *nx = i + 1 < bl->n ? &bl->ins[i + 1] : NULL;
		int fuse = nx && nx->op == IR_CBR && nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst &&
			   g->uses[in->dst] == 1;
		int stay;
		if (fuse && io_switch(g, b, i)) {
			g->skip_next = 1;
			break;
		}
		if (fuse && i == 0 && rotated(g, b, &stay)) {
			/* the test goes to the latch (IR_BR below) */
			if (!g->rot)
				g->rot = arena_alloc(T->a, g->f->nblocks + 1);
			g->rot[b] = 1;
			g->skip_next = 1;
			break;
		}
		/* a short-circuit's bool, read only by a cbr after it and by the
		 * join block's (bool_joins): the branch goes where the join's
		 * cbr would */
		uint32_t jt = 0, jf = 0;
		int thread = 0;
		if (nx && g->join && nx->op == IR_CBR && nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst &&
		    (g->join[nx->succ[0]] || g->join[nx->succ[1]])) {
			const struct ir_insn *j0 = &g->f->blocks[nx->succ[0]].ins[0], *j1 = &g->f->blocks[nx->succ[1]].ins[0];
			jt = g->join[nx->succ[0]] ? j0->succ[0] : nx->succ[0];
			jf = g->join[nx->succ[1]] ? j1->succ[1] : nx->succ[1];
			thread = 1;
		} else if (nx && g->join && nx->op == IR_BR && g->join[nx->succ[0]] &&
			   g->f->blocks[nx->succ[0]].ins[0].a[0].reg == in->dst) {
			jt = g->f->blocks[nx->succ[0]].ins[0].succ[0];
			jf = g->f->blocks[nx->succ[0]].ins[0].succ[1];
			thread = 1;
		}
		if (thread) {
			int cond = compare(g, in->op, t, a, c);
			branch2(g, cond, jt, jf, next);
			g->skip_next = 1;
			break;
		}
		/* !compare read by the cbr after it: the inverse condition */
		const struct ir_insn *nn = i + 2 < bl->n ? &bl->ins[i + 2] : NULL;
		int nfuse = nx && nx->op == IR_NOT && nx->a[0].kind == IRO_REG && nx->a[0].reg == in->dst &&
			    g->uses[in->dst] == 1 && nx->dst != IR_NONE && nx->dst < g->f->nregs &&
			    rty(g, nx->dst) && rty(g, nx->dst)->kind == TY_BOOL && g->uses[nx->dst] == 1 && nn &&
			    nn->op == IR_CBR && nn->a[0].kind == IRO_REG && nn->a[0].reg == nx->dst;
		struct val d = dst_val(g, in);
		/* ARMv6-M: a bool in a register of its own, no operand's, is 0
		 * before the compare and 1 after a b<!c> over it (6 bytes, not
		 * §6.1's 8) */
		int pre = !T->v8m && !fuse && !nfuse && d.kind == V_REG && d.n == 1;
		for (int w = 0; pre && w < 2; w++)
			pre = !((a.kind == V_REG || a.kind == V_HIGH) && w < a.n && a.r[w] == d.r[0]) &&
			      !((c.kind == V_REG || c.kind == V_HIGH) && w < c.n && c.r[w] == d.r[0]);
		if (pre)
			thumb_op(T, CM_MOV_I, d.r[0], d.r[0], 0, 0);
		int cond = compare(g, in->op, t, a, c);
		if (fuse || nfuse) {
			g->fused = 1;
			g->fcond = nfuse ? invert(cond) : cond;
			g->skip_next = nfuse;
			break;
		}
		if (pre) {
			uint32_t skip = thumb_label(T);
			thumb_b(T, invert(cond), skip);
			thumb_op(T, CM_MOV_I, d.r[0], d.r[0], 0, 1);
			thumb_place(T, skip);
			break;
		}
		seNULL(g, &d, cond);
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
		struct type *t = otype(g, &in->a[0], otype(g, &in->a[1], NULL));
		struct val a = val_of(g, &in->a[0], t), c = val_of(g, &in->a[1], t), d = dst_val(g, in);
		int ok = arith_ok(g, in->op == IR_OVF_ADD ? IR_ADD : IR_SUB, t, &a, &c, 0, NULL);
		seNULL(g, &d, invert(ok));
		break;
	}
	case IR_OVF_MUL: {
		struct type *t = otype(g, &in->a[0], otype(g, &in->a[1], NULL));
		struct val a = val_of(g, &in->a[0], t), c = val_of(g, &in->a[1], t), d = dst_val(g, in);
		int ok = mul_ok(g, t, &a, &c);
		seNULL(g, &d, invert(ok));
		break;
	}
	case IR_ADDR: {
		uint32_t off = g->slot_off[in->k];
		if (fold_addr(g, b, i)) {
			g->pa_reg = in->dst + 1;
			g->pa_base = RSP;
			g->pa_off = off;
			g->pa_align = 4;
			break;
		}
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		int rd = dreg(g, &d, 0, -1);
		sp_addr(g, rd, off);
		put(g, &d, 0, rd);
		break;
	}
	case IR_FNADDR: {   /* the address C calls a #[c_callback] fn at: Thumb bit set */
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE || !in->callee)
			break;
		int rd = dreg(g, &d, 0, -1);
		thumb_lit(T, rd, 1, T->fn_sym[in->callee->mark]);
		put(g, &d, 0, rd);
		break;
	}
	case IR_GLOBAL: {
		struct val d = dst_val(g, in);
		uint32_t si = in->glob && in->glob->id < T->nids ? T->static_of_id[in->glob->id]
			: UINT32_MAX;
		if (si == UINT32_MAX || d.kind == V_NONE)
			break;
		int rd = dreg(g, &d, 0, -1);
		thumb_lit(T, rd, 0, T->static_sym[si]);
		if (fold_addr(g, b, i) && d.kind == V_REG) {
			g->pa_reg = in->dst + 1;
			g->pa_base = rd;
			g->pa_off = 0;
			g->pa_align = g->align[in->dst];
			break;
		}
		put(g, &d, 0, rd);
		break;
	}
	case IR_FIELD: case IR_PAYLOAD: {
		struct type *t = pointee(g, &in->a[0]);
		uint32_t off = t ? field_off(t, in) : 0;
		if (fold_addr(g, b, i)) {
			if (g->pa_reg && in->a[0].kind == IRO_REG && in->a[0].reg + 1 == g->pa_reg) {
				g->pa_reg = in->dst + 1;   /* a field of a folded address */
				g->pa_off += off;
				g->pa_align = g->align[in->dst];
				break;
			}
			struct val p = val_of(g, &in->a[0], t_uint_bits(32));
			if (p.kind == V_REG) {
				g->pa_reg = in->dst + 1;
				g->pa_base = p.r[0];
				g->pa_off = off;
				g->pa_align = g->align[in->a[0].reg];
				break;
			}
		}
		if (g->pa_reg && in->a[0].kind == IRO_REG && in->a[0].reg + 1 == g->pa_reg) {
			/* the folded base is consumed here instead */
			struct addr a = addr_of(g, &in->a[0]);
			struct val d = dst_val(g, in);
			int rd = dreg(g, &d, 0, -1);
			if (a.base == RSP)
				sp_addr(g, rd, a.off + off);
			else
				add_imm(g, rd, a.base, a.off + off);
			put(g, &d, 0, rd);
			break;
		}
		struct val d = dst_val(g, in), p = val_of(g, &in->a[0], t_uint_bits(32));
		if (d.kind == V_NONE)
			break;
		addr_plus(g, &d, &p, off);
		break;
	}
	case IR_ELEM: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		struct type *at = pointee(g, &in->a[0]);
		if (in->a[1].kind == IRO_IMM && at && at->kind == TY_ARRAY && type_layout(at->a) == 0 &&
		    fold_addr(g, b, i) && !is_fat(otype(g, &in->a[0], NULL))) {
			uint32_t es = align_up(at->a->size, at->a->align), pre = 0, off = 0;
			if (at->sub == ARR_CAP)
				off = cap_prefix(at, &pre);
			struct val p = val_of(g, &in->a[0], t_uint_bits(32));
			if (p.kind == V_REG) {
				g->pa_reg = in->dst + 1;
				g->pa_base = p.r[0];
				g->pa_off = off + (uint32_t)in->a[1].imm * es;
				g->pa_align = g->align[in->dst];
				break;
			}
		}
		int rd = d.kind == V_REG ? d.r[0] : -1;
		/* the result's register may be the base's or the index's (both
		 * read before it is written) */
		if (rd >= 0 && in->a[1].kind == IRO_REG && val_reg(g, in->a[1].reg).kind == V_REG &&
		    val_reg(g, in->a[1].reg).r[0] == rd)
			rd = -1;
		int r = elem_addr(g, &in->a[0], &in->a[1], rd);
		put(g, &d, 0, r);
		break;
	}
	case IR_MKSLICE: {
		struct val d = dst_val(g, in);
		if (d.kind == V_NONE)
			break;
		int r = elem_addr(g, &in->a[0], &in->a[1], -1);
		/* the length first into a scratch: hi - lo */
		struct val l = val_of(g, &in->a[1], t_uint_bits(32)), h = val_of(g, &in->a[2], t_uint_bits(32));
		struct val nv;
		memset(&nv, 0, sizeof nv);
		nv.kind = V_NONE;
		struct val dl = d;
		dl.r[0] = d.r[1];
		dl.off = d.off + 4;
		dl.n = 1;
		if (d.kind == V_REG && d.r[1] == r) {
			int t = scratch(g);
			mov(g, t, r);
			r = t;
		}
		put(g, &d, 0, r);
		release(g, r);
		int rl = bin32(g, IR_SUB, d.kind == V_REG ? &dl : &nv, &h, &l);
		put(g, &dl, 0, rl);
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
	case IR_BR: {
		int stay;
		struct thumb_loop *L = in->succ[0] <= b && g->rot && g->rot[in->succ[0]] ? rotated(g, in->succ[0], &stay)
			: NULL;
		if (L && L->end == b) {
			/* the test of a rotated loop, at its bottom */
			const struct ir_insn *c = &g->f->blocks[in->succ[0]].ins[0];
			struct type *t = otype(g, &c->a[0], otype(g, &c->a[1], t_uint_bits(32)));
			int cond = compare(g, c->op, t, val_of(g, &c->a[0], t), val_of(g, &c->a[1], t));
			cbranch(g, stay ? cond : invert(cond), in->succ[0] + 1);
			if (b + 1 != next)
				thumb_b(T, C_AL, b + 1);
			L->ir_head = UINT32_MAX;   /* a loop that tests at the bottom (docs/stack.md §4) */
			break;
		}
		if (in->succ[0] != next)
			thumb_b(T, C_AL, in->succ[0]);
		break;
	}
	case IR_CBR: {
		if (g->fused) {
			g->fused = 0;
			branch2(g, g->fcond, in->succ[0], in->succ[1], next);
			break;
		}
		if (in->a[0].kind == IRO_IMM) {
			uint32_t t = in->succ[in->a[0].imm ? 0 : 1];
			if (t != next)
				thumb_b(T, C_AL, t);
			break;
		}
		struct val c = val_of(g, &in->a[0], NULL);
		int r = get(g, &c, 0, 0);
		thumb_op(T, CM_CMP_I, r, r, 0, 0);
		branch2(g, C_NE, in->succ[0], in->succ[1], next);
		break;
	}
	case IR_RET: {
		const struct thumb_abi *fa = &T->abi[g->f->mark];
		if (in->n && fa->ret) {
			struct pm m[2];
			struct type *rt = g->f->ret;
			struct val v = val_of(g, &in->a[0], rt);
			int k = pm_add(m, 0, &v, fa->ret, 0);
			pmove(g, m, k);
		} else if (fa->retagg && g->res_slot != UINT32_MAX) {
			sp_ldr(g, R0, g->res_slot);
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
	if (g->pa_reg && g->pa_reg == pending)
		g->pa_reg = 0;
}

/* ---- short-circuit bools (docs/thumb.md §6.1) ---------------------------------------- */

/* The blocks J that are a cbr of a bool d alone, every predecessor
 * before J ending in a compare into d and a branch to J, or the compare
 * and a cbr of d with J one successor, and d read by nothing but those
 * cbrs: J gets no code (cg.skip_block), each predecessor branches where
 * J's cbr would (cg.join). Called before the body is generated. */
void thumb_bool_joins(struct cg *g)
{
	const struct ir_func *f = g->f;
	if (g->T->img->opt == 2 || !f->nblocks)
		return;
	preds(g);
	uint8_t *join = arena_alloc(g->T->a, f->nblocks + 1);
	int any = 0;
	for (uint32_t j = 1; j < f->nblocks; j++) {
		const struct ir_block *jb = &f->blocks[j];
		const struct ir_insn *cb = &jb->ins[0];
		if (jb->n != 1 || cb->op != IR_CBR || cb->a[0].kind != IRO_REG || cb->succ[0] <= j || cb->succ[1] <= j ||
		    cb->succ[0] == cb->succ[1])
			continue;
		uint32_t d = cb->a[0].reg, reads = 1, np = 0;
		int ok = 1;
		for (uint32_t p = 0; p < f->nblocks && ok; p++) {
			const struct ir_block *pb = &f->blocks[p];
			const struct ir_insn *t = &pb->ins[pb->n - 1];
			int to = 0;
			for (uint32_t s = 0; s < t->nsucc; s++)
				to |= t->succ[s] == j;
			if (!to)
				continue;
			np++;
			const struct ir_insn *c = pb->n >= 2 ? &pb->ins[pb->n - 2] : NULL;
			if (p >= j || !c || !is_cmp(c->op) || c->dst != d ||
			    nwords(otype(g, &c->a[0], otype(g, &c->a[1], t_uint_bits(32)))) != 1)
				ok = 0;
			else if (t->op == IR_CBR)
				ok = t->a[0].kind == IRO_REG && t->a[0].reg == d && t->succ[0] != t->succ[1], reads++;
			else if (t->op != IR_BR)
				ok = 0;
		}
		if (ok && np == g->npred[j] && np >= 1 && g->uses[d] == reads) {
			join[j] = 1;
			any = 1;
		}
	}
	/* a join's successors must have code: the branches go to them */
	for (int changed = 1; changed && any;) {
		changed = 0;
		for (uint32_t j = 0; j < f->nblocks; j++)
			if (join[j] && (join[f->blocks[j].ins[0].succ[0]] || join[f->blocks[j].ins[0].succ[1]])) {
				join[j] = 0;
				changed = 1;
			}
	}
	for (uint32_t j = 0; j < f->nblocks && any; j++)
		if (join[j])
			g->skip_block[j] = 1;
	g->join = any ? join : NULL;
}

/* ---- counted loops (docs/thumb.md §6.1) ---------------------------------------------- */

/* The predecessors of every IR block, counted once. */
static void preds(struct cg *g)
{
	const struct ir_func *f = g->f;
	if (g->npred)
		return;
	g->npred = arena_alloc(g->T->a, (f->nblocks + 1) * sizeof *g->npred);
	for (uint32_t k = 0; k < f->nblocks; k++) {
		const struct ir_insn *t = &f->blocks[k].ins[f->blocks[k].n - 1];
		for (uint32_t s = 0; s < t->nsucc; s++)
			g->npred[t->succ[s]]++;
	}
}

static int is_cmp(int op)
{
	return op == IR_EQ || op == IR_NE || op == IR_LT || op == IR_LE || op == IR_GT || op == IR_GE;
}

/* A counted loop that runs at least once whose header h is its test
 * alone (a compare and the cbr), its body from h + 1 to the latch, the
 * one block that branches back, and its exit right after the latch: the
 * test goes to the bottom of the latch, the header has no code, and the
 * loop is entered at its body. Its record (from then on one of a loop
 * that tests at the bottom), or NULL; *stay: the cbr's sense that stays. */
static struct thumb_loop *rotated(struct cg *g, uint32_t h, int *stay)
{
	const struct ir_func *f = g->f;
	const struct ir_block *hb = &f->blocks[h];
	if (hb->n != 2 || !is_cmp(hb->ins[0].op) || hb->ins[1].op != IR_CBR || hb->ins[1].a[0].kind != IRO_REG ||
	    hb->ins[1].a[0].reg != hb->ins[0].dst || g->uses[hb->ins[0].dst] != 1 || g->T->img->opt == 2)
		return NULL;
	if (nwords(otype(g, &hb->ins[0].a[0], otype(g, &hb->ins[0].a[1], t_uint_bits(32)))) != 1)
		return NULL;
	struct thumb_fn *fn = g->T->cur;
	struct thumb_loop *L = NULL;
	for (uint32_t k = 0; k < fn->nloops; k++)
		if (fn->loops[k].start == h) {
			if (L)
				return NULL;
			L = &fn->loops[k];
		}
	if (!L || L->trips < 1 || L->bound || L->end <= h)
		return NULL;
	uint32_t l = L->end;
	const struct ir_insn *lt = &f->blocks[l].ins[f->blocks[l].n - 1];
	if (lt->op != IR_BR || lt->succ[0] != h)
		return NULL;
	preds(g);
	if (g->npred[h] != 2)
		return NULL;
	uint32_t in = hb->ins[1].succ[0], out = hb->ins[1].succ[1];
	if (in == h + 1 && out == l + 1)
		*stay = 1;
	else if (out == h + 1 && in == l + 1)
		*stay = 0;
	else
		return NULL;
	return L;
}

/* x = x + s (s > 0), x unsigned and narrower than a word, in the latch
 * of a loop whose header tests x < K before the body, x defined there
 * and once before the loop, and K - 1 + s within x's type: the sum needs
 * no normalisation. */
static int iv_fits(const struct cg *g, const struct ir_insn *in, uint32_t b)
{
	const struct ir_func *f = g->f;
	if (in->op != IR_ADD || in->a[0].kind != IRO_REG || in->dst != in->a[0].reg || in->a[1].kind != IRO_IMM ||
	    in->a[1].imm <= 0)
		return 0;
	struct type *t = rty(g, in->dst);
	uint32_t sz = ssize(t);
	if (!t || t->kind != TY_INT || thumb_is_signed(t) || sz >= 4 || !sz)
		return 0;
	const struct ir_insn *lt = &f->blocks[b].ins[f->blocks[b].n - 1];
	if (lt->op != IR_BR || lt->succ[0] > b)
		return 0;
	uint32_t h = lt->succ[0], x = in->dst;
	const struct ir_block *hb = &f->blocks[h];
	const struct ir_insn *cb = &hb->ins[hb->n - 1], *c = NULL;
	if (cb->op != IR_CBR || cb->a[0].kind != IRO_REG)
		return 0;
	for (uint32_t i = 0; i + 1 < hb->n; i++)
		if (hb->ins[i].dst == cb->a[0].reg)
			c = &hb->ins[i];
	if (!c || c->op != IR_LT || c->a[0].kind != IRO_REG || c->a[0].reg != x || c->a[1].kind != IRO_IMM ||
	    cb->succ[0] < h || cb->succ[0] > b || (cb->succ[1] >= h && cb->succ[1] <= b))
		return 0;
	uint32_t defs = 0, outside = 0;
	for (uint32_t k = 0; k < f->nblocks; k++)
		for (uint32_t i = 0; i < f->blocks[k].n; i++)
			if (f->blocks[k].ins[i].dst == x) {
				defs++;
				outside += k < h || k > b;
			}
	uint64_t max = (1ull << (8 * sz)) - 1, k = (uint64_t)c->a[1].imm & max;
	return defs == 2 && outside == 1 && k >= 1 && k - 1 + (uint64_t)in->a[1].imm <= max;
}

/* ---- an io store chain as one indexed store (docs/thumb.md §6.4) ------------------------ */

#define IO_SWITCH_MAX 256   /* cases of one chain */

/* Block s as one arm of a chain: a store.io and a branch. */
static const struct ir_insn *chain_arm(const struct cg *g, uint32_t s, uint32_t *join)
{
	const struct ir_block *bl = &g->f->blocks[s];
	if (bl->n != 2 || bl->ins[1].op != IR_BR || bl->ins[0].op != IR_STORE)
		return NULL;
	const struct ir_insn *x = &bl->ins[0];
	if (!(x->space == IRS_IO || x->a[0].kind == IRO_IMM) || x->a[0].kind != IRO_IMM)
		return NULL;
	*join = bl->ins[1].succ[0];
	return x;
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

/* `if x == k0 { R0 = v } else if x == k0 + 1 { R1 = v } ...`, each test
 * after the first a block of its own, each arm one store.io of the same
 * v and a branch to one join after them all, the registers' addresses a
 * progression by 1, 2, 4 or 8 bytes: one range check and an indexed
 * store, the chain's other blocks left without code. The eq at (b, i)
 * with the cbr after it; 1 when it was made so. */
static int io_switch(struct cg *g, uint32_t b, uint32_t i)
{
	const struct ir_func *f = g->f;
	const struct ir_block *bl = &f->blocks[b];
	const struct ir_insn *in = &bl->ins[i];
	if (!g->skip_block || g->T->img->opt == 2 || in->op != IR_EQ || in->a[0].kind != IRO_REG || in->a[1].kind != IRO_IMM ||
	    in->a[1].imm < 0 || in->a[1].imm > 7 || nwords(rty(g, in->a[0].reg)) != 1)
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
		/* the next test: [eq x, k0 + n ; cbr] alone in its block */
		const struct ir_block *nb = &f->blocks[els];
		if (els <= b || g->npred[els] != 1 || nb->n != 2 || nb->ins[0].op != IR_EQ ||
		    nb->ins[1].op != IR_CBR || nb->ins[0].a[0].kind != IRO_REG || nb->ins[0].a[0].reg != x ||
		    nb->ins[0].a[1].kind != IRO_IMM || nb->ins[0].a[1].imm != (int64_t)(k0 + n) ||
		    nb->ins[1].a[0].kind != IRO_REG || nb->ins[1].a[0].reg != nb->ins[0].dst ||
		    g->uses[nb->ins[0].dst] != 1)
			break;
		/* taken into the chain only once its arm is */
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
	if (n < 3 || sh < 0 || (int64_t)size > stride || n > 255 || join <= b)
		return 0;
	for (uint32_t k = 0; k < nskip; k++)
		if (skip[k] >= join)
			return 0;   /* a skipped block after the join: a loop might end there */
	int xlow = val_reg(g, x).kind == V_REG;
	int vlow = st0->a[1].kind == IRO_REG && val_reg(g, st0->a[1].reg).kind == V_REG;
	uint32_t need = 1 + (!xlow || k0 || sh) + !vlow;
	uint32_t avail = g->freem & ~g->taken & T_LOW;
	if ((uint32_t)__builtin_popcount(avail) < need)
		return 0;
	/* when the registers a call may change and those the function saves
	 * anyway are one short, the address is summed into the base and the
	 * value made in the index's register: two bytes more, no push */
	uint32_t cheap = avail & (0xfu | ((g->ra.used | g->written) & T_SAVED_LOW));
	int sum = !vlow && sh && (uint32_t)__builtin_popcount(cheap) < need;
	struct thumb *T = g->T;
	struct val xv = val_reg(g, x);
	int rx = get(g, &xv, 0, 0), ri = rx;
	if (k0) {
		ri = scratch(g);
		thumb_op(T, CM_SUB_I3, ri, rx, 0, (int32_t)k0);
	}
	thumb_op(T, CM_CMP_I, ri, ri, 0, (int32_t)n);
	thumb_b(T, C_HS, els);
	int rt = ri;
	if (sh) {
		rt = is_scratch(g, ri) ? ri : scratch(g);
		thumb_op(T, CM_LSL_I, rt, 0, ri, sh);
	}
	int base = scratch(g);
	thumb_lit(T, base, a0, UINT32_MAX);
	struct type *vt = otype(g, &st0->a[1], t_uint_bits(32));
	struct val v = val_of(g, &st0->a[1], vt);
	if (sum && is_scratch(g, rt)) {
		thumb_op(T, CM_ADD_R, base, base, rt, 0);
		get_into(g, &v, 0, rt, 0);
		thumb_op(T, st_op(size, 1), rt, base, 0, 0);
	} else {
		int rv = get(g, &v, 0, 0);
		thumb_op(T, st_op(size, 0), rv, base, rt, 0);
	}
	for (uint32_t k = 0; k < nskip; k++)
		g->skip_block[skip[k]] = 1;
	uint32_t nx = b + 1;
	while (nx < f->nblocks && g->skip_block[nx])
		nx++;
	if (join != nx)
		thumb_b(T, C_AL, join);
	return 1;
}

/* ---- alignment of references (docs/thumb.md §6.2) ------------------------------------------ */

static uint32_t natural(const struct type *ref)
{
	const struct type *t = ref && ref->kind == TY_REF ? ref->a : NULL;
	if (!t || type_layout((struct type *)t) != 0)
		return 1;
	if (t->kind == TY_ARRAY && t->sub != ARR_FIXED && t->sub != ARR_CAP)
		t = t->a;
	if (type_layout((struct type *)t) != 0)
		return 1;
	return t->align > 4 ? 4 : t->align ? t->align : 1;
}

void thumb_alignments(struct cg *g, arena *a)
{
	struct ir_func *f = g->f;
	uint32_t nr = f->nregs;
	g->align = arena_alloc(a, nr + 1);
	for (uint32_t r = 0; r < nr; r++)
		g->align[r] = (uint8_t)(r < f->nparams ? natural(f->regs[r].ty) : 4);
	/* the definitions that make addresses: the minimum over each register's
	 * definitions, to a fixed point (it only goes down) */
	for (int changed = 1, guard = 0; changed && guard < 16; guard++) {
		changed = 0;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->dst == IR_NONE || in->dst >= nr)
					continue;
				struct type *dt = f->regs[in->dst].ty;
				if (!dt || dt->kind != TY_REF)
					continue;
				uint32_t al = natural(dt);
				const struct ir_opnd *o = in->n ? &in->a[0] : NULL;
				uint32_t base = o && o->kind == IRO_REG && o->reg < nr ? g->align[o->reg] : 4;
				switch (in->op) {
				case IR_ADDR: al = 4; break;
				case IR_GLOBAL: al = in->glob && type_layout(in->glob->ty) == 0 && in->glob->ty->align >= 4
						? 4 : 4; break;
				case IR_FIELD: case IR_PAYLOAD: {
					struct type *t = o ? pointee(g, o) : NULL;
					uint32_t off = t ? field_off(t, in) : 0;
					al = off ? gcd32(base, off) : base;
					break;
				}
				case IR_ELEM: case IR_MKSLICE: {
					struct type *at = o ? pointee(g, o) : NULL;
					if (!at || at->kind != TY_ARRAY || type_layout(at->a) != 0)
						break;
					uint32_t es = align_up(at->a->size, at->a->align), pre = 0, off = 0;
					if (at->sub == ARR_CAP)
						off = cap_prefix(at, &pre);
					al = base;
					if (off)
						al = gcd32(al, off);
					if (in->a[1].kind == IRO_IMM)
						al = (uint32_t)in->a[1].imm * es + off ? gcd32(al, (uint32_t)in->a[1].imm * es + off) : al;
					else if (es)
						al = gcd32(al, es);
					break;
				}
				case IR_COPY:
					al = base;
					break;
				case IR_CAST:
					al = o && o->kind == IRO_REG && f->regs[o->reg].ty &&
					     f->regs[o->reg].ty->kind == TY_REF ? base : al;
					break;
				default:
					break;
				}
				if (al > 4)
					al = 4;
				if (al < g->align[in->dst]) {
					g->align[in->dst] = (uint8_t)al;
					changed = 1;
				}
			}
	}
}
