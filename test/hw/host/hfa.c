/* Structs by value across the AArch64 C ABI (docs/cabi.md §4.2): the
 * shapes the Metal backend hands objc_msgSend (CGSize, MTLClearColor,
 * MTLSize), each way. test/hw/host/run.sh builds it as libhfa.dylib with
 * the system's C compiler and test/hw/host/hfa calls it from Mote. */
#include <stdint.h>

typedef struct { double w, h; } Size2;            /* an HFA of 2 doubles: d0, d1 (CGSize) */
typedef struct { double r, g, b, a; } Color4;     /* an HFA of 4 doubles: d0..d3 (MTLClearColor) */
typedef struct { float x, y, z; } F3;             /* an HFA of 3 floats: s0..s2 */
typedef struct { uint64_t w, h, d; } Size3;       /* 24 bytes: by reference, returned through x8 (MTLSize) */
typedef struct { uint64_t a, b; } Pair;           /* 16 bytes: x registers (NSRange) */

double hfa_area(Size2 s) { return s.w * s.h; }

Size2 hfa_scale(Size2 s, double k)
{
	Size2 r = {s.w * k, s.h * k};
	return r;
}

Color4 hfa_mix(Color4 a, Color4 b, float t)
{
	Color4 r = {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t,
		    a.a + (b.a - a.a) * t};
	return r;
}

float hfa_dot3(F3 a, int32_t k, F3 b) { return (a.x * b.x + a.y * b.y + a.z * b.z) * (float)k; }

F3 hfa_cross(F3 a, F3 b)
{
	F3 r = {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
	return r;
}

uint64_t hfa_volume(Size3 s, Pair p) { return s.w * s.h * s.d + p.a * 1000 + p.b; }

Size3 hfa_grow(Size3 s, uint64_t by)
{
	Size3 r = {s.w + by, s.h + 2 * by, s.d + 3 * by};
	return r;
}

/* a and b fill v0..v7, so c and d go on the stack (AAPCS64 C.3) */
double hfa_spill(Color4 a, Color4 b, Size2 c, double d)
{
	return a.r + a.g + a.b + a.a + 10 * (b.r + b.g + b.b + b.a) + 100 * (c.w + c.h) + 1000 * d;
}

/* integers and floats interleaved: x0, d0 d1, x1, s2..s4 */
double hfa_mixed(int32_t i, Size2 s, int64_t j, F3 v) { return i + s.w - s.h + (double)j + v.x + v.y + v.z; }
