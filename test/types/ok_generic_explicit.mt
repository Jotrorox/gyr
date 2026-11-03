// mote: check
// Explicit generic arguments, and generics inferred from the result.
fn zero<T: Int>() -> T { 0 }
fn f() -> u16 {
    let a = zero<u16>()
    let b: u16 = zero()
    a + b
}
