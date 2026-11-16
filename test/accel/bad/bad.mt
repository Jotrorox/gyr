// mote: check
// mote.toml's [accel] line is wrong (docs/accel.md §8): the error names it.
use std.crypto.sha256

const ABC: [u8; 3] = "abc"

static var OUT: [u8; 32] = [0; 32]

async fn main() {
    OUT = await sha256.hash(&ABC)
}
