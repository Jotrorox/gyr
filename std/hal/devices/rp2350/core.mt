// The RP2350's Arm core section (docs/manifest.md §20, §24.10): what the
// part is when the boot ROM starts its two Cortex-M33 cores, the default.
// [target] arch = "riscv" (--target rp2350-riscv) loads core.riscv.mt in
// place of this file: the Hazard3 pair on the same peripherals, which
// manifest.mt and regs.mt describe for both.

use hal.cpu
use hal.device.{Arch, Caps, Cortex, Device, Executor, ImageDef, Io, Memory, Protect, RomCall, Swd, Uf2, Wake}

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

// The priority executors (docs/manifest.md §21, docs/exec.md §15): the
// high one runs in PendSV, the mid one in SPARE_IRQ_0, which only a
// program's pend raises; below the device interrupts, which keep their
// reset priority 0, and above thread mode.
pub const EXECUTORS: [Executor; 2] = [
    Executor { level: "high", vector: "PENDSV", priority: 0x40 },
    Executor { level: "mid", vector: "SPARE_IRQ_0", priority: 0x80 },
]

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
// rom_cpacr: the boot ROM's start enables coprocessor 7, the redundancy
// coprocessor (RCP, datasheet §3.6.3), in each core's CPACR and leaves it
// so for the image (pico-bootrom-rp2350 src/main/arm/arm8_bootrom_rt0.S:
// "CPACR = M33_CPACR_CP7_BITS", 0x0000C000), and its functions execute
// RCP instructions (reboot's canary_entry and rcp_iequal_nodelay,
// src/main/arm/varm_apis.c): with CP7 off they take the NOCP UsageFault
// (datasheet §3.7.4.8.1), so the startup keeps those bits (docs/thumb.md
// §3).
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
    rom_cpacr: 0x0000C000,
}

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

// hal.power.bootsel_after(ms): the same reboot without NO_RETURN_ON_SUCCESS
// (flags 0x0002), which arms the watchdog and returns BOOTROM_OK (0): "by
// default this method is asynchronous ... the method will return and the
// reboot will happen this many milliseconds later" (datasheet §5.4.8.24).
// The ROM stops the watchdog, writes the BOOTSEL boot vector into
// SCRATCH2..7, loads LOAD with delay_ms * 1000 ticks and enables it
// (pico-bootrom-rp2350 src/main/arm/varm_apis.c, s_varm_hx_reboot), so a
// second call arms it again from its own time. LOAD is 24 bits of 1 µs
// ticks (pico-sdk hardware/regs/watchdog.h, WATCHDOG_LOAD_BITS 0xffffff;
// the RP2350 counts once a tick, hardware_watchdog's WATCHDOG_XFACTOR 1)
// and the ROM does not clamp, so neither may ms exceed 16 777. The vector
// is honoured on any reset but power-on (datasheet §5.2.4): a SYSRESETREQ
// meanwhile boots into BOOTSEL too.
pub fn rom_bootsel_after(ms: u32) -> bool {
    TICKS_WATCHDOG_CYCLES = XOSC / 1.mhz()
    TICKS_WATCHDOG_CTRL = 1
    let lookup = cpu.rom_u16(0x16) as u32 | 1
    let f = cpu.rom_call(lookup, b'R' as u32 | (b'B' as u32) << 8, 0x0004, 0, 0)
    if f == 0 { return false }
    let d = if ms > 16_777 { 16_777 } else { ms }
    cpu.rom_call(f | 1, 0x0002, d, 0, 0) == 0
}

// hal.power.bootsel_cancel(): CTRL.ENABLE cleared stops the countdown (the
// ROM's own first step, varm_apis.c), and SCRATCH4 cleared invalidates the
// boot vector, whose magic 0xb007c0d3 the boot ROM looks for there
// (datasheet §5.2.4), so a later reset boots the image again.
pub fn rom_bootsel_cancel() {
    WATCHDOG_CTRL = 0
    WATCHDOG_SCRATCH4 = 0
}

// ---- the part's reset (docs/manifest.md §20.4) ---------------------------------

// The trap handler, the guards' handler and hal.cpu.restart reset the part
// through this (docs/thumb.md §7). AIRCR.SYSRESETREQ will not do on this
// part: "This resets only the core on which SYSRESETREQ is asserted, and
// not the wider system" (datasheet §3.7.5, M33 AIRCR), so the boot ROM and
// then the startup would run again on clocks, PLL, SIO and blocks as the
// program left them (the board's guard self-test did not come back after
// its trap's reset, docs/hw.md §15.2). This is the pico-sdk's
// watchdog_reboot(0, 0, 0) (hardware_watchdog/watchdog.c): the watchdog
// stopped, SCRATCH4 cleared so the boot ROM takes no boot vector (a
// regular boot, datasheet §5.2.4), PSM_WDSEL selecting everything but the
// two oscillators (pico-sdk hardware/regs/psm.h: WDSEL at 0x40018008, bits
// 0x01ffffff, ROSC 0x4, XOSC 0x8), so the power-on state machine's
// sequence from the clocks on runs again (datasheet §7.4: the processor
// complex, SIO, RESETS, the clocks), then CTRL.TRIGGER (bit 31). It is not
// a chip-level reset: the watchdog's scratch registers survive it (§7.3),
// and so does SRAM's content, which holds the trap word.
reg PSM_WDSEL @0x40018008 : u32

pub fn system_reset() {
    WATCHDOG_CTRL = 0
    WATCHDOG_SCRATCH4 = 0
    PSM_WDSEL = 0x01FFFFF3
    WATCHDOG_CTRL = 0x80000000
    loop {}
}

// Memory protection (docs/manifest.md §28): each Cortex-M33 has ARMv8-M's
// MPU with eight regions (datasheet §3.7.2.1), aligned to 32 bytes; the
// boot ROM is the 32 KB at 0 (§2.2), which hal.power.bootsel() calls.
pub const PROTECT: Protect = Protect { kind: "pmsav8", regions: 8, granule: 32, rom_start: 0, rom_size: 32 * 1024 }
