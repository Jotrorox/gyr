/* bench/rp2040/blink.gyr on the RP2350, in C: GPIO25 toggled every 500 ms. */
#include "rp2350.h"

int main(void)
{
	banks_on();
	SIO_GPIO_OUT_CLR = 1u << 25;
	SIO_GPIO_OE_SET = 1u << 25;
	PADS_GPIO(25) = PAD_OUT;
	IO_BANK0_CTRL(25) = 5;
	for (;;) {
		SIO_GPIO_OUT_XOR = 1u << 25;
		spin(MS(500));
	}
}
