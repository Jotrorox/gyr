/* SIMD lanes: the CPU feature tables and the stage simd. The
 * specification is docs/simd.md.
 *
 * pass_simd runs last among the IR stages. Per function it first makes
 * every call of a vector its instruction set's baseline holds in no
 * register go through memory (§4.3: a parameter byval, a result through
 * sret), then rewrites every SIMD register and instruction: a native
 * vector stays, a wider one is split into parts the set holds, and one the
 * set has no register for becomes a register per lane (§5.2, §5.3). An
 * operation the table lacks for the shape falls back to scalar code per
 * lane, through memory when its vector lives in registers (§5.3). */

#include "simd.h"
#include "diag.h"
#include "host.h"
#include "intern.h"
#include "types_impl.h"

#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static const char *const op_names[] = {
#define X(name, s) s,
	SIMD_OPS(X)
#undef X
};

const char *simd_op_name(int op)
{
	return op >= 0 && op < SIMD__COUNT ? op_names[op] : "?";
}

/* ---- CPU features (§5.1) ------------------------------------------------- */

static const char *const x86_features[] = {"sse2", "sse42", "avx2", "aesni"};
static const char *const arm_features[] = {"neon", "dotprod", "crc32", "aes", "sha2"};
#define NX86 (sizeof x86_features / sizeof *x86_features)
#define NARM (sizeof arm_features / sizeof *arm_features)

int simd_feature(const char *name, int *bit)
{
	if (!name)
		return SIMD_ARCH_NONE;
	if (!strcmp(name, "simd128")) {
		*bit = 0;
		return SIMD_ARCH_WASM32;
	}
	if (!strcmp(name, "sse4.2"))
		name = "sse42";
	for (size_t i = 0; i < NX86; i++)
		if (!strcmp(name, x86_features[i])) {
			*bit = (int)i;
			return SIMD_ARCH_X86_64;
		}
	for (size_t i = 0; i < NARM; i++)
		if (!strcmp(name, arm_features[i])) {
			*bit = (int)i;
			return SIMD_ARCH_AARCH64;
		}
	return SIMD_ARCH_NONE;
}

const char *simd_feature_name(int arch, int bit)
{
	if (arch == SIMD_ARCH_WASM32 && !bit)
		return "simd128";
	if (arch == SIMD_ARCH_X86_64 && bit >= 0 && (size_t)bit < NX86)
		return x86_features[bit];
	if (arch == SIMD_ARCH_AARCH64 && bit >= 0 && (size_t)bit < NARM)
		return arm_features[bit];
	return "?";
}

const char *simd_feature_list(void)
{
	return "sse2, sse42, avx2, aesni (x86-64), neon, dotprod, crc32, aes, sha2 (AArch64) and simd128 (wasm32)";
}

const char *simd_arch_name(int arch)
{
	if (arch == SIMD_ARCH_WASM32)
		return "wasm32";
	return arch == SIMD_ARCH_X86_64 ? "x86-64" : arch == SIMD_ARCH_AARCH64 ? "AArch64" : "none";
}

int simd_target_arch(const struct program *p)
{
	if (!p || !p->host_mf)
		return SIMD_ARCH_NONE;
	if (p->host_mf->arch == HOST_ARCH_WASM32)
		return SIMD_ARCH_WASM32;
	return p->host_mf->arch == HOST_ARCH_X86_64 ? SIMD_ARCH_X86_64 : SIMD_ARCH_AARCH64;
}

uint32_t simd_baseline(const struct program *p)
{
	int arch = simd_target_arch(p);
	if (arch == SIMD_ARCH_NONE || (arch == SIMD_ARCH_WASM32 && p->wasm_scalar))
		return 0;
	uint32_t m = 1u | p->cpu_feats;
	for (uint32_t i = 0; i < p->cfg.ncpu_require; i++) {
		int bit;
		if (simd_feature(p->cfg.cpu_require[i], &bit) == arch)
			m |= 1u << bit;
	}
	return m;
}

/* A feature implies those before it of its arch for the tables (avx2 has
 * SSE4.2's instructions). */
static uint32_t implied(int arch, uint32_t f)
{
	if (arch == SIMD_ARCH_X86_64 && (f & (1u << SIMD_F_AVX2)))
		f |= 1u << SIMD_F_SSE42;
	return arch == SIMD_ARCH_WASM32 ? f : f | 1u;
}

/* ---- shapes and the tables (§5.2, §5.4) ----------------------------------- */

static uint32_t lane_bytes(const struct type *v)
{
	return v->a->bits / 8;
}

static uint32_t vec_bytes(const struct type *v)
{
	return v->len * lane_bytes(v);
}

/* The set's register widths in bytes, widest first; 0 ends. */
static void widths(int arch, uint32_t f, uint32_t w[3])
{
	w[0] = w[1] = w[2] = 0;
	if (arch == SIMD_ARCH_WASM32) {
		w[0] = (f & 1u) ? 16 : 0;
	} else if (arch == SIMD_ARCH_AARCH64) {
		w[0] = 16;
		w[1] = 8;
	} else if (arch == SIMD_ARCH_X86_64) {
		if (implied(arch, f) & (1u << SIMD_F_AVX2)) {
			w[0] = 32;
			w[1] = 16;
		} else {
			w[0] = 16;
		}
	}
}

/* The part width for a vector of W bytes, 0 if none. */
static uint32_t part_width(int arch, uint32_t f, uint32_t bytes)
{
	uint32_t w[3];
	widths(arch, f, w);
	for (int i = 0; i < 3 && w[i]; i++)
		if (w[i] <= bytes)
			return w[i];
	return 0;
}

int simd_native(int arch, uint32_t feats, const struct type *v)
{
	if (!v || v->kind != TY_SIMD || !v->len)
		return 0;
	return part_width(arch, feats, vec_bytes(v)) == vec_bytes(v);
}

/* Does the set lower op on the native vector v to one instruction or a
 * short fixed sequence (§5.4)? The backends implement every entry. */
static int has(int arch, uint32_t f, int op, const struct type *v)
{
	const struct type *t = v->a;
	int fl = t->kind == TY_FLOAT, bits = t->bits;
	int sg = !fl && (t->flags & INT_SIGNED);
	uint32_t w = vec_bytes(v);
	f = implied(arch, f);
	if (arch == SIMD_ARCH_WASM32) {
		switch (op) {
		case SIMD_SPLAT: case SIMD_ADD: case SIMD_SUB: case SIMD_MUL:
		case SIMD_AND: case SIMD_OR: case SIMD_XOR: case SIMD_NOT: case SIMD_NEG:
		case SIMD_EQ: case SIMD_NE: case SIMD_LT: case SIMD_LE: case SIMD_GT: case SIMD_GE:
		case SIMD_SELECT: case SIMD_BITS: case SIMD_LANE: case SIMD_WITH_LANE:
		case SIMD_SHUFFLE: case SIMD_ANY: case SIMD_ALL: case SIMD_COUNT:
			return 1;
		case SIMD_DIV:
			return fl;
		case SIMD_MIN: case SIMD_MAX:
			return fl || bits <= 32;
		case SIMD_REDUCE_MIN: case SIMD_REDUCE_MAX:
			return !fl && bits <= 32;
		case SIMD_SHL: case SIMD_SHR: case SIMD_REDUCE_ADD: case SIMD_REDUCE_AND:
		case SIMD_REDUCE_OR: case SIMD_REDUCE_XOR: case SIMD_SUM:
			return !fl;
		default:
			return 0;
		}
	}
	if (arch == SIMD_ARCH_AARCH64) {
		switch (op) {
		case SIMD_SPLAT: case SIMD_ADD: case SIMD_SUB: case SIMD_AND: case SIMD_OR:
		case SIMD_XOR: case SIMD_NOT: case SIMD_NEG: case SIMD_EQ: case SIMD_NE: case SIMD_LT:
		case SIMD_LE: case SIMD_GT: case SIMD_GE: case SIMD_SELECT: case SIMD_BITS:
		case SIMD_LANE: case SIMD_WITH_LANE: case SIMD_SHUFFLE: case SIMD_ANY: case SIMD_ALL:
		case SIMD_COUNT: case SIMD_REDUCE_ADD:
			return 1;
		case SIMD_MUL: case SIMD_MIN: case SIMD_MAX:
			return fl || bits <= 32;
		case SIMD_DIV:
			return fl;
		case SIMD_SHL: case SIMD_SHR:
			return !fl;
		case SIMD_REDUCE_MIN: case SIMD_REDUCE_MAX:   /* uminv & co: not .2s nor .2d */
			return fl ? bits == 32 && w == 16 : bits < 32 || (bits == 32 && w == 16);
		case SIMD_SUM:   /* uaddlv/saddlv: .8b .16b .4h .8h .4s; .2d: addp */
			return !fl && !(bits == 32 && w == 8);
		case SIMD_DOT_ADD:
			return (f & (1u << SIMD_F_DOTPROD)) != 0;
		case SIMD_LOAD: case SIMD_STORE:
			return 1;
		default:
			return 0;
		}
	}
	if (arch != SIMD_ARCH_X86_64)
		return 0;
	int sse42 = (f & (1u << SIMD_F_SSE42)) != 0, avx2 = (f & (1u << SIMD_F_AVX2)) != 0;
	int ymm = w == 32;
	if (ymm && !avx2)
		return 0;
	switch (op) {
	case SIMD_SPLAT: case SIMD_ADD: case SIMD_SUB: case SIMD_AND: case SIMD_OR: case SIMD_XOR:
	case SIMD_NOT: case SIMD_BITS: case SIMD_SELECT: case SIMD_ANY: case SIMD_ALL:
	case SIMD_LOAD: case SIMD_STORE:
		return 1;
	case SIMD_NEG:   /* 0 - a; float sign bits flipped */
		return 1;
	case SIMD_MUL:   /* mulps/pd, pmullw, pmulld */
		return fl || bits == 16 || (bits == 32 && (sse42 || ymm));
	case SIMD_DIV:
		return fl;
	case SIMD_SHL:   /* (v)psll* by an immediate or an XMM count */
		return !fl && bits >= 16;
	case SIMD_SHR:
		return !fl && bits >= 16 && !(sg && bits == 64);
	case SIMD_EQ: case SIMD_NE:   /* (v)pcmpeq*; (v)cmpps/pd */
		return fl ? 1 : bits <= 32 || sse42;
	case SIMD_LT: case SIMD_LE: case SIMD_GT: case SIMD_GE:   /* (v)pcmpgt*, signed; (v)cmpps/pd */
		return fl ? 1 : sg && (bits <= 32 || sse42);
	case SIMD_MIN: case SIMD_MAX:
		if (fl)
			return 1;
		if (bits == 64)
			return 0;
		return ymm || sse42 || (bits == 8 && !sg) || (bits == 16 && sg);
	case SIMD_REDUCE_ADD:
		return 1;
	case SIMD_REDUCE_AND: case SIMD_REDUCE_OR: case SIMD_REDUCE_XOR:
		return !fl;
	case SIMD_REDUCE_MIN: case SIMD_REDUCE_MAX:
		if (fl)
			return 1;
		if (bits == 64)
			return 0;
		return ymm || sse42 || (bits == 8 && !sg) || (bits == 16 && sg);
	case SIMD_COUNT:   /* pmovmskb+popcnt (SSE4.2+) or psadbw (SSE2) */
		return 1;
	case SIMD_SUM:   /* psadbw */
		return !fl && bits == 8 && !sg;
	case SIMD_LANE:   /* psrldq, movd and movzx */
		return !ymm && t == t_uint_bits(8) && !(v->flags & SIMD_MASK);
	case SIMD_SHUFFLE:   /* pshufd */
		return !ymm && bits == 32;
	default:
		return 0;
	}
}

/* Does the set convert the lanes of a (integers) to those of d in one
 * instruction or a short fixed sequence (§4.2, §5.4)? form 0: d has a's
 * lanes; 1: d is a's lanes from lane off (a widening part); 2: d is two
 * a's lanes after each other (a narrowing pair). */
static int has_conv(int arch, uint32_t f, const struct type *d, const struct type *a, int form,
		    uint32_t off, uint32_t sh)
{
	if (sh && d->a->bits == 2 * a->a->bits && sh >= a->a->bits)
		return 0;   /* a widening's shift left: below the narrow lanes' width */
	if (sh && 2 * d->a->bits == a->a->bits && sh > d->a->bits)
		return 0;   /* a narrowing's shift right: at most the narrow lanes' width */
	if (sh && d->a->bits != 2 * a->a->bits && 2 * d->a->bits != a->a->bits)
		return 0;
	if (d->kind != TY_SIMD || a->kind != TY_SIMD || d->a->kind != TY_INT || a->a->kind != TY_INT ||
	    (d->flags & SIMD_MASK) || (a->flags & SIMD_MASK))
		return 0;
	uint32_t db = vec_bytes(d), ab = vec_bytes(a), dbits = d->a->bits, abits = a->a->bits;
	int half = off == 0 || off == a->len / 2;
	f = implied(arch, f);
	if (dbits == abits)   /* the same bits: a move */
		return form == 0 && db == ab;
	if (arch == SIMD_ARCH_AARCH64) {
		if (dbits == 2 * abits)   /* uxtl/sxtl, uxtl2/sxtl2 */
			return db == 16 && ((form == 0 && ab == 8) || (form == 1 && ab == 16 && half));
		if (2 * dbits == abits)   /* xtn, xtn2 */
			return (form == 0 && ab == 16 && db == 8) || (form == 2 && ab == 16 && db == 16);
		return 0;
	}
	if (arch == SIMD_ARCH_WASM32) {
		if (db != 16 || ab != 16)
			return 0;
		if (dbits == 2 * abits)
			return form == 1 && half;
		if (2 * dbits == abits)
			return form == 2;
		return 0;
	}
	if (arch != SIMD_ARCH_X86_64)
		return 0;
	if (db == 16 && ab == 16) {
		if (dbits == 2 * abits)   /* punpckl/h with zero or the sign */
			return form == 1 && half;
		if (2 * dbits == abits)   /* pand and packuswb, packssdw, shufps */
			return form == 2;
		return 0;
	}
	if (!(f & (1u << SIMD_F_AVX2)))
		return 0;
	if (dbits == 2 * abits)   /* vpmovzx/sx: 16B->32B (form 0) or half of 32B->32B (form 1) */
		return db == 32 && ((form == 0 && ab == 16) || (form == 1 && ab == 32 && half));
	if (2 * dbits == abits)   /* vpack/vshufps + vpermq or vextracti128 + pack */
		return (form == 0 && ab == 32 && db == 16) || (form == 2 && ab == 32 && db == 32);
	return 0;
}

static struct type *part_type(int arch, uint32_t f, const struct type *v)
{
	uint32_t b = vec_bytes(v), p = part_width(arch, f, b);
	if (!p)
		return NULL;
	return p == b ? (struct type *)v : t_simd(v->a, v->len * p / b, v->flags & SIMD_MASK, NULL);
}

/* The plan of a convert from a to d: per part of d the part of a and the
 * form (§5.2). Returns whether every part has an entry; with S, writes
 * them. Defined with the rewrite below. */
struct sx;
static int conv_plan(int arch, uint32_t f, const struct type *d, const struct type *a,
		     struct sx *S, const struct ir_insn *in, uint32_t sh);
static int addw_plan(int arch, uint32_t f, const struct type *d, const struct type *x,
		     struct sx *S, const struct ir_insn *in);

uint32_t simd_vec_bytes(int arch, uint32_t feats)
{
	uint32_t w[3];
	widths(arch, implied(arch, feats), w);
	return w[0];
}

int simd_lowers(int arch, uint32_t feats, int op, const struct type *v, const struct type *src)
{
	if (!v || v->kind != TY_SIMD)
		return 0;
	if (op == SIMD_CONVERT)
		return src && src->kind == TY_SIMD && conv_plan(arch, feats, v, src, NULL, NULL, 0);
	if (op == SIMD_ADDW)
		return src && src->kind == TY_SIMD && addw_plan(arch, feats, v, src, NULL, NULL);
	struct type *pt = part_type(arch, feats, v);
	if (!pt || !has(arch, feats, op, pt))
		return 0;
	return 1;
}

/* Why op on v has no entry, for --why: what the set lacks. */
static const char *lacks(int arch, uint32_t f, int op, const struct type *v, char *buf, size_t n)
{
	const char *set = arch == SIMD_ARCH_WASM32 ? "simd128" : arch == SIMD_ARCH_AARCH64 ? "NEON"
		: (implied(arch, f) & (1u << SIMD_F_AVX2)) ? "AVX2"
		: (implied(arch, f) & (1u << SIMD_F_SSE42)) ? "SSE4.2" : "SSE2";
	if (op == SIMD_DOT_ADD && arch == SIMD_ARCH_AARCH64)
		snprintf(buf, n, "NEON has udot with dotprod only");
	else
		snprintf(buf, n, "%s has no %s of %s", set, simd_op_name(op), tys(v));
	return buf;
}

/* ---- the rewrite ---------------------------------------------------------- */

enum { SH_NATIVE, SH_SPLIT, SH_SCALAR };

struct shape {
	uint8_t kind;
	uint8_t done;          /* parts made */
	uint16_t k;            /* parts (SH_SPLIT) or lanes (SH_SCALAR) */
	struct type *part;     /* a part's type, a lane's for SH_SCALAR */
	uint32_t *r;           /* the parts' registers */
};

struct sx {
	struct ir_program *ir;
	struct ir_func *f;
	int arch;
	uint32_t feats;        /* the function's set */
	uint32_t cur;          /* the block being written */
	span sp;
	struct shape *sh;      /* per register of the function as it was */
	uint32_t nsh;
	const char *ram;       /* "ram", interned */
	uint32_t fallbacks, scalar_ops, vector_ops;
	arena *a;
};

static void note(struct ir_program *ir, const char *fn, const char *fmt, ...) DIAG_PRINTF(3, 4);
static void note(struct ir_program *ir, const char *fn, const char *fmt, ...)
{
	char buf[400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	for (uint32_t i = 0; i < ir->nsimd_notes; i++)
		if (ir->simd_notes[i].fn == fn && !strcmp(ir->simd_notes[i].text, buf))
			return;
	if (ir->nsimd_notes == ir->capsimd_notes) {
		uint32_t cap = ir->capsimd_notes ? ir->capsimd_notes * 2 : 16;
		struct ir_simd_note *n = arena_alloc(&ir->a, cap * sizeof *n);
		if (ir->nsimd_notes)
			memcpy(n, ir->simd_notes, ir->nsimd_notes * sizeof *n);
		ir->simd_notes = n;
		ir->capsimd_notes = cap;
	}
	size_t len = strlen(buf) + 1;
	char *t = arena_alloc(&ir->a, len);
	memcpy(t, buf, len);
	ir->simd_notes[ir->nsimd_notes].fn = fn;
	ir->simd_notes[ir->nsimd_notes++].text = t;
}

static struct type *lane_type(const struct type *v)
{
	return (v->flags & SIMD_MASK) ? t_uint_bits(v->a->bits) : v->a;
}

static struct shape shape_of(const struct sx *S, const struct type *v)
{
	struct shape s = {SH_NATIVE, 0, 1, (struct type *)v, NULL};
	uint32_t bytes = vec_bytes(v), p = part_width(S->arch, S->feats, bytes);
	if (!p) {
		s.kind = SH_SCALAR;
		s.k = (uint16_t)v->len;
		s.part = lane_type(v);
	} else if (p < bytes) {
		s.kind = SH_SPLIT;
		s.k = (uint16_t)(bytes / p);
		s.part = t_simd(v->a, v->len / s.k, v->flags & SIMD_MASK, NULL);
	}
	return s;
}

static uint32_t nreg(struct sx *S, struct type *t)
{
	return ir_reg_new(S->ir, S->f, t, NULL);
}

static struct type *rtype(const struct sx *S, uint32_t r)
{
	return S->f->regs[r].ty;
}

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

static struct ir_insn insn(struct sx *S, int op)
{
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	in.op = (uint16_t)op;
	in.dst = IR_NONE;
	in.sret = IR_NONE;
	in.sp = S->sp;
	return in;
}

static void put(struct sx *S, const struct ir_insn *in)
{
	ir_append(S->ir, S->f, S->cur, in);
}

static uint32_t emit_n(struct sx *S, int op, struct type *t, const struct ir_opnd *o, uint32_t n)
{
	struct ir_insn in = insn(S, op);
	in.dst = t ? nreg(S, t) : IR_NONE;
	in.a = (struct ir_opnd *)o;
	in.n = n;
	put(S, &in);
	return in.dst;
}

static uint32_t e1(struct sx *S, int op, struct type *t, struct ir_opnd a)
{
	return emit_n(S, op, t, &a, 1);
}

static uint32_t e2(struct sx *S, int op, struct type *t, struct ir_opnd a, struct ir_opnd b)
{
	struct ir_opnd o[2] = {a, b};
	return emit_n(S, op, t, o, 2);
}

static void copy_into(struct sx *S, uint32_t dst, struct ir_opnd v)
{
	struct ir_insn in = insn(S, IR_COPY);
	in.dst = dst;
	in.a = &v;
	in.n = 1;
	put(S, &in);
}

/* intrinsic simd.OP into dst (a new register of type t when IR_NONE). */
static uint32_t simd_into(struct sx *S, int op, uint32_t dst, struct type *t, const struct ir_opnd *o,
			  uint32_t n)
{
	struct ir_insn in = insn(S, IR_INTRINSIC);
	in.aux = IRI_SIMD;
	in.k = (uint32_t)op;
	in.name = simd_op_name(op);
	in.dst = dst != IR_NONE ? dst : t ? nreg(S, t) : IR_NONE;
	in.a = (struct ir_opnd *)o;
	in.n = n;
	put(S, &in);
	return in.dst;
}

static uint32_t simd_e(struct sx *S, int op, struct type *t, const struct ir_opnd *o, uint32_t n)
{
	struct ir_insn in = insn(S, IR_INTRINSIC);
	in.aux = IRI_SIMD;
	in.k = (uint32_t)op;
	in.name = simd_op_name(op);
	in.dst = t ? nreg(S, t) : IR_NONE;
	in.a = (struct ir_opnd *)o;
	in.n = n;
	put(S, &in);
	return in.dst;
}

static void store_to(struct sx *S, uint32_t addr, struct ir_opnd v)
{
	struct ir_insn in = insn(S, IR_STORE);
	struct ir_opnd o[2] = {R(addr), v};
	in.space = (uint8_t)(ir_space_of(rtype(S, addr)->name) ? ir_space_of(rtype(S, addr)->name)
			     : IRS_RAM);
	in.a = o;
	in.n = 2;
	put(S, &in);
}

static uint32_t load_from(struct sx *S, uint32_t addr)
{
	struct type *at = rtype(S, addr);
	struct ir_insn in = insn(S, IR_LOAD);
	struct ir_opnd o = R(addr);
	int sp = ir_space_of(at->name);
	in.space = (uint8_t)(sp ? sp : IRS_RAM);
	in.dst = nreg(S, at->a);
	in.a = &o;
	in.n = 1;
	put(S, &in);
	return in.dst;
}

static uint32_t new_block(struct sx *S)
{
	return ir_block_new(S->ir, S->f);
}

static void br(struct sx *S, uint32_t to)
{
	struct ir_insn in = insn(S, IR_BR);
	in.succ = &to;
	in.nsucc = 1;
	put(S, &in);
}

static void cbr(struct sx *S, uint32_t c, uint32_t t, uint32_t f)
{
	struct ir_insn in = insn(S, IR_CBR);
	struct ir_opnd o = R(c);
	uint32_t s[2] = {t, f};
	in.a = &o;
	in.n = 1;
	in.succ = s;
	in.nsucc = 2;
	put(S, &in);
}

/* The address p (a reference to a vector) viewed as one to [elem; n]. */
static uint32_t view(struct sx *S, uint32_t p, struct type *elem, uint32_t n)
{
	struct type *pt = rtype(S, p);
	struct type *v = t_ref(t_array(elem, ARR_FIXED, n, NULL), pt->sub & REF_MUT, pt->name, NULL);
	return e1(S, IR_CAST, v, R(p));
}

/* The address of element i of the array p points at. */
static uint32_t elem(struct sx *S, uint32_t p, uint32_t i)
{
	struct type *pt = rtype(S, p);
	struct type *e = t_ref(pt->a->a, pt->sub & REF_MUT, pt->name, NULL);
	return e2(S, IR_ELEM, e, R(p), I(i));
}

/* A ram slot of type t and its address. */
static uint32_t slot(struct sx *S, struct type *t)
{
	uint32_t s = ir_slot_new(S->ir, S->f, t, NULL);
	struct ir_insn in = insn(S, IR_ADDR);
	in.dst = nreg(S, t_ref(t, 1, S->ram, NULL));
	in.k = s;
	put(S, &in);
	return in.dst;
}

/* The shape of register r (as the function was), its parts made. */
static struct shape *parts(struct sx *S, uint32_t r)
{
	if (r >= S->nsh)
		return NULL;
	struct shape *s = &S->sh[r];
	if (s->kind == SH_NATIVE || s->done)
		return s;
	s->r = arena_alloc(S->a, s->k * sizeof *s->r);
	for (uint32_t i = 0; i < s->k; i++)
		s->r[i] = nreg(S, s->part);
	s->done = 1;
	return s;
}

static int is_vec_reg(const struct sx *S, const struct ir_opnd *o)
{
	return o->kind == IRO_REG && o->reg < S->nsh && S->f->regs[o->reg].ty &&
	       S->f->regs[o->reg].ty->kind == TY_SIMD;
}

static int rewritten(const struct sx *S, const struct ir_opnd *o)
{
	return is_vec_reg(S, o) && S->sh[o->reg].kind != SH_NATIVE;
}

/* The lanes of vector operand o (of type v) into lane registers: its own
 * for a register per lane, else through a slot. */
static void get_lanes(struct sx *S, struct ir_opnd o, const struct type *v, uint32_t *out)
{
	struct shape *s = parts(S, o.reg);
	struct type *lt = lane_type(v);
	if (s->kind == SH_SCALAR) {
		for (uint32_t i = 0; i < v->len; i++)
			out[i] = s->r[i];
		return;
	}
	uint32_t p = slot(S, (struct type *)v);
	if (s->kind == SH_NATIVE) {
		store_to(S, p, o);
	} else {
		uint32_t pv = view(S, p, s->part, s->k);
		for (uint32_t i = 0; i < s->k; i++)
			store_to(S, elem(S, pv, i), R(s->r[i]));
	}
	uint32_t lv = view(S, p, lt, v->len);
	for (uint32_t i = 0; i < v->len; i++)
		out[i] = load_from(S, elem(S, lv, i));
}

/* Lane registers into the vector register dst (of the function as it was). */
static void put_lanes(struct sx *S, uint32_t dst, const struct type *v, const uint32_t *lanes)
{
	struct shape *s = parts(S, dst);
	if (s->kind == SH_SCALAR) {
		for (uint32_t i = 0; i < v->len; i++)
			copy_into(S, s->r[i], R(lanes[i]));
		return;
	}
	uint32_t p = slot(S, (struct type *)v);
	uint32_t lv = view(S, p, lane_type(v), v->len);
	for (uint32_t i = 0; i < v->len; i++)
		store_to(S, elem(S, lv, i), R(lanes[i]));
	if (s->kind == SH_NATIVE) {
		copy_into(S, dst, R(load_from(S, p)));
	} else {
		uint32_t pv = view(S, p, s->part, s->k);
		for (uint32_t i = 0; i < s->k; i++)
			copy_into(S, s->r[i], R(load_from(S, elem(S, pv, i))));
	}
}

static int64_t ones(const struct type *t)
{
	if ((t->flags & INT_SIGNED) || t->bits == 64)
		return -1;
	return (int64_t)((UINT64_C(1) << t->bits) - 1);
}

/* r = c ? a : b, a branch: what scalar select, min and max are. */
static uint32_t pick(struct sx *S, uint32_t c, struct ir_opnd a, struct ir_opnd b, struct type *t)
{
	uint32_t r = nreg(S, t);
	copy_into(S, r, b);
	uint32_t yes = new_block(S), join = new_block(S);
	cbr(S, c, yes, join);
	S->cur = yes;
	copy_into(S, r, a);
	br(S, join);
	S->cur = join;
	return r;
}

static int ir_cmp(int op)
{
	switch (op) {
	case SIMD_EQ: return IR_EQ;
	case SIMD_NE: return IR_NE;
	case SIMD_LT: return IR_LT;
	case SIMD_LE: return IR_LE;
	case SIMD_GT: return IR_GT;
	default: return IR_GE;
	}
}

static int ir_arith(int op)
{
	switch (op) {
	case SIMD_ADD: case SIMD_REDUCE_ADD: return IR_ADD;
	case SIMD_SUB: return IR_SUB;
	case SIMD_MUL: return IR_MUL;
	case SIMD_DIV: return IR_DIV;
	case SIMD_AND: case SIMD_REDUCE_AND: return IR_AND;
	case SIMD_OR: case SIMD_REDUCE_OR: return IR_OR;
	default: return IR_XOR;
	}
}

/* in on lane registers: the scalar code of §5.3. The vector operands'
 * lanes are a, b, c; the result's lanes go to out (a vector result) or
 * *res (a scalar one). */
static void lanes_op(struct sx *S, const struct ir_insn *in, const struct type *v,
		     const uint32_t *a, const uint32_t *b, const uint32_t *c, uint32_t *out,
		     uint32_t *res)
{
	int op = (int)in->k;
	uint32_t n = v->len;
	struct type *t = v->a, *lt = lane_type(v);
	struct type *u = t_uint_bits(t->bits), *b32 = t_uint_bits(32);
	switch (op) {
	case SIMD_SPLAT:
		for (uint32_t i = 0; i < n; i++) {
			out[i] = nreg(S, t);
			copy_into(S, out[i], in->a[0]);
		}
		S->scalar_ops += n;
		return;
	case SIMD_ADD: case SIMD_SUB: case SIMD_MUL: case SIMD_DIV: case SIMD_AND: case SIMD_OR:
	case SIMD_XOR:
		for (uint32_t i = 0; i < n; i++)
			out[i] = e2(S, ir_arith(op), lt, R(a[i]), R(b[i]));
		S->scalar_ops += n;
		return;
	case SIMD_MIN: case SIMD_MAX:
		for (uint32_t i = 0; i < n; i++) {
			uint32_t k = e2(S, op == SIMD_MIN ? IR_LT : IR_GT, t_bool, R(a[i]), R(b[i]));
			out[i] = pick(S, k, R(a[i]), R(b[i]), t);
		}
		S->scalar_ops += 2 * n;
		return;
	case SIMD_NEG:
		for (uint32_t i = 0; i < n; i++)
			out[i] = e1(S, IR_NEG, t, R(a[i]));
		S->scalar_ops += n;
		return;
	case SIMD_NOT:
		for (uint32_t i = 0; i < n; i++)
			out[i] = e2(S, IR_XOR, lt, R(a[i]), I(ones(lt)));
		S->scalar_ops += n;
		return;
	case SIMD_SHL: case SIMD_SHR:
		for (uint32_t i = 0; i < n; i++)
			out[i] = e2(S, op == SIMD_SHL ? IR_SHL : IR_SHR, t, R(a[i]), in->a[1]);
		S->scalar_ops += n;
		return;
	case SIMD_EQ: case SIMD_NE: case SIMD_LT: case SIMD_LE: case SIMD_GT: case SIMD_GE:
		for (uint32_t i = 0; i < n; i++) {
			uint32_t k = e2(S, ir_cmp(op), t_bool, R(a[i]), R(b[i]));
			uint32_t x = e1(S, IR_CAST, u, R(k));
			out[i] = e2(S, IR_MUL, u, R(x), I(ones(u)));
		}
		S->scalar_ops += 3 * n;
		return;
	case SIMD_SELECT:   /* a: the mask's lanes, b and c the values' */
		for (uint32_t i = 0; i < n; i++) {
			uint32_t k = e2(S, IR_NE, t_bool, R(a[i]), I(0));
			out[i] = pick(S, k, R(b[i]), R(c[i]), t);
		}
		S->scalar_ops += 2 * n;
		return;
	case SIMD_BITS:
		for (uint32_t i = 0; i < n; i++) {
			out[i] = nreg(S, u);
			copy_into(S, out[i], R(a[i]));
		}
		return;
	case SIMD_LANE:
		*res = nreg(S, t);
		copy_into(S, *res, R(a[in->a[1].imm]));
		S->scalar_ops++;
		return;
	case SIMD_WITH_LANE:
		for (uint32_t i = 0; i < n; i++) {
			out[i] = nreg(S, t);
			copy_into(S, out[i], (int64_t)i == in->a[1].imm ? in->a[2] : R(a[i]));
		}
		S->scalar_ops++;
		return;
	case SIMD_SHUFFLE:
		for (uint32_t i = 0; i < n; i++) {
			out[i] = nreg(S, t);
			copy_into(S, out[i], R(a[in->a[1 + i].imm]));
		}
		S->scalar_ops += n;
		return;
	case SIMD_REDUCE_ADD: case SIMD_REDUCE_AND: case SIMD_REDUCE_OR: case SIMD_REDUCE_XOR: {
		uint32_t acc = a[0];
		for (uint32_t i = 1; i < n; i++)
			acc = e2(S, ir_arith(op), t, R(acc), R(a[i]));
		*res = nreg(S, t);
		copy_into(S, *res, R(acc));
		S->scalar_ops += n - 1;
		return;
	}
	case SIMD_REDUCE_MIN: case SIMD_REDUCE_MAX: {
		uint32_t acc = a[0];
		for (uint32_t i = 1; i < n; i++) {
			uint32_t k = e2(S, op == SIMD_REDUCE_MIN ? IR_LT : IR_GT, t_bool, R(a[i]), R(acc));
			acc = pick(S, k, R(a[i]), R(acc), t);
		}
		*res = acc;
		S->scalar_ops += 2 * (n - 1);
		return;
	}
	case SIMD_SUM: {
		struct type *w = rtype(S, in->dst);
		uint32_t acc = e1(S, IR_CAST, w, R(a[0]));
		for (uint32_t i = 1; i < n; i++)
			acc = e2(S, IR_ADD, w, R(acc), R(e1(S, IR_CAST, w, R(a[i]))));
		*res = acc;
		S->scalar_ops += 2 * n - 1;
		return;
	}
	case SIMD_ANY: case SIMD_ALL: {
		uint32_t acc = a[0];
		for (uint32_t i = 1; i < n; i++)
			acc = e2(S, op == SIMD_ANY ? IR_OR : IR_AND, u, R(acc), R(a[i]));
		*res = e2(S, IR_NE, t_bool, R(acc), I(0));
		S->scalar_ops += n;
		return;
	}
	case SIMD_COUNT: {
		uint32_t acc = 0;
		for (uint32_t i = 0; i < n; i++) {
			uint32_t one = e1(S, IR_CAST, b32, R(e2(S, IR_AND, u, R(a[i]), I(1))));
			acc = i ? e2(S, IR_ADD, b32, R(acc), R(one)) : one;
		}
		*res = acc;
		S->scalar_ops += 3 * n;
		return;
	}
	case SIMD_DOT_ADD:   /* a: the u32 accumulator's lanes, b and c the bytes' */
		for (uint32_t i = 0; i < n; i++) {
			uint32_t acc = a[i];
			for (uint32_t q = 0; q < 4; q++) {
				uint32_t x = e1(S, IR_CAST, b32, R(b[4 * i + q]));
				uint32_t y = e1(S, IR_CAST, b32, R(c[4 * i + q]));
				acc = e2(S, IR_ADD, b32, R(acc), R(e2(S, IR_MUL, b32, R(x), R(y))));
			}
			out[i] = acc;
		}
		S->scalar_ops += 16 * n;
		return;
	case SIMD_GATHER: {   /* in->a[0]: the base reference; a: the indices' lanes */
		struct type *pt = rtype(S, in->a[0].reg), *us = t_usize;
		type_layout(t);
		uint32_t base = e1(S, IR_CAST, us, in->a[0]);
		for (uint32_t i = 0; i < n; i++) {
			uint32_t off = e2(S, IR_MUL, us, R(e1(S, IR_CAST, us, R(a[i]))), I(t->size));
			uint32_t ad = e1(S, IR_CAST, pt, R(e2(S, IR_ADD, us, R(base), R(off))));
			out[i] = load_from(S, ad);
		}
		S->scalar_ops += 5 * n;
		return;
	}
	default:
		assert(0 && "simd: no scalar code for the operation");
	}
}

/* Is op one that works part by part on a split vector? */
static int partwise(int op)
{
	switch (op) {
	case SIMD_SPLAT: case SIMD_ADD: case SIMD_SUB: case SIMD_MUL: case SIMD_DIV: case SIMD_AND:
	case SIMD_OR: case SIMD_XOR: case SIMD_MIN: case SIMD_MAX: case SIMD_NEG: case SIMD_NOT:
	case SIMD_SHL: case SIMD_SHR: case SIMD_EQ: case SIMD_NE: case SIMD_LT: case SIMD_LE:
	case SIMD_GT: case SIMD_GE: case SIMD_SELECT: case SIMD_BITS: case SIMD_DOT_ADD:
		return 1;
	default:
		return 0;
	}
}

/* The elementwise operation a reduction combines a split vector's parts
 * with, or -1. */
static int combine_op(int op)
{
	switch (op) {
	case SIMD_REDUCE_ADD: return SIMD_ADD;
	case SIMD_REDUCE_MIN: return SIMD_MIN;
	case SIMD_REDUCE_MAX: return SIMD_MAX;
	case SIMD_REDUCE_AND: return SIMD_AND;
	case SIMD_REDUCE_OR: return SIMD_OR;
	case SIMD_REDUCE_XOR: return SIMD_XOR;
	case SIMD_ANY: return SIMD_OR;
	case SIMD_ALL: return SIMD_AND;
	default: return -1;
	}
}

/* The register of part j of vector operand o (as the function was). */
static struct ir_opnd part_of(struct sx *S, struct ir_opnd o, uint32_t j)
{
	struct shape *s = parts(S, o.reg);
	return s->kind == SH_NATIVE ? o : R(s->r[j]);
}

/* A split vector's instruction, part by part (§5.2); 0, or -1 when it
 * cannot be (a shuffle across parts). */
static int split_op(struct sx *S, const struct ir_insn *in, const struct type *v, struct shape *vs)
{
	int op = (int)in->k;
	uint32_t k = vs->k, lp = v->len / k;
	struct type *part = vs->part;
	if (partwise(op)) {
		struct shape *ds = parts(S, in->dst);
		if (op == SIMD_SPLAT) {   /* every part the same: one splat, copies of it */
			simd_into(S, op, ds->r[0], ds->part, in->a, in->n);
			for (uint32_t j = 1; j < k; j++)
				copy_into(S, ds->r[j], R(ds->r[0]));
			return 0;
		}
		for (uint32_t j = 0; j < k; j++) {
			struct ir_opnd o[3];
			for (uint32_t q = 0; q < in->n; q++)
				o[q] = is_vec_reg(S, &in->a[q]) ? part_of(S, in->a[q], j) : in->a[q];
			simd_into(S, op, ds->r[j], ds->part, o, in->n);
		}
		return 0;
	}
	int cop = combine_op(op);
	if (cop >= 0) {
		struct ir_opnd acc = part_of(S, in->a[0], 0);
		for (uint32_t j = 1; j < k; j++) {
			struct ir_opnd o[2] = {acc, part_of(S, in->a[0], j)};
			acc = R(simd_e(S, cop, part, o, 2));
		}
		simd_into(S, op, in->dst, NULL, &acc, 1);
		return 0;
	}
	if (op == SIMD_SUM || op == SIMD_COUNT) {
		struct type *rt = rtype(S, in->dst);
		uint32_t acc = 0;
		for (uint32_t j = 0; j < k; j++) {
			struct ir_opnd o = part_of(S, in->a[0], j);
			uint32_t r = simd_e(S, op, rt, &o, 1);
			acc = j ? e2(S, IR_ADD, rt, R(acc), R(r)) : r;
		}
		copy_into(S, in->dst, R(acc));
		return 0;
	}
	if (op == SIMD_LANE) {
		uint32_t i = (uint32_t)in->a[1].imm;
		struct ir_opnd o[2] = {part_of(S, in->a[0], i / lp), I(i % lp)};
		simd_into(S, op, in->dst, NULL, o, 2);
		return 0;
	}
	if (op == SIMD_WITH_LANE) {
		uint32_t i = (uint32_t)in->a[1].imm;
		struct shape *ds = parts(S, in->dst);
		for (uint32_t j = 0; j < k; j++) {
			struct ir_opnd src = part_of(S, in->a[0], j);
			if (j == i / lp) {
				struct ir_opnd o[3] = {src, I(i % lp), in->a[2]};
				src = R(simd_e(S, op, part, o, 3));
			}
			copy_into(S, ds->r[j], src);
		}
		return 0;
	}
	if (op == SIMD_SHUFFLE) {   /* each output part from one input part */
		for (uint32_t j = 0; j < k; j++)
			for (uint32_t i = 0; i < lp; i++)
				if (in->a[1 + j * lp + i].imm / lp != in->a[1 + j * lp].imm / lp)
					return -1;
		struct shape *ds = parts(S, in->dst);
		for (uint32_t j = 0; j < k; j++) {
			struct ir_opnd o[33];
			o[0] = part_of(S, in->a[0], (uint32_t)(in->a[1 + j * lp].imm / lp));
			for (uint32_t i = 0; i < lp; i++)
				o[1 + i] = I(in->a[1 + j * lp + i].imm % lp);
			simd_into(S, op, ds->r[j], part, o, 1 + lp);
		}
		return 0;
	}
	return -1;
}

/* Can op be done on the parts of the split vector v (§5.2)? */
static int split_ok(const struct sx *S, const struct ir_insn *in, const struct shape *vs)
{
	int op = (int)in->k;
	if (!has(S->arch, S->feats, op, vs->part))
		return 0;
	int cop = combine_op(op);
	if (cop >= 0 && !has(S->arch, S->feats, cop, vs->part))
		return 0;
	if (op == SIMD_GATHER)
		return 0;
	/* every vector operand and the result split alike */
	for (uint32_t q = 0; q < in->n; q++)
		if (is_vec_reg(S, &in->a[q]) && (S->sh[in->a[q].reg].kind != SH_SPLIT ||
						 S->sh[in->a[q].reg].k != vs->k))
			return 0;
	if (in->dst != IR_NONE && in->dst < S->nsh && rtype(S, in->dst)->kind == TY_SIMD &&
	    (S->sh[in->dst].kind != SH_SPLIT || S->sh[in->dst].k != vs->k))
		return 0;
	return 1;
}

/* The vector type an instruction is about: its first vector operand's, or
 * its result's (splat, gather). */
static const struct type *main_vec(const struct sx *S, const struct ir_insn *in)
{
	if (in->k == SIMD_SPLAT || in->k == SIMD_GATHER)
		return rtype(S, in->dst);
	return rtype(S, in->a[0].reg);
}

/* d's part j: from the part of a that holds its lanes (§5.2). parts_of
 * gives the operand registers when S is set. */
static int conv_plan(int arch, uint32_t f, const struct type *d, const struct type *a,
		     struct sx *S, const struct ir_insn *in, uint32_t sh)
{
	struct type *dp = part_type(arch, f, d), *ap = part_type(arch, f, a);
	if (!dp || !ap || d->len != a->len)
		return 0;
	uint32_t kd = d->len / dp->len, ka = a->len / ap->len, dl = dp->len, sl = ap->len;
	for (int pass = 0; pass < (S ? 2 : 1); pass++)
		for (uint32_t j = 0; j < kd; j++) {
			int form;
			uint32_t src = j * dl / sl, off = 0;
			if (dl <= sl) {
				off = j * dl % sl;
				form = off == 0 && dl == sl ? 0 : 1;
			} else if (dl == 2 * sl) {
				form = 2;
			} else {
				return 0;
			}
			if (pass == 0) {
				if (!has_conv(arch, f, dp, ap, form, off, sh) || src + (form == 2) >= ka)
					return 0;
				continue;
			}
			struct ir_opnd o[3];
			uint32_t n = 1;
			int widen = d->a->bits > a->a->bits;
			o[0] = part_of(S, in->a[0], src);
			if (form == 1 || (sh && widen)) {
				o[1] = I(off);
				n = 2;
			} else if (form == 2) {
				o[1] = part_of(S, in->a[0], src + 1);
				n = 2;
			}
			if (sh)
				o[n++] = I(sh);
			struct shape *ds = parts(S, in->dst);
			simd_into(S, SIMD_CONVERT, ds->kind == SH_NATIVE ? in->dst : ds->r[j], dp, o, n);
		}
	return 1;
}

/* simd.addw (§4.2) part by part: d's part j plus the narrow part of x
 * that holds its lanes widened (a convert's widening forms, §5.4). */
static int addw_plan(int arch, uint32_t f, const struct type *d, const struct type *x,
		     struct sx *S, const struct ir_insn *in)
{
	struct type *dp = part_type(arch, f, d), *xp = part_type(arch, f, x);
	if (!dp || !xp || d->len != x->len || d->a->bits != 2 * x->a->bits || d->a->kind != TY_INT ||
	    x->a->kind != TY_INT)
		return 0;
	uint32_t kd = d->len / dp->len, dl = dp->len, sl = xp->len;
	if (dl > sl)
		return 0;
	for (int pass = 0; pass < (S ? 2 : 1); pass++)
		for (uint32_t j = 0; j < kd; j++) {
			uint32_t src = j * dl / sl, off = j * dl % sl;
			int form = off == 0 && dl == sl ? 0 : 1;
			if (pass == 0) {
				if (!has_conv(arch, f, dp, xp, form, off, 0))
					return 0;
				continue;
			}
			struct shape *ds = parts(S, in->dst);
			struct ir_opnd a0 = part_of(S, in->a[0], j);
			struct ir_opnd a1 = part_of(S, in->a[1], src);
			struct ir_opnd o[3] = {a0, a1, I(off)};
			simd_into(S, SIMD_ADDW, ds->kind == SH_NATIVE ? in->dst : ds->r[j], dp, o,
				  form == 0 ? 2 : 3);
		}
	return 1;
}

static void addw_insn(struct sx *S, const struct ir_insn *in)
{
	const struct type *d = rtype(S, in->dst), *x = rtype(S, in->a[1].reg);
	if (in->n == 2 && S->sh[in->dst].kind != SH_SCALAR && S->sh[in->a[1].reg].kind != SH_SCALAR &&
	    addw_plan(S->arch, S->feats, d, x, NULL, NULL)) {
		addw_plan(S->arch, S->feats, d, x, S, in);
		return;
	}
	if (in->n != 2) {   /* a part's form, made here */
		put(S, in);
		return;
	}
	S->vector_ops++;
	if (S->sh[in->dst].kind != SH_SCALAR) {
		char why[200];
		S->fallbacks++;
		note(S->ir, S->f->name, "addw of %s falls back to scalar code (%s)", tys(d),
		     lacks(S->arch, S->feats, SIMD_ADDW, d, why, sizeof why));
	}
	uint32_t acc[64], xl[64], out[64];
	get_lanes(S, in->a[0], d, acc);
	get_lanes(S, in->a[1], x, xl);
	for (uint32_t i = 0; i < d->len; i++)
		out[i] = e2(S, IR_ADD, lane_type(d), R(acc[i]), R(e1(S, IR_CAST, lane_type(d), R(xl[i]))));
	S->scalar_ops += 2 * d->len;
	put_lanes(S, in->dst, d, out);
}

/* simd.convert (§4.2): native, part by part, or a cast per lane. */
static void convert_insn(struct sx *S, const struct ir_insn *in)
{
	const struct type *d = rtype(S, in->dst), *a = rtype(S, in->a[0].reg);
	/* the whole vector: convert(a), or the stage vectorize's convert(a, 0,
	 * sh) of a widening and convert(a, sh) of a narrowing (§4.2) */
	int widen = d->a->bits > a->a->bits;
	int whole = in->n == 1 || (widen && in->n == 3 && in->a[1].imm == 0 && d->len == a->len) ||
		    (!widen && in->n == 2 && in->a[1].kind == IRO_IMM);
	uint32_t sh = widen && in->n == 3 ? (uint32_t)in->a[2].imm
		: !widen && in->n == 2 && in->a[1].kind == IRO_IMM ? (uint32_t)in->a[1].imm : 0;
	if (whole && S->sh[in->dst].kind != SH_SCALAR && S->sh[in->a[0].reg].kind != SH_SCALAR &&
	    conv_plan(S->arch, S->feats, d, a, NULL, NULL, sh)) {
		conv_plan(S->arch, S->feats, d, a, S, in, sh);
		return;
	}
	if (!whole) {   /* a part's form, made here: not seen again */
		put(S, in);
		return;
	}
	S->vector_ops++;
	if (S->sh[in->dst].kind != SH_SCALAR || S->sh[in->a[0].reg].kind != SH_SCALAR) {
		char why[200];
		S->fallbacks++;
		note(S->ir, S->f->name, "convert of %s falls back to scalar code (%s)", tys(a),
		     lacks(S->arch, S->feats, SIMD_CONVERT, d, why, sizeof why));
	}
	uint32_t lanes[64], out[64];
	get_lanes(S, in->a[0], a, lanes);
	for (uint32_t i = 0; i < d->len; i++) {
		uint32_t x = lanes[i];
		if (sh && !widen)
			x = e2(S, IR_SHR, lane_type(a), R(x), I(sh));
		out[i] = e1(S, IR_CAST, lane_type(d), R(x));
		if (sh && widen)
			out[i] = e2(S, IR_SHL, lane_type(d), R(out[i]), I(sh));
	}
	S->scalar_ops += d->len * (sh ? 2 : 1);
	put_lanes(S, in->dst, d, out);
}

static void simd_insn(struct sx *S, const struct ir_insn *in)
{
	if (in->k == SIMD_CONVERT) {
		convert_insn(S, in);
		return;
	}
	if (in->k == SIMD_ADDW) {
		addw_insn(S, in);
		return;
	}
	const struct type *v = main_vec(S, in);
	int op = (int)in->k;
	struct shape vs = shape_of(S, v);
	char why[200];
	/* native, and every vector of the instruction native too */
	int all_native = 1;
	for (uint32_t q = 0; q < in->n; q++)
		all_native &= !rewritten(S, &in->a[q]);
	if (in->dst != IR_NONE && in->dst < S->nsh && rtype(S, in->dst)->kind == TY_SIMD)
		all_native &= S->sh[in->dst].kind == SH_NATIVE;
	if (vs.kind == SH_NATIVE && all_native && has(S->arch, S->feats, op, v)) {
		put(S, in);
		return;
	}
	if (vs.kind == SH_SPLIT && split_ok(S, in, &vs) && split_op(S, in, v, &vs) == 0)
		return;
	/* the scalar code, per lane (§5.3) */
	S->vector_ops++;
	if (vs.kind != SH_SCALAR) {
		S->fallbacks++;
		note(S->ir, S->f->name, "%s of %s falls back to scalar code (%s)", simd_op_name(op),
		     tys(v), lacks(S->arch, S->feats, op, vs.kind == SH_SPLIT ? vs.part : v, why,
				  sizeof why));
	}
	uint32_t a[64], b[64], c[64], out[64], res = IR_NONE;
	uint32_t *ls[3] = {a, b, c}, nl = 0;
	for (uint32_t q = 0; q < in->n && nl < 3; q++)
		if (is_vec_reg(S, &in->a[q]))
			get_lanes(S, in->a[q], rtype(S, in->a[q].reg), ls[nl++]);
	lanes_op(S, in, v, a, b, c, out, &res);
	if (in->dst == IR_NONE)
		return;
	struct type *dt = rtype(S, in->dst);
	if (dt->kind == TY_SIMD)
		put_lanes(S, in->dst, dt, out);
	else
		copy_into(S, in->dst, R(res));
}

/* copy, load, store of a rewritten vector: a part each, a lane each. */
static int move_insn(struct sx *S, const struct ir_insn *in)
{
	if (in->op == IR_COPY && in->dst < S->nsh && S->sh[in->dst].kind != SH_NATIVE &&
	    rtype(S, in->dst)->kind == TY_SIMD) {
		struct shape *d = parts(S, in->dst), *s = parts(S, in->a[0].reg);
		for (uint32_t j = 0; j < d->k; j++)
			copy_into(S, d->r[j], R(s->r[j]));
		return 1;
	}
	if (in->op == IR_LOAD && in->dst < S->nsh && rtype(S, in->dst)->kind == TY_SIMD &&
	    S->sh[in->dst].kind != SH_NATIVE) {
		struct shape *d = parts(S, in->dst);
		uint32_t pv = d->kind == SH_SCALAR ? view(S, in->a[0].reg, d->part, d->k) : IR_NONE;
		for (uint32_t j = 0; j < d->k; j++) {
			if (d->kind == SH_SPLIT && in->space != IRS_IO) {   /* a part at its offset */
				struct ir_opnd o[2] = {in->a[0], I(j * vec_bytes(d->part))};
				simd_into(S, SIMD_LOAD, d->r[j], d->part, o, 2);
				continue;
			}
			if (pv == IR_NONE)
				pv = view(S, in->a[0].reg, d->part, d->k);
			struct ir_insn ld = insn(S, IR_LOAD);
			struct ir_opnd o = R(elem(S, pv, j));
			ld.space = in->space;
			ld.dst = d->r[j];
			ld.a = &o;
			ld.n = 1;
			put(S, &ld);
		}
		return 1;
	}
	if (in->op == IR_FILL && in->n == 2 && rewritten(S, &in->a[1])) {
		/* Store one split value as an array of parts. Repeating that
		 * aggregate has exactly the original vector array's layout. */
		struct shape *s = parts(S, in->a[1].reg);
		struct type *one = t_array(s->part, ARR_FIXED, s->k, NULL);
		uint32_t src = slot(S, one);
		for (uint32_t j = 0; j < s->k; j++)
			store_to(S, elem(S, src, j), R(s->r[j]));
		uint32_t dest = view(S, in->a[0].reg, one, in->ty->len);
		struct ir_opnd o[2] = {R(dest), R(src)};
		struct ir_insn fill = *in;
		fill.ty = rtype(S, dest)->a;
		fill.a = o;
		put(S, &fill);
		return 1;
	}
	if (in->op == IR_STORE && in->n == 2 && rewritten(S, &in->a[1])) {
		struct shape *s = parts(S, in->a[1].reg);
		if (s->kind == SH_SPLIT && in->space != IRS_IO) {
			for (uint32_t j = 0; j < s->k; j++) {
				struct ir_opnd o[3] = {in->a[0], I(j * vec_bytes(s->part)), R(s->r[j])};
				simd_into(S, SIMD_STORE, IR_NONE, NULL, o, 3);
			}
			return 1;
		}
		uint32_t pv = view(S, in->a[0].reg, s->part, s->k);
		for (uint32_t j = 0; j < s->k; j++)
			store_to(S, elem(S, pv, j), R(s->r[j]));
		return 1;
	}
	return 0;
}

/* A load or store (ram, or the mapped memory of a host's views: std.gpu's
 * buffers, docs/gpu.md §11) of a native vector through a register: on a
 * host, the backends make every vector access a simd.load or simd.store, whole
 * or a part, so that their folds of the address apply alike (§5.2, §6, §7). */
static int native_access(const struct sx *S, const struct ir_insn *in)
{
	if (S->arch == SIMD_ARCH_NONE || (in->space != IRS_RAM && in->space != IRS_MAPPED) || in->n < 1 ||
	    in->a[0].kind != IRO_REG)
		return 0;
	const struct type *pt = S->f->regs[in->a[0].reg].ty;
	if (!pt || pt->kind != TY_REF || !pt->a || pt->a->kind != TY_SIMD)
		return 0;
	if (in->op == IR_LOAD)
		return in->dst != IR_NONE && in->dst < S->nsh && S->sh[in->dst].kind == SH_NATIVE &&
		       S->f->regs[in->dst].ty == pt->a;
	if (in->op == IR_STORE)
		return in->n == 2 && in->a[1].kind == IRO_REG && in->a[1].reg < S->nsh &&
		       S->sh[in->a[1].reg].kind == SH_NATIVE && S->f->regs[in->a[1].reg].ty == pt->a;
	return 0;
}

/* ---- calls through memory (§4.3) ----------------------------------------- */

static int conv_type(const struct ir_program *ir, int arch, const struct type *t)
{
	return t && t->kind == TY_SIMD && !simd_native(arch, simd_baseline(ir->p), t);
}

/* Renames every register r of f to r + 1 and makes register 0 a new one
 * of type t: room for an sret parameter. */
static void shift_regs(struct ir_program *ir, struct ir_func *f, struct type *t)
{
	struct ir_reg *nr = arena_alloc(&ir->a, (f->nregs + 1) * sizeof *nr);
	nr[0].ty = t;
	nr[0].name = "ret";
	memcpy(nr + 1, f->regs, f->nregs * sizeof *nr);
	f->regs = nr;
	f->nregs++;
	f->capregs = f->nregs;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE)
				in->dst++;
			if (in->sret != IR_NONE)
				in->sret++;
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG)
					in->a[k].reg++;
		}
	uint8_t *bv = arena_alloc(&ir->a, f->nparams + 2);
	memset(bv, 0, f->nparams + 2);
	if (f->byval)
		memcpy(bv + 1, f->byval, f->nparams);
	f->byval = bv;
	f->nparams++;
	f->sret = 1;
}

/* Inserts insns at the head of f's entry block. */
static void prepend(struct ir_program *ir, struct ir_func *f, const struct ir_insn *ins, uint32_t n)
{
	struct ir_block *bb = &f->blocks[0];
	struct ir_insn *old = bb->ins;
	uint32_t on = bb->n;
	bb->ins = NULL;
	bb->n = bb->cap = 0;
	for (uint32_t i = 0; i < n; i++)
		ir_append(ir, f, 0, &ins[i]);
	for (uint32_t i = 0; i < on; i++)
		ir_append(ir, f, 0, &old[i]);
}

/* A vector parameter or result the baseline holds in no register: byval
 * and sret (§4.3). Records in conv[] which parameters (by original index)
 * changed; returns whether anything did. */
static int convert_sig(struct ir_program *ir, struct ir_func *f, int arch)
{
	int changed = 0;
	const char *ram = intern_cstr(&ir->p->names, "ram");
	if (conv_type(ir, arch, f->ret)) {
		struct type *rt = f->ret;
		shift_regs(ir, f, t_ref(rt, 1, ram, NULL));
		for (uint32_t b = 0; b < f->nblocks; b++) {
			struct ir_block *bb = &f->blocks[b];
			struct ir_insn *last = bb->n ? &bb->ins[bb->n - 1] : NULL;
			if (!last || last->op != IR_RET || last->n != 1)
				continue;
			struct ir_insn st;
			memset(&st, 0, sizeof st);
			struct ir_opnd o[2] = {{IRO_REG, 0, 0}, last->a[0]};
			st.op = IR_STORE;
			st.space = IRS_RAM;
			st.dst = st.sret = IR_NONE;
			st.a = o;
			st.n = 2;
			st.sp = last->sp;
			struct ir_insn ret = *last;
			ret.n = 0;
			ret.a = NULL;
			bb->n--;
			ir_append(ir, f, b, &st);
			ir_append(ir, f, b, &ret);
		}
		changed = 1;
	}
	struct ir_insn pre[IR_MAX_ARGS];
	struct ir_opnd po[IR_MAX_ARGS];
	uint32_t npre = 0;
	for (uint32_t p = f->sret ? 1 : 0; p < f->nparams; p++) {
		struct type *pt = f->regs[p].ty;
		if (!conv_type(ir, arch, pt) || f->byval[p])
			continue;
		/* %n: V = load %p, and every use of p is n's */
		uint32_t n = ir_reg_new(ir, f, pt, f->regs[p].name);
		f->regs[p].ty = t_ref(pt, 1, ram, NULL);
		f->byval[p] = 1;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				struct ir_insn *in = &f->blocks[b].ins[i];
				if (in->dst == p)
					in->dst = n;
				for (uint32_t k = 0; k < in->n; k++)
					if (in->a[k].kind == IRO_REG && in->a[k].reg == p)
						in->a[k].reg = n;
			}
		struct ir_insn *ld = &pre[npre];
		memset(ld, 0, sizeof *ld);
		ld->op = IR_LOAD;
		ld->space = IRS_RAM;
		ld->dst = n;
		ld->sret = IR_NONE;
		po[npre] = (struct ir_opnd){IRO_REG, p, 0};
		ld->a = &po[npre];
		ld->n = 1;
		ld->sp = f->sp;
		npre++;
		changed = 1;
	}
	if (npre && f->nblocks)
		prepend(ir, f, pre, npre);
	return changed;
}

/* Rewrites the calls in f of the functions whose signatures changed:
 * vector arguments stored to a slot whose address is passed, a vector
 * result read back from the slot sret names. */
static void convert_calls(struct ir_program *ir, struct ir_func *f, const uint8_t *changed)
{
	const char *ram = intern_cstr(&ir->p->names, "ram");
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		int any = 0;
		for (uint32_t i = 0; i < bb->n && !any; i++) {
			const struct ir_insn *in = &bb->ins[i];
			any = (in->op == IR_CALL || (in->op == IR_INTRINSIC && in->aux == IRI_CALL_PTR)) &&
			      in->callee && changed[in->callee->mark];
		}
		if (!any)
			continue;
		struct ir_insn *orig = bb->ins;
		uint32_t on = bb->n;
		bb->ins = NULL;
		bb->n = bb->cap = 0;
		for (uint32_t i = 0; i < on; i++) {
			struct ir_insn in = orig[i];
			int call = in.op == IR_CALL || (in.op == IR_INTRINSIC && in.aux == IRI_CALL_PTR);
			if (!call || !in.callee || !changed[in.callee->mark]) {
				ir_append(ir, f, b, &in);
				continue;
			}
			struct ir_func *g = in.callee;
			uint32_t first = in.op == IR_CALL ? 0 : 1;   /* call_ptr: the pointer first */
			struct ir_opnd o[IR_MAX_ARGS + 1];
			memcpy(o, in.a, in.n * sizeof *o);
			for (uint32_t k = first; k < in.n; k++) {
				uint32_t p = k - first + (g->sret ? 1 : 0);
				if (!g->byval[p] || o[k].kind != IRO_REG)
					continue;
				struct type *vt = f->regs[o[k].reg].ty;
				if (vt->kind != TY_SIMD)
					continue;   /* an aggregate's address already */
				uint32_t s = ir_slot_new(ir, f, vt, NULL);
				struct ir_insn ad;
				memset(&ad, 0, sizeof ad);
				ad.op = IR_ADDR;
				ad.dst = ir_reg_new(ir, f, t_ref(vt, 1, ram, NULL), NULL);
				ad.sret = IR_NONE;
				ad.k = s;
				ad.sp = in.sp;
				ir_append(ir, f, b, &ad);
				struct ir_insn st = ad;
				struct ir_opnd so[2] = {{IRO_REG, ad.dst, 0}, o[k]};
				st.op = IR_STORE;
				st.space = IRS_RAM;
				st.dst = IR_NONE;
				st.a = so;
				st.n = 2;
				ir_append(ir, f, b, &st);
				o[k] = (struct ir_opnd){IRO_REG, ad.dst, 0};
			}
			in.a = o;
			uint32_t res = IR_NONE, addr = IR_NONE;
			if (g->sret && in.sret == IR_NONE && in.dst != IR_NONE &&
			    f->regs[in.dst].ty->kind == TY_SIMD) {
				struct type *vt = f->regs[in.dst].ty;
				uint32_t s = ir_slot_new(ir, f, vt, NULL);
				struct ir_insn ad;
				memset(&ad, 0, sizeof ad);
				ad.op = IR_ADDR;
				ad.dst = addr = ir_reg_new(ir, f, t_ref(vt, 1, ram, NULL), NULL);
				ad.sret = IR_NONE;
				ad.k = s;
				ad.sp = in.sp;
				ir_append(ir, f, b, &ad);
				res = in.dst;
				in.dst = IR_NONE;
				in.sret = addr;
			}
			ir_append(ir, f, b, &in);
			if (res != IR_NONE) {
				struct ir_insn ld;
				memset(&ld, 0, sizeof ld);
				struct ir_opnd lo = {IRO_REG, addr, 0};
				ld.op = IR_LOAD;
				ld.space = IRS_RAM;
				ld.dst = res;
				ld.sret = IR_NONE;
				ld.a = &lo;
				ld.n = 1;
				ld.sp = in.sp;
				ir_append(ir, f, b, &ld);
			}
		}
	}
}

/* ---- the stage ------------------------------------------------------------ */

static int has_simd(const struct ir_func *f)
{
	for (uint32_t r = 0; r < f->nregs; r++)
		if (f->regs[r].ty && f->regs[r].ty->kind == TY_SIMD)
			return 1;
	return 0;
}

static void rewrite_fn(struct ir_program *ir, struct ir_func *f, int arch, arena *a)
{
	struct sx S;
	memset(&S, 0, sizeof S);
	S.ir = ir;
	S.f = f;
	S.arch = arch;
	S.feats = implied(arch, simd_baseline(ir->p) | f->feats);
	if (arch == SIMD_ARCH_NONE)
		S.feats = 0;
	S.a = a;
	S.ram = intern_cstr(&ir->p->names, "ram");
	S.nsh = f->nregs;
	S.sh = arena_alloc(a, (S.nsh + 1) * sizeof *S.sh);
	int any = 0;
	for (uint32_t r = 0; r < S.nsh; r++) {
		struct type *t = f->regs[r].ty;
		if (t && t->kind == TY_SIMD) {
			S.sh[r] = shape_of(&S, t);
			if (S.sh[r].kind != SH_NATIVE)
				any = 1;
		} else {
			S.sh[r].kind = SH_NATIVE;
		}
	}
	/* the shapes it rewrites, once per type */
	for (uint32_t r = 0; r < S.nsh; r++) {
		struct type *t = f->regs[r].ty;
		if (!t || t->kind != TY_SIMD || S.sh[r].kind == SH_NATIVE)
			continue;
		char tb[64];
		snprintf(tb, sizeof tb, "%s", tys(S.sh[r].part));
		if (S.sh[r].kind == SH_SPLIT)
			note(ir, f->name, "%s is %u x %s (%s's registers are %u bytes)", tys(t), S.sh[r].k,
			     tb, arch == SIMD_ARCH_WASM32 ? "simd128" : arch == SIMD_ARCH_AARCH64 ? "NEON" : (S.feats & (1u << SIMD_F_AVX2))
			     ? "AVX2" : "SSE", part_width(arch, S.feats, vec_bytes(t)));
		else
			note(ir, f->name, "%s falls back to scalar code (%s): a register and an "
			     "operation per lane", tys(t), arch == SIMD_ARCH_NONE
			     ? (ir->p->manifest ? "the part has no SIMD table" : "no SIMD table")
			     : "no register that size");
	}
	uint32_t nb = f->nblocks;
	for (uint32_t b = 0; b < nb; b++) {
		struct ir_insn *orig = f->blocks[b].ins;
		uint32_t on = f->blocks[b].n;
		int touch = 0;
		for (uint32_t i = 0; i < on && !touch; i++)
			touch = (orig[i].op == IR_INTRINSIC && orig[i].aux == IRI_SIMD) ||
				native_access(&S, &orig[i]);
		if (!touch && !any)
			continue;
		f->blocks[b].ins = NULL;
		f->blocks[b].n = f->blocks[b].cap = 0;
		S.cur = b;
		for (uint32_t i = 0; i < on; i++) {
			const struct ir_insn *in = &orig[i];
			S.sp = in->sp;
			if (in->op == IR_INTRINSIC && in->aux == IRI_SIMD) {
				simd_insn(&S, in);
				continue;
			}
			if (any && move_insn(&S, in))
				continue;
			if (native_access(&S, in)) {   /* simd.load or simd.store of the whole (§5.2) */
				if (in->op == IR_LOAD) {
					struct ir_opnd o[2] = {in->a[0], I(0)};
					simd_into(&S, SIMD_LOAD, in->dst, NULL, o, 2);
				} else {
					struct ir_opnd o[3] = {in->a[0], I(0), in->a[1]};
					simd_into(&S, SIMD_STORE, IR_NONE, NULL, o, 3);
				}
				continue;
			}
			int bad = in->dst != IR_NONE && in->dst < S.nsh && S.sh[in->dst].kind != SH_NATIVE &&
				  f->regs[in->dst].ty && f->regs[in->dst].ty->kind == TY_SIMD;
			for (uint32_t k = 0; k < in->n; k++)
				bad |= rewritten(&S, &in->a[k]);
			if (bad) {
				char buf[200];
				error_at(in->sp, "internal error: the stage simd cannot rewrite '%s' of a "
					 "vector it splits", ir_insn_str(f, in, buf, sizeof buf));
			}
			put(&S, in);
		}
	}
	if (S.fallbacks || S.scalar_ops)
		note(ir, f->name, "%u vector operation%s in scalar code: %u scalar operations",
		     S.vector_ops, S.vector_ops == 1 ? "" : "s", S.scalar_ops);
	if (f->nblocks != nb)
		ir_prune(ir, f);
}

int pass_simd(struct ir_program *ir)
{
	int arch = simd_target_arch(ir->p);
	arena a = {0};
	uint8_t *changed = arena_alloc(&a, ir->nfuncs + 1);
	int anyconv = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		f->mark = i;
		changed[i] = 0;
		if (!(f->flags & IRF_LOWERED) || (f->flags & IRF_EXTERN))
			continue;
		if (has_simd(f) || conv_type(ir, arch, f->ret))
			anyconv |= changed[i] = (uint8_t)convert_sig(ir, f, arch);
	}
	for (uint32_t i = 0; anyconv && i < ir->nfuncs; i++)
		if ((ir->funcs[i]->flags & IRF_LOWERED) && ir->funcs[i]->nblocks)
			convert_calls(ir, ir->funcs[i], changed);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if ((f->flags & IRF_LOWERED) && f->nblocks && has_simd(f))
			rewrite_fn(ir, f, arch, &a);
	}
	arena_free(&a);
	if (ir->log)
		simd_print_why(ir, NULL, ir->log);
	return 0;
}

/* Is fn the function name names, a #[dispatch] body of it, or one the
 * inliner copied name into? */
static int why_match(const struct ir_program *ir, const char *fn, const char *name)
{
	size_t n = strlen(name);
	if (!strcmp(fn, name) || (strncmp(fn, name, n) == 0 && fn[n] == '['))
		return 1;
	for (uint32_t i = 0; i < ir->ninlined; i++)
		if (!strcmp(ir->inlined[i].name, name))
			for (uint32_t k = 0; k < ir->inlined[i].ninto; k++)
				if (!strcmp(ir->inlined[i].into[k], fn))
					return 1;
	return 0;
}

void simd_print_why(const struct ir_program *ir, const char *name, FILE *out)
{
	for (uint32_t i = 0; i < ir->nsimd_notes; i++) {
		const char *fn = ir->simd_notes[i].fn;
		if (name && !why_match(ir, fn, name))
			continue;
		fprintf(out, "simd: %s: %s\n", fn, ir->simd_notes[i].text);
	}
}

/* ---- the front end's checks (§8, §9) -------------------------------------- */

static struct node *dispatch_attr(const struct node *fn)
{
	for (uint32_t i = 0; fn && fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == ATTR_DISPATCH + 1)
			return fn->attrs->list[i];
	return NULL;
}

static void check_dispatch(const struct program *p, struct node *fn, int arch)
{
	struct node *a = dispatch_attr(fn);
	if (!a)
		return;
	if (arch == SIMD_ARCH_NONE) {
		error_at(a->nsp, "#[dispatch] is for a host: a part's features are its manifest's, "
			 "known when it is built (docs/stdlib.md)");
		return;
	}
	if (fn->a || (fn->flags & (NF_ASYNC | NF_EXTERN)) || !fn->c) {
		error_at(a->nsp, "#[dispatch] compiles a body per feature: '%s' must be a plain function "
			 "with a body, not generic, async or extern", fn->name);
		return;
	}
	for (uint32_t i = 0; fn->attrs && i < fn->attrs->n; i++) {
		int op = fn->attrs->list[i]->op;
		if (op == ATTR_ISR + 1 || op == ATTR_C_CALLBACK + 1) {
			error_at(a->nsp, "#[dispatch] on an %s: its callers reach it directly",
				 op == ATTR_ISR + 1 ? "#[isr]" : "#[c_callback]");
			return;
		}
	}
	int last = -1, ok = 1;
	for (uint32_t i = 0; i < a->n; i++) {
		struct node *f = a->list[i];
		int bit, fa = f->kind == N_IDENT ? simd_feature(f->name, &bit) : SIMD_ARCH_NONE;
		if (fa == SIMD_ARCH_NONE) {
			error_at(f->sp, "unknown CPU feature '%s' in #[dispatch]; the features are %s",
				 f->kind == N_IDENT ? f->name : "?", simd_feature_list());
			ok = 0;
			continue;
		}
		if (fa == arch)
			last = bit;
	}
	/* WebAssembly features are fixed at module validation. A portable
	 * #[dispatch] function can always use its ordinary body here. */
	if (ok && last != 0 && arch != SIMD_ARCH_WASM32)
		error_at(a->nsp, "#[dispatch] on %s needs its baseline %s as the last of its %s features, "
			 "the body every CPU can run", p->host_mf->name, simd_feature_name(arch, 0),
			 simd_arch_name(arch));
}

int simd_check(struct program *p)
{
	int before = diag_error_count();
	int arch = simd_target_arch(p);
	p->cpu_feats = 0;
	for (uint32_t i = 0; i < p->ncpu_req; i++) {
		int bit, fa = simd_feature(p->cpu_req[i], &bit);
		if (arch == SIMD_ARCH_NONE)
			error_at(p->cpu_req_sp[i], "cpu.require is for a host: a part's features are its "
				 "manifest's, known when it is built (docs/stdlib.md)");
		else if (fa == SIMD_ARCH_WASM32 && arch == fa && p->wasm_scalar)
			error_at(p->cpu_req_sp[i], "cpu.require(simd128) conflicts with --no-simd");
		else if (fa != arch)
			error_at(p->cpu_req_sp[i], "cpu.require(%s): %s is %s; %s is an %s feature",
				 p->cpu_req[i], p->host_mf->name, simd_arch_name(arch), p->cpu_req[i],
				 simd_arch_name(fa));
		else
			p->cpu_feats |= 1u << bit;
	}
	for (uint32_t m = 0; m < p->nmods; m++) {
		struct module *mod = p->mods[m];
		for (uint32_t f = 0; f < mod->nfiles; f++) {
			struct node *root = mod->files[f].root;
			for (uint32_t i = 0; root && i < root->n; i++)
				if (root->list[i]->kind == N_FN)
					check_dispatch(p, root->list[i], arch);
		}
	}
	return diag_error_count() - before;
}
