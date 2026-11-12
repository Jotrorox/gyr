// mote: check --std ../../../std
// A made-up Cortex-M part whose facts disagree (docs/manifest.md §16):
// the I/O ranges, a register in SRAM, the memory map, the core, the
// peripheral blocks and the atomic aliases, each refused at its constant.
use hal.device.{Alias, Arch, Atomic, Block, Cortex, Device, Io, Memory, Param, Region}

pub const DEVICE: Device = Device {
    name: "badcm",
    arch: Arch.ArmV6m,
    osc: 8.mhz(),
    clock: 48.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x10000000, size: 0x10000, page: 256 },
    sram: Memory { start: 0x20000000, size: 512, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x10000000, bit_end: 0x08000000, end: 0x50000000 },
    reserved: 0,
}

pub const VECTORS: [Str; 16] = ["RESET", "NMI", "HARDFAULT", "", "", "", "", "", "", "", "SVCALL", "", "", "PENDSV", "SYSTICK", "IRQ0"]

pub const CORTEX: Cortex = Cortex {
    prio_bits: 0,
    irqs: 40,
    vectors: 0x10000080,
    stacks: [0x20000204],
    systick_ref: 0.hz(),
    cpuid: 0,
    launch: "magic",
}

pub const MEMORY: [Region; 5] = [
    Region { name: "flash", start: 0x10000000, size: 0x10000, access: "rx", cost: 2, wait: 0, miss: 0, line: 0 },
    Region { name: "sram", start: 0x20000000, size: 512, access: "rwx", cost: 2, wait: 0, miss: 0, line: 0 },
    Region { name: "odd", start: 0x30000000, size: 16, access: "q", cost: 2, wait: 0, miss: 0, line: 0 },
    Region { name: "again", start: 0x10008000, size: 16, access: "r", cost: 2, wait: 0, miss: 0, line: 0 },
    Region { name: "cache", start: 0x30001000, size: 16, access: "r", cost: 2, wait: 0, miss: 10, line: 3 },
]

pub const BLOCKS: [Block; 4] = [
    Block { model: "x", name: "FAR", base: 0x60000000, size: 0x100, cost: 2, wait: 0, params: [] },
    Block { model: "x", name: "A", base: 0x40000000, size: 0x2000, cost: 2, wait: 0, params: [] },
    Block { model: "x", name: "B", base: 0x40001000, size: 0x100, cost: 2, wait: 0, params: [] },
    Block {
        model: "x",
        name: "MANY",
        base: 0x40010000,
        size: 0x100,
        cost: 2,
        wait: 0,
        params: [Param { key: "a", value: 1 }, Param { key: "b", value: 2 }, Param { key: "c", value: 3 }, Param { key: "d", value: 4 }, Param { key: "e", value: 5 }],
    },
]

pub reg INSRAM @0x20000010 : u32
pub reg R0 @0x40000000 : u32
pub reg R0X @0x40001000 : u32
pub reg R1 @0x40000004 : u32

pub const ATOMIC: [Atomic; 2] = [
    Atomic { start: 0x40000000, end: 0x40000000, xor: 0x1000, set: 0x2000, clear: 0x3000 },
    Atomic { start: 0x40000000, end: 0x40000008, xor: 0x1000, set: 0x2000, clear: 0x3000 },
]

pub const ALIASES: [Alias; 1] = [Alias { reg: "R0", set: "R1", clear: "R1", xor: "R1" }]
