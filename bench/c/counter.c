/* A counter on a port (bench/counter.gyr). */
#include <avr/io.h>
#include <util/delay.h>

int main(void)
{
	DDRB = 0x1F;
	uint8_t n = 0;
	for (;;) {
		PORTB = n & 0x1F;
		n++;
		_delay_ms(100);
	}
}
