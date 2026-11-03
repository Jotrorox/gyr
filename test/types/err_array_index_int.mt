// mote: check
fn f(x: u8) -> u8 {
    // error@+1: cannot index u8
    x[0]
}
