// mote: check
fn f(a: u8) -> u8 {
    // error@+1: '!' needs a bool, found u8; for bits write '~'
    !a
}
