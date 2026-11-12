// mote: check --std ../../../std
// A second stage that does not fit below the vector table (docs/manifest.md
// §16.6): [target] boot2 picks the first by default, so this part's is
// the 300-byte one (badboot2c.mt: the other).
use hal.device.{Arch, Boot2, Cortex, Device, Io, Memory, Region}

pub const DEVICE: Device = Device {
    name: "badboot2b",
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

const BIG: [u8; 300] = [0; 300]

// error@+1: BOOT2 'big' is 300 bytes; it goes at the start of flash, 0x10000000, and must fit below the vector table at 0x10000100
pub const BOOT2: [Boot2; 1] = [
    Boot2 { name: "big", image: BIG[0..300], code: 0, load: 0x20000000, crc: false },
]

fn main() -> never {
    loop {}
}
