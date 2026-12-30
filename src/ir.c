/* The IR: builder, printer and verifier. docs/ir.md is the spec; the
 * section numbers below refer to it. ir_lower.c builds the IR from the
 * typed AST with the builder functions here. */

#include "ir.h"
#include "opt.h"
#include "simd.h"
#include "calls.h"
#include "comptime.h"
#include "manifest.h"

#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- names --------------------------------------------------------------- */

static const struct {
	const char *name;
	unsigned flags;
} ops[IR__COUNT] = {
#define X(name, s, f) [IR_##name] = {s, f},
	IR_OPS(X)
#undef X
};

static const char *const trap_names[IRT__COUNT] = {
#define X(name, s) [IRT_##name] = s,
	IR_TRAPS(X)
#undef X
};

static const char *const intrinsic_names[IRI__COUNT] = {
#define X(name, s) [IRI_##name] = s,
	IR_INTRINSICS(X)
#undef X
};

static const char *const space_names[] = {"", "ram", "flash", "eeprom", "mapped", "io"};

const char *ir_op_name(int op)
{
	return op >= 0 && op < IR__COUNT ? ops[op].name : "?";
}

unsigned ir_op_flags(int op)
{
	return op >= 0 && op < IR__COUNT ? ops[op].flags : 0;
}

const char *ir_space_name(int space)
{
	return space >= 0 && space <= IRS_IO ? space_names[space] : "?";
}

int ir_space_of(const char *name)
{
	if (!name)
		return IRS_NONE;
	for (int i = IRS_RAM; i <= IRS_IO; i++)
		if (!strcmp(space_names[i], name))
			return i;
	return IRS_NONE;
}

const char *ir_trap_name(int reason)
{
	return reason >= 0 && reason < IRT__COUNT ? trap_names[reason] : "?";
}

const char *ir_intrinsic_name(int id)
{
	return id >= 0 && id < IRI__COUNT ? intrinsic_names[id] : "?";
}

int64_t ir_unit_scale(const char *name)
{
	static const struct { const char *n; int64_t s; } t[] = {
		{"ns", 1}, {"us", 1000}, {"ms", 1000000}, {"s", 1000000000},
		{"min", 60000000000LL}, {"h", 3600000000000LL},
		{"hz", 1}, {"khz", 1000}, {"mhz", 1000000}, {"baud", 1},
		{"v", 1000}, {"mv", 1}, {"cycles", 1},
	};
	const char *dot = name ? strchr(name, '.') : NULL;
	const char *u = dot ? dot + 1 : name ? name : "";
	for (size_t i = 0; i < sizeof t / sizeof *t; i++)
		if (!strcmp(t[i].n, u))
			return t[i].s;
	return 1;
}

int ir_is_niche(const struct type *t)
{
	return t && t->kind == TY_OPTION && t->a && t->a->kind == TY_REF;
}

uint32_t ir_field_offset(struct type *t, const struct ir_insn *in)
{
	struct type *ft[256];
	uint32_t offs[256];
	type_layout(t);
	if (in->op == IR_FIELD) {
		uint32_t n = type_fields(t, ft, offs, 256);
		return in->k < n && offs[in->k] != UINT32_MAX ? offs[in->k] : 0;
	}
	if (t->kind == TY_OPTION || t->kind == TY_RESULT)
		return ir_is_niche(t) ? 0 : (t->align ? t->align : 1u);
	int64_t tag;
	uint32_t ts = 1, po = 0;
	uint32_t n = type_variant(t, in->k, &tag, &ts, &po, ft, offs, 256);
	return po + (in->j < n ? offs[in->j] : 0);
}

uint32_t ir_tag_size(struct type *t)
{
	if (t->kind == TY_ENUM) {
		int64_t tag;
		uint32_t ts = 1, po = 0;
		struct type *ft[256];
		uint32_t offs[256];
		type_variant(t, 0, &tag, &ts, &po, ft, offs, 256);
		return ts;
	}
	return 1;
}

int ir_is_scalar(const struct type *t)
{
	if (!t)
		return 0;
	switch (t->kind) {
	case TY_INT: case TY_BOOL: case TY_UNITQ: case TY_REF: case TY_BITS:
	case TY_FUTURE: case TY_HANDLE: case TY_PTR:
		return 1;
	case TY_FLOAT:  /* an f32 or f64, its bits (§2.6) */
		return t->bits == 32 || t->bits == 64;
	case TY_SIMD:   /* a vector of lanes (docs/simd.md §4.1) */
		return t->len != 0;
	case TY_OPAQUE:
		return t->n == 0 && t->name && !strcmp(t->name, "Str");
	default:
		return 0;
	}
}

/* A bits(uN) value is its uN in a register. */
static const struct type *norm(const struct type *t)
{
	return t && t->kind == TY_BITS ? t->a : t;
}

static int is_ref_t(const struct type *t)
{
	return t && t->kind == TY_REF;
}

static int rep_space(const struct type *t)
{
	int s = ir_space_of(t->name);
	return s ? s : IRS_RAM;
}

static int endian_suffix_eq(const struct type *a, const struct type *b)
{
	size_t la = a->name ? strlen(a->name) : 0, lb = b->name ? strlen(b->name) : 0;
	return la >= 2 && lb >= 2 && !strcmp(a->name + la - 2, b->name + lb - 2);
}

static int same_rep(const struct type *a, const struct type *b, int depth, int mapped)
{
	a = norm(a);
	b = norm(b);
	if (a == b)
		return 1;
	if (!a || !b || a->kind != b->kind || depth > 32)
		return 0;
	struct type *fa[256], *fb[256];
	uint32_t oa[256], ob[256];
	switch (a->kind) {
	case TY_INT:
		if (!a->bits || a->bits != b->bits || ((a->flags | b->flags) & INT_VAR) ||
		    ((a->flags ^ b->flags) & INT_ENDIAN))
			return 0;
		return !(a->flags & INT_ENDIAN) || endian_suffix_eq(a, b);
	case TY_REF:
		return (rep_space(a) == rep_space(b) ||
			(mapped && rep_space(a) <= IRS_FLASH && rep_space(b) <= IRS_FLASH)) &&
		       a->b == b->b && same_rep(a->a, b->a, depth + 1, mapped);
	case TY_ARRAY:
		return a->sub == b->sub && a->len == b->len && same_rep(a->a, b->a, depth + 1, mapped);
	case TY_STRUCT: case TY_TUPLE: {
		struct type *ta = (struct type *)a, *tb = (struct type *)b;
		if (type_layout(ta) != 0 || type_layout(tb) != 0 || ta->size != tb->size ||
		    ta->align != tb->align)
			return 0;
		uint32_t na = type_fields(ta, fa, oa, 256), nb = type_fields(tb, fb, ob, 256);
		if (na != nb || na > 256)
			return 0;
		for (uint32_t i = 0; i < na; i++)
			if (oa[i] != ob[i] || !same_rep(fa[i], fb[i], depth + 1, mapped))
				return 0;
		return 1;
	}
	case TY_OPTION: case TY_RESULT: {
		struct type *ta = (struct type *)a, *tb = (struct type *)b;
		if (type_layout(ta) != 0 || type_layout(tb) != 0 || ta->size != tb->size)
			return 0;
		return same_rep(a->a, b->a, depth + 1, mapped) &&
		       (a->kind == TY_OPTION || same_rep(a->b, b->b, depth + 1, mapped));
	}
	default:
		return 0;
	}
}

int ir_same_rep(const struct type *a, const struct type *b)
{
	return same_rep(a, b, 0, 0);
}

int ir_flash_is_ram(const struct program *p)
{
	return p && (manifest_bus_part(p->manifest) || p->host_mf != NULL);
}

int ir_same_rep_mapped(const struct type *a, const struct type *b)
{
	return same_rep(a, b, 0, 1);
}

/* ---- builder ------------------------------------------------------------- */

static void *grow(arena *a, void *p, uint32_t n, uint32_t *cap, size_t sz)
{
	if (n < *cap)
		return p;
	uint32_t nc = *cap ? *cap * 2 : 8;
	void *q = arena_alloc(a, nc * sz);
	if (p)
		memcpy(q, p, (size_t)*cap * sz);
	*cap = nc;
	return q;
}

struct ir_program *ir_new(struct program *p)
{
	arena a = {0};
	struct ir_program *ir = arena_alloc(&a, sizeof *ir);
	ir->a = a;
	ir->p = p;
	ir->stage = "lower";
	return ir;
}

void ir_free(struct ir_program *ir)
{
	if (!ir)
		return;
	ir_free(ir->linked);
	for (int k = 0; k < 4; k++)
		ir_free(ir->loaded[k]);
	arena a = ir->a;  /* ir lives in its own arena */
	arena_free(&a);
}

struct ir_func *ir_func_new(struct ir_program *ir, const char *name)
{
	struct ir_func *f = arena_alloc(&ir->a, sizeof *f);
	f->name = name;
	ir->funcs = grow(&ir->a, ir->funcs, ir->nfuncs, &ir->capfuncs, sizeof *ir->funcs);
	ir->funcs[ir->nfuncs++] = f;
	return f;
}

uint32_t ir_reg_new(struct ir_program *ir, struct ir_func *f, struct type *ty, const char *name)
{
	f->regs = grow(&ir->a, f->regs, f->nregs, &f->capregs, sizeof *f->regs);
	f->regs[f->nregs].ty = ty;
	f->regs[f->nregs].name = name;
	return f->nregs++;
}

uint32_t ir_slot_new(struct ir_program *ir, struct ir_func *f, struct type *ty, const char *name)
{
	f->slots = grow(&ir->a, f->slots, f->nslots, &f->capslots, sizeof *f->slots);
	f->slots[f->nslots].ty = ty;
	f->slots[f->nslots].name = name;
	return f->nslots++;
}

uint32_t ir_block_new(struct ir_program *ir, struct ir_func *f)
{
	f->blocks = grow(&ir->a, f->blocks, f->nblocks, &f->capblocks, sizeof *f->blocks);
	memset(&f->blocks[f->nblocks], 0, sizeof *f->blocks);
	return f->nblocks++;
}

struct ir_insn *ir_append(struct ir_program *ir, struct ir_func *f, uint32_t b,
			  const struct ir_insn *in)
{
	assert(b < f->nblocks);
	struct ir_block *bb = &f->blocks[b];
	bb->ins = grow(&ir->a, bb->ins, bb->n, &bb->cap, sizeof *bb->ins);
	struct ir_insn *c = &bb->ins[bb->n++];
	*c = *in;
	if (in->n) {
		c->a = arena_alloc(&ir->a, in->n * sizeof *c->a);
		memcpy(c->a, in->a, in->n * sizeof *c->a);
	}
	if (in->nsucc) {
		c->succ = arena_alloc(&ir->a, in->nsucc * sizeof *c->succ);
		memcpy(c->succ, in->succ, in->nsucc * sizeof *c->succ);
	}
	return c;
}

struct ir_static *ir_static_new(struct ir_program *ir, const char *name, struct type *ty,
				int space)
{
	struct ir_static *s = arena_alloc(&ir->a, sizeof *s);
	s->name = name;
	s->ty = ty;
	s->space = (uint8_t)space;
	s->id = ir->nstatic_ids++;
	ir->statics = grow(&ir->a, ir->statics, ir->nstatics, &ir->capstatics,
			   sizeof *ir->statics);
	ir->statics[ir->nstatics++] = s;
	return s;
}

struct ir_static *ir_ref_static(const struct ir_static *s, const struct cval *target)
{
	for (uint32_t i = 0; s && i < s->nrefs; i++)
		if (s->refs[i].target == target)
			return s->refs[i].s;
	return NULL;
}

static const char *core_name(struct ir_program *ir, uint32_t k, const char *name)
{
	char buf[512];
	snprintf(buf, sizeof buf, "core%u.%s", k, name);
	return arena_strndup(&ir->a, buf, strlen(buf));
}

/* A thread program's name for its function or static (docs/threads.md §2). */
static const char *thread_name(struct ir_program *ir, uint32_t k, const char *name)
{
	char buf[512];
	snprintf(buf, sizeof buf, "thread%u.%s", k, name);
	return arena_strndup(&ir->a, buf, strlen(buf));
}

static int same_by_name(const struct ir_static *s)
{
	/* the data stacks' region and tops, and flash tables made from a
	 * declaration without one of their own (a program's Image, a
	 * variable-mode enum's sizes): one of each in the image; the async
	 * lowering's own (an executor's ready masks and timer queue, a task's
	 * slots) are each program's, as are string literals */
	return !s->decl && (!strncmp(s->name, "ds.", 3) ||
			    (s->space == IRS_FLASH && strncmp(s->name, "str.", 4) &&
			     strncmp(s->name, "comptime.", 9)));
}

/* Whether k's static s is the one of ir's declaration: what the statics
 * rule lets two programs reach is immutable or shared, one address for
 * both; the standard library's mutable statics are each program's, as its
 * code is (docs/cores.md §2, §3). */
static int same_by_decl(const struct ir_static *s)
{
	return s->space == IRS_FLASH || !s->decl->mod || !s->decl->mod->std ||
	       calls_shared_decl(s->decl);
}

void ir_link(struct ir_program *ir, struct ir_program *k)
{
	uint32_t core = k->core, th = k->thread;
	/* IR dumps can link before mconst resolves declaration queries. */
	uint32_t query_base = ir->nqueries;
	for (uint32_t i = 0; i < k->nqueries; i++) {
		ir->queries = grow(&ir->a, ir->queries, ir->nqueries, &ir->capqueries, sizeof *ir->queries);
		ir->queries[ir->nqueries++] = k->queries[i];
	}
	/* each static of k: one of ir's (by declaration, or by name for the
	 * compiler's own), or a static of its own, appended; a thread
	 * program's data stacks are its own (docs/threads.md §2), and the
	 * queues, shared statics the lowering makes, one by name (§6) */
	struct ir_static **map = arena_alloc(&ir->a, (k->nstatic_ids + 1) * sizeof *map);
	memset(map, 0, (k->nstatic_ids + 1) * sizeof *map);
	for (uint32_t i = 0; i < k->nstatics; i++) {
		struct ir_static *s = k->statics[i], *t = NULL;
		int by_name = (same_by_name(s) && !(th && !strncmp(s->name, "ds.", 3))) ||
			      (s->shared && !s->decl);
		for (uint32_t j = 0; j < ir->nstatics && !t; j++) {
			struct ir_static *u = ir->statics[j];
			if (s->decl ? u->decl == s->decl && same_by_decl(s) : (by_name && !u->decl &&
								       !strcmp(u->name, s->name)))
				t = u;
		}
		if (!t) {
			int clash = 0;
			for (uint32_t j = 0; j < ir->nstatics && !clash; j++)
				clash = !strcmp(ir->statics[j]->name, s->name);
			if (clash)
				s->name = th ? thread_name(ir, th, s->name) : core_name(ir, core, s->name);
			/* a thread program's own: its block's (docs/threads.md §4) */
			if (th && s->space == IRS_RAM && !s->shared &&
			    !(s->decl && calls_shared_decl(s->decl)))
				s->thread = (uint8_t)th;
			ir->statics = grow(&ir->a, ir->statics, ir->nstatics, &ir->capstatics,
					   sizeof *ir->statics);
			ir->statics[ir->nstatics++] = s;
			t = s;
		}
		map[s->id] = t;
	}
	/* the statics k's initial values refer to: ir's (docs: ir_ref) */
	for (uint32_t i = 0; i < k->nstatics; i++) {
		struct ir_static *t = map[k->statics[i]->id];
		if (t != k->statics[i])
			continue;   /* one of ir's already, with its own */
		for (uint32_t j = 0; j < t->nrefs; j++)
			if (t->refs[j].s && t->refs[j].s->id <= k->nstatic_ids && map[t->refs[j].s->id])
				t->refs[j].s = map[t->refs[j].s->id];
	}
	for (uint32_t i = 0; i < k->nfuncs; i++) {
		struct ir_func *f = k->funcs[i];
		f->core = (uint8_t)core;
		f->thread = (uint8_t)th;
		if (th)
			f->name = thread_name(ir, th, f->name);
		else if (strncmp(f->name, "core.", 5))   /* its block keeps its name */
			f->name = core_name(ir, core, f->name);
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t n = 0; n < f->blocks[b].n; n++) {
				struct ir_insn *in = &f->blocks[b].ins[n];
				if (in->op == IR_INTRINSIC && in->aux == IRI_REACHABLE)
					in->k += query_base;
				if (in->glob && in->glob->id < k->nstatic_ids && map[in->glob->id] &&
				    in->glob != map[in->glob->id])
					in->glob = map[in->glob->id];
			}
		ir->funcs = grow(&ir->a, ir->funcs, ir->nfuncs, &ir->capfuncs, sizeof *ir->funcs);
		ir->funcs[ir->nfuncs++] = f;
	}
	/* its vectors join ir's, by number; a vector both programs bind has
	 * a handler of each, core 0's first, which the backend dispatches by
	 * the core that takes it (docs/cores.md §2) */
	for (uint32_t i = 0; i < k->nvectors; i++)
		for (uint32_t j = 0; j < ir->nvectors; j++) {
			/* one library handler bound by both programs to one line: right
			 * where its module says each core's runs on what is its own
			 * (PER_CORE: the IO bank's PROCn registers, a core's FIFO, the
			 * NVIC's banked lines), else the two would take each other's
			 * events (one INTE register for both cores) */
			const struct ir_func *f = ir->vectors[j].fn, *g = k->vectors[i].fn;
			if (ir->vectors[j].number != k->vectors[i].number || !f || !g || f->decl != g->decl ||
			    !g->decl || !g->decl->mod || !g->decl->mod->std ||
			    symtab_get(&g->decl->mod->items, intern_cstr(&ir->p->names, "PER_CORE")))
				continue;
			error_at(core < 4 && ir->p->cores[core] ? ir->p->cores[core]->nsp : g->sp, "vector %s has a handler in the programs of core "
				 "0 and core %u, %s.%s, whose interrupt enables are one register for both "
				 "cores: give the waits on this peripheral to one core's program "
				 "(docs/concept.md)", k->vectors[i].name, core, g->decl->mod->name,
				 g->decl->name);
		}
	if (k->nvectors) {
		uint32_t n = ir->nvectors + k->nvectors, a = 0, b = 0, m = 0;
		struct ir_vector *v = arena_alloc(&ir->a, n * sizeof *v);
		while (a < ir->nvectors || b < k->nvectors)
			v[m++] = b == k->nvectors || (a < ir->nvectors &&
						      ir->vectors[a].number <= k->vectors[b].number)
				? ir->vectors[a++] : k->vectors[b++];
		ir->vectors = v;
		ir->nvectors = n;
	}
	if (th) {
		/* a thread program binds no vector: signals are main's (§7) */
		for (uint32_t i = 0; i < k->nvectors; i++)
			error_at(k->vectors[i].fn ? k->vectors[i].fn->sp : ir->p->threads[th - 1]->nsp,
				 "the program of thread %s binds %s; signals are delivered to main's "
				 "program, and a thread program handles none (docs/stdlib.md)",
				 ir->p->threads[th - 1]->name, k->vectors[i].name);
		k->nvectors = 0;
		if (k->ds_region) {
			ir->tds_region[th] = map[k->ds_region->id];
			for (uint32_t d = 0; d < IR_MAX_DS; d++)
				if (k->ds_top[d])
					ir->tds_top[th][d] = map[k->ds_top[d]->id];
			if (k->nds > ir->nds)
				ir->nds = k->nds;
		}
		struct ir_func *e = k->nentries ? k->entries[0] : NULL;
		for (uint32_t i = 0; i < k->nentries; i++)
			if (k->entries[i]->flags & IRF_START)
				e = k->entries[i];
		ir->thread_entry[th] = e;
		if (th > ir->nthreads)
			ir->nthreads = th;
	} else if (k->ds_region) {
		ir->ds_region = map[k->ds_region->id];
		for (uint32_t d = 0; d < IR_MAX_DS; d++)
			if (k->ds_top[d]) {
				ir->ds_top[d] = map[k->ds_top[d]->id];
				ir->ds_base[d] = k->ds_base[d];
				ir->ds_share[d] = k->ds_share[d];
			}
		if (k->nds > ir->nds)
			ir->nds = k->nds;
	}
	for (uint32_t i = 0; i < k->nstatics; i++)   /* ids in ir's numbering */
		if (map[k->statics[i]->id] == k->statics[i])
			k->statics[i]->id = ir->nstatic_ids++;
	for (uint32_t i = 0; i < k->nchecks; i++) {
		ir->checks = grow(&ir->a, ir->checks, ir->nchecks, &ir->capchecks, sizeof *ir->checks);
		ir->checks[ir->nchecks++] = k->checks[i];
	}
	if (k->nstates) {
		struct ir_state **st = arena_alloc(&ir->a, (ir->nstates + k->nstates) * sizeof *st);
		if (ir->nstates)   /* never memcpy from NULL, even 0 bytes */
			memcpy(st, ir->states, ir->nstates * sizeof *st);
		memcpy(st + ir->nstates, k->states, k->nstates * sizeof *st);
		ir->states = st;
		ir->nstates += k->nstates;
	}
	if (k->ninlined) {
		struct ir_inlined *in = arena_alloc(&ir->a, (ir->ninlined + k->ninlined) * sizeof *in);
		if (ir->ninlined)
			memcpy(in, ir->inlined, ir->ninlined * sizeof *in);
		memcpy(in + ir->ninlined, k->inlined, k->ninlined * sizeof *in);
		ir->inlined = in;
		ir->ninlined += k->ninlined;
	}
	struct ir_func **en = arena_alloc(&ir->a, (ir->nentries + k->nentries + 1) * sizeof *en);
	if (ir->nentries)
		memcpy(en, ir->entries, ir->nentries * sizeof *en);
	if (k->nentries)
		memcpy(en + ir->nentries, k->entries, k->nentries * sizeof *en);
	ir->entries = en;
	ir->nentries += k->nentries;
	k->linked = ir->linked;
	ir->linked = k;
}

/* A block whose only predecessor ends in `br` to it joins that
 * predecessor. */
static void merge_blocks(struct ir_program *ir, struct ir_func *f, arena *a)
{
	uint32_t nb = f->nblocks;
	uint32_t *npred = arena_alloc(a, nb * sizeof *npred);
	for (uint32_t b = 0; b < nb; b++) {
		struct ir_block *bb = &f->blocks[b];
		struct ir_insn *t = bb->n ? &bb->ins[bb->n - 1] : NULL;
		for (uint32_t k = 0; t && (ir_op_flags(t->op) & IR_TERM) && k < t->nsucc; k++)
			if (t->succ[k] < nb)
				npred[t->succ[k]]++;
	}
	for (uint32_t b = 0; b < nb; b++) {
		struct ir_block *bb = &f->blocks[b];
		while (bb->n && bb->ins[bb->n - 1].op == IR_BR) {
			uint32_t s = bb->ins[bb->n - 1].succ[0];
			if (s == 0 || s == b || s >= nb || npred[s] != 1)
				break;
			struct ir_block *sb = &f->blocks[s];
			uint32_t n = bb->n - 1 + sb->n;
			struct ir_insn *ins = arena_alloc(&ir->a, (n ? n : 1) * sizeof *ins);
			memcpy(ins, bb->ins, (bb->n - 1) * sizeof *ins);
			memcpy(ins + bb->n - 1, sb->ins, sb->n * sizeof *ins);
			bb->ins = ins;
			bb->n = bb->cap = n;
			sb->n = 0;
			npred[s] = 0;
		}
	}
}

/* Drops unreachable blocks and numbers the rest in reverse postorder. */
static void order_blocks(struct ir_func *f)
{
	if (!f->nblocks)
		return;
	arena a = {0};
	uint32_t nb = f->nblocks;
	uint32_t *order = arena_alloc(&a, nb * sizeof *order);  /* postorder */
	uint32_t *map = arena_alloc(&a, nb * sizeof *map);
	uint32_t *stack = arena_alloc(&a, nb * sizeof *stack), *next = arena_alloc(&a, nb * sizeof *next);
	uint8_t *seen = arena_alloc(&a, nb);
	uint32_t sp = 0, n = 0;
	/* Depth first, successors last to first, so that the reverse
	 * postorder lists a branch's arms in order and a loop's body before
	 * its exit. */
	seen[0] = 1;
	stack[sp++] = 0;
	while (sp) {
		uint32_t b = stack[sp - 1];
		struct ir_block *bb = &f->blocks[b];
		struct ir_insn *t = bb->n && (ir_op_flags(bb->ins[bb->n - 1].op) & IR_TERM)
			? &bb->ins[bb->n - 1] : NULL;
		uint32_t ns = t ? t->nsucc : 0;
		if (next[b] < ns) {
			uint32_t s = t->succ[ns - 1 - next[b]++];
			if (s < nb && !seen[s]) {
				seen[s] = 1;
				stack[sp++] = s;
			}
			continue;
		}
		order[n++] = b;
		sp--;
	}
	struct ir_block *old = arena_alloc(&a, nb * sizeof *old);
	memcpy(old, f->blocks, nb * sizeof *old);
	for (uint32_t i = 0; i < nb; i++)
		map[i] = IR_NONE;
	for (uint32_t i = 0; i < n; i++) {
		map[order[n - 1 - i]] = i;
		f->blocks[i] = old[order[n - 1 - i]];
	}
	f->nblocks = n;
	for (uint32_t i = 0; i < n; i++)
		for (uint32_t j = 0; j < f->blocks[i].n; j++) {
			struct ir_insn *in = &f->blocks[i].ins[j];
			for (uint32_t k = 0; k < in->nsucc; k++)
				in->succ[k] = map[in->succ[k]];
		}
	arena_free(&a);
}

/* Branches to a block that only branches on go straight to where it
 * goes; a cbr whose arms meet becomes a br. */
static void thread_jumps(struct ir_func *f)
{
	uint32_t nb = f->nblocks;
	for (uint32_t b = 0; b < nb; b++) {
		struct ir_block *bb = &f->blocks[b];
		if (!bb->n || !(ir_op_flags(bb->ins[bb->n - 1].op) & IR_TERM))
			continue;
		struct ir_insn *t = &bb->ins[bb->n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++) {
			uint32_t s = t->succ[k];
			for (uint32_t hops = 0; hops < nb && s < nb && s != 0; hops++) {
				struct ir_block *sb = &f->blocks[s];
				if (sb->n != 1 || sb->ins[0].op != IR_BR || sb->ins[0].succ[0] == s)
					break;
				s = sb->ins[0].succ[0];
			}
			t->succ[k] = s;
		}
		if (t->op == IR_CBR && t->succ[0] == t->succ[1]) {
			t->op = IR_BR;
			t->n = 0;
			t->nsucc = 1;
		}
	}
}

void ir_prune(struct ir_program *ir, struct ir_func *f)
{
	arena a = {0};
	thread_jumps(f);
	order_blocks(f);
	merge_blocks(ir, f, &a);
	order_blocks(f);
	arena_free(&a);
}

/* ---- printer ------------------------------------------------------------- */

struct sbuf {
	char *p;
	size_t n, len;
};

static void put(struct sbuf *b, const char *s)
{
	size_t l = strlen(s);
	if (b->len + 1 < b->n) {
		size_t room = b->n - 1 - b->len;
		memcpy(b->p + b->len, s, l < room ? l : room);
		b->p[b->len + (l < room ? l : room)] = 0;
	}
	b->len += l;
}

static void putf(struct sbuf *b, const char *fmt, ...) DIAG_PRINTF(2, 3);
static void putf(struct sbuf *b, const char *fmt, ...)
{
	char tmp[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(tmp, sizeof tmp, fmt, ap);
	va_end(ap);
	put(b, tmp);
}

static void put_type(struct sbuf *b, const struct type *t)
{
	char tmp[256];
	put(b, type_str(t, tmp, sizeof tmp));
}

static const struct type *reg_type(const struct ir_func *f, uint32_t r)
{
	return f && r < f->nregs ? f->regs[r].ty : NULL;
}

static void put_opnd(struct sbuf *b, const struct ir_func *f, const struct ir_opnd *o,
		     const struct type *as)
{
	if (o->kind == IRO_REG) {
		putf(b, "%%%u", o->reg);
	} else if (as && as->kind == TY_BOOL) {
		put(b, o->imm ? "true" : "false");
	} else if (as && as->kind == TY_FLOAT) {
		/* an f32 or f64's bits, printed as the number (§2.6) */
		char t[48];
		if (as->bits == 64) {
			uint64_t w = (uint64_t)o->imm;
			double x;
			memcpy(&x, &w, 8);
			snprintf(t, sizeof t, "%.17g", x);
		} else {
			uint32_t w = (uint32_t)o->imm;
			float x;
			memcpy(&x, &w, 4);
			snprintf(t, sizeof t, "%.9g", (double)x);
		}
		put(b, t);
		if (!strpbrk(t, ".eni"))
			put(b, ".0");
	} else {
		putf(b, "%lld", (long long)o->imm);
	}
	(void)f;
}

static void put_args(struct sbuf *b, const struct ir_func *f, const struct ir_insn *in,
		     uint32_t from)
{
	for (uint32_t i = from; i < in->n; i++) {
		if (i > from)
			put(b, ", ");
		put_opnd(b, f, &in->a[i], NULL);
	}
}

static void put_io(struct sbuf *b, const struct ir_insn *in)
{
	putf(b, "%s@0x%02llx", in->name ? in->name : "", (unsigned long long)in->a[0].imm);
}

static void put_span(struct sbuf *b, span sp)
{
	uint32_t line = 0, col = 0;
	if (diag_file(sp.file))
		diag_line_col(sp.file, sp.start, &line, &col);
	putf(b, " @%u:%u", line, col);
}

/* The type an immediate operand of in is printed as (for true/false). */
static const struct type *opnd_type(const struct ir_func *f, const struct ir_insn *in)
{
	if (in->dst != IR_NONE && in->op == IR_COPY)
		return reg_type(f, in->dst);
	if (in->op == IR_RET)
		return f ? f->ret : NULL;
	if (in->op == IR_CBR)
		return NULL;
	for (uint32_t i = 0; i < in->n; i++)
		if (in->a[i].kind == IRO_REG)
			return reg_type(f, in->a[i].reg);
	return NULL;
}

const char *ir_insn_str(const struct ir_func *f, const struct ir_insn *in, char *buf, size_t n)
{
	struct sbuf b = {buf, n, 0};
	if (n)
		buf[0] = 0;
	const struct type *ot = opnd_type(f, in);
	if (in->dst != IR_NONE) {
		putf(&b, "%%%u: ", in->dst);
		put_type(&b, reg_type(f, in->dst));
		put(&b, " = ");
	}
	put(&b, ir_op_name(in->op));
	switch (in->op) {
	case IR_LOAD: case IR_STORE: case IR_MEMCPY: case IR_GET_TAG: case IR_NEXT_VARIANT:
	case IR_FIELD_RMW:
		putf(&b, ".%s", ir_space_name(in->space));
		break;
	default:
		break;
	}
	switch (in->op) {
	case IR_ADDR:
		putf(&b, " $%u", in->k);
		break;
	case IR_GLOBAL:
		putf(&b, " @%s", in->glob ? in->glob->name : "?");
		break;
	case IR_FIELD:
		put(&b, " ");
		put_opnd(&b, f, &in->a[0], NULL);
		if (in->name)
			putf(&b, ", %s", in->name);
		else
			putf(&b, ", %u", in->k);
		break;
	case IR_PAYLOAD:
		put(&b, " ");
		put_opnd(&b, f, &in->a[0], NULL);
		putf(&b, ", %s.%u", in->name ? in->name : "?", in->j);
		break;
	case IR_LOAD:
		put(&b, " ");
		if (in->space == IRS_IO && in->n && in->a[0].kind == IRO_IMM)
			put_io(&b, in);
		else
			put_args(&b, f, in, 0);
		break;
	case IR_STORE:
		put(&b, " ");
		if (in->space == IRS_IO && in->n && in->a[0].kind == IRO_IMM) {
			put_io(&b, in);
			if (in->n > 1) {
				put(&b, ", ");
				put_opnd(&b, f, &in->a[1], NULL);
			}
		} else {
			put_args(&b, f, in, 0);
		}
		break;
	case IR_MEMCPY: case IR_FILL:
		put(&b, " ");
		put_args(&b, f, in, 0);
		put(&b, " : ");
		put_type(&b, in->ty);
		break;
	case IR_SET_TAG:
		put(&b, " ");
		put_opnd(&b, f, &in->a[0], NULL);
		putf(&b, ", %u", in->k);
		break;
	case IR_CALL: case IR_FUTURE: case IR_SPAWN:
		putf(&b, " @%s(", in->callee ? in->callee->name : "?");
		put_args(&b, f, in, 0);
		put(&b, ")");
		if (in->op == IR_SPAWN)
			putf(&b, " site %u%s", in->k, in->aux ? " wait" : "");
		if (in->sret != IR_NONE)
			putf(&b, " -> [%%%u]", in->sret);
		break;
	case IR_FNADDR:
		putf(&b, " @%s", in->callee ? in->callee->name : "?");
		break;
	case IR_INTRINSIC:
		putf(&b, " %s", ir_intrinsic_name(in->aux));
		if (in->name && in->aux == IRI_ROOT_CHECK) {  /* the roots, as messages name them */
			put(&b, "(");
			put_args(&b, f, in, 0);
			putf(&b, ") \"%s\"", in->name);
			break;
		}
		if (in->name)
			putf(&b, ".%s", in->name);
		put(&b, "(");
		put_args(&b, f, in, 0);
		put(&b, ")");
		if (in->sret != IR_NONE)
			putf(&b, " -> [%%%u]", in->sret);
		break;
	case IR_AWAIT_TAKE:
		put(&b, " ");
		put_args(&b, f, in, 0);
		if (in->sret != IR_NONE)
			putf(&b, " -> [%%%u]", in->sret);
		break;
	case IR_CHECK_ADD: case IR_CHECK_SUB: case IR_CHECK_MUL: case IR_CHECK_DIV:
	case IR_CHECK_NEG: case IR_CHECK_SHIFT:
		put(&b, " ");
		put_args(&b, f, in, 0);
		put(&b, " : ");
		put_type(&b, in->ty);
		put_span(&b, in->sp);
		break;
	case IR_CHECK_LT: case IR_CHECK_LE:
		put(&b, " ");
		put_args(&b, f, in, 0);
		put_span(&b, in->sp);
		break;
	case IR_FIELD_RMW:
		put(&b, " ");
		if (in->n)
			put_io(&b, in);
		if (in->n > 1) {
			put(&b, ", ");
			put_opnd(&b, f, &in->a[1], NULL);
		}
		putf(&b, ", mask 0x%02x, shift %u, width %u, keep 0x%02x", in->mask, in->k, in->j,
		     in->keep);
		break;
	case IR_BR:
		putf(&b, " bb%u", in->nsucc ? in->succ[0] : 0);
		break;
	case IR_CBR:
		put(&b, " ");
		put_args(&b, f, in, 0);
		for (uint32_t i = 0; i < in->nsucc; i++)
			putf(&b, ", bb%u", in->succ[i]);
		break;
	case IR_TRAP:
		putf(&b, " %s", ir_trap_name(in->aux));
		put_span(&b, in->sp);
		break;
	case IR_AWAIT_POINT:
		putf(&b, " #%u ", in->k);
		put_args(&b, f, in, 0);
		if (in->nsucc)
			putf(&b, " -> bb%u", in->succ[0]);
		break;
	case IR_SELECT:
		for (uint32_t i = 0; i < in->n; i++) {
			put(&b, i ? ", " : " ");
			put_opnd(&b, f, &in->a[i], NULL);
			if (i < in->nsucc)
				putf(&b, " -> bb%u", in->succ[i]);
		}
		break;
	default:
		if (in->n) {
			put(&b, " ");
			for (uint32_t i = 0; i < in->n; i++) {
				if (i)
					put(&b, ", ");
				put_opnd(&b, f, &in->a[i], ot);
			}
		}
		break;
	}
	return buf;
}

void ir_print_func(FILE *out, const struct ir_func *f)
{
	char tb[256], ib[1024];
	for (uint32_t i = 0; i < f->nmerged; i++)
		fprintf(out, "%s%s%s", i ? ", " : "// merged: ", f->merged[i],
			i + 1 == f->nmerged ? "\n" : "");
	fprintf(out, "fn %s(", f->name);
	for (uint32_t i = 0; i < f->nparams && i < f->nregs; i++) {
		fprintf(out, "%s%%%u %s: %s", i ? ", " : "", i,
			f->regs[i].name ? f->regs[i].name : "_",
			type_str(f->regs[i].ty, tb, sizeof tb));
		if (f->sret && i == 0)
			fputs(" sret", out);
		else if (f->byval && f->byval[i])
			fputs(" byval", out);
	}
	fputs(")", out);
	if (f->ret && f->ret->kind != TY_UNIT)
		fprintf(out, " -> %s", type_str(f->ret, tb, sizeof tb));
	if (f->flags & IRF_ASYNC)
		fputs(" async", out);
	if (f->flags & IRF_ISR)
		fprintf(out, " isr(%s)", f->vector ? f->vector : "");
	if (f->flags & IRF_MAIN)
		fputs(" main", out);
	if (f->flags & IRF_START)
		fputs(" start", out);
	if (f->flags & IRF_TRAP)
		fputs(" trap", out);
	if (f->flags & IRF_INIT)
		fputs(" init", out);
	if (f->flags & IRF_LAUNCH)
		fputs(" launch", out);
	if (f->flags & IRF_RESET)
		fputs(" reset", out);
	if (f->flags & IRF_CORE)
		fprintf(out, " core(%u)", f->core);
	if (f->flags & IRF_RAM)
		fputs(" ram", out);
	if (f->flags & IRF_EXTERN)
		fputs(" extern", out);
	if (f->flags & IRF_EXPORT)
		fputs(" export", out);
	if (f->flags & IRF_CCALLBACK)
		fputs(" c_callback", out);
	if (f->flags & IRF_CHECKFREE)
		fputs(" checkfree", out);
	if (f->pool)
		fprintf(out, " pool(%u)", f->pool);
	fputs(" {\n", out);
	if (!(f->flags & (IRF_LOWERED | IRF_FAILED))) {
		fputs("  // pending: instantiated by pass mono\n}\n", out);
		return;
	}
	for (uint32_t i = f->nparams; i < f->nregs; i++)
		if (f->regs[i].name)
			fprintf(out, "  var %%%u %s: %s\n", i, f->regs[i].name,
				type_str(f->regs[i].ty, tb, sizeof tb));
	for (uint32_t i = 0; i < f->nslots; i++)
		fprintf(out, "  slot $%u %s: %s\n", i, f->slots[i].name ? f->slots[i].name : "_",
			type_str(f->slots[i].ty, tb, sizeof tb));
	for (uint32_t i = 0; i < f->nblocks; i++) {
		fprintf(out, "bb%u:\n", i);
		for (uint32_t j = 0; j < f->blocks[i].n; j++)
			fprintf(out, "  %s\n", ir_insn_str(f, &f->blocks[i].ins[j], ib, sizeof ib));
	}
	fputs("}\n", out);
}

void ir_print(FILE *out, const struct ir_program *ir)
{
	char tb[256];
	for (uint32_t i = 0; i < ir->nvectors; i++) {
		const struct ir_vector *v = &ir->vectors[i];
		if (v->number >= 0)
			fprintf(out, "vector %d %s -> @%s\n", v->number, v->name, v->fn->name);
		else
			fprintf(out, "vector - %s -> @%s\n", v->name, v->fn->name);
	}
	if (ir->nvectors && (ir->nstatics || ir->nfuncs || ir->nstates))
		fputs("\n", out);
	/* After async lowering: the task table and the state structs. */
	for (uint32_t i = 0; i < ir->ntasks; i++) {
		const struct ir_task *t = &ir->tasks[i];
		if (t->dynstack)   /* docs/stacks.md §11.1 */
			fprintf(out, "task %u %s: up to %u instances of %u bytes in data stack %u, waker %u, "
				"poll @%s", i, t->m->name, t->slots, t->isize, t->dynstack - 1, t->first,
				t->m->poll->name);
		else
			fprintf(out, "task %u %s: %u slot%s from %u in @%s, poll @%s", i, t->m->name,
				t->slots, t->slots == 1 ? "" : "s", t->first, t->st->name, t->m->poll->name);
		if (t->m->cancel)
			fprintf(out, ", cancel @%s", t->m->cancel->name);
		if (t->exec)   /* docs/exec.md §15 */
			fprintf(out, ", executor %s", t->exec == 1 ? "high" : "mid");
		fputs(t->main ? ", main\n" : "\n", out);
	}
	for (uint32_t i = 0; i < ir->nstates; i++) {
		const struct ir_state *st = ir->states[i];
		fprintf(out, "state %s: %u byte%s {\n", type_str(st->ty, tb, sizeof tb), st->size,
			st->size == 1 ? "" : "s");
		for (uint32_t k = 0; k < st->nf; k++) {
			const struct ir_state_field *x = &st->f[k];
			int shared = 0;
			fprintf(out, "  %u %s: %s", x->off, x->name, type_str(x->ty, tb, sizeof tb));
			for (uint32_t j = 0; j < k; j++) {  /* the earlier fields it overlaps */
				const struct ir_state_field *y = &st->f[j];
				if (x->ty->size && y->ty->size && x->off < y->off + y->ty->size &&
				    y->off < x->off + x->ty->size)
					fprintf(out, "%s%s", shared++ ? ", " : "  (shares bytes with ", y->name);
			}
			fputs(shared ? ")\n" : "\n", out);
		}
		fputs("}\n", out);
	}
	if ((ir->ntasks || ir->nstates) && (ir->nstatics || ir->nfuncs))
		fputs("\n", out);
	for (uint32_t i = 0; i < ir->nstatics; i++) {
		const struct ir_static *s = ir->statics[i];
		fprintf(out, "static %s@%s: %s in %s", s->var ? "var " : "", s->name,
			type_str(s->ty, tb, sizeof tb), ir_space_name(s->space));
		if (s->region && ir->p && ir->p->manifest && s->region <= ir->p->manifest->nregions)
			fprintf(out, " (%s)", ir->p->manifest->regions[s->region - 1].name);   /* docs/power.md §4 */
		if (s->thread)   /* a thread's block's (docs/threads.md §4) */
			fprintf(out, " (thread %u)", s->thread);
		else if (s->shared && !s->decl)
			fputs(" (shared)", out);
		if (s->init) {
			fputs(" = ", out);
			comptime_print(out, s->init, 2);
		}
		fputs("\n", out);
	}
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		if (i || ir->nstatics)
			fputs("\n", out);
		ir_print_func(out, ir->funcs[i]);
	}
}

/* ---- verifier (§6) ------------------------------------------------------- */

struct vctx {
	const struct ir_func *f;
	uint32_t b, i;
	const struct ir_insn *in;
	char *msg;
	size_t n;
	int bad;
	int rep;               /* a call of a merged function: compare by representation */
	int mapped;            /* the part reads flash with RAM's loads (docs/ir.md §5) */
};

/* Two types of one representation (a call of a merged function); on a
 * part that reads flash with RAM's loads a flash reference is a ram one
 * (docs/passes.md §3). */
static int rep_eq(const struct vctx *v, const struct type *a, const struct type *b)
{
	return v->mapped ? ir_same_rep_mapped(a, b) : ir_same_rep(a, b);
}

static int fail(struct vctx *v, const char *fmt, ...) DIAG_PRINTF(2, 3);
static int fail(struct vctx *v, const char *fmt, ...)
{
	if (v->bad)
		return -1;
	v->bad = 1;
	char what[512], ib[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(what, sizeof what, fmt, ap);
	va_end(ap);
	if (v->in)
		snprintf(v->msg, v->n, "ir: fn %s, bb%u, instruction %u '%s': %s", v->f->name, v->b,
			 v->i, ir_insn_str(v->f, v->in, ib, sizeof ib), what);
	else
		snprintf(v->msg, v->n, "ir: fn %s, bb%u: %s", v->f->name, v->b, what);
	return -1;
}

static const char *ts(const struct type *t)
{
	static char bufs[4][160];
	static int k;
	k = (k + 1) & 3;
	return type_str(t, bufs[k], sizeof bufs[k]);
}

static int rspace(const struct type *t)
{
	int s = ir_space_of(t->name);
	return s ? s : IRS_RAM;
}

/* Equal types, where a reference that names no space is a ram one (§1)
 * and a &mut reference may stand for a & one. */
static int same_ty(const struct type *want, const struct type *got)
{
	want = norm(want);
	got = norm(got);
	if (want == got)
		return 1;
	if (!want || !got || want->kind != TY_REF || got->kind != TY_REF)
		return 0;
	if (want->b != got->b || rspace(want) != rspace(got))
		return 0;
	if ((want->sub & REF_MUT) && !(got->sub & REF_MUT))
		return 0;
	if (want->a == got->a || (is_ref_t(want->a) && same_ty(want->a, got->a)))
		return 1;
	/* A growing-array reference field keeps [T; >..]/[T; >..<] in its struct
	 * type, while IR registers hold its capped view [T; ..N]. */
	if (want->a && got->a && want->a->kind == TY_ARRAY && got->a->kind == TY_ARRAY &&
	    want->a->a == got->a->a) {
		int wg = want->a->sub == ARR_GROW || want->a->sub == ARR_SHRINK;
		int gg = got->a->sub == ARR_GROW || got->a->sub == ARR_SHRINK;
		if ((wg && got->a->sub == ARR_CAP) || (gg && want->a->sub == ARR_CAP))
			return 1;
	}
	return 0;
}

/* A reference held in one address: not a slice. */
static int thin_ref(const struct type *t)
{
	return t && t->kind == TY_REF && !t->b &&
	       !(t->a && t->a->kind == TY_ARRAY && t->a->sub != ARR_FIXED && t->a->sub != ARR_CAP &&
		 t->a->sub != ARR_GROW && t->a->sub != ARR_SHRINK);
}

static int is_intk(const struct type *t)
{
	return t && t->kind == TY_INT;
}

static int is_usize(const struct type *t)
{
	return is_intk(t) && t->name && !strcmp(t->name, "usize");
}

static int is_ref(const struct type *t)
{
	return t && t->kind == TY_REF;
}

static int is_async_val(const struct type *t)
{
	return t && (t->kind == TY_FUTURE || t->kind == TY_HANDLE);
}

/* The type of operand k of the current instruction: a register's type,
 * or NULL for an immediate. Reports a bad register. */
static const struct type *otype(struct vctx *v, uint32_t k)
{
	const struct ir_insn *in = v->in;
	if (k >= in->n) {
		fail(v, "operand %u is missing", k);
		return NULL;
	}
	const struct ir_opnd *o = &in->a[k];
	if (o->kind == IRO_IMM)
		return NULL;
	if (o->kind != IRO_REG || o->reg >= v->f->nregs) {
		fail(v, "operand %u is not a register of the function", k);
		return NULL;
	}
	return v->f->regs[o->reg].ty;
}

static int imm_fits(const struct type *t, int64_t x)
{
	t = norm(t);
	if (!t)
		return 1;
	if (t->kind == TY_BOOL)
		return x == 0 || x == 1;
	if (t->kind == TY_INT && t->bits && t->bits < 64) {
		int64_t lo = -(INT64_C(1) << (t->bits - 1));
		int64_t hi = (int64_t)((UINT64_C(1) << t->bits) - 1);
		return x >= lo && x <= hi;
	}
	if (t->kind == TY_FLOAT)  /* an f32's or f64's bits */
		return t->bits == 64 ? 1 : (x >= 0 && x <= (int64_t)UINT32_MAX);
	return t->kind == TY_INT || t->kind == TY_UNITQ;
}

/* Operand k has type want: a register of exactly that type, or an
 * immediate of an integer, bool, unit, f32 or f64 type that fits. */
static int want_opnd(struct vctx *v, uint32_t k, const struct type *want, const char *what)
{
	want = norm(want);
	if (k >= v->in->n)
		return fail(v, "%s is missing", what);
	const struct type *t = otype(v, k);
	if (v->bad)
		return -1;
	if (!t) {
		if (!want || (want->kind != TY_INT && want->kind != TY_BOOL && want->kind != TY_UNITQ &&
			      !(want->kind == TY_FLOAT && (want->bits == 32 || want->bits == 64))))
			return fail(v, "%s is an immediate, but must have type %s", what, ts(want));
		if (!imm_fits(want, v->in->a[k].imm))
			return fail(v, "the immediate %lld does not fit %s", (long long)v->in->a[k].imm,
				    ts(want));
		return 0;
	}
	if (same_ty(want, t) || (v->rep && rep_eq(v, want, t)))
		return 0;
	/* a flash reference where a shared ram one is taken, or a ram one
	 * where a flash one is, on a part that reads both with the same loads
	 * (docs/passes.md §3) */
	if (v->mapped && want && want->kind == TY_REF && t->kind == TY_REF && !(want->sub & REF_MUT) &&
	    want->b == t->b && rspace(want) <= IRS_FLASH && rspace(t) <= IRS_FLASH &&
	    (want->a == t->a || ir_same_rep_mapped(want->a, t->a)))
		return 0;
	return fail(v, "%s has type %s, expected %s", what, ts(t), ts(want));
}

static const struct type *want_ref(struct vctx *v, uint32_t k, const char *what)
{
	const struct type *t = otype(v, k);
	if (v->bad)
		return NULL;
	if (!is_ref(t)) {
		fail(v, "%s must be a reference register, found %s", what, t ? ts(t) : "an immediate");
		return NULL;
	}
	return t;
}

static const struct type *dst_type(struct vctx *v)
{
	if (v->in->dst == IR_NONE) {
		fail(v, "the instruction needs a destination register");
		return NULL;
	}
	if (v->in->dst >= v->f->nregs) {
		fail(v, "the destination is not a register of the function");
		return NULL;
	}
	return v->f->regs[v->in->dst].ty;
}

static int want_dst_ref(struct vctx *v, const struct type *target, int space)
{
	const struct type *d = dst_type(v);
	if (!d)
		return -1;
	if (!is_ref(d) || !same_ty(d->a, target) || rspace(d) != space)
		return fail(v, "the result has type %s, expected a %s reference to %s", ts(d),
			    ir_space_name(space), ts(target));
	return 0;
}

/* Field k of struct or tuple t. */
static const struct type *field_of(const struct type *t, uint32_t k)
{
	struct type *ft[256];
	uint32_t offs[256];
	if (!t || (t->kind != TY_STRUCT && t->kind != TY_TUPLE))
		return NULL;
	if (type_layout((struct type *)t) != 0)
		return NULL;
	uint32_t n = type_fields((struct type *)t, ft, offs, 256);
	return k < n ? ft[k] : NULL;
}

static const struct type *payload_of(const struct type *t, uint32_t var, uint32_t k)
{
	if (!t)
		return NULL;
	if (t->kind == TY_OPTION)
		return var == 1 && k == 0 ? t->a : NULL;
	if (t->kind == TY_RESULT)
		return k == 0 && var < 2 ? (var ? t->b : t->a) : NULL;
	if (t->kind != TY_ENUM || type_layout((struct type *)t) != 0)
		return NULL;
	struct type *ft[256];
	uint32_t offs[256], tsz, poff;
	int64_t tag;
	struct node *e = t->decl ? t->decl->node : NULL;
	if (!e || var >= e->n)
		return NULL;
	uint32_t n = type_variant((struct type *)t, var, &tag, &tsz, &poff, ft, offs, 256);
	return k < n ? ft[k] : NULL;
}

static int is_tagged(const struct type *t)
{
	return t && (t->kind == TY_ENUM || t->kind == TY_OPTION || t->kind == TY_RESULT);
}

/* Arguments a[from..] against the parameters of callee g. */
static int call_args(struct vctx *v, const struct ir_func *g, uint32_t from)
{
	uint32_t np = g->nparams - (g->sret ? 1 : 0);
	if (v->in->n - from != np)
		return fail(v, "@%s takes %u argument%s, %u given", g->name, np, np == 1 ? "" : "s",
			    v->in->n - from);
	v->rep = g->nmerged != 0;
	for (uint32_t i = 0; i < np; i++) {
		char what[32];
		snprintf(what, sizeof what, "argument %u", i);
		if (want_opnd(v, from + i, g->regs[i + (g->sret ? 1 : 0)].ty, what)) {
			v->rep = 0;
			return -1;
		}
	}
	v->rep = 0;
	return 0;
}

/* intrinsic simd.OP (docs/simd.md §4.2): the operand and result types of
 * its table. */
static int verify_simd(struct vctx *v)
{
	const struct ir_insn *in = v->in;
	const struct type *a, *d = NULL;
	uint32_t op = in->k;
	if (op >= SIMD__COUNT || !in->name || strcmp(in->name, simd_op_name((int)op)))
		return fail(v, "simd names no operation it knows");
	if (in->dst != IR_NONE && !(d = dst_type(v)))
		return -1;
	if (!d && op != SIMD_STORE)
		return fail(v, "simd.%s needs a destination", in->name);
	if (op == SIMD_SPLAT) {
		if (d->kind != TY_SIMD || in->n != 1)
			return fail(v, "simd.splat takes a lane and gives a vector");
		return want_opnd(v, 0, d->a, "the lane");
	}
	if (op == SIMD_LOAD || op == SIMD_STORE) {   /* the stage simd's parts (§5.2) */
		const struct type *p = want_ref(v, 0, "the vector");
		if (!p)
			return -1;
		const struct type *pt = op == SIMD_LOAD ? d : (in->n == 3 ? otype(v, 2) : NULL);
		if (v->bad || !pt || pt->kind != TY_SIMD || p->a->kind != TY_SIMD || in->n != (op == SIMD_LOAD ? 2u : 3u) ||
		    in->a[1].kind != IRO_IMM || in->a[1].imm < 0 ||
		    (uint64_t)in->a[1].imm + pt->len * (pt->a->bits / 8) > p->a->len * (p->a->a->bits / 8))
			return v->bad ? -1 : fail(v, "simd.%s takes a reference to a vector, an immediate offset "
						  "within it%s", in->name, op == SIMD_STORE ? " and a part" : "");
		return 0;
	}
	if (op == SIMD_GATHER) {
		const struct type *p = want_ref(v, 0, "the base");
		if (!p)
			return -1;
		if (d->kind != TY_SIMD || in->n != 2 || !same_ty(p->a, d->a))
			return fail(v, "simd.gather takes a reference to a lane and indices");
		a = otype(v, 1);
		return a && a->kind == TY_SIMD && a->len == d->len && a->a->kind == TY_INT &&
			a->a->bits == 32 ? 0 : v->bad ? -1 : fail(v, "simd.gather's indices are u32 lanes");
	}
	a = otype(v, 0);
	if (v->bad)
		return -1;
	if (!a || a->kind != TY_SIMD)
		return fail(v, "simd.%s takes a vector register first, found %s", in->name,
			    a ? ts(a) : "an immediate");
	int mask = (a->flags & SIMD_MASK) != 0;
	switch (op) {
	case SIMD_ADD: case SIMD_SUB: case SIMD_MUL: case SIMD_DIV: case SIMD_AND: case SIMD_OR:
	case SIMD_XOR: case SIMD_MIN: case SIMD_MAX:
		if (in->n != 2 || want_opnd(v, 1, a, "the second operand"))
			return v->bad ? -1 : fail(v, "simd.%s takes two vectors", in->name);
		return same_ty(d, a) ? 0 : fail(v, "simd.%s gives %s, not %s", in->name, ts(a), ts(d));
	case SIMD_NEG: case SIMD_NOT:
		return in->n == 1 && same_ty(d, a) ? 0 : fail(v, "simd.%s takes and gives one vector",
							      in->name);
	case SIMD_SHL: case SIMD_SHR: {
		const struct type *n = in->n == 2 ? otype(v, 1) : NULL;
		if (v->bad || in->n != 2 || (n && (n->kind != TY_INT || n->bits != 32)))
			return v->bad ? -1 : fail(v, "simd.%s takes a vector and a u32 count", in->name);
		return same_ty(d, a) ? 0 : fail(v, "simd.%s gives its vector's type", in->name);
	}
	case SIMD_EQ: case SIMD_NE: case SIMD_LT: case SIMD_LE: case SIMD_GT: case SIMD_GE:
		if (in->n != 2 || want_opnd(v, 1, a, "the second operand"))
			return v->bad ? -1 : fail(v, "simd.%s takes two vectors", in->name);
		return d->kind == TY_SIMD && (d->flags & SIMD_MASK) && d->a == a->a && d->len == a->len
			? 0 : fail(v, "simd.%s gives mask<%s, %u>, not %s", in->name, ts(a->a), a->len, ts(d));
	case SIMD_SELECT:
		if (!mask || in->n != 3 || d->kind != TY_SIMD || d->a != a->a || d->len != a->len ||
		    want_opnd(v, 1, d, "the true lanes") || want_opnd(v, 2, d, "the false lanes"))
			return v->bad ? -1 : fail(v, "simd.select takes a mask and two vectors of its lanes");
		return 0;
	case SIMD_BITS:
		return mask && in->n == 1 && d->kind == TY_SIMD && !(d->flags & SIMD_MASK) &&
			d->len == a->len && d->a->bits == a->a->bits ? 0
			: fail(v, "simd.bits takes a mask and gives its lanes' bits");
	case SIMD_LANE:
		return in->n == 2 && in->a[1].kind == IRO_IMM && (uint64_t)in->a[1].imm < a->len &&
			same_ty(d, a->a) ? 0 : fail(v, "simd.lane takes a vector and an immediate lane");
	case SIMD_WITH_LANE:
		if (in->n != 3 || in->a[1].kind != IRO_IMM || (uint64_t)in->a[1].imm >= a->len ||
		    want_opnd(v, 2, a->a, "the lane"))
			return v->bad ? -1 : fail(v, "simd.with_lane takes a vector, an immediate lane and "
						  "a value");
		return same_ty(d, a) ? 0 : fail(v, "simd.with_lane gives its vector's type");
	case SIMD_SHUFFLE:
		if (in->n != 1 + a->len || !same_ty(d, a))
			return fail(v, "simd.shuffle takes a vector and %u immediate lanes", a->len);
		for (uint32_t k = 1; k < in->n; k++)
			if (in->a[k].kind != IRO_IMM || (uint64_t)in->a[k].imm >= a->len)
				return fail(v, "simd.shuffle's lane %u is not an immediate below %u", k - 1,
					    a->len);
		return 0;
	case SIMD_REDUCE_ADD: case SIMD_REDUCE_MIN: case SIMD_REDUCE_MAX: case SIMD_REDUCE_AND:
	case SIMD_REDUCE_OR: case SIMD_REDUCE_XOR:
		return in->n == 1 && same_ty(d, a->a) ? 0 : fail(v, "simd.%s gives a lane", in->name);
	case SIMD_SUM:
		return in->n == 1 && d->kind == TY_INT && d->bits == 64 ? 0
			: fail(v, "simd.sum gives a 64-bit integer");
	case SIMD_ANY: case SIMD_ALL:
		return mask && in->n == 1 && d->kind == TY_BOOL ? 0
			: fail(v, "simd.%s takes a mask and gives bool", in->name);
	case SIMD_COUNT:
		return mask && in->n == 1 && d->kind == TY_INT && d->bits == 32 ? 0
			: fail(v, "simd.count takes a mask and gives u32");
	case SIMD_CONVERT: {   /* integer lanes (§4.2) */
		const struct type *b = in->n >= 2 && in->a[1].kind == IRO_REG ? otype(v, 1) : NULL;
		if (v->bad)
			return -1;
		int ok = !mask && d->kind == TY_SIMD && !(d->flags & SIMD_MASK) && a->a->kind == TY_INT &&
			 d->a->kind == TY_INT && in->n >= 1 && in->n <= 3;
		int widen = ok && d->a->bits > a->a->bits, narrow = ok && d->a->bits < a->a->bits;
		const struct ir_opnd *last = &in->a[in->n - 1];
		if (ok && widen && in->n >= 2) {   /* (a, off) and (a, off, sh): lanes from off, shifted left */
			ok = !b && in->a[1].kind == IRO_IMM && in->a[1].imm >= 0 &&
			     (uint64_t)in->a[1].imm + d->len <= a->len && d->a->bits == 2 * a->a->bits &&
			     (in->n == 2 || (last->kind == IRO_IMM && last->imm >= 0 && last->imm < a->a->bits));
		} else if (ok && narrow && in->n >= 2) {   /* (a, b), (a, sh), (a, b, sh): shifted right */
			int pair = b != NULL;
			ok = (!pair || same_ty(a, b)) && d->len == (pair ? 2 : 1) * a->len &&
			     2 * d->a->bits == a->a->bits && in->n == (uint32_t)(pair ? 2 : 1) +
			     (last->kind == IRO_IMM) && (last->kind != IRO_IMM ||
							 (last->imm >= 1 && last->imm <= d->a->bits));
		} else if (ok) {
			ok = in->n == 1 && d->len == a->len;
		}
		if (!ok)
			return fail(v, "simd.convert takes integer lanes (a widening: a first lane and a "
				    "shift left; a narrowing: a second vector and a shift right) and gives "
				    "as many of other integers");
		return 0;
	}
	case SIMD_ADDW: {   /* acc + x's lanes (from off) widened (§4.2) */
		const struct type *x = in->n >= 2 ? otype(v, 1) : NULL;
		if (v->bad)
			return -1;
		uint32_t off = in->n == 3 && in->a[2].kind == IRO_IMM && in->a[2].imm >= 0 ? (uint32_t)in->a[2].imm
			: UINT32_MAX;
		if (mask || !x || x->kind != TY_SIMD || (x->flags & SIMD_MASK) || !same_ty(d, a) ||
		    a->a->kind != TY_INT || x->a->kind != TY_INT || a->a->bits != 2 * x->a->bits ||
		    (in->n == 2 && x->len != a->len) || (in->n == 3 && (off == UINT32_MAX ||
							     (uint64_t)off + a->len > x->len)) ||
		    in->n < 2 || in->n > 3)
			return fail(v, "simd.addw takes integer lanes and as many (from a first lane) of "
				    "half their width, and gives the first's type");
		return 0;
	}
	case SIMD_DOT_ADD: {
		const struct type *b = in->n == 3 ? otype(v, 1) : NULL;
		if (v->bad || !b || b->kind != TY_SIMD || b->len != a->len * 4 || b->a->bits != 8 ||
		    want_opnd(v, 2, b, "the second bytes") || !same_ty(d, a))
			return v->bad ? -1 : fail(v, "simd.dot_add takes simd<u32, M> and two simd<u8, 4M>");
		return 0;
	}
	default:
		return fail(v, "simd.%s is not checked", in->name);
	}
}

static int mem_dst(struct vctx *v, const struct type *r);

/* The destination of a call-like instruction whose result has type r. */
static int result_dst(struct vctx *v, const struct type *r)
{
	const struct ir_insn *in = v->in;
	if (!r || r->kind == TY_UNIT || r->kind == TY_NEVER) {
		if (in->dst != IR_NONE || in->sret != IR_NONE)
			return fail(v, "a result of type %s has no destination", ts(r));
		return 0;
	}
	if (ir_is_scalar(r)) {
		if (in->sret != IR_NONE)
			return fail(v, "a scalar result is written to a register, not memory");
		if (in->dst != IR_NONE && norm(dst_type(v)) != norm(r) &&
		    !(v->rep && rep_eq(v, dst_type(v), r)))
			return fail(v, "the result has type %s, expected %s", ts(dst_type(v)), ts(r));
		return 0;
	}
	return mem_dst(v, r);
}

/* The destination of a result written in place: an aggregate's, or a
 * vector's the stage simd passes through memory (docs/simd.md §4.3). */
static int mem_dst(struct vctx *v, const struct type *r)
{
	const struct ir_insn *in = v->in;
	if (in->dst != IR_NONE)
		return fail(v, "an aggregate result of type %s is written in place, not to a "
			    "register", ts(r));
	if (in->sret == IR_NONE || in->sret >= v->f->nregs)
		return fail(v, "an aggregate result of type %s needs a destination address", ts(r));
	const struct type *d = v->f->regs[in->sret].ty;
	if (!is_ref(d) || (d->a != r && !(v->rep && rep_eq(v, d->a, r))) || rspace(d) != IRS_RAM)
		return fail(v, "the destination has type %s, expected a ram reference to %s", ts(d),
			    ts(r));
	return 0;
}

/* A spawn without wait writes its Result<Handle<T>, Busy<f>> in place:
 * T is g's result, and Busy<f> has one field per parameter, of the type
 * g takes it with (an aggregate passed byval: the type it points at). */
static int spawn_result(struct vctx *v, const struct ir_func *g)
{
	const struct ir_insn *in = v->in;
	if (in->dst != IR_NONE)
		return fail(v, "a spawn writes its Result in place, not to a register");
	if (in->sret == IR_NONE || in->sret >= v->f->nregs)
		return fail(v, "a spawn needs the address of its Result");
	const struct type *d = v->f->regs[in->sret].ty;
	if (!is_ref(d) || rspace(d) != IRS_RAM || !d->a || d->a->kind != TY_RESULT)
		return fail(v, "the destination has type %s, expected a ram reference to a Result", ts(d));
	const struct type *h = d->a->a, *b = d->a->b;
	int rep = g->nmerged != 0;
	if (!h || h->kind != TY_HANDLE || (h->a != g->ret && !(rep && ir_same_rep(h->a, g->ret))))
		return fail(v, "the Result holds %s, expected a Handle of %s", ts(h), ts(g->ret));
	uint32_t off = g->sret ? 1 : 0, np = g->nparams - off;
	if (!type_is_busy(b) || b->decl != g->decl || b->n != np)
		return fail(v, "the error of the Result is %s, expected the Busy of @%s", ts(b), g->name);
	for (uint32_t k = 0; k < np; k++) {
		const struct type *pt = g->regs[k + off].ty;
		if (g->byval && g->byval[k + off] && is_ref(pt))
			pt = pt->a;
		if (!same_ty(b->list[k], pt) && !ir_same_rep(b->list[k], pt))
			return fail(v, "field %u of %s has type %s, but @%s takes %s", k, ts(b),
				    ts(b->list[k]), g->name, ts(pt));
	}
	return 0;
}

static int check_insn(struct vctx *v, const struct ir_program *ir)
{
	const struct ir_insn *in = v->in;
	const struct ir_func *f = v->f;
	unsigned fl = ir_op_flags(in->op);
	const struct type *t, *d;

	if (in->op >= IR__COUNT)
		return fail(v, "unknown opcode %u", in->op);
	if (ir->async_lowered) {  /* rule 5 */
		if ((fl & IR_ASYNC) ||
		    (in->op == IR_INTRINSIC && (in->aux == IRI_BLOCK || in->aux == IRI_WAIT ||
						in->aux == IRI_PENDING || in->aux == IRI_SLOTS ||
						in->aux == IRI_POLL || in->aux == IRI_WAKE_BITS ||
						in->aux == IRI_TAKE_READY || in->aux == IRI_TQ_WHEN ||
						in->aux == IRI_TQ_SET_WHEN || in->aux == IRI_TQ_WHO ||
						in->aux == IRI_TQ_SET_WHO || in->aux == IRI_TAKE_LEVEL ||
						in->aux == IRI_POLL_LEVEL || in->aux == IRI_PEND_TOP ||
						in->aux == IRI_INSTANCE || in->aux == IRI_POLL_INSTANCE ||
						in->aux == IRI_LEVELS_START || in->aux == IRI_TOP)))
			return fail(v, "an async instruction after async lowering");
		if (in->dst != IR_NONE && in->dst < f->nregs && is_async_val(f->regs[in->dst].ty))
			return fail(v, "a future or handle register after async lowering");
	}
	if (!(fl & IR_TERM) && in->nsucc)
		return fail(v, "only a terminator has successors");
	for (uint32_t k = 0; k < in->nsucc; k++)
		if (in->succ[k] >= f->nblocks)
			return fail(v, "successor bb%u is not a block of the function", in->succ[k]);
	if (fl & IR_BIN) {
		if (!(d = dst_type(v)))
			return -1;
		d = norm(d);
		if (!is_intk(d) && !(d->kind == TY_UNITQ && (in->op == IR_ADD || in->op == IR_SUB)) &&
		    !(d->kind == TY_FLOAT && (in->op == IR_ADD || in->op == IR_SUB ||
					      in->op == IR_MUL || in->op == IR_DIV)))
			return fail(v, "'%s' needs an integer result, found %s", ir_op_name(in->op),
				    ts(d));
		if (in->n != 2)
			return fail(v, "'%s' takes two operands", ir_op_name(in->op));
		if (want_opnd(v, 0, d, "the left operand") || want_opnd(v, 1, d, "the right operand"))
			return -1;
		return 0;
	}
	if (fl & IR_CMP) {
		if (!(d = dst_type(v)))
			return -1;
		if (d->kind != TY_BOOL)
			return fail(v, "a comparison gives bool, not %s", ts(d));
		if (in->n != 2)
			return fail(v, "a comparison takes two operands");
		const struct type *l = otype(v, 0), *r = otype(v, 1);
		if (v->bad)
			return -1;
		const struct type *ty = l ? l : r;
		if (!ty)
			return 0;
		if (want_opnd(v, 0, ty, "the left operand") || want_opnd(v, 1, ty, "the right operand"))
			return -1;
		ty = norm(ty);
		int ordering = in->op != IR_EQ && in->op != IR_NE;
		if (ordering && !is_intk(ty) && ty->kind != TY_UNITQ && ty->kind != TY_FLOAT)
			return fail(v, "'%s' orders numbers, not %s", ir_op_name(in->op), ts(ty));
		return 0;
	}
	if (fl & IR_CHECK) {
		if (in->aux >= IRT__COUNT)
			return fail(v, "unknown trap reason %u", in->aux);
		if (in->op == IR_CHECK_LT || in->op == IR_CHECK_LE) {
			if (in->n != 2)
				return fail(v, "a bounds check takes two operands");
			const struct type *us = NULL;
			for (uint32_t k = 0; k < 2 && !us; k++)
				if (otype(v, k) && is_usize(otype(v, k)))
					us = otype(v, k);
			if (v->bad)
				return -1;
			for (uint32_t k = 0; k < 2; k++) {
				const struct type *ok = otype(v, k);
				if (ok && !is_usize(ok))
					return fail(v, "a bounds check compares usize, not %s", ts(ok));
			}
			return 0;
		}
		t = norm(in->ty);
		if (!is_intk(t) && !(t && t->kind == TY_UNITQ))
			return fail(v, "a check needs an integer type, not %s", ts(t));
		if (in->op == IR_CHECK_NEG) {
			if (!(t->flags & INT_SIGNED))
				return fail(v, "check_neg is for signed integers, not %s", ts(t));
			return in->n == 1 ? want_opnd(v, 0, t, "the operand")
					  : fail(v, "check_neg takes one operand");
		}
		if (in->op == IR_CHECK_SHIFT) {
			if (in->n != 1)
				return fail(v, "check_shift takes the shift amount");
			const struct type *a = otype(v, 0);
			if (v->bad)
				return -1;
			if (a && !is_intk(norm(a)))
				return fail(v, "a shift amount is an integer, not %s", ts(a));
			return 0;
		}
		if (in->n != 2)
			return fail(v, "'%s' takes two operands", ir_op_name(in->op));
		return want_opnd(v, 0, t, "the left operand") || want_opnd(v, 1, t, "the right operand")
			? -1 : 0;
	}

	switch (in->op) {
	case IR_COPY:
		if (!(d = dst_type(v)))
			return -1;
		if (!ir_is_scalar(d))
			return fail(v, "a register cannot hold %s", ts(d));
		return in->n == 1 ? want_opnd(v, 0, d, "the source") : fail(v, "copy takes one operand");
	case IR_SHL: case IR_SHR:
		if (!(d = dst_type(v)))
			return -1;
		if (!is_intk(norm(d)))
			return fail(v, "a shift needs an integer, not %s", ts(d));
		if (in->n != 2)
			return fail(v, "a shift takes two operands");
		if (want_opnd(v, 0, d, "the shifted value"))
			return -1;
		t = otype(v, 1);
		if (v->bad)
			return -1;
		if (t && !is_intk(norm(t)))
			return fail(v, "a shift amount is an integer, not %s", ts(t));
		return 0;
	case IR_NEG: case IR_NOT:
		if (!(d = dst_type(v)))
			return -1;
		d = norm(d);
		if (!is_intk(d) && !(in->op == IR_NOT && d->kind == TY_BOOL) &&
		    !(in->op == IR_NEG && d->kind == TY_FLOAT))
			return fail(v, "'%s' needs an integer%s, not %s", ir_op_name(in->op),
				    in->op == IR_NOT ? " or bool" : "", ts(d));
		return in->n == 1 ? want_opnd(v, 0, d, "the operand")
				  : fail(v, "'%s' takes one operand", ir_op_name(in->op));
	case IR_CAST:
		if (!(d = dst_type(v)))
			return -1;
		if (in->n == 1 && d->kind == TY_REF && d->b) {
			/* A pool link from its integer (docs/bytes.md §5.1) */
			t = otype(v, 0);
			if (v->bad)
				return -1;
			if (!t || (t->kind == TY_INT && t->bits == d->b->bits))
				return 0;
			return fail(v, "cast gives the link %s from a %s, not %s", ts(d), ts(d->b), ts(t));
		}
		if (in->n == 1 && is_intk(d)) {
			t = otype(v, 0);
			if (v->bad)
				return -1;
			if (t && t->kind == TY_REF && t->b)  /* a link's integer */
				return t->b->bits == d->bits ? 0
					: fail(v, "cast gives a link's %s, not %s", ts(t->b), ts(d));
		}
		if (in->n == 1 && d->kind == TY_PTR) {
			/* A raw pointer of C from a reference, a pointer or an address
			 * (docs/cabi.md §2): the same word. */
			t = otype(v, 0);
			if (v->bad)
				return -1;
			if (!t || thin_ref(t) || t->kind == TY_PTR || is_usize(t))
				return 0;
			return fail(v, "cast gives %s from a reference, a pointer or a usize, not %s", ts(d),
				    ts(t));
		}
		if (in->n == 1 && is_usize(d) && otype(v, 0) && otype(v, 0)->kind == TY_PTR)
			return 0;   /* and its address as a number */
		if (in->n == 1 && (thin_ref(d) || is_usize(d))) {
			/* An address as another type's in its space, or as a
			 * number, and back (§2): byte images, relative links. */
			t = otype(v, 0);
			if (v->bad)
				return -1;
			if (thin_ref(d) && thin_ref(t) && rspace(d) == rspace(t))
				return 0;
			if ((thin_ref(d) && (!t || is_usize(t))) || (is_usize(d) && thin_ref(t)))
				return 0;
			if (thin_ref(d))
				return fail(v, "cast gives %s from a reference of its space or a usize, "
					    "not %s", ts(d), ts(t));
		}
		if (in->n == 1 && (is_intk(norm(d)) || norm(d)->kind == TY_FLOAT)) {
			/* float <-> float, or float <-> integer (<=32 bits on parts, <=64 on f64/hosts) */
			t = otype(v, 0);
			if (v->bad)
				return -1;
			const struct type *dn = norm(d), *tn = t ? norm(t) : NULL;
			if (dn->kind == TY_FLOAT && tn && tn->kind == TY_FLOAT)
				return 0;
			const struct type *ft = dn->kind == TY_FLOAT ? dn
				: tn && tn->kind == TY_FLOAT ? tn : NULL;
			const struct type *it = ft == dn ? tn : dn;
			unsigned max_bits = (ft && ft->bits == 64) || target_is_host ? 64 : 32;
			if (ft && it && !(is_intk(it) && it->bits <= max_bits))
				return fail(v, "cast converts %s to and from an integer of at most %u "
					    "bits, not %s", ts(ft), max_bits, ts(it));
			if (ft)
				return 0;
		}
		if (!is_intk(norm(d)))
			return fail(v, "cast gives an integer, not %s", ts(d));
		if (in->n != 1)
			return fail(v, "cast takes one operand");
		t = otype(v, 0);
		if (v->bad)
			return -1;
		if (t && !is_intk(norm(t)) && t->kind != TY_BOOL && t->kind != TY_UNITQ)
			return fail(v, "cast converts integers, bool and unit quantities, not %s", ts(t));
		return 0;
	case IR_OVF_ADD: case IR_OVF_SUB: case IR_OVF_MUL:
		if (!(d = dst_type(v)))
			return -1;
		if (d->kind != TY_BOOL)
			return fail(v, "'%s' gives bool, not %s", ir_op_name(in->op), ts(d));
		if (in->n != 2)
			return fail(v, "'%s' takes two operands", ir_op_name(in->op));
		t = otype(v, 0) ? otype(v, 0) : otype(v, 1);
		if (v->bad)
			return -1;
		if (!t || !is_intk(norm(t)))
			return fail(v, "'%s' needs integer operands", ir_op_name(in->op));
		return want_opnd(v, 0, t, "the left operand") || want_opnd(v, 1, t, "the right operand")
			? -1 : 0;
	case IR_ADDR:
		if (in->k >= f->nslots)
			return fail(v, "$%u is not a slot of the function", in->k);
		return want_dst_ref(v, f->slots[in->k].ty, IRS_RAM);
	case IR_GLOBAL:
		if (!in->glob)
			return fail(v, "global names no static");
		return want_dst_ref(v, in->glob->ty, in->glob->space);
	case IR_FIELD: {
		const struct type *p = want_ref(v, 0, "the base");
		if (!p)
			return -1;
		const struct type *ft = field_of(p->a, in->k);
		if (!ft)
			return fail(v, "%s has no field %u", ts(p->a), in->k);
		return want_dst_ref(v, ft, rspace(p));
	}
	case IR_ELEM: {
		const struct type *p = want_ref(v, 0, "the base");
		if (!p)
			return -1;
		if (p->a->kind != TY_ARRAY)
			return fail(v, "elem needs a reference to an array, not %s", ts(p));
		t = otype(v, 1);
		if (v->bad)
			return -1;
		if (t && !is_usize(t))
			return fail(v, "an index is a usize, not %s", ts(t));
		return want_dst_ref(v, p->a->a, rspace(p));
	}
	case IR_PAYLOAD: {
		const struct type *p = want_ref(v, 0, "the base");
		if (!p)
			return -1;
		const struct type *ft = payload_of(p->a, in->k, in->j);
		if (!ft)
			return fail(v, "%s has no payload field %u in variant %u", ts(p->a), in->j, in->k);
		return want_dst_ref(v, ft, rspace(p));
	}
	case IR_LOAD:
		if (!(d = dst_type(v)))
			return -1;
		if (in->n != 1)
			return fail(v, "load takes an address");
		if (in->space == IRS_IO && in->a[0].kind == IRO_IMM) {
			if (!is_intk(norm(d)))
				return fail(v, "a register reads as an integer, not %s", ts(d));
			return 0;
		}
		if (!(t = want_ref(v, 0, "the address")))
			return -1;
		if (rspace(t) != in->space)
			return fail(v, "the address is a %s reference but the load reads %s",
				    ir_space_name(rspace(t)), ir_space_name(in->space));
		if (!ir_is_scalar(t->a) || !same_ty(d, t->a) || !same_ty(t->a, d))
			return fail(v, "a load through %s gives %s, not %s", ts(t), ts(norm(t->a)), ts(d));
		return 0;
	case IR_STORE:
		if (in->n != 2)
			return fail(v, "store takes an address and a value");
		if (in->space == IRS_IO && in->a[0].kind == IRO_IMM) {
			t = otype(v, 1);
			if (v->bad)
				return -1;
			if (t && !is_intk(norm(t)))
				return fail(v, "a register is written with an integer, not %s", ts(t));
			return 0;
		}
		if (!(t = want_ref(v, 0, "the address")))
			return -1;
		if (rspace(t) != in->space)
			return fail(v, "the address is a %s reference but the store writes %s",
				    ir_space_name(rspace(t)), ir_space_name(in->space));
		if (in->space == IRS_FLASH || in->space == IRS_EEPROM)
			return fail(v, "a store cannot write %s", ir_space_name(in->space));
		if (!ir_is_scalar(t->a))
			return fail(v, "a store writes a scalar, not %s", ts(t->a));
		return want_opnd(v, 1, t->a, "the value");
	case IR_MEMCPY: {
		if (in->n != 2 || !in->ty)
			return fail(v, "memcpy takes a destination, a source and a type");
		const struct type *dt = want_ref(v, 0, "the destination");
		if (!dt)
			return -1;
		const struct type *st = want_ref(v, 1, "the source");
		if (!st)
			return -1;
		/* ram, or mapped memory a store may write (a host view's, std.gpu's
		 * buffers: docs/ir.md §3) */
		if (rspace(dt) != IRS_RAM && rspace(dt) != IRS_MAPPED)
			return fail(v, "memcpy writes ram or mapped memory, not %s", ir_space_name(rspace(dt)));
		if (rspace(st) != in->space)
			return fail(v, "the source is a %s reference but memcpy reads %s",
				    ir_space_name(rspace(st)), ir_space_name(in->space));
		if (dt->a != in->ty || st->a != in->ty)
			return fail(v, "memcpy of %s between %s and %s", ts(in->ty), ts(dt), ts(st));
		return 0;
	}
	case IR_FILL: {
		const struct type *dt = want_ref(v, 0, "the destination");
		if (!dt)
			return -1;
		if (dt->a != in->ty || in->ty->kind != TY_ARRAY || in->ty->sub != ARR_FIXED)
			return fail(v, "fill writes a fixed array, not %s", ts(dt->a));
		if (ir_is_scalar(in->ty->a))
			return want_opnd(v, 1, in->ty->a, "the value");
		t = want_ref(v, 1, "the element");
		if (!t)
			return -1;
		return t->a == in->ty->a ? 0 : fail(v, "the element is %s, not %s", ts(t->a),
						      ts(in->ty->a));
	}
	case IR_LEN: {
		if (!(d = dst_type(v)))
			return -1;
		if (!is_usize(d))
			return fail(v, "len gives usize, not %s", ts(d));
		const struct type *p = want_ref(v, 0, "the array");
		if (!p)
			return -1;
		if (p->a->kind != TY_ARRAY || p->a->sub == ARR_FIXED)
			return fail(v, "len reads a slice or a [T; ..N], not %s", ts(p->a));
		return 0;
	}
	case IR_SET_LEN: {
		const struct type *p = want_ref(v, 0, "the array");
		if (!p)
			return -1;
		if (p->a->kind != TY_ARRAY || p->a->sub != ARR_CAP)
			return fail(v, "set_len writes a [T; ..N], not %s", ts(p->a));
		t = otype(v, 1);
		if (v->bad)
			return -1;
		if (t && !is_usize(t))
			return fail(v, "a length is a usize, not %s", ts(t));
		return 0;
	}
	case IR_MKSLICE: {
		const struct type *p = want_ref(v, 0, "the array");
		if (!p)
			return -1;
		if (p->a->kind != TY_ARRAY)
			return fail(v, "mkslice needs a reference to an array, not %s", ts(p));
		for (uint32_t k = 1; k < 3; k++) {
			t = otype(v, k);
			if (v->bad)
				return -1;
			if (t && !is_usize(t))
				return fail(v, "slice bounds are usize, not %s", ts(t));
		}
		if (!(d = dst_type(v)))
			return -1;
		if (!is_ref(d) || d->a->kind != TY_ARRAY || d->a->sub != ARR_FROZEN ||
		    d->a->a != p->a->a || rspace(d) != rspace(p))
			return fail(v, "the slice has type %s, expected a %s [%s]", ts(d),
				    ir_space_name(rspace(p)), ts(p->a->a));
		return 0;
	}
	case IR_GET_TAG: {
		if (!(d = dst_type(v)))
			return -1;
		if (!is_intk(d))
			return fail(v, "a tag is an integer, not %s", ts(d));
		const struct type *p = want_ref(v, 0, "the value");
		if (!p)
			return -1;
		if (!is_tagged(p->a))
			return fail(v, "%s has no tag", ts(p->a));
		if (rspace(p) != in->space)
			return fail(v, "the address is a %s reference but get_tag reads %s",
				    ir_space_name(rspace(p)), ir_space_name(in->space));
		return 0;
	}
	case IR_NEXT_VARIANT: {  /* docs/enums.md §8 */
		const struct type *p = want_ref(v, 0, "the element");
		if (!p)
			return -1;
		if (p->a->kind != TY_ENUM || !(p->a->flags & ENUM_VAR))
			return fail(v, "next_variant steps over a variable-mode value, not %s", ts(p->a));
		if (rspace(p) != in->space)
			return fail(v, "the address is a %s reference but next_variant reads %s",
				    ir_space_name(rspace(p)), ir_space_name(in->space));
		if (!(d = dst_type(v)))
			return -1;
		if (!is_ref(d) || d->a != p->a || rspace(d) != rspace(p))
			return fail(v, "next_variant gives %s, the type of its operand, not %s", ts(p),
				    ts(d));
		return 0;
	}
	case IR_SET_TAG: {
		const struct type *p = want_ref(v, 0, "the value");
		if (!p)
			return -1;
		if (!is_tagged(p->a))
			return fail(v, "%s has no tag", ts(p->a));
		/* In-place construction can initialize an enum field of a
		 * writable host mapping, just like a scalar field or memcpy. */
		if (rspace(p) != IRS_RAM && !(rspace(p) == IRS_MAPPED && (p->sub & REF_MUT)))
			return fail(v, "set_tag writes ram or writable mapped memory, found %s", ts(p));
		return 0;
	}
	case IR_CALL: {
		if (!in->callee)
			return fail(v, "call names no function");
		if (call_args(v, in->callee, 0))
			return -1;
		v->rep = in->callee->nmerged != 0;
		/* a vector result the stage simd moved to an sret slot
		 * (docs/simd.md §4.3): written in place, as an aggregate's */
		const struct type *rt = in->callee->ret;
		int rc = in->callee->sret && rt && rt->kind == TY_SIMD ? mem_dst(v, rt)
			: result_dst(v, rt);
		v->rep = 0;
		return rc;
	}
	case IR_FNADDR:   /* docs/ir.md §2, calls: the address C calls a #[c_callback] fn at,
			   * or a #[dispatch] body's (docs/simd.md §8) */
		if (!in->callee || !(in->callee->flags & (IRF_CCALLBACK | IRF_DISPATCH)))
			return fail(v, "fnaddr names no #[c_callback] function nor #[dispatch] body");
		if (in->n || in->dst == IR_NONE || dst_type(v)->kind != TY_PTR)
			return fail(v, "fnaddr gives a raw pointer and takes no operand");
		return 0;
	case IR_FUTURE: case IR_SPAWN:
		if (!in->callee)
			return fail(v, "'%s' names no function", ir_op_name(in->op));
		if (!(in->callee->flags & IRF_ASYNC))
			return fail(v, "'%s' needs an async function; @%s is not", ir_op_name(in->op),
				    in->callee->name);
		if (call_args(v, in->callee, 0))
			return -1;
		if (in->op == IR_SPAWN && !in->aux)
			return spawn_result(v, in->callee);
		if (in->sret != IR_NONE)
			return fail(v, "'%s' gives a register, not memory", ir_op_name(in->op));
		if (!(d = dst_type(v)))
			return -1;
		if (d->kind != (in->op == IR_FUTURE ? TY_FUTURE : TY_HANDLE) || d->a != in->callee->ret)
			return fail(v, "the result has type %s, expected %s of %s", ts(d),
				    in->op == IR_FUTURE ? "a Future" : "a Handle", ts(in->callee->ret));
		return 0;
	case IR_INTRINSIC:
		if (in->aux >= IRI__COUNT)
			return fail(v, "unknown intrinsic %u", in->aux);
		switch (in->aux) {
		case IRI_ATOMIC_LOAD: case IRI_ATOMIC_STORE: case IRI_ATOMIC_ADD: case IRI_ATOMIC_SUB:
		case IRI_ATOMIC_OR: case IRI_ATOMIC_AND: {
			const struct type *p = want_ref(v, 0, "the atomic");
			if (!p)
				return -1;
			if (p->a->kind != TY_OPAQUE || !p->a->n)
				return fail(v, "%s is not an Atomic", ts(p->a));
			if (in->aux == IRI_ATOMIC_LOAD)
				return in->n == 1 ? result_dst(v, p->a->list[0])
						  : fail(v, "atomic_load takes the atomic");
			return in->n == 2 ? want_opnd(v, 1, p->a->list[0], "the value")
					  : fail(v, "the atomic and a value are needed");
		}
		case IRI_REACHABLE:
			return !in->n && in->k < ir->nqueries && (d = dst_type(v)) && d->kind == TY_BOOL ? 0
				: fail(v, "invalid is_reachable query");
		case IRI_FITS:
			if (!(d = dst_type(v)))
				return -1;
			return d->kind == TY_BOOL && in->n == 1 ? 0
				: fail(v, "fits takes an integer and gives bool");
		case IRI_UNIT:
			if (!(d = dst_type(v)))
				return -1;
			return d->kind == TY_UNITQ && in->n == 1 ? 0
				: fail(v, "unit takes an integer and gives a unit quantity");
		case IRI_AES_ENC: case IRI_AES_DEC: case IRI_AES_FEEDBACK: {
			struct type *vec = t_simd(t_uint_bits(8), 16, 0, NULL);
			if (in->n != 2)
				return fail(v, "AES requires two operands");
			if (want_opnd(v, 0, vec, "the block") || result_dst(v, vec))
				return -1;
			if (in->aux == IRI_AES_FEEDBACK)
				return want_opnd(v, 1, t_uint_bits(8), "the ciphertext byte");
			const struct type *rk = want_ref(v, 1, "the round keys");
			if (!rk)
				return -1;
			return rk->a->kind == TY_ARRAY && rk->a->len == 176 && rk->a->a == t_uint_bits(8)
				? 0 : fail(v, "AES-128 requires eleven round keys");
		}
		case IRI_CRC32C64:
			if (in->n != 2)
				return fail(v, "crc32c64 takes a u32 register and a u64 word");
			if (want_opnd(v, 0, t_uint_bits(32), "the checksum") ||
			    want_opnd(v, 1, t_uint_bits(64), "the word"))
				return -1;
			return result_dst(v, t_uint_bits(32));
		case IRI_POPCNT: case IRI_CLZ: case IRI_CTZ:
			if (in->n != 1 || !in->ty || in->ty->kind != TY_INT || (in->ty->flags & INT_SIGNED))
				return fail(v, "a bit count takes one unsigned integer");
			if (want_opnd(v, 0, in->ty, "the bits"))
				return -1;
			return result_dst(v, t_uint_bits(32));
		case IRI_FSQRT:
			if (!(d = dst_type(v)))
				return -1;
			return d->kind == TY_FLOAT && in->n == 1 ? want_opnd(v, 0, d, "the float")
				: fail(v, "fsqrt takes a float and gives one of its type");
		case IRI_AS_STR:
			if (!(d = dst_type(v)) || !want_ref(v, 0, "the bytes"))
				return -1;
			return 0;
		case IRI_WAIT: {
			const struct type *p = in->n == 1 ? want_ref(v, 0, "the flag") : NULL;
			if (!p)
				return v->bad ? -1 : fail(v, "wait takes the flag");
			if (p->a->kind != TY_OPAQUE || p->a->n != 1 || p->a->list[0]->kind != TY_BOOL)
				return fail(v, "wait needs an Atomic<bool>, not %s", ts(p->a));
			if (!(d = dst_type(v)))
				return -1;
			return d->kind == TY_FUTURE && d->a && d->a->kind == TY_UNIT ? 0
				: fail(v, "wait gives a Future<()>, not %s", ts(d));
		}
		case IRI_SPIN:
			if (in->n != 1 || in->dst != IR_NONE)
				return fail(v, "spin takes a Duration and gives nothing");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_UNITQ ||
							 !t->name || strcmp(t->name, "Duration")))
				return v->bad ? -1 : fail(v, "spin takes a Duration");
			return 0;
		case IRI_LDREX: case IRI_STREX: {
			/* docs/ir.md §2: an Atomic's exclusive load and store */
			const struct type *p = want_ref(v, 0, "the atomic");
			if (!p)
				return -1;
			if (p->a->kind != TY_OPAQUE || !p->a->n)
				return fail(v, "%s is not an Atomic", ts(p->a));
			if (in->aux == IRI_LDREX)
				return in->n == 1 ? result_dst(v, p->a->list[0]) : fail(v, "ldrex takes the atomic");
			if (in->n != 2 || want_opnd(v, 1, p->a->list[0], "the value"))
				return v->bad ? -1 : fail(v, "strex takes the atomic and a value");
			if (!(d = dst_type(v)))
				return -1;
			return d->kind == TY_INT && d->bits == 32 && !(d->flags & INT_SIGNED) ? 0
				: fail(v, "strex gives its status, a u32, not %s", ts(d));
		}
		case IRI_ATOMIC_SWAP: {
			const struct type *p = want_ref(v, 0, "the atomic");
			if (!p)
				return -1;
			if (p->a->kind != TY_OPAQUE || !p->a->n)
				return fail(v, "%s is not an Atomic", ts(p->a));
			if (in->n != 2 || want_opnd(v, 1, p->a->list[0], "the value"))
				return v->bad ? -1 : fail(v, "atomic_swap takes the atomic and a value");
			return result_dst(v, p->a->list[0]);
		}
		case IRI_PENDING:  /* docs/exec.md §2: pending at its first poll */
			if (in->n || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "pending takes nothing");
			return d->kind == TY_FUTURE && d->a && d->a->kind == TY_UNIT ? 0
				: fail(v, "pending gives a Future<()>, not %s", ts(d));
		case IRI_SLOTS: case IRI_BOOT:
			if (in->n || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "%s takes nothing", ir_intrinsic_name(in->aux));
			return d->kind == TY_INT && d->bits == (in->aux == IRI_SLOTS ? 8 : 16) &&
				!(d->flags & INT_SIGNED) ? 0 : fail(v, "%s gives %s, not %s", ir_intrinsic_name(in->aux),
					   in->aux == IRI_SLOTS ? "u8" : "u16", ts(d));
		case IRI_POLL:
			if (in->n != 1 || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "poll takes a slot");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_INT || t->bits != 8))
				return v->bad ? -1 : fail(v, "poll takes a u8 slot");
			return d->kind == TY_BOOL ? 0 : fail(v, "poll gives bool, not %s", ts(d));
		case IRI_BOUND:   /* folded once its operand is a constant (docs/exec.md §2) */
			if (in->n != 1 || !(d = dst_type(v)) || d->kind != TY_BOOL)
				return v->bad ? -1 : fail(v, "bound takes a vector number and gives bool");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_INT || t->bits != 8))
				return v->bad ? -1 : fail(v, "bound takes a u8 vector number");
			return 0;
		case IRI_WAKE_BITS:   /* the full executor's (docs/exec.md §14.2) */
			if (in->n != 1 || in->dst != IR_NONE)
				return fail(v, "wake_bits takes a mask and gives nothing");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_INT ||
							 t->bits != 32))
				return v->bad ? -1 : fail(v, "wake_bits takes a u32 mask");
			return 0;
		case IRI_TAKE_READY:
			if (in->n || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "take_ready takes nothing");
			return d->kind == TY_INT && d->bits == 32 ? 0
				: fail(v, "take_ready gives u32, not %s", ts(d));
		case IRI_TQ_WHEN: case IRI_TQ_WHO:
			if (in->n != 1 || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "%s takes an index", ir_intrinsic_name(in->aux));
			return d->kind == TY_INT && d->bits == (in->aux == IRI_TQ_WHEN ? 32 : 8) ? 0
				: fail(v, "%s gives %s, not %s", ir_intrinsic_name(in->aux),
				       in->aux == IRI_TQ_WHEN ? "u32" : "u8", ts(d));
		case IRI_TQ_SET_WHEN: case IRI_TQ_SET_WHO:
			return in->n == 2 && in->dst == IR_NONE ? 0
				: fail(v, "%s takes an index and a value and gives nothing",
				       ir_intrinsic_name(in->aux));
		case IRI_MASK:   /* hal.cpu (docs/exec.md §14.7) */
			if (in->n || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "mask takes nothing");
			return d->kind == TY_INT && d->bits == 8 && !(d->flags & INT_SIGNED) ? 0
				: fail(v, "mask gives u8, not %s", ts(d));
		case IRI_UNMASK:
			if (in->n != 1 || in->dst != IR_NONE)
				return fail(v, "unmask takes what mask gave and gives nothing");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_INT || t->bits != 8))
				return v->bad ? -1 : fail(v, "unmask takes a u8");
			return 0;
		case IRI_TAKE_LEVEL:   /* the priority executors' (docs/exec.md §15) */
			if (in->n != 1 || in->a[0].kind != IRO_IMM || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "take_level takes an immediate executor");
			return d->kind == TY_INT && d->bits == 32 ? 0
				: fail(v, "take_level gives u32, not %s", ts(d));
		case IRI_POLL_LEVEL:
			if (in->n != 2 || in->a[0].kind != IRO_IMM || in->dst != IR_NONE)
				return fail(v, "poll_level takes an immediate executor and a mask, and gives "
					    "nothing");
			if (in->a[1].kind == IRO_REG && (!(t = otype(v, 1)) || t->kind != TY_INT ||
							 t->bits != 32))
				return v->bad ? -1 : fail(v, "poll_level takes a u32 mask");
			return 0;
		case IRI_INSTANCE:   /* a dynamic pool's instance on a host (docs/exec.md §16) */
			if (in->n || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "instance takes nothing");
			return d->kind == TY_INT && d->bits == TARGET_USIZE_BITS ? 0
				: fail(v, "instance gives usize, not %s", ts(d));
		case IRI_POLL_INSTANCE:
			return in->n == 2 && in->dst == IR_NONE ? 0
				: fail(v, "poll_instance takes a waker and an instance and gives nothing");
		case IRI_PEND_TOP: case IRI_LEVELS_START:
			return !in->n && in->dst == IR_NONE ? 0
				: fail(v, "%s takes and gives nothing", ir_intrinsic_name(in->aux));
		case IRI_TOP:
			if (in->n || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "top takes nothing");
			return d->kind == TY_INT && d->bits == 8 && !(d->flags & INT_SIGNED) ? 0
				: fail(v, "top gives u8, not %s", ts(d));
		case IRI_MASK_TO:   /* hal.cpu (docs/exec.md §15.4) */
			if (in->n != 1 || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "mask_to takes a priority");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_INT || t->bits != 8))
				return v->bad ? -1 : fail(v, "mask_to takes a u8 priority");
			return d->kind == TY_INT && d->bits == 8 && !(d->flags & INT_SIGNED) ? 0
				: fail(v, "mask_to gives u8, not %s", ts(d));
		case IRI_UNMASK_TO:
			if (in->n != 1 || in->dst != IR_NONE)
				return fail(v, "unmask_to takes what mask_to gave and gives nothing");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_INT || t->bits != 8))
				return v->bad ? -1 : fail(v, "unmask_to takes a u8");
			return 0;
		case IRI_TEST_CASE: case IRI_TEST_CASE_WIDE: {
			unsigned bits = in->aux == IRI_TEST_CASE ? 8 : 32;
			if (in->n || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "%s takes nothing", ir_intrinsic_name(in->aux));
			return d->kind == TY_INT && d->bits == bits && !(d->flags & INT_SIGNED) ? 0
				: fail(v, "%s gives u%u, not %s", ir_intrinsic_name(in->aux), bits, ts(d));
		}
		case IRI_TEST_VERDICT:
			if (in->n != 1 || in->dst != IR_NONE)
				return fail(v, "test_verdict takes a verdict and gives nothing");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_INT || t->bits != 8))
				return v->bad ? -1 : fail(v, "test_verdict takes a u8 verdict");
			return 0;
		case IRI_RUN_CODE:   /* the cpu engine's routine (docs/program.md §17.6) */
			if (in->n != 2 || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "run_code takes a state and a routine, and gives "
							   "the routine's status");
			for (int k = 0; k < 2; k++)
				if (in->a[k].kind != IRO_REG || !is_ref_t(otype(v, k)))
					return v->bad ? -1 : fail(v, "run_code takes references");
			return d->kind == TY_INT && d->bits == 8 && !(d->flags & INT_SIGNED) ? 0
				: fail(v, "run_code gives u8, not %s", ts(d));
		case IRI_ROM_U16:   /* hal.cpu's boot ROM (docs/thumb.md §6.14) */
			if (in->n != 1 || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "rom_u16 takes an address and gives a halfword");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_INT || t->bits != 32))
				return v->bad ? -1 : fail(v, "rom_u16 takes a u32 address");
			return d->kind == TY_INT && d->bits == 16 && !(d->flags & INT_SIGNED) ? 0
				: fail(v, "rom_u16 gives u16, not %s", ts(d));
		case IRI_ROM_CALL:
			if (in->n != 5 || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "rom_call takes a function and four words, and "
							   "gives a word");
			for (int k = 0; k < 5; k++)
				if (in->a[k].kind == IRO_REG && (!(t = otype(v, k)) || t->kind != TY_INT ||
								 t->bits != 32))
					return v->bad ? -1 : fail(v, "rom_call takes u32 operands");
			return d->kind == TY_INT && d->bits == 32 && !(d->flags & INT_SIGNED) ? 0
				: fail(v, "rom_call gives u32, not %s", ts(d));
		case IRI_CORE_LOAD:   /* a loaded core's image to its code region (docs/cores.md §11) */
			return in->n == 1 && in->a[0].kind == IRO_REG && is_ref_t(otype(v, 0)) && in->dst == IR_NONE &&
				in->name ? 0 : fail(v, "core_load takes its image's reference, names its core and gives "
						    "nothing");
		case IRI_EXIT:   /* a host process's end (docs/host.md §9.1) */
			if (in->n != 1 || in->dst != IR_NONE)
				return fail(v, "exit takes a status and gives nothing");
			if (in->a[0].kind == IRO_REG && (!(t = otype(v, 0)) || t->kind != TY_INT || t->bits != 32))
				return v->bad ? -1 : fail(v, "exit takes an i32 status");
			return 0;
		case IRI_SYSCALL: case IRI_IMPORT: {   /* the host boundary (docs/host.md §9) */
			int sys = in->aux == IRI_SYSCALL;
			uint32_t lo = sys ? 1 : 0, hi = sys ? 7 : 12;   /* Win64: twelve, docs/windows.md §1 */
			if (!in->name || in->n < lo || in->n > hi || (sys && in->a[0].kind != IRO_IMM))
				return fail(v, sys ? "syscall names its call and takes an immediate number and "
						     "at most six words"
					    : "import names its symbol and takes at most twelve words");
			for (uint32_t k = lo; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && (!(t = otype(v, k)) || t->kind != TY_INT ||
								 t->bits != 64 || !(t->flags & INT_SIGNED)))
					return v->bad ? -1 : fail(v, "%s takes i64 words", ir_intrinsic_name(in->aux));
			if (in->dst == IR_NONE)
				return 0;
			d = dst_type(v);
			return d && d->kind == TY_INT && d->bits == 64 && (d->flags & INT_SIGNED) ? 0
				: v->bad ? -1 : fail(v, "%s gives i64", ir_intrinsic_name(in->aux));
		}
		case IRI_WASM_MOVE:
			if (in->n != 3 || in->dst != IR_NONE)
				return fail(v, "wasm_move takes two addresses and a byte count");
			for (uint32_t j = 0; j < in->n; j++)
				if (in->a[j].kind == IRO_REG && !is_usize(otype(v, j)))
					return fail(v, "wasm_move takes usize operands");
			return 0;
		case IRI_WASM_FILL: case IRI_WASM_COPY:
			if (in->n != 2 || in->dst != IR_NONE)
				return fail(v, "a bulk WebAssembly memory operation takes two operands");
			for (uint32_t j = 0; j < 1u + (in->aux == IRI_WASM_COPY); j++) {
				const struct type *ptr = want_ref(v, j, "a byte slice");
				if (!ptr || ptr->a->kind != TY_ARRAY || ptr->a->sub != ARR_FROZEN ||
				    !is_intk(ptr->a->a) || ptr->a->a->bits != 8)
					return v->bad ? -1 : fail(v, "a byte slice is required");
			}
			return in->aux == IRI_WASM_FILL ? want_opnd(v, 1, t_uint_bits(8), "the fill byte") : 0;
		case IRI_WASM_SIZE: case IRI_WASM_GROW: case IRI_WASM_HEAP:
			if (in->n != (in->aux == IRI_WASM_GROW) || !is_usize(dst_type(v)))
				return fail(v, "invalid WebAssembly memory operation");
			if (in->n && in->a[0].kind == IRO_REG && !is_usize(otype(v, 0)))
				return fail(v, "memory_grow takes a usize page count");
			return 0;
		case IRI_DS_GROW:
			if (in->n != 2 || in->dst != IR_NONE || in->a[0].kind != IRO_IMM ||
			    (uint64_t)in->a[0].imm >= ir->nds)
				return fail(v, "ds_grow takes a stack number and a new top and gives nothing");
			if (in->a[1].kind == IRO_REG && (!(t = otype(v, 1)) || t->kind != TY_INT ||
			    t->bits != 64 || (t->flags & INT_SIGNED)))
				return v->bad ? -1 : fail(v, "ds_grow takes a usize top");
			return 0;
		case IRI_ROOT_CHECK:   /* --check-roots on a host (docs/host.md §13.3) */
			if (!in->name || in->n < 2 || in->n % 2 || in->dst != IR_NONE ||
			    in->a[1].kind != IRO_IMM)
				return fail(v, "root_check names its roots, takes an address, an immediate "
					    "size and pairs of bounds, and gives nothing");
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && (!(t = otype(v, k)) || t->kind != TY_INT ||
								 (t->flags & INT_SIGNED)))
					return v->bad ? -1 : fail(v, "root_check takes usize operands");
			return 0;
		case IRI_SIMD:   /* docs/simd.md §4.2 */
			return verify_simd(v);
		case IRI_CPU:    /* the CPU's feature bits (docs/simd.md §9.2) */
			if (in->n || !(d = dst_type(v)))
				return v->bad ? -1 : fail(v, "cpu takes nothing");
			return d->kind == TY_INT && d->bits == 64 && !(d->flags & INT_SIGNED) ? 0
				: fail(v, "cpu gives u64, not %s", ts(d));
		case IRI_CALL_PTR:   /* a #[dispatch] body through its pointer (docs/simd.md §8) */
			if (!in->callee || !(in->callee->flags & IRF_DISPATCH) || in->n < 1)
				return fail(v, "call_ptr names a #[dispatch] body and takes the pointer first");
			if (in->a[0].kind != IRO_REG || !(t = otype(v, 0)) || !is_usize(t))
				return v->bad ? -1 : fail(v, "call_ptr takes the pointer as a usize");
			if (call_args(v, in->callee, 1))
				return -1;
			if (in->callee->sret)
				return in->sret != IR_NONE && in->dst == IR_NONE ? 0
					: fail(v, "call_ptr of an aggregate result writes it through sret");
			return result_dst(v, in->callee->ret);
		case IRI_CLI: case IRI_SEI: case IRI_RESTART: case IRI_SEV: case IRI_WFE: case IRI_FENCE:
			return !in->n && in->dst == IR_NONE ? 0
				: fail(v, "%s takes and gives nothing", ir_intrinsic_name(in->aux));
		case IRI_SLEEP:
			return in->n == 1 && in->a[0].kind == IRO_IMM && in->dst == IR_NONE ? 0
				: fail(v, "sleep takes an immediate bool (sei first) and gives nothing");
		case IRI_UART_TX:  /* hal.uart (docs/fmt.md §2): mask, byte, baud */
			if (in->n != 3 || in->dst != IR_NONE || in->a[2].kind != IRO_IMM)
				return fail(v, "uart_tx takes a pin mask, a byte and an immediate baud, and "
					    "gives nothing");
			for (int k = 0; k < 2; k++)
				if (in->a[k].kind == IRO_REG && (!(t = otype(v, k)) || t->kind != TY_INT ||
								 t->bits != 8))
					return v->bad ? -1 : fail(v, "uart_tx takes u8 operands");
			return 0;
		case IRI_BLOCK:
			t = otype(v, 0);
			if (v->bad)
				return -1;
			if (!is_async_val(t))
				return fail(v, "block waits for a future, not %s", t ? ts(t) : "an immediate");
			return result_dst(v, t->a);
		default:
			return 0;
		}
	case IR_AWAIT_TAKE:
		t = in->n == 1 ? otype(v, 0) : NULL;
		if (v->bad)
			return -1;
		if (!is_async_val(t))
			return fail(v, "await_take reads a future or handle");
		return result_dst(v, t->a);
	case IR_CANCEL:
		t = in->n == 1 ? otype(v, 0) : NULL;
		if (v->bad)
			return -1;
		return is_async_val(t) ? 0 : fail(v, "cancel takes a future or handle");
	case IR_FIELD_RMW:
		if (in->n != 2 || in->a[0].kind != IRO_IMM)
			return fail(v, "field_rmw takes a register address and a value");
		if (in->space != IRS_IO)
			return fail(v, "field_rmw writes a register (io)");
		if (!in->mask || in->j == 0 || in->k + in->j > 32 ||
		    in->mask != (uint32_t)(((UINT64_C(1) << in->j) - 1) << in->k) ||
		    (in->keep & in->mask))
			return fail(v, "mask, shift, width and keep do not agree");
		t = otype(v, 1);
		if (v->bad)
			return -1;
		if (t && !is_intk(norm(t)))
			return fail(v, "a field is written with an integer, not %s", ts(t));
		return 0;
	case IR_ISR_ENTER:
		if (!(f->flags & IRF_ISR))
			return fail(v, "isr_enter outside an #[isr] function");
		if (v->b != 0 || v->i != 0)
			return fail(v, "isr_enter must be the first instruction of the entry block");
		return 0;
	case IR_BR:
		return in->nsucc == 1 ? 0 : fail(v, "br has one successor");
	case IR_CBR:
		if (in->nsucc != 2 || in->n != 1)
			return fail(v, "cbr takes a condition and two successors");
		t = otype(v, 0);
		if (v->bad)
			return -1;
		if (t && t->kind != TY_BOOL)
			return fail(v, "a branch condition is a bool, not %s", ts(t));
		return 0;
	case IR_RET:
		if (f->flags & IRF_ISR)
			return fail(v, "an #[isr] function leaves with isr_exit, not ret");
		if (f->sret || !f->ret || f->ret->kind == TY_UNIT || f->ret->kind == TY_NEVER)
			return in->n == 0 ? 0 : fail(v, "this function returns no value in a register");
		return in->n == 1 ? want_opnd(v, 0, f->ret, "the result")
				  : fail(v, "ret needs a value of type %s", ts(f->ret));
	case IR_TRAP:
		return in->aux < IRT__COUNT ? 0 : fail(v, "unknown trap reason %u", in->aux);
	case IR_ISR_EXIT:
		return f->flags & IRF_ISR ? 0 : fail(v, "isr_exit outside an #[isr] function");
	case IR_AWAIT_POINT:
		if (!(f->flags & IRF_ASYNC))
			return fail(v, "an await point outside an async function");
		if (in->nsucc != 1 || in->n == 0)
			return fail(v, "await_point takes its futures and its resume block");
		for (uint32_t k = 0; k < in->n; k++) {   /* several: join (docs/ir.md §2) */
			t = otype(v, k);
			if (v->bad)
				return -1;
			if (!is_async_val(t))
				return fail(v, "await_point waits for futures or handles");
		}
		return 0;
	case IR_SELECT:
		if (!(f->flags & IRF_ASYNC))
			return fail(v, "select outside an async function");
		if (in->n == 0 || in->nsucc != in->n)
			return fail(v, "select takes one block per future");
		for (uint32_t k = 0; k < in->n; k++) {
			t = otype(v, k);
			if (v->bad)
				return -1;
			if (!is_async_val(t))
				return fail(v, "select waits for futures or handles");
		}
		return 0;
	default:
		return 0;
	}
}

/* Rule 2: definitions on every path, as a forward must-dataflow. */
static int check_defs(struct vctx *v)
{
	const struct ir_func *f = v->f;
	uint32_t nb = f->nblocks, nw = (f->nregs + 63) / 64;
	if (!nw)
		nw = 1;
	arena a = {0};
	uint64_t *in = arena_alloc(&a, (size_t)nb * nw * sizeof *in);
	uint64_t *out = arena_alloc(&a, (size_t)nb * nw * sizeof *out);
	uint64_t *cur = arena_alloc(&a, nw * sizeof *cur);
	uint8_t *reach = arena_alloc(&a, nb);
	uint32_t *stack = arena_alloc(&a, nb * sizeof *stack);
	uint32_t **preds = arena_alloc(&a, nb * sizeof *preds);
	uint32_t *npred = arena_alloc(&a, nb * sizeof *npred), *cpred = arena_alloc(&a, nb * sizeof *cpred);

	/* Reachability and predecessors. */
	uint32_t sp = 0;
	reach[0] = 1;
	stack[sp++] = 0;
	while (sp) {
		uint32_t b = stack[--sp];
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++) {
			uint32_t s = t->succ[k];
			npred[s]++;
			if (!reach[s]) {
				reach[s] = 1;
				stack[sp++] = s;
			}
		}
	}
	for (uint32_t b = 0; b < nb; b++)
		preds[b] = arena_alloc(&a, (npred[b] ? npred[b] : 1) * sizeof **preds);
	for (uint32_t b = 0; b < nb; b++) {
		if (!reach[b])
			continue;
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		for (uint32_t k = 0; k < t->nsucc; k++)
			preds[t->succ[k]][cpred[t->succ[k]]++] = b;
	}

	/* Everything starts defined except at the entry, then shrinks. */
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t w = 0; w < nw; w++)
			out[b * nw + w] = ~UINT64_C(0);
	int changed = 1;
	while (changed) {
		changed = 0;
		for (uint32_t b = 0; b < nb; b++) {
			if (!reach[b])
				continue;
			uint64_t *bi = in + (size_t)b * nw;
			if (b == 0) {
				memset(bi, 0, nw * sizeof *bi);
				for (uint32_t r = 0; r < f->nparams; r++)
					bi[r / 64] |= UINT64_C(1) << (r % 64);
			} else {
				for (uint32_t w = 0; w < nw; w++)
					bi[w] = ~UINT64_C(0);
			}
			for (uint32_t k = 0; k < cpred[b]; k++)
				for (uint32_t w = 0; w < nw; w++)
					bi[w] &= out[(size_t)preds[b][k] * nw + w];
			memcpy(cur, bi, nw * sizeof *cur);
			const struct ir_block *bb = &f->blocks[b];
			for (uint32_t i = 0; i < bb->n; i++)
				if (bb->ins[i].dst < f->nregs)
					cur[bb->ins[i].dst / 64] |= UINT64_C(1) << (bb->ins[i].dst % 64);
			if (memcmp(cur, out + (size_t)b * nw, nw * sizeof *cur)) {
				memcpy(out + (size_t)b * nw, cur, nw * sizeof *cur);
				changed = 1;
			}
		}
	}

	/* The uses, in order, against what is defined before each. */
	int rc = 0;
	for (uint32_t b = 0; b < nb && !rc; b++) {
		if (!reach[b])
			continue;
		memcpy(cur, in + (size_t)b * nw, nw * sizeof *cur);
		const struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n && !rc; i++) {
			const struct ir_insn *x = &bb->ins[i];
			v->b = b;
			v->i = i;
			v->in = x;
			for (uint32_t k = 0; k < x->n && !rc; k++) {
				uint32_t r = x->a[k].reg;
				if (x->a[k].kind == IRO_REG && !(cur[r / 64] >> (r % 64) & 1))
					rc = fail(v, "register %%%u may be used before it is defined", r);
			}
			if (!rc && x->sret != IR_NONE && !(cur[x->sret / 64] >> (x->sret % 64) & 1))
				rc = fail(v, "register %%%u may be used before it is defined", x->sret);
			if (x->dst < f->nregs)
				cur[x->dst / 64] |= UINT64_C(1) << (x->dst % 64);
		}
	}
	arena_free(&a);
	return rc;
}

static int verify_func(const struct ir_program *ir, const struct ir_func *f, char *msg, size_t n)
{
	struct vctx v = {f, 0, 0, NULL, msg, n, 0, 0, ir_flash_is_ram(ir ? ir->p : NULL)};
	if (f->flags & IRF_EXTERN) {   /* a signature: C has the body (docs/ir.md §2) */
		if (f->nblocks) {
			snprintf(msg, n, "ir: extern fn %s has blocks", f->name);
			return -1;
		}
		return 0;
	}
	if (!f->nblocks) {
		snprintf(msg, n, "ir: fn %s has no blocks", f->name);
		return -1;
	}
	if (f->nparams > f->nregs) {
		snprintf(msg, n, "ir: fn %s has more parameters than registers", f->name);
		return -1;
	}
	if (ir->async_lowered) {  /* rule 5 */
		if (f->flags & IRF_ASYNC) {
			snprintf(msg, n, "ir: fn %s is still async after async lowering", f->name);
			return -1;
		}
		for (uint32_t r = 0; r < f->nregs; r++)
			if (is_async_val(f->regs[r].ty)) {
				snprintf(msg, n, "ir: fn %s: register %%%u has type %s after async "
					 "lowering", f->name, r, ts(f->regs[r].ty));
				return -1;
			}
	}
	/* Rule 1: blocks and terminators; rules 3, 4 and 5 per instruction. */
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *bb = &f->blocks[b];
		v.b = b;
		v.in = NULL;
		if (!bb->n)
			return fail(&v, "the block is empty");
		for (uint32_t i = 0; i < bb->n; i++) {
			v.i = i;
			v.in = &bb->ins[i];
			int term = (ir_op_flags(v.in->op) & IR_TERM) != 0;
			if (term && i + 1 < bb->n)
				return fail(&v, "a terminator in the middle of the block");
			if (!term && i + 1 == bb->n)
				return fail(&v, "the block does not end in a terminator");
			if (v.in->dst != IR_NONE && v.in->dst >= f->nregs)
				return fail(&v, "the destination is not a register of the function");
			if (check_insn(&v, ir))
				return -1;
		}
	}
	return check_defs(&v);
}

int ir_verify(const struct ir_program *ir, const struct ir_func *f, char *msg, size_t n)
{
	if (n)
		msg[0] = 0;
	if (f)
		return verify_func(ir, f, msg, n);
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		if (ir->funcs[i]->flags & IRF_LOWERED)
			if (verify_func(ir, ir->funcs[i], msg, n))
				return -1;
	return 0;
}

/* ---- merging the identical copies of two programs (docs/cores.md §2) ------ */

struct mpair {
	struct ir_func *f, *g;   /* core 0's function, core k's copy of it */
	int alive;
};

static int mp_find(const struct mpair *mp, uint32_t n, const struct ir_func *g)
{
	for (uint32_t i = 0; i < n; i++)
		if (mp[i].g == g)
			return (int)i;
	return -1;
}

enum body_match { MATCH_EXACT, MATCH_SCALARS, MATCH_STORES };

/* mconst propagates registers, arguments and results across calls. When
 * that can affect checkfree, events or async, only admit writes it does
 * not propagate and flatten leaves in memory. */
static int edit_immediate(const struct ir_func *f, const struct ir_insn *in, uint32_t i,
			  enum body_match match)
{
	if (match == MATCH_EXACT)
		return 0;
	if (in->op == IR_STORE && in->space == IRS_RAM && i == 1)
		return match == MATCH_SCALARS || opt_stays_in_memory(f, in->a[0].reg);
	return match == MATCH_SCALARS && ((ir_op_flags(in->op) & (IR_BIN | IR_CMP | IR_CHECK)) ||
	       in->op == IR_COPY || in->op == IR_RET || in->op == IR_CAST || in->op == IR_NEG ||
	       in->op == IR_NOT || in->op == IR_SHL || in->op == IR_SHR || in->op == IR_CALL);
}

static int same_opnds(const struct ir_func *f, const struct ir_insn *a, const struct ir_insn *b,
		      enum body_match match)
{
	if (a->n != b->n)
		return 0;
	for (uint32_t i = 0; i < a->n; i++)
		if (a->a[i].kind != b->a[i].kind || a->a[i].reg != b->a[i].reg ||
		    (a->a[i].imm != b->a[i].imm && !edit_immediate(f, a, i, match)))
			return 0;
	return 1;
}

/* f's body and g's, instruction by instruction, the same: a callee the
 * same function or a pair still alive, a static the same one. */
static int same_body(const struct ir_func *f, const struct ir_func *g, const struct mpair *mp,
		     uint32_t n, enum body_match match)
{
	if (f->nparams != g->nparams || f->sret != g->sret || f->ret != g->ret ||
	    f->nregs != g->nregs || f->nslots != g->nslots || f->nblocks != g->nblocks ||
	    f->flags != g->flags || f->nawait != g->nawait || f->pool != g->pool)
		return 0;
	for (uint32_t i = 0; i < f->nparams; i++)
		if ((f->byval ? f->byval[i] : 0) != (g->byval ? g->byval[i] : 0))
			return 0;
	for (uint32_t i = 0; i < f->nregs; i++)
		if (f->regs[i].ty != g->regs[i].ty)
			return 0;
	for (uint32_t i = 0; i < f->nslots; i++)
		if (f->slots[i].ty != g->slots[i].ty)
			return 0;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		const struct ir_block *x = &f->blocks[b], *y = &g->blocks[b];
		if (x->n != y->n)
			return 0;
		for (uint32_t i = 0; i < x->n; i++) {
			const struct ir_insn *p = &x->ins[i], *q = &y->ins[i];
			if (p->op != q->op || p->space != q->space || p->aux != q->aux || p->dst != q->dst ||
			    p->ty != q->ty || p->k != q->k || p->j != q->j || p->mask != q->mask ||
			    p->keep != q->keep || p->sret != q->sret || p->nsucc != q->nsucc ||
			    p->glob != q->glob || !same_opnds(f, p, q, match) ||
			    (p->name != q->name && (!p->name || !q->name || strcmp(p->name, q->name))))
				return 0;
			for (uint32_t s = 0; s < p->nsucc; s++)
				if (p->succ[s] != q->succ[s])
					return 0;
			if (p->callee != q->callee) {
				int k = p->callee && q->callee ? mp_find(mp, n, q->callee) : -1;
				if (k < 0 || !mp[k].alive || mp[k].f != p->callee)
					return 0;
			}
		}
	}
	return 1;
}

uint32_t ir_merge_copies(struct ir_program *ir)
{
	const uint32_t no = IRF_ISR | IRF_MAIN | IRF_START | IRF_TRAP | IRF_INIT | IRF_CORE |
		IRF_LAUNCH | IRF_RESET | IRF_RAM | IRF_ASYNC | IRF_FAILED;
	arena a = {0};
	struct mpair *mp = arena_alloc(&a, (ir->nfuncs + 1) * sizeof *mp);
	uint32_t n = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *g = ir->funcs[i];
		const char *dot = g->core ? strchr(g->name, '.') : NULL;
		if (!dot || strncmp(g->name, "core", 4) || (g->flags & no) || !(g->flags & IRF_LOWERED))
			continue;
		int machine = 0;
		for (uint32_t s = 0; s < ir->nstates && !machine; s++)
			machine = ir->states[s]->poll == g || ir->states[s]->cancel == g;
		for (uint32_t j = 0; j < ir->nfuncs && !machine; j++) {
			struct ir_func *f = ir->funcs[j];
			if (f->core || (f->flags & (no | IRF_SHARED)) || f->decl != g->decl ||
			    strcmp(f->name, dot + 1))
				continue;
			for (uint32_t s = 0; s < ir->nstates; s++)
				machine |= ir->states[s]->poll == f || ir->states[s]->cancel == f;
			if (!machine)
				mp[n++] = (struct mpair){f, g, 1};
			break;
		}
	}
	for (int changed = 1; changed;) {
		changed = 0;
		for (uint32_t i = 0; i < n; i++)
			if (mp[i].alive && !same_body(mp[i].f, mp[i].g, mp, n, MATCH_EXACT)) {
				mp[i].alive = 0;
				changed = 1;
			}
	}
	uint32_t merged = 0;
	for (uint32_t i = 0; i < n; i++)
		merged += mp[i].alive;
	if (!merged) {
		arena_free(&a);
		return 0;
	}
	/* every call of a copy calls core 0's function, which both programs
	 * now share; the copies and their checks go */
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				struct ir_insn *in = &f->blocks[b].ins[k];
				int p = in->callee && in->callee->core ? mp_find(mp, n, in->callee) : -1;
				if (p >= 0 && mp[p].alive)
					in->callee = mp[p].f;
			}
	}
	for (uint32_t i = 0; i < n; i++)
		if (mp[i].alive)
			mp[i].f->flags |= IRF_SHARED;
	uint32_t m = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		int p = mp_find(mp, n, ir->funcs[i]);
		if (p < 0 || !mp[p].alive)
			ir->funcs[m++] = ir->funcs[i];
	}
	ir->nfuncs = m;
	m = 0;
	for (uint32_t i = 0; i < ir->nchecks; i++) {
		int p = mp_find(mp, n, ir->checks[i].f);
		if (p < 0 || !mp[p].alive)
			ir->checks[m++] = ir->checks[i];
	}
	ir->nchecks = m;
	arena_free(&a);
	return merged;
}

/* ---- checking an edited body --------------------------------------------- */

static int lower_checked(struct ir_program *ir, struct ir_func *f)
{
	char why[256];
	return f && ir_lower_body(ir, f) == 0 && !diag_error_count() &&
	       ir_verify(ir, f, why, sizeof why) == 0;
}

int ir_relower_leaf(struct program *p, struct node *fresh_fn)
{
	if (p->ir_value_dependent)
		return 0;
	struct ir_program *ir = ir_lower_start(p);
	struct ir_func *f = ir_lower_entry(ir, fresh_fn->decl);
	int ok = lower_checked(ir, f) && ir->nfuncs == 1 && !ir->nstatics;
	ir_free(ir);
	return ok;
}

/* Data-stack and store-root summaries are keyed by identity of a checked
 * node. Keep those identities while lowering the rechecked body's literal
 * values. Each replacement is undone even when lowering reports an error. */
struct literal_edit {
	struct node *node;
	span sp;
	uint16_t op;
	struct literal_edit *next;
};

static int edit_literals(arena *a, struct literal_edit **undo, struct node *x,
			 const struct node *y)
{
	if (!x || !y)
		return x == y;
	if (x->kind != y->kind || x->ty != y->ty || x->flags != y->flags || x->name != y->name ||
	    x->n != y->n || (x->op != y->op && x->kind != N_BOOL))
		return 0;
	if (x->kind == N_INT || x->kind == N_DECIMAL || x->kind == N_BOOL || x->kind == N_BYTE) {
		struct literal_edit *e = arena_alloc(a, sizeof *e);
		*e = (struct literal_edit){x, x->sp, x->op, *undo};
		*undo = e;
		x->sp = y->sp;
		x->op = y->op;
		return 1;
	}
	for (uint32_t i = 0; i < x->n; i++)
		if (!edit_literals(a, undo, x->list[i], y->list[i]))
			return 0;
	return edit_literals(a, undo, x->a, y->a) && edit_literals(a, undo, x->b, y->b) &&
	       edit_literals(a, undo, x->c, y->c) && edit_literals(a, undo, x->d, y->d);
}

int ir_relower_fn(struct program *p, struct node *old_fn, struct node *fresh_fn)
{
	struct ir_program *ir = ir_lower_start(p);
	struct ir_func *f = ir_lower_entry(ir, old_fn->decl);
	int ok = 0;
	if (f) {
		/* Lower the two bodies from the same signature in the same
		 * scratch program so globals and callees compare by identity.
		 * Never share writable register capacity between the bodies. */
		struct ir_func signature = *f;
		signature.capregs = signature.nregs;
		struct literal_edit *undo = NULL;
		if (lower_checked(ir, f) && edit_literals(&ir->a, &undo, old_fn->c, fresh_fn->c)) {
			struct ir_func before = *f;
			*f = signature;
			ok = lower_checked(ir, f) && same_body(&before, f, NULL, 0,
				p->ir_value_dependent ? MATCH_STORES : MATCH_SCALARS);
		}
		for (; undo; undo = undo->next) {
			undo->node->sp = undo->sp;
			undo->node->op = undo->op;
		}
	}
	ir_free(ir);
	return ok;
}
