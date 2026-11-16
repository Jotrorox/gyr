// mote: test --target rp2350
// comptime hw.has(T) (docs/accel.md §7) asks the part's manifest: the
// RP2350 lists engines for sha256, rng and crc32, and none for aes128.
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
fn the_rp2350s_engines() {
    assert(SHA && !AES && RNG && CRC)
}
