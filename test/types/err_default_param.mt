// mote: check
// A default is checked against its parameter's type, as an argument is.
// error@+1: expected u8, found bool
fn add(a: u8, b: u8 = true) -> u8 { a + b }

fn main() { let x = add(1) }
