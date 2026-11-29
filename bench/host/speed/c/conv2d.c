/* bench/host/speed/c/conv2d.c: what bench/host/speed/conv2d.gyr does, with
 * hand-written intrinsics: NEON on AArch64 (two float32x4_t a step), AVX2
 * on x86-64 (one __m256, built with -mavx2). Eight pixels a step along a
 * row, the nine products added in the kernel's row order, a row's last
 * pixels one at a time in the same order; a multiply and then an add (no
 * fused multiply-add, which std.simd does not have), so both programs
 * compute the same bits. The checksum on stdout, the passes' nanoseconds
 * on stderr. C11 and POSIX; bench/host/run.sh builds it with clang -O2
 * (-mavx2 on x86-64). */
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
#error "conv2d.c needs NEON (AArch64) or AVX2 (-mavx2)"
#endif

#ifndef N
#define N 2048
#endif
#ifndef REPS
#define REPS 400
#endif

#if defined(__aarch64__)
typedef struct {
	float32x4_t lo, hi;
} v8;
static inline v8 ld(const float *p) { return (v8){ vld1q_f32(p), vld1q_f32(p + 4) }; }
static inline v8 splat(float f) { return (v8){ vdupq_n_f32(f), vdupq_n_f32(f) }; }
static inline v8 mul(v8 a, v8 b) { return (v8){ vmulq_f32(a.lo, b.lo), vmulq_f32(a.hi, b.hi) }; }
static inline v8 add(v8 a, v8 b) { return (v8){ vaddq_f32(a.lo, b.lo), vaddq_f32(a.hi, b.hi) }; }
static inline void st(float *p, v8 v)
{
	vst1q_f32(p, v.lo);
	vst1q_f32(p + 4, v.hi);
}
#else
typedef __m256 v8;
static inline v8 ld(const float *p) { return _mm256_loadu_ps(p); }
static inline v8 splat(float f) { return _mm256_set1_ps(f); }
static inline v8 mul(v8 a, v8 b) { return _mm256_mul_ps(a, b); }
static inline v8 add(v8 a, v8 b) { return _mm256_add_ps(a, b); }
static inline void st(float *p, v8 v) { _mm256_storeu_ps(p, v); }
#endif

static void conv(const float *img, size_t w, size_t h, const float *k, float *out)
{
	v8 k0 = splat(k[0]), k1 = splat(k[1]), k2 = splat(k[2]);
	v8 k3 = splat(k[3]), k4 = splat(k[4]), k5 = splat(k[5]);
	v8 k6 = splat(k[6]), k7 = splat(k[7]), k8 = splat(k[8]);
	size_t ow = w - 2;
	for (size_t y = 0; y < h - 2; y++) {
		const float *r0 = img + y * w, *r1 = r0 + w, *r2 = r1 + w;
		float *o = out + y * w;
		size_t x = 0;
		for (; x + 8 <= ow; x += 8) {
			v8 acc = mul(ld(r0 + x), k0);
			acc = add(acc, mul(ld(r0 + x + 1), k1));
			acc = add(acc, mul(ld(r0 + x + 2), k2));
			acc = add(acc, mul(ld(r1 + x), k3));
			acc = add(acc, mul(ld(r1 + x + 1), k4));
			acc = add(acc, mul(ld(r1 + x + 2), k5));
			acc = add(acc, mul(ld(r2 + x), k6));
			acc = add(acc, mul(ld(r2 + x + 1), k7));
			acc = add(acc, mul(ld(r2 + x + 2), k8));
			st(o + x, acc);
		}
		for (; x < ow; x++) {
			float s = r0[x] * k[0];
			s = s + r0[x + 1] * k[1];
			s = s + r0[x + 2] * k[2];
			s = s + r1[x] * k[3];
			s = s + r1[x + 1] * k[4];
			s = s + r1[x + 2] * k[5];
			s = s + r2[x] * k[6];
			s = s + r2[x + 1] * k[7];
			s = s + r2[x + 2] * k[8];
			o[x] = s;
		}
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
	size_t w = N;
	float *img = malloc(w * w * sizeof *img);
	float *out = malloc(w * w * sizeof *out);
	if (!img || !out)
		return 1;
	uint32_t r = 2463534242u;
	for (size_t i = 0; i < w * w; i++) {
		r ^= r << 13;
		r ^= r >> 17;
		r ^= r << 5;
		img[i] = (float)(r >> 8) / 16777216.0f;
	}
	const float k[9] = { 0.0625f, 0.125f, 0.0625f, 0.125f, 0.25f, 0.125f, 0.0625f, 0.125f, 0.0625f };
	for (size_t i = 0; i < w * w; i++)
		out[i] = 0.0f;
	uint64_t t0 = now_ns();
	for (int rep = 0; rep < REPS; rep++) {
		conv(img, w, w, k, out);
		img[0] = out[0];
	}
	uint64_t t1 = now_ns();
	int64_t sum = 0;
	for (size_t i = 0; i < w * w; i++)
		sum += (int64_t)(out[i] * 65536.0f);
	printf("conv2d %dx%d x %d, 3x3: %lld\n", N, N, REPS, (long long)sum);
	fprintf(stderr, "ns %llu\n", (unsigned long long)(t1 - t0));
	free(img);
	free(out);
	return 0;
}
