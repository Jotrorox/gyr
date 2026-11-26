/* The SIMD line counter by hand (docs/simd.md §11): what bench/simd/
 * count_lines.mt is measured against. The newlines of stdin, read a
 * mebibyte at a time like the Mote program, counted 64 bytes per step with
 * NEON intrinsics on AArch64 (four byte counters that subtract the 0xff of
 * each match and are added up every 255 steps) or AVX2 intrinsics on
 * x86-64 (two counters, vpsadbw every 255 steps); a plain loop does the
 * tail. Built with clang -O2 (and -mavx2 on x86-64) by bench/simd/run.sh. */
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__AVX2__)
#include <immintrin.h>
#endif

#define CHUNK (1u << 20)

static unsigned char buf[CHUNK];

static uint64_t count_newlines(const unsigned char *s, size_t n)
{
	uint64_t total = 0;
	size_t i = 0;
#if defined(__aarch64__)
	const uint8x16_t nl = vdupq_n_u8('\n');
	while (i + 64 <= n) {
		uint8x16_t a0 = vdupq_n_u8(0), a1 = a0, a2 = a0, a3 = a0;
		for (unsigned k = 0; k < 255 && i + 64 <= n; k++, i += 64) {
			a0 = vsubq_u8(a0, vceqq_u8(vld1q_u8(s + i), nl));
			a1 = vsubq_u8(a1, vceqq_u8(vld1q_u8(s + i + 16), nl));
			a2 = vsubq_u8(a2, vceqq_u8(vld1q_u8(s + i + 32), nl));
			a3 = vsubq_u8(a3, vceqq_u8(vld1q_u8(s + i + 48), nl));
		}
		total += vaddlvq_u8(a0) + vaddlvq_u8(a1) + vaddlvq_u8(a2) + vaddlvq_u8(a3);
	}
#elif defined(__AVX2__)
	const __m256i nl = _mm256_set1_epi8('\n'), zero = _mm256_setzero_si256();
	while (i + 64 <= n) {
		__m256i a0 = zero, a1 = zero;
		for (unsigned k = 0; k < 255 && i + 64 <= n; k++, i += 64) {
			__m256i v0 = _mm256_loadu_si256((const __m256i *)(s + i));
			__m256i v1 = _mm256_loadu_si256((const __m256i *)(s + i + 32));
			a0 = _mm256_sub_epi8(a0, _mm256_cmpeq_epi8(v0, nl));
			a1 = _mm256_sub_epi8(a1, _mm256_cmpeq_epi8(v1, nl));
		}
		__m256i s0 = _mm256_add_epi64(_mm256_sad_epu8(a0, zero), _mm256_sad_epu8(a1, zero));
		total += (uint64_t)_mm256_extract_epi64(s0, 0) + (uint64_t)_mm256_extract_epi64(s0, 1) +
			 (uint64_t)_mm256_extract_epi64(s0, 2) + (uint64_t)_mm256_extract_epi64(s0, 3);
	}
#endif
	for (; i < n; i++)
		total += s[i] == '\n';
	return total;
}

int main(void)
{
	uint64_t total = 0;
	for (;;) {
		ssize_t k = read(0, buf, CHUNK);
		if (k < 0)
			return 1;
		if (k == 0)
			break;
		total += count_newlines(buf, (size_t)k);
	}
	printf("%llu\n", (unsigned long long)total);
	return 0;
}
