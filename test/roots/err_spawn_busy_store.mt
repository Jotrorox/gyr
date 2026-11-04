// mote: check
// A reference that a spawn hands back through Busy keeps the root of the
// argument: it still may not outlive the local it points at.
static var SLOT: ?&u8 = None

async fn worker(r: &u8) {}

async fn main() {
    let x: u8 = 1
    spawn worker(&x).or_else {
        // error@+1: cannot store a reference to local 'x' in static 'SLOT', which outlives it
        SLOT = Some(it.r)
    }
}
