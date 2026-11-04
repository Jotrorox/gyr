// mote: check
// An array length takes a value parameter (<N: usize>), not a type one.
// error@+1: 'T' is a type parameter; an array length takes a value parameter, as in <N: usize>
fn fill<T>(x: u8) -> [u8; T] { [x; 4] }
