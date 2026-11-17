// mote: check --std ../../../std
// LAUNCH (docs/manifest.md §24.10): a RISC-V part's start method and its
// cores' stacks, checked against RISCV, MEMORY and CAPS.
use hal.device.{Arch, Caps, Device, Io, Launch, Memory, Region, Riscv}

pub const DEVICE: Device = Device {
    name: "badlaunch",
    arch: Arch.Rv32,
    osc: 12.mhz(),
    clock: 12.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x10000000, size: 0x10000, page: 256 },
    sram: Memory { start: 0x20000000, size: 0x2000, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x40000000, bit_end: 0x40000000, end: 0x50000000 },
    reserved: 0,
}

pub const CAPS: Caps = Caps {
    softfloat: true,
    softfloat64: true,
    fpu32: false,
    fpu64: false,
    exact_timing: false,
    datastacks: false,
    dma: false,
    cores: 2,
    programs: "",
    radio: false,
    usb: false,
}

pub const VECTORS: [Str; 2] = ["RESET", "IRQ0"]

pub const MEMORY: [Region; 2] = [
    Region { name: "flash", start: 0x10000000, size: 0x10000, access: "rx", cost: 1, wait: 0, miss: 0, line: 0 },
    Region { name: "sram", start: 0x20000000, size: 0x2000, access: "rwx", cost: 1, wait: 0, miss: 0, line: 0 },
]

pub const RISCV: Riscv = Riscv {
    isa: "rv32imac",
    atomics: "native",
    irqc: "xh3irq",
    lines: 0,
    vector_align: 4,
    boot: 0x10000000,
    stack: 0x20002000,
    timing: "hazard3",
}

// error@+5: LAUNCH.method is "sio-fifo", not "fifo"
// error@+4: LAUNCH.stacks[1] 0x20000FF8 is no 16-byte aligned stack top in a RAM region of MEMORY
// error@+3: LAUNCH.stacks[2] 0x20003000 is no 16-byte aligned stack top in a RAM region of MEMORY
// error@+2: LAUNCH.stacks[0] 0x20001000 is core 0's, which RISCV.stack says is 0x20002000
// error@+1: LAUNCH.stacks gives 3 stacks for the 2 cores of CAPS.cores
pub const LAUNCH: Launch = Launch { method: "fifo", stacks: [0x20001000, 0x20000FF8, 0x20003000] }

fn main() -> never {
    loop {}
}
