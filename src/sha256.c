/* SHA-256 as FIPS 180-4 states it (docs/crypto.md §2). The names are
 * the standard's: Ch, Maj, the big and small sigmas of §4.1.2, the
 * constants K of §4.2.2, the initial hash value of §5.3.3, the padding of
 * §5.1.1 and the loop of §6.2.2. Nothing here is secret-dependent in its
 * control flow: the work depends on the length of the message alone. */

#include "sha256.h"

#include <string.h>

static const uint32_t K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
	0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
	0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
	0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
	0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
	0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
	0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
	0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
	0xc67178f2,
};

static uint32_t rotr(uint32_t x, int n)
{
	return (x >> n) | (x << (32 - n));
}

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* One round (§6.2.2, step 3). The caller renames a..h instead of moving
 * them. Ch and Maj are the standard's, with an operation fewer each. */
#define ROUND(a, b, c, d, e, f, g, h, t, wt)                                         \
	do {                                                                         \
		uint32_t t1 = (h) + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) +       \
			      ((g) ^ ((e) & ((f) ^ (g)))) + K[t] + (wt);             \
		(d) += t1;                                                           \
		(h) = t1 + (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) +                \
		      (((a) & (b)) | ((c) & ((a) | (b))));                           \
	} while (0)

#define ROUNDS8(t, W)                                          \
	do {                                                   \
		ROUND(a, b, c, d, e, f, g, hh, (t) + 0, W((t) + 0)); \
		ROUND(hh, a, b, c, d, e, f, g, (t) + 1, W((t) + 1)); \
		ROUND(g, hh, a, b, c, d, e, f, (t) + 2, W((t) + 2)); \
		ROUND(f, g, hh, a, b, c, d, e, (t) + 3, W((t) + 3)); \
		ROUND(e, f, g, hh, a, b, c, d, (t) + 4, W((t) + 4)); \
		ROUND(d, e, f, g, hh, a, b, c, (t) + 5, W((t) + 5)); \
		ROUND(c, d, e, f, g, hh, a, b, (t) + 6, W((t) + 6)); \
		ROUND(b, c, d, e, f, g, hh, a, (t) + 7, W((t) + 7)); \
	} while (0)

/* The message schedule (step 1) in its last 16 words. */
static inline uint32_t sched(uint32_t w[16], int t)
{
	uint32_t w15 = w[(t + 1) & 15], w2 = w[(t + 14) & 15];
	return w[t & 15] += (rotr(w2, 17) ^ rotr(w2, 19) ^ (w2 >> 10)) + w[(t + 9) & 15] +
			    (rotr(w15, 7) ^ rotr(w15, 18) ^ (w15 >> 3));
}

/* One block (§6.2.2): the message schedule and 64 rounds. */
void sha256_compress(uint32_t h[8], const uint8_t *p)
{
	uint32_t w[16];
	uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
	uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
#define LOADED(t) (w[t] = be32(p + 4 * (t)))
#define SCHED(t) sched(w, t)
	ROUNDS8(0, LOADED);
	ROUNDS8(8, LOADED);
	for (int t = 16; t < 64; t += 8)
		ROUNDS8(t, SCHED);
#undef LOADED
#undef SCHED
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
	h[4] += e;
	h[5] += f;
	h[6] += g;
	h[7] += hh;
}

void sha256_init(struct sha256 *s)
{
	static const uint32_t h0[8] = {
		0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
		0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
	};
	memcpy(s->h, h0, sizeof h0);
	s->len = 0;
}

void sha256_update(struct sha256 *s, const void *data, size_t n)
{
	const uint8_t *p = data;
	size_t have = (size_t)(s->len % SHA256_BLOCK);
	s->len += n;
	if (have) {
		size_t take = SHA256_BLOCK - have;
		if (take > n)
			take = n;
		memcpy(s->buf + have, p, take);
		p += take;
		n -= take;
		if (have + take < SHA256_BLOCK)
			return;
		sha256_compress(s->h, s->buf);
	}
	for (; n >= SHA256_BLOCK; p += SHA256_BLOCK, n -= SHA256_BLOCK)
		sha256_compress(s->h, p);
	if (n)
		memcpy(s->buf, p, n);
}

void sha256_final(struct sha256 *s, uint8_t out[SHA256_LEN])
{
	/* §5.1.1: a one bit, zeros up to 56 mod 64, the length in bits as 64
	 * bits, big-endian. */
	uint64_t bits = s->len * 8;
	size_t have = (size_t)(s->len % SHA256_BLOCK);
	s->buf[have++] = 0x80;
	if (have > 56) {
		memset(s->buf + have, 0, SHA256_BLOCK - have);
		sha256_compress(s->h, s->buf);
		have = 0;
	}
	memset(s->buf + have, 0, 56 - have);
	for (int i = 0; i < 8; i++)
		s->buf[56 + i] = (uint8_t)(bits >> (56 - 8 * i));
	sha256_compress(s->h, s->buf);
	for (int i = 0; i < 8; i++) {
		out[4 * i] = (uint8_t)(s->h[i] >> 24);
		out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
		out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
		out[4 * i + 3] = (uint8_t)s->h[i];
	}
	/* The state may have held a salt (rsa.c): leave none of it behind. */
	volatile uint8_t *v = (volatile uint8_t *)s;
	for (size_t i = 0; i < sizeof *s; i++)
		v[i] = 0;
}

void sha256(const void *data, size_t n, uint8_t out[SHA256_LEN])
{
	struct sha256 s;
	sha256_init(&s);
	sha256_update(&s, data, n);
	sha256_final(&s, out);
}
