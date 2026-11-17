// mote: check --std ../../../std
// A made-up four-core RV32 part whose cores start wrongly (docs/manifest.md
// §25): a reset core with something to start it, a core loaded by
// itself, the first core loaded, a core loaded by a loaded one, a loaded
// core with nothing to start it, a loader that cannot reach the code it
// copies, a core that does not reach its own ram, and a first core of
// another ISA than RISCV's.
use hal.device.{Arch, Block, Caps, Core, Device, Exec, Io, IrqMatrix, Memory, Mirror, PowerMode, Region, Riscv, Sleep, Wake}

pub const DEVICE: Device = Device {
    name: "badboot",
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
    cores: 4,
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

pub const CORES: [Core; 4] = [
    Core { name: "hp", isa: "rv32imc", atomics: "masked", clock: 160.mhz(), ram: "hp_sram", code: "flash", reaches: ["hp_sram", "flash"], vectors: 0, boot: "loaded_by(lp)", via: "PMU", tier: 2, exec: Exec.Full, peripherals: [] },
    Core { name: "lp", isa: "rv32imac", atomics: "native", clock: 20.mhz(), ram: "lp_sram", code: "lp_sram", reaches: ["lp_sram"], vectors: 0, boot: "reset", via: "PMU", tier: 0, exec: Exec.Micro, peripherals: [] },
    Core { name: "aux", isa: "rv32imac", atomics: "native", clock: 20.mhz(), ram: "lp_sram", code: "lp_sram", reaches: ["flash"], vectors: 0, boot: "loaded_by(aux)", via: "PMU", tier: 0, exec: Exec.Micro, peripherals: [] },
    Core { name: "dsp", isa: "rv32imac", atomics: "native", clock: 20.mhz(), ram: "lp_sram", code: "lp_sram", reaches: ["lp_sram"], vectors: 0, boot: "loaded_by(lp)", via: "", tier: 0, exec: Exec.Micro, peripherals: [] },
]

fn main() {}
