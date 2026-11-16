// rv32noa: the RV32 backend's test part without the A extension, in the shape
// of the ESP32-C3's core: RV32IMC, its Atomic<T> read-modify-writes with
// interrupts masked, the C3's cycle table
// (docs/manifest.md §24.3). No part is this one: the ESP32-C3's
// manifest describes the real one (Phase 3 task 56).
// Its peripherals are periph.mt, the RP2040's blocks, and its registers
// the RP2040's regs.mt.

use hal.device.{Arch, Caps, Device, Io, Memory, Region, RiscV}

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
    programs: "",
    radio: false,
    usb: false,
}

// The core (docs/manifest.md §24): no A and no bit manipulation; one core,
// so atomics = "masked" is sound; Xh3irq over 32 external interrupts.
// External interrupt n is VECTORS[15 + n], the RP2040's numbering; the
// enable words are where a Cortex-M's NVIC_ISER and NVIC_ICER are, so the
// HAL's stores to them are this controller's enables; a store of TRIGGER
// to the watchdog's CTRL (its set alias) resets the part.
pub const RISCV: RiscV = RiscV {
    isa: "rv32imc",
    atomics: "masked",
    irqc: "xh3irq",
    irqs: 32,
    external: 15,
    boot: 0x10000000,
    stacks: [0x20042000],
    timing: "c3",
    irq_set: 0xE000E100,
    irq_clear: 0xE000E180,
    reset_reg: 0x4005A000,
    reset_value: 0x80000000,
}

// The memory map: zero-wait flash and the SRAM.
pub const MEMORY: [Region; 2] = [
    Region { name: "flash", start: 0x10000000, size: 2 * 1024 * 1024, access: "rx", cost: 2, wait: 0, miss: 0, line: 0 },
    Region { name: "sram", start: 0x20000000, size: 264 * 1024, access: "rwx", cost: 2, wait: 0, miss: 0, line: 0 },
]
