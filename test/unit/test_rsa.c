/* rsa.c (docs/crypto.md §9): the bignum's identities, keys from PEM and
 * the errors of a key that is not one, the RSASSA-PSS vectors of
 * test/crypto/pss.txt (NIST CAVP and Wycheproof: the table names them),
 * signing with the 3072-bit test key by the CRT and without, and the
 * signature block of Secure Boot V2 built, read back field by field and
 * broken one field at a time.
 *
 * usage: test_rsa PSS.txt KEY.pem KEY.pk8.pem KEY.pub.pem */

#include "check.h"
#include "rsa.h"

#include <stdlib.h>
#include <string.h>

#define LINE_MAX_ 4096   /* a line of the table (its longest is about 1100) */
#define K RSA_MAX_LIMBS

/* A fixed pseudo-random stream (xorshift32): the tests are the same every run. */
static uint32_t rnd_state = 0x2545F491;
static uint32_t rnd(void)
{
	rnd_state ^= rnd_state << 13;
	rnd_state ^= rnd_state >> 17;
	rnd_state ^= rnd_state << 5;
	return rnd_state;
}

static void rnd_bn(uint32_t *a, int k)
{
	for (int i = 0; i < k; i++)
		a[i] = rnd();
}

static int is_zero(const uint32_t *a, int k)
{
	for (int i = 0; i < k; i++)
		if (a[i])
			return 0;
	return 1;
}

/* a = 2^bits - 1 over k limbs. */
static void mersenne(uint32_t *a, int k, int bits)
{
	memset(a, 0, (size_t)k * sizeof *a);
	for (int i = 0; i < bits; i++)
		a[i / 32] |= 1u << (i % 32);
}

/* r = base^e mod m the plain way: a square and a multiplication per bit,
 * each a schoolbook product and a long division. */
static void slow_modexp(uint32_t *r, const uint32_t *base, const uint32_t *e, int ke,
			const uint32_t *m, int k)
{
	uint32_t acc[K], prod[2 * K];
	memset(acc, 0, sizeof acc);
	acc[0] = 1;
	for (int i = 32 * ke - 1; i >= 0; i--) {
		bn_mul(prod, acc, k, acc, k);
		bn_mod(acc, prod, 2 * k, m, k);
		if ((e[i / 32] >> (i % 32)) & 1) {
			bn_mul(prod, acc, k, base, k);
			bn_mod(acc, prod, 2 * k, m, k);
		}
	}
	memcpy(r, acc, (size_t)k * sizeof *r);
}

static void test_bn(void)
{
	uint32_t a[K], b[K], c[K], r[K], s[K], m[K], one[K];
	uint32_t p1[2 * K], p2[2 * K], p3[2 * K];
	uint8_t bytes[40], back[40];

	memset(one, 0, sizeof one);
	one[0] = 1;

	/* (a + b) - b = a, and the carry out is the borrow back */
	for (int k = 1; k <= K; k += 9) {
		rnd_bn(a, k);
		rnd_bn(b, k);
		uint32_t carry = bn_add(r, a, b, k);
		uint32_t borrow = bn_sub(s, r, b, k);
		CHECK(carry == borrow && bn_equal(s, a, k) == 1);
		CHECK(bn_sub(s, a, a, k) == 0 && is_zero(s, k));
	}
	/* 0 - 1 borrows through every limb; all ones + 1 carries out */
	memset(a, 0, sizeof a);
	CHECK(bn_sub(r, a, one, 5) == 1 && r[0] == 0xFFFFFFFFu && r[4] == 0xFFFFFFFFu);
	CHECK(bn_add(s, r, one, 5) == 1 && is_zero(s, 5));

	/* select and equal */
	rnd_bn(a, 7);
	rnd_bn(b, 7);
	bn_select(r, a, b, 0xFFFFFFFFu, 7);
	CHECK(bn_equal(r, a, 7) == 1 && bn_equal(r, b, 7) == 0);
	bn_select(r, a, b, 0, 7);
	CHECK(bn_equal(r, b, 7) == 1);
	b[6] ^= 0x80000000u;
	CHECK(bn_equal(r, b, 7) == 0 && bn_equal(r, b, 6) == 1);

	/* (2^32 - 1)^2 = 0xFFFFFFFE00000001; a b = b a; a (b + c) = a b + a c */
	a[0] = 0xFFFFFFFFu;
	bn_mul(p1, a, 1, a, 1);
	CHECK(p1[0] == 1 && p1[1] == 0xFFFFFFFEu);
	for (int k = 1; k <= 64; k += 21) {
		rnd_bn(a, k);
		rnd_bn(b, k);
		rnd_bn(c, k);
		b[k - 1] >>= 1;   /* so b + c has no carry out */
		c[k - 1] >>= 1;
		bn_mul(p1, a, k, b, k);
		bn_mul(p2, b, k, a, k);
		CHECK(bn_equal(p1, p2, 2 * k) == 1);
		CHECK(bn_add(s, b, c, k) == 0);
		bn_mul(p2, a, k, c, k);
		CHECK(bn_add(p3, p1, p2, 2 * k) == 0);
		bn_mul(p1, a, k, s, k);
		CHECK(bn_equal(p1, p3, 2 * k) == 1);
	}

	/* (q m + r) mod m = r for r < m */
	for (int k = 1; k <= 48; k += 47) {
		rnd_bn(m, k);
		m[k - 1] |= 0x80000000u;
		rnd_bn(a, k);   /* the quotient */
		rnd_bn(r, k);
		r[k - 1] &= 0x7FFFFFFFu;   /* r < m */
		bn_mul(p1, a, k, m, k);
		memset(p2, 0, sizeof p2);
		memcpy(p2, r, (size_t)k * sizeof *r);
		CHECK(bn_add(p1, p1, p2, 2 * k) == 0);
		bn_mod(s, p1, 2 * k, m, k);
		CHECK(bn_equal(s, r, k) == 1);
		bn_mod(s, r, k, m, k);   /* already reduced */
		CHECK(bn_equal(s, r, k) == 1);
		bn_mod(s, m, k, m, k);
		CHECK(is_zero(s, k));
	}
	/* 1000 mod 7 = 6 */
	a[0] = 1000;
	m[0] = 7;
	bn_mod(r, a, 1, m, 1);
	CHECK(r[0] == 6);

	/* M': m0 * (-1/m0) = -1 mod 2^32 */
	CHECK(bn_n0inv(1) == 0xFFFFFFFFu);
	for (int i = 0; i < 1000; i++) {
		uint32_t m0 = rnd() | 1;
		CHECK((uint32_t)(m0 * bn_n0inv(m0)) == 0xFFFFFFFFu);
	}

	/* Montgomery: into the form and out again; a product against
	 * multiply-and-divide; rr against its definition */
	for (int k = 1; k <= 96; k += 19) {
		rnd_bn(m, k);
		m[0] |= 1;
		m[k - 1] |= 0x80000000u;
		rnd_bn(a, k);
		rnd_bn(b, k);
		a[k - 1] &= 0x7FFFFFFFu;
		b[k - 1] &= 0x7FFFFFFFu;
		uint32_t n0 = bn_n0inv(m[0]);
		uint32_t rr[K], am[K], bm[K];
		bn_mont_rr(rr, m, k);
		/* R mod m, then its square mod m, the long way */
		memset(p1, 0, sizeof p1);
		p1[k] = 1;
		bn_mod(r, p1, k + 1, m, k);
		bn_mul(p2, r, k, r, k);
		bn_mod(s, p2, 2 * k, m, k);
		CHECK(bn_equal(s, rr, k) == 1);
		bn_mont_mul(am, a, rr, m, n0, k);
		bn_mont_mul(r, am, one, m, n0, k);
		CHECK(bn_equal(r, a, k) == 1);
		bn_mont_mul(bm, b, rr, m, n0, k);
		bn_mont_mul(r, am, bm, m, n0, k);
		bn_mont_mul(r, r, one, m, n0, k);   /* r aliases an operand */
		bn_mul(p1, a, k, b, k);
		bn_mod(s, p1, 2 * k, m, k);
		CHECK(bn_equal(r, s, k) == 1);
	}

	/* small numbers: 2^10 mod 1001 = 23; 561 is a Carmichael number, so
	 * 7^560 mod 561 = 1; anything^0 = 1 */
	a[0] = 2, b[0] = 10, m[0] = 1001;
	bn_modexp(r, a, b, 1, m, 1);
	CHECK(r[0] == 23);
	a[0] = 7, b[0] = 560, m[0] = 561;
	bn_modexp(r, a, b, 1, m, 1);
	CHECK(r[0] == 1);
	b[0] = 0;
	bn_modexp(r, a, b, 1, m, 1);
	CHECK(r[0] == 1);

	/* Fermat, for the Mersenne primes 2^127 - 1 and 2^521 - 1: a^(p-1) = 1
	 * and a^p = a. The exponent is given with zero limbs on top. */
	static const int mp[] = {127, 521};
	for (int i = 0; i < 2; i++) {
		int k = (mp[i] + 31) / 32;
		mersenne(m, k, mp[i]);
		rnd_bn(a, k);
		a[k - 1] &= m[k - 1] >> 1;
		memset(b, 0, sizeof b);
		memcpy(b, m, (size_t)k * sizeof *m);
		bn_modexp(r, a, b, k + 3, m, k);
		CHECK(bn_equal(r, a, k) == 1);
		b[0] -= 1;
		bn_modexp(r, a, b, k, m, k);
		CHECK(bn_equal(r, one, k) == 1);
	}
	/* Two values worked out with another implementation (Python's pow):
	 * 0x123456789abcdef ^ 0xfedcba987 mod (2^89 - 1), and
	 * 3 ^ (2^200 + 12345) mod (2^127 - 1). */
	mersenne(m, 3, 89);
	memset(a, 0, sizeof a);
	memset(b, 0, sizeof b);
	a[0] = 0x89abcdefu, a[1] = 0x01234567u;
	b[0] = 0xedcba987u, b[1] = 0xf;
	bn_modexp(r, a, b, 2, m, 3);
	CHECK(r[0] == 0x22012d16u && r[1] == 0x95b7bf6eu && r[2] == 0x15eb679u);
	mersenne(m, 4, 127);
	memset(a, 0, sizeof a);
	memset(b, 0, sizeof b);
	a[0] = 3;
	b[0] = 12345, b[6] = 1u << 8;
	bn_modexp(r, a, b, 7, m, 4);
	CHECK(r[0] == 0x41ee9755u && r[1] == 0x9792b377u && r[2] == 0xb1e241f6u &&
	      r[3] == 0x02ad1551u);

	/* the window against a square and a multiplication per bit */
	for (int k = 2; k <= 12; k += 5) {
		rnd_bn(m, k);
		m[0] |= 1;
		m[k - 1] |= 0x80000000u;
		rnd_bn(a, k);
		a[k - 1] &= 0x7FFFFFFFu;
		rnd_bn(b, k);
		bn_modexp(r, a, b, k, m, k);
		slow_modexp(s, a, b, k, m, k);
		CHECK(bn_equal(r, s, k) == 1);
	}

	/* bytes: big-endian in, out both ways; leading zeros; too long */
	for (int i = 0; i < 40; i++)
		bytes[i] = (uint8_t)(i + 1);
	CHECK(bn_from_be(a, 10, bytes, 40) == 0);
	CHECK(a[0] == 0x25262728u && a[9] == 0x01020304u);
	bn_to_be(back, 40, a, 10);
	CHECK(memcmp(back, bytes, 40) == 0);
	bn_to_le(back, 40, a, 10);
	for (int i = 0; i < 40; i++)
		CHECK(back[i] == bytes[39 - i]);
	CHECK(bn_from_be(a, 9, bytes, 40) == -1);
	memset(bytes, 0, 8);
	CHECK(bn_from_be(a, 8, bytes, 40) == 0 && a[7] == 0x090a0b0cu);
	bn_to_be(back, 3, a, 8);   /* truncated to the low bytes */
	CHECK(back[0] == 0x26 && back[2] == 0x28);
	bn_to_be(back, 36, a, 8);  /* zero-extended */
	CHECK(back[0] == 0 && back[3] == 0 && back[4] == 0x09);
	CHECK(bn_bits(a, 8) == 32 * 7 + 28);
	memset(a, 0, sizeof a);
	CHECK(bn_bits(a, K) == 0);
	a[3] = 1;
	CHECK(bn_bits(a, K) == 97);
	bn_wipe(a, sizeof a);
	CHECK(is_zero(a, K));
	CHECK(rsa_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);   /* the CRC's check value */
}

/* ---- files and the table ---------------------------------------------------- */

static char *slurp(const char *path, size_t *len)
{
	static char buf[4][16384];
	static int next;
	char *b = buf[next++ % 4];
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "test_rsa: cannot read %s\n", path);
		exit(2);
	}
	*len = fread(b, 1, sizeof buf[0] - 1, f);
	b[*len] = '\0';
	fclose(f);
	return b;
}

static int hexval(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* The bytes of a hex field of the table ("-": none); -1 when it is not one. */
static int unhex(const char *s, uint8_t *out, size_t max)
{
	size_t n = strlen(s);
	if (strcmp(s, "-") == 0)
		return 0;
	if (n % 2 || n / 2 > max)
		return -1;
	for (size_t i = 0; i < n; i += 2) {
		int h = hexval(s[i]), l = hexval(s[i + 1]);
		if (h < 0 || l < 0)
			return -1;
		out[i / 2] = (uint8_t)(h << 4 | l);
	}
	return (int)(n / 2);
}

static void test_vectors(const char *path)
{
	static char line[LINE_MAX_];
	static uint8_t n[600], e[600], d[600], msg[1200], salt[600], sig[600], got[RSA_MAX_BYTES];
	static struct rsa_key key;
	static struct rsa_pub pub;
	char err[RSA_ERR];
	int nlen = 0, elen = 0, dlen = 0, have_key = 0, have_pub = 0;
	int gens = 0, valid = 0, invalid = 0, keys = 0, lineno = 0;
	uint8_t dig[SHA256_LEN];
	FILE *f = fopen(path, "r");

	if (!f) {
		fprintf(stderr, "test_rsa: cannot read %s\n", path);
		exit(2);
	}
	while (fgets(line, sizeof line, f)) {
		lineno++;
		if (!strchr(line, '\n')) {
			fprintf(stderr, "%s:%d: a line longer than LINE_MAX_ (%d)\n", path, lineno,
				LINE_MAX_);
			exit(2);
		}
		char *hash = strchr(line, '#');
		if (hash)
			*hash = '\0';
		char *w[6];
		int nw = 0;
		for (char *t = strtok(line, " \t\n"); t && nw < 6; t = strtok(NULL, " \t\n"))
			w[nw++] = t;
		if (nw == 0)
			continue;
		int bad = 0;
		if (strcmp(w[0], "key") == 0 && nw == 2) {
			nlen = elen = dlen = have_key = have_pub = 0;
			keys++;
		} else if (strcmp(w[0], "n") == 0 && nw == 2) {
			bad = (nlen = unhex(w[1], n, sizeof n)) < 0;
		} else if (strcmp(w[0], "e") == 0 && nw == 2) {
			bad = (elen = unhex(w[1], e, sizeof e)) < 0;
		} else if (strcmp(w[0], "d") == 0 && nw == 2) {
			bad = (dlen = unhex(w[1], d, sizeof d)) < 0;
		} else if (strcmp(w[0], "gen") == 0 && nw == 4) {
			int ml = unhex(w[1], msg, sizeof msg), sl = unhex(w[2], salt, sizeof salt);
			int gl = unhex(w[3], sig, sizeof sig);
			bad = ml < 0 || sl < 0 || gl < 0;
			if (!bad && !have_key) {
				int rc = rsa_key_set(&key, n, (size_t)nlen, e, (size_t)elen, d,
						     (size_t)dlen, err, sizeof err);
				CHECK(rc == 0);
				if (rc < 0) {
					fprintf(stderr, "%s:%d: %s\n", path, lineno, err);
					continue;
				}
				have_key = 1;
			}
			if (!bad) {
				sha256(msg, (size_t)ml, dig);
				int rc = rsa_pss_sign(&key, dig, salt, (size_t)sl, got, err, sizeof err);
				int same = rc == 0 && (size_t)gl == rsa_bytes(&key.pub) &&
					   memcmp(got, sig, (size_t)gl) == 0;
				if (!same)
					fprintf(stderr, "%s:%d: the signature differs\n", path, lineno);
				CHECK(same);
				CHECK(rsa_pss_verify(&key.pub, dig, (size_t)sl, sig, (size_t)gl) == 0);
				gens++;
			}
		} else if (strcmp(w[0], "ver") == 0 && nw == 5) {
			int ml = unhex(w[2], msg, sizeof msg), gl = unhex(w[3], sig, sizeof sig);
			int want = w[4][0] == 'P' ? 0 : -1;
			bad = ml < 0 || gl < 0 || (w[4][0] != 'P' && w[4][0] != 'F');
			if (!bad && !have_pub) {
				int rc = rsa_pub_set(&pub, n, (size_t)nlen, e, (size_t)elen, err, sizeof err);
				CHECK(rc == 0);
				if (rc < 0) {
					fprintf(stderr, "%s:%d: %s\n", path, lineno, err);
					continue;
				}
				have_pub = 1;
			}
			if (!bad) {
				sha256(msg, (size_t)ml, dig);
				int rc = rsa_pss_verify(&pub, dig, (size_t)atoi(w[1]), sig, (size_t)gl);
				if (rc != want)
					fprintf(stderr, "%s:%d: verified as %d, the table says %s\n", path,
						lineno, rc, w[4]);
				CHECK(rc == want);
				*(want == 0 ? &valid : &invalid) += 1;
			}
		} else {
			bad = 1;
		}
		if (bad) {
			fprintf(stderr, "%s:%d: not a line of the table\n", path, lineno);
			exit(2);
		}
	}
	fclose(f);
	printf("pss.txt: %d keys, %d signatures made, %d verified, %d refused\n", keys, gens, valid,
	       invalid);
	/* what test/crypto/extract.sh takes from its sources: none went missing */
	CHECK(keys == 19 && gens == 20 && valid == 69 && invalid == 75);
}

/* ---- keys ------------------------------------------------------------------- */

static void b64(const uint8_t *in, size_t n, char *out)
{
	static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t o = 0;
	for (size_t i = 0; i < n; i += 3) {
		uint32_t v = (uint32_t)in[i] << 16;
		if (i + 1 < n)
			v |= (uint32_t)in[i + 1] << 8;
		if (i + 2 < n)
			v |= in[i + 2];
		out[o++] = abc[v >> 18];
		out[o++] = abc[(v >> 12) & 63];
		out[o++] = i + 1 < n ? abc[(v >> 6) & 63] : '=';
		out[o++] = i + 2 < n ? abc[v & 63] : '=';
		if (o % 65 == 64)
			out[o++] = '\n';
	}
	out[o] = '\0';
}

/* A PEM block of this label around these bytes. */
static const char *pem_of(const char *label, const uint8_t *der, size_t n, size_t *len)
{
	static char text[8192], body[6000];
	b64(der, n, body);
	*len = (size_t)snprintf(text, sizeof text, "-----BEGIN %s-----\n%s\n-----END %s-----\n",
				label, body, label);
	return text;
}

/* A DER INTEGER of n bytes 0x55 after a zero byte, appended at p. */
static uint8_t *der_big(uint8_t *p, size_t n)
{
	*p++ = 0x02;
	*p++ = 0x82;
	*p++ = (uint8_t)((n + 1) >> 8);
	*p++ = (uint8_t)(n + 1);
	*p++ = 0;
	memset(p, 0x55, n);
	return p + n;
}

static int pem_err(const char *text, size_t len, const char *want)
{
	static struct rsa_key key;
	char err[RSA_ERR] = "";
	if (rsa_key_pem(&key, text, len, err, sizeof err) == 0 || !strstr(err, want)) {
		fprintf(stderr, "  wanted an error with '%s', got '%s'\n", want, err);
		return 0;
	}
	return 1;
}

static void test_keys(const char *pem1, const char *pem8, const char *pempub,
		      struct rsa_key *out)
{
	static struct rsa_key k1, k8;
	static struct rsa_pub p1, p8, pp;
	char err[RSA_ERR] = "";
	size_t l1, l8, lp, len;
	const char *t1 = slurp(pem1, &l1), *t8 = slurp(pem8, &l8), *tp = slurp(pempub, &lp);

	CHECK(rsa_key_pem(&k1, t1, l1, err, sizeof err) == 0);
	CHECK(rsa_key_pem(&k8, t8, l8, err, sizeof err) == 0);
	if (err[0])
		fprintf(stderr, "  %s\n", err);
	CHECK(memcmp(&k1, &k8, sizeof k1) == 0);
	CHECK(k1.pub.bits == 3072 && k1.pub.k == 96 && k1.crt == 1 && k1.h == 48);
	CHECK(rsa_bytes(&k1.pub) == 384);
	CHECK(k1.pub.e[0] == 65537 && bn_bits(k1.pub.e, K) == 17);
	CHECK(rsa_pub_pem(&p1, t1, l1, err, sizeof err) == 0);
	CHECK(rsa_pub_pem(&p8, t8, l8, err, sizeof err) == 0);
	CHECK(rsa_pub_pem(&pp, tp, lp, err, sizeof err) == 0);
	CHECK(memcmp(&p1, &k1.pub, sizeof p1) == 0 && memcmp(&p8, &p1, sizeof p1) == 0 &&
	      memcmp(&pp, &p1, sizeof p1) == 0);
	/* a public key is not a private one */
	CHECK(pem_err(tp, lp, "is not a private RSA key"));
	*out = k1;

	/* what is not a key */
	CHECK(pem_err("hello", 5, "no PEM block"));
	CHECK(pem_err("-----BEGIN RSA PRIVATE KEY\nAAAA", 30, "first line"));
	CHECK(pem_err("-----BEGIN RSA PRIVATE KEY-----\nAAAA\n", 37, "no -----END"));
	static const char enc[] = "-----BEGIN RSA PRIVATE KEY-----\nProc-Type: 4,ENCRYPTED\n"
				  "DEK-Info: AES-128-CBC,00\n\nAAAA\n-----END RSA PRIVATE KEY-----\n";
	CHECK(pem_err(enc, sizeof enc - 1, "encrypted"));
	static const char enc8[] = "-----BEGIN ENCRYPTED PRIVATE KEY-----\nAAAA\n"
				   "-----END ENCRYPTED PRIVATE KEY-----\n";
	CHECK(pem_err(enc8, sizeof enc8 - 1, "encrypted"));
	static const char ec[] = "-----BEGIN EC PRIVATE KEY-----\nAAAA\n-----END EC PRIVATE KEY-----\n";
	CHECK(pem_err(ec, sizeof ec - 1, "EC PRIVATE KEY block is not a private RSA key"));
	static const char badc[] = "-----BEGIN PRIVATE KEY-----\nAA*A\n-----END PRIVATE KEY-----\n";
	CHECK(pem_err(badc, sizeof badc - 1, "character it cannot have (0x2a)"));
	static const char badp[] = "-----BEGIN PRIVATE KEY-----\nAA=A\n-----END PRIVATE KEY-----\n";
	CHECK(pem_err(badp, sizeof badp - 1, "character it cannot have"));
	static const char mid[] = "-----BEGIN PRIVATE KEY-----\nAAAAA\n-----END PRIVATE KEY-----\n";
	CHECK(pem_err(mid, sizeof mid - 1, "middle of a group"));
	static const char notder[] = "-----BEGIN RSA PRIVATE KEY-----\nAAAA\n"
				     "-----END RSA PRIVATE KEY-----\n";
	CHECK(pem_err(notder, sizeof notder - 1, "no SEQUENCE"));
	CHECK(pem_err(notder + 4, 0, "no PEM block"));

	/* DER by hand */
	static uint8_t der[6000];
	const char *text;
	uint8_t *p;
	/* too long for RSA_DER_MAX */
	memset(der, 0, sizeof der);
	text = pem_of("RSA PRIVATE KEY", der, 4200, &len);
	CHECK(pem_err(text, len, "RSA_DER_MAX (4096"));
	/* a padded final group: 2 bytes of DER, then 1 */
	der[0] = 0x30, der[1] = 0x00;
	text = pem_of("RSA PRIVATE KEY", der, 2, &len);
	CHECK(pem_err(text, len, "no INTEGER where version should be"));
	text = pem_of("RSA PRIVATE KEY", der, 1, &len);
	CHECK(pem_err(text, len, "no SEQUENCE"));
	/* SEQUENCE { version 0, a modulus of 4104 bits }: over the limit, by name */
	p = der + 4;
	*p++ = 0x02, *p++ = 0x01, *p++ = 0x00;
	p = der_big(p, 513);
	der[0] = 0x30, der[1] = 0x82;
	der[2] = (uint8_t)((p - der - 4) >> 8), der[3] = (uint8_t)(p - der - 4);
	text = pem_of("RSA PRIVATE KEY", der, (size_t)(p - der), &len);
	CHECK(pem_err(text, len, "modulus has 4103 bits: more than RSA_MAX_BITS (4096)"));
	/* version 1: more than two primes */
	der[6] = 0x01;
	text = pem_of("RSA PRIVATE KEY", der, (size_t)(p - der), &len);
	CHECK(pem_err(text, len, "more than two primes"));
	/* a negative modulus */
	der[6] = 0x00;
	der[11] = 0x80;
	text = pem_of("RSA PRIVATE KEY", der, (size_t)(p - der), &len);
	CHECK(pem_err(text, len, "modulus is negative"));
	/* a length that runs past the end */
	der[3]++;
	text = pem_of("RSA PRIVATE KEY", der, (size_t)(p - der), &len);
	CHECK(pem_err(text, len, "no SEQUENCE"));
	/* PKCS#8 around an algorithm that is not RSA (id-ecPublicKey), and
	 * around nothing */
	static const uint8_t p8ec[] = {0x30, 0x10, 0x02, 0x01, 0x00, 0x30, 0x09, 0x06, 0x07, 0x2a,
				       0x86, 0x48, 0xce, 0x3d, 0x02, 0x01, 0x04, 0x00};
	text = pem_of("PRIVATE KEY", p8ec, sizeof p8ec, &len);
	CHECK(pem_err(text, len, "not an RSA key"));
	static const uint8_t p8rsa[] = {0x30, 0x12, 0x02, 0x01, 0x00, 0x30, 0x0d, 0x06, 0x09, 0x2a,
					0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01, 0x05, 0x00};
	text = pem_of("PRIVATE KEY", p8rsa, sizeof p8rsa, &len);
	CHECK(pem_err(text, len, "no OCTET STRING"));
	text = pem_of("PRIVATE KEY", p8rsa, 5, &len);
	CHECK(pem_err(text, len, "no SEQUENCE"));
	static const uint8_t p8par[] = {0x30, 0x13, 0x02, 0x01, 0x00, 0x30, 0x0e, 0x06, 0x09,
					0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01,
					0x02, 0x01, 0x00};
	text = pem_of("PRIVATE KEY", p8par, sizeof p8par, &len);
	CHECK(pem_err(text, len, "with parameters"));
	static const uint8_t p8noalg[] = {0x30, 0x05, 0x02, 0x01, 0x00, 0x05, 0x00};
	text = pem_of("PRIVATE KEY", p8noalg, sizeof p8noalg, &len);
	CHECK(pem_err(text, len, "no AlgorithmIdentifier"));

	/* public keys that are none */
	static struct rsa_pub pub;
	text = pem_of("CERTIFICATE", p8rsa, sizeof p8rsa, &len);
	CHECK(rsa_pub_pem(&pub, text, len, err, sizeof err) == -1 && strstr(err, "CERTIFICATE"));
	CHECK(rsa_pub_pem(&pub, "x", 1, err, sizeof err) == -1 && strstr(err, "no PEM block"));
	text = pem_of("PUBLIC KEY", p8rsa + 2, 3, &len);
	CHECK(rsa_pub_pem(&pub, text, len, err, sizeof err) == -1 && strstr(err, "no SEQUENCE"));
	static const uint8_t spki[] = {0x30, 0x0f, 0x30, 0x0d, 0x06, 0x09, 0x2a, 0x86, 0x48, 0x86,
				       0xf7, 0x0d, 0x01, 0x01, 0x01, 0x05, 0x00};
	text = pem_of("PUBLIC KEY", spki, sizeof spki, &len);
	CHECK(rsa_pub_pem(&pub, text, len, err, sizeof err) == -1 && strstr(err, "no BIT STRING"));
	text = pem_of("PUBLIC KEY", p8ec, sizeof p8ec, &len);
	CHECK(rsa_pub_pem(&pub, text, len, err, sizeof err) == -1 &&
	      strstr(err, "no AlgorithmIdentifier"));
	text = pem_of("RSA PUBLIC KEY", spki + 2, 4, &len);
	CHECK(rsa_pub_pem(&pub, text, len, err, sizeof err) == -1 && strstr(err, "no SEQUENCE"));
	text = pem_of("RSA PUBLIC KEY", spki, sizeof spki, &len);
	CHECK(rsa_pub_pem(&pub, text, len, err, sizeof err) == -1 && strstr(err, "no INTEGER"));
	text = pem_of("RSA PRIVATE KEY", spki, sizeof spki, &len);
	CHECK(rsa_pub_pem(&pub, text, len, err, sizeof err) == -1 && strstr(err, "no INTEGER"));
	text = pem_of("PRIVATE KEY", p8ec, sizeof p8ec, &len);
	CHECK(rsa_pub_pem(&pub, text, len, err, sizeof err) == -1 && strstr(err, "not an RSA key"));

	/* the checks of a key's numbers */
	static uint8_t nb[1100], eb[4] = {0, 1, 0, 1}, db[384];
	static struct rsa_key key;
	bn_to_be(nb, 384, k1.pub.n, 96);
	bn_to_be(db, 384, k1.d, 96);
	CHECK(rsa_pub_set(&pub, nb, 384, eb, 4, err, sizeof err) == 0);
	CHECK(memcmp(&pub, &k1.pub, sizeof pub) == 0);
	CHECK(rsa_pub_set(&pub, nb, 384, eb, 4, NULL, 0) == 0);
	CHECK(rsa_pub_set(&pub, nb + 300, 84, eb, 4, err, sizeof err) == -1 &&
	      strstr(err, "fewer than RSA_MIN_BITS (1024)"));
	CHECK(rsa_pub_set(&pub, nb + 300, 84, eb, 4, NULL, 0) == -1);
	nb[383] ^= 1;
	CHECK(rsa_pub_set(&pub, nb, 384, eb, 4, err, sizeof err) == -1 && strstr(err, "even"));
	nb[383] ^= 1;
	eb[3] = 2;
	CHECK(rsa_pub_set(&pub, nb, 384, eb, 4, err, sizeof err) == -1 && strstr(err, "odd number"));
	eb[1] = eb[3] = 0;
	eb[3] = 1;
	CHECK(rsa_pub_set(&pub, nb, 384, eb, 4, err, sizeof err) == -1 && strstr(err, "odd number"));
	CHECK(rsa_pub_set(&pub, nb, 384, nb, 384, err, sizeof err) == -1 &&
	      strstr(err, "odd number"));   /* e = n */
	eb[1] = 1;
	CHECK(rsa_key_set(&key, nb, 384, eb, 4, db, 384, err, sizeof err) == 0 && key.crt == 0);
	CHECK(rsa_key_set(&key, nb, 384, eb, 4, nb, 384, err, sizeof err) == -1 &&
	      strstr(err, "private exponent"));   /* d = n */
	CHECK(rsa_key_set(&key, nb, 384, eb, 4, db, 0, err, sizeof err) == -1 &&
	      strstr(err, "private exponent"));   /* d = 0 */
	memset(nb, 0xff, sizeof nb);
	CHECK(rsa_pub_set(&pub, nb, 513, eb, 4, err, sizeof err) == -1 &&
	      strstr(err, "RSA_MAX_BITS (4096)"));
	CHECK(rsa_key_set(&key, nb, 384, eb, 4, nb, 513, err, sizeof err) == -1 &&
	      strstr(err, "RSA_MAX_BITS (4096)"));
	CHECK(rsa_pub_set(&pub, nb, 512, eb, 4, err, sizeof err) == 0 && pub.bits == 4096 &&
	      pub.k == RSA_MAX_LIMBS);   /* the limit itself is a key */
}

/* ---- signing ------------------------------------------------------------------ */

static void test_sign(const struct rsa_key *key)
{
	static struct rsa_key plain, broken;
	uint8_t nb[384], eb[4] = {0, 1, 0, 1}, db[384];
	uint8_t dig[SHA256_LEN], salt[400], sig[384], sig2[384], em[384];
	char err[RSA_ERR] = "";

	sha256("the image", 9, dig);
	for (size_t i = 0; i < sizeof salt; i++)
		salt[i] = (uint8_t)(0xA0 + i);

	/* by the CRT, and by one exponentiation with d: the same signature */
	bn_to_be(nb, 384, key->pub.n, 96);
	bn_to_be(db, 384, key->d, 96);
	CHECK(rsa_key_set(&plain, nb, 384, eb, 4, db, 384, err, sizeof err) == 0);
	CHECK(rsa_pss_sign(key, dig, salt, 32, sig, err, sizeof err) == 0);
	CHECK(rsa_pss_sign(&plain, dig, salt, 32, sig2, err, sizeof err) == 0);
	CHECK(memcmp(sig, sig2, sizeof sig) == 0);
	CHECK(rsa_pss_verify(&key->pub, dig, 32, sig, 384) == 0);

	/* the signature raised to e is the encoding RFC 8017 §9.1.1 describes */
	uint32_t s[K], m[K];
	CHECK(bn_from_be(s, 96, sig, 384) == 0);
	CHECK(rsa_public(&key->pub, m, s) == 0);
	bn_to_be(em, 384, m, 96);
	CHECK(em[383] == 0xbc && (em[0] & 0x80) == 0);
	CHECK(rsa_pss_check(em, 384, 3071, dig, 32) == 0);
	uint8_t em2[384];
	CHECK(rsa_pss_encode(em2, 384, 3071, dig, salt, 32) == 0);
	CHECK(memcmp(em, em2, 384) == 0);

	/* what does not verify: another message, a changed signature, another
	 * salt length, a signature of another length, one that is n or more */
	dig[0] ^= 1;
	CHECK(rsa_pss_verify(&key->pub, dig, 32, sig, 384) == -1);
	dig[0] ^= 1;
	for (int i = 0; i < 384; i += 61) {
		sig[i] ^= 0x10;
		CHECK(rsa_pss_verify(&key->pub, dig, 32, sig, 384) == -1);
		sig[i] ^= 0x10;
	}
	CHECK(rsa_pss_verify(&key->pub, dig, 31, sig, 384) == -1);
	CHECK(rsa_pss_verify(&key->pub, dig, 33, sig, 384) == -1);
	CHECK(rsa_pss_verify(&key->pub, dig, 32, sig, 383) == -1);
	CHECK(rsa_pss_verify(&key->pub, dig, 32, sig + 1, 383) == -1);
	CHECK(rsa_pss_verify(&key->pub, dig, 32, nb, 384) == -1);
	CHECK(rsa_public(&key->pub, m, key->pub.n) == -1);
	CHECK(rsa_private(key, m, key->pub.n) == -1);

	/* two salts, two signatures; the salt's length from none to the most
	 * a 3072-bit key has room for (384 - 32 - 2), and one more */
	CHECK(rsa_pss_sign(key, dig, salt + 1, 32, sig2, err, sizeof err) == 0);
	CHECK(memcmp(sig, sig2, sizeof sig) != 0);
	CHECK(rsa_pss_verify(&key->pub, dig, 32, sig2, 384) == 0);
	CHECK(rsa_pss_sign(key, dig, salt, 0, sig2, err, sizeof err) == 0);
	CHECK(rsa_pss_verify(&key->pub, dig, 0, sig2, 384) == 0);
	CHECK(rsa_pss_verify(&key->pub, dig, 32, sig2, 384) == -1);
	CHECK(rsa_pss_sign(key, dig, salt, 350, sig2, err, sizeof err) == 0);
	CHECK(rsa_pss_verify(&key->pub, dig, 350, sig2, 384) == 0);
	CHECK(rsa_pss_sign(key, dig, salt, 351, sig2, err, sizeof err) == -1);
	CHECK(strstr(err, "encoding error"));
	CHECK(rsa_pss_verify(&key->pub, dig, 351, sig, 384) == -1);
	CHECK(rsa_pss_check(em, 384, 3071, dig, 400) == -1);
	CHECK(rsa_pss_check(em, RSA_MAX_BYTES + 1, 3071, dig, 32) == -1);
	em[383] = 0xbd;
	CHECK(rsa_pss_check(em, 384, 3071, dig, 32) == -1);
	em[383] = 0xbc;
	em[0] |= 0x80;
	CHECK(rsa_pss_check(em, 384, 3071, dig, 32) == -1);

	/* a modulus of 8 j + 1 bits: emLen is one byte less than the
	 * signature's (RFC 8017 §9.1.1 with emBits = 8 j) */
	uint8_t em3[100];
	CHECK(rsa_pss_encode(em3, 100, 800, dig, salt, 32) == 0);
	CHECK(rsa_pss_check(em3, 100, 800, dig, 32) == 0);
	CHECK(rsa_pss_encode(em3, 100, 795, dig, salt, 32) == 0 && (em3[0] & 0xf8) == 0);
	CHECK(rsa_pss_check(em3, 100, 795, dig, 32) == 0);

	/* a fault: each CRT value wrong in turn. Nothing is returned; the
	 * signature a fault would have leaked is zeroed. */
	for (int i = 0; i < 5; i++) {
		broken = *key;
		uint32_t *v = i == 0 ? broken.dp : i == 1 ? broken.dq : i == 2 ? broken.qinv
			      : i == 3 ? broken.p : broken.q;
		v[1] ^= 4;
		memset(sig2, 0xEE, sizeof sig2);
		CHECK(rsa_pss_sign(&broken, dig, salt, 32, sig2, err, sizeof err) == -1);
		CHECK(strstr(err, "does not verify"));
		for (int j = 0; j < 384; j++)
			CHECK(sig2[j] == 0);
	}
	broken = plain;
	broken.d[5] ^= 1;
	CHECK(rsa_pss_sign(&broken, dig, salt, 32, sig2, NULL, 0) == -1);
	rsa_key_wipe(&broken);
	CHECK(broken.pub.bits == 0 && broken.d[0] == 0 && broken.d[5] == 0);

	/* /dev/urandom: two salts are two salts */
	uint8_t r1[32], r2[32];
	CHECK(rsa_random(r1, 32) == 0 && rsa_random(r2, 32) == 0 && memcmp(r1, r2, 32) != 0);
	CHECK(rsa_pss_sign(key, dig, r1, 32, sig2, err, sizeof err) == 0);
	CHECK(rsa_pss_verify(&key->pub, dig, 32, sig2, 384) == 0);
}

/* ---- the signature block ---------------------------------------------------------- */

static uint32_t le32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* The block with one byte changed and its CRC made right again. */
static void patched(uint8_t *out, const uint8_t *block, int at, uint8_t x)
{
	memcpy(out, block, RSA_SB2_BLOCK);
	out[at] ^= x;
	uint32_t crc = rsa_crc32(out, 1196);
	for (int i = 0; i < 4; i++)
		out[1196 + i] = (uint8_t)(crc >> (8 * i));
}

static int sb2_err(const uint8_t *block, const uint8_t *digest, const char *want)
{
	char err[RSA_ERR] = "";
	if (rsa_sb2_verify(block, digest, err, sizeof err) == 0 || !strstr(err, want)) {
		fprintf(stderr, "  wanted an error with '%s', got '%s'\n", want, err);
		return 0;
	}
	return 1;
}

static void test_sb2(const struct rsa_key *key)
{
	uint8_t block[RSA_SB2_BLOCK], bad[RSA_SB2_BLOCK], dig[SHA256_LEN], salt[32], be[384];
	uint8_t kd[SHA256_LEN], kd2[SHA256_LEN];
	char err[RSA_ERR] = "";
	struct rsa_sb2 b;

	sha256("an image, padded", 16, dig);
	memset(salt, 0x5A, sizeof salt);
	CHECK(rsa_sb2_block(block, key, dig, salt, err, sizeof err) == 0);

	/* The layout of Espressif's table (docs/crypto.md §7.1), read with
	 * nothing of rsa.c's parser: offsets and sizes as numbers. */
	CHECK(RSA_SB2_BLOCK == 1216);
	CHECK(block[0] == 0xE7 && block[1] == 0x02 && block[2] == 0 && block[3] == 0);
	CHECK(memcmp(block + 4, dig, 32) == 0);
	for (int i = 0; i < 384; i++)   /* 36: the modulus, little-endian */
		be[i] = block[36 + 383 - i];
	uint32_t n[K], x[K], r1[K], r2[K], big[2 * K + 1];
	CHECK(bn_from_be(n, 96, be, 384) == 0 && bn_equal(n, key->pub.n, 96) == 1);
	CHECK(le32(block + 420) == 65537);   /* 420: the exponent */
	/* 424: R = 2^6144 mod n, worked out as (2^3072 mod n)^2 mod n */
	for (int i = 0; i < 384; i++)
		be[i] = block[424 + 383 - i];
	CHECK(bn_from_be(x, 96, be, 384) == 0);
	memset(big, 0, sizeof big);
	big[96] = 1;
	bn_mod(r1, big, 97, n, 96);
	bn_mul(big, r1, 96, r1, 96);
	bn_mod(r2, big, 192, n, 96);
	CHECK(bn_equal(x, r2, 96) == 1);
	/* 808: M', with n M' = -1 mod 2^32 */
	CHECK((uint32_t)(le32(block + 808) * le32(block + 36)) == 0xFFFFFFFFu);
	for (int i = 0; i < 384; i++)   /* 812: the signature, little-endian */
		be[i] = block[812 + 383 - i];
	CHECK(rsa_pss_verify(&key->pub, dig, 32, be, 384) == 0);
	CHECK(le32(block + 1196) == rsa_crc32(block, 1196));
	for (int i = 1200; i < 1216; i++)
		CHECK(block[i] == 0);

	/* read back */
	CHECK(rsa_sb2_parse(block, &b, err, sizeof err) == 0);
	CHECK(b.version == 2 && memcmp(b.digest, dig, 32) == 0 && b.pub.bits == 3072);
	CHECK(memcmp(&b.pub, &key->pub, sizeof b.pub) == 0);
	CHECK(memcmp(b.sig, be, 384) == 0 && b.mprime == le32(block + 808));
	CHECK(b.crc == le32(block + 1196));
	CHECK(rsa_sb2_verify(block, dig, err, sizeof err) == 0);
	CHECK(rsa_sb2_verify(block, NULL, NULL, 0) == 0);

	/* the digest a KEY block of the eFuse holds: SHA-256 of bytes 36..811 */
	rsa_sb2_key_digest(block, kd);
	sha256(block + 36, 776, kd2);
	CHECK(memcmp(kd, kd2, 32) == 0);

	/* the values alone, as mote crypto key prints them */
	uint8_t nle[384], rr[384];
	uint32_t e, mprime;
	CHECK(rsa_sb2_values(&key->pub, nle, &e, rr, &mprime, err, sizeof err) == 0);
	CHECK(memcmp(nle, block + 36, 384) == 0 && memcmp(rr, block + 424, 384) == 0);
	CHECK(e == 65537 && mprime == le32(block + 808));

	/* broken, one field at a time */
	memcpy(bad, block, sizeof bad);
	bad[0] = 0xE9;   /* an application image's magic */
	CHECK(sb2_err(bad, NULL, "first byte is 0xE9, not 0xE7"));
	memcpy(bad, block, sizeof bad);
	bad[500] ^= 1;
	CHECK(sb2_err(bad, NULL, "CRC32"));
	patched(bad, block, 1, 0x01);   /* version 3: an ECDSA block */
	CHECK(sb2_err(bad, NULL, "version is 0x03"));
	patched(bad, block, 3, 0x01);
	CHECK(sb2_err(bad, NULL, "reserved"));
	memcpy(bad, block, sizeof bad);
	bad[1215] = 1;
	CHECK(sb2_err(bad, NULL, "padding"));
	patched(bad, block, 4, 0x01);   /* the digest: the signature is of another */
	CHECK(sb2_err(bad, NULL, "does not verify"));
	CHECK(sb2_err(bad, dig, "digest is not the image's"));
	patched(bad, block, 36, 0x01);   /* an even modulus */
	CHECK(sb2_err(bad, NULL, "even"));
	patched(bad, block, 36 + 383, 0x80);   /* a modulus of fewer bits */
	CHECK(sb2_err(bad, NULL, "bits, not 3072"));
	patched(bad, block, 430, 0x01);
	CHECK(sb2_err(bad, NULL, "precomputed R"));
	patched(bad, block, 809, 0x01);
	CHECK(sb2_err(bad, NULL, "precomputed M'"));
	patched(bad, block, 900, 0x01);
	CHECK(sb2_err(bad, NULL, "does not verify"));
	dig[5] ^= 1;
	CHECK(sb2_err(block, dig, "digest is not the image's"));

	/* keys the block has no place for */
	static struct rsa_pub pub;
	static uint8_t nb[512], eb[5] = {1, 0, 0, 0, 1};   /* e = 2^32 + 1 */
	memset(nb, 0xff, sizeof nb);
	CHECK(rsa_pub_set(&pub, nb, 256, eb + 2, 3, err, sizeof err) == -1);   /* e = 1 */
	eb[2] = 1;   /* 65537 in its last three bytes */
	CHECK(rsa_pub_set(&pub, nb, 256, eb + 2, 3, err, sizeof err) == 0);
	CHECK(rsa_sb2_values(&pub, nle, &e, rr, &mprime, err, sizeof err) == -1);
	CHECK(strstr(err, "3072 bits; this one has 2048"));
	eb[2] = 0;
	CHECK(rsa_pub_set(&pub, nb, 384, eb, 5, err, sizeof err) == 0);
	CHECK(rsa_sb2_values(&pub, nle, &e, rr, &mprime, err, sizeof err) == -1);
	CHECK(strstr(err, "32 bits for the public exponent"));
	static struct rsa_key small;
	small.pub = pub;
	CHECK(rsa_sb2_block(bad, &small, dig, salt, err, sizeof err) == -1 && bad[0] == 0);
}

int main(int argc, char **argv)
{
	static struct rsa_key key;
	if (argc != 5) {
		fprintf(stderr, "usage: test_rsa PSS.txt KEY.pem KEY.pk8.pem KEY.pub.pem\n");
		return 2;
	}
	test_bn();
	test_keys(argv[2], argv[3], argv[4], &key);
	test_vectors(argv[1]);
	test_sign(&key);
	test_sb2(&key);
	return CHECK_DONE();
}
