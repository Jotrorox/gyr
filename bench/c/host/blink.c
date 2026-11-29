/* bench/host/blink.gyr in C: the LED a byte on stdout, toggled eight times. */
#include "host.h"

static unsigned char program(void)
{
	int on = 0;
	for (unsigned char i = 0; i < 8; i++) {
		on = !on;
		sys_write(1, on ? "1" : "0", 1);
	}
	return 0;
}
