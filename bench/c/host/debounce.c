/* bench/host/debounce.gyr in C: samples from stdin, the LED on stdout. */
#include "host.h"

/* the next sample: 1 pressed, 0 released, 2 at the end of stdin */
static unsigned char sample(int in)
{
	unsigned char b[1] = {0};
	long n = sys_read(in, b, 1);
	if (n <= 0)
		return 2;
	return b[0] == '0' ? 1 : 0;
}

static unsigned char program(void)
{
	int on = 0;
	unsigned char s = sample(0);
	while (s != 2) {
		if (s == 1) {
			s = sample(0);
			if (s == 1) {
				on = !on;
				sys_write(1, on ? "1" : "0", 1);
				while (s == 1)
					s = sample(0);
			}
		} else {
			s = sample(0);
		}
	}
	return 0;
}
