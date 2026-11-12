// mote: check --std ../../../std
// An AVR part that declares a Cortex-M core and the wrong CORTEX
// (docs/manifest.md §16).
use hal.device.{Arch, Cortex, Device, Io, Memory}

pub const DEVICE: Device = Device {
    name: "badavr",
    arch: Arch.Avr25,
    osc: 8.mhz(),
    clock: 1.mhz(),
    signature: [0x1E, 0x91, 0x08],
    flash: Memory { start: 0, size: 2048, page: 32 },
    sram: Memory { start: 0x60, size: 128, page: 0 },
    eeprom: Memory { start: 0, size: 128, page: 4 },
    io: Io { base: 0x20, bit_end: 0x40, end: 0x60 },
    reserved: 2,
}

pub const VECTORS: [Str; 2] = ["", "INT0"]

pub const CORTEX: Cortex = Cortex {
    prio_bits: 2,
    irqs: 1,
    vectors: 0,
    stacks: [0x100],
    systick_ref: 0.hz(),
    cpuid: 0,
    launch: "",
}
