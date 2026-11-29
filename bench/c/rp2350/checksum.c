/* bench/rp2040/checksum.gyr on the RP2350, in C: the sums of a 32-byte table in flash, the
 * result on GPIO0..5. */
#include "rp2350.h"

static const uint8_t data[32] = {
	0x4d, 0x6f, 0x74, 0x65, 0x20, 0x6f, 0x6e, 0x20, 0x61, 0x6e, 0x20, 0x41, 0x54, 0x74, 0x69, 0x6e,
	0x79, 0x38, 0x35, 0x3a, 0x20, 0x6f, 0x6e, 0x65, 0x20, 0x63, 0x68, 0x65, 0x63, 0x6b, 0x73, 0x75,
};

int main(void)
{
	uint8_t a = 0, b = 0;
	for (uint32_t i = 0; i < sizeof data; i++) {
		a = (uint8_t)(a + data[i]);
		b = (uint8_t)(b + a);
	}
	banks_on();
	for (uint32_t n = 0; n < 6; n++) {
		PADS_GPIO(n) = PAD_OUT;
		IO_BANK0_CTRL(n) = 5;
	}
	SIO_GPIO_OE_SET = 0x3F;
	SIO_GPIO_OUT = (uint32_t)((a ^ b) & 0x3F);
	for (;;) {
	}
}
