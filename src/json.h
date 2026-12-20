#ifndef GYR_JSON_H
#define GYR_JSON_H

#include "arena.h"

#include <stddef.h>
#include <stdint.h>

/* JSON for gyr lsp (docs/lsp.md §2): a reader into an arena and a writer
 * into a growing buffer, RFC 8259 and nothing more.
 *
 * The reader takes one complete text. It is bounded: nesting deeper than
 * JSON_MAX_DEPTH is an error (and the recursion goes no deeper), and so is
 * a text longer than JSON_MAX_BYTES. Strings are UTF-8: raw bytes must be
 * well-formed UTF-8 (no overlong form, no surrogate, nothing above
 * U+10FFFF), \uXXXX escapes are decoded to UTF-8, a surrogate pair to one
 * code point, and a lone surrogate is an error. Duplicate keys are kept;
 * json_get() finds the first. */

#define JSON_MAX_DEPTH 64
#define JSON_MAX_BYTES (16u << 20)

enum json_kind { JSON_NULL, JSON_FALSE, JSON_TRUE, JSON_NUMBER, JSON_STRING, JSON_ARRAY,
		 JSON_OBJECT };

struct json {
	uint8_t kind;
	uint8_t is_int;        /* a number written without fraction or exponent that fits int64 */
	uint8_t number_overflow; /* exceeded the conversion buffer or integer range */
	uint32_t key_len;       /* decoded key bytes for a member, including embedded NULs */
	int64_t i;             /* the number, when is_int */
	double d;              /* the number */
	const char *s;         /* a string, NUL-terminated (it may hold NULs: len counts) */
	uint32_t len;
	struct json **v;       /* array elements, object values */
	const char **k;        /* object keys (NUL-terminated, interned in nothing) */
	uint32_t n;
};

/* Parses text[0..len) into a; NULL on error with the reason (and the byte
 * offset) in err. */
struct json *json_parse(arena *a, const char *text, size_t len, char *err, size_t errn);

/* The value of key in object o; NULL when o is no object or lacks it. */
const struct json *json_get(const struct json *o, const char *key);
/* json_get(), then: the string (NULL unless one); the integer (0 and
 * returns -1 unless one). */
const char *json_get_str(const struct json *o, const char *key);
int json_get_int(const struct json *o, const char *key, int64_t *v);

/* The writer. Values are written in order; jw_key() comes before each
 * member of an object. The writer puts the commas in. Invalid UTF-8 in a
 * string is written as U+FFFD, so the output is always valid JSON. */
#define JW_MAX_DEPTH 32

struct jw {
	char *buf;             /* malloc'd; NUL-terminated after every call */
	size_t len, cap;
	int depth;
	uint8_t count[JW_MAX_DEPTH];  /* 1 once a level has a member */
	char close[JW_MAX_DEPTH];     /* the bracket that closes each level */
	int keyed;             /* a key was just written: no comma before the value */
};

void jw_reset(struct jw *w);   /* empties the buffer, keeps its memory */
void jw_free(struct jw *w);
void jw_obj(struct jw *w);
void jw_arr(struct jw *w);
void jw_end(struct jw *w);
void jw_key(struct jw *w, const char *k);
void jw_str(struct jw *w, const char *s);
void jw_strn(struct jw *w, const char *s, size_t n);
void jw_int(struct jw *w, int64_t v);
void jw_bool(struct jw *w, int v);
void jw_null(struct jw *w);
/* A complete JSON text this writer made earlier, written as one value. */
void jw_json(struct jw *w, const char *json, size_t n);
/* A value read by json_parse(), written back (an id, echoed). */
void jw_value(struct jw *w, const struct json *v, int depth);

#endif
