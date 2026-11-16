// mote: check --target rp2350
// Two users of one engine collide like two claims of a pin (docs/accel.md
// §4): sha256.hash resolves to the RP2350's SHA-256 block, whose module
// claims SHA256, and the program claims the engine for itself too.
use hal.accel.rp2350_sha256 as engine
use std.crypto.sha256

const ABC: [u8; 3] = "abc"

static var OUT: [u8; 32] = [0; 32]

async fn main() {
    // error@+1: the engine SHA256 is claimed by hal.accel.rp2350_sha256, the engine an accelerated trait the program uses resolved to (mote size --accel; docs/accel.md §4)
    var e = engine.claim(SHA256)
    OUT = await sha256.hash(&ABC)
    e.leak()
}
