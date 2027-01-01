/* The comptime interpreter: a tree walk over the typed AST. The rules it
 * implements are written down in docs/comptime.md. */

#include "comptime.h"
#include "accel.h"
#include "program.h"
#include "shader.h"
#include "sha256.h"
#include "types_impl.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* Fixed limits; hitting one is a clear error, never a crash. */
#define CT_MAX_LOCALS 4096   /* live locals and parameters, all frames */
#define CT_MAX_CALLS 200     /* nested calls of comptime functions */
#define CT_MAX_DEPTH 4000    /* nested evaluations, calls included */
#define CT_MAX_ARGS 64
#define CT_MAX_ELEMS (1u << 24)
#define CT_LEVELS 32         /* scratch arenas: one per nested loop iteration */
#define LV_KEEP 255          /* the program's arena: results that outlive comptime */

enum flow { F_NONE, F_BREAK, F_CONTINUE, F_RETURN, F_ABORT, F_UNWIND };

struct bind {
	struct decl *d;
	struct cval *cell;
};

struct ev {
	struct program *p;
	struct ct_project *proj;
	int debug;               /* a debug build: [target] opt = "debug" or --debug */
	struct tc tc;            /* for evaluating type expressions */
	uint64_t steps, budget;
	uint64_t bytes, memory;  /* bytes: live in the scratch levels */
	/* Memory is reclaimed by loop iteration. Level 0 holds a top-level
	 * evaluation's temporaries; a loop iteration at nesting depth k
	 * allocates in level k, which is reset when the iteration ends. A
	 * value that outlives its iteration is copied out: a store into an
	 * older cell is allocated at that cell's level, a break or return
	 * value moves one level up when its loop ends, and results are copied
	 * into the program's arena (LV_KEEP). */
	arena lv[CT_LEVELS];
	uint64_t lvbytes[CT_LEVELS];
	int level;
	int depth, calls;
	enum flow flow;
	struct cval *flowval;    /* the value of break or return */
	struct node *unwind;     /* F_UNWIND: the function `return … from` names */
	struct bind *env;
	uint32_t n, frame;       /* live bindings; first of the current call */
	struct type *ret;        /* result type of the function running */
	/* What is being evaluated, for the note under every error. */
	span origin;
	const char *what;
	const char *what_name;
};

static struct cval *eval(struct ev *ev, struct node *x);
static struct type *eval_type(struct ev *ev, struct node *x);
static struct cval *call_fn(struct ev *ev, struct node *at, struct node *fn,
			    struct cval **args, uint32_t n);

/* ---- errors -------------------------------------------------------------- */

DIAG_PRINTF(3, 4)
static struct cval *ct_error(struct ev *ev, span sp, const char *fmt, ...)
{
	char msg[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	if (ev->flow != F_ABORT) {
		error_at(sp, "%s", msg);
		if (ev->origin.end > ev->origin.start &&
		    (sp.file != ev->origin.file || sp.start != ev->origin.start))
			note_at(ev->origin, "while evaluating %s%s%s%s", ev->what,
				ev->what_name ? " '" : "", ev->what_name ? ev->what_name : "",
				ev->what_name ? "'" : "");
	}
	ev->flow = F_ABORT;
	return NULL;
}

static int step(struct ev *ev, struct node *x)
{
	if (++ev->steps <= ev->budget)
		return 1;
	ct_error(ev, x->sp, "comptime evaluation exceeded its budget of %" PRIu64 " steps; "
		 "raise 'budget' under [comptime] in gyr.toml if the work is intended", ev->budget);
	return 0;
}

/* ---- values -------------------------------------------------------------- */

static void *alloc_lv(struct ev *ev, int lv, size_t size, span at)
{
	if (lv == LV_KEEP)
		return arena_alloc(&ev->p->a, size);
	if (ev->bytes + size > ev->memory) {
		ct_error(ev, at, "comptime evaluation exceeded its memory budget of %" PRIu64
			 " bytes; raise 'memory' under [comptime] in gyr.toml", ev->memory);
		return NULL;
	}
	ev->bytes += size;
	ev->lvbytes[lv] += size;
	return arena_alloc(&ev->lv[lv], size);
}

/* A temporary buffer (unescaped text, a CSV field, bytes being read as
 * values): in the current level, so it goes when the level is reset. Not
 * counted against the memory budget, since it is not a value. */
static void *scratch(struct ev *ev, size_t size)
{
	return arena_alloc(&ev->lv[ev->level], size ? size : 1);
}

static void reset_level(struct ev *ev, int lv)
{
	arena_reset(&ev->lv[lv]);
	ev->bytes -= ev->lvbytes[lv];
	ev->lvbytes[lv] = 0;
}

/* Storage for cap elements, owned by level lv. */
static struct cval *elems(struct ev *ev, int lv, uint32_t cap, span at)
{
	struct cval *e = alloc_lv(ev, lv, (size_t)cap * sizeof *e, at);
	for (uint32_t i = 0; e && i < cap; i++)
		e[i].lvl = (uint8_t)lv;
	return e;
}

static struct cval *cv_new(struct ev *ev, int kind, struct type *ty, span at)
{
	struct cval *v = alloc_lv(ev, ev->level, sizeof *v, at);
	if (v) {
		v->kind = (uint8_t)kind;
		v->lvl = (uint8_t)ev->level;
		v->ty = ty;
	}
	return v;
}

/* Unit is a value with no state; one shared cell is never written (stores
 * copy into their own cells). */
static struct cval unit_cell = {.kind = CV_UNIT};

static struct cval *unit(struct ev *ev)
{
	(void)ev;
	unit_cell.ty = t_unit;
	return &unit_cell;
}

static struct cval *cv_int(struct ev *ev, uint64_t bits, struct type *ty, span at)
{
	struct cval *v = cv_new(ev, CV_INT, ty, at);
	if (v)
		v->u.i = (int64_t)bits;
	return v;
}

static struct cval *cv_bool(struct ev *ev, int b, span at)
{
	struct cval *v = cv_new(ev, CV_BOOL, t_bool, at);
	if (v)
		v->u.i = b != 0;
	return v;
}

/* An aggregate with room for cap elements, n of them in use. */
static struct cval *cv_agg(struct ev *ev, int kind, struct type *ty, uint32_t n, uint32_t cap,
			   span at)
{
	if (cap < n)
		cap = n;
	if (cap > CT_MAX_ELEMS)
		return ct_error(ev, at, "a comptime value of %u elements is too large", cap);
	struct cval *v = cv_new(ev, kind, ty, at);
	if (!v)
		return NULL;
	if (cap && !(v->u.agg.e = elems(ev, ev->level, cap, at)))
		return NULL;
	v->u.agg.n = n;
	v->u.agg.cap = cap;
	return v;
}

static struct cval *deref(struct cval *v)
{
	while (v && v->kind == CV_REF)
		v = v->u.ref;
	return v;
}

static int is_agg(const struct cval *v)
{
	return v->kind >= CV_ARRAY && v->kind != CV_FN && v->kind != CV_REF;
}

/* Values have value semantics: every store copies. References copy
 * shallowly; they still point at the same cell. The copy's storage is
 * owned by level lv; dst keeps its own level. */
static int copy_into(struct ev *ev, struct cval *dst, const struct cval *v, int lv, span at)
{
	uint8_t keep = dst->lvl;
	*dst = *v;
	dst->lvl = keep;
	if (!is_agg(v) || !v->u.agg.cap)
		return 0;
	if (!(dst->u.agg.e = elems(ev, lv, v->u.agg.cap, at)))
		return -1;
	for (uint32_t i = 0; i < v->u.agg.n; i++)
		if (copy_into(ev, &dst->u.agg.e[i], &v->u.agg.e[i], lv, at) != 0)
			return -1;
	return 0;
}

static struct cval *copy(struct ev *ev, const struct cval *v, int lv, span at)
{
	struct cval *c = alloc_lv(ev, lv, sizeof *c, at);
	if (!c)
		return NULL;
	c->lvl = (uint8_t)lv;
	return copy_into(ev, c, v, lv, at) == 0 ? c : NULL;
}

/* ---- integers ------------------------------------------------------------ */

/* An integer value keeps its bits in u.i: sign-extended for signed types,
 * zero-extended for unsigned ones. A literal not yet given a width (ty
 * NULL or TY_INTLIT) is a signed 64-bit integer. */

static int int_type(const struct type *t)
{
	return t && t->kind == TY_INT;
}

static int ibits(const struct type *t)
{
	return int_type(t) && t->bits ? t->bits : 64;
}

static int isigned(const struct type *t)
{
	return !int_type(t) || (t->flags & INT_SIGNED);
}

static uint64_t umax(int w)
{
	return w >= 64 ? UINT64_MAX : ((uint64_t)1 << w) - 1;
}

static int64_t smax(int w)
{
	return w >= 64 ? INT64_MAX : (int64_t)(((uint64_t)1 << (w - 1)) - 1);
}

static int64_t smin(int w)
{
	return -smax(w) - 1;
}

static uint64_t sext(uint64_t bits, int w)
{
	if (w >= 64)
		return bits;
	bits &= umax(w);
	if (bits >> (w - 1) & 1)
		bits |= ~umax(w);
	return bits;
}

/* Is the value bits (of type from) representable in type to? */
static int fits(uint64_t bits, const struct type *from, const struct type *to)
{
	int w = ibits(to);
	if (isigned(from)) {
		int64_t s = (int64_t)bits;
		if (isigned(to))
			return s >= smin(w) && s <= smax(w);
		return s >= 0 && (uint64_t)s <= umax(w);
	}
	return bits <= (isigned(to) ? (uint64_t)smax(w) : umax(w));
}

/* -1, 0, 1 as a < b, as numbers whatever their types. */
static int num_cmp(uint64_t a, const struct type *at, uint64_t b, const struct type *bt)
{
	int abig = !isigned(at) && a > (uint64_t)INT64_MAX;
	int bbig = !isigned(bt) && b > (uint64_t)INT64_MAX;
	if (abig || bbig) {
		if (abig && bbig)
			return a < b ? -1 : a > b;
		return abig ? 1 : -1;
	}
	return (int64_t)a < (int64_t)b ? -1 : (int64_t)a > (int64_t)b;
}

static void int_text(char *buf, size_t n, uint64_t bits, const struct type *t)
{
	if (isigned(t))
		snprintf(buf, n, "%" PRId64, (int64_t)bits);
	else
		snprintf(buf, n, "%" PRIu64, bits);
}

static const char *int_name(const struct type *t)
{
	return int_type(t) ? tys(t) : "an integer literal (i64 at compile time)";
}

/* The integer in v, which must fit in type to (NULL: a literal). */
static int as_int(struct ev *ev, span at, struct cval *v, struct type *to, uint64_t *out)
{
	v = deref(v);
	if (!v || v->kind != CV_INT) {
		ct_error(ev, at, "expected an integer at compile time");
		return -1;
	}
	if (!fits((uint64_t)v->u.i, v->ty, to)) {
		char t[32];
		int_text(t, sizeof t, (uint64_t)v->u.i, v->ty);
		ct_error(ev, at, "%s does not fit in %s", t, int_name(to));
		return -1;
	}
	*out = (uint64_t)v->u.i;
	return 0;
}

static int arith_ovf(struct ev *ev, span at, uint64_t a, uint64_t b, int op, struct type *t)
{
	char x[32], y[32];
	int_text(x, sizeof x, a, t);
	int_text(y, sizeof y, b, t);
	ct_error(ev, at, "arithmetic overflow: %s %s %s does not fit in %s", x, tok_spelling(op), y,
		 int_name(t));
	return -1;
}

static int is_wrap(int op)
{
	return op == TOK_PLUS_WRAP || op == TOK_MINUS_WRAP || op == TOK_STAR_WRAP;
}

static int is_try(int op)
{
	return op == TOK_PLUS_TRY || op == TOK_MINUS_TRY || op == TOK_STAR_TRY;
}

/* a op b in type t. Returns 0, 1 for an overflow of a +? -? *? (no
 * error), or -1 after an error. */
static int int_op(struct ev *ev, span at, int op, uint64_t a, uint64_t b, uint64_t shift,
		  struct type *t, uint64_t *out)
{
	int w = ibits(t), sg = isigned(t), ovf = 0;
	int base = op;
	if (op == TOK_PLUS_WRAP || op == TOK_PLUS_TRY)
		base = TOK_PLUS;
	else if (op == TOK_MINUS_WRAP || op == TOK_MINUS_TRY)
		base = TOK_MINUS;
	else if (op == TOK_STAR_WRAP || op == TOK_STAR_TRY)
		base = TOK_STAR;

	if (is_wrap(op)) {
		uint64_t r = base == TOK_PLUS ? a + b : base == TOK_MINUS ? a - b : a * b;
		*out = sg ? sext(r, w) : r & umax(w);
		return 0;
	}
	switch (base) {
	case TOK_SHL: case TOK_SHR:
		if (shift >= (uint64_t)w) {
			ct_error(ev, at, "shift by %" PRIu64 " is too far for %s", shift, int_name(t));
			return -1;
		}
		if (base == TOK_SHL)
			*out = sg ? sext(a << shift, w) : (a << shift) & umax(w);
		else if (sg && (int64_t)a < 0)
			*out = ~(~a >> shift);
		else
			*out = a >> shift;
		return 0;
	case TOK_AMP: *out = a & b; return 0;
	case TOK_PIPE: *out = a | b; return 0;
	case TOK_CARET: *out = a ^ b; return 0;
	case TOK_SLASH: case TOK_PERCENT:
		if (b == 0) {
			ct_error(ev, at, "division by zero");
			return -1;
		}
		if (!sg) {
			*out = base == TOK_SLASH ? a / b : a % b;
			return 0;
		}
		if ((int64_t)b == -1) {  /* MIN / -1 overflows; MIN % -1 is 0 */
			if (base == TOK_PERCENT) {
				*out = 0;
				return 0;
			}
			if ((int64_t)a == smin(w))
				return arith_ovf(ev, at, a, b, op, t);
		}
		*out = (uint64_t)(base == TOK_SLASH ? (int64_t)a / (int64_t)b
						    : (int64_t)a % (int64_t)b);
		return 0;
	default:
		break;
	}
	if (!sg) {
		uint64_t r;
		if (base == TOK_PLUS)
			ovf = (r = a + b) < a;
		else if (base == TOK_MINUS)
			ovf = b > a, r = a - b;
		else
			ovf = a && (r = a * b) / a != b, r = a * b;
		ovf |= r > umax(w);
		*out = r;
	} else {
		int64_t x = (int64_t)a, y = (int64_t)b, r = 0;
		if (base == TOK_PLUS) {
			ovf = (y > 0 && x > INT64_MAX - y) || (y < 0 && x < INT64_MIN - y);
			if (!ovf)
				r = x + y;
		} else if (base == TOK_MINUS) {
			ovf = (y < 0 && x > INT64_MAX + y) || (y > 0 && x < INT64_MIN + y);
			if (!ovf)
				r = x - y;
		} else {
			if (x > 0)
				ovf = y > 0 ? x > INT64_MAX / y : y < INT64_MIN / x;
			else if (x < 0)
				ovf = y > 0 ? x < INT64_MIN / y : y != 0 && x < INT64_MAX / y;
			if (!ovf)
				r = x * y;
		}
		ovf |= r < smin(w) || r > smax(w);
		*out = (uint64_t)r;
	}
	if (!ovf)
		return 0;
	if (is_try(op))
		return 1;
	return arith_ovf(ev, at, a, b, op, t);
}

/* The integer type operator x computes in. Literals and untyped
 * constants stay untyped (64-bit, exact) until a typed operand or the
 * place they are stored in gives them a width, so `F_CPU / 16` is exact
 * even where the checker typed the expression u16. A shift takes its left
 * operand's type. Operators whose result depends on the width (+% -% *%,
 * +? -? *?, ~) use the type the checker gave the expression when the
 * operands have none. */
static struct type *op_type(struct node *x, int op, struct cval *l, struct cval *r)
{
	if (l && int_type(l->ty))
		return l->ty;
	if (r && int_type(r->ty) && op != TOK_SHL && op != TOK_SHR)
		return r->ty;
	if (is_wrap(op) || is_try(op) || op == TOK_TILDE) {
		struct type *t = x->ty ? strip_refs(x->ty) : NULL;
		if (t && t->kind == TY_OPTION)
			t = strip_refs(t->a);
		if (int_type(t))
			return t;
	}
	return NULL;
}

/* ---- floats -------------------------------------------------------------- */

static int float_type(const struct type *t)
{
	return t && t->kind == TY_FLOAT && (t->bits == 32 || t->bits == 64);
}

static uint64_t ct_f32_bits(float x)
{
	uint32_t w;
	memcpy(&w, &x, 4);
	return w;
}

static float ct_f32_of(uint64_t b)
{
	uint32_t w = (uint32_t)b;
	float x;
	memcpy(&x, &w, 4);
	return x;
}

static uint64_t ct_f64_bits(double x)
{
	uint64_t w;
	memcpy(&w, &x, 8);
	return w;
}

static double ct_f64_of(uint64_t b)
{
	double x;
	memcpy(&x, &b, 8);
	return x;
}

static double cv_to_f64(const struct cval *v)
{
	return v->ty && v->ty->bits == 64 ? ct_f64_of((uint64_t)v->u.i)
					  : (double)ct_f32_of((uint64_t)v->u.i);
}

static struct cval *cv_float_bits(struct ev *ev, uint64_t bits, struct type *ty, span at)
{
	struct cval *v = cv_new(ev, CV_FLOAT, ty, at);
	if (v)
		v->u.i = (int64_t)(ty->bits == 64 ? bits : (bits & UINT32_MAX));
	return v;
}

static struct cval *cv_float(struct ev *ev, double d, struct type *ty, span at)
{
	return cv_float_bits(ev, ty->bits == 64 ? ct_f64_bits(d) : ct_f32_bits((float)d), ty, at);
}

static struct cval *ct_decimal_float(struct ev *ev, struct node *x, struct type *t)
{
	const struct source_file *f = diag_file(x->sp.file);
	char buf[128];
	size_t n = 0;
	for (const char *s = f->text + x->sp.start, *e = f->text + x->sp.end;
	     s < e && n + 1 < sizeof buf; s++)
		if (*s != '_')
			buf[n++] = *s;
	buf[n] = 0;
	uint64_t bits = t->bits == 64 ? ct_f64_bits(strtod(buf, NULL))
				      : ct_f32_bits(strtof(buf, NULL));
	return cv_float_bits(ev, bits, t, x->sp);
}

/* Toward zero, saturating at t's bounds, NaN 0 (matches ir_lower.c). */
static uint64_t ct_float_to_int(double x, const struct type *t)
{
	int w = ibits(t), sg = isigned(t);
	if (x != x)
		return 0;
	if (w == 64) {
		if (sg) {
			if (x <= -9223372036854775808.0)
				return (uint64_t)INT64_MIN;
			if (x >= 9223372036854775808.0)
				return (uint64_t)INT64_MAX;
			return (uint64_t)(int64_t)x;
		}
		if (x <= 0.0)
			return 0;
		if (x >= 18446744073709551616.0)
			return UINT64_MAX;
		return (uint64_t)x;
	}
	double p = (double)(UINT64_C(1) << (w - 1));
	double lo = sg ? -p : 0.0, hi = sg ? p - 1.0 : 2.0 * p - 1.0;
	double clamped = x <= lo ? lo : x >= hi ? hi : x;
	return sg ? (uint64_t)(int64_t)clamped : (uint64_t)clamped;
}

static struct cval *float_op(struct ev *ev, struct node *x, int op, struct cval *l, struct cval *r)
{
	struct type *t = float_type(l->ty) ? l->ty : r->ty;
	if (!float_type(t))
		return ct_error(ev, x->sp, "'%s' needs typed floats at compile time",
				tok_spelling(op));
	double a = cv_to_f64(l), b = cv_to_f64(r);
	switch (op) {
	case TOK_LT: return cv_bool(ev, a < b, x->sp);
	case TOK_LT_EQ: return cv_bool(ev, a <= b, x->sp);
	case TOK_GT: return cv_bool(ev, a > b, x->sp);
	case TOK_GT_EQ: return cv_bool(ev, a >= b, x->sp);
	case TOK_PLUS: case TOK_MINUS: case TOK_STAR: case TOK_SLASH:
		if (t->bits == 64) {
			double res = op == TOK_PLUS ? a + b : op == TOK_MINUS ? a - b
				: op == TOK_STAR ? a * b : a / b;
			return cv_float_bits(ev, ct_f64_bits(res), t, x->sp);
		} else {
			float fa = ct_f32_of((uint64_t)l->u.i), fb = ct_f32_of((uint64_t)r->u.i);
			float res = op == TOK_PLUS ? fa + fb : op == TOK_MINUS ? fa - fb
				: op == TOK_STAR ? fa * fb : fa / fb;
			return cv_float_bits(ev, ct_f32_bits(res), t, x->sp);
		}
	default:
		return ct_error(ev, x->sp, "'%s' cannot combine %s values at compile time",
				tok_spelling(op), tys(t));
	}
}

static void print_float(FILE *out, const struct cval *v)
{
	char buf[48];
	if (v->ty && v->ty->bits == 64)
		snprintf(buf, sizeof buf, "%.17g", ct_f64_of((uint64_t)v->u.i));
	else
		snprintf(buf, sizeof buf, "%.9g", (double)ct_f32_of((uint64_t)v->u.i));
	fputs(buf, out);
	if (!strpbrk(buf, ".eni"))
		fputs(".0", out);
}

/* ---- equality ------------------------------------------------------------ */

static int cv_eq(struct cval *a, struct cval *b)
{
	a = deref(a);
	b = deref(b);
	if (a->kind != b->kind)
		return 0;
	switch (a->kind) {
	case CV_UNIT: return 1;
	case CV_BOOL: case CV_QTY: return a->u.i == b->u.i;
	case CV_INT: return num_cmp((uint64_t)a->u.i, a->ty, (uint64_t)b->u.i, b->ty) == 0;
	case CV_FLOAT: return cv_to_f64(a) == cv_to_f64(b);
	case CV_TYPE: return a->u.t == b->u.t;
	case CV_FN: return a->u.fn == b->u.fn;
	default:
		break;
	}
	if (a->tag != b->tag || a->u.agg.n != b->u.agg.n)
		return 0;
	for (uint32_t i = 0; i < a->u.agg.n; i++)
		if (!cv_eq(&a->u.agg.e[i], &b->u.agg.e[i]))
			return 0;
	return 1;
}

/* ---- coercion ------------------------------------------------------------ */

static int concrete(const struct type *t)
{
	return t && t->kind != TY_ERROR && t->kind != TY_GENERIC && t->kind != TY_NEVER &&
	       t->kind != TY_INTLIT;
}

/* v as a value of type t: integers take t's width (and must fit), an
 * array going into [T; ..N] gets room for N, aggregates take t as their
 * type. Returns v itself when nothing changes. */
static struct cval *coerce(struct ev *ev, span at, struct cval *v, struct type *t)
{
	if (!v || !concrete(t))
		return v;
	if (t->kind == TY_REF) {
		if (v->kind == CV_REF)
			return v;
		t = t->a;  /* a value where a reference reads it: transparent */
		if (!concrete(t))
			return v;
	} else if (v->kind == CV_REF && (t->kind == TY_INT || t->kind == TY_BOOL ||
					 t->kind == TY_FLOAT || t->kind == TY_UNITQ ||
					 t->kind == TY_BITS)) {
		v = deref(v);  /* a scalar read through a reference: its value (let x = r) */
	}
	struct cval *d = deref(v);
	switch (t->kind) {
	case TY_INT: {
		uint64_t bits;
		if (d->kind != CV_INT || d->ty == t)
			return v;
		if (as_int(ev, at, d, t, &bits) != 0)
			return NULL;
		return cv_int(ev, bits, t, at);
	}
	case TY_FLOAT:
		if (d->kind != CV_FLOAT)
			return ct_error(ev, at, "expected %s at compile time", tys(t));
		if (d->ty == t)
			return v;
		return cv_float(ev, cv_to_f64(d), t, at);
	case TY_ARRAY: {
		if (d->kind != CV_ARRAY)
			return v;
		/* into a capped array: its elements, the room growing on push */
		uint32_t cap = d->u.agg.cap;
		int same = d->ty == t;
		for (uint32_t i = 0; same && i < d->u.agg.n; i++)
			same = !concrete(t->a) || d->u.agg.e[i].ty == t->a ||
			       (t->a->kind == TY_REF && d->u.agg.e[i].kind == CV_REF);
		if (same)
			return v;
		if (t->sub == ARR_CAP && !t->decl && d->u.agg.n > t->len)
			return ct_error(ev, at, "%u elements do not fit in %s", d->u.agg.n, tys(t));
		struct cval *r = cv_agg(ev, CV_ARRAY, t, d->u.agg.n, cap, at);
		if (!r)
			return NULL;
		r->flags = d->flags;
		for (uint32_t i = 0; i < d->u.agg.n; i++) {
			struct cval *e = coerce(ev, at, &d->u.agg.e[i], t->a);
			if (!e || copy_into(ev, &r->u.agg.e[i], e, ev->level, at) != 0)
				return NULL;
		}
		return r;
	}
	case TY_OPTION: case TY_RESULT: case TY_TUPLE: {
		int kind = t->kind == TY_OPTION ? CV_OPTION : t->kind == TY_RESULT ? CV_RESULT
			: CV_TUPLE;
		if (d->kind != kind || d->ty == t)
			return v;
		struct cval *r = cv_agg(ev, kind, t, d->u.agg.n, 0, at);
		if (!r)
			return NULL;
		r->tag = d->tag;
		for (uint32_t i = 0; i < d->u.agg.n; i++) {
			struct type *et = kind == CV_TUPLE ? (i < t->n ? t->list[i] : NULL)
				: kind == CV_OPTION || d->tag == 0 ? t->a : t->b;
			struct cval *e = coerce(ev, at, &d->u.agg.e[i], et);
			if (!e || copy_into(ev, &r->u.agg.e[i], e, ev->level, at) != 0)
				return NULL;
		}
		return r;
	}
	case TY_STRUCT: case TY_ENUM:
		if ((d->kind == CV_STRUCT || d->kind == CV_ENUM) && !d->ty)
			d->ty = t;
		return v;
	default:
		return v;
	}
}

/* A copy of v as a value of type t, in a new cell of the current level. */
static struct cval *store_val(struct ev *ev, span at, struct cval *v, struct type *t)
{
	v = coerce(ev, at, v, t);
	return v ? copy(ev, v, ev->level, at) : NULL;
}

/* v as a value of type t, stored into the existing cell. */
static int store_into(struct ev *ev, span at, struct cval *cell, struct cval *v, struct type *t)
{
	v = coerce(ev, at, v, t);
	return v ? copy_into(ev, cell, v, cell->lvl, at) : -1;
}

/* ---- environment --------------------------------------------------------- */

static int bind(struct ev *ev, struct decl *d, struct cval *cell, span at)
{
	if (ev->n == CT_MAX_LOCALS) {
		ct_error(ev, at, "more than %d comptime locals are live at once", CT_MAX_LOCALS);
		return -1;
	}
	ev->env[ev->n++] = (struct bind){d, cell};
	return 0;
}

static struct cval *lookup(struct ev *ev, struct decl *d)
{
	for (uint32_t i = ev->n; i > ev->frame; i--)
		if (ev->env[i - 1].d == d)
			return ev->env[i - 1].cell;
	return NULL;
}

/* ---- consts -------------------------------------------------------------- */

/* The index of the field called name in the struct s, or -1. */
static int field_named(const struct node *s, const char *name)
{
	for (uint32_t i = 0, k = 0; s && i < s->n; i++) {
		if (s->list[i]->kind != N_FIELD)
			continue;
		if (!strcmp(s->list[i]->name, name))
			return (int)k;
		k++;
	}
	return -1;
}

/* The clock gyr.toml configures (docs/manifest.md §13): a device
 * manifest's DEVICE gets [target.PART] clock for its part, else [target]
 * clock, in place of the factory clock the manifest states. Everything
 * the clock derives is computed from DEVICE.clock, so it all follows. */
static void configured_clock(struct ev *ev, struct decl *d, struct cval *v)
{
	if (!ev->proj || strcmp(d->name, "DEVICE") || !d->mod ||
	    strncmp(d->mod->name, "hal.devices.", 12) || v->kind != CV_STRUCT || !d->ty)
		return;
	const struct project_cfg *cfg = &ev->proj->cfg;
	struct node *s = d->ty->kind == TY_STRUCT ? struct_node(d->ty) : NULL;
	int kn = field_named(s, "name"), kc = field_named(s, "clock");
	if (kn < 0 || kc < 0 || (uint32_t)kn >= v->u.agg.n || (uint32_t)kc >= v->u.agg.n)
		return;
	const struct cval *nm = &v->u.agg.e[kn];
	char part[32] = "";
	for (uint32_t i = 0; nm->kind == CV_ARRAY && i < nm->u.agg.n && i + 1 < sizeof part; i++)
		part[i] = (char)nm->u.agg.e[i].u.i;
	uint32_t hz = cfg->clock;
	for (uint32_t i = 0; i < cfg->nclocks; i++)
		if (!strcmp(cfg->clocks[i].part, part))
			hz = cfg->clocks[i].hz;
	struct cval *c = &v->u.agg.e[kc];
	if (hz && c->kind == CV_QTY)
		c->u.i = hz;
}

/* [std] tick (docs/exec.md §14.4): STD_TICK_US of a device manifest, of
 * hal.timer.tick and of exec.event gets it, in microseconds, in place of
 * its 0; the constants that make the tick (an AVR's TICK_PRESCALER, an
 * RP2's EXEC_TICK_US) follow. */
static void configured_tick(struct ev *ev, struct decl *d, struct cval *v)
{
	if (!ev->proj || strcmp(d->name, "STD_TICK_US") || !d->mod || v->kind != CV_INT ||
	    !ev->proj->cfg.tick_us || (strncmp(d->mod->name, "hal.devices.", 12) &&
	    strcmp(d->mod->name, "hal.timer.tick") && strcmp(d->mod->name, "exec.event")))
		return;
	v->u.i = ev->proj->cfg.tick_us;
}

/* A debug build (docs/stdlib.md, std.build): build.DEBUG is true under
 * [target] opt = "debug" or gyr build --debug, in place of its false, so
 * that a library's checks for its caller's mistakes cost nothing in
 * other builds. */
static void configured_debug(struct ev *ev, struct decl *d, struct cval *v)
{
	if (!ev->debug || strcmp(d->name, "DEBUG") || !d->mod || strcmp(d->mod->name, "build") ||
	    v->kind != CV_BOOL)
		return;
	v->u.i = 1;
}

static struct cval *const_value(struct ev *ev, struct decl *d, span use)
{
	if (d->cstate == 2)
		return d->val;
	if (d->cstate == 3) {  /* failed and reported */
		ev->flow = F_ABORT;
		return NULL;
	}
	if (d->cstate == 1)
		return ct_error(ev, use, "the value of constant '%s' depends on itself", d->name);
	if (!d->node || d->node->kind != N_BINDING || !d->node->c)
		return ct_error(ev, use, "constant '%s' has no value", d->name);
	struct ev saved = *ev;
	d->cstate = 1;
	ev->frame = ev->n;
	ev->tc.mod = d->mod;
	ev->ret = NULL;
	ev->origin = d->sp;
	ev->what = "constant";
	ev->what_name = d->name;
	uint64_t s0 = ev->steps;
	struct cval *v = eval(ev, d->node->c);
	if (ev->flow == F_UNWIND)
		ct_error(ev, d->node->c->sp, "'return ... from %s' found no call of '%s' inside the "
			 "value of '%s'", ev->unwind->name, ev->unwind->name, d->name);
	if (ev->flow == F_NONE && (v = coerce(ev, d->node->c->sp, v, d->ty)))
		v = copy(ev, v, LV_KEEP, d->node->c->sp);
	d->csteps = ev->steps - s0;
	enum flow fl = ev->flow;
	ev->frame = saved.frame;
	ev->n = saved.n;
	ev->tc.mod = saved.tc.mod;
	ev->ret = saved.ret;
	ev->origin = saved.origin;
	ev->what = saved.what;
	ev->what_name = saved.what_name;
	if (fl != F_NONE || !v) {
		d->cstate = 3;
		ev->flow = F_ABORT;
		return NULL;
	}
	configured_clock(ev, d, v);
	configured_tick(ev, d, v);
	configured_debug(ev, d, v);
	d->val = v;
	d->cstate = 2;
	return v;
}

/* ---- names --------------------------------------------------------------- */

static struct cval *type_val(struct ev *ev, struct type *t, span at)
{
	struct cval *v = cv_new(ev, CV_TYPE, t_type, at);
	if (v)
		v->u.t = t;
	return v;
}

static struct cval *name_value(struct ev *ev, struct node *x)
{
	struct decl *d = x->decl;
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	if (!d || d->kind == DK_ERROR)
		return ct_error(ev, x->sp, "'%s' cannot be evaluated", x->name ? x->name : "?");
	switch (d->kind) {
	case DK_LOCAL: case DK_PARAM: {
		struct cval *c = lookup(ev, d);
		if (!c)
			return ct_error(ev, x->sp, "%s '%s' is not known at compile time",
					d->kind == DK_PARAM ? "parameter" : "local", d->name);
		return c;
	}
	case DK_CONST:
		return const_value(ev, d, x->sp);
	case DK_STATIC:
		return ct_error(ev, x->sp, "static '%s' is not known at compile time; only "
				"constants are", d->name);
	case DK_REG:
		return ct_error(ev, x->sp, "register '%s' is read at run time; it has no "
				"compile-time value", d->name);
	case DK_FN: {
		struct cval *v = cv_new(ev, CV_FN, d->ty, x->sp);
		if (v)
			v->u.fn = d->node;
		return v;
	}
	case DK_STRUCT: case DK_ENUM: case DK_TYPE: case DK_GENERIC: case DK_BUILTIN: {
		if (d->kind == DK_BUILTIN && (!strcmp(d->name, "io") || !strcmp(d->name, "core") ||
					      !strcmp(d->name, "Some") || !strcmp(d->name, "Ok") ||
					      !strcmp(d->name, "Err")))
			return ct_error(ev, x->sp, "'%s' is not a value", d->name);
		if (d->kind == DK_BUILTIN && !strcmp(d->name, "None")) {
			struct type *t = x->ty ? strip_refs(x->ty) : NULL;
			return cv_agg(ev, CV_OPTION, t && t->kind == TY_OPTION ? t : NULL, 0, 0, x->sp);
		}
		struct type *t = eval_type(ev, x);
		return t ? type_val(ev, t, x->sp) : NULL;
	}
	default:
		return ct_error(ev, x->sp, "'%s' is not a value", d->name);
	}
}

/* ---- types as values ----------------------------------------------------- */

static int64_t eval_count(struct ev *ev, struct node *x)
{
	struct cval *v = eval(ev, x);
	uint64_t n;
	if (ev->flow || as_int(ev, x->sp, v, t_usize, &n) != 0)
		return -1;
	return (int64_t)n;
}

/* Evaluates x as a type: a type name, a type expression, a comptime
 * parameter or const holding a type, a type function's call, or the
 * expression-shaped type a type function's body ends with ([T; N],
 * [T; ..N], [T]). */
static struct type *eval_type(struct ev *ev, struct node *x)
{
	struct type *t, *e;
	int64_t n;
	if (!x)
		return t_unit;
	switch (x->kind) {
	case N_PAREN:
		return eval_type(ev, x->a);
	case N_BLOCK: {
		uint32_t top = ev->n;
		for (uint32_t i = 0; i + 1 < x->n; i++) {
			eval(ev, x->list[i]);
			if (ev->flow)
				return NULL;
		}
		t = x->n ? eval_type(ev, x->list[x->n - 1]) : t_unit;
		ev->n = top;
		return t;
	}
	case N_IDENT: case N_MEMBER: {
		struct decl *d = x->decl;
		while (d && d->kind == DK_IMPORT)
			d = d->target;
		if (d && (d->kind == DK_PARAM || d->kind == DK_LOCAL || d->kind == DK_CONST)) {
			struct cval *v = deref(name_value(ev, x));
			if (!v)
				return NULL;
			if (v->kind != CV_TYPE) {
				ct_error(ev, x->sp, "'%s' is not a type", d->name);
				return NULL;
			}
			return v->u.t;
		}
		if (!d) {
			struct cval *v = deref(eval(ev, x));
			if (!v)
				return NULL;
			if (v->kind == CV_TYPE)
				return v->u.t;
			ct_error(ev, x->sp, "expected a type");
			return NULL;
		}
		return ty_expr(&ev->tc, x);
	}
	case N_ARRAY:  /* [T] in an expression */
		if (x->n != 1)
			break;
		return (e = eval_type(ev, x->list[0])) ? t_array(e, ARR_FROZEN, 0, NULL) : NULL;
	case N_ARRAY_REPEAT: {  /* [T; N] or [T; ..N] in an expression */
		if (!(e = eval_type(ev, x->a)))
			return NULL;
		int cap = x->b->kind == N_RANGE && !x->b->a && x->b->b;
		if ((n = eval_count(ev, cap ? x->b->b : x->b)) < 0)
			return NULL;
		if (n > 0xffffff) {
			ct_error(ev, x->b->sp, "array length %" PRId64 " is out of range", n);
			return NULL;
		}
		return t_array(e, cap ? ARR_CAP : ARR_FIXED, (uint32_t)n, NULL);
	}
	case N_TY_ARRAY:
		if (!(e = eval_type(ev, x->a)))
			return NULL;
		switch (x->op) {
		case 0: return t_array(e, ARR_FROZEN, 0, NULL);
		case TOK_GROW: return t_array(e, ARR_GROW, 0, NULL);
		case TOK_GROW_SHRINK: return t_array(e, ARR_SHRINK, 0, NULL);
		default:
			if ((n = eval_count(ev, x->b)) < 0)
				return NULL;
			return t_array(e, x->op == TOK_DOTDOT ? ARR_CAP : ARR_FIXED, (uint32_t)n, NULL);
		}
	case N_TY_OPT:
		return (e = eval_type(ev, x->a)) ? t_option(e) : NULL;
	case N_TUPLE: case N_TY_TUPLE: {
		struct type *el[16];
		if (x->n > 16)
			break;
		for (uint32_t i = 0; i < x->n; i++)
			if (!(el[i] = eval_type(ev, x->list[i])))
				return NULL;
		return t_tuple(el, x->n);
	}
	case N_UNARY:
		if (x->op == TOK_KW_COMPTIME)
			return eval_type(ev, x->a);
		if (x->op == TOK_AMP)
			return (e = eval_type(ev, x->a)) ? t_ref(e, (x->flags & NF_MUT) != 0, NULL, NULL)
				: NULL;
		break;
	case N_TY_REF: case N_TY_FN: case N_TY_BITS: case N_TY_SHARED: case N_TY_VARMODE:
		return ty_expr(&ev->tc, x);
	case N_INST: {
		struct decl *d = x->a->decl;
		struct type *args[16];
		if (x->n > 16)
			break;
		for (uint32_t i = 0; i < x->n; i++)
			if (!(args[i] = eval_type(ev, x->list[i])))
				return NULL;
		if (d && d->kind == DK_BUILTIN && !strcmp(d->name, "Option") && x->n == 1)
			return t_option(args[0]);
		if (d && d->kind == DK_BUILTIN && !strcmp(d->name, "Result") && x->n == 2)
			return t_result(args[0], args[1]);
		if (d && (d->kind == DK_STRUCT || d->kind == DK_ENUM) && d->node->a &&
		    d->node->a->n == x->n)
			return t_named(d->kind == DK_STRUCT ? TY_STRUCT : TY_ENUM, d, args, x->n);
		return ty_expr(&ev->tc, x);
	}
	default:
		break;
	}
	struct cval *v = deref(eval(ev, x));
	if (!v)
		return NULL;
	if (v->kind != CV_TYPE) {
		ct_error(ev, x->sp, "expected a type");
		return NULL;
	}
	return v->u.t;
}

/* The all-zero value of t: what `undefined` is at compile time. */
static struct cval *zero(struct ev *ev, struct type *t, span at)
{
	t = t ? strip_refs(t) : NULL;
	if (!concrete(t))
		return ct_error(ev, at, "'undefined' needs a known type at compile time");
	switch (t->kind) {
	case TY_UNIT: return cv_new(ev, CV_UNIT, t, at);
	case TY_BOOL: return cv_bool(ev, 0, at);
	case TY_INT: return cv_int(ev, 0, t, at);
	case TY_FLOAT: return cv_float_bits(ev, 0, t, at);
	case TY_OPTION: return cv_agg(ev, CV_OPTION, t, 0, 0, at);
	case TY_ARRAY: {
		/* a capped array holds none and grows as it is pushed to, up to
		 * its capacity (§3: memory is what values hold) */
		uint32_t n = t->sub == ARR_FIXED ? t->len : 0;
		uint32_t cap = t->sub == ARR_FIXED ? t->len : 0;
		if (t->decl)
			return ct_error(ev, at, "the length of %s is not known here", tys(t));
		struct cval *r = cv_agg(ev, CV_ARRAY, t, n, cap, at);
		for (uint32_t i = 0; r && i < n; i++) {
			struct cval *e = zero(ev, t->a, at);
			if (!e)
				return NULL;
			r->u.agg.e[i] = *e;
		}
		return r;
	}
	case TY_TUPLE: case TY_STRUCT: {
		struct type *ft[256];
		uint32_t n = t->kind == TY_TUPLE ? t->n : 0;
		if (t->kind == TY_STRUCT) {
			struct node *s = struct_node(t);
			for (uint32_t i = 0; s && i < s->n && n < 256; i++)
				if (s->list[i]->kind == N_FIELD)
					ft[n++] = field_type(t, s->list[i]);
		} else {
			memcpy(ft, t->list, n * sizeof *ft);
		}
		struct cval *r = cv_agg(ev, t->kind == TY_TUPLE ? CV_TUPLE : CV_STRUCT, t, n, 0, at);
		for (uint32_t i = 0; r && i < n; i++) {
			struct cval *e = zero(ev, ft[i], at);
			if (!e)
				return NULL;
			r->u.agg.e[i] = *e;
		}
		return r;
	}
	default:
		return ct_error(ev, at, "%s has no zero value at compile time", tys(t));
	}
}

/* ---- text ---------------------------------------------------------------- */

static struct cval *bytes_val(struct ev *ev, const uint8_t *b, size_t n, struct type *ty,
			      int text, span at)
{
	if (n > CT_MAX_ELEMS)
		return ct_error(ev, at, "%zu bytes is too large for a comptime value", n);
	struct cval *v = cv_agg(ev, CV_ARRAY, ty, (uint32_t)n, 0, at);
	if (!v)
		return NULL;
	v->flags = text ? CVF_TEXT : 0;
	for (size_t i = 0; i < n; i++) {
		v->u.agg.e[i].kind = CV_INT;
		v->u.agg.e[i].ty = t_u8;
		v->u.agg.e[i].u.i = b[i];
	}
	return v;
}

static struct cval *string_lit(struct ev *ev, struct node *x)
{
	uint32_t cap = x->sp.end - x->sp.start;
	uint8_t *buf = scratch(ev, cap);
	uint32_t n = lex_unescape(x->sp, buf, cap);
	struct cval *v;
	if (x->kind == N_BYTE) {
		v = cv_int(ev, n ? buf[0] : 0, t_u8, x->sp);
	} else {
		struct type *t = x->ty ? strip_refs(x->ty) : NULL;
		if (!t || (t->kind != TY_ARRAY && t->kind != TY_OPAQUE))
			t = t_array(t_u8, ARR_FROZEN, 0, NULL);
		v = bytes_val(ev, buf, n, t, x->kind == N_STRING, x->sp);
	}
	return v;
}

/* The bytes of a string-like value, NUL-terminated, into buf. */
static int text_of(struct ev *ev, span at, struct cval *v, char *buf, size_t cap)
{
	v = deref(v);
	if (!v || v->kind != CV_ARRAY) {
		ct_error(ev, at, "expected a string at compile time");
		return -1;
	}
	if (v->u.agg.n >= cap) {
		ct_error(ev, at, "a path of %u bytes is too long", v->u.agg.n);
		return -1;
	}
	for (uint32_t i = 0; i < v->u.agg.n; i++) {
		struct cval *b = deref(&v->u.agg.e[i]);
		if (b->kind != CV_INT || b->u.i <= 0 || b->u.i > 255) {
			ct_error(ev, at, "a path cannot contain a zero byte");
			return -1;
		}
		buf[i] = (char)b->u.i;
	}
	buf[v->u.agg.n] = 0;
	return 0;
}

/* ---- units --------------------------------------------------------------- */

static const struct {
	const char *name, *unit;
	int64_t scale;   /* base units per one */
} units[] = {
	{"h", "Duration", 3600000000000}, {"min", "Duration", 60000000000},
	{"s", "Duration", 1000000000}, {"ms", "Duration", 1000000}, {"us", "Duration", 1000},
	{"ns", "Duration", 1},
	{"mhz", "Frequency", 1000000}, {"khz", "Frequency", 1000}, {"hz", "Frequency", 1},
	{"baud", "Frequency", 1},
	{"v", "Voltage", 1000}, {"mv", "Voltage", 1},
	{"cycles", "Cycles", 1},
};

static int unit_index(const char *m)
{
	for (size_t i = 0; i < sizeof units / sizeof *units; i++)
		if (!strcmp(units[i].name, m))
			return (int)i;
	return -1;
}

/* 500.ms(), 3.3.v(): a quantity in its base unit, exactly. iv is the
 * receiver's value when it is not a decimal literal. */
static struct cval *unit_val(struct ev *ev, struct node *x, struct node *recv, int k,
			     struct cval *iv)
{
	int64_t whole = 0, frac = 0, div = 1, scale = units[k].scale;
	if (recv->kind == N_DECIMAL) {
		const struct source_file *f = diag_file(recv->sp.file);
		const char *s = f->text + recv->sp.start, *e = f->text + recv->sp.end;
		int after = 0;
		for (; s < e; s++) {
			if (*s == '_')
				continue;
			if (*s == '.') {
				after = 1;
				continue;
			}
			if (*s < '0' || *s > '9' || div > INT64_MAX / 10 / scale || whole > INT64_MAX / 10)
				return ct_error(ev, recv->sp, "this decimal is too long for a unit value");
			if (after)
				frac = frac * 10 + (*s - '0'), div *= 10;
			else
				whole = whole * 10 + (*s - '0');
		}
	} else {
		uint64_t u;
		if (as_int(ev, recv->sp, iv, NULL, &u) != 0)
			return NULL;
		whole = (int64_t)u;
	}
	if ((frac * scale) % div)
		return ct_error(ev, x->sp, "this value is not a whole number of the base unit of "
				"%s", units[k].unit);
	if (whole > INT64_MAX / scale || whole < INT64_MIN / scale)
		return ct_error(ev, x->sp, "this %s is too large", units[k].unit);
	struct cval *r = cv_new(ev, CV_QTY, t_unitq(units[k].unit), x->sp);
	if (r)
		r->u.i = whole * scale + frac * scale / div;
	return r;
}

/* ---- patterns ------------------------------------------------------------ */

static int is_underscore(struct node *x)
{
	return x->kind == N_IDENT && x->name && x->name[0] == '_' && x->name[1] == 0;
}

static int variant_index(struct node *en, const char *name)
{
	for (uint32_t i = 0; en && i < en->n; i++)
		if (en->list[i]->name == name)
			return (int)i;
	return -1;
}

/* The enum a MEMBER names a variant of (E.V with E an enum), or NULL. */
static struct decl *variant_enum(struct node *callee)
{
	if (!callee || callee->kind != N_MEMBER || callee->decl)
		return NULL;
	struct decl *d = callee->a->kind == N_IDENT || callee->a->kind == N_MEMBER
		? callee->a->decl : NULL;
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	return d && d->kind == DK_ENUM ? d : NULL;
}

static int field_index(struct node *s, const char *name)
{
	for (uint32_t i = 0, k = 0; s && i < s->n; i++) {
		if (s->list[i]->kind != N_FIELD && s->kind == N_STRUCT)
			continue;
		if (s->list[i]->name == name)
			return (int)k;
		k++;
	}
	return -1;
}

static struct cval *range_elem(struct cval *r, int hi)
{
	return r->tag & (hi ? 2 : 1) ? &r->u.agg.e[hi] : NULL;
}

/* Does v match pattern x? Binds its names when it does. -1: aborted. */
static int match(struct ev *ev, struct node *x, struct cval *v)
{
	struct cval *d = deref(v);
	if (!step(ev, x))
		return -1;
	switch (x->kind) {
	case N_PAREN:
		return match(ev, x->a, v);
	case N_IDENT:
		if (is_underscore(x))
			return 1;
		if (is_binding_ident(x)) {
			struct cval *c = store_val(ev, x->sp, v, x->ty);
			return c && bind(ev, x->decl, c, x->sp) == 0 ? 1 : -1;
		}
		if (x->decl && x->decl->kind == DK_BUILTIN && !strcmp(x->decl->name, "None"))
			return d->kind == CV_OPTION && d->tag == 0;
		break;
	case N_BINARY:
		if (x->op == TOK_PIPE) {
			uint32_t top = ev->n;
			int r = match(ev, x->a, v);
			if (r)
				return r;
			ev->n = top;
			return match(ev, x->b, v);
		}
		break;
	case N_RANGE: {
		struct cval *lo = x->a ? eval(ev, x->a) : NULL, *hi = NULL;
		if (ev->flow || (x->b && (hi = eval(ev, x->b), ev->flow)))
			return -1;
		if (d->kind != CV_INT)
			return 0;
		if (lo && num_cmp((uint64_t)d->u.i, d->ty, (uint64_t)deref(lo)->u.i, deref(lo)->ty) < 0)
			return 0;
		return !hi || num_cmp((uint64_t)d->u.i, d->ty, (uint64_t)deref(hi)->u.i,
				      deref(hi)->ty) < 0;
	}
	case N_TUPLE:
		if (d->kind != CV_TUPLE || d->u.agg.n != x->n)
			return 0;
		for (uint32_t i = 0; i < x->n; i++) {
			int r = match(ev, x->list[i], &d->u.agg.e[i]);
			if (r <= 0)
				return r;
		}
		return 1;
	case N_ARRAY: {
		uint32_t fixed = 0, rest = UINT32_MAX;
		if (d->kind != CV_ARRAY)
			return 0;
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_REST)
				rest = i;
			else
				fixed++;
		if (rest == UINT32_MAX ? d->u.agg.n != fixed : d->u.agg.n < fixed)
			return 0;
		uint32_t tail = rest == UINT32_MAX ? 0 : x->n - rest - 1;
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *e = x->list[i];
			int r;
			if (e->kind == N_REST) {
				if (!e->decl)
					continue;
				uint32_t n = d->u.agg.n - fixed;
				struct cval *s = cv_agg(ev, CV_ARRAY, NULL, n, 0, e->sp);
				if (!s)
					return -1;
				memcpy(s->u.agg.e, d->u.agg.e + rest, n * sizeof *s->u.agg.e);
				struct cval *ref = cv_new(ev, CV_REF, e->ty, e->sp);
				if (!ref)
					return -1;
				ref->u.ref = s;
				if (bind(ev, e->decl, ref, e->sp) != 0)
					return -1;
				continue;
			}
			uint32_t at = rest == UINT32_MAX || i < rest ? i : d->u.agg.n - tail + (i - rest - 1);
			if ((r = match(ev, e, &d->u.agg.e[at])) <= 0)
				return r;
		}
		return 1;
	}
	case N_CALL: {
		struct node *callee = x->a;
		struct decl *cd = callee->decl;
		uint32_t want_tag;
		if (cd && cd->kind == DK_BUILTIN && (!strcmp(cd->name, "Some") ||
						     !strcmp(cd->name, "Ok") || !strcmp(cd->name, "Err"))) {
			int some = cd->name[0] == 'S';
			if (d->kind != (some ? CV_OPTION : CV_RESULT))
				return 0;
			want_tag = some ? 1 : cd->name[0] == 'O' ? 0 : 1;
			if (d->tag != want_tag)
				return 0;
		} else if (variant_enum(callee)) {
			int k = variant_index(variant_enum(callee)->node, callee->name);
			if (d->kind != CV_ENUM || (int)d->tag != k)
				return 0;
		} else {
			break;
		}
		for (uint32_t i = 0, k = 0; i < x->n; i++) {
			if (x->list[i]->kind == N_REST)
				continue;
			if (k >= d->u.agg.n)
				return 0;
			int r = match(ev, x->list[i], &d->u.agg.e[k++]);
			if (r <= 0)
				return r;
		}
		return 1;
	}
	case N_STRUCT_LIT: {
		struct decl *ed = variant_enum(x->a);
		struct node *fields;
		if (ed) {
			int k = variant_index(ed->node, x->a->name);
			if (d->kind != CV_ENUM || (int)d->tag != k)
				return 0;
			fields = ed->node->list[k];
		} else if (x->a->decl && x->a->decl->kind == DK_STRUCT && d->kind == CV_STRUCT) {
			fields = x->a->decl->node;
		} else {
			return 0;
		}
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *fp = x->list[i];
			if (fp->kind != N_FIELD_INIT)
				continue;
			int k = field_index(fields, fp->name);
			if (k < 0 || (uint32_t)k >= d->u.agg.n)
				return 0;
			int r;
			if (fp->a) {
				r = match(ev, fp->a, &d->u.agg.e[k]);
			} else {
				struct cval *c = store_val(ev, fp->sp, &d->u.agg.e[k], fp->ty);
				r = c && bind(ev, fp->decl, c, fp->sp) == 0 ? 1 : -1;
			}
			if (r <= 0)
				return r;
		}
		return 1;
	}
	default:
		break;
	}
	/* A literal, a constant or a unit variant: compare by value. */
	struct cval *p = eval(ev, x);
	if (ev->flow)
		return -1;
	return cv_eq(p, d);
}

/* A condition: a bool expression or `let pattern = value` (which binds
 * into the current scope). 1 true, 0 false, -1 aborted. */
static int condition(struct ev *ev, struct node *x)
{
	if (x->kind == N_LET_COND) {
		struct cval *v = eval(ev, x->b);
		return ev->flow ? -1 : match(ev, x->a, v);
	}
	struct cval *v = deref(eval(ev, x));
	if (ev->flow)
		return -1;
	if (!v || v->kind != CV_BOOL) {
		ct_error(ev, x->sp, "expected a bool at compile time");
		return -1;
	}
	return (int)v->u.i;
}

/* ---- places -------------------------------------------------------------- */

/* The cell x names, or NULL: an error when ev->flow is set, else x is not
 * a place (a temporary). */
static struct cval *place(struct ev *ev, struct node *x)
{
	switch (x->kind) {
	case N_PAREN:
		return place(ev, x->a);
	case N_IDENT:
		return name_value(ev, x);
	case N_MEMBER: {
		if (x->decl)
			return name_value(ev, x);
		if (variant_enum(x))
			return NULL;
		struct cval *b = place(ev, x->a);
		if (ev->flow)
			return NULL;
		if (!b && !(b = eval(ev, x->a)))
			return NULL;
		b = deref(b);
		if (b->kind == CV_STRUCT) {
			int k = field_index(struct_node(b->ty ? b->ty : strip_refs(x->a->ty)), x->name);
			if (k >= 0 && (uint32_t)k < b->u.agg.n)
				return &b->u.agg.e[k];
		} else if (b->kind == CV_TUPLE) {
			char *end;
			unsigned long k = strtoul(x->name, &end, 10);
			if (!*end && k < b->u.agg.n)
				return &b->u.agg.e[k];
		} else if (b->kind == CV_ARRAY && !strcmp(x->name, "len")) {
			return cv_int(ev, b->u.agg.n, t_usize, x->sp);  /* read only */
		}
		return ct_error(ev, x->nsp, "field '%s' cannot be read at compile time", x->name);
	}
	case N_INDEX: {
		if (x->b->kind == N_RANGE)
			return NULL;
		struct cval *b = place(ev, x->a);
		if (ev->flow)
			return NULL;
		if (!b && !(b = eval(ev, x->a)))
			return NULL;
		b = deref(b);
		struct cval *iv = eval(ev, x->b);
		uint64_t i;
		if (ev->flow || as_int(ev, x->b->sp, iv, NULL, &i) != 0)
			return NULL;
		if (b->kind != CV_ARRAY)
			return ct_error(ev, x->a->sp, "cannot index this value at compile time");
		if ((int64_t)i < 0 || i >= b->u.agg.n)
			return ct_error(ev, x->b->sp, "index %" PRId64 " is out of bounds for an array "
					"of length %u", (int64_t)i, b->u.agg.n);
		return &b->u.agg.e[i];
	}
	default:
		return NULL;
	}
}

/* target = v, v of type vt (NULL: not known). */
static int assign_to(struct ev *ev, struct node *target, struct cval *v, const struct type *vt)
{
	struct cval *cell = place(ev, target);
	if (ev->flow)
		return -1;
	if (!cell) {
		ct_error(ev, target->sp, "cannot assign to this at compile time");
		return -1;
	}
	struct type *t = target->ty;
	int through = v->kind != CV_REF || assigns_through(t, vt);
	if (cell->kind == CV_REF && through)
		cell = v->kind == CV_REF ? cell->u.ref : deref(cell);
	if (t && t->kind == TY_REF && through)
		t = t->a;
	return store_into(ev, target->sp, cell, v, t);
}

/* ---- calls --------------------------------------------------------------- */

static int is_type_fn(struct node *fn)
{
	return fn->b && fn->b->kind == N_IDENT && fn->b->name && !strcmp(fn->b->name, "type");
}

static struct type *fn_type(struct node *fn)
{
	struct type *t = fn->decl ? fn->decl->ty : fn->ty;
	return t && t->kind == TY_FN ? t : NULL;
}

/* ---- comptime built-ins (docs/comptime.md §7) ------------------------------ */

static int is_intrinsic(const struct node *fn)
{
	for (uint32_t i = 0; fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == ATTR_INTRINSIC + 1)
			return 1;
	return 0;
}

/* A Span value as a span: a struct whose first three fields are file,
 * start and end (std.program's Span, docs/program.md §5). */
static int span_of(struct cval *v, span *out)
{
	v = deref(v);
	if (!v || v->kind != CV_STRUCT || v->u.agg.n < 3)
		return -1;
	out->file = (uint32_t)deref(&v->u.agg.e[0])->u.i;
	out->start = (uint32_t)deref(&v->u.agg.e[1])->u.i;
	out->end = (uint32_t)deref(&v->u.agg.e[2])->u.i;
	return out->file < diag_file_count() ? 0 : -1;
}

/* A byte array's text, NUL-terminated and cut at cap. */
static void bytes_text(struct cval *v, char *buf, size_t cap)
{
	size_t n = 0;
	v = deref(v);
	for (uint32_t i = 0; v && v->kind == CV_ARRAY && i < v->u.agg.n && n + 1 < cap; i++)
		buf[n++] = (char)deref(&v->u.agg.e[i])->u.i;
	buf[n] = 0;
}

/* error_at(at: Span, msg: &[u8]) -> never and error_note(at, msg, note_at,
 * note) -> never: the error is the user's, at the span the library names
 * (a token of a program body), with no note pointing into the library. */
static struct cval *ct_intrinsic(struct ev *ev, struct node *at, struct node *fn,
				 struct cval **args, uint32_t n)
{
	char msg[512], note[512];
	span sp, nsp;
	int err = !strcmp(fn->name, "error_at"), en = !strcmp(fn->name, "error_note");
	if ((err && n == 2) || (en && n == 4)) {
		if (span_of(args[0], &sp) != 0 || (en && span_of(args[2], &nsp) != 0))
			return ct_error(ev, at->sp, "%s: the span names no file", fn->name);
		bytes_text(args[1], msg, sizeof msg);
		if (ev->flow != F_ABORT) {
			error_at(sp, "%s", msg);
			if (en) {
				bytes_text(args[3], note, sizeof note);
				note_at(nsp, "%s", note);
			}
		}
		ev->flow = F_ABORT;
		return NULL;
	}
	return ct_error(ev, at->sp, "'%s' is declared #[intrinsic], but the comptime interpreter "
			"has no built-in of that name", fn->name);
}

static struct cval *call_fn(struct ev *ev, struct node *at, struct node *fn,
			    struct cval **args, uint32_t n)
{
	const char *name = fn->name ? fn->name : "?";
	diag_mark_evaluated(fn->sp.file);
	if (!fn->c && fn->decl && fn->decl->mod && fn->decl->mod->std && is_intrinsic(fn))
		return ct_intrinsic(ev, at, fn, args, n);
	if (!fn->c)
		return ct_error(ev, at->sp, "function '%s' has no body here and cannot run at "
				"compile time", name);
	if (fn->flags & NF_ASYNC)
		return ct_error(ev, at->sp, "async function '%s' cannot run at compile time", name);
	if (ev->calls >= CT_MAX_CALLS)
		return ct_error(ev, at->sp, "comptime calls nest deeper than %d; does '%s' recurse "
				"without end?", CT_MAX_CALLS, name);
	if (n != fn->n)
		return ct_error(ev, at->sp, "'%s' takes %u arguments, %u given", name, fn->n, n);
	struct type *ft = fn_type(fn);
	uint32_t top = ev->n, frame = ev->frame;
	struct module *mod = ev->tc.mod;
	struct type *ret = ev->ret;
	struct cval *cells[CT_MAX_ARGS];
	for (uint32_t i = 0; i < n; i++) {
		struct type *pt = ft && i < ft->n ? ft->list[i] : NULL;
		if (!(cells[i] = store_val(ev, at->sp, args[i], pt)))
			return NULL;
	}
	ev->frame = ev->n;
	for (uint32_t i = 0; i < n; i++)
		if (fn->list[i]->decl && bind(ev, fn->list[i]->decl, cells[i], at->sp) != 0)
			return NULL;
	if (fn->decl)
		ev->tc.mod = fn->decl->mod;
	ev->ret = ft ? ft->a : NULL;
	ev->calls++;
	struct cval *r;
	if (is_type_fn(fn)) {
		struct type *t = eval_type(ev, fn->c);
		r = t ? type_val(ev, t, at->sp) : NULL;
	} else {
		r = eval(ev, fn->c);
		if (ev->flow == F_RETURN || (ev->flow == F_UNWIND && ev->unwind == fn)) {
			ev->flow = F_NONE;  /* return … from: the innermost call of f */
			r = ev->flowval;
		}
	}
	ev->calls--;
	if (ev->flow == F_NONE && r)
		r = coerce(ev, at->sp, r, ev->ret);
	ev->n = top;
	ev->frame = frame;
	ev->tc.mod = mod;
	ev->ret = ret;
	return ev->flow ? NULL : r;
}

/* The method name of type t (a struct or enum), as the checker finds it:
 * a function of t's module or the caller's whose first parameter is t. */
static struct node *method_of(struct ev *ev, struct type *t, const char *name)
{
	struct module *mods[2] = {t->decl->mod, ev->tc.mod};
	for (int i = 0; i < 2; i++) {
		struct decl *m = mods[i] ? symtab_get(&mods[i]->items, name) : NULL;
		if (!m || m->kind != DK_FN || !m->node || m->node->n == 0 || !m->ty ||
		    m->ty->kind != TY_FN || !m->ty->n)
			continue;
		struct type *p0 = strip_refs(m->ty->list[0]);
		if (p0->kind == t->kind && p0->decl == t->decl)
			return m->node;
	}
	return NULL;
}

/* Arguments in parameter order: positional ones fill the free slots,
 * named ones go where their name says. */
static int gather_args(struct ev *ev, struct node *x, struct node *fn, uint32_t first,
		       struct cval **out, uint32_t np)
{
	struct node *slot[CT_MAX_ARGS] = {0};
	uint32_t pos = first;
	if (np > CT_MAX_ARGS) {
		ct_error(ev, x->sp, "too many arguments");
		return -1;
	}
	if (x->b) {
		ct_error(ev, x->b->sp, "a trailing block cannot run at compile time");
		return -1;
	}
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i];
		if (a->kind == N_NAMED_ARG) {
			for (uint32_t j = 0; fn && j < np; j++)
				if (fn->list[j]->name == a->name)
					slot[j] = a->a;
			continue;
		}
		while (pos < np && slot[pos])
			pos++;
		if (pos < np)
			slot[pos++] = a;
	}
	for (uint32_t j = first; j < np; j++) {
		if (!slot[j]) {
			ct_error(ev, x->sp, "missing argument at compile time");
			return -1;
		}
	}
	/* Evaluate in the order written. */
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *a = x->list[i]->kind == N_NAMED_ARG ? x->list[i]->a : x->list[i];
		for (uint32_t j = first; j < np; j++)
			if (slot[j] == a && !(out[j] = eval(ev, a)))
				return -1;
	}
	return 0;
}

static struct cval *call_user(struct ev *ev, struct node *x, struct node *fn, struct cval *recv)
{
	struct cval *args[CT_MAX_ARGS];
	uint32_t first = 0;
	/* std.cpu (docs/simd.md §9): require is the checker's record of a build
	 * fact, nothing at comptime; has is known per function when it is
	 * lowered, never here. */
	if (!fn->c && !recv && fn->decl && fn->decl->mod && fn->decl->mod->std && is_intrinsic(fn) &&
	    fn->name && (!strcmp(fn->decl->mod->name, "cpu") || !strcmp(fn->decl->mod->name, "std.cpu"))) {
		if (!strcmp(fn->name, "require"))
			return unit(ev);
		return ct_error(ev, x->sp, "cpu.has is known per function when it is lowered (a "
				"#[dispatch] body's feature), not at comptime (docs/stdlib.md)");
	}
	/* hw.has(T) (docs/accel.md §7): its argument names a trait, which is
	 * no value: asked of the part's manifest by the trait's declaration. */
	if (!fn->c && !recv && fn->decl && fn->decl->mod && fn->decl->mod->std && is_intrinsic(fn) &&
	    fn->name && !strcmp(fn->name, "has") && x->n == 1) {
		struct node *a = x->list[0];
		while (a && a->kind == N_PAREN)
			a = a->a;
		struct decl *d = a && (a->kind == N_IDENT || a->kind == N_MEMBER) ? a->decl : NULL;
		int r = accel_has(ev->p, d);
		if (r < 0)
			return ct_error(ev, a ? a->sp : x->sp, "hw.has takes an accelerated trait, as in "
					"hw.has(Sha256): a trait of a module of the standard library "
					"that states its ACCEL (docs/concept.md)");
		return cv_bool(ev, r, x->sp);
	}
	if (fn->n > CT_MAX_ARGS)
		return ct_error(ev, x->sp, "too many parameters");
	if (recv) {
		args[0] = recv;
		first = 1;
	}
	if (gather_args(ev, x, fn, first, args, fn->n) != 0)
		return NULL;
	return call_fn(ev, x, fn, args, fn->n);
}

static struct cval *some(struct ev *ev, int kind, uint32_t tag, struct cval *v, struct type *t,
			 span at)
{
	struct cval *r = cv_agg(ev, kind, t, v ? 1 : 0, 0, at);
	if (!r)
		return NULL;
	r->tag = tag;
	if (v && copy_into(ev, &r->u.agg.e[0], v, ev->level, at) != 0)
		return NULL;
	return r;
}

/* CSV: rows end at \n (a \r before it is dropped), fields at commas;
 * "..." quotes a field, "" in it is one quote. */
static struct cval *csv_val(struct ev *ev, const uint8_t *b, size_t n, struct type *t, span at)
{
	struct type *row_t = t && t->kind == TY_ARRAY ? t->a : NULL;
	struct type *str = row_t && row_t->kind == TY_ARRAY ? row_t->a : NULL;
	uint32_t nrows = 0;
	for (size_t i = 0; i < n; i++)
		nrows += b[i] == '\n' || i + 1 == n;
	struct cval *rows = cv_agg(ev, CV_ARRAY, t, 0, nrows, at);
	uint8_t *field = scratch(ev, n + 1);
	size_t i = 0;
	while (rows && i < n) {
		uint32_t nf = 1;
		int q = 0;
		size_t j;
		for (j = i; j < n && (q || b[j] != '\n'); j++) {
			if (b[j] == '"')
				q = !q;
			else if (b[j] == ',' && !q)
				nf++;
		}
		size_t end = j > i && b[j - 1] == '\r' ? j - 1 : j;
		struct cval *row = cv_agg(ev, CV_ARRAY, row_t, nf, 0, at);
		if (!row)
			break;
		uint32_t k = 0;
		size_t fl = 0;
		q = 0;
		for (size_t c = i; c <= end && row; c++) {
			if (c == end || (b[c] == ',' && !q)) {
				struct cval *s = bytes_val(ev, field, fl, str, 1, at);
				if (!s) {
					row = NULL;
					break;
				}
				row->u.agg.e[k++] = *s;
				fl = 0;
			} else if (b[c] == '"') {
				if (q && c + 1 < end && b[c + 1] == '"')
					field[fl++] = b[++c];
				else
					q = !q;
			} else {
				field[fl++] = b[c];
			}
		}
		if (!row)
			break;
		rows->u.agg.e[rows->u.agg.n++] = *row;
		i = j + 1;
	}
	return ev->flow ? NULL : rows;
}

static struct cval *io_call(struct ev *ev, struct node *x)
{
	const char *m = x->a->name;
	char path[CT_MAX_PATH], err[CT_MAX_PATH + 256];
	if (!strcmp(m, "exec"))
		return ct_error(ev, x->sp, "io.exec is refused in Phase 1");
	if (x->n != 1)
		return ct_error(ev, x->sp, "io.%s takes one argument", m);
	struct cval *pv = eval(ev, x->list[0]);
	if (ev->flow || text_of(ev, x->list[0]->sp, pv, path, sizeof path) != 0)
		return NULL;
	size_t len;
	/* Each byte becomes a value: that is what the budget has to hold. */
	size_t room = (size_t)((ev->memory - ev->bytes) / sizeof(struct cval));
	uint8_t *buf = ct_read_file(ev->proj, &ev->lv[ev->level], path, room, &len, err,
				    sizeof err);
	if (!buf)
		return ct_error(ev, x->list[0]->sp, "io.%s: %s", m, err);
	struct type *t = x->ty ? strip_refs(x->ty) : NULL;
	struct cval *v = !strcmp(m, "read_csv") ? csv_val(ev, buf, len, t, x->sp)
		: bytes_val(ev, buf, len, t, !strcmp(m, "read"), x->sp);
	return v;
}

static long from_bytes(struct ev *ev, span at, const uint8_t *b, size_t n, struct type *t,
		       struct cval *out);

/* bytes.as(T): the bytes read as values of T laid out back to back ([T]),
 * or as one [T; N] or T, which must use them all. */
static struct cval *as_call(struct ev *ev, struct node *x, struct cval *recv)
{
	struct cval *r = deref(recv);
	if (x->n != 1)
		return ct_error(ev, x->sp, "'as' takes one type");
	struct type *t = eval_type(ev, x->list[0]);
	if (!t)
		return NULL;
	if (r->kind != CV_ARRAY)
		return ct_error(ev, x->sp, "'as' reads bytes; this is not a byte array");
	size_t n = r->u.agg.n;
	uint8_t *b = scratch(ev, n);
	for (size_t i = 0; i < n; i++)
		b[i] = (uint8_t)deref(&r->u.agg.e[i])->u.i;
	struct cval *v = NULL;
	struct type *el = t->kind == TY_ARRAY && t->sub == ARR_FROZEN ? t->a : NULL;
	if (el) {
		if (type_layout(el) != 0 || el->varsize || el->size == 0) {
			ct_error(ev, x->sp, "%s has no fixed size to read bytes as", tys(el));
		} else if (n % el->size) {
			ct_error(ev, x->sp, "%zu bytes are not a whole number of %s (%u bytes each)", n,
				 tys(el), el->size);
		} else if ((v = cv_agg(ev, CV_ARRAY, t, (uint32_t)(n / el->size), 0, x->sp))) {
			for (uint32_t i = 0; v && i < v->u.agg.n; i++)
				if (from_bytes(ev, x->sp, b + (size_t)i * el->size, el->size, el,
					       &v->u.agg.e[i]) < 0)
					v = NULL;
		}
	} else if (type_layout(t) != 0 || t->varsize) {
		ct_error(ev, x->sp, "%s has no fixed size to read bytes as", tys(t));
	} else if (n != t->size) {
		ct_error(ev, x->sp, "%zu bytes cannot be read as %s, which is %u bytes", n, tys(t),
			 t->size);
	} else if ((v = cv_new(ev, CV_UNIT, NULL, x->sp)) && from_bytes(ev, x->sp, b, n, t, v) < 0) {
		v = NULL;
	}
	return ev->flow ? NULL : v;
}

static struct cval *array_method(struct ev *ev, struct node *x, struct cval *recv_cell)
{
	const char *m = x->a->name;
	struct cval *a = deref(recv_cell);
	span at = x->sp;
	if (!strcmp(m, "len"))
		return cv_int(ev, a->u.agg.n, t_usize, at);
	if (!strcmp(m, "is_empty"))
		return cv_bool(ev, a->u.agg.n == 0, at);
	if (!strcmp(m, "as"))
		return as_call(ev, x, a);
	if (!strcmp(m, "clear")) {
		a->u.agg.n = 0;
		return unit(ev);
	}
	if (!strcmp(m, "pop")) {
		struct type *t = x->ty ? strip_refs(x->ty) : NULL;
		if (!a->u.agg.n)
			return some(ev, CV_OPTION, 0, NULL, t, at);
		return some(ev, CV_OPTION, 1, &a->u.agg.e[--a->u.agg.n], t, at);
	}
	if (!strcmp(m, "push")) {
		struct type *at_ = a->ty;
		int capped = at_ && at_->kind == TY_ARRAY && at_->sub == ARR_CAP;
		if (x->n != 1)
			return ct_error(ev, at, "push takes one value");
		struct cval *v = eval(ev, x->list[0]);
		if (ev->flow || !(v = coerce(ev, x->list[0]->sp, v, at_ ? at_->a : NULL)))
			return NULL;
		if (capped && a->u.agg.n >= at_->len)  /* full: push gives None */
			return some(ev, CV_OPTION, 0, NULL, x->ty ? strip_refs(x->ty) : NULL, at);
		if (a->u.agg.n == a->u.agg.cap) {
			/* the room doubles, a capped array's up to its capacity */
			uint32_t cap = a->u.agg.cap ? a->u.agg.cap * 2 : 8;
			if (capped && cap > at_->len)
				cap = at_->len;
			struct cval *e = elems(ev, a->lvl, cap, at);  /* owned like the array */
			if (!e)
				return NULL;
			if (a->u.agg.n)
				memcpy(e, a->u.agg.e, a->u.agg.n * sizeof *e);
			a->u.agg.e = e;
			a->u.agg.cap = cap;
		}
		if (copy_into(ev, &a->u.agg.e[a->u.agg.n], v, a->lvl, at) != 0)
			return NULL;
		a->u.agg.n++;
		struct cval *u = unit(ev);
		return capped ? some(ev, CV_OPTION, 1, u, x->ty ? strip_refs(x->ty) : NULL, at) : u;
	}
	return ct_error(ev, x->a->nsp, "method '%s' of an array cannot run at compile time", m);
}

/* x.abs(), a.min(b), ... (enum int_method) on the integer v; t is the
 * call's type. Its operands take the receiver's type, or, untyped, the
 * call's or the first argument's (as check.c chose). */
static struct cval *int_method_val(struct ev *ev, struct node *x, struct cval *v, struct type *t)
{
	int k = int_method_of(x->a->name);
	struct type *ot = int_type(v->ty) ? v->ty : NULL, *u32 = t_uint_bits(32);
	int same = k != IM_ABS_DIFF && k != IM_COUNT_ONES && k != IM_LEADING_ZEROS &&
		k != IM_TRAILING_ZEROS;
	if (!ot && same && int_type(t))
		ot = t;
	if (!ot && x->n && k != IM_POW && int_type(x->list[0]->ty))
		ot = x->list[0]->ty;
	uint64_t arg[2] = {0, 0}, r;
	if (ot && !(v = coerce(ev, x->a->a->sp, v, ot)))
		return NULL;
	for (uint32_t i = 0; i < x->n && i < 2; i++) {
		struct cval *a = eval(ev, x->list[i]);
		if (ev->flow || !a || !(a = coerce(ev, x->list[i]->sp, deref(a), k == IM_POW ? u32 : ot)))
			return NULL;
		arg[i] = (uint64_t)a->u.i;
	}
	int w = ot ? (ot->bits ? ot->bits : (int)TARGET_USIZE_BITS) : 0;
	if (!int_method_eval(k, w, !ot || (ot->flags & INT_SIGNED), (uint64_t)v->u.i, arg[0], arg[1],
			     &r))
		return ct_error(ev, x->sp, "'%s' traps here: %s", x->a->name,
				k == IM_REM_EUCLID || k == IM_DIV_EUCLID ? "division by zero or overflow"
				: "the result overflows");
	return cv_int(ev, r, int_type(t) ? t : ot, x->sp);
}

static struct cval *method_call(struct ev *ev, struct node *x)
{
	struct node *callee = x->a, *recv = callee->a;
	const char *m = callee->name;
	int k = x->n && int_method_of(m) ? -1 : unit_index(m);   /* a.min(b); 5.min() */
	if (k >= 0 && recv->kind == N_DECIMAL)
		return unit_val(ev, x, recv, k, NULL);
	struct cval *cell = place(ev, recv);
	if (ev->flow)
		return NULL;
	if (!cell && !(cell = eval(ev, recv)))
		return NULL;
	struct cval *v = deref(cell);
	struct type *rt = recv->ty ? strip_refs(recv->ty) : v->ty;
	struct type *t = x->ty ? strip_refs(x->ty) : NULL;
	switch (v->kind) {
	case CV_INT:
		if (k >= 0)
			return unit_val(ev, x, recv, k, v);
		if (int_method_of(m))
			return int_method_val(ev, x, v, t);
		if (!strcmp(m, "try_into") && t && t->kind == TY_OPTION) {
			struct type *to = strip_refs(t->a);
			if (!fits((uint64_t)v->u.i, v->ty, to))
				return some(ev, CV_OPTION, 0, NULL, t, x->sp);
			struct cval *i = cv_int(ev, (uint64_t)v->u.i, int_type(to) ? to : NULL, x->sp);
			return i ? some(ev, CV_OPTION, 1, i, t, x->sp) : NULL;
		}
		break;
	case CV_ARRAY:
		return array_method(ev, x, cell);
	case CV_OPTION: case CV_RESULT: {
		int ok = v->kind == CV_OPTION ? v->tag == 1 : v->tag == 0;
		if (!strcmp(m, "is_some") || !strcmp(m, "is_ok"))
			return cv_bool(ev, ok, x->sp);
		if (!strcmp(m, "is_none") || !strcmp(m, "is_err"))
			return cv_bool(ev, !ok, x->sp);
		if (!strcmp(m, "unwrap_or")) {
			if (ok)
				return &v->u.agg.e[0];
			return x->n == 1 ? eval(ev, x->list[0]) : ct_error(ev, x->sp, "unwrap_or "
									     "takes one value");
		}
		if (!strcmp(m, "unwrap") || !strcmp(m, "expect")) {
			if (ok)
				return &v->u.agg.e[0];
			if (m[0] == 'e' && x->n == 1 && x->list[0]->kind == N_STRING) {
				char buf[128];
				const struct source_file *sf = diag_file(x->list[0]->sp.file);
				uint32_t s0 = x->list[0]->sp.start, e0 = x->list[0]->sp.end, n = 0;
				for (uint32_t i = s0; i < e0 && i < sf->len && n + 1 < sizeof buf; i++)
					buf[n++] = sf->text[i];
				buf[n] = 0;
				return ct_error(ev, x->sp, "expect(%s) found %s", buf,
						v->kind == CV_OPTION ? "None" : "Err");
			}
			return ct_error(ev, x->sp, "unwrap found %s", v->kind == CV_OPTION ? "None" : "Err");
		}
		if (v->kind == CV_RESULT && (!strcmp(m, "ok") || !strcmp(m, "err"))) {
			int want = m[0] == 'o' ? 0 : 1;
			return some(ev, CV_OPTION, v->tag == (uint32_t)want,
				    v->tag == (uint32_t)want ? &v->u.agg.e[0] : NULL, t, x->sp);
		}
		if (v->kind == CV_OPTION && !strcmp(m, "ok_or")) {
			if (ok)
				return some(ev, CV_RESULT, 0, &v->u.agg.e[0], t, x->sp);
			struct cval *e = x->n == 1 ? eval(ev, x->list[0]) : NULL;
			return e ? some(ev, CV_RESULT, 1, e, t, x->sp) : NULL;
		}
		break;
	}
	case CV_STRUCT: case CV_ENUM: {
		struct node *fn = rt && (rt->kind == TY_STRUCT || rt->kind == TY_ENUM)
			? method_of(ev, rt, m) : NULL;
		if (!fn)
			break;
		struct type *ft = fn_type(fn);
		struct cval *self = cell;
		if (ft && ft->n && ft->list[0]->kind == TY_REF) {
			self = cv_new(ev, CV_REF, ft->list[0], x->sp);
			if (!self)
				return NULL;
			self->u.ref = v;
		}
		return call_user(ev, x, fn, self);
	}
	default:
		break;
	}
	return ct_error(ev, callee->nsp, "method '%s' cannot run at compile time", m);
}

/* f(args) for f a fn literal (docs/concept.md, function values): its body
 * runs with its parameters bound and the locals of the call that made it
 * in sight (from binding f->tag on); a return ends the literal. */
static struct cval *call_lit(struct ev *ev, struct node *x, struct cval *f)
{
	struct node *fn = f->u.fn;
	struct type *ft = fn->ty && fn->ty->kind == TY_FN ? fn->ty : NULL;
	if (x->n != fn->n)
		return ct_error(ev, x->sp, "this local fn takes %u arguments, %u given", fn->n, x->n);
	if (fn->n > CT_MAX_ARGS)
		return ct_error(ev, x->sp, "too many parameters");
	if (ev->calls >= CT_MAX_CALLS)
		return ct_error(ev, x->sp, "comptime calls nest deeper than %d", CT_MAX_CALLS);
	struct cval *cells[CT_MAX_ARGS];
	for (uint32_t i = 0; i < fn->n; i++) {
		struct node *a = x->list[i]->kind == N_NAMED_ARG ? x->list[i]->a : x->list[i];
		struct cval *v = eval(ev, a);
		if (ev->flow)
			return NULL;
		struct type *pt = ft && i < ft->n ? ft->list[i] : NULL;
		if (!v || !(cells[i] = store_val(ev, a->sp, v, pt)))
			return NULL;
	}
	uint32_t top = ev->n, frame = ev->frame;
	struct type *ret = ev->ret;
	ev->frame = f->tag <= top ? f->tag : top;
	for (uint32_t i = 0; i < fn->n; i++)
		if (fn->list[i]->decl && bind(ev, fn->list[i]->decl, cells[i], x->sp) != 0)
			return NULL;
	ev->ret = ft ? ft->a : NULL;
	ev->calls++;
	struct cval *r = fn->a ? eval(ev, fn->a) : unit(ev);
	if (ev->flow == F_RETURN) {
		ev->flow = F_NONE;
		r = ev->flowval;
	}
	ev->calls--;
	if (ev->flow == F_NONE && r && ev->ret)
		r = coerce(ev, x->sp, r, ev->ret);
	ev->n = top;
	ev->frame = frame;
	ev->ret = ret;
	return ev->flow ? NULL : r;
}

static struct cval *call(struct ev *ev, struct node *x)
{
	struct node *callee = x->a;
	struct decl *cd = callee->kind == N_IDENT || callee->kind == N_MEMBER ? callee->decl : NULL;
	struct type *t = x->ty ? strip_refs(x->ty) : NULL;
	while (cd && cd->kind == DK_IMPORT)
		cd = cd->target;

	if (cd && cd->kind == DK_BUILTIN && !strcmp(cd->name, "assert") && x->n == 1) {
		struct cval *c = eval(ev, x->list[0]);
		if (ev->flow || !c)
			return NULL;
		if (c->kind == CV_BOOL && !c->u.i)
			return ct_error(ev, x->sp, "assertion failed");
		return cv_new(ev, CV_UNIT, NULL, x->sp);
	}
	if (cd && cd->kind == DK_BUILTIN && (!strcmp(cd->name, "Some") || !strcmp(cd->name, "Ok") ||
					     !strcmp(cd->name, "Err"))) {
		if (x->n != 1)
			return ct_error(ev, x->sp, "%s takes one value", cd->name);
		struct type *in = t && t->kind == TY_OPTION ? t->a
			: t && t->kind == TY_RESULT ? (cd->name[0] == 'O' ? t->a : t->b) : NULL;
		struct cval *v = eval(ev, x->list[0]);
		if (ev->flow || !(v = coerce(ev, x->list[0]->sp, v, in)))
			return NULL;
		int some_ = cd->name[0] == 'S';
		return some(ev, some_ ? CV_OPTION : CV_RESULT,
			    some_ ? 1 : cd->name[0] == 'O' ? 0 : 1, v, t, x->sp);
	}
	struct decl *ed = variant_enum(callee);
	if (ed) {  /* E.V(payload) */
		int k = variant_index(ed->node, callee->name);
		struct node *v = k >= 0 ? ed->node->list[k] : NULL;
		if (!v || x->n != v->n)
			return ct_error(ev, x->sp, "bad variant at compile time");
		struct cval *r = cv_agg(ev, CV_ENUM, t, x->n, 0, x->sp);
		if (!r)
			return NULL;
		r->tag = (uint32_t)k;
		for (uint32_t i = 0; i < x->n; i++) {
			struct cval *a = eval(ev, x->list[i]);
			if (ev->flow ||
			    !(a = store_val(ev, x->list[i]->sp, a,
					    t && t->kind == TY_ENUM ? field_type(t, v->list[i]) : NULL)))
				return NULL;
			r->u.agg.e[i] = *a;
		}
		return r;
	}
	if (callee->kind == N_MEMBER && !cd) {
		struct decl *rd = callee->a->kind == N_IDENT ? callee->a->decl : NULL;
		if (rd && rd->kind == DK_BUILTIN && !strcmp(rd->name, "io"))
			return io_call(ev, x);
		return method_call(ev, x);
	}
	struct cval *f = deref(eval(ev, callee));
	if (ev->flow)
		return NULL;
	if (!f || f->kind != CV_FN)
		return ct_error(ev, callee->sp, "this cannot be called at compile time");
	if (f->u.fn->kind == N_TRAILING)
		return call_lit(ev, x, f);
	return call_user(ev, x, f->u.fn, NULL);
}

/* ---- operators ----------------------------------------------------------- */

static struct cval *qty_op(struct ev *ev, struct node *x, struct cval *l, struct cval *r)
{
	int op = x->op;
	int64_t a = l->u.i, b = r->u.i;
	switch (op) {
	case TOK_EQ_EQ: return cv_bool(ev, a == b, x->sp);
	case TOK_BANG_EQ: return cv_bool(ev, a != b, x->sp);
	case TOK_LT: return cv_bool(ev, a < b, x->sp);
	case TOK_LT_EQ: return cv_bool(ev, a <= b, x->sp);
	case TOK_GT: return cv_bool(ev, a > b, x->sp);
	case TOK_GT_EQ: return cv_bool(ev, a >= b, x->sp);
	case TOK_SLASH:   /* a ratio: a number (docs/exec.md §2) */
		if (b == 0)
			return ct_error(ev, x->sp, "division by zero");
		return cv_int(ev, (uint64_t)a / (uint64_t)b, x->ty, x->sp);
	case TOK_PLUS: case TOK_MINUS: {
		uint64_t out;
		if (int_op(ev, x->sp, op, (uint64_t)a, (uint64_t)b, 0, NULL, &out) != 0)
			return NULL;
		struct cval *v = cv_new(ev, CV_QTY, l->ty, x->sp);
		if (v)
			v->u.i = (int64_t)out;
		return v;
	}
	default:
		return ct_error(ev, x->sp, "'%s' cannot combine units", tok_spelling(op));
	}
}

static struct cval *binop(struct ev *ev, struct node *x, int op, struct cval *l, struct cval *r)
{
	l = deref(l);
	r = deref(r);
	if (op == TOK_EQ_EQ || op == TOK_BANG_EQ) {
		if (l->kind != CV_INT || r->kind != CV_INT)
			return cv_bool(ev, cv_eq(l, r) == (op == TOK_EQ_EQ), x->sp);
	}
	if (l->kind == CV_QTY && r->kind == CV_QTY)
		return qty_op(ev, x, l, r);
	if (l->kind == CV_FLOAT && r->kind == CV_FLOAT)
		return float_op(ev, x, op, l, r);
	if (l->kind == CV_BOOL && r->kind == CV_BOOL &&
	    (op == TOK_AMP || op == TOK_PIPE || op == TOK_CARET))
		return cv_bool(ev, op == TOK_AMP ? l->u.i & r->u.i : op == TOK_PIPE ? l->u.i | r->u.i
			       : l->u.i ^ r->u.i, x->sp);
	if (l->kind != CV_INT || r->kind != CV_INT)
		return ct_error(ev, x->sp, "'%s' needs integers at compile time", tok_spelling(op));
	switch (op) {
	case TOK_EQ_EQ: case TOK_BANG_EQ: case TOK_LT: case TOK_LT_EQ: case TOK_GT: case TOK_GT_EQ: {
		int c = num_cmp((uint64_t)l->u.i, l->ty, (uint64_t)r->u.i, r->ty);
		int b = op == TOK_EQ_EQ ? c == 0 : op == TOK_BANG_EQ ? c != 0 : op == TOK_LT ? c < 0
			: op == TOK_LT_EQ ? c <= 0 : op == TOK_GT ? c > 0 : c >= 0;
		return cv_bool(ev, b, x->sp);
	}
	default:
		break;
	}
	struct type *t = op_type(x, op, l, r);
	uint64_t a, b = 0, shift = 0, out;
	if (as_int(ev, x->a ? x->a->sp : x->sp, l, t, &a) != 0)
		return NULL;
	if (op == TOK_SHL || op == TOK_SHR) {
		if (num_cmp((uint64_t)r->u.i, r->ty, 0, NULL) < 0)
			return ct_error(ev, x->sp, "shift by a negative amount");
		shift = (uint64_t)r->u.i;
	} else if (as_int(ev, x->b ? x->b->sp : x->sp, r, t, &b) != 0) {
		return NULL;
	}
	int rc = int_op(ev, x->sp, op, a, b, shift, t, &out);
	if (rc < 0)
		return NULL;
	if (!is_try(op))
		return cv_int(ev, out, t, x->sp);
	struct type *ot = x->ty ? strip_refs(x->ty) : NULL;
	if (rc == 1)
		return some(ev, CV_OPTION, 0, NULL, ot, x->sp);
	struct cval *iv = cv_int(ev, out, t, x->sp);
	return iv ? some(ev, CV_OPTION, 1, iv, ot, x->sp) : NULL;
}

static struct cval *unary(struct ev *ev, struct node *x)
{
	struct cval *v;
	switch (x->op) {
	case TOK_KW_COMPTIME:
		return eval(ev, x->a);
	case TOK_AMP: {
		struct cval *cell = place(ev, x->a);
		if (ev->flow)
			return NULL;
		if (!cell) {  /* a temporary: borrow a copy */
			if (!(v = eval(ev, x->a)) || !(cell = copy(ev, v, ev->level, x->sp)))
				return NULL;
			if (x->a->kind == N_STRING || x->a->kind == N_BYTES)
				return cell;  /* a string literal is already a &[u8] */
		}
		v = cv_new(ev, CV_REF, x->ty, x->sp);
		if (v)
			v->u.ref = cell;
		return v;
	}
	case TOK_KW_AWAIT:
		return ct_error(ev, x->sp, "'await' cannot run at compile time");
	default:
		break;
	}
	v = deref(eval(ev, x->a));
	if (ev->flow)
		return NULL;
	if (x->op == TOK_BANG) {
		if (v->kind != CV_BOOL)
			return ct_error(ev, x->sp, "'!' needs a bool");
		return cv_bool(ev, !v->u.i, x->sp);
	}
	if (x->op == TOK_MINUS && v->kind == CV_FLOAT) {
		uint64_t sign = v->ty && v->ty->bits == 64 ? UINT64_C(1) << 63 : UINT64_C(1) << 31;
		return cv_float_bits(ev, (uint64_t)v->u.i ^ sign, v->ty, x->sp);
	}
	if (v->kind != CV_INT)
		return ct_error(ev, x->sp, "'%s' needs an integer at compile time", tok_spelling(x->op));
	struct type *t = op_type(x, x->op, v, NULL);
	uint64_t a;
	if (as_int(ev, x->a->sp, v, t, &a) != 0)
		return NULL;
	if (x->op == TOK_TILDE)
		return cv_int(ev, isigned(t) ? ~a : ~a & umax(ibits(t)), t, x->sp);
	/* TOK_MINUS */
	if (isigned(t) ? (int64_t)a == smin(ibits(t)) : a != 0) {
		char s[32];
		int_text(s, sizeof s, a, t);
		return ct_error(ev, x->sp, "arithmetic overflow: -%s does not fit in %s", s,
				int_name(t));
	}
	return cv_int(ev, isigned(t) ? (uint64_t)-(int64_t)a : 0, t, x->sp);
}

static struct cval *cast(struct ev *ev, struct node *x)
{
	struct cval *v = deref(eval(ev, x->a));
	struct type *to = x->ty ? strip_refs(x->ty) : NULL;
	if (ev->flow)
		return NULL;
	if (float_type(to)) {
		if (v->kind == CV_FLOAT)
			return v->ty == to ? v : cv_float(ev, cv_to_f64(v), to, x->sp);
		if (v->kind == CV_INT) {
			uint64_t bits = to->bits == 64
				? ct_f64_bits(isigned(v->ty) ? (double)v->u.i
							     : (double)(uint64_t)v->u.i)
				: ct_f32_bits(isigned(v->ty) ? (float)v->u.i
							     : (float)(uint64_t)v->u.i);
			return cv_float_bits(ev, bits, to, x->sp);
		}
		return ct_error(ev, x->sp, "'as' cannot convert this value to %s at compile time",
				tys(to));
	}
	if (!int_type(to))
		return coerce(ev, x->sp, v, to);
	uint64_t bits;
	if (v->kind == CV_INT || v->kind == CV_BOOL) {
		bits = (uint64_t)v->u.i;
	} else if (v->kind == CV_FLOAT) {
		bits = ct_float_to_int(cv_to_f64(v), to);
	} else if (v->kind == CV_ENUM && v->ty) {
		int64_t tag;
		uint32_t ts, po, offs[1];
		struct type *ft[1];
		if (type_layout(v->ty) != 0)
			return ct_error(ev, x->sp, "cannot convert %s at compile time", tys(v->ty));
		type_variant(v->ty, v->tag, &tag, &ts, &po, ft, offs, 1);
		bits = (uint64_t)tag;
	} else {
		return ct_error(ev, x->sp, "'as' cannot convert this value at compile time");
	}
	return cv_int(ev, isigned(to) ? sext(bits, ibits(to)) : bits & umax(ibits(to)), to, x->sp);
}

/* ---- aggregates ---------------------------------------------------------- */

static struct cval *array_lit(struct ev *ev, struct node *x)
{
	struct type *t = x->ty ? strip_refs(x->ty) : NULL;
	struct type *el = t && t->kind == TY_ARRAY ? t->a : NULL;
	/* a capped array's room is what it holds; push grows it (§3) */
	struct cval *r = cv_agg(ev, CV_ARRAY, t && t->kind == TY_ARRAY ? t : NULL, x->n, 0, x->sp);
	for (uint32_t i = 0; r && i < x->n; i++) {
		struct cval *e = eval(ev, x->list[i]);
		if (ev->flow || !(e = store_val(ev, x->list[i]->sp, e, el)))
			return NULL;
		r->u.agg.e[i] = *e;
	}
	return r;
}

static struct cval *array_repeat(struct ev *ev, struct node *x)
{
	struct type *t = x->ty ? strip_refs(x->ty) : NULL;
	struct type *el = t && t->kind == TY_ARRAY ? t->a : NULL;
	struct cval *v = eval(ev, x->a);
	int64_t n;
	if (ev->flow || !(v = coerce(ev, x->a->sp, v, el)) || (n = eval_count(ev, x->b)) < 0)
		return NULL;
	uint32_t cap = (uint32_t)n;
	if (n > CT_MAX_ELEMS)
		return ct_error(ev, x->b->sp, "%" PRId64 " elements is too many", n);
	struct cval *r = cv_agg(ev, CV_ARRAY, t && t->kind == TY_ARRAY ? t : NULL, (uint32_t)n, cap,
				x->sp);
	for (uint32_t i = 0; r && i < (uint32_t)n; i++)
		if (copy_into(ev, &r->u.agg.e[i], v, ev->level, x->sp) != 0)
			return NULL;
	return r;
}

static struct cval *struct_lit(struct ev *ev, struct node *x)
{
	struct type *t = x->ty ? strip_refs(x->ty) : NULL;
	struct decl *ed = variant_enum(x->a);
	struct node *fields;
	uint32_t tag = 0;
	if (ed) {
		int k = variant_index(ed->node, x->a->name);
		if (k < 0)
			return ct_error(ev, x->sp, "bad variant at compile time");
		fields = ed->node->list[k];
		tag = (uint32_t)k;
	} else {
		struct node *n = x->a->kind == N_INST ? x->a->a : x->a;
		if (!n->decl || n->decl->kind != DK_STRUCT)
			return ct_error(ev, x->sp, "this struct cannot be built at compile time");
		fields = n->decl->node;
	}
	uint32_t nf = 0;
	for (uint32_t i = 0; i < fields->n; i++)
		nf += !ed ? fields->list[i]->kind == N_FIELD : 1;
	struct cval *r = cv_agg(ev, ed ? CV_ENUM : CV_STRUCT, t, nf, 0, x->sp);
	if (!r)
		return NULL;
	r->tag = tag;
	for (uint32_t i = 0, k = 0; i < fields->n; i++) {
		struct node *f = fields->list[i];
		if (!ed && f->kind != N_FIELD)
			continue;
		struct type *ft = t && (t->kind == TY_STRUCT || t->kind == TY_ENUM) ? field_type(t, f)
			: NULL;
		struct node *fi = NULL;
		for (uint32_t j = 0; j < x->n; j++)
			if (x->list[j]->kind == N_FIELD_INIT && x->list[j]->name == f->name)
				fi = x->list[j];
		struct cval *v;
		if (!fi) {  /* an Option field left out is None */
			v = cv_agg(ev, CV_OPTION, ft, 0, 0, x->sp);
		} else if (fi->a) {
			v = eval(ev, fi->a);
		} else {
			v = fi->decl ? lookup(ev, fi->decl) : NULL;
			if (!v && !ev->flow)
				v = ct_error(ev, fi->sp, "'%s' is not known at compile time", fi->name);
		}
		if (ev->flow || !(v = store_val(ev, fi ? fi->sp : x->sp, v, ft)))
			return NULL;
		r->u.agg.e[k++] = *v;
	}
	return r;
}

static struct cval *member(struct ev *ev, struct node *x)
{
	if (x->decl)
		return name_value(ev, x);
	struct decl *ed = variant_enum(x);
	if (ed) {  /* E.V without payload */
		int k = variant_index(ed->node, x->name);
		struct cval *r = cv_agg(ev, CV_ENUM, x->ty ? strip_refs(x->ty) : NULL, 0, 0, x->sp);
		if (r)
			r->tag = (uint32_t)(k < 0 ? 0 : k);
		return r;
	}
	return place(ev, x);
}

static struct cval *index_expr(struct ev *ev, struct node *x)
{
	if (x->b->kind != N_RANGE) {
		struct cval *cell = place(ev, x);
		return ev->flow ? NULL : cell;
	}
	struct cval *b = deref(eval(ev, x->a));
	struct cval *rg = ev->flow ? NULL : deref(eval(ev, x->b));
	uint64_t lo = 0, hi;
	if (ev->flow)
		return NULL;
	if (b->kind != CV_ARRAY)
		return ct_error(ev, x->a->sp, "cannot slice this value at compile time");
	hi = b->u.agg.n;
	if ((range_elem(rg, 0) && as_int(ev, x->b->sp, range_elem(rg, 0), NULL, &lo) != 0) ||
	    (range_elem(rg, 1) && as_int(ev, x->b->sp, range_elem(rg, 1), NULL, &hi) != 0))
		return NULL;
	if ((int64_t)lo < 0 || lo > hi || hi > b->u.agg.n)
		return ct_error(ev, x->b->sp, "range %" PRId64 "..%" PRId64 " is out of bounds for an "
				"array of length %u", (int64_t)lo, (int64_t)hi, b->u.agg.n);
	struct cval *r = cv_agg(ev, CV_ARRAY, x->ty ? strip_refs(x->ty) : NULL, (uint32_t)(hi - lo),
				0, x->sp);
	if (r) {
		r->flags = b->flags;
		if (hi > lo)
			memcpy(r->u.agg.e, b->u.agg.e + lo, (size_t)(hi - lo) * sizeof *r->u.agg.e);
	}
	return r;
}

/* ---- control flow -------------------------------------------------------- */

static int value_stmt(struct node *s)
{
	return s->kind != N_BINDING && s->kind != N_ASSIGN && s->kind != N_WHILE &&
	       s->kind != N_FOR && s->kind != N_OPAQUE;
}

static struct cval *block(struct ev *ev, struct node *x)
{
	uint32_t top = ev->n;
	struct cval *r = NULL;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *s = x->list[i];
		struct cval *v = eval(ev, s);
		if (ev->flow)
			break;
		if (i + 1 == x->n && value_stmt(s))
			r = v;
	}
	ev->n = top;
	if (ev->flow)
		return NULL;
	return r ? r : unit(ev);
}

/* Loop iterations own a scratch level (unless loops nest deeper than
 * CT_LEVELS, when they share the deepest). */
static int iter_enter(struct ev *ev)
{
	if (ev->level + 1 >= CT_LEVELS)
		return 0;
	ev->level++;
	return 1;
}

/* Between iterations: everything the last one made is garbage. */
static void iter_next(struct ev *ev, int own)
{
	if (own)
		reset_level(ev, ev->level);
}

/* Leaving the loop: a break or return value moves one level up first. */
static void iter_leave(struct ev *ev, int own, span at)
{
	if (!own)
		return;
	if ((ev->flow == F_BREAK || ev->flow == F_RETURN || ev->flow == F_UNWIND) && ev->flowval) {
		ev->level--;
		struct cval *v = copy(ev, ev->flowval, ev->level, at);
		ev->level++;
		if (v)
			ev->flowval = v;
		else
			ev->flow = F_ABORT;
	}
	reset_level(ev, ev->level);
	ev->level--;
}

/* After a loop body: 1 to go on, 0 to leave the loop, -1 aborted. */
static int loop_flow(struct ev *ev)
{
	switch (ev->flow) {
	case F_NONE: return 1;
	case F_CONTINUE: ev->flow = F_NONE; return 1;
	case F_BREAK: ev->flow = F_NONE; return 0;
	default: return -1;
	}
}

/* for k in (a..b).rev(), (a..b).step_by(s) at compile time, as the IR
 * runs it (ir_lower.c, adapted_for): k = lo + j for offsets j of
 * 0 ..= hi - 1 - lo taken s apart from one end (exact in 64 bits, where
 * a value keeps its bits sign- or zero-extended). */
static struct cval *adapted_for(struct ev *ev, struct node *x, struct node *rg, int down,
				int ahi, struct node *stp)
{
	struct cval *r = deref(eval(ev, rg));
	if (ev->flow)
		return NULL;
	struct cval *lo = r && r->kind == CV_RANGE ? range_elem(r, 0) : NULL;
	struct cval *hi = r && r->kind == CV_RANGE ? range_elem(r, 1) : NULL;
	if (!lo || !hi)
		return ct_error(ev, rg->sp, "a reversed or stepped range needs both bounds");
	struct type *t = x->a->ty ? strip_refs(x->a->ty) : NULL;
	if (!int_type(t))
		t = int_type(lo->ty) ? lo->ty : int_type(hi->ty) ? hi->ty : NULL;
	uint64_t a, b, s = 1;
	if (as_int(ev, rg->sp, lo, t, &a) != 0 || as_int(ev, rg->sp, hi, t, &b) != 0)
		return NULL;
	if (stp) {
		struct cval *sv = eval(ev, stp);
		if (ev->flow || as_int(ev, stp->sp, sv, t, &s) != 0)
			return NULL;
		if (isigned(t) ? (int64_t)s <= 0 : s == 0)
			return ct_error(ev, stp->sp, "step_by takes a step above 0");
	}
	if (num_cmp(a, t, b, t) >= 0)
		return unit(ev);
	uint64_t n = b - 1 - a;
	uint64_t j = down == ahi || s == 1 ? (down ? n : 0) : down ? n - n % s : n % s;
	uint32_t top = ev->n;
	int own = iter_enter(ev), go = 1;
	for (;;) {
		if (!step(ev, x)) {
			go = -1;
			break;
		}
		struct cval *iv = cv_int(ev, a + j, t, x->sp);
		if (!iv || match(ev, x->a, iv) < 0) {
			go = -1;
			break;
		}
		eval(ev, x->c);
		ev->n = top;
		if ((go = loop_flow(ev)) <= 0)
			break;
		iter_next(ev, own);
		if (down ? j < s : n - j < s)
			break;
		j = down ? j - s : j + s;
	}
	iter_leave(ev, own, x->sp);
	return go < 0 || ev->flow ? NULL : unit(ev);
}

static struct cval *for_loop(struct ev *ev, struct node *x)
{
	{
		int down, ahi, ns;
		struct node *stp;
		struct node *rg = for_range(x->b, &down, &ahi, &stp, &ns);
		if (rg && (down || stp))
			return adapted_for(ev, x, rg, down, ahi, stp);
	}
	struct cval *it = deref(eval(ev, x->b));
	if (ev->flow)
		return NULL;
	uint32_t top = ev->n;
	if (it->kind == CV_RANGE) {
		struct cval *lo = range_elem(it, 0), *hi = range_elem(it, 1);
		struct type *t = x->a->ty ? strip_refs(x->a->ty) : NULL;
		if (!int_type(t))
			t = lo && int_type(lo->ty) ? lo->ty : hi && int_type(hi->ty) ? hi->ty : NULL;
		uint64_t i, end = 0;
		if (!lo)
			return ct_error(ev, x->b->sp, "a range without a start cannot be iterated");
		if (as_int(ev, x->b->sp, lo, t, &i) != 0 || (hi && as_int(ev, x->b->sp, hi, t, &end)))
			return NULL;
		int own = iter_enter(ev), go = 1;
		while (go > 0) {
			if (!step(ev, x)) {
				go = -1;
				break;
			}
			if (hi && num_cmp(i, t, end, t) >= 0)
				break;
			struct cval *iv = cv_int(ev, i, t, x->sp);
			if (!iv || match(ev, x->a, iv) < 0) {
				go = -1;
				break;
			}
			eval(ev, x->c);
			ev->n = top;
			if ((go = loop_flow(ev)) <= 0)
				break;
			iter_next(ev, own);
			uint64_t next;
			if (int_op(ev, x->b->sp, TOK_PLUS, i, 1, 0, t, &next) != 0)
				go = -1;
			i = next;
		}
		iter_leave(ev, own, x->sp);
		if (go < 0 || ev->flow)
			return NULL;
	} else if (it->kind == CV_ARRAY) {
		int own = iter_enter(ev), go = 1;
		for (uint32_t i = 0; go > 0 && i < it->u.agg.n; i++) {
			struct cval *iv = x->d ? cv_int(ev, i, t_usize, x->sp) : NULL;
			if (!step(ev, x) || (x->d && (!iv || match(ev, x->d, iv) < 0)) ||
			    match(ev, x->a, &it->u.agg.e[i]) < 0) {
				go = -1;
				break;
			}
			eval(ev, x->c);
			ev->n = top;
			if ((go = loop_flow(ev)) <= 0)
				break;
			iter_next(ev, own);
		}
		iter_leave(ev, own, x->sp);
		if (go < 0 || ev->flow)
			return NULL;
	} else {
		return ct_error(ev, x->b->sp, "this cannot be iterated at compile time");
	}
	return unit(ev);
}

static struct cval *match_expr(struct ev *ev, struct node *x)
{
	struct cval *v = eval(ev, x->a);
	if (ev->flow)
		return NULL;
	uint32_t top = ev->n;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *arm = x->list[i];
		int m = match(ev, arm->a, v);
		if (m > 0 && arm->b)
			m = condition(ev, arm->b);
		if (m < 0)
			return NULL;
		if (m) {
			struct cval *r = eval(ev, arm->c);
			ev->n = top;
			return r;
		}
		ev->n = top;
	}
	return ct_error(ev, x->sp, "no arm of this match matches at compile time");
}

static struct cval *flow_with(struct ev *ev, enum flow f, struct node *value, struct type *t,
			      span at);

/* return e from f (docs/comptime.md): leaves every call up to the
 * innermost running call of f, whose result is e, or Err(e) when the
 * checker marked it so (x->op). */
static struct cval *return_from(struct ev *ev, struct node *x)
{
	struct node *fx = x->b;
	while (fx && fx->kind == N_PAREN)
		fx = fx->a;
	struct decl *d = fx ? fx->decl : NULL;
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	struct type *ft = d && d->node ? fn_type(d->node) : NULL;
	if (!ft || ft->kind != TY_FN)
		return ct_error(ev, x->sp, "'return ... from' needs a function");
	struct type *r = ft->a;
	if (x->op == 1) {
		flow_with(ev, F_UNWIND, x->a, r->b, x->sp);
		if (ev->flow != F_UNWIND)
			return NULL;
		struct cval *v = some(ev, CV_RESULT, 1, ev->flowval, r, x->sp);
		if (!v) {
			ev->flow = F_ABORT;
			return NULL;
		}
		ev->flowval = v;
	} else if (!flow_with(ev, F_UNWIND, x->a, r, x->sp) && ev->flow != F_UNWIND) {
		return NULL;
	}
	ev->unwind = d->node;
	return NULL;
}

static struct cval *flow_with(struct ev *ev, enum flow f, struct node *value, struct type *t,
			      span at)
{
	struct cval *v;
	if (value) {
		v = eval(ev, value);
		if (ev->flow || !(v = coerce(ev, value->sp, v, t)))
			return NULL;
	} else {
		v = unit(ev);
	}
	ev->flowval = v;
	ev->flow = f;
	return NULL;
}

/* ---- expressions --------------------------------------------------------- */

static const char *refused(struct node *x)
{
	switch (x->kind) {
	case N_SPAWN: return "'spawn'";
	case N_SELECT: return "'select'";
	case N_OPAQUE: return "this block";
	case N_TRAILING: return "a trailing block";
	case N_SELF: return "'self'";
	case N_DECIMAL: return "a decimal without a unit";
	default: return "this expression";
	}
}

static struct cval *eval1(struct ev *ev, struct node *x)
{
	struct cval *v;
	uint64_t u;
	switch (x->kind) {
	case N_INT: {
		/* Untyped until it lands somewhere typed, unless only its type
		 * can hold it (a u64 above i64's range). */
		struct type *t = x->ty ? strip_refs(x->ty) : NULL;
		if (int_literal(x, &u) != 0)
			return ct_error(ev, x->sp, "integer literal is too large");
		if (u <= (uint64_t)INT64_MAX)
			t = NULL;
		else if (!int_type(t) || !fits(u, t_u8 /* any unsigned */, t))
			return ct_error(ev, x->sp, "integer literal does not fit in i64; give it "
					"a type such as u64");
		return cv_int(ev, u, t, x->sp);
	}
	case N_DECIMAL: {
		struct type *t = x->ty ? strip_refs(x->ty) : NULL;
		if (float_type(t))
			return ct_decimal_float(ev, x, t);
		return ct_error(ev, x->sp, "%s cannot run at compile time", refused(x));
	}
	case N_BOOL:
		return cv_bool(ev, x->op == TOK_KW_TRUE, x->sp);
	case N_STRING: case N_BYTES: case N_BYTE:
		return string_lit(ev, x);
	case N_UNDEFINED:
		return zero(ev, x->ty, x->sp);
	case N_IDENT:
		return name_value(ev, x);
	case N_PAREN:
		return eval(ev, x->a);
	case N_TUPLE: {
		struct type *t = x->ty ? strip_refs(x->ty) : NULL;
		struct cval *r = cv_agg(ev, CV_TUPLE, t && t->kind == TY_TUPLE ? t : NULL, x->n, 0,
					x->sp);
		for (uint32_t i = 0; r && i < x->n; i++) {
			if (!(v = eval(ev, x->list[i])) ||
			    !(v = store_val(ev, x->list[i]->sp, v,
					    t && t->kind == TY_TUPLE && i < t->n ? t->list[i] : NULL)))
				return NULL;
			r->u.agg.e[i] = *v;
		}
		return r;
	}
	case N_ARRAY:
		return array_lit(ev, x);
	case N_ARRAY_REPEAT:
		return array_repeat(ev, x);
	case N_STRUCT_LIT:
		return struct_lit(ev, x);
	case N_BINARY: {
		if (x->op == TOK_AND_AND || x->op == TOK_OR_OR) {
			int a = condition(ev, x->a);
			if (a < 0)
				return NULL;
			if (a == (x->op == TOK_OR_OR))
				return cv_bool(ev, a, x->sp);
			int b = condition(ev, x->b);
			return b < 0 ? NULL : cv_bool(ev, b, x->sp);
		}
		struct cval *l = eval(ev, x->a), *r;
		if (ev->flow || !(r = eval(ev, x->b)))
			return NULL;
		return binop(ev, x, x->op, l, r);
	}
	case N_UNARY:
		return unary(ev, x);
	case N_CAST:
		return cast(ev, x);
	case N_RANGE: {
		struct cval *r = cv_agg(ev, CV_RANGE, x->ty, 2, 0, x->sp);
		if (!r)
			return NULL;
		for (int i = 0; i < 2; i++) {
			struct node *b = i ? x->b : x->a;
			if (!b)
				continue;
			if (!(v = eval(ev, b)))
				return NULL;
			r->u.agg.e[i] = *deref(v);
			r->tag |= (uint32_t)(i ? 2 : 1);
		}
		return r;
	}
	case N_TRY: {
		v = deref(eval(ev, x->a));
		if (ev->flow)
			return NULL;
		if (v->kind != CV_RESULT)
			return ct_error(ev, x->sp, "'?' needs a Result at compile time");
		if (v->tag == 0)
			return &v->u.agg.e[0];
		ev->flowval = coerce(ev, x->sp, v, ev->ret);
		ev->flow = ev->flowval ? F_RETURN : F_ABORT;
		return NULL;
	}
	case N_CALL:
		return call(ev, x);
	case N_MEMBER:
		return member(ev, x);
	case N_INDEX:
		return index_expr(ev, x);
	case N_INST:
		return eval(ev, x->a);
	case N_BLOCK:
		return block(ev, x);
	case N_BINDING:
		if (x->op == TOK_KW_CONST)
			return unit(ev);  /* evaluated where used */
		if (x->op == TOK_KW_STATIC)
			return ct_error(ev, x->sp, "a static cannot be declared in comptime code");
		if (!x->c)
			v = zero(ev, x->a->ty, x->sp);
		else
			v = eval(ev, x->c);
		if (ev->flow || !v)
			return NULL;
		if (match(ev, x->a, v) <= 0)
			return ev->flow ? NULL : ct_error(ev, x->a->sp, "this pattern does not match");
		return unit(ev);
	case N_ASSIGN: {
		v = eval(ev, x->b);
		if (ev->flow)
			return NULL;
		if (x->op != TOK_EQ) {
			int op;
			switch (x->op) {
			case TOK_PLUS_EQ: op = TOK_PLUS; break;
			case TOK_MINUS_EQ: op = TOK_MINUS; break;
			case TOK_STAR_EQ: op = TOK_STAR; break;
			case TOK_SLASH_EQ: op = TOK_SLASH; break;
			case TOK_PERCENT_EQ: op = TOK_PERCENT; break;
			case TOK_AMP_EQ: op = TOK_AMP; break;
			case TOK_PIPE_EQ: op = TOK_PIPE; break;
			case TOK_CARET_EQ: op = TOK_CARET; break;
			case TOK_SHL_EQ: op = TOK_SHL; break;
			case TOK_SHR_EQ: op = TOK_SHR; break;
			case TOK_PLUS_WRAP_EQ: op = TOK_PLUS_WRAP; break;
			case TOK_MINUS_WRAP_EQ: op = TOK_MINUS_WRAP; break;
			default: op = TOK_STAR_WRAP; break;
			}
			struct cval *old = place(ev, x->a);
			if (ev->flow)
				return NULL;
			if (!old)
				return ct_error(ev, x->a->sp, "cannot assign to this at compile time");
			struct node fake = *x;
			fake.ty = x->a->ty;
			if (!(v = binop(ev, &fake, op, old, v)))
				return NULL;
		}
		if (assign_to(ev, x->a, v, x->op == TOK_EQ ? x->b->ty : NULL) != 0)
			return NULL;
		return unit(ev);
	}
	case N_RETURN:
		if (x->b)
			return return_from(ev, x);
		return flow_with(ev, F_RETURN, x->a, ev->ret, x->sp);
	case N_BREAK:
		return flow_with(ev, F_BREAK, x->a, NULL, x->sp);
	case N_CONTINUE:
		ev->flow = F_CONTINUE;
		return NULL;
	case N_IF: {
		uint32_t top = ev->n;
		int c = condition(ev, x->a);
		if (c < 0)
			return NULL;
		if (c)
			v = eval(ev, x->b);
		else
			v = x->c ? eval(ev, x->c) : unit(ev);
		ev->n = top;
		if (!x->c && v)
			v = unit(ev);
		return ev->flow ? NULL : v;
	}
	case N_WHILE: {
		uint32_t top = ev->n;
		int own = iter_enter(ev), go = 1;
		while (go > 0) {
			int c = step(ev, x) ? condition(ev, x->a) : -1;
			if (c <= 0) {
				ev->n = top;
				go = c;
				break;
			}
			eval(ev, x->b);
			ev->n = top;
			if ((go = loop_flow(ev)) <= 0)
				break;
			iter_next(ev, own);
		}
		iter_leave(ev, own, x->sp);
		return go < 0 || ev->flow ? NULL : unit(ev);
	}
	case N_FOR:
		return for_loop(ev, x);
	case N_LOOP: {
		int own = iter_enter(ev);
		for (;;) {
			if (step(ev, x))
				eval(ev, x->a);
			if (ev->flow == F_CONTINUE)
				ev->flow = F_NONE;
			if (ev->flow != F_NONE)
				break;
			iter_next(ev, own);
		}
		iter_leave(ev, own, x->sp);
		if (ev->flow == F_BREAK) {
			ev->flow = F_NONE;
			return ev->flowval;
		}
		return NULL;
	}
	case N_MATCH:
		return match_expr(ev, x);
	case N_LET_COND: {
		uint32_t top = ev->n;
		int c = condition(ev, x);
		ev->n = top;
		return c < 0 ? NULL : cv_bool(ev, c, x->sp);
	}
	case N_TRAILING:
		if (x->op == TOK_KW_FN) {   /* a fn literal: it cannot outlive this call */
			struct cval *f = cv_new(ev, CV_FN, x->ty, x->sp);
			if (f) {
				f->u.fn = x;
				f->tag = ev->frame;
			}
			return f;
		}
		return ct_error(ev, x->sp, "%s cannot run at compile time", refused(x));
	default:
		return ct_error(ev, x->sp, "%s cannot run at compile time", refused(x));
	}
}

static struct cval *eval(struct ev *ev, struct node *x)
{
	if (ev->flow)
		return NULL;
	if (!step(ev, x))
		return NULL;
	if (++ev->depth > CT_MAX_DEPTH) {
		ev->depth--;
		return ct_error(ev, x->sp, "comptime evaluation nests deeper than %d", CT_MAX_DEPTH);
	}
	struct cval *v = eval1(ev, x);
	ev->depth--;
	if (!v && !ev->flow)  /* every path that returns NULL sets flow */
		return ct_error(ev, x->sp, "internal error: no value");
	return ev->flow ? NULL : v;
}

/* ---- driver -------------------------------------------------------------- */

static void ev_start(struct ev *ev, span origin, const char *what, const char *name)
{
	for (int i = 0; i < CT_LEVELS; i++)
		reset_level(ev, i);
	ev->level = 0;
	ev->steps = 0;
	ev->bytes = 0;
	ev->flow = F_NONE;
	ev->n = ev->frame = 0;
	ev->depth = ev->calls = 0;
	ev->ret = NULL;
	ev->origin = origin;
	ev->what = what;
	ev->what_name = name;
}

int comptime_scalar_binding(const struct program *p, const struct node *x)
{
	const struct decl *d = x->decl;
	if (x->kind != N_BINDING || !d || !d->ty || !d->mod || !x->b || !x->c || x->attrs ||
	    x->d || !x->a || x->a->kind != N_IDENT || (x->flags & NF_SHARED) ||
	    d->mod->std || p->progs || p->shaders || !strcmp(d->mod->name, "build") ||
	    !strcmp(d->name, "STD_TICK_US") || (d->kind != DK_CONST && d->kind != DK_STATIC) ||
	    (d->ty->kind != TY_INT && d->ty->kind != TY_FLOAT && d->ty->kind != TY_BOOL))
		return 0;
	return x->c->kind == N_INT || x->c->kind == N_BYTE || x->c->kind == N_DECIMAL ||
	       x->c->kind == N_BOOL;
}

/* A single literal cannot call a function, read a file, or allocate an
 * aggregate. Reuse the ordinary type, range and representation checks. */
struct cval *comptime_literal(struct program *p, struct decl *d, struct node *x)
{
	if (x->kind != N_INT && x->kind != N_BYTE && x->kind != N_DECIMAL && x->kind != N_BOOL)
		return NULL;
	struct ev ev = {.p = p, .budget = CT_DEFAULT_BUDGET, .memory = CT_DEFAULT_MEMORY};
	ev.tc.p = p;
	ev.tc.mod = d->mod;
	check_init(&ev.tc, x, d->ty);
	if (diag_error_count() || diag_warning_count())
		return NULL;
	struct cval *v = eval(&ev, x);
	if (!ev.flow && v && (v = coerce(&ev, x->sp, v, d->ty)))
		v = copy(&ev, v, LV_KEEP, x->sp);
	for (int i = 0; i < CT_LEVELS; i++)
		arena_free(&ev.lv[i]);
	return ev.flow ? NULL : v;
}

/* A function of types runs in the interpreter only, its comptime
 * expressions as part of each call. */
static int takes_types(struct node *fn)
{
	if (is_type_fn(fn))
		return 1;
	for (uint32_t i = 0; i < fn->n; i++) {
		struct node *t = fn->list[i]->a;
		if (t && t->kind == N_IDENT && t->name && !strcmp(t->name, "type"))
			return 1;
	}
	return 0;
}

struct site {
	struct node *x;
	struct node *fn;
};

struct sites {
	arena *a;  /* grown here by doubling */
	struct site *s;
	uint32_t n, cap;
};

/* Does x depend on a parameter of the generic function around it: name one,
 * or have a type that does? */
static int uses_generic(const struct node *x)
{
	if (!x)
		return 0;
	if ((x->ty && type_has_generic(x->ty)) || (x->decl && x->decl->kind == DK_GENERIC))
		return 1;
	if (uses_generic(x->a) || uses_generic(x->b) || uses_generic(x->c) || uses_generic(x->d))
		return 1;
	for (uint32_t i = 0; i < x->n; i++)
		if (uses_generic(x->list[i]))
			return 1;
	return 0;
}

static void add_site(struct sites *out, struct node *x, struct node *fn)
{
	if (out->n == out->cap) {
		uint32_t cap = out->cap ? out->cap * 2 : 16;
		struct site *s = arena_alloc(out->a, cap * sizeof *s);
		if (out->n)
			memcpy(s, out->s, out->n * sizeof *s);
		out->s = s;
		out->cap = cap;
	}
	out->s[out->n++] = (struct site){x, fn};
}

/* The parts of a static's first value that take computing: a call, an if, a
 * float's arithmetic. What the lowering writes out itself (literals and
 * constants, aggregates of them, references to them, an Atomic) is walked
 * to reach them. */
static void static_sites(struct node *x, struct node *fn, struct sites *out)
{
	int64_t v;
	if (!x || x->val)
		return;
	switch (x->kind) {
	case N_PAREN:
		static_sites(x->a, fn, out);
		return;
	case N_ARRAY: case N_TUPLE: case N_STRUCT_LIT:
		for (uint32_t i = 0; i < x->n; i++)
			static_sites(x->list[i], fn, out);
		return;
	case N_ARRAY_REPEAT: case N_FIELD_INIT:
		static_sites(x->a, fn, out);
		return;
	case N_CALL: {
		const struct node *f = x->a;
		if (x->ty && x->ty->kind == TY_ERROR)   /* not modelled: the lowering's to refuse */
			return;
		if ((f->kind == N_IDENT && f->decl && f->decl->kind == DK_BUILTIN) ||   /* Some(v) */
		    (f->kind == N_MEMBER && !f->decl && f->a && f->a->ty == t_type)) {   /* E.V(v), Atomic.new(v) */
			for (uint32_t i = 0; i < x->n; i++)
				static_sites(x->list[i], fn, out);
			return;
		}
		add_site(out, x, fn);
		return;
	}
	case N_UNARY:
		if (x->op == TOK_AMP) {
			static_sites(x->a, fn, out);
			return;
		}
		if (x->op == TOK_KW_COMPTIME) {
			add_site(out, x, fn);
			return;
		}
		if (x->a->kind == N_DECIMAL || const_int(NULL, x, &v, NULL) == 0)
			return;
		add_site(out, x, fn);
		return;
	case N_BINARY:
		if (const_int(NULL, x, &v, NULL) != 0)
			add_site(out, x, fn);
		return;
	case N_CAST:
		if (const_int(NULL, x->a, &v, NULL) != 0)
			add_site(out, x, fn);
		return;
	case N_MEMBER:   /* a constant's field */
		if (!x->decl && x->a && x->a->ty != t_type)
			add_site(out, x, fn);
		return;
	case N_IF: case N_MATCH: case N_INDEX: case N_BLOCK:
		add_site(out, x, fn);
		return;
	default:
		return;
	}
}

static void find_comptime(struct node *x, struct node *fn, struct sites *out)
{
	if (!x)
		return;
	if (x->kind == N_UNARY && x->op == TOK_KW_COMPTIME) {
		if (!(fn && fn->a && fn->a->n && uses_generic(x)))
			add_site(out, x, fn);
		return;  /* nested comptime runs as part of this one */
	}
	if (x->kind == N_FN && x != fn)
		return;
	if (x->kind == N_BINDING && x->op == TOK_KW_STATIC) {
		static_sites(x->c, fn, out);
		return;
	}
	find_comptime(x->a, fn, out);
	find_comptime(x->b, fn, out);
	find_comptime(x->c, fn, out);
	find_comptime(x->d, fn, out);
	for (uint32_t i = 0; i < x->n; i++)
		find_comptime(x->list[i], fn, out);
}

static void dump_value(FILE *out, const char *prefix, struct type *t, const struct cval *v)
{
	char buf[256];
	fprintf(out, "%s: %s = ", prefix, t ? type_str(t, buf, sizeof buf) : "?");
	comptime_print(out, v, 0);
	fputc('\n', out);
}

int comptime_run(struct program *p, const struct comptime_opts *o)
{
	static const struct comptime_opts none;
	arena ctx = {0};  /* the pass's own tables; values live in ev.lv and p->a */
	struct ct_project *pr = arena_alloc(&ctx, sizeof *pr);
	struct bind *env = arena_alloc(&ctx, CT_MAX_LOCALS * sizeof *env);
	struct sites sites = {&ctx, NULL, 0, 0};
	int before = diag_error_count();
	if (!o)
		o = &none;
	FILE *out = o->out ? o->out : stdout;
	if (ct_project_load(pr, p) != 0)
		goto done;
	struct sha256 reads;
	if (p->cache) {
		sha256_init(&reads);
		pr->read_hash = &reads;
	}
	p->mono_budget = pr->mono_budget;
	p->opt = o->opt < 0 ? 0 : o->opt ? o->opt : pr->opt;
	p->cfg = pr->cfg;
	if (p->cfg.app.icon[0]) {
		size_t n;
		char err[512];
		enum icon_target target = p->family && !strcmp(p->family, "ios") ? ICON_IOS :
					  p->family && !strcmp(p->family, "android") ? ICON_ANDROID : ICON_DESKTOP;
		unsigned limit = target == ICON_DESKTOP ? APP_ICON_BYTES_MAX : MOBILE_ICON_BYTES_MAX;
		const uint8_t *png = ct_read_file(pr, &p->a, p->cfg.app.icon, limit, &n, err, sizeof err);
		if (!png) {
			error_at(p->cfg.app.table, "[app] icon (%s_ICON_BYTES_MAX = %u): %s",
				 target == ICON_DESKTOP ? "APP" : "MOBILE", limit, err);
			goto done;
		}
		if (app_icon(&p->cfg.app, png, n, target) != 0)
			goto done;
	}

	if (p->cfg.android.splash_icon[0] && p->family && !strcmp(p->family, "android")) {
		struct desktop_app splash = {.table = p->cfg.android.table};
		char err[512];
		size_t n;
		const uint8_t *png = ct_read_file(pr, &p->a, p->cfg.android.splash_icon,
						  MOBILE_ICON_BYTES_MAX, &n, err, sizeof err);
		if (!png) {
			error_at(splash.table, "[android] splash_icon: %s", err);
			goto done;
		}
		if (app_icon(&splash, png, n, ICON_ANDROID_SPLASH))
			goto done;
		p->cfg.android.splash_png = png;
		p->cfg.android.splash_len = (uint32_t)n;
	}

	struct ev ev = {.p = p, .proj = pr, .env = env, .debug = o->debug || p->opt == 3};
	ev.tc.p = p;
	ev.tc.underscore = intern_cstr(&p->names, "_");
	ev.budget = o->budget ? o->budget : pr->budget ? pr->budget : CT_DEFAULT_BUDGET;
	ev.memory = o->memory ? o->memory : pr->memory ? pr->memory : CT_DEFAULT_MEMORY;

	for (uint32_t i = 0; i < p->nmods; i++) {
		struct module *m = p->mods[i];
		for (uint32_t j = 0; j < m->nfiles; j++) {
			struct node *root = m->files[j].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *x = root->list[k];
				if (x->kind == N_BINDING && x->op == TOK_KW_CONST && x->decl && x->c) {
					ev_start(&ev, x->decl->sp, "constant", x->decl->name);
					ev.tc.mod = m;
					const_value(&ev, x->decl, x->nsp);
				} else if (x->kind == N_BINDING && x->op == TOK_KW_STATIC && x->c) {
					static_sites(x->c, x, &sites);
				} else if (x->kind == N_FN && x->c && !takes_types(x)) {
					find_comptime(x->c, x, &sites);
				} else if (x->kind == N_REG && x->decl && x->a) {
					/* The address, for the manifest pass. */
					struct decl *d = x->decl;
					ev_start(&ev, d->sp, "the address of register", d->name);
					ev.tc.mod = m;
					struct cval *v = eval(&ev, x->a);
					if (!ev.flow && v && (v = coerce(&ev, x->a->sp, v, t_uint_bits(32))))
						d->val = copy(&ev, v, LV_KEEP, x->a->sp);
					d->cstate = d->val ? 2 : 3;
				}
			}
		}
	}
	for (uint32_t i = 0; i < sites.n; i++) {
		struct node *x = sites.s[i].x, *fn = sites.s[i].fn;
		if (fn->kind == N_BINDING)
			ev_start(&ev, x->sp, "the static", fn->decl ? fn->decl->name : NULL);
		else
			ev_start(&ev, x->sp, "this comptime expression", NULL);
		ev.tc.mod = fn->decl ? fn->decl->mod : p->mods[0];
		int ct = x->kind == N_UNARY && x->op == TOK_KW_COMPTIME;   /* else a static's (static_sites) */
		struct cval *v = eval(&ev, ct ? x->a : x);
		if (!ev.flow && v && (v = coerce(&ev, x->sp, v, x->ty)))
			x->val = copy(&ev, v, LV_KEEP, x->sp);
		if (ev.flow == F_UNWIND)
			ct_error(&ev, x->sp, "'return ... from %s' found no call of '%s' inside this "
				 "comptime expression", ev.unwind->name, ev.unwind->name);
		else if (ev.flow == F_RETURN || ev.flow == F_BREAK || ev.flow == F_CONTINUE)
			ct_error(&ev, x->sp, "control cannot leave a comptime expression");
	}

	/* Program bodies, through std.program (docs/program.md §6). */
	if (diag_error_count() == before && program_any(p))
		program_bodies((struct ct_ev *)&ev, p, o->programs, out);
	/* Shader bodies, through std.shader (docs/shader.md §5). */
	if (diag_error_count() == before && shader_any(p))
		shader_bodies((struct ct_ev *)&ev, p, o->shaders, out);

	if (o->dump && diag_error_count() == before) {
		for (uint32_t i = 0; i < p->nmods; i++) {
			struct module *m = p->mods[i];
			for (uint32_t j = 0; j < m->nfiles; j++) {
				struct node *root = m->files[j].root;
				for (uint32_t k = 0; k < root->n; k++) {
					struct node *x = root->list[k];
					if (x->kind != N_BINDING || x->op != TOK_KW_CONST || !x->decl ||
					    !x->decl->val)
						continue;
					char name[256];
					snprintf(name, sizeof name, "const %s%s%s", i ? m->name : "",
						 i ? "." : "", x->decl->name);
					dump_value(out, name, x->decl->ty, x->decl->val);
				}
			}
		}
		for (uint32_t i = 0; i < sites.n; i++) {
			struct node *x = sites.s[i].x, *fn = sites.s[i].fn;
			uint32_t line, col;
			char where[256];
			if (!x->val)
				continue;
			diag_line_col(x->sp.file, x->sp.start, &line, &col);
			snprintf(where, sizeof where, "comptime @%u:%u in %s %s", line, col,
				 fn->kind == N_BINDING ? "static" : "fn",
				 fn->kind == N_BINDING && fn->decl ? fn->decl->name : fn->name ? fn->name : "?");
			dump_value(out, where, x->ty ? strip_refs(x->ty) : NULL, x->val);
		}
	}
	if (pr->read_hash)
		sha256_final(pr->read_hash, p->reads_sha);
	if (!o->no_lock && diag_error_count() == before)
		ct_write_lock(pr);
	for (int i = 0; i < CT_LEVELS; i++)
		arena_free(&ev.lv[i]);
done:
	p->external_inputs |= pr->nreads || pr->nallow;
	ct_project_free(pr);
	arena_free(&ctx);
	return diag_error_count() - before;
}

/* ---- the interface program.c uses (docs/comptime.md §7) ------------------ */

void ct_begin(struct ct_ev *c, span origin, const char *what, const char *name,
	      struct module *m)
{
	struct ev *ev = (struct ev *)c;
	ev_start(ev, origin, what, name);
	ev->tc.mod = m;
}

int ct_failed(const struct ct_ev *c)
{
	return ((const struct ev *)c)->flow != F_NONE;
}

struct cval *ct_eval(struct ct_ev *c, struct node *x, struct type *t)
{
	struct ev *ev = (struct ev *)c;
	struct cval *v = eval(ev, x);
	if (!ev->flow && v)
		v = coerce(ev, x->sp, v, t);
	return ev->flow ? NULL : v;
}

struct cval *ct_call(struct ct_ev *c, span at, struct node *fn, struct cval **args, uint32_t n)
{
	struct ev *ev = (struct ev *)c;
	struct node site = {.kind = N_CALL, .sp = at};
	struct cval *r = call_fn(ev, &site, fn, args, n);
	if (ev->flow == F_UNWIND)
		return ct_error(ev, at, "'return ... from %s' found no call of '%s'", ev->unwind->name,
				ev->unwind->name);
	return ev->flow ? NULL : r;
}

struct cval *ct_agg(struct ct_ev *c, int kind, struct type *ty, uint32_t n, uint32_t cap,
		    span at)
{
	return cv_agg((struct ev *)c, kind, ty, n, cap, at);
}

struct cval *ct_scalar(struct ct_ev *c, int kind, uint64_t bits, struct type *ty, span at)
{
	struct cval *v = cv_new((struct ev *)c, kind, ty, at);
	if (v)
		v->u.i = (int64_t)bits;
	return v;
}

struct cval *ct_ref(struct ct_ev *c, struct cval *to, struct type *ty, span at)
{
	struct cval *v = cv_new((struct ev *)c, CV_REF, ty, at);
	if (v)
		v->u.ref = to;
	return v;
}

int ct_store(struct ct_ev *c, struct cval *slot, const struct cval *v, span at)
{
	return copy_into((struct ev *)c, slot, v, slot->lvl, at);
}

struct cval *ct_keep(struct ct_ev *c, const struct cval *v, span at)
{
	return copy((struct ev *)c, v, LV_KEEP, at);
}

int ct_quantity(const char *method, const char *digits, size_t len, int64_t *base,
		const char **unit)
{
	int k = unit_index(method);
	int64_t whole = 0, frac = 0, div = 1, scale;
	int after = 0;
	if (k < 0)
		return -1;
	scale = units[k].scale;
	for (size_t i = 0; i < len; i++) {
		char ch = digits[i];
		if (ch == '_')
			continue;
		if (ch == '.' && !after) {
			after = 1;
			continue;
		}
		if (ch < '0' || ch > '9' || div > INT64_MAX / 10 / scale || whole > INT64_MAX / 10)
			return -2;
		if (after)
			frac = frac * 10 + (ch - '0'), div *= 10;
		else
			whole = whole * 10 + (ch - '0');
	}
	if ((frac * scale) % div || whole > (INT64_MAX - frac * scale / div) / scale)
		return -2;
	*base = whole * scale + frac * scale / div;
	*unit = units[k].unit;
	return 0;
}

uint64_t comptime_steps(const struct decl *d)
{
	return d->csteps;
}

/* ---- printing ------------------------------------------------------------ */

static void print_text(FILE *out, const struct cval *v)
{
	fputc('"', out);
	for (uint32_t i = 0; i < v->u.agg.n; i++) {
		int c = (int)(v->u.agg.e[i].u.i & 0xff);
		switch (c) {
		case '\n': fputs("\\n", out); break;
		case '\r': fputs("\\r", out); break;
		case '\t': fputs("\\t", out); break;
		case '"': fputs("\\\"", out); break;
		case '\\': fputs("\\\\", out); break;
		default:
			if (c >= 0x20 && c < 0x7f)
				fputc(c, out);
			else
				fprintf(out, "\\x%02x", c);
		}
	}
	fputc('"', out);
}

static void print_qty(FILE *out, const struct cval *v)
{
	const char *unit = v->ty && v->ty->name ? v->ty->name : "";
	for (size_t i = 0; i < sizeof units / sizeof *units; i++)
		if (!strcmp(units[i].unit, unit) && strcmp(units[i].name, "baud") &&
		    v->u.i % units[i].scale == 0) {
			fprintf(out, "%" PRId64 ".%s()", v->u.i / units[i].scale, units[i].name);
			return;
		}
	fprintf(out, "%" PRId64, v->u.i);
}

static void print_elems(FILE *out, const struct cval *v, uint32_t from, const char *open,
			const char *close, int indent)
{
	uint32_t n = v->u.agg.n - from;
	int wrap = n > 16;
	fputs(open, out);
	for (uint32_t i = 0; i < n; i++) {
		if (wrap && i % 16 == 0)
			fprintf(out, "%s\n%*s", i ? "," : "", indent + 4, "");
		else if (i)
			fputs(", ", out);
		comptime_print(out, &v->u.agg.e[from + i], indent + 4);
	}
	if (wrap)
		fprintf(out, ",\n%*s", indent, "");
	fputs(close, out);
}

void comptime_print(FILE *out, const struct cval *v, int indent)
{
	char buf[256];
	switch (v->kind) {
	case CV_UNIT: fputs("()", out); return;
	case CV_BOOL: fputs(v->u.i ? "true" : "false", out); return;
	case CV_INT:
		int_text(buf, sizeof buf, (uint64_t)v->u.i, v->ty);
		fputs(buf, out);
		return;
	case CV_FLOAT: print_float(out, v); return;
	case CV_QTY: print_qty(out, v); return;
	case CV_TYPE: fputs(type_str(v->u.t, buf, sizeof buf), out); return;
	case CV_FN: fprintf(out, "fn %s", v->u.fn->name ? v->u.fn->name : "?"); return;
	case CV_REF:
		fputc('&', out);
		comptime_print(out, v->u.ref, indent);
		return;
	case CV_ARRAY:
		if (v->flags & CVF_TEXT)
			print_text(out, v);
		else
			print_elems(out, v, 0, "[", "]", indent);
		return;
	case CV_TUPLE:
		print_elems(out, v, 0, "(", v->u.agg.n == 1 ? ",)" : ")", indent);
		return;
	case CV_OPTION:
		if (!v->tag) {
			fputs("None", out);
			return;
		}
		print_elems(out, v, 0, "Some(", ")", indent);
		return;
	case CV_RESULT:
		print_elems(out, v, 0, v->tag ? "Err(" : "Ok(", ")", indent);
		return;
	case CV_RANGE:
		if (v->tag & 1)
			comptime_print(out, &v->u.agg.e[0], indent);
		fputs("..", out);
		if (v->tag & 2)
			comptime_print(out, &v->u.agg.e[1], indent);
		return;
	case CV_STRUCT: case CV_ENUM: {
		struct node *s = v->ty ? struct_node(v->ty) : NULL;
		struct node *fields = s;
		if (v->kind == CV_ENUM) {
			if (!s || v->tag >= s->n) {
				fputs("<enum>", out);
				return;
			}
			fields = s->list[v->tag];
			fprintf(out, "%s.%s", s->name, fields->name);
			if (!v->u.agg.n)
				return;
			if (!(fields->flags & NF_RECORD)) {
				print_elems(out, v, 0, "(", ")", indent);
				return;
			}
		} else {
			fputs(s ? s->name : "struct", out);
		}
		fputs(" {", out);
		for (uint32_t i = 0, k = 0; fields && i < fields->n && k < v->u.agg.n; i++) {
			if (v->kind == CV_STRUCT && fields->list[i]->kind != N_FIELD)
				continue;
			fprintf(out, "%s %s: ", k ? "," : "", fields->list[i]->name);
			comptime_print(out, &v->u.agg.e[k++], indent);
		}
		fputs(" }", out);
		return;
	}
	}
}

/* ---- layouts ------------------------------------------------------------- */

static int put_int(uint8_t *b, uint64_t bits, uint32_t size, int big)
{
	for (uint32_t i = 0; i < size; i++)
		b[big ? size - 1 - i : i] = (uint8_t)(bits >> (8 * i));
	return 0;
}

static uint64_t get_int(const uint8_t *b, uint32_t size, int big)
{
	uint64_t r = 0;
	for (uint32_t i = 0; i < size; i++)
		r |= (uint64_t)b[big ? size - 1 - i : i] << (8 * i);
	return r;
}

static int is_big_endian(const struct type *t)
{
	size_t n = t->name ? strlen(t->name) : 0;
	return (t->flags & INT_ENDIAN) && n > 2 && !strcmp(t->name + n - 2, "be");
}

/* Writes v (type t, laid out) at b, which has room for t->size bytes. */
static int lay(const struct cval *v, struct type *t, uint8_t *b)
{
	struct type *ft[256];
	uint32_t offs[256];
	v = deref((struct cval *)v);
	switch (t->kind) {
	case TY_BOOL:
		b[0] = v->kind == CV_BOOL && v->u.i;
		return 0;
	case TY_INT:
		if (v->kind != CV_INT || (t->flags & INT_VAR))
			return -1;
		return put_int(b, (uint64_t)v->u.i, t->size, is_big_endian(t));
	case TY_FLOAT:
		if (v->kind != CV_FLOAT || !v->ty || v->ty->bits != t->bits)
			return -1;
		return put_int(b, (uint64_t)v->u.i, t->size, 0);
	case TY_ARRAY: {
		uint32_t es = (t->a->size + t->a->align - 1) / t->a->align * t->a->align, off = 0;
		if (v->kind != CV_ARRAY || t->a->varsize)
			return -1;
		if (t->sub == ARR_FIXED && v->u.agg.n != t->len)
			return -1;
		if (t->sub == ARR_CAP) {
			uint32_t pre = cap_len_size(t->len);
			put_int(b, v->u.agg.n, pre, 0);
			off = (pre + t->a->align - 1) / t->a->align * t->a->align;
		}
		for (uint32_t i = 0; i < v->u.agg.n; i++)
			if (lay(&v->u.agg.e[i], t->a, b + off + i * es) != 0)
				return -1;
		return 0;
	}
	case TY_TUPLE: case TY_STRUCT: {
		uint32_t n = type_fields(t, ft, offs, 256);
		if ((v->kind != CV_TUPLE && v->kind != CV_STRUCT) || n != v->u.agg.n)
			return -1;
		for (uint32_t i = 0; i < n; i++)
			if (offs[i] == UINT32_MAX || lay(&v->u.agg.e[i], ft[i], b + offs[i]) != 0)
				return -1;
		return 0;
	}
	case TY_ENUM: {
		int64_t tag;
		uint32_t ts, po;
		if (v->kind != CV_ENUM)
			return -1;
		uint32_t n = type_variant(t, v->tag, &tag, &ts, &po, ft, offs, 256);
		if (n != v->u.agg.n)
			return -1;
		put_int(b, (uint64_t)tag, ts, 0);
		for (uint32_t i = 0; i < n; i++)
			if (offs[i] == UINT32_MAX || lay(&v->u.agg.e[i], ft[i], b + po + offs[i]) != 0)
				return -1;
		return 0;
	}
	case TY_OPTION: case TY_RESULT: {
		if (t->a->kind == TY_REF || (v->kind != CV_OPTION && v->kind != CV_RESULT))
			return -1;
		b[0] = (uint8_t)v->tag;  /* Option: 1 is Some; Result: 1 is Err */
		if (!v->u.agg.n)
			return 0;
		struct type *pt = t->kind == TY_OPTION || v->tag == 0 ? t->a : t->b;
		return lay(&v->u.agg.e[0], pt, b + t->align);
	}
	case TY_UNIT:
		return 0;
	default:
		return -1;
	}
}

long comptime_to_bytes(const struct cval *v, struct type *t, uint8_t *buf, size_t cap)
{
	v = deref((struct cval *)v);
	if (!v || type_layout(t) != 0)
		return -1;
	if (t->kind == TY_ARRAY && (t->sub == ARR_FROZEN || t->sub == ARR_GROW ||
				    t->sub == ARR_SHRINK)) {
		if (v->kind != CV_ARRAY || type_layout(t->a) != 0 || t->a->varsize)
			return -1;
		uint32_t es = (t->a->size + t->a->align - 1) / t->a->align * t->a->align;
		size_t n = (size_t)v->u.agg.n * es;
		if (n > cap)
			return -1;
		memset(buf, 0, n);
		for (uint32_t i = 0; i < v->u.agg.n; i++)
			if (lay(&v->u.agg.e[i], t->a, buf + (size_t)i * es) != 0)
				return -1;
		return (long)n;
	}
	if (t->varsize || t->size > cap)
		return -1;
	memset(buf, 0, t->size);
	return lay(v, t, buf) == 0 ? (long)t->size : -1;
}

/* Reads a value of type t (laid out, n bytes) from b into out. */
static long from_bytes(struct ev *ev, span at, const uint8_t *b, size_t n, struct type *t,
		       struct cval *out)
{
	struct type *ft[256];
	uint32_t offs[256];
	if (type_layout(t) != 0 || t->varsize || t->size > n) {
		ct_error(ev, at, "%s cannot be read from bytes at compile time", tys(t));
		return -1;
	}
	memset(out, 0, sizeof *out);
	out->ty = t;
	switch (t->kind) {
	case TY_BOOL:
		if (b[0] > 1) {
			ct_error(ev, at, "byte %u is not a bool", b[0]);
			return -1;
		}
		out->kind = CV_BOOL;
		out->u.i = b[0];
		return t->size;
	case TY_INT: {
		uint64_t bits = get_int(b, t->size, is_big_endian(t));
		out->kind = CV_INT;
		out->u.i = (int64_t)((t->flags & INT_SIGNED) ? sext(bits, t->bits) : bits);
		return t->size;
	}
	case TY_FLOAT:
		out->kind = CV_FLOAT;
		out->u.i = (int64_t)get_int(b, t->size, 0);
		return t->size;
	case TY_ARRAY: {
		if (t->sub != ARR_FIXED)
			break;
		uint32_t es = (t->a->size + t->a->align - 1) / t->a->align * t->a->align;
		struct cval *a = cv_agg(ev, CV_ARRAY, t, t->len, 0, at);
		if (!a)
			return -1;
		for (uint32_t i = 0; i < t->len; i++)
			if (from_bytes(ev, at, b + i * es, n - i * es, t->a, &a->u.agg.e[i]) < 0)
				return -1;
		*out = *a;
		return t->size;
	}
	case TY_TUPLE: case TY_STRUCT: {
		uint32_t nf = type_fields(t, ft, offs, 256);
		struct cval *s = cv_agg(ev, t->kind == TY_TUPLE ? CV_TUPLE : CV_STRUCT, t, nf, 0, at);
		if (!s)
			return -1;
		for (uint32_t i = 0; i < nf; i++)
			if (from_bytes(ev, at, b + offs[i], n - offs[i], ft[i], &s->u.agg.e[i]) < 0)
				return -1;
		*out = *s;
		return t->size;
	}
	case TY_ENUM: {
		struct node *e = struct_node(t);
		for (uint32_t k = 0; e && k < e->n; k++) {
			int64_t tag;
			uint32_t ts, po;
			uint32_t nf = type_variant(t, k, &tag, &ts, &po, ft, offs, 256);
			if (get_int(b, ts, 0) != (uint64_t)tag)
				continue;
			struct cval *s = cv_agg(ev, CV_ENUM, t, nf, 0, at);
			if (!s)
				return -1;
			s->tag = k;
			for (uint32_t i = 0; i < nf; i++)
				if (from_bytes(ev, at, b + po + offs[i], n - po - offs[i], ft[i],
					       &s->u.agg.e[i]) < 0)
					return -1;
			*out = *s;
			return t->size;
		}
		int64_t tag0;
		uint32_t ts0, po0;
		type_variant(t, 0, &tag0, &ts0, &po0, ft, offs, 256);
		ct_error(ev, at, "tag %" PRIu64 " is not a variant of %s", get_int(b, ts0, 0), tys(t));
		return -1;
	}
	default:
		break;
	}
	ct_error(ev, at, "%s cannot be read from bytes at compile time", tys(t));
	return -1;
}
