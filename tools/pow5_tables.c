/* pow5_tables: the 128-bit powers of five of the Eisel-Lemire algorithm
 * (Daniel Lemire, "Number Parsing at a Gigabyte per Second", 2021; the
 * table of fast_float's script/table_generation.py) as a Gyr module, the
 * way std/encoding/num/tables.gyr was made (docs/encoding.md §3.2):
 *
 *     build/pow5_tables > std/encoding/num/tables.gyr
 *
 * Row q - Q_MIN (q from -342 to 308) holds the high then the low word of a
 * 128-bit approximation of 5^q with its top bit set: for q >= 0, 5^q
 * shifted to 128 bits and truncated; for -27 <= q < 0,
 * floor(2^(z + 127) / 5^-q) + 1, z the bit length of 5^-q (the smallest z
 * with 2^z >= 5^-q); below, floor(2^(2z + 128) / 5^-q) + 1 truncated to its
 * top 128 bits. The arithmetic is a bignum of 32-bit limbs; libc only. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LIMBS 64   /* 2048 bits: 2^(2 * 795 + 128) fits */
#define Q_MIN (-342)
#define Q_MAX 308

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

static void big_add_small(struct big *b, uint32_t m)
{
	uint64_t carry = m;
	for (int i = 0; i < LIMBS && carry; i++) {
		uint64_t t = (uint64_t)b->w[i] + carry;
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

static void row(int q, uint64_t hi, uint64_t lo)
{
	printf("    0x%016llx, 0x%016llx, // %d\n", (unsigned long long)hi, (unsigned long long)lo, q);
}

int main(void)
{
	printf("// std.encoding.num's powers of five (docs/encoding.md §3.2), made by\n"
	       "// tools/pow5_tables.c: row q - Q_MIN, q from %d to %d, the high then the\n"
	       "// low word of 5^q to 128 bits, its top bit set (fast_float's table). Do not\n"
	       "// edit; make it again with\n"
	       "//     build/pow5_tables > std/encoding/num/tables.gyr\n\n",
	       Q_MIN, Q_MAX);
	printf("pub const Q_MIN: i32 = %d\n", Q_MIN);
	printf("pub const Q_MAX: i32 = %d\n\n", Q_MAX);
	printf("pub const POW5: [u64; %d] = [\n", 2 * (Q_MAX - Q_MIN + 1));
	struct big p, c;
	for (int q = Q_MIN; q < 0; q++) {
		big_set(&p, 1);
		for (int i = 0; i < -q; i++)
			big_mul_small(&p, 5);
		int z = big_bits(&p);   /* 5^-q is no power of two: 2^(z-1) < p < 2^z */
		int b = q >= -27 ? z + 127 : 2 * z + 128;
		big_div_pow2(b, &p, &c);
		big_add_small(&c, 1);
		uint64_t lo, hi;
		big_shift128(&c, big_bits(&c) - 128, &lo, &hi);
		row(q, hi, lo);
	}
	big_set(&p, 1);
	for (int q = 0; q <= Q_MAX; q++) {
		uint64_t lo, hi;
		big_shift128(&p, big_bits(&p) - 128, &lo, &hi);
		row(q, hi, lo);
		big_mul_small(&p, 5);
	}
	printf("]\n");
	return 0;
}
