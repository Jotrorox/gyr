/* shader blocks: the bindings and stage headers of each `shader` block and
 * its stage bodies' tokens, handed as values to std.shader's parser running
 * in the comptime interpreter; the lane AST it returns stays on the SHADER
 * node for the engines, `gyr check --shaders` prints it (docs/shader.md
 * §5, §6), the draws and dispatches are checked against it (§3.4, §4), and
 * the shader's engine lowers it (§11–§13). */

#include "shader.h"
#include "types_impl.h"

#include "comptime.h"

#include <inttypes.h>
#include <errno.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

/* ---- the syntax ------------------------------------------------------------- */

static int word_is(span sp, const char *w)
{
	size_t n = strlen(w);
	return sp.end - sp.start == n && !memcmp(diag_file(sp.file)->text + sp.start, w, n);
}

int sh_bind_kind(const struct node *b)
{
	static const char *const w[] = {"uniform", "storage", "texture", "sampler", "push"};
	for (int k = 0; k < 5; k++)
		if (word_is(b->aux, w[k]))
			return k + 1;
	return SHB_NONE;
}

int sh_stage_kind(const struct node *s)
{
	static const char *const w[] = {"compute", "vertex", "fragment"};
	for (int k = 0; k < 3; k++)
		if (word_is(s->aux, w[k]))
			return k + 1;
	return SHS_NONE;
}

const char *sh_stage_word(int kind)
{
	return kind == SHS_COMPUTE ? "compute" : kind == SHS_VERTEX ? "vertex" : "fragment";
}

const char *sh_type_spell(const struct node *t, char *buf, size_t n)
{
	if (!t)
		return NULL;
	if (t->kind == N_IDENT && t->name) {
		snprintf(buf, n, "%s", t->name);
		return buf;
	}
	if (t->kind == N_INST && t->a && t->a->kind == N_IDENT && !strcmp(t->a->name, "simd") &&
	    t->n == 2 && t->list[0]->kind == N_IDENT && t->list[1]->kind == N_INT) {
		uint64_t lanes;
		if (int_literal(t->list[1], &lanes) != 0)
			return NULL;
		snprintf(buf, n, "simd<%s, %" PRIu64 ">", t->list[0]->name, lanes);
		return buf;
	}
	return NULL;
}

struct node *sh_stage(const struct node *x, const char *name)
{
	for (uint32_t i = 0; x && i < x->n; i++)
		if (x->list[i]->kind == N_SH_STAGE && x->list[i]->name == name)
			return x->list[i];
	return NULL;
}

struct node *sh_binding(const struct node *x, const char *name, uint32_t *index)
{
	uint32_t k = 0;
	for (uint32_t i = 0; x && i < x->n; i++) {
		if (x->list[i]->kind != N_SH_BIND)
			continue;
		if (x->list[i]->name == name) {
			if (index)
				*index = k;
			return x->list[i];
		}
		k++;
	}
	return NULL;
}

int shader_any(const struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t j = 0; j < p->mods[i]->nfiles; j++) {
			const struct node *root = p->mods[i]->files[j].root;
			for (uint32_t k = 0; root && k < root->n; k++)
				if (root->list[k]->kind == N_SHADER)
					return 1;
		}
	return 0;
}

/* ---- values of std.shader's types --------------------------------------------- */

struct lib {
	struct program *p;
	struct ct_ev *ev;
	struct module *m;      /* std.shader */
	span at;               /* the shader, for allocation errors */
};

static struct type *lib_type(struct lib *L, const char *name)
{
	struct decl *d = symtab_get(&L->m->items, intern_cstr(&L->p->names, name));
	if (d && (d->kind == DK_STRUCT || d->kind == DK_ENUM) && d->node)
		return t_named(d->kind == DK_STRUCT ? TY_STRUCT : TY_ENUM, d, NULL, 0);
	error_at(L->at, "std.shader has no type '%s', which the compiler hands shaders to "
		 "(docs/stdlib.md)", name);
	return NULL;
}

static struct decl *lib_fn(struct lib *L, struct module *m, const char *name, int report)
{
	struct decl *d = symtab_get(&m->items, intern_cstr(&L->p->names, name));
	if (d && d->kind == DK_FN && d->node && d->ty && d->ty->kind == TY_FN)
		return d;
	if (report)
		error_at(L->at, "%s has no fn %s, which the compiler hands shaders to (docs/stdlib.md"
			 ")", m->name, name);
	return NULL;
}

static struct cval *new_struct(struct lib *L, struct type *st)
{
	return st && st->kind == TY_STRUCT ? ct_agg(L->ev, CV_STRUCT, st, st->decl->node->n, 0, L->at)
		: NULL;
}

static struct cval *field(struct lib *L, struct cval *sv, const char *name, struct type **ft)
{
	struct node *s = sv && sv->ty && sv->ty->decl ? sv->ty->decl->node : NULL;
	for (uint32_t i = 0; s && i < s->n && i < sv->u.agg.n; i++)
		if (!strcmp(s->list[i]->name, name)) {
			*ft = field_type(sv->ty, s->list[i]);
			return &sv->u.agg.e[i];
		}
	if (sv)
		error_at(L->at, "std.shader's %s has no field '%s' (docs/stdlib.md)",
			 sv->ty && sv->ty->decl ? sv->ty->decl->name : "?", name);
	return NULL;
}

static const struct cval *get(const struct cval *sv, const char *name)
{
	const struct node *s = sv && sv->ty && sv->ty->decl ? sv->ty->decl->node : NULL;
	for (uint32_t i = 0; s && i < s->n && i < sv->u.agg.n; i++)
		if (!strcmp(s->list[i]->name, name))
			return &sv->u.agg.e[i];
	return NULL;
}

static int set(struct lib *L, struct cval *slot, struct cval *v)
{
	return slot && v ? ct_store(L->ev, slot, v, L->at) : -1;
}

static int set_int(struct lib *L, struct cval *sv, const char *name, uint64_t v)
{
	struct type *ft;
	struct cval *f = field(L, sv, name, &ft);
	int kind = f && ft->kind == TY_BOOL ? CV_BOOL : CV_INT;
	return set(L, f, f ? ct_scalar(L->ev, kind, v, ft, L->at) : NULL);
}

/* A value of enum et, its variant named variant with the payload pay. */
static struct cval *enum_val(struct lib *L, struct type *et, const char *variant,
			     struct cval **pay, uint32_t n)
{
	struct node *e = et && et->kind == TY_ENUM ? et->decl->node : NULL;
	for (uint32_t i = 0; e && i < e->n; i++) {
		if (strcmp(e->list[i]->name, variant))
			continue;
		if (e->list[i]->n != n)
			break;
		struct cval *v = ct_agg(L->ev, CV_ENUM, et, n, n, L->at);
		if (!v)
			return NULL;
		v->tag = i;
		for (uint32_t j = 0; j < n; j++) {
			v->u.agg.e[j].kind = CV_UNIT;
			if (!pay[j] || ct_store(L->ev, &v->u.agg.e[j], pay[j], L->at))
				return NULL;
		}
		return v;
	}
	error_at(L->at, "std.shader's %s has no variant '%s' of %u fields (docs/stdlib.md)",
		 et ? tys(et) : "?", variant, n);
	return NULL;
}

/* The payload field j's type of variant `variant` of enum et. */
static struct type *pay_type(struct type *et, const char *variant, uint32_t j)
{
	struct node *e = et && et->kind == TY_ENUM ? et->decl->node : NULL;
	for (uint32_t i = 0; e && i < e->n; i++)
		if (!strcmp(e->list[i]->name, variant) && j < e->list[i]->n)
			return field_type(et, e->list[i]->list[j]);
	return t_error;
}

static int set_enum(struct lib *L, struct cval *sv, const char *name, const char *variant)
{
	struct type *ft;
	struct cval *f = field(L, sv, name, &ft);
	return set(L, f, f ? enum_val(L, ft, variant, NULL, 0) : NULL);
}

/* Bytes into a [u8; ..N] field, cut at N. */
static int set_text(struct lib *L, struct cval *sv, const char *name, const char *s, size_t n)
{
	struct type *ft;
	struct cval *f = field(L, sv, name, &ft);
	if (!f)
		return -1;
	uint32_t cap = ft->kind == TY_ARRAY && ft->sub == ARR_CAP ? ft->len : (uint32_t)n;
	if (n > cap)
		n = cap;
	struct cval *a = ct_agg(L->ev, CV_ARRAY, ft, (uint32_t)n, cap, L->at);
	for (uint32_t i = 0; a && i < n; i++) {
		a->u.agg.e[i].kind = CV_INT;
		a->u.agg.e[i].ty = ft->a;
		a->u.agg.e[i].u.i = (uint8_t)s[i];
	}
	return set(L, f, a);
}

static int set_span(struct lib *L, struct cval *sv, const char *name, span sp)
{
	struct type *ft;
	struct cval *f = field(L, sv, name, &ft);
	struct cval *v = f ? new_struct(L, ft) : NULL;
	uint32_t line = 0, col = 0;
	diag_line_col(sp.file, sp.start, &line, &col);
	if (!v || set_int(L, v, "file", sp.file) || set_int(L, v, "start", sp.start) ||
	    set_int(L, v, "end", sp.end) || set_int(L, v, "line", line) || set_int(L, v, "col", col))
		return -1;
	return set(L, f, v);
}

/* Appends v to the capped array field `name` of sv (made on first use). */
static int push(struct lib *L, struct cval *sv, const char *name, struct cval *v)
{
	struct type *ft;
	struct cval *f = field(L, sv, name, &ft);
	if (!f || !v || ft->kind != TY_ARRAY)
		return -1;
	if (f->kind != CV_ARRAY) {
		struct cval *a = ct_agg(L->ev, CV_ARRAY, ft, 0, ft->len, L->at);
		if (!a || ct_store(L->ev, f, a, L->at))
			return -1;
	}
	if (f->u.agg.n >= ft->len) {
		error_at(L->at, "this shader has more than the %u %s std.shader's Header holds", ft->len,
			 name);
		return -1;
	}
	f->u.agg.e[f->u.agg.n].kind = CV_UNIT;
	if (ct_store(L->ev, &f->u.agg.e[f->u.agg.n], v, L->at))
		return -1;
	f->u.agg.n++;
	return 0;
}

static uint32_t count(struct lib *L, struct cval *sv, const char *name)
{
	struct type *ft;
	struct cval *f = field(L, sv, name, &ft);
	return f && f->kind == CV_ARRAY ? f->u.agg.n : 0;
}

/* ---- the type table (docs/shader.md §9.1) --------------------------------------- */

enum { TK_VOID, TK_SCALAR, TK_VEC, TK_MAT, TK_ARRAY, TK_STRUCT, TK_POSITION, TK_TEXTURE,
       TK_SAMPLER };
enum { SC_BOOL, SC_I32, SC_U32, SC_F32, SC_Q };

struct tent {
	int kind, sc, qi, qf, n, m, elem, strct, fmt;
	uint32_t len, size, align, stride;
	struct type *gyr;     /* the struct type a TK_STRUCT stands for */
};

#define TT_MAX 64
struct ttab {
	struct tent t[TT_MAX];
	uint32_t n;
	struct type *structs[16];
	uint32_t nstructs;
	struct cval *h;        /* the Header being made */
	struct lib *L;
	struct type *type_t, *t_t, *scalar_t, *format_t, *field_t, *struct_t;
	int bad;
};

static uint32_t sc_size(const struct tent *e)
{
	return e->sc == SC_Q ? (uint32_t)(e->qi + e->qf) / 8 : 4;
}

static struct cval *scalar_val(struct ttab *tt, int sc, int qi, int qf)
{
	static const char *const nm[] = {"Bool", "I32", "U32", "F32", "Q"};
	struct lib *L = tt->L;
	if (sc != SC_Q)
		return enum_val(L, tt->scalar_t, nm[sc], NULL, 0);
	struct type *u8 = pay_type(tt->scalar_t, "Q", 0);
	struct cval *pay[2] = {ct_scalar(L->ev, CV_INT, (uint64_t)qi, u8, L->at),
			       ct_scalar(L->ev, CV_INT, (uint64_t)qf, u8, L->at)};
	return enum_val(L, tt->scalar_t, "Q", pay, 2);
}

/* Entry e as a std.shader Type value pushed onto the Header's types. */
static int emit_type(struct ttab *tt, const struct tent *e)
{
	struct lib *L = tt->L;
	struct type *T = tt->t_t;
	struct cval *t = NULL, *pay[2];
	switch (e->kind) {
	case TK_SCALAR:
		pay[0] = scalar_val(tt, e->sc, e->qi, e->qf);
		t = enum_val(L, T, "Scalar", pay, 1);
		break;
	case TK_VEC:
		pay[0] = scalar_val(tt, e->sc, e->qi, e->qf);
		pay[1] = ct_scalar(L->ev, CV_INT, (uint64_t)e->n, pay_type(T, "Vec", 1), L->at);
		t = enum_val(L, T, "Vec", pay, 2);
		break;
	case TK_MAT:
		pay[0] = ct_scalar(L->ev, CV_INT, (uint64_t)e->n, pay_type(T, "Mat", 0), L->at);
		pay[1] = ct_scalar(L->ev, CV_INT, (uint64_t)e->m, pay_type(T, "Mat", 1), L->at);
		t = enum_val(L, T, "Mat", pay, 2);
		break;
	case TK_ARRAY:
		pay[0] = ct_scalar(L->ev, CV_INT, (uint64_t)e->elem, pay_type(T, "Array", 0), L->at);
		pay[1] = ct_scalar(L->ev, CV_INT, e->len, pay_type(T, "Array", 1), L->at);
		t = enum_val(L, T, "Array", pay, 2);
		break;
	case TK_STRUCT:
		pay[0] = ct_scalar(L->ev, CV_INT, (uint64_t)e->strct, pay_type(T, "Struct", 0), L->at);
		t = enum_val(L, T, "Struct", pay, 1);
		break;
	case TK_TEXTURE: {
		static const char *const f[] = {"F32x4", "U8x4", "F32", "U32", "U8", "F16x4", "F16"};
		pay[0] = enum_val(L, tt->format_t, f[e->fmt], NULL, 0);
		t = enum_val(L, T, "Texture", pay, 1);
		break;
	}
	case TK_POSITION: t = enum_val(L, T, "Position", NULL, 0); break;
	case TK_SAMPLER: t = enum_val(L, T, "Sampler", NULL, 0); break;
	default: t = enum_val(L, T, "Void", NULL, 0); break;
	}
	struct cval *v = new_struct(L, tt->type_t);
	struct type *ft;
	if (!t || !v || set(L, field(L, v, "t", &ft), t) || set_int(L, v, "size", e->size) ||
	    set_int(L, v, "align", e->align) || set_int(L, v, "stride", e->stride))
		return -1;
	return push(L, tt->h, "types", v);
}

static int same_ent(const struct tent *a, const struct tent *b)
{
	return a->kind == b->kind && a->sc == b->sc && a->qi == b->qi && a->qf == b->qf &&
	       a->n == b->n && a->m == b->m && a->elem == b->elem && a->strct == b->strct &&
	       a->fmt == b->fmt && a->len == b->len;
}

/* The index of entry e, added (and emitted) when new; -1 on error. */
static int intern_ent(struct ttab *tt, struct tent e)
{
	for (uint32_t i = 0; i < tt->n; i++)
		if (same_ent(&tt->t[i], &e))
			return (int)i;
	if (tt->n == TT_MAX) {
		error_at(tt->L->at, "this shader's bindings reach more than MAX_TYPES = 64 types");
		return -1;
	}
	switch (e.kind) {
	case TK_SCALAR: e.size = e.align = sc_size(&e); break;
	case TK_VEC: e.size = sc_size(&e) * (uint32_t)e.n; e.align = sc_size(&e) * (e.n == 2 ? 2 : 4); break;
	case TK_MAT: e.stride = e.m == 2 ? 8 : 16; e.size = e.stride * (uint32_t)e.n; e.align = e.stride; break;
	case TK_ARRAY: {
		const struct tent *el = &tt->t[e.elem];
		e.stride = (el->size + el->align - 1) / el->align * el->align;
		e.size = e.stride * e.len;
		e.align = el->align;
		break;
	}
	case TK_STRUCT: break;   /* size and align set by the caller */
	default: e.size = 0; e.align = 1; break;
	}
	tt->t[tt->n] = e;
	if (emit_type(tt, &e) != 0)
		return -1;
	return (int)tt->n++;
}

static int scalar_of(const struct type *t, struct tent *e)
{
	if (t->kind == TY_FLOAT && t->bits == 32) {
		e->sc = SC_F32;
		return 0;
	}
	if (t->kind == TY_BOOL) {
		e->sc = SC_BOOL;
		return 0;
	}
	if (t->kind == TY_INT && (t->flags & INT_FIXED)) {
		e->sc = SC_Q;
		e->qf = (int)t->len;
		e->qi = (int)t->bits - (int)t->len;
		return 0;
	}
	if (t->kind == TY_INT && t->bits == 32) {
		e->sc = (t->flags & INT_SIGNED) ? SC_I32 : SC_U32;
		return 0;
	}
	return -1;
}

static int struct_ent(struct ttab *tt, struct type *t, int depth);

/* The entry of a Gyr type of a binding (a gpu struct's field), -1 when it
 * has none (docs/shader.md §3.2 refused it already). */
static int gyr_ent(struct ttab *tt, struct type *t, int depth)
{
	struct tent e;
	memset(&e, 0, sizeof e);
	if (depth > 16 || !t)
		return -1;
	if (scalar_of(t, &e) == 0) {
		e.kind = TK_SCALAR;
		return intern_ent(tt, e);
	}
	if (t->kind == TY_SIMD && scalar_of(t->a, &e) == 0) {
		e.kind = TK_VEC;
		e.n = (int)t->len;
		return intern_ent(tt, e);
	}
	if (t->kind == TY_ARRAY && t->sub == ARR_FIXED && t->len >= 2 && t->len <= 4 &&
	    t->a->kind == TY_SIMD && t->a->a->kind == TY_FLOAT && t->a->a->bits == 32) {
		e.kind = TK_MAT;   /* [simd<f32, M>; N]: mat<f32, N, M> (§3.2) */
		e.n = (int)t->len;
		e.m = (int)t->a->len;
		return intern_ent(tt, e);
	}
	if (t->kind == TY_ARRAY && (t->sub == ARR_FIXED || t->sub == ARR_FROZEN)) {
		int el = gyr_ent(tt, t->a, depth + 1);
		if (el < 0)
			return -1;
		e.kind = TK_ARRAY;
		e.elem = el;
		e.len = t->sub == ARR_FIXED ? t->len : 0;
		return intern_ent(tt, e);
	}
	if (t->kind == TY_STRUCT)
		return struct_ent(tt, t, depth + 1);
	return -1;
}

/* A gpu struct: its fields' types, then its fields and Struct, then its entry. */
static int struct_ent(struct ttab *tt, struct type *t, int depth)
{
	for (uint32_t i = 0; i < tt->n; i++)
		if (tt->t[i].kind == TK_STRUCT && tt->t[i].gyr == t)
			return (int)i;
	if (type_layout(t) != 0)
		return -1;
	struct type *ft[256];
	uint32_t offs[256];
	uint32_t n = type_fields(t, ft, offs, 256);
	int idx[256];
	for (uint32_t i = 0; i < n; i++)
		if ((idx[i] = gyr_ent(tt, ft[i], depth + 1)) < 0)
			return -1;
	if (tt->nstructs == 16) {
		error_at(tt->L->at, "this shader's bindings reach more than MAX_STRUCTS = 16 gpu structs");
		return -1;
	}
	struct lib *L = tt->L;
	struct node *s = struct_node(t);
	uint32_t first = count(L, tt->h, "fields"), k = 0;
	for (uint32_t i = 0; s && i < s->n; i++) {
		struct node *f = s->list[i];
		if (f->kind != N_FIELD || k >= n)
			continue;
		struct cval *fv = new_struct(L, tt->field_t);
		if (!fv || set_text(L, fv, "name", f->name, strlen(f->name)) ||
		    set_int(L, fv, "ty", (uint64_t)idx[k]) || set_int(L, fv, "offset", offs[k]) ||
		    set_span(L, fv, "sp", f->nsp) || push(L, tt->h, "fields", fv))
			return -1;
		k++;
	}
	struct cval *sv = new_struct(L, tt->struct_t), *rv;
	struct type *rt;
	if (!sv || set_text(L, sv, "name", t->decl->name, strlen(t->decl->name)) ||
	    !(rv = field(L, sv, "fields", &rt)))
		return -1;
	struct cval *r = new_struct(L, rt);
	if (!r || set_int(L, r, "first", first) || set_int(L, r, "len", k) || set(L, rv, r) ||
	    set_int(L, sv, "size", t->size) || set_int(L, sv, "align", t->align) ||
	    set_span(L, sv, "sp", t->decl->sp) || push(L, tt->h, "structs", sv))
		return -1;
	struct tent e;
	memset(&e, 0, sizeof e);
	e.kind = TK_STRUCT;
	e.strct = (int)tt->nstructs;
	e.gyr = t;
	e.size = t->size;
	e.align = t->align;
	tt->structs[tt->nstructs++] = t;
	return intern_ent(tt, e);
}

/* A stage input's type, from its spelling (checked by shader_header). */
static int spelled_ent(struct ttab *tt, const struct node *ty)
{
	char buf[64], sc[16];
	const char *s = sh_type_spell(ty, buf, sizeof buf);
	struct tent e;
	memset(&e, 0, sizeof e);
	int n = 1;
	if (!s)
		return -1;
	if (!strcmp(s, "Position")) {
		e.kind = TK_POSITION;
		return intern_ent(tt, e);
	}
	if (sscanf(s, "simd<%15[a-z0-9], %d>", sc, &n) == 2)
		e.kind = TK_VEC;
	else {
		snprintf(sc, sizeof sc, "%s", s);
		e.kind = TK_SCALAR;
	}
	e.n = e.kind == TK_VEC ? n : 0;
	e.sc = !strcmp(sc, "f32") ? SC_F32 : !strcmp(sc, "i32") ? SC_I32 : !strcmp(sc, "u32") ? SC_U32
		: SC_BOOL;
	return intern_ent(tt, e);
}

/* Does a loaded module's name start with prefix? */
static const struct module *mod_prefixed(const struct program *p, const char *prefix)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		if (!strncmp(p->mods[i]->name, prefix, strlen(prefix)))
			return p->mods[i];
	return NULL;
}

int shader_uses_gpu(const struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		if (!strcmp(p->mods[i]->name, "gpu") || !strcmp(p->mods[i]->name, "std.gpu"))
			return 1;
	return 0;
}

/* A boolean of a manifest's CAPS, read from its syntax: the driver needs
 * it before the program is resolved (as program.c reads CAPS.programs);
 * dflt when the manifest does not say. */
static int caps_bool(const struct module *m, const char *name, int dflt)
{
	for (uint32_t f = 0; m && f < m->nfiles; f++) {
		const struct node *root = m->files[f].root;
		for (uint32_t k = 0; root && k < root->n; k++) {
			const struct node *x = root->list[k], *lit = x->c;
			if (x->kind != N_BINDING || !x->a || !x->a->name || strcmp(x->a->name, "CAPS") ||
			    !lit || lit->kind != N_STRUCT_LIT)
				continue;
			for (uint32_t j = 0; j < lit->n; j++) {
				const struct node *fi = lit->list[j];
				if (fi->kind == N_FIELD_INIT && fi->name && !strcmp(fi->name, name) && fi->a &&
				    fi->a->kind == N_BOOL)
					return fi->a->op == TOK_KW_TRUE;
			}
		}
	}
	return dflt;
}

/* ---- the Header (docs/shader.md §5) ---------------------------------------------- */

static int set_range(struct lib *L, struct cval *sv, const char *name, uint32_t first, uint32_t len)
{
	struct type *rt;
	struct cval *f = field(L, sv, name, &rt), *r = f ? new_struct(L, rt) : NULL;
	if (!r || set_int(L, r, "first", first) || set_int(L, r, "len", len))
		return -1;
	return set(L, f, r);
}

static const char *const builtin_name[] = {"Varying", "Id", "LocalId", "WorkgroupId",
					   "Instance", "Vertex", "Pixel"};

static const char *builtin_of(int stage, const char *name)
{
	if (stage == SHS_COMPUTE)
		return !strcmp(name, "id") ? "Id" : !strcmp(name, "local_id") ? "LocalId"
			: !strcmp(name, "workgroup_id") ? "WorkgroupId" : "Varying";
	if (stage == SHS_VERTEX)
		return !strcmp(name, "id") ? "Instance" : !strcmp(name, "v") ? "Vertex" : "Varying";
	return !strcmp(name, "pixel") ? "Pixel" : "Varying";
}

/* The first token of a stage's body and its closing brace: toks[1 ..
 * ntoks - 1] of the SH_STAGE node. */
static struct cval *header_val(struct lib *L, struct node *x, struct type *ht, uint32_t *ntok)
{
	struct ttab *tt = arena_alloc(&L->p->a, sizeof *tt);
	memset(tt, 0, sizeof *tt);
	tt->L = L;
	if (!(tt->type_t = lib_type(L, "Type")) || !(tt->t_t = lib_type(L, "T")) ||
	    !(tt->scalar_t = lib_type(L, "Scalar")) || !(tt->format_t = lib_type(L, "Format")) ||
	    !(tt->field_t = lib_type(L, "Field")) || !(tt->struct_t = lib_type(L, "Struct")))
		return NULL;
	struct type *bind_t = lib_type(L, "Binding"), *stage_t = lib_type(L, "Stage"),
		    *param_t = lib_type(L, "Param");
	struct cval *h = new_struct(L, ht);
	/* a part's CAPS.fpu32 (a host computes in f32) */
	const struct module *dev = mod_prefixed(L->p, "hal.devices.");
	int fpu32 = dev && !mod_prefixed(L->p, "hal.hosts.") ? caps_bool(dev, "fpu32", 0) : 1;
	/* whether the program loads std.gpu: its storage bindings take std.gpu's
	 * buffers on every engine, the CPU lanes' too (docs/shader.md §13) */
	int gpu = shader_uses_gpu(L->p);
	if (!bind_t || !stage_t || !param_t || !h ||
	    set_text(L, h, "name", x->name, strlen(x->name)) || set_span(L, h, "sp", x->aux) ||
	    set_int(L, h, "fpu32", (uint64_t)fpu32) || set_int(L, h, "gpu", (uint64_t)gpu))
		return NULL;
	tt->h = h;
	static const char *const tables[] = {"types", "fields", "structs", "bindings", "stages",
					     "params"};
	for (int i = 0; i < 6; i++) {
		struct type *ft;
		struct cval *f = field(L, h, tables[i], &ft);
		struct cval *a = f && ft->kind == TY_ARRAY ? ct_agg(L->ev, CV_ARRAY, ft, 0, ft->len, L->at)
			: NULL;
		if (!a || set(L, f, a))
			return NULL;
	}
	/* the bindings, numbered in declaration order (push apart), §3.1 */
	uint32_t slot = 0;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *b = x->list[i];
		if (b->kind != N_SH_BIND)
			continue;
		int k = sh_bind_kind(b), ty = -1, writable = 0;
		static const char *const kinds[] = {"", "Uniform", "Storage", "Texture", "Sampler",
						    "Push"};
		struct tent e;
		memset(&e, 0, sizeof e);
		if (k == SHB_TEXTURE) {
			static const char *const f[] = {"f32x4", "u8x4", "f32", "u32", "u8", "f16x4", "f16"};
			e.kind = TK_TEXTURE;
			for (int j = 0; j < 7; j++)
				if (b->a && b->a->n == 1 && !strcmp(b->a->list[0]->name, f[j]))
					e.fmt = j;
			ty = intern_ent(tt, e);
		} else if (k == SHB_SAMPLER) {
			e.kind = TK_SAMPLER;
			ty = intern_ent(tt, e);
		} else if (b->ty) {
			struct type *bt = b->ty;
			if (k == SHB_STORAGE) {
				writable = bt->kind != TY_REF;
				if (!writable)
					bt = bt->a;
			}
			ty = gyr_ent(tt, bt, 0);
		}
		if (ty < 0)
			return NULL;
		struct cval *bv = new_struct(L, bind_t);
		if (!bv || set_text(L, bv, "name", b->name, strlen(b->name)) ||
		    set_enum(L, bv, "kind", kinds[k]) || set_int(L, bv, "ty", (uint64_t)ty) ||
		    set_int(L, bv, "writable", (uint64_t)writable) || set_int(L, bv, "set", 0) ||
		    set_int(L, bv, "slot", k == SHB_PUSH ? 0 : slot) || set_int(L, bv, "sampled", 0) ||
		    set_span(L, bv, "sp", b->nsp) || push(L, h, "bindings", bv))
			return NULL;
		if (k != SHB_PUSH)
			slot++;
	}
	/* the stages: inputs, result, tokens */
	uint32_t tok = 0;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *s = x->list[i];
		if (s->kind != N_SH_STAGE)
			continue;
		int k = sh_stage_kind(s), res;
		struct tent e;
		memset(&e, 0, sizeof e);
		if (k == SHS_COMPUTE) {
			e.kind = TK_VOID;
			res = intern_ent(tt, e);
		} else if (k == SHS_FRAGMENT && s->ty && s->ty->kind == TY_STRUCT) {
			res = gyr_ent(tt, s->ty, 0);
		} else {
			res = spelled_ent(tt, s->a);
		}
		if (res < 0)
			return NULL;
		uint32_t pfirst = count(L, h, "params");
		for (uint32_t j = 0; j < s->n; j++) {
			struct node *pm = s->list[j];
			int pt = spelled_ent(tt, pm->a);
			struct cval *pv = new_struct(L, param_t);
			if (pt < 0 || !pv || set_text(L, pv, "name", pm->name, strlen(pm->name)) ||
			    set_int(L, pv, "ty", (uint64_t)pt) ||
			    set_enum(L, pv, "builtin", builtin_of(k, pm->name)) ||
			    set_int(L, pv, "location", 0xFF) || set_span(L, pv, "sp", pm->nsp) ||
			    push(L, h, "params", pv))
				return NULL;
		}
		uint64_t wg = 0, wgy = 1, wgz = 1;
		if (s->b) {
			if (s->b->kind == N_TUPLE) {
				if (s->b->n >= 1) int_literal(s->b->list[0], &wg);
				if (s->b->n >= 2) int_literal(s->b->list[1], &wgy);
				if (s->b->n >= 3) int_literal(s->b->list[2], &wgz);
			} else {
				int_literal(s->b, &wg);
			}
		}
		uint32_t ntoks = s->ntoks ? s->ntoks - 1 : 0;   /* past '{', through '}' */
		static const char *const kinds[] = {"", "Compute", "Vertex", "Fragment"};
		struct cval *sv = new_struct(L, stage_t);
		if (!sv || set_text(L, sv, "name", s->name, strlen(s->name)) ||
		    set_enum(L, sv, "kind", kinds[k]) || set_span(L, sv, "sp", s->nsp) ||
		    set_int(L, sv, "workgroup", wg) || set_int(L, sv, "workgroup_y", wgy) ||
		    set_int(L, sv, "workgroup_z", wgz) || set_range(L, sv, "params", pfirst, s->n) ||
		    set_int(L, sv, "result", (uint64_t)res) || set_int(L, sv, "first", tok) ||
		    set_int(L, sv, "count", ntoks) || set_range(L, sv, "body", 0, 0) ||
		    set_int(L, sv, "reads", 0) || set_int(L, sv, "writes", 0) ||
		    set_int(L, sv, "outs", 0) || push(L, h, "stages", sv))
			return NULL;
		tok += ntoks;
	}
	(void)builtin_name;
	*ntok = tok;
	return h;
}

/* ---- the bodies' tokens ------------------------------------------------------------ */

static const char *src_text(span sp)
{
	return diag_file(sp.file)->text + sp.start;
}

/* A decimal literal's digits as an integer and how many follow the point:
 * 21.5 is 215 and 1. -1 when it has more than 19 digits. */
static int decimal_digits(span sp, uint64_t *frac, uint32_t *scale)
{
	const char *s = src_text(sp);
	uint32_t n = sp.end - sp.start, digits = 0, after = 0, point = 0;
	uint64_t v = 0;
	for (uint32_t i = 0; i < n; i++) {
		if (s[i] == '_')
			continue;
		if (s[i] == '.') {
			point = 1;
			continue;
		}
		if (s[i] < '0' || s[i] > '9')
			return -1;
		if (++digits > 19)
			return -1;
		v = v * 10 + (uint64_t)(s[i] - '0');
		after += point;
	}
	*frac = v;
	*scale = after;
	return 0;
}

static uint32_t f32_bits(span sp)
{
	char buf[64];
	uint32_t n = sp.end - sp.start, k = 0;
	for (uint32_t i = 0; i < n && k + 1 < sizeof buf; i++)
		if (src_text(sp)[i] != '_')
			buf[k++] = src_text(sp)[i];
	buf[k] = 0;
	float f = strtof(buf, NULL);
	uint32_t u;
	memcpy(&u, &f, sizeof u);
	return u;
}

/* One stage's tokens onto the array a: from the first after its '{' to
 * its '}', which is an End. */
static int stage_tokens(struct lib *L, struct node *s, struct cval *a, struct type *tt)
{
	for (uint32_t i = 1; i < s->ntoks; i++) {
		const struct token *t = &s->toks[i];
		int last = i + 1 == s->ntoks;
		struct cval *v = new_struct(L, tt);
		const char *kind;
		uint64_t value = 0, frac = 0;
		uint32_t scale = 0;
		if (!v)
			return -1;
		if (last) {
			kind = "End";
		} else {
			switch (t->kind) {
			case TOK_NEWLINE: kind = "Newline"; break;
			case TOK_IDENT: case TOK_RESERVED: kind = "Ident"; break;
			case TOK_INT: kind = "Int"; value = t->value; break;
			case TOK_DECIMAL:
				kind = "Float";
				if (decimal_digits(t->sp, &frac, &scale) != 0) {
					error_at(t->sp, "a decimal literal in a lane has at most 19 digits");
					return -1;
				}
				value = f32_bits(t->sp);
				break;
			case TOK_STRING: case TOK_BYTE: case TOK_BYTES: kind = "Literal"; break;
			default:
				kind = t->kind >= TOK_KW_AFFINE && t->kind <= TOK_KW_WHILE ? "Keyword"
					: "Punct";
				break;
			}
			if ((t->kind == TOK_IDENT || t->kind == TOK_RESERVED) &&
			    t->sp.end - t->sp.start > SHADER_TEXT_MAX) {
				error_at(t->sp, "a name in a shader has at most SHADER_TEXT_MAX = %d bytes",
					 SHADER_TEXT_MAX);
				return -1;
			}
		}
		size_t len = last || t->kind == TOK_NEWLINE ? 0 : t->sp.end - t->sp.start;
		if (set_enum(L, v, "kind", kind) || set_int(L, v, "value", value) ||
		    set_int(L, v, "frac", frac) || set_int(L, v, "scale", scale) ||
		    set_text(L, v, "text", src_text(t->sp), len) || set_span(L, v, "sp", t->sp))
			return -1;
		a->u.agg.e[a->u.agg.n].kind = CV_UNIT;
		if (ct_store(L->ev, &a->u.agg.e[a->u.agg.n], v, L->at))
			return -1;
		a->u.agg.n++;
	}
	return 0;
}

/* A shader of the program, its lane AST and what its engine made. */
struct sh_use {
	struct node *x;
	struct decl *d;
	struct module *mod;
	struct cval *hdr, *lanes;    /* Header, Lanes (kept) */
	struct node *load;           /* its S.load(…), NULL when never loaded */
	struct cval *img;            /* the engine's Image */
};

struct sh_state {
	struct sh_use v[64];
	uint32_t n;
	char engine[16];             /* the program's shader engine, "" none */
	struct shader_source src[64];
	uint32_t nsrc;
	int reload;                  /* a source the program does not hold yet (§13) */
};

/* ---- reading the lane AST ------------------------------------------------------------ */

static int64_t get_int(const struct cval *sv, const char *name)
{
	const struct cval *v = get(sv, name);
	return v ? v->u.i : 0;
}

static uint32_t arr_len(const struct cval *a)
{
	return a && a->kind == CV_ARRAY ? a->u.agg.n : 0;
}

static const struct cval *arr_at(const struct cval *a, uint32_t i)
{
	return a && a->kind == CV_ARRAY && i < a->u.agg.n ? &a->u.agg.e[i] : NULL;
}

/* A [u8; ..N] value's bytes into buf. */
static const char *text_of(const struct cval *a, char *buf, size_t n)
{
	size_t k = 0;
	for (uint32_t i = 0; a && a->kind == CV_ARRAY && i < a->u.agg.n && k + 1 < n; i++)
		buf[k++] = (char)a->u.agg.e[i].u.i;
	buf[k] = 0;
	return buf;
}

static span span_of(const struct cval *s)
{
	span sp = {(uint32_t)get_int(s, "file"), (uint32_t)get_int(s, "start"),
		   (uint32_t)get_int(s, "end")};
	return sp;
}

/* The Lanes' stage named name, or NULL. */
static const struct cval *lane_stage(const struct cval *lanes, const char *name)
{
	const struct cval *st = get(lanes, "stages");
	char buf[64];
	for (uint32_t i = 0; i < arr_len(st); i++)
		if (!strcmp(text_of(get(arr_at(st, i), "name"), buf, sizeof buf), name))
			return arr_at(st, i);
	return NULL;
}

/* A lane type as the dump prints it (types[ty]). */
static const char *lane_type_str(const struct cval *lanes, int64_t ty, char *buf, size_t n)
{
	const struct cval *t = arr_at(get(lanes, "types"), (uint32_t)ty);
	const struct cval *e = t ? get(t, "t") : NULL;
	static const char *const sc[] = {"bool", "i32", "u32", "f32", "q"};
	if (!e || e->kind != CV_ENUM) {
		snprintf(buf, n, "?");
		return buf;
	}
	/* T: Void, Scalar, Vec, Mat, Array, Struct, Position, Texture, Sampler */
	const struct cval *s0 = e->u.agg.n ? &e->u.agg.e[0] : NULL;
	switch (e->tag) {
	case 1: snprintf(buf, n, "%s", sc[s0 ? s0->tag : 0]); break;
	case 2: snprintf(buf, n, "simd<%s, %" PRId64 ">", sc[s0 ? s0->tag : 0], e->u.agg.e[1].u.i); break;
	case 3: snprintf(buf, n, "mat<f32, %" PRId64 ", %" PRId64 ">", e->u.agg.e[0].u.i,
			 e->u.agg.e[1].u.i); break;
	default: snprintf(buf, n, "a %s", e->tag == 5 ? "struct" : "value"); break;
	}
	return buf;
}

/* ---- draws and dispatches (docs/shader.md §3.4, §4) -------------------------------------- */

static struct sh_use *use_of(struct sh_state *st, const struct decl *d)
{
	for (uint32_t i = 0; i < st->n; i++)
		if (st->v[i].d == d)
			return &st->v[i];
	return NULL;
}

/* The shader handle a call's receiver is, or NULL. */
static struct sh_use *handle_of(struct sh_state *st, const struct node *recv)
{
	const struct type *t = recv ? recv->ty : NULL;
	while (t && t->kind == TY_REF)
		t = t->a;
	return t && t->kind == TY_OPAQUE && t->decl && t->decl->kind == DK_SHADER
		? use_of(st, t->decl) : NULL;
}

/* draw(V, F, …): every varying F takes, V writes, with its type (§3.4). */
static void draw_check(struct sh_use *u, struct node *call)
{
	struct node *va = call->n > 0 ? call->list[0] : NULL, *fa = call->n > 1 ? call->list[1] : NULL;
	if (!u->lanes || !va || !fa || va->kind != N_IDENT || fa->kind != N_IDENT)
		return;
	const struct cval *vs = lane_stage(u->lanes, va->name), *fs = lane_stage(u->lanes, fa->name);
	if (!vs || !fs)
		return;
	const struct cval *params = get(u->lanes, "params"), *vary = get(u->lanes, "varyings");
	const struct cval *r = get(fs, "params");
	uint32_t outs = (uint32_t)get_int(vs, "outs");
	int64_t first = get_int(r, "first"), len = get_int(r, "len");
	char a[64], b[64], name[48];
	for (int64_t i = 0; i < len; i++) {
		const struct cval *pm = arr_at(params, (uint32_t)(first + i));
		if (!pm || get(pm, "builtin")->tag != 0)
			continue;   /* a built-in */
		text_of(get(pm, "name"), name, sizeof name);
		int64_t loc = get_int(pm, "location");
		const struct cval *v = arr_at(vary, (uint32_t)loc);
		if (!(outs >> loc & 1)) {
			size_t k = 0;
			char writes[256] = "";
			for (uint32_t j = 0; j < arr_len(vary) && k + 1 < sizeof writes; j++)
				if (outs >> j & 1) {
					char nm[48];
					k += (size_t)snprintf(writes + k, sizeof writes - k, "%s'%s'", k ? ", " : "",
							      text_of(get(arr_at(vary, j), "name"), nm, sizeof nm));
				}
			error_at(fa->sp, "fragment stage '%s' takes varying '%s', which vertex stage '%s' does "
				 "not write; it writes %s", fa->name, name, va->name, k ? writes : "none");
			note_at(span_of(get(pm, "sp")), "'%s' is taken here", name);
			continue;
		}
		/* written: the same name has one type in the shader (the parser
		 * refused another), so a mismatch is the fragment's own */
		if (v && get_int(v, "ty") != get_int(pm, "ty")) {
			error_at(fa->sp, "fragment stage '%s' takes varying '%s' as %s; vertex stage '%s' "
				 "writes it as %s", fa->name, name,
				 lane_type_str(u->lanes, get_int(pm, "ty"), a, sizeof a), va->name,
				 lane_type_str(u->lanes, get_int(v, "ty"), b, sizeof b));
			note_at(span_of(get(v, "sp")), "'@%s' is written here", name);
		}
	}
}

/* The bound-before-use walk of one function (§4): for each handle in a
 * local, the bindings bound on every path, and the block depth of the
 * local each bound value is rooted in. */
#define BW_MAX 16
struct bw {
	struct sh_state *st;
	uint32_t n;
	struct decl *h[BW_MAX];
	uint32_t bound[BW_MAX];
	uint8_t depth[BW_MAX][32];
	int dead;                    /* after a return, break or continue */
	struct decl *loc[256];       /* the locals declared so far, and their depths */
	uint8_t locd[256];
	uint32_t nloc;
};

static int bw_handle(struct bw *w, const struct decl *d)
{
	for (uint32_t i = 0; i < w->n; i++)
		if (w->h[i] == d)
			return (int)i;
	return -1;
}

static int bw_depth(const struct bw *w, const struct decl *d)
{
	for (uint32_t i = w->nloc; i > 0; i--)
		if (w->loc[i - 1] == d)
			return w->locd[i - 1];
	return 0;   /* a parameter, a static: as long as the function */
}

/* The local a reference expression is rooted in (&x, &mut x.f, &mut a[..]). */
static struct decl *root_decl(struct node *x)
{
	while (x && (x->kind == N_UNARY || x->kind == N_MEMBER || x->kind == N_INDEX ||
		     x->kind == N_PAREN))
		x = x->a;
	return x && x->kind == N_IDENT ? x->decl : NULL;
}

static void bw_expr(struct bw *w, struct node *x, int depth);

static void bw_join(struct bw *w, const struct bw *a, const struct bw *b)
{
	/* what both bound; a branch that ended in a return adds nothing */
	if (a->dead && b->dead) {
		w->dead = 1;
		return;
	}
	const struct bw *only = a->dead ? b : b->dead ? a : NULL;
	for (uint32_t i = 0; i < w->n; i++)
		w->bound[i] = only ? only->bound[i] : a->bound[i] & b->bound[i];
	w->dead = 0;
}

/* Leaving a block of depth d: a binding rooted in one of its locals is
 * bound no more. */
static void bw_leave(struct bw *w, int d)
{
	for (uint32_t i = 0; i < w->n; i++)
		for (uint32_t k = 0; k < 32; k++)
			if ((w->bound[i] >> k & 1) && w->depth[i][k] >= d)
				w->bound[i] &= ~(1u << k);
	while (w->nloc && w->locd[w->nloc - 1] >= d)
		w->nloc--;
}

static void bw_call(struct bw *w, struct node *x, int depth)
{
	struct node *callee = x->a, *recv = callee && callee->kind == N_MEMBER ? callee->a : NULL;
	struct sh_use *u = recv ? handle_of(w->st, recv) : NULL;
	if (!u || !callee->name || recv->kind != N_IDENT || !recv->decl)
		return;
	int h = bw_handle(w, recv->decl);
	if (h < 0)
		return;   /* a handle the function received: taken as bound */
	const char *m = callee->name;
	if (!strcmp(m, "bind")) {
		for (uint32_t i = 0; i < x->n; i++) {
			uint32_t k;
			if (x->list[i]->kind != N_NAMED_ARG || !sh_binding(u->x, x->list[i]->name, &k) ||
			    k >= 32)
				continue;
			w->bound[h] |= 1u << k;
			struct decl *rd = root_decl(x->list[i]->a);
			w->depth[h][k] = (uint8_t)(rd ? bw_depth(w, rd) : 0);
		}
		return;
	}
	if ((strcmp(m, "dispatch") && strcmp(m, "draw")) || !u->lanes)
		return;
	if (!strcmp(m, "draw"))
		draw_check(u, x);
	for (uint32_t s = 0; s < 2 && s < x->n; s++) {
		struct node *a = x->list[s];
		if (a->kind != N_IDENT || (s == 1 && strcmp(m, "draw")))
			continue;
		const struct cval *ls = lane_stage(u->lanes, a->name);
		if (!ls)
			continue;
		uint32_t need = (uint32_t)(get_int(ls, "reads") | get_int(ls, "writes"));
		uint32_t k = 0;
		for (uint32_t i = 0; i < u->x->n; i++) {
			struct node *b = u->x->list[i];
			if (b->kind != N_SH_BIND)
				continue;
			if ((need >> k & 1) && !(w->bound[h] >> k & 1) && !w->dead) {
				error_at(a->sp, "%s of '%s' needs binding '%s' of shader '%s', which is not "
					 "bound on every path to here (bind it first: %s.bind(%s = …))", m,
					 a->name, b->name, u->x->name, recv->name, b->name);
				return;
			}
			k++;
		}
	}
	(void)depth;
}

static void bw_block(struct bw *w, struct node *b, int depth)
{
	if (!b)
		return;
	if (b->kind != N_BLOCK) {
		bw_expr(w, b, depth);
		return;
	}
	for (uint32_t i = 0; i < b->n; i++)
		bw_expr(w, b->list[i], depth + 1);
	bw_leave(w, depth + 1);
}

static void bw_expr(struct bw *w, struct node *x, int depth)
{
	if (!x || depth > 300)
		return;
	switch (x->kind) {
	case N_BINDING:
		bw_expr(w, x->c, depth);
		if (x->a && x->a->kind == N_IDENT && x->a->decl && w->nloc < 256) {
			w->loc[w->nloc] = x->a->decl;
			w->locd[w->nloc++] = (uint8_t)depth;
			const struct type *t = x->a->decl->ty;
			if (t && t->kind == TY_OPAQUE && t->decl && t->decl->kind == DK_SHADER &&
			    t->sub == SH_LOADED && w->n < BW_MAX) {
				int h = bw_handle(w, x->a->decl);
				if (h < 0)
					h = (int)w->n++;
				w->h[h] = x->a->decl;
				w->bound[h] = 0;
			}
		}
		return;
	case N_BLOCK:
		bw_block(w, x, depth);
		return;
	case N_IF: {
		bw_expr(w, x->a, depth);
		struct bw a = *w, b = *w;
		bw_block(&a, x->b, depth);
		if (x->c)
			bw_block(&b, x->c, depth);
		bw_join(w, &a, &b);
		return;
	}
	case N_WHILE: case N_FOR: case N_LOOP: {
		bw_expr(w, x->kind == N_FOR ? x->b : x->a, depth);
		struct bw body = *w;
		bw_block(&body, x->kind == N_WHILE ? x->b : x->kind == N_FOR ? x->c : x->a, depth);
		return;   /* after the loop: what was bound before it */
	}
	case N_MATCH: {
		bw_expr(w, x->a, depth);
		struct bw acc = *w;
		acc.dead = 1;
		for (uint32_t i = 0; i < x->n; i++) {
			struct bw arm = *w;
			bw_expr(&arm, x->list[i]->b, depth);
			bw_block(&arm, x->list[i]->c, depth);
			struct bw j = *w;
			bw_join(&j, &acc, &arm);
			acc = j;
		}
		if (x->n)
			*w = acc;
		return;
	}
	case N_RETURN: case N_BREAK: case N_CONTINUE:
		bw_expr(w, x->a, depth);
		w->dead = 1;
		return;
	case N_CALL:
		bw_expr(w, x->a, depth);
		for (uint32_t i = 0; i < x->n; i++)
			bw_expr(w, x->list[i], depth);
		bw_call(w, x, depth);
		return;
	case N_FN: case N_SHADER: case N_PROGRAM: case N_OPAQUE:
		return;
	default:
		bw_expr(w, x->a, depth);
		bw_expr(w, x->b, depth);
		bw_expr(w, x->c, depth);
		bw_expr(w, x->d, depth);
		for (uint32_t i = 0; i < x->n; i++)
			bw_expr(w, x->list[i], depth);
		return;
	}
}

/* Every function of the program, its handles' binds, dispatches and draws. */
static void calls_check(struct program *p, struct sh_state *st)
{
	struct bw *w = arena_alloc(&p->a, sizeof *w);
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t j = 0; j < p->mods[i]->nfiles; j++) {
			struct node *root = p->mods[i]->files[j].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *fn = root->list[k];
				if (fn->kind != N_FN || !fn->c)
					continue;
				memset(w, 0, sizeof *w);
				w->st = st;
				bw_block(w, fn->c, 0);
			}
		}
}

/* ---- the engine (docs/shader.md §11, §13) ------------------------------------------ */

/* Every S.load(…): the shader is loaded. */
static void load_walk(struct sh_state *st, struct node *x, int depth)
{
	if (!x || depth > 400)
		return;
	if (x->kind == N_CALL && x->a && x->a->kind == N_MEMBER && x->a->name &&
	    !strcmp(x->a->name, "load") && x->a->a) {
		const struct type *t = x->a->a->ty;
		struct sh_use *u = t && t->kind == TY_OPAQUE && t->decl && t->decl->kind == DK_SHADER &&
			t->sub == SH_DECL ? use_of(st, t->decl) : NULL;
		if (u && !u->load)
			u->load = x;
	}
	/* the second pass: S.load() is the call of S__load (§13) */
	const struct decl *fd = x->kind == N_CALL && x->a && x->a->kind == N_IDENT ? x->a->decl : NULL;
	size_t fl = fd && fd->kind == DK_FN && fd->name ? strlen(fd->name) : 0;
	if (fl > 6 && !strcmp(fd->name + fl - 6, "__load"))
		for (uint32_t i = 0; i < st->n; i++)
			if (st->v[i].mod == fd->mod && strlen(st->v[i].x->name) == fl - 6 &&
			    !strncmp(st->v[i].x->name, fd->name, fl - 6) && !st->v[i].load)
				st->v[i].load = x;
	load_walk(st, x->a, depth + 1);
	load_walk(st, x->b, depth + 1);
	load_walk(st, x->c, depth + 1);
	load_walk(st, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		load_walk(st, x->list[i], depth + 1);
}

/* The gpu structs a type reaches that another module than m declares. */
static void foreign_structs(const struct type *t, const struct module *m, const struct decl **out,
			    uint32_t *n, int depth)
{
	if (!t || depth > 16)
		return;
	if (t->kind == TY_REF || t->kind == TY_ARRAY || t->kind == TY_SIMD) {
		foreign_structs(t->a, m, out, n, depth + 1);
		return;
	}
	if (t->kind != TY_STRUCT || !t->decl)
		return;
	for (uint32_t i = 0; i < *n; i++)
		if (out[i] == t->decl)
			return;
	if (t->decl->mod != m && *n < 16)
		out[(*n)++] = t->decl;
	struct type *ft[256];
	uint32_t offs[256], k = type_fields((struct type *)t, ft, offs, 256);
	for (uint32_t i = 0; i < k; i++)
		foreign_structs(ft[i], m, out, n, depth + 1);
}

/* The generated file's name: "<shader NAME>" ("<shader M.NAME>" in a
 * module other than the root's). */
static void source_name(const struct program *p, const struct sh_use *u, char *buf, size_t n)
{
	if (u->mod == p->mods[0])
		snprintf(buf, n, "<shader %s>", u->x->name);
	else
		snprintf(buf, n, "<shader %s.%s>", u->mod->name, u->x->name);
}

/* The text of the file of module m named name, or NULL. */
static const struct source_file *module_file(const struct module *m, const char *name)
{
	for (uint32_t i = 0; i < m->nfiles; i++) {
		const struct node *root = m->files[i].root;
		const struct source_file *f = root ? diag_file(root->sp.file) : NULL;
		if (f && f->name && !strcmp(f->name, name))
			return f;
	}
	return NULL;
}

/* The engine's source of shader u: the uses of the structs of other
 * modules its bindings reach, then the Image's text (§13); onto the
 * sources, and the program asked to load again when it does not hold it. */
static void keep_source(struct lib *L, struct sh_state *st, struct sh_use *u, const struct cval *src)
{
	const struct decl *fs[16];
	uint32_t nfs = 0;
	for (uint32_t i = 0; i < u->x->n; i++)
		if (u->x->list[i]->kind == N_SH_BIND)
			foreign_structs(u->x->list[i]->ty, u->mod, fs, &nfs, 0);
	size_t len = 0, cap = arr_len(src) + 128 * (nfs + 1);
	char *text = arena_alloc(&L->p->a, cap + 1);
	for (uint32_t i = 0; i < nfs; i++)
		len += (size_t)snprintf(text + len, cap - len, "use %s.{%s}\n", fs[i]->mod->name,
					fs[i]->name);
	for (uint32_t i = 0; i < arr_len(src) && len < cap; i++)
		text[len++] = (char)src->u.agg.e[i].u.i;
	text[len] = 0;
	if (st->nsrc == 64)
		return;
	char name[256];
	source_name(L->p, u, name, sizeof name);
	struct shader_source *s = &st->src[st->nsrc++];
	s->module = u->mod->name;
	s->name = arena_alloc(&L->p->a, strlen(name) + 1);
	memcpy((char *)s->name, name, strlen(name) + 1);
	s->text = text;
	s->len = len;
	const struct source_file *f = module_file(u->mod, name);
	if (!f || f->len != len || memcmp(f->text, text, len))
		st->reload = 1;
}

/* lower(h: &Header, l: &Lanes) -> Image of shader u's engine. */
static void lower_shader(struct lib *L, struct sh_state *st, struct sh_use *u, struct module *eng)
{
	struct decl *fd = lib_fn(L, eng, "lower", 0);
	if (!fd || fd->ty->n != 2 || fd->ty->list[0]->kind != TY_REF ||
	    fd->ty->list[1]->kind != TY_REF) {
		error_at(u->x->aux, "engine '%s' (%s) has no fn lower(h: &Header, l: &Lanes) -> Image "
			 "(docs/stdlib.md)", st->engine, eng->name);
		return;
	}
	ct_begin(L->ev, u->x->sp, "the lowering of shader", u->x->name, eng);
	struct cval *a[2] = {ct_ref(L->ev, u->hdr, fd->ty->list[0], u->x->sp),
			     ct_ref(L->ev, u->lanes, fd->ty->list[1], u->x->sp)};
	struct cval *img = a[0] && a[1] ? ct_call(L->ev, u->x->aux, fd->node, a, 2) : NULL;
	if (!img || ct_failed(L->ev))
		return;
	u->img = ct_keep(L->ev, img, u->x->sp);
	const struct cval *src = get(u->img, "source");
	if (src && src->kind == CV_ARRAY)
		keep_source(L, st, u, src);
}

/* Each call of a handle's method to the engine's optional
 * check_call(h: &Header, l: &Lanes, call: &Call) (§11). */
static void check_calls(struct lib *L, struct sh_state *st, struct module *eng, struct node *x,
			int depth)
{
	if (!x || depth > 400)
		return;
	struct node *callee = x->kind == N_CALL ? x->a : NULL;
	struct sh_use *u = callee && callee->kind == N_MEMBER && callee->name
		? handle_of(st, callee->a) : NULL;
	struct decl *fd = u && u->lanes ? lib_fn(L, eng, "check_call", 0) : NULL;
	if (fd && fd->ty->n == 3 && fd->ty->list[2]->kind == TY_REF &&
	    fd->ty->list[2]->a->kind == TY_STRUCT) {
		struct lib E = *L;
		E.at = callee->nsp;
		ct_begin(L->ev, callee->nsp, "the call of", callee->name, eng);
		struct cval *cv = new_struct(&E, fd->ty->list[2]->a);
		if (cv && !set_text(&E, cv, "method", callee->name, strlen(callee->name)) &&
		    !set_span(&E, cv, "sp", callee->nsp)) {
			struct cval *a[3] = {ct_ref(L->ev, u->hdr, fd->ty->list[0], callee->nsp),
					     ct_ref(L->ev, u->lanes, fd->ty->list[1], callee->nsp),
					     ct_ref(L->ev, cv, fd->ty->list[2], callee->nsp)};
			if (a[0] && a[1] && a[2])
				ct_call(L->ev, callee->nsp, fd->node, a, 3);
		}
	}
	check_calls(L, st, eng, x->a, depth + 1);
	check_calls(L, st, eng, x->b, depth + 1);
	check_calls(L, st, eng, x->c, depth + 1);
	check_calls(L, st, eng, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		check_calls(L, st, eng, x->list[i], depth + 1);
}

/* ---- the pass ---------------------------------------------------------------------- */

static struct module *find_module(struct program *p, const char *name)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		if (!strcmp(p->mods[i]->name, name))
			return p->mods[i];
	return NULL;
}

static struct sh_state *state_of(struct program *p)
{
	if (!p->shaders) {
		p->shaders = arena_alloc(&p->a, sizeof(struct sh_state));
		memset(p->shaders, 0, sizeof(struct sh_state));
	}
	return p->shaders;
}

/* The stable part of a shader's interface. Ignore source positions and
 * the stage bodies' token ranges. Include nested field layouts, workgroup
 * shape and the parser's sampled/storage texture decisions. */
static uint64_t interface_hash(const struct cval *v, uint64_t h)
{
	h = (h ^ v->kind) * UINT64_C(1099511628211);
	if (v->kind == CV_INT || v->kind == CV_BOOL)
		return (h ^ (uint64_t)v->u.i) * UINT64_C(1099511628211);
	if (v->kind != CV_STRUCT && v->kind != CV_ENUM && v->kind != CV_ARRAY)
		return h;
	h = (h ^ v->tag) * UINT64_C(1099511628211);
	h = (h ^ v->u.agg.n) * UINT64_C(1099511628211);
	const struct cval *sp = NULL, *first = NULL, *count = NULL;
	if (v->kind == CV_STRUCT) {
		sp = get(v, "sp");
		if (get(v, "workgroup")) {
			first = get(v, "first");
			count = get(v, "count");
		}
	}
	for (uint32_t i = 0; i < v->u.agg.n; i++) {
		const struct cval *x = &v->u.agg.e[i];
		if (x != sp && x != first && x != count)
			h = interface_hash(x, h);
	}
	return h;
}

/* One shader: its Header and tokens to std.shader.parse; the Lanes it
 * returns onto x->val, the Header onto the declaration's val. */
static void one_shader(struct lib *L, struct sh_use *u)
{
	struct node *x = u->x;
	struct decl *parse = lib_fn(L, L->m, "parse", 1);
	struct type *ht = lib_type(L, "Header");
	if (!parse || !ht || parse->ty->n != 2)
		return;
	ct_begin(L->ev, x->sp, "shader", x->name, u->mod);
	uint32_t ntok = 0;
	struct cval *h = header_val(L, x, ht, &ntok);
	if (!h || ct_failed(L->ev))
		return;
	struct type *tref = parse->ty->list[1];
	if (tref->kind != TY_REF || tref->a->kind != TY_ARRAY) {
		error_at(L->at, "std.shader's parse takes the tokens as &[Token] (docs/stdlib.md)");
		return;
	}
	if (ntok > SHADER_MAX_TOKENS) {
		error_at(x->aux, "shader '%s' has more than SHADER_MAX_TOKENS = %d tokens in its stages",
			 x->name, SHADER_MAX_TOKENS);
		return;
	}
	struct cval *toks = ct_agg(L->ev, CV_ARRAY, tref->a, 0, ntok ? ntok : 1, L->at);
	for (uint32_t i = 0; toks && i < x->n; i++)
		if (x->list[i]->kind == N_SH_STAGE && stage_tokens(L, x->list[i], toks, tref->a->a))
			return;
	struct cval *args[2] = {ct_ref(L->ev, h, parse->ty->list[0], x->sp),
				toks ? ct_ref(L->ev, toks, tref, x->sp) : NULL};
	struct cval *lanes = args[0] && args[1] ? ct_call(L->ev, x->aux, parse->node, args, 2) : NULL;
	if (!lanes || ct_failed(L->ev))
		return;
	uint64_t id = interface_hash(h, UINT64_C(14695981039346656037));
	id = interface_hash(get(lanes, "bindings"), id);
	if (set_int(L, h, "interface_id", id & INT64_MAX))
		return;
	u->lanes = x->val = ct_keep(L->ev, lanes, x->sp);
	u->hdr = u->d->val = ct_keep(L->ev, h, x->sp);
}

/* `gyr check --shaders`: std.shader.dump's text, then the engine's. */
static void dump_shader(struct lib *L, struct sh_use *u, FILE *out, const char *prefix)
{
	struct decl *dfn = lib_fn(L, L->m, "dump", 1);
	if (!dfn || dfn->ty->n != 3 || !u->hdr || !u->lanes)
		return;
	struct type *ot = dfn->ty->list[2];
	if (ot->kind != TY_REF || ot->a->kind != TY_ARRAY)
		return;
	ct_begin(L->ev, u->x->sp, "the dump of shader", u->x->name, u->mod);
	struct cval *text = ct_agg(L->ev, CV_ARRAY, ot->a, 0, ot->a->len, u->x->sp);
	struct cval *a[3] = {ct_ref(L->ev, u->hdr, dfn->ty->list[0], u->x->sp),
			     ct_ref(L->ev, u->lanes, dfn->ty->list[1], u->x->sp),
			     text ? ct_ref(L->ev, text, ot, u->x->sp) : NULL};
	if (!a[0] || !a[1] || !a[2] || !ct_call(L->ev, u->x->aux, dfn->node, a, 3))
		return;
	if (*prefix) {
		/* "shader NAME" of a library's shader: its module's name first */
		fprintf(out, "shader %s", prefix);
		uint32_t i = 7;
		for (; i < text->u.agg.n; i++)
			fputc((int)(uint8_t)text->u.agg.e[i].u.i, out);
	} else {
		for (uint32_t i = 0; i < text->u.agg.n; i++)
			fputc((int)(uint8_t)text->u.agg.e[i].u.i, out);
	}
}

/* The engine's optional dump(h: &Header, l: &Lanes, img: &Image, out:
 * &mut Text) after std.shader's (§6; the SPIR-V engine's modules,
 * docs/gpu.md §3.5). */
static void dump_engine(struct lib *L, struct module *eng, struct sh_use *u, FILE *out)
{
	struct decl *dfn = eng && u->img ? lib_fn(L, eng, "dump", 0) : NULL;
	if (!dfn || dfn->ty->n != 4 || !u->hdr || !u->lanes)
		return;
	struct type *it = dfn->ty->list[2], *ot = dfn->ty->list[3];
	if (it->kind != TY_REF || ot->kind != TY_REF || ot->a->kind != TY_ARRAY)
		return;
	ct_begin(L->ev, u->x->sp, "the engine's dump of shader", u->x->name, eng);
	struct cval *text = ct_agg(L->ev, CV_ARRAY, ot->a, 0, ot->a->len, u->x->sp);
	struct cval *a[4] = {ct_ref(L->ev, u->hdr, dfn->ty->list[0], u->x->sp),
			     ct_ref(L->ev, u->lanes, dfn->ty->list[1], u->x->sp),
			     ct_ref(L->ev, u->img, it, u->x->sp),
			     text ? ct_ref(L->ev, text, ot, u->x->sp) : NULL};
	if (!a[0] || !a[1] || !a[2] || !a[3] || !ct_call(L->ev, u->x->aux, dfn->node, a, 4))
		return;
	for (uint32_t i = 0; i < text->u.agg.n; i++)
		fputc((int)(uint8_t)text->u.agg.e[i].u.i, out);
}

/* With an engine that writes source: that source, as the program holds it
 * (docs/shader.md §6, §13). */
static void dump_source(struct sh_state *st, struct sh_use *u, FILE *out)
{
	for (uint32_t i = 0; i < st->nsrc; i++) {
		const struct shader_source *s = &st->src[i];
		if (strcmp(s->module, u->mod->name) || !strstr(s->name, u->x->name))
			continue;
		uint32_t lines = 0;
		for (size_t k = 0; k < s->len; k++)
			lines += s->text[k] == '\n';
		fprintf(out, "  engine %s: %s, %u lines of Gyr\n", st->engine, s->name, lines);
		fwrite(s->text, 1, s->len, out);
		if (s->len && s->text[s->len - 1] != '\n')
			fputc('\n', out);
		fprintf(out, "  end of %s\n", s->name);
	}
}

static struct module *std_shader(struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		if (p->mods[i]->std && (!strcmp(p->mods[i]->name, "std.shader") ||
					!strcmp(p->mods[i]->name, "shader")))
			return p->mods[i];
	return NULL;
}

void shader_bodies(struct ct_ev *ev, struct program *p, int dump, FILE *out)
{
	struct sh_state *st = state_of(p);
	struct lib L = {p, ev, std_shader(p), {0, 0, 0}};
	st->n = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		struct module *m = p->mods[i];
		for (uint32_t j = 0; j < m->nfiles; j++) {
			struct node *root = m->files[j].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *x = root->list[k];
				struct decl *d = x->kind == N_SHADER && x->name
					? symtab_get(&m->items, x->name) : NULL;
				if (!d || d->kind != DK_SHADER)
					continue;
				if (st->n == 64) {
					error_at(x->aux, "a program has at most 64 shaders");
					return;
				}
				struct sh_use *u = &st->v[st->n++];
				memset(u, 0, sizeof *u);
				u->x = x;
				u->d = d;
				u->mod = m;
			}
		}
	}
	for (uint32_t i = 0; i < st->n; i++) {
		struct sh_use *u = &st->v[i];
		L.at = u->x->aux;
		if (!L.m) {
			error_at(u->x->aux, "shader bodies are parsed by std.shader, which no standard "
				 "library loaded here has (use --std DIR or GYR_STD)");
			return;
		}
		int before = diag_error_count();
		one_shader(&L, u);
		if (diag_error_count() != before) {
			u->x->val = NULL;
			u->lanes = NULL;
		}
	}
	if (diag_error_count())
		return;
	calls_check(p, st);
	/* each loaded shader on its engine (§11): a shader never loaded needs
	 * none, as a function never called needs no code (dumped: lowered) */
	char dotted[64];
	snprintf(dotted, sizeof dotted, "hal.engines.%s", st->engine);
	struct module *eng = st->engine[0] ? find_module(p, dotted) : NULL;
	st->nsrc = 0;
	st->reload = 0;
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t j = 0; j < p->mods[i]->nfiles; j++)
			load_walk(st, p->mods[i]->files[j].root, 0);
	for (uint32_t i = 0; st->engine[0] && i < st->n && !diag_error_count(); i++) {
		struct sh_use *u = &st->v[i];
		if (!u->lanes || (!u->load && !dump))
			continue;
		L.at = u->x->aux;
		if (!eng) {
			error_at(u->load ? u->load->a->nsp : u->x->aux, "shader '%s' needs engine '%s', which "
				 "the standard library loaded here does not have (std/hal/engines/%s, "
				 "docs/stdlib.md)", u->x->name, st->engine, st->engine);
			continue;
		}
		lower_shader(&L, st, u, eng);
	}
	if (eng && !diag_error_count())
		for (uint32_t i = 0; i < p->nmods; i++)
			for (uint32_t j = 0; j < p->mods[i]->nfiles; j++)
				check_calls(&L, st, eng, p->mods[i]->files[j].root, 0);
	/* a second pass follows (src/driver.c): the dump is that pass's */
	if (!dump || diag_error_count() || st->reload)
		return;
	for (uint32_t i = 0; i < st->n; i++) {
		struct sh_use *u = &st->v[i];
		char prefix[256] = "";
		if (u->mod != p->mods[0])
			snprintf(prefix, sizeof prefix, "%s.", u->mod->name);
		L.at = u->x->aux;
		dump_shader(&L, u, out, prefix);
		dump_engine(&L, eng, u, out);
		dump_source(st, u, out);
	}
	(void)find_module;
}

/* A string literal's text without its quotes, from its source. */
static int lit_text(const struct node *x, char *buf, size_t cap)
{
	buf[0] = 0;
	if (!x || x->kind != N_STRING)
		return -1;
	const struct source_file *sf = diag_file(x->sp.file);
	const char *t = sf->text + x->sp.start, *e = sf->text + x->sp.end;
	if (e - t < 2 || t[0] != '"' || e[-1] != '"' || (size_t)(e - t - 2) >= cap)
		return -1;
	snprintf(buf, cap, "%.*s", (int)(e - t - 2), t + 1);
	return 0;
}

/* The host manifest's GPU (docs/shader.md §11.1), read from its syntax as
 * caps_bool reads CAPS: each engine's name, std.gpu backend module and
 * libraries, the first the host's default. host_check reads it again as
 * values and reports what is wrong with it. */
int shader_host_gpu(const struct module *m, struct shader_gpu *out, int max)
{
	int n = 0;
	for (uint32_t f = 0; m && f < m->nfiles; f++) {
		const struct node *root = m->files[f].root;
		for (uint32_t k = 0; root && k < root->n; k++) {
			const struct node *x = root->list[k], *arr = x->c;
			if (x->kind != N_BINDING || !x->a || !x->a->name || strcmp(x->a->name, "GPU") || !arr ||
			    arr->kind != N_ARRAY)
				continue;
			for (uint32_t j = 0; j < arr->n && n < max; j++) {
				const struct node *lit = arr->list[j];
				if (!lit || lit->kind != N_STRUCT_LIT)
					continue;
				struct shader_gpu *g = &out[n];
				memset(g, 0, sizeof *g);
				for (uint32_t i = 0; i < lit->n; i++) {
					const struct node *fi = lit->list[i];
					if (fi->kind != N_FIELD_INIT || !fi->name)
						continue;
					if (!strcmp(fi->name, "name"))
						lit_text(fi->a, g->name, sizeof g->name);
					else if (!strcmp(fi->name, "backend"))
						lit_text(fi->a, g->backend, sizeof g->backend);
					else if (!strcmp(fi->name, "libs"))
						lit_text(fi->a, g->libs, sizeof g->libs);
				}
				if (g->name[0])
					n++;
			}
		}
	}
	return n;
}

/* The program's shader engine (§11.1) and, through *backend, std.gpu's
 * backend module for it ("" for none): under gyr test the CPU-lanes
 * engine; on a host --shader-engine, else [shader] engine, else the first
 * of its manifest's GPU (cpu_lanes when it has none); on a part cpu_lanes.
 * A name the host does not offer is an error naming its list, at gyr.toml
 * when it came from there (report: once, when the program is resolved). */
const char *shader_pick_engine(struct program *p, const char *cli, const char **backend, int report)
{
	static char picked[16], back[64];
	const struct module *host = mod_prefixed(p, "hal.hosts.");
	*backend = "";
	/* on a host the CPU-lanes engine's std.gpu is gpu.cpu: buffers in the
	 * process's memory, no device (docs/gpu.md §11) */
	if (p->test_image) {
		if (host)
			*backend = "gpu.cpu";
		return "cpu_lanes";   /* gyr test: no GPU (§11.1) */
	}
	if (!host)
		return mod_prefixed(p, "hal.devices.") ? "cpu_lanes" : "";
	struct shader_gpu g[SHADER_MAX_GPU];
	int n = shader_host_gpu(host, g, SHADER_MAX_GPU);
	char toml[16];
	ct_toml_shader_engine(p, toml, sizeof toml);
	const char *want = cli && *cli ? cli : toml[0] ? toml : NULL;
	if (!want) {
		if (!n && caps_bool(host, "gpu", 0))
			return "spirv";
		if (!n) {
			*backend = "gpu.cpu";
			return "cpu_lanes";
		}
		snprintf(picked, sizeof picked, "%.15s", g[0].name);
		snprintf(back, sizeof back, "%.63s", g[0].backend);
		*backend = back;
		return picked;
	}
	if (!strcmp(want, "cpu_lanes")) {
		*backend = "gpu.cpu";
		return "cpu_lanes";   /* every host runs the CPU engine */
	}
	for (int i = 0; i < n; i++)
		if (!strcmp(g[i].name, want)) {
			snprintf(picked, sizeof picked, "%.15s", g[i].name);
			snprintf(back, sizeof back, "%.63s", g[i].backend);
			*backend = back;
			return picked;
		}
	if (report) {
		char names[160] = "";
		for (int i = 0; i < n; i++) {
			size_t l = strlen(names);
			if (l + sizeof g[i].name + 4 < sizeof names)
				snprintf(names + l, sizeof names - l, "'%.15s', ", g[i].name);
		}
		char hn[64];   /* the module's name, as the host names itself */
		snprintf(hn, sizeof hn, "%s", host->name + 10);
		for (char *q = hn; *q; q++)
			if (*q == '_')
				*q = '-';
		if (cli && *cli)
			error_plain("--shader-engine %s: host %s offers %scpu_lanes (its manifest's GPU, "
				    "docs/stdlib.md)", want, hn, names);
		else
			error_plain("gyr.toml: [shader] engine = \"%s\": host %s offers %scpu_lanes (its "
				    "manifest's GPU, docs/stdlib.md)", want, hn, names);
	}
	return "";
}

void shader_engines_load(struct program *p, const char *cli)
{
	struct sh_state *st = state_of(p);
	const char *backend;
	const char *e = shader_pick_engine(p, cli, &backend, 1);
	snprintf(st->engine, sizeof st->engine, "%s", e);
	if (*e) {
		char dotted[64];
		snprintf(dotted, sizeof dotted, "hal.engines.%s", e);
		program_add_module(p, dotted);
	}
}

const char *shader_engine(const struct program *p)
{
	return p->shaders ? p->shaders->engine : "";
}

int shader_reload(const struct program *p)
{
	return p->shaders && p->shaders->reload;
}

const struct shader_source *shader_sources(const struct program *p, uint32_t *n)
{
	const struct sh_state *st = p->shaders;
	*n = st ? st->nsrc : 0;
	return st ? st->src : NULL;
}

/* GSH1, little endian. Publish one complete file at a time. The runtime
 * also checks the interface, lengths and checksum before calling a driver. */
void shader_emit(struct program *p, const char *dir)
{
	const struct sh_state *st = p->shaders;
	int emitted = 0;
	for (uint32_t i = 0; st && i < st->n; i++) {
		const struct sh_use *u = &st->v[i];
		if (!u->img)
			continue;
		const struct cval *msl = get(u->img, "msl"), *words = get(u->img, "words");
		const struct cval *lens = get(u->img, "len");
		if (!msl && (!words || !lens))
			continue;
		char path[4096], tmp[4160];
		int n = snprintf(path, sizeof path, "%s/%s%s%s.gsh", dir,
				 u->mod == p->mods[0] ? "" : u->mod->name,
				 u->mod == p->mods[0] ? "" : ".", u->x->name);
		if (n < 0 || (size_t)n >= sizeof path) {
			error_plain("--emit-shaders: output path exceeds 4095 bytes");
			return;
		}
		uint64_t id = (uint64_t)get_int(u->hdr, "interface_id");
		uint32_t head[14] = {0x31485347, msl ? 2 : 1, (uint32_t)id, (uint32_t)(id >> 32),
				     arr_len(get(u->lanes, "stages")), 0};
		uint32_t size = msl ? arr_len(msl) : 4 * arr_len(words);
		if (msl)
			head[6] = size;
		else
			for (uint32_t k = 0; k < arr_len(lens) && k < 8; k++)
				head[6 + k] = (uint32_t)arr_at(lens, k)->u.i;
		uint8_t *payload = arena_alloc(&p->a, size);
		uint32_t sum = 2166136261u;
		for (uint32_t k = 0; k < 8; k++)
			sum = (sum ^ head[6 + k]) * 16777619u;
		for (uint32_t k = 0; k < size; k++) {
			payload[k] = msl ? (uint8_t)arr_at(msl, k)->u.i :
				(uint8_t)((uint32_t)arr_at(words, k / 4)->u.i >> (8 * (k % 4)));
			sum = (sum ^ payload[k]) * 16777619u;
		}
		head[5] = sum;
		snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid());
		FILE *f = fopen(tmp, "wbx");
		if (!f) {
			error_plain("cannot create %s: %s", tmp, strerror(errno));
			return;
		}
		for (uint32_t k = 0; k < 14; k++)
			for (unsigned j = 0; j < 4; j++)
				fputc((uint8_t)(head[k] >> (8 * j)), f);
		int bad = fwrite(payload, 1, size, f) != size || ferror(f);
		if (fclose(f) || bad || rename(tmp, path)) {
			error_plain("cannot publish %s: %s", path, strerror(errno));
			remove(tmp);
			return;
		}
		printf("shader %s (%s, %u bytes)\n", path, st->engine, size);
		emitted++;
	}
	if (!emitted)
		error_plain("--emit-shaders needs a loaded Metal or Vulkan shader");
}

int shader_print_size(const struct program *p, const char *name, shader_fn_size size, void *ctx,
		      FILE *out)
{
	const struct sh_state *st = p->shaders;
	const struct sh_use *u = NULL;
	for (uint32_t i = 0; st && i < st->n; i++)
		if (!strcmp(st->v[i].x->name, name))
			u = &st->v[i];
	if (!u || !u->lanes) {
		error_plain("size --shader: the program has no shader '%s'%s", name,
			    u ? " its engine lowered (it is never loaded)" : "");
		return -1;
	}
	if (!u->img) {
		error_plain("size --shader: shader '%s' is never loaded, so its engine lowers nothing",
			    name);
		return -1;
	}
	/* the engine's lanes (its LANES), the bindings' sizes */
	int64_t lanes = 0;
	char dotted[64];
	snprintf(dotted, sizeof dotted, "hal.engines.%s", st->engine);
	for (uint32_t i = 0; i < p->nmods; i++)
		if (!strcmp(p->mods[i]->name, dotted)) {
			const struct decl *d = symtab_get(&p->mods[i]->items, intern_cstr((intern_table *)&p->names, "LANES"));
			if (d && d->val && d->val->kind == CV_INT)
				lanes = d->val->u.i;
		}
	const struct cval *stages = get(u->lanes, "stages"), *binds = get(u->lanes, "bindings"),
			  *types = get(u->lanes, "types");
	/* an engine whose Image holds a module per stage (the SPIR-V
	 * engine's words, first, len): each stage's module, its bytes and
	 * instructions (a SPIR-V instruction's first word holds its count) */
	const struct cval *words = get(u->img, "words"), *mfirst = get(u->img, "first"),
			  *mlen = get(u->img, "len");
	int modules = words && mfirst && mlen && words->kind == CV_ARRAY;
	/* the Metal engine's: one source, each stage's part of it (its msl,
	 * msl_first, msl_len): its bytes, statements and bound checks */
	const struct cval *msl = get(u->img, "msl"), *sfirst = get(u->img, "msl_first"),
			  *slen = get(u->img, "msl_len");
	int source = !modules && msl && sfirst && slen && msl->kind == CV_ARRAY;
	if (modules)
		fprintf(out, "shader %s on %s (a module a stage)\n", name, st->engine);
	else if (source)
		fprintf(out, "shader %s on %s (a source the OS compiles, %u bytes)\n", name, st->engine,
			arr_len(msl));
	else
		fprintf(out, "shader %s on %s (%" PRId64 " lanes)\n", name, st->engine, lanes);
	fprintf(out, "  %-12s %7s %7s %7s %8s %8s\n", "stage", "bytes", "instrs", "checks", "uniform",
		"storage");
	char sname[48], fn[160];
	for (uint32_t s = 0; s < arr_len(stages); s++) {
		const struct cval *sv = arr_at(stages, s);
		text_of(get(sv, "name"), sname, sizeof sname);
		uint32_t reads = (uint32_t)get_int(sv, "reads"), writes = (uint32_t)get_int(sv, "writes");
		uint64_t uni = 0, sto = 0;
		for (uint32_t k = 0; k < arr_len(binds) && k < 32; k++) {
			const struct cval *b = arr_at(binds, k);
			const struct cval *t = arr_at(types, (uint32_t)get_int(b, "ty"));
			uint32_t kind = get(b, "kind")->tag;
			if (kind == 0 || kind == 4) {   /* uniform, push: the struct, once */
				if ((reads | writes) >> k & 1)
					uni += (uint64_t)get_int(t, "size");
			} else if (kind == 1) {   /* storage: an element read, written */
				uint64_t stride = (uint64_t)get_int(t, "stride");
				sto += stride * ((reads >> k & 1) + (writes >> k & 1));
			}
		}
		if (modules) {
			const struct cval *f = arr_at(mfirst, s), *n = arr_at(mlen, s);
			uint32_t at = f ? (uint32_t)f->u.i : 0, len = n ? (uint32_t)n->u.i : 0, ins = 0;
			for (uint32_t w = at + 5; w < at + len && w < arr_len(words);) {
				uint32_t cnt = (uint32_t)((uint64_t)arr_at(words, w)->u.i >> 16);
				w += cnt ? cnt : 1;
				ins++;
			}
			fprintf(out, "  %-12s %7u %7u %7s %8" PRIu64 " %8" PRIu64 " an invocation (a %s "
				"module)\n", sname, 4 * len, ins, "-", uni, sto, get(sv, "kind")->tag == 0
				? "compute" : get(sv, "kind")->tag == 1 ? "vertex" : "fragment");
			continue;
		}
		if (source) {
			/* a statement a line that ends in ';', a check each " < n_" guard */
			const struct cval *f = arr_at(sfirst, s), *n = arr_at(slen, s);
			uint32_t at = f ? (uint32_t)f->u.i : 0, len = n ? (uint32_t)n->u.i : 0, sts = 0, chk = 0;
			const char guard[] = " < n_";
			for (uint32_t i = at; i < at + len && i < arr_len(msl); i++) {
				int c = (int)arr_at(msl, i)->u.i;
				if (c == ';' && i + 1 < arr_len(msl) && arr_at(msl, i + 1)->u.i == '\n')
					sts++;
				uint32_t k = 0;
				while (k + 1 < sizeof guard && i + k < arr_len(msl) &&
				       arr_at(msl, i + k)->u.i == guard[k])
					k++;
				if (k + 1 == sizeof guard)
					chk++;
			}
			fprintf(out, "  %-12s %7u %7u %7u %8" PRIu64 " %8" PRIu64 " an invocation (its %s "
				"function's source: lines ending in ';', bound checks)\n", sname, len, sts, chk, uni, sto,
				get(sv, "kind")->tag == 0 ? "kernel" : get(sv, "kind")->tag == 1 ? "vertex" :
				"fragment");
			continue;
		}
		if (get(sv, "kind")->tag != 0) {
			fprintf(out, "  %-12s (a %s stage: a GPU engine's)\n", sname,
				get(sv, "kind")->tag == 1 ? "vertex" : "fragment");
			continue;
		}
		snprintf(fn, sizeof fn, "%s__run_%s", name, sname);
		uint32_t instrs, checks, bytes = size(ctx, fn, &instrs, &checks);
		if (!bytes)
			fprintf(out, "  %-12s %7s %7s %7s %8" PRIu64 " %8" PRIu64 " a lane (not in the image: "
				"never dispatched)\n", sname, "-", "-", "-", uni, sto);
		else
			fprintf(out, "  %-12s %7u %7u %7u %8" PRIu64 " %8" PRIu64 " a lane\n", sname, bytes,
				instrs, checks, uni, sto);
	}
	return 0;
}
