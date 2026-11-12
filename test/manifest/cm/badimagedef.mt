// mote: check --std ../../../std
// An IMAGE_DEF block the RP2350's boot ROM would not accept: its LAST
// item does not count the item before it (docs/manifest.md §20.2).
use hal.device.{Arch, Cortex, Device, ImageDef, Io, Memory, Region}

pub const DEVICE: Device = Device {
    name: "badimagedef",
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

// error@+1: IMAGE_DEF is no metadata block the boot ROM accepts: its LAST item's size is not the words of the items before it
pub const IMAGE_DEF: ImageDef = ImageDef { words: [0xFFFFDED3, 0x10210142, 0x000002FF, 0, 0xAB123579], within: 4096 }

fn main() -> never {
    loop {}
}
