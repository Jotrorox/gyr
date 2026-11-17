// mote: check --std ../../../std
// SIM_BLOCKS (docs/manifest.md §31): blocks only the simulator has, read
// with BLOCKS' checks: one overlapping a block of BLOCKS, one outside the
// I/O space, and a third that is right.
use hal.device.{Arch, Block, Cortex, Device, Io, Memory, Param, Region}

pub const DEVICE: Device = Device {
    name: "badsimblocks",
    arch: Arch.ArmV6m,
    osc: 8.mhz(),
    clock: 48.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x10000000, size: 0x1000, page: 256 },
    sram: Memory { start: 0x20000000, size: 512, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x40000000, bit_end: 0x40000000, end: 0x50000000 },
    reserved: 0,
}

pub const VECTORS: [Str; 16] = ["RESET", "NMI", "HARDFAULT", "", "", "", "", "", "", "", "SVCALL", "", "", "PENDSV", "SYSTICK", "NET"]

pub const CORTEX: Cortex = Cortex {
    prio_bits: 2,
    irqs: 1,
    vectors: 0x10000000,
    stacks: [0x20000200],
    systick_ref: 0.hz(),
    cpuid: 0x410CC601,
    launch: "",
}

pub const MEMORY: [Region; 2] = [
    Region { name: "flash", start: 0x10000000, size: 0x1000, access: "rx", cost: 2, wait: 1, miss: 0, line: 0 },
    Region { name: "sram", start: 0x20000000, size: 512, access: "rwx", cost: 2, wait: 0, miss: 0, line: 0 },
]

pub const BLOCKS: [Block; 1] = [
    Block { model: "testio", name: "IO", base: 0x40000000, size: 0x100, cost: 2, wait: 0, params: [] },
]

// error@+2: SIM_BLOCKS: 'NET' overlaps 'IO'
// error@+1: SIM_BLOCKS: 'FAR' at 0x60000000, 4096 bytes, cost 2: a block lies in the I/O space 0x40000000..0x4FFFFFFF and costs at least 1
pub const SIM_BLOCKS: [Block; 3] = [
    Block { model: "netdev", name: "NET", base: 0x40000080, size: 0x1000, cost: 2, wait: 0, params: [Param { key: "irq", value: 0 }] },
    Block { model: "netdev", name: "FAR", base: 0x60000000, size: 0x1000, cost: 2, wait: 0, params: [] },
    Block { model: "netdev", name: "OK", base: 0x40001000, size: 0x1000, cost: 2, wait: 0, params: [Param { key: "irq", value: 0 }] },
]
