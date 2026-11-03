// The facts a device manifest states, as types. A manifest is the module
// hal.devices.NAME: it declares DEVICE, VECTORS and INTERRUPTS with the
// types below, one Pin constant per pin, and its registers with `reg`.
// The compiler reads the values after comptime has evaluated them, so a
// new part is a new manifest and nothing in the compiler changes. The
// rules are in docs/manifest.md.

// The core's instruction set, as the AVR families name it: Avr25 has no
// MUL and no JMP/CALL (8 KB of flash or less), Avr5 has both.
pub enum Arch { Avr25, Avr5 }

// A memory: where it starts in its own address space, its size in bytes,
// and the size of a programming page (0 when it has none).
pub struct Memory {
    pub start: u32,
    pub size: u32,
    pub page: u16,
}

// The I/O space, in data addresses: I/O address 0 is at base; sbi, cbi,
// sbis and sbic reach [base, bit_end); in and out reach [base, end).
// Registers between end and the start of SRAM take lds and sts.
pub struct Io {
    pub base: u16,
    pub bit_end: u16,
    pub end: u16,
}

pub struct Device {
    pub name: Str,
    pub arch: Arch,
    pub osc: Frequency,     // the internal oscillator
    pub clock: Frequency,   // the system clock with factory fuses
    pub signature: [u8; 3],
    pub flash: Memory,
    pub sram: Memory,
    pub eeprom: Memory,
    pub io: Io,
    pub reserved: u16,      // bytes at the top of SRAM the runtime keeps (the trap reason)
}

// A pin: its port letter (b'B') and bit. A function claims one by naming
// its Pin parameter in #[claim(...)]; each pin is claimed once per program.
pub struct Pin {
    pub port: u8,
    pub bit: u8,
}

// What a pin interrupt can detect.
pub struct Sense {
    pub low: bool,
    pub change: bool,
    pub falling: bool,
    pub rising: bool,
}

// A pin interrupt: its vector, what it detects, and the pins that raise
// it, in the order of their enable bits (pins[k] is mask bit k).
pub struct ExtInt {
    pub vector: Str,
    pub sense: Sense,
    pub pins: [Pin],
}
