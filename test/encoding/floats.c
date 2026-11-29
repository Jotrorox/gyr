/* floats: the table of test/encoding/tests/floats.txt (docs/encoding.md
 * §7): decimals of every shape encoding.num reads, each with the bits this
 * libc's strtod gives it (correctly rounded on glibc and Apple's libc),
 * from a fixed xorshift64 seed, so the table made again is the same bytes:
 *
 *     cc -O2 -o floats test/encoding/floats.c && ./floats > test/encoding/tests/floats.txt
 *
 * A line is "BITS DECIMAL"; the kinds, 1250 lines each: random binary64
 * values at 17 significant digits; at their shortest (%.{1..16}g, the first
 * that reads back); random digit strings of 1 to 19 digits with an
 * exponent from -350 to 330; of 20 to 40 digits (the cut mantissa); the
 * midpoints between neighbouring doubles written exactly enough to need
 * the exact path, and one ulp-tenth either side; subnormals and their
 * edges; integers around 2^53 and 2^64; numbers with leading and trailing
 * zeros and fractions written as JSON writes them. */

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t st = 0x9E3779B97F4A7C15ull;

static uint64_t rnd(void)
{
	st ^= st << 13;
	st ^= st >> 7;
	st ^= st << 17;
	return st;
}

static double rnd_double(void)
{
	for (;;) {
		uint64_t b = rnd() & 0x7FFFFFFFFFFFFFFFull;
		double d;
		memcpy(&d, &b, 8);
		if (isfinite(d))
			return d;
	}
}

static void line(const char *s)
{
	double d = strtod(s, NULL);
	uint64_t b;
	memcpy(&b, &d, 8);
	printf("%016" PRIx64 " %s\n", b, s);
}

/* The exact decimal of (2m + 1) x 2^(e - 1), the midpoint between the
 * binary64 m x 2^e and its successor, into out as "D.DDDDe±X": the odd
 * integer 2m + 1 times 2^(e - 1) or, for a negative power, times
 * 5^(1 - e) with the point moved 1 - e places; a bignum of base-10^9
 * limbs, least significant first. */
static void midpoint(uint64_t m, int e, char *out, size_t cap)
{
	static uint32_t big[200];
	int n = 0;
	unsigned __int128 v = (unsigned __int128)m * 2 + 1;
	while (v) {
		big[n++] = (uint32_t)(v % 1000000000u);
		v /= 1000000000u;
	}
	int k = e - 1, by2 = k >= 0;
	int times = by2 ? k : -k;
	for (int t = 0; t < times; t++) {
		uint64_t carry = 0;
		for (int i = 0; i < n; i++) {
			uint64_t x = (uint64_t)big[i] * (by2 ? 2 : 5) + carry;
			big[i] = (uint32_t)(x % 1000000000u);
			carry = x / 1000000000u;
		}
		if (carry)
			big[n++] = (uint32_t)carry;
	}
	char dig[2000];
	int len = sprintf(dig, "%u", big[n - 1]);
	for (int i = n - 2; i >= 0; i--)
		len += sprintf(dig + len, "%09u", big[i]);
	int exp10 = len - 1 - (by2 ? 0 : times);
	snprintf(out, cap, "%c.%se%d", dig[0], dig + 1, exp10);
}

static void digits(char *p, int n, int lead_nonzero)
{
	for (int i = 0; i < n; i++)
		p[i] = (char)('0' + rnd() % 10);
	if (lead_nonzero && p[0] == '0')
		p[0] = (char)('1' + rnd() % 9);
	p[n] = 0;
}

int main(void)
{
	char s[160], d[64];
	int i;
	printf("# encoding.num's float table (docs/encoding.md §7), made by test/encoding/floats.c\n");
	for (i = 0; i < 1250; i++) {
		double v = rnd_double();
		snprintf(s, sizeof s, "%s%.17g", rnd() % 2 ? "-" : "", v);
		line(s);
	}
	for (i = 0; i < 1250; i++) {
		double v = rnd_double();
		for (int p = 1; p <= 17; p++) {
			snprintf(s, sizeof s, "%.*g", p, v);
			if (strtod(s, NULL) == v)
				break;
		}
		line(s);
	}
	for (i = 0; i < 1250; i++) {
		digits(d, 1 + (int)(rnd() % 19), 1);
		snprintf(s, sizeof s, "%se%d", d, (int)(rnd() % 681) - 350);
		line(s);
	}
	for (i = 0; i < 1250; i++) {
		digits(d, 20 + (int)(rnd() % 21), 1);
		int point = 1 + (int)(rnd() % 20);
		snprintf(s, sizeof s, "%.*s.%se%d", point, d, d + point, (int)(rnd() % 641) - 330);
		line(s);
	}
	for (i = 0; i < 1250; i++) {
		/* exactly halfway (ties to even), a digit past it (up), or just
		 * under it (down): the cases only the exact path decides */
		static char mid[1200];
		uint64_t b;
		double v = rnd_double();
		memcpy(&b, &v, 8);
		int be = (int)(b >> 52);
		uint64_t m = b & 0x000FFFFFFFFFFFFFull;
		if (be)
			m |= 0x0010000000000000ull;
		int e = (be ? be : 1) - 1075;
		if (i % 4 == 3)
			e = (int)(rnd() % 120) - 60;   /* moderate exponents too */
		midpoint(m, e, mid, sizeof mid);
		char *x = strchr(mid, 'e');
		char tail[16];
		strcpy(tail, x);
		int k = (int)(rnd() % 3);
		if (k == 1) {
			sprintf(x, "1%s", tail);
		} else if (k == 2) {
			x[-1] = '4';   /* the last digit of an odd x 5^n is 5 */
			sprintf(x, "999%s", tail);
		}
		line(mid);
	}
	for (i = 0; i < 1250; i++) {
		uint64_t b = rnd() % 0x0010000000000000ull;   /* subnormal bits */
		if (i % 5 == 0)
			b = i % 10 == 0 ? 1 : 0x000FFFFFFFFFFFFFull - rnd() % 4;
		double v;
		memcpy(&v, &b, 8);
		snprintf(s, sizeof s, "%.*e", 16 + (int)(rnd() % 10), v);
		line(s);
	}
	for (i = 0; i < 1250; i++) {
		uint64_t base = i % 2 ? 9007199254740992ull : 18446744073709551615ull - 2048;
		snprintf(s, sizeof s, "%" PRIu64, base + rnd() % 4096 - (i % 2 ? 2048 : 0));
		line(s);
	}
	for (i = 0; i < 1250; i++) {
		digits(d, 1 + (int)(rnd() % 8), 0);
		int z = (int)(rnd() % 12);
		char zs[16];
		memset(zs, '0', (size_t)z);
		zs[z] = 0;
		switch (i % 4) {
		case 0: snprintf(s, sizeof s, "0.%s%s", zs, d); break;
		case 1: snprintf(s, sizeof s, "%s%s.0", d[0] == '0' ? "1" : "", d); break;
		case 2: snprintf(s, sizeof s, "-0.%s%sE+%d", zs, d, (int)(rnd() % 40)); break;
		default: snprintf(s, sizeof s, "%s%s%se-%d", d[0] == '0' ? "1" : "", d, zs, (int)(rnd() % 40)); break;
		}
		line(s);
	}
	return 0;
}
