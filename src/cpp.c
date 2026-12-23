/* The C preprocessor of the bundled C parser (docs/cparse.md §2, §7.3).
 *
 * Translation phases 1 to 4 of C11 5.1.1.2 over the headers given: lines
 * spliced, comments removed, pp-tokens made, directives carried out and
 * macros expanded. What comes out is one array of tokens for
 * src/cparse.c. Memory is the table's arena; a second arena holds the
 * token lists of the expansion in progress and is rewound between
 * top-level tokens. Every loop is bounded by a CPP_MAX_* limit, and
 * passing one is an error that names it and ends the run. */

#define _XOPEN_SOURCE 700  /* realpath */

#include "cparse.h"
#include "path.h"

#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CPP_MAX_CONDS 256              /* #if groups open at once, over all files */
#define MACRO_BUCKETS 4096

struct src {
	const char *s;
	uint32_t len, pos;
};

struct cpp_file {
	const char *path;      /* as shown */
	const char *key;       /* the canonical path, interned; the name of a bundled header */
	uint32_t id;           /* diag's */
	uint8_t builtin, once;
	int dir_index;         /* where it was found: -1 beside its includer or named on the
				* command line, else the index of the directory, o->ndirs
				* for the bundled headers */
};

struct lexer {
	struct src c;
	uint32_t file;
	uint8_t bol, has_peek;
	struct ctok peek;
	struct cpp_file *f;
	uint32_t cond_base;
};

enum { SP_NONE, SP_FILE, SP_LINE, SP_COUNTER, SP_LEVEL };

struct macro {
	const char *name;
	span sp;
	uint8_t fn, variadic, busy, builtin, special, defined;
	uint32_t nparams;              /* with the variadic one */
	struct ctok *body;             /* an identifier that is parameter k has punct = k + 1 */
	uint32_t nbody;
	struct macro *next;            /* in its bucket */
	struct macro *all;             /* in the order first defined */
};

struct cond {
	span sp;
	uint8_t outer_skip, taken, in_else;
};

struct ctx {
	const struct ctok *toks;
	uint32_t n, pos;
	struct macro *m;
	uint8_t barrier;
};

struct tvec {
	struct ctok *v;
	uint32_t n, cap;
};

struct pack_event {
	uint32_t tok;
	uint32_t pack;
};

/* What the file system said of a path asked for while finding a header:
 * the search tries every directory of the path for every #include, and
 * most of them were asked about before. */
struct probe {
	const char *path;              /* interned; NULL: a free slot */
	const char *real;              /* realpath's answer, interned, once asked for */
	int file;                      /* a regular file */
};

struct cpp {
	struct cparse *t;
	const struct cparse_opts *o;
	arena tmp;
	struct lexer inc[CPP_MAX_INCLUDE_DEPTH];
	uint32_t ninc;
	struct cond conds[CPP_MAX_CONDS];
	uint32_t nconds;
	uint8_t skipping, stopped, quiet, failed;
	uint8_t carry;                 /* TF_BOL, TF_SPACE of a macro that expanded to nothing */
	struct ctx ctx[CPP_MAX_EXPAND_DEPTH];
	uint32_t nctx;
	struct macro *buckets[MACRO_BUCKETS];
	struct macro *all_first, *all_last;
	struct cpp_file *files;
	uint32_t nfiles;
	struct probe *probes;          /* open addressing, a power of two */
	uint32_t nprobes, probes_cap;
	uint8_t *file_builtin;         /* by diag's file id */
	uint32_t file_builtin_cap;
	uint32_t nincludes;
	uint64_t work, work_limit;
	uint32_t counter;
	char *buf;                     /* the spelling of the token being made */
	size_t buf_len, buf_cap;
	struct tvec out;
	struct pack_event *packs;
	uint32_t npacks, packs_cap;
	uint32_t pack, pack_stack[CPP_MAX_PACK_DEPTH], npack_stack;
	/* what is still to be read once the include stack is empty */
	const char *const *headers;
	int nheaders, next_header;
	int prelude[2];                /* diag ids of the prelude and of -D, -1 when done */
	const char *va_args, *va_opt, *kw_defined, *kw_has_include, *kw_has_include_next;
};

/* ---- diagnostics ------------------------------------------------------------ */

static void pp_err(struct cpp *pp, span sp, const char *fmt, ...) DIAG_PRINTF(3, 4);
static void pp_err(struct cpp *pp, span sp, const char *fmt, ...)
{
	char msg[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	pp->failed = 1;
	if (!pp->quiet)
		error_at(sp, "%s", msg);
}

/* A limit passed: the error names it and the run ends. */
static void pp_limit(struct cpp *pp, span sp, const char *what, const char *name, long limit)
{
	if (!pp->stopped)
		pp_err(pp, sp, "%s %s = %ld", what, name, limit);
	pp->stopped = 1;
}

static int pp_step(struct cpp *pp, span sp)
{
	if (pp->stopped)
		return 0;
	if (++pp->work > pp->work_limit) {
		pp_limit(pp, sp, "preprocessing takes more than", "CPP_MAX_WORK", (long)CPP_MAX_WORK);
		return 0;
	}
	return 1;
}

/* ---- token lists ------------------------------------------------------------ */

static void tv_push(arena *a, struct tvec *v, const struct ctok *t)
{
	if (v->n == v->cap) {
		uint32_t cap = v->cap ? v->cap * 2 : 16;
		struct ctok *nv = arena_alloc(a, (size_t)cap * sizeof *nv);
		if (v->n)
			memcpy(nv, v->v, (size_t)v->n * sizeof *nv);
		v->v = nv;
		v->cap = cap;
	}
	v->v[v->n++] = *t;
}

/* ---- the lexer -------------------------------------------------------------- */

static void splice(struct src *c)
{
	while (c->pos + 1 < c->len && c->s[c->pos] == '\\') {
		if (c->s[c->pos + 1] == '\n')
			c->pos += 2;
		else if (c->s[c->pos + 1] == '\r' && c->pos + 2 < c->len && c->s[c->pos + 2] == '\n')
			c->pos += 3;
		else
			break;
	}
}

static int lc(const struct src *c)
{
	return c->pos < c->len ? (unsigned char)c->s[c->pos] : -1;
}

static void la(struct src *c)
{
	if (c->pos < c->len)
		c->pos++;
	splice(c);
}

static int lc1(const struct src *c)
{
	struct src n = *c;
	la(&n);
	return lc(&n);
}

static int lc2(const struct src *c)
{
	struct src n = *c;
	la(&n);
	la(&n);
	return lc(&n);
}

static void buf_put(struct cpp *pp, int ch)
{
	if (pp->buf_len + 1 >= pp->buf_cap) {
		size_t cap = pp->buf_cap ? pp->buf_cap * 2 : 256;
		char *nb = arena_alloc(&pp->t->mem, cap);
		if (pp->buf_len)
			memcpy(nb, pp->buf, pp->buf_len);
		pp->buf = nb;
		pp->buf_cap = cap;
	}
	/* A NUL byte in the source would end the spelling early. */
	pp->buf[pp->buf_len++] = ch ? (char)ch : ' ';
}

static void take(struct cpp *pp, struct src *c)
{
	buf_put(pp, lc(c));
	la(c);
}

static int is_ident_start(int ch)
{
	return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || ch == '$' || ch >= 0x80;
}

static int is_digit(int ch)
{
	return ch >= '0' && ch <= '9';
}

/* A character constant or string literal from its quote on: 1, or 0 when
 * the line ends first. */
static int lex_quoted(struct cpp *pp, struct src *c, int quote)
{
	take(pp, c);
	for (;;) {
		int ch = lc(c);
		if (ch == -1 || ch == '\n')
			return 0;
		if (ch == '\\') {
			take(pp, c);
			ch = lc(c);
			if (ch == -1 || ch == '\n')
				return 0;
			take(pp, c);
			continue;
		}
		take(pp, c);
		if (ch == quote)
			return 1;
	}
}

static const struct {
	const char *s;
	uint16_t p;
} puncts3[] = {
	{"...", P_ELLIPSIS}, {"<<=", P_ASSIGNOP}, {">>=", P_ASSIGNOP},
}, puncts2[] = {
	{"->", P_ARROW}, {"++", P_INC}, {"--", P_DEC}, {"<<", P_SHL}, {">>", P_SHR},
	{"<=", P_LE}, {">=", P_GE}, {"==", P_EQ}, {"!=", P_NE}, {"&&", P_ANDAND},
	{"||", P_OROR}, {"##", P_HASHHASH}, {"*=", P_ASSIGNOP}, {"/=", P_ASSIGNOP},
	{"%=", P_ASSIGNOP}, {"+=", P_ASSIGNOP}, {"-=", P_ASSIGNOP}, {"&=", P_ASSIGNOP},
	{"^=", P_ASSIGNOP}, {"|=", P_ASSIGNOP},
};

/* One token at c, which is at its first byte: the kind, the spelling in
 * pp->buf, the punctuator in *punct. */
static int lex_token(struct cpp *pp, struct src *c, uint16_t *punct)
{
	int ch = lc(c);
	pp->buf_len = 0;
	*punct = 0;
	if (is_ident_start(ch)) {
		while (is_ident_start(lc(c)) || is_digit(lc(c)))
			take(pp, c);
		int q = lc(c);
		if ((q == '\'' || q == '"') &&
		    ((pp->buf_len == 1 && (pp->buf[0] == 'L' || pp->buf[0] == 'u' || pp->buf[0] == 'U')) ||
		     (pp->buf_len == 2 && pp->buf[0] == 'u' && pp->buf[1] == '8' && q == '"'))) {
			if (!lex_quoted(pp, c, q))
				return TK_OTHER;
			return q == '"' ? TK_STRING : TK_CHAR;
		}
		return TK_IDENT;
	}
	if (is_digit(ch) || (ch == '.' && is_digit(lc1(c)))) {
		for (;;) {
			ch = lc(c);
			int n = lc1(c);
			if ((ch == 'e' || ch == 'E' || ch == 'p' || ch == 'P') && (n == '+' || n == '-')) {
				take(pp, c);
				take(pp, c);
			} else if (is_digit(ch) || is_ident_start(ch) || ch == '.') {
				take(pp, c);
			} else {
				break;
			}
		}
		return TK_NUMBER;
	}
	if (ch == '\'' || ch == '"') {
		if (!lex_quoted(pp, c, ch))
			return TK_OTHER;
		return ch == '"' ? TK_STRING : TK_CHAR;
	}
	int c1 = lc1(c), c2 = c1 == -1 ? -1 : lc2(c);
	for (size_t i = 0; i < sizeof puncts3 / sizeof puncts3[0]; i++)
		if (ch == puncts3[i].s[0] && c1 == puncts3[i].s[1] && c2 == puncts3[i].s[2]) {
			take(pp, c);
			take(pp, c);
			take(pp, c);
			*punct = puncts3[i].p;
			return TK_PUNCT;
		}
	for (size_t i = 0; i < sizeof puncts2 / sizeof puncts2[0]; i++)
		if (ch == puncts2[i].s[0] && c1 == puncts2[i].s[1]) {
			take(pp, c);
			take(pp, c);
			*punct = puncts2[i].p;
			return TK_PUNCT;
		}
	take(pp, c);
	if (ch > 0 && strchr("[](){}.&*+-~!/%<>^|?:;=,#", ch)) {
		*punct = (uint16_t)ch;
		return TK_PUNCT;
	}
	return TK_OTHER;
}

/* The next token of the file: white space and comments skipped, TF_BOL on
 * the first of a line. */
static void lex(struct cpp *pp, struct lexer *lx, struct ctok *t)
{
	if (lx->has_peek) {
		*t = lx->peek;
		lx->has_peek = 0;
		return;
	}
	struct src *c = &lx->c;
	uint8_t flags = 0;
	for (;;) {
		int ch = lc(c);
		if (ch == '\n') {
			lx->bol = 1;
			la(c);
		} else if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\f' || ch == '\v') {
			flags |= TF_SPACE;
			la(c);
		} else if (ch == '/' && lc1(c) == '/') {
			while (lc(c) != -1 && lc(c) != '\n')
				la(c);
			flags |= TF_SPACE;
		} else if (ch == '/' && lc1(c) == '*') {
			uint32_t start = c->pos;
			la(c);
			la(c);
			for (;;) {
				ch = lc(c);
				if (ch == -1) {
					pp_err(pp, (span){lx->file, start, start + 2}, "unterminated comment");
					break;
				}
				if (ch == '*' && lc1(c) == '/') {
					la(c);
					la(c);
					break;
				}
				la(c);
			}
			flags |= TF_SPACE;
		} else {
			break;
		}
	}
	if (lx->bol) {
		flags |= TF_BOL;
		lx->bol = 0;
	}
	memset(t, 0, sizeof *t);
	t->flags = flags;
	uint32_t start = c->pos;
	if (lc(c) == -1) {
		t->kind = TK_EOF;
		t->text = "";
		t->sp = (span){lx->file, start, start};
		return;
	}
	t->kind = (uint8_t)lex_token(pp, c, &t->punct);
	t->text = intern(&pp->t->names, pp->buf, pp->buf_len);
	t->sp = (span){lx->file, start, c->pos};
	if (lx->f && lx->f->builtin)
		t->flags |= TF_BUILTIN;
}

/* The next token of the directive's line: 0 at its end. */
static int line_tok(struct cpp *pp, struct lexer *lx, struct ctok *t)
{
	lex(pp, lx, t);
	if (t->kind == TK_EOF || (t->flags & TF_BOL)) {
		lx->peek = *t;
		lx->has_peek = 1;
		return 0;
	}
	return 1;
}

static void skip_line(struct cpp *pp, struct lexer *lx)
{
	struct ctok t;
	uint8_t q = pp->quiet, f = pp->failed;
	while (line_tok(pp, lx, &t))
		;
	pp->quiet = q;
	pp->failed = f;
}

/* ---- numbers, characters, strings -------------------------------------------- */

static int digit_val(int ch)
{
	if (ch >= '0' && ch <= '9')
		return ch - '0';
	if (ch >= 'a' && ch <= 'f')
		return ch - 'a' + 10;
	if (ch >= 'A' && ch <= 'F')
		return ch - 'A' + 10;
	return 99;
}

/* An integer constant's digits and suffix: 0, -1 when it is none, -2 on
 * overflow of 64 bits. *base 10, 8, 16 or 2; *uns a u suffix; *longs the
 * number of l's. */
static int num_parse(const char *s, uint64_t *value, int *base, int *uns, int *longs)
{
	uint64_t v = 0;
	int b = 10, over = 0, digits = 0;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		b = 16;
		s += 2;
	} else if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
		b = 2;
		s += 2;
	} else if (s[0] == '0') {
		b = 8;
	}
	for (; digit_val((unsigned char)*s) < b; s++, digits++) {
		uint64_t d = (uint64_t)digit_val((unsigned char)*s);
		if (v > (UINT64_MAX - d) / (uint64_t)b)
			over = 1;
		v = v * (uint64_t)b + d;
	}
	if (!digits)
		return -1;
	*uns = 0;
	*longs = 0;
	for (int k = 0; k < 2 && *s; k++) {
		if ((*s == 'u' || *s == 'U') && !*uns) {
			*uns = 1;
			s++;
		} else if ((*s == 'l' || *s == 'L') && !*longs) {
			*longs = s[1] == s[0] ? 2 : 1;
			s += *longs;
		}
	}
	if (*s)
		return -1;
	*value = v;
	*base = b;
	return over ? -2 : 0;
}

static int fits(const struct cabi *abi, int kind, uint64_t v)
{
	unsigned bits = abi->size[kind] * 8u;
	int uns = kind == CT_UINT || kind == CT_ULONG || kind == CT_ULLONG;
	if (!uns)
		bits--;
	return bits >= 64 || v < ((uint64_t)1 << bits);
}

int cnum_int(const struct cabi *abi, const char *text, uint64_t *value, int *kind)
{
	int base = 10, uns = 0, longs = 0;
	int r = num_parse(text, value, &base, &uns, &longs);
	if (r)
		return r;
	/* C11 6.4.4.1: the first type of its list the value fits. */
	static const uint8_t order[] = {CT_INT, CT_UINT, CT_LONG, CT_ULONG, CT_LLONG, CT_ULLONG};
	for (int i = longs * 2; i < 6; i++) {
		int is_uns = i & 1;
		if (uns && !is_uns)
			continue;
		if (!uns && is_uns && base == 10)
			continue;
		if (fits(abi, order[i], *value)) {
			*kind = order[i];
			return 0;
		}
	}
	/* A decimal constant too large for long long: unsigned, as GCC takes it. */
	*kind = CT_ULLONG;
	return 0;
}

/* One escape sequence after its backslash at *p: the value, *p advanced;
 * -1 when malformed. */
static long escape(const char **p)
{
	const char *s = *p;
	long v;
	int ch = (unsigned char)*s++;
	switch (ch) {
	case 'n': v = '\n'; break;
	case 't': v = '\t'; break;
	case 'r': v = '\r'; break;
	case 'a': v = 7; break;
	case 'b': v = 8; break;
	case 'f': v = 12; break;
	case 'v': v = 11; break;
	case 'e': v = 27; break;
	case '\\': case '\'': case '"': case '?': v = ch; break;
	case 'x':
		if (digit_val((unsigned char)*s) >= 16)
			return -1;
		for (v = 0; digit_val((unsigned char)*s) < 16; s++)
			v = (v * 16 + digit_val((unsigned char)*s)) & 0xffffffffL;
		break;
	case 'u': case 'U': {
		int n = ch == 'u' ? 4 : 8;
		v = 0;
		for (int i = 0; i < n; i++, s++) {
			if (digit_val((unsigned char)*s) >= 16)
				return -1;
			v = v * 16 + digit_val((unsigned char)*s);
		}
		break;
	}
	default:
		if (ch < '0' || ch > '7')
			return -1;
		v = ch - '0';
		for (int i = 0; i < 2 && *s >= '0' && *s <= '7'; i++, s++)
			v = v * 8 + (*s - '0');
		break;
	}
	*p = s;
	return v;
}

int cchar_value(const struct cabi *abi, const char *text, int64_t *value)
{
	const char *s = text;
	int wide = 0;
	if (*s == 'L' || *s == 'u' || *s == 'U') {
		wide = 1;
		s++;
	}
	if (*s++ != '\'')
		return -1;
	uint64_t v = 0;
	int n = 0;
	while (*s && *s != '\'') {
		long ch = (unsigned char)*s++;
		if (ch == '\\') {
			ch = escape(&s);
			if (ch < 0)
				return -1;
		}
		v = wide ? (uint64_t)ch : (v << 8) | ((uint64_t)ch & 0xff);
		n++;
	}
	if (*s != '\'' || s[1] || n == 0)
		return -1;
	if (wide)
		*value = (int64_t)v;
	else if (n == 1)
		*value = abi->char_signed ? (int64_t)(int8_t)v : (int64_t)(uint8_t)v;
	else
		/* a multi-character constant has type int (GCC's value) */
		*value = abi->size[CT_INT] == 2 ? (int64_t)(int16_t)v : (int64_t)(int32_t)v;
	return 0;
}

int cstring_bytes(const char *text, char *buf, size_t cap, size_t *len)
{
	const char *s = text;
	while (*s && *s != '"')
		s++;
	if (*s++ != '"')
		return -1;
	size_t n = *len;
	while (*s && *s != '"') {
		long ch = (unsigned char)*s++;
		int uni = 0;
		if (ch == '\\') {
			uni = *s == 'u' || *s == 'U';
			ch = escape(&s);
			if (ch < 0)
				return -1;
		}
		char enc[4];
		int k = 0;
		if (!uni || ch < 0x80) {
			enc[k++] = (char)ch;
		} else if (ch < 0x800) {
			enc[k++] = (char)(0xc0 | (ch >> 6));
			enc[k++] = (char)(0x80 | (ch & 0x3f));
		} else if (ch < 0x10000) {
			enc[k++] = (char)(0xe0 | (ch >> 12));
			enc[k++] = (char)(0x80 | ((ch >> 6) & 0x3f));
			enc[k++] = (char)(0x80 | (ch & 0x3f));
		} else {
			enc[k++] = (char)(0xf0 | ((ch >> 18) & 7));
			enc[k++] = (char)(0x80 | ((ch >> 12) & 0x3f));
			enc[k++] = (char)(0x80 | ((ch >> 6) & 0x3f));
			enc[k++] = (char)(0x80 | (ch & 0x3f));
		}
		if (n + (size_t)k > cap)
			return -1;
		memcpy(buf + n, enc, (size_t)k);
		n += (size_t)k;
	}
	if (*s != '"' || s[1])
		return -1;
	*len = n;
	return 0;
}

/* ---- macros ----------------------------------------------------------------- */

static struct macro *macro_slot(struct cpp *pp, const char *name, int create)
{
	uint32_t h = (uint32_t)(((uintptr_t)name >> 3) * 2654435761u) % MACRO_BUCKETS;
	for (struct macro *m = pp->buckets[h]; m; m = m->next)
		if (m->name == name)
			return m;
	if (!create)
		return NULL;
	struct macro *m = arena_alloc(&pp->t->mem, sizeof *m);
	m->name = name;
	m->next = pp->buckets[h];
	pp->buckets[h] = m;
	if (pp->all_last)
		pp->all_last->all = m;
	else
		pp->all_first = m;
	pp->all_last = m;
	return m;
}

static struct macro *macro_find(struct cpp *pp, const char *name)
{
	struct macro *m = macro_slot(pp, name, 0);
	return m && m->defined ? m : NULL;
}

static void do_define(struct cpp *pp, struct lexer *lx, span at)
{
	struct ctok t, name;
	if (!line_tok(pp, lx, &name) || name.kind != TK_IDENT) {
		pp_err(pp, at, "#define needs a macro name");
		skip_line(pp, lx);
		return;
	}
	if (name.text == pp->kw_defined) {
		pp_err(pp, name.sp, "'defined' cannot be a macro name");
		skip_line(pp, lx);
		return;
	}
	const char *params[CPP_MAX_PARAMS + 1];
	uint32_t np = 0;
	int fn = 0, variadic = 0, more = line_tok(pp, lx, &t);
	if (more && t.kind == TK_PUNCT && t.punct == '(' && !(t.flags & TF_SPACE)) {
		fn = 1;
		int want = 1;  /* a parameter may come */
		for (;;) {
			if (!line_tok(pp, lx, &t)) {
				pp_err(pp, name.sp, "the parameter list of macro '%s' has no ')'", name.text);
				return;
			}
			if (t.kind == TK_PUNCT && t.punct == ')' && (!want || np == 0))
				break;
			const char *p = NULL;
			if (want && !variadic && t.kind == TK_IDENT) {
				p = t.text;
				struct ctok n;
				if (line_tok(pp, lx, &n)) {
					if (n.kind == TK_PUNCT && n.punct == P_ELLIPSIS)
						variadic = 1;   /* GNU: args... */
					else {
						lx->peek = n;
						lx->has_peek = 1;
					}
				}
			} else if (want && !variadic && t.kind == TK_PUNCT && t.punct == P_ELLIPSIS) {
				p = pp->va_args;
				variadic = 1;
			} else if (!want && !variadic && t.kind == TK_PUNCT && t.punct == ',') {
				want = 1;
				continue;
			} else {
				pp_err(pp, t.sp, "unexpected '%s' in the parameter list of macro '%s'", t.text,
				       name.text);
				skip_line(pp, lx);
				return;
			}
			for (uint32_t i = 0; i < np; i++)
				if (params[i] == p) {
					pp_err(pp, t.sp, "macro '%s' names parameter '%s' twice", name.text, p);
					skip_line(pp, lx);
					return;
				}
			if (np == CPP_MAX_PARAMS) {
				pp_err(pp, t.sp, "macro '%s' has more than CPP_MAX_PARAMS = %d parameters", name.text,
				       CPP_MAX_PARAMS);
				skip_line(pp, lx);
				return;
			}
			params[np++] = p;
			want = 0;
		}
		more = line_tok(pp, lx, &t);
	}
	struct tvec body = {0};
	while (more) {
		t.flags &= (uint8_t)~TF_BOL;
		if (body.n == 0)
			t.flags &= (uint8_t)~TF_SPACE;
		if (t.kind == TK_IDENT) {
			const char *id = variadic && t.text == pp->va_args ? params[np - 1] : t.text;
			for (uint32_t i = 0; i < np; i++)
				if (params[i] == id)
					t.punct = (uint16_t)(i + 1);
		}
		tv_push(&pp->tmp, &body, &t);
		more = line_tok(pp, lx, &t);
	}
	if (body.n && ((body.v[0].kind == TK_PUNCT && body.v[0].punct == P_HASHHASH) ||
		       (body.v[body.n - 1].kind == TK_PUNCT && body.v[body.n - 1].punct == P_HASHHASH))) {
		pp_err(pp, name.sp, "'##' at the start or the end of macro '%s'", name.text);
		return;
	}
	struct macro *m = macro_slot(pp, name.text, 1);
	if (m->special) {
		pp_err(pp, name.sp, "'%s' is built in and cannot be defined", name.text);
		return;
	}
	m->sp = name.sp;
	m->fn = (uint8_t)fn;
	m->variadic = (uint8_t)variadic;
	m->nparams = np;
	m->builtin = lx->f ? lx->f->builtin : 1;
	m->defined = 1;
	m->nbody = body.n;
	m->body = arena_alloc(&pp->t->mem, (size_t)(body.n + 1) * sizeof *m->body);
	if (body.n)
		memcpy(m->body, body.v, (size_t)body.n * sizeof *m->body);
}

/* ---- the token sources -------------------------------------------------------- */

static void directive(struct cpp *pp, struct lexer *lx, const struct ctok *hash);
static int open_pending(struct cpp *pp);

static const struct ctok tok_eof = {"", {0, 0, 0}, TK_EOF, 0, 0};

/* The next token of the files: directives carried out, skipped groups
 * skipped, a finished file left for the one that included it. */
static void file_next(struct cpp *pp, struct ctok *t)
{
	for (;;) {
		if (pp->stopped || (pp->ninc == 0 && !open_pending(pp))) {
			*t = tok_eof;
			return;
		}
		struct lexer *lx = &pp->inc[pp->ninc - 1];
		lex(pp, lx, t);
		if (t->kind == TK_EOF) {
			while (pp->nconds > lx->cond_base) {
				struct cond *c = &pp->conds[--pp->nconds];
				pp_err(pp, c->sp, "this #if has no #endif");
				pp->skipping = c->outer_skip;
			}
			pp->ninc--;
			continue;
		}
		if ((t->flags & TF_BOL) && t->kind == TK_PUNCT && t->punct == '#') {
			directive(pp, lx, t);
			continue;
		}
		if (pp->skipping)
			continue;
		if (!pp_step(pp, t->sp)) {
			*t = tok_eof;
			return;
		}
		return;
	}
}

static void raw_next(struct cpp *pp, struct ctok *t)
{
	for (;;) {
		if (pp->stopped) {
			*t = tok_eof;
			return;
		}
		if (pp->nctx == 0) {
			file_next(pp, t);
			return;
		}
		struct ctx *c = &pp->ctx[pp->nctx - 1];
		if (c->pos < c->n) {
			*t = c->toks[c->pos++];
			if (!pp_step(pp, t->sp))
				*t = tok_eof;
			return;
		}
		if (c->barrier) {
			*t = tok_eof;
			return;
		}
		if (c->m)
			c->m->busy = 0;
		pp->nctx--;
	}
}

/* Whether the next token is a '(' (a function-like macro's name is only
 * invoked before one). */
static int next_is_lparen(struct cpp *pp)
{
	for (uint32_t i = pp->nctx; i > 0; i--) {
		const struct ctx *c = &pp->ctx[i - 1];
		if (c->pos < c->n)
			return c->toks[c->pos].kind == TK_PUNCT && c->toks[c->pos].punct == '(';
		if (c->barrier)
			return 0;
	}
	/* in the file: read on (over directives and the ends of files) and
	 * put the token back */
	struct ctok t;
	for (;;) {
		if (pp->stopped || pp->ninc == 0)
			return 0;
		struct lexer *lx = &pp->inc[pp->ninc - 1];
		lex(pp, lx, &t);
		if (t.kind == TK_EOF) {
			/* the macro's name ends its file: no invocation over the edge */
			lx->peek = t;
			lx->has_peek = 1;
			return 0;
		}
		if ((t.flags & TF_BOL) && t.kind == TK_PUNCT && t.punct == '#') {
			directive(pp, lx, &t);
			continue;
		}
		if (pp->skipping)
			continue;
		lx->peek = t;
		lx->has_peek = 1;
		return t.kind == TK_PUNCT && t.punct == '(';
	}
}

static int push_ctx(struct cpp *pp, const struct ctok *toks, uint32_t n, struct macro *m, int barrier,
		    span sp)
{
	if (pp->nctx == CPP_MAX_EXPAND_DEPTH) {
		pp_limit(pp, sp, "macro expansions nested deeper than", "CPP_MAX_EXPAND_DEPTH", CPP_MAX_EXPAND_DEPTH);
		return 0;
	}
	struct ctx *c = &pp->ctx[pp->nctx++];
	c->toks = toks;
	c->n = n;
	c->pos = 0;
	c->m = m;
	c->barrier = (uint8_t)barrier;
	if (m)
		m->busy = 1;
	return 1;
}

static void expanded_next(struct cpp *pp, struct ctok *t);

/* The tokens fully macro-expanded on their own (an argument, an #if's
 * line). */
static void expand_list(struct cpp *pp, const struct ctok *toks, uint32_t n, struct tvec *out, span sp)
{
	uint32_t base = pp->nctx;
	if (!push_ctx(pp, toks, n, NULL, 1, sp))
		return;
	for (;;) {
		struct ctok t;
		expanded_next(pp, &t);
		if (t.kind == TK_EOF)
			break;
		if (out->n >= CPP_MAX_EXPANSION) {
			pp_limit(pp, sp, "one macro's replacement has more than", "CPP_MAX_EXPANSION", CPP_MAX_EXPANSION);
			break;
		}
		tv_push(&pp->tmp, out, &t);
	}
	while (pp->nctx > base) {
		if (pp->ctx[pp->nctx - 1].m)
			pp->ctx[pp->nctx - 1].m->busy = 0;
		pp->nctx--;
	}
}

struct arg {
	uint32_t start, n;
	struct tvec expanded;
	uint8_t done;
};

struct argv {
	struct arg *v;
	uint32_t n, cap;
};

static void arg_new(struct cpp *pp, struct argv *av, uint32_t start)
{
	if (av->n == av->cap) {
		uint32_t cap = av->cap ? av->cap * 2 : 4;
		struct arg *nv = arena_alloc(&pp->tmp, cap * sizeof *nv);
		if (av->n)
			memcpy(nv, av->v, av->n * sizeof *nv);
		av->v = nv;
		av->cap = cap;
	}
	memset(&av->v[av->n], 0, sizeof av->v[0]);
	av->v[av->n++].start = start;
}

/* The arguments of an invocation of m, whose '(' is next. */
static int collect_args(struct cpp *pp, struct macro *m, const struct ctok *name, struct tvec *all,
			struct argv *av)
{
	struct ctok t;
	raw_next(pp, &t);  /* the '(' */
	uint32_t depth = 0;
	arg_new(pp, av, 0);
	for (;;) {
		raw_next(pp, &t);
		if (t.kind == TK_EOF) {
			if (!pp->stopped)
				pp_err(pp, name->sp, "the argument list of macro '%s' has no ')'", m->name);
			return 0;
		}
		t.flags &= (uint8_t)~TF_BOL;
		if (t.kind == TK_PUNCT && t.punct == '(') {
			depth++;
		} else if (t.kind == TK_PUNCT && t.punct == ')') {
			if (depth == 0)
				break;
			depth--;
		} else if (t.kind == TK_PUNCT && t.punct == ',' && depth == 0 &&
			   !(m->variadic && av->n >= m->nparams)) {
			arg_new(pp, av, all->n);
			continue;
		}
		if (all->n >= CPP_MAX_EXPANSION) {
			pp_limit(pp, name->sp, "one macro's arguments have more than", "CPP_MAX_EXPANSION", CPP_MAX_EXPANSION);
			return 0;
		}
		tv_push(&pp->tmp, all, &t);
		av->v[av->n - 1].n++;
	}
	/* f() is no argument for a macro without parameters, else one empty one */
	if (av->n == 1 && av->v[0].n == 0 && m->nparams == 0)
		av->n = 0;
	uint32_t need = m->variadic ? m->nparams - 1 : m->nparams;
	if (av->n < need || (!m->variadic && av->n > need)) {
		pp_err(pp, name->sp, "macro '%s' takes %u argument%s, not %u", m->name, need,
		       need == 1 ? "" : "s", av->n);
		return 0;
	}
	return 1;
}

static const struct ctok *arg_expanded(struct cpp *pp, struct tvec *all, struct arg *a, uint32_t *n,
				       span sp)
{
	if (!a->done) {
		a->done = 1;
		expand_list(pp, all->v + a->start, a->n, &a->expanded, sp);
	}
	*n = a->expanded.n;
	return a->expanded.v;
}

static void spell(struct cpp *pp, const struct ctok *t, int escape_it)
{
	for (const char *s = t->text; *s; s++) {
		if (escape_it && (*s == '"' || *s == '\\'))
			buf_put(pp, '\\');
		buf_put(pp, *s);
	}
}

/* # arg: the argument's spelling as a string literal (C11 6.10.3.2). */
static void stringify(struct cpp *pp, const struct ctok *toks, uint32_t n, struct ctok *out, span sp)
{
	pp->buf_len = 0;
	buf_put(pp, '"');
	for (uint32_t i = 0; i < n; i++) {
		if (i && (toks[i].flags & TF_SPACE))
			buf_put(pp, ' ');
		spell(pp, &toks[i], toks[i].kind == TK_STRING || toks[i].kind == TK_CHAR);
	}
	buf_put(pp, '"');
	memset(out, 0, sizeof *out);
	out->kind = TK_STRING;
	out->text = intern(&pp->t->names, pp->buf, pp->buf_len);
	out->sp = sp;
}

/* a ## b: one token when their spellings make one, else 0 (both stay). */
static int paste(struct cpp *pp, struct ctok *a, const struct ctok *b)
{
	pp->buf_len = 0;
	spell(pp, a, 0);
	spell(pp, b, 0);
	size_t len = pp->buf_len;
	char *copy = arena_strndup(&pp->tmp, pp->buf, len);
	struct src c = {copy, (uint32_t)len, 0};
	uint16_t punct;
	if (len == 0)
		return 0;
	/* a comment's start is no token */
	if (copy[0] == '/' && (copy[1] == '/' || copy[1] == '*'))
		return 0;
	int kind = lex_token(pp, &c, &punct);
	if (c.pos != c.len || kind == TK_OTHER)
		return 0;
	a->kind = (uint8_t)kind;
	a->punct = punct;
	a->text = intern(&pp->t->names, pp->buf, pp->buf_len);
	a->flags &= (uint8_t)~TF_NOEXPAND;
	a->flags |= TF_PASTED;
	return 1;
}

/* The replacement list of m with its arguments put in (C11 6.10.3.1 to
 * 6.10.3.3; GNU's `, ## __VA_ARGS__`; __VA_OPT__). */
static int substitute(struct cpp *pp, struct macro *m, const struct ctok *name, struct tvec *all,
		      struct arg *args, uint32_t nargs, struct tvec *out)
{
	uint32_t va = m->variadic ? m->nparams - 1 : UINT32_MAX;
	int va_present = m->variadic && nargs > va && args[va].n > 0;
	uint32_t opt_close[8], nopt = 0;
	int lhs_empty = 0;   /* the operand before a ## produced nothing */
	for (uint32_t i = 0; i < m->nbody; i++) {
		const struct ctok *b = &m->body[i];
		if (nopt && opt_close[nopt - 1] == i) {
			nopt--;
			continue;
		}
		if (m->variadic && b->kind == TK_IDENT && b->text == pp->va_opt && i + 1 < m->nbody &&
		    m->body[i + 1].kind == TK_PUNCT && m->body[i + 1].punct == '(') {
			uint32_t j = i + 2, depth = 0;
			for (; j < m->nbody; j++) {
				if (m->body[j].kind != TK_PUNCT)
					continue;
				if (m->body[j].punct == '(')
					depth++;
				else if (m->body[j].punct == ')' && depth-- == 0)
					break;
			}
			if (j < m->nbody && nopt < 8) {
				if (va_present) {
					opt_close[nopt++] = j;
					i++;
				} else {
					i = j;
				}
				continue;
			}
		}
		int after_paste = i > 0 && m->body[i - 1].kind == TK_PUNCT && m->body[i - 1].punct == P_HASHHASH;
		int before_paste = i + 1 < m->nbody && m->body[i + 1].kind == TK_PUNCT &&
				   m->body[i + 1].punct == P_HASHHASH;
		if (b->kind == TK_PUNCT && b->punct == P_HASHHASH)
			continue;
		const struct ctok *list = b;
		uint32_t n = 1;
		struct ctok str;
		int is_param = m->fn && b->kind == TK_IDENT && b->punct;
		if (m->fn && b->kind == TK_PUNCT && b->punct == '#' && i + 1 < m->nbody &&
		    m->body[i + 1].kind == TK_IDENT && m->body[i + 1].punct) {
			uint32_t k = m->body[i + 1].punct - 1u;
			if (k < nargs)
				stringify(pp, all->v + args[k].start, args[k].n, &str, name->sp);
			else
				stringify(pp, NULL, 0, &str, name->sp);
			str.flags = b->flags & TF_SPACE;
			list = &str;
			i++;
			before_paste = i + 1 < m->nbody && m->body[i + 1].kind == TK_PUNCT &&
				       m->body[i + 1].punct == P_HASHHASH;
			is_param = 0;
		} else if (is_param) {
			uint32_t k = b->punct - 1u;
			if (k >= nargs) {
				list = NULL;
				n = 0;
			} else if (after_paste || before_paste) {
				list = all->v + args[k].start;
				n = args[k].n;
			} else {
				list = arg_expanded(pp, all, &args[k], &n, name->sp);
			}
			/* GNU: `, ## __VA_ARGS__` drops the comma when there are no
			 * variable arguments, and does not paste when there are */
			if (after_paste && k == va && out->n && !lhs_empty && out->v[out->n - 1].kind == TK_PUNCT &&
			    out->v[out->n - 1].punct == ',') {
				if (!va_present)
					out->n--;
				after_paste = 0;
			}
		}
		if (out->n + n > CPP_MAX_EXPANSION) {
			pp_limit(pp, name->sp, "one macro's replacement has more than", "CPP_MAX_EXPANSION", CPP_MAX_EXPANSION);
			return 0;
		}
		uint32_t first = 0;
		if (after_paste && n && out->n && !lhs_empty) {
			struct ctok rhs = list[0];
			if (paste(pp, &out->v[out->n - 1], &rhs))
				first = 1;
		}
		for (uint32_t k = first; k < n; k++) {
			struct ctok t = list[k];
			if (!is_param) {
				t.sp = name->sp;
				if (t.kind == TK_IDENT)
					t.punct = 0;
			}
			if (k == 0 && is_param)
				t.flags = (uint8_t)((t.flags & ~TF_SPACE) | (b->flags & TF_SPACE));
			t.flags &= (uint8_t)~TF_BOL;
			tv_push(&pp->tmp, out, &t);
		}
		lhs_empty = after_paste ? (lhs_empty && n == 0) : n == 0;
		pp->work += n;
	}
	if (out->n) {
		out->v[0].flags = (uint8_t)((out->v[0].flags & ~(TF_SPACE | TF_BOL)) |
					    (name->flags & (TF_SPACE | TF_BOL)));
	}
	return 1;
}

static const char *file_shown(uint32_t file)
{
	return file < diag_file_count() ? diag_file(file)->name : "";
}

/* __FILE__, __LINE__, __COUNTER__, __INCLUDE_LEVEL__. */
static void special(struct cpp *pp, const struct macro *m, struct ctok *t)
{
	char num[32];
	pp->buf_len = 0;
	if (m->special == SP_FILE) {
		buf_put(pp, '"');
		for (const char *s = file_shown(t->sp.file); *s; s++) {
			if (*s == '"' || *s == '\\')
				buf_put(pp, '\\');
			buf_put(pp, *s);
		}
		buf_put(pp, '"');
		t->kind = TK_STRING;
	} else {
		uint32_t v = 0, col;
		if (m->special == SP_LINE && t->sp.file < diag_file_count())
			diag_line_col(t->sp.file, t->sp.start, &v, &col);
		else if (m->special == SP_COUNTER)
			v = pp->counter++;
		else if (m->special == SP_LEVEL)
			v = pp->ninc ? pp->ninc - 1 : 0;
		snprintf(num, sizeof num, "%u", v);
		for (const char *s = num; *s; s++)
			buf_put(pp, *s);
		t->kind = TK_NUMBER;
	}
	t->punct = 0;
	t->text = intern(&pp->t->names, pp->buf, pp->buf_len);
}

/* The next token with macros expanded. A macro that expands to nothing
 * hands the start of its line (and its space) on to the token after it. */
static void expanded_next(struct cpp *pp, struct ctok *t)
{
	for (;;) {
		raw_next(pp, t);
		if (t->kind == TK_EOF) {
			pp->carry = 0;
			return;
		}
		t->flags |= pp->carry;
		pp->carry = 0;
		if (t->kind != TK_IDENT || (t->flags & TF_NOEXPAND))
			return;
		struct macro *m = macro_find(pp, t->text);
		if (!m)
			return;
		if (m->busy) {
			t->flags |= TF_NOEXPAND;
			return;
		}
		if (m->special) {
			special(pp, m, t);
			return;
		}
		struct ctok name = *t;
		struct tvec all = {0}, out = {0};
		struct argv av = {0};
		if (m->fn) {
			if (!next_is_lparen(pp))
				return;
			/* next_is_lparen may have run a directive that removed it */
			if (!m->defined)
				return;
			if (!collect_args(pp, m, &name, &all, &av))
				continue;
		}
		if (!substitute(pp, m, &name, &all, av.v, av.n, &out))
			continue;
		if (out.n == 0)
			pp->carry = name.flags & (TF_BOL | TF_SPACE);
		if (!push_ctx(pp, out.v, out.n, m, 0, name.sp))
			continue;
	}
}

/* ---- #if ---------------------------------------------------------------------- */

struct ppval {
	uint64_t v;
	int uns;
};

struct ppexpr {
	struct cpp *pp;
	const struct ctok *t;
	uint32_t n, i;
	int depth, bad;
	span sp;
};

static void pe_bad(struct ppexpr *e, const char *msg)
{
	if (!e->bad) {
		span sp = e->i < e->n ? e->t[e->i].sp : e->sp;
		pp_err(e->pp, sp, "%s", msg);
	}
	e->bad = 1;
	e->i = e->n;
}

static int pe_punct(const struct ppexpr *e)
{
	return e->i < e->n && e->t[e->i].kind == TK_PUNCT ? e->t[e->i].punct : 0;
}

static struct ppval pe_ternary(struct ppexpr *e, int ev);

static struct ppval pe_unary(struct ppexpr *e, int ev)
{
	struct ppval r = {0, 0};
	if (e->bad)
		return r;
	if (++e->depth > CPARSE_MAX_DEPTH) {
		pe_bad(e, "#if expression nested deeper than CPARSE_MAX_DEPTH = 64");
		return r;
	}
	if (e->i >= e->n) {
		pe_bad(e, "#if expression ends where a value is expected");
	} else if (e->t[e->i].kind == TK_PUNCT) {
		int op = e->t[e->i].punct;
		if (op == '(') {
			e->i++;
			r = pe_ternary(e, ev);
			if (!e->bad && pe_punct(e) != ')')
				pe_bad(e, "expected ')' in #if expression");
			else
				e->i++;
		} else if (op == '+' || op == '-' || op == '~' || op == '!') {
			e->i++;
			r = pe_unary(e, ev);
			if (op == '-')
				r.v = 0 - r.v;
			else if (op == '~')
				r.v = ~r.v;
			else if (op == '!')
				r = (struct ppval){r.v == 0, 0};
		} else {
			pe_bad(e, "unexpected operator in #if expression");
		}
	} else if (e->t[e->i].kind == TK_NUMBER) {
		int base = 10, uns = 0, longs = 0;
		int rc = num_parse(e->t[e->i].text, &r.v, &base, &uns, &longs);
		if (rc == -1)
			pe_bad(e, "not an integer constant in #if expression");
		else if (rc == -2)
			pe_bad(e, "integer constant too large in #if expression");
		else
			r.uns = uns || (r.v > (uint64_t)INT64_MAX);
		e->i++;
	} else if (e->t[e->i].kind == TK_CHAR) {
		int64_t v;
		if (cchar_value(e->pp->t->abi, e->t[e->i].text, &v) != 0)
			pe_bad(e, "malformed character constant in #if expression");
		r.v = (uint64_t)v;
		e->i++;
	} else if (e->t[e->i].kind == TK_IDENT) {
		/* C11 6.10.1p4: an identifier left after expansion is 0 */
		e->i++;
		if (pe_punct(e) == '(')
			pe_bad(e, "function-like macro is not defined in #if expression");
	} else {
		pe_bad(e, "unexpected token in #if expression");
	}
	e->depth--;
	return r;
}

static int pe_prec(int op)
{
	switch (op) {
	case '*': case '/': case '%': return 10;
	case '+': case '-': return 9;
	case P_SHL: case P_SHR: return 8;
	case '<': case '>': case P_LE: case P_GE: return 7;
	case P_EQ: case P_NE: return 6;
	case '&': return 5;
	case '^': return 4;
	case '|': return 3;
	case P_ANDAND: return 2;
	case P_OROR: return 1;
	default: return 0;
	}
}

static struct ppval pe_binary(struct ppexpr *e, int min, int ev)
{
	struct ppval a = pe_unary(e, ev);
	for (;;) {
		int op = pe_punct(e), prec = pe_prec(op);
		if (e->bad || prec == 0 || prec < min)
			return a;
		uint32_t at = e->i++;
		if (op == P_ANDAND || op == P_OROR) {
			int decided = op == P_ANDAND ? a.v == 0 : a.v != 0;
			struct ppval b = pe_binary(e, prec + 1, ev && !decided);
			a.v = op == P_ANDAND ? (a.v && b.v) : (a.v || b.v);
			a.uns = 0;
			continue;
		}
		struct ppval b = pe_binary(e, prec + 1, ev);
		int uns = a.uns || b.uns;
		int64_t sa = (int64_t)a.v, sb = (int64_t)b.v;
		switch (op) {
		case '*': a.v *= b.v; break;
		case '+': a.v += b.v; break;
		case '-': a.v -= b.v; break;
		case '/': case '%':
			if (b.v == 0) {
				if (ev && !e->bad) {
					e->i = at;
					pe_bad(e, "division by zero in #if expression");
				}
				a.v = 0;
			} else if (uns) {
				a.v = op == '/' ? a.v / b.v : a.v % b.v;
			} else if (sb == -1) {
				a.v = op == '/' ? 0 - a.v : 0;
			} else {
				a.v = (uint64_t)(op == '/' ? sa / sb : sa % sb);
			}
			break;
		case P_SHL: a.v = b.v < 64 ? a.v << b.v : 0; uns = a.uns; break;
		case P_SHR:
			if (a.uns)
				a.v = b.v < 64 ? a.v >> b.v : 0;
			else if (b.v < 64)
				a.v = sa < 0 ? ~(~a.v >> b.v) : a.v >> b.v;
			else
				a.v = sa < 0 ? UINT64_MAX : 0;
			uns = a.uns;
			break;
		case '<': a.v = uns ? a.v < b.v : sa < sb; uns = 0; break;
		case '>': a.v = uns ? a.v > b.v : sa > sb; uns = 0; break;
		case P_LE: a.v = uns ? a.v <= b.v : sa <= sb; uns = 0; break;
		case P_GE: a.v = uns ? a.v >= b.v : sa >= sb; uns = 0; break;
		case P_EQ: a.v = a.v == b.v; uns = 0; break;
		case P_NE: a.v = a.v != b.v; uns = 0; break;
		case '&': a.v &= b.v; break;
		case '^': a.v ^= b.v; break;
		case '|': a.v |= b.v; break;
		}
		a.uns = uns;
	}
}

static struct ppval pe_ternary(struct ppexpr *e, int ev)
{
	struct ppval c = pe_binary(e, 1, ev);
	if (e->bad || pe_punct(e) != '?')
		return c;
	if (++e->depth > CPARSE_MAX_DEPTH) {
		pe_bad(e, "#if expression nested deeper than CPARSE_MAX_DEPTH = 64");
		return c;
	}
	e->i++;
	struct ppval a = pe_ternary(e, ev && c.v != 0);
	if (!e->bad && pe_punct(e) != ':') {
		pe_bad(e, "expected ':' in #if expression");
		return c;
	}
	e->i++;
	struct ppval b = pe_ternary(e, ev && c.v == 0);
	e->depth--;
	struct ppval r = c.v ? a : b;
	r.uns = a.uns || b.uns;
	return r;
}

static const char *find_header(struct cpp *pp, const char *name, int quoted, const struct cpp_file *from,
			       int next, int *dir_index, char *path, size_t cap);

/* A header name after #include or inside __has_include( ): "x" or <x>
 * from tokens t[*i..n). */
static int header_name(struct cpp *pp, const struct ctok *t, uint32_t n, uint32_t *i, char *name,
		       size_t cap, int *quoted)
{
	if (*i < n && t[*i].kind == TK_STRING && t[*i].text[0] == '"') {
		size_t len = strlen(t[*i].text);
		if (len < 2 || len - 2 >= cap)
			return -1;
		memcpy(name, t[*i].text + 1, len - 2);
		name[len - 2] = 0;
		*quoted = 1;
		(*i)++;
		return 0;
	}
	if (*i < n && t[*i].kind == TK_PUNCT && t[*i].punct == '<') {
		size_t len = 0;
		for ((*i)++; *i < n && !(t[*i].kind == TK_PUNCT && t[*i].punct == '>'); (*i)++) {
			size_t l = strlen(t[*i].text);
			if (len + l + 2 >= cap)
				return -1;
			if (len && (t[*i].flags & TF_SPACE))
				name[len++] = ' ';
			memcpy(name + len, t[*i].text, l);
			len += l;
		}
		if (*i >= n || len == 0)
			return -1;
		name[len] = 0;
		*quoted = 0;
		(*i)++;
		return 0;
	}
	(void)pp;
	return -1;
}

/* The value of an #if or #elif line. */
static int eval_if(struct cpp *pp, struct lexer *lx, span at)
{
	struct tvec line = {0}, ex = {0};
	struct ctok t;
	static const char one[] = "1", zero[] = "0";
	while (line_tok(pp, lx, &t)) {
		t.flags &= (uint8_t)~TF_BOL;
		tv_push(&pp->tmp, &line, &t);
	}
	/* defined X, defined(X), __has_include(...) before expansion */
	struct tvec pre = {0};
	for (uint32_t i = 0; i < line.n; i++) {
		struct ctok *k = &line.v[i];
		int known = -1;
		if (k->kind == TK_IDENT && k->text == pp->kw_defined) {
			uint32_t j = i + 1;
			int paren = j < line.n && line.v[j].kind == TK_PUNCT && line.v[j].punct == '(';
			j += (uint32_t)paren;
			if (j >= line.n || line.v[j].kind != TK_IDENT ||
			    (paren && !(j + 1 < line.n && line.v[j + 1].kind == TK_PUNCT &&
					line.v[j + 1].punct == ')'))) {
				pp_err(pp, k->sp, "'defined' needs a macro name");
				return 0;
			}
			known = macro_find(pp, line.v[j].text) != NULL;
			i = j + (uint32_t)paren;
		} else if (k->kind == TK_IDENT &&
			   (k->text == pp->kw_has_include || k->text == pp->kw_has_include_next) &&
			   i + 1 < line.n && line.v[i + 1].kind == TK_PUNCT && line.v[i + 1].punct == '(') {
			char name[1024], path[4096];
			int quoted = 0, dir = 0;
			uint32_t j = i + 2;
			if (header_name(pp, line.v, line.n, &j, name, sizeof name, &quoted) != 0 || j >= line.n ||
			    line.v[j].kind != TK_PUNCT || line.v[j].punct != ')') {
				pp_err(pp, k->sp, "'%s' needs \"FILE\" or <FILE> in parentheses", k->text);
				return 0;
			}
			known = find_header(pp, name, quoted, lx->f, k->text == pp->kw_has_include_next, &dir,
					    path, sizeof path) != NULL;
			i = j;
		}
		if (known >= 0) {
			struct ctok num = *k;
			num.kind = TK_NUMBER;
			num.punct = 0;
			num.text = intern_cstr(&pp->t->names, known ? one : zero);
			tv_push(&pp->tmp, &pre, &num);
		} else {
			tv_push(&pp->tmp, &pre, k);
		}
	}
	uint8_t failed = pp->failed;
	pp->failed = 0;
	expand_list(pp, pre.v, pre.n, &ex, at);
	int bad = pp->failed;
	pp->failed = failed || bad;
	if (bad || pp->stopped)
		return 0;
	struct ppexpr e = {pp, ex.v, ex.n, 0, 0, 0, at};
	if (ex.n == 0) {
		pp_err(pp, at, "#if without an expression");
		return 0;
	}
	struct ppval v = pe_ternary(&e, 1);
	if (!e.bad && e.i < e.n)
		pe_bad(&e, "unexpected token after #if expression");
	return !e.bad && v.v != 0;
}

/* ---- #include ------------------------------------------------------------------ */

static int is_file(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static struct probe *probe_slot(struct probe *t, uint32_t cap, const char *path)
{
	uint32_t at = (uint32_t)(((uintptr_t)path >> 3) * 2654435761u) & (cap - 1);
	while (t[at].path && t[at].path != path)
		at = (at + 1) & (cap - 1);
	return &t[at];
}

/* What path is, asked of the file system once per preprocessor run. */
static struct probe *probe_path(struct cpp *pp, const char *path)
{
	if (2 * (pp->nprobes + 1) > pp->probes_cap) {
		uint32_t cap = pp->probes_cap ? 2 * pp->probes_cap : 256;
		struct probe *t = arena_alloc(&pp->t->mem, cap * sizeof *t);
		for (uint32_t i = 0; i < pp->probes_cap; i++)
			if (pp->probes[i].path)
				*probe_slot(t, cap, pp->probes[i].path) = pp->probes[i];
		pp->probes = t;
		pp->probes_cap = cap;
	}
	const char *key = intern_cstr(&pp->t->names, path);
	struct probe *b = probe_slot(pp->probes, pp->probes_cap, key);
	if (!b->path) {
		b->path = key;
		b->file = is_file(path);
		pp->nprobes++;
	}
	return b;
}

/* Where <name> or "name" is: the path into `path` (returned), or for a
 * bundled header its name; *dir_index as struct cpp_file's. NULL when
 * nowhere. next: #include_next, the search goes on after the directory
 * the includer came from. */
static const char *find_header(struct cpp *pp, const char *name, int quoted, const struct cpp_file *from,
			       int next, int *dir_index, char *path, size_t cap)
{
	int ndirs = pp->o->ndirs, start = 0;
	if (path_is_abs(name)) {
		*dir_index = -1;
		if (strlen(name) < cap && probe_path(pp, name)->file) {
			snprintf(path, cap, "%s", name);
			return path;
		}
		return NULL;
	}
	if (next && from) {
		start = from->dir_index + 1;
	} else if (quoted && from && !from->builtin) {
		const char *slash = strrchr(from->path, '/');
		int n = snprintf(path, cap, "%.*s%s", slash ? (int)(slash - from->path + 1) : 0, from->path, name);
		*dir_index = -1;
		if (n > 0 && (size_t)n < cap && probe_path(pp, path)->file)
			return path;
	}
	for (int i = start; i < ndirs; i++) {
		const char *d = pp->o->dirs[i];
		size_t dl = strlen(d);
		int n = snprintf(path, cap, "%s%s%s", d, dl && d[dl - 1] == '/' ? "" : "/", name);
		*dir_index = i;
		if (n > 0 && (size_t)n < cap && probe_path(pp, path)->file)
			return path;
	}
	if (start <= ndirs && cparse_builtin_header(name)) {
		*dir_index = ndirs;
		snprintf(path, cap, "%s", name);
		return path;
	}
	return NULL;
}

static void note_file(struct cpp *pp, uint32_t id, int builtin)
{
	if (id >= pp->file_builtin_cap) {
		uint32_t cap = pp->file_builtin_cap ? pp->file_builtin_cap : 64;
		while (cap <= id)
			cap *= 2;
		uint8_t *nb = arena_alloc(&pp->t->mem, cap);
		if (pp->file_builtin_cap)
			memcpy(nb, pp->file_builtin, pp->file_builtin_cap);
		pp->file_builtin = nb;
		pp->file_builtin_cap = cap;
	}
	pp->file_builtin[id] = (uint8_t)(builtin ? 2 : 1);
}

int cpp_file_builtin(const struct cpp *pp, uint32_t file)
{
	return file >= pp->file_builtin_cap || pp->file_builtin[file] != 1;
}

/* The file at path (or the bundled header of that name), read once. */
static struct cpp_file *load_file(struct cpp *pp, const char *path, int dir_index, span at)
{
	int builtin = dir_index == pp->o->ndirs;
	char real[PATH_MAX];
	const char *key;
	if (builtin) {
		snprintf(real, sizeof real, "<%s>", path);
		key = intern_cstr(&pp->t->names, real);
	} else {
		struct probe *b = probe_path(pp, path);
		if (!b->real)
			b->real = intern_cstr(&pp->t->names, realpath(path, real) ? real : path);
		key = b->real;
	}
	for (uint32_t i = 0; i < pp->nfiles; i++)
		if (pp->files[i].key == key)
			return &pp->files[i];
	if (pp->nfiles == CPP_MAX_FILES) {
		pp_limit(pp, at, "the headers read are more than", "CPP_MAX_FILES", CPP_MAX_FILES);
		return NULL;
	}
	int id;
	if (builtin) {
		const char *text = cparse_builtin_header(path);
		id = (int)diag_add_file(real, text, strlen(text));
	} else {
		id = diag_load_file(path);
		if (id < 0) {
			pp->failed = 1;
			return NULL;
		}
	}
	struct cpp_file *f = &pp->files[pp->nfiles++];
	f->path = diag_file((uint32_t)id)->name;
	f->key = key;
	f->id = (uint32_t)id;
	f->builtin = (uint8_t)builtin;
	f->once = 0;
	f->dir_index = dir_index;
	note_file(pp, f->id, builtin);
	struct cparse *t = pp->t;
	if (t->nfiles == t->files_cap) {
		uint32_t cap = t->files_cap ? t->files_cap * 2 : 32;
		const char **nf = arena_alloc(&t->mem, cap * sizeof *nf);
		if (t->nfiles)
			memcpy(nf, t->files, t->nfiles * sizeof *nf);
		t->files = nf;
		t->files_cap = cap;
	}
	t->files[t->nfiles++] = f->path;
	return f;
}

static int push_file(struct cpp *pp, struct cpp_file *f, uint32_t id, span at)
{
	if (pp->ninc == CPP_MAX_INCLUDE_DEPTH) {
		pp_limit(pp, at, "#include nested deeper than", "CPP_MAX_INCLUDE_DEPTH", CPP_MAX_INCLUDE_DEPTH);
		return 0;
	}
	const struct source_file *sf = diag_file(id);
	struct lexer *lx = &pp->inc[pp->ninc++];
	memset(lx, 0, sizeof *lx);
	lx->c.s = sf->text;
	lx->c.len = sf->len;
	lx->file = id;
	lx->bol = 1;
	lx->f = f;
	lx->cond_base = pp->nconds;
	splice(&lx->c);
	return 1;
}

/* The next of the prelude, the -D lines and the headers named: 0 when
 * there is none left. */
static int open_pending(struct cpp *pp)
{
	for (int k = 0; k < 2; k++)
		if (pp->prelude[k] >= 0) {
			uint32_t id = (uint32_t)pp->prelude[k];
			pp->prelude[k] = -1;
			note_file(pp, id, 1);
			return push_file(pp, NULL, id, (span){id, 0, 0});
		}
	while (pp->next_header < pp->nheaders && !pp->stopped) {
		const char *h = pp->headers[pp->next_header++];
		struct cpp_file *f = load_file(pp, h, -1, (span){0, 0, 0});
		if (!f)
			continue;
		/* A named header may already have been read via #include. */
		pp->t->header_ids[pp->t->nheaders++] = f->id;
		if (f->once)
			continue;   /* an earlier header included it */
		return push_file(pp, f, f->id, (span){f->id, 0, 0});
	}
	return 0;
}

static void do_include(struct cpp *pp, struct lexer *lx, const struct ctok *dir, int next)
{
	char name[1024], path[4096];
	int quoted = 0, ok = 0;
	struct src *c = &lx->c;
	struct cpp_file *from = lx->f;
	while (lc(c) == ' ' || lc(c) == '\t')
		la(c);
	uint32_t start = c->pos;
	span sp = dir->sp;
	if (!lx->has_peek && (lc(c) == '<' || lc(c) == '"')) {
		int close = lc(c) == '<' ? '>' : '"';
		size_t n = 0;
		quoted = close == '"';
		la(c);
		while (lc(c) != -1 && lc(c) != '\n' && lc(c) != close && n + 1 < sizeof name) {
			name[n++] = (char)lc(c);
			la(c);
		}
		name[n] = 0;
		ok = lc(c) == close && n > 0 && strlen(name) == n;
		if (ok)
			la(c);
		sp = (span){lx->file, start, c->pos};
		skip_line(pp, lx);
	} else {
		/* #include MACRO */
		struct tvec line = {0}, ex = {0};
		struct ctok t;
		while (line_tok(pp, lx, &t)) {
			t.flags &= (uint8_t)~TF_BOL;
			tv_push(&pp->tmp, &line, &t);
		}
		expand_list(pp, line.v, line.n, &ex, dir->sp);
		uint32_t i = 0;
		ok = header_name(pp, ex.v, ex.n, &i, name, sizeof name, &quoted) == 0;
	}
	if (!ok) {
		pp_err(pp, sp, "#include needs \"FILE\" or <FILE>");
		return;
	}
	if (pp->stopped)
		return;
	int dir_index = 0;
	if (!find_header(pp, name, quoted, from, next, &dir_index, path, sizeof path)) {
		pp_err(pp, sp, "cannot find the header %c%s%c", quoted ? '"' : '<', name, quoted ? '"' : '>');
		return;
	}
	if (++pp->nincludes > CPP_MAX_INCLUDES) {
		pp_limit(pp, sp, "the #include directives carried out are more than", "CPP_MAX_INCLUDES", CPP_MAX_INCLUDES);
		return;
	}
	struct cpp_file *f = load_file(pp, path, dir_index, sp);
	if (!f || f->once)
		return;
	push_file(pp, f, f->id, sp);
}

/* ---- directives ---------------------------------------------------------------- */

static void do_pragma(struct cpp *pp, struct lexer *lx)
{
	struct ctok t[6];
	int n = 0;
	while (n < 6 && line_tok(pp, lx, &t[n]))
		n++;
	if (n == 6)
		skip_line(pp, lx);
	if (n >= 1 && t[0].kind == TK_IDENT && !strcmp(t[0].text, "once")) {
		if (lx->f)
			lx->f->once = 1;
		return;
	}
	if (!(n >= 3 && t[0].kind == TK_IDENT && !strcmp(t[0].text, "pack") && t[1].kind == TK_PUNCT &&
	      t[1].punct == '('))
		return;
	/* #pragma pack(): (), (N), (push), (push, N), (pop) */
	uint32_t pack = pp->pack;
	int i = 2;
	if (t[i].kind == TK_IDENT && !strcmp(t[i].text, "push")) {
		if (pp->npack_stack == CPP_MAX_PACK_DEPTH) {
			pp_err(pp, t[i].sp, "#pragma pack(push) nested deeper than CPP_MAX_PACK_DEPTH = %d",
			       CPP_MAX_PACK_DEPTH);
			return;
		}
		pp->pack_stack[pp->npack_stack++] = pack;
		i++;
		if (i < n && t[i].kind == TK_PUNCT && t[i].punct == ',')
			i++;
	} else if (t[i].kind == TK_IDENT && !strcmp(t[i].text, "pop")) {
		if (pp->npack_stack)
			pack = pp->pack_stack[--pp->npack_stack];
		i++;
	} else if (t[i].kind == TK_PUNCT && t[i].punct == ')') {
		pack = 0;
	}
	if (i < n && t[i].kind == TK_NUMBER) {
		uint64_t v = 0;
		int base = 10, uns = 0, longs = 0;
		if (num_parse(t[i].text, &v, &base, &uns, &longs) != 0 ||
		    !(v == 1 || v == 2 || v == 4 || v == 8 || v == 16)) {
			pp_err(pp, t[i].sp, "#pragma pack takes 1, 2, 4, 8 or 16");
			return;
		}
		pack = (uint32_t)v;
	}
	pp->pack = pack;
	if (pp->npacks == pp->packs_cap) {
		uint32_t cap = pp->packs_cap ? pp->packs_cap * 2 : 16;
		struct pack_event *np = arena_alloc(&pp->t->mem, cap * sizeof *np);
		if (pp->npacks)
			memcpy(np, pp->packs, pp->npacks * sizeof *np);
		pp->packs = np;
		pp->packs_cap = cap;
	}
	pp->packs[pp->npacks++] = (struct pack_event){pp->out.n, pack};
}

uint32_t cpp_pack_at(const struct cpp *pp, uint32_t tok_index)
{
	uint32_t pack = 0;
	for (uint32_t i = 0; i < pp->npacks && pp->packs[i].tok <= tok_index; i++)
		pack = pp->packs[i].pack;
	return pack;
}

/* The rest of the line as text, for #error. */
static void line_text(struct cpp *pp, struct lexer *lx, char *buf, size_t cap)
{
	struct ctok t;
	size_t n = 0;
	buf[0] = 0;
	while (line_tok(pp, lx, &t)) {
		int r = snprintf(buf + n, cap - n, "%s%s", n ? " " : "", t.text);
		if (r < 0 || (size_t)r >= cap - n)
			break;
		n += (size_t)r;
	}
	skip_line(pp, lx);
}

static void directive(struct cpp *pp, struct lexer *lx, const struct ctok *hash)
{
	struct ctok t;
	uint8_t q = pp->quiet;
	if (pp->skipping)
		pp->quiet = 1;   /* nothing in a skipped group is an error but its nesting */
	int more = line_tok(pp, lx, &t);
	pp->quiet = q;
	if (!more)
		return;
	const char *d = t.kind == TK_IDENT ? t.text : "";
	if (t.kind != TK_IDENT && t.kind != TK_NUMBER) {
		if (!pp->skipping)
			pp_err(pp, t.sp, "expected a directive name after '#'");
		skip_line(pp, lx);
		return;
	}
	int is_if = !strcmp(d, "if"), is_ifdef = !strcmp(d, "ifdef"), is_ifndef = !strcmp(d, "ifndef");
	int is_elifdef = !strcmp(d, "elifdef"), is_elifndef = !strcmp(d, "elifndef");
	if (is_if || is_ifdef || is_ifndef) {
		if (pp->nconds == CPP_MAX_CONDS) {
			pp_limit(pp, t.sp, "#if nested deeper than", "CPP_MAX_CONDS", CPP_MAX_CONDS);
			return;
		}
		if (pp->nconds - lx->cond_base >= CPP_MAX_COND_DEPTH) {
			pp_limit(pp, t.sp, "#if nested deeper in one file than", "CPP_MAX_COND_DEPTH",
				 CPP_MAX_COND_DEPTH);
			return;
		}
		struct cond *c = &pp->conds[pp->nconds++];
		c->sp = t.sp;
		c->outer_skip = pp->skipping;
		c->in_else = 0;
		int v = 0;
		if (pp->skipping) {
			skip_line(pp, lx);
		} else if (is_if) {
			v = eval_if(pp, lx, t.sp);
		} else {
			struct ctok name;
			if (!line_tok(pp, lx, &name) || name.kind != TK_IDENT)
				pp_err(pp, t.sp, "#%s needs a macro name", d);
			else
				v = (macro_find(pp, name.text) != NULL) == is_ifdef;
			skip_line(pp, lx);
		}
		c->taken = (uint8_t)(c->outer_skip || v);
		pp->skipping = (uint8_t)!(!c->outer_skip && v);
		return;
	}
	if (!strcmp(d, "elif") || is_elifdef || is_elifndef || !strcmp(d, "else") || !strcmp(d, "endif")) {
		if (pp->nconds == lx->cond_base) {
			pp_err(pp, t.sp, "#%s without #if", d);
			skip_line(pp, lx);
			return;
		}
		struct cond *c = &pp->conds[pp->nconds - 1];
		if (d[1] == 'n') {   /* endif */
			pp->skipping = c->outer_skip;
			pp->nconds--;
			skip_line(pp, lx);
			return;
		}
		if (c->in_else) {
			pp_err(pp, t.sp, "#%s after #else", d);
			skip_line(pp, lx);
			return;
		}
		int v = 0;
		if (d[2] == 's') {   /* else */
			c->in_else = 1;
			v = 1;
			skip_line(pp, lx);
		} else if (c->taken) {
			skip_line(pp, lx);
		} else if (is_elifdef || is_elifndef) {
			struct ctok name;
			pp->skipping = 0;
			if (!line_tok(pp, lx, &name) || name.kind != TK_IDENT)
				pp_err(pp, t.sp, "#%s needs a macro name", d);
			else
				v = (macro_find(pp, name.text) != NULL) == is_elifdef;
			skip_line(pp, lx);
		} else {
			pp->skipping = 0;
			v = eval_if(pp, lx, t.sp);
		}
		v = v && !c->taken;
		c->taken = (uint8_t)(c->taken || v);
		pp->skipping = (uint8_t)!v;
		return;
	}
	if (pp->skipping) {
		skip_line(pp, lx);
		return;
	}
	if (!strcmp(d, "define")) {
		do_define(pp, lx, t.sp);
	} else if (!strcmp(d, "undef")) {
		struct ctok name;
		if (!line_tok(pp, lx, &name) || name.kind != TK_IDENT) {
			pp_err(pp, t.sp, "#undef needs a macro name");
		} else {
			struct macro *m = macro_slot(pp, name.text, 0);
			if (m && m->special)
				pp_err(pp, name.sp, "'%s' is built in and cannot be undefined", name.text);
			else if (m)
				m->defined = 0;
		}
		skip_line(pp, lx);
	} else if (!strcmp(d, "include")) {
		do_include(pp, lx, &t, 0);
	} else if (!strcmp(d, "include_next")) {
		do_include(pp, lx, &t, 1);
	} else if (!strcmp(d, "pragma")) {
		do_pragma(pp, lx);
	} else if (!strcmp(d, "error") || !strcmp(d, "warning")) {
		char msg[400];
		line_text(pp, lx, msg, sizeof msg);
		if (d[0] == 'e')
			pp_err(pp, t.sp, "#error%s%s", msg[0] ? " " : "", msg);
		else if (!pp->quiet)
			warning_at(t.sp, "#warning %s", msg);
	} else if (!strcmp(d, "line") || !strcmp(d, "ident") || t.kind == TK_NUMBER) {
		skip_line(pp, lx);   /* accepted, without effect (docs/cparse.md §2.6) */
	} else {
		pp_err(pp, t.sp, "unknown directive #%s", t.text);
		skip_line(pp, lx);
	}
	(void)hash;
}

/* ---- the run ------------------------------------------------------------------- */

struct sbuf {
	char *s;
	size_t n, cap;
	arena *a;
};

static void sb_printf(struct sbuf *b, const char *fmt, ...) DIAG_PRINTF(2, 3);
static void sb_printf(struct sbuf *b, const char *fmt, ...)
{
	char line[1200];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n >= sizeof line)
		n = (int)sizeof line - 1;
	if (b->n + (size_t)n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap * 2 : 8192;
		while (cap < b->n + (size_t)n + 1)
			cap *= 2;
		char *ns = arena_alloc(b->a, cap);
		if (b->n)
			memcpy(ns, b->s, b->n);
		b->s = ns;
		b->cap = cap;
	}
	memcpy(b->s + b->n, line, (size_t)n + 1);
	b->n += (size_t)n;
}

static void max_text(char *buf, size_t cap, unsigned bytes, int uns, const char *suffix)
{
	uint64_t v = bytes >= 8 ? UINT64_MAX : (((uint64_t)1 << (bytes * 8)) - 1);
	if (!uns)
		v >>= 1;
	snprintf(buf, cap, "%llu%s", (unsigned long long)v, suffix);
}

/* What a compiler predefines (docs/cparse.md §2.7), as a header. */
static void prelude(struct cpp *pp, struct sbuf *b)
{
	const struct cabi *a = pp->t->abi;
	char m[40];
	sb_printf(b, "#define __STDC__ 1\n#define __STDC_VERSION__ 201112L\n#define __STDC_HOSTED__ 0\n"
		     "#define __GYR_CPARSE__ 1\n"
		     "#define __GNUC__ 12\n#define __GNUC_MINOR__ 2\n#define __GNUC_PATCHLEVEL__ 0\n"
		     "#define __VERSION__ \"gyr cparse\"\n"
		     "#define __DATE__ \"Jan  1 1970\"\n#define __TIME__ \"00:00:00\"\n"
		     "#define __CHAR_BIT__ 8\n"
		     "#define __ORDER_LITTLE_ENDIAN__ 1234\n#define __ORDER_BIG_ENDIAN__ 4321\n"
		     "#define __ORDER_PDP_ENDIAN__ 3412\n#define __BYTE_ORDER__ __ORDER_LITTLE_ENDIAN__\n");
	static const struct {
		const char *name;
		uint8_t kind;
	} sizes[] = {
		{"SHORT", CT_SHORT}, {"INT", CT_INT}, {"LONG", CT_LONG}, {"LONG_LONG", CT_LLONG},
		{"FLOAT", CT_FLOAT}, {"DOUBLE", CT_DOUBLE}, {"LONG_DOUBLE", CT_LDOUBLE},
	};
	for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++)
		sb_printf(b, "#define __SIZEOF_%s__ %u\n", sizes[i].name, a->size[sizes[i].kind]);
	sb_printf(b, "#define __SIZEOF_POINTER__ %u\n", a->ptr_size);
	sb_printf(b, "#define __SIZEOF_SIZE_T__ %u\n#define __SIZEOF_PTRDIFF_T__ %u\n"
		     "#define __SIZEOF_WCHAR_T__ %u\n", a->size[a->size_t_], a->size[a->ptrdiff],
		  a->size[a->wchar]);
	if (!a->char_signed)
		sb_printf(b, "#define __CHAR_UNSIGNED__ 1\n");
	max_text(m, sizeof m, 1, 0, "");
	sb_printf(b, "#define __SCHAR_MAX__ %s\n", m);
	max_text(m, sizeof m, a->size[CT_SHORT], 0, "");
	sb_printf(b, "#define __SHRT_MAX__ %s\n", m);
	max_text(m, sizeof m, a->size[CT_INT], 0, "");
	sb_printf(b, "#define __INT_MAX__ %s\n", m);
	max_text(m, sizeof m, a->size[CT_LONG], 0, "L");
	sb_printf(b, "#define __LONG_MAX__ %s\n", m);
	max_text(m, sizeof m, a->size[CT_LLONG], 0, "LL");
	sb_printf(b, "#define __LONG_LONG_MAX__ %s\n", m);
	/* the types of <stddef.h> and <stdint.h>, and their limits */
	static const char *const sfx[] = {[CT_INT] = "", [CT_UINT] = "U", [CT_LONG] = "L", [CT_ULONG] = "UL",
					  [CT_LLONG] = "LL", [CT_ULLONG] = "ULL", [CT_SHORT] = "",
					  [CT_USHORT] = "", [CT_SCHAR] = "", [CT_UCHAR] = ""};
	struct {
		const char *name;
		uint8_t kind;
	} types[] = {
		{"SIZE", a->size_t_}, {"PTRDIFF", a->ptrdiff}, {"INTPTR", a->intptr},
		{"UINTPTR", (uint8_t)(a->intptr + 1)}, {"WCHAR", a->wchar}, {"INTMAX", a->int64},
		{"UINTMAX", (uint8_t)(a->int64 + 1)}, {"INT8", CT_SCHAR}, {"UINT8", CT_UCHAR},
		{"INT16", a->int16}, {"UINT16", (uint8_t)(a->int16 + 1)}, {"INT32", a->int32},
		{"UINT32", (uint8_t)(a->int32 + 1)}, {"INT64", a->int64},
		{"UINT64", (uint8_t)(a->int64 + 1)},
	};
	for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) {
		int k = types[i].kind;
		int uns = k == CT_UCHAR || k == CT_USHORT || k == CT_UINT || k == CT_ULONG || k == CT_ULLONG;
		sb_printf(b, "#define __%s_TYPE__ %s\n", types[i].name, ctype_kind_name(k));
		max_text(m, sizeof m, a->size[k], uns, sfx[k]);
		sb_printf(b, "#define __%s_MAX__ %s\n", types[i].name, m);
		/* the suffix a constant of that type takes: INT64_C(x) is x ## LL */
		if (sfx[k][0])
			sb_printf(b, "#define __%s_C(c) c ## %s\n", types[i].name, sfx[k]);
		else
			sb_printf(b, "#define __%s_C(c) c\n", types[i].name);
	}
	/* the length modifier of <inttypes.h>'s PRId32 */
	sb_printf(b, "#define __GYR_PRI32__ \"%s\"\n", a->int32 == CT_LONG ? "l" : "");
	/* the GCC built-ins vendor headers use outside function bodies */
	sb_printf(b, "#define __builtin_expect(x, y) (x)\n"
		     "#define __builtin_constant_p(x) 0\n"
		     "#define __builtin_types_compatible_p(a, b) 0\n"
		     "#define __builtin_unreachable() ((void)0)\n"
		     "#define __builtin_trap() ((void)0)\n"
		     "#define __builtin_choose_expr(c, a, b) ((c) ? (a) : (b))\n"
		     "#define __has_attribute(x) 0\n#define __has_builtin(x) 0\n"
		     "#define __has_feature(x) 0\n#define __has_extension(x) 0\n"
		     "#define __has_c_attribute(x) 0\n#define __has_cpp_attribute(x) 0\n"
		     "#define __has_warning(x) 0\n");
	sb_printf(b, "%s", a->defines);
	if (pp->o->arch_defines)
		sb_printf(b, "%s", pp->o->arch_defines);
}

struct cpp *cpp_run(struct cparse *t, const struct cparse_opts *o, const char *const *headers, int n,
		    const struct ctok **toks, uint32_t *ntoks)
{
	struct cpp *pp = arena_alloc(&t->mem, sizeof *pp);
	pp->t = t;
	pp->o = o;
	arena_init(&pp->tmp, 256 * 1024);
	pp->files = arena_alloc(&t->mem, CPP_MAX_FILES * sizeof *pp->files);
	pp->work_limit = CPP_MAX_WORK;
	pp->headers = headers;
	pp->nheaders = n;
	if (n > 0)
		t->header_ids = arena_alloc(&t->mem, (size_t)n * sizeof *t->header_ids);
	pp->va_args = intern_cstr(&t->names, "__VA_ARGS__");
	pp->va_opt = intern_cstr(&t->names, "__VA_OPT__");
	pp->kw_defined = intern_cstr(&t->names, "defined");
	pp->kw_has_include = intern_cstr(&t->names, "__has_include");
	pp->kw_has_include_next = intern_cstr(&t->names, "__has_include_next");
	static const struct {
		const char *name;
		uint8_t special;
	} specials[] = {{"__FILE__", SP_FILE}, {"__LINE__", SP_LINE}, {"__COUNTER__", SP_COUNTER},
			{"__INCLUDE_LEVEL__", SP_LEVEL}};
	for (size_t i = 0; i < sizeof specials / sizeof specials[0]; i++) {
		struct macro *m = macro_slot(pp, intern_cstr(&t->names, specials[i].name), 1);
		m->special = specials[i].special;
		m->defined = 1;
		m->builtin = 1;
	}
	struct sbuf b = {NULL, 0, 0, &t->mem};
	prelude(pp, &b);
	pp->prelude[0] = (int)diag_add_file("<built-in>", b.s, b.n);
	pp->prelude[1] = -1;
	if (o->ndefs) {
		struct sbuf d = {NULL, 0, 0, &t->mem};
		for (int i = 0; i < o->ndefs; i++) {
			const char *eq = strchr(o->defs[i], '=');
			size_t nl = eq ? (size_t)(eq - o->defs[i]) : strlen(o->defs[i]);
			sb_printf(&d, "#define %.*s %s\n", (int)(nl > 1000 ? 1000 : nl), o->defs[i],
				  eq ? eq + 1 : "1");
		}
		pp->prelude[1] = (int)diag_add_file("<command line>", d.s, d.n);
	}
	for (;;) {
		struct ctok tk;
		if (pp->nctx == 0)
			arena_reset(&pp->tmp);
		expanded_next(pp, &tk);
		if (tk.kind == TK_EOF)
			break;
		if (pp->out.n >= CPP_MAX_TOKENS) {
			pp_limit(pp, tk.sp, "the headers come to more than", "CPP_MAX_TOKENS", CPP_MAX_TOKENS);
			break;
		}
		if (cpp_file_builtin(pp, tk.sp.file))
			tk.flags |= TF_BUILTIN;
		else
			tk.flags &= (uint8_t)~TF_BUILTIN;
		tv_push(&t->mem, &pp->out, &tk);
	}
	/* a limit ends the run: leave nothing half open */
	while (pp->nctx) {
		if (pp->ctx[pp->nctx - 1].m)
			pp->ctx[pp->nctx - 1].m->busy = 0;
		pp->nctx--;
	}
	pp->ninc = 0;
	pp->next_header = pp->nheaders;
	struct ctok end = tok_eof;
	if (pp->out.n)
		end.sp = (span){pp->out.v[pp->out.n - 1].sp.file, pp->out.v[pp->out.n - 1].sp.end,
				pp->out.v[pp->out.n - 1].sp.end};
	tv_push(&t->mem, &pp->out, &end);
	*toks = pp->out.v;
	*ntoks = pp->out.n - 1;
	t->ntokens = pp->out.n - 1;
	arena_reset(&pp->tmp);
	return pp;
}

uint32_t cpp_macros(struct cpp *pp, const struct cmacro_info **out)
{
	uint32_t n = 0;
	for (struct macro *m = pp->all_first; m; m = m->all)
		n += m->defined && !m->special;
	struct cmacro_info *v = arena_alloc(&pp->t->mem, (size_t)(n + 1) * sizeof *v);
	n = 0;
	for (struct macro *m = pp->all_first; m; m = m->all) {
		if (!m->defined || m->special)
			continue;
		v[n].name = m->name;
		v[n].sp = m->sp;
		v[n].function_like = m->fn;
		v[n].builtin = m->builtin;
		v[n].body = m->body;
		v[n].nbody = m->nbody;
		n++;
	}
	*out = v;
	return n;
}

const struct ctok *cpp_expand_macro(struct cpp *pp, const struct cmacro_info *mi, uint32_t *n)
{
	struct macro *m = macro_find(pp, mi->name);
	struct tvec out = {0};
	*n = 0;
	if (!m || m->fn)
		return NULL;
	arena_reset(&pp->tmp);
	pp->quiet = 1;
	pp->failed = 0;
	pp->stopped = 0;
	pp->work = 0;
	pp->work_limit = CPP_MAX_EXPANSION * 4;
	struct tvec body = {0};
	for (uint32_t i = 0; i < m->nbody; i++) {
		struct ctok t = m->body[i];
		t.sp = m->sp;
		tv_push(&pp->tmp, &body, &t);
	}
	m->busy = 1;
	expand_list(pp, body.v, body.n, &out, m->sp);
	m->busy = 0;
	while (pp->nctx) {
		if (pp->ctx[pp->nctx - 1].m)
			pp->ctx[pp->nctx - 1].m->busy = 0;
		pp->nctx--;
	}
	int bad = pp->failed || pp->stopped;
	pp->quiet = 0;
	pp->stopped = 0;
	if (bad)
		return NULL;
	struct ctok *v = arena_alloc(&pp->t->mem, (size_t)(out.n + 1) * sizeof *v);
	if (out.n)
		memcpy(v, out.v, (size_t)out.n * sizeof *v);
	v[out.n] = tok_eof;
	*n = out.n;
	return v;
}

/* The expansion arena is the only memory that is not the table's. */
void cpp_free(struct cpp *pp)
{
	if (pp)
		arena_free(&pp->tmp);
}
