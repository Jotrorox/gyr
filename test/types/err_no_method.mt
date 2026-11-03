// mote: check
fn f(x: u8) -> u8 {
    // error@+1: u8 has no method 'frob'
    x.frob()
}
