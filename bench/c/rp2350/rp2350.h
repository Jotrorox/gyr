/* What the five RP2350 bench programs share (bench/size.sh's RP2350
 * column), as bench/c/rp2040/rp2040.h for the RP2040: the registers they
 * use, the clock sequence Gyr's startup runs
 * (std/hal/devices/rp2350/manifest.gyr's clock_init, store for store), the
 * vector table Gyr's image has (the initial MSP, the reset, NMI and
 * HardFault, nothing bound) and after it the IMAGE_DEF block the boot ROM
 * needs (docs/thumb.md §2.1), and a reset handler that calls clock_init
 * and main. Bare metal, no pico-sdk, no C library: built with
 * arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -Os -ffreestanding -nostdlib
 * and bench/c/rp2350/rp2350.ld. */
#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define SET(a) REG((a) + 0x2000)    /* the atomic aliases (datasheet §2.1.3) */
#define CLR(a) REG((a) + 0x3000)

#define RESETS_RESET 0x40020000u
#define RESETS_DONE REG(0x40020008u)
#define CLK_REF_CTRL REG(0x40010030u)
#define CLK_REF_SELECTED REG(0x40010038u)
#define CLK_SYS_CTRL REG(0x4001003Cu)
#define CLK_SYS_SELECTED REG(0x40010044u)
#define CLK_PERI_CTRL REG(0x40010048u)
#define XOSC_CTRL REG(0x40048000u)
#define XOSC_STATUS REG(0x40048004u)
#define XOSC_STARTUP REG(0x4004800Cu)
#define PLL_CS REG(0x40050000u)
#define PLL_PWR REG(0x40050004u)
#define PLL_FBDIV REG(0x40050008u)
#define PLL_PRIM REG(0x4005000Cu)
#define TICKS_PROC0_CTRL REG(0x40108000u)
#define TICKS_PROC0_CYCLES REG(0x40108004u)
#define TICKS_TIMER0_CTRL REG(0x40108018u)
#define TICKS_TIMER0_CYCLES REG(0x4010801Cu)
#define IO_BANK0_CTRL(n) REG(0x40028004u + 8u * (n))
#define PADS_GPIO(n) REG(0x40038004u + 4u * (n))
#define SIO_GPIO_IN REG(0xD0000004u)
#define SIO_GPIO_OUT REG(0xD0000010u)
#define SIO_GPIO_OUT_SET REG(0xD0000018u)
#define SIO_GPIO_OUT_CLR REG(0xD0000020u)
#define SIO_GPIO_OUT_XOR REG(0xD0000028u)
#define SIO_GPIO_OE_SET REG(0xD0000038u)
#define SIO_GPIO_OE_CLR REG(0xD0000040u)
#define TIMER_ALARM0 REG(0x400B0010u)
#define TIMER_TIMERAWL REG(0x400B0028u)
#define TIMER_INTR REG(0x400B003Cu)
#define RESET_TIMER (1u << 23)      /* TIMER0 */
#define PAD_OUT 0x52                /* a pad's output setting, out of isolation */
#define PAD_PULLUP 0x5A             /* an input pulled up, out of isolation */

/* 150 MHz from the 12 MHz crystal: VCO 1500 MHz, divided by 5 and 2; the
 * 1 MHz ticks of the core and TIMER0 from clk_ref. */
static void clock_init(void)
{
	XOSC_STARTUP = 64 * 47;   /* 64 ms, the manifest's XOSC_DELAY (docs/hw.md §15.4) */
	XOSC_CTRL = 0xFAB << 12 | 0xAA0;
	while (!(XOSC_STATUS & 1u << 31)) {
	}
	CLK_SYS_CTRL = 0;
	while (CLK_SYS_SELECTED != 1) {
	}
	CLK_REF_CTRL = 2;
	while (CLK_REF_SELECTED != 4) {
	}
	SET(RESETS_RESET) = 1u << 14;              /* PLL_SYS */
	CLR(RESETS_RESET) = 1u << 14;
	while (!(RESETS_DONE & 1u << 14)) {
	}
	PLL_CS = 1;
	PLL_FBDIV = 125;
	PLL_PWR = 0x0C;
	while (!(PLL_CS & 1u << 31)) {
	}
	PLL_PRIM = 5u << 16 | 2u << 12;
	PLL_PWR = 0x04;
	CLK_SYS_CTRL = 1;
	while (CLK_SYS_SELECTED != 2) {
	}
	CLK_PERI_CTRL = 0x800;
	TICKS_PROC0_CYCLES = 12;
	TICKS_PROC0_CTRL = 1;
	TICKS_TIMER0_CYCLES = 12;
	TICKS_TIMER0_CTRL = 1;
}

/* IO_BANK0 and PADS_BANK0 out of reset, as hal.gpio does. */
static void banks_on(void)
{
	CLR(RESETS_RESET) = 1u << 6;
	CLR(RESETS_RESET) = 1u << 9;
	while ((RESETS_DONE & 0x240) != 0x240) {
	}
}

/* n passes of subs ; bne: 3 cycles each, 2 for the last (Gyr's delay). */
static inline void spin(uint32_t n)
{
	__asm__ volatile(".syntax unified\n1: subs %0, %0, #1\n\tbne 1b" : "+l"(n));
}

#define MS(n) ((n) * 150000u / 3u)

int main(void) __attribute__((noreturn));

__attribute__((noreturn)) static void reset(void)
{
	clock_init();
	main();
}

static void hang(void)
{
	for (;;) {
	}
}

/* The vector table, then the IMAGE_DEF block: an executable for Arm on
 * the RP2350, its last item, no link, the end marker. */
__attribute__((section(".vectors"), used)) static void *const vectors[9] = {
	(void *)0x20082000, (void *)reset, (void *)hang, (void *)hang,
	(void *)0xFFFFDED3, (void *)0x10210142, (void *)0x000001FF, (void *)0, (void *)0xAB123579,
};
