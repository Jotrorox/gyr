// mote: size --checks --target rp2350
// The software SHA-256 kernel (docs/accel.md §3.1): std.crypto.sha256's
// compress is #[checkfree], and pass_checkfree accepts it, so it keeps no
// check; the report lists what the rest of the software still checks.
// [accel] sha256 is the RP2350's engine here, so the program calls the
// software routines by name.
use std.crypto.sha256

const ABC: [u8; 3] = "abc"

static var OUT: [u8; 32] = [0; 32]

fn main() -> never {
    var s = sha256.new()
    s.update(&ABC)
    OUT = s.finish()
    loop {}
}
