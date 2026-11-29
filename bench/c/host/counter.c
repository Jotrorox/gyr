/* bench/host/counter.gyr in C: 0x40 | (n & 0x1F) on stdout, 40 steps. */
#include "host.h"

static unsigned char program(void)
{
	unsigned n = 0;
	unsigned char port[1];
	for (unsigned char i = 0; i < 40; i++) {
		port[0] = (unsigned char)(0x40 | (n & 0x1F));
		sys_write(1, port, 1);
		n++;
	}
	return 0;
}
