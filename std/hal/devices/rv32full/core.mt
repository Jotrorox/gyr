// rv32full: the RV32 backend's test part with everything, in the shape of the
// RP2350's Hazard3: RV32IMAC with Zba, Zbb, Zbs and Zbkb, Xh3irq, Hazard3's cycles
// (docs/manifest.md §24.3). No part is this one: the RP2350's
// manifest describes the real one (Phase 3 task 49).
// Its peripherals are periph.mt, the RP2040's blocks, and its registers
// the RP2040's regs.mt.

use hal.device.{Arch, Caps, Device, Io, IrqEnables, Memory, Protect, Region, Reset, Riscv}

pub const DEVICE: Device = Device {
    name: "rv32full",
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

// 264 KB of RAM and DMA; code runs from flash behind a cache, so cycle
// counts are bounded, not exact (#[ram] code is exact).
pub const CAPS: Caps = Caps {
    softfloat: false,
    softfloat64: false,
    fpu32: false,
    fpu64: false,
    exact_timing: false,
    datastacks: true,
    dma: true,
    cores: 1,
    programs: "pio",
    radio: false,
    usb: false,
}

// The core (docs/manifest.md §24): A and the bit manipulation extensions; Xh3irq
// over the RP2040's 32 interrupts.
// VECTORS[1 + n] is external interrupt n (periph.mt).
pub const RISCV: Riscv = Riscv {
    isa: "rv32imac_zba_zbb_zbs_zbkb",
    atomics: "native",
    irqc: "xh3irq",
    lines: 0,
    vector_align: 4,
    boot: 0x10000000,
    stack: 0x20042000,
    timing: "hazard3",
}

// Its HAL is the Arm family's (docs/manifest.md §24.4): the enables it
// writes at the NVIC's words become Xh3irq's, and a store of TRIGGER to the
// watchdog's CTRL (its set alias) resets the part.
pub const IRQ_ENABLES: IrqEnables = IrqEnables { set: 0xE000E100, clear: 0xE000E180 }
pub const RESET: Reset = Reset { reg: 0x4005A000, value: 0x80000000 }

// The memory map: the flash behind a cache of 8-byte lines whose miss
// costs 48 cycles, as the RP2040's XIP has it, and the SRAM.
pub const MEMORY: [Region; 2] = [
    Region { name: "xip", start: 0x10000000, size: 2 * 1024 * 1024, access: "rx", cost: 2, wait: 0, miss: 48, line: 8 },
    Region { name: "sram", start: 0x20000000, size: 264 * 1024, access: "rwx", cost: 2, wait: 0, miss: 0, line: 0 },
]

// Memory protection (docs/manifest.md §28, docs/security.md §10): Hazard3's
// PMP as the RP2350 configures it (its datasheet's Hazard3 table: eight
// configurable entries, a granule of 32 bytes, NAPOT matching only, no
// TOR); its three hardwired entries are not locked, so machine mode does
// not see them. No boot ROM is called.
pub const PROTECT: Protect = Protect { kind: "pmp-napot", regions: 8, granule: 32, rom_start: 0, rom_size: 0 }
