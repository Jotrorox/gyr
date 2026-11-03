// mote: check
fn f(c: bool) {
    // error@+1: the branches have different types: integer literal and bool
    let v = if c { 1 } else { true }
}
