#ifndef MOTE_UF2_H
#define MOTE_UF2_H

/* UF2 files and flashing by copy. The specification is docs/flash.md §9.
 *
 * uf2.c writes an image as UF2 blocks and reads a UF2 file back,
 * checking every field mote relies on, and prints its block table; it
 * also holds the CRC-32 the RP2040's boot ROM checks its second-stage
 * loader with. flash_uf2.c finds the USB drive a boot ROM shows, checks
 * that it is the image's part, copies the file and waits for the drive to
 * go. */

#include "arena.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define UF2_BLOCK 512                 /* bytes of a block */
#define UF2_PAYLOAD 256               /* data bytes mote puts in a block */
#define UF2_MAX_BLOCKS 65536          /* 16 MiB of payload */
#define UF2_MAGIC0 0x0A324655u        /* "UF2\n" */
#define UF2_MAGIC1 0x9E5D5157u
#define UF2_MAGIC_END 0x0AB16F30u
#define UF2_FLAG_NOT_MAIN 0x00000001u /* not for the main flash */
#define UF2_FLAG_FAMILY 0x00002000u   /* the family ID field is set */

/* CRC-32/MPEG-2: polynomial 0x04C11DB7, from 0xFFFFFFFF, most significant
 * bit first, no reflection, no final XOR: what the RP2040's boot ROM
 * checks the last four bytes of its second-stage loader against. */
uint32_t crc32_mpeg2(const uint8_t *b, size_t n);
/* The CRC continued over n more bytes (crc32_mpeg2 starts it at 0xFFFFFFFF). */
uint32_t crc32_mpeg2_more(uint32_t crc, const uint8_t *b, size_t n);

/* Blocks of the n bytes from addr (a multiple of 256). */
uint32_t uf2_count(uint32_t n);
/* The n bytes from addr as UF2 blocks of family into out (uf2_count(n)
 * × 512 bytes): 256 data bytes each, the last padded with zeros. */
void uf2_encode(uint8_t *out, uint32_t addr, const uint8_t *b, uint32_t n, uint32_t family);

/* A block read back: its target address and its 256 data bytes. */
struct uf2_block {
	uint32_t addr;
	const uint8_t *data;          /* into the file's bytes */
};

/* A UF2 file read back (uf2_read): its blocks in file order. */
struct uf2_file {
	uint32_t family;
	struct uf2_block *blocks;
	uint32_t n;
};

/* Reads the len bytes of a UF2 file (docs/flash.md §9.1): whole 512-byte
 * blocks, both magics and the final one, the family flag and no other,
 * the same family in every block, 256 data bytes at a 256-aligned
 * address, block numbers 0..n-1 with n blocks in all, addresses rising
 * without overlap. 0, or -1 with the first problem in err. f's table is
 * allocated in a; its blocks point into file. */
int uf2_read(arena *a, const uint8_t *file, size_t len, struct uf2_file *f, char *err,
	     size_t errlen);

/* The block table (docs/flash.md §9.1): a header naming the file, the
 * blocks and the family (with part, when not NULL), then one line per run
 * of consecutive blocks with its addresses and the CRC-32/MPEG-2 of its
 * data. */
void uf2_print(const struct uf2_file *f, const char *name, const char *part, FILE *out);

/* ---- flashing by copy (flash_uf2.c) ------------------------------------------------ */

#define UF2_TIMEOUT_MS 30000          /* for the drive to go after the copy */

struct uf2_flash_opts {
	const char *drive;            /* --drive or MOTE_DRIVE: the drive's directory; NULL: look */
	const char *volume;           /* the drive's volume name: "RPI-RP2" */
	const char *board;            /* the Board-ID its INFO_UF2.TXT must give */
	const char *part;             /* the image's part, for messages */
	const char *root;             /* prefix of the places looked in ("": /); tests set it */
	/* the parts std's manifests name by Board-ID, to name the drive's */
	const char *const *boards, *const *parts;
	uint32_t nparts;
};

/* Looks for the drive (docs/flash.md §9.2): the forced one, else the
 * volume under ROOT/media/USER/, ROOT/media/USER/LABEL... and
 * ROOT/run/media/USER/, and ROOT/Volumes/. 1 with its path, 0 when none
 * is mounted, -1 with err when two are. */
int uf2_find_drive(const struct uf2_flash_opts *o, char *path, size_t cap, char *err, size_t errlen);
/* Checks the drive at path by its INFO_UF2.TXT: refused when its Board-ID
 * is not o->board (naming the part it is), or when it has none and the
 * drive was not forced. 0 (*note set when a forced drive has no
 * INFO_UF2.TXT), or -1 with err. */
int uf2_check_drive(const struct uf2_flash_opts *o, const char *path, int *note, char *err,
		    size_t errlen);
/* Writes the n bytes to path/name with write and fsync. 0, or -1 with err. */
int uf2_copy(const char *path, const char *name, const uint8_t *b, size_t n, char *err,
	     size_t errlen);
/* Waits up to timeout_ms for the drive at path to go (the boot ROM
 * reboots into the program). 0, or -1 with err. */
int uf2_wait_gone(const char *path, int timeout_ms, char *err, size_t errlen);

#endif
