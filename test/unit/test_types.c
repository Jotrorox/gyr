/* Types are interned: equal types are one pointer. Checked twice:
 *
 *   - directly, by interning keys built separately;
 *   - through the checker, where two type annotations written apart in
 *     a program must end up as the same struct type.
 *
 * Layout numbers are locked by the --layout golden cases in test/types;
 * a few are repeated here on types built by hand. */

#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE  /* mkdtemp on macOS */

#include "types.h"
#include "check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct type *mk(struct type k)
{
	return type_intern(&k);
}

static void test_intern(void)
{
	intern_table names;
	intern_init(&names);
	const char *u8 = intern_cstr(&names, "u8"), *u16 = intern_cstr(&names, "u16");

	struct type *a = mk((struct type){.kind = TY_INT, .bits = 8, .name = u8});
	struct type *b = mk((struct type){.kind = TY_INT, .bits = 8, .name = u8});
	struct type *w = mk((struct type){.kind = TY_INT, .bits = 16, .name = u16});
	CHECK(a == b);
	CHECK(a != w);

	struct type *arr1 = mk((struct type){.kind = TY_ARRAY, .a = a, .sub = ARR_FIXED, .len = 4});
	struct type *arr2 = mk((struct type){.kind = TY_ARRAY, .a = b, .sub = ARR_FIXED, .len = 4});
	struct type *arr3 = mk((struct type){.kind = TY_ARRAY, .a = a, .sub = ARR_CAP, .len = 4});
	struct type *arr4 = mk((struct type){.kind = TY_ARRAY, .a = a, .sub = ARR_FIXED, .len = 5});
	CHECK(arr1 == arr2);
	CHECK(arr1 != arr3);  /* [u8; 4] is not [u8; ..4] */
	CHECK(arr1 != arr4);

	struct type *el1[] = {a, w}, *el2[] = {b, w}, *el3[] = {w, a};
	struct type *t1 = mk((struct type){.kind = TY_TUPLE, .list = el1, .n = 2});
	struct type *t2 = mk((struct type){.kind = TY_TUPLE, .list = el2, .n = 2});
	struct type *t3 = mk((struct type){.kind = TY_TUPLE, .list = el3, .n = 2});
	CHECK(t1 == t2);  /* the key's list is copied, not kept */
	CHECK(t1 != t3);

	struct type *r1 = mk((struct type){.kind = TY_REF, .a = arr1, .sub = REF_MUT});
	struct type *r2 = mk((struct type){.kind = TY_REF, .a = arr2, .sub = REF_MUT});
	struct type *r3 = mk((struct type){.kind = TY_REF, .a = arr2});
	CHECK(r1 == r2);
	CHECK(r1 != r3);  /* &mut T is not &T */

	/* Layouts by hand: (u8, u16) pads to 4; [u8; ..4] is 1 + 4; a
	 * reference to an unsized array carries its length. */
	CHECK(type_layout(t1) == 0 && t1->size == 4 && t1->align == 2);
	CHECK(type_layout(arr3) == 0 && arr3->size == 5);
	struct type *slice = mk((struct type){.kind = TY_ARRAY, .a = a, .sub = ARR_FROZEN});
	struct type *sref = mk((struct type){.kind = TY_REF, .a = slice});
	CHECK(type_layout(sref) == 0 && sref->size == 2 * TARGET_PTR_SIZE);
	CHECK(type_layout(slice) == 0 && slice->varsize);
	struct type *g = mk((struct type){.kind = TY_ARRAY, .a = a, .sub = ARR_GROW});
	struct type *gr = mk((struct type){.kind = TY_REF, .a = g, .sub = REF_MUT});
	CHECK(type_layout(gr) == 0 && gr->size == TARGET_PTR_SIZE);

	types_reset();
	intern_free(&names);
}

/* Finds the type annotation of the first binding named `name`. */
static struct node *find_binding(struct node *x, const char *name)
{
	if (!x)
		return NULL;
	if (x->kind == N_BINDING && x->a && x->a->kind == N_IDENT && !strcmp(x->a->name, name))
		return x;
	struct node *kids[] = {x->a, x->b, x->c, x->d};
	for (int i = 0; i < 4; i++) {
		struct node *r = find_binding(kids[i], name);
		if (r)
			return r;
	}
	for (uint32_t i = 0; i < x->n; i++) {
		struct node *r = find_binding(x->list[i], name);
		if (r)
			return r;
	}
	return NULL;
}

static void test_checker_interns(void)
{
	const char *tmp = getenv("TMPDIR");
	char dir[200], path[256];
	snprintf(dir, sizeof dir, "%s/gyr_types_XXXXXX", tmp && *tmp ? tmp : "/tmp");
	if (!mkdtemp(dir)) {
		CHECK(!"mkdtemp failed");
		return;
	}
	snprintf(path, sizeof path, "%s/main.gyr", dir);
	FILE *f = fopen(path, "w");
	CHECK(f != NULL);
	if (!f)
		return;
	fputs("fn f() -> u8 {\n"
	      "    let a: [u8; 4] = [1, 2, 3, 4]\n"
	      "    let b: [u8; 2 + 2] = a\n"
	      "    let c: Option<&[u16]> = None\n"
	      "    let d: ?&[u16] = c\n"
	      "    a[0] +% b[1]\n"
	      "}\n", f);
	fclose(f);

	const char *files[] = {path};
	struct program p;
	int before = diag_error_count();
	CHECK(program_load(&p, files, 1, NULL) == 0);
	program_resolve(&p);
	CHECK(types_check(&p, 0, stdout) == 0);
	CHECK(diag_error_count() == before);

	struct node *root = p.mods[0]->files[0].root;
	struct node *a = find_binding(root, "a"), *b = find_binding(root, "b");
	struct node *c = find_binding(root, "c"), *d = find_binding(root, "d");
	CHECK(a && b && c && d);
	if (a && b && c && d) {
		CHECK(a->b->ty && a->b->ty == b->b->ty);  /* [u8; 4] and [u8; 2 + 2] */
		CHECK(c->b->ty && c->b->ty == d->b->ty);  /* Option<&[u16]> and ?&[u16] */
		CHECK(a->b->ty != c->b->ty);
	}
	types_reset();
	program_free(&p);
	unlink(path);
	rmdir(dir);
}

int main(void)
{
	test_intern();
	test_checker_interns();
	return CHECK_DONE();
}
