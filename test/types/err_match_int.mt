// mote: check
fn f(x: u8) -> u8 {
    // error@+1: match on u8 needs a '_' arm: its values cannot all be listed
    match x {
        0 => 1,
        1..255 => 2,
    }
}
