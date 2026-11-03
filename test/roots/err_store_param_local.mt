// mote: check
// S1: memory behind a parameter belongs to the caller and outlives every local.
struct Holder { r: &u8, n: u8 }

fn fill(h: &mut Holder) {
    let x: u8 = 7
    // error@+1: cannot store a reference to local 'x' in the target of parameter 'h', which outlives it
    h.r = &x
}
