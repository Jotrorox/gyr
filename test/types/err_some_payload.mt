// mote: check
fn f() {
    // error@+1: expected u8, found bool
    let o: Option<u8> = Some(true)
}
