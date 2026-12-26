/* SSE2, SSE4.2 and AVX2 selection for the x86-64 backend: intrinsic
 * simd.OP on native vectors (docs/simd.md §7). The stage simd left only
 * the shapes and operations simd_has() claims for the function's set; a
 * 16-byte vector is an XMM register and takes the legacy SSE encodings, a
 * 32-byte one (AVX2 bodies) a YMM register and VEX. An operand on the
 * stack is read as a memory operand where the instruction takes one;
 * xmm14 and xmm15 are the scratch registers. */

#include "x64_impl.h"
#include "diag.h"
#include "simd.h"

#include <string.h>

#define BCAST_MARK 0x80000000u   /* fold_blk: a splat's element, its index below */

static struct type *ty_of(const struct x64_cg *g, uint32_t r)
{
	return r < g->f->nregs ? g->f->regs[r].ty : NULL;
}

static void raw(struct x64_cg *g, const uint8_t *b, size_t n)
{
	x64_em_raw(g->C, b, n);
}

static int is_fl(const struct type *v)
{
	return v->a->kind == TY_FLOAT;
}

static int wide(const struct type *v)
{
	return v->len * (v->a->bits / 8) == 32;
}

static uint32_t simd_feats(const struct x64_cg *g)
{
	const struct program *p = g->C->ir ? g->C->ir->p : NULL;
	uint32_t f = (p ? simd_baseline(p) : 0) | g->f->feats;
	if (f & (1u << SIMD_F_AVX2))
		f |= 1u << SIMD_F_SSE42;
	return f;
}

static uint8_t alloc_vreg(struct x64_cg *g, struct ir_opnd o)
{
	return o.kind == IRO_REG ? x64_v_dst(g, o.reg, X64_NO_REG) : X64_NO_REG;
}

static void unsupported(struct x64_cg *g, const struct ir_insn *in, const struct type *v)
{
	char buf[64];
	error_at(in->sp, "simd.%s of %s is not supported by the x86-64 backend", in->name,
		 type_str(v, buf, sizeof buf));
}

static int folded_mem(struct x64_cg *g, const struct ir_insn *in, uint32_t *reg, struct x64_mem *m);

/* d = a op b with the SSE op (destructive) or the AVX op (three operands). */
static void bin(struct x64_cg *g, const struct ir_insn *in, const struct type *v, int sse, int avx,
		int comm, int swap)
{
	struct ir_opnd a = in->a[swap ? 1 : 0], b = in->a[swap ? 0 : 1];
	uint8_t buf[16];
	uint32_t lreg;
	struct x64_mem lm;
	if (folded_mem(g, in, &lreg, &lm)) {   /* one operand from memory (VEX: any alignment) */
		struct ir_opnd o = a.kind == IRO_REG && a.reg == lreg ? b : a;
		uint8_t ra = x64_v_src(g, o, X64_FSCR0);
		uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
		if (wide(v)) {
			raw(g, buf, x64_avx_rm(buf, (enum x64_avx_op)avx, 1, rd, ra, lm));
		} else {   /* the SSE form, made VEX at encoding (x64_vex_of) */
			x64_xmov_rr(g->C, 2, rd, ra);
			struct x64_mi *mi = x64_emit(g->C, XM_SSE_RM);
			mi->aux = (uint8_t)sse;
			mi->rd = rd;
			mi->mem = lm;
		}
		x64_v_put(g, in->dst, rd);
		(void)comm;
		return;
	}
	if (wide(v)) {
		uint8_t ra = x64_v_src(g, a, X64_FSCR0), rb = x64_v_src(g, b, X64_FSCR1);
		uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
		raw(g, buf, x64_avx_rr(buf, (enum x64_avx_op)avx, 1, rd, ra, rb));
		x64_v_put(g, in->dst, rd);
		return;
	}
	uint8_t rb = x64_v_src(g, b, X64_FSCR1);
	uint8_t ra = x64_v_src(g, a, X64_FSCR0);
	uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
	if (rd == rb && rd != ra) {
		if (comm) {
			x64_em_sse_rr(g->C, (enum x64_sse_op)sse, rd, ra);
			x64_v_put(g, in->dst, rd);
			return;
		}
		x64_xmov_rr(g->C, 2, X64_FSCR1, rb);
		rb = X64_FSCR1;
	}
	x64_xmov_rr(g->C, 2, rd, ra);
	x64_em_sse_rr(g->C, (enum x64_sse_op)sse, rd, rb);
	x64_v_put(g, in->dst, rd);
}

/* All ones in r. */
static void ones(struct x64_cg *g, const struct type *v, uint8_t r)
{
	uint8_t buf[16];
	if (wide(v))
		raw(g, buf, x64_avx_rr(buf, X64_AVX_VPCMPEQD, 1, r, r, r));
	else
		x64_em_sse_rr(g->C, X64_SSE_PCMPEQD, r, r);
}

static void zero(struct x64_cg *g, const struct type *v, uint8_t r)
{
	uint8_t buf[16];
	if (wide(v))
		raw(g, buf, x64_avx_rr(buf, X64_AVX_VPXOR, 1, r, r, r));
	else
		x64_em_sse_rr(g->C, X64_SSE_PXOR, r, r);
}

/* r ^= all ones (r is the result register). */
static void invert(struct x64_cg *g, const struct type *v, uint8_t r)
{
	uint8_t t = r == X64_FSCR1 ? X64_FSCR0 : X64_FSCR1;
	uint8_t buf[16];
	ones(g, v, t);
	if (wide(v))
		raw(g, buf, x64_avx_rr(buf, X64_AVX_VPXOR, 1, r, r, t));
	else
		x64_em_sse_rr(g->C, X64_SSE_PXOR, r, t);
}

static int sse_of(int op, const struct type *v)
{
	int fl = is_fl(v), b = v->a->bits, sg = !fl && (v->a->flags & INT_SIGNED);
	switch (op) {
	case SIMD_ADD:
		return fl ? (b == 32 ? X64_SSE_ADDPS : X64_SSE_ADDPD) : b == 8 ? X64_SSE_PADDB
			: b == 16 ? X64_SSE_PADDW : b == 32 ? X64_SSE_PADDD : X64_SSE_PADDQ;
	case SIMD_SUB:
		return fl ? (b == 32 ? X64_SSE_SUBPS : X64_SSE_SUBPD) : b == 8 ? X64_SSE_PSUBB
			: b == 16 ? X64_SSE_PSUBW : b == 32 ? X64_SSE_PSUBD : X64_SSE_PSUBQ;
	case SIMD_MUL:
		return fl ? (b == 32 ? X64_SSE_MULPS : X64_SSE_MULPD) : b == 16 ? X64_SSE_PMULLW
			: X64_SSE_PMULLD;
	case SIMD_DIV:
		return b == 32 ? X64_SSE_DIVPS : X64_SSE_DIVPD;
	case SIMD_AND: return X64_SSE_PAND;
	case SIMD_OR: return X64_SSE_POR;
	case SIMD_XOR: return X64_SSE_PXOR;
	case SIMD_MIN:
		return fl ? (b == 32 ? X64_SSE_MINPS : X64_SSE_MINPD) : b == 8 ? (sg ? X64_SSE_PMINSB : X64_SSE_PMINUB)
			: b == 16 ? (sg ? X64_SSE_PMINSW : X64_SSE_PMINUW) : sg ? X64_SSE_PMINSD : X64_SSE_PMINUD;
	case SIMD_MAX:
		return fl ? (b == 32 ? X64_SSE_MAXPS : X64_SSE_MAXPD) : b == 8 ? (sg ? X64_SSE_PMAXSB : X64_SSE_PMAXUB)
			: b == 16 ? (sg ? X64_SSE_PMAXSW : X64_SSE_PMAXUW) : sg ? X64_SSE_PMAXSD : X64_SSE_PMAXUD;
	case SIMD_EQ: case SIMD_NE:
		return b == 8 ? X64_SSE_PCMPEQB : b == 16 ? X64_SSE_PCMPEQW : b == 32 ? X64_SSE_PCMPEQD
			: X64_SSE_PCMPEQQ;
	default:   /* gt */
		return b == 8 ? X64_SSE_PCMPGTB : b == 16 ? X64_SSE_PCMPGTW : b == 32 ? X64_SSE_PCMPGTD
			: X64_SSE_PCMPGTQ;
	}
}

static int avx_of(int op, const struct type *v)
{
	int fl = is_fl(v), b = v->a->bits, sg = !fl && (v->a->flags & INT_SIGNED);
	switch (op) {
	case SIMD_ADD:
		return fl ? (b == 32 ? X64_AVX_VADDPS : X64_AVX_VADDPD) : b == 8 ? X64_AVX_VPADDB
			: b == 16 ? X64_AVX_VPADDW : b == 32 ? X64_AVX_VPADDD : X64_AVX_VPADDQ;
	case SIMD_SUB:
		return fl ? (b == 32 ? X64_AVX_VSUBPS : X64_AVX_VSUBPD) : b == 8 ? X64_AVX_VPSUBB
			: b == 16 ? X64_AVX_VPSUBW : b == 32 ? X64_AVX_VPSUBD : X64_AVX_VPSUBQ;
	case SIMD_MUL:
		return fl ? (b == 32 ? X64_AVX_VMULPS : X64_AVX_VMULPD) : b == 16 ? X64_AVX_VPMULLW
			: X64_AVX_VPMULLD;
	case SIMD_DIV:
		return b == 32 ? X64_AVX_VDIVPS : X64_AVX_VDIVPD;
	case SIMD_AND: return X64_AVX_VPAND;
	case SIMD_OR: return X64_AVX_VPOR;
	case SIMD_XOR: return X64_AVX_VPXOR;
	case SIMD_MIN:
		return fl ? (b == 32 ? X64_AVX_VMINPS : X64_AVX_VMINPD) : b == 8 ? (sg ? X64_AVX_VPMINSB : X64_AVX_VPMINUB)
			: b == 16 ? (sg ? X64_AVX_VPMINSW : X64_AVX_VPMINUW) : sg ? X64_AVX_VPMINSD : X64_AVX_VPMINUD;
	case SIMD_MAX:
		return fl ? (b == 32 ? X64_AVX_VMAXPS : X64_AVX_VMAXPD) : b == 8 ? (sg ? X64_AVX_VPMAXSB : X64_AVX_VPMAXUB)
			: b == 16 ? (sg ? X64_AVX_VPMAXSW : X64_AVX_VPMAXUW) : sg ? X64_AVX_VPMAXSD : X64_AVX_VPMAXUD;
	case SIMD_EQ: case SIMD_NE:
		return b == 8 ? X64_AVX_VPCMPEQB : b == 16 ? X64_AVX_VPCMPEQW : b == 32 ? X64_AVX_VPCMPEQD
			: X64_AVX_VPCMPEQQ;
	default:
		return b == 8 ? X64_AVX_VPCMPGTB : b == 16 ? X64_AVX_VPCMPGTW : b == 32 ? X64_AVX_VPCMPGTD
			: X64_AVX_VPCMPGTQ;
	}
}

static void gen_splat(struct x64_cg *g, const struct ir_insn *in, const struct type *v)
{
	uint8_t buf[16];
	int b = v->a->bits, w = wide(v);
	uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
	if (!is_fl(v) && in->a[0].kind == IRO_IMM && in->a[0].imm == 0) {
		zero(g, v, rd);
		x64_v_put(g, in->dst, rd);
		return;
	}
	const struct ir_block *cb = &g->f->blocks[g->cur_block];
	if (is_fl(v) && g->fold_blk && in >= cb->ins && in < cb->ins + cb->n &&
	    (g->fold_blk[g->cur_block][in - cb->ins] & BCAST_MARK)) {   /* from the element */
		const struct ir_insn *el = &cb->ins[g->fold_blk[g->cur_block][in - cb->ins] & ~BCAST_MARK];
		uint8_t rp = x64_x_src(g, el->a[0], X64_SZ64, X64_SCR0);
		uint8_t ri = x64_x_src(g, el->a[1], X64_SZ64, X64_SCR3);
		raw(g, buf, x64_avx_rm(buf, b == 32 ? X64_AVX_VBROADCASTSS : X64_AVX_VBROADCASTSD, w, rd, 0,
				       x64_mem_sib(rp, ri, (uint8_t)(b / 8), 0)));
		x64_v_put(g, in->dst, rd);
		return;
	}
	if (is_fl(v)) {   /* the float in an XMM, broadcast */
		struct x64_mi *mv;
		if (in->a[0].kind == IRO_IMM) {
			x64_em_mov_ri(g->C, b == 64 ? X64_SZ64 : X64_SZ32, X64_SCR0, in->a[0].imm);
			mv = x64_emit(g->C, XM_MOVD_XR);
			mv->sz = b == 64 ? X64_SZ64 : X64_SZ32;
			mv->rd = rd;
			mv->rs = X64_SCR0;
		} else {
			uint8_t rs = x64_v_src(g, in->a[0], X64_FSCR1);
			x64_xmov_rr(g->C, 2, rd, rs);
		}
		if (w)
			raw(g, buf, x64_avx_rr(buf, b == 32 ? X64_AVX_VBROADCASTSS : X64_AVX_VBROADCASTSD, 1,
					      rd, 0, rd));
		else if (b == 32)
			raw(g, buf, x64_pshufd(buf, rd, rd, 0));
		else
			x64_em_sse_rr(g->C, X64_SSE_PUNPCKLQDQ, rd, rd);
		x64_v_put(g, in->dst, rd);
		return;
	}
	uint8_t sz = b == 64 ? X64_SZ64 : X64_SZ32;
	uint8_t rs = x64_x_src(g, in->a[0], sz, X64_SCR0);
	struct x64_mi *mv = x64_emit(g->C, XM_MOVD_XR);
	mv->sz = sz;
	mv->rd = rd;
	mv->rs = rs;
	if (w) {
		int op = b == 8 ? X64_AVX_VPBROADCASTB : b == 16 ? X64_AVX_VPBROADCASTW
			: b == 32 ? X64_AVX_VPBROADCASTD : X64_AVX_VPBROADCASTQ;
		raw(g, buf, x64_avx_rr(buf, (enum x64_avx_op)op, 1, rd, 0, rd));
	} else {
		if (b == 8)
			x64_em_sse_rr(g->C, X64_SSE_PUNPCKLBW, rd, rd);
		if (b <= 16)
			x64_em_sse_rr(g->C, X64_SSE_PUNPCKLWD, rd, rd);
		if (b <= 32)
			raw(g, buf, x64_pshufd(buf, rd, rd, 0));
		else
			x64_em_sse_rr(g->C, X64_SSE_PUNPCKLQDQ, rd, rd);
	}
	x64_v_put(g, in->dst, rd);
}

/* Comparisons: integers by pcmpeq/pcmpgt (lt and le swap, ne, le and ge
 * invert), floats by (v)cmpps / (v)cmppd. */
static void gen_cmp(struct x64_cg *g, const struct ir_insn *in, const struct type *v, int op)
{
	uint8_t buf[16];
	if (is_fl(v)) {   /* cmpps/pd: eq 0, lt 1, le 2, neq 4 */
		int imm = op == SIMD_EQ ? 0 : op == SIMD_NE ? 4 : (op == SIMD_LT || op == SIMD_GT) ? 1 : 2;
		int swap = op == SIMD_GT || op == SIMD_GE;
		int f64 = v->a->bits == 64;
		if (wide(v)) {
			uint8_t ra = x64_v_src(g, in->a[swap ? 1 : 0], X64_FSCR0);
			uint8_t rb = x64_v_src(g, in->a[swap ? 0 : 1], X64_FSCR1);
			uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
			raw(g, buf, x64_vcmpfp(buf, f64, 1, rd, ra, rb, (uint8_t)imm));
			x64_v_put(g, in->dst, rd);
			return;
		}
		uint8_t rb = x64_v_src(g, in->a[swap ? 0 : 1], X64_FSCR1);
		uint8_t ra = x64_v_src(g, in->a[swap ? 1 : 0], X64_FSCR0);
		if (ra != X64_FSCR0)
			x64_xmov_rr(g->C, 2, X64_FSCR0, ra);
		raw(g, buf, f64 ? x64_cmppd(buf, X64_FSCR0, rb, (uint8_t)imm)
			: x64_cmpps(buf, X64_FSCR0, rb, (uint8_t)imm));
		x64_v_put(g, in->dst, X64_FSCR0);
		return;
	}
	int eq = op == SIMD_EQ || op == SIMD_NE;
	int swap = op == SIMD_LT || op == SIMD_GE;    /* lt: b > a; ge: !(b > a) */
	int inv = op == SIMD_NE || op == SIMD_LE || op == SIMD_GE;
	bin(g, in, v, sse_of(eq ? SIMD_EQ : SIMD_GT, v), avx_of(eq ? SIMD_EQ : SIMD_GT, v), eq, swap);
	if (inv) {
		uint8_t rd = x64_v_src(g, (struct ir_opnd){IRO_REG, in->dst, 0}, X64_FSCR0);
		invert(g, v, rd);
		x64_v_put(g, in->dst, rd);
	}
}

/* select: vpblendvb/vblendvps on AVX2, pblendvb/blendvps on SSE4.1 when xmm0
 * is free/mask, else b ^ ((a ^ b) & m) in xmm14. */
static void gen_select(struct x64_cg *g, const struct ir_insn *in, const struct type *v)
{
	uint8_t buf[16];
	int w = wide(v);
	uint32_t feats = simd_feats(g);
	int fl32 = is_fl(v) && v->a->bits == 32;
	uint8_t r_m = alloc_vreg(g, in->a[0]);
	uint8_t r_a = alloc_vreg(g, in->a[1]);
	uint8_t r_b = alloc_vreg(g, in->a[2]);
	uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
	if ((feats & (1u << SIMD_F_AVX2)) && (r_m != X64_NO_REG || r_a != X64_NO_REG || r_b != X64_NO_REG)) {
		uint8_t rm, ra, rb;
		if (r_m != X64_NO_REG) {
			rm = r_m;
			rb = x64_v_src(g, in->a[2], X64_FSCR0);
			ra = x64_v_src(g, in->a[1], X64_FSCR1);
		} else if (r_a != X64_NO_REG) {
			ra = r_a;
			rb = x64_v_src(g, in->a[2], X64_FSCR0);
			rm = x64_v_src(g, in->a[0], X64_FSCR1);
		} else {
			rb = r_b;
			ra = x64_v_src(g, in->a[1], X64_FSCR0);
			rm = x64_v_src(g, in->a[0], X64_FSCR1);
		}
		raw(g, buf, fl32 ? x64_vblendvps(buf, w, rd, rb, ra, rm)
			: x64_vpblendvb(buf, w, rd, rb, ra, rm));
		x64_v_put(g, in->dst, rd);
		return;
	}
	if (!w && (feats & (1u << SIMD_F_SSE42)) && (r_m == X64_XMM0 || rd == X64_XMM0)) {
		uint8_t rb = x64_v_src(g, in->a[2], X64_FSCR0);
		uint8_t ra = x64_v_src(g, in->a[1], X64_FSCR1);
		if (r_m != X64_XMM0) {   /* rd == XMM0: load mask into xmm0 after reading ra/rb */
			if (rb == X64_XMM0) {
				x64_xmov_rr(g->C, 2, X64_FSCR0, rb);
				rb = X64_FSCR0;
			}
			if (ra == X64_XMM0) {
				x64_xmov_rr(g->C, 2, X64_FSCR1, ra);
				ra = X64_FSCR1;
			}
			uint8_t rm = x64_v_src(g, in->a[0], X64_XMM0);
			if (rm != X64_XMM0)
				x64_xmov_rr(g->C, 2, X64_XMM0, rm);
			if (rb != X64_FSCR0)
				x64_xmov_rr(g->C, 2, X64_FSCR0, rb);
			x64_em_sse_rr(g->C, fl32 ? X64_SSE_BLENDVPS : X64_SSE_PBLENDVB, X64_FSCR0, ra);
			x64_v_put(g, in->dst, X64_FSCR0);
			return;
		}
		/* r_m == XMM0: mask is already in xmm0 */
		if (rd == ra && rd != rb) {
			x64_xmov_rr(g->C, 2, X64_FSCR1, ra);
			ra = X64_FSCR1;
		}
		uint8_t out = rd == X64_XMM0 ? X64_FSCR0 : rd;
		x64_xmov_rr(g->C, 2, out, rb);
		x64_em_sse_rr(g->C, fl32 ? X64_SSE_BLENDVPS : X64_SSE_PBLENDVB, out, ra);
		x64_v_put(g, in->dst, out);
		return;
	}
	uint8_t ra = x64_v_src(g, in->a[1], X64_FSCR0);
	if (ra != X64_FSCR0)
		x64_xmov_rr(g->C, w ? 3 : 2, X64_FSCR0, ra);
	uint8_t rb = x64_v_src(g, in->a[2], X64_FSCR1);
	if (w)
		raw(g, buf, x64_avx_rr(buf, X64_AVX_VPXOR, 1, X64_FSCR0, X64_FSCR0, rb));
	else
		x64_em_sse_rr(g->C, X64_SSE_PXOR, X64_FSCR0, rb);
	uint8_t rm = x64_v_src(g, in->a[0], X64_FSCR1);
	if (w)
		raw(g, buf, x64_avx_rr(buf, X64_AVX_VPAND, 1, X64_FSCR0, X64_FSCR0, rm));
	else
		x64_em_sse_rr(g->C, X64_SSE_PAND, X64_FSCR0, rm);
	rb = x64_v_src(g, in->a[2], X64_FSCR1);
	if (w)
		raw(g, buf, x64_avx_rr(buf, X64_AVX_VPXOR, 1, X64_FSCR0, X64_FSCR0, rb));
	else
		x64_em_sse_rr(g->C, X64_SSE_PXOR, X64_FSCR0, rb);
	x64_v_put(g, in->dst, X64_FSCR0);
}

static void gen_shift(struct x64_cg *g, const struct ir_insn *in, const struct type *v, int left)
{
	int b = v->a->bits, sg = v->a->flags & INT_SIGNED;
	uint8_t buf[16];
	uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
	uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
	if (wide(v)) {
		if (in->a[1].kind == IRO_IMM) {
			int op = left ? (b == 16 ? X64_PSLLW : b == 32 ? X64_PSLLD : X64_PSLLQ)
				: sg ? (b == 16 ? X64_PSRAW : X64_PSRAD)
				: (b == 16 ? X64_PSRLW : b == 32 ? X64_PSRLD : X64_PSRLQ);
			raw(g, buf, x64_vpshift_ri(buf, (enum x64_pshift)op, 1, rd, ra, (uint8_t)in->a[1].imm));
		} else {
			uint8_t rn = x64_x_src(g, in->a[1], X64_SZ32, X64_SCR0);
			struct x64_mi *mv = x64_emit(g->C, XM_MOVD_XR);
			mv->sz = X64_SZ32;
			mv->rd = X64_FSCR1;
			mv->rs = rn;
			int op = left ? (b == 16 ? X64_AVX_VPSLLW_X : b == 32 ? X64_AVX_VPSLLD_X : X64_AVX_VPSLLQ_X)
				: sg ? (b == 16 ? X64_AVX_VPSRAW_X : X64_AVX_VPSRAD_X)
				: (b == 16 ? X64_AVX_VPSRLW_X : b == 32 ? X64_AVX_VPSRLD_X : X64_AVX_VPSRLQ_X);
			raw(g, buf, x64_avx_rr(buf, (enum x64_avx_op)op, 1, rd, ra, X64_FSCR1));
		}
		x64_v_put(g, in->dst, rd);
		return;
	}
	x64_xmov_rr(g->C, 2, rd, ra);
	if (in->a[1].kind == IRO_IMM) {
		int op = left ? (b == 16 ? X64_PSLLW : b == 32 ? X64_PSLLD : X64_PSLLQ)
			: sg ? (b == 16 ? X64_PSRAW : X64_PSRAD)
			: (b == 16 ? X64_PSRLW : b == 32 ? X64_PSRLD : X64_PSRLQ);
		raw(g, buf, x64_pshift_ri(buf, (enum x64_pshift)op, rd, (uint8_t)in->a[1].imm));
	} else {
		uint8_t rn = x64_x_src(g, in->a[1], X64_SZ32, X64_SCR0);
		struct x64_mi *mv = x64_emit(g->C, XM_MOVD_XR);
		mv->sz = X64_SZ32;
		mv->rd = X64_FSCR1;
		mv->rs = rn;
		int op = left ? (b == 16 ? X64_SSE_PSLLW_X : b == 32 ? X64_SSE_PSLLD_X : X64_SSE_PSLLQ_X)
			: sg ? (b == 16 ? X64_SSE_PSRAW_X : X64_SSE_PSRAD_X)
			: (b == 16 ? X64_SSE_PSRLW_X : b == 32 ? X64_SSE_PSRLD_X : X64_SSE_PSRLQ_X);
		x64_em_sse_rr(g->C, (enum x64_sse_op)op, rd, X64_FSCR1);
	}
	x64_v_put(g, in->dst, rd);
}

/* Horizontal reduction via shuffle-halving tree, staying in XMM/YMM registers. */
static void gen_reduce(struct x64_cg *g, const struct ir_insn *in, const struct type *v, int op)
{
	uint8_t buf[16];
	int cop = op == SIMD_REDUCE_ADD ? SIMD_ADD : op == SIMD_REDUCE_AND ? SIMD_AND
		: op == SIMD_REDUCE_OR ? SIMD_OR : op == SIMD_REDUCE_XOR ? SIMD_XOR
		: op == SIMD_REDUCE_MIN ? SIMD_MIN : SIMD_MAX;
	int b = v->a->bits, fl = is_fl(v), sg = !fl && (v->a->flags & INT_SIGNED);
	uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
	if (wide(v)) {
		raw(g, buf, x64_vextracti128(buf, X64_FSCR1, ra, 1));
		raw(g, buf, x64_avx_rr(buf, (enum x64_avx_op)avx_of(cop, v), 0, X64_FSCR0, ra, X64_FSCR1));
	} else {
		x64_xmov_rr(g->C, 2, X64_FSCR0, ra);
	}
	enum x64_sse_op sse = (enum x64_sse_op)sse_of(cop, v);
	/* 16B -> 8B */
	raw(g, buf, x64_pshufd(buf, X64_FSCR1, X64_FSCR0, 0xee));
	x64_em_sse_rr(g->C, sse, X64_FSCR0, X64_FSCR1);
	if (b <= 32) {   /* 8B -> 4B */
		raw(g, buf, x64_pshufd(buf, X64_FSCR1, X64_FSCR0, 0x55));
		x64_em_sse_rr(g->C, sse, X64_FSCR0, X64_FSCR1);
	}
	if (b <= 16) {   /* 4B -> 2B */
		x64_xmov_rr(g->C, 2, X64_FSCR1, X64_FSCR0);
		raw(g, buf, x64_pshift_ri(buf, X64_PSRLDQ, X64_FSCR1, 2));
		x64_em_sse_rr(g->C, sse, X64_FSCR0, X64_FSCR1);
	}
	if (b == 8) {   /* 2B -> 1B */
		x64_xmov_rr(g->C, 2, X64_FSCR1, X64_FSCR0);
		raw(g, buf, x64_pshift_ri(buf, X64_PSRLDQ, X64_FSCR1, 1));
		x64_em_sse_rr(g->C, sse, X64_FSCR0, X64_FSCR1);
	}
	if (fl) {
		uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
		x64_xmov_rr(g->C, b == 64 ? 1 : 0, rd, X64_FSCR0);
		x64_v_put(g, in->dst, rd);
		return;
	}
	uint8_t sz = b == 64 ? X64_SZ64 : X64_SZ32;
	uint8_t rd = x64_x_dst(g, in->dst, X64_SCR0);
	struct x64_mi *mv = x64_emit(g->C, XM_MOVD_RX);
	mv->sz = sz;
	mv->rd = rd;
	mv->rs = X64_FSCR0;
	if (b < 32) {
		uint8_t ssz = b == 8 ? X64_SZ8 : X64_SZ16;
		if (sg)
			x64_em_movsx(g->C, X64_SZ32, ssz, rd, rd);
		else
			x64_em_movzx(g->C, X64_SZ32, ssz, rd, rd);
	}
	x64_x_put(g, in->dst, sz, rd);
}

/* sum of u8 lanes: psadbw against zero, then the halves added.
 * count of a mask: pmovmskb + popcnt on SSE4.2+, else psadbw. */
static void gen_sum(struct x64_cg *g, const struct ir_insn *in, const struct type *v)
{
	uint8_t buf[16];
	int count = in->k == SIMD_COUNT;
	if (count && (simd_feats(g) & (1u << SIMD_F_SSE42))) {
		uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
		uint8_t rd = x64_x_dst(g, in->dst, X64_SCR0);
		if (wide(v))
			raw(g, buf, x64_vpmovmskb(buf, 1, rd, ra));
		else
			raw(g, buf, x64_pmovmskb(buf, rd, ra));
		raw(g, buf, x64_popcnt_rr(buf, X64_SZ32, rd, rd));
		int bits = v->a->bits;
		if (bits > 8) {
			uint8_t shift = bits == 16 ? 1 : bits == 32 ? 2 : 3;
			x64_em_shift_ri(g->C, X64_SH_SHR, X64_SZ32, rd, shift);
		}
		x64_x_put(g, in->dst, X64_SZ32, rd);
		return;
	}
	uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
	zero(g, v, X64_FSCR1);
	if (wide(v)) {
		raw(g, buf, x64_avx_rr(buf, X64_AVX_VPSADBW, 1, X64_FSCR0, ra, X64_FSCR1));
		raw(g, buf, x64_vextracti128(buf, X64_FSCR1, X64_FSCR0, 1));
		raw(g, buf, x64_avx_rr(buf, X64_AVX_VPADDQ, 0, X64_FSCR0, X64_FSCR0, X64_FSCR1));
	} else {
		x64_xmov_rr(g->C, 2, X64_FSCR0, ra);
		x64_em_sse_rr(g->C, X64_SSE_PSADBW, X64_FSCR0, X64_FSCR1);
	}
	raw(g, buf, x64_pshufd(buf, X64_FSCR1, X64_FSCR0, 0xee));
	x64_em_sse_rr(g->C, X64_SSE_PADDQ, X64_FSCR0, X64_FSCR1);
	uint8_t rd = x64_x_dst(g, in->dst, X64_SCR0);
	struct x64_mi *mv = x64_emit(g->C, XM_MOVD_RX);
	mv->sz = count ? X64_SZ32 : X64_SZ64;
	mv->rd = rd;
	mv->rs = X64_FSCR0;
	if (count) {
		/* Each true mask byte contributes 255. For 0 <= n <= 32,
		 * (255*n + 255) >> 8 == n. Divide by the lane width too. */
		int bits = v->a->bits;
		uint8_t shift = bits == 8 ? 8 : bits == 16 ? 9 : bits == 32 ? 10 : 11;
		x64_em_alu_ri(g->C, X64_ALU_ADD, X64_SZ32, rd, 255);
		x64_em_shift_ri(g->C, X64_SH_SHR, X64_SZ32, rd, shift);
	}
	x64_x_put(g, in->dst, count ? X64_SZ32 : X64_SZ64, rd);
}

static void gen_anyall(struct x64_cg *g, const struct ir_insn *in, const struct type *v, int any)
{
	uint8_t buf[16];
	uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
	uint8_t rd = x64_x_dst(g, in->dst, X64_SCR0);
	if (wide(v))
		raw(g, buf, x64_vpmovmskb(buf, 1, rd, ra));
	else
		raw(g, buf, x64_pmovmskb(buf, rd, ra));
	if (any) {
		struct x64_mi *t = x64_emit(g->C, XM_TEST_RR);
		t->sz = X64_SZ32;
		t->rd = rd;
		t->rs = rd;
	} else {
		x64_em_alu_ri(g->C, X64_ALU_CMP, X64_SZ32, rd, wide(v) ? -1 : 0xffff);
	}
	struct x64_mi *sc = x64_emit(g->C, XM_SETCC);
	sc->cc = any ? X64_CC_NE : X64_CC_E;
	sc->rd = rd;
	struct x64_mi *zx = x64_emit(g->C, XM_MOVZX_RR);
	zx->sz = X64_SZ32;
	zx->aux = X64_SZ8;
	zx->rd = rd;
	zx->rs = rd;
	x64_x_put(g, in->dst, X64_SZ32, rd);
}

#define PART_CHAIN 4

/* The base of a part's access and a displacement: through casts and an
 * add of an immediate earlier in the block (the stage vectorize's grouped
 * pointers, docs/simd.md §12.2) back to a register nothing writes between
 * and the block reads again later (live: its allocation holds it here).
 * Else the operand and 0. The first register it read through (the
 * access's operand) into *first, or IR_NONE. */
static struct ir_opnd part_base_at(const struct x64_cg *g, uint32_t b, uint32_t i, int64_t *disp,
				   uint32_t *first)
{
	const struct ir_block *bl = &g->f->blocks[b];
	struct ir_opnd o = bl->ins[i].a[0];
	*disp = 0;
	*first = IR_NONE;
	if (o.kind != IRO_REG)
		return o;
	uint32_t at = i, r = o.reg;
	int64_t d = 0;
	for (int depth = 0; depth < PART_CHAIN; depth++) {
		uint32_t j = at;
		while (j-- > 0 && bl->ins[j].dst != r)
			;
		if (j == UINT32_MAX || bl->ins[j].n < 1 || bl->ins[j].a[0].kind != IRO_REG)
			break;
		const struct ir_insn *c = &bl->ins[j];
		int add = c->op == IR_ADD && c->n == 2 && c->a[1].kind == IRO_IMM && c->a[1].imm >= -(1 << 20) &&
			  c->a[1].imm <= (1 << 20);
		if (c->op != IR_CAST && !add)
			break;
		uint32_t src = c->a[0].reg;
		const struct type *st = ty_of(g, src);
		if (!st || (st->kind != TY_REF && !(st->kind == TY_INT && st->bits == 64)))
			break;
		int written = 0;
		for (uint32_t k = j + 1; k < i && !written; k++)
			written = bl->ins[k].dst == src;
		if (written)
			break;
		if (add)
			d += c->a[1].imm;
		for (uint32_t k = i + 1; k < bl->n; k++) {
			const struct ir_insn *u = &bl->ins[k];
			for (uint32_t q = 0; q < u->n; q++)
				if (u->a[q].kind == IRO_REG && u->a[q].reg == src) {
					*disp = d;
					*first = o.reg;
					return (struct ir_opnd){IRO_REG, src, 0};
				}
			if (u->dst == src)
				break;
		}
		at = j;
		r = src;
	}
	return o;
}

static struct ir_opnd part_base(struct x64_cg *g, const struct ir_insn *in, int64_t *disp)
{
	const struct ir_block *bl = &g->f->blocks[g->cur_block];
	uint32_t first;
	*disp = 0;
	if (in < bl->ins || in >= bl->ins + bl->n)
		return in->a[0];
	return part_base_at(g, g->cur_block, (uint32_t)(in - bl->ins), disp, &first);
}

static int is_part(const struct ir_insn *in)
{
	return in->op == IR_INTRINSIC && in->aux == IRI_SIMD &&
	       (in->k == SIMD_LOAD || in->k == SIMD_STORE) && in->a[0].kind == IRO_REG;
}

/* Before a function is selected: the address computations (casts and adds
 * of an immediate) every read of which is an access part_base reads
 * through, or another such computation: per block, which instructions the
 * selection skips (g->skip_blk; docs/simd.md §7). */
void x64_simd_prepare(struct x64_cg *g)
{
	const struct ir_func *f = g->f;
	int any = 0;
	g->skip_blk = NULL;
	g->fold_blk = NULL;
	for (uint32_t b = 0; b < f->nblocks && !any; b++)
		for (uint32_t i = 0; i < f->blocks[b].n && !any; i++)
			any = is_part(&f->blocks[b].ins[i]);
	if (!any)
		return;
	uint32_t *folded = arena_alloc(g->C->a, (f->nregs + 1) * sizeof *folded);
	uint32_t *writes = arena_alloc(g->C->a, (f->nregs + 1) * sizeof *writes);
	uint32_t *by = arena_alloc(g->C->a, (f->nregs + 1) * sizeof *by);
	uint8_t **skip = arena_alloc(g->C->a, f->nblocks * sizeof *skip);
	memset(folded, 0, (f->nregs + 1) * sizeof *folded);
	memset(writes, 0, (f->nregs + 1) * sizeof *writes);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		skip[b] = arena_alloc(g->C->a, f->blocks[b].n + 1);
		memset(skip[b], 0, f->blocks[b].n + 1);
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < f->nregs)
				writes[in->dst]++;
			if (!is_part(in))
				continue;
			uint32_t first;
			int64_t disp;
			part_base_at(g, b, i, &disp, &first);
			if (first != IR_NONE)
				folded[first]++;
		}
	}
	for (int round = 0; round <= PART_CHAIN; round++) {
		memset(by, 0, (f->nregs + 1) * sizeof *by);
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				if (skip[b][i] && in->a[0].kind == IRO_REG && in->a[0].reg < f->nregs)
					by[in->a[0].reg]++;
			}
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				uint32_t d = in->dst;
				if (d != IR_NONE && d < f->nregs && writes[d] == 1 && (folded[d] || by[d]) &&
				    folded[d] + by[d] == g->uses[d] && (in->op == IR_CAST || in->op == IR_ADD))
					skip[b][i] = 1;
			}
	}
	g->skip_blk = skip;
	/* in a function of VEX encodings (YMM registers: every SSE instruction
	 * VEX, whose memory operand need not be aligned), a whole or part load
	 * read once, by a lane operation later
	 * in its block with no store, call or write of its base between: the
	 * operation reads the memory (g->fold_blk, the load's index + 1) and the
	 * load is not selected */
	if (!x64_uses_ymm(g))   /* its SSE instructions VEX too (x64_vex_of) */
		return;
	uint32_t **fold = arena_alloc(g->C->a, f->nblocks * sizeof *fold);
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *bl = &f->blocks[b];
		fold[b] = arena_alloc(g->C->a, (bl->n + 1) * sizeof **fold);
		memset(fold[b], 0, (bl->n + 1) * sizeof **fold);
		for (uint32_t i = 0; i < bl->n; i++) {
			const struct ir_insn *ld = &bl->ins[i];
			if (!is_part(ld) || ld->k != SIMD_LOAD || ld->dst == IR_NONE || ld->dst >= f->nregs ||
			    writes[ld->dst] != 1 || g->uses[ld->dst] != 1)
				continue;
			uint32_t first;
			int64_t disp;
			struct ir_opnd base = part_base_at(g, b, i, &disp, &first);
			disp += ld->a[1].imm;
			if (base.kind != IRO_REG || disp < -128 || disp > 127)
				continue;
			for (uint32_t j = i + 1; j < bl->n; j++) {
				const struct ir_insn *u = &bl->ins[j];
				int reads = 0;
				for (uint32_t q = 0; q < u->n; q++)
					reads |= u->a[q].kind == IRO_REG && u->a[q].reg == ld->dst;
				if (reads) {
					int op = u->op == IR_INTRINSIC && u->aux == IRI_SIMD ? (int)u->k : -1;
					int bin = op == SIMD_ADD || op == SIMD_SUB || op == SIMD_MUL || op == SIMD_AND ||
						  op == SIMD_OR || op == SIMD_XOR || op == SIMD_MIN || op == SIMD_MAX;
					const struct type *v = u->dst != IR_NONE ? ty_of(g, u->dst) : NULL;
					int second = u->n == 2 && u->a[1].kind == IRO_REG && u->a[1].reg == ld->dst &&
						     !(u->a[0].kind == IRO_REG && u->a[0].reg == ld->dst);
					int first_c = u->n == 2 && u->a[0].kind == IRO_REG && u->a[0].reg == ld->dst &&
						      !(u->a[1].kind == IRO_REG && u->a[1].reg == ld->dst) &&
						      op != SIMD_SUB && !(op == SIMD_MIN && v && is_fl(v)) &&
						      !(op == SIMD_MAX && v && is_fl(v));
					if (bin && v && v->kind == TY_SIMD && (second || first_c) && !fold[b][j] &&
					    !skip[b][i]) {
						fold[b][j] = i + 1;
						skip[b][i] = 1;
					}
					break;
				}
				if (u->op == IR_STORE || u->op == IR_CALL || u->op == IR_MEMCPY || u->op == IR_FILL ||
				    (u->op == IR_INTRINSIC && !(u->aux == IRI_SIMD && u->k != SIMD_STORE)) ||
				    u->dst == base.reg || (ir_op_flags(u->op) & IR_TERM))
					break;
			}
		}
	}
	g->fold_blk = fold;
	/* a float splat of a load of an element of a fixed array at a register
	 * index, the three after each other, the splat the load's one reader,
	 * the load the address's: vbroadcastss from the element (fold_blk with
	 * BCAST_MARK; the element's address and its load are not selected) */
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *bl = &f->blocks[b];
		for (uint32_t j = 2; j < bl->n; j++) {
			const struct ir_insn *sp = &bl->ins[j], *ld = &bl->ins[j - 1], *el = &bl->ins[j - 2];
			const struct type *vt = sp->dst != IR_NONE ? ty_of(g, sp->dst) : NULL;
			if (sp->op != IR_INTRINSIC || sp->aux != IRI_SIMD || sp->k != SIMD_SPLAT ||
			    sp->a[0].kind != IRO_REG || !vt || vt->kind != TY_SIMD || !is_fl(vt) ||
			    ld->op != IR_LOAD || ld->space != IRS_RAM || ld->dst != sp->a[0].reg ||
			    ld->a[0].kind != IRO_REG || el->op != IR_ELEM || el->dst != ld->a[0].reg ||
			    el->a[0].kind != IRO_REG || el->a[1].kind != IRO_REG || fold[b][j] || skip[b][j - 1] ||
			    skip[b][j - 2])
				continue;
			const struct type *at = ty_of(g, el->a[0].reg), *it = ty_of(g, el->a[1].reg);
			if (!at || at->kind != TY_REF || !at->a || at->a->kind != TY_ARRAY || at->a->sub != ARR_FIXED ||
			    at->a->a != vt->a || !it || it->kind != TY_INT || it->bits != 64 ||
			    writes[ld->dst] != 1 || g->uses[ld->dst] != 1 || writes[el->dst] != 1 ||
			    g->uses[el->dst] != 1)
				continue;
			fold[b][j] = BCAST_MARK | (j - 2);
			skip[b][j - 1] = skip[b][j - 2] = 1;
		}
	}
}

/* The memory operand of a load folded into instruction in (fold_blk), and
 * whether there is one. */
static int folded_mem(struct x64_cg *g, const struct ir_insn *in, uint32_t *reg, struct x64_mem *m)
{
	const struct ir_block *bl = &g->f->blocks[g->cur_block];
	if (!g->fold_blk || in < bl->ins || in >= bl->ins + bl->n)
		return 0;
	uint32_t j = (uint32_t)(in - bl->ins), i = g->fold_blk[g->cur_block][j];
	if (!i || (i & BCAST_MARK))
		return 0;
	uint32_t first;
	int64_t disp;
	struct ir_opnd base = part_base_at(g, g->cur_block, i - 1, &disp, &first);
	uint8_t rb = x64_x_src(g, base, X64_SZ64, X64_SCR3);
	*m = x64_mem_disp(rb, (int32_t)(disp + bl->ins[i - 1].a[1].imm));
	*reg = bl->ins[i - 1].dst;
	return 1;
}

static void gen_part_mem(struct x64_cg *g, const struct ir_insn *in, int op)
{
	struct type *pt = op == SIMD_LOAD ? ty_of(g, in->dst) : ty_of(g, in->a[2].reg);
	int k = x64_xkind(pt);
	int64_t disp;
	struct ir_opnd base = part_base(g, in, &disp);
	uint8_t rb = x64_x_src(g, base, X64_SZ64, X64_SCR3);
	struct x64_mem m = x64_mem_disp(rb, (int32_t)(in->a[1].imm + disp));
	if (op == SIMD_LOAD) {
		uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
		x64_xmov_rm(g->C, k, rd, m);
		x64_v_put(g, in->dst, rd);
	} else {
		uint8_t rv = x64_v_src(g, in->a[2], X64_FSCR0);
		x64_xmov_mr(g->C, k, m, rv);
	}
}

static enum x64_avx_op avx_widen_op(int sb, int sg)
{
	if (sb == 8)
		return sg ? X64_AVX_VPMOVSXBW : X64_AVX_VPMOVZXBW;
	if (sb == 16)
		return sg ? X64_AVX_VPMOVSXWD : X64_AVX_VPMOVZXWD;
	return sg ? X64_AVX_VPMOVSXDQ : X64_AVX_VPMOVZXDQ;
}

/* simd.convert (§4.2, §5.4) on XMM and AVX2 YMM registers. */
static void gen_convert(struct x64_cg *g, const struct ir_insn *in, const struct type *a)
{
	uint8_t buf[16];
	const struct type *d = ty_of(g, in->dst);
	int sb = a->a->bits, sg = (a->a->flags & INT_SIGNED) != 0;
	if (d->a->bits == sb) {
		uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
		uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
		x64_xmov_rr(g->C, x64_xkind(d), rd, ra);
		x64_v_put(g, in->dst, rd);
		return;
	}
	if (d->a->bits > sb) {
		int hi = in->n >= 2 && in->a[1].kind == IRO_IMM && in->a[1].imm != 0;
		int sh = in->n == 3 ? (int)in->a[2].imm : 0;
		uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
		uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
		if (wide(d)) {   /* AVX2: 16B->32B or half of 32B->32B via vpmovzx/vpmovsx */
			uint8_t src = ra;
			if (hi) {
				raw(g, buf, x64_vextracti128(buf, X64_FSCR1, ra, 1));
				src = X64_FSCR1;
			}
			raw(g, buf, x64_avx_rr(buf, avx_widen_op(sb, sg), 1, rd, 0, src));
			if (sh)
				raw(g, buf, x64_vpshift_ri(buf, sb == 8 ? X64_PSLLW : sb == 16 ? X64_PSLLD
							   : X64_PSLLQ, 1, rd, rd, (uint8_t)sh));
			x64_v_put(g, in->dst, rd);
			return;
		}
		int lo_op = sb == 8 ? X64_SSE_PUNPCKLBW : sb == 16 ? X64_SSE_PUNPCKLWD : X64_SSE_PUNPCKLDQ;
		int hi_op = sb == 8 ? X64_SSE_PUNPCKHBW : sb == 16 ? X64_SSE_PUNPCKHWD : X64_SSE_PUNPCKHDQ;
		int op = hi ? hi_op : lo_op;
		if (!sg || sb == 32) {   /* with zero, or with the sign mask */
			x64_em_sse_rr(g->C, X64_SSE_PXOR, X64_FSCR1, X64_FSCR1);
			if (sg)
				x64_em_sse_rr(g->C, X64_SSE_PCMPGTD, X64_FSCR1, ra);
			x64_xmov_rr(g->C, 2, rd, ra);
			x64_em_sse_rr(g->C, (enum x64_sse_op)op, rd, X64_FSCR1);
		} else {   /* each lane twice, the upper copy shifted down with its sign */
			x64_xmov_rr(g->C, 2, rd, ra);
			x64_em_sse_rr(g->C, (enum x64_sse_op)op, rd, rd);
			raw(g, buf, x64_pshift_ri(buf, sb == 8 ? X64_PSRAW : X64_PSRAD, rd, (uint8_t)sb));
		}
		if (sh)   /* the stage vectorize's shift left after the widening */
			raw(g, buf, x64_pshift_ri(buf, sb == 8 ? X64_PSLLW : sb == 16 ? X64_PSLLD : X64_PSLLQ, rd,
						  (uint8_t)sh));
		x64_v_put(g, in->dst, rd);
		return;
	}
	/* narrowing */
	if (wide(a) && !wide(d)) {   /* AVX2 form 0: 32B -> 16B */
		int sh = in->n == 2 && in->a[1].kind == IRO_IMM ? (int)in->a[1].imm : 0;
		uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
		if (ra != X64_FSCR0)
			x64_xmov_rr(g->C, 3, X64_FSCR0, ra);
		if (sh)
			raw(g, buf, x64_vpshift_ri(buf, sb == 16 ? X64_PSRLW : sb == 32 ? X64_PSRLD : X64_PSRLQ,
						   1, X64_FSCR0, X64_FSCR0, (uint8_t)sh));
		if (sb != 64) {
			int l = sb == 16 ? X64_PSLLW : X64_PSLLD;
			int r = sb == 16 ? X64_PSRLW : X64_PSRAD;
			raw(g, buf, x64_vpshift_ri(buf, (enum x64_pshift)l, 1, X64_FSCR0, X64_FSCR0, (uint8_t)(sb / 2)));
			raw(g, buf, x64_vpshift_ri(buf, (enum x64_pshift)r, 1, X64_FSCR0, X64_FSCR0, (uint8_t)(sb / 2)));
		}
		raw(g, buf, x64_vextracti128(buf, X64_FSCR1, X64_FSCR0, 1));
		if (sb == 64)
			raw(g, buf, x64_vshufps(buf, 0, X64_FSCR0, X64_FSCR0, X64_FSCR1, 0x88));
		else
			raw(g, buf, x64_avx_rr(buf, sb == 16 ? X64_AVX_VPACKUSWB : X64_AVX_VPACKSSDW, 0,
					       X64_FSCR0, X64_FSCR0, X64_FSCR1));
		x64_v_put(g, in->dst, X64_FSCR0);
		return;
	}
	if (wide(a) && wide(d)) {   /* AVX2 form 2: two 32B -> 32B */
		int sh = in->n == 3 ? (int)in->a[2].imm : 0;
		uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
		if (ra != X64_FSCR0)
			x64_xmov_rr(g->C, 3, X64_FSCR0, ra);
		uint8_t rb = x64_v_src(g, in->a[1], X64_FSCR1);
		if (rb != X64_FSCR1)
			x64_xmov_rr(g->C, 3, X64_FSCR1, rb);
		if (sh)
			for (int k = 0; k < 2; k++) {
				uint8_t x = k ? X64_FSCR1 : X64_FSCR0;
				raw(g, buf, x64_vpshift_ri(buf, sb == 16 ? X64_PSRLW : sb == 32 ? X64_PSRLD
							   : X64_PSRLQ, 1, x, x, (uint8_t)sh));
			}
		if (sb == 64) {
			raw(g, buf, x64_vshufps(buf, 1, X64_FSCR0, X64_FSCR0, X64_FSCR1, 0x88));
		} else {
			int l = sb == 16 ? X64_PSLLW : X64_PSLLD;
			int r = sb == 16 ? X64_PSRLW : X64_PSRAD;
			for (int k = 0; k < 2; k++) {
				uint8_t x = k ? X64_FSCR1 : X64_FSCR0;
				raw(g, buf, x64_vpshift_ri(buf, (enum x64_pshift)l, 1, x, x, (uint8_t)(sb / 2)));
				raw(g, buf, x64_vpshift_ri(buf, (enum x64_pshift)r, 1, x, x, (uint8_t)(sb / 2)));
			}
			raw(g, buf, x64_avx_rr(buf, sb == 16 ? X64_AVX_VPACKUSWB : X64_AVX_VPACKSSDW, 1,
					       X64_FSCR0, X64_FSCR0, X64_FSCR1));
		}
		raw(g, buf, x64_vpermq(buf, X64_FSCR0, X64_FSCR0, 0xd8));
		x64_v_put(g, in->dst, X64_FSCR0);
		return;
	}
	/* SSE2 narrowing: two 16B -> 16B */
	uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
	if (ra != X64_FSCR0)
		x64_xmov_rr(g->C, 2, X64_FSCR0, ra);
	uint8_t rb = x64_v_src(g, in->a[1], X64_FSCR1);
	if (rb != X64_FSCR1)
		x64_xmov_rr(g->C, 2, X64_FSCR1, rb);
	if (in->n == 3)   /* the stage vectorize's shift right before the narrowing */
		for (int k = 0; k < 2; k++)
			raw(g, buf, x64_pshift_ri(buf, sb == 16 ? X64_PSRLW : sb == 32 ? X64_PSRLD : X64_PSRLQ,
						  k ? X64_FSCR1 : X64_FSCR0, (uint8_t)in->a[2].imm));
	if (sb == 64) {
		raw(g, buf, x64_shufps(buf, X64_FSCR0, X64_FSCR1, 0x88));
	} else {
		int l = sb == 16 ? X64_PSLLW : X64_PSLLD;
		int r = sb == 16 ? X64_PSRLW : X64_PSRAD;   /* 0..255 for packuswb, a 16-bit value for packssdw */
		for (int k = 0; k < 2; k++) {
			uint8_t x = k ? X64_FSCR1 : X64_FSCR0;
			raw(g, buf, x64_pshift_ri(buf, (enum x64_pshift)l, x, (uint8_t)(sb / 2)));
			raw(g, buf, x64_pshift_ri(buf, (enum x64_pshift)r, x, (uint8_t)(sb / 2)));
		}
		x64_em_sse_rr(g->C, sb == 16 ? X64_SSE_PACKUSWB : X64_SSE_PACKSSDW, X64_FSCR0, X64_FSCR1);
	}
	x64_v_put(g, in->dst, X64_FSCR0);
}

/* simd.addw (§4.2): x's half widened into xmm15/ymm15, then added to the
 * accumulator. */
static void gen_addw(struct x64_cg *g, const struct ir_insn *in, const struct type *v)
{
	uint8_t buf[16];
	const struct type *x = ty_of(g, in->a[1].reg);
	int sb = x->a->bits, sg = (x->a->flags & INT_SIGNED) != 0;
	int hi = in->n == 3 && in->a[2].imm != 0;
	if (wide(v)) {
		uint8_t rx = x64_v_src(g, in->a[1], X64_FSCR1);
		if (hi) {
			raw(g, buf, x64_vextracti128(buf, X64_FSCR1, rx, 1));
			rx = X64_FSCR1;
		}
		raw(g, buf, x64_avx_rr(buf, avx_widen_op(sb, sg), 1, X64_FSCR1, 0, rx));
		uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
		uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
		raw(g, buf, x64_avx_rr(buf, (enum x64_avx_op)avx_of(SIMD_ADD, v), 1, rd, ra, X64_FSCR1));
		x64_v_put(g, in->dst, rd);
		return;
	}
	int lo_op = sb == 8 ? X64_SSE_PUNPCKLBW : sb == 16 ? X64_SSE_PUNPCKLWD : X64_SSE_PUNPCKLDQ;
	int hi_op = sb == 8 ? X64_SSE_PUNPCKHBW : sb == 16 ? X64_SSE_PUNPCKHWD : X64_SSE_PUNPCKHDQ;
	uint8_t rx = x64_v_src(g, in->a[1], X64_FSCR1);
	if (rx != X64_FSCR1)
		x64_xmov_rr(g->C, 2, X64_FSCR1, rx);
	if (!sg || sb == 32) {
		x64_em_sse_rr(g->C, X64_SSE_PXOR, X64_FSCR0, X64_FSCR0);
		if (sg)
			x64_em_sse_rr(g->C, X64_SSE_PCMPGTD, X64_FSCR0, X64_FSCR1);
		x64_em_sse_rr(g->C, (enum x64_sse_op)(hi ? hi_op : lo_op), X64_FSCR1, X64_FSCR0);
	} else {
		x64_em_sse_rr(g->C, (enum x64_sse_op)(hi ? hi_op : lo_op), X64_FSCR1, X64_FSCR1);
		raw(g, buf, x64_pshift_ri(buf, sb == 8 ? X64_PSRAW : X64_PSRAD, X64_FSCR1, (uint8_t)sb));
	}
	uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
	uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
	x64_xmov_rr(g->C, 2, rd, ra);
	x64_em_sse_rr(g->C, (enum x64_sse_op)sse_of(SIMD_ADD, v), rd, X64_FSCR1);
	x64_v_put(g, in->dst, rd);
}

void x64_gen_simd(struct x64_cg *g, const struct ir_insn *in)
{
	int op = (int)in->k;
	struct type *v = (op == SIMD_SPLAT || op == SIMD_GATHER || op == SIMD_LOAD) ? ty_of(g, in->dst)
		: op == SIMD_STORE ? ty_of(g, in->a[2].reg) : ty_of(g, in->a[0].reg);
	if (!v || v->kind != TY_SIMD) {
		unsupported(g, in, v);
		return;
	}
	uint8_t buf[16];
	switch (op) {
	case SIMD_LOAD: case SIMD_STORE:
		gen_part_mem(g, in, op);
		return;
	case SIMD_SPLAT:
		gen_splat(g, in, v);
		return;
	case SIMD_ADD: case SIMD_MUL: case SIMD_AND: case SIMD_OR: case SIMD_XOR: case SIMD_MIN:
	case SIMD_MAX:
		bin(g, in, v, sse_of(op, v), avx_of(op, v),
		    !is_fl(v) || (op != SIMD_MIN && op != SIMD_MAX), 0);
		return;
	case SIMD_SUB: case SIMD_DIV:
		bin(g, in, v, sse_of(op, v), avx_of(op, v), 0, 0);
		return;
	case SIMD_NOT: case SIMD_BITS: {
		uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
		uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
		x64_xmov_rr(g->C, x64_xkind(v), rd, ra);
		if (op == SIMD_NOT)
			invert(g, v, rd);
		x64_v_put(g, in->dst, rd);
		return;
	}
	case SIMD_NEG: {
		uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR1);
		if (is_fl(v)) {   /* the sign bits flipped */
			if (wide(v)) {
				ones(g, v, X64_FSCR0);
				raw(g, buf, x64_vpshift_ri(buf, v->a->bits == 32 ? X64_PSLLD : X64_PSLLQ, 1,
							   X64_FSCR0, X64_FSCR0, (uint8_t)(v->a->bits - 1)));
				raw(g, buf, x64_avx_rr(buf, X64_AVX_VPXOR, 1, X64_FSCR0, ra, X64_FSCR0));
			} else {
				x64_xmov_rr(g->C, 2, X64_FSCR0, ra);
				ones(g, v, X64_FSCR1);
				raw(g, buf, x64_pshift_ri(buf, v->a->bits == 32 ? X64_PSLLD : X64_PSLLQ, X64_FSCR1,
							  (uint8_t)(v->a->bits - 1)));
				x64_em_sse_rr(g->C, X64_SSE_PXOR, X64_FSCR0, X64_FSCR1);
			}
		} else {   /* 0 - a */
			if (ra == X64_FSCR0) {
				x64_xmov_rr(g->C, x64_xkind(v), X64_FSCR1, ra);
				ra = X64_FSCR1;
			}
			zero(g, v, X64_FSCR0);
			if (wide(v))
				raw(g, buf, x64_avx_rr(buf, (enum x64_avx_op)avx_of(SIMD_SUB, v), 1, X64_FSCR0,
						      X64_FSCR0, ra));
			else
				x64_em_sse_rr(g->C, (enum x64_sse_op)sse_of(SIMD_SUB, v), X64_FSCR0, ra);
		}
		x64_v_put(g, in->dst, X64_FSCR0);
		return;
	}
	case SIMD_SHL: case SIMD_SHR:
		gen_shift(g, in, v, op == SIMD_SHL);
		return;
	case SIMD_EQ: case SIMD_NE: case SIMD_LT: case SIMD_LE: case SIMD_GT: case SIMD_GE:
		gen_cmp(g, in, v, op);
		return;
	case SIMD_SELECT:
		gen_select(g, in, v);
		return;
	case SIMD_REDUCE_ADD: case SIMD_REDUCE_AND: case SIMD_REDUCE_OR: case SIMD_REDUCE_XOR:
	case SIMD_REDUCE_MIN: case SIMD_REDUCE_MAX:
		gen_reduce(g, in, v, op);
		return;
	case SIMD_SUM: case SIMD_COUNT:
		gen_sum(g, in, v);
		return;
	case SIMD_ANY: case SIMD_ALL:
		gen_anyall(g, in, v, op == SIMD_ANY);
		return;
	case SIMD_CONVERT:
		gen_convert(g, in, v);
		return;
	case SIMD_ADDW:
		gen_addw(g, in, v);
		return;
	case SIMD_LANE: {   /* One unsigned byte of an XMM. */
		uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
		uint8_t rd = x64_x_dst(g, in->dst, X64_SCR0);
		uint8_t lane = (uint8_t)in->a[1].imm;
		if (lane) {
			x64_xmov_rr(g->C, 2, X64_FSCR0, ra);
			ra = X64_FSCR0;
			raw(g, buf, x64_pshift_ri(buf, X64_PSRLDQ, ra, lane));
		}
		raw(g, buf, x64_movd_rx(buf, X64_SZ32, rd, ra));
		x64_em_movzx(g->C, X64_SZ32, X64_SZ8, rd, rd);
		x64_x_put(g, in->dst, X64_SZ32, rd);
		return;
	}
	case SIMD_SHUFFLE: {   /* pshufd: 32-bit lanes of an XMM */
		uint8_t imm = 0;
		for (uint32_t i = 0; i < 4; i++)
			imm |= (uint8_t)((in->a[1 + i].imm & 3) << (2 * i));
		uint8_t ra = x64_v_src(g, in->a[0], X64_FSCR0);
		uint8_t rd = x64_v_dst(g, in->dst, X64_FSCR0);
		raw(g, buf, x64_pshufd(buf, rd, ra, imm));
		x64_v_put(g, in->dst, rd);
		return;
	}
	default:
		unsupported(g, in, v);
		return;
	}
}
