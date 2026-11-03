// mote: check
// A shift amount may be any integer; the result has the left type.
fn f(a: u16, n: u8) -> u16 { a << n >> 1 }
