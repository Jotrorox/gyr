// mote: check
// A function is a value of a fn type, and is called directly.
fn inc(x: u8) -> u8 { x +% 1 }
fn apply(f: fn(u8) -> u8, x: u8) -> u8 { f(x) }
fn g() -> u8 { apply(inc, 1) }
