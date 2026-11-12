// mote: check
// The module of the package stdlib/drivers/meter: its src/.

pub const ADDR: u8 = 0x40

pub fn read(raw: u16) -> u16 { raw >> 2 }
