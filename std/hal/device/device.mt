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

// How an input pin is held when nothing drives it. A manifest names the
// ones its part has (the ATtiny85: `pullup`), and `input(pullup)` takes
// one (docs/exec.md §4).
pub enum Pull { Floating, Up, Down }

// What a pin interrupt is asked to detect. A manifest names the senses
// as constants (`change`, `falling`, ...); which interrupt can detect
// which is its INTERRUPTS table, and #[sense] checks a call against it
// (docs/manifest.md §9).
pub enum Edge { Low, Change, Falling, Rising }

// A source that can wake the part: its vector's number in VECTORS. A
// manifest names its wake sources after their vectors (`PCINT0`), for
// power.sleep(mode, wake_on = [...]).
pub struct Wake {
    pub vector: u8,
}

// The field that turns on a vector's interrupt: the vector's name in
// VECTORS, a register of the device and one of its fields. A manifest
// lists, in ENABLES, the enable field of every vector but the reset
// (docs/manifest.md §12); the backend checks that a program sets no
// enable of a vector it does not bind (docs/avr.md §4).
pub struct Enable {
    pub vector: Str,
    pub reg: Str,
    pub field: Str,
}

// A sleep mode, by the name of its variant of the manifest's enum Mode,
// and the sources that wake the part from it (the datasheet's table of
// sleep modes). A manifest lists every mode in its SLEEP, and
// power.sleep's wake_on is checked against it (docs/manifest.md §10).
pub struct Sleep {
    pub mode: Str,
    pub wake_on: [Wake],
}
