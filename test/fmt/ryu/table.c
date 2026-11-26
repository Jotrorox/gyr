/* test/fmt/ryu/table.c: random binary64 and binary32 values and their
 * shortest round-trip decimals, from the host's libc alone (docs/fmt.md
 * §11.4): the tables std.fmt.ryu is checked against.
 *
 *     cc -std=c11 -O2 -o table test/fmt/ryu/table.c
 *     ./table 64 10000 1 > test/fmt/ryu/tests/f64.txt
 *     ./table 32 10000 2 > test/fmt/ryu/tests/f32.txt
 *
 * Each line is "BITS DIGITS EXP": the value's bit pattern in hex, then the
 * fewest decimal digits D and the exponent E such that D x 10^E reads back
 * (strtod, strtof) as the same value; of the decimals with that many
 * digits the nearest, which printf's %.*e gives, correctly rounded (glibc,
 * macOS libc). The bit patterns are uniform over the finite non-zero
 * values (a NaN or infinity drawn is drawn again), so every exponent
 * appears, subnormals among them. A seed makes the same table. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t rng;

static uint64_t rnd64(void)
{
	/* splitmix64 */
	uint64_t z = (rng += 0x9E3779B97F4A7C15ull);
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	return z ^ (z >> 31);
}

/* "d.ddddde±x" of %.*e as digits without the point and the exponent of
 * the last digit */
static void split_sci(const char *s, char *digits, int *exp)
{
	int n = 0;
	const char *p = s;
	if (*p == '-')
		p++;
	for (; *p && *p != 'e'; p++)
		if (*p >= '0' && *p <= '9')
			digits[n++] = *p;
	digits[n] = 0;
	*exp = atoi(p + 1) - (n - 1);
	/* no trailing zeros: the shortest has none, but 0's own */
	while (n > 1 && digits[n - 1] == '0') {
		digits[--n] = 0;
		(*exp)++;
	}
}

int main(int argc, char **argv)
{
	if (argc != 4 || (strcmp(argv[1], "64") && strcmp(argv[1], "32"))) {
		fprintf(stderr, "usage: table 64|32 COUNT SEED\n");
		return 2;
	}
	int wide = argv[1][0] == '6';
	long count = atol(argv[2]);
	rng = strtoull(argv[3], NULL, 0);
	printf("# made by test/fmt/ryu/table.c: table %s %ld %s (docs/fmt.md §11.4)\n", argv[1], count,
	       argv[3]);
	for (long k = 0; k < count;) {
		uint64_t bits = rnd64();
		char buf[64], digits[40];
		int exp = 0, found = 0;
		if (wide) {
			double x;
			memcpy(&x, &bits, sizeof x);
			if (!isfinite(x) || x == 0)
				continue;
			for (int p = 1; p <= 17 && !found; p++) {
				snprintf(buf, sizeof buf, "%.*e", p - 1, x);
				if (strtod(buf, NULL) == x)
					found = 1;
			}
			printf("%016llx", (unsigned long long)bits);
		} else {
			uint32_t b32 = (uint32_t)bits;
			float x;
			memcpy(&x, &b32, sizeof x);
			if (!isfinite(x) || x == 0)
				continue;
			for (int p = 1; p <= 9 && !found; p++) {
				snprintf(buf, sizeof buf, "%.*e", p - 1, (double)x);
				if (strtof(buf, NULL) == x)
					found = 1;
			}
			printf("%08x", (unsigned)b32);
		}
		if (!found) {
			fprintf(stderr, "table: no decimal reads back for %016llx\n", (unsigned long long)bits);
			return 1;
		}
		split_sci(buf, digits, &exp);
		printf(" %s %d\n", digits, exp);
		k++;
	}
	return 0;
}
