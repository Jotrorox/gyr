// mote: cparse
// What a macro has to be to become a constant: object-like, defined at
// the end, and an integer constant expression, strings or a float once
// expanded. Everything else is listed as skipped with the reason; a
// macro that expands to nothing (a guard, a flag) is neither.
#ifndef NOT_CONSTANT_H
#define NOT_CONSTANT_H
#define FLAG
#define FUNCTION_LIKE(x) ((x) + 1)
#define NO_PARAMS() 5
#define USES_FUNCTION_LIKE FUNCTION_LIKE(2)
#define KEYWORD unsigned int
#define ATTRIBUTE __attribute__((packed))
#define IDENTIFIER some_variable
#define CALL some_function(1, 2)
#define INITIALIZER { 1, 2, 3 }
#define STATEMENT do { } while (0)
#define STRING_AND_INT "a" 1
#define TWO_INTS 1 2
#define UNBALANCED (1 + 2
#define DIV_ZERO (1 / 0)
#define TOO_BIG 99999999999999999999999999
#define BAD_SUFFIX 12abc
#define BAD_CHAR ''
#define COMPOUND ((struct point){1, 2})
#define SIZEOF_EXPR sizeof(1 + 2)
#define SIZEOF_INCOMPLETE sizeof(struct never_defined)
#define ASSIGN x = 5
#define COMMA (1, 2)
#define PARTIAL_CALL FUNCTION_LIKE(
#define UNDEFINED_LATER 5
#undef UNDEFINED_LATER
#define REDEFINED 1
#undef REDEFINED
#define REDEFINED 2
#define EMPTY_AFTER_EXPANSION FLAG
#define DEFINES_TYPE sizeof(struct made_here { int a; })
#define OFFSET_BAD __builtin_offsetof(struct never_defined, x)
#endif
