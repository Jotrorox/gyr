// mote: check --std ../../std --target rp2350
// requires = ["accel.sha256"] (docs/accel.md §7): the RP2350's manifest
// lists a SHA-256 engine, so the strict package is accepted; on the
// RP2040 it is refused (err_requires.mt).
use strict

const ABC: [u8; 3] = "abc"

static var OUT: [u8; 32] = [0; 32]

async fn main() {
    OUT = await strict.tag(&ABC)
}
