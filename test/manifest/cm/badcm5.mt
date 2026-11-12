// mote: check --std ../../../std
// A sound Cortex-M core whose capability set disagrees with it and with
// its RAM (docs/manifest.md §17): two initial stacks for one core, data
// stacks in 512 bytes. --manifest prints what was read.
use hal.device.{Arch, Caps, Cortex, Device, Io, Memory, Region}

pub const DEVICE: Device = Device {
    name: "badcm5",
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

pub const VECTORS: [Str; 15] = ["RESET", "NMI", "HARDFAULT", "", "", "", "", "", "", "", "SVCALL", "", "", "PENDSV", "SYSTICK"]

pub const CORTEX: Cortex = Cortex {
    prio_bits: 2,
    irqs: 0,
    vectors: 0x10000000,
    stacks: [0x20000200, 0x20000100],
    systick_ref: 0.hz(),
    cpuid: 0x410CC601,
    launch: "",
}

pub const MEMORY: [Region; 2] = [
    Region { name: "flash", start: 0x10000000, size: 0x1000, access: "rx", cost: 2, wait: 1, miss: 0, line: 0 },
    Region { name: "sram", start: 0x20000000, size: 512, access: "rwx", cost: 2, wait: 0, miss: 0, line: 0 },
]

pub const CAPS: Caps = Caps {
    softfloat: false,
    softfloat64: false,
    fpu32: false,
    fpu64: false,
    exact_timing: true,
    datastacks: true,
    dma: false,
    cores: 1,
    programs: "",
    radio: false,
    usb: false,
}
