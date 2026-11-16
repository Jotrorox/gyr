// rv32e: the RV32 backend's test part for the E subset, in the shape of the
// CH32V003: RV32EC (16 registers, no M, no A), 16 KB of flash and 2 KB of RAM
// (docs/manifest.md §24.3). No part is this one: it exercises RV32E in
// the simulator and in bench/ only (the plan's words for the CH32V003).
// Its peripherals are periph.mt, the RP2040's blocks, and its registers
// the RP2040's regs.mt.

use hal.device.{Arch, Caps, Device, Io, IrqEnables, Memory, Region, Reset, Riscv}

pub const DEVICE: Device = Device {
    name: "rv32e",
    arch: Arch.Rv32,
    osc: 6_500.khz(),
    clock: 125.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x10000000, size: 16 * 1024, page: 256 },
    sram: Memory { start: 0x20000000, size: 2 * 1024, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x14000000, bit_end: 0x14000000, end: 0xE0100000 },
    reserved: 0,
}

// 2 KB of RAM: no room for a [memory] data region, so no data stacks and
// the micro executor.
pub const CAPS: Caps = Caps {
    softfloat: false,
    softfloat64: false,
    fpu32: false,
    fpu64: false,
    exact_timing: true,
    datastacks: false,
    dma: true,
    cores: 1,
    programs: "",
    radio: false,
    usb: false,
}

// The core (docs/manifest.md §24): 16 registers, multiply and divide by
// the backend's routines, atomics = "masked"; Xh3irq over the RP2040's 32 interrupts.
// VECTORS[1 + n] is external interrupt n (periph.mt).
pub const RISCV: Riscv = Riscv {
    isa: "rv32ec",
    atomics: "masked",
    irqc: "xh3irq",
    lines: 0,
    vector_align: 4,
    boot: 0x10000000,
    stack: 0x20000800,
    timing: "hazard3",
}

// Its HAL is the Arm family's (docs/manifest.md §24.4): the enables it
// writes at the NVIC's words become Xh3irq's, and a store of TRIGGER to the
// watchdog's CTRL (its set alias) resets the part.
pub const IRQ_ENABLES: IrqEnables = IrqEnables { set: 0xE000E100, clear: 0xE000E180 }
pub const RESET: Reset = Reset { reg: 0x4005A000, value: 0x80000000 }

// The memory map: zero-wait flash and the SRAM.
pub const MEMORY: [Region; 2] = [
    Region { name: "flash", start: 0x10000000, size: 16 * 1024, access: "rx", cost: 2, wait: 0, miss: 0, line: 0 },
    Region { name: "sram", start: 0x20000000, size: 2 * 1024, access: "rwx", cost: 2, wait: 0, miss: 0, line: 0 },
]
