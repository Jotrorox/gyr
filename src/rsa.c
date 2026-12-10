/* RSA on the host: docs/crypto.md §3-§7 is the spec. In order: the
 * bignum, Montgomery multiplication and the exponentiation; base64, DER
 * and PEM; keys; the two primitives; EMSA-PSS; the signature block of
 * Secure Boot V2.
 *
 * What is constant-time and what is not is §4 of the spec. In short:
 * everything a private exponent, a prime or a CRT value goes through
 * after the key is loaded (bn_*, rsa_private) does work that depends on
 * limb counts alone; loading the key (base64, DER, the checks) and
 * everything on public values is ordinary code. */

#include "rsa.h"

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static int fail(char *err, size_t errlen, const char *fmt, ...)
	__attribute__((format(printf, 3, 4)));

static int fail(char *err, size_t errlen, const char *fmt, ...)
{
	if (err && errlen) {
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(err, errlen, fmt, ap);
		va_end(ap);
	}
	return -1;
}

/* ---- the bignum ------------------------------------------------------------ */

void bn_wipe(void *p, size_t n)
{
	volatile uint8_t *v = p;
	while (n--)
		*v++ = 0;
}

uint32_t bn_add(uint32_t *r, const uint32_t *a, const uint32_t *b, int k)
{
	uint64_t c = 0;
	for (int i = 0; i < k; i++) {
		c += (uint64_t)a[i] + b[i];
		r[i] = (uint32_t)c;
		c >>= 32;
	}
	return (uint32_t)c;
}

uint32_t bn_sub(uint32_t *r, const uint32_t *a, const uint32_t *b, int k)
{
	uint64_t br = 0;
	for (int i = 0; i < k; i++) {
		uint64_t x = (uint64_t)a[i] - b[i] - br;
		r[i] = (uint32_t)x;
		br = x >> 63;
	}
	return (uint32_t)br;
}

void bn_select(uint32_t *r, const uint32_t *a, const uint32_t *b, uint32_t mask, int k)
{
	for (int i = 0; i < k; i++)
		r[i] = (a[i] & mask) | (b[i] & ~mask);
}

uint32_t bn_equal(const uint32_t *a, const uint32_t *b, int k)
{
	uint32_t x = 0;
	for (int i = 0; i < k; i++)
		x |= a[i] ^ b[i];
	/* x == 0: (x | -x) has its top bit clear */
	return 1 ^ ((x | (0u - x)) >> 31);
}

void bn_mul(uint32_t *r, const uint32_t *a, int ka, const uint32_t *b, int kb)
{
	memset(r, 0, (size_t)(ka + kb) * sizeof *r);
	for (int i = 0; i < ka; i++) {
		uint64_t c = 0;
		for (int j = 0; j < kb; j++) {
			c += (uint64_t)a[i] * b[j] + r[i + j];
			r[i + j] = (uint32_t)c;
			c >>= 32;
		}
		r[i + kb] = (uint32_t)c;
	}
}

void bn_mod(uint32_t *r, const uint32_t *a, int ka, const uint32_t *m, int k)
{
	assert(k >= 1 && k <= RSA_MAX_LIMBS && ka >= 0 && ka <= 2 * RSA_MAX_LIMBS + 1);
	/* t < m before each step, so 2 t + 1 < 2 m fits k + 1 limbs. */
	uint32_t t[RSA_MAX_LIMBS + 1], d[RSA_MAX_LIMBS + 1];
	memset(t, 0, sizeof t);
	for (int i = 32 * ka - 1; i >= 0; i--) {
		uint32_t bit = (a[i / 32] >> (i % 32)) & 1;
		for (int j = 0; j <= k; j++) {
			uint32_t top = t[j] >> 31;
			t[j] = t[j] << 1 | bit;
			bit = top;
		}
		uint32_t br = bn_sub(d, t, m, k);
		uint64_t x = (uint64_t)t[k] - br;
		d[k] = (uint32_t)x;
		/* no borrow out of the top limb: t >= m, keep the difference */
		uint32_t mask = (uint32_t)(x >> 63) - 1;
		bn_select(t, d, t, mask, k + 1);
	}
	memcpy(r, t, (size_t)k * sizeof *r);
	bn_wipe(t, sizeof t);
	bn_wipe(d, sizeof d);
}

uint32_t bn_n0inv(uint32_t m0)
{
	/* Newton: x = m0 is m0's inverse mod 8, and each step doubles the
	 * bits that are right: 3, 6, 12, 24, 48. */
	uint32_t x = m0;
	for (int i = 0; i < 4; i++)
		x *= 2 - m0 * x;
	return 0u - x;
}

void bn_mont_rr(uint32_t *rr, const uint32_t *m, int k)
{
	assert(k >= 1 && k <= RSA_MAX_LIMBS);
	uint32_t a[2 * RSA_MAX_LIMBS + 1];
	memset(a, 0, sizeof a);
	a[2 * k] = 1;
	bn_mod(rr, a, 2 * k + 1, m, k);
}

void bn_mont_mul(uint32_t *r, const uint32_t *a, const uint32_t *b, const uint32_t *m,
		 uint32_t n0, int k)
{
	assert(k >= 1 && k <= RSA_MAX_LIMBS);
	/* Coarsely integrated operand scanning (Koç, Acar, Kaliski 1996):
	 * t is k + 2 limbs; each round adds a * b[i], then the multiple of m
	 * that clears the low limb, and drops that limb. */
	uint32_t t[RSA_MAX_LIMBS + 2], d[RSA_MAX_LIMBS];
	memset(t, 0, sizeof t);
	for (int i = 0; i < k; i++) {
		uint64_t c = 0;
		for (int j = 0; j < k; j++) {
			c += (uint64_t)a[j] * b[i] + t[j];
			t[j] = (uint32_t)c;
			c >>= 32;
		}
		c += t[k];
		t[k] = (uint32_t)c;
		t[k + 1] = (uint32_t)(c >> 32);
		uint32_t q = t[0] * n0;
		c = ((uint64_t)q * m[0] + t[0]) >> 32;
		for (int j = 1; j < k; j++) {
			c += (uint64_t)q * m[j] + t[j];
			t[j - 1] = (uint32_t)c;
			c >>= 32;
		}
		c += t[k];
		t[k - 1] = (uint32_t)c;
		t[k] = t[k + 1] + (uint32_t)(c >> 32);
	}
	/* t < 2 m: one subtraction, taken when t >= m. */
	uint32_t br = bn_sub(d, t, m, k);
	uint32_t mask = 0u - (t[k] | (1 ^ br));
	bn_select(r, d, t, mask, k);
	bn_wipe(t, sizeof t);
	bn_wipe(d, sizeof d);
}

void bn_modexp(uint32_t *r, const uint32_t *base, const uint32_t *e, int ke, const uint32_t *m,
	       int k)
{
	assert(k >= 1 && k <= RSA_MAX_LIMBS && (m[0] & 1));
	uint32_t tab[16][RSA_MAX_LIMBS];   /* base^i, in Montgomery form */
	uint32_t acc[RSA_MAX_LIMBS], sel[RSA_MAX_LIMBS], one[RSA_MAX_LIMBS];
	uint32_t n0 = bn_n0inv(m[0]);

	memset(one, 0, sizeof one);
	one[0] = 1;
	bn_mont_rr(sel, m, k);
	bn_mont_mul(tab[0], sel, one, m, n0, k);    /* R mod m: one */
	bn_mont_mul(tab[1], sel, base, m, n0, k);
	for (int i = 2; i < 16; i++)
		bn_mont_mul(tab[i], tab[i - 1], tab[1], m, n0, k);

	memcpy(acc, tab[0], sizeof acc);
	for (int i = 8 * ke - 1; i >= 0; i--) {
		uint32_t w = (e[i / 8] >> (4 * (i % 8))) & 15;
		for (int s = 0; s < 4; s++)
			bn_mont_mul(acc, acc, acc, m, n0, k);
		/* every entry is read; the one wanted is kept by its mask */
		memset(sel, 0, sizeof sel);
		for (uint32_t j = 0; j < 16; j++) {
			uint32_t x = j ^ w;
			uint32_t mask = ((x | (0u - x)) >> 31) - 1;
			for (int l = 0; l < k; l++)
				sel[l] |= tab[j][l] & mask;
		}
		bn_mont_mul(acc, acc, sel, m, n0, k);
	}
	bn_mont_mul(r, acc, one, m, n0, k);
	bn_wipe(tab, sizeof tab);
	bn_wipe(acc, sizeof acc);
	bn_wipe(sel, sizeof sel);
}

int bn_from_be(uint32_t *r, int k, const uint8_t *b, size_t n)
{
	while (n && b[0] == 0) {
		b++;
		n--;
	}
	if (n > (size_t)k * 4)
		return -1;
	memset(r, 0, (size_t)k * sizeof *r);
	for (size_t i = 0; i < n; i++)
		r[i / 4] |= (uint32_t)b[n - 1 - i] << (8 * (i % 4));
	return 0;
}

void bn_to_le(uint8_t *b, size_t n, const uint32_t *a, int k)
{
	for (size_t i = 0; i < n; i++)
		b[i] = i / 4 < (size_t)k ? (uint8_t)(a[i / 4] >> (8 * (i % 4))) : 0;
}

void bn_to_be(uint8_t *b, size_t n, const uint32_t *a, int k)
{
	for (size_t i = 0; i < n; i++)
		b[n - 1 - i] = i / 4 < (size_t)k ? (uint8_t)(a[i / 4] >> (8 * (i % 4))) : 0;
}

int bn_bits(const uint32_t *a, int k)
{
	for (int i = k - 1; i >= 0; i--) {
		if (a[i]) {
			int n = 32;
			while (!(a[i] >> (n - 1)))
				n--;
			return 32 * i + n;
		}
	}
	return 0;
}

/* a < b over k limbs. */
static int bn_less(const uint32_t *a, const uint32_t *b, int k)
{
	uint32_t d[RSA_MAX_LIMBS];
	uint32_t br = bn_sub(d, a, b, k);
	bn_wipe(d, sizeof d);
	return (int)br;
}

/* ---- base64, DER, PEM ------------------------------------------------------- */

static int b64_value(int c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	return c == '+' ? 62 : c == '/' ? 63 : -1;
}

/* The bytes of base64 text (RFC 4648 §4; white space anywhere, padding
 * at the end only) into out; their number, or -1 with err. */
static int b64_decode(const char *s, size_t n, uint8_t *out, size_t max, char *err,
		      size_t errlen)
{
	uint32_t acc = 0;
	int have = 0, pad = 0;
	size_t len = 0;

	for (size_t i = 0; i < n; i++) {
		int c = (unsigned char)s[i];
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
			continue;
		if (c == '=') {
			pad++;
			continue;
		}
		int v = b64_value(c);
		if (v < 0 || pad)
			return fail(err, errlen, "the key's base64 text has a character it "
				    "cannot have (0x%02x)", (unsigned)c);
		acc = acc << 6 | (uint32_t)v;
		if (++have == 4) {
			if (len + 3 > max)
				goto too_long;
			out[len++] = (uint8_t)(acc >> 16);
			out[len++] = (uint8_t)(acc >> 8);
			out[len++] = (uint8_t)acc;
			have = 0;
			acc = 0;
		}
	}
	if (have == 1 || (have + pad) % 4 != 0 || pad > 2)
		return fail(err, errlen, "the key's base64 text ends in the middle of a group");
	if (have) {
		if (len + (size_t)have - 1 > max)
			goto too_long;
		acc <<= 6 * (4 - have);
		out[len++] = (uint8_t)(acc >> 16);
		if (have == 3)
			out[len++] = (uint8_t)(acc >> 8);
	}
	return (int)len;
too_long:
	return fail(err, errlen, "the key is longer than RSA_DER_MAX (%d bytes of DER)",
		    RSA_DER_MAX);
}

/* The first occurrence of the string lit in s[0..n), or NULL. */
static const char *find(const char *s, size_t n, const char *lit)
{
	size_t l = strlen(lit);
	for (size_t i = 0; i + l <= n; i++)
		if (memcmp(s + i, lit, l) == 0)
			return s + i;
	return NULL;
}

/* The first PEM block of the text (RFC 7468): its label, its bytes. */
static int pem_decode(const char *pem, size_t len, char *label, size_t labelmax, uint8_t *der,
		      size_t *derlen, char *err, size_t errlen)
{
	const char *end = pem + len;
	const char *b = find(pem, len, "-----BEGIN ");
	if (!b)
		return fail(err, errlen, "no PEM block (-----BEGIN ...-----) in the key file");
	b += 11;
	const char *e = find(b, (size_t)(end - b), "-----");
	if (!e || (size_t)(e - b) >= labelmax || memchr(b, '\n', (size_t)(e - b)))
		return fail(err, errlen, "the PEM block's first line is not -----BEGIN LABEL-----");
	memcpy(label, b, (size_t)(e - b));
	label[e - b] = '\0';
	const char *body = e + 5;
	const char *stop = find(body, (size_t)(end - body), "-----END ");
	if (!stop)
		return fail(err, errlen, "the PEM block has no -----END %s----- line", label);
	/* RFC 1421 headers (Proc-Type: 4,ENCRYPTED) or PKCS#8's encrypted form */
	if (find(body, (size_t)(stop - body), "Proc-Type:") || strstr(label, "ENCRYPTED"))
		return fail(err, errlen, "the key is encrypted: decrypt it first (gyr reads "
			    "RSA PRIVATE KEY and PRIVATE KEY blocks without a passphrase)");
	int n = b64_decode(body, (size_t)(stop - body), der, RSA_DER_MAX, err, errlen);
	if (n < 0)
		return -1;
	*derlen = (size_t)n;
	return 0;
}

/* A stretch of DER (ITU-T X.690): definite lengths only, as DER has. */
struct der {
	const uint8_t *p, *end;
};

/* The next element, which must have this tag: its contents in body. */
static int der_next(struct der *d, int tag, struct der *body)
{
	const uint8_t *p = d->p;
	if (d->end - p < 2 || p[0] != tag)
		return -1;
	size_t len = p[1];
	p += 2;
	if (len & 0x80) {
		int nb = (int)(len & 0x7f);
		if (nb == 0 || nb > 3 || d->end - p < nb)
			return -1;
		len = 0;
		while (nb--)
			len = len << 8 | *p++;
	}
	if ((size_t)(d->end - p) < len)
		return -1;
	body->p = p;
	body->end = p + len;
	d->p = p + len;
	return 0;
}

enum { DER_INT = 0x02, DER_BITS = 0x03, DER_OCTETS = 0x04, DER_NULL = 0x05, DER_OID = 0x06,
       DER_SEQ = 0x30 };

/* The next element as a non-negative INTEGER of at most RSA_MAX_BITS. */
static int der_int(struct der *d, uint32_t *out, const char *what, char *err, size_t errlen)
{
	struct der v;
	if (der_next(d, DER_INT, &v) < 0 || v.p == v.end)
		return fail(err, errlen, "the key is not the DER of an RSA key: no INTEGER "
			    "where %s should be", what);
	if (v.p[0] & 0x80)
		return fail(err, errlen, "the key's %s is negative", what);
	if (bn_from_be(out, RSA_MAX_LIMBS, v.p, (size_t)(v.end - v.p)) < 0) {
		int bits = 0;
		while (v.p < v.end && v.p[0] == 0)
			v.p++;
		for (uint8_t top = v.p[0]; top; top >>= 1)
			bits++;
		return fail(err, errlen, "the key's %s has %d bits: more than RSA_MAX_BITS (%d)",
			    what, (int)(v.end - v.p - 1) * 8 + bits, RSA_MAX_BITS);
	}
	return 0;
}

static int pub_finish(struct rsa_pub *pub, char *err, size_t errlen);
static int key_finish(struct rsa_key *key, char *err, size_t errlen);

/* RSAPrivateKey (RFC 8017 A.1.2). */
static int parse_pkcs1(struct rsa_key *key, struct der d, char *err, size_t errlen)
{
	struct der seq;
	uint32_t ver[RSA_MAX_LIMBS];
	memset(key, 0, sizeof *key);
	if (der_next(&d, DER_SEQ, &seq) < 0)
		return fail(err, errlen, "the key is not the DER of an RSA key: no SEQUENCE");
	if (der_int(&seq, ver, "version", err, errlen) < 0)
		return -1;
	if (bn_bits(ver, RSA_MAX_LIMBS) != 0)
		return fail(err, errlen, "the key has more than two primes (version %u): "
			    "not supported", (unsigned)ver[0]);
	if (der_int(&seq, key->pub.n, "modulus", err, errlen) < 0 ||
	    der_int(&seq, key->pub.e, "public exponent", err, errlen) < 0 ||
	    der_int(&seq, key->d, "private exponent", err, errlen) < 0 ||
	    der_int(&seq, key->p, "prime p", err, errlen) < 0 ||
	    der_int(&seq, key->q, "prime q", err, errlen) < 0 ||
	    der_int(&seq, key->dp, "exponent dP", err, errlen) < 0 ||
	    der_int(&seq, key->dq, "exponent dQ", err, errlen) < 0 ||
	    der_int(&seq, key->qinv, "coefficient qInv", err, errlen) < 0)
		return -1;
	key->crt = 1;
	return key_finish(key, err, errlen);
}

/* rsaEncryption, 1.2.840.113549.1.1.1 (RFC 8017 A.1). */
static const uint8_t oid_rsa[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01};

/* AlgorithmIdentifier: rsaEncryption with NULL (or no) parameters. */
static int der_alg_rsa(struct der *d, char *err, size_t errlen)
{
	struct der alg, oid, null;
	if (der_next(d, DER_SEQ, &alg) < 0 || der_next(&alg, DER_OID, &oid) < 0)
		return fail(err, errlen, "the key is not valid DER: no AlgorithmIdentifier");
	if ((size_t)(oid.end - oid.p) != sizeof oid_rsa || memcmp(oid.p, oid_rsa, sizeof oid_rsa))
		return fail(err, errlen, "not an RSA key (its algorithm is not rsaEncryption, "
			    "1.2.840.113549.1.1.1)");
	if (alg.p != alg.end && (der_next(&alg, DER_NULL, &null) < 0 || alg.p != alg.end))
		return fail(err, errlen, "the key is not valid DER: rsaEncryption with parameters");
	return 0;
}

/* PrivateKeyInfo (RFC 5208 §5). */
static int parse_pkcs8(struct rsa_key *key, struct der d, char *err, size_t errlen)
{
	struct der seq, inner;
	uint32_t ver[RSA_MAX_LIMBS];
	if (der_next(&d, DER_SEQ, &seq) < 0)
		return fail(err, errlen, "the key is not valid DER: no SEQUENCE");
	if (der_int(&seq, ver, "version", err, errlen) < 0 || der_alg_rsa(&seq, err, errlen) < 0)
		return -1;
	if (der_next(&seq, DER_OCTETS, &inner) < 0)
		return fail(err, errlen, "the key is not valid DER: no OCTET STRING with the "
			    "private key");
	return parse_pkcs1(key, inner, err, errlen);
}

/* RSAPublicKey (RFC 8017 A.1.1). */
static int parse_pub1(struct rsa_pub *pub, struct der d, char *err, size_t errlen)
{
	struct der seq;
	memset(pub, 0, sizeof *pub);
	if (der_next(&d, DER_SEQ, &seq) < 0)
		return fail(err, errlen, "the key is not the DER of an RSA key: no SEQUENCE");
	if (der_int(&seq, pub->n, "modulus", err, errlen) < 0 ||
	    der_int(&seq, pub->e, "public exponent", err, errlen) < 0)
		return -1;
	return pub_finish(pub, err, errlen);
}

/* SubjectPublicKeyInfo (RFC 5280 §4.1.2.7). */
static int parse_spki(struct rsa_pub *pub, struct der d, char *err, size_t errlen)
{
	struct der seq, bits;
	if (der_next(&d, DER_SEQ, &seq) < 0)
		return fail(err, errlen, "the key is not valid DER: no SEQUENCE");
	if (der_alg_rsa(&seq, err, errlen) < 0)
		return -1;
	if (der_next(&seq, DER_BITS, &bits) < 0 || bits.p == bits.end || bits.p[0] != 0)
		return fail(err, errlen, "the key is not valid DER: no BIT STRING with the "
			    "public key");
	bits.p++;
	return parse_pub1(pub, bits, err, errlen);
}

/* ---- keys -------------------------------------------------------------------- */

size_t rsa_bytes(const struct rsa_pub *pub)
{
	return (size_t)(pub->bits + 7) / 8;
}

static int pub_finish(struct rsa_pub *pub, char *err, size_t errlen)
{
	pub->bits = bn_bits(pub->n, RSA_MAX_LIMBS);
	pub->k = (pub->bits + 31) / 32;
	if (pub->bits < RSA_MIN_BITS)
		return fail(err, errlen, "the key's modulus has %d bits: fewer than "
			    "RSA_MIN_BITS (%d)", pub->bits, RSA_MIN_BITS);
	if (!(pub->n[0] & 1))
		return fail(err, errlen, "the key's modulus is even");
	if (!(pub->e[0] & 1) || bn_bits(pub->e, RSA_MAX_LIMBS) < 2 ||
	    !bn_less(pub->e, pub->n, RSA_MAX_LIMBS))
		return fail(err, errlen, "the key's public exponent is not an odd number "
			    "from 3 to n - 1");
	return 0;
}

static int key_finish(struct rsa_key *key, char *err, size_t errlen)
{
	if (pub_finish(&key->pub, err, errlen) < 0)
		return -1;
	int k = key->pub.k;
	if (bn_bits(key->d, RSA_MAX_LIMBS) == 0 || !bn_less(key->d, key->pub.n, RSA_MAX_LIMBS))
		return fail(err, errlen, "the key's private exponent is not from 1 to n - 1");
	if (!key->crt)
		return 0;
	int pb = bn_bits(key->p, RSA_MAX_LIMBS), qb = bn_bits(key->q, RSA_MAX_LIMBS);
	int h = ((pb > qb ? pb : qb) + 31) / 32;
	uint32_t prod[2 * RSA_MAX_LIMBS], nn[2 * RSA_MAX_LIMBS];
	if (pb < 2 || qb < 2 || !(key->p[0] & 1) || !(key->q[0] & 1) || 2 * h > RSA_MAX_LIMBS)
		return fail(err, errlen, "the key's primes are not two odd numbers of half "
			    "the modulus's size");
	bn_mul(prod, key->p, h, key->q, h);
	memset(nn, 0, sizeof nn);
	memcpy(nn, key->pub.n, (size_t)k * sizeof *nn);
	int same = (int)bn_equal(prod, nn, 2 * h);
	bn_wipe(prod, sizeof prod);
	if (2 * h < k || !same)
		return fail(err, errlen, "the key is inconsistent: its modulus is not p * q");
	if (bn_bits(key->dp, RSA_MAX_LIMBS) == 0 || bn_bits(key->dq, RSA_MAX_LIMBS) == 0 ||
	    !bn_less(key->dp, key->p, RSA_MAX_LIMBS) || !bn_less(key->dq, key->q, RSA_MAX_LIMBS) ||
	    !bn_less(key->qinv, key->p, RSA_MAX_LIMBS))
		return fail(err, errlen, "the key is inconsistent: dP, dQ or qInv is out of range");
	key->h = h;
	return 0;
}

int rsa_pub_set(struct rsa_pub *pub, const uint8_t *n, size_t nlen, const uint8_t *e,
		size_t elen, char *err, size_t errlen)
{
	memset(pub, 0, sizeof *pub);
	if (bn_from_be(pub->n, RSA_MAX_LIMBS, n, nlen) < 0 ||
	    bn_from_be(pub->e, RSA_MAX_LIMBS, e, elen) < 0)
		return fail(err, errlen, "the key's modulus or exponent has more than "
			    "RSA_MAX_BITS (%d) bits", RSA_MAX_BITS);
	return pub_finish(pub, err, errlen);
}

int rsa_key_set(struct rsa_key *key, const uint8_t *n, size_t nlen, const uint8_t *e,
		size_t elen, const uint8_t *d, size_t dlen, char *err, size_t errlen)
{
	memset(key, 0, sizeof *key);
	if (bn_from_be(key->pub.n, RSA_MAX_LIMBS, n, nlen) < 0 ||
	    bn_from_be(key->pub.e, RSA_MAX_LIMBS, e, elen) < 0 ||
	    bn_from_be(key->d, RSA_MAX_LIMBS, d, dlen) < 0)
		return fail(err, errlen, "the key's modulus or an exponent has more than "
			    "RSA_MAX_BITS (%d) bits", RSA_MAX_BITS);
	return key_finish(key, err, errlen);
}

void rsa_key_wipe(struct rsa_key *key)
{
	bn_wipe(key, sizeof *key);
}

int rsa_key_pem(struct rsa_key *key, const char *pem, size_t len, char *err, size_t errlen)
{
	uint8_t der[RSA_DER_MAX];
	size_t n = 0;
	char label[40];
	int rc;

	memset(key, 0, sizeof *key);
	if (pem_decode(pem, len, label, sizeof label, der, &n, err, errlen) < 0) {
		bn_wipe(der, sizeof der);
		return -1;
	}
	struct der d = {der, der + n};
	if (strcmp(label, "RSA PRIVATE KEY") == 0)
		rc = parse_pkcs1(key, d, err, errlen);
	else if (strcmp(label, "PRIVATE KEY") == 0)
		rc = parse_pkcs8(key, d, err, errlen);
	else
		rc = fail(err, errlen, "a %s block is not a private RSA key (RSA PRIVATE KEY "
			  "or PRIVATE KEY)", label);
	bn_wipe(der, sizeof der);
	if (rc < 0)
		rsa_key_wipe(key);
	return rc;
}

int rsa_pub_pem(struct rsa_pub *pub, const char *pem, size_t len, char *err, size_t errlen)
{
	uint8_t der[RSA_DER_MAX];
	size_t n = 0;
	char label[40];
	int rc;

	memset(pub, 0, sizeof *pub);
	if (pem_decode(pem, len, label, sizeof label, der, &n, err, errlen) < 0) {
		bn_wipe(der, sizeof der);
		return -1;
	}
	struct der d = {der, der + n};
	if (strcmp(label, "PUBLIC KEY") == 0) {
		rc = parse_spki(pub, d, err, errlen);
	} else if (strcmp(label, "RSA PUBLIC KEY") == 0) {
		rc = parse_pub1(pub, d, err, errlen);
	} else if (strcmp(label, "RSA PRIVATE KEY") == 0 || strcmp(label, "PRIVATE KEY") == 0) {
		struct rsa_key key;
		rc = label[0] == 'R' ? parse_pkcs1(&key, d, err, errlen)
				     : parse_pkcs8(&key, d, err, errlen);
		if (rc == 0)
			*pub = key.pub;
		rsa_key_wipe(&key);
	} else {
		rc = fail(err, errlen, "a %s block is not an RSA key (PUBLIC KEY, RSA PUBLIC "
			  "KEY, RSA PRIVATE KEY or PRIVATE KEY)", label);
	}
	bn_wipe(der, sizeof der);
	return rc;
}

/* ---- the primitives ------------------------------------------------------------ */

int rsa_public(const struct rsa_pub *pub, uint32_t *out, const uint32_t *in)
{
	int k = pub->k;
	if (!bn_less(in, pub->n, k))
		return -1;
	/* e is public: only its significant limbs are walked */
	int ke = (bn_bits(pub->e, RSA_MAX_LIMBS) + 31) / 32;
	bn_modexp(out, in, pub->e, ke, pub->n, k);
	return 0;
}

int rsa_private(const struct rsa_key *key, uint32_t *out, const uint32_t *in)
{
	int k = key->pub.k, h = key->h;
	uint32_t res[RSA_MAX_LIMBS], chk[RSA_MAX_LIMBS];

	memset(out, 0, (size_t)k * sizeof *out);
	if (!bn_less(in, key->pub.n, k))
		return -1;
	if (!key->crt) {
		bn_modexp(res, in, key->d, k, key->pub.n, k);
	} else {
		/* RFC 8017 §5.1.2, step 2.b: m1 = c^dP mod p, m2 = c^dQ mod q,
		 * h = qInv (m1 - m2) mod p, m = m2 + q h. */
		uint32_t c[RSA_MAX_LIMBS], m1[RSA_MAX_LIMBS], m2[RSA_MAX_LIMBS];
		uint32_t t[RSA_MAX_LIMBS], u[RSA_MAX_LIMBS], prod[2 * RSA_MAX_LIMBS];
		bn_mod(c, in, k, key->p, h);
		bn_modexp(m1, c, key->dp, h, key->p, h);
		bn_mod(c, in, k, key->q, h);
		bn_modexp(m2, c, key->dq, h, key->q, h);
		bn_mod(t, m2, h, key->p, h);
		uint32_t br = bn_sub(t, m1, t, h);
		bn_add(u, t, key->p, h);
		bn_select(t, u, t, 0u - br, h);
		uint32_t n0 = bn_n0inv(key->p[0]);
		bn_mont_rr(u, key->p, h);
		bn_mont_mul(u, key->qinv, u, key->p, n0, h);   /* qInv R */
		bn_mont_mul(t, u, t, key->p, n0, h);           /* qInv (m1 - m2) */
		bn_mul(prod, key->q, h, t, h);
		memset(u, 0, sizeof u);
		memcpy(u, m2, (size_t)h * sizeof *u);
		memset(prod + 2 * h, 0, (size_t)(2 * RSA_MAX_LIMBS - 2 * h) * sizeof *prod);
		bn_add(prod, prod, u, k);                      /* < n: no carry */
		memcpy(res, prod, (size_t)k * sizeof *res);
		bn_wipe(c, sizeof c);
		bn_wipe(m1, sizeof m1);
		bn_wipe(m2, sizeof m2);
		bn_wipe(t, sizeof t);
		bn_wipe(u, sizeof u);
		bn_wipe(prod, sizeof prod);
	}
	/* A fault in one half of the CRT, or a key whose CRT values are
	 * wrong, would give a signature that reveals a prime (Boneh, DeMillo,
	 * Lipton 1997): nothing leaves that does not verify. */
	int ok = bn_less(res, key->pub.n, k) && rsa_public(&key->pub, chk, res) == 0 &&
		 bn_equal(chk, in, k);
	if (ok)
		memcpy(out, res, (size_t)k * sizeof *out);
	bn_wipe(res, sizeof res);
	bn_wipe(chk, sizeof chk);
	return ok ? 0 : -1;
}

/* ---- EMSA-PSS (RFC 8017 §9.1) --------------------------------------------------- */

/* out ^= MGF1(seed, n) with SHA-256 (RFC 8017 B.2.1). */
static void mgf1_xor(uint8_t *out, size_t n, const uint8_t seed[SHA256_LEN])
{
	uint8_t block[SHA256_LEN], ctr[4];
	for (uint32_t c = 0; n; c++) {
		struct sha256 s;
		ctr[0] = (uint8_t)(c >> 24);
		ctr[1] = (uint8_t)(c >> 16);
		ctr[2] = (uint8_t)(c >> 8);
		ctr[3] = (uint8_t)c;
		sha256_init(&s);
		sha256_update(&s, seed, SHA256_LEN);
		sha256_update(&s, ctr, 4);
		sha256_final(&s, block);
		size_t take = n < SHA256_LEN ? n : SHA256_LEN;
		for (size_t i = 0; i < take; i++)
			out[i] ^= block[i];
		out += take;
		n -= take;
	}
}

/* H = Hash(eight zero bytes || mHash || salt). */
static void pss_hash(uint8_t h[SHA256_LEN], const uint8_t mhash[SHA256_LEN], const uint8_t *salt,
		     size_t slen)
{
	static const uint8_t zeros[8];
	struct sha256 s;
	sha256_init(&s);
	sha256_update(&s, zeros, 8);
	sha256_update(&s, mhash, SHA256_LEN);
	if (slen)
		sha256_update(&s, salt, slen);
	sha256_final(&s, h);
}

int rsa_pss_encode(uint8_t *em, size_t emlen, int embits, const uint8_t mhash[SHA256_LEN],
		   const uint8_t *salt, size_t slen)
{
	if (emlen < SHA256_LEN + slen + 2)
		return -1;
	size_t dblen = emlen - SHA256_LEN - 1;
	uint8_t *h = em + dblen;
	pss_hash(h, mhash, salt, slen);
	memset(em, 0, dblen - slen - 1);            /* PS */
	em[dblen - slen - 1] = 0x01;
	if (slen)
		memcpy(em + dblen - slen, salt, slen);
	mgf1_xor(em, dblen, h);
	em[0] &= (uint8_t)(0xff >> (8 * emlen - (size_t)embits));
	em[emlen - 1] = 0xbc;
	return 0;
}

int rsa_pss_check(const uint8_t *em, size_t emlen, int embits, const uint8_t mhash[SHA256_LEN],
		  size_t slen)
{
	uint8_t db[RSA_MAX_BYTES], h[SHA256_LEN];
	if (emlen > RSA_MAX_BYTES || emlen < SHA256_LEN + slen + 2)
		return -1;
	if (em[emlen - 1] != 0xbc)
		return -1;
	size_t dblen = emlen - SHA256_LEN - 1;
	uint8_t top = (uint8_t)(0xff >> (8 * emlen - (size_t)embits));
	if (em[0] & ~top)
		return -1;
	memcpy(db, em, dblen);
	mgf1_xor(db, dblen, em + dblen);
	db[0] &= top;
	for (size_t i = 0; i < dblen - slen - 1; i++)
		if (db[i])
			return -1;
	if (db[dblen - slen - 1] != 0x01)
		return -1;
	pss_hash(h, mhash, db + dblen - slen, slen);
	return memcmp(h, em + dblen, SHA256_LEN) ? -1 : 0;
}

int rsa_pss_sign(const struct rsa_key *key, const uint8_t mhash[SHA256_LEN], const uint8_t *salt,
		 size_t slen, uint8_t *sig, char *err, size_t errlen)
{
	uint8_t em[RSA_MAX_BYTES];
	uint32_t m[RSA_MAX_LIMBS], s[RSA_MAX_LIMBS];
	size_t kb = rsa_bytes(&key->pub);
	int embits = key->pub.bits - 1;
	size_t emlen = (size_t)(embits + 7) / 8;
	int rc = 0;

	memset(em, 0, sizeof em);
	if (rsa_pss_encode(em + (kb - emlen), emlen, embits, mhash, salt, slen) < 0)
		return fail(err, errlen, "encoding error: a %d-bit key has no room for a "
			    "SHA-256 digest and a salt of %zu bytes", key->pub.bits, slen);
	bn_from_be(m, key->pub.k, em, kb);
	if (rsa_private(key, s, m) < 0) {
		memset(sig, 0, kb);
		rc = fail(err, errlen, "the signature made does not verify under the key's "
			  "public half: nothing is returned (an inconsistent key, or a fault)");
	} else {
		bn_to_be(sig, kb, s, key->pub.k);
	}
	bn_wipe(em, sizeof em);
	bn_wipe(m, sizeof m);
	bn_wipe(s, sizeof s);
	return rc;
}

int rsa_pss_verify(const struct rsa_pub *pub, const uint8_t mhash[SHA256_LEN], size_t slen,
		   const uint8_t *sig, size_t siglen)
{
	uint8_t em[RSA_MAX_BYTES];
	uint32_t m[RSA_MAX_LIMBS], s[RSA_MAX_LIMBS];
	size_t kb = rsa_bytes(pub);
	int embits = pub->bits - 1;
	size_t emlen = (size_t)(embits + 7) / 8;

	/* RFC 8017 §8.1.2: a signature is exactly k bytes, and below n */
	if (siglen != kb)
		return -1;
	memset(s, 0, sizeof s);
	for (size_t i = 0; i < kb; i++)
		s[i / 4] |= (uint32_t)sig[kb - 1 - i] << (8 * (i % 4));
	if (rsa_public(pub, m, s) < 0)
		return -1;
	bn_to_be(em, kb, m, pub->k);
	/* emLen is k - 1 when the modulus has 8 j + 1 bits: m must fit it */
	if (emlen < kb && em[0] != 0)
		return -1;
	return rsa_pss_check(em + (kb - emlen), emlen, embits, mhash, slen);
}

int rsa_random(uint8_t *buf, size_t n)
{
#ifdef _MSC_VER
	/* rand_s: the system's RtlGenRandom (src/win32/msvc.h asks for it) */
	for (size_t i = 0; i < n; i += 4) {
		unsigned int r;
		if (rand_s(&r) != 0)
			return -1;
		for (size_t k = 0; k < 4 && i + k < n; k++)
			buf[i + k] = (uint8_t)(r >> (8 * k));
	}
	return 0;
#endif
	FILE *f = fopen("/dev/urandom", "rb");
	if (!f)
		return -1;
	size_t got = fread(buf, 1, n, f);
	fclose(f);
	return got == n ? 0 : -1;
}

/* ---- Secure Boot V2's signature block -------------------------------------------- */

uint32_t rsa_crc32(const uint8_t *b, size_t n)
{
	uint32_t c = 0xFFFFFFFFu;
	for (size_t i = 0; i < n; i++) {
		c ^= b[i];
		for (int j = 0; j < 8; j++)
			c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
	}
	return ~c;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int rsa_sb2_values(const struct rsa_pub *pub, uint8_t n[RSA_SB2_BYTES], uint32_t *e,
		   uint8_t rr[RSA_SB2_BYTES], uint32_t *mprime, char *err, size_t errlen)
{
	uint32_t r[RSA_MAX_LIMBS];
	if (pub->bits != RSA_SB2_BITS)
		return fail(err, errlen, "Secure Boot V2 takes an RSA key of %d bits; this one "
			    "has %d", RSA_SB2_BITS, pub->bits);
	if (bn_bits(pub->e, RSA_MAX_LIMBS) > 32)
		return fail(err, errlen, "Secure Boot V2's block has 32 bits for the public "
			    "exponent; this key's has %d", bn_bits(pub->e, RSA_MAX_LIMBS));
	/* 3072 bits are 96 whole limbs, so Montgomery's R of this file,
	 * 2^(32 k), is the format's 2^3072. */
	bn_mont_rr(r, pub->n, pub->k);
	bn_to_le(n, RSA_SB2_BYTES, pub->n, pub->k);
	bn_to_le(rr, RSA_SB2_BYTES, r, pub->k);
	*e = pub->e[0];
	*mprime = bn_n0inv(pub->n[0]);
	return 0;
}

int rsa_sb2_block(uint8_t out[RSA_SB2_BLOCK], const struct rsa_key *key,
		  const uint8_t digest[SHA256_LEN], const uint8_t salt[RSA_PSS_SALT], char *err,
		  size_t errlen)
{
	uint8_t sig[RSA_SB2_BYTES];
	uint32_t e, mprime;

	memset(out, 0, RSA_SB2_BLOCK);
	if (rsa_sb2_values(&key->pub, out + RSA_SB2_OFF_N, &e, out + RSA_SB2_OFF_RR, &mprime, err,
			   errlen) < 0 ||
	    rsa_pss_sign(key, digest, salt, RSA_PSS_SALT, sig, err, errlen) < 0) {
		memset(out, 0, RSA_SB2_BLOCK);
		return -1;
	}
	out[0] = RSA_SB2_MAGIC;
	out[1] = RSA_SB2_VERSION;
	memcpy(out + RSA_SB2_OFF_DIGEST, digest, SHA256_LEN);
	put32(out + RSA_SB2_OFF_E, e);
	put32(out + RSA_SB2_OFF_MPRIME, mprime);
	for (int i = 0; i < RSA_SB2_BYTES; i++)
		out[RSA_SB2_OFF_SIG + i] = sig[RSA_SB2_BYTES - 1 - i];
	put32(out + RSA_SB2_OFF_CRC, rsa_crc32(out, RSA_SB2_OFF_CRC));
	return 0;
}

int rsa_sb2_parse(const uint8_t block[RSA_SB2_BLOCK], struct rsa_sb2 *b, char *err,
		  size_t errlen)
{
	uint8_t n[RSA_SB2_BYTES], e[4];

	memset(b, 0, sizeof *b);
	if (block[0] != RSA_SB2_MAGIC)
		return fail(err, errlen, "not a signature block: its first byte is 0x%02X, "
			    "not 0x%02X", block[0], RSA_SB2_MAGIC);
	uint32_t crc = rsa_crc32(block, RSA_SB2_OFF_CRC);
	b->crc = get32(block + RSA_SB2_OFF_CRC);
	if (b->crc != crc)
		return fail(err, errlen, "the signature block's CRC32 is 0x%08X; its first "
			    "%d bytes give 0x%08X", (unsigned)b->crc, RSA_SB2_OFF_CRC,
			    (unsigned)crc);
	b->version = block[1];
	if (b->version != RSA_SB2_VERSION)
		return fail(err, errlen, "the signature block's version is 0x%02X: not an RSA "
			    "block (0x%02X)", b->version, RSA_SB2_VERSION);
	if (block[2] || block[3])
		return fail(err, errlen, "the signature block's reserved bytes 2 and 3 are "
			    "not zero");
	for (int i = RSA_SB2_OFF_PAD; i < RSA_SB2_BLOCK; i++)
		if (block[i])
			return fail(err, errlen, "the signature block's padding (bytes %d to "
				    "%d) is not zero", RSA_SB2_OFF_PAD, RSA_SB2_BLOCK - 1);
	memcpy(b->digest, block + RSA_SB2_OFF_DIGEST, SHA256_LEN);
	for (int i = 0; i < RSA_SB2_BYTES; i++) {
		n[i] = block[RSA_SB2_OFF_N + RSA_SB2_BYTES - 1 - i];
		b->rr[i] = block[RSA_SB2_OFF_RR + RSA_SB2_BYTES - 1 - i];
		b->sig[i] = block[RSA_SB2_OFF_SIG + RSA_SB2_BYTES - 1 - i];
	}
	for (int i = 0; i < 4; i++)
		e[i] = block[RSA_SB2_OFF_E + 3 - i];
	b->mprime = get32(block + RSA_SB2_OFF_MPRIME);
	if (rsa_pub_set(&b->pub, n, sizeof n, e, sizeof e, err, errlen) < 0)
		return -1;
	if (b->pub.bits != RSA_SB2_BITS)
		return fail(err, errlen, "the signature block's modulus has %d bits, not %d",
			    b->pub.bits, RSA_SB2_BITS);
	return 0;
}

int rsa_sb2_verify(const uint8_t block[RSA_SB2_BLOCK], const uint8_t *digest, char *err,
		   size_t errlen)
{
	struct rsa_sb2 b;
	uint8_t n[RSA_SB2_BYTES], rr[RSA_SB2_BYTES];
	uint32_t e, mprime;

	if (rsa_sb2_parse(block, &b, err, errlen) < 0 ||
	    rsa_sb2_values(&b.pub, n, &e, rr, &mprime, err, errlen) < 0)
		return -1;
	if (memcmp(rr, block + RSA_SB2_OFF_RR, RSA_SB2_BYTES))
		return fail(err, errlen, "the signature block's precomputed R is not "
			    "2^6144 mod n");
	if (mprime != b.mprime)
		return fail(err, errlen, "the signature block's precomputed M' is 0x%08X; "
			    "-1/n mod 2^32 is 0x%08X", (unsigned)b.mprime, (unsigned)mprime);
	if (digest && memcmp(digest, b.digest, SHA256_LEN))
		return fail(err, errlen, "the signature block's digest is not the image's");
	if (rsa_pss_verify(&b.pub, b.digest, RSA_PSS_SALT, b.sig, RSA_SB2_BYTES) < 0)
		return fail(err, errlen, "the signature block's signature does not verify "
			    "under its key");
	return 0;
}

void rsa_sb2_key_digest(const uint8_t block[RSA_SB2_BLOCK], uint8_t out[SHA256_LEN])
{
	sha256(block + RSA_SB2_OFF_N, RSA_SB2_OFF_SIG - RSA_SB2_OFF_N, out);
}
