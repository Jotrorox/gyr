// RP2040 (Raspberry Pi Pico: two Cortex-M0+ cores, 264 KB of SRAM, 2 MB
// of QSPI flash on the board), from the RP2040 datasheet (build-date
// 2024-07). Its registers are regs.mt, generated from the SVD (docs/
// manifest.md §16.4); this file states the part's facts by what they do:
// the memory map, the vector table, the core, the peripheral blocks the
// simulator models (docs/sim_rp2.md), the atomic aliases, the clock tree
// and the capability set. Addresses are bus addresses.

use hal.device.{Accel, Alias, Arch, Atomic, Block, Boot2, Caps, CoreVector, Cortex, Device, DmaChannel, Edge, Engine, Executor, ExtInt, Io, Memory, Param, Pin, Pll, Protect, Pull, Region, RomCall, Sense, Swd, Uf2, Wake}

// clock: what the startup configures, clk_sys from PLL_SYS at 125 MHz (the
// pico-sdk's default); [target] clock picks another, and PLL_SYS below
// follows it. osc: the ring oscillator the part starts from (nominally
// 6.5 MHz, datasheet §2.17), which clocks the core until clock_init().
// flash: the Pico's W25Q16 behind the XIP cache, its first 256 bytes the
// second-stage loader (boot2, Phase 2 task 26).
pub const DEVICE: Device = Device {
    name: "rp2040",
    arch: Arch.ArmV6m,
    osc: 6_500.khz(),
    clock: 125.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x10000000, size: 2 * 1024 * 1024, page: 256 },
    sram: Memory { start: 0x20000000, size: 264 * 1024, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x14000000, bit_end: 0x14000000, end: 0xE0100000 },
    reserved: 0,
}

// The capability set (docs/manifest.md §17): 264 KB of RAM, DMA, two
// cores and PIO for the program construct make it tier 2; no FPU (f32 is
// soft), and code runs from flash through the XIP cache, so cycle counts
// are bounded, not exact (#[ram] code is exact, Phase 2 task 28).
pub const CAPS: Caps = Caps {
    softfloat: true,
    softfloat64: true,
    fpu32: false,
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
// 2 NMI, 3 HardFault, 11 SVCall, 14 PendSV, 15 SysTick, and 16 + n the
// interrupt n of datasheet §2.3.2. "" is reserved; the NVIC has 32 lines
// and the part wires 26: lines 26..31 reach the NVIC from nothing, and a
// program pends them through NVIC_ISPR (the pico-sdk's user IRQs), named
// here as the RP2350's datasheet names its own, SPARE_IRQ_0..5.
pub const VECTORS: [Str; 47] = [
    "RESET",
    "NMI",
    "HARDFAULT",
    "",
    "",
    "",
    "",
    "",
    "",
    "",
    "SVCALL",
    "",
    "",
    "PENDSV",
    "SYSTICK",
    "TIMER_IRQ_0",
    "TIMER_IRQ_1",
    "TIMER_IRQ_2",
    "TIMER_IRQ_3",
    "PWM_IRQ_WRAP",
    "USBCTRL_IRQ",
    "XIP_IRQ",
    "PIO0_IRQ_0",
    "PIO0_IRQ_1",
    "PIO1_IRQ_0",
    "PIO1_IRQ_1",
    "DMA_IRQ_0",
    "DMA_IRQ_1",
    "IO_IRQ_BANK0",
    "IO_IRQ_QSPI",
    "SIO_IRQ_PROC0",
    "SIO_IRQ_PROC1",
    "CLOCKS_IRQ",
    "SPI0_IRQ",
    "SPI1_IRQ",
    "UART0_IRQ",
    "UART1_IRQ",
    "ADC_IRQ_FIFO",
    "I2C0_IRQ",
    "I2C1_IRQ",
    "RTC_IRQ",
    "SPARE_IRQ_0",
    "SPARE_IRQ_1",
    "SPARE_IRQ_2",
    "SPARE_IRQ_3",
    "SPARE_IRQ_4",
    "SPARE_IRQ_5",
]

// The core (docs/manifest.md §16): the vector table follows boot2 in
// flash; core 0's stack is SCRATCH_Y, the top 4 KB of SRAM, and core 1's
// SCRATCH_X below it, as the pico-sdk places them; SysTick's reference
// clock is the watchdog's 1 µs tick; core 1 is started
// by the bootrom's FIFO handshake (datasheet §2.8.2).
pub const CORTEX: Cortex = Cortex {
    prio_bits: 2,
    irqs: 32,
    vectors: 0x10000100,
    stacks: [0x20042000, 0x20041000],
    systick_ref: 1.mhz(),
    cpuid: 0x410CC601,
    launch: "sio-fifo",
}

// The lines each core takes on its own (docs/manifest.md §23, docs/cores.md
// §2): an executor on core 1 keeps its timer queue on TIMER's alarm 3 (alarm
// 0 is core 0's, 1 and 2 the cpu engine's isr mode), and SIO_IRQ_PROC0's FIFO interrupt is
// core 1's SIO_IRQ_PROC1.
// A core reads its own number at CORE_NUMBER (SIO CPUID): a vector both
// programs bind goes through a stub that asks it.
pub const CORE_VECTORS: [CoreVector; 2] = [
    CoreVector { vector: "TIMER_IRQ_0", core1: "TIMER_IRQ_3" },
    CoreVector { vector: "SIO_IRQ_PROC0", core1: "SIO_IRQ_PROC1" },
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
// behind a 16 KB cache of 8-byte lines; a miss costs about 48 cycles at
// 125 MHz with boot2's QSPI settings (the model's figure until the board
// measures it, Phase 2 task 29). SRAM is the four striped banks and the
// two scratch banks, 1-cycle with the core's 2-cycle loads. The bootrom
// is left out: the simulator does not have its contents (docs/sim_rp2.md).
pub const MEMORY: [Region; 2] = [
    Region { name: "xip", start: 0x10000000, size: 2 * 1024 * 1024, access: "rx", cost: 2, wait: 0, miss: 48, line: 8 },
    Region { name: "sram", start: 0x20000000, size: 264 * 1024, access: "rwx", cost: 2, wait: 0, miss: 0, line: 0 },
]

// The peripheral blocks by what they are (docs/sim_rp2.md): each block's
// four 4 KB windows (register file, xor, set and clear aliases), its bit in
// RESETS_RESET (`reset`), its interrupts, a PIO's first DREQ (`dreq`). APB
// blocks cost a wait state behind the bridge; the SIO is single-cycle.
pub const BLOCKS: [Block; 17] = [
    Block { model: "clocks", name: "CLOCKS", base: 0x40008000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "irq", value: 17 }] },
    Block { model: "resets", name: "RESETS", base: 0x4000C000, size: 0x4000, cost: 2, wait: 1, params: [] },
    Block { model: "iobank", name: "IO_BANK0", base: 0x40014000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 5 }, Param { key: "irq", value: 13 }] },
    Block { model: "pads", name: "PADS_BANK0", base: 0x4001C000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 8 }] },
    Block { model: "xosc", name: "XOSC", base: 0x40024000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "hz", value: 12_000_000 }] },
    Block { model: "pll", name: "PLL_SYS", base: 0x40028000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 12 }] },
    Block { model: "pll", name: "PLL_USB", base: 0x4002C000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 13 }] },
    Block { model: "pl011", name: "UART0", base: 0x40034000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 22 }, Param { key: "irq", value: 20 }, Param { key: "unit", value: 0 }, Param { key: "dreq", value: 20 }] },
    Block { model: "pl011", name: "UART1", base: 0x40038000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 23 }, Param { key: "irq", value: 21 }, Param { key: "unit", value: 1 }, Param { key: "dreq", value: 22 }] },
    Block { model: "timer", name: "TIMER", base: 0x40054000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 21 }, Param { key: "irq", value: 0 }] },
    Block { model: "watchdog", name: "WATCHDOG", base: 0x40058000, size: 0x4000, cost: 2, wait: 1, params: [] },
    Block { model: "ssi", name: "XIP_SSI", base: 0x18000000, size: 0x100, cost: 2, wait: 1, params: [] },
    Block { model: "qspipads", name: "PADS_QSPI", base: 0x40020000, size: 0x4000, cost: 2, wait: 1, params: [Param { key: "reset", value: 9 }] },
    Block { model: "dma", name: "DMA", base: 0x50000000, size: 0x4000, cost: 2, wait: 0, params: [Param { key: "reset", value: 2 }, Param { key: "irq", value: 11 }, Param { key: "channels", value: 12 }] },
    Block { model: "pio", name: "PIO0", base: 0x50200000, size: 0x4000, cost: 2, wait: 0, params: [Param { key: "reset", value: 10 }, Param { key: "irq", value: 7 }, Param { key: "dreq", value: 0 }] },
    Block { model: "pio", name: "PIO1", base: 0x50300000, size: 0x4000, cost: 2, wait: 0, params: [Param { key: "reset", value: 11 }, Param { key: "irq", value: 9 }, Param { key: "dreq", value: 8 }] },
    Block { model: "sio", name: "SIO", base: 0xD0000000, size: 0x1000, cost: 1, wait: 0, params: [Param { key: "irq", value: 15 }] },
]

// The atomic aliases (datasheet §2.1.2): every register of the APB and
// AHB-Lite peripherals has its xor at +0x1000, set at +0x2000 and clear
// at +0x3000, so a field write is one store (Phase 2 task 25). The SIO
// does not; its GPIO registers have set, clear and xor registers.
pub const ATOMIC: [Atomic; 1] = [Atomic { start: 0x40000000, end: 0x50400000, xor: 0x1000, set: 0x2000, clear: 0x3000 }]

pub const ALIASES: [Alias; 4] = [
    Alias { reg: "SIO_GPIO_OUT", set: "SIO_GPIO_OUT_SET", clear: "SIO_GPIO_OUT_CLR", xor: "SIO_GPIO_OUT_XOR" },
    Alias { reg: "SIO_GPIO_OE", set: "SIO_GPIO_OE_SET", clear: "SIO_GPIO_OE_CLR", xor: "SIO_GPIO_OE_XOR" },
    Alias { reg: "SIO_GPIO_HI_OUT", set: "SIO_GPIO_HI_OUT_SET", clear: "SIO_GPIO_HI_OUT_CLR", xor: "SIO_GPIO_HI_OUT_XOR" },
    Alias { reg: "SIO_GPIO_HI_OE", set: "SIO_GPIO_HI_OE_SET", clear: "SIO_GPIO_HI_OE_CLR", xor: "SIO_GPIO_HI_OE_XOR" },
]

// ---- pins ----------------------------------------------------------------------

// Bank 0's 30 GPIOs (port b'0'). The Pico's LED is GPIO25; UART0's TX and
// RX are GPIO0 and GPIO1 with function 2.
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
// of either direction, both edges at once for a change (datasheet §2.19.3).
pub const INTERRUPTS: [ExtInt; 1] = [
    ExtInt {
        vector: "IO_IRQ_BANK0",
        sense: Sense { low: true, change: true, falling: true, rising: true },
        pins: [GPIO0, GPIO1, GPIO2, GPIO3, GPIO4, GPIO5, GPIO6, GPIO7, GPIO8, GPIO9, GPIO10, GPIO11,
            GPIO12, GPIO13, GPIO14, GPIO15, GPIO16, GPIO17, GPIO18, GPIO19, GPIO20, GPIO21, GPIO22,
            GPIO23, GPIO24, GPIO25, GPIO26, GPIO27, GPIO28, GPIO29],
    },
]

// The names a program uses for the facts above (docs/manifest.md §9): the
// pads pull up or down, and a pin interrupt senses any level or edge.
pub const pullup: Pull = Pull.Up
pub const pulldown: Pull = Pull.Down
pub const low: Edge = Edge.Low
pub const change: Edge = Edge.Change
pub const falling: Edge = Edge.Falling
pub const rising: Edge = Edge.Rising

// ---- the clock tree --------------------------------------------------------------

// The Pico's crystal, and PLL_SYS's settings for DEVICE.clock: the VCO at
// XOSC × fbdiv within 750..1600 MHz (datasheet §2.18.2), divided by
// postdiv1 × postdiv2; the highest VCO that divides exactly, as the
// pico-sdk's vcocalc.py picks (125 MHz: 1500 MHz / 6 / 2). A clock no
// setting makes exactly is refused by the manifest pass (PLL_SYS makes …).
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

// XOSC_STARTUP.delay: about 1 ms in units of 256 crystal cycles, as the
// RP2040 datasheet's XOSC chapter computes it for the Pico's 12 MHz crystal
// and as the pico-sdk did for years (the multiplier was 1). The RP2350 now
// waits 64 ms (its manifest: a Pico 2 hung at random with 1 ms, docs/hw.md
// §15.4); the pico-sdk's current default multiplier, 6, applies to both
// parts, but no Pico has shown the failure and Mote has run no RP2040 on a
// board yet, so this stays until one does (a board that hangs in
// clock_init at random is the sign: then 64 here too).
const XOSC_DELAY: u32 = (XOSC / 1.hz() / 1000 + 128) / 256

// The clock sequence the startup runs (Phase 2 task 25 calls it before
// main), the pico-sdk's clocks_init() for clk_ref, clk_sys and clk_peri:
// the crystal on, clk_ref from it, PLL_SYS out of reset and locked at
// PLL_SYS's settings, clk_sys from the PLL through its glitchless mux,
// clk_peri from clk_sys (UART0's baud clock), and the watchdog's tick at
// 1 µs from clk_ref, which TIMER and SysTick's reference count. Each step
// waits for the hardware to say it is done; test/sim/rp2/clocks.s runs the
// same sequence on the simulator. A register is written whole where its other
// fields keep their reset values anyway (XOSC_CTRL's range and enable,
// XOSC_STARTUP's delay, CLK_REF_CTRL's and CLK_SYS_CTRL's muxes): one store each, where a
// field write is a store to the set alias and one to the clear alias.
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
    WATCHDOG_TICK = 0x200 | XOSC / 1.mhz()      // enable, a tick every 12 cycles of clk_ref
}

// ---- what the micro executor and the HAL find here -------------------------------

// The wake sources, after their vectors (docs/manifest.md §9): what a
// program names in power.sleep(Mode.Idle, wake_on = [...]), and how the
// micro executor asks whether the program binds its tick
// (cpu.bound(TIMER_IRQ_0.vector), docs/exec.md §13).
pub const PENDSV: Wake = Wake { vector: 13 }
pub const SYSTICK: Wake = Wake { vector: 14 }
pub const TIMER_IRQ_0: Wake = Wake { vector: 15 }
pub const TIMER_IRQ_1: Wake = Wake { vector: 16 }
pub const TIMER_IRQ_2: Wake = Wake { vector: 17 }
pub const TIMER_IRQ_3: Wake = Wake { vector: 18 }
pub const PWM_IRQ_WRAP: Wake = Wake { vector: 19 }
pub const USBCTRL_IRQ: Wake = Wake { vector: 20 }
pub const XIP_IRQ: Wake = Wake { vector: 21 }
pub const PIO0_IRQ_0: Wake = Wake { vector: 22 }
pub const PIO0_IRQ_1: Wake = Wake { vector: 23 }
pub const PIO1_IRQ_0: Wake = Wake { vector: 24 }
pub const PIO1_IRQ_1: Wake = Wake { vector: 25 }
pub const DMA_IRQ_0: Wake = Wake { vector: 26 }
pub const DMA_IRQ_1: Wake = Wake { vector: 27 }
pub const IO_IRQ_BANK0: Wake = Wake { vector: 28 }
pub const IO_IRQ_QSPI: Wake = Wake { vector: 29 }
pub const SIO_IRQ_PROC0: Wake = Wake { vector: 30 }
pub const SIO_IRQ_PROC1: Wake = Wake { vector: 31 }
pub const CLOCKS_IRQ: Wake = Wake { vector: 32 }
pub const SPI0_IRQ: Wake = Wake { vector: 33 }
pub const SPI1_IRQ: Wake = Wake { vector: 34 }
pub const UART0_IRQ: Wake = Wake { vector: 35 }
pub const UART1_IRQ: Wake = Wake { vector: 36 }
pub const ADC_IRQ_FIFO: Wake = Wake { vector: 37 }
pub const I2C0_IRQ: Wake = Wake { vector: 38 }
pub const I2C1_IRQ: Wake = Wake { vector: 39 }
pub const RTC_IRQ: Wake = Wake { vector: 40 }
pub const SPARE_IRQ_0: Wake = Wake { vector: 41 }

// The sleep the core has: WFI, from which any enabled interrupt wakes it
// with every clock running (docs/exec.md §13). There is no SLEEP table:
// every source wakes the core from Idle, so #[wake] has nothing to check.
pub enum Mode { Idle }

// Whether a pad starts isolated (the RP2350's ISO bit), so hal.gpio writes
// an output's pad too: not here.
pub const PAD_ISO: bool = false

// IO_BANK0 and PADS_BANK0's bits in RESETS (hal.gpio's banks_on waits for
// both): 5 and 8 here, 6 and 9 on the RP2350.
pub const BANKS_RESET: u32 = 1 << 5 | 1 << 8

// UART0's interrupt at the NVIC (hal.uart), 20.
pub fn uart0_irq_on() {
    NVIC_ISER.uart0_irq = 1
}

// [std] tick (docs/exec.md §14.4), configured from mote.toml as DEVICE.clock
// is (0: not given): on the micro executor the period of its tick.
pub const STD_TICK_US: u32 = 0

// The micro executor's tick (docs/exec.md §13): TIMER's alarm 0 every
// EXEC_TICK_US microseconds of its 1 µs count, re-armed from its last
// match so the ticks do not drift. hal.timer.tick's TICK is this period.
pub const EXEC_TICK_US: u32 = if STD_TICK_US == 0 { 1000 } else { STD_TICK_US }

// Starts the tick: TIMER out of reset (the HAL takes a block out of reset
// where it uses it, and only there), alarm 0 one period from now, its
// interrupt on at TIMER and at the NVIC. exec.micro.run calls it when the
// program binds hal.timer.tick's handler (docs/manifest.md §14).
pub fn exec_tick() {
    RESETS_RESET.timer = 0
    while RESETS_RESET_DONE.timer == 0 {}
    if cpu.core_number() == 0 {
        TIMER_ALARM0 = TIMER_TIMERAWL + EXEC_TICK_US
        TIMER_INTE.alarm_0 = 1
        NVIC_ISER.timer_irq_0 = 1
    } else {
        TIMER_ALARM3 = TIMER_TIMERAWL + EXEC_TICK_US
        TIMER_INTE.alarm_3 = 1
        NVIC_ISER.timer_irq_3 = 1
    }
}

// .block() on a wait for time where no executor runs (docs/manifest.md
// §11): the same, unless the tick runs already (it is called at each
// block, which restarts nothing).
pub fn tick_start() {
    if cpu.core_number() == 0 {
        if RESETS_RESET_DONE.timer == 0 || TIMER_INTE.alarm_0 == 0 { exec_tick() }
    } else {
        if RESETS_RESET_DONE.timer == 0 || TIMER_INTE.alarm_3 == 0 { exec_tick() }
    }
}

// The tick's handler acknowledges alarm 0 and arms it one period after
// its last match (hal.timer.tick).
#[isr_safe]
pub fn exec_tick_ack() {
    if cpu.core_number() == 0 {
        TIMER_INTR = 1
        TIMER_ALARM0 = TIMER_ALARM0 + EXEC_TICK_US
    } else {
        TIMER_INTR = 8
        TIMER_ALARM3 = TIMER_ALARM3 + EXEC_TICK_US
    }
}

// The tick's timer, read where the part's register names differ (the
// standard library's tests, docs/manifest.md §20): its 1 µs count,
// and whether the tick's alarm interrupt is enabled.
pub fn tick_us() -> u32 { TIMER_TIMERAWL }
pub fn tick_armed() -> bool {
    if cpu.core_number() == 0 { TIMER_INTE.alarm_0 == 1 } else { TIMER_INTE.alarm_3 == 1 }
}

// The full executor's clock (docs/exec.md §14.4): TIMER's 1 µs count is
// its tick and alarm 0 wakes it at the timer queue's head. exec_clock
// takes TIMER out of reset and turns the alarm's interrupt on (exec.full
// calls it when the program binds hal.timer.tick's handler); exec_alarm
// arms the alarm, which fires when the count's low word reaches at;
// exec_alarm_ack acknowledges it.
pub fn exec_clock() {
    RESETS_RESET.timer = 0
    while RESETS_RESET_DONE.timer == 0 {}
    if cpu.core_number() == 0 {
        TIMER_INTE.alarm_0 = 1
        NVIC_ISER.timer_irq_0 = 1
    } else {
        TIMER_INTE.alarm_3 = 1
        NVIC_ISER.timer_irq_3 = 1
    }
}

pub fn exec_now() -> u32 { TIMER_TIMERAWL }

pub fn exec_alarm(at: u32) {
    if cpu.core_number() == 0 { TIMER_ALARM0 = at } else { TIMER_ALARM3 = at }
}

#[isr_safe]
pub fn exec_alarm_ack() {
    if cpu.core_number() == 0 { TIMER_INTR = 1 } else { TIMER_INTR = 8 }
}

// The cpu engine's isr mode (docs/program.md §17.11): TIMER's alarm 1 runs
// the steps of the program on state slot 0, alarm 2 slot 1's, from the
// 1 µs count (alarm 0 is the executors'). CPU_TIMER_COUNT is the count's
// low word, TIMERAWL, which a routine reads at a region's start.
pub const CPU_TIMER_HZ: u32 = 1_000_000
pub const CPU_TIMER_COUNT: u32 = 0x40054028
pub const CPU_TIMER_BITS: u32 = 32

#[isr_safe]
pub fn cpu_timer_now() -> u32 { TIMER_TIMERAWL }

// Alarm 1 (2) armed at at, its interrupt on at TIMER and the NVIC, TIMER
// out of reset if it was not; whether the count is past at already (the
// alarm then matches a wrap later, so the caller runs the step at once).
#[isr_safe]
pub fn cpu_timer_set0(at: u32) -> bool {
    if RESETS_RESET_DONE.timer == 0 {
        RESETS_RESET.timer = 0
        while RESETS_RESET_DONE.timer == 0 {}
    }
    TIMER_INTR = 2
    TIMER_ALARM1 = at
    TIMER_INTE.alarm_1 = 1
    NVIC_ISER.timer_irq_1 = 1
    ((at -% TIMER_TIMERAWL) as i32) < 1
}

#[isr_safe]
pub fn cpu_timer_set1(at: u32) -> bool {
    if RESETS_RESET_DONE.timer == 0 {
        RESETS_RESET.timer = 0
        while RESETS_RESET_DONE.timer == 0 {}
    }
    TIMER_INTR = 4
    TIMER_ALARM2 = at
    TIMER_INTE.alarm_2 = 1
    NVIC_ISER.timer_irq_2 = 1
    ((at -% TIMER_TIMERAWL) as i32) < 1
}

// TIMER out of reset, before a program's first step reads its count.
#[isr_safe]
pub fn cpu_timer_on0() {
    if RESETS_RESET_DONE.timer == 0 {
        RESETS_RESET.timer = 0
        while RESETS_RESET_DONE.timer == 0 {}
    }
}
#[isr_safe]
pub fn cpu_timer_on1() { cpu_timer_on0() }

// The alarm's interrupt acknowledged (its handler's first store).
#[isr_safe]
pub fn cpu_timer_ack0() { TIMER_INTR = 2 }
#[isr_safe]
pub fn cpu_timer_ack1() { TIMER_INTR = 4 }

// Disarmed, its interrupt off at TIMER.
#[isr_safe]
pub fn cpu_timer_off0() {
    if RESETS_RESET_DONE.timer == 0 {
        return
    }
    TIMER_ARMED = 2
    TIMER_INTE.alarm_1 = 0
    TIMER_INTR = 2
}
#[isr_safe]
pub fn cpu_timer_off1() {
    if RESETS_RESET_DONE.timer == 0 {
        return
    }
    TIMER_ARMED = 4
    TIMER_INTE.alarm_2 = 0
    TIMER_INTR = 4
}

// The second-stage loaders (boot2.mt, docs/manifest.md §16.6): the boot
// ROM copies the 256 bytes at the start of flash to 0x20041F00, checks
// their CRC-32 and calls them, and they set up the flash for XIP and enter
// the program at CORTEX.vectors. The Pico's W25Q080 sequence (quad I/O,
// continuous read) is the default; generic_03h (serial 0x03 reads) works
// with any flash, slower. [target] boot2 in mote.toml picks one.
pub const BOOT2: [Boot2; 2] = [
    Boot2 { name: "w25q080", image: W25Q080.bytes[0..256], code: W25Q080.code, load: 0x20041F00, crc: true },
    Boot2 { name: "generic_03h", image: GENERIC_03H.bytes[0..256], code: GENERIC_03H.code, load: 0x20041F00, crc: true },
]

// Flashed by copy (docs/flash.md §9): held in BOOTSEL at power-up, the boot
// ROM shows a USB drive named RPI-RP2, whose INFO_UF2.TXT gives the
// Board-ID RPI-RP2, and writes the UF2 blocks of family 0xE48BFF56 copied
// to it into flash (datasheet §2.8.4, §2.8.4.2).
pub const UF2: Uf2 = Uf2 { family: 0xE48BFF56, board: "RPI-RP2", volume: "RPI-RP2" }

// Flashed and debugged through a CMSIS-DAP probe (docs/flash.md §10): two
// SW-DPs share one multidrop bus (datasheet §2.3.4.2), core 0's selected by
// TARGETSEL 0x01002927 (core 1's 0x11002927, the rescue DP's 0xF1002927),
// each a DPv2 (DPIDR 0x0BC12477) with its core's AHB-AP as AP 0. The boot
// ROM (§2.8.3) holds 'M' 'u' 1 at 0x10 and at 0x14 a halfword pointing at
// its function table, (code, address) halfword pairs ending at code 0; the
// flash functions (§2.8.3.1.3) are found there by their two-letter codes.
pub const SWD: Swd = Swd {
    dpidr: 0x0BC12477,
    targetid: 0x01002927,
    targetsel: 0x01002927,
    ap: 0,
    rom_at: 0x10,
    rom_magic: [0x4D, 0x75, 0x01],
    table: 0x14,
    flags: 0,
    setup: [],
    functions: ["IF", "EX", "RE", "RP", "FC", "CX"],
    scratch: 0x20000000,
    sector: 4096,
    block: 65536,
    block_cmd: 0xD8,
    rom_cpacr: 0,
}

// ---- DMA (docs/dma.md §6) --------------------------------------------------------

// The DMA's 12 channels, each claimed once per program by hal.dma's
// channel() as a pin is (docs/dma.md §3), and the most transfers one
// channel makes: TRANS_COUNT is the whole 32 bits.
pub const DMA_CHANNELS: u8 = 12
pub const DMA_COUNT_MAX: u32 = 0xFFFFFFFF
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

// The DREQ numbers that pace a channel (datasheet's DREQ table): UART0's
// TX and RX, and each PIO block's first (TX0; TX1..3 follow, then RX0..3);
// and the bus addresses a peripheral's HAL hands the DMA (hal.traits'
// DmaTarget): UART0's data register, each PIO block's registers.
pub const DREQ_UART0_TX: u8 = 20
pub const DREQ_UART0_RX: u8 = 21
pub const DREQ_PIO0: u8 = 0
pub const DREQ_PIO1: u8 = 8
pub const UART0_DR_ADDR: u32 = 0x40034000
pub const PIO0_BASE: u32 = 0x50200000
pub const PIO1_BASE: u32 = 0x50300000

// The RP2350's third PIO block's hooks (its manifest, docs/program.md
// §14.5): the RP2040 has two blocks (PIO_BLOCKS), so the PIO engine's
// runtime never calls these; they exist so that its one file checks here.
pub const PIO_BLOCKS: u32 = 2
pub const DREQ_PIO2: u8 = 0
pub const PIO2_BASE: u32 = 0
pub fn pio2_reset() {}
pub fn pio2_enabled() -> u32 { 0 }
pub fn pio2_ctrl(v: u32) {}
pub fn pio2_fstat() -> u32 { 0 }
pub fn pio2_flags() -> u32 { 0 }
pub fn pio2_clear(v: u32) {}
pub fn pio2_force(v: u32) {}
pub fn pio2_nvic() {}
#[isr_safe] pub fn pio2_ints() -> u32 { 0 }
#[isr_safe] pub fn pio2_inte() -> u32 { 0 }
#[isr_safe] pub fn pio2_set_inte(v: u32) {}
pub fn pio2_inte_on(src: u32) {}
pub fn pio2_imem(a: u32, w: u32) {}
pub fn pio2_sm<M: u32>(r: u32, v: u32) {}
pub fn pio2_txf<M: u32>(v: u32) {}
pub fn pio2_rxf<M: u32>() -> u32 { 0 }

// The engine of an accelerated trait (docs/accel.md §2, §4): the DMA's
// sniffer for CRC-32, the one the part has. hal.accel.rp2_sniffer claims
// SNIFFER; DMA_SNIFF_EN is CTRL's SNIFF_EN, which dma_ctrl leaves off.
pub const ACCEL: [Accel] = [
    Accel { name: "crc32", engine: "rp2_sniffer" },
]

pub const SNIFFER: Engine = Engine { id: 2 }
pub const DMA_SNIFF_EN: u32 = 1 << 23

// A channel's CTRL word: EN 0, DATA_SIZE 3:2, INCR_READ 4, INCR_WRITE 5,
// CHAIN_TO 14:11, TREQ_SEL 20:15; IRQ_QUIET, BSWAP, the ring and the sniffer
// off, normal priority. size is 0, 1 or 2 for bytes, halfwords or words;
// chain is the channel itself for no chain.
pub fn dma_ctrl(size: u32, incr_read: bool, incr_write: bool, treq: u32, chain: u32) -> u32 {
    var c: u32 = 1 | (size & 3) << 2 | (chain & 15) << 11 | (treq & 0x3F) << 15
    if incr_read { c |= 1 << 4 }
    if incr_write { c |= 1 << 5 }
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
    } else {
        false
    }
}

pub fn dma_left<n: u8>() -> u32 {
    if n == 0 {
        DMA_CH0_TRANS_COUNT
    } else if n == 1 {
        DMA_CH1_TRANS_COUNT
    } else if n == 2 {
        DMA_CH2_TRANS_COUNT
    } else if n == 3 {
        DMA_CH3_TRANS_COUNT
    } else if n == 4 {
        DMA_CH4_TRANS_COUNT
    } else if n == 5 {
        DMA_CH5_TRANS_COUNT
    } else if n == 6 {
        DMA_CH6_TRANS_COUNT
    } else if n == 7 {
        DMA_CH7_TRANS_COUNT
    } else if n == 8 {
        DMA_CH8_TRANS_COUNT
    } else if n == 9 {
        DMA_CH9_TRANS_COUNT
    } else if n == 10 {
        DMA_CH10_TRANS_COUNT
    } else if n == 11 {
        DMA_CH11_TRANS_COUNT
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
pub fn fifo_irq_on() {
    if cpu.core_number() == 0 { NVIC_ISER.sio_irq_proc0 = 1 } else { NVIC_ISER.sio_irq_proc1 = 1 }
}
#[isr_safe]
pub fn fifo_irq_off() {
    if cpu.core_number() == 0 { NVIC_ICER.sio_irq_proc0 = 1 } else { NVIC_ICER.sio_irq_proc1 = 1 }
}

// ---- the boot ROM's USB boot (docs/manifest.md §20.3) -------------------------

// hal.power.bootsel(): the boot ROM's reset_usb_boot ('U' 'B', datasheet
// §2.8.3.1.5), found as the pico-sdk's rom_func_lookup finds it: the
// halfword at 0x18 is rom_table_lookup(table, code), the one at 0x14 the
// function table. Called with no activity pin and both interfaces (the
// drive and PICOBOOT) on, it reboots through the watchdog into BOOTSEL and
// does not return; this returns only when the table has no such function.
pub fn rom_bootsel() {
    let lookup = cpu.rom_u16(0x18) as u32 | 1
    let table = cpu.rom_u16(0x14) as u32
    let f = cpu.rom_call(lookup, table, b'U' as u32 | (b'B' as u32) << 8, 0, 0)
    if f != 0 {
        _ = cpu.rom_call(f | 1, 0, 0, 0, 0)
    }
}

// hal.power.bootsel_after(ms): the RP2040's reset_usb_boot takes no delay
// and always reboots at once (datasheet §2.8.3.1.5), so there is nothing
// to arm: false. bootsel_cancel has nothing to disarm.
pub fn rom_bootsel_after(ms: u32) -> bool { false }

pub fn rom_bootsel_cancel() {}

// Memory protection (docs/manifest.md §28): each Cortex-M0+ has ARMv6-M's
// MPU with eight regions (datasheet §2.4.3), a power of two of at least 256
// bytes each; the boot ROM is the 16 KB at 0. docs/security.md §2 says why
// `[security] mpu = "guard"` is refused on this unit.
pub const PROTECT: Protect = Protect { kind: "pmsav6", regions: 8, granule: 256, rom_start: 0, rom_size: 16 * 1024 }
