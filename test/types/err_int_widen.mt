// mote: check
fn f(a: u8, b: u16) -> u16 {
    // error@+1: mismatched integer types: u8 + u16; Mote never widens implicitly, convert one side with 'as'
    a + b
}
