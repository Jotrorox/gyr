// mote: check
fn f(o: Option<u8>) -> u8 {
    // error@+1: this pattern can fail; use 'if let' or 'match'
    let Some(v) = o
    v
}
