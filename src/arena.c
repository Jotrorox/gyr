#include "arena.h"

#include <stdalign.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ALIGN alignof(max_align_t)

/* Under AddressSanitizer, unused chunk space is poisoned and every
 * allocation is followed by a poisoned redzone, so reading past the end of
 * an arena object (the source text, a token array) is reported like a heap
 * overflow instead of silently landing in the neighbouring object. */
#if defined(__SANITIZE_ADDRESS__)
#define ARENA_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ARENA_ASAN 1
#endif
#endif

#ifdef ARENA_ASAN
#include <sanitizer/asan_interface.h>
#define REDZONE ALIGN
#else
#define ASAN_POISON_MEMORY_REGION(p, n) ((void)(p), (void)(n))
#define ASAN_UNPOISON_MEMORY_REGION(p, n) ((void)(p), (void)(n))
#define REDZONE 0
#endif

struct arena_chunk {
	struct arena_chunk *next;
	size_t cap;
	size_t used;
	size_t dirty;   /* data[dirty..cap) is still zero, as calloc gave it */
	alignas(max_align_t) unsigned char data[];
};

static size_t align_up(size_t n)
{
	return (n + (ALIGN - 1)) & ~(ALIGN - 1);
}

static struct arena_chunk *chunk_new(size_t cap)
{
	if (cap > SIZE_MAX - sizeof(struct arena_chunk)) {
		fputs("gyr: out of memory\n", stderr);
		abort();
	}
	struct arena_chunk *c = calloc(1, sizeof *c + cap);
	if (!c) {
		fputs("gyr: out of memory\n", stderr);
		abort();
	}
	c->next = NULL;
	c->cap = cap;
	c->used = c->dirty = 0;
	ASAN_POISON_MEMORY_REGION(c->data, cap);
	return c;
}

void arena_init(arena *a, size_t chunk_size)
{
	a->first = a->cur = NULL;
	a->chunk_size = chunk_size;
}

void *arena_alloc(arena *a, size_t size)
{
	size_t chunk = a->chunk_size ? align_up(a->chunk_size) : ARENA_DEFAULT_CHUNK;
	if (size == 0)
		size = 1;
	size_t req = size;
	if (size > SIZE_MAX - ALIGN - REDZONE) {
		fputs("gyr: out of memory\n", stderr);
		abort();
	}
	size = align_up(size) + REDZONE;

	struct arena_chunk *c = a->cur;
	if (c && c->cap - c->used < size) {
		/* Reuse retained chunks (after a reset) that are big enough;
		 * chunks too small for this request stay idle until the next
		 * reset. */
		struct arena_chunk *prev = c;
		for (c = c->next; c && c->cap < size; c = c->next)
			prev = c;
		if (!c) {
			c = chunk_new(size > chunk ? size : chunk);
			c->next = prev->next;
			prev->next = c;
		}
		a->cur = c;
	} else if (!c) {
		c = chunk_new(size > chunk ? size : chunk);
		a->first = a->cur = c;
	}

	size_t at = c->used;
	void *p = c->data + at;
	c->used += size;
	ASAN_UNPOISON_MEMORY_REGION(p, req);
	/* Only what an allocation before arena_reset wrote needs clearing. */
	if (at < c->dirty)
		memset(p, 0, req < c->dirty - at ? req : c->dirty - at);
	if (c->used > c->dirty)
		c->dirty = c->used;
	return p;
}

char *arena_strndup(arena *a, const char *s, size_t n)
{
	char *p = arena_alloc(a, n + 1);
	memcpy(p, s, n);
	p[n] = '\0';
	return p;
}

void arena_reset(arena *a)
{
	for (struct arena_chunk *c = a->first; c; c = c->next) {
		c->used = 0;
		ASAN_POISON_MEMORY_REGION(c->data, c->cap);
	}
	a->cur = a->first;
}

void arena_free(arena *a)
{
	struct arena_chunk *c = a->first;
	while (c) {
		struct arena_chunk *next = c->next;
		ASAN_UNPOISON_MEMORY_REGION(c->data, c->cap);
		free(c);
		c = next;
	}
	a->first = a->cur = NULL;
}

size_t arena_used(const arena *a)
{
	size_t n = 0;
	for (const struct arena_chunk *c = a->first; c; c = c->next)
		n += c->used;
	return n;
}

size_t arena_chunks(const arena *a)
{
	size_t n = 0;
	for (const struct arena_chunk *c = a->first; c; c = c->next)
		n++;
	return n;
}
