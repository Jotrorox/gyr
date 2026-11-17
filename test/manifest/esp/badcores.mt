// mote: check --std ../../../std
// A made-up two-core RV32 part whose cores are wrong (docs/manifest.md
// §25): a name no core block can write, two cores of one name, a bad ISA
// string, no clock, a ram that is no RAM and a code region that does not
// execute, a region it reaches that does not exist, a tier no preset has
// and one above the part's, a peripheral that is no block and one given
// to both cores, more cores than CAPS says.
use hal.device.{Arch, Block, Caps, Core, Device, Exec, Io, IrqMatrix, Memory, Mirror, PowerMode, Region, Riscv, Sleep, Wake}

pub const DEVICE: Device = Device {
    name: "badcores",
    arch: Arch.Rv32,
    osc: 40.mhz(),
    clock: 160.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x42000000, size: 0x10000, page: 4096 },
    sram: Memory { start: 0x40800000, size: 0x10000, page: 0 },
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
    cores: 3,
    programs: "",
    radio: false,
    usb: false,
}

pub const VECTORS: [Str; 3] = ["RESET", "SRC0", "SRC1"]

pub const MEMORY: [Region; 4] = [
    Region { name: "flash", start: 0x42000000, size: 0x10000, access: "rx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "hp_sram", start: 0x40800000, size: 0x10000, access: "rwx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "rom", start: 0x40000000, size: 0x1000, access: "r", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "lp_sram", start: 0x50000000, size: 0x4000, access: "rwx", cost: 1, wait: 0, miss: 0, line: 0 },
]

pub const BLOCKS: [Block; 2] = [
    Block { model: "espregs", name: "PMU", base: 0x600B0000, size: 0x400, cost: 1, wait: 0, params: [] },
    Block { model: "espregs", name: "LP_IO", base: 0x600B2000, size: 0x400, cost: 1, wait: 0, params: [] },
]

pub const RISCV: Riscv = Riscv {
    isa: "rv32imac",
    atomics: "native",
    irqc: "none",
    lines: 0,
    vector_align: 256,
    boot: 0x42000020,
    stack: 0x40810000,
    timing: "c3",
}

pub const CORES: [Core; 2] = [
    Core { name: "hp-0", isa: "rv32imac", atomics: "native", clock: 160.mhz(), ram: "hp_sram", code: "flash", reaches: ["hp_sram", "flash", "nowhere"], vectors: 0, boot: "reset", via: "", tier: 4, exec: Exec.Full, peripherals: ["PMU", "UART9"] },
    Core { name: "hp-0", isa: "rv32x", atomics: "native", clock: 0.hz(), ram: "rom", code: "rom", reaches: ["lp_sram"], vectors: 0, boot: "reset", via: "", tier: 3, exec: Exec.Micro, peripherals: ["PMU"] },
]

fn main() {}
