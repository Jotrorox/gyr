#include "check.h"
#include "diag.h"
#include "lex.h"

#include <stdlib.h>
#include <string.h>

static arena tokens;  /* every test's tokens; released at exit */

static struct token *lex_str(const char *src, uint32_t *n)
{
	return lex(&tokens, diag_add_file("t.gyr", src, strlen(src)), n);
}

static void test_kinds(const char *src, const enum tok_kind *want, uint32_t nwant)
{
	uint32_t n;
	struct token *t = lex_str(src, &n);
	CHECK(n == nwant);
	for (uint32_t i = 0; i < n && i < nwant; i++) {
		if (t[i].kind != want[i])
			fprintf(stderr, "  %s: token %u is %s, want %s\n", src, i,
				tok_name(t[i].kind), tok_name(want[i]));
		CHECK(t[i].kind == want[i]);
	}
}

static void test_values(void)
{
	uint32_t n;
	struct token *t = lex_str("0xFF_00 0b1010_0101 18446744073709551615 b'\\n' b'\\xff'", &n);
	CHECK(n == 6);
	CHECK(t[0].value == 0xff00);
	CHECK(t[1].value == 0xa5);
	CHECK(t[2].value == UINT64_MAX);
	CHECK(t[3].value == '\n');
	CHECK(t[4].value == 0xff);
	CHECK(diag_error_count() == 0);
}

static void test_shapes(void)
{
	/* Units and ranges keep the integer; a field index is never a decimal. */
	test_kinds("500.ms()", (enum tok_kind[]){TOK_INT, TOK_DOT, TOK_IDENT, TOK_LPAREN,
			TOK_RPAREN, TOK_EOF}, 6);
	test_kinds("3.3.v", (enum tok_kind[]){TOK_DECIMAL, TOK_DOT, TOK_IDENT, TOK_EOF}, 4);
	test_kinds("0..n", (enum tok_kind[]){TOK_INT, TOK_DOTDOT, TOK_IDENT, TOK_EOF}, 4);
	test_kinds("t.0.1", (enum tok_kind[]){TOK_IDENT, TOK_DOT, TOK_INT, TOK_DOT, TOK_INT,
			TOK_EOF}, 6);
	/* Longest match. */
	test_kinds("x +%= >..< >.. +? ?&", (enum tok_kind[]){TOK_IDENT, TOK_PLUS_WRAP_EQ,
			TOK_GROW_SHRINK, TOK_GROW, TOK_PLUS_TRY, TOK_QUESTION_AMP, TOK_EOF}, 7);
	/* Words and operators sharing a first byte, including an exact
	 * keyword prefix and the final one-byte operator at EOF. */
	test_kinds("as asm assert async async2 >>= >> >= >..< >.. >",
		   (enum tok_kind[]){TOK_KW_AS, TOK_KW_ASM, TOK_IDENT, TOK_KW_ASYNC, TOK_IDENT,
				   TOK_SHR_EQ, TOK_SHR, TOK_GT_EQ, TOK_GROW_SHRINK, TOK_GROW,
				   TOK_GT, TOK_EOF}, 12);
	/* Blank and comment-only lines collapse; none before the first token. */
	test_kinds("\n\n// c\na\n\n  // c\n\nb", (enum tok_kind[]){TOK_IDENT, TOK_NEWLINE,
			TOK_IDENT, TOK_EOF}, 4);
	test_kinds("b bx b'x' b\"x\"", (enum tok_kind[]){TOK_IDENT, TOK_IDENT, TOK_BYTE,
			TOK_BYTES, TOK_EOF}, 5);
	CHECK(diag_error_count() == 0);
}

/* The golden file must contain every token kind. */
static void test_golden_covers_all_kinds(const char *path)
{
	int file = diag_load_file(path);
	CHECK(file >= 0);
	if (file < 0)
		return;
	uint32_t n;
	struct token *t = lex(&tokens, (uint32_t)file, &n);
	int seen[TOK__COUNT] = {0};
	for (uint32_t i = 0; i < n; i++)
		seen[t[i].kind] = 1;
	for (int k = 0; k < TOK__COUNT; k++) {
		if (!seen[k])
			fprintf(stderr, "  %s has no %s token\n", path, tok_name((enum tok_kind)k));
		CHECK(seen[k]);
	}
}

int main(int argc, char **argv)
{
	test_values();
	test_shapes();
	if (argc > 1)
		test_golden_covers_all_kinds(argv[1]);
	arena_free(&tokens);
	return CHECK_DONE();
}
