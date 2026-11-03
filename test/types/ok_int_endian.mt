// mote: check
// Endian integers convert with `as` before arithmetic.
fn host(x: u16be) -> u16 { x as u16 + 1 }
fn wire(x: u16) -> u16le { x as u16le }
