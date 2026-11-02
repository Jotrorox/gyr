#ifndef MOTE_INTERN_H
#define MOTE_INTERN_H

#include "arena.h"

#include <stddef.h>
#include <stdint.h>

/* String intern table (open addressing, linear probing). Interning equal
 * byte strings returns the same pointer, so downstream code compares names
 * with == instead of strcmp. Returned strings are NUL-terminated and stay
 * valid until intern_free(). */

struct intern_slot {
	const char *str;  /* NULL marks an empty slot */
	uint32_t len;
	uint32_t hash;
};

typedef struct intern_table {
	struct intern_slot *slots;
	size_t cap;    /* power of two */
	size_t count;
	arena strings;
} intern_table;

void intern_init(intern_table *t);
void intern_free(intern_table *t);

const char *intern(intern_table *t, const char *s, size_t len);
const char *intern_cstr(intern_table *t, const char *s);

/* Length of an interned string without strlen. */
size_t intern_len(const char *interned);

#endif
