/* Full 64-bit DWARF 5 debug sections & Python-free debugger script generator
 * (Phase 4, Task 85 Part A, docs/dwarf64.md). */

#include "dwarf64.h"
#include "elf64.h"

#include <assert.h>
#include <inttypes.h>
#include <string.h>

/* ---- DWARF 5 constants --------------------------------------------------- */

#define DW_TAG_array_type         0x01u
#define DW_TAG_enumeration_type   0x04u
#define DW_TAG_formal_parameter   0x05u
#define DW_TAG_member             0x0du
#define DW_TAG_pointer_type       0x0fu
#define DW_TAG_compile_unit       0x11u
#define DW_TAG_structure_type     0x13u
#define DW_TAG_typedef            0x16u
#define DW_TAG_union_type         0x17u
#define DW_TAG_variant            0x19u
#define DW_TAG_inlined_subroutine 0x1du
#define DW_TAG_subrange_type      0x21u
#define DW_TAG_base_type          0x24u
#define DW_TAG_enumerator         0x28u
#define DW_TAG_subprogram         0x2eu
#define DW_TAG_variant_part       0x33u
#define DW_TAG_variable           0x34u
#define DW_TAG_unspecified_type   0x3bu

#define DW_AT_location             0x02u
#define DW_AT_name                 0x03u
#define DW_AT_byte_size            0x0bu
#define DW_AT_bit_size             0x0du
#define DW_AT_stmt_list            0x10u
#define DW_AT_low_pc               0x11u
#define DW_AT_high_pc              0x12u
#define DW_AT_language             0x13u
#define DW_AT_discr                0x15u
#define DW_AT_discr_value          0x16u
#define DW_AT_comp_dir             0x1bu
#define DW_AT_const_value          0x1cu
#define DW_AT_inline               0x20u
#define DW_AT_producer             0x25u
#define DW_AT_abstract_origin      0x31u
#define DW_AT_count                0x37u
#define DW_AT_data_member_location 0x38u
#define DW_AT_decl_column          0x39u
#define DW_AT_decl_file            0x3au
#define DW_AT_decl_line            0x3bu
#define DW_AT_encoding             0x3eu
#define DW_AT_external             0x3fu
#define DW_AT_frame_base           0x40u
#define DW_AT_type                 0x49u
#define DW_AT_call_column          0x57u
#define DW_AT_call_file            0x58u
#define DW_AT_call_line            0x59u
#define DW_AT_data_bit_offset      0x6bu

#define DW_FORM_addr         0x01u
#define DW_FORM_data2        0x05u
#define DW_FORM_data4        0x06u
#define DW_FORM_data8        0x07u
#define DW_FORM_data1        0x0bu
#define DW_FORM_sdata        0x0du
#define DW_FORM_strp         0x0eu
#define DW_FORM_udata        0x0fu
#define DW_FORM_ref4         0x13u
#define DW_FORM_sec_offset   0x17u
#define DW_FORM_exprloc      0x18u
#define DW_FORM_flag_present 0x19u
#define DW_FORM_line_strp    0x1fu

#define DW_ATE_boolean  0x02u
#define DW_ATE_float    0x04u
#define DW_ATE_signed   0x05u
#define DW_ATE_unsigned 0x07u

#define DW_INL_inlined 0x01u
#define DW_LANG_C99    0x000cu
#define DW_UT_compile  0x01u

#define DW_OP_addr           0x03u
#define DW_OP_deref          0x06u
#define DW_OP_plus_uconst    0x23u
#define DW_OP_reg0           0x50u
#define DW_OP_breg0          0x70u
#define DW_OP_regx           0x90u
#define DW_OP_fbreg          0x91u
#define DW_OP_bregx          0x92u

#define DW_LNS_copy             1u
#define DW_LNS_advance_pc       2u
#define DW_LNS_advance_line     3u
#define DW_LNS_set_file         4u
#define DW_LNS_set_column       5u
#define DW_LNS_const_add_pc     8u
#define DW_LNS_set_prologue_end 10u
#define DW_LNE_end_sequence     1u
#define DW_LNE_set_address      2u
#define DW_LNCT_path            1u
#define DW_LNCT_directory_index 2u
#define D64_LINE_BASE           (-5)
#define D64_LINE_RANGE          14u
#define D64_OPCODE_BASE         13u

#define DW_CFA_nop              0x00u
#define DW_CFA_advance_loc      0x40u
#define DW_CFA_offset           0x80u
#define DW_CFA_restore          0xc0u
#define DW_CFA_advance_loc1     0x02u
#define DW_CFA_advance_loc2     0x03u
#define DW_CFA_advance_loc4     0x04u
#define DW_CFA_def_cfa          0x0cu
#define DW_CFA_def_cfa_register 0x0du
#define DW_CFA_def_cfa_offset   0x0eu

/* ---- Internal builder records -------------------------------------------- */

enum d64_ty_kind {
	D64K_BASE = 1,
	D64K_VOID,
	D64K_PTR,
	D64K_TYPEDEF,
	D64K_STRUCT,
	D64K_UNION,
	D64K_BITS,
	D64K_ARRAY,
	D64K_ENUM,
	D64K_TAGGED_ENUM,
};

struct d64_variant_copy {
	const char *name;
	uint64_t discr_value;
	struct dwarf64_field *fields;
	uint32_t nfields;
};

struct dwarf64_type_rec {
	enum d64_ty_kind kind;
	const char *name;
	uint32_t byte_size;
	uint8_t encoding; /* DW_ATE_* for D64K_BASE */
	uint32_t ref_ty;  /* elem / target / base / underlying / tag type */
	uint64_t count;   /* D64K_ARRAY */
	struct dwarf64_field *fields;
	struct dwarf64_bitfield *bitfields;
	struct dwarf64_enumerator *enumerators;
	struct d64_variant_copy *variants;
	uint32_t nitems;
};

struct dwarf64_var_rec {
	struct dwarf64_var v;
	uint32_t owner_sub;    /* sub_id, or D64_NO_SUB if owned by an inline */
	uint32_t owner_inline; /* inline_id, or D64_NO_SUB if owned by a sub */
};

struct dwarf64_sub_rec {
	const char *name;
	uint32_t decl_file, decl_line, decl_col;
	uint32_t ret_type_id;
	uint8_t is_abstract;
	uint8_t is_external;
	uint64_t low_pc, high_pc;
	struct dwarf64_cfi_row *cfi;
	uint32_t ncfi;
};

struct dwarf64_inline_rec {
	uint32_t parent_sub;
	uint32_t parent_inline; /* D64_NO_SUB if direct child of parent_sub */
	uint32_t abstract_sub;
	uint64_t low_pc, high_pc;
	uint32_t call_file, call_line, call_col;
};

/* ---- Byte buffer & string table ------------------------------------------ */

struct d64_buf {
	arena *a;
	uint8_t *b;
	uint32_t n, cap;
};

static void buf_grow(struct d64_buf *buf, uint32_t more)
{
	if (buf->n + more <= buf->cap)
		return;
	uint32_t cap = buf->cap ? buf->cap : 256u;
	while (cap < buf->n + more)
		cap *= 2u;
	uint8_t *nb = (uint8_t *)arena_alloc(buf->a, cap);
	if (buf->n)
		memcpy(nb, buf->b, buf->n);
	buf->b = nb;
	buf->cap = cap;
}

static void buf_u8(struct d64_buf *buf, uint32_t v)
{
	buf_grow(buf, 1);
	buf->b[buf->n++] = (uint8_t)(v & 0xffu);
}

static void buf_u16(struct d64_buf *buf, uint32_t v)
{
	buf_u8(buf, v & 0xffu);
	buf_u8(buf, (v >> 8) & 0xffu);
}

static void buf_u32(struct d64_buf *buf, uint32_t v)
{
	buf_u16(buf, v & 0xffffu);
	buf_u16(buf, (v >> 16) & 0xffffu);
}

static void buf_u64(struct d64_buf *buf, uint64_t v)
{
	buf_u32(buf, (uint32_t)(v & 0xffffffffu));
	buf_u32(buf, (uint32_t)(v >> 32));
}

static void buf_put_u32_at(struct d64_buf *buf, uint32_t at, uint32_t v)
{
	buf->b[at + 0] = (uint8_t)(v & 0xffu);
	buf->b[at + 1] = (uint8_t)((v >> 8) & 0xffu);
	buf->b[at + 2] = (uint8_t)((v >> 16) & 0xffu);
	buf->b[at + 3] = (uint8_t)((v >> 24) & 0xffu);
}

static void buf_uleb(struct d64_buf *buf, uint64_t v)
{
	do {
		uint32_t x = (uint32_t)(v & 0x7fu);
		v >>= 7;
		buf_u8(buf, x | (v ? 0x80u : 0u));
	} while (v);
}

static void buf_sleb(struct d64_buf *buf, int64_t v)
{
	for (;;) {
		uint32_t x = (uint32_t)(v & 0x7fu);
		v = v < 0 ? ~(~v >> 7) : v >> 7;
		int done = (v == 0 && !(x & 0x40u)) || (v == -1 && (x & 0x40u));
		buf_u8(buf, x | (done ? 0u : 0x80u));
		if (done)
			return;
	}
}

static void buf_bytes(struct d64_buf *buf, const void *p, uint32_t n)
{
	if (!n)
		return;
	buf_grow(buf, n);
	memcpy(buf->b + buf->n, p, n);
	buf->n += n;
}

static void buf_cstr(struct d64_buf *buf, const char *s)
{
	uint32_t n = (uint32_t)strlen(s) + 1u;
	buf_bytes(buf, s, n);
}

static uint32_t unit_begin(struct d64_buf *buf)
{
	uint32_t at = buf->n;
	buf_u32(buf, 0);
	return at;
}

static void unit_end(struct d64_buf *buf, uint32_t at)
{
	buf_put_u32_at(buf, at, buf->n - at - 4u);
}

struct d64_strtab {
	struct d64_buf b;
	uint32_t *offs;
	uint32_t n, cap;
};

static uint32_t strtab_add(struct d64_strtab *t, const char *s)
{
	if (!s)
		s = "";
	for (uint32_t i = 0; i < t->n; i++) {
		if (strcmp((const char *)t->b.b + t->offs[i], s) == 0)
			return t->offs[i];
	}
	if (t->n == t->cap) {
		uint32_t cap = t->cap ? t->cap * 2u : 32u;
		uint32_t *no = (uint32_t *)arena_alloc(t->b.a, cap * sizeof *no);
		if (t->n)
			memcpy(no, t->offs, t->n * sizeof *no);
		t->offs = no;
		t->cap = cap;
	}
	uint32_t at = t->b.n;
	buf_cstr(&t->b, s);
	t->offs[t->n++] = at;
	return at;
}

static const char *dup_str(arena *a, const char *s)
{
	if (!s)
		return NULL;
	return arena_strndup(a, s, strlen(s));
}

/* ---- Builder API --------------------------------------------------------- */

void dwarf64_init(struct dwarf64_builder *b, arena *a, enum dwarf64_arch arch,
		  const char *producer, const char *comp_dir, const char *primary_file)
{
	memset(b, 0, sizeof *b);
	b->a = a;
	b->arch = arch;
	if (arch == D64_ARCH_X86_64) {
		b->min_inst = 1u;
		b->frame_reg = 6u; /* rbp */
	} else {
		b->min_inst = 4u;
		b->frame_reg = 29u; /* x29 / fp */
	}
	b->producer = dup_str(a, producer ? producer : "mote");
	b->comp_dir = dup_str(a, comp_dir ? comp_dir : ".");
	b->primary_file = dup_str(a, primary_file ? primary_file : "main.mt");
	for (uint32_t i = 0; i < D64_BASE__COUNT; i++)
		b->base_ids[i] = D64_NO_TYPE;
	/* DWARF 5: file index 0 is the compile unit's primary source file. */
	dwarf64_add_file(b, b->primary_file);
}

uint32_t dwarf64_add_file(struct dwarf64_builder *b, const char *path)
{
	if (!path)
		path = "";
	for (uint32_t i = 0; i < b->nfiles; i++) {
		if (strcmp(b->files[i], path) == 0)
			return i;
	}
	if (b->nfiles == b->cap_files) {
		uint32_t cap = b->cap_files ? b->cap_files * 2u : 8u;
		const char **nf = (const char **)arena_alloc(b->a, cap * sizeof *nf);
		if (b->nfiles)
			memcpy(nf, b->files, b->nfiles * sizeof *nf);
		b->files = nf;
		b->cap_files = cap;
	}
	b->files[b->nfiles] = dup_str(b->a, path);
	return b->nfiles++;
}

static struct dwarf64_type_rec *alloc_type(struct dwarf64_builder *b, uint32_t *out_id)
{
	if (b->ntypes == b->cap_types) {
		uint32_t cap = b->cap_types ? b->cap_types * 2u : 32u;
		struct dwarf64_type_rec *nt =
			(struct dwarf64_type_rec *)arena_alloc(b->a, cap * sizeof *nt);
		if (b->ntypes)
			memcpy(nt, b->types, b->ntypes * sizeof *nt);
		b->types = nt;
		b->cap_types = cap;
	}
	uint32_t id = b->ntypes++;
	memset(&b->types[id], 0, sizeof b->types[id]);
	b->types[id].ref_ty = D64_NO_TYPE;
	*out_id = id;
	return &b->types[id];
}

uint32_t dwarf64_type_base(struct dwarf64_builder *b, enum dwarf64_base_kind kind)
{
	assert(kind < D64_BASE__COUNT);
	if (b->base_ids[kind] != D64_NO_TYPE)
		return b->base_ids[kind];

	static const struct {
		const char *name;
		uint32_t size;
		uint8_t enc;
	} info[D64_BASE__COUNT] = {
		{"void", 0, 0},
		{"bool", 1, DW_ATE_boolean},
		{"u8", 1, DW_ATE_unsigned},
		{"u16", 2, DW_ATE_unsigned},
		{"u32", 4, DW_ATE_unsigned},
		{"u64", 8, DW_ATE_unsigned},
		{"usize", 8, DW_ATE_unsigned},
		{"i8", 1, DW_ATE_signed},
		{"i16", 2, DW_ATE_signed},
		{"i32", 4, DW_ATE_signed},
		{"i64", 8, DW_ATE_signed},
		{"isize", 8, DW_ATE_signed},
		{"f32", 4, DW_ATE_float},
		{"f64", 8, DW_ATE_float},
	};

	uint32_t id = 0;
	struct dwarf64_type_rec *t = alloc_type(b, &id);
	t->kind = (kind == D64_BASE_VOID) ? D64K_VOID : D64K_BASE;
	t->name = info[kind].name;
	t->byte_size = info[kind].size;
	t->encoding = info[kind].enc;
	b->base_ids[kind] = id;
	return id;
}

uint32_t dwarf64_type_ptr(struct dwarf64_builder *b, uint32_t elem_type_id)
{
	uint32_t id = 0;
	struct dwarf64_type_rec *t = alloc_type(b, &id);
	t->kind = D64K_PTR;
	t->byte_size = 8u;
	t->ref_ty = elem_type_id;
	return id;
}

uint32_t dwarf64_type_typedef(struct dwarf64_builder *b, const char *name, uint32_t target_type_id)
{
	uint32_t id = 0;
	struct dwarf64_type_rec *t = alloc_type(b, &id);
	t->kind = D64K_TYPEDEF;
	t->name = dup_str(b->a, name);
	t->ref_ty = target_type_id;
	return id;
}

static struct dwarf64_field *copy_fields(arena *a, const struct dwarf64_field *fields,
					 uint32_t nfields)
{
	if (!nfields)
		return NULL;
	struct dwarf64_field *cp = (struct dwarf64_field *)arena_alloc(a, nfields * sizeof *cp);
	for (uint32_t i = 0; i < nfields; i++) {
		cp[i] = fields[i];
		cp[i].name = dup_str(a, fields[i].name);
	}
	return cp;
}

uint32_t dwarf64_type_struct(struct dwarf64_builder *b, const char *name, uint32_t byte_size,
			     const struct dwarf64_field *fields, uint32_t nfields)
{
	uint32_t id = 0;
	struct dwarf64_type_rec *t = alloc_type(b, &id);
	t->kind = D64K_STRUCT;
	t->name = dup_str(b->a, name);
	t->byte_size = byte_size;
	t->fields = copy_fields(b->a, fields, nfields);
	t->nitems = nfields;
	return id;
}

uint32_t dwarf64_type_union(struct dwarf64_builder *b, const char *name, uint32_t byte_size,
			    const struct dwarf64_field *fields, uint32_t nfields)
{
	uint32_t id = 0;
	struct dwarf64_type_rec *t = alloc_type(b, &id);
	t->kind = D64K_UNION;
	t->name = dup_str(b->a, name);
	t->byte_size = byte_size;
	t->fields = copy_fields(b->a, fields, nfields);
	t->nitems = nfields;
	return id;
}

uint32_t dwarf64_type_bits(struct dwarf64_builder *b, const char *name, uint32_t byte_size,
			   uint32_t base_type_id, const struct dwarf64_bitfield *fields,
			   uint32_t nfields)
{
	uint32_t id = 0;
	struct dwarf64_type_rec *t = alloc_type(b, &id);
	t->kind = D64K_BITS;
	t->name = dup_str(b->a, name);
	t->byte_size = byte_size;
	t->ref_ty = base_type_id;
	if (nfields) {
		t->bitfields =
			(struct dwarf64_bitfield *)arena_alloc(b->a, nfields * sizeof *t->bitfields);
		for (uint32_t i = 0; i < nfields; i++) {
			t->bitfields[i] = fields[i];
			t->bitfields[i].name = dup_str(b->a, fields[i].name);
		}
	}
	t->nitems = nfields;
	return id;
}

uint32_t dwarf64_type_array(struct dwarf64_builder *b, const char *name, uint32_t elem_type_id,
			    uint64_t count)
{
	/* Ensure usize exists as the subrange index type. */
	(void)dwarf64_type_base(b, D64_BASE_USIZE);
	uint32_t id = 0;
	struct dwarf64_type_rec *t = alloc_type(b, &id);
	t->kind = D64K_ARRAY;
	t->name = dup_str(b->a, name);
	t->ref_ty = elem_type_id;
	t->count = count;
	return id;
}

uint32_t dwarf64_type_slice(struct dwarf64_builder *b, const char *name, uint32_t elem_type_id)
{
	uint32_t ptr_ty = dwarf64_type_ptr(b, elem_type_id);
	uint32_t usize_ty = dwarf64_type_base(b, D64_BASE_USIZE);
	struct dwarf64_field fs[2] = {
		{"ptr", ptr_ty, 0u},
		{"len", usize_ty, 8u},
	};
	return dwarf64_type_struct(b, name ? name : "Str", 16u, fs, 2u);
}

uint32_t dwarf64_type_grow_array(struct dwarf64_builder *b, const char *name,
				 uint32_t elem_type_id)
{
	uint32_t ptr_ty = dwarf64_type_ptr(b, elem_type_id);
	uint32_t usize_ty = dwarf64_type_base(b, D64_BASE_USIZE);
	struct dwarf64_field fs[3] = {
		{"ptr", ptr_ty, 0u},
		{"len", usize_ty, 8u},
		{"cap", usize_ty, 16u},
	};
	return dwarf64_type_struct(b, name ? name : "[T; >..]", 24u, fs, 3u);
}

uint32_t dwarf64_type_link(struct dwarf64_builder *b, const char *name, uint32_t offset_type_id,
			   uint32_t offset_size, uint32_t gen_type_id, uint32_t gen_size)
{
	if (gen_type_id == D64_NO_TYPE)
		return dwarf64_type_typedef(b, name ? name : "Link", offset_type_id);
	struct dwarf64_field fs[2] = {
		{"offset", offset_type_id, 0u},
		{"gen", gen_type_id, offset_size},
	};
	return dwarf64_type_struct(b, name ? name : "GenLink", offset_size + gen_size, fs, 2u);
}

uint32_t dwarf64_type_fd(struct dwarf64_builder *b, const char *name)
{
	uint32_t i32_ty = dwarf64_type_base(b, D64_BASE_I32);
	struct dwarf64_field fs[1] = {
		{"raw", i32_ty, 0u},
	};
	return dwarf64_type_struct(b, name ? name : "Fd", 4u, fs, 1u);
}

uint32_t dwarf64_type_enum(struct dwarf64_builder *b, const char *name, uint32_t underlying_type_id,
			   uint32_t byte_size, const struct dwarf64_enumerator *items,
			   uint32_t nitems)
{
	uint32_t id = 0;
	struct dwarf64_type_rec *t = alloc_type(b, &id);
	t->kind = D64K_ENUM;
	t->name = dup_str(b->a, name);
	t->byte_size = byte_size;
	t->ref_ty = underlying_type_id;
	if (nitems) {
		t->enumerators = (struct dwarf64_enumerator *)arena_alloc(
			b->a, nitems * sizeof *t->enumerators);
		for (uint32_t i = 0; i < nitems; i++) {
			t->enumerators[i] = items[i];
			t->enumerators[i].name = dup_str(b->a, items[i].name);
		}
	}
	t->nitems = nitems;
	return id;
}

uint32_t dwarf64_type_tagged_enum(struct dwarf64_builder *b, const char *name, uint32_t byte_size,
				  uint32_t tag_type_id, const struct dwarf64_variant *variants,
				  uint32_t nvariants)
{
	uint32_t id = 0;
	struct dwarf64_type_rec *t = alloc_type(b, &id);
	t->kind = D64K_TAGGED_ENUM;
	t->name = dup_str(b->a, name);
	t->byte_size = byte_size;
	t->ref_ty = tag_type_id;
	if (nvariants) {
		t->variants = (struct d64_variant_copy *)arena_alloc(
			b->a, nvariants * sizeof *t->variants);
		for (uint32_t i = 0; i < nvariants; i++) {
			t->variants[i].name = dup_str(b->a, variants[i].name);
			t->variants[i].discr_value = variants[i].discr_value;
			t->variants[i].fields =
				copy_fields(b->a, variants[i].fields, variants[i].nfields);
			t->variants[i].nfields = variants[i].nfields;
		}
	}
	t->nitems = nvariants;
	return id;
}

uint32_t dwarf64_type_async_state(struct dwarf64_builder *b, const char *fn_name,
				  uint32_t byte_size, uint32_t state_tag_type_id,
				  const struct dwarf64_field *locals, uint32_t nlocals)
{
	const char *base = fn_name ? fn_name : "task";
	size_t nlen = strlen(base) + 7u; /* "$state\0" */
	char *sname = (char *)arena_alloc(b->a, nlen);
	snprintf(sname, nlen, "%s$state", base);

	struct dwarf64_field *all =
		(struct dwarf64_field *)arena_alloc(b->a, (nlocals + 1u) * sizeof *all);
	all[0].name = "$state";
	all[0].type_id = state_tag_type_id;
	all[0].byte_offset = 0u;
	for (uint32_t i = 0; i < nlocals; i++)
		all[i + 1u] = locals[i];

	return dwarf64_type_struct(b, sname, byte_size, all, nlocals + 1u);
}

static struct dwarf64_sub_rec *alloc_sub(struct dwarf64_builder *b, uint32_t *out_id)
{
	if (b->nsubs == b->cap_subs) {
		uint32_t cap = b->cap_subs ? b->cap_subs * 2u : 16u;
		struct dwarf64_sub_rec *ns =
			(struct dwarf64_sub_rec *)arena_alloc(b->a, cap * sizeof *ns);
		if (b->nsubs)
			memcpy(ns, b->subs, b->nsubs * sizeof *ns);
		b->subs = ns;
		b->cap_subs = cap;
	}
	uint32_t id = b->nsubs++;
	memset(&b->subs[id], 0, sizeof b->subs[id]);
	b->subs[id].ret_type_id = D64_NO_TYPE;
	*out_id = id;
	return &b->subs[id];
}

uint32_t dwarf64_add_subprogram(struct dwarf64_builder *b, const char *name, uint32_t decl_file,
				uint32_t decl_line, uint32_t decl_col, uint32_t ret_type_id,
				int is_external, uint64_t low_pc, uint64_t high_pc)
{
	uint32_t id = 0;
	struct dwarf64_sub_rec *s = alloc_sub(b, &id);
	s->name = dup_str(b->a, name);
	s->decl_file = decl_file;
	s->decl_line = decl_line;
	s->decl_col = decl_col;
	s->ret_type_id = ret_type_id;
	s->is_abstract = 0;
	s->is_external = is_external ? 1u : 0u;
	s->low_pc = low_pc;
	s->high_pc = high_pc;
	return id;
}

uint32_t dwarf64_add_abstract_subprogram(struct dwarf64_builder *b, const char *name,
					 uint32_t decl_file, uint32_t decl_line, uint32_t decl_col,
					 uint32_t ret_type_id)
{
	uint32_t id = 0;
	struct dwarf64_sub_rec *s = alloc_sub(b, &id);
	s->name = dup_str(b->a, name);
	s->decl_file = decl_file;
	s->decl_line = decl_line;
	s->decl_col = decl_col;
	s->ret_type_id = ret_type_id;
	s->is_abstract = 1u;
	return id;
}

void dwarf64_sub_set_cfi(struct dwarf64_builder *b, uint32_t sub_id,
			 const struct dwarf64_cfi_row *rows, uint32_t nrows)
{
	assert(sub_id < b->nsubs);
	if (!nrows) {
		b->subs[sub_id].cfi = NULL;
		b->subs[sub_id].ncfi = 0;
		return;
	}
	struct dwarf64_cfi_row *cp =
		(struct dwarf64_cfi_row *)arena_alloc(b->a, nrows * sizeof *cp);
	memcpy(cp, rows, nrows * sizeof *cp);
	b->subs[sub_id].cfi = cp;
	b->subs[sub_id].ncfi = nrows;
}

static uint32_t push_var(struct dwarf64_builder *b, uint32_t owner_sub, uint32_t owner_inline,
			 const struct dwarf64_var *var)
{
	if (b->nvars == b->cap_vars) {
		uint32_t cap = b->cap_vars ? b->cap_vars * 2u : 32u;
		struct dwarf64_var_rec *nv =
			(struct dwarf64_var_rec *)arena_alloc(b->a, cap * sizeof *nv);
		if (b->nvars)
			memcpy(nv, b->vars, b->nvars * sizeof *nv);
		b->vars = nv;
		b->cap_vars = cap;
	}
	uint32_t id = b->nvars++;
	b->vars[id].v = *var;
	b->vars[id].v.name = dup_str(b->a, var->name);
	b->vars[id].owner_sub = owner_sub;
	b->vars[id].owner_inline = owner_inline;
	return id;
}

uint32_t dwarf64_sub_add_var(struct dwarf64_builder *b, uint32_t sub_id,
			     const struct dwarf64_var *var)
{
	assert(sub_id < b->nsubs);
	return push_var(b, sub_id, D64_NO_SUB, var);
}

uint32_t dwarf64_add_inlined(struct dwarf64_builder *b, uint32_t parent_sub, uint32_t parent_inline,
			     uint32_t abstract_sub_id, uint64_t low_pc, uint64_t high_pc,
			     uint32_t call_file, uint32_t call_line, uint32_t call_col)
{
	assert(parent_sub < b->nsubs && abstract_sub_id < b->nsubs);
	if (b->ninlines == b->cap_inlines) {
		uint32_t cap = b->cap_inlines ? b->cap_inlines * 2u : 16u;
		struct dwarf64_inline_rec *ni =
			(struct dwarf64_inline_rec *)arena_alloc(b->a, cap * sizeof *ni);
		if (b->ninlines)
			memcpy(ni, b->inlines, b->ninlines * sizeof *ni);
		b->inlines = ni;
		b->cap_inlines = cap;
	}
	uint32_t id = b->ninlines++;
	b->inlines[id].parent_sub = parent_sub;
	b->inlines[id].parent_inline = parent_inline;
	b->inlines[id].abstract_sub = abstract_sub_id;
	b->inlines[id].low_pc = low_pc;
	b->inlines[id].high_pc = high_pc;
	b->inlines[id].call_file = call_file;
	b->inlines[id].call_line = call_line;
	b->inlines[id].call_col = call_col;
	return id;
}

uint32_t dwarf64_inline_add_var(struct dwarf64_builder *b, uint32_t inline_id,
				const struct dwarf64_var *var)
{
	assert(inline_id < b->ninlines);
	return push_var(b, D64_NO_SUB, inline_id, var);
}

void dwarf64_add_line_rows(struct dwarf64_builder *b, const struct dwarf64_line_row *rows,
			   uint32_t nrows)
{
	if (!nrows)
		return;
	if (b->nrows + nrows > b->cap_rows) {
		uint32_t cap = b->cap_rows ? b->cap_rows * 2u : 64u;
		while (cap < b->nrows + nrows)
			cap *= 2u;
		struct dwarf64_line_row *nr =
			(struct dwarf64_line_row *)arena_alloc(b->a, cap * sizeof *nr);
		if (b->nrows)
			memcpy(nr, b->rows, b->nrows * sizeof *nr);
		b->rows = nr;
		b->cap_rows = cap;
	}
	memcpy(b->rows + b->nrows, rows, nrows * sizeof *rows);
	b->nrows += nrows;
}

/* ---- Dynamic abbreviation table ------------------------------------------ */

#define ABBREV_MAX_ATTRS 16u

struct abbrev_spec {
	uint32_t tag;
	uint8_t has_children;
	uint8_t nattrs;
	uint16_t attr[ABBREV_MAX_ATTRS];
	uint16_t form[ABBREV_MAX_ATTRS];
};

struct abbrev_tab {
	arena *a;
	struct abbrev_spec *items;
	uint32_t n, cap;
};

static uint32_t abbrev_intern(struct abbrev_tab *t, const struct abbrev_spec *s)
{
	for (uint32_t i = 0; i < t->n; i++) {
		const struct abbrev_spec *e = &t->items[i];
		if (e->tag == s->tag && e->has_children == s->has_children &&
		    e->nattrs == s->nattrs &&
		    memcmp(e->attr, s->attr, s->nattrs * sizeof s->attr[0]) == 0 &&
		    memcmp(e->form, s->form, s->nattrs * sizeof s->form[0]) == 0)
			return i + 1u;
	}
	if (t->n == t->cap) {
		uint32_t cap = t->cap ? t->cap * 2u : 32u;
		struct abbrev_spec *ni =
			(struct abbrev_spec *)arena_alloc(t->a, cap * sizeof *ni);
		if (t->n)
			memcpy(ni, t->items, t->n * sizeof *ni);
		t->items = ni;
		t->cap = cap;
	}
	t->items[t->n++] = *s;
	return t->n;
}

static void abbrev_encode(const struct abbrev_tab *t, struct d64_buf *out)
{
	for (uint32_t i = 0; i < t->n; i++) {
		const struct abbrev_spec *e = &t->items[i];
		buf_uleb(out, i + 1u);
		buf_uleb(out, e->tag);
		buf_u8(out, e->has_children);
		for (uint32_t j = 0; j < e->nattrs; j++) {
			buf_uleb(out, e->attr[j]);
			buf_uleb(out, e->form[j]);
		}
		buf_u8(out, 0);
		buf_u8(out, 0);
	}
	buf_u8(out, 0); /* end of abbrev table */
}

static void spec_add(struct abbrev_spec *s, uint16_t attr, uint16_t form)
{
	assert(s->nattrs < ABBREV_MAX_ATTRS);
	s->attr[s->nattrs] = attr;
	s->form[s->nattrs] = form;
	s->nattrs++;
}

/* ---- Forward reference patching inside .debug_info ----------------------- */

enum patch_kind {
	PATCH_TYPE = 1,
	PATCH_SUB = 2,
	PATCH_VAR = 3,
};

struct ref_patch {
	uint32_t at; /* offset in .debug_info where DW_FORM_ref4 lives */
	enum patch_kind kind;
	uint32_t target_id;
};

struct patch_list {
	arena *a;
	struct ref_patch *items;
	uint32_t n, cap;
};

static void emit_ref4_patch(struct d64_buf *info, struct patch_list *pl, enum patch_kind kind,
			    uint32_t target_id)
{
	if (pl->n == pl->cap) {
		uint32_t cap = pl->cap ? pl->cap * 2u : 64u;
		struct ref_patch *ni =
			(struct ref_patch *)arena_alloc(pl->a, cap * sizeof *ni);
		if (pl->n)
			memcpy(ni, pl->items, pl->n * sizeof *ni);
		pl->items = ni;
		pl->cap = cap;
	}
	pl->items[pl->n].at = info->n;
	pl->items[pl->n].kind = kind;
	pl->items[pl->n].target_id = target_id;
	pl->n++;
	buf_u32(info, 0); /* patched after CU emission */
}

/* ---- DWARF 5 location expressions ---------------------------------------- */

static void emit_exprloc_reg(struct d64_buf *info, uint32_t reg)
{
	struct d64_buf tmp = {info->a, NULL, 0, 0};
	if (reg < 32u) {
		buf_u8(&tmp, DW_OP_reg0 + reg);
	} else {
		buf_u8(&tmp, DW_OP_regx);
		buf_uleb(&tmp, reg);
	}
	buf_uleb(info, tmp.n);
	buf_bytes(info, tmp.b, tmp.n);
}

static void emit_exprloc(struct d64_buf *info, const struct dwarf64_loc *loc)
{
	struct d64_buf tmp = {info->a, NULL, 0, 0};
	switch (loc->kind) {
	case D64_LOC_REG:
		if (loc->reg < 32u) {
			buf_u8(&tmp, DW_OP_reg0 + loc->reg);
		} else {
			buf_u8(&tmp, DW_OP_regx);
			buf_uleb(&tmp, loc->reg);
		}
		break;
	case D64_LOC_FBREG:
		buf_u8(&tmp, DW_OP_fbreg);
		buf_sleb(&tmp, loc->offset);
		break;
	case D64_LOC_BREG:
		if (loc->reg < 32u) {
			buf_u8(&tmp, DW_OP_breg0 + loc->reg);
		} else {
			buf_u8(&tmp, DW_OP_bregx);
			buf_uleb(&tmp, loc->reg);
		}
		buf_sleb(&tmp, loc->offset);
		break;
	case D64_LOC_ADDR:
		buf_u8(&tmp, DW_OP_addr);
		buf_u64(&tmp, loc->addr);
		break;
	case D64_LOC_FBREG_DEREF:
		buf_u8(&tmp, DW_OP_fbreg);
		buf_sleb(&tmp, loc->offset);
		buf_u8(&tmp, DW_OP_deref);
		if (loc->member_off > 0) {
			buf_u8(&tmp, DW_OP_plus_uconst);
			buf_uleb(&tmp, loc->member_off);
		}
		break;
	case D64_LOC_NONE:
		break;
	}
	buf_uleb(info, tmp.n);
	buf_bytes(info, tmp.b, tmp.n);
}

/* ---- 64-bit DWARF 5 .debug_line ------------------------------------------ */

struct lstate64 {
	uint64_t addr;
	uint32_t file, line, col;
};

static void lreset64(struct lstate64 *s)
{
	s->addr = 0;
	s->file = 1u; /* DWARF 5 §6.2.2 initial value of file register */
	s->line = 1u;
	s->col = 0u;
}

static void ladvance64(struct d64_buf *b, uint64_t adv, int64_t dl)
{
	if (dl < D64_LINE_BASE || dl >= D64_LINE_BASE + (int64_t)D64_LINE_RANGE) {
		buf_u8(b, DW_LNS_advance_line);
		buf_sleb(b, dl);
		dl = 0;
	}
	uint32_t base = (uint32_t)(dl - D64_LINE_BASE) + D64_OPCODE_BASE;
	uint64_t cadd = (255u - D64_OPCODE_BASE) / D64_LINE_RANGE;
	if (adv <= 255u && base + D64_LINE_RANGE * adv <= 255u) {
		buf_u8(b, (uint32_t)(base + D64_LINE_RANGE * adv));
		return;
	}
	if (adv >= cadd && adv - cadd <= 255u && base + D64_LINE_RANGE * (adv - cadd) <= 255u) {
		buf_u8(b, DW_LNS_const_add_pc);
		buf_u8(b, (uint32_t)(base + D64_LINE_RANGE * (adv - cadd)));
		return;
	}
	buf_u8(b, DW_LNS_advance_pc);
	buf_uleb(b, adv);
	buf_u8(b, base);
}

static void lend64(struct d64_buf *b, struct lstate64 *s, uint64_t end, uint8_t min_inst)
{
	assert(end >= s->addr && (end - s->addr) % min_inst == 0);
	if (end > s->addr) {
		buf_u8(b, DW_LNS_advance_pc);
		buf_uleb(b, (end - s->addr) / min_inst);
	}
	buf_u8(b, 0);
	buf_uleb(b, 1);
	buf_u8(b, DW_LNE_end_sequence);
	lreset64(s);
}

static void encode_line_section(const struct dwarf64_builder *b, struct d64_buf *line,
				struct d64_strtab *lstr)
{
	uint32_t unit = unit_begin(line);
	buf_u16(line, 5u);         /* version 5 */
	buf_u8(line, 8u);          /* address_size = 8 (64-bit) */
	buf_u8(line, 0u);          /* segment_selector_size */
	uint32_t hl = line->n;
	buf_u32(line, 0u);         /* header_length, patched below */
	buf_u8(line, b->min_inst); /* 4 (AArch64) or 1 (x86-64) */
	buf_u8(line, 1u);          /* maximum_operations_per_instruction */
	buf_u8(line, 1u);          /* default_is_stmt */
	buf_u8(line, (uint8_t)(int8_t)D64_LINE_BASE);
	buf_u8(line, D64_LINE_RANGE);
	buf_u8(line, D64_OPCODE_BASE);
	static const uint8_t std_lens[D64_OPCODE_BASE - 1] = {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};
	for (uint32_t i = 0; i < D64_OPCODE_BASE - 1; i++)
		buf_u8(line, std_lens[i]);

	/* Split directories and basenames; directory 0 is comp_dir. */
	const char **dirs = (const char **)arena_alloc(b->a, (b->nfiles + 1u) * sizeof *dirs);
	uint32_t *dlen = (uint32_t *)arena_alloc(b->a, (b->nfiles + 1u) * sizeof *dlen);
	uint32_t *fdir = (uint32_t *)arena_alloc(b->a, (b->nfiles + 1u) * sizeof *fdir);
	uint32_t nd = 1u;
	dirs[0] = b->comp_dir;
	dlen[0] = (uint32_t)strlen(b->comp_dir);
	for (uint32_t i = 0; i < b->nfiles; i++) {
		const char *p = b->files[i];
		const char *slash = strrchr(p, '/');
		fdir[i] = 0u;
		if (!slash)
			continue;
		uint32_t l = (uint32_t)(slash - p);
		if (l == 0)
			l = 1u;
		uint32_t k = 0;
		while (k < nd && !(dlen[k] == l && strncmp(dirs[k], p, l) == 0))
			k++;
		if (k == nd) {
			dirs[nd] = p;
			dlen[nd++] = l;
		}
		fdir[i] = k;
	}

	buf_u8(line, 1u);
	buf_uleb(line, DW_LNCT_path);
	buf_uleb(line, DW_FORM_line_strp);
	buf_uleb(line, nd);
	for (uint32_t k = 0; k < nd; k++)
		buf_u32(line, strtab_add(lstr, arena_strndup(b->a, dirs[k], dlen[k])));

	buf_u8(line, 2u);
	buf_uleb(line, DW_LNCT_path);
	buf_uleb(line, DW_FORM_line_strp);
	buf_uleb(line, DW_LNCT_directory_index);
	buf_uleb(line, DW_FORM_udata);
	buf_uleb(line, b->nfiles);
	for (uint32_t i = 0; i < b->nfiles; i++) {
		const char *p = b->files[i];
		const char *slash = strrchr(p, '/');
		buf_u32(line, strtab_add(lstr, slash ? slash + 1 : p));
		buf_uleb(line, fdir[i]);
	}

	buf_put_u32_at(line, hl, line->n - hl - 4u);

	struct lstate64 s;
	lreset64(&s);
	struct lstate64 last = s;
	int open = 0;
	uint64_t end = 0;
	for (uint32_t i = 0; i < b->nrows; i++) {
		const struct dwarf64_line_row *r = &b->rows[i];
		if (r->file == D64_NO_FILE) {
			if (open && r->addr == end)
				end = r->addr + r->size;
			continue;
		}
		if (open && r->addr != end) {
			lend64(line, &s, end, b->min_inst);
			open = 0;
		}
		if (!open) {
			assert(r->addr % b->min_inst == 0);
			buf_u8(line, 0u);
			buf_uleb(line, 9u); /* 1 + 8 bytes for 64-bit address */
			buf_u8(line, DW_LNE_set_address);
			buf_u64(line, r->addr);
			s.addr = r->addr;
			open = 1;
		} else if (r->file == last.file && r->line == last.line && r->col == last.col &&
			   !r->flags) {
			end = r->addr + r->size;
			continue;
		}
		if (r->file != s.file) {
			buf_u8(line, DW_LNS_set_file);
			buf_uleb(line, r->file);
			s.file = r->file;
		}
		if (r->col != s.col) {
			buf_u8(line, DW_LNS_set_column);
			buf_uleb(line, r->col);
			s.col = r->col;
		}
		if (r->flags & D64_ROW_PROLOGUE_END)
			buf_u8(line, DW_LNS_set_prologue_end);
		assert(r->addr >= s.addr && (r->addr - s.addr) % b->min_inst == 0);
		ladvance64(line, (r->addr - s.addr) / b->min_inst,
			   (int64_t)r->line - (int64_t)s.line);
		s.addr = r->addr;
		s.line = r->line;
		last = s;
		end = r->addr + r->size;
	}
	if (open)
		lend64(line, &s, end, b->min_inst);

	unit_end(line, unit);
}

/* ---- 64-bit .debug_frame ------------------------------------------------- */

static void pad8(struct d64_buf *buf, uint32_t unit_at)
{
	while (((buf->n - unit_at) & 7u) != 0)
		buf_u8(buf, DW_CFA_nop);
}

static void encode_frame_section(const struct dwarf64_builder *b, struct d64_buf *frame)
{
	int any = 0;
	for (uint32_t i = 0; i < b->nsubs; i++) {
		if (!b->subs[i].is_abstract && b->subs[i].ncfi > 0) {
			any = 1;
			break;
		}
	}
	if (!any)
		return;

	uint32_t sp_reg = (b->arch == D64_ARCH_X86_64) ? 7u : 31u;
	uint32_t ra_reg = (b->arch == D64_ARCH_X86_64) ? 16u : 30u;

	uint32_t cie = unit_begin(frame);
	buf_u32(frame, 0xffffffffu); /* CIE_id (DWARF32) */
	buf_u8(frame, 4u);           /* version 4 (64-bit address_size field) */
	buf_u8(frame, 0u);           /* augmentation "" */
	buf_u8(frame, 8u);           /* address_size = 8 */
	buf_u8(frame, 0u);           /* segment_selector_size = 0 */
	buf_uleb(frame, b->min_inst);
	buf_sleb(frame, -8);         /* data_alignment_factor = -8 */
	buf_uleb(frame, ra_reg);
	buf_u8(frame, DW_CFA_def_cfa);
	buf_uleb(frame, sp_reg);
	buf_uleb(frame, (b->arch == D64_ARCH_X86_64) ? 8u : 0u);
	if (b->arch == D64_ARCH_X86_64) {
		buf_u8(frame, DW_CFA_offset | ra_reg);
		buf_uleb(frame, 1u); /* rip saved at CFA - 8 */
	}
	pad8(frame, cie);
	unit_end(frame, cie);

	for (uint32_t i = 0; i < b->nsubs; i++) {
		const struct dwarf64_sub_rec *s = &b->subs[i];
		if (s->is_abstract || s->ncfi == 0)
			continue;
		uint32_t fde = unit_begin(frame);
		buf_u32(frame, cie);
		buf_u64(frame, s->low_pc);
		buf_u64(frame, s->high_pc - s->low_pc);

		struct dwarf64_cfi_row prev;
		memset(&prev, 0, sizeof prev);
		prev.addr = s->low_pc;
		prev.cfa_reg = sp_reg;
		prev.cfa_offset = (b->arch == D64_ARCH_X86_64) ? 8u : 0u;
		if (b->arch == D64_ARCH_X86_64) {
			prev.saved_mask = (1u << ra_reg);
			prev.at[ra_reg] = 1u;
		}

		for (uint32_t k = 0; k < s->ncfi; k++) {
			const struct dwarf64_cfi_row *c = &s->cfi[k];
			assert(c->addr >= prev.addr && (c->addr - prev.addr) % b->min_inst == 0);
			uint64_t adv = (c->addr - prev.addr) / b->min_inst;
			if (adv > 0 && adv < 64u) {
				buf_u8(frame, DW_CFA_advance_loc | (uint32_t)adv);
			} else if (adv >= 64u && adv < 256u) {
				buf_u8(frame, DW_CFA_advance_loc1);
				buf_u8(frame, (uint32_t)adv);
			} else if (adv >= 256u && adv < 65536u) {
				buf_u8(frame, DW_CFA_advance_loc2);
				buf_u16(frame, (uint32_t)adv);
			} else if (adv >= 65536u) {
				buf_u8(frame, DW_CFA_advance_loc4);
				buf_u32(frame, (uint32_t)adv);
			}

			if (c->cfa_reg != prev.cfa_reg && c->cfa_offset != prev.cfa_offset) {
				buf_u8(frame, DW_CFA_def_cfa);
				buf_uleb(frame, c->cfa_reg);
				buf_uleb(frame, c->cfa_offset);
			} else if (c->cfa_reg != prev.cfa_reg) {
				buf_u8(frame, DW_CFA_def_cfa_register);
				buf_uleb(frame, c->cfa_reg);
			} else if (c->cfa_offset != prev.cfa_offset) {
				buf_u8(frame, DW_CFA_def_cfa_offset);
				buf_uleb(frame, c->cfa_offset);
			}

			for (uint32_t r = 0; r < D64_CFI_REGS; r++) {
				int was = (int)((prev.saved_mask >> r) & 1u);
				int is = (int)((c->saved_mask >> r) & 1u);
				if (is && (!was || prev.at[r] != c->at[r])) {
					buf_u8(frame, DW_CFA_offset | r);
					buf_uleb(frame, c->at[r]);
				} else if (was && !is) {
					buf_u8(frame, DW_CFA_restore | r);
				}
			}
			prev = *c;
		}
		pad8(frame, fde);
		unit_end(frame, fde);
	}
}

/* ---- .debug_info DIE emitters -------------------------------------------- */

struct emit_ctx {
	const struct dwarf64_builder *b;
	struct d64_buf *info;
	struct abbrev_tab *ab;
	struct d64_strtab *str;
	struct patch_list *patches;
	uint32_t cu_start;
	uint32_t *type_offs;
	uint32_t *sub_offs;
	uint32_t *var_offs;
};

static void emit_type_die(struct emit_ctx *ctx, uint32_t tid)
{
	const struct dwarf64_type_rec *t = &ctx->b->types[tid];
	ctx->type_offs[tid] = ctx->info->n - ctx->cu_start;

	struct abbrev_spec sp;
	memset(&sp, 0, sizeof sp);

	switch (t->kind) {
	case D64K_VOID:
		sp.tag = DW_TAG_unspecified_type;
		spec_add(&sp, DW_AT_name, DW_FORM_strp);
		buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
		buf_u32(ctx->info, strtab_add(ctx->str, t->name));
		return;

	case D64K_BASE:
		sp.tag = DW_TAG_base_type;
		spec_add(&sp, DW_AT_name, DW_FORM_strp);
		spec_add(&sp, DW_AT_encoding, DW_FORM_data1);
		spec_add(&sp, DW_AT_byte_size, DW_FORM_udata);
		buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
		buf_u32(ctx->info, strtab_add(ctx->str, t->name));
		buf_u8(ctx->info, t->encoding);
		buf_uleb(ctx->info, t->byte_size);
		return;

	case D64K_PTR:
		sp.tag = DW_TAG_pointer_type;
		spec_add(&sp, DW_AT_byte_size, DW_FORM_udata);
		if (t->ref_ty != D64_NO_TYPE &&
		    ctx->b->types[t->ref_ty].kind != D64K_VOID)
			spec_add(&sp, DW_AT_type, DW_FORM_ref4);
		buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
		buf_uleb(ctx->info, t->byte_size);
		if (t->ref_ty != D64_NO_TYPE &&
		    ctx->b->types[t->ref_ty].kind != D64K_VOID)
			emit_ref4_patch(ctx->info, ctx->patches, PATCH_TYPE, t->ref_ty);
		return;

	case D64K_TYPEDEF:
		sp.tag = DW_TAG_typedef;
		spec_add(&sp, DW_AT_name, DW_FORM_strp);
		if (t->ref_ty != D64_NO_TYPE)
			spec_add(&sp, DW_AT_type, DW_FORM_ref4);
		buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
		buf_u32(ctx->info, strtab_add(ctx->str, t->name));
		if (t->ref_ty != D64_NO_TYPE)
			emit_ref4_patch(ctx->info, ctx->patches, PATCH_TYPE, t->ref_ty);
		return;

	case D64K_STRUCT:
	case D64K_UNION:
		sp.tag = (t->kind == D64K_UNION) ? DW_TAG_union_type : DW_TAG_structure_type;
		sp.has_children = t->nitems > 0 ? 1u : 0u;
		if (t->name)
			spec_add(&sp, DW_AT_name, DW_FORM_strp);
		spec_add(&sp, DW_AT_byte_size, DW_FORM_udata);
		buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
		if (t->name)
			buf_u32(ctx->info, strtab_add(ctx->str, t->name));
		buf_uleb(ctx->info, t->byte_size);
		if (t->nitems > 0) {
			struct abbrev_spec msp;
			memset(&msp, 0, sizeof msp);
			msp.tag = DW_TAG_member;
			spec_add(&msp, DW_AT_name, DW_FORM_strp);
			spec_add(&msp, DW_AT_type, DW_FORM_ref4);
			if (t->kind == D64K_STRUCT)
				spec_add(&msp, DW_AT_data_member_location, DW_FORM_udata);
			uint32_t mcode = abbrev_intern(ctx->ab, &msp);
			for (uint32_t i = 0; i < t->nitems; i++) {
				buf_uleb(ctx->info, mcode);
				buf_u32(ctx->info, strtab_add(ctx->str, t->fields[i].name));
				emit_ref4_patch(ctx->info, ctx->patches, PATCH_TYPE,
						t->fields[i].type_id);
				if (t->kind == D64K_STRUCT)
					buf_uleb(ctx->info, t->fields[i].byte_offset);
			}
			buf_u8(ctx->info, 0u);
		}
		return;

	case D64K_BITS:
		sp.tag = DW_TAG_structure_type;
		sp.has_children = t->nitems > 0 ? 1u : 0u;
		if (t->name)
			spec_add(&sp, DW_AT_name, DW_FORM_strp);
		spec_add(&sp, DW_AT_byte_size, DW_FORM_udata);
		buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
		if (t->name)
			buf_u32(ctx->info, strtab_add(ctx->str, t->name));
		buf_uleb(ctx->info, t->byte_size);
		if (t->nitems > 0) {
			struct abbrev_spec bsp;
			memset(&bsp, 0, sizeof bsp);
			bsp.tag = DW_TAG_member;
			spec_add(&bsp, DW_AT_name, DW_FORM_strp);
			spec_add(&bsp, DW_AT_type, DW_FORM_ref4);
			spec_add(&bsp, DW_AT_bit_size, DW_FORM_udata);
			spec_add(&bsp, DW_AT_data_bit_offset, DW_FORM_udata);
			uint32_t bcode = abbrev_intern(ctx->ab, &bsp);
			for (uint32_t i = 0; i < t->nitems; i++) {
				buf_uleb(ctx->info, bcode);
				buf_u32(ctx->info, strtab_add(ctx->str, t->bitfields[i].name));
				emit_ref4_patch(ctx->info, ctx->patches, PATCH_TYPE, t->ref_ty);
				buf_uleb(ctx->info, t->bitfields[i].bit_size);
				buf_uleb(ctx->info, t->bitfields[i].bit_offset);
			}
			buf_u8(ctx->info, 0u);
		}
		return;

	case D64K_ARRAY: {
		sp.tag = DW_TAG_array_type;
		sp.has_children = 1u;
		if (t->name)
			spec_add(&sp, DW_AT_name, DW_FORM_strp);
		spec_add(&sp, DW_AT_type, DW_FORM_ref4);
		buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
		if (t->name)
			buf_u32(ctx->info, strtab_add(ctx->str, t->name));
		emit_ref4_patch(ctx->info, ctx->patches, PATCH_TYPE, t->ref_ty);

		struct abbrev_spec sr;
		memset(&sr, 0, sizeof sr);
		sr.tag = DW_TAG_subrange_type;
		spec_add(&sr, DW_AT_type, DW_FORM_ref4);
		spec_add(&sr, DW_AT_count, DW_FORM_udata);
		buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sr));
		emit_ref4_patch(ctx->info, ctx->patches, PATCH_TYPE,
				ctx->b->base_ids[D64_BASE_USIZE]);
		buf_uleb(ctx->info, t->count);
		buf_u8(ctx->info, 0u);
		return;
	}

	case D64K_ENUM:
		sp.tag = DW_TAG_enumeration_type;
		sp.has_children = t->nitems > 0 ? 1u : 0u;
		spec_add(&sp, DW_AT_name, DW_FORM_strp);
		spec_add(&sp, DW_AT_type, DW_FORM_ref4);
		spec_add(&sp, DW_AT_byte_size, DW_FORM_udata);
		buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
		buf_u32(ctx->info, strtab_add(ctx->str, t->name));
		emit_ref4_patch(ctx->info, ctx->patches, PATCH_TYPE, t->ref_ty);
		buf_uleb(ctx->info, t->byte_size);
		if (t->nitems > 0) {
			struct abbrev_spec esp;
			memset(&esp, 0, sizeof esp);
			esp.tag = DW_TAG_enumerator;
			spec_add(&esp, DW_AT_name, DW_FORM_strp);
			spec_add(&esp, DW_AT_const_value, DW_FORM_sdata);
			uint32_t ecode = abbrev_intern(ctx->ab, &esp);
			for (uint32_t i = 0; i < t->nitems; i++) {
				buf_uleb(ctx->info, ecode);
				buf_u32(ctx->info, strtab_add(ctx->str, t->enumerators[i].name));
				buf_sleb(ctx->info, t->enumerators[i].value);
			}
			buf_u8(ctx->info, 0u);
		}
		return;

	case D64K_TAGGED_ENUM: {
		sp.tag = DW_TAG_structure_type;
		sp.has_children = 1u;
		spec_add(&sp, DW_AT_name, DW_FORM_strp);
		spec_add(&sp, DW_AT_byte_size, DW_FORM_udata);
		buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
		buf_u32(ctx->info, strtab_add(ctx->str, t->name));
		buf_uleb(ctx->info, t->byte_size);

		/* DW_TAG_variant_part with DW_AT_discr pointing to its $tag member. */
		struct abbrev_spec vp;
		memset(&vp, 0, sizeof vp);
		vp.tag = DW_TAG_variant_part;
		vp.has_children = 1u;
		spec_add(&vp, DW_AT_discr, DW_FORM_ref4);
		buf_uleb(ctx->info, abbrev_intern(ctx->ab, &vp));
		uint32_t discr_patch_at = ctx->info->n;
		buf_u32(ctx->info, 0u);

		/* Discriminant member DIE (immediately follows DW_TAG_variant_part). */
		uint32_t discr_cu_off = ctx->info->n - ctx->cu_start;
		buf_put_u32_at(ctx->info, discr_patch_at, discr_cu_off);

		struct abbrev_spec msp;
		memset(&msp, 0, sizeof msp);
		msp.tag = DW_TAG_member;
		spec_add(&msp, DW_AT_name, DW_FORM_strp);
		spec_add(&msp, DW_AT_type, DW_FORM_ref4);
		spec_add(&msp, DW_AT_data_member_location, DW_FORM_udata);
		uint32_t mcode = abbrev_intern(ctx->ab, &msp);
		buf_uleb(ctx->info, mcode);
		buf_u32(ctx->info, strtab_add(ctx->str, "$tag"));
		emit_ref4_patch(ctx->info, ctx->patches, PATCH_TYPE, t->ref_ty);
		buf_uleb(ctx->info, 0u);

		for (uint32_t i = 0; i < t->nitems; i++) {
			const struct d64_variant_copy *v = &t->variants[i];
			struct abbrev_spec vsp;
			memset(&vsp, 0, sizeof vsp);
			vsp.tag = DW_TAG_variant;
			vsp.has_children = v->nfields > 0 ? 1u : 0u;
			spec_add(&vsp, DW_AT_discr_value, DW_FORM_udata);
			buf_uleb(ctx->info, abbrev_intern(ctx->ab, &vsp));
			buf_uleb(ctx->info, v->discr_value);
			if (v->nfields > 0) {
				for (uint32_t j = 0; j < v->nfields; j++) {
					buf_uleb(ctx->info, mcode);
					buf_u32(ctx->info,
						strtab_add(ctx->str, v->fields[j].name));
					emit_ref4_patch(ctx->info, ctx->patches, PATCH_TYPE,
							v->fields[j].type_id);
					buf_uleb(ctx->info, v->fields[j].byte_offset);
				}
				buf_u8(ctx->info, 0u);
			}
		}
		buf_u8(ctx->info, 0u); /* end variant_part children */
		buf_u8(ctx->info, 0u); /* end structure_type children */
		return;
	}
	}
}

static void emit_var_die(struct emit_ctx *ctx, uint32_t var_id)
{
	const struct dwarf64_var *v = &ctx->b->vars[var_id].v;
	ctx->var_offs[var_id] = ctx->info->n - ctx->cu_start;

	struct abbrev_spec sp;
	memset(&sp, 0, sizeof sp);
	sp.tag = v->is_param ? DW_TAG_formal_parameter : DW_TAG_variable;

	int has_origin = (v->abstract_var != D64_NO_VAR);
	if (has_origin) {
		spec_add(&sp, DW_AT_abstract_origin, DW_FORM_ref4);
	} else {
		if (v->name)
			spec_add(&sp, DW_AT_name, DW_FORM_strp);
		if (v->decl_file != D64_NO_FILE)
			spec_add(&sp, DW_AT_decl_file, DW_FORM_udata);
		if (v->decl_line > 0)
			spec_add(&sp, DW_AT_decl_line, DW_FORM_udata);
		if (v->type_id != D64_NO_TYPE)
			spec_add(&sp, DW_AT_type, DW_FORM_ref4);
	}
	if (v->loc.kind != D64_LOC_NONE)
		spec_add(&sp, DW_AT_location, DW_FORM_exprloc);

	buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
	if (has_origin) {
		emit_ref4_patch(ctx->info, ctx->patches, PATCH_VAR, v->abstract_var);
	} else {
		if (v->name)
			buf_u32(ctx->info, strtab_add(ctx->str, v->name));
		if (v->decl_file != D64_NO_FILE)
			buf_uleb(ctx->info, v->decl_file);
		if (v->decl_line > 0)
			buf_uleb(ctx->info, v->decl_line);
		if (v->type_id != D64_NO_TYPE)
			emit_ref4_patch(ctx->info, ctx->patches, PATCH_TYPE, v->type_id);
	}
	if (v->loc.kind != D64_LOC_NONE)
		emit_exprloc(ctx->info, &v->loc);
}

static int inline_has_children(const struct dwarf64_builder *b, uint32_t inline_id)
{
	for (uint32_t i = 0; i < b->nvars; i++)
		if (b->vars[i].owner_inline == inline_id)
			return 1;
	for (uint32_t i = 0; i < b->ninlines; i++)
		if (b->inlines[i].parent_inline == inline_id)
			return 1;
	return 0;
}

static void emit_inline_die(struct emit_ctx *ctx, uint32_t inline_id)
{
	const struct dwarf64_inline_rec *in = &ctx->b->inlines[inline_id];
	int children = inline_has_children(ctx->b, inline_id);

	struct abbrev_spec sp;
	memset(&sp, 0, sizeof sp);
	sp.tag = DW_TAG_inlined_subroutine;
	sp.has_children = children ? 1u : 0u;
	spec_add(&sp, DW_AT_abstract_origin, DW_FORM_ref4);
	spec_add(&sp, DW_AT_low_pc, DW_FORM_addr);
	spec_add(&sp, DW_AT_high_pc, DW_FORM_data8);
	if (in->call_file != D64_NO_FILE)
		spec_add(&sp, DW_AT_call_file, DW_FORM_udata);
	if (in->call_line > 0)
		spec_add(&sp, DW_AT_call_line, DW_FORM_udata);
	if (in->call_col > 0)
		spec_add(&sp, DW_AT_call_column, DW_FORM_udata);

	buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
	emit_ref4_patch(ctx->info, ctx->patches, PATCH_SUB, in->abstract_sub);
	buf_u64(ctx->info, in->low_pc);
	buf_u64(ctx->info, in->high_pc - in->low_pc);
	if (in->call_file != D64_NO_FILE)
		buf_uleb(ctx->info, in->call_file);
	if (in->call_line > 0)
		buf_uleb(ctx->info, in->call_line);
	if (in->call_col > 0)
		buf_uleb(ctx->info, in->call_col);

	if (children) {
		for (uint32_t i = 0; i < ctx->b->nvars; i++)
			if (ctx->b->vars[i].owner_inline == inline_id)
				emit_var_die(ctx, i);
		for (uint32_t i = 0; i < ctx->b->ninlines; i++)
			if (ctx->b->inlines[i].parent_inline == inline_id)
				emit_inline_die(ctx, i);
		buf_u8(ctx->info, 0u);
	}
}

static int sub_has_children(const struct dwarf64_builder *b, uint32_t sub_id)
{
	for (uint32_t i = 0; i < b->nvars; i++)
		if (b->vars[i].owner_sub == sub_id)
			return 1;
	for (uint32_t i = 0; i < b->ninlines; i++)
		if (b->inlines[i].parent_sub == sub_id && b->inlines[i].parent_inline == D64_NO_SUB)
			return 1;
	return 0;
}

static void emit_sub_die(struct emit_ctx *ctx, uint32_t sub_id)
{
	const struct dwarf64_sub_rec *s = &ctx->b->subs[sub_id];
	ctx->sub_offs[sub_id] = ctx->info->n - ctx->cu_start;
	int children = sub_has_children(ctx->b, sub_id);

	int has_ret = (s->ret_type_id != D64_NO_TYPE &&
		       ctx->b->types[s->ret_type_id].kind != D64K_VOID);

	struct abbrev_spec sp;
	memset(&sp, 0, sizeof sp);
	sp.tag = DW_TAG_subprogram;
	sp.has_children = children ? 1u : 0u;
	spec_add(&sp, DW_AT_name, DW_FORM_strp);
	if (s->decl_file != D64_NO_FILE)
		spec_add(&sp, DW_AT_decl_file, DW_FORM_udata);
	if (s->decl_line > 0)
		spec_add(&sp, DW_AT_decl_line, DW_FORM_udata);
	if (s->decl_col > 0)
		spec_add(&sp, DW_AT_decl_column, DW_FORM_udata);
	if (has_ret)
		spec_add(&sp, DW_AT_type, DW_FORM_ref4);
	if (s->is_abstract) {
		spec_add(&sp, DW_AT_inline, DW_FORM_data1);
	} else {
		if (s->is_external)
			spec_add(&sp, DW_AT_external, DW_FORM_flag_present);
		spec_add(&sp, DW_AT_low_pc, DW_FORM_addr);
		spec_add(&sp, DW_AT_high_pc, DW_FORM_data8);
		spec_add(&sp, DW_AT_frame_base, DW_FORM_exprloc);
	}

	buf_uleb(ctx->info, abbrev_intern(ctx->ab, &sp));
	buf_u32(ctx->info, strtab_add(ctx->str, s->name));
	if (s->decl_file != D64_NO_FILE)
		buf_uleb(ctx->info, s->decl_file);
	if (s->decl_line > 0)
		buf_uleb(ctx->info, s->decl_line);
	if (s->decl_col > 0)
		buf_uleb(ctx->info, s->decl_col);
	if (has_ret)
		emit_ref4_patch(ctx->info, ctx->patches, PATCH_TYPE, s->ret_type_id);
	if (s->is_abstract) {
		buf_u8(ctx->info, DW_INL_inlined);
	} else {
		buf_u64(ctx->info, s->low_pc);
		buf_u64(ctx->info, s->high_pc - s->low_pc);
		emit_exprloc_reg(ctx->info, ctx->b->frame_reg);
	}

	if (children) {
		for (uint32_t i = 0; i < ctx->b->nvars; i++)
			if (ctx->b->vars[i].owner_sub == sub_id)
				emit_var_die(ctx, i);
		for (uint32_t i = 0; i < ctx->b->ninlines; i++)
			if (ctx->b->inlines[i].parent_sub == sub_id &&
			    ctx->b->inlines[i].parent_inline == D64_NO_SUB)
				emit_inline_die(ctx, i);
		buf_u8(ctx->info, 0u);
	}
}

int dwarf64_encode(const struct dwarf64_builder *b, struct dwarf64_bundle *out)
{
	if (!b || !b->a || !out)
		return -1;
	memset(out, 0, sizeof *out);

	struct d64_buf abbrev = {b->a, NULL, 0, 0};
	struct d64_buf info = {b->a, NULL, 0, 0};
	struct d64_buf line = {b->a, NULL, 0, 0};
	struct d64_buf frame = {b->a, NULL, 0, 0};
	struct d64_strtab str, lstr;
	memset(&str, 0, sizeof str);
	memset(&lstr, 0, sizeof lstr);
	str.b.a = b->a;
	lstr.b.a = b->a;

	struct abbrev_tab ab = {b->a, NULL, 0, 0};
	struct patch_list patches = {b->a, NULL, 0, 0};

	/* 1. Encode .debug_line (also populates .debug_line_str). */
	encode_line_section(b, &line, &lstr);

	/* 2. Compute CU PC span across concrete subprograms. */
	uint64_t cu_lo = UINT64_MAX, cu_hi = 0;
	int has_pc = 0;
	for (uint32_t i = 0; i < b->nsubs; i++) {
		if (!b->subs[i].is_abstract && b->subs[i].high_pc > b->subs[i].low_pc) {
			if (b->subs[i].low_pc < cu_lo)
				cu_lo = b->subs[i].low_pc;
			if (b->subs[i].high_pc > cu_hi)
				cu_hi = b->subs[i].high_pc;
			has_pc = 1;
		}
	}

	/* 3. Emit DWARF 5 64-bit Compile Unit into .debug_info. */
	uint32_t cu = unit_begin(&info);
	buf_u16(&info, 5u);            /* DWARF version 5 */
	buf_u8(&info, DW_UT_compile);  /* unit_type */
	buf_u8(&info, 8u);             /* address_size = 8 (64-bit) */
	buf_u32(&info, 0u);            /* debug_abbrev_offset */

	struct abbrev_spec cusp;
	memset(&cusp, 0, sizeof cusp);
	cusp.tag = DW_TAG_compile_unit;
	cusp.has_children = (b->ntypes > 0 || b->nsubs > 0) ? 1u : 0u;
	spec_add(&cusp, DW_AT_producer, DW_FORM_strp);
	spec_add(&cusp, DW_AT_language, DW_FORM_data2);
	spec_add(&cusp, DW_AT_name, DW_FORM_line_strp);
	spec_add(&cusp, DW_AT_comp_dir, DW_FORM_line_strp);
	if (has_pc) {
		spec_add(&cusp, DW_AT_low_pc, DW_FORM_addr);
		spec_add(&cusp, DW_AT_high_pc, DW_FORM_data8);
	}
	spec_add(&cusp, DW_AT_stmt_list, DW_FORM_sec_offset);

	buf_uleb(&info, abbrev_intern(&ab, &cusp));
	buf_u32(&info, strtab_add(&str, b->producer));
	buf_u16(&info, DW_LANG_C99);
	buf_u32(&info, strtab_add(&lstr, b->primary_file));
	buf_u32(&info, strtab_add(&lstr, b->comp_dir));
	if (has_pc) {
		buf_u64(&info, cu_lo);
		buf_u64(&info, cu_hi - cu_lo);
	}
	buf_u32(&info, 0u); /* offset 0 in .debug_line */

	struct emit_ctx ctx;
	memset(&ctx, 0, sizeof ctx);
	ctx.b = b;
	ctx.info = &info;
	ctx.ab = &ab;
	ctx.str = &str;
	ctx.patches = &patches;
	ctx.cu_start = cu;
	ctx.type_offs = (uint32_t *)arena_alloc(b->a, (b->ntypes + 1u) * sizeof *ctx.type_offs);
	ctx.sub_offs = (uint32_t *)arena_alloc(b->a, (b->nsubs + 1u) * sizeof *ctx.sub_offs);
	ctx.var_offs = (uint32_t *)arena_alloc(b->a, (b->nvars + 1u) * sizeof *ctx.var_offs);

	for (uint32_t i = 0; i < b->ntypes; i++)
		emit_type_die(&ctx, i);
	for (uint32_t i = 0; i < b->nsubs; i++)
		emit_sub_die(&ctx, i);

	if (cusp.has_children)
		buf_u8(&info, 0u);
	unit_end(&info, cu);

	/* 4. Patch all DW_FORM_ref4 forward/backward CU-relative references. */
	for (uint32_t i = 0; i < patches.n; i++) {
		const struct ref_patch *p = &patches.items[i];
		uint32_t target_off = 0;
		switch (p->kind) {
		case PATCH_TYPE:
			if (p->target_id >= b->ntypes)
				return -1;
			target_off = ctx.type_offs[p->target_id];
			break;
		case PATCH_SUB:
			if (p->target_id >= b->nsubs)
				return -1;
			target_off = ctx.sub_offs[p->target_id];
			break;
		case PATCH_VAR:
			if (p->target_id >= b->nvars)
				return -1;
			target_off = ctx.var_offs[p->target_id];
			break;
		}
		buf_put_u32_at(&info, p->at, target_off);
	}

	/* 5. Finalize .debug_abbrev and .debug_frame. */
	abbrev_encode(&ab, &abbrev);
	encode_frame_section(b, &frame);

	uint32_t n = 0;
	out->sects[n++] =
		(struct dwarf64_sect){".debug_abbrev", "__debug_abbrev", abbrev.b, abbrev.n, 1u};
	out->sects[n++] =
		(struct dwarf64_sect){".debug_info", "__debug_info", info.b, info.n, 1u};
	out->sects[n++] =
		(struct dwarf64_sect){".debug_str", "__debug_str", str.b.b, str.b.n, 1u};
	out->sects[n++] =
		(struct dwarf64_sect){".debug_line", "__debug_line", line.b, line.n, 1u};
	out->sects[n++] = (struct dwarf64_sect){
		".debug_line_str", "__debug_line_str", lstr.b.b, lstr.b.n, 1u};
	if (frame.n > 0)
		out->sects[n++] = (struct dwarf64_sect){
			".debug_frame", "__debug_frame", frame.b, frame.n, 8u};
	out->nsects = n;
	return 0;
}

uint32_t dwarf64_fill_elf64_sects(const struct dwarf64_bundle *bundle,
				  struct elf64_extra_sect *out, uint32_t max)
{
	if (!bundle || !out)
		return 0;
	uint32_t count = bundle->nsects < max ? bundle->nsects : max;
	for (uint32_t i = 0; i < count; i++) {
		out[i].name = bundle->sects[i].elf_name;
		out[i].bytes = bundle->sects[i].bytes;
		out[i].size = bundle->sects[i].size;
		out[i].type = ELF64_SHT_PROGBITS;
		out[i].flags = 0u;
		out[i].align = bundle->sects[i].align ? bundle->sects[i].align : 1u;
	}
	return count;
}

/* ---- Python-free Debugger Pretty-Printer Generator ----------------------- */

static const char *c_uint_type(uint8_t bytes)
{
	switch (bytes) {
	case 1:
		return "unsigned char";
	case 2:
		return "unsigned short";
	case 8:
		return "unsigned long long";
	default:
		return "unsigned int";
	}
}

static uint64_t field_mask(uint8_t width)
{
	return width >= 64u ? ~(uint64_t)0 : ((uint64_t)1 << width) - 1u;
}

static int write_gdb_script(FILE *out, const struct dwarf64_script_cfg *cfg)
{
	const char *target = (cfg && cfg->target_name) ? cfg->target_name : "mote-target";
	fprintf(out,
		"# Mote GDB init script for %s (generated by dwarf64; zero Python)\n"
		"# Commands: mote-reg, mote-pool, mote-str, mote-fd, mote-task\n\n",
		target);

	/* 1. mote-reg: generic MMIO register reader + per-register bit-field decoders. */
	fprintf(out,
		"define mote-reg\n"
		"  if $argc < 1\n"
		"    printf \"usage: mote-reg <addr> [width_bytes]\\n\"\n"
		"  else\n"
		"    set $mote_w = 4\n"
		"    if $argc >= 2\n"
		"      set $mote_w = $arg1\n"
		"    end\n"
		"    if $mote_w == 1\n"
		"      printf \"reg @0x%%llx = 0x%%02x\\n\", (unsigned long long)$arg0, *(unsigned char *)($arg0)\n"
		"    else\n"
		"      if $mote_w == 2\n"
		"        printf \"reg @0x%%llx = 0x%%04x\\n\", (unsigned long long)$arg0, *(unsigned short *)($arg0)\n"
		"      else\n"
		"        if $mote_w == 8\n"
		"          printf \"reg @0x%%llx = 0x%%016llx\\n\", (unsigned long long)$arg0, *(unsigned long long *)($arg0)\n"
		"        else\n"
		"          printf \"reg @0x%%llx = 0x%%08x\\n\", (unsigned long long)$arg0, *(unsigned int *)($arg0)\n"
		"        end\n"
		"      end\n"
		"    end\n"
		"  end\n"
		"end\n"
		"document mote-reg\n"
		"Reads a hardware register at ADDR (default 4 bytes). Also see mote-reg-<NAME>.\n"
		"end\n\n");

	for (uint32_t i = 0; cfg && i < cfg->nregs; i++) {
		const struct dwarf64_reg_desc *r = &cfg->regs[i];
		const char *ty = c_uint_type(r->byte_size);
		fprintf(out, "define mote-reg-%s\n", r->name);
		fprintf(out, "  set $mote_v = *(volatile %s *)0x%" PRIx64 "\n", ty, r->addr);
		fprintf(out,
			"  printf \"%s @0x%" PRIx64 " = 0x%%0%ullx\\n\", (unsigned long long)$mote_v\n",
			r->name, r->addr, (unsigned)(r->byte_size ? r->byte_size * 2u : 8u));
		for (uint32_t j = 0; j < r->nfields; j++) {
			const struct dwarf64_reg_field_desc *f = &r->fields[j];
			if (!f->name || strcmp(f->name, "_") == 0)
				continue;
			const char *acc = f->access ? f->access : "rw";
			fprintf(out,
				"  printf \"  %-16s [%u:%u] (%s) = 0x%%llx (%%llu)\\n\", "
				"(unsigned long long)(($mote_v >> %u) & 0x%" PRIx64 "ULL), "
				"(unsigned long long)(($mote_v >> %u) & 0x%" PRIx64 "ULL)\n",
				f->name, (unsigned)(f->lsb + f->width - 1u), (unsigned)f->lsb, acc,
				(unsigned)f->lsb, field_mask(f->width), (unsigned)f->lsb,
				field_mask(f->width));
		}
		fprintf(out,
			"end\n"
			"document mote-reg-%s\n"
			"Decodes manifest register %s at 0x%" PRIx64 " bit-field by bit-field.\n"
			"end\n\n",
			r->name, r->name, r->addr);
	}

	/* 2. mote-pool: relative & generational link decoder. */
	fprintf(out,
		"define mote-pool\n"
		"  if $argc < 3\n"
		"    printf \"usage: mote-pool <pool_base> <elem_size> <link_index> [gen]\\n\"\n"
		"  else\n"
		"    set $mote_addr = ((unsigned long long)$arg0) + ((unsigned long long)$arg2) * ((unsigned long long)$arg1)\n"
		"    if $argc >= 4\n"
		"      printf \"pool slot[%%llu] (gen=%%llu) @ 0x%%llx\\n\", (unsigned long long)$arg2, (unsigned long long)$arg3, $mote_addr\n"
		"    else\n"
		"      printf \"pool slot[%%llu] @ 0x%%llx\\n\", (unsigned long long)$arg2, $mote_addr\n"
		"    end\n"
		"    x/16xb $mote_addr\n"
		"  end\n"
		"end\n"
		"document mote-pool\n"
		"Resolves a relative link index inside a Mote Pool(T, N[, gen]) and dumps the slot.\n"
		"end\n\n");

	for (uint32_t i = 0; cfg && i < cfg->npools; i++) {
		const struct dwarf64_pool_desc *p = &cfg->pools[i];
		uint64_t idx_mask = field_mask(p->link_bits ? p->link_bits : 16u);
		fprintf(out, "define mote-pool-%s\n", p->name);
		if (p->base_addr != 0) {
			fprintf(out, "  set $mote_base = 0x%" PRIx64 "ULL\n", p->base_addr);
			fprintf(out, "  set $mote_raw = (unsigned long long)($arg0)\n");
		} else {
			fprintf(out, "  set $mote_base = (unsigned long long)($arg0)\n");
			fprintf(out, "  set $mote_raw = (unsigned long long)($arg1)\n");
		}
		fprintf(out, "  set $mote_idx = $mote_raw & 0x%" PRIx64 "ULL\n", idx_mask);
		if (p->gen_bits > 0) {
			fprintf(out, "  set $mote_gen = ($mote_raw >> %u) & 0x%" PRIx64 "ULL\n",
				(unsigned)p->link_bits, field_mask(p->gen_bits));
		}
		fprintf(out, "  if $mote_idx >= %u\n", p->capacity);
		fprintf(out,
			"    printf \"%s: invalid relative link index %%llu (cap=%u)\\n\", $mote_idx\n",
			p->name, p->capacity);
		fprintf(out, "  else\n");
		fprintf(out, "    set $mote_elem = $mote_base + $mote_idx * %u\n", p->elem_size);
		if (p->gen_bits > 0) {
			fprintf(out,
				"    printf \"%s[%%llu] gen=%%llu (%s) @ 0x%%llx\\n\", "
				"$mote_idx, $mote_gen, $mote_elem\n",
				p->name, p->elem_type ? p->elem_type : "T");
		} else {
			fprintf(out,
				"    printf \"%s[%%llu] (%s) @ 0x%%llx\\n\", "
				"$mote_idx, $mote_elem\n",
				p->name, p->elem_type ? p->elem_type : "T");
		}
		if (p->elem_type)
			fprintf(out, "    print *(%s *)$mote_elem\n", p->elem_type);
		else
			fprintf(out, "    x/%uxb $mote_elem\n", p->elem_size);
		fprintf(out,
			"  end\n"
			"end\n"
			"document mote-pool-%s\n"
			"Decodes a relative link in pool %s (elem=%s, stride=%u, cap=%u).\n"
			"end\n\n",
			p->name, p->name, p->elem_type ? p->elem_type : "T", p->elem_size,
			p->capacity);
	}

	/* 3. mote-str: prints Mote Str / &[u8] { ptr, len }. */
	fprintf(out,
		"define mote-str\n"
		"  if $argc < 1\n"
		"    printf \"usage: mote-str <str_expr>\\n\"\n"
		"  else\n"
		"    set $mote_p = ($arg0).ptr\n"
		"    set $mote_n = (unsigned long long)($arg0).len\n"
		"    printf \"Str(len=%%llu, ptr=0x%%llx) = \\\"%%.*s\\\"\\n\", $mote_n, (unsigned long long)$mote_p, (int)$mote_n, (const char *)$mote_p\n"
		"  end\n"
		"end\n"
		"document mote-str\n"
		"Prints a Mote Str or &[u8] slice (ptr, len, and exact byte range).\n"
		"end\n\n");

	/* 4. mote-fd: prints affine Fd { raw }. */
	fprintf(out,
		"define mote-fd\n"
		"  if $argc < 1\n"
		"    printf \"usage: mote-fd <fd_expr>\\n\"\n"
		"  else\n"
		"    set $mote_fd = (int)($arg0).raw\n"
		"    if $mote_fd >= 0\n"
		"      printf \"Fd(raw=%%d, state=open)\\n\", $mote_fd\n"
		"    else\n"
		"      printf \"Fd(raw=%%d, state=closed)\\n\", $mote_fd\n"
		"    end\n"
		"  end\n"
		"end\n"
		"document mote-fd\n"
		"Prints a Mote affine Fd value and its open/closed state.\n"
		"end\n\n");

	/* 5. mote-task: inspects async <fn>$state structs. */
	fprintf(out,
		"define mote-task\n"
		"  if $argc < 1\n"
		"    printf \"usage: mote-task <state_ptr>\\n\"\n"
		"  else\n"
		"    printf \"task @0x%%llx $state=%%u\\n\", (unsigned long long)($arg0), (unsigned)(*($arg0)).$state\n"
		"    print *($arg0)\n"
		"  end\n"
		"end\n"
		"document mote-task\n"
		"Prints an async task's $state discriminant and live locals across await points.\n"
		"end\n\n");

	for (uint32_t i = 0; cfg && i < cfg->ntasks; i++) {
		const struct dwarf64_task_desc *t = &cfg->tasks[i];
		fprintf(out,
			"define mote-task-%s\n"
			"  set $mote_st = (unsigned char *)($arg0)\n"
			"  printf \"%s$state @0x%%llx (size=%u) $state=%%u\\n\", "
			"(unsigned long long)$mote_st, (unsigned)(*$mote_st)\n",
			t->name, t->name, t->state_size);
		for (uint32_t j = 0; j < t->nfields; j++) {
			const struct dwarf64_task_field_desc *f = &t->fields[j];
			fprintf(out,
				"  printf \"  +%u %-16s (%s) @0x%%llx\\n\", "
				"(unsigned long long)($mote_st + %u)\n",
				f->offset, f->name, f->type_name ? f->type_name : "?", f->offset);
		}
		fprintf(out,
			"end\n"
			"document mote-task-%s\n"
			"Inspects async task %s$state slots at their exact frame offsets.\n"
			"end\n\n",
			t->name, t->name);
	}

	return ferror(out) ? -1 : 0;
}

static int write_lldb_script(FILE *out, const struct dwarf64_script_cfg *cfg)
{
	const char *target = (cfg && cfg->target_name) ? cfg->target_name : "mote-target";
	fprintf(out,
		"# Mote LLDB init script for %s (generated by dwarf64; zero Python)\n"
		"# Aliases: mote-reg, mote-pool, mote-str, mote-fd, mote-task\n\n",
		target);

	fprintf(out,
		"command alias mote-reg memory read --size 4 --format x --count 1\n"
		"command alias mote-pool memory read --size 1 --format x --count 16\n"
		"command alias mote-str expression --\n"
		"command alias mote-fd expression --format d --\n"
		"command alias mote-task frame variable -L\n\n");

	for (uint32_t i = 0; cfg && i < cfg->nregs; i++) {
		const struct dwarf64_reg_desc *r = &cfg->regs[i];
		uint8_t sz = r->byte_size ? r->byte_size : 4u;
		const char *ty = c_uint_type(sz);
		fprintf(out,
			"command alias mote-reg-%s memory read --size %u --format x --count 1 0x%" PRIx64
			"\n",
			r->name, (unsigned)sz, r->addr);
		for (uint32_t j = 0; j < r->nfields; j++) {
			const struct dwarf64_reg_field_desc *f = &r->fields[j];
			if (!f->name || strcmp(f->name, "_") == 0)
				continue;
			fprintf(out,
				"command alias mote-reg-%s-%s expression --format d -- "
				"((*(volatile %s *)0x%" PRIx64 ") >> %u) & 0x%" PRIx64 "ULL\n",
				r->name, f->name, ty, r->addr, (unsigned)f->lsb,
				field_mask(f->width));
		}
	}

	for (uint32_t i = 0; cfg && i < cfg->npools; i++) {
		const struct dwarf64_pool_desc *p = &cfg->pools[i];
		if (p->base_addr != 0) {
			fprintf(out,
				"command alias mote-pool-%s expression -- (%s *)(0x%" PRIx64
				"ULL + %uULL * (unsigned long long)\n",
				p->name, p->elem_type ? p->elem_type : "unsigned char",
				p->base_addr, p->elem_size);
		} else {
			fprintf(out,
				"command alias mote-pool-%s memory read --size %u --format x --count 1\n",
				p->name, p->elem_size ? p->elem_size : 1u);
		}
	}

	for (uint32_t i = 0; cfg && i < cfg->ntasks; i++) {
		const struct dwarf64_task_desc *t = &cfg->tasks[i];
		fprintf(out, "command alias mote-task-%s expression -- *(%s$state *)\n", t->name,
			t->name);
	}

	return ferror(out) ? -1 : 0;
}

int dwarf64_write_debug_script(FILE *out, const struct dwarf64_script_cfg *cfg,
			       enum dwarf64_debugger dbg)
{
	if (!out)
		return -1;
	if (dbg == D64_DBG_LLDB)
		return write_lldb_script(out, cfg);
	return write_gdb_script(out, cfg);
}
