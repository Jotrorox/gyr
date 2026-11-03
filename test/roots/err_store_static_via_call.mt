// mote: check
// A parameter stored in a static must be rooted at a static at every call.
static var SLOT: ?&u8 = None

fn keep(v: &u8) { SLOT = Some(v) }

fn main() {
    let x: u8 = 1
    // error@+1: the call of 'keep' stores a reference to local 'x' in static 'SLOT', which outlives it
    keep(&x)
}
