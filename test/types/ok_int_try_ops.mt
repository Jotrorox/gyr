// mote: check
// +? -? *? give an Option of the operand type.
fn f(a: u8) -> Option<u8> { a +? 1 }
fn g(a: u16) -> u16 {
    match a *? 2 {
        Some(v) => v,
        None => 0,
    }
}
