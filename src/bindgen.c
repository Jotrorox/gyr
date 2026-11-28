/* mote bindgen (docs/bindgen.md): from the bundled C parser's table
 * (docs/cparse.md) to a Mote module of extern "C" declarations, c-layout
 * structs, enums with their values, type aliases and constants. */

#define _XOPEN_SOURCE 700  /* realpath */

#include "bindgen.h"
#include "ast.h"
#include "diag.h"
#include "driver.h"
#include "lex.h"
#include "resolve.h"
#include "sha256.h"

#include <dirent.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ---- text ----------------------------------------------------------------------- */

/* A string that doubles in its arena. */
struct sbuf {
	arena *a;
	char *s;
	size_t n, cap;
};

static void sb_vprintf(struct sbuf *b, const char *fmt, va_list ap) DIAG_PRINTF(2, 0);
static void sb_vprintf(struct sbuf *b, const char *fmt, va_list ap)
{
	va_list aq;
	va_copy(aq, ap);
	int k = vsnprintf(NULL, 0, fmt, aq);
	va_end(aq);
	if (k < 0)
		return;
	if (b->n + (size_t)k + 1 > b->cap) {
		size_t cap = b->cap ? b->cap * 2 : 4096;
		while (cap < b->n + (size_t)k + 1)
			cap *= 2;
		char *s = arena_alloc(b->a, cap);
		if (b->n)
			memcpy(s, b->s, b->n);
		b->s = s;
		b->cap = cap;
	}
	vsnprintf(b->s + b->n, (size_t)k + 1, fmt, ap);
	b->n += (size_t)k;
}

static void sb_printf(struct sbuf *b, const char *fmt, ...) DIAG_PRINTF(2, 3);
static void sb_printf(struct sbuf *b, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	sb_vprintf(b, fmt, ap);
	va_end(ap);
}

/* A Mote type being written: at most BINDGEN_MAX_TYPE bytes. */
struct tbuf {
	char s[BINDGEN_MAX_TYPE];
	size_t n;
	int over;
};

static void tb_put(struct tbuf *b, const char *s)
{
	size_t k = strlen(s);
	if (b->n + k + 1 > sizeof b->s) {
		b->over = 1;
		return;
	}
	memcpy(b->s + b->n, s, k + 1);
	b->n += k;
}

/* ---- names ------------------------------------------------------------------------ */

/* Mote's keywords and reserved words (src/lex.h). */
static const char *const keywords[] = {
#define X(name, spelling) spelling,
	TOK_KEYWORDS(X)
#undef X
#define X(spelling) spelling,
	TOK_RESERVED_WORDS(X)
#undef X
};

/* The names Mote's prelude gives (builtin_names in src/module.c): a C
 * name that is one of them would be shadowed or would shadow. */
static const char *const prelude[] = {
	"u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64", "usize", "isize",
	"u16le", "u16be", "u32le", "u32be", "u64le", "u64be",
	"i16le", "i16be", "i32le", "i32be", "i64le", "i64be",
	"varint", "f32", "f64", "bool", "never", "type", "Str", "Int", "q", "simd", "mask",
	"Option", "Some", "None", "Result", "Ok", "Err", "Atomic", "Critical", "Pool",
	"core", "io", "Duration", "Frequency", "Voltage", "Cycles", "Handle",
	"Program", "Loaded", "Running", "Shader", "assert", "_",
};

static int in_list(const char *name, const char *const *list, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (!strcmp(name, list[i]))
			return 1;
	return 0;
}

static int is_keyword(const char *name)
{
	return in_list(name, keywords, sizeof keywords / sizeof *keywords);
}

static int is_prelude(const char *name)
{
	return in_list(name, prelude, sizeof prelude / sizeof *prelude);
}

/* ---- the generator's state --------------------------------------------------------- */

enum { WANT_NO, WANT_OWN, WANT_DEP };
enum { ST_UNKNOWN, ST_BUSY, ST_OK, ST_BAD };

/* The place a type is written in, which decides what it may be. */
enum ctx {
	X_PARAM,       /* a parameter of an extern function */
	X_CBPARAM,     /* a parameter of a function pointer: no function pointer */
	X_RESULT,      /* a result: void is () */
	X_FIELD,       /* a field of a c struct: arrays; a function pointer is its address */
	X_ALIAS,       /* the type a typedef names */
	X_POINTEE,     /* behind a pointer: void is u8, any record by its name */
	X_CONST,       /* a constant's type: integers only */
};

/* A record no CD_STRUCT defines (a struct only declared), written as an
 * opaque struct when a pointer names it. */
struct opaque {
	const struct crecord *rec;
	const char *name;
	span sp;
	int emitted;
};

struct bg {
	const struct cparse *t;
	arena *a;
	const struct bindgen_opts *o;
	uint32_t n;                        /* t->ndecls */
	uint8_t *want;                     /* per decl: WANT_* */
	uint8_t *state;                    /* per decl: whether it can be written (ST_*) */
	const char **why;                  /* per decl: why not, when ST_BAD */
	const char **mname;                /* per decl: its Mote name */
	const char **alias;                /* per typedef written as an alias: the Mote type */
	uint8_t *named_by;                 /* per typedef decl: it names an anonymous record (1) or
					    * enum (2), which take its name */
	uint32_t *queue;
	uint32_t nqueue;
	/* records and enums by pointer, to their CD_STRUCT/CD_ENUM decl */
	const void **hkey;
	uint32_t *hval;
	uint32_t hcap;
	struct opaque *opq;
	uint32_t nopq, capopq;
	uint8_t *own_file;                 /* per diag file: one of the headers named */
	uint32_t nown_file;
	const char **dirs;                 /* the search path, to shorten file names */
	int ndirs;
	char why_buf[600];
	struct sbuf out, rep;
	struct bindgen_out *res;
};

static const char *save(struct bg *g, const char *s)
{
	return arena_strndup(g->a, s, strlen(s));
}

static int fail(struct bg *g, const char *fmt, ...) DIAG_PRINTF(2, 3);
static int fail(struct bg *g, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(g->why_buf, sizeof g->why_buf, fmt, ap);
	va_end(ap);
	return -1;
}

static uint32_t hslot(const struct bg *g, const void *key)
{
	uintptr_t k = (uintptr_t)key;
	return (uint32_t)((k >> 4) * 2654435761u) & (g->hcap - 1);
}

static void hput(struct bg *g, const void *key, uint32_t val)
{
	uint32_t i = hslot(g, key);
	while (g->hkey[i] && g->hkey[i] != key)
		i = (i + 1) & (g->hcap - 1);
	if (!g->hkey[i]) {
		g->hkey[i] = key;
		g->hval[i] = val;
	}
}

/* The decl that defines a record or an enum, or UINT32_MAX. */
static uint32_t hget(const struct bg *g, const void *key)
{
	uint32_t i = hslot(g, key);
	while (g->hkey[i]) {
		if (g->hkey[i] == key)
			return g->hval[i];
		i = (i + 1) & (g->hcap - 1);
	}
	return UINT32_MAX;
}

/* A file's name as the output shows it: without the search directory it
 * was found in (the longest that fits), so "hardware/gpio.h". */
static const char *shown_file(const struct bg *g, uint32_t file)
{
	const char *name = diag_file(file)->name;
	size_t best = 0;
	for (int i = 0; i < g->ndirs; i++) {
		size_t k = strlen(g->dirs[i]);
		while (k > 1 && g->dirs[i][k - 1] == '/')
			k--;
		if (k > best && !strncmp(name, g->dirs[i], k) && name[k] == '/')
			best = k + 1;
	}
	name += best;
	while (name[0] == '.' && name[1] == '/')
		name += 2;
	return name;
}

static void where(const struct bg *g, span sp, char *buf, size_t cap)
{
	uint32_t line, col;
	diag_line_col(sp.file, sp.start, &line, &col);
	snprintf(buf, cap, "%s:%u", shown_file(g, sp.file), line);
}

static int is_own(const struct bg *g, span sp)
{
	return sp.file < g->nown_file && g->own_file[sp.file];
}

/* ---- C types as Mote types ----------------------------------------------------------- */

static const char *int_name(unsigned size, int sign)
{
	switch (size) {
	case 1: return sign ? "i8" : "u8";
	case 2: return sign ? "i16" : "u16";
	case 4: return sign ? "i32" : "u32";
	default: return sign ? "i64" : "u64";
	}
}

static int kind_signed(const struct cabi *abi, int k)
{
	switch (k) {
	case CT_CHAR: return abi->char_signed;
	case CT_SCHAR: case CT_SHORT: case CT_INT: case CT_LONG: case CT_LLONG: return 1;
	default: return 0;
	}
}

static int kind_integer(int k)
{
	return k >= CT_CHAR && k <= CT_ULLONG;
}

static void want_decl(struct bg *g, uint32_t i)
{
	if (i == UINT32_MAX || g->want[i])
		return;
	g->want[i] = WANT_DEP;
	g->queue[g->nqueue++] = i;
}

/* The Mote name of a record, wanting its decl; an opaque struct when no
 * decl defines it. NULL when it is anonymous and no typedef names it. */
static const char *rec_name(struct bg *g, const struct crecord *rec, uint32_t *decl)
{
	uint32_t i = hget(g, rec);
	*decl = i;
	if (i != UINT32_MAX) {
		want_decl(g, i);
		return g->mname[i];
	}
	if (!rec->name)
		return NULL;
	for (uint32_t k = 0; k < g->nopq; k++)
		if (g->opq[k].rec == rec || !strcmp(g->opq[k].name, rec->name))
			return g->opq[k].name;
	if (g->nopq == g->capopq) {
		g->capopq = g->capopq ? g->capopq * 2 : 16;
		struct opaque *n = arena_alloc(g->a, g->capopq * sizeof *n);
		if (g->nopq)
			memcpy(n, g->opq, g->nopq * sizeof *n);
		g->opq = n;
	}
	g->opq[g->nopq++] = (struct opaque){rec, rec->name, rec->sp, 0};
	return rec->name;
}

static int mtype(struct bg *g, struct tbuf *b, const struct ctype *ty, int ctx, int depth);
static int rec_ok(struct bg *g, uint32_t i);
static int typedef_alias(struct bg *g, uint32_t i);

static const char *ctx_text(int ctx)
{
	switch (ctx) {
	case X_PARAM: case X_CBPARAM: return "as a parameter";
	case X_RESULT: return "as a result";
	case X_FIELD: return "as a field";
	case X_CONST: return "as a constant";
	default: return "here";
	}
}

/* A pointer to a function, as fn(…) -> R (a parameter of an extern
 * function, or a typedef's type). */
static int fnptr(struct bg *g, struct tbuf *b, const struct ctype *fn, int depth)
{
	if (fn->variadic)
		return fail(g, "a function pointer to a variadic function, which Mote cannot be");
	if (fn->noproto)
		return fail(g, "a function pointer declared without a prototype");
	tb_put(b, "fn(");
	for (uint32_t k = 0; k < fn->nparams; k++) {
		if (k)
			tb_put(b, ", ");
		if (mtype(g, b, fn->params[k].type, X_CBPARAM, depth + 1) != 0)
			return -1;
	}
	tb_put(b, ")");
	const struct ctype *r = ctype_resolve(fn->base);
	if (r->kind != CT_VOID) {
		tb_put(b, " -> ");
		if (mtype(g, b, fn->base, X_RESULT, depth + 1) != 0)
			return -1;
	}
	return 0;
}

/* Writes the Mote type of ty for the place ctx into b, wanting what it
 * names: 0, or -1 with the reason in g->why_buf. */
static int mtype(struct bg *g, struct tbuf *b, const struct ctype *ty, int ctx, int depth)
{
	const struct cabi *abi = g->t->abi;
	char text[400];
	if (depth > CPARSE_MAX_DEPTH)
		return fail(g, "a type nested deeper than CPARSE_MAX_DEPTH = %d", CPARSE_MAX_DEPTH);
	switch (ty->kind) {
	case CT_VOID:
		if (ctx == X_RESULT)
			return 0;
		if (ctx == X_POINTEE) {
			tb_put(b, "u8");
			return 0;
		}
		return fail(g, "void %s", ctx_text(ctx));
	case CT_BOOL:
		tb_put(b, "bool");
		return 0;
	case CT_FLOAT: case CT_DOUBLE: case CT_LDOUBLE:
		/* f64 crosses on a host's 64-bit C ABIs (docs/cabi.md §2) */
		if (abi->size[ty->kind] != 4 && (abi->size[ty->kind] != 8 || abi->ptr_size != 8))
			return fail(g, "%s is %u bytes on the %s ABI, and %s", ctype_kind_name(ty->kind),
				    abi->size[ty->kind], abi->name, abi->ptr_size == 8
				    ? "only f32 and f64 cross the C boundary" : "f64 does not cross the C boundary");
		if (ctx == X_CONST)
			return fail(g, "a floating constant of type %s", ctype_kind_name(ty->kind));
		tb_put(b, abi->size[ty->kind] == 4 ? "f32" : "f64");
		return 0;
	case CT_VALIST:
		return fail(g, "a va_list: Mote declares no variadic C function");
	case CT_PTR: {
		const struct ctype *pt = ty->base, *r = ctype_resolve(pt);
		if (ctx == X_CONST)
			return fail(g, "a pointer constant");
		if (r->kind == CT_FUNC) {
			if (ctx == X_FIELD) {
				tb_put(b, "*u8");
				return 0;
			}
			if (ctx == X_PARAM || ctx == X_ALIAS)
				return fnptr(g, b, r, depth);
			return fail(g, "a function pointer %s: one crosses only as a parameter of an extern "
				    "function, made from a #[c_callback] fn", ctx_text(ctx));
		}
		if (r->kind == CT_ARRAY)
			return fail(g, "a pointer to an array");
		tb_put(b, ((pt->quals | r->quals) & CQ_CONST) ? "*" : "*mut ");
		return mtype(g, b, pt, X_POINTEE, depth + 1);
	}
	case CT_ARRAY: {
		if (ctx != X_FIELD)
			return fail(g, "an array %s", ctx_text(ctx));
		if (ty->incomplete)
			return fail(g, "a flexible array member: layout c allows fixed-size fields only");
		tb_put(b, "[");
		if (mtype(g, b, ty->base, X_FIELD, depth + 1) != 0)
			return -1;
		snprintf(text, sizeof text, "; %" PRIu64 "]", ty->count);
		tb_put(b, text);
		return 0;
	}
	case CT_FUNC:
		return fail(g, "a function type %s", ctx_text(ctx));
	case CT_STRUCT: case CT_UNION: {
		uint32_t d;
		const char *name = rec_name(g, ty->rec, &d);
		if (!name)
			return fail(g, "an anonymous %s %s", ty->kind == CT_UNION ? "union" : "struct", ctx_text(ctx));
		if (ctx == X_CONST)
			return fail(g, "a struct constant");
		if (ctx != X_POINTEE && ctx != X_ALIAS) {
			if (d == UINT32_MAX)
				return fail(g, "%s %s is only declared, so it has no layout to pass %s",
					    ty->kind == CT_UNION ? "union" : "struct", name, ctx_text(ctx));
			if (!rec_ok(g, d))
				return fail(g, "%s %s cannot be written as a c struct (%s), so it is opaque",
					    ty->kind == CT_UNION ? "union" : "struct", name, g->why[d]);
		}
		tb_put(b, name);
		return 0;
	}
	case CT_ENUM: {
		/* An enum crosses as the integer the ABI lays it out as
		 * (docs/bindgen.md §3.3); its values are the Mote enum's. */
		want_decl(g, hget(g, ty->en));
		tb_put(b, int_name(abi->size[ty->en->underlying], kind_signed(abi, ty->en->underlying)));
		return 0;
	}
	case CT_TYPEDEF: {
		const struct cdecl *td = cparse_find(g->t, ty->name, CD_TYPEDEF);
		uint32_t i = td ? (uint32_t)(td - g->t->decls) : UINT32_MAX;
		struct tbuf inner;
		inner.n = 0;
		inner.over = 0;
		inner.s[0] = 0;
		/* size_t and uintptr_t of the bundled headers are usize */
		if (td && td->builtin && (!strcmp(ty->name, "size_t") || !strcmp(ty->name, "uintptr_t")) &&
		    ctx != X_CONST) {
			tb_put(b, "usize");
			return 0;
		}
		if (mtype(g, &inner, ty->base, ctx, depth + 1) != 0)
			return -1;
		/* the alias where its use is written as the alias's type (a
		 * function pointer typedef in a field is the field's *u8) */
		if (i == UINT32_MAX || td->builtin || !typedef_alias(g, i) ||
		    (g->named_by[i] != 1 && strcmp(g->alias[i], inner.s))) {
			tb_put(b, inner.s);
			return 0;
		}
		want_decl(g, i);
		tb_put(b, g->mname[i]);
		return 0;
	}
	default:
		if (kind_integer(ty->kind)) {
			tb_put(b, int_name(abi->size[ty->kind], kind_signed(abi, ty->kind)));
			return 0;
		}
		return fail(g, "a type Mote has no name for");
	}
}

/* Whether a typedef is written as `pub type NAME = T` (its uses then
 * name it, where they are written as T); else its uses are the type it
 * names. */
static int typedef_alias(struct bg *g, uint32_t i)
{
	if (g->state[i] != ST_UNKNOWN)
		return g->state[i] == ST_OK;
	const struct cdecl *d = &g->t->decls[i];
	struct tbuf b;
	b.n = 0;
	b.over = 0;
	b.s[0] = 0;
	int ok = 0;
	g->state[i] = ST_BUSY;
	if (g->named_by[i] == 1)
		ok = 1;   /* the record is written under this name */
	else if (g->named_by[i] == 2)
		fail(g, "it names an anonymous enum, which is the Mote enum %s", d->name);
	else if (is_keyword(d->name))
		fail(g, "'%s' is a Mote keyword", d->name);
	else if (mtype(g, &b, d->type->base, X_ALIAS, 0) != 0)
		;
	else if (b.over)
		fail(g, "its Mote type is longer than BINDGEN_MAX_TYPE = %d bytes", BINDGEN_MAX_TYPE);
	else if (!strcmp(b.s, d->name))
		g->named_by[i] = 3, fail(g, "it is Mote's own %s", d->name);
	else if (is_prelude(d->name))
		fail(g, "'%s' is a name of Mote's prelude", d->name);
	else
		ok = 1;
	g->state[i] = ok ? ST_OK : ST_BAD;
	if (ok)
		g->alias[i] = save(g, g->named_by[i] == 1 ? d->name : b.s);
	else
		g->why[i] = save(g, g->why_buf);
	return ok;
}

static uint64_t align_up(uint64_t x, uint64_t a)
{
	return a ? (x + a - 1) / a * a : x;
}

/* Whether a record can be written as a c struct: complete, no union, no
 * bit-field, no anonymous member, every field a Mote type, and laid out
 * as C lays out its fields without packing (which is all layout c is). */
static int rec_ok(struct bg *g, uint32_t i)
{
	if (g->state[i] != ST_UNKNOWN)
		return g->state[i] != ST_BAD;   /* busy: a pointer back to itself */
	const struct crecord *rec = g->t->decls[i].type->rec;
	g->state[i] = ST_BUSY;
	int ok = 0;
	uint64_t end = 0;
	uint32_t maxal = 1;
	if (rec->is_union) {
		fail(g, "a union: Mote has none");
		goto done;
	}
	if (!rec->laid_out) {
		fail(g, "it has no layout");
		goto done;
	}
	for (uint32_t k = 0; k < rec->nfields; k++) {
		const struct cfield *f = &rec->fields[k];
		uint64_t size;
		uint32_t al;
		struct tbuf b;
		b.n = 0;
		b.over = 0;
		if (f->bit_width >= 0) {
			fail(g, "bit-field %s: Mote has no bit-fields", f->name ? f->name : "(unnamed)");
			goto done;
		}
		if (!f->name) {
			fail(g, "an anonymous member");
			goto done;
		}
		if (mtype(g, &b, f->type, X_FIELD, 0) != 0) {
			char inner[600];
			snprintf(inner, sizeof inner, "%s", g->why_buf);
			fail(g, "field %s: %s", f->name, inner);
			goto done;
		}
		if (ctype_layout(g->t, f->type, &size, &al) != 0) {
			fail(g, "field %s has no layout", f->name);
			goto done;
		}
		uint64_t off = align_up(end, al);
		if (off != f->offset) {
			fail(g, "field %s is at offset %" PRIu64 ", not at its natural %" PRIu64
			     " (packed, #pragma pack or aligned): layout c is the natural layout only",
			     f->name, f->offset, off);
			goto done;
		}
		end = off + size;
		if (al > maxal)
			maxal = al;
	}
	if (align_up(end, maxal) != rec->size || maxal != rec->align) {
		fail(g, "its size %" PRIu64 " and alignment %u are not the natural %" PRIu64 " and %u (aligned or "
		     "packed): layout c is the natural layout only", rec->size, rec->align, align_up(end, maxal), maxal);
		goto done;
	}
	ok = 1;
done:
	g->state[i] = ok ? ST_OK : ST_BAD;
	if (!ok)
		g->why[i] = save(g, g->why_buf);
	return ok;
}

/* ---- planning --------------------------------------------------------------------------- */

/* Names each record, enum and typedef, and which typedefs only name an
 * anonymous record or enum. */
static void plan_names(struct bg *g)
{
	const struct cparse *t = g->t;
	for (uint32_t i = 0; i < t->ndecls; i++) {
		const struct cdecl *d = &t->decls[i];
		if (d->kind == CD_STRUCT) {
			hput(g, d->type->rec, i);
			g->mname[i] = d->type->rec->name;
		} else if (d->kind == CD_ENUM) {
			hput(g, d->type->en, i);
			g->mname[i] = d->type->en->name;
		} else {
			g->mname[i] = d->name;
		}
	}
	for (uint32_t i = 0; i < t->ndecls; i++) {
		const struct cdecl *d = &t->decls[i];
		if (d->kind != CD_TYPEDEF || d->builtin)
			continue;
		const struct ctype *base = d->type->base;
		if (base->quals)
			continue;
		uint32_t k = UINT32_MAX;
		if ((base->kind == CT_STRUCT || base->kind == CT_UNION))
			k = hget(g, base->rec);
		else if (base->kind == CT_ENUM)
			k = hget(g, base->en);
		if (k == UINT32_MAX)
			continue;
		if (!g->mname[k]) {
			g->mname[k] = d->name;   /* typedef struct { … } name_t; */
			g->named_by[i] = base->kind == CT_ENUM ? 2 : 1;
		} else if (!strcmp(g->mname[k], d->name)) {
			g->named_by[i] = base->kind == CT_ENUM ? 2 : 1;   /* typedef struct x x; */
		}
	}
}

/* Wants what a declaration names, through mtype's side effects. */
static void plan_refs(struct bg *g, uint32_t i)
{
	const struct cdecl *d = &g->t->decls[i];
	struct tbuf b;
	b.n = 0;
	b.over = 0;
	switch (d->kind) {
	case CD_TYPEDEF:
		typedef_alias(g, i);
		(void)mtype(g, &b, d->type->base, X_ALIAS, 0);
		break;
	case CD_STRUCT:
		if (!d->type->rec->is_union)
			rec_ok(g, i);
		break;
	case CD_FUNC:
		for (uint32_t k = 0; k < d->type->nparams; k++) {
			b.n = 0;
			(void)mtype(g, &b, d->type->params[k].type, X_PARAM, 0);
		}
		b.n = 0;
		(void)mtype(g, &b, d->type->base, X_RESULT, 0);
		break;
	default:
		break;
	}
}

/* ---- the module ------------------------------------------------------------------------- */

/* A field or parameter name: the C name, with `_` added when it is a
 * Mote keyword or a prelude name. */
static void local_name(const char *name, char *buf, size_t cap)
{
	snprintf(buf, cap, "%s%s", name, is_keyword(name) || is_prelude(name) ? "_" : "");
}

/* Names used at the module's level, to find two C names that are one in
 * Mote (a struct tag and a function of the same name). */
struct names {
	const char **s;
	uint32_t cap;
};

static int name_taken(struct names *ns, arena *a, const char *name, int add)
{
	uint32_t h = 2166136261u;
	for (const char *p = name; *p; p++)
		h = (h ^ (uint8_t)*p) * 16777619u;
	uint32_t i = h & (ns->cap - 1);
	while (ns->s[i]) {
		if (!strcmp(ns->s[i], name))
			return 1;
		i = (i + 1) & (ns->cap - 1);
	}
	if (add)
		ns->s[i] = name;
	(void)a;
	return 0;
}

/* The reason a module-level name cannot be used, or NULL. */
static const char *bad_name(struct bg *g, struct names *ns, const char *name, int add)
{
	if (is_keyword(name)) {
		snprintf(g->why_buf, sizeof g->why_buf, "'%s' is a Mote keyword", name);
		return g->why_buf;
	}
	if (is_prelude(name)) {
		snprintf(g->why_buf, sizeof g->why_buf, "'%s' is a name of Mote's prelude", name);
		return g->why_buf;
	}
	if (name_taken(ns, g->a, name, add)) {
		snprintf(g->why_buf, sizeof g->why_buf, "the name '%s' is already another declaration's in "
			 "Mote, which has one namespace where C has two", name);
		return g->why_buf;
	}
	return NULL;
}

static void unsupported(struct bg *g, struct sbuf *sec, const char *indent, span sp, const char *what,
			const char *why)
{
	char at[600];
	where(g, sp, at, sizeof at);
	sb_printf(sec, "%s// unsupported: %s (%s): %s\n", indent, what, at, why);
	sb_printf(&g->rep, "%s: %s: %s\n", at, what, why);
	g->res->nunsupported++;
}

static void emit_struct(struct bg *g, struct sbuf *sec, uint32_t i, struct names *ns)
{
	const struct cdecl *d = &g->t->decls[i];
	const struct crecord *rec = d->type->rec;
	const char *name = g->mname[i];
	const char *kind = rec->is_union ? "union" : "struct";
	char what[300];
	snprintf(what, sizeof what, "%s %s", kind, name ? name : "(anonymous)");
	if (!name) {
		unsupported(g, sec, "", d->sp, what, "anonymous, and no typedef names it");
		return;
	}
	const char *bad = bad_name(g, ns, name, 1);
	if (bad) {
		unsupported(g, sec, "", d->sp, what, bad);
		return;
	}
	if (!rec_ok(g, i)) {
		/* opaque: a pointer to it is still a type. A record whose { }
		 * the parser laid out keeps C's size and alignment as one array
		 * of the integer of its alignment (§3.2), so that a Mote value of
		 * it is as big as what C writes through the pointer (SDL3's
		 * union SDL_Event, 128 bytes) */
		unsupported(g, sec, "", d->sp, what, g->why[i]);
		static const char *const words[] = {"u8", "u16", "u32", "u64"};
		uint32_t al = rec->align, w = al >= 8 ? 3 : al >= 4 ? 2 : al >= 2 ? 1 : 0;
		uint32_t wb = 1u << w;
		if (rec->complete && rec->laid_out && rec->size > 0 && rec->size % wb == 0 && al == wb)
			sb_printf(sec, "pub struct %s c {\n    pub bytes: [%s; %llu],\n}\n\n", name, words[w],
				  (unsigned long long)(rec->size / wb));
		else
			sb_printf(sec, "pub struct %s c {}\n\n", name);
		g->res->nstructs++;
		return;
	}
	char at[600];
	where(g, d->sp, at, sizeof at);
	sb_printf(sec, "pub struct %s c {\n", name);
	for (uint32_t k = 0; k < rec->nfields; k++) {
		const struct cfield *f = &rec->fields[k];
		struct tbuf b;
		char fname[300], ctext[400];
		b.n = 0;
		b.over = 0;
		mtype(g, &b, f->type, X_FIELD, 0);
		const struct ctype *r = ctype_resolve(f->type);
		if (r->kind == CT_PTR && ctype_resolve(r->base)->kind == CT_FUNC) {
			ctype_text(f->type, f->name, ctext, sizeof ctext);
			sb_printf(sec, "    // %s: a function pointer, kept as its address\n", ctext);
			sb_printf(&g->rep, "%s: %s.%s: a function pointer as a field is kept as *u8\n", at, name,
				  f->name);
		}
		local_name(f->name, fname, sizeof fname);
		sb_printf(sec, "    pub %s: %s,\n", fname, b.s);
	}
	sb_printf(sec, "}\n\n");
	g->res->nstructs++;
}

static void emit_enum(struct bg *g, struct sbuf *sec, uint32_t i, struct names *ns)
{
	const struct cdecl *d = &g->t->decls[i];
	const struct cenum *en = d->type->en;
	const struct cabi *abi = g->t->abi;
	const char *name = g->mname[i];
	char what[300];
	if (!name) {
		/* enum { A, B }: its enumerators are int constants */
		for (uint32_t k = 0; k < en->nitems; k++) {
			const char *bad = bad_name(g, ns, en->items[k].name, 1);
			if (bad) {
				unsupported(g, sec, "", en->items[k].sp, en->items[k].name, bad);
				continue;
			}
			sb_printf(sec, "pub const %s: %s = %" PRId64 "\n", en->items[k].name,
				  int_name(abi->size[CT_INT], 1), en->items[k].value);
			g->res->nconsts++;
		}
		if (en->nitems)
			sb_printf(sec, "\n");
		return;
	}
	snprintf(what, sizeof what, "enum %s", name);
	const char *bad = bad_name(g, ns, name, 1);
	if (bad) {
		unsupported(g, sec, "", d->sp, what, bad);
		return;
	}
	for (uint32_t k = 0; k < en->nitems; k++)
		if (is_keyword(en->items[k].name)) {
			snprintf(g->why_buf, sizeof g->why_buf, "its enumerator '%s' is a Mote keyword", en->items[k].name);
			unsupported(g, sec, "", d->sp, what, g->why_buf);
			return;
		}
	for (uint32_t k = 0; k < en->nitems; k++)
		if (en->items[k].value < 0 || en->items[k].value > 0xffff) {
			/* a Mote enum's tag holds 0 to 65535 (docs/enums.md): the
			 * enumerators are constants of the enum's integer */
			const char *it = int_name(abi->size[en->underlying], kind_signed(abi, en->underlying));
			snprintf(g->why_buf, sizeof g->why_buf, "its enumerator %s = %" PRId64 " is outside the 0 to "
				 "65535 a Mote enum's tag holds: its enumerators are constants of type %s",
				 en->items[k].name, en->items[k].value, it);
			unsupported(g, sec, "", d->sp, what, g->why_buf);
			for (uint32_t j = 0; j < en->nitems; j++) {
				const char *b2 = bad_name(g, ns, en->items[j].name, 1);
				if (b2) {
					unsupported(g, sec, "", en->items[j].sp, en->items[j].name, b2);
					continue;
				}
				sb_printf(sec, "pub const %s: %s = %" PRId64 "\n", en->items[j].name, it,
					  en->items[j].value);
				g->res->nconsts++;
			}
			sb_printf(sec, "\n");
			return;
		}
	sb_printf(sec, "pub enum %s {\n", name);
	int aliases = 0;
	for (uint32_t k = 0; k < en->nitems; k++) {
		uint32_t first = k;
		for (uint32_t j = 0; j < k && first == k; j++)
			if (en->items[j].value == en->items[k].value)
				first = j;
		if (first != k) {
			aliases = 1;
			continue;
		}
		sb_printf(sec, "    %s = %" PRId64 ",\n", en->items[k].name, en->items[k].value);
	}
	sb_printf(sec, "}\n\n");
	g->res->nenums++;
	if (!aliases)
		return;
	/* an enumerator with the value of an earlier one: a constant of that
	 * variant (a Mote enum's values are distinct) */
	for (uint32_t k = 0; k < en->nitems; k++) {
		uint32_t first = k;
		for (uint32_t j = 0; j < k && first == k; j++)
			if (en->items[j].value == en->items[k].value)
				first = j;
		if (first == k)
			continue;
		const char *b2 = bad_name(g, ns, en->items[k].name, 1);
		if (b2) {
			unsupported(g, sec, "", en->items[k].sp, en->items[k].name, b2);
			continue;
		}
		sb_printf(sec, "pub const %s: %s = %s.%s\n", en->items[k].name, name, name, en->items[first].name);
		g->res->nconsts++;
	}
	sb_printf(sec, "\n");
}

static void emit_typedef(struct bg *g, struct sbuf *sec, uint32_t i, struct names *ns)
{
	const struct cdecl *d = &g->t->decls[i];
	char what[300];
	snprintf(what, sizeof what, "typedef %s", d->name);
	if (g->named_by[i])
		return;   /* the record or enum has its name, or it is Mote's own type */
	if (!typedef_alias(g, i)) {
		unsupported(g, sec, "", d->sp, what, g->why[i]);
		return;
	}
	const char *bad = bad_name(g, ns, d->name, 1);
	if (bad) {
		unsupported(g, sec, "", d->sp, what, bad);
		return;
	}
	struct tbuf b;
	b.n = 0;
	b.over = 0;
	mtype(g, &b, d->type->base, X_ALIAS, 0);
	sb_printf(sec, "pub type %s = %s\n\n", d->name, b.s);
	g->res->ntypes++;
}

/* Whether a macro's replacement starts with a hexadecimal constant, after
 * parentheses: the source line after its name (d->sp). */
static int written_hex(span sp)
{
	const struct source_file *f = diag_file(sp.file);
	if (!f || sp.end >= f->len)
		return 0;
	const char *s = f->text + sp.end;
	while (*s == ' ' || *s == '\t' || *s == '(')
		s++;
	return s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
}

static void emit_const(struct bg *g, struct sbuf *sec, uint32_t i, struct names *ns)
{
	const struct cdecl *d = &g->t->decls[i];
	struct tbuf b;
	b.n = 0;
	b.over = 0;
	const char *bad = bad_name(g, ns, d->name, 0);
	if (bad) {
		unsupported(g, sec, "", d->sp, d->name, bad);
		return;
	}
	switch (d->const_kind) {
	case CC_INT: {
		if (mtype(g, &b, d->type, X_CONST, 0) != 0) {
			unsupported(g, sec, "", d->sp, d->name, g->why_buf);
			return;
		}
		const struct ctype *r = ctype_resolve(d->type);
		int sign = r->kind == CT_ENUM ? kind_signed(g->t->abi, r->en->underlying)
			 : kind_signed(g->t->abi, r->kind);
		name_taken(ns, g->a, d->name, 1);
		/* in hexadecimal when the #define writes it so */
		if (r->kind == CT_BOOL)
			sb_printf(sec, "pub const %s: bool = %s\n", d->name, d->value ? "true" : "false");
		else if (sign && (int64_t)d->value < 0)
			sb_printf(sec, "pub const %s: %s = %" PRId64 "\n", d->name, b.s, (int64_t)d->value);
		else if (written_hex(d->sp))
			sb_printf(sec, "pub const %s: %s = 0x%" PRIX64 "\n", d->name, b.s, d->value);
		else
			sb_printf(sec, "pub const %s: %s = %" PRIu64 "\n", d->name, b.s, d->value);
		g->res->nconsts++;
		return;
	}
	case CC_FLOAT:
		unsupported(g, sec, "", d->sp, d->name, "a floating constant: a Mote constant is evaluated at "
			    "compile time, which has no decimals without a unit");
		return;
	case CC_ADDRESS: {
		char ct[400];
		snprintf(g->why_buf, sizeof g->why_buf, "an address cast to %s: Mote makes no pointer from an "
			 "integer (a part's registers are its manifest's)", ctype_text(d->type, "", ct, sizeof ct));
		unsupported(g, sec, "", d->sp, d->name, g->why_buf);
		return;
	}
	default: {
		/* a string: its bytes, without the NUL C adds */
		for (uint32_t k = 0; k < d->text_len; k++)
			if ((uint8_t)d->text[k] < 0x20 || (uint8_t)d->text[k] >= 0x7f || d->text[k] == '"' ||
			    d->text[k] == '\\') {
				unsupported(g, sec, "", d->sp, d->name, "a string constant with bytes Mote's string "
					    "literal would have to escape");
				return;
			}
		name_taken(ns, g->a, d->name, 1);
		sb_printf(sec, "pub const %s: [u8] = \"%.*s\"\n", d->name, (int)d->text_len, d->text);
		g->res->nconsts++;
		return;
	}
	}
}

static void emit_func(struct bg *g, struct sbuf *sec, uint32_t i, struct names *ns)
{
	const struct cdecl *d = &g->t->decls[i];
	const struct ctype *fn = d->type;
	const char *bad = bad_name(g, ns, d->name, 0);
	char params[BINDGEN_MAX_PARAMS][300];
	struct sbuf line = {g->a, NULL, 0, 0};
	if (bad) {
		unsupported(g, sec, "    ", d->sp, d->name, bad);
		return;
	}
	if (fn->variadic) {
		unsupported(g, sec, "    ", d->sp, d->name, "a variadic function: Mote declares none (docs/cabi.md §9)");
		return;
	}
	if (fn->noproto) {
		unsupported(g, sec, "    ", d->sp, d->name, "declared without a prototype, so its parameters are "
			    "not known");
		return;
	}
	if (fn->nparams > BINDGEN_MAX_PARAMS) {
		snprintf(g->why_buf, sizeof g->why_buf, "more than BINDGEN_MAX_PARAMS = %d parameters",
			 BINDGEN_MAX_PARAMS);
		unsupported(g, sec, "    ", d->sp, d->name, g->why_buf);
		return;
	}
	sb_printf(&line, "    pub fn %s(", d->name);
	for (uint32_t k = 0; k < fn->nparams; k++) {
		struct tbuf b;
		b.n = 0;
		b.over = 0;
		if (mtype(g, &b, fn->params[k].type, X_PARAM, 0) != 0 || b.over) {
			char why[700];
			snprintf(why, sizeof why, "parameter %u%s%s: %s", k + 1, fn->params[k].name ? " " : "",
				 fn->params[k].name ? fn->params[k].name : "",
				 b.over ? "its type is longer than BINDGEN_MAX_TYPE" : g->why_buf);
			unsupported(g, sec, "    ", d->sp, d->name, why);
			return;
		}
		/* a name, unique among the parameters */
		if (fn->params[k].name)
			local_name(fn->params[k].name, params[k], sizeof params[k]);
		else
			snprintf(params[k], sizeof params[k], "a%u", k);
		for (int again = 1; again;) {
			again = 0;
			for (uint32_t j = 0; j < k; j++)
				if (!strcmp(params[j], params[k])) {
					size_t n = strlen(params[k]);
					if (n + 2 < sizeof params[k])
						memcpy(params[k] + n, "_", 2);
					again = 1;
				}
		}
		sb_printf(&line, "%s%s: %s", k ? ", " : "", params[k], b.s);
	}
	sb_printf(&line, ")");
	struct tbuf r;
	r.n = 0;
	r.over = 0;
	r.s[0] = 0;
	if (mtype(g, &r, fn->base, X_RESULT, 0) != 0) {
		char why[700];
		snprintf(why, sizeof why, "its result: %s", g->why_buf);
		unsupported(g, sec, "    ", d->sp, d->name, why);
		return;
	}
	if (r.n)
		sb_printf(&line, " -> %s", r.s);
	name_taken(ns, g->a, d->name, 1);
	sb_printf(sec, "%s\n", line.s);
	g->res->nfuncs++;
}

/* The declarations and skipped entries the module has, by position. */
struct item {
	span sp;
	uint32_t decl;                     /* UINT32_MAX: skip entry `skip` */
	uint32_t skip;
};

static int item_cmp(const void *pa, const void *pb)
{
	const struct item *a = pa, *b = pb;
	if (a->sp.file != b->sp.file)
		return a->sp.file < b->sp.file ? -1 : 1;
	if (a->sp.start != b->sp.start)
		return a->sp.start < b->sp.start ? -1 : 1;
	return a->decl < b->decl ? -1 : a->decl > b->decl;
}

static void flush_file(struct bg *g, uint32_t file, struct sbuf *types, struct sbuf *fns, int own)
{
	if (!types->n && !fns->n)
		return;
	sb_printf(&g->out, "\n// %s%s\n\n", shown_file(g, file), own ? "" : " (what the header names from it)");
	if (types->n)
		sb_printf(&g->out, "%s", types->s);
	if (fns->n)
		sb_printf(&g->out, "extern \"C\" {\n%s}\n", fns->s);
	types->n = fns->n = 0;
}

static void generate(struct bg *g)
{
	const struct cparse *t = g->t;
	uint32_t nitems = 0;
	struct item *items = arena_alloc(g->a, ((size_t)t->ndecls + t->nskips + 1) * sizeof *items);
	for (uint32_t i = 0; i < t->ndecls; i++) {
		const struct cdecl *d = &t->decls[i];
		if (!g->want[i])
			continue;
		/* a typedef that names an anonymous record goes where the record is */
		items[nitems++] = (struct item){d->sp, i, 0};
	}
	for (uint32_t i = 0; i < t->nskips; i++)
		if (!t->skips[i].builtin && is_own(g, t->skips[i].sp))
			items[nitems++] = (struct item){t->skips[i].sp, UINT32_MAX, i};
	qsort(items, nitems, sizeof *items, item_cmp);

	struct names ns;
	ns.cap = 64;
	while (ns.cap < 2 * (nitems + g->nopq + 1))
		ns.cap *= 2;
	ns.cap *= 2;   /* opaque structs found while emitting */
	ns.s = arena_alloc(g->a, ns.cap * sizeof *ns.s);

	struct sbuf types = {g->a, NULL, 0, 0}, fns = {g->a, NULL, 0, 0};
	uint32_t file = UINT32_MAX;
	int own = 0;
	for (uint32_t k = 0; k < nitems; k++) {
		const struct item *it = &items[k];
		if (it->sp.file != file) {
			if (file != UINT32_MAX)
				flush_file(g, file, &types, &fns, own);
			file = it->sp.file;
			own = is_own(g, it->sp);
		}
		if (it->decl == UINT32_MAX) {
			const struct cskip *s = &t->skips[it->skip];
			unsupported(g, &types, "", s->sp, s->what, s->why);
			continue;
		}
		const struct cdecl *d = &t->decls[it->decl];
		/* a blank line after a run of constants */
		if (d->kind != CD_CONST && d->kind != CD_FUNC && d->kind != CD_VAR && d->kind != CD_INLINE &&
		    types.n > 1 && types.s[types.n - 1] == '\n' && types.s[types.n - 2] != '\n')
			sb_printf(&types, "\n");
		switch (d->kind) {
		case CD_TYPEDEF: emit_typedef(g, &types, it->decl, &ns); break;
		case CD_STRUCT: emit_struct(g, &types, it->decl, &ns); break;
		case CD_ENUM: emit_enum(g, &types, it->decl, &ns); break;
		case CD_CONST: emit_const(g, &types, it->decl, &ns); break;
		case CD_FUNC: emit_func(g, &fns, it->decl, &ns); break;
		case CD_VAR: {
			char ct[400];
			snprintf(g->why_buf, sizeof g->why_buf, "an object (%s): an extern \"C\" block declares "
				 "functions only", ctype_text(d->type, d->name, ct, sizeof ct));
			unsupported(g, &fns, "    ", d->sp, d->name, g->why_buf);
			break;
		}
		default:
			unsupported(g, &fns, "    ", d->sp, d->name, d->flags & CDF_INLINE ?
				    "a function with a body (inline): it is compiled into its caller, and no "
				    "archive has it" : "a function with a body: a header's definition, which no "
				    "archive Mote links has");
			break;
		}
	}
	if (file != UINT32_MAX)
		flush_file(g, file, &types, &fns, own);
	/* the records only declared that a pointer names: opaque structs */
	struct sbuf opq = {g->a, NULL, 0, 0};
	for (uint32_t k = 0; k < g->nopq; k++) {
		const char *bad = bad_name(g, &ns, g->opq[k].name, 1);
		char what[300];
		snprintf(what, sizeof what, "%s %s", g->opq[k].rec->is_union ? "union" : "struct", g->opq[k].name);
		if (bad) {
			unsupported(g, &opq, "", g->opq[k].sp, what, bad);
			continue;
		}
		sb_printf(&opq, "// %s is declared, never defined: an opaque struct, named behind pointers\n",
			  what);
		sb_printf(&opq, "pub struct %s c {}\n\n", g->opq[k].name);
		g->res->nstructs++;
	}
	if (opq.n)
		sb_printf(&g->out, "\n// declared only\n\n%s", opq.s);
}

/* ---- the run ------------------------------------------------------------------------------ */

int bindgen_run(arena *a, const struct bindgen_opts *o, struct bindgen_out *out)
{
	struct cparse *t = arena_alloc(a, sizeof *t);
	struct bg *g = arena_alloc(a, sizeof *g);
	memset(out, 0, sizeof *out);
	if (cparse_run(t, &o->cp, o->headers, o->nheaders) != 0) {
		cparse_free(t);
		return -1;
	}
	g->t = t;
	g->a = a;
	g->o = o;
	g->res = out;
	g->n = t->ndecls;
	g->dirs = (const char **)o->cp.dirs;
	g->ndirs = o->cp.ndirs;
	g->out = (struct sbuf){a, NULL, 0, 0};
	g->rep = (struct sbuf){a, NULL, 0, 0};
	size_t n = (size_t)t->ndecls + 1;
	g->want = arena_alloc(a, n);
	g->state = arena_alloc(a, n);
	g->named_by = arena_alloc(a, n);
	g->why = arena_alloc(a, n * sizeof *g->why);
	g->mname = arena_alloc(a, n * sizeof *g->mname);
	g->alias = arena_alloc(a, n * sizeof *g->alias);
	g->queue = arena_alloc(a, n * sizeof *g->queue);
	g->hcap = 64;
	while (g->hcap < 2 * n)
		g->hcap *= 2;
	g->hkey = arena_alloc(a, g->hcap * sizeof *g->hkey);
	g->hval = arena_alloc(a, g->hcap * sizeof *g->hval);

	/* the files of the headers named: theirs is the module */
	char *real[BINDGEN_MAX_HEADERS] = {0};
	for (int i = 0; i < o->nheaders && i < BINDGEN_MAX_HEADERS; i++)
		real[i] = realpath(o->headers[i], NULL);
	g->nown_file = diag_file_count();
	g->own_file = arena_alloc(a, g->nown_file + 1);
	for (uint32_t f = 0; f < g->nown_file; f++) {
		char *r = realpath(diag_file(f)->name, NULL);
		for (int i = 0; r && i < o->nheaders && i < BINDGEN_MAX_HEADERS; i++)
			if (real[i] && !strcmp(r, real[i]))
				g->own_file[f] = 1;
		free(r);
	}
	for (int i = 0; i < o->nheaders && i < BINDGEN_MAX_HEADERS; i++)
		free(real[i]);

	plan_names(g);
	for (uint32_t i = 0; i < t->ndecls; i++) {
		const struct cdecl *d = &t->decls[i];
		if (d->builtin || !is_own(g, d->sp))
			continue;
		g->want[i] = WANT_OWN;
		g->queue[g->nqueue++] = i;
	}
	for (uint32_t q = 0; q < g->nqueue; q++)
		plan_refs(g, g->queue[q]);
	/* a dependency is a type only (a typedef, struct or enum) */
	for (uint32_t i = 0; i < t->ndecls; i++)
		if (g->want[i] == WANT_DEP && t->decls[i].kind != CD_TYPEDEF && t->decls[i].kind != CD_STRUCT &&
		    t->decls[i].kind != CD_ENUM)
			g->want[i] = WANT_NO;

	if (o->command)
		sb_printf(&g->out, "// Generated by mote bindgen (docs/bindgen.md) as `%s`: do not edit.\n",
			  o->command);
	else
		sb_printf(&g->out, "// Generated by mote bindgen (docs/bindgen.md): do not edit.\n");
	sb_printf(&g->out, "// The C ABI: %s. Names are the header's; a field or parameter named as a Mote\n"
			   "// keyword has '_' added.\n", t->abi->name);
	generate(g);

	/* the report: what was left out, then the count */
	struct sbuf rep = {a, NULL, 0, 0};
	for (int i = 0; i < o->nheaders; i++)
		sb_printf(&rep, "%s%s", i ? ", " : "bindgen: ", o->headers[i]);
	sb_printf(&rep, " (abi %s): %u types, %u structs, %u enums, %u functions, %u constants; %u unsupported\n",
		  t->abi->name, out->ntypes, out->nstructs, out->nenums, out->nfuncs, out->nconsts,
		  out->nunsupported);
	if (g->rep.n)
		sb_printf(&rep, "%s", g->rep.s);
	out->text = g->out.s;
	out->len = g->out.n;
	out->report = rep.s;
	out->report_len = rep.n;
	out->files = arena_alloc(a, ((size_t)t->nfiles + 1) * sizeof *out->files);
	for (uint32_t f = 0; f < g->nown_file; f++) {
		const char *name = diag_file(f)->name;
		int read = 0;
		for (uint32_t k = 0; k < t->nfiles && !read; k++)
			read = !strcmp(t->files[k], name);
		/* a file the diagnostics know twice (a program loaded again,
		 * src/driver.c front_end) is one file read */
		for (uint32_t k = 0; k < out->nfiles && read; k++)
			read = strcmp(out->files[k], name) != 0;
		if (read && name[0] != '<' && out->nfiles < t->nfiles)
			out->files[out->nfiles++] = save(g, name);
	}
	cparse_free(t);
	return 0;
}

/* ---- the command ----------------------------------------------------------------------------- */

/* The module through mote fmt's printer (docs/tools.md §4), which also
 * proves it parses: 0 with the text in *out, -1 after the parser's
 * errors. */
static int format_module(arena *a, const char *name, const char *text, size_t len, char **out, size_t *outlen)
{
	int before = diag_error_count();
	uint32_t id = diag_add_file(name, text, len), n;
	struct token *toks = lex(a, id, &n);
	intern_table names;
	intern_init(&names);
	struct node *root = parse_file(a, &names, id, toks, n);
	int rc = -1;
	if (diag_error_count() == before) {
		span lost;
		uint32_t nlost;
		*out = ast_format(a, root, toks, n, outlen, &lost, &nlost);
		rc = nlost ? -1 : 0;
		if (nlost)
			error_at(lost, "bindgen: mote fmt has no place for this comment");
	}
	intern_free(&names);
	return rc;
}

int cmd_bindgen(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("bindgen: no header (mote bindgen FILE.h... [-o OUT.mt] [--report] [--target PART | "
			    "--abi NAME] [-I DIR]... [-D NAME[=VALUE]]...)");
		diag_summary();
		return EXIT_USAGE;
	}
	if (o->ninputs > BINDGEN_MAX_HEADERS) {
		error_plain("bindgen: more than BINDGEN_MAX_HEADERS = %d headers", BINDGEN_MAX_HEADERS);
		diag_summary();
		return EXIT_USAGE;
	}
	arena a = {0};
	char arch_defines[200];
	struct bindgen_opts bo;
	struct bindgen_out out;
	memset(&bo, 0, sizeof bo);
	int rc = cparse_setup(o, &a, &bo.cp, arch_defines, sizeof arch_defines);
	if (rc) {
		diag_summary();
		arena_free(&a);
		return rc;
	}
	/* the command line, as the module's first comment names it */
	struct sbuf cmd = {&a, NULL, 0, 0};
	sb_printf(&cmd, "mote bindgen");
	for (int i = 0; i < o->ninputs; i++)
		sb_printf(&cmd, " %s", o->inputs[i]);
	if (o->abi)
		sb_printf(&cmd, " --abi %s", o->abi);
	if (o->target)
		sb_printf(&cmd, " --target %s", o->target);
	if (o->nc_dirs)
		sb_printf(&cmd, " (%d -I)", o->nc_dirs);
	for (int i = 0; i < o->nc_defs; i++)
		sb_printf(&cmd, " -D %s", o->c_defs[i]);
	if (o->output)
		sb_printf(&cmd, " -o %s", o->output);
	bo.headers = o->inputs;
	bo.nheaders = o->ninputs;
	bo.command = cmd.s;
	char *text = NULL;
	size_t len = 0;
	if (bindgen_run(&a, &bo, &out) != 0) {
		rc = EXIT_USAGE;
	} else if (diag_error_count()) {
		rc = EXIT_ERRORS;
	} else if (format_module(&a, o->output ? o->output : "bindgen output", out.text, out.len, &text, &len) != 0) {
		rc = EXIT_ERRORS;   /* the generator's bug: what it wrote does not parse */
	} else if (o->output && !o->report) {
		FILE *f = fopen(o->output, "wb");
		int ok = f && fwrite(text, 1, len, f) == len;
		if (f && fclose(f) != 0)
			ok = 0;
		if (!ok) {
			error_plain("bindgen: cannot write %s", o->output);
			rc = EXIT_USAGE;
		} else {
			fwrite(out.report, 1, out.report_len, stdout);
		}
	} else if (o->report) {
		fwrite(out.report, 1, out.report_len, stdout);
	} else {
		fwrite(text, 1, len, stdout);
	}
	fflush(stdout);
	arena_free(&a);
	diag_summary();
	return rc;
}

/* -D and [c] defines of one run */
#define OPTS_MAX_C_DEFS (2 * OPTS_MAX_C)

/* ---- use c.NAME --------------------------------------------------------------------------- */

/* The arch a part's manifest names (`arch: Arch.ArmV6m`), read from its
 * text as the driver reads the family (src/driver.c target_family):
 * 0, or -1 when no manifest names one. */
static int device_arch(const char *std, const char *device, char *arch, size_t cap, char *family,
		       size_t fcap)
{
	char dir[1200];
	if (!std || strchr(device, '/') || strchr(device, '.'))
		return -1;
	snprintf(dir, sizeof dir, "%s/hal/devices/%s", std, device);
	DIR *d = opendir(dir);
	struct dirent *e;
	int found = 0;
	family[0] = 0;
	while (d && (e = readdir(d)) != NULL) {
		size_t n = strlen(e->d_name);
		if (n < 4 || strcmp(e->d_name + n - 3, ".mt"))
			continue;
		char path[2400], line[512];
		snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
		FILE *f = fopen(path, "r");
		while (f && fgets(line, sizeof line, f)) {
			/* a manifest that states its family (docs/manifest.md §19) */
			if (!strncmp(line, "pub const FAMILY: Str = \"", 25)) {
				size_t k = strspn(line + 25, "abcdefghijklmnopqrstuvwxyz");
				snprintf(family, fcap, "%.*s", (int)k, line + 25);
			}
			const char *s = found ? NULL : strstr(line, "arch: Arch.");
			if (!s)
				continue;
			s += 11;
			size_t k = strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
			snprintf(arch, cap, "%.*s", (int)k, s);
			found = k > 0;
		}
		if (f)
			fclose(f);
	}
	if (d)
		closedir(d);
	return found ? 0 : -1;
}

/* path relative to the directory base (both made real), "../" where it
 * is outside: the form mote.lock records. */
static void rel_path(const char *base, const char *path, char *out, size_t cap)
{
	char *rb = realpath(base[0] ? base : ".", NULL), *rp = realpath(path, NULL);
	if (!rb || !rp) {
		snprintf(out, cap, "%s", path);
		free(rb);
		free(rp);
		return;
	}
	size_t common = 0, i = 0;
	for (; rb[i] && rb[i] == rp[i]; i++)
		if (rb[i] == '/')
			common = i;
	if (!rb[i] && (rp[i] == '/' || !rp[i]))
		common = i;
	size_t n = 0;
	out[0] = 0;
	for (const char *s = rb + common; *s; s++)
		if (*s == '/' && n + 4 < cap)
			n += (size_t)snprintf(out + n, cap - n, "../");
	snprintf(out + n, cap - n, "%s", rp[common] == '/' ? rp + common + 1 : rp + common);
	free(rb);
	free(rp);
}

/* The sha256 of a header in [[header]] entries of mote.lock, or "". */
static void lock_header(const char *lock, const char *path, char sha[65], uint64_t *size)
{
	char want[1200];
	sha[0] = 0;
	*size = 0;
	if (!lock)
		return;
	snprintf(want, sizeof want, "[[header]]\npath = \"%s\"\n", path);
	const char *s = strstr(lock, want);
	if (!s)
		return;
	s += strlen(want);
	if (!strncmp(s, "size = ", 7)) {
		*size = strtoull(s + 7, NULL, 10);
		s = strchr(s, '\n');
		s = s ? s + 1 : "";
	}
	if (!strncmp(s, "sha256 = \"", 10) && strlen(s) >= 75 && s[74] == '"')
		snprintf(sha, 65, "%.64s", s + 10);
}

static char *read_all(arena *a, const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	size_t cap = 4096, n = 0, k;
	char *buf = arena_alloc(a, cap);
	while ((k = fread(buf + n, 1, cap - n - 1, f)) > 0) {
		n += k;
		if (n + 1 == cap) {
			char *bigger = arena_alloc(a, cap * 2);
			memcpy(bigger, buf, n);
			buf = bigger;
			cap *= 2;
		}
	}
	int bad = ferror(f);
	fclose(f);
	buf[n] = 0;
	*len = n;
	return bad ? NULL : buf;
}

static int bindgen_module_in(struct program *p, arena *a, const char *use, const char *rel, const char *target,
			     int locked, const char **name, const char **text, size_t *len);

int bindgen_module(struct program *p, const char *const *segs, uint32_t nsegs, const char *target,
		   int locked, const char **name, const char **text, size_t *len)
{
	char use[600] = "c", rel[600] = "";
	*text = NULL;
	for (uint32_t i = 0; i < nsegs; i++) {
		size_t u = strlen(use), r = strlen(rel);
		snprintf(use + u, sizeof use - u, ".%s", segs[i]);
		snprintf(rel + r, sizeof rel - r, "%s%s", i ? "/" : "", segs[i]);
	}
	strncat(rel, ".h", sizeof rel - strlen(rel) - 1);
	if (!p->toml) {
		error_plain("use %s: a C header is found through [c] headers of mote.toml, and this program "
			    "has no mote.toml", use);
		return -1;
	}
	/* the generator's tables in an arena of its own; the module's text
	 * and the lock's entries in the program's */
	arena own = {0}, *a = &own;
	int rc = bindgen_module_in(p, a, use, rel, target, locked, name, text, len);
	arena_free(&own);
	return rc;
}

static int bindgen_module_in(struct program *p, arena *a, const char *use, const char *rel, const char *target,
			     int locked, const char **name, const char **text, size_t *len)
{
	char toml[1200], device[64] = "", arch[64] = "", family[16] = "";
	const char *dirs[CPP_MAX_DIRS], *defs[OPTS_MAX_C_DEFS];
	int ndefs = 0;
	snprintf(toml, sizeof toml, "%smote.toml", p->proj);
	int ndirs = cparse_toml_c(toml, a, dirs, CPP_MAX_DIRS, defs, OPTS_MAX_C_DEFS, &ndefs, device,
				  sizeof device);
	if (ndirs < 0)
		return -1;
	/* the part's ABI: its manifest's arch (docs/cparse.md §4.1) */
	if (!target || !*target)
		target = device[0] ? device : NULL;
	const struct cabi *abi = cabi_default();
	char arch_defines[200] = "";
	if (p->c_host) {   /* a host's C ABI (docs/host.md §19.2) */
		abi = cabi_find(!strncmp(p->c_host, "windows", 7) ? "win64"
				: strstr(p->c_host, "x86") ? "sysv64" : "aarch64");
		target = NULL;
	} else if (target) {
		if (device_arch(p->std, target, arch, sizeof arch, family, sizeof family) != 0 ||
		    !(abi = cabi_of_arch(arch))) {
			error_plain("use %s: no C ABI is known for the part '%s'", use, target);
			return -1;
		}
		/* loaded for the wrong family, the program is loaded again
		 * (src/driver.c front_end): generate then, and report once. The
		 * family is the one the manifest states (the ESP parts' "esp"),
		 * else arm for a part that is not an AVR (docs/manifest.md §19) */
		const char *fam = family[0] ? family : strncmp(arch, "Avr", 3) ? "arm" : "avr";
		if (strcmp(fam, p->family ? p->family : "avr"))
			return 1;
		cabi_arch_defines(arch, arch_defines, sizeof arch_defines);
	}
	if (ndirs == 0) {
		error_plain("use %s: [c] headers of %s names no directory to find %s in", use, toml, rel);
		return -1;
	}
	const char *header = NULL;
	for (int i = 0; i < ndirs && !header; i++) {
		char path[1800];
		struct stat st;
		snprintf(path, sizeof path, "%s/%s", dirs[i], rel);
		if (stat(path, &st) == 0 && S_ISREG(st.st_mode))
			header = arena_strndup(a, path, strlen(path));
	}
	if (!header) {
		error_plain("use %s: no %s in the %d director%s of [c] headers (%s%s)", use, rel, ndirs,
			    ndirs == 1 ? "y" : "ies", dirs[0], ndirs > 1 ? ", …" : "");
		return -1;
	}
	struct bindgen_opts bo;
	struct bindgen_out out;
	memset(&bo, 0, sizeof bo);
	bo.cp.abi = abi;
	bo.cp.dirs = dirs;
	bo.cp.ndirs = ndirs;
	bo.cp.defs = defs;
	bo.cp.ndefs = ndefs;
	bo.cp.arch_defines = arch_defines;
	bo.headers = &header;
	bo.nheaders = 1;
	char cmd[700];
	snprintf(cmd, sizeof cmd, "use %s", use);
	bo.command = cmd;
	int before = diag_error_count();
	if (bindgen_run(a, &bo, &out) != 0 || diag_error_count() != before)
		return -1;

	/* the files read, against mote.lock's [[header]] entries (docs/bindgen.md §5.2) */
	size_t locklen = 0;
	char lockpath[1200];
	snprintf(lockpath, sizeof lockpath, "%smote.lock", p->proj);
	const char *lock = read_all(a, lockpath, &locklen);
	struct sbuf ent = {&p->a, NULL, 0, 0};
	sb_printf(&ent, "%s", p->lock_deps ? p->lock_deps : "");
	int refused = 0;
	for (uint32_t i = 0; i < out.nfiles; i++) {
		char rp[1200], sha[65], had[65];
		uint8_t dg[SHA256_LEN];
		uint64_t had_size;
		size_t n;
		rel_path(p->proj, out.files[i], rp, sizeof rp);
		const char *data = read_all(a, out.files[i], &n);
		if (!data) {
			error_plain("use %s: cannot read %s again to hash it", use, out.files[i]);
			return -1;
		}
		sha256(data, n, dg);
		for (int k = 0; k < SHA256_LEN; k++)
			snprintf(sha + 2 * k, 3, "%02x", dg[k]);
		lock_header(lock, rp, had, &had_size);
		if (locked && !had[0]) {
			error_plain("--locked: header '%s' (read for use %s) is not in mote.lock; run once without "
				    "--locked to record it", rp, use);
			refused++;
		} else if (locked && strcmp(had, sha)) {
			error_plain("--locked: header '%s' (read for use %s) is not the file mote.lock records: its "
				    "sha256 is %s (%zu bytes), mote.lock has %s (%" PRIu64 " bytes); run without "
				    "--locked to generate the module again and record it", rp, use, sha, n, had,
				    had_size);
			refused++;
		}
		char entry[1400];
		snprintf(entry, sizeof entry, "\n[[header]]\npath = \"%s\"\n", rp);
		if (!strstr(ent.s, entry))
			sb_printf(&ent, "%ssize = %zu\nsha256 = \"%s\"\n", entry, n, sha);
	}
	if (refused)
		return -1;
	p->lock_deps = ent.s;
	char shown[1300];
	snprintf(shown, sizeof shown, "bindgen:%s", header);
	*name = arena_strndup(&p->a, shown, strlen(shown));
	*text = arena_strndup(&p->a, out.text, out.len);
	*len = out.len;
	return 0;
}
