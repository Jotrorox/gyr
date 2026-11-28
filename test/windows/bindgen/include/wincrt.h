/* A few of the Universal CRT's functions as <string.h>, <stdlib.h>,
 * <ctype.h> and <math.h> declare them, read with Win64's C ABI
 * (docs/bindgen.md §3.1, docs/windows.md §2.1): long is 32 bits there,
 * so labs takes and gives an i32; size_t is 64 bits. */
#include <stddef.h>

size_t strlen(const unsigned char *s);
long labs(long v);
long long llabs(long long v);
double hypot(double x, double y);
double ldexp(double x, int e);
float fmaxf(float a, float b);
int toupper(int c);
