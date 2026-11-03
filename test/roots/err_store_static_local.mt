// mote: check
// S1: a static outlives every local.
static var SLOT: ?&u8 = None

fn main() {
    let x: u8 = 1
    // error@+1: cannot store a reference to local 'x' in static 'SLOT', which outlives it
    SLOT = Some(&x)
}
