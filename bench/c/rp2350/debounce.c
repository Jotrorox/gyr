/* bench/rp2040/debounce.gyr in C: a button on GPIO2 (pulled up) toggles
 * GPIO25, debounced by 20 ms. */
#include "rp2350.h"

#define LOW(n) (!(SIO_GPIO_IN & 1u << (n)))

int main(void)
{
	banks_on();
	SIO_GPIO_OUT_CLR = 1u << 25;
	SIO_GPIO_OE_SET = 1u << 25;
	PADS_GPIO(25) = PAD_OUT;
	IO_BANK0_CTRL(25) = 5;
	SIO_GPIO_OE_CLR = 1u << 2;
	PADS_GPIO(2) = PAD_PULLUP;                      /* input, pulled up */
	IO_BANK0_CTRL(2) = 5;
	for (;;) {
		if (LOW(2)) {
			spin(MS(20));
			if (LOW(2)) {
				SIO_GPIO_OUT_XOR = 1u << 25;
				while (LOW(2)) {
				}
			}
		}
	}
}
