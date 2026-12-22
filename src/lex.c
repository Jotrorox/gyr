/* Hand-written scanner. The whole file is in memory, so it is one pass over
 * a byte array with no buffering. Newlines are tokens because statements end
 * at the end of a line; runs of blank and comment-only lines collapse into
 * one NEWLINE, and none is emitted before the first token. Whether a newline
 * inside brackets is whitespace is the parser's call. */

#include "lex.h"

#include <stdlib.h>
#include <string.h>

static const char *const tok_names[TOK__COUNT] = {
#define X(name, spelling) [TOK_##name] = #name,
	TOK_VALUE_KINDS(X) TOK_KEYWORDS(X) TOK_OPERATORS(X)
#undef X
};

static const char *const tok_spellings[TOK__COUNT] = {
#define X(name, spelling) [TOK_##name] = spelling,
	TOK_VALUE_KINDS(X) TOK_KEYWORDS(X) TOK_OPERATORS(X)
#undef X
};

const char *tok_name(enum tok_kind k)
{
	return (unsigned)k < TOK__COUNT ? tok_names[k] : "?";
}

const char *tok_spelling(enum tok_kind k)
{
	return (unsigned)k < TOK__COUNT ? tok_spellings[k] : "?";
}

/* Word and operator spellings have disjoint first bytes. Index zero
 * terminates each first-byte chain. */
static const struct {
	const char *text;
	uint32_t len;
	enum tok_kind kind;
} fixed[] = {
	{NULL, 0, TOK_EOF},
#define X(name, spelling) {spelling, sizeof(spelling) - 1, TOK_##name},
	TOK_KEYWORDS(X)
	TOK_OPERATORS(X)
#undef X
#define X(spelling) {spelling, sizeof(spelling) - 1, TOK_RESERVED},
	TOK_RESERVED_WORDS(X)
#undef X
};

enum { NFIXED = sizeof fixed / sizeof fixed[0] };

struct lexer {
	arena *a;
	uint32_t file;
	const char *s;
	uint32_t n, i;
	struct token *toks;
	uint32_t ntoks, cap;
	unsigned first[256], next[NFIXED];
};

/* Byte at offset i, or 0 past the end (the text is NUL-terminated, but an
 * embedded NUL must not end the scan, so compare against n). */
static int at(const struct lexer *l, uint32_t i)
{
	return i < l->n ? (unsigned char)l->s[i] : 0;
}

static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_alpha(int c) { return (c | 0x20) >= 'a' && (c | 0x20) <= 'z'; }
static int is_ident_start(int c) { return is_alpha(c) || c == '_'; }
static int is_ident_char(int c) { return is_ident_start(c) || is_digit(c); }

static int digit_value(int c)
{
	if (is_digit(c))
		return c - '0';
	if (is_alpha(c))
		return (c | 0x20) - 'a' + 10;
	return 99;
}

static span mkspan(const struct lexer *l, uint32_t start, uint32_t end)
{
	span sp = {l->file, start, end};
	return sp;
}

static struct token *emit(struct lexer *l, enum tok_kind kind, uint32_t start, uint32_t end)
{
	if (l->ntoks == l->cap) {
		/* Grown in the arena by doubling: at most as much again is left
		 * behind. Every token but EOF takes at least one byte, so the
		 * count is bounded by the file's length. */
		uint32_t cap = l->cap ? l->cap * 2 : 256;
		/* Avoid repeated copies for typical source. Cap the estimate
		 * for files dominated by comments or string literals. */
		if (!l->cap)
			while (cap < 65536 && cap < l->n / 3)
				cap *= 2;
		struct token *t = arena_alloc(l->a, cap * sizeof *t);
		if (l->ntoks)
			memcpy(t, l->toks, l->ntoks * sizeof *t);
		l->toks = t;
		l->cap = cap;
	}
	struct token *t = &l->toks[l->ntoks++];
	t->kind = kind;
	t->sp = mkspan(l, start, end);
	t->value = 0;
	return t;
}

static enum tok_kind last_kind(const struct lexer *l)
{
	return l->ntoks ? l->toks[l->ntoks - 1].kind : TOK_NEWLINE;
}

/* ---- numbers ------------------------------------------------------------- */

/* Scans the digit run starting at l->i (letters included, so `12ab` and
 * `0b102` are one bad literal rather than a literal and an identifier),
 * checks digits and separators, and accumulates the value. Returns 0 if an
 * error was reported. */
static int scan_digits(struct lexer *l, unsigned base, const char *what,
		       uint64_t *value, int *overflow)
{
	uint32_t start = l->i;
	int ok = 1;

	while (is_ident_char(at(l, l->i)))
		l->i++;
	if (l->i == start) {
		error_at(mkspan(l, start - 2, start), "%s literal has no digits", what);
		return 0;
	}
	for (uint32_t j = start; j < l->i; j++) {
		int c = at(l, j);
		if (c == '_') {
			if (j == start || j + 1 == l->i || at(l, j + 1) == '_' ||
			    (j > start && at(l, j - 1) == '_')) {
				error_at(mkspan(l, j, j + 1), "'_' in a number must sit between two digits");
				return 0;
			}
			continue;
		}
		unsigned d = (unsigned)digit_value(c);
		if (d >= base) {
			error_at(mkspan(l, j, j + 1), "invalid character '%c' in %s literal", c, what);
			return 0;
		}
		if (*value > (UINT64_MAX - d) / base)
			*overflow = 1;
		*value = *value * base + d;
	}
	return ok;
}

static void lex_number(struct lexer *l)
{
	uint32_t start = l->i;
	uint64_t value = 0;
	int overflow = 0, ok;
	enum tok_kind kind = TOK_INT;

	if (at(l, start) == '0' && (at(l, start + 1) == 'x' || at(l, start + 1) == 'b')) {
		int hex = at(l, start + 1) == 'x';
		l->i += 2;
		ok = scan_digits(l, hex ? 16 : 2, hex ? "hexadecimal" : "binary", &value, &overflow);
	} else {
		ok = scan_digits(l, 10, "integer", &value, &overflow);
		/* A fraction needs a digit after the dot, so `500.ms()` and `0..n`
		 * stay integers; and after a `.` (as in `t.0.1`) the digits are a
		 * field index, never a decimal. */
		if (ok && at(l, l->i) == '.' && is_digit(at(l, l->i + 1)) &&
		    last_kind(l) != TOK_DOT) {
			uint64_t frac = 0;
			int frac_overflow = 0;
			l->i++;
			ok = scan_digits(l, 10, "decimal", &frac, &frac_overflow);
			kind = TOK_DECIMAL;
		}
	}
	struct token *t = emit(l, kind, start, l->i);
	if (ok && overflow && kind == TOK_INT)
		error_at(t->sp, "integer literal does not fit in 64 bits");
	else if (kind == TOK_INT)
		t->value = value;
}

/* ---- strings and bytes --------------------------------------------------- */

/* Length of the valid UTF-8 sequence at i, or 0. */
static uint32_t utf8_len(const struct lexer *l, uint32_t i)
{
	int c = at(l, i);
	uint32_t len, cp;
	if (c < 0x80)
		return 1;
	if (c >= 0xc2 && c <= 0xdf)
		len = 2, cp = (uint32_t)c & 0x1f;
	else if (c >= 0xe0 && c <= 0xef)
		len = 3, cp = (uint32_t)c & 0x0f;
	else if (c >= 0xf0 && c <= 0xf4)
		len = 4, cp = (uint32_t)c & 0x07;
	else
		return 0;
	for (uint32_t k = 1; k < len; k++) {
		int cc = at(l, i + k);
		if ((cc & 0xc0) != 0x80)
			return 0;
		cp = cp << 6 | ((uint32_t)cc & 0x3f);
	}
	if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10ffff)) ||
	    (cp >= 0xd800 && cp <= 0xdfff))
		return 0;
	return len;
}

/* Scans one escape after the backslash at l->i. Returns the byte value for
 * simple and \x escapes (\u yields 0x100+), or -1 after an error. */
static long lex_escape(struct lexer *l, int unicode_ok)
{
	uint32_t bs = l->i++;
	int c = at(l, l->i);

	switch (c) {
	case 'n': l->i++; return '\n';
	case 'r': l->i++; return '\r';
	case 't': l->i++; return '\t';
	case '0': l->i++; return 0;
	case '\\': case '"': case '\'': l->i++; return c;
	case 'x': {
		int hi = digit_value(at(l, l->i + 1)), lo = digit_value(at(l, l->i + 2));
		if (hi > 15 || lo > 15) {
			error_at(mkspan(l, bs, l->i + 1), "\\x needs two hexadecimal digits");
			l->i++;
			return -1;
		}
		l->i += 3;
		long v = hi * 16 + lo;
		if (unicode_ok && v > 0x7f) {
			error_at(mkspan(l, bs, l->i), "\\x above 7f in a string; use \\u{...} or a b\"...\" string");
			return -1;
		}
		return v;
	}
	case 'u': {
		uint32_t cp = 0, nd = 0;
		if (!unicode_ok) {
			error_at(mkspan(l, bs, l->i + 1), "\\u{...} is only allowed in \"...\" strings");
			l->i++;
			return -1;
		}
		if (at(l, l->i + 1) != '{') {
			error_at(mkspan(l, bs, l->i + 1), "\\u must be followed by {hex digits}");
			l->i++;
			return -1;
		}
		l->i += 2;
		while (digit_value(at(l, l->i)) < 16 && nd < 7)
			cp = cp * 16 + (uint32_t)digit_value(at(l, l->i++)), nd++;
		if (at(l, l->i) != '}' || nd == 0 || nd > 6 || cp > 0x10ffff ||
		    (cp >= 0xd800 && cp <= 0xdfff)) {
			error_at(mkspan(l, bs, l->i), "invalid unicode escape");
			return -1;
		}
		l->i++;
		return 0x100 + (long)cp;
	}
	default:
		if (c >= 0x20 && c < 0x7f) {
			error_at(mkspan(l, bs, l->i + 1), "unknown escape '\\%c'", c);
			l->i++;
		} else {
			error_at(mkspan(l, bs, l->i), "unknown escape");
		}
		return -1;
	}
}

/* Scans the body of "..." (utf8) or b"..." after the opening quote. */
static void lex_string(struct lexer *l, uint32_t start, int utf8)
{
	for (;;) {
		int c = at(l, l->i);
		if (l->i >= l->n || c == '\n') {
			error_at(mkspan(l, start, start + 1 + !utf8), "unterminated string literal");
			break;
		}
		if (c == '"') {
			l->i++;
			break;
		}
		if (c == '\\') {
			lex_escape(l, utf8);
		} else if (c < 0x20 || c == 0x7f) {
			if (c != '\t')
				error_at(mkspan(l, l->i, l->i + 1),
					 "control character 0x%02x in string literal; use an escape", c);
			l->i++;
		} else if (c >= 0x80) {
			uint32_t len = utf8_len(l, l->i);
			if (!utf8 || !len) {
				error_at(mkspan(l, l->i, l->i + 1), utf8
					 ? "invalid UTF-8 in string literal"
					 : "non-ASCII byte in byte string; use \\x");
				len = len ? len : 1;
			}
			l->i += len;
		} else {
			l->i++;
		}
	}
	emit(l, utf8 ? TOK_STRING : TOK_BYTES, start, l->i);
}

/* b'x' after the opening quote. */
static void lex_byte(struct lexer *l, uint32_t start)
{
	long v = -1;
	int c = at(l, l->i);

	if (c == '\'' || c == '\n' || l->i >= l->n) {
		error_at(mkspan(l, start, l->i + (c == '\'')), "empty byte literal");
		l->i += c == '\'';
		emit(l, TOK_BYTE, start, l->i);
		return;
	}
	if (c == '\\') {
		v = lex_escape(l, 0);
	} else if (c >= 0x20 && c < 0x7f) {
		v = c;
		l->i++;
	} else {
		error_at(mkspan(l, l->i, l->i + 1), "byte literal must be printable ASCII or an escape");
		l->i++;
	}
	if (at(l, l->i) == '\'') {
		l->i++;
	} else {
		/* Find the closing quote on this line to resynchronise; only
		 * complain if the content itself was fine. */
		uint32_t j = l->i;
		while (j < l->n && at(l, j) != '\'' && at(l, j) != '\n')
			j++;
		if (at(l, j) == '\'') {
			if (v >= 0)
				error_at(mkspan(l, start, j + 1), "byte literal holds more than one byte");
			l->i = j + 1;
		} else {
			error_at(mkspan(l, start, start + 2), "unterminated byte literal");
		}
		v = -1;
	}
	struct token *t = emit(l, TOK_BYTE, start, l->i);
	if (v >= 0)
		t->value = (uint64_t)v;
}

/* ---- identifiers and the rest ------------------------------------------ */

static void lex_word(struct lexer *l)
{
	uint32_t start = l->i;
	while (is_ident_char(at(l, l->i)))
		l->i++;
	uint32_t len = l->i - start;

	for (unsigned k = l->first[(unsigned char)l->s[start]]; k; k = l->next[k]) {
		if (fixed[k].len == len && memcmp(fixed[k].text, l->s + start, len) == 0) {
			struct token *t = emit(l, fixed[k].kind, start, l->i);
			if (t->kind == TOK_RESERVED)
				error_at(t->sp, "'%s' is a reserved keyword", fixed[k].text);
			return;
		}
	}
	emit(l, TOK_IDENT, start, l->i);
}

static int lex_operator(struct lexer *l)
{
	uint32_t rest = l->n - l->i;
	for (unsigned k = l->first[(unsigned char)l->s[l->i]]; k; k = l->next[k]) {
		if (fixed[k].len <= rest &&
		    memcmp(fixed[k].text, l->s + l->i, fixed[k].len) == 0) {
			emit(l, fixed[k].kind, l->i, l->i + fixed[k].len);
			l->i += fixed[k].len;
			return 1;
		}
	}
	return 0;
}

static void bad_char(struct lexer *l)
{
	uint32_t start = l->i;
	int c = at(l, l->i);

	/* An ERROR token stands in for the character, so the parser can go
	 * on (and stays quiet about it: it has been reported here). */
	if (c >= 0x80) {
		uint32_t len = utf8_len(l, l->i);
		if (len) {
			l->i += len;
			error_at(mkspan(l, start, l->i), "non-ASCII character outside a string or comment");
			emit(l, TOK_ERROR, start, l->i);
			return;
		}
	}
	l->i++;
	if (c == '\'') {
		/* 'x' or '\n': one error for the whole quoted character */
		uint32_t j = l->i + (at(l, l->i) == '\\');
		if (j < l->n && at(l, j) != '\n' && at(l, j + 1) == '\'')
			l->i = j + 2;
		emit(l, TOK_ERROR, start, l->i);
		error_at(mkspan(l, start, l->i), "unexpected character '''; a byte is written b'x'");
		return;
	}
	emit(l, TOK_ERROR, start, l->i);
	if (c >= 0x20 && c < 0x7f)
		error_at(mkspan(l, start, l->i), "unexpected character '%c'", c);
	else
		error_at(mkspan(l, start, l->i), "unexpected byte 0x%02x", c);
}

struct token *lex(arena *a, uint32_t file, uint32_t *ntokens)
{
	const struct source_file *f = diag_file(file);
	struct lexer l = {.a = a, .file = file, .s = f->text, .n = f->len};

	/* Prepend in reverse order to keep longest operators first. */
	for (unsigned k = NFIXED - 1; k; k--) {
		unsigned char c = (unsigned char)fixed[k].text[0];
		l.next[k] = l.first[c];
		l.first[c] = k;
	}

	while (l.i < l.n) {
		int c = at(&l, l.i);

		if (c == '\n') {
			if (l.ntoks && last_kind(&l) != TOK_NEWLINE)
				emit(&l, TOK_NEWLINE, l.i, l.i + 1);
			l.i++;
		} else if (c == ' ' || c == '\t' || c == '\r') {
			l.i++;
		} else if (c == '/' && at(&l, l.i + 1) == '/') {
			while (l.i < l.n && at(&l, l.i) != '\n')
				l.i++;
		} else if (c == 'b' && (at(&l, l.i + 1) == '\'' || at(&l, l.i + 1) == '"')) {
			uint32_t start = l.i;
			l.i += 2;
			if (at(&l, start + 1) == '"')
				lex_string(&l, start, 0);
			else
				lex_byte(&l, start);
		} else if (is_ident_start(c)) {
			lex_word(&l);
		} else if (is_digit(c)) {
			lex_number(&l);
		} else if (c == '"') {
			uint32_t start = l.i++;
			lex_string(&l, start, 1);
		} else if (!lex_operator(&l)) {
			bad_char(&l);
		}
	}
	emit(&l, TOK_EOF, l.n, l.n);
	*ntokens = l.ntoks;
	return l.toks;
}

/* Decodes the text of a "..." or b"..." literal (the lexer checked it). */
uint32_t lex_unescape(span sp, uint8_t *out, uint32_t cap)
{
	const struct source_file *f = diag_file(sp.file);
	const char *s = f->text + sp.start, *e = f->text + sp.end;
	while (s < e && *s != '"' && *s != '\'')
		s++;
	s++;
	e--;
	uint32_t n = 0;
	while (s < e) {
		uint32_t c = (uint8_t)*s++;
		if (c == '\\' && s < e) {
			char k = *s++;
			switch (k) {
			case 'n': c = '\n'; break;
			case 'r': c = '\r'; break;
			case 't': c = '\t'; break;
			case '0': c = 0; break;
			case 'x':
				c = 0;
				for (int i = 0; i < 2 && s < e; i++, s++)
					c = c * 16 + (uint32_t)(*s <= '9' ? *s - '0' : (*s | 0x20) - 'a' + 10);
				break;
			case 'u': {
				uint32_t cp = 0;
				for (s++; s < e && *s != '}'; s++)
					cp = cp * 16 + (uint32_t)(*s <= '9' ? *s - '0' : (*s | 0x20) - 'a' + 10);
				s++;
				uint8_t u[4];
				uint32_t m;
				if (cp < 0x80) {
					u[0] = (uint8_t)cp;
					m = 1;
				} else if (cp < 0x800) {
					u[0] = (uint8_t)(0xC0 | cp >> 6);
					u[1] = (uint8_t)(0x80 | (cp & 0x3F));
					m = 2;
				} else if (cp < 0x10000) {
					u[0] = (uint8_t)(0xE0 | cp >> 12);
					u[1] = (uint8_t)(0x80 | (cp >> 6 & 0x3F));
					u[2] = (uint8_t)(0x80 | (cp & 0x3F));
					m = 3;
				} else {
					u[0] = (uint8_t)(0xF0 | cp >> 18);
					u[1] = (uint8_t)(0x80 | (cp >> 12 & 0x3F));
					u[2] = (uint8_t)(0x80 | (cp >> 6 & 0x3F));
					u[3] = (uint8_t)(0x80 | (cp & 0x3F));
					m = 4;
				}
				for (uint32_t i = 0; i < m; i++, n++)
					if (n < cap)
						out[n] = u[i];
				continue;
			}
			default: c = (uint8_t)k; break;
			}
		}
		if (n < cap)
			out[n] = (uint8_t)c;
		n++;
	}
	return n;
}
