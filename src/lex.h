#ifndef GYR_LEX_H
#define GYR_LEX_H

#include "arena.h"
#include "diag.h"

#include <stdint.h>

/* Token kinds. X(NAME, spelling): NAME is what `gyr lex` prints, spelling
 * is the source text for fixed tokens and a description for the others,
 * for use in "expected ..." messages. */
#define TOK_VALUE_KINDS(X)                 \
	X(EOF, "end of file")              \
	X(NEWLINE, "end of line")          \
	X(IDENT, "identifier")             \
	X(RESERVED, "reserved keyword")    \
	X(ERROR, "invalid character")      \
	X(INT, "integer literal")          \
	X(DECIMAL, "decimal literal")      \
	X(STRING, "string literal")        \
	X(BYTE, "byte literal")            \
	X(BYTES, "byte string literal")

/* Keywords. Contextual words (clock, wait, uniform, storage, compute,
 * vertex, fragment, the layout names c/wire/gpu/packed/bits, memory spaces
 * such as flash and mapped, never, it) stay identifiers: the doc uses
 * several of them as ordinary values, and the parser knows where they
 * mean something. */
#define TOK_KEYWORDS(X)                                                      \
	X(KW_AFFINE, "affine") X(KW_AS, "as") X(KW_ASM, "asm")                \
	X(KW_ASYNC, "async") X(KW_AWAIT, "await") X(KW_BREAK, "break")        \
	X(KW_COMPTIME, "comptime") X(KW_CONST, "const")                       \
	X(KW_CONTINUE, "continue") X(KW_CORE, "core") X(KW_ELSE, "else")      \
	X(KW_ENUM, "enum") X(KW_EXTERN, "extern") X(KW_FALSE, "false")        \
	X(KW_FN, "fn") X(KW_FOR, "for") X(KW_FROM, "from") X(KW_IF, "if")     \
	X(KW_IN, "in") X(KW_LET, "let") X(KW_LOOP, "loop")                    \
	X(KW_MATCH, "match") X(KW_MUT, "mut") X(KW_PROGRAM, "program")        \
	X(KW_PUB, "pub") X(KW_RETURN, "return") X(KW_SELECT, "select")        \
	X(KW_SELF, "self") X(KW_SHADER, "shader") X(KW_SHARED, "shared")      \
	X(KW_SPAWN, "spawn") X(KW_STATIC, "static") X(KW_STRUCT, "struct")    \
	X(KW_TRAIT, "trait") X(KW_TRUE, "true") X(KW_TYPE, "type")            \
	X(KW_UNDEFINED, "undefined") X(KW_USE, "use") X(KW_VAR, "var")        \
	X(KW_WHILE, "while")

/* Reserved by the 1.0 freeze so a 2.x can add them without an edition.
 * They lex as RESERVED and are reported immediately. */
#define TOK_RESERVED_WORDS(X)                                                \
	X("defer") X("dyn") X("impl") X("mesh") X("move") X("raygen")         \
	X("union") X("unsafe") X("where") X("yield")

/* Operators and punctuation, longest first: the scanner takes the first
 * entry that matches, which is the longest match. Consequences the parser
 * handles: `>>`, `>=`, `>>=` and `>..` close a generic argument list
 * when one is open (`Foo<Bar<u8>>`, `Pool<T>..`), and `x?&y` is `?&`. */
#define TOK_OPERATORS(X)                                                     \
	X(GROW_SHRINK, ">..<")                                                \
	X(GROW, ">..")                                                        \
	X(PLUS_WRAP_EQ, "+%=") X(MINUS_WRAP_EQ, "-%=") X(STAR_WRAP_EQ, "*%=") \
	X(SHL_EQ, "<<=") X(SHR_EQ, ">>=")                                     \
	X(DOTDOT, "..") X(ARROW, "->") X(FAT_ARROW, "=>")                     \
	X(EQ_EQ, "==") X(BANG_EQ, "!=") X(LT_EQ, "<=") X(GT_EQ, ">=")         \
	X(AND_AND, "&&") X(OR_OR, "||") X(SHL, "<<") X(SHR, ">>")             \
	X(PLUS_EQ, "+=") X(MINUS_EQ, "-=") X(STAR_EQ, "*=")                   \
	X(SLASH_EQ, "/=") X(PERCENT_EQ, "%=")                                 \
	X(AMP_EQ, "&=") X(PIPE_EQ, "|=") X(CARET_EQ, "^=")                    \
	X(PLUS_WRAP, "+%") X(MINUS_WRAP, "-%") X(STAR_WRAP, "*%")             \
	X(PLUS_TRY, "+?") X(MINUS_TRY, "-?") X(STAR_TRY, "*?")                \
	X(AMP_LT, "&<") X(QUESTION_AMP, "?&")                                 \
	X(PLUS, "+") X(MINUS, "-") X(STAR, "*") X(SLASH, "/")                 \
	X(PERCENT, "%") X(EQ, "=") X(LT, "<") X(GT, ">") X(BANG, "!")         \
	X(AMP, "&") X(PIPE, "|") X(CARET, "^") X(TILDE, "~")                  \
	X(QUESTION, "?") X(DOT, ".") X(COMMA, ",") X(COLON, ":")              \
	X(SEMI, ";") X(AT, "@") X(HASH, "#")                                  \
	X(LPAREN, "(") X(RPAREN, ")") X(LBRACKET, "[") X(RBRACKET, "]")       \
	X(LBRACE, "{") X(RBRACE, "}")

enum tok_kind {
#define X(name, spelling) TOK_##name,
	TOK_VALUE_KINDS(X)
	TOK_KEYWORDS(X)
	TOK_OPERATORS(X)
#undef X
	TOK__COUNT
};

struct token {
	enum tok_kind kind;
	span sp;
	uint64_t value;  /* INT: the literal's value; BYTE: the byte */
};

/* Tokenizes a whole registered file into the arena. Errors are reported
 * through diag and scanning continues; a malformed literal still yields its
 * token, a stray character an ERROR token. The result always ends with
 * TOK_EOF and lives as long as the arena. */
struct token *lex(arena *a, uint32_t file, uint32_t *ntokens);

/* Decode a checked string or byte literal, returning its full byte length
 * and writing at most cap bytes. Pass NULL and 0 to measure only. */
uint32_t lex_unescape(span sp, uint8_t *out, uint32_t cap);

/* "KW_FN", "PLUS_WRAP", ... */
const char *tok_name(enum tok_kind k);
/* "fn", "+%", "identifier", ... */
const char *tok_spelling(enum tok_kind k);

#endif
