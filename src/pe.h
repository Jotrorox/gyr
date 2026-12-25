#ifndef GYR_PE_H
#define GYR_PE_H

/* 64-bit PE32+ executable and DLL writer & validator for Windows x86-64
 * (Phase 4, Task 92).
 *
 * Emits standard PE32+ console executables (PE_EXE) and dynamic libraries
 * (PE_DLL) with 512-byte FileAlignment, 4096-byte SectionAlignment,
 * .text, .rdata (IAT, rodata, Import Directory, Export Directory, .xdata
 * UNWIND_INFO records), .pdata (sorted RUNTIME_FUNCTION table linked from
 * IMAGE_DIRECTORY_ENTRY_EXCEPTION), optional .data (initialized + BSS),
 * optional .reloc (IMAGE_REL_BASED_DIR64 base relocations), and a computed
 * PE image checksum.
 *
 * Two-pass usage for x86-64 code generators:
 *   1. Populate struct pe_input sizes, imports, exports, and unwind descriptors
 *      (section byte pointers may be NULL) and call pe_layout() to obtain exact
 *      RVAs for .text, .rdata, IAT slots (via pe_import_rva()), .pdata, .data,
 *      and .bss.
 *   2. Emit x86-64 code using RIP-relative references (`call [rip + iat_slot]`,
 *      `lea reg, [rip + rodata_or_data]`).
 *   3. Call pe_write() to produce the complete PE32+ image in an arena.
 *   4. Call pe_parse() / pe_dump() to validate any PE32+ buffer and print a
 *      dumpbin-compatible summary. */

#include "arena.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Image kind. */
#define PE_EXE 0u
#define PE_DLL 1u

/* Signatures and magic numbers. */
#define PE_DOS_MAGIC        0x5a4du     /* "MZ" */
#define PE_SIGNATURE        0x00004550u /* "PE\0\0" */
#define PE_MACHINE_AMD64    0x8664u     /* IMAGE_FILE_MACHINE_AMD64 */
#define PE_OPT_MAGIC_PE32P  0x020bu     /* IMAGE_NT_OPTIONAL_HDR64_MAGIC */

/* Default geometry and image bases. */
#define PE_FILE_ALIGN       0x200u          /* 512 bytes */
#define PE_SECT_ALIGN       0x1000u         /* 4096 bytes */
#define PE_EXE_BASE         0x140000000ULL  /* default x64 executable ImageBase */
#define PE_DLL_BASE         0x180000000ULL  /* default x64 DLL ImageBase */
#define PE_DOS_STUB_END     0x80u           /* 64 B DOS header + 64 B DOS stub */

/* COFF File Header characteristics. */
#define PE_FILE_RELOCS_STRIPPED      0x0001u
#define PE_FILE_EXECUTABLE_IMAGE     0x0002u
#define PE_FILE_LARGE_ADDRESS_AWARE  0x0020u
#define PE_FILE_DLL                  0x2000u

/* Optional Header subsystems. */
#define PE_SUBSYSTEM_GUI 2u /* IMAGE_SUBSYSTEM_WINDOWS_GUI */
#define PE_SUBSYSTEM_CUI 3u /* IMAGE_SUBSYSTEM_WINDOWS_CUI */

/* Optional Header DLL characteristics. */
#define PE_DLLCHAR_HIGH_ENTROPY_VA        0x0020u
#define PE_DLLCHAR_DYNAMIC_BASE           0x0040u
#define PE_DLLCHAR_NX_COMPAT              0x0100u
#define PE_DLLCHAR_TERMINAL_SERVER_AWARE  0x8000u

/* Data directory indices (16 entries in PE32+ optional header). */
#define PE_DIR_EXPORT       0u
#define PE_DIR_IMPORT       1u
#define PE_DIR_RESOURCE     2u
#define PE_DIR_EXCEPTION    3u
#define PE_DIR_SECURITY     4u
#define PE_DIR_BASERELOC    5u
#define PE_DIR_DEBUG        6u
#define PE_DIR_TLS          9u
#define PE_DIR_IAT          12u
#define PE_NUM_DIRS         16u

/* Section header characteristics. */
#define PE_SCN_CNT_CODE                0x00000020u
#define PE_SCN_CNT_INITIALIZED_DATA    0x00000040u
#define PE_SCN_CNT_UNINITIALIZED_DATA  0x00000080u
#define PE_SCN_MEM_DISCARDABLE         0x02000000u
#define PE_SCN_MEM_EXECUTE             0x20000000u
#define PE_SCN_MEM_READ                0x40000000u
#define PE_SCN_MEM_WRITE               0x80000000u

/* Base relocation types. */
#define PE_REL_BASED_ABSOLUTE 0u
#define PE_REL_BASED_DIR64    10u

/* Windows x64 UNWIND_INFO version, flags, opcodes, and register numbers. */
#define PE_UNW_VERSION        1u
#define PE_UNW_FLAG_NHANDLER  0u

#define PE_UWOP_PUSH_NONVOL     0u /* 1 slot:  OpInfo = reg */
#define PE_UWOP_ALLOC_LARGE     1u /* 2/3 slots: OpInfo 0 -> size/8, 1 -> u32 size */
#define PE_UWOP_ALLOC_SMALL     2u /* 1 slot:  size = OpInfo*8 + 8 (8..128) */
#define PE_UWOP_SET_FPREG       3u /* 1 slot:  FrameReg = RSP + FrameOffset*16 */
#define PE_UWOP_SAVE_NONVOL     4u /* 2 slots: OpInfo = reg, offset/8 */
#define PE_UWOP_SAVE_NONVOL_FAR 5u /* 3 slots: OpInfo = reg, u32 offset */
#define PE_UWOP_SAVE_XMM128     8u /* 2 slots: OpInfo = xmm, offset/16 */
#define PE_UWOP_SAVE_XMM128_FAR 9u /* 3 slots: OpInfo = xmm, u32 offset */

/* Windows x64 unwind register numbers. */
#define PE_REG_RAX 0u
#define PE_REG_RCX 1u
#define PE_REG_RDX 2u
#define PE_REG_RBX 3u
#define PE_REG_RSP 4u
#define PE_REG_RBP 5u
#define PE_REG_RSI 6u
#define PE_REG_RDI 7u
#define PE_REG_R8  8u
#define PE_REG_R9  9u
#define PE_REG_R10 10u
#define PE_REG_R11 11u
#define PE_REG_R12 12u
#define PE_REG_R13 13u
#define PE_REG_R14 14u
#define PE_REG_R15 15u

/* High-level prologue unwind operation (automatically encoded to the compact
 * UNWIND_CODE representation and sorted by code_offset descending). */
enum pe_unwind_kind {
	PE_UNWIND_PUSH_NONVOL = 0, /* push reg (reg = PE_REG_*) */
	PE_UNWIND_ALLOC = 1,       /* sub rsp, size (8-byte multiple -> SMALL or LARGE) */
	PE_UNWIND_SET_FPREG = 2,   /* lea/mov frame_reg, [rsp + frame_offset*16] */
	PE_UNWIND_SAVE_NONVOL = 3, /* mov [rsp + offset], reg (8-byte multiple) */
	PE_UNWIND_SAVE_XMM128 = 4, /* movaps [rsp + offset], xmmN (16-byte multiple) */
};

struct pe_unwind_op {
	uint8_t kind;          /* enum pe_unwind_kind */
	uint8_t code_offset;   /* byte offset in prolog after instruction */
	uint8_t reg;           /* PE_REG_* or XMM register 0..15 */
	uint32_t size;         /* allocation size or stack save offset in bytes */
};

/* One .pdata RUNTIME_FUNCTION entry + its .xdata UNWIND_INFO descriptor. */
struct pe_func_unwind {
	uint32_t begin_rva;    /* function start RVA (inside .text) */
	uint32_t end_rva;      /* function end RVA (> begin_rva, inside .text) */
	uint8_t prolog_size;   /* prolog length in bytes */
	uint8_t frame_reg;     /* 0 if none, else PE_REG_* (e.g. PE_REG_RBP) */
	uint8_t frame_offset;  /* scaled offset (actual_offset / 16, 0..15) */
	const struct pe_unwind_op *ops;
	uint32_t nops;
};

/* An imported function from a Windows DLL. Imports sharing the same DLL name
 * are grouped into a single IMAGE_IMPORT_DESCRIPTOR with contiguous ILT/IAT. */
struct pe_import {
	const char *dll;       /* e.g. "kernel32.dll" */
	const char *name;      /* symbol name (NULL if importing by ordinal) */
	uint16_t hint;         /* optional export hint (0 if unknown) */
	uint16_t ordinal;      /* used only when name == NULL */
};

/* An exported symbol in a PE32+ DLL (sorted lexicographically by name). */
struct pe_export {
	const char *name;      /* exported symbol name (non-empty) */
	uint32_t rva;          /* RVA of exported function or data */
};

/* A section after the image's own (the DWARF of --debug, docs/windows.md
 * §3.5): mapped, discardable, read-only initialized data, named in the COFF
 * string table when the name is longer than 8 bytes ("/4"), as MinGW's
 * linker names .debug_info. The desktop .rsrc section is retained and
 * registered in the PE resource directory. */
#define PE_MAX_EXTRA 16u

struct pe_extra_sect {
	const char *name;
	const uint8_t *bytes;
	uint32_t size;
};

/* A COFF symbol: a function (func) or a static at an RVA of one of the
 * image's sections. The table and its string table follow the last
 * section's bytes (PointerToSymbolTable), as MinGW's images have them. */
struct pe_symbol {
	const char *name;
	uint32_t rva;
	uint8_t func;
};

/* Input specification for pe_layout() and pe_write().
 * For pe_layout(), text/rodata/data byte pointers may be NULL and function
 * begin_rva/end_rva or export rva may be 0; only sizes, import/export names,
 * unwind op counts/sizes, and reloc RVAs are required. */
struct pe_input {
	uint32_t kind;         /* PE_EXE or PE_DLL */
	uint64_t image_base;   /* 0 -> PE_EXE_BASE / PE_DLL_BASE (must be 64 KB aligned) */
	uint16_t subsystem;    /* 0 -> PE_SUBSYSTEM_CUI (3) */
	uint32_t entry_offset; /* offset within .text of entry point */
	int has_entry;         /* PE_DLL: 1 to emit AddressOfEntryPoint; ignored for PE_EXE */
	const char *dll_name;  /* Export Directory DLL name (NULL -> "out.dll") */

	const uint8_t *text;
	size_t text_size;
	const uint8_t *rodata;
	size_t rodata_size;
	const uint8_t *data;
	size_t data_size;
	size_t bss_size;

	const struct pe_import *imports;
	uint32_t nimports;
	const struct pe_export *exports;
	uint32_t nexports;
	const struct pe_func_unwind *funcs;
	uint32_t nfuncs;
	const uint32_t *relocs; /* RVAs of 64-bit pointers needing IMAGE_REL_BASED_DIR64 */
	uint32_t nrelocs;
	const struct pe_extra_sect *extra;   /* after .reloc, at most PE_MAX_EXTRA */
	uint32_t nextra;
	const struct pe_symbol *syms;        /* the COFF symbol table, or none */
	uint32_t nsyms;

	uint64_t stack_reserve; /* 0 -> 1 MiB */
	uint64_t stack_commit;  /* 0 -> 4 KiB */
	uint32_t timestamp;     /* 0 -> deterministic */
};

/* Deterministic RVAs and file offsets returned by pe_layout(). */
struct pe_layout {
	uint64_t image_base;
	uint32_t size_of_headers;
	uint32_t size_of_image;
	uint32_t file_size;
	uint16_t nsections;
	uint32_t entry_rva;

	uint32_t text_rva;
	uint32_t text_raw_off;
	uint32_t text_raw_size;

	int has_rdata;
	uint32_t rdata_rva;
	uint32_t rdata_vsize;
	uint32_t rdata_raw_off;
	uint32_t rdata_raw_size;
	uint32_t iat_rva;
	uint32_t iat_size;
	uint32_t rodata_rva;
	uint32_t import_dir_rva;
	uint32_t import_dir_size;
	uint32_t export_dir_rva;
	uint32_t export_dir_size;
	uint32_t xdata_rva;
	uint32_t xdata_size;

	int has_pdata;
	uint32_t pdata_rva;
	uint32_t pdata_vsize;
	uint32_t pdata_raw_off;
	uint32_t pdata_raw_size;

	int has_data;
	uint32_t data_rva;
	uint32_t bss_rva;
	uint32_t data_vsize;
	uint32_t data_raw_off;
	uint32_t data_raw_size;

	int has_reloc;
	uint32_t reloc_rva;
	uint32_t reloc_vsize;
	uint32_t reloc_raw_off;
	uint32_t reloc_raw_size;

	uint32_t extra_rva[PE_MAX_EXTRA];
	uint32_t extra_raw_off[PE_MAX_EXTRA];
	uint32_t extra_raw_size[PE_MAX_EXTRA];
	uint32_t symtab_off;      /* PointerToSymbolTable, 0 for none */
	uint32_t strtab_size;     /* the string table's bytes, its 4-byte size included */
};

/* An arena-allocated PE32+ file buffer. */
struct pe_buf {
	uint8_t *bytes;
	size_t size;
};

/* Parsed section summary filled by pe_parse(). */
#define PE_MAX_PARSED_SECTS 16u

struct pe_parsed_sect {
	char name[33];
	uint32_t vsize;
	uint32_t vaddr;
	uint32_t raw_size;
	uint32_t raw_off;
	uint32_t characteristics;
};

/* Structured summary returned by pe_parse() after full validation. */
struct pe_parsed {
	uint16_t machine;
	uint16_t nsections;
	uint16_t characteristics;
	uint16_t magic;
	uint16_t subsystem;
	uint16_t dll_characteristics;
	uint32_t entry_rva;
	uint32_t base_of_code;
	uint32_t section_align;
	uint32_t file_align;
	uint32_t size_of_image;
	uint32_t size_of_headers;
	uint32_t checksum;
	uint64_t image_base;

	uint32_t dir_rva[PE_NUM_DIRS];
	uint32_t dir_size[PE_NUM_DIRS];

	uint32_t nimport_dlls;
	uint32_t nimports;
	uint32_t nexports;
	uint32_t nfuncs;
	uint32_t nreloc_blocks;
	uint32_t nrelocs;

	struct pe_parsed_sect sections[PE_MAX_PARSED_SECTS];
	uint32_t nsections_stored;
};

/* Computes the standard Windows PE image checksum (16-bit one's-complement
 * sum skipping the 4-byte CheckSum field, plus file length). Returns 0 if
 * buf is too small to hold a valid PE header. */
uint32_t pe_checksum(const uint8_t *buf, size_t len);

/* Pass 1: computes exact section RVAs, IAT base, rodata/data/bss RVAs, and
 * file size without requiring finalized code bytes.
 * Returns 0 on success, or -1 with a diagnostic in err (if non-NULL). */
int pe_layout(const struct pe_input *in, struct pe_layout *out, char *err, size_t errlen);

/* Returns the exact IAT slot RVA for in->imports[index] given a computed
 * layout l (handling multiple or interleaved DLLs). Returns 0 on invalid index. */
uint32_t pe_import_rva(const struct pe_input *in, const struct pe_layout *l, uint32_t index);

/* Pass 2: emits a complete PE32+ image into arena a, computing the PE checksum.
 * If layout_out is non-NULL, stores the computed layout there.
 * Returns 0 on success, or -1 with a diagnostic in err (if non-NULL). */
int pe_write(arena *a, const struct pe_input *in, struct pe_buf *out,
	     struct pe_layout *layout_out, char *err, size_t errlen);

/* Writes buf to fp. Returns 0 on success, -1 on I/O error. */
int pe_write_fp(const struct pe_buf *buf, FILE *fp);

/* Parses and validates a PE32+ image buffer (headers, alignments, checksum,
 * sections, imports, exports, .pdata/.xdata unwind info, and .reloc).
 * If out is non-NULL, fills out with the parsed summary.
 * Returns 0 on valid PE32+, or -1 with a diagnostic in err (if non-NULL). */
int pe_parse(const uint8_t *buf, size_t len, struct pe_parsed *out, char *err, size_t errlen);

/* Validates a PE32+ image buffer and prints a dumpbin-compatible summary
 * (headers, sections, imports, exports, .pdata/.xdata unwind entries, and
 * base relocations) to out (if non-NULL).
 * Returns 0 on valid PE32+, or -1 with a diagnostic in err (if non-NULL). */
int pe_dump(const uint8_t *buf, size_t len, FILE *out, char *err, size_t errlen);

#endif
