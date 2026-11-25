#ifndef MOTE_SIGN_H
#define MOTE_SIGN_H

/* Ad-hoc Apple Silicon Mach-O code signer and verifier (Phase 4, Task 82).
 *
 * Builds an embedded LC_CODE_SIGNATURE SuperBlob containing a version 0x20400
 * SHA-256 CodeDirectory with CS_ADHOC | CS_LINKER_SIGNED flags and 4 KB page
 * hashes. Self-contained and portable across host operating systems: requires
 * no Apple SDK headers and never invokes /usr/bin/codesign. */

#include "arena.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Code signature magic values and CodeDirectory constants (big-endian on disk). */
#define CS_MAGIC_EMBEDDED_SIGNATURE 0xfade0cc0u
#define CS_MAGIC_CODEDIRECTORY      0xfade0c02u
#define CS_SLOT_CODEDIRECTORY       0u

#define CS_CD_VERSION               0x00020400u /* includes execSegBase/Limit/Flags */
#define CS_FLAG_ADHOC               0x00000002u
#define CS_FLAG_LINKER_SIGNED       0x00020000u
#define CS_FLAGS_ADHOC_LINKER       (CS_FLAG_ADHOC | CS_FLAG_LINKER_SIGNED)

#define CS_HASHTYPE_SHA256          2u
#define CS_HASHSIZE_SHA256          32u
#define CS_PAGE_SHIFT               12u         /* 2^12 = 4096 bytes per code page */
#define CS_PAGE_SIZE                (1u << CS_PAGE_SHIFT)

#define CS_EXECSEG_MAIN_BINARY      0x1ULL      /* MH_EXECUTE; 0 for MH_DYLIB */

#define CS_SUPERBLOB_HEADER_SIZE    20u         /* 12-byte header + 1 * 8-byte BlobIndex */
#define CS_CD_HEADER_SIZE           88u         /* version 0x20400 CodeDirectory header */

/* Returns the 16-byte-aligned byte size of an embedded ad-hoc signature for a
 * Mach-O image whose LC_CODE_SIGNATURE begins at byte offset code_limit and
 * carries identifier ident (NULL or "" defaults to "a.out"). */
size_t macho_sign_size(uint64_t code_limit, const char *ident);

/* Encodes the CS_SuperBlob + CS_CodeDirectory for image[0 .. code_limit) into
 * out (which must hold at least macho_sign_size(code_limit, ident) bytes).
 * Trailing padding bytes up to 16-byte alignment are zeroed.
 * Returns 0 on success, -1 on invalid arguments or insufficient out_cap. */
int macho_sign_blob(const uint8_t *image, uint64_t code_limit, uint64_t exec_seg_base,
		    uint64_t exec_seg_limit, uint64_t exec_seg_flags, const char *ident,
		    uint8_t *out, size_t out_cap, size_t *out_len);

/* Signs a 64-bit Mach-O buffer in memory, replacing an existing
 * LC_CODE_SIGNATURE or appending one if the header has room. Allocates the
 * signed output buffer in arena a. ident may be NULL (defaults to "a.out").
 * Returns 0 on success, or -1 with a message in err (if non-NULL). */
int macho_sign_buf(arena *a, const uint8_t *in, size_t in_len, const char *ident, uint8_t **out,
		   size_t *out_len, char *err, size_t errlen);

/* Reads a 64-bit Mach-O file at path, signs or re-signs it with ident (NULL or
 * "" uses the basename of path), and atomically replaces path via a temporary
 * sibling + rename so XNU drops any cached vnode code-signature state.
 * Returns 0 on success, or -1 with a message in err (if non-NULL). */
int macho_sign_file(const char *path, const char *ident, char *err, size_t errlen);

/* Parses LC_CODE_SIGNATURE in a 64-bit Mach-O buffer, recomputes every page's
 * SHA-256 digest over [0 .. codeLimit), and verifies exact match. When out is
 * non-NULL, prints a human-readable summary of the CodeDirectory and CDHash.
 * Returns 0 if valid, or -1 with a message in err (if non-NULL). */
int macho_verify_signature(const uint8_t *buf, size_t len, FILE *out, char *err, size_t errlen);

#endif
