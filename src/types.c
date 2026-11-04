/* Type checker, part 1: interned types, type expressions, layouts, the
 * declaration and signature stages, and the driver (types_check). Bodies
 * are in check.c, the affine dataflow pass in affine.c. */

#include "types_impl.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* ---- interning ----------------------------------------------------------- */

static struct {
	struct type **slots;
	uint32_t cap, count;
	arena a;
} tab;

struct type *t_error, *t_unit, *t_never, *t_bool, *t_intlit, *t_usize, *t_u8, *t_type;

static uint32_t mix(uint32_t h, uintptr_t v)
{
	h ^= (uint32_t)v + 0x9e3779b9u + (h << 6) + (h >> 2);
	h ^= (uint32_t)(v >> 16 >> 16);
	return h * 0x01000193u;
}

static uint32_t key_hash(const struct type *k)
{
	uint32_t h = 2166136261u;
	h = mix(h, k->kind);
	h = mix(h, k->sub);
	h = mix(h, k->flags);
	h = mix(h, k->bits);
	h = mix(h, k->len);
	h = mix(h, (uintptr_t)k->name);
	h = mix(h, (uintptr_t)k->a);
	h = mix(h, (uintptr_t)k->b);
	h = mix(h, (uintptr_t)k->decl);
	h = mix(h, (uintptr_t)k->node);
	for (uint32_t i = 0; i < k->n; i++)
		h = mix(h, (uintptr_t)k->list[i]);
	for (uint32_t i = 0; k->offs && i < k->n; i++)
		h = mix(h, k->offs[i] + 1);
	return h;
}

static int key_eq(const struct type *x, const struct type *k)
{
	if (x->kind != k->kind || x->sub != k->sub || x->flags != k->flags ||
	    x->bits != k->bits || x->len != k->len || x->name != k->name || x->a != k->a ||
	    x->b != k->b || x->decl != k->decl || x->node != k->node || x->n != k->n)
		return 0;
	for (uint32_t i = 0; i < k->n; i++)
		if (x->list[i] != k->list[i])
			return 0;
	if (!x->offs != !k->offs)
		return 0;
	for (uint32_t i = 0; k->offs && i < k->n; i++)
		if (x->offs[i] != k->offs[i])
			return 0;
	return 1;
}

struct type *type_intern(const struct type *key)
{
	if (tab.count * 2 >= tab.cap) {
		uint32_t ncap = tab.cap ? tab.cap * 2 : 1024;
		/* In the types' arena: the old table stays behind, at most
		 * as much again as the live one. */
		struct type **ns = arena_alloc(&tab.a, ncap * sizeof *ns);
		for (uint32_t i = 0; i < tab.cap; i++) {
			struct type *t = tab.slots[i];
			if (!t)
				continue;
			uint32_t j = t->hash & (ncap - 1);
			while (ns[j])
				j = (j + 1) & (ncap - 1);
			ns[j] = t;
		}
		tab.slots = ns;
		tab.cap = ncap;
	}
	uint32_t h = key_hash(key);
	uint32_t i = h & (tab.cap - 1);
	for (; tab.slots[i]; i = (i + 1) & (tab.cap - 1))
		if (tab.slots[i]->hash == h && key_eq(tab.slots[i], key))
			return tab.slots[i];
	struct type *t = arena_alloc(&tab.a, sizeof *t);
	*t = *key;
	t->hash = h;
	t->laid = 0;
	if (key->n) {
		t->list = arena_alloc(&tab.a, key->n * sizeof *t->list);
		memcpy(t->list, key->list, key->n * sizeof *t->list);
	}
	if (key->n && key->offs) {
		t->offs = arena_alloc(&tab.a, key->n * sizeof *t->offs);
		memcpy(t->offs, key->offs, key->n * sizeof *t->offs);
	}
	tab.slots[i] = t;
	tab.count++;
	return t;
}

void types_reset(void)
{
	arena_free(&tab.a);
	memset(&tab, 0, sizeof tab);
	t_error = NULL;
}

static struct type *t_simple(int kind)
{
	struct type k = {.kind = (uint8_t)kind};
	return type_intern(&k);
}

/* Integer types: name, width, flags. usize and isize are the target's
 * address width. */
static const struct {
	const char *name;
	uint16_t bits;
	uint8_t flags;
} int_types[] = {
	{"u8", 8, 0}, {"u16", 16, 0}, {"u32", 32, 0}, {"u64", 64, 0},
	{"i8", 8, INT_SIGNED}, {"i16", 16, INT_SIGNED}, {"i32", 32, INT_SIGNED},
	{"i64", 64, INT_SIGNED},
	{"usize", TARGET_USIZE_BITS, 0}, {"isize", TARGET_USIZE_BITS, INT_SIGNED},
	{"u16le", 16, INT_ENDIAN}, {"u16be", 16, INT_ENDIAN}, {"u32le", 32, INT_ENDIAN},
	{"u32be", 32, INT_ENDIAN}, {"u64le", 64, INT_ENDIAN}, {"u64be", 64, INT_ENDIAN},
	{"i16le", 16, INT_ENDIAN | INT_SIGNED}, {"i16be", 16, INT_ENDIAN | INT_SIGNED},
	{"i32le", 32, INT_ENDIAN | INT_SIGNED}, {"i32be", 32, INT_ENDIAN | INT_SIGNED},
	{"i64le", 64, INT_ENDIAN | INT_SIGNED}, {"i64be", 64, INT_ENDIAN | INT_SIGNED},
	{"varint", 0, INT_VAR},
};

static intern_table *names;  /* the program's, for interning type names */

static struct type *t_int_named(const char *name)
{
	for (size_t i = 0; i < sizeof int_types / sizeof *int_types; i++) {
		if (strcmp(int_types[i].name, name) == 0) {
			struct type k = {.kind = TY_INT, .bits = int_types[i].bits,
					 .flags = int_types[i].flags,
					 .name = intern_cstr(names, int_types[i].name)};
			return type_intern(&k);
		}
	}
	return NULL;
}

static void init_types(struct program *p)
{
	names = &p->names;
	t_error = t_simple(TY_ERROR);
	t_unit = t_simple(TY_UNIT);
	t_never = t_simple(TY_NEVER);
	t_bool = t_simple(TY_BOOL);
	t_intlit = t_simple(TY_INTLIT);
	t_type = t_simple(TY_TYPE);
	t_usize = t_int_named("usize");
	t_u8 = t_int_named("u8");
}

struct type *t_array(struct type *elem, int mode, uint32_t len, struct decl *lendecl)
{
	struct type k = {.kind = TY_ARRAY, .a = elem, .sub = (uint8_t)mode, .len = len,
			 .decl = lendecl};
	return type_intern(&k);
}

struct type *t_ref(struct type *target, int mut, const char *space, struct type *link)
{
	struct type k = {.kind = TY_REF, .a = target, .sub = (uint8_t)(mut ? REF_MUT : 0),
			 .name = space, .b = link};
	return type_intern(&k);
}

struct type *t_option(struct type *a)
{
	struct type k = {.kind = TY_OPTION, .a = a};
	return type_intern(&k);
}

struct type *t_result(struct type *ok, struct type *err)
{
	struct type k = {.kind = TY_RESULT, .a = ok, .b = err};
	return type_intern(&k);
}

struct type *t_tuple(struct type **elems, uint32_t n)
{
	if (n == 0)
		return t_unit;
	struct type k = {.kind = TY_TUPLE, .list = elems, .n = n};
	return type_intern(&k);
}

struct type *t_busy(struct decl *fn, struct type **params, uint32_t n)
{
	struct type k = {.kind = TY_TUPLE, .list = params, .n = n, .decl = fn};
	return type_intern(&k);
}

int type_is_busy(const struct type *t)
{
	return t && t->kind == TY_TUPLE && t->decl;
}

const char *busy_field_name(const struct type *t, uint32_t k)
{
	const struct node *fn = t->decl->node;
	return fn && fn->kind == N_FN && k < fn->n ? fn->list[k]->name : NULL;
}

int tuple_field(const struct type *t, const char *name)
{
	if (!t || t->kind != TY_TUPLE || !name)
		return -1;
	if (t->decl) {
		for (uint32_t k = 0; k < t->n; k++)
			if (busy_field_name(t, k) == name)
				return (int)k;
		return -1;
	}
	char *end;
	unsigned long k = strtoul(name, &end, 10);
	return *end || end == name || k >= t->n ? -1 : (int)k;
}

int is_or_else(const struct node *x)
{
	const struct node *m = x && x->kind == N_CALL ? x->a : NULL;
	return m && m->kind == N_MEMBER && !m->decl && x->b && m->name && m->op == 1 &&
	       !strcmp(m->name, "or_else") && m->a->ty && m->a->ty->kind == TY_RESULT;
}

struct type *t_fn(struct type **params, uint32_t n, struct type *ret, int async)
{
	struct type k = {.kind = TY_FN, .list = params, .n = n, .a = ret,
			 .sub = (uint8_t)(async ? FN_ASYNC : 0)};
	return type_intern(&k);
}

struct type *t_named(int kind, struct decl *d, struct type **args, uint32_t n)
{
	struct type k = {.kind = (uint8_t)kind, .decl = d, .list = args, .n = n, .name = d->name};
	return type_intern(&k);
}

struct type *t_wrap(int kind, struct type *a)
{
	struct type k = {.kind = (uint8_t)kind, .a = a};
	return type_intern(&k);
}

struct type *t_opaque(const char *name, struct type **args, uint32_t n)
{
	struct type k = {.kind = TY_OPAQUE, .name = intern_cstr(names, name), .list = args, .n = n};
	return type_intern(&k);
}

struct type *t_unitq(const char *name)
{
	struct type k = {.kind = TY_UNITQ, .name = intern_cstr(names, name)};
	return type_intern(&k);
}

/* ---- printing ------------------------------------------------------------ */

struct sbuf {
	char *p;
	size_t n, len;
};

static void put(struct sbuf *b, const char *s)
{
	while (*s) {
		if (b->len + 1 < b->n)
			b->p[b->len] = *s;
		b->len++;
		s++;
	}
	if (b->n)
		b->p[b->len < b->n ? b->len : b->n - 1] = 0;
}

static void put_type(struct sbuf *b, const struct type *t);

static void put_list(struct sbuf *b, struct type **l, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		if (i)
			put(b, ", ");
		put_type(b, l[i]);
	}
}

static void put_type(struct sbuf *b, const struct type *t)
{
	char num[32];
	if (!t) {
		put(b, "?");
		return;
	}
	switch (t->kind) {
	case TY_ERROR: put(b, "{unknown}"); return;
	case TY_UNIT: put(b, "()"); return;
	case TY_NEVER: put(b, "never"); return;
	case TY_BOOL: put(b, "bool"); return;
	case TY_INTLIT: put(b, "integer literal"); return;
	case TY_TYPE: put(b, "type"); return;
	case TY_INT: case TY_FLOAT: case TY_UNITQ:
		put(b, t->name);
		return;
	case TY_ARRAY:
		put(b, "[");
		put_type(b, t->a);
		switch (t->sub) {
		case ARR_FIXED: put(b, "; "); break;
		case ARR_CAP: put(b, "; .."); break;
		case ARR_GROW: put(b, "; >.."); break;
		case ARR_SHRINK: put(b, "; >..<"); break;
		default: break;
		}
		if (t->sub == ARR_FIXED || t->sub == ARR_CAP) {
			if (t->decl) {
				put(b, t->decl->name);
			} else {
				snprintf(num, sizeof num, "%u", t->len);
				put(b, num);
			}
		}
		put(b, "]");
		return;
	case TY_REF:
		if (t->b) {
			put(b, "&<");
			put_type(b, t->b);
			put(b, "> ");
		} else {
			put(b, "&");
			if (t->sub & REF_MUT)
				put(b, "mut ");
			if (t->name) {
				put(b, t->name);
				put(b, " ");
			}
		}
		put_type(b, t->a);
		return;
	case TY_OPTION:
		put(b, "Option<");
		put_type(b, t->a);
		put(b, ">");
		return;
	case TY_RESULT:
		put(b, "Result<");
		put_type(b, t->a);
		put(b, ", ");
		put_type(b, t->b);
		put(b, ">");
		return;
	case TY_TUPLE:
		if (t->name) {  /* a state struct (types.h) */
			put(b, t->name);
			return;
		}
		if (t->decl) {  /* Busy<f> (types.h) */
			put(b, "Busy<");
			put(b, t->decl->name);
			put(b, ">");
			return;
		}
		put(b, "(");
		put_list(b, t->list, t->n);
		if (t->n == 1)
			put(b, ",");
		put(b, ")");
		return;
	case TY_FN:
		put(b, t->sub & FN_ASYNC ? "async fn(" : "fn(");
		put_list(b, t->list, t->n);
		put(b, ")");
		if (t->a && t->a->kind != TY_UNIT) {
			put(b, " -> ");
			put_type(b, t->a);
		}
		return;
	case TY_STRUCT: case TY_ENUM: case TY_OPAQUE:
		put(b, t->name);
		if (t->n) {
			put(b, "<");
			put_list(b, t->list, t->n);
			put(b, ">");
		}
		return;
	case TY_GENERIC:
		put(b, t->decl->name);
		return;
	case TY_FUTURE:
		put(b, "Future<");
		put_type(b, t->a);
		put(b, ">");
		return;
	case TY_HANDLE:
		put(b, "Handle<");
		put_type(b, t->a);
		put(b, ">");
		return;
	case TY_RANGE:
		put(b, "Range<");
		put_type(b, t->a);
		put(b, ">");
		return;
	case TY_BITS:
		put(b, "bits(");
		put_type(b, t->a);
		put(b, ")");
		return;
	}
}

const char *type_str(const struct type *t, char *buf, size_t n)
{
	struct sbuf b = {buf, n, 0};
	if (n)
		buf[0] = 0;
	put_type(&b, t);
	return buf;
}

const char *tys(const struct type *t)
{
	static char bufs[8][160];
	static int k;
	k = (k + 1) & 7;
	return type_str(t, bufs[k], sizeof bufs[k]);
}

/* ---- helpers ------------------------------------------------------------- */

int ty_match(const struct type *w, const struct type *g)
{
	if (w == g || !w || !g || w->kind == TY_ERROR || g->kind == TY_ERROR)
		return 1;
	if (w->kind != g->kind || w->sub != g->sub || w->flags != g->flags ||
	    w->bits != g->bits || w->name != g->name || w->decl != g->decl ||
	    w->node != g->node || w->n != g->n || w->len != g->len)
		return 0;
	if (!ty_match(w->a, g->a) || !ty_match(w->b, g->b))
		return 0;
	for (uint32_t i = 0; i < w->n; i++)
		if (!ty_match(w->list[i], g->list[i]))
			return 0;
	return 1;
}

struct type *strip_refs(struct type *t)
{
	while (t && t->kind == TY_REF)
		t = t->a;
	return t;
}

int is_int(const struct type *t)
{
	return t && (t->kind == TY_INT || t->kind == TY_INTLIT);
}

int has_int_bound(const struct type *t)
{
	if (!t || t->kind != TY_GENERIC || !t->decl->node)
		return 0;
	struct node *b = t->decl->node->a;
	return b && b->kind == N_IDENT && strcmp(b->name, "Int") == 0;
}

struct node *struct_node(const struct type *t)
{
	if (!t || (t->kind != TY_STRUCT && t->kind != TY_ENUM))
		return NULL;
	return t->decl->node;
}

struct node *find_field(struct node *s, const char *name)
{
	for (uint32_t i = 0; s && i < s->n; i++)
		if (s->list[i]->kind == N_FIELD && s->list[i]->name == name)
			return s->list[i];
	return NULL;
}

struct node *find_variant(struct node *e, const char *name)
{
	for (uint32_t i = 0; e && i < e->n; i++)
		if (e->list[i]->name == name)
			return e->list[i];
	return NULL;
}

int known_space(const char *s)
{
	return !strcmp(s, "flash") || !strcmp(s, "ram") || !strcmp(s, "eeprom") ||
	       !strcmp(s, "mapped");
}

/* ---- integer literals and constants -------------------------------------- */

int int_literal(const struct node *x, uint64_t *v)
{
	const struct source_file *f = diag_file(x->sp.file);
	const char *s = f->text + x->sp.start, *e = f->text + x->sp.end;
	int base = 10;
	uint64_t r = 0;
	if (e - s > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
		base = 16, s += 2;
	else if (e - s > 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B'))
		base = 2, s += 2;
	for (; s < e; s++) {
		int d;
		if (*s == '_')
			continue;
		if (*s >= '0' && *s <= '9')
			d = *s - '0';
		else if (*s >= 'a' && *s <= 'f')
			d = *s - 'a' + 10;
		else if (*s >= 'A' && *s <= 'F')
			d = *s - 'A' + 10;
		else
			return -1;
		if (d >= base || r > (UINT64_MAX - (uint64_t)d) / (uint64_t)base)
			return -1;
		r = r * (uint64_t)base + (uint64_t)d;
	}
	*v = r;
	return 0;
}

int int_fits(const struct type *t, int64_t v, int neg)
{
	if (t->kind != TY_INT || (t->flags & INT_VAR))
		return 1;
	unsigned bits = t->bits;
	if (t->flags & INT_SIGNED) {
		if (bits >= 64)
			return 1;
		int64_t lo = -((int64_t)1 << (bits - 1)), hi = ((int64_t)1 << (bits - 1)) - 1;
		return v >= lo && v <= hi;
	}
	if (neg && v < 0)
		return 0;
	if (bits >= 64)
		return 1;
	return (uint64_t)v <= (((uint64_t)1 << bits) - 1);
}

/* Evaluates an integer constant expression. Returns 0 with *v set, 1 if
 * the value is a comptime parameter (*sym set), -1 if it is not a
 * constant. */
int const_int(struct tc *c, struct node *x, int64_t *v, struct decl **sym)
{
	int64_t a, b;
	uint64_t u;
	if (!x)
		return -1;
	switch (x->kind) {
	case N_INT:
		if (int_literal(x, &u) != 0 || u > INT64_MAX)
			return -1;
		*v = (int64_t)u;
		return 0;
	case N_PAREN:
		return const_int(c, x->a, v, sym);
	case N_UNARY:
		if (x->op == TOK_KW_COMPTIME)
			return const_int(c, x->a, v, sym);
		if (x->op != TOK_MINUS || const_int(c, x->a, &a, sym) != 0)
			return -1;
		*v = -a;
		return 0;
	case N_CAST:
		return const_int(c, x->a, v, sym);
	case N_IDENT: case N_MEMBER: {
		struct decl *d = x->decl;
		if (!d)
			return -1;
		if (d->kind == DK_PARAM || d->kind == DK_GENERIC) {
			if (sym)
				*sym = d;
			return 1;
		}
		if (d->kind != DK_CONST || !d->node || d->busy)
			return -1;
		d->busy = 1;
		int r = const_int(c, d->node->c, v, sym);
		d->busy = 0;
		return r;
	}
	case N_BINARY: {
		int ra = const_int(c, x->a, &a, sym), rb = const_int(c, x->b, &b, sym);
		if (ra != 0 || rb != 0)
			return ra == 1 || rb == 1 ? 1 : -1;
		switch (x->op) {
		case TOK_PLUS: case TOK_PLUS_WRAP: *v = a + b; return 0;
		case TOK_MINUS: case TOK_MINUS_WRAP: *v = a - b; return 0;
		case TOK_STAR: case TOK_STAR_WRAP: *v = a * b; return 0;
		case TOK_SLASH: if (!b) return -1; *v = a / b; return 0;
		case TOK_PERCENT: if (!b) return -1; *v = a % b; return 0;
		case TOK_SHL: *v = (int64_t)((uint64_t)a << (b & 63)); return 0;
		case TOK_SHR: *v = a >> (b & 63); return 0;
		case TOK_AMP: *v = a & b; return 0;
		case TOK_PIPE: *v = a | b; return 0;
		case TOK_CARET: *v = a ^ b; return 0;
		default: return -1;
		}
	}
	default:
		return -1;
	}
}

/* ---- type expressions ---------------------------------------------------- */

static struct type *named_builtin(struct tc *c, struct node *x, const char *name)
{
	struct type *t = t_int_named(name);
	if (t)
		return t;
	if (!strcmp(name, "bool"))
		return t_bool;
	if (!strcmp(name, "never"))
		return t_never;
	if (!strcmp(name, "type"))
		return t_type;
	if (!strcmp(name, "f32") || !strcmp(name, "f64")) {
		struct type k = {.kind = TY_FLOAT, .bits = name[1] == '3' ? 32 : 64,
				 .name = intern_cstr(names, name)};
		return type_intern(&k);
	}
	if (!strcmp(name, "Duration") || !strcmp(name, "Frequency") || !strcmp(name, "Voltage") ||
	    !strcmp(name, "Cycles"))
		return t_unitq(name);
	if (!strcmp(name, "Str"))
		return t_opaque("Str", NULL, 0);
	if (!strcmp(name, "Option") || !strcmp(name, "Result") || !strcmp(name, "Atomic") ||
	    !strcmp(name, "Critical") || !strcmp(name, "Handle")) {
		error_at(x->sp, "'%s' needs type arguments, as in %s<u8>", name, name);
		return t_error;
	}
	error_at(x->sp, "'%s' is not a type", name);
	return t_error;
}

static struct type *alias_type(struct tc *c, struct decl *d, struct node *use)
{
	if (d->ty)
		return d->ty;
	if (d->busy) {
		error_at(use->sp, "type alias '%s' refers to itself", d->name);
		return d->ty = t_error;
	}
	if (d->node->a) {  /* generic aliases need comptime substitution */
		return t_error;
	}
	d->busy = 1;
	struct module *saved = c->mod;
	c->mod = d->mod;
	struct type *t = ty_expr(c, d->node->b);
	c->mod = saved;
	d->busy = 0;
	return d->ty = t;
}

/* A name used as a type: IDENT, or MEMBER naming a module's item. */
static struct type *type_name(struct tc *c, struct node *x, struct type **args, uint32_t n)
{
	struct decl *d = x->decl;
	if (!d)
		return t_error;  /* the resolver reported it */
	switch (d->kind) {
	case DK_BUILTIN:
		if (n) {
			const char *s = d->name;
			if (!strcmp(s, "Option") && n == 1)
				return t_option(args[0]);
			if (!strcmp(s, "Result") && n == 2)
				return t_result(args[0], args[1]);
			if (!strcmp(s, "Handle") && n == 1)
				return t_wrap(TY_HANDLE, args[0]);
			if ((!strcmp(s, "Atomic") || !strcmp(s, "Critical")) && n == 1)
				return t_opaque(s, args, n);
			error_at(x->sp, "'%s' does not take %u type argument%s", s, n, n == 1 ? "" : "s");
			return t_error;
		}
		return named_builtin(c, x, d->name);
	case DK_STRUCT: case DK_ENUM: {
		struct node *g = d->node->a;
		uint32_t want = g ? g->n : 0;
		if (want != n) {
			error_at(x->sp, "'%s' takes %u type argument%s, found %u", d->name, want,
				 want == 1 ? "" : "s", n);
			return t_error;
		}
		return t_named(d->kind == DK_STRUCT ? TY_STRUCT : TY_ENUM, d, args, n);
	}
	case DK_TYPE:
		return alias_type(c, d, x);
	case DK_GENERIC: {
		struct type k = {.kind = TY_GENERIC, .decl = d};
		return type_intern(&k);
	}
	case DK_PARAM:   /* a comptime `T: type` parameter: known per call */
	case DK_ERROR:
		return t_error;
	default:
		error_at(x->sp, "'%s' is not a type", d->name);
		return t_error;
	}
}

static struct type *array_type(struct tc *c, struct node *x)
{
	struct type *elem = ty_expr(c, x->a);
	int mode;
	switch (x->op) {
	case 0: return t_array(elem, ARR_FROZEN, 0, NULL);
	case TOK_GROW: return t_array(elem, ARR_GROW, 0, NULL);
	case TOK_GROW_SHRINK: return t_array(elem, ARR_SHRINK, 0, NULL);
	case TOK_DOTDOT: mode = ARR_CAP; break;
	default: mode = ARR_FIXED; break;
	}
	int64_t v = 0;
	struct decl *sym = NULL;
	int r = const_int(c, x->b, &v, &sym);
	if (r == 1)
		return t_array(elem, mode, 0, sym);
	if (r != 0) {
		error_at(x->b->sp, "array length must be a constant");
		return t_error;
	}
	if (v < 0 || v > 0xffffff) {
		error_at(x->b->sp, "array length %lld is out of range", (long long)v);
		return t_error;
	}
	return t_array(elem, mode, (uint32_t)v, NULL);
}

struct type *ty_expr(struct tc *c, struct node *x)
{
	struct type *t;
	if (!x)
		return t_unit;
	switch (x->kind) {
	case N_IDENT: case N_MEMBER:
		t = type_name(c, x, NULL, 0);
		break;
	case N_INST: {
		struct type *args[16];
		uint32_t n = x->n < 16 ? x->n : 16;
		for (uint32_t i = 0; i < n; i++)
			args[i] = ty_expr(c, x->list[i]);
		t = type_name(c, x->a, args, n);
		break;
	}
	case N_CALL:  /* a type function, Pool(Node, 64): evaluated at comptime */
		t = t_error;
		break;
	case N_TY_ARRAY:
		t = array_type(c, x);
		break;
	case N_TY_REF: {
		struct type *target = ty_expr(c, x->a);
		struct type *link = x->c ? ty_expr(c, x->c) : NULL;
		const char *space = x->b ? x->b->name : NULL;
		if (space && !known_space(space)) {
			error_at(x->b->sp, "unknown memory space '%s'; expected flash, ram, eeprom "
				 "or mapped", space);
			space = NULL;
		}
		if (space && !strcmp(space, "flash") && (x->flags & NF_MUT))
			error_at(x->sp, "flash is read-only, so '&mut flash' cannot exist");
		if (link && link->kind != TY_ERROR &&
		    (link->kind != TY_INT || (link->flags & (INT_SIGNED | INT_ENDIAN | INT_VAR))))
			error_at(x->c->sp, "a relative link is stored as an unsigned integer, not %s",
				 tys(link));
		t = t_ref(target, x->flags & NF_MUT, space, link);
		if (x->flags & NF_OPT)
			t = t_option(t);
		break;
	}
	case N_TY_OPT:
		t = t_option(ty_expr(c, x->a));
		break;
	case N_TY_TUPLE: {
		struct type *el[16];
		uint32_t n = x->n < 16 ? x->n : 16;
		for (uint32_t i = 0; i < n; i++)
			el[i] = ty_expr(c, x->list[i]);
		t = t_tuple(el, n);
		break;
	}
	case N_TY_FN: {
		struct type *ps[16];
		uint32_t n = x->n < 16 ? x->n : 16;
		for (uint32_t i = 0; i < n; i++)
			ps[i] = ty_expr(c, x->list[i]);
		t = t_fn(ps, n, x->a ? ty_expr(c, x->a) : t_unit, 0);
		break;
	}
	case N_TY_BITS: {
		struct type k = {.kind = TY_BITS, .a = ty_expr(c, x->a), .node = x};
		t = type_intern(&k);
		break;
	}
	case N_TY_SHARED:
		t = ty_expr(c, x->a);
		break;
	case N_TY_VARMODE:
		error_at(x->sp, "variable-mode enums are not in Phase 1; use the fixed mode");
		t = t_error;
		break;
	case N_ERROR:
		t = t_error;
		break;
	default:
		error_at(x->sp, "expected a type");
		t = t_error;
		break;
	}
	x->ty = t;
	return t;
}

/* ---- generics ------------------------------------------------------------ */

struct type *subst(struct type *t, const struct node *gens, struct type **args, uint32_t n)
{
	if (!t || !gens || !n)
		return t;
	struct type k, *l[16];
	switch (t->kind) {
	case TY_GENERIC:
		for (uint32_t i = 0; i < gens->n && i < n; i++)
			if (gens->list[i]->decl == t->decl)
				return args[i] ? args[i] : t_error;
		return t;
	case TY_ARRAY: case TY_REF: case TY_OPTION: case TY_RESULT: case TY_FN:
	case TY_TUPLE: case TY_STRUCT: case TY_ENUM: case TY_FUTURE: case TY_HANDLE:
	case TY_RANGE: case TY_OPAQUE: case TY_BITS:
		k = *t;
		k.a = subst(t->a, gens, args, n);
		k.b = subst(t->b, gens, args, n);
		for (uint32_t i = 0; i < t->n && i < 16; i++)
			l[i] = subst(t->list[i], gens, args, n);
		k.list = l;
		return type_intern(&k);
	default:
		return t;
	}
}

/* field: an N_FIELD of a struct or record variant, or a payload type node
 * of a tuple variant, already given ->ty by the declaration stage. */
struct type *field_type(struct type *st, struct node *field)
{
	struct node *s = struct_node(st);
	struct type *t = field->ty ? field->ty : t_error;
	return s ? subst(t, s->a, st->list, st->n) : t;
}

/* ---- layouts ------------------------------------------------------------- */

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

static const char *layout_name(struct node *s)
{
	return s && s->kind == N_STRUCT && s->b ? s->b->name : NULL;
}

/* Lays out fields in order. pack: alignment 1, no padding. offs gets each
 * field's offset, UINT32_MAX after a variable-size field. */
static int lay_fields(struct type **ft, uint32_t n, int pack, uint32_t *offs,
		      uint32_t *size, uint32_t *align, int *var)
{
	uint32_t off = 0, al = 1;
	*var = 0;
	for (uint32_t i = 0; i < n; i++) {
		if (type_layout(ft[i]) != 0)
			return -1;
		uint32_t fa = pack ? 1 : ft[i]->align;
		if (fa > al)
			al = fa;
		if (*var) {
			if (offs)
				offs[i] = UINT32_MAX;
		} else {
			off = align_up(off, fa);
			if (offs)
				offs[i] = off;
			off += ft[i]->size;
		}
		if (ft[i]->varsize)
			*var = 1;
	}
	*size = align_up(off, al);
	*align = al;
	return 0;
}

#define MAX_FIELDS 256

static uint32_t struct_fields(struct type *t, struct type **ft)
{
	struct node *s = struct_node(t);
	uint32_t n = 0;
	for (uint32_t i = 0; s && i < s->n && n < MAX_FIELDS; i++)
		if (s->list[i]->kind == N_FIELD)
			ft[n++] = field_type(t, s->list[i]);
	return n;
}

/* Payload types of a variant (tuple or record). */
static uint32_t variant_fields(struct type *e, struct node *v, struct type **ft)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < v->n && n < MAX_FIELDS; i++)
		ft[n++] = field_type(e, v->list[i]);
	return n;
}

static int64_t variant_value(struct tc *c, struct node *v, int64_t prev)
{
	int64_t val;
	if (v->a && const_int(c, v->a, &val, NULL) == 0)
		return val;
	return prev + 1;
}

static uint32_t enum_tag_size(struct type *t)
{
	struct node *e = struct_node(t);
	int64_t prev = -1, max = 0;
	for (uint32_t i = 0; i < e->n; i++) {
		prev = variant_value(NULL, e->list[i], prev);
		if (prev > max)
			max = prev;
	}
	return max > 0xff ? 2 : 1;
}

int type_layout(struct type *t)
{
	if (t->laid == 2)
		return 0;
	if (t->laid == 1)
		return -1;
	t->laid = 1;
	uint32_t size = 0, align = 1;
	int var = 0, rc = 0;
	struct type *ft[MAX_FIELDS];
	switch (t->kind) {
	case TY_BOOL:
		size = 1;
		break;
	case TY_INT:
		if (t->flags & INT_VAR)
			var = 1;
		else
			size = align = t->bits / 8;
		break;
	case TY_FLOAT:
		size = align = t->bits / 8;
		break;
	case TY_UNITQ:
		/* Duration: u64 ns (292 years, the comptime unit, so nothing
		 * converts); Frequency: u32 Hz; Voltage: u16 mV; Cycles: u32. */
		size = align = t->name[0] == 'D' ? 8 : t->name[0] == 'V' ? 2 : 4;
		break;
	case TY_ARRAY:
		if ((rc = type_layout(t->a)) != 0)
			break;
		align = t->a->align;
		if (t->a->varsize || t->decl) {
			var = 1;
		} else if (t->sub == ARR_FIXED) {
			size = align_up(t->a->size, t->a->align) * t->len;
		} else if (t->sub == ARR_CAP) {
			uint32_t pre = t->len > 0xff ? 2 : 1;
			if (pre > align)
				align = pre;
			size = align_up(align_up(pre, t->a->align) +
					align_up(t->a->size, t->a->align) * t->len, align);
		} else {
			var = 1;
		}
		break;
	case TY_REF:
		if (t->b) {
			if ((rc = type_layout(t->b)) == 0)
				size = align = t->b->size;
		} else {
			struct type *tg = t->a;
			int fat = tg->kind == TY_ARRAY && tg->sub != ARR_FIXED && tg->sub != ARR_CAP;
			size = TARGET_PTR_SIZE * (fat ? 2 : 1);
			align = TARGET_PTR_SIZE;
		}
		break;
	case TY_OPTION:
		if ((rc = type_layout(t->a)) != 0)
			break;
		if (t->a->kind == TY_REF) {  /* never null: 0 is None */
			size = t->a->size;
			align = t->a->align;
		} else {
			align = t->a->align;
			size = align_up(align_up(1, align) + t->a->size, align);
			var = t->a->varsize;
		}
		break;
	case TY_RESULT:
		if ((rc = type_layout(t->a)) != 0 || (rc = type_layout(t->b)) != 0)
			break;
		align = t->a->align > t->b->align ? t->a->align : t->b->align;
		size = t->a->size > t->b->size ? t->a->size : t->b->size;
		size = align_up(align_up(1, align) + size, align);
		var = t->a->varsize || t->b->varsize;
		break;
	case TY_TUPLE:  /* a named one is a state struct: byte-aligned (types.h) */
		rc = lay_fields(t->list, t->n, t->name != NULL, NULL, &size, &align, &var);
		if (rc == 0 && t->offs) {
			size = 0;
			for (uint32_t i = 0; i < t->n; i++)
				if (t->offs[i] + t->list[i]->size > size)
					size = t->offs[i] + t->list[i]->size;
		}
		break;
	case TY_STRUCT: {
		const char *l = layout_name(struct_node(t));
		int pack = l && (!strcmp(l, "wire") || !strcmp(l, "packed"));
		uint32_t n = struct_fields(t, ft);
		rc = lay_fields(ft, n, pack, NULL, &size, &align, &var);
		break;
	}
	case TY_ENUM: {
		struct node *e = struct_node(t);
		uint32_t tag = enum_tag_size(t), psize = 0, palign = 1;
		for (uint32_t i = 0; i < e->n && rc == 0; i++) {
			uint32_t s, a;
			int v;
			uint32_t n = variant_fields(t, e->list[i], ft);
			rc = lay_fields(ft, n, 0, NULL, &s, &a, &v);
			if (s > psize)
				psize = s;
			if (a > palign)
				palign = a;
			var |= v;
		}
		align = palign > tag ? palign : tag;
		size = psize ? align_up(align_up(tag, palign) + psize, align) : tag;
		break;
	}
	case TY_OPAQUE:
		if (t->n) {
			if ((rc = type_layout(t->list[0])) == 0) {
				size = t->list[0]->size;
				align = t->list[0]->align;
			}
		} else {  /* Str: a view */
			size = 2 * TARGET_PTR_SIZE;
			align = TARGET_PTR_SIZE;
		}
		break;
	case TY_BITS:
		if ((rc = type_layout(t->a)) == 0) {
			size = t->a->size;
			align = t->a->align;
		}
		break;
	case TY_HANDLE:  /* the u8 index of a task slot (docs/async.md §6) */
		size = align = 1;
		break;
	case TY_FUTURE:
		var = 1;
		break;
	default:  /* unit, never, error, generics, comptime-only kinds */
		break;
	}
	if (rc != 0) {
		t->laid = 0;
		return -1;
	}
	t->size = size;
	t->align = align ? align : 1;
	t->varsize = (uint8_t)var;
	t->laid = 2;
	return 0;
}

int type_is_affine(const struct type *t)
{
	if (!t)
		return 0;
	switch (t->kind) {
	case TY_STRUCT:
		return t->decl->node && (t->decl->node->flags & NF_AFFINE);
	case TY_OPTION: case TY_ARRAY:
		return type_is_affine(t->a);
	case TY_RESULT:
		return type_is_affine(t->a) || type_is_affine(t->b);
	case TY_TUPLE:
		for (uint32_t i = 0; i < t->n; i++)
			if (type_is_affine(t->list[i]))
				return 1;
		return 0;
	default:
		return 0;
	}
}

/* ---- stage 1: declarations ----------------------------------------------- */

static int is_varsize(struct type *t)
{
	return type_layout(t) == 0 && t->varsize;
}

/* Does t, at any depth reached by value, hold a usize or a plain
 * reference? For wire layout. */
static const char *wire_violation(struct type *t)
{
	if (!t)
		return NULL;
	switch (t->kind) {
	case TY_INT:
		return t->name == t_usize->name || !strcmp(t->name, "isize") ? t->name : NULL;
	case TY_REF:
		return t->b ? NULL : "a plain reference";
	case TY_ARRAY: case TY_OPTION:
		return wire_violation(t->a);
	case TY_TUPLE:
		for (uint32_t i = 0; i < t->n; i++) {
			const char *w = wire_violation(t->list[i]);
			if (w)
				return w;
		}
		return NULL;
	default:
		return NULL;
	}
}

static void field_rules(struct tc *c, struct node *owner, struct node *f, const char *layout)
{
	struct type *t = f->ty;
	if (t->kind == TY_FN)
		error_at(f->a->sp, "a function value cannot be stored; field '%s' has type %s",
			 f->name, tys(t));
	if (t->kind == TY_NEVER)
		error_at(f->a->sp, "field '%s' has type never, so no value of '%s' can exist",
			 f->name, owner->name);
	if (type_is_affine(t) && !(owner->flags & NF_AFFINE) && owner->kind == N_STRUCT)
		error_at(f->nsp, "field '%s' holds affine %s, so struct '%s' must be declared "
			 "affine", f->name, tys(t), owner->name);
	if (!layout)
		return;
	if (!strcmp(layout, "c") && is_varsize(t))
		error_at(f->a->sp, "field '%s' has variable size; layout c allows fixed-size "
			 "fields only", f->name);
	if (!strcmp(layout, "wire")) {
		const char *w = wire_violation(t);
		if (w && !strcmp(w, "a plain reference"))
			error_at(f->a->sp, "layout wire cannot hold a plain reference; use a "
				 "relative link such as &<u16> T");
		else if (w)
			error_at(f->a->sp, "field '%s' has type %s, whose size depends on the "
				 "target; layout wire does not allow it", f->name, w);
	}
}

static void check_bits(struct tc *c, struct node *x)
{
	if (!x || x->kind != N_TY_BITS || !x->ty)
		return;
	struct type *base = x->ty->a;
	if (base->kind != TY_ERROR &&
	    (base->kind != TY_INT || (base->flags & (INT_SIGNED | INT_ENDIAN | INT_VAR)))) {
		error_at(x->a->sp, "bits() needs an unsigned integer base, not %s", tys(base));
		return;
	}
	int64_t total = 0;
	for (uint32_t i = 0; i < x->n; i++) {
		int64_t w;
		struct node *f = x->list[i];
		if (const_int(c, f->a, &w, NULL) != 0 || w < 1 || w > 64) {
			error_at(f->a->sp, "bit field '%s' needs a constant width of at least 1",
				 f->name);
			return;
		}
		for (uint32_t j = 0; j < i; j++)
			if (f->name != c->underscore && x->list[j]->name == f->name) {
				resolve_dup(f->name, f->nsp, x->list[j]->nsp);
				return;
			}
		total += w;
	}
	if (base->kind == TY_INT && total > base->bits)
		error_at(x->sp, "bit fields take %lld bits but %s has %u", (long long)total,
			 tys(base), base->bits);
}

/* Walks a type expression for nested bits() types. */
static void type_expr_rules(struct tc *c, struct node *x)
{
	if (!x)
		return;
	if (x->kind == N_TY_BITS)
		check_bits(c, x);
	type_expr_rules(c, x->a);
	if (x->kind != N_TY_BITS)
		for (uint32_t i = 0; i < x->n; i++)
			type_expr_rules(c, x->list[i]);
}

static void link_decl(struct tc *c, struct node *x);

static struct type *self_type(struct node *x)
{
	struct type *args[16];
	uint32_t n = x->a ? x->a->n : 0;
	for (uint32_t i = 0; i < n && i < 16; i++) {
		struct type k = {.kind = TY_GENERIC, .decl = x->a->list[i]->decl};
		args[i] = k.decl ? type_intern(&k) : t_error;
	}
	struct decl *d = x->decl;
	return d ? t_named(x->kind == N_STRUCT ? TY_STRUCT : TY_ENUM, d, args, n) : t_error;
}

static void decl_struct(struct tc *c, struct node *x)
{
	const char *layout = layout_name(x);
	for (uint32_t i = 0; i < x->n; i++)
		type_expr_rules(c, x->list[i]->a);
	for (uint32_t i = 0; i < x->n; i++)
		field_rules(c, x, x->list[i], layout);
	if (layout && !strcmp(layout, "gpu"))
		return;
	if (!x->a || !x->a->n) {
		struct type *t = self_type(x);
		if (type_layout(t) != 0)
			error_at(x->nsp, "struct '%s' contains itself by value, so it has no size; "
				 "use a relative link", x->name);
	}
}

/* Field and payload types first, for every item, so layouts can look
 * through types declared later. */
static void decl_field_types(struct tc *c, struct node *x)
{
	link_decl(c, x);
	if (x->kind == N_STRUCT) {
		for (uint32_t i = 0; i < x->n; i++)
			x->list[i]->ty = ty_expr(c, x->list[i]->a);
	} else if (x->kind == N_ENUM) {
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *v = x->list[i];
			for (uint32_t j = 0; j < v->n; j++) {
				struct node *f = v->list[j];
				f->ty = ty_expr(c, f->kind == N_FIELD ? f->a : f);
			}
		}
	}
}

static void decl_enum(struct tc *c, struct node *x)
{
	int64_t prev = -1;
	int explicit = 0, payload = 0;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *v = x->list[i];
		for (uint32_t j = 0; j < v->n; j++) {
			struct node *f = v->list[j];
			struct node *te = f->kind == N_FIELD ? f->a : f;
			type_expr_rules(c, te);
			if (f->ty->kind == TY_FN)
				error_at(te->sp, "a function value cannot be stored in a variant payload");
			payload = 1;
		}
		if (v->a) {
			int64_t val;
			explicit = 1;
			if (const_int(c, v->a, &val, NULL) != 0) {
				error_at(v->a->sp, "the value of '%s' must be a constant", v->name);
				continue;
			}
			if (val < 0 || val > 0xffff) {
				error_at(v->a->sp, "the value of '%s' does not fit in the enum tag", v->name);
				continue;
			}
		}
		int64_t val = variant_value(c, v, prev);
		for (uint32_t j = 0; j < i; j++) {
			int64_t pv = -1;
			for (uint32_t k = 0; k <= j; k++)
				pv = variant_value(c, x->list[k], pv);
			if (pv == val) {
				error_at(v->a ? v->a->sp : v->nsp, "'%s' has the value %lld, which "
					 "'%s' already has", v->name, (long long)val, x->list[j]->name);
				break;
			}
		}
		prev = val;
	}
	if (explicit && payload)
		error_at(x->nsp, "enum '%s' mixes explicit values with payloads; give values "
			 "only to an enum without payloads", x->name);
	if (!x->a || !x->a->n) {
		if (type_layout(self_type(x)) != 0)
			error_at(x->nsp, "enum '%s' contains itself by value, so it has no size; "
				 "use a relative link", x->name);
	}
}

typedef void (*item_fn)(struct tc *c, struct node *x);

static void each_item(struct tc *c, item_fn fn)
{
	for (uint32_t i = 0; i < c->p->nmods; i++) {
		c->mod = c->p->mods[i];
		for (uint32_t j = 0; j < c->mod->nfiles; j++) {
			struct node *root = c->mod->files[j].root;
			for (uint32_t k = 0; k < root->n; k++)
				fn(c, root->list[k]);
		}
	}
}

/* The resolver records decls on uses, not on the declaring node; find
 * each item's decl through its module's symbol table. */
static void link_decl(struct tc *c, struct node *x)
{
	const char *name = x->kind == N_BINDING && x->a && x->a->kind == N_IDENT ? x->a->name
		: x->name;
	struct decl *d = name ? symtab_get(&c->mod->items, name) : NULL;
	if (d && d->node == x)
		x->decl = d;
}

static void stage_decls(struct tc *c, struct node *x)
{
	switch (x->kind) {
	case N_STRUCT: decl_struct(c, x); break;
	case N_ENUM: decl_enum(c, x); break;
	case N_TYPE_ALIAS:
		if (x->decl && !x->a) {
			alias_type(c, x->decl, x);
			type_expr_rules(c, x->b);
		}
		break;
	case N_REG:
		if (x->decl) {
			reg_declare(c, x->decl);
			type_expr_rules(c, x->b);
		}
		break;
	default: break;
	}
}

/* ---- stage 2: signatures ------------------------------------------------- */

static struct type *fn_sig(struct tc *c, struct node *x)
{
	struct type *ps[64];
	uint32_t n = x->n < 64 ? x->n : 64;
	for (uint32_t i = 0; i < n; i++) {
		struct node *prm = x->list[i];
		struct type *t;
		if (prm->flags & NF_SELF)
			t = t_error;  /* trait receivers: Self is per implementer */
		else
			t = ty_expr(c, prm->a);
		type_expr_rules(c, prm->a);
		prm->ty = t;
		if (prm->decl) {
			prm->decl->ty = t;
			prm->decl->mut = (prm->flags & NF_VAR) != 0;
		}
		ps[i] = t;
	}
	struct type *ret = x->b ? ty_expr(c, x->b) : t_unit;
	type_expr_rules(c, x->b);
	return t_fn(ps, n, ret, (x->flags & NF_ASYNC) != 0);
}

/* The type of a const or static: declared, or inferred from the value. */
static struct type *binding_type(struct tc *c, struct decl *d)
{
	struct node *x = d->node;
	if (x->b)
		return ty_expr(c, x->b);
	if (!x->c)
		return t_error;
	struct tc sub = *c;
	sub.mod = d->mod;
	sub.fn = NULL;
	sub.ret = NULL;
	sub.is_async = 0;
	sub.loop = NULL;
	return check_init(&sub, x->c, NULL);
}

struct type *decl_type(struct tc *c, struct decl *d)
{
	if (d->ty)
		return d->ty;
	if (d->busy) {
		error_at(d->sp, "the type of '%s' depends on itself; write it out", d->name);
		return d->ty = t_error;
	}
	struct module *saved = c->mod;
	c->mod = d->mod;
	d->busy = 1;
	struct type *t = t_error;
	switch (d->kind) {
	case DK_FN:
		t = fn_sig(c, d->node);
		break;
	case DK_CONST: case DK_STATIC:
		if (d->node && d->node->kind == N_BINDING)
			t = binding_type(c, d);
		break;
	case DK_REG:
		t = reg_declare(c, d);
		break;
	default:
		break;
	}
	d->busy = 0;
	c->mod = saved;
	return d->ty = t;
}

static void sig_binding(struct tc *c, struct node *x)
{
	struct decl *d = x->decl;
	const char *space = x->d ? x->d->name : NULL;
	if (space && !known_space(space))
		error_at(x->d->sp, "unknown memory space '%s'; expected flash, ram, eeprom or "
			 "mapped", space);
	if (x->op == TOK_KW_STATIC && (x->flags & NF_VAR) && space && !strcmp(space, "flash"))
		error_at(x->d->sp, "flash is read-only; a 'static var' cannot live in flash");
	if (x->op == TOK_KW_STATIC && !x->b)
		error_at(x->a->sp, "a static needs a type: write 'static %s: T = ...'",
			 x->a->kind == N_IDENT ? x->a->name : "x");
	if (d) {
		d->mut = x->op == TOK_KW_STATIC && (x->flags & NF_VAR);
		if (x->b) {
			d->ty = ty_expr(c, x->b);
			type_expr_rules(c, x->b);
		}
	}
}

static void stage_sigs(struct tc *c, struct node *x)
{
	switch (x->kind) {
	case N_FN:
		if (x->decl)
			decl_type(c, x->decl);
		else
			fn_sig(c, x);
		if ((x->flags & NF_EXTERN) && (x->flags & NF_ASYNC))
			error_at(x->nsp, "an extern function cannot be async");
		break;
	case N_TRAIT:
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_FN)
				x->list[i]->ty = fn_sig(c, x->list[i]);
		break;
	case N_BINDING:
		sig_binding(c, x);
		break;
	default:
		break;
	}
}

/* ---- stage 3: bodies ----------------------------------------------------- */

static void stage_bodies(struct tc *c, struct node *x)
{
	switch (x->kind) {
	case N_FN:
		if (x->c)
			check_fn_body(c, x);
		break;
	case N_TRAIT:
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_FN && x->list[i]->c)
				check_fn_body(c, x->list[i]);
		break;
	case N_BINDING:
		if (x->c && x->decl && x->b) {
			c->fn = NULL;
			c->ret = NULL;
			c->is_async = 0;
			check_init(c, x->c, x->decl->ty);
		} else if (x->decl) {
			decl_type(c, x->decl);
		}
		break;
	case N_REG:  /* the address: evaluated by the comptime interpreter */
		c->fn = NULL;
		c->ret = NULL;
		c->is_async = 0;
		if (x->a)
			check_init(c, x->a, t_usize);
		break;
	default:
		break;
	}
}

/* ---- layout queries ------------------------------------------------------ */

uint32_t type_fields(struct type *t, struct type **ft, uint32_t *offs, uint32_t max)
{
	struct type *all[MAX_FIELDS];
	uint32_t o[MAX_FIELDS], n, size, align;
	int var, pack = 0;
	if (t->kind == TY_TUPLE) {
		n = t->n < MAX_FIELDS ? t->n : MAX_FIELDS;
		memcpy(all, t->list, n * sizeof *all);
		pack = t->name != NULL;
	} else if (t->kind == TY_STRUCT) {
		const char *l = layout_name(struct_node(t));
		pack = l && (!strcmp(l, "wire") || !strcmp(l, "packed"));
		n = struct_fields(t, all);
	} else {
		return 0;
	}
	if (lay_fields(all, n, pack, o, &size, &align, &var) != 0)
		return 0;
	if (t->kind == TY_TUPLE && t->offs)  /* a state struct's own offsets */
		memcpy(o, t->offs, n * sizeof *o);
	if (n > max)
		n = max;
	memcpy(ft, all, n * sizeof *ft);
	memcpy(offs, o, n * sizeof *offs);
	return n;
}

uint32_t type_variant(struct type *e, uint32_t k, int64_t *tag, uint32_t *tag_size,
		      uint32_t *payload_off, struct type **ft, uint32_t *offs, uint32_t max)
{
	struct node *en = struct_node(e);
	struct type *all[MAX_FIELDS];
	uint32_t o[MAX_FIELDS], palign = 1, n = 0;
	int64_t prev = -1;
	if (!en || k >= en->n)
		return 0;
	for (uint32_t i = 0; i < en->n; i++) {
		uint32_t s, a, m;
		int var;
		prev = variant_value(NULL, en->list[i], prev);
		m = variant_fields(e, en->list[i], all);
		lay_fields(all, m, 0, o, &s, &a, &var);
		if (a > palign)
			palign = a;
		if (i == k) {
			*tag = prev;
			n = m < max ? m : max;
			memcpy(ft, all, n * sizeof *ft);
			memcpy(offs, o, n * sizeof *offs);
		}
	}
	*tag_size = enum_tag_size(e);
	*payload_off = align_up(*tag_size, palign);
	return n;
}

/* ---- dump ---------------------------------------------------------------- */

static void dump_item(FILE *out, struct node *x)
{
	struct type *ft[MAX_FIELDS];
	uint32_t offs[MAX_FIELDS];
	if ((x->kind != N_STRUCT && x->kind != N_ENUM) || !x->decl || (x->a && x->a->n))
		return;
	struct type *t = self_type(x);
	if (type_layout(t) != 0)
		return;
	const char *l = layout_name(x);
	fprintf(out, "%s %s", x->kind == N_STRUCT ? "struct" : "enum", x->name);
	if (l)
		fprintf(out, " %s", l);
	if (t->varsize)
		fprintf(out, ": variable size, align %u", t->align);
	else
		fprintf(out, ": size %u, align %u", t->size, t->align);
	if (x->kind == N_ENUM)
		fprintf(out, ", tag %u", enum_tag_size(t));
	fputc('\n', out);
	if (x->kind == N_STRUCT) {
		uint32_t n = struct_fields(t, ft), s, a;
		int var;
		int pack = l && (!strcmp(l, "wire") || !strcmp(l, "packed"));
		lay_fields(ft, n, pack, offs, &s, &a, &var);
		for (uint32_t i = 0; i < n; i++) {
			if (offs[i] == UINT32_MAX)
				fprintf(out, "    ?  %s: %s\n", x->list[i]->name, tys(ft[i]));
			else
				fprintf(out, "  %3u  %s: %s\n", offs[i], x->list[i]->name, tys(ft[i]));
		}
	} else {
		int64_t prev = -1;
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *v = x->list[i];
			uint32_t n = variant_fields(t, v, ft), s, a;
			int var;
			prev = variant_value(NULL, v, prev);
			lay_fields(ft, n, 0, NULL, &s, &a, &var);
			fprintf(out, "  %3lld  %s", (long long)prev, v->name);
			if (n)
				fprintf(out, var ? ": payload variable" : ": payload %u", s);
			fputc('\n', out);
		}
	}
}

/* ---- driver -------------------------------------------------------------- */

int types_check(struct program *p, int dump, FILE *out)
{
	struct tc c = {.p = p, .underscore = intern_cstr(&p->names, "_")};
	int before = diag_error_count();
	init_types(p);
	each_item(&c, decl_field_types);
	each_item(&c, stage_decls);
	if (diag_error_count() == before) {
		each_item(&c, stage_sigs);
		if (diag_error_count() == before)
			each_item(&c, stage_bodies);
	}
	if (dump && diag_error_count() == before) {
		for (uint32_t i = 0; i < p->nmods; i++)
			for (uint32_t j = 0; j < p->mods[i]->nfiles; j++) {
				struct node *root = p->mods[i]->files[j].root;
				for (uint32_t k = 0; k < root->n; k++)
					dump_item(out, root->list[k]);
			}
	}
	return diag_error_count() - before;
}
