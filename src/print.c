/* Pretty-printer (tree back to Gyr source) and S-expression dump.
 *
 * The printer is canonical: four-space indentation, one statement per
 * line, a block on one line when it holds a single short statement, a
 * blank line between items unless both are one-line items of the same
 * kind. Parentheses are nodes, so the printer never adds or drops any, and
 * literals are printed from their source text. A program/shader/core body
 * is printed verbatim. Printing the result again gives the same text. */

#include "ast.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INLINE_MAX 60   /* longest statement a one-line block may hold */
#define LINE_MAX 80     /* and the line it sits on may not grow past this */

struct out {
	arena *a;       /* the buffer grows here, by doubling */
	char *s;
	size_t n, cap;
	int indent;
	size_t col0;    /* column at which the buffer's first line starts */
	size_t limit;   /* trial render: give up past this many bytes (0: none) */
	int over;       /* the trial render went past limit or broke a line */
	struct fmt_src *src;   /* gyr fmt: the source's layout; NULL: canonical */
};

/* What gyr fmt keeps of the source (docs/tools.md §4): its text, its
 * tokens (to find the delimiters of a list), its comments, the next
 * comment to print, and the first comment it could not place. */
struct fmt_src {
	const char *text;
	uint32_t len;
	const struct token *t;
	uint32_t nt;
	span *cm;
	uint32_t ncm, ci;
	uint32_t nlost;
	span lost;
};

static void put_n(struct out *o, const char *s, size_t n)
{
	if (o->over)
		return;
	if (o->limit && (o->n + n > o->limit || memchr(s, '\n', n))) {
		o->over = 1;  /* it will not fit on one line; stop rendering */
		return;
	}
	if (o->n + n + 1 > o->cap) {
		size_t cap = (o->n + n + 1) * 2;
		char *buf = arena_alloc(o->a, cap);
		if (o->n)
			memcpy(buf, o->s, o->n);
		o->s = buf;
		o->cap = cap;
	}
	memcpy(o->s + o->n, s, n);
	o->n += n;
	o->s[o->n] = '\0';
}

static void put(struct out *o, const char *s) { put_n(o, s, strlen(s)); }

static void nl(struct out *o)
{
	put(o, "\n");
	for (int i = 0; i < o->indent; i++)
		put(o, "    ");
}

static void put_span(struct out *o, span sp)
{
	put_n(o, diag_file(sp.file)->text + sp.start, sp.end - sp.start);
}

static void put_tok(struct out *o, enum tok_kind k) { put(o, tok_spelling(k)); }

const char *node_kind_name(enum node_kind k)
{
	static const char *const names[N__COUNT] = {
#define X(name, dump, a, b, c, d) [N_##name] = dump,
		NODE_KINDS(X)
#undef X
	};
	return (unsigned)k < N__COUNT ? names[k] : "?";
}

/* ---- source printer ------------------------------------------------------ */

static void pr(struct out *o, const struct node *x);
static void pr_items(struct out *o, struct node *const *items, uint32_t n);

static void pr_list(struct out *o, struct node *const *v, uint32_t n, const char *sep)
{
	for (uint32_t i = 0; i < n; i++) {
		if (i)
			put(o, sep);
		pr(o, v[i]);
	}
}

/* ---- gyr fmt: the source's layout (docs/tools.md §4) ------------------- */

/* The extent of x in the source: its span and every child's. */
static void extent(const struct node *x, uint32_t *lo, uint32_t *hi, int depth)
{
	if (!x || depth > 400)
		return;
	if (x->sp.end > x->sp.start || x->sp.start) {
		if (x->sp.start < *lo)
			*lo = x->sp.start;
		if (x->sp.end > *hi)
			*hi = x->sp.end;
	}
	if ((x->kind == N_OPAQUE || x->kind == N_PROGRAM || x->kind == N_SHADER) && x->ntoks &&
	    x->toks[x->ntoks - 1].sp.end > *hi)
		*hi = x->toks[x->ntoks - 1].sp.end;
	const struct node *k[5] = {x->a, x->b, x->c, x->d, x->attrs};
	for (int i = 0; i < 5; i++)
		extent(k[i], lo, hi, depth + 1);
	for (uint32_t i = 0; i < x->n; i++)
		extent(x->list[i], lo, hi, depth + 1);
}

static uint32_t x_start(const struct node *x)
{
	uint32_t lo = UINT32_MAX, hi = 0;
	extent(x, &lo, &hi, 0);
	return lo;
}

static uint32_t x_end(const struct node *x)
{
	uint32_t lo = UINT32_MAX, hi = 0;
	extent(x, &lo, &hi, 0);
	return hi;
}

static int has_nl(const struct out *o, uint32_t a, uint32_t b)
{
	return a < b && memchr(o->src->text + a, '\n', b - a) != NULL;
}

/* A line holding only white space strictly inside [a, b). */
static int has_blank(const struct out *o, uint32_t a, uint32_t b)
{
	const char *t = o->src->text;
	int seen = 0, empty = 0;
	for (uint32_t i = a; i < b; i++) {
		if (t[i] == '\n') {
			if (seen && empty)
				return 1;
			seen = 1;
			empty = 1;
		} else if (t[i] != ' ' && t[i] != '\t' && t[i] != '\r') {
			empty = 0;
		}
	}
	return 0;
}

/* The index of the first token, not a NEWLINE, that starts at or after off. */
static uint32_t tok_from(const struct out *o, uint32_t off)
{
	const struct fmt_src *f = o->src;
	uint32_t lo = 0, hi = f->nt;
	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;
		if (f->t[mid].sp.start < off)
			lo = mid + 1;
		else
			hi = mid;
	}
	while (lo + 1 < f->nt && f->t[lo].kind == TOK_NEWLINE)
		lo++;
	return lo;
}

/* The first token of kind k at or after off. */
static uint32_t tok_find(const struct out *o, uint32_t off, enum tok_kind k)
{
	uint32_t i = tok_from(o, off);
	while (i + 1 < o->src->nt && o->src->t[i].kind != k)
		i++;
	return i;
}

/* The closer of the bracket at token i ('<' closes at the first '>' at
 * its depth). */
static uint32_t tok_close(const struct out *o, uint32_t i)
{
	const struct token *t = o->src->t;
	int depth = 0;
	enum tok_kind open = t[i].kind;
	for (uint32_t j = i; j + 1 < o->src->nt; j++) {
		enum tok_kind k = t[j].kind;
		if (open == TOK_LT) {
			depth += k == TOK_LT;
			depth -= k == TOK_GT;
			if (k == TOK_GT && depth == 0)
				return j;
			continue;
		}
		depth += k == TOK_LPAREN || k == TOK_LBRACKET || k == TOK_LBRACE;
		depth -= k == TOK_RPAREN || k == TOK_RBRACKET || k == TOK_RBRACE;
		if (depth == 0)
			return j;
	}
	return o->src->nt - 1;
}

/* Comments that start before off and were not printed: lost. */
static void lost_before(struct out *o, uint32_t off)
{
	struct fmt_src *f = o->src;
	while (f->ci < f->ncm && f->cm[f->ci].start < off) {
		if (!f->nlost++)
			f->lost = f->cm[f->ci];
		f->ci++;
	}
}

static size_t out_col(const struct out *o)
{
	size_t c = o->n;
	while (c > 0 && o->s[c - 1] != '\n')
		c--;
	return o->n - c;
}

static void put_comment(struct out *o, span c)
{
	const char *t = o->src->text;
	uint32_t e = c.end;
	while (e > c.start && (t[e - 1] == ' ' || t[e - 1] == '\t' || t[e - 1] == '\r'))
		e--;
	put_n(o, t + c.start, e - c.start);
}

/* A comment after code on its line: its column is kept when the code ends
 * before it (comments aligned by hand stay aligned), else one space. */
static void put_trailing(struct out *o, span c)
{
	uint32_t ls = c.start;
	while (ls > 0 && o->src->text[ls - 1] != '\n')
		ls--;
	size_t want = c.start - ls, col = out_col(o);
	put(o, " ");
	for (col++; col < want; col++)
		put(o, " ");
	put_comment(o, c);
}

/* The line break the source has between a (where what was printed ends)
 * and b (where what comes next starts), with the comments between them: a
 * comment on a's line stays there, every other on a line of its own at the
 * current indentation, and one blank line is kept for one or more, except
 * right after an opening delimiter (at_open) and right before a closer
 * (at_close). With dedent, the indentation drops by one before the last
 * line break (the closer's line). */
static void vbreak(struct out *o, uint32_t a, uint32_t b, int at_open, int at_close, int dedent)
{
	struct fmt_src *f = o->src;
	lost_before(o, a);
	uint32_t prev = a;
	int lines = 0;   /* own-line comments printed */
	while (f->ci < f->ncm && f->cm[f->ci].start < b) {
		span c = f->cm[f->ci++];
		if (prev == a && !has_nl(o, a, c.start)) {
			put_trailing(o, c);
		} else {
			if (has_blank(o, prev, c.start) && (!at_open || lines))
				put(o, "\n");
			nl(o);
			put_comment(o, c);
			lines++;
		}
		prev = c.end;
	}
	if (has_blank(o, prev, b) && !at_close && (!at_open || lines))
		put(o, "\n");
	if (dedent)
		o->indent--;
	nl(o);
}

static void pr_attrs(struct out *o, const struct node *attrs, uint32_t next);

/* The attributes of a field or variant, on its own line: `#[name("type")] `.
 * In fmt mode fl_item() has printed them. */
static void pr_inline_attrs(struct out *o, const struct node *x)
{
	for (uint32_t i = 0; !o->src && x->attrs && i < x->attrs->n; i++) {
		const struct node *a = x->attrs->list[i];
		put(o, "#[");
		put(o, a->name);
		if (a->n) {
			put(o, "(");
			pr_list(o, a->list, a->n, ", ");
			put(o, ")");
		}
		put(o, "] ");
	}
}

/* x with its attributes, if it has any (an item). */
static void fl_item(struct out *o, const struct node *x)
{
	if (x->attrs && x->attrs->n) {
		uint32_t last = x->attrs->list[x->attrs->n - 1]->sp.end;
		pr_attrs(o, x->attrs, o->src->t[tok_from(o, last)].sp.start);
	}
	pr(o, x);
}

enum {
	FL_PAD = 1,      /* "{ a, b }": a space inside the delimiters on one line */
	FL_COMMA = 2,    /* elements separated by commas */
	FL_TUPLE1 = 4,   /* a one-element tuple keeps its comma */
	FL_LINES = 8,    /* statements and items: always one per line */
};

/* The list v[0..n) between the delimiter of kind ok first found at or
 * after offset from and its closer, as the source breaks it: an element
 * that starts a line there starts one here, at one more indentation; a
 * closer on its own line stays on its own line, after a comma. */
static void fl_delim(struct out *o, uint32_t from, enum tok_kind ok, const char *open,
		     const char *close, struct node *const *v, uint32_t n, int flags)
{
	uint32_t oi = tok_find(o, from, ok), zi = tok_close(o, oi);
	uint32_t a = o->src->t[oi].sp.end, z = o->src->t[zi].sp.start;
	if (ok == TOK_LT && n) {
		/* The parser splits a `>>` that closes two lists in place, so
		 * the closer is found in the text: the `>` after the last one. */
		const char *t = o->src->text;
		z = x_end(v[n - 1]);
		while (z < o->src->len && t[z] != '>')
			z++;
	}
	put(o, open);
	if (n == 0) {
		struct fmt_src *f = o->src;
		lost_before(o, a);
		if (f->ci < f->ncm && f->cm[f->ci].start < z) {
			o->indent++;
			vbreak(o, a, z, 1, 1, 1);
		}
		put(o, close);
		return;
	}
	int broken = 0;
	uint32_t prev_end = a;
	for (uint32_t i = 0; i <= n && !broken; i++) {
		uint32_t s = i < n ? x_start(v[i]) : z;
		broken = has_nl(o, prev_end, s);
		if (i < n)
			prev_end = x_end(v[i]);
	}
	if (broken)
		o->indent++;
	uint32_t s0 = x_start(v[0]);
	if (has_nl(o, a, s0))
		vbreak(o, a, s0, 1, 0, 0);
	else if (flags & FL_PAD)
		put(o, " ");
	for (uint32_t i = 0, j = 0; i < n; i = j) {
		/* A range of bit fields (pb0..pb5: 1) is one field per name in
		 * the tree, all with its span: it is printed as written. */
		for (j = i + 1; j < n && v[i]->kind == N_FIELD && v[j]->sp.start == v[i]->sp.start; j++)
			;
		if (j > i + 1)
			put_span(o, v[i]->sp);
		else
			fl_item(o, v[i]);
		uint32_t e = x_end(v[i]);
		/* An arm whose body is a block ends its line without a comma. */
		int block_arm = (v[i]->kind == N_ARM || v[i]->kind == N_SELECT_ARM) && v[i]->c &&
				v[i]->c->kind == N_BLOCK;
		if (j < n) {
			uint32_t s = x_start(v[j]);
			if ((flags & FL_COMMA) && !(block_arm && has_nl(o, e, s)))
				put(o, ",");
			if (has_nl(o, e, s))
				vbreak(o, e, s, 0, 0, 0);
			else if (flags & FL_LINES)
				put(o, "; ");   /* statements on one line, as written */
			else
				put(o, " ");
			continue;
		}
		if (has_nl(o, e, z)) {
			if ((flags & FL_COMMA) && !block_arm)
				put(o, ",");
			vbreak(o, e, z, 0, 1, 1);
		} else {
			if ((flags & FL_TUPLE1) && n == 1)
				put(o, ",");
			if (flags & FL_PAD)
				put(o, " ");
			if (broken)
				o->indent--;
		}
	}
	put(o, close);
}

/* The break the source may have after an operator, between a and b. */
static void fl_cont(struct out *o, uint32_t a, const struct node *rhs)
{
	if (o->src && has_nl(o, a, x_start(rhs))) {
		o->indent++;
		vbreak(o, a, x_start(rhs), 0, 0, 0);
		pr(o, rhs);
		o->indent--;
		return;
	}
	put(o, " ");
	pr(o, rhs);
}

/* Prints x into a fresh buffer in arena a, if it fits on one line in at
 * most limit bytes; returns NULL otherwise. The render stops as soon as it
 * cannot fit, so trying a one-line form costs O(limit), not the size of x:
 * nested blocks would otherwise render their contents once per level. */
static char *render_line(arena *a, const struct node *x, size_t limit, size_t *len)
{
	struct out t = {0};
	t.a = a;
	t.limit = limit;
	put(&t, "");
	pr(&t, x);
	if (t.over)
		return NULL;
	*len = t.n;
	return t.s;
}

/* Statements, as a block body after an opening `{` (and, for a trailing
 * block, its parameters). */
static void pr_body(struct out *o, struct node *const *v, uint32_t n)
{
	if (n == 0) {
		put(o, "}");
		return;
	}
	if (n == 1) {
		size_t len = 0;
		char *s = render_line(o->a, v[0], INLINE_MAX, &len);
		size_t col = o->n;
		while (col > 0 && o->s[col - 1] != '\n')
			col--;
		col = col == 0 ? o->col0 + o->n : o->n - col;
		int one_line = s && col + len + 3 <= LINE_MAX;
		if (one_line) {
			put(o, " ");
			put_n(o, s, len);
			put(o, " }");
		}
		if (one_line)
			return;
	}
	o->indent++;
	for (uint32_t i = 0; i < n; i++) {
		nl(o);
		pr(o, v[i]);
	}
	o->indent--;
	nl(o);
	put(o, "}");
}

static void pr_block(struct out *o, const struct node *b)
{
	if (o->src) {
		fl_delim(o, b->sp.start, TOK_LBRACE, "{", "}", b->list, b->n, FL_PAD | FL_LINES);
		return;
	}
	put(o, "{");
	pr_body(o, b->list, b->n);
}

/* `{` elements, one per line with a trailing comma `}`. */
static void pr_lines(struct out *o, struct node *const *v, uint32_t n)
{
	put(o, "{");
	if (n == 0) {
		put(o, "}");
		return;
	}
	o->indent++;
	for (uint32_t i = 0; i < n; i++) {
		nl(o);
		pr(o, v[i]);
		put(o, ",");
	}
	o->indent--;
	nl(o);
	put(o, "}");
}

/* `{ a, b }` on one line. */
static void pr_inline_braces(struct out *o, struct node *const *v, uint32_t n)
{
	if (n == 0) {
		put(o, "{}");
		return;
	}
	put(o, "{ ");
	pr_list(o, v, n, ", ");
	put(o, " }");
}

/* The attributes of an item that starts (after them) at next; in fmt mode
 * each stays on its line or on the item's, as in the source. */
static void pr_attrs(struct out *o, const struct node *attrs, uint32_t next)
{
	if (!attrs)
		return;
	for (uint32_t i = 0; i < attrs->n; i++) {
		const struct node *a = attrs->list[i];
		put(o, "#[");
		put(o, a->name);
		if (a->n && o->src) {
			fl_delim(o, a->nsp.end, TOK_LPAREN, "(", ")", a->list, a->n, FL_COMMA);
		} else if (a->n) {
			put(o, "(");
			pr_list(o, a->list, a->n, ", ");
			put(o, ")");
		}
		put(o, "]");
		if (o->src) {
			uint32_t b = i + 1 < attrs->n ? attrs->list[i + 1]->sp.start : next;
			if (has_nl(o, a->sp.end, b))
				vbreak(o, a->sp.end, b, 0, 0, 0);
			else
				put(o, " ");
			continue;
		}
		nl(o);
	}
}

static void pr_generics(struct out *o, const struct node *g)
{
	if (!g)
		return;
	if (o->src) {
		fl_delim(o, g->sp.start, TOK_LT, "<", ">", g->list, g->n, FL_COMMA);
		return;
	}
	put(o, "<");
	for (uint32_t i = 0; i < g->n; i++) {
		if (i)
			put(o, ", ");
		put(o, g->list[i]->name);
		if (g->list[i]->a) {
			put(o, ": ");
			pr(o, g->list[i]->a);
		}
	}
	put(o, ">");
}

/* core N { items } (docs/cores.md §1): its async fn main, which is the
 * block itself (toks[0] where it starts), and its #[isr] fns, the
 * parser's copies named core.N.NAME that follow it in the file, in the
 * order of the source. */
/* The item-form core blocks of the file being printed, each with the
 * #[isr] fns that follow it there (set by pr_items). */
static struct core_ent {
	const struct node *core;
	struct node *const *isrs;
	uint32_t n;
} core_tab[4];
static uint32_t ncore_tab;

static void pr_core_items(struct out *o, const struct node *x)
{
	struct node *const *isrs = NULL;
	uint32_t nisrs = 0;
	for (uint32_t i = 0; i < ncore_tab; i++)
		if (core_tab[i].core == x) {
			isrs = core_tab[i].isrs;
			nisrs = core_tab[i].n;
		}
	uint32_t n = nisrs + 1;
	struct node **v = arena_alloc(o->a, n * sizeof *v);
	struct node *m = arena_alloc(o->a, sizeof *m);
	memset(m, 0, sizeof *m);
	m->kind = N_FN;
	m->flags = NF_ASYNC;
	m->name = "main";
	m->sp = (span){x->toks[0].sp.file, x->toks[0].sp.start, x->c ? x->c->sp.end : x->toks[0].sp.end};
	m->nsp = x->toks[0].sp;
	m->b = x->b;
	m->c = x->c;
	uint32_t k = 0;
	for (uint32_t i = 0; i < nisrs; i++) {
		struct node *h = arena_alloc(o->a, sizeof *h);
		*h = *isrs[i];
		const char *dot = strchr(h->name + 5, '.');
		h->name = dot ? dot + 1 : h->name;
		if (m && x_start(h) > m->sp.start) {
			v[k++] = m;
			m = NULL;
		}
		v[k++] = h;
	}
	if (m)
		v[k++] = m;
	if (o->src) {
		fl_delim(o, x->aux.end, TOK_LBRACE, "{", "}", v, n, FL_PAD | FL_LINES);
		return;
	}
	put(o, "{");
	o->indent++;
	nl(o);
	pr_items(o, v, n);
	o->indent--;
	nl(o);
	put(o, "}");
}

static void pr_fn(struct out *o, const struct node *x)
{
	if (x->op == TOK_KW_CORE) {   /* core N { … } (docs/cores.md §1) */
		put(o, "core ");
		put_span(o, x->aux);
		put(o, " ");
		if (!x->toks) {
			pr_block(o, x->c);
			return;
		}
		pr_core_items(o, x);
		return;
	}
	if (x->flags & NF_PUB)
		put(o, "pub ");
	if ((x->flags & NF_EXTERN) && x->op != TOK_LBRACE) {
		put(o, "extern ");
		if (x->aux.end > x->aux.start) {
			put_span(o, x->aux);
			put(o, " ");
		}
	}
	if (x->flags & NF_ASYNC)
		put(o, "async ");
	put(o, "fn ");
	put(o, x->name);
	pr_generics(o, x->a);
	if (o->src) {
		uint32_t from = x->a ? x_end(x->a) : x->nsp.end;
		uint32_t close = tok_close(o, tok_find(o, from, TOK_LPAREN));
		fl_delim(o, from, TOK_LPAREN, "(", ")", x->list, x->n, FL_COMMA);
		uint32_t ce = o->src->t[close].sp.end;
		uint32_t arrow = x->b ? o->src->t[tok_find(o, ce, TOK_ARROW)].sp.start : 0;
		if (x->b && has_nl(o, ce, arrow)) {
			o->indent++;
			vbreak(o, ce, arrow, 0, 0, 0);
			put(o, "-> ");
			pr(o, x->b);
			o->indent--;
		} else if (x->b) {
			put(o, " -> ");
			pr(o, x->b);
		}
	} else {
		put(o, "(");
		pr_list(o, x->list, x->n, ", ");
		put(o, ")");
		if (x->b) {
			put(o, " -> ");
			pr(o, x->b);
		}
	}
	if (x->c) {
		put(o, " ");
		pr_block(o, x->c);
	}
}

static void pr_param(struct out *o, const struct node *x)
{
	if (x->flags & NF_VAR)
		put(o, "var ");
	if (x->flags & NF_REF)
		put(o, x->flags & NF_MUT ? "&mut " : "&");
	put(o, x->name);
	if (x->a) {
		put(o, ": ");
		pr(o, x->a);
	}
	if (x->b) {
		put(o, " = ");
		pr(o, x->b);
	}
}

static void pr_fn_lit(struct out *o, const struct node *t, const struct node *name);

static void pr_binding(struct out *o, const struct node *x)
{
	if (x->op == TOK_KW_FN && x->c && x->c->kind == N_TRAILING) {   /* a local fn */
		pr_fn_lit(o, x->c, x->a);
		return;
	}
	if (x->flags & NF_PUB)
		put(o, "pub ");
	put_tok(o, (enum tok_kind)x->op);
	if (x->flags & NF_SHARED)
		put(o, " shared");
	if (x->flags & NF_VAR)
		put(o, " var");
	put(o, " ");
	pr(o, x->a);
	if (x->b) {
		put(o, ": ");
		pr(o, x->b);
	}
	if (x->d) {
		put(o, " in ");
		pr(o, x->d);
	}
	if (x->c) {
		put(o, " =");
		fl_cont(o, x->d ? x_end(x->d) : x->b ? x_end(x->b) : x_end(x->a), x->c);
	}
	if (x->n) {  /* max = N on a growing array (docs/stacks.md §2) */
		put(o, " max = ");
		pr(o, x->list[0]);
	}
}

static void pr_use_tree(struct out *o, const struct node *x)
{
	pr_list(o, x->list, x->n, ".");
	if (x->a && o->src) {
		fl_delim(o, x_end(x->list[x->n - 1]), TOK_LBRACE, ".{", "}", x->a->list, x->a->n, FL_COMMA);
	} else if (x->a) {
		put(o, ".{");
		pr_list(o, x->a->list, x->a->n, ", ");
		put(o, "}");
	}
	if (x->name) {
		put(o, " as ");
		put(o, x->name);
	}
}

static void pr_type_array(struct out *o, const struct node *x)
{
	put(o, "[");
	pr(o, x->a);
	switch (x->op) {
	case 0: break;
	case TOK_SEMI: put(o, "; "); pr(o, x->b); break;
	case TOK_DOTDOT: put(o, "; .."); pr(o, x->b); break;
	case TOK_GROW: put(o, "; >.."); break;
	case TOK_GROW_SHRINK: put(o, "; >..<"); break;
	}
	put(o, "]");
}

static void pr_type_ref(struct out *o, const struct node *x)
{
	put(o, x->flags & NF_OPT ? "?&" : "&");
	if (x->c) {
		put(o, "<");
		pr(o, x->c);
		if (x->d) {
			put(o, " in ");
			pr(o, x->d);
		}
		put(o, "> ");
	} else {
		if (x->flags & NF_MUT)
			put(o, "mut ");
		if (x->b) {
			pr(o, x->b);
			put(o, " ");
		}
	}
	pr(o, x->a);
}

static void pr_if(struct out *o, const struct node *x)
{
	put(o, "if ");
	pr(o, x->a);
	put(o, " ");
	pr_block(o, x->b);
	if (x->c) {
		put(o, " else ");
		if (x->c->kind == N_IF)
			pr_if(o, x->c);
		else
			pr_block(o, x->c);
	}
}

/* fn(x: T) -> R { body }, or with name a local fn: fn name(x: T) … (a
 * TRAILING with op TOK_KW_FN, docs/concept.md). */
static void pr_fn_lit(struct out *o, const struct node *t, const struct node *name)
{
	put(o, "fn");
	if (name) {
		put(o, " ");
		pr(o, name);
	}
	if (o->src) {
		uint32_t from = name ? x_end(name) : t->sp.start;
		uint32_t close = tok_close(o, tok_find(o, from, TOK_LPAREN));
		fl_delim(o, from, TOK_LPAREN, "(", ")", t->list, t->n, FL_COMMA);
		uint32_t ce = o->src->t[close].sp.end;
		uint32_t arrow = t->b ? o->src->t[tok_find(o, ce, TOK_ARROW)].sp.start : 0;
		if (t->b && has_nl(o, ce, arrow)) {
			o->indent++;
			vbreak(o, ce, arrow, 0, 0, 0);
			put(o, "-> ");
			pr(o, t->b);
			o->indent--;
		} else if (t->b) {
			put(o, " -> ");
			pr(o, t->b);
		}
	} else {
		put(o, "(");
		pr_list(o, t->list, t->n, ", ");
		put(o, ")");
		if (t->b) {
			put(o, " -> ");
			pr(o, t->b);
		}
	}
	if (t->a) {
		put(o, " ");
		pr_block(o, t->a);
	}
}

static void pr_trailing(struct out *o, const struct node *t)
{
	if (t->op == TOK_KW_FN) {
		pr_fn_lit(o, t, NULL);
		return;
	}
	if (o->src && t->n) {
		put(o, "{ ");
		pr_list(o, t->list, t->n, ", ");
		put(o, " =>");
		uint32_t arrow = tok_find(o, x_end(t->list[t->n - 1]), TOK_FAT_ARROW);
		uint32_t open = tok_find(o, t->sp.start, TOK_LBRACE);
		/* The body between `=>` and the closer: as a block from `=>`. */
		struct fmt_src *f = o->src;
		uint32_t zi = tok_close(o, open);
		uint32_t a = f->t[arrow].sp.end, z = f->t[zi].sp.start;
		struct node *const *v = t->a->list;
		uint32_t n = t->a->n;
		int broken = n > 1 || (n && (has_nl(o, a, x_start(v[0])) || has_nl(o, x_end(v[n - 1]), z)));
		if (!n) {
			put(o, " }");
			return;
		}
		if (!broken) {
			put(o, " ");
			pr(o, v[0]);
			put(o, " }");
			return;
		}
		o->indent++;
		for (uint32_t i = 0; i < n; i++) {
			uint32_t pe = i ? x_end(v[i - 1]) : a, s0 = x_start(v[i]);
			if (has_nl(o, pe, s0))
				vbreak(o, pe, s0, i == 0, 0, 0);
			else
				nl(o);
			pr(o, v[i]);
		}
		vbreak(o, x_end(v[n - 1]), z, 0, 1, 1);
		put(o, "}");
		return;
	}
	if (o->src) {
		fl_delim(o, t->sp.start, TOK_LBRACE, "{", "}", t->a->list, t->a->n, FL_PAD | FL_LINES);
		return;
	}
	put(o, "{");
	if (t->n) {
		put(o, " ");
		pr_list(o, t->list, t->n, ", ");
		put(o, " =>");
		if (t->a->n == 0)
			put(o, " ");
	}
	pr_body(o, t->a->list, t->a->n);
}

static void pr_opaque(struct out *o, const struct node *x)
{
	if (x->flags & NF_PUB)
		put(o, "pub ");
	if (x->kind == N_PROGRAM)
		put(o, "program");
	else if (x->kind == N_SHADER)
		put(o, "shader");
	else
		put_tok(o, (enum tok_kind)x->op);
	put(o, " ");
	put_span(o, x->aux);
	put(o, " ");
	span body = {x->toks[0].sp.file, x->toks[0].sp.start, x->toks[x->ntoks - 1].sp.end};
	put_span(o, body);
	if (o->src)   /* the comments inside are printed with it */
		while (o->src->ci < o->src->ncm && o->src->cm[o->src->ci].start < body.end)
			o->src->ci++;
}

static void pr(struct out *o, const struct node *x)
{
	if (o->over)
		return;
	switch ((enum node_kind)x->kind) {
	case N_ERROR: put(o, "<error>"); break;
	case N_FILE:
		ncore_tab = 0;   /* a file's own core blocks (pr_core_items) */
		pr_items(o, x->list, x->n);
		break;
	case N_ATTR: break;
	case N_USE:
		if (x->flags & NF_PUB)
			put(o, "pub ");
		put(o, "use ");
		pr_use_tree(o, x->a);
		break;
	case N_USE_TREE: pr_use_tree(o, x); break;
	case N_USE_GROUP:
		if (o->src)
			fl_delim(o, x->sp.start, TOK_LBRACE, "{", "}", x->list, x->n, FL_PAD | FL_COMMA);
		else
			pr_inline_braces(o, x->list, x->n);
		break;
	case N_FN: pr_fn(o, x); break;
	case N_PARAM: pr_param(o, x); break;
	case N_GENERICS: pr_generics(o, x); break;
	case N_GENERIC:
		put(o, x->name);
		if (o->src && x->a) {   /* fmt prints a generic list element by element */
			put(o, ": ");
			pr(o, x->a);
		}
		break;
	case N_BINDING: pr_binding(o, x); break;
	case N_STRUCT:
		if (x->flags & NF_PUB)
			put(o, "pub ");
		if (x->flags & NF_AFFINE)
			put(o, "affine ");
		put(o, "struct ");
		put(o, x->name);
		pr_generics(o, x->a);
		if (x->b) {
			put(o, " ");
			pr(o, x->b);
		}
		put(o, " ");
		if (o->src)
			fl_delim(o, x->b ? x_end(x->b) : x->a ? x_end(x->a) : x->nsp.end, TOK_LBRACE, "{", "}",
				 x->list, x->n, FL_PAD | FL_COMMA);
		else
			pr_lines(o, x->list, x->n);
		break;
	case N_FIELD:
		pr_inline_attrs(o, x);
		if (x->flags & NF_PUB)
			put(o, "pub ");
		put(o, x->name);
		put(o, ": ");
		pr(o, x->a);
		break;
	case N_ENUM:
		if (x->flags & NF_PUB)
			put(o, "pub ");
		put(o, "enum ");
		put(o, x->name);
		pr_generics(o, x->a);
		put(o, " ");
		if (o->src)
			fl_delim(o, x->a ? x_end(x->a) : x->nsp.end, TOK_LBRACE, "{", "}", x->list, x->n,
				 FL_PAD | FL_COMMA);
		else
			pr_lines(o, x->list, x->n);
		break;
	case N_VARIANT:
		pr_inline_attrs(o, x);
		put(o, x->name);
		if ((x->flags & (NF_RECORD | NF_TUPLE)) && o->src) {
			int rec = (x->flags & NF_RECORD) != 0;
			if (rec)
				put(o, " ");
			fl_delim(o, x->nsp.end, rec ? TOK_LBRACE : TOK_LPAREN, rec ? "{" : "(", rec ? "}" : ")",
				 x->list, x->n, FL_COMMA | (rec ? FL_PAD : 0));
		} else if (x->flags & NF_RECORD) {
			put(o, " ");
			pr_inline_braces(o, x->list, x->n);
		} else if (x->flags & NF_TUPLE) {
			put(o, "(");
			pr_list(o, x->list, x->n, ", ");
			put(o, ")");
		}
		if (x->a) {
			put(o, " = ");
			pr(o, x->a);
		}
		break;
	case N_TYPE_ALIAS:
		if (x->flags & NF_PUB)
			put(o, "pub ");
		put(o, "type ");
		put(o, x->name);
		pr_generics(o, x->a);
		put(o, " = ");
		pr(o, x->b);
		break;
	case N_TRAIT:
		if (x->flags & NF_PUB)
			put(o, "pub ");
		put(o, "trait ");
		put(o, x->name);
		pr_generics(o, x->a);
		if (o->src) {
			put(o, " ");
			fl_delim(o, x->a ? x_end(x->a) : x->nsp.end, TOK_LBRACE, "{", "}", x->list, x->n,
				 FL_PAD | FL_LINES);
			break;
		}
		put(o, " {");
		if (x->n) {
			o->indent++;
			nl(o);
			pr_items(o, x->list, x->n);
			o->indent--;
			nl(o);
		}
		put(o, "}");
		break;
	case N_REG:
		if (x->flags & NF_PUB)
			put(o, "pub ");
		put(o, "reg ");
		put(o, x->name);
		put(o, " @");
		pr(o, x->a);
		put(o, " : ");
		pr(o, x->b);
		if (x->c || x->n)
			put(o, " access");
		if (x->c) {
			put(o, " ");
			pr(o, x->c);
		}
		if (x->n && o->src) {
			put(o, " ");
			fl_delim(o, x_end(x->c ? x->c : x->b), TOK_LBRACE, "{", "}", x->list, x->n,
				 FL_PAD | FL_COMMA);
		} else if (x->n) {
			put(o, " ");
			pr_inline_braces(o, x->list, x->n);
		}
		break;
	case N_OPAQUE: case N_PROGRAM: case N_SHADER: pr_opaque(o, x); break;
	case N_SH_BIND: case N_SH_STAGE: break;
	case N_PROG_CLOCK: case N_PROG_PINS: case N_PROG_STREAM: case N_PROG_FLAG: break;
	case N_BLOCK: pr_block(o, x); break;
	case N_TRAILING: pr_trailing(o, x); break;
	case N_ASSIGN:
		pr(o, x->a);
		put(o, " ");
		put_tok(o, (enum tok_kind)x->op);
		fl_cont(o, x_end(x->a), x->b);
		break;
	case N_RETURN:
		put(o, "return");
		if (x->a) {
			put(o, " ");
			pr(o, x->a);
		}
		if (x->b) {
			put(o, " from ");
			pr(o, x->b);
		}
		break;
	case N_BREAK:
		put(o, "break");
		if (x->a) {
			put(o, " ");
			pr(o, x->a);
		}
		break;
	case N_CONTINUE: put(o, "continue"); break;
	case N_IF: pr_if(o, x); break;
	case N_LET_COND:
		put(o, "let ");
		pr(o, x->a);
		put(o, " = ");
		pr(o, x->b);
		break;
	case N_WHILE:
		put(o, "while ");
		pr(o, x->a);
		put(o, " ");
		pr_block(o, x->b);
		break;
	case N_FOR:
		put(o, "for ");
		if (x->d) {
			pr(o, x->d);
			put(o, ", ");
		}
		pr(o, x->a);
		put(o, " in ");
		pr(o, x->b);
		put(o, " ");
		pr_block(o, x->c);
		break;
	case N_LOOP:
		put(o, "loop ");
		pr_block(o, x->a);
		break;
	case N_MATCH:
		put(o, "match ");
		pr(o, x->a);
		put(o, " ");
		if (o->src)
			fl_delim(o, x_end(x->a), TOK_LBRACE, "{", "}", x->list, x->n, FL_PAD | FL_COMMA);
		else
			pr_lines(o, x->list, x->n);
		break;
	case N_ARM:
		pr(o, x->a);
		if (x->b) {
			put(o, " if ");
			pr(o, x->b);
		}
		put(o, " =>");
		fl_cont(o, x_end(x->b ? x->b : x->a), x->c);
		break;
	case N_SELECT:
		put(o, "select ");
		if (o->src)
			fl_delim(o, x->sp.start, TOK_LBRACE, "{", "}", x->list, x->n, FL_PAD | FL_COMMA);
		else
			pr_lines(o, x->list, x->n);
		break;
	case N_SELECT_ARM:
		pr(o, x->a);
		put(o, " = ");
		pr(o, x->b);
		put(o, " =>");
		fl_cont(o, x_end(x->b), x->c);
		break;
	case N_IDENT: put(o, x->name); break;
	case N_INT: case N_DECIMAL: case N_STRING: case N_BYTE: case N_BYTES:
		put_span(o, x->sp);
		break;
	case N_BOOL: put_tok(o, (enum tok_kind)x->op); break;
	case N_UNDEFINED: put(o, "undefined"); break;
	case N_SELF: put(o, "self"); break;
	case N_PAREN:
		if (o->src) {
			fl_delim(o, x->sp.start, TOK_LPAREN, "(", ")", &x->a, 1, 0);
			break;
		}
		put(o, "(");
		pr(o, x->a);
		put(o, ")");
		break;
	case N_TUPLE: case N_TY_TUPLE:
		if (o->src) {
			fl_delim(o, x->sp.start, TOK_LPAREN, "(", ")", x->list, x->n,
				 FL_COMMA | (x->kind == N_TUPLE ? FL_TUPLE1 : 0));
			break;
		}
		put(o, "(");
		pr_list(o, x->list, x->n, ", ");
		if (x->n == 1 && x->kind == N_TUPLE)
			put(o, ",");
		put(o, ")");
		break;
	case N_ARRAY:
		if (o->src) {
			fl_delim(o, x->sp.start, TOK_LBRACKET, "[", "]", x->list, x->n, FL_COMMA);
			break;
		}
		put(o, "[");
		pr_list(o, x->list, x->n, ", ");
		put(o, "]");
		break;
	case N_ARRAY_REPEAT:
		put(o, "[");
		pr(o, x->a);
		put(o, "; ");
		pr(o, x->b);
		put(o, "]");
		break;
	case N_STRUCT_LIT:
		pr(o, x->a);
		put(o, " ");
		if (o->src)
			fl_delim(o, x_end(x->a), TOK_LBRACE, "{", "}", x->list, x->n, FL_PAD | FL_COMMA);
		else
			pr_inline_braces(o, x->list, x->n);
		break;
	case N_FIELD_INIT:
		if (x->flags & NF_AT)
			put(o, "@");
		put(o, x->name);
		if (x->a) {
			put(o, ": ");
			pr(o, x->a);
		}
		break;
	case N_BINARY:
		pr(o, x->a);
		put(o, " ");
		put_tok(o, (enum tok_kind)x->op);
		fl_cont(o, x_end(x->a), x->b);
		break;
	case N_UNARY:
		if (x->flags & NF_POSTFIX) {
			pr(o, x->a);
			put(o, ".await");
			break;
		}
		put_tok(o, (enum tok_kind)x->op);
		if (x->flags & NF_MUT)
			put(o, "mut ");
		else if (x->op == TOK_KW_AWAIT || x->op == TOK_KW_COMPTIME)
			put(o, " ");
		pr(o, x->a);
		break;
	case N_SPAWN:
		put(o, "spawn ");
		pr(o, x->a);
		break;
	case N_CAST:
		pr(o, x->a);
		put(o, " as ");
		pr(o, x->b);
		break;
	case N_RANGE:
		if (x->a)
			pr(o, x->a);
		put(o, "..");
		if (x->b)
			pr(o, x->b);
		break;
	case N_TRY:
		pr(o, x->a);
		put(o, "?");
		break;
	case N_CALL:
		pr(o, x->a);
		if (!(x->flags & NF_NOPAREN) && o->src) {
			fl_delim(o, x_end(x->a), TOK_LPAREN, "(", ")", x->list, x->n, FL_COMMA);
		} else if (!(x->flags & NF_NOPAREN)) {
			put(o, "(");
			pr_list(o, x->list, x->n, ", ");
			put(o, ")");
		}
		if (x->b) {
			put(o, " ");
			pr_trailing(o, x->b);
		}
		break;
	case N_NAMED_ARG:
		put(o, x->name);
		put(o, " = ");
		pr(o, x->a);
		break;
	case N_INDEX:
		pr(o, x->a);
		put(o, "[");
		pr(o, x->b);
		put(o, "]");
		break;
	case N_MEMBER:
		pr(o, x->a);
		put(o, ".");
		put(o, x->name);
		break;
	case N_INST:
		pr(o, x->a);
		if (o->src) {
			fl_delim(o, x_end(x->a), TOK_LT, "<", ">", x->list, x->n, FL_COMMA);
			break;
		}
		put(o, "<");
		pr_list(o, x->list, x->n, ", ");
		put(o, ">");
		break;
	case N_REST:
		put(o, "..");
		if (x->name)
			put(o, x->name);
		else if (x->a)  /* a struct update's base */
			pr(o, x->a);
		break;
	case N_TY_ARRAY: pr_type_array(o, x); break;
	case N_TY_REF: pr_type_ref(o, x); break;
	case N_TY_OPT:
		put(o, "?");
		pr(o, x->a);
		break;
	case N_TY_FN:
		if (x->flags & NF_ASYNC)
			put(o, "async ");
		if (o->src) {
			put(o, "fn");
			fl_delim(o, x->sp.start, TOK_LPAREN, "(", ")", x->list, x->n, FL_COMMA);
		} else {
			put(o, "fn(");
			pr_list(o, x->list, x->n, ", ");
			put(o, ")");
		}
		if (x->a) {
			put(o, " -> ");
			pr(o, x->a);
		}
		break;
	case N_TY_BITS:
		put(o, "bits(");
		pr(o, x->a);
		put(o, ") ");
		if (o->src)
			fl_delim(o, x_end(x->a), TOK_LBRACE, "{", "}", x->list, x->n, FL_PAD | FL_COMMA);
		else
			pr_inline_braces(o, x->list, x->n);
		break;
	case N_TY_SHARED:
		put(o, "shared ");
		pr(o, x->a);
		break;
	case N_TY_VARMODE:
		pr(o, x->a);
		put(o, "..");
		break;
	case N_TY_PTR:
		put(o, x->flags & NF_MUT ? "*mut " : "*");
		pr(o, x->a);
		break;
	case N_EXTERN:
		put(o, "extern ");
		if (x->aux.end > x->aux.start) {
			put_span(o, x->aux);
			put(o, " ");
		}
		if (o->src) {
			fl_delim(o, x->aux.end > x->aux.start ? x->aux.end : x->sp.start, TOK_LBRACE, "{", "}",
				 x->list, x->n, FL_PAD | FL_LINES);
			break;
		}
		put(o, "{");
		if (x->n) {
			o->indent++;
			nl(o);
			pr_items(o, x->list, x->n);
			o->indent--;
			nl(o);
		}
		put(o, "}");
		break;
	case N__COUNT: break;
	}
}

/* Items with their attributes, separated by a blank line unless both
 * neighbours are one-line items of the same kind (a run of use or const
 * lines stays together). */
static void fl_items(struct out *o, struct node *const *items, uint32_t n);

/* A copy of a core block's fn the parser put in the file (docs/cores.md
 * §1): the block prints it. */
static int hoisted(const struct node *x)
{
	if (x->kind == N_FN && x->op == TOK_KW_EXTERN)   /* an extern block's (docs/cabi.md §1) */
		return 1;
	return x->kind == N_FN && x->op != TOK_KW_CORE && x->name && !strncmp(x->name, "core.", 5);
}

static void pr_items(struct out *o, struct node *const *items, uint32_t n)
{
	uint32_t nh = 0;
	for (uint32_t i = 0; i < n; i++)
		nh += hoisted(items[i]);
	if (nh) {
		struct node **kept = arena_alloc(o->a, n * sizeof *kept);
		uint32_t m = 0;
		for (uint32_t i = 0; i < n; i++) {
			if (!hoisted(items[i]))
				kept[m++] = items[i];
			const struct node *c = items[i];
			if (c->kind == N_FN && c->op == TOK_KW_CORE && c->toks && ncore_tab < 4) {
				uint32_t j = i + 1;
				while (j < n && hoisted(items[j]))
					j++;
				core_tab[ncore_tab++] = (struct core_ent){c, items + i + 1, j - i - 1};
			}
		}
		items = kept;
		n = m;
	}
	if (o->src) {
		fl_items(o, items, n);
		return;
	}
	int prev_kind = -1, prev_short = 0;
	for (uint32_t i = 0; i < n; i++) {
		const struct node *it = items[i];
		struct out t = {0};
		t.a = o->a;
		t.indent = o->indent;
		t.col0 = (size_t)o->indent * 4;
		put(&t, "");
		pr_attrs(&t, it->attrs, 0);
		pr(&t, it);
		int is_short = !it->attrs && !memchr(t.s, '\n', t.n);
		int kind = it->kind == N_BINDING ? 1000 + it->op : it->kind;
		if (i) {
			if (!(is_short && prev_short && kind == prev_kind))
				put(o, "\n");
			nl(o);
		}
		put_n(o, t.s, t.n);
		prev_kind = kind;
		prev_short = is_short;
	}
}

/* The items of a file in fmt mode: the comments before the first, between
 * them and after the last are kept, and so is one blank line where the
 * source has one or more (none at the top). */
static void fl_items(struct out *o, struct node *const *items, uint32_t n)
{
	struct fmt_src *f = o->src;
	uint32_t start = n ? x_start(items[0]) : f->len, prev = 0;
	int any = 0;
	while (f->ci < f->ncm && f->cm[f->ci].start < start) {
		span c = f->cm[f->ci++];
		if (any) {
			if (has_blank(o, prev, c.start))
				put(o, "\n");
			nl(o);
		}
		put_comment(o, c);
		prev = c.end;
		any = 1;
	}
	if (any && n) {
		if (has_blank(o, prev, start))
			put(o, "\n");
		nl(o);
	}
	for (uint32_t i = 0; i < n; i++) {
		const struct node *it = items[i];
		if (i)
			vbreak(o, x_end(items[i - 1]), x_start(it), 0, 0, 0);
		fl_item(o, it);
	}
	if (n) {
		prev = x_end(items[n - 1]);
		uint32_t a = prev;
		lost_before(o, a);
		while (f->ci < f->ncm) {
			span c = f->cm[f->ci++];
			if (prev == a && !has_nl(o, a, c.start)) {
				put_trailing(o, c);
			} else {
				if (has_blank(o, prev, c.start))
					put(o, "\n");
				nl(o);
				put_comment(o, c);
			}
			prev = c.end;
		}
	}
}

char *ast_format(arena *a, const struct node *root, const struct token *toks, uint32_t ntoks,
		 size_t *len, span *lost, uint32_t *nlost)
{
	const struct source_file *sf = diag_file(root->sp.file);
	struct fmt_src f = {sf->text, sf->len, toks, ntoks, NULL, 0, 0, 0, {0, 0, 0}};
	uint32_t cap = 16;
	f.cm = arena_alloc(a, cap * sizeof *f.cm);
	for (uint32_t i = 0, from = 0; i <= ntoks; i++) {
		uint32_t to = i < ntoks ? toks[i].sp.start : sf->len;
		for (uint32_t j = from; j + 1 < to; j++) {
			if (sf->text[j] != '/' || sf->text[j + 1] != '/')
				continue;
			uint32_t e = j;
			while (e < sf->len && sf->text[e] != '\n')
				e++;
			if (f.ncm == cap) {
				span *bigger = arena_alloc(a, 2 * cap * sizeof *bigger);
				memcpy(bigger, f.cm, cap * sizeof *bigger);
				f.cm = bigger;
				cap *= 2;
			}
			f.cm[f.ncm++] = (span){root->sp.file, j, e};
			j = e;
		}
		if (i < ntoks && toks[i].sp.end > from)
			from = toks[i].sp.end;
	}
	struct out o = {0};
	o.a = a;
	o.src = &f;
	put(&o, "");
	pr(&o, root);
	if (o.n)
		put(&o, "\n");
	lost_before(&o, sf->len + 1);
	*lost = f.lost;
	*nlost = f.nlost;
	if (len)
		*len = o.n;
	return o.s;
}

char *ast_print(arena *a, const struct node *root, size_t *len)
{
	struct out o = {0};
	o.a = a;
	put(&o, "");
	pr(&o, root);
	if (o.n)
		put(&o, "\n");
	if (len)
		*len = o.n;
	return o.s;
}

/* ---- dump ---------------------------------------------------------------- */

static const char *const slot_names[N__COUNT][4] = {
#define X(name, dump, a, b, c, d) [N_##name] = {a, b, c, d},
	NODE_KINDS(X)
#undef X
};

static const char *const flag_names[] = {
#define X(name, s) s,
	NODE_FLAGS(X)
#undef X
};

static void dump(struct out *o, const struct node *x)
{
	put(o, "(");
	put(o, node_kind_name((enum node_kind)x->kind));
	if (x->name) {
		put(o, " ");
		put(o, x->name);
	}
	if (x->op) {
		put(o, " ");
		put(o, tok_name((enum tok_kind)x->op));
	}
	for (unsigned f = 0; f < sizeof flag_names / sizeof flag_names[0]; f++) {
		if (x->flags & (1u << f)) {
			put(o, " ");
			put(o, flag_names[f]);
		}
	}
	switch (x->kind) {
	case N_INT: case N_DECIMAL: case N_STRING: case N_BYTE: case N_BYTES:
		put(o, " ");
		put_span(o, x->sp);
		break;
	default:
		break;
	}
	if (x->aux.end > x->aux.start) {
		put(o, " ");
		put_span(o, x->aux);
	}
	if ((x->kind == N_OPAQUE || x->kind == N_PROGRAM || x->kind == N_SH_STAGE) && x->ntoks) {
		put(o, " {");
		for (uint32_t i = 1; i + 1 < x->ntoks; i++) {
			if (x->toks[i].kind == TOK_NEWLINE)
				continue;
			put(o, " ");
			put_span(o, x->toks[i].sp);
		}
		put(o, " }");
	}
	o->indent++;
	if (x->attrs) {
		nl(o);
		put(o, "attrs:");
		for (uint32_t i = 0; i < x->attrs->n; i++) {
			put(o, " ");
			dump(o, x->attrs->list[i]);
		}
	}
	const struct node *slots[4] = {x->a, x->b, x->c, x->d};
	for (int i = 0; i < 4; i++) {
		if (!slots[i])
			continue;
		nl(o);
		put(o, slot_names[x->kind][i] ? slot_names[x->kind][i] : "?");
		put(o, ": ");
		dump(o, slots[i]);
	}
	for (uint32_t i = 0; i < x->n; i++) {
		nl(o);
		dump(o, x->list[i]);
	}
	o->indent--;
	put(o, ")");
}

char *ast_dump(arena *a, const struct node *root, size_t *len)
{
	struct out o = {0};
	o.a = a;
	put(&o, "");
	dump(&o, root);
	put(&o, "\n");
	if (len)
		*len = o.n;
	return o.s;
}
