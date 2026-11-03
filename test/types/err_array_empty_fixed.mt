// mote: check
fn f() {
    // error@+1: [] is empty but [u8; 4] has 4 elements
    let a: [u8; 4] = []
}
