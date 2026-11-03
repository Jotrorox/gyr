// mote: check
fn f() {
    // error@+1: expected u8, found bool
    let a: [u8; 2] = [1, true]
}
