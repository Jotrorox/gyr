// mote: check --std ../../../std
// CORTEX of the wrong type on an ARMv6-M part (docs/manifest.md §16).
use hal.device.{Arch, Device, Io, Memory}

pub const DEVICE: Device = Device {
    name: "badcm4",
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

pub const VECTORS: [Str; 1] = ["RESET"]
pub const CORTEX: u8 = 1
