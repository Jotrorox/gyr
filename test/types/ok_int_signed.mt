// mote: check
// Signed negation and the bitwise complement.
fn neg(a: i16) -> i16 { -a }
fn flip(a: u8) -> u8 { ~a & 0x0f }
fn abs(a: i8) -> i8 { if a < 0 { -a } else { a } }
