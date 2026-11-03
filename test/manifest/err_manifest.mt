// mote: check --std ../../std
// The manifest pass checks that a device's facts agree. This file is a
// (broken) device manifest of its own: it declares DEVICE.
use hal.device.{Arch, Device, ExtInt, Io, Memory, Pin, Sense}

pub const DEVICE: Device = Device {
    name: "broken",
    arch: Arch.Avr25,
    osc: 8.mhz(),
    clock: 8.mhz(),
    signature: [0x1E, 0x00, 0x00],
    flash: Memory { start: 0, size: 2048, page: 32 },
    sram: Memory { start: 0x60, size: 128, page: 0 },
    eeprom: Memory { start: 0, size: 64, page: 4 },
    io: Io { base: 0x20, bit_end: 0x40, end: 0x60 },
    reserved: 2,
}

pub const VECTORS: [Str; 3] = ["RESET", "INT0", "PCINT0"]

pub const PA0: Pin = Pin { port: b'A', bit: 0 }
// error@+1: pins 'PA1' and 'PA0' are both port A bit 0
pub const PA1: Pin = Pin { port: b'A', bit: 0 }

// error@+1: INTERRUPTS names 'INT1', which is not in VECTORS
pub const INTERRUPTS: [ExtInt; 1] = [
    ExtInt {
        vector: "INT1",
        sense: Sense { low: false, change: true, falling: false, rising: false },
        pins: [PA0],
    },
]

reg PORTA @0x3B : bits(u8) { pa0..pa7: 1 }
// error@+1: register 'DDRA' at 0x003B overlaps 'PORTA' at 0x003B
reg DDRA @0x3B : bits(u8) { dda0..dda7: 1 }
// error@+1: register 'SRAM0' at 0x0060 is outside the I/O memory of broken, 0x0020..0x005F
reg SRAM0 @0x60 : u8
// error@+1: register 'R0' at 0x0000 is outside the I/O memory of broken, 0x0020..0x005F
reg R0 @0 : u8
