// mote: cparse -E
// #if (C11 6.10.1): arithmetic in intmax_t and uintmax_t, an identifier
// that is no macro is 0, the operand not evaluated may divide by zero.
#define FOUR 4
#if 1 + 2 * 3 == 7 && (1 + 2) * 3 == 9
precedence
#endif
#if -1 < 0
signed_compare
#endif
#if -1 < 0u
#error -1 is converted to uintmax_t and is the largest value
#else
unsigned_compare
#endif
#if 0xFFFFFFFFFFFFFFFF > 0 && 18446744073709551615u == -1
uintmax
#endif
#if (1 << 4) == 16 && (256 >> FOUR) == 16 && (-16 >> 2) == -4
shifts
#endif
#if (7 / 2 == 3) && (-7 / 2 == -3) && (7 % 3 == 1) && (-7 % 3 == -1)
division
#endif
#if (5 & 3) == 1 && (5 | 3) == 7 && (5 ^ 3) == 6 && ~0 == -1 && !0 == 1 && !5 == 0
bits
#endif
#if 0 ? 1 : 2 ? 3 : 4
ternary
#endif
#if 1 || (1 / 0)
short_or
#endif
#if 0 && (1 / 0)
#else
short_and
#endif
#if 1 ? 2 : (1 / 0)
short_ternary
#endif
#if UNDEFINED_NAME == 0 && !defined(UNDEFINED_NAME) && defined FOUR && defined(FOUR)
identifiers
#endif
#if 'a' == 97 && '\n' == 10 && '\0' == 0 && '\x41' == 65 && '\101' == 65
characters
#endif
#if 0x10 == 16 && 010 == 8 && 0b101 == 5 && 10L == 10 && 10UL == 10 && 10ull == 10
literals
#endif
#if FOUR > 3
macro
#elif FOUR > 2
#error the first group was taken
#else
#error the first group was taken
#endif
#if 0
#elif 0
#elif 1
elif_chain
#elif 1
#error an earlier group was taken
#endif
