// mote: check
fn f(o: Option<u8>) -> u8 {
    // error@+1: expected u8, found Option<u8>
    let y: u8 = o
    y
}
