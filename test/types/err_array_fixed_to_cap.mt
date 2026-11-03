// mote: check
fn f(a: [u8; 4]) {
    // error@+1: expected [u8; ..8], found [u8; 4]
    let b: [u8; ..8] = a
}
