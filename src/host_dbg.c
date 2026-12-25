/* The DWARF of a host image, its dSYM bundle and gyr debug's printers
 * (Phase 4, task 85): the specification is docs/debug.md §14. */

#define _POSIX_C_SOURCE 200809L

#include "host_dbg.h"

#include "diag.h"
#include "ir.h"
#include "macho.h"
#include "types.h"
#include "types_impl.h"

#include <errno.h>
#include <inttypes.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* DWARF expression operators (DWARF 5 §2.5) the locations use. */
#define OP_deref       0x06u
#define OP_const8u     0x0eu
#define OP_plus_uconst 0x23u
#define OP_reg0        0x50u
#define OP_breg0       0x70u
#define OP_regx        0x90u
#define OP_fbreg       0x91u
#define OP_bregx       0x92u
#define OP_piece       0x93u

/* Limits (docs/debug.md §14.6). */
#define HDBG_MAX_DEPTH 48    /* a type nested deeper is described as bytes */
#define HDBG_MAX_FNS   8192  /* function declarations of the program's sources */
#define HDBG_MAX_NEST  8     /* awaited machines inside one another */

struct tmap {
	const struct type *t;
	uint32_t id;
};

struct fnode {   /* a function's declaration: its name's place and its whole span */
	uint32_t file, nstart;
	const struct node *fn;
};

struct hd {
	arena *a;
	struct dwarf64_builder b;
	const struct a64_image *img;
	const struct ir_program *ir;
	int x86;
	struct tmap *map;   /* open addressing, doubled when half full */
	uint32_t cap, n;
	struct fnode *fns;
	uint32_t nfns;
	uint32_t *abs_node;   /* per fns entry: its abstract subprogram + 1 (0: none yet) */
	uint32_t depth;
	uint32_t byte_ty;   /* u8 as a character (its arrays print as text) + 1 */
};

/* ---- expressions ---------------------------------------------------------------- */

struct expr {
	uint8_t b[64];
	uint32_t n;
};

static void ex_u8(struct expr *e, uint32_t v)
{
	if (e->n < sizeof e->b)
		e->b[e->n++] = (uint8_t)v;
}

static void ex_uleb(struct expr *e, uint64_t v)
{
	do {
		uint8_t c = v & 0x7f;
		v >>= 7;
		ex_u8(e, v ? c | 0x80u : c);
	} while (v);
}

static void ex_sleb(struct expr *e, int64_t v)
{
	for (;;) {
		uint8_t c = v & 0x7f;
		v >>= 7;   /* arithmetic on the targets gyr builds on */
		int done = (v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40));
		ex_u8(e, done ? c : c | 0x80u);
		if (done)
			return;
	}
}

static void ex_reg(struct expr *e, uint32_t r)
{
	if (r < 32u) {
		ex_u8(e, OP_reg0 + r);
	} else {
		ex_u8(e, OP_regx);
		ex_uleb(e, r);
	}
}

static void ex_breg(struct expr *e, uint32_t r, int64_t off)
{
	if (r < 32u) {
		ex_u8(e, OP_breg0 + r);
	} else {
		ex_u8(e, OP_bregx);
		ex_uleb(e, r);
	}
	ex_sleb(e, off);
}

/* The location of a value l holds (a register, a pair, a frame slot). */
static int ex_value(struct expr *e, const struct host_loc *l)
{
	if (l->kind == HOST_LOC_REG && l->n == 2) {
		ex_reg(e, l->r[0]);
		ex_u8(e, OP_piece);
		ex_uleb(e, 8);
		ex_reg(e, l->r[1]);
		ex_u8(e, OP_piece);
		ex_uleb(e, 8);
	} else if (l->kind == HOST_LOC_REG) {
		ex_reg(e, l->r[0]);
	} else if (l->kind == HOST_LOC_FRAME) {
		ex_u8(e, OP_fbreg);
		ex_sleb(e, l->off);
	} else {
		return -1;
	}
	return 0;
}

/* The location of the bytes at off from the address l holds. */
static int ex_through(struct expr *e, const struct host_loc *l, uint64_t off)
{
	if (l->kind == HOST_LOC_REG && l->n == 1) {
		ex_breg(e, l->r[0], (int64_t)off);
		return 0;
	}
	if (l->kind != HOST_LOC_FRAME)
		return -1;
	ex_u8(e, OP_fbreg);
	ex_sleb(e, l->off);
	ex_u8(e, OP_deref);
	if (off) {
		ex_u8(e, OP_plus_uconst);
		ex_uleb(e, off);
	}
	return 0;
}

/* ---- types ---------------------------------------------------------------------- */

static uint32_t ty(struct hd *H, struct type *t);

static const char *sdup(arena *a, const char *s)
{
	return arena_strndup(a, s, strlen(s));
}

static const char *tname(struct hd *H, const struct type *t)
{
	char buf[512];
	type_str(t, buf, sizeof buf);
	return sdup(H->a, buf);
}

static uint32_t hash_ptr(const void *p)
{
	uintptr_t v = (uintptr_t)p;
	v ^= v >> 17;
	v *= 0x9E3779B1u;
	return (uint32_t)(v ^ (v >> 13));
}

static uint32_t *map_slot(struct hd *H, const struct type *t)
{
	if ((H->n + 1) * 2 > H->cap) {
		uint32_t cap = H->cap ? H->cap * 2 : 256;
		struct tmap *m = arena_alloc(H->a, cap * sizeof *m);
		memset(m, 0, cap * sizeof *m);
		for (uint32_t i = 0; i < H->cap; i++)
			if (H->map[i].t) {
				uint32_t k = hash_ptr(H->map[i].t) & (cap - 1);
				while (m[k].t)
					k = (k + 1) & (cap - 1);
				m[k] = H->map[i];
			}
		H->map = m;
		H->cap = cap;
	}
	uint32_t k = hash_ptr(t) & (H->cap - 1);
	while (H->map[k].t && H->map[k].t != t)
		k = (k + 1) & (H->cap - 1);
	if (!H->map[k].t) {
		H->map[k].t = t;
		H->map[k].id = D64_NO_TYPE;
		H->n++;
	}
	return &H->map[k].id;
}

static uint32_t byte_type(struct hd *H)
{
	if (!H->byte_ty)
		H->byte_ty = dwarf64_type_named_base(&H->b, "u8", D64_ATE_UNSIGNED_CHAR, 1, 0, 0, 0) + 1;
	return H->byte_ty - 1;
}

/* Has t no bytes (a member of it is left out)? */
static int zero_size(struct type *t)
{
	return !t || t->kind == TY_UNIT || t->kind == TY_NEVER || (type_layout(t) == 0 && t->size == 0 && !t->varsize);
}

static uint32_t bytes_of(struct hd *H, const char *name, uint32_t size)
{
	return dwarf64_type_array(&H->b, name, byte_type(H), size);
}

static uint32_t usize(struct hd *H)
{
	return dwarf64_type_base(&H->b, D64_BASE_USIZE);
}

static uint32_t uint_of(struct hd *H, uint32_t size)
{
	return dwarf64_type_base(&H->b, size == 1 ? D64_BASE_U8 : size == 2 ? D64_BASE_U16
					: size == 4 ? D64_BASE_U32 : D64_BASE_U64);
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a > 1 ? (v + a - 1) / a * a : v;
}

/* A struct type made before its members, so that a member may reach it. */
static uint32_t struct_first(struct hd *H, struct type *t, uint32_t *slot)
{
	(void)slot;   /* registered in the map at once */
	uint32_t id = dwarf64_type_struct(&H->b, tname(H, t), t->size, NULL, 0);
	*map_slot(H, t) = id;
	return id;
}

static uint32_t ty_array(struct hd *H, struct type *t)
{
	if (is_seq(t)) {   /* a sequential array: its bytes (docs/enums.md §2) */
		if (t->sub == ARR_CAP && !t->decl) {
			uint32_t pre = cap_len_size(t->len);
			struct dwarf64_field f[2] = {{"len", uint_of(H, pre), 0},
						     {"bytes", bytes_of(H, NULL, t->len), pre}};
			return dwarf64_type_struct(&H->b, tname(H, t), t->size, f, 2);
		}
		return bytes_of(H, tname(H, t), 0);
	}
	uint32_t el = ty(H, t->a);
	if (t->a->varsize || t->decl || t->varsize)
		return dwarf64_type_array(&H->b, tname(H, t), el, 0);
	if (t->sub == ARR_FIXED)
		return dwarf64_type_array(&H->b, tname(H, t), el, t->len);
	/* [T; ..N]: its length, then its N items (types.c's layout) */
	uint32_t pre = cap_len_size(t->len);
	struct dwarf64_field f[2] = {
		{"len", uint_of(H, pre), 0},
		{"items", dwarf64_type_array(&H->b, NULL, el, t->len), align_up(pre, t->a->align)}};
	return dwarf64_type_struct(&H->b, tname(H, t), t->size, f, 2);
}

static uint32_t ty_ref(struct hd *H, struct type *t, uint32_t *slot)
{
	if (t->b) {   /* a relative link (docs/bytes.md §5) */
		if (t->flags & REF_GEN) {
			struct dwarf64_field f[2] = {{"slot", uint_of(H, 1), 0}, {"gen", uint_of(H, 1), 1}};
			return dwarf64_type_struct(&H->b, tname(H, t), 2, f, 2);
		}
		uint32_t w = t->b->size ? t->b->size : 1;
		uint32_t base = t->flags & REF_POOL
					? uint_of(H, w)
					: dwarf64_type_base(&H->b, w == 1 ? D64_BASE_I8 : D64_BASE_I16);
		return dwarf64_type_typedef(&H->b, tname(H, t), base);
	}
	struct type *tg = t->a;
	int fat = tg->kind == TY_ARRAY && tg->sub != ARR_FIXED && tg->sub != ARR_CAP;
	if (!fat)   /* a struct that reaches itself is in the map before its members */
		return dwarf64_type_ptr(&H->b, ty(H, tg));
	/* &[T]: the pointer and the length (two registers, A64C_PAIR) */
	uint32_t id = struct_first(H, t, slot);
	uint32_t el = is_seq(tg) ? byte_type(H)
				 : ty(H, tg->a);
	struct dwarf64_field f[2] = {{"ptr", dwarf64_type_ptr(&H->b, el), 0}, {"len", usize(H), 8}};
	dwarf64_type_set_fields(&H->b, id, f, 2);
	return id;
}

static uint32_t ty_struct(struct hd *H, struct type *t, uint32_t *slot)
{
	struct type *ft[256];
	uint32_t offs[256];
	uint32_t n = type_fields(t, ft, offs, 256);
	uint32_t id = struct_first(H, t, slot);
	struct dwarf64_field *f = arena_alloc(H->a, (n ? n : 1) * sizeof *f);
	struct node *s = struct_node(t);
	uint32_t k = 0, nf = 0;
	for (uint32_t i = 0; s && i < s->n && k < n; i++) {
		if (s->list[i]->kind != N_FIELD)
			continue;
		if (offs[k] != UINT32_MAX && !zero_size(ft[k]))
			f[nf++] = (struct dwarf64_field){s->list[i]->name, ty(H, ft[k]), offs[k]};
		k++;
	}
	dwarf64_type_set_fields(&H->b, id, f, nf);
	return id;
}

/* A fixed enum: its tag as an enumeration; with payloads, a struct of the
 * tag and a member per variant with one, overlapping at its payload's
 * offset (§14.2). */
static uint32_t ty_enum(struct hd *H, struct type *t, uint32_t *slot)
{
	struct node *e = struct_node(t);
	uint32_t nv = e ? e->n : 0;
	struct dwarf64_enumerator *items = arena_alloc(H->a, (nv ? nv : 1) * sizeof *items);
	struct type *ft[256];
	uint32_t offs[256];
	int payload = 0;
	uint32_t tag_size = 1;
	for (uint32_t i = 0; i < nv; i++) {
		int64_t tag = (int64_t)i;
		uint32_t po = 0;
		uint32_t n = type_variant(t, i, &tag, &tag_size, &po, ft, offs, 256);
		items[i] = (struct dwarf64_enumerator){e->list[i]->name, tag};
		payload |= n > 0;
	}
	char nm[600];
	snprintf(nm, sizeof nm, "%s%s", tname(H, t), payload ? ".tag" : "");
	uint32_t tg = dwarf64_type_enum(&H->b, sdup(H->a, nm), uint_of(H, tag_size), tag_size,
					items, nv);
	if (!payload)
		return tg;
	uint32_t id = struct_first(H, t, slot);
	struct dwarf64_field *f = arena_alloc(H->a, (nv + 1) * sizeof *f);
	uint32_t nf = 0;
	f[nf++] = (struct dwarf64_field){"tag", tg, 0};
	for (uint32_t i = 0; i < nv && !is_varenum(t); i++) {
		int64_t tag;
		uint32_t ts, po = 0;
		uint32_t n = type_variant(t, i, &tag, &ts, &po, ft, offs, 256);
		if (!n)
			continue;
		struct node *v = e->list[i];
		struct dwarf64_field *pf = arena_alloc(H->a, n * sizeof *pf);
		uint32_t size = 0;
		for (uint32_t j = 0; j < n; j++) {
			const char *fname = j < v->n && v->list[j]->kind == N_FIELD ? v->list[j]->name : NULL;
			char pos[16];
			snprintf(pos, sizeof pos, "_%u", j);
			pf[j] = (struct dwarf64_field){fname ? fname : sdup(H->a, pos), ty(H, ft[j]),
						       offs[j]};
			if (offs[j] != UINT32_MAX && type_layout(ft[j]) == 0 && offs[j] + ft[j]->size > size)
				size = offs[j] + ft[j]->size;
		}
		snprintf(nm, sizeof nm, "%s.%s", tname(H, t), v->name);
		uint32_t vt = dwarf64_type_struct(&H->b, sdup(H->a, nm), size, pf, n);
		f[nf++] = (struct dwarf64_field){v->name, vt, po};
	}
	dwarf64_type_set_fields(&H->b, id, f, nf);
	return id;
}

/* The machine whose state struct t is (a named tuple, docs/async.md §2). */
static const struct ir_state *state_of(const struct hd *H, const struct type *t)
{
	for (uint32_t i = 0; H->ir && i < H->ir->nstates; i++)
		if (H->ir->states[i]->ty == t)
			return H->ir->states[i];
	return NULL;
}

static uint32_t ty_tuple(struct hd *H, struct type *t, uint32_t *slot)
{
	const struct ir_state *m = t->name ? state_of(H, t) : NULL;
	uint32_t id = struct_first(H, t, slot);
	struct dwarf64_field *f;
	uint32_t nf = 0;
	if (m) {   /* a state struct: its fields by name, the task's locals among them */
		f = arena_alloc(H->a, (m->nf ? m->nf : 1) * sizeof *f);
		for (uint32_t i = 0; i < m->nf; i++)
			f[nf++] = (struct dwarf64_field){m->f[i].name, ty(H, m->f[i].ty), m->f[i].off};
	} else {
		struct type *ft[256];
		uint32_t offs[256];
		uint32_t n = type_fields(t, ft, offs, 256);
		f = arena_alloc(H->a, (n ? n : 1) * sizeof *f);
		for (uint32_t i = 0; i < n; i++) {
			const char *nm = type_is_busy(t) ? busy_field_name(t, i) : NULL;
			char pos[16];
			snprintf(pos, sizeof pos, "_%u", i);
			if (offs[i] != UINT32_MAX)
				f[nf++] = (struct dwarf64_field){nm ? nm : sdup(H->a, pos), ty(H, ft[i]),
								 offs[i]};
		}
	}
	dwarf64_type_set_fields(&H->b, id, f, nf);
	return id;
}

static uint32_t ty_bits(struct hd *H, struct type *t)
{
	struct node *x = t->node;
	uint32_t n = x ? x->n : 0;
	struct dwarf64_bitfield *f = arena_alloc(H->a, (n ? n : 1) * sizeof *f);
	uint32_t lsb = 0, nf = 0;
	for (uint32_t i = 0; i < n; i++) {
		uint64_t w = 1;
		struct node *wx = x->list[i]->a;
		if (wx && wx->kind == N_INT)
			int_literal(wx, &w);
		if (strcmp(x->list[i]->name, "_"))   /* reserved bits have no member */
			f[nf++] = (struct dwarf64_bitfield){x->list[i]->name, lsb, (uint32_t)w};
		lsb += (uint32_t)w;
	}
	uint32_t base = ty(H, t->a);
	return dwarf64_type_bits(&H->b, tname(H, t), t->a->size, base, f, nf);
}

static uint32_t ty_opaque(struct hd *H, struct type *t, uint32_t *slot)
{
	if (!strcmp(t->name, "Atomic") && t->n >= 1)
		return dwarf64_type_typedef(&H->b, tname(H, t), ty(H, t->list[0]));
	if (!strcmp(t->name, "Pool") && t->n >= 2 && t->list[1]->kind == TY_VALUE &&
	    type_layout(t->list[0]) == 0) {
		/* the slots, the generations (gen), the length (docs/bytes.md §5.1, §5.2) */
		uint32_t N = t->list[1]->len, es = t->list[0]->size;
		int gen = t->n >= 3;
		uint32_t id = struct_first(H, t, slot);
		struct dwarf64_field f[3];
		uint32_t nf = 0;
		f[nf++] = (struct dwarf64_field){"slots", dwarf64_type_array(&H->b, NULL, ty(H, t->list[0]), N), 0};
		if (gen)
			f[nf++] = (struct dwarf64_field){"gen", bytes_of(H, NULL, N), N * es};
		f[nf++] = (struct dwarf64_field){"len", uint_of(H, N > 255 ? 2 : 1), N * es + (gen ? N : 0)};
		dwarf64_type_set_fields(&H->b, id, f, nf);
		return id;
	}
	return bytes_of(H, tname(H, t), t->size);
}

static uint32_t ty_kind(struct hd *H, struct type *t, uint32_t *slot)
{
	switch (t->kind) {
	case TY_BOOL:
		return dwarf64_type_base(&H->b, D64_BASE_BOOL);
	case TY_INT:
		if (t->flags & INT_VAR)   /* held as its value, a u32's range */
			return dwarf64_type_named_base(&H->b, "varint", D64_ATE_UNSIGNED, 4, 0, 0, 0);
		if (t->flags & INT_FIXED)   /* q<I,F>: signed, scaled by 2^-F */
			return dwarf64_type_named_base(&H->b, tname(H, t), D64_ATE_SIGNED_FIXED, t->size, 0,
						       1, -(int32_t)t->len);
		if (t->size == 1 && !(t->flags & (INT_SIGNED | INT_ENDIAN)))
			return byte_type(H);
		return dwarf64_type_named_base(&H->b, tname(H, t),
					       t->flags & INT_SIGNED ? D64_ATE_SIGNED
					       : t->size == 1	     ? D64_ATE_UNSIGNED_CHAR
								     : D64_ATE_UNSIGNED,
					       t->size, (t->flags & INT_ENDIAN) != 0, 0, 0);
	case TY_FLOAT:
		return dwarf64_type_base(&H->b, t->bits == 32 ? D64_BASE_F32 : D64_BASE_F64);
	case TY_UNITQ:
		return dwarf64_type_named_base(&H->b, tname(H, t), D64_ATE_UNSIGNED, t->size, 0, 0, 0);
	case TY_HANDLE:
		return dwarf64_type_named_base(&H->b, tname(H, t), D64_ATE_UNSIGNED, t->size ? t->size : 1,
					       0, 0, 0);
	case TY_ARRAY:
		return ty_array(H, t);
	case TY_REF:
		return ty_ref(H, t, slot);
	case TY_PTR:
		return dwarf64_type_ptr(&H->b, ty(H, t->a));
	case TY_OPTION:
		if (t->a->kind == TY_REF)   /* never null: 0 is None */
			return dwarf64_type_typedef(&H->b, tname(H, t), ty(H, t->a));
		{
			uint32_t id = struct_first(H, t, slot);
			struct dwarf64_field f[2] = {{"some", dwarf64_type_base(&H->b, D64_BASE_BOOL), 0},
						     {"value", ty(H, t->a), align_up(1, t->a->align)}};
			dwarf64_type_set_fields(&H->b, id, f, 2);
			return id;
		}
	case TY_RESULT: {
		uint32_t id = struct_first(H, t, slot);
		static const struct dwarf64_enumerator oe[2] = {{"Ok", 0}, {"Err", 1}};
		uint32_t al = t->a->align > t->b->align ? t->a->align : t->b->align;
		struct dwarf64_field f[3];
		uint32_t nf = 0;
		f[nf++] = (struct dwarf64_field){
			"tag", dwarf64_type_enum(&H->b, "Result.tag", uint_of(H, 1), 1, oe, 2), 0};
		if (!zero_size(t->a))
			f[nf++] = (struct dwarf64_field){"ok", ty(H, t->a), align_up(1, al)};
		if (!zero_size(t->b))
			f[nf++] = (struct dwarf64_field){"err", ty(H, t->b), align_up(1, al)};
		dwarf64_type_set_fields(&H->b, id, f, nf);
		return id;
	}
	case TY_TUPLE:
		return ty_tuple(H, t, slot);
	case TY_STRUCT:
		return ty_struct(H, t, slot);
	case TY_ENUM:
		return ty_enum(H, t, slot);
	case TY_BITS:
		return ty_bits(H, t);
	case TY_SIMD:
		return dwarf64_type_array(&H->b, tname(H, t), ty(H, t->a), t->len);
	case TY_RANGE: {
		uint32_t id = struct_first(H, t, slot);
		uint32_t a = ty(H, t->a);
		struct dwarf64_field f[2] = {{"start", a, 0}, {"end", a, t->a->size}};
		dwarf64_type_set_fields(&H->b, id, f, 2);
		return id;
	}
	case TY_FN:   /* a function value: its address */
		return dwarf64_type_typedef(&H->b, tname(H, t), dwarf64_type_ptr(&H->b, D64_NO_TYPE));
	case TY_OPAQUE:
		return ty_opaque(H, t, slot);
	case TY_FUTURE:
		return bytes_of(H, tname(H, t), t->size);
	default:   /* (), never, a generic, a type, an error: no bytes */
		return dwarf64_type_base(&H->b, D64_BASE_VOID);
	}
}

static uint32_t ty(struct hd *H, struct type *t)
{
	if (!t)
		return dwarf64_type_base(&H->b, D64_BASE_VOID);
	uint32_t *slot = map_slot(H, t);
	if (*slot != D64_NO_TYPE)
		return *slot;
	if (type_layout(t) != 0 && t->kind != TY_ARRAY && t->kind != TY_ENUM)
		return *map_slot(H, t) = dwarf64_type_base(&H->b, D64_BASE_VOID);
	if (H->depth >= HDBG_MAX_DEPTH)
		return bytes_of(H, tname(H, t), t->size);
	H->depth++;
	uint32_t tmp = D64_NO_TYPE;
	uint32_t id = ty_kind(H, t, &tmp);
	H->depth--;
	*map_slot(H, t) = id;   /* the map may have grown */
	return id;
}

/* ---- function declarations and the await chain --------------------------------------- */

static void collect_fns(struct hd *H)
{
	const struct program *p = H->ir ? H->ir->p : NULL;
	H->fns = arena_alloc(H->a, HDBG_MAX_FNS * sizeof *H->fns);
	for (uint32_t m = 0; p && m < p->nmods; m++)
		for (uint32_t f = 0; f < p->mods[m]->nfiles; f++) {
			const struct node *root = p->mods[m]->files[f].root;
			for (uint32_t i = 0; root && i < root->n; i++) {
				const struct node *x = root->list[i];
				/* items, and the functions one level inside them */
				for (uint32_t j = 0; j <= (x->kind == N_FN ? 0 : x->n); j++) {
					const struct node *y = x->kind == N_FN ? x : j ? x->list[j - 1] : NULL;
					if (!y || y->kind != N_FN || H->nfns >= HDBG_MAX_FNS)
						continue;
					H->fns[H->nfns++] = (struct fnode){y->nsp.file, y->nsp.start, y};
				}
			}
		}
	H->abs_node = arena_alloc(H->a, (H->nfns + 1) * sizeof *H->abs_node);
	memset(H->abs_node, 0, (H->nfns + 1) * sizeof *H->abs_node);
}

/* The declaration whose name is at sp (an async fn's poll keeps its span). */
static int fn_at(const struct hd *H, span sp)
{
	for (uint32_t i = 0; i < H->nfns; i++)
		if (H->fns[i].file == sp.file && H->fns[i].nstart == sp.start)
			return (int)i;
	return -1;
}

/* A source's path with its "dir/.." pairs and "." parts taken out (std's
 * files are found beside gyr, as "BIN/../std/…"), so that the DWARF names
 * a file one way wherever gyr lies. */
static uint32_t file_of(struct hd *H, uint32_t file)
{
	const struct source_file *sf = diag_file(file);
	const char *p = sf ? sf->name : "?";
	size_t n = strlen(p);
	char *out = arena_alloc(H->a, n + 1);
	size_t o = 0;
	for (size_t i = 0; i < n;) {
		size_t j = i;
		while (j < n && p[j] != '/')
			j++;
		size_t len = j - i;
		if (len == 1 && p[i] == '.' && o) {
			/* "." inside the path: nothing */
		} else if (len == 2 && p[i] == '.' && p[i + 1] == '.' && o && !(o >= 2 && out[o - 1] == '.' &&
			   out[o - 2] == '.' && (o == 2 || out[o - 3] == '/'))) {
			size_t k = o;   /* drop the last part */
			while (k > 0 && out[k - 1] != '/')
				k--;
			o = k > 1 ? k - 1 : k;
			if (o == 0 && p[0] == '/')
				o = 1;
		} else {
			if (o && out[o - 1] != '/')
				out[o++] = '/';
			memcpy(out + o, p + i, len);
			o += len;
		}
		i = j + 1;
		if (j < n && i == 1 && !o)   /* an absolute path */
			out[o++] = '/';
	}
	out[o] = 0;
	return dwarf64_add_file(&H->b, o ? out : p);
}

static uint32_t abstract_of(struct hd *H, int k, const char *name)
{
	if (H->abs_node[k])
		return H->abs_node[k] - 1;
	uint32_t line = 0, col = 0;
	diag_line_col(H->fns[k].file, H->fns[k].nstart, &line, &col);
	uint32_t id = dwarf64_add_abstract_subprogram(&H->b, name, file_of(H, H->fns[k].file), line, col,
						      D64_NO_TYPE);
	H->abs_node[k] = id + 1;
	return id;
}

/* Is the line record r inside function declaration k? */
static int row_in(const struct hd *H, const struct host_line_rec *r, int k)
{
	const struct node *fn = H->fns[k].fn;
	if (r->file != fn->sp.file)
		return 0;
	uint32_t l0, c0, l1, c1;
	diag_line_col(fn->sp.file, fn->sp.start, &l0, &c0);
	diag_line_col(fn->sp.file, fn->sp.end, &l1, &c1);
	if (r->line < l0 || r->line > l1)
		return 0;
	return !(r->line == l0 && r->col < c0) && !(r->line == l1 && r->col >= c1);
}

/* Is a synthesized name (r12, s4, their ".N"): a temporary, not a local. */
static int temp_name(const char *s)
{
	if (!s || (s[0] != 'r' && s[0] != 's') || s[1] < '0' || s[1] > '9')
		return 0;
	for (s++; *s >= '0' && *s <= '9'; s++)
		;
	return *s == 0 || *s == '.';
}

/* Does a row belong to machine m's code: its own function or an awaited one's? */
static int row_of(const struct hd *H, const struct host_line_rec *r, const struct ir_state *m,
		  uint32_t depth)
{
	int k = fn_at(H, m->poll->sp);
	if (k >= 0 && row_in(H, r, k))
		return 1;
	for (uint32_t i = 0; i < m->nf && depth < HDBG_MAX_NEST; i++)
		if (m->f[i].kind == IRSF_NESTED && m->f[i].nested && row_of(H, r, m->f[i].nested, depth + 1))
			return 1;
	return 0;
}

/* Where a machine's state is: at the address a register or frame slot
 * holds (a poll's s), or at a fixed address (a task's one static slot). */
struct sbase {
	const struct host_loc *l;
	uint64_t addr;
};

static int sb_through(struct expr *e, const struct sbase *s, uint64_t off)
{
	if (s->l)
		return ex_through(e, s->l, off);
	ex_u8(e, OP_const8u);   /* not DW_OP_addr: lldb lists those as statics, not a block's */
	for (int i = 0; i < 8; i++)
		ex_u8(e, (uint8_t)((s->addr + off) >> (8 * i)));
	return 0;
}

/* The task's locals of machine m, through the state pointer s at base. */
static void state_vars(struct hd *H, uint32_t inl, const struct ir_state *m,
		       const struct sbase *s, uint32_t base)
{
	for (uint32_t i = 0; i < m->nf; i++) {
		const struct ir_state_field *f = &m->f[i];
		if ((f->kind != IRSF_PARAM && f->kind != IRSF_REG && f->kind != IRSF_SLOT) ||
		    temp_name(f->name))
			continue;
		struct expr e = {{0}, 0};
		if (sb_through(&e, s, base + f->off) != 0)
			continue;
		struct dwarf64_var v;
		memset(&v, 0, sizeof v);
		v.name = f->name;
		v.type_id = ty(H, f->ty);
		v.decl_file = D64_NO_FILE;
		v.is_param = f->kind == IRSF_PARAM;
		v.abstract_var = D64_NO_VAR;
		v.loc.kind = D64_LOC_EXPR;
		v.loc.expr = e.b;
		v.loc.nexpr = e.n;
		dwarf64_inline_add_var(&H->b, inl, &v);
	}
}

/* The awaited machines inside m whose code lies in [lo, hi) of the
 * function's rows: an inlined subroutine per run of their rows. */
static void nested_chain(struct hd *H, uint32_t sub, uint32_t parent, const struct ir_state *m,
			 const struct sbase *s, uint32_t base, const struct host_line_rec *rows,
			 uint32_t nrows, uint64_t lo, uint64_t hi, uint32_t depth)
{
	if (depth >= HDBG_MAX_NEST || !nrows)
		return;
	/* each row to one awaited machine: the first whose own function holds
	 * it, else the first whose awaited ones do (two may share code) */
	int32_t *own = arena_alloc(H->a, nrows * sizeof *own);
	for (uint32_t r = 0; r < nrows; r++) {
		own[r] = -1;
		for (int pass = 0; pass < 2 && own[r] < 0; pass++)
			for (uint32_t i = 0; i < m->nf && own[r] < 0; i++) {
				const struct ir_state_field *f = &m->f[i];
				if (f->kind != IRSF_NESTED || !f->nested || !f->nested->poll ||
				    rows[r].vaddr < lo || rows[r].vaddr >= hi)
					continue;
				int k = fn_at(H, f->nested->poll->sp);
				if (pass ? row_of(H, &rows[r], f->nested, 0) : k >= 0 && row_in(H, &rows[r], k))
					own[r] = (int32_t)i;
			}
	}
	for (uint32_t i = 0; i < m->nf; i++) {
		const struct ir_state_field *f = &m->f[i];
		if (f->kind != IRSF_NESTED || !f->nested || !f->nested->poll)
			continue;
		int k = fn_at(H, f->nested->poll->sp);
		if (k < 0)
			continue;
		for (uint32_t r = 0; r < nrows;) {
			if (own[r] != (int32_t)i) {
				r++;
				continue;
			}
			uint32_t e = r;
			while (e < nrows && own[e] == (int32_t)i)
				e++;
			uint64_t end = e < nrows && rows[e].vaddr < hi ? rows[e].vaddr : hi;
			/* the call site: the awaiting code's row before the run */
			const struct host_line_rec *cs = r > 0 && rows[r - 1].vaddr >= lo ? &rows[r - 1] : &rows[r];
			uint32_t ab = abstract_of(H, k, f->nested->name);
			uint32_t cf = file_of(H, cs->file);
			uint32_t inl = dwarf64_add_inlined(&H->b, sub, parent, ab, rows[r].vaddr, end, cf,
							   cs->line, cs->col);
			state_vars(H, inl, f->nested, s, base + f->off);
			nested_chain(H, sub, inl, f->nested, s, base + f->off, rows, nrows, rows[r].vaddr,
				     end, depth + 1);
			r = e;
		}
	}
}

/* ---- functions ------------------------------------------------------------------ */

static void add_var(struct hd *H, uint32_t sub, uint32_t inl, const char *name, struct type *t,
		    const struct expr *e, int param)
{
	struct dwarf64_var v;
	memset(&v, 0, sizeof v);
	v.name = name;
	v.type_id = ty(H, t);
	v.decl_file = D64_NO_FILE;
	v.is_param = (uint8_t)param;
	v.abstract_var = D64_NO_VAR;
	v.loc.kind = D64_LOC_EXPR;
	v.loc.expr = e->b;
	v.loc.nexpr = e->n;
	if (inl != D64_NO_SUB)
		dwarf64_inline_add_var(&H->b, inl, &v);
	else
		dwarf64_sub_add_var(&H->b, sub, &v);
}

/* Is local x of f (a register, or with slot set a slot) declared in
 * function declaration d: is its first write (its first address) there?
 * An inlined callee's locals are not the function's (§14.1). */
static int local_of(const struct hd *H, const struct ir_func *f, uint32_t x, int slot, int d)
{
	if (d < 0)
		return 1;
	const struct node *fn = H->fns[d].fn;
	span sp = {0, 0, 0};
	int found = 0;
	if (slot && f->slots[x].decl) {
		sp = f->slots[x].decl->sp;
		found = 1;
	}
	for (uint32_t b = 0; b < f->nblocks && !found; b++)
		for (uint32_t i = 0; i < f->blocks[b].n && !found; i++) {
			const struct ir_insn *in = &f->blocks[b].ins[i];
			if (slot ? in->op == IR_ADDR && in->k == x : in->dst == x) {
				sp = in->sp;
				found = 1;
			}
		}
	return found && sp.file == fn->sp.file && sp.start >= fn->sp.start && sp.start < fn->sp.end;
}

/* The named registers and slots of f: parameters (with params) and the
 * locals declared in declaration d (§14.1). */
static void fn_vars(struct hd *H, const struct host_func_rec *r, uint32_t sub, uint32_t inl,
		    uint32_t skip_reg, const struct ir_state *m, int d, int params)
{
	const struct ir_func *f = r->ir_fn;
	for (uint32_t k = f->sret ? 1u : 0u; k < f->nregs; k++) {
		const char *nm = f->regs[k].name;
		if (!nm || k == skip_reg || temp_name(nm))
			continue;
		if (k < f->nparams ? !params : !local_of(H, f, k, 0, d))
			continue;
		int dup = 0;   /* a local the state holds is shown from there */
		for (uint32_t i = 0; m && i < m->nf && !dup; i++)
			dup = !strcmp(m->f[i].name, nm);
		if (dup)
			continue;
		struct expr e = {{0}, 0};
		int byval = k < f->nparams && f->byval && f->byval[k];
		struct type *t = f->regs[k].ty;
		if (byval && t && t->kind == TY_REF) {   /* the register holds its address */
			if (ex_through(&e, &r->regs[k], 0) != 0)
				continue;
			t = t->a;
		} else if (ex_value(&e, &r->regs[k]) != 0) {
			continue;
		}
		add_var(H, sub, inl, nm, t, &e, k < f->nparams);
	}
	for (uint32_t k = 0; k < f->nslots; k++) {
		const char *nm = f->slots[k].name;
		if (!nm || temp_name(nm) || !local_of(H, f, k, 1, d))
			continue;
		struct expr e = {{0}, 0};
		ex_u8(&e, OP_fbreg);
		ex_sleb(&e, r->slots[k]);
		add_var(H, sub, inl, nm, f->slots[k].ty, &e, 0);
	}
}

/* A function another machine's poll went into (the executor's run loop
 * with async fn main's): each machine whose state pointer one of its
 * registers holds, an inlined subroutine per run of that machine's rows,
 * with the task's locals and its await chain (§14.1). */
static void polls_inlined(struct hd *H, const struct host_func_rec *r, uint32_t sub,
			  const struct host_line_rec *rows, uint32_t nrows)
{
	const struct ir_func *f = r->ir_fn;
	enum { MAXC = 16 };
	const struct ir_state *cm[MAXC];
	struct sbase sb[MAXC];
	uint32_t cs[MAXC];
	int ck[MAXC];
	uint32_t nc = 0;
	/* the tasks: one static slot is the state at its address; else the
	 * register of f that holds a pointer to it (an awaited machine is its
	 * task's, below it) */
	for (uint32_t i = 0; H->ir && i < H->ir->ntasks && nc < MAXC; i++) {
		const struct ir_task *tk = &H->ir->tasks[i];
		const struct ir_state *m = tk->m;
		int k = m && m->poll ? fn_at(H, m->poll->sp) : -1;
		if (k < 0)
			continue;
		const struct host_static_rec *st = NULL;
		for (uint32_t j = 0; tk->st && tk->slots == 1 && j < H->img->nstatics && !st; j++)
			if (!strcmp(H->img->statics[j].name, tk->st->name))
				st = &H->img->statics[j];
		uint32_t reg = UINT32_MAX;
		for (uint32_t x = 0; !st && x < f->nregs && reg == UINT32_MAX; x++) {
			const struct type *t = f->regs[x].ty;
			if (t && t->kind == TY_REF && t->a == m->ty && r->regs[x].kind != HOST_LOC_NONE)
				reg = x;
		}
		if (!st && reg == UINT32_MAX)
			continue;
		cm[nc] = m;
		sb[nc] = (struct sbase){st ? NULL : &r->regs[reg], st ? st->vaddr : 0};
		cs[nc] = reg;
		ck[nc++] = k;
	}
	if (!nc || !nrows)
		return;
	uint64_t lo = r->body > r->vaddr ? r->body : r->vaddr, hi = r->vaddr + r->size;
	int32_t *own = arena_alloc(H->a, nrows * sizeof *own);
	for (uint32_t i = 0; i < nrows; i++) {
		own[i] = -1;
		for (int pass = 0; pass < 2 && own[i] < 0; pass++)
			for (uint32_t c = 0; c < nc && own[i] < 0; c++)
				if (rows[i].vaddr >= lo && rows[i].vaddr < hi &&
				    (pass ? row_of(H, &rows[i], cm[c], 0) : row_in(H, &rows[i], ck[c])))
					own[i] = (int32_t)c;
	}
	for (uint32_t c = 0; c < nc; c++)
		for (uint32_t i = 0; i < nrows;) {
			if (own[i] != (int32_t)c) {
				i++;
				continue;
			}
			uint32_t e = i;
			while (e < nrows && own[e] == (int32_t)c)
				e++;
			uint64_t end = e < nrows && rows[e].vaddr < hi ? rows[e].vaddr : hi;
			const struct host_line_rec *site = i > 0 && rows[i - 1].vaddr >= lo ? &rows[i - 1] : &rows[i];
			uint32_t ab = abstract_of(H, ck[c], cm[c]->name);
			uint32_t cf = file_of(H, site->file);
			uint32_t inl = dwarf64_add_inlined(&H->b, sub, D64_NO_SUB, ab, rows[i].vaddr, end, cf,
							   site->line, site->col);
			state_vars(H, inl, cm[c], &sb[c], 0);
			fn_vars(H, r, sub, inl, cs[c], cm[c], ck[c], 0);
			nested_chain(H, sub, inl, cm[c], &sb[c], 0, rows, nrows, rows[i].vaddr, end, 0);
			i = e;
		}
}

static const struct ir_state *machine_of(const struct hd *H, const struct ir_func *f)
{
	for (uint32_t i = 0; H->ir && i < H->ir->nstates; i++)
		if (H->ir->states[i]->poll == f)
			return H->ir->states[i];
	return NULL;
}

static void one_fn(struct hd *H, const struct host_func_rec *r, const struct host_line_rec *rows,
		   uint32_t nrows)
{
	const struct ir_func *f = r->ir_fn;
	uint32_t file = D64_NO_FILE, line = 0, col = 0;
	if (f && diag_file(f->sp.file)) {
		file = file_of(H, f->sp.file);
		diag_line_col(f->sp.file, f->sp.start, &line, &col);
	}
	uint32_t ret = f && f->ret ? ty(H, f->ret) : D64_NO_TYPE;
	uint32_t sub = dwarf64_add_subprogram(&H->b, r->name, file, line, col, ret, 1, r->vaddr,
					      r->vaddr + r->size);
	if (!f || !r->regs)
		return;
	dwarf64_sub_set_frame_base(&H->b, sub, H->x86 ? 6u : 29u, -(int64_t)r->fb_off);
	const struct ir_state *m = machine_of(H, f);
	int k = m ? fn_at(H, f->sp) : -1;
	if (!m || k < 0 || !f->nregs) {
		fn_vars(H, r, sub, D64_NO_SUB, UINT32_MAX, NULL, f ? fn_at(H, f->sp) : -1, 1);
		if (f && f->nregs)
			polls_inlined(H, r, sub, rows, nrows);
		return;
	}
	/* a poll function: s, then the async fn inlined over its body with the
	 * task's locals, and the awaited machines inside it (§14.1) */
	struct expr e = {{0}, 0};
	if (ex_value(&e, &r->regs[0]) == 0)
		add_var(H, sub, D64_NO_SUB, "s", f->regs[0].ty, &e, 1);
	uint64_t lo = r->body > r->vaddr ? r->body : r->vaddr, hi = r->vaddr + r->size;
	uint32_t cl = 0, cc = 0;   /* called by the executor: the declaration as its site */
	diag_line_col(H->fns[k].file, H->fns[k].nstart, &cl, &cc);
	uint32_t ab = abstract_of(H, k, m->name);
	uint32_t cf = file_of(H, H->fns[k].file);
	uint32_t inl = dwarf64_add_inlined(&H->b, sub, D64_NO_SUB, ab, lo, hi, cf, cl, cc);
	struct sbase s0 = {&r->regs[0], 0};
	state_vars(H, inl, m, &s0, 0);
	fn_vars(H, r, sub, inl, 0, m, k, 0);
	nested_chain(H, sub, inl, m, &s0, 0, rows, nrows, lo, hi, 0);
}

int host_dbg_build(arena *a, const struct a64_image *img, const struct ir_program *ir, int x86,
		   struct dwarf64_bundle *out)
{
	struct hd H;
	memset(&H, 0, sizeof H);
	H.a = a;
	H.img = img;
	H.ir = ir;
	H.x86 = x86;
	char cwd[4096];
	if (!getcwd(cwd, sizeof cwd))
		snprintf(cwd, sizeof cwd, ".");
	/* the unit is named after the root module's first file */
	const struct source_file *root = diag_file(0);
	for (uint32_t m = 0; ir && ir->p && m < ir->p->nmods; m++)
		if (!strcmp(ir->p->mods[m]->name, "main") && ir->p->mods[m]->nfiles &&
		    ir->p->mods[m]->files[0].root)
			root = diag_file(ir->p->mods[m]->files[0].root->sp.file);
	dwarf64_init(&H.b, a, x86 ? D64_ARCH_X86_64 : D64_ARCH_AARCH64, "gyr", cwd,
		     root ? root->name : "main.gyr");
	collect_fns(&H);

	/* the line rows: each record to the next one, or to its function's end;
	 * the prologue has the function's line and ends at its body (§14.1) */
	struct dwarf64_line_row *rows =
		arena_alloc(a, (img->nlines + 2 * img->nfuncs + 1) * sizeof *rows);
	uint32_t nr = 0, li = 0;
	for (uint32_t i = 0; i < img->nfuncs; i++) {
		const struct host_func_rec *r = &img->funcs[i];
		uint64_t end = r->vaddr + r->size;
		uint32_t first = li;
		while (li < img->nlines && img->lines[li].vaddr < end)
			li++;
		uint32_t nfrows = li - first;
		if (!r->ir_fn || !diag_file(r->ir_fn->sp.file) || !r->size) {
			one_fn(&H, r, img->lines + first, nfrows);
			continue;
		}
		uint32_t fl, fc;
		diag_line_col(r->ir_fn->sp.file, r->ir_fn->sp.start, &fl, &fc);
		uint32_t ff = file_of(&H, r->ir_fn->sp.file);
		uint64_t body = r->body > r->vaddr && r->body < end ? r->body : r->vaddr;
		uint64_t first_row = nfrows ? img->lines[first].vaddr : end;
		if (first_row > r->vaddr)   /* the prologue */
			rows[nr++] = (struct dwarf64_line_row){r->vaddr, 0, ff, fl, fc, 0};
		int pe = 0;
		for (uint32_t k = first; k < li; k++) {
			const struct host_line_rec *l = &img->lines[k];
			if (l->vaddr < r->vaddr)
				continue;
			if (!pe && l->vaddr >= body && body > r->vaddr && l->vaddr > body) {
				/* the body starts inside the previous row: a row of its own */
				struct dwarf64_line_row pr = rows[nr - 1];
				rows[nr++] = (struct dwarf64_line_row){body, 0, pr.file, pr.line, pr.col,
								       D64_ROW_PROLOGUE_END};
				pe = 1;
			}
			uint8_t fl2 = !pe && l->vaddr == body && body > r->vaddr ? D64_ROW_PROLOGUE_END : 0;
			pe |= fl2 != 0;
			if (nr && rows[nr - 1].addr == l->vaddr)
				nr--;   /* two records at one address: the later one */
			rows[nr++] = (struct dwarf64_line_row){l->vaddr, 0, file_of(&H, l->file), l->line,
							       l->col, fl2};
		}
		for (uint32_t k = nr; k > 0 && rows[k - 1].addr >= r->vaddr; k--)
			rows[k - 1].size = (uint32_t)((k < nr ? rows[k].addr : end) - rows[k - 1].addr);
		one_fn(&H, r, img->lines + first, nfrows);
	}
	dwarf64_add_line_rows(&H.b, rows, nr);

	/* the statics, by their IR names */
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct host_static_rec *s = &img->statics[i];
		const struct ir_static *st = NULL;
		for (uint32_t k = 0; ir && k < ir->nstatics && !st; k++)
			if (ir->statics[k]->name && !strcmp(ir->statics[k]->name, s->name))
				st = ir->statics[k];
		if (st && st->decl)   /* string literals and the runtime's have none */
			dwarf64_add_global(&H.b, s->name, ty(&H, st->ty), s->vaddr);
	}
	if (dwarf64_encode(&H.b, out) != 0) {
		error_plain("debug: the DWARF of the image could not be encoded (docs/targets.md)");
		return -1;
	}
	return 0;
}

int host_dbg_elf(arena *a, const struct a64_image *img, const struct ir_program *ir, int x86,
		 struct elf64_extra_sect **sects, uint32_t *n)
{
	struct dwarf64_bundle bd;
	*n = 0;
	*sects = NULL;
	if (host_dbg_build(a, img, ir, x86, &bd) != 0)
		return -1;
	*sects = arena_alloc(a, D64_MAX_SECTS * sizeof **sects);
	*n = dwarf64_fill_elf64_sects(&bd, *sects, D64_MAX_SECTS);
	return 0;
}

/* ---- the dSYM bundle (§14.3) ------------------------------------------------------- */

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t rd64(const uint8_t *p)
{
	return rd32(p) | (uint64_t)rd32(p + 4) << 32;
}

static void wr32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = (uint8_t)(v >> (8 * i));
}

static void wr64(uint8_t *p, uint64_t v)
{
	wr32(p, (uint32_t)v);
	wr32(p + 4, (uint32_t)(v >> 32));
}

/* mkdir that takes a directory already there as made: EEXIST, or (a
 * Windows drive, C:, which _mkdir refuses with EACCES) one stat finds */
static int mkdir_there(const char *path)
{
	struct stat st;
	if (mkdir(path, 0755) == 0 || errno == EEXIST)
		return 0;
	int e = errno;
	if (stat(path, &st) == 0 && S_ISDIR(st.st_mode))
		return 0;
	errno = e;
	return -1;
}

static int mkdirs(const char *path)
{
	char buf[4300];
	snprintf(buf, sizeof buf, "%s", path);
	for (char *q = buf + 1; *q; q++)
		if (*q == '/') {
			*q = 0;
			if (mkdir_there(buf) != 0)
				return -1;
			*q = '/';
		}
	return mkdir_there(buf);
}

#define MH_DSYM 0xAu

int host_dbg_dsym(const struct a64_image *img, const struct ir_program *ir, const char *path, const char *bundle)
{
	const uint8_t *x = img->bytes;
	if (!x || img->size < 32 || rd32(x) != MACHO_MAGIC_64) {
		error_plain("debug: '%s' is not a Mach-O image", path);
		return -1;
	}
	arena a = {0};
	struct dwarf64_bundle bd;
	if (host_dbg_build(&a, img, ir, 0, &bd) != 0) {
		arena_free(&a);
		return -1;
	}
	/* the image's UUID and segments (but __LINKEDIT), with no file bytes */
	uint32_t ncmds = rd32(x + 16), sizeofcmds = rd32(x + 20);
	const uint8_t *uuid = NULL;
	uint8_t *cmds = arena_alloc(&a, sizeofcmds + 72 + 80 * D64_MAX_SECTS + 64);
	uint32_t at = 0, nout = 0;
	uint64_t vmend = 0;
	const uint8_t *lc = x + 32;
	for (uint32_t i = 0; i < ncmds && lc + 8 <= x + 32 + sizeofcmds; i++) {
		uint32_t cmd = rd32(lc), sz = rd32(lc + 4);
		if (cmd == MACHO_LC_UUID && sz >= 24) {
			uuid = lc + 8;
			memcpy(cmds + at, lc, 24);
			at += 24;
			nout++;
		} else if (cmd == MACHO_LC_SEGMENT_64 && memcmp(lc + 8, "__LINKEDIT", 11)) {
			memcpy(cmds + at, lc, sz);
			uint8_t *seg = cmds + at;
			wr64(seg + 40, 0);   /* fileoff */
			wr64(seg + 48, 0);   /* filesize */
			uint32_t ns = rd32(seg + 64);
			for (uint32_t k = 0; k < ns && 72 + 80 * (k + 1) <= sz; k++) {
				uint8_t *sc = seg + 72 + 80 * k;
				wr32(sc + 48, 0);   /* offset */
				wr32(sc + 56, 0);   /* reloff */
				wr32(sc + 60, 0);   /* nreloc */
			}
			uint64_t e = rd64(lc + 24) + rd64(lc + 32);
			if (e > vmend)
				vmend = e;
			at += sz;
			nout++;
		}
		if (cmd == MACHO_LC_SEGMENT_64 && rd64(lc + 24) + rd64(lc + 32) > vmend)
			vmend = rd64(lc + 24) + rd64(lc + 32);   /* __LINKEDIT too: __DWARF after it */
		lc += sz;
	}
	if (!uuid) {
		error_plain("debug: '%s' has no LC_UUID for its dSYM to match", path);
		arena_free(&a);
		return -1;
	}
	/* the __DWARF segment: its sections one after another, after the commands */
	uint32_t segsz = 72 + 80 * bd.nsects;
	uint32_t hdr = 32 + at + segsz;
	uint32_t data = (hdr + 4095u) & ~4095u, dlen = 0;
	for (uint32_t i = 0; i < bd.nsects; i++)
		dlen = align_up(dlen, bd.sects[i].align) + bd.sects[i].size;
	uint64_t vm = (vmend + MACHO_PAGE_SIZE - 1) & ~(uint64_t)(MACHO_PAGE_SIZE - 1);
	uint8_t *seg = cmds + at;
	memset(seg, 0, segsz);
	wr32(seg, MACHO_LC_SEGMENT_64);
	wr32(seg + 4, segsz);
	memcpy(seg + 8, "__DWARF", 7);
	wr64(seg + 24, vm);
	wr64(seg + 32, (dlen + MACHO_PAGE_SIZE - 1) & ~(uint64_t)(MACHO_PAGE_SIZE - 1));
	wr64(seg + 40, data);
	wr64(seg + 48, dlen);
	wr32(seg + 56, 7);
	wr32(seg + 60, 3);
	wr32(seg + 64, bd.nsects);
	uint8_t *file = arena_alloc(&a, data + dlen + 1);
	memset(file, 0, data + dlen + 1);
	uint32_t off = 0;
	for (uint32_t i = 0; i < bd.nsects; i++) {
		const struct dwarf64_sect *s = &bd.sects[i];
		off = align_up(off, s->align);
		uint8_t *sc = seg + 72 + 80 * i;
		size_t nl = strlen(s->macho_name);   /* 16 bytes, no NUL when full */
		memcpy(sc, s->macho_name, nl < 16 ? nl : 16);
		memcpy(sc + 16, "__DWARF", 7);
		wr64(sc + 32, vm + off);
		wr64(sc + 40, s->size);
		wr32(sc + 48, data + off);
		uint32_t al = 0;
		while ((1u << al) < s->align)
			al++;
		wr32(sc + 52, al);
		memcpy(file + data + off, s->bytes, s->size);
		off += s->size;
	}
	at += segsz;
	nout++;
	wr32(file, MACHO_MAGIC_64);
	wr32(file + 4, MACHO_CPU_TYPE_ARM64);
	wr32(file + 8, MACHO_CPU_SUBTYPE_ARM64_ALL);
	wr32(file + 12, MH_DSYM);
	wr32(file + 16, nout);
	wr32(file + 20, at);
	memcpy(file + 32, cmds, at);

	const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
	char dir[4300], out[4600];
	snprintf(dir, sizeof dir, "%s.dSYM/Contents/Resources/DWARF", bundle ? bundle : path);
	snprintf(out, sizeof out, "%s/%s", dir, base);
	FILE *f = NULL;
	int rc = mkdirs(dir) == 0 && (f = fopen(out, "wb")) != NULL &&
			 fwrite(file, 1, data + dlen, f) == data + dlen
		 ? 0 : -1;
	if (f && fclose(f) != 0)
		rc = -1;
	if (rc != 0)
		error_plain("debug: cannot write '%s': %s", out, strerror(errno));
	arena_free(&a);
	return rc;
}

/* ---- the printers (§14.4) --------------------------------------------------------- */

void host_dbg_printers(FILE *out, const struct a64_image *img, const struct ir_program *ir,
		       int lldb)
{
	(void)img;
	const char *c = "#";
	fprintf(out, "%s gyr debug's printers (docs/targets.md): %s commands, no Python\n", c,
		lldb ? "lldb" : "gdb");
	if (lldb) {
		fprintf(out,
			"command regex gyr-str 's/(.+)/expression --format s -- *(char (*)[`(%%1).len`])(%%1).ptr/'\n"
			"command regex gyr-fd 's/(.+)/expression --format d -- (%%1).raw/'\n");
	} else {
		fprintf(out,
			"define gyr-str\n"
			"  output *($arg0).ptr@($arg0).len\n"
			"  echo \\n\n"
			"end\n"
			"document gyr-str\n"
			"gyr-str VIEW: a string view (&[u8], a struct of ptr and len) as its bytes\n"
			"end\n"
			"define gyr-fd\n"
			"  printf \"fd %%d\\n\", ($arg0).raw\n"
			"end\n"
			"document gyr-fd\n"
			"gyr-fd FD: an os Fd (a struct of raw) as its number\n"
			"end\n");
	}
	/* a pool link to its slot: the static it names (docs/bytes.md §5) */
	for (uint32_t i = 0; ir && i < ir->nstatics; i++) {
		const struct ir_static *s = ir->statics[i];
		const struct type *t = s->ty;
		if (!s->decl || !t || t->kind != TY_OPAQUE || strcmp(t->name, "Pool"))
			continue;
		int gen = t->n >= 3;
		const char *slot = gen ? "(%1).slot" : "(%1)";
		if (lldb) {
			fprintf(out, "command regex gyr-link-%s 's/(.+)/expression -- %s.slots[%s - 1]/'\n",
				s->name, s->name, slot);
			continue;
		}
		fprintf(out, "define gyr-link-%s\n", s->name);
		if (gen)
			fprintf(out,
				"  if %s.gen[($arg0).slot - 1] != ($arg0).gen\n"
				"    echo stale: the slot's generation is not the link's\\n\n"
				"  end\n", s->name);
		fprintf(out, "  print %s.slots[%s - 1]\nend\n", s->name, gen ? "($arg0).slot" : "($arg0)");
		fprintf(out, "document gyr-link-%s\ngyr-link-%s LINK: the slot of %s a link names\nend\n",
			s->name, s->name, s->name);
	}
}
