/* bench/kernels/c/crc32.c: what bench/kernels/crc32.gyr does, in portable
 * C: CRC-32 (IEEE 802.3, reflected 0xEDB88320) a byte at a time through a
 * table of 256 words built once, as std.math.crc32's update does it (the
 * table there is built at compile time, here before the clock starts).
 * Only the passes are timed: the CRC on stdout, nanoseconds on stderr.
 * C11 and POSIX; bench/kernels/run.sh builds it with clang -O2. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#ifndef MB
#define MB 64
#endif
#ifndef REPS
#define REPS 16
#endif

static uint32_t table[256];

static void build_table(void)
{
	for (uint32_t i = 0; i < 256; i++) {
		uint32_t c = i;
		for (int k = 0; k < 8; k++)
			c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
		table[i] = c;
	}
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++)
		crc = (crc >> 8) ^ table[(crc ^ p[i]) & 0xFF];
	return crc;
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
	build_table();
	uint64_t t0 = now_ns();
	uint32_t c = 0xFFFFFFFFu;
	for (int r = 0; r < REPS; r++)
		c = crc32_update(c, buf, n);
	uint64_t t1 = now_ns();
	printf("crc32 %d MB x %d: %08x\n", MB, REPS, c ^ 0xFFFFFFFFu);
	fprintf(stderr, "ns %llu\n", (unsigned long long)(t1 - t0));
	free(buf);
	return 0;
}
