#include "check.h"
#include "intern.h"

#include <stdio.h>
#include <string.h>

static void test_identity(void)
{
	intern_table t;
	intern_init(&t);

	char buf[] = "counter";
	const char *a = intern_cstr(&t, "counter");
	const char *b = intern_cstr(&t, buf);      /* different storage */
	const char *c = intern(&t, "counters", 7); /* not NUL-terminated at 7 */
	CHECK(a == b);
	CHECK(a == c);
	CHECK(a != buf);
	CHECK(strcmp(a, "counter") == 0);
	CHECK(intern_len(a) == 7);

	const char *d = intern_cstr(&t, "Counter");
	CHECK(d != a);

	const char *e = intern(&t, "", 0);
	CHECK(e == intern_cstr(&t, ""));
	CHECK(intern_len(e) == 0);
	CHECK(e != a);

	/* Prefixes and embedded NULs are distinct strings. */
	CHECK(intern(&t, "count", 5) != a);
	CHECK(intern(&t, "a\0b", 3) != intern(&t, "a", 1));
	CHECK(intern(&t, "a\0b", 3) == intern(&t, "a\0b", 3));

	intern_free(&t);
}

/* Pointers stay stable while the table grows many times. */
static void test_growth_stability(void)
{
	intern_table t;
	intern_init(&t);

	enum { N = 20000 };
	static const char *first[N];
	char name[32];
	for (int i = 0; i < N; i++) {
		snprintf(name, sizeof name, "sym_%d", i);
		first[i] = intern_cstr(&t, name);
	}
	CHECK(t.count == N);
	for (int i = 0; i < N; i++) {
		snprintf(name, sizeof name, "sym_%d", i);
		CHECK(intern_cstr(&t, name) == first[i]);
		CHECK(strcmp(first[i], name) == 0);
	}
	CHECK(t.count == N);  /* re-interning added nothing */
	intern_free(&t);
}

int main(void)
{
	test_identity();
	test_growth_stability();
	return CHECK_DONE();
}
