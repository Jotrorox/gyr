// rv32noa: the RV32 backend's test part without the A extension, in the shape
// of the ESP32-C3's core: RV32IMC, its Atomic<T> read-modify-writes with
// interrupts masked, the C3's cycle table
// (docs/manifest.md §24.3). No part is this one: the ESP32-C3's
// manifest describes the real one (Phase 3 task 56).
// Its peripherals are periph.mt, the RP2040's blocks, and its registers
// the RP2040's regs.mt.

use hal.device.{Arch, Caps, Device, Io, IrqEnables, Memory, Protect, Region, Reset, Riscv}

pub const DEVICE: Device = Device {
    name: "rv32noa",
    arch: Arch.Rv32,
    osc: 6_500.khz(),
    clock: 125.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x10000000, size: 2 * 1024 * 1024, page: 256 },
    sram: Memory { start: 0x20000000, size: 264 * 1024, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x14000000, bit_end: 0x14000000, end: 0xE0100000 },
    reserved: 0,
}

// 264 KB of RAM and DMA; the flash is read without a cache here, so
// cycle counts are exact.
pub const CAPS: Caps = Caps {
    softfloat: false,
    softfloat64: false,
    fpu32: false,
    fpu64: false,
    exact_timing: true,
    datastacks: true,
    dma: true,
    cores: 1,
    programs: "pio",
    radio: false,
    usb: false,
}

// The core (docs/manifest.md §24): no A and no bit manipulation; one core,
// so atomics = "masked" is sound; Xh3irq over the RP2040's 32 interrupts.
// VECTORS[1 + n] is external interrupt n (periph.mt).
pub const RISCV: Riscv = Riscv {
    isa: "rv32imc",
    atomics: "masked",
    irqc: "xh3irq",
    lines: 0,
    vector_align: 4,
    boot: 0x10000000,
    stack: 0x20042000,
    timing: "c3",
}

// Its HAL is the Arm family's (docs/manifest.md §24.4): the enables it
// writes at the NVIC's words become Xh3irq's, and a store of TRIGGER to the
// watchdog's CTRL (its set alias) resets the part.
pub const IRQ_ENABLES: IrqEnables = IrqEnables { set: 0xE000E100, clear: 0xE000E180 }
pub const RESET: Reset = Reset { reg: 0x4005A000, value: 0x80000000 }

// The memory map: zero-wait flash and the SRAM.
pub const MEMORY: [Region; 2] = [
    Region { name: "flash", start: 0x10000000, size: 2 * 1024 * 1024, access: "rx", cost: 2, wait: 0, miss: 0, line: 0 },
    Region { name: "sram", start: 0x20000000, size: 264 * 1024, access: "rwx", cost: 2, wait: 0, miss: 0, line: 0 },
]

// Memory protection (docs/manifest.md §28, docs/security.md §10): the
// ESP32-C3's core's PMP (its technical reference manual: sixteen entries,
// a granule of 4 bytes, TOR, NA4 and NAPOT), whose core writes mtval on
// an access fault. No boot ROM is called.
pub const PROTECT: Protect = Protect { kind: "pmp", regions: 16, granule: 4, rom_start: 0, rom_size: 0 }
