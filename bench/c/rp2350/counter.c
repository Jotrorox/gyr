/* bench/rp2040/counter.gyr on the RP2350, in C: a 5-bit counter on GPIO0..4 every 100 ms. */
#include "rp2350.h"

int main(void)
{
	banks_on();
	for (uint32_t n = 0; n < 5; n++) {
		PADS_GPIO(n) = PAD_OUT;
		IO_BANK0_CTRL(n) = 5;
	}
	SIO_GPIO_OE_SET = 0x1F;
	for (uint32_t n = 0;; n++) {
		SIO_GPIO_OUT = n & 0x1F;
		spin(MS(100));
	}
}
