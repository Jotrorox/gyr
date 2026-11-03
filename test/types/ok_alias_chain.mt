// mote: check
// Aliases may name aliases declared later.
type A = B
type B = u8
fn f(x: A) -> B { x }
