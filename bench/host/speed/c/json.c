/* bench/host/speed/c/json.c: what bench/host/speed/json.gyr does, in
 * portable C, statement for statement: the same generator (xorshift64, the
 * same draws in the same order) fills a text of MB megabytes before the
 * clock starts, then the same tokeniser runs over it REPS times. Each
 * kind's count on stdout, the passes' nanoseconds on stderr. C11 and
 * POSIX; bench/host/run.sh builds it with clang -O2. */
#define _POSIX_C_SOURCE 200809L
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef MB
#define MB 32
#endif
#ifndef REPS
#define REPS 16
#endif

#define QUOTE 34
#define BSLASH 92

struct buf {
	uint8_t *p;
	size_t len, cap;
};

static void push(struct buf *b, uint8_t c)
{
	if (b->len == b->cap) {
		b->cap = b->cap ? b->cap * 2 : 4096;
		b->p = realloc(b->p, b->cap);
		if (!b->p)
			exit(1);
	}
	b->p[b->len++] = c;
}

static void push_bytes(struct buf *b, const char *s)
{
	for (; *s; s++)
		push(b, (uint8_t)*s);
}

static void push_u32(struct buf *b, uint32_t v)
{
	uint8_t digits[10];
	int n = 0;
	do {
		digits[n++] = (uint8_t)(48 + v % 10);
		v /= 10;
	} while (v);
	while (n > 0)
		push(b, digits[--n]);
}

static uint64_t xs(uint64_t v)
{
	v ^= v << 13;
	v ^= v >> 7;
	v ^= v << 17;
	return v;
}

static uint64_t letters(struct buf *b, uint64_t x, uint64_t k)
{
	for (uint64_t i = 0; i < k; i++) {
		x = xs(x);
		push(b, (uint8_t)(97 + x % 26));
	}
	return x;
}

static void gen(struct buf *b, size_t target)
{
	uint64_t r = 88172645463325252ull;
	push(b, 91);
	bool first = true;
	while (b->len < target) {
		if (!first) {
			push(b, 44);
			r = xs(r);
			if (r % 4 == 0) {
				push(b, 10);
				push(b, 32);
				push(b, 32);
			}
		}
		first = false;
		push_bytes(b, "{\"id\":");
		r = xs(r);
		push_u32(b, (uint32_t)(r % 1000000));
		push_bytes(b, ",\"name\":\"");
		r = xs(r);
		r = letters(b, r, 3 + r % 10);
		push_bytes(b, "\",\"tags\":[");
		r = xs(r);
		uint64_t nt = r % 4;
		for (uint64_t t = 0; t < nt; t++) {
			if (t > 0)
				push(b, 44);
			push(b, QUOTE);
			r = xs(r);
			r = letters(b, r, 2 + r % 6);
			push(b, QUOTE);
		}
		push_bytes(b, "],\"score\":");
		r = xs(r);
		if (r % 2 == 0)
			push(b, 45);
		r = xs(r);
		push_u32(b, (uint32_t)(r % 100000));
		push(b, 46);
		r = xs(r);
		push_u32(b, (uint32_t)(10 + r % 90));
		r = xs(r);
		if (r % 3 == 0) {
			push(b, 101);
			r = xs(r);
			push(b, r % 2 == 0 ? 43 : 45);
			r = xs(r);
			push_u32(b, (uint32_t)(r % 30));
		}
		r = xs(r);
		push_bytes(b, r % 2 == 0 ? ",\"ok\":true" : ",\"ok\":false");
		r = xs(r);
		if (r % 2 == 0) {
			push_bytes(b, ",\"next\":null");
		} else {
			push_bytes(b, ",\"next\":{\"id\":");
			r = xs(r);
			push_u32(b, (uint32_t)(r % 1000));
			push(b, 125);
		}
		push_bytes(b, ",\"esc\":\"a\\\"b\\\\c\\n\\u00e9\\/\"}");
	}
	push(b, 93);
}

static inline bool is_digit(uint8_t b) { return b >= 48 && b <= 57; }

static inline bool is_hex(uint8_t b)
{
	return is_digit(b) || (b >= 97 && b <= 102) || (b >= 65 && b <= 70);
}

static bool tokenize(const uint8_t *s, size_t n, uint64_t c[12])
{
	size_t i = 0;
	while (i < n) {
		uint8_t b = s[i];
		if (b == 32 || b == 10 || b == 13 || b == 9) {
			i += 1;
		} else if (b == 123) {
			c[0] += 1;
			i += 1;
		} else if (b == 125) {
			c[1] += 1;
			i += 1;
		} else if (b == 91) {
			c[2] += 1;
			i += 1;
		} else if (b == 93) {
			c[3] += 1;
			i += 1;
		} else if (b == 58) {
			c[4] += 1;
			i += 1;
		} else if (b == 44) {
			c[5] += 1;
			i += 1;
		} else if (b == QUOTE) {
			size_t start = i;
			i += 1;
			for (;;) {
				if (i >= n)
					return false;
				uint8_t d = s[i];
				if (d == QUOTE)
					break;
				if (d == BSLASH) {
					if (i + 1 >= n)
						return false;
					uint8_t e = s[i + 1];
					if (e == 117) {
						if (i + 6 > n)
							return false;
						if (!is_hex(s[i + 2]) || !is_hex(s[i + 3]) || !is_hex(s[i + 4]) ||
						    !is_hex(s[i + 5]))
							return false;
						i += 6;
					} else if (e == QUOTE || e == BSLASH || e == 47 || e == 98 || e == 102 ||
						   e == 110 || e == 114 || e == 116) {
						i += 2;
					} else {
						return false;
					}
				} else if (d < 32) {
					return false;
				} else {
					i += 1;
				}
			}
			i += 1;
			c[6] += 1;
			c[11] += i - start;
		} else if (b == 45 || is_digit(b)) {
			size_t start = i;
			if (b == 45)
				i += 1;
			if (i >= n)
				return false;
			if (s[i] == 48) {
				i += 1;
			} else if (is_digit(s[i])) {
				while (i < n && is_digit(s[i]))
					i += 1;
			} else {
				return false;
			}
			if (i < n && s[i] == 46) {
				i += 1;
				if (i >= n || !is_digit(s[i]))
					return false;
				while (i < n && is_digit(s[i]))
					i += 1;
			}
			if (i < n && (s[i] == 101 || s[i] == 69)) {
				i += 1;
				if (i < n && (s[i] == 43 || s[i] == 45))
					i += 1;
				if (i >= n || !is_digit(s[i]))
					return false;
				while (i < n && is_digit(s[i]))
					i += 1;
			}
			c[7] += 1;
			c[11] += i - start;
		} else if (b == 116) {
			if (i + 4 > n || s[i + 1] != 114 || s[i + 2] != 117 || s[i + 3] != 101)
				return false;
			c[8] += 1;
			i += 4;
		} else if (b == 102) {
			if (i + 5 > n || s[i + 1] != 97 || s[i + 2] != 108 || s[i + 3] != 115 || s[i + 4] != 101)
				return false;
			c[9] += 1;
			i += 5;
		} else if (b == 110) {
			if (i + 4 > n || s[i + 1] != 117 || s[i + 2] != 108 || s[i + 3] != 108)
				return false;
			c[10] += 1;
			i += 4;
		} else {
			return false;
		}
	}
	return true;
}

static uint64_t now_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

int main(void)
{
	struct buf b = { 0 };
	gen(&b, (size_t)MB * 1048576);
	uint64_t c[12];
	memset(c, 0, sizeof c);
	bool ok = true;
	uint64_t t0 = now_ns();
	for (int r = 0; r < REPS; r++)
		if (!tokenize(b.p, b.len, c))
			ok = false;
	uint64_t t1 = now_ns();
	if (!ok) {
		printf("json: a token is broken\n");
		return 1;
	}
	printf("json %d MB x %d: %zu bytes, { %llu } %llu [ %llu ] %llu : %llu , %llu\n", MB, REPS, b.len,
	       (unsigned long long)c[0], (unsigned long long)c[1], (unsigned long long)c[2],
	       (unsigned long long)c[3], (unsigned long long)c[4], (unsigned long long)c[5]);
	printf("strings %llu numbers %llu true %llu false %llu null %llu token bytes %llu\n",
	       (unsigned long long)c[6], (unsigned long long)c[7], (unsigned long long)c[8],
	       (unsigned long long)c[9], (unsigned long long)c[10], (unsigned long long)c[11]);
	fprintf(stderr, "ns %llu\n", (unsigned long long)(t1 - t0));
	free(b.p);
	return 0;
}
