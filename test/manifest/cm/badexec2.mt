// mote: check --std ../../../std
// EXECUTORS (docs/manifest.md §21) with a priority the NVIC cannot hold
// (its low bits set), and a mid executor not below the high one.
use hal.device.{Arch, Cortex, Device, Executor, Io, Memory, Region}

pub const DEVICE: Device = Device {
    name: "badexec2",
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

pub const VECTORS: [Str; 16] = ["RESET", "NMI", "HARDFAULT", "", "", "", "", "", "", "", "SVCALL", "", "", "PENDSV", "SYSTICK", "SPARE"]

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

// error@+2: EXECUTORS: the high executor's priority 0x41 is not one the NVIC's 2 priority bits give, below the device interrupts' 0
// error@+1: EXECUTORS: the mid executor's priority 0x40 is not below the high one's 0x41
pub const EXECUTORS: [Executor; 2] = [
    Executor { level: "high", vector: "PENDSV", priority: 0x41 },
    Executor { level: "mid", vector: "SPARE", priority: 0x40 },
]
