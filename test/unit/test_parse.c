/* Parser round trip. For every .gyr file under the given directory that is
 * not a syntax error case (a lex, parse or fmt test with "// error@"
 * annotations):
 *
 *     parse -> dump1, print1
 *     parse(print1) -> dump2, print2
 *
 * and require no errors, dump1 == dump2 (the printed form means the same
 * tree) and print1 == print2 (printing is stable). Plus a few direct checks
 * of shapes the round trip alone cannot catch, because a wrong tree
 * round-trips just as well as a right one.
 *
 * usage: test_parse DIR */

#define _XOPEN_SOURCE 700

#include "ast.h"
#include "check.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct parsed {
	arena a;
	intern_table names;
	struct node *root;
	struct token *toks;
};

static int parse_text(struct parsed *ps, const char *name, const char *src, size_t len)
{
	int before = diag_error_count();
	uint32_t file = diag_add_file(name, src, len), n;
	memset(ps, 0, sizeof *ps);
	intern_init(&ps->names);
	ps->toks = lex(&ps->a, file, &n);
	ps->root = parse_file(&ps->a, &ps->names, file, ps->toks, n);
	return diag_error_count() == before;
}

static void parsed_free(struct parsed *ps)
{
	intern_free(&ps->names);
	arena_free(&ps->a);
}

static char *read_all(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	size_t cap = 4096, n = 0;
	char *s = malloc(cap);
	size_t got;
	while (s && (got = fread(s + n, 1, cap - n - 1, f)) > 0) {
		n += got;
		if (n + 1 == cap)
			s = realloc(s, cap *= 2);
	}
	fclose(f);
	if (s)
		s[n] = '\0';
	*len = n;
	return s;
}

static int roundtrips, syntax_cases;

static void roundtrip(const char *path)
{
	size_t len;
	char *src = read_all(path, &len);
	CHECK(src != NULL);
	if (!src)
		return;
	/* A syntax error case is a lex, parse or fmt test with error
	 * annotations; every other file, semantic error cases included, must
	 * parse cleanly and round-trip. */
	if (strstr(src, "// error@") &&
	    (!strncmp(src, "// gyr: lex", 11) || !strncmp(src, "// gyr: parse", 13) ||
	     !strncmp(src, "// gyr: fmt", 11))) {
		syntax_cases++;
		free(src);
		return;
	}

	struct parsed p1, p2;
	int ok1 = parse_text(&p1, path, src, len);
	if (!ok1)
		fprintf(stderr, "  %s: does not parse\n", path);
	CHECK(ok1);
	size_t n1, d1;
	char *print1 = ast_print(&p1.a, p1.root, &n1);
	char *dump1 = ast_dump(&p1.a, p1.root, &d1);

	int ok2 = parse_text(&p2, "printed.gyr", print1, n1);
	if (!ok2)
		fprintf(stderr, "  %s: printed form does not parse:\n%s\n", path, print1);
	CHECK(ok2);
	size_t n2, d2;
	char *print2 = ast_print(&p2.a, p2.root, &n2);
	char *dump2 = ast_dump(&p2.a, p2.root, &d2);

	int same_tree = d1 == d2 && memcmp(dump1, dump2, d1) == 0;
	int stable = n1 == n2 && memcmp(print1, print2, n1) == 0;
	if (ok1 && ok2 && !same_tree)
		fprintf(stderr, "  %s: tree changed by printing\n--- before\n%s--- after\n%s",
			path, dump1, dump2);
	if (ok1 && ok2 && !stable)
		fprintf(stderr, "  %s: second print differs\n--- first\n%s--- second\n%s",
			path, print1, print2);
	CHECK(same_tree);
	CHECK(stable);
	roundtrips++;

	/* gyr fmt's layout (docs/tools.md §4) means the same tree too; a
	 * file with a comment it cannot place is left out. */
	size_t nf;
	span lost;
	uint32_t nlost, ntok = 0;
	while (p1.toks[ntok].kind != TOK_EOF)
		ntok++;
	char *formatted = ast_format(&p1.a, p1.root, p1.toks, ntok + 1, &nf, &lost, &nlost);
	if (!nlost) {
		struct parsed p3;
		int ok3 = parse_text(&p3, "formatted.gyr", formatted, nf);
		size_t d3;
		char *dump3 = ok3 ? ast_dump(&p3.a, p3.root, &d3) : NULL;
		int same = ok3 && d3 == d1 && memcmp(dump1, dump3, d1) == 0;
		if (!same)
			fprintf(stderr, "  %s: formatting changed the tree:\n%s\n", path, formatted);
		CHECK(same);
		parsed_free(&p3);
	}

	parsed_free(&p1);
	parsed_free(&p2);
	free(src);
}

static void walk(const char *dir)
{
	DIR *d = opendir(dir);
	CHECK(d != NULL);
	if (!d)
		return;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.')
			continue;
		size_t n = strlen(e->d_name);
		char *path = malloc(strlen(dir) + n + 2);
		sprintf(path, "%s/%s", dir, e->d_name);
		struct stat st;
		if (stat(path, &st) == 0 && S_ISDIR(st.st_mode))
			walk(path);
		else if (n > 4 && strcmp(e->d_name + n - 4, ".gyr") == 0)
			roundtrip(path);
		free(path);
	}
	closedir(d);
}

/* The body of `fn f() { <stmt> }` as printed from its dump, compact. The
 * statement is indented, as in a block: a fn at column 0 is a module item. */
static char *stmt_dump(const char *stmt)
{
	char src[512];
	snprintf(src, sizeof src, "fn f() {\n    %s\n}\n", stmt);
	struct parsed ps;
	if (!parse_text(&ps, "t.gyr", src, strlen(src))) {
		parsed_free(&ps);
		return NULL;
	}
	const struct node *body = ps.root->list[0]->c;
	size_t len;
	char *t = ast_dump(&ps.a, body->list[0], &len);
	char *d = malloc(len + 1);
	memcpy(d, t, len + 1);
	parsed_free(&ps);
	/* Squeeze whitespace so expectations fit on one line. */
	char *w = d;
	for (char *r = d; *r; r++) {
		if (*r == '\n')
			continue;
		if (*r == ' ' && (w == d || w[-1] == ' '))
			continue;
		*w++ = *r;
	}
	if (w > d && w[-1] == ' ')
		w--;
	*w = '\0';
	return d;
}

static void expect_shape(const char *stmt, const char *want)
{
	char *got = stmt_dump(stmt);
	int ok = got && strcmp(got, want) == 0;
	if (!ok)
		fprintf(stderr, "  %s\n    got:  %s\n    want: %s\n", stmt, got ? got : "(error)", want);
	CHECK(ok);
	free(got);
}

static void test_shapes(void)
{
	/* Precedence: bitwise above comparison, as above +, * above +. */
	expect_shape("x & 1 == 0",
		"(binary EQ_EQ lhs: (binary AMP lhs: (ident x) rhs: (int 1)) rhs: (int 0))");
	expect_shape("a + b * c as u8",
		"(binary PLUS lhs: (ident a) rhs: (binary STAR lhs: (ident b) "
		"rhs: (cast expr: (ident c) type: (ident u8))))");
	expect_shape("-a.b()?",
		"(unary MINUS operand: (try expr: (call callee: (member b expr: (ident a)))))");
	/* await f()? is (await f())?; spawn applies to the first call. */
	expect_shape("await f()?",
		"(try expr: (unary KW_AWAIT operand: (call callee: (ident f))))");
	expect_shape("spawn f(x).or_else { it.close() }",
		"(call noparen callee: (member or_else expr: (spawn call: (call callee: (ident f) "
		"(ident x)))) trailing: (trailing body: (block (call callee: (member close "
		"expr: (ident it))))))");
	/* A line ending in an operator continues; one ending in a value does not. */
	expect_shape("let a = 1 +\n    2",
		"(binding KW_LET pattern: (ident a) init: (binary PLUS lhs: (int 1) rhs: (int 2)))");
	/* Generic call versus comparison. */
	expect_shape("let j = qget<Job>()",
		"(binding KW_LET pattern: (ident j) init: (call callee: (inst base: (ident qget) "
		"(ident Job))))");
	expect_shape("if a < b { c }",
		"(if cond: (binary LT lhs: (ident a) rhs: (ident b)) then: (block (ident c)))");
	/* Struct literal versus trailing block. */
	expect_shape("let n = Node { key: k }",
		"(binding KW_LET pattern: (ident n) init: (struct_lit type: (ident Node) "
		"(field_init key value: (ident k))))");
	expect_shape("sort(xs) { a, b => a > b }",
		"(call callee: (ident sort) trailing: (trailing body: (block (binary GT lhs: "
		"(ident a) rhs: (ident b))) (ident a) (ident b)) (ident xs))");
	/* >> closes two generic lists. */
	expect_shape("let w: Watch<Option<u8>> = w",
		"(binding KW_LET pattern: (ident w) type: (inst base: (ident Watch) (inst base: "
		"(ident Option) (ident u8))) init: (ident w))");
	expect_shape("let r: ?&<u8 in pool> Node = r",
		"(binding KW_LET pattern: (ident r) type: (ref_type opt target: (ident Node) "
		"width: (ident u8) pool: (ident pool)) init: (ident r))");
	expect_shape("let s: &mut flash [u8; >..] = s",
		"(binding KW_LET pattern: (ident s) type: (ref_type mut target: (array_type "
		"GROW elem: (ident u8)) space: (ident flash)) init: (ident s))");
	/* A fn literal and a local fn (docs/concept.md, function values). */
	expect_shape("let f = fn(x: u8) -> u8 { x }",
		"(binding KW_LET pattern: (ident f) init: (trailing KW_FN body: (block (ident x)) "
		"ret: (ident u8) (param x type: (ident u8))))");
	expect_shape("fn g(x: u8) { h(x) }",
		"(binding KW_FN pattern: (ident g) init: (trailing KW_FN body: (block (call "
		"callee: (ident h) (ident x))) (param x type: (ident u8))))");
	expect_shape("sort(xs, fn(a: u8, b: u8) -> bool { a > b })",
		"(call callee: (ident sort) (ident xs) (trailing KW_FN body: (block (binary GT "
		"lhs: (ident a) rhs: (ident b))) ret: (ident bool) (param a type: (ident u8)) "
		"(param b type: (ident u8))))");
	CHECK(diag_error_count() == 0);
}

int main(int argc, char **argv)
{
	test_shapes();
	if (argc > 1) {
		walk(argv[1]);
		if (roundtrips == 0)
			fprintf(stderr, "  no .gyr files round-tripped under %s\n", argv[1]);
		CHECK(roundtrips > 0);
		printf("%d files round-tripped, %d syntax error cases skipped\n", roundtrips, syntax_cases);
	}
	return CHECK_DONE();
}
