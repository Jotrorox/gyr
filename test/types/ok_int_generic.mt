// mote: check
// A generic bounded by Int takes integer operators and literals.
fn sum<T: Int>(a: T, b: T) -> T { a + b + 0 }
fn f(x: u8, y: u8) -> u8 { sum(x, y) }
fn g(x: i32) -> i32 { sum(x, -1) }
