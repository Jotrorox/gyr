#ifndef GYR_TYPES_H
#define GYR_TYPES_H

#include "resolve.h"

#include <stdint.h>
#include <stdio.h>

/* The parameters a fn type names (fn(A, B) -> R): as many as a fn takes
 * (MAX_ARGS, check.c; IR_MAX_ARGS); the elements of a tuple type. */
#define FN_TYPE_MAX 64
#define TUPLE_TYPE_MAX 16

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
 * every store; `await` only in async bodies, `.block()` only outside;
 * `spawn f(..)` is a Result<Handle<T>, Busy<f>> (below) and `await spawn
 * f(..)` a Handle<T>; `r.or_else { e => .. }` on a Result<T, E> runs the
 * block with the error and gives Option<T>; a block written without
 * parameters for a function that passes one value names it `it`. */

enum type_kind {
	TY_ERROR,    /* after an error, or not modelled yet: matches anything */
	TY_UNIT,
	TY_NEVER,
	TY_BOOL,
	TY_INT,      /* name: u8, i16, usize, u16be, varint, ... */
	TY_INTLIT,   /* an integer literal before context gives it a width */
	TY_FLOAT,    /* f32, f64 */
	TY_UNITQ,    /* Duration (8 bytes, ns), Frequency (4, Hz), Voltage (2, mV),
		      * Cycles (4) */
	TY_ARRAY,    /* a: element; sub: enum array_mode; len */
	TY_REF,      /* a: target; sub: REF_MUT; name: space or NULL; b: link width */
	TY_OPTION,   /* a */
	TY_RESULT,   /* a: ok, b: err */
	TY_TUPLE,    /* list; decl: the async fn of a Busy<f> (below) */
	TY_FN,       /* list: params, a: result; sub: FN_ASYNC */
	TY_STRUCT,   /* decl; list: generic arguments */
	TY_ENUM,     /* decl; list: generic arguments */
	TY_GENERIC,  /* decl: the generic parameter */
	TY_FUTURE,   /* a: what awaiting it yields */
	TY_HANDLE,   /* a: what the spawned task returns; 1 byte, a slot index */
	TY_RANGE,    /* a: bound type */
	TY_TYPE,     /* a type as a comptime value */
	TY_OPAQUE,   /* name: Atomic, Critical, Str; list: arguments */
	TY_BITS,     /* node: the bits(...) { } node; a: base */
	TY_VALUE,    /* len: a comptime integer as a generic argument (Buf<u8, 4>,
		      * q<8,8>); only types mention it */
	TY_PTR,      /* a: target; sub: REF_MUT. *T, *mut T: a raw pointer of C, written
		      * only in an extern "C" or #[c_callback] signature and in a
		      * c-layout struct (docs/cabi.md §2) */
	TY_SIMD,     /* simd<T, N> (flags SIMD_MASK: mask<T, N>): a: the lane type, len:
		      * N; node: a value generic's length expression (docs/simd.md §2) */
};

enum array_mode {
	ARR_FIXED,    /* [T; N]   */
	ARR_FROZEN,   /* [T]      */
	ARR_CAP,      /* [T; ..N] */
	ARR_GROW,     /* [T; >..] */
	ARR_SHRINK,   /* [T; >..<] */
};

enum { REF_MUT = 1 };
/* struct type.flags of a TY_REF: a link into a named pool (&<u8 in pool>
 * T), decl the pool's (docs/bytes.md §5); REF_GEN with it, a link into a
 * Pool(T, N, gen), whose b is the u16 of slot number and generation
 * (§5.2). */
enum { REF_POOL = 1, REF_GEN = 2 };
enum { FN_ASYNC = 1 };
/* struct type.flags of a TY_ENUM: ENUM_VAR, the variable mode E.. of the
 * enum (docs/enums.md): a value is its tag byte followed by exactly its
 * variant's payload, packed; it lives only in a sequential array and is
 * reached by reference. */
enum { ENUM_VAR = 1 };
/* struct type.flags of a TY_SIMD: a comparison's result, mask<T, N> (docs/simd.md §2.1). */
enum { SIMD_MASK = 1 };
/* struct type.flags of a TY_INT. INT_FIXED: q<I,F>, fixed point, signed,
 * bits = I + F, len = F (docs/bytes.md §4). */
enum { INT_SIGNED = 1, INT_ENDIAN = 2, INT_VAR = 4, INT_FIXED = 8 };

struct type {
	uint8_t kind;
	uint8_t sub;
	uint8_t flags;
	uint16_t bits;         /* TY_INT, TY_FLOAT: width (varint: 0) */
	uint32_t len;          /* TY_ARRAY: N for FIXED and CAP; TY_VALUE: the value;
				* a q<I,F>: F */
	const char *name;      /* interned */
	struct type *a, *b;
	struct type **list;
	uint32_t n;
	struct decl *decl;     /* TY_STRUCT, TY_ENUM, TY_GENERIC; TY_ARRAY: a
				* comptime parameter that sizes it */
	struct node *node;     /* TY_BITS; TY_ARRAY sized by a value generic: the
				* length expression (interned by its structure) */
	uint32_t *offs;        /* TY_TUPLE with a name: explicit field offsets, or NULL */
	uint32_t hash;
	/* Layout, filled by type_layout(). */
	uint8_t owns;          /* 0 unknown, 1 no, 2 owns growing fields */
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
	RA_W1S,  /* write one to set, zero does nothing; reads the state (an NVIC enable) */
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
	uint64_t reset;      /* its value at reset: #[reset(V)], else 0 */
};

const char *reg_access_name(int access);

/* Target facts for layouts: the bytes of an address, 2 on an AVR part (and
 * with no part), 4 on Arm, RISC-V and wasm32, 8 on native hosts. usize and isize
 * are that wide. The driver sets it from the device manifest before the
 * type checker runs (types_set_layout); it holds until it is set again. */
extern unsigned target_ptr_size;
#define TARGET_PTR_SIZE target_ptr_size
#define TARGET_USIZE_BITS (target_ptr_size * 8)
extern int target_is_host;
void types_set_layout(unsigned bytes, int host);

/* Type-checks the resolved program p. With dump set, prints every
 * struct's and enum's layout to out. Returns the number of errors. */
int types_check(struct program *p, int dump, FILE *out);

/* For a clean checked program and an edit confined to a function body.
 * The replacement must be parsed using p->names. Returns 1 if it resolved
 * and checked against the existing program. On failure discard the
 * program. Interned types can hold AST references, so also discard it
 * if types_count() changed while using a temporary syntax arena. */
int types_recheck_fn(struct program *p, struct node *old, struct node *fn);
uint32_t types_count(void);

/* Writes t as Gyr spells it into buf (always NUL-terminated). */
const char *type_str(const struct type *t, char *buf, size_t n);

/* Interning, for passes and tests. A key is built in a struct type on the
 * stack and passed in; its list is copied.
 *
 * A TY_TUPLE with a name is a state struct made by async lowering
 * (docs/async.md §2): type_str prints it as its name, and its fields are
 * byte-aligned: at the offsets in offs when it has them (fields may then
 * share bytes; the size is the end of the last byte any field uses),
 * else packed one after another. The front end never makes one. */
struct type *type_intern(const struct type *key);
void types_reset(void);

/* The initializer of a field reached through a literal, or NULL. Only
 * owned fields retain this association for a mutable local. */
struct node *literal_field_init(struct node *x, int owned);

/* Computes size, align and varsize of t; 0 or -1 for a type with no
 * size (a recursive struct by value). */
int type_layout(struct type *t);
/* The bytes of [T; ..n]'s length: 1 up to 255, 2 up to 65535, else 4. */
uint32_t cap_len_size(uint32_t n);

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

/* The variable mode (docs/enums.md). t_varmode(e) is E.. of the fixed
 * enum type e; is_varenum(t) says whether t is one; is_seq(t) whether t
 * is an array of one (a sequential array, counted in bytes);
 * type_variant_size(e, k) is the bytes of variant k of E.. (the tag and
 * the packed payload), and type_variant_count(e) the variants;
 * t_fixed_of(E..) is E. type_variant() of an E.. gives a tag of 1 byte,
 * the payload at 1 and its fields packed. */
struct type *t_varmode(struct type *e);
struct type *t_fixed_of(struct type *e);
/* simd<T, N> and mask<T, N> (docs/simd.md §2.1): n the lanes, or 0 and gen
 * the value generic N; simd_shape_why says why T and n make none (NULL:
 * they do); simd_bits_type is simd<uK, N> of a mask's lane width. */
struct type *t_simd(struct type *lane, uint32_t n, int mask, struct type *gen);
const char *simd_shape_why(const struct type *t, uint32_t n, char *buf, size_t len);
struct type *simd_bits_type(const struct type *m);
struct type *t_int_signed64(void);
struct type *t_int_signed32(void);
int is_varenum(const struct type *t);
int is_seq(const struct type *t);
uint32_t type_variant_size(struct type *e, uint32_t k);
uint32_t type_variant_count(const struct type *e);

/* Busy<f>: what `spawn f(args)` hands back when no task slot is free,
 * the error of its Result<Handle<T>, Busy<f>> (docs/async.md §6). It is a
 * TY_TUPLE with decl set to the async fn f and no name: list holds f's
 * parameter types (instantiated), in order, so it has a tuple's layout,
 * and its fields are named after f's parameters. type_str prints it as
 * Busy<f>; it is affine when a parameter is. t_busy (types_impl.h)
 * makes one. */
int type_is_busy(const struct type *t);
const char *busy_field_name(const struct type *t, uint32_t k);
/* The index of the field of tuple t named name (a Busy: a parameter
 * name; any other tuple: 0, 1, ...), or -1. */
int tuple_field(const struct type *t, const char *name);

/* Is call `r.or_else { e => ... }` on a Result (check.c), the method the
 * passes model as a branch rather than a call? */
int is_or_else(const struct node *call);
/* Is fn exported: pub extern "C" fn with a body (docs/export.md §1)? */
int fn_is_c_export(const struct node *fn);

/* r = v for a reference r of type t and a v of type v: 1 when it stores
 * through r (v is the T of a &mut T, or the &U of a &mut &U), 0 when it
 * rebinds r. */
int assigns_through(const struct type *t, const struct type *v);

/* Does t hold an affine value at any depth? */
int type_is_affine(const struct type *t);

/* affine.c: checks one function body after types are known; async_main
 * when fn is the program's async fn main (its once-run spawns, §6 of
 * docs/async.md). */
void affine_check_fn(struct node *fn, int async_main);
void affine_check_instance(struct node *fn, struct type **args, uint32_t n);

/* affine.c, for calls_check() (docs/calls.md §5): the same check, where
 * each of the n calls may also return early through a `return … from`
 * chain; an affine value owned there is reported with how[i]. */
void affine_check_unwind(struct node *fn, int async_main, struct node *const *calls,
			 const char *const *how, uint32_t n);

/* affine.c, for async lowering (docs/async.md §7): runs the same dataflow
 * over a function that checked cleanly, printing nothing, and calls
 * at(ctx, x, d, n) at every suspension point with the n affine locals and
 * parameters OWNED there: at each `await` (x its N_UNARY node, after the
 * operand, whose arguments the future consumed) and each `select` (x the
 * N_SELECT, after every arm's future). Values whose type mentions a
 * generic parameter are followed too (an instance may make them affine);
 * the caller keeps those whose instance type is affine. */
void affine_suspensions(struct node *fn,
			void (*at)(void *ctx, struct node *x, struct decl **d, int n), void *ctx);

/* The unsigned integer of `bits` bits (8, 16, 32 or 64), or NULL: the
 * representation of a unit quantity of that size (a / b of two of them,
 * docs/exec.md §2). */
struct type *t_uint_bits(uint32_t bits);
/* The methods of an integer value (docs/concept.md, "Type system"):
 * checked by check.c, lowered by ir_lower.c, run by comptime.c. IM_NONE
 * for any other name. x.min() with no argument is the unit minutes, so
 * min is a method only when it is given its argument. */
enum int_method {
	IM_NONE, IM_ABS, IM_SIGNUM, IM_MIN, IM_MAX, IM_CLAMP, IM_POW, IM_GCD, IM_LCM,
	IM_REM_EUCLID, IM_DIV_EUCLID, IM_ABS_DIFF, IM_COUNT_ONES, IM_LEADING_ZEROS,
	IM_TRAILING_ZEROS,
};
int int_method_of(const char *name);
/* How many arguments integer method k takes. */
unsigned int_method_args(int k);
/* Integer method k on known operands of an integer of w bits (8 to 64;
 * 0 untyped, a signed 64-bit value), sign set when it is signed. Values
 * are the bits, sign-extended for a signed type; b is pow's exponent.
 * 1 and the result's bits in *out when it is defined and fits, else 0:
 * the run-time code would trap (overflow, division by zero). */
int int_method_eval(int k, int w, int sign, uint64_t a, uint64_t b, uint64_t c, uint64_t *out);
/* The methods of an f32 or f64 value (docs/concept.md, "Type system"):
 * checked by check.c, lowered by ir_lower.c (sqrt is the intrinsic fsqrt,
 * one instruction on each FPU; the others compares, casts and arithmetic).
 * FM_NONE for any other name. */
enum float_method {
	FM_NONE, FM_SQRT, FM_ABS, FM_FLOOR, FM_CEIL, FM_ROUND, FM_TRUNC, FM_MIN, FM_MAX,
};
int float_method_of(const char *name);
/* How many arguments float method k takes. */
unsigned float_method_args(int k);
/* A shader's types' states (docs/shader.md §4): its declaration, its handle. */
enum { SH_DECL, SH_LOADED };

#endif
