// mote: check --std ../../../std
// A made-up RV32 part whose regions, power modes and kinds are wrong
// (docs/manifest.md §17, §24.2, §26): a mirror of a region of another
// size, a mirror of a mirror, a power mode SLEEP does not list, a mode
// listed twice, a kept region that is no RAM, a radio and an accelerator
// that do not exist, and RADIO on a part whose CAPS.radio is false.
use hal.device.{Arch, Caps, Core, Device, Exec, Io, IrqMatrix, Memory, Mirror, PowerMode, Region, Riscv, Sleep, Wake}

pub const DEVICE: Device = Device {
    name: "badpower",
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

pub const RISCV: Riscv = Riscv {
    isa: "rv32imac",
    atomics: "native",
    irqc: "none",
    lines: 0,
    vector_align: 256,
    boot: 0x42000020,
    stack: 0x3FC90000,
    timing: "c3",
}

pub const MIRRORS: [Mirror; 3] = [
    Mirror { region: "drom", of: "irom" },
    Mirror { region: "lp", of: "dram" },
    Mirror { region: "dram", of: "drom" },
]

pub enum Mode { Idle, DeepSleep }
pub const SRC0: Wake = Wake { vector: 1 }
pub const SLEEP: [Sleep; 2] = [
    Sleep { mode: "Idle", wake_on: [SRC0] },
    Sleep { mode: "DeepSleep", wake_on: [SRC0] },
]
pub const POWER: [PowerMode; 4] = [
    PowerMode { mode: "Nap", keeps: [], reset_on_wake: false },
    PowerMode { mode: "DeepSleep", keeps: ["lp", "irom", "flash"], reset_on_wake: true },
    PowerMode { mode: "DeepSleep", keeps: [], reset_on_wake: true },
    PowerMode { mode: "Idle", keeps: ["dram"], reset_on_wake: false },
]

pub const RADIO: [Str; 2] = ["wifi", "lora"]
pub const ACCEL: [Str; 3] = ["sha", "sha", "fft"]

fn main() {}
