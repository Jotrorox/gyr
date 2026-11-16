// mote: check
// [accel] sha265 is a typo for sha256: warned about, and sha256.hash
// stays the SHA-256 block's (docs/accel.md §2.3).
use std.crypto.sha256

const ABC: [u8; 3] = "abc"

static var OUT: [u8; 32] = [0; 32]

async fn main() {
    OUT = await sha256.hash(&ABC)
}
