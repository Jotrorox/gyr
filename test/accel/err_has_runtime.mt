// mote: build --target rp2350 -o /dev/null
// hw.has is asked at compile time (docs/accel.md §7): a call outside a
// comptime evaluation is refused.
use std.crypto.sha256.Sha256
use std.hw

static var X: u8 = 0

fn main() -> never {
    // error@+1: 'has' is #[comptime]: it runs only at compile time, and this call is not inside a comptime evaluation
    if hw.has(Sha256) { X = 1 }
    loop {}
}
