/* Registers and device manifests; the rules are docs/manifest.md.
 *
 * Two halves. The type checker's: reg_declare() turns a reg declaration
 * into a field table (bit positions, widths, access) and reg_check_fn()
 * checks every register read and write of a typed function body against
 * it. The manifest pass's: manifest_check() runs after the comptime
 * interpreter, reads the device module's evaluated constants and register
 * addresses into a struct manifest, checks them, and checks #[isr]
 * vectors and #[claim] pins over the whole program. */

#include "manifest.h"
#include "comptime.h"
#include "types_impl.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#define MAX_REG_FIELDS 64

/* ---- register declarations ---------------------------------------------- */

static const char *const access_names[] = {"rw", "ro", "wo", "w1c", "w1t"};

const char *reg_access_name(int access)
{
	return access >= 0 && access <= RA_W1T ? access_names[access] : "?";
}

/* The access kind an identifier names; reports and returns RA_RW if it
 * names none. */
static int access_kind(struct node *x)
{
	if (x && x->kind == N_IDENT)
		for (int k = 0; k <= RA_W1T; k++)
			if (!strcmp(x->name, access_names[k]))
				return k;
	if (x && x->kind == N_IDENT)
		error_at(x->sp, "unknown access kind '%s'; expected rw, ro, wo, w1c or w1t", x->name);
	return RA_RW;
}

static int reserved(const struct reg_field *f)
{
	return !strcmp(f->name, "_");
}

struct type *reg_declare(struct tc *c, struct decl *d)
{
	if (d->reg)
		return d->reg->ty;
	struct node *x = d->node;
	struct module *saved = c->mod;
	c->mod = d->mod;
	struct reg_info *ri = arena_alloc(&c->p->a, sizeof *ri);
	struct type *t = x->b ? ty_expr(c, x->b) : t_error;
	struct type *base = t->kind == TY_BITS ? t->a : t;
	ri->ty = t;
	ri->access = x->c ? (uint8_t)access_kind(x->c) : RA_RW;
	if (base->kind == TY_INT && !(base->flags & (INT_SIGNED | INT_ENDIAN | INT_VAR)))
		ri->size = (uint8_t)(base->bits / 8);
	else if (t->kind != TY_BITS && t->kind != TY_ERROR)  /* bits(): check_bits reports */
		error_at(x->b->sp, "a register's type is an unsigned integer or bits(uN) { ... }, "
			 "not %s", tys(t));

	if (t->kind == TY_BITS) {
		struct node *bn = t->node;
		uint32_t n = bn->n < MAX_REG_FIELDS ? bn->n : MAX_REG_FIELDS;
		ri->f = arena_alloc(&c->p->a, (n ? n : 1) * sizeof *ri->f);
		unsigned lsb = 0;
		for (uint32_t i = 0; i < n; i++) {
			int64_t w;
			if (const_int(c, bn->list[i]->a, &w, NULL) != 0 || w < 1 || lsb + w > 64)
				break;  /* check_bits reports it */
			ri->f[ri->n++] = (struct reg_field){bn->list[i]->name, (uint8_t)lsb,
							     (uint8_t)w, ri->access};
			lsb += (unsigned)w;
		}
	} else if (x->n) {
		error_at(x->list[0]->nsp, "register '%s' has no fields; give its access as "
			 "'access KIND'", d->name);
	}

	/* Per-field access: each named once, and only real fields. */
	for (uint32_t i = 0; i < x->n && t->kind == TY_BITS; i++) {
		struct node *e = x->list[i];
		int k = access_kind(e->a);
		struct reg_field *f = NULL;
		for (uint32_t j = 0; j < ri->n && !f; j++)
			if (ri->f[j].name == e->name && !reserved(&ri->f[j]))
				f = &ri->f[j];
		if (!f) {
			error_at(e->nsp, "register '%s' has no field '%s'", d->name, e->name);
			continue;
		}
		for (uint32_t j = 0; j < i; j++)
			if (x->list[j]->name == e->name) {
				error_at(e->nsp, "the access of '%s.%s' is given twice", d->name, e->name);
				note_at(x->list[j]->nsp, "first given here");
				break;
			}
		f->access = (uint8_t)k;
	}
	d->reg = ri;
	d->ty = t;
	c->mod = saved;
	return t;
}

/* ---- register access rules ----------------------------------------------- */

/* A register (PORTB) or one of its fields (PORTB.pb0) named in a body. */
struct regref {
	struct decl *d;
	const struct reg_field *f;  /* NULL: the whole register */
	int member;                 /* a member was named, f is NULL if it is no field */
	char text[160];             /* "PORTB" or "PORTB.pb0", for messages */
};

static struct node *unparen(struct node *x)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	return x;
}

static struct decl *reg_decl(struct node *x)
{
	x = unparen(x);
	if (x && (x->kind == N_IDENT || x->kind == N_MEMBER) && x->decl &&
	    x->decl->kind == DK_REG && x->decl->reg)
		return x->decl;
	return NULL;
}

static int reg_ref(struct node *x, struct regref *r)
{
	memset(r, 0, sizeof *r);
	x = unparen(x);
	if (!x)
		return 0;
	if ((r->d = reg_decl(x)) != NULL) {
		snprintf(r->text, sizeof r->text, "%s", r->d->name);
		return 1;
	}
	if (x->kind != N_MEMBER || x->decl || (r->d = reg_decl(x->a)) == NULL)
		return 0;
	r->member = 1;
	for (uint32_t i = 0; i < r->d->reg->n && !r->f; i++)
		if (r->d->reg->f[i].name == x->name)
			r->f = &r->d->reg->f[i];
	snprintf(r->text, sizeof r->text, "%s.%s", r->d->name, x->name);
	return 1;
}

/* Can the whole register be read / written? A register reads when one of
 * its fields does, and writes when one of them takes writes. */
static int reg_can(const struct reg_info *ri, int bad)
{
	if (!ri->n)
		return ri->access != bad;
	for (uint32_t i = 0; i < ri->n; i++)
		if (!reserved(&ri->f[i]) && ri->f[i].access != bad)
			return 1;
	return 0;
}

/* The access kind that makes writing back what was read unsafe (w1c or
 * w1t) for the field, or for any field of the whole register; RA_RW if
 * none. */
static int rmw_hazard(const struct regref *r)
{
	const struct reg_info *ri = r->d->reg;
	if (r->f)
		return r->f->access == RA_W1C || r->f->access == RA_W1T ? r->f->access : RA_RW;
	if (!ri->n)
		return ri->access == RA_W1C || ri->access == RA_W1T ? ri->access : RA_RW;
	for (uint32_t i = 0; i < ri->n; i++)
		if (!reserved(&ri->f[i]) && (ri->f[i].access == RA_W1C || ri->f[i].access == RA_W1T))
			return ri->f[i].access;
	return RA_RW;
}

static void reg_read(struct node *at, const struct regref *r)
{
	if (r->member && !r->f)
		return;  /* not a field: the type checker said so */
	if (r->f && reserved(r->f))
		error_at(at->sp, "'_' names reserved bits of '%s', not a field", r->d->name);
	else if (r->f && r->f->access == RA_WO)
		error_at(at->sp, "cannot read '%s': the field is write-only and reads as 0", r->text);
	else if (!r->f && !reg_can(r->d->reg, RA_WO))
		error_at(at->sp, "cannot read '%s': the register is write-only", r->text);
}

/* Checks a write of value to the register or field; plain is 0 for a
 * compound assignment, whose value is an operand, not what is stored. */
static void reg_write(struct tc *c, struct node *at, const struct regref *r, struct node *value,
		      int plain)
{
	const struct reg_info *ri = r->d->reg;
	int64_t v;
	if (r->member && !r->f)
		return;
	if (r->f && reserved(r->f)) {
		error_at(at->sp, "'_' names reserved bits of '%s', not a field", r->d->name);
	} else if (r->f) {
		uint32_t named = 0, wo = 0;
		for (uint32_t i = 0; i < ri->n; i++)
			if (!reserved(&ri->f[i])) {
				named++;
				wo += ri->f[i].access == RA_WO;
			}
		if (r->f->access == RA_RO)
			error_at(at->sp, "cannot write '%s': the field is read-only", r->text);
		else if (named > 1 && wo == named)
			error_at(at->sp, "cannot write '%s' alone: every field of '%s' is write-only, so "
				 "the others cannot be read back; assign the whole register", r->text,
				 r->d->name);
		else if (plain && const_int(c, value, &v, NULL) == 0 &&
			 (v < 0 || (r->f->width < 63 && v >> r->f->width)))
			error_at(value->sp, "%" PRId64 " does not fit in the %u-bit field '%s'", v,
				 r->f->width, r->text);
	} else if (!reg_can(ri, RA_RO)) {
		error_at(at->sp, "cannot write '%s': the register is read-only", r->text);
	} else if (plain && ri->n && const_int(c, value, &v, NULL) == 0) {
		uint64_t mask = 0;
		for (uint32_t i = 0; i < ri->n; i++)
			if (reserved(&ri->f[i]))
				mask |= (ri->f[i].width < 64 ? ((uint64_t)1 << ri->f[i].width) - 1 : ~0ull)
					<< ri->f[i].lsb;
		if ((uint64_t)v & mask)
			error_at(value->sp, "0x%" PRIX64 " sets reserved bits of '%s' (mask 0x%" PRIX64
				 "); write 0 there", (uint64_t)v, r->d->name, mask);
	}
}

/* A local that holds a value read from a register (§3.4): `let t = TIFR`,
 * or computed from such a local. Tracked flow-insensitively over the
 * function: once a local is assigned anything read from R, writing it back
 * to R counts as writing back what was read. */
#define REG_MAX_TAINTS 256

struct taint {
	struct decl *local;
	struct decl *reg;
	const struct reg_field *f;
	int member;
	span sp;              /* where the local got the value */
};

struct rwalk {
	struct tc *c;
	struct taint t[REG_MAX_TAINTS];
	uint32_t nt;
	int full;
	const struct taint *via;  /* set by reads_back: the local it went through */
};

/* Does reading s count as reading back r: any part of r when r is the
 * whole register, the field itself or the whole register when r is a
 * field? */
static int same_reg(const struct decl *sd, int smember, const struct reg_field *sf,
		    const struct regref *r)
{
	return sd == r->d && (!r->f || !smember || sf == r->f);
}

static struct decl *local_of(struct node *x)
{
	x = unparen(x);
	return x && x->kind == N_IDENT && x->decl &&
	       (x->decl->kind == DK_LOCAL || x->decl->kind == DK_PARAM) ? x->decl : NULL;
}

/* Does x read the register r names, directly or through a local? */
static int reads_back(struct rwalk *w, struct node *x, const struct regref *r, int depth)
{
	struct regref s;
	struct decl *l;
	if (!x || depth > 400)
		return 0;
	if (reg_ref(x, &s))
		return same_reg(s.d, s.member, s.f, r);
	if ((l = local_of(x)) != NULL) {
		for (uint32_t i = 0; i < w->nt; i++)
			if (w->t[i].local == l && same_reg(w->t[i].reg, w->t[i].member, w->t[i].f, r)) {
				w->via = &w->t[i];
				return 1;
			}
		return 0;
	}
	if (reads_back(w, x->a, r, depth + 1) || reads_back(w, x->b, r, depth + 1) ||
	    reads_back(w, x->c, r, depth + 1) || reads_back(w, x->d, r, depth + 1))
		return 1;
	for (uint32_t i = 0; i < x->n; i++)
		if (reads_back(w, x->list[i], r, depth + 1))
			return 1;
	return 0;
}

static int add_taint(struct rwalk *w, struct decl *local, struct decl *reg,
		     const struct reg_field *f, int member, span sp)
{
	for (uint32_t i = 0; i < w->nt; i++)
		if (w->t[i].local == local && w->t[i].reg == reg && w->t[i].f == f &&
		    w->t[i].member == member)
			return 0;
	if (w->nt == REG_MAX_TAINTS) {
		if (!w->full)
			error_at(sp, "too many locals holding register values in one function "
				 "(limit %d)", REG_MAX_TAINTS);
		w->full = 1;
		return 0;
	}
	w->t[w->nt++] = (struct taint){local, reg, f, member, sp};
	return 1;
}

/* Gives every local bound in pattern the registers value reads. */
static int taint_from(struct rwalk *w, struct node *pattern, struct node *value, span sp,
		      int depth);

static int taint_value(struct rwalk *w, struct decl *local, struct node *x, span sp, int depth)
{
	struct regref s;
	struct decl *l;
	int ch = 0;
	if (!x || depth > 400)
		return 0;
	if (reg_ref(x, &s))
		return add_taint(w, local, s.d, s.f, s.member, sp);
	if ((l = local_of(x)) != NULL) {
		uint32_t n = w->nt;
		for (uint32_t i = 0; i < n; i++)
			if (w->t[i].local == l)
				ch |= add_taint(w, local, w->t[i].reg, w->t[i].f, w->t[i].member, sp);
		return ch;
	}
	ch |= taint_value(w, local, x->a, sp, depth + 1);
	ch |= taint_value(w, local, x->b, sp, depth + 1);
	ch |= taint_value(w, local, x->c, sp, depth + 1);
	ch |= taint_value(w, local, x->d, sp, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		ch |= taint_value(w, local, x->list[i], sp, depth + 1);
	return ch;
}

static int taint_from(struct rwalk *w, struct node *pattern, struct node *value, span sp,
		      int depth)
{
	int ch = 0;
	if (!pattern || depth > 400)
		return 0;
	if (pattern->kind == N_IDENT && pattern->decl &&
	    (pattern->decl->kind == DK_LOCAL || pattern->decl->kind == DK_PARAM))
		return taint_value(w, pattern->decl, value, sp, 0);
	ch |= taint_from(w, pattern->a, value, sp, depth + 1);
	ch |= taint_from(w, pattern->b, value, sp, depth + 1);
	for (uint32_t i = 0; i < pattern->n; i++)
		ch |= taint_from(w, pattern->list[i], value, sp, depth + 1);
	return ch;
}

/* One pass over a body: bindings and assignments to locals. */
static int taint_pass(struct rwalk *w, struct node *x, int depth)
{
	int ch = 0;
	if (!x || depth > 400)
		return 0;
	if (x->kind == N_BINDING && x->c)
		ch |= taint_from(w, x->a, x->c, x->sp, 0);
	else if (x->kind == N_ASSIGN && local_of(x->a))
		ch |= taint_from(w, unparen(x->a), x->b, x->sp, 0);
	ch |= taint_pass(w, x->a, depth + 1);
	ch |= taint_pass(w, x->b, depth + 1);
	ch |= taint_pass(w, x->c, depth + 1);
	ch |= taint_pass(w, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		ch |= taint_pass(w, x->list[i], depth + 1);
	return ch;
}

static void rmw_error(struct node *at, const struct regref *r, int hazard)
{
	int clear = hazard == RA_W1C;
	if (r->f) {
		error_at(at->sp, "cannot read-modify-write '%s': it is write-one-to-%s, so writing "
			 "back the value read %s it whenever it is set; write '%s = 1' to %s it",
			 r->text, clear ? "clear" : "toggle", clear ? "clears" : "toggles", r->text,
			 clear ? "clear" : "toggle");
		return;
	}
	const struct reg_info *ri = r->d->reg;
	char list[256] = "";
	size_t len = 0;
	uint32_t k = 0, total = 0;
	for (uint32_t i = 0; i < ri->n; i++)
		total += !reserved(&ri->f[i]) && ri->f[i].access == hazard;
	for (uint32_t i = 0; i < ri->n && len < sizeof list; i++) {
		if (reserved(&ri->f[i]) || ri->f[i].access != hazard)
			continue;
		k++;
		len += (size_t)snprintf(list + len, sizeof list - len, "%s%s",
					k == 1 ? "" : k == total ? " and " : ", ", ri->f[i].name);
	}
	if (ri->n)
		error_at(at->sp, "cannot read-modify-write '%s': writing back the value read %s "
			 "every bit of it that is set (%s %s write-one-to-%s); assign only the fields "
			 "to change", r->text, clear ? "clears" : "toggles", list,
			 total == 1 ? "is" : "are", clear ? "clear" : "toggle");
	else
		error_at(at->sp, "cannot read-modify-write '%s': it is write-one-to-%s, so writing "
			 "back the value read %s every bit of it that is set", r->text,
			 clear ? "clear" : "toggle", clear ? "clears" : "toggles");
}

static void reg_visit(struct rwalk *w, struct node *x, int depth);

static void reg_assign(struct rwalk *w, struct node *x, int depth)
{
	struct regref t;
	int compound = x->op != TOK_EQ;
	if (!reg_ref(x->a, &t)) {
		reg_visit(w, x->a, depth + 1);
		reg_visit(w, x->b, depth + 1);
		return;
	}
	int before = diag_error_count();
	if (compound)
		reg_read(x->a, &t);  /* x op= v reads x first */
	if (diag_error_count() == before)
		reg_write(w->c, x->a, &t, x->b, !compound);
	int hazard = rmw_hazard(&t);
	w->via = NULL;
	if (diag_error_count() == before && hazard != RA_RW && !(t.member && !t.f) &&
	    (compound || reads_back(w, x->b, &t, 0))) {
		rmw_error(x, &t, hazard);
		if (!compound && w->via)
			note_at(w->via->sp, "'%s' holds a value read from '%s' here",
				w->via->local->name, w->via->reg->name);
	}
	reg_visit(w, x->b, depth + 1);
}

static void reg_visit(struct rwalk *w, struct node *x, int depth)
{
	struct regref r;
	if (!x || depth > 400)
		return;
	if (reg_ref(x, &r)) {
		reg_read(x, &r);
		return;
	}
	if (x->kind == N_ASSIGN) {
		reg_assign(w, x, depth);
		return;
	}
	if (x->kind == N_UNARY && x->op == TOK_AMP && reg_ref(x->a, &r)) {
		error_at(x->sp, "cannot borrow '%s': registers are read and written directly, never "
			 "through a reference", r.text);
		return;
	}
	reg_visit(w, x->a, depth + 1);
	reg_visit(w, x->b, depth + 1);
	reg_visit(w, x->c, depth + 1);
	reg_visit(w, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		reg_visit(w, x->list[i], depth + 1);
}

void reg_check_fn(struct tc *c, struct node *fn)
{
	struct rwalk w;
	memset(&w, 0, sizeof w);
	w.c = c;
	/* Taints only grow and are bounded, so this ends. */
	while (taint_pass(&w, fn->c, 0) && !w.full)
		;
	reg_visit(&w, fn->c, 0);
}

/* ---- reading evaluated constants ------------------------------------------ */

/* The hal.device type named name, or NULL if t is not it. */
static int schema(const struct type *t, const char *name)
{
	return t && t->kind == TY_STRUCT && t->decl && !strcmp(t->decl->name, name) &&
	       t->decl->mod && !strcmp(t->decl->mod->name, "hal.device");
}

/* Field `name` of the struct value v of type t; *ft gets its type. */
static const struct cval *sfield(const struct cval *v, struct type *t, const char *name,
				 struct type **ft)
{
	struct node *s = t && t->kind == TY_STRUCT ? struct_node(t) : NULL;
	if (!v || v->kind != CV_STRUCT || !s)
		return NULL;
	for (uint32_t i = 0, k = 0; i < s->n; i++) {
		if (s->list[i]->kind != N_FIELD)
			continue;
		if (!strcmp(s->list[i]->name, name) && k < v->u.agg.n) {
			if (ft)
				*ft = field_type(t, s->list[i]);
			return &v->u.agg.e[k];
		}
		k++;
	}
	return NULL;
}

static uint64_t ival(const struct cval *v)
{
	return v && (v->kind == CV_INT || v->kind == CV_QTY || v->kind == CV_BOOL)
		? (uint64_t)v->u.i : 0;
}

static uint64_t ifield(const struct cval *v, struct type *t, const char *name)
{
	return ival(sfield(v, t, name, NULL));
}

/* A Str value (bytes) as an interned name. */
static const char *text(struct program *p, const struct cval *v)
{
	char buf[128];
	uint32_t n = 0;
	if (!v || v->kind != CV_ARRAY)
		return intern_cstr(&p->names, "?");
	for (; n < v->u.agg.n && n < sizeof buf - 1; n++)
		buf[n] = (char)(v->u.agg.e[n].u.i & 0xff);
	return intern(&p->names, buf, n);
}

static struct mf_mem mem_of(const struct cval *v, struct type *t)
{
	return (struct mf_mem){(uint32_t)ifield(v, t, "start"), (uint32_t)ifield(v, t, "size"),
			       (uint32_t)ifield(v, t, "page")};
}

static struct decl *item(struct module *m, struct program *p, const char *name)
{
	struct decl *d = symtab_get(&m->items, intern_cstr(&p->names, name));
	return d && d->kind == DK_CONST && d->val ? d : NULL;
}

/* ---- the device table ------------------------------------------------------ */

static int pin_index(const struct manifest *m, uint8_t port, uint8_t bit)
{
	for (uint32_t i = 0; i < m->npins; i++)
		if (m->pins[i].port == port && m->pins[i].bit == bit)
			return (int)i;
	return -1;
}

/* The device module, whose registers sort first among equal addresses, so
 * an overlap is reported at the program's declaration, not the device's. */
static const struct module *cmp_device;

static int cmp_reg(const void *a, const void *b)
{
	const struct mf_reg *x = a, *y = b;
	if (x->addr != y->addr)
		return x->addr < y->addr ? -1 : 1;
	if ((x->decl->mod == cmp_device) != (y->decl->mod == cmp_device))
		return x->decl->mod == cmp_device ? -1 : 1;
	if (x->decl->sp.file != y->decl->sp.file)  /* then in declaration order */
		return x->decl->sp.file < y->decl->sp.file ? -1 : 1;
	return x->decl->sp.start < y->decl->sp.start ? -1 : x->decl->sp.start > y->decl->sp.start;
}

/* The pins of the device: its constants of type Pin, in source order. */
static void read_pins(struct program *p, struct manifest *m)
{
	uint32_t cap = 0;
	for (uint32_t f = 0; f < m->mod->nfiles; f++) {
		struct node *root = m->mod->files[f].root;
		for (uint32_t i = 0; i < root->n; i++) {
			struct node *x = root->list[i];
			struct decl *d = x->kind == N_BINDING ? x->decl : NULL;
			if (!d || d->kind != DK_CONST || !d->val || !schema(d->ty, "Pin"))
				continue;
			if (m->npins == cap) {
				cap = cap ? cap * 2 : 16;
				struct mf_pin *np = arena_alloc(&p->a, cap * sizeof *np);
				if (m->npins)
					memcpy(np, m->pins, m->npins * sizeof *np);
				m->pins = np;
			}
			struct mf_pin pin = {d->name, d, (uint8_t)ifield(d->val, d->ty, "port"),
					     (uint8_t)ifield(d->val, d->ty, "bit")};
			int other = pin_index(m, pin.port, pin.bit);
			if (other >= 0) {
				error_at(d->sp, "pins '%s' and '%s' are both port %c bit %u", d->name,
					 m->pins[other].name, pin.port, pin.bit);
				note_at(m->pins[other].decl->sp, "'%s' is declared here",
					m->pins[other].name);
				continue;
			}
			m->pins[m->npins++] = pin;
		}
	}
}

static void read_vectors(struct program *p, struct manifest *m, struct decl *dev)
{
	struct decl *d = item(m->mod, p, "VECTORS");
	if (!d || !d->ty || d->ty->kind != TY_ARRAY || d->val->kind != CV_ARRAY) {
		error_at(dev->sp, "device manifest '%s' declares no VECTORS: [Str; N], the "
			 "interrupt vectors by number", m->name);
		return;
	}
	m->nvectors = d->val->u.agg.n;
	m->vectors = arena_alloc(&p->a, (m->nvectors ? m->nvectors : 1) * sizeof *m->vectors);
	for (uint32_t i = 0; i < m->nvectors; i++) {
		m->vectors[i] = text(p, &d->val->u.agg.e[i]);
		for (uint32_t j = 0; j < i; j++)
			if (m->vectors[j] == m->vectors[i]) {
				error_at(d->sp, "VECTORS lists '%s' twice (vectors %u and %u)",
					 m->vectors[i], j, i);
				break;
			}
	}
}

static void read_irqs(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "INTERRUPTS");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "ExtInt") ||
	    d->val->kind != CV_ARRAY) {
		error_at(d->sp, "INTERRUPTS is the device's pin interrupts, [ExtInt; N]");
		return;
	}
	struct type *et = d->ty->a, *st = NULL, *pt = NULL;
	m->nirqs = d->val->u.agg.n;
	m->irqs = arena_alloc(&p->a, (m->nirqs ? m->nirqs : 1) * sizeof *m->irqs);
	for (uint32_t i = 0; i < m->nirqs; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		struct mf_irq *q = &m->irqs[i];
		q->vector = text(p, sfield(e, et, "vector", NULL));
		const struct cval *s = sfield(e, et, "sense", &st);
		q->sense = (uint8_t)((ifield(s, st, "low") ? SENSE_LOW : 0) |
				     (ifield(s, st, "change") ? SENSE_CHANGE : 0) |
				     (ifield(s, st, "falling") ? SENSE_FALLING : 0) |
				     (ifield(s, st, "rising") ? SENSE_RISING : 0));
		const struct cval *pins = sfield(e, et, "pins", &pt);
		uint32_t np = pins && pins->kind == CV_ARRAY ? pins->u.agg.n : 0;
		q->pins = arena_alloc(&p->a, (np ? np : 1) * sizeof *q->pins);
		struct type *pin_t = pt && pt->kind == TY_ARRAY ? pt->a : NULL;
		for (uint32_t k = 0; k < np; k++) {
			const struct cval *pv = &pins->u.agg.e[k];
			uint8_t port = (uint8_t)ifield(pv, pin_t, "port");
			uint8_t bit = (uint8_t)ifield(pv, pin_t, "bit");
			int pi = pin_index(m, port, bit);
			if (pi < 0)
				error_at(d->sp, "interrupt '%s' lists port %c bit %u, which is not a pin "
					 "of %s", q->vector, port, bit, m->name);
			else
				q->pins[q->npins++] = (uint16_t)pi;
		}
		if (manifest_vector(m, q->vector) < 0)
			error_at(d->sp, "INTERRUPTS names '%s', which is not in VECTORS", q->vector);
		if (!q->sense)
			error_at(d->sp, "interrupt '%s' detects nothing: its sense has no true field",
				 q->vector);
		for (uint32_t j = 0; j < i; j++)
			if (m->irqs[j].vector == q->vector)
				error_at(d->sp, "INTERRUPTS lists '%s' twice", q->vector);
	}
}

/* The variants of the manifest's enum Mode, or NULL (*n = 0). */
static struct node *mode_enum(struct program *p, struct module *mod)
{
	struct decl *d = symtab_get(&mod->items, intern_cstr(&p->names, "Mode"));
	return d && d->kind == DK_ENUM && d->node ? d->node : NULL;
}

/* SLEEP (docs/manifest.md §10): per sleep mode, the sources that wake
 * the part from it. Each wake source is a Wake; every constant of type
 * Wake must be named after its vector. */
static void read_sleeps(struct program *p, struct manifest *m)
{
	for (uint32_t f = 0; f < m->mod->nfiles; f++)
	for (uint32_t i = 0; m->mod->files[f].root && i < m->mod->files[f].root->n; i++) {
		struct decl *w = m->mod->files[f].root->list[i]->decl;
		if (!w || w->kind != DK_CONST || !w->val || !schema(w->ty, "Wake"))
			continue;
		uint64_t v = ifield(w->val, w->ty, "vector");
		if (v == 0 || v >= m->nvectors || strcmp(m->vectors[v], w->name) != 0)
			error_at(w->sp, "wake source %s names vector %" PRIu64 ", which is %s; a Wake "
				 "is named after its vector", w->name, v,
				 v < m->nvectors ? m->vectors[v] : "not in VECTORS");
	}
	struct decl *d = item(m->mod, p, "SLEEP");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Sleep") ||
	    d->val->kind != CV_ARRAY) {
		error_at(d->sp, "SLEEP is the device's sleep modes and what wakes the part from "
			 "each, [Sleep; N]");
		return;
	}
	struct node *modes = mode_enum(p, m->mod);
	struct type *et = d->ty->a, *wt = NULL;
	m->nsleeps = d->val->u.agg.n;
	m->sleeps = arena_alloc(&p->a, (m->nsleeps ? m->nsleeps : 1) * sizeof *m->sleeps);
	for (uint32_t i = 0; i < m->nsleeps; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		struct mf_sleep *q = &m->sleeps[i];
		q->mode = text(p, sfield(e, et, "mode", NULL));
		q->wake = 0;
		const struct cval *ws = sfield(e, et, "wake_on", &wt);
		struct type *w_t = wt && wt->kind == TY_ARRAY ? wt->a : NULL;
		for (uint32_t k = 0; ws && ws->kind == CV_ARRAY && k < ws->u.agg.n; k++) {
			uint64_t v = ifield(&ws->u.agg.e[k], w_t, "vector");
			if (v == 0 || v >= m->nvectors || v >= 64)
				error_at(d->sp, "SLEEP: mode %s wakes on vector %" PRIu64 ", which is no "
					 "interrupt of %s", q->mode, v, m->name);
			else
				q->wake |= (uint64_t)1 << v;
		}
		int known = 0;
		for (uint32_t k = 0; modes && k < modes->n; k++)
			known |= modes->list[k]->name == q->mode;
		if (!known)
			error_at(d->sp, "SLEEP lists mode '%s', which is not a variant of Mode", q->mode);
		for (uint32_t j = 0; j < i; j++)
			if (m->sleeps[j].mode == q->mode)
				error_at(d->sp, "SLEEP lists mode '%s' twice", q->mode);
	}
	for (uint32_t k = 0; modes && k < modes->n; k++) {
		int listed = 0;
		for (uint32_t i = 0; i < m->nsleeps; i++)
			listed |= m->sleeps[i].mode == modes->list[k]->name;
		if (!listed)
			error_at(d->sp, "SLEEP does not say what wakes the part from Mode.%s",
				 modes->list[k]->name);
	}
}

/* ENABLES (docs/manifest.md §12): for each vector but the reset, the
 * field of one of the device's own registers that turns its interrupt
 * on. Read after the registers, which it names. */
static void read_enables(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "ENABLES");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Enable") ||
	    d->val->kind != CV_ARRAY) {
		error_at(d->sp, "ENABLES is the field that enables each interrupt, [Enable; N]");
		return;
	}
	int before = diag_error_count();
	struct type *et = d->ty->a;
	uint32_t n = d->val->u.agg.n;
	m->enables = arena_alloc(&p->a, (n ? n : 1) * sizeof *m->enables);
	uint8_t *named = arena_alloc(&p->a, m->nvectors + 1);
	for (uint32_t i = 0; i < n; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		const char *vec = text(p, sfield(e, et, "vector", NULL));
		const char *rn = text(p, sfield(e, et, "reg", NULL));
		const char *fn = text(p, sfield(e, et, "field", NULL));
		int v = manifest_vector(m, vec);
		if (v <= 0) {
			error_at(d->sp, v == 0 ? "ENABLES names the reset vector, which nothing enables"
				 : "ENABLES names '%s', which is not in VECTORS", vec);
			continue;
		}
		named[v] = 1;
		const struct mf_reg *r = manifest_reg(m, rn);
		if (!r || !r->decl || r->decl->mod != m->mod || !r->decl->reg) {
			error_at(d->sp, "ENABLES: '%s' is no register of %s (for vector %s)", rn, m->name,
				 vec);
			continue;
		}
		const struct reg_info *ri = r->decl->reg;
		int k = -1;
		for (uint32_t j = 0; j < ri->n && k < 0; j++)
			if (!strcmp(ri->f[j].name, fn) && strcmp(fn, "_"))
				k = (int)j;
		if (k < 0) {
			error_at(d->sp, "ENABLES: register %s has no field '%s' (for vector %s)", rn, fn,
				 vec);
			continue;
		}
		struct mf_enable *q = &m->enables[m->nenables++];
		q->vector = (uint32_t)v;
		q->reg = r->name;
		q->field = ri->f[k].name;
		q->addr = r->addr;
		q->mask = (uint16_t)(((1u << ri->f[k].width) - 1) << ri->f[k].lsb);
	}
	for (uint32_t v = 1; v < m->nvectors; v++)
		if (!named[v])
			error_at(d->sp, "ENABLES does not say which field enables vector %u, %s", v,
				 m->vectors[v]);
	m->enables_complete = diag_error_count() == before;
}

/* Every register the program declares, in any module: the device's own
 * and any a driver or the program adds (§5). All must lie in the device's
 * I/O memory and none may overlap another. */
static void read_regs(struct program *p, struct manifest *m)
{
	uint32_t n = 0;
	for (uint32_t k = 0; k < p->nmods; k++)
		for (uint32_t f = 0; f < p->mods[k]->nfiles; f++) {
			struct node *root = p->mods[k]->files[f].root;
			for (uint32_t i = 0; i < root->n; i++)
				n += root->list[i]->kind == N_REG;
		}
	m->regs = arena_alloc(&p->a, (n ? n : 1) * sizeof *m->regs);
	for (uint32_t k = 0; k < p->nmods; k++)
	for (uint32_t f = 0; f < p->mods[k]->nfiles; f++) {
		struct node *root = p->mods[k]->files[f].root;
		for (uint32_t i = 0; i < root->n; i++) {
			struct node *x = root->list[i];
			struct decl *d = x->kind == N_REG ? x->decl : NULL;
			if (!d || !d->reg || !d->val)
				continue;
			uint64_t addr = ival(d->val);
			uint8_t size = d->reg->size ? d->reg->size : 1;
			if (addr < m->io_base || addr + size > m->sram.start) {
				error_at(x->a->sp, "register '%s' at 0x%04" PRIX64 " is outside the I/O "
					 "memory of %s, 0x%04X..0x%04X", d->name, addr, m->name,
					 m->io_base, m->sram.start ? m->sram.start - 1 : 0);
				continue;
			}
			struct mf_reg *r = &m->regs[m->nregs++];
			r->name = d->name;
			r->decl = d;
			r->addr = (uint16_t)addr;
			r->size = size;
			r->inout = addr + size <= m->io_end;
			r->bit = size == 1 && addr + 1 <= m->io_bit_end;
		}
	}
	cmp_device = m->mod;
	qsort(m->regs, m->nregs, sizeof *m->regs, cmp_reg);
	for (uint32_t i = 1; i < m->nregs; i++) {
		struct mf_reg *a = &m->regs[i - 1], *b = &m->regs[i];
		if (a->addr + a->size > b->addr) {
			error_at(b->decl->sp, "register '%s' at 0x%04X overlaps '%s' at 0x%04X", b->name,
				 b->addr, a->name, a->addr);
			note_at(a->decl->sp, "'%s' is declared here", a->name);
		}
	}
}

static struct manifest *read_device(struct program *p, struct module *mod, struct decl *dev)
{
	struct manifest *m = arena_alloc(&p->a, sizeof *m);
	struct type *t = dev->ty, *ft = NULL;
	const struct cval *v = dev->val;
	m->mod = mod;
	m->name = text(p, sfield(v, t, "name", NULL));
	const struct cval *arch = sfield(v, t, "arch", &ft);
	struct node *en = ft ? struct_node(ft) : NULL;
	m->arch = arch && arch->kind == CV_ENUM && en && arch->tag < en->n ? en->list[arch->tag]->name
		: "?";
	m->clock_hz = ifield(v, t, "clock");
	m->osc_hz = ifield(v, t, "osc");
	const struct cval *sig = sfield(v, t, "signature", NULL);
	for (uint32_t i = 0; i < 3 && sig && sig->kind == CV_ARRAY && i < sig->u.agg.n; i++)
		m->signature[i] = (uint8_t)ival(&sig->u.agg.e[i]);
	const struct cval *mv;
	if ((mv = sfield(v, t, "flash", &ft)) != NULL)
		m->flash = mem_of(mv, ft);
	if ((mv = sfield(v, t, "sram", &ft)) != NULL)
		m->sram = mem_of(mv, ft);
	if ((mv = sfield(v, t, "eeprom", &ft)) != NULL)
		m->eeprom = mem_of(mv, ft);
	if ((mv = sfield(v, t, "io", &ft)) != NULL) {
		m->io_base = (uint16_t)ifield(mv, ft, "base");
		m->io_bit_end = (uint16_t)ifield(mv, ft, "bit_end");
		m->io_end = (uint16_t)ifield(mv, ft, "end");
	}
	m->reserved = (uint16_t)ifield(v, t, "reserved");

	if (!(m->io_base <= m->io_bit_end && m->io_bit_end <= m->io_end &&
	      m->io_end <= m->sram.start))
		error_at(dev->sp, "the I/O ranges of %s must nest: base 0x%04X <= bit_end 0x%04X <= "
			 "end 0x%04X <= the start of SRAM 0x%04X", m->name, m->io_base, m->io_bit_end,
			 m->io_end, m->sram.start);
	if (m->reserved >= m->sram.size)
		error_at(dev->sp, "%s reserves %u bytes of its %u bytes of SRAM", m->name,
			 m->reserved, m->sram.size);
	read_vectors(p, m, dev);
	read_pins(p, m);
	read_irqs(p, m);
	read_sleeps(p, m);
	read_regs(p, m);
	read_enables(p, m);
	return m;
}

/* The module whose DEVICE is a hal.device.Device, or NULL. */
static struct decl *device_decl(struct program *p, struct module *m)
{
	struct decl *d = item(m, p, "DEVICE");
	return d && schema(d->ty, "Device") ? d : NULL;
}

/* Picks the device module: the target's when --target names one, else
 * the only module that declares a DEVICE. Returns its DEVICE, or NULL. */
static struct decl *find_device(struct program *p, const char *target, struct module **out)
{
	struct decl *dev = NULL;
	struct module *dm = NULL;
	if (target) {
		char name[256];
		snprintf(name, sizeof name, "hal.devices.%s", target);
		for (uint32_t i = 0; i < p->nmods && !dm; i++)
			if (!strcmp(p->mods[i]->name, name))
				dm = p->mods[i];
		if (!dm)
			return NULL;  /* the driver reported it */
		if (!(dev = device_decl(p, dm))) {
			error_plain("module %s declares no DEVICE of type hal.device.Device, so it is "
				    "not a device manifest", name);
			return NULL;
		}
	}
	for (uint32_t i = 0; i < p->nmods; i++) {
		struct decl *d = p->mods[i] == dm ? NULL : device_decl(p, p->mods[i]);
		if (!d)
			continue;
		if (dev) {
			error_at(d->sp, "this program loads two device manifests, %s and %s; a program "
				 "targets one device", dm->name, p->mods[i]->name);
			note_at(dev->sp, "%s is loaded here", dm->name);
			continue;
		}
		dev = d;
		dm = p->mods[i];
	}
	*out = dm;
	return dev;
}

/* ---- #[isr] vectors -------------------------------------------------------- */

static struct node *attr(struct node *fn, int kind)
{
	for (uint32_t i = 0; fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == kind + 1)
			return fn->attrs->list[i];
	return NULL;
}

static void check_isrs(struct program *p, struct manifest *m)
{
	struct node **handler = arena_alloc(&p->a, (m->nvectors ? m->nvectors : 1) * sizeof *handler);
	/* Two handlers of one vector in one module are refused here; a
	 * library's handler is bound only when the program uses the library,
	 * so a clash across modules is pass_reach's (docs/passes.md §2). */
	for (uint32_t i = 0; i < p->nmods; i++) {
		memset(handler, 0, (m->nvectors ? m->nvectors : 1) * sizeof *handler);
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++) {
			struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *fn = root->list[k], *a;
				if (fn->kind != N_FN || !(a = attr(fn, ATTR_ISR)))
					continue;
				struct node *v = a->n ? unparen(a->list[0]) : NULL;
				if (!v || v->kind != N_IDENT) {
					error_at(v ? v->sp : a->sp, "#[isr] names the vector it handles, as "
						 "in #[isr(%s)]", m->nvectors > 1 ? m->vectors[1] : "INT0");
					continue;
				}
				int n = manifest_vector(m, v->name);
				if (n < 0) {
					error_at(v->sp, "'%s' is not an interrupt vector of %s; VECTORS in "
						 "%s lists them", v->name, m->name, m->mod->name);
				} else if (n == 0) {
					error_at(v->sp, "vector '%s' starts the program; it cannot have an "
						 "#[isr] handler", v->name);
				} else if (handler[n]) {
					error_at(v->sp, "vector '%s' already has a handler, '%s'", v->name,
						 handler[n]->name);
					note_at(handler[n]->nsp, "'%s' handles %s", handler[n]->name, v->name);
				} else {
					handler[n] = fn;
				}
			}
		}
	}
}

/* ---- #[claim] pins ---------------------------------------------------------- */

struct claim {
	uint8_t port, bit;
	span sp;
	const char *owner;  /* the binding it initialises, or NULL */
};

struct claims {
	struct program *p;
	struct manifest *m;
	struct claim *v;
	uint32_t n, cap;
};

/* The parameter #[claim(name)] names, or -1. Reports a malformed
 * attribute once, when report is set. */
static int claim_param(struct node *fn, int report)
{
	struct node *a = attr(fn, ATTR_CLAIM);
	if (!a)
		return -1;
	struct node *v = a->n == 1 ? unparen(a->list[0]) : NULL;
	if (!v || v->kind != N_IDENT) {
		if (report)
			error_at(a->sp, "#[claim] names the parameter that takes the pin, as in "
				 "#[claim(pin)]");
		return -1;
	}
	for (uint32_t i = 0; i < fn->n; i++) {
		struct node *prm = fn->list[i];
		if (prm->name != v->name)
			continue;
		if (!schema(prm->ty, "Pin")) {
			if (report && prm->ty && prm->ty->kind != TY_ERROR)
				error_at(v->sp, "#[claim(%s)] needs a parameter of type hal.device.Pin, "
					 "but '%s' is %s", v->name, v->name, tys(prm->ty));
			return -1;
		}
		return (int)i;
	}
	if (report)
		error_at(v->sp, "'%s' has no parameter '%s' to claim", fn->name, v->name);
	return -1;
}

static struct node *call_arg(struct node *call, struct node *fn, uint32_t k)
{
	const char *pname = fn->list[k]->name;
	uint32_t pos = 0;
	for (uint32_t i = 0; i < call->n; i++) {
		struct node *a = call->list[i];
		if (a->kind == N_NAMED_ARG) {
			if (a->name == pname)
				return a->a;
		} else if (pos++ == k) {
			return a;
		}
	}
	return NULL;
}

static void pin_name(const struct claims *cl, uint8_t port, uint8_t bit, char *buf, size_t n)
{
	int i = cl->m ? pin_index(cl->m, port, bit) : -1;
	if (i >= 0)
		snprintf(buf, n, "%s", cl->m->pins[i].name);
	else
		snprintf(buf, n, "P%c%u", port, bit);
}

static void claim_call(struct claims *cl, struct node *x, struct node *in_fn, const char *owner)
{
	struct node *callee = unparen(x->a);
	struct decl *fd = callee && (callee->kind == N_IDENT || callee->kind == N_MEMBER)
		? callee->decl : NULL;
	int k = fd && fd->kind == DK_FN && fd->node ? claim_param(fd->node, 0) : -1;
	if (k < 0)
		return;
	struct node *arg = unparen(call_arg(x, fd->node, (uint32_t)k));
	if (!arg)
		return;  /* the type checker reported the arity */
	struct decl *d = arg->kind == N_IDENT || arg->kind == N_MEMBER ? arg->decl : NULL;
	if (d && d->kind == DK_PARAM && claim_param(in_fn, 0) >= 0 &&
	    in_fn->list[claim_param(in_fn, 0)]->decl == d)
		return;  /* passed on from a #[claim] parameter: claimed by our caller */
	if (!d || d->kind != DK_CONST || !d->val || !schema(d->ty, "Pin")) {
		error_at(arg->sp, "the pin given to '%s' must be a constant, so the compiler can "
			 "check that it is claimed once", fd->name);
		return;
	}
	uint8_t port = (uint8_t)ifield(d->val, d->ty, "port");
	uint8_t bit = (uint8_t)ifield(d->val, d->ty, "bit");
	for (uint32_t i = 0; i < cl->n; i++)
		if (cl->v[i].port == port && cl->v[i].bit == bit) {
			char name[32];
			pin_name(cl, port, bit, name, sizeof name);
			/* doc.pdf: "error: PB0 already claimed by `led`" */
			if (cl->v[i].owner)
				error_at(arg->sp, "%s already claimed by `%s`", name, cl->v[i].owner);
			else
				error_at(arg->sp, "%s already claimed", name);
			note_at(cl->v[i].sp, "%s is first claimed here", name);
			return;
		}
	if (cl->n == cl->cap) {  /* grown in the program's arena by doubling */
		uint32_t cap = cl->cap ? cl->cap * 2 : 16;
		struct claim *v = arena_alloc(&cl->p->a, cap * sizeof *v);
		if (cl->n)
			memcpy(v, cl->v, cl->n * sizeof *v);
		cl->v = v;
		cl->cap = cap;
	}
	cl->v[cl->n++] = (struct claim){port, bit, arg->sp, owner};
}

/* owner: the name a `let`/`var` binds when x is (inside) its initialiser. */
static void claim_walk(struct claims *cl, struct node *x, struct node *in_fn, const char *owner,
		       int depth)
{
	if (!x || depth > 400)
		return;
	if (x->kind == N_BINDING) {
		struct node *pat = unparen(x->a);
		owner = pat && pat->kind == N_IDENT ? pat->name : NULL;
	}
	if (x->kind == N_CALL)
		claim_call(cl, x, in_fn, owner);
	claim_walk(cl, x->a, in_fn, owner, depth + 1);
	claim_walk(cl, x->b, in_fn, owner, depth + 1);
	claim_walk(cl, x->c, in_fn, owner, depth + 1);
	claim_walk(cl, x->d, in_fn, owner, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		claim_walk(cl, x->list[i], in_fn, owner, depth + 1);
}

/* ---- #[sense] edges (docs/manifest.md §9) ------------------------------------ */

/* The source text of sp, as written. */
static const char *src_text(span sp, char *buf, size_t n)
{
	const struct source_file *sf = diag_file(sp.file);
	uint32_t end = sp.end > sf->len ? sf->len : sp.end;
	size_t k = 0;
	for (uint32_t i = sp.start; i < end && k + 1 < n; i++)
		buf[k++] = sf->text[i];
	buf[k] = '\0';
	return buf;
}

/* The variant of hal.device.Edge that arg names (a constant such as
 * `falling`, or `Edge.Falling`), or -1 when it is no constant. */
static int edge_of(struct node *arg)
{
	arg = unparen(arg);
	if (!arg)
		return -1;
	if ((arg->kind == N_IDENT || arg->kind == N_MEMBER) && arg->decl &&
	    arg->decl->kind == DK_CONST && arg->decl->val && arg->decl->val->kind == CV_ENUM)
		return (int)arg->decl->val->tag;
	if (arg->kind == N_MEMBER && !arg->decl && arg->a && arg->a->decl &&
	    arg->a->decl->kind == DK_ENUM && arg->a->decl->node) {
		struct node *e = arg->a->decl->node;
		for (uint32_t i = 0; i < e->n; i++)
			if (e->list[i]->name == arg->name)
				return (int)i;
	}
	return -1;
}

/* At every call of a function with #[sense(param, VECTOR)], the edge
 * given for param must be a constant that the pin interrupt on VECTOR can
 * detect: on the ATtiny85, `pcint.enable(btn, edge = falling)` is an error
 * that suggests `pcint.enable(btn)` and a level test (doc.pdf, "Interrupts
 * and signals"). */
static void sense_call(struct manifest *m, struct node *x)
{
	struct node *callee = unparen(x->a);
	struct decl *fd = callee && (callee->kind == N_IDENT || callee->kind == N_MEMBER)
		? callee->decl : NULL;
	int method = 0;
	if (!fd && callee && callee->kind == N_MEMBER && callee->a && callee->a->ty) {
		/* x.f(...): f of the module that declares x's type. */
		const struct type *t = callee->a->ty;
		while (t && t->kind == TY_REF)
			t = t->a;
		if (t && (t->kind == TY_STRUCT || t->kind == TY_ENUM) && t->decl && t->decl->mod) {
			fd = symtab_get(&t->decl->mod->items, callee->name);
			method = 1;
		}
	}
	struct node *a = fd && fd->kind == DK_FN && fd->node ? attr(fd->node, ATTR_SENSE) : NULL;
	if (!a || a->n != 2)
		return;
	struct node *pn = unparen(a->list[0]), *vn = unparen(a->list[1]);
	if (!pn || !vn || pn->kind != N_IDENT || vn->kind != N_IDENT)
		return;
	struct node *fn = fd->node;
	uint32_t k = 0;
	while (k < fn->n && fn->list[k]->name != pn->name)
		k++;
	if (k == fn->n)
		return;
	/* A method call's receiver is the first parameter: the arguments
	 * written start at the second. */
	struct node *arg = NULL;
	if (!method) {
		arg = call_arg(x, fn, k);
	} else if (k > 0) {
		uint32_t pos = 0;
		for (uint32_t i = 0; i < x->n && !arg; i++) {
			struct node *y = x->list[i];
			if (y->kind == N_NAMED_ARG ? y->name == pn->name : pos++ == k - 1)
				arg = y->kind == N_NAMED_ARG ? y->a : y;
		}
	}
	int e = edge_of(arg);
	static const char *const names[] = {"a low level", "a change", "a falling edge",
					    "a rising edge"};
	static const char *const words[] = {"low", "change", "falling", "rising"};
	if (e < 0 || e > 3) {
		error_at(arg ? arg->sp : x->sp, "the edge given to '%s' must be a constant (%s %s), so the "
			 "compiler can check it against %s", fd->name, "one of the manifest's names, such "
			 "as", "change", vn->name);
		return;
	}
	int ok = manifest_senses(m, vn->name, 1 << e);
	if (ok != 0)
		return;
	char sense[64] = "";
	const struct mf_irq *irq = manifest_irq(m, vn->name);
	for (int b = 0; b < 4 && irq; b++)
		if (irq->sense & (1 << b))
			snprintf(sense + strlen(sense), sizeof sense - strlen(sense), "%s%s",
				 sense[0] ? ", " : "", words[b]);
	char fbuf[128], abuf[128];
	/* The suggestion keeps what is passed before the edge (the pin). */
	struct node *first = NULL;
	for (uint32_t i = 0; i < x->n && !first && !method; i++)
		if (x->list[i]->kind != N_NAMED_ARG && x->list[i] != arg)
			first = x->list[i];
	error_at(arg->sp, "%s on the %s cannot detect %s; it senses %s, so use %s(%s) and test the "
		 "pin's level where the change is handled", vn->name, m->name, names[e],
		 sense[0] ? sense : "nothing", src_text(callee->sp, fbuf, sizeof fbuf),
		 first ? src_text(first->sp, abuf, sizeof abuf) : "");
}

/* The sleep mode a constant argument names (`Mode.PowerDown`, or a
 * constant of the enum), interned, or NULL. */
static const char *mode_of(struct node *arg)
{
	arg = unparen(arg);
	if (!arg)
		return NULL;
	if ((arg->kind == N_IDENT || arg->kind == N_MEMBER) && arg->decl &&
	    arg->decl->kind == DK_CONST && arg->decl->val && arg->decl->val->kind == CV_ENUM &&
	    arg->decl->ty && arg->decl->ty->kind == TY_ENUM && arg->decl->ty->decl &&
	    arg->decl->ty->decl->node && arg->decl->val->tag < arg->decl->ty->decl->node->n)
		return arg->decl->ty->decl->node->list[arg->decl->val->tag]->name;
	if (arg->kind == N_MEMBER && !arg->decl && arg->a && arg->a->decl &&
	    arg->a->decl->kind == DK_ENUM && arg->a->decl->node)
		return arg->name;
	return NULL;
}

/* The vector a constant wake source names (`TIMER0_OVF`), or -1. */
static int wake_of(struct node *x)
{
	x = unparen(x);
	if (!x || (x->kind != N_IDENT && x->kind != N_MEMBER) || !x->decl ||
	    x->decl->kind != DK_CONST || !x->decl->val || !schema(x->decl->ty, "Wake"))
		return -1;
	return (int)ifield(x->decl->val, x->decl->ty, "vector");
}

/* At every call of a function with #[wake(mode, wake_on)] (hal.power's
 * sleep), each wake source of a constant wake_on list must wake the part
 * from the constant mode, by the manifest's SLEEP (docs/manifest.md §10):
 * doc.pdf, "one wrong edge/level fact becomes a button that never wakes
 * the part". A mode or a list computed at run time is not checked. */
static void wake_call(struct manifest *m, struct node *x)
{
	struct node *callee = unparen(x->a);
	struct decl *fd = callee && (callee->kind == N_IDENT || callee->kind == N_MEMBER)
		? callee->decl : NULL;
	struct node *a = fd && fd->kind == DK_FN && fd->node ? attr(fd->node, ATTR_WAKE) : NULL;
	if (!a || a->n != 2 || !m->nsleeps)
		return;
	struct node *mn = unparen(a->list[0]), *wn = unparen(a->list[1]);
	if (!mn || !wn || mn->kind != N_IDENT || wn->kind != N_IDENT)
		return;
	struct node *fn = fd->node;
	uint32_t km = 0, kw = 0;
	while (km < fn->n && fn->list[km]->name != mn->name)
		km++;
	while (kw < fn->n && fn->list[kw]->name != wn->name)
		kw++;
	if (km == fn->n || kw == fn->n)
		return;
	const char *mode = mode_of(call_arg(x, fn, km));
	struct node *list = unparen(call_arg(x, fn, kw));
	const struct mf_sleep *q = NULL;
	for (uint32_t i = 0; mode && i < m->nsleeps; i++)
		if (m->sleeps[i].mode == mode)
			q = &m->sleeps[i];
	if (!q || !list || list->kind != N_ARRAY)
		return;
	for (uint32_t k = 0; k < list->n; k++) {
		int v = wake_of(list->list[k]);
		if (v <= 0 || v >= 64 || (uint32_t)v >= m->nvectors || (q->wake >> v & 1))
			continue;
		char wakes[256] = "", from[128] = "";
		uint32_t nw = 0, total = 0;
		for (uint32_t b = 1; b < m->nvectors && b < 64; b++)
			total += q->wake >> b & 1;
		for (uint32_t b = 1; b < m->nvectors && b < 64; b++)
			if (q->wake >> b & 1) {
				nw++;
				snprintf(wakes + strlen(wakes), sizeof wakes - strlen(wakes), "%s%s",
					 nw == 1 ? "" : nw == total ? " and " : ", ", m->vectors[b]);
			}
		uint32_t nf = 0, ftotal = 0;
		for (uint32_t i = 0; i < m->nsleeps; i++)
			ftotal += m->sleeps[i].wake >> v & 1;
		for (uint32_t i = 0; i < m->nsleeps; i++)
			if (m->sleeps[i].wake >> v & 1) {
				nf++;
				snprintf(from + strlen(from), sizeof from - strlen(from), "%sMode.%s",
					 nf == 1 ? "" : nf == ftotal ? " or " : ", ", m->sleeps[i].mode);
			}
		error_at(list->list[k]->sp, "%s does not wake the %s from Mode.%s, which only %s "
			 "wake%s; %s %s", m->vectors[v], m->name, q->mode, wakes[0] ? wakes : "a reset",
			 nw == 1 ? "s" : "", ftotal ? "sleep in" : "nothing wakes it from any mode:",
			 ftotal ? from : "wait for it awake");
	}
}

static void sense_walk(struct manifest *m, struct node *x, int depth)
{
	if (!x || depth > 400)
		return;
	if (x->kind == N_CALL) {
		sense_call(m, x);
		wake_call(m, x);
	}
	sense_walk(m, x->a, depth + 1);
	sense_walk(m, x->b, depth + 1);
	sense_walk(m, x->c, depth + 1);
	sense_walk(m, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		sense_walk(m, x->list[i], depth + 1);
}

static void check_senses(struct program *p, struct manifest *m)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++) {
			struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; k < root->n; k++)
				if (root->list[k]->kind == N_FN && root->list[k]->c)
					sense_walk(m, root->list[k]->c, 0);
		}
}

static void check_claims(struct program *p, struct manifest *m)
{
	struct claims cl = {p, m, NULL, 0, 0};
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++) {
			struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *fn = root->list[k];
				if (fn->kind != N_FN)
					continue;
				claim_param(fn, 1);
				if (fn->c)
					claim_walk(&cl, fn->c, fn, NULL, 0);
			}
		}
}

/* ---- queries ---------------------------------------------------------------- */

const struct mf_reg *manifest_reg(const struct manifest *m, const char *name)
{
	for (uint32_t i = 0; m && i < m->nregs; i++)
		if (!strcmp(m->regs[i].name, name))
			return &m->regs[i];
	return NULL;
}

const struct mf_pin *manifest_pin(const struct manifest *m, const char *name)
{
	for (uint32_t i = 0; m && i < m->npins; i++)
		if (!strcmp(m->pins[i].name, name))
			return &m->pins[i];
	return NULL;
}

int manifest_vector(const struct manifest *m, const char *name)
{
	for (uint32_t i = 0; m && i < m->nvectors; i++)
		if (!strcmp(m->vectors[i], name))
			return (int)i;
	return -1;
}

const struct mf_irq *manifest_irq(const struct manifest *m, const char *vector)
{
	for (uint32_t i = 0; m && i < m->nirqs; i++)
		if (!strcmp(m->irqs[i].vector, vector))
			return &m->irqs[i];
	return NULL;
}

int manifest_senses(const struct manifest *m, const char *vector, int sense)
{
	const struct mf_irq *q = manifest_irq(m, vector);
	return q ? (q->sense & sense) != 0 : -1;
}

/* ---- dump -------------------------------------------------------------------- */

static void print_mem(FILE *out, const char *name, struct mf_mem mem)
{
	fprintf(out, "  %-9s  0x%04X, %u bytes", name, mem.start, mem.size);
	if (mem.page)
		fprintf(out, ", pages of %u", mem.page);
}

static void print_reg(FILE *out, const struct mf_reg *r)
{
	const struct reg_info *ri = r->decl->reg;
	char ty[64];
	fprintf(out, "  0x%04X  %-7s %-7s ", r->addr, r->name,
		r->bit ? "sbi" : r->inout ? "in/out" : "lds/sts");
	if (!ri->n) {
		fprintf(out, "%s", type_str(ri->ty, ty, sizeof ty));
		if (ri->access != RA_RW)
			fprintf(out, " %s", reg_access_name(ri->access));
	}
	for (uint32_t i = 0, k = 0; i < ri->n; i++) {
		const struct reg_field *f = &ri->f[i];
		if (reserved(f))
			continue;
		fprintf(out, "%s%s %u", k++ ? ", " : "", f->name, f->lsb);
		if (f->width > 1)
			fprintf(out, "..%u", f->lsb + f->width - 1);
		if (f->access != RA_RW)
			fprintf(out, " %s", reg_access_name(f->access));
	}
	fputc('\n', out);
}

void manifest_print(FILE *out, const struct manifest *m)
{
	static const char *const senses[] = {"low", "change", "falling", "rising"};
	fprintf(out, "device %s\n", m->name);
	fprintf(out, "  %-9s  %s\n", "arch", m->arch);
	fprintf(out, "  %-9s  %" PRIu64 " Hz (oscillator %" PRIu64 " Hz)\n", "clock", m->clock_hz,
		m->osc_hz);
	fprintf(out, "  %-9s  %02X %02X %02X\n", "signature", m->signature[0], m->signature[1],
		m->signature[2]);
	print_mem(out, "flash", m->flash);
	fputc('\n', out);
	print_mem(out, "sram", m->sram);
	fprintf(out, ", the top %u reserved\n", m->reserved);
	print_mem(out, "eeprom", m->eeprom);
	fputc('\n', out);
	fprintf(out, "  %-9s  in/out 0x%04X..0x%04X, sbi/cbi 0x%04X..0x%04X\n", "io", m->io_base,
		m->io_end - 1, m->io_base, m->io_bit_end - 1);
	fprintf(out, "vectors\n");
	for (uint32_t i = 0; i < m->nvectors; i++)
		fprintf(out, "  %2u  %s\n", i, m->vectors[i]);
	fprintf(out, "pins\n ");
	for (uint32_t i = 0; i < m->npins; i++)
		fprintf(out, " %s", m->pins[i].name);
	fprintf(out, "\ninterrupts\n");
	for (uint32_t i = 0; i < m->nirqs; i++) {
		const struct mf_irq *q = &m->irqs[i];
		fprintf(out, "  %-7s", q->vector);
		for (int s = 0; s < 4; s++)
			if (q->sense & (1 << s))
				fprintf(out, " %s", senses[s]);
		fprintf(out, ";");
		for (uint32_t k = 0; k < q->npins; k++)
			fprintf(out, " %s", m->pins[q->pins[k]].name);
		fputc('\n', out);
	}
	if (m->nsleeps)
		fprintf(out, "sleep\n");
	int wmode = 0;  /* the name column: the longest mode name */
	for (uint32_t i = 0; i < m->nsleeps; i++)
		if ((int)strlen(m->sleeps[i].mode) > wmode)
			wmode = (int)strlen(m->sleeps[i].mode);
	for (uint32_t i = 0; i < m->nsleeps; i++) {
		fprintf(out, "  %-*s ", wmode, m->sleeps[i].mode);
		for (uint32_t b = 1; b < m->nvectors && b < 64; b++)
			if (m->sleeps[i].wake >> b & 1)
				fprintf(out, " %s", m->vectors[b]);
		fputc('\n', out);
	}
	if (m->nenables)
		fprintf(out, "enables\n");
	for (uint32_t i = 0; i < m->nenables; i++)
		fprintf(out, "  %-12s %s.%s\n", m->vectors[m->enables[i].vector], m->enables[i].reg,
			m->enables[i].field);
	fprintf(out, "registers\n");
	for (uint32_t i = 0; i < m->nregs; i++)
		print_reg(out, &m->regs[i]);
}

/* ---- driver ------------------------------------------------------------------ */

int manifest_check(struct program *p, const struct manifest_opts *o)
{
	static const struct manifest_opts none;
	int before = diag_error_count();
	if (!o)
		o = &none;
	struct module *dm = NULL;
	struct decl *dev = find_device(p, o->target, &dm);
	if (dev && diag_error_count() == before) {
		p->manifest = read_device(p, dm, dev);
		if (diag_error_count() == before)
			check_isrs(p, p->manifest);
	}
	check_claims(p, p->manifest);  /* independent of the device table */
	if (p->manifest)
		check_senses(p, p->manifest);
	if (o->dump && p->manifest && diag_error_count() == before)
		manifest_print(o->out ? o->out : stdout, p->manifest);
	return diag_error_count() - before;
}
