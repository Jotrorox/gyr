/* Compile-time reflection (reflect.h). */

#include "reflect.h"

#include <stdio.h>
#include <string.h>

/* ---- which fn of std.reflect ---------------------------------------------- */

static const char *const fn_names[] = {
	[RF_KIND] = "kind", [RF_IS] = "is", [RF_NAME] = "name", [RF_FAIL] = "fail",
	[RF_FIELDS] = "fields", [RF_VARIANTS] = "variants", [RF_ACTIVE] = "active",
};

static struct decl *real(struct decl *d)
{
	while (d && d->kind == DK_IMPORT && d->target)
		d = d->target;
	return d;
}

static struct node *bare(struct node *x)
{
	while (x && x->kind == N_PAREN && x->a)
		x = x->a;
	return x;
}

static int in_reflect(const struct decl *d)
{
	return d && d->mod && d->mod->std && d->mod->name &&
	       (!strcmp(d->mod->name, "std.reflect") || !strcmp(d->mod->name, "reflect"));
}

/* The fn of std.reflect that x calls; *inst its N_INST, NULL without type
 * arguments. */
static enum reflect_fn called(struct node *x, struct node **inst)
{
	struct node *f = x && x->kind == N_CALL ? bare(x->a) : NULL;
	*inst = f && f->kind == N_INST ? f : NULL;
	if (*inst)
		f = bare(f->a);
	struct decl *d = f && (f->kind == N_IDENT || f->kind == N_MEMBER) ? real(f->decl) : NULL;
	if (!d || d->kind != DK_FN || !in_reflect(d))
		return RF_NONE;
	for (int k = RF_KIND; k <= RF_ACTIVE; k++)
		if (!strcmp(d->name, fn_names[k]))
			return (enum reflect_fn)k;
	return RF_NONE;
}

/* The decl the loop variable x names stands for. */
static struct reflected *handle(const struct node *x)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	return x && x->kind == N_IDENT && x->decl ? x->decl->refl : NULL;
}

/* ---- copying a tree -------------------------------------------------------- */

struct pair {
	const struct decl *from;
	struct decl *to;
};

/* The names a tree declares, each with a decl of its own in the copy, and
 * what the type parameters of a #[reflect] fn stand for. */
struct copier {
	struct tc *c;
	struct pair *map;       /* open addressing; cap a power of two */
	uint32_t n, cap;
	const struct node *gens;
	struct type **args;
};

static uint32_t slot_of(const struct copier *k, const struct decl *d)
{
	uint32_t i = (uint32_t)(((uintptr_t)d >> 4) * 2654435761u) & (k->cap - 1);
	while (k->map[i].from && k->map[i].from != d)
		i = (i + 1) & (k->cap - 1);
	return i;
}

static struct decl *mapped(const struct copier *k, struct decl *d)
{
	if (!d || !k->cap)
		return d;
	struct pair *p = &k->map[slot_of(k, d)];
	return p->from ? p->to : d;
}

static void declare(struct copier *k, struct decl *d)
{
	arena *a = &k->c->p->a;
	if ((k->n + 1) * 2 > k->cap) {
		struct pair *old = k->map;
		uint32_t n = k->cap;
		k->cap = n ? n * 2 : 32;
		k->map = arena_alloc(a, k->cap * sizeof *k->map);
		memset(k->map, 0, k->cap * sizeof *k->map);
		for (uint32_t i = 0; i < n; i++)
			if (old[i].from)
				k->map[slot_of(k, old[i].from)] = old[i];
	}
	struct pair *p = &k->map[slot_of(k, d)];
	if (p->from)
		return;
	struct decl *to = arena_alloc(a, sizeof *to);
	*to = *d;
	to->ty = NULL;
	*p = (struct pair){d, to};
	k->n++;
}

/* The recursion of both follows the tree, whose depth the parser bounds. */
static void collect(struct copier *k, const struct node *x)
{
	if (!x)
		return;
	if (x->decl && x->decl->node == x &&
	    (x->decl->kind == DK_LOCAL || x->decl->kind == DK_PARAM))
		declare(k, x->decl);
	collect(k, x->a);
	collect(k, x->b);
	collect(k, x->c);
	collect(k, x->d);
	for (uint32_t i = 0; i < x->n; i++)
		collect(k, x->list[i]);
}

static struct node *node_new(struct tc *c, enum node_kind kind, span sp)
{
	struct node *x = arena_alloc(&c->p->a, sizeof *x);
	memset(x, 0, sizeof *x);
	x->kind = (uint16_t)kind;
	x->sp = x->nsp = sp;
	return x;
}

/* A number or a string whose text the checker writes. */
static struct node *text_node(struct tc *c, enum node_kind kind, const char *text, size_t len)
{
	return node_new(c, kind, (span){diag_add_file("<reflect>", text, len), 0, (uint32_t)len});
}

static struct node *int_node(struct tc *c, uint32_t v)
{
	char s[12];
	return text_node(c, N_INT, s, (size_t)snprintf(s, sizeof s, "%u", v));
}

static struct node *str_node(struct tc *c, const char *s)
{
	size_t n = strlen(s);
	char *buf = arena_alloc(&c->p->a, n + 2);
	buf[0] = buf[n + 1] = '"';
	memcpy(buf + 1, s, n);
	return text_node(c, N_STRING, buf, n + 2);
}

/* A name for the type t. */
static struct node *type_node(struct tc *c, struct type *t, const char *name, span sp)
{
	struct node *x = node_new(c, N_IDENT, sp);
	struct decl *d = arena_alloc(&c->p->a, sizeof *d);
	memset(d, 0, sizeof *d);
	d->kind = DK_TYPE;
	d->name = x->name = name;
	d->sp = sp;
	d->mod = c->mod;
	d->ty = t;
	x->decl = d;
	return x;
}

static struct node *copy(struct copier *k, const struct node *x)
{
	if (!x)
		return NULL;
	if (x->kind == N_IDENT && x->decl && x->decl->kind == DK_GENERIC)
		for (uint32_t i = 0; k->gens && i < k->gens->n; i++) {
			if (k->gens->list[i]->decl != x->decl)
				continue;
			struct type *t = k->args[i];
			return t->kind == TY_VALUE ? int_node(k->c, t->len)
						   : type_node(k->c, t, x->name, x->sp);
		}
	struct node *y = arena_alloc(&k->c->p->a, sizeof *y);
	*y = *x;
	y->ty = NULL;
	y->val = NULL;
	y->decl = mapped(k, x->decl);
	if (y->decl != x->decl && x->decl->node == x)
		y->decl->node = y;
	y->a = copy(k, x->a);
	y->b = copy(k, x->b);
	y->c = copy(k, x->c);
	y->d = copy(k, x->d);
	if (x->n) {
		y->list = arena_alloc(&k->c->p->a, x->n * sizeof *y->list);
		for (uint32_t i = 0; i < x->n; i++)
			y->list[i] = copy(k, x->list[i]);
	}
	return y;
}

/* A copy of x in which name (a loop's variable) stands for r. */
static struct node *copy_for(struct tc *c, const struct node *x, const struct decl *name,
			     const struct reflected *r)
{
	struct copier k = {.c = c};
	collect(&k, x);
	if (name) {
		declare(&k, (struct decl *)name);
		struct decl *d = mapped(&k, (struct decl *)name);
		d->refl = arena_alloc(&c->p->a, sizeof *d->refl);
		*d->refl = *r;
		d->ty = t_error;
	}
	return copy(&k, x);
}

/* A place once more: the names in it are declared elsewhere. */
static struct node *copy_plain(struct tc *c, const struct node *x)
{
	struct copier k = {.c = c};
	return copy(&k, x);
}

/* ---- copies of a #[reflect] fn --------------------------------------------- */

static struct node *reflect_attr_of(const struct node *fn)
{
	for (uint32_t i = 0; fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == ATTR_REFLECT + 1)
			return fn->attrs->list[i];
	return NULL;
}

int reflect_template(const struct decl *d)
{
	return d && d->kind == DK_FN && d->node && d->node->kind == N_FN && d->node->d;
}

void reflect_begin(struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++) {
			struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind != N_FN || !x->c || !x->a || !x->a->n || !reflect_attr_of(x))
					continue;
				x->d = x->c;
				x->c = NULL;
			}
		}
}

/* A name as the messages write it: json.decode. */
static const char *fn_title(const struct decl *d, char *buf, size_t n)
{
	const char *m = d->mod && d->mod->name ? strrchr(d->mod->name, '.') : NULL;
	m = m ? m + 1 : d->mod && d->mod->std ? d->mod->name : NULL;
	snprintf(buf, n, "%s%s%s", m ? m : "", m ? "." : "", d->name);
	return buf;
}

static const char *instance_name(struct tc *c, const struct decl *d, struct type **args, uint32_t n)
{
	char buf[1024];
	size_t len = (size_t)snprintf(buf, sizeof buf, "%s", d->name);
	for (uint32_t i = 0; i < n && len < sizeof buf; i++)
		len += (size_t)snprintf(buf + len, sizeof buf - len, "%s%s", i ? ", " : "<", tys(args[i]));
	if (len < sizeof buf)
		snprintf(buf + len, sizeof buf - len, ">");
	return intern_cstr(&c->p->names, buf);
}

/* The call in the program's own code that led to in. */
static span asked_at(const struct instance *in, span at)
{
	for (; in; in = in->from)
		at = in->at;
	return at;
}

struct decl *reflect_instance(struct tc *c, struct decl *d, struct type **args, uint32_t n, span at)
{
	char title[128];
	if (d->node->a->n != n) {
		error_at(at, "%s exceeds the limit of 16 generic parameters", d->name);
		return NULL;
	}
	for (uint32_t i = 0; i < n; i++)
		if (args[i]->kind == TY_ERROR)
			return NULL;
	for (uint32_t i = 0; i < n; i++) {
		if (args[i]->kind == TY_INTLIT) {
			error_at(at, "cannot tell the type of the number %s is called with: give it one, as "
				 "in 5 as u8", fn_title(d, title, sizeof title));
			return NULL;
		}
		if (!type_has_generic(args[i]))
			continue;
		error_at(at, "%s is compiled for each type it is called with, and %s is not known here: "
			 "mark fn %s #[reflect] too", fn_title(d, title, sizeof title), tys(args[i]),
			 c->fn && c->fn->name ? c->fn->name : "that calls it");
		return NULL;
	}
	for (struct instance *in = d->insts; in; in = in->next) {
		uint32_t i = 0;
		while (i < n && in->args[i] == args[i])
			i++;
		if (i == n)
			return in->fn;
	}
	uint32_t depth = c->inst ? c->inst->depth + 1 : 1;
	if (depth > REFLECT_MAX_DEPTH || c->ninst >= REFLECT_MAX_COPIES) {
		if (!c->inst_full++)
			error_at(asked_at(c->inst, at), depth > REFLECT_MAX_DEPTH
				 ? "%s is called with another type each time it calls itself: REFLECT_MAX_DEPTH "
				   "(%d) copies call one another"
				 : "%s would be copied for one more type, and the program has "
				   "REFLECT_MAX_COPIES (%d) copies", fn_title(d, title, sizeof title),
				 depth > REFLECT_MAX_DEPTH ? REFLECT_MAX_DEPTH : REFLECT_MAX_COPIES);
		c->failed++;
		return NULL;
	}

	arena *a = &c->p->a;
	const struct node *f = d->node;
	struct copier k = {.c = c, .gens = f->a, .args = arena_alloc(a, n * sizeof *args)};
	memcpy(k.args, args, n * sizeof *args);
	for (uint32_t i = 0; i < f->n; i++)
		collect(&k, f->list[i]);
	collect(&k, f->d);
	struct node *g = arena_alloc(a, sizeof *g);
	*g = *f;
	g->a = g->d = NULL;
	g->ty = NULL;
	g->list = arena_alloc(a, (f->n + 1) * sizeof *g->list);
	struct module *saved = c->mod;
	c->mod = d->mod;
	for (uint32_t i = 0; i < f->n; i++)
		g->list[i] = copy(&k, f->list[i]);
	g->b = copy(&k, f->b);
	g->c = copy(&k, f->d);
	c->mod = saved;
	g->attrs = NULL;
	if (f->attrs->n > 1) {
		g->attrs = arena_alloc(a, sizeof *g->attrs);
		*g->attrs = *f->attrs;
		g->attrs->n = 0;
		g->attrs->list = arena_alloc(a, f->attrs->n * sizeof *g->attrs->list);
		for (uint32_t i = 0; i < f->attrs->n; i++)
			if (f->attrs->list[i]->op != ATTR_REFLECT + 1)
				g->attrs->list[g->attrs->n++] = f->attrs->list[i];
	}

	struct decl *fd = arena_alloc(a, sizeof *fd);
	*fd = *d;
	fd->ty = NULL;
	fd->insts = NULL;
	fd->tmpl = d;
	fd->node = g;
	g->decl = fd;
	g->name = fd->name = instance_name(c, d, args, n);

	struct instance *in = arena_alloc(a, sizeof *in);
	*in = (struct instance){.fn = fd, .of = d, .args = k.args, .n = n, .depth = depth,
				.from = c->inst, .via = c->inst_via, .at = at, .next = d->insts};
	d->insts = in;
	*c->inst_tail = in;
	c->inst_tail = &in->queue;
	c->ninst++;
	decl_type(c, fd);
	return fd;
}

void reflect_finish(struct tc *c)
{
	char title[128];
	for (struct instance *in = c->insts; in; in = in->queue) {
		int before = diag_error_count(), silent = c->failed;
		c->mod = in->fn->mod;
		c->inst = in;
		c->inst_via = NULL;
		check_fn_body(c, in->fn->node);
		if (diag_error_count() != before && c->failed == silent)
			note_at(asked_at(in, in->at), "in %s, compiled for this call (%s)",
				fn_title(in->of, title, sizeof title), in->fn->name);
	}
	c->inst = NULL;
	for (uint32_t i = 0; i < c->p->nmods; i++) {
		struct module *m = c->p->mods[i];
		uint32_t n = 0;
		for (struct instance *in = c->insts; in; in = in->queue)
			n += in->fn->mod == m;
		if (!n)
			continue;
		struct node *root = node_new(c, N_FILE, (span){0, 0, 0});
		root->list = arena_alloc(&c->p->a, n * sizeof *root->list);
		for (struct instance *in = c->insts; in; in = in->queue)
			if (in->fn->mod == m)
				root->list[root->n++] = in->fn->node;
		module_add_file(m, root)->copies = 1;
	}
}

/* ---- types ------------------------------------------------------------------ */

static const char *kind_of(const struct type *t)
{
	switch (t->kind) {
	case TY_BOOL: return "Bool";
	case TY_INT: return t->flags & (INT_FIXED | INT_VAR) ? "Other" : "Int";
	case TY_FLOAT: return "Float";
	case TY_STRUCT: return "Struct";
	case TY_ENUM: return is_varenum(t) ? "Other" : "Enum";
	case TY_TUPLE: return type_is_busy(t) ? "Other" : "Tuple";
	case TY_OPTION: return "Option";
	case TY_ARRAY: return is_seq(t) ? "Other" : t->sub == ARR_FIXED ? "Array"
			: t->sub == ARR_CAP ? "List" : "Other";
	case TY_REF:
		if (t->b)
			return "Other";
		return t->a->kind == TY_ARRAY && t->a->sub == ARR_FROZEN && !is_seq(t->a) ? "Slice" : "Ref";
	default: return "Other";
	}
}

/* Is t known, for f's sake? Reports a type parameter. */
static int known(struct tc *c, struct type *t, const char *f, span sp)
{
	if (t->kind == TY_ERROR)
		return 0;
	if (!type_has_generic(t))
		return 1;
	error_at(sp, "reflect.%s needs a type that is known, and %s is a type parameter here: mark fn %s "
		 "#[reflect], so that it is compiled for each type it is called with", f, tys(t),
		 c->fn && c->fn->name ? c->fn->name : "of this body");
	return 0;
}

/* The type arguments of a call of std.reflect's fn k: 1 when all n are
 * there and known. */
static int type_args(struct tc *c, struct node *x, struct node *inst, enum reflect_fn k,
		     struct type **out, uint32_t n)
{
	static const char *const like[] = {
		[RF_KIND] = "<T>()", [RF_IS] = "<A, B>()", [RF_NAME] = "<T>()",
		[RF_FAIL] = "<T>(\"why\")", [RF_VARIANTS] = "<E>()",
	};
	if (!inst || inst->n != n || (k != RF_FAIL && (x->n || x->b))) {
		error_at(x->sp, "reflect.%s is written reflect.%s%s", fn_names[k], fn_names[k], like[k]);
		return 0;
	}
	int ok = 1;
	for (uint32_t i = 0; i < n; i++) {
		out[i] = type_arg(c, inst->list[i]);
		ok = known(c, out[i], fn_names[k], inst->list[i]->sp) && ok;
	}
	return ok;
}

struct type *reflect_type(const struct node *x)
{
	struct reflected *r = x->kind == N_MEMBER && !x->decl ? handle(x->a) : NULL;
	return r && !r->variant && !strcmp(x->name, "Type") ? r->ty : NULL;
}

/* x becomes y, checked as such. */
static void become(struct node *x, struct node *y)
{
	*x = *y;
}

/* ---- names ------------------------------------------------------------------- */

/* The name of a field or variant as a string literal: its #[name], the
 * field's own, a tuple's index. */
static struct node *name_node(struct tc *c, const struct reflected *r)
{
	const struct node *m = r->member;
	if (!m || !m->name) {
		char s[12];
		snprintf(s, sizeof s, "%u", r->index);
		return str_node(c, s);
	}
	for (uint32_t i = 0; m->attrs && i < m->attrs->n; i++)
		if (m->attrs->list[i]->op == ATTR_NAME + 1 && m->attrs->list[i]->n == 1) {
			struct node *s = node_new(c, N_STRING, m->attrs->list[i]->list[0]->sp);
			*s = *m->attrs->list[i]->list[0];
			return s;
		}
	return str_node(c, m->name);
}

int reflect_member(struct tc *c, struct node *x, struct type *want, struct type **t)
{
	struct reflected *r = x->decl ? NULL : handle(x->a);
	if (!r)
		return 0;
	const char *v = x->a->kind == N_IDENT ? x->a->name : "it", *m = x->name;
	struct node *y = NULL;
	if (!strcmp(m, "name")) {
		y = name_node(c, r);
	} else if (!strcmp(m, "index")) {
		y = int_node(c, r->index);
	} else if (r->variant && !strcmp(m, "count")) {
		y = int_node(c, r->member->n);
	} else if (r->variant && !strcmp(m, "named")) {
		y = node_new(c, N_BOOL, x->sp);
		y->op = r->member->flags & NF_RECORD ? TOK_KW_TRUE : TOK_KW_FALSE;
	} else if (!r->variant && !strcmp(m, "value")) {
		if (!r->value) {
			error_at(x->nsp, "%s has no value yet: this block makes it", v);
			*t = t_error;
			return 1;
		}
		y = copy_plain(c, r->value);
		y->sp = y->nsp = x->sp;
	}
	if (!y) {
		*t = t_error;
		if (r->variant && !strcmp(m, "make"))
			error_at(x->nsp, "%s.make takes a block that gives a field's value, as in "
				 "%s.make { f => read(f.name)? }", v, v);
		else if (!r->variant && !strcmp(m, "Type"))
			error_at(x->nsp, "%s.Type is a type, not a value", v);
		else
			error_at(x->nsp, r->variant
				 ? "'%s' is a variant: it has name, index, count, named and make, not '%s'"
				 : "'%s' is a field: it has name, index, value and Type, not '%s'", v, m);
		return 1;
	}
	become(x, y);
	*t = check_expr(c, x, want);
	return 1;
}

/* ---- the calls ---------------------------------------------------------------- */

static struct decl *kind_enum(struct tc *c, const struct node *inst)
{
	struct decl *d = real(bare(inst->a)->decl);
	struct decl *e = symtab_get(&d->mod->items, intern_cstr(&c->p->names, "Kind"));
	return e && e->kind == DK_ENUM ? e : NULL;
}

/* Where the program holds the value fail() is about: Config.point.x. */
static void path_of(struct tc *c, char *buf, size_t n)
{
	const struct reflected *step[REFLECT_MAX_DEPTH + 1];
	uint32_t k = 0;
	if (c->inst_via)
		step[k++] = c->inst_via;
	for (const struct instance *in = c->inst; in; in = in->from)
		if (in->via && k <= REFLECT_MAX_DEPTH)
			step[k++] = in->via;
	size_t len = 0;
	buf[0] = 0;
	/* the innermost struct it is in, and the steps from it */
	while (k-- > 0 && len < n) {
		const struct reflected *r = step[k];
		if (r->variant)
			continue;
		if (!len)
			len = (size_t)snprintf(buf, n, "%s", tys(r->owner));
		if (len >= n)
			break;
		if (r->member && r->member->name)
			len += (size_t)snprintf(buf + len, n - len, ".%s", r->member->name);
		else
			len += (size_t)snprintf(buf + len, n - len, ".%u", r->index);
	}
}

static struct type *fail(struct tc *c, struct node *x, struct node *inst)
{
	struct type *t;
	char title[128], path[256];
	if (!type_args(c, x, inst, RF_FAIL, &t, 1))
		return t_error;
	struct node *why = x->n == 1 && !x->b ? bare(x->list[0]) : NULL;
	if (!why || why->kind != N_STRING) {
		error_at(x->sp, "reflect.fail takes the reason as a string: reflect.fail<T>(\"why\")");
		return t_error;
	}
	const char *s = diag_file(why->sp.file)->text + why->sp.start + 1;
	int n = (int)(why->sp.end - why->sp.start) - 2;
	path_of(c, path, sizeof path);
	const struct instance *top = c->inst;
	while (top && top->from)
		top = top->from;
	if (!top)
		error_at(x->sp, "%.*s: %s", n, s, tys(t));
	else
		error_at(top->at, "%s: %.*s: %s%s%s", fn_title(top->of, title, sizeof title), n, s, path,
			 path[0] ? " is " : "", tys(t));
	c->failed++;
	return t_never;
}

/* v.make { f => value }: the variant v, a value for each field. */
static int make(struct tc *c, struct node *x, struct type **t)
{
	struct node *m = bare(x->a);
	struct reflected *r = m->kind == N_MEMBER && !m->decl ? handle(m->a) : NULL;
	if (!r || !r->variant || strcmp(m->name, "make"))
		return 0;
	struct node *b = x->b, *v = r->member;
	*t = t_error;
	if (x->n || !b || b->op == TOK_KW_FN || b->n > 1) {
		error_at(x->sp, "make takes a block that gives a field's value, as in "
			 "v.make { f => read(f.name)? }");
		return 1;
	}
	struct node *path = node_new(c, N_MEMBER, x->sp), *y = path;
	path->a = type_node(c, r->owner, r->owner->decl->name, x->sp);
	path->a->decl = r->owner->decl;
	path->name = v->name;
	if (v->flags & (NF_RECORD | NF_TUPLE)) {
		int rec = (v->flags & NF_RECORD) != 0;
		y = node_new(c, rec ? N_STRUCT_LIT : N_CALL, x->sp);
		y->a = path;
		y->n = v->n;
		y->list = arena_alloc(&c->p->a, (v->n + 1) * sizeof *y->list);
		for (uint32_t i = 0; i < v->n; i++) {
			struct reflected f = {.owner = r->owner, .index = i,
					      .ty = field_type(r->owner, v->list[i]),
					      .member = rec ? v->list[i] : NULL};
			struct node *val = copy_for(c, b->a, b->n ? b->list[0]->decl : NULL, &f);
			if (val->kind == N_BLOCK && val->n == 1)
				val = val->list[0];
			if (rec) {
				struct node *fi = node_new(c, N_FIELD_INIT, x->sp);
				fi->name = v->list[i]->name;
				fi->a = val;
				val = fi;
			}
			y->list[i] = val;
		}
	}
	become(x, y);
	*t = check_expr(c, x, r->owner);
	return 1;
}

int reflect_call(struct tc *c, struct node *x, struct type *want, struct type **t)
{
	struct node *inst;
	struct type *a[2];
	enum reflect_fn k = called(x, &inst);
	if (k == RF_NONE)
		return make(c, x, t);
	*t = t_error;
	switch (k) {
	case RF_KIND: {
		if (!type_args(c, x, inst, k, a, 1))
			return 1;
		struct decl *e = kind_enum(c, inst);
		if (!e)
			return 1;
		struct node *y = node_new(c, N_MEMBER, x->sp);
		y->a = node_new(c, N_IDENT, x->sp);
		y->a->name = e->name;
		y->a->decl = e;
		y->name = intern_cstr(&c->p->names, kind_of(a[0]));
		become(x, y);
		break;
	}
	case RF_IS: {
		if (!type_args(c, x, inst, k, a, 2))
			return 1;
		struct node *y = node_new(c, N_BOOL, x->sp);
		y->op = a[0] == a[1] ? TOK_KW_TRUE : TOK_KW_FALSE;
		become(x, y);
		break;
	}
	case RF_NAME:
		if (!type_args(c, x, inst, k, a, 1))
			return 1;
		become(x, str_node(c, tys(a[0])));
		break;
	case RF_FAIL:
		*t = fail(c, x, inst);
		return 1;
	default:
		error_at(x->sp, "reflect.%s is what a for loop goes over: for %s in reflect.%s(%s) { … }",
			 fn_names[k], k == RF_FIELDS ? "f" : "v", k == RF_VARIANTS ? "variants<E>" : fn_names[k],
			 k == RF_VARIANTS ? "" : "x");
		return 1;
	}
	*t = check_expr(c, x, want);
	return 1;
}

/* ---- the loops ------------------------------------------------------------------ */

/* Can x be written once for each field: a name and what is reached from it? */
static int is_place(const struct node *x)
{
	while (x->kind == N_PAREN || (x->kind == N_MEMBER && !x->decl) || x->kind == N_INDEX) {
		if (x->kind == N_INDEX && x->b->kind != N_IDENT && x->b->kind != N_INT)
			return 0;
		x = x->a;
	}
	return x->kind == N_IDENT || (x->kind == N_MEMBER && x->decl);
}

/* The value reflect.fields(x) and active(x) go over: the place, borrows of
 * it left out, and its type. NULL after an error. */
static struct node *subject(struct tc *c, struct node *call, enum reflect_fn k, struct type **t)
{
	struct node *x = call->n == 1 && !call->b ? bare(call->list[0]) : NULL;
	while (x && x->kind == N_UNARY && x->op == TOK_AMP)
		x = bare(x->a);
	if (!x || x->kind == N_NAMED_ARG) {
		error_at(call->sp, "reflect.%s takes the value it goes over: reflect.%s(x)", fn_names[k],
			 fn_names[k]);
		return NULL;
	}
	if (!is_place(x)) {
		error_at(x->sp, "reflect.%s goes over a value that has a name: put this one in a let first",
			 fn_names[k]);
		return NULL;
	}
	*t = strip_refs(check_expr(c, copy_plain(c, x), NULL));
	return known(c, *t, fn_names[k], x->sp) ? x : NULL;
}

/* x becomes the bodies, one after the other, as a block with no value. */
static void unroll(struct tc *c, struct node *x, struct node **list, uint32_t n)
{
	struct node *b = node_new(c, N_BLOCK, x->sp);
	list[n] = node_new(c, N_BLOCK, x->sp);
	b->list = list;
	b->n = n + 1;
	become(x, b);
}

/* Nested loops multiply even when no new function is instantiated. */
static int reserve_bodies(struct tc *c, span sp, uint32_t n)
{
	if (n > REFLECT_MAX_BODIES - c->nunrolled) {
		if (!c->inst_full++)
			error_at(sp, "expanding this loop exceeds REFLECT_MAX_BODIES (%d) field and "
				 "variant loop bodies", REFLECT_MAX_BODIES);
		return 0;
	}
	c->nunrolled += n;
	return 1;
}

int reflect_for(struct tc *c, struct node *x, struct type **t)
{
	struct node *inst, *call = bare(x->b);
	enum reflect_fn k = called(call, &inst);
	if (k != RF_FIELDS && k != RF_VARIANTS && k != RF_ACTIVE)
		return 0;
	*t = t_unit;
	struct node *var = bare(x->a);
	if (k != RF_VARIANTS && (inst || call->b)) {
		error_at(call->sp, "reflect.%s is written reflect.%s(x)", fn_names[k], fn_names[k]);
		return 1;
	}
	if (x->d || var->kind != N_IDENT) {
		error_at(x->d ? x->d->sp : var->sp, "a loop over reflect.%s has one variable; its index is "
			 "f.index", fn_names[k]);
		return 1;
	}
	arena *a = &c->p->a;
	struct loopctx lc = {.up = c->loop, .unrolled = 1};
	const struct reflected *saved = c->inst_via;
	struct reflected *h = k == RF_FIELDS && call->n == 1 ? handle(call->list[0]) : NULL;
	struct type *st;
	struct node *place = NULL;

	if (k == RF_VARIANTS) {
		if (!type_args(c, call, inst, k, &st, 1))
			return 1;
	} else if (h && h->variant) {
		if (!h->payload) {
			error_at(call->sp, "a variant of reflect.variants has no values: give them in "
				 "v.make { f => … }, or go over reflect.active(x)");
			return 1;
		}
		st = h->owner;
	} else if (!(place = subject(c, call, k, &st))) {
		return 1;
	}

	if (k == RF_FIELDS) {
		int payload = h && h->variant;
		struct node *sn = payload ? h->member : st->kind == TY_STRUCT ? st->decl->node : NULL;
		if (!payload && st->kind != TY_STRUCT && (st->kind != TY_TUPLE || type_is_busy(st))) {
			error_at(call->sp, "%s has no fields to go over: reflect.fields takes a struct, a "
				 "tuple or a variant of reflect.active", tys(st));
			return 1;
		}
		uint32_t n = sn ? sn->n : st->n, made = 0;
		if (!reserve_bodies(c, call->sp, n))
			return 1;
		struct node **list = arena_alloc(a, (n + 1) * sizeof *list);
		struct reflected *steps = arena_alloc(a, (n + 1) * sizeof *steps);
		for (uint32_t i = 0; i < n; i++) {
			struct reflected f = {.owner = st, .index = i};
			if (sn && (!payload || (sn->flags & NF_RECORD))) {
				if (sn->list[i]->kind != N_FIELD)
					continue;
				f.member = sn->list[i];
			}
			f.ty = sn ? field_type(st, sn->list[i]) : st->list[i];
			if (payload) {
				f.value = h->payload[i];
			} else {
				f.value = node_new(c, N_MEMBER, x->sp);
				f.value->a = place;
				f.value->flags = NF_PUB;   /* whatever its privacy (check.c, member) */
				if (f.member) {
					f.value->name = f.member->name;
				} else {
					char s[12];
					snprintf(s, sizeof s, "%u", i);
					f.value->name = intern_cstr(&c->p->names, s);
				}
			}
			steps[made] = f;
			list[made++] = copy_for(c, x->c, var->decl, &f);
		}
		unroll(c, x, list, made);
		c->loop = &lc;
		int never = 0;
		for (uint32_t i = 0; i < made; i++) {
			c->inst_via = &steps[i];
			never |= check_dropped(c, list[i])->kind == TY_NEVER;
		}
		list[made]->ty = t_unit;
		c->loop = lc.up;
		c->inst_via = saved;
		*t = never ? t_never : t_unit;
		return 1;
	}

	if (st->kind != TY_ENUM || is_varenum(st)) {
		error_at(call->sp, "reflect.%s takes an enum, not %s", fn_names[k], tys(st));
		return 1;
	}
	struct node *en = st->decl->node, *match = NULL;
	if (!reserve_bodies(c, call->sp, en->n))
		return 1;
	struct node **list = arena_alloc(a, (en->n + 1) * sizeof *list);
	if (k == RF_ACTIVE) {
		match = node_new(c, N_MATCH, x->sp);
		match->a = copy_plain(c, place);
	}
	for (uint32_t i = 0; i < en->n; i++) {
		struct node *v = en->list[i];
		struct reflected r = {.variant = 1, .owner = st, .member = v, .index = i};
		if (k == RF_VARIANTS) {
			list[i] = copy_for(c, x->c, var->decl, &r);
			continue;
		}
		r.payload = arena_alloc(a, (v->n + 1) * sizeof *r.payload);
		struct node *pat = node_new(c, N_MEMBER, x->sp);
		pat->a = type_node(c, st, st->decl->name, x->sp);
		pat->a->decl = st->decl;
		pat->name = v->name;
		if (v->flags & (NF_RECORD | NF_TUPLE)) {
			int rec = (v->flags & NF_RECORD) != 0;
			struct node *p = node_new(c, rec ? N_STRUCT_LIT : N_CALL, x->sp);
			p->a = pat;
			p->n = v->n;
			p->list = arena_alloc(a, (v->n + 1) * sizeof *p->list);
			for (uint32_t j = 0; j < v->n; j++) {
				char s[24];
				snprintf(s, sizeof s, "__field%u", j);
				struct node *id = node_new(c, N_IDENT, x->sp);
				struct decl *d = arena_alloc(a, sizeof *d);
				memset(d, 0, sizeof *d);
				d->kind = DK_LOCAL;
				d->name = id->name = intern_cstr(&c->p->names, s);
				d->sp = x->sp;
				d->node = id;
				d->mod = c->mod;
				d->used = 1;
				id->decl = d;
				r.payload[j] = id;
				if (rec) {
					struct node *fi = node_new(c, N_FIELD_INIT, x->sp);
					fi->name = v->list[j]->name;
					fi->a = id;
					id = fi;
				}
				p->list[j] = id;
			}
			pat = p;
		}
		struct node *arm = node_new(c, N_ARM, x->sp);
		arm->a = pat;
		arm->c = copy_for(c, x->c, var->decl, &r);
		list[i] = arm;
	}
	c->loop = &lc;
	if (match) {
		match->list = list;
		match->n = en->n;
		become(x, match);
		c->discard_branches = 1;
		*t = check_expr(c, x, NULL);
	} else {
		unroll(c, x, list, en->n);
		int never = 0;
		for (uint32_t i = 0; i < en->n; i++)
			never |= check_dropped(c, list[i])->kind == TY_NEVER;
		list[en->n]->ty = t_unit;
		*t = never ? t_never : t_unit;
	}
	c->loop = lc.up;
	return 1;
}

/* ---- the branches ----------------------------------------------------------------- */

/* Does the pattern p, of a match on a Kind, name k? -1: it is none. */
static int names_kind(struct tc *c, struct node *p, const struct node *e, const char *k)
{
	p = bare(p);
	if (p->kind == N_BINARY && p->op == TOK_PIPE) {
		int l = names_kind(c, p->a, e, k), r = names_kind(c, p->b, e, k);
		return l < 0 || r < 0 ? -1 : l | r;
	}
	if (p->kind == N_IDENT && p->name == c->underscore)
		return 1;
	if (p->kind == N_MEMBER && !p->decl && p->a->kind == N_IDENT && p->a->decl &&
	    real(p->a->decl)->node == e) {
		for (uint32_t i = 0; i < e->n; i++)
			if (e->list[i]->name == p->name)
				return !strcmp(p->name, k);
		error_at(p->nsp, "enum 'Kind' has no variant '%s'", p->name);
		return -1;
	}
	if (p->kind == N_MEMBER && !p->decl && p->a->kind == N_MEMBER && p->a->decl &&
	    real(p->a->decl)->node == e) {   /* reflect.Kind.Int */
		for (uint32_t i = 0; i < e->n; i++)
			if (e->list[i]->name == p->name)
				return !strcmp(p->name, k);
		error_at(p->nsp, "enum 'Kind' has no variant '%s'", p->name);
		return -1;
	}
	error_at(p->sp, "an arm of match reflect.kind<T>() names kinds, as in reflect.Kind.Int");
	return -1;
}

/* Checks the branch y, which takes the place of x. Its value is dropped when
 * x was a statement. */
static struct type *take(struct tc *c, struct node *x, struct node *y, int dropped,
			 struct type *want)
{
	c->discard_branches = 0;
	become(x, y);
	if (!dropped)
		return check_expr(c, x, want);
	if (x->kind != N_BLOCK)
		return check_expr(c, x, NULL);
	return check_dropped(c, x)->kind == TY_NEVER ? t_never : t_unit;
}

int reflect_match(struct tc *c, struct node *x, struct type *want, struct type **t)
{
	struct node *inst, *call = bare(x->a);
	if (called(call, &inst) != RF_KIND)
		return 0;
	struct type *st;
	*t = t_error;
	if (!type_args(c, call, inst, RF_KIND, &st, 1))
		return 1;
	struct decl *e = kind_enum(c, inst);
	if (!e)
		return 1;
	const char *k = kind_of(st);
	struct node *arm = NULL;
	for (uint32_t i = 0; i < x->n; i++) {
		if (x->list[i]->b) {
			error_at(x->list[i]->b->sp, "an arm of match reflect.kind<T>() is chosen when the "
				 "program is compiled: it takes no 'if'");
			return 1;
		}
		int is = names_kind(c, x->list[i]->a, e->node, k);
		if (is < 0)
			return 1;
		if (is && !arm)
			arm = x->list[i];
	}
	if (!arm) {
		error_at(x->sp, "no arm for %s, which is Kind.%s: add one, or `_ => …`", tys(st), k);
		return 1;
	}
	*t = take(c, x, arm->c, c->discard_branches, want);
	return 1;
}

/* The value of a condition made of reflect.is alone; -1 for any other. */
static int fixed(struct tc *c, struct node *x, int test)
{
	struct node *inst;
	struct type *a[2];
	x = bare(x);
	if (x->kind == N_UNARY && x->op == TOK_BANG) {
		int v = fixed(c, x->a, test);
		return v < 0 ? v : !v;
	}
	if (x->kind == N_BINARY && (x->op == TOK_AND_AND || x->op == TOK_OR_OR)) {
		int l = fixed(c, x->a, test), r = fixed(c, x->b, test);
		return l < 0 || r < 0 ? -1 : x->op == TOK_AND_AND ? l & r : l | r;
	}
	if (called(x, &inst) != RF_IS)
		return -1;
	if (test)
		return 1;
	return type_args(c, x, inst, RF_IS, a, 2) ? a[0] == a[1] : -1;
}

int reflect_if(struct tc *c, struct node *x, struct type *want, struct type **t)
{
	if (x->a->kind == N_LET_COND || fixed(c, x->a, 1) < 0)
		return 0;
	int v = fixed(c, x->a, 0);
	*t = t_error;
	if (v < 0)
		return 1;
	*t = take(c, x, v ? x->b : x->c ? x->c : node_new(c, N_BLOCK, x->sp),
		  c->discard_branches || !x->c, want);
	return 1;
}
