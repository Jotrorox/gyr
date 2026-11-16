/* What the five RP2040 bench programs share (bench/size.sh's Cortex-M
 * column): the registers they use, the clock sequence Mote's startup runs
 * (std/hal/devices/rp2040/manifest.mt's clock_init, store for store), the
 * vector table Mote's image has (the initial MSP, the reset, NMI and
 * HardFault, nothing bound), and a reset handler that calls clock_init and
 * main. Bare metal, no pico-sdk, no C library: built with
 * arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -ffreestanding
 * -nostdlib and bench/c/rp2040/rp2040.ld. With __riscv (riscv64-elf-gcc
 * -march=rv32…, bench/c/rp2040/rv32.ld) the same programs for the RV32
 * test parts, whose peripherals are the RP2040's (docs/manifest.md
 * §24.4). */
#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define SET(a) REG((a) + 0x2000)    /* the atomic aliases (datasheet §2.1.2) */
#define CLR(a) REG((a) + 0x3000)

#define RESETS_RESET 0x4000C000u
#define RESETS_DONE REG(0x4000C008u)
#define CLK_REF_CTRL REG(0x40008030u)
#define CLK_REF_SELECTED REG(0x40008038u)
#define CLK_SYS_CTRL REG(0x4000803Cu)
#define CLK_SYS_SELECTED REG(0x40008044u)
#define CLK_PERI_CTRL REG(0x40008048u)
#define XOSC_CTRL REG(0x40024000u)
#define XOSC_STATUS REG(0x40024004u)
#define XOSC_STARTUP REG(0x4002400Cu)
#define PLL_CS REG(0x40028000u)
#define PLL_PWR REG(0x40028004u)
#define PLL_FBDIV REG(0x40028008u)
#define PLL_PRIM REG(0x4002800Cu)
#define WATCHDOG_TICK REG(0x4005802Cu)
#define IO_BANK0_CTRL(n) REG(0x40014004u + 8u * (n))
#define PADS_GPIO(n) REG(0x4001C004u + 4u * (n))
#define SIO_GPIO_IN REG(0xD0000004u)
#define SIO_GPIO_OUT REG(0xD0000010u)
#define SIO_GPIO_OUT_SET REG(0xD0000014u)
#define SIO_GPIO_OUT_CLR REG(0xD0000018u)
#define SIO_GPIO_OUT_XOR REG(0xD000001Cu)
#define SIO_GPIO_OE_SET REG(0xD0000024u)
#define SIO_GPIO_OE_CLR REG(0xD0000028u)
#define TIMER_ALARM0 REG(0x40054010u)
#define TIMER_TIMERAWL REG(0x40054028u)
#define TIMER_INTR REG(0x40054034u)

/* 125 MHz from the 12 MHz crystal: VCO 1500 MHz, divided by 6 and 2. */
static void clock_init(void)
{
	XOSC_STARTUP = 47;                         /* about 1 ms */
	XOSC_CTRL = 0xFAB << 12 | 0xAA0;
	while (!(XOSC_STATUS & 1u << 31)) {
	}
	CLK_SYS_CTRL = 0;
	while (CLK_SYS_SELECTED != 1) {
	}
	CLK_REF_CTRL = 2;
	while (CLK_REF_SELECTED != 4) {
	}
	SET(RESETS_RESET) = 1u << 12;              /* PLL_SYS */
	CLR(RESETS_RESET) = 1u << 12;
	while (!(RESETS_DONE & 1u << 12)) {
	}
	PLL_CS = 1;
	PLL_FBDIV = 125;
	PLL_PWR = 0x0C;
	while (!(PLL_CS & 1u << 31)) {
	}
	PLL_PRIM = 6u << 16 | 2u << 12;
	PLL_PWR = 0x04;
	CLK_SYS_CTRL = 1;
	while (CLK_SYS_SELECTED != 2) {
	}
	CLK_PERI_CTRL = 0x800;
	WATCHDOG_TICK = 0x200 | 12;
}

/* IO_BANK0 and PADS_BANK0 out of reset, as hal.gpio does. */
static void banks_on(void)
{
	CLR(RESETS_RESET) = 1u << 5 | 1u << 8;
	while ((RESETS_DONE & 0x120) != 0x120) {
	}
}

#if defined(__riscv)
/* The RV32 test parts' (bench/size.sh's RISC-V columns, docs/rv32.md):
 * the same peripherals behind a RISC-V core, so only the delay loop and
 * the start differ: n passes of addi ; bnez. */
static inline void spin(uint32_t n)
{
	__asm__ volatile("1: addi %0, %0, -1\n\tbnez %0, 1b" : "+r"(n));
}

#define MS(n) ((n) * 125000u / 2u)
#else
/* n passes of subs ; bne: 3 cycles each, 2 for the last (Mote's delay). */
static inline void spin(uint32_t n)
{
	__asm__ volatile(".syntax unified\n1: subs %0, %0, #1\n\tbne 1b" : "+l"(n));
}

#define MS(n) ((n) * 125000u / 3u)
#endif

int main(void) __attribute__((noreturn));

__attribute__((noreturn)) static void reset(void)
{
	clock_init();
	main();
}

#if defined(__riscv)
/* The core starts at the image's first byte (RISCV.boot): sp, then the
 * reset; no trap vector, as Mote's image without an #[isr] has none. */
#ifndef STACK_TOP
#define STACK_TOP 0x20042000
#endif
#define STR_(x) #x
#define STR(x) STR_(x)
__attribute__((section(".vectors"), naked, used)) static void start(void)
{
	__asm__ volatile("li sp, " STR(STACK_TOP) "\n\tj %0" : : "i"(reset));
}
#else
static void hang(void)
{
	for (;;) {
	}
}

__attribute__((section(".vectors"), used)) static void *const vectors[4] = {
	(void *)0x20042000, (void *)reset, (void *)hang, (void *)hang,
};
#endif
