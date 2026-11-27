/* NEON selection for the AArch64 backend: intrinsic simd.OP on native
 * vectors (docs/simd.md §6). The stage simd left only the shapes and
 * operations simd_has() claims for NEON; each is one instruction or a
 * short fixed sequence here. A vector is the class A64C_V128 (a whole q
 * register; a 64-bit shape uses the low half and the .8b/.4h/.2s
 * arrangements). v30 and v31 are the scratch registers. */

#include "a64_impl.h"
#include "diag.h"
#include "simd.h"

#include <string.h>

#define EMIT(g, w) a64_emit((g)->C, (g)->fn, (w))

static struct type *ty_of(const struct a64_cg *g, uint32_t r)
{
	return r < g->f->nregs ? g->f->regs[r].ty : NULL;
}

/* The arrangement of vector type v: .8b … .2d. */
static int arr_of(const struct type *v)
{
	int q = v->len * (v->a->bits / 8) == 16;
	switch (v->a->bits) {
	case 8: return q ? A64_ARR_16B : A64_ARR_8B;
	case 16: return q ? A64_ARR_8H : A64_ARR_4H;
	case 32: return q ? A64_ARR_4S : A64_ARR_2S;
	default: return q ? A64_ARR_2D : A64_ARR_1D;
	}
}

static int q_of(const struct type *v)
{
	return v->len * (v->a->bits / 8) == 16;
}

static int es_of(const struct type *v)
{
	return v->a->bits == 8 ? A64_ES_B : v->a->bits == 16 ? A64_ES_H : v->a->bits == 32 ? A64_ES_S
		: A64_ES_D;
}

static int is_fl(const struct type *v)
{
	return v->a->kind == TY_FLOAT;
}

static int is_sg(const struct type *v)
{
	return !is_fl(v) && (v->a->flags & INT_SIGNED);
}

static void unsupported(struct a64_cg *g, const struct ir_insn *in, const struct type *v)
{
	char buf[64];
	error_at(in->sp, "simd.%s of %s is not supported by the AArch64 backend", in->name,
		 type_str(v, buf, sizeof buf));
	g->C->errors++;
}

/* A lane of a vector into a general register, as a T of the IR holds it
 * (a narrow signed lane sign-extended). */
static void lane_to_gpr(struct a64_cg *g, const struct type *v, int rd, int rn, unsigned lane)
{
	int es = es_of(v);
	if (is_sg(v) && es < A64_ES_S)
		EMIT(g, a64_vsmov(0, es, rd, rn, lane));
	else
		EMIT(g, a64_vumov(es, rd, rn, lane));
}

static int is_lane0(struct a64_cg *g, const struct ir_opnd *o);

static void vec_op2(struct a64_cg *g, const struct ir_insn *in, const struct type *v, int op)
{
	int arr = arr_of(v), q = q_of(v), fl = is_fl(v), sg = is_sg(v);
	int ra = a64_v_src(g, &in->a[0], NULL, A64_FSCR0);
	int rb = a64_v_src(g, &in->a[1], NULL, A64_FSCR1);
	int rd = a64_v_dst(g, in, A64_FSCR0);
	uint32_t w = 0;
	switch (op) {
	case SIMD_ADD: w = fl ? a64_vfadd(arr, rd, ra, rb) : a64_vadd(arr, rd, ra, rb); break;
	case SIMD_SUB: w = fl ? a64_vfsub(arr, rd, ra, rb) : a64_vsub(arr, rd, ra, rb); break;
	case SIMD_MUL:
		if (fl && is_lane0(g, &in->a[1]))
			w = a64_vfmul_elem(arr, rd, ra, rb, 0);
		else if (fl && is_lane0(g, &in->a[0]))
			w = a64_vfmul_elem(arr, rd, rb, ra, 0);
		else
			w = fl ? a64_vfmul(arr, rd, ra, rb) : a64_vmul(arr, rd, ra, rb);
		break;
	case SIMD_DIV: w = a64_vfdiv(arr, rd, ra, rb); break;
	case SIMD_AND: w = a64_vand(q, rd, ra, rb); break;
	case SIMD_OR: w = a64_vorr(q, rd, ra, rb); break;
	case SIMD_XOR: w = a64_veor(q, rd, ra, rb); break;
	case SIMD_MIN:
		w = fl ? a64_vfmin(arr, rd, ra, rb) : sg ? a64_vsmin(arr, rd, ra, rb)
			: a64_vumin(arr, rd, ra, rb);
		break;
	case SIMD_MAX:
		w = fl ? a64_vfmax(arr, rd, ra, rb) : sg ? a64_vsmax(arr, rd, ra, rb)
			: a64_vumax(arr, rd, ra, rb);
		break;
	case SIMD_EQ: case SIMD_NE:
		w = fl ? a64_vfcmeq(arr, rd, ra, rb) : a64_vcmeq(arr, rd, ra, rb);
		break;
	case SIMD_GT:
		w = fl ? a64_vfcmgt(arr, rd, ra, rb) : sg ? a64_vcmgt(arr, rd, ra, rb)
			: a64_vcmhi(arr, rd, ra, rb);
		break;
	case SIMD_GE:
		w = fl ? a64_vfcmge(arr, rd, ra, rb) : sg ? a64_vcmge(arr, rd, ra, rb)
			: a64_vcmhs(arr, rd, ra, rb);
		break;
	case SIMD_LT:   /* b > a */
		w = fl ? a64_vfcmgt(arr, rd, rb, ra) : sg ? a64_vcmgt(arr, rd, rb, ra)
			: a64_vcmhi(arr, rd, rb, ra);
		break;
	case SIMD_LE:
		w = fl ? a64_vfcmge(arr, rd, rb, ra) : sg ? a64_vcmge(arr, rd, rb, ra)
			: a64_vcmhs(arr, rd, rb, ra);
		break;
	default:
		break;
	}
	EMIT(g, w);
	if (op == SIMD_NE)
		EMIT(g, a64_vnot(q, rd, rd));
	a64_v_put(g, in, rd);
}

/* Registers that are a float splat every reader of which is a float
 * simd.mul of the same type: the multiply takes the lane, fmul (by
 * element), and the splat is a copy of the scalar's register, its lane 0
 * (docs/simd.md §6). Made once per function. */
static const uint8_t *lane0_of(struct a64_cg *g)
{
	if (g->lane0)
		return g->lane0;
	const struct ir_func *f = g->f;
	uint32_t n = f->nregs + 1;
	uint8_t *l = arena_alloc(g->C->a, n);
	uint32_t *w = arena_alloc(g->C->a, n * sizeof *w);
	memset(l, 0, n);
	memset(w, 0, n * sizeof *w);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst == IR_NONE || in->dst >= f->nregs)
				continue;
			w[in->dst]++;
			const struct type *t = f->regs[in->dst].ty;
			if (in->op == IR_INTRINSIC && in->aux == IRI_SIMD && in->k == SIMD_SPLAT &&
			    in->a[0].kind == IRO_REG && t && t->kind == TY_SIMD && t->a->kind == TY_FLOAT &&
			    !(t->flags & SIMD_MASK))
				l[in->dst] = 1;
		}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			int mul = in->op == IR_INTRINSIC && in->aux == IRI_SIMD && in->k == SIMD_MUL;
			for (uint32_t q = 0; q < in->n; q++) {
				uint32_t r = in->a[q].kind == IRO_REG ? in->a[q].reg : IR_NONE;
				if (r < f->nregs && l[r] && (!mul || in->dst == IR_NONE ||
							     f->regs[in->dst].ty != f->regs[r].ty ||
							     (in->a[0].kind == IRO_REG && in->a[1].kind == IRO_REG &&
							      in->a[0].reg == in->a[1].reg)))
					l[r] = 0;
			}
			if (in->sret != IR_NONE && in->sret < f->nregs)
				l[in->sret] = 0;
		}
	for (uint32_t r = 0; r < f->nregs; r++)
		if (w[r] != 1)
			l[r] = 0;
	g->lane0 = l;
	return l;
}

static int is_lane0(struct a64_cg *g, const struct ir_opnd *o)
{
	return o->kind == IRO_REG && o->reg < g->f->nregs && lane0_of(g)[o->reg];
}

static void gen_splat(struct a64_cg *g, const struct ir_insn *in, const struct type *v)
{
	if (is_fl(v) && in->dst < g->f->nregs && lane0_of(g)[in->dst]) {   /* its lane 0 alone */
		int rs = a64_v_src(g, &in->a[0], v->a, A64_FSCR1);
		int rd = a64_v_dst(g, in, A64_FSCR0);
		if (rd != rs)
			EMIT(g, a64_vorr(1, rd, rs, rs));
		a64_v_put(g, in, rd);
		return;
	}
	int arr = arr_of(v);
	int rd = a64_v_dst(g, in, A64_FSCR0);
	const struct ir_opnd *o = &in->a[0];
	if (!is_fl(v) && o->kind == IRO_IMM) {
		uint64_t bits = (uint64_t)o->imm;
		if (v->a->bits < 64)
			bits &= (UINT64_C(1) << v->a->bits) - 1u;
		if (bits == 0 || v->a->bits == 8) {   /* movi v.16b, #imm */
			EMIT(g, a64_vmovi(q_of(v) ? A64_ARR_16B : A64_ARR_8B, rd, (uint8_t)bits, 0));
			a64_v_put(g, in, rd);
			return;
		}
	}
	if (is_fl(v)) {
		int rs = a64_v_src(g, o, v->a, A64_FSCR1);
		EMIT(g, a64_vdup_lane(arr, rd, rs, 0));
	} else {
		int rs = a64_x_src(g, o, v->a, A64_SCR0);
		EMIT(g, a64_vdup_gpr(arr, rd, rs));
	}
	a64_v_put(g, in, rd);
}

static void gen_shift(struct a64_cg *g, const struct ir_insn *in, const struct type *v, int left)
{
	int arr = arr_of(v);
	int ra = a64_v_src(g, &in->a[0], NULL, A64_FSCR0);
	int rd = a64_v_dst(g, in, A64_FSCR0);
	if (in->a[1].kind == IRO_IMM) {
		unsigned sh = (unsigned)in->a[1].imm;
		if (sh == 0)
			EMIT(g, a64_vorr(1, rd, ra, ra));
		else if (left)
			EMIT(g, a64_vshl_imm(arr, rd, ra, sh));
		else
			EMIT(g, is_sg(v) ? a64_vsshr_imm(arr, rd, ra, sh) : a64_vushr_imm(arr, rd, ra, sh));
	} else {   /* ushl/sshl by the count in every lane, negated for a right shift */
		int rn = a64_x_src(g, &in->a[1], t_uint_bits(32), A64_SCR0);
		int dup_arr = v->a->bits == 64 ? A64_ARR_2D : arr;
		EMIT(g, a64_vdup_gpr(dup_arr, A64_FSCR1, rn));
		if (!left)
			EMIT(g, a64_vneg(dup_arr, A64_FSCR1, A64_FSCR1));
		EMIT(g, is_sg(v) ? a64_vsshl(arr, rd, ra, A64_FSCR1) : a64_vushl(arr, rd, ra, A64_FSCR1));
	}
	a64_v_put(g, in, rd);
}

static void gen_shuffle(struct a64_cg *g, const struct ir_insn *in, const struct type *v)
{
	uint8_t idx[16];
	uint32_t e = v->a->bits / 8, n = v->len;
	memset(idx, 0, sizeof idx);
	for (uint32_t i = 0; i < n; i++)
		for (uint32_t b = 0; b < e; b++)
			idx[i * e + b] = (uint8_t)(in->a[1 + i].imm * e + b);
	uint32_t sym = a64_add_rodata(g->C, idx, 16, 16);
	a64_emit_adrp_add(g->C, g->fn, A64_SCR0, sym, 0);
	EMIT(g, a64_ldr_fp_uimm(A64_FP_Q, A64_FSCR1, A64_SCR0, 0));
	int ra = a64_v_src(g, &in->a[0], NULL, A64_FSCR0);
	int rd = a64_v_dst(g, in, A64_FSCR0);
	EMIT(g, a64_vtbl(q_of(v), rd, ra, 1, A64_FSCR1));
	a64_v_put(g, in, rd);
}

/* Lane 0 of v30 after a reduction into the result register. */
static void reduce_out(struct a64_cg *g, const struct ir_insn *in, const struct type *v, int es)
{
	struct type *rt = ty_of(g, in->dst);
	if (rt && rt->kind == TY_FLOAT) {
		a64_v_put(g, in, A64_FSCR0);
		return;
	}
	int rd = a64_x_dst(g, in, A64_SCR0);
	int sg = rt && rt->kind == TY_INT && (rt->flags & INT_SIGNED);
	if (sg && es < A64_ES_S)
		EMIT(g, a64_vsmov(0, es, rd, A64_FSCR0, 0));
	else
		EMIT(g, a64_vumov(es, rd, A64_FSCR0, 0));
	a64_x_put(g, in, rd);
	(void)v;
}

static void gen_reduce(struct a64_cg *g, const struct ir_insn *in, const struct type *v, int op)
{
	int arr = arr_of(v), fl = is_fl(v), sg = is_sg(v), es = es_of(v);
	int ra = a64_v_src(g, &in->a[0], NULL, A64_FSCR0);
	int pair = arr == A64_ARR_2S || arr == A64_ARR_2D;
	switch (op) {
	case SIMD_REDUCE_ADD:
		if (fl) {
			EMIT(g, a64_vfaddp(arr, A64_FSCR0, ra, ra));
			if (arr == A64_ARR_4S)
				EMIT(g, a64_vfaddp(arr, A64_FSCR0, A64_FSCR0, A64_FSCR0));
		} else {
			EMIT(g, pair ? a64_vaddp(arr, A64_FSCR0, ra, ra) : a64_vaddv(arr, A64_FSCR0, ra));
		}
		break;
	case SIMD_REDUCE_MIN:
		EMIT(g, sg ? a64_vsminv(arr, A64_FSCR0, ra) : a64_vuminv(arr, A64_FSCR0, ra));
		break;
	case SIMD_REDUCE_MAX:
		EMIT(g, sg ? a64_vsmaxv(arr, A64_FSCR0, ra) : a64_vumaxv(arr, A64_FSCR0, ra));
		break;
	case SIMD_SUM:   /* the widened sum: uaddlv/saddlv, or addp for .2d */
		if (arr == A64_ARR_2D) {
			EMIT(g, a64_vaddp(arr, A64_FSCR0, ra, ra));
		} else {
			EMIT(g, sg ? a64_vsaddlv(arr, A64_FSCR0, ra) : a64_vuaddlv(arr, A64_FSCR0, ra));
			es++;
		}
		if (sg && es < A64_ES_D) {   /* sign-extend the h or s sum to 64 bits */
			int rd = a64_x_dst(g, in, A64_SCR0);
			EMIT(g, a64_vsmov(1, es, rd, A64_FSCR0, 0));
			a64_x_put(g, in, rd);
			return;
		}
		break;
	default:
		break;
	}
	reduce_out(g, in, v, es);
}

/* any, all, count of a mask. */
static void gen_mask_reduce(struct a64_cg *g, const struct ir_insn *in, const struct type *v,
			    int op)
{
	int q = q_of(v), arr = arr_of(v);
	int ra = a64_v_src(g, &in->a[0], NULL, A64_FSCR0);
	int rd = a64_x_dst(g, in, A64_SCR0);
	if (op == SIMD_COUNT) {
		EMIT(g, a64_vushr_imm(arr, A64_FSCR0, ra, v->a->bits - 1u));
		int pair = arr == A64_ARR_2S || arr == A64_ARR_2D;
		EMIT(g, pair ? a64_vaddp(arr, A64_FSCR0, A64_FSCR0, A64_FSCR0)
		     : a64_vaddv(arr, A64_FSCR0, A64_FSCR0));
		EMIT(g, a64_vumov(es_of(v) == A64_ES_D ? A64_ES_D : es_of(v), rd, A64_FSCR0, 0));
	} else {   /* the bytes' largest (any) or smallest (all): 0xff or 0 */
		int barr = q ? A64_ARR_16B : A64_ARR_8B;
		EMIT(g, op == SIMD_ANY ? a64_vumaxv(barr, A64_FSCR0, ra) : a64_vuminv(barr, A64_FSCR0, ra));
		EMIT(g, a64_vumov(A64_ES_B, rd, A64_FSCR0, 0));
		EMIT(g, a64_lsr_imm(0, rd, rd, 7));
	}
	a64_x_put(g, in, rd);
}

/* The next instruction, when it is the same simd.load or simd.store
 * (op) of the next q register's bytes from the same base: one ldp or stp
 * does both (docs/simd.md §6). */
static const struct ir_insn *pair_of(struct a64_cg *g, const struct ir_insn *in, int op)
{
	const struct ir_block *bl = &g->f->blocks[g->cur_block];
	uint32_t i = g->pos - g->ra.pos[g->cur_block];
	if (i + 1 >= bl->n || &bl->ins[i] != in)
		return NULL;
	const struct ir_insn *nx = &bl->ins[i + 1];
	if (nx->op != IR_INTRINSIC || nx->aux != IRI_SIMD || (int)nx->k != op ||
	    nx->a[0].kind != IRO_REG || in->a[0].kind != IRO_REG || nx->a[0].reg != in->a[0].reg ||
	    nx->a[1].imm != in->a[1].imm + 16 || in->a[1].imm % 16 || in->a[1].imm > 1008)
		return NULL;
	struct type *a = op == SIMD_LOAD ? ty_of(g, in->dst) : ty_of(g, in->a[2].reg);
	struct type *b = op == SIMD_LOAD ? ty_of(g, nx->dst) : ty_of(g, nx->a[2].reg);
	if (!a || !b || a->len * (a->a->bits / 8) != 16 || b->len * (b->a->bits / 8) != 16)
		return NULL;
	if (op == SIMD_LOAD && (in->dst == nx->dst || in->dst == in->a[0].reg))
		return NULL;
	return nx;
}

/* The base of a part's access: when it is a cast of a register (the
 * stage vectorize's pointer, docs/simd.md §12.2) earlier in the block, that
 * register, when nothing writes it between and it is read again later in
 * the block (live, so its allocation holds it here): the cast's move is
 * not needed. Else the operand. */
static struct ir_opnd part_base(struct a64_cg *g, const struct ir_insn *in)
{
	struct ir_opnd o = in->a[0];
	const struct ir_block *bl = &g->f->blocks[g->cur_block];
	uint32_t i = g->pos - g->ra.pos[g->cur_block];
	if (o.kind != IRO_REG || i >= bl->n || &bl->ins[i] != in)
		return o;
	uint32_t at = i, r = o.reg;
	for (int depth = 0; depth < 4; depth++) {   /* a chain of casts, back to its source */
		uint32_t j = at;
		while (j-- > 0 && bl->ins[j].dst != r)
			;
		if (j == UINT32_MAX || bl->ins[j].op != IR_CAST || bl->ins[j].a[0].kind != IRO_REG)
			break;
		uint32_t src = bl->ins[j].a[0].reg;
		const struct type *st = ty_of(g, src);
		if (!st || (st->kind != TY_REF && !(st->kind == TY_INT && st->bits == 64)))
			break;
		int written = 0;
		for (uint32_t k = j + 1; k < i && !written; k++)
			written = bl->ins[k].dst == src;
		if (written)
			break;
		for (uint32_t k = i + 1; k < bl->n; k++) {
			const struct ir_insn *u = &bl->ins[k];
			for (uint32_t q = 0; q < u->n; q++)
				if (u->a[q].kind == IRO_REG && u->a[q].reg == src)
					return (struct ir_opnd){IRO_REG, src, 0};
			if (u->dst == src)
				break;
		}
		at = j;
		r = src;
	}
	return o;
}

/* For a pair at offset 0 from base (a register: part_base's), the linear
 * position of the later `base = add base, 32` in the block when no
 * instruction between (but the pair's second half) reads or writes base and
 * there is room to remember it: the pair post-indexes base, `ldp q, q,
 * [x], #32`, and that add is not selected (g->skip_at). Else UINT32_MAX. */
static uint32_t post_add(struct a64_cg *g, const struct ir_insn *in, struct ir_opnd base)
{
	const struct ir_block *bl = &g->f->blocks[g->cur_block];
	uint32_t i = g->pos - g->ra.pos[g->cur_block];
	if (base.kind != IRO_REG || g->nskip == A64_MAX_SKIP || i + 2 >= bl->n || &bl->ins[i] != in)
		return UINT32_MAX;
	for (uint32_t k = i + 2; k < bl->n; k++) {
		const struct ir_insn *u = &bl->ins[k];
		if (u->op == IR_ADD && u->dst == base.reg && u->n == 2 && u->a[0].kind == IRO_REG &&
		    u->a[0].reg == base.reg && u->a[1].kind == IRO_IMM && u->a[1].imm == 32)
			return g->ra.pos[g->cur_block] + k;
		if (u->dst == base.reg || u->sret == base.reg || (ir_op_flags(u->op) & IR_TERM))
			return UINT32_MAX;
		for (uint32_t q = 0; q < u->n; q++)
			if (u->a[q].kind == IRO_REG && u->a[q].reg == base.reg)
				return UINT32_MAX;
	}
	return UINT32_MAX;
}

/* simd.load and simd.store (§5.2): ldr/str q (d) at the offset, two
 * after each other one ldp or stp. */
static void gen_part_mem(struct a64_cg *g, const struct ir_insn *in, int op)
{
	struct type *pt = op == SIMD_LOAD ? ty_of(g, in->dst) : ty_of(g, in->a[2].reg);
	int sz = pt->len * (pt->a->bits / 8) == 16 ? A64_FP_Q : A64_FP_D;
	uint32_t off = (uint32_t)in->a[1].imm, scale = sz == A64_FP_Q ? 16u : 8u;
	struct ir_opnd base = part_base(g, in);
	int rb = a64_x_src(g, &base, NULL, A64_SCR1);
	const struct ir_insn *nx = pair_of(g, in, op);
	uint32_t at = nx && off == 0 && rb != A64_SCR1 ? post_add(g, in, base) : UINT32_MAX;
	int post = at != UINT32_MAX;
	if (nx) {
		if (op == SIMD_LOAD) {
			int r1 = a64_v_dst(g, in, A64_FSCR0), r2 = a64_v_dst(g, nx, A64_FSCR1);
			if (r1 != r2) {
				EMIT(g, post ? a64_ldp_fp_post(A64_FP_Q, r1, r2, rb, 32)
				     : a64_ldp_fp(A64_FP_Q, r1, r2, rb, (int32_t)off));
				a64_v_put(g, in, r1);
				a64_v_put(g, nx, r2);
				g->skip_next = 1;
				if (post)
					g->skip_at[g->nskip++] = at;
				return;
			}
		} else {
			int r1 = a64_v_src(g, &in->a[2], NULL, A64_FSCR0);
			int r2 = a64_v_src(g, &nx->a[2], NULL, A64_FSCR1);
			EMIT(g, post ? a64_stp_fp_post(A64_FP_Q, r1, r2, rb, 32)
			     : a64_stp_fp(A64_FP_Q, r1, r2, rb, (int32_t)off));
			g->skip_next = 1;
			if (post)
				g->skip_at[g->nskip++] = at;
			return;
		}
	}
	if (off % scale || off / scale >= 4096u) {
		a64_emit_add_imm(g->C, g->fn, A64_SCR1, rb, (int64_t)off, A64_SCR0);
		rb = A64_SCR1;
		off = 0;
	}
	if (op == SIMD_LOAD) {
		int rd = a64_v_dst(g, in, A64_FSCR0);
		EMIT(g, a64_ldr_fp_uimm(sz, rd, rb, off));
		a64_v_put(g, in, rd);
	} else {
		int rv = a64_v_src(g, &in->a[2], NULL, A64_FSCR0);
		EMIT(g, a64_str_fp_uimm(sz, rv, rb, off));
	}
}

/* simd.convert (§4.2, §5.4): uxtl/sxtl of a d register or of a q
 * register's half (the "2" form), xtn, or xtn and xtn2 of two. */
static void gen_convert(struct a64_cg *g, const struct ir_insn *in, const struct type *a)
{
	const struct type *d = ty_of(g, in->dst);
	int ra = a64_v_src(g, &in->a[0], NULL, A64_FSCR1);
	int rd = a64_v_dst(g, in, A64_FSCR0);
	int sz = es_of(a);
	if (d->a->bits == a->a->bits) {   /* another sign: the same bits */
		if (rd != ra)
			EMIT(g, a64_vorr(1, rd, ra, ra));
	} else if (d->a->bits > a->a->bits) {
		int hi = in->n >= 2 && in->a[1].imm != 0;
		unsigned sh = in->n == 3 ? (unsigned)in->a[2].imm : 0;
		EMIT(g, a64_vxtl(!is_sg(a), (sz << 1) | hi, rd, ra, sh));
	} else if (in->n == 1 || in->a[1].kind == IRO_IMM) {   /* one: xtn, or shrn #sh */
		unsigned sh = in->n == 2 ? (unsigned)in->a[1].imm : 0;
		EMIT(g, sh ? a64_vshrn(arr_of(d), rd, ra, sh) : a64_vxtn(arr_of(d), rd, ra));
	} else if (in->n == 2) {   /* two: uzp1 of the halves */
		int rb = a64_v_src(g, &in->a[1], NULL, A64_FSCR2);
		EMIT(g, a64_vuzp1(arr_of(d), rd, ra, rb));
	} else {   /* two shifted right: shrn, shrn2 */
		int rb = a64_v_src(g, &in->a[1], NULL, A64_FSCR2);
		unsigned sh = (unsigned)in->a[2].imm;
		int t = rd == rb ? A64_FSCR0 : rd;
		EMIT(g, a64_vshrn(es_of(d) << 1, t, ra, sh));
		EMIT(g, a64_vshrn((es_of(d) << 1) | 1, t, rb, sh));
		if (t != rd)
			EMIT(g, a64_vorr(1, rd, t, t));
	}
	a64_v_put(g, in, rd);
}

void a64_gen_simd(struct a64_cg *g, const struct ir_insn *in)
{
	int op = (int)in->k;
	if (op == SIMD_LOAD || op == SIMD_STORE) {
		gen_part_mem(g, in, op);
		return;
	}
	struct type *v = (op == SIMD_SPLAT || op == SIMD_GATHER) ? ty_of(g, in->dst)
		: ty_of(g, in->a[0].reg);
	if (!v || v->kind != TY_SIMD) {
		unsupported(g, in, v);
		return;
	}
	int arr = arr_of(v), q = q_of(v);
	switch (op) {
	case SIMD_SPLAT:
		gen_splat(g, in, v);
		return;
	case SIMD_ADD: case SIMD_SUB: case SIMD_MUL: case SIMD_DIV: case SIMD_AND: case SIMD_OR:
	case SIMD_XOR: case SIMD_MIN: case SIMD_MAX: case SIMD_EQ: case SIMD_NE: case SIMD_LT:
	case SIMD_LE: case SIMD_GT: case SIMD_GE:
		vec_op2(g, in, v, op);
		return;
	case SIMD_NEG: case SIMD_NOT: case SIMD_BITS: {
		int ra = a64_v_src(g, &in->a[0], NULL, A64_FSCR0);
		int rd = a64_v_dst(g, in, A64_FSCR0);
		if (op == SIMD_NOT)
			EMIT(g, a64_vnot(q, rd, ra));
		else if (op == SIMD_NEG)
			EMIT(g, is_fl(v) ? a64_vfneg(arr, rd, ra) : a64_vneg(arr, rd, ra));
		else if (rd != ra)
			EMIT(g, a64_vorr(1, rd, ra, ra));
		a64_v_put(g, in, rd);
		return;
	}
	case SIMD_SHL: case SIMD_SHR:
		gen_shift(g, in, v, op == SIMD_SHL);
		return;
	case SIMD_SELECT: {   /* bsl: rd = (m & a) | (~m & b), the mask copied to rd */
		int ra = a64_v_src(g, &in->a[1], NULL, A64_FSCR1);
		int rb = a64_v_src(g, &in->a[2], NULL, A64_FSCR2);
		int rd = a64_v_dst(g, in, A64_FSCR0);
		if (rd == ra || rd == rb)
			rd = A64_FSCR0;
		int rm = a64_v_src(g, &in->a[0], NULL, rd);
		if (rm != rd)
			EMIT(g, a64_vorr(1, rd, rm, rm));
		EMIT(g, a64_vbsl(q, rd, ra, rb));
		a64_v_put(g, in, rd);
		return;
	}
	case SIMD_LANE: {
		unsigned lane = (unsigned)in->a[1].imm;
		int ra = a64_v_src(g, &in->a[0], NULL, A64_FSCR0);
		if (is_fl(v)) {
			int rd = a64_v_dst(g, in, A64_FSCR0);
			EMIT(g, a64_vdup_lane(v->a->bits == 64 ? A64_ARR_2D : A64_ARR_4S, rd, ra, lane));
			a64_v_put(g, in, rd);
		} else {
			int rd = a64_x_dst(g, in, A64_SCR0);
			lane_to_gpr(g, v, rd, ra, lane);
			a64_x_put(g, in, rd);
		}
		return;
	}
	case SIMD_WITH_LANE: {
		unsigned lane = (unsigned)in->a[1].imm;
		int ra = a64_v_src(g, &in->a[0], NULL, A64_FSCR0);
		if (ra != A64_FSCR0)
			EMIT(g, a64_vorr(1, A64_FSCR0, ra, ra));
		if (is_fl(v)) {
			int rx = a64_v_src(g, &in->a[2], v->a, A64_FSCR1);
			EMIT(g, a64_vins_lane(es_of(v), A64_FSCR0, lane, rx, 0));
		} else {
			int rx = a64_x_src(g, &in->a[2], v->a, A64_SCR0);
			EMIT(g, a64_vins_gpr(es_of(v), A64_FSCR0, lane, rx));
		}
		a64_v_put(g, in, A64_FSCR0);
		return;
	}
	case SIMD_SHUFFLE:
		gen_shuffle(g, in, v);
		return;
	case SIMD_CONVERT:
		gen_convert(g, in, v);
		return;
	case SIMD_ADDW: {   /* uaddw/saddw, or the "2" form of a q register's high half */
		const struct type *x = ty_of(g, in->a[1].reg);
		int hi = in->n == 3 && in->a[2].imm != 0;
		int ra = a64_v_src(g, &in->a[0], NULL, A64_FSCR0);
		int rx = a64_v_src(g, &in->a[1], NULL, A64_FSCR1);
		int rd = a64_v_dst(g, in, A64_FSCR0);
		EMIT(g, a64_vaddw(!is_sg(x), (es_of(x) << 1) | hi, rd, ra, rx));
		a64_v_put(g, in, rd);
		return;
	}
	case SIMD_REDUCE_ADD: case SIMD_REDUCE_MIN: case SIMD_REDUCE_MAX: case SIMD_SUM:
		gen_reduce(g, in, v, op);
		return;
	case SIMD_ANY: case SIMD_ALL: case SIMD_COUNT:
		gen_mask_reduce(g, in, v, op);
		return;
	case SIMD_DOT_ADD: {   /* udot (dotprod) into the result, the accumulator copied there */
		int ra = a64_v_src(g, &in->a[1], NULL, A64_FSCR1);
		int rb = a64_v_src(g, &in->a[2], NULL, A64_FSCR2);
		int rd = a64_v_dst(g, in, A64_FSCR0);
		if (rd == ra || rd == rb)
			rd = A64_FSCR0;
		int racc = a64_v_src(g, &in->a[0], NULL, rd);
		if (racc != rd)
			EMIT(g, a64_vorr(1, rd, racc, racc));
		EMIT(g, a64_vudot(q, rd, ra, rb));
		a64_v_put(g, in, rd);
		return;
	}
	default:
		unsupported(g, in, v);
		return;
	}
}
