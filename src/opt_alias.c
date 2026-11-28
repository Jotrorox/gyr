/* Array roots and what changes a capacity array's length (docs/passes.md
 * §5.1): see opt_alias.h. */

#include "opt_alias.h"
#include "types.h"

#include <string.h>

#define ROOT_WALK_MAX 64   /* links of one register's chain followed */

static int is_ref(const struct type *t)
{
	return t && t->kind == TY_REF;
}

static int is_ds_region(const struct ir_program *ir, const struct ir_static *g)
{
	if (!ir || !g)
		return 0;
	if (g == ir->ds_region)
		return 1;
	for (uint32_t k = 0; k < sizeof ir->tds_region / sizeof ir->tds_region[0]; k++)
		if (ir->tds_region[k] == g)
			return 1;
	return 0;
}

/* Is the intrinsic one that changes no length and lets no address go
 * anywhere (a check, a vector operation on elements, a value's fact)? */
static int pure_intrinsic(const struct ir_insn *in)
{
	switch (in->aux) {
	case IRI_ROOT_CHECK: case IRI_SIMD: case IRI_FITS: case IRI_UNIT: case IRI_CPU:
		return 1;
	default:
		return 0;
	}
}

void opt_roots_build(arena *a, const struct ir_program *ir, const struct ir_func *f,
		     struct opt_roots *R)
{
	uint32_t nr = f->nregs ? f->nregs : 1;
	memset(R, 0, sizeof *R);
	R->f = f;
	R->nr = f->nregs;
	R->kind = arena_alloc(a, nr);
	R->id = arena_alloc(a, nr * sizeof *R->id);
	R->esc = arena_alloc(a, nr);
	R->shared = arena_alloc(a, nr);
	uint32_t *ndef = arena_alloc(a, nr * sizeof *ndef);
	const struct ir_insn **def = arena_alloc(a, nr * sizeof *def);
	const struct ir_static **gl = arena_alloc(a, nr * sizeof *gl);
	R->gl = (const void **)gl;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->dst != IR_NONE && in->dst < f->nregs) {
				ndef[in->dst]++;
				def[in->dst] = in;
			}
		}
	for (uint32_t r = 0; r < f->nregs; r++) {
		uint32_t x = r;
		uint8_t kind = AR_UNKNOWN;
		uint32_t id = 0;
		for (int step = 0; step < ROOT_WALK_MAX; step++) {
			if (x < f->nparams) {
				if (!ndef[x] && is_ref(f->regs[x].ty)) {
					kind = AR_PARAM;
					id = x;
				}
				break;
			}
			if (ndef[x] != 1)
				break;
			const struct ir_insn *in = def[x];
			if (in->op == IR_ADDR) {
				kind = AR_SLOT;
				id = in->k;
				break;
			}
			if (in->op == IR_GLOBAL) {
				if (!is_ds_region(ir, in->glob)) {
					kind = AR_STATIC;
					gl[r] = in->glob;
					R->shared[r] = in->glob && in->glob->shared;
				}
				break;
			}
			if (in->n < 1 || in->a[0].kind != IRO_REG || in->a[0].reg >= f->nregs)
				break;
			uint32_t s = in->a[0].reg;
			if (in->op == IR_CAST) {
				const struct type *dt = f->regs[x].ty, *st = f->regs[s].ty;
				if (!is_ref(dt) || !is_ref(st))
					break;
				/* a growing array's declaration: an element of a data
				 * stack's region viewed as the array */
				if (dt->a && dt->a->kind == TY_ARRAY && dt->a->sub == ARR_CAP && s >= f->nparams &&
				    ndef[s] == 1 && def[s]->op == IR_ELEM && def[s]->a[0].kind == IRO_REG &&
				    def[s]->a[0].reg >= f->nparams && def[s]->a[0].reg < f->nregs &&
				    ndef[def[s]->a[0].reg] == 1 && def[def[s]->a[0].reg]->op == IR_GLOBAL &&
				    is_ds_region(ir, def[def[s]->a[0].reg]->glob)) {
					kind = AR_FRESH;
					id = x;
					break;
				}
				x = s;
				continue;
			}
			if (in->op == IR_COPY || in->op == IR_FIELD || in->op == IR_ELEM ||
			    in->op == IR_PAYLOAD || in->op == IR_MKSLICE) {
				x = s;
				continue;
			}
			break;
		}
		R->kind[r] = kind;
		R->id[r] = id;
	}
	/* What escapes: a slot's or fresh view's address used other than to
	 * read or write through it, to derive another address with its root,
	 * or as an integer. */
	uint8_t *slot_esc = arena_alloc(a, f->nslots ? f->nslots : 1);
	uint8_t *fresh_esc = arena_alloc(a, nr);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++) {
				if (in->a[k].kind != IRO_REG || in->a[k].reg >= f->nregs)
					continue;
				uint32_t r = in->a[k].reg;
				if (R->kind[r] != AR_SLOT && R->kind[r] != AR_FRESH)
					continue;
				int ok = 0;
				switch (in->op) {
				case IR_LEN: case IR_SET_LEN: case IR_LOAD: case IR_GET_TAG: case IR_SET_TAG:
				case IR_NEXT_VARIANT: case IR_FILL: case IR_RET:
					ok = in->op == IR_RET || k == 0;
					break;
				case IR_STORE:
					ok = k == 0;
					break;
				case IR_MEMCPY:
				case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE:
					ok = 1;
					break;
				case IR_COPY: case IR_FIELD: case IR_ELEM: case IR_PAYLOAD: case IR_MKSLICE:
					/* the address derived keeps the root (or is an
					 * index operand, an integer) */
					ok = k > 0 || (in->dst < f->nregs && R->kind[in->dst] == R->kind[r] &&
						       R->id[in->dst] == R->id[r]);
					break;
				case IR_CAST:
					ok = !is_ref(f->regs[in->dst].ty) ||
					     (R->kind[in->dst] == R->kind[r] && R->id[in->dst] == R->id[r]);
					break;
				case IR_INTRINSIC:
					ok = pure_intrinsic(in);
					break;
				default:
					ok = (ir_op_flags(in->op) & IR_CHECK) != 0;
					break;
				}
				if (!ok) {
					if (R->kind[r] == AR_SLOT && R->id[r] < f->nslots)
						slot_esc[R->id[r]] = 1;
					else if (R->kind[r] == AR_FRESH)
						fresh_esc[R->id[r]] = 1;
				}
			}
		}
	for (uint32_t r = 0; r < f->nregs; r++)
		R->esc[r] = R->kind[r] == AR_SLOT ? (R->id[r] < f->nslots ? slot_esc[R->id[r]] : 1)
			  : R->kind[r] == AR_FRESH ? fresh_esc[R->id[r]]
						   : 1;
}

int opt_roots_may_alias(const struct opt_roots *R, uint32_t x, uint32_t y)
{
	if (x >= R->nr || y >= R->nr)
		return 1;
	uint8_t kx = R->kind[x], ky = R->kind[y];
	if (kx == AR_UNKNOWN || ky == AR_UNKNOWN)
		return 1;
	if (kx == ky && (kx == AR_STATIC ? R->gl[x] == R->gl[y] : R->id[x] == R->id[y]))
		return 1;
	if (kx == AR_SLOT || kx == AR_FRESH || ky == AR_SLOT || ky == AR_FRESH)
		return 0;
	if (kx == AR_STATIC && ky == AR_STATIC)
		return 0;
	return 1;   /* a parameter may point at a static or at another parameter's array */
}

int opt_len_writer(const struct ir_insn *in)
{
	switch (in->op) {
	case IR_SET_LEN: case IR_MEMCPY: case IR_FILL: case IR_CALL:
	case IR_FUTURE: case IR_SPAWN: case IR_CANCEL: case IR_AWAIT_TAKE:
		return 1;
	case IR_INTRINSIC:
		return !pure_intrinsic(in);
	default:
		return 0;
	}
}

int opt_len_kill(const struct opt_roots *R, const struct ir_insn *in, uint32_t r)
{
	if (!opt_len_writer(in))
		return 0;
	if (in->op == IR_SET_LEN || in->op == IR_MEMCPY || in->op == IR_FILL) {
		if (in->n < 1 || in->a[0].kind != IRO_REG)
			return 1;
		return opt_roots_may_alias(R, in->a[0].reg, r);
	}
	if (in->op == IR_CALL && in->callee && (in->callee->flags & IRF_NOLENW))
		return 0;   /* nothing it runs changes a length its caller holds (§5.1) */
	if (r >= R->nr)
		return 1;
	return !((R->kind[r] == AR_SLOT || R->kind[r] == AR_FRESH) && !R->esc[r]);
}

/* IRF_NOLENW on every function none of whose instructions may change a
 * capacity array's length its caller can see: a set_len, memcpy or fill
 * into its own slots or fresh views only (they die with its frame), no
 * async instruction, no intrinsic but the pure ones, and calls only of
 * functions so marked, to a fixed point (docs/passes.md §5.1). */
void opt_mark_nolenw(struct ir_program *ir)
{
	arena tmp = {0};
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		f->flags &= ~(uint32_t)IRF_NOLENW;
		if (!(f->flags & IRF_LOWERED) || (f->flags & (IRF_EXTERN | IRF_ASYNC)) || !f->nblocks)
			continue;
		struct opt_roots R;
		opt_roots_build(&tmp, ir, f, &R);
		int ok = 1;
		for (uint32_t b = 0; b < f->nblocks && ok; b++)
			for (uint32_t k = 0; k < f->blocks[b].n && ok; k++) {
				const struct ir_insn *in = &f->blocks[b].ins[k];
				if (!opt_len_writer(in) || in->op == IR_CALL)
					continue;
				if ((in->op == IR_SET_LEN || in->op == IR_MEMCPY || in->op == IR_FILL) && in->n &&
				    in->a[0].kind == IRO_REG && in->a[0].reg < R.nr &&
				    (R.kind[in->a[0].reg] == AR_SLOT || R.kind[in->a[0].reg] == AR_FRESH))
					continue;
				ok = 0;
			}
		if (ok)
			f->flags |= IRF_NOLENW;
	}
	/* a call of one not marked (or of no known function) clears the mark */
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			struct ir_func *f = ir->funcs[i];
			if (!(f->flags & IRF_NOLENW))
				continue;
			int ok = 1;
			for (uint32_t b = 0; b < f->nblocks && ok; b++)
				for (uint32_t k = 0; k < f->blocks[b].n && ok; k++) {
					const struct ir_insn *in = &f->blocks[b].ins[k];
					if (in->op == IR_CALL && (!in->callee || !(in->callee->flags & IRF_NOLENW)))
						ok = 0;
				}
			if (!ok) {
				f->flags &= ~(uint32_t)IRF_NOLENW;
				changed = 1;
			}
		}
	}
	arena_free(&tmp);
}

int opt_roots_stable(const struct opt_roots *R, uint32_t r)
{
	return r < R->nr && !R->shared[r];
}
