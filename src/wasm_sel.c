/* Addressing, scalar and aggregate memory operations, calls and
 * host intrinsics. See wasm_num.c for arithmetic and checks. */
#include "wasm_impl.h"

static struct type *pointee(struct w_gen *g, struct ir_opnd a)
{
	struct type *p = w_ty(g, a, NULL);
	return p && (p->kind == TY_REF || p->kind == TY_PTR) ? p->a : NULL;
}

static void word(struct w_gen *g, struct ir_opnd a)
{
	w_value(g, a, NULL);
	if (w_type(w_ty(g, a, NULL)) == W_I64)
		w_op(g, W_I32_WRAP_I64);
}

static void add_offset(struct w_gen *g, uint32_t off)
{
	if (off) {
		w_i32(g, off);
		w_op(g, W_I32_ADD);
	}
}

static void length(struct w_gen *g, struct ir_opnd a)
{
	if (a.kind == IRO_REG)
		w_get(g, g->reg[a.reg] + 1);
	else
		w_i32(g, 0);
}

static void values(struct w_gen *g, struct ir_opnd a, struct type *t)
{
	w_value(g, a, t);
	if (w_pair(t))
		length(g, a);
}

static void result(struct w_gen *g, uint32_t dst, struct type *t)
{
	if (dst == IR_NONE) {
		if (w_pair(t))
			w_op(g, W_DROP);
		if (w_type(t) != W_VOID)
			w_op(g, W_DROP);
	} else {
		if (w_pair(t))
			w_set(g, g->reg[dst] + 1);
		w_set(g, g->reg[dst]);
	}
}

static void memory(struct w_gen *g, struct type *t, int store)
{
	unsigned op, a;
	switch (w_type(t)) {
	case W_V128: op = store ? W_V128_STORE : W_V128_LOAD; a = 4; break;
	case W_F32: op = store ? W_F32_STORE : W_F32_LOAD; a = 2; break;
	case W_F64: op = store ? W_F64_STORE : W_F64_LOAD; a = 3; break;
	case W_I64: op = store ? W_I64_STORE : W_I64_LOAD; a = 3; break;
	default:
		if (w_size(t) == 1) {
			op = store ? W_I32_STORE8 : w_signed(t) ? W_I32_LOAD8_S : W_I32_LOAD8_U;
			a = 0;
		} else if (w_size(t) == 2) {
			op = store ? W_I32_STORE16 : w_signed(t) ? W_I32_LOAD16_S : W_I32_LOAD16_U;
			a = 1;
		} else {
			op = store ? W_I32_STORE : W_I32_LOAD;
			a = 2;
		}
	}
	w_mem(g, op, 0, (uint8_t)a);
}

static void store(struct w_gen *g, struct ir_opnd p, struct ir_opnd a, struct type *t)
{
	word(g, p);
	w_value(g, a, t);
	memory(g, t, 1);
	if (w_pair(t)) {
		word(g, p);
		length(g, a);
		w_mem(g, W_I32_STORE, 4, 2);
	}
}

static void elem(struct w_gen *g, const struct ir_insn *in)
{
	struct ir_opnd p = in->a[0], lo = in->a[1];
	struct type *arr = pointee(g, p);
	uint32_t stride = 1, off = 0;
	if (arr && arr->kind == TY_ARRAY) {
		uint32_t size = w_size(arr->a);
		stride = w_align(size, arr->a->align);
		if (arr->sub == ARR_CAP)
			off = w_align(cap_len_size(arr->len), arr->a->align);
	}
	word(g, p);
	if (lo.kind == IRO_IMM)
		off += (uint32_t)lo.imm * stride;
	else if (stride) {
		word(g, lo);
		if (stride > 1) {
			if (!(stride & (stride - 1))) {
				unsigned shift = 0;
				while ((stride >>= 1))
					shift++;
				w_i32(g, shift);
				w_op(g, W_I32_SHL);
			} else {
				w_i32(g, stride);
				w_op(g, W_I32_MUL);
			}
		}
		w_op(g, W_I32_ADD);
	}
	add_offset(g, off);
	if (in->op == IR_MKSLICE) {
		word(g, in->a[2]);
		if (lo.kind != IRO_IMM || lo.imm) {
			word(g, lo);
			w_op(g, W_I32_SUB);
		}
	}
}

/* A repeated byte can initialize the entire array with memory.fill,
 * including [0xffff; N] and other constants wider than a byte. */
static int byte_pattern(struct ir_opnd a, struct type *t, uint32_t stride)
{
	if (a.kind != IRO_IMM)
		return 0;
	if (!a.imm)
		return 1;
	if (!ir_is_scalar(t) || w_pair(t) || stride != w_size(t) || stride > 8)
		return 0;
	uint64_t bits = (uint64_t)a.imm;
	for (uint32_t k = 1; k < stride; k++)
		if ((uint8_t)(bits >> (8 * k)) != (uint8_t)bits)
			return 0;
	return 1;
}

/* Double a prefix of one element up to the largest power of two that
 * fits. Leave a possible final partial copy to the caller. */
static uint32_t fill_loop(struct w_gen *g, struct ir_opnd p, uint32_t stride, uint32_t n)
{
	uint32_t prefix = 1;
	while (prefix <= n / 2)
		prefix *= 2;
	uint32_t bytes = w_local(g, W_I32);
	w_i32(g, stride);
	w_set(g, bytes);
	w_emit(g, W_LOOP, W_VOID);
	word(g, p);
	w_get(g, bytes);
	w_op(g, W_I32_ADD);
	word(g, p);
	w_get(g, bytes);
	w_op(g, W_MEMORY_COPY);
	w_get(g, bytes);
	w_i32(g, 1);
	w_op(g, W_I32_SHL);
	w_tee(g, bytes);
	w_i32(g, prefix * stride);
	w_op(g, W_I32_LT_U);
	w_emit(g, W_BR_IF, 0);
	w_end(g);
	return prefix;
}

static void repeat_prefix(struct w_gen *g, struct ir_opnd p, uint32_t stride, uint32_t n)
{
	/* In the size profile a loop costs less than four constant copies.
	 * Keep short fills unrolled for the speed profile. */
	uint32_t have = 1;
	if (n >= 16 && (!g->f || g->m->ir->p->opt == 1 || n >= 256))
		have = fill_loop(g, p, stride, n);
	while (have < n) {
		uint32_t k = n - have < have ? n - have : have;
		word(g, p);
		add_offset(g, stride * have);
		word(g, p);
		w_i32(g, stride * k);
		w_op(g, W_MEMORY_COPY);
		have += k;
	}
}

/* The core start function runs once, after all active segments and
 * before any user code, even when a library is instantiated directly. */
void w_init_statics(struct w_module *m)
{
	m->init_fn = w_function(m, "__gyr_init", NULL, &(struct w_sig){0});
	struct w_gen g = {.m = m, .fn = &m->funcs[m->init_fn]};
	for (uint32_t i = 0; i < m->nrepeat; i++) {
		const struct w_repeat *r = &m->repeat[i];
		if (r->stride == 1) {
			w_i32(&g, r->addr);
			w_i32(&g, r->byte);
			w_i32(&g, r->count);
			w_op(&g, W_MEMORY_FILL);
		} else {
			struct ir_opnd p = {.kind = IRO_IMM, .imm = r->addr};
			repeat_prefix(&g, p, r->stride, r->count);
		}
	}
	w_finish(&g);
	arena_reset(&m->tmp);
}

static void fill(struct w_gen *g, const struct ir_insn *in)
{
	struct type *t = in->ty->a;
	uint32_t size = w_size(t);
	uint32_t stride = w_align(size, t->align);
	uint32_t n = in->ty->len;
	if (!n || !stride)
		return;
	struct ir_opnd p = in->a[0], a = in->a[1];
	if (stride == 1 && ir_is_scalar(t)) {
		word(g, p);
		word(g, a);
		w_i32(g, n);
		w_op(g, W_MEMORY_FILL);
		return;
	}
	if (byte_pattern(a, t, stride)) {
		word(g, p);
		w_i32(g, (uint8_t)a.imm);
		w_i32(g, n * stride);
		w_op(g, W_MEMORY_FILL);
		return;
	}
	if (ir_is_scalar(t)) {
		store(g, p, a, t);
	} else {
		word(g, p);
		word(g, a);
		w_i32(g, size);
		w_op(g, W_MEMORY_COPY);
	}
	repeat_prefix(g, p, stride, n);
}

static void tag(struct w_gen *g, const struct ir_insn *in)
{
	struct ir_opnd p = in->a[0];
	struct type *t = pointee(g, p);
	int niche = ir_is_niche(t);
	if (niche && in->op == IR_SET_TAG && in->k)
		return;   /* the non-null payload is its own tag */
	uint32_t n = niche ? w_size(t->a) : ir_tag_size(t);
	if (n > 4)
		n = 4;   /* the address word of a slice */
	word(g, p);
	if (in->op == IR_SET_TAG)
		w_i32(g, in->k);
	memory(g, t_uint_bits(n * 8), in->op == IR_SET_TAG);
	if (niche && in->op == IR_GET_TAG) {
		w_i32(g, 0);
		w_op(g, W_I32_NE);
	}
}

static void call(struct w_gen *g, const struct ir_insn *in, int indirect)
{
	struct ir_func *f = in->callee;
	if (f->sret)
		w_get(g, g->reg[in->sret]);
	for (uint32_t k = indirect; k < in->n; k++)
		values(g, in->a[k], f->regs[k - indirect + (f->sret ? 1 : 0)].ty);
	if (indirect) {
		word(g, in->a[0]);
		w_emit(g, W_CALL_INDIRECT, g->m->funcs[f->mark].type);
	} else {
		w_call(g, f->mark);
	}
	if (!f->sret && w_type(f->ret) != W_VOID) {
		if ((f->flags & IRF_EXTERN) && w_size(f->ret) < 4)
			w_norm(g, f->ret);
		result(g, in->dst, f->ret);
	}
}

/* Linear memory is private to one Wasm instance and never shared.
 * There is no intervening call in a read-modify-write sequence. */
static void atomic(struct w_gen *g, const struct ir_insn *in)
{
	struct ir_opnd p = in->a[0];
	struct type *t = pointee(g, p)->list[0];
	int wide = w_type(t) == W_I64;
	if (in->aux == IRI_ATOMIC_LOAD || in->aux == IRI_LDREX) {
		word(g, p);
		memory(g, t, 0);
		result(g, in->dst, t);
		return;
	}
	if (in->aux == IRI_ATOMIC_SWAP) {
		/* Leave the old value below the store operands. In x = a.swap(x)
		 * the destination can be the register holding the new value. */
		word(g, p);
		memory(g, t, 0);
	}
	word(g, p);
	unsigned op = 0;
	switch (in->aux) {
	case IRI_ATOMIC_ADD: op = wide ? W_I64_ADD : W_I32_ADD; break;
	case IRI_ATOMIC_SUB: op = wide ? W_I64_SUB : W_I32_SUB; break;
	case IRI_ATOMIC_OR: op = wide ? W_I64_OR : W_I32_OR; break;
	case IRI_ATOMIC_AND: op = wide ? W_I64_AND : W_I32_AND; break;
	}
	if (op) {
		word(g, p);
		memory(g, t, 0);
	}
	w_value(g, in->a[1], t);
	if (op)
		w_op(g, op);
	memory(g, t, 1);
	if (in->aux == IRI_ATOMIC_SWAP)
		result(g, in->dst, t);
	if (in->aux == IRI_STREX) {
		w_i32(g, 0);
		w_set(g, g->reg[in->dst]);
	}
}

/* [address, address + size) must fit entirely inside a live root.
 * Widen the end calculation so an overflowing address cannot pass. */
static void root_check(struct w_gen *g, const struct ir_insn *in)
{
	if (in->n == 2) {
		word(g, in->a[0]);
		w_i32(g, 1024);
		w_op(g, W_I32_LT_U);
		word(g, in->a[0]);
		w_op(g, W_I64_EXTEND_I32_U);
		w_const(g, W_I64, in->a[1].imm);
		w_op(g, W_I64_ADD);
		/* A store may land in live frames or in memory grown by
		 * the program or its embedder. Only the space between the
		 * current stack top and heap base is reserved for frames.
		 * The memory access itself checks the end of linear memory. */
		w_emit(g, W_GLOBAL_GET, W_SP);
		w_op(g, W_I64_EXTEND_I32_U);
		w_op(g, W_I64_GT_U);
		word(g, in->a[0]);
		w_emit(g, W_GLOBAL_GET, W_HEAP);
		w_op(g, W_I32_LT_U);
		w_op(g, W_I32_AND);
		w_op(g, W_I32_OR);
	} else {
		for (uint32_t k = 2; k < in->n; k += 2) {
			word(g, in->a[0]);
			word(g, in->a[k]);
			w_op(g, W_I32_LT_U);
			word(g, in->a[0]);
			w_op(g, W_I64_EXTEND_I32_U);
			w_const(g, W_I64, in->a[1].imm);
			w_op(g, W_I64_ADD);
			word(g, in->a[k + 1]);
			w_op(g, W_I64_EXTEND_I32_U);
			w_op(g, W_I64_GT_U);
			w_op(g, W_I32_OR);
			if (k > 2)
				w_op(g, W_I32_AND);
		}
	}
	w_check(g, IRT_BOUNDS);
}

static void intrinsic(struct w_gen *g, const struct ir_insn *in)
{
	struct type *t = w_regty(g, in->dst);
	switch (in->aux) {
	case IRI_SIMD:
		w_simd(g, in);
		return;
	case IRI_CALL_PTR:
		call(g, in, 1);
		return;
	case IRI_FITS: case IRI_UNIT: case IRI_FSQRT:
		w_number(g, in);
		return;
	case IRI_POPCNT: case IRI_CLZ: case IRI_CTZ: {
		uint32_t bits = w_size(in->ty) * 8;
		w_value(g, in->a[0], in->ty);
		if (in->aux == IRI_CTZ && bits < 32) {
			/* The sentinel gives the declared width for zero. */
			w_i32(g, 1u << bits);
			w_op(g, W_I32_OR);
		}
		unsigned op = in->aux == IRI_POPCNT ? W_I32_POPCNT : in->aux == IRI_CLZ ? W_I32_CLZ : W_I32_CTZ;
		w_op(g, bits == 64 ? op + (W_I64_CLZ - W_I32_CLZ) : op);
		if (bits == 64)
			w_op(g, W_I32_WRAP_I64);
		else if (in->aux == IRI_CLZ && bits < 32) {
			w_i32(g, 32 - bits);
			w_op(g, W_I32_SUB);
		}
		break;
	}
	case IRI_WASM_FILL:
		word(g, in->a[0]);
		word(g, in->a[1]);
		length(g, in->a[0]);
		w_op(g, W_MEMORY_FILL);
		return;
	case IRI_WASM_MOVE:
		for (uint32_t i = 0; i < 3; i++)
			word(g, in->a[i]);
		w_op(g, W_MEMORY_COPY);
		return;
	case IRI_WASM_COPY:
		length(g, in->a[0]);
		length(g, in->a[1]);
		w_op(g, W_I32_LT_U);
		w_check(g, IRT_BOUNDS);
		word(g, in->a[0]);
		word(g, in->a[1]);
		length(g, in->a[1]);
		w_op(g, W_MEMORY_COPY);
		return;
	case IRI_WASM_SIZE:
		w_op(g, W_MEMORY_SIZE);
		break;
	case IRI_WASM_GROW:
		word(g, in->a[0]);
		w_op(g, W_MEMORY_GROW);
		break;
	case IRI_WASM_HEAP:
		w_emit(g, W_GLOBAL_GET, W_HEAP);
		break;
	case IRI_AS_STR:
		values(g, in->a[0], t);
		break;
	case IRI_ROOT_CHECK:
		root_check(g, in);
		return;
	case IRI_ATOMIC_LOAD: case IRI_ATOMIC_STORE: case IRI_ATOMIC_ADD: case IRI_ATOMIC_SUB:
	case IRI_ATOMIC_AND: case IRI_ATOMIC_OR: case IRI_ATOMIC_SWAP: case IRI_LDREX: case IRI_STREX:
		atomic(g, in);
		return;
	case IRI_BOOT:
		w_i32(g, 1);   /* every instantiation is a cold start */
		break;
	case IRI_SPIN:
		w_spin(g, in->a[0]);
		return;
	case IRI_MASK: case IRI_MASK_TO:
		w_const(g, w_type(t), 0);
		break;
	case IRI_CPU:
		w_const(g, W_I64, simd_baseline(g->m->ir->p));
		break;
	case IRI_CLI: case IRI_SEI: case IRI_UNMASK: case IRI_UNMASK_TO:
	case IRI_SLEEP: case IRI_SEV: case IRI_WFE: case IRI_FENCE:
		return;
	case IRI_TEST_CASE: case IRI_TEST_CASE_WIDE:
		w_emit(g, W_GLOBAL_GET, W_TEST);
		w_norm(g, t);
		break;
	case IRI_TEST_VERDICT:
		word(g, in->a[0]);
		w_emit(g, W_GLOBAL_SET, W_VERDICT);
		return;
	case IRI_EXIT:
		word(g, in->a[0]);
		w_exit(g);
		return;
	default:
		error_at(g->sp, "%s is not supported by the WebAssembly backend (docs/wasm.md)", ir_intrinsic_name(in->aux));
		return;
	}
	result(g, in->dst, t);
}

/* The function's results, if any, are already on the operand stack. */
void w_return(struct w_gen *g)
{
	if (g->fn->frame && !g->m->fixed) {
		w_get(g, g->fp);
		w_emit(g, W_GLOBAL_SET, W_SP);
	}
	w_op(g, W_RETURN);
}

void w_select(struct w_gen *g, const struct ir_insn *in)
{
	struct type *t = w_regty(g, in->dst);
	struct ir_opnd a = in->n ? in->a[0] : (struct ir_opnd){0};
	if ((in->op >= IR_ADD && in->op <= IR_OVF_MUL) || (ir_op_flags(in->op) & IR_CHECK)) {
		w_number(g, in);
		return;
	}
	switch (in->op) {
	case IR_COPY:
		values(g, a, t);
		break;
	case IR_ADDR:
		w_frame_addr(g, g->fn->slot[in->k]);
		break;
	case IR_GLOBAL:
		w_i32(g, g->m->addr[in->glob->id]);
		break;
	case IR_FIELD: case IR_PAYLOAD:
		word(g, a);
		add_offset(g, ir_field_offset(pointee(g, a), in));
		break;
	case IR_ELEM: case IR_MKSLICE:
		elem(g, in);
		break;
	case IR_LOAD:
		word(g, a);
		memory(g, t, 0);
		if (w_pair(t)) {
			word(g, a);
			w_mem(g, W_I32_LOAD, 4, 2);
		}
		break;
	case IR_STORE:
		store(g, a, in->a[1], w_ty(g, in->a[1], pointee(g, a)));
		return;
	case IR_MEMCPY:
		word(g, a);
		word(g, in->a[1]);
		w_i32(g, w_size(in->ty));
		w_op(g, W_MEMORY_COPY);
		return;
	case IR_FILL:
		fill(g, in);
		return;
	case IR_LEN: case IR_SET_LEN: {
		struct type *arr = pointee(g, a);
		if (w_pair(w_ty(g, a, NULL))) {
			length(g, a);
		} else if (arr && arr->kind == TY_ARRAY && arr->sub == ARR_CAP) {
			uint32_t n = cap_len_size(arr->len);
			word(g, a);
			if (in->op == IR_SET_LEN)
				word(g, in->a[1]);
			memory(g, t_uint_bits(n * 8), in->op == IR_SET_LEN);
			if (in->op == IR_SET_LEN)
				return;
		} else {
			w_i32(g, arr ? arr->len : 0);
		}
		break;
	}
	case IR_GET_TAG: case IR_SET_TAG:
		tag(g, in);
		if (in->op == IR_SET_TAG)
			return;
		break;
	case IR_CALL:
		call(g, in, 0);
		return;
	case IR_FNADDR: {
		struct w_func *fn = &g->m->funcs[in->callee->mark];
		if (!fn->table)
			fn->table = ++g->m->ntable;
		w_i32(g, fn->table);
		break;
	}
	case IR_INTRINSIC:
		intrinsic(g, in);
		return;
	case IR_FIELD_RMW:
		word(g, a);
		word(g, a);
		w_mem(g, W_I32_LOAD, 0, 2);
		w_i32(g, in->keep);
		w_op(g, W_I32_AND);
		word(g, in->a[1]);
		if (in->k) {
			w_i32(g, in->k);
			w_op(g, W_I32_SHL);
		}
		w_i32(g, in->mask);
		w_op(g, W_I32_AND);
		w_op(g, W_I32_OR);
		w_mem(g, W_I32_STORE, 0, 2);
		return;
	case IR_RET:
		if (in->n)
			values(g, a, g->f->ret);
		w_return(g);
		return;
	case IR_TRAP:
		w_trap(g, in->aux);
		return;
	default:
		error_at(g->sp, "wasm32: unsupported IR instruction '%s'", ir_op_name(in->op));
		return;
	}
	result(g, in->dst, t);
}
