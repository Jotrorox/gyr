// RP2350 (Raspberry Pi Pico 2: two Cortex-M33 cores with the FPU, 520 KB
// of SRAM, 4 MB of QSPI flash on the board; the RP2350A, whose QFN-60 has
// bank 0's 30 GPIOs, the RP2350B's other 18 being no pins here), from the
// RP2350 datasheet (build-date 2024-07). Its registers are regs.mt,
// generated from the SVD (docs/manifest.md §16.4); this file states the
// part's facts by what they do, as the RP2040's does (docs/manifest.md
// §20): the memory map, the vector table, the core, the peripheral blocks
// the simulator models (docs/sim_rp2.md), the atomic aliases, the clock
// tree, the image metadata the boot ROM requires and the capability set.

use hal.device.{Accel, Alias, Arch, Atomic, Block, Caps, CoreVector, Cortex, Device, DmaChannel, Edge, Engine, Executor, ExtInt, ImageDef, Io, Memory, Param, Pin, Pll, Protect, Pull, Region, RomCall, Sense, Swd, Uf2, Wake}

// clock: what the startup configures, clk_sys from PLL_SYS at 150 MHz (the
// pico-sdk's default for the part); [target] clock picks another, and
// PLL_SYS below follows it. osc: the ring oscillator the part starts from
// (nominally 11 MHz, datasheet §8.3), which clocks the core until
// clock_init(). flash: the Pico 2's W25Q32 behind the XIP cache; the boot
// ROM sets up the QSPI interface itself (no second stage, §20.2).
pub const DEVICE: Device = Device {
    name: "rp2350",
    arch: Arch.ArmV8mMain,
    osc: 11_000.khz(),
    clock: 150.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x10000000, size: 4 * 1024 * 1024, page: 256 },
    sram: Memory { start: 0x20000000, size: 520 * 1024, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x40000000, bit_end: 0x40000000, end: 0xE0100000 },
    reserved: 0,
}

// The capability set (docs/manifest.md §17): 520 KB of RAM, DMA, two cores
// and PIO for the program construct make it tier 2; the M33's FPU makes
// f32 hardware (fpu32, the first part with it); f64 stays in software.
// Code runs from flash through the XIP cache, so cycle counts are bounded,
// not exact (#[ram] code is exact, Phase 2 task 28).
pub const CAPS: Caps = Caps {
    softfloat: true,
    softfloat64: true,
    fpu32: true,
    fpu64: false,
    exact_timing: false,
    datastacks: true,
    dma: true,
    cores: 2,
    programs: "pio",
    radio: false,
    usb: true,
}

// The exceptions by number less one (docs/manifest.md §16): 1 the reset,
// 2 NMI, 3 HardFault, 4 MemManage, 5 BusFault, 6 UsageFault, 7
// SecureFault, 11 SVCall, 12 DebugMonitor, 14 PendSV, 15 SysTick, and 16
// + n the interrupt n of datasheet §3.2. TIMER0's four are named
// TIMER_IRQ_0..3, as the RP2040's TIMER's: the Arm family's HAL binds the
// micro executor's tick by that name on both parts (#[isr] names a vector
// by its spelling, docs/manifest.md §6). "" is reserved or a Non-secure
// alias, which no #[isr] can name.
pub const VECTORS: [Str; 67] = [
    "RESET",
    "NMI",
    "HARDFAULT",
    "MEMMANAGE",
    "BUSFAULT",
    "USAGEFAULT",
    "SECUREFAULT",
    "",
    "",
    "",
    "SVCALL",
    "DEBUGMONITOR",
    "",
    "PENDSV",
    "SYSTICK",
    "TIMER_IRQ_0",
    "TIMER_IRQ_1",
    "TIMER_IRQ_2",
    "TIMER_IRQ_3",
    "TIMER1_IRQ_0",
    "TIMER1_IRQ_1",
    "TIMER1_IRQ_2",
    "TIMER1_IRQ_3",
    "PWM_IRQ_WRAP_0",
    "PWM_IRQ_WRAP_1",
    "DMA_IRQ_0",
    "DMA_IRQ_1",
    "DMA_IRQ_2",
    "DMA_IRQ_3",
    "USBCTRL_IRQ",
    "PIO0_IRQ_0",
    "PIO0_IRQ_1",
    "PIO1_IRQ_0",
    "PIO1_IRQ_1",
    "PIO2_IRQ_0",
    "PIO2_IRQ_1",
    "IO_IRQ_BANK0",
    "",
    "IO_IRQ_QSPI",
    "",
    "SIO_IRQ_PROC0",   // the datasheet's SIO_IRQ_FIFO, each core's own: named as the RP2040's line of core 0
    "SIO_IRQ_BELL",
    "",
    "",
    "SIO_IRQ_MTIMECMP",
    "CLOCKS_IRQ",
    "SPI0_IRQ",
    "SPI1_IRQ",
    "UART0_IRQ",
    "UART1_IRQ",
    "ADC_IRQ_FIFO",
    "I2C0_IRQ",
    "I2C1_IRQ",
    "OTP_IRQ",
    "TRNG_IRQ",
    "PROC0_IRQ_CTI",
    "PROC1_IRQ_CTI",
    "PLL_SYS_IRQ",
    "PLL_USB_IRQ",
    "POWMAN_IRQ_POW",
    "POWMAN_IRQ_TIMER",
    "SPARE_IRQ_0",
    "SPARE_IRQ_1",
    "SPARE_IRQ_2",
    "SPARE_IRQ_3",
    "SPARE_IRQ_4",
    "SPARE_IRQ_5",
]

// The core (docs/manifest.md §16): the vector table at the start of flash,
// where the boot ROM finds it beside the image's metadata (IMAGE_DEF
// below); core 0's stack is SCRATCH_Y, the top 4 KB of SRAM, and core 1's
// SCRATCH_X below it, as the pico-sdk places them; four priority bits (16
// levels), 52 interrupts; SysTick's reference clock is the TICKS block's
// 1 µs tick for core 0, as clock_init() sets it; core 1 is started by the
// boot ROM's FIFO handshake (datasheet §5.3), as on the RP2040.
pub const CORTEX: Cortex = Cortex {
    prio_bits: 4,
    irqs: 52,
    vectors: 0x10000000,
    stacks: [0x20082000, 0x20081000],
    systick_ref: 1.mhz(),
    cpuid: 0x411FD210,
    launch: "sio-fifo",
}

// The lines each core takes on its own (docs/manifest.md §23, docs/cores.md
// §2): an executor on core 1 keeps its timer queue on TIMER's alarm 3 (alarm
// 0 is core 0's, 1 and 2 the cpu engine's isr mode), the FIFO's interrupt, SIO_IRQ_FIFO (named
// SIO_IRQ_PROC0 here), is one line that each core's NVIC has for its own
// FIFO, as IO_IRQ_BANK0 is for the IO bank's PROC1 registers.
// A core reads its own number at CORE_NUMBER (SIO CPUID): a vector both
// programs bind goes through a stub that asks it.
pub const CORE_VECTORS: [CoreVector; 1] = [
    CoreVector { vector: "TIMER_IRQ_0", core1: "TIMER_IRQ_3" },
]
pub const CORE_NUMBER: u32 = 0xD0000000

// The priority executors (docs/manifest.md §21, docs/exec.md §15): the
// high one runs in PendSV, the mid one in SPARE_IRQ_0, which only a
// program's pend raises; below the device interrupts, which keep their
// reset priority 0, and above thread mode.
pub const EXECUTORS: [Executor; 2] = [
    Executor { level: "high", vector: "PENDSV", priority: 0x40 },
    Executor { level: "mid", vector: "SPARE_IRQ_0", priority: 0x80 },
]

// The memory map (datasheet §2.2) as the core sees it. The XIP flash is
// behind a 16 KB cache of 8-byte lines; a miss costs about 48 cycles (the
// model's figure, as the RP2040's, until the board measures it, Phase 2
// task 29). SRAM is the ten banks and the two scratch banks. The boot ROM
// is left out: the simulator models what it does (docs/sim_rp2.md §2.2).
pub const MEMORY: [Region; 2] = [
    Region { name: "xip", start: 0x10000000, size: 4 * 1024 * 1024, access: "rx", cost: 2, wait: 0, miss: 48, line: 8 },
    Region { name: "sram", start: 0x20000000, size: 520 * 1024, access: "rwx", cost: 2, wait: 0, miss: 0, line: 0 },
]

// The peripheral blocks by what they are (docs/sim_rp2.md): each block's
// four 4 KB windows (register file, xor, set and clear aliases), its bit in
// RESETS_RESET (`reset`), its interrupts, a PIO's first DREQ (`dreq`), a
// timer's tick generator in TICKS (`tick`), and `layout` 2 for the blocks
// whose registers the RP2350 moved (docs/sim_rp2.md §12); RESETS has 29
// bits, all held at boot but IO_QSPI and PADS_QSPI. APB blocks cost
// a wait state behind the bridge; the SIO is single-cycle.
pub const BLOCKS: [Block; 20] = [
    Block { model: "clocks", name: "CLOCKS", base: 0x40010000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "irq", value: 30 }, Param { key: "layout", value: 2 }] },
    Block { model: "resets", name: "RESETS", base: 0x40020000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "all", value: 0x1FFFFFFF }, Param { key: "boot", value: 0x1FFFFB7F }] },
    Block { model: "iobank", name: "IO_BANK0", base: 0x40028000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 6 }, Param { key: "irq", value: 21 }, Param { key: "layout", value: 2 }] },
    Block { model: "pads", name: "PADS_BANK0", base: 0x40038000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 9 }, Param { key: "layout", value: 2 }] },
    Block { model: "xosc", name: "XOSC", base: 0x40048000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "hz", value: 12_000_000 }, Param { key: "layout", value: 2 }] },
    Block { model: "pll", name: "PLL_SYS", base: 0x40050000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 14 }] },
    Block { model: "pll", name: "PLL_USB", base: 0x40058000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 15 }] },
    Block { model: "pl011", name: "UART0", base: 0x40070000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 26 }, Param { key: "irq", value: 33 }, Param { key: "unit", value: 0 }, Param { key: "dreq", value: 28 }] },
    Block { model: "pl011", name: "UART1", base: 0x40078000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 27 }, Param { key: "irq", value: 34 }, Param { key: "unit", value: 1 }, Param { key: "dreq", value: 30 }] },
    Block { model: "timer", name: "TIMER0", base: 0x400B0000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 23 }, Param { key: "irq", value: 0 }, Param { key: "tick", value: 2 }, Param { key: "layout", value: 2 }] },
    Block { model: "timer", name: "TIMER1", base: 0x400B8000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 24 }, Param { key: "irq", value: 4 }, Param { key: "tick", value: 3 }, Param { key: "layout", value: 2 }] },
    Block { model: "watchdog", name: "WATCHDOG", base: 0x400D8000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "layout", value: 2 }] },
    Block { model: "trng", name: "TRNG", base: 0x400F0000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 25 }, Param { key: "irq", value: 39 }] },
    Block { model: "sha256", name: "SHA256", base: 0x400F8000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 17 }, Param { key: "dreq", value: 54 }] },
    Block { model: "ticks", name: "TICKS", base: 0x40108000, size: 0x4000, cost: 2, wait: 1, params: [] },
    Block { model: "dma", name: "DMA", base: 0x50000000, size: 0x4000, cost: 2, wait: 0, params: [Param { key: "reset", value: 2 }, Param { key: "irq", value: 10 }, Param { key: "channels", value: 16 }, Param { key: "layout", value: 2 }] },
    Block { model: "pio", name: "PIO0", base: 0x50200000, size: 0x4000, cost: 2, wait: 0, params: [Param { key: "reset", value: 11 }, Param { key: "irq", value: 15 }, Param { key: "dreq", value: 0 }, Param { key: "layout", value: 2 }] },
    Block { model: "pio", name: "PIO1", base: 0x50300000, size: 0x4000, cost: 2, wait: 0, params: [Param { key: "reset", value: 12 }, Param { key: "irq", value: 17 }, Param { key: "dreq", value: 8 }, Param { key: "layout", value: 2 }] },
    Block { model: "pio", name: "PIO2", base: 0x50400000, size: 0x4000, cost: 2, wait: 0, params: [Param { key: "reset", value: 13 }, Param { key: "irq", value: 19 }, Param { key: "dreq", value: 16 }, Param { key: "layout", value: 2 }] },
    Block { model: "sio", name: "SIO", base: 0xD0000000, size: 0x1000, cost: 1, wait: 0, params: [Param { key: "irq", value: 25 }, Param { key: "layout", value: 2 }] },
]

// The atomic aliases (datasheet §2.1.3): every register of the APB and
// AHB peripherals from 0x40000000 to PIO2's end has its xor at +0x1000,
// set at +0x2000 and clear at +0x3000. The SIO's GPIO registers have set,
// clear and xor registers of their own.
pub const ATOMIC: [Atomic; 1] = [Atomic { start: 0x40000000, end: 0x50500000, xor: 0x1000, set: 0x2000, clear: 0x3000 }]

pub const ALIASES: [Alias; 4] = [
    Alias { reg: "SIO_GPIO_OUT", set: "SIO_GPIO_OUT_SET", clear: "SIO_GPIO_OUT_CLR", xor: "SIO_GPIO_OUT_XOR" },
    Alias { reg: "SIO_GPIO_OE", set: "SIO_GPIO_OE_SET", clear: "SIO_GPIO_OE_CLR", xor: "SIO_GPIO_OE_XOR" },
    Alias { reg: "SIO_GPIO_HI_OUT", set: "SIO_GPIO_HI_OUT_SET", clear: "SIO_GPIO_HI_OUT_CLR", xor: "SIO_GPIO_HI_OUT_XOR" },
    Alias { reg: "SIO_GPIO_HI_OE", set: "SIO_GPIO_HI_OE_SET", clear: "SIO_GPIO_HI_OE_CLR", xor: "SIO_GPIO_HI_OE_XOR" },
]

// ---- pins ----------------------------------------------------------------------

// Bank 0's 30 GPIOs (port b'0'). The Pico 2's LED is GPIO25; UART0's TX and
// RX are GPIO0 and GPIO1 with function 2, as on the Pico.
pub const GPIO0: Pin = Pin { port: b'0', bit: 0 }
pub const GPIO1: Pin = Pin { port: b'0', bit: 1 }
pub const GPIO2: Pin = Pin { port: b'0', bit: 2 }
pub const GPIO3: Pin = Pin { port: b'0', bit: 3 }
pub const GPIO4: Pin = Pin { port: b'0', bit: 4 }
pub const GPIO5: Pin = Pin { port: b'0', bit: 5 }
pub const GPIO6: Pin = Pin { port: b'0', bit: 6 }
pub const GPIO7: Pin = Pin { port: b'0', bit: 7 }
pub const GPIO8: Pin = Pin { port: b'0', bit: 8 }
pub const GPIO9: Pin = Pin { port: b'0', bit: 9 }
pub const GPIO10: Pin = Pin { port: b'0', bit: 10 }
pub const GPIO11: Pin = Pin { port: b'0', bit: 11 }
pub const GPIO12: Pin = Pin { port: b'0', bit: 12 }
pub const GPIO13: Pin = Pin { port: b'0', bit: 13 }
pub const GPIO14: Pin = Pin { port: b'0', bit: 14 }
pub const GPIO15: Pin = Pin { port: b'0', bit: 15 }
pub const GPIO16: Pin = Pin { port: b'0', bit: 16 }
pub const GPIO17: Pin = Pin { port: b'0', bit: 17 }
pub const GPIO18: Pin = Pin { port: b'0', bit: 18 }
pub const GPIO19: Pin = Pin { port: b'0', bit: 19 }
pub const GPIO20: Pin = Pin { port: b'0', bit: 20 }
pub const GPIO21: Pin = Pin { port: b'0', bit: 21 }
pub const GPIO22: Pin = Pin { port: b'0', bit: 22 }
pub const GPIO23: Pin = Pin { port: b'0', bit: 23 }
pub const GPIO24: Pin = Pin { port: b'0', bit: 24 }
pub const GPIO25: Pin = Pin { port: b'0', bit: 25 }
pub const GPIO26: Pin = Pin { port: b'0', bit: 26 }
pub const GPIO27: Pin = Pin { port: b'0', bit: 27 }
pub const GPIO28: Pin = Pin { port: b'0', bit: 28 }
pub const GPIO29: Pin = Pin { port: b'0', bit: 29 }

// Every GPIO of bank 0 interrupts on IO_IRQ_BANK0, at a level or an edge
// of either direction (datasheet §9.5).
pub const INTERRUPTS: [ExtInt; 1] = [
    ExtInt {
        vector: "IO_IRQ_BANK0",
        sense: Sense { low: true, change: true, falling: true, rising: true },
        pins: [GPIO0, GPIO1, GPIO2, GPIO3, GPIO4, GPIO5, GPIO6, GPIO7, GPIO8, GPIO9, GPIO10, GPIO11,
            GPIO12, GPIO13, GPIO14, GPIO15, GPIO16, GPIO17, GPIO18, GPIO19, GPIO20, GPIO21, GPIO22,
            GPIO23, GPIO24, GPIO25, GPIO26, GPIO27, GPIO28, GPIO29],
    },
]

// The names a program uses for the facts above (docs/manifest.md §9).
pub const pullup: Pull = Pull.Up
pub const pulldown: Pull = Pull.Down
pub const low: Edge = Edge.Low
pub const change: Edge = Edge.Change
pub const falling: Edge = Edge.Falling
pub const rising: Edge = Edge.Rising

// ---- the clock tree --------------------------------------------------------------

// The Pico 2's crystal, and PLL_SYS's settings for DEVICE.clock: the VCO
// at XOSC × fbdiv within 750..1600 MHz (datasheet §8.6), divided by
// postdiv1 × postdiv2, the highest VCO that divides exactly, as the
// pico-sdk's vcocalc.py picks (150 MHz: 1500 MHz / 5 / 2). A clock no
// setting makes exactly is refused by the manifest pass.
pub const XOSC: Frequency = 12.mhz()
pub const PLL_SYS: Pll = pll_for(DEVICE.clock / 1.hz())

fn pll_for(out: u32) -> Pll {
    let xosc = XOSC / 1.hz()
    var fb: u32 = 320
    while fb >= 16 {
        let vco = xosc as u64 * fb as u64
        if vco >= 750_000_000 && vco <= 1_600_000_000 {
            var p1: u32 = 7
            while p1 >= 1 {
                var p2: u32 = p1
                while p2 >= 1 {
                    if vco == out as u64 * (p1 * p2) as u64 {
                        return Pll { refdiv: 1, fbdiv: fb, postdiv1: p1, postdiv2: p2 }
                    }
                    p2 -= 1
                }
                p1 -= 1
            }
        }
        fb -= 1
    }
    Pll { refdiv: 1, fbdiv: 0, postdiv1: 1, postdiv2: 1 }
}

// XOSC_STARTUP.delay: about 1 ms in units of 256 crystal cycles.
const XOSC_DELAY: u32 = (XOSC / 1.hz() / 1000 + 128) / 256

// The clock sequence the startup runs before main, the pico-sdk's
// clocks_init() for clk_ref, clk_sys and clk_peri, as the RP2040's (the
// registers are the same where it touches them, datasheet §8.1): the
// crystal on, clk_ref from it, PLL_SYS out of reset and locked, clk_sys
// from the PLL, clk_peri from clk_sys; then the TICKS block's 1 µs ticks
// from clk_ref (the RP2040's watchdog tick is gone): PROC0's for SysTick's
// reference and TIMER0's for its count.
pub fn clock_init() {
    XOSC_STARTUP = XOSC_DELAY                   // delay; x4 off
    XOSC_CTRL = 0xFAB << 12 | 0xAA0             // enable, 1..15 MHz
    while XOSC_STATUS.stable == 0 {}
    CLOCKS_CLK_SYS_CTRL = 0                     // clk_sys from clk_ref while the PLL changes
    while CLOCKS_CLK_SYS_SELECTED != 1 {}
    CLOCKS_CLK_REF_CTRL = 2                     // clk_ref from the crystal (auxsrc 0)
    while CLOCKS_CLK_REF_SELECTED != 4 {}
    RESETS_RESET.pll_sys = 1
    RESETS_RESET.pll_sys = 0
    while RESETS_RESET_DONE.pll_sys == 0 {}
    PLL_SYS_CS = PLL_SYS.refdiv
    PLL_SYS_FBDIV_INT = PLL_SYS.fbdiv
    PLL_SYS_PWR = 0x0C                          // pd and vcopd off: the VCO runs
    while PLL_SYS_CS.lock == 0 {}
    PLL_SYS_PRIM = PLL_SYS.postdiv1 << 16 | PLL_SYS.postdiv2 << 12
    PLL_SYS_PWR = 0x04                          // postdivpd off too
    CLOCKS_CLK_SYS_CTRL = 1                     // auxsrc clksrc_pll_sys, src clksrc_clk_sys_aux
    while CLOCKS_CLK_SYS_SELECTED != 2 {}
    CLOCKS_CLK_PERI_CTRL = 0x800                // enable, from clk_sys
    TICKS_PROC0_CYCLES = XOSC / 1.mhz()         // a tick every 12 cycles of clk_ref
    TICKS_PROC0_CTRL = 1
    TICKS_TIMER0_CYCLES = XOSC / 1.mhz()
    TICKS_TIMER0_CTRL = 1
}

// ---- what the micro executor and the HAL find here -------------------------------

// The wake sources, after their vectors (docs/manifest.md §9).
pub const PENDSV: Wake = Wake { vector: 13 }
pub const SYSTICK: Wake = Wake { vector: 14 }
pub const TIMER_IRQ_0: Wake = Wake { vector: 15 }
pub const TIMER_IRQ_1: Wake = Wake { vector: 16 }
pub const TIMER_IRQ_2: Wake = Wake { vector: 17 }
pub const TIMER_IRQ_3: Wake = Wake { vector: 18 }
pub const TIMER1_IRQ_0: Wake = Wake { vector: 19 }
pub const TIMER1_IRQ_1: Wake = Wake { vector: 20 }
pub const TIMER1_IRQ_2: Wake = Wake { vector: 21 }
pub const TIMER1_IRQ_3: Wake = Wake { vector: 22 }
pub const PWM_IRQ_WRAP_0: Wake = Wake { vector: 23 }
pub const PWM_IRQ_WRAP_1: Wake = Wake { vector: 24 }
pub const DMA_IRQ_0: Wake = Wake { vector: 25 }
pub const DMA_IRQ_1: Wake = Wake { vector: 26 }
pub const DMA_IRQ_2: Wake = Wake { vector: 27 }
pub const DMA_IRQ_3: Wake = Wake { vector: 28 }
pub const USBCTRL_IRQ: Wake = Wake { vector: 29 }
pub const PIO0_IRQ_0: Wake = Wake { vector: 30 }
pub const PIO0_IRQ_1: Wake = Wake { vector: 31 }
pub const PIO1_IRQ_0: Wake = Wake { vector: 32 }
pub const PIO1_IRQ_1: Wake = Wake { vector: 33 }
pub const PIO2_IRQ_0: Wake = Wake { vector: 34 }
pub const PIO2_IRQ_1: Wake = Wake { vector: 35 }
pub const IO_IRQ_BANK0: Wake = Wake { vector: 36 }
pub const IO_IRQ_QSPI: Wake = Wake { vector: 38 }
pub const SIO_IRQ_PROC0: Wake = Wake { vector: 40 }
pub const SIO_IRQ_BELL: Wake = Wake { vector: 41 }
pub const SIO_IRQ_MTIMECMP: Wake = Wake { vector: 44 }
pub const CLOCKS_IRQ: Wake = Wake { vector: 45 }
pub const SPI0_IRQ: Wake = Wake { vector: 46 }
pub const SPI1_IRQ: Wake = Wake { vector: 47 }
pub const UART0_IRQ: Wake = Wake { vector: 48 }
pub const UART1_IRQ: Wake = Wake { vector: 49 }
pub const ADC_IRQ_FIFO: Wake = Wake { vector: 50 }
pub const I2C0_IRQ: Wake = Wake { vector: 51 }
pub const I2C1_IRQ: Wake = Wake { vector: 52 }
pub const OTP_IRQ: Wake = Wake { vector: 53 }
pub const TRNG_IRQ: Wake = Wake { vector: 54 }
pub const PROC0_IRQ_CTI: Wake = Wake { vector: 55 }
pub const PROC1_IRQ_CTI: Wake = Wake { vector: 56 }
pub const PLL_SYS_IRQ: Wake = Wake { vector: 57 }
pub const PLL_USB_IRQ: Wake = Wake { vector: 58 }
pub const POWMAN_IRQ_POW: Wake = Wake { vector: 59 }
pub const POWMAN_IRQ_TIMER: Wake = Wake { vector: 60 }
pub const SPARE_IRQ_0: Wake = Wake { vector: 61 }

// The sleep the core has: WFI, from which any enabled interrupt wakes it
// with every clock running (docs/exec.md §13).
pub enum Mode { Idle }

// A pad starts isolated (ISO, datasheet §9.11): hal.gpio writes an
// output's pad too, which clears it.
pub const PAD_ISO: bool = true

// IO_BANK0 and PADS_BANK0's bits in RESETS (hal.gpio's banks_on waits for
// both): 6 and 9 here, 5 and 8 on the RP2040.
pub const BANKS_RESET: u32 = 1 << 6 | 1 << 9

// UART0's interrupt at the NVIC (hal.uart): 33 is in its second word.
pub fn uart0_irq_on() {
    NVIC_ISER1.uart0_irq = 1
}

// [std] tick (docs/exec.md §14.4), configured from mote.toml as DEVICE.clock
// is (0: not given): on the micro executor the period of its tick.
pub const STD_TICK_US: u32 = 0

// The micro executor's tick (docs/exec.md §13): TIMER0's alarm 0 every
// EXEC_TICK_US microseconds of its 1 µs count, re-armed from its last
// match so the ticks do not drift. hal.timer.tick's TICK is this period.
pub const EXEC_TICK_US: u32 = if STD_TICK_US == 0 { 1000 } else { STD_TICK_US }

// Starts the tick: TIMER0 out of reset, alarm 0 one period from now, its
// interrupt on at TIMER0 and at the NVIC (docs/manifest.md §14).
pub fn exec_tick() {
    RESETS_RESET.timer0 = 0
    while RESETS_RESET_DONE.timer0 == 0 {}
    if cpu.core_number() == 0 {
        TIMER0_ALARM0 = TIMER0_TIMERAWL + EXEC_TICK_US
        TIMER0_INTE.alarm_0 = 1
        NVIC_ISER.timer_irq_0 = 1
    } else {
        TIMER0_ALARM3 = TIMER0_TIMERAWL + EXEC_TICK_US
        TIMER0_INTE.alarm_3 = 1
        NVIC_ISER.timer_irq_3 = 1
    }
}

// .block() on a wait for time where no executor runs (docs/manifest.md
// §11): the same, unless the tick runs already.
pub fn tick_start() {
    if cpu.core_number() == 0 {
        if RESETS_RESET_DONE.timer0 == 0 || TIMER0_INTE.alarm_0 == 0 { exec_tick() }
    } else {
        if RESETS_RESET_DONE.timer0 == 0 || TIMER0_INTE.alarm_3 == 0 { exec_tick() }
    }
}

// The tick's handler acknowledges alarm 0 and arms it one period after
// its last match (hal.timer.tick).
#[isr_safe]
pub fn exec_tick_ack() {
    if cpu.core_number() == 0 {
        TIMER0_INTR = 1
        TIMER0_ALARM0 = TIMER0_ALARM0 + EXEC_TICK_US
    } else {
        TIMER0_INTR = 8
        TIMER0_ALARM3 = TIMER0_ALARM3 + EXEC_TICK_US
    }
}

// The tick's timer, read where the part's register names differ (the
// standard library's tests, docs/manifest.md §20): its 1 µs count,
// and whether the tick's alarm interrupt is enabled.
pub fn tick_us() -> u32 { TIMER0_TIMERAWL }
pub fn tick_armed() -> bool {
    if cpu.core_number() == 0 { TIMER0_INTE.alarm_0 == 1 } else { TIMER0_INTE.alarm_3 == 1 }
}

// The full executor's clock (docs/exec.md §14.4): TIMER0's 1 µs count is
// its tick and alarm 0 wakes it at the timer queue's head, as on the
// RP2040 with TIMER0's names.
pub fn exec_clock() {
    RESETS_RESET.timer0 = 0
    while RESETS_RESET_DONE.timer0 == 0 {}
    if cpu.core_number() == 0 {
        TIMER0_INTE.alarm_0 = 1
        NVIC_ISER.timer_irq_0 = 1
    } else {
        TIMER0_INTE.alarm_3 = 1
        NVIC_ISER.timer_irq_3 = 1
    }
}

pub fn exec_now() -> u32 { TIMER0_TIMERAWL }

pub fn exec_alarm(at: u32) {
    if cpu.core_number() == 0 { TIMER0_ALARM0 = at } else { TIMER0_ALARM3 = at }
}

#[isr_safe]
pub fn exec_alarm_ack() {
    if cpu.core_number() == 0 { TIMER0_INTR = 1 } else { TIMER0_INTR = 8 }
}

// The cpu engine's isr mode (docs/program.md §17.11): TIMER0's alarm 1 runs
// the steps of the program on state slot 0, alarm 2 slot 1's, from the
// 1 µs count (alarm 0 is the executors'). CPU_TIMER_COUNT is the count's
// low word, TIMERAWL, which a routine reads at a region's start.
pub const CPU_TIMER_HZ: u32 = 1_000_000
pub const CPU_TIMER_COUNT: u32 = 0x400B0028
pub const CPU_TIMER_BITS: u32 = 32

#[isr_safe]
pub fn cpu_timer_now() -> u32 { TIMER0_TIMERAWL }

// Alarm 1 (2) armed at at, its interrupt on at TIMER and the NVIC, TIMER
// out of reset if it was not; whether the count is past at already (the
// alarm then matches a wrap later, so the caller runs the step at once).
#[isr_safe]
pub fn cpu_timer_set0(at: u32) -> bool {
    if RESETS_RESET_DONE.timer0 == 0 {
        RESETS_RESET.timer0 = 0
        while RESETS_RESET_DONE.timer0 == 0 {}
    }
    TIMER0_INTR = 2
    TIMER0_ALARM1 = at
    TIMER0_INTE.alarm_1 = 1
    NVIC_ISER.timer_irq_1 = 1
    ((at -% TIMER0_TIMERAWL) as i32) < 1
}

#[isr_safe]
pub fn cpu_timer_set1(at: u32) -> bool {
    if RESETS_RESET_DONE.timer0 == 0 {
        RESETS_RESET.timer0 = 0
        while RESETS_RESET_DONE.timer0 == 0 {}
    }
    TIMER0_INTR = 4
    TIMER0_ALARM2 = at
    TIMER0_INTE.alarm_2 = 1
    NVIC_ISER.timer_irq_2 = 1
    ((at -% TIMER0_TIMERAWL) as i32) < 1
}

// TIMER out of reset, before a program's first step reads its count.
#[isr_safe]
pub fn cpu_timer_on0() {
    if RESETS_RESET_DONE.timer0 == 0 {
        RESETS_RESET.timer0 = 0
        while RESETS_RESET_DONE.timer0 == 0 {}
    }
}
#[isr_safe]
pub fn cpu_timer_on1() { cpu_timer_on0() }

// The alarm's interrupt acknowledged (its handler's first store).
#[isr_safe]
pub fn cpu_timer_ack0() { TIMER0_INTR = 2 }
#[isr_safe]
pub fn cpu_timer_ack1() { TIMER0_INTR = 4 }

// Disarmed, its interrupt off at TIMER.
#[isr_safe]
pub fn cpu_timer_off0() {
    if RESETS_RESET_DONE.timer0 == 0 {
        return
    }
    TIMER0_ARMED = 2
    TIMER0_INTE.alarm_1 = 0
    TIMER0_INTR = 2
}
#[isr_safe]
pub fn cpu_timer_off1() {
    if RESETS_RESET_DONE.timer0 == 0 {
        return
    }
    TIMER0_ARMED = 4
    TIMER0_INTE.alarm_2 = 0
    TIMER0_INTR = 4
}

// The image's metadata block (docs/manifest.md §20.2, datasheet §5.9.3):
// the boot ROM looks for a block loop within the first 4 KB of flash and
// starts an image only by an IMAGE_DEF in it. This is the smallest one an
// Arm image needs, the pico-sdk's: the start marker; an IMAGE_TYPE item
// (0x42, one word) saying EXE, Secure, Arm, RP2350; the LAST item (0xff,
// a 2-byte size: the other items' words, 1); the link to the next block
// (0: a loop of this block alone); the end marker. Without an ENTRY_POINT
// or VECTOR_TABLE item the boot ROM enters through the vector table at the
// image's start, its SP and reset vector, which is CORTEX.vectors.
const PICOBIN_START: u32 = 0xFFFFDED3
const PICOBIN_END: u32 = 0xAB123579
const ITEM_IMAGE_TYPE: u32 = 0x42
const ITEM_LAST: u32 = 0xFF
const IMAGE_EXE: u32 = 0x0001
const IMAGE_SECURE: u32 = 0x0020
const IMAGE_ARM: u32 = 0x0000
const IMAGE_RP2350: u32 = 0x1000
pub const IMAGE_DEF: ImageDef = ImageDef {
    words: [
        PICOBIN_START,
        ITEM_IMAGE_TYPE | 1 << 8 | (IMAGE_EXE | IMAGE_SECURE | IMAGE_ARM | IMAGE_RP2350) << 16,
        ITEM_LAST | 1 << 8,
        0,
        PICOBIN_END,
    ],
    within: 4096,
}

// Flashed by copy (docs/flash.md §9): held in BOOTSEL at power-up, the boot
// ROM shows a USB drive named RP2350, whose INFO_UF2.TXT gives the
// Board-ID RP2350, and writes the UF2 blocks of family 0xE48BFF59
// (rp2350-arm-s: Arm, Secure) copied to it into flash (datasheet §5.5).
pub const UF2: Uf2 = Uf2 { family: 0xE48BFF59, board: "RP2350", volume: "RP2350" }

// Flashed and debugged through a CMSIS-DAP probe (docs/flash.md §10): one
// SW-DP, not multidrop, an ADIv6 DP (DPIDR 0x4C013477, TARGETID
// 0x00040927) whose APs are addressed by base: core 0's AHB5-AP at 0x2000
// (core 1's 0x4000, the RP-AP 0x80000; datasheet §3.5). The boot ROM
// (§5.4) holds 'M' 'u' 2 at 0x10 and at 0x14 a halfword pointing at its
// table, whose entries carry flags: an entry is its code, its flags and a
// halfword per flag set, and the Arm Secure entry (flag 0x0004) is the one
// called. The boot ROM's state is reset for the core (SR, 1) and the
// flash's address translation reset (RA) before the flash functions.
pub const SWD: Swd = Swd {
    dpidr: 0x4C013477,
    targetid: 0x00040927,
    targetsel: 0,
    ap: 0x2000,
    rom_at: 0x10,
    rom_magic: [0x4D, 0x75, 0x02],
    table: 0x14,
    flags: 0x0004,
    setup: [RomCall { code: "SR", arg: 1 }, RomCall { code: "RA", arg: 0 }],
    functions: ["IF", "EX", "RE", "RP", "FC", "CX"],
    scratch: 0x20000000,
    sector: 4096,
    block: 65536,
    block_cmd: 0xD8,
}

// ---- DMA (docs/dma.md §6) --------------------------------------------------------

// The DMA's 16 channels, each claimed once per program by hal.dma's
// channel() as a pin is (docs/dma.md §3), and the most transfers one
// channel makes: TRANS_COUNT is its low 28 bits (MODE 0, a normal transfer).
pub const DMA_CHANNELS: u8 = 16
pub const DMA_COUNT_MAX: u32 = 0x0FFFFFFF
pub const DMA0: DmaChannel<0> = DmaChannel {}
pub const DMA1: DmaChannel<1> = DmaChannel {}
pub const DMA2: DmaChannel<2> = DmaChannel {}
pub const DMA3: DmaChannel<3> = DmaChannel {}
pub const DMA4: DmaChannel<4> = DmaChannel {}
pub const DMA5: DmaChannel<5> = DmaChannel {}
pub const DMA6: DmaChannel<6> = DmaChannel {}
pub const DMA7: DmaChannel<7> = DmaChannel {}
pub const DMA8: DmaChannel<8> = DmaChannel {}
pub const DMA9: DmaChannel<9> = DmaChannel {}
pub const DMA10: DmaChannel<10> = DmaChannel {}
pub const DMA11: DmaChannel<11> = DmaChannel {}
pub const DMA12: DmaChannel<12> = DmaChannel {}
pub const DMA13: DmaChannel<13> = DmaChannel {}
pub const DMA14: DmaChannel<14> = DmaChannel {}
pub const DMA15: DmaChannel<15> = DmaChannel {}

// The DREQ numbers that pace a channel (datasheet's DREQ table): UART0's
// TX and RX, and each PIO block's first (TX0; TX1..3 follow, then RX0..3);
// and the bus addresses a peripheral's HAL hands the DMA (hal.traits'
// DmaTarget): UART0's data register, each PIO block's registers.
pub const DREQ_UART0_TX: u8 = 28
pub const DREQ_UART0_RX: u8 = 29
pub const DREQ_PIO0: u8 = 0
pub const DREQ_PIO1: u8 = 8
pub const UART0_DR_ADDR: u32 = 0x40070000
pub const PIO0_BASE: u32 = 0x50200000
pub const PIO1_BASE: u32 = 0x50300000

// The third PIO block, PIO2 (docs/program.md §14.5): the PIO engine's
// runtime is one file for both RP2 parts, and the RP2040 has no PIO2
// registers to name, so the runtime reaches this one through the hooks
// below; the RP2040's manifest has the same names, never called there
// (PIO_BLOCKS is 2). r of pio2_sm: 0 CLKDIV, 1 EXECCTRL, 2 SHIFTCTRL, 3
// PINCTRL, 4 INSTR; src of pio2_inte_on: IRQ0_INTE's bit (0..3 RX not
// empty, 4..7 TX not full, 8..11 flags 0..3), one store to its set alias.
pub const PIO_BLOCKS: u32 = 3
pub const DREQ_PIO2: u8 = 16
pub const PIO2_BASE: u32 = 0x50400000

pub fn pio2_reset() {
    RESETS_RESET.pio2 = 0
    while RESETS_RESET_DONE.pio2 == 0 {}
}

pub fn pio2_enabled() -> u32 { PIO2_CTRL.sm_enable as u32 }
pub fn pio2_ctrl(v: u32) { PIO2_CTRL = v }
pub fn pio2_fstat() -> u32 { PIO2_FSTAT as u32 }
pub fn pio2_flags() -> u32 { PIO2_IRQ.irq as u32 }
pub fn pio2_clear(v: u32) { PIO2_IRQ = v }
pub fn pio2_force(v: u32) { PIO2_IRQ_FORCE = v }
pub fn pio2_nvic() { NVIC_ISER.pio2_irq_0 = 1 }
#[isr_safe] pub fn pio2_ints() -> u32 { PIO2_IRQ0_INTS as u32 }
#[isr_safe] pub fn pio2_inte() -> u32 { PIO2_IRQ0_INTE as u32 }
#[isr_safe] pub fn pio2_set_inte(v: u32) { PIO2_IRQ0_INTE = v }

pub fn pio2_inte_on(src: u32) {
    if src == 0 {
        PIO2_IRQ0_INTE.sm0_rxnempty = 1
    } else if src == 1 {
        PIO2_IRQ0_INTE.sm1_rxnempty = 1
    } else if src == 2 {
        PIO2_IRQ0_INTE.sm2_rxnempty = 1
    } else if src == 3 {
        PIO2_IRQ0_INTE.sm3_rxnempty = 1
    } else if src == 4 {
        PIO2_IRQ0_INTE.sm0_txnfull = 1
    } else if src == 5 {
        PIO2_IRQ0_INTE.sm1_txnfull = 1
    } else if src == 6 {
        PIO2_IRQ0_INTE.sm2_txnfull = 1
    } else if src == 7 {
        PIO2_IRQ0_INTE.sm3_txnfull = 1
    } else if src == 8 {
        PIO2_IRQ0_INTE.sm0 = 1
    } else if src == 9 {
        PIO2_IRQ0_INTE.sm1 = 1
    } else if src == 10 {
        PIO2_IRQ0_INTE.sm2 = 1
    } else if src == 11 {
        PIO2_IRQ0_INTE.sm3 = 1
    }
}

pub fn pio2_imem(a: u32, w: u32) {
    if a == 0 {
        PIO2_INSTR_MEM0 = w
    } else if a == 1 {
        PIO2_INSTR_MEM1 = w
    } else if a == 2 {
        PIO2_INSTR_MEM2 = w
    } else if a == 3 {
        PIO2_INSTR_MEM3 = w
    } else if a == 4 {
        PIO2_INSTR_MEM4 = w
    } else if a == 5 {
        PIO2_INSTR_MEM5 = w
    } else if a == 6 {
        PIO2_INSTR_MEM6 = w
    } else if a == 7 {
        PIO2_INSTR_MEM7 = w
    } else if a == 8 {
        PIO2_INSTR_MEM8 = w
    } else if a == 9 {
        PIO2_INSTR_MEM9 = w
    } else if a == 10 {
        PIO2_INSTR_MEM10 = w
    } else if a == 11 {
        PIO2_INSTR_MEM11 = w
    } else if a == 12 {
        PIO2_INSTR_MEM12 = w
    } else if a == 13 {
        PIO2_INSTR_MEM13 = w
    } else if a == 14 {
        PIO2_INSTR_MEM14 = w
    } else if a == 15 {
        PIO2_INSTR_MEM15 = w
    } else if a == 16 {
        PIO2_INSTR_MEM16 = w
    } else if a == 17 {
        PIO2_INSTR_MEM17 = w
    } else if a == 18 {
        PIO2_INSTR_MEM18 = w
    } else if a == 19 {
        PIO2_INSTR_MEM19 = w
    } else if a == 20 {
        PIO2_INSTR_MEM20 = w
    } else if a == 21 {
        PIO2_INSTR_MEM21 = w
    } else if a == 22 {
        PIO2_INSTR_MEM22 = w
    } else if a == 23 {
        PIO2_INSTR_MEM23 = w
    } else if a == 24 {
        PIO2_INSTR_MEM24 = w
    } else if a == 25 {
        PIO2_INSTR_MEM25 = w
    } else if a == 26 {
        PIO2_INSTR_MEM26 = w
    } else if a == 27 {
        PIO2_INSTR_MEM27 = w
    } else if a == 28 {
        PIO2_INSTR_MEM28 = w
    } else if a == 29 {
        PIO2_INSTR_MEM29 = w
    } else if a == 30 {
        PIO2_INSTR_MEM30 = w
    } else if a == 31 {
        PIO2_INSTR_MEM31 = w
    }
}

pub fn pio2_sm<M: u32>(r: u32, v: u32) {
    if M == 0 {
        if r == 0 {
            PIO2_SM0_CLKDIV = v
        } else if r == 1 {
            PIO2_SM0_EXECCTRL = v
        } else if r == 2 {
            PIO2_SM0_SHIFTCTRL = v
        } else if r == 3 {
            PIO2_SM0_PINCTRL = v
        } else if r == 4 {
            PIO2_SM0_INSTR = v
        }
    } else if M == 1 {
        if r == 0 {
            PIO2_SM1_CLKDIV = v
        } else if r == 1 {
            PIO2_SM1_EXECCTRL = v
        } else if r == 2 {
            PIO2_SM1_SHIFTCTRL = v
        } else if r == 3 {
            PIO2_SM1_PINCTRL = v
        } else if r == 4 {
            PIO2_SM1_INSTR = v
        }
    } else if M == 2 {
        if r == 0 {
            PIO2_SM2_CLKDIV = v
        } else if r == 1 {
            PIO2_SM2_EXECCTRL = v
        } else if r == 2 {
            PIO2_SM2_SHIFTCTRL = v
        } else if r == 3 {
            PIO2_SM2_PINCTRL = v
        } else if r == 4 {
            PIO2_SM2_INSTR = v
        }
    } else if M == 3 {
        if r == 0 {
            PIO2_SM3_CLKDIV = v
        } else if r == 1 {
            PIO2_SM3_EXECCTRL = v
        } else if r == 2 {
            PIO2_SM3_SHIFTCTRL = v
        } else if r == 3 {
            PIO2_SM3_PINCTRL = v
        } else if r == 4 {
            PIO2_SM3_INSTR = v
        }
    }
}

pub fn pio2_txf<M: u32>(v: u32) {
    if M == 0 {
        PIO2_TXF0 = v
    } else if M == 1 {
        PIO2_TXF1 = v
    } else if M == 2 {
        PIO2_TXF2 = v
    } else if M == 3 {
        PIO2_TXF3 = v
    }
}

pub fn pio2_rxf<M: u32>() -> u32 {
    if M == 0 {
        return PIO2_RXF0 as u32
    } else if M == 1 {
        return PIO2_RXF1 as u32
    } else if M == 2 {
        return PIO2_RXF2 as u32
    } else if M == 3 {
        return PIO2_RXF3 as u32
    }
    0
}

// The engines of the accelerated traits (docs/accel.md §2, §4): the
// SHA-256 block (datasheet §12.13), the true random number generator and
// the DMA's sniffer for CRC-32. Each is a module of hal.accel that claims
// its constant below; the SHA-256 block's DREQ paces the DMA channel that
// feeds it, and DMA_SNIFF_EN is CTRL's SNIFF_EN, which dma_ctrl leaves off.
pub const ACCEL: [Accel] = [
    Accel { name: "sha256", engine: "rp2350_sha256" },
    Accel { name: "rng", engine: "rp2350_trng" },
    Accel { name: "crc32", engine: "rp2_sniffer" },
]

pub const SHA256: Engine = Engine { id: 0 }
pub const TRNG: Engine = Engine { id: 1 }
pub const SNIFFER: Engine = Engine { id: 2 }
pub const DREQ_SHA256: u8 = 54
pub const DMA_SNIFF_EN: u32 = 1 << 25

// A channel's CTRL word: EN 0, DATA_SIZE 3:2, INCR_READ 4, INCR_WRITE 6,
// CHAIN_TO 16:13, TREQ_SEL 22:17; IRQ_QUIET, BSWAP, the ring and the sniffer
// off, normal priority. size is 0, 1 or 2 for bytes, halfwords or words;
// chain is the channel itself for no chain.
pub fn dma_ctrl(size: u32, incr_read: bool, incr_write: bool, treq: u32, chain: u32) -> u32 {
    var c: u32 = 1 | (size & 3) << 2 | (chain & 15) << 13 | (treq & 0x3F) << 17
    if incr_read { c |= 1 << 4 }
    if incr_write { c |= 1 << 6 }
    c
}

// Channel n's registers, which the shared HAL cannot name (Mote has no
// address arithmetic; docs/dma.md §6): dma_go writes its addresses and
// count and then CTRL_TRIG, which starts it; dma_busy is CTRL's BUSY;
// dma_left the transfers TRANS_COUNT has still to make. Each instance
// folds to channel n's registers.
pub fn dma_go<n: u8>(read: u32, write: u32, count: u32, ctrl: u32) {
    if n == 0 {
        DMA_CH0_READ_ADDR = read
        DMA_CH0_WRITE_ADDR = write
        DMA_CH0_TRANS_COUNT = count
        DMA_CH0_CTRL_TRIG = ctrl
    } else if n == 1 {
        DMA_CH1_READ_ADDR = read
        DMA_CH1_WRITE_ADDR = write
        DMA_CH1_TRANS_COUNT = count
        DMA_CH1_CTRL_TRIG = ctrl
    } else if n == 2 {
        DMA_CH2_READ_ADDR = read
        DMA_CH2_WRITE_ADDR = write
        DMA_CH2_TRANS_COUNT = count
        DMA_CH2_CTRL_TRIG = ctrl
    } else if n == 3 {
        DMA_CH3_READ_ADDR = read
        DMA_CH3_WRITE_ADDR = write
        DMA_CH3_TRANS_COUNT = count
        DMA_CH3_CTRL_TRIG = ctrl
    } else if n == 4 {
        DMA_CH4_READ_ADDR = read
        DMA_CH4_WRITE_ADDR = write
        DMA_CH4_TRANS_COUNT = count
        DMA_CH4_CTRL_TRIG = ctrl
    } else if n == 5 {
        DMA_CH5_READ_ADDR = read
        DMA_CH5_WRITE_ADDR = write
        DMA_CH5_TRANS_COUNT = count
        DMA_CH5_CTRL_TRIG = ctrl
    } else if n == 6 {
        DMA_CH6_READ_ADDR = read
        DMA_CH6_WRITE_ADDR = write
        DMA_CH6_TRANS_COUNT = count
        DMA_CH6_CTRL_TRIG = ctrl
    } else if n == 7 {
        DMA_CH7_READ_ADDR = read
        DMA_CH7_WRITE_ADDR = write
        DMA_CH7_TRANS_COUNT = count
        DMA_CH7_CTRL_TRIG = ctrl
    } else if n == 8 {
        DMA_CH8_READ_ADDR = read
        DMA_CH8_WRITE_ADDR = write
        DMA_CH8_TRANS_COUNT = count
        DMA_CH8_CTRL_TRIG = ctrl
    } else if n == 9 {
        DMA_CH9_READ_ADDR = read
        DMA_CH9_WRITE_ADDR = write
        DMA_CH9_TRANS_COUNT = count
        DMA_CH9_CTRL_TRIG = ctrl
    } else if n == 10 {
        DMA_CH10_READ_ADDR = read
        DMA_CH10_WRITE_ADDR = write
        DMA_CH10_TRANS_COUNT = count
        DMA_CH10_CTRL_TRIG = ctrl
    } else if n == 11 {
        DMA_CH11_READ_ADDR = read
        DMA_CH11_WRITE_ADDR = write
        DMA_CH11_TRANS_COUNT = count
        DMA_CH11_CTRL_TRIG = ctrl
    } else if n == 12 {
        DMA_CH12_READ_ADDR = read
        DMA_CH12_WRITE_ADDR = write
        DMA_CH12_TRANS_COUNT = count
        DMA_CH12_CTRL_TRIG = ctrl
    } else if n == 13 {
        DMA_CH13_READ_ADDR = read
        DMA_CH13_WRITE_ADDR = write
        DMA_CH13_TRANS_COUNT = count
        DMA_CH13_CTRL_TRIG = ctrl
    } else if n == 14 {
        DMA_CH14_READ_ADDR = read
        DMA_CH14_WRITE_ADDR = write
        DMA_CH14_TRANS_COUNT = count
        DMA_CH14_CTRL_TRIG = ctrl
    } else if n == 15 {
        DMA_CH15_READ_ADDR = read
        DMA_CH15_WRITE_ADDR = write
        DMA_CH15_TRANS_COUNT = count
        DMA_CH15_CTRL_TRIG = ctrl
    }
}

pub fn dma_busy<n: u8>() -> bool {
    if n == 0 {
        DMA_CH0_CTRL_TRIG.busy == 1
    } else if n == 1 {
        DMA_CH1_CTRL_TRIG.busy == 1
    } else if n == 2 {
        DMA_CH2_CTRL_TRIG.busy == 1
    } else if n == 3 {
        DMA_CH3_CTRL_TRIG.busy == 1
    } else if n == 4 {
        DMA_CH4_CTRL_TRIG.busy == 1
    } else if n == 5 {
        DMA_CH5_CTRL_TRIG.busy == 1
    } else if n == 6 {
        DMA_CH6_CTRL_TRIG.busy == 1
    } else if n == 7 {
        DMA_CH7_CTRL_TRIG.busy == 1
    } else if n == 8 {
        DMA_CH8_CTRL_TRIG.busy == 1
    } else if n == 9 {
        DMA_CH9_CTRL_TRIG.busy == 1
    } else if n == 10 {
        DMA_CH10_CTRL_TRIG.busy == 1
    } else if n == 11 {
        DMA_CH11_CTRL_TRIG.busy == 1
    } else if n == 12 {
        DMA_CH12_CTRL_TRIG.busy == 1
    } else if n == 13 {
        DMA_CH13_CTRL_TRIG.busy == 1
    } else if n == 14 {
        DMA_CH14_CTRL_TRIG.busy == 1
    } else if n == 15 {
        DMA_CH15_CTRL_TRIG.busy == 1
    } else {
        false
    }
}

pub fn dma_left<n: u8>() -> u32 {
    if n == 0 {
        DMA_CH0_TRANS_COUNT.count
    } else if n == 1 {
        DMA_CH1_TRANS_COUNT.count
    } else if n == 2 {
        DMA_CH2_TRANS_COUNT.count
    } else if n == 3 {
        DMA_CH3_TRANS_COUNT.count
    } else if n == 4 {
        DMA_CH4_TRANS_COUNT.count
    } else if n == 5 {
        DMA_CH5_TRANS_COUNT.count
    } else if n == 6 {
        DMA_CH6_TRANS_COUNT.count
    } else if n == 7 {
        DMA_CH7_TRANS_COUNT.count
    } else if n == 8 {
        DMA_CH8_TRANS_COUNT.count
    } else if n == 9 {
        DMA_CH9_TRANS_COUNT.count
    } else if n == 10 {
        DMA_CH10_TRANS_COUNT.count
    } else if n == 11 {
        DMA_CH11_TRANS_COUNT.count
    } else if n == 12 {
        DMA_CH12_TRANS_COUNT.count
    } else if n == 13 {
        DMA_CH13_TRANS_COUNT.count
    } else if n == 14 {
        DMA_CH14_TRANS_COUNT.count
    } else if n == 15 {
        DMA_CH15_TRANS_COUNT.count
    } else {
        0
    }
}

// The cache hooks (docs/dma.md §5, docs/manifest.md §14): hal.dma calls
// dma_handoff with a buffer's bus address and length in bytes before a
// channel may touch it, and dma_return after the channel let it go, both
// with whether the DMA writes the buffer. The M0+ and the M33 have no data
// cache, so both do nothing and cost nothing; a part with one (a
// Cortex-M7) cleans the lines at the handoff and invalidates them at the
// return.
pub fn dma_handoff(addr: u32, len: u32, writes: bool) {}

pub fn dma_return(addr: u32, len: u32, writes: bool) {}

use hal.cpu

// The memory every core reaches (docs/cores.md §3): all of SRAM, where a
// `shared` static lives.
pub const SHARED: [Str; 1] = ["sram"]

// The start method CORTEX.launch names (docs/cores.md §6, datasheet §2.8.2):
// core 1 waits in the boot ROM for the sequence 0, 0, 1, vector table,
// stack pointer, entry over the FIFO, echoing each word; before a 0 the
// FIFO is drained, and a word that comes back different starts the
// sequence again (the pico-sdk's multicore_launch_core1_raw). The startup
// calls it after clock_init and before main. Read against the pico-sdk's
// sequence (docs/cores.md §6.1): the FIFO drained and sev before each 0,
// push_blocking (rdy, write, sev), pop_blocking (wfe while not vld), the
// sequence restarted on a wrong echo, all as there; it turns the FIFO's
// interrupt off for the handshake and back as it found it, which here is
// the identity (no NVIC enable is set before main), so it is left out.
pub fn core_launch(vectors: u32, sp: u32, entry: u32) {
    var i: u32 = 0
    while i < 6 {
        let w: u32 = if i < 2 { 0 } else if i == 2 { 1 } else if i == 3 { vectors } else if i == 4 { sp } else { entry }
        if w == 0 {
            while SIO_FIFO_ST.vld == 1 {
                _ = SIO_FIFO_RD
            }
            cpu.sev()
        }
        while SIO_FIFO_ST.rdy == 0 {}
        SIO_FIFO_WR = w
        cpu.sev()
        while SIO_FIFO_ST.vld == 0 {
            cpu.wfe()
        }
        if SIO_FIFO_RD == w { i += 1 } else { i = 0 }
    }
}

// The SIO FIFO's interrupt of core 0 on and off at the NVIC (docs/cores.md
// §5): sync.wake's, by which the other core wakes a task of core 0.
pub fn fifo_irq_on() { NVIC_ISER.sio_irq_fifo = 1 }
#[isr_safe]
pub fn fifo_irq_off() { NVIC_ICER.sio_irq_fifo = 1 }

// ---- the boot ROM's USB boot (docs/manifest.md §20.3) -------------------------

// hal.power.bootsel(): the boot ROM's reboot ('R' 'B', datasheet §5.4.8.24),
// found as the pico-sdk's rom_func_lookup finds it: the halfword at 0x16
// is rom_table_lookup(code, mask), asked for the Arm Secure entry (0x0004,
// SWD.flags). reboot(flags, delay_ms, p0, p1) with the type
// BOOTSEL (2) and NO_RETURN_ON_SUCCESS (0x100), 10 ms (the pico-sdk's
// rom_reset_usb_boot_extra), no activity pin and both interfaces on (p0, p1
// 0): the watchdog reboots the part after the delay, counted by the TICKS
// block's WATCHDOG generator, which is started here at 1 µs from clk_ref
// (clock_init starts PROC0 and TIMER0 only). It does not return; this
// returns only when the table has no such function, or reboot refused.
pub fn rom_bootsel() {
    TICKS_WATCHDOG_CYCLES = XOSC / 1.mhz()
    TICKS_WATCHDOG_CTRL = 1
    let lookup = cpu.rom_u16(0x16) as u32 | 1
    let f = cpu.rom_call(lookup, b'R' as u32 | (b'B' as u32) << 8, 0x0004, 0, 0)
    if f != 0 {
        _ = cpu.rom_call(f | 1, 0x0102, 10, 0, 0)
    }
}

// Memory protection (docs/manifest.md §28): each Cortex-M33 has ARMv8-M's
// MPU with eight regions (datasheet §3.7.2.1), aligned to 32 bytes; the
// boot ROM is the 32 KB at 0 (§2.2), which hal.power.bootsel() calls.
pub const PROTECT: Protect = Protect { kind: "pmsav8", regions: 8, granule: 32, rom_start: 0, rom_size: 32 * 1024 }
