/* A debounce loop (bench/debounce.gyr). As std/hal/gpio does: output()
 * drives PB0 low, then makes it an output; input(pullup) makes PB2 an
 * input, then turns its pull-up on. */
#include <avr/io.h>
#include <util/delay.h>

int main(void)
{
	PORTB &= ~_BV(PB0);
	DDRB |= _BV(PB0);
	DDRB &= ~_BV(PB2);
	PORTB |= _BV(PB2);
	for (;;) {
		if (!(PINB & _BV(PB2))) {
			_delay_ms(20);
			if (!(PINB & _BV(PB2))) {
				PINB = _BV(PB0);
				while (!(PINB & _BV(PB2))) {
				}
			}
		}
	}
}
