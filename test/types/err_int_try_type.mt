// mote: check
fn f(a: u8) -> u8 {
    // error@+1: expected u8, found Option<u8>
    let b: u8 = a +? 1
    b
}
