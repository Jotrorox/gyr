#ifndef MOTE_ESP_SECURE_H
#define MOTE_ESP_SECURE_H

/* Signed ESP images: Secure Boot V2's signature sector after an image.
 * The specification is docs/esp.md §13; the block itself is rsa.h's
 * (docs/crypto.md §7).
 *
 * esp_secure.c works out what a signature covers of an image (the secure
 * padding of an application, 0xFF to 4 KB for a bootloader), signs it,
 * appends further blocks, and reads a signed file back with every block
 * verified. Nothing here touches a device or an eFuse. */

#include "arena.h"
#include "esp_image.h"
#include "rsa.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define ESP_SECURE_KEY_MAX 16384   /* bytes of a key file */

/* The signature sector of a file, read back. */
struct esp_sector {
	uint32_t content;             /* bytes the signature covers: where the sector starts */
	uint8_t digest[SHA256_LEN];   /* their SHA-256 */
	int n;                        /* blocks, 1 to RSA_SB2_BLOCKS */
	int tail_ok;                  /* the bytes after the last block are 0xFF */
	struct {
		int ok;                   /* rsa_sb2_verify's answer was yes */
		uint8_t key[SHA256_LEN];  /* the key digest, when the block parses */
		char why[RSA_ERR];        /* else the reason */
	} blk[RSA_SB2_BLOCKS];
};

/* The content of the unsigned image b (n bytes) in a, *len bytes, a
 * multiple of 4096 (docs/esp.md §13.2): with a flash-mapped segment the
 * image with its padding segment, ending on a multiple of 64 KB; without
 * one the image and 0xFF. NULL with the reason in err. */
uint8_t *esp_secure_content(arena *a, const uint8_t *b, size_t n, uint32_t *len, char *err,
			    size_t errlen);
/* 1 when the n bytes of b end with a signature sector, s filled with
 * every block's verdict; 0 when b is not signed. */
int esp_secure_read(const uint8_t *b, size_t n, struct esp_sector *s);
/* 1 when every block verified and the sector's remainder is erased. */
int esp_secure_ok(const struct esp_sector *s);
/* The dump's lines (docs/esp.md §13.3). */
void esp_secure_print(const struct esp_sector *s, FILE *out);
/* b signed by key with this salt, in a, *len bytes: the content and a
 * sector with block 0, or, when b is signed already, b with its next
 * block. *index is the block made. NULL with the reason in err. */
uint8_t *esp_secure_sign(arena *a, const uint8_t *b, size_t n, const struct rsa_key *key,
			 const uint8_t salt[RSA_PSS_SALT], uint32_t *len, int *index, char *err,
			 size_t errlen);
/* The digest a KEY block of the eFuse holds for pub (docs/crypto.md
 * §7.3); -1 with err unless the key has 3072 bits. */
int esp_secure_key_digest(const struct rsa_pub *pub, uint8_t out[SHA256_LEN], char *err,
			  size_t errlen);

/* A signing key from its file (docs/esp.md §13.4). */
struct esp_sign_key {
	int has_private;              /* key is filled; else pub alone */
	struct rsa_key key;
	struct rsa_pub pub;
	uint8_t digest[SHA256_LEN];   /* esp_secure_key_digest of it */
};
/* Reads path: a private key (refused when its file is accessible to
 * group or others), or a public key. 3072 bits. 0, or -1 with err. */
int esp_secure_load_key(const char *path, struct esp_sign_key *k, char *err, size_t errlen);
void esp_secure_wipe_key(struct esp_sign_key *k);

#endif
