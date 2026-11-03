// mote: check
fn f(b: bool) -> u8 {
    // error@+1: match on bool does not cover false
    match b {
        true => 1,
    }
}
