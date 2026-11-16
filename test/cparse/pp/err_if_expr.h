// mote: cparse -E
// Malformed #if expressions: each is an error and its group is skipped.
// error@+1: division by zero in #if expression
#if 1 / 0
#endif
// error@+1: division by zero in #if expression
#if 1 % 0
#endif
// error@+1: expected ')' in #if expression
#if (1 + 2
#endif
// error@+1: #if without an expression
#if
#endif
// error@+1: unexpected token after #if expression
#if 1 2
#endif
// error@+1: #if expression ends where a value is expected
#if 1 +
#endif
// error@+1: unexpected operator in #if expression
#if * 2
#endif
// error@+1: not an integer constant in #if expression
#if 1.5
#endif
// error@+1: integer constant too large in #if expression
#if 99999999999999999999999
#endif
// error@+1: unexpected token in #if expression
#if "string"
#endif
// error@+1: function-like macro is not defined in #if expression
#if UNDEFINED(1)
#endif
// error@+1: expected ':' in #if expression
#if 1 ? 2
#endif
// error@+1: 'defined' needs a macro name
#if defined
#endif
// error@+1: 'defined' needs a macro name
#if defined(X
#endif
// error@+1: malformed character constant in #if expression
#if '' == 0
#endif
// error@+1: '__has_include' needs "FILE" or <FILE> in parentheses
#if __has_include(x)
#endif
// error@+1: #if expression nested deeper than CPARSE_MAX_DEPTH = 64
#if ((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((1))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))
#endif
done
