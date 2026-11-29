/* A soft-UART hello at 9600 baud on PB1, bit times from Timer0 in CTC
 * mode (bench/uart.gyr). As the Gyr program does: output() drives PB1 low
 * before making it an output (std/hal/gpio); `TCCR0A.wgm0 = 2` and
 * `TCCR0B.cs0 = 1` write one field each, keep the register's other
 * read-write bits (COM0A/COM0B, WGM02) and write 0 to the reserved and
 * write-only ones (docs/manifest.md §8); the string is sent by its length
 * (14 bytes), not up to a terminating zero. */
#include <avr/io.h>
#include <avr/pgmspace.h>

static void wait_bit(void)
{
	while (!(TIFR & _BV(OCF0A))) {
	}
	TIFR = _BV(OCF0A);
}

static void send(uint8_t b)
{
	PORTB &= ~_BV(PB1);
	wait_bit();
	for (uint8_t i = 0; i < 8; i++) {
		if (b & 1)
			PORTB |= _BV(PB1);
		else
			PORTB &= ~_BV(PB1);
		b >>= 1;
		wait_bit();
	}
	PORTB |= _BV(PB1);
	wait_bit();
}

static const char msg[14] PROGMEM = "Hello, world!\n";

int main(void)
{
	PORTB &= ~_BV(PB1);
	DDRB |= _BV(PB1);
	PORTB |= _BV(PB1);
	TCCR0A = (TCCR0A & 0xF0) | _BV(WGM01);
	OCR0A = 103;
	TCCR0B = (TCCR0B & _BV(WGM02)) | _BV(CS00);
	wait_bit();
	for (uint8_t i = 0; i < sizeof msg; i++)
		send(pgm_read_byte(&msg[i]));
	for (;;) {
	}
}
