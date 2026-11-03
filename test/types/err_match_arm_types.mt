// mote: check
fn f(x: u8) -> u8 {
    match x {
        0 => 1,
        // error@+1: the branches have different types: u8 and bool
        _ => true,
    }
}
