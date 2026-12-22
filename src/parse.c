/* Recursive-descent parser with Pratt-style precedence for expressions.
 *
 * Newlines. The lexer emits NEWLINE tokens; whether one matters is decided
 * here. Inside ( ) [ ] and < > (generic arguments) newlines are whitespace;
 * inside { } they end statements and list elements. A line that ends in a
 * binary operator, `=`, `=>`, `.` or an open bracket continues on the next
 * line, because those places skip newlines explicitly. p->nlskip says
 * whether the current context ignores them.
 *
 * Brace ambiguity. In the head of if/while/for/match a `{` opens the body,
 * so struct literals and trailing blocks are off there (p->nobrace), as in
 * Rust; parentheses turn them back on.
 *
 * Errors. The first error in a statement sets p->panic; from then on no
 * further error is reported and parse functions return early, until the
 * nearest recovery point (statement in a block, item at top level, element
 * of a braced list) skips to the next line and clears it. A few common
 * mistakes are reported without panicking because the intent is clear
 * (let mut, x++, = in a condition, a missing initialiser, a parameter
 * without a type, a glob import). */

#include "ast.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 200   /* nesting of expressions, types and blocks */
#define MAX_OPEN 256    /* open ( and [ tracked for "never closed" */
#define NONE UINT32_MAX

struct parser {
	struct token *t;
	uint32_t n, pos;
	const char *src;
	arena *a;
	intern_table *names;
	int nlskip;
	int nobrace;
	int panic;
	int depth;
	uint32_t recover_to;   /* resume here after an error, if set */
	uint32_t eol_err;      /* token of the last "expected end of line" */
	uint32_t err_open;     /* p->nopen when the error was reported */
	uint32_t opens[MAX_OPEN];
	uint32_t nopen;
	struct node *hoist[16];  /* a core block's item form: its other fns, for the file (docs/cores.md §1) */
	uint32_t nhoist;
};

/* ---- node construction --------------------------------------------------- */

/* A list under construction. It grows in the arena of the file being
 * parsed by doubling (so at most as much again is left behind), and
 * becomes the node's list as it is, without a copy. */
struct vec {
	struct node **v;
	uint32_t n, cap;
};

static arena *vec_arena;  /* the arena of the parse_file() in progress */

static void vpush(struct vec *v, struct node *x)
{
	if (!x)
		return;
	if (v->n == v->cap) {
		uint32_t cap = v->cap ? v->cap * 2 : 8;
		struct node **nv = arena_alloc(vec_arena, cap * sizeof *nv);
		if (v->n)
			memcpy(nv, v->v, v->n * sizeof *nv);
		v->v = nv;
		v->cap = cap;
	}
	v->v[v->n++] = x;
}

static void set_list(struct parser *p, struct node *x, struct vec *v)
{
	(void)p;
	x->list = v->n ? v->v : NULL;
	x->n = v->n;
	*v = (struct vec){0};
}

static struct node *mk(struct parser *p, enum node_kind k, span sp)
{
	struct node *x = arena_alloc(p->a, sizeof *x);
	x->kind = (uint16_t)k;
	x->sp = sp;
	return x;
}

static span join(span a, span b)
{
	span s = a;
	if (b.end > s.end)
		s.end = b.end;
	return s;
}

/* ---- tokens -------------------------------------------------------------- */

static struct token *tok(struct parser *p)
{
	if (p->nlskip)
		while (p->t[p->pos].kind == TOK_NEWLINE)
			p->pos++;
	return &p->t[p->pos];
}

static enum tok_kind kind(struct parser *p) { return tok(p)->kind; }
static int at(struct parser *p, enum tok_kind k) { return kind(p) == k; }

/* Kind of the token after the current one, newlines skipped if they are
 * whitespace here. */
static enum tok_kind kind_next(struct parser *p)
{
	uint32_t i = (uint32_t)(tok(p) - p->t) + 1;
	if (i >= p->n)
		return TOK_EOF;
	if (p->nlskip)
		while (p->t[i].kind == TOK_NEWLINE)
			i++;
	return p->t[i].kind;
}

static struct token *advance(struct parser *p)
{
	struct token *t = tok(p);
	if (t->kind != TOK_EOF)
		p->pos++;
	return t;
}

static int accept(struct parser *p, enum tok_kind k)
{
	if (!at(p, k))
		return 0;
	advance(p);
	return 1;
}

static void skip_nl(struct parser *p)
{
	while (p->t[p->pos].kind == TOK_NEWLINE)
		p->pos++;
}

/* Index of the first token at or after pos that is not a NEWLINE. */
static uint32_t past_nl(struct parser *p)
{
	uint32_t i = p->pos;
	while (p->t[i].kind == TOK_NEWLINE)
		i++;
	return i;
}

/* Was the current token preceded by a line break? */
static int after_nl(struct parser *p)
{
	uint32_t i = (uint32_t)(tok(p) - p->t);
	return i > 0 && p->t[i - 1].kind == TOK_NEWLINE;
}

static span cur_span(struct parser *p) { return tok(p)->sp; }

static span prev_span(struct parser *p)
{
	uint32_t i = p->pos;
	while (i > 0 && p->t[i - 1].kind == TOK_NEWLINE)
		i--;
	return p->t[i ? i - 1 : 0].sp;
}

static const char *intern_tok(struct parser *p, const struct token *t)
{
	return intern(p->names, p->src + t->sp.start, t->sp.end - t->sp.start);
}

/* "identifier 'x'", "'let'", "end of line". */
static const char *describe(struct parser *p, const struct token *t, char *buf, size_t n)
{
	switch (t->kind) {
	case TOK_IDENT:
		snprintf(buf, n, "identifier '%.*s'", (int)(t->sp.end - t->sp.start),
			 p->src + t->sp.start);
		return buf;
	case TOK_EOF: case TOK_NEWLINE: case TOK_RESERVED: case TOK_INT:
	case TOK_DECIMAL: case TOK_STRING: case TOK_BYTE: case TOK_BYTES:
		return tok_spelling(t->kind);
	default:
		snprintf(buf, n, "'%s'", tok_spelling(t->kind));
		return buf;
	}
}

/* ---- errors -------------------------------------------------------------- */

DIAG_PRINTF(4, 0)
static void report(struct parser *p, span sp, int panic, const char *fmt, va_list ap)
{
	char msg[512];
	if (p->panic)
		return;
	if (p->t[p->pos].kind == TOK_ERROR) {
		/* The lexer reported this character; only recover from it. */
		if (panic) {
			p->panic = 1;
			p->err_open = p->nopen;
		}
		return;
	}
	vsnprintf(msg, sizeof msg, fmt, ap);
	error_at(sp, "%s", msg);
	if (panic) {
		p->panic = 1;
		p->err_open = p->nopen;
	}
}

/* Reports and enters panic mode. */
DIAG_PRINTF(3, 4)
static void err(struct parser *p, span sp, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	report(p, sp, 1, fmt, ap);
	va_end(ap);
}

/* Reports and carries on: the intent was clear. */
DIAG_PRINTF(3, 4)
static void soft(struct parser *p, span sp, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	report(p, sp, 0, fmt, ap);
	va_end(ap);
}

static void err_expected(struct parser *p, const char *what)
{
	char buf[128];
	err(p, cur_span(p), "expected %s, found %s", what, describe(p, tok(p), buf, sizeof buf));
}

static int expect(struct parser *p, enum tok_kind k, const char *what)
{
	if (p->panic)
		return 0;
	if (accept(p, k))
		return 1;
	err_expected(p, what);
	return 0;
}

static struct node *error_node(struct parser *p)
{
	return mk(p, N_ERROR, cur_span(p));
}

/* Tokens that begin a statement and cannot continue an expression; used
 * to tell an unclosed bracket from a missing comma. */
static int stmt_keyword(enum tok_kind k)
{
	switch (k) {
	case TOK_KW_LET: case TOK_KW_VAR: case TOK_KW_CONST: case TOK_KW_STATIC:
	case TOK_KW_FN: case TOK_KW_PUB: case TOK_KW_USE: case TOK_KW_STRUCT:
	case TOK_KW_ENUM: case TOK_KW_TRAIT: case TOK_KW_TYPE: case TOK_KW_RETURN:
	case TOK_KW_WHILE: case TOK_KW_FOR: case TOK_KW_LOOP: case TOK_KW_AFFINE:
	case TOK_KW_EXTERN: case TOK_KW_BREAK: case TOK_KW_CONTINUE: case TOK_HASH:
	case TOK_RBRACE: case TOK_EOF:
		return 1;
	default:
		return 0;
	}
}

/* Tokens that may only start an item, never a statement. */
static int item_keyword(enum tok_kind k)
{
	switch (k) {
	case TOK_KW_FN: case TOK_KW_PUB: case TOK_KW_USE: case TOK_KW_STRUCT:
	case TOK_KW_ENUM: case TOK_KW_TRAIT: case TOK_KW_TYPE: case TOK_KW_AFFINE:
	case TOK_KW_EXTERN: case TOK_KW_ASYNC: case TOK_HASH:
		return 1;
	default:
		return 0;
	}
}

/* Inside ( or [, a token on a later line that cannot continue the list
 * most likely means the bracket was never closed. Reports that at the open
 * bracket and resumes at the token's line. Returns 1 if it did. A
 * statement keyword always qualifies; with any_start, so does anything
 * that starts an expression (used where a ',' or the closer was due). */
static int check_unclosed_k(struct parser *p, int any_start)
{
	if (p->panic || !p->nopen || p->nopen > MAX_OPEN || !after_nl(p))
		return 0;
	enum tok_kind k = kind(p);
	if (k == TOK_KW_FN && kind_next(p) == TOK_LPAREN && !any_start)
		return 0;   /* a fn literal (docs/concept.md, function values) */
	if (!stmt_keyword(k) && !(any_start && (k == TOK_IDENT || k == TOK_KW_IF ||
						k == TOK_KW_MATCH || k == TOK_KW_SELF)))
		return 0;
	const struct token *open = &p->t[p->opens[p->nopen - 1]];
	err(p, open->sp, "'%s' is never closed", tok_spelling(open->kind));
	p->recover_to = (uint32_t)(tok(p) - p->t);
	return 1;
}

static int check_unclosed(struct parser *p) { return check_unclosed_k(p, 0); }
static int check_unclosed_sep(struct parser *p) { return check_unclosed_k(p, 1); }

static void push_open(struct parser *p, uint32_t i)
{
	if (p->nopen < MAX_OPEN)
		p->opens[p->nopen] = i;
	p->nopen++;
}

static void pop_open(struct parser *p) { p->nopen--; }

static int deeper(struct parser *p)
{
	if (++p->depth > MAX_DEPTH) {
		err(p, cur_span(p), "nesting is too deep");
		return 0;
	}
	return 1;
}

/* Skips the rest of a broken statement or list element: to the end of the
 * line at the nesting level where the error started, stopping before a
 * closing brace of the enclosing construct. Inside an unclosed bracket it
 * also stops at a line that starts a new statement. */
static void sync(struct parser *p, uint32_t start, uint32_t base_open, int stop_at_comma)
{
	if (p->recover_to != NONE && p->recover_to > start) {
		p->pos = p->recover_to;
		goto done;
	}
	/* Stack of open delimiters since the statement began; the ones open
	 * at the error are ( or [ (braces have their own recovery). */
	char stack[64];
	uint32_t depth = p->err_open > base_open ? p->err_open - base_open : 0;
	for (uint32_t i = 0; i < depth && i < sizeof stack; i++)
		stack[i] = '(';
	for (;;) {
		enum tok_kind k = p->t[p->pos].kind;
		if (k == TOK_EOF)
			break;
		if (depth == 0 && (k == TOK_NEWLINE || (!stop_at_comma && k == TOK_SEMI) ||
				   (stop_at_comma && k == TOK_COMMA)))
			break;
		/* An unclosed ( or [ followed by a line that starts a statement. */
		if (k == TOK_NEWLINE && depth && (depth > sizeof stack || stack[depth - 1] == '(') &&
		    stmt_keyword(p->t[p->pos + 1].kind) && p->t[p->pos + 1].kind != TOK_RBRACE &&
		    !(p->t[p->pos + 1].kind == TOK_KW_FN && p->t[p->pos + 2].kind == TOK_LPAREN))
			break;
		if (k == TOK_LBRACE || k == TOK_LPAREN || k == TOK_LBRACKET) {
			if (depth < sizeof stack)
				stack[depth] = k == TOK_LBRACE ? '{' : '(';
			depth++;
		} else if (k == TOK_RBRACE || k == TOK_RPAREN || k == TOK_RBRACKET) {
			if (depth > 0)
				depth--;
			else if (k == TOK_RBRACE)
				break;   /* closes the enclosing construct */
		}
		p->pos++;
	}
done:
	/* Always make progress, except at a brace that ends the construct. */
	if (p->pos == start && p->t[p->pos].kind != TOK_RBRACE && p->t[p->pos].kind != TOK_EOF &&
	    p->t[p->pos].kind != TOK_NEWLINE)
		p->pos++;
	p->panic = 0;
	p->recover_to = NONE;
}

/* ---- forward declarations ------------------------------------------------ */

/* Binary precedence, loosest first. Bitwise operators bind tighter than
 * comparisons (x & MASK == 0 is (x & MASK) == 0), as in Rust. */
enum {
	P_RANGE = 1, P_OR, P_AND, P_CMP, P_BOR, P_BXOR, P_BAND, P_SHIFT, P_ADD,
	P_MUL, P_CAST, P_PREFIX
};


static struct node *parse_expr(struct parser *p);
static struct node *parse_bin(struct parser *p, int minprec);
static struct node *parse_prefix(struct parser *p);
static struct node *parse_type(struct parser *p);
static struct node *parse_pattern(struct parser *p);
static struct node *parse_block(struct parser *p);
static struct node *parse_stmt(struct parser *p);
static struct node *parse_item(struct parser *p, int in_trait);
static struct node *parse_if(struct parser *p);

/* ---- names and paths ----------------------------------------------------- */

static struct node *ident_from(struct parser *p, const struct token *t)
{
	struct node *x = mk(p, N_IDENT, t->sp);
	x->name = intern_tok(p, t);
	return x;
}

/* An identifier; RESERVED is accepted silently because the lexer already
 * reported it. */
static struct node *parse_name(struct parser *p, const char *what)
{
	if (p->panic)
		return error_node(p);
	if (at(p, TOK_IDENT) || at(p, TOK_RESERVED))
		return ident_from(p, advance(p));
	err_expected(p, what);
	return error_node(p);
}

/* ---- brace lists --------------------------------------------------------- */

/* Parses `{ elem (, | newline) elem ... }` with recovery per element. The
 * opening brace is the current token. */
static void brace_list(struct parser *p, struct vec *out, const char *what,
		       struct node *(*elem)(struct parser *))
{
	int saved_nl = p->nlskip, saved_nb = p->nobrace;
	uint32_t open = (uint32_t)(tok(p) - p->t);
	if (!expect(p, TOK_LBRACE, "'{'"))
		return;
	p->nlskip = 0;
	p->nobrace = 0;
	for (;;) {
		skip_nl(p);
		if (at(p, TOK_RBRACE) || at(p, TOK_EOF))
			break;
		uint32_t start = p->pos, base = p->nopen;
		struct node *x = elem(p);
		if (!p->panic) {
			vpush(out, x);
			if (at(p, TOK_COMMA)) {
				advance(p);
			} else if (!at(p, TOK_NEWLINE) && !at(p, TOK_RBRACE)) {
				char buf[128];
				err(p, cur_span(p), "expected ',' or end of line after %s, found %s",
				    what, describe(p, tok(p), buf, sizeof buf));
			}
		}
		if (p->panic) {
			sync(p, start, base, 1);
			accept(p, TOK_COMMA);
		}
	}
	if (at(p, TOK_EOF))
		err(p, p->t[open].sp, "'{' is never closed");
	else
		advance(p);
	p->nlskip = saved_nl;
	p->nobrace = saved_nb;
}

/* ---- attributes ---------------------------------------------------------- */

static void call_args(struct parser *p, struct vec *out, enum tok_kind close);

static struct node *parse_attrs(struct parser *p)
{
	struct vec v = {0};
	span sp = cur_span(p);
	while (at(p, TOK_HASH) && !p->panic) {
		advance(p);
		if (!expect(p, TOK_LBRACKET, "'[' after '#'"))
			break;
		int saved = p->nlskip;
		p->nlskip = 1;
		push_open(p, p->pos - 1);
		struct node *a = mk(p, N_ATTR, cur_span(p));
		/* #[comptime] (docs/comptime.md §7): the keyword as a name. */
		struct node *name = at(p, TOK_KW_COMPTIME) ? ident_from(p, advance(p))
			: parse_name(p, "attribute name");
		a->name = name->name;
		a->nsp = name->sp;
		if (at(p, TOK_LPAREN)) {
			struct vec args = {0};
			advance(p);
			call_args(p, &args, TOK_RPAREN);
			set_list(p, a, &args);
		}
		expect(p, TOK_RBRACKET, "']' to close the attribute");
		pop_open(p);
		p->nlskip = saved;
		a->sp = join(a->sp, prev_span(p));
		vpush(&v, a);
		skip_nl(p);
	}
	if (!v.n)
		return NULL;
	struct node *x = mk(p, N_ATTR, sp);
	set_list(p, x, &v);
	return x;
}

/* ---- types --------------------------------------------------------------- */

/* Consumes one `>` closing a generic argument list, splitting `>>`, `>=`,
 * `>>=` and `>..` in place. */
static int expect_gt(struct parser *p)
{
	struct token *t = tok(p);
	enum tok_kind rest;
	switch (t->kind) {
	case TOK_GT: advance(p); return 1;
	case TOK_SHR: rest = TOK_GT; break;
	case TOK_GT_EQ: rest = TOK_EQ; break;
	case TOK_SHR_EQ: rest = TOK_GT_EQ; break;
	case TOK_GROW: rest = TOK_DOTDOT; break;
	default:
		if (!check_unclosed_sep(p))
			err_expected(p, "'>' to close the generic arguments");
		return 0;
	}
	t->kind = rest;
	t->sp.start++;
	return 1;
}

static int starts_type(enum tok_kind k)
{
	switch (k) {
	case TOK_IDENT: case TOK_LBRACKET: case TOK_AMP: case TOK_AND_AND:
	case TOK_QUESTION_AMP: case TOK_AMP_LT: case TOK_LPAREN: case TOK_KW_FN:
	case TOK_QUESTION: case TOK_KW_TYPE: case TOK_KW_SHARED: case TOK_KW_SELF:
		return 1;
	default:
		return 0;
	}
}

/* A generic or type-function argument: a type, or a constant expression
 * when it starts like one (q<8, 8>, Pool(Node, 64)). */
static struct node *parse_type_arg(struct parser *p)
{
	switch (kind(p)) {
	case TOK_INT: case TOK_DECIMAL: case TOK_STRING: case TOK_BYTE: case TOK_BYTES:
	case TOK_MINUS: case TOK_KW_TRUE: case TOK_KW_FALSE: case TOK_KW_COMPTIME:
		/* Above comparisons, so a closing '>' is not an operator. */
		return parse_bin(p, P_ADD);
	default:
		return parse_type(p);
	}
}

/* `<` args `>` after base; the `<` is current. */
static struct node *parse_type_args(struct parser *p, struct node *base)
{
	struct node *x = mk(p, N_INST, base->sp);
	struct vec v = {0};
	int saved = p->nlskip, saved_nb = p->nobrace;
	x->a = base;
	push_open(p, (uint32_t)(tok(p) - p->t));
	advance(p);
	p->nlskip = 1;
	p->nobrace = 0;
	while (!p->panic && !at(p, TOK_GT) && !at(p, TOK_SHR) && !at(p, TOK_GT_EQ) &&
	       !at(p, TOK_SHR_EQ) && !at(p, TOK_GROW)) {
		vpush(&v, parse_type_arg(p));
		if (!accept(p, TOK_COMMA))
			break;
	}
	if (!p->panic)
		expect_gt(p);
	pop_open(p);
	p->nlskip = saved;
	p->nobrace = saved_nb;
	set_list(p, x, &v);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

/* A parenthesised, comma-separated list; the open token is current. */
static void paren_list(struct parser *p, struct vec *out, enum tok_kind close,
		       struct node *(*elem)(struct parser *), const char *what)
{
	int saved = p->nlskip, saved_nb = p->nobrace;
	push_open(p, (uint32_t)(tok(p) - p->t));
	advance(p);
	p->nlskip = 1;
	p->nobrace = 0;
	while (!p->panic && !at(p, close)) {
		if (check_unclosed(p))
			break;
		vpush(out, elem(p));
		if (p->panic || accept(p, TOK_COMMA))
			continue;
		if (!at(p, close) && !check_unclosed_sep(p)) {
			char buf[128];
			err(p, cur_span(p), "expected ',' or '%s' in %s, found %s",
			    tok_spelling(close), what, describe(p, tok(p), buf, sizeof buf));
		}
		break;
	}
	if (!p->panic)
		advance(p);
	pop_open(p);
	p->nlskip = saved;
	p->nobrace = saved_nb;
}

/* A field name, or a range of them (pb0..pb5); the range's last name is
 * kept in f->b until expand_ranges() replaces f by one field per name. */
static void field_names(struct parser *p, struct node *f, const char *what)
{
	struct node *n = parse_name(p, what);
	f->name = n->name;
	f->nsp = n->sp;
	if (!p->panic && accept(p, TOK_DOTDOT))
		f->b = parse_name(p, "the last name of the field range");
}

static struct node *parse_bits_field(struct parser *p)
{
	struct node *f = mk(p, N_FIELD, cur_span(p));
	field_names(p, f, "bit field name");
	expect(p, TOK_COLON, "':' and a width");
	f->a = parse_expr(p);
	f->sp = join(f->sp, prev_span(p));
	return f;
}

/* Splits a name into its prefix and trailing decimal number; returns the
 * number's digit count (0 if there is none). */
static size_t trailing_number(const char *s, size_t *prefix, unsigned long *num)
{
	size_t n = strlen(s), i = n;
	while (i > 0 && s[i - 1] >= '0' && s[i - 1] <= '9')
		i--;
	*prefix = i;
	*num = n - i && n - i < 9 ? strtoul(s + i, NULL, 10) : 0;
	return n - i < 9 ? n - i : 0;
}

/* Replaces every range field (pb0..pb5: 1) by one field per name, each
 * with the range's width (or access kind): pb0: 1, pb1: 1, ... pb5: 1.
 * The names must differ only in a trailing number that counts up. */
static void expand_ranges(struct parser *p, struct vec *v)
{
	struct vec out = {0};
	for (uint32_t i = 0; i < v->n; i++) {
		struct node *f = v->v[i];
		if (!f->b || f->b->kind != N_IDENT) {
			f->b = NULL;
			vpush(&out, f);
			continue;
		}
		size_t pa, pb, da, db;
		unsigned long lo, hi;
		da = trailing_number(f->name, &pa, &lo);
		db = trailing_number(f->b->name, &pb, &hi);
		span sp = join(f->nsp, f->b->sp);
		if (!da || !db || pa != pb || strncmp(f->name, f->b->name, pa) != 0) {
			soft(p, sp, "a field range names fields that differ only in a trailing "
			     "number, as in pb0..pb5");
			f->b = NULL;
			vpush(&out, f);
			continue;
		}
		if (hi <= lo || hi - lo >= 64) {
			soft(p, sp, "a field range counts up, by at most 64 fields: %s..%s", f->name,
			     f->b->name);
			f->b = NULL;
			vpush(&out, f);
			continue;
		}
		/* A leading zero (a00..a07) keeps the first name's digit count. */
		int pad = f->name[pa] == '0' && da > 1 ? (int)da : 0;
		for (unsigned long k = lo; k <= hi; k++) {
			char buf[160];
			snprintf(buf, sizeof buf, "%.*s%0*lu", (int)pa, f->name, pad, k);
			struct node *g = mk(p, N_FIELD, f->sp);
			g->flags = f->flags;
			g->name = intern_cstr(p->names, buf);
			g->nsp = sp;
			g->a = f->a;
			vpush(&out, g);
		}
	}
	*v = out;
}

/* Is the identifier at the current position a memory space, as in
 * `&flash T`? It is when another type follows on the same line. */
static int space_follows(struct parser *p)
{
	uint32_t i = (uint32_t)(tok(p) - p->t);
	/* &Pool(Node, 16) is a type function's result, not a space before a
	 * tuple type (&ram (u8, u16)): the '(' touches the name. */
	if (p->t[i].kind == TOK_IDENT && p->t[i + 1].kind == TOK_LPAREN &&
	    p->t[i].sp.end == p->t[i + 1].sp.start)
		return 0;
	return p->t[i].kind == TOK_IDENT && starts_type(p->t[i + 1].kind);
}

static struct node *parse_ref_type(struct parser *p)
{
	struct token *t = tok(p);
	struct node *x = mk(p, N_TY_REF, t->sp);
	int link = 0;

	if (t->kind == TOK_AND_AND) {       /* &&T: split */
		t->kind = TOK_AMP;
		t->sp.start++;
	} else if (t->kind == TOK_QUESTION_AMP) {
		x->flags |= NF_OPT;
		advance(p);
		link = accept(p, TOK_LT);
	} else if (t->kind == TOK_AMP_LT) {
		advance(p);
		link = 1;
	} else {
		advance(p);
	}
	if (link) {
		int saved = p->nlskip;
		p->nlskip = 1;
		push_open(p, p->pos - 1);
		x->c = parse_type(p);
		if (accept(p, TOK_KW_IN))
			x->d = parse_name(p, "pool name after 'in'");
		if (!p->panic)
			expect_gt(p);
		pop_open(p);
		p->nlskip = saved;
	} else {
		if (accept(p, TOK_KW_MUT))
			x->flags |= NF_MUT;
		if (space_follows(p))
			x->b = ident_from(p, advance(p));
	}
	x->a = parse_type(p);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

static struct node *parse_type_inner(struct parser *p)
{
	struct token *t = tok(p);
	struct node *x;

	switch (t->kind) {
	case TOK_AMP: case TOK_AND_AND: case TOK_QUESTION_AMP: case TOK_AMP_LT:
		return parse_ref_type(p);
	case TOK_QUESTION:
		advance(p);
		x = mk(p, N_TY_OPT, t->sp);
		x->a = parse_type(p);
		x->sp = join(x->sp, prev_span(p));
		return x;
	case TOK_STAR:   /* *T, *mut T: a raw pointer of C (docs/cabi.md §2) */
		advance(p);
		x = mk(p, N_TY_PTR, t->sp);
		if (accept(p, TOK_KW_MUT))
			x->flags |= NF_MUT;
		x->a = parse_type(p);
		x->sp = join(x->sp, prev_span(p));
		return x;
	case TOK_KW_SHARED:
		advance(p);
		x = mk(p, N_TY_SHARED, t->sp);
		x->a = parse_type(p);
		x->sp = join(x->sp, prev_span(p));
		return x;
	case TOK_LBRACKET: {
		int saved = p->nlskip, saved_nb = p->nobrace;
		x = mk(p, N_TY_ARRAY, t->sp);
		push_open(p, (uint32_t)(t - p->t));
		advance(p);
		p->nlskip = 1;
		p->nobrace = 0;
		x->a = parse_type(p);
		if (accept(p, TOK_SEMI)) {
			if (accept(p, TOK_DOTDOT)) {
				x->op = TOK_DOTDOT;
				x->b = parse_bin(p, P_OR);
			} else if (accept(p, TOK_GROW)) {
				x->op = TOK_GROW;
			} else if (accept(p, TOK_GROW_SHRINK)) {
				x->op = TOK_GROW_SHRINK;
			} else {
				x->op = TOK_SEMI;
				x->b = parse_bin(p, P_OR);
			}
		}
		if (!p->panic && !accept(p, TOK_RBRACKET) && !check_unclosed_sep(p))
			err_expected(p, "']' to close the array type");
		pop_open(p);
		p->nlskip = saved;
		p->nobrace = saved_nb;
		x->sp = join(x->sp, prev_span(p));
		return x;
	}
	case TOK_LPAREN: {
		struct vec v = {0};
		x = mk(p, N_TY_TUPLE, t->sp);
		paren_list(p, &v, TOK_RPAREN, parse_type, "a tuple type");
		set_list(p, x, &v);
		x->sp = join(x->sp, prev_span(p));
		return x;
	}
	case TOK_KW_ASYNC:   /* async fn(…): an async fn's value (docs/threads.md §5) */
	case TOK_KW_FN: {
		struct vec v = {0};
		int is_async = t->kind == TOK_KW_ASYNC;
		advance(p);
		if (is_async && !expect(p, TOK_KW_FN, "'fn' after 'async' in a type"))
			return error_node(p);
		x = mk(p, N_TY_FN, t->sp);
		if (is_async)
			x->flags |= NF_ASYNC;
		if (at(p, TOK_LPAREN))
			paren_list(p, &v, TOK_RPAREN, parse_type, "a function type");
		else
			err_expected(p, "'(' after 'fn'");
		set_list(p, x, &v);
		if (accept(p, TOK_ARROW))
			x->a = parse_type(p);
		x->sp = join(x->sp, prev_span(p));
		return x;
	}
	case TOK_KW_TYPE: case TOK_KW_SELF:
		advance(p);
		x = mk(p, N_IDENT, t->sp);
		x->name = intern_tok(p, t);
		return x;
	case TOK_IDENT: case TOK_RESERVED:
		break;
	default:
		if (!check_unclosed(p))
			err_expected(p, "a type");
		return error_node(p);
	}

	/* bits(u8) { ready: 1, mode: 2, _: 5 } */
	if (t->sp.end - t->sp.start == 4 && memcmp(p->src + t->sp.start, "bits", 4) == 0 &&
	    kind_next(p) == TOK_LPAREN) {
		struct vec v = {0};
		advance(p);
		x = mk(p, N_TY_BITS, t->sp);
		int saved = p->nlskip;
		p->nlskip = 1;
		push_open(p, (uint32_t)(tok(p) - p->t));
		advance(p);
		x->a = parse_type(p);
		expect(p, TOK_RPAREN, "')' after the bits base type");
		pop_open(p);
		p->nlskip = saved;
		if (!p->panic)
			brace_list(p, &v, "a bit field", parse_bits_field);
		expand_ranges(p, &v);
		set_list(p, x, &v);
		x->sp = join(x->sp, prev_span(p));
		return x;
	}

	x = ident_from(p, advance(p));
	while (at(p, TOK_DOT) && !p->panic) {
		advance(p);
		struct node *m = mk(p, N_MEMBER, x->sp);
		m->a = x;
		struct node *mn = parse_name(p, "name after '.'");
		m->name = mn->name;
		m->nsp = mn->sp;
		m->sp = join(m->sp, prev_span(p));
		x = m;
	}
	if (at(p, TOK_LT)) {
		x = parse_type_args(p, x);
	} else if (at(p, TOK_LPAREN)) {
		struct vec v = {0};
		struct node *c = mk(p, N_CALL, x->sp);
		c->a = x;
		paren_list(p, &v, TOK_RPAREN, parse_type_arg, "type arguments");
		set_list(p, c, &v);
		c->sp = join(c->sp, prev_span(p));
		x = c;
	}
	return x;
}

static struct node *parse_type(struct parser *p)
{
	if (p->panic || !deeper(p)) {
		p->depth--;
		return error_node(p);
	}
	struct node *x = parse_type_inner(p);
	/* Shape.. is the variable mode of a tagged union. */
	if (!p->panic && at(p, TOK_DOTDOT)) {
		struct node *v = mk(p, N_TY_VARMODE, x->sp);
		advance(p);
		v->a = x;
		v->sp = join(v->sp, prev_span(p));
		x = v;
	}
	p->depth--;
	return x;
}

/* ---- generics and parameters --------------------------------------------- */

static struct node *parse_generic(struct parser *p)
{
	struct node *g = mk(p, N_GENERIC, cur_span(p));
	struct node *n = parse_name(p, "generic parameter name");
	g->name = n->name;
	g->nsp = n->sp;
	if (accept(p, TOK_COLON))
		g->a = parse_type(p);
	g->sp = join(g->sp, prev_span(p));
	return g;
}

static struct node *parse_generics(struct parser *p)
{
	struct node *x = mk(p, N_GENERICS, cur_span(p));
	struct vec v = {0};
	int saved = p->nlskip;
	push_open(p, (uint32_t)(tok(p) - p->t));
	advance(p);
	p->nlskip = 1;
	while (!p->panic && !at(p, TOK_GT) && !at(p, TOK_SHR) && !at(p, TOK_GT_EQ)) {
		vpush(&v, parse_generic(p));
		if (!accept(p, TOK_COMMA))
			break;
	}
	if (!p->panic)
		expect_gt(p);
	pop_open(p);
	p->nlskip = saved;
	set_list(p, x, &v);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

static struct node *parse_param(struct parser *p)
{
	struct node *x = mk(p, N_PARAM, cur_span(p));
	if (accept(p, TOK_KW_VAR))
		x->flags |= NF_VAR;
	if (at(p, TOK_AMP) && (kind_next(p) == TOK_KW_SELF || kind_next(p) == TOK_KW_MUT)) {
		advance(p);
		x->flags |= NF_SELF | NF_REF;
		if (accept(p, TOK_KW_MUT))
			x->flags |= NF_MUT;
	}
	if (at(p, TOK_KW_SELF)) {
		x->flags |= NF_SELF;
		x->nsp = cur_span(p);
		x->name = intern_tok(p, advance(p));
		x->sp = join(x->sp, prev_span(p));
		return x;
	}
	if (x->flags & NF_SELF) {
		err_expected(p, "'self'");
		return x;
	}
	struct node *name = parse_name(p, "parameter name");
	x->name = name->name;
	x->nsp = name->sp;
	if (accept(p, TOK_COLON)) {
		x->a = parse_type(p);
		/* A default value (docs/exec.md §2): pcint.enable(btn) leaves out
		 * `edge = change`. */
		if (!p->panic && accept(p, TOK_EQ))
			x->b = parse_expr(p);
	} else if (!p->panic && (at(p, TOK_COMMA) || at(p, TOK_RPAREN))) {
		soft(p, name->sp, "parameter '%s' has no type; write '%s: T'", x->name, x->name);
	} else {
		err_expected(p, "':' and a parameter type");
	}
	x->sp = join(x->sp, prev_span(p));
	return x;
}

/* The rest of a fn literal or local fn (docs/concept.md, function values):
 * `(params) -> R { body }` from the '(', into x, a TRAILING with op
 * TOK_KW_FN. */
static struct node *fn_lit_rest(struct parser *p, struct node *x)
{
	struct vec params = {0};
	paren_list(p, &params, TOK_RPAREN, parse_param, "the parameter list");
	set_list(p, x, &params);
	if (p->panic)
		return x;
	if (p->t[past_nl(p)].kind == TOK_ARROW) {
		p->pos = past_nl(p) + 1;
		skip_nl(p);
		x->b = parse_type(p);
	}
	if (!p->panic && p->t[past_nl(p)].kind == TOK_LBRACE) {
		p->pos = past_nl(p);
		x->a = parse_block(p);
	} else if (!p->panic) {
		err_expected(p, "'{' and the function body");
	}
	x->sp = join(x->sp, prev_span(p));
	return x;
}

/* fn(x: T) -> R { body }: a function literal. */
static struct node *parse_fn_lit(struct parser *p)
{
	struct node *x = mk(p, N_TRAILING, cur_span(p));
	x->op = TOK_KW_FN;
	advance(p);
	return fn_lit_rest(p, x);
}

/* ---- expressions --------------------------------------------------------- */

static int binary_prec(enum tok_kind k)
{
	switch (k) {
	case TOK_OR_OR: return P_OR;
	case TOK_AND_AND: return P_AND;
	case TOK_EQ_EQ: case TOK_BANG_EQ: case TOK_LT: case TOK_GT:
	case TOK_LT_EQ: case TOK_GT_EQ:
		return P_CMP;
	case TOK_PIPE: return P_BOR;
	case TOK_CARET: return P_BXOR;
	case TOK_AMP: return P_BAND;
	case TOK_SHL: case TOK_SHR: return P_SHIFT;
	case TOK_PLUS: case TOK_MINUS: case TOK_PLUS_WRAP: case TOK_MINUS_WRAP:
	case TOK_PLUS_TRY: case TOK_MINUS_TRY:
		return P_ADD;
	case TOK_STAR: case TOK_SLASH: case TOK_PERCENT: case TOK_STAR_WRAP:
	case TOK_STAR_TRY:
		return P_MUL;
	default:
		return 0;
	}
}

static int assign_op(enum tok_kind k)
{
	switch (k) {
	case TOK_EQ: case TOK_PLUS_EQ: case TOK_MINUS_EQ: case TOK_STAR_EQ:
	case TOK_SLASH_EQ: case TOK_PERCENT_EQ: case TOK_AMP_EQ: case TOK_PIPE_EQ:
	case TOK_CARET_EQ: case TOK_SHL_EQ: case TOK_SHR_EQ: case TOK_PLUS_WRAP_EQ:
	case TOK_MINUS_WRAP_EQ: case TOK_STAR_WRAP_EQ:
		return 1;
	default:
		return 0;
	}
}

static int starts_expr(enum tok_kind k)
{
	switch (k) {
	case TOK_IDENT: case TOK_RESERVED: case TOK_INT: case TOK_DECIMAL:
	case TOK_STRING: case TOK_BYTE: case TOK_BYTES: case TOK_KW_TRUE:
	case TOK_KW_FALSE: case TOK_KW_UNDEFINED: case TOK_KW_SELF: case TOK_KW_CORE:
	case TOK_LPAREN: case TOK_LBRACKET: case TOK_MINUS: case TOK_BANG:
	case TOK_TILDE: case TOK_AMP: case TOK_AND_AND: case TOK_KW_AWAIT:
	case TOK_KW_COMPTIME: case TOK_KW_SPAWN: case TOK_KW_IF: case TOK_KW_MATCH:
	case TOK_KW_LOOP: case TOK_KW_SELECT: case TOK_DOTDOT:
		return 1;
	default:
		return 0;
	}
}

static void call_arg_elem(struct parser *p, struct vec *out)
{
	if (at(p, TOK_IDENT) && kind_next(p) == TOK_EQ) {
		struct token *t = advance(p);
		struct node *x = mk(p, N_NAMED_ARG, t->sp);
		x->name = intern_tok(p, t);
		advance(p);
		x->a = parse_expr(p);
		x->sp = join(x->sp, prev_span(p));
		vpush(out, x);
	} else {
		vpush(out, parse_expr(p));
	}
}

/* Call arguments after the open token, through the closing one. */
static void call_args(struct parser *p, struct vec *out, enum tok_kind close)
{
	int saved = p->nlskip, saved_nb = p->nobrace;
	push_open(p, p->pos - 1);
	p->nlskip = 1;
	p->nobrace = 0;
	while (!p->panic && !at(p, close)) {
		if (check_unclosed(p))
			break;
		call_arg_elem(p, out);
		if (p->panic || accept(p, TOK_COMMA))
			continue;
		if (!at(p, close) && !check_unclosed_sep(p)) {
			char buf[128];
			err(p, cur_span(p), "expected ',' or '%s' between arguments, found %s",
			    tok_spelling(close), describe(p, tok(p), buf, sizeof buf));
		}
		break;
	}
	if (!p->panic)
		advance(p);
	pop_open(p);
	p->nlskip = saved;
	p->nobrace = saved_nb;
}

static struct node *block_rest(struct parser *p, uint32_t open);

/* `{ a, b => stmts }` or `{ stmts }` after a call. */
static struct node *parse_trailing(struct parser *p)
{
	struct node *x = mk(p, N_TRAILING, cur_span(p));
	struct vec params = {0};
	uint32_t open = (uint32_t)(tok(p) - p->t);
	uint32_t i = open + 1, j;
	while (p->t[i].kind == TOK_NEWLINE)
		i++;
	for (j = i; p->t[j].kind == TOK_IDENT && p->t[j + 1].kind == TOK_COMMA; j += 2)
		;
	if (p->t[j].kind == TOK_IDENT && p->t[j + 1].kind == TOK_FAT_ARROW) {
		for (uint32_t k = i; k <= j; k += 2)
			vpush(&params, ident_from(p, &p->t[k]));
		p->pos = j + 2;
	} else {
		p->pos = open + 1;
	}
	x->a = block_rest(p, open);
	set_list(p, x, &params);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

static int upper_initial(const char *s) { return s && *s >= 'A' && *s <= 'Z'; }

/* After `name {`: is it a struct literal (rather than a trailing block)? */
static int struct_lit_follows(struct parser *p, const struct node *callee)
{
	if (callee->kind != N_IDENT && callee->kind != N_MEMBER && callee->kind != N_INST)
		return 0;
	uint32_t i = (uint32_t)(tok(p) - p->t) + 1;
	while (p->t[i].kind == TOK_NEWLINE)
		i++;
	enum tok_kind k = p->t[i].kind;
	if (k == TOK_RBRACE) {
		const struct node *last = callee->kind == N_INST ? callee->a : callee;
		return upper_initial(last->name);
	}
	if (k == TOK_AT)
		return 1;
	/* Name { ..base }: a struct update (docs/concept.md), only after a
	 * type's name, so that a block of a trailing call never reads so */
	if (k == TOK_DOTDOT) {
		const struct node *last = callee->kind == N_INST ? callee->a : callee;
		return upper_initial(last->name);
	}
	return (k == TOK_IDENT || k == TOK_INT) && p->t[i + 1].kind == TOK_COLON;
}

static struct node *parse_field_init(struct parser *p)
{
	if (at(p, TOK_DOTDOT)) {  /* ..base: the fields not written come from base */
		struct node *r = mk(p, N_REST, cur_span(p));
		advance(p);
		r->a = parse_expr(p);
		r->sp = join(r->sp, prev_span(p));
		return r;
	}
	struct node *f = mk(p, N_FIELD_INIT, cur_span(p));
	if (accept(p, TOK_AT))
		f->flags |= NF_AT;
	if (at(p, TOK_INT)) {
		f->nsp = cur_span(p);
		f->name = intern_tok(p, advance(p));
	} else {
		struct node *n = parse_name(p, "field name");
		f->name = n->name;
		f->nsp = n->sp;
	}
	expect(p, TOK_COLON, "':' after the field name");
	if (!p->panic)
		skip_nl(p);
	f->a = parse_expr(p);
	f->sp = join(f->sp, prev_span(p));
	return f;
}

/* Does `<` here open generic arguments of a call (`qget<Job>()`), of an
 * associated function (`simd<u8, 16>.splat(0)`) or close a type function's
 * body (`{ simd<T, N> }`, docs/simd.md §2.2)? Scans ahead for a matching
 * `>` over type-like tokens followed by `(`, `.` or `}`, none of which can
 * follow a comparison's right operand. */
/* lit: the name is a type's (an upper-case initial), so `Name<…> {` may
 * be a literal of a generic struct with its arguments written out. */
static int generic_call_follows(struct parser *p, int lit)
{
	uint32_t i = (uint32_t)(tok(p) - p->t);
	int depth = 0, brackets = 0;
	for (uint32_t steps = 0; steps < 64 && i < p->n; steps++, i++) {
		switch (p->t[i].kind) {
		case TOK_LT: case TOK_AMP_LT: depth++; break;
		case TOK_GT: depth--; break;
		case TOK_SHR: depth -= 2; break;
		case TOK_LBRACKET: brackets++; break;
		case TOK_RBRACKET: if (--brackets < 0) return 0; break;
		case TOK_GROW: case TOK_GROW_SHRINK:
			if (!brackets) return 0;
			break;
		case TOK_IDENT: case TOK_INT: case TOK_COMMA: case TOK_DOT: case TOK_SEMI:
		case TOK_AMP: case TOK_QUESTION_AMP: case TOK_QUESTION: case TOK_KW_MUT:
		case TOK_DOTDOT: case TOK_KW_IN: case TOK_KW_FN: case TOK_ARROW:
		case TOK_KW_TYPE: case TOK_KW_SHARED: case TOK_LPAREN: case TOK_RPAREN:
		case TOK_NEWLINE:
			break;
		default:
			return 0;
		}
		if (depth == 0)
			return p->t[i + 1].kind == TOK_LPAREN || p->t[i + 1].kind == TOK_DOT ||
			       p->t[i + 1].kind == TOK_RBRACE ||
			       (lit && p->t[i + 1].kind == TOK_LBRACE);
		if (depth < 0)
			return 0;
	}
	return 0;
}

enum { PF_FULL, PF_NO_TRY, PF_ONE_CALL };

/* Postfix chains and binary operators build left-deep trees in a loop:
 * each link counts as one level of nesting, so the tree every later pass
 * recurses over stays within MAX_DEPTH however long the chain is. */
static struct node *parse_postfix_chain(struct parser *p, struct node *x, int mode);

static struct node *parse_postfix(struct parser *p, struct node *x, int mode)
{
	int saved = p->depth;
	x = parse_postfix_chain(p, x, mode);
	p->depth = saved;
	return x;
}

static struct node *parse_postfix_chain(struct parser *p, struct node *x, int mode)
{
	for (int link = 0;; link = 1) {
		if (p->panic || (link && !deeper(p)))
			return x;
		struct token *t = tok(p);
		switch (t->kind) {
		case TOK_LPAREN: {
			struct node *c = mk(p, N_CALL, x->sp);
			struct vec v = {0};
			c->a = x;
			advance(p);
			call_args(p, &v, TOK_RPAREN);
			set_list(p, c, &v);
			c->sp = join(c->sp, prev_span(p));
			if (at(p, TOK_LBRACE) && !p->nobrace && !p->panic)
				c->b = parse_trailing(p);
			x = c;
			if (mode == PF_ONE_CALL)
				return x;
			continue;
		}
		case TOK_LBRACKET: {
			struct node *ix = mk(p, N_INDEX, x->sp);
			int saved = p->nlskip, saved_nb = p->nobrace;
			ix->a = x;
			push_open(p, (uint32_t)(t - p->t));
			advance(p);
			p->nlskip = 1;
			p->nobrace = 0;
			ix->b = parse_expr(p);
			if (!p->panic && !accept(p, TOK_RBRACKET) && !check_unclosed_sep(p))
				err_expected(p, "']' after the index");
			pop_open(p);
			p->nlskip = saved;
			p->nobrace = saved_nb;
			ix->sp = join(ix->sp, prev_span(p));
			x = ix;
			continue;
		}
		case TOK_DOT: {
			advance(p);
			skip_nl(p);
			struct token *m = tok(p);
			if (m->kind == TOK_KW_AWAIT) {
				struct node *u = mk(p, N_UNARY, x->sp);
				advance(p);
				u->op = TOK_KW_AWAIT;
				u->flags |= NF_POSTFIX;
				u->a = x;
				u->sp = join(u->sp, prev_span(p));
				x = u;
				continue;
			}
			/* Field names may be keywords (.as(), .type) or tuple
			 * indices (pair.0). */
			if (m->kind != TOK_IDENT && m->kind != TOK_INT &&
			    !(m->kind >= TOK_KW_AFFINE && m->kind <= TOK_KW_WHILE) &&
			    m->kind != TOK_RESERVED) {
				err_expected(p, "a field or method name after '.'");
				return x;
			}
			struct node *mem = mk(p, N_MEMBER, x->sp);
			advance(p);
			mem->a = x;
			mem->name = intern_tok(p, m);
			mem->nsp = m->sp;
			mem->sp = join(mem->sp, m->sp);
			x = mem;
			continue;
		}
		case TOK_QUESTION: case TOK_QUESTION_AMP: {
			if (mode == PF_NO_TRY)
				return x;
			struct node *q = mk(p, N_TRY, x->sp);
			q->a = x;
			if (t->kind == TOK_QUESTION_AMP) {  /* x?&y is x? & y */
				t->kind = TOK_AMP;
				t->sp.start++;
				q->sp.end = t->sp.start;
				x = q;
				continue;
			}
			advance(p);
			q->sp = join(q->sp, prev_span(p));
			x = q;
			enum tok_kind k = kind(p);
			if (k == TOK_IDENT || k == TOK_INT || k == TOK_DECIMAL || k == TOK_STRING ||
			    k == TOK_LPAREN || k == TOK_KW_TRUE || k == TOK_KW_FALSE) {
				err(p, t->sp, "Gyr has no '?:' operator; write 'if c { a } else { b }'");
				return x;
			}
			continue;
		}
		case TOK_LT:
			if ((x->kind == N_IDENT || x->kind == N_MEMBER) &&
			    generic_call_follows(p, upper_initial(x->name) && !p->nobrace)) {
				x = parse_type_args(p, x);
				continue;
			}
			return x;
		case TOK_LBRACE:
			if (p->nobrace)
				return x;
			if (struct_lit_follows(p, x)) {
				struct node *s = mk(p, N_STRUCT_LIT, x->sp);
				struct vec v = {0};
				s->a = x;
				brace_list(p, &v, "a field", parse_field_init);
				set_list(p, s, &v);
				s->sp = join(s->sp, prev_span(p));
				for (uint32_t f = 0; f + 1 < s->n; f++)
					if (s->list[f]->kind == N_REST)
						err(p, s->list[f]->sp, "'..base' comes last in a struct literal, "
						    "after the fields written out");
				x = s;
				continue;
			}
			if (x->kind == N_IDENT || x->kind == N_MEMBER || x->kind == N_INST) {
				struct node *c = mk(p, N_CALL, x->sp);
				c->a = x;
				c->flags |= NF_NOPAREN;
				c->b = parse_trailing(p);
				c->sp = join(c->sp, prev_span(p));
				x = c;
				continue;
			}
			return x;
		default:
			return x;
		}
	}
}

static struct node *literal(struct parser *p, enum node_kind k)
{
	struct token *t = advance(p);
	struct node *x = mk(p, k, t->sp);
	if (k == N_BOOL)
		x->op = (uint16_t)t->kind;
	return x;
}

/* `(` ... `)`: unit, parenthesised expression or tuple. */
static struct node *parse_paren(struct parser *p)
{
	struct node *x = mk(p, N_TUPLE, cur_span(p));
	struct vec v = {0};
	int saved = p->nlskip, saved_nb = p->nobrace, comma = 0;
	push_open(p, (uint32_t)(tok(p) - p->t));
	advance(p);
	p->nlskip = 1;
	p->nobrace = 0;
	while (!p->panic && !at(p, TOK_RPAREN)) {
		if (check_unclosed(p))
			break;
		vpush(&v, parse_expr(p));
		if (p->panic)
			break;
		if (accept(p, TOK_COMMA)) {
			comma = 1;
			continue;
		}
		if (!at(p, TOK_RPAREN) && !check_unclosed_sep(p)) {
			char buf[128];
			err(p, cur_span(p), "expected ',' or ')', found %s",
			    describe(p, tok(p), buf, sizeof buf));
		}
		break;
	}
	if (!p->panic)
		advance(p);
	pop_open(p);
	p->nlskip = saved;
	p->nobrace = saved_nb;
	x->sp = join(x->sp, prev_span(p));
	if (v.n == 1 && !comma) {
		x->kind = N_PAREN;
		x->a = v.v[0];
		return x;
	}
	set_list(p, x, &v);
	return x;
}

static struct node *parse_array(struct parser *p)
{
	struct node *x = mk(p, N_ARRAY, cur_span(p));
	struct vec v = {0};
	int saved = p->nlskip, saved_nb = p->nobrace;
	push_open(p, (uint32_t)(tok(p) - p->t));
	advance(p);
	p->nlskip = 1;
	p->nobrace = 0;
	while (!p->panic && !at(p, TOK_RBRACKET)) {
		if (check_unclosed(p))
			break;
		vpush(&v, parse_expr(p));
		if (p->panic)
			break;
		if (v.n == 1 && accept(p, TOK_SEMI)) {
			x->kind = N_ARRAY_REPEAT;
			x->a = v.v[0];
			x->b = parse_expr(p);
			v.n = 0;
			break;
		}
		if (accept(p, TOK_COMMA))
			continue;
		if (!at(p, TOK_RBRACKET) && !check_unclosed_sep(p)) {
			char buf[128];
			err(p, cur_span(p), "expected ',' or ']', found %s",
			    describe(p, tok(p), buf, sizeof buf));
		}
		break;
	}
	if (!p->panic && !accept(p, TOK_RBRACKET) && !check_unclosed_sep(p))
		err_expected(p, "']'");
	pop_open(p);
	p->nlskip = saved;
	p->nobrace = saved_nb;
	set_list(p, x, &v);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

static int value_follows(struct parser *p)
{
	return !p->panic && starts_expr(kind(p)) && kind(p) != TOK_NEWLINE;
}

static struct node *parse_match(struct parser *p);
static struct node *parse_select(struct parser *p);

static struct node *parse_primary(struct parser *p)
{
	struct token *t = tok(p);
	struct node *x;

	switch (t->kind) {
	case TOK_IDENT: case TOK_RESERVED:
		return ident_from(p, advance(p));
	case TOK_KW_CORE:     /* core.lp, outside a core block */
		return ident_from(p, advance(p));
	case TOK_KW_SELF: return literal(p, N_SELF);
	case TOK_INT: {
		x = literal(p, N_INT);
		return x;
	}
	case TOK_DECIMAL: return literal(p, N_DECIMAL);
	case TOK_STRING: return literal(p, N_STRING);
	case TOK_BYTE: return literal(p, N_BYTE);
	case TOK_BYTES: return literal(p, N_BYTES);
	case TOK_KW_TRUE: case TOK_KW_FALSE: return literal(p, N_BOOL);
	case TOK_KW_UNDEFINED: return literal(p, N_UNDEFINED);
	case TOK_LPAREN: return parse_paren(p);
	case TOK_LBRACKET: return parse_array(p);
	case TOK_LBRACE: return parse_block(p);
	case TOK_KW_IF: return parse_if(p);
	case TOK_KW_MATCH: return parse_match(p);
	case TOK_KW_SELECT: return parse_select(p);
	case TOK_KW_LOOP:
		advance(p);
		x = mk(p, N_LOOP, t->sp);
		x->a = parse_block(p);
		x->sp = join(x->sp, prev_span(p));
		return x;
	case TOK_KW_RETURN:
		advance(p);
		x = mk(p, N_RETURN, t->sp);
		if (value_follows(p))
			x->a = parse_expr(p);
		if (accept(p, TOK_KW_FROM))
			x->b = parse_expr(p);
		x->sp = join(x->sp, prev_span(p));
		return x;
	case TOK_KW_BREAK:
		advance(p);
		x = mk(p, N_BREAK, t->sp);
		if (value_follows(p))
			x->a = parse_expr(p);
		x->sp = join(x->sp, prev_span(p));
		return x;
	case TOK_KW_CONTINUE:
		advance(p);
		return mk(p, N_CONTINUE, t->sp);
	case TOK_KW_FN:
		if (kind_next(p) == TOK_LPAREN)
			return parse_fn_lit(p);
		if (!check_unclosed(p))
			err_expected(p, "an expression");
		return error_node(p);
	default:
		if (!check_unclosed(p))
			err_expected(p, "an expression");
		return error_node(p);
	}
}

/* Block-like expressions take no postfix operators: `if a {} else {}` on
 * a line ends there. */
static int block_like(const struct node *x)
{
	switch (x->kind) {
	case N_BLOCK: case N_IF: case N_MATCH: case N_LOOP: case N_SELECT:
	case N_RETURN: case N_BREAK: case N_CONTINUE:
		return 1;
	default:
		return 0;
	}
}

static struct node *parse_prefix(struct parser *p)
{
	if (p->panic)
		return error_node(p);
	if (!deeper(p)) {
		p->depth--;
		return error_node(p);
	}
	struct token *t = tok(p);
	struct node *x;

	switch (t->kind) {
	case TOK_MINUS: case TOK_BANG: case TOK_TILDE: case TOK_KW_COMPTIME:
		advance(p);
		skip_nl(p);
		x = mk(p, N_UNARY, t->sp);
		x->op = (uint16_t)t->kind;
		x->a = parse_prefix(p);
		break;
	case TOK_AND_AND:        /* &&x: split into two references */
		t->kind = TOK_AMP;
		t->sp.start++;
		x = mk(p, N_UNARY, (span){t->sp.file, t->sp.start - 1, t->sp.start});
		x->op = TOK_AMP;
		x->a = parse_prefix(p);
		break;
	case TOK_AMP:
		advance(p);
		x = mk(p, N_UNARY, t->sp);
		x->op = TOK_AMP;
		if (accept(p, TOK_KW_MUT))
			x->flags |= NF_MUT;
		skip_nl(p);
		x->a = parse_prefix(p);
		break;
	case TOK_KW_AWAIT:
		advance(p);
		skip_nl(p);
		x = mk(p, N_UNARY, t->sp);
		x->op = TOK_KW_AWAIT;
		if (at(p, TOK_KW_AWAIT) || at(p, TOK_KW_SPAWN) || at(p, TOK_KW_COMPTIME) ||
		    at(p, TOK_AMP) || at(p, TOK_MINUS) || at(p, TOK_BANG)) {
			x->a = parse_prefix(p);
		} else {
			struct node *e = parse_primary(p);
			x->a = block_like(e) ? e : parse_postfix(p, e, PF_NO_TRY);
		}
		/* await f()? is (await f())? */
		while (!p->panic && at(p, TOK_QUESTION)) {
			struct node *q = mk(p, N_TRY, x->sp);
			advance(p);
			x->sp = join(x->sp, prev_span(p));
			q->a = x;
			q->sp = join(q->sp, prev_span(p));
			x = q;
		}
		break;
	case TOK_KW_SPAWN: {
		advance(p);
		skip_nl(p);
		x = mk(p, N_SPAWN, t->sp);
		struct node *callee = parse_primary(p);
		x->a = parse_postfix(p, callee, PF_ONE_CALL);
		if (!p->panic && x->a->kind != N_CALL)
			err(p, x->a->sp, "'spawn' needs a call, as in 'spawn f(args)'");
		x->sp = join(x->sp, prev_span(p));
		/* spawn f(x).or_else { ... } applies to the spawn's result. */
		x = parse_postfix(p, x, PF_FULL);
		break;
	}
	case TOK_DOTDOT:
		advance(p);
		x = mk(p, N_RANGE, t->sp);
		x->b = parse_bin(p, P_OR);
		break;
	default: {
		struct node *e = parse_primary(p);
		x = block_like(e) ? e : parse_postfix(p, e, PF_FULL);
		break;
	}
	}
	x->sp = join(x->sp, prev_span(p));
	p->depth--;
	return x;
}

static struct node *parse_bin_chain(struct parser *p, int minprec);

static struct node *parse_bin(struct parser *p, int minprec)
{
	int saved = p->depth;
	struct node *x = parse_bin_chain(p, minprec);
	p->depth = saved;
	return x;
}

static struct node *parse_bin_chain(struct parser *p, int minprec)
{
	if (p->panic)
		return error_node(p);
	struct node *lhs = parse_prefix(p);

	for (int link = 0;; link = 1) {
		if (p->panic || (link && !deeper(p)))
			return lhs;
		struct token *t = tok(p);
		enum tok_kind k = t->kind;

		if (k == TOK_KW_AS && minprec <= P_CAST) {
			struct node *c = mk(p, N_CAST, lhs->sp);
			advance(p);
			skip_nl(p);
			c->a = lhs;
			c->b = parse_type(p);
			c->sp = join(c->sp, prev_span(p));
			lhs = c;
			continue;
		}
		if (k == TOK_DOTDOT && minprec <= P_RANGE) {
			struct node *r = mk(p, N_RANGE, lhs->sp);
			advance(p);
			r->a = lhs;
			if (value_follows(p) && !(p->nobrace && at(p, TOK_LBRACE)))
				r->b = parse_bin(p, P_OR);
			r->sp = join(r->sp, prev_span(p));
			return r;    /* ranges do not chain */
		}
		int prec = binary_prec(k);
		if (!prec || prec < minprec)
			return lhs;
		if ((k == TOK_PLUS || k == TOK_MINUS) && p->t[p->pos + 1].kind == k &&
		    p->t[p->pos + 1].sp.start == t->sp.end) {
			span sp = {t->sp.file, t->sp.start, t->sp.end + 1};
			soft(p, sp, "Gyr has no '%s%s' operator; write '%s= 1'",
			     tok_spelling(k), tok_spelling(k), tok_spelling(k));
			p->pos += 2;
			continue;
		}
		struct node *b = mk(p, N_BINARY, lhs->sp);
		advance(p);
		skip_nl(p);
		b->op = (uint16_t)k;
		b->a = lhs;
		b->b = parse_bin(p, prec + 1);
		b->sp = join(b->sp, prev_span(p));
		lhs = b;
	}
}

static struct node *parse_expr(struct parser *p)
{
	return parse_bin(p, P_RANGE);
}

/* At `{`: does a trailing block's parameter list (`a =>`, `a, b =>`) follow? */
static int trailing_params_follow(struct parser *p, int min)
{
	int n = 1;
	uint32_t i = (uint32_t)(tok(p) - p->t) + 1;
	while (p->t[i].kind == TOK_NEWLINE)
		i++;
	while (p->t[i].kind == TOK_IDENT && p->t[i + 1].kind == TOK_COMMA)
		i += 2, n++;
	return n >= min && p->t[i].kind == TOK_IDENT && p->t[i + 1].kind == TOK_FAT_ARROW;
}

/* An expression in the head of if/while/for/match, where `{` opens the
 * body. */
static struct node *parse_head_expr_m(struct parser *p, int min)
{
	int saved = p->nobrace;
	p->nobrace = 1;
	struct node *x = parse_expr(p);
	p->nobrace = saved;
	if (!p->panic && at(p, TOK_LBRACE) && trailing_params_follow(p, min) &&
	    (x->kind == N_CALL || x->kind == N_IDENT || x->kind == N_MEMBER || x->kind == N_INST)) {
		err(p, cur_span(p),
		    "a trailing block cannot follow a call in a condition; wrap the call in "
		    "parentheses: `(f(x) { a, b => ... })`");
		note_at(cur_span(p), "a '{' here opens the body of the statement, as in Rust");
	}
	return x;
}

static struct node *parse_head_expr(struct parser *p) { return parse_head_expr_m(p, 1); }

/* ---- patterns ------------------------------------------------------------ */

static struct node *parse_pattern1(struct parser *p);

static struct node *parse_rest_or_pattern(struct parser *p)
{
	if (at(p, TOK_DOTDOT)) {
		struct node *r = mk(p, N_REST, cur_span(p));
		advance(p);
		if (at(p, TOK_IDENT) && !p->panic) {
			r->name = intern_tok(p, advance(p));
			r->sp = join(r->sp, prev_span(p));
		}
		return r;
	}
	return parse_pattern(p);
}

static struct node *parse_field_pattern(struct parser *p)
{
	if (at(p, TOK_DOTDOT)) {
		struct node *r = mk(p, N_REST, cur_span(p));
		advance(p);
		return r;
	}
	struct node *f = mk(p, N_FIELD_INIT, cur_span(p));
	struct node *n = parse_name(p, "field name");
	f->name = n->name;
	f->nsp = n->sp;
	if (accept(p, TOK_COLON))
		f->a = parse_pattern(p);
	f->sp = join(f->sp, prev_span(p));
	return f;
}

static struct node *literal_pattern(struct parser *p)
{
	struct token *t = tok(p);
	struct node *x;
	if (t->kind == TOK_MINUS) {
		advance(p);
		x = mk(p, N_UNARY, t->sp);
		x->op = TOK_MINUS;
		if (at(p, TOK_INT))
			x->a = literal(p, N_INT);
		else if (at(p, TOK_DECIMAL))
			x->a = literal(p, N_DECIMAL);
		else
			err_expected(p, "a number after '-' in a pattern");
		x->sp = join(x->sp, prev_span(p));
		return x;
	}
	switch (t->kind) {
	case TOK_INT: return literal(p, N_INT);
	case TOK_DECIMAL: return literal(p, N_DECIMAL);
	case TOK_STRING: return literal(p, N_STRING);
	case TOK_BYTE: return literal(p, N_BYTE);
	case TOK_BYTES: return literal(p, N_BYTES);
	default: return literal(p, N_BOOL);
	}
}

static struct node *parse_pattern1(struct parser *p)
{
	struct token *t = tok(p);
	struct node *x;

	switch (t->kind) {
	case TOK_INT: case TOK_DECIMAL: case TOK_STRING: case TOK_BYTE: case TOK_BYTES:
	case TOK_MINUS: case TOK_KW_TRUE: case TOK_KW_FALSE:
		x = literal_pattern(p);
		if (at(p, TOK_DOTDOT) && !p->panic) {
			struct node *r = mk(p, N_RANGE, x->sp);
			advance(p);
			r->a = x;
			r->b = literal_pattern(p);
			r->sp = join(r->sp, prev_span(p));
			x = r;
		}
		return x;
	case TOK_LPAREN: {
		struct vec v = {0};
		int comma = 0, saved = p->nlskip;
		x = mk(p, N_TUPLE, t->sp);
		push_open(p, (uint32_t)(t - p->t));
		advance(p);
		p->nlskip = 1;
		while (!p->panic && !at(p, TOK_RPAREN)) {
			vpush(&v, parse_rest_or_pattern(p));
			if (!accept(p, TOK_COMMA))
				break;
			comma = 1;
		}
		if (!p->panic && !accept(p, TOK_RPAREN) && !check_unclosed_sep(p))
			err_expected(p, "',' or ')' in the pattern");
		pop_open(p);
		p->nlskip = saved;
		x->sp = join(x->sp, prev_span(p));
		if (v.n == 1 && !comma && v.v[0]->kind != N_REST) {
			x->kind = N_PAREN;
			x->a = v.v[0];
			return x;
		}
		set_list(p, x, &v);
		return x;
	}
	case TOK_LBRACKET: {
		struct vec v = {0};
		int saved = p->nlskip;
		x = mk(p, N_ARRAY, t->sp);
		push_open(p, (uint32_t)(t - p->t));
		advance(p);
		p->nlskip = 1;
		while (!p->panic && !at(p, TOK_RBRACKET)) {
			vpush(&v, parse_rest_or_pattern(p));
			if (!accept(p, TOK_COMMA))
				break;
		}
		if (!p->panic && !accept(p, TOK_RBRACKET) && !check_unclosed_sep(p))
			err_expected(p, "',' or ']' in the slice pattern");
		pop_open(p);
		p->nlskip = saved;
		set_list(p, x, &v);
		x->sp = join(x->sp, prev_span(p));
		return x;
	}
	case TOK_IDENT: case TOK_RESERVED: case TOK_KW_CORE:
		break;
	default:
		if (!check_unclosed(p))
			err_expected(p, "a pattern");
		return error_node(p);
	}

	x = ident_from(p, advance(p));
	while (at(p, TOK_DOT) && !p->panic) {
		advance(p);
		struct node *m = mk(p, N_MEMBER, x->sp);
		m->a = x;
		struct node *mn = parse_name(p, "name after '.'");
		m->name = mn->name;
		m->nsp = mn->sp;
		m->sp = join(m->sp, prev_span(p));
		x = m;
	}
	if (at(p, TOK_LPAREN)) {
		struct vec v = {0};
		struct node *c = mk(p, N_CALL, x->sp);
		c->a = x;
		paren_list(p, &v, TOK_RPAREN, parse_rest_or_pattern, "the pattern");
		set_list(p, c, &v);
		c->sp = join(c->sp, prev_span(p));
		x = c;
	} else if (at(p, TOK_LBRACE) && !p->nobrace) {
		struct vec v = {0};
		struct node *s = mk(p, N_STRUCT_LIT, x->sp);
		s->a = x;
		brace_list(p, &v, "a field pattern", parse_field_pattern);
		set_list(p, s, &v);
		s->sp = join(s->sp, prev_span(p));
		x = s;
	}
	return x;
}

static struct node *parse_pattern(struct parser *p)
{
	if (p->panic || !deeper(p)) {
		p->depth--;
		return error_node(p);
	}
	struct node *x = parse_pattern1(p);
	while (at(p, TOK_PIPE) && !p->panic) {
		struct node *o = mk(p, N_BINARY, x->sp);
		advance(p);
		skip_nl(p);
		o->op = TOK_PIPE;
		o->a = x;
		o->b = parse_pattern1(p);
		o->sp = join(o->sp, prev_span(p));
		x = o;
	}
	p->depth--;
	return x;
}

/* ---- control flow -------------------------------------------------------- */

static struct node *parse_body_block(struct parser *p, const char *after)
{
	if (p->panic)
		return error_node(p);
	if (!at(p, TOK_LBRACE)) {
		char buf[128], what[64];
		snprintf(what, sizeof what, "'{' after %s", after);
		err(p, cur_span(p), "expected %s, found %s", what, describe(p, tok(p), buf, sizeof buf));
		return error_node(p);
	}
	return parse_block(p);
}

/* `let pattern = value` in an if or while head. The pattern may be a
 * struct pattern (if let Event.KeyDown { key: Key.Escape, .. } = e): an
 * '=' always follows it, so its '{' cannot open the body; the value is
 * the head's expression, where struct literals are off. */
static struct node *parse_let_cond(struct parser *p)
{
	struct node *x = mk(p, N_LET_COND, cur_span(p));
	advance(p);
	int saved = p->nobrace;
	p->nobrace = 0;
	x->a = parse_pattern(p);
	p->nobrace = saved;
	expect(p, TOK_EQ, "'=' after the pattern");
	if (!p->panic)
		skip_nl(p);
	x->b = parse_head_expr(p);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

static struct node *parse_cond(struct parser *p)
{
	if (at(p, TOK_KW_LET))
		return parse_let_cond(p);
	struct node *c = parse_head_expr(p);
	if (!p->panic && at(p, TOK_EQ)) {
		/* if x = 1: almost certainly a comparison. */
		struct node *b = mk(p, N_BINARY, c->sp);
		soft(p, cur_span(p), "'=' assigns; use '==' to compare");
		advance(p);
		b->op = TOK_EQ_EQ;
		b->a = c;
		b->b = parse_head_expr(p);
		b->sp = join(b->sp, prev_span(p));
		c = b;
	}
	return c;
}

static int else_follows(struct parser *p)
{
	uint32_t i = past_nl(p);
	if (p->t[i].kind != TOK_KW_ELSE)
		return 0;
	p->pos = i;
	return 1;
}

static struct node *parse_if(struct parser *p)
{
	struct node *x = mk(p, N_IF, cur_span(p));
	if (!deeper(p)) {  /* an else-if chain nests */
		p->depth--;
		return x;
	}
	advance(p);
	x->a = parse_cond(p);
	x->b = parse_body_block(p, "the if condition");
	if (!p->panic && else_follows(p)) {
		advance(p);
		if (at(p, TOK_KW_IF))
			x->c = parse_if(p);
		else
			x->c = parse_body_block(p, "'else'");
	}
	x->sp = join(x->sp, prev_span(p));
	p->depth--;
	return x;
}

static struct node *parse_while(struct parser *p)
{
	struct node *x = mk(p, N_WHILE, cur_span(p));
	advance(p);
	x->a = parse_cond(p);
	x->b = parse_body_block(p, "the while condition");
	x->sp = join(x->sp, prev_span(p));
	return x;
}

static struct node *parse_for(struct parser *p)
{
	struct node *x = mk(p, N_FOR, cur_span(p));
	advance(p);
	/* struct patterns as in parse_let_cond: 'in' or ',' follows */
	int saved = p->nobrace;
	p->nobrace = 0;
	x->a = parse_pattern(p);
	if (!p->panic && accept(p, TOK_COMMA)) {   /* for i, x in xs: the index first */
		x->d = x->a;
		x->a = parse_pattern(p);
	}
	p->nobrace = saved;
	if (!p->panic && !accept(p, TOK_KW_IN)) {
		err_expected(p, x->d ? "'in' after the loop variables" : "'in' after the loop variable");
		return x;
	}
	x->b = parse_head_expr(p);
	x->c = parse_body_block(p, "the for loop head");
	x->sp = join(x->sp, prev_span(p));
	return x;
}

static struct node *parse_arm(struct parser *p)
{
	struct node *x = mk(p, N_ARM, cur_span(p));
	x->a = parse_pattern(p);
	if (accept(p, TOK_KW_IF))
		x->b = parse_expr(p);
	if (!p->panic && !accept(p, TOK_FAT_ARROW)) {
		err_expected(p, "'=>' after the match pattern");
		return x;
	}
	skip_nl(p);
	x->c = parse_expr(p);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

static struct node *parse_match(struct parser *p)
{
	struct node *x = mk(p, N_MATCH, cur_span(p));
	struct vec v = {0};
	advance(p);
	x->a = parse_head_expr_m(p, 2);
	if (!p->panic && !at(p, TOK_LBRACE))
		err_expected(p, "'{' after the match subject");
	if (!p->panic)
		brace_list(p, &v, "a match arm", parse_arm);
	set_list(p, x, &v);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

static struct node *parse_select_arm(struct parser *p)
{
	struct node *x = mk(p, N_SELECT_ARM, cur_span(p));
	x->a = parse_pattern(p);
	if (!p->panic && !accept(p, TOK_EQ)) {
		err_expected(p, "'=' and a future after the select pattern");
		return x;
	}
	skip_nl(p);
	x->b = parse_expr(p);
	if (!p->panic && !accept(p, TOK_FAT_ARROW)) {
		err_expected(p, "'=>' after the future");
		return x;
	}
	skip_nl(p);
	x->c = parse_expr(p);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

static struct node *parse_select(struct parser *p)
{
	struct node *x = mk(p, N_SELECT, cur_span(p));
	struct vec v = {0};
	advance(p);
	if (!at(p, TOK_LBRACE))
		err_expected(p, "'{' after 'select'");
	if (!p->panic)
		brace_list(p, &v, "a select arm", parse_select_arm);
	set_list(p, x, &v);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

/* ---- statements ---------------------------------------------------------- */

static struct node *parse_binding(struct parser *p)
{
	struct token *t = advance(p);
	struct node *x = mk(p, N_BINDING, t->sp);
	x->op = (uint16_t)t->kind;
	if (t->kind == TOK_KW_LET && at(p, TOK_KW_MUT)) {
		soft(p, join(t->sp, cur_span(p)),
		     "'let mut' is not Gyr; write 'var' for a mutable binding");
		advance(p);
		x->op = TOK_KW_VAR;
	}
	if (t->kind == TOK_KW_STATIC) {
		if (accept(p, TOK_KW_SHARED))
			x->flags |= NF_SHARED;
		if (accept(p, TOK_KW_VAR))
			x->flags |= NF_VAR;
	}
	x->a = parse_pattern(p);
	if (accept(p, TOK_COLON))
		x->b = parse_type(p);
	if (!p->panic && accept(p, TOK_KW_IN))
		x->d = parse_name(p, "memory space after 'in'");
	if (!p->panic && accept(p, TOK_EQ)) {
		skip_nl(p);
		x->c = parse_expr(p);
		/* `var xs: [T; >..] = [] max = 64`: the bound of a growing
		 * array (docs/stacks.md §2), kept as the binding's one list
		 * element. */
		if (!p->panic && t->kind != TOK_KW_STATIC && t->kind != TOK_KW_CONST &&
		    at(p, TOK_IDENT) && p->pos + 1 < p->n && p->t[p->pos + 1].kind == TOK_EQ &&
		    p->t[p->pos].sp.end - p->t[p->pos].sp.start == 3 &&
		    !memcmp(p->src + p->t[p->pos].sp.start, "max", 3)) {
			advance(p);
			advance(p);
			struct vec v = {0};
			vpush(&v, parse_expr(p));
			set_list(p, x, &v);
		}
	} else if (!p->panic) {
		if (at(p, TOK_NEWLINE) || at(p, TOK_SEMI) || at(p, TOK_RBRACE) || at(p, TOK_EOF)) {
			const char *name = x->a->kind == N_IDENT ? x->a->name : "the binding";
			soft(p, x->a->sp, "'%s' has no initial value; write '= undefined' to leave "
			     "it uninitialised", name);
		} else {
			err_expected(p, "'=' and a value");
		}
	}
	x->sp = join(x->sp, prev_span(p));
	return x;
}

/* ---- program NAME { header lines; body } (docs/program.md §2) ------------ */

static int tok_is(struct parser *p, uint32_t i, const char *word)
{
	const struct token *t = &p->t[i];
	size_t n = strlen(word);
	return t->kind == TOK_IDENT && t->sp.end - t->sp.start == n &&
	       !memcmp(p->src + t->sp.start, word, n);
}

/* Does a header line start at token i? `clock EXPR`, `balanced`, and
 * `in|out|inout NAME:`. Anything else starts the body. */
static int header_at(struct parser *p, uint32_t i)
{
	enum tok_kind next = p->t[i + 1].kind;
	if (tok_is(p, i, "clock"))
		return next == TOK_INT || next == TOK_DECIMAL || next == TOK_IDENT ||
		       next == TOK_LPAREN;
	if (tok_is(p, i, "balanced"))
		return next == TOK_NEWLINE || next == TOK_SEMI || next == TOK_RBRACE;
	if (p->t[i].kind == TOK_KW_IN || tok_is(p, i, "out") || tok_is(p, i, "inout"))
		return next == TOK_IDENT && p->t[i + 2].kind == TOK_COLON;
	return 0;
}

/* One header line; the position is at its first token. */
static struct node *parse_header(struct parser *p)
{
	struct token *first = advance(p);
	struct node *x;
	if (first->kind == TOK_IDENT && tok_is(p, (uint32_t)(first - p->t), "clock")) {
		x = mk(p, N_PROG_CLOCK, first->sp);
		x->a = parse_expr(p);
	} else if (first->kind == TOK_IDENT && tok_is(p, (uint32_t)(first - p->t), "balanced")) {
		x = mk(p, N_PROG_FLAG, first->sp);
		x->name = intern_tok(p, first);
		x->nsp = first->sp;
	} else {
		struct token *name = advance(p);
		advance(p);  /* the colon */
		uint32_t i = (uint32_t)(tok(p) - p->t);
		if (at(p, TOK_INT) && (tok_is(p, i + 1, "pin") || tok_is(p, i + 1, "pins"))) {
			x = mk(p, N_PROG_PINS, first->sp);
			x->a = literal(p, N_INT);
			advance(p);
		} else {
			x = mk(p, N_PROG_STREAM, first->sp);
			x->a = parse_type(p);
			if (!p->panic && at(p, TOK_IDENT) && tok_is(p, p->pos, "shift")) {
				advance(p);
				if (at(p, TOK_IDENT) && (tok_is(p, p->pos, "left") ||
							 tok_is(p, p->pos, "right")))
					x->b = ident_from(p, advance(p));
				else
					err_expected(p, "'left' or 'right' after 'shift'");
				if (!p->panic && at(p, TOK_INT))
					x->c = literal(p, N_INT);
			}
		}
		x->aux = first->sp;
		x->name = intern_tok(p, name);
		x->nsp = name->sp;
	}
	if (!p->panic && !at(p, TOK_NEWLINE) && !at(p, TOK_SEMI) && !at(p, TOK_RBRACE))
		err_expected(p, "the end of the header line");
	x->sp = join(x->sp, prev_span(p));
	return x;
}

/* The tokens of a body from t[from] to the `}` that closes t[open]:
 * brackets must close in order. After a mismatch the scan goes on to the
 * closing brace: a `}` closes the innermost open `{`, a `)` or `]` what
 * it matches, if anything. Each open bracket counts one level against
 * MAX_DEPTH. *close: the closing brace's index; -1 when the file ends
 * first (p->pos is then at its end). */
static int body_scan(struct parser *p, uint32_t open, uint32_t from, uint32_t *close)
{
	enum tok_kind stack[MAX_DEPTH];
	uint32_t at_[MAX_DEPTH];
	int depth = 0, room = MAX_DEPTH - p->depth, bad = 0;
	uint32_t i = from;
	for (;; i++) {
		enum tok_kind k = p->t[i].kind;
		if (k == TOK_EOF) {
			err(p, p->t[open].sp, "'{' is never closed");
			p->pos = i;
			return -1;
		}
		if (k == TOK_LBRACE || k == TOK_LPAREN || k == TOK_LBRACKET) {
			if (depth + 1 >= room) {
				if (!bad)
					err(p, p->t[i].sp, "nesting is too deep");
				bad = 1;
				depth++;
				continue;
			}
			stack[depth] = k == TOK_LBRACE ? TOK_RBRACE : k == TOK_LPAREN ? TOK_RPAREN
				: TOK_RBRACKET;
			at_[depth++] = i;
		} else if (k == TOK_RBRACE || k == TOK_RPAREN || k == TOK_RBRACKET) {
			if (depth == 0 && k == TOK_RBRACE)
				break;
			if (depth >= room) {  /* too deep: not tracked */
				depth--;
				continue;
			}
			if (depth > 0 && stack[depth - 1] == k) {
				depth--;
				continue;
			}
			if (!bad) {
				uint32_t line, col;
				span o = depth ? p->t[at_[depth - 1]].sp : p->t[open].sp;
				diag_line_col(o.file, o.start, &line, &col);
				err(p, p->t[i].sp, "'%s' does not close the '%.*s' at %u:%u", tok_spelling(k),
				    (int)(o.end - o.start), p->src + o.start, line, col);
			}
			bad = 1;
			int d = depth;
			while (d > 0 && stack[d - 1] != k)
				d--;
			if (d > 0)
				depth = d - 1;
			else if (k == TOK_RBRACE)
				break;   /* closes the body */
		}
	}
	*close = i;
	return 0;
}

/* ---- shader NAME { bindings; stages } (docs/shader.md §2) ---------------- */

static const char *const sh_bind_words[] = {"uniform", "storage", "texture", "sampler", "push"};
static const char *const sh_stage_words[] = {"compute", "vertex", "fragment"};

/* The binding (1..5) or stage (6..8) word at token i, else 0. */
static int sh_word(struct parser *p, uint32_t i)
{
	for (int k = 0; k < 5; k++)
		if (tok_is(p, i, sh_bind_words[k]))
			return k + 1;
	for (int k = 0; k < 3; k++)
		if (tok_is(p, i, sh_stage_words[k]))
			return k + 6;
	return 0;
}

/* Past the rest of a line that went wrong: to its line break, a `}` that
 * closes the shader, or (a brace opened on the line) the brace's end. */
static void sh_skip_line(struct parser *p)
{
	p->panic = 0;
	while (!at(p, TOK_NEWLINE) && !at(p, TOK_SEMI) && !at(p, TOK_EOF) && !at(p, TOK_RBRACE)) {
		if (at(p, TOK_LBRACE)) {
			uint32_t close;
			uint32_t open = p->pos;
			if (body_scan(p, open, open + 1, &close) != 0)
				return;
			p->pos = close + 1;
			continue;
		}
		p->pos++;
	}
}

/* uniform|storage|texture|push NAME: TYPE, or sampler NAME. */
static struct node *parse_sh_bind(struct parser *p, int word)
{
	struct token *w = advance(p);
	struct node *x = mk(p, N_SH_BIND, w->sp);
	x->aux = w->sp;   /* the word says the kind (sh_kind, shader.h) */
	if (!at(p, TOK_IDENT)) {
		err_expected(p, "a name for the binding");
		return x;
	}
	struct token *name = advance(p);
	x->name = intern_tok(p, name);
	x->nsp = name->sp;
	if (word != 4) {
		if (!accept(p, TOK_COLON)) {
			err_expected(p, "':' and the binding's type");
			return x;
		}
		x->a = parse_type(p);
	}
	if (!p->panic && !at(p, TOK_NEWLINE) && !at(p, TOK_SEMI) && !at(p, TOK_RBRACE))
		err_expected(p, "the end of the binding's line");
	x->sp = join(x->sp, prev_span(p));
	return x;
}

/* compute NAME(PARAMS) workgroup N { BODY }, vertex|fragment NAME(PARAMS)
 * -> TYPE { BODY }: the parameters and the result are parsed, the body is
 * kept as tokens for std.shader's parser. */
static struct node *parse_sh_stage(struct parser *p, int word)
{
	struct token *w = advance(p);
	struct node *x = mk(p, N_SH_STAGE, w->sp);
	x->aux = w->sp;   /* the word says the kind (sh_kind, shader.h) */
	if (!at(p, TOK_IDENT)) {
		err_expected(p, "a name for the stage");
		return x;
	}
	struct token *name = advance(p);
	x->name = intern_tok(p, name);
	x->nsp = name->sp;
	if (!accept(p, TOK_LPAREN)) {
		err_expected(p, "'(' and the stage's inputs");
		return x;
	}
	struct vec params = {0};
	while (!at(p, TOK_RPAREN) && !p->panic) {
		if (!at(p, TOK_IDENT)) {
			err_expected(p, "an input, as in id: u32");
			break;
		}
		struct token *pn = advance(p);
		struct node *pm = mk(p, N_PARAM, pn->sp);
		pm->name = intern_tok(p, pn);
		pm->nsp = pn->sp;
		if (!accept(p, TOK_COLON)) {
			err_expected(p, "':' and the input's type");
			break;
		}
		pm->a = parse_type(p);
		pm->sp = join(pm->sp, prev_span(p));
		vpush(&params, pm);
		if (!accept(p, TOK_COMMA))
			break;
	}
	set_list(p, x, &params);
	if (p->panic)
		return x;
	if (!accept(p, TOK_RPAREN)) {
		err_expected(p, "')' after the stage's inputs");
		return x;
	}
	if (word == 6) {
		if (!at(p, TOK_IDENT) || !tok_is(p, p->pos, "workgroup")) {
			err_expected(p, "'workgroup N' after a compute stage's inputs");
			return x;
		}
		advance(p);
		if (accept(p, TOK_LPAREN)) {
			/* 2D or 3D workgroup: workgroup (X, Y) or workgroup (X, Y, Z) */
			span start = prev_span(p);
			struct vec dims = {0};
			while (!at(p, TOK_RPAREN) && !p->panic) {
				if (!at(p, TOK_INT)) {
					err_expected(p, "a workgroup dimension, an integer");
					break;
				}
				vpush(&dims, literal(p, N_INT));
				if (!accept(p, TOK_COMMA))
					break;
			}
			if (!accept(p, TOK_RPAREN)) {
				err_expected(p, "')' after the workgroup dimensions");
				return x;
			}
			struct node *tup = mk(p, N_TUPLE, join(start, prev_span(p)));
			set_list(p, tup, &dims);
			x->b = tup;
		} else {
			if (!at(p, TOK_INT)) {
				err_expected(p, "the workgroup's invocations, an integer");
				return x;
			}
			x->b = literal(p, N_INT);
		}
	} else {
		if (!accept(p, TOK_ARROW)) {
			err_expected(p, word == 7 ? "'-> Position' after a vertex stage's inputs"
				     : "'-> simd<f32, 4>' after a fragment stage's inputs");
			return x;
		}
		x->a = parse_type(p);
		if (p->panic)
			return x;
	}
	if (!at(p, TOK_LBRACE)) {
		err_expected(p, "'{' and the stage's body");
		return x;
	}
	uint32_t open = p->pos, close;
	if (body_scan(p, open, open + 1, &close) != 0)
		return x;
	x->ntoks = close - open + 1;
	struct token *copy = arena_alloc(p->a, x->ntoks * sizeof *copy);
	memcpy(copy, &p->t[open], x->ntoks * sizeof *copy);
	x->toks = copy;
	p->pos = close + 1;
	x->sp = join(x->sp, p->t[close].sp);
	return x;
}

/* shader NAME { bindings and stages }: the binding lines and the stage
 * headers are parsed here, for the type checker; each stage's body is
 * kept as tokens for std.shader's parser (docs/shader.md §2). */
static struct node *parse_shader(struct parser *p, struct token *kw)
{
	struct node *x = mk(p, N_SHADER, kw->sp);
	if (!at(p, TOK_IDENT)) {
		err_expected(p, "a name after 'shader'");
		return x;
	}
	struct token *name = advance(p);
	x->aux = x->nsp = name->sp;
	if (!at(p, TOK_LBRACE)) {
		err_expected(p, "'{'");
		return x;
	}
	uint32_t open = p->pos;
	int saved_nl = p->nlskip;
	p->nlskip = 0;
	advance(p);
	struct vec lines = {0};
	for (;;) {
		while (at(p, TOK_NEWLINE) || at(p, TOK_SEMI))
			advance(p);
		if (at(p, TOK_RBRACE) || at(p, TOK_EOF))
			break;
		int word = at(p, TOK_IDENT) ? sh_word(p, p->pos) : 0;
		struct node *l = NULL;
		if (word >= 1 && word <= 5) {
			l = parse_sh_bind(p, word);
		} else if (word >= 6) {
			l = parse_sh_stage(p, word);
		} else {
			char buf[128];
			err(p, cur_span(p), "expected a binding (uniform, storage, texture, sampler, push) "
			    "or a stage (compute, vertex, fragment) in shader '%.*s', found %s",
			    (int)(name->sp.end - name->sp.start), p->src + name->sp.start,
			    describe(p, tok(p), buf, sizeof buf));
		}
		if (p->panic || !l) {
			sh_skip_line(p);
			continue;
		}
		vpush(&lines, l);
	}
	set_list(p, x, &lines);
	p->nlskip = saved_nl;
	if (!at(p, TOK_RBRACE)) {
		err(p, p->t[open].sp, "'{' is never closed");
		return x;
	}
	uint32_t close = p->pos;
	x->ntoks = close - open + 1;
	struct token *copy = arena_alloc(p->a, x->ntoks * sizeof *copy);
	memcpy(copy, &p->t[open], x->ntoks * sizeof *copy);
	x->toks = copy;
	p->pos = close + 1;
	x->sp = join(x->sp, p->t[close].sp);
	return x;
}

/* program NAME { header lines; body }: the header lines are parsed here,
 * for the type checker; the body is kept as tokens for std.program's
 * parser (docs/program.md §2). Brackets in the body must nest, and their
 * nesting counts against MAX_DEPTH. */
static struct node *parse_program(struct parser *p, struct token *kw)
{
	struct node *x = mk(p, N_PROGRAM, kw->sp);
	if (!at(p, TOK_IDENT)) {
		err_expected(p, "a name after 'program'");
		return x;
	}
	struct token *name = advance(p);
	x->aux = x->nsp = name->sp;  /* no name: as an opaque block, the dump shows aux */
	if (!at(p, TOK_LBRACE)) {
		err_expected(p, "'{'");
		return x;
	}
	uint32_t open = p->pos;
	int saved_nl = p->nlskip;
	p->nlskip = 0;
	advance(p);
	struct vec heads = {0};
	for (;;) {
		while (at(p, TOK_NEWLINE) || at(p, TOK_SEMI))
			advance(p);
		if (!header_at(p, p->pos))
			break;
		struct node *h = parse_header(p);
		if (p->panic) {  /* the rest of the line */
			while (!at(p, TOK_NEWLINE) && !at(p, TOK_EOF) && !at(p, TOK_RBRACE))
				p->pos++;
			p->panic = 0;
			continue;
		}
		vpush(&heads, h);
	}
	set_list(p, x, &heads);
	p->nlskip = saved_nl;
	uint32_t i;
	if (body_scan(p, open, p->pos, &i) != 0)
		return x;
	x->ntoks = i - open + 1;
	struct token *copy = arena_alloc(p->a, x->ntoks * sizeof *copy);
	memcpy(copy, &p->t[open], x->ntoks * sizeof *copy);
	x->toks = copy;
	p->pos = i + 1;
	x->sp = join(x->sp, p->t[i].sp);
	return x;
}

/* program/shader/core NAME { ... }: kept as a token range for later
 * passes (a program's header lines are parsed, parse_program). */
static struct node *parse_opaque(struct parser *p)
{
	struct token *kw = advance(p);
	if (kw->kind == TOK_KW_PROGRAM)
		return parse_program(p, kw);
	if (kw->kind == TOK_KW_SHADER)
		return parse_shader(p, kw);
	struct node *x = mk(p, N_OPAQUE, kw->sp);
	x->op = (uint16_t)kw->kind;
	if (at(p, TOK_IDENT) || at(p, TOK_INT) || at(p, TOK_RESERVED)) {
		x->aux = advance(p)->sp;
	} else {
		char what[64];
		snprintf(what, sizeof what, "a name after '%s'", tok_spelling(kw->kind));
		err_expected(p, what);
		return x;
	}
	if (!at(p, TOK_LBRACE)) {
		err_expected(p, "'{'");
		return x;
	}
	uint32_t open = p->pos, i = open, depth = 0;
	for (;; i++) {
		enum tok_kind k = p->t[i].kind;
		if (k == TOK_EOF) {
			err(p, p->t[open].sp, "'{' is never closed");
			p->pos = i;
			return x;
		}
		if (k == TOK_LBRACE)
			depth++;
		else if (k == TOK_RBRACE && --depth == 0)
			break;
	}
	x->ntoks = i - open + 1;
	struct token *copy = arena_alloc(p->a, x->ntoks * sizeof *copy);
	memcpy(copy, &p->t[open], x->ntoks * sizeof *copy);
	x->toks = copy;
	p->pos = i + 1;
	x->sp = join(x->sp, p->t[i].sp);
	return x;
}

static int opaque_follows(struct parser *p)
{
	enum tok_kind k = kind(p);
	if (k != TOK_KW_PROGRAM && k != TOK_KW_SHADER && k != TOK_KW_CORE)
		return 0;
	uint32_t i = (uint32_t)(tok(p) - p->t);
	enum tok_kind name = p->t[i + 1].kind;
	return (name == TOK_IDENT || name == TOK_INT || name == TOK_RESERVED) &&
	       p->t[i + 2].kind == TOK_LBRACE;
}

/* fn name(x: T) -> R { body } in a block: a local fn, the BINDING (op
 * TOK_KW_FN) of name to a fn literal (docs/concept.md, function values). */
static struct node *parse_local_fn(struct parser *p)
{
	struct token *t = advance(p);
	struct node *x = mk(p, N_BINDING, t->sp);
	x->op = TOK_KW_FN;
	x->a = parse_name(p, "a function name");
	if (!p->panic && at(p, TOK_LT)) {
		err(p, cur_span(p), "a local fn cannot be generic; declare '%s' at the top level of "
		    "the module", x->a->name ? x->a->name : "it");
		return x;
	}
	if (!p->panic && !at(p, TOK_LPAREN)) {
		err_expected(p, "'(' and the parameter list");
		return x;
	}
	if (p->panic)
		return x;
	struct node *f = mk(p, N_TRAILING, t->sp);
	f->op = TOK_KW_FN;
	x->c = fn_lit_rest(p, f);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

/* A `fn` at the very start of a line inside a block: read as the next
 * item of the module (the block was not closed), not as a local fn,
 * which is indented. */
static int at_col0(struct parser *p)
{
	uint32_t s0 = tok(p)->sp.start;
	return s0 == 0 || p->src[s0 - 1] == '\n';
}

static struct node *parse_stmt(struct parser *p)
{
	switch (kind(p)) {
	case TOK_KW_LET: case TOK_KW_VAR: case TOK_KW_CONST: case TOK_KW_STATIC:
		return parse_binding(p);
	case TOK_KW_FN:
		if (kind_next(p) == TOK_IDENT)
			return parse_local_fn(p);
		break;
	case TOK_KW_WHILE: return parse_while(p);
	case TOK_KW_FOR: return parse_for(p);
	default:
		break;
	}
	if (opaque_follows(p))
		return parse_opaque(p);

	struct node *e = parse_expr(p);
	if (!p->panic && assign_op(kind(p))) {
		struct node *x = mk(p, N_ASSIGN, e->sp);
		x->op = (uint16_t)advance(p)->kind;
		skip_nl(p);
		x->a = e;
		x->b = parse_expr(p);
		x->sp = join(x->sp, prev_span(p));
		return x;
	}
	return e;
}

/* After a statement or item: end of line, ';', or the closing brace. */
static void end_of_stmt(struct parser *p, const char *what)
{
	if (p->panic)
		return;
	enum tok_kind k = kind(p);
	if (k == TOK_NEWLINE || k == TOK_SEMI || k == TOK_RBRACE || k == TOK_EOF)
		return;
	/* One such error per line: the rest of a line that already had one
	 * is skipped silently. */
	uint32_t here = (uint32_t)(tok(p) - p->t);
	if (p->eol_err != NONE && p->eol_err < here) {
		uint32_t i = p->eol_err;
		while (i < here && p->t[i].kind != TOK_NEWLINE)
			i++;
		if (i == here) {
			p->panic = 1;
			p->err_open = p->nopen;
			return;
		}
	}
	p->eol_err = here;
	char buf[128];
	if (starts_expr(k) || stmt_keyword(k) || k == TOK_KW_WHILE || k == TOK_KW_FOR) {
		/* Two statements on one line: report, then parse the second. */
		soft(p, cur_span(p), "expected end of line or ';' after %s, found %s",
		     what, describe(p, tok(p), buf, sizeof buf));
		return;
	}
	err(p, cur_span(p), "expected end of line or ';' after %s, found %s",
	    what, describe(p, tok(p), buf, sizeof buf));
}

static struct node *parse_block(struct parser *p)
{
	if (p->panic)
		return error_node(p);
	uint32_t open = (uint32_t)(tok(p) - p->t);
	advance(p);
	return block_rest(p, open);
}

/* Statements through the closing brace; t[open] is the opening token and
 * the position is just past whatever precedes the first statement. */
static struct node *block_rest(struct parser *p, uint32_t open)
{
	struct node *x = mk(p, N_BLOCK, p->t[open].sp);
	struct vec v = {0};
	if (!deeper(p)) {
		p->depth--;
		return x;
	}
	int saved_nl = p->nlskip, saved_nb = p->nobrace;
	uint32_t saved_open = p->nopen;
	p->nlskip = 0;
	p->nobrace = 0;
	/* A bracket opened outside the block cannot be closed inside it. */
	p->nopen = 0;
	for (;;) {
		while (at(p, TOK_NEWLINE) || at(p, TOK_SEMI))
			advance(p);
		if (at(p, TOK_RBRACE) || at(p, TOK_EOF))
			break;
		if (item_keyword(kind(p)) && after_nl(p) &&
		    !(at(p, TOK_KW_FN) && (kind_next(p) == TOK_IDENT || kind_next(p) == TOK_LPAREN) &&
		      !at_col0(p))) {
			/* An item inside a block: the block was not closed.
			 * Resume at the item. */
			err(p, p->t[open].sp, "'{' is never closed");
			p->recover_to = p->pos;
			break;
		}
		uint32_t start = p->pos;
		struct node *s = parse_stmt(p);
		end_of_stmt(p, "the statement");
		if (p->panic) {
			sync(p, start, 0, 0);
			continue;
		}
		vpush(&v, s);
	}
	if (at(p, TOK_RBRACE))
		advance(p);
	else if (!p->panic)
		err(p, p->t[open].sp, "'{' is never closed");
	p->nopen = saved_open;
	p->nlskip = saved_nl;
	p->nobrace = saved_nb;
	set_list(p, x, &v);
	x->sp = join(x->sp, prev_span(p));
	p->depth--;
	return x;
}

/* ---- items --------------------------------------------------------------- */

static struct node *parse_use_tree(struct parser *p);

static struct node *parse_use_group(struct parser *p)
{
	struct node *g = mk(p, N_USE_GROUP, cur_span(p));
	if (!deeper(p)) {
		p->depth--;
		return g;
	}
	struct vec v = {0};
	brace_list(p, &v, "an imported name", parse_use_tree);
	set_list(p, g, &v);
	g->sp = join(g->sp, prev_span(p));
	p->depth--;
	return g;
}

static struct node *parse_use_tree(struct parser *p)
{
	struct node *x = mk(p, N_USE_TREE, cur_span(p));
	struct vec segs = {0};
	for (;;) {
		/* std.program and std.shader (docs/program.md §5, docs/shader.md §2)
		 * are modules named by a keyword. */
		if (at(p, TOK_KW_CORE) || at(p, TOK_KW_SELF) || at(p, TOK_KW_PROGRAM) ||
		    at(p, TOK_KW_SHADER))
			vpush(&segs, ident_from(p, advance(p)));
		else
			vpush(&segs, parse_name(p, "a module or item name"));
		if (p->panic || !at(p, TOK_DOT))
			break;
		advance(p);
		if (at(p, TOK_LBRACE)) {
			x->a = parse_use_group(p);
			break;
		}
		if (at(p, TOK_STAR)) {
			span sp = advance(p)->sp;
			soft(p, sp, "glob imports are not allowed; name each item, as in "
			     "'use a.{b, c}'");
			break;
		}
	}
	set_list(p, x, &segs);
	if (!p->panic && !x->a && accept(p, TOK_KW_AS)) {
		struct node *n = parse_name(p, "a name after 'as'");
		x->name = n->name;
		x->nsp = n->sp;
	}
	x->sp = join(x->sp, prev_span(p));
	return x;
}

/* Does the item x carry the attribute named name? (#[intrinsic] items
 * have no body, docs/exec.md §2.) */
static int has_attr(const struct node *x, const char *name)
{
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++)
		if (x->attrs->list[i]->name && !strcmp(x->attrs->list[i]->name, name))
			return 1;
	return 0;
}

static struct node *parse_fn(struct parser *p, struct node *x, int in_trait)
{
	x->kind = N_FN;
	if (!expect(p, TOK_KW_FN, "'fn'"))
		return x;
	/* fn spawn: std.thread's, which only a member access calls,
	 * thread.spawn(worker) (docs/threads.md §5) */
	struct node *n = at(p, TOK_KW_SPAWN) ? ident_from(p, advance(p))
		: parse_name(p, "a function name");
	x->name = n->name;
	x->nsp = n->sp;
	if (at(p, TOK_LT))
		x->a = parse_generics(p);
	if (!p->panic && !at(p, TOK_LPAREN)) {
		err_expected(p, "'(' and the parameter list");
		return x;
	}
	struct vec params = {0};
	if (!p->panic)
		paren_list(p, &params, TOK_RPAREN, parse_param, "the parameter list");
	set_list(p, x, &params);
	if (p->panic)
		return x;
	/* The return type and the body may start on the next line. */
	if (p->t[past_nl(p)].kind == TOK_ARROW) {
		p->pos = past_nl(p) + 1;
		skip_nl(p);
		x->b = parse_type(p);
	}
	if (!p->panic && p->t[past_nl(p)].kind == TOK_LBRACE) {
		p->pos = past_nl(p);
		x->c = parse_block(p);
	} else if (!p->panic && !in_trait && !(x->flags & NF_EXTERN) && !has_attr(x, "intrinsic")) {
		err_expected(p, "'{' and the function body");
	}
	return x;
}

static struct node *parse_struct_field(struct parser *p)
{
	struct node *attrs = parse_attrs(p);
	struct node *f = mk(p, N_FIELD, cur_span(p));
	f->attrs = attrs;
	if (accept(p, TOK_KW_PUB))
		f->flags |= NF_PUB;
	struct node *n = parse_name(p, "a field name");
	f->name = n->name;
	f->nsp = n->sp;
	expect(p, TOK_COLON, "':' and the field type");
	f->a = parse_type(p);
	f->sp = join(f->sp, prev_span(p));
	return f;
}

static int known_layout(const char *s)
{
	return !strcmp(s, "c") || !strcmp(s, "wire") || !strcmp(s, "gpu") ||
	       !strcmp(s, "packed");
}

static struct node *parse_struct(struct parser *p, struct node *x)
{
	x->kind = N_STRUCT;
	advance(p);
	struct node *n = parse_name(p, "a struct name");
	x->name = n->name;
	x->nsp = n->sp;
	if (at(p, TOK_LT))
		x->a = parse_generics(p);
	if (!p->panic && at(p, TOK_IDENT)) {
		struct node *l = ident_from(p, advance(p));
		if (!known_layout(l->name))
			soft(p, l->sp, "unknown layout '%s'; expected c, wire, gpu or packed", l->name);
		x->b = l;
	}
	struct vec v = {0};
	if (!p->panic && !at(p, TOK_LBRACE))
		err_expected(p, "'{' and the fields");
	if (!p->panic)
		brace_list(p, &v, "a field", parse_struct_field);
	set_list(p, x, &v);
	return x;
}

static struct node *parse_variant(struct parser *p)
{
	struct node *attrs = parse_attrs(p);
	struct node *x = mk(p, N_VARIANT, cur_span(p));
	x->attrs = attrs;
	struct vec v = {0};
	struct node *n = parse_name(p, "a variant name");
	x->name = n->name;
	x->nsp = n->sp;
	if (at(p, TOK_LBRACE)) {
		x->flags |= NF_RECORD;
		brace_list(p, &v, "a field", parse_struct_field);
	} else if (at(p, TOK_LPAREN)) {
		x->flags |= NF_TUPLE;
		paren_list(p, &v, TOK_RPAREN, parse_type, "the variant payload");
	}
	set_list(p, x, &v);
	if (!p->panic && accept(p, TOK_EQ))
		x->a = parse_expr(p);
	x->sp = join(x->sp, prev_span(p));
	return x;
}

static struct node *parse_enum(struct parser *p, struct node *x)
{
	x->kind = N_ENUM;
	advance(p);
	struct node *n = parse_name(p, "an enum name");
	x->name = n->name;
	x->nsp = n->sp;
	if (at(p, TOK_LT))
		x->a = parse_generics(p);
	struct vec v = {0};
	if (!p->panic && !at(p, TOK_LBRACE))
		err_expected(p, "'{' and the variants");
	if (!p->panic)
		brace_list(p, &v, "a variant", parse_variant);
	set_list(p, x, &v);
	return x;
}

static struct node *parse_trait(struct parser *p, struct node *x)
{
	x->kind = N_TRAIT;
	advance(p);
	struct node *n = parse_name(p, "a trait name");
	x->name = n->name;
	x->nsp = n->sp;
	if (at(p, TOK_LT))
		x->a = parse_generics(p);
	if (!p->panic && !at(p, TOK_LBRACE)) {
		err_expected(p, "'{' and the trait's functions");
		return x;
	}
	if (p->panic)
		return x;
	uint32_t open = p->pos;
	int saved = p->nlskip;
	struct vec v = {0};
	advance(p);
	p->nlskip = 0;
	for (;;) {
		skip_nl(p);
		if (at(p, TOK_RBRACE) || at(p, TOK_EOF))
			break;
		uint32_t start = p->pos;
		struct node *it = parse_item(p, 1);
		end_of_stmt(p, "the trait item");
		if (p->panic) {
			sync(p, start, 0, 0);
			continue;
		}
		vpush(&v, it);
	}
	if (!accept(p, TOK_RBRACE))
		err(p, p->t[open].sp, "'{' is never closed");
	p->nlskip = saved;
	set_list(p, x, &v);
	return x;
}

/* Does token i start a register declaration, the contextual word `reg`
 * followed by a name? (At item level an identifier means nothing else.) */
static int reg_follows(struct parser *p, uint32_t i)
{
	const struct token *t = &p->t[i];
	return t->kind == TOK_IDENT && t->sp.end - t->sp.start == 3 &&
	       memcmp(p->src + t->sp.start, "reg", 3) == 0 && p->t[i + 1].kind == TOK_IDENT;
}

/* field: kind, or a range of fields: pb0..pb5: kind */
static struct node *parse_access_entry(struct parser *p)
{
	struct node *f = mk(p, N_FIELD, cur_span(p));
	field_names(p, f, "a field name");
	expect(p, TOK_COLON, "':' and an access kind (rw, ro, wo, w1c, w1t)");
	f->a = parse_name(p, "an access kind (rw, ro, wo, w1c, w1t)");
	f->sp = join(f->sp, prev_span(p));
	return f;
}

/* reg NAME @ ADDR : TYPE [access [KIND] [{ field: KIND, ... }]]
 * The type is bits(uN) { ... } or a plain uN; KIND applies to the whole
 * register, the braced entries to single fields. Kinds are checked by
 * the type checker. */
static struct node *parse_reg(struct parser *p, struct node *x)
{
	x->kind = N_REG;
	advance(p);
	struct node *n = parse_name(p, "a register name");
	x->name = n->name;
	x->nsp = n->sp;
	if (!expect(p, TOK_AT, "'@' and the register's address"))
		return x;
	x->a = parse_expr(p);
	if (!expect(p, TOK_COLON, "':' and the register's type"))
		return x;
	x->b = parse_type(p);
	const struct token *t = tok(p);
	if (p->panic || t->kind != TOK_IDENT || t->sp.end - t->sp.start != 6 ||
	    memcmp(p->src + t->sp.start, "access", 6) != 0)
		return x;
	advance(p);
	if (at(p, TOK_IDENT))
		x->c = ident_from(p, advance(p));
	else if (!at(p, TOK_LBRACE)) {
		err_expected(p, "an access kind (rw, ro, wo, w1c, w1t) or '{'");
		return x;
	}
	if (at(p, TOK_LBRACE)) {
		struct vec v = {0};
		brace_list(p, &v, "an access entry", parse_access_entry);
		expand_ranges(p, &v);
		set_list(p, x, &v);
	}
	return x;
}

/* `core N {`: 1 followed by statements, the body form of a core block
 * (docs/cores.md §1); 2 followed by an item keyword, the item form (`core
 * lp { async fn main() … }`); 0 when no block follows. */
static int core_body_follows(struct parser *p)
{
	uint32_t i = p->pos;
	enum tok_kind name = p->t[i + 1].kind;
	if ((name != TOK_IDENT && name != TOK_INT && name != TOK_RESERVED) ||
	    p->t[i + 2].kind != TOK_LBRACE)
		return 0;
	for (i += 3; p->t[i].kind == TOK_NEWLINE; i++)
		;
	return item_keyword(p->t[i].kind) ? 2 : 1;
}

static struct node *parse_item(struct parser *p, int in_trait);

/* core N { statements }: a function the core runs, named "core.N", with
 * op TOK_KW_CORE and aux the name token; no parameters, no result.
 *
 * core N { items } (form 2): the core runs an executor of its own
 * (docs/cores.md §1). The items are its `async fn main()` and the #[isr]
 * fns its core takes. main is the block itself: the block is async, its
 * body is main's and its result type main's (b), and toks holds a copy of
 * main's first token (where main stands among the items; what tells the
 * printer the form). Each #[isr] fn goes to the file, after the block, as
 * a copy named "core.N.NAME" that no identifier can name (p->hoist); the
 * printer prints those copies inside the block. */
static void parse_core(struct parser *p, struct node *x, int form)
{
	advance(p);
	struct token *n = advance(p);
	x->kind = N_FN;
	x->op = TOK_KW_CORE;
	x->aux = n->sp;
	x->nsp = n->sp;
	char name[80];
	snprintf(name, sizeof name, "core.%.*s", (int)(n->sp.end - n->sp.start), p->src + n->sp.start);
	x->name = intern_cstr(p->names, name);
	if (form != 2) {
		x->c = parse_block(p);
		return;
	}
	uint32_t open = p->pos;
	int saved = p->nlskip;
	advance(p);
	p->nlskip = 0;
	for (;;) {
		skip_nl(p);
		if (at(p, TOK_RBRACE) || at(p, TOK_EOF))
			break;
		uint32_t start = p->pos;
		struct node *it = parse_item(p, 0);
		end_of_stmt(p, "the core block's item");
		if (p->panic) {
			sync(p, start, 0, 0);
			continue;
		}
		if (it->kind == N_FN && it->name && !strcmp(it->name, "main")) {
			if (x->toks)
				soft(p, it->nsp, "a core block has one async fn main, where its program starts");
			else if (!(it->flags & NF_ASYNC) || it->n || it->a || it->attrs ||
				 (it->flags & NF_PUB) || !it->c ||
				 (it->b && (it->b->kind != N_IDENT || !it->b->name ||
					    strcmp(it->b->name, "never"))))
				soft(p, it->nsp, "a core block's program starts at async fn main(), with no "
				    "parameters or attributes, giving nothing or never: the core runs an "
				    "executor of its own (docs/concept.md)");
			struct token *t = arena_alloc(p->a, sizeof *t);
			*t = p->t[start];
			x->toks = t;
			x->ntoks = 1;
			x->flags |= NF_ASYNC;
			x->b = it->b;
			x->c = it->c;
			continue;
		}
		if (it->kind != N_FN || !it->name || !has_attr(it, "isr") ||
		    (it->flags & (NF_ASYNC | NF_PUB))) {
			soft(p, it->kind == N_FN ? it->nsp : it->sp, "core %.*s { … } holds its async fn "
			    "main and the #[isr] fns its core takes; everything else goes at the top level, "
			    "where every program reaches it (docs/concept.md)",
			    (int)(n->sp.end - n->sp.start), p->src + n->sp.start);
			continue;
		}
		if (p->nhoist == sizeof p->hoist / sizeof *p->hoist) {
			soft(p, it->nsp, "a core block holds at most 16 #[isr] fns");
			continue;
		}
		char hn[160];
		snprintf(hn, sizeof hn, "%s.%s", name, it->name);
		it->name = intern_cstr(p->names, hn);
		p->hoist[p->nhoist++] = it;
	}
	if (at(p, TOK_RBRACE))
		x->sp = join(x->sp, tok(p)->sp);
	if (!accept(p, TOK_RBRACE))
		err(p, p->t[open].sp, "'{' is never closed");
	p->nlskip = saved;
	if (!x->toks)
		soft(p, x->nsp, "core %.*s { … } with items starts its program at async fn main(), and "
		    "has none (docs/concept.md)", (int)(n->sp.end - n->sp.start), p->src + n->sp.start);
	if (!x->c)
		x->c = mk(p, N_BLOCK, x->sp);
}


/* extern "C" { fn …  fn … } (docs/cabi.md §1): an EXTERN node whose list
 * is the functions, each an FN with NF_EXTERN and op TOK_LBRACE (declared
 * in a block: it prints without `extern`). parse_file puts the copies the
 * other passes read into the file. */
static void parse_extern_block(struct parser *p, struct node *x)
{
	x->kind = N_EXTERN;
	x->flags &= (uint16_t)~NF_EXTERN;
	if (x->flags & NF_PUB)
		soft(p, x->sp, "an extern block is not pub: mark the functions a module shares, as in "
		     "'extern \"C\" { pub fn f() }'");
	uint32_t open = p->pos;
	int saved = p->nlskip;
	struct vec v = {0};
	advance(p);
	p->nlskip = 0;
	if (!deeper(p)) {
		p->depth--;
		p->nlskip = saved;
		return;
	}
	for (;;) {
		skip_nl(p);
		if (at(p, TOK_RBRACE) || at(p, TOK_EOF))
			break;
		uint32_t start = p->pos;
		struct node *f = mk(p, N_ERROR, cur_span(p));
		f->attrs = parse_attrs(p);
		if (accept(p, TOK_KW_PUB))
			f->flags |= NF_PUB;
		if (!p->panic && !at(p, TOK_KW_FN)) {
			err_expected(p, "'fn': an extern block declares functions");
		} else if (!p->panic) {
			f->flags |= NF_EXTERN;
			f->op = TOK_LBRACE;
			f->aux = x->aux;
			parse_fn(p, f, 0);
			f->sp = join(f->sp, prev_span(p));
			if (!p->panic && f->c)
				soft(p, f->nsp, "'%s' is declared in an extern block and has a body; the "
				     "function is C's", f->name ? f->name : "?");
		}
		end_of_stmt(p, "the extern block's function");
		if (p->panic) {
			sync(p, start, 0, 0);
			continue;
		}
		vpush(&v, f);
	}
	p->depth--;
	if (!accept(p, TOK_RBRACE))
		err(p, p->t[open].sp, "'{' is never closed");
	p->nlskip = saved;
	set_list(p, x, &v);
	x->sp = join(x->sp, prev_span(p));
}

static struct node *parse_item(struct parser *p, int in_trait)
{
	struct node *attrs = parse_attrs(p);
	struct node *x = mk(p, N_ERROR, cur_span(p));
	x->attrs = attrs;
	if (accept(p, TOK_KW_PUB))
		x->flags |= NF_PUB;

	switch (kind(p)) {
	case TOK_KW_USE:
		x->kind = N_USE;
		advance(p);
		x->a = parse_use_tree(p);
		break;
	case TOK_KW_EXTERN:
		advance(p);
		x->flags |= NF_EXTERN;
		if (at(p, TOK_STRING))
			x->aux = advance(p)->sp;
		if (at(p, TOK_LBRACE) && !in_trait) {
			parse_extern_block(p, x);
			break;
		}
		if (accept(p, TOK_KW_ASYNC))
			x->flags |= NF_ASYNC;
		parse_fn(p, x, in_trait);
		break;
	case TOK_KW_ASYNC:
		advance(p);
		x->flags |= NF_ASYNC;
		parse_fn(p, x, in_trait);
		break;
	case TOK_KW_FN:
		parse_fn(p, x, in_trait);
		break;
	case TOK_KW_AFFINE:
		advance(p);
		x->flags |= NF_AFFINE;
		if (!at(p, TOK_KW_STRUCT)) {
			err_expected(p, "'struct' after 'affine'");
			break;
		}
		parse_struct(p, x);
		break;
	case TOK_KW_STRUCT:
		parse_struct(p, x);
		break;
	case TOK_KW_ENUM:
		parse_enum(p, x);
		break;
	case TOK_KW_TRAIT:
		parse_trait(p, x);
		break;
	case TOK_KW_TYPE:
		x->kind = N_TYPE_ALIAS;
		advance(p);
		struct node *n = parse_name(p, "a type name");
		x->name = n->name;
		x->nsp = n->sp;
		if (at(p, TOK_LT))
			x->a = parse_generics(p);
		if (expect(p, TOK_EQ, "'=' and a type")) {
			skip_nl(p);
			x->b = parse_type(p);
		}
		break;
	case TOK_KW_CONST: case TOK_KW_STATIC: {
		uint16_t flags = x->flags;
		struct node *b = parse_binding(p);
		b->flags |= flags;
		b->attrs = attrs;
		x = b;
		break;
	}
	case TOK_KW_CORE: {
		int form = core_body_follows(p);
		if (form) {
			parse_core(p, x, form);
			break;
		}
	}
		/* fall through */
	case TOK_KW_PROGRAM: case TOK_KW_SHADER: {
		uint16_t flags = x->flags;
		x = parse_opaque(p);
		x->flags |= flags;
		x->attrs = attrs;
		break;
	}
	default: {
		char buf[128];
		if (!in_trait && reg_follows(p, p->pos)) {
			parse_reg(p, x);
			break;
		}
		err(p, cur_span(p), "expected %s, found %s",
		    in_trait ? "a function in the trait" : "an item (fn, struct, enum, const, ...)",
		    describe(p, tok(p), buf, sizeof buf));
		break;
	}
	}
	x->sp = join(x->sp, prev_span(p));
	return x;
}

/* Skips to the next line that starts an item. */
static void sync_item(struct parser *p, uint32_t start)
{
	int depth = 0;
	if (p->recover_to != NONE && p->recover_to > start) {
		p->pos = p->recover_to;
		p->panic = 0;
		p->recover_to = NONE;
		return;
	}
	for (;;) {
		enum tok_kind k = p->t[p->pos].kind;
		if (k == TOK_EOF)
			break;
		if (k == TOK_LBRACE)
			depth++;
		else if (k == TOK_RBRACE && depth > 0)
			depth--;
		p->pos++;
		if (k == TOK_NEWLINE && depth == 0) {
			enum tok_kind next = p->t[p->pos].kind;
			if (item_keyword(next) || next == TOK_KW_CONST || next == TOK_KW_STATIC ||
			    next == TOK_KW_PROGRAM || next == TOK_KW_SHADER || next == TOK_KW_CORE ||
			    next == TOK_EOF || reg_follows(p, p->pos))
				break;
		}
	}
	p->panic = 0;
	p->recover_to = NONE;
}

struct node *parse_file(arena *a, intern_table *names, uint32_t file,
			struct token *toks, uint32_t ntoks)
{
	struct parser p = {
		.t = toks, .n = ntoks, .src = diag_file(file)->text,
		.a = a, .names = names, .recover_to = NONE, .eol_err = NONE,
	};
	arena *saved_vec_arena = vec_arena;
	vec_arena = a;
	struct node *root = mk(&p, N_FILE, (span){file, 0, diag_file(file)->len});
	struct vec v = {0};

	for (;;) {
		while (at(&p, TOK_NEWLINE) || at(&p, TOK_SEMI))
			advance(&p);
		if (at(&p, TOK_EOF))
			break;
		if (at(&p, TOK_RBRACE)) {
			err(&p, cur_span(&p), "unexpected '}' with no '{' open");
			advance(&p);
			p.panic = 0;
			continue;
		}
		uint32_t start = p.pos;
		struct node *it = parse_item(&p, 0);
		end_of_stmt(&p, "the item");
		if (p.panic) {
			sync_item(&p, start);
		} else {
			vpush(&v, it);
			for (uint32_t i = 0; i < p.nhoist; i++)   /* a core block's fns */
				vpush(&v, p.hoist[i]);
			/* an extern block's functions, as the other passes read them: the
			 * block's attributes first, then the function's own */
			for (uint32_t i = 0; it->kind == N_EXTERN && i < it->n; i++) {
				struct node *f = arena_alloc(a, sizeof *f);
				*f = *it->list[i];
				f->op = TOK_KW_EXTERN;
				uint32_t na = it->attrs ? it->attrs->n : 0, nb = f->attrs ? f->attrs->n : 0;
				if (na) {
					struct node *m = mk(&p, N_BLOCK, it->attrs->sp);
					m->list = arena_alloc(a, (na + nb) * sizeof *m->list);
					for (uint32_t k = 0; k < na; k++)
						m->list[m->n++] = it->attrs->list[k];
					for (uint32_t k = 0; k < nb; k++)
						m->list[m->n++] = f->attrs->list[k];
					m->kind = it->attrs->kind;
					f->attrs = m;
				}
				vpush(&v, f);
			}
		}
		p.nhoist = 0;
	}
	set_list(&p, root, &v);
	vec_arena = saved_vec_arena;
	return root;
}

/* Recursion follows the adapters' nesting in the tree, bounded by
 * MAX_DEPTH as the parser built it. */
struct node *for_range(struct node *it, int *down, int *anchor_hi, struct node **step,
		       int *nstep)
{
	while (it && it->kind == N_PAREN)
		it = it->a;
	if (!it)
		return NULL;
	if (it->kind == N_RANGE) {
		*down = *anchor_hi = *nstep = 0;
		*step = NULL;
		return it;
	}
	if (it->kind != N_CALL || !it->a || it->a->kind != N_MEMBER || it->b || !it->a->name)
		return NULL;
	int rev = !strcmp(it->a->name, "rev") && it->n == 0;
	int by = !strcmp(it->a->name, "step_by") && it->n == 1;
	struct node *r = rev || by ? for_range(it->a->a, down, anchor_hi, step, nstep) : NULL;
	if (!r)
		return NULL;
	if (rev) {
		*down = !*down;
	} else {
		if (!*nstep) {
			*step = it->list[0]->kind == N_NAMED_ARG ? it->list[0]->a : it->list[0];
			*anchor_hi = *down;
		}
		++*nstep;
	}
	return r;
}
