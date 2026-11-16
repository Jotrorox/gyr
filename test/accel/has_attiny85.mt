// mote: test --target attiny85
// comptime hw.has(T) (docs/accel.md §7) asks the part's manifest: the
// ATtiny85 lists none.
// A trait named through its module or imported by itself alike.
use std.crypto.aes128
use std.crypto.rng.Rng
use std.crypto.sha256.Sha256
use std.hw
use std.math.crc32

const SHA: bool = comptime hw.has(Sha256)
const AES: bool = comptime hw.has(aes128.Aes128)
const RNG: bool = comptime hw.has(Rng)
const CRC: bool = comptime hw.has(crc32.Crc32)

#[test]
fn no_engine_on_the_attiny85() {
    assert(!SHA && !AES && !RNG && !CRC)
}
