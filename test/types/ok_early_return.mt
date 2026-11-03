// mote: check
// Early returns and a value at the end.
fn f(x: u8) -> u8 {
    if x > 3 { return 0 }
    x
}
fn g(x: u8) -> u8 {
    return x +% 1
}
