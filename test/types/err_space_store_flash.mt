// mote: check
fn f(xs: &flash [u8]) {
    // error@+1: cannot write through a &flash reference: flash is read-only
    xs[0] = 1
}
