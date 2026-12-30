/* Type checker, part 1: interned types, type expressions, layouts, the
 * declaration and signature stages, and the driver (types_check). Bodies
 * are in check.c, the affine dataflow pass in affine.c. */

#include "types_impl.h"
#include "cparse.h"
#include "reflect.h"
#include "lex.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* ---- interning ----------------------------------------------------------- */

static struct {
	struct type **slots;
	uint32_t cap, count;
	arena a;
	int has_owned;  /* declaration fact needed when rechecking one body */
} tab;

struct type *t_error, *t_unit, *t_never, *t_bool, *t_intlit, *t_usize, *t_u8, *t_type;

static uint32_t mix(uint32_t h, uintptr_t v)
{
	h ^= (uint32_t)v + 0x9e3779b9u + (h << 6) + (h >> 2);
	h ^= (uint32_t)(v >> 16 >> 16);
	return h * 0x01000193u;
}

/* A value generic's length expression ([u8; ..N + 3]) is part of an array
 * type by its structure, so two spellings of one expression are one type.
 * The recursion follows the expression, which the parser bounds. */
static const struct node *len_strip(const struct node *x)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	return x;
}

static uint32_t len_hash(const struct node *x)
{
	x = len_strip(x);
	if (!x)
		return 0;
	uint32_t h = mix(2166136261u, x->kind);
	uint64_t v;
	switch (x->kind) {
	case N_INT:
		return mix(h, int_literal(x, &v) == 0 ? (uint32_t)v : 0);
	case N_IDENT: case N_MEMBER:
		return mix(h, (uint32_t)(uintptr_t)x->decl);
	case N_BINARY:
		return mix(mix(mix(h, x->op), len_hash(x->a)), len_hash(x->b));
	case N_UNARY:
		return mix(mix(h, x->op), len_hash(x->a));
	default:
		return mix(h, (uint32_t)(uintptr_t)x);
	}
}

static int len_eq(const struct node *a, const struct node *b)
{
	a = len_strip(a);
	b = len_strip(b);
	if (a == b)
		return 1;
	if (!a || !b || a->kind != b->kind)
		return 0;
	uint64_t u, v;
	switch (a->kind) {
	case N_INT:
		return int_literal(a, &u) == 0 && int_literal(b, &v) == 0 && u == v;
	case N_IDENT: case N_MEMBER:
		return a->decl && a->decl == b->decl;
	case N_BINARY:
		return a->op == b->op && len_eq(a->a, b->a) && len_eq(a->b, b->b);
	case N_UNARY:
		return a->op == b->op && len_eq(a->a, b->a);
	default:
		return 0;
	}
}

static uint32_t key_hash(const struct type *k)
{
	uint32_t h = 2166136261u;
	h = mix(h, k->kind);
	h = mix(h, k->sub);
	h = mix(h, k->flags);
	h = mix(h, k->bits);
	h = mix(h, k->len);
	h = mix(h, (uintptr_t)k->name);
	h = mix(h, (uintptr_t)k->a);
	h = mix(h, (uintptr_t)k->b);
	h = mix(h, (uintptr_t)k->decl);
	h = mix(h, k->kind == TY_ARRAY ? len_hash(k->node) : (uintptr_t)k->node);
	for (uint32_t i = 0; i < k->n; i++)
		h = mix(h, (uintptr_t)k->list[i]);
	for (uint32_t i = 0; k->offs && i < k->n; i++)
		h = mix(h, k->offs[i] + 1);
	return h;
}

static int key_eq(const struct type *x, const struct type *k)
{
	if (x->kind != k->kind || x->sub != k->sub || x->flags != k->flags ||
	    x->bits != k->bits || x->len != k->len || x->name != k->name || x->a != k->a ||
	    x->b != k->b || x->decl != k->decl || x->n != k->n)
		return 0;
	if (x->kind == TY_ARRAY ? !len_eq(x->node, k->node) : x->node != k->node)
		return 0;
	for (uint32_t i = 0; i < k->n; i++)
		if (x->list[i] != k->list[i])
			return 0;
	if (!x->offs != !k->offs)
		return 0;
	for (uint32_t i = 0; k->offs && i < k->n; i++)
		if (x->offs[i] != k->offs[i])
			return 0;
	return 1;
}

struct type *type_intern(const struct type *key)
{
	if (tab.count * 2 >= tab.cap) {
		uint32_t ncap = tab.cap ? tab.cap * 2 : 1024;
		/* In the types' arena: the old table stays behind, at most
		 * as much again as the live one. */
		struct type **ns = arena_alloc(&tab.a, ncap * sizeof *ns);
		for (uint32_t i = 0; i < tab.cap; i++) {
			struct type *t = tab.slots[i];
			if (!t)
				continue;
			uint32_t j = t->hash & (ncap - 1);
			while (ns[j])
				j = (j + 1) & (ncap - 1);
			ns[j] = t;
		}
		tab.slots = ns;
		tab.cap = ncap;
	}
	uint32_t h = key_hash(key);
	uint32_t i = h & (tab.cap - 1);
	for (; tab.slots[i]; i = (i + 1) & (tab.cap - 1))
		if (tab.slots[i]->hash == h && key_eq(tab.slots[i], key))
			return tab.slots[i];
	struct type *t = arena_alloc(&tab.a, sizeof *t);
	*t = *key;
	t->hash = h;
	t->laid = 0;
	t->owns = 0;
	if (key->n) {
		t->list = arena_alloc(&tab.a, key->n * sizeof *t->list);
		memcpy(t->list, key->list, key->n * sizeof *t->list);
	}
	if (key->n && key->offs) {
		t->offs = arena_alloc(&tab.a, key->n * sizeof *t->offs);
		memcpy(t->offs, key->offs, key->n * sizeof *t->offs);
	}
	tab.slots[i] = t;
	tab.count++;
	return t;
}

/* The E.. types the program names, in the order of first use, for their
 * checks (varmode_check, after each stage) and --layout. */
#define TYPES_MAX_VARENUMS 64
static struct varenum {
	struct type *t;
	span sp;
	int checked;
} varenums[TYPES_MAX_VARENUMS];
static uint32_t nvarenums;

void types_reset(void)
{
	arena_free(&tab.a);
	memset(&tab, 0, sizeof tab);
	t_error = NULL;
	nvarenums = 0;
}

uint32_t types_count(void)
{
	return tab.count;
}

static struct type *t_simple(int kind)
{
	struct type k = {.kind = (uint8_t)kind};
	return type_intern(&k);
}

/* Integer types: name, width, flags. usize and isize are the target's
 * address width. */
static const struct {
	const char *name;
	uint16_t bits;
	uint8_t flags;
} int_types[] = {
	{"u8", 8, 0}, {"u16", 16, 0}, {"u32", 32, 0}, {"u64", 64, 0},
	{"i8", 8, INT_SIGNED}, {"i16", 16, INT_SIGNED}, {"i32", 32, INT_SIGNED},
	{"i64", 64, INT_SIGNED},
	{"usize", 0, 0}, {"isize", 0, INT_SIGNED},   /* 0: the address width */
	{"u16le", 16, INT_ENDIAN}, {"u16be", 16, INT_ENDIAN}, {"u32le", 32, INT_ENDIAN},
	{"u32be", 32, INT_ENDIAN}, {"u64le", 64, INT_ENDIAN}, {"u64be", 64, INT_ENDIAN},
	{"i16le", 16, INT_ENDIAN | INT_SIGNED}, {"i16be", 16, INT_ENDIAN | INT_SIGNED},
	{"i32le", 32, INT_ENDIAN | INT_SIGNED}, {"i32be", 32, INT_ENDIAN | INT_SIGNED},
	{"i64le", 64, INT_ENDIAN | INT_SIGNED}, {"i64be", 64, INT_ENDIAN | INT_SIGNED},
	{"varint", 32, INT_VAR},  /* its value; inline in a record it is LEB128 */
};

static intern_table *names;  /* the program's, for interning type names */

unsigned target_ptr_size = 2;

int target_is_host;

void types_set_layout(unsigned bytes, int host)
{
	target_is_host = host;
	target_ptr_size = bytes == 8 ? 8 : bytes == 4 ? 4 : 2;
}

static struct type *t_int_named(const char *name)
{
	for (size_t i = 0; i < sizeof int_types / sizeof *int_types; i++) {
		if (strcmp(int_types[i].name, name) == 0) {
			struct type k = {.kind = TY_INT, .bits = int_types[i].bits ? int_types[i].bits
							 : (uint16_t)TARGET_USIZE_BITS,
					 .flags = int_types[i].flags,
					 .name = intern_cstr(names, int_types[i].name)};
			return type_intern(&k);
		}
	}
	return NULL;
}

/* i64 */
struct type *t_int_signed64(void)
{
	return t_int_named("i64");
}

/* i32 */
struct type *t_int_signed32(void)
{
	return t_int_named("i32");
}

/* The unsigned integer of `bits` bits (8, 16, 32, 64), or NULL. */
struct type *t_uint_bits(uint32_t bits)
{
	return bits == 8 ? t_int_named("u8") : bits == 16 ? t_int_named("u16")
		: bits == 32 ? t_int_named("u32") : bits == 64 ? t_int_named("u64") : NULL;
}

static const char *const int_method_names[] = {
	[IM_ABS] = "abs", [IM_SIGNUM] = "signum", [IM_MIN] = "min", [IM_MAX] = "max",
	[IM_CLAMP] = "clamp", [IM_POW] = "pow", [IM_GCD] = "gcd", [IM_LCM] = "lcm",
	[IM_REM_EUCLID] = "rem_euclid", [IM_DIV_EUCLID] = "div_euclid",
	[IM_ABS_DIFF] = "abs_diff", [IM_COUNT_ONES] = "count_ones",
	[IM_LEADING_ZEROS] = "leading_zeros", [IM_TRAILING_ZEROS] = "trailing_zeros",
};

int int_method_of(const char *name)
{
	for (int k = IM_ABS; k <= IM_TRAILING_ZEROS; k++)
		if (!strcmp(int_method_names[k], name))
			return k;
	return IM_NONE;
}

unsigned int_method_args(int k)
{
	switch (k) {
	case IM_ABS: case IM_SIGNUM: case IM_COUNT_ONES: case IM_LEADING_ZEROS:
	case IM_TRAILING_ZEROS:
		return 0;
	case IM_CLAMP:
		return 2;
	default:
		return 1;
	}
}

static const char *const float_method_names[] = {
	[FM_SQRT] = "sqrt", [FM_ABS] = "abs", [FM_FLOOR] = "floor", [FM_CEIL] = "ceil",
	[FM_ROUND] = "round", [FM_TRUNC] = "trunc", [FM_MIN] = "min", [FM_MAX] = "max",
};

int float_method_of(const char *name)
{
	for (int k = FM_SQRT; k <= FM_MAX; k++)
		if (!strcmp(float_method_names[k], name))
			return k;
	return FM_NONE;
}

unsigned float_method_args(int k)
{
	return k == FM_MIN || k == FM_MAX;
}

/* x * y into *r unless it overflows an int64 (CERT INT32-C). */
static int smul_ok(int64_t x, int64_t y, int64_t *r)
{
	if (x > 0 ? (y > 0 ? x > INT64_MAX / y : y < INT64_MIN / x)
		  : (y > 0 ? x < INT64_MIN / y : x != 0 && y < INT64_MAX / x))
		return 0;
	*r = x * y;
	return 1;
}

static int umul_ok(uint64_t x, uint64_t y, uint64_t *r)
{
	if (x && y > UINT64_MAX / x)
		return 0;
	*r = x * y;
	return 1;
}

static uint64_t gcd_u64(uint64_t x, uint64_t y)
{
	while (y) {
		uint64_t t = x % y;
		x = y;
		y = t;
	}
	return x;
}

int int_method_eval(int k, int w, int sign, uint64_t a, uint64_t b, uint64_t c, uint64_t *out)
{
	int bw = w ? w : 64;
	int64_t lo = bw == 64 ? INT64_MIN : -(INT64_C(1) << (bw - 1));
	int64_t hi = bw == 64 ? INT64_MAX : (INT64_C(1) << (bw - 1)) - 1;
	uint64_t umax = bw == 64 ? UINT64_MAX : (UINT64_C(1) << bw) - 1;
	int64_t sa = (int64_t)a, sb = (int64_t)b, sc = (int64_t)c, sr = 1;
	uint64_t ua = sign && sa < 0 ? 0 - a : a, ub = sign && sb < 0 ? 0 - b : b, r = 1;
	switch (k) {
	case IM_ABS:
		if (!sign) {
			*out = a;
			return 1;
		}
		if (sa == lo)
			return 0;
		*out = (uint64_t)(sa < 0 ? -sa : sa);
		return 1;
	case IM_SIGNUM:
		*out = sign ? (uint64_t)(int64_t)((sa > 0) - (sa < 0)) : a != 0;
		return 1;
	case IM_MIN:
		*out = (sign ? sb < sa : b < a) ? b : a;
		return 1;
	case IM_MAX:
		*out = (sign ? sb > sa : b > a) ? b : a;
		return 1;
	case IM_CLAMP:
		r = (sign ? sa < sb : a < b) ? b : a;
		*out = (sign ? (int64_t)r > sc : r > c) ? c : r;
		return 1;
	case IM_POW:   /* b is the exponent (u32); |partial| <= |result| */
		for (uint64_t e = b, base = a; e; e >>= 1) {
			int64_t sbase = (int64_t)base;
			if (e & 1 && !(sign ? smul_ok(sr, sbase, &sr) : umul_ok(r, base, &r)))
				return 0;
			if (e > 1 && !(sign ? smul_ok(sbase, sbase, &sbase) : umul_ok(base, base, &base)))
				return 0;
			if (sign)
				base = (uint64_t)sbase;
		}
		if (sign ? sr < lo || sr > hi : r > umax)
			return 0;
		*out = sign ? (uint64_t)sr : r;
		return 1;
	case IM_GCD: case IM_LCM: {
		uint64_t g = gcd_u64(ua, ub), v = 0;
		if (k == IM_LCM && ua && ub && !umul_ok(ua / g, ub, &v))
			return 0;
		v = k == IM_GCD ? g : v;
		if (v > (sign ? (uint64_t)hi : umax))
			return 0;
		*out = v;
		return 1;
	}
	case IM_REM_EUCLID: case IM_DIV_EUCLID:
		if (b == 0)
			return 0;
		if (!sign) {
			*out = k == IM_REM_EUCLID ? a % b : a / b;
			return 1;
		}
		if (sa == lo && sb == -1)
			return 0;
		{
			int64_t q = sa / sb, m = sa % sb;
			if (m < 0) {
				m = sb < 0 ? m - sb : m + sb;
				q = sb > 0 ? q - 1 : q + 1;
			}
			*out = (uint64_t)(k == IM_REM_EUCLID ? m : q);
		}
		return 1;
	case IM_ABS_DIFF:
		*out = (sign ? sa < sb : a < b) ? b - a : a - b;
		return 1;
	case IM_COUNT_ONES: case IM_LEADING_ZEROS: case IM_TRAILING_ZEROS: {
		uint64_t bits = a & umax;
		int n = 0;
		if (!w)
			return 0;
		if (k == IM_COUNT_ONES)
			for (; bits; bits &= bits - 1)
				n++;
		else if (k == IM_TRAILING_ZEROS)
			while (n < w && !(bits >> n & 1))
				n++;
		else
			while (n < w && !(bits >> (w - 1 - n) & 1))
				n++;
		*out = (uint64_t)n;
		return 1;
	}
	default:
		return 0;
	}
}

static void init_types(struct program *p)
{
	names = &p->names;
	t_error = t_simple(TY_ERROR);
	t_unit = t_simple(TY_UNIT);
	t_never = t_simple(TY_NEVER);
	t_bool = t_simple(TY_BOOL);
	t_intlit = t_simple(TY_INTLIT);
	t_type = t_simple(TY_TYPE);
	t_usize = t_int_named("usize");
	t_u8 = t_int_named("u8");
}

struct type *t_array(struct type *elem, int mode, uint32_t len, struct decl *lendecl)
{
	struct type k = {.kind = TY_ARRAY, .a = elem, .sub = (uint8_t)mode, .len = len,
			 .decl = lendecl};
	return type_intern(&k);
}

struct type *t_ref(struct type *target, int mut, const char *space, struct type *link)
{
	struct type k = {.kind = TY_REF, .a = target, .sub = (uint8_t)(mut ? REF_MUT : 0),
			 .name = space, .b = link};
	return type_intern(&k);
}

/* Pool(T, N) (docs/bytes.md §5.1): an opaque type over T and the value N;
 * Pool(T, N, gen) (§5.2) has a third argument, the flag. */
struct type *t_pool(struct type *elem, uint32_t n, int gen)
{
	struct type *args[3] = {elem, t_value(n), t_value(1)};
	return t_opaque("Pool", args, gen ? 3 : 2);
}

int is_pool(const struct type *t)
{
	return t && t->kind == TY_OPAQUE && (t->n == 2 || t->n == 3) && t->name &&
	       !strcmp(t->name, "Pool");
}

/* Pool(T, N, gen): one generation byte per slot (docs/bytes.md §5.2). */
int pool_gen(const struct type *t)
{
	return is_pool(t) && t->n == 3;
}

/* Is the pool static d declared Pool(T, N, gen)? Its links are two bytes
 * then. Read from its declared type, which a link may meet before the
 * static's own type is made (a struct naming the pool its slots are in). */
int pool_decl_gen(const struct decl *d)
{
	if (!d)
		return 0;
	if (d->ty && is_pool(d->ty))
		return pool_gen(d->ty);
	struct node *s = d->node, *ty = s ? s->b : NULL;
	while (ty && ty->kind == N_PAREN)
		ty = ty->a;
	return ty && ty->kind == N_CALL && ty->n == 3 && ty->a && ty->a->kind == N_IDENT &&
	       ty->a->decl && ty->a->decl->kind == DK_BUILTIN && !strcmp(ty->a->name, "Pool") &&
	       pool_flag_arg(ty->list[2]);
}

/* The bare flag gen, Pool's third argument. */
int pool_flag_arg(const struct node *x)
{
	return x && x->kind == N_IDENT && x->name && !strcmp(x->name, "gen");
}

/* The bytes of a capped array's length (`[T; ..N]`): 1 up to N = 255,
 * 2 up to 65535, else 4 (a growing array's view on a host, docs/host.md
 * §13.1, is [T; ..4294967295]). */
uint32_t cap_len_size(uint32_t n)
{
	return n > 0xffffu ? 4u : n > 0xffu ? 2u : 1u;
}

/* The bytes of a pool's length: 1 up to 255 slots, else 2. */
uint32_t pool_len_size(const struct type *t)
{
	return t->list[1]->len > 0xff ? 2 : 1;
}

struct type *t_generic_of(struct decl *d)
{
	struct type k = {.kind = TY_GENERIC, .decl = d};
	return type_intern(&k);
}

struct type *t_value(uint32_t v)
{
	struct type k = {.kind = TY_VALUE, .len = v};
	return type_intern(&k);
}

/* simd<T, N> and mask<T, N> (docs/simd.md §2.1): n the lanes, or 0 with
 * gen the value generic that is N. */
struct type *t_simd(struct type *lane, uint32_t n, int mask, struct type *gen)
{
	struct type k = {.kind = TY_SIMD, .a = lane, .len = n, .b = n ? NULL : gen,
			 .flags = (uint8_t)(mask ? SIMD_MASK : 0)};
	return type_intern(&k);
}

/* Why lane type t and N lanes make no simd<T, N>, or NULL (docs/simd.md
 * §2.1); n 0: N is a generic, checked per instance. */
const char *simd_shape_why(const struct type *t, uint32_t n, char *buf, size_t len)
{
	if (t->kind == TY_ERROR || t->kind == TY_GENERIC)
		return NULL;
	int lane = (t->kind == TY_INT && !(t->flags & (INT_ENDIAN | INT_VAR)) &&
		    (t->bits == 8 || t->bits == 16 || t->bits == 32 || t->bits == 64)) ||
		   (t->kind == TY_FLOAT && (t->bits == 32 || t->bits == 64));
	if (!lane) {
		snprintf(buf, len, "simd<T, N> takes a lane type that is an integer, a q<I,F>, "
			 "f32 or f64, not %s", tys(t));
		return buf;
	}
	uint32_t bytes = t->bits / 8;
	if (n && (n < 2 || n > 64 || (n & (n - 1)) || n * bytes > 64)) {
		snprintf(buf, len, "simd<T, N> takes N lanes, a power of two from 2 to 64, and at "
			 "most 64 bytes in all; simd<%s, %u> is %u", tys(t), n, n * bytes);
		return buf;
	}
	return NULL;
}

/* simd<uK, N> of a mask<T, N>'s width: what m.bits() gives. */
struct type *simd_bits_type(const struct type *m)
{
	return t_simd(t_uint_bits(m->a->bits), m->len, 0, m->b);
}

/* q<I,F>: I + F bits, signed; NULL unless I >= 1 and I + F is 8, 16, 32
 * or 64. */
struct type *t_fixed(uint32_t i, uint32_t f)
{
	uint32_t bits = i + f;
	if (i < 1 || f > 64 || (bits != 8 && bits != 16 && bits != 32 && bits != 64))
		return NULL;
	char name[32];
	snprintf(name, sizeof name, "q<%u,%u>", i, f);
	struct type k = {.kind = TY_INT, .bits = (uint16_t)bits, .len = f,
			 .flags = INT_SIGNED | INT_FIXED, .name = intern_cstr(names, name)};
	return type_intern(&k);
}

struct type *t_option(struct type *a)
{
	struct type k = {.kind = TY_OPTION, .a = a};
	return type_intern(&k);
}

struct type *t_result(struct type *ok, struct type *err)
{
	struct type k = {.kind = TY_RESULT, .a = ok, .b = err};
	return type_intern(&k);
}

struct type *t_tuple(struct type **elems, uint32_t n)
{
	if (n == 0)
		return t_unit;
	struct type k = {.kind = TY_TUPLE, .list = elems, .n = n};
	return type_intern(&k);
}

struct type *t_busy(struct decl *fn, struct type **params, uint32_t n)
{
	struct type k = {.kind = TY_TUPLE, .list = params, .n = n, .decl = fn};
	return type_intern(&k);
}

int type_is_busy(const struct type *t)
{
	return t && t->kind == TY_TUPLE && t->decl;
}

const char *busy_field_name(const struct type *t, uint32_t k)
{
	const struct node *fn = t->decl->node;
	return fn && fn->kind == N_FN && k < fn->n ? fn->list[k]->name : NULL;
}

int tuple_field(const struct type *t, const char *name)
{
	if (!t || t->kind != TY_TUPLE || !name)
		return -1;
	if (t->decl) {
		for (uint32_t k = 0; k < t->n; k++)
			if (busy_field_name(t, k) == name)
				return (int)k;
		return -1;
	}
	char *end;
	unsigned long k = strtoul(name, &end, 10);
	return *end || end == name || k >= t->n ? -1 : (int)k;
}

int is_or_else(const struct node *x)
{
	const struct node *m = x && x->kind == N_CALL ? x->a : NULL;
	return m && m->kind == N_MEMBER && !m->decl && x->b && m->name && m->op == 1 &&
	       !strcmp(m->name, "or_else") && m->a->ty && m->a->ty->kind == TY_RESULT;
}

struct type *t_fn(struct type **params, uint32_t n, struct type *ret, int async)
{
	struct type k = {.kind = TY_FN, .list = params, .n = n, .a = ret,
			 .sub = (uint8_t)(async ? FN_ASYNC : 0)};
	return type_intern(&k);
}

struct type *t_named(int kind, struct decl *d, struct type **args, uint32_t n)
{
	struct type k = {.kind = (uint8_t)kind, .decl = d, .list = args, .n = n, .name = d->name};
	return type_intern(&k);
}

/* E.. of the enum type e (docs/enums.md §1): the same declaration and
 * arguments, flagged. */
struct type *t_varmode(struct type *e)
{
	struct type k = *e;
	k.flags |= ENUM_VAR;
	k.laid = 0;
	return type_intern(&k);
}

struct type *t_fixed_of(struct type *e)
{
	if (!is_varenum(e))
		return e;
	struct type k = *e;
	k.flags &= (uint8_t)~ENUM_VAR;
	k.laid = 0;
	return type_intern(&k);
}

int is_varenum(const struct type *t)
{
	return t && t->kind == TY_ENUM && (t->flags & ENUM_VAR);
}

int is_seq(const struct type *t)
{
	return t && t->kind == TY_ARRAY && is_varenum(t->a);
}

struct type *t_wrap(int kind, struct type *a)
{
	struct type k = {.kind = (uint8_t)kind, .a = a};
	return type_intern(&k);
}

struct type *t_ptr(struct type *target, int mut)
{
	struct type k = {.kind = TY_PTR, .a = target, .sub = (uint8_t)(mut ? REF_MUT : 0)};
	return type_intern(&k);
}

struct type *t_opaque(const char *name, struct type **args, uint32_t n)
{
	struct type k = {.kind = TY_OPAQUE, .name = intern_cstr(names, name), .list = args, .n = n};
	return type_intern(&k);
}

/* A program declaration's types (docs/program.md §4): the declaration
 * itself (PT_DECL), its handle Program<P, Loaded> or Program<P, Running>,
 * and a stream's Fifo<T> (PT_FIFO_IN: the CPU writes it, PT_FIFO_OUT: the
 * CPU reads it; elem is T, line the header line's index). */
struct type *t_program(struct decl *d, int state, struct type *elem, uint32_t line)
{
	static const char *const nm[] = {"program", "Program", "Program", "Fifo", "Fifo"};
	struct type k = {.kind = TY_OPAQUE, .name = intern_cstr(names, nm[state]), .decl = d,
			 .sub = (uint8_t)state, .a = elem, .len = line};
	return type_intern(&k);
}

/* A shader declaration's types (docs/shader.md §4): the declaration
 * itself (SH_DECL) and its handle Shader<S, Loaded> (SH_LOADED). */
/* The handle's representation once the engine's source is part of the
 * program (docs/shader.md §13): the struct S__Lanes of the shader's module,
 * else NULL. */
static struct decl *shader_rep(const struct decl *d)
{
	char buf[160];
	if (!d->mod || !d->name)
		return NULL;
	snprintf(buf, sizeof buf, "%s__Lanes", d->name);
	struct decl *r = symtab_get(&d->mod->items, intern_cstr(names, buf));
	return r && r->kind == DK_STRUCT && r->node ? r : NULL;
}

struct type *t_shader(struct decl *d, int state)
{
	struct decl *rep = state == SH_LOADED ? shader_rep(d) : NULL;
	if (rep)   /* the second pass: the handle is the engine's struct */
		return t_named(TY_STRUCT, rep, NULL, 0);
	struct type k = {.kind = TY_OPAQUE, .name = intern_cstr(names, state ? "Shader" : "shader"),
			 .decl = d, .sub = (uint8_t)state};
	return type_intern(&k);
}

struct decl *shader_of_rep(const struct type *t)
{
	const struct decl *r = t && t->kind == TY_STRUCT ? t->decl : NULL;
	size_t n = r && r->name ? strlen(r->name) : 0;
	if (n <= 7 || strcmp(r->name + n - 7, "__Lanes") || !r->mod)
		return NULL;
	char buf[160];
	snprintf(buf, sizeof buf, "%.*s", (int)(n - 7), r->name);
	struct decl *d = symtab_get(&r->mod->items, intern_cstr(names, buf));
	return d && d->kind == DK_SHADER ? d : NULL;
}

struct type *t_unitq(const char *name)
{
	struct type k = {.kind = TY_UNITQ, .name = intern_cstr(names, name)};
	return type_intern(&k);
}

/* ---- printing ------------------------------------------------------------ */

struct sbuf {
	char *p;
	size_t n, len;
};

static void put(struct sbuf *b, const char *s)
{
	while (*s) {
		if (b->len + 1 < b->n)
			b->p[b->len] = *s;
		b->len++;
		s++;
	}
	if (b->n)
		b->p[b->len < b->n ? b->len : b->n - 1] = 0;
}

static void put_type(struct sbuf *b, const struct type *t);

/* A length expression as written (len_hash's kinds). */
static void put_len(struct sbuf *b, const struct node *x)
{
	char num[32];
	uint64_t v;
	if (!x) {
		put(b, "?");
		return;
	}
	switch (x->kind) {
	case N_PAREN:
		put(b, "(");
		put_len(b, x->a);
		put(b, ")");
		return;
	case N_INT:
		snprintf(num, sizeof num, "%llu",
			 (unsigned long long)(int_literal(x, &v) == 0 ? v : 0));
		put(b, num);
		return;
	case N_IDENT:
		put(b, x->name ? x->name : "?");
		return;
	case N_MEMBER:
		put_len(b, x->a);
		put(b, ".");
		put(b, x->name ? x->name : "?");
		return;
	case N_BINARY:
		put_len(b, x->a);
		put(b, " ");
		put(b, tok_spelling(x->op));
		put(b, " ");
		put_len(b, x->b);
		return;
	case N_UNARY:
		put(b, tok_spelling(x->op));
		put_len(b, x->a);
		return;
	default:
		put(b, "?");
		return;
	}
}

static void put_list(struct sbuf *b, struct type **l, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		if (i)
			put(b, ", ");
		put_type(b, l[i]);
	}
}

static void put_type(struct sbuf *b, const struct type *t)
{
	char num[32];
	if (!t) {
		put(b, "?");
		return;
	}
	switch (t->kind) {
	case TY_ERROR: put(b, "{unknown}"); return;
	case TY_UNIT: put(b, "()"); return;
	case TY_NEVER: put(b, "never"); return;
	case TY_BOOL: put(b, "bool"); return;
	case TY_INTLIT: put(b, "integer literal"); return;
	case TY_VALUE:
		snprintf(num, sizeof num, "%u", t->len);
		put(b, num);
		return;
	case TY_TYPE: put(b, "type"); return;
	case TY_INT: case TY_FLOAT: case TY_UNITQ:
		put(b, t->name);
		return;
	case TY_ARRAY:
		put(b, "[");
		put_type(b, t->a);
		switch (t->sub) {
		case ARR_FIXED: put(b, "; "); break;
		case ARR_CAP: put(b, "; .."); break;
		case ARR_GROW: put(b, "; >.."); break;
		case ARR_SHRINK: put(b, "; >..<"); break;
		default: break;
		}
		if (t->sub == ARR_FIXED || t->sub == ARR_CAP) {
			if (t->node) {
				put_len(b, t->node);
			} else if (t->decl) {
				put(b, t->decl->name);
			} else {
				snprintf(num, sizeof num, "%u", t->len);
				put(b, num);
			}
		}
		put(b, "]");
		return;
	case TY_REF:
		if (t->b) {
			put(b, "&<");
			/* a generational link holds a u16, written as its slot's u8 */
			put_type(b, (t->flags & REF_GEN) ? t_u8 : t->b);
			if (t->flags & REF_POOL) {
				put(b, " in ");
				put(b, t->decl ? t->decl->name : "?");
			}
			put(b, "> ");
		} else {
			put(b, "&");
			if (t->sub & REF_MUT)
				put(b, "mut ");
			if (t->name) {
				put(b, t->name);
				put(b, " ");
			}
		}
		put_type(b, t->a);
		return;
	case TY_OPTION:
		put(b, "Option<");
		put_type(b, t->a);
		put(b, ">");
		return;
	case TY_RESULT:
		put(b, "Result<");
		put_type(b, t->a);
		put(b, ", ");
		put_type(b, t->b);
		put(b, ">");
		return;
	case TY_TUPLE:
		if (t->name) {  /* a state struct (types.h) */
			put(b, t->name);
			return;
		}
		if (t->decl) {  /* Busy<f> (types.h) */
			put(b, "Busy<");
			put(b, t->decl->name);
			put(b, ">");
			return;
		}
		put(b, "(");
		put_list(b, t->list, t->n);
		if (t->n == 1)
			put(b, ",");
		put(b, ")");
		return;
	case TY_FN:
		put(b, t->sub & FN_ASYNC ? "async fn(" : "fn(");
		put_list(b, t->list, t->n);
		put(b, ")");
		if (t->a && t->a->kind != TY_UNIT) {
			put(b, " -> ");
			put_type(b, t->a);
		}
		return;
	case TY_STRUCT: case TY_ENUM: case TY_OPAQUE:
		if (is_pool(t)) {  /* doc.pdf's spelling: Pool(Node, 64), Pool(Node, 64, gen) */
			put(b, "Pool(");
			put_list(b, t->list, 2);
			put(b, t->n == 3 ? ", gen)" : ")");
			return;
		}
		if (t->kind == TY_OPAQUE && t->decl && t->decl->kind == DK_SHADER) {
			put(b, t->sub == SH_DECL ? "shader " : "Shader<");
			put(b, t->decl->name);
			if (t->sub != SH_DECL)
				put(b, ", Loaded>");
			return;
		}
		if (t->kind == TY_OPAQUE && t->decl) {  /* program types */
			if (t->sub == PT_DECL) {
				put(b, "program ");
				put(b, t->decl->name);
			} else if (t->sub >= PT_FIFO_IN) {
				put(b, "Fifo<");
				put_type(b, t->a);
				put(b, ">");
			} else {
				put(b, "Program<");
				put(b, t->decl->name);
				put(b, t->sub == PT_LOADED ? ", Loaded>" : ", Running>");
			}
			return;
		}
		put(b, t->name);
		if (t->n) {
			put(b, "<");
			put_list(b, t->list, t->n);
			put(b, ">");
		}
		if (is_varenum(t))
			put(b, "..");
		return;
	case TY_GENERIC:
		put(b, t->decl->name);
		return;
	case TY_FUTURE:
		put(b, "Future<");
		put_type(b, t->a);
		put(b, ">");
		return;
	case TY_PTR:
		put(b, t->sub & REF_MUT ? "*mut " : "*");
		put_type(b, t->a);
		return;
	case TY_SIMD:
		put(b, t->flags & SIMD_MASK ? "mask<" : "simd<");
		put_type(b, t->a);
		put(b, ", ");
		if (t->len) {
			snprintf(num, sizeof num, "%u", t->len);
			put(b, num);
		} else {
			put_type(b, t->b);
		}
		put(b, ">");
		return;
	case TY_HANDLE:
		put(b, "Handle<");
		put_type(b, t->a);
		put(b, ">");
		return;
	case TY_RANGE:
		put(b, "Range<");
		put_type(b, t->a);
		put(b, ">");
		return;
	case TY_BITS:
		put(b, "bits(");
		put_type(b, t->a);
		put(b, ")");
		return;
	}
}

const char *type_str(const struct type *t, char *buf, size_t n)
{
	struct sbuf b = {buf, n, 0};
	if (n)
		buf[0] = 0;
	put_type(&b, t);
	return buf;
}

const char *tys(const struct type *t)
{
	static char bufs[8][160];
	static int k;
	k = (k + 1) & 7;
	return type_str(t, bufs[k], sizeof bufs[k]);
}

/* ---- helpers ------------------------------------------------------------- */

int ty_match(const struct type *w, const struct type *g)
{
	if (w == g || !w || !g || w->kind == TY_ERROR || g->kind == TY_ERROR)
		return 1;
	if (w->kind != g->kind || w->sub != g->sub || w->flags != g->flags ||
	    w->bits != g->bits || w->name != g->name || w->decl != g->decl ||
	    w->node != g->node || w->n != g->n || w->len != g->len)
		return 0;
	if (!ty_match(w->a, g->a) || !ty_match(w->b, g->b))
		return 0;
	for (uint32_t i = 0; i < w->n; i++)
		if (!ty_match(w->list[i], g->list[i]))
			return 0;
	return 1;
}

int assigns_through(const struct type *t, const struct type *v)
{
	if (!t || t->kind != TY_REF || t->b || !v || v->kind == TY_ERROR || v->kind == TY_NEVER)
		return 0;
	return v->kind != TY_REF || (t->a->kind == TY_REF && !ty_match(t->a, v->a));
}

struct type *strip_refs(struct type *t)
{
	while (t && t->kind == TY_REF)
		t = t->a;
	return t;
}

int is_int(const struct type *t)
{
	return t && (t->kind == TY_INT || t->kind == TY_INTLIT);
}

struct type *value_generic(const struct decl *d)
{
	if (!d || d->kind != DK_GENERIC || !d->node)
		return NULL;
	struct node *b = d->node->a;
	if (!b || b->kind != N_IDENT || !b->decl || b->decl->kind != DK_BUILTIN)
		return NULL;
	struct type *t = t_int_named(b->name);
	return t && !(t->flags & (INT_ENDIAN | INT_VAR)) ? t : NULL;
}

int has_int_bound(const struct type *t)
{
	if (!t || t->kind != TY_GENERIC || !t->decl->node)
		return 0;
	struct node *b = t->decl->node->a;
	return b && b->kind == N_IDENT && strcmp(b->name, "Int") == 0;
}

struct node *struct_node(const struct type *t)
{
	if (!t || (t->kind != TY_STRUCT && t->kind != TY_ENUM))
		return NULL;
	return t->decl->node;
}

struct node *find_field(struct node *s, const char *name)
{
	for (uint32_t i = 0; s && i < s->n; i++)
		if (s->list[i]->kind == N_FIELD && s->list[i]->name == name)
			return s->list[i];
	return NULL;
}

struct node *find_variant(struct node *e, const char *name)
{
	for (uint32_t i = 0; e && i < e->n; i++)
		if (e->list[i]->name == name)
			return e->list[i];
	return NULL;
}

int known_space(const char *s)
{
	return !strcmp(s, "flash") || !strcmp(s, "ram") || !strcmp(s, "eeprom") ||
	       !strcmp(s, "mapped");
}

/* ---- integer literals and constants -------------------------------------- */

int int_literal(const struct node *x, uint64_t *v)
{
	const struct source_file *f = diag_file(x->sp.file);
	const char *s = f->text + x->sp.start, *e = f->text + x->sp.end;
	int base = 10;
	uint64_t r = 0;
	if (e - s > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
		base = 16, s += 2;
	else if (e - s > 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B'))
		base = 2, s += 2;
	for (; s < e; s++) {
		int d;
		if (*s == '_')
			continue;
		if (*s >= '0' && *s <= '9')
			d = *s - '0';
		else if (*s >= 'a' && *s <= 'f')
			d = *s - 'a' + 10;
		else if (*s >= 'A' && *s <= 'F')
			d = *s - 'A' + 10;
		else
			return -1;
		if (d >= base || r > (UINT64_MAX - (uint64_t)d) / (uint64_t)base)
			return -1;
		r = r * (uint64_t)base + (uint64_t)d;
	}
	*v = r;
	return 0;
}

int int_fits(const struct type *t, int64_t v, int neg)
{
	if (t->kind != TY_INT || (t->flags & INT_VAR))
		return 1;
	unsigned bits = t->bits;
	if (t->flags & INT_FIXED) {  /* q<I,F>: the value's integer part */
		bits -= t->len;
		if (bits >= 64)
			return 1;
	}
	if (t->flags & INT_SIGNED) {
		if (bits >= 64)
			return 1;
		int64_t lo = -((int64_t)1 << (bits - 1)), hi = ((int64_t)1 << (bits - 1)) - 1;
		return v >= lo && v <= hi;
	}
	if (neg && v < 0)
		return 0;
	if (bits >= 64)
		return 1;
	return (uint64_t)v <= (((uint64_t)1 << bits) - 1);
}

/* Evaluates an integer constant expression. Returns 0 with *v set, 1 if
 * the value is a comptime parameter (*sym set), -1 if it is not a
 * constant. */
int const_int(struct tc *c, struct node *x, int64_t *v, struct decl **sym)
{
	int64_t a, b;
	uint64_t u;
	if (!x)
		return -1;
	switch (x->kind) {
	case N_INT:
		if (int_literal(x, &u) != 0 || u > INT64_MAX)
			return -1;
		*v = (int64_t)u;
		return 0;
	case N_PAREN:
		return const_int(c, x->a, v, sym);
	case N_UNARY:
		if (x->op == TOK_KW_COMPTIME)
			return const_int(c, x->a, v, sym);
		if (x->op != TOK_MINUS || const_int(c, x->a, &a, sym) != 0)
			return -1;
		*v = -a;
		return 0;
	case N_CAST:
		return const_int(c, x->a, v, sym);
	case N_IDENT: case N_MEMBER: {
		struct decl *d = x->decl;
		if (!d)
			return -1;
		if (d->kind == DK_PARAM || d->kind == DK_GENERIC) {
			if (sym)
				*sym = d;
			return 1;
		}
		if (d->kind != DK_CONST || !d->node || d->busy)
			return -1;
		d->busy = 1;
		int r = const_int(c, d->node->c, v, sym);
		d->busy = 0;
		return r;
	}
	case N_BINARY: {
		int ra = const_int(c, x->a, &a, sym), rb = const_int(c, x->b, &b, sym);
		if (ra != 0 || rb != 0)
			return ra == 1 || rb == 1 ? 1 : -1;
		switch (x->op) {
		case TOK_PLUS: case TOK_PLUS_WRAP: *v = a + b; return 0;
		case TOK_MINUS: case TOK_MINUS_WRAP: *v = a - b; return 0;
		case TOK_STAR: case TOK_STAR_WRAP: *v = a * b; return 0;
		case TOK_SLASH: if (!b) return -1; *v = a / b; return 0;
		case TOK_PERCENT: if (!b) return -1; *v = a % b; return 0;
		case TOK_SHL: *v = (int64_t)((uint64_t)a << (b & 63)); return 0;
		case TOK_SHR: *v = a >> (b & 63); return 0;
		case TOK_AMP: *v = a & b; return 0;
		case TOK_PIPE: *v = a | b; return 0;
		case TOK_CARET: *v = a ^ b; return 0;
		default: return -1;
		}
	}
	default:
		return -1;
	}
}

/* ---- type expressions ---------------------------------------------------- */

static struct type *named_builtin(struct tc *c, struct node *x, const char *name)
{
	struct type *t = t_int_named(name);
	if (t)
		return t;
	if (!strcmp(name, "bool"))
		return t_bool;
	if (!strcmp(name, "never"))
		return t_never;
	if (!strcmp(name, "type"))
		return t_type;
	if (!strcmp(name, "f32") || !strcmp(name, "f64")) {
		struct type k = {.kind = TY_FLOAT, .bits = name[1] == '3' ? 32 : 64,
				 .name = intern_cstr(names, name)};
		return type_intern(&k);
	}
	if (!strcmp(name, "Duration") || !strcmp(name, "Frequency") || !strcmp(name, "Voltage") ||
	    !strcmp(name, "Cycles"))
		return t_unitq(name);
	if (!strcmp(name, "Str"))
		return t_opaque("Str", NULL, 0);
	if (!strcmp(name, "Option") || !strcmp(name, "Result") || !strcmp(name, "Atomic") ||
	    !strcmp(name, "Critical") || !strcmp(name, "Handle")) {
		error_at(x->sp, "'%s' needs type arguments, as in %s<u8>", name, name);
		return t_error;
	}
	if (!strcmp(name, "Program")) {
		error_at(x->sp, "'Program' needs a program and its state, as in Program<P, Running>");
		return t_error;
	}
	if (!strcmp(name, "Shader")) {
		error_at(x->sp, "'Shader' needs a shader and its state, as in Shader<S, Loaded>");
		return t_error;
	}
	if (!strcmp(name, "simd") || !strcmp(name, "mask")) {
		error_at(x->sp, "'%s' needs a lane type and a number of lanes, as in %s<u8, 16>", name,
			 name);
		return t_error;
	}
	error_at(x->sp, "'%s' is not a type", name);
	return t_error;
}

static struct type *alias_body(struct tc *c, struct decl *d, struct node *use)
{
	if (d->ty)
		return d->ty;
	if (d->busy) {
		error_at(use->sp, "type alias '%s' refers to itself", d->name);
		return d->ty = t_error;
	}
	d->busy = 1;
	struct module *saved = c->mod;
	int saved_c_ok = c->c_ok;
	c->mod = d->mod;
	/* an alias may name a raw pointer or a C function type with raw
	 * pointers (bindgen's `type VkInstance = *mut VkInstance_T`, docs/
	 * cabi.md §2): the rule applies where the alias is used, type_name's */
	c->c_ok = 1;
	struct type *t = ty_expr(c, d->node->b);
	c->c_ok = saved_c_ok;
	c->mod = saved;
	d->busy = 0;
	return d->ty = t;
}

/* The type a use of the alias d names: its body, and for a generic alias
 * (type Slot<K> = map.Slot<K, bool>) the body with the use's n type
 * arguments for its parameters. d->ty keeps the body, generics and all. */
static struct type *alias_type(struct tc *c, struct decl *d, struct node *use, struct type **args,
			       uint32_t n)
{
	struct node *g = d->node->a;
	uint32_t want = g ? g->n : 0;
	if (want != n) {
		error_at(use->sp, "type alias '%s' takes %u type argument%s, found %u", d->name, want,
			 want == 1 ? "" : "s", n);
		return t_error;
	}
	struct type *t = alias_body(c, d, use);
	return want ? subst(t, g, args, n) : t;
}

/* Whether t is a raw pointer or a function type with one in its
 * signature: what only C's places may name. */
static int names_raw_ptr(const struct type *t)
{
	if (!t)
		return 0;
	if (t->kind == TY_PTR)
		return 1;
	if (t->kind == TY_FN) {
		for (uint32_t i = 0; i < t->n; i++)
			if (names_raw_ptr(t->list[i]))
				return 1;
		return names_raw_ptr(t->a);
	}
	return 0;
}

/* A name used as a type: IDENT, or MEMBER naming a module's item. */
static struct type *type_name(struct tc *c, struct node *x, struct type **args, uint32_t n)
{
	struct decl *d = x->decl;
	if (!d)
		return t_error;  /* the resolver reported it */
	switch (d->kind) {
	case DK_BUILTIN:
		if (n) {
			const char *s = d->name;
			if (!strcmp(s, "Option") && n == 1)
				return t_option(args[0]);
			if (!strcmp(s, "Result") && n == 2)
				return t_result(args[0], args[1]);
			if (!strcmp(s, "Handle") && n == 1)
				return t_wrap(TY_HANDLE, args[0]);
			if ((!strcmp(s, "Atomic") || !strcmp(s, "Critical")) && n == 1) {
				/* What the AVR moves with interrupts masked, a register's
				 * worth (docs/exec.md §12). */
				int k = args[0]->kind;
				if (k != TY_INT && k != TY_BOOL && k != TY_UNITQ && k != TY_BITS &&
				    k != TY_ERROR && k != TY_GENERIC) {
					error_at(x->sp, "%s<T> holds an integer, a bool, a unit quantity or a "
						 "bits value in Phase 1, not %s", s, tys(args[0]));
					return t_error;
				}
				return t_opaque(s, args, n);
			}
			if ((!strcmp(s, "simd") || !strcmp(s, "mask")) && n == 2) {  /* docs/simd.md §2 */
				char why[200];
				struct type *nv = args[1];
				if (args[0]->kind == TY_ERROR || nv->kind == TY_ERROR)
					return t_error;
				if (args[0]->kind == TY_VALUE ||
				    (nv->kind != TY_VALUE && nv->kind != TY_GENERIC)) {
					error_at(x->sp, "%s<T, N> takes a lane type and a number of lanes, as "
						 "in %s<u8, 16>", s, s);
					return t_error;
				}
				uint32_t lanes = nv->kind == TY_VALUE ? nv->len : 0;
				if (simd_shape_why(args[0], lanes, why, sizeof why)) {
					error_at(x->sp, "%s", why);
					return t_error;
				}
				return t_simd(args[0], lanes, s[0] == 'm', nv->kind == TY_GENERIC ? nv : NULL);
			}
			if (!strcmp(s, "q") && n == 2) {  /* fixed point (docs/bytes.md §4) */
				struct type *q = args[0]->kind == TY_VALUE && args[1]->kind == TY_VALUE
					? t_fixed(args[0]->len, args[1]->len) : NULL;
				if (q)
					return q;
				if (args[0]->kind != TY_ERROR && args[1]->kind != TY_ERROR)
					error_at(x->sp, "q<I,F> takes two constants with I >= 1 and I + F "
						 "of 8, 16, 32 or 64 bits");
				return t_error;
			}
			error_at(x->sp, "'%s' does not take %u type argument%s", s, n, n == 1 ? "" : "s");
			return t_error;
		}
		return named_builtin(c, x, d->name);
	case DK_STRUCT: case DK_ENUM: {
		struct node *g = d->node->a;
		uint32_t want = g ? g->n : 0;
		if (want != n) {
			error_at(x->sp, "'%s' takes %u type argument%s, found %u", d->name, want,
				 want == 1 ? "" : "s", n);
			return t_error;
		}
		return t_named(d->kind == DK_STRUCT ? TY_STRUCT : TY_ENUM, d, args, n);
	}
	case DK_TYPE: {
		if (!d->node)   /* what a type parameter stands for (reflect.c) */
			return d->ty;
		struct type *t = alias_type(c, d, x, args, n);
		if (!c->c_ok && names_raw_ptr(t)) {
			error_at(x->sp, "a raw pointer (%s, the type alias '%s') is C's: it is written in an "
				 "extern \"C\" or #[c_callback] signature and in a c-layout struct, nowhere else",
				 tys(t), d->name);
			return t_error;
		}
		return t;
	}
	case DK_GENERIC: {
		struct type k = {.kind = TY_GENERIC, .decl = d};
		return type_intern(&k);
	}
	case DK_PARAM:   /* a comptime `T: type` parameter: known per call */
		for (uint32_t i = c->ntf; i-- > 0;)
			if (c->tf_param[i] == d)
				return c->tf_arg[i];
		return t_error;
	case DK_ERROR:
		return t_error;
	default:
		error_at(x->sp, "'%s' is not a type", d->name);
		return t_error;
	}
}

/* E.. where the variable mode may appear: as the element of an array or
 * the target of a reference (docs/enums.md §1). */
static struct type *varmode_type(struct tc *c, struct node *x)
{
	struct type *e = ty_expr(c, x->a);
	if (e->kind == TY_ERROR)
		return e;
	if (e->kind != TY_ENUM || is_varenum(e)) {
		error_at(x->sp, "'..' makes the variable mode of an enum, and %s is not one", tys(e));
		return t_error;
	}
	struct type *v = t_varmode(e);
	for (uint32_t i = 0; i < nvarenums; i++)
		if (varenums[i].t == v)
			return v;
	if (nvarenums == TYPES_MAX_VARENUMS) {
		error_at(x->sp, "more than %d variable-mode enum types in one program "
			 "(TYPES_MAX_VARENUMS)", TYPES_MAX_VARENUMS);
		return t_error;
	}
	varenums[nvarenums].t = v;
	varenums[nvarenums].sp = x->sp;
	varenums[nvarenums++].checked = 0;
	return v;
}

/* A type node, where E.. may stand: an array's element, a reference's
 * target. */
static struct type *ty_elem(struct tc *c, struct node *x)
{
	return x && x->kind == N_TY_VARMODE ? varmode_type(c, x) : ty_expr(c, x);
}

static struct type *array_type(struct tc *c, struct node *x)
{
	struct type *elem = ty_elem(c, x->a);
	int mode;
	if (is_varenum(elem) && x->op != 0 && x->op != TOK_GROW && x->op != TOK_GROW_SHRINK &&
	    x->op != TOK_DOTDOT) {
		error_at(x->sp, "an array of %s is sequential: its capacity is in bytes, as in "
			 "[%s; ..N] or [%s; >..]", tys(elem), tys(elem), tys(elem));
		return t_error;
	}
	switch (x->op) {
	case 0: return t_array(elem, ARR_FROZEN, 0, NULL);
	case TOK_GROW: return t_array(elem, ARR_GROW, 0, NULL);
	case TOK_GROW_SHRINK: return t_array(elem, ARR_SHRINK, 0, NULL);
	case TOK_DOTDOT: mode = ARR_CAP; break;
	default: mode = ARR_FIXED; break;
	}
	int64_t v = 0;
	struct decl *sym = NULL;
	int r = const_int(c, x->b, &v, &sym);
	if (r == 1 && sym && sym->kind == DK_GENERIC) {
		if (!value_generic(sym)) {
			error_at(x->b->sp, "'%s' is a type parameter; an array length takes a value "
				 "parameter, as in <N: usize>", sym->name);
			return t_error;
		}
		struct type k = {.kind = TY_ARRAY, .a = elem, .sub = (uint8_t)mode, .decl = sym,
				 .node = x->b};
		return type_intern(&k);
	}
	if (r == 1)
		return t_array(elem, mode, 0, sym);
	if (r != 0) {
		error_at(x->b->sp, "array length must be a constant");
		return t_error;
	}
	if (v < 0 || v > 0xffffff) {
		error_at(x->b->sp, "array length %lld is out of range", (long long)v);
		return t_error;
	}
	return t_array(elem, mode, (uint32_t)v, NULL);
}

/* A generic argument: a type, or a constant (Buf<u8, 4>, q<8,8>, a value
 * parameter N of the enclosing generic). */
struct type *type_arg(struct tc *c, struct node *x)
{
	int64_t v;
	struct decl *sym = NULL;
	struct node *u = x;
	while (u && u->kind == N_PAREN)
		u = u->a;
	if (u && (u->kind == N_INT || u->kind == N_BINARY || u->kind == N_UNARY ||
		  ((u->kind == N_IDENT || u->kind == N_MEMBER) && u->decl &&
		   (u->decl->kind == DK_CONST || value_generic(u->decl))))) {
		int r = const_int(c, u, &v, &sym);
		if (r == 0) {
			if (v < 0 || v > 0xffffff) {
				error_at(x->sp, "generic argument %lld is out of range", (long long)v);
				return x->ty = t_error;
			}
			return x->ty = t_value((uint32_t)v);
		}
		if (r == 1 && sym && value_generic(sym) && (u->kind == N_IDENT)) {
			struct type k = {.kind = TY_GENERIC, .decl = sym};
			return x->ty = type_intern(&k);
		}
		if (u->kind != N_IDENT && u->kind != N_MEMBER) {
			error_at(x->sp, "a generic argument must be a type or a constant");
			return x->ty = t_error;
		}
	}
	return ty_expr(c, x);
}

/* Program<P, Loaded> and Program<P, Running>: a program's handle named as a
 * type, for a struct's field or a function's result (docs/program.md §4).
 * P names a program declaration; the state is one of the two names. */
static struct type *program_type(struct node *x)
{
	struct node *p = x->n == 2 ? x->list[0] : NULL, *s = x->n == 2 ? x->list[1] : NULL;
	if (!p || !s) {
		error_at(x->sp, "Program takes a program and its state, as in Program<P, Running>");
		return t_error;
	}
	if ((p->kind != N_IDENT && p->kind != N_MEMBER) || !p->decl) {
		if (p->kind != N_IDENT && p->kind != N_MEMBER)
			error_at(p->sp, "Program<P, …> takes a program's name");
		return t_error;
	}
	if (p->decl->kind != DK_PROGRAM) {
		error_at(p->sp, "'%s' is not a program", p->decl->name);
		return t_error;
	}
	const char *st = s->kind == N_IDENT && s->decl && s->decl->kind == DK_BUILTIN
		? s->decl->name : NULL;
	if (!st || (strcmp(st, "Loaded") && strcmp(st, "Running"))) {
		error_at(s->sp, "a program's handle is Loaded or Running");
		return t_error;
	}
	return t_program(p->decl, st[0] == 'L' ? PT_LOADED : PT_RUNNING, NULL, 0);
}

/* Shader<S, Loaded>: a shader's handle named as a type (docs/shader.md §4). */
static struct type *shader_type(struct node *x)
{
	struct node *s = x->n == 2 ? x->list[0] : NULL, *st = x->n == 2 ? x->list[1] : NULL;
	if (!s || !st) {
		error_at(x->sp, "Shader takes a shader and its state, as in Shader<S, Loaded>");
		return t_error;
	}
	if ((s->kind != N_IDENT && s->kind != N_MEMBER) || !s->decl) {
		if (s->kind != N_IDENT && s->kind != N_MEMBER)
			error_at(s->sp, "Shader<S, …> takes a shader's name");
		return t_error;
	}
	if (s->decl->kind != DK_SHADER) {
		error_at(s->sp, "'%s' is not a shader", s->decl->name);
		return t_error;
	}
	if (st->kind != N_IDENT || !st->decl || st->decl->kind != DK_BUILTIN ||
	    strcmp(st->decl->name, "Loaded")) {
		error_at(st->sp, "a shader's handle is Loaded");
		return t_error;
	}
	return t_shader(s->decl, SH_LOADED);
}

/* A call of a type function where a type is written (docs/simd.md §2.2):
 * Simd(u8, 16). Its parameters are bound to the arguments, types and
 * constants, and its body, one type expression, is the type. */
static struct type *type_fn_call(struct tc *c, struct node *x)
{
	struct decl *d = x->a ? x->a->decl : NULL;
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	if (!d)
		return t_error;   /* the resolver reported it */
	struct node *fn = d->kind == DK_FN ? d->node : NULL;
	if (!fn || !fn->b || fn->b->kind != N_IDENT || strcmp(fn->b->name, "type"))
		return t_error;   /* no type function: the checker does not model it (as before) */
	/* One expression the checker reads as a type: simd<T, N>, a name, a
	 * call of another type function. Any other body (an array written as
	 * an expression, statements) is not modelled: the type is unknown, as
	 * every such call's was before docs/simd.md §2.2. */
	struct node *body = fn->c && fn->c->kind == N_BLOCK && fn->c->n == 1 ? fn->c->list[0] : NULL;
	if (!body || (body->kind != N_INST && body->kind != N_IDENT && body->kind != N_MEMBER &&
		      body->kind != N_CALL))
		return t_error;
	if (x->n != fn->n) {
		error_at(x->sp, "'%s' takes %u argument%s, found %u", d->name, fn->n,
			 fn->n == 1 ? "" : "s", x->n);
		return t_error;
	}
	if (c->tf_depth >= TYPE_FN_DEPTH || c->ntf + x->n > TYPE_FN_PARAMS) {
		error_at(x->sp, "type functions nest deeper than TYPE_FN_DEPTH (%u) here",
			 TYPE_FN_DEPTH);
		return t_error;
	}
	struct type *args[TYPE_FN_PARAMS];
	for (uint32_t i = 0; i < x->n; i++)
		args[i] = type_arg(c, x->list[i]);
	uint32_t base = c->ntf;
	for (uint32_t i = 0; i < x->n; i++) {
		c->tf_param[c->ntf] = fn->list[i]->decl;
		c->tf_arg[c->ntf++] = args[i];
	}
	struct module *saved = c->mod;
	c->mod = d->mod;
	c->tf_depth++;
	struct type *t = ty_expr(c, body);
	c->tf_depth--;
	c->mod = saved;
	c->ntf = base;
	return t;
}

struct type *ty_expr(struct tc *c, struct node *x)
{
	struct type *t;
	if (!x)
		return t_unit;
	switch (x->kind) {
	case N_IDENT: case N_MEMBER:
		t = reflect_type(x);   /* f.Type */
		if (!t)
			t = type_name(c, x, NULL, 0);
		break;
	case N_INST: {
		struct type *args[16];
		uint32_t n = x->n < 16 ? x->n : 16;
		if (x->a && x->a->decl && x->a->decl->kind == DK_BUILTIN &&
		    !strcmp(x->a->decl->name, "Program")) {
			t = program_type(x);
			break;
		}
		if (x->a && x->a->decl && x->a->decl->kind == DK_BUILTIN &&
		    !strcmp(x->a->decl->name, "Shader")) {
			t = shader_type(x);
			break;
		}
		for (uint32_t i = 0; i < n; i++)
			args[i] = type_arg(c, x->list[i]);
		/* simd<u8, 16> where `use std.simd` binds simd to the module
		 * (docs/simd.md §2): the built-in still. */
		struct decl *md = x->a && x->a->kind == N_IDENT ? x->a->decl : NULL;
		while (md && md->kind == DK_IMPORT)
			md = md->target;
		if (md && md->kind == DK_MODULE && md->mod && md->mod->std && x->a->name &&
		    !strcmp(x->a->name, "simd")) {
			struct decl *saved = x->a->decl;
			x->a->decl = symtab_get(&c->p->builtins, x->a->name);
			t = x->a->decl ? type_name(c, x->a, args, n) : t_error;
			x->a->decl = saved;
			break;
		}
		t = type_name(c, x->a, args, n);
		break;
	}
	case N_CALL:  /* a type function: evaluated at comptime; Pool(Node, 64) is built in */
		t = t_error;
		if (x->a && x->a->decl && x->a->decl->kind == DK_BUILTIN &&
		    !strcmp(x->a->decl->name, "Pool")) {
			struct type *args[2] = {0};
			uint32_t n = x->n < 2 ? x->n : 2;
			int gen = x->n == 3 && pool_flag_arg(x->list[2]);
			for (uint32_t i = 0; i < n; i++)
				args[i] = type_arg(c, x->list[i]);
			if (x->n == 3 && !gen) {
				error_at(x->list[2]->sp, "Pool's third argument is the flag gen, as in "
					 "Pool(Node, 64, gen)");
			} else if ((x->n != 2 && !gen) || args[1]->kind != TY_VALUE ||
				   args[0]->kind == TY_VALUE || args[1]->len == 0 || args[1]->len > 0xffff) {
				if (!(n > 1 && args[1]->kind == TY_ERROR))
					error_at(x->sp, "Pool takes a type and a number of slots from 1 to "
						 "65535, as in Pool(Node, 64)");
			} else if (gen && args[1]->len > 0xff) {
				error_at(x->list[1]->sp, "Pool(T, N, gen) has at most 255 slots: its links "
					 "are the slot's number in one byte and its generation in a second");
			} else {
				t = t_pool(args[0], args[1]->len, gen);
			}
		} else {
			t = type_fn_call(c, x);
		}
		break;
	case N_TY_ARRAY:
		t = array_type(c, x);
		break;
	case N_TY_REF: {
		struct type *target = ty_elem(c, x->a);
		struct type *link = x->c ? ty_expr(c, x->c) : NULL;
		const char *space = x->b ? x->b->name : NULL;
		if (space && !known_space(space)) {
			error_at(x->b->sp, "unknown memory space '%s'; expected flash, ram, eeprom "
				 "or mapped", space);
			space = NULL;
		}
		if (space && !strcmp(space, "flash") && (x->flags & NF_MUT))
			error_at(x->sp, "flash is read-only, so '&mut flash' cannot exist");
		if (link && link->kind != TY_ERROR &&
		    (link->kind != TY_INT || (link->flags & (INT_SIGNED | INT_ENDIAN | INT_VAR))))
			error_at(x->c->sp, "a relative link is stored as an unsigned integer, not %s",
				 tys(link));
		t = t_ref(target, x->flags & NF_MUT, space, link);
		if (link && x->d) {  /* &<u8 in pool> T: a slot number in that pool */
			struct type k = *t;
			k.flags = REF_POOL;
			k.decl = x->d->decl;
			if (pool_decl_gen(k.decl)) {  /* and its generation (docs/bytes.md §5.2) */
				if (link->kind == TY_INT && link->bits != 8)
					error_at(x->c->sp, "a link into the generational pool '%s' is "
						 "&<u8 in %s>: one byte of slot number, one of generation",
						 k.decl->name, k.decl->name);
				k.b = t_uint_bits(16);
				k.flags |= REF_GEN;
			}
			t = type_intern(&k);
		}
		if (x->flags & NF_OPT)
			t = t_option(t);
		break;
	}
	case N_TY_OPT:
		t = t_option(ty_expr(c, x->a));
		break;
	case N_TY_PTR:
		t = t_ptr(ty_expr(c, x->a), x->flags & NF_MUT);
		if (!c->c_ok && t->a->kind != TY_ERROR) {
			error_at(x->sp, "a raw pointer (%s) is C's: it is written in an extern \"C\" or "
				 "#[c_callback] signature and in a c-layout struct, nowhere else", tys(t));
			t = t_error;
		}
		break;
	case N_TY_TUPLE: {
		struct type *el[TUPLE_TYPE_MAX];
		uint32_t n = x->n < TUPLE_TYPE_MAX ? x->n : TUPLE_TYPE_MAX;
		if (x->n > TUPLE_TYPE_MAX)
			error_at(x->sp, "a tuple type has at most %d elements (TUPLE_TYPE_MAX)", TUPLE_TYPE_MAX);
		for (uint32_t i = 0; i < n; i++)
			el[i] = ty_expr(c, x->list[i]);
		t = t_tuple(el, n);
		break;
	}
	case N_TY_FN: {
		struct type *ps[FN_TYPE_MAX];
		uint32_t n = x->n < FN_TYPE_MAX ? x->n : FN_TYPE_MAX;
		if (x->n > FN_TYPE_MAX)
			error_at(x->sp, "a fn type takes at most %d parameters (FN_TYPE_MAX)", FN_TYPE_MAX);
		for (uint32_t i = 0; i < n; i++)
			ps[i] = ty_expr(c, x->list[i]);
		t = t_fn(ps, n, x->a ? ty_expr(c, x->a) : t_unit, (x->flags & NF_ASYNC) != 0);
		break;
	}
	case N_TY_BITS: {
		struct type k = {.kind = TY_BITS, .a = ty_expr(c, x->a), .node = x};
		t = type_intern(&k);
		break;
	}
	case N_TY_SHARED:
		t = ty_expr(c, x->a);
		break;
	case N_TY_VARMODE:
		t = varmode_type(c, x);
		if (t->kind != TY_ERROR) {
			error_at(x->sp, "%s has no size of its own: a variable-mode value lives in a "
				 "sequential array ([%s; ..N], [%s; >..]) and is reached by reference "
				 "(&%s)", tys(t), tys(t), tys(t), tys(t));
			t = t_error;
		}
		break;
	case N_ERROR:
		t = t_error;
		break;
	default:
		error_at(x->sp, "expected a type");
		t = t_error;
		break;
	}
	x->ty = t;
	return t;
}

/* ---- generics ------------------------------------------------------------ */

/* The value of a length expression under the bindings, or -1. */
static int len_eval(const struct node *x, const struct node *gens, struct type **args,
		    uint32_t n, int64_t *v)
{
	x = len_strip(x);
	if (!x)
		return -1;
	int64_t a, b;
	uint64_t u;
	switch (x->kind) {
	case N_INT:
		if (int_literal(x, &u) != 0 || u > INT64_MAX)
			return -1;
		*v = (int64_t)u;
		return 0;
	case N_IDENT: case N_MEMBER:
		if (x->decl && x->decl->kind == DK_GENERIC) {
			for (uint32_t i = 0; i < gens->n && i < n; i++)
				if (gens->list[i]->decl == x->decl && args[i] &&
				    args[i]->kind == TY_VALUE) {
					*v = args[i]->len;
					return 0;
				}
			return -1;
		}
		return const_int(NULL, (struct node *)x, v, NULL) == 0 ? 0 : -1;
	case N_UNARY:
		if (x->op != TOK_MINUS || len_eval(x->a, gens, args, n, &a) != 0)
			return -1;
		*v = -a;
		return 0;
	case N_BINARY:
		if (len_eval(x->a, gens, args, n, &a) != 0 || len_eval(x->b, gens, args, n, &b) != 0)
			return -1;
		switch (x->op) {
		case TOK_PLUS: case TOK_PLUS_WRAP: *v = a + b; return 0;
		case TOK_MINUS: case TOK_MINUS_WRAP: *v = a - b; return 0;
		case TOK_STAR: case TOK_STAR_WRAP: *v = a * b; return 0;
		case TOK_SLASH: if (!b) return -1; *v = a / b; return 0;
		case TOK_PERCENT: if (!b) return -1; *v = a % b; return 0;
		case TOK_SHL: *v = (int64_t)((uint64_t)a << (b & 63)); return 0;
		case TOK_SHR: *v = a >> (b & 63); return 0;
		default: return -1;
		}
	default:
		return -1;
	}
}

/* The length expression with each value generic that the bindings map to
 * another value generic renamed (a struct's <N> inside a function's
 * <M>: Buf<T, M>'s [T; ..N + 1] is [T; ..M + 1]); a copy in the types'
 * arena when anything changes. *any: the first generic it still names. */
static const struct node *len_rename(const struct node *x, const struct node *gens,
				     struct type **args, uint32_t n, struct decl **any)
{
	x = len_strip(x);
	if (!x)
		return x;
	switch (x->kind) {
	case N_IDENT: case N_MEMBER:
		if (!x->decl || x->decl->kind != DK_GENERIC)
			return x;
		for (uint32_t i = 0; i < gens->n && i < n; i++)
			if (gens->list[i]->decl == x->decl && args[i] &&
			    args[i]->kind == TY_GENERIC) {
				struct node *c = arena_alloc(&tab.a, sizeof *c);
				*c = *x;
				c->kind = N_IDENT;
				c->decl = args[i]->decl;
				c->name = args[i]->decl->name;
				if (!*any)
					*any = c->decl;
				return c;
			}
		if (!*any)
			*any = x->decl;
		return x;
	case N_UNARY: case N_BINARY: {
		const struct node *a = len_rename(x->a, gens, args, n, any);
		const struct node *b = x->kind == N_BINARY ? len_rename(x->b, gens, args, n, any) : NULL;
		if (a == len_strip(x->a) && (x->kind == N_UNARY || b == len_strip(x->b)))
			return x;
		struct node *c = arena_alloc(&tab.a, sizeof *c);
		*c = *x;
		c->a = (struct node *)a;
		c->b = (struct node *)b;
		return c;
	}
	default:
		return x;
	}
}

struct type *subst(struct type *t, const struct node *gens, struct type **args, uint32_t n)
{
	if (!t || !gens || !n)
		return t;
	struct type k, *l[FN_TYPE_MAX];
	if (t->kind == TY_ARRAY && t->node) {  /* sized by a value generic */
		int64_t v;
		struct type *e = subst(t->a, gens, args, n);
		if (len_eval(t->node, gens, args, n, &v) == 0 && v >= 0 && v <= 0xffffff)
			return t_array(e, t->sub, (uint32_t)v, NULL);
		struct decl *any = NULL;
		k = *t;
		k.a = e;
		k.node = (struct node *)len_rename(t->node, gens, args, n, &any);
		if (any)
			k.decl = any;
		return type_intern(&k);
	}
	switch (t->kind) {
	case TY_GENERIC:
		for (uint32_t i = 0; i < gens->n && i < n; i++)
			if (gens->list[i]->decl == t->decl)
				return args[i] ? args[i] : t_error;
		return t;
	case TY_SIMD: {  /* simd<T, N>, N perhaps a value generic (docs/simd.md §2.1) */
		struct type *lane = subst(t->a, gens, args, n);
		if (!t->len) {
			struct type *v = subst(t->b, gens, args, n);
			if (v && v->kind == TY_VALUE)
				return t_simd(lane, v->len, t->flags & SIMD_MASK, NULL);
			return t_simd(lane, 0, t->flags & SIMD_MASK, v);
		}
		return t_simd(lane, t->len, t->flags & SIMD_MASK, NULL);
	}
	case TY_ARRAY: case TY_REF: case TY_OPTION: case TY_RESULT: case TY_FN:
	case TY_TUPLE: case TY_STRUCT: case TY_ENUM: case TY_FUTURE: case TY_HANDLE:
	case TY_RANGE: case TY_OPAQUE: case TY_BITS: case TY_PTR:
		k = *t;
		k.a = subst(t->a, gens, args, n);
		k.b = subst(t->b, gens, args, n);
		/* a fn type's parameters are the longest list a type holds */
		assert(t->n <= FN_TYPE_MAX);
		for (uint32_t i = 0; i < t->n; i++)
			l[i] = subst(t->list[i], gens, args, n);
		k.list = l;
		return type_intern(&k);
	default:
		return t;
	}
}

/* field: an N_FIELD of a struct or record variant, or a payload type node
 * of a tuple variant, already given ->ty by the declaration stage. */
struct type *field_type(struct type *st, struct node *field)
{
	struct node *s = struct_node(st);
	struct type *t = field->ty ? field->ty : t_error;
	return s ? subst(t, s->a, st->list, st->n) : t;
}

/* ---- layouts ------------------------------------------------------------- */

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

static const char *layout_name(struct node *s)
{
	return s && s->kind == N_STRUCT && s->b ? s->b->name : NULL;
}

static int is_varint(const struct type *t)
{
	return t->kind == TY_INT && (t->flags & INT_VAR);
}

/* Lays out fields in order. pack: alignment 1, no padding. rec: a
 * record (struct, variant), in which a varint is inline and variable
 * width (type_layout). offs gets each field's offset, UINT32_MAX after a
 * variable-size field. */
/* The alignment the target's C compiler gives a field of type t (laid
 * out), from the ABI tables of the C parser (cparse.h, docs/cabi.md §3):
 * so a c-layout struct and the C struct agree by construction. "arm"
 * serves RV32 too: "rv32" agrees with it on every type that crosses. */
static uint32_t c_align(const struct type *t)
{
	const struct cabi *abi = cabi_find(TARGET_PTR_SIZE == 2 ? "avr"
					   : TARGET_PTR_SIZE == 8 ? "lp64" : target_is_host ? "wasm32" : "arm");
	switch (t->kind) {
	case TY_BOOL:
		return abi->align[CT_BOOL];
	case TY_INT:
		if (t->flags & (INT_VAR | INT_ENDIAN))
			return t->align;
		return abi->align[t->bits == 8 ? CT_UCHAR : t->bits == 16 ? abi->int16
				  : t->bits == 32 ? abi->int32 : abi->int64];
	case TY_FLOAT:
		return abi->align[t->bits == 32 ? CT_FLOAT : CT_DOUBLE];
	case TY_PTR:
		return abi->ptr_align;
	case TY_REF:
		return t->b ? t->align : abi->ptr_align;
	case TY_OPTION:
		return t->a->kind == TY_REF && !t->a->b ? abi->ptr_align : t->align;
	case TY_ARRAY:
		return t->sub == ARR_FIXED ? c_align(t->a) : t->align;
	default:  /* a struct's is its layout's */
		return t->align;
	}
}

#define LAY_PACK 1   /* alignment 1, no padding */
#define LAY_C 2      /* the C compiler's alignments */
#define LAY_GPU 3    /* std430: the same offsets on every target and the GPU (docs/shader.md §3.2) */

/* The rule a struct's layout name gives its fields. */
static int layout_pack(const char *l)
{
	if (!l)
		return 0;
	if (!strcmp(l, "wire") || !strcmp(l, "packed"))
		return LAY_PACK;
	return !strcmp(l, "c") ? LAY_C : !strcmp(l, "gpu") ? LAY_GPU : 0;
}

/* A field's std430 alignment in a gpu struct: a scalar's and a vector's
 * size (vec2 and vec4 of 4-byte lanes: 8 and 16), an array's element's,
 * a gpu struct's own (docs/shader.md §3.2). */
static uint32_t gpu_align(struct type *t)
{
	switch (t->kind) {
	case TY_INT: case TY_FLOAT: case TY_SIMD:
		return t->size ? t->size : 1;
	case TY_ARRAY:
		return gpu_align(t->a);
	default:
		return t->align;
	}
}

static int lay_fields(struct type **ft, uint32_t n, int pack, int rec, uint32_t *offs,
		      uint32_t *size, uint32_t *align, int *var)
{
	uint32_t off = 0, al = 1;
	*var = 0;
	for (uint32_t i = 0; i < n; i++) {
		if (type_layout(ft[i]) != 0)
			return -1;
		uint32_t fa = pack == LAY_PACK ? 1 : pack == LAY_C ? c_align(ft[i])
			: pack == LAY_GPU ? gpu_align(ft[i]) : ft[i]->align;
		if (fa > al)
			al = fa;
		if (*var) {
			if (offs)
				offs[i] = UINT32_MAX;
		} else {
			off = align_up(off, fa);
			if (offs)
				offs[i] = off;
			off += ft[i]->size;
		}
		if (ft[i]->varsize || (rec && is_varint(ft[i])))
			*var = 1;
	}
	*size = align_up(off, al);
	*align = al;
	return 0;
}

#define MAX_FIELDS 256

static uint32_t struct_fields(struct type *t, struct type **ft)
{
	struct node *s = struct_node(t);
	uint32_t n = 0;
	for (uint32_t i = 0; s && i < s->n && n < MAX_FIELDS; i++)
		if (s->list[i]->kind == N_FIELD)
			ft[n++] = field_type(t, s->list[i]);
	return n;
}

/* Payload types of a variant (tuple or record). */
static uint32_t variant_fields(struct type *e, struct node *v, struct type **ft)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < v->n && n < MAX_FIELDS; i++)
		ft[n++] = field_type(e, v->list[i]);
	return n;
}

static int64_t variant_value(struct tc *c, struct node *v, int64_t prev)
{
	int64_t val;
	if (v->a && const_int(c, v->a, &val, NULL) == 0)
		return val;
	return prev + 1;
}

static uint32_t enum_tag_size(struct type *t)
{
	struct node *e = struct_node(t);
	int64_t prev = -1, max = 0;
	for (uint32_t i = 0; i < e->n; i++) {
		prev = variant_value(NULL, e->list[i], prev);
		if (prev > max)
			max = prev;
	}
	return max > 0xff ? 2 : 1;
}

int type_layout(struct type *t)
{
	if (t->laid == 2)
		return 0;
	if (t->laid == 1)
		return -1;
	t->laid = 1;
	uint32_t size = 0, align = 1;
	int var = 0, rc = 0;
	struct type *ft[MAX_FIELDS];
	switch (t->kind) {
	case TY_BOOL:
		size = 1;
		break;
	case TY_INT:
		/* A varint is held as its value, a u32's range, in registers,
		 * slots, tuples, Option and Result (4 bytes, align 1); inline in
		 * a record (a struct or an array) it is its variable-width
		 * coding, which makes the record variable-size (docs/bytes.md
		 * §3). */
		size = t->bits / 8;
		align = t->flags & INT_VAR ? 1 : size;
		break;
	case TY_FLOAT:
		size = align = t->bits / 8;
		break;
	case TY_SIMD:  /* its lanes as [T; N], aligned to its size up to 16 on a host
			* (docs/simd.md §2.1), to a lane's on a part */
		if (!t->len || (rc = type_layout(t->a)) != 0) {
			rc = rc ? rc : -1;
			break;
		}
		size = t->len * t->a->size;
		align = target_is_host ? (size < 16 ? size : 16) : t->a->align;
		break;
	case TY_UNITQ:
		/* Duration: u64 ns (292 years, the comptime unit, so nothing
		 * converts); Frequency: u32 Hz; Voltage: u16 mV; Cycles: u32. */
		size = align = t->name[0] == 'D' ? 8 : t->name[0] == 'V' ? 2 : 4;
		break;
	case TY_ARRAY:
		if ((rc = type_layout(t->a)) != 0)
			break;
		if (is_seq(t)) {
			/* a sequential array is laid out as [u8; ..N]: N bytes and
			 * their length (docs/enums.md §2) */
			if (t->sub == ARR_CAP && !t->decl) {
				uint32_t pre = cap_len_size(t->len);
				align = pre;
				size = align_up(pre + t->len, pre);
			} else {
				var = 1;
			}
			break;
		}
		align = t->a->align;
		if (t->a->varsize || t->decl || is_varint(t->a)) {
			var = 1;
		} else if (t->sub == ARR_FIXED) {
			size = align_up(t->a->size, t->a->align) * t->len;
		} else if (t->sub == ARR_CAP) {
			uint32_t pre = cap_len_size(t->len);
			if (pre > align)
				align = pre;
			size = align_up(align_up(pre, t->a->align) +
					align_up(t->a->size, t->a->align) * t->len, align);
		} else {
			var = 1;
		}
		break;
	case TY_REF:
		if (t->b) {
			/* a generational pool link is two bytes, slot and
			 * generation: alignment 1 (docs/bytes.md §5.2) */
			if ((rc = type_layout(t->b)) == 0)
				size = align = t->b->size;
			if (t->flags & REF_GEN)
				align = 1;
		} else {
			struct type *tg = t->a;
			/* A growing array carries its length in its data-stack header. */
			int fat = tg->kind == TY_ARRAY && tg->sub == ARR_FROZEN;
			size = TARGET_PTR_SIZE * (fat ? 2 : 1);
			align = TARGET_PTR_SIZE;
		}
		break;
	case TY_OPTION:
		if ((rc = type_layout(t->a)) != 0)
			break;
		if (t->a->kind == TY_REF) {  /* never null: 0 is None */
			size = t->a->size;
			align = t->a->align;
		} else {
			align = t->a->align;
			size = align_up(align_up(1, align) + t->a->size, align);
			var = t->a->varsize;
		}
		break;
	case TY_RESULT:
		if ((rc = type_layout(t->a)) != 0 || (rc = type_layout(t->b)) != 0)
			break;
		align = t->a->align > t->b->align ? t->a->align : t->b->align;
		size = t->a->size > t->b->size ? t->a->size : t->b->size;
		size = align_up(align_up(1, align) + size, align);
		var = t->a->varsize || t->b->varsize;
		break;
	case TY_TUPLE:  /* a named one is a state struct: byte-aligned (types.h) */
		/* a state struct is byte-aligned on a part whose loads take any
		 * address; on a 32-bit part its fields keep their alignment
		 * (docs/thumb.md §2) */
		rc = lay_fields(t->list, t->n, t->name != NULL && TARGET_PTR_SIZE == 2, 0, NULL, &size,
				&align, &var);
		if (rc == 0 && t->offs) {
			size = 0;
			for (uint32_t i = 0; i < t->n; i++)
				if (t->offs[i] + t->list[i]->size > size)
					size = t->offs[i] + t->list[i]->size;
			size = align_up(size, align);
		}
		break;
	case TY_STRUCT: {
		const char *l = layout_name(struct_node(t));
		int pack = layout_pack(l);
		uint32_t n = struct_fields(t, ft);
		rc = lay_fields(ft, n, pack, 1, NULL, &size, &align, &var);
		break;
	}
	case TY_ENUM: {
		struct node *e = struct_node(t);
		if (is_varenum(t)) {
			/* E..: each value at the size of its variant; size is the
			 * largest, alignment 1 (docs/enums.md §2) */
			size = 1;
			for (uint32_t i = 0; i < e->n && rc == 0; i++) {
				uint32_t s, a, n = variant_fields(t, e->list[i], ft);
				int v;
				rc = lay_fields(ft, n, 1, 1, NULL, &s, &a, &v);
				if (1 + s > size)
					size = 1 + s;
			}
			var = 1;
			break;
		}
		uint32_t tag = enum_tag_size(t), psize = 0, palign = 1;
		for (uint32_t i = 0; i < e->n && rc == 0; i++) {
			uint32_t s, a;
			int v;
			uint32_t n = variant_fields(t, e->list[i], ft);
			rc = lay_fields(ft, n, 0, 1, NULL, &s, &a, &v);
			if (s > psize)
				psize = s;
			if (a > palign)
				palign = a;
			var |= v;
		}
		align = palign > tag ? palign : tag;
		size = psize ? align_up(align_up(tag, palign) + psize, align) : tag;
		break;
	}
	case TY_OPAQUE:
		if (is_pool(t)) {  /* the N slots, [the N generations,] the length; alignment 1 */
			if ((rc = type_layout(t->list[0])) == 0) {
				size = (t->list[0]->size + (t->n == 3)) * t->list[1]->len +
				       pool_len_size(t);
				var = t->list[0]->varsize;
			}
		} else if (t->n) {
			if ((rc = type_layout(t->list[0])) == 0) {
				size = t->list[0]->size;
				align = t->list[0]->align;
			}
		} else if (t->decl) {  /* a program's or shader's handle (until its engine's
					* struct stands for it, docs/shader.md §13) */
			size = 0;
			align = 1;
		} else {  /* Str: a view */
			size = 2 * TARGET_PTR_SIZE;
			align = TARGET_PTR_SIZE;
		}
		break;
	case TY_BITS:
		if ((rc = type_layout(t->a)) == 0) {
			size = t->a->size;
			align = t->a->align;
		}
		break;
	case TY_HANDLE:  /* the index of a task slot or instance (docs/async.md §6): */
		size = align = target_is_host ? 2 : 1;   /* a u16 on a host */
		break;
	case TY_PTR:     /* an address (docs/cabi.md §2) */
		size = align = TARGET_PTR_SIZE;
		break;
	case TY_FUTURE:
		var = 1;
		break;
	default:  /* unit, never, error, generics, comptime-only kinds */
		break;
	}
	if (rc != 0) {
		t->laid = 0;
		return -1;
	}
	t->size = size;
	t->align = align ? align : 1;
	t->varsize = (uint8_t)var;
	t->laid = 2;
	return 0;
}

int type_is_affine(const struct type *t)
{
	if (!t)
		return 0;
	switch (t->kind) {
	case TY_STRUCT:
		return t->decl->node && (t->decl->node->flags & NF_AFFINE);
	case TY_OPTION: case TY_ARRAY:
		return type_is_affine(t->a);
	case TY_RESULT:
		return type_is_affine(t->a) || type_is_affine(t->b);
	case TY_TUPLE:
		for (uint32_t i = 0; i < t->n; i++)
			if (type_is_affine(t->list[i]))
				return 1;
		return 0;
	default:
		return 0;
	}
}

/* ---- stage 1: declarations ----------------------------------------------- */

static int is_varsize(struct type *t)
{
	return type_layout(t) == 0 && t->varsize;
}

/* Does t, at any depth reached by value, hold a usize or a plain
 * reference? For wire layout. */
static const char *wire_violation(struct type *t)
{
	if (!t)
		return NULL;
	switch (t->kind) {
	case TY_INT:
		return t->name == t_usize->name || !strcmp(t->name, "isize") ? t->name : NULL;
	case TY_REF:
		return t->b ? NULL : "a plain reference";
	case TY_ARRAY: case TY_OPTION:
		return wire_violation(t->a);
	case TY_TUPLE:
		for (uint32_t i = 0; i < t->n; i++) {
			const char *w = wire_violation(t->list[i]);
			if (w)
				return w;
		}
		return NULL;
	default:
		return NULL;
	}
}

/* ---- byte images (docs/bytes.md §2) ---------------------------------------- */

struct wire_walk {
	int links;                 /* from_bytes: links need an array of their target */
	struct type *arrays[64];   /* element types of the arrays around, outermost first */
	uint8_t pools[64];         /* which of them are Pools */
	uint32_t narrays;
	char *buf;
	size_t n;
};

static const char *wire_walk(struct wire_walk *w, struct type *t, uint32_t depth)
{
	if (!t || depth > 64)
		return NULL;
	if (type_layout(t) != 0)
		return "it has no size";
	switch (t->kind) {
	case TY_BOOL: case TY_UNITQ: case TY_BITS:
		return NULL;
	case TY_INT:
		if (t->flags & INT_VAR) {
			snprintf(w->buf, w->n, "a varint has no fixed size");
			return w->buf;
		}
		if (t->name == t_usize->name || !strcmp(t->name, "isize")) {
			snprintf(w->buf, w->n, "%s depends on the target", t->name);
			return w->buf;
		}
		return NULL;
	case TY_REF:
		if (!t->b)
			return "a plain reference is an address, not bytes";
		if (t->flags & REF_POOL) {
			if (!w->links)
				return NULL;
			for (uint32_t i = w->narrays; i-- > 0;)
				if (w->arrays[i] == t->a && w->pools[i])
					return NULL;
			snprintf(w->buf, w->n, "its link %s has no Pool of %s around it to number slots "
				 "in", tys(t), tys(t->a));
			return w->buf;
		}
		if (t->b->bits > 16) {
			snprintf(w->buf, w->n, "a link of %s is wider than Phase 1's u8 and u16 links",
				 tys(t->b));
			return w->buf;
		}
		if (w->links) {
			for (uint32_t i = w->narrays; i-- > 0;)
				if (w->arrays[i] == t->a && !w->pools[i])
					return NULL;
			snprintf(w->buf, w->n, "its link %s has no array of %s around it to point into",
				 tys(t), tys(t->a));
			return w->buf;
		}
		return NULL;
	case TY_ARRAY: {
		if (t->sub != ARR_FIXED && t->sub != ARR_CAP)
			return "a variable-size array";
		if (w->narrays >= 64)
			return "arrays nest too deep";
		w->pools[w->narrays] = 0;
		w->arrays[w->narrays++] = t->a;
		const char *r = wire_walk(w, t->a, depth + 1);
		w->narrays--;
		return r;
	}
	case TY_OPAQUE: {
		if (!is_pool(t)) {
			snprintf(w->buf, w->n, "%s has no byte image", tys(t));
			return w->buf;
		}
		if (w->narrays >= 64)
			return "arrays nest too deep";
		w->pools[w->narrays] = 1;
		w->arrays[w->narrays++] = t->list[0];
		const char *r = wire_walk(w, t->list[0], depth + 1);
		w->narrays--;
		return r;
	}
	case TY_OPTION:
		return wire_walk(w, t->a, depth + 1);
	case TY_RESULT: {
		const char *r = wire_walk(w, t->a, depth + 1);
		return r ? r : wire_walk(w, t->b, depth + 1);
	}
	case TY_TUPLE:
		for (uint32_t i = 0; i < t->n; i++) {
			const char *r = wire_walk(w, t->list[i], depth + 1);
			if (r)
				return r;
		}
		return NULL;
	case TY_STRUCT: {
		const char *l = layout_name(struct_node(t));
		struct type *ft[MAX_FIELDS];
		uint32_t n = struct_fields(t, ft);
		if (!l || strcmp(l, "wire")) {
			/* Wire layout by construction (doc.pdf's tree Node): Gyr's
			 * layout puts every field where wire would, no padding. */
			uint32_t o1[MAX_FIELDS], o2[MAX_FIELDS], s1, s2, a1, a2;
			int v1, v2, same = !l;
			if (same && (lay_fields(ft, n, 0, 1, o1, &s1, &a1, &v1) != 0 ||
				     lay_fields(ft, n, 1, 1, o2, &s2, &a2, &v2) != 0 || s1 != s2))
				same = 0;
			for (uint32_t i = 0; same && i < n; i++)
				same = o1[i] == o2[i];
			if (!same) {
				if (l)
					snprintf(w->buf, w->n, "struct %s has layout %s, not wire",
						 t->name, l);
				else
					snprintf(w->buf, w->n, "struct %s has padding; declare it wire",
						 t->name);
				return w->buf;
			}
		}
		for (uint32_t i = 0; i < n; i++) {
			const char *r = wire_walk(w, ft[i], depth + 1);
			if (r)
				return r;
		}
		return NULL;
	}
	case TY_ENUM: {
		struct node *e = struct_node(t);
		struct type *ft[MAX_FIELDS];
		for (uint32_t k = 0; e && k < e->n; k++) {
			uint32_t n = variant_fields(t, e->list[k], ft);
			for (uint32_t i = 0; i < n; i++) {
				const char *r = wire_walk(w, ft[i], depth + 1);
				if (r)
					return r;
			}
		}
		return NULL;
	}
	default:
		snprintf(w->buf, w->n, "%s has no byte image", tys(t));
		return w->buf;
	}
}

const char *wire_why(struct type *t, int links, char *buf, size_t n)
{
	struct wire_walk w = {.links = links, .buf = buf, .n = n};
	if (t && (t->kind == TY_ERROR || t->kind == TY_GENERIC))
		return NULL;
	if (t && t->varsize && type_layout(t) == 0) {
		snprintf(buf, n, "%s has no fixed size", tys(t));
		return buf;
	}
	return wire_walk(&w, t, 0);
}

/* Why t cannot be a field of a gpu struct (docs/shader.md §3.2), or NULL:
 * f32, i32, u32, a q<I,F> of 16 or 32 bits, simd<T, 2|4> of those, fixed
 * arrays of those or of gpu structs, gpu structs. */
const char *gpu_field_why(struct type *t, int depth)
{
	if (depth > 16)
		return "too deep";
	switch (t->kind) {
	case TY_ERROR:
		return NULL;
	case TY_FLOAT:
		return t->bits == 32 ? NULL : "f64";
	case TY_INT:
		if (t->flags & (INT_ENDIAN | INT_VAR))
			return "a byte-order or variable-length integer";
		if (t->flags & INT_FIXED)
			return t->bits == 16 || t->bits == 32 ? NULL : "a q<I,F> of 8 or 64 bits";
		return t->bits == 32 && t->name && strcmp(t->name, "usize") && strcmp(t->name, "isize")
			? NULL : "an integer of another width than 32 bits";
	case TY_SIMD:
		if (t->flags & SIMD_MASK)
			return "a mask";
		if (t->len != 2 && t->len != 4)
			return "a vector of more than 4 lanes";
		return gpu_field_why(t->a, depth + 1);
	case TY_ARRAY:
		if (t->sub != ARR_FIXED)
			return "an array without a fixed length";
		return gpu_field_why(t->a, depth + 1);
	case TY_STRUCT: {
		const char *l = layout_name(struct_node(t));
		return l && !strcmp(l, "gpu") ? NULL : "a struct without the gpu layout";
	}
	default:
		return "a type no GPU buffer holds";
	}
}

static void field_rules(struct tc *c, struct node *owner, struct node *f, const char *layout)
{
	struct type *t = f->ty;
	if (t->kind == TY_FN)
		error_at(f->a->sp, "a function value cannot be stored; field '%s' has type %s",
			 f->name, tys(t));
	if (t->kind == TY_NEVER)
		error_at(f->a->sp, "field '%s' has type never, so no value of '%s' can exist",
			 f->name, owner->name);
	if (type_is_affine(t) && !(owner->flags & NF_AFFINE) && owner->kind == N_STRUCT)
		error_at(f->nsp, "field '%s' holds affine %s, so struct '%s' must be declared "
			 "affine", f->name, tys(t), owner->name);
	if (!layout)
		return;
	if (!strcmp(layout, "gpu") && owner->kind == N_STRUCT) {
		const char *why = gpu_field_why(t, 0);
		if (why && t->kind == TY_BOOL)
			error_at(f->a->sp, "field '%s' of gpu struct '%s' has type bool, which a GPU buffer "
				 "does not hold: use u32 (docs/stdlib.md)", f->name, owner->name);
		else if (why)
			error_at(f->a->sp, "field '%s' of gpu struct '%s' has type %s, which a GPU buffer "
				 "does not hold (%s; docs/stdlib.md)", f->name, owner->name, tys(t), why);
		return;
	}
	if (!strcmp(layout, "c") && is_varsize(t))
		error_at(f->a->sp, "field '%s' has variable size; layout c allows fixed-size "
			 "fields only", f->name);
	if (!strcmp(layout, "wire")) {
		const char *w = wire_violation(t);
		if (w && !strcmp(w, "a plain reference"))
			error_at(f->a->sp, "layout wire cannot hold a plain reference; use a "
				 "relative link such as &<u16> T");
		else if (w)
			error_at(f->a->sp, "field '%s' has type %s, whose size depends on the "
				 "target; layout wire does not allow it", f->name, w);
	}
}

static void check_bits(struct tc *c, struct node *x)
{
	if (!x || x->kind != N_TY_BITS || !x->ty)
		return;
	struct type *base = x->ty->a;
	if (base->kind != TY_ERROR &&
	    (base->kind != TY_INT || (base->flags & (INT_SIGNED | INT_ENDIAN | INT_VAR)))) {
		error_at(x->a->sp, "bits() needs an unsigned integer base, not %s", tys(base));
		return;
	}
	int64_t total = 0;
	for (uint32_t i = 0; i < x->n; i++) {
		int64_t w;
		struct node *f = x->list[i];
		if (const_int(c, f->a, &w, NULL) != 0 || w < 1 || w > 64) {
			error_at(f->a->sp, "bit field '%s' needs a constant width of at least 1",
				 f->name);
			return;
		}
		for (uint32_t j = 0; j < i; j++)
			if (f->name != c->underscore && x->list[j]->name == f->name) {
				resolve_dup(f->name, f->nsp, x->list[j]->nsp);
				return;
			}
		total += w;
	}
	if (base->kind == TY_INT && total > base->bits)
		error_at(x->sp, "bit fields take %lld bits but %s has %u", (long long)total,
			 tys(base), base->bits);
}

/* Walks a type expression for nested bits() types. */
static void type_expr_rules(struct tc *c, struct node *x)
{
	if (!x)
		return;
	if (x->kind == N_TY_BITS)
		check_bits(c, x);
	type_expr_rules(c, x->a);
	if (x->kind != N_TY_BITS)
		for (uint32_t i = 0; i < x->n; i++)
			type_expr_rules(c, x->list[i]);
}

static void link_decl(struct tc *c, struct node *x);

static struct type *self_type(struct node *x)
{
	struct type *args[16];
	uint32_t n = x->a ? x->a->n : 0;
	for (uint32_t i = 0; i < n && i < 16; i++) {
		struct type k = {.kind = TY_GENERIC, .decl = x->a->list[i]->decl};
		args[i] = k.decl ? type_intern(&k) : t_error;
	}
	struct decl *d = x->decl;
	return d ? t_named(x->kind == N_STRUCT ? TY_STRUCT : TY_ENUM, d, args, n) : t_error;
}

/* Follow only by-value containment. References never transfer ownership. */
int owns_arrays(struct type *t)
{
	if (!t || (t->kind != TY_STRUCT && t->kind != TY_ARRAY && t->kind != TY_TUPLE &&
		   t->kind != TY_RESULT && t->kind != TY_OPTION && t->kind != TY_ENUM))
		return 0;
	if (t->owns)
		return t->owns == 2;
	t->owns = 1;
	if (t->kind == TY_STRUCT || t->kind == TY_ENUM) {
		struct node *s = struct_node(t);
		for (uint32_t i = 0; s && i < s->n; i++) {
			struct node *f = s->list[i];
			if (f->kind == N_FIELD && (owned_field(f) || owns_arrays(field_type(t, f))))
				t->owns = 2;
			for (uint32_t j = 0; f->kind == N_VARIANT && j < f->n; j++)
				if (owns_arrays(field_type(t, f->list[j])))
					t->owns = 2;
		}
	} else if (t->kind == TY_TUPLE) {
		for (uint32_t i = 0; i < t->n; i++)
			if (owns_arrays(t->list[i]))
				t->owns = 2;
	} else if (owns_arrays(t->a) || owns_arrays(t->b)) {
		t->owns = 2;
	}
	return t->owns == 2;
}

static void decl_struct(struct tc *c, struct node *x)
{
	const char *layout = layout_name(x);
	for (uint32_t i = 0; i < x->n; i++)
		type_expr_rules(c, x->list[i]->a);
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *f = x->list[i];
		field_rules(c, x, f, layout);
		if (owned_field(f) && (owns_arrays(f->ty->a->a) ||
		    (f->ty->a->a->kind == TY_ARRAY && (f->ty->a->a->sub == ARR_GROW ||
		     f->ty->a->a->sub == ARR_SHRINK))))
			error_at(f->sp, "growing field '%s' cannot contain owners of growing arrays; "
				 "use a fixed array of local owners", f->name);
	}
	if (!x->a || !x->a->n) {
		struct type *t = self_type(x);
		if (type_layout(t) != 0)
			error_at(x->nsp, "struct '%s' contains itself by value, so it has no size; "
				 "use a relative link", x->name);
	}
}

/* Field and payload types first, for every item, so layouts can look
 * through types declared later. */
static void decl_field_types(struct tc *c, struct node *x)
{
	link_decl(c, x);
	if (x->kind == N_STRUCT) {
		int saved = c->c_ok;
		c->c_ok = x->b && x->b->name && !strcmp(x->b->name, "c");   /* docs/cabi.md §2 */
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *f = x->list[i];
			struct type *t = ty_expr(c, f->a);
			f->ty = t;
			if (t->kind == TY_ARRAY && (t->sub == ARR_GROW || t->sub == ARR_SHRINK)) {
				if (x->b) {
					error_at(f->sp, "owned growing field '%s' requires the default struct layout",
						 f->name);
					continue;
				}
				c->has_owned = 1;
				f->op = t->sub == ARR_GROW ? TOK_GROW : TOK_GROW_SHRINK;
				f->ty = f->a->ty = t_ref(t, 1, NULL, NULL);
			}
		}
		c->c_ok = saved;
	} else if (x->kind == N_ENUM) {
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *v = x->list[i];
			for (uint32_t j = 0; j < v->n; j++) {
				struct node *f = v->list[j];
				f->ty = ty_expr(c, f->kind == N_FIELD ? f->a : f);
			}
		}
	}
}

static void decl_enum(struct tc *c, struct node *x)
{
	int64_t prev = -1;
	int explicit = 0, payload = 0;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *v = x->list[i];
		for (uint32_t j = 0; j < v->n; j++) {
			struct node *f = v->list[j];
			struct node *te = f->kind == N_FIELD ? f->a : f;
			type_expr_rules(c, te);
			if (f->ty->kind == TY_FN)
				error_at(te->sp, "a function value cannot be stored in a variant payload");
			payload = 1;
		}
		if (v->a) {
			int64_t val;
			explicit = 1;
			if (const_int(c, v->a, &val, NULL) != 0) {
				error_at(v->a->sp, "the value of '%s' must be a constant", v->name);
				continue;
			}
			if (val < 0 || val > 0xffff) {
				error_at(v->a->sp, "the value of '%s' does not fit in the enum tag", v->name);
				continue;
			}
		}
		int64_t val = variant_value(c, v, prev);
		for (uint32_t j = 0; j < i; j++) {
			int64_t pv = -1;
			for (uint32_t k = 0; k <= j; k++)
				pv = variant_value(c, x->list[k], pv);
			if (pv == val) {
				error_at(v->a ? v->a->sp : v->nsp, "'%s' has the value %lld, which "
					 "'%s' already has", v->name, (long long)val, x->list[j]->name);
				break;
			}
		}
		prev = val;
	}
	if (explicit && payload)
		error_at(x->nsp, "enum '%s' mixes explicit values with payloads; give values "
			 "only to an enum without payloads", x->name);
	if (!x->a || !x->a->n) {
		if (type_layout(self_type(x)) != 0)
			error_at(x->nsp, "enum '%s' contains itself by value, so it has no size; "
				 "use a relative link", x->name);
	}
}

typedef void (*item_fn)(struct tc *c, struct node *x);

static void each_item(struct tc *c, item_fn fn)
{
	for (uint32_t i = 0; i < c->p->nmods; i++) {
		c->mod = c->p->mods[i];
		for (uint32_t j = 0; j < c->mod->nfiles; j++) {
			struct node *root = c->mod->files[j].root;
			for (uint32_t k = 0; k < root->n; k++)
				fn(c, root->list[k]);
		}
	}
}

/* The resolver records decls on uses, not on the declaring node; find
 * each item's decl through its module's symbol table. */
static void link_decl(struct tc *c, struct node *x)
{
	const char *name = x->kind == N_BINDING && x->a && x->a->kind == N_IDENT ? x->a->name
		: x->name;
	struct decl *d = name ? symtab_get(&c->mod->items, name) : NULL;
	if (d && d->node == x)
		x->decl = d;
}

static void stage_decls(struct tc *c, struct node *x)
{
	switch (x->kind) {
	case N_STRUCT: decl_struct(c, x); break;
	case N_ENUM: decl_enum(c, x); break;
	case N_TYPE_ALIAS:
		if (x->decl && !x->a) {
			alias_body(c, x->decl, x);
			type_expr_rules(c, x->b);
		}
		break;
	case N_REG:
		if (x->decl) {
			reg_declare(c, x->decl);
			type_expr_rules(c, x->b);
		}
		break;
	default: break;
	}
}

/* ---- stage 2: signatures ------------------------------------------------- */

int fn_is_c_export(const struct node *fn)
{
	return fn && fn->kind == N_FN && (fn->flags & NF_EXTERN) && (fn->flags & NF_PUB) && fn->c &&
	       fn->op != TOK_LBRACE;
}

int fn_is_c_callback(const struct node *fn)
{
	for (uint32_t i = 0; fn && fn->attrs && i < fn->attrs->n; i++)
		if (fn->attrs->list[i]->op == ATTR_C_CALLBACK + 1)
			return 1;
	return 0;
}

/* docs/cabi.md §2: what crosses extern "C". */
const char *c_repr_why(struct type *t, int ret, int field, char *buf, size_t n)
{
	switch (t->kind) {
	case TY_ERROR:
	case TY_BOOL:
		return NULL;
	case TY_UNIT:
	case TY_NEVER:
		return ret && !field ? NULL : "a value of it has no bytes";
	case TY_INT:
		if (t->flags & INT_VAR)
			return "a varint has no fixed size";
		if (t->flags & INT_ENDIAN)
			return "C has no integer of a stated byte order; pass the plain integer";
		if (t->flags & INT_FIXED)
			return "C has no fixed-point type; pass its integer";
		return NULL;
	case TY_FLOAT:
		return t->bits == 32 || (t->bits == 64 && target_is_host)
			? NULL : "only f32 crosses; Gyr has no f64 on a part";
	case TY_PTR:
		return c_repr_why(t->a, 0, 1, buf, n);
	case TY_REF: {
		struct type *tg = t->a;
		if (t->b)
			return "a relative link is an offset, not an address";
		if (t->name && strcmp(t->name, "ram"))
			return "a reference into another memory space is not a C pointer";
		if (tg->kind == TY_ARRAY && tg->sub == ARR_FROZEN) {   /* a slice: { data, len } */
			if (ret || field)
				return "a slice crosses as a { data, len } pair only as a parameter; "
				       "pass a pointer and a length";
			return c_repr_why(tg->a, 0, 1, buf, n);
		}
		if (tg->kind == TY_ARRAY && tg->sub != ARR_FIXED)
			return "an array that carries its length has Gyr's layout; pass a slice";
		return c_repr_why(tg, 0, 1, buf, n);
	}
	case TY_OPTION:
		if (t->a->kind == TY_REF && !t->a->b &&
		    !(t->a->a->kind == TY_ARRAY && t->a->a->sub != ARR_FIXED))
			return c_repr_why(t->a, 0, 1, buf, n);   /* ?&T: a pointer that may be null */
		return "an Option has Gyr's layout; only ?&T crosses, as a pointer that may be null";
	case TY_ARRAY:
		if (t->sub != ARR_FIXED || t->decl)
			return "an array that carries its length has Gyr's layout";
		if (!field)
			return "C passes no array by value; pass a reference to it";
		return c_repr_why(t->a, 0, 1, buf, n);
	case TY_STRUCT: {
		struct node *sn = struct_node(t);
		const char *l = sn && sn->kind == N_STRUCT && sn->b ? sn->b->name : NULL;
		if (t->kind == TY_STRUCT && is_pool(t))
			return "a Pool has Gyr's layout";
		if (!l || strcmp(l, "c")) {
			snprintf(buf, n, "struct %s has %s%s layout, not c", sn && sn->name ? sn->name : "?",
				 l ? l : "Gyr's", l ? "" : " own");
			return buf;
		}
		if (t->n)
			return "a generic struct has no one layout";
		if (sn->flags & NF_AFFINE)
			return "an affine value cannot be handed to code that the compiler does not check";
		/* a struct that reaches itself through a pointer (a list's next):
		 * what is being checked is checked once */
		static const struct type *open[32];
		static uint32_t nopen;
		for (uint32_t i = 0; i < nopen; i++)
			if (open[i] == t)
				return NULL;
		if (nopen == sizeof open / sizeof open[0])
			return "its fields nest more than 32 c structs deep";
		open[nopen++] = t;
		const char *w = NULL;
		for (uint32_t i = 0; i < sn->n && !w; i++) {
			struct type *ft = sn->list[i]->kind == N_FIELD ? field_type(t, sn->list[i]) : NULL;
			char sub[200];
			w = ft ? c_repr_why(ft, 0, 1, sub, sizeof sub) : NULL;
			if (w) {
				char keep[200];   /* w may be buf itself, one level down */
				snprintf(keep, sizeof keep, "%s", w);
				snprintf(buf, n, "field '%s' of struct %s has type %s: %s", sn->list[i]->name,
					 sn->name, tys(ft), keep);
				w = buf;
			}
		}
		nopen--;
		return w;
	}
	case TY_FN:
		if (field)
			return "a function pointer is passed as a parameter, not stored";
		if (t->sub & FN_ASYNC)
			return "C calls no async function";
		for (uint32_t i = 0; i < t->n; i++) {
			const char *w = c_repr_why(t->list[i], 0, 0, buf, n);
			if (w)
				return w;
		}
		return t->a ? c_repr_why(t->a, 1, 0, buf, n) : NULL;
	case TY_ENUM:
		return "an enum has Gyr's layout, and a C enum's size is the compiler's choice; pass "
		       "its integer";
	case TY_RESULT:
		return "a Result has Gyr's layout";
	case TY_TUPLE:
		return "a tuple has Gyr's layout; pass a c-layout struct";
	case TY_UNITQ:
		return "a unit quantity is Gyr's; pass its integer";
	case TY_GENERIC:
		return "a generic type has no one layout";
	case TY_OPAQUE:
		return !strcmp(t->name, "Str") ? "a Str is Gyr's view; pass a slice of its bytes"
					       : "it has Gyr's layout";
	default:
		return "it has Gyr's layout";
	}
}

/* An extern "C" function or a #[c_callback] one (docs/cabi.md §1, §6),
 * or an exported one (docs/export.md §1; callback 2): every type of its
 * signature must cross, and each that does not is reported where it is
 * written, with the type named. */
static void c_signature(struct node *x, struct type *sig, int callback)
{
	char buf[400];
	const char *what = callback == 2 ? "pub extern \"C\" fn" : callback ? "#[c_callback] fn"
		: "extern \"C\" fn";
	if (x->a && x->a->n)
		error_at(x->a->sp, "%s %s is generic; C sees one function", what, x->name);
	if (sig->kind != TY_FN)
		return;
	for (uint32_t i = 0; i < x->n && i < sig->n; i++) {
		struct node *prm = x->list[i];
		if (prm->flags & NF_SELF) {
			error_at(prm->sp, "%s %s takes self; C has no methods", what, x->name);
			continue;
		}
		if (prm->b)
			error_at(prm->b->sp, "parameter '%s' of %s %s has a default; C passes every "
				 "argument", prm->name, what, x->name);
		struct type *t = sig->list[i];
		if (callback && t->kind == TY_FN) {
			error_at(prm->a->sp, "parameter '%s' of %s %s is a function pointer, which Gyr "
				 "cannot call", prm->name, what, x->name);
			continue;
		}
		const char *w = c_repr_why(t, 0, 0, buf, sizeof buf);
		if (w)
			error_at(prm->a ? prm->a->sp : prm->sp, "parameter '%s' of %s %s has type %s, which "
				 "has no C representation: %s", prm->name, what, x->name, tys(t), w);
	}
	if (x->n > 64)
		error_at(x->nsp, "%s %s has more than 64 parameters", what, x->name);
	const char *w = sig->a->kind == TY_FN ? "a function pointer cannot be a result"
					      : c_repr_why(sig->a, 1, 0, buf, sizeof buf);
	if (w)
		error_at(x->b ? x->b->sp : x->nsp, "%s %s returns %s, which has no C representation: %s",
			 what, x->name, tys(sig->a), w);
}

/* #[link_name("sym")] on an extern "C" function or its block (docs/cabi.md
 * §4.1): the C symbol the function is bound to, a C identifier, so that
 * several Gyr signatures can name one C function (objc_msgSend, called
 * with each method's real type). */
static void link_name_attr(struct node *x, struct node *a)
{
	const struct node *v = a->n == 1 ? a->list[0] : NULL;
	int ok = v && v->kind == N_STRING;
	if (ok) {
		const struct source_file *sf = diag_file(v->sp.file);
		const char *t = sf->text + v->sp.start, *e = sf->text + v->sp.end;
		ok = e - t >= 3 && t[0] == '"' && e[-1] == '"' && !(t[1] >= '0' && t[1] <= '9') && e - t < 120;
		for (const char *q = t + 1; ok && q < e - 1; q++)
			ok = (*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') ||
			     *q == '_';
	}
	if (!(x->flags & NF_EXTERN) || x->kind != N_FN || x->c)
		error_at(a->nsp, "#[link_name] belongs on an extern \"C\" function or block: it names "
			 "the C symbol the function is bound to");
	else if (!ok)
		error_at(a->nsp, "#[link_name] takes the C symbol, a C identifier in a string: "
			 "#[link_name(\"objc_msgSend\")]");
}

/* #[stack_bound(N)] on an extern "C" function or its block (docs/cabi.md
 * §7): the bytes of stack gyr stack assumes its calls use; #[c_leaf]
 * there: its C code calls no #[c_callback] fn. */
static void stack_bound_attr(struct node *x)
{
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++) {
		struct node *a = x->attrs->list[i];
		uint64_t v;
		if (a->op == ATTR_C_LEAF + 1) {
			if (!(x->flags & NF_EXTERN) || x->kind != N_FN || x->c || a->n != 0)
				error_at(a->nsp, "#[c_leaf] belongs on an extern \"C\" function or block, "
					 "without arguments: it says the C code calls no #[c_callback] fn");
			continue;
		}
		if (a->op == ATTR_LINK_NAME + 1) {
			link_name_attr(x, a);
			continue;
		}
		if (a->op == ATTR_LINK + 1) {
			/* #[link("NAME")]: the shared library of [c] shared the
			 * function is imported from (docs/cabi.md §1.1) */
			if (!(x->flags & NF_EXTERN) || x->kind != N_FN || x->c)
				error_at(a->nsp, "#[link] belongs on an extern \"C\" function or block: it "
					 "names the shared library the C function is imported from");
			else if (a->n != 1 || a->list[0]->kind != N_STRING ||
				 a->list[0]->sp.end - a->list[0]->sp.start < 3)
				error_at(a->nsp, "#[link] takes the name of a library of [c] shared: "
					 "#[link(\"user32\")]");
			continue;
		}
		if (a->op != ATTR_STACK_BOUND + 1)
			continue;
		if (!(x->flags & NF_EXTERN) || x->kind != N_FN || x->c)
			error_at(a->nsp, "#[stack_bound] belongs on an extern \"C\" function or block: it "
				 "says how much stack the C code uses");
		else if (a->n != 1 || a->list[0]->kind != N_INT || int_literal(a->list[0], &v) != 0 ||
			 v > (1u << 30))
			error_at(a->nsp, "#[stack_bound] takes the bytes of stack the C function may use: "
				 "#[stack_bound(256)]");
	}
}

static struct type *fn_sig(struct tc *c, struct node *x)
{
	struct type *ps[64];
	uint32_t n = x->n < 64 ? x->n : 64;
	int saved_c_ok = c->c_ok;
	if ((x->flags & NF_EXTERN) || fn_is_c_callback(x))
		c->c_ok = 1;
	for (uint32_t i = 0; i < n; i++) {
		struct node *prm = x->list[i];
		struct type *t;
		if (prm->flags & NF_SELF)
			t = t_error;  /* trait receivers: Self is per implementer */
		else
			t = ty_expr(c, prm->a);
		type_expr_rules(c, prm->a);
		prm->ty = t;
		if (prm->decl) {
			prm->decl->ty = t;
			prm->decl->mut = (prm->flags & NF_VAR) != 0;
		}
		ps[i] = t;
	}
	struct type *ret = x->b ? ty_expr(c, x->b) : t_unit;
	type_expr_rules(c, x->b);
	c->c_ok = saved_c_ok;
	return t_fn(ps, n, ret, (x->flags & NF_ASYNC) != 0);
}

/* The type of a const or static: declared, or inferred from the value. */
static struct type *binding_type(struct tc *c, struct decl *d)
{
	struct node *x = d->node;
	if (x->b)
		return ty_expr(c, x->b);
	if (!x->c)
		return t_error;
	struct tc sub = *c;
	sub.mod = d->mod;
	sub.fn = NULL;
	sub.ret = NULL;
	sub.is_async = 0;
	sub.loop = NULL;
	struct type *t = check_init(&sub, x->c, NULL);
	/* `const XS = [1, 2]`: as for `let`, a constant of one literal widens
	 * at each use, an aggregate of them has no width to store */
	if (untyped_value(x->c, t, x->op == TOK_KW_STATIC ? "static" : "const",
			  x->a && x->a->kind == N_IDENT ? x->a->name : d->name, NULL))
		return t_error;
	return t;
}

struct type *decl_type(struct tc *c, struct decl *d)
{
	if (d->ty)
		return d->ty;
	if (d->busy) {
		error_at(d->sp, "the type of '%s' depends on itself; write it out", d->name);
		return d->ty = t_error;
	}
	struct module *saved = c->mod;
	c->mod = d->mod;
	d->busy = 1;
	struct type *t = t_error;
	switch (d->kind) {
	case DK_FN:
		t = fn_sig(c, d->node);
		break;
	case DK_CONST: case DK_STATIC:
		if (d->node && d->node->kind == N_BINDING)
			t = binding_type(c, d);
		break;
	case DK_REG:
		t = reg_declare(c, d);
		break;
	case DK_PROGRAM:
		t = t_program(d, PT_DECL, NULL, 0);
		break;
	case DK_SHADER:
		t = t_shader(d, SH_DECL);
		break;
	default:
		break;
	}
	d->busy = 0;
	c->mod = saved;
	return d->ty = t;
}

static void sig_binding(struct tc *c, struct node *x)
{
	struct decl *d = x->decl;
	const char *space = x->d ? x->d->name : NULL;
	/* a shared static's `in` names a region of the manifest, which the cores
	 * pass checks (docs/cores.md §3) */
	int shared = x->op == TOK_KW_STATIC && ((x->flags & NF_SHARED) || (x->b && x->b->kind == N_TY_SHARED));
	/* a static's `in R` may name a region of MEMORY instead, which
	 * power_check checks against the manifest (docs/power.md §4) */
	if (space && !shared && !known_space(space) && x->op != TOK_KW_STATIC)
		error_at(x->d->sp, "unknown memory space '%s'; expected flash, ram, eeprom or "
			 "mapped", space);
	if (x->op == TOK_KW_STATIC && (x->flags & NF_VAR) && space && !strcmp(space, "flash"))
		error_at(x->d->sp, "flash is read-only; a 'static var' cannot live in flash");
	if (x->op == TOK_KW_STATIC && !x->b)
		error_at(x->a->sp, "a static needs a type: write 'static %s: T = ...'",
			 x->a->kind == N_IDENT ? x->a->name : "x");
	if (d) {
		d->mut = x->op == TOK_KW_STATIC && (x->flags & NF_VAR);
		if (x->b) {
			d->ty = ty_expr(c, x->b);
			type_expr_rules(c, x->b);
		}
	}
}

static void stage_sigs(struct tc *c, struct node *x)
{
	switch (x->kind) {
	case N_FN:
		if (x->decl)
			decl_type(c, x->decl);
		else
			fn_sig(c, x);
		if ((x->flags & NF_EXTERN) && (x->flags & NF_ASYNC))
			error_at(x->nsp, "an extern function cannot be async");
		stack_bound_attr(x);
		if (x->flags & NF_EXTERN) {
			/* docs/cabi.md §1: the ABI is C's, and the function is C's */
			const struct source_file *sf = diag_file(x->aux.file);
			if (x->aux.end > x->aux.start &&   /* a bare extern fn is C's too */
			    (x->aux.end - x->aux.start != 3 || memcmp(sf->text + x->aux.start, "\"C\"", 3)))
				error_at(x->aux.end > x->aux.start ? x->aux : x->nsp, "extern function '%s' "
					 "names no ABI Gyr knows: write extern \"C\"", x->name);
			else if (x->c && !(x->flags & NF_PUB) && x->op != TOK_LBRACE)
				/* docs/export.md §1: a body is Gyr code C calls */
				error_at(x->nsp, "extern \"C\" fn %s has a body, so C calls it: write pub "
					 "extern \"C\" fn %s to export it, or drop extern \"C\" to keep it "
					 "Gyr's", x->name, x->name);
			else if (x->c && fn_is_c_callback(x))
				error_at(x->nsp, "pub extern \"C\" fn %s is exported: C can call it by name "
					 "already; drop #[c_callback]", x->name);
			else if (x->decl && x->decl->ty)
				c_signature(x, x->decl->ty, x->c ? 2 : 0);
		} else if (fn_is_c_callback(x)) {
			if (x->flags & NF_ASYNC)
				error_at(x->nsp, "#[c_callback] fn %s is async; C calls a function that "
					 "returns when it is done", x->name);
			else if (!x->c)
				error_at(x->nsp, "#[c_callback] fn %s has no body", x->name);
			else if (x->decl && x->decl->ty)
				c_signature(x, x->decl->ty, 1);
		}
		break;
	case N_TRAIT:
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_FN)
				x->list[i]->ty = fn_sig(c, x->list[i]);
		break;
	case N_BINDING:
		sig_binding(c, x);
		break;
	default:
		break;
	}
}

/* ---- stage 3: bodies ----------------------------------------------------- */

static int has_attr_kind(const struct node *x, int kind)
{
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++)
		if (x->attrs->list[i]->op == kind + 1)
			return 1;
	return 0;
}

/* A parameter's default is checked against its type, as an argument
 * would be (docs/exec.md §2). */
static void check_defaults(struct tc *c, struct node *x)
{
	struct type *ft = x->decl ? decl_type(c, x->decl) : x->ty;
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *prm = x->list[i];
		if (prm->kind != N_PARAM || !prm->b || prm->b->ty)   /* a call checked it first */
			continue;
		c->fn = NULL;
		c->ret = NULL;
		c->is_async = 0;
		check_init(c, prm->b, ft && ft->kind == TY_FN && i < ft->n ? ft->list[i] : NULL);
	}
}

/* Is fn x's last parameter written as a format call's buffer form, which a
 * program may declare (docs/fmt.md §9): a block, fn(&mut fmt.Writer), or a
 * fmt.Text<N>? The checker holds it to the types (check.c, format_tail). */
static int format_tail_written(const struct node *x)
{
	const struct node *t = x->n ? x->list[x->n - 1]->a : NULL;
	if (!t)
		return 0;
	if (t->kind == N_TY_FN)
		return 1;
	const struct node *n = t->kind == N_INST ? t->a : t;
	return n && (n->kind == N_IDENT || n->kind == N_MEMBER) && n->name &&
	       !strcmp(n->name, "Text");
}

static void stage_bodies(struct tc *c, struct node *x)
{
	switch (x->kind) {
	case N_FN:
		check_defaults(c, x);
		if (has_attr_kind(x, ATTR_INTRINSIC)) {
			/* A built-in of the standard library (docs/exec.md §2): its
			 * calls lower to an IR intrinsic. */
			if (x->c)
				error_at(x->nsp, "#[intrinsic] fn %s has a body; a built-in has none",
					 x->name);
			else if (!c->mod->std)
				error_at(x->nsp, "#[intrinsic] is for the standard library's built-ins; "
					 "fn %s is not in it", x->name);
		}
		if (has_attr_kind(x, ATTR_FORMAT) && !c->mod->std && !format_tail_written(x))
			error_at(x->nsp, "#[format] fn %s formats into its last parameter, which "
				 "outside the standard library is a fmt.Text<N> or a block on a "
				 "fmt.Writer (std.fmt's log levels take the deferred form)", x->name);
		if (x->c)
			check_fn_body(c, x);
		break;
	case N_TRAIT:
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_FN && x->list[i]->c)
				check_fn_body(c, x->list[i]);
		break;
	case N_BINDING:
		if (c->has_owned && x->decl && owns_arrays(x->decl->ty)) {
			error_at(x->sp, "an owner of growing arrays must be a local variable");
			break;
		}
		if (x->c && x->decl && x->b) {
			c->fn = NULL;
			c->ret = NULL;
			c->is_async = 0;
			check_init(c, x->c, x->decl->ty);
		} else if (x->decl) {
			decl_type(c, x->decl);
		}
		break;
	case N_REG:  /* the address, a u32: evaluated by the comptime interpreter */
		c->fn = NULL;
		c->ret = NULL;
		c->is_async = 0;
		if (x->a)
			check_init(c, x->a, t_uint_bits(32));
		break;
	case N_PROGRAM:
		c->fn = NULL;
		c->ret = NULL;
		c->is_async = 0;
		program_header(c, x);
		break;
	case N_SHADER:
		c->fn = NULL;
		c->ret = NULL;
		c->is_async = 0;
		shader_header(c, x);
		break;
	default:
		break;
	}
}

/* ---- layout queries ------------------------------------------------------ */

uint32_t type_fields(struct type *t, struct type **ft, uint32_t *offs, uint32_t max)
{
	struct type *all[MAX_FIELDS];
	uint32_t o[MAX_FIELDS], n, size, align;
	int var, pack = 0;
	if (t->kind == TY_TUPLE) {
		n = t->n < MAX_FIELDS ? t->n : MAX_FIELDS;
		memcpy(all, t->list, n * sizeof *all);
		pack = t->name != NULL;
	} else if (t->kind == TY_STRUCT) {
		const char *l = layout_name(struct_node(t));
		pack = layout_pack(l);
		n = struct_fields(t, all);
	} else {
		return 0;
	}
	if (lay_fields(all, n, pack, t->kind == TY_STRUCT, o, &size, &align, &var) != 0)
		return 0;
	if (t->kind == TY_TUPLE && t->offs)  /* a state struct's own offsets */
		memcpy(o, t->offs, n * sizeof *o);
	if (n > max)
		n = max;
	memcpy(ft, all, n * sizeof *ft);
	memcpy(offs, o, n * sizeof *offs);
	return n;
}

uint32_t type_variant(struct type *e, uint32_t k, int64_t *tag, uint32_t *tag_size,
		      uint32_t *payload_off, struct type **ft, uint32_t *offs, uint32_t max)
{
	struct node *en = struct_node(e);
	struct type *all[MAX_FIELDS];
	uint32_t o[MAX_FIELDS], palign = 1, n = 0;
	int64_t prev = -1;
	int vm = is_varenum(e);
	if (!en || k >= en->n)
		return 0;
	for (uint32_t i = 0; i < en->n; i++) {
		uint32_t s, a, m;
		int var;
		prev = variant_value(NULL, en->list[i], prev);
		m = variant_fields(e, en->list[i], all);
		lay_fields(all, m, vm, 1, o, &s, &a, &var);
		if (a > palign)
			palign = a;
		if (i == k) {
			*tag = prev;
			n = m < max ? m : max;
			memcpy(ft, all, n * sizeof *ft);
			memcpy(offs, o, n * sizeof *offs);
		}
	}
	*tag_size = vm ? 1 : enum_tag_size(e);
	*payload_off = vm ? 1 : align_up(*tag_size, palign);
	return n;
}

/* The variant an expression writes out: E.V { … }, E.V(…) or E.V of
 * the enum e (fixed or variable mode), or -1 (docs/enums.md §3). */
int written_variant(struct node *x, const struct type *e)
{
	while (x && x->kind == N_PAREN)
		x = x->a;
	if (!x || !e || e->kind != TY_ENUM)
		return -1;
	struct node *m = x->kind == N_STRUCT_LIT || x->kind == N_CALL ? x->a : x;
	struct decl *d = m && m->kind == N_MEMBER && !m->decl && m->a ? m->a->decl : NULL;
	while (d && d->kind == DK_IMPORT)
		d = d->target;
	if (!d || d->kind != DK_ENUM || d != e->decl)
		return -1;
	struct node *en = struct_node(e);
	for (uint32_t k = 0; en && k < en->n; k++)
		if (en->list[k]->name == m->name)
			return (int)k;
	return -1;
}

uint32_t type_variant_count(const struct type *e)
{
	struct node *en = struct_node(e);
	return en ? en->n : 0;
}

/* The bytes of variant k of E..: its tag and its payload, packed. */
uint32_t type_variant_size(struct type *e, uint32_t k)
{
	struct node *en = struct_node(e);
	struct type *ft[MAX_FIELDS];
	uint32_t s = 0, a;
	int var;
	if (!en || k >= en->n)
		return 1;
	uint32_t n = variant_fields(e, en->list[k], ft);
	if (lay_fields(ft, n, 1, 1, NULL, &s, &a, &var) != 0)
		return 1;
	return 1 + s;
}

/* ---- the variable mode ----------------------------------------------------- */

/* E.. stores its tag in one byte and every payload as its bytes
 * (docs/enums.md §2): each field needs a byte image, no link. */
static void varmode_check(struct varenum *ve)
{
	struct type *v = ve->t, *ft[MAX_FIELDS];
	struct node *e = struct_node(v);
	char buf[160];
	int64_t prev = -1;
	ve->checked = 1;
	for (uint32_t i = 0; e && i < e->n; i++) {
		struct node *var = e->list[i];
		prev = variant_value(NULL, var, prev);
		if (prev > 0xff) {
			error_at(ve->sp, "%s stores its tag in one byte, and %s.%s has the value %lld",
				 tys(v), e->name, var->name, (long long)prev);
			return;
		}
		uint32_t n = variant_fields(v, var, ft);
		for (uint32_t j = 0; j < n; j++) {
			struct type *f = ft[j];
			const char *why = NULL;
			if (f->kind == TY_REF && f->b)
				why = "a payload of the variable mode holds bytes, not links";
			else
				why = wire_why(f, 0, buf, sizeof buf);
			if (!why)
				continue;
			char fname[32];
			if (var->list[j]->kind == N_FIELD)
				snprintf(fname, sizeof fname, "'%s'", var->list[j]->name);
			else
				snprintf(fname, sizeof fname, "%u", j);
			error_at(ve->sp, "%s stores each payload as its bytes, and field %s of %s.%s (%s) "
				 "cannot be: %s", tys(v), fname, e->name, var->name, tys(f), why);
			return;
		}
	}
}

static void varmode_checks(void)
{
	for (uint32_t i = 0; i < nvarenums; i++)
		if (!varenums[i].checked)
			varmode_check(&varenums[i]);
}

/* --layout: E.. of a non-generic enum the program uses, after the enum. */
static void dump_varmode(FILE *out, struct node *x)
{
	for (uint32_t i = 0; i < nvarenums; i++) {
		struct type *v = varenums[i].t;
		if (v->decl != x->decl || v->n || type_layout(v) != 0)
			continue;
		uint32_t lo = UINT32_MAX;
		for (uint32_t k = 0; k < x->n; k++)
			if (type_variant_size(v, k) < lo)
				lo = type_variant_size(v, k);
		fprintf(out, "enum %s..: variable size %u to %u, align 1, tag 1\n", x->name, lo, v->size);
		int64_t prev = -1;
		for (uint32_t k = 0; k < x->n; k++) {
			prev = variant_value(NULL, x->list[k], prev);
			uint32_t vs = type_variant_size(v, k);
			fprintf(out, "  %3lld  %s: %u byte%s\n", (long long)prev, x->list[k]->name, vs,
				vs == 1 ? "" : "s");
		}
	}
}

/* ---- dump ---------------------------------------------------------------- */

static void dump_item(FILE *out, struct node *x)
{
	struct type *ft[MAX_FIELDS];
	uint32_t offs[MAX_FIELDS];
	if ((x->kind != N_STRUCT && x->kind != N_ENUM) || !x->decl || (x->a && x->a->n))
		return;
	struct type *t = self_type(x);
	if (type_layout(t) != 0)
		return;
	const char *l = layout_name(x);
	fprintf(out, "%s %s", x->kind == N_STRUCT ? "struct" : "enum", x->name);
	if (l)
		fprintf(out, " %s%s", l, !strcmp(l, "gpu") ? " (std430)" : "");
	if (t->varsize)
		fprintf(out, ": variable size, align %u", t->align);
	else
		fprintf(out, ": size %u, align %u", t->size, t->align);
	if (x->kind == N_ENUM)
		fprintf(out, ", tag %u", enum_tag_size(t));
	fputc('\n', out);
	if (x->kind == N_STRUCT) {
		uint32_t n = struct_fields(t, ft), s, a;
		int var;
		int pack = layout_pack(l);
		lay_fields(ft, n, pack, 1, offs, &s, &a, &var);
		for (uint32_t i = 0; i < n; i++) {
			if (offs[i] == UINT32_MAX)
				fprintf(out, "    ?  %s: %s\n", x->list[i]->name, tys(ft[i]));
			else
				fprintf(out, "  %3u  %s: %s\n", offs[i], x->list[i]->name, tys(ft[i]));
		}
	} else {
		int64_t prev = -1;
		for (uint32_t i = 0; i < x->n; i++) {
			struct node *v = x->list[i];
			uint32_t n = variant_fields(t, v, ft), s, a;
			int var;
			prev = variant_value(NULL, v, prev);
			lay_fields(ft, n, 0, 1, NULL, &s, &a, &var);
			fprintf(out, "  %3lld  %s", (long long)prev, v->name);
			if (n)
				fprintf(out, var ? ": payload variable" : ": payload %u", s);
			fputc('\n', out);
		}
		dump_varmode(out, x);
	}
}

/* ---- driver -------------------------------------------------------------- */

int types_check(struct program *p, int dump, FILE *out)
{
	struct tc c = {.p = p, .underscore = intern_cstr(&p->names, "_")};
	int before = diag_error_count();
	init_types(p);
	nvarenums = 0;
	c.inst_tail = &c.insts;
	reflect_begin(p);
	each_item(&c, decl_field_types);
	tab.has_owned = c.has_owned;
	each_item(&c, stage_decls);
	varmode_checks();
	if (diag_error_count() == before) {
		each_item(&c, stage_sigs);
		varmode_checks();
		if (diag_error_count() == before) {
			each_item(&c, stage_bodies);
			reflect_finish(&c);
			varmode_checks();
		}
	}
	if (dump && diag_error_count() == before) {
		/* the program's own items: a target's manifest and HAL are std's */
		for (uint32_t i = 0; i < p->nmods; i++)
			for (uint32_t j = 0; !p->mods[i]->std && j < p->mods[i]->nfiles; j++) {
				struct node *root = p->mods[i]->files[j].root;
				for (uint32_t k = 0; k < root->n; k++)
					dump_item(out, root->list[k]);
			}
	}
	return diag_error_count() - before;
}

int types_recheck_fn(struct program *p, struct node *old, struct node *fn)
{
	if (!t_error || names != &p->names || p->logs || old->kind != N_FN || fn->kind != N_FN ||
	    !old->decl || !old->decl->ty || old->decl->ty->kind != TY_FN || old->decl->ty->a == t_type ||
	    old->a || fn->a || !old->c || !fn->c || old->name != fn->name || old->flags != fn->flags)
		return 0;
	if (!program_resolve_fn(p, old, fn) || diag_error_count() || diag_warning_count())
		return 0;
	struct tc c = {.p = p, .mod = old->decl->mod, .underscore = intern_cstr(&p->names, "_"),
		       .has_owned = tab.has_owned};
	c.inst_tail = &c.insts;
	uint32_t nvar = nvarenums, ncpu = p->ncpu_req;
	int fmt = p->format_used;
	/* Fill the new parameter declarations and verify the signature still
	 * denotes exactly the type that the callers were checked against. */
	if (fn_sig(&c, fn) != old->decl->ty || diag_error_count())
		return 0;
	stage_bodies(&c, fn);
	/* A new reflection copy, log site or other program-wide fact requires
	 * the whole-program passes. The caller drops this program on failure. */
	return !diag_error_count() && !diag_warning_count() && !c.insts && !p->logs &&
	       nvar == nvarenums && ncpu == p->ncpu_req && fmt == p->format_used;
}
