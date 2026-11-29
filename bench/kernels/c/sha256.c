/* bench/kernels/c/sha256.c: what bench/kernels/sha256.gyr does, in
 * portable C: SHA-256 as FIPS 180-4 writes it (§6.2.2's compression with
 * the message schedule kept as its last sixteen words, §5.1.1's padding),
 * the message taken a byte at a time into the block buffer (the fill count
 * in a local while the bytes go in) and compressed on each whole block, as
 * std.crypto.sha256's update, compress and finish do it. Only the passes are timed: the last digest on stdout,
 * nanoseconds on stderr. C11 and POSIX; bench/kernels/run.sh builds it
 * with clang -O2. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#ifndef MB
#define MB 64
#endif
#ifndef REPS
#define REPS 2
#endif

static const uint32_t K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static const uint32_t H0[8] = {
	0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};

struct sha256 {
	uint32_t h[8];
	uint8_t buf[64];
	uint32_t fill;
	uint32_t len;
};

static uint32_t rotr(uint32_t x, int n)
{
	return (x >> n) | (x << (32 - n));
}

static void compress(uint32_t h[8], const uint8_t block[64])
{
	uint32_t w[16];
	for (int i = 0; i < 16; i++)
		w[i] = (uint32_t)block[i * 4] << 24 | (uint32_t)block[i * 4 + 1] << 16 |
		       (uint32_t)block[i * 4 + 2] << 8 | (uint32_t)block[i * 4 + 3];
	uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
	for (int i = 0; i < 64; i++) {
		uint32_t wt = w[i & 15];
		if (i >= 16) {
			uint32_t w15 = w[(i + 1) & 15], w2 = w[(i + 14) & 15];
			uint32_t s0 = rotr(w15, 7) ^ rotr(w15, 18) ^ (w15 >> 3);
			uint32_t s1 = rotr(w2, 17) ^ rotr(w2, 19) ^ (w2 >> 10);
			wt += s0 + w[(i + 9) & 15] + s1;
			w[i & 15] = wt;
		}
		uint32_t e1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
		uint32_t ch = (e & f) ^ (~e & g);
		uint32_t t1 = hh + e1 + ch + K[i] + wt;
		uint32_t e0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
		uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint32_t t2 = e0 + maj;
		hh = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}
	h[0] += a; h[1] += b; h[2] += c; h[3] += d;
	h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static void init(struct sha256 *s)
{
	for (int i = 0; i < 8; i++)
		s->h[i] = H0[i];
	s->fill = 0;
	s->len = 0;
}

static void update(struct sha256 *s, const uint8_t *data, size_t n)
{
	uint32_t fill = s->fill;
	for (size_t i = 0; i < n; i++) {
		s->buf[fill & 63] = data[i];
		fill = (fill & 63) + 1;
		if (fill == 64) {
			compress(s->h, s->buf);
			fill = 0;
		}
	}
	s->fill = fill;
	s->len += (uint32_t)n;
}

static void finish(struct sha256 *s, uint8_t out[32])
{
	uint32_t len = s->len;
	static const uint8_t one = 0x80, zero = 0;
	update(s, &one, 1);
	while (s->fill != 56)
		update(s, &zero, 1);
	uint8_t tail[8] = {0, 0, 0, (uint8_t)(len >> 29), (uint8_t)(len >> 21), (uint8_t)(len >> 13),
			   (uint8_t)(len >> 5), (uint8_t)(len << 3)};
	update(s, tail, 8);
	for (int i = 0; i < 8; i++) {
		out[i * 4] = (uint8_t)(s->h[i] >> 24);
		out[i * 4 + 1] = (uint8_t)(s->h[i] >> 16);
		out[i * 4 + 2] = (uint8_t)(s->h[i] >> 8);
		out[i * 4 + 3] = (uint8_t)s->h[i];
	}
}

static uint64_t now_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

int main(void)
{
	size_t n = (size_t)MB * 1048576;
	uint8_t *buf = malloc(n);
	if (!buf)
		return 1;
	uint32_t x = 2463534242u;
	for (size_t i = 0; i < n; i++) {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		buf[i] = (uint8_t)(x >> 24);
	}
	uint64_t t0 = now_ns();
	uint8_t d[32] = {0};
	for (int r = 0; r < REPS; r++) {
		buf[r] ^= d[0];
		struct sha256 s;
		init(&s);
		update(&s, buf, n);
		finish(&s, d);
	}
	uint64_t t1 = now_ns();
	printf("sha256 %d MB x %d: ", MB, REPS);
	for (int i = 0; i < 32; i++)
		printf("%02x", d[i]);
	printf("\n");
	fprintf(stderr, "ns %llu\n", (unsigned long long)(t1 - t0));
	free(buf);
	return 0;
}
