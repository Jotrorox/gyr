/* program bodies: the header lines and the token range of each `program`
 * block, handed as values to std.program's parser running in the comptime
 * interpreter; its sequence AST stays on the PROGRAM node for the engines,
 * and `gyr check --programs` prints it (docs/program.md §6). */

#include "program.h"
#include "contract.h"
#include "types_impl.h"

#include <inttypes.h>
#include <string.h>

int prog_dir(const struct node *line)
{
	uint32_t n = line->aux.end - line->aux.start;
	return n == 2 ? PD_IN : n == 3 ? PD_OUT : PD_INOUT;
}

int program_any(const struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t j = 0; j < p->mods[i]->nfiles; j++) {
			const struct node *root = p->mods[i]->files[j].root;
			for (uint32_t k = 0; root && k < root->n; k++)
				if (root->list[k]->kind == N_PROGRAM)
					return 1;
		}
	return 0;
}

/* ---- values of std.program's types ---------------------------------------- */

struct lib {
	struct program *p;
	struct ct_ev *ev;
	struct module *m;      /* std.program */
	span at;               /* the program, for allocation errors */
	int dump;              /* --programs: every program lowered, loaded or not */
};

static struct decl *lib_decl(struct lib *L, const char *name, enum decl_kind kind)
{
	struct decl *d = symtab_get(&L->m->items, intern_cstr(&L->p->names, name));
	if (!d || d->kind != kind || !d->node) {
		error_at(L->at, "std.program has no %s '%s', which the compiler hands program bodies "
			 "to (docs/stdlib.md)", kind == DK_FN ? "fn" : "type", name);
		return NULL;
	}
	return d;
}

static struct type *lib_type(struct lib *L, const char *name)
{
	struct decl *d = symtab_get(&L->m->items, intern_cstr(&L->p->names, name));
	if (d && (d->kind == DK_STRUCT || d->kind == DK_ENUM) && d->node)
		return t_named(d->kind == DK_STRUCT ? TY_STRUCT : TY_ENUM, d, NULL, 0);
	error_at(L->at, "std.program has no type '%s', which the compiler hands program bodies to "
		 "(docs/stdlib.md)", name);
	return NULL;
}

/* A value of struct type st, every field the zero of its kind. */
static struct cval *new_struct(struct lib *L, struct type *st)
{
	return st ? ct_agg(L->ev, CV_STRUCT, st, st->decl->node->n, 0, L->at) : NULL;
}

/* The field named name of struct value sv; *ft its type. */
static struct cval *field(struct lib *L, struct cval *sv, const char *name, struct type **ft)
{
	struct node *s = sv ? sv->ty->decl->node : NULL;
	for (uint32_t i = 0; s && i < s->n && i < sv->u.agg.n; i++)
		if (!strcmp(s->list[i]->name, name)) {
			*ft = field_type(sv->ty, s->list[i]);
			return &sv->u.agg.e[i];
		}
	if (sv)
		error_at(L->at, "std.program's %s has no field '%s' (docs/stdlib.md)",
			 sv->ty->decl->name, name);
	return NULL;
}

/* Whether struct value sv has a field named name (a field the library may lack). */
static int has_field(const struct cval *sv, const char *name)
{
	const struct node *s = sv ? sv->ty->decl->node : NULL;
	for (uint32_t i = 0; s && i < s->n; i++)
		if (!strcmp(s->list[i]->name, name))
			return 1;
	return 0;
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

/* An enum value of type et (fieldless), the variant named name. */
static struct cval *enum_val(struct lib *L, struct type *et, const char *name)
{
	struct node *e = et && et->kind == TY_ENUM ? et->decl->node : NULL;
	for (uint32_t i = 0; e && i < e->n; i++)
		if (!strcmp(e->list[i]->name, name)) {
			struct cval *v = ct_agg(L->ev, CV_ENUM, et, 0, 0, L->at);
			if (v)
				v->tag = i;
			return v;
		}
	error_at(L->at, "std.program's %s has no variant '%s' (docs/stdlib.md)",
		 et ? tys(et) : "?", name);
	return NULL;
}

static int set_enum(struct lib *L, struct cval *sv, const char *name, const char *variant)
{
	struct type *ft;
	struct cval *f = field(L, sv, name, &ft);
	return set(L, f, f ? enum_val(L, ft, variant) : NULL);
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

static const char *src_text(span sp)
{
	return diag_file(sp.file)->text + sp.start;
}

/* ---- the header ----------------------------------------------------------- */

/* Header { name, sp, clock, balanced, pins: [Pins; ..], streams: [Stream; ..] }
 * from the PROGRAM node's lines, the clock evaluated here. */
static struct cval *header_val(struct lib *L, struct node *x, struct type *ht)
{
	struct cval *h = new_struct(L, ht);
	struct type *pt, *st;
	struct cval *pins = field(L, h, "pins", &pt), *streams = field(L, h, "streams", &st);
	if (pins && (pt->kind != TY_ARRAY || pt->sub != ARR_CAP || st->kind != TY_ARRAY ||
		     st->sub != ARR_CAP)) {
		error_at(L->at, "std.program's Header holds its pins and streams in capped arrays "
			 "(docs/stdlib.md)");
		return NULL;
	}
	if (!pins || !streams || set_text(L, h, "name", src_text(x->aux), x->aux.end - x->aux.start) ||
	    set_span(L, h, "sp", x->aux) || set_int(L, h, "clock", 0) ||
	    set_int(L, h, "balanced", 0))
		return NULL;
	struct cval *pa = ct_agg(L->ev, CV_ARRAY, pt, 0, pt->len, L->at);
	struct cval *sa = ct_agg(L->ev, CV_ARRAY, st, 0, st->len, L->at);
	for (uint32_t i = 0; pa && sa && i < x->n; i++) {
		struct node *l = x->list[i];
		static const char *const dirs[] = {"", "In", "Out", "InOut"};
		uint64_t v = 0;
		if (l->kind == N_PROG_CLOCK) {
			struct cval *hz = ct_eval(L->ev, l->a, t_unitq("Frequency"));
			if (!hz)
				return NULL;
			if (hz->u.i <= 0 || hz->u.i > UINT32_MAX) {
				error_at(l->a->sp, "a program's clock is 1 Hz to 4294967295 Hz");
				return NULL;
			}
			if (set_int(L, h, "clock", (uint64_t)hz->u.i))
				return NULL;
		} else if (l->kind == N_PROG_FLAG) {
			if (set_int(L, h, "balanced", 1))
				return NULL;
		} else if (l->kind == N_PROG_PINS || l->kind == N_PROG_STREAM) {
			struct cval *arr = l->kind == N_PROG_PINS ? pa : sa;
			struct type *et = (l->kind == N_PROG_PINS ? pt : st)->a;
			struct cval *e = new_struct(L, et);
			if (!e || set_text(L, e, "name", l->name, strlen(l->name)) ||
			    set_span(L, e, "sp", l->nsp) || set_enum(L, e, "dir", dirs[prog_dir(l)]))
				return NULL;
			if (l->kind == N_PROG_PINS) {
				int_literal(l->a, &v);
				if (set_int(L, e, "count", v))
					return NULL;
			} else {
				uint32_t bits = l->ty ? l->ty->bits : 32;
				v = bits;
				if (l->c)
					int_literal(l->c, &v);
				int left = l->b && !strcmp(l->b->name, "left");
				if (set_int(L, e, "width", bits) || set_int(L, e, "count", v) ||
				    set_enum(L, e, "shift", left ? "Left" : "Right"))
					return NULL;
			}
			arr->u.agg.e[arr->u.agg.n].kind = CV_UNIT;
			if (ct_store(L->ev, &arr->u.agg.e[arr->u.agg.n], e, L->at))
				return NULL;
			arr->u.agg.n++;
		}
	}
	if (set(L, pins, pa) || set(L, streams, sa))
		return NULL;
	/* [program.NAME] mode, the cpu engine's (docs/program.md §17.11): one_program sets it */
	if (has_field(h, "mode") && (set_int(L, h, "mode", 0) || set_span(L, h, "mode_sp", x->aux)))
		return NULL;
	return h;
}

/* ---- the body's tokens ---------------------------------------------------- */

/* The first token of the body: after the opening brace, every header
 * line and the line breaks after them. */
static uint32_t body_start(const struct node *x)
{
	uint32_t from = x->n ? x->list[x->n - 1]->sp.end : 0, i = 1;
	while (i + 1 < x->ntoks && (x->toks[i].sp.start < from || x->toks[i].kind == TOK_NEWLINE ||
				   x->toks[i].kind == TOK_SEMI))
		i++;
	return i;
}

/* INT|DECIMAL . unit ( ): a quantity, folded into one token. *len is the
 * number of tokens it takes; 0 if t is not one. */
static int quantity(const struct token *t, uint32_t left, int64_t *v, const char **unit,
		    uint32_t *len)
{
	char m[16];
	*len = 0;
	if ((t[0].kind != TOK_INT && t[0].kind != TOK_DECIMAL) || left < 5 ||
	    t[1].kind != TOK_DOT || t[2].kind != TOK_IDENT || t[3].kind != TOK_LPAREN ||
	    t[4].kind != TOK_RPAREN || t[2].sp.end - t[2].sp.start >= sizeof m)
		return 0;
	memcpy(m, src_text(t[2].sp), t[2].sp.end - t[2].sp.start);
	m[t[2].sp.end - t[2].sp.start] = 0;
	int rc = ct_quantity(m, src_text(t[0].sp), t[0].sp.end - t[0].sp.start, v, unit);
	if (rc == -1)
		return 0;
	*len = 5;
	return rc == 0 ? 1 : -1;
}

/* Token { kind, text, value, unit, sp } for each token of the body, the
 * newlines included, and a last End token at the closing brace. */
static struct cval *tokens_val(struct lib *L, struct node *x, struct type *arr_t)
{
	struct type *tt = arr_t->a;
	uint32_t first = body_start(x), last = x->ntoks - 1, n = 0;
	if (last - first + 1 > PROG_MAX_TOKENS) {
		error_at(x->toks[first].sp, "this program body has more than PROG_MAX_TOKENS = %d "
			 "tokens", PROG_MAX_TOKENS);
		return NULL;
	}
	struct cval *a = ct_agg(L->ev, CV_ARRAY, arr_t, 0, last - first + 1, L->at);
	for (uint32_t i = first; a && i <= last; i++) {
		const struct token *t = &x->toks[i];
		struct cval *v = new_struct(L, tt);
		const char *kind, *unit = "None";
		span sp = t->sp;
		uint64_t value = 0;
		int64_t q;
		const char *qunit;
		uint32_t qlen;
		int qrc = i < last ? quantity(t, last - i, &q, &qunit, &qlen) : 0;
		if (!v)
			return NULL;
		if (qrc < 0) {
			sp.end = t[qlen - 1].sp.end;
			error_at(sp, "this quantity is not a whole number of its base unit, or too large");
			return NULL;
		}
		if (i == last) {
			kind = "End";
		} else if (qrc > 0) {
			kind = "Qty";
			unit = qunit;
			value = (uint64_t)q;
			sp.end = t[qlen - 1].sp.end;
			i += qlen - 1;
		} else {
			switch (t->kind) {
			case TOK_NEWLINE: kind = "Newline"; break;
			case TOK_IDENT: case TOK_RESERVED: kind = "Ident"; break;
			case TOK_INT: kind = "Int"; value = t->value; break;
			case TOK_DECIMAL: case TOK_STRING: case TOK_BYTE: case TOK_BYTES:
				kind = "Literal";
				break;
			default:
				kind = t->kind >= TOK_KW_AFFINE && t->kind <= TOK_KW_WHILE ? "Keyword"
					: "Punct";
				break;
			}
			if (t->kind == TOK_IDENT && sp.end - sp.start > PROG_TEXT_MAX) {
				error_at(sp, "a name in a program body has at most PROG_TEXT_MAX = %d bytes",
					 PROG_TEXT_MAX);
				return NULL;
			}
		}
		size_t len = i == last || t->kind == TOK_NEWLINE ? 0 : sp.end - sp.start;
		if (set_enum(L, v, "kind", kind) || set_enum(L, v, "unit", unit) ||
		    set_int(L, v, "value", value) || set_text(L, v, "text", src_text(sp), len) ||
		    set_span(L, v, "sp", sp))
			return NULL;
		a->u.agg.e[n].kind = CV_UNIT;
		if (ct_store(L->ev, &a->u.agg.e[n], v, L->at))
			return NULL;
		a->u.agg.n = ++n;
	}
	return a;
}

/* ---- the pass ------------------------------------------------------------- */

static struct module *std_program(struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		if (p->mods[i]->std && (!strcmp(p->mods[i]->name, "std.program") ||
					!strcmp(p->mods[i]->name, "program")))
			return p->mods[i];
	return NULL;
}

/* The header lines as the type checker saw them. */
static void dump_header(FILE *out, const char *prefix, struct node *x, struct cval *h)
{
	uint32_t line, col;
	diag_line_col(x->aux.file, x->aux.start, &line, &col);
	fprintf(out, "program %s%s @%u:%u\n", prefix, x->name, line, col);
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *l = x->list[i];
		uint64_t v = 0;
		switch (l->kind) {
		case N_PROG_CLOCK: {
			struct type *ft;
			struct lib L = {0};
			struct cval *hz = field(&L, h, "clock", &ft);
			fprintf(out, "  clock %" PRId64 " Hz\n", hz ? hz->u.i : 0);
			break;
		}
		case N_PROG_FLAG:
			fprintf(out, "  %s\n", l->name);
			break;
		case N_PROG_PINS:
			int_literal(l->a, &v);
			fprintf(out, "  %.*s %s: %" PRIu64 " pin%s\n", (int)(l->aux.end - l->aux.start),
				src_text(l->aux), l->name, v, v == 1 ? "" : "s");
			break;
		case N_PROG_STREAM: {
			uint64_t bits = l->ty ? l->ty->bits : 32;
			v = bits;
			if (l->c)
				int_literal(l->c, &v);
			fprintf(out, "  %.*s %s: %s shift %s %" PRIu64 "\n",
				(int)(l->aux.end - l->aux.start), src_text(l->aux), l->name,
				l->ty ? tys(l->ty) : "?", l->b ? l->b->name : "right", v);
			break;
		}
		default:
			break;
		}
	}
}

/* ---- engines (docs/program.md §10) ---------------------------------------- */

/* The device module's CAPS.programs as written ("pio"), read from the
 * syntax: the driver needs it before the program is resolved. */
static void caps_engine(const struct program *p, char *buf, size_t cap)
{
	buf[0] = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strncmp(p->mods[i]->name, "hal.devices.", 12) != 0)
			continue;
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++) {
			const struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k], *lit = x->c;
				if (x->kind != N_BINDING || !x->a || !x->a->name ||
				    strcmp(x->a->name, "CAPS") || !lit || lit->kind != N_STRUCT_LIT)
					continue;
				for (uint32_t j = 0; j < lit->n; j++) {
					const struct node *fi = lit->list[j];
					if (fi->kind != N_FIELD_INIT || !fi->name || strcmp(fi->name, "programs") ||
					    !fi->a || fi->a->kind != N_STRING)
						continue;
					uint32_t n = fi->a->sp.end - fi->a->sp.start;
					if (n >= 2 && n - 2 < cap)
						snprintf(buf, cap, "%.*s", (int)(n - 2), src_text(fi->a->sp) + 1);
				}
			}
		}
	}
}

/* Does the program load a device manifest (a hal.devices module)? */
static int has_device(const struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		if (!strncmp(p->mods[i]->name, "hal.devices.", 12))
			return 1;
	return 0;
}

static int engine_ok(const char *e)
{
	size_t n = strlen(e);
	return n && n < 16 && strspn(e, "abcdefghijklmnopqrstuvwxyz0123456789_") == n;
}

void program_engines_load(struct program *p)
{
	struct ct_program_cfg cfg[CT_MAX_PROGRAMS];
	char names[CT_MAX_PROGRAMS + 1][16], caps[16];
	uint32_t n = 0;
	caps_engine(p, caps, sizeof caps);
	/* Every part has the cpu engine; another is the device's CAPS.programs
	 * (docs/program.md §10.2, §17.1). */
	if (caps[0])
		snprintf(names[n++], sizeof names[0], "%s", caps);
	else if (has_device(p))
		snprintf(names[n++], sizeof names[0], "cpu");
	int k = ct_toml_programs(p, cfg, CT_MAX_PROGRAMS, 0);
	for (int i = 0; i < k; i++) {
		int seen = 0;
		for (uint32_t j = 0; j < n; j++)
			seen |= !strcmp(names[j], cfg[i].engine);
		if (cfg[i].engine[0] && strcmp(cfg[i].engine, "cpu") && strcmp(cfg[i].engine, caps) &&
		    has_device(p))
			continue;   /* an engine the part has not: refused at the program */
		if (cfg[i].engine[0] && !seen)
			snprintf(names[n++], sizeof names[0], "%s", cfg[i].engine);
	}
	for (uint32_t j = 0; j < n; j++) {
		char dotted[64];
		if (!engine_ok(names[j]))
			continue;
		snprintf(dotted, sizeof dotted, "hal.engines.%s", names[j]);
		program_add_module(p, dotted);
	}
}

static struct module *find_module(struct program *p, const char *name)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		if (!strcmp(p->mods[i]->name, name))
			return p->mods[i];
	return NULL;
}

/* CAPS.programs of the device as the interpreter evaluated it; the
 * device's name into dev ("" without one). */
static void device_engine(struct program *p, char *buf, size_t cap, char *dev, size_t dcap)
{
	buf[0] = 0;
	dev[0] = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strncmp(p->mods[i]->name, "hal.devices.", 12) != 0)
			continue;
		snprintf(dev, dcap, "%s", p->mods[i]->name + 12);
		struct decl *d = symtab_get(&p->mods[i]->items, intern_cstr(&p->names, "CAPS"));
		if (!d || !d->val || d->val->kind != CV_STRUCT || !d->node)
			continue;
		struct node *s = d->ty && d->ty->decl ? d->ty->decl->node : NULL;
		for (uint32_t f = 0; s && f < s->n && f < d->val->u.agg.n; f++) {
			const struct cval *v = &d->val->u.agg.e[f];
			if (strcmp(s->list[f]->name, "programs") || v->kind != CV_ARRAY)
				continue;
			size_t n = 0;
			for (uint32_t j = 0; j < v->u.agg.n && n + 1 < cap; j++)
				buf[n++] = (char)v->u.agg.e[j].u.i;
			buf[n] = 0;
		}
	}
}

/* The table entry of program d, made on first use. */
static struct prog_use *use_of(struct program *p, struct decl *d)
{
	struct prog_table *t = p->progs;
	for (uint32_t i = 0; t && i < t->n; i++)
		if (t->v[i].d == d)
			return &t->v[i];
	return NULL;
}

const struct prog_use *program_use(const struct program *p, const struct decl *d)
{
	return use_of((struct program *)p, (struct decl *)d);
}

/* Every P.load(...) of the program: the first of each program is its
 * load; a second is an error (a program has one state machine). fn: the
 * fn whose body x is in. */
static void load_walk(struct program *p, struct node *x, struct node *fn, int depth)
{
	if (!x || depth > 400)
		return;
	if (x->kind == N_FN)
		fn = x;
	if (x->kind == N_CALL && x->a && x->a->kind == N_MEMBER && x->a->name &&
	    !strcmp(x->a->name, "load") && x->a->a && x->a->a->ty) {
		struct type *t = x->a->a->ty;
		struct prog_use *u = t->kind == TY_OPAQUE && t->decl && t->decl->kind == DK_PROGRAM &&
			t->sub == PT_DECL ? use_of(p, t->decl) : NULL;
		if (u && u->load) {
			error_at(x->a->nsp, "program '%s' is loaded twice: it runs on one state machine "
				 "(declare a second program with the same body to run it twice)",
				 u->d->name);
			note_at(u->load->a->nsp, "'%s' is loaded here first", u->d->name);
		} else if (u) {
			u->load = x;
			u->load_fn = fn;
		}
	}
	load_walk(p, x->a, fn, depth + 1);
	load_walk(p, x->b, fn, depth + 1);
	load_walk(p, x->c, fn, depth + 1);
	load_walk(p, x->d, fn, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		load_walk(p, x->list[i], fn, depth + 1);
}

/* The calls of each fn that loads a program (a driver's, docs/drivers.md
 * §9): the first is kept for the note of the engine's errors; a second is
 * an error, since the program has one state machine and that fn loads it. */
static void caller_walk(struct program *p, struct module *m, struct node *x, int depth)
{
	if (!x || depth > 400)
		return;
	struct decl *d = x->kind == N_CALL && x->a ? x->a->decl : NULL;
	struct prog_table *t = p->progs;
	for (uint32_t i = 0; d && d->kind == DK_FN && d->node && i < t->n; i++) {
		struct prog_use *u = &t->v[i];
		if (!u->load_fn || u->load_fn != d->node)
			continue;
		if (!u->caller) {
			u->caller = x;
			u->caller_mod = m;
		} else {
			const char *mq = u->mod != m ? u->mod->name : "", *dot = u->mod != m ? "." : "";
			error_at(x->sp, "'%s%s%s' loads program '%s', which runs on one state machine, so a "
				 "program calls it once", mq, dot, d->name, u->d->name);
			note_at(u->caller->sp, "'%s%s%s' is called here first", mq, dot, d->name);
		}
	}
	caller_walk(p, m, x->a, depth + 1);
	caller_walk(p, m, x->b, depth + 1);
	caller_walk(p, m, x->c, depth + 1);
	caller_walk(p, m, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		caller_walk(p, m, x->list[i], depth + 1);
}

/* ---- the pass ------------------------------------------------------------- */

static struct type *fn_param(struct decl *fd, uint32_t n, uint32_t k)
{
	return fd && fd->ty && fd->ty->kind == TY_FN && fd->ty->n == n ? fd->ty->list[k] : NULL;
}

/* One program: its header and tokens to std.program.parse; the Body it
 * returns onto x->val, the Header onto the declaration's val; then, with
 * an engine, its lower() of the same three values onto the table. */
static void one_program(struct lib *L, struct module *m, struct node *x, struct prog_use *u)
{
	struct decl *pd = symtab_get(&m->items, x->name);
	struct decl *parse = lib_decl(L, "parse", DK_FN);
	struct type *ht = lib_type(L, "Header");
	if (!parse || !ht || !parse->ty || parse->ty->kind != TY_FN || parse->ty->n != 2)
		return;
	ct_begin(L->ev, x->sp, "the body of program", x->name, m);
	struct type *href = parse->ty->list[0], *tref = parse->ty->list[1];
	struct cval *h = header_val(L, x, ht);
	if (h && u && u->mode && has_field(h, "mode") &&
	    (set_int(L, h, "mode", (uint64_t)u->mode) || set_span(L, h, "mode_sp", u->mode_sp)))
		return;
	struct cval *toks = h && tref->kind == TY_REF ? tokens_val(L, x, tref->a) : NULL;
	if (!toks)
		return;
	struct cval *args[3] = {ct_ref(L->ev, h, href, x->sp), ct_ref(L->ev, toks, tref, x->sp)};
	struct cval *body = args[0] && args[1] ? ct_call(L->ev, x->aux, parse->node, args, 2) : NULL;
	if (!body || ct_failed(L->ev))
		return;
	x->val = ct_keep(L->ev, body, x->sp);
	if (pd)
		pd->val = ct_keep(L->ev, h, x->sp);
	/* a library's program that is never loaded needs no engine (§10.3), as
	 * a library's function never called needs no code: lowered only for
	 * the dump (the root module's programs are lowered loaded or not) */
	if (!u || !u->eng || !x->val || (!u->load && !L->dump && m != L->p->mods[0]))
		return;
	/* lower(h: &Header, b: &Body, toks: &[Token]) -> Image */
	struct decl *lower = symtab_get(&u->eng->items, intern_cstr(&L->p->names, "lower"));
	struct type *bref = fn_param(lower, 3, 1);
	if (!lower || lower->kind != DK_FN || !bref || bref->kind != TY_REF) {
		error_at(x->aux, "engine '%s' (%s) has no fn lower(h: &Header, b: &Body, toks: "
			 "&[Token]) -> Image (docs/stdlib.md)", u->engine, u->eng->name);
		return;
	}
	args[2] = args[1];
	args[1] = ct_ref(L->ev, x->val, bref, x->sp);
	struct cval *img = args[1] ? ct_call(L->ev, x->aux, lower->node, args, 3) : NULL;
	if (!img || ct_failed(L->ev))
		return;
	u->img = ct_keep(L->ev, img, x->sp);
	u->img_ty = lower->ty->a;
	/* contract(h, b, toks) -> Contract, when the engine has one: the cpu
	 * engine's cycle contract, counted again here (contract.c) */
	struct decl *cfn = symtab_get(&u->eng->items, intern_cstr(&L->p->names, "contract"));
	if (cfn && cfn->kind == DK_FN && fn_param(cfn, 3, 1)) {
		struct cval *cv = ct_call(L->ev, x->aux, cfn->node, args, 3);
		if (cv && !ct_failed(L->ev))
			contract_check(L->p, u, cv);
	}
}

/* The engine's assign() over its loaded programs, in table order: each
 * one's block, machine and first slot (docs/program.md §12.4). */
static void assign_engine(struct lib *L, struct module *eng)
{
	struct prog_table *t = L->p->progs;
	struct decl *fd = symtab_get(&eng->items, intern_cstr(&L->p->names, "assign"));
	struct type *ut = fn_param(fd, 1, 0);
	uint32_t n = 0, first = 0;
	for (uint32_t i = 0; i < t->n; i++)
		if (t->v[i].eng == eng && t->v[i].load && t->v[i].img) {
			if (!n)
				first = i;
			n++;
		}
	if (!n)
		return;
	span at = t->v[first].x->aux;
	if (!fd || fd->kind != DK_FN || !ut || ut->kind != TY_REF || ut->a->kind != TY_ARRAY) {
		error_at(at, "engine '%s' has no fn assign(uses: &[Use]) -> Places (docs/stdlib.md"
			 ")", eng->name);
		return;
	}
	ct_begin(L->ev, at, "the places of the programs of engine", eng->name, eng);
	struct type *et = ut->a->a;
	struct cval *arr = ct_agg(L->ev, CV_ARRAY, ut->a, 0, n, at);
	struct lib E = *L;
	E.at = at;
	for (uint32_t i = 0; arr && i < t->n; i++) {
		struct prog_use *u = &t->v[i];
		if (u->eng != eng || !u->load || !u->img)
			continue;
		struct cval *v = et && et->kind == TY_STRUCT ? new_struct(&E, et) : NULL;
		struct type *ft;
		if (!v || set_text(&E, v, "name", u->d->name, strlen(u->d->name)) ||
		    set_span(&E, v, "sp", u->x->aux) ||
		    set_int(&E, v, "block", u->pinned < 0 ? 0xFF : (uint64_t)u->pinned) ||
		    set(&E, field(&E, v, "img", &ft), u->img))
			return;
		arr->u.agg.e[arr->u.agg.n].kind = CV_UNIT;
		if (ct_store(L->ev, &arr->u.agg.e[arr->u.agg.n], v, at))
			return;
		arr->u.agg.n++;
	}
	struct cval *a[1] = {arr ? ct_ref(L->ev, arr, ut, at) : NULL};
	struct cval *pl = a[0] ? ct_call(L->ev, at, fd->node, a, 1) : NULL;
	if (!pl || ct_failed(L->ev) || pl->kind != CV_ARRAY)
		return;
	uint32_t k = 0;
	for (uint32_t i = 0; i < t->n && k < pl->u.agg.n; i++) {
		struct prog_use *u = &t->v[i];
		if (u->eng != eng || !u->load || !u->img)
			continue;
		struct cval *pv = &pl->u.agg.e[k++];
		struct type *ft;
		struct cval *b = field(&E, pv, "block", &ft), *mc = field(&E, pv, "machine", &ft),
			    *o = field(&E, pv, "offset", &ft);
		if (!b || !mc || !o)
			return;
		u->block = (int)b->u.i;
		u->machine = (int)mc->u.i;
		u->offset = (int)o->u.i;
	}
}

/* Every call of a handle's method (h.set_clock(f), h.irq_set(n), ...) on a
 * program its engine lowered and placed goes to the engine's optional
 * `#[comptime] check_call(h: &Header, img: &Image, call: &Call)`, which
 * refuses with error_at what it cannot do (docs/program.md §10.1: the cpu
 * engine's set_clock on a burst). */
static void call_walk(struct lib *L, struct node *x, int depth)
{
	if (!x || depth > 400)
		return;
	struct node *callee = x->kind == N_CALL ? x->a : NULL;
	struct type *t = callee && callee->kind == N_MEMBER && callee->name && callee->a
		? callee->a->ty : NULL;
	struct prog_use *u = t && t->kind == TY_OPAQUE && t->decl && t->decl->kind == DK_PROGRAM &&
		(t->sub == PT_LOADED || t->sub == PT_RUNNING) ? use_of(L->p, t->decl) : NULL;
	struct decl *fd = u && u->eng && u->img && u->block >= 0
		? symtab_get(&u->eng->items, intern_cstr(&L->p->names, "check_call")) : NULL;
	struct type *ct = fn_param(fd, 3, 2);
	struct decl *pd = u ? u->d : NULL;
	if (fd && fd->kind == DK_FN && ct && ct->kind == TY_REF && ct->a->kind == TY_STRUCT && pd &&
	    pd->val) {
		struct lib E = *L;
		E.at = callee->nsp;
		ct_begin(L->ev, callee->nsp, "the call of", callee->name, u->eng);
		struct cval *cv = new_struct(&E, ct->a);
		if (cv && !set_text(&E, cv, "method", callee->name, strlen(callee->name)) &&
		    !set_span(&E, cv, "sp", callee->nsp)) {
			struct cval *a[3] = {ct_ref(L->ev, pd->val, fd->ty->list[0], callee->nsp),
					     ct_ref(L->ev, u->img, fd->ty->list[1], callee->nsp),
					     ct_ref(L->ev, cv, ct, callee->nsp)};
			if (a[0] && a[1] && a[2])
				ct_call(L->ev, callee->nsp, fd->node, a, 3);
		}
	}
	call_walk(L, x->a, depth + 1);
	call_walk(L, x->b, depth + 1);
	call_walk(L, x->c, depth + 1);
	call_walk(L, x->d, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		call_walk(L, x->list[i], depth + 1);
}

/* `gyr check --programs`: the header, std.program.dump's text, and the
 * engine's dump(h, img, place, text). */
static void dump_program(struct lib *L, struct module *m, struct node *x, struct prog_use *u,
			 FILE *out, const char *prefix)
{
	struct decl *pd = symtab_get(&m->items, x->name);
	struct decl *dfn = lib_decl(L, "dump", DK_FN);
	struct type *ot = fn_param(dfn, 3, 2);
	if (!pd || !pd->val || !x->val || !ot || ot->kind != TY_REF || ot->a->kind != TY_ARRAY)
		return;
	ct_begin(L->ev, x->sp, "the dump of program", x->name, m);
	struct cval *text = ct_agg(L->ev, CV_ARRAY, ot->a, 0, ot->a->len, x->sp);
	struct cval *dargs[4] = {ct_ref(L->ev, pd->val, dfn->ty->list[0], x->sp),
				 ct_ref(L->ev, x->val, dfn->ty->list[1], x->sp),
				 text ? ct_ref(L->ev, text, ot, x->sp) : NULL};
	if (!dargs[0] || !dargs[1] || !dargs[2] || !ct_call(L->ev, x->aux, dfn->node, dargs, 3))
		return;
	/* the engine's lines: dump(h: &Header, img: &Image, at: &Place, out:
	 * &mut Text), or with the body after the header, dump(h, b, img, at,
	 * out), for an engine that lowers it again (the cpu engine's contract,
	 * docs/program.md §17.7) */
	struct decl *efn = u && u->eng && u->img
		? symtab_get(&u->eng->items, intern_cstr(&L->p->names, "dump")) : NULL;
	int wb = efn && efn->ty && efn->ty->kind == TY_FN && efn->ty->n == 5;
	struct type *pt = efn ? fn_param(efn, wb ? 5 : 4, wb ? 3 : 2) : NULL;
	if (efn && efn->kind == DK_FN && pt && pt->kind == TY_REF && pt->a->kind == TY_STRUCT) {
		struct lib E = *L;
		E.at = x->aux;
		struct cval *place = new_struct(&E, pt->a);
		if (!place || set_int(&E, place, "block", u->block < 0 ? 0xFF : (uint64_t)u->block) ||
		    set_int(&E, place, "machine", u->machine < 0 ? 0 : (uint64_t)u->machine) ||
		    set_int(&E, place, "offset", u->offset < 0 ? 0 : (uint64_t)u->offset))
			return;
		struct cval *eargs[5] = {dargs[0], ct_ref(L->ev, u->img, efn->ty->list[1], x->sp),
					 ct_ref(L->ev, place, pt, x->sp), dargs[2], NULL};
		if (wb) {
			eargs[4] = dargs[2];
			eargs[3] = eargs[2];
			eargs[2] = ct_ref(L->ev, u->img, efn->ty->list[2], x->sp);
			eargs[1] = ct_ref(L->ev, x->val, efn->ty->list[1], x->sp);
		}
		if (!eargs[1] || !eargs[2] || !ct_call(L->ev, x->aux, efn->node, eargs, wb ? 5 : 4))
			return;
	}
	dump_header(out, prefix, x, pd->val);
	for (uint32_t i = 0; i < text->u.agg.n; i++)
		fputc((int)(uint8_t)text->u.agg.e[i].u.i, out);
}

void program_bodies(struct ct_ev *ev, struct program *p, int dump, FILE *out)
{
	struct lib L = {p, ev, std_program(p), {0, 0, 0}, dump};
	struct ct_program_cfg cfg[CT_MAX_PROGRAMS];
	int ncfg = ct_toml_programs(p, cfg, CT_MAX_PROGRAMS, 1);
	char caps[16], dev[32];
	device_engine(p, caps, sizeof caps, dev, sizeof dev);
	struct prog_table *t = arena_alloc(&p->a, sizeof *t);
	memset(t, 0, sizeof *t);
	p->progs = t;
	/* The table: every program, in module and declaration order. */
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t j = 0; j < p->mods[i]->nfiles; j++) {
			struct node *root = p->mods[i]->files[j].root;
			for (uint32_t k = 0; k < root->n; k++)
				if (root->list[k]->kind == N_PROGRAM)
					t->cap++;
		}
	t->v = arena_alloc(&p->a, (t->cap ? t->cap : 1) * sizeof *t->v);
	for (uint32_t i = 0; i < p->nmods; i++) {
		struct module *m = p->mods[i];
		for (uint32_t j = 0; j < m->nfiles; j++) {
			struct node *root = m->files[j].root;
			for (uint32_t k = 0; k < root->n; k++) {
				struct node *x = root->list[k];
				struct decl *d = x->kind == N_PROGRAM ? symtab_get(&m->items, x->name) : NULL;
				if (!d)
					continue;
				struct prog_use *u = &t->v[t->n++];
				memset(u, 0, sizeof *u);
				u->x = x;
				u->d = d;
				u->mod = m;
				u->pinned = -1;
				u->block = u->machine = u->offset = -1;
				snprintf(u->engine, sizeof u->engine, "%s", caps[0] || !dev[0] ? caps : "cpu");
				for (int c = 0; c < ncfg; c++)
					if (!strcmp(cfg[c].name, x->name)) {
						if (cfg[c].engine[0]) {
							snprintf(u->engine, sizeof u->engine, "%s", cfg[c].engine);
							u->asked = cfg[c].engine_sp;
						}
						u->pinned = cfg[c].block;
						u->mode = cfg[c].mode;
						u->mode_sp = cfg[c].mode_sp;
					}
			}
		}
	}
	for (int c = 0; c < ncfg; c++) {
		int found = 0;
		for (uint32_t i = 0; i < t->n; i++)
			found |= !strcmp(t->v[i].d->name, cfg[c].name);
		if (!found)
			error_at(cfg[c].sp, "[program.%s]: the program has no program block of that name",
				 cfg[c].name);
	}
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t j = 0; j < p->mods[i]->nfiles; j++)
			load_walk(p, p->mods[i]->files[j].root, NULL, 0);
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t j = 0; j < p->mods[i]->nfiles; j++)
			caller_walk(p, p->mods[i], p->mods[i]->files[j].root, 0);
	/* a library's load in a fn that nothing calls loads nothing (a driver
	 * the program does not use, docs/drivers.md §9) */
	for (uint32_t i = 0; i < t->n; i++)
		if (t->v[i].load && t->v[i].load_fn && !t->v[i].caller && t->v[i].mod != p->mods[0])
			t->v[i].load = NULL;
	/* Each program's engine module: hal.engines.NAME (docs/program.md §10.2). */
	for (uint32_t i = 0; i < t->n; i++) {
		struct prog_use *u = &t->v[i];
		char dotted[64];
		snprintf(dotted, sizeof dotted, "hal.engines.%s", u->engine);
		u->eng = u->engine[0] && engine_ok(u->engine) ? find_module(p, dotted) : NULL;
		if (u->asked.end && dev[0] && strcmp(u->engine, "cpu") && strcmp(u->engine, caps)) {
			if (caps[0])
				error_at(u->asked, "program '%s' asks for engine '%s'; the %s has '%s' (its "
					 "CAPS.programs) and 'cpu', which every part has (docs/stdlib.md)",
					 u->d->name, u->engine, dev, caps);
			else
				error_at(u->asked, "program '%s' asks for engine '%s', which needs the capability "
					 "programs = \"%s\": the %s's CAPS has no 'programs'; 'cpu', which every "
					 "part has, runs it (docs/stdlib.md)", u->d->name, u->engine,
					 u->engine, dev);
			u->eng = NULL;
			u->load = NULL;
		} else if (!u->eng && u->asked.end)
			error_at(u->asked, "program '%s' asks for engine '%s', which the standard library "
				 "does not have (std/hal/engines/%s)", u->d->name, u->engine, u->engine);
		else if (!u->eng && u->engine[0] && u->load)
			error_at(u->load->a->nsp, "program '%s' needs engine '%s', which the standard "
				 "library loaded here does not have (std/hal/engines/%s)", u->d->name,
				 u->engine, u->engine);
		else if (u->mode && strcmp(u->engine, "cpu"))
			error_at(u->mode_sp, "[program.%s] mode is the cpu engine's; program '%s' runs on "
				 "engine '%s' (docs/stdlib.md)", u->d->name, u->d->name, u->engine);
		else if (!u->eng && u->load && dev[0])   /* no device: no capabilities to ask */
			error_at(u->load->a->nsp, "program '%s' needs an engine to run, and the %s has "
				 "none: its CAPS has no 'programs' (docs/stdlib.md)", u->d->name,
				 dev);
	}
	for (uint32_t i = 0; i < t->n; i++) {
		struct prog_use *u = &t->v[i];
		L.at = u->x->aux;
		if (!L.m) {
			error_at(u->x->aux, "program bodies are parsed by std.program, which no "
				 "standard library loaded here has (use --std DIR or GYR_STD)");
			return;
		}
		int before = diag_error_count();
		one_program(&L, u->mod, u->x, u);
		if (diag_error_count() != before) {
			u->x->val = NULL;
			u->img = NULL;
			/* a library's program refused for this part: where the program
			 * asked for it (docs/drivers.md §9) */
			if (u->caller && u->caller_mod != u->mod)
				note_at(u->caller->sp, "program '%s' is loaded by '%s.%s', called here",
					u->d->name, u->mod->name, u->load_fn->name);
		}
	}
	/* The places, engine by engine, over the programs the image loads. */
	if (diag_error_count() == 0)
		for (uint32_t i = 0; i < t->n; i++) {
			int seen = 0;
			for (uint32_t j = 0; j < i; j++)
				seen |= t->v[j].eng == t->v[i].eng;
			if (t->v[i].eng && !seen)
				assign_engine(&L, t->v[i].eng);
		}
	/* Only placed images can have handle calls for an engine to check. */
	int placed = 0;
	for (uint32_t i = 0; i < t->n; i++)
		placed |= t->v[i].block >= 0;
	if (placed && diag_error_count() == 0)
		for (uint32_t i = 0; i < p->nmods; i++)
			for (uint32_t j = 0; j < p->mods[i]->nfiles; j++)
				call_walk(&L, p->mods[i]->files[j].root, 0);
	if (!dump || diag_error_count())
		return;
	for (uint32_t i = 0; i < t->n; i++) {
		struct prog_use *u = &t->v[i];
		uint32_t mi = 0;
		while (mi < p->nmods && p->mods[mi] != u->mod)
			mi++;
		char prefix[256];
		snprintf(prefix, sizeof prefix, "%s%s", mi ? u->mod->name : "", mi ? "." : "");
		L.at = u->x->aux;
		dump_program(&L, u->mod, u->x, u, out, prefix);
	}
}

/* gyr size's lines of the programs the image loads (docs/program.md
 * §12.6): each one's engine, block, machine and slots. */
void program_print_size(const struct program *p, FILE *out)
{
	const struct prog_table *t = p->progs;
	int any = 0;
	for (uint32_t i = 0; t && i < t->n; i++) {
		const struct prog_use *u = &t->v[i];
		if (u->block < 0 || !u->img)
			continue;
		uint32_t len = 0;
		struct type *ft;
		struct lib L = {0};
		struct cval *n = field(&L, (struct cval *)u->img, "len", &ft);
		if (n)
			len = (uint32_t)n->u.i;
		/* an Image with a field `code` is a routine of halfwords (the cpu
		 * engine's, docs/program.md §17.8): its bytes and its slot */
		const struct node *s = u->img->ty && u->img->ty->decl ? u->img->ty->decl->node : NULL;
		int routine = 0;
		for (uint32_t f = 0; s && f < s->n; f++)
			routine |= !strcmp(s->list[f]->name, "code");
		if (routine) {
			fprintf(out, "  bytes  program\n%7u  %s%s%s: %s slot %d\n", 2 * len,
				strcmp(u->mod->name, "main") ? u->mod->name : "",
				strcmp(u->mod->name, "main") ? "." : "", u->d->name, u->engine, u->machine);
			continue;
		}
		if (!any)
			fprintf(out, "  slots  program\n");
		any = 1;
		fprintf(out, "%7u  %s%s%s: %s block %d, machine %d, slots %d..%d\n", len,
			strcmp(u->mod->name, "main") ? u->mod->name : "",
			strcmp(u->mod->name, "main") ? "." : "", u->d->name, u->engine, u->block,
			u->machine, u->offset, u->offset + (int)len - 1);
	}
}
