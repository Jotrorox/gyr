#ifndef GYR_MACHO_H
#define GYR_MACHO_H

/* 64-bit ARM64 Mach-O writer for macOS (Phase 4, Tasks 81–83).
 *
 * Emits PIE executables (MH_EXECUTE) and shared libraries (MH_DYLIB) with
 * 16 KB page-aligned segments, stub-free direct GOT imports bound by dyld via
 * LC_DYLD_INFO_ONLY bind opcodes, rebase opcodes for internal data pointers,
 * a compressed radix export trie, symbol/string tables, deterministic SHA-256
 * LC_UUID, and an embedded ad-hoc Apple Silicon code signature (sign.h).
 *
 * Two-pass usage for code generators:
 *   1. Populate struct macho_input sizes/counts (section byte pointers may be
 *      NULL) and call macho_layout() to obtain exact section virtual addresses
 *      (text_vmaddr, const_vmaddr, got_vmaddr, data_vmaddr, bss_vmaddr).
 *   2. Emit/patch AArch64 PC-relative addressing (adrp+add / adrp+ldr).
 *   3. Call macho_write() to produce the complete, signed Mach-O image. */

#include "arena.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Mach-O 64-bit header constants (little-endian). */
#define MACHO_MAGIC_64              0xfeedfacfu
#define MACHO_CPU_TYPE_ARM64        0x0100000cu /* CPU_TYPE_ARM | CPU_ARCH_ABI64 */
#define MACHO_CPU_SUBTYPE_ARM64_ALL 0u

#define MACHO_EXECUTE               2u          /* MH_EXECUTE */
#define MACHO_DYLIB                 6u          /* MH_DYLIB */

#define MACHO_MH_NOUNDEFS           0x00000001u
#define MACHO_MH_DYLDLINK           0x00000004u
#define MACHO_MH_TWOLEVEL           0x00000080u
#define MACHO_MH_NO_REEXPORTED      0x00100000u
#define MACHO_MH_PIE                0x00200000u

/* Apple Silicon ARM64 page geometry and base addresses. */
#define MACHO_PAGE_SIZE             0x4000ULL       /* 16 KB */
#define MACHO_PAGEZERO_SIZE         0x100000000ULL  /* 4 GB */
#define MACHO_EXEC_BASE             0x100000000ULL
#define MACHO_DYLIB_BASE            0x0ULL

/* VM protections. */
#define MACHO_PROT_NONE             0u
#define MACHO_PROT_READ             1u
#define MACHO_PROT_WRITE            2u
#define MACHO_PROT_EXEC             4u

/* Load command constants. */
#define MACHO_LC_SYMTAB             0x00000002u
#define MACHO_LC_DYSYMTAB           0x0000000bu
#define MACHO_LC_LOAD_DYLIB         0x0000000cu
#define MACHO_LC_ID_DYLIB           0x0000000du
#define MACHO_LC_LOAD_DYLINKER      0x0000000eu
#define MACHO_LC_SEGMENT_64         0x00000019u
#define MACHO_LC_UUID               0x0000001bu
#define MACHO_LC_CODE_SIGNATURE     0x0000001du
#define MACHO_LC_SOURCE_VERSION     0x0000002au
#define MACHO_LC_BUILD_VERSION      0x00000032u
#define MACHO_LC_DYLD_INFO_ONLY     0x80000022u
#define MACHO_LC_MAIN               0x80000028u

/* Build version defaults. */
#define MACHO_PLATFORM_MACOS        1u
#define MACHO_PLATFORM_IOS          2u
#define MACHO_PLATFORM_IOSSIMULATOR 7u
#define MACHO_VERSION(maj, min, pat) \
	((((uint32_t)(maj)) << 16) | (((uint32_t)(min)) << 8) | ((uint32_t)(pat)))
#define MACHO_DEFAULT_MINOS         MACHO_VERSION(14, 0, 0)
#define MACHO_IOS_DEFAULT_MINOS     MACHO_VERSION(17, 0, 0)
#define MACHO_DEFAULT_SDK           MACHO_VERSION(14, 0, 0)

/* Default system libraries / dynamic linker. */
#define MACHO_DEFAULT_DYLINKER      "/usr/lib/dyld"
#define MACHO_DEFAULT_LIBSYSTEM     "/usr/lib/libSystem.B.dylib"

/* Imported symbol bound by dyld into __DATA,__got[i] (8 bytes per slot). */
struct macho_import {
	const char *name;       /* Mach-O name with leading '_', e.g. "_write" */
	uint32_t dylib_ordinal; /* 1-based index into dylibs[]; 0 defaults to 1;
				 * MACHO_ORDINAL_FLAT: whichever loaded image defines it */
};

/* An import dyld looks up in every image loaded (BIND_SPECIAL_DYLIB_FLAT_LOOKUP),
 * as ld64's -undefined dynamic_lookup binds: a C function of [c] shared, whose
 * library Gyr does not know (docs/host.md §19.3). */
#define MACHO_ORDINAL_FLAT 0xfffffffeu

/* Exported symbol written into the LC_DYLD_INFO_ONLY export trie and symtab. */
struct macho_export {
	const char *name;       /* Mach-O name with leading '_', e.g. "_gyr_add" */
	uint64_t vmaddr;        /* virtual address (must be >= text_seg_vmaddr) */
};

/* Additional symbol for LC_SYMTAB (local functions/statics for debuggers). */
struct macho_sym {
	const char *name;       /* Mach-O symbol name */
	uint64_t vmaddr;        /* virtual address */
};

/* Description of a Mach-O executable or dylib to lay out and write. */
struct macho_input {
	uint32_t filetype;             /* MACHO_EXECUTE or MACHO_DYLIB */
	const char *ident;             /* signature identifier (NULL -> "a.out") */
	const char *install_name;      /* MH_DYLIB LC_ID_DYLIB path (NULL -> ident) */

	/* __TEXT segment contents */
	const uint8_t *text;           /* __text machine code (may be NULL in macho_layout) */
	size_t text_size;
	const uint8_t *rodata;         /* __const read-only data (optional) */
	size_t rodata_size;
	uint64_t entry_offset;         /* MH_EXECUTE: entry offset within __text */
	uint64_t stack_size;           /* MH_EXECUTE: LC_MAIN stacksize (0 = OS default) */

	/* __DATA segment contents */
	const uint8_t *data;           /* __data initialized mutable data (optional) */
	size_t data_size;
	size_t bss_size;               /* __bss zero-initialized mutable data */

	/* Dynamic linking */
	const char *const *dylibs;     /* LC_LOAD_DYLIB paths; 0 -> libSystem.B.dylib */
	uint32_t ndylibs;
	const struct macho_import *imports;
	uint32_t nimports;
	const struct macho_export *exports;
	uint32_t nexports;
	const uint64_t *rebases;       /* offsets within __DATA holding internal 64-bit ptrs */
	uint32_t nrebases;

	/* Optional local symbols for LC_SYMTAB */
	const struct macho_sym *locals;
	uint32_t nlocals;

	/* Optional version overrides (0 -> 14.0.0) and signing control */
	uint32_t minos;
	uint32_t sdk;
	int no_sign;                   /* 1 = omit LC_CODE_SIGNATURE (reserves header room) */
};

/* Exact virtual addresses and file offsets computed before emitting code. */
struct macho_layout {
	uint64_t text_seg_vmaddr;
	uint64_t text_seg_vmsize;
	uint64_t text_seg_filesize;
	uint64_t text_vmaddr;
	uint64_t text_fileoff;
	uint64_t const_vmaddr;
	uint64_t const_fileoff;
	uint32_t text_nsects;

	int has_data_seg;              /* 1 if nimports > 0 || data_size > 0 || bss_size > 0 */
	int data_zerofill;             /* 1 if has_data_seg && data_size == 0 (filesize = 0) */
	uint32_t data_seg_index;       /* segment index for dyld bind/rebase opcodes */
	uint32_t data_nsects;
	uint64_t data_seg_vmaddr;
	uint64_t data_seg_vmsize;
	uint64_t data_seg_fileoff;
	uint64_t data_seg_filesize;
	uint64_t got_vmaddr;           /* slot i is at got_vmaddr + i * 8 */
	uint64_t got_fileoff;          /* 0 when data_zerofill */
	uint64_t got_size;             /* nimports * 8 */
	uint64_t data_vmaddr;
	uint64_t data_fileoff;         /* 0 when data_zerofill */
	uint64_t bss_vmaddr;

	uint64_t linkedit_vmaddr;
	uint64_t linkedit_fileoff;

	uint32_t ncmds;
	uint32_t sizeofcmds;
	uint32_t headers_end;          /* 32 + sizeofcmds */
	uint32_t entry_fileoff;        /* MH_EXECUTE: LC_MAIN entryoff */
};

/* Computes exact section VM addresses and file offsets for in. Does not read
 * in->text, in->rodata, in->data, in->imports, in->exports, or in->rebases.
 * Returns 0 on success, or -1 with a message in err (if non-NULL). */
int macho_layout(const struct macho_input *in, struct macho_layout *out, char *err, size_t errlen);

/* Emits a complete 64-bit ARM64 Mach-O image into arena a, computing the
 * deterministic LC_UUID and embedding an ad-hoc Apple Silicon code signature
 * (unless in->no_sign is non-zero). If layout_out is non-NULL, writes the
 * computed layout there.
 * Returns 0 on success, or -1 with a message in err (if non-NULL). */
int macho_write(arena *a, const struct macho_input *in, uint8_t **out, size_t *out_len,
		struct macho_layout *layout_out, char *err, size_t errlen);

/* Atomically writes a Mach-O image to path via a sibling temporary file +
 * chmod (0755 if executable else 0644) + rename, ensuring XNU sees a fresh
 * inode and never reuses stale cached code-signature state.
 * Returns 0 on success, or -1 with a message in err (if non-NULL). */
int macho_write_file(const char *path, const uint8_t *buf, size_t len, int executable, char *err,
		     size_t errlen);

/* Prints the header's facts, the LC_SEGMENT_64 commands and the names of
 * the other load commands of the image b (n bytes), read back as otool -l
 * would (docs/host.md §10). 0, or -1 with a line saying why. */
int macho_print_segments(const uint8_t *b, size_t n, FILE *out);

/* Prints what dyld reads of the image b (docs/host.md §19.5): the
 * libraries it loads and a dylib's own install name, every bind of its
 * bind opcodes (address, symbol, library ordinal or flat lookup) and every
 * name of its export trie, as dyld_info -dylibs -fixups -exports would.
 * 0, or -1 with a line saying why. */
int macho_print_dynamic(const uint8_t *b, size_t n, FILE *out);

#endif
