// mote: check --std ../../std
// SLEEP (docs/manifest.md §10) says what wakes the part from each of the
// manifest's sleep modes; the manifest pass checks that it agrees with
// Mode and VECTORS, and that every wake source is named after its vector.
use hal.device.{Arch, Device, Io, Memory, Sleep, Wake}

pub const DEVICE: Device = Device {
    name: "sleepy",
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

pub const VECTORS: [Str; 4] = ["RESET", "INT0", "PCINT0", "WDT"]

pub const INT0: Wake = Wake { vector: 1 }
// error@+1: wake source PCINT0 names vector 3, which is WDT; a Wake is named after its vector
pub const PCINT0: Wake = Wake { vector: 3 }
pub const WDT: Wake = Wake { vector: 3 }

pub enum Mode { Idle, PowerDown, Standby }

// error@+4: SLEEP lists mode 'Deep', which is not a variant of Mode
// error@+3: SLEEP lists mode 'Idle' twice
// error@+2: SLEEP does not say what wakes the part from Mode.PowerDown
// error@+1: SLEEP does not say what wakes the part from Mode.Standby
pub const SLEEP: [Sleep; 3] = [
    Sleep { mode: "Idle", wake_on: [INT0, PCINT0, WDT] },
    Sleep { mode: "Deep", wake_on: [INT0] },
    Sleep { mode: "Idle", wake_on: [WDT] },
]
