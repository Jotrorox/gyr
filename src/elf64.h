#ifndef GYR_ELF64_H
#define GYR_ELF64_H

/* 64-bit little-endian ELF writer for Linux AArch64 and x86-64 targets
 * (Phase 4 Tasks 70 & 83):
 *
 *  - Static executables (elf64_write_static): minimal PT_LOAD (RX) + optional
 *    PT_LOAD (RW, omitted when data and bss are both empty) + PT_GNU_STACK,
 *    no section headers unless debug is requested.
 *  - Dynamic executables (elf64_write_dynamic): PT_INTERP, PT_LOAD (RX + RW),
 *    PT_DYNAMIC (DT_NEEDED, DT_HASH, DT_STRTAB, DT_SYMTAB, DT_RELA, DT_FLAGS
 *    DF_BIND_NOW), PT_GNU_STACK, and a GLOB_DAT GOT with no PLT.
 *  - Shared libraries (elf64_write_shared): ET_DYN at base 0 with exported
 *    symbols in .dynsym + SysV .hash, optional DT_SONAME, and optional
 *    DT_NEEDED / GLOB_DAT imports.
 *
 * Each mode provides a deterministic *_layout() query returning the exact
 * virtual addresses of .text, .rodata, .got, .data and .bss before code
 * generation finalizes PC-relative references. */

#include "arena.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Machine architectures (System V ELF64 ABI). */
#ifndef EM_X86_64
#define EM_X86_64 62
#endif
#ifndef EM_AARCH64
#define EM_AARCH64 183
#endif

/* ELF64 header constants. */
#define ELF64_ET_EXEC 2
#define ELF64_ET_DYN 3
#define ELF64_PAGE_SIZE 0x1000u
#define ELF64_DEFAULT_BASE 0x400000u

/* Program header types and flags. */
#define ELF64_PT_LOAD 1u
#define ELF64_PT_DYNAMIC 2u
#define ELF64_PT_INTERP 3u
#define ELF64_PT_TLS 7u
#define ELF64_PT_GNU_STACK 0x6474e551u
#define ELF64_PF_X 1u
#define ELF64_PF_W 2u
#define ELF64_PF_R 4u

/* Section header types and flags. */
#define ELF64_SHT_NULL 0u
#define ELF64_SHT_PROGBITS 1u
#define ELF64_SHT_SYMTAB 2u
#define ELF64_SHT_STRTAB 3u
#define ELF64_SHT_RELA 4u
#define ELF64_SHT_HASH 5u
#define ELF64_SHT_DYNAMIC 6u
#define ELF64_SHT_NOBITS 8u
#define ELF64_SHT_DYNSYM 11u
#define ELF64_SHF_WRITE 1u
#define ELF64_SHF_ALLOC 2u
#define ELF64_SHF_EXECINSTR 4u

/* Symbol bindings, types and special section indices. */
#define ELF64_STB_LOCAL 0u
#define ELF64_STB_GLOBAL 1u
#define ELF64_STB_WEAK 2u
#define ELF64_STT_NOTYPE 0u
#define ELF64_STT_OBJECT 1u
#define ELF64_STT_FUNC 2u
#define ELF64_SHN_UNDEF 0u
#define ELF64_SHN_ABS 0xfff1u

/* Dynamic tags and flags. */
#define ELF64_DT_NULL 0u
#define ELF64_DT_NEEDED 1u
#define ELF64_DT_HASH 4u
#define ELF64_DT_STRTAB 5u
#define ELF64_DT_SYMTAB 6u
#define ELF64_DT_RELA 7u
#define ELF64_DT_RELASZ 8u
#define ELF64_DT_RELAENT 9u
#define ELF64_DT_STRSZ 10u
#define ELF64_DT_SYMENT 11u
#define ELF64_DT_SONAME 14u
#define ELF64_DT_FLAGS 30u
#define ELF64_DF_BIND_NOW 0x8u

/* Relocation types (GLOB_DAT for eager GOT binding without PLT). */
#define ELF64_R_X86_64_GLOB_DAT 6u
#define ELF64_R_X86_64_RELATIVE 8u
#define ELF64_R_AARCH64_GLOB_DAT 1025u
#define ELF64_R_AARCH64_RELATIVE 1027u

/* Default dynamic linkers. */
#define ELF64_INTERP_AARCH64 "/lib/ld-linux-aarch64.so.1"
#define ELF64_INTERP_X86_64 "/lib64/ld-linux-x86-64.so.2"

/* Logical section identifier for symbol definitions (mapped to the emitted
 * section index by the writer). */
enum elf64_sect_kind {
	ELF64_SECT_UNDEF = 0,
	ELF64_SECT_TEXT = 1,
	ELF64_SECT_RODATA = 2,
	ELF64_SECT_DATA = 3,
	ELF64_SECT_BSS = 4,
	ELF64_SECT_ABS = 5,
};

/* A symbol for .dynsym (exports) or .symtab (debug). */
struct elf64_sym {
	const char *name;
	uint64_t value;          /* virtual address */
	uint64_t size;           /* byte size (0 if unknown) */
	uint8_t bind;            /* ELF64_STB_* (exports default to GLOBAL if 0) */
	uint8_t type;            /* ELF64_STT_* */
	uint8_t sect;            /* enum elf64_sect_kind (0 inferred for exports) */
};

/* An additional non-allocated section emitted when debug is non-zero
 * (for example DWARF .debug_info, .debug_abbrev, .debug_line, .debug_str). */
struct elf64_extra_sect {
	const char *name;
	const uint8_t *bytes;
	uint64_t size;
	uint32_t type;           /* 0 defaults to ELF64_SHT_PROGBITS */
	uint64_t flags;          /* usually 0 */
	uint64_t align;          /* 0 defaults to 1 */
};

/* Input description for static, dynamic and shared ELF64 images.
 * For *_layout() queries, text/rodata/data pointers and entry may be NULL/0;
 * only sizes and dynamic symbol/library names are required. */
struct elf64_image {
	uint16_t machine;        /* EM_AARCH64 or EM_X86_64 */
	uint64_t base_vaddr;     /* 0 -> default (0x400000 exec, 0 shared) */
	uint64_t entry;          /* virtual address of entry point */

	const uint8_t *text;
	uint64_t text_size;
	const uint8_t *rodata;
	uint64_t rodata_size;
	const uint8_t *data;
	uint64_t data_size;
	uint64_t bss_size;
	uint64_t tbss_size;      /* zero-initialized TLS, dynamic executables only, 8-byte alignment */

	/* Dynamic linking and shared library metadata. */
	const char *interp;      /* NULL -> default per machine (dynamic only) */
	const char *soname;      /* DT_SONAME (shared only, optional) */
	const char *const *needed;
	uint32_t nneeded;
	const char *const *imports; /* one 8-byte GOT + GLOB_DAT slot each */
	uint32_t nimports;
	const struct elf64_sym *exports;
	uint32_t nexports;

	/* Optional debug sections and symbol table. */
	int debug;
	const struct elf64_sym *syms;
	uint32_t nsyms;
	const struct elf64_extra_sect *extra_sects;
	uint32_t nextra_sects;
};

/* Deterministic address and segment layout returned by *_layout(). */
struct elf64_layout {
	uint64_t base_vaddr;
	uint64_t text_vaddr;
	uint64_t rodata_vaddr;
	uint64_t got_vaddr;      /* import i lives at got_vaddr + i * 8 (0 if none) */
	uint64_t dynamic_vaddr;  /* 0 for static */
	uint64_t data_vaddr;     /* 0 when static with no data/bss */
	uint64_t bss_vaddr;      /* 0 when static with no data/bss */
	uint64_t rx_filesz;      /* PT_LOAD RX p_filesz and p_memsz */
	uint64_t rw_off;         /* PT_LOAD RW p_offset (0 if !has_rw) */
	uint64_t rw_vaddr;       /* PT_LOAD RW p_vaddr (0 if !has_rw) */
	uint64_t rw_filesz;      /* PT_LOAD RW p_filesz */
	uint64_t rw_memsz;       /* PT_LOAD RW p_memsz */
	uint16_t phnum;          /* number of program headers */
	uint8_t has_rw;          /* 1 if PT_LOAD RW is emitted */
};

/* An arena-allocated ELF64 image buffer. */
struct elf64_buf {
	uint8_t *bytes;
	size_t size;
};

/* SysV ELF symbol hash function (used in .hash). */
uint32_t elf64_sysv_hash(const char *name);

/* Layout queries: compute exact virtual addresses before finalizing code.
 * Returns 0 on success, -1 on invalid input. */
int elf64_static_layout(const struct elf64_image *img, struct elf64_layout *out);
int elf64_dynamic_layout(const struct elf64_image *img, struct elf64_layout *out);
int elf64_shared_layout(const struct elf64_image *img, struct elf64_layout *out);

/* ELF64 emitters: allocate the complete ELF file in arena a and store it in
 * out. Returns 0 on success, -1 on invalid input. */
int elf64_write_static(arena *a, const struct elf64_image *img, struct elf64_buf *out);
int elf64_write_dynamic(arena *a, const struct elf64_image *img, struct elf64_buf *out);
int elf64_write_shared(arena *a, const struct elf64_image *img, struct elf64_buf *out);

/* Writes buf to fp. Returns 0 on success, -1 on I/O error. */
int elf64_write_fp(const struct elf64_buf *buf, FILE *fp);

/* Prints the ELF header's facts and the program headers of the image b
 * (n bytes), read back as readelf -l would (docs/host.md §10). 0, or -1
 * with a line saying why when b is not a 64-bit little-endian ELF file. */
int elf64_print_segments(const uint8_t *b, size_t n, FILE *out);

/* Prints a dynamic image's interpreter, its dynamic section (NEEDED and
 * SONAME by name), its relocations against the dynamic symbols' names and
 * those symbols (docs/host.md §19.5), as readelf -l, -d, -r and --dyn-syms
 * would; nothing for a static image. 0, or -1 (with a line saying why when
 * it is an ELF file). */
int elf64_print_dynamic(const uint8_t *b, size_t n, FILE *out);

#endif
