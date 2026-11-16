// mote: check --std ../../../std
// A made-up RV32 part whose RISCV facts are wrong (docs/manifest.md §24):
// a misplaced letter in the ISA, a controller and a cycle table that do not
// exist, an alignment that is no power of two, more lines than mcause
// numbers, a boot address outside the code and an unaligned stack, the
// reset not first in VECTORS, and an interrupt matrix whose registers are
// not in the I/O space.
use hal.device.{Arch, Caps, Core, Device, Exec, Io, IrqMatrix, Memory, Mirror, PowerMode, Region, Riscv, Sleep, Wake}

pub const DEVICE: Device = Device {
    name: "badrv",
    arch: Arch.Rv32,
    osc: 40.mhz(),
    clock: 160.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x42000000, size: 0x10000, page: 4096 },
    sram: Memory { start: 0x3FC80000, size: 0x10000, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x60000000, bit_end: 0x60000000, end: 0x60100000 },
    reserved: 0,
}

pub const CAPS: Caps = Caps {
    softfloat: true,
    softfloat64: true,
    fpu32: false,
    fpu64: false,
    exact_timing: false,
    datastacks: true,
    dma: false,
    cores: 1,
    programs: "",
    radio: false,
    usb: false,
}

pub const VECTORS: [Str; 3] = ["SRC0", "RESET", "SRC1"]

pub const MEMORY: [Region; 2] = [
    Region { name: "irom", start: 0x42000000, size: 0x10000, access: "rx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "dram", start: 0x3FC80000, size: 0x10000, access: "rw", cost: 1, wait: 0, miss: 0, line: 0 },
]

pub const RISCV: Riscv = Riscv {
    isa: "rv32icm",
    atomics: "masked",
    irqc: "plic",
    lines: 40,
    vector_align: 100,
    boot: 0x3FC80000,
    stack: 0x3FC8FFF8,
    timing: "fast",
}

pub const IRQ_MATRIX: IrqMatrix = IrqMatrix {
    map: 0x600C2000,
    enable: 0x600C2104,
    kind: 0x600C2108,
    clear: 0x600C210C,
    priority: 0x600C2114,
    threshold: 0x600C2194,
}

fn main() {}
