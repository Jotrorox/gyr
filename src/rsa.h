#ifndef MOTE_RSA_H
#define MOTE_RSA_H

/* RSA on the host (docs/crypto.md §3-§7): a fixed-limit bignum, Montgomery
 * multiplication, a constant-time modular exponentiation, RSA keys read
 * from PEM, RSASSA-PSS with SHA-256 and MGF1-SHA-256 (RFC 8017), and the
 * signature block of Espressif's Secure Boot V2.
 *
 * Nothing here allocates: every number is an array of RSA_MAX_LIMBS
 * limbs in the caller's storage or on the stack. A function that can
 * fail returns 0, or -1 with one line in err (when err is not NULL). */

#include <stddef.h>
#include <stdint.h>

#include "sha256.h"

#define RSA_MAX_BITS 4096                  /* the largest modulus */
#define RSA_MIN_BITS 1024                  /* the smallest one a key may have */
#define RSA_MAX_LIMBS (RSA_MAX_BITS / 32)
#define RSA_MAX_BYTES (RSA_MAX_BITS / 8)
#define RSA_DER_MAX 4096                   /* bytes of a key's DER encoding */
#define RSA_ERR 200                        /* bytes of an error line, enough for any */

/* ---- the bignum (docs/crypto.md §3) -------------------------------------
 *
 * A number is k 32-bit limbs, least significant first; k is public (it
 * follows from the size of a modulus) and the time of every function
 * below depends on the limb counts alone, never on the limbs' values,
 * unless its comment says "variable time". */

/* r = a + b over k limbs; the carry out (0 or 1). r may be a or b. */
uint32_t bn_add(uint32_t *r, const uint32_t *a, const uint32_t *b, int k);
/* r = a - b over k limbs; the borrow out (0 or 1), so 1 when a < b. */
uint32_t bn_sub(uint32_t *r, const uint32_t *a, const uint32_t *b, int k);
/* r = mask ? a : b, mask being all ones or zero. */
void bn_select(uint32_t *r, const uint32_t *a, const uint32_t *b, uint32_t mask, int k);
/* 1 when a == b over k limbs, else 0. */
uint32_t bn_equal(const uint32_t *a, const uint32_t *b, int k);
/* r (ka + kb limbs) = a * b, schoolbook. r overlaps neither. */
void bn_mul(uint32_t *r, const uint32_t *a, int ka, const uint32_t *b, int kb);
/* r (k limbs) = a (ka limbs, at most 2 * RSA_MAX_LIMBS + 1) mod m (k
 * limbs, not zero): binary long division, a conditional subtraction per
 * bit of a. */
void bn_mod(uint32_t *r, const uint32_t *a, int ka, const uint32_t *m, int k);
/* -m0^-1 mod 2^32 for an odd m0: Montgomery's M'. */
uint32_t bn_n0inv(uint32_t m0);
/* rr = R^2 mod m, with R = 2^(32 k). */
void bn_mont_rr(uint32_t *rr, const uint32_t *m, int k);
/* r = a * b * R^-1 mod m (CIOS), for an odd m of k limbs, a * b < m * R,
 * n0 = bn_n0inv(m[0]). r may be a or b. */
void bn_mont_mul(uint32_t *r, const uint32_t *a, const uint32_t *b, const uint32_t *m,
		 uint32_t n0, int k);
/* r = base^e mod m: m odd, k limbs; base < m; e of ke limbs, every one of
 * which is walked (leading zeros too). A fixed window of 4 bits, the
 * table read whole under a mask for each window (docs/crypto.md §4). */
void bn_modexp(uint32_t *r, const uint32_t *base, const uint32_t *e, int ke, const uint32_t *m,
	       int k);
/* The n big-endian bytes at b as k limbs; -1 when the value needs more. */
int bn_from_be(uint32_t *r, int k, const uint8_t *b, size_t n);
/* a as exactly n bytes, big-endian (to_le: little-endian), truncated or
 * zero-extended. */
void bn_to_be(uint8_t *b, size_t n, const uint32_t *a, int k);
void bn_to_le(uint8_t *b, size_t n, const uint32_t *a, int k);
/* The number of significant bits of a. Variable time. */
int bn_bits(const uint32_t *a, int k);
/* Zeroes n bytes in a way the compiler keeps. */
void bn_wipe(void *p, size_t n);

/* ---- keys (docs/crypto.md §5) ------------------------------------------- */

struct rsa_pub {
	int bits;                     /* of the modulus */
	int k;                        /* its limbs: (bits + 31) / 32 */
	uint32_t n[RSA_MAX_LIMBS];
	uint32_t e[RSA_MAX_LIMBS];
};

struct rsa_key {
	struct rsa_pub pub;
	uint32_t d[RSA_MAX_LIMBS];
	int crt;                      /* p, q, dp, dq and qinv are there */
	int h;                        /* limbs of the larger prime */
	uint32_t p[RSA_MAX_LIMBS], q[RSA_MAX_LIMBS];
	uint32_t dp[RSA_MAX_LIMBS], dq[RSA_MAX_LIMBS], qinv[RSA_MAX_LIMBS];
};

/* Bytes of the modulus, and so of a signature. */
size_t rsa_bytes(const struct rsa_pub *pub);

/* A public key from big-endian n and e, checked: RSA_MIN_BITS to
 * RSA_MAX_BITS (the error names the limit), n odd, e odd, 3 <= e < n. */
int rsa_pub_set(struct rsa_pub *pub, const uint8_t *n, size_t nlen, const uint8_t *e,
		size_t elen, char *err, size_t errlen);
/* A private key from n, e and d alone, without the CRT values (the form
 * of the CAVP vectors): rsa_private then takes one full-size
 * exponentiation. */
int rsa_key_set(struct rsa_key *key, const uint8_t *n, size_t nlen, const uint8_t *e,
		size_t elen, const uint8_t *d, size_t dlen, char *err, size_t errlen);
/* The private key of a PEM text: PKCS#1 ("RSA PRIVATE KEY") or
 * unencrypted PKCS#8 ("PRIVATE KEY") holding an RSA key, two primes. The
 * key is checked (n = p q, sizes); its public half is key->pub.
 * Variable time: see docs/crypto.md §4. */
int rsa_key_pem(struct rsa_key *key, const char *pem, size_t len, char *err, size_t errlen);
/* The public key of a PEM text: "PUBLIC KEY" (SubjectPublicKeyInfo),
 * "RSA PUBLIC KEY", or the public half of a private key as above. */
int rsa_pub_pem(struct rsa_pub *pub, const char *pem, size_t len, char *err, size_t errlen);
void rsa_key_wipe(struct rsa_key *key);

/* ---- the primitives (RFC 8017 §5) --------------------------------------- */

/* out = in^e mod n (RSAVP1); -1 when in >= n. Limbs: pub->k. */
int rsa_public(const struct rsa_pub *pub, uint32_t *out, const uint32_t *in);
/* out = in^d mod n (RSASP1), by the CRT when the key has it; the result
 * is raised to e again and compared with in before it is returned, and
 * -1 (out zeroed) when they differ or in >= n. */
int rsa_private(const struct rsa_key *key, uint32_t *out, const uint32_t *in);

/* ---- RSASSA-PSS, SHA-256, MGF1-SHA-256 (RFC 8017 §8.1, §9.1) ------------- */

#define RSA_PSS_SALT 32   /* the salt length of Secure Boot V2 */

/* EMSA-PSS-ENCODE of a message's digest into em (emlen bytes for embits
 * bits); -1 when emlen < 32 + slen + 2 ("encoding error"). */
int rsa_pss_encode(uint8_t *em, size_t emlen, int embits, const uint8_t mhash[SHA256_LEN],
		   const uint8_t *salt, size_t slen);
/* EMSA-PSS-VERIFY for a salt of slen bytes: 0 consistent, -1 not. */
int rsa_pss_check(const uint8_t *em, size_t emlen, int embits, const uint8_t mhash[SHA256_LEN],
		  size_t slen);
/* The signature (rsa_bytes(&key->pub) bytes, big-endian) of the message
 * whose SHA-256 is mhash, with the salt given. */
int rsa_pss_sign(const struct rsa_key *key, const uint8_t mhash[SHA256_LEN], const uint8_t *salt,
		 size_t slen, uint8_t *sig, char *err, size_t errlen);
/* 0 when sig is a valid signature of mhash with a salt of slen bytes. */
int rsa_pss_verify(const struct rsa_pub *pub, const uint8_t mhash[SHA256_LEN], size_t slen,
		   const uint8_t *sig, size_t siglen);
/* n bytes of /dev/urandom (a salt); -1 when it cannot be read. */
int rsa_random(uint8_t *buf, size_t n);

/* ---- Secure Boot V2's signature block (docs/crypto.md §7) --------------- */

#define RSA_SB2_BLOCK 1216     /* bytes of a block */
#define RSA_SB2_SECTOR 4096    /* the flash sector the blocks have to themselves */
#define RSA_SB2_BLOCKS 3       /* blocks a sector may hold */
#define RSA_SB2_BITS 3072      /* the key */
#define RSA_SB2_BYTES 384
#define RSA_SB2_MAGIC 0xE7
#define RSA_SB2_VERSION 0x02   /* an RSA block */
enum {
	RSA_SB2_OFF_DIGEST = 4,
	RSA_SB2_OFF_N = 36,
	RSA_SB2_OFF_E = 420,
	RSA_SB2_OFF_RR = 424,
	RSA_SB2_OFF_MPRIME = 808,
	RSA_SB2_OFF_SIG = 812,
	RSA_SB2_OFF_CRC = 1196,
	RSA_SB2_OFF_PAD = 1200,
};

/* A block read back: its fields in the host's order. */
struct rsa_sb2 {
	uint8_t version;
	uint8_t digest[SHA256_LEN];
	struct rsa_pub pub;
	uint8_t rr[RSA_SB2_BYTES];    /* big-endian */
	uint32_t mprime;
	uint8_t sig[RSA_SB2_BYTES];   /* big-endian, as rsa_pss_verify takes it */
	uint32_t crc;
};

/* CRC-32 as zlib computes it (reflected 0x04C11DB7, start and final
 * complement): the block's. */
uint32_t rsa_crc32(const uint8_t *b, size_t n);
/* What the block holds of a key, as it holds it: n and R^2 mod n ("rr",
 * R = 2^3072) little-endian, e, and M' = -n^-1 mod 2^32. -1 unless the
 * key has RSA_SB2_BITS bits and e fits 32 bits. */
int rsa_sb2_values(const struct rsa_pub *pub, uint8_t n[RSA_SB2_BYTES], uint32_t *e,
		   uint8_t rr[RSA_SB2_BYTES], uint32_t *mprime, char *err, size_t errlen);
/* The block for an image whose SHA-256 (over the padded image) is
 * digest, signed by key with this salt. */
int rsa_sb2_block(uint8_t out[RSA_SB2_BLOCK], const struct rsa_key *key,
		  const uint8_t digest[SHA256_LEN], const uint8_t salt[RSA_PSS_SALT], char *err,
		  size_t errlen);
/* The format alone: magic, version, reserved bytes, CRC, padding, a key
 * that can be one. */
int rsa_sb2_parse(const uint8_t block[RSA_SB2_BLOCK], struct rsa_sb2 *b, char *err,
		  size_t errlen);
/* rsa_sb2_parse, then: R and M' are those of n, the digest is the one
 * given (when not NULL), and the signature verifies under the block's
 * key. Whether that key is the device's is the eFuse's business:
 * rsa_sb2_key_digest. */
int rsa_sb2_verify(const uint8_t block[RSA_SB2_BLOCK], const uint8_t *digest, char *err,
		   size_t errlen);
/* SHA-256 of bytes 36..812 of the block (n, e, R, M'): what a KEY block
 * of the eFuse holds. */
void rsa_sb2_key_digest(const uint8_t block[RSA_SB2_BLOCK], uint8_t out[SHA256_LEN]);

#endif
