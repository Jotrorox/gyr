/* Scalar instruction selection. Narrow integers are always canonical
 * i32 values, sign- or zero-extended from their declared width. */
#include "wasm_impl.h"

#include <stdlib.h>

void w_const(struct w_gen *g, uint8_t t, uint64_t bits)
{
	switch (t) {
	case W_I64: w_emit(g, W_I64_CONST, bits); break;
	case W_F32: w_emit(g, W_F32_CONST, (uint32_t)bits); break;
	case W_F64: w_emit(g, W_F64_CONST, bits); break;
	default: w_i32(g, (uint32_t)bits); break;
	}
}

void w_value(struct w_gen *g, struct ir_opnd a, struct type *t)
{
	if (a.kind == IRO_REG) {
		w_get(g, g->reg[a.reg]);
		return;
	}
	uint64_t u = (uint64_t)a.imm;
	uint32_t n = w_size(t);
	if (n == 1 || n == 2) {
		uint32_t mask = (1u << (8 * n)) - 1;
		u &= mask;
		if (w_signed(t) && u > mask / 2)
			u |= ~mask;
	}
	w_const(g, w_type(t), u);
}

void w_norm(struct w_gen *g, struct type *t)
{
	uint32_t n = w_size(t);
	if (t && t->kind == TY_BOOL) {
		w_i32(g, 0);
		w_op(g, W_I32_NE);
	} else if (n == 1 || n == 2) {
		if (w_signed(t))
			w_op(g, n == 1 ? W_I32_EXTEND8_S : W_I32_EXTEND16_S);
		else {
			w_i32(g, n == 1 ? 255 : 65535);
			w_op(g, W_I32_AND);
		}
	}
}

static void resize(struct w_gen *g, uint8_t from, uint8_t to, int sign)
{
	if (from == W_I64 && to == W_I32)
		w_op(g, W_I32_WRAP_I64);
	else if (from == W_I32 && to == W_I64)
		w_op(g, sign ? W_I64_EXTEND_I32_S : W_I64_EXTEND_I32_U);
}

static int big_endian(struct type *t)
{
	if (t && t->kind == TY_BITS)
		t = t->a;
	if (!t || t->kind != TY_INT || !(t->flags & INT_ENDIAN) || !t->name)
		return 0;
	size_t n = strlen(t->name);
	return n >= 2 && !strcmp(t->name + n - 2, "be");
}

/* Reverse adjacent bytes, then halfwords, then words. */
static void reverse(struct w_gen *g, struct type *t)
{
	uint32_t n = w_size(t);
	uint8_t ty = w_type(t);
	uint32_t tmp = w_local(g, ty);
	int wide = ty == W_I64;
	for (uint32_t k = 1; k < n; k *= 2) {
		uint32_t shift = k * 8;
		if (k * 2 == n && n >= 4) {
			w_const(g, ty, shift);
			w_op(g, wide ? W_I64_ROTL : W_I32_ROTL);
			break;
		}
		uint64_t mask = k == 1 ? UINT64_C(0x00ff00ff00ff00ff) : UINT64_C(0x0000ffff0000ffff);
		if (n == 2)
			mask = 255;
		w_tee(g, tmp);
		w_const(g, ty, mask);
		w_op(g, wide ? W_I64_AND : W_I32_AND);
		w_const(g, ty, shift);
		w_op(g, wide ? W_I64_SHL : W_I32_SHL);
		w_get(g, tmp);
		w_const(g, ty, shift);
		w_op(g, wide ? W_I64_SHR_U : W_I32_SHR_U);
		w_const(g, ty, mask);
		w_op(g, wide ? W_I64_AND : W_I32_AND);
		w_op(g, wide ? W_I64_OR : W_I32_OR);
	}
	w_norm(g, t);
}

static void fp_bound(struct w_gen *g, uint8_t ty, int32_t n)
{
	w_i32(g, (uint32_t)n);
	w_op(g, ty == W_F32 ? W_F32_CONVERT_I32_S : W_F64_CONVERT_I32_S);
}

static void cast(struct w_gen *g, struct ir_opnd a, struct type *d)
{
	struct type *s = w_ty(g, a, d);
	uint8_t from = w_type(s), to = w_type(d);
	w_value(g, a, s);
	if (from == W_F32 || from == W_F64) {
		if (from == to)
			return;
		if (to == W_F32 || to == W_F64) {
			w_op(g, to == W_F32 ? W_F32_DEMOTE_F64 : W_F64_PROMOTE_F32);
			return;
		}
		uint32_t n = w_size(d);
		if (n && n < 4) {
			int32_t limit = 1 << (n * 8 - w_signed(d));
			fp_bound(g, from, limit - 1);
			w_op(g, from == W_F32 ? W_F32_MIN : W_F64_MIN);
			if (w_signed(d)) {
				fp_bound(g, from, -limit);
				w_op(g, from == W_F32 ? W_F32_MAX : W_F64_MAX);
			}
		}
		w_op(g, W_I32_TRUNC_SAT_F32_S + 4 * (to == W_I64) + 2 * (from == W_F64) + !w_signed(d));
	} else {
		if (big_endian(s))
			reverse(g, s);
		if (to == W_F32 || to == W_F64) {
			unsigned op = to == W_F32 ? W_F32_CONVERT_I32_S : W_F64_CONVERT_I32_S;
			w_op(g, op + 2 * (from == W_I64) + !w_signed(s));
			return;
		}
		resize(g, from, to, w_signed(s));
		if (w_size(d) <= w_size(s) || (w_signed(s) && !w_signed(d)))
			w_norm(g, d);
	}
	if (big_endian(d))
		reverse(g, d);
}

/* The i64 instruction groups have the same ordering as the i32 ones. */
static unsigned integer_op(unsigned op, int wide, int sign)
{
	static const uint8_t ops[] = {
		[IR_ADD] = W_I32_ADD, [IR_SUB] = W_I32_SUB, [IR_MUL] = W_I32_MUL,
		[IR_DIV] = W_I32_DIV_S, [IR_REM] = W_I32_REM_S, [IR_AND] = W_I32_AND,
		[IR_OR] = W_I32_OR, [IR_XOR] = W_I32_XOR, [IR_SHL] = W_I32_SHL, [IR_SHR] = W_I32_SHR_S,
		[IR_EQ] = W_I32_EQ, [IR_NE] = W_I32_NE, [IR_LT] = W_I32_LT_S, [IR_LE] = W_I32_LE_S,
		[IR_GT] = W_I32_GT_S, [IR_GE] = W_I32_GE_S,
	};
	unsigned code = ops[op];
	if (!sign && (op == IR_DIV || op == IR_REM || op == IR_SHR || (op >= IR_LT && op <= IR_GE)))
		code++;
	if (wide)
		code += op >= IR_EQ ? W_I64_EQ - W_I32_EQ : W_I64_ADD - W_I32_ADD;
	return code;
}

static unsigned float_op(unsigned op, int wide)
{
	static const uint8_t ops[] = {
		[IR_ADD] = W_F32_ADD, [IR_SUB] = W_F32_SUB, [IR_MUL] = W_F32_MUL, [IR_DIV] = W_F32_DIV,
		[IR_EQ] = W_F32_EQ, [IR_NE] = W_F32_NE, [IR_LT] = W_F32_LT, [IR_LE] = W_F32_LE,
		[IR_GT] = W_F32_GT, [IR_GE] = W_F32_GE,
	};
	unsigned code = ops[op];
	if (wide)
		code += op >= IR_EQ ? W_F64_EQ - W_F32_EQ : W_F64_ADD - W_F32_ADD;
	return code;
}

static void binary(struct w_gen *g, const struct ir_insn *in, struct type *t)
{
	unsigned op = in->op;
	struct ir_opnd a = in->a[0], b = in->a[1];
	int cmp = (ir_op_flags(op) & IR_CMP) != 0;
	if (cmp)
		t = w_ty(g, a, w_ty(g, b, t_uint_bits(64)));
	uint8_t ty = w_type(t);
	w_value(g, a, t);
	if (ty == W_F32 || ty == W_F64) {
		w_value(g, b, t);
		w_op(g, float_op(op, ty == W_F64));
		return;
	}
	if (g->m->optimize && b.kind == IRO_IMM && b.imm > 0 && !(b.imm & (b.imm - 1)) &&
	    (op == IR_MUL || ((op == IR_DIV || op == IR_REM) && !w_signed(t)))) {
		if (op == IR_REM) {
			op = IR_AND;
			b.imm--;
		} else {
			op = op == IR_MUL ? IR_SHL : IR_SHR;
			int64_t n = b.imm;
			b.imm = 0;
			while ((n >>= 1))
				b.imm++;
		}
	}
	if (op == IR_SHL || op == IR_SHR) {
		struct type *bt = w_ty(g, b, t);
		w_value(g, b, bt);
		resize(g, w_type(bt), ty, 0);
	} else {
		w_value(g, b, t);
	}
	w_op(g, integer_op(op, ty == W_I64, w_signed(t)));
	if (!cmp && (op <= IR_REM || op == IR_SHL))
		w_norm(g, t);
}

static void overflow64(struct w_gen *g, unsigned op, struct type *t, struct ir_opnd a, struct ir_opnd b,
		       uint32_t dst)
{
	int sign = w_signed(t);
	if (op == IR_MUL) {
		uint32_t tmp = w_local(g, W_I64);
		w_value(g, a, t);
		w_value(g, b, t);
		w_op(g, W_I64_MUL);
		w_set(g, tmp);
		/* (a*b)/b != a detects wrap. Avoid trapping on zero and
		 * INT64_MIN/-1, including when a*b itself wraps to INT64_MIN. */
		w_value(g, b, t);
		w_op(g, W_I64_EQZ);
		w_emit(g, W_IF, W_I32);
		w_i32(g, 0);
		w_op(g, W_ELSE);
		if (sign) {
			w_value(g, b, t);
			w_const(g, W_I64, UINT64_MAX);
			w_op(g, W_I64_EQ);
			w_emit(g, W_IF, W_I32);
			w_value(g, a, t);
			w_const(g, W_I64, UINT64_C(1) << 63);
			w_op(g, W_I64_EQ);
			w_op(g, W_ELSE);
		}
		w_get(g, tmp);
		w_value(g, b, t);
		w_op(g, sign ? W_I64_DIV_S : W_I64_DIV_U);
		w_value(g, a, t);
		w_op(g, W_I64_NE);
		if (sign)
			w_end(g);
		w_end(g);
		if (dst != IR_NONE) {
			w_get(g, tmp);
			w_set(g, dst);
		}
	} else {
		/* The sign bit changes exactly on overflow when adding
		 * operands with equal signs or subtracting opposite signs. */
		w_value(g, a, t);
		w_value(g, b, t);
		w_op(g, W_I64_XOR);
		if (op == IR_ADD) {
			w_const(g, W_I64, UINT64_MAX);
			w_op(g, W_I64_XOR);
		}
		w_value(g, a, t);
		w_value(g, a, t);
		w_value(g, b, t);
		w_op(g, op == IR_ADD ? W_I64_ADD : W_I64_SUB);
		if (dst != IR_NONE)
			w_tee(g, dst);
		w_op(g, W_I64_XOR);
		w_op(g, W_I64_AND);
		w_const(g, W_I64, 0);
		w_op(g, W_I64_LT_S);
	}
}

static void overflow(struct w_gen *g, const struct ir_insn *in, struct type *t, uint32_t dst)
{
	unsigned op = IR_ADD + (in->op >= IR_CHECK_ADD ? in->op - IR_CHECK_ADD : in->op - IR_OVF_ADD);
	struct ir_opnd a = in->a[0], b = in->a[1];
	int i64 = w_type(t) == W_I64;
	if (!w_signed(t) && (op == IR_SUB || (op == IR_ADD && w_size(t) >= 4))) {
		/* Read a before the addition, since it can also be the
		 * destination. An unsigned sum below a has wrapped. */
		w_value(g, a, t);
		if (op == IR_ADD)
			w_value(g, a, t);
		w_value(g, b, t);
		if (op == IR_ADD) {
			w_op(g, i64 ? W_I64_ADD : W_I32_ADD);
			if (dst != IR_NONE)
				w_tee(g, dst);
		}
		w_op(g, integer_op(op == IR_ADD ? IR_GT : IR_LT, i64, 0));
		return;
	}
	if (i64) {
		overflow64(g, op, t, a, b, dst);
		return;
	}
	/* Compute with twice the width and test for loss on narrowing. */
	int wide = w_size(t) == 4;
	for (unsigned i = 0; i < 2; i++) {
		w_value(g, in->a[i], t);
		if (wide)
			resize(g, W_I32, W_I64, w_signed(t));
	}
	w_op(g, integer_op(op, wide, 0));
	uint32_t tmp = w_local(g, wide ? W_I64 : W_I32);
	w_tee(g, tmp);
	w_get(g, tmp);
	if (wide)
		w_op(g, W_I32_WRAP_I64);
	else
		w_norm(g, t);
	if (dst != IR_NONE)
		w_tee(g, dst);
	if (wide)
		resize(g, W_I32, W_I64, w_signed(t));
	w_op(g, wide ? W_I64_NE : W_I32_NE);
}

/* Reuse the arithmetic that proves the check. Unsigned subtraction
 * already checks the operands with a single comparison. */
int w_fuse_check(struct w_gen *g, const struct ir_insn *check, const struct ir_insn *value)
{
	int div = check->op == IR_CHECK_DIV;
	if (div) {
		/* Core integer division traps on zero and on MIN / -1. The
		 * latter is only true at full width and not for remainder.
		 * A command or a hook also needs Gyr's reason and site. */
		if (g->m->command || g->m->hook != IR_NONE ||
		    (value->op != IR_DIV && value->op != IR_REM) ||
		    (w_signed(check->ty) && (value->op == IR_REM || w_size(check->ty) < 4)))
			return 0;
	} else if (check->op < IR_CHECK_ADD || check->op > IR_CHECK_MUL ||
		   value->op != IR_ADD + (check->op - IR_CHECK_ADD) ||
		   (value->op == IR_SUB && !w_signed(check->ty))) {
		return 0;
	}
	if (check->ty != w_regty(g, value->dst))
		return 0;
	for (unsigned i = 0; i < 2; i++) {
		struct ir_opnd a = check->a[i], b = value->a[i];
		if (a.kind != b.kind || (a.kind == IRO_REG ? a.reg != b.reg : a.imm != b.imm))
			return 0;
	}
	if (div) {
		w_number(g, value);
	} else {
		overflow(g, check, check->ty, g->reg[value->dst]);
		w_check(g, check->aux);
	}
	return 1;
}

static void check(struct w_gen *g, const struct ir_insn *in)
{
	struct type *t = in->ty;
	struct ir_opnd a = in->a[0];
	int wide = w_type(t) == W_I64;
	switch (in->op) {
	case IR_CHECK_ADD: case IR_CHECK_SUB: case IR_CHECK_MUL:
		overflow(g, in, t, IR_NONE);
		break;
	case IR_CHECK_DIV: case IR_CHECK_NEG:
		if (in->op == IR_CHECK_DIV) {
			w_value(g, in->a[1], t);
			w_op(g, wide ? W_I64_EQZ : W_I32_EQZ);
		} else if (!w_signed(t)) {
			return;
		}
		if (w_signed(t)) {
			w_value(g, a, t);
			w_const(g, w_type(t), UINT64_C(0) - (UINT64_C(1) << (8 * w_size(t) - 1)));
			w_op(g, wide ? W_I64_EQ : W_I32_EQ);
			if (in->op == IR_CHECK_DIV) {
				w_value(g, in->a[1], t);
				w_const(g, w_type(t), UINT64_MAX);
				w_op(g, wide ? W_I64_EQ : W_I32_EQ);
				w_op(g, W_I32_AND);
				w_op(g, W_I32_OR);
			}
		}
		break;
	case IR_CHECK_SHIFT: {
		struct type *count = w_ty(g, a, t_uint_bits(64));
		w_value(g, a, count);
		w_const(g, w_type(count), w_size(t) * 8);
		w_op(g, w_type(count) == W_I64 ? W_I64_GE_U : W_I32_GE_U);
		break;
	}
	default: {
		struct ir_opnd b = in->a[1];
		t = w_ty(g, a, w_ty(g, b, t_uint_bits(32)));
		w_value(g, a, t);
		w_value(g, b, t);
		w_op(g, integer_op(in->op == IR_CHECK_LT ? IR_GE : IR_GT, w_type(t) == W_I64, 0));
		break;
	}
	}
	w_check(g, in->aux);
}

static void fits(struct w_gen *g, const struct ir_insn *in)
{
	struct ir_opnd a = in->a[0];
	struct type *t = w_ty(g, a, t_uint_bits(64));
	const char *s = in->name ? strrchr(in->name, '.') : NULL;
	s = s ? s + 1 : (in->name ? in->name : "u8");
	int sign = *s == 'i';
	uint32_t bits = !strcmp(s + 1, "size") ? 32 : (uint32_t)atoi(s + 1);
	if (!bits || bits > 64)
		bits = 8;
	uint32_t width = 8 * w_size(t);
	int lower = w_signed(t) && (!sign || bits < width);
	int upper = bits - sign < width - w_signed(t);
	if (lower) {
		w_value(g, a, t);
		w_const(g, w_type(t), sign ? UINT64_C(0) - (UINT64_C(1) << (bits - 1)) : 0);
		w_op(g, integer_op(IR_GE, width == 64, 1));
	}
	if (upper) {
		w_value(g, a, t);
		w_const(g, w_type(t), (UINT64_C(1) << (bits - sign)) - 1);
		w_op(g, integer_op(IR_LE, width == 64, w_signed(t)));
		if (lower)
			w_op(g, W_I32_AND);
	} else if (!lower) {
		w_i32(g, 1);
	}
}

void w_number(struct w_gen *g, const struct ir_insn *in)
{
	struct type *t = w_regty(g, in->dst);
	uint8_t ty = w_type(t);
	struct ir_opnd a = in->a[0];
	if (ir_op_flags(in->op) & IR_CHECK) {
		check(g, in);
		return;
	}
	switch (in->op) {
	case IR_CAST:
		cast(g, a, t);
		break;
	case IR_NOT:
		w_value(g, a, t);
		if (t->kind == TY_BOOL) {
			w_op(g, W_I32_EQZ);
		} else {
			w_const(g, ty, UINT64_MAX);
			w_op(g, ty == W_I64 ? W_I64_XOR : W_I32_XOR);
			w_norm(g, t);
		}
		break;
	case IR_NEG:
		if (ty == W_F32 || ty == W_F64) {
			w_value(g, a, t);
			w_op(g, ty == W_F32 ? W_F32_NEG : W_F64_NEG);
		} else {
			w_const(g, ty, 0);
			w_value(g, a, t);
			w_op(g, ty == W_I64 ? W_I64_SUB : W_I32_SUB);
			w_norm(g, t);
		}
		break;
	case IR_OVF_ADD: case IR_OVF_SUB: case IR_OVF_MUL:
		overflow(g, in, w_ty(g, a, w_ty(g, in->a[1], t_uint_bits(64))), IR_NONE);
		break;
	case IR_INTRINSIC:
		if (in->aux == IRI_FITS) {
			fits(g, in);
		} else if (in->aux == IRI_FSQRT) {
			w_value(g, a, t);
			w_op(g, ty == W_F64 ? W_F64_SQRT : W_F32_SQRT);
		} else {
			cast(g, a, t);
			int64_t scale = ir_unit_scale(in->name);
			if (scale != 1) {
				w_const(g, ty, (uint64_t)scale);
				w_op(g, ty == W_I64 ? W_I64_MUL : W_I32_MUL);
				w_norm(g, t);
			}
		}
		break;
	default:
		binary(g, in, t);
		break;
	}
	w_set(g, g->reg[in->dst]);
}
