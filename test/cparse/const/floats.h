// mote: cparse
// A macro that is one floating constant (C11 6.4.4.2), with a sign or in
// parentheses, is recorded with its spelling; arithmetic on them is not
// done.
#define PI 3.14159
#define PI_F 3.14159f
#define HALF .5
#define WHOLE 2.
#define EXP 1e10
#define EXP_NEG 1.5e-3
#define EXP_PLUS 2E+4F
#define LONG_D 1.0L
#define HEX_FLOAT 0x1.8p3
#define NEG -2.5
#define PAREN (9.81)
#define PAREN_NEG (-0.5f)
#define FLOAT_EXPR (1.0 / 3.0)
#define FLOAT_CAST ((float)1)
#define INT_TIMES_FLOAT (2 * 1.5)
