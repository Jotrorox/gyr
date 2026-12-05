/* Structs by value across the AArch64 C ABI (docs/cabi.md §4.2): the
 * shapes the Metal backend hands objc_msgSend (CGSize, MTLClearColor,
 * MTLSize), each way. test/hw/host/run.sh builds it as libhfa.dylib with
 * the system's C compiler and test/hw/host/hfa calls it from Gyr. */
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

/* The other way (docs/cabi.md §6): C calls Gyr's #[c_callback] fns with
 * the same shapes, as the Objective-C runtime calls a method std.win adds
 * (setFrameSize: takes a CGSize, firstRectForCharacterRange:actualRange:
 * returns an NSRect): the HFAs in v registers to the callback and back. */
double hfa_call_area(double (*f)(Size2), double w, double h)
{
	Size2 s = {w, h};
	return f(s);
}

Size2 hfa_call_scale(Size2 (*f)(Size2, double), double w, double h, double k)
{
	Size2 s = {w, h};
	return f(s, k);
}

Color4 hfa_call_mix(Color4 (*f)(Color4, Color4, float))
{
	Color4 a = {0, 1, 2, 3}, b = {4, 5, 6, 7};
	return f(a, b, 0.5f);
}

F3 hfa_call_cross(F3 (*f)(F3, int32_t, F3))
{
	F3 a = {1, 0, 0}, b = {0, 1, 0};
	return f(a, 3, b);
}

double hfa_call_spill(double (*f)(Color4, Color4, Size2, double))
{
	Color4 a = {1, 1, 1, 1}, b = {2, 2, 2, 2};
	Size2 c = {3, 4};
	return f(a, b, c, 5);
}

double hfa_call_mixed(double (*f)(int32_t, Size2, int64_t, F3))
{
	Size2 s = {1.5, 0.5};
	F3 v = {0.25, 0.25, 0.5};
	return f(7, s, -3, v);
}

/* Scalars past the registers, which Darwin packs on the stack, each at
 * its own size and alignment (a BOOL one byte, a short two, a float four:
 * NSEvent's keyEventWith… puts a BOOL and a keyCode there): after eight
 * integers in x0..x7 and eight doubles in d0..d7, b at sp+0, h +2, c +4,
 * w +8, f +12, g +16, q +24, z +32. The bits of the arguments that are
 * not as the caller passed them; 0 when all are. */
#include <stdbool.h>

typedef uint32_t (*packed_fn)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,
			      double, double, double, double, double, double, double, double,
			      int8_t, int16_t, uint8_t, int32_t, float, float, int64_t, bool);

uint32_t hfa_packed(int64_t a0, int64_t a1, int64_t a2, int64_t a3, int64_t a4, int64_t a5, int64_t a6, int64_t a7,
		    double d0, double d1, double d2, double d3, double d4, double d5, double d6, double d7,
		    int8_t b, int16_t h, uint8_t c, int32_t w, float f, float g, int64_t q, bool z)
{
	uint32_t bad = 0;
	bad |= (a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 != 36) << 0;
	bad |= (d0 + d1 + d2 + d3 + d4 + d5 + d6 + d7 != 4.0) << 1;
	bad |= (b != -3) << 2;
	bad |= (h != -300) << 3;
	bad |= (c != 200) << 4;
	bad |= (w != -70000) << 5;
	bad |= (f != 1.5f) << 6;
	bad |= (g != -2.25f) << 7;
	bad |= (q != 123456789012LL) << 8;
	bad |= (z != true) << 9;
	return bad;
}

uint32_t hfa_call_packed(packed_fn f)
{
	return f(1, 2, 3, 4, 5, 6, 7, 8, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5,
		 -3, -300, 200, -70000, 1.5f, -2.25f, 123456789012LL, true);
}
