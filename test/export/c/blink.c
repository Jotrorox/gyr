/* A C program that calls the Mote CRC of test/export/crc.mt through its
 * archive and generated header (docs/export.md §8). Built once by
 * build.sh with arm-none-eabi-gcc for each part (the objects and the
 * linked image are committed), and by test/export/run.sh with mote link
 * against a fresh archive; run on the simulator, and on a board by
 * test/hw/export.sh. The results go to RESULTS (an address no linker
 * places anything at) for the simulator's `expect mem`, and to GPIO25
 * (the Pico's LED): three slow blinks when every result is right, then
 * the trap hook blinks fast for ever. With RV32 (an RV32 test part,
 * docs/export.md §7, built with clang by build.sh) there is no LED: the
 * results only, at 0x20000400 below the stack, which the part's 2 KB of
 * SRAM holds. */
#include <stdint.h>

#include "crc.h"

#define REG(a) (*(volatile uint32_t *)(a))

#ifdef RV32
#define RESULTS ((volatile uint32_t *)0x20000400u)
#else
#define RESULTS ((volatile uint32_t *)0x20030000u)
#endif

#ifdef RV32
#elif defined(RP2350)
#define RESETS_CLR 0x40023000u     /* RESETS_RESET's atomic clear alias */
#define RESETS_DONE 0x40020008u
#define RESET_BITS ((1u << 6) | (1u << 9))   /* io_bank0, pads_bank0 */
#define GPIO25_CTRL 0x400280CCu
#define PAD25 0x40038068u
#define SIO_OUT_XOR 0xD0000028u
#define SIO_OE_SET 0xD0000038u
#else
#define RESETS_CLR 0x4000F000u
#define RESETS_DONE 0x4000C008u
#define RESET_BITS ((1u << 5) | (1u << 8))
#define GPIO25_CTRL 0x400140CCu
#define SIO_OUT_XOR 0xD000001Cu
#define SIO_OE_SET 0xD0000024u
#endif

static const uint8_t check[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};

static void wait(uint32_t n)
{
	for (volatile uint32_t i = 0; i < n; i++)
		;
}

static void led_init(void)
{
#ifndef RV32
	REG(RESETS_CLR) = RESET_BITS;
	while ((REG(RESETS_DONE) & RESET_BITS) != RESET_BITS)
		;
#ifdef RP2350
	REG(PAD25) &= ~(1u << 8);  /* the pad's isolation off */
#endif
	REG(GPIO25_CTRL) = 5;      /* FUNCSEL: SIO */
	REG(SIO_OE_SET) = 1u << 25;
#endif
}

static void blink(uint32_t times, uint32_t delay)
{
	for (uint32_t k = 0; k < 2 * times; k++) {
#ifndef RV32
		REG(SIO_OUT_XOR) = 1u << 25;
#endif
		wait(delay);
	}
}

/* The library's trap hook (docs/export.md §5): this definition wins over
 * its weak one. pc is the address of the failed check, inside mote_div. */
void mote_trap(uint32_t code, uint32_t pc)
{
	RESULTS[8] = code;
	RESULTS[9] = pc - ((uint32_t)&mote_div & ~1u) < 64u;
	for (;;)
		blink(1, 500);
}

int main(void)
{
	RESULTS[0] = mote_crc32(check, sizeof check);   /* 0xCBF43926 */
	RESULTS[1] = mote_crc32(check, 0);              /* 0 */
	RESULTS[2] = mote_crc32_calls();                /* 2 */
	RESULTS[3] = mote_crc32_last();                 /* 0 */
	RESULTS[4] = mote_add8(200, 100);               /* 44 */
	Pair p = mote_split(0x12345678u);
	RESULTS[5] = p.lo;                              /* 0x5678 */
	RESULTS[6] = p.hi;                              /* 0x1234 */
	int ok = RESULTS[0] == 0xCBF43926u && RESULTS[1] == 0 && RESULTS[2] == 2 && RESULTS[3] == 0 &&
		 RESULTS[4] == 44 && RESULTS[5] == 0x5678 && RESULTS[6] == 0x1234;
	RESULTS[7] = ok ? 0x600D : 0xBAD;
	led_init();
	blink(ok ? 3 : 1, 2000);
	return (int)mote_div(1, (uint32_t)RESULTS[3]);  /* 1 / 0: the trap hook, code 2 */
}
