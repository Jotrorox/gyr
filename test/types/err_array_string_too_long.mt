// mote: check
fn f() {
    // error@+1: the string has 5 bytes but [u8; ..4] holds at most 4
    let s: [u8; ..4] = "hello"
}
