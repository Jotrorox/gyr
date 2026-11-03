// mote: check
fn f() -> u8 {
    // error@+1: expected u8, found bool
    true
}
