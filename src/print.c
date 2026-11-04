/* Pretty-printer (tree back to Mote source) and S-expression dump.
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

static void pr_attrs(struct out *o, const struct node *attrs)
{
	if (!attrs)
		return;
	for (uint32_t i = 0; i < attrs->n; i++) {
		const struct node *a = attrs->list[i];
		put(o, "#[");
		put(o, a->name);
		if (a->n) {
			put(o, "(");
			pr_list(o, a->list, a->n, ", ");
			put(o, ")");
		}
		put(o, "]");
		nl(o);
	}
}

static void pr_generics(struct out *o, const struct node *g)
{
	if (!g)
		return;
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

static void pr_fn(struct out *o, const struct node *x)
{
	if (x->flags & NF_PUB)
		put(o, "pub ");
	if (x->flags & NF_EXTERN) {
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
	put(o, "(");
	pr_list(o, x->list, x->n, ", ");
	put(o, ")");
	if (x->b) {
		put(o, " -> ");
		pr(o, x->b);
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

static void pr_binding(struct out *o, const struct node *x)
{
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
		put(o, " = ");
		pr(o, x->c);
	}
}

static void pr_use_tree(struct out *o, const struct node *x)
{
	pr_list(o, x->list, x->n, ".");
	if (x->a) {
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

static void pr_trailing(struct out *o, const struct node *t)
{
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
	put_tok(o, (enum tok_kind)x->op);
	put(o, " ");
	put_span(o, x->aux);
	put(o, " ");
	span body = {x->toks[0].sp.file, x->toks[0].sp.start, x->toks[x->ntoks - 1].sp.end};
	put_span(o, body);
}

static void pr(struct out *o, const struct node *x)
{
	if (o->over)
		return;
	switch ((enum node_kind)x->kind) {
	case N_ERROR: put(o, "<error>"); break;
	case N_FILE: pr_items(o, x->list, x->n); break;
	case N_ATTR: break;
	case N_USE:
		if (x->flags & NF_PUB)
			put(o, "pub ");
		put(o, "use ");
		pr_use_tree(o, x->a);
		break;
	case N_USE_TREE: pr_use_tree(o, x); break;
	case N_USE_GROUP: pr_inline_braces(o, x->list, x->n); break;
	case N_FN: pr_fn(o, x); break;
	case N_PARAM: pr_param(o, x); break;
	case N_GENERICS: pr_generics(o, x); break;
	case N_GENERIC: put(o, x->name); break;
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
		pr_lines(o, x->list, x->n);
		break;
	case N_FIELD:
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
		pr_lines(o, x->list, x->n);
		break;
	case N_VARIANT:
		put(o, x->name);
		if (x->flags & NF_RECORD) {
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
		if (x->n) {
			put(o, " ");
			pr_inline_braces(o, x->list, x->n);
		}
		break;
	case N_OPAQUE: pr_opaque(o, x); break;
	case N_BLOCK: pr_block(o, x); break;
	case N_TRAILING: pr_trailing(o, x); break;
	case N_ASSIGN:
		pr(o, x->a);
		put(o, " ");
		put_tok(o, (enum tok_kind)x->op);
		put(o, " ");
		pr(o, x->b);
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
		pr_lines(o, x->list, x->n);
		break;
	case N_ARM:
		pr(o, x->a);
		if (x->b) {
			put(o, " if ");
			pr(o, x->b);
		}
		put(o, " => ");
		pr(o, x->c);
		break;
	case N_SELECT:
		put(o, "select ");
		pr_lines(o, x->list, x->n);
		break;
	case N_SELECT_ARM:
		pr(o, x->a);
		put(o, " = ");
		pr(o, x->b);
		put(o, " => ");
		pr(o, x->c);
		break;
	case N_IDENT: put(o, x->name); break;
	case N_INT: case N_DECIMAL: case N_STRING: case N_BYTE: case N_BYTES:
		put_span(o, x->sp);
		break;
	case N_BOOL: put_tok(o, (enum tok_kind)x->op); break;
	case N_UNDEFINED: put(o, "undefined"); break;
	case N_SELF: put(o, "self"); break;
	case N_PAREN:
		put(o, "(");
		pr(o, x->a);
		put(o, ")");
		break;
	case N_TUPLE: case N_TY_TUPLE:
		put(o, "(");
		pr_list(o, x->list, x->n, ", ");
		if (x->n == 1 && x->kind == N_TUPLE)
			put(o, ",");
		put(o, ")");
		break;
	case N_ARRAY:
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
		put(o, " ");
		pr(o, x->b);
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
		if (!(x->flags & NF_NOPAREN)) {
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
		put(o, "<");
		pr_list(o, x->list, x->n, ", ");
		put(o, ">");
		break;
	case N_REST:
		put(o, "..");
		if (x->name)
			put(o, x->name);
		break;
	case N_TY_ARRAY: pr_type_array(o, x); break;
	case N_TY_REF: pr_type_ref(o, x); break;
	case N_TY_OPT:
		put(o, "?");
		pr(o, x->a);
		break;
	case N_TY_FN:
		put(o, "fn(");
		pr_list(o, x->list, x->n, ", ");
		put(o, ")");
		if (x->a) {
			put(o, " -> ");
			pr(o, x->a);
		}
		break;
	case N_TY_BITS:
		put(o, "bits(");
		pr(o, x->a);
		put(o, ") ");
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
	case N__COUNT: break;
	}
}

/* Items with their attributes, separated by a blank line unless both
 * neighbours are one-line items of the same kind (a run of use or const
 * lines stays together). */
static void pr_items(struct out *o, struct node *const *items, uint32_t n)
{
	int prev_kind = -1, prev_short = 0;
	for (uint32_t i = 0; i < n; i++) {
		const struct node *it = items[i];
		struct out t = {0};
		t.a = o->a;
		t.indent = o->indent;
		t.col0 = (size_t)o->indent * 4;
		put(&t, "");
		pr_attrs(&t, it->attrs);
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
	if (x->kind == N_OPAQUE) {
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
