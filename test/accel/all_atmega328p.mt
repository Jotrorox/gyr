// mote: size --accel --target atmega328p
// mote size --accel (docs/accel.md §6) on the ATmega328P: a program that uses
// the four accelerated traits. Its manifest lists no engine: every
// trait is the software implementation.
use std.crypto.{aes128, rng, sha256}
use std.math.crc32

const MSG: [u8; 9] = "123456789"
const KEY: [u8; 16] = [0; 16]

static var OUT: [u32; 4] = [0; 4]

async fn main() {
    let d = await sha256.hash(&MSG)
    var b: [u8; 16] = [0; 16]
    await aes128.encrypt_ecb(&KEY, &mut b)
    OUT[0] = d[0] as u32 | (b[0] as u32) << 8
    OUT[1] = await rng.next()
    OUT[2] = await crc32.of(&MSG)
}
