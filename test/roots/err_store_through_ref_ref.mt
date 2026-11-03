// mote: check
// r: &mut &u8 assigned a &u8 stores through r into the caller's variable.
fn point(r: &mut &u8) {
    let x: u8 = 5
    // error@+1: cannot store a reference to local 'x' in the target of parameter 'r', which outlives it
    r = &x
}
