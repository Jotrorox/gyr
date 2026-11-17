// mote: check --std ../../../std
// atomics = "native" on a core without the A extension (docs/manifest.md
// §24.1): Atomic<T> would need lr.w and sc.w.
use hal.device.{Arch, Caps, Core, Device, Exec, Io, IrqMatrix, Memory, Mirror, PowerMode, Region, Riscv, Sleep, Wake}

pub const DEVICE: Device = Device {
    name: "badatomic",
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

pub const MEMORY: [Region; 4] = [
    Region { name: "irom", start: 0x42000000, size: 0x10000, access: "rx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "drom", start: 0x3C000000, size: 0x10000, access: "r", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "dram", start: 0x3FC80000, size: 0x10000, access: "rw", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "lp", start: 0x50000000, size: 0x4000, access: "rwx", cost: 1, wait: 0, miss: 0, line: 0 },
]

pub const VECTORS: [Str; 3] = ["RESET", "SRC0", "SRC1"]

// error@+1: RISCV.atomics is "native", and rv32imc has no A extension: write "masked" (Atomic<T> masks interrupts)
pub const RISCV: Riscv = Riscv {
    isa: "rv32imc",
    atomics: "native",
    irqc: "none",
    lines: 0,
    vector_align: 256,
    boot: 0x42000020,
    stack: 0x3FC90000,
    timing: "c3",
}

fn main() {}
