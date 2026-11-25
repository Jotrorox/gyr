#ifndef MOTE_DWARF64_H
#define MOTE_DWARF64_H

/* Full 64-bit DWARF 5 debug information emitter & debugger pretty-printer
 * script generator (Phase 4, Task 85 Part A, docs/dwarf64.md).
 *
 * Emits 64-bit DWARF 5 sections directly reusable in Linux ELF64
 * (elf64_extra_sect) and macOS Mach-O __DWARF / .dSYM bundles:
 *   - .debug_abbrev   (__debug_abbrev)
 *   - .debug_info     (__debug_info)
 *   - .debug_str      (__debug_str)
 *   - .debug_line     (__debug_line)
 *   - .debug_line_str (__debug_line_str)
 *   - .debug_frame    (__debug_frame)
 *
 * Covers every Mote type (base types, structs/unions, bit-field `bits` structs,
 * fixed arrays, slices/Str, data-stack growing arrays, relative/generational
 * links, affine Fd, C-like and tagged-union enums, and async `<fn>$state`
 * structs), concrete and abstract subprograms, formal parameters and locals
 * with DWARF location expressions, nested inlined await chains
 * (DW_TAG_inlined_subroutine), 64-bit line tables (parameterised min_inst),
 * 64-bit call frame information, and Python-free GDB & LLDB pretty-printer
 * scripts. */

#include "arena.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct elf64_extra_sect;

#define D64_NO_TYPE UINT32_MAX
#define D64_NO_FILE UINT32_MAX
#define D64_NO_SUB  UINT32_MAX
#define D64_NO_VAR  UINT32_MAX
#define D64_MAX_SECTS 6u
#define D64_CFI_REGS  32u

enum dwarf64_arch {
	D64_ARCH_AARCH64 = 1, /* min_inst = 4, fp = x29 (reg 29), sp = 31, lr = 30 */
	D64_ARCH_X86_64 = 2,  /* min_inst = 1, fp = rbp (reg 6),  sp = 7,  rip = 16 */
};

enum dwarf64_base_kind {
	D64_BASE_VOID = 0,
	D64_BASE_BOOL,
	D64_BASE_U8,
	D64_BASE_U16,
	D64_BASE_U32,
	D64_BASE_U64,
	D64_BASE_USIZE,
	D64_BASE_I8,
	D64_BASE_I16,
	D64_BASE_I32,
	D64_BASE_I64,
	D64_BASE_ISIZE,
	D64_BASE_F32,
	D64_BASE_F64,
	D64_BASE__COUNT
};

/* Struct/union/async-state member descriptor. */
struct dwarf64_field {
	const char *name;
	uint32_t type_id;
	uint32_t byte_offset;
};

/* Bit-field member descriptor for Mote `bits(uN)` structs. */
struct dwarf64_bitfield {
	const char *name;
	uint32_t bit_offset; /* DW_AT_data_bit_offset from struct start (LSB = 0) */
	uint32_t bit_size;   /* DW_AT_bit_size */
};

/* Unit enumerator for C-like enums. */
struct dwarf64_enumerator {
	const char *name;
	int64_t value;
};

/* Payload variant for tagged-union enums (DW_TAG_variant_part). */
struct dwarf64_variant {
	const char *name; /* optional variant label for documentation/fields */
	uint64_t discr_value;
	const struct dwarf64_field *fields;
	uint32_t nfields;
};

/* DWARF 5 location expression descriptor for variables and parameters. */
enum dwarf64_loc_kind {
	D64_LOC_NONE = 0,
	D64_LOC_REG,         /* DW_OP_regN / DW_OP_regx */
	D64_LOC_FBREG,       /* DW_OP_fbreg sleb(offset) */
	D64_LOC_BREG,        /* DW_OP_bregN sleb(offset) / DW_OP_bregx */
	D64_LOC_ADDR,        /* DW_OP_addr u64(addr) */
	D64_LOC_FBREG_DEREF, /* DW_OP_fbreg sleb(offset); DW_OP_deref; [DW_OP_plus_uconst member_off] */
};

struct dwarf64_loc {
	enum dwarf64_loc_kind kind;
	uint32_t reg;
	int64_t offset;
	uint64_t addr;        /* D64_LOC_ADDR */
	uint64_t member_off;  /* D64_LOC_FBREG_DEREF */
};

/* Formal parameter or local variable inside a subprogram or inlined subroutine. */
struct dwarf64_var {
	const char *name;
	uint32_t type_id;        /* D64_NO_TYPE if inherited from abstract_origin */
	uint32_t decl_file;      /* 0-based file index, or D64_NO_FILE */
	uint32_t decl_line;
	uint8_t is_param;        /* 1 = DW_TAG_formal_parameter, 0 = DW_TAG_variable */
	uint32_t abstract_var;   /* optional abstract var ID (DW_AT_abstract_origin) or D64_NO_VAR */
	struct dwarf64_loc loc;
};

/* Line table row (64-bit address). */
#define D64_ROW_PROLOGUE_END 1u
struct dwarf64_line_row {
	uint64_t addr;
	uint32_t size;
	uint32_t file;  /* 0-based index into CU file table, or D64_NO_FILE */
	uint32_t line;  /* 1-based */
	uint32_t col;   /* 1-based (or 0) */
	uint8_t flags;
};

/* 64-bit call-frame row (CFA = cfa_reg + cfa_offset; saved regs at CFA - 8 * at[r]). */
struct dwarf64_cfi_row {
	uint64_t addr;
	uint32_t cfa_reg;    /* DWARF reg number (e.g. 31=sp, 29=x29 on AArch64; 7=rsp, 6=rbp on x86-64) */
	uint32_t cfa_offset; /* byte offset from cfa_reg */
	uint32_t saved_mask; /* bit r set => register r saved at CFA - 8 * at[r] */
	uint8_t at[D64_CFI_REGS];
};

/* Opaque internal storage held inside struct dwarf64_builder. */
struct dwarf64_type_rec;
struct dwarf64_sub_rec;
struct dwarf64_inline_rec;
struct dwarf64_var_rec;

struct dwarf64_builder {
	arena *a;
	enum dwarf64_arch arch;
	uint8_t min_inst;       /* 4 for AArch64, 1 for x86-64 */
	uint32_t frame_reg;     /* DW_OP_reg29 (AArch64) or DW_OP_reg6 (x86-64) */
	const char *producer;
	const char *comp_dir;
	const char *primary_file;

	/* Source file table (index 0 = primary_file). */
	const char **files;
	uint32_t nfiles, cap_files;

	/* Registered types (IDs 0..ntypes-1). */
	uint32_t base_ids[D64_BASE__COUNT];
	struct dwarf64_type_rec *types;
	uint32_t ntypes, cap_types;

	/* Registered subprograms (abstract and concrete, IDs 0..nsubs-1). */
	struct dwarf64_sub_rec *subs;
	uint32_t nsubs, cap_subs;

	/* Registered inlined subroutines (IDs 0..ninlines-1). */
	struct dwarf64_inline_rec *inlines;
	uint32_t ninlines, cap_inlines;

	/* Global pool of variable/parameter records (IDs 0..nvars-1). */
	struct dwarf64_var_rec *vars;
	uint32_t nvars, cap_vars;

	/* Line rows (in ascending address order per sequence). */
	struct dwarf64_line_row *rows;
	uint32_t nrows, cap_rows;
};

/* Encoded debug section suitable for both ELF64 and Mach-O __DWARF. */
struct dwarf64_sect {
	const char *elf_name;   /* e.g. ".debug_info" */
	const char *macho_name; /* e.g. "__debug_info" */
	uint8_t *bytes;
	uint32_t size;
	uint32_t align;
};

struct dwarf64_bundle {
	struct dwarf64_sect sects[D64_MAX_SECTS];
	uint32_t nsects;
};

/* Initializes a 64-bit DWARF 5 compile unit builder. */
void dwarf64_init(struct dwarf64_builder *b, arena *a, enum dwarf64_arch arch,
		  const char *producer, const char *comp_dir, const char *primary_file);

/* Adds (or returns existing) 0-based file index in the CU's file table. */
uint32_t dwarf64_add_file(struct dwarf64_builder *b, const char *path);

/* Type builders — return a stable type_id usable in fields, variables, and subprograms. */
uint32_t dwarf64_type_base(struct dwarf64_builder *b, enum dwarf64_base_kind kind);
uint32_t dwarf64_type_ptr(struct dwarf64_builder *b, uint32_t elem_type_id);
uint32_t dwarf64_type_typedef(struct dwarf64_builder *b, const char *name, uint32_t target_type_id);
uint32_t dwarf64_type_struct(struct dwarf64_builder *b, const char *name, uint32_t byte_size,
			     const struct dwarf64_field *fields, uint32_t nfields);
uint32_t dwarf64_type_union(struct dwarf64_builder *b, const char *name, uint32_t byte_size,
			    const struct dwarf64_field *fields, uint32_t nfields);
uint32_t dwarf64_type_bits(struct dwarf64_builder *b, const char *name, uint32_t byte_size,
			   uint32_t base_type_id, const struct dwarf64_bitfield *fields,
			   uint32_t nfields);
uint32_t dwarf64_type_array(struct dwarf64_builder *b, const char *name, uint32_t elem_type_id,
			    uint64_t count);
uint32_t dwarf64_type_slice(struct dwarf64_builder *b, const char *name, uint32_t elem_type_id);
uint32_t dwarf64_type_grow_array(struct dwarf64_builder *b, const char *name,
				 uint32_t elem_type_id);
/* Relative link: gen_type_id == D64_NO_TYPE emits DW_TAG_typedef over offset_type_id;
 * non-empty gen_type_id emits DW_TAG_structure_type { offset, gen }. */
uint32_t dwarf64_type_link(struct dwarf64_builder *b, const char *name, uint32_t offset_type_id,
			   uint32_t offset_size, uint32_t gen_type_id, uint32_t gen_size);
uint32_t dwarf64_type_fd(struct dwarf64_builder *b, const char *name);
uint32_t dwarf64_type_enum(struct dwarf64_builder *b, const char *name, uint32_t underlying_type_id,
			   uint32_t byte_size, const struct dwarf64_enumerator *items,
			   uint32_t nitems);
uint32_t dwarf64_type_tagged_enum(struct dwarf64_builder *b, const char *name, uint32_t byte_size,
				  uint32_t tag_type_id, const struct dwarf64_variant *variants,
				  uint32_t nvariants);
/* Async state struct `<fn_name>$state` with `$state` tag at offset 0 plus live locals. */
uint32_t dwarf64_type_async_state(struct dwarf64_builder *b, const char *fn_name,
				  uint32_t byte_size, uint32_t state_tag_type_id,
				  const struct dwarf64_field *locals, uint32_t nlocals);

/* Subprogram builders (return subprogram ID). */
uint32_t dwarf64_add_subprogram(struct dwarf64_builder *b, const char *name, uint32_t decl_file,
				uint32_t decl_line, uint32_t decl_col, uint32_t ret_type_id,
				int is_external, uint64_t low_pc, uint64_t high_pc);
uint32_t dwarf64_add_abstract_subprogram(struct dwarf64_builder *b, const char *name,
					 uint32_t decl_file, uint32_t decl_line, uint32_t decl_col,
					 uint32_t ret_type_id);

/* Attach CFI rows to a concrete subprogram (for .debug_frame). */
void dwarf64_sub_set_cfi(struct dwarf64_builder *b, uint32_t sub_id,
			 const struct dwarf64_cfi_row *rows, uint32_t nrows);

/* Attach a formal parameter or local variable to a subprogram (returns var ID). */
uint32_t dwarf64_sub_add_var(struct dwarf64_builder *b, uint32_t sub_id,
			     const struct dwarf64_var *var);

/* Add an inlined await chain subroutine inside a concrete subprogram (parent_inline == D64_NO_SUB)
 * or nested inside another inlined subroutine (returns inline ID). */
uint32_t dwarf64_add_inlined(struct dwarf64_builder *b, uint32_t parent_sub, uint32_t parent_inline,
			     uint32_t abstract_sub_id, uint64_t low_pc, uint64_t high_pc,
			     uint32_t call_file, uint32_t call_line, uint32_t call_col);

/* Attach a concrete variable/parameter to an inlined subroutine (returns var ID). */
uint32_t dwarf64_inline_add_var(struct dwarf64_builder *b, uint32_t inline_id,
				const struct dwarf64_var *var);

/* Append source line table rows (64-bit addresses). */
void dwarf64_add_line_rows(struct dwarf64_builder *b, const struct dwarf64_line_row *rows,
			   uint32_t nrows);

/* Encodes all 64-bit DWARF 5 sections into out (memory owned by b->a).
 * Returns 0 on success, -1 on invalid builder state. */
int dwarf64_encode(const struct dwarf64_builder *b, struct dwarf64_bundle *out);

/* Populates elf64_extra_sect entries from a dwarf64_bundle.
 * Returns the number of sections copied (up to max). */
uint32_t dwarf64_fill_elf64_sects(const struct dwarf64_bundle *bundle,
				  struct elf64_extra_sect *out, uint32_t max);

/* ---- Python-free Debugger Pretty-Printer Generator ------------------------- */

enum dwarf64_debugger {
	D64_DBG_GDB = 1,
	D64_DBG_LLDB = 2,
};

struct dwarf64_reg_field_desc {
	const char *name;
	uint8_t lsb;
	uint8_t width;
	const char *access; /* e.g. "rw", "ro", "w1c" (optional) */
};

struct dwarf64_reg_desc {
	const char *name;
	uint64_t addr;
	uint8_t byte_size; /* 1, 2, 4, or 8 */
	const struct dwarf64_reg_field_desc *fields;
	uint32_t nfields;
};

struct dwarf64_pool_desc {
	const char *name;
	const char *elem_type;
	uint64_t base_addr; /* 0 if passed dynamically as symbol/argument */
	uint32_t elem_size;
	uint32_t capacity;
	uint8_t link_bits;  /* e.g. 8, 16, or 32 */
	uint8_t gen_bits;   /* 0 for non-generational pool, else e.g. 8 or 16 */
};

struct dwarf64_task_field_desc {
	const char *name;
	const char *type_name;
	uint32_t offset;
};

struct dwarf64_task_desc {
	const char *name;
	uint32_t state_size;
	const struct dwarf64_task_field_desc *fields;
	uint32_t nfields;
};

struct dwarf64_script_cfg {
	const char *target_name;
	const struct dwarf64_reg_desc *regs;
	uint32_t nregs;
	const struct dwarf64_pool_desc *pools;
	uint32_t npools;
	const struct dwarf64_task_desc *tasks;
	uint32_t ntasks;
};

/* Emits a completely Python-free debugger init script to out:
 *   - GDB: `define mote-reg`, `define mote-pool`, `define mote-str`,
 *          `define mote-fd`, `define mote-task`, plus manifest register,
 *          pool, and async-task decoders.
 *   - LLDB: `command alias` equivalents for all commands, register fields,
 *           pools, and tasks.
 * Returns 0 on success, -1 on I/O error. */
int dwarf64_write_debug_script(FILE *out, const struct dwarf64_script_cfg *cfg,
			       enum dwarf64_debugger dbg);

#endif
