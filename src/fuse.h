#ifndef MOTE_FUSE_H
#define MOTE_FUSE_H

/* mote fuse: an ESP part's eFuse read through the ROM loader and decoded
 * by the manifest's EFUSE_TABLE, and the dry run of a burn. The
 * specification is docs/esp.md §14 (and docs/manifest.md §29 for the
 * table).
 *
 * Nothing here writes an eFuse, and nothing can: the reading goes through
 * esp_read_regs (READ_REG only), and flash_esp.c refuses any register
 * write into an eFuse controller's window (docs/esp.md §14.5). A plan is
 * computed and printed, never sent. */

#include "manifest.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define FUSE_VALUE_BYTES 32    /* the widest field: 256 bits */
#define FUSE_MAX_CHANGES 16    /* changes of one dry run */
#define FUSE_DUMP_MAX 16384    /* bytes of a dump file */

/* The eFuse's words as read, block by block, in the table's order. */
struct fuse_state {
	uint32_t w[MF_MAX_EFUSE_BLOCKS][MF_EFUSE_WORDS];
};

/* A field's value, little-endian: byte i holds bits 8 i to 8 i + 7. */
typedef uint8_t fuse_value[FUSE_VALUE_BYTES];

/* The field named name, in either case; NULL when the table has none. */
const struct mf_efuse_field *fuse_field(const struct mf_efuse *t, const char *name);
/* The block named name (BLOCK4), or the block of the bytes field that
 * covers a whole block (BLOCK_KEY0); -1 when neither. */
int fuse_block(const struct mf_efuse *t, const char *name);
/* The field's value in s, and the same as a number for a field of at most
 * 32 bits. */
void fuse_get(const struct fuse_state *s, const struct mf_efuse_field *f, fuse_value v);
uint32_t fuse_get32(const struct fuse_state *s, const struct mf_efuse_field *f);
/* The field's bits in s set to v. */
void fuse_put(struct fuse_state *s, const struct mf_efuse_field *f, const fuse_value v);
/* Is WR_DIS bit wr (RD_DIS bit rd) set in s? 0 for -1 or a table
 * without the field. */
int fuse_wr_set(const struct mf_efuse *t, const struct fuse_state *s, int wr);
int fuse_rd_set(const struct mf_efuse *t, const struct fuse_state *s, int rd);
/* The value as docs/esp.md §14.2 prints it, into buf. */
void fuse_format(const struct mf_efuse *t, const struct mf_efuse_field *f, const fuse_value v,
		 char *buf, size_t n);

/* ---- dumps (docs/esp.md §14.3) ------------------------------------------------------- */

/* The n bytes of a dump file into s: every block of t once, each with its
 * words. 0, or -1 with the line and the reason in err. */
int fuse_dump_parse(const struct mf_efuse *t, const char *text, size_t n, struct fuse_state *s,
		    char *err, size_t errlen);
void fuse_dump_write(FILE *out, const struct mf_efuse *t, const struct fuse_state *s,
		     const char *title);

/* ---- what is printed ------------------------------------------------------------------- */

void fuse_print_table(FILE *out, const struct manifest *m);
/* mote fuse --read's output; source names where s came from. */
void fuse_print_read(FILE *out, const struct mf_efuse *t, const struct fuse_state *s,
		     const char *title, const char *source);

/* ---- dry runs (docs/esp.md §14.4) ---------------------------------------------------- */

struct fuse_change {
	const struct mf_efuse_field *f;
	fuse_value v;
};
struct fuse_plan {
	struct fuse_change c[FUSE_MAX_CHANGES];
	uint32_t n;
};

/* VALUE for field f (docs/esp.md §14.4) into v. 0, or -1 with the reason
 * in err. */
int fuse_parse_value(const struct mf_efuse *t, const struct mf_efuse_field *f, const char *text,
		     fuse_value v, char *err, size_t errlen);
/* Adds a change; -1 with the reason in err when f is in the plan already
 * or the plan is full. */
int fuse_plan_add(struct fuse_plan *p, const struct mf_efuse_field *f, const fuse_value v,
		  char *err, size_t errlen);
/* secure_boot_digestN as a plan (docs/esp.md §14.4): the digest into a
 * key block (key: its number, BLOCK_KEYk; -1: the first free one), the
 * block's purpose and both write-protect bits. *chosen gets the key
 * number. 0 when the plan got the changes, 1 when nothing is needed (the
 * digest is there under that purpose), -1 with the reason in err. */
int fuse_digest_plan(const struct mf_efuse *t, const struct fuse_state *s, int slot,
		     const uint8_t digest[32], int key, struct fuse_plan *p, int *chosen,
		     char *err, size_t errlen);
/* The checks of §14.4 against s, each refusal through refuse (one line
 * each, no newline); the number of refusals. */
int fuse_check(const struct mf_efuse *t, const struct fuse_state *s, const struct fuse_plan *p,
	       void (*refuse)(void *ctx, const char *line), void *ctx);
/* The plan applied to s into after (checked or not). */
void fuse_apply(const struct fuse_state *s, const struct fuse_plan *p, struct fuse_state *after);
/* The changes, the words, the consequences (§14.4). */
void fuse_print_plan(FILE *out, const struct mf_efuse *t, const struct fuse_state *before,
		     const struct fuse_plan *p);

#endif
