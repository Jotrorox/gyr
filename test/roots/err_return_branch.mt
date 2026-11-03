// mote: check
// One branch returns the parameter, the other a local: the join holds both.
fn pick(a: &u8, c: bool) -> &u8 {
    let x: u8 = 1
    // error@+1: cannot return a reference to local 'x' from 'pick': it ends when 'pick' returns
    if c { a } else { &x }
}
