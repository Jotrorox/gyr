// mote: check
// S2: a by-value parameter is a local of the callee.
fn addr(x: u8) -> &u8 {
    // error@+1: cannot return a reference to parameter 'x' from 'addr': it ends when 'addr' returns
    return &x
}
