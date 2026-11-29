/* bench/rp2040/blink.gyr in C: GPIO25 toggled every 500 ms. */
#include "rp2040.h"

int main(void)
{
	banks_on();
	SIO_GPIO_OUT_CLR = 1u << 25;
	SIO_GPIO_OE_SET = 1u << 25;
	IO_BANK0_CTRL(25) = 5;
	for (;;) {
		SIO_GPIO_OUT_XOR = 1u << 25;
		spin(MS(500));
	}
}
