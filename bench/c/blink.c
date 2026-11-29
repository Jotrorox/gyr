/* Blink: PB0 toggles every 500 ms (bench/blink.gyr). gpio.pin(PB0).output()
 * drives the pin low before making it an output (std/hal/gpio), so this
 * does too; toggle() is one write of the pin's bit to PINB. */
#include <avr/io.h>
#include <util/delay.h>

int main(void)
{
	PORTB &= ~_BV(PB0);
	DDRB |= _BV(PB0);
	for (;;) {
		PINB = _BV(PB0);
		_delay_ms(500);
	}
}
