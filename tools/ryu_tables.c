/* ryu_tables: the 128-bit multipliers of Ryu (Ulf Adams, "Ryū: fast
 * float-to-string conversion", PLDI 2018) as a Mote module, the way
 * std/fmt/ryu/tables.mt was made (docs/fmt.md §11.2):
 *
 *     build-tools/ryu_tables > std/fmt/ryu/tables.mt
 *
 * POW5_INV[2i], POW5_INV[2i+1] are the low and high words of
 * floor(2^j / 5^i) + 1, j = bitlength(5^i) - 1 + 125, for i < 342; POW5's
 * are 5^i shifted to 125 bits, for i < 326: Ryu's DOUBLE_POW5_INV_SPLIT
 * and DOUBLE_POW5_SPLIT. The arithmetic is a bignum of 32-bit limbs, as
 * exact as the paper's Java generator; libc only. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LIMBS 64   /* 2048 bits: 5^341 is 792 bits, 2^(792 + 125) fits */
#define INV_N 342
#define POW_N 326
#define BITS 125

struct big {
	uint32_t w[LIMBS];
};

static void big_set(struct big *b, uint32_t v)
{
	memset(b, 0, sizeof *b);
	b->w[0] = v;
}

static void big_mul_small(struct big *b, uint32_t m)
{
	uint64_t carry = 0;
	for (int i = 0; i < LIMBS; i++) {
		uint64_t t = (uint64_t)b->w[i] * m + carry;
		b->w[i] = (uint32_t)t;
		carry = t >> 32;
	}
}

static int big_bits(const struct big *b)
{
	for (int i = LIMBS - 1; i >= 0; i--)
		if (b->w[i])
			for (int k = 31; k >= 0; k--)
				if (b->w[i] >> k & 1)
					return i * 32 + k + 1;
	return 0;
}

static int big_bit(const struct big *b, int k)
{
	return (int)(b->w[k / 32] >> (k % 32) & 1);
}

static int big_cmp(const struct big *a, const struct big *b)
{
	for (int i = LIMBS - 1; i >= 0; i--)
		if (a->w[i] != b->w[i])
			return a->w[i] < b->w[i] ? -1 : 1;
	return 0;
}

static void big_sub(struct big *a, const struct big *b)
{
	int64_t borrow = 0;
	for (int i = 0; i < LIMBS; i++) {
		int64_t t = (int64_t)a->w[i] - b->w[i] - borrow;
		borrow = t < 0;
		a->w[i] = (uint32_t)(t + (borrow ? (int64_t)1 << 32 : 0));
	}
}

static void big_shl1(struct big *b)
{
	for (int i = LIMBS - 1; i > 0; i--)
		b->w[i] = b->w[i] << 1 | b->w[i - 1] >> 31;
	b->w[0] <<= 1;
}

/* b >> s (s may be negative: a shift left), its low 128 bits */
static void big_shift128(const struct big *b, int s, uint64_t *lo, uint64_t *hi)
{
	*lo = *hi = 0;
	for (int k = 0; k < 128; k++) {
		int from = k + s;
		if (from >= 0 && from < LIMBS * 32 && big_bit(b, from)) {
			if (k < 64)
				*lo |= 1ull << k;
			else
				*hi |= 1ull << (k - 64);
		}
	}
}

/* q = floor(2^j / d), by binary long division */
static void big_div_pow2(int j, const struct big *d, struct big *q)
{
	struct big r;
	big_set(&r, 0);
	memset(q, 0, sizeof *q);
	for (int k = j; k >= 0; k--) {
		big_shl1(&r);
		if (k == j)
			r.w[0] |= 1;
		if (big_cmp(&r, d) >= 0) {
			big_sub(&r, d);
			q->w[k / 32] |= 1u << (k % 32);
		}
	}
}

static void row(int i, uint64_t lo, uint64_t hi)
{
	printf("    0x%016llx, 0x%016llx, // %d\n", (unsigned long long)lo, (unsigned long long)hi, i);
}

int main(void)
{
	printf("// std.fmt.ryu's multipliers (docs/fmt.md §11.2), made by tools/ryu_tables.c:\n"
	       "// Ryu's DOUBLE_POW5_INV_SPLIT and DOUBLE_POW5_SPLIT, each entry its low then\n"
	       "// its high word. Do not edit; make it again with\n"
	       "//     build-tools/ryu_tables > std/fmt/ryu/tables.mt\n\n");
	printf("// floor(2^(bitlength(5^i) - 1 + 125) / 5^i) + 1, i < %d\n", INV_N);
	printf("pub const POW5_INV: [u64; %d] = [\n", 2 * INV_N);
	struct big p, q;
	big_set(&p, 1);
	for (int i = 0; i < INV_N; i++) {
		int len = big_bits(&p);
		big_div_pow2(len - 1 + BITS, &p, &q);
		uint64_t lo, hi;
		big_shift128(&q, 0, &lo, &hi);
		lo += 1;   /* + 1; q's low word is never all ones here */
		if (lo == 0)
			hi++;
		row(i, lo, hi);
		big_mul_small(&p, 5);
	}
	printf("]\n\n");
	printf("// 5^i shifted to %d bits, i < %d\n", BITS, POW_N);
	printf("pub const POW5: [u64; %d] = [\n", 2 * POW_N);
	big_set(&p, 1);
	for (int i = 0; i < POW_N; i++) {
		uint64_t lo, hi;
		big_shift128(&p, big_bits(&p) - BITS, &lo, &hi);
		row(i, lo, hi);
		big_mul_small(&p, 5);
	}
	printf("]\n");
	return 0;
}
