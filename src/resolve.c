/* Pass 2 of name resolution: signatures and bodies. Every module has
 * declared its items and bound its imports (module.c), so lookups here see
 * the whole program regardless of declaration order. */

#include "resolve.h"
#include "shader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct local {
	const char *name;
	struct decl *d;
};

#define RESOLVE_MAX_LOCALS 4096  /* names in scope at once, all blocks */
#define RESOLVE_MAX_LFN 64       /* local fns nested in each other's bodies */

struct resolver {
	struct program *p;
	struct module *mod;
	struct src_file *file;
	struct local locals[RESOLVE_MAX_LOCALS];  /* innermost last */
	uint32_t n;
	int full;              /* the limit was hit (reported once) */
	const char *underscore;
	struct decl *locals_seen;  /* the item's let/var/pattern names, last first */
	struct module *dev;    /* the device prelude: the one hal.devices.NAME loaded */
	/* The names of the local fns whose bodies are being resolved, innermost
	 * last: a body cannot see its own name, and a use of it there is a
	 * recursion, which a local fn cannot do (docs/concept.md). */
	const char *lfn[RESOLVE_MAX_LFN];
	uint32_t nlfn;
};

static const char *const attr_names[ATTR__COUNT] = {
#define X(name, s) s,
	ATTR_NAMES(X)
#undef X
};

static void expr(struct resolver *r, struct node *x);
static void struct_update(struct resolver *r, struct node *x);

/* ---- scopes -------------------------------------------------------------- */

static struct decl *lookup(struct resolver *r, const char *name)
{
	for (uint32_t i = r->n; i-- > 0;)
		if (r->locals[i].name == name)
			return r->locals[i].d;
	struct decl *d = symtab_get(&r->file->imports, name);
	if (d)
		return d->target;
	if ((d = symtab_get(&r->mod->items, name)) != NULL)
		return d->kind == DK_IMPORT && d->target ? d->target : d;
	if ((d = symtab_get(&r->p->builtins, name)) != NULL)
		return d;
	/* The device prelude (docs/manifest.md §1): a name nothing else
	 * defines is the device's public item of that name. */
	if (r->dev && r->dev != r->mod && (d = symtab_get(&r->dev->items, name)) != NULL && d->pub)
		return d->kind == DK_IMPORT && d->target ? d->target : d;
	return NULL;
}

/* Declares a local. Names in locals[base..n) are the same binding group (a
 * parameter list, one pattern), where a repeat is an error. */
static struct decl *declare_local(struct resolver *r, enum decl_kind k, const char *name,
				  span sp, struct node *node, uint32_t base)
{
	if (!name || name == r->underscore)
		return NULL;
	struct decl *imp = symtab_get(&r->file->imports, name);
	if (imp) {
		error_at(sp, "'%s' shadows an imported name; give the local another name", name);
		note_at(imp->sp, "'%s' is imported here", name);
	}
	for (uint32_t i = base; i < r->n; i++) {
		if (r->locals[i].name == name) {
			resolve_dup(name, sp, r->locals[i].d->sp);
			break;
		}
	}
	struct decl *d = arena_alloc(&r->p->a, sizeof *d);
	d->kind = k;
	d->name = name;
	d->sp = sp;
	d->node = node;
	d->mod = r->mod;
	if (r->n == RESOLVE_MAX_LOCALS) {
		if (!r->full)
			error_at(sp, "too many names in scope at once (limit %d)", RESOLVE_MAX_LOCALS);
		r->full = 1;
		return d;
	}
	r->locals[r->n++] = (struct local){name, d};
	if (k == DK_LOCAL) {
		d->next_local = r->locals_seen;
		r->locals_seen = d;
	}
	return d;
}

/* A block written without parameters, { it > 0 }, takes its one
 * parameter as `it`: the resolver gives it an IDENT flagged implicit,
 * which the type checker drops again when the block's function type
 * takes no parameter or several. */
static void implicit_it(struct resolver *r, struct node *tb)
{
	struct node *it = arena_alloc(&r->p->a, sizeof *it);
	memset(it, 0, sizeof *it);
	it->kind = N_IDENT;
	it->flags = NF_IMPLICIT;
	it->name = intern_cstr(&r->p->names, "it");
	it->sp = (span){tb->sp.file, tb->sp.start, tb->sp.start + 1};
	it->nsp = it->sp;
	tb->list = arena_alloc(&r->p->a, sizeof *tb->list);
	tb->list[0] = it;
	tb->n = 1;
}

/* ---- names --------------------------------------------------------------- */

static void ident(struct resolver *r, struct node *x)
{
	if (x->name == r->underscore)
		return;
	x->decl = lookup(r, x->name);
	int rec = 0;
	for (uint32_t i = 0; !x->decl && i < r->nlfn && i < RESOLVE_MAX_LFN; i++)
		rec |= r->lfn[i] == x->name;
	if (!x->decl && rec)
		error_at(x->sp, "local fn '%s' cannot call itself: a local fn is expanded where it "
			 "is called, so it cannot recurse; declare it at the top level of the module "
			 "with #[recursive(max_depth = N)]", x->name);
	else if (!x->decl)
		error_at(x->sp, "'%s' is not defined", x->name);
	else
		x->decl->used = 1;
}

/* The unused-binding warning, once per binding of the source (not per
 * instance of a generic), at the end of the item that declares it: a
 * let/var name, a pattern's name (match, if let, while let, select) or a
 * for loop's that no expression names. An assignment counts as a use:
 * references are transparent, so `r = v` may write through r, which the
 * resolver cannot tell. Exempt: names starting with '_', parameters (of
 * fns and blocks), and the files the compiler writes itself (shader
 * engines' sources, the test harness), whose names start with '<' or
 * '('. */
static void unused_locals(struct resolver *r)
{
	struct decl *rev = NULL;
	while (r->locals_seen) {
		struct decl *d = r->locals_seen;
		r->locals_seen = d->next_local;
		d->next_local = rev;
		rev = d;
	}
	for (struct decl *d = rev; d; d = d->next_local) {
		if (d->used || d->name[0] == '_')
			continue;
		const struct source_file *f = diag_file(d->sp.file);
		if (!f || !f->name || f->name[0] == '<' || f->name[0] == '(')
			continue;
		warning_at(d->sp, "unused binding '%s'", d->name);
		if (d->node && d->node->kind == N_FIELD_INIT)   /* Point { x } */
			note_at(d->sp, "if this is intentional, write '%s: _'", d->name);
		else
			note_at(d->sp, "if this is intentional, name it '_%s'", d->name);
	}
}

/* a.b where a names a module: b must be an item of it, and pub unless the
 * access is from inside that module. */
static void member(struct resolver *r, struct node *x)
{
	struct decl *base = x->a ? x->a->decl : NULL;
	/* core.NAME outside a core block (docs/cores.md §11): the device's
	 * constant CORE_NAME, a Wake, when the part names its cores */
	if (base && base->kind == DK_BUILTIN && !strcmp(base->name, "core") && x->a->kind == N_IDENT && x->name) {
		char up[40] = "CORE_";
		size_t n = strlen(x->name);
		for (size_t i = 0; i < n && i + 6 < sizeof up; i++)
			up[5 + i] = (char)(x->name[i] >= 'a' && x->name[i] <= 'z' ? x->name[i] - 32 : x->name[i]);
		struct decl *d = r->dev ? symtab_get(&r->dev->items, intern_cstr(&r->p->names, up)) : NULL;
		if (d && d->kind == DK_CONST)
			x->decl = d;
		else if (r->dev)
			error_at(x->nsp, "core.%s: %s has no constant %s, so its part names no such core "
				 "(docs/concept.md)", x->name, r->dev->name, up);
		else
			error_at(x->nsp, "core.%s names a core of the part, and the program has no device",
				 x->name);
		return;
	}
	if (!base || base->kind != DK_MODULE || (x->a->kind != N_IDENT && x->a->kind != N_MEMBER))
		return;
	struct module *m = base->mod;
	struct decl *d = symtab_get(&m->items, x->name);
	if (!d) {
		error_at(x->nsp, "module '%s' has no item '%s'", m->name, x->name);
		return;
	}
	if (!d->pub && m != r->mod) {
		error_at(x->nsp, "'%s' is private to module '%s'; mark it 'pub' to use it here",
			 x->name, m->name);
		note_at(d->sp, "'%s' is defined here", x->name);
	}
	while (d->kind == DK_IMPORT && d->target)
		d = d->target;
	x->decl = d;
}

static int upper_initial(const char *s) { return *s >= 'A' && *s <= 'Z'; }

int is_binding_ident(const struct node *x)
{
	return x->kind == N_IDENT && x->decl && x->decl->kind == DK_LOCAL &&
	       x->decl->name == x->name;
}

/* On the right of a | pattern, locals[next..end) are the names still
 * needed from the left. Consume them in any order. A nested | replays
 * only the range its own left side consumed. */
struct alternative {
	uint32_t next, end;
};

static struct decl *pattern_name(struct resolver *r, struct node *x, enum decl_kind k,
				 uint32_t base, struct alternative *alt)
{
	span sp = x->kind == N_FIELD_INIT ? x->nsp : x->sp;
	if (alt && x->name != r->underscore) {
		for (uint32_t i = base; i < r->n; i++) {
			struct local l = r->locals[i];
			if (l.name != x->name)
				continue;
			if (i < alt->next || i >= alt->end) {
				resolve_dup(l.name, sp, l.d->sp);
			} else {
				r->locals[i] = r->locals[alt->next];
				r->locals[alt->next++] = l;
			}
			return l.d;
		}
		error_at(sp, "'%s' is missing from the left pattern alternative", x->name);
	}
	return declare_local(r, k, x->name, sp, x, base);
}

/* Declares the variables a pattern binds. A bare name is a reference when
 * it is capitalised (None, Mode, a variant) or names a constant; otherwise
 * it binds. In the right arm of `a | b` names bound on the left are
 * reused, not redeclared. */
static void pattern(struct resolver *r, struct node *x, enum decl_kind k, uint32_t base,
		    struct alternative *alt)
{
	if (!x)
		return;
	switch (x->kind) {
	case N_IDENT: {
		if (x->name == r->underscore)
			return;
		struct decl *d = lookup(r, x->name);
		/* A lowercase name is a constant pattern only when the program
		 * sees the constant itself: the device prelude's lowercase names
		 * (`low`, `change`, `pullup`) never turn a binding into a test
		 * (docs/manifest.md §1). */
		if (d && r->dev && d->mod == r->dev && !upper_initial(x->name) &&
		    !symtab_get(&r->file->imports, x->name) && r->mod != r->dev)
			d = NULL;
		if (upper_initial(x->name) || (d && d->kind == DK_CONST)) {
			ident(r, x);
			return;
		}
		x->decl = pattern_name(r, x, k, base, alt);
		return;
	}
	case N_REST:
		if (x->name)
			x->decl = pattern_name(r, x, k, base, alt);
		return;
	case N_PAREN:
		pattern(r, x->a, k, base, alt);
		return;
	case N_TUPLE: case N_ARRAY:
		for (uint32_t i = 0; i < x->n; i++)
			pattern(r, x->list[i], k, base, alt);
		return;
	case N_CALL:  /* Some(n), Shape.Circle(r) */
		expr(r, x->a);
		for (uint32_t i = 0; i < x->n; i++)
			pattern(r, x->list[i], k, base, alt);
		return;
	case N_STRUCT_LIT:
		expr(r, x->a);
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *f = x->list[i];
			if (f->kind != N_FIELD_INIT)
				continue;
			if (f->a)
				pattern(r, f->a, k, base, alt);
			else  /* Point { x } binds x */
				f->decl = pattern_name(r, f, k, base, alt);
		}
		return;
	case N_MEMBER:
		expr(r, x);
		return;
	case N_BINARY:
		if (x->op == TOK_PIPE) {
			uint32_t start = alt ? alt->next : r->n;
			pattern(r, x->a, k, base, alt);
			struct alternative right = {start, alt ? alt->next : r->n};
			pattern(r, x->b, k, base, &right);
			for (uint32_t i = right.next; i < right.end; i++)
				error_at(x->b->sp, "'%s' is missing from the right pattern alternative",
					 r->locals[i].name);
		}
		return;
	default:  /* literals and literal ranges */
		return;
	}
}

/* ---- expressions and types ----------------------------------------------- */

static void exprs(struct resolver *r, struct node *x)
{
	for (uint32_t i = 0; i < x->n; i++)
		expr(r, x->list[i]);
}

static void expr(struct resolver *r, struct node *x);

/* std.cpu's require(avx2) and has(avx2) (docs/simd.md §9): a bare feature
 * name is the constant of that name in std.cpu. Returns whether x was such
 * a call (then resolved). */
static int cpu_call(struct resolver *r, struct node *x)
{
	struct node *c = x->a;
	if (!c || c->kind != N_MEMBER || !c->a || c->a->kind != N_IDENT || !c->name ||
	    (strcmp(c->name, "require") && strcmp(c->name, "has")))
		return 0;
	expr(r, c);
	struct decl *m = c->a->decl;
	while (m && m->kind == DK_IMPORT)
		m = m->target;
	int cpu = m && m->kind == DK_MODULE && m->mod && m->mod->std &&
		  (!strcmp(m->mod->name, "cpu") || !strcmp(m->mod->name, "std.cpu"));
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i];
		struct decl *d = cpu && a->kind == N_IDENT ? symtab_get(&m->mod->items, a->name) : NULL;
		while (d && d->kind == DK_IMPORT && d->target)
			d = d->target;
		if (d)
			a->decl = d;
		else
			expr(r, a);
	}
	expr(r, x->b);
	return 1;
}

static void expr(struct resolver *r, struct node *x)
{
	if (!x)
		return;
	uint32_t mark = r->n;
	switch (x->kind) {
	case N_IDENT:
		ident(r, x);
		return;
	case N_MEMBER:
		expr(r, x->a);
		member(r, x);
		return;
	case N_BLOCK:
		exprs(r, x);
		break;
	case N_BINDING: {  /* in a block: the value cannot see the new names */
		expr(r, x->b);
		/* a local fn, or let f = fn(…) { … }: its body cannot name it */
		struct node *v = x->c;
		while (v && v->kind == N_PAREN)
			v = v->a;
		int lfn = v && v->kind == N_TRAILING && v->op == TOK_KW_FN && x->a &&
			  x->a->kind == N_IDENT && x->a->name;
		if (lfn) {
			if (r->nlfn < RESOLVE_MAX_LFN)
				r->lfn[r->nlfn] = x->a->name;
			r->nlfn++;
		}
		expr(r, x->c);
		if (lfn)
			r->nlfn--;
		if (x->n)  /* max = N (docs/stacks.md §2) */
			expr(r, x->list[0]);
		enum decl_kind k = x->op == TOK_KW_CONST ? DK_CONST
			: x->op == TOK_KW_STATIC ? DK_STATIC : DK_LOCAL;
		pattern(r, x->a, k, r->n, NULL);
		return;  /* the names stay visible for the rest of the block */
	}
	case N_LET_COND:  /* scoped by the enclosing if or while */
		expr(r, x->b);
		pattern(r, x->a, DK_LOCAL, r->n, NULL);
		return;
	case N_IF:
		expr(r, x->a);
		expr(r, x->b);
		r->n = mark;
		expr(r, x->c);
		break;
	case N_WHILE:
		expr(r, x->a);
		expr(r, x->b);
		break;
	case N_FOR:
		expr(r, x->b);
		if (x->d)
			pattern(r, x->d, DK_LOCAL, r->n, NULL);
		pattern(r, x->a, DK_LOCAL, r->n, NULL);
		expr(r, x->c);
		break;
	case N_MATCH:
		expr(r, x->a);
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *arm = x->list[i];
			pattern(r, arm->a, DK_LOCAL, r->n, NULL);
			expr(r, arm->b);
			expr(r, arm->c);
			r->n = mark;
		}
		break;
	case N_SELECT:
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *arm = x->list[i];
			expr(r, arm->b);
			pattern(r, arm->a, DK_LOCAL, r->n, NULL);
			expr(r, arm->c);
			r->n = mark;
		}
		break;
	case N_TRAILING:  /* { a, b => body }, or fn(a: T) -> R { body } */
		if (x->op == TOK_KW_FN) {
			for (uint32_t i = 0; i < x->n; i++) {
				expr(r, x->list[i]->a);
				expr(r, x->list[i]->b);
			}
			expr(r, x->b);
		} else if (x->n == 0) {
			implicit_it(r, x);
		}
		for (uint32_t i = 0; i < x->n; i++)
			x->list[i]->decl = declare_local(r, DK_PARAM, x->list[i]->name,
							 x->list[i]->sp, x->list[i], mark);
		expr(r, x->a);
		break;
	case N_TY_REF:  /* b is a memory space, named by the manifest */
		expr(r, x->a);
		expr(r, x->c);
		expr(r, x->d);
		return;
	case N_TY_BITS:  /* field names are not references; widths are */
		expr(r, x->a);
		for (uint32_t i = 0; i < x->n; i++)
			expr(r, x->list[i]->a);
		return;
	case N_OPAQUE: case N_ERROR: case N_SELF: case N_FIELD:
		return;
	case N_CALL:  /* Pool(T, N, gen): gen is a flag, not a name (docs/bytes.md §5.2) */
		if (cpu_call(r, x))
			return;
		/* h.dispatch(step, …), h.draw(corner, shade, …), h.draw_indexed(…):
		 * a bare name among the positional arguments may be a stage of the
		 * handle's shader, which the checker looks up by its name
		 * (docs/shader.md §4); one that names nothing here is left to it,
		 * unreported. */
		if (x->a && x->a->kind == N_MEMBER && x->a->name &&
		    (!strcmp(x->a->name, "dispatch") || !strcmp(x->a->name, "draw") ||
		     !strcmp(x->a->name, "draw_indexed"))) {
			expr(r, x->a);
			expr(r, x->b);
			for (uint32_t i = 0; i < x->n; i++) {
				struct node *g = x->list[i];
				if (g->kind == N_IDENT && g->name != r->underscore) {
					if ((g->decl = lookup(r, g->name)) != NULL)
						g->decl->used = 1;
				}
				else if (g->kind == N_NAMED_ARG && g->a && g->a->kind == N_IDENT &&
					 !strcmp(g->name, "topology"))
					g->a->decl = lookup(r, g->a->name);   /* TriangleStrip */
				else
					expr(r, g);
			}
			return;
		}
		if (x->a && x->a->kind == N_IDENT && x->n == 3 && x->list[2]->kind == N_IDENT &&
		    !strcmp(x->a->name, "Pool") && !strcmp(x->list[2]->name, "gen")) {
			ident(r, x->a);
			if (x->a->decl && x->a->decl->kind == DK_BUILTIN) {
				expr(r, x->list[0]);
				expr(r, x->list[1]);
				return;
			}
			x->a->decl = NULL;
		}
		/* fall through */
	default:  /* operands, call arguments, field values, type arguments */
		if (x->kind == N_STRUCT_LIT && x->n && x->list[x->n - 1]->kind == N_REST &&
		    x->list[x->n - 1]->a) {
			struct_update(r, x);
			return;
		}
		expr(r, x->a);
		expr(r, x->b);
		expr(r, x->c);
		expr(r, x->d);
		exprs(r, x);
		return;
	}
	r->n = mark;
}

/* ---- struct updates ------------------------------------------------------ */

static struct node *syn(struct resolver *r, enum node_kind k, span sp)
{
	struct node *x = arena_alloc(&r->p->a, sizeof *x);
	memset(x, 0, sizeof *x);
	x->kind = (uint16_t)k;
	x->sp = sp;
	return x;
}

/* The struct item a literal's type names (through `use` and generic
 * arguments), or NULL. */
static const struct node *struct_named(const struct node *ty)
{
	const struct node *n = ty && ty->kind == N_INST ? ty->a : ty;
	struct decl *d = n && (n->kind == N_IDENT || n->kind == N_MEMBER) ? n->decl : NULL;
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	return d && d->kind == DK_STRUCT && d->node && d->node->kind == N_STRUCT ? d->node : NULL;
}

/* S { a: x, ..base } (docs/concept.md): every field not written out comes
 * from base, which is evaluated once, before the fields written out. The
 * literal becomes the block
 *
 *     { let <base> = base
 *       S { a: x, b: <base>.b, c: <base>.c } }
 *
 * so that every later pass sees an ordinary literal of every field. The
 * binding's name has a space in it, so no program can name it. */
static void struct_update(struct resolver *r, struct node *x)
{
	struct node *rest = x->list[x->n - 1];
	expr(r, x->a);
	const struct node *s = struct_named(x->a);
	uint32_t written = x->n - 1, missing = 0;
	for (uint32_t i = 0; s && i < s->n; i++) {
		const struct node *f = s->list[i];
		uint32_t j = 0;
		while (f->kind == N_FIELD && j < written && x->list[j]->name != f->name)
			j++;
		missing += f->kind == N_FIELD && j == written;
	}
	if (s && (s->flags & NF_AFFINE)) {
		error_at(rest->sp, "'..base' cannot build an affine struct: the base's fields "
			 "written out here would be dropped; write every field out");
		s = NULL;
		missing = 0;
	}
	if (!s || !missing) {
		const struct node *n = x->a && x->a->kind == N_INST ? x->a->a : x->a;
		if (!s && n && n->kind != N_ERROR && !(n->kind == N_IDENT && !n->decl) &&
		    !(struct_named(x->a) && (struct_named(x->a)->flags & NF_AFFINE)))
			error_at(rest->sp, "'..base' fills in the fields of a struct, and this "
				 "literal is not of a struct type");
		else if (s)
			warning_at(rest->sp, "every field is written out, so '..base' fills in "
				   "none and is not evaluated");
		x->n = written;
		expr(r, rest->a);
		exprs(r, x);
		return;
	}
	const char *tmp = intern_cstr(&r->p->names, "struct update base");
	struct node *lit = syn(r, N_STRUCT_LIT, x->sp);
	*lit = *x;
	lit->n = written + missing;
	lit->list = arena_alloc(&r->p->a, lit->n * sizeof *lit->list);
	for (uint32_t i = 0; i < written; i++)
		lit->list[i] = x->list[i];
	uint32_t k = written;
	for (uint32_t i = 0; i < s->n; i++) {
		const struct node *f = s->list[i];
		uint32_t j = 0;
		while (f->kind == N_FIELD && j < written && x->list[j]->name != f->name)
			j++;
		if (f->kind != N_FIELD || j < written)
			continue;
		struct node *base = syn(r, N_IDENT, rest->a->sp);
		base->name = tmp;
		base->nsp = base->sp;
		struct node *m = syn(r, N_MEMBER, rest->sp);
		m->a = base;
		m->name = f->name;
		m->nsp = rest->sp;
		struct node *fi = syn(r, N_FIELD_INIT, rest->sp);
		fi->name = f->name;
		fi->nsp = rest->sp;
		fi->a = m;
		lit->list[k++] = fi;
	}
	struct node *b = syn(r, N_BINDING, rest->sp);
	b->op = TOK_KW_LET;
	b->a = syn(r, N_IDENT, rest->a->sp);
	b->a->name = tmp;
	b->a->nsp = b->a->sp;
	b->c = rest->a;
	/* typed as the literal is, so that a base of another type is
	 * reported as one (a reference to one is copied); a generic struct
	 * named without its arguments takes the base's own type */
	if (!s->a)
		b->b = x->a;
	span sp = x->sp;
	memset(x, 0, sizeof *x);
	x->kind = N_BLOCK;
	x->sp = sp;
	x->n = 2;
	x->list = arena_alloc(&r->p->a, 2 * sizeof *x->list);
	x->list[0] = b;
	x->list[1] = lit;
	expr(r, x);
}

/* ---- items --------------------------------------------------------------- */

static void attrs(struct resolver *r, struct node *list)
{
	if (!list)
		return;
	for (uint32_t i = 0; i < list->n; i++) {
		struct node *a = list->list[i];
		int k = 0;
		if (a->op)   /* an extern block's, already seen there (docs/cabi.md §1) */
			continue;
		while (k < ATTR__COUNT && strcmp(attr_names[k], a->name) != 0)
			k++;
		if (k == ATTR__COUNT) {
			a->op = ATTR__COUNT + 1;
			char known[512];
			size_t n = 0;
			for (int j = 0; j < ATTR__COUNT; j++)
				n += (size_t)snprintf(known + n, sizeof known - n, "%s%s",
						      j == 0 ? "" : j + 1 == ATTR__COUNT ? " and " : ", ",
						      attr_names[j]);
			error_at(a->nsp, "unknown attribute '%s'; known attributes are %s",
				 a->name, known);
			continue;
		}
		if (k == ATTR_RECURSIVE) {
			/* #[recursive(max_depth = N)]: the bound the stack analysis
			 * multiplies the frame by. */
			struct node *v = a->n == 1 && a->list[0]->kind == N_NAMED_ARG &&
				!strcmp(a->list[0]->name, "max_depth") ? a->list[0]->a : NULL;
			if (!v || v->kind != N_INT)
				error_at(a->nsp, "#[recursive] needs a bound: #[recursive(max_depth = N)]");
		} else if (k == ATTR_ISR_SAFE && a->n) {
			error_at(a->nsp, "#[isr_safe] takes no arguments");
		} else if (k == ATTR_SYNC && ((a->n && !(a->n == 1 && a->list[0]->kind == N_IDENT &&
							  !strcmp(a->list[0]->name, "cores"))) || !r->mod->std)) {
			/* docs/exec.md §14.7: the full executor's sync primitives; with
			 * cores, one made for two cores (docs/cores.md §4) */
			error_at(a->nsp, a->n ? "#[sync] takes no arguments but cores" : "#[sync] is for the "
				 "standard library's sync primitives; this item is not in it");
		} else if (k == ATTR_EMPTY && (a->n || !r->mod->std)) {
			/* docs/collections.md §2: a container whose zero is its empty
			 * value, made by T.new() */
			error_at(a->nsp, a->n ? "#[empty] takes no arguments" : "#[empty] is for the "
				 "standard library's containers; this item is not in it");
		} else if (k == ATTR_RESET && (a->n != 1 || a->list[0]->kind == N_NAMED_ARG)) {
			error_at(a->nsp, "#[reset] gives a register's value at reset: #[reset(V)]");
		}
		/* The arguments belong to the attribute (vectors, features,
		 * priorities); they are checked when the attribute is applied. */
		a->op = (uint16_t)(k + 1);
	}
}

/* Declares the generics, then resolves their bounds, which may refer to
 * each other. */
static void generics(struct resolver *r, struct node *g, uint32_t base)
{
	if (!g)
		return;
	if (g->n > GENERICS_MAX)
		error_at(g->sp, "more than GENERICS_MAX = %d generic parameters", GENERICS_MAX);
	for (uint32_t i = 0; i < g->n; i++)
		g->list[i]->decl = declare_local(r, DK_GENERIC, g->list[i]->name,
						 g->list[i]->nsp, g->list[i], base);
	for (uint32_t i = 0; i < g->n; i++)
		expr(r, g->list[i]->a);
}

/* Field, variant or trait item names: unique within their list. */
static void unique_names(struct node **list, uint32_t n)
{
	for (uint32_t i = 1; i < n; i++)
		for (uint32_t j = 0; j < i; j++)
			if (list[i]->name && list[i]->name == list[j]->name) {
				resolve_dup(list[i]->name, list[i]->nsp, list[j]->nsp);
				break;
			}
}

static const struct node *given_name(const struct node *x)
{
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++)
		if (x->attrs->list[i]->op == ATTR_NAME + 1 && x->attrs->list[i]->n == 1 &&
		    x->attrs->list[i]->list[0]->kind == N_STRING)
			return x->attrs->list[i]->list[0];
	return NULL;
}

/* The attributes of a struct's fields or an enum's variants: #[name("…")],
 * what std.reflect calls it (docs/stdlib.md, std.reflect). No two may end up
 * with one name. */
static void member_attrs(struct resolver *r, struct node *x, const char *what)
{
	int any = 0;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *m = x->list[i];
		if (!m->attrs || (m->kind != N_FIELD && m->kind != N_VARIANT))
			continue;
		attrs(r, m->attrs);
		int names = 0;
		for (uint32_t k = 0; k < m->attrs->n; k++) {
			struct node *a = m->attrs->list[k];
			if (a->op == ATTR__COUNT + 1)
				continue;
			if (a->op != ATTR_NAME + 1)
				error_at(a->nsp, "#[%s] does not belong on a %s; it takes #[name(\"…\")]",
					 a->name, what);
			else if (names++)
				error_at(a->nsp, "'%s' is given two names", m->name);
			else if (a->n != 1 || a->list[0]->kind != N_STRING)
				error_at(a->nsp, "#[name] takes the name as a string: #[name(\"type\")]");
		}
		any |= names;
	}
	if (!any)
		return;
	/* Compare the decoded bytes. A spelling such as "\x61" also names a. */
	struct member_name { const char *s; uint32_t len; int renamed; };
	struct member_name *names = arena_alloc(&r->p->a, x->n * sizeof *names);
	for (uint32_t i = 0; i < x->n; i++) {
		const struct node *m = x->list[i], *attr = given_name(m);
		if (attr) {
			uint32_t cap = attr->sp.end - attr->sp.start;
			uint8_t *s = arena_alloc(&r->p->a, cap);
			names[i] = (struct member_name){(const char *)s, lex_unescape(attr->sp, s, cap), 1};
		} else if (m->name) {
			names[i] = (struct member_name){m->name, (uint32_t)strlen(m->name), 0};
		} else {
			continue;
		}
		for (uint32_t j = 0; j < i; j++) {
			if (!names[j].s || !(names[i].renamed || names[j].renamed))
				continue;
			if (names[i].len == names[j].len && !memcmp(names[i].s, names[j].s, names[i].len)) {
				error_at(attr ? attr->sp : m->nsp, "two %ss are named \"%.*s\"", what,
					 (int)names[i].len, names[i].s);
				break;
			}
		}
	}
}

static void fields(struct resolver *r, struct node *x)
{
	unique_names(x->list, x->n);
	member_attrs(r, x, "field");
	for (uint32_t i = 0; i < x->n; i++)
		expr(r, x->list[i]->a);
}

/* #[ram] (docs/thumb.md §15) places a function's code in SRAM: it takes
 * no arguments and needs code the part runs. */
static void ram_attr(const struct node *x)
{
	const struct node *ram = NULL;
	int ct = 0, intr = 0;
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++) {
		int op = x->attrs->list[i]->op;
		if (op == ATTR_RAM + 1)
			ram = x->attrs->list[i];
		ct |= op == ATTR_COMPTIME + 1;
		intr |= op == ATTR_INTRINSIC + 1;
	}
	if (!ram)
		return;
	if (ram->n)
		error_at(ram->nsp, "#[ram] takes no arguments");
	else if (ct)
		error_at(ram->nsp, "#[ram] on a #[comptime] fn: it runs in the compiler, so it has no "
			 "code on the part to place in SRAM");
	else if (intr)
		error_at(ram->nsp, "#[ram] on an #[intrinsic] fn: the compiler expands it where it is "
			 "called, so it has no code of its own to place in SRAM");
	else if (!x->c)
		error_at(ram->nsp, "#[ram] on a fn without a body: put it on the fn that has the code "
			 "(an impl's method)");
}

/* #[reflect] (docs/stdlib.md, std.reflect): the fn is compiled once for each
 * type it is called with, so it has a type parameter and a body. */
static void reflect_attr(const struct node *x)
{
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++) {
		const struct node *a = x->attrs->list[i];
		if (a->op == ATTR_NAME + 1)
			error_at(a->nsp, "#[name] belongs on a field or a variant");
		if (a->op != ATTR_REFLECT + 1)
			continue;
		if (a->n)
			error_at(a->nsp, "#[reflect] takes no arguments");
		else if (!x->a || !x->a->n)
			error_at(a->nsp, "#[reflect] is for a fn with a type parameter: fn %s has none, so "
				 "it may use std.reflect as it is", x->name);
		else if (!x->c || (x->flags & NF_EXTERN))
			error_at(a->nsp, "#[reflect] is for a fn with a body");
	}
}

/* Parameters see the generics and the parameters before them (so a
 * comptime N can size a later array); the result and body see all. */
static void fn(struct resolver *r, struct node *x)
{
	uint32_t base = r->n;
	attrs(r, x->attrs);
	ram_attr(x);
	reflect_attr(x);
	generics(r, x->a, base);
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *prm = x->list[i];
		expr(r, prm->a);
		prm->decl = declare_local(r, DK_PARAM, prm->name, prm->nsp, prm, base);
	}
	/* Defaults see the module's names, not the parameters: they are
	 * constants the call fills in (docs/exec.md §2). */
	uint32_t top = r->n;
	r->n = base;
	for (uint32_t i = 0; i < x->n; i++)
		expr(r, x->list[i]->b);
	r->n = top;
	expr(r, x->b);
	expr(r, x->c);
	r->n = base;
}

static void item(struct resolver *r, struct node *x)
{
	uint32_t base = r->n;
	switch (x->kind) {
	case N_FN:
		fn(r, x);
		unused_locals(r);
		return;
	case N_STRUCT:  /* b is the layout name */
		generics(r, x->a, base);
		fields(r, x);
		break;
	case N_ENUM:
		generics(r, x->a, base);
		unique_names(x->list, x->n);
		member_attrs(r, x, "variant");
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *v = x->list[i];
			if (v->flags & NF_RECORD)
				fields(r, v);
			else
				exprs(r, v);
			expr(r, v->a);
		}
		break;
	case N_TYPE_ALIAS:
		generics(r, x->a, base);
		expr(r, x->b);
		break;
	case N_TRAIT:
		generics(r, x->a, base);
		unique_names(x->list, x->n);
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_FN)
				fn(r, x->list[i]);
		break;
	case N_BINDING:  /* names were declared in pass 1; d is a memory space */
		expr(r, x->b);
		expr(r, x->c);
		break;
	case N_REG:  /* the access entries name fields and kinds, not items */
		expr(r, x->a);
		expr(r, x->b);
		break;
	case N_SHADER:  /* the bindings' types; the stage headers are Lane Gyr's
			 * vocabulary and the bodies std.shader's (docs/shader.md §2, §3) */
		unique_names(x->list, x->n);
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *l = x->list[i];
			if (l->kind == N_SH_BIND && sh_bind_kind(l) != SHB_TEXTURE)
				expr(r, l->a);
			else if (l->kind == N_SH_STAGE && sh_stage_kind(l) == SHS_FRAGMENT &&
				 l->a && (l->a->kind == N_IDENT || l->a->kind == N_MEMBER))
				expr(r, l->a);
		}
		break;
	case N_PROGRAM:  /* the header lines; the body is std.program's (docs/program.md) */
		unique_names(x->list, x->n);
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_PROG_CLOCK || x->list[i]->kind == N_PROG_STREAM)
				expr(r, x->list[i]->a);
		break;
	default:  /* use (bound in pass 1b), shader/core bodies */
		break;
	}
	attrs(r, x->attrs);
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++)
		if (x->attrs->list[i]->op == ATTR_RESET + 1 && x->kind != N_REG)
			error_at(x->attrs->list[i]->nsp, "#[reset] belongs on a reg declaration");
		else if (x->attrs->list[i]->op == ATTR_COMPTIME + 1 && x->kind != N_FN)
			error_at(x->attrs->list[i]->nsp, "#[comptime] belongs on a fn");
		else if (x->attrs->list[i]->op == ATTR_RAM + 1 && x->kind != N_FN)
			error_at(x->attrs->list[i]->nsp, "#[ram] belongs on a fn: it places the fn's code "
				 "in SRAM (a static is in SRAM unless it is in flash)");
		else if (x->attrs->list[i]->op == ATTR_NOINLINE + 1 && x->kind != N_FN)
			error_at(x->attrs->list[i]->nsp, "#[noinline] belongs on a fn");
		else if (x->attrs->list[i]->op == ATTR_REFLECT + 1 && x->kind != N_FN)
			error_at(x->attrs->list[i]->nsp, "#[reflect] belongs on a fn");
		else if (x->attrs->list[i]->op == ATTR_NAME + 1)
			error_at(x->attrs->list[i]->nsp, "#[name] belongs on a field or a variant");
	r->n = base;
	unused_locals(r);
}

static struct resolver *resolver_for(struct program *p)
{
	static struct resolver r;  /* 64 KB of locals: not on the stack */
	memset(&r, 0, sizeof r);
	r.p = p;
	r.underscore = intern_cstr(&p->names, "_");
	uint32_t ndev = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		const char *n = p->mods[i]->name;
		if (n && (!strncmp(n, "hal.devices.", 12) || !strncmp(n, "hal.hosts.", 10))) {
			r.dev = p->mods[i];
			ndev++;
		}
	}
	if (ndev != 1)
		r.dev = NULL;  /* two devices: the manifest pass reports it */
	return &r;
}

void program_resolve(struct program *p)
{
	struct resolver *r = resolver_for(p);
	for (uint32_t i = 0; i < p->nmods; i++) {
		r->mod = p->mods[i];
		for (uint32_t j = 0; j < r->mod->nfiles; j++) {
			r->file = &r->mod->files[j];
			struct node *root = r->file->root;
			for (uint32_t k = 0; k < root->n; k++)
				item(r, root->list[k]);
		}
	}
}

int program_resolve_fn(struct program *p, struct node *old, struct node *fn)
{
	struct resolver *r = resolver_for(p);
	r->mod = old->decl->mod;
	for (uint32_t j = 0; j < r->mod->nfiles; j++) {
		r->file = &r->mod->files[j];
		if (r->file->root->sp.file != old->sp.file)
			continue;
		/* Keep the original module bindings intact, including recursive
		 * references. Only the new declaration owns the edited body. */
		fn->decl = arena_alloc(&p->a, sizeof *fn->decl);
		*fn->decl = *old->decl;
		fn->decl->sp = fn->nsp;
		fn->decl->node = fn;
		item(r, fn);
		return 1;
	}
	return 0;
}
