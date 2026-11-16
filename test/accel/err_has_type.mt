// mote: check --target rp2350
// hw.has takes a trait (docs/accel.md §7): sha256.Soft is the software
// implementation's struct, not the trait Sha256.
use std.crypto.sha256
use std.hw

// error@+1: hw.has takes a trait, as in hw.has(Sha256) (docs/accel.md §7)
const SOFT: bool = comptime hw.has(sha256.Soft)

fn main() -> never {
    loop {}
}
