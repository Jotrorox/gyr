#ifndef MOTE_TYPES_H
#define MOTE_TYPES_H

#include "resolve.h"

#include <stdint.h>
#include <stdio.h>

/* The type checker.
 *
 * Types are interned: every struct type is made by type_intern(), so two
 * equal types are the same pointer and equality is ==. Children are
 * interned before their parent, which keeps the key of a type flat.
 *
 * types_check() runs three stages over the whole program and stops after
 * the first that reports an error:
 *
 *   1. declarations: field and payload types, struct layouts and field
 *      offsets per layout rule, enum tag and payload sizes, bit fields;
 *   2. signatures: parameter and result types, const and static types;
 *   3. bodies: every expression gets node->ty, every local decl->ty, and
 *      then each function's affine values go through a dataflow pass
 *      (affine.c) that checks each is consumed exactly once per path.
 *
 * The rules that are deliberate code rather than unification: integers
 * are exact width and `as` is the only conversion; +% -% *% keep the
 * operand type and +? -? *? wrap it in Option; units (Duration,
 * Frequency, Voltage, Cycles) are opaque and made only by unit methods;
 * a borrowed member of the array family coerces to &[T] and nothing else
 * coerces; [] and "..." take their type from context; `?` needs a
 * Result-returning function; a match over a fixed enum, Option, Result
 * or bool covers every case; references carry a memory space checked at
 * every store; `await` only in async bodies, `.block()` only outside. */

enum type_kind {
	TY_ERROR,    /* after an error, or not modelled yet: matches anything */
	TY_UNIT,
	TY_NEVER,
	TY_BOOL,
	TY_INT,      /* name: u8, i16, usize, u16be, varint, ... */
	TY_INTLIT,   /* an integer literal before context gives it a width */
	TY_FLOAT,    /* f32, f64 */
	TY_UNITQ,    /* Duration, Frequency, Voltage, Cycles */
	TY_ARRAY,    /* a: element; sub: enum array_mode; len */
	TY_REF,      /* a: target; sub: REF_MUT; name: space or NULL; b: link width */
	TY_OPTION,   /* a */
	TY_RESULT,   /* a: ok, b: err */
	TY_TUPLE,    /* list */
	TY_FN,       /* list: params, a: result; sub: FN_ASYNC */
	TY_STRUCT,   /* decl; list: generic arguments */
	TY_ENUM,     /* decl; list: generic arguments */
	TY_GENERIC,  /* decl: the generic parameter */
	TY_FUTURE,   /* a: what awaiting it yields */
	TY_HANDLE,   /* a: what the spawned task returns */
	TY_RANGE,    /* a: bound type */
	TY_TYPE,     /* a type as a comptime value */
	TY_OPAQUE,   /* name: Atomic, Critical, Str; list: arguments */
	TY_BITS,     /* node: the bits(...) { } node; a: base */
};

enum array_mode {
	ARR_FIXED,    /* [T; N]   */
	ARR_FROZEN,   /* [T]      */
	ARR_CAP,      /* [T; ..N] */
	ARR_GROW,     /* [T; >..] */
	ARR_SHRINK,   /* [T; >..<] */
};

enum { REF_MUT = 1 };
enum { FN_ASYNC = 1 };
enum { INT_SIGNED = 1, INT_ENDIAN = 2, INT_VAR = 4 };  /* struct type.flags */

struct type {
	uint8_t kind;
	uint8_t sub;
	uint8_t flags;
	uint16_t bits;         /* TY_INT, TY_FLOAT: width (varint: 0) */
	uint32_t len;          /* TY_ARRAY: N for FIXED and CAP */
	const char *name;      /* interned */
	struct type *a, *b;
	struct type **list;
	uint32_t n;
	struct decl *decl;     /* TY_STRUCT, TY_ENUM, TY_GENERIC; TY_ARRAY: a
				* comptime parameter that sizes it */
	struct node *node;     /* TY_BITS */
	uint32_t hash;
	/* Layout, filled by type_layout(). */
	uint8_t laid;          /* 0 no, 1 in progress, 2 done */
	uint8_t varsize;       /* size known only per value */
	uint32_t size, align;
};

/* A bits(uN) { a: 1, b: 3, ... } type lists its fields from bit 0 up:
 * a is bit 0, b bits 1..3. A field named _ is reserved space. */

/* Registers. A reg declaration's type is bits(uN) { ... } or a plain uN;
 * its access clause gives each field (or the whole register) one kind.
 * The type checker turns the declaration into a reg_info on its decl and
 * checks every read and write against it; the manifest pass adds the
 * address (docs/manifest.md). */
enum reg_access {
	RA_RW,   /* read and write (the default) */
	RA_RO,   /* read-only: writes are ignored by the hardware */
	RA_WO,   /* write-only: reads as 0 (a strobe) */
	RA_W1C,  /* write one to clear: a flag; writing back what was read clears it */
	RA_W1T,  /* write one to toggle; writing back what was read toggles it */
};

struct reg_field {
	const char *name;    /* interned; "_" for reserved bits */
	uint8_t lsb, width;
	uint8_t access;      /* enum reg_access */
};

struct reg_info {
	struct type *ty;     /* the declared type */
	uint8_t size;        /* bytes */
	uint8_t access;      /* a register without fields: its access */
	uint32_t n;          /* fields, bit 0 first, reserved ones included */
	struct reg_field *f;
};

const char *reg_access_name(int access);

/* Target facts for layouts. Phase 1 targets AVR: 16-bit addresses. */
#define TARGET_PTR_SIZE 2
#define TARGET_USIZE_BITS 16

/* Type-checks the resolved program p. With dump set, prints every
 * struct's and enum's layout to out. Returns the number of errors. */
int types_check(struct program *p, int dump, FILE *out);

/* Writes t as Mote spells it into buf (always NUL-terminated). */
const char *type_str(const struct type *t, char *buf, size_t n);

/* Interning, for passes and tests. A key is built in a struct type on the
 * stack and passed in; its list is copied. */
struct type *type_intern(const struct type *key);
void types_reset(void);

/* Computes size, align and varsize of t; 0 or -1 for a type with no
 * size (a recursive struct by value). */
int type_layout(struct type *t);

/* Field types and byte offsets of a struct (declaration order) or tuple,
 * per its layout rule. Call after type_layout(t) == 0. Returns the number
 * of fields (at most max); an offset after a variable-size field is
 * UINT32_MAX. */
uint32_t type_fields(struct type *t, struct type **ft, uint32_t *offs, uint32_t max);

/* Variant k of enum e: its tag value and the tag's size, the offset of its
 * payload, and the payload's field types and offsets relative to it.
 * Call after type_layout(e) == 0. Returns the number of payload fields. */
uint32_t type_variant(struct type *e, uint32_t k, int64_t *tag, uint32_t *tag_size,
		      uint32_t *payload_off, struct type **ft, uint32_t *offs, uint32_t max);

/* Does t hold an affine value at any depth? */
int type_is_affine(const struct type *t);

/* affine.c: checks one function body after types are known. */
void affine_check_fn(struct node *fn);

#endif
