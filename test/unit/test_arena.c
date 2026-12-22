#include "arena.h"
#include "check.h"

#include <stdalign.h>
#include <stdint.h>
#include <string.h>

static int aligned(const void *p)
{
	return ((uintptr_t)p % alignof(max_align_t)) == 0;
}

/* Fill many small allocations across several chunks and verify that none
 * overlap or get corrupted when the arena grows. */
static void test_growth_across_chunks(void)
{
	arena a = {0};
	arena_init(&a, 256);

	enum { N = 1000 };
	unsigned char *ptrs[N];
	for (int i = 0; i < N; i++) {
		size_t sz = 1 + (size_t)(i % 37);
		ptrs[i] = arena_alloc(&a, sz);
		CHECK(aligned(ptrs[i]));
		for (size_t k = 0; k < sz; k++)
			CHECK(ptrs[i][k] == 0);  /* zeroed */
		memset(ptrs[i], i & 0xff, sz);
	}
	CHECK(arena_chunks(&a) > 1);
	for (int i = 0; i < N; i++) {
		size_t sz = 1 + (size_t)(i % 37);
		for (size_t k = 0; k < sz; k++)
			CHECK(ptrs[i][k] == (unsigned char)(i & 0xff));
	}
	arena_free(&a);
	CHECK(arena_chunks(&a) == 0);
}

/* An allocation that exactly fills the remainder of a chunk, then one byte
 * more, must land in a new chunk. */
static void test_chunk_boundary(void)
{
	arena a = {0};
	arena_init(&a, 256);

	unsigned char *p = arena_alloc(&a, 256);
	CHECK(arena_chunks(&a) == 1);
	memset(p, 0xaa, 256);
	unsigned char *q = arena_alloc(&a, 1);
	CHECK(arena_chunks(&a) == 2);
	CHECK(q < p || q >= p + 256);
	CHECK(p[255] == 0xaa);
	arena_free(&a);
}

/* Requests larger than a chunk get a dedicated chunk; the next small
 * allocation still works. */
static void test_large_alloc(void)
{
	arena a = {0};
	arena_init(&a, 128);

	arena_alloc(&a, 16);
	unsigned char *big = arena_alloc(&a, 10000);
	CHECK(aligned(big));
	memset(big, 1, 10000);
	unsigned char *small = arena_alloc(&a, 8);
	CHECK(small != NULL);
	CHECK(big[9999] == 1);
	arena_free(&a);
}

/* Memory is zero whether it is fresh, was written before a reset, or
 * straddles the two. */
static void test_zero_after_reset(void)
{
	arena a = {0};
	arena_init(&a, 1024);

	memset(arena_alloc(&a, 96), 0xaa, 96);
	arena_reset(&a);
	static const size_t sizes[] = {32, 200, 300};   /* written, both, fresh */
	for (int round = 0; round < 3; round++) {
		for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++) {
			unsigned char *p = arena_alloc(&a, sizes[i]);
			size_t set = 0;
			for (size_t k = 0; k < sizes[i]; k++)
				set += p[k] != 0;
			CHECK(set == 0);
			memset(p, 0xaa, sizes[i]);
		}
		CHECK(arena_chunks(&a) == 1);
		arena_reset(&a);
	}
	arena_free(&a);
}

/* reset keeps the chunks and reuses them without allocating new ones. */
static void test_reset_reuse(void)
{
	arena a = {0};
	arena_init(&a, 256);

	for (int i = 0; i < 100; i++)
		arena_alloc(&a, 64);
	size_t chunks = arena_chunks(&a);
	CHECK(chunks > 1);

	arena_reset(&a);
	CHECK(arena_used(&a) == 0);
	CHECK(arena_chunks(&a) == chunks);

	for (int i = 0; i < 100; i++) {
		unsigned char *p = arena_alloc(&a, 64);
		CHECK(p[0] == 0 && p[63] == 0);  /* zeroed again after reuse */
	}
	CHECK(arena_chunks(&a) == chunks);
	arena_free(&a);
}

static void test_default_and_strndup(void)
{
	arena a = {0};  /* zero-init is valid */
	char *s = arena_strndup(&a, "hello, world", 5);
	CHECK(strcmp(s, "hello") == 0);
	CHECK(arena_alloc(&a, 0) != NULL);
	arena_free(&a);
}

int main(void)
{
	test_growth_across_chunks();
	test_chunk_boundary();
	test_large_alloc();
	test_zero_after_reset();
	test_reset_reuse();
	test_default_and_strndup();
	return CHECK_DONE();
}
