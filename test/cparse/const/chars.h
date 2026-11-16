// mote: cparse
// Character constants have type int (C11 6.4.4.4p10); a plain char's
// value is sign-extended where char is signed, as it is without a target.
#define CH_A 'A'
#define CH_ZERO '0'
#define CH_NUL '\0'
#define CH_NL '\n'
#define CH_TAB '\t'
#define CH_QUOTE '\''
#define CH_DQUOTE '"'
#define CH_BACKSLASH '\\'
#define CH_HEX '\x41'
#define CH_OCT '\101'
#define CH_HIGH '\xff'
#define CH_HIGH_OCT '\377'
#define CH_ARITH ('a' - 'A')
#define CH_DIGIT ('7' - '0')
#define CH_WIDE L'A'
#define CH_WIDE_HIGH L'\xff'
#define CH_MULTI 'ab'
