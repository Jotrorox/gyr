// mote: check
fn f() -> u8 {
    // error@+1: integer literal 256 does not fit in u8
    let a: u8 = 256
    a
}
