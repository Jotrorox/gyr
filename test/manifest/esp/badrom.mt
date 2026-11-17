// mote: check --std ../../../std
// A made-up RV32 part whose mask ROM is wrong (docs/manifest.md §30): a
// file name with a directory, a SHA-256 that is not 64 hexadecimal digits,
// a region that does not exist, a writable one, and a mirror. Each rule
// broken is an error at the constant.
use hal.device.{Arch, Caps, Device, Io, MaskRom, Memory, Mirror, Region, Riscv}

pub const DEVICE: Device = Device {
    name: "badrom",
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

pub const MEMORY: [Region; 5] = [
    Region { name: "irom", start: 0x42000000, size: 0x10000, access: "rx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "dram", start: 0x3FC80000, size: 0x10000, access: "rw", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "rom", start: 0x40000000, size: 0x10000, access: "rx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "drom", start: 0x3FF00000, size: 0x10000, access: "r", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "lp", start: 0x50000000, size: 0x4000, access: "rwx", cost: 1, wait: 0, miss: 0, line: 0 },
]

pub const VECTORS: [Str; 3] = ["RESET", "SRC0", "SRC1"]

pub const RISCV: Riscv = Riscv {
    isa: "rv32imc",
    atomics: "masked",
    irqc: "none",
    lines: 0,
    vector_align: 256,
    boot: 0x42000020,
    stack: 0x3FC90000,
    timing: "c3",
}

pub const MIRRORS: [Mirror; 1] = [
    Mirror { region: "drom", of: "rom" },
]

pub const MASK_ROM: MaskRom = MaskRom {
    file: "roms/badrom.elf",
    sha256: "19AC22E0",
    regions: ["rom", "flash", "dram", "drom"],
}

fn main() {}
