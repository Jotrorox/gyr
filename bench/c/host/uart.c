/* bench/host/uart.gyr in C: "Hello, world!\n" framed 8N1, a byte a bit. */
#include "host.h"

static void line(int tx, int high)
{
	sys_write(tx, high ? "1" : "0", 1);
}

static void send(int tx, unsigned char b)
{
	line(tx, 0);
	unsigned char x = b;
	for (unsigned char i = 0; i < 8; i++) {
		line(tx, (x & 1) != 0);
		x >>= 1;
	}
	line(tx, 1);
}

static unsigned char program(void)
{
	static const char msg[] = "Hello, world!\n";
	line(1, 1);
	for (unsigned char i = 0; i < sizeof msg - 1; i++)
		send(1, (unsigned char)msg[i]);
	return 0;
}
