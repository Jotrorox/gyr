// mote: check
fn f(a: u8) -> u8 {
    // error@+1: cannot negate u8: it is unsigned
    -a
}
