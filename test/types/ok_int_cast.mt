// mote: check
// `as` is the only conversion, in both directions.
fn widen(a: u8, b: u16) -> u16 { a as u16 + b }
fn narrow(a: u16) -> u8 { a as u8 }
fn sign(a: u8) -> i8 { a as i8 }
fn flag(b: bool) -> u8 { b as u8 }
