/* The whole-program passes: reachability, monomorphisation, manifest
 * constant propagation, check elimination, #[checkfree], and the reports
 * built on them. docs/passes.md is the spec; the section numbers below
 * refer to it.
 *
 * Layout of this file:
 *
 *   1. common: the log, types as machine integers, instruction kinds;
 *   2. the walk over the call graph that pass_reach and pass_mono share;
 *   3. pass_reach;
 *   4. pass_mono: instantiation, merging, sizes;
 *   5. pass_mconst: constant propagation and register writes;
 *   6. pass_checks: value ranges;
 *   7. pass_checkfree;
 *   8. reports: --why and --checks.
 *
 * Every pass keeps its own tables in an arena it frees when it ends; what
 * it leaves on the program lives in the program's arena. Nothing here
 * recurses: the analyses are worklists over blocks, the walk is a queue. */

#include "opt.h"
#include "opt_alias.h"
#include "threads.h"
#include "cabi.h"
#include "accel.h"
#include "ast.h"
#include "comptime.h"
#include "cores.h"
#include "host.h"
#include "manifest.h"
#include "types.h"

#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- 1. common ------------------------------------------------------------ */

static void vlog(const struct ir_program *ir, const char *fmt, ...) DIAG_PRINTF(2, 3);
static void vlog(const struct ir_program *ir, const char *fmt, ...)
{
	if (!ir->log)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(ir->log, fmt, ap);
	va_end(ap);
}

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

static const char *plural(uint32_t n, const char *one, const char *many)
{
	return n == 1 ? one : many;
}

static const struct type *norm(const struct type *t)
{
	return t && t->kind == TY_BITS ? t->a : t;
}

/* A type as a machine integer: its width and sign. Integers with a byte
 * order or without a width are not machine integers here. */
struct ity {
	int ok;
	int bits;
	int sgn;
};

static struct ity ity_of(const struct type *t)
{
	struct ity r = {0, 0, 0};
	t = norm(t);
	if (!t)
		return r;
	if (t->kind == TY_INT && t->bits > 0 && t->bits <= 64 &&
	    !(t->flags & (INT_ENDIAN | INT_VAR))) {
		r.ok = 1;
		r.bits = t->bits;
		r.sgn = (t->flags & INT_SIGNED) != 0;
	} else if (t->kind == TY_UNITQ && type_layout((struct type *)t) == 0 && t->size >= 1 &&
		   t->size <= 8) {
		r.ok = 1;
		r.bits = (int)t->size * 8;
	} else if (t->kind == TY_BOOL) {
		r.ok = 1;
		r.bits = 1;
	}
	return r;
}

static uint64_t width_mask(int bits)
{
	return bits >= 64 ? ~UINT64_C(0) : (UINT64_C(1) << bits) - 1;
}

/* The value v (any bits) as the canonical immediate of type it: the low
 * bits, sign-extended for a signed type. */
static int64_t canon(struct ity it, uint64_t v)
{
	uint64_t m = width_mask(it.bits);
	v &= m;
	if (it.sgn && it.bits < 64 && (v >> (it.bits - 1)) & 1)
		v |= ~m;
	return (int64_t)v;
}

static int64_t ity_min(struct ity it)
{
	if (!it.sgn)
		return 0;
	return it.bits >= 64 ? INT64_MIN : -(INT64_C(1) << (it.bits - 1));
}

static int64_t ity_max(struct ity it)
{
	if (it.bits >= 64)
		return INT64_MAX;
	return it.sgn ? (INT64_C(1) << (it.bits - 1)) - 1 : (int64_t)width_mask(it.bits);
}

static const struct type *reg_ty(const struct ir_func *f, uint32_t r)
{
	return r < f->nregs ? f->regs[r].ty : NULL;
}

/* Does in only compute its result: no memory write, no I/O, no call,
 * no trap? Such an instruction may be deleted when nobody reads it. */
static int pure(const struct ir_insn *in)
{
	unsigned fl = ir_op_flags(in->op);
	if (fl & (IR_BIN | IR_CMP))
		return 1;
	switch (in->op) {
	case IR_COPY: case IR_SHL: case IR_SHR: case IR_NEG: case IR_NOT: case IR_CAST:
	case IR_OVF_ADD: case IR_OVF_SUB: case IR_OVF_MUL: case IR_ADDR: case IR_GLOBAL:
	case IR_FIELD: case IR_ELEM: case IR_PAYLOAD: case IR_LEN: case IR_MKSLICE:
		return 1;
	case IR_LOAD: case IR_GET_TAG: case IR_NEXT_VARIANT:
		return in->space != IRS_IO;
	case IR_INTRINSIC:
		return in->aux == IRI_FITS || in->aux == IRI_UNIT || in->aux == IRI_AS_STR ||
		       in->aux == IRI_POPCNT || in->aux == IRI_CLZ || in->aux == IRI_CTZ ||
		       in->aux == IRI_FSQRT || in->aux == IRI_CRC32C64 ||
		       in->aux == IRI_AES_ENC || in->aux == IRI_AES_DEC || in->aux == IRI_AES_FEEDBACK;
	default:
		return 0;
	}
}

/* An instance: a function made for type arguments, or for a space other
 * than ram (§2). */
static int is_instance(const struct ir_func *f)
{
	if (f->ntargs)
		return 1;
	for (uint32_t i = 0; i < f->nspaces; i++)
		if (f->spaces[i] != IRS_RAM)
			return 1;
	return 0;
}

static int has_callee(const struct ir_insn *in)
{
	return (in->op == IR_CALL || in->op == IR_FUTURE || in->op == IR_SPAWN ||
		in->op == IR_FNADDR) && in->callee;
}

static struct node *attr_of(const struct node *fn, int kind)
{
	for (uint32_t i = 0; fn && fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == kind + 1)
			return fn->attrs->list[i];
	return NULL;
}

/* How an entry point is an entry point, for -v and --why. */
static void entry_desc(const struct ir_func *f, char *buf, size_t n)
{
	if (f->flags & IRF_MAIN)
		snprintf(buf, n, "fn main");
	else if (f->flags & IRF_START)
		snprintf(buf, n, "the executor of async fn main");
	else if (f->flags & IRF_ISR)
		snprintf(buf, n, "isr %s", f->vector ? f->vector : "?");
	else if (attr_of(f->fn, ATTR_THREAD))
		snprintf(buf, n, "thread");
	else if (f->flags & IRF_TRAP)
		snprintf(buf, n, "trap");
	else if (f->flags & IRF_INIT)
		snprintf(buf, n, "the start-up hook");
	else if (f->flags & IRF_LAUNCH)
		snprintf(buf, n, "the start method");
	else if (f->flags & IRF_RESET)
		snprintf(buf, n, "the reset");
	else if (f->flags & IRF_CORE)
		snprintf(buf, n, "core %u", f->core);
	else if (f->flags & IRF_EXPORT)
		snprintf(buf, n, "exported");
	else if (f->flags & IRF_CCALLBACK)
		snprintf(buf, n, "#[c_callback]: C may call it by its name");
	else
		snprintf(buf, n, "library mode");
}

/* The source text of sp, white space runs as one space, at most 48
 * characters (then "..."). */
static const char *span_text(span sp, char *buf, size_t n)
{
	const struct source_file *sf = diag_file(sp.file);
	uint32_t end = sp.end > sf->len ? sf->len : sp.end;
	size_t k = 0;
	int space = 0;
	for (uint32_t i = sp.start; i < end && k + 4 < n; i++) {
		char c = sf->text[i];
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
			space = 1;
			continue;
		}
		if (space && k)
			buf[k++] = ' ';
		space = 0;
		if (k >= 48) {
			memcpy(buf + k, "...", 3);
			k += 3;
			break;
		}
		buf[k++] = c;
	}
	buf[k] = 0;
	return buf;
}

/* ---- 2. the walk ------------------------------------------------------------ */

enum { WALK_REACH, WALK_MONO };

struct walk {
	uint32_t kept, pending, statics;
	uint32_t dropped_funcs, dropped_statics;
	struct ir_func **lowered;   /* what this walk lowered, in order */
	uint32_t nlowered, caplowered;
	int errors;
};

static int static_by_id(const void *a, const void *b)
{
	const struct ir_static *x = *(struct ir_static *const *)a, *y = *(struct ir_static *const *)b;
	return x->id < y->id ? -1 : x->id > y->id;
}

/* Keeps the statics the kept functions reference, in creation order (a
 * static a later lowering refers to again comes back). */
static uint32_t sweep_statics(struct ir_program *ir, arena *a)
{
	uint32_t n = 0, cap = 0;
	struct ir_static **list = NULL;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				struct ir_insn *in = &f->blocks[b].ins[k];
				if (in->op == IR_GLOBAL && in->glob) {
					list = grow(a, list, n, &cap, sizeof *list);
					list[n++] = in->glob;
				}
			}
	}
	/* and the statics their initial values refer to (ir_ref), to the end */
	for (uint32_t i = 0; i < n; i++)
		for (uint32_t j = 0; j < list[i]->nrefs; j++) {
			struct ir_static *t = list[i]->refs[j].s;
			int seen = 0;
			for (uint32_t k = 0; k < n && !seen; k++)
				seen = list[k] == t;
			if (t && !seen) {
				list = grow(a, list, n, &cap, sizeof *list);
				list[n++] = t;
			}
		}
	if (n)
		qsort(list, n, sizeof *list, static_by_id);
	uint32_t m = 0;
	for (uint32_t i = 0; i < n; i++)
		if (!m || list[m - 1] != list[i])
			list[m++] = list[i];
	uint32_t before = ir->nstatics;
	ir->statics = arena_alloc(&ir->a, (m ? m : 1) * sizeof *ir->statics);
	if (m)
		memcpy(ir->statics, list, m * sizeof *list);
	ir->nstatics = ir->capstatics = m;
	return before > m ? before - m : 0;
}

uint32_t opt_sweep_statics(struct ir_program *ir)
{
	arena a = {0};
	uint32_t n = sweep_statics(ir, &a);
	arena_free(&a);
	return n;
}

/* From the entry points over call, future and spawn, breadth first:
 * marks what is reached (f->mark = 1), lowers reached bodies (WALK_REACH:
 * not instances; WALK_MONO: everything), then drops what was not reached
 * and the statics nobody references. */
static void walk(struct ir_program *ir, int mode, arena *a, struct walk *w)
{
	memset(w, 0, sizeof *w);
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		ir->funcs[i]->mark = 0;
	uint32_t n = 0, cap = 0, head = 0;
	struct ir_func **q = NULL;
	for (uint32_t i = 0; i < ir->nentries; i++)
		if (!ir->entries[i]->mark) {
			ir->entries[i]->mark = 1;
			q = grow(a, q, n, &cap, sizeof *q);
			q[n++] = ir->entries[i];
		}
	while (head < n) {
		struct ir_func *g = q[head++];
		/* Record this before constant propagation can drop a branch.
		 * Calls in generic instances first appear in the mono walk. */
		if (g->flags & (IRF_ASYNC | IRF_CHECKFREE))
			ir->p->ir_value_dependent = 1;
		if (!(g->flags & (IRF_LOWERED | IRF_FAILED))) {
			if (mode == WALK_REACH && is_instance(g)) {
				w->pending++;
				continue;
			}
			if (ir_lower_body(ir, g) != 0) {
				w->errors++;
				continue;
			}
			w->lowered = grow(a, w->lowered, w->nlowered, &w->caplowered, sizeof *w->lowered);
			w->lowered[w->nlowered++] = g;
		}
		if (g->flags & IRF_FAILED)
			continue;
		for (uint32_t b = 0; b < g->nblocks; b++)
			for (uint32_t k = 0; k < g->blocks[b].n; k++) {
				struct ir_insn *in = &g->blocks[b].ins[k];
				/* an accelerated trait's function resolved to the part's
				 * engine: the call reaches the engine's (docs/accel.md §2) */
				struct decl *eng = has_callee(in) && !in->callee->ntargs
					? accel_target(ir->p, in->callee->decl) : NULL;
				struct ir_func *ef = eng ? ir_lower_like(ir, eng, in->callee) : NULL;
				if (ef && ef != in->callee)
					in->callee = ef;
				if (has_callee(in) && !in->callee->mark) {
					in->callee->mark = 1;
					q = grow(a, q, n, &cap, sizeof *q);
					q[n++] = in->callee;
				}
			}
	}
	uint32_t m = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		if (ir->funcs[i]->mark)
			ir->funcs[m++] = ir->funcs[i];
	w->dropped_funcs = ir->nfuncs - m;
	ir->nfuncs = m;
	w->kept = m;
	w->dropped_statics = sweep_statics(ir, a);
	w->statics = ir->nstatics;
}

/* ---- 3. pass_reach ------------------------------------------------------------ */

static int is_root(const struct module *m)
{
	return m && !strcmp(m->name, "main");
}

static void add_entry(struct ir_program *ir, struct ir_func *f, uint32_t *cap)
{
	for (uint32_t i = 0; i < ir->nentries; i++)
		if (ir->entries[i] == f)
			return;
	ir->entries = grow(&ir->a, ir->entries, ir->nentries, cap, sizeof *ir->entries);
	ir->entries[ir->nentries++] = f;
}

/* The entry point for the function node x, or NULL (an error was
 * reported if its signature cannot be lowered). */
static struct ir_func *entry_of(struct ir_program *ir, struct node *x, int *errors)
{
	if (!x->decl || !ir_lowered_alone(x))
		return NULL;
	struct ir_func *f = ir_lower_entry(ir, x->decl);
	if (!f)
		(*errors)++;
	return f;
}

/* The functions with a body that would get an IR function of their own,
 * in module and declaration order, that no kept function comes from. */
static void log_unreached(const struct ir_program *ir)
{
	struct program *p = ir->p;
	int first = 1;
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind != N_FN || !ir_lowered_alone(x))
					continue;
				int kept = 0;
				for (uint32_t j = 0; j < ir->nfuncs && !kept; j++)
					kept = ir->funcs[j]->decl == x->decl;
				if (kept)
					continue;
				vlog(ir, "%s%s%s%s", first ? "reach: not reached: " : ", ",
				     is_root(p->mods[i]) ? "" : p->mods[i]->name,
				     is_root(p->mods[i]) ? "" : ".", x->decl->name);
				first = 0;
			}
		}
	if (!first)
		vlog(ir, "\n");
}

/* Is a kept function that is not an interrupt handler declared in m? */
static int module_used(const struct ir_program *ir, const struct module *m)
{
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		const struct ir_func *f = ir->funcs[i];
		if (!(f->flags & IRF_ISR) && f->decl && f->decl->mod == m)
			return 1;
	}
	return 0;
}

static int is_entry_decl(const struct ir_program *ir, const struct decl *d)
{
	for (uint32_t i = 0; i < ir->nentries; i++)
		if (ir->entries[i]->decl == d)
			return 1;
	return 0;
}

/* Two bound handlers for one vector: the manifest pass refuses two in
 * the root module; one bound from a library is refused here, when the
 * program uses that library (docs/passes.md §2). */
static int vector_clash(const struct ir_program *ir)
{
	int errors = 0;
	for (uint32_t i = 0; i < ir->nentries; i++) {
		const struct ir_func *f = ir->entries[i];
		if (!(f->flags & IRF_ISR) || !f->vector)
			continue;
		for (uint32_t j = 0; j < i; j++) {
			const struct ir_func *g = ir->entries[j];
			if (!(g->flags & IRF_ISR) || !g->vector || strcmp(f->vector, g->vector) != 0)
				continue;
			if (f->decl && g->decl && f->decl->mod == g->decl->mod)
				continue;   /* one module: the manifest pass reported it */
			const struct ir_func *lib = f->decl && f->decl->mod && strcmp(f->decl->mod->name,
				"main") ? f : g;
			const struct ir_func *other = lib == f ? g : f;
			if (lib->exec)   /* docs/exec.md §15.2 */
				error_at(other->fn ? other->fn->nsp : other->sp, "vector %s has two handlers: "
					 "%s, and the %s executor's %s, which a task with #[executor(priority = "
					 "%s)] puts there", f->vector, other->name, lib->exec == 1 ? "high" : "mid",
					 lib->name, lib->exec == 1 ? "high" : "mid");
			else
				error_at(other->fn ? other->fn->nsp : other->sp, "vector %s has two handlers: "
					 "%s, and %s, which the program binds by using module %s", f->vector,
					 other->name, lib->name,
					 lib->decl && lib->decl->mod ? lib->decl->mod->name : "?");
			if (lib->fn)
				note_at(lib->fn->nsp, "%s handles %s", lib->name, f->vector);
			errors++;
		}
	}
	return errors;
}

/* The pin text of a pin.edge call, for the suggestion: the receiver of
 * `btn.edge()`, or the first argument of `gpio.edge(btn)`. */
static const char *edge_pin(span sp, char *buf, size_t n)
{
	const struct source_file *sf = diag_file(sp.file);
	uint32_t end = sp.end > sf->len ? sf->len : sp.end, s = sp.start, e;
	const char *t = sf->text;
	uint32_t dot = end;
	for (uint32_t i = s; i + 5 < end; i++)
		if (!memcmp(t + i, ".edge", 5))
			dot = i;
	if (dot == end)
		return "pin";
	uint32_t open = dot + 5;
	while (open < end && t[open] != '(')
		open++;
	e = open + 1;
	while (e < end && t[e] != ',' && t[e] != ')')
		e++;
	if (open + 1 < e && t[open + 1] != '=') {
		s = open + 1;       /* gpio.edge(btn, ...) */
	} else {
		e = dot;            /* btn.edge(...) */
		if (e - s > 6 && !memcmp(t + s, "await ", 6))
			s += 6;
	}
	while (s < e && (t[s] == ' ' || t[s] == '('))
		s++;
	size_t k = 0;
	for (uint32_t i = s; i < e && k + 1 < n; i++)
		buf[k++] = t[i];
	buf[k] = '\0';
	return k ? buf : "pin";
}

/* A wait on a pin change (hal.gpio's edge) binds hal.gpio.edge's handler,
 * which records the change, but it does not turn the pin's interrupt on:
 * the program does, with a function (not a wait) carrying #[sense(_,
 * VECTOR)], such as pcint.enable. With none kept, the wait never ends, so it is an error
 * (docs/exec.md §5, docs/passes.md §2). */
static int edge_unarmed(const struct ir_program *ir)
{
	const char *vec = NULL;
	for (uint32_t i = 0; i < ir->nentries && !vec; i++) {
		const struct ir_func *f = ir->entries[i];
		if ((f->flags & IRF_ISR) && f->vector && f->decl && f->decl->mod &&
		    !strcmp(f->decl->mod->name, "hal.gpio.edge"))
			vec = f->vector;
	}
	if (!vec)
		return 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		const struct ir_func *g = ir->funcs[i];
		const struct node *a = g->flags & IRF_ASYNC ? NULL : attr_of(g->fn, ATTR_SENSE);
		if (a && a->n == 2 && a->list[1]->kind == N_IDENT && a->list[1]->name &&
		    !strcmp(a->list[1]->name, vec))
			return 0;
	}
	int errors = 0;
	span last = {0};
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		const struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *in = &f->blocks[b].ins[k];
				const struct decl *d = has_callee(in) ? in->callee->decl : NULL;
				if (!d || !d->mod || strcmp(d->mod->name, "hal.gpio") || !d->name ||
				    strcmp(d->name, "edge"))
					continue;
				if (in->sp.file == last.file && in->sp.start == last.start &&
				    in->sp.end == last.end)
					continue;
				last = in->sp;
				char pin[64];
				error_at(in->sp, "this wait on a pin change never ends: nothing in the "
					 "program turns %s on; call hal.pcint's pcint.enable(%s) first", vec,
					 edge_pin(in->sp, pin, sizeof pin));
				errors++;
			}
	}
	return errors;
}

/* hal.cpu.bound(v): whether the program binds vector v (docs/exec.md §2),
 * in core k's program its own line of it (docs/cores.md §2). */
static int vector_bound(const struct ir_program *ir, int64_t v)
{
	const struct manifest *m = ir->p->manifest;
	for (uint32_t c = 0; ir->core && m && c < m->ncore_vectors; c++)
		if (m->core_vectors[c].vector == (uint64_t)v)
			v = m->core_vectors[c].core1;
	int on = 0;
	for (uint32_t k = 0; k < ir->nvectors; k++)
		on |= ir->vectors[k].number == v;
	return on;
}

static int vector_cmp(const void *a, const void *b)
{
	const struct ir_vector *x = a, *y = b;
	if (x->number != y->number)
		return x->number < y->number ? -1 : 1;
	return strcmp(x->name, y->name);
}

/* A library's interrupt handler is bound when the program uses the
 * library: when a kept function other than a handler belongs to its
 * module (docs/passes.md §2). Binding one may reach more, so repeat:
 * pass_reach first, then pass_mono for what only an instance reaches (a
 * generic driver's wait, docs/drivers.md §9). Returns the errors. */
static int bind_handlers(struct ir_program *ir, int mode, arena *a, struct walk *w, uint32_t *cap,
			 int errors)
{
	struct program *p = ir->p;
	int before = errors;
	for (int more = 1; more && !errors;) {
		more = 0;
		for (uint32_t i = 0; i < p->nmods; i++) {
			if (is_root(p->mods[i]) || !module_used(ir, p->mods[i]))
				continue;
			for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
				struct node *root = p->mods[i]->files[fi].root;
				for (uint32_t k = 0; k < root->n; k++) {
					struct node *x = root->list[k];
					struct ir_func *f;
					if (x->kind != N_FN || !attr_of(x, ATTR_ISR) || !x->decl ||
					    !ir_lowered_alone(x) || is_entry_decl(ir, x->decl))
						continue;
					if (ir->core && !p->has_exec) {
						/* a core block's statements: their waits are
						 * .block() forms, which poll (docs/cores.md §2) */
						error_at(p->cores[ir->core]->nsp, "core %u uses %s, whose "
							 "interrupt handler %s would wake an executor, and "
							 "the core's block runs none: use the .block() forms, "
							 "or give the core an executor of its own, core %u { "
							 "async fn main() { … } } (docs/concept.md)",
							 ir->core, p->mods[i]->name, x->name, ir->core);
						errors++;
						break;
					}
					/* the manifest pass let a library's handler of a
					 * vector the part lacks through: an error only when
					 * the program binds it */
					struct node *av = attr_of(x, ATTR_ISR);
					struct node *vn = av->n ? av->list[0] : NULL;
					if (vn && vn->kind == N_IDENT && p->manifest &&
					    manifest_vector(p->manifest, vn->name) < 0) {
						error_at(vn->sp, "'%s' is not an interrupt vector of %s; the "
							 "program binds this handler by using module %s",
							 vn->name, p->manifest->name, p->mods[i]->name);
						errors++;
						continue;
					}
					if (vn && vn->kind == N_IDENT && !p->manifest && p->host_mf &&
					    !host_signal(p->host_mf, vn->name)) {
						error_at(vn->sp, "'%s' is not a signal of %s; the program binds "
							 "this handler by using module %s", vn->name,
							 p->host_mf->name, p->mods[i]->name);
						errors++;
						continue;
					}
					if ((f = entry_of(ir, x, &errors))) {
						/* core k's own line of it (docs/cores.md §2) */
						if (ir->core && f->vector)
							f->vector = manifest_core_vector(p->manifest, f->vector,
											 ir->core);
						f->core = ir->core;
						add_entry(ir, f, cap);
						more = 1;
					}
				}
			}
		}
		if (more) {
			walk(ir, mode, a, w);
			errors += w->errors;
		}
	}
	return errors - before;
}

/* The C boundary's entry points (docs/passes.md §2, docs/cabi.md §6): a
 * #[c_callback] fn the program hands to C (a fnaddr the walk met) may be
 * called with anything, and so may one the linked C objects call by its
 * name; rooting those reaches more extern functions, which pull in more
 * objects, so link and walk until nothing is new. A core block's program
 * calls no C: its callbacks would be core 0's. Returns the errors. */
static int c_entries(struct ir_program *ir, int mode, arena *a, struct walk *w, uint32_t *cap,
		     int errors)
{
	int before = errors;
	for (int round = 0; !errors; round++) {
		int more = 0;
		for (uint32_t i = 0; i < ir->nfuncs; i++) {
			struct ir_func *f = ir->funcs[i];
			if (ir->core && (f->flags & (IRF_EXTERN | IRF_CCALLBACK))) {
				error_at(f->sp, "core %u's program reaches the C boundary at '%s': extern \"C\" "
					 "functions and #[c_callback] fns are core 0's (docs/toolchain.md)",
					 ir->core, f->name);
				return errors - before + 1;
			}
			if ((f->flags & IRF_CCALLBACK) && f->decl && !is_entry_decl(ir, f->decl)) {
				add_entry(ir, f, cap);
				more = 1;
			}
		}
		/* a library links no C: what it calls is the project's (docs/export.md §2) */
		if (cabi_uses_c(ir) && !ir->core && !ir->p->lib) {
			arena la = {0};
			int failed = 0;
			const struct manifest *m = ir->p->manifest;
			int rv = m && m->arch && !strncmp(m->arch, "Rv32", 4);
			struct link *L = m && m->arch && (rv || !strncmp(m->arch, "Arm", 3))
				? cabi_link(ir, &la, rv ? LINK_RV32 : LINK_THUMB,
					    rv ? m->riscv.isa.e != 0 : manifest_arm_mainline(m->arch),
					    &failed)
				: NULL;
			if (m && m->arch && !strncmp(m->arch, "Avr", 3)) {
				/* docs/cabi.md §9: the linker reads Thumb and RV32 objects */
				const struct ir_func *at = NULL;
				for (uint32_t i = 0; i < ir->nfuncs && !at; i++)
					if (ir->funcs[i]->flags & (IRF_EXTERN | IRF_CCALLBACK))
						at = ir->funcs[i];
				if (at)
					error_at(at->sp, "'%s' is on the C boundary, and the %s links no C: the "
						 "linker reads Thumb and RV32 objects (docs/toolchain.md)", at->name,
						 m->name);
				else
					error_plain("[c] names C objects, and the %s links no C: the linker reads "
						    "Thumb and RV32 objects (docs/toolchain.md)", m->name);
				errors++;
				break;
			}
			struct decl *want[64];
			uint32_t n = L ? cabi_wanted_callbacks(ir, L, want, 64) : 0;
			errors += failed;
			for (uint32_t i = 0; i < n && !errors; i++) {
				struct ir_func *f = want[i]->node ? entry_of(ir, want[i]->node, &errors) : NULL;
				if (f) {
					add_entry(ir, f, cap);
					more = 1;
				}
			}
			arena_free(&la);
		}
		if (!more || errors)
			break;
		walk(ir, mode, a, w);
		errors += w->errors;
		if (round > 64) {
			error_plain("the C objects and the callbacks they call do not settle");
			errors++;
		}
	}
	return errors - before;
}

/* ir->vectors: each vector a kept handler binds, by number. */
static void build_vectors(struct ir_program *ir)
{
	struct program *p = ir->p;
	ir->nvectors = 0;
	uint32_t nv = 0;
	for (uint32_t i = 0; i < ir->nentries; i++)
		nv += (ir->entries[i]->flags & IRF_ISR) && ir->entries[i]->vector;
	ir->vectors = arena_alloc(&ir->a, (nv ? nv : 1) * sizeof *ir->vectors);
	for (uint32_t i = 0; i < ir->nentries; i++) {
		struct ir_func *f = ir->entries[i];
		if (!(f->flags & IRF_ISR) || !f->vector)
			continue;
		struct ir_vector *v = &ir->vectors[ir->nvectors++];
		v->name = f->vector;
		v->number = p->manifest ? manifest_vector(p->manifest, f->vector) : -1;
		if (!p->manifest && p->host_mf) {   /* a signal (docs/host.md §16) */
			const struct host_signal *sg = host_signal(p->host_mf, f->vector);
			v->number = sg ? sg->num : -1;
		}
		v->fn = f;
	}
	if (ir->nvectors)
		qsort(ir->vectors, ir->nvectors, sizeof *ir->vectors, vector_cmp);
}

int pass_reach(struct ir_program *ir)
{
	struct program *p = ir->p;
	int errors = 0;
	uint32_t cap = 0;
	ir->nentries = 0;
	/* A core block's program (docs/cores.md §2): its block is its entry
	 * point, what the core's entry part calls; in the item form (§1) the
	 * block is the program's async fn main, and the entry part calls the
	 * executor that runs it (below). */
	if (ir->core) {
		struct node *x = ir->core < sizeof p->cores / sizeof *p->cores ? p->cores[ir->core] : NULL;
		struct ir_func *f = x ? entry_of(ir, x, &errors) : NULL;
		if (f) {
			f->flags |= (x->flags & NF_ASYNC) ? IRF_MAIN : IRF_CORE;
			f->core = ir->core;
			add_entry(ir, f, &cap);
		}
	}
	/* A thread program (docs/threads.md §2): its thread fn is its only
	 * root; an async one is its program's async fn main, which the
	 * executor (below) runs. */
	if (ir->thread && ir->thread <= p->nthreads) {
		struct node *x = p->threads[ir->thread - 1];
		struct ir_func *f = entry_of(ir, x, &errors);
		if (f) {
			if (x->flags & NF_ASYNC)
				f->flags |= IRF_MAIN;
			add_entry(ir, f, &cap);
		}
	}
	/* fn main of the root module, or library mode. */
	for (uint32_t i = 0; i < p->nmods && !ir->core && !ir->thread && !p->lib; i++) {
		if (!is_root(p->mods[i]))
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *x = root->list[k];
				struct ir_func *f;
				if (x->kind == N_FN && x->name && !strcmp(x->name, "main") &&
				    (f = entry_of(ir, x, &errors)))
					add_entry(ir, f, &cap);
			}
		}
	}
	/* A mobile app gives its platform a callable step of the full executor. Other
	 * executors run their own loop to completion. */
	if (ir->nentries && (ir->entries[0]->flags & IRF_ASYNC)) {
		int frame = host_is_mobile(p->host_mf) && !ir->thread;
		struct ir_func *run = NULL;
		for (uint32_t i = 0; i < p->nmods && !run; i++) {
			if (strcmp(p->mods[i]->name, p->exec_full ? "exec.full" : "exec.micro") != 0)
				continue;
			const char *name = frame ? "gyr_frame" : "run";
			struct decl *d = symtab_get(&p->mods[i]->items, intern_cstr(&p->names, name));
			if (d && d->kind == DK_FN && d->node && d->node->kind == N_FN &&
			    (run = entry_of(ir, d->node, &errors))) {
				run->flags |= ir->core ? IRF_START | IRF_CORE : IRF_START;
				if (frame)
					run->flags |= IRF_EXPORT | IRF_CCALLBACK;
			}
		}
		if (run)
			add_entry(ir, run, &cap);
		else if (frame && !errors) {
			error_plain("a mobile app requires exec.full.gyr_frame in the standard library");
			errors++;
		}
		/* The priority executors (docs/exec.md §15): exec.full's run_high
		 * and run_mid, each bound to the vector the manifest's EXECUTORS
		 * names for it, as an interrupt handler is. */
		const struct manifest *m = p->manifest;
		for (uint32_t e = 1; run && p->exec_full && m && e <= m->nexecutors; e++) {
			if (!(p->exec_levels >> e & 1))
				continue;
			for (uint32_t i = 0; i < p->nmods; i++) {
				if (strcmp(p->mods[i]->name, "exec.full") != 0)
					continue;
				struct decl *d = symtab_get(&p->mods[i]->items, intern_cstr(&p->names,
							    e == 1 ? "run_high" : "run_mid"));
				struct ir_func *f;
				if (d && d->kind == DK_FN && d->node && d->node->kind == N_FN &&
				    (f = entry_of(ir, d->node, &errors))) {
					f->flags |= IRF_ISR;
					f->vector = m->vectors[m->executors[e - 1].vector];
					f->exec = (uint8_t)e;
					add_entry(ir, f, &cap);
				}
			}
		}
	}
	/* External callers can enter a program through its public C exports. */
	int exports = p->lib || host_keeps_exports(p->host_mf);
	for (uint32_t i = 0; i < p->nmods && !ir->core && exports; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				struct ir_func *f;
				if (fn_is_c_export(x) && (f = entry_of(ir, x, &errors)))
					add_entry(ir, f, &cap);
			}
		}
	ir->library = ir->nentries == 0 || p->lib;
	for (uint32_t i = 0; i < p->nmods && ir->library && !p->lib; i++) {
		if (!is_root(p->mods[i]))
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *x = root->list[k];
				struct ir_func *f;
				if (x->kind == N_FN && x->op != TOK_KW_CORE && (f = entry_of(ir, x, &errors)))
					add_entry(ir, f, &cap);
			}
		}
	}
	/* Interrupt handlers of the root module and threads, everywhere: core
	 * 0's, but the #[isr] fns of a core block's item form, which are that
	 * core's (docs/cores.md §2). */
	for (uint32_t i = 0; i < p->nmods && !ir->thread; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *x = root->list[k];
				struct ir_func *f;
				int isr = attr_of(x, ATTR_ISR) && is_root(p->mods[i]);
				/* a thread fn is the root of its own program (docs/threads.md §2) */
				if (threads_index(p, x))
					continue;
				if (x->kind != N_FN || cores_item_core(x) != ir->core ||
				    (ir->core && !isr) ||
				    (!isr && !attr_of(x, ATTR_THREAD) && !attr_of(x, ATTR_TRAP)) ||
				    !(f = entry_of(ir, x, &errors)))
					continue;
				f->core = ir->core;
				add_entry(ir, f, &cap);
			}
		}

	/* A Cortex-M part's start-up hook, its manifest's fn clock_init()
	 * (docs/manifest.md §16.3): the startup calls it before main
	 * (docs/thumb.md §3). */
	if (!ir->library && !ir->core && p->manifest && manifest_bus_part(p->manifest) &&
	    p->manifest->mod) {
		struct decl *d = symtab_get(&p->manifest->mod->items,
					    intern_cstr(&p->names, "clock_init"));
		struct ir_func *f;
		if (d && d->kind == DK_FN && d->node && d->node->kind == N_FN &&
		    (f = entry_of(ir, d->node, &errors))) {
			f->flags |= IRF_INIT;
			add_entry(ir, f, &cap);
		}
		/* The start method, when there are core blocks (docs/cores.md
		 * §6): the startup calls the manifest's core_launch. */
		d = p->ncores ? symtab_get(&p->manifest->mod->items,
					   intern_cstr(&p->names, "core_launch")) : NULL;
		if (d && d->kind == DK_FN && d->node && d->node->kind == N_FN &&
		    (f = entry_of(ir, d->node, &errors))) {
			f->flags |= IRF_LAUNCH;
			add_entry(ir, f, &cap);
		}
		/* The part's reset, when its manifest has fn system_reset()
		 * (docs/manifest.md §20.4): the trap handler and hal.cpu.restart
		 * call it in place of AIRCR's SYSRESETREQ (docs/thumb.md §7). */
		d = symtab_get(&p->manifest->mod->items, intern_cstr(&p->names, "system_reset"));
		if (d && d->kind == DK_FN && d->node && d->node->kind == N_FN &&
		    (f = entry_of(ir, d->node, &errors))) {
			f->flags |= IRF_RESET;
			add_entry(ir, f, &cap);
		}
	}

	arena a = {0};
	struct walk w;
	walk(ir, WALK_REACH, &a, &w);
	errors += w.errors;
	errors += bind_handlers(ir, WALK_REACH, &a, &w, &cap, errors);
	errors += c_entries(ir, WALK_REACH, &a, &w, &cap, errors);
	errors += vector_clash(ir);
	errors += edge_unarmed(ir);
	/* The trap handler's hook (docs/avr.md §7): one, fn on_trap(t: Trap)
	 * with hal.power's Trap, giving nothing back. */
	const struct ir_func *hook = NULL;
	for (uint32_t i = 0; i < ir->nentries; i++) {
		const struct ir_func *f = ir->entries[i];
		if (!(f->flags & IRF_TRAP))
			continue;
		const struct type *t = f->nparams == 1 && f->byval && f->byval[0] ? f->regs[0].ty->a : NULL;
		if (hook) {
			error_at(f->fn->nsp, "the program has two #[trap] functions, %s and %s", hook->name,
				 f->name);
			errors++;
		} else if (!t || t->kind != TY_STRUCT || !t->decl || strcmp(t->decl->name, "Trap") ||
			   !t->decl->mod || strcmp(t->decl->mod->name, "hal.power") ||
			   (f->ret && f->ret->kind != TY_UNIT) || (f->flags & IRF_ASYNC)) {
			error_at(f->fn->nsp, "a #[trap] function is fn %s(t: Trap), with hal.power's Trap, "
				 "and gives nothing back", f->name);
			errors++;
		}
		hook = f;
	}

	/* gyr build --lib (docs/export.md §2): exports, and what C is handed,
	 * are a library's only entry points; fn main is the C program's */
	for (uint32_t i = 0; p->lib && !ir->core && i < p->nmods; i++) {
		if (!is_root(p->mods[i]))
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++)
				if (root->list[k]->kind == N_FN && root->list[k]->name &&
				    !strcmp(root->list[k]->name, "main") && root->list[k]->op != TOK_KW_CORE) {
					error_at(root->list[k]->nsp, "build --lib: the program has fn main; a "
						 "library's entry points are its exported functions, and the C "
						 "program has the main");
					errors++;
				}
		}
	}
	if (p->lib && !ir->core && !errors) {
		uint32_t nexp = 0;
		for (uint32_t i = 0; i < ir->nentries; i++) {
			const struct ir_func *f = ir->entries[i];
			char d[128];
			nexp += (f->flags & IRF_EXPORT) != 0;
			if (f->flags & (IRF_EXPORT | IRF_CCALLBACK))
				continue;
			entry_desc(f, d, sizeof d);
			error_at(f->fn ? f->fn->nsp : f->sp, "build --lib: '%s' (%s) would need the image's %s, "
				 "and a library has none (docs/toolchain.md)", f->name, d,
				 f->flags & (IRF_ISR | IRF_TRAP) ? "vector table" : "startup");
			errors++;
		}
		if (!nexp && !errors) {
			error_plain("build --lib: the program exports no function: mark what C calls pub "
				    "extern \"C\" fn");
			errors++;
		}
	}
	/* The vectors the kept handlers bind. */
	build_vectors(ir);
	/* hal.cpu.bound(v): whether the program binds vector v, now that it
	 * is known (docs/exec.md §2). */
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				struct ir_insn *in = &f->blocks[b].ins[k];
				if (in->op != IR_INTRINSIC || in->aux != IRI_BOUND || in->n != 1 ||
				    in->a[0].kind != IRO_IMM)
					continue;
				int on = vector_bound(ir, in->a[0].imm);
				in->op = IR_COPY;
				in->aux = 0;
				in->a[0].imm = on;
			}
	}

	if (ir->log) {
		char d[128];
		vlog(ir, "reach: entry points:");
		for (uint32_t i = 0; i < ir->nentries; i++) {
			entry_desc(ir->entries[i], d, sizeof d);
			vlog(ir, "%s %s", i ? "," : "", ir->entries[i]->name);
			if (ir->entries[i]->flags & (IRF_ISR | IRF_TRAP) ||
			    attr_of(ir->entries[i]->fn, ATTR_THREAD))
				vlog(ir, " (%s)", d);
		}
		vlog(ir, "%s\n", ir->nentries ? "" : " none");
		if (ir->library && p->lib)
			vlog(ir, "reach: --lib: the exported functions are the entry points\n");
		else if (ir->library)
			vlog(ir, "reach: library mode: no fn main, so every function of the root "
			     "module is an entry point\n");
		vlog(ir, "reach: kept %u %s", w.kept, plural(w.kept, "function", "functions"));
		if (w.pending)
			vlog(ir, " (%u %s pending)", w.pending, plural(w.pending, "instance", "instances"));
		vlog(ir, " and %u %s\n", w.statics, plural(w.statics, "static", "statics"));
		for (uint32_t i = 0; i < p->naccel; i++)   /* docs/accel.md §2 */
			vlog(ir, "reach: accel: %s is %s (%s)\n", p->accel[i].name,
			     (p->accel[i].hard ? p->accel[i].hard : p->accel[i].soft)->name,
			     p->accel[i].hard ? "hardware" : "software");
		log_unreached(ir);
		for (uint32_t i = 0; i < ir->nvectors; i++)
			vlog(ir, "%s%s -> %s%s", i ? ", " : "reach: vectors: ", ir->vectors[i].name,
			     ir->vectors[i].fn->name, i + 1 == ir->nvectors ? "\n" : "");
	}
	arena_free(&a);
	return errors;
}

/* ---- 4. pass_mono ---------------------------------------------------------- */

/* The width an immediate operand k of in is compared at (§3), or 64. */
static int imm_width(const struct ir_func *f, const struct ir_insn *in, uint32_t k)
{
	const struct type *t = NULL;
	unsigned fl = ir_op_flags(in->op);
	if (fl & IR_CHECK) {
		t = in->op == IR_CHECK_SHIFT ? NULL : in->ty;
		if (in->op == IR_CHECK_LT || in->op == IR_CHECK_LE)
			t = NULL;
	} else if ((fl & IR_CMP) || in->op == IR_OVF_ADD || in->op == IR_OVF_SUB ||
		   in->op == IR_OVF_MUL) {
		for (uint32_t i = 0; i < in->n && !t; i++)
			if (in->a[i].kind == IRO_REG)
				t = reg_ty(f, in->a[i].reg);
	} else if (in->op == IR_CALL && in->callee) {
		uint32_t pi = k + (in->callee->sret ? 1 : 0);
		t = pi < in->callee->nparams ? reg_ty(in->callee, pi) : NULL;
	} else if (in->op == IR_STORE && k == 1 && in->a[0].kind == IRO_REG) {
		const struct type *r = reg_ty(f, in->a[0].reg);
		t = r && r->kind == TY_REF ? r->a : NULL;
	} else if (in->op == IR_RET) {
		t = f->ret;
	} else if (in->op == IR_FIELD_RMW && k == 1) {
		return (int)in->j;
	} else if ((in->op == IR_SHL || in->op == IR_SHR) && k == 1) {
		t = NULL;
	} else if (in->dst != IR_NONE) {
		t = reg_ty(f, in->dst);
	}
	struct ity it = ity_of(t);
	return it.ok ? it.bits : 64;
}

static int strict_eq(const struct type *a, const struct type *b)
{
	return norm(a) == norm(b);
}

static int opnd_ty_eq(const struct ir_func *f, const struct ir_insn *a, const struct ir_func *g,
		      const struct ir_insn *b, uint32_t k)
{
	if (k >= a->n || a->a[k].kind != IRO_REG)
		return 1;
	return strict_eq(reg_ty(f, a->a[k].reg), reg_ty(g, b->a[k].reg));
}

static int str_eq(const char *a, const char *b)
{
	return a == b || (a && b && !strcmp(a, b));
}

struct mono {
	struct ir_func **funcs;   /* by index (f->mark) */
	uint32_t *rep;            /* the function each was merged into, or itself */
	uint32_t *hash;
	int mapped;               /* the part reads flash with RAM's loads (§3) */
};

/* Does memory space a stand for b in the merged code: the same, or flash
 * and ram on a part that reads both with the same loads (§3)? */
static int space_eq(const struct mono *m, int a, int b)
{
	return a == b || (m->mapped && (a == IRS_RAM || a == IRS_FLASH) && (b == IRS_RAM || b == IRS_FLASH));
}

/* How many of f's space-generic parameters are in flash. */
static uint32_t flash_spaces(const struct ir_func *f)
{
	uint32_t n = 0;
	for (uint32_t k = 0; k < f->nspaces; k++)
		n += f->spaces[k] == IRS_FLASH;
	return n;
}

static int rep_eq(const struct mono *m, const struct type *a, const struct type *b)
{
	return m->mapped ? ir_same_rep_mapped(a, b) : ir_same_rep(a, b);
}

static uint32_t rep_of(const struct mono *m, const struct ir_func *f)
{
	uint32_t i = f->mark;
	while (m->rep[i] != i)
		i = m->rep[i];
	return i;
}

static int insn_eq(const struct mono *m, const struct ir_func *f, const struct ir_insn *a,
		   const struct ir_func *g, const struct ir_insn *b)
{
	if (a->op != b->op || !space_eq(m, a->space, b->space) || a->aux != b->aux || a->dst != b->dst ||
	    a->n != b->n || a->k != b->k || a->j != b->j || a->mask != b->mask ||
	    a->keep != b->keep || a->sret != b->sret || a->nsucc != b->nsucc ||
	    a->glob != b->glob || !str_eq(a->name, b->name))
		return 0;
	for (uint32_t i = 0; i < a->nsucc; i++)
		if (a->succ[i] != b->succ[i])
			return 0;
	for (uint32_t i = 0; i < a->n; i++) {
		if (a->a[i].kind != b->a[i].kind)
			return 0;
		if (a->a[i].kind == IRO_REG && a->a[i].reg != b->a[i].reg)
			return 0;
		if (a->a[i].kind == IRO_IMM && a->a[i].imm != b->a[i].imm &&
		    (((uint64_t)a->a[i].imm ^ (uint64_t)b->a[i].imm) & width_mask(imm_width(f, a, i))))
			return 0;
	}
	if ((a->callee == NULL) != (b->callee == NULL) ||
	    (a->callee && rep_of(m, a->callee) != rep_of(m, b->callee)))
		return 0;
	if (a->ty || b->ty) {
		if (ir_op_flags(a->op) & IR_CHECK) {
			if (!strict_eq(a->ty, b->ty))
				return 0;
		} else if (!rep_eq(m, a->ty, b->ty)) {
			return 0;
		}
	}
	/* Where the meaning depends on signedness or type, the type itself. */
	switch (a->op) {
	case IR_LT: case IR_LE: case IR_GT: case IR_GE:
	case IR_OVF_ADD: case IR_OVF_SUB: case IR_OVF_MUL:
		return opnd_ty_eq(f, a, g, b, 0) && opnd_ty_eq(f, a, g, b, 1);
	case IR_SHR: case IR_DIV: case IR_REM:
		return strict_eq(reg_ty(f, a->dst), reg_ty(g, b->dst));
	case IR_CAST: case IR_INTRINSIC:
		return (a->dst == IR_NONE || strict_eq(reg_ty(f, a->dst), reg_ty(g, b->dst))) &&
		       opnd_ty_eq(f, a, g, b, 0);
	default:
		return 1;
	}
}

static int same_type_or_rep(const struct mono *m, const struct type *a, const struct type *b)
{
	return a == b || rep_eq(m, a, b);
}

/* Would f and g be the same machine code (§3)? */
static int func_eq(const struct mono *m, const struct ir_func *f, const struct ir_func *g)
{
	if (f->decl != g->decl || f->nparams != g->nparams || f->sret != g->sret ||
	    f->nregs != g->nregs || f->nslots != g->nslots || f->nblocks != g->nblocks ||
	    ((f->flags ^ g->flags) & ~(uint32_t)IRF_FLASHREF) || f->pool != g->pool ||
	    f->feats != g->feats ||   /* #[dispatch] bodies stay apart (docs/simd.md §8) */
	    !str_eq(f->vector, g->vector) || !same_type_or_rep(m, f->ret, g->ret))
		return 0;
	for (uint32_t i = 0; i < f->nparams; i++)
		if ((f->byval ? f->byval[i] : 0) != (g->byval ? g->byval[i] : 0))
			return 0;
	for (uint32_t i = 0; i < f->nregs; i++)
		if (!same_type_or_rep(m, f->regs[i].ty, g->regs[i].ty))
			return 0;
	for (uint32_t i = 0; i < f->nslots; i++)
		if (!same_type_or_rep(m, f->slots[i].ty, g->slots[i].ty))
			return 0;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		if (f->blocks[b].n != g->blocks[b].n)
			return 0;
		for (uint32_t k = 0; k < f->blocks[b].n; k++)
			if (!insn_eq(m, f, &f->blocks[b].ins[k], g, &g->blocks[b].ins[k]))
				return 0;
	}
	return 1;
}

static uint32_t mix(uint32_t h, uint32_t v)
{
	return (h ^ v) * 16777619u;
}

/* A hash over what func_eq compares exactly (not immediates, types or
 * callees, which it compares loosely). */
static uint32_t func_hash(const struct ir_func *f)
{
	uint32_t h = 2166136261u;
	h = mix(h, (uint32_t)(uintptr_t)f->decl);
	h = mix(h, f->nregs);
	h = mix(h, f->nblocks);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t k = 0; k < f->blocks[b].n; k++) {
			const struct ir_insn *in = &f->blocks[b].ins[k];
			h = mix(h, in->op);
			h = mix(h, in->dst);
			h = mix(h, in->n);
			h = mix(h, in->k);
			for (uint32_t i = 0; i < in->n; i++)
				h = mix(h, in->a[i].kind == IRO_REG ? in->a[i].reg : 0xffffffu);
			for (uint32_t i = 0; i < in->nsucc; i++)
				h = mix(h, in->succ[i]);
		}
	return h;
}

static uint32_t insn_count(const struct ir_func *f)
{
	uint32_t n = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		n += f->blocks[b].n;
	return n;
}

int pass_mono(struct ir_program *ir)
{
	arena a = {0};
	struct walk w;
	walk(ir, WALK_MONO, &a, &w);
	if (w.errors) {
		arena_free(&a);
		return w.errors;
	}
	if (ir->log && w.nlowered) {
		uint32_t shown = 0;
		for (uint32_t i = 0; i < w.nlowered; i++)
			if (is_instance(w.lowered[i]))
				vlog(ir, "%s%s", shown++ ? ", " : "mono: instantiated ", w.lowered[i]->name);
		if (shown)
			vlog(ir, "\n");
	}
	/* A library's handler that only an instance's callees use (a generic
	 * driver's wait): bound here, as pass_reach binds the others. */
	uint32_t ne = ir->nentries, cap = ir->nentries;
	int errors = bind_handlers(ir, WALK_MONO, &a, &w, &cap, 0);
	if (!errors && ir->nentries != ne) {
		errors = vector_clash(ir);
		build_vectors(ir);
		for (uint32_t i = ne; i < ir->nentries; i++)
			vlog(ir, "mono: bound %s, which only an instance's callees use\n", ir->entries[i]->name);
	}
	/* The callbacks the C objects call by name, when only an instance
	 * calls the extern function that pulls those objects in (a driver's
	 * start reached through a function over flash and RAM slices,
	 * docs/cabi.md §6): rooted here, as pass_reach roots the others. */
	ne = ir->nentries;
	if (!errors)
		errors = c_entries(ir, WALK_MONO, &a, &w, &cap, 0);
	for (uint32_t i = ne; !errors && i < ir->nentries; i++)
		vlog(ir, "mono: rooted %s, which C calls once an instance's extern calls link it\n",
		     ir->entries[i]->name);
	if (errors) {
		arena_free(&a);
		return errors;
	}

	/* Merging (§3). */
	uint32_t n = ir->nfuncs;
	struct mono m;
	m.funcs = ir->funcs;
	m.mapped = ir->p && manifest_bus_part(ir->p->manifest);
	m.rep = arena_alloc(&a, (n ? n : 1) * sizeof *m.rep);
	m.hash = arena_alloc(&a, (n ? n : 1) * sizeof *m.hash);
	for (uint32_t i = 0; i < n; i++)
		ir->funcs[i]->mark = i;
	/* What merges (§3): instances; on a part that reads flash with RAM's
	 * loads also a function's all-ram instance (with flash and ram the
	 * same, the instances for flash arguments are its code) and async
	 * instances, other than tasks (a spawned function's slots are its
	 * own). */
	uint8_t *spawned = arena_alloc(&a, n ? n : 1);
	for (uint32_t i = 0; i < n; i++)
		for (uint32_t b = 0; b < ir->funcs[i]->nblocks; b++)
			for (uint32_t k = 0; k < ir->funcs[i]->blocks[b].n; k++) {
				const struct ir_insn *in = &ir->funcs[i]->blocks[b].ins[k];
				if (in->op == IR_SPAWN && in->callee && in->callee->mark < n &&
				    ir->funcs[in->callee->mark] == in->callee)
					spawned[in->callee->mark] = 1;
			}
	uint8_t *can = arena_alloc(&a, n ? n : 1);
	for (uint32_t i = 0; i < n; i++) {
		const struct ir_func *f = ir->funcs[i];
		can[i] = (is_instance(f) || (m.mapped && f->nspaces)) && (f->flags & IRF_LOWERED) &&
			 (!(f->flags & IRF_ASYNC) || (m.mapped && !spawned[i] && !f->pool));
		m.rep[i] = i;
		m.hash[i] = can[i] ? func_hash(ir->funcs[i]) : 0;
	}
	int changed = 1;
	uint32_t merges = 0;
	while (changed) {
		changed = 0;
		for (uint32_t i = 0; i < n; i++) {
			struct ir_func *f = ir->funcs[i];
			if (m.rep[i] != i || !can[i])
				continue;
			for (uint32_t j = 0; j < i; j++) {
				struct ir_func *g = ir->funcs[j];
				if (m.rep[j] != j || m.hash[j] != m.hash[i] || g->decl != f->decl || !can[j] ||
				    !func_eq(&m, g, f))
					continue;
				/* the all-ram instance survives where there is one */
				if (flash_spaces(g) > flash_spaces(f)) {
					m.rep[j] = i;
					vlog(ir, "mono: merged %s into %s\n", g->name, f->name);
				} else {
					m.rep[i] = j;
					vlog(ir, "mono: merged %s into %s\n", f->name, g->name);
				}
				merges++;
				changed = 1;
				break;
			}
		}
	}
	if (merges) {
		/* The survivors list what they absorbed; callers go to them. */
		for (uint32_t i = 0; i < n; i++) {
			uint32_t r = rep_of(&m, ir->funcs[i]);
			if (r == i)
				continue;
			struct ir_func *s = ir->funcs[r];
			/* it absorbed an instance given flash: it reads flash (§3) */
			for (uint32_t k = 0; k < ir->funcs[i]->nspaces; k++)
				if (ir->funcs[i]->spaces[k] == IRS_FLASH)
					s->flags |= IRF_FLASHREF;
			s->flags |= ir->funcs[i]->flags & IRF_FLASHREF;
			const char **l = arena_alloc(&ir->a, (s->nmerged + 1) * sizeof *l);
			if (s->nmerged)
				memcpy(l, s->merged, s->nmerged * sizeof *l);
			l[s->nmerged++] = ir->funcs[i]->name;
			s->merged = l;
		}
		for (uint32_t i = 0; i < n; i++) {
			struct ir_func *f = ir->funcs[i];
			for (uint32_t b = 0; b < f->nblocks; b++)
				for (uint32_t k = 0; k < f->blocks[b].n; k++) {
					struct ir_insn *in = &f->blocks[b].ins[k];
					if (has_callee(in))
						in->callee = ir->funcs[rep_of(&m, in->callee)];
				}
		}
		uint32_t kept = 0;
		for (uint32_t i = 0; i < n; i++)
			if (m.rep[i] == i)
				ir->funcs[kept++] = ir->funcs[i];
		ir->nfuncs = kept;
	}

	uint32_t ninst = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		ninst += is_instance(ir->funcs[i]);
	vlog(ir, "mono: %u %s kept, %u merged\n", ninst, plural(ninst, "instance", "instances"), merges);

	/* Sizes: the IR estimate until the backend counts bytes and checks
	 * the budget (docs/passes.md §3, docs/avr.md §11). */
	uint32_t shown = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		f->size = insn_count(f);
		if (is_instance(f))
			vlog(ir, "%s%s %u", shown++ ? ", " : "mono: sizes (IR instructions): ", f->name,
			     f->size);
	}
	if (shown)
		vlog(ir, "\n");
	arena_free(&a);
	return 0;
}

/* ---- intervals (§5), shared by pass_mconst and pass_checks ----------------- */

struct iv {
	uint8_t ok;            /* a tracked value: lo..=hi holds it */
	int64_t lo, hi;
	uint32_t lenof;        /* equals the length of the slice in this register */
	uint32_t ltlen;        /* is below the length of the slice in this register */
	uint32_t lelen;        /* is at most the length of the slice in this register (a
				* host: a count down from a length, round 4) */
};

/* The slice whose length v is at most (equal to, below, or at most), or
 * IR_NONE. */
static uint32_t iv_atmost(const struct iv *v)
{
	return v->lenof != IR_NONE ? v->lenof : v->ltlen != IR_NONE ? v->ltlen : v->lelen;
}

/* The types the range analysis tracks: integers and unit quantities of
 * any width. Bounds are int64: an interval of a 64-bit register whose
 * bound reaches IV_BIG (2^62) is normalised to its type's end, which then
 * means "unbounded" on that side (an unsigned 64-bit value may be above
 * INT64_MAX, the end ity_max gives it), and no rule derives a bound from
 * an unbounded side (§5). */
#define IV_BIG (INT64_C(1) << 62)

static struct ity tracked_ity(const struct type *t)
{
	struct ity it = ity_of(t);
	if (!it.ok || norm(t)->kind == TY_BOOL)
		it.ok = 0;
	return it;
}

static struct iv iv_none(void)
{
	struct iv v = {0, 0, 0, IR_NONE, IR_NONE, IR_NONE};
	return v;
}

static struct iv iv_range(int64_t lo, int64_t hi)
{
	struct iv v = {1, lo, hi, IR_NONE, IR_NONE, IR_NONE};
	return v;
}

static struct iv iv_full(struct ity it)
{
	return iv_range(ity_min(it), ity_max(it));
}

static int64_t min64(int64_t a, int64_t b)
{
	return a < b ? a : b;
}

static int64_t max64(int64_t a, int64_t b)
{
	return a > b ? a : b;
}

static int mul_ok(int64_t a, int64_t b, int64_t *r)
{
	if (a == 0 || b == 0) {
		*r = 0;
		return 1;
	}
	if (a == INT64_MIN || b == INT64_MIN)
		return 0;
	int64_t aa = a < 0 ? -a : a, bb = b < 0 ? -b : b;
	if (aa > INT64_MAX / bb)
		return 0;
	*r = a * b;
	return 1;
}

/* The exact interval of x op y for add, sub, mul; 0 if it may not be
 * computed in int64. */
static int exact(int op, const struct iv *x, const struct iv *y, int64_t *lo, int64_t *hi)
{
	if (!x->ok || !y->ok)
		return 0;
	/* a sum or difference of bounds below 2^61 stays below IV_BIG; a
	 * product's bounds are checked by mul_ok */
	int64_t lim = op == IR_MUL ? INT64_C(1) << 40 : INT64_C(1) << 61;
	if (x->lo < -lim || x->hi > lim || y->lo < -lim || y->hi > lim)
		return 0;
	if (op == IR_ADD) {
		*lo = x->lo + y->lo;
		*hi = x->hi + y->hi;
		return 1;
	}
	if (op == IR_SUB) {
		*lo = x->lo - y->hi;
		*hi = x->hi - y->lo;
		return 1;
	}
	int64_t p[4];
	if (!mul_ok(x->lo, y->lo, &p[0]) || !mul_ok(x->lo, y->hi, &p[1]) ||
	    !mul_ok(x->hi, y->lo, &p[2]) || !mul_ok(x->hi, y->hi, &p[3]))
		return 0;
	*lo = min64(min64(p[0], p[1]), min64(p[2], p[3]));
	*hi = max64(max64(p[0], p[1]), max64(p[2], p[3]));
	return 1;
}

static int check_arith(int op)
{
	return op == IR_CHECK_ADD ? IR_ADD : op == IR_CHECK_SUB ? IR_SUB : IR_MUL;
}

/* Can the check in never fail, given its operands' intervals (§5)? */
static int proven(const struct ir_insn *in, const struct iv *x, const struct iv *y)
{
	struct ity t = ity_of(in->ty);
	int64_t lo = 0, hi = 0;
	switch (in->op) {
	case IR_CHECK_LT:
		if (x->ok && y->ok && x->lo >= 0 && x->hi < y->lo)
			return 1;
		return x->ltlen != IR_NONE && x->ltlen == y->lenof;
	case IR_CHECK_LE:
		if (x->ok && y->ok && x->hi <= y->lo)
			return 1;
		return (x->lenof != IR_NONE && x->lenof == y->lenof) ||
		       (y->lenof != IR_NONE && (x->ltlen == y->lenof || x->lelen == y->lenof));
	case IR_CHECK_ADD: case IR_CHECK_SUB: case IR_CHECK_MUL:
		if (!t.ok || !exact(check_arith(in->op), x, y, &lo, &hi))
			return 0;
		return lo >= ity_min(t) && hi <= ity_max(t);
	case IR_CHECK_DIV:
		if (!t.ok || !y->ok || !(y->lo > 0 || y->hi < 0))
			return 0;
		return !t.sgn || (x->ok && x->lo > ity_min(t)) || y->lo > -1 || y->hi < -1;
	case IR_CHECK_NEG:
		return t.ok && x->ok && x->lo > ity_min(t);
	case IR_CHECK_SHIFT:
		return t.ok && x->ok && x->lo >= 0 && x->hi < t.bits;
	default:
		return 0;
	}
}

/* Is the check, whose operands are all immediates, sure to pass? */
static int const_check_passes(const struct ir_insn *in)
{
	struct ity t = ity_of(in->ty);
	if (t.ok && t.bits == 64 && !t.sgn && in->n == 2 && in->a[0].kind == IRO_IMM &&
	    in->a[1].kind == IRO_IMM) {   /* u64, beyond the intervals' reach */
		uint64_t a = (uint64_t)in->a[0].imm, b = (uint64_t)in->a[1].imm;
		if (in->op == IR_CHECK_ADD)
			return a + b >= a;
		if (in->op == IR_CHECK_SUB)
			return a >= b;
		if (in->op == IR_CHECK_MUL)
			return !a || (a * b) / a == b;
		if (in->op == IR_CHECK_DIV)
			return b != 0;
	}
	struct iv v[2];
	for (uint32_t k = 0; k < 2; k++) {
		v[k] = iv_none();
		if (k < in->n) {
			if (in->a[k].kind != IRO_IMM)
				return 0;
			v[k] = iv_range(in->a[k].imm, in->a[k].imm);
		}
	}
	return proven(in, &v[0], &v[1]);
}

/* ---- 5. pass_mconst --------------------------------------------------------- */

enum { L_TOP, L_CONST, L_ADDR, L_BOT };

/* A register's value: unknown yet, one constant, the address of a part
 * of a constant (the cval it points at), or varying. */
struct lv {
	uint8_t k;
	int64_t c;
	const struct cval *cv;
};

static const struct lv LTOP = {L_TOP, 0, NULL};
static const struct lv LBOT = {L_BOT, 0, NULL};

static struct lv lconst(int64_t c)
{
	struct lv v = {L_CONST, c, NULL};
	return v;
}

static struct lv laddr(const struct cval *cv)
{
	struct lv v = {L_ADDR, 0, cv};
	return cv ? v : LBOT;
}

static int lv_eq(struct lv a, struct lv b)
{
	return a.k == b.k && (a.k != L_CONST || a.c == b.c) && (a.k != L_ADDR || a.cv == b.cv);
}

static struct lv meet(struct lv a, struct lv b)
{
	if (a.k == L_TOP)
		return b;
	if (b.k == L_TOP || lv_eq(a, b))
		return a;
	return LBOT;
}

/* A value as a constant of type t (its canonical immediate). */
static struct lv as_type(struct lv v, const struct type *t)
{
	struct ity it = ity_of(t);
	if (v.k == L_CONST && it.ok)
		v.c = canon(it, (uint64_t)v.c);
	return v;
}

struct mcf {
	struct lv *val;        /* per register */
	uint8_t *exec;         /* per block: executable */
	struct lv *param;      /* per parameter: what the executable call sites pass */
	struct lv ret;         /* what the executable rets return */
	uint8_t executed;      /* an entry point, or called from executable code */
	uint64_t ro;           /* byval parameters (bit k) only read through */
};

struct mc {
	struct ir_program *ir;
	struct mcf *fs;        /* by f->mark */
	int changed;           /* a parameter, result or executed function moved */
	/* The worklist (docs/cache.md §8): a function whose parameters, callee
	 * results or executed flag moved is analysed again, alone; a sweep of
	 * every function per move was quadratic in a deep call chain. */
	uint32_t *q, qhead, qn, n;
	uint8_t *inq;
	uint32_t *callers, *ncallers_at;   /* callers of mark i: callers[ncallers_at[i] ..
					     * ncallers_at[i + 1]) */
	uint32_t loads, ops, branches, params, results, checks, rmw;
};

static struct lv opv(const struct mc *m, const struct ir_func *f, const struct ir_opnd *o,
		     const struct type *as)
{
	if (o->kind == IRO_IMM)
		return as_type(lconst(o->imm), as);
	return m->fs[f->mark].val[o->reg];
}

static const struct type *opnd_type(const struct ir_func *f, const struct ir_insn *in)
{
	for (uint32_t i = 0; i < in->n; i++)
		if (in->a[i].kind == IRO_REG)
			return reg_ty(f, in->a[i].reg);
	return NULL;
}

static int fold_bin(int op, struct ity it, int64_t a, int64_t b, int64_t *r)
{
	uint64_t ua = (uint64_t)a, ub = (uint64_t)b, m = width_mask(it.bits);
	switch (op) {
	case IR_ADD: *r = canon(it, ua + ub); return 1;
	case IR_SUB: *r = canon(it, ua - ub); return 1;
	case IR_MUL: *r = canon(it, ua * ub); return 1;
	case IR_AND: *r = canon(it, ua & ub); return 1;
	case IR_OR: *r = canon(it, ua | ub); return 1;
	case IR_XOR: *r = canon(it, ua ^ ub); return 1;
	case IR_DIV: case IR_REM:
		if (b == 0)
			return 0;
		if (it.sgn) {
			if (a == ity_min(it) && b == -1)
				return 0;
			*r = canon(it, (uint64_t)(op == IR_DIV ? a / b : a % b));
		} else {
			*r = canon(it, op == IR_DIV ? (ua & m) / (ub & m) : (ua & m) % (ub & m));
		}
		return 1;
	default:
		return 0;
	}
}

static int cmp_fold(int op, struct ity it, int64_t a, int64_t b)
{
	int lt, eq = a == b;
	if (it.ok && !it.sgn)
		lt = ((uint64_t)a & width_mask(it.bits)) < ((uint64_t)b & width_mask(it.bits));
	else
		lt = a < b;
	switch (op) {
	case IR_EQ: return eq;
	case IR_NE: return !eq;
	case IR_LT: return lt;
	case IR_LE: return lt || eq;
	case IR_GT: return !lt && !eq;
	default: return !lt;
	}
}

/* Is the static's value fixed for the whole run (§4)? */
static int constant_static(const struct ir_static *s)
{
	return s && !s->var && !s->shared && s->init &&
	       (s->space == IRS_FLASH || s->space == IRS_RAM) &&
	       !(s->ty->kind == TY_OPAQUE && s->ty->n);
}

/* The value the instruction gives, from its operands' values. */
static struct lv eval(const struct mc *m, const struct ir_func *f, const struct ir_insn *in)
{
	const struct type *dt = in->dst != IR_NONE ? reg_ty(f, in->dst) : NULL;
	struct ity it = ity_of(dt);
	unsigned fl = ir_op_flags(in->op);
	struct lv x = in->n > 0 ? opv(m, f, &in->a[0], dt) : LBOT;
	struct lv y = in->n > 1 ? opv(m, f, &in->a[1], dt) : LBOT;
	int64_t r = 0;
	if (fl & IR_BIN) {
		if (!it.ok || x.k == L_BOT || y.k == L_BOT)
			return LBOT;
		if (x.k == L_TOP || y.k == L_TOP)
			return LTOP;
		if (x.k != L_CONST || y.k != L_CONST)
			return LBOT;
		return fold_bin(in->op, it, x.c, y.c, &r) ? lconst(r) : LBOT;
	}
	if (fl & IR_CMP) {
		const struct type *ot = opnd_type(f, in);
		struct ity oi = ity_of(ot);
		x = opv(m, f, &in->a[0], ot);
		y = opv(m, f, &in->a[1], ot);
		if ((ot && !oi.ok) || x.k == L_BOT || y.k == L_BOT)
			return LBOT;
		if (x.k == L_TOP || y.k == L_TOP)
			return LTOP;
		if (x.k != L_CONST || y.k != L_CONST)
			return LBOT;
		return lconst(cmp_fold(in->op, oi, x.c, y.c));
	}
	switch (in->op) {
	case IR_COPY:
		return x;
	case IR_SHL: case IR_SHR: {
		const struct type *at = in->a[1].kind == IRO_REG ? reg_ty(f, in->a[1].reg) : NULL;
		y = opv(m, f, &in->a[1], at);
		if (!it.ok || x.k == L_BOT || y.k == L_BOT)
			return LBOT;
		if (x.k == L_TOP || y.k == L_TOP)
			return LTOP;
		if (x.k != L_CONST || y.k != L_CONST || y.c < 0 || y.c >= it.bits)
			return LBOT;
		uint64_t ua = (uint64_t)x.c;
		if (in->op == IR_SHL)
			return lconst(canon(it, ua << y.c));
		if (it.sgn && x.c < 0)
			return lconst(canon(it, ~(~ua >> y.c)));
		return lconst(canon(it, (ua & width_mask(it.bits)) >> y.c));
	}
	case IR_NEG: case IR_NOT:
		if (!it.ok || x.k != L_CONST)
			return x.k == L_TOP ? LTOP : LBOT;
		return lconst(canon(it, in->op == IR_NEG ? 0 - (uint64_t)x.c : ~(uint64_t)x.c));
	case IR_CAST: {
		const struct type *st = in->a[0].kind == IRO_REG ? reg_ty(f, in->a[0].reg) : NULL;
		x = opv(m, f, &in->a[0], st);
		if (!it.ok || (st && !ity_of(st).ok) || x.k != L_CONST)
			return x.k == L_TOP ? LTOP : LBOT;
		return lconst(canon(it, (uint64_t)x.c));
	}
	case IR_OVF_ADD: case IR_OVF_SUB: case IR_OVF_MUL: {
		const struct type *ot = opnd_type(f, in);
		struct ity oi = ity_of(ot);
		x = opv(m, f, &in->a[0], ot);
		y = opv(m, f, &in->a[1], ot);
		if (!oi.ok || oi.bits > 32 || x.k == L_BOT || y.k == L_BOT)
			return LBOT;
		if (x.k == L_TOP || y.k == L_TOP)
			return LTOP;
		struct iv a = iv_range(x.c, x.c), b = iv_range(y.c, y.c);
		int64_t lo = 0, hi = 0;
		int op = in->op == IR_OVF_ADD ? IR_ADD : in->op == IR_OVF_SUB ? IR_SUB : IR_MUL;
		if (!exact(op, &a, &b, &lo, &hi))
			return LBOT;
		return lconst(lo < ity_min(oi) || lo > ity_max(oi));
	}
	case IR_GLOBAL:
		return constant_static(in->glob) ? laddr(in->glob->init) : LBOT;
	case IR_FIELD:
		if (x.k != L_ADDR)
			return x.k == L_TOP ? LTOP : LBOT;
		if ((x.cv->kind == CV_STRUCT || x.cv->kind == CV_TUPLE) && in->k < x.cv->u.agg.n)
			return laddr(&x.cv->u.agg.e[in->k]);
		return LBOT;
	case IR_PAYLOAD:
		if (x.k != L_ADDR)
			return x.k == L_TOP ? LTOP : LBOT;
		if ((x.cv->kind == CV_OPTION || x.cv->kind == CV_RESULT || x.cv->kind == CV_ENUM) &&
		    x.cv->tag == in->k && in->j < x.cv->u.agg.n)
			return laddr(&x.cv->u.agg.e[in->j]);
		return LBOT;
	case IR_ELEM:
		y = opv(m, f, &in->a[1], NULL);
		if (x.k == L_TOP || y.k == L_TOP)
			return x.k == L_BOT || y.k == L_BOT ? LBOT : LTOP;
		if (x.k == L_ADDR && y.k == L_CONST && x.cv->kind == CV_ARRAY && y.c >= 0 &&
		    (uint64_t)y.c < x.cv->u.agg.n)
			return laddr(&x.cv->u.agg.e[y.c]);
		return LBOT;
	case IR_LOAD:
		if (in->space == IRS_IO || x.k != L_ADDR)
			return x.k == L_TOP && in->space != IRS_IO ? LTOP : LBOT;
		if (it.ok && (x.cv->kind == CV_INT || x.cv->kind == CV_QTY || x.cv->kind == CV_BOOL))
			return lconst(canon(it, (uint64_t)x.cv->u.i));
		return LBOT;
	case IR_GET_TAG: {
		if (in->space == IRS_IO || x.k != L_ADDR)
			return x.k == L_TOP && in->space != IRS_IO ? LTOP : LBOT;
		const struct type *pt = reg_ty(f, in->a[0].reg)->a;
		if (!it.ok)
			return LBOT;
		if (x.cv->kind == CV_OPTION || x.cv->kind == CV_RESULT)
			return lconst(canon(it, x.cv->tag));
		if (x.cv->kind == CV_ENUM && pt && pt->kind == TY_ENUM &&
		    type_layout((struct type *)pt) == 0) {
			struct type *ft[256];
			uint32_t offs[256], tsz, poff;
			int64_t tag;
			type_variant((struct type *)pt, x.cv->tag, &tag, &tsz, &poff, ft, offs, 256);
			return lconst(canon(it, (uint64_t)tag));
		}
		return LBOT;
	}
	case IR_LEN:
		if (x.k == L_ADDR && x.cv->kind == CV_ARRAY)
			return lconst(x.cv->u.agg.n);
		return x.k == L_TOP ? LTOP : LBOT;
	case IR_CALL:
		if (!in->callee || in->dst == IR_NONE)
			return LBOT;
		return as_type(m->fs[in->callee->mark].ret, dt);
	case IR_INTRINSIC: {
		/* hal.cpu.bound(v) of a constant vector is a constant, so the branch
		 * on it folds in this same round (docs/exec.md §2): under opt =
		 * "debug" no later round comes, and a call it guards (exec_clock's
		 * interrupt enable) would stay in the image. */
		if (in->aux == IRI_BOUND && in->n == 1 && it.ok) {
			const struct type *bt = in->a[0].kind == IRO_REG ? reg_ty(f, in->a[0].reg) : NULL;
			struct lv v = opv(m, f, &in->a[0], bt);
			if (v.k == L_TOP)
				return LTOP;
			if (v.k != L_CONST)
				return LBOT;
			return lconst(vector_bound(m->ir, (int64_t)v.c));
		}
		/* A unit of a constant (`(n / 2).ns()`) is a constant. */
		if (in->aux != IRI_UNIT || in->n != 1 || !it.ok)
			return LBOT;
		const struct type *st = in->a[0].kind == IRO_REG ? reg_ty(f, in->a[0].reg) : NULL;
		x = opv(m, f, &in->a[0], st);
		if (x.k == L_TOP)
			return LTOP;
		if (x.k != L_CONST || (st && !ity_of(st).ok))
			return LBOT;
		return lconst(canon(it, (uint64_t)x.c * (uint64_t)ir_unit_scale(in->name)));
	}
	default:
		return LBOT;
	}
}

/* The byval argument k of the call at f's block b, instruction i: the
 * address of a constant when the slot it names was just filled by a
 * memcpy from one, with nothing that writes memory in between (§4). */
static struct lv byval_arg(const struct mc *m, const struct ir_func *f, uint32_t b, uint32_t i,
			   uint32_t k)
{
	const struct ir_block *bb = &f->blocks[b];
	const struct ir_opnd *o = &bb->ins[i].a[k];
	if (o->kind != IRO_REG)
		return LBOT;
	for (uint32_t j = i; j-- > 0;) {
		const struct ir_insn *in = &bb->ins[j];
		if (in->op == IR_MEMCPY) {
			if (in->a[0].kind == IRO_REG && in->a[0].reg == o->reg &&
			    in->a[1].kind == IRO_REG) {
				struct lv s = m->fs[f->mark].val[in->a[1].reg];
				return s.k == L_ADDR || s.k == L_TOP ? s : LBOT;
			}
			return LBOT;
		}
		if (in->dst == o->reg || (!pure(in) && !(ir_op_flags(in->op) & IR_CHECK)))
			return LBOT;
	}
	return LBOT;
}

/* Which byval parameters f only reads through (§4): no address derived
 * from one is stored to, copied into, stored, passed on or returned. */
static uint64_t readonly_byval(arena *a, const struct ir_func *f)
{
	uint64_t all = 0;
	uint64_t *der = arena_alloc(a, (f->nregs ? f->nregs : 1) * sizeof *der);
	for (uint32_t p = 0; p < f->nparams && p < 64; p++)
		if (f->byval && f->byval[p] && !(f->sret && p == 0)) {
			der[p] |= UINT64_C(1) << p;
			all |= UINT64_C(1) << p;
		}
	if (!all)
		return 0;
	int changed = 1;
	while (changed) {
		changed = 0;
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t k = 0; k < f->blocks[b].n; k++) {
				const struct ir_insn *in = &f->blocks[b].ins[k];
				if (in->dst == IR_NONE || !in->n || in->a[0].kind != IRO_REG)
					continue;
				if (in->op != IR_COPY && in->op != IR_FIELD && in->op != IR_ELEM &&
				    in->op != IR_PAYLOAD && in->op != IR_MKSLICE)
					continue;
				uint64_t d = der[in->dst] | der[in->a[0].reg];
				if (d != der[in->dst]) {
					der[in->dst] = d;
					changed = 1;
				}
			}
	}
	uint64_t bad = 0;
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t k = 0; k < f->blocks[b].n; k++) {
			const struct ir_insn *in = &f->blocks[b].ins[k];
			for (uint32_t i = 0; i < in->n; i++) {
				if (in->a[i].kind != IRO_REG || !der[in->a[i].reg])
					continue;
				int reads = (i == 0 && (in->op == IR_COPY || in->op == IR_FIELD ||
							in->op == IR_ELEM || in->op == IR_PAYLOAD ||
							in->op == IR_MKSLICE || in->op == IR_LOAD ||
							in->op == IR_GET_TAG || in->op == IR_LEN)) ||
					    (i == 1 && in->op == IR_MEMCPY);
				if (!reads)
					bad |= der[in->a[i].reg];
			}
			if (in->sret != IR_NONE)
				bad |= der[in->sret];
		}
	return all & ~bad;
}

static void mc_push(struct mc *m, uint32_t i)
{
	if (m->inq[i])
		return;
	m->inq[i] = 1;
	m->q[(m->qhead + m->qn++) % m->n] = i;
}

/* What an executable call site passes to g's parameters. */
static void pass_args(struct mc *m, const struct ir_func *f, uint32_t b, uint32_t i)
{
	const struct ir_insn *in = &f->blocks[b].ins[i];
	struct ir_func *g = in->callee;
	struct mcf *G = &m->fs[g->mark];
	if (!G->executed) {
		G->executed = 1;
		m->changed = 1;
		mc_push(m, g->mark);
	}
	uint32_t base = g->sret ? 1 : 0;
	for (uint32_t k = 0; k < in->n && base + k < g->nparams; k++) {
		uint32_t pi = base + k;
		struct lv v;
		if (g->byval && g->byval[pi])
			v = pi < 64 && (G->ro >> pi & 1) ? byval_arg(m, f, b, i, k) : LBOT;
		else
			v = as_type(opv(m, f, &in->a[k], reg_ty(g, pi)), reg_ty(g, pi));
		struct lv nv = meet(G->param[pi], v);
		if (!lv_eq(nv, G->param[pi])) {
			G->param[pi] = nv;
			m->changed = 1;
			mc_push(m, g->mark);
		}
	}
}

static int mark_exec(struct mcf *F, uint32_t s)
{
	if (F->exec[s])
		return 0;
	F->exec[s] = 1;
	return 1;
}

/* f's values and executable blocks, to a fixpoint for the current
 * parameters and callee results. */
static void analyze(struct mc *m, struct ir_func *f)
{
	struct mcf *F = &m->fs[f->mark];
	for (uint32_t p = 0; p < f->nparams; p++)
		F->val[p] = meet(F->val[p], F->param[p]);
	F->exec[0] = 1;
	int changed = 1;
	while (changed) {
		changed = 0;
		for (uint32_t b = 0; b < f->nblocks; b++) {
			if (!F->exec[b])
				continue;
			const struct ir_block *bb = &f->blocks[b];
			for (uint32_t i = 0; i < bb->n; i++) {
				const struct ir_insn *in = &bb->ins[i];
				if (in->dst != IR_NONE && in->dst < f->nregs) {
					struct lv nv = meet(F->val[in->dst], eval(m, f, in));
					if (!lv_eq(nv, F->val[in->dst])) {
						F->val[in->dst] = nv;
						changed = 1;
					}
				}
				if (has_callee(in))
					pass_args(m, f, b, i);
				if (in->op == IR_RET && in->n == 1) {
					struct lv nv = meet(F->ret, opv(m, f, &in->a[0], f->ret));
					if (!lv_eq(nv, F->ret)) {
						F->ret = nv;
						m->changed = 1;
						for (uint32_t c = m->ncallers_at[f->mark];
						     c < m->ncallers_at[f->mark + 1]; c++)
							mc_push(m, m->callers[c]);
					}
				}
			}
			const struct ir_insn *t = &bb->ins[bb->n - 1];
			if (t->op == IR_CBR) {
				struct lv c = opv(m, f, &t->a[0], NULL);
				if (c.k == L_CONST)
					changed |= mark_exec(F, t->succ[c.c ? 0 : 1]);
				else if (c.k != L_TOP)
					for (uint32_t k = 0; k < t->nsucc; k++)
						changed |= mark_exec(F, t->succ[k]);
			} else {
				for (uint32_t k = 0; k < t->nsucc; k++)
					changed |= mark_exec(F, t->succ[k]);
			}
		}
	}
}

#define DEAD_OP IR__COUNT   /* an instruction to delete, inside one pass */

static void compact(struct ir_func *f)
{
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		uint32_t w = 0;
		for (uint32_t i = 0; i < bb->n; i++)
			if (bb->ins[i].op != DEAD_OP)
				bb->ins[w++] = bb->ins[i];
		bb->n = w;
	}
}

static void become_copy(struct ir_program *ir, struct ir_insn *in, int64_t c)
{
	struct ir_opnd *o = arena_alloc(&ir->a, sizeof *o);
	o->kind = IRO_IMM;
	o->imm = c;
	in->op = IR_COPY;
	in->a = o;
	in->n = 1;
	in->ty = NULL;
	in->space = 0;
	in->aux = 0;
	in->k = in->j = in->mask = in->keep = 0;
	in->glob = NULL;
	in->name = NULL;
	in->callee = NULL;
	in->sret = IR_NONE;
}

/* Deletes instructions without side effects whose result nobody reads,
 * until none is left. Returns how many. */
static uint32_t dce(arena *a, struct ir_func *f)
{
	uint32_t *uses = arena_alloc(a, (f->nregs ? f->nregs : 1) * sizeof *uses);
	uint32_t total = 0, removed = 1;
	while (removed) {
		removed = 0;
		memset(uses, 0, f->nregs * sizeof *uses);
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				const struct ir_insn *in = &f->blocks[b].ins[i];
				for (uint32_t k = 0; k < in->n; k++)
					if (in->a[k].kind == IRO_REG && in->a[k].reg < f->nregs)
						uses[in->a[k].reg]++;
				if (in->sret != IR_NONE && in->sret < f->nregs)
					uses[in->sret]++;
			}
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t i = 0; i < f->blocks[b].n; i++) {
				struct ir_insn *in = &f->blocks[b].ins[i];
				if (pure(in) && in->dst != IR_NONE && in->dst < f->nregs && !uses[in->dst]) {
					in->op = DEAD_OP;
					removed++;
				}
			}
		compact(f);
		total += removed;
	}
	return total;
}

static int ctz32(uint32_t x)
{
	int n = 0;
	while (x && !(x & 1)) {
		x >>= 1;
		n++;
	}
	return n;
}

/* Register writes (§4): load.io R; or/and with one run of bits; store.io R
 * becomes one field_rmw. Returns how many. */
static uint32_t to_field_rmw(struct mc *m, arena *a, struct ir_func *f)
{
	const struct manifest *mf = m->ir->p->manifest;
	if (!mf)
		return 0;
	uint32_t *uses = arena_alloc(a, (f->nregs ? f->nregs : 1) * sizeof *uses);
	uint32_t *defs = arena_alloc(a, (f->nregs ? f->nregs : 1) * sizeof *defs);
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k < in->n; k++)
				if (in->a[k].kind == IRO_REG && in->a[k].reg < f->nregs)
					uses[in->a[k].reg]++;
			if (in->sret != IR_NONE && in->sret < f->nregs)
				uses[in->sret]++;
			if (in->dst < f->nregs)
				defs[in->dst]++;
		}
	uint32_t made = 0;
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *st = &bb->ins[i];
			if (st->op != IR_STORE || st->space != IRS_IO || st->n != 2 ||
			    st->a[0].kind != IRO_IMM || st->a[1].kind != IRO_REG)
				continue;
			uint32_t vb = st->a[1].reg, j = i, l;
			if (uses[vb] != 1 || defs[vb] != 1)
				continue;
			while (j-- > 0 && bb->ins[j].dst != vb)
				;
			if (j == UINT32_MAX)
				continue;
			struct ir_insn *op = &bb->ins[j];
			if ((op->op != IR_OR && op->op != IR_AND) || op->n != 2)
				continue;
			int ri = op->a[0].kind == IRO_REG ? 0 : 1;
			if (op->a[ri].kind != IRO_REG || op->a[1 - ri].kind != IRO_IMM)
				continue;
			uint32_t va = op->a[ri].reg;
			if (uses[va] != 1 || defs[va] != 1)
				continue;
			l = j;
			while (l-- > 0 && bb->ins[l].dst != va)
				;
			if (l == UINT32_MAX)
				continue;
			struct ir_insn *ld = &bb->ins[l];
			if (ld->op != IR_LOAD || ld->space != IRS_IO || ld->a[0].kind != IRO_IMM ||
			    ld->a[0].imm != st->a[0].imm)
				continue;
			int clean = 1;
			for (uint32_t k = l + 1; k < i && clean; k++)
				clean = k == j || pure(&bb->ins[k]);
			const struct mf_reg *r = st->name ? manifest_reg(mf, st->name) : NULL;
			if (!clean || !r || r->addr != st->a[0].imm || r->size != 1 || !r->decl ||
			    !r->decl->reg)
				continue;
			const struct reg_info *info = r->decl->reg;
			uint32_t c = (uint32_t)op->a[1 - ri].imm & 0xff;
			uint32_t mask = op->op == IR_OR ? c : ~c & 0xff;
			if (!mask)
				continue;
			int shift = ctz32(mask), width = 0;
			while (width + shift < 8 && (mask >> (shift + width) & 1))
				width++;
			if (mask != (((1u << width) - 1) << shift))
				continue;
			uint32_t keep = 0;
			int ok = 1;
			if (info->n == 0) {
				ok = info->access != RA_W1C && info->access != RA_W1T;
				keep = info->access == RA_RW ? 0xff & ~mask : 0;
			}
			for (uint32_t k = 0; k < info->n && ok; k++) {
				const struct reg_field *fd = &info->f[k];
				uint32_t fm = (uint32_t)(((UINT64_C(1) << fd->width) - 1) << fd->lsb);
				int reserved = !strcmp(fd->name, "_");
				if ((fm & ~mask) && !reserved && (fd->access == RA_W1C || fd->access == RA_W1T))
					ok = 0;
				if (!reserved && fd->access == RA_RW)
					keep |= fm & ~mask & 0xff;
			}
			if (!ok)
				continue;
			struct ir_opnd *o = arena_alloc(&m->ir->a, 2 * sizeof *o);
			o[0].kind = IRO_IMM;
			o[0].imm = st->a[0].imm;
			o[1].kind = IRO_IMM;
			o[1].imm = op->op == IR_OR ? (int64_t)(mask >> shift) : 0;
			st->op = IR_FIELD_RMW;
			st->a = o;
			st->k = (uint32_t)shift;
			st->j = (uint32_t)width;
			st->mask = mask;
			st->keep = keep;
			op->op = DEAD_OP;
			ld->op = DEAD_OP;
			made++;
		}
	}
	if (made)
		compact(f);
	return made;
}

static void rewrite(struct mc *m, struct ir_func *f)
{
	struct mcf *F = &m->fs[f->mark];
	for (uint32_t b = 0; b < f->nblocks; b++) {
		struct ir_block *bb = &f->blocks[b];
		for (uint32_t i = 0; i < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			/* One write can be constant even if another write to the same
			 * register is not (a counter's start, a short-circuit arm).
			 * Fold before replacing the last typed operand: two immediates
			 * alone cannot tell a signed comparison from an unsigned one. */
			if ((in->op == IR_CAST || (in->op >= IR_LT && in->op <= IR_GE)) &&
			    in->dst < f->nregs && F->exec[b] && F->val[in->dst].k != L_CONST) {
				struct lv v = eval(m, f, in);
				if (v.k == L_CONST) {
					become_copy(m->ir, in, v.c);
					m->ops++;
					continue;
				}
			}
			if (in->dst != IR_NONE && in->dst < f->nregs && F->val[in->dst].k == L_CONST &&
			    F->exec[b]) {
				if (in->op == IR_CALL)
					m->results++;
				if (pure(in) && !(in->op == IR_COPY && in->a[0].kind == IRO_IMM)) {
					if (in->op == IR_LOAD || in->op == IR_GET_TAG || in->op == IR_LEN)
						m->loads++;
					else if (in->op != IR_COPY)
						m->ops++;
					become_copy(m->ir, in, F->val[in->dst].c);
					continue;
				}
			}
			if (in->op != IR_CAST &&
			    (in->op != IR_INTRINSIC || in->aux == IRI_SPIN || in->aux == IRI_BOUND ||
			     in->aux == IRI_UART_TX) &&
			    in->op != IR_OVF_ADD && in->op != IR_OVF_SUB && in->op != IR_OVF_MUL)
				for (uint32_t k = 0; k < in->n; k++) {
					struct ir_opnd *o = &in->a[k];
					if (o->kind != IRO_REG || o->reg >= f->nregs ||
					    F->val[o->reg].k != L_CONST || !ity_of(reg_ty(f, o->reg)).ok)
						continue;
					o->kind = IRO_IMM;
					o->imm = canon(ity_of(reg_ty(f, o->reg)), (uint64_t)F->val[o->reg].c);
					o->reg = 0;
				}
			if (in->op == IR_INTRINSIC && in->aux == IRI_BOUND && in->n == 1 &&
			    in->a[0].kind == IRO_IMM) {
				become_copy(m->ir, in, vector_bound(m->ir, in->a[0].imm));
				m->ops++;
			}
			if (in->op == IR_CBR && in->a[0].kind == IRO_IMM) {
				uint32_t s = in->succ[in->a[0].imm ? 0 : 1];
				in->op = IR_BR;
				in->n = 0;
				in->succ[0] = s;
				in->nsucc = 1;
				m->branches++;
			} else if ((ir_op_flags(in->op) & IR_CHECK) && const_check_passes(in)) {
				in->op = DEAD_OP;
				m->checks++;
			}
		}
	}
	compact(f);
}

/* The analysis and the rewrite of §4 over the whole program. With final
 * (stage inline, §9): the machines' poll and cancel functions, which
 * nothing calls before the executor exists, count as entry points, no
 * walk drops functions, and the statics nobody references any more are
 * swept here. */
static int mconst_run(struct ir_program *ir, int final, struct opt_fold *st, arena *a,
		      struct walk *w)
{
	struct mc m;
	memset(&m, 0, sizeof m);
	m.ir = ir;
	uint32_t n = ir->nfuncs;
	m.fs = arena_alloc(a, (n ? n : 1) * sizeof *m.fs);
	for (uint32_t i = 0; i < n; i++) {
		struct ir_func *f = ir->funcs[i];
		struct mcf *F = &m.fs[i];
		f->mark = i;
		F->val = arena_alloc(a, (f->nregs ? f->nregs : 1) * sizeof *F->val);
		F->exec = arena_alloc(a, (f->nblocks ? f->nblocks : 1));
		F->param = arena_alloc(a, (f->nparams ? f->nparams : 1) * sizeof *F->param);
		F->ret = f->flags & IRF_EXTERN ? LBOT : LTOP;   /* C's result is anything */
		for (uint32_t r = 0; r < f->nregs; r++)
			F->val[r] = LTOP;
		for (uint32_t p = 0; p < f->nparams; p++)
			F->param[p] = (f->sret && p == 0) ? LBOT : LTOP;
		F->ro = readonly_byval(a, f);
	}
	for (uint32_t i = 0; i < ir->nentries; i++) {
		struct mcf *F = &m.fs[ir->entries[i]->mark];
		F->executed = 1;
		for (uint32_t p = 0; p < ir->entries[i]->nparams; p++)
			F->param[p] = LBOT;
	}
	/* a #[dispatch] body is entered through its dispatcher's pointer
	 * (docs/simd.md §8): its parameters are anything */
	for (uint32_t i = 0; i < n; i++)
		if (ir->funcs[i]->flags & IRF_DISPATCH) {
			m.fs[i].executed = 1;
			for (uint32_t p = 0; p < ir->funcs[i]->nparams; p++)
				m.fs[i].param[p] = LBOT;
		}
	/* The machines' poll and cancel functions are entered from the task
	 * table, unless the micro executor's run calls them (docs/exec.md §2):
	 * then their calls say what their parameters are. */
	int executor = 0;
	for (uint32_t i = 0; i < n; i++)
		executor |= (ir->funcs[i]->flags & IRF_START) != 0;
	for (uint32_t i = 0; final && !executor && i < ir->nstates; i++) {
		struct ir_func *e[2] = {ir->states[i]->poll, ir->states[i]->cancel};
		for (int k = 0; k < 2; k++) {
			if (!e[k])
				continue;
			struct mcf *F = &m.fs[e[k]->mark];
			F->executed = 1;
			for (uint32_t p = 0; p < e[k]->nparams; p++)
				F->param[p] = LBOT;
		}
	}
	/* the callers of each function, for the worklist */
	m.n = n ? n : 1;
	m.q = arena_alloc(a, m.n * sizeof *m.q);
	m.inq = arena_alloc(a, m.n);
	m.ncallers_at = arena_alloc(a, (m.n + 1) * sizeof *m.ncallers_at);
	uint32_t nedges = 0;
	for (int pass = 0; pass < 2; pass++) {
		for (uint32_t i = 0; i < n; i++) {
			const struct ir_func *f = ir->funcs[i];
			for (uint32_t b = 0; b < f->nblocks; b++)
				for (uint32_t k = 0; k < f->blocks[b].n; k++) {
					const struct ir_insn *in = &f->blocks[b].ins[k];
					if (!has_callee(in))
						continue;
					uint32_t g = in->callee->mark;
					if (pass == 0)
						m.ncallers_at[g + 1]++;
					else
						m.callers[m.ncallers_at[g] + m.q[g]++] = i;
				}
		}
		if (pass == 0) {
			for (uint32_t i = 0; i < n; i++)
				m.ncallers_at[i + 1] += m.ncallers_at[i];
			nedges = m.ncallers_at[n];
			m.callers = arena_alloc(a, (nedges ? nedges : 1) * sizeof *m.callers);
		}
	}
	memset(m.q, 0, m.n * sizeof *m.q);
	for (uint32_t i = 0; i < n; i++)
		if (m.fs[i].executed)
			mc_push(&m, i);
	while (m.qn) {
		uint32_t i = m.q[m.qhead];
		m.qhead = (m.qhead + 1) % m.n;
		m.qn--;
		m.inq[i] = 0;
		if (m.fs[i].executed && (ir->funcs[i]->flags & IRF_LOWERED))
			analyze(&m, ir->funcs[i]);
	}

	for (uint32_t i = 0; i < n; i++) {
		struct ir_func *f = ir->funcs[i];
		struct mcf *F = &m.fs[i];
		if (!F->executed || !(f->flags & IRF_LOWERED))
			continue;
		for (uint32_t p = f->sret ? 1 : 0; p < f->nparams; p++)
			m.params += F->param[p].k == L_CONST || F->param[p].k == L_ADDR;
		rewrite(&m, f);
		ir_prune(ir, f);
		dce(a, f);
		m.rmw += to_field_rmw(&m, a, f);
		ir_prune(ir, f);
	}
	if (st) {
		st->loads = m.loads;
		st->ops = m.ops;
		st->branches = m.branches;
		st->params = m.params;
		st->results = m.results;
		st->checks = m.checks;
		st->rmw = m.rmw;
	}
	if (final) {
		memset(w, 0, sizeof *w);
		w->dropped_statics = sweep_statics(ir, a);
		return 0;
	}
	walk(ir, WALK_MONO, a, w);
	return w->errors;
}

/* Snapshot the graph after ordinary constant branches are pruned, before
 * inlining or async conversion can erase a real use. All queries see the
 * same graph (even a query guarding a call to its own target). */
static void resolve_queries(struct ir_program *ir, arena *a)
{
	uint8_t *live = arena_alloc(a, ir->nqueries);
	for (uint32_t k = 0; k < ir->nqueries; k++) {
		for (uint32_t i = 0; i < ir->nfuncs; i++)
			if (ir->funcs[i]->decl == ir->queries[k]) {
				live[k] = 1;
				break;
			}
		vlog(ir, "mconst: is_reachable(%s) = %s\n", ir->queries[k]->name,
		     live[k] ? "true" : "false");
	}
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		for (uint32_t b = 0; b < f->nblocks; b++)
			for (uint32_t j = 0; j < f->blocks[b].n; j++) {
				struct ir_insn *in = &f->blocks[b].ins[j];
				if (in->op == IR_INTRINSIC && in->aux == IRI_REACHABLE)
					become_copy(ir, in, live[in->k]);
			}
	}
}

int pass_mconst(struct ir_program *ir)
{
	arena a = {0};
	struct opt_fold m;
	struct walk w;
	int errors = mconst_run(ir, 0, &m, &a, &w);
	if (!errors && ir->nqueries) {
		resolve_queries(ir, &a);
		arena_free(&a);
		errors = mconst_run(ir, 0, &m, &a, &w);
	}
	vlog(ir, "mconst: folded %u %s of constants, %u %s, %u %s, %u %s and %u %s; deleted %u "
	     "%s on constants; %u register %s became field_rmw; dropped %u %s and %u %s\n",
	     m.loads, plural(m.loads, "load", "loads"), m.ops, plural(m.ops, "operation", "operations"),
	     m.branches, plural(m.branches, "branch", "branches"), m.params,
	     plural(m.params, "parameter", "parameters"), m.results, plural(m.results, "result", "results"),
	     m.checks, plural(m.checks, "check", "checks"), m.rmw, plural(m.rmw, "write", "writes"),
	     w.dropped_funcs, plural(w.dropped_funcs, "function", "functions"), w.dropped_statics,
	     plural(w.dropped_statics, "static", "statics"));
	arena_free(&a);
	return errors;
}

void opt_fold(struct ir_program *ir, struct opt_fold *st)
{
	arena a = {0};
	struct walk w;
	mconst_run(ir, 1, st, &a, &w);
	st->statics = w.dropped_statics;
	arena_free(&a);
}

uint32_t opt_dce(struct ir_func *f)
{
	arena a = {0};
	uint32_t n = dce(&a, f);
	arena_free(&a);
	return n;
}

/* ---- 6. pass_checks ------------------------------------------------------------ */

/* One function's range analysis: a state (an interval per tracked
 * register) at the entry of each block. */
struct rf {
	struct ir_program *ir;
	struct ir_func *f;
	uint32_t *idx;         /* register -> tracked index, or IR_NONE */
	struct ity *ty;        /* tracked index -> its type */
	uint8_t *slice;        /* register -> holds a slice, or on a host a capacity array
				* (facts may name it) */
	uint8_t *cap;          /* register -> holds a capacity array whose length facts are
				* kept (a host): opt_len_kill ends them */
	struct opt_roots roots;
	uint32_t *lidx;        /* slice register -> the tracked index of its length, or IR_NONE */
	uint32_t nt;           /* tracked indices in all */
	uint32_t ng;           /* the first ng of them have a state at each block's entry: the
				* rest are read only in the block that writes them, or are past
				* OPT_RANGE_MAX_CELLS, and are unknown when a block begins */
	uint32_t *men, nmen;   /* the current block's tracked indices from ng on */
	uint32_t *stamp, turn; /* tracked index -> the turn it was put in men */
	struct iv *in;         /* nblocks * ng */
	uint8_t *reached, *head, *pending;
	uint32_t *pre, *post;  /* a depth-first walk's order: an edge to an ancestor is a back edge */
	uint32_t *hidx;        /* loop head -> its forward state's index */
	struct iv *fwd;        /* per loop head: the join of what its forward edges bring */
	uint8_t *freached;
	uint32_t *caps, ncap;  /* the registers with cap set */
	uint32_t total, removed;
	int quiet;             /* opt_checks_again: no record of what remains */
	int analyse;           /* opt_ranges_build: nothing deleted; exact and end kept */
	uint64_t **exact;      /* per block: a bit per instruction computing its exact value */
	struct iv *end;        /* nblocks * nt: the state before each block's terminator */
	uint8_t *ended;        /* per block: end holds a state */
};

/* The machine integer an instruction's operands are: its first register
 * operand's type, else the instruction's own. */
static struct ity opnd_ity(const struct rf *R, const struct ir_insn *in)
{
	for (uint32_t k = 0; k < in->n; k++)
		if (in->a[k].kind == IRO_REG && in->a[k].reg < R->f->nregs)
			return ity_of(reg_ty(R->f, in->a[k].reg));
	return ity_of(in->ty);
}

/* Operand k of in. An immediate of an unsigned 64-bit operation that int64
 * holds as negative (a value above INT64_MAX) is unknown. */
static struct iv opiv(const struct rf *R, const struct iv *S, const struct ir_insn *in, uint32_t k)
{
	if (k >= in->n)
		return iv_none();
	const struct ir_opnd *o = &in->a[k];
	if (o->kind == IRO_IMM) {
		struct ity c = opnd_ity(R, in);
		if (c.ok && c.bits >= 64 && !c.sgn && o->imm < 0)
			return iv_none();
		return iv_range(o->imm, o->imm);
	}
	uint32_t t = o->reg < R->f->nregs ? R->idx[o->reg] : IR_NONE;
	return t == IR_NONE ? iv_none() : S[t];
}

/* A 64-bit type's interval with each bound past IV_BIG at the type's end
 * (unbounded on that side). */
static void norm64(struct ity it, struct iv *v)
{
	if (it.bits < 64)
		return;
	if (v->hi >= IV_BIG)
		v->hi = ity_max(it);
	if (v->lo <= -IV_BIG)
		v->lo = ity_min(it);
}

/* x as an operand rules derive bounds from: unknown (its slice facts
 * kept) when a side is unbounded. */
static struct iv bounded(struct iv x)
{
	if (x.ok && (x.hi >= IV_BIG || x.lo <= -IV_BIG))
		x.ok = 0;
	return x;
}

/* The interval when it fits the type, else the type's range. */
static struct iv fit(struct ity it, int64_t lo, int64_t hi)
{
	if (lo >= ity_min(it) && hi <= ity_max(it) && lo <= hi)
		return iv_range(lo, hi);
	return iv_full(it);
}

/* Register r gets value v: facts that name r as a slice no longer hold. */
static void set_reg(const struct rf *R, struct iv *S, uint32_t r, struct iv v)
{
	if (r >= R->f->nregs)
		return;
	uint32_t t = R->idx[r];
	if (t != IR_NONE) {
		struct ity it = R->ty[t];
		if (!v.ok) {
			struct iv full = iv_full(it);
			full.lenof = v.lenof;
			full.ltlen = v.ltlen;
			full.lelen = v.lelen;
			v = full;
		}
		v.lo = max64(v.lo, ity_min(it));
		v.hi = min64(v.hi, ity_max(it));
		if (v.lo > v.hi)
			v = iv_full(it);
		norm64(it, &v);
		S[t] = v;
	}
	if (R->slice[r]) {
		for (uint32_t j = 0; j < R->ng + R->nmen; j++) {
			uint32_t k = j < R->ng ? j : R->men[j - R->ng];
			if (S[k].lenof == r)
				S[k].lenof = IR_NONE;
			if (S[k].ltlen == r)
				S[k].ltlen = IR_NONE;
			if (S[k].lelen == r)
				S[k].lelen = IR_NONE;
		}
		if (R->lidx[r] != IR_NONE)
			S[R->lidx[r]] = iv_full(R->ty[R->lidx[r]]);
	}
}

static int same_opnds(const struct ir_insn *a, const struct ir_insn *b)
{
	if (a->n != b->n)
		return 0;
	for (uint32_t k = 0; k < a->n; k++)
		if (a->a[k].kind != b->a[k].kind || a->a[k].reg != b->a[k].reg ||
		    (a->a[k].kind == IRO_IMM && a->a[k].imm != b->a[k].imm))
			return 0;
	return 1;
}

static uint64_t pow2_above(int64_t v)
{
	uint64_t p = 1;
	while (p <= (uint64_t)v && p < (UINT64_C(1) << 62))
		p <<= 1;
	return p;
}

/* The interval of in's result in state S; prev is the instruction before
 * it in the block, or NULL. */
static struct iv value(const struct rf *R, const struct iv *S, const struct ir_insn *in,
		       const struct ir_insn *prev)
{
	const struct ir_func *f = R->f;
	uint32_t t = R->idx[in->dst];
	if (t == IR_NONE && in->op != IR_COPY)
		return iv_none();
	struct ity it = t != IR_NONE ? R->ty[t] : ity_of(NULL);
	struct iv x = bounded(opiv(R, S, in, 0));
	struct iv y = bounded(opiv(R, S, in, 1));
	int64_t lo = 0, hi = 0;
	switch (in->op) {
	case IR_COPY:
		return x;
	case IR_ADD: case IR_SUB: case IR_MUL:
		if (!exact(in->op, &x, &y, &lo, &hi))
			return iv_full(it);
		/* a host: at most a length, less at least 1 and not below 0, is
		 * below it (`while i > 0 { i -= 1; xs[i] }`, round 4) */
		if (target_is_host && in->op == IR_SUB && iv_atmost(&x) != IR_NONE && y.ok &&
		    y.lo >= 1 && x.ok && x.lo >= y.hi && lo >= ity_min(it) && hi <= ity_max(it)) {
			struct iv r = iv_range(lo, hi);
			r.ltlen = iv_atmost(&x);
			return r;
		}
		/* Right after the check on the same operands the result fits. */
		if (prev && (ir_op_flags(prev->op) & IR_CHECK) && prev->op != IR_CHECK_LT &&
		    prev->op != IR_CHECK_LE && prev->op != IR_CHECK_DIV && prev->op != IR_CHECK_NEG &&
		    prev->op != IR_CHECK_SHIFT && check_arith(prev->op) == in->op &&
		    same_opnds(prev, in))
			return iv_range(max64(lo, ity_min(it)), min64(hi, ity_max(it)));
		return fit(it, lo, hi);
	case IR_DIV:
		if (x.ok && y.ok && x.lo >= 0 && y.lo > 0)
			return iv_range(x.lo / y.hi, x.hi / y.lo);
		return iv_full(it);
	case IR_REM:
		if (x.ok && y.ok && x.lo >= 0 && y.lo > 0)
			return iv_range(0, min64(x.hi, y.hi - 1));
		/* an unsigned dividend unbounded above: below the divisor all the same */
		if (target_is_host && !it.sgn && y.ok && y.lo > 0)
			return iv_range(0, y.hi - 1);
		/* a signed dividend not below 0 (unbounded above): the same */
		{
			struct iv xr = opiv(R, S, in, 0);
			if (target_is_host && it.sgn && xr.ok && xr.lo >= 0 && y.ok && y.lo > 0)
				return iv_range(0, y.hi - 1);
		}
		return iv_full(it);
	case IR_AND:
		if (x.ok && y.ok && x.lo >= 0 && y.lo >= 0)
			return iv_range(0, min64(x.hi, y.hi));
		if (x.ok && x.lo >= 0)
			return iv_range(0, x.hi);
		if (y.ok && y.lo >= 0)
			return iv_range(0, y.hi);
		return iv_full(it);
	case IR_OR: case IR_XOR:
		if (x.ok && y.ok && x.lo >= 0 && y.lo >= 0)
			return fit(it, in->op == IR_OR ? max64(x.lo, y.lo) : 0,
				   (int64_t)pow2_above(max64(x.hi, y.hi)) - 1);
		return iv_full(it);
	case IR_SHL:
		if (x.ok && y.ok && x.lo >= 0 && y.lo == y.hi && y.lo >= 0 && y.lo < 32 &&
		    x.hi < (INT64_C(1) << 32))
			return fit(it, x.lo << y.lo, x.hi << y.lo);
		return iv_full(it);
	case IR_SHR:
		if (x.ok && y.ok && x.lo >= 0 && y.lo >= 0 && y.lo < 64)
			return iv_range(x.lo >> min64(y.hi, 63), x.hi >> y.lo);
		/* an unsigned 64-bit value unbounded above, shifted by 2 or more:
		 * below 2^62 */
		if (target_is_host && !it.sgn && it.bits >= 64 && y.ok && y.lo >= 2 && y.lo < 64)
			return iv_range(0, (int64_t)(UINT64_MAX >> y.lo));
		return iv_full(it);
	case IR_NEG:
		return x.ok ? fit(it, -x.hi, -x.lo) : iv_full(it);
	case IR_NOT:
		if (!x.ok || (it.bits >= 64 && !it.sgn))
			return iv_full(it);
		return it.sgn ? iv_range(-x.hi - 1, -x.lo - 1)
			      : iv_range(ity_max(it) - x.hi, ity_max(it) - x.lo);
	case IR_CAST: {
		const struct type *st = in->a[0].kind == IRO_REG ? reg_ty(f, in->a[0].reg) : NULL;
		if (st && norm(st)->kind == TY_BOOL)
			return iv_range(0, 1);
		if (x.ok && x.lo >= ity_min(it) && x.hi <= ity_max(it)) {
			struct iv v = iv_range(x.lo, x.hi);
			if (target_is_host) {   /* the same value: its facts too (a host) */
				v.lenof = x.lenof;
				v.ltlen = x.ltlen;
				v.lelen = x.lelen;
			}
			return v;
		}
		return iv_full(it);
	}
	case IR_LEN: {
		const struct type *pt = in->a[0].kind == IRO_REG ? reg_ty(f, in->a[0].reg) : NULL;
		pt = pt && pt->kind == TY_REF ? pt->a : NULL;
		int capped = pt && pt->kind == TY_ARRAY && pt->sub == ARR_CAP;
		if (capped && !(in->a[0].kind == IRO_REG && R->slice[in->a[0].reg]))
			return fit(it, 0, pt->len);
		struct iv v = capped ? fit(it, 0, pt->len) : iv_full(it);
		/* A slice spans memory: on a 64-bit host its length times its
		 * element's size is at most the user address space, 2^57 bytes
		 * even with five-level paging (docs/passes.md §5), so an index
		 * below it, plus a small constant, fits a usize. */
		if (!capped && it.bits >= 64 && !it.sgn && pt && pt->kind == TY_ARRAY && pt->a &&
		    !pt->a->varsize && pt->a->size > 0)
			v = iv_range(0, (INT64_C(1) << 57) / pt->a->size);
		if (in->a[0].kind == IRO_REG && R->slice[in->a[0].reg]) {
			/* what checks on an earlier len of the slice found */
			uint32_t l = R->lidx[in->a[0].reg];
			if (l != IR_NONE && S[l].ok && v.ok && max64(v.lo, S[l].lo) <= min64(v.hi, S[l].hi)) {
				v.lo = max64(v.lo, S[l].lo);
				v.hi = min64(v.hi, S[l].hi);
			} else if (l != IR_NONE && S[l].ok && !v.ok && S[l].hi < IV_BIG) {
				v = iv_range(S[l].lo, S[l].hi);
			}
			v.lenof = in->a[0].reg;
		}
		return v;
	}
	default:
		return iv_full(it);
	}
}

/* v + 1 and v - 1, kept within int64 (64-bit bounds may sit at its ends). */
static int64_t inc64(int64_t v)
{
	return v < INT64_MAX ? v + 1 : v;
}

static int64_t dec64(int64_t v)
{
	return v > INT64_MIN ? v - 1 : v;
}

static void narrow(const struct rf *R, struct iv *S, const struct ir_opnd *o, int64_t lo, int64_t hi)
{
	if (o->kind != IRO_REG || R->idx[o->reg] == IR_NONE)
		return;
	struct iv *v = &S[R->idx[o->reg]];
	v->lo = max64(v->lo, lo);
	v->hi = min64(v->hi, hi);
	norm64(R->ty[R->idx[o->reg]], v);
	/* the length it equals: the slice's own (what a later len of it is) */
	if (v->lenof != IR_NONE && v->lenof < R->f->nregs && R->lidx[v->lenof] != IR_NONE) {
		struct iv *l = &S[R->lidx[v->lenof]];
		l->lo = max64(l->lo, lo);
		l->hi = min64(l->hi, hi);
		norm64(R->ty[R->lidx[v->lenof]], l);
	}
}

/* After a check passes, what it checked holds. 0 if it can never pass. */
static int after_check(const struct rf *R, struct iv *S, const struct ir_insn *in)
{
	struct iv x = opiv(R, S, in, 0);
	struct iv y = opiv(R, S, in, 1);
	switch (in->op) {
	case IR_CHECK_LT:
		if (y.ok)
			narrow(R, S, &in->a[0], INT64_MIN, dec64(y.hi));
		if (x.ok)
			narrow(R, S, &in->a[1], inc64(x.lo), INT64_MAX);
		if (y.lenof != IR_NONE && in->a[0].kind == IRO_REG && R->idx[in->a[0].reg] != IR_NONE)
			S[R->idx[in->a[0].reg]].ltlen = y.lenof;
		break;
	case IR_CHECK_LE:
		if (y.ok)
			narrow(R, S, &in->a[0], INT64_MIN, y.hi);
		if (x.ok)
			narrow(R, S, &in->a[1], x.lo, INT64_MAX);
		break;
	case IR_CHECK_SHIFT:
		narrow(R, S, &in->a[0], 0, ity_of(in->ty).bits - 1);
		break;
	case IR_CHECK_DIV:
		if (in->a[1].kind == IRO_REG && R->idx[in->a[1].reg] != IR_NONE) {
			struct iv *v = &S[R->idx[in->a[1].reg]];
			if (v->lo == 0)
				v->lo = 1;
			if (v->hi == 0)
				v->hi = -1;
		}
		break;
	default:
		break;
	}
	for (uint32_t k = 0; k < in->n; k++)
		if (in->a[k].kind == IRO_REG && R->idx[in->a[k].reg] != IR_NONE &&
		    S[R->idx[in->a[k].reg]].lo > S[R->idx[in->a[k].reg]].hi)
			return 0;
	return 1;
}

/* in may change the length of capacity arrays (§5.1): the facts about
 * the lengths of those that may be what it changes end. */
static void len_kill(const struct rf *R, struct iv *S, const struct ir_insn *in)
{
	for (uint32_t q = 0; q < R->ng + R->nmen; q++) {
		uint32_t k = q < R->ng ? q : R->men[q - R->ng];
		if (S[k].lenof != IR_NONE && R->cap[S[k].lenof] && opt_len_kill(&R->roots, in, S[k].lenof))
			S[k].lenof = IR_NONE;
		if (S[k].ltlen != IR_NONE && R->cap[S[k].ltlen] && opt_len_kill(&R->roots, in, S[k].ltlen))
			S[k].ltlen = IR_NONE;
		if (S[k].lelen != IR_NONE && R->cap[S[k].lelen] && opt_len_kill(&R->roots, in, S[k].lelen))
			S[k].lelen = IR_NONE;
	}
	for (uint32_t j = 0; j < R->ncap; j++) {
		uint32_t r = R->caps[j];
		if (R->lidx[r] != IR_NONE && opt_len_kill(&R->roots, in, r))
			S[R->lidx[r]] = iv_full(R->ty[R->lidx[r]]);
	}
}

/* One instruction's effect on S. 0 if what follows cannot run. */
/* On a host, what a check or a branch found of register r holds of the
 * register r was cast or copied from earlier in bb (before index i), when
 * that one was not written since and the cast kept its value (the same
 * machine integer, or a value r's type holds): `i as usize < len` bounds
 * i too, so `i + 1` after it fits (§5). */
static void narrow_source(const struct rf *R, struct iv *S, const struct ir_block *bb, uint32_t i,
			  const struct ir_opnd *o)
{
	if (!target_is_host || o->kind != IRO_REG || o->reg >= R->f->nregs ||
	    R->idx[o->reg] == IR_NONE)
		return;
	uint32_t r = o->reg, j = i;
	while (j-- > 0 && bb->ins[j].dst != r)
		;
	if (j == UINT32_MAX)
		return;
	const struct ir_insn *d = &bb->ins[j];
	if ((d->op != IR_CAST && d->op != IR_COPY) || d->n != 1 || d->a[0].kind != IRO_REG ||
	    d->a[0].reg >= R->f->nregs || d->a[0].reg == r || R->idx[d->a[0].reg] == IR_NONE)
		return;
	uint32_t src = d->a[0].reg;
	for (uint32_t k = j + 1; k < i; k++)
		if (bb->ins[k].dst == src)
			return;
	struct iv *sv = &S[R->idx[src]];
	const struct iv *rv = &S[R->idx[r]];
	struct ity st = R->ty[R->idx[src]], rt = R->ty[R->idx[r]];
	int same = st.bits == rt.bits && st.sgn == rt.sgn;
	if (!same && !(sv->ok && sv->lo >= ity_min(rt) && sv->hi <= ity_max(rt) && sv->hi < IV_BIG &&
		       sv->lo > -IV_BIG))
		return;
	if (!rv->ok)
		return;
	sv->lo = max64(sv->lo, rv->lo);
	sv->hi = min64(sv->hi, rv->hi);
	norm64(st, sv);
	if (rv->ltlen != IR_NONE)
		sv->ltlen = rv->ltlen;
}

static int step(const struct rf *R, struct iv *S, const struct ir_block *bb, uint32_t i)
{
	const struct ir_insn *in = &bb->ins[i];
	if (ir_op_flags(in->op) & IR_CHECK) {
		if (!after_check(R, S, in))
			return 0;
		for (uint32_t k = 0; k < in->n && k < 2; k++)
			narrow_source(R, S, bb, i, &in->a[k]);
		return 1;
	}
	if (R->ncap && opt_len_writer(in))
		len_kill(R, S, in);
	if (in->op == IR_SET_LEN && in->n == 2 && in->a[0].kind == IRO_REG && in->a[1].kind == IRO_REG &&
	    in->a[0].reg < R->f->nregs && in->a[1].reg < R->f->nregs && R->slice[in->a[0].reg] &&
	    R->idx[in->a[1].reg] != IR_NONE) {
		/* the value stored is the length now (§5.1): a len the speed
		 * passes forward from it, or carry in it, keeps the facts */
		uint32_t p = in->a[0].reg, v = R->idx[in->a[1].reg];
		/* a capacity array's length is at most its capacity: the value
		 * stored is too, from here on (round 3: a length carried in a
		 * register keeps the bound its len gave) */
		const struct type *pt = reg_ty(R->f, p);
		pt = pt && pt->kind == TY_REF ? pt->a : NULL;
		if (target_is_host && pt && pt->kind == TY_ARRAY && pt->sub == ARR_CAP && pt->len) {
			int64_t lo = S[v].ok && S[v].lo > 0 ? S[v].lo : 0;
			int64_t hi = S[v].ok && S[v].hi < (int64_t)pt->len ? S[v].hi : (int64_t)pt->len;
			if (lo <= hi) {
				uint32_t lf = S[v].lenof, lt = S[v].ltlen, le = S[v].lelen;
				S[v] = iv_range(lo, hi);
				S[v].lenof = lf, S[v].ltlen = lt, S[v].lelen = le;
			}
		}
		S[v].lenof = p;
		if (R->lidx[p] != IR_NONE && S[v].ok)
			S[R->lidx[p]] = iv_range(S[v].lo, S[v].hi);
	}
	if (in->dst != IR_NONE && in->dst < R->f->nregs)
		set_reg(R, S, in->dst, value(R, S, in, i ? &bb->ins[i - 1] : NULL));
	return 1;
}

/* Puts tracked index t in the current block's list, unknown in S. */
static void mention(struct rf *R, struct iv *S, uint32_t t)
{
	if (t == IR_NONE || t < R->ng || R->stamp[t] == R->turn)
		return;
	R->stamp[t] = R->turn;
	R->men[R->nmen++] = t;
	S[t] = iv_full(R->ty[t]);
}

/* S at the entry of block b: what its predecessors left in the first ng
 * indices, and nothing known of the others b names. No other entry of S
 * is read while b is the current block. */
static void enter_block(struct rf *R, struct iv *S, uint32_t b)
{
	const struct ir_block *bb = &R->f->blocks[b];
	memcpy(S, R->in + (size_t)b * R->ng, R->ng * sizeof *S);
	R->nmen = 0;
	R->turn++;
	if (R->ng == R->nt)
		return;
	for (uint32_t i = 0; i < bb->n; i++) {
		const struct ir_insn *in = &bb->ins[i];
		for (uint32_t k = 0; k <= in->n; k++) {
			uint32_t r = k == in->n ? in->dst : in->a[k].kind == IRO_REG ? in->a[k].reg : IR_NONE;
			if (r < R->f->nregs) {
				mention(R, S, R->idx[r]);
				mention(R, S, R->lidx[r]);
			}
		}
	}
}

/* Copies the entries of S that may be read in the current block to E. */
static void copy_state(const struct rf *R, struct iv *E, const struct iv *S)
{
	memcpy(E, S, R->ng * sizeof *E);
	for (uint32_t k = 0; k < R->nmen; k++)
		E[R->men[k]] = S[R->men[k]];
}

static int negate(int op)
{
	switch (op) {
	case IR_LT: return IR_GE;
	case IR_LE: return IR_GT;
	case IR_GT: return IR_LE;
	case IR_GE: return IR_LT;
	case IR_EQ: return IR_NE;
	default: return IR_EQ;
	}
}

/* Narrows S by `a op b` holding. 0 if it cannot hold. */
static int refine(const struct rf *R, struct iv *S, int op, const struct ir_insn *cmp)
{
	const struct ir_opnd *a = &cmp->a[0], *b = &cmp->a[1];
	struct iv x = opiv(R, S, cmp, 0), y = opiv(R, S, cmp, 1);
	if (op == IR_GT || op == IR_GE) {
		const struct ir_opnd *t = a;
		struct iv tv = x;
		a = b;
		b = t;
		x = y;
		y = tv;
		op = op == IR_GT ? IR_LT : IR_LE;
	}
	struct iv nx = x, ny = y;
	if (!x.ok || !y.ok) {
		if (op == IR_LT && y.lenof != IR_NONE && a->kind == IRO_REG && R->idx[a->reg] != IR_NONE)
			S[R->idx[a->reg]].ltlen = y.lenof;
		return 1;
	}
	switch (op) {
	case IR_LT:
		nx.hi = min64(x.hi, dec64(y.hi));
		ny.lo = max64(y.lo, inc64(x.lo));
		if (y.lenof != IR_NONE)
			nx.ltlen = y.lenof;
		break;
	case IR_LE:
		nx.hi = min64(x.hi, y.hi);
		ny.lo = max64(y.lo, x.lo);
		break;
	case IR_EQ:
		nx.lo = ny.lo = max64(x.lo, y.lo);
		nx.hi = ny.hi = min64(x.hi, y.hi);
		break;
	default:  /* IR_NE */
		if (y.lo == y.hi && x.lo == y.lo)
			nx.lo = inc64(nx.lo);
		if (y.lo == y.hi && x.hi == y.lo)
			nx.hi = dec64(nx.hi);
		if (x.lo == x.hi && y.lo == x.lo)
			ny.lo = inc64(ny.lo);
		if (x.lo == x.hi && y.hi == x.lo)
			ny.hi = dec64(ny.hi);
		break;
	}
	/* an unbounded side stays unbounded before the emptiness test */
	struct ity c = opnd_ity(R, cmp);
	norm64(a->kind == IRO_REG && R->idx[a->reg] != IR_NONE ? R->ty[R->idx[a->reg]] : c, &nx);
	norm64(b->kind == IRO_REG && R->idx[b->reg] != IR_NONE ? R->ty[R->idx[b->reg]] : c, &ny);
	if (nx.lo > nx.hi || ny.lo > ny.hi)
		return 0;
	if (a->kind == IRO_REG && R->idx[a->reg] != IR_NONE)
		S[R->idx[a->reg]] = nx;
	if (b->kind == IRO_REG && R->idx[b->reg] != IR_NONE)
		S[R->idx[b->reg]] = ny;
	return 1;
}

/* Joins S, from block b, into the entry state of block s; widens at a
 * loop head, but only what a back edge brings beyond what the forward
 * edges do (§5): a register the loop does not change keeps the range
 * its entry gives it, so an outer loop's counter keeps its bounds in an
 * inner loop. 1 if the state moved. */
static int join(struct rf *R, uint32_t b, uint32_t s, const struct iv *S)
{
	struct iv *D = R->in + (size_t)s * R->ng;
	int back = R->head[s] && R->pre[s] <= R->pre[b] && R->post[s] >= R->post[b];
	struct iv *F = R->head[s] ? R->fwd + (size_t)R->hidx[s] * R->ng : NULL;
	if (F && !back) {   /* the forward edges' join, never widened */
		if (!R->freached[s]) {
			memcpy(F, S, R->ng * sizeof *F);
			R->freached[s] = 1;
		} else {
			for (uint32_t t = 0; t < R->ng; t++) {
				F[t].lo = min64(F[t].lo, S[t].lo);
				F[t].hi = max64(F[t].hi, S[t].hi);
			}
		}
	}
	if (!R->reached[s]) {
		memcpy(D, S, R->ng * sizeof *D);
		R->reached[s] = 1;
		return 1;
	}
	int moved = 0;
	for (uint32_t t = 0; t < R->ng; t++) {
		struct iv o = D[t], v = S[t], nv = o;
		nv.lo = min64(o.lo, v.lo);
		nv.hi = max64(o.hi, v.hi);
		if (back && !(R->freached[s] && v.lo >= F[t].lo && v.hi <= F[t].hi)) {
			if (nv.lo < o.lo)
				nv.lo = ity_min(R->ty[t]);
			if (nv.hi > o.hi)
				nv.hi = ity_max(R->ty[t]);
		}
		if (o.lenof != v.lenof)
			nv.lenof = IR_NONE;
		if (o.ltlen != v.ltlen)
			nv.ltlen = IR_NONE;
		/* at most a length on both sides (equal on one, below on the
		 * other: a count down from it), when neither says more */
		nv.lelen = iv_atmost(&o) == iv_atmost(&v) && nv.lenof == IR_NONE && nv.ltlen == IR_NONE
			? iv_atmost(&o) : IR_NONE;
		if (nv.lo != o.lo || nv.hi != o.hi || nv.lenof != o.lenof || nv.ltlen != o.ltlen ||
		    nv.lelen != o.lelen) {
			D[t] = nv;
			moved = 1;
		}
	}
	return moved;
}

/* The blocks with an incoming back edge of a depth-first walk, and the
 * walk's pre- and post-order numbers. */
static void loop_heads(arena *a, const struct ir_func *f, uint8_t *head, uint32_t *pre,
		       uint32_t *post)
{
	uint32_t npre = 0, npost = 0;
	uint32_t nb = f->nblocks;
	uint32_t *stack = arena_alloc(a, nb * sizeof *stack), *next = arena_alloc(a, nb * sizeof *next);
	uint8_t *state = arena_alloc(a, nb);   /* 0 new, 1 on the stack, 2 done */
	uint32_t sp = 0;
	stack[sp++] = 0;
	state[0] = 1;
	pre[0] = npre++;
	while (sp) {
		uint32_t b = stack[sp - 1];
		const struct ir_insn *t = &f->blocks[b].ins[f->blocks[b].n - 1];
		if (next[b] < t->nsucc) {
			uint32_t s = t->succ[next[b]++];
			if (state[s] == 1)
				head[s] = 1;
			else if (state[s] == 0) {
				state[s] = 1;
				pre[s] = npre++;
				stack[sp++] = s;
			}
			continue;
		}
		state[b] = 2;
		post[b] = npost++;
		sp--;
	}
}

/* The comparison a cbr at the end of bb branches on, when its operands
 * were not written between it and the branch; NULL otherwise. */
static const struct ir_insn *branch_cmp(const struct ir_block *bb)
{
	const struct ir_insn *t = &bb->ins[bb->n - 1];
	if (t->op != IR_CBR || t->a[0].kind != IRO_REG)
		return NULL;
	uint32_t c = t->a[0].reg, j = bb->n - 1;
	while (j-- > 0 && bb->ins[j].dst != c)
		;
	if (j == UINT32_MAX || !(ir_op_flags(bb->ins[j].op) & IR_CMP))
		return NULL;
	const struct ir_insn *cmp = &bb->ins[j];
	for (uint32_t k = j + 1; k + 1 < bb->n; k++)
		for (uint32_t o = 0; o < cmp->n; o++)
			if (cmp->a[o].kind == IRO_REG && bb->ins[k].dst == cmp->a[o].reg)
				return NULL;
	return cmp;
}

static const char *iv_str(const struct iv *v, char *buf, size_t n)
{
	if (!v->ok || v->hi >= IV_BIG || v->lo <= -IV_BIG)
		snprintf(buf, n, "unknown");
	else if (v->lo == v->hi)
		snprintf(buf, n, "%lld", (long long)v->lo);
	else
		snprintf(buf, n, "%lld..=%lld", (long long)v->lo, (long long)v->hi);
	return buf;
}

/* "buf[i]" -> base "buf", index "i"; 0 if the text is no indexing. */
static int split_index(const char *t, char *base, char *idx, size_t n)
{
	size_t len = strlen(t);
	if (len < 3 || t[len - 1] != ']')
		return 0;
	int depth = 0;
	for (size_t k = len; k-- > 0;) {
		if (t[k] == ']')
			depth++;
		else if (t[k] == '[' && --depth == 0) {
			if (k == 0)
				return 0;
			snprintf(base, n, "%.*s", (int)k, t);
			snprintf(idx, n, "%.*s", (int)(len - k - 2), t + k + 1);
			return 1;
		}
	}
	return 0;
}

/* The reason a check remains (§5). A check_le is the start of a slice
 * against its end (start) or the end against the length. */
static const char *reason(struct ir_program *ir, const struct ir_insn *in, const struct iv *x,
			  const struct iv *y, int start)
{
	char text[64], base[64], idx[64], a[64], b[64], tb[128], out[512];
	span_text(in->sp, text, sizeof text);
	struct ity t = ity_of(in->ty);
	const char *tn = in->ty ? type_str(in->ty, tb, sizeof tb) : "?";
	if (in->aux == IRT_STACK) {  /* docs/stacks.md §7 */
		if (in->name)  /* a sequential array's max = in bytes (docs/enums.md §7) */
			snprintf(out, sizeof out, "the byte length at '%s' is not proven to leave room "
				 "for the variant below its max = %s (length %s, at most %s)", text, in->name,
				 iv_str(x, a, sizeof a), iv_str(y, b, sizeof b));
		else if (in->op == IR_CHECK_LT)
			snprintf(out, sizeof out, "the length at '%s' is not proven below its max = %s "
				 "(length %s)", text, iv_str(y, b, sizeof b), iv_str(x, a, sizeof a));
		else
			snprintf(out, sizeof out, "the top after '%s' is not proven within its data "
				 "stack (top %s, limit %s)", text, iv_str(x, a, sizeof a),
				 iv_str(y, b, sizeof b));
		return arena_strndup(&ir->a, out, strlen(out));
	}
	switch (in->op) {
	case IR_CHECK_LT:
		if (!split_index(text, base, idx, sizeof base)) {
			snprintf(base, sizeof base, "%s", text);
			snprintf(idx, sizeof idx, "?");
		}
		snprintf(out, sizeof out, "index '%s' of '%s' is not proven in bounds (index %s, length %s)",
			 idx, base, iv_str(x, a, sizeof a), iv_str(y, b, sizeof b));
		break;
	case IR_CHECK_LE:
		if (start)
			snprintf(out, sizeof out, "the start of slice '%s' is not proven to be at most its "
				 "end (start %s, end %s)", text, iv_str(x, a, sizeof a), iv_str(y, b, sizeof b));
		else
			snprintf(out, sizeof out, "the end of slice '%s' is not proven to be within the "
				 "length (end %s, length %s)", text, iv_str(x, a, sizeof a),
				 iv_str(y, b, sizeof b));
		break;
	case IR_CHECK_ADD: case IR_CHECK_SUB: case IR_CHECK_MUL:
		snprintf(out, sizeof out, "'%s' is not proven to fit %s (operands %s and %s)", text, tn,
			 iv_str(x, a, sizeof a), iv_str(y, b, sizeof b));
		break;
	case IR_CHECK_NEG:
		snprintf(out, sizeof out, "'%s' is not proven to fit %s (operand %s)", text, tn,
			 iv_str(x, a, sizeof a));
		break;
	case IR_CHECK_DIV:
		if (!y->ok || (y->lo <= 0 && y->hi >= 0))
			snprintf(out, sizeof out, "'%s' is not proven free of a zero divisor (divisor %s)",
				 text, iv_str(y, b, sizeof b));
		else
			snprintf(out, sizeof out, "'%s' is not proven free of overflow (MIN / -1) "
				 "(dividend %s, divisor %s)", text, iv_str(x, a, sizeof a),
				 iv_str(y, b, sizeof b));
		break;
	default:
		snprintf(out, sizeof out, "'%s' is not proven to shift by less than %d (amount %s)", text,
			 t.ok ? t.bits : 0, iv_str(x, a, sizeof a));
		break;
	}
	return arena_strndup(&ir->a, out, strlen(out));
}

static void record(struct ir_program *ir, struct ir_func *f, const struct ir_insn *in,
		   const struct iv *x, const struct iv *y, int start)
{
	ir->checks = grow(&ir->a, ir->checks, ir->nchecks, &ir->capchecks, sizeof *ir->checks);
	struct ir_check *c = &ir->checks[ir->nchecks++];
	c->f = f;
	c->op = in->op;
	c->reason = in->aux;
	c->sp = in->sp;
	c->why = reason(ir, in, x, y, start);
}

/* Does instruction i of bb, in state S before it, compute the exact
 * value of its operation: an add, sub or mul whose exact interval fits
 * its type (or right after the check on its operands, which traps
 * otherwise), a cast of a value its result type holds? */
static int exact_value(const struct rf *R, const struct iv *S, const struct ir_block *bb, uint32_t i)
{
	const struct ir_insn *in = &bb->ins[i];
	const struct ir_func *f = R->f;
	if (in->dst == IR_NONE || in->dst >= f->nregs || R->idx[in->dst] == IR_NONE)
		return 0;
	struct ity it = R->ty[R->idx[in->dst]];
	struct iv x = bounded(opiv(R, S, in, 0));
	struct iv y = bounded(opiv(R, S, in, 1));
	int64_t lo = 0, hi = 0;
	switch (in->op) {
	case IR_COPY:
		return 1;
	case IR_ADD: case IR_SUB: case IR_MUL: {
		const struct ir_insn *prev = i ? &bb->ins[i - 1] : NULL;
		if (prev && (prev->op == IR_CHECK_ADD || prev->op == IR_CHECK_SUB || prev->op == IR_CHECK_MUL) &&
		    check_arith(prev->op) == in->op && same_opnds(prev, in))
			return 1;
		return exact(in->op, &x, &y, &lo, &hi) && lo >= ity_min(it) && hi <= ity_max(it);
	}
	case IR_CAST: {
		const struct type *st = in->a[0].kind == IRO_REG ? reg_ty(f, in->a[0].reg) : NULL;
		if (!st || !tracked_ity(st).ok)
			return 0;
		return x.ok && x.lo >= ity_min(it) && x.hi <= ity_max(it);
	}
	default:
		return 0;
	}
}

/* On a host, `check_le a, b` (`check_lt`) where b is `add a, c` earlier in
 * the block, c >= 0 (c >= 1), a not written since, and that add exact in
 * the state before it (it cannot wrap): b = a + c, so the check passes
 * (`&s[i..i + 8]`'s start against its end). */
static int sum_proven(struct rf *R, uint32_t b, const struct ir_block *bb, uint32_t i)
{
	const struct ir_insn *in = &bb->ins[i];
	if (!target_is_host || (in->op != IR_CHECK_LE && in->op != IR_CHECK_LT) || in->n != 2 ||
	    in->a[0].kind != IRO_REG || in->a[1].kind != IRO_REG)
		return 0;
	uint32_t x = in->a[0].reg, y = in->a[1].reg, j = i;
	while (j-- > 0 && bb->ins[j].dst != y)
		;
	if (j == UINT32_MAX)
		return 0;
	const struct ir_insn *d = &bb->ins[j];
	int k = d->n == 2 && d->a[0].kind == IRO_REG && d->a[0].reg == x ? 1
		: d->n == 2 && d->a[1].kind == IRO_REG && d->a[1].reg == x ? 0 : -1;
	if (d->op != IR_ADD || k < 0 || d->a[k].kind != IRO_IMM ||
	    d->a[k].imm < (in->op == IR_CHECK_LT ? 1 : 0) || d->a[k].imm > (INT64_C(1) << 40))
		return 0;
	for (uint32_t q = j + 1; q < i; q++)
		if (bb->ins[q].dst == x)
			return 0;
	uint32_t nt = R->nt ? R->nt : 1;
	arena a = {0};
	struct iv *S = arena_alloc(&a, nt * sizeof *S);
	enter_block(R, S, b);   /* the same block: men stays what it is */
	int live = 1;
	for (uint32_t q = 0; q < j && live; q++)
		live = step(R, S, bb, q);
	int ok = live && exact_value(R, S, bb, j);
	arena_free(&a);
	return ok;
}

/* The registers only one block names, which writes them before it reads
 * them: what they hold never crosses into a block. */
static uint8_t *one_block(arena *a, const struct ir_func *f)
{
	uint8_t *local = arena_alloc(a, f->nregs ? f->nregs : 1);
	uint32_t *at = arena_alloc(a, (f->nregs ? f->nregs : 1) * sizeof *at);
	for (uint32_t r = 0; r < f->nregs; r++) {
		local[r] = r >= f->nparams;
		at[r] = IR_NONE;
	}
	for (uint32_t b = 0; b < f->nblocks; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			for (uint32_t k = 0; k <= in->n; k++) {
				uint32_t r = k == in->n ? in->sret : in->a[k].kind == IRO_REG ? in->a[k].reg : IR_NONE;
				if (r < f->nregs && at[r] != b)
					local[r] = 0;
			}
			if (in->dst < f->nregs) {
				if (at[in->dst] != IR_NONE && at[in->dst] != b)
					local[in->dst] = 0;
				at[in->dst] = b;
			}
		}
	return local;
}

static void check_func(struct ir_program *ir, struct ir_func *f, arena *a, struct rf *R, int quiet)
{
	uint32_t nb = f->nblocks;
	int analyse = quiet == 2;
	memset(R, 0, sizeof *R);
	R->quiet = quiet != 0;
	R->analyse = analyse;
	R->ir = ir;
	R->f = f;
	R->idx = arena_alloc(a, (f->nregs ? f->nregs : 1) * sizeof *R->idx);
	R->ty = arena_alloc(a, (f->nregs ? 2 * f->nregs : 1) * sizeof *R->ty);
	R->slice = arena_alloc(a, f->nregs ? f->nregs : 1);
	R->lidx = arena_alloc(a, (f->nregs ? f->nregs : 1) * sizeof *R->lidx);
	for (uint32_t r = 0; r < f->nregs; r++)
		R->lidx[r] = IR_NONE;
	uint32_t nchk = 0;
	for (uint32_t b = 0; b < nb; b++)
		for (uint32_t i = 0; i < f->blocks[b].n; i++)
			nchk += (ir_op_flags(f->blocks[b].ins[i].op) & IR_CHECK) != 0;
	R->total = nchk;
	if (!nchk && !R->analyse)
		return;
	uint8_t *local = one_block(a, f);
	for (uint32_t r = 0; r < f->nregs; r++) {
		const struct type *t = f->regs[r].ty;
		R->idx[r] = IR_NONE;
		if (!local[r] && tracked_ity(t).ok) {
			R->ty[R->nt] = tracked_ity(t);
			R->idx[r] = R->nt++;
		}
		R->slice[r] = t && t->kind == TY_REF && t->a && t->a->kind == TY_ARRAY &&
			      t->a->sub == ARR_FROZEN;
	}
	/* On a host, a capacity array's length is a fact like a slice's
	 * while nothing that may change it runs (§5.1). */
	R->cap = arena_alloc(a, f->nregs ? f->nregs : 1);
	R->caps = arena_alloc(a, (f->nregs ? f->nregs : 1) * sizeof *R->caps);
	if (target_is_host) {
		opt_roots_build(a, ir, f, &R->roots);
		for (uint32_t r = 0; r < f->nregs; r++) {
			const struct type *t = f->regs[r].ty;
			if (t && t->kind == TY_REF && t->a && t->a->kind == TY_ARRAY && t->a->sub == ARR_CAP &&
			    opt_roots_stable(&R->roots, r)) {
				R->slice[r] = R->cap[r] = 1;
				R->caps[R->ncap++] = r;
			}
		}
	}
	/* On a host, each slice's length is tracked too (what a check on one
	 * len of it found holds for the next len of it, §5). The registers one
	 * block alone reads and writes come last: no state at a block's entry
	 * holds them. What is past OPT_RANGE_MAX_CELLS goes without one too,
	 * so a large function keeps more checks and still builds. */
	for (int inner = 0; inner < 2; inner++) {
		for (uint32_t r = 0; r < f->nregs; r++) {
			struct ity it = tracked_ity(f->regs[r].ty);
			if (inner && local[r] && it.ok) {
				R->ty[R->nt] = it;
				R->idx[r] = R->nt++;
			}
			if (target_is_host && R->slice[r] && local[r] == inner) {
				R->ty[R->nt].ok = 1;
				R->ty[R->nt].bits = TARGET_USIZE_BITS;
				R->ty[R->nt].sgn = 0;
				R->lidx[r] = R->nt++;
			}
		}
		if (!inner)
			R->ng = R->nt;
	}
	if ((uint64_t)nb * R->ng > OPT_RANGE_MAX_CELLS)
		R->ng = OPT_RANGE_MAX_CELLS / nb;
	if (analyse && (uint64_t)nb * R->nt > OPT_RANGE_MAX_CELLS)
		return;   /* end holds every index of every block */
	uint32_t nt = R->nt ? R->nt : 1;
	uint32_t ng = R->ng;
	R->men = arena_alloc(a, nt * sizeof *R->men);
	R->stamp = arena_alloc(a, nt * sizeof *R->stamp);
	memset(R->stamp, 0, nt * sizeof *R->stamp);
	R->in = arena_alloc(a, ((size_t)nb * ng + 1) * sizeof *R->in);
	R->reached = arena_alloc(a, nb);
	R->head = arena_alloc(a, nb);
	R->pending = arena_alloc(a, nb);
	struct iv *S = arena_alloc(a, nt * sizeof *S), *E = arena_alloc(a, nt * sizeof *E);
	R->pre = arena_alloc(a, nb * sizeof *R->pre);
	R->post = arena_alloc(a, nb * sizeof *R->post);
	R->hidx = arena_alloc(a, nb * sizeof *R->hidx);
	R->freached = arena_alloc(a, nb);
	loop_heads(a, f, R->head, R->pre, R->post);
	uint32_t nh = 0;
	for (uint32_t b = 0; b < nb; b++)
		if (R->head[b])
			R->hidx[b] = nh++;
	R->fwd = arena_alloc(a, ((size_t)nh * ng + 1) * sizeof *R->fwd);
	for (uint32_t t = 0; t < ng; t++)
		R->in[t] = iv_full(R->ty[t]);
	R->reached[0] = 1;
	R->pending[0] = 1;
	for (;;) {
		uint32_t b = 0;
		while (b < nb && !R->pending[b])
			b++;
		if (b == nb)
			break;
		R->pending[b] = 0;
		const struct ir_block *bb = &f->blocks[b];
		enter_block(R, S, b);
		int live = 1;
		for (uint32_t i = 0; i + 1 < bb->n && live; i++)
			live = step(R, S, bb, i);
		if (!live)
			continue;
		const struct ir_insn *t = &bb->ins[bb->n - 1];
		const struct ir_insn *cmp = branch_cmp(bb);
		for (uint32_t k = 0; k < t->nsucc; k++) {
			copy_state(R, E, S);
			if (cmp && !refine(R, E, k == 0 ? cmp->op : negate(cmp->op), cmp))
				continue;
			if (cmp)
				for (uint32_t o = 0; o < 2; o++)
					narrow_source(R, E, bb, (uint32_t)(cmp - bb->ins), &cmp->a[o]);
			if (join(R, b, t->succ[k], E))
				R->pending[t->succ[k]] = 1;
		}
	}
	if (analyse) {
		R->exact = arena_alloc(a, nb * sizeof *R->exact);
		R->end = arena_alloc(a, (size_t)nb * nt * sizeof *R->end);
		R->ended = arena_alloc(a, nb);
	}
	/* Decide every check in the state before it. */
	for (uint32_t b = 0; b < nb; b++) {
		struct ir_block *bb = &f->blocks[b];
		int live = R->reached[b];
		if (live)
			enter_block(R, S, b);
		if (analyse) {
			R->exact[b] = arena_alloc(a, ((bb->n + 63) / 64 + 1) * sizeof **R->exact);
			for (uint32_t i = 0; i + 1 < bb->n && live; i++) {
				if (exact_value(R, S, bb, i))
					R->exact[b][i / 64] |= UINT64_C(1) << (i % 64);
				live = step(R, S, bb, i);
			}
			if (live) {
				struct iv *D = R->end + (size_t)b * nt;
				for (uint32_t t = ng; t < R->nt; t++)
					D[t] = iv_full(R->ty[t]);
				copy_state(R, D, S);
				R->ended[b] = 1;
			}
			continue;
		}
		for (uint32_t i = 0; i + 1 < bb->n; i++) {
			struct ir_insn *in = &bb->ins[i];
			if (ir_op_flags(in->op) & IR_CHECK) {
				struct iv x = iv_none(), y = iv_none();
				if (live) {
					x = bounded(opiv(R, S, in, 0));
					y = opiv(R, S, in, 1);
				}
				if (live && !proven(in, &x, &y) && !sum_proven(R, b, bb, i)) {
					/* Lowering checks a slice's start against its end, then
					 * the end against the length. */
					const struct ir_insn *nx = &bb->ins[i + 1];
					int start = in->op == IR_CHECK_LE && nx->op == IR_CHECK_LE &&
						    nx->a[0].kind == in->a[1].kind && nx->a[0].reg == in->a[1].reg &&
						    nx->a[0].imm == in->a[1].imm;
					if (!R->quiet)
						record(ir, f, in, &x, &y, start);
					live = step(R, S, bb, i);
					continue;
				}
				R->removed++;
				live = live && step(R, S, bb, i);
				in->op = DEAD_OP;
				continue;
			}
			if (live)
				live = step(R, S, bb, i);
		}
	}
	if (R->removed) {
		compact(f);
		dce(a, f);  /* the lengths and casts only a deleted check read */
	}
}

struct opt_ranges {
	struct rf R;
};

struct opt_ranges *opt_ranges_build(struct ir_program *ir, struct ir_func *f, arena *a)
{
	struct opt_ranges *g = arena_alloc(a, sizeof *g);
	check_func(ir, f, a, &g->R, 2);
	return g->R.exact ? g : NULL;   /* NULL: over OPT_RANGE_MAX_CELLS */
}

int opt_ranges_exact(const struct opt_ranges *g, uint32_t b, uint32_t i)
{
	if (!g || b >= g->R.f->nblocks || !g->R.exact[b] || i + 1 >= g->R.f->blocks[b].n)
		return 0;
	return (g->R.exact[b][i / 64] >> (i % 64)) & 1;
}

int opt_ranges_at(const struct opt_ranges *g, uint32_t b, uint32_t i, uint32_t r, int64_t *lo,
		  int64_t *hi)
{
	if (!g || b >= g->R.f->nblocks || !g->R.reached[b] || r >= g->R.f->nregs ||
	    g->R.idx[r] == IR_NONE || i >= g->R.f->blocks[b].n)
		return 0;
	uint32_t nt = g->R.nt ? g->R.nt : 1;
	arena a = {0};
	struct iv *S = arena_alloc(&a, nt * sizeof *S);
	struct rf R = g->R;   /* with a list of its own */
	R.men = arena_alloc(&a, nt * sizeof *R.men);
	R.stamp = arena_alloc(&a, nt * sizeof *R.stamp);
	memset(R.stamp, 0, nt * sizeof *R.stamp);
	R.turn = 0;
	for (uint32_t t = R.ng; t < R.nt; t++)
		S[t] = iv_full(R.ty[t]);
	enter_block(&R, S, b);
	int live = 1;
	for (uint32_t k = 0; k < i && live; k++)
		live = step(&R, S, &R.f->blocks[b], k);
	struct iv v = bounded(S[g->R.idx[r]]);
	arena_free(&a);
	if (!live || !v.ok)
		return 0;
	*lo = v.lo;
	*hi = v.hi;
	return 1;
}

int opt_ranges_end(const struct opt_ranges *g, uint32_t b, uint32_t r, int64_t *lo, int64_t *hi)
{
	if (!g || b >= g->R.f->nblocks || !g->R.ended[b] || r >= g->R.f->nregs ||
	    g->R.idx[r] == IR_NONE)
		return 0;
	struct iv v = bounded(g->R.end[(size_t)b * (g->R.nt ? g->R.nt : 1) + g->R.idx[r]]);
	if (!v.ok)
		return 0;
	*lo = v.lo;
	*hi = v.hi;
	return 1;
}

int pass_checks(struct ir_program *ir)
{
	uint32_t total = 0, removed = 0;
	ir->nchecks = 0;
	opt_mark_nolenw(ir);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (!(f->flags & IRF_LOWERED))
			continue;
		arena a = {0};
		struct rf R;
		check_func(ir, f, &a, &R, 0);
		total += R.total;
		removed += R.removed;
		arena_free(&a);
	}
	uint32_t left = total - removed;
	vlog(ir, "checks: removed %u of %u %s; %u %s\n", removed, total,
	     plural(total, "check", "checks"), left, plural(left, "remains", "remain"));
	return 0;
}

/* §5's analysis again on one function, after opt = "speed"'s clean-up in
 * a backend (src/opt_speed.c: one value computed once in a block, so the
 * facts a check gives reach the copies that recomputed its operands):
 * deletes what it proves now, records nothing (ir->checks stays what
 * pass_checks left, which gyr size --checks prints). */
void opt_checks_again(struct ir_program *ir, struct ir_func *f)
{
	if (!(f->flags & IRF_LOWERED))
		return;
	arena a = {0};
	struct rf R;
	check_func(ir, f, &a, &R, 1);
	arena_free(&a);
}

/* ---- 7. pass_checkfree --------------------------------------------------------- */

static const char *kind_word(int reason)
{
	switch (reason) {
	case IRT_BOUNDS: return "bounds";
	case IRT_OVERFLOW: return "overflow";
	case IRT_DIV_ZERO: return "division";
	case IRT_SHIFT: return "shift";
	case IRT_STACK: return "data-stack";
	default: return ir_trap_name(reason);
	}
}

int pass_checkfree(struct ir_program *ir)
{
	int errors = 0;
	uint32_t kernels = 0, refused = 0;
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		if (!(f->flags & IRF_CHECKFREE))
			continue;
		kernels++;
		int bad = 0;
		for (uint32_t k = 0; k < ir->nchecks; k++) {
			const struct ir_check *c = &ir->checks[k];
			if (c->f != f)
				continue;
			const char *w = kind_word(c->reason);
			error_at(c->sp, "#[checkfree] fn %s still has a%s %s check: %s", f->name,
				 w[0] == 'o' ? "n" : "", w, c->why);
			errors++;
			bad = 1;
		}
		refused += bad;
	}
	vlog(ir, "checkfree: %u #[checkfree] %s, %u refused\n", kernels,
	     plural(kernels, "function", "functions"), refused);
	return errors;
}

/* ---- 8. reports ------------------------------------------------------------------ */

/* The base name of an IR function: sum<u8> -> sum, first[flash] -> first. */
static size_t base_len(const char *name)
{
	return strcspn(name, "<[");
}

static void print_chain(const struct ir_program *ir, uint32_t target, const uint32_t *parent,
			const span *at, FILE *out)
{
	uint32_t n = 0;
	uint32_t chain[IR_MAX_FUNCS];
	for (uint32_t i = target; i != IR_NONE && n < IR_MAX_FUNCS; i = parent[i])
		chain[n++] = i;
	fprintf(out, "%s is kept alive by:\n", ir->funcs[target]->name);
	char d[128];
	entry_desc(ir->funcs[chain[n - 1]], d, sizeof d);
	fprintf(out, "  %s (entry point: %s)\n", ir->funcs[chain[n - 1]]->name, d);
	for (uint32_t k = n - 1; k-- > 0;) {
		uint32_t line, col;
		span sp = at[chain[k]];
		diag_line_col(sp.file, sp.start, &line, &col);
		fprintf(out, "  -> %s, called at %s:%u:%u\n", ir->funcs[chain[k]]->name,
			diag_file(sp.file)->name, line, col);
	}
	/* a RISC-V part without the A extension (docs/rv32.md §6.5): each
	 * Atomic<T> read-modify-write of FN runs with interrupts masked */
	const struct manifest *m = ir->p ? ir->p->manifest : NULL;
	const struct ir_func *f = ir->funcs[target];
	uint32_t masked = 0;
	for (uint32_t b = 0; m && m->riscv.present && m->riscv.isa.masked && b < f->nblocks; b++)
		for (uint32_t k = 0; k < f->blocks[b].n; k++) {
			const struct ir_insn *in = &f->blocks[b].ins[k];
			masked += in->op == IR_INTRINSIC &&
				  (in->aux == IRI_ATOMIC_ADD || in->aux == IRI_ATOMIC_SUB || in->aux == IRI_ATOMIC_SWAP ||
				   in->aux == IRI_ATOMIC_OR || in->aux == IRI_ATOMIC_AND);
		}
	if (masked)
		fprintf(out, "%s's %u Atomic<T> read-modify-write%s run%s with interrupts masked: the %s has no A "
			"extension (RISCV.atomics = \"masked\")\n", f->name, masked, masked == 1 ? "" : "s",
			masked == 1 ? "s" : "", m->name);
}

int opt_why(const struct ir_program *ir, const char *name, FILE *out)
{
	uint32_t n = ir->nfuncs;
	arena a = {0};
	uint32_t *parent = arena_alloc(&a, (n ? n : 1) * sizeof *parent);
	uint8_t *seen = arena_alloc(&a, n ? n : 1);
	span *at = arena_alloc(&a, (n ? n : 1) * sizeof *at);
	uint32_t *q = arena_alloc(&a, (n ? n : 1) * sizeof *q), qn = 0;
	for (uint32_t i = 0; i < n; i++) {
		ir->funcs[i]->mark = i;
		parent[i] = IR_NONE;
	}
	for (uint32_t i = 0; i < ir->nentries; i++) {
		uint32_t e = ir->entries[i]->mark;
		if (e < n && ir->funcs[e] == ir->entries[i] && !seen[e]) {
			seen[e] = 1;
			q[qn++] = e;
		}
	}
	for (uint32_t h = 0; h < qn; h++) {
		const struct ir_func *g = ir->funcs[q[h]];
		for (uint32_t b = 0; b < g->nblocks; b++)
			for (uint32_t k = 0; k < g->blocks[b].n; k++) {
				const struct ir_insn *in = &g->blocks[b].ins[k];
				if (!has_callee(in))
					continue;
				uint32_t c = in->callee->mark;
				if (c < n && ir->funcs[c] == in->callee && !seen[c]) {
					seen[c] = 1;
					parent[c] = q[h];
					at[c] = in->sp;
					q[qn++] = c;
				}
			}
	}
	int found = 0;
	for (uint32_t i = 0; i < n && !found; i++)
		if (!strcmp(ir->funcs[i]->name, name) && seen[i]) {
			print_chain(ir, i, parent, at, out);
			found = 1;
		}
	for (uint32_t i = 0; i < n && !found; i++)
		for (uint32_t k = 0; k < ir->funcs[i]->nmerged && !found; k++)
			if (!strcmp(ir->funcs[i]->merged[k], name) && seen[i]) {
				fprintf(out, "%s was merged into %s (the same machine code)\n", name,
					ir->funcs[i]->name);
				print_chain(ir, i, parent, at, out);
				found = 1;
			}
	size_t nl = strlen(name);
	for (uint32_t i = 0; i < n && !found; i++)
		if (seen[i] && is_instance(ir->funcs[i]) && base_len(ir->funcs[i]->name) == nl &&
		    !strncmp(ir->funcs[i]->name, name, nl))
			for (uint32_t j = i; j < n; j++)
				if (seen[j] && is_instance(ir->funcs[j]) &&
				    base_len(ir->funcs[j]->name) == nl &&
				    !strncmp(ir->funcs[j]->name, name, nl)) {
					print_chain(ir, j, parent, at, out);
					found = 1;
				}
	arena_free(&a);
	if (found)
		return 0;
	/* Not kept: is it a function of the program at all? */
	const struct program *p = ir->p;
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; k < root->n; k++) {
				const struct node *x = root->list[k];
				if (x->kind != N_FN || !x->name)
					continue;
				char q2[512];
				snprintf(q2, sizeof q2, "%s%s%s", is_root(p->mods[i]) ? "" : p->mods[i]->name,
					 is_root(p->mods[i]) ? "" : ".", x->name);
				size_t bl = base_len(name);
				if (strlen(q2) == bl && !strncmp(q2, name, bl)) {
					fprintf(out, "'%s' is not kept: no entry point reaches it\n", name);
					return 0;
				}
			}
		}
	return -1;
}

void opt_why_inlined(const struct ir_program *ir, const char *name, FILE *out)
{
	size_t nl = strlen(name);
	for (uint32_t i = 0; i < ir->ninlined; i++) {
		const struct ir_inlined *r = &ir->inlined[i];
		int hit = !strcmp(r->name, name) ||
			  (is_instance(r->fn) && base_len(r->name) == nl && !strncmp(r->name, name, nl));
		for (uint32_t k = 0; k < r->fn->nmerged && !hit; k++)
			hit = !strcmp(r->fn->merged[k], name);
		if (!hit)
			continue;
		fprintf(out, "%s has no code of its own: pass inline copied it into ", r->name);
		for (uint32_t k = 0; k < r->ninto; k++)
			fprintf(out, "%s%s", k ? (k + 1 == r->ninto ? " and " : ", ") : "", r->into[k]);
		fprintf(out, "\n");
	}
}

struct check_ref {
	const struct ir_check *c;
	uint32_t i;            /* the order it was recorded in, for ties */
};

static int check_order(const void *pa, const void *pb)
{
	const struct check_ref *x = pa, *y = pb;
	const struct ir_check *a = x->c, *b = y->c;
	if (a->sp.file != b->sp.file)
		return a->sp.file < b->sp.file ? -1 : 1;
	if (a->sp.start != b->sp.start)
		return a->sp.start < b->sp.start ? -1 : 1;
	int d = strcmp(a->f->name, b->f->name);
	if (d)
		return d;
	return x->i < y->i ? -1 : x->i > y->i;
}

void opt_print_checks(const struct ir_program *ir, FILE *out)
{
	arena a = {0};
	uint32_t n = ir->nchecks;
	struct check_ref *c = arena_alloc(&a, (n ? n : 1) * sizeof *c);
	for (uint32_t i = 0; i < n; i++) {
		c[i].c = &ir->checks[i];
		c[i].i = i;
	}
	if (n)
		qsort(c, n, sizeof *c, check_order);
	for (uint32_t i = 0; i < n; i++) {
		const struct ir_check *k = c[i].c;
		uint32_t line, col;
		diag_line_col(k->sp.file, k->sp.start, &line, &col);
		fprintf(out, "%s:%u:%u: %s check in fn %s: %s\n", diag_file(k->sp.file)->name, line,
			col, kind_word(k->reason), k->f->name, k->why);
	}
	fprintf(out, "%u %s\n", n, n == 1 ? "check remains" : "checks remain");
	arena_free(&a);
}

/* gyr size --traps (docs/passes.md §7): the trap sites, from the IR. */
static int site_order(const void *pa, const void *pb)
{
	const struct opt_site *a = pa, *b = pb;
	if (a->sp.file != b->sp.file)
		return a->sp.file < b->sp.file ? -1 : 1;
	if (a->sp.start != b->sp.start)
		return a->sp.start < b->sp.start ? -1 : 1;
	int d = strcmp(a->fn, b->fn);
	if (d)
		return d;
	return a->i < b->i ? -1 : a->i > b->i;
}

static void add_site(struct opt_sites *s, arena *a, struct opt_site x)
{
	if (s->n == s->cap) {  /* doubles in a */
		uint32_t c = s->cap ? s->cap * 2 : 32;
		struct opt_site *w = arena_alloc(a, c * sizeof *w);
		if (s->n)
			memcpy(w, s->v, s->n * sizeof *w);
		s->v = w;
		s->cap = c;
	}
	x.i = s->n;
	s->v[s->n++] = x;
}

/* blocks: the .block() intrinsics; else the checks and traps. */
static void find_sites(const struct ir_program *ir, int blocks, arena *a, struct opt_sites *s)
{
	for (uint32_t f = 0; f < ir->nfuncs; f++) {
		const struct ir_func *fn = ir->funcs[f];
		for (uint32_t b = 0; b < fn->nblocks; b++)
			for (uint32_t k = 0; k < fn->blocks[b].n; k++) {
				const struct ir_insn *in = &fn->blocks[b].ins[k];
				int trap = (ir_op_flags(in->op) & IR_CHECK) || in->op == IR_TRAP;
				int block = in->op == IR_INTRINSIC && in->aux == IRI_BLOCK;
				if (blocks ? block : trap)
					add_site(s, a, (struct opt_site){fn->name, in->sp,
									  blocks ? -1 : in->aux, 0});
			}
	}
}

void opt_block_sites(const struct ir_program *ir, arena *a, struct opt_sites *out)
{
	find_sites(ir, 1, a, out);
}

void opt_print_traps(const struct ir_program *ir, const struct opt_sites *blocks, FILE *out)
{
	arena a = {0};
	struct opt_sites s = {0};
	uint32_t nb = 0, per[IRT__COUNT] = {0};
	find_sites(ir, 0, &a, &s);
	for (uint32_t i = 0; blocks && i < blocks->n; i++)
		add_site(&s, &a, blocks->v[i]);
	if (s.n)
		qsort(s.v, s.n, sizeof *s.v, site_order);
	for (uint32_t i = 0; i < s.n; i++) {
		const struct opt_site *x = &s.v[i];
		uint32_t line, col;
		diag_line_col(x->sp.file, x->sp.start, &line, &col);
		fprintf(out, "%s:%u:%u: ", diag_file(x->sp.file)->name, line, col);
		if (x->reason < 0) {
			fprintf(out, ".block() in fn %s: spins on the spot\n", x->fn);
			nb++;
		} else {
			fprintf(out, "%s trap in fn %s\n", ir_trap_name(x->reason), x->fn);
			per[x->reason]++;
		}
	}
	fprintf(out, "%u trap site%s", s.n - nb, s.n - nb == 1 ? "" : "s");
	const char *sep = ": ";
	for (int r = 0; r < IRT__COUNT; r++)
		if (per[r]) {
			fprintf(out, "%s%u %s", sep, per[r], ir_trap_name(r));
			sep = ", ";
		}
	fprintf(out, "; %u .block() site%s\n", nb, nb == 1 ? "" : "s");
	arena_free(&a);
}
