// mote: cparse
// Integer constants and their types (C11 6.4.4.1p5): the first type of
// the constant's list its value fits; a decimal one without suffix is
// never unsigned, an octal or hexadecimal one may be.
#define DEC 42
#define DEC_MAX_INT 2147483647
#define DEC_OVER_INT 2147483648
#define DEC_BIG 9223372036854775807
#define HEX 0x2A
#define HEX_MAX_INT 0x7FFFFFFF
#define HEX_OVER_INT 0x80000000
#define HEX_MAX_UINT 0xFFFFFFFF
#define HEX_OVER_UINT 0x100000000
#define HEX_MAX_LLONG 0x7FFFFFFFFFFFFFFF
#define HEX_OVER_LLONG 0x8000000000000000
#define HEX_MAX 0xFFFFFFFFFFFFFFFF
#define OCT 052
#define OCT_ZERO 0
#define OCT_OVER_INT 020000000000
#define BIN 0b101010
#define SUFFIX_U 42u
#define SUFFIX_L 42L
#define SUFFIX_UL 42UL
#define SUFFIX_LU 42lu
#define SUFFIX_LL 42LL
#define SUFFIX_ULL 42ULL
#define SUFFIX_LLU 42llu
#define SUFFIX_U_BIG 4294967296u
#define SUFFIX_L_BIG 4294967296L
#define SUFFIX_L_HEX 0xFFFFFFFFL
#define PAREN (42)
#define PARENS (((42)))
#define NEGATIVE -42
#define NEGATIVE_PAREN (-42)
#define INT_MIN_LIKE (-2147483647 - 1)
#define NEG_OVER -2147483648
#define NEG_UNSIGNED -1U
#define UPPER_HEX 0XABCDEF
