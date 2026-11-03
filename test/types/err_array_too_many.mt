// mote: check
fn f() {
    // error@+1: the array has 3 elements but [u8; ..2] holds at most 2
    let a: [u8; ..2] = [1, 2, 3]
}
