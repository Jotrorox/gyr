/* bench/kernels/c/chacha20.c: what bench/kernels/chacha20.gyr does, in
 * portable C: ChaCha20 as RFC 8439 writes it (§2.3's block function over
 * a state of sixteen words, the quarter round on four of them by index,
 * §2.4's encryption a block at a time, the key stream serialised little
 * endian and xored into the data), as std.tls's chacha20_xor does it.
 * Only the passes are timed: FNV-1a of the buffer on stdout, nanoseconds
 * on stderr. C11 and POSIX; bench/kernels/run.sh builds it with clang -O2. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#ifndef MB
#define MB 64
#endif
#ifndef REPS
#define REPS 4
#endif

static uint32_t rotl(uint32_t v, int n)
{
	return (v << n) | (v >> (32 - n));
}

static uint32_t le32(const uint8_t *b)
{
	return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static void put_le32(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)v;
	b[1] = (uint8_t)(v >> 8);
	b[2] = (uint8_t)(v >> 16);
	b[3] = (uint8_t)(v >> 24);
}

static void qr(uint32_t *s, int a, int b, int c, int d)
{
	s[a] += s[b]; s[d] = rotl(s[d] ^ s[a], 16);
	s[c] += s[d]; s[b] = rotl(s[b] ^ s[c], 12);
	s[a] += s[b]; s[d] = rotl(s[d] ^ s[a], 8);
	s[c] += s[d]; s[b] = rotl(s[b] ^ s[c], 7);
}

static void block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t out[64])
{
	uint32_t init[16] = {
		0x61707865, 0x3320646e, 0x79622d32, 0x6b206574,
		le32(key), le32(key + 4), le32(key + 8), le32(key + 12),
		le32(key + 16), le32(key + 20), le32(key + 24), le32(key + 28),
		counter, le32(nonce), le32(nonce + 4), le32(nonce + 8),
	};
	uint32_t s[16];
	for (int i = 0; i < 16; i++)
		s[i] = init[i];
	for (int i = 0; i < 10; i++) {
		qr(s, 0, 4, 8, 12);
		qr(s, 1, 5, 9, 13);
		qr(s, 2, 6, 10, 14);
		qr(s, 3, 7, 11, 15);
		qr(s, 0, 5, 10, 15);
		qr(s, 1, 6, 11, 12);
		qr(s, 2, 7, 8, 13);
		qr(s, 3, 4, 9, 14);
	}
	for (int i = 0; i < 16; i++)
		put_le32(out + 4 * i, s[i] + init[i]);
}

static void chacha20_xor(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12],
			 uint8_t *data, size_t len)
{
	uint8_t ks[64];
	for (size_t off = 0; off < len; off += 64) {
		block(key, counter++, nonce, ks);
		for (size_t j = 0; j < 64 && off + j < len; j++)
			data[off + j] ^= ks[j];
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
	uint8_t key[32];
	for (int i = 0; i < 32; i++)
		key[i] = (uint8_t)i;
	const uint8_t nonce[12] = {0, 0, 0, 0, 0, 0, 0, 0x4a, 0, 0, 0, 0};
	uint64_t t0 = now_ns();
	for (uint32_t r = 0; r < REPS; r++)
		chacha20_xor(key, r * 0x100000u, nonce, buf, n);
	uint64_t t1 = now_ns();
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < n; i++)
		h = (h ^ buf[i]) * 16777619u;
	printf("chacha20 %d MB x %d: %08x\n", MB, REPS, h);
	fprintf(stderr, "ns %llu\n", (unsigned long long)(t1 - t0));
	free(buf);
	return 0;
}
