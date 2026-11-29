/* bench/host/speed/c/fir.c: what bench/host/speed/fir.gyr does, with
 * hand-written intrinsics: NEON on AArch64 (four float32x4_t a step), AVX2
 * on x86-64 (two __m256, built with -mavx2). Sixteen outputs a step, the
 * taps' products added in tap order, the last outputs one at a time in the
 * same order; a multiply and then an add (no fused multiply-add, which
 * std.simd does not have), so both programs compute the same bits. The
 * checksum on stdout, the passes' nanoseconds on stderr. C11 and POSIX;
 * bench/host/run.sh builds it with clang -O2 (-mavx2 on x86-64). */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__AVX2__)
#include <immintrin.h>
#else
#error "fir.c needs NEON (AArch64) or AVX2 (-mavx2)"
#endif

#ifndef N
#define N 4194304
#endif
#ifndef REPS
#define REPS 48
#endif
#define TAPS 32

static void fir(const float *x, const float *h, float *y, size_t n)
{
	size_t i = 0;
#if defined(__aarch64__)
	for (; i + 16 <= n; i += 16) {
		float32x4_t hk = vdupq_n_f32(h[0]);
		float32x4_t a0 = vmulq_f32(vld1q_f32(x + i), hk);
		float32x4_t a1 = vmulq_f32(vld1q_f32(x + i + 4), hk);
		float32x4_t a2 = vmulq_f32(vld1q_f32(x + i + 8), hk);
		float32x4_t a3 = vmulq_f32(vld1q_f32(x + i + 12), hk);
		for (int k = 1; k < TAPS; k++) {
			hk = vdupq_n_f32(h[k]);
			a0 = vaddq_f32(a0, vmulq_f32(vld1q_f32(x + i + k), hk));
			a1 = vaddq_f32(a1, vmulq_f32(vld1q_f32(x + i + k + 4), hk));
			a2 = vaddq_f32(a2, vmulq_f32(vld1q_f32(x + i + k + 8), hk));
			a3 = vaddq_f32(a3, vmulq_f32(vld1q_f32(x + i + k + 12), hk));
		}
		vst1q_f32(y + i, a0);
		vst1q_f32(y + i + 4, a1);
		vst1q_f32(y + i + 8, a2);
		vst1q_f32(y + i + 12, a3);
	}
#else
	for (; i + 16 <= n; i += 16) {
		__m256 hk = _mm256_set1_ps(h[0]);
		__m256 a0 = _mm256_mul_ps(_mm256_loadu_ps(x + i), hk);
		__m256 a1 = _mm256_mul_ps(_mm256_loadu_ps(x + i + 8), hk);
		for (int k = 1; k < TAPS; k++) {
			hk = _mm256_set1_ps(h[k]);
			a0 = _mm256_add_ps(a0, _mm256_mul_ps(_mm256_loadu_ps(x + i + k), hk));
			a1 = _mm256_add_ps(a1, _mm256_mul_ps(_mm256_loadu_ps(x + i + k + 8), hk));
		}
		_mm256_storeu_ps(y + i, a0);
		_mm256_storeu_ps(y + i + 8, a1);
	}
#endif
	for (; i < n; i++) {
		float s = x[i] * h[0];
		for (int k = 1; k < TAPS; k++)
			s = s + x[i + k] * h[k];
		y[i] = s;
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
	size_t n = N;
	float *x = malloc((n + 31) * sizeof *x);
	float *y = malloc(n * sizeof *y);
	if (!x || !y)
		return 1;
	uint32_t r = 2463534242u;
	for (size_t i = 0; i < n + 31; i++) {
		r ^= r << 13;
		r ^= r >> 17;
		r ^= r << 5;
		x[i] = (float)(r >> 8) / 16777216.0f - 0.5f;
	}
	float h[TAPS];
	for (int k = 0; k < TAPS; k++)
		h[k] = (float)(k + 1) / 528.0f;
	for (size_t i = 0; i < n; i++)
		y[i] = 0.0f;
	uint64_t t0 = now_ns();
	for (int rep = 0; rep < REPS; rep++) {
		fir(x, h, y, n);
		x[0] = y[0];
	}
	uint64_t t1 = now_ns();
	int64_t sum = 0;
	for (size_t i = 0; i < n; i++)
		sum += (int64_t)(y[i] * 65536.0f);
	printf("fir %d samples x %d, %d taps: %lld\n", N, REPS, TAPS, (long long)sum);
	fprintf(stderr, "ns %llu\n", (unsigned long long)(t1 - t0));
	free(x);
	free(y);
	return 0;
}
