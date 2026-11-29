/* bench/rp2040/uart.gyr in C: "Hello, world!\n" at 9600 baud on GPIO1,
 * the bit times from TIMER's alarm 0 (104 us), its flag polled; the string
 * sent by its length. */
#include "rp2350.h"

static void wait_bit(void)
{
	while (!(TIMER_INTR & 1)) {
	}
	TIMER_INTR = 1;
	TIMER_ALARM0 += 104;
}

static void send(uint8_t b)
{
	SIO_GPIO_OUT_CLR = 1u << 1;
	wait_bit();
	for (uint32_t i = 0; i < 8; i++) {
		if (b & 1)
			SIO_GPIO_OUT_SET = 1u << 1;
		else
			SIO_GPIO_OUT_CLR = 1u << 1;
		b >>= 1;
		wait_bit();
	}
	SIO_GPIO_OUT_SET = 1u << 1;
	wait_bit();
}

static const char msg[14] = "Hello, world!\n";

int main(void)
{
	banks_on();
	SIO_GPIO_OUT_CLR = 1u << 1;
	SIO_GPIO_OE_SET = 1u << 1;
	PADS_GPIO(1) = PAD_OUT;
	IO_BANK0_CTRL(1) = 5;
	SIO_GPIO_OUT_SET = 1u << 1;
	CLR(RESETS_RESET) = RESET_TIMER;
	while (!(RESETS_DONE & RESET_TIMER)) {
	}
	TIMER_ALARM0 = TIMER_TIMERAWL + 104;
	wait_bit();
	for (uint32_t i = 0; i < sizeof msg; i++)
		send((uint8_t)msg[i]);
	for (;;) {
	}
}
