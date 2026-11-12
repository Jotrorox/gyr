// mote: check --std ../../../std
// A made-up Cortex-M part whose second stage and UF2 facts are wrong
// (docs/manifest.md §16.6): a second stage whose last four bytes are not
// the CRC-32 of the others, and a UF2 drive without a Board-ID; each is
// refused at its constant.
use hal.device.{Arch, Boot2, Cortex, Device, Io, Memory, Region, Uf2}

pub const DEVICE: Device = Device {
    name: "badboot2",
    arch: Arch.ArmV6m,
    osc: 8.mhz(),
    clock: 48.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x10000000, size: 0x10000, page: 256 },
    sram: Memory { start: 0x20000000, size: 0x1000, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x40000000, bit_end: 0x40000000, end: 0x50000000 },
    reserved: 0,
}

pub const VECTORS: [Str; 16] = ["RESET", "NMI", "HARDFAULT", "", "", "", "", "", "", "", "SVCALL", "", "", "PENDSV", "SYSTICK", "IRQ0"]

pub const CORTEX: Cortex = Cortex {
    prio_bits: 2,
    irqs: 1,
    vectors: 0x10000100,
    stacks: [0x20001000],
    systick_ref: 0.hz(),
    cpuid: 0,
    launch: "",
}

pub const MEMORY: [Region; 2] = [
    Region { name: "flash", start: 0x10000000, size: 0x10000, access: "rx", cost: 2, wait: 0, miss: 0, line: 0 },
    Region { name: "sram", start: 0x20000000, size: 0x1000, access: "rwx", cost: 2, wait: 0, miss: 0, line: 0 },
]

// error@+1: BOOT2 'nocrc': its last four bytes, 0x04030201, are not the CRC-32 of the others, 0xC704DD7B, which the boot ROM checks
pub const BOOT2: [Boot2; 1] = [Boot2 { name: "nocrc", image: [0, 0, 0, 0, 1, 2, 3, 4], code: 2, load: 0x20000000, crc: true }]

// error@+1: UF2 needs the drive's Board-ID and its volume name (no '/')
pub const UF2: Uf2 = Uf2 { family: 0x12345678, board: "", volume: "X" }

fn main() -> never {
    loop {}
}
