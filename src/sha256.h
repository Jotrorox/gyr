#ifndef MOTE_SHA256_H
#define MOTE_SHA256_H

/* SHA-256 (FIPS 180-4), on the host: the digest an ESP32 application
 * image ends with, the hash of RSASSA-PSS and of MGF1 in rsa.c, and
 * mote crypto sha256 (docs/crypto.md §2). */

#include <stddef.h>
#include <stdint.h>

#define SHA256_LEN 32    /* bytes of a digest */
#define SHA256_BLOCK 64  /* bytes of a message block */

struct sha256 {
	uint32_t h[8];              /* the state, H0..H7 */
	uint64_t len;               /* message bytes taken so far */
	uint8_t buf[SHA256_BLOCK];  /* the bytes of a block not yet full: len % 64 of them */
};

void sha256_init(struct sha256 *s);
/* The compression function (§6.2.2) over one 64-byte block, for a model
 * of an engine that is fed whole blocks (sim_accel.c). */
void sha256_compress(uint32_t h[8], const uint8_t *block);
/* n more bytes of the message, in pieces of any size. */
void sha256_update(struct sha256 *s, const void *data, size_t n);
/* Pads, writes the digest and wipes s: start again with sha256_init. */
void sha256_final(struct sha256 *s, uint8_t out[SHA256_LEN]);
/* The three in one, for a message in memory. */
void sha256(const void *data, size_t n, uint8_t out[SHA256_LEN]);

#endif
