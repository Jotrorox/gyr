/* json: the JSON reader and writer of gyr lsp (docs/lsp.md §2). */

#include "json.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- reader -------------------------------------------------------------- */

struct jr {
	arena *a;
	const unsigned char *s;
	size_t len, pos;
	char *err;
	size_t errn;
	int failed;
	char *sbuf;            /* a string's bytes while it is read (arena) */
	size_t scap;
};

static void fail(struct jr *r, const char *what)
{
	if (!r->failed)
		snprintf(r->err, r->errn, "%s at byte %zu", what, r->pos);
	r->failed = 1;
}

static void ws(struct jr *r)
{
	while (r->pos < r->len && (r->s[r->pos] == ' ' || r->s[r->pos] == '\t' ||
				   r->s[r->pos] == '\n' || r->s[r->pos] == '\r'))
		r->pos++;
}

static int lit(struct jr *r, const char *word)
{
	size_t n = strlen(word);
	if (r->len - r->pos < n || memcmp(r->s + r->pos, word, n) != 0)
		return 0;
	r->pos += n;
	return 1;
}

static void sput(struct jr *r, size_t *n, unsigned c)
{
	if (*n == r->scap) {
		size_t cap = r->scap ? r->scap * 2 : 64;
		char *b = arena_alloc(r->a, cap);
		if (*n)
			memcpy(b, r->sbuf, *n);
		r->sbuf = b;
		r->scap = cap;
	}
	r->sbuf[(*n)++] = (char)c;
}

static void put_utf8(struct jr *r, size_t *n, uint32_t cp)
{
	if (cp < 0x80) {
		sput(r, n, cp);
	} else if (cp < 0x800) {
		sput(r, n, 0xC0 | cp >> 6);
		sput(r, n, 0x80 | (cp & 0x3F));
	} else if (cp < 0x10000) {
		sput(r, n, 0xE0 | cp >> 12);
		sput(r, n, 0x80 | (cp >> 6 & 0x3F));
		sput(r, n, 0x80 | (cp & 0x3F));
	} else {
		sput(r, n, 0xF0 | cp >> 18);
		sput(r, n, 0x80 | (cp >> 12 & 0x3F));
		sput(r, n, 0x80 | (cp >> 6 & 0x3F));
		sput(r, n, 0x80 | (cp & 0x3F));
	}
}

/* The length of the well-formed UTF-8 sequence at s[0..n), or 0. */
static size_t utf8_seq(const unsigned char *s, size_t n)
{
	unsigned c = s[0];
	size_t k;
	uint32_t cp, min;
	if (c < 0x80)
		return 1;
	if (c >= 0xC2 && c <= 0xDF)
		k = 2, cp = c & 0x1F, min = 0x80;
	else if (c >= 0xE0 && c <= 0xEF)
		k = 3, cp = c & 0x0F, min = 0x800;
	else if (c >= 0xF0 && c <= 0xF4)
		k = 4, cp = c & 0x07, min = 0x10000;
	else
		return 0;
	if (n < k)
		return 0;
	for (size_t i = 1; i < k; i++) {
		if ((s[i] & 0xC0) != 0x80)
			return 0;
		cp = cp << 6 | (s[i] & 0x3F);
	}
	if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
		return 0;
	return k;
}

static int hex4(struct jr *r, uint32_t *v)
{
	if (r->len - r->pos < 4) {
		fail(r, "a \\u escape needs four hex digits");
		return -1;
	}
	*v = 0;
	for (int i = 0; i < 4; i++) {
		unsigned c = r->s[r->pos + (size_t)i];
		unsigned d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
			: c >= 'A' && c <= 'F' ? c - 'A' + 10 : 16;
		if (d == 16) {
			fail(r, "a \\u escape needs four hex digits");
			return -1;
		}
		*v = *v << 4 | d;
	}
	r->pos += 4;
	return 0;
}

/* A string; r->pos is at the opening quote. */
static const char *string(struct jr *r, uint32_t *outlen)
{
	size_t n = 0;
	r->pos++;
	r->sbuf = NULL;
	r->scap = 0;
	for (;;) {
		if (r->pos >= r->len) {
			fail(r, "unterminated string");
			return NULL;
		}
		unsigned c = r->s[r->pos];
		if (c == '"') {
			r->pos++;
			break;
		}
		if (c < 0x20) {
			fail(r, "control character in a string");
			return NULL;
		}
		if (c != '\\') {
			size_t k = utf8_seq(r->s + r->pos, r->len - r->pos);
			if (k == 0) {
				fail(r, "invalid UTF-8 in a string");
				return NULL;
			}
			for (size_t i = 0; i < k; i++)
				sput(r, &n, r->s[r->pos + i]);
			r->pos += k;
			continue;
		}
		r->pos++;
		if (r->pos >= r->len) {
			fail(r, "unterminated string");
			return NULL;
		}
		c = r->s[r->pos++];
		switch (c) {
		case '"': case '\\': case '/': sput(r, &n, c); break;
		case 'b': sput(r, &n, '\b'); break;
		case 'f': sput(r, &n, '\f'); break;
		case 'n': sput(r, &n, '\n'); break;
		case 'r': sput(r, &n, '\r'); break;
		case 't': sput(r, &n, '\t'); break;
		case 'u': {
			uint32_t cp, lo;
			if (hex4(r, &cp) != 0)
				return NULL;
			if (cp >= 0xDC00 && cp <= 0xDFFF) {
				fail(r, "lone low surrogate in a \\u escape");
				return NULL;
			}
			if (cp >= 0xD800 && cp <= 0xDBFF) {
				if (r->len - r->pos < 2 || r->s[r->pos] != '\\' || r->s[r->pos + 1] != 'u') {
					fail(r, "lone high surrogate in a \\u escape");
					return NULL;
				}
				r->pos += 2;
				if (hex4(r, &lo) != 0)
					return NULL;
				if (lo < 0xDC00 || lo > 0xDFFF) {
					fail(r, "lone high surrogate in a \\u escape");
					return NULL;
				}
				cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
			}
			put_utf8(r, &n, cp);
			break;
		}
		default:
			r->pos--;
			fail(r, "unknown escape in a string");
			return NULL;
		}
	}
	if (n > UINT32_MAX) {
		fail(r, "string too long");
		return NULL;
	}
	*outlen = (uint32_t)n;
	return n ? arena_strndup(r->a, r->sbuf, n) : arena_strndup(r->a, "", 0);
}

static void number(struct jr *r, struct json *v)
{
	size_t start = r->pos;
	int integral = 1;
	if (r->pos < r->len && r->s[r->pos] == '-')
		r->pos++;
	if (r->pos < r->len && r->s[r->pos] == '0') {
		r->pos++;
	} else if (r->pos < r->len && r->s[r->pos] >= '1' && r->s[r->pos] <= '9') {
		while (r->pos < r->len && r->s[r->pos] >= '0' && r->s[r->pos] <= '9')
			r->pos++;
	} else {
		fail(r, "malformed number");
		return;
	}
	if (r->pos < r->len && r->s[r->pos] == '.') {
		integral = 0;
		r->pos++;
		if (r->pos >= r->len || r->s[r->pos] < '0' || r->s[r->pos] > '9') {
			fail(r, "malformed number");
			return;
		}
		while (r->pos < r->len && r->s[r->pos] >= '0' && r->s[r->pos] <= '9')
			r->pos++;
	}
	if (r->pos < r->len && (r->s[r->pos] == 'e' || r->s[r->pos] == 'E')) {
		integral = 0;
		r->pos++;
		if (r->pos < r->len && (r->s[r->pos] == '+' || r->s[r->pos] == '-'))
			r->pos++;
		if (r->pos >= r->len || r->s[r->pos] < '0' || r->s[r->pos] > '9') {
			fail(r, "malformed number");
			return;
		}
		while (r->pos < r->len && r->s[r->pos] >= '0' && r->s[r->pos] <= '9')
			r->pos++;
	}
	char buf[64];
	size_t n = r->pos - start;
	if (n >= sizeof buf) {
		/* Longer than our conversion buffer; still a number. */
		v->number_overflow = 1;
		v->kind = JSON_NUMBER;
		v->d = r->s[start] == '-' ? -1e308 : 1e308;
		return;
	}
	memcpy(buf, r->s + start, n);
	buf[n] = '\0';
	v->kind = JSON_NUMBER;
	v->d = strtod(buf, NULL);
	if (integral) {
		int neg = buf[0] == '-';
		uint64_t u = 0;
		int over = 0;
		for (const char *p = buf + neg; *p; p++) {
			unsigned dgt = (unsigned)(*p - '0');
			if (u > (UINT64_MAX - dgt) / 10)
				over = 1;
			else
				u = u * 10 + dgt;
		}
		if (!over && (neg ? u <= (uint64_t)INT64_MAX + 1 : u <= (uint64_t)INT64_MAX)) {
			v->is_int = 1;
			v->i = neg ? (int64_t)(0 - u) : (int64_t)u;
		} else {
			v->number_overflow = 1;
		}
	}
}

static struct json *value(struct jr *r, int depth);

/* Appends x to the growing list *v (doubling in the arena). */
static void push(arena *a, void ***v, uint32_t *n, uint32_t *cap, void *x)
{
	if (*n == *cap) {
		uint32_t c = *cap ? *cap * 2 : 4;
		void **nv = arena_alloc(a, c * sizeof *nv);
		if (*n)
			memcpy(nv, *v, *n * sizeof *nv);
		*v = nv;
		*cap = c;
	}
	(*v)[(*n)++] = x;
}

static struct json *value(struct jr *r, int depth)
{
	ws(r);
	if (r->pos >= r->len) {
		fail(r, "unexpected end of input");
		return NULL;
	}
	struct json *v = arena_alloc(r->a, sizeof *v);
	unsigned c = r->s[r->pos];
	if (c == '{' || c == '[') {
		if (depth >= JSON_MAX_DEPTH) {
			char what[80];
			snprintf(what, sizeof what, "nesting deeper than %d (JSON_MAX_DEPTH)", JSON_MAX_DEPTH);
			fail(r, what);
			return NULL;
		}
		int obj = c == '{';
		unsigned close = obj ? '}' : ']';
		uint32_t cap = 0, kcap = 0, kn = 0;
		v->kind = obj ? JSON_OBJECT : JSON_ARRAY;
		r->pos++;
		ws(r);
		if (r->pos < r->len && r->s[r->pos] == close) {
			r->pos++;
			return v;
		}
		for (;;) {
			ws(r);
			uint32_t kl = 0;
			if (obj) {
				if (r->pos >= r->len || r->s[r->pos] != '"') {
					fail(r, "expected a string key");
					return NULL;
				}
				const char *key = string(r, &kl);
				if (!key)
					return NULL;
				push(r->a, (void ***)&v->k, &kn, &kcap, (void *)key);
				ws(r);
				if (r->pos >= r->len || r->s[r->pos] != ':') {
					fail(r, "expected ':'");
					return NULL;
				}
				r->pos++;
			}
			struct json *e = value(r, depth + 1);
			if (!e)
				return NULL;
			e->key_len = kl;
			push(r->a, (void ***)&v->v, &v->n, &cap, e);
			ws(r);
			if (r->pos < r->len && r->s[r->pos] == ',') {
				r->pos++;
				continue;
			}
			if (r->pos < r->len && r->s[r->pos] == close) {
				r->pos++;
				return v;
			}
			fail(r, obj ? "expected ',' or '}'" : "expected ',' or ']'");
			return NULL;
		}
	}
	if (c == '"') {
		v->kind = JSON_STRING;
		v->s = string(r, &v->len);
		return v->s ? v : NULL;
	}
	if (c == '-' || (c >= '0' && c <= '9')) {
		number(r, v);
		return r->failed ? NULL : v;
	}
	if (lit(r, "null"))
		v->kind = JSON_NULL;
	else if (lit(r, "true"))
		v->kind = JSON_TRUE;
	else if (lit(r, "false"))
		v->kind = JSON_FALSE;
	else {
		fail(r, "unexpected character");
		return NULL;
	}
	return v;
}

struct json *json_parse(arena *a, const char *text, size_t len, char *err, size_t errn)
{
	struct jr r = {a, (const unsigned char *)text, len, 0, err, errn, 0, NULL, 0};
	if (errn)
		err[0] = '\0';
	if (len > JSON_MAX_BYTES) {
		snprintf(err, errn, "%zu bytes is over the limit of %u (JSON_MAX_BYTES)", len,
			 JSON_MAX_BYTES);
		return NULL;
	}
	struct json *v = value(&r, 0);
	if (!v)
		return NULL;
	ws(&r);
	if (r.pos != len) {
		fail(&r, "text after the value");
		return NULL;
	}
	return v;
}

const struct json *json_get(const struct json *o, const char *key)
{
	if (!o || o->kind != JSON_OBJECT)
		return NULL;
	for (uint32_t i = 0; i < o->n; i++)
		if (!strcmp(o->k[i], key))
			return o->v[i];
	return NULL;
}

const char *json_get_str(const struct json *o, const char *key)
{
	const struct json *v = json_get(o, key);
	return v && v->kind == JSON_STRING ? v->s : NULL;
}

int json_get_int(const struct json *o, const char *key, int64_t *out)
{
	const struct json *v = json_get(o, key);
	*out = 0;
	if (!v || v->kind != JSON_NUMBER || !v->is_int)
		return -1;
	*out = v->i;
	return 0;
}

/* ---- writer -------------------------------------------------------------- */

static void need(struct jw *w, size_t n)
{
	if (w->len + n + 1 <= w->cap)
		return;
	size_t cap = w->cap ? w->cap : 256;
	while (cap < w->len + n + 1)
		cap *= 2;
	char *b = realloc(w->buf, cap);
	if (!b) {
		fputs("gyr: out of memory\n", stderr);
		abort();
	}
	w->buf = b;
	w->cap = cap;
}

static void raw(struct jw *w, const char *s, size_t n)
{
	need(w, n);
	memcpy(w->buf + w->len, s, n);
	w->len += n;
	w->buf[w->len] = '\0';
}

/* The comma before a value or key, if the level already has a member. */
static void sep(struct jw *w)
{
	if (w->keyed) {
		w->keyed = 0;
		return;
	}
	if (w->depth > 0 && w->depth <= JW_MAX_DEPTH) {
		if (w->count[w->depth - 1])
			raw(w, ",", 1);
		w->count[w->depth - 1] = 1;
	}
}

void jw_reset(struct jw *w)
{
	w->len = 0;
	w->depth = 0;
	w->keyed = 0;
	if (w->buf)
		w->buf[0] = '\0';
}

void jw_free(struct jw *w)
{
	free(w->buf);
	memset(w, 0, sizeof *w);
}

static void open_(struct jw *w, const char *c)
{
	sep(w);
	raw(w, c, 1);
	if (w->depth < JW_MAX_DEPTH) {
		w->count[w->depth] = 0;
		w->close[w->depth] = c[0] == '{' ? '}' : ']';
	}
	w->depth++;
}

void jw_obj(struct jw *w)
{
	open_(w, "{");
}

void jw_arr(struct jw *w)
{
	open_(w, "[");
}

void jw_end(struct jw *w)
{
	w->depth--;
	char c = w->depth >= 0 && w->depth < JW_MAX_DEPTH ? w->close[w->depth] : '}';
	raw(w, &c, 1);
}

void jw_key(struct jw *w, const char *k)
{
	jw_str(w, k);
	raw(w, ":", 1);
	w->keyed = 1;
}

void jw_strn(struct jw *w, const char *s, size_t n)
{
	static const char hex[] = "0123456789abcdef";
	sep(w);
	raw(w, "\"", 1);
	const unsigned char *u = (const unsigned char *)s;
	for (size_t i = 0; i < n;) {
		unsigned c = u[i];
		char e[8];
		if (c == '"' || c == '\\') {
			e[0] = '\\';
			e[1] = (char)c;
			raw(w, e, 2);
		} else if (c < 0x20) {
			const char *short_ = c == '\n' ? "\\n" : c == '\r' ? "\\r" : c == '\t' ? "\\t"
				: c == '\b' ? "\\b" : c == '\f' ? "\\f" : NULL;
			if (short_) {
				raw(w, short_, 2);
			} else {
				memcpy(e, "\\u00", 4);
				e[4] = hex[c >> 4];
				e[5] = hex[c & 15];
				raw(w, e, 6);
			}
		} else if (c < 0x80) {
			raw(w, (const char *)u + i, 1);
		} else {
			size_t k = utf8_seq(u + i, n - i);
			if (k == 0) {
				raw(w, "\xEF\xBF\xBD", 3);  /* U+FFFD */
				i++;
				continue;
			}
			raw(w, (const char *)u + i, k);
			i += k;
			continue;
		}
		i++;
	}
	raw(w, "\"", 1);
}

void jw_str(struct jw *w, const char *s)
{
	jw_strn(w, s, strlen(s));
}

void jw_int(struct jw *w, int64_t v)
{
	char b[32];
	int n = snprintf(b, sizeof b, "%" PRId64, v);
	sep(w);
	raw(w, b, (size_t)n);
}

void jw_json(struct jw *w, const char *json, size_t n)
{
	sep(w);
	raw(w, json, n);
}

void jw_bool(struct jw *w, int v)
{
	sep(w);
	raw(w, v ? "true" : "false", v ? 4 : 5);
}

void jw_null(struct jw *w)
{
	sep(w);
	raw(w, "null", 4);
}

void jw_value(struct jw *w, const struct json *v, int depth)
{
	if (!v || depth > JSON_MAX_DEPTH) {
		jw_null(w);
		return;
	}
	switch (v->kind) {
	case JSON_NULL: jw_null(w); return;
	case JSON_TRUE: jw_bool(w, 1); return;
	case JSON_FALSE: jw_bool(w, 0); return;
	case JSON_STRING: jw_strn(w, v->s, v->len); return;
	case JSON_NUMBER:
		if (v->is_int) {
			jw_int(w, v->i);
		} else if (v->d - v->d != 0) {  /* inf or NaN: not JSON */
			jw_null(w);
		} else {
			char b[40];
			int n = snprintf(b, sizeof b, "%.17g", v->d);
			sep(w);
			raw(w, b, (size_t)n);
		}
		return;
	case JSON_ARRAY:
		jw_arr(w);
		for (uint32_t i = 0; i < v->n; i++)
			jw_value(w, v->v[i], depth + 1);
		jw_end(w);
		return;
	default:
		jw_obj(w);
		for (uint32_t i = 0; i < v->n; i++) {
			jw_key(w, v->k[i]);
			jw_value(w, v->v[i], depth + 1);
		}
		jw_end(w);
		return;
	}
}
