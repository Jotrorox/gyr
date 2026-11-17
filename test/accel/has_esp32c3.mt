// mote: test --target esp32c3
// comptime hw.has(T) (docs/accel.md §7) asks the part's manifest: the
// ESP32-C3 lists engines for sha256, aes128 and rng, and none for crc32.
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
fn the_esp32c3s_engines() {
    assert(SHA && AES && RNG && !CRC)
}
