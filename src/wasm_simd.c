/* Native 128-bit lanes. pass_simd handles splitting larger values,
 * signature changes and scalar expansion of unsupported operations. */
#include "wasm_impl.h"

enum lane { I8, I16, I32, I64, F32, F64 };

static enum lane lane(const struct type *t)
{
	if (t->kind == TY_FLOAT)
		return t->bits == 64 ? F64 : F32;
	return t->bits == 64 ? I64 : t->bits == 32 ? I32 : t->bits == 16 ? I16 : I8;
}

static unsigned vecop(unsigned op, enum lane l, int sign)
{
	static const uint16_t code[][6] = {
#define ALL(name) {W_I8X16_##name, W_I16X8_##name, W_I32X4_##name, W_I64X2_##name, W_F32X4_##name, W_F64X2_##name}
#define INTS(name) {W_I8X16_##name, W_I16X8_##name, W_I32X4_##name, W_I64X2_##name}
		[SIMD_SPLAT] = ALL(SPLAT),
		[SIMD_ADD] = ALL(ADD),
		[SIMD_SUB] = ALL(SUB),
		[SIMD_NEG] = ALL(NEG),
		[SIMD_MUL] = {0, W_I16X8_MUL, W_I32X4_MUL, W_I64X2_MUL, W_F32X4_MUL, W_F64X2_MUL},
		[SIMD_DIV] = {[F32] = W_F32X4_DIV, [F64] = W_F64X2_DIV},
		[SIMD_MIN] = {W_I8X16_MIN_S, W_I16X8_MIN_S, W_I32X4_MIN_S, 0, W_F32X4_MIN, W_F64X2_MIN},
		[SIMD_MAX] = {W_I8X16_MAX_S, W_I16X8_MAX_S, W_I32X4_MAX_S, 0, W_F32X4_MAX, W_F64X2_MAX},
		[SIMD_SHL] = INTS(SHL),
		[SIMD_SHR] = INTS(SHR_S),
		[SIMD_EQ] = ALL(EQ),
		[SIMD_NE] = ALL(NE),
		[SIMD_LT] = {W_I8X16_LT_S, W_I16X8_LT_S, W_I32X4_LT_S, W_I64X2_LT_S, W_F32X4_LT, W_F64X2_LT},
		[SIMD_LE] = {W_I8X16_LE_S, W_I16X8_LE_S, W_I32X4_LE_S, W_I64X2_LE_S, W_F32X4_LE, W_F64X2_LE},
		[SIMD_GT] = {W_I8X16_GT_S, W_I16X8_GT_S, W_I32X4_GT_S, W_I64X2_GT_S, W_F32X4_GT, W_F64X2_GT},
		[SIMD_GE] = {W_I8X16_GE_S, W_I16X8_GE_S, W_I32X4_GE_S, W_I64X2_GE_S, W_F32X4_GE, W_F64X2_GE},
		[SIMD_LANE] = {W_I8X16_EXTRACT_LANE_S, W_I16X8_EXTRACT_LANE_S, W_I32X4_EXTRACT_LANE,
			       W_I64X2_EXTRACT_LANE, W_F32X4_EXTRACT_LANE, W_F64X2_EXTRACT_LANE},
		[SIMD_WITH_LANE] = ALL(REPLACE_LANE),
		[SIMD_ALL] = INTS(ALL_TRUE),
		[SIMD_COUNT] = INTS(BITMASK),
#undef INTS
#undef ALL
	};
	switch (op) {
	case SIMD_AND: return W_V128_AND;
	case SIMD_OR: return W_V128_OR;
	case SIMD_XOR: return W_V128_XOR;
	case SIMD_NOT: return W_V128_NOT;
	case SIMD_ANY: return W_V128_ANY_TRUE;
	}
	if ((op == SIMD_ALL || op == SIMD_COUNT) && l >= F32)
		l = l == F32 ? I32 : I64;
	assert(op <= SIMD_COUNT && code[op][l]);
	/* For these families the unsigned opcode follows the signed one.
	 * An unsigned i64 comparison uses signed lanes with bit 63 flipped. */
	int u = !sign && l <= I64 &&
		(op == SIMD_SHR || op == SIMD_MIN || op == SIMD_MAX ||
		 (l < I64 && op >= SIMD_LT && op <= SIMD_GE) || (op == SIMD_LANE && l < I32));
	return code[op][l] + u;
}

static void vector(struct w_gen *g, unsigned op, const uint8_t bytes[16])
{
	uint8_t *p = arena_alloc(g->m->a, 16);
	memcpy(p, bytes, 16);
	w_emit(g, op, (uintptr_t)p);
}

static void widen(struct w_gen *g, enum lane src, int sign, int high)
{
	static const unsigned low[] = {W_I16X8_EXTEND_LOW_I8X16_S, W_I32X4_EXTEND_LOW_I16X8_S,
				       W_I64X2_EXTEND_LOW_I32X4_S};
	w_op(g, low[src] + 2 * !sign + high);
}

/* Truncation (not saturation): take the low bytes of each input lane. */
static void narrow(struct w_gen *g, uint32_t size)
{
	uint8_t mask[16];
	for (unsigned i = 0; i < 16; i++)
		mask[i] = (uint8_t)(2 * (i / size) * size + i % size);
	vector(g, W_I8X16_SHUFFLE, mask);
}

static void convert(struct w_gen *g, const struct ir_insn *in, struct type *d)
{
	int add = in->k == SIMD_ADDW;
	struct type *src = w_ty(g, in->a[add], NULL)->a;
	enum lane s = lane(src), l = lane(d->a);
	int sign = w_signed(src);
	if (s == l) {
		w_value(g, in->a[0], NULL);
	} else if (s < l) {
		if (add)
			w_value(g, in->a[0], NULL);
		w_value(g, in->a[add], NULL);
		widen(g, s, sign, in->a[1 + add].imm != 0);
		if (add) {
			w_op(g, vecop(SIMD_ADD, l, 0));
		} else if (in->n == 3) {
			w_i32(g, (uint32_t)in->a[2].imm);
			w_op(g, vecop(SIMD_SHL, l, 0));
		}
	} else {
		for (unsigned i = 0; i < 2; i++) {
			w_value(g, in->a[i], NULL);
			if (in->n == 3) {
				w_i32(g, (uint32_t)in->a[2].imm);
				w_op(g, vecop(SIMD_SHR, s, sign));
			}
		}
		narrow(g, d->a->bits / 8u);
	}
}

static void mul_bytes(struct w_gen *g, const struct ir_insn *in)
{
	for (int high = 0; high < 2; high++) {
		for (unsigned i = 0; i < 2; i++) {
			w_value(g, in->a[i], NULL);
			widen(g, I8, 0, high);
		}
		w_op(g, W_I16X8_MUL);
	}
	narrow(g, 1);
}

/* Pairwise widening avoids overflow before reaching the i64 result. */
static void sum(struct w_gen *g, enum lane l, int sign)
{
	if (l == I8)
		w_op(g, sign ? W_I16X8_EXTADD_PAIRWISE_I8X16_S : W_I16X8_EXTADD_PAIRWISE_I8X16_U);
	if (l <= I16)
		w_op(g, sign ? W_I32X4_EXTADD_PAIRWISE_I16X8_S : W_I32X4_EXTADD_PAIRWISE_I16X8_U);
	uint32_t tmp = w_local(g, W_V128);
	if (l <= I32) {
		w_tee(g, tmp);
		widen(g, I32, sign, 0);
		w_get(g, tmp);
		widen(g, I32, sign, 1);
		w_op(g, W_I64X2_ADD);
	}
	w_tee(g, tmp);
	w_emit(g, W_I64X2_EXTRACT_LANE, 0);
	w_get(g, tmp);
	w_emit(g, W_I64X2_EXTRACT_LANE, 1);
	w_op(g, W_I64_ADD);
}

/* Fold the upper half into the lower half until one lane remains.
 * Only associative integer operations use this tree. */
static void reduce(struct w_gen *g, int op, enum lane l, int sign, uint32_t size)
{
	static const int bin[] = {SIMD_ADD, SIMD_MIN, SIMD_MAX, SIMD_AND, SIMD_OR, SIMD_XOR};
	uint32_t tmp = w_local(g, W_V128);
	for (uint32_t off = 8; off >= size; off /= 2) {
		uint8_t perm[16];
		for (unsigned i = 0; i < 16; i++)
			perm[i] = (uint8_t)(i + off);
		w_tee(g, tmp);
		w_get(g, tmp);
		w_get(g, tmp);
		vector(g, W_I8X16_SHUFFLE, perm);
		w_op(g, vecop(bin[op - SIMD_REDUCE_ADD], l, sign));
	}
	w_emit(g, vecop(SIMD_LANE, l, sign), 0);
}

void w_simd(struct w_gen *g, const struct ir_insn *in)
{
	const struct ir_opnd *a = in->a;
	struct type *d = w_regty(g, in->dst);
	unsigned op = in->k;
	if (op == SIMD_LOAD || op == SIMD_STORE) {
		w_value(g, a[0], NULL);
		if (op == SIMD_STORE) {
			w_value(g, a[2], NULL);
			w_mem(g, W_V128_STORE, (uint32_t)a[1].imm, 4);
			return;
		}
		w_mem(g, W_V128_LOAD, (uint32_t)a[1].imm, 4);
		w_set(g, g->reg[in->dst]);
		return;
	}
	struct type *v = op == SIMD_SPLAT ? d : w_ty(g, a[0], NULL);
	struct type *t = v->a;
	enum lane l = lane(t);
	uint32_t size = t->bits / 8;
	int sign = w_signed(t);
	switch (op) {
	case SIMD_SPLAT:
		w_value(g, a[0], t);
		w_op(g, vecop(op, l, sign));
		break;
	case SIMD_SELECT:
		w_value(g, a[1], NULL);
		w_value(g, a[2], NULL);
		w_value(g, a[0], NULL);
		w_op(g, W_V128_BITSELECT);
		break;
	case SIMD_BITS:
		w_value(g, a[0], NULL);
		break;
	case SIMD_LANE: case SIMD_WITH_LANE:
		w_value(g, a[0], NULL);
		if (op == SIMD_WITH_LANE)
			w_value(g, a[2], t);
		w_emit(g, vecop(op, l, sign), (uint32_t)a[1].imm);
		break;
	case SIMD_SHUFFLE: {
		uint8_t perm[16];
		for (unsigned i = 0; i < 16; i++)
			perm[i] = (uint8_t)(a[1 + i / size].imm * size + i % size);
		w_value(g, a[0], NULL);
		w_value(g, a[0], NULL);
		vector(g, W_I8X16_SHUFFLE, perm);
		break;
	}
	case SIMD_REDUCE_ADD: case SIMD_REDUCE_MIN: case SIMD_REDUCE_MAX:
	case SIMD_REDUCE_AND: case SIMD_REDUCE_OR: case SIMD_REDUCE_XOR:
		w_value(g, a[0], NULL);
		reduce(g, op, l, sign, size);
		break;
	case SIMD_SUM:
		w_value(g, a[0], NULL);
		sum(g, l, sign);
		break;
	case SIMD_CONVERT: case SIMD_ADDW:
		convert(g, in, d);
		break;
	default:
		if (op == SIMD_MUL && l == I8) {
			mul_bytes(g, in);
			break;
		}
		for (uint32_t i = 0; i < in->n; i++) {
			w_value(g, a[i], NULL);
			if (l == I64 && !sign && op >= SIMD_LT && op <= SIMD_GE) {
				uint8_t mask[16] = {[7] = 128, [15] = 128};
				vector(g, W_V128_CONST, mask);
				w_op(g, W_V128_XOR);
			}
			if (i == 1 && (op == SIMD_SHL || op == SIMD_SHR) && w_type(w_ty(g, a[i], NULL)) == W_I64)
				w_op(g, W_I32_WRAP_I64);
		}
		w_op(g, vecop(op, l, sign));
		if (op == SIMD_COUNT)
			w_op(g, W_I32_POPCNT);
		break;
	}
	w_set(g, g->reg[in->dst]);
}
