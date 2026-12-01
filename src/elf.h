#ifndef GYR_ELF_H
#define GYR_ELF_H

/* The ELF file gyr build writes beside the image, with DWARF 5 line
 * tables, function ranges and (on Arm) call frames. The specification is
 * docs/debug.md.
 *
 * A backend's image becomes a struct dbg_image (elf.c: dbg_from_avr,
 * dbg_from_thumb): its allocated sections, its symbols, and per function
 * its range, its declaration and one row per instruction with the source
 * position of the IR instruction it was selected for. dwarf.c encodes the
 * debug sections from it, elf.c writes the container. The reader that
 * gyr debug --dump uses is debug.c's own: it shares nothing with the
 * writer but the constants below. */

#include "arena.h"

#include <stdint.h>
#include <stdio.h>

struct avr_image;
struct thumb_image;

/* ELF constants (the System V ABI, the Arm and AVR supplements). */
#define EM_ARM 40
#define EM_AVR 83
#define EM_RISCV 243
#define ELF_SHT_PROGBITS 1
#define ELF_SHT_SYMTAB 2
#define ELF_SHT_STRTAB 3
#define ELF_SHT_NOBITS 8
#define ELF_SHT_ARM_ATTRIBUTES 0x70000003
#define ELF_SHF_WRITE 1
#define ELF_SHF_ALLOC 2
#define ELF_SHF_EXEC 4
#define ELF_STT_NOTYPE 0
#define ELF_STT_OBJECT 1
#define ELF_STT_FUNC 2
#define ELF_EF_ARM_EABI5 0x05000000u
#define ELF_EF_ARM_SOFT_FLOAT 0x200u
#define ELF_EF_RISCV_RVC 0x1u           /* compressed instructions; float ABI soft (0) */
#define ELF_EF_RISCV_RVE 0x8u
#define AVR_DATA_OFFSET 0x800000u   /* binutils' data-space addresses on AVR */

/* DWARF 5 constants used by dwarf.c and by the reader in debug.c. */
#define DW_LNS_copy 1
#define DW_LNS_advance_pc 2
#define DW_LNS_advance_line 3
#define DW_LNS_set_file 4
#define DW_LNS_set_column 5
#define DW_LNS_negate_stmt 6
#define DW_LNS_const_add_pc 8
#define DW_LNS_set_prologue_end 10
#define DW_LNE_end_sequence 1
#define DW_LNE_set_address 2
#define DWARF_LINE_BASE (-5)
#define DWARF_LINE_RANGE 14
#define DWARF_OPCODE_BASE 13
#define DWARF_MIN_INST 2            /* Thumb halfwords, AVR words */

#define DBG_NONE UINT32_MAX
#define DBG_MAX_SECTS 8             /* allocated sections of one image */
#define DBG_CFI_REGS 32             /* r0..r15 of the Arm ABI, x0..x31 of RISC-V (DWARF numbers) */

/* An allocated section: where it runs (vma) and where its bytes are
 * loaded from (lma; different for .data, and for a section of code run
 * from SRAM). */
struct dbg_sect {
	const char *name;
	uint8_t nobits, exec, write;
	uint32_t vma, lma, size;
	const uint8_t *bytes;       /* size bytes; NULL when nobits */
};

/* One instruction: its address and size, and the source position of the
 * IR instruction it was selected for (file DBG_NONE: none). */
#define DBG_PROLOGUE_END 1
struct dbg_row {
	uint32_t addr;
	uint8_t size, flags;
	uint32_t file, line, col;   /* source-map id; 1-based line and column */
};

/* The call frame after the instruction ending at addr (docs/debug.md §6):
 * CFA = sp + cfa; register r saved at CFA - 4 * at[r] when bit r of saved
 * is set. ra_undef: the return address is unknown (the outermost frame). */
struct dbg_cfi {
	uint32_t addr;
	uint32_t cfa;
	uint32_t saved;
	uint8_t at[DBG_CFI_REGS];
};

struct dbg_range {
	uint32_t lo, hi;
};

struct dbg_func {
	const char *name;
	uint32_t addr, size;
	uint8_t data;               /* the whole part is data (a vector table) */
	uint8_t has_cfi, ra_undef;
	uint32_t file, line, col;   /* its declaration; file DBG_NONE: no source (runtime) */
	struct dbg_row *rows;       /* one per instruction, ascending; data left out */
	uint32_t nrows;
	struct dbg_range *pools;    /* data inside its bytes (literal pools) */
	uint32_t npools;
	struct dbg_cfi *cfi;        /* rows of its frame, ascending (has_cfi) */
	uint32_t ncfi;
};

struct dbg_static {
	const char *name;
	uint32_t addr, size;        /* as the debugger sees it (AVR RAM: + 0x800000) */
	uint8_t sect;               /* index into dbg_image.sects */
};

struct dbg_image {
	arena *a;
	uint16_t machine;           /* EM_ARM, EM_RISCV or EM_AVR */
	uint32_t flags;             /* e_flags */
	uint32_t entry;
	uint8_t v8m, v7em, fpu;     /* Arm: Thumb-2 (ARMv8-M Main, or ARMv7E-M), with the FPU (the attributes) */
	struct dbg_sect sects[DBG_MAX_SECTS];
	uint32_t nsects;
	struct dbg_func *funcs;     /* in address order */
	uint32_t nfuncs;
	struct dbg_static *statics;
	uint32_t nstatics;
	const char *comp_dir;       /* DW_AT_comp_dir: the directory names are relative to */
	const char *producer;
};

/* The debug image of a backend's result. The source map (diag) must
 * still hold the program's files. */
void dbg_from_avr(struct dbg_image *d, arena *a, const struct avr_image *img);
void dbg_from_thumb(struct dbg_image *d, arena *a, const struct thumb_image *img);

/* The encoded debug sections (dwarf.c). */
struct dwarf_out {
	const char *name;
	uint8_t *bytes;
	uint32_t size;
};
#define DWARF_NSECT 9
/* Encodes .debug_abbrev, .debug_info, .debug_str, .debug_line_str,
 * .debug_line, .debug_aranges, .debug_rnglists and .debug_frame (Arm)
 * of d into out[0 .. returned count). */
uint32_t dwarf_encode(const struct dbg_image *d, struct dwarf_out *out);

/* A growing byte buffer in an arena, and the encoders the unit test
 * checks (dwarf.c). */
struct dbuf {
	arena *a;
	uint8_t *b;
	uint32_t n, cap;
};
void dbuf_byte(struct dbuf *b, uint32_t v);
void dbuf_u16(struct dbuf *b, uint32_t v);
void dbuf_u32(struct dbuf *b, uint32_t v);
void dbuf_uleb(struct dbuf *b, uint64_t v);
void dbuf_sleb(struct dbuf *b, int64_t v);
void dbuf_str(struct dbuf *b, const char *s);
/* The line program of rows[0 .. n) (file numbers as they are to appear in
 * the program): one sequence per run of contiguous instructions, a row
 * where the position changes or a flag is set. */
void dwarf_line_program(struct dbuf *b, const struct dbg_row *rows, uint32_t n);

/* The reader (elf_read.c), which shares nothing with the writer but the
 * constants above. A row of a decoded line program: */
struct elf_lrow {
	uint32_t addr, file, line, col;
	uint8_t end, stmt, prologue_end;
};
/* Decodes the line program prog[0 .. n) with the header's parameters
 * into rows[0 .. max); the number of rows, or -1 when it is malformed. */
int elf_line_rows(const uint8_t *prog, size_t n, uint32_t min_inst, int line_base,
		  uint32_t line_range, uint32_t opcode_base, const uint8_t *lengths,
		  struct elf_lrow *rows, uint32_t max);
/* gyr debug --dump (docs/debug.md §8): prints the ELF file b[0 .. n)
 * and the checks of its line table to out; with query FILE:LINE only the
 * addresses of that line. 0, or 1 when a check failed or the file is not
 * one it reads. */
int elf_dump(const uint8_t *b, size_t n, FILE *out, const char *query);

/* The .ARM.attributes section's bytes (docs/debug.md §2): ARMv8-M Main
 * or ARMv6-M, and the FPU's tags when fpu. */
/* The .ARM.attributes of an Arm image: arch ELF_ARCH_V6M, _V7EM or _V8M,
 * with the single-precision FPU (FPv4-SP on ARMv7E-M, FPv5-SP on ARMv8-M). */
enum { ELF_ARCH_V6M, ELF_ARCH_V7EM, ELF_ARCH_V8M };
void elf_arm_attributes(struct dbuf *b, arena *a, int arch, int fpu);

/* ---- relocatable objects and archives (elf_obj.c, docs/export.md §3) ---- */

#define EM_RISCV 243
#define ELF_SHT_RELA 4
#define ELF_SHT_REL 9
#define ELF_SHF_INFO_LINK 0x40
#define ELF_STB_LOCAL 0
#define ELF_STB_GLOBAL 1
#define ELF_STB_WEAK 2
#define ELF_STT_SECTION 3
#define ELF_STT_FILE 4
#define ELF_SHN_ABS 0xFFF1u
#define R_ARM_ABS32 2
#define R_RISCV_32 1             /* the RV32 relocations a library carries (docs/rv32.md §15) */
#define R_RISCV_PCREL_HI20 23
#define R_RISCV_PCREL_LO12_I 24
#define OBJ_MAX_SECTS 16
#define OBJ_MAX_SYMS 65536
#define OBJ_MAX_RELS (1u << 20)
#define AR_MAX_MEMBERS 64
#define OBJ_SECT_SYM 0x80000000u   /* obj_rel.sym: section k's own symbol, k = sym & ~OBJ_SECT_SYM */

/* An allocated section (its index in the file: 1 + its position, the
 * relocation sections come after the last). */
struct obj_sect {
	const char *name;
	uint32_t type, flags, align, size;
	const uint8_t *bytes;     /* NULL for NOBITS */
};
/* A symbol: sect 0 undefined, 1 + k section k, ELF_SHN_ABS absolute. */
struct obj_sym {
	const char *name;
	uint32_t value, size;
	uint8_t bind, type;
	uint32_t sect;
};
/* A relocation in section sect (index into sects) at off: symbol sym
 * (index into syms, or OBJ_SECT_SYM | section), its type; the addend is
 * in the field (rela 0) or here (rela 1). */
struct obj_rel {
	uint32_t sect, off, sym, type;
	int32_t addend;
};
struct obj_file {
	arena *a;
	uint16_t machine;
	uint32_t flags;           /* e_flags */
	uint8_t rela;             /* SHT_RELA (.rela.*) instead of SHT_REL (.rel.*) */
	const char *file;         /* the STT_FILE symbol's name, or NULL */
	const char *attr_name;    /* an attributes section (.ARM.attributes), or NULL */
	uint32_t attr_type;
	const uint8_t *attr;
	uint32_t attr_size;
	struct obj_sect sects[OBJ_MAX_SECTS];
	uint32_t nsects;
	struct obj_sym *syms;     /* any order: the writer puts the locals first */
	uint32_t nsyms;
	struct obj_rel *rels;
	uint32_t nrels;
};
/* The ELF32 relocatable object of o into out; 0, or -1 after reporting
 * a limit. */
int obj_encode(const struct obj_file *o, struct dbuf *out);

/* A member of an archive: its name, its bytes, the global symbols it
 * defines (the symbol table's entries). */
struct ar_member {
	const char *name;
	const uint8_t *bytes;
	uint32_t size;
	const char *const *syms;
	uint32_t nsyms;
};
/* A System V/GNU ar archive of m[0 .. n) with its symbol table, dates,
 * owners and modes fixed (docs/export.md §2); 0, or -1 after reporting. */
int ar_encode(arena *a, const struct ar_member *m, uint32_t n, struct dbuf *out);

/* Writes the ELF file of d to out; 0, or -1 on a write error. */
int elf_write(const struct dbg_image *d, FILE *out);

/* gyr build's PROG.elf beside the image at path (docs/debug.md §2):
 * nothing unless path ends in .hex, .bin or .uf2. 0, or -1 after
 * reporting. */
int elf_beside_avr(const struct avr_image *img, const char *path);
int elf_beside_thumb(const struct thumb_image *img, const char *path);

#endif
