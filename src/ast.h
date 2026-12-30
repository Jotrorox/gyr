#ifndef GYR_AST_H
#define GYR_AST_H

#include "arena.h"
#include "diag.h"
#include "intern.h"
#include "lex.h"

#include <stddef.h>
#include <stdint.h>

/* Syntax tree. Every node is one struct node in an arena: a kind, a span,
 * up to four child slots (a..d), an attribute list, and one list of
 * children. X(NAME, "dump name", slot names a..d) documents what each slot
 * holds; NULL marks a slot the kind does not use. The list holds:
 *
 *   FILE items · USE_TREE path segments · USE_GROUP trees · FN params ·
 *   GENERICS generics · STRUCT/VARIANT/TY_BITS fields · ENUM variants ·
 *   REG access entries (FIELD nodes whose type slot is the access kind) ·
 *   TRAIT items · PROGRAM header lines · BLOCK statements · TRAILING parameters · MATCH arms ·
 *   SELECT arms · TUPLE/ARRAY/TY_TUPLE elements · STRUCT_LIT fields ·
 *   CALL arguments · INST/TY_FN type arguments · ATTR arguments ·
 *   EXTERN the functions of an extern "C" { } block (docs/cabi.md §1): the
 *   block is an item of the file, and after it the file holds a copy of
 *   each function as the other passes read it (FN with NF_EXTERN, op
 *   TOK_KW_EXTERN, the block's attributes before its own), which the
 *   printer leaves out
 *
 * A function literal, fn(x: T) -> R { body } (docs/concept.md, function
 * values), is a TRAILING with op TOK_KW_FN: its list holds PARAM nodes, b
 * its result type (NULL: ()). A local fn, `fn name(x: T) -> R { body }`
 * in a block, is a BINDING with op TOK_KW_FN whose pattern is the name
 * and whose value is that literal.
 *
 * A #[reflect] fn's body moves from c to d when the program is checked: only
 * its copies, one for each type it is called with, have code (reflect.h).
 *
 * Types reuse IDENT, MEMBER, INST and CALL for names, generic arguments and
 * type functions (Pool(Node, 64)); patterns reuse the expression kinds. */
#define NODE_KINDS(X)                                                        \
	X(ERROR, "error", NULL, NULL, NULL, NULL)                             \
	X(FILE, "file", NULL, NULL, NULL, NULL)                               \
	X(ATTR, "attr", NULL, NULL, NULL, NULL)                               \
	X(USE, "use", "tree", NULL, NULL, NULL)                               \
	X(USE_TREE, "use_tree", "group", NULL, NULL, NULL)                    \
	X(USE_GROUP, "use_group", NULL, NULL, NULL, NULL)                     \
	X(FN, "fn", "generics", "ret", "body", "template")                    \
	X(PARAM, "param", "type", "default", NULL, NULL)                           \
	X(GENERICS, "generics", NULL, NULL, NULL, NULL)                       \
	X(GENERIC, "generic", "bound", NULL, NULL, NULL)                      \
	X(BINDING, "binding", "pattern", "type", "init", "space")             \
	X(STRUCT, "struct", "generics", "layout", NULL, NULL)                 \
	X(FIELD, "field", "type", NULL, NULL, NULL)                           \
	X(ENUM, "enum", "generics", NULL, NULL, NULL)                         \
	X(VARIANT, "variant", "value", NULL, NULL, NULL)                      \
	X(TYPE_ALIAS, "type_alias", "generics", "type", NULL, NULL)           \
	X(TRAIT, "trait", "generics", NULL, NULL, NULL)                       \
	X(REG, "reg", "addr", "type", "access", NULL)                         \
	X(OPAQUE, "opaque", NULL, NULL, NULL, NULL)                           \
	X(PROGRAM, "program", NULL, NULL, NULL, NULL)                         \
	X(PROG_CLOCK, "prog_clock", "freq", NULL, NULL, NULL)                 \
	X(PROG_PINS, "prog_pins", "count", NULL, NULL, NULL)                  \
	X(PROG_STREAM, "prog_stream", "type", "shift", "bits", NULL)          \
	X(PROG_FLAG, "prog_flag", NULL, NULL, NULL, NULL)                     \
	X(SHADER, "shader", NULL, NULL, NULL, NULL)                           \
	X(SH_BIND, "sh_bind", "type", NULL, NULL, NULL)                       \
	X(SH_STAGE, "sh_stage", "ret", "workgroup", NULL, NULL)               \
	X(BLOCK, "block", NULL, NULL, NULL, NULL)                             \
	X(TRAILING, "trailing", "body", "ret", NULL, NULL)                    \
	X(ASSIGN, "assign", "target", "value", NULL, NULL)                    \
	X(RETURN, "return", "value", "from", NULL, NULL)                      \
	X(BREAK, "break", "value", NULL, NULL, NULL)                          \
	X(CONTINUE, "continue", NULL, NULL, NULL, NULL)                       \
	X(IF, "if", "cond", "then", "else", NULL)                             \
	X(LET_COND, "let_cond", "pattern", "value", NULL, NULL)               \
	X(WHILE, "while", "cond", "body", NULL, NULL)                         \
	X(FOR, "for", "pattern", "iter", "body", NULL)                        \
	X(LOOP, "loop", "body", NULL, NULL, NULL)                             \
	X(MATCH, "match", "subject", NULL, NULL, NULL)                        \
	X(ARM, "arm", "pattern", "guard", "body", NULL)                       \
	X(SELECT, "select", NULL, NULL, NULL, NULL)                           \
	X(SELECT_ARM, "select_arm", "pattern", "future", "body", NULL)        \
	X(IDENT, "ident", NULL, NULL, NULL, NULL)                             \
	X(INT, "int", NULL, NULL, NULL, NULL)                                 \
	X(DECIMAL, "decimal", NULL, NULL, NULL, NULL)                         \
	X(STRING, "string", NULL, NULL, NULL, NULL)                           \
	X(BYTE, "byte", NULL, NULL, NULL, NULL)                               \
	X(BYTES, "bytes", NULL, NULL, NULL, NULL)                             \
	X(BOOL, "bool", NULL, NULL, NULL, NULL)                               \
	X(UNDEFINED, "undefined", NULL, NULL, NULL, NULL)                     \
	X(SELF, "self", NULL, NULL, NULL, NULL)                               \
	X(PAREN, "paren", "expr", NULL, NULL, NULL)                           \
	X(TUPLE, "tuple", NULL, NULL, NULL, NULL)                             \
	X(ARRAY, "array", NULL, NULL, NULL, NULL)                             \
	X(ARRAY_REPEAT, "array_repeat", "value", "count", NULL, NULL)         \
	X(STRUCT_LIT, "struct_lit", "type", NULL, NULL, NULL)                 \
	X(FIELD_INIT, "field_init", "value", NULL, NULL, NULL)                \
	X(BINARY, "binary", "lhs", "rhs", NULL, NULL)                         \
	X(UNARY, "unary", "operand", NULL, NULL, NULL)                        \
	X(SPAWN, "spawn", "call", NULL, NULL, NULL)                           \
	X(CAST, "cast", "expr", "type", NULL, NULL)                           \
	X(RANGE, "range", "lo", "hi", NULL, NULL)                             \
	X(TRY, "try", "expr", NULL, NULL, NULL)                               \
	X(CALL, "call", "callee", "trailing", NULL, NULL)                     \
	X(NAMED_ARG, "named_arg", "value", NULL, NULL, NULL)                  \
	X(INDEX, "index", "expr", "index", NULL, NULL)                        \
	X(MEMBER, "member", "expr", NULL, NULL, NULL)                         \
	X(INST, "inst", "base", NULL, NULL, NULL)                             \
	X(REST, "rest", "base", NULL, NULL, NULL)                             \
	X(TY_ARRAY, "array_type", "elem", "len", NULL, NULL)                  \
	X(TY_REF, "ref_type", "target", "space", "width", "pool")             \
	X(TY_OPT, "opt_type", "inner", NULL, NULL, NULL)                      \
	X(TY_TUPLE, "tuple_type", NULL, NULL, NULL, NULL)                     \
	X(TY_FN, "fn_type", "ret", NULL, NULL, NULL)                          \
	X(TY_BITS, "bits_type", "base", NULL, NULL, NULL)                     \
	X(TY_SHARED, "shared_type", "inner", NULL, NULL, NULL)                \
	X(TY_VARMODE, "varmode_type", "inner", NULL, NULL, NULL)                \
	X(TY_PTR, "ptr_type", "target", NULL, NULL, NULL)                     \
	X(EXTERN, "extern", NULL, NULL, NULL, NULL)

enum node_kind {
#define X(name, dump, a, b, c, d) N_##name,
	NODE_KINDS(X)
#undef X
	N__COUNT
};

/* Flags. Which kinds carry which is noted beside each. */
#define NODE_FLAGS(X)                                                        \
	X(PUB, "pub")             /* items, fields */                       \
	X(ASYNC, "async")         /* FN, TY_FN (async fn(): docs/threads.md §5) */ \
	X(EXTERN, "extern")       /* FN; aux holds the ABI string if any */ \
	X(VAR, "var")             /* PARAM, BINDING (static var) */         \
	X(SHARED, "shared")       /* BINDING (static shared) */             \
	X(AFFINE, "affine")       /* STRUCT */                              \
	X(MUT, "mut")             /* TY_REF, TY_PTR, UNARY &mut, PARAM &mut self */ \
	X(OPT, "opt")             /* TY_REF ?& */                           \
	X(SELF, "self")           /* PARAM self, &self, &mut self */        \
	X(REF, "ref")             /* PARAM &self */                         \
	X(AT, "at")               /* FIELD_INIT @name */                    \
	X(POSTFIX, "postfix")     /* UNARY .await */                        \
	X(NOPAREN, "noparen")     /* CALL x.f { } with no argument list */  \
	X(RECORD, "record")       /* VARIANT { fields } */                  \
	X(TUPLE, "tuple")         /* VARIANT (types) */                     \
	X(IMPLICIT, "implicit")   /* IDENT: the `it` of a block written     \
				   * without parameters (the resolver's) */

enum {
#define X(name, s) NF_BIT_##name,
	NODE_FLAGS(X)
#undef X
};
enum {
#define X(name, s) NF_##name = 1u << NF_BIT_##name,
	NODE_FLAGS(X)
#undef X
};

/* TY_ARRAY.op names the family member by the token that spells it:
 * 0 is [T], TOK_SEMI [T; N], TOK_DOTDOT [T; ..N], TOK_GROW [T; >..],
 * TOK_GROW_SHRINK [T; >..<]. */

struct cval;

struct node {
	uint16_t kind;
	uint16_t flags;
	uint16_t op;        /* token kind: operator, keyword or sub-kind */
	uint8_t moved;      /* affine.c: this IDENT consumes its binding */
	span sp;
	span aux;           /* FN, EXTERN: extern ABI string; OPAQUE, PROGRAM, SHADER: the name token;
			     * SH_BIND, SH_STAGE: the binding or stage word (docs/shader.md §2);
			     * PROG_PINS, PROG_STREAM: the direction word (in, out,
			     * inout) — docs/program.md §2 */
	span nsp;           /* span of name where it is declared (items, fields,
			     * variants, params, generics, field patterns, ATTR) */
	const char *name;   /* interned; NULL if the kind has none */
	const struct token *toks;  /* OPAQUE, PROGRAM, SHADER, SH_STAGE: the braced
				    * body, braces included (a PROGRAM's header
				    * lines too, a SHADER's bindings and stages) */
	uint32_t ntoks;
	uint32_t syntax_index; /* module.c: 1-based position in a pristine syntax snapshot */
	struct node *a, *b, *c, *d;
	struct node *attrs; /* items, FIELD, VARIANT: list of ATTR, or NULL */
	struct node **list;
	uint32_t n;
	/* Set by the resolver (resolve.h) on IDENT nodes that name something
	 * and on MEMBER nodes that select an item of a module; NULL elsewhere. */
	struct decl *decl;
	/* Set by the type checker (types.h) on expressions, patterns and
	 * type expressions it has checked; NULL elsewhere. */
	struct type *ty;
	/* Set by the comptime interpreter (comptime.h) on `comptime`
	 * expressions in function bodies; NULL elsewhere. */
	struct cval *val;
};

/* Parses a token stream (from lex()) into a FILE node allocated in a.
 * Identifiers are interned in names. Syntax errors are reported through
 * diag; the parser recovers at the next statement or list element, so one
 * mistake yields one error. The tree is complete only if no error was
 * reported. The token array may be modified: a `>>` that closes two
 * generic argument lists is split in place. */
struct node *parse_file(arena *a, intern_table *names, uint32_t file,
			struct token *toks, uint32_t ntoks);

/* Pretty-prints the tree as Gyr source. Comments are not kept; the
 * output parses back to an equal tree. Returns a NUL-terminated string in
 * the arena. */
char *ast_print(arena *a, const struct node *root, size_t *len);

/* gyr fmt (docs/tools.md §4): the printer in the source's layout. toks is
 * the token array root was parsed from. The comments are kept; *nlost
 * counts those it found no place for (the first at *lost). */
char *ast_format(arena *a, const struct node *root, const struct token *toks, uint32_t ntoks,
		 size_t *len, span *lost, uint32_t *nlost);

/* S-expression dump without spans, for comparing trees and for
 * `gyr parse --ast`. Returns a NUL-terminated string in the arena. */
char *ast_dump(arena *a, const struct node *root, size_t *len);

const char *node_kind_name(enum node_kind k);

/* The range a `for` counts over, under its (r).rev() and (r).step_by(k)
 * adapters (docs/concept.md, key syntax rules): the N_RANGE node, or NULL
 * when it is no range. The values are lo plus offsets 0 ..= hi - 1 - lo,
 * taken k apart from one end: *anchor_hi when the steps are counted from
 * hi - 1 (a step_by after an odd number of revs), else from lo; *down
 * when they are visited from the top. *step is the step expression, NULL
 * for 1; a second step_by is the checker's error (*nstep counts them). */
struct node *for_range(struct node *it, int *down, int *anchor_hi, struct node **step,
		       int *nstep);

#endif
