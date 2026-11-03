// mote: check
fn f() -> u8 {
    // error@+1: integer literal -1 does not fit in u8
    let a: u8 = -1
    a
}
