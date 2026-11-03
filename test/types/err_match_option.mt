// mote: check
fn f(o: Option<u8>) -> u8 {
    // error@+1: match on Option<u8> does not cover None
    match o {
        Some(v) => v,
    }
}
