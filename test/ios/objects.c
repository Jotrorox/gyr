/* Compile against the Gyr-generated header. A mismatch must fail even
 * with no Apple SDK on this host. */
#include "objects.h"

size_t host_slices(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f,
		   uint32_t g, const uint8_t *bytes, size_t n, uint8_t extra)
{
	return a + b + c + d + e + f + g == 28 && n == 5 && bytes[0] == 'h' ? n + extra : 0;
}

float host_triples(float a, float b, float c, float d, float e, float f, float g,
		   float h, float i, Triple m, float j)
{
	return a + b + c + d + e + f + g + h == 36 ? i + m.y + j : 0;
}

int main(void)
{
	if (code(1, 1) != 78 + 'e' || code(2, 3) != 79 + 'r' || code(0, 4) != 80 + 'a')
		return 1;
	if (scale(3, 0.25f) != 3.75)
		return 2;
	if (slices(1, 2, 3, 4, 5, 6, 7, (const uint8_t *)"hello", 5, 3) != 8 || call_slices() != 8)
		return 3;
	Triple m = {10, 11, 12};
	if (triples(1, 2, 3, 4, 5, 6, 7, 8, 9, m, 13) != 33 || call_triples() != 33)
		return 4;
	if (change_pixel(0, 7) || change_pixel(8388616, 42) ||
	    change_pixel(0, 0) != 7 || change_pixel(8388616, 0) != 49)
		return 5;
	/* Exercise both initial resolution and the cached pointer. */
	if (dispatch_sum(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12) != 78 ||
	    dispatch_sum(1, 2, 3, 4, 5, 6, 7, 8, -9, -10, -11, -12) != -6)
		return 6;
	return 0;
}
