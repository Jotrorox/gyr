// mote: check
// A literal on either side takes the other side's type.
fn f(a: u8) -> u8 { 1 + a }
fn g(a: u16) -> bool { 0 < a && a == 7 }
fn h() -> u8 { 1 + 2 * 3 }
