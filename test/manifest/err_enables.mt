// mote: check --std ../../std
// ENABLES (docs/manifest.md §12): each entry names a vector of VECTORS
// (not the reset), one of the device's own registers and a field of it,
// and every vector but the reset has an entry.
use hal.device.{Arch, Device, Enable, Io, Memory}

pub const DEVICE: Device = Device {
    name: "tiny",
    arch: Arch.Avr25,
    osc: 8.mhz(),
    clock: 1.mhz(),
    signature: [0x1E, 0x93, 0x0B],
    flash: Memory { start: 0, size: 8192, page: 64 },
    sram: Memory { start: 0x0060, size: 512, page: 0 },
    eeprom: Memory { start: 0, size: 512, page: 4 },
    io: Io { base: 0x20, bit_end: 0x40, end: 0x60 },
    reserved: 2,
}

pub const VECTORS: [Str; 4] = ["RESET", "INT0", "TIMER0_OVF", "WDT"]

pub reg GIMSK @0x5B : bits(u8) { _: 6, int0: 1, _: 1 }
pub reg TIMSK @0x59 : bits(u8) { _: 1, toie0: 1, _: 6 }

// error@+5: ENABLES: register GIMSK has no field 'int1' (for vector INT0)
// error@+4: ENABLES: 'TIMSK0' is no register of tiny (for vector TIMER0_OVF)
// error@+3: ENABLES names 'NOPE', which is not in VECTORS
// error@+2: ENABLES names the reset vector, which nothing enables
// error@+1: ENABLES does not say which field enables vector 3, WDT
pub const ENABLES: [Enable; 4] = [
    Enable { vector: "INT0", reg: "GIMSK", field: "int1" },
    Enable { vector: "TIMER0_OVF", reg: "TIMSK0", field: "toie0" },
    Enable { vector: "NOPE", reg: "TIMSK", field: "toie0" },
    Enable { vector: "RESET", reg: "TIMSK", field: "toie0" },
]
