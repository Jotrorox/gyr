/* Placeholder lexer for M0. It exists so the golden runner and the
 * diagnostic format have something real to lock down; M1 replaces it with
 * the language's actual token set. */

#include "diag.h"
#include "driver.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static int is_ident_start(int c) { return isalpha(c) || c == '_'; }
static int is_ident_char(int c) { return isalnum(c) || c == '_'; }

static void print_tok(uint32_t file, const char *kind, uint32_t start, uint32_t end)
{
	const struct source_file *f = diag_file(file);
	uint32_t line, col;
	diag_line_col(file, start, &line, &col);
	printf("%u:%u %s", line, col, kind);
	if (end > start)
		printf(" %.*s", (int)(end - start), f->text + start);
	putchar('\n');
}

static void lex_file(uint32_t file)
{
	const struct source_file *f = diag_file(file);
	const char *s = f->text;
	uint32_t n = f->len, i = 0;

	while (i < n) {
		unsigned char c = (unsigned char)s[i];
		uint32_t start = i;

		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			i++;
		} else if (c == '/' && i + 1 < n && s[i + 1] == '/') {
			while (i < n && s[i] != '\n')
				i++;
		} else if (is_ident_start(c)) {
			while (i < n && is_ident_char((unsigned char)s[i]))
				i++;
			print_tok(file, "ident", start, i);
		} else if (isdigit(c)) {
			while (i < n && is_ident_char((unsigned char)s[i]))
				i++;
			print_tok(file, "int", start, i);
		} else if (strchr("(){}[];:,.=+-*/%<>!&|^~", c)) {
			i++;
			print_tok(file, "punct", start, i);
		} else {
			i++;
			span sp = {file, start, i};
			if (c >= 0x20 && c < 0x7f)
				error_at(sp, "unexpected character '%c'", c);
			else
				error_at(sp, "unexpected byte 0x%02x", c);
		}
	}
	print_tok(file, "eof", n, n);
}

int cmd_lex(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("lex: no input files");
		return EXIT_USAGE;
	}
	for (int k = 0; k < o->ninputs; k++) {
		int file = diag_load_file(o->inputs[k]);
		if (file < 0)
			return EXIT_USAGE;
		lex_file((uint32_t)file);
	}
	fflush(stdout);
	diag_summary();
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}
