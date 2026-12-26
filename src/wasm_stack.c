/* Addressable locals live in linear memory. Wasm locals and the engine's
 * own control stack do not contribute to this budget. */
#include "wasm_impl.h"

#include <inttypes.h>

static uint32_t slot(struct w_func *fn, struct type *t)
{
	uint32_t n = w_size(t);
	uint32_t off = w_align(fn->frame, t->align);
	if (!n)
		n = 1;   /* even a zero-sized local can have an address */
	if (off > W_MAX_MEMORY || n > W_MAX_MEMORY - off) {
		error_at(fn->ir->sp, "wasm32: frame of %s exceeds W_MAX_MEMORY = %u bytes",
			 fn->name, W_MAX_MEMORY);
		return 0;
	}
	fn->frame = off + n;
	return off;
}

static void layout(struct w_module *m, struct w_func *fn)
{
	struct ir_func *f = fn->ir;
	fn->next = IR_NONE;
	if (fn->module)
		return;
	ir_prune(m->ir, f);
	if (f->byval) {
		fn->copy = arena_alloc(m->a, f->nparams * sizeof *fn->copy);
		for (uint32_t r = 0; r < f->nparams; r++)
			if (f->byval[r])
				fn->copy[r] = slot(fn, f->regs[r].ty->a);
	}
	/* Inlined and optimized-away slots need no space. */
	fn->slot = arena_alloc(m->a, f->nslots * sizeof *fn->slot);
	uint8_t *seen = arena_alloc(&m->tmp, f->nslots);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (in->op == IR_ADDR && !seen[in->k]) {
				seen[in->k] = 1;
				fn->slot[in->k] = slot(fn, f->slots[in->k].ty);
			} else if (in->op == IR_INTRINSIC) {
				if (in->aux == IRI_CALL_PTR)
					fn->unknown = 1;
				if (in->aux == IRI_SPIN || in->aux == IRI_EXIT)
					m->fixed = 0;   /* calls into WASI */
			}
		}
	fn->frame = w_align(fn->frame, 16);
	arena_reset(&m->tmp);
}

struct cursor { uint32_t id, block, ins; };

/* Iterative postorder. On a back edge keep the deepest direct path as
 * a lower estimate and propagate the need for a checked reserve. */
static void visit(struct w_module *m, uint32_t root, uint8_t *state, struct cursor *path)
{
	uint32_t n = 1;
	path[0] = (struct cursor){root, 0, 0};
	state[root] = 1;
	while (n) {
		struct cursor *p = &path[n - 1];
		struct w_func *fn = &m->funcs[p->id];
		if (p->block == fn->ir->nblocks) {
			fn->depth += fn->frame;
			state[p->id] = 2;
			n--;
			continue;
		}
		const struct ir_block *bb = &fn->ir->blocks[p->block];
		if (p->ins == bb->n) {
			p->block++;
			p->ins = 0;
			continue;
		}
		const struct ir_insn *in = &bb->ins[p->ins];
		if (in->op == IR_CALL) {
			uint32_t id = in->callee->mark;
			if (!state[id]) {
				state[id] = 1;
				path[n++] = (struct cursor){id, 0, 0};
				continue;   /* resume at this call */
			}
			const struct w_func *child = &m->funcs[id];
			fn->unknown |= state[id] == 1 || child->unknown;
			if (state[id] == 2 && child->depth > fn->depth) {
				fn->depth = child->depth;
				fn->next = id;
			}
		}
		p->ins++;
	}
}

void w_plan_stack(struct w_module *m)
{
	m->fixed = m->optimize && !m->debug && !m->command && !m->nimports && m->hook == IR_NONE &&
		   !(m->flags & (HOST_OPT_CHECK_ROOTS | HOST_OPT_STATICS));
	for (uint32_t i = 0; i < m->nfuncs; i++)
		layout(m, &m->funcs[i]);
	uint8_t *state = arena_alloc(&m->tmp, m->nfuncs);
	struct cursor *path = arena_alloc(&m->tmp, m->nfuncs * sizeof *path);
	uint64_t depth = 0;
	int unknown = 0;
	for (uint32_t i = 0; i < m->nfuncs; i++) {
		if (!state[i])
			visit(m, i, state, path);
		const struct w_func *fn = &m->funcs[i];
		unknown |= fn->unknown;
		if (fn->depth > depth && i != m->hook)
			depth = fn->depth;
	}
	arena_reset(&m->tmp);
	/* A hook can run on top of any live frame. Its guard precludes a
	 * second activation. No frame is pushed on stack overflow. */
	if (m->hook != IR_NONE)
		depth += m->funcs[m->hook].depth;
	if (unknown)
		m->fixed = 0;
	m->img->stack_bound = unknown ? 0 : depth;
	m->img->stack_size = depth + (unknown && depth ? 1024 * 1024 : 0);
	if ((uint64_t)w_align(m->end, 16) + m->img->stack_size > W_MAX_MEMORY)
		error_plain("wasm32: statics and stack exceed W_MAX_MEMORY = %u bytes", W_MAX_MEMORY);
}

/* In a closed acyclic module, a callee's maximum remaining depth is
 * at most the caller's minus its frame. Placing frames this far from
 * the top gives each active frame a disjoint range, reusing space for
 * siblings and removing the stack pointer and its updates altogether. */
void w_frame_addr(struct w_gen *g, uint32_t off)
{
	if (g->m->fixed) {
		w_i32(g, w_align(g->m->end, 16) + (uint32_t)(g->m->img->stack_size - g->fn->depth) + off);
	} else {
		w_get(g, g->fp);
		if (off) {
			w_i32(g, off);
			w_op(g, W_I32_ADD);
		}
	}
}

void w_print_stack(const struct w_module *m, FILE *out)
{
	const struct a64_image *img = m->img;
	fprintf(out, "WebAssembly linear stack: %" PRIu64 " bytes reserved", img->stack_size);
	if (img->stack_size)
		fprintf(out, " (%s)", m->fixed ? "fixed frames" :
			img->stack_bound ? "checked frames" : "checked frames, no static bound");
	fprintf(out, "\n");
	for (uint32_t i = 0; i < m->nfuncs; i++) {
		const struct w_func *fn = &m->funcs[i];
		if (!fn->ir || (!fn->export_as && i != m->hook))
			continue;
		fprintf(out, "  %s", fn->export_as ? fn->export_as : fn->name);
		if (fn->unknown && img->stack_size) {
			fprintf(out, ": no static bound\n");
			continue;
		}
		fprintf(out, ": %" PRIu64 " bytes", fn->depth);
		if (fn->depth)
			for (uint32_t j = i; j != IR_NONE; j = m->funcs[j].next)
				fprintf(out, "%s%s (%u)", j == i ? " via " : " -> ",
					m->funcs[j].name, m->funcs[j].frame);
		fprintf(out, "\n");
	}
}
