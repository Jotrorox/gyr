// The RP2350's RISC-V core section (docs/manifest.md §24.10, Phase 3 task
// 49): the part when the boot ROM starts its two Hazard3 cores instead of
// the Cortex-M33s, which an IMAGE_DEF saying RISC-V asks for. [target] arch
// = "riscv" in mote.toml (--target rp2350-riscv) loads this file in place
// of core.mt; the memory map, the peripherals, the clock tree and the HAL's
// hooks are manifest.mt's and the registers regs.mt's, the same for both
// (datasheet §3.8: the Hazard3 cores see the bus as the M33s do). What
// differs is the core: RV32IMAC with Zba, Zbb, Zbs and Zbkb (datasheet
// §3.8.1), the Xh3irq controller over the same 52 interrupts (§3.8.4),
// Hazard3's cycles, no FPU; the vector table becomes the trap entry the
// RV32 backend emits (docs/rv32.md §4), and the boot ROM finds the image
// by an IMAGE_DEF with the RISC-V flag and enters it at its ENTRY_POINT.

use hal.device.{Arch, Caps, Device, Executor, ImageDef, IrqEnables, Io, Launch, Memory, Reset, Riscv, Uf2, Wake}

// The same part and clock tree as core.mt's: 150 MHz from PLL_SYS,
// started on the ring oscillator; its name is the one the command line
// gives it (--target rp2350-riscv), so tools and messages tell the two
// core sections apart.
pub const DEVICE: Device = Device {
    name: "rp2350-riscv",
    arch: Arch.Rv32,
    osc: 11_000.khz(),
    clock: 150.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x10000000, size: 4 * 1024 * 1024, page: 256 },
    sram: Memory { start: 0x20000000, size: 520 * 1024, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x40000000, bit_end: 0x40000000, end: 0xE0100000 },
    reserved: 0,
}

// The capability set (docs/manifest.md §17): core.mt's less the FPU, which
// the Hazard3 cores do not have: f32 is software here (softfloat).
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

// The core (docs/manifest.md §24): Hazard3's ISA with the A extension
// (lr.w/sc.w and the AMOs, datasheet §3.8.1.4) and the four bit
// manipulation extensions; Xh3irq, whose sources are the interrupts
// themselves; mtvec in direct mode needs 4-byte alignment. The core enters
// the image at its start (the IMAGE_DEF's ENTRY_POINT below says so), and
// core 0's stack is SCRATCH_Y's top, as core.mt's CORTEX.stacks[0].
pub const RISCV: Riscv = Riscv {
    isa: "rv32imac_zba_zbb_zbs_zbkb",
    atomics: "native",
    irqc: "xh3irq",
    lines: 0,
    vector_align: 4,
    boot: 0x10000000,
    stack: 0x20082000,
    timing: "hazard3",
}

// Core 1 waits in the boot ROM for the same FIFO handshake as on the Arm
// cores (datasheet §5.3; the vector table word becomes its mtvec), which
// manifest.mt's core_launch runs; its stack is SCRATCH_X's top
// (docs/cores.md §6).
pub const LAUNCH: Launch = Launch { method: "sio-fifo", stacks: [0x20082000, 0x20081000] }

// The Arm family's HAL on these cores (docs/manifest.md §24.4): it writes
// the NVIC's enable words, NVIC_ISERn and NVIC_ICERn, which the backend
// turns into Xh3irq's meiea; the part resets itself by the watchdog's
// TRIGGER (CTRL bit 31, written through the set alias), after which the
// boot ROM starts this image again on the Hazard3 cores.
pub const IRQ_ENABLES: IrqEnables = IrqEnables { set: 0xE000E100, clear: 0xE000E180 }
pub const RESET: Reset = Reset { reg: 0x400DA000, value: 0x80000000 }

// The interrupt sources (docs/manifest.md §24): VECTORS[0] is the reset
// and VECTORS[1 + n] interrupt n of datasheet §3.2, external interrupt n
// of Xh3irq, named as core.mt names them (TIMER0's as TIMER_IRQ_0..3, the
// SIO FIFO's as SIO_IRQ_PROC0); "" is reserved.
pub const VECTORS: [Str; 53] = [
    "RESET",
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

// The priority executors' interrupts (docs/manifest.md §21): two spare
// interrupts, which the full executor's clock names; the RV32 backend
// builds no priority executor (docs/rv32.md §10), so they are read and not
// checked (docs/manifest.md §24.4).
pub const EXECUTORS: [Executor; 2] = [
    Executor { level: "high", vector: "SPARE_IRQ_1", priority: 0x40 },
    Executor { level: "mid", vector: "SPARE_IRQ_0", priority: 0x80 },
]

// The wake sources, after their vectors (docs/manifest.md §9).
pub const TIMER_IRQ_0: Wake = Wake { vector: 1 }
pub const TIMER_IRQ_1: Wake = Wake { vector: 2 }
pub const TIMER_IRQ_2: Wake = Wake { vector: 3 }
pub const TIMER_IRQ_3: Wake = Wake { vector: 4 }
pub const TIMER1_IRQ_0: Wake = Wake { vector: 5 }
pub const TIMER1_IRQ_1: Wake = Wake { vector: 6 }
pub const TIMER1_IRQ_2: Wake = Wake { vector: 7 }
pub const TIMER1_IRQ_3: Wake = Wake { vector: 8 }
pub const PWM_IRQ_WRAP_0: Wake = Wake { vector: 9 }
pub const PWM_IRQ_WRAP_1: Wake = Wake { vector: 10 }
pub const DMA_IRQ_0: Wake = Wake { vector: 11 }
pub const DMA_IRQ_1: Wake = Wake { vector: 12 }
pub const DMA_IRQ_2: Wake = Wake { vector: 13 }
pub const DMA_IRQ_3: Wake = Wake { vector: 14 }
pub const USBCTRL_IRQ: Wake = Wake { vector: 15 }
pub const PIO0_IRQ_0: Wake = Wake { vector: 16 }
pub const PIO0_IRQ_1: Wake = Wake { vector: 17 }
pub const PIO1_IRQ_0: Wake = Wake { vector: 18 }
pub const PIO1_IRQ_1: Wake = Wake { vector: 19 }
pub const PIO2_IRQ_0: Wake = Wake { vector: 20 }
pub const PIO2_IRQ_1: Wake = Wake { vector: 21 }
pub const IO_IRQ_BANK0: Wake = Wake { vector: 22 }
pub const IO_IRQ_QSPI: Wake = Wake { vector: 24 }
pub const SIO_IRQ_PROC0: Wake = Wake { vector: 26 }
pub const SIO_IRQ_BELL: Wake = Wake { vector: 27 }
pub const SIO_IRQ_MTIMECMP: Wake = Wake { vector: 30 }
pub const CLOCKS_IRQ: Wake = Wake { vector: 31 }
pub const SPI0_IRQ: Wake = Wake { vector: 32 }
pub const SPI1_IRQ: Wake = Wake { vector: 33 }
pub const UART0_IRQ: Wake = Wake { vector: 34 }
pub const UART1_IRQ: Wake = Wake { vector: 35 }
pub const ADC_IRQ_FIFO: Wake = Wake { vector: 36 }
pub const I2C0_IRQ: Wake = Wake { vector: 37 }
pub const I2C1_IRQ: Wake = Wake { vector: 38 }
pub const OTP_IRQ: Wake = Wake { vector: 39 }
pub const TRNG_IRQ: Wake = Wake { vector: 40 }
pub const PROC0_IRQ_CTI: Wake = Wake { vector: 41 }
pub const PROC1_IRQ_CTI: Wake = Wake { vector: 42 }
pub const PLL_SYS_IRQ: Wake = Wake { vector: 43 }
pub const PLL_USB_IRQ: Wake = Wake { vector: 44 }
pub const POWMAN_IRQ_POW: Wake = Wake { vector: 45 }
pub const POWMAN_IRQ_TIMER: Wake = Wake { vector: 46 }
pub const SPARE_IRQ_0: Wake = Wake { vector: 47 }

// The image's metadata block (docs/manifest.md §20.2, §24.10, datasheet
// §5.9.3), which the RV32 backend puts right after the startup: the start
// marker; an IMAGE_TYPE item saying EXE, Secure, RISC-V (EXE_CPU 1, bits
// 8..10), RP2350; an ENTRY_POINT item (0x44, three words: the item, the
// first PC and the initial sp), so that the boot ROM enters at RISCV.boot
// with RISCV.stack as sp whatever its default; the LAST item (its size the
// other items' words, 4); the link (0); the end marker.
const PICOBIN_START: u32 = 0xFFFFDED3
const PICOBIN_END: u32 = 0xAB123579
const ITEM_IMAGE_TYPE: u32 = 0x42
const ITEM_ENTRY_POINT: u32 = 0x44
const ITEM_LAST: u32 = 0xFF
const IMAGE_EXE: u32 = 0x0001
const IMAGE_SECURE: u32 = 0x0020
const IMAGE_RISCV: u32 = 0x0100
const IMAGE_RP2350: u32 = 0x1000
pub const IMAGE_DEF: ImageDef = ImageDef {
    words: [
        PICOBIN_START,
        ITEM_IMAGE_TYPE | 1 << 8 | (IMAGE_EXE | IMAGE_SECURE | IMAGE_RISCV | IMAGE_RP2350) << 16,
        ITEM_ENTRY_POINT | 3 << 8,
        RISCV.boot,
        RISCV.stack,
        ITEM_LAST | 4 << 8,
        0,
        PICOBIN_END,
    ],
    within: 4096,
}

// Flashed by copy (docs/flash.md §9): the same drive (Board-ID RP2350) as
// for the Arm cores, and the UF2 family of a RISC-V image, 0xE48BFF5A
// (rp2350-riscv, datasheet §5.5.3), which the boot ROM accepts and boots by
// the IMAGE_DEF above.
pub const UF2: Uf2 = Uf2 { family: 0xE48BFF5A, board: "RP2350", volume: "RP2350" }

// hal.power.bootsel() (docs/manifest.md §20.3, §24.10): the boot ROM's
// reboot into USB boot is found through its RISC-V table entries, and the
// RV32 backend makes no boot ROM calls (docs/rv32.md §10), so it returns at
// once, as rom_bootsel does on a part whose ROM lacks the function.
pub fn rom_bootsel() {}

// hal.power.bootsel_after(ms) and bootsel_cancel(): no boot ROM call here
// either, so nothing is armed.
pub fn rom_bootsel_after(ms: u32) -> bool { false }

pub fn rom_bootsel_cancel() {}
