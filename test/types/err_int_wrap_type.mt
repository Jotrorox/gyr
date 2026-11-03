// mote: check
fn f(a: u8, b: u8) -> u16 {
    // error@+1: expected u16, found u8; Mote never converts integers implicitly, write 'as u16'
    let c: u16 = a +% b
    c
}
