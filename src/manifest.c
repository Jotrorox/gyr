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
#include "accel.h"
#include "cores.h"
#include "uf2.h"
#include "fmt.h"
#include "comptime.h"
#include "deps.h"
#include "types_impl.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_REG_FIELDS 64

/* ---- register declarations ---------------------------------------------- */


/* A UART's type (docs/fmt.md §4): a struct whose first generic parameter
 * is a value named `baud` (hal.uart's SoftTx<baud>, a serial port's
 * Usart<baud>), given here as a value. */
static int uart_type(const struct type *t)
{
	const struct node *s = t && t->kind == TY_STRUCT && t->decl ? t->decl->node : NULL;
	const struct node *g = s && s->kind == N_STRUCT ? s->a : NULL;
	return g && g->n && g->list[0]->name && !strcmp(g->list[0]->name, "baud") && t->n &&
	       t->list[0]->kind == TY_VALUE;
}

static const char *const access_names[] = {"rw", "ro", "wo", "w1c", "w1t", "w1s"};

const char *reg_access_name(int access)
{
	return access >= 0 && access <= RA_W1S ? access_names[access] : "?";
}

/* The access kind an identifier names; reports and returns RA_RW if it
 * names none. */
static int access_kind(struct node *x)
{
	if (x && x->kind == N_IDENT)
		for (int k = 0; k <= RA_W1S; k++)
			if (!strcmp(x->name, access_names[k]))
				return k;
	if (x && x->kind == N_IDENT)
		error_at(x->sp, "unknown access kind '%s'; expected rw, ro, wo, w1c, w1t or w1s", x->name);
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
	/* #[reset(V)]: its value at reset (0 without one, docs/manifest.md §15). */
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++) {
		struct node *a = x->attrs->list[i];
		int64_t v;
		if (a->op != ATTR_RESET + 1 || a->n != 1)
			continue;
		if (a->list[0]->kind != N_INT || const_int(c, a->list[0], &v, NULL) != 0)
			error_at(a->list[0]->sp, "the reset value of register '%s' is an integer "
				 "literal", d->name);
		else if (v < 0 || (ri->size && ri->size < 8 && (uint64_t)v >> (8 * ri->size)))
			error_at(a->list[0]->sp, "register '%s' is %u byte%s wide; its reset value "
				 "%" PRId64 " does not fit", d->name, ri->size, ri->size == 1 ? "" : "s", v);
		else
			ri->reset = (uint64_t)v;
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
		if (!*m->vectors[i] && i == 0)
			error_at(d->sp, "VECTORS[0] is the reset; it cannot be a reserved entry (\"\")");
		for (uint32_t j = 0; j < i && *m->vectors[i]; j++)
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
		if (!strncmp(w->name, "CORE_", 5))
			continue;   /* core.NAME's constant, named after its core (docs/cores.md §11) */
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
		q->mask = (uint32_t)(((UINT64_C(1) << ri->f[k].width) - 1) << ri->f[k].lsb);
	}
	for (uint32_t v = 1; v < m->nvectors; v++)
		if (!named[v] && *m->vectors[v])
			error_at(d->sp, "ENABLES does not say which field enables vector %u, %s", v,
				 m->vectors[v]);
	m->enables_complete = diag_error_count() == before;
}

/* ---- the registers found by what they do (docs/manifest.md §14) ------------ */

uint32_t manifest_field(const struct mf_reg *r, const char *name, int *lsb)
{
	const struct reg_info *ri = r && r->decl ? r->decl->reg : NULL;
	for (uint32_t j = 0; ri && j < ri->n; j++)
		if (!strcmp(ri->f[j].name, name)) {
			if (lsb)
				*lsb = ri->f[j].lsb;
			return (uint32_t)(((UINT64_C(1) << ri->f[j].width) - 1) << ri->f[j].lsb);
		}
	return 0;
}

const struct mf_enable *manifest_flag(const struct manifest *m, uint32_t v)
{
	for (uint32_t i = 0; i < m->nflags; i++)
		if (m->flags[i].vector == v)
			return &m->flags[i];
	return NULL;
}

const struct mf_enable *manifest_enable(const struct manifest *m, uint32_t v)
{
	for (uint32_t i = 0; i < m->nenables; i++)
		if (m->enables[i].vector == v)
			return &m->enables[i];
	return NULL;
}

/* The register a table names in field `fname` of value v: one of the
 * device's own, with every field of `need` (space separated). NULL, after
 * an error, when it is not. An empty name is no register. */
static const struct mf_reg *named_reg(struct program *p, struct manifest *m, struct decl *d,
				      const struct cval *v, struct type *t, const char *fname,
				      const char *need)
{
	const struct cval *f = sfield(v, t, fname, NULL);
	if (!f)
		return NULL;
	const char *rn = text(p, f);
	if (!*rn)
		return NULL;
	const struct mf_reg *r = manifest_reg(m, rn);
	if (!r || !r->decl || r->decl->mod != m->mod || !r->decl->reg) {
		error_at(d->sp, "%s.%s: '%s' is no register of %s", d->name, fname, rn, m->name);
		return NULL;
	}
	char buf[80];
	snprintf(buf, sizeof buf, "%s", need);
	for (char *w = strtok(buf, " "); w; w = strtok(NULL, " "))
		if (!manifest_field(r, w, NULL)) {
			error_at(d->sp, "%s.%s: register %s has no field '%s'", d->name, fname, rn, w);
			return NULL;
		}
	return r;
}

static void read_system(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "SYSTEM");
	if (d && !schema(d->ty, "System")) {
		error_at(d->sp, "SYSTEM is the device's system registers, a System");
		d = NULL;
	}
	if (d) {
		struct type *t = d->ty;
		m->sys.reset_flags = named_reg(p, m, d, d->val, t, "reset_flags", "porf wdrf");
		m->sys.watchdog = named_reg(p, m, d, d->val, t, "watchdog", "wdp wde wdce wdie wdif");
		m->sys.sleep = named_reg(p, m, d, d->val, t, "sleep", "se sm");
		m->sys.pull_ups = named_reg(p, m, d, d->val, t, "pull_ups", "pud");
		m->sys.int_sense = named_reg(p, m, d, d->val, t, "int_sense", "isc0");
	}
	if ((d = item(m->mod, p, "TIMER0")) != NULL) {
		if (!schema(d->ty, "Timer8")) {
			error_at(d->sp, "TIMER0 is the device's Timer/Counter0, a Timer8");
		} else {
			struct type *t = d->ty;
			struct mf_timer8 *q = &m->timer0;
			q->control_a = named_reg(p, m, d, d->val, t, "control_a", "");
			q->control_b = named_reg(p, m, d, d->val, t, "control_b", "cs0");
			q->count = named_reg(p, m, d, d->val, t, "count", "");
			q->compare_a = named_reg(p, m, d, d->val, t, "compare_a", "");
			q->compare_b = named_reg(p, m, d, d->val, t, "compare_b", "");
			q->prescaler = named_reg(p, m, d, d->val, t, "prescaler", "tsm");
			static const char *const vf[3] = {"overflow", "match_a", "match_b"};
			int *vv[3] = {&q->overflow, &q->match_a, &q->match_b};
			for (int k = 0; k < 3; k++) {
				const char *vn = text(p, sfield(d->val, t, vf[k], NULL));
				*vv[k] = manifest_vector(m, vn);
				if (*vv[k] <= 0)
					error_at(d->sp, "TIMER0.%s names '%s', which is no vector but the reset",
						 vf[k], vn);
			}
			if (!q->control_a || !q->control_b || !q->count || !q->compare_a || !q->compare_b)
				memset(q, 0, sizeof *q);
		}
	}
	if ((d = item(m->mod, p, "TIMER1")) != NULL && schema(d->ty, "Timer8Fast")) {
		/* the ATtiny85's Timer/Counter1: 8 bits, its own prescaler; its
		 * one control register both control_a and control_b */
		struct type *t = d->ty;
		struct mf_timer16 *q = &m->timer1;
		q->control_a = q->control_b = named_reg(p, m, d, d->val, t, "control", "cs1");
		q->count = named_reg(p, m, d, d->val, t, "count", "");
		q->compare_a = named_reg(p, m, d, d->val, t, "compare_a", "");
		q->compare_b = named_reg(p, m, d, d->val, t, "compare_b", "");
		q->top = named_reg(p, m, d, d->val, t, "top", "");
		q->small = 1;
		static const char *const vf[3] = {"overflow", "match_a", "match_b"};
		int *vv[3] = {&q->overflow, &q->match_a, &q->match_b};
		for (int k = 0; k < 3; k++) {
			const char *vn = text(p, sfield(d->val, t, vf[k], NULL));
			*vv[k] = manifest_vector(m, vn);
			if (*vv[k] <= 0)
				error_at(d->sp, "TIMER1.%s names '%s', which is no vector but the reset",
					 vf[k], vn);
		}
		if (q->count && q->count->size != 1)
			error_at(d->sp, "TIMER1.count names '%s', which is not an 8-bit register",
				 q->count->name);
		if (!q->control_b || !q->count || !q->compare_a || !q->compare_b || !q->top ||
		    q->count->size != 1)
			memset(q, 0, sizeof *q);
	} else if (d) {
		if (!schema(d->ty, "Timer16")) {
			error_at(d->sp, "TIMER1 is the device's Timer/Counter1, a Timer16 (or the "
				 "ATtiny85's 8-bit one, a Timer8Fast)");
		} else {
			struct type *t = d->ty;
			struct mf_timer16 *q = &m->timer1;
			q->control_a = named_reg(p, m, d, d->val, t, "control_a", "wgm1");
			q->control_b = named_reg(p, m, d, d->val, t, "control_b", "cs1");
			q->count = named_reg(p, m, d, d->val, t, "count", "");
			q->compare_a = named_reg(p, m, d, d->val, t, "compare_a", "");
			q->compare_b = named_reg(p, m, d, d->val, t, "compare_b", "");
			static const char *const vf[3] = {"overflow", "match_a", "match_b"};
			int *vv[3] = {&q->overflow, &q->match_a, &q->match_b};
			for (int k = 0; k < 3; k++) {
				const char *vn = text(p, sfield(d->val, t, vf[k], NULL));
				*vv[k] = manifest_vector(m, vn);
				if (*vv[k] <= 0)
					error_at(d->sp, "TIMER1.%s names '%s', which is no vector but the reset",
						 vf[k], vn);
			}
			if (q->count && q->count->size != 2)
				error_at(d->sp, "TIMER1.count names '%s', which is not a 16-bit register",
					 q->count->name);
			if (!q->control_a || !q->control_b || !q->count || !q->compare_a || !q->compare_b ||
			    q->count->size != 2)
				memset(q, 0, sizeof *q);
		}
	}
	if ((d = item(m->mod, p, "PIN_CHANGES")) != NULL) {
		if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "PinChange") ||
		    d->val->kind != CV_ARRAY) {
			error_at(d->sp, "PIN_CHANGES is the mask register of each pin change "
				 "interrupt, [PinChange; N]");
		} else {
			uint32_t n = d->val->u.agg.n;
			m->pcints = arena_alloc(&p->a, (n ? n : 1) * sizeof *m->pcints);
			for (uint32_t i = 0; i < n; i++) {
				const struct cval *e = &d->val->u.agg.e[i];
				const char *vec = text(p, sfield(e, d->ty->a, "vector", NULL));
				const struct mf_irq *q = manifest_irq(m, vec);
				const struct mf_reg *r = named_reg(p, m, d, e, d->ty->a, "mask", "");
				if (!q) {
					error_at(d->sp, "PIN_CHANGES names '%s', which is no pin interrupt of "
						 "INTERRUPTS", vec);
					continue;
				}
				if (r)
					m->pcints[m->npcints++] = (struct mf_pcint){
						(uint32_t)manifest_vector(m, vec), r};
			}
		}
	}
	if ((d = item(m->mod, p, "USARTS")) != NULL) {
		if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Usart") ||
		    d->val->kind != CV_ARRAY) {
			error_at(d->sp, "USARTS is the device's serial ports, [Usart; N]");
		} else {
			uint32_t n = d->val->u.agg.n;
			m->usarts = arena_alloc(&p->a, (n ? n : 1) * sizeof *m->usarts);
			for (uint32_t i = 0; i < n; i++) {
				const struct cval *e = &d->val->u.agg.e[i];
				struct type *t = d->ty->a, *pt = NULL;
				struct mf_usart u;
				u.control_a = named_reg(p, m, d, e, t, "control_a", "");
				u.control_b = named_reg(p, m, d, e, t, "control_b", "");
				u.control_c = named_reg(p, m, d, e, t, "control_c", "");
				u.baud = named_reg(p, m, d, e, t, "baud", "");
				u.data = named_reg(p, m, d, e, t, "data", "");
				const struct cval *pin = sfield(e, t, "tx", &pt);
				int k = pin_index(m, (uint8_t)ifield(pin, pt, "port"), (uint8_t)ifield(pin, pt, "bit"));
				if (k < 0) {
					error_at(d->sp, "USARTS: its tx is no pin of %s", m->name);
					continue;
				}
				u.tx = (uint32_t)k;
				if (u.control_a && u.control_b && u.control_c && u.baud && u.data)
					m->usarts[m->nusarts++] = u;
			}
		}
	}
	if ((d = item(m->mod, p, "USI")) != NULL) {
		if (!schema(d->ty, "Usi")) {
			error_at(d->sp, "USI is the device's universal serial interface, a Usi");
		} else {
			struct type *t = d->ty, *pt = NULL;
			struct mf_usi u;
			u.data = named_reg(p, m, d, d->val, t, "data", "");
			u.buffer = named_reg(p, m, d, d->val, t, "buffer", "");
			u.status = named_reg(p, m, d, d->val, t, "status",
					     "usicnt usidc usipf usioif usisif");
			u.control = named_reg(p, m, d, d->val, t, "control",
					      "usitc usiclk usics usiwm usioie usisie");
			static const char *const pf[2] = {"sda", "scl"};
			int k[2];
			for (int j = 0; j < 2; j++) {
				const struct cval *pin = sfield(d->val, t, pf[j], &pt);
				k[j] = pin_index(m, (uint8_t)ifield(pin, pt, "port"),
						 (uint8_t)ifield(pin, pt, "bit"));
				if (k[j] < 0)
					error_at(d->sp, "USI: its %s is no pin of %s", pf[j], m->name);
			}
			if (u.data && u.buffer && u.status && u.control && k[0] >= 0 && k[1] >= 0) {
				u.sda = (uint32_t)k[0];
				u.scl = (uint32_t)k[1];
				m->usi = u;
			}
		}
	}
	if ((d = item(m->mod, p, "FLAGS")) != NULL) {
		if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Enable") ||
		    d->val->kind != CV_ARRAY) {
			error_at(d->sp, "FLAGS is the field each pending interrupt sets, [Enable; N]");
			return;
		}
		uint32_t n = d->val->u.agg.n;
		m->flags = arena_alloc(&p->a, (n ? n : 1) * sizeof *m->flags);
		for (uint32_t i = 0; i < n; i++) {
			const struct cval *e = &d->val->u.agg.e[i];
			const char *vec = text(p, sfield(e, d->ty->a, "vector", NULL));
			const char *fn = text(p, sfield(e, d->ty->a, "field", NULL));
			int v = manifest_vector(m, vec);
			const struct mf_reg *r = named_reg(p, m, d, e, d->ty->a, "reg", "");
			uint32_t mask = r ? manifest_field(r, fn, NULL) : 0;
			if (v <= 0)
				error_at(d->sp, "FLAGS names '%s', which is no vector but the reset", vec);
			else if (r && !mask)
				error_at(d->sp, "FLAGS: register %s has no field '%s' (for vector %s)",
					 r->name, fn, vec);
			else if (r)
				m->flags[m->nflags++] = (struct mf_enable){(uint32_t)v, r->name,
					intern_cstr(&p->names, fn), r->addr, mask};
		}
	}
}

static int bus_part(const struct manifest *m);
static const char *memory_at(const struct manifest *m, uint64_t addr, uint64_t n);

/* The end of the I/O memory: on an AVR part, whose SRAM follows its I/O
 * space, the start of SRAM (registers past io.end take lds/sts); on a part
 * whose SRAM lies below it (a Cortex-M), io.end. */
static uint64_t io_limit(const struct manifest *m)
{
	return !bus_part(m) && m->sram.start >= m->io_end ? m->sram.start : m->io_end;
}

/* Hex digits an address of the part is printed with: 4 below 64 KiB. */
static int addr_digits(const struct manifest *m)
{
	return io_limit(m) > 0x10000 ? 8 : 4;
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
			uint64_t limit = io_limit(m);
			if (addr < m->io_base || addr + size > limit) {
				error_at(x->a->sp, "register '%s' at 0x%0*" PRIX64 " is outside the I/O "
					 "memory of %s, 0x%0*X..0x%0*" PRIX64, d->name, addr_digits(m), addr,
					 m->name, addr_digits(m), m->io_base, addr_digits(m),
					 limit ? limit - 1 : 0);
				continue;
			}
			const char *mem = bus_part(m) ? memory_at(m, addr, size) : NULL;
			if (mem) {
				error_at(x->a->sp, "register '%s' at 0x%08" PRIX64 " lies in the memory "
					 "'%s' of %s, not in its I/O space", d->name, addr, mem, m->name);
				continue;
			}
			struct mf_reg *r = &m->regs[m->nregs++];
			r->name = d->name;
			r->decl = d;
			r->addr = (uint32_t)addr;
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
			error_at(b->decl->sp, "register '%s' at 0x%0*X overlaps '%s' at 0x%0*X", b->name,
				 addr_digits(m), b->addr, a->name, addr_digits(m), a->addr);
			note_at(a->decl->sp, "'%s' is declared here", a->name);
		}
	}
}

/* ---- a part on a bus: CORTEX, MEMORY, BLOCKS, ATOMIC, ALIASES (§16) -------- */

/* Is the part a Cortex-M, whose registers sit on a 32-bit bus beside its
 * memories (not in an AVR's data space)? */
static int arm_part(const struct manifest *m)
{
	return m->arch && !strncmp(m->arch, "Arm", 3);
}

/* A bus part (§16, §24): its registers and its memories share one 32-bit
 * address space: a Cortex-M or a RISC-V part. */
static int bus_part(const struct manifest *m)
{
	return arm_part(m) || (m->arch && !strncmp(m->arch, "Rv32", 4));
}

int manifest_bus_part(const struct manifest *m)
{
	return m && (m->cortex.present || m->riscv.present);
}

int manifest_arm_mainline(const char *arch)
{
	return arch && (!strcmp(arch, "ArmV7em") || !strcmp(arch, "ArmV8mMain"));
}

/* A Str-array or slice constant's elements: its cval, or NULL. */
static const struct cval *array_of(const struct cval *v)
{
	return v && v->kind == CV_ARRAY ? v : NULL;
}

/* The memory region of MEMORY (or DEVICE's flash and SRAM) holding
 * [addr, addr + n), or NULL. */
static const char *memory_at(const struct manifest *m, uint64_t addr, uint64_t n)
{
	for (uint32_t i = 0; i < m->nregions; i++)
		if (addr < (uint64_t)m->regions[i].start + m->regions[i].size &&
		    addr + n > m->regions[i].start)
			return m->regions[i].name;
	if (m->sram.size && addr < (uint64_t)m->sram.start + m->sram.size && addr + n > m->sram.start)
		return "sram";
	if (m->flash.size && addr < (uint64_t)m->flash.start + m->flash.size &&
	    addr + n > m->flash.start)
		return "flash";
	return NULL;
}

static void read_memory(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "MEMORY");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Region") || !array_of(d->val)) {
		error_at(d->sp, "MEMORY is the memory map, [Region; N]");
		return;
	}
	uint32_t n = d->val->u.agg.n;
	struct type *t = d->ty->a;
	m->regions = arena_alloc(&p->a, (n ? n : 1) * sizeof *m->regions);
	for (uint32_t i = 0; i < n; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		struct mf_region g = {0};
		g.name = text(p, sfield(e, t, "name", NULL));
		g.start = (uint32_t)ifield(e, t, "start");
		g.size = (uint32_t)ifield(e, t, "size");
		g.cost = (uint8_t)ifield(e, t, "cost");
		g.wait = (uint8_t)ifield(e, t, "wait");
		g.miss = (uint16_t)ifield(e, t, "miss");
		g.line = (uint16_t)ifield(e, t, "line");
		const char *acc = text(p, sfield(e, t, "access", NULL));
		if (strcmp(acc, "r") && strcmp(acc, "rw") && strcmp(acc, "rx") && strcmp(acc, "rwx")) {
			error_at(d->sp, "MEMORY: region '%s' has access '%s'; it is r, rw, rx or rwx",
				 g.name, acc);
			continue;
		}
		g.write = strchr(acc, 'w') != NULL;
		g.exec = strchr(acc, 'x') != NULL;
		if (!g.size || (uint64_t)g.start + g.size > UINT64_C(0x100000000) ||
		    (g.miss && (!g.line || (g.line & (g.line - 1)))) || !g.cost) {
			error_at(d->sp, "MEMORY: region '%s' needs a size within the 32-bit address space, "
				 "a cost of at least 1, and with a miss cost a line that is a power of two",
				 g.name);
			continue;
		}
		const char *o = NULL;
		for (uint32_t k = 0; k < m->nregions && !o; k++)
			if (g.start < (uint64_t)m->regions[k].start + m->regions[k].size &&
			    (uint64_t)g.start + g.size > m->regions[k].start)
				o = m->regions[k].name;
		if (o) {
			error_at(d->sp, "MEMORY: region '%s' at 0x%08X overlaps '%s'", g.name, g.start, o);
			continue;
		}
		m->regions[m->nregions++] = g;
	}
	/* DEVICE's flash and SRAM are regions of the map */
	const struct mf_mem *mem[2] = {&m->flash, &m->sram};
	for (int k = 0; k < 2; k++) {
		int in = 0;
		for (uint32_t i = 0; i < m->nregions; i++)
			in |= mem[k]->start >= m->regions[i].start &&
			      (uint64_t)mem[k]->start + mem[k]->size <=
			      (uint64_t)m->regions[i].start + m->regions[i].size;
		if (mem[k]->size && !in)
			error_at(d->sp, "MEMORY has no region holding DEVICE.%s, 0x%08X, %u bytes",
				 k ? "sram" : "flash", mem[k]->start, mem[k]->size);
	}
}

static void read_cortex(struct program *p, struct manifest *m, struct decl *dev)
{
	struct decl *d = item(m->mod, p, "CORTEX");
	if (!d) {
		if (arm_part(m))
			error_at(dev->sp, "%s is an %s part, which declares CORTEX: Cortex, its core's "
				 "facts (docs/toolchain.md)", m->name, m->arch);
		return;
	}
	if (!schema(d->ty, "Cortex")) {
		error_at(d->sp, "CORTEX is the device's Cortex-M core, a Cortex");
		return;
	}
	if (!arm_part(m)) {
		error_at(d->sp, "%s declares CORTEX, and its arch is %s, no Cortex-M", m->name, m->arch);
		return;
	}
	struct mf_cortex *c = &m->cortex;
	struct type *t = d->ty, *st = NULL;
	c->prio_bits = (uint8_t)ifield(d->val, t, "prio_bits");
	c->irqs = (uint8_t)ifield(d->val, t, "irqs");
	c->vectors = (uint32_t)ifield(d->val, t, "vectors");
	c->systick_ref_hz = ifield(d->val, t, "systick_ref");
	c->cpuid = (uint32_t)ifield(d->val, t, "cpuid");
	c->launch = text(p, sfield(d->val, t, "launch", NULL));
	const struct cval *sv = array_of(sfield(d->val, t, "stacks", &st));
	for (uint32_t i = 0; sv && i < sv->u.agg.n; i++) {
		if (c->nstacks == MF_MAX_STACKS) {
			error_at(d->sp, "CORTEX.stacks lists more than MF_MAX_STACKS = %d cores",
				 MF_MAX_STACKS);
			break;
		}
		c->stacks[c->nstacks++] = (uint32_t)ival(&sv->u.agg.e[i]);
	}
	int before = diag_error_count();
	if (c->prio_bits < 1 || c->prio_bits > 8)
		error_at(d->sp, "CORTEX.prio_bits is 1 to 8, not %u", c->prio_bits);
	if (c->irqs > 32 && !strcmp(m->arch, "ArmV6m"))
		error_at(d->sp, "CORTEX.irqs is %u; ARMv6-M has at most 32 external interrupts", c->irqs);
	/* VECTORS: the exceptions by number less one, IRQ n at 15 + n */
	static const struct { uint32_t at; const char *what; } sys[] = {
		{1, "the NMI"}, {2, "the HardFault"}, {10, "SVCall"}, {13, "PendSV"}, {14, "SysTick"},
	};
	if (m->nvectors != 15u + c->irqs) {
		error_at(d->sp, "VECTORS has %u entries; a Cortex-M part with %u external interrupts "
			 "lists exceptions 1..%u, %u entries", m->nvectors, c->irqs, 15u + c->irqs,
			 15u + c->irqs);
	} else {
		for (size_t k = 0; k < sizeof sys / sizeof sys[0]; k++)
			if (!*m->vectors[sys[k].at])
				error_at(d->sp, "VECTORS[%u] is exception %u, %s; it needs a name",
					 sys[k].at, sys[k].at + 1, sys[k].what);
		/* ARMv7-M adds MemManage, BusFault, UsageFault (exceptions 4..6)
		 * and DebugMonitor (12); ARMv8-M Main SecureFault (7) too */
		int v8 = !strcmp(m->arch, "ArmV8mMain"), v7 = !strcmp(m->arch, "ArmV7em");
		for (uint32_t k = 3; k < 13; k++)
			if (k != 10 && k != 13 && *m->vectors[k] &&
			    !(v8 && (k <= 6 || k == 11)) && !(v7 && (k <= 5 || k == 11)))
				error_at(d->sp, "VECTORS[%u] is exception %u, which %s reserves; write "
					 "\"\" there, not '%s'", k, k + 1,
					 v8 ? "ARMv8-M" : v7 ? "ARMv7-M" : "ARMv6-M", m->vectors[k]);
	}
	if (c->vectors & 0xFF)
		error_at(d->sp, "CORTEX.vectors 0x%08X is not 256-byte aligned, as VTOR needs",
			 c->vectors);
	int vx = 0;
	for (uint32_t i = 0; i < m->nregions; i++)
		if (m->regions[i].exec && c->vectors >= m->regions[i].start &&
		    (uint64_t)c->vectors + 4u * (m->nvectors + 1u) <=
		    (uint64_t)m->regions[i].start + m->regions[i].size)
			vx = 1;
	if (!vx)
		error_at(d->sp, "CORTEX.vectors 0x%08X: the vector table is in no executable region of "
			 "MEMORY", c->vectors);
	for (uint32_t k = 0; k < c->nstacks; k++) {
		int ok = 0;
		for (uint32_t i = 0; i < m->nregions; i++)
			if (m->regions[i].write && c->stacks[k] > m->regions[i].start &&
			    c->stacks[k] <= (uint64_t)m->regions[i].start + m->regions[i].size)
				ok = 1;
		if (!ok || (c->stacks[k] & 7))
			error_at(d->sp, "CORTEX.stacks[%u] 0x%08X is no 8-byte aligned stack top in a RAM "
				 "region of MEMORY", k, c->stacks[k]);
	}
	if (*c->launch && strcmp(c->launch, "sio-fifo"))
		error_at(d->sp, "CORTEX.launch is \"sio-fifo\" or \"\", not \"%s\"", c->launch);
	c->present = diag_error_count() == before;
}

/* EXECUTORS (§21): the software interrupts of the priority executors,
 * high first, then mid: a vector the program can pend (PendSV, or an
 * external interrupt), at a priority below the device interrupts' 0 that
 * the NVIC implements, high above mid. */
/* SHARED: [Str; N] (docs/cores.md §3): the MEMORY regions every core of
 * the part reaches, where a `shared` static may live; each a writable
 * region of MEMORY. */
static void read_shared(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "SHARED");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !array_of(d->val)) {
		error_at(d->sp, "SHARED is the memory every core reaches, [Str; N] of MEMORY's names");
		return;
	}
	for (uint32_t i = 0; i < d->val->u.agg.n; i++) {
		const char *name = text(p, &d->val->u.agg.e[i]);
		uint32_t k = 0;
		while (k < m->nregions && strcmp(m->regions[k].name, name))
			k++;
		if (k == m->nregions || !m->regions[k].write)
			error_at(d->sp, "SHARED names '%s', which is no writable region of MEMORY", name);
		else
			m->regions[k].shared = 1;
	}
}

/* ACCEL (docs/accel.md §2): the engines of the part's accelerated traits. */
static void read_accel(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "ACCEL");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Accel") || !array_of(d->val)) {
		error_at(d->sp, "ACCEL is the engines of the part's accelerated traits, [Accel; N]");
		return;
	}
	uint32_t n = d->val->u.agg.n;
	if (n > MF_MAX_ACCEL) {
		error_at(d->sp, "ACCEL lists %u engines; there are at most MF_MAX_ACCEL = %d", n,
			 MF_MAX_ACCEL);
		return;
	}
	for (uint32_t i = 0; i < n; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		struct mf_accel x;
		x.name = text(p, sfield(e, d->ty->a, "name", NULL));
		x.engine = text(p, sfield(e, d->ty->a, "engine", NULL));
		int dup = 0;
		for (uint32_t k = 0; k < m->naccel; k++)
			dup |= m->accel[k].name == x.name;
		if (!*x.name || !*x.engine || strlen(x.name) > 16 || strlen(x.engine) > 32)
			error_at(d->sp, "ACCEL[%u] names a trait (at most 16 bytes) and its engine, the "
				 "module hal.accel.ENGINE (at most 32)", i);
		else if (dup)
			error_at(d->sp, "ACCEL lists two engines for %s: a trait has one", x.name);
		else
			m->accel[m->naccel++] = x;
	}
}

static void read_executors(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "EXECUTORS");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Executor") || !array_of(d->val)) {
		error_at(d->sp, "EXECUTORS is the priority executors' software interrupts, [Executor; N]");
		return;
	}
	if (!m->cortex.present) {
		/* a RISC-V part may state the table, which the HAL's files name; its
		 * priority executors are not built yet (docs/manifest.md §24) */
		if (arm_part(m) || !bus_part(m))
			error_at(d->sp, "EXECUTORS needs CORTEX: a priority executor runs in a software "
				 "interrupt of the NVIC");
		return;
	}
	static const char *const want[MF_MAX_EXECUTORS] = {"high", "mid"};
	uint32_t n = d->val->u.agg.n;
	struct type *t = d->ty->a;
	int before = diag_error_count();
	if (n > MF_MAX_EXECUTORS)
		error_at(d->sp, "EXECUTORS lists %u executors; there are at most MF_MAX_EXECUTORS = %d "
			 "(high and mid: with thread mode's, three levels)", n, MF_MAX_EXECUTORS);
	for (uint32_t i = 0; i < n && i < MF_MAX_EXECUTORS; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		struct mf_executor x = {0};
		x.level = text(p, sfield(e, t, "level", NULL));
		const char *vec = text(p, sfield(e, t, "vector", NULL));
		uint64_t pr = ifield(e, t, "priority");
		int v = *vec ? manifest_vector(m, vec) : -1;
		uint32_t low = (1u << (8 - m->cortex.prio_bits)) - 1;
		if (strcmp(x.level, want[i]))
			error_at(d->sp, "EXECUTORS[%u] is the %s executor's, not '%s': high first, then mid",
				 i, want[i], x.level);
		else if (v != 13 && v < 15)
			error_at(d->sp, "EXECUTORS: the %s executor's vector '%s' is no vector the program "
				 "can pend: PendSV or an external interrupt of VECTORS", x.level, vec);
		else if (!pr || pr > 255 || (pr & low))
			error_at(d->sp, "EXECUTORS: the %s executor's priority 0x%02X is not one the NVIC's "
				 "%u priority bits give, below the device interrupts' 0", x.level,
				 (unsigned)pr, m->cortex.prio_bits);
		else if (i && pr <= m->executors[0].priority)
			error_at(d->sp, "EXECUTORS: the mid executor's priority 0x%02X is not below the high "
				 "one's 0x%02X", (unsigned)pr, m->executors[0].priority);
		else if (i && (uint32_t)v == m->executors[0].vector)
			error_at(d->sp, "EXECUTORS: the two executors share the vector '%s'", vec);
		x.vector = v < 0 ? 0 : (uint32_t)v;
		x.priority = (uint8_t)pr;
		m->executors[i] = x;
	}
	m->nexecutors = diag_error_count() == before ? (n > MF_MAX_EXECUTORS ? MF_MAX_EXECUTORS : n) : 0;
}

/* CORE_VECTORS: [CoreVector; N] (§23, docs/cores.md §2): the lines of
 * which each core has one of its own, core 0's and core 1's (a TIMER
 * alarm, the RP2040's SIO FIFO interrupts): a library's handler that core
 * 1's program binds goes to core 1's. Each an external interrupt of
 * VECTORS, no line twice. */
/* Is DEVICE.arch a RISC-V one (read before RISCV, §24)? */
static int rv32_arch(const struct manifest *m)
{
	return m->arch && !strncmp(m->arch, "Rv32", 4);
}

static void read_core_vectors(struct program *p, struct manifest *m)
{
	/* the first external interrupt: VECTORS[15] on a Cortex-M part,
	 * VECTORS[1] on a RISC-V one (§24) */
	int ext = rv32_arch(m) ? 1 : 15;
	struct decl *cn = item(m->mod, p, "CORE_NUMBER");
	if (cn)
		m->core_number = (uint32_t)ival(cn->val);
	struct decl *d = item(m->mod, p, "CORE_VECTORS");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "CoreVector") || !array_of(d->val)) {
		error_at(d->sp, "CORE_VECTORS is the lines each core takes on its own, [CoreVector; N]");
		return;
	}
	uint32_t n = d->val->u.agg.n;
	struct type *t = d->ty->a;
	int before = diag_error_count();
	if (n > MF_MAX_CORE_VECTORS)
		error_at(d->sp, "CORE_VECTORS lists %u lines; there are at most MF_MAX_CORE_VECTORS = %d",
			 n, MF_MAX_CORE_VECTORS);
	for (uint32_t i = 0; i < n && i < MF_MAX_CORE_VECTORS; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		const char *a = text(p, sfield(e, t, "vector", NULL)), *b = text(p, sfield(e, t, "core1", NULL));
		int va = *a ? manifest_vector(m, a) : -1, vb = *b ? manifest_vector(m, b) : -1;
		if (va < ext || vb < ext)
			error_at(d->sp, "CORE_VECTORS[%u]: '%s' is no external interrupt of VECTORS",
				 i, va < ext ? a : b);
		for (uint32_t k = 0; k < i && va >= ext && vb >= ext; k++)
			if (m->core_vectors[k].vector == (uint32_t)va || m->core_vectors[k].core1 == (uint32_t)vb ||
			    m->core_vectors[k].core1 == (uint32_t)va || m->core_vectors[k].vector == (uint32_t)vb)
				error_at(d->sp, "CORE_VECTORS names a line twice ('%s' or '%s')", a, b);
		m->core_vectors[i].vector = va < 0 ? 0 : (uint32_t)va;
		m->core_vectors[i].core1 = vb < 0 ? 0 : (uint32_t)vb;
	}
	m->ncore_vectors = diag_error_count() == before ? (n > MF_MAX_CORE_VECTORS ? MF_MAX_CORE_VECTORS : n) : 0;
}

/* BLOCKS, then SIM_BLOCKS (docs/manifest.md §31, docs/sim_net.md §5):
 * blocks no silicon has, which the simulator's machine adds after the
 * part's own, read with the same checks. */
static void read_blocks_of(struct program *p, struct manifest *m, struct decl *d, const char *what);

static void read_blocks(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "BLOCKS"), *sd = item(m->mod, p, "SIM_BLOCKS");
	uint32_t n = 0;
	for (int k = 0; k < 2; k++) {
		struct decl *x = k ? sd : d;
		if (x && x->ty && x->ty->kind == TY_ARRAY && array_of(x->val))
			n += x->val->u.agg.n;
	}
	m->blocks = arena_alloc(&p->a, (n ? n : 1) * sizeof *m->blocks);
	if (d)
		read_blocks_of(p, m, d, "BLOCKS");
	if (sd)
		read_blocks_of(p, m, sd, "SIM_BLOCKS");
}

static void read_blocks_of(struct program *p, struct manifest *m, struct decl *d, const char *what)
{
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Block") || !array_of(d->val)) {
		error_at(d->sp, "%s is the device's %s, [Block; N]", what, strcmp(what, "BLOCKS") ?
			 "blocks only the simulator has" : "peripheral blocks");
		return;
	}
	uint32_t n = d->val->u.agg.n;
	struct type *t = d->ty->a, *pt = NULL;
	for (uint32_t i = 0; i < n; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		struct mf_block b;
		memset(&b, 0, sizeof b);
		b.model = text(p, sfield(e, t, "model", NULL));
		b.name = text(p, sfield(e, t, "name", NULL));
		b.base = (uint32_t)ifield(e, t, "base");
		b.size = (uint32_t)ifield(e, t, "size");
		b.cost = (uint8_t)ifield(e, t, "cost");
		b.wait = (uint8_t)ifield(e, t, "wait");
		const struct cval *pv = array_of(sfield(e, t, "params", &pt));
		struct type *et = pt && pt->a ? pt->a : NULL;
		for (uint32_t k = 0; pv && et && k < pv->u.agg.n; k++) {
			if (b.nparams == MF_MAX_PARAMS) {
				error_at(d->sp, "%s: '%s' has more than MF_MAX_PARAMS = %d parameters",
					 what, b.name, MF_MAX_PARAMS);
				break;
			}
			b.params[b.nparams].key = text(p, sfield(&pv->u.agg.e[k], et, "key", NULL));
			b.params[b.nparams++].value = (uint32_t)ifield(&pv->u.agg.e[k], et, "value");
		}
		if (!b.size || b.base < m->io_base || (uint64_t)b.base + b.size > m->io_end || !b.cost) {
			error_at(d->sp, "%s: '%s' at 0x%08X, %u bytes, cost %u: a block lies in the I/O "
				 "space 0x%08X..0x%08X and costs at least 1", what, b.name, b.base, b.size, b.cost,
				 m->io_base, m->io_end ? m->io_end - 1 : 0);
			continue;
		}
		int clash = 0;
		for (uint32_t k = 0; k < m->nblocks && !clash; k++)
			if (b.base < m->blocks[k].base + m->blocks[k].size &&
			    m->blocks[k].base < b.base + b.size) {
				error_at(d->sp, "%s: '%s' overlaps '%s'", what, b.name, m->blocks[k].name);
				clash = 1;
			}
		if (!clash)
			m->blocks[m->nblocks++] = b;
	}
}

/* The register declared at addr, or NULL (the table is sorted). */
static struct mf_reg *reg_at(const struct manifest *m, uint64_t addr, uint64_t n)
{
	uint32_t lo = 0, hi = m->nregs;
	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;
		struct mf_reg *r = &m->regs[mid];
		if ((uint64_t)r->addr + r->size <= addr)
			lo = mid + 1;
		else if (r->addr >= addr + n)
			hi = mid;
		else
			return r;
	}
	return NULL;
}

/* ATOMIC and ALIASES: the registers that have set, clear and xor
 * aliases, and where they are. Read after the registers. */
/* BOOT2 (§16.6): the second-stage loaders, [target] boot2 picking one by
 * name (the first by default); its bytes fill the flash from its start to
 * the vector table, and a CRC it carries must be right. */
static void read_boot2(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "BOOT2");
	const char *want = p->cfg.boot2[0] ? p->cfg.boot2 : NULL;
	if (!d) {
		if (want)
			error_plain("[target] boot2 = \"%s\", and the %s has no second-stage loader (no "
				    "BOOT2 in its manifest)", want, m->name);
		return;
	}
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Boot2") || !array_of(d->val) ||
	    !d->val->u.agg.n) {
		error_at(d->sp, "BOOT2 is the part's second-stage loaders, [Boot2; N], N at least 1");
		return;
	}
	if (!m->cortex.present) {
		error_at(d->sp, "BOOT2 needs CORTEX: the loader goes before the vector table");
		return;
	}
	struct type *t = d->ty->a;
	const struct cval *e = NULL;
	char names[256] = "";
	for (uint32_t i = 0; i < d->val->u.agg.n; i++) {
		const char *nm = text(p, sfield(&d->val->u.agg.e[i], t, "name", NULL));
		if ((!want && !i) || (want && !strcmp(want, nm)))
			e = &d->val->u.agg.e[i];
		snprintf(names + strlen(names), sizeof names - strlen(names), "%s\"%s\"", i ? ", " : "",
			 nm);
	}
	if (!e) {
		error_plain("[target] boot2 = \"%s\" is no second-stage loader of the %s; its BOOT2 has %s",
			    want, m->name, names);
		return;
	}
	struct mf_boot2 *b = &m->boot2;
	struct type *it = NULL;
	const struct cval *img = array_of(sfield(e, t, "image", &it));
	b->name = text(p, sfield(e, t, "name", NULL));
	b->code = (uint32_t)ifield(e, t, "code");
	b->load = (uint32_t)ifield(e, t, "load");
	b->crc = ifield(e, t, "crc") != 0;
	b->at = m->flash.start;
	b->size = img ? img->u.agg.n : 0;
	uint8_t *bytes = arena_alloc(&p->a, b->size + 1);
	for (uint32_t i = 0; i < b->size; i++)
		bytes[i] = (uint8_t)ival(&img->u.agg.e[i]);
	b->bytes = bytes;
	uint32_t room = m->cortex.vectors - m->flash.start;
	if (!b->size || m->cortex.vectors < m->flash.start || b->size > room) {
		error_at(d->sp, "BOOT2 '%s' is %u bytes; it goes at the start of flash, 0x%08X, and must "
			 "fit below the vector table at 0x%08X", b->name, b->size, m->flash.start,
			 m->cortex.vectors);
		return;
	}
	if (b->code > b->size || b->code % 2) {
		error_at(d->sp, "BOOT2 '%s': code is %u, not an even number of its %u bytes", b->name,
			 b->code, b->size);
		return;
	}
	int ram = 0;
	for (uint32_t i = 0; i < m->nregions; i++)
		ram |= m->regions[i].write && m->regions[i].exec && b->load >= m->regions[i].start &&
		       (uint64_t)b->load + b->size <= (uint64_t)m->regions[i].start + m->regions[i].size;
	if (!ram || b->load % 4) {
		error_at(d->sp, "BOOT2 '%s' is loaded at 0x%08X, which is no word-aligned place in an "
			 "executable RAM region of MEMORY for its %u bytes", b->name, b->load, b->size);
		return;
	}
	if (b->crc) {
		uint32_t want_crc = b->size >= 4 ? crc32_mpeg2(bytes, b->size - 4) : 0;
		uint32_t got = b->size >= 4 ? (uint32_t)bytes[b->size - 4] | (uint32_t)bytes[b->size - 3] << 8 |
			(uint32_t)bytes[b->size - 2] << 16 | (uint32_t)bytes[b->size - 1] << 24 : 0;
		if (b->size < 4 || got != want_crc) {
			error_at(d->sp, "BOOT2 '%s': its last four bytes, 0x%08X, are not the CRC-32 of the "
				 "others, 0x%08X, which the boot ROM checks", b->name, got, want_crc);
			return;
		}
	}
	b->present = 1;
}

/* UF2 (docs/flash.md §9): the part is flashed by copying a UF2 file. */
static void read_uf2(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "UF2");
	if (!d)
		return;
	if (!schema(d->ty, "Uf2")) {
		error_at(d->sp, "UF2 is how the part is flashed by copy, a Uf2");
		return;
	}
	struct mf_uf2 *u = &m->uf2;
	u->family = (uint32_t)ifield(d->val, d->ty, "family");
	u->board = text(p, sfield(d->val, d->ty, "board", NULL));
	u->volume = text(p, sfield(d->val, d->ty, "volume", NULL));
	if (!*u->board || !*u->volume || strchr(u->volume, '/')) {
		error_at(d->sp, "UF2 needs the drive's Board-ID and its volume name (no '/')");
		return;
	}
	u->present = 1;
}

/* SWD (§16.7, docs/flash.md §10): the part as a CMSIS-DAP probe reads it
 * and how its boot ROM's flash functions are called. */
static void read_swd(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "SWD");
	if (!d)
		return;
	if (!schema(d->ty, "Swd")) {
		error_at(d->sp, "SWD is how a debug probe reaches the part, a Swd");
		return;
	}
	struct mf_swd *s = &m->swd;
	struct type *t = d->ty, *st = NULL, *ft = NULL;
	s->dpidr = (uint32_t)ifield(d->val, t, "dpidr");
	s->targetid = (uint32_t)ifield(d->val, t, "targetid");
	s->targetsel = (uint32_t)ifield(d->val, t, "targetsel");
	s->ap = (uint32_t)ifield(d->val, t, "ap");
	s->rom_at = (uint32_t)ifield(d->val, t, "rom_at");
	s->table = (uint32_t)ifield(d->val, t, "table");
	s->flags = (uint32_t)ifield(d->val, t, "flags");
	s->scratch = (uint32_t)ifield(d->val, t, "scratch");
	s->sector = (uint32_t)ifield(d->val, t, "sector");
	s->block = (uint32_t)ifield(d->val, t, "block");
	s->block_cmd = (uint32_t)ifield(d->val, t, "block_cmd");
	s->rom_cpacr = (uint32_t)ifield(d->val, t, "rom_cpacr");
	const struct cval *mg = array_of(sfield(d->val, t, "rom_magic", NULL));
	const struct cval *su = array_of(sfield(d->val, t, "setup", &st));
	const struct cval *fn = array_of(sfield(d->val, t, "functions", &ft));
	uint32_t nm = mg ? mg->u.agg.n : 0, ns = su ? su->u.agg.n : 0, nf = fn ? fn->u.agg.n : 0;
	if (!nm || nm > sizeof s->magic || ns > MF_MAX_ROMCALLS || nf != 6) {
		error_at(d->sp, "SWD needs 1 to %zu bytes of rom_magic, at most MF_MAX_ROMCALLS = %d setup "
			 "calls and 6 functions (connect, exit XIP, erase, program, flush, enter XIP)",
			 sizeof s->magic, MF_MAX_ROMCALLS);
		return;
	}
	for (uint32_t i = 0; i < nm; i++)
		s->magic[i] = (uint8_t)ival(&mg->u.agg.e[i]);
	s->nmagic = nm;
	for (uint32_t i = 0; i < ns + nf; i++) {
		const struct cval *e = i < ns ? &su->u.agg.e[i] : &fn->u.agg.e[i - ns];
		const char *code = text(p, i < ns && st ? sfield(e, st->a, "code", NULL) : e);
		if (strlen(code) != 2) {
			error_at(d->sp, "SWD: a boot ROM function's code is two letters, not '%s'", code);
			return;
		}
		if (i < ns) {
			memcpy(s->setup[i].code, code, 3);
			s->setup[i].arg = st ? (uint32_t)ifield(e, st->a, "arg") : 0;
		} else {
			memcpy(s->functions[i - ns], code, 3);
		}
	}
	s->nsetup = ns;
	if (!s->sector || (s->sector & (s->sector - 1)) || s->sector < 256 || s->scratch % 4 ||
	    !memory_at(m, s->scratch, 8192)) {
		error_at(d->sp, "SWD: the sector is a power of two of at least 256 bytes, and scratch the "
			 "word-aligned start of 8 KB of SRAM");
		return;
	}
	s->present = 1;
}

/* PROTECT (§28): the memory protection unit. Its kind is one this
 * compiler knows, its regions 1 to MF_MAX_PROTECT, its granule a power of
 * two of at least 4 bytes, its ROM aligned to the granule. */
static const char *const protect_kinds[] = {"", "pmsav8", "pmsav6", "pmp", "pmp-napot"};

/* [security] mpu = "guard" against the unit (docs/security.md §2). */
static void check_guard(struct program *p, struct manifest *m)
{
	if (p->cfg.mpu != CFG_MPU_GUARD)
		return;
	if (m->protect.kind == MF_PROT_NONE)
		error_at(p->cfg.mpu_sp, "[security] mpu = \"guard\": the %s has no memory protection unit "
			 "(its manifest declares no PROTECT)", m->name);
	else if (m->protect.kind == MF_PROT_PMSAV6)
		error_at(p->cfg.mpu_sp, "[security] mpu = \"guard\": the %s's unit is ARMv6-M's MPU, on a core "
			 "with no MemManage fault, no fault address register and no stack limit: a guard hit "
			 "would be a HardFault that cannot name its region, one during exception entry a "
			 "lockup, and its regions are powers of two of at least %u bytes (docs/concept.md)",
			 m->name, m->protect.granule);
}

static void read_protect(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "PROTECT");
	if (!d) {
		check_guard(p, m);
		return;
	}
	if (!schema(d->ty, "Protect")) {
		error_at(d->sp, "PROTECT is the part's memory protection unit, a Protect");
		return;
	}
	struct mf_protect *t = &m->protect;
	const char *kind = text(p, sfield(d->val, d->ty, "kind", NULL));
	uint64_t regions = ifield(d->val, d->ty, "regions"), granule = ifield(d->val, d->ty, "granule");
	t->rom_start = (uint32_t)ifield(d->val, d->ty, "rom_start");
	t->rom_size = (uint32_t)ifield(d->val, d->ty, "rom_size");
	int k = 0;
	for (int i = 1; i < 5; i++)
		k = !strcmp(kind, protect_kinds[i]) ? i : k;
	if (!k) {
		error_at(d->sp, "PROTECT.kind is \"pmsav8\" (ARMv8-M's MPU), \"pmsav6\" (ARMv6-M's), \"pmp\" "
			 "(RISC-V's) or \"pmp-napot\" (RISC-V's without TOR), not \"%s\"", kind);
		return;
	}
	if (!regions || regions > MF_MAX_PROTECT) {
		error_at(d->sp, "PROTECT.regions is 1 to MF_MAX_PROTECT = %d, not %" PRIu64, MF_MAX_PROTECT,
			 regions);
		return;
	}
	if (granule < 4 || granule > 65536 || (granule & (granule - 1)) ||
	    t->rom_start % granule || t->rom_size % granule) {
		error_at(d->sp, "PROTECT.granule is a power of two from 4 to 65536 bytes, and the ROM starts "
			 "and ends on it");
		return;
	}
	t->regions = (uint8_t)regions;
	t->granule = (uint32_t)granule;
	t->kind = (uint8_t)k;
	check_guard(p, m);
}

/* EFUSE_TABLE (§29): the eFuse as the host reads it, for gyr fuse
 * (docs/esp.md §14). Every rule of §29 broken is an error at the constant;
 * the table is kept only when it holds them all. */
static const char *const efuse_kinds[] = {"bool", "uint", "parity", "purpose", "bytes", "mac"};

static const struct mf_efuse_field *efuse_named(const struct mf_efuse *t, const char *name)
{
	for (uint32_t i = 0; i < t->nfields; i++)
		if (!strcmp(t->fields[i].name, name))
			return &t->fields[i];
	return NULL;
}

static void read_efuse(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "EFUSE_TABLE");
	if (!d)
		return;
	if (!schema(d->ty, "Efuse")) {
		error_at(d->sp, "EFUSE_TABLE is the part's eFuse as the host reads it, an Efuse");
		return;
	}
	struct mf_efuse *t = arena_alloc(&p->a, sizeof *t);
	struct type *bt = NULL, *ft = NULL, *pt = NULL;
	const struct cval *bv = array_of(sfield(d->val, d->ty, "blocks", &bt));
	const struct cval *fv = array_of(sfield(d->val, d->ty, "fields", &ft));
	const struct cval *pv = array_of(sfield(d->val, d->ty, "purposes", &pt));
	int bad = 0;
	memset(t, 0, sizeof *t);
	t->base = (uint32_t)ifield(d->val, d->ty, "base");
	t->size = (uint32_t)ifield(d->val, d->ty, "size");
	bt = bt ? bt->a : NULL;
	ft = ft ? ft->a : NULL;
	uint32_t nb = bv ? bv->u.agg.n : 0, nf = fv ? fv->u.agg.n : 0, np = pv ? pv->u.agg.n : 0;
	if (!nb || nb > MF_MAX_EFUSE_BLOCKS || !bt) {
		error_at(d->sp, "EFUSE_TABLE has %u blocks; it has 1 to MF_MAX_EFUSE_BLOCKS = %d", nb,
			 MF_MAX_EFUSE_BLOCKS);
		return;
	}
	if (nf > MF_MAX_EFUSE_FIELDS || (nf && !ft)) {
		error_at(d->sp, "EFUSE_TABLE has %u fields, more than MF_MAX_EFUSE_FIELDS = %d", nf,
			 MF_MAX_EFUSE_FIELDS);
		return;
	}
	if (np > MF_MAX_EFUSE_PURPOSES) {
		error_at(d->sp, "EFUSE_TABLE has %u key purposes, more than MF_MAX_EFUSE_PURPOSES = %d", np,
			 MF_MAX_EFUSE_PURPOSES);
		return;
	}
	if (!t->size || t->size % 4 || t->base % 4 || (uint64_t)t->base + t->size > 0x100000000u) {
		error_at(d->sp, "EFUSE_TABLE.base 0x%08X and size 0x%X are a window of words", t->base,
			 t->size);
		bad = 1;
	}
	for (uint32_t i = 0; i < nb; i++) {
		const struct cval *e = &bv->u.agg.e[i];
		struct mf_efuse_block *b = &t->blocks[i];
		b->name = text(p, sfield(e, bt, "name", NULL));
		b->addr = (uint32_t)ifield(e, bt, "addr");
		uint64_t words = ifield(e, bt, "words");
		b->wr = (int8_t)ifield(e, bt, "wr");
		b->rd = (int8_t)ifield(e, bt, "rd");
		b->rs = (uint8_t)ifield(e, bt, "rs");
		if (!words || words > MF_EFUSE_WORDS || b->addr % 4 || b->addr < t->base ||
		    (uint64_t)b->addr + 4 * words > (uint64_t)t->base + t->size) {
			error_at(d->sp, "EFUSE_TABLE: block %s is 1 to %d words at 0x%08X, inside the window "
				 "0x%08X + 0x%X", b->name, MF_EFUSE_WORDS, b->addr, t->base, t->size);
			bad = 1;
		}
		b->words = (uint8_t)words;
		for (uint32_t j = 0; j < i; j++)
			if (!strcmp(t->blocks[j].name, b->name)) {
				error_at(d->sp, "EFUSE_TABLE: two blocks are named %s", b->name);
				bad = 1;
			}
	}
	t->nblocks = nb;
	t->fields = arena_alloc(&p->a, (nf ? nf : 1) * sizeof *t->fields);
	for (uint32_t i = 0; i < nf; i++) {
		const struct cval *e = &fv->u.agg.e[i];
		struct mf_efuse_field *f = &t->fields[i];
		const struct cval *dv = sfield(e, ft, "desc", NULL);
		const char *kind = text(p, sfield(e, ft, "kind", NULL));
		uint64_t block = ifield(e, ft, "block"), bit = ifield(e, ft, "bit"),
			 width = ifield(e, ft, "width");
		int k = -1;
		f->name = text(p, sfield(e, ft, "name", NULL));
		f->desc = text(p, dv);
		f->wr = (int8_t)ifield(e, ft, "wr");
		f->rd = (int8_t)ifield(e, ft, "rd");
		for (int j = 0; j < (int)(sizeof efuse_kinds / sizeof *efuse_kinds); j++)
			k = !strcmp(kind, efuse_kinds[j]) ? j : k;
		const char *why = NULL;
		if (k < 0)
			why = "its kind is none of bool, uint, parity, purpose, bytes, mac";
		else if (block >= nb)
			why = "its block is not in the table";
		else if (!width || width > 32u * MF_EFUSE_WORDS ||
			 bit + width > 32u * t->blocks[block].words)
			why = "it is not inside its block's words";
		else if (width > 32 && (bit % 8 || width % 8))
			why = "it is wider than 32 bits and not whole bytes";
		else if ((k == MF_EF_BOOL && width != 1) || (k == MF_EF_MAC && width != 48) ||
			 (k == MF_EF_PURPOSE && width != 4) || (k == MF_EF_BYTES && width % 8))
			why = "its width is not its kind's (bool 1, purpose 4, mac 48, bytes whole bytes)";
		else if (k != MF_EF_BYTES && k != MF_EF_MAC && width > 32)
			why = "a number of more than 32 bits is bytes";
		else if (dv && dv->kind == CV_ARRAY && dv->u.agg.n > 127)
			why = "its description is longer than 127 bytes";
		else if (f->wr < -1 || f->rd < -1)
			why = "a protect bit is below -1";
		if (why) {
			error_at(d->sp, "EFUSE_TABLE: field %s: %s", f->name, why);
			bad = 1;
		}
		f->kind = (uint8_t)(k < 0 ? 0 : k);
		f->block = (uint8_t)block;
		f->bit = (uint16_t)bit;
		f->width = (uint16_t)width;
		for (uint32_t j = 0; j < i; j++)
			if (!strcmp(t->fields[j].name, f->name)) {
				error_at(d->sp, "EFUSE_TABLE: two fields are named %s", f->name);
				bad = 1;
			}
	}
	t->nfields = nf;
	for (uint32_t i = 0; i < np; i++)
		t->purposes[i] = text(p, &pv->u.agg.e[i]);
	t->npurposes = np;
	/* the protect bits against WR_DIS and RD_DIS */
	const struct mf_efuse_field *wd = efuse_named(t, "WR_DIS"), *rdf = efuse_named(t, "RD_DIS");
	int wmax = wd && !wd->block ? wd->width : 0, rmax = rdf && !rdf->block ? rdf->width : 0;
	for (uint32_t i = 0; i < nb + nf; i++) {
		const char *name = i < nb ? t->blocks[i].name : t->fields[i - nb].name;
		int wr = i < nb ? t->blocks[i].wr : t->fields[i - nb].wr;
		int rd = i < nb ? t->blocks[i].rd : t->fields[i - nb].rd;
		if (wr >= wmax || rd >= rmax) {
			error_at(d->sp, "EFUSE_TABLE: %s %s's %s bit %d is not a bit of block 0's %s field (%d "
				 "bits)", i < nb ? "block" : "field", name, wr >= wmax ? "WR_DIS" : "RD_DIS",
				 wr >= wmax ? wr : rd, wr >= wmax ? "WR_DIS" : "RD_DIS", wr >= wmax ? wmax : rmax);
			bad = 1;
		}
	}
	if (!bad)
		m->efuse = t;
}

/* IMAGE_DEF (§20.2): the block a boot ROM requires near the image's start.
 * Checked as the RP2350's boot ROM parses a block (datasheet §5.9.3): the
 * start marker, items of 1- or 2-byte sizes in words up to the LAST item
 * whose size is the other items' words, the link word, the end marker. */
static void read_imagedef(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "IMAGE_DEF");
	if (!d)
		return;
	if (!schema(d->ty, "ImageDef")) {
		error_at(d->sp, "IMAGE_DEF is the image's metadata block for the boot ROM, an ImageDef");
		return;
	}
	if (!m->cortex.present && !rv32_arch(m)) {
		error_at(d->sp, "IMAGE_DEF needs CORTEX or RISCV: the block goes after the vector table "
			 "(after the startup on a RISC-V part, docs/toolchain.md)");
		return;
	}
	struct mf_imagedef *b = &m->imagedef;
	const struct cval *w = array_of(sfield(d->val, d->ty, "words", NULL));
	b->within = (uint32_t)ifield(d->val, d->ty, "within");
	uint32_t n = w ? w->u.agg.n : 0;
	if (n > MF_MAX_IMAGEDEF) {
		error_at(d->sp, "IMAGE_DEF has %u words, more than MF_MAX_IMAGEDEF = %d", n, MF_MAX_IMAGEDEF);
		return;
	}
	for (uint32_t i = 0; i < n; i++)
		b->words[i] = (uint32_t)ival(&w->u.agg.e[i]);
	b->nwords = n;
	/* the block's shape: start marker, items, LAST, link, end marker */
	const char *why = NULL;
	uint32_t at = 1, items = 0;
	if (n < 5 || b->words[0] != 0xFFFFDED3u || b->words[n - 1] != 0xAB123579u)
		why = "it starts with 0xffffded3 and ends with 0xab123579, around at least one item";
	while (!why) {
		if (at >= n - 2) {
			why = "it has no LAST item (0x7f with the 2-byte size flag, 0xff)";
			break;
		}
		uint32_t h = b->words[at], ty = h & 0x7F, big = h & 0x80;
		uint32_t size = big ? (h >> 8) & 0xFFFF : (h >> 8) & 0xFF;
		if (ty == 0x7F && big) {
			if (size != items)
				why = "its LAST item's size is not the words of the items before it";
			else if (at + 3 != n)
				why = "the LAST item is not followed by the link word and the end marker";
			break;
		}
		if (!size) {
			why = "an item has size 0";
			break;
		}
		items += size;
		at += size;
	}
	if (why) {
		error_at(d->sp, "IMAGE_DEF is no metadata block the boot ROM accepts: %s", why);
		return;
	}
	if (!b->within || (b->within & 3)) {
		error_at(d->sp, "IMAGE_DEF.within is the bytes from the image's start the boot ROM searches, a "
			 "multiple of 4");
		return;
	}
	b->present = 1;
}

static void read_aliases(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "ATOMIC");
	if (d && (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Atomic") ||
		  !array_of(d->val))) {
		error_at(d->sp, "ATOMIC is the ranges of peripheral space with atomic aliases, "
			 "[Atomic; N]");
		d = NULL;
	}
	for (uint32_t i = 0; d && i < d->val->u.agg.n; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		struct type *t = d->ty->a;
		uint64_t start = ifield(e, t, "start"), end = ifield(e, t, "end");
		uint32_t off[3] = {(uint32_t)ifield(e, t, "set"), (uint32_t)ifield(e, t, "clear"),
				   (uint32_t)ifield(e, t, "xor")};
		static const char *const kind[3] = {"set", "clear", "xor"};
		if (start >= end || start < m->io_base || end > m->io_end || !off[0] || !off[1] ||
		    !off[2]) {
			error_at(d->sp, "ATOMIC[%u]: 0x%08" PRIX64 "..0x%08" PRIX64 " is no range of the I/O "
				 "space with three alias offsets", i, start, end);
			continue;
		}
		if (m->natomic == MF_MAX_PARAMS) {
			error_at(d->sp, "ATOMIC lists more than MF_MAX_PARAMS = %d ranges", MF_MAX_PARAMS);
			break;
		}
		m->atomic[m->natomic].start = (uint32_t)start, m->atomic[m->natomic].end = (uint32_t)end;
		m->atomic[m->natomic].set = off[0], m->atomic[m->natomic].clr = off[1];
		m->atomic[m->natomic++].xor = off[2];
		for (uint32_t k = 0; k < m->nregs; k++) {
			struct mf_reg *r = &m->regs[k];
			if (r->addr < start || r->addr >= end)
				continue;
			uint32_t *slot[3] = {&r->set, &r->clr, &r->xor};
			for (int j = 0; j < 3; j++) {
				const struct mf_reg *o = reg_at(m, (uint64_t)r->addr + off[j], r->size);
				if (o) {
					error_at(o->decl->sp, "register '%s' at 0x%08X lies where the %s alias "
						 "of '%s' is (0x%08X + 0x%X, ATOMIC)", o->name, o->addr, kind[j],
						 r->name, r->addr, off[j]);
					continue;
				}
				*slot[j] = r->addr + off[j];
			}
		}
	}
	if ((d = item(m->mod, p, "ALIASES")) == NULL)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Alias") || !array_of(d->val)) {
		error_at(d->sp, "ALIASES is the registers whose set, clear and xor are registers of "
			 "their own, [Alias; N]");
		return;
	}
	for (uint32_t i = 0; i < d->val->u.agg.n; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		struct type *t = d->ty->a;
		const struct mf_reg *r = named_reg(p, m, d, e, t, "reg", "");
		const struct mf_reg *a[3] = {named_reg(p, m, d, e, t, "set", ""),
					     named_reg(p, m, d, e, t, "clear", ""),
					     named_reg(p, m, d, e, t, "xor", "")};
		if (!r || !a[0] || !a[1] || !a[2])
			continue;
		struct mf_reg *w = reg_at(m, r->addr, r->size);
		if (w->set) {
			error_at(d->sp, "ALIASES: '%s' has atomic aliases already (ATOMIC)", r->name);
			continue;
		}
		w->set = a[0]->addr, w->clr = a[1]->addr, w->xor = a[2]->addr;
	}
}

/* ---- the capability set (§17) ------------------------------------------- */

static void read_caps(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "CAPS");
	if (!d)
		return;
	if (!schema(d->ty, "Caps")) {
		error_at(d->sp, "CAPS is the device's capability set, a Caps");
		return;
	}
	struct type *t = d->ty;
	struct mf_caps *c = &m->caps;
	c->softfloat = ifield(d->val, t, "softfloat") != 0;
	c->softfloat64 = ifield(d->val, t, "softfloat64") != 0;
	c->fpu32 = ifield(d->val, t, "fpu32") != 0;
	c->fpu64 = ifield(d->val, t, "fpu64") != 0;
	c->exact_timing = ifield(d->val, t, "exact_timing") != 0;
	c->datastacks = ifield(d->val, t, "datastacks") != 0;
	c->dma = ifield(d->val, t, "dma") != 0;
	c->radio = ifield(d->val, t, "radio") != 0;
	c->usb = ifield(d->val, t, "usb") != 0;
	c->cores = (uint8_t)ifield(d->val, t, "cores");
	c->programs = text(p, sfield(d->val, t, "programs", NULL));
	int before = diag_error_count();
	/* doc.pdf's table says what each needs */
	if (c->softfloat && m->flash.size < 8192)
		error_at(d->sp, "CAPS.softfloat needs 8 KB of flash for the soft f32 routines; %s has "
			 "%u bytes", m->name, m->flash.size);
	if (c->softfloat64 && (!c->softfloat || m->flash.size < 32768))
		error_at(d->sp, "CAPS.softfloat64 needs softfloat and 32 KB of flash");
	if (c->fpu64 && !c->fpu32)
		error_at(d->sp, "CAPS.fpu64 needs fpu32");
	if (c->datastacks && m->sram.size < 1024)
		error_at(d->sp, "CAPS.datastacks needs 1 KB of RAM to spare; %s has %u bytes", m->name,
			 m->sram.size);
	if (c->cores < 1)
		error_at(d->sp, "CAPS.cores is at least 1");
	if (m->cortex.present && m->cortex.nstacks != c->cores)
		error_at(d->sp, "CAPS.cores is %u, and CORTEX.stacks gives %u initial stacks", c->cores,
			 m->cortex.nstacks);
	/* the tiers are presets of the set (docs/deps.md §7) */
	c->tier = deps_tier(m);
	c->present = diag_error_count() == before;
}

/* XOSC and PLL_SYS: the crystal and the PLL settings that make DEVICE.clock. */
static void read_clock(struct program *p, struct manifest *m)
{
	struct decl *x = item(m->mod, p, "XOSC"), *d = item(m->mod, p, "PLL_SYS");
	if (x)
		m->xosc_hz = ival(x->val);
	if (!d)
		return;
	if (!schema(d->ty, "Pll") || !m->xosc_hz) {
		error_at(d->sp, "PLL_SYS is the system PLL's settings, a Pll, from the crystal XOSC");
		return;
	}
	m->pll.refdiv = (uint32_t)ifield(d->val, d->ty, "refdiv");
	m->pll.fbdiv = (uint32_t)ifield(d->val, d->ty, "fbdiv");
	m->pll.postdiv1 = (uint32_t)ifield(d->val, d->ty, "postdiv1");
	m->pll.postdiv2 = (uint32_t)ifield(d->val, d->ty, "postdiv2");
	uint64_t div = (uint64_t)m->pll.refdiv * m->pll.postdiv1 * m->pll.postdiv2;
	uint64_t out = div ? m->xosc_hz * m->pll.fbdiv / div : 0;
	if (!div || out * div != m->xosc_hz * m->pll.fbdiv || out != m->clock_hz)
		error_at(d->sp, "PLL_SYS (refdiv %u, fbdiv %u, postdiv %u and %u) makes %" PRIu64 " Hz of "
			 "the %" PRIu64 " Hz crystal, and DEVICE.clock is %" PRIu64 " Hz", m->pll.refdiv,
			 m->pll.fbdiv, m->pll.postdiv1, m->pll.postdiv2, out, m->xosc_hz, m->clock_hz);
}

/* ==== RISC-V parts, named cores, mirrors and power modes ========================
 * docs/manifest.md §24-§26 (Phase 3 tasks 48 and 56): RISCV and IRQ_MATRIX
 * (read_riscv), IRQ_ENABLES and RESET (read_rvhal), CORES (read_cores),
 * MIRRORS (read_mirrors), POWER (read_power), RADIO (read_radio, §17), and
 * their part of the dump (print_riscv, print_power). */

/* An ISA string (§24.1): rv32, then i or e, then the letters m, a, c in
 * that order, then any of _zba _zbb _zbs _zbkb, which come together. 0,
 * or -1 with what is wrong in why. */
static int isa_parse(const char *s, struct mf_isa *isa, const char **why)
{
	const char *t = s;
	memset(isa, 0, sizeof *isa);
	isa->text = s;
	*why = "it starts with rv32i or rv32e";
	if (strncmp(t, "rv32", 4) || (t[4] != 'i' && t[4] != 'e'))
		return -1;
	isa->e = t[4] == 'e';
	isa->registers = isa->e ? 16 : 32;
	t += 5;
	if (*t == 'm')
		isa->m = 1, t++;
	if (*t == 'a')
		isa->a = 1, t++;
	if (*t == 'c')
		isa->c = 1, t++;
	*why = "after rv32i or rv32e come the letters m, a, c in that order, then _zba_zbb_zbs_zbkb";
	unsigned zb = 0;
	static const char *const z[] = {"_zba", "_zbb", "_zbs", "_zbkb"};
	while (*t == '_') {
		size_t k = 0, len = strcspn(t + 1, "_") + 1;
		while (k < 4 && (strlen(z[k]) != len || strncmp(t, z[k], len)))
			k++;
		if (k == 4 || (zb >> k & 1))
			return -1;
		zb |= 1u << k;
		t += len;
	}
	if (*t)
		return -1;
	*why = "the bit manipulation extensions come together: _zba_zbb_zbs_zbkb or none";
	if (zb && zb != 15)
		return -1;
	isa->zb = zb != 0;
	return 0;
}

/* atomics (§24.1): "masked" or "native", which needs the A extension. */
static void isa_atomics(const struct decl *d, const char *what, struct mf_isa *isa, const char *atomics)
{
	if (!strcmp(atomics, "masked"))
		isa->masked = 1;
	else if (strcmp(atomics, "native"))
		error_at(d->sp, "%s.atomics is \"masked\" or \"native\", not \"%s\"", what, atomics);
	else if (!isa->a)
		error_at(d->sp, "%s.atomics is \"native\", and %s has no A extension: write \"masked\" "
			 "(Atomic<T> masks interrupts)", what, isa->text);
}

/* The index of MEMORY's region name, or -1. */
static int region_named(const struct manifest *m, const char *name)
{
	for (uint32_t i = 0; i < m->nregions; i++)
		if (!strcmp(m->regions[i].name, name))
			return (int)i;
	return -1;
}

static void read_riscv(struct program *p, struct manifest *m, struct decl *dev)
{
	struct decl *d = item(m->mod, p, "RISCV");
	int rv = m->arch && !strncmp(m->arch, "Rv32", 4);
	if (!d) {
		if (rv)
			error_at(dev->sp, "%s is an %s part, which declares RISCV: Riscv, its core's facts "
				 "(docs/toolchain.md)", m->name, m->arch);
		return;
	}
	if (!schema(d->ty, "Riscv")) {
		error_at(d->sp, "RISCV is the device's RISC-V core, a Riscv");
		return;
	}
	if (!rv) {
		error_at(d->sp, "%s declares RISCV, and its arch is %s, no RISC-V", m->name, m->arch);
		return;
	}
	struct mf_riscv *r = &m->riscv;
	struct type *t = d->ty;
	int before = diag_error_count();
	const char *why;
	if (isa_parse(text(p, sfield(d->val, t, "isa", NULL)), &r->isa, &why) != 0)
		error_at(d->sp, "RISCV.isa \"%s\" is no ISA string: %s", r->isa.text, why);
	else
		isa_atomics(d, "RISCV", &r->isa, text(p, sfield(d->val, t, "atomics", NULL)));
	r->irqc = text(p, sfield(d->val, t, "irqc", NULL));
	r->lines = (uint8_t)ifield(d->val, t, "lines");
	r->vector_align = (uint32_t)ifield(d->val, t, "vector_align");
	r->boot = (uint32_t)ifield(d->val, t, "boot");
	r->stack = (uint32_t)ifield(d->val, t, "stack");
	r->timing = text(p, sfield(d->val, t, "timing", NULL));
	if (strcmp(r->irqc, "c3") && strcmp(r->irqc, "xh3irq") && strcmp(r->irqc, "none"))
		error_at(d->sp, "RISCV.irqc is \"c3\", \"xh3irq\" or \"none\", not \"%s\"", r->irqc);
	if (strcmp(r->timing, "c3") && strcmp(r->timing, "hazard3"))
		error_at(d->sp, "RISCV.timing is \"c3\" or \"hazard3\", not \"%s\"", r->timing);
	if (r->vector_align < 4 || (r->vector_align & (r->vector_align - 1)))
		error_at(d->sp, "RISCV.vector_align %u is no power of two of at least 4", r->vector_align);
	if (r->lines > 31)
		error_at(d->sp, "RISCV.lines is %u; mcause numbers at most 31 CPU interrupt lines", r->lines);
	int bx = 0, sx = 0;
	for (uint32_t i = 0; i < m->nregions; i++) {
		const struct mf_region *g = &m->regions[i];
		bx |= g->exec && r->boot >= g->start && r->boot < (uint64_t)g->start + g->size;
		sx |= g->write && r->stack > g->start && r->stack <= (uint64_t)g->start + g->size;
	}
	if (!bx || (r->boot & 1))
		error_at(d->sp, "RISCV.boot 0x%08X is no even address in an executable region of MEMORY",
			 r->boot);
	if (!sx || (r->stack & 15))
		error_at(d->sp, "RISCV.stack 0x%08X is no 16-byte aligned stack top in a RAM region of "
			 "MEMORY", r->stack);
	if (m->nvectors && strcmp(m->vectors[0], "RESET"))
		error_at(d->sp, "VECTORS[0] of a RISC-V part is \"RESET\"; VECTORS[1 + n] is interrupt "
			 "source n");
	r->present = diag_error_count() == before;
	/* IRQ_MATRIX (§24.3) */
	struct decl *x = item(m->mod, p, "IRQ_MATRIX");
	if (!x)
		return;
	if (!schema(x->ty, "IrqMatrix") || strcmp(r->irqc, "c3")) {
		error_at(x->sp, "IRQ_MATRIX is the interrupt matrix's registers, an IrqMatrix, of a part "
			 "whose RISCV.irqc is \"c3\"");
		return;
	}
	static const char *const f[] = {"map", "enable", "kind", "clear", "priority", "threshold"};
	uint32_t *at[] = {&r->mx_map, &r->mx_enable, &r->mx_kind, &r->mx_clear, &r->mx_priority,
			  &r->mx_threshold};
	for (int k = 0; k < 6; k++) {
		*at[k] = (uint32_t)ifield(x->val, x->ty, f[k]);
		if ((*at[k] & 3) || *at[k] < m->io_base || *at[k] >= m->io_end)
			error_at(x->sp, "IRQ_MATRIX.%s 0x%08X is no word in the I/O space of %s", f[k], *at[k],
				 m->name);
	}
	r->matrix = 1;
}

/* LAUNCH (§24.10, Phase 3 task 49): how a RISC-V part with more than one
 * core starts the others, and each core's initial sp, as CORTEX.launch
 * and CORTEX.stacks say it of a Cortex-M part. */
static void read_launch(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "LAUNCH");
	if (!d)
		return;
	if (!schema(d->ty, "Launch") || !m->riscv.present) {
		error_at(d->sp, "LAUNCH is a RISC-V part's start method and its cores' stacks, a Launch, "
			 "beside RISCV (a Cortex-M part says them in CORTEX)");
		return;
	}
	struct mf_launch *l = &m->rvlaunch;
	l->method = text(p, sfield(d->val, d->ty, "method", NULL));
	const struct cval *sv = array_of(sfield(d->val, d->ty, "stacks", NULL));
	uint32_t n = sv ? sv->u.agg.n : 0;
	if (strcmp(l->method, "sio-fifo"))
		error_at(d->sp, "LAUNCH.method is \"sio-fifo\", not \"%s\"", l->method);
	if (n > MF_MAX_STACKS) {
		error_at(d->sp, "LAUNCH.stacks lists %u stacks; there are at most MF_MAX_STACKS = %d", n,
			 MF_MAX_STACKS);
		return;
	}
	for (uint32_t k = 0; k < n; k++) {
		uint32_t top = (uint32_t)ival(&sv->u.agg.e[k]);
		int ok = 0;
		for (uint32_t i = 0; i < m->nregions; i++)
			ok |= m->regions[i].write && top > m->regions[i].start &&
			      top <= (uint64_t)m->regions[i].start + m->regions[i].size;
		if (!ok || (top & 15))
			error_at(d->sp, "LAUNCH.stacks[%u] 0x%08X is no 16-byte aligned stack top in a RAM "
				 "region of MEMORY", k, top);
		l->stacks[k] = top;
	}
	l->nstacks = n;
	if (n && l->stacks[0] != m->riscv.stack)
		error_at(d->sp, "LAUNCH.stacks[0] 0x%08X is core 0's, which RISCV.stack says is 0x%08X",
			 l->stacks[0], m->riscv.stack);
	if (m->caps.present && n != m->caps.cores)
		error_at(d->sp, "LAUNCH.stacks gives %u stacks for the %u cores of CAPS.cores", n,
			 m->caps.cores);
}

/* MIRRORS (§24.2): a region that is another's bytes again. */
static void read_mirrors(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "MIRRORS");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Mirror") || !array_of(d->val)) {
		error_at(d->sp, "MIRRORS is the regions that are another's bytes again, [Mirror; N]");
		return;
	}
	struct type *t = d->ty->a;
	for (uint32_t i = 0; i < d->val->u.agg.n; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		const char *rn = text(p, sfield(e, t, "region", NULL)), *on = text(p, sfield(e, t, "of", NULL));
		int r = region_named(m, rn), o = region_named(m, on);
		if (r < 0 || o < 0)
			error_at(d->sp, "MIRRORS names '%s', which is no region of MEMORY", r < 0 ? rn : on);
		else if (r == o || m->regions[o].mirror || m->regions[r].mirror)
			error_at(d->sp, "MIRRORS: '%s' is the bytes of '%s' again, and %s", rn, on,
				 r == o ? "a region is no mirror of itself"
				 : m->regions[r].mirror ? "it is a mirror already"
				 : "that region is itself a mirror: name the one that holds the bytes");
		else if (m->regions[r].size != m->regions[o].size)
			error_at(d->sp, "MIRRORS: '%s' has %u bytes and '%s' %u; a mirror is as large as "
				 "what it mirrors", rn, m->regions[r].size, on, m->regions[o].size);
		else
			m->regions[r].mirror = (uint8_t)(o + 1);
	}
}

/* MASK_ROM (§30, Phase 3 task 60): the mask ROM's ELF file, which the
 * simulator loads at the regions named (docs/sim_esp.md §14). */
static void read_maskrom(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "MASK_ROM");
	if (!d)
		return;
	if (!schema(d->ty, "MaskRom")) {
		error_at(d->sp, "MASK_ROM is the part's mask ROM as the simulator loads it, a MaskRom");
		return;
	}
	struct mf_maskrom *r = &m->maskrom;
	int before = diag_error_count();
	r->file = text(p, sfield(d->val, d->ty, "file", NULL));
	const char *sha = text(p, sfield(d->val, d->ty, "sha256", NULL));
	if (!r->file[0] || strchr(r->file, '/') || strlen(r->file) > MF_MAX_ROM_FILE)
		error_at(d->sp, "MASK_ROM.file '%s' is a file's name, 1 to MF_MAX_ROM_FILE = %d bytes and "
			 "no directory", r->file, MF_MAX_ROM_FILE);
	int hex = strlen(sha) == 64;
	for (int k = 0; hex && k < 64; k++)
		hex = (sha[k] >= '0' && sha[k] <= '9') || (sha[k] >= 'a' && sha[k] <= 'f');
	if (!hex)
		error_at(d->sp, "MASK_ROM.sha256 '%s' is 64 lower-case hexadecimal digits", sha);
	for (int k = 0; hex && k < 32; k++) {
		unsigned v;
		sscanf(sha + 2 * k, "%2x", &v);
		r->sha256[k] = (uint8_t)v;
	}
	const struct cval *rv = array_of(sfield(d->val, d->ty, "regions", NULL));
	uint32_t n = rv ? rv->u.agg.n : 0;
	if (!n)
		error_at(d->sp, "MASK_ROM.regions names no region of MEMORY");
	for (uint32_t k = 0; k < n; k++) {
		const char *name = text(p, &rv->u.agg.e[k]);
		int g = region_named(m, name);
		if (g < 0 || g >= 32 || m->regions[g].write || m->regions[g].mirror)
			error_at(d->sp, "MASK_ROM.regions names '%s', which is %s", name,
				 g < 0 ? "no region of MEMORY" : g >= 32 ? "past MEMORY's first 32 regions"
				 : m->regions[g].write ? "writable, not a ROM"
				 : "a mirror: name the region that holds the bytes");
		else
			r->regions |= 1u << g;
	}
	for (uint32_t g = 0; g < m->nregions && g < 32; g++)
		if (m->regions[g].mirror && (r->regions >> (m->regions[g].mirror - 1) & 1))
			r->regions |= 1u << g;
	r->present = diag_error_count() == before;
}

/* Is name an identifier a core block can write (`core lp`)? */
static int core_name_ok(const char *s)
{
	if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '_'))
		return 0;
	for (; *s; s++)
		if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '_' ||
		      (*s >= '0' && *s <= '9')))
			return 0;
	return 1;
}

/* CORES (§25): the cores of a part whose cores differ, the one the image
 * starts on first. Read after MEMORY, BLOCKS, RISCV and CAPS. */
static void read_cores(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "CORES");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "Core") || !array_of(d->val)) {
		error_at(d->sp, "CORES is the part's cores, each on its own, [Core; N]");
		return;
	}
	uint32_t n = d->val->u.agg.n;
	struct type *t = d->ty->a, *ft = NULL;
	int before = diag_error_count();
	if (n < 1 || n > MF_MAX_CORES) {
		error_at(d->sp, "CORES lists %u cores; a part has 1 to MF_MAX_CORES = %d", n, MF_MAX_CORES);
		return;
	}
	if (m->caps.present && m->caps.cores != n)
		error_at(d->sp, "CORES lists %u cores, and CAPS.cores is %u", n, m->caps.cores);
	const char *boots[MF_MAX_CORES];
	for (uint32_t i = 0; i < n; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		struct mf_core *c = &m->cores[i];
		const char *why;
		memset(c, 0, sizeof *c);
		c->name = text(p, sfield(e, t, "name", NULL));
		if (!core_name_ok(c->name))
			error_at(d->sp, "CORES[%u] is named \"%s\"; a core's name is an identifier, as "
				 "`core NAME { }` writes it", i, c->name);
		for (uint32_t j = 0; j < i; j++)
			if (!strcmp(m->cores[j].name, c->name))
				error_at(d->sp, "CORES names two cores '%s'", c->name);
		if (isa_parse(text(p, sfield(e, t, "isa", NULL)), &c->isa, &why) != 0)
			error_at(d->sp, "CORES: core %s's isa \"%s\" is no ISA string: %s", c->name,
				 c->isa.text, why);
		else
			isa_atomics(d, c->name, &c->isa, text(p, sfield(e, t, "atomics", NULL)));
		c->clock_hz = ifield(e, t, "clock");
		if (!c->clock_hz)
			error_at(d->sp, "CORES: core %s has no clock", c->name);
		const char *ram = text(p, sfield(e, t, "ram", NULL)), *code = text(p, sfield(e, t, "code", NULL));
		int ri = region_named(m, ram), ci = region_named(m, code);
		if (ri < 0 || !m->regions[ri].write)
			error_at(d->sp, "CORES: core %s's ram '%s' is no writable region of MEMORY", c->name, ram);
		if (ci < 0 || !m->regions[ci].exec)
			error_at(d->sp, "CORES: core %s's code '%s' is no executable region of MEMORY", c->name,
				 code);
		c->ram = ri < 0 ? 0 : (uint32_t)ri;
		c->code = ci < 0 ? 0 : (uint32_t)ci;
		const struct cval *rs = array_of(sfield(e, t, "reaches", &ft));
		for (uint32_t k = 0; rs && k < rs->u.agg.n; k++) {
			const char *rn = text(p, &rs->u.agg.e[k]);
			int g = region_named(m, rn);
			if (g < 0)
				error_at(d->sp, "CORES: core %s reaches '%s', which is no region of MEMORY",
					 c->name, rn);
			else
				c->reaches |= (uint64_t)1 << g;
		}
		if (ri >= 0 && ci >= 0 && (!(c->reaches >> ri & 1) || !(c->reaches >> ci & 1)))
			error_at(d->sp, "CORES: core %s does not reach its own %s '%s'; reaches lists every "
				 "region the core can address", c->name, !(c->reaches >> ri & 1) ? "ram" : "code",
				 !(c->reaches >> ri & 1) ? ram : code);
		c->vectors = (uint32_t)ifield(e, t, "vectors");
		boots[i] = text(p, sfield(e, t, "boot", NULL));
		c->via = text(p, sfield(e, t, "via", NULL));
		c->tier = (uint8_t)ifield(e, t, "tier");
		if (c->tier > 3)
			error_at(d->sp, "CORES: core %s's tier is %u; the presets are 0 to 3", c->name, c->tier);
		else if (m->caps.present && c->tier > m->caps.tier)
			error_at(d->sp, "CORES: core %s is compiled under tier %u, and the %s is tier %u by "
				 "its CAPS", c->name, c->tier, m->name, m->caps.tier);
		const struct cval *ex = sfield(e, t, "exec", NULL);
		c->exec_full = ex && ex->kind == CV_ENUM && ex->tag == 1;
		const struct cval *ps = array_of(sfield(e, t, "peripherals", &ft));
		for (uint32_t k = 0; ps && k < ps->u.agg.n; k++) {
			const char *pn = text(p, &ps->u.agg.e[k]);
			uint32_t b = 0;
			while (b < m->nblocks && strcmp(m->blocks[b].name, pn))
				b++;
			int taken = 0;
			for (uint32_t j = 0; j <= i; j++)
				for (uint32_t q = 0; q < m->cores[j].nperipherals; q++)
					taken |= !strcmp(m->cores[j].peripherals[q], pn);
			if (b == m->nblocks)
				error_at(d->sp, "CORES: core %s's peripheral '%s' is no block of BLOCKS", c->name, pn);
			else if (taken)
				error_at(d->sp, "CORES: the block '%s' is given to two cores; a peripheral a core "
					 "lists is that core's alone", pn);
			else if (c->nperipherals == MF_MAX_CORE_PERIPHS)
				error_at(d->sp, "CORES: core %s lists more than MF_MAX_CORE_PERIPHS = %d "
					 "peripherals", c->name, MF_MAX_CORE_PERIPHS);
			else
				c->peripherals[c->nperipherals++] = pn;
		}
	}
	/* how each starts: the first at reset, the others at reset or loaded by
	 * a core that itself starts at reset */
	for (uint32_t i = 0; i < n; i++) {
		struct mf_core *c = &m->cores[i];
		c->loaded_by = -1;
		if (!strcmp(boots[i], "reset")) {
			if (*c->via)
				error_at(d->sp, "CORES: core %s starts at reset, so nothing starts it: its via "
					 "is \"\", not \"%s\"", c->name, c->via);
			continue;
		}
		size_t len = strlen(boots[i]);
		int by = -1;
		if (len > 11 && !strncmp(boots[i], "loaded_by(", 10) && boots[i][len - 1] == ')')
			for (uint32_t j = 0; j < n; j++)
				if (strlen(m->cores[j].name) == len - 11 &&
				    !strncmp(m->cores[j].name, boots[i] + 10, len - 11))
					by = (int)j;
		if (by < 0 || by == (int)i)
			error_at(d->sp, "CORES: core %s's boot is \"reset\" or \"loaded_by(NAME)\" with "
				 "another core's name, not \"%s\"", c->name, boots[i]);
		else if (i == 0)
			error_at(d->sp, "CORES: core %s is the first, the one the image starts on: its boot "
				 "is \"reset\"", c->name);
		else if (strcmp(boots[by], "reset"))
			error_at(d->sp, "CORES: core %s is loaded by core %s, which does not start at reset",
				 c->name, m->cores[by].name);
		else if (!*c->via)
			error_at(d->sp, "CORES: core %s is loaded by core %s; via says what starts it "
				 "(\"PMU\")", c->name, m->cores[by].name);
		else if (!(m->cores[by].reaches >> c->code & 1))
			error_at(d->sp, "CORES: core %s loads core %s, and does not reach its code region "
				 "'%s'", m->cores[by].name, c->name, m->regions[c->code].name);
		else
			c->loaded_by = by;
	}
	if (m->riscv.present && diag_error_count() == before &&
	    strcmp(m->cores[0].isa.text, m->riscv.isa.text))
		error_at(d->sp, "CORES: core %s, the first, is %s, and RISCV, the core the image starts "
			 "on, is %s", m->cores[0].name, m->cores[0].isa.text, m->riscv.isa.text);
	if (diag_error_count() == before)
		m->ncores = n;
}

/* POWER (§26): what each sleep mode keeps, and whether waking from it is
 * a reset. Read after SLEEP and MEMORY. */
static void read_power(struct program *p, struct manifest *m)
{
	for (uint32_t i = 0; i < m->nsleeps; i++)
		m->sleeps[i].keeps = ~(uint64_t)0;
	struct decl *d = item(m->mod, p, "POWER");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "PowerMode") || !array_of(d->val)) {
		error_at(d->sp, "POWER is what the sleep modes keep and whether waking resets, "
			 "[PowerMode; N]");
		return;
	}
	struct type *t = d->ty->a, *ft = NULL;
	uint32_t seen = 0;
	for (uint32_t i = 0; i < d->val->u.agg.n; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		const char *mode = text(p, sfield(e, t, "mode", NULL));
		uint32_t k = 0;
		while (k < m->nsleeps && strcmp(m->sleeps[k].mode, mode))
			k++;
		if (k == m->nsleeps) {
			error_at(d->sp, "POWER lists mode '%s', which SLEEP does not list", mode);
			continue;
		}
		if (seen >> k & 1) {
			error_at(d->sp, "POWER lists mode '%s' twice", mode);
			continue;
		}
		seen |= 1u << k;
		struct mf_sleep *q = &m->sleeps[k];
		q->keeps = 0;
		q->reset_on_wake = ifield(e, t, "reset_on_wake") != 0;
		const struct cval *ks = array_of(sfield(e, t, "keeps", &ft));
		for (uint32_t j = 0; ks && j < ks->u.agg.n; j++) {
			const char *rn = text(p, &ks->u.agg.e[j]);
			int g = region_named(m, rn);
			if (g < 0 || !m->regions[g].write) {
				error_at(d->sp, "POWER: mode %s keeps '%s', which is no writable region of "
					 "MEMORY", mode, rn);
				continue;
			}
			q->keeps |= (uint64_t)1 << g;
			if (q->reset_on_wake)
				m->regions[g].kept = 1;
		}
	}
}

/* WAKE_RESET (§26, docs/power.md §3) and LOADED_CORES (§25.1), Phase 3
 * task 59: how the startup tells a wake from a reset-on-wake sleep, and
 * what a loaded core needs beyond its CORES section. */
static void read_wake(struct program *p, struct manifest *m)
{
	struct decl *d = item(m->mod, p, "WAKE_RESET");
	if (d) {
		int rom = 0;
		for (uint32_t i = 0; i < m->nsleeps; i++)
			rom |= m->sleeps[i].reset_on_wake;
		if (!schema(d->ty, "WakeReset") || !m->riscv.present || !rom)
			error_at(d->sp, "WAKE_RESET says how a RISC-V part's startup tells a wake from a "
				 "reset-on-wake sleep, a WakeReset, on a part whose POWER has such a mode");
		else {
			m->wake_reset.reg = (uint32_t)ifield(d->val, d->ty, "reg");
			m->wake_reset.mask = (uint32_t)ifield(d->val, d->ty, "mask");
			m->wake_reset.value = (uint32_t)ifield(d->val, d->ty, "value");
			if (!m->wake_reset.reg || (m->wake_reset.reg & 3) || m->wake_reset.reg < m->io_base ||
			    m->wake_reset.reg >= m->io_end || !m->wake_reset.mask ||
			    (m->wake_reset.value & ~m->wake_reset.mask))
				error_at(d->sp, "WAKE_RESET: reg 0x%08X is a word in the I/O space of %s, and value "
					 "0x%X a value of mask 0x%X", m->wake_reset.reg, m->name, m->wake_reset.value,
					 m->wake_reset.mask);
		}
	}
	d = item(m->mod, p, "LOADED_CORES");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !schema(d->ty->a, "LoadedCore") || !array_of(d->val)) {
		error_at(d->sp, "LOADED_CORES is what each loaded core needs beyond CORES, [LoadedCore; N]");
		return;
	}
	struct type *t = d->ty->a;
	for (uint32_t i = 0; i < d->val->u.agg.n; i++) {
		const struct cval *e = &d->val->u.agg.e[i];
		const char *name = text(p, sfield(e, t, "name", NULL));
		int k = manifest_core_named(m, name);
		if (k < 0 || m->cores[k].loaded_by < 0 || m->cores[k].load.present) {
			error_at(d->sp, "LOADED_CORES[%u] names '%s', which is %s", i, name,
				 k < 0 ? "no core of CORES" : m->cores[k].loaded_by < 0 ? "a core that starts at reset"
				 : "named twice");
			continue;
		}
		struct mf_core *c = &m->cores[k];
		c->load.present = 1;
		c->load.entry = (uint32_t)ifield(e, t, "entry");
		c->load.line = (uint8_t)ifield(e, t, "line");
		c->load.status = (uint32_t)ifield(e, t, "status");
		const struct mf_region *code = &m->regions[c->code];
		if (c->load.entry < code->start || c->load.entry - code->start >= code->size || (c->load.entry & 3) ||
		    (c->vectors && c->load.entry < c->vectors))
			error_at(d->sp, "LOADED_CORES[%u]: core %s starts at 0x%08X, which is no word of its code "
				 "region %s above its vectors", i, name, c->load.entry, code->name);
		if (c->load.line < 16 || c->load.line > 31)
			error_at(d->sp, "LOADED_CORES[%u]: line %u is no platform interrupt of mie (16 to 31)", i,
				 c->load.line);
		if (!c->load.status || (c->load.status & 3) || c->load.status < m->io_base ||
		    c->load.status >= m->io_end)
			error_at(d->sp, "LOADED_CORES[%u]: status 0x%08X is no word in the I/O space of %s", i,
				 c->load.status, m->name);
		const struct cval *sv = array_of(sfield(e, t, "sources", NULL));
		uint32_t n = sv ? sv->u.agg.n : 0;
		if (n > 32) {
			error_at(d->sp, "LOADED_CORES[%u]: %u sources; the status register has 32 bits", i, n);
			n = 32;
		}
		c->load.nsources = (uint8_t)n;
		for (uint32_t b = 0; b < n; b++) {
			const char *sn = text(p, &sv->u.agg.e[b]);
			int v = *sn ? manifest_vector(m, sn) : -1;
			if (*sn && v < 1)
				error_at(d->sp, "LOADED_CORES[%u]: source '%s' is no external interrupt of VECTORS",
					 i, sn);
			c->load.source[b] = (int16_t)(v < 1 ? -1 : v);
		}
	}
}

/* RADIO (§17): what CAPS.radio speaks. */
static void read_radio(struct program *p, struct manifest *m)
{
	static const char *const known[] = {"wifi", "ble", "802.15.4", NULL};
	struct mf_caps *c = &m->caps;
	struct decl *d = item(m->mod, p, "RADIO");
	if (!d)
		return;
	if (!d->ty || d->ty->kind != TY_ARRAY || !array_of(d->val) || d->val->u.agg.n > MF_MAX_KINDS) {
		error_at(d->sp, "RADIO is [Str; N], at most MF_MAX_KINDS = %d names", MF_MAX_KINDS);
		return;
	}
	for (uint32_t i = 0; i < d->val->u.agg.n; i++) {
		const char *name = text(p, &d->val->u.agg.e[i]);
		int ok = 0, twice = 0;
		for (int k = 0; known[k]; k++)
			ok |= !strcmp(known[k], name);
		for (uint32_t k = 0; k < c->nradios; k++)
			twice |= !strcmp(c->radios[k], name);
		if (!ok || twice)
			error_at(d->sp, "RADIO names '%s'%s", name,
				 twice ? " twice" : ", which is no radio (wifi, ble, 802.15.4)");
		else
			c->radios[c->nradios++] = name;
	}
	if (c->present && (c->nradios != 0) != (c->radio != 0))
		error_at(d->sp, c->nradios ? "RADIO lists what the radio speaks, and CAPS.radio is false"
			 : "RADIO lists no radio, and CAPS.radio is true");
}

static void print_isa(FILE *out, const struct mf_isa *isa)
{
	fprintf(out, "%s (%u registers), atomics %s", isa->text, isa->registers,
		isa->masked ? "masked" : "native");
}

static void print_riscv(FILE *out, const struct manifest *m)
{
	const struct mf_riscv *r = &m->riscv;
	if (r->present) {
		fprintf(out, "riscv\n  isa ");
		print_isa(out, &r->isa);
		fprintf(out, "\n  irqc %s", r->irqc);
		if (r->lines)
			fprintf(out, ", %u sources on %u lines", m->nvectors ? m->nvectors - 1 : 0, r->lines);
		fprintf(out, ", mtvec aligned to %u\n  boot 0x%08X, stack 0x%08X, timing %s\n",
			r->vector_align, r->boot, r->stack, r->timing);
		if (r->matrix)
			fprintf(out, "  matrix: map 0x%08X + 4 x source, priority 0x%08X + 4 x line, enable "
				"0x%08X, kind 0x%08X, clear 0x%08X, threshold 0x%08X\n", r->mx_map,
				r->mx_priority, r->mx_enable, r->mx_kind, r->mx_clear, r->mx_threshold);
		if (m->rvhal.irq_set)   /* §24.4 */
			fprintf(out, "  enables: set 0x%08X, clear 0x%08X\n", m->rvhal.irq_set,
				m->rvhal.irq_clear);
		if (m->rvhal.reset_reg)
			fprintf(out, "  reset: 0x%08X to 0x%08X\n", m->rvhal.reset_value, m->rvhal.reset_reg);
	}
	if (m->ncores)
		fprintf(out, "cores\n");
	for (uint32_t i = 0; i < m->ncores; i++) {
		const struct mf_core *c = &m->cores[i];
		fprintf(out, "  %-4s isa ", c->name);
		print_isa(out, &c->isa);
		fprintf(out, ", %" PRIu64 " Hz\n       ram %s, code %s, reaches", c->clock_hz,
			m->regions[c->ram].name, m->regions[c->code].name);
		for (uint32_t k = 0; k < m->nregions; k++)
			if (c->reaches >> k & 1)
				fprintf(out, " %s", m->regions[k].name);
		fprintf(out, "\n       boot ");
		if (c->loaded_by < 0)
			fprintf(out, "reset");
		else
			fprintf(out, "loaded by %s via %s", m->cores[c->loaded_by].name, c->via);
		if (c->vectors)
			fprintf(out, ", vectors 0x%08X", c->vectors);
		fprintf(out, ", tier %u, exec %s", c->tier, c->exec_full ? "full" : "micro");
		for (uint32_t k = 0; k < c->nperipherals; k++)
			fprintf(out, "%s%s", k ? " " : "\n       peripherals ", c->peripherals[k]);
		fputc('\n', out);
	}
	if (m->ncores) {
		int any = 0;
		for (uint32_t k = 0; k < m->nregions; k++)
			if (m->regions[k].shared)
				fprintf(out, "%s%s", any++ ? " " : "  shared ", m->regions[k].name);
		if (any)
			fputc('\n', out);
	}
}

static void print_power(FILE *out, const struct manifest *m, int wmode)
{
	int any = 0;
	for (uint32_t i = 0; i < m->nsleeps; i++) {
		const struct mf_sleep *q = &m->sleeps[i];
		if (q->keeps == ~(uint64_t)0 && !q->reset_on_wake)
			continue;
		fprintf(out, "%s  %-*s  keeps", any++ ? "" : "power\n", wmode, q->mode);
		int none = 1;
		for (uint32_t k = 0; k < m->nregions; k++)
			if (q->keeps >> k & 1) {
				fprintf(out, " %s", m->regions[k].name);
				none = 0;
			}
		fprintf(out, "%s%s\n", none ? " nothing" : "", q->reset_on_wake ? "; waking is a reset" : "");
	}
	if (m->wake_reset.reg)   /* docs/power.md §3 */
		fprintf(out, "  a wake when (0x%08X & 0x%X) == %u\n", m->wake_reset.reg, m->wake_reset.mask,
			m->wake_reset.value);
	for (uint32_t i = 0; i < m->ncores; i++) {   /* §25.1 */
		const struct mf_core *c = &m->cores[i];
		if (!c->load.present)
			continue;
		fprintf(out, "loaded core %s\n  starts at 0x%08X; its interrupts on line %u, sources by the "
			"bits of 0x%08X:", c->name, c->load.entry, c->load.line, c->load.status);
		for (uint32_t b = 0; b < c->load.nsources; b++)
			if (c->load.source[b] >= 0)
				fprintf(out, " %u %s", b, m->vectors[c->load.source[b]]);
		fputc('\n', out);
	}
}

int manifest_core_named(const struct manifest *m, const char *name)
{
	for (uint32_t i = 0; m && name && i < m->ncores; i++)
		if (!strcmp(m->cores[i].name, name))
			return (int)i;
	return -1;
}

/* IRQ_ENABLES and RESET (§24.4, Phase 3 task 48): the Arm family's HAL on a
 * RISC-V part writes an NVIC's enable words, which the RV32 backend turns
 * into the controller's; RESET is how the part resets itself. */
static void read_rvhal(struct program *p, struct manifest *m)
{
	struct mf_rvhal *h = &m->rvhal;
	struct decl *d = item(m->mod, p, "IRQ_ENABLES");
	if (d) {
		if (!schema(d->ty, "IrqEnables") || !m->riscv.present || strcmp(m->riscv.irqc, "xh3irq"))
			error_at(d->sp, "IRQ_ENABLES is the HAL's enable words, an IrqEnables, of a RISC-V part "
				 "whose RISCV.irqc is \"xh3irq\"");
		else {
			h->irq_set = (uint32_t)ifield(d->val, d->ty, "set");
			h->irq_clear = (uint32_t)ifield(d->val, d->ty, "clear");
			if (!h->irq_set || !h->irq_clear || ((h->irq_set | h->irq_clear) & 3))
				error_at(d->sp, "IRQ_ENABLES.set 0x%08X and clear 0x%08X are two words", h->irq_set,
					 h->irq_clear);
		}
	}
	d = item(m->mod, p, "RESET");
	if (d) {
		if (!schema(d->ty, "Reset") || !m->riscv.present)
			error_at(d->sp, "RESET is how a RISC-V part resets itself, a Reset");
		else {
			h->reset_reg = (uint32_t)ifield(d->val, d->ty, "reg");
			h->reset_value = (uint32_t)ifield(d->val, d->ty, "value");
			if (!h->reset_reg || (h->reset_reg & 3) || h->reset_reg < m->io_base ||
			    h->reset_reg >= m->io_end)
				error_at(d->sp, "RESET.reg 0x%08X is no word in the I/O space of %s", h->reset_reg,
					 m->name);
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
		m->io_base = (uint32_t)ifield(mv, ft, "base");
		m->io_bit_end = (uint32_t)ifield(mv, ft, "bit_end");
		m->io_end = (uint32_t)ifield(mv, ft, "end");
	}
	m->reserved = (uint16_t)ifield(v, t, "reserved");

	if (bus_part(m)) {
		/* a Cortex-M: registers and memories share the bus; read_regs keeps
		 * every register out of the memories */
		if (!(m->io_base <= m->io_bit_end && m->io_bit_end <= m->io_end))
			error_at(dev->sp, "the I/O ranges of %s must nest: base 0x%08X <= bit_end 0x%08X "
				 "<= end 0x%08X", m->name, m->io_base, m->io_bit_end, m->io_end);
	} else if (!(m->io_base <= m->io_bit_end && m->io_bit_end <= m->io_end &&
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
	read_memory(p, m);
	read_regs(p, m);
	read_enables(p, m);
	read_system(p, m);
	read_cortex(p, m, dev);
	read_executors(p, m);
	read_accel(p, m);
	read_shared(p, m);
	read_core_vectors(p, m);
	read_boot2(p, m);
	read_uf2(p, m);
	read_swd(p, m);
	read_imagedef(p, m);
	read_protect(p, m);
	read_efuse(p, m);
	read_blocks(p, m);
	read_aliases(p, m);
	read_caps(p, m);
	read_clock(p, m);
	/* a RISC-V part, named cores, mirrors, power modes (§24-§26) */
	read_mirrors(p, m);
	read_maskrom(p, m);
	read_riscv(p, m, dev);
	read_rvhal(p, m);
	read_radio(p, m);
	read_cores(p, m);
	read_power(p, m);
	read_wake(p, m);
	read_launch(p, m);
	/* A vector table entry: an rjmp on an Avr25 part, a jmp on an Avr5
	 * one (docs/manifest.md §14). */
	m->vector_words = m->arch && !strcmp(m->arch, "Avr5") ? 2 : 1;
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
	uint32_t nv = m->nvectors ? m->nvectors : 1;
	struct node **handler = arena_alloc(&p->a, 4 * nv * sizeof *handler);
	/* Two handlers of one vector in one module are refused here, but one
	 * of each core's program (a core block's own, docs/cores.md §2); a
	 * library's handler is bound only when the program uses the library,
	 * so a clash across modules is pass_reach's (docs/passes.md §2). */
	for (uint32_t i = 0; i < p->nmods; i++) {
		memset(handler, 0, 4 * nv * sizeof *handler);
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
				if (n < 0 && p->mods[i]->std) {
					/* a library module for several parts (the PIO engine's
					 * irq2, PIO2_IRQ_0 of the RP2350 alone): never bound on
					 * this part, which pass_reach checks if it is */
					continue;
				} else if (n < 0) {
					error_at(v->sp, "'%s' is not an interrupt vector of %s; VECTORS in "
						 "%s lists them", v->name, m->name, m->mod->name);
				} else if (n == 0) {
					error_at(v->sp, "vector '%s' starts the program; it cannot have an "
						 "#[isr] handler", v->name);
				} else if (handler[(cores_item_core(fn) & 3) * nv + (uint32_t)n]) {
					struct node *h = handler[(cores_item_core(fn) & 3) * nv + (uint32_t)n];
					error_at(v->sp, "vector '%s' already has a handler, '%s'", v->name,
						 h->name);
					note_at(h->nsp, "'%s' handles %s", h->name, v->name);
				} else {
					handler[(cores_item_core(fn) & 3) * nv + (uint32_t)n] = fn;
				}
			}
		}
	}
}

/* ---- #[claim] pins ---------------------------------------------------------- */

#define CLAIM_MAX 4   /* pins one #[claim] function takes */

/* What a #[claim] parameter claims: a pin, a DMA channel (a
 * hal.device.DmaChannel constant, docs/dma.md §3), or a static var (a
 * `&mut` parameter given `&mut NAME`, docs/dma.md §1). A channel's claim
 * is kept with port CLAIM_DMA_PORT and bit its number. */
enum { CLAIM_PIN, CLAIM_DMA, CLAIM_STATIC, CLAIM_ENGINE };
#define CLAIM_DMA_PORT 0xFF
/* An accelerator engine (a hal.device.Engine constant, docs/accel.md §4):
 * kept with port CLAIM_ENGINE_PORT and bit its id. */
#define CLAIM_ENGINE_PORT 0xFE

/* A claimed static: nothing but the claim's argument may name it. */
struct st_claim {
	struct decl *d;
	struct node *arg;      /* the NAME of the claim's `&mut NAME` */
	const char *owner;
	uint8_t dup;           /* a second claim of it, refused */
};

struct claims {
	struct program *p;
	struct manifest *m;
	struct mf_claim *v;
	uint32_t n, cap;
	struct st_claim *sv;
	uint32_t sn, scap;
	/* the module being walked when it is an engine of an accelerated
	 * trait (hal.accel.NAME, docs/accel.md §4), else NULL */
	const char *engine;
	struct node *i2c[2];   /* first claim of each hardware master */
};

/* The parameters #[claim(a, b, ...)] names, into idx (at most max);
 * returns how many, 0 when the function claims nothing or the attribute
 * is malformed (reported once, when report is set). */
static int claim_params(struct node *fn, int report, int *idx, int *kind, int max)
{
	struct node *a = attr(fn, ATTR_CLAIM);
	if (!a)
		return 0;
	if (a->n == 0 || (int)a->n > max) {
		if (report)
			error_at(a->sp, "#[claim] names the parameters that take the pins, as in "
				 "#[claim(pin)] (at most %d)", max);
		return 0;
	}
	int n = 0;
	for (uint32_t j = 0; j < a->n; j++) {
		struct node *v = unparen(a->list[j]);
		if (!v || v->kind != N_IDENT) {
			if (report)
				error_at(a->sp, "#[claim] names the parameters that take the pins, as in "
					 "#[claim(pin)]");
			return 0;
		}
		int k = -1;
		for (uint32_t i = 0; i < fn->n && k < 0; i++)
			if (fn->list[i]->name == v->name)
				k = (int)i;
		if (k < 0) {
			if (report)
				error_at(v->sp, "'%s' has no parameter '%s' to claim", fn->name, v->name);
			return 0;
		}
		struct node *prm = fn->list[k];
		int kd = schema(prm->ty, "Pin") ? CLAIM_PIN : schema(prm->ty, "DmaChannel") ? CLAIM_DMA
			: schema(prm->ty, "Engine") ? CLAIM_ENGINE
			: prm->ty && prm->ty->kind == TY_REF && (prm->ty->sub & REF_MUT) ? CLAIM_STATIC : -1;
		if (kd < 0) {
			if (report && prm->ty && prm->ty->kind != TY_ERROR)
				error_at(v->sp, "#[claim(%s)] needs a parameter of type hal.device.Pin, "
					 "hal.device.DmaChannel or a &mut that a static is given to, "
					 "but '%s' is %s", v->name, v->name, tys(prm->ty));
			return 0;
		}
		if (kind)
			kind[n] = kd;
		idx[n++] = k;
	}
	return n;
}

/* Whether d is one of fn's #[claim] parameters. */
static int claimed_param(struct node *fn, const struct decl *d)
{
	int idx[CLAIM_MAX];
	int n = claim_params(fn, 0, idx, NULL, CLAIM_MAX);
	for (int j = 0; j < n; j++)
		if (fn->list[idx[j]]->decl == d)
			return 1;
	return 0;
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

/* Claims one pin, the argument arg of a call of fd; its port and bit in
 * *port and *bit. Returns 1 for a new claim, 0 for one passed on from the
 * caller's own #[claim] parameter, -1 after an error. */
/* Claims a static var: arg is `&mut NAME` (docs/dma.md §1). Returns as
 * claim_pin does. */
static int claim_static(struct claims *cl, struct node *arg, struct decl *fd, const char *owner)
{
	struct node *s = arg->kind == N_UNARY && arg->op == TOK_AMP && (arg->flags & NF_MUT)
		? unparen(arg->a) : NULL;
	struct decl *d = s && (s->kind == N_IDENT || s->kind == N_MEMBER) ? s->decl : NULL;
	if (!d || d->kind != DK_STATIC || !d->mut) {
		error_at(arg->sp, "'%s' claims the static it is given: write &mut NAME of a static "
			 "var, so the compiler can check that nothing else reaches it", fd->name);
		return -1;
	}
	/* A buffer longer than the transfers one channel makes (the
	 * manifest's DMA_COUNT_MAX, docs/dma.md §6) could not be moved whole. */
	for (uint32_t i = 0; i < cl->p->nmods; i++) {
		struct decl *mx = device_decl(cl->p, cl->p->mods[i])
			? item(cl->p->mods[i], cl->p, "DMA_COUNT_MAX") : NULL;
		if (mx && mx->val->kind == CV_INT && d->ty && d->ty->kind == TY_ARRAY &&
		    (uint64_t)d->ty->len > (uint64_t)mx->val->u.i)
			error_at(arg->sp, "static '%s' has %u elements, more than the %lld transfers one "
				 "DMA channel makes (DMA_COUNT_MAX)", d->name, (unsigned)d->ty->len,
				 (long long)mx->val->u.i);
	}
	int dup = 0;
	for (uint32_t i = 0; i < cl->sn && !dup; i++)
		if (cl->sv[i].d == d && !cl->sv[i].dup) {
			if (cl->sv[i].owner)
				error_at(arg->sp, "static '%s' already claimed by `%s`", d->name,
					 cl->sv[i].owner);
			else
				error_at(arg->sp, "static '%s' already claimed", d->name);
			note_at(cl->sv[i].arg->sp, "'%s' is first claimed here", d->name);
			dup = 1;
		}
	if (cl->sn == cl->scap) {  /* grown in the program's arena by doubling */
		uint32_t cap = cl->scap ? cl->scap * 2 : 8;
		struct st_claim *v = arena_alloc(&cl->p->a, cap * sizeof *v);
		if (cl->sn)
			memcpy(v, cl->sv, cl->sn * sizeof *v);
		cl->sv = v;
		cl->scap = cap;
	}
	/* a second claim is kept too, so the use check below passes it by */
	cl->sv[cl->sn++] = (struct st_claim){d, s, owner, (uint8_t)dup};
	return dup ? -1 : 1;
}

/* Claims one pin or DMA channel (kind), the argument arg of a call of fd;
 * its port and bit (a channel: CLAIM_DMA_PORT and its number) in *port
 * and *bit. Returns 1 for a new claim, 0 for one passed on from the
 * caller's own #[claim] parameter, -1 after an error. */
static int claim_pin(struct claims *cl, struct node *arg, struct decl *fd, struct node *in_fn,
		     const char *owner, int kind, uint8_t *port, uint8_t *bit)
{
	struct decl *d = arg->kind == N_IDENT || arg->kind == N_MEMBER ? arg->decl : NULL;
	if (d && d->kind == DK_PARAM && in_fn && claimed_param(in_fn, d))
		return 0;  /* passed on from a #[claim] parameter: claimed by our caller */
	if (kind == CLAIM_STATIC)
		return claim_static(cl, arg, fd, owner);
	const char *what = kind == CLAIM_DMA ? "DmaChannel" : kind == CLAIM_ENGINE ? "Engine" : "Pin";
	if (!d || d->kind != DK_CONST || !d->val || !schema(d->ty, what)) {
		error_at(arg->sp, "the %s given to '%s' must be a constant, so the compiler can "
			 "check that it is claimed once", kind == CLAIM_DMA ? "DMA channel"
			 : kind == CLAIM_ENGINE ? "engine" : "pin", fd->name);
		return -1;
	}
	if (kind == CLAIM_ENGINE) {
		*port = CLAIM_ENGINE_PORT;
		*bit = (uint8_t)ifield(d->val, d->ty, "id");
	} else if (kind == CLAIM_DMA) {
		*port = CLAIM_DMA_PORT;
		*bit = (uint8_t)(d->ty->n == 1 && d->ty->list[0] ? d->ty->list[0]->len : 0);
	} else {
		*port = (uint8_t)ifield(d->val, d->ty, "port");
		*bit = (uint8_t)ifield(d->val, d->ty, "bit");
	}
	for (uint32_t i = 0; i < cl->n; i++)
		if (cl->v[i].port == *port && cl->v[i].bit == *bit) {
			char name[32];
			if (kind == CLAIM_DMA)
				snprintf(name, sizeof name, "DMA%u", *bit);
			else if (kind == CLAIM_ENGINE)   /* "the engine SHA256 already claimed by `a`" */
				snprintf(name, sizeof name, "the engine %.16s", d->name);
			else
				pin_name(cl, *port, *bit, name, sizeof name);
			/* An engine's claim (docs/accel.md §4) against the program's:
			 * said at the program's, the one its author can change. */
			if (!cl->engine != !cl->v[i].engine) {
				error_at(cl->engine ? cl->v[i].sp : arg->sp, "%s is claimed by %s, the engine "
					 "an accelerated trait the program uses resolved to (gyr size --accel; "
					 "docs/concept.md)", name, cl->engine ? cl->engine : cl->v[i].engine);
				return -1;
			}
			/* doc.pdf: "error: PB0 already claimed by `led`" */
			if (cl->v[i].owner)
				error_at(arg->sp, "%s already claimed by `%s`", name, cl->v[i].owner);
			else
				error_at(arg->sp, "%s already claimed", name);
			note_at(cl->v[i].sp, "%s is first claimed here", name);
			return -1;
		}
	if (cl->n == cl->cap) {  /* grown in the program's arena by doubling */
		uint32_t cap = cl->cap ? cl->cap * 2 : 16;
		struct mf_claim *v = arena_alloc(&cl->p->a, cap * sizeof *v);
		if (cl->n)
			memcpy(v, cl->v, cl->n * sizeof *v);
		cl->v = v;
		cl->cap = cap;
	}
	cl->v[cl->n++] = (struct mf_claim){*port, *bit, arg->sp, owner, fd, cl->engine};
	return 1;
}

/* hal.usi's I2C master (docs/drivers.md §2): its pins are the USI's,
 * SDA and SCL in that order. */
static void usi_call(struct claims *cl, struct node *x, const uint8_t *port,
		     const uint8_t *bit, int got)
{
	const struct manifest *m = cl->m;
	if (!m)
		return;
	if (!m->usi.control) {
		error_at(x->sp, "the %s has no USI (its manifest names none), so hal.usi cannot drive "
			 "an I2C bus on it", m->name);
		return;
	}
	static const char *const role[2] = {"SDA", "SCL"};
	uint32_t want[2] = {m->usi.sda, m->usi.scl};
	for (int j = 0; j < 2 && got == 3; j++)
		if (m->pins[want[j]].port != port[j] || m->pins[want[j]].bit != bit[j])
			error_at(x->sp, "the USI's %s is %s on the %s", role[j], m->pins[want[j]].name,
				 m->name);
}

/* ESP32-C6 LP I2C has a fixed pair. The block's pins parameter packs
 * the one-based SDA and SCL numbers in the low and high byte. */
static void lp_i2c_call(struct claims *cl, struct node *x, const uint8_t *bit)
{
	const struct manifest *m = cl->m;
	for (uint32_t i = 0; m && i < m->nblocks; i++) {
		const struct mf_block *b = &m->blocks[i];
		if (strcmp(b->name, "LP_I2C0"))
			continue;
		for (uint32_t j = 0; j < b->nparams; j++)
			if (!strcmp(b->params[j].key, "pins")) {
				uint32_t pins = b->params[j].value;
				unsigned sda = (pins & 255) - 1, scl = (pins >> 8 & 255) - 1;
				if (bit[0] != sda || bit[1] != scl)
					error_at(x->sp, "LP I2C requires GPIO%u for SDA and GPIO%u for SCL", sda, scl);
				return;
			}
	}
}

/* Two valid pins need not be a valid pair, and different pairs can
 * still route the same hardware master. Keep this check at the outer
 * claim, like usi_call, so a #[claim] wrapper returning I2c works too. */
static void i2c_call(struct claims *cl, struct node *x, const uint8_t *port, const uint8_t *bit)
{
	const struct manifest *m = cl->m;
	const struct mf_block *master = NULL;
	for (uint32_t k = 0; m && k < m->nblocks; k++) {
		const struct mf_block *b = &m->blocks[k];
		if (!strcmp(b->name, "I2C0") || !strcmp(b->name, "TWIM0")) {
			master = b;
			break;
		}
	}
	if (!master)
		return;
	for (int k = 0; k < 2; k++)
		if (pin_index(m, port[k], bit[k]) < 0) {
			error_at(x->sp, "I2C %s must be a pin of the %s", k ? "SCL" : "SDA", m->name);
			return;
		}
	int unit = 0;
	const char *name = master->name;
	if (!strcmp(master->model, "dwi2c")) {
		if ((bit[0] & 1) || !(bit[1] & 1)) {
			error_at(x->sp, "invalid I2C pair GPIO%u, GPIO%u: SDA requires an even GPIO and SCL an odd GPIO",
				 bit[0], bit[1]);
			return;
		}
		if ((bit[0] ^ bit[1]) & 2) {
			error_at(x->sp, "GPIO%u is I2C%u SDA but GPIO%u is I2C%u SCL",
				 bit[0], (bit[0] >> 1) & 1, bit[1], (bit[1] >> 1) & 1);
			return;
		}
		unit = (bit[0] >> 1) & 1;
		name = unit ? "I2C1" : "I2C0";
	}
	if (cl->i2c[unit]) {
		error_at(x->sp, "%s already claimed, even on different pins", name);
		note_at(cl->i2c[unit]->sp, "%s is first claimed here", name);
	} else {
		cl->i2c[unit] = x;
	}
}

/* A program's pin group is its first pin and the ones after it in the same
 * port (docs/program.md §14.1): each must be a pin of the part, so a
 * group neither runs past the part's last pin (the RP2350A's GPIO29: its
 * manifest describes bank 0's 30 GPIOs, and the PIO blocks reach them
 * with GPIOBASE 0) nor out of an AVR port. */
static void group_pins(struct claims *cl, struct node *a, struct decl *pd, uint8_t port,
		       uint8_t bit)
{
	uint64_t n = 1;
	for (uint32_t k = 0; pd->node && k < pd->node->n; k++)
		if (pd->node->list[k]->kind == N_PROG_PINS && pd->node->list[k]->name == a->name &&
		    pd->node->list[k]->a)
			int_literal(pd->node->list[k]->a, &n);
	if (!cl->m || !cl->m->npins)
		return;
	for (uint64_t j = 0; j < n && j < 32; j++) {
		if (bit + j <= 0xFF && pin_index(cl->m, port, (uint8_t)(bit + j)) >= 0)
			continue;
		char first[32];
		pin_name(cl, port, bit, first, sizeof first);
		if (j == 0)
			error_at(a->a->sp, "bit %u of port %c is no pin of the %s (its manifest's pins are "
				 "%s to %s): program '%s' cannot drive it", bit, port, cl->m->name,
				 cl->m->pins[0].name, cl->m->pins[cl->m->npins - 1].name, pd->name);
		else
			error_at(a->a->sp, "pin group '%s' of program '%s' takes %u pins from %s, bits %u "
				 "to %u of its port, and bit %u is no pin of the %s (its manifest's pins are "
				 "%s to %s)", a->name, pd->name, (unsigned)n, first, bit,
				 (unsigned)(bit + n - 1), (unsigned)(bit + j), cl->m->name,
				 cl->m->pins[0].name, cl->m->pins[cl->m->npins - 1].name);
		return;
	}
}

static void claim_call(struct claims *cl, struct node *x, struct node *in_fn, const char *owner)
{
	struct node *callee = unparen(x->a);
	/* P.load(GROUP = pin, ...) claims every pin it is given: the program
	 * holds them (docs/program.md §14.1). */
	struct type *pt = callee && callee->kind == N_MEMBER && callee->name &&
		!strcmp(callee->name, "load") && callee->a ? callee->a->ty : NULL;
	if (pt && pt->kind == TY_OPAQUE && pt->decl && pt->decl->kind == DK_PROGRAM &&
	    pt->sub == PT_DECL) {
		for (uint32_t i = 0; i < x->n; i++) {
			uint8_t port, bit;
			struct node *a = x->list[i];
			if (a->kind != N_NAMED_ARG || !a->a ||
			    claim_pin(cl, unparen(a->a), pt->decl, in_fn, owner, CLAIM_PIN, &port,
				      &bit) <= 0)
				continue;
			group_pins(cl, a, pt->decl, port, bit);
		}
		return;
	}
	struct decl *fd = callee && (callee->kind == N_IDENT || callee->kind == N_MEMBER)
		? callee->decl : NULL;
	int idx[CLAIM_MAX];
	int kind[CLAIM_MAX] = {0};
	int n = fd && fd->kind == DK_FN && fd->node ? claim_params(fd->node, 0, idx, kind, CLAIM_MAX) : 0;
	if (n == 0)
		return;
	uint8_t port[CLAIM_MAX] = {0}, bit[CLAIM_MAX] = {0};
	int news = 0, got = 0;
	for (int j = 0; j < n; j++) {
		struct node *arg = unparen(call_arg(x, fd->node, (uint32_t)idx[j]));
		if (!arg)
			return;  /* the type checker reported the arity */
		int r = claim_pin(cl, arg, fd, in_fn, owner, kind[j], &port[j], &bit[j]);
		news |= r > 0;
		got |= r > 0 ? 1 << j : 0;
	}
	struct type *rt = x->ty;
	struct program *p = cl->p;
	if (news && rt && rt->kind == TY_STRUCT && rt->name && !strcmp(rt->name, "I2c") &&
	    rt->decl && rt->decl->mod) {
		if (!strcmp(rt->decl->mod->name, "hal.usi"))
			usi_call(cl, x, port, bit, got);
		if (n == 2 && got == 3 && !strcmp(rt->decl->mod->name, "hal.i2c"))
			i2c_call(cl, x, port, bit);
		if (n == 2 && got == 3 && !strcmp(rt->decl->mod->name, "hal.lp"))
			lp_i2c_call(cl, x, bit);
	}
	if (n != 1 || !news)
		return;
	/* A UART that claims its pin (docs/fmt.md §4): its pin and baud go
	 * into the log table's uart line. A soft UART transmitter (hal.uart's
	 * SoftTx<baud>) has its bit time checked here, at the call, against
	 * the clock (docs/avr.md §6.9). */
	if (uart_type(rt)) {
		uint64_t c;
		char err[300];
		if (rt->name && !strcmp(rt->name, "SoftTx") && rt->decl->mod &&
		    !strcmp(rt->decl->mod->name, "hal.uart") && cl->m &&
		    fmt_uart_cycles(cl->m->clock_hz, rt->list[0]->len, cl->m->name, &c, err, sizeof err) != 0)
			error_at(x->sp, "%s", err);
		if (p->nsoft_tx < sizeof p->soft_tx / sizeof *p->soft_tx) {
			pin_name(cl, port[0], bit[0], p->soft_tx[p->nsoft_tx].pin, sizeof p->soft_tx[0].pin);
			p->soft_tx[p->nsoft_tx].decl = rt->decl;
			p->soft_tx[p->nsoft_tx++].baud = rt->list[0]->len;
		}
	}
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

/* A claimed static is reached through what its claim made alone
 * (docs/dma.md §1): every other use of its name anywhere is an error,
 * naming the claim. */
static void static_uses(struct claims *cl, struct node *x, int depth)
{
	if (!x || depth > 400)
		return;
	if ((x->kind == N_IDENT || x->kind == N_MEMBER) && x->decl && x->decl->kind == DK_STATIC &&
	    x != x->decl->node && !(x->decl->node && x->decl->node->a == x)) {
		const struct st_claim *first = NULL;
		int arg = 0;
		for (uint32_t i = 0; i < cl->sn; i++) {
			arg |= cl->sv[i].arg == x;
			if (cl->sv[i].d == x->decl && !cl->sv[i].dup && !first)
				first = &cl->sv[i];
		}
		if (first && !arg) {
			if (first->owner)
				error_at(x->sp, "static '%s' is claimed by `%s`, so nothing else may use it: "
					 "reach it through `%s`", x->decl->name, first->owner, first->owner);
			else
				error_at(x->sp, "static '%s' is claimed, so nothing else may use it: reach "
					 "it through what its claim gave", x->decl->name);
			note_at(first->arg->sp, "'%s' is claimed here", x->decl->name);
		}
	}
	static_uses(cl, x->a, depth + 1);
	static_uses(cl, x->b, depth + 1);
	static_uses(cl, x->c, depth + 1);
	static_uses(cl, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		static_uses(cl, x->list[i], depth + 1);
}

static void check_claims(struct program *p, struct manifest *m)
{
	struct claims cl = {.p = p, .m = m};
	int idx[CLAIM_MAX];
	uint8_t called[ACCEL_MAX];
	accel_find_calls(p, called);
	for (uint32_t i = 0; i < p->nmods; i++) {
		struct module *mod = p->mods[i];
		cl.engine = NULL;
		if (mod->std && !strncmp(mod->name, "hal.accel.", 10)) {
			/* An engine nothing calls claims nothing (docs/accel.md §4). */
			uint32_t j = 0;
			while (j < p->naccel && p->accel[j].hard != mod)
				j++;
			if (j == p->naccel || !called[j])
				continue;
			cl.engine = mod->name;
		}
		for (uint32_t f = 0; f < mod->nfiles; f++) {
			struct node *root = mod->files[f].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *fn = root->list[k];
				if (fn->kind != N_FN)
					continue;
				claim_params(fn, 1, idx, NULL, CLAIM_MAX);
				if (fn->c)
					claim_walk(&cl, fn->c, fn, NULL, 0);
			}
		}
	}
	for (uint32_t i = 0; cl.sn && i < p->nmods; i++)
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++)
			static_uses(&cl, p->mods[i]->files[f].root, 0);
	if (m) {  /* for gyr lsp's hover (docs/lsp.md §6) */
		m->claims = cl.v;
		m->nclaims = cl.n;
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
	for (uint32_t i = 0; m && *name && i < m->nvectors; i++)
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

static void print_bus(FILE *out, const struct manifest *m)
{
	const struct mf_cortex *c = &m->cortex;
	if (c->present) {
		fprintf(out, "cortex\n  prio_bits %u, irqs %u, vectors 0x%08X, systick_ref %" PRIu64
			" Hz, cpuid 0x%08X, launch %s\n  stacks   ", c->prio_bits, c->irqs, c->vectors,
			c->systick_ref_hz, c->cpuid, *c->launch ? c->launch : "-");
		for (uint32_t k = 0; k < c->nstacks; k++)
			fprintf(out, " core %u 0x%08X", k, c->stacks[k]);
		fputc('\n', out);
	}
	for (uint32_t k = 0; k < m->nexecutors; k++)   /* §21 */
		fprintf(out, "%s%s %s (vector %u) at priority 0x%02X%s", k ? ", " : "executors\n  ",
			m->executors[k].level, m->vectors[m->executors[k].vector], m->executors[k].vector,
			m->executors[k].priority, k + 1 == m->nexecutors ? "\n" : "");
	if (m->core_number)
		fprintf(out, "core number\n  at 0x%08X\n", m->core_number);
	for (uint32_t k = 0; k < m->ncore_vectors; k++)   /* §23 */
		fprintf(out, "%s%s -> %s%s", k ? ", " : "core vectors\n  core 0 -> core 1: ",
			m->vectors[m->core_vectors[k].vector], m->vectors[m->core_vectors[k].core1],
			k + 1 == m->ncore_vectors ? "\n" : "");
	const struct mf_boot2 *b2 = &m->boot2;
	if (b2->present)
		fprintf(out, "boot2\n  %s, %u bytes (%u of code) at 0x%08X, run at 0x%08X%s\n", b2->name,
			b2->size, b2->code, b2->at, b2->load, b2->crc ? ", its CRC-32 checked" : "");
	if (m->uf2.present)
		fprintf(out, "uf2\n  family 0x%08X, drive %s (Board-ID %s)\n", m->uf2.family,
			m->uf2.volume, m->uf2.board);
	if (m->swd.present) {
		const struct mf_swd *w = &m->swd;
		fprintf(out, "swd\n  dpidr 0x%08X, targetid 0x%08X, targetsel ", w->dpidr, w->targetid);
		fprintf(out, w->targetsel ? "0x%08X" : "none", w->targetsel);
		fprintf(out, ", ap 0x%X\n  boot rom: magic", w->ap);
		for (uint32_t k = 0; k < w->nmagic; k++)
			fprintf(out, " %02X", w->magic[k]);
		fprintf(out, " at 0x%X, table at 0x%X, ", w->rom_at, w->table);
		fprintf(out, w->flags ? "entries with flags, 0x%04X called" : "(code, address) pairs", w->flags);
		fprintf(out, "; setup");
		for (uint32_t k = 0; k < w->nsetup; k++)
			fprintf(out, " %s(%u)", w->setup[k].code, w->setup[k].arg);
		fprintf(out, "%s; flash", w->nsetup ? "" : " none");
		for (int k = 0; k < 6; k++)
			fprintf(out, " %s", w->functions[k]);
		fprintf(out, "\n  scratch 0x%08X, sector %u, erase block %u (command 0x%02X)\n", w->scratch,
			w->sector, w->block, w->block_cmd);
		if (w->rom_cpacr)
			fprintf(out, "  CPACR 0x%08X at the image's entry, which its functions need\n", w->rom_cpacr);
	}
	if (m->imagedef.present) {
		fprintf(out, "imagedef\n  %u words within %u bytes of the image's start:", m->imagedef.nwords,
			m->imagedef.within);
		for (uint32_t k = 0; k < m->imagedef.nwords; k++)
			fprintf(out, " 0x%08X", m->imagedef.words[k]);
		fputc('\n', out);
	}
	if (m->protect.kind) {
		fprintf(out, "protect\n  %s, %u regions, granule %u bytes", protect_kinds[m->protect.kind],
			m->protect.regions, m->protect.granule);
		if (m->protect.rom_size)
			fprintf(out, ", rom 0x%08X..0x%08X", m->protect.rom_start,
				m->protect.rom_start + m->protect.rom_size);
		fputc('\n', out);
	}
	print_riscv(out, m);   /* §24, §25 */
	if (m->rvlaunch.method) {   /* §24.10 */
		fprintf(out, "  launch %s\n  stacks  ", m->rvlaunch.method);
		for (uint32_t k = 0; k < m->rvlaunch.nstacks; k++)
			fprintf(out, " core %u 0x%08X", k, m->rvlaunch.stacks[k]);
		fputc('\n', out);
	}
	if (m->nregions)
		fprintf(out, "memory\n");
	for (uint32_t i = 0; i < m->nregions; i++) {
		const struct mf_region *g = &m->regions[i];
		fprintf(out, "  %-9s  0x%08X, %u bytes, r%s%s, cost %u", g->name, g->start, g->size,
			g->write ? "w" : "", g->exec ? "x" : "", g->cost);
		if (g->wait)
			fprintf(out, ", wait %u", g->wait);
		if (g->miss)
			fprintf(out, ", miss %u per %u-byte line", g->miss, g->line);
		if (g->mirror)
			fprintf(out, ", the bytes of %s", m->regions[g->mirror - 1].name);
		fputc('\n', out);
	}
	if (m->maskrom.present) {   /* §30 */
		fprintf(out, "mask rom\n  %s, sha256 ", m->maskrom.file);
		for (int k = 0; k < 32; k++)
			fprintf(out, "%02x", m->maskrom.sha256[k]);
		fprintf(out, ", in");
		for (uint32_t i = 0; i < m->nregions && i < 32; i++)
			if (m->maskrom.regions >> i & 1)
				fprintf(out, " %s", m->regions[i].name);
		fputc('\n', out);
	}
	if (m->natomic)
		fprintf(out, "aliases\n");
	for (uint32_t i = 0; i < m->natomic; i++)
		fprintf(out, "  0x%08X..0x%08X  xor +0x%X, set +0x%X, clear +0x%X\n", m->atomic[i].start,
			m->atomic[i].end - 1, m->atomic[i].xor, m->atomic[i].set, m->atomic[i].clr);
	for (uint32_t i = 0; i < m->nregs; i++) {
		const struct mf_reg *r = &m->regs[i];
		if (r->set && r->set - r->addr < 0x1000)
			fprintf(out, "  %s  set 0x%08X, clear 0x%08X, xor 0x%08X\n", r->name, r->set,
				r->clr, r->xor);
	}
	if (m->nblocks)
		fprintf(out, "blocks\n");
	for (uint32_t i = 0; i < m->nblocks; i++) {
		const struct mf_block *b = &m->blocks[i];
		fprintf(out, "  %-9s  %-8s 0x%08X, %u bytes, cost %u", b->name, b->model, b->base, b->size,
			b->cost);
		if (b->wait)
			fprintf(out, ", wait %u", b->wait);
		for (uint32_t k = 0; k < b->nparams; k++)
			fprintf(out, ", %s %u", b->params[k].key, b->params[k].value);
		fputc('\n', out);
	}
}

static void print_reg(FILE *out, const struct mf_reg *r)
{
	const struct reg_info *ri = r->decl->reg;
	char ty[64];
	if (r->addr > 0xFFFF || r->set)
		fprintf(out, "  0x%08X  %-7s %-7s ", r->addr, r->name, r->set ? "atomic" : "ldr/str");
	else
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
	if (!bus_part(m))
		fprintf(out, "  %-9s  %02X %02X %02X\n", "signature", m->signature[0], m->signature[1],
			m->signature[2]);
	print_mem(out, "flash", m->flash);
	fputc('\n', out);
	print_mem(out, "sram", m->sram);
	fprintf(out, ", the top %u reserved\n", m->reserved);
	if (!bus_part(m)) {
		print_mem(out, "eeprom", m->eeprom);
		fputc('\n', out);
		fprintf(out, "  %-9s  in/out 0x%04X..0x%04X, sbi/cbi 0x%04X..0x%04X\n", "io", m->io_base,
			m->io_end - 1, m->io_base, m->io_bit_end - 1);
	} else {
		fprintf(out, "  %-9s  0x%08X..0x%08X\n", "io", m->io_base, m->io_end - 1);
	}
	if (m->caps.present) {
		char caps[256];
		deps_caps_text(m, caps, sizeof caps);
		fprintf(out, "  %-9s  %s\n  %-9s  %u\n", "caps", caps, "tier", m->caps.tier);
	}
	if (m->pll.fbdiv)
		fprintf(out, "  %-9s  crystal %" PRIu64 " Hz, PLL_SYS refdiv %u fbdiv %u postdiv %u %u\n",
			"xosc", m->xosc_hz, m->pll.refdiv, m->pll.fbdiv, m->pll.postdiv1, m->pll.postdiv2);
	print_bus(out, m);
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
	print_power(out, m, wmode);   /* §26 */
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
		/* [target] arch against the core section read (docs/manifest.md
		 * §24.10) */
		const struct manifest *pm = p->manifest;
		if (diag_error_count() == before && p->arch &&
		    (!strcmp(p->arch, "riscv") ? !pm->riscv.present
					       : pm->riscv.present || strncmp(pm->arch, "Arm", 3)))
			error_plain("[target] arch is \"%s\", and the %s's manifest describes a core of arch "
				    "%s%s", p->arch, pm->name, pm->arch, pm->riscv.present ? "" : " (it has no "
				    "NAME.riscv.gyr beside its files, docs/toolchain.md)");
		if (diag_error_count() == before)
			check_isrs(p, p->manifest);
		if (diag_error_count() == before)
			deps_check_caps(p, p->manifest);
		/* the buffer formatter is Tier 1 (docs/fmt.md §9.4): the capability
		 * rule's message (docs/dma.md §7), at the first format call */
		if (p->format_used && p->manifest->caps.present && !p->manifest->caps.datastacks)
			error_at(p->format_sp, "%s cannot be used on the %s: the buffer formatter needs "
				 "datastacks, and the %s does not have datastacks (its CAPS, "
				 "docs/toolchain.md); on a Tier 0 part, log through fmt.logger",
				 p->format_fn, p->manifest->name, p->manifest->name);
	}
	check_claims(p, p->manifest);  /* independent of the device table */
	if (p->manifest)
		check_senses(p, p->manifest);
	if (o->dump && p->manifest && diag_error_count() == before)
		manifest_print(o->out ? o->out : stdout, p->manifest);
	return diag_error_count() - before;
}

const char *manifest_core_vector(const struct manifest *m, const char *name, uint32_t k)
{
	int v = m && name ? manifest_vector(m, name) : -1;
	for (uint32_t i = 0; k && v >= 0 && i < m->ncore_vectors; i++)
		if (m->core_vectors[i].vector == (uint32_t)v)
			return m->vectors[m->core_vectors[i].core1];
	return name;
}
