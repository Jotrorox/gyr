// mote: check
fn f(a: u8) -> u8 {
    // error@+1: expected bool, found u8
    if a { 1 } else { 0 }
}
