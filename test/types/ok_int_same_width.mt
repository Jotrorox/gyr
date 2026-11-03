// mote: check
// Arithmetic and comparison on one exact-width type.
fn add(a: u8, b: u8) -> u8 { a + b }
fn less(a: i16, b: i16) -> bool { a < b && a != 0 }
fn mix(a: u32, b: u32) -> u32 { (a * b - 1) / 2 % 7 & 0xff | a ^ b }
