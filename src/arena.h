#ifndef MOTE_ARENA_H
#define MOTE_ARENA_H

#include <stddef.h>

/* Chunked bump allocator. Allocations are never freed individually; the
 * whole arena is rewound with arena_reset() or released with arena_free().
 * Pointers stay valid until then (chunks never move). */

#define ARENA_DEFAULT_CHUNK (64 * 1024)

struct arena_chunk;

typedef struct arena {
	struct arena_chunk *first;
	struct arena_chunk *cur;
	size_t chunk_size;  /* payload size for new chunks; 0 means default */
} arena;

/* A zero-initialized arena is ready to use with the default chunk size. */
void arena_init(arena *a, size_t chunk_size);

/* Returns zeroed, max_align_t-aligned memory. Never returns NULL (aborts on
 * out-of-memory). Requests larger than the chunk size get their own chunk. */
void *arena_alloc(arena *a, size_t size);

/* Copies n bytes of s and NUL-terminates the copy. */
char *arena_strndup(arena *a, const char *s, size_t n);

/* Rewinds the arena; keeps chunks for reuse. All prior pointers are dead. */
void arena_reset(arena *a);

/* Releases all memory. The arena is reusable afterwards. */
void arena_free(arena *a);

/* Bytes handed out since the last reset (for tests and statistics). */
size_t arena_used(const arena *a);
/* Number of chunks currently owned. */
size_t arena_chunks(const arena *a);

#endif
