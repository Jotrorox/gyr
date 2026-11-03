// mote: check
// S2: a reference to a local cannot be returned.
fn dangle() -> &u8 {
    let x: u8 = 1
    // error@+1: cannot return a reference to local 'x' from 'dangle': it ends when 'dangle' returns
    &x
}
