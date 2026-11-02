#include "intern.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INTERN_INIT_CAP 256

/* Each interned string is stored as [uint32_t len][bytes][NUL]; the
 * returned pointer points at the bytes, so intern_len() is O(1). */

static uint32_t fnv1a(const char *s, size_t len)
{
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < len; i++) {
		h ^= (unsigned char)s[i];
		h *= 16777619u;
	}
	return h;
}

static struct intern_slot *slots_new(size_t cap)
{
	struct intern_slot *s = calloc(cap, sizeof *s);
	if (!s) {
		fputs("mote: out of memory\n", stderr);
		abort();
	}
	return s;
}

void intern_init(intern_table *t)
{
	t->cap = INTERN_INIT_CAP;
	t->count = 0;
	t->slots = slots_new(t->cap);
	arena_init(&t->strings, 0);
}

void intern_free(intern_table *t)
{
	free(t->slots);
	t->slots = NULL;
	t->cap = t->count = 0;
	arena_free(&t->strings);
}

static void grow(intern_table *t)
{
	size_t ncap = t->cap * 2;
	struct intern_slot *ns = slots_new(ncap);
	for (size_t i = 0; i < t->cap; i++) {
		struct intern_slot *s = &t->slots[i];
		if (!s->str)
			continue;
		size_t j = s->hash & (ncap - 1);
		while (ns[j].str)
			j = (j + 1) & (ncap - 1);
		ns[j] = *s;
	}
	free(t->slots);
	t->slots = ns;
	t->cap = ncap;
}

const char *intern(intern_table *t, const char *s, size_t len)
{
	if (!t->slots)
		intern_init(t);
	if (len > UINT32_MAX - 1) {
		fputs("mote: string too long to intern\n", stderr);
		abort();
	}

	uint32_t h = fnv1a(s, len);
	size_t mask = t->cap - 1;
	size_t i = h & mask;
	for (;;) {
		struct intern_slot *slot = &t->slots[i];
		if (!slot->str)
			break;
		if (slot->hash == h && slot->len == len && memcmp(slot->str, s, len) == 0)
			return slot->str;
		i = (i + 1) & mask;
	}

	/* Keep load factor <= 1/2. */
	if ((t->count + 1) * 2 > t->cap) {
		grow(t);
		mask = t->cap - 1;
		i = h & mask;
		while (t->slots[i].str)
			i = (i + 1) & mask;
	}

	uint32_t len32 = (uint32_t)len;
	char *mem = arena_alloc(&t->strings, sizeof len32 + len + 1);
	memcpy(mem, &len32, sizeof len32);
	char *str = mem + sizeof len32;
	memcpy(str, s, len);
	str[len] = '\0';

	t->slots[i] = (struct intern_slot){str, len32, h};
	t->count++;
	return str;
}

const char *intern_cstr(intern_table *t, const char *s)
{
	return intern(t, s, strlen(s));
}

size_t intern_len(const char *interned)
{
	uint32_t len;
	memcpy(&len, interned - sizeof len, sizeof len);
	return len;
}
