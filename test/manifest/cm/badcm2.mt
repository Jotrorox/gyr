// mote: check --std ../../../std
// A made-up Cortex-M part whose tables have the wrong types or name
// what ARMv6-M does not have (docs/manifest.md §16, §17).
use hal.device.{Arch, Caps, Cortex, Device, Io, Memory, Pll, Region}

pub const DEVICE: Device = Device {
    name: "badcm2",
    arch: Arch.ArmV6m,
    osc: 8.mhz(),
    clock: 48.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x10000000, size: 0x1000, page: 256 },
    sram: Memory { start: 0x20000000, size: 0x8000, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x40000000, bit_end: 0x40000000, end: 0x50000000 },
    reserved: 0,
}

pub const VECTORS: [Str; 16] = ["RESET", "", "HARDFAULT", "", "MEMFAULT", "", "", "", "", "", "SVCALL", "", "", "PENDSV", "SYSTICK", "IRQ0"]

pub const CORTEX: Cortex = Cortex {
    prio_bits: 2,
    irqs: 1,
    vectors: 0x20000000,
    stacks: [0x20008000, 0x20004000],
    systick_ref: 0.hz(),
    cpuid: 0,
    launch: "",
}

pub const MEMORY: [Region; 1] = [Region { name: "sram", start: 0x20000000, size: 0x8000, access: "rw", cost: 2, wait: 0, miss: 0, line: 0 }]

pub const BLOCKS: [u8; 1] = [1]
pub const ATOMIC: [u8; 1] = [1]
pub const ALIASES: u8 = 1

// fpu64 without fpu32; softfloat with 4 KB of flash; no core
pub const CAPS: Caps = Caps {
    softfloat: true,
    softfloat64: true,
    fpu32: false,
    fpu64: true,
    exact_timing: true,
    datastacks: true,
    dma: false,
    cores: 0,
    programs: "",
    radio: false,
    usb: false,
}

pub const PLL_SYS: Pll = Pll { refdiv: 1, fbdiv: 100, postdiv1: 5, postdiv2: 5 }
